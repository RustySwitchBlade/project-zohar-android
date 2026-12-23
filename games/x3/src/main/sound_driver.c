/* The game's sound layer: sound numbers, bank slots, channels and the four ADX sound slots.
 *
 * For the port, the calls of the original's sound driver client and of its ADX stream library are
 * replaced by the port's sound system (x3_sound.h): x3_sndf_* for the driver, x3_snd_stream_* for the
 * stream players. The game logic around them (numbering, channel states, ramps, layout modes) is
 * unchanged. The names the original gave to words inside gSoundRecordBlock (the channel state words,
 * the start volumes, the default slot level) are its fields here. ADX files are named by their game
 * path instead of a disc location key. */
#include "common.h"
#include "main/xgl_cd.h"
#include "main/sound_driver.h"
#include "shared.h"
#include "main/se_volume.h"
#include "main/xgl_thread.h"
#include "x3_sound.h"
#include "x3_original_defect.h"

#include "zohar/zlog.h"

#include <stdarg.h>

typedef int s32;

/* Marks channel voiceIndex for stopping: it writes 0x200 (number 0, state 2) into its state word. Nothing to do with
 * volume. */
void x3_soundChannelMarkStop(s32 voiceIndex) {
    /* The original wrote any index it was given into the words after the channel states. Only the
     * handle of a channel (1 to 63) reaches here from the game's data. */
    if (voiceIndex < 0 || voiceIndex >= SOUND_CHANNEL_COUNT) {
        /* B45: a channel index outside the 64 channel states would write past them */
        X3_ORIGINAL_DEFECT(B45, "a sound channel index outside the channel states is ignored");
        return;
    }
    x3_gSoundRecordBlock.channelStates[voiceIndex].word = 0x200;
}

/* The ADX player of a sound slot, or null (for the battle face cut-ins, which tap slot 1). */
X3SndStream *x3_soundSlotStream(int soundSlotNumber) {
    if (soundSlotNumber < 0 || soundSlotNumber >= SOUND_SLOT_RECORDS) {
        return 0;
    }
    return x3_gSoundRecordBlock.soundSlotRecords[soundSlotNumber].stream;
}

/* The slot record of soundSlotNumber when it is in range and has a work buffer, else 0. */
SoundSlot *x3_soundSlotGet(int soundSlotNumber) {
    SoundSlot *soundSlot;

    if (soundSlotNumber < 0 || soundSlotNumber >= SOUND_SLOT_RECORDS) {
        return 0;
    }
    soundSlot = &x3_gSoundRecordBlock.soundSlotRecords[soundSlotNumber];
    if (soundSlot->voiceWork.voiceWorkBuffer == 0) {
        return 0;
    }
    return soundSlot;
}

#define SOUND_PATH_SEPARATOR 0x5C /* backslash */

/* Builds "snd\dir\file.ext" (slashes in fileName become backslashes) into path. The original then looked the
 * file up on the disc and replaced the path with its location ("%08x.%08x", start sector and sector count), which
 * its stream library took. The port's stream players open files by their game path, so the path is kept. */
void x3_soundFileKeyBuild(char *path, const char *dirName, const char *fileName, const char *ext) {
    char *cursor;
    const char *sourceCursor;
    char character;

    path[0] = 's';
    path[1] = 'n';
    path[2] = 'd';
    path[3] = SOUND_PATH_SEPARATOR;
    cursor = path + 4;
    sourceCursor = dirName;
    while (*sourceCursor != 0) {
        *cursor++ = *sourceCursor++;
    }
    *cursor++ = SOUND_PATH_SEPARATOR;
    sourceCursor = fileName;
    while ((character = *sourceCursor++) != 0) {
        if (character == '/') {
            character = SOUND_PATH_SEPARATOR;
        }
        *cursor++ = character;
    }
    sourceCursor = ext;
    while ((*cursor++ = *sourceCursor++) != 0) {
    }
}

/* Writes the effect return level outputVolume to the left and right return of both cores (the registers 0xB80,
 * 0xC80, 0xB81 and 0xC81 of the original's sound library). */
void x3_soundEffectReturnWrite(s32 outputVolume) {
    x3_snd_effect_return_write(0, 0, outputVolume);
    x3_snd_effect_return_write(0, 1, outputVolume);
    x3_snd_effect_return_write(1, 0, outputVolume);
    x3_snd_effect_return_write(1, 1, outputVolume);
}

/* A level of 0x8000 + n selects reverb preset n. The original looked it up as gSoundVolumeCurve[0x8000 + n], which
 * lands in two data words of xgl_jpeg.c (0x0064280F and 0): presets 0 to 3 are 15, 40, 100 and 0, and 4 to 7 read 0.
 * The eight bytes are kept here as the table. */
#define SOUND_PRESET_BASE 0x8000
#define SOUND_PRESET_BYTES 8
static const unsigned char sSoundReturnPresets[SOUND_PRESET_BYTES] = {15, 40, 100, 0, 0, 0, 0, 0};

static int soundReturnPreset(int level) {
    if (level - SOUND_PRESET_BASE >= SOUND_PRESET_BYTES) {
        /* B46: a preset number above 7 read further data of the original, it gives 0 here */
        X3_ORIGINAL_DEFECT(B46, "a reverb preset number above 7 gives the level 0");
        return 0;
    }
    return sSoundReturnPresets[level - SOUND_PRESET_BASE];
}

/* Sets the effect (reverb) return level to requestedVolume. A value above 0x7FFF is looked up in gSoundVolumeCurve
 * first. A negative value writes nothing. Returns the level read back from register 0x8020/0xB80 before the call. */
s32 x3_soundEffectReturnSet(s32 requestedVolume) {
    s32 previousVolume;
    s32 volume;

    volume = requestedVolume;
    previousVolume = x3_snd_effect_return_read(0, 0);
    if (volume >= 0) {
        if (volume > 0x7FFF) {
            volume = soundReturnPreset(volume) * 0x102;
        }
        x3_soundEffectReturnWrite(volume);
    }
    return previousVolume;
}

int x3_seVolumeRampSet(VolumeRamp *ramp, int level, int levelPerStep);

/* Ramps the effect return level (effect_return_ramp) towards level (a level above 0x7FFF goes through
 * gSoundVolumeCurve) and writes it. */
s32 x3_soundEffectReturnRamp(s32 level, s32 levelPerStep) {
    if (level >= 0) {
        if (level > 0x7FFF) {
            level = soundReturnPreset(level);
        }
        level = x3_seVolumeRampSet(&x3_gSoundRecordBlock.effectReturnRamp, level, levelPerStep);
    }
    return x3_soundEffectReturnSet(level * 0x102);
}

int x3_soundBankSlotRelease(int channel);
void x3_soundFileKeyBuild(char *path, const char *dirName, const char *fileName, const char *ext);
int x3_sndfDriverReset(void);

typedef signed char s8;

/* Ids below SOUND_RANGE_IDS take their channel range from the bank slot boundary row of the current layout mode. */
#define SOUND_RANGE_IDS 0x100
#define SOUND_LAYOUT_MODE_3 3

#define SOUND_RANGE_BOUNDARIES 32 /* boundaries per range set */

/* The boundary row (row of the bank slot boundary table) of each sound layout mode. */
extern unsigned char x3_soundBankSlotBounds[];

/* Assigns the channels of `id` to (id, kind, group): ids below SOUND_RANGE_IDS use the range between
 * their boundary and the next one in the current layout mode's boundary row, other ids the one channel
 * id & 0xFF. A nonzero `range` (first << 16 | count) gives the range relative to that start. */
void x3_soundChannelAssign(int id, int channelKind, int channelGroup, unsigned int channelRange) {
    unsigned short boundaries[SOUND_LAYOUT_MODE_3][SOUND_RANGE_BOUNDARIES] = {
        {0x001, 0x013, 0x020, 0x02B, 0x100, 0x118, 0x130, 0x040, 0x042, 0x046, 0x04A, 0x04E,
         0x052, 0x056, 0x05A, 0x05E, 0x060, 0x080, 0x0A0, 0x0AF, 0x0B9, 0x0EC, 0x0FF},
        {0x001, 0x013, 0x020, 0x02B, 0x060, 0x078, 0x090, 0x040, 0x0A8, 0x0C0, 0x0D8, 0x0F0, 0x0FF},
        {0x001, 0x013, 0x020, 0x02B, 0x040, 0x04C, 0x060, 0x066, 0x070, 0x040, 0x0C0, 0x0D0, 0x0E0, 0x0F0, 0x0FF},
    };
    int firstChannel;
    int lastChannel;
    int channel;

    if (id < SOUND_RANGE_IDS) {
        firstChannel = boundaries[x3_soundBankSlotBounds[x3_gSoundRecordBlock.layoutMode]][id];
        lastChannel = boundaries[x3_soundBankSlotBounds[x3_gSoundRecordBlock.layoutMode]][id + 1];
    } else {
        lastChannel = id & 0xFF;
        firstChannel = lastChannel;
    }
    if (channelRange != 0) {
        firstChannel += channelRange >> 16;
        lastChannel = firstChannel + (channelRange & 0xFFFF);
    }
    for (channel = firstChannel; channel < lastChannel; channel++) {
        x3_gSoundRecordBlock.channelAssign[channel] =
            (id << 24) + (channelKind << 16) + (channelGroup << 8) + (channel - firstChannel);
    }
}

/* Assigns the channels of id to kind and group with the default range (range 0 of soundChannelAssign). */
void x3_soundChannelAssignDefault(int id, int kind, int group) {
    x3_soundChannelAssign(id, kind, group, 0);
}

/* A sound bank file: the offset of its entry table at +0xA4. The table's first byte is the last
 * entry index; entry i (4 bytes) holds the offset of its length byte, the group and the kind. */
typedef union SeBankEntry {
    struct {
        unsigned short lengthOffset;
        unsigned char group;
        unsigned char flags; /* the kind in the low nibble */
    };
    unsigned char lastIndex; /* entry 0: the last entry index */
} SeBankEntry;

typedef struct SeBankHeader {
    unsigned char unmodeled_00[0xA4];
    int entryTableOffset; /* +0xA4 */
} SeBankHeader;

#define SE_BANK_KIND_MASK 0xF

/* Registers a sound bank with the driver and assigns the channel ranges of its entries. */
void x3_seBankRegister(int bankSlot, void *bank, int numbered) {
    SeBankHeader *bankHeader;
    SeBankEntry *entryTable;
    int entryIndex;
    int channelOffset;
    int length;

    /* The original handed a numbered bank over without waiting and waited for the others. The port's driver
     * registers a bank at once, so both calls are the same. */
    (void)numbered;
    x3_sndf_bank_register(bankSlot, bank);
    bankHeader = bank;
    entryTable = (SeBankEntry *)((unsigned char *)bankHeader + bankHeader->entryTableOffset);
    if ((SeBankEntry *)bankHeader != entryTable) {
        channelOffset = 0;
        for (entryIndex = entryTable->lastIndex + 1; entryIndex > 0; entryIndex--) {
            length = ((unsigned char *)entryTable)[entryTable[entryIndex].lengthOffset] + 1;
            x3_soundChannelAssign(bankSlot, entryTable[entryIndex].flags & SE_BANK_KIND_MASK,
                                  entryTable[entryIndex].group, (channelOffset << 16) + length);
            channelOffset += length;
        }
    }
}

/* Bank slots that share their channels, as byte pairs (first and last slot of a group); the list ends with a
 * first slot of 0. */
extern unsigned char x3_soundBankGroups[];

#define SOUND_BANK_MODE_2 2

/* The first word of a single bank file ("ps2_"); a bank list starts with the byte size of its offset table. */
#define SOUND_BANK_SINGLE_MAGIC 0x5F327370
/* Banks of a list start at 64-byte boundaries after the offset table. */
#define SOUND_BANK_ALIGN 64

/* Registers the bank file at bankAddress in slot id & 0xFF (or only stops the slot when there is none). A single bank
 * goes to that slot; a bank list fills consecutive slots, one per nonempty entry. Without a current layout mode, a slot
 * of a bank group first stops every slot of its group (once per group). */
void x3_seBankInstall(int id, void *bankAddress) {
    unsigned int *bankHeader;
    unsigned int *offsetCursor;
    unsigned int offsetTableBytes;
    unsigned char *bankData;
    unsigned char *bankStart;
    unsigned char *bankEnd;
    int slot;
    int groupFirstSlot;
    int groupLastSlot;
    int i;
    int firstGroupSlot;
    int lastGroupSlot;

    slot = id & 0xFF;
    if (bankAddress == 0) {
        x3_soundBankSlotRelease(slot);
        return;
    }
    bankHeader = bankAddress;
    if (bankHeader[0] == SOUND_BANK_SINGLE_MAGIC) {
        x3_soundBankSlotRelease(slot);
        x3_seBankRegister(slot, bankAddress, id <= SOUND_RANGE_IDS);
        return;
    }
    offsetTableBytes = bankHeader[0];
    offsetCursor = bankHeader + 1;
    bankData = (unsigned char *)bankAddress + ((offsetTableBytes + SOUND_BANK_ALIGN - 1) & -SOUND_BANK_ALIGN);
    bankStart = bankData;
    groupLastSlot = -1;
    groupFirstSlot = -1;
    for (; offsetTableBytes != 0; offsetTableBytes -= sizeof(*offsetCursor)) {
        bankEnd = bankData + ((*offsetCursor++ + SOUND_BANK_ALIGN - 1) & -SOUND_BANK_ALIGN);
        if (bankStart < bankEnd) {
            if (x3_gSoundRecordBlock.layoutMode == 0) {
                if (slot < groupFirstSlot || groupLastSlot < slot) {
                    groupFirstSlot = -1;
                    groupLastSlot = -1;
                    for (i = 0; x3_soundBankGroups[i] != 0; i += SOUND_BANK_MODE_2) {
                        firstGroupSlot = x3_soundBankGroups[i];
                        if (slot >= firstGroupSlot) {
                            lastGroupSlot = x3_soundBankGroups[i + 1];
                            if (lastGroupSlot >= slot) {
                                groupFirstSlot = firstGroupSlot;
                                groupLastSlot = lastGroupSlot;
                                break;
                            }
                        }
                    }
                    if (groupFirstSlot >= 0) {
                        for (i = groupFirstSlot; i <= groupLastSlot; i++) {
                            x3_soundBankSlotRelease(i);
                        }
                    } else {
                        x3_soundBankSlotRelease(slot);
                    }
                }
            } else {
                x3_soundBankSlotRelease(slot);
            }
            x3_seBankRegister(slot, bankStart, 0);
        }
        bankStart = bankEnd;
        slot++;
    }
}

/* Stops the channels of slot id. The original then let its driver load snd\dat\<number>.dat into the slot through
 * the driver work area. Nothing calls this function and the folder holds no such file, so the port keeps only the
 * release. A null number only stops the slot in the original too. */
void x3_seBankLoadNumbered(s32 id, const char *number) {
    (void)number;
    x3_soundBankSlotRelease(id);
}

/* Reports the load state of sound bank `id`: 0 when idle or finished (status 0 or 2),
 * -2 on error (status 3), otherwise the raw status returned by soundBankLoadStatus. */
int x3_seBankBusy(int id) {
    int loadStatus = x3_sndf_bank_status(id);

    if (loadStatus == 0) {
        return 0;
    } else if (loadStatus == 2) {
        return 0;
    } else if (loadStatus == 3) {
        /* kept: the errorCode local decides how the two returns are scheduled. */
        int errorCode = -2;
        return errorCode;
    }
    return loadStatus;
}

void x3_seVoiceStart(unsigned int voice, unsigned int volume, unsigned int pan);
void x3_seBankInstall(int id, void *bankAddress);

/* The buffer the master bank is read into. The original read it to the fixed address 0x01F00000, which later code
 * reuses: the driver keeps its own copy of the bank, so the buffer is free after the install. The file of the discs
 * is 395,328 bytes. */
#define SOUND_MASTER_BANK_BYTES 0x80000
static unsigned char sSoundMasterBank[SOUND_MASTER_BANK_BYTES] __attribute__((aligned(64)));

/* Reads the master bank snd\dat\Master.dap, installs it as slot 0 and sends the driver block (0xA4000000, 0x600). */
void x3_seLoadMasterBank(void) {
    CdFilePosition position;

    if (x3_xglCdCheckFile("snd\\dat\\Master.dap", &position) != 0 || position.stored_bytes > SOUND_MASTER_BANK_BYTES) {
        zlog_write(zlog_channel("x3.sound"), ZLOG_ERROR, "snd\\dat\\Master.dap is missing or larger than its buffer");
        return;
    }
    x3_xglCdReadFile("snd\\dat\\Master.dap", sSoundMasterBank, 0, 0);
    x3_seBankInstall(0, sSoundMasterBank);
    x3_sndf_upload_block(0xA4000000, 0x600);
}

/* Releases a bank slot (sends command 0xA0001100 and clears its active state), or for a negative id every slot
 * from 4 (id -1) or 7 (any other negative id) up to 47. */
int x3_soundBankSlotRelease(int channel) {
    int i;

    if (channel < 0) {
        i = (channel == -1) ? 4 : 7;
        for (; i < 48; i++) {
            x3_sndf_bank_release(i);
        }
        return 0;
    }
    x3_sndf_command(channel, 0xA0001100, 0);
    return x3_sndf_bank_release(channel);
}

void x3_soundChannelMarkStop(s32 voiceIndex);

/* Ids tagged with this in their top bits went to the original driver's tone start, which no caller reaches. */
#define SOUND_TONE_TAG 0x10000000u
#define SOUND_TAG_MASK 0xF0000000u

/* Starts a voice on slot voice & 0xFF with soundCueStart. Ids tagged 0x1xxxxxxx went to the driver's own tone start
 * (tag removed, volume and pan as bytes). No caller passes such an id, so the port does not have that start and
 * plays nothing for them. */
void x3_seVoiceStart(unsigned int voice, unsigned int volume, unsigned int pan) {
    if ((voice & SOUND_TAG_MASK) == SOUND_TONE_TAG) {
        return;
    }
    x3_soundCueStart(voice & 0xFF, volume, pan);
}

/* Starts the voice at volume 127 and the centre pan (0xFFFF, whose low byte 0xFF is the centre). */
void x3_seVoiceStartDefault(unsigned int voice) {
    x3_seVoiceStart(voice, 127, 0xffff);
}

/* A negative driver status resets the channel states (soundChannelsReset). */
void x3_soundDriverCheckStatus(s32 driverStatus) {
    if (driverStatus < 0) {
        x3_soundChannelsReset();
    }
}

/* Turned the voices of the driver off through a driver call that queued commands 0xA8 to 0xAF. Nothing calls this
 * function. The port stops every voice with the driver's stop command and returns 0. */
int x3_sndfDriverReset(void) {
    x3_sndf_command(0, 0xA0000100, 0);
    return 0;
}

/* Passed four consecutive words at vector to a driver call. Nothing calls this function and the driver call has no
 * known effect, so the port does nothing. */
void x3_soundDriverSetVector(s32 vector) {
    (void)vector;
}

/* Empty driver hook. */
void x3_soundDriverNoop(void) {}

/* The group of each of the first SOUND_CUE_GROUP_SLOTS cue slots: starting a cue stops the channels that play a cue of
 * its group (group 0: every cue channel). */
#define SOUND_CUE_GROUP_SLOTS 0x40

extern unsigned char x3_soundCueGroupTable[];

#define SOUND_BANK_MODE_4 4

/* Cue ids from SOUND_CUE_UPDATE_FIRST on below SOUND_CUE_UPDATE_END only change the volume and pan of their slot. */
#define SOUND_CUE_UPDATE_FIRST 0x101
#define SOUND_CUE_UPDATE_END 0x140
/* Bits 16.. of a cue id may name the channel; a channel hint with any of these bits set is ignored. */
#define SOUND_CUE_HINT_INVALID 0xF000
/* A pan of 0xFF centres the channel. */
#define SOUND_PAN_CENTRE 0xFF

/* Starts the cue `id` (slot id & 0xFF) at `volume` and `pan` on a free channel (or the one named in id >> 16) and
 * returns its channel handle, or 0 when the slot is unassigned or the named channel is busy. Starting a cue first stops
 * the channels of its group. Ids SOUND_CUE_UPDATE_FIRST.. only store and apply a new volume and pan (negative: keep).
 */
int x3_soundCueStart(int id, int volume, int pan) {
    int bank;
    int program;
    int key;
    int index;
    unsigned char cueSlot;
    unsigned int value;
    unsigned char channel;
    int group;
    int otherChannel;
    unsigned char playing;

    if (id == 0) {
        return 0;
    }
    value = id >> 16;
    cueSlot = id & 0xFF;
    channel = 0;
    if (value != 0) {
        if ((value & SOUND_CUE_HINT_INVALID) == 0) {
            channel = value;
        }
    } else {
        if (id >= SOUND_CUE_UPDATE_END) {
            return 0;
        }
        if (id >= SOUND_CUE_UPDATE_FIRST) {
            if (volume >= 0) {
                x3_gSoundRecordBlock.channelStates[cueSlot].bytes.volume = volume;
                x3_sndf_volume(cueSlot, volume);
            }
            if (pan >= 0) {
                x3_gSoundRecordBlock.channelStates[cueSlot].bytes.pan = pan;
                x3_sndf_pan(cueSlot, pan);
            }
            return id;
        }
    }
    value = x3_gSoundRecordBlock.channelAssign[cueSlot];
    if (value == 0) {
        return 0;
    }
    bank = value >> 24;
    program = (value >> 16) & 0xFF;
    key = (value >> 8) & 0xFF;
    index = value & 0xFF;
    if (cueSlot < SOUND_CUE_GROUP_SLOTS) {
        group = x3_soundCueGroupTable[cueSlot];
        for (otherChannel = 1; otherChannel < SOUND_CUE_GROUP_SLOTS; otherChannel++) {
            playing = x3_gSoundRecordBlock.channelStates[otherChannel].bytes.counter;
            if (playing != 0 && playing < SOUND_CUE_GROUP_SLOTS) {
                if (group == 0 || x3_soundCueGroupTable[playing] == group) {
                    x3_soundChannelMarkStop(otherChannel);
                }
            }
        }
    }
    if (channel != 0) {
        if (channel >= SOUND_CHANNEL_COUNT) {
            /* B45: a channel named in the id above 63 would read and write past the channel states */
            X3_ORIGINAL_DEFECT(B45, "a sound id names a channel above 63, the sound is not started");
            return 0;
        }
        if (x3_gSoundRecordBlock.channelStates[channel].half != 0) {
            return 0;
        }
    } else {
        channel = 1;
        if (x3_gSoundRecordBlock.channelStates[channel].word != 0) {
            do {
                channel++;
                if (channel >= SOUND_CHANNEL_COUNT) {
                    break;
                }
            } while (x3_gSoundRecordBlock.channelStates[channel].word != 0);
        }
        if (channel >= SOUND_CHANNEL_COUNT) {
            /* B45: with all 63 channels busy the original wrote the state of channel 64 over the first
             * sound slot record (the handle of ADX slot 0) and sent the cue to a channel its driver does not have. The
             * port starts nothing. */
            X3_ORIGINAL_DEFECT(B45, "every sound channel is busy, a sound is not started");
            return 0;
        }
    }
    x3_gSoundRecordBlock.channelStates[channel].half = cueSlot;
    x3_gSoundRecordBlock.channelStates[channel].bytes.volume = volume;
    x3_gSoundRecordBlock.channelStates[channel].bytes.pan = pan;
    x3_sndf_channel_start(channel, bank, program, key, index);
    x3_sndf_note_on(channel);
    x3_sndf_volume(channel, volume);
    if ((pan & 0xFF) == SOUND_PAN_CENTRE) {
        x3_sndf_centre(channel);
    } else {
        x3_sndf_pan(channel, pan);
    }
    return channel + SOUND_RANGE_IDS;
}

/* Starts the voice through soundCueStart at volume 127 and pan 0xFFFF and returns its channel handle. */
s32 x3_seVoiceStartDriver(s32 voice) {
    return x3_soundCueStart(voice, 0x7F, 0xFFFF);
}

/* Resets the voice volume of every channel `id` occupies. */
void x3_soundIdVoicesReset(int id) {
    int channel;

    if (id > 0) {
        if (id < SOUND_RANGE_IDS) {
            for (channel = 1; channel < SOUND_CHANNEL_COUNT; channel++) {
                if (x3_gSoundRecordBlock.channelStates[channel].bytes.counter == id) {
                    x3_soundChannelMarkStop(channel);
                }
            }
        } else {
            /* kept: the do-while(0) block keeps this call a jal (no tail call), as in the original. */
            do {
                x3_soundChannelMarkStop(id & 0xFF);
            } while (0);
        }
    }
}

/* The state word of the channel that a voice handle names with its low byte: the counter (the sound number), the
 * state, and the start volume and pan of its cue. */
SoundChannelState x3_soundHandleChannelState(int handle) {
    int channel = handle & 0xff;

    if (channel >= SOUND_CHANNEL_COUNT) {
        /* B57: the handle is a sound number, not a channel. The original read past the channel states, into the pool
         * of the playlist's file keys, whose bytes there are zero. */
        SoundChannelState idle = {0};

        X3_ORIGINAL_DEFECT(B57, "a sound number is used where a channel handle is expected");
        return idle;
    }
    return x3_gSoundRecordBlock.channelStates[channel];
}

/* Looks up a sound channel by key: keys below 256 match a channel counter and return channel + 256; larger keys
 * return the state of channel key & 0xFF. Returns 0 when nothing matches. */
s32 x3_soundChannelLookup(s32 key) {
    s32 channel;

    if (key > 0) {
        if (key < 256) {
            for (channel = 1; channel < SOUND_CHANNEL_COUNT; channel++) {
                if (x3_gSoundRecordBlock.channelStates[channel].bytes.counter == key) {
                    return channel + 256;
                }
            }
        } else {
            return x3_soundHandleChannelState(key).bytes.state;
        }
    }
    return 0;
}

/* Sends driver command 0xA0000500 for a nonzero outputSelect, else 0xA0000600 (soundDriverSendCommand on channel 0). */
void x3_soundDriverSetOutputMode(s32 outputSelect) {
    if (outputSelect != 0) {
        x3_sndf_command(0, 0xA0000500, 0);
        return;
    }
    x3_sndf_command(outputSelect, 0xA0000600, 0);
}

/* SoundChannelState.state values, per soundApplySettings. */
#define SOUND_CHANNEL_STARTING 0 /* next pass: playing */
#define SOUND_CHANNEL_PLAYING 1  /* cleared when the counter is 0 or soundChannelIsPlaying reports it done */

#define SOUND_CHANNEL_PLAYING_IDLE (SOUND_CHANNEL_PLAYING << 8)

/* Sends driver command 0xA0000100 and clears the channel states. */
void x3_soundChannelsReset(void) {
    int channel;

    x3_sndf_command(0, 0xA0000100, 0);
    for (channel = 1; channel < SOUND_CHANNEL_COUNT; channel++) {
        x3_gSoundRecordBlock.channelStates[channel].word = 0;
    }
}

/* PORT: like x3_soundChannelsReset, except any channel actively playing `keepCue` (e.g. Cue 2, the
 * cutscene/FMV skip chime) is left running so fast PC ZPK loads do not cut it off prematurely.
 * Delegates to x3_soundChannelsReset() when no channel is actively playing `keepCue`. */
void x3_soundChannelsResetKeepCue(int keepCue) {
    u64 keepMask = 0;
    int channel;

    if (keepCue > 0 && keepCue < SOUND_RANGE_IDS) {
        for (channel = 1; channel < SOUND_CHANNEL_COUNT; channel++) {
            SoundChannelState state = x3_gSoundRecordBlock.channelStates[channel];

            if (state.bytes.counter == keepCue &&
                (state.bytes.state == SOUND_CHANNEL_STARTING || state.bytes.state == SOUND_CHANNEL_PLAYING) &&
                x3_sndf_playing(channel) != 0) {
                keepMask |= ((u64)1 << channel);
            }
        }
    }
    if (keepMask == 0) {
        x3_soundChannelsReset();
        return;
    }
    for (channel = 1; channel < SOUND_CHANNEL_COUNT; channel++) {
        if ((keepMask & ((u64)1 << channel)) != 0) {
            continue;
        }
        if (x3_gSoundRecordBlock.channelStates[channel].word != 0 || x3_sndf_playing(channel) != 0) {
            x3_sndf_key_off(channel);
        }
        x3_gSoundRecordBlock.channelStates[channel].word = 0;
    }
}

int x3_seVolumeCurve(int level);
void x3_soundSlotStartFile(int soundSlotNumber, const char *fileKey);

/* Sets the loop flag of the ADX player of the sound slot index, then starts the file at the game path fileKey
 * on it. A null slot (the lookup failed) does nothing. */
void x3_soundSlotStartFile(int soundSlotNumber, const char *fileKey) {
    SoundSlot *soundSlot;

    soundSlot = x3_soundSlotGet(soundSlotNumber);
    if (soundSlot != 0) {
        x3_snd_stream_set_loop(soundSlot->stream, 1);
        x3_snd_stream_start_file(soundSlot->stream, fileKey);
    }
}

/* Formats the file key from the number and starts it on the slot index. */
void x3_soundSlotStartNumbered(int soundSlotNumber, const char *fileNumber) {
    s8 fileKey[0x100];

    x3_soundFileKeyBuild(fileKey, "adx", fileNumber, ".adx");
    x3_soundSlotStartFile(soundSlotNumber, fileKey);
}

/* The pool the playlist's file keys are written to, one after another (the driver keeps
 * the pointers). */
extern char x3_gSoundPlaylistKeyPool[];

/* Plays the null-terminated list of file names on the sound slot as one seamless playlist:
 * each name's file key goes to the pool and into the list; a name starting with '<' ends
 * the list and loops it. A null slot (the lookup failed) does nothing. */
void x3_soundSlotPlayPlaylist(int soundSlotNumber, const char *fileName, ...) {
    SoundSlot *soundSlot;
    char *key;
    va_list argList;

    key = x3_gSoundPlaylistKeyPool;
    soundSlot = x3_soundSlotGet(soundSlotNumber);
    if (soundSlot != 0) {
        x3_snd_stream_playlist_reset(soundSlot->stream);
        va_start(argList, fileName);
        while (fileName != 0) {
            if (fileName[0] == '<') {
                x3_snd_stream_playlist_set_loop(soundSlot->stream, 1);
                break;
            }
            x3_soundFileKeyBuild(key, "adx", fileName, ".adx");
            x3_snd_stream_playlist_add(soundSlot->stream, key);
            while (*key++ != 0) {
            }
            fileName = va_arg(argList, const char *);
        }
        va_end(argList);
        x3_snd_stream_playlist_start(soundSlot->stream);
    }
}

/* Like soundSlotStartFile: sets the loop flag of the slot's ADX player to 1, then starts the ADX stream at adx in
 * memory (the disc change prompts); nothing when the slot is not open. The original passed the address as an int and
 * its stream library found the size in the stream's header, as the port's player does with a size of 0. */
void x3_soundSlotStartMemory(s32 soundSlotNumber, const void *adx) {
    SoundSlot *soundSlot;

    soundSlot = x3_soundSlotGet(soundSlotNumber);
    if (soundSlot != 0) {
        x3_snd_stream_set_loop(soundSlot->stream, 1);
        x3_snd_stream_start_memory(soundSlot->stream, adx, 0);
    }
}

/* Pauses or resumes a sound slot's voice and records the level in its ramp. */
void x3_soundSlotSetPause(int soundSlotNumber, int level) {
    SoundSlot *soundSlot;

    soundSlot = x3_soundSlotGet(soundSlotNumber);
    if (soundSlot != 0) {
        x3_snd_stream_pause(soundSlot->stream, level);
        soundSlot->ramp.set_level = level;
    }
}

/* Sets the driver level (soundVoicePause) of the slot's voice only while its ramp holds no pause level (ramp.set_level
 * 0). */
void x3_soundSlotSetLevelIfStill(s32 soundSlotNumber, s32 level) {
    SoundSlot *soundSlot;

    soundSlot = x3_soundSlotGet(soundSlotNumber);
    if (soundSlot == 0) {
        return;
    }
    if (soundSlot->ramp.set_level == 0) {
        x3_snd_stream_pause(soundSlot->stream, level);
    }
}

/* Stops a sound slot: the driver stop call, then the voice is set to 0. */
void x3_soundSlotStop(int soundSlotNumber) {
    SoundSlot *soundSlot;

    soundSlot = x3_soundSlotGet(soundSlotNumber);
    if (soundSlot == 0) {
        return;
    }
    x3_snd_stream_stop(soundSlot->stream);
    x3_snd_stream_pause(soundSlot->stream, 0);
}

/* The sound block at gSoundRecordBlock (splat label; the slot records start at +0x630, the table the
 * lookup in main/tu019 reads). */
void x3_soundSlotCreate(int soundSlotNumber);

/* Runs the two per-slot hooks for every sound slot that has a work buffer. */
void x3_soundSlotsReset(void) {
    int soundSlotNumber;

    for (soundSlotNumber = 0; soundSlotNumber < 4; soundSlotNumber++) {
        if (x3_gSoundRecordBlock.soundSlotRecords[soundSlotNumber].voiceWork.voiceWorkBuffer != 0) {
            x3_soundSlotStop(soundSlotNumber);
            x3_soundSlotCreate(soundSlotNumber);
        }
    }
}

/* Applies the slot's current ramp level, through the volume curve, to its driver voice. */
int x3_soundSlotApply(SoundSlot *soundSlot) {
    X3SndStream *stream;
    int outVolume;

    stream = soundSlot->stream;
    outVolume = x3_seVolumeCurve(soundSlot->ramp.currentLevel);
    x3_snd_stream_set_volume(stream, outVolume);
    return 0;
}

int x3_seVolumeRampSet(VolumeRamp *ramp, int level, int step);

/* The top of the sound level scale; it is also the divisor of the music scale (master_volume). */
#define SOUND_LEVEL_MAX 127

/* Sets slot index's level and ramp step; a negative extra only reports whether the ramp is moving. */
int x3_soundSlotSetVolume(int soundSlotNumber, int level, int rampStep) {
    SoundSlot *soundSlot;

    soundSlot = x3_soundSlotGet(soundSlotNumber);
    if (soundSlot == 0) {
        return 0;
    }
    if (rampStep < 0) {
        return soundSlot->ramp.levelDelta != 0;
    }
    if (level < 0) {
        /* The default level of a sound slot is the third of the record block's levels. */
        level = x3_gSoundRecordBlock.volumeLevels[2];
    }
    if (soundSlotNumber == 0) {
        level = level * x3_gSoundRecordBlock.master_volume / SOUND_LEVEL_MAX;
    }
    if (x3_seVolumeRampSet(&soundSlot->ramp, level <= SOUND_LEVEL_MAX ? level : SOUND_LEVEL_MAX, rampStep) >= 0) {
        x3_soundSlotApply(soundSlot);
    }
    return 1;
}

/* Returns the driver status of slot index's voice, or -1 when the slot is not open. */
int x3_soundSlotStatus(int soundSlotNumber) {
    SoundSlot *soundSlot;

    soundSlot = x3_soundSlotGet(soundSlotNumber);
    if (soundSlot == 0) {
        return -1;
    }
    return x3_snd_stream_status(soundSlot->stream);
}

#define SOUND_FRAMES_PER_SECOND 30.0f

/* The play position of slot soundSlotNumber's voice in frames, or -1 when the slot is not open. */
int x3_soundSlotPositionFrames(int soundSlotNumber) {
    SoundSlot *soundSlot;
    unsigned int sampleCount;
    unsigned int sampleRate;

    soundSlot = x3_soundSlotGet(soundSlotNumber);
    if (soundSlot == 0) {
        return -1;
    }
    x3_snd_stream_time(soundSlot->stream, &sampleCount, &sampleRate);
    return zgs_console_div((float)sampleCount, (float)sampleRate) * SOUND_FRAMES_PER_SECOND;
}

/* Clears the loop flag of the driver voice of the sound slot index (the reset half of soundSlotStartFile). */
void x3_soundSlotClearLoopFlag(int soundSlotNumber) {
    SoundSlot *soundSlot;

    soundSlot = x3_soundSlotGet(soundSlotNumber);
    if (soundSlot == 0) {
        return;
    }
    x3_snd_stream_set_loop(soundSlot->stream, 0);
}

/* A buffer size for count entries (at least 2): count * 0xD511 + 0xDD11 rounded down to
 * a 0x800 multiple, plus 0x8200. */
unsigned int x3_soundWorkBufferSize(unsigned int entryCount) {
    if (entryCount < 2) {
        entryCount = 2;
    }
    return (entryCount * 0xD511 + 0xDD11) / 0x800 * 0x800 + 0x8200;
}

/* Gets or sets the work buffer of slot soundSlotNumber (0 for a slot out of range). With a buffer pointer and a
 * zero size it stores the slot's buffer through buffer and returns it; otherwise it stores buffer and bufferSize in
 * the slot and recreates its voice. */
void *x3_soundWorkSource(s32 soundSlotNumber, void *workBuffer, s32 workBufferSize) {
    void *currentBuffer;
    void *requestBuffer;
    s32 isValidSlot;
    s32 requestSize;
    SoundSlot *soundSlot;
    requestBuffer = workBuffer;
    requestSize = workBufferSize;
    isValidSlot = soundSlotNumber >= 0 && soundSlotNumber < 4;
    if (isValidSlot != 0) {
        soundSlot = &x3_gSoundRecordBlock.soundSlotRecords[soundSlotNumber];
        if ((requestBuffer != 0) && (requestSize == 0)) {
            currentBuffer = soundSlot->voiceWork.voiceWorkBuffer;
            *(void **)requestBuffer = currentBuffer;
            return currentBuffer;
        }
        soundSlot->voiceWork.voiceWorkBuffer = (unsigned char *)requestBuffer;
        soundSlot->voiceWork.voiceWorkSize = requestSize;
        x3_soundSlotCreate(soundSlotNumber);
        /* The original returned what its last call left behind. No caller reads it. */
        return 0;
    }
    return 0;
}

/* Passes driverParam to soundVoiceSetSvrFreq on the driver voice of the slot (nothing when the slot is not open). */
void x3_soundSlotSetDriverParam(s32 soundSlotNumber, s32 driverParam) {
    /* The value was the service rate of the original's stream library. The port's players need none. */
    (void)soundSlotNumber;
    (void)driverParam;
}

/* Switched the output of the original's stream library on its IOP side on or off around battle bank loads (two
 * requests whose effect is not known). The port's players need no switch. The first argument is unused. */
void x3_soundDriverSetEnable(s32 unused_arg0, s32 driverEnabled) {
    (void)unused_arg0;
    (void)driverEnabled;
}

/* The same as soundSlotStartFile. */
void x3_soundSlotStartKey(int soundSlotNumber, const char *fileKey) {
    x3_soundSlotStartFile(soundSlotNumber, fileKey);
}

/* Sets the stream mode: enabling sends 0xA0000800 after soundStreamSetMode(0), disabling sends 0xA0000900 after
 * soundStreamSetMode(1). */
void x3_soundDriverSetStreamMode(s32 streamEnable) {
    if (streamEnable != 0) {
        x3_snd_stream_set_mono(0);
        x3_sndf_command(0, 0xA0000800, 0);
        return;
    }
    x3_snd_stream_set_mono(1);
    x3_sndf_command(0, 0xA0000900, 0);
}

int x3_seVolumeRampStep(VolumeRamp *ramp);
void x3_soundEffectReturnWrite(s32 outputVolume);

/* Per frame: steps the ramps of the open sound slots and the output volume ramp, runs the driver
 * services and advances every channel's state.
 * PORT: ramps and channel state counters advance once per logic frame (x3_xglStepRoundTick), while
 * x3_sndf_drain and x3_snd_update run every display frame so audio streams stay fed. */
void x3_soundApplySettings(void) {
    SoundSlot *soundSlot;
    SoundChannelState *channel;
    const int stepTick = x3_xglStepRoundTick();
    int i;
    int level;

    if (stepTick) {
        soundSlot = x3_gSoundRecordBlock.soundSlotRecords;
        for (i = 0; i < 4; i++) {
            if (soundSlot->voiceWork.voiceWorkBuffer != 0) {
                if (x3_seVolumeRampStep(&soundSlot->ramp) >= 0) {
                    x3_soundSlotApply(soundSlot);
                }
            }
            soundSlot++;
        }
        level = x3_seVolumeRampStep(&x3_gSoundRecordBlock.effectReturnRamp);
        if (level >= 0) {
            x3_soundEffectReturnWrite(level * 0x102);
        }
    }
    x3_sndf_drain();
    x3_snd_update();
    if (stepTick) {
        channel = &x3_gSoundRecordBlock.channelStates[1];
        for (i = 1; i < SOUND_CHANNEL_COUNT; i++) {
            if (channel->half != 0) {
                switch (channel->half >> 8) {
                case SOUND_CHANNEL_STARTING: channel->bytes.state++; break;
                case SOUND_CHANNEL_PLAYING:
                    if (channel->half == SOUND_CHANNEL_PLAYING_IDLE) {
                        channel->word = 0;
                    } else if (x3_sndf_playing(i) == 0) {
                        channel->word = 0;
                    }
                    break;
                case SOUND_BANK_MODE_2:
                    x3_sndf_key_off(i);
                    channel->word = SOUND_CHANNEL_PLAYING_IDLE;
                    break;
                }
            }
            channel++;
        }
    }
}

/* Sets the music scale (master_volume) and the three volume levels to full (0x7F). */
void x3_soundSetFullVolume(void) {
    x3_gSoundRecordBlock.master_volume = 0x7F;
    x3_gSoundRecordBlock.volumeLevels[0] = 0x7F;
    x3_gSoundRecordBlock.volumeLevels[1] = 0x7F;
    x3_gSoundRecordBlock.volumeLevels[2] = 0x7F;
}

/* One key/value pair of a layout mode's list; the list ends with key SOUND_PAIR_END. */
typedef struct SoundLayoutPair {
    int key;
    int value;
} SoundLayoutPair;

#define SOUND_PAIR_END -1
#define SOUND_LAYOUT_PAIRS 48

/* The pair table soundSongSetPairTable takes: the keys, then the values. */
typedef struct SoundLayoutPairTable {
    int key[SOUND_LAYOUT_PAIRS];
    int value[SOUND_LAYOUT_PAIRS];
} SoundLayoutPairTable;

/* The pair list of each sound layout mode. */
extern SoundLayoutPair *x3_soundLayoutMemoryPairs[];

/* Song 3 stops the channels with SOUND_STOP_MODE3 (when it starts or ends), other changes with SOUND_STOP_OTHER. */

#define SOUND_STOP_MODE3 -1
#define SOUND_STOP_OTHER -2
/* The songs with a swapped channel bank. */
#define SOUND_BANK_MODE_1 1

/* Switches to the sound layout mode `mode` (which bank slot boundaries apply and how SNDF divides its memory; not a
 * music selection): stops the channels, passes the mode's pair list on as a table and, for the modes with a swapped
 * bank (1, 2 and 4), saves the live bank of the old mode and restores the
 * saved bank for the new one. */
void x3_soundLayoutModeSelect(int mode) {
    SoundLayoutPairTable pairTable;
    SoundLayoutPair *pair;
    int i;

    if (x3_gSoundRecordBlock.layoutMode == mode) {
        return;
    }
    if (mode == SOUND_LAYOUT_MODE_3 || x3_gSoundRecordBlock.layoutMode == SOUND_LAYOUT_MODE_3) {
        x3_soundBankSlotRelease(SOUND_STOP_MODE3);
    } else {
        x3_soundBankSlotRelease(SOUND_STOP_OTHER);
    }
    pair = x3_soundLayoutMemoryPairs[mode];
    memset(&pairTable, 0, sizeof(pairTable));
    for (i = 0; pair->key != SOUND_PAIR_END; i++) {
        pairTable.key[i] = pair->key;
        pairTable.value[i] = pair->value;
        pair++;
    }
    x3_sndf_pair_table(pairTable.key, pairTable.value);
    if (x3_gSoundRecordBlock.layoutMode == SOUND_BANK_MODE_1 || x3_gSoundRecordBlock.layoutMode == SOUND_BANK_MODE_2 ||
        x3_gSoundRecordBlock.layoutMode == SOUND_BANK_MODE_4) {
        for (i = 0; i < SOUND_BANK_CHANNELS; i++) {
            x3_gSoundRecordBlock.channelAssign[SOUND_SAVED_BANK + i] =
                x3_gSoundRecordBlock.channelAssign[SOUND_LIVE_BANK + i];
            x3_gSoundRecordBlock.channelAssign[SOUND_SAVED_BANK + SOUND_BANK_CHANNELS + i] =
                x3_gSoundRecordBlock.channelAssign[SOUND_LIVE_BANK + SOUND_BANK_CHANNELS + i];
            x3_gSoundRecordBlock.channelAssign[SOUND_SAVED_BANK + 2 * SOUND_BANK_CHANNELS + i] =
                x3_gSoundRecordBlock.channelAssign[SOUND_LIVE_BANK + 2 * SOUND_BANK_CHANNELS + i];
        }
    }
    if (mode == SOUND_BANK_MODE_1 || mode == SOUND_BANK_MODE_2 || mode == SOUND_BANK_MODE_4) {
        for (i = 0; i < SOUND_BANK_CHANNELS; i++) {
            x3_gSoundRecordBlock.channelAssign[SOUND_LIVE_BANK + i] =
                x3_gSoundRecordBlock.channelAssign[SOUND_SAVED_BANK + i];
            x3_gSoundRecordBlock.channelAssign[SOUND_LIVE_BANK + SOUND_BANK_CHANNELS + i] =
                x3_gSoundRecordBlock.channelAssign[SOUND_SAVED_BANK + SOUND_BANK_CHANNELS + i];
            x3_gSoundRecordBlock.channelAssign[SOUND_LIVE_BANK + 2 * SOUND_BANK_CHANNELS + i] =
                x3_gSoundRecordBlock.channelAssign[SOUND_SAVED_BANK + 2 * SOUND_BANK_CHANNELS + i];
        }
    }
    x3_gSoundRecordBlock.layoutMode = mode;
}

/* The original installed a vertical blank handler that ran the vertical blank service of its stream library. The
 * port's players are serviced by soundApplySettings (x3_snd_update) and by the bank's output, so nothing installs
 * this any more. It does nothing. */
int x3_soundVSyncCallback(void) {
    return 0;
}

/* Recreates the ADX player of slot soundSlotNumber: gives back the old one, takes one when the slot has a work
 * buffer and applies the volume. A slot without a buffer has no player. The original's stream library also took the
 * buffer, a reload count of 30 sectors and a service rate of 1. The port's players read their files by themselves
 * and need none of them: the buffer only marks the slot open, as the game's own code reads it. */
void x3_soundSlotCreate(int soundSlotNumber) {
    SoundSlot *soundSlot;

    soundSlot = &x3_gSoundRecordBlock.soundSlotRecords[soundSlotNumber];
    if (soundSlot->stream != 0) {
        x3_snd_stream_destroy(soundSlot->stream);
    }
    if (soundSlot->voiceWork.voiceWorkBuffer == 0) {
        soundSlot->stream = 0;
        return;
    }
    soundSlot->stream = x3_snd_stream_create();
    /* Slot 0 plays the music, slot 1 the spoken lines and the sound tracks of events. */
    x3_snd_stream_set_group(soundSlot->stream, soundSlotNumber == 0   ? ZA_GROUP_MUSIC
                                               : soundSlotNumber == 1 ? ZA_GROUP_VOICES
                                                                      : ZA_GROUP_NONE);
    x3_soundSlotSetVolume(soundSlotNumber, -1, 0);
}

/* Creates the voice of every sound slot. */
void x3_soundSlotsCreateAll(void) {
    int soundSlotNumber;

    for (soundSlotNumber = 0; soundSlotNumber < 4; soundSlotNumber++) {
        x3_soundSlotCreate(soundSlotNumber);
    }
}

#define SOUND_IOP_WORK_SIZE 0x35100
#define SOUND_IOP_WORK_ADDRESS 0x1D9000
/* No layout mode set yet. */
#define SOUND_LAYOUT_NONE 0xFF
/* The command the setup sends with the argument 0x7D. Its effect is not known. */
#define SOUND_SETUP_COMMAND 0xA0320000u
#define SOUND_SETUP_ARGUMENT 0x7D
/* The mix routing of both cores (the bits of the sound library's mix register): voices dry and to the reverb on
 * both cores, the external input dry and to the reverb on core 0 and dry on core 1, the stream input dry on core 1. */
#define SOUND_CORE0_MIX 0xFF0
#define SOUND_CORE1_MIX 0xFCC

static unsigned char sSoundDriverWork[18265];

/* The sound driver setup: no layout mode, the sound system with the driver's work sizes, mode 0 at full volume,
 * every channel assignment, channel state and slot record cleared, then the routing of both cores. The original
 * also set up its stream library and installed a vertical blank handler for it, which the port's players do not
 * need. */
void x3_soundDriverSetup(void) {
    int channel;
    int slot;

    x3_gSoundRecordBlock.layoutMode = SOUND_LAYOUT_NONE;
    if (x3_snd_init() != 0) {
        zlog_write(zlog_channel("x3.sound"), ZLOG_ERROR, "the sound system cannot start, the game runs silent");
    }
    x3_sndf_setup(SOUND_IOP_WORK_SIZE, SOUND_IOP_WORK_ADDRESS);
    x3_sndf_start();
    x3_sndf_command(0, SOUND_SETUP_COMMAND, SOUND_SETUP_ARGUMENT);
    x3_soundLayoutModeSelect(0);
    x3_soundSetFullVolume();
    x3_gSoundRecordBlock.channelAssign[0] = 0;
    /* Channels below SOUND_RANGE_IDS have a voice the setup switches on. */
    for (channel = 1; channel < SOUND_RANGE_IDS; channel++) {
        x3_gSoundRecordBlock.channelAssign[channel] = 0;
        x3_sndf_enable(channel, 1);
    }
    for (; channel < SOUND_ASSIGN_COUNT; channel++) {
        x3_gSoundRecordBlock.channelAssign[channel] = 0;
    }
    for (channel = 1; channel < SOUND_CHANNEL_COUNT; channel++) {
        x3_gSoundRecordBlock.channelStates[channel].word = 0;
    }
    for (slot = 0; slot < SOUND_BANK_MODE_4; slot++) {
        x3_gSoundRecordBlock.soundSlotRecords[slot].voiceWork.voiceWorkBuffer = 0;
        x3_gSoundRecordBlock.soundSlotRecords[slot].voiceWork.voiceWorkSize = 0;
        x3_gSoundRecordBlock.soundSlotRecords[slot].stream = 0;
    }
    x3_gSoundRecordBlock.driver_work = sSoundDriverWork;
    x3_snd_core_mix(0, SOUND_CORE0_MIX);
    x3_snd_core_mix(1, SOUND_CORE1_MIX);
}

/* .data: the tables and the sound block (gSoundRecordBlock, 0x670 bytes at its splat label) in address order. */
unsigned char x3_soundBankSlotBounds[8] = {0, 1, 1, 2, 1, 0, 0, 0};

unsigned char x3_soundBankGroups[16] = {7, 13, 14, 15, 16, 17, 18, 21, 0, 0, 0, 0, 0, 0, 0, 0};

/* The group table has 56 entries, and soundCueStart reads it for every number below 0x40. Numbers 56 to 63 read the
 * first bytes of soundLayoutMemoryPairs, which followed it: the two pointers 0x004C6D20 and 0x004C6DD8 of the
 * original, little endian. Those eight bytes are the last entries here, so the numbers keep the groups they had
 * (59 and 63 stop every other cue, as group 0 does). */
unsigned char x3_soundCueGroupTable[SOUND_CUE_GROUP_SLOTS] = {
    0,  1,  5,  1,  2, 2,  1,  1, 1, 2, 1, 0, 2,    2,    1,    2,    2,    2,    2,    4,   0, 0,
    5,  3,  3,  3,  0, 3,  3,  3, 3, 0, 6, 6, 7,    7,    7,    7,    6,    7,    8,    9,   7, 10,
    11, 11, 11, 11, 0, 12, 13, 0, 0, 0, 0, 0, 0x20, 0x6D, 0x4C, 0x00, 0xD8, 0x6D, 0x4C, 0x00};

/* The key and value pairs of the layout modes: the table bytes and the sample bytes of each bank slot, from slot 0
 * on, ended by a key of -1. The original kept them in the data of xgl_jpeg.c (rows of imm1_4 from word 24 on). */
static SoundLayoutPair sSoundPairsMode0[] = {
    {18432, 0x60000}, {14336, 0},    {15360, 0},       {8128, 0},     {24576, 0x3A000},   {24576, 0x3A000},
    {24576, 0x3A000}, {1024, 12288}, {1152, 18432},    {1152, 18432}, {1152, 18432},      {1152, 18432},
    {1152, 18432},    {1152, 18432}, {4096, 45056},    {8192, 0},     {8192, 0},          {20480, 0x40000},
    {64, 0},          {64, 0},       {36224, 0x62000}, {2048, 0},     {SOUND_PAIR_END, 0}};
static SoundLayoutPair sSoundPairsMode1[] = {{18432, 0x60000},   {14336, 0},       {15360, 0},       {8128, 0},
                                             {24576, 0x3A000},   {24576, 0x3A000}, {24576, 0x3A000}, {4096, 0x20000},
                                             {16384, 0x20000},   {16384, 0x20000}, {16384, 0x20000}, {32768, 0x4B000},
                                             {SOUND_PAIR_END, 0}};
static SoundLayoutPair sSoundPairsMode2[] = {{18432, 0x60000},   {14336, 0},       {15360, 0},       {8128, 0},
                                             {24576, 0x3A000},   {24576, 0x3A000}, {24576, 0x3A000}, {4096, 0x20000},
                                             {24576, 0x30000},   {24576, 0x30000}, {0, 0},           {32768, 0x4B000},
                                             {SOUND_PAIR_END, 0}};
static SoundLayoutPair sSoundPairsMode4[] = {
    {18432, 0x60000}, {14336, 0},       {15360, 0}, {8128, 0}, {24576, 0x3A000}, {24576, 0x3A000},   {24576, 0x3A000},
    {4096, 0x20000},  {49152, 0x60000}, {0, 0},     {0, 0},    {32768, 0x4B000}, {SOUND_PAIR_END, 0}};
static SoundLayoutPair sSoundPairsMode3[] = {{18432, 0x60000}, {14336, 0},      {15360, 0},         {8128, 0},
                                             {11264, 0x79000}, {6144, 0},       {12288, 0},         {2048, 0},
                                             {4096, 0},        {0, 0},          {8192, 0x30000},    {8192, 0x30000},
                                             {8192, 0x30000},  {8192, 0x30000}, {SOUND_PAIR_END, 0}};

SoundLayoutPair *x3_soundLayoutMemoryPairs[] = {
    sSoundPairsMode0, sSoundPairsMode1, sSoundPairsMode2, sSoundPairsMode3, sSoundPairsMode4, 0,
};

SoundRecordBlock x3_gSoundRecordBlock = {0};

char x3_gSoundPlaylistKeyPool[1024] = {0};

volatile int x3_xglIntcSlotMap[12] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0};

/* .sdata: the timer accumulator of xgl_intc.c's VIF1 handler (used by other TUs). */
int x3_intrTimerActive = 0;

int x3_intrTimerStart = 0;

int x3_intrTimerAccum = 0;

/* .bss, autobss: the uninitialized data of this file, in address order. */
u8 x3_gSoundDriverScratchArea[423];
u64 x3_gSoundDriverWorkWordsA[8192];
u64 x3_gSoundDriverWorkWordsB[5856];
u64 x3_gIoRpcCallBlock[6];
