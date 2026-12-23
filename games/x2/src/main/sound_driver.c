#include "common.h"
#include "shared.h"
#include "main/sound_driver.h"
#include "main/control_entry.h"
#include "main/xgl_thread.h"
#include "x2_sound.h"

/* Sound driver layer of main/sound_driver.c: the sound driver and the stream player of the port
 * (x2_sound.h), started by soundDriverInit. soundCtrl is the control block (main/sound_driver.h).
 * x2_snd_set_unit_volume(unit, level) sets a unit's level; unit 0 is the master. */

/* soundSetDefaults: master volume, default master, voice and slot levels. */
#define SOUND_DEFAULT_MASTER_VOLUME 0x6E
#define SOUND_DEFAULT_MASTER_LEVEL 0x71
#define SOUND_DEFAULT_VOICE_LEVEL 0x64
#define SOUND_DEFAULT_SLOT_LEVEL 0x64

/* Mutes units 1 to 3, or restores them to full level. */
void x2_soundSetMuted(int muted) {
    if (muted != 0) {
        x2_snd_set_unit_volume(1, 0);
        x2_snd_set_unit_volume(2, 0);
        x2_snd_set_unit_volume(3, 0);
        return;
    }
    x2_snd_set_unit_volume(1, SOUND_LEVEL_MAX);
    x2_snd_set_unit_volume(2, SOUND_LEVEL_MAX);
    x2_snd_set_unit_volume(3, SOUND_LEVEL_MAX);
}

/* Silences every unit of the driver. The original returned the driver's reply, which no caller
 * reads; this returns 0. */
int x2_soundDriverReset(void) {
    x2_snd_all_sound_off();
    return 0;
}

/* PORT: silences every unit of the driver except active non-sequence voices of (unit, slot, note). */
int x2_soundDriverResetKeepVoice(int unit, int slot, int note) {
    x2_snd_all_sound_off_except_voice(unit, slot, note);
    return 0;
}

/* PORT: silences every unit of the driver except an active cutscene/FMV skip confirmation SFX
 * (CFE_PAUSE_SOUND / MOVIE_SE_PAUSE: 0x2000011 -> unit 4, slot 2, note 0x11) so fast PC ZPK
 * loads do not cut it off prematurely. */
int x2_soundDriverResetKeepSkipSe(void) {
    return x2_soundDriverResetKeepVoice(4, 2, 0x11);
}

/* Sets the loop flag of the stream player of slot index (0 or 1), then starts the ADX file at the
 * game path `path` on it. The original passed a key built from the file's start sector and size
 * instead of the path. */
void x2_soundSlotStartFile(int index, const char *path) {
    SoundSlot *slot;

    if (index >= 0 && index < 2) {
        slot = &x2_soundCtrl.slots[index];
        x2_snd_stream_set_loop(slot->stream, 1);
        x2_snd_stream_start_file(slot->stream, path);
    }
}

/* ADX loader: builds "<adxPathPrefix><name with / as \>.adx" and gives the path to slot index with
 * soundSlotStartFile. The original looked the file up and passed its disc position as a key. */
#define ADX_PATH_MAX 256

/* The folder of the ADX files. */
extern const char *x2_adxPathPrefix;
const char *x2_adxPathPrefix = "sound\\adx\\";

void x2_adxSetSlotFile(int index, const char *name) {
    char path[ADX_PATH_MAX];
    const char *source;
    char *destination;
    char character;

    destination = path;
    for (source = x2_adxPathPrefix; *source != 0; source++) {
        *destination++ = *source;
    }
    source = name;
    character = *source++;
    while (character != 0) {
        if (character == '/') {
            character = '\\';
        }
        *destination++ = character;
        character = *source++;
    }
    destination[0] = '.';
    destination[1] = 'a';
    destination[2] = 'd';
    destination[3] = 'x';
    destination[4] = 0;
    x2_soundSlotStartFile(index, path);
}

/* Pauses slot index's stream player at value and keeps the value in ramp.pause_value. */
void x2_soundSlotSetPause(int index, int value) {
    SoundSlot *slot;

    if (index >= 0 && index < 2) {
        slot = &x2_soundCtrl.slots[index];
        x2_snd_stream_pause(slot->stream, value);
        slot->ramp.pause_value = (unsigned char)value;
    }
}

/* Pauses slot index's stream player at value, unless the slot already holds a pause value (ramp.pause_value). */
void x2_soundSlotSetPauseIfNotHeld(int index, int value) {
    SoundSlot *slot;

    if (index >= 0 && index < 2) {
        slot = &x2_soundCtrl.slots[index];
        if (slot->ramp.pause_value != 0) {
            return;
        }
        x2_snd_stream_pause(slot->stream, value);
    }
}

/* Stops the stream player of slot index and pauses it at 0. */
void x2_soundSlotStop(int index) {
    SoundSlot *slot;

    if (index >= 0 && index < 2) {
        slot = &x2_soundCtrl.slots[index];
        x2_snd_stream_stop(slot->stream);
        x2_snd_stream_pause(slot->stream, 0);
    }
}

/* Stops, then reopens, both slots. */
int x2_soundSlotsRestart(void) {
    int index;
    int more;

    index = 0;
    do {
        x2_soundSlotStop(index);
        x2_soundSlotReopen(index);
        index += 1;
        more = index < 2;
    } while (more != 0);
    return more;
}

/* Applies the slot's current ramp level, through the volume curve (an attenuation in tenths of a
 * decibel), to its stream player. Returns 0. */
int x2_soundSlotApply(SoundSlot *slot) {
    int value;

    value = x2_seVolumeCurve(slot->ramp.current);
    x2_snd_stream_set_volume(slot->stream, value);
    return 0;
}

/* Volume of slot index. A negative level takes the default level from the control block; slot 0
 * is scaled by the master volume; the level is clamped to SOUND_LEVEL_MAX before it is applied. */
int x2_soundSlotSetVolume(int index, int level, int extra) {
    SoundSlot *slot;
    int status;

    status = index >= 0 && index < 2;
    if (status != 0) {
        slot = &x2_soundCtrl.slots[index];
        if (level < 0) {
            level = x2_soundCtrl.slot_level;
        }
        if (index == 0) {
            level = level * x2_soundCtrl.master_volume / SOUND_LEVEL_MAX;
        }
        status = x2_seVolumeRampSet(&slot->ramp, level <= SOUND_LEVEL_MAX ? level : SOUND_LEVEL_MAX, extra);
        if (status >= 0) {
            status = x2_soundSlotApply(slot);
        }
    }
    return status;
}

/* Returns the state of slot index's stream player, or -1 for an invalid index. */
int x2_soundSlotStatus(int index) {
    if (index < 0 || index >= 2) {
        return -1;
    }
    return x2_snd_stream_status(x2_soundCtrl.slots[index].stream);
}

/* Returns how often slot index's stream has looped, or -1 for an invalid index. */
int x2_soundSlotLoopCountGet(int index) {
    if (index < 0 || index >= 2) {
        return -1;
    }
    return x2_snd_stream_loop_count(x2_soundCtrl.slots[index].stream);
}

/* The same as soundSlotStartFile. */
void x2_soundSlotStartKey(int index, const char *path) {
    x2_soundSlotStartFile(index, path);
}

/* Stereo (flag set) or mono output. The original's driver call took no argument of its own and
 * found the flag where this function had received it. */
void x2_soundStereoSet(int flag) {
    x2_snd_set_stereo(flag);
    x2_snd_stream_set_mono(flag == 0);
}

/* Flushes the MIDI batch queue while the control block's initialized byte is 0. Nothing sets that byte. */
void x2_soundInitIfNeeded(void) {
    if (x2_soundCtrl.initialized == 0) {
        x2_snd_midi_flush();
    }
}

/* Steps the master volume ramp (unit 0) and the ramps of both slots once per logic frame,
 * applying the levels that changed, then flushes MIDI and services the stream players' reads. */
void x2_soundApplySettings(void) {
    SoundSlot *slot;
    int status;
    int index;

    if (x2_xglStepRoundTick()) {
        status = x2_seVolumeRampStep(&x2_soundCtrl.master_ramp);
        if (status >= 0) {
            x2_snd_set_unit_volume(0, status);
        }
        slot = x2_soundCtrl.slots;
        for (index = 1; index >= 0; index--) {
            if (x2_seVolumeRampStep(&slot->ramp) >= 0) {
                x2_soundSlotApply(slot);
            }
            slot++;
        }
    }
    x2_soundInitIfNeeded();
    x2_snd_update();
}

/* Writes the default volume and levels and sets units 1 to 3 to full level. */
void x2_soundSetDefaults(void) {
    x2_soundCtrl.master_volume = SOUND_DEFAULT_MASTER_VOLUME;
    x2_soundCtrl.master_level = SOUND_DEFAULT_MASTER_LEVEL;
    x2_soundCtrl.voice_level = SOUND_DEFAULT_VOICE_LEVEL;
    x2_soundCtrl.slot_level = SOUND_DEFAULT_SLOT_LEVEL;
    x2_snd_set_unit_volume(1, SOUND_LEVEL_MAX);
    x2_snd_set_unit_volume(2, SOUND_LEVEL_MAX);
    x2_snd_set_unit_volume(3, SOUND_LEVEL_MAX);
}

/* Reopens slot index: gives back the old stream player when there is one, takes a new one and
 * applies the slot's level. The original's stream library also took the slot's work buffer, a
 * service rate (30) and a reload threshold (50 sectors for slot 0, 70 for slot 1); the stream
 * player here reads its file by itself and needs none of them. Returns 0. */
int x2_soundSlotReopen(int index) {
    SoundSlot *slot;

    if (index < 0 || index >= 2) {
        return -1;
    }
    slot = &x2_soundCtrl.slots[index];

    if (slot->stream != 0) {
        x2_snd_stream_destroy(slot->stream);
    }
    slot->stream = x2_snd_stream_create();
    /* Slot 0 plays the background music and the music of events, slot 1 the battle actions' spoken lines
     * and the scripts' streams. */
    x2_snd_stream_set_group(slot->stream, index == 0 ? ZA_GROUP_MUSIC : ZA_GROUP_VOICES);
    x2_soundSlotSetVolume(index, -1, 0);
    return 0;
}

/* Reopens both slots. */
void x2_soundSlotsReopen(void) {
    int unused_local;

    x2_soundSlotReopen(0);
    x2_soundSlotReopen(1);
    unused_local = 0;
    if (unused_local) {
    }
}

/* The work buffers of the two slots, and the part of each the original's stream library used. They
 * are still cut from WorkEnd so that the game's memory after them lies where it did. */
#define SOUND_SLOT0_BUFFER_BYTES 0x30200
#define SOUND_SLOT0_BUFFER_USED 0x301E4
#define SOUND_SLOT1_BUFFER_BYTES 0x3DA00
#define SOUND_SLOT1_BUFFER_USED 0x3D9E4
#define SOUND_CHANNELS 16

/* Driver setup called from InitializeSystem: starts the sound system (x2_snd_init: the voice bank,
 * the output and the driver's tick), gives units 1 and 4 the lowest priority (127) on every channel
 * so BGM (priority 0) takes precedence over SFX during voice stealing,
 * carves the work buffers from WorkEnd, sets the defaults and reopens the slots. The original also
 * installed a vertical blank handler that serviced its stream library; the stream player here runs
 * on the bank's output and on soundApplySettings, so nothing needs that handler. */
void x2_soundDriverInit(void) {
    unsigned char *work;
    int size;
    int channel;

    if (x2_snd_init() != 0) {
        printf("[EE] Failed to bind KORG IOP Sound Driver.\n");
        return;
    }
    for (channel = 0; channel < SOUND_CHANNELS; channel++) {
        x2_snd_set_channel_priority(1, channel, SOUND_LEVEL_MAX);
        x2_snd_set_channel_priority(4, channel, SOUND_LEVEL_MAX);
    }
    x2_soundSetDefaults();
    /* Carve the two voices' work buffers from WorkEnd; size carries the part of each the driver uses. */
    work = x2_WorkEnd;
    x2_soundCtrl.slots[0].create.buffer_size = (size = SOUND_SLOT0_BUFFER_USED);
    x2_soundCtrl.slots[0].create.buffer = work;
    work += SOUND_SLOT0_BUFFER_BYTES;
    x2_soundCtrl.slots[1].create.buffer = work;
    x2_soundCtrl.slots[1].stream = 0;
    size = SOUND_SLOT1_BUFFER_USED;
    work += SOUND_SLOT1_BUFFER_BYTES;
    x2_soundCtrl.initialized = 0;
    x2_soundCtrl.slots[0].stream = 0;
    x2_soundCtrl.slots[1].create.buffer_size = size;
    x2_soundSlotsReopen();
    x2_WorkEnd = work;
}

/* Sound control block (main/sound_driver.h): the song number, default volumes and the two slots, all zero
 * until the driver setup. */
SoundControl x2_soundCtrl = {0};

