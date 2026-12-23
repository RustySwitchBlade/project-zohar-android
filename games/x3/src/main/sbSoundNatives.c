#include "common.h"
#include "shared.h"
#include "main/sound_driver.h"
#include "main/soundCue.h"
#include "main/sb_natives.h"
#include "main/rg_dispmodel.h"

typedef int s32;

s32 x3_soundChannelLookup(s32 voice);

/* Script native se: starts sound arg 1 at volume arg 2 (default 0x7F) and pan arg 3 (offset 0x40, clamped to 0..0x7F).
 * With track arg 4 it reuses the live channel of a number below 256 and records the number in a track record.
 * Returns the voice handle. */
int x3_sbNativeSe(SbThread *vm, int *status) {
    s32 soundNumber;
    s32 volume;
    s32 pan = 0xFFFF;
    s32 track;
    s32 soundHandle;
    SoundCueRecord *soundRecord;

    soundNumber = x3_vmArgGet(vm, 1);
    volume = x3_vmArgGetOrDefault(vm, 2, 0x7F);
    if (x3_vmArgTagIsZero(vm, 3) == 0) {
        pan = x3_vmArgGet(vm, 3) + 0x40;
        if (pan < 0) {
            pan = 0;
        }
        if (pan >= 0x80) {
            pan = 0x7F;
        }
    }
    track = x3_vmArgGetOrDefault(vm, 4, 0);
    if (track != 0 && soundNumber < 256) {
        soundHandle = x3_soundChannelLookup(soundNumber);
        if (soundHandle == 0) {
            soundHandle = x3_soundCueStart(soundNumber, volume, pan);
        }
    } else {
        soundHandle = x3_soundCueStart(soundNumber, volume, pan);
    }
    if (track != 0) {
        soundRecord = x3_soundCueCommand(SOUND_CUE_TRACK, soundHandle);
        if (soundRecord != 0) {
            soundRecord->u.zone.soundNumber = soundNumber;
        }
    }
    return soundHandle;
}

/* Script native seStop: stops sound arg 1 (soundCueCommand op 1, release). */
int x3_sbNativeSeStop(SbThread *vm, int *status) {
    s32 soundParam;
    soundParam = x3_vmArgGet(vm, 1);
    x3_soundCueCommand(SOUND_CUE_OP_RELEASE, soundParam);
    return 0;
}

/* Script native seFade: starts a volume fade record (kind 3) for sound arg 1: start volume from the volume table,
 * end volume arg 2, duration arg 3 + 1 ticks, delay arg 4 (stored negated) and stop flag arg 5. */
int x3_sbNativeSeFade(SbThread *vm, int *status) {
    s32 soundNumber;
    s32 endVolume;
    s32 durationArg;
    s32 delayArg;
    s32 stopWhenDone;
    s32 negatedDelayArg;
    s32 startVolume;
    s32 durationTicks;
    SoundCueRecord *soundRecord;

    soundNumber = x3_vmArgGet(vm, 1);
    endVolume = x3_vmArgGet(vm, 2);
    durationArg = x3_vmArgGet(vm, 3);
    delayArg = x3_vmArgGetOrDefault(vm, 4, 0);
    stopWhenDone = x3_vmArgGetOrDefault(vm, 5, 0);
    soundRecord = x3_soundCueCommand(SOUND_CUE_VOLUME_FADE, soundNumber);
    if (soundRecord != 0) {
        startVolume = x3_soundHandleChannelState(soundNumber).bytes.volume;
        negatedDelayArg = -delayArg;
        durationTicks = durationArg + 1;
        soundRecord->u.fade.durationTicks = durationTicks;
        soundRecord->u.fade.endVolume = endVolume;
        soundRecord->u.fade.stopWhenDone = stopWhenDone;
        soundRecord->u.fade.fadeTick = negatedDelayArg;
        soundRecord->u.fade.startVolume = startVolume;
    }
    return soundNumber;
}

/* Script native sePan: starts a pan fade record (kind 4) for sound arg 1: start value from the pan byte of the channel
 * state, end value arg 2, duration arg 3 + 1 ticks and delay arg 4 (stored negated). */
int x3_sbNativeSePan(SbThread *vm, int *status) {
    s32 soundNumber;
    s32 endVolume;
    s32 durationArg;
    s32 delayArg;
    s32 negatedDelayArg;
    s32 startVolume;
    SoundCueRecord *soundRecord;

    soundNumber = x3_vmArgGet(vm, 1);
    endVolume = x3_vmArgGet(vm, 2);
    durationArg = x3_vmArgGet(vm, 3);
    delayArg = x3_vmArgGetOrDefault(vm, 4, 0);
    soundRecord = x3_soundCueCommand(SOUND_CUE_PAN_FADE, soundNumber);
    if (soundRecord != 0) {
        startVolume = x3_soundHandleChannelState(soundNumber).bytes.pan;
        negatedDelayArg = -delayArg;
        soundRecord->u.fade.durationTicks = durationArg + 1;
        soundRecord->u.fade.endVolume = endVolume;
        soundRecord->u.fade.fadeTick = negatedDelayArg;
        soundRecord->u.fade.startVolume = startVolume;
    }
    return soundNumber;
}

/* Script native sePos: creates an origin record (kind 5) for sound arg 1 at the position of args 2..4, radius arg 5
 * with its 256 / radius scale. It starts a voice when arg 9 is set; returns that voice, else the stored id. */
int x3_soundPointSourceCreate(SbThread *vm, int *status) {
    SoundCueRecord *originRecord;
    s32 soundNumber;
    s32 enabled;
    s32 resultId;

    soundNumber = x3_vmArgGet(vm, 1);
    enabled = x3_vmArgGetOrDefault(vm, 9, 0);
    if (enabled != 0) {
        resultId = x3_soundCueStart(soundNumber, 0, 0x40);
    } else {
        resultId = 0;
    }
    originRecord = x3_soundCueCommand(SOUND_CUE_POINT_SOURCE, resultId);
    if (originRecord == 0) {
        return resultId;
    }
    originRecord->soundNumber = soundNumber;
    originRecord->u.positional.pos.x = x3_vmArgFloatGet(vm, 2);
    originRecord->u.positional.pos.y = x3_vmArgFloatGet(vm, 3);
    originRecord->u.positional.pos.z = x3_vmArgFloatGet(vm, 4);
    originRecord->u.positional.pos.w = x3_vmArgFloatGet(vm, 5);
    originRecord->u.positional.volumeLow = x3_vmArgGetOrDefault(vm, 6, 0x7F);
    originRecord->u.positional.volumeHigh = x3_vmArgGetOrDefault(vm, 7, 0);
    originRecord->u.positional.isMono = x3_vmArgGetOrDefault(vm, 8, 0);
    originRecord->u.positional.voicePreStarted = enabled;
    originRecord->u.positional.dir.x = zgs_console_div(256.0f, originRecord->u.positional.pos.w);
    if (resultId == 0) {
        resultId = originRecord->recordId;
    }
    return resultId;
}

void x3_xglVectorLength(float *length, const Vector4 *vector);

/* Script native seLine: creates a line record (kind 6) for sound arg 1 from the origin (args 2..4) to the end point
 * (args 5, 6 and z from arg 7), with the normalized direction, length, radius arg 8, level arg 9, pan arg 0xA and
 * mode arg 0xC. It starts a voice when arg 0xB is set; returns that voice, else the stored id. */
int x3_soundLineSourceCreate(SbThread *vm, int *status) {
    /* The length reads the x, y and z of a whole vector. The original left the fourth word of its 3-word vector
     * unset, which the length does not use. */
    Vector4 direction = {0};
    f32 length;
    f32 deltaZ;
    f32 normX;
    f32 normY;
    f32 normZ;
    f32 lengthStored;
    f32 radius;
    f32 originX;
    f32 originY;
    f32 originZ;
    f32 endX;
    f32 endY;
    s32 soundNumber;
    s32 enabled;
    s32 directionMode;
    s32 resultId;
    SoundCueRecord *directionRecord;

    soundNumber = x3_vmArgGet(vm, 1);
    enabled = x3_vmArgGetOrDefault(vm, 0xB, 0);
    if (enabled != 0) {
        resultId = x3_soundCueStart(soundNumber, 0, 0x40);
    } else {
        resultId = 0;
    }
    directionRecord = x3_soundCueCommand(SOUND_CUE_LINE_SOURCE, resultId);
    if (directionRecord == 0) {
        return resultId;
    }
    directionRecord->soundNumber = soundNumber;
    originX = x3_vmArgFloatGet(vm, 2);
    originY = x3_vmArgFloatGet(vm, 3);
    originZ = x3_vmArgFloatGet(vm, 4);
    endX = x3_vmArgFloatGet(vm, 5);
    endY = x3_vmArgFloatGet(vm, 6);
    deltaZ = x3_vmArgFloatGet(vm, 7) - originZ;
    direction.x = endX - originX;
    direction.z = deltaZ;
    direction.y = endY - originY;
    x3_xglVectorLength(&length, &direction);
    directionRecord->u.positional.pos.x = originX;
    directionRecord->u.positional.pos.y = originY;
    directionRecord->u.positional.pos.z = originZ;
    normX = zgs_console_div(direction.x, length);
    directionRecord->u.positional.dir.x = normX;
    normY = zgs_console_div(direction.y, length);
    directionRecord->u.positional.dir.y = normY;
    normZ = zgs_console_div(direction.z, length);
    directionRecord->u.positional.dir.z = normZ;
    lengthStored = length;
    directionRecord->u.positional.dir.w = lengthStored;
    radius = x3_vmArgFloatGet(vm, 8);
    directionRecord->u.positional.pos.w = radius;
    directionRecord->u.positional.volumeLow = x3_vmArgGetOrDefault(vm, 9, 0x7F);
    directionRecord->u.positional.volumeHigh = x3_vmArgGetOrDefault(vm, 0xA, 0);
    directionMode = x3_vmArgGetOrDefault(vm, 0xC, 0);
    directionRecord->u.positional.voicePreStarted = enabled;
    directionRecord->u.positional.isMono = directionMode;
    if (resultId == 0) {
        resultId = directionRecord->recordId;
    }
    return resultId;
}

/* Script native seID: creates a zone record (kind 7) for sound arg 1 with area arg 2 and zone flags arg 5 (default 3),
 * level arg 3 (default 0x7F) and pan arg 4 (offset 0x40, clamped), and marks it active. */
int x3_soundAreaAmbientCreate(SbThread *vm, int *status) {
    s32 soundNumber;
    s32 areaId;
    s32 voiceLevel;
    s32 voicePan;
    s32 zoneFlags;
    SoundCueRecord *soundParamRecord;

    voicePan = 0xFFFF;
    soundNumber = x3_vmArgGet(vm, 1);
    areaId = x3_vmArgGet(vm, 2);
    voiceLevel = x3_vmArgGetOrDefault(vm, 3, 0x7F);
    if (x3_vmArgTagIsZero(vm, 4) == 0) {
        voicePan = x3_vmArgGet(vm, 4) + 0x40;
        if (voicePan < 0) {
            voicePan = 0;
        }
        if (voicePan >= 0x80) {
            voicePan = 0x7F;
        }
    }
    zoneFlags = x3_vmArgGetOrDefault(vm, 5, 3);
    soundParamRecord = x3_soundCueCommand(SOUND_CUE_AREA_AMBIENT, 0);
    if (soundParamRecord == 0) {
        return 0;
    }
    soundParamRecord->u.zone.soundNumber = soundNumber;
    soundParamRecord->u.zone.areaId = areaId;
    soundParamRecord->u.zone.voiceLevel = voiceLevel;
    soundParamRecord->u.zone.voicePan = voicePan;
    soundParamRecord->u.zone.zoneFlags = zoneFlags;
    soundParamRecord->u.zone.isActive = 1;
    return 0;
}

/* One 64-byte ADX track path (mev/NAME) of the sound slot table at gSoundSlotTrackPaths (one per slot index). */
typedef struct SoundSlotPath {
    char path[0x40];
} SoundSlotPath;

extern SoundSlotPath x3_gSoundSlotTrackPaths[];

/* Script native adxLoad: builds the track path mev/NAME of the sound slot (arg 2, default 1) from the keyed
 * entry arg 1, pauses that slot, sets its volume to -1 and starts that ADX track. */
int x3_soundSlotLoadTrack(SbThread *vm, int *status) {
    char *trackName;
    s32 soundSlot;
    SoundSlotPath *trackPath;
    s32 trackKey;

    trackKey = x3_vmArgGet(vm, 1);
    trackName = x3_vmStringGet(vm, trackKey);
    soundSlot = x3_vmArgGetOrDefault(vm, 2, 1);
    if (soundSlot < 0 || soundSlot >= 4) {
        return 0;
    }
    trackPath = &x3_gSoundSlotTrackPaths[soundSlot];
    /* B32: the original writes the path with no bound. A name too long for the 64 bytes is cut. */
    snprintf(trackPath->path, sizeof(trackPath->path), "mev/%s", trackName);
    x3_soundSlotSetPause(soundSlot, 1);
    x3_soundSlotSetVolume(soundSlot, -1, 0);
    x3_soundSlotStartNumbered(soundSlot, trackPath->path);
    return 0;
}

void x3_soundSlotClearLoopFlag(s32 soundSlotNumber);

/* Script native adxPlay: unpauses sound slot arg 1; mode 2 also attaches the slot track path, modes 1 and 2 clear its
 * loop flag. */
int x3_soundSlotPlayTrack(SbThread *vm, int *status) {
    s32 soundSlot;
    s32 loopMode;
    SoundCueRecord *soundSlotRecord;

    soundSlot = x3_vmArgGetOrDefault(vm, 1, 1);
    loopMode = x3_vmArgGetOrDefault(vm, 2, 0);
    if (soundSlot < 0 || soundSlot >= 4) {
        return 1;
    }
    x3_soundSlotSetPause(soundSlot, 0);
    switch (loopMode) {
    case 2:
        soundSlotRecord = x3_soundCueCommand(SOUND_CUE_SOUND_SLOT, soundSlot);
        if (soundSlotRecord != 0) {
            soundSlotRecord->u.slotTrackPath = x3_gSoundSlotTrackPaths[soundSlot].path;
        }
        /* fall through */
    case 1: x3_soundSlotClearLoopFlag(soundSlot); break;
    case 0:
    default: break;
    }
    return 1;
}

/* Script native adxFade: volume level (arg 1) and ramp step (arg 2) for the sound slot in arg 3 (default 1). */
int x3_sbNativeAdxFade(SbThread *vm, int *status) {
    s32 volumeLevel;
    s32 soundSlot;
    s32 rampStep;

    soundSlot = x3_vmArgGetOrDefault(vm, 3, 1);
    volumeLevel = x3_vmArgGet(vm, 1);
    rampStep = x3_vmArgGet(vm, 2);
    return x3_soundSlotSetVolume(soundSlot, volumeLevel, rampStep);
}

/* Script native panMode: sets the listener mode (arg 1: 0 follows the leader; soundCueCommand op 9). */
int x3_soundListenerModeSet(SbThread *vm, int *status) {
    s32 recordId;

    recordId = x3_vmArgGet(vm, 1);
    x3_soundCueCommand(SOUND_CUE_OP_LISTENER, recordId);
    return 0;
}

/* Script native panPos: places the listener: target id arg 1 (default -3, a fixed position), audible radius arg 2
 * (default 10.0) and position from args 3..5 (default 0), then commits it with op 0xA. */
int x3_soundListenerPlace(SbThread *vm, int *status) {
    f32 scale;
    f32 positionX;
    f32 positionY;
    f32 positionZ;
    s32 id;
    SoundCueRecord *soundRecord;

    soundRecord = x3_soundCueCommand(SOUND_CUE_LISTENER, -1);
    if (soundRecord != 0) {
        id = x3_vmArgGetOrDefault(vm, 1, -3);
        soundRecord->u.listener.targetId = id;
        scale = x3_vmArgFloatGetOrDefault(vm, 2, 10.0f);
        soundRecord->u.listener.pos.w = scale;
        positionX = x3_vmArgFloatGetOrDefault(vm, 3, 0.0f);
        soundRecord->u.listener.pos.x = positionX;
        positionY = x3_vmArgFloatGetOrDefault(vm, 4, 0.0f);
        soundRecord->u.listener.pos.y = positionY;
        positionZ = x3_vmArgFloatGetOrDefault(vm, 5, 0.0f);
        soundRecord->u.listener.pos.z = positionZ;
    }
    x3_soundCueCommand(SOUND_CUE_OP_REFRESH_LISTENER, 0);
    return 0;
}

/* Script native fx: selects the reverb preset arg 1 (soundCueCommand op 0xB). */
int x3_soundReverbPresetSelect(SbThread *vm, int *status) {
    s32 recordId;

    recordId = x3_vmArgGet(vm, 1);
    x3_soundCueCommand(SOUND_CUE_OP_SELECT_PRESET, recordId);
    return 0;
}

s32 x3_mapSoundAreaProbe(Vector4 *position, f32 *outDistance);

void x3_scQueueDefaultRequest(void);

/* Script native roboFoot: probes the map under the player slot and queues a request chosen by arg 1 (0 default, 1/2
 * with hit). */
int x3_sbNativeMapProbeRequest(SbThread *vm, int *status) {
    s32 probeMode;
    RgDispModel *playerSlot;
    s32 hit;
    f32 distance;

    probeMode = x3_vmArgGet(vm, 1);
    playerSlot = x3_RgDispModelFindByKey(0);
    if (playerSlot == 0) {
        return 0;
    }
    hit = x3_mapSoundAreaProbe(&playerSlot->position, &distance);
    switch (probeMode) {
    case 0: x3_scQueueDefaultRequest(); break;
    case 1: x3_footstepCommand(0, 0, hit, 0); break;
    case 2: x3_footstepCommand(0, 1, hit, 0); break;
    default: return 0;
    }
    return 1;
}

int x3_scriptBgmSet(SbThread *vm, int *status);
int x3_scriptBgmChange(SbThread *vm, int *status);

SbNativeMethod x3_gSbSoundNativeTable[17] = {
    {"setBGM", x3_scriptBgmSet, 1},
    {"changeBGM", x3_scriptBgmChange, 1},
    {"se", x3_sbNativeSe, 1},
    {"seStop", x3_sbNativeSeStop, 1},
    {"seFade", x3_sbNativeSeFade, 3},
    {"sePan", x3_sbNativeSePan, 3},
    {"sePos", x3_soundPointSourceCreate, 5},
    {"seLine", x3_soundLineSourceCreate, 8},
    {"seID", x3_soundAreaAmbientCreate, 2},
    {"adxLoad", x3_soundSlotLoadTrack, 1},
    {"adxPlay", x3_soundSlotPlayTrack, 0},
    {"adxFade", x3_sbNativeAdxFade, 2},
    {"panMode", x3_soundListenerModeSet, 1},
    {"panPos", x3_soundListenerPlace, 1},
    {"fx", x3_soundReverbPresetSelect, 1},
    {"roboFoot", x3_sbNativeMapProbeRequest, 1},
    {0, 0, 0},
};

SoundSlotPath x3_gSoundSlotTrackPaths[4];
