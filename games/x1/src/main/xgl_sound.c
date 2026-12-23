#include "common.h"
#include "shared.h"
#include "main/xgl_2.h"
#include "main/xgl_sound.h"
#include "main/control_entry.h"
#include "main/ssd_1.h"
#include "main/ssd_2.h"
#include "main/ssd_3.h"
#include "main/ssd_init.h"
#include "main/xgl_cd.h"
#include "main/xgl_font.h"
#include "main/game_loop_state.h"

#define SOUND_PAN_HALF_TURN 3.1415927f

/* Command ids of the SE packets queued by xglMakeSePacket. */
#define SOUND_SE_PLAY_NORMAL RSSD_CMD_PLAY_EFFECT_NORMAL
#define SOUND_SE_PLAY_PARAM RSSD_CMD_PLAY_EFFECT_PARAM
#define SOUND_SE_STOP RSSD_CMD_STOP_EFFECT
#define SOUND_SE_PLAY_POSITION RSSD_CMD_SET_PLAY_EFFECT_PARAM

/*
 * Size of the sound driver's work area given to SsdInit. The original gave 0x20000 bytes.
 * The driver's records hold pointers, which are twice as wide here, so the area is doubled.
 */
#define SOUND_DRIVER_WORK_BYTES 0x40000
/* Streams are fed to the driver in 4 KiB chunks from a ring of 4 chunks. */
#define SOUND_STREAM_CHUNK 0x1000
#define SOUND_STREAM_CHUNK_SHIFT 12
#define SOUND_STREAM_CHUNKS 4
#define SOUND_STREAM_CHUNK_MASK (SOUND_STREAM_CHUNKS - 1)
#define SOUND_STREAM_BUFFER_BYTES 0x4000
#define SOUND_STREAM_PREFILL_BYTES 0x2000
/* stream_check writes this many silent chunks before it accepts the stream's own data. */
#define SOUND_STREAM_SILENCE_CHUNKS 6
#define SOUND_PITCH_NORMAL 0x1000
#define SOUND_PAN_CENTER 0x40

extern const char x1_animationCharFormat[];

extern void x1_xglSoundSequenceNormal3(int channel, int volume, int time);
void x1_xglMakeSePacket(int command, ...);
int x1_xglSoundSendSed(void *sed, int bank);
static char SoundDataPath[12] = "data\\sound\\";

static unsigned char ext_0[5] = {'.', 'S', 'W', 'D', '\0'};

struct x1_SoundWork x1_SoundWork = {0};

static char SoundEffectPath[5] = "sed\\";

static char SoundSequencePath[5] = "smd\\";

static unsigned char ext_1[5] = {'.', 'S', 'E', 'D', '\0'};

static unsigned char ext_2_004DC350[5] = {'.', 'S', 'M', 'D', '\0'};

static char anim_4_004DC358[4] = {'-', 0x7F, '|', '/'};

const char x1_animationCharFormat[8] = "%c";

static unsigned char StreamBuffer[SOUND_STREAM_BUFFER_BYTES];

static unsigned char count_3;

void x1_xglSoundWaitDma(void) {
    x1_SsdSpuDmaCompleted(0);
}

/*
 * Replaces the wave data of one sound slot: stops what plays there, disposes the
 * old wave bank and loads swd. A negative bank selects a sequence channel.
 * Returns the new handle.
 */
int x1_xglSoundSendSwd(void *swd, int bank) {
    SoundChannelEntry *entry;
    int result;
    int returned;

    if (bank < 0) {
        entry = &x1_SoundWork.channels[-1 - bank];
        if (entry->sequence != SOUND_HANDLE_NONE) {
            x1_SsdStopSequence(entry->sequence);
            do {

            } while (x1_SsdGetResultValue(&result) < 0);
        }
    } else {
        entry = (SoundChannelEntry *)&x1_SoundWork.effect_banks[bank];
        if (entry->sequence != SOUND_HANDLE_NONE) {
            x1_SsdStopEffectFileID(entry->sequence);
            do {

            } while (x1_SsdGetResultValue(&result) < 0);
        }
    }
    if (entry->_unmodeled_00 != SOUND_HANDLE_NONE) {
        x1_SsdDisposeWaveBank(entry->_unmodeled_00);
        do {

        } while (x1_SsdGetResultValue(&result) < 0);
    }
    result = SOUND_HANDLE_NONE;
    if (swd != 0) {
        x1_SsdAddWaveData(swd, 0, 0);
        do {

        } while (x1_SsdGetResultValue(&result) < 0);
        if (result < 0) {
            result = SOUND_HANDLE_NONE;
        }
    }
    returned = result;
    entry->_unmodeled_00 = result;
    return returned;
}

/* Replaces the sequence in channel `bank` with smd, stopping and disposing the old one. Returns the new handle. */
int x1_xglSoundSendSmd2(void *smd, int bank) {
    SoundChannelEntry *entry = &x1_SoundWork.channels[bank];
    int result;

    if (entry->sequence != SOUND_HANDLE_NONE) {
        x1_SsdStopSequence(entry->sequence);
        do {

        } while (x1_SsdGetResultValue(&result) < 0);
        x1_SsdDisposeSequence(entry->sequence);
        do {

        } while (x1_SsdGetResultValue(&result) < 0);
    }
    result = SOUND_HANDLE_NONE;
    if (smd != 0) {
        x1_SsdAddSequenceData(smd);
        do {

        } while (x1_SsdGetResultValue(&result) < 0);
        if (result < 0) {
            result = SOUND_HANDLE_NONE;
        }
    }
    entry->sequence = result;
    return result;
}

void x1_xglSoundSendSmd(void *smd) {
    x1_xglSoundSendSmd2(smd, 0);
}

/* Replaces the effect data of effect bank `bank` with sed, disposing the old one. Returns the new handle. */
int x1_xglSoundSendSed(void *sed, int bank) {
    SoundEffectBankEntry *entry = &x1_SoundWork.effect_banks[bank];
    int result;

    if (entry->file_handle != SOUND_HANDLE_NONE) {
        x1_SsdStopEffectFileID(entry->file_handle);
        do {

        } while (x1_SsdGetResultValue(&result) < 0);
        x1_SsdDisposeEffectData(entry->file_handle);
        do {

        } while (x1_SsdGetResultValue(&result) < 0);
    }
    result = SOUND_HANDLE_NONE;
    if (sed != 0) {
        x1_SsdAddEffectData(sed);
        do {

        } while (x1_SsdGetResultValue(&result) < 0);
        if (result < 0) {
            result = SOUND_HANDLE_NONE;
        }
    }
    entry->file_handle = result;
    return result;
}

/* Reads the wave file `file_name` from the sound data directory into buffer. Returns the read result. */
int x1_xglSoundLoadSwd(const char *file_name, void *buffer) {
    char path[256];
    char *destination = path;
    const char *source = SoundDataPath;

    while (*source != '\0') {
        *destination = *source;
        destination++;
        source++;
    }
    source = file_name;
    while (*source != '\0') {
        *destination = *source;
        destination++;
        source++;
    }
    source = (const char *)ext_0;
    for (;;) {
        *destination = (unsigned char)*source;
        if (((int)(signed char)*destination << 24) == 0) {
            break;
        }
        source++;
        destination++;
    }
    return x1_xglCdReadFile(path, buffer, 0, 0);
}

/* Sends wave and effect data to an effect bank. The wave data is in the sound memory when xglSoundSendSwd
 * returns, so the wait between the two ends at its first test. */
void x1_xglSoundSendEffect(void *swd, void *sed, int bank) {
    x1_xglSoundSendSwd(swd, bank);
    do {

    } while (x1_SsdSpuDmaCompleted(0) != 0);
    x1_xglSoundSendSed(sed, bank);
}

/*
 * Loads the wave and effect files named file_name from the effect directory into
 * effect bank `bank`. Null arguments clear the bank.
 */
void x1_xglSoundLoadEffect(const char *file_name, void *buffer, int bank) {
    char path[256];
    char *destination;
    char *request_destination;
    const char *source;
    const char *name_source;
    const char *request_source;

    if (file_name == 0 || buffer == 0) {
        x1_xglSoundSendSwd(0, bank);
        x1_xglSoundSendSed(0, bank);
        return;
    }
    destination = path;
    source = SoundEffectPath;
    while (*source != '\0') {
        *destination = *source;
        destination++;
        source++;
    }
    name_source = file_name;
    for (;;) {
        *destination = *name_source;
        if (((int)(signed char)*destination << 24) == 0) {
            break;
        }
        name_source++;
        destination++;
    }
    if (x1_xglSoundLoadSwd(path, buffer) > 0) {
        x1_xglSoundSendSwd(buffer, bank);
        do {

        } while (x1_SsdSpuDmaCompleted(0) != 0);
    }
    /* Build the .SED path in the same buffer. */
    request_destination = path;
    request_source = SoundDataPath;
    while (*request_source != '\0') {
        *request_destination = *request_source;
        request_destination++;
        request_source++;
    }
    request_source = SoundEffectPath;
    while (*request_source != '\0') {
        *request_destination = *request_source;
        request_destination++;
        request_source++;
    }
    request_source = file_name;
    while (*request_source != '\0') {
        *request_destination = *request_source;
        request_destination++;
        request_source++;
    }
    request_source = (const char *)ext_1;
    for (;;) {
        *request_destination = (unsigned char)*request_source;
        if (((int)(signed char)*request_destination << 24) == 0) {
            break;
        }
        request_source++;
        request_destination++;
    }
    if (x1_xglCdReadFile(path, buffer, 0, 0) > 0) {
        x1_xglSoundSendSed(buffer, bank);
    }
}

/* Loads the sequence file named file_name from the sequence directory and makes it channel 0's sequence. Null arguments
 * clear it. */
void x1_xglSoundLoadRequestSmd(const char *file_name, void *buffer) {
    char path[256];
    char *destination;
    char *request_destination;
    const char *source;
    const char *name_source;
    const char *request_source;

    if (file_name == 0 || buffer == 0) {
        x1_xglSoundSendSwd(0, -1);
        x1_xglSoundSendSmd2(0, 0);
        return;
    }
    destination = path;
    source = SoundSequencePath;
    while (*source != '\0') {
        *destination = *source;
        destination++;
        source++;
    }
    name_source = file_name;
    for (;;) {
        *destination = *name_source;
        if (((int)(signed char)*destination << 24) == 0) {
            break;
        }
        name_source++;
        destination++;
    }
    if (x1_xglSoundLoadSwd(path, buffer) > 0) {
        x1_xglSoundSendSwd(buffer, -1);
        do {

        } while (x1_SsdSpuDmaCompleted(0) != 0);
    }
    /* Build the .SMD path in the same buffer. */
    request_destination = path;
    request_source = SoundDataPath;
    while (*request_source != '\0') {
        *request_destination = *request_source;
        request_destination++;
        request_source++;
    }
    request_source = SoundSequencePath;
    while (*request_source != '\0') {
        *request_destination = *request_source;
        request_destination++;
        request_source++;
    }
    request_source = file_name;
    while (*request_source != '\0') {
        *request_destination = *request_source;
        request_destination++;
        request_source++;
    }
    request_source = (const char *)ext_2_004DC350;
    for (;;) {
        *request_destination = (unsigned char)*request_source;
        if (((int)(signed char)*request_destination << 24) == 0) {
            break;
        }
        request_source++;
        request_destination++;
    }
    if (x1_xglCdReadFile(path, buffer, 0, 0) > 0) {
        x1_xglSoundSendSmd2(buffer, 0);
    }
    x1_xglSoundSequenceNormal2(0, SOUND_VOLUME_MAX);
}

/* Starts the sequence on `channel` with the clamped volume and the halved time. */
void x1_xglSoundSequenceNormal3(int channel, int volume, int time) {
    int result;

    x1_SsdStartSequence(x1_SoundWork.channels[channel].sequence,
                        (volume < SOUND_VOLUME_RANGE) ? volume : SOUND_VOLUME_MAX,
                        (int)(((unsigned int)time >> 31) + time) >> 1);
    do {

    } while (x1_SsdGetResultValue(&result) < 0);
}

void x1_xglSoundSequenceNormal2(int channel, int volume) {
    x1_xglSoundSequenceNormal3(channel, volume, 0);
}

void x1_xglSoundSequenceNormal(int volume) {
    x1_xglSoundSequenceNormal3(0, volume, 0);
}

/* Pauses the sequence on `channel` with the halved time, if one is playing. */
void x1_xglSoundSequenceFadeOut2(int channel, int time) {
    int result;
    unsigned short handle;

    handle = x1_SoundWork.channels[channel].sequence;
    result = handle;
    if (handle != SOUND_HANDLE_NONE) {
        x1_SsdPauseSequence(handle, (int)(time + ((unsigned int)time >> 31)) >> 1);
        do {

        } while (x1_SsdGetResultValue(&result) < 0);
    }
}

void x1_xglSoundSequenceFadeOut(int time) {
    x1_xglSoundSequenceFadeOut2(0, time);
}

/* Stops the sequence on `channel`, if one is playing. */
void x1_xglSoundSequenceStop2(int channel) {
    int result;
    unsigned short handle;

    handle = x1_SoundWork.channels[channel].sequence;
    result = handle;
    if (handle != SOUND_HANDLE_NONE) {
        x1_SsdStopSequence(handle);
        do {

        } while (x1_SsdGetResultValue(&result) < 0);
    }
}

void x1_xglSoundSequenceStop(void) {
    x1_xglSoundSequenceStop2(0);
}

/*
 * Plays the effect directly, with a random source offset for ids 1-3 and 5.
 * Does nothing when its bank is not loaded.
 */
void x1_xglSoundEffectNormalDirect(int effect_id) {
    int bank = effect_id >> 16;
    unsigned short handle;
    int source_id;

    if (bank < 0 || bank >= SOUND_EFFECT_BANKS) {
        return;
    }
    handle = x1_SoundWork.effect_banks[bank].handle;
    if (handle == SOUND_HANDLE_NONE) {
        return;
    }

    source_id = 0;
    if (effect_id > 0 && (effect_id < 4 || effect_id == 5)) {
        source_id = x1_xglSRand() & 0x7FFF;
    }

    x1_SsdPlayEffectNormal(((unsigned int)handle << 16) + (effect_id & 0xFFFF), source_id);
}

/* Queues a normal play packet for the effect. A zero pitch is randomized for ids 1-3 and 5. */
void x1_xglSoundEffectNormalID(int soundEffectId, int pitch) {
    int bank = soundEffectId >> 16;
    unsigned short handle;

    if (bank < 0 || bank >= SOUND_EFFECT_BANKS) {
        return;
    }
    handle = x1_SoundWork.effect_banks[bank].handle;
    if (handle == SOUND_HANDLE_NONE) {
        return;
    }

    if ((pitch == 0) && (soundEffectId > 0) && ((soundEffectId < 4) || (soundEffectId == 5))) {
        pitch = x1_xglSRand() & 0x7FFF;
    }

    x1_xglMakeSePacket(SOUND_SE_PLAY_NORMAL, (handle << 16) + (soundEffectId & 0xFFFF), pitch);
}

void x1_xglSoundEffectParamDirect(int soundEffectId, int volume, int pan) {
    int bank = soundEffectId >> 16;
    unsigned short handle;

    if (bank < 0 || bank >= SOUND_EFFECT_BANKS) {
        return;
    }
    handle = x1_SoundWork.effect_banks[bank].handle;
    if (handle != SOUND_HANDLE_NONE) {
        int effect_id = (int)((unsigned int)handle << 16) + (soundEffectId & 0xFFFF);
        int clamped_volume = volume < 0 ? 0 : (volume < SOUND_VOLUME_RANGE ? volume : SOUND_VOLUME_MAX);

        x1_SsdPlayEffectParam(effect_id, clamped_volume, pan, 0);
    }
}

void x1_xglSoundEffectParamID(int soundEffectId, int volume, int pan, int pitch) {
    int bank = soundEffectId >> 16;
    unsigned short handle;

    if (bank < 0 || bank >= SOUND_EFFECT_BANKS) {
        return;
    }
    handle = x1_SoundWork.effect_banks[bank].handle;
    if (handle != SOUND_HANDLE_NONE) {
        int effect_id = (int)((unsigned int)handle << 16) + (soundEffectId & 0xFFFF);
        int clamped_volume = volume < 0 ? 0 : (volume < SOUND_VOLUME_RANGE ? volume : SOUND_VOLUME_MAX);

        x1_xglMakeSePacket(SOUND_SE_PLAY_PARAM, effect_id, clamped_volume, pan, pitch);
    }
}

/*
 * Plays the effect at `position`, relative to the sound listener (the player
 * actor), with pan and volume taken from its angle and distance. The effect
 * stops when the distance exceeds 6 units.
 */
void x1_xglSoundEffectPosID(int soundEffectId, const float *position, int use_update_packet, int source) {
    /* The listener is the player actor. */
    const AlignedVector4 *listener = &x1_GameLoopState.controlled_actor->position;
    float offset[3];
    float attenuation;
    float angle;
    int pan;
    int volume;

    offset[0] = position[0] - listener->x;
    offset[1] = position[1] - listener->y;
    offset[2] = position[2] - listener->z;
    attenuation = __builtin_sqrtf(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]);
    if (attenuation > 6.0f) {
        x1_xglSoundEffectStopID(soundEffectId, source);
        return;
    }
    attenuation = attenuation * attenuation / 13.0f;
    if (attenuation < 1.0f) {
        attenuation = 1.0f;
    }
    angle = atan2f(offset[0], offset[2]) + 1.5707964f;
    while (angle > 3.1415927f) {
        angle -= 6.2831855f;
    }
    if (angle < 0.0f) {
        angle = -angle;
    }
    pan = x1_F2I(angle * 127.0f / SOUND_PAN_HALF_TURN);
    volume = 12700 / x1_F2I(attenuation * 100.0f);
    if (use_update_packet == 0) {
        x1_xglSoundEffectParamID(soundEffectId, volume, pan, source);
        return;
    }
    {
        int bank = soundEffectId >> 16;

        if (bank >= 0 && bank < SOUND_EFFECT_BANKS) {
            unsigned short handle = x1_SoundWork.effect_banks[bank].handle;

            if (handle != SOUND_HANDLE_NONE) {
                x1_xglMakeSePacket(SOUND_SE_PLAY_POSITION, ((int)handle << 16) + (soundEffectId & 0xFFFF), volume, pan,
                                   source);
            }
        }
    }
}

void x1_xglSoundEffectStopDirect(int soundEffectId) {
    int bank = soundEffectId >> 16;
    unsigned short handle;
    int source = soundEffectId & 0xFFFF;

    if (bank < 0 || bank >= SOUND_EFFECT_BANKS) {
        return;
    }
    handle = x1_SoundWork.effect_banks[bank].handle;
    if (handle != SOUND_HANDLE_NONE) {
        x1_SsdStopEffect((handle << 16) + source, 0);
    }
}

void x1_xglSoundEffectStopBank(int bank) {
    unsigned short handle;

    if (bank < 0 || bank >= SOUND_EFFECT_BANKS) {
        return;
    }
    handle = x1_SoundWork.effect_banks[bank].file_handle;
    if (handle != SOUND_HANDLE_NONE) {
        x1_SsdStopEffectFileID(handle);
    }
}

void x1_xglSoundEffectStopID(int soundEffectId, int source) {
    int bank = soundEffectId >> 16;
    unsigned short handle;

    if (bank < 0 || bank >= SOUND_EFFECT_BANKS) {
        return;
    }
    handle = x1_SoundWork.effect_banks[bank].handle;
    if (handle != SOUND_HANDLE_NONE) {
        x1_xglMakeSePacket(SOUND_SE_STOP, ((int)handle << 16) + (soundEffectId & 0xFFFF), source);
    }
}

/*
 * Returns the playback check result for the effect, or for all effects when the id is
 * negative. The original passed the driver's second argument, the play mode to match, as
 * whatever its caller had left in the register. It is 0 here, which matches every mode.
 * When the effect's bank is not loaded no call is made, and the result is the value of the
 * driver call before this one, as in the original.
 */
int x1_xglSoundEffectCheckID(int soundEffectId) {
    int result;
    int bank;
    unsigned short handle;

    result = 0;
    if (soundEffectId < 0) {
        result = x1_SsdCheckPlayEffectAll();
    } else {
        bank = soundEffectId >> 16;
        if (bank >= 0 && bank < SOUND_EFFECT_BANKS) {
            handle = x1_SoundWork.effect_banks[bank].handle;
            if (handle != SOUND_HANDLE_NONE) {
                x1_SsdCheckPlayEffect((handle << 16) + (soundEffectId & 0xFFFF), 0);
            }
        }
    }
    do {

    } while (x1_SsdGetResultValue(&result) < 0);
    return result;
}

/* Opens a PCM stream from the CD file `source` on stream 0, prefilling its ring before playback. */
void x1_xglSoundStreamOpenPcm(int stream, const char *source) {
    SoundStream *state;
    int result;

    if (stream == 0) {
        state = &x1_SoundWork.stream;
        if ((source != 0) && (x1_xglCdStreamOpen(&state->cd, source) >= 0)) {
            state->cd.ring_size = SOUND_STREAM_CHUNK;
            x1_xglCdStreamReadRing(&state->cd, SOUND_STREAM_PREFILL_BYTES);
            /* Keep read_position one chunk behind segment_index (0) so refills never wrap onto unread chunk 0. */
            state->cd.ring.read_position = SOUND_STREAM_BUFFER_BYTES - SOUND_STREAM_CHUNK;
            x1_SsdInitPcmStream(SOUND_STREAM_CHUNK, SOUND_STREAM_CHUNKS);
            do {

            } while (x1_SsdGetResultValue(&result) < 0);
            x1_SsdPlayPcmStream(SOUND_VOLUME_MAX, 0);
            do {

            } while (x1_SsdGetResultValue(&result) < 0);
            state->playback.segment_index = 0;
            state->playback.type = SOUND_STREAM_PCM;
        }
    }
}

/* Opens a stereo VAG stream from the CD file `source` on stream 0, with the given pitch and volume. */
void x1_xglSoundStreamOpenVagStereoParam(int stream, const char *source, int pitch, int volume) {
    SoundStream *state;
    int result;

    if (stream == 0) {
        state = &x1_SoundWork.stream;
        if ((source != 0) && (x1_xglCdStreamOpen(&state->cd, source) >= 0)) {
            state->cd.ring_size = SOUND_STREAM_CHUNK;
            x1_xglCdStreamReadRing(&state->cd, SOUND_STREAM_PREFILL_BYTES);
            /* Keep read_position one chunk behind segment_index (0) so refills never wrap onto unread chunk 0. */
            state->cd.ring.read_position = SOUND_STREAM_BUFFER_BYTES - SOUND_STREAM_CHUNK;
            x1_SsdInitVagStreamStereo(SOUND_STREAM_CHUNK, SOUND_STREAM_CHUNKS);
            do {

            } while (x1_SsdGetResultValue(&result) < 0);
            x1_SsdPlayVagStream((volume < SOUND_VOLUME_RANGE) ? volume : SOUND_VOLUME_MAX, 0, pitch);
            do {

            } while (x1_SsdGetResultValue(&result) < 0);
            state->playback.segment_index = 0;
            state->playback.type = SOUND_STREAM_VAG_STEREO;
        }
    }
}

void x1_xglSoundStreamOpenVagStereo(int stream, const char *source) {
    x1_xglSoundStreamOpenVagStereoParam(stream, source, SOUND_PITCH_NORMAL, SOUND_VOLUME_MAX);
}

/* Opens a mono VAG stream from the CD file `source` on stream 0, with the given pitch, volume and pan. */
void x1_xglSoundStreamOpenVagMultiParam(int stream, const char *source, int pitch, int volume, int pan) {
    SoundStream *state;
    int result;

    if (stream == 0) {
        state = &x1_SoundWork.stream;
        if ((source != 0) && (x1_xglCdStreamOpen(&state->cd, source) >= 0)) {
            state->cd.ring_size = SOUND_STREAM_CHUNK;
            x1_xglCdStreamReadRing(&state->cd, SOUND_STREAM_PREFILL_BYTES);
            /* Keep read_position one chunk behind segment_index (0) so refills never wrap onto unread chunk 0. */
            state->cd.ring.read_position = SOUND_STREAM_BUFFER_BYTES - SOUND_STREAM_CHUNK;
            x1_SsdInitVagStreamMono(SOUND_STREAM_CHUNK, 1, SOUND_STREAM_CHUNKS);
            do {

            } while (x1_SsdGetResultValue(&result) < 0);
            x1_SsdSetVagStreamPanpot(stream, pan, 0);
            do {

            } while (x1_SsdGetResultValue(&result) < 0);
            x1_SsdPlayVagStream((volume < SOUND_VOLUME_RANGE) ? volume : SOUND_VOLUME_MAX, 0, pitch);
            do {

            } while (x1_SsdGetResultValue(&result) < 0);
            state->playback.segment_index = 0;
            state->playback.type = SOUND_STREAM_VAG_MULTI;
        }
    }
}

void x1_xglSoundStreamOpenVagMulti(int stream, const char *source) {
    x1_xglSoundStreamOpenVagMultiParam(stream, source, SOUND_PITCH_NORMAL, SOUND_VOLUME_MAX, SOUND_PAN_CENTER);
}

/* Stops stream 0: closes its CD source and releases the driver stream of its type. */
void x1_xglSoundStreamStop(int stream) {
    SoundStream *state;
    int result;
    unsigned char type;

    if (stream != 0) {
        return;
    }

    state = &x1_SoundWork.stream;
    x1_xglCdStreamClose(&state->cd);
    type = state->playback.type;
    switch (type) {
    case SOUND_STREAM_NONE: break;
    case SOUND_STREAM_PCM: x1_SsdGetPcmStreamStatus(); do {
        } while (x1_SsdGetResultValue(&result) < 0);
        if ((unsigned char)result != 0) {
            x1_SsdStopPcmStream(0);
        }
        x1_SsdDisposePcmStream();
        break;
    case SOUND_STREAM_VAG_STEREO: x1_SsdGetVagStreamStatusStereo(); do {
        } while (x1_SsdGetResultValue(&result) < 0);
        if ((unsigned char)result != 0) {
            x1_SsdStopVagStream(0);
        }
        x1_SsdDisposeVagStream();
        break;
    case SOUND_STREAM_VAG_MULTI: x1_SsdStopVagStream(0); do {
        } while (x1_SsdGetResultValue(&result) < 0);
        x1_SsdDisposeVagStream();
        do {
        } while (x1_SsdGetResultValue(&result) < 0);
        break;
    }
    state->playback.type = SOUND_STREAM_NONE;
}

/* Sends silent chunks to the stereo VAG stream while the driver reports free space. */
void x1_xglSoundStreamMute(void) {
    int result;
    unsigned char *base;
    unsigned char *position;
    int remaining;

    base = x1_WorkEnd;
    x1_SsdGetVagStreamStatusStereo();
    remaining = SOUND_STREAM_CHUNK - 1;
    position = base + SOUND_STREAM_CHUNK - 1;
    do {
        remaining -= 1;
        *position = 0;
        position -= 1;
    } while (remaining >= 0);
    do {

    } while (x1_SsdGetResultValue(&result) < 0);
    if (result >= 0x100) {
        do {
            x1_SsdSetVagStreamDataStereo(0, base, SOUND_STREAM_CHUNK);
            result -= 0x100;
        } while (result >= 0x100);
    }
}

/*
 * Decides whether the driver needs another chunk: returns 1 to feed one, 0 to
 * wait, and -1 when the stream has ended. Writes silence while it is priming.
 */
static int stream_check(int stream_flags, CdStreamParam *stream) {
    int request = stream_flags >> 8;
    int remaining;
    unsigned char *destination;
    int result = 0;

    if (request != 0) {
        if (stream->state != 0) {
            if (stream->state < SOUND_STREAM_SILENCE_CHUNKS) {
                remaining = SOUND_STREAM_CHUNK - 1;
                destination = &stream->ring.buffer[stream->ring.write_position];
                do {
                    remaining--;
                    *destination = 0;
                    destination++;
                } while (remaining >= 0);
                stream->ring.write_position =
                    (stream->ring.write_position + SOUND_STREAM_CHUNK) % stream->ring.capacity;
                stream->state++;
            } else if (stream->ring.read_position == stream->ring.write_position) {
                return request >= 3 ? -1 : 0;
            }
        }
        result = 1;
    }
    return result;
}

/*
 * Shows the stream activity indicator and tops up the driver's ring (up to SOUND_STREAM_CHUNKS
 * chunks per call) from the active stream. Stops the stream when it ends.
 */
int x1_xglSoundStreamMain(void) {
    SoundStream *state = &x1_SoundWork.stream;
    RssdRpcResponse parameters;
    int result;
    int status;
    int step;
    int fed;

    if (state->playback.type != SOUND_STREAM_NONE) {
        count_3++;
        x1_xglFontDebugPrintf(244, 8, x1_animationCharFormat, anim_4_004DC358[(count_3 >> 3) & 3]);
    }
    status = -1;
    for (fed = 0; fed < SOUND_STREAM_CHUNKS && state->playback.type != SOUND_STREAM_NONE; fed++) {
        x1_xglCdStreamReadRingCore(&state->cd);
        switch (state->playback.type) {
        case SOUND_STREAM_PCM:
            x1_SsdGetPcmStreamStatus();
            do {
            } while (x1_SsdGetResultValue(&result) < 0);
            step = stream_check(result, &state->cd);
            if (step == -1) {
                x1_xglSoundStreamStop(0);
                return -1;
            }
            if (step == 0)
                return fed > 0 ? 1 : 0;
            x1_SsdSetPcmStreamData(state->playback.playback_buffer +
                                       (state->playback.segment_index << SOUND_STREAM_CHUNK_SHIFT),
                                   SOUND_STREAM_CHUNK);
            state->cd.ring.read_position = state->playback.segment_index << SOUND_STREAM_CHUNK_SHIFT;
            state->playback.segment_index = (state->playback.segment_index + 1) & SOUND_STREAM_CHUNK_MASK;
            status = 1;
            break;
        case SOUND_STREAM_VAG_STEREO:
            x1_SsdGetVagStreamStatusStereo();
            do {
            } while (x1_SsdGetResultValue(&result) < 0);
            step = stream_check(result, &state->cd);
            if (step == -1) {
                x1_xglSoundStreamStop(0);
                return -1;
            }
            if (step == 0)
                return fed > 0 ? 1 : 0;
            x1_SsdSetVagStreamDataStereo(
                0, state->playback.playback_buffer + (state->playback.segment_index << SOUND_STREAM_CHUNK_SHIFT),
                SOUND_STREAM_CHUNK);
            state->cd.ring.read_position = state->playback.segment_index << SOUND_STREAM_CHUNK_SHIFT;
            state->playback.segment_index = (state->playback.segment_index + 1) & SOUND_STREAM_CHUNK_MASK;
            status = 1;
            break;
        case SOUND_STREAM_VAG_MULTI:
            x1_SsdGetVagStreamStatusAll();
            do {
            } while (x1_SsdGetResultParam(&parameters) < 0);
            result = parameters.arguments[0];
            step = stream_check(result, &state->cd);
            if (step == -1) {
                x1_xglSoundStreamStop(0);
                return -1;
            }
            if (step == 0)
                return fed > 0 ? 1 : 0;
            x1_SsdSetVagStreamDataMono(
                0, state->playback.playback_buffer + (state->playback.segment_index << SOUND_STREAM_CHUNK_SHIFT),
                SOUND_STREAM_CHUNK);
            state->cd.ring.read_position = state->playback.segment_index << SOUND_STREAM_CHUNK_SHIFT;
            state->playback.segment_index = (state->playback.segment_index + 1) & SOUND_STREAM_CHUNK_MASK;
            status = 1;
            break;
        default:
            return status;
        }
    }
    return status;
}

/* The number of argument words a queued command takes. */
static int se_argument_count(int command) {
    switch (command) {
    case RSSD_CMD_STOP_ALL_EFFECT: return 0;
    case RSSD_CMD_STOP_EFFECT_FILE_ID: return 1;
    case RSSD_CMD_PLAY_EFFECT_NORMAL:
    case RSSD_CMD_STOP_EFFECT:
    case RSSD_CMD_FADEOUT_EFFECT_FILE_ID:
    case RSSD_CMD_PLAY_WAVE_NORMAL:
    case RSSD_CMD_STOP_WAVE: return 2;
    case RSSD_CMD_CONTINUE_ONE_EFFECT:
    case RSSD_CMD_FADEOUT_EFFECT: return 3;
    case RSSD_CMD_PLAY_EFFECT_PARAM:
    case RSSD_CMD_SET_EFFECT_PARAM:
    case RSSD_CMD_SET_PLAY_EFFECT_PARAM:
    case RSSD_CMD_PLAY_WAVE_PARAM: return 4;
    default: return 0;
    }
}

/*
 * Appends one SE packet, the command with its argument words from the variadic list, if the
 * queue has room. The original copied four words whatever the command was. Here the words
 * that the command does not take are 0.
 */
void x1_xglMakeSePacket(int command, ...) {
    va_list args;
    struct x1_SoundWork *work = &x1_SoundWork;
    SePacket *packet;
    int count;
    int index;

    if (work->packet_count < SOUND_SE_PACKET_COUNT + 1) {
        packet = &work->packets[work->packet_count];
        packet->command = (short)command;
        count = se_argument_count(command);
        va_start(args, command);
        for (index = 0; index < 4; index++)
            packet->arguments[index] = index < count ? va_arg(args, int) : 0;
        va_end(args);
        x1_SoundWork.packet_count++;
    }
}

/*
 * The per-frame hand-over to the sound driver: runs the queued SE packets in their order as
 * one driver call, empties the queue, then runs the callbacks for what the driver reported
 * since the last frame.
 */
void x1_xglSendSePacket(void) {
    x1_SsdSendFuncPacket(x1_SoundWork.packets, x1_SoundWork.packet_count);
    x1_SoundWork.packet_count = 0;
    memset(x1_SoundWork.packets, 0, sizeof(x1_SoundWork.packets));
    x1_RssdDispatchEvents();
}

/* Clears every sound bank, the stream state and the SE queue. */
void x1_xglSoundReset(void) {
    SoundStream *state;
    int bank;

    for (bank = 0; bank < SOUND_SEQUENCE_CHANNELS; bank++) {
        x1_xglSoundSendSwd(0, -1 - bank);
        (x1_xglSoundSendSmd2)(0, bank);
    }
    for (bank = 0; bank < SOUND_EFFECT_BANKS; bank++) {
        x1_xglSoundSendEffect(0, 0, bank);
    }
    state = &x1_SoundWork.stream;
    state->playback.type = SOUND_STREAM_NONE;
    state->playback.segment_index = 0;
    x1_xglCdStreamParamInit(&state->cd);
    state->cd.ring.buffer = state->playback.playback_buffer;
    state->cd.ring.capacity = SOUND_STREAM_BUFFER_BYTES;
    x1_SoundWork.packet_count = 0;
    memset(x1_SoundWork.packets, 0, sizeof(x1_SoundWork.packets));
}

/* Starts the sound hardware layer and the sound driver, and resets the channel and effect bank handles. */
void x1_xglSoundInitial(void) {
    SoundChannelEntry *channel;
    SoundStream *state;
    int result;
    int index;

    x1_SsdInit(SOUND_DRIVER_WORK_BYTES);
    do {
    } while (x1_SsdGetResultValue(&result) < 0);

    channel = x1_SoundWork.channels;
    state = &x1_SoundWork.stream;
    state->playback.playback_buffer = StreamBuffer;
    index = 7;
    do {
        index--;
        /* xglSoundSendSwd uses this low halfword for a sequence wave bank. */
        channel->_unmodeled_00 = SOUND_HANDLE_NONE;
        channel->sequence = SOUND_HANDLE_NONE;
        channel++;
    } while (index >= 0);

    index = 0;
    do {
        x1_SoundWork.effect_banks[index].handle = SOUND_HANDLE_NONE;
        x1_SoundWork.effect_banks[index].file_handle = SOUND_HANDLE_NONE;
        index++;
    } while (index < SOUND_EFFECT_BANKS);
    x1_xglSoundReset();
}
