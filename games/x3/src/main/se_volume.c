#include "common.h"
#include "shared.h"

/* Sound levels run from 0 to SOUND_LEVEL_MAX. */
#define SOUND_LEVEL_MAX 0x7F

#include "main/se_volume.h"

int x3_seVolumeCurve(int level);
int x3_seVolumeRampSet(VolumeRamp *ramp, int level, int levelPerStep);
int x3_seVolumeRampStep(VolumeRamp *ramp);

extern short x3_seVolumeCurveTable[36];

/* Maps a sound level to a volume: interpolates linearly between the points of seVolumeCurveTable (one per
 * four levels) below SOUND_LEVEL_MAX, and gives 0 at SOUND_LEVEL_MAX and above. */
int x3_seVolumeCurve(int level) {
    int fraction;
    int curveValue;

    if (level < 0) {
        return x3_seVolumeCurveTable[0];
    }
    if (level >= SOUND_LEVEL_MAX) {
        return 0;
    }
    fraction = level & 3;
    if (fraction != 0) {
        int lowerCurvePoint = x3_seVolumeCurveTable[level >> 2];
        int upperCurvePoint = x3_seVolumeCurveTable[(level + 4) >> 2];

        curveValue = lowerCurvePoint + (((upperCurvePoint - lowerCurvePoint) * fraction) >> 2);
    } else {
        curveValue = x3_seVolumeCurveTable[level >> 2];
    }
    return curveValue;
}

/* Starts a ramp toward level, moving by step per seVolumeRampStep call (in the right
 * direction); step 0 jumps there at once and returns the new level, otherwise -1. The
 * level is read back as the stored (8-bit) target. */
int x3_seVolumeRampSet(VolumeRamp *ramp, int level, int levelPerStep) {
    ramp->target = level;
    if (levelPerStep == 0) {
        ramp->currentLevel = level;
        ramp->levelDelta = 0;
        return ramp->target;
    }
    if (ramp->target == ramp->currentLevel) {
        return -1;
    }
    if (ramp->target < ramp->currentLevel) {
        ramp->levelDelta = -levelPerStep;
    } else {
        ramp->levelDelta = levelPerStep;
    }
    return -1;
}

/* One ramp step: moves current by step and stops at the target (or at the ends of the level
 * range); returns the new level, or -1 when the ramp is not moving. */
int x3_seVolumeRampStep(VolumeRamp *ramp) {
    int levelDelta;
    int nextLevel;

    levelDelta = ramp->levelDelta;
    if (levelDelta != 0) {
        nextLevel = ramp->currentLevel;
        nextLevel += levelDelta;
        if ((levelDelta < 0 && nextLevel < ramp->target) || (levelDelta > 0 && nextLevel > ramp->target) ||
            nextLevel < 0 || nextLevel > SOUND_LEVEL_MAX) {
            nextLevel = ramp->target;
            ramp->levelDelta = 0;
        }
        ramp->currentLevel = nextLevel;
        return nextLevel;
    }
    return -1;
}

short x3_seVolumeCurveTable[36] = {-999, -692, -553, -472, -414, -370, -333, -302, -276, -252, -231, -212,
                                -195, -179, -164, -150, -137, -125, -114, -103, -92,  -83,  -73,  -64,
                                -56,  -48,  -40,  -32,  -25,  -18,  -11,  -5,   0,    0,    0,    0};
