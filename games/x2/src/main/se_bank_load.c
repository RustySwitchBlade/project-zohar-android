#include "common.h"
#include "main/se_bank_load.h"
#include "main/sound_driver.h"
#include "main/xgl_2.h"
#include "main/xgl_cd.h"
#include "x2_sound.h"

extern const char adxPathPrefixString[];
extern unsigned char seSongNumber[];

#define SE_PATH_MAX 256
#define SE_BANK_SLOT_COUNT 24

/* Loads the bank `name` of `directory` into `slot`: clears the slot, looks up <directory><name>.vsf
 * and gives the driver that file with `bank_address` (0 lets the driver choose the place), then the
 * .prj file. The original gave the driver the first disc sector of each file; here the driver
 * reads the file by its path. Returns the size of the .vsf file, 0 for a slot out of range or no
 * name, or the negative result of the failing step. */
int x2_seBankLoadFile(int slot, const char *name, const char *directory, int bank_address) {
    CdFilePosition record;
    char path[SE_PATH_MAX];
    const char *source;
    char *destination;
    int result;
    int size;

    if (slot < 0 || slot >= SE_BANK_SLOT_COUNT) {
        return 0;
    }
    x2_snd_bank_free(slot);
    if (name == 0) {
        return 0;
    }
    source = directory;
    destination = path;
    while (*source != 0) {
        *destination = *source;
        destination++;
        source++;
    }
    source = name;
    while (*source != 0) {
        *destination = *source;
        destination++;
        source++;
    }
    destination[0] = '.';
    destination[1] = 'v';
    destination[2] = 's';
    destination[3] = 'f';
    destination[4] = 0;
    result = x2_xglCdGetFileData(path, &record);
    if (result < 0) {
        return result;
    }
    size = record.size_bytes;
    /* The original had one load for a given address and one that let the driver choose; the
     * driver here takes 0 for the second. */
    result = x2_snd_bank_load_vsf_file(slot, path, (unsigned int)bank_address);
    if (result < 0) {
        return result;
    }
    destination[1] = 'p';
    destination[2] = 'r';
    destination[3] = 'j';
    x2_xglCdGetFileData(path, &record);
    x2_snd_bank_load_prj_file(slot, path);
    return size;
}

const char *x2_seBankDirectory = "sound\\vsf\\";

/* Loads the bank `name` into `slot`, its files taken from the global directory seBankDirectory.
 * `bank_address` is the bank's start address in sound memory (seBankAddressTable in res_get_path.c
 * gives one per slot); 0 loads without an address. */
int x2_seBankLoad(int slot, const char *name, int bank_address) {
    return x2_seBankLoadFile(slot, name, x2_seBankDirectory, bank_address);
}

/* Loads the bank `name` into `slot` with no bank size. */
int x2_seBankLoadDefault(int slot, const char *name) {
    return x2_seBankLoad(slot, name, 0);
}

/* The memory form of seBankLoadFile: `vsf` and `prj` are the two bank files already in memory.
 * The driver reads their sizes from their headers. */
int x2_seBankLoadMemory(int slot, void *vsf, void *prj, int bank_address) {
    int result;

    if (slot < 0 || slot >= SE_BANK_SLOT_COUNT) {
        return 0;
    }
    x2_snd_bank_free(slot);
    if (vsf == 0) {
        return 0;
    }
    if (prj == 0) {
        return 0;
    }
    /* 0 lets the driver choose the place, as the original's second load function did. */
    result = x2_snd_bank_load_vsf(slot, vsf, 0, (unsigned int)bank_address);
    if (result < 0) {
        return result;
    }
    return x2_snd_bank_load_prj(slot, prj, 0);
}

/* A negative volume or level: the default one. */
#define SE_VOLUME_DEFAULT (-1)
/* soundCtrl.song when the song name does not start with three digits. */
#define SE_SONG_NONE 0xFF
/* A `packed` song id above this value loads the bank only, not the .mid file. */
#define SE_BGM_ID_MAX 0xFFFF

const char *x2_seMidiDirectory = "sound\\smf\\";

/* Loads the song `name` (three digits) from seMidiDirectory: its bank into slot 0, then, for a
 * `packed` id up to SE_BGM_ID_MAX, the .mid file, and records the song number (SE_SONG_NONE when
 * the name does not start with three digits). With no name it returns what the bank load returned. */
int x2_seBgmLoad(int packed, const char *name, int bank_address) {
    CdFilePosition record;
    char path[SE_PATH_MAX];
    const char *source;
    char *destination;
    int result;
    int bank_only;

    bank_only = packed > SE_BGM_ID_MAX;
    if (!bank_only) {
        x2_snd_sequence_free(packed);
    }
    result = x2_seBankLoadFile(0, name, x2_seMidiDirectory, bank_address);
    if (name == 0) {
        return result;
    }
    if (bank_only) {
        return 0;
    }
    source = x2_seMidiDirectory;
    destination = path;
    while (*source != 0) {
        *destination = *source;
        destination++;
        source++;
    }
    source = name;
    /* if + do/while: the original tests the first character apart and loads each one once */
    if (*source != 0) {
        do {
            *destination = *source;
            destination++;
            source++;
        } while (*source != 0);
    }
    destination[0] = '.';
    destination[1] = 'm';
    destination[2] = 'i';
    destination[3] = 'd';
    destination[4] = 0;
    x2_xglCdGetFileData(path, &record);
    result = x2_snd_sequence_load_file(packed, path);
    x2_soundCtrl.song = SE_SONG_NONE;
    if ((name[0] & 0xF0) == '0' && (name[1] & 0xF0) == '0' && (name[2] & 0xF0) == '0') {
        x2_soundCtrl.song = (name[0] & 0xF) * 100 + (name[1] & 0xF) * 10 + (name[2] & 0xF);
    }
    return result;
}

/* Loads song `name` (three digits, then .mid) with no bank size. */
void x2_seBgmLoadDefault(int packed, const char *name) {
    x2_seBgmLoad(packed, name, 0);
}

/* The memory form of seBgmLoad: frees sequence `first`, loads the bank from the files `vsf` and
 * `prj` already in memory into slot 0 and, when `smf` is set, loads that MIDI file as sequence
 * `first`. No code of the game calls it. */
void x2_seBgmLoadMemory(int first, const void *smf, void *vsf, void *prj, int bank_address) {
    x2_snd_sequence_free(first);
    x2_seBankLoadMemory(0, vsf, prj, bank_address);
    if (smf != 0) {
        x2_snd_sequence_load(first, smf, 0);
    }
}

typedef struct SeSongLevel {
    unsigned char song;
    unsigned char level;
} SeSongLevel;

/* Sets the depth of effect unit 1 to the level the table gives for the current
 * song; songs that are not listed keep the level they have. */
void x2_seBgmSetSongLevel(void) {
    SeSongLevel table[] = {
        {203, 0},  {202, 80},  {201, 80},  {111, 90},  {110, 90},  {109, 100}, {108, 90}, {107, 100},
        {106, 70}, {105, 100}, {104, 100}, {103, 100}, {102, 115}, {101, 100}, {17, 100}, {16, 100},
        {15, 100}, {14, 100},  {13, 100},  {12, 100},  {11, 110},  {10, 100},  {9, 100},  {8, 80},
        {7, 70},   {6, 70},    {5, 90},    {4, 100},   {3, 80},    {2, 105},   {1, 90},   {0, 0},
    };
    SeSongLevel *entry;

    for (entry = table; entry->song != 0; entry++) {
        if (x2_soundCtrl.song == entry->song) {
            x2_snd_set_effect_volume(1, entry->level);
            break;
        }
    }
}

/* `packed`: the high 16 bits select the mode, the low 16 bits are the id.
 * `name` is the song name for seBgmLoad; a non-null name also starts playback. SE_BGM_START sets the
 * default volume afterwards, SE_BGM_START_KEEP_VOLUME keeps it; SE_BGM_BANK loads the bank only,
 * unmutes and fades the default volume in. seBgmLoad gets the id plus SE_BGM_LOAD_OFFSET. */
#define SE_BGM_START 0
#define SE_BGM_BANK 1
#define SE_BGM_START_KEEP_VOLUME 2
#define SE_BGM_LOAD_OFFSET 0x100
/* Above SE_BGM_ID_MAX: seBgmLoad loads the bank only. */
#define SE_BGM_BANK_ONLY 0x10000
#define SE_BGM_FADE_STEP 16
void x2_seBgmPlay(int packed, const char *name, int bank_address) {
    int *mode_ref;
    int mode;
    int id;
    int next_id;

    id = packed;
    mode = id >> 16;
    id &= 0xffff;
    next_id = id + SE_BGM_LOAD_OFFSET;
    switch (mode) {
    case SE_BGM_START_KEEP_VOLUME:
    case SE_BGM_START:
        x2_snd_sequence_stop(0, id);
        x2_snd_set_effect_volume(1, 0);
        mode_ref = &mode;
        x2_seBgmLoad(next_id, name, bank_address);
        if (name != 0) {
            x2_seBgmStart(id, next_id);
            /* the address taken here makes this test reload mode */
            if (*mode_ref == SE_BGM_START) {
                x2_seVolumeSet(SE_VOLUME_DEFAULT, 0);
                return;
            }
        }
        return;

    case SE_BGM_BANK:
        x2_seBgmLoad(SE_BGM_BANK_ONLY + SE_BGM_LOAD_OFFSET + id, name, bank_address);
        if (name != 0) {
            x2_seVolumeSet(0, 0);
            x2_seSetMuted(id, 0);
            x2_seVolumeSet(SE_VOLUME_DEFAULT, SE_BGM_FADE_STEP);
            x2_seBgmSetSongLevel();
        }
        break;
    }
}

/* Packed driver messages: a MIDI status byte (with the channel) in bits 8..15, the first data
 * byte in bits 16..23, the second in bits 24..30. */
#define SE_MSG_NOTE_OFF 0x8000
#define SE_MSG_NOTE_ON 0x9000
#define SE_MSG_CONTROL_CHANGE 0xB000
#define SE_MSG_PROGRAM_CHANGE 0xC000
#define SE_MSG_PITCH_BEND 0xE000
#define SE_MSG_CHANNEL(channel) ((channel) << 8)
#define SE_MSG_DATA1(value) ((value) << 16)
#define SE_MSG_DATA2(value) ((value) << 24)
#define SE_MSG_CONTROL(controller, value) (SE_MSG_CONTROL_CHANGE | SE_MSG_DATA1(controller) | SE_MSG_DATA2(value))
#define SE_CONTROLLER_BANK 0x00
#define SE_CONTROLLER_MODULATION 0x01
#define SE_CONTROLLER_DATA_ENTRY 0x06
#define SE_CONTROLLER_VOLUME 0x07
#define SE_CONTROLLER_PAN 0x0A
#define SE_CONTROLLER_EXPRESSION 0x0B
#define SE_CONTROLLER_REVERB 0x5B
#define SE_PAN_CENTRE 0x40
/* A packed voice id: slot in bits 24..30, MIDI channel in bits 0..3, note in bits 0..6. */
#define SE_VOICE_SLOT(packed) (((packed) >> 24) & 0x7F)
#define SE_VOICE_CHANNEL(packed) ((packed) & 0xF)
#define SE_VOICE_NOTE(packed) ((packed) & 0x7F)
/* Default volume by slot in seVoiceStart: slots 1 and 2 (below SE_VOICE_SLOT_LEVELLED) play at
 * SOUND_LEVEL_MAX, SE_VOICE_SLOT_MASTER_LEVEL at the default master level. */
#define SE_VOICE_SLOT_LEVELLED 3
#define SE_VOICE_SLOT_MASTER_LEVEL 7
/* seTonePlay: a value above SE_TONE_PLAIN_MAX also carries a volume and a pan. */
#define SE_TONE_PLAIN_MAX 0xFFFFFF
#define SE_TONE_BANK(packed) ((packed) & 0x7F)
#define SE_TONE_VOLUME(packed) (((packed) >> 16) & 0x7F)
#define SE_TONE_PAN(packed) (((packed) >> 8) & 0x7F)
#define SE_CHANNEL_COUNT 16
/* Song 6 gets its own setup of MIDI channel 1 before it starts. */
#define SE_SONG_WITH_CHANNEL_SETUP 6
#define SE_SETUP_CHANNEL SE_MSG_CHANNEL(1)

/* Starts song `id` (loaded as `next_id` by seBgmLoad): resets the 16 channels, gives song
 * SE_SONG_WITH_CHANNEL_SETUP its own setup of MIDI channel 1, then starts playback and returns the driver's reply. */
int x2_seBgmStart(int id, int next_id) {
    int i;

    for (i = 0; i < SE_CHANNEL_COUNT; i++) {
        x2_snd_channel_reset(0, i);
    }
    if (x2_soundCtrl.song == SE_SONG_WITH_CHANNEL_SETUP) {
        x2_snd_midi(0, SE_SETUP_CHANNEL | SE_MSG_PITCH_BEND | SE_MSG_DATA2(0x3F));
        x2_snd_midi(0, SE_SETUP_CHANNEL | SE_MSG_CONTROL(SE_CONTROLLER_MODULATION, 0));
        x2_snd_midi(0, SE_SETUP_CHANNEL | SE_MSG_CONTROL(SE_CONTROLLER_DATA_ENTRY, 0));
        x2_snd_midi(0, SE_SETUP_CHANNEL | SE_MSG_CONTROL(SE_CONTROLLER_VOLUME, 0x41));
        x2_snd_midi(0, SE_SETUP_CHANNEL | SE_MSG_CONTROL(SE_CONTROLLER_PAN, 0x5A));
        x2_snd_midi(0, SE_SETUP_CHANNEL | SE_MSG_CONTROL(SE_CONTROLLER_REVERB, 0x7F));
        x2_snd_midi(0, SE_SETUP_CHANNEL | SE_MSG_CONTROL(SE_CONTROLLER_BANK, 0));
        x2_snd_midi(0, SE_SETUP_CHANNEL | SE_MSG_PROGRAM_CHANGE | SE_MSG_DATA1(6));
    }
    return x2_snd_sequence_play(0, next_id, id, 1);
}

void x2_seBgmStop(void) {
    x2_snd_sequence_stop_all();
    x2_snd_set_effect_type(1, 0);
    x2_snd_set_effect_volume(1, 0);
}

void x2_seSetMuted(int player_id, int flag) {
    x2_snd_sequence_pause(player_id, flag);
    x2_soundSetMuted(flag);
    if (flag != 0) {
        x2_snd_set_effect_volume(1, 0);
        return;
    }
    x2_seBgmSetSongLevel();
}

/* Starts the master volume ramp toward level (negative: the default level), scaled by the master
 * volume and clamped to SOUND_LEVEL_MAX; applies the level at once when the ramp returns one. */
void x2_seVolumeSet(int level, int step) {
    int status;

    if (level < 0) {
        level = x2_soundCtrl.master_level;
    }
    level = level * x2_soundCtrl.master_volume / SOUND_LEVEL_MAX;
    status = x2_seVolumeRampSet(&x2_soundCtrl.master_ramp, level <= SOUND_LEVEL_MAX ? level : SOUND_LEVEL_MAX, step);
    if (status >= 0) {
        x2_snd_set_unit_volume(0, status);
    }
}

/* Starts `voice` at the default volume and centre pan. */
void x2_seVoiceStartDefault(int voice) {
    x2_seVoiceStart(voice, SE_VOLUME_DEFAULT, SE_PAN_CENTRE);
}

/* The driver unit a voice slot plays on: slots 3 and 4 have their own units (SE_GROUP_OF_SLOT_3 and
 * SE_GROUP_OF_SLOT_4), every other slot shares unit SE_GROUP_VOICE. */
#define SE_VOICE_SLOT_3 3
#define SE_VOICE_SLOT_4 4
#define SE_GROUP_OF_SLOT_3 2
#define SE_GROUP_OF_SLOT_4 3
#define SE_GROUP_VOICE 4
/* seTonePlay's unit. */
#define SE_GROUP_TONE 1

int x2_seVoiceSlotUnit(int slot) {
    int group;

    switch (slot) {
    case SE_VOICE_SLOT_3: group = SE_GROUP_OF_SLOT_3; break;
    case SE_VOICE_SLOT_4: group = SE_GROUP_OF_SLOT_4; break;
    default: group = SE_GROUP_VOICE; break;
    }
    return group;
}

/* x2_snd_midi_queue queues one packed message for a unit. It returns 0, or -1 when the queue is
 * full; the callers here do not use the result, as in the original. */

/* Starts `voice` (bits 24..30: slot, bits 0..3: channel, bits 0..6: note) on the
 * slot's unit: bank select (the slot), pan, expression, program 0, note on. A negative
 * volume takes the default of the slot (slots 1 and 2: SOUND_LEVEL_MAX, slot 7: the default
 * master level, every other slot: the default voice level); the volume is then scaled by the
 * master volume. */
void x2_seVoiceStart(int voice, int volume, int pan) {
    int slot = SE_VOICE_SLOT(voice);
    int channel = SE_MSG_CHANNEL(SE_VOICE_CHANNEL(voice));
    int note = SE_VOICE_NOTE(voice);
    int group = x2_seVoiceSlotUnit(slot);

    if (volume < 0) {
        volume = x2_soundCtrl.voice_level;
        if (slot != 0) {
            if (slot >= SE_VOICE_SLOT_LEVELLED) {
                if (slot == SE_VOICE_SLOT_MASTER_LEVEL) {
                    volume = x2_soundCtrl.master_level;
                }
            } else {
                volume = SOUND_LEVEL_MAX;
            }
        }
    }
    volume = volume * x2_soundCtrl.master_volume / SOUND_LEVEL_MAX;
    if (volume > SOUND_LEVEL_MAX) {
        volume = SOUND_LEVEL_MAX;
    }
    x2_snd_midi_queue(group, channel | SE_MSG_CONTROL(SE_CONTROLLER_BANK, slot));
    x2_snd_midi_queue(group,
                      channel | SE_MSG_DATA2(pan) | SE_MSG_CONTROL_CHANGE | SE_MSG_DATA1(SE_CONTROLLER_PAN));
    x2_snd_midi_queue(
        group, channel | SE_MSG_DATA2(volume) | SE_MSG_CONTROL_CHANGE | SE_MSG_DATA1(SE_CONTROLLER_EXPRESSION));
    x2_snd_midi_queue(group, channel | SE_MSG_PROGRAM_CHANGE);
    x2_snd_midi_queue(group, channel | SE_MSG_DATA1(note) | SE_MSG_NOTE_ON | SE_MSG_DATA2(SOUND_LEVEL_MAX));
}

/* Sets pan and volume of a playing `voice` (a negative volume: the default voice level, scaled by
 * the master volume). */
void x2_seVoiceSetPanVolume(int voice, int volume, int pan) {
    int channel = SE_MSG_CHANNEL(SE_VOICE_CHANNEL(voice));
    int group = x2_seVoiceSlotUnit(SE_VOICE_SLOT(voice));

    if (volume < 0) {
        volume = x2_soundCtrl.voice_level;
    }
    volume = volume * x2_soundCtrl.master_volume / SOUND_LEVEL_MAX;
    if (volume > SOUND_LEVEL_MAX) {
        volume = SOUND_LEVEL_MAX;
    }
    x2_snd_midi_queue(group,
                      channel | SE_MSG_DATA2(pan) | SE_MSG_CONTROL_CHANGE | SE_MSG_DATA1(SE_CONTROLLER_PAN));
    x2_snd_midi_queue(
        group, channel | SE_MSG_DATA2(volume) | SE_MSG_CONTROL_CHANGE | SE_MSG_DATA1(SE_CONTROLLER_EXPRESSION));
}

/* For `voice` (bits 24..30: slot, bits 0..3: channel, bits 0..6: note), sends an expression
 * control change, a program change and a note off to the slot's unit. */
void x2_seVoiceStop(int voice) {
    int group = x2_seVoiceSlotUnit(SE_VOICE_SLOT(voice));
    int channel = SE_VOICE_CHANNEL(voice);

    /* shifted in a second step: the one-step form takes other registers */
    channel = SE_MSG_CHANNEL(channel);
    x2_snd_midi_queue(group, channel | SE_MSG_CONTROL_CHANGE | SE_MSG_DATA1(SE_CONTROLLER_EXPRESSION));
    /* voice is reused for the note; where this statement stands sets the first call's argument order */
    voice = SE_VOICE_NOTE(voice);
    x2_snd_midi_queue(group, channel | SE_MSG_PROGRAM_CHANGE);
    channel |= SE_MSG_DATA1(voice);
    x2_snd_midi_queue(group, channel | SE_MSG_NOTE_OFF);
}

/* seBendDisabled: nonzero turns the random pitch bend of seTonePlay off.
 * seNextChannel: counts the calls; its low four bits pick the MIDI channel. */
static unsigned char seBendDisabled;
static unsigned char seNextChannel;

/* Plays bank `packed & 0x7F` on unit 1, on the next channel in turn, with a random pitch
 * bend and one of two notes. A value above 0xFFFFFF also carries the volume (bits 16..22) and the
 * pan (bits 8..14). A negative value only sets seBendDisabled (to packed + 1). */
void x2_seTonePlay(int packed) {
    int channel;
    int random;
    int bend;
    int note;
    int volume;
    int pan;

    if (packed < 0) {
        seBendDisabled = packed + 1;
        return;
    }
    pan = SE_PAN_CENTRE;
    channel = SE_MSG_CHANNEL(SE_VOICE_CHANNEL(seNextChannel++));
    random = x2_xglSRand();
    bend = (random >> 1) & 0x7F;
    if (seBendDisabled != 0) {
        bend = 0;
    }
    note = (random & 1) + 1;
    volume = x2_soundCtrl.voice_level;
    if (packed > SE_TONE_PLAIN_MAX) {
        volume = SE_TONE_VOLUME(packed);
        pan = SE_TONE_PAN(packed);
    }
    /* packed is reused for the bank number */
    packed = SE_TONE_BANK(packed);
    volume = volume * x2_soundCtrl.master_volume / SOUND_LEVEL_MAX;
    if (volume > SOUND_LEVEL_MAX) {
        volume = SOUND_LEVEL_MAX;
    }
    x2_snd_midi_queue(SE_GROUP_TONE, channel | SE_MSG_DATA2(bend) | SE_MSG_PITCH_BEND);
    x2_snd_midi_queue(SE_GROUP_TONE, channel | SE_MSG_DATA2(packed) | SE_MSG_CONTROL_CHANGE);
    x2_snd_midi_queue(SE_GROUP_TONE,
                      channel | SE_MSG_DATA2(pan) | SE_MSG_CONTROL_CHANGE | SE_MSG_DATA1(SE_CONTROLLER_PAN));
    x2_snd_midi_queue(SE_GROUP_TONE,
                      channel | SE_MSG_DATA2(volume) | SE_MSG_CONTROL_CHANGE | SE_MSG_DATA1(SE_CONTROLLER_EXPRESSION));
    x2_snd_midi_queue(SE_GROUP_TONE, channel | SE_MSG_PROGRAM_CHANGE);
    x2_snd_midi_queue(SE_GROUP_TONE, channel | SE_MSG_DATA1(note) | SE_MSG_NOTE_ON | SE_MSG_DATA2(SOUND_LEVEL_MAX));
}

static unsigned short HddActive;
