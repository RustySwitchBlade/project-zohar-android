#include <math.h>
#include "common.h"
#include "x3_original_defect.h"
#include "shared.h"
#include "main/seft.h"
#include "main/nml_model_set.h"
#include "main/sefGeometry.h"
#include "main/undulate.h"
#include "main/xgl_2.h"
#include "vu0_macro.h"
#include "gs.h"
#include "main/sefEffectRuntime.h"
#include "main/xenoActor.h"
#include "main/sc_get.h"
#include "main/sdv.h"
#include "quadword.h"
#include "main/vu0_vector.h"
#include "main/vu0_matrix.h"
#include "main/vu0_rotate.h"
#include "main/m_math.h"
#include "main/sv_get_image_item.h"
#include "main/sdv.h"
#include "main/sdvFlare.h"
#include "main/srs.h"
#include "main/xgl_render.h"
#include "main/gameLoop.h"
#include "main/sefEffectTable.h"
#include "main/assert_fail.h"
#include "main/xgl_thread.h"
#include "x3_step_audit.h"

void *x3_rotationMatrixToQuaternion(AlignedVector4 *quaternion, Matrix4 *matrix);

/* A track key whose time is 0x1000 ends the track: no key follows it. */
#define SEF_TRACK_END_KEY 0x1000
/* The same end time as a frame count for the float compares of the keyframe cursors. */
#define SEF_TRACK_END_TIME 4096.0f
/* Pending bit of gameWork.control that holds the effect draw passes back (the X1 SEF_DRAW_FLAG_PENDING value). */
#define SEF_DRAW_FLAG_PENDING 0x04000000

void x3_svDrawSceneSprites(void);
Vector4 *x3_MMathNormalizeVector2(Vector4 *destination, const Vector4 *source);

int x3_MMathMatrixBetweenVectors(Matrix4 *destination, const Vector4 *from, const Vector4 *to);

/* One 8-byte key of a keyframe track: frame and next are the key index
 * the cursor steps to; value is the sample the cursor takes from it. */

extern int x3_sefPtAllocCount;
extern short x3_sefPtFreeSlots[1104];

SefTrackKey *x3_sefAdvanceTrackCursor(SefTrackKey *keys, SefTrackCursor *cursor);
extern s16 sefInitialized;
void x3_sefDrawEffect3DCallback(void);
void x3_sefDrawEffect3D(void);

/* One 0x18-byte record of the entry count table: four counters, their sum at +0x10 and an unused word.
 * The record after the last entry (index 44) holds the running sums of the counters and of the totals. */
typedef struct SefEffectTally {
    unsigned int laneCounts[4]; /* +0x00 */
    unsigned int grandTotal;    /* +0x10 */
    unsigned int unmodeled_14;  /* +0x14 */
} SefEffectTally;

extern SefEffectTally x3_sefEffectTallies[45];

/* Address of entry index in the table sefEffectTallies (SefEffectTally, 0x18 bytes each). */
SefEffectTally *x3_sefEffectTallyAt(int tallyIndex) {
    return &x3_sefEffectTallies[tallyIndex];
}

/* Returns the 2D draw flag word that sefDrawEffect2D reads: the total of the last tally, the record of the running
 * sums. */
int x3_sefGetDraw2DFlag(void) {
    return (int)x3_sefEffectTallies[44].grandTotal;
}

/* Returns the 3D draw flag word that sefDrawEffect3D reads: the third lane of the last tally. */
int x3_sefGetDraw3DFlag(void) {
    return (int)x3_sefEffectTallies[44].laneCounts[2];
}

/* Returns the draw enabled flag: the second lane of the last tally. */
s32 x3_sefGetDrawEnabledFlag(void) {
    return (s32)x3_sefEffectTallies[44].laneCounts[1];
}

/* Sums the 44 effect tallies into the total and lane counts of entry 44. */
void x3_sefSumEffectTallies(void) {
    SefEffectTally *tallyTable;
    SefEffectTally *tallyBase;
    unsigned int *cursor;
    int i;

    tallyTable = x3_sefEffectTallies;
    tallyTable[44].laneCounts[0] = 0;
    tallyTable[44].laneCounts[1] = 0;
    tallyTable[44].laneCounts[2] = 0;
    tallyTable[44].laneCounts[3] = 0;
    tallyTable[44].grandTotal = 0;
    tallyBase = tallyTable;
    tallyTable = tallyTable + 44;
    cursor = &tallyBase[0].grandTotal;
    for (i = 0; i < 44; i++) {
        unsigned int *tallyTotal = cursor;
        unsigned int laneTwoCount = tallyTotal[-2];
        unsigned int evenLaneSum = tallyTotal[-4] + laneTwoCount;
        unsigned int oddLaneSum = tallyTotal[-1] + tallyTotal[-3];

        *tallyTotal = evenLaneSum + oddLaneSum;
        tallyBase[44].laneCounts[0] += tallyTotal[-4];
        tallyBase[44].laneCounts[1] += tallyTotal[-3];
        tallyBase[44].laneCounts[3] += tallyTotal[-1];
        tallyBase[44].laneCounts[2] += tallyTotal[-2];
        tallyBase[44].grandTotal += *tallyTotal;
        cursor += 6;
    }
}

/* Table of atan values indexed by the ratio of the two arguments, 1024 entries. */
extern float *x3_srsAtanTable;

/* Two-argument arctangent: the angle of (x, y) in radians, from the table over the ratio of the smaller
 * argument to the larger one, with the quadrant corrections applied. */
float x3_srsAtan2(float x, float y) {
    int y_is_positive = y >= 0.0f;
    int x_is_positive = x >= 0.0f;
    float atan2Angle = 0.0f;
    float angle;

    if (y == 0.0f) {
        if (x != 0.0f) {
            if (x_is_positive) {
                atan2Angle = 1.5707964f;
            } else {
                atan2Angle = -1.5707964f;
            }
        }
    } else if (x == 0.0f) {
        if (!y_is_positive) {
            atan2Angle = 3.1415927f;
        }
    } else {
        if (!y_is_positive) {
            y = -y;
        }
        if (!x_is_positive) {
            x = -x;
        }

        if (x <= y) {
            angle = x3_srsAtanTable[(int)(zgs_console_div(x * 1024.0f, y))];
            if (y_is_positive) {
                if (!x_is_positive) {
                    angle = -angle;
                }
            } else if (x_is_positive) {
                angle = 3.1415927f - angle;
            } else {
                angle += -3.1415927f;
            }
        } else {
            angle = x3_srsAtanTable[(int)(zgs_console_div(y * 1024.0f, x))];
            if (y_is_positive) {
                if (x_is_positive) {
                    angle = 1.5707964f - angle;
                } else {
                    angle += -1.5707964f;
                }
            } else if (x_is_positive) {
                angle += 1.5707964f;
            } else {
                angle = -1.5707964f - angle;
            }
        }
        atan2Angle = angle;
    }
    return atan2Angle;
}

/* vector takes the fraction of vector + addend, all four lanes:
 * sum - (float) (int) sum, the conversions truncating toward zero. */
void x3_sefAddVectorFraction(Vector4 *vector, const Vector4 *addend) {
    float lanes[4];
    float sums[4];
    int lane;

    sums[0] = vector->x + addend->x;
    sums[1] = vector->y + addend->y;
    sums[2] = vector->z + addend->z;
    sums[3] = vector->w + addend->w;
    for (lane = 0; lane < 4; lane++) {
        lanes[lane] = sums[lane] - (float)zgs_vec_to_fixed(sums[lane], 0);
    }
    vector->x = lanes[0];
    vector->y = lanes[1];
    vector->z = lanes[2];
    vector->w = lanes[3];
}

void x3_sefMemZero(void *dest, int size);
/* The request key block (sefGetRequestKeys), its first 0x2E0 bytes zeroed by sevInitPtAllocator. */
extern SefLinkedContext x3_sefRequestKeyBlock;

/* PORT: the records of what the pictures between two logic frames show (see sefShowBegin). */
static void sefShowForgetPoint(int handle);
static void sefShowForgetRecord(int index);
static void sefShowForgetEntries(void);
static void sefShowForgetProbeViews(void);

/* Clears the particle allocator state and the request key block, then fills the free-slot ring with 0..passCount-1. */
void x3_sevInitPtAllocator(void) {
    int i;
    int allocatorCount;

    x3_sefMemZero(x3_sefPtAllocatorState, (int)sizeof(*x3_sefPtAllocatorState));
    x3_sefMemZero(&x3_sefRequestKeyBlock, (int)offsetof(SefLinkedContext, unmodeled_2E0));
    allocatorCount = x3_sefPtAllocCount;
    for (i = 0; i < allocatorCount; i++) {
        x3_sefPtFreeSlots[i] = i;
        sefShowForgetPoint(i);
    }
    sefShowForgetEntries();
    sefShowForgetProbeViews();
}

/* Takes the next free slot index from the sefPtFreeSlots ring (head side); returns -1 when the ring is empty. */
int x3_sevAllocPtAllocator(void) {
    SefPointPool *ring = x3_sefPtAllocatorState;
    int head = ring->freeHead;
    int nextHead = head + 1;
    int allocatedSlot;

    if (!(nextHead < x3_sefPtAllocCount)) {
        nextHead = 0;
    }
    if (nextHead == ring->freeTail) {
        return -1;
    }
    allocatedSlot = x3_sefPtFreeSlots[head];
    ring->freeHead = nextHead;
    sefShowForgetPoint(allocatedSlot);
    return allocatedSlot;
}

/* Returns a point slot to the free ring; invalid slots and a full ring are ignored. */
void x3_sevFreePtAllocator(int freedSlot) {
    SefPointPool *ring = x3_sefPtAllocatorState;
    int tail = ring->freeTail;
    int nextTail;

    if (freedSlot < 0) {
        return;
    }
    if (!(freedSlot < x3_sefPtAllocCount)) {
        return;
    }
    if (ring->freeHead == tail) {
        return;
    }
    nextTail = tail + 1;
    x3_sefPtFreeSlots[tail] = freedSlot;
    ring->freeTail = nextTail;
    if (!(nextTail < x3_sefPtAllocCount)) {
        ring->freeTail = 0;
    }
}

/* One 8-byte key of a keyframe table: the time is read unsigned, link is the signed index of the next key (-1 ends
 * the track) and value is the sample the key holds. */

/* Advances a keyframe cursor by one frame step and returns the key it is on afterwards. When the step reaches the
 * next key, the cursor moves to it, or to the key its link names. */
SefKeyframeEntry *x3_sefAdvanceKeyframeCursor(SefKeyframeEntry *keyTable, SefTrackCursor *cursor) {
    f32 jumpTime;
    f32 frameTime;
    s32 linkedIndex;
    SefKeyframeEntry *currentKey;

    frameTime = cursor->time + x3_sefKeyframeStepBlock.trackStep;
    currentKey = &keyTable[cursor->keyIndex];
    cursor->time = frameTime;
    if ((frameTime < SEF_TRACK_END_TIME) && (currentKey[1].time <= frameTime)) {
        currentKey++;
        linkedIndex = currentKey->nextKeyIndex;
        if (linkedIndex >= 0) {
            cursor->keyIndex = (u16)currentKey->nextKeyIndex;
            currentKey = &keyTable[linkedIndex];
            jumpTime = currentKey->time + x3_sefKeyframeStepBlock.trackStep;
            cursor->time = jumpTime;
        } else {
            cursor->keyIndex = (u16)cursor->keyIndex + 1;
        }
    }
    return currentKey;
}

/* Advances the cursor by the track frame step, hops to the linked key when the next key is reached, and returns the
 * current key. */
SefTrackKey16 *x3_sefAdvanceVectorKeyframeCursor(SefTrackKey16 *keyTable, SefTrackCursor *cursor) {
    f32 frameTime;
    s32 linkedIndex;
    SefTrackKey16 *currentKey;

    frameTime = cursor->time + x3_sefKeyframeStepBlock.trackStep;
    currentKey = &keyTable[cursor->keyIndex];
    cursor->time = frameTime;
    if ((frameTime < SEF_TRACK_END_TIME) && (currentKey[1].key <= frameTime)) {
        currentKey++;
        linkedIndex = currentKey->nextKeyIndex;
        if (linkedIndex >= 0) {
            cursor->keyIndex = linkedIndex;
            currentKey = &keyTable[linkedIndex];
            cursor->time = currentKey->key;
        } else {
            cursor->keyIndex = (u16)cursor->keyIndex + 1;
        }
    }
    return currentKey;
}

/* Advances a track cursor by one frame step and returns the key it is on afterwards. When the step reaches the
 * next key, the cursor moves to it, or to the key its link names. */
SefTrackKey *x3_sefAdvanceTrackCursor(SefTrackKey *keys, SefTrackCursor *cursor) {
    f32 frameTime;
    int wholeFrame;
    SefTrackKey *currentKey;
    short nextKeyIndex;

    frameTime = cursor->time + x3_sefKeyframeStepBlock.trackStep;
    currentKey = &keys[cursor->keyIndex];
    wholeFrame = frameTime;
    cursor->time = frameTime;
    if (wholeFrame < SEF_TRACK_END_KEY && currentKey->key != SEF_TRACK_END_KEY && wholeFrame >= (currentKey + 1)->key) {
        currentKey++;
        nextKeyIndex = (short)currentKey->nextKeyIndex;
        if (nextKeyIndex >= 0) {
            cursor->keyIndex = currentKey->nextKeyIndex;
            currentKey = &keys[nextKeyIndex];
            cursor->time = currentKey->key;
        } else {
            cursor->keyIndex = (u16)cursor->keyIndex + 1;
        }
    }
    return currentKey;
}

/* Advances a vector track cursor by one frame step: the same walk as sefAdvanceTrackCursor over 16-byte keys
 * (key time at +0x0C, the signed link at +0x0E). */
SefTrackKey16 *x3_sefAdvanceVectorTrackCursor(SefTrackKey16 *keys, SefTrackCursor *cursor) {
    f32 frameTime;
    int wholeFrame;
    SefTrackKey16 *currentKey;
    signed char nextKeyIndex;

    frameTime = cursor->time + x3_sefKeyframeStepBlock.trackStep;
    currentKey = &keys[cursor->keyIndex];
    wholeFrame = frameTime;
    cursor->time = frameTime;
    if (wholeFrame < SEF_TRACK_END_KEY && currentKey->key != SEF_TRACK_END_KEY && wholeFrame >= (currentKey + 1)->key) {
        currentKey++;
        nextKeyIndex = currentKey->nextKeyIndex;
        if (nextKeyIndex >= 0) {
            cursor->keyIndex = nextKeyIndex;
            currentKey = &keys[nextKeyIndex];
            cursor->time = currentKey->key;
        } else {
            cursor->keyIndex = (u16)cursor->keyIndex + 1;
        }
    }
    return currentKey;
}

void x3_sefFreeEffectData(SefEffectSlot *slot, unsigned int index);

/* Picks the four keys around keys[0] for a Hermite segment: the previous key (keys[0] itself at the first key),
 * the next key and the key after it, which follows the link of keys[1] when it has one. A key whose time is 4096
 * is the end of the track, so the next key then stays keys[0]. */
void x3_MMathHermiteKeyNeighbors(SefHermiteKey *keys, SefHermiteKey **outPreviousKey, SefHermiteKey **outCurrentKey,
                                 SefHermiteKey **outNextKey, SefHermiteKey **outAfterNextKey) {
    SefHermiteKey *previousKey;
    SefHermiteKey *nextKey;
    SefHermiteKey *afterNextKey;

    previousKey = &keys[-1];
    if (keys[0].key == 0) {
        previousKey = keys;
    }
    nextKey = &keys[1];
    afterNextKey = &keys[2];
    if (keys[1].key == SEF_TRACK_END_KEY) {
        nextKey = keys;
        afterNextKey = keys;
    } else if (keys[1].nextKeyIndex >= 0) {
        afterNextKey = &keys[keys[1].nextKeyIndex];
    }
    if (keys[2].key == SEF_TRACK_END_KEY && keys[1].nextKeyIndex < 0) {
        afterNextKey = nextKey;
    }
    *outPreviousKey = previousKey;
    *outCurrentKey = keys;
    *outNextKey = nextKey;
    *outAfterNextKey = afterNextKey;
}

/* Maps the elapsed time of a segment of the given duration to an eased fraction in 0..1: ease mode 1 is an
 * in-out quartic, 2 an ease-in square, 3 an ease-out square, any other mode is linear. */
float x3_sefEaseCurve(int easeMode, float time, float duration) {
    float scale;
    float halfDuration;
    float doubled;
    float rate;

    scale = zgs_console_div(1.0f, duration);
    switch (easeMode) {
    case 1:
        doubled = scale + scale;
        halfDuration = duration * 0.5f;
        if (time <= halfDuration) {
            rate = time * doubled;
            rate = rate * rate * rate * rate * 0.5f;
        } else {
            rate = 1.0f - (time - halfDuration) * doubled;
            rate = 1.0f - rate * rate * rate * rate * 0.5f;
        }
        break;
    case 2:
        rate = time * scale;
        rate = rate * rate;
        break;
    case 3:
        rate = 1.0f - time * scale;
        rate = 1.0f - rate * rate;
        break;
    default: rate = time * scale; break;
    }
    if (rate < 0.0f) {
        rate = 0.0f;
    }
    if (rate > 1.0f) {
        rate = 1.0f;
    }
    return rate;
}

/* The curve kind (low nibble of curveFlags) that selects the Hermite segment. */
#define SEF_CURVE_KIND_HERMITE 1
/* The low nibble of curveFlags is the curve kind; the high nibble is the ease mode. */
#define SEF_CURVE_KIND_MASK 0xF
#define SEF_CURVE_EASE_SHIFT 4

struct MMathHermiteKey;
void x3_MMathEvalHermiteKeys(Vector4 *outPoint, struct MMathHermiteKey *keys, float time);
float x3_vu0CopyMatrixWithTranslation(Vector4 *dstMatrix, Matrix4 srcMatrix, Vector4 *translationRow,
                                      Vector4 *direction);

/* Samples the vector track of cursor into cursor->value: advances the track, then eases the segment that starts at
 * the current key (a plain segment, or a Hermite one when its curve kind is SEF_CURVE_KIND_HERMITE). Returns 0
 * when the track is already at its end key, 1 otherwise. */
int x3_sefSampleVectorCurveTrack(SefHermiteKey *keys, SefVectorTrackCursor *cursor) {
    Vector4 *trackValue;
    SefHermiteKey *curveKey;
    SefHermiteKey *previousKey;
    SefHermiteKey *currentKey;
    SefHermiteKey *nextKey;
    SefHermiteKey *afterNextKey;
    Vector4 prm;
    Vector4 tangent;
    int keyStartTime;
    float keySpan;
    float easedFraction;

    trackValue = &cursor->value;
    if ((&keys[cursor->track.keyIndex])[1].key == SEF_TRACK_END_KEY) {
        return 0;
    }
    curveKey = (SefHermiteKey *)x3_sefAdvanceVectorKeyframeCursor((SefTrackKey16 *)keys, &cursor->track);
    keyStartTime = curveKey->key;
    keySpan = (float)((curveKey + 1)->key - keyStartTime);
    if (keySpan != 0.0f) {
        easedFraction = x3_sefEaseCurve(curveKey->curveFlags >> SEF_CURVE_EASE_SHIFT,
                                        cursor->track.time - (float)keyStartTime, keySpan);
        switch (curveKey->curveFlags & SEF_CURVE_KIND_MASK) {
        case 0:
        default: x3_MMathLerpKeyPoint(trackValue, (Vector4 *)curveKey, (Vector4 *)(curveKey + 1), easedFraction); break;
        case SEF_CURVE_KIND_HERMITE:
            x3_MMathHermiteKeyNeighbors(curveKey, &previousKey, &currentKey, &nextKey, &afterNextKey);
            x3_MMathCalcHermitePrm(&prm, &tangent, (Vector4 *)previousKey, (Vector4 *)currentKey, (Vector4 *)nextKey,
                                   (Vector4 *)afterNextKey);
            x3_MMathCalcHermite((float *)trackValue, &prm, &tangent, (Vector4 *)currentKey, (Vector4 *)nextKey,
                                easedFraction);
            break;
        }
    }
    return 1;
}

/* Samples a colour track at the cursor's time: the two keys the cursor spans
 * are interpolated per lane, scaled by the track's colour, clamped to 255 and
 * stored as integers in the cursor's colour lanes (the fourth lane is 0). */
void x3_sefSampleColorTrack(SefTrackKey16 *keys, SefColorTrackCursor *cursor, const Vector4 *scale) {
    SefTrackKey16 *key;
    int *lanes;
    short start;
    short end;
    float fraction;

    key = &keys[cursor->track.keyIndex];
    if ((key + 1)->key != SEF_TRACK_END_KEY) {
        lanes = cursor->color;
        key = x3_sefAdvanceVectorTrackCursor(keys, &cursor->track);
        start = key->key;
        end = (key + 1)->key;
        if (start != end) {
            float lerp[3];
            float scaled[3];
            int lane;

            fraction = zgs_console_div(cursor->track.time - (float)start, (float)(end - start));
            for (lane = 0; lane < 3; lane++) {
                lerp[lane] = (key[1].value[lane] - key[0].value[lane]) * fraction + key[0].value[lane];
            }
            scaled[0] = scale->x * lerp[0];
            scaled[1] = scale->y * lerp[1];
            scaled[2] = scale->z * lerp[2];
            for (lane = 0; lane < 3; lane++) {
                lanes[lane] = zgs_vec_to_fixed(zgs_vec_min(scaled[lane], 255.0f), 0);
            }
            lanes[3] = 0;
        }
    }
}

/* Samples the key track at cursor->time (linear between keys, held at the end key) into cursor->sampled. */
void x3_sefSampleTrack(SefTrackKey *keys, SefTrackCursor *cursor) {
    SefTrackKey *key;
    f32 sample;

    key = &keys[cursor->keyIndex];
    if ((key + 1)->key == SEF_TRACK_END_KEY) {
        sample = key->sampleValue;
    } else {
        key = x3_sefAdvanceTrackCursor(keys, cursor);
        if (key->key == (key + 1)->key) {
            return;
        }
        sample = ((key + 1)->sampleValue - key->sampleValue) *
                     (zgs_console_div((cursor->time - key->key), ((key + 1)->key - key->key))) +
                 key->sampleValue;
    }
    cursor->sampled = sample;
}

/* Samples the key track like sefSampleTrack but stores an s16 result, and does nothing at the end key. */
void x3_sefSampleTrackTruncated(SefTrackKey *keys, SefTrackCursor *cursor) {
    SefTrackKey *key;
    f32 sample;

    key = &keys[cursor->keyIndex];
    if (key->key == SEF_TRACK_END_KEY || (key + 1)->key == SEF_TRACK_END_KEY) {
        return;
    }
    key = x3_sefAdvanceTrackCursor(keys, cursor);
    if (key->key == (key + 1)->key) {
        return;
    }
    sample = ((key + 1)->sampleValue - key->sampleValue) *
                 (zgs_console_div((cursor->time - key->key), ((key + 1)->key - key->key))) +
             key->sampleValue;
    cursor->sampled_s16 = (int)(sample);
}

/* Advances the keyframe cursor on keyTable and stores its sample value in cursor->sampled. */
void x3_sefSampleKeyframeTrack(SefKeyframeEntry *keyTable, SefTrackCursor *cursor) {
    cursor->sampled = x3_sefAdvanceKeyframeCursor(keyTable, cursor)->sampleValue;
}

/* Advances the track cursor on keys and stores its sample value in cursor->sampleValue. */
void x3_sefSampleKeyframeValue(SefKeyframe *keys, SefKeyCursor *cursor) {
    cursor->sampleValue =
        ((SefKeyframe *)x3_sefAdvanceTrackCursor((SefTrackKey *)keys, (SefTrackCursor *)cursor))->sampleValue;
}

/* Builds in destination the rotation that turns axis onto the normalized direction (MMathMatrixBetweenVectors);
 * returns 0 without touching destination for a zero direction. */
int x3_sefSetSlotDirection(Matrix4 *directionMatrix, const Vector4 *direction, const Vector4 *axis) {
    Vector4 normalized;
    int isZeroDirection;

    isZeroDirection = ((*(int *)&direction->z | *(u64 *)direction) == 0);
    if (isZeroDirection) {
        return 0;
    }
    x3_MMathNormalizeVector2(&normalized, direction);
    x3_MMathMatrixBetweenVectors(directionMatrix, axis, &normalized);
    return 1;
}

/* Sets the slot matrix direction along axis from minuend - subtrahend. */
int x3_sefSetSlotDirectionBetween(void *slotMatrix, Vector4 *minuend, Vector4 *subtrahend, const Vector4 *axis) {
    Vector4 delta;

    Vu0SefSubVectorXYZ(&delta, minuend, subtrahend);
    return x3_sefSetSlotDirection(slotMatrix, &delta, axis);
}

/* result = the normalized (first - second) when flags has 0x400, else the
 * normalized (second - first); xyz only, w becomes 1 (vu0NormalizeInPlace). */
void x3_sefNormalizeDifference(Vector4 *result, const Vector4 *first, const Vector4 *second, int flags) {
    Vector4 difference = *first;

    if ((flags & 0x400) != 0) {
        difference.x = first->x - second->x;
        difference.y = first->y - second->y;
        difference.z = first->z - second->z;
    } else {
        difference.x = second->x - first->x;
        difference.y = second->y - first->y;
        difference.z = second->z - first->z;
    }
    x3_vu0NormalizeInPlace(&difference);
    *result = difference;
}

typedef struct SefAlignedMatrix4 {
    AlignedVector4 r[4];
} SefAlignedMatrix4;

/* The motion parameters of the points of the line being stepped (sefMotionFloorCurve, 0x20 bytes), filled by
 * sefUpdateLineRecord and read by the point step. The record step writes the floor base from the actor of a record. */
typedef struct SefPointMotion {
    int drawFlags;        /* +0x00: bit 0x100 of the line flags */
    float gravityStep;    /* +0x04: the gravity of the line times the step, in hundredths */
    float bounceScale;    /* +0x08: the bounce factor of the line; nonzero lets a motion curve follow the floor */
    float floorY;         /* +0x0C: the floor height of the line plus the floor base */
    float floorBase;      /* +0x10 */
    short keyMatched;     /* +0x14: 1 when the second position track has kind 0x241 in both header words */
    short hermiteEnabled; /* +0x16: the header word before the direction keys, nonzero for a motion curve */
    SefTrackKey16 *keys;  /* +0x18: the direction keys of the line */
} SefPointMotion;

extern SefPointMotion x3_sefMotionFloorCurve;

/* The curve matrix the point step keeps in the work area (+0x10) becomes the current matrix of the vector library,
 * turned by the point's angles in the order Y, X, Z, with row 2 scaled by length; point goes through it (rows 0 to 3
 * times x, y, z and w, summed in that order). The original kept that matrix in vector registers between these steps. */
static Vector4 sefCurvePointThroughMatrix(const SefPoint *point, float length, Vector4 input) {
    int lane;

    memcpy(x3_vu0CurrentMatrix, &SEF_SCRATCHPAD(Matrix4, 0x10), sizeof(Matrix4));
    x3_vu0RotateCurrentYXZ((Vector4 *)&point->angles);
    for (lane = 0; lane < 4; lane++) {
        x3_vu0CurrentMatrix[2][lane] = x3_vu0CurrentMatrix[2][lane] * length;
    }
    return zgs_vec_apply(x3_vu0CurrentMatrix, input);
}

/* The xyz of a key with w = 1 (the original moved w from the constant register, whose w is 1). */
static inline Vector4 sefKeyPointW1(const SefTrackKey16 *key) {
    return zgs_vec_make(key->value[0], key->value[1], key->value[2], 1.0f);
}

/* Raises point->y to sefMotionFloorCurve.floorY when it is below the floor. */
static inline void SefClampPointToFloor(Vector4 *point) {
    if (point->y < x3_sefMotionFloorCurve.floorY) {
        point->y = x3_sefMotionFloorCurve.floorY;
    }
}

/* Evaluates the key track of the point at its time into the work point (+0x1D0 of the work area): a single key or
 * the end of the track copies that key's point, two keys interpolate, and the Hermite case uses four neighbour keys.
 * transform is applied to the points, and the result is clamped to the floor. */
void x3_sefEvaluateKeyTrackPoint(SefPoint *keyObject, Matrix4 transform) {
    SefTrackKey16 *curveKeys;
    SefTrackKey16 *firstKey;
    Vector4 *workPoint = &SEF_SCRATCHPAD(Vector4, 0x1D0);
    Vector4 outPoints[2];
    SefTrackKey16 *neighborKeys[4];
    Vector4 hermitePoints[4];
    Vector4 tangents[2];
    float matrixLength;
    float fraction;
    int j;
    int frame;
    int foundIndex;
    int keyCount;
    int index;
    int useInterp;
    int i;

    curveKeys = x3_sefMotionFloorCurve.keys;
    frame = keyObject->motionTime;
    matrixLength = x3_vu0CopyMatrixWithTranslation(&SEF_SCRATCHPAD(Vector4, 0x10), transform,
                                                   (Vector4 *)&keyObject->origin, (Vector4 *)&keyObject->target);
    foundIndex = -1;
    useInterp = 1;
    index = 0;
    keyCount = 0;
    for (; curveKeys[index].key != 0x1000; index++) {
        if (frame < curveKeys[index].key && foundIndex < 0) {
            foundIndex = index - 1;
        }
        keyCount++;
    }
    if (keyCount <= 0) {
        *workPoint = zgs_vec_origin();
        useInterp = 0;
    } else if (keyCount == 1) {
        *workPoint = sefKeyPointW1(curveKeys);
        useInterp = 0;
    }
    if (frame < curveKeys[0].key) {
        keyCount = 1;
    }
    if (foundIndex < 0 || foundIndex == keyCount - 1) {
        *workPoint = sefKeyPointW1(&curveKeys[keyCount - 1]);
        useInterp = 0;
    }
    if (useInterp) {
        firstKey = &curveKeys[foundIndex];
        fraction = x3_sefEaseCurve(firstKey->curveFlags >> 4, keyObject->motionTime - firstKey->key,
                                   firstKey[1].key - firstKey->key);
        switch (firstKey->curveFlags & 0xf) {
        case 0:
        default:
            for (i = 0; i < 2; i++) {
                outPoints[i] = sefCurvePointThroughMatrix(keyObject, matrixLength, sefKeyPointW1(&firstKey[i]));
                SefClampPointToFloor(&outPoints[i]);
            }
            x3_MMathLerpKeyPoint(workPoint, &outPoints[0], &outPoints[1], fraction);
            return;
        case 1:
            x3_MMathHermiteKeyNeighbors(firstKey, &neighborKeys[0], &neighborKeys[1], &neighborKeys[2],
                                        &neighborKeys[3]);
            for (j = 0; j < 4; j++) {
                hermitePoints[j] = sefCurvePointThroughMatrix(keyObject, matrixLength, sefKeyPointW1(neighborKeys[j]));
                SefClampPointToFloor(&hermitePoints[j]);
            }
            x3_MMathCalcHermitePrm(&tangents[0], &tangents[1], &hermitePoints[0], &hermitePoints[1], &hermitePoints[2],
                                   &hermitePoints[3]);
            x3_MMathCalcHermite((float *)workPoint, &tangents[0], &tangents[1], &hermitePoints[1], &hermitePoints[2],
                                fraction);
            return;
        }
    }
    *workPoint = sefCurvePointThroughMatrix(keyObject, matrixLength, *workPoint);
    SefClampPointToFloor(workPoint);
}

void x3_xglMatrix2Quaternion(Vector4 *quaternion, Matrix4 matrix);
void *x3_vu0NormalizeXyzwTo(void *normalizedVector, void *inputVector);
float x3_MMathCalcLength(const Vector4 *vector);
float x3_MMathCalcDistSquared(const Vector4 *a, const Vector4 *b);
extern s32 x3_sefVectorMode;
extern SefPoint *x3_gSefLinkedMotionObject;
extern const Vector4 x3_sefDefaultAxis[2];
extern const Vector4 x3_sefDefaultPoint;

/* The work direction (+0x220 of the work area) blended toward the unit z axis: (unit - basis) * blend + basis * 1 on
 * x, y and z, w kept from basis. */
static inline void sefBlendBasis(const Vector4 *basis, float blend) {
    Vector4 blended = *basis;

    blended.x = (0.0f - basis->x) * blend + basis->x * 1.0f;
    blended.y = (0.0f - basis->y) * blend + basis->y * 1.0f;
    blended.z = (1.0f - basis->z) * blend + basis->z * 1.0f;
    SEF_SCRATCHPAD(Vector4, 0x220) = blended;
}

/* Computes this frame's motion of a point into out and the point's delta. The rotation is rebuilt from the
 * quaternion. A motion curve (the line's direction keys with their header word set) returns 0 after its own step.
 * Otherwise the work direction is blended and turned by the matrix the kind selects, the step length is applied and
 * the quaternion is rewritten (returns 1). */
int x3_sefComputeMotionStep(Vector4 *out, SefPoint *object, int kind, float blend) {
    Matrix4 rotation;
    Matrix4 *selectedMatrix = 0;
    int basisRefreshed = 0;
    SefPointMotion *curve;
    SefLinkedContext *request = &x3_sefRequestKeyBlock;
    Vector4 *basis = (Vector4 *)&object->direction;
    Vector4 *quaternion;
    Vector4 *workDirection = &SEF_SCRATCHPAD(Vector4, 0x220);
    Vector4 work;
    SefLineData *line = x3_sefStepRefs.line;
    short keyClass;
    float frameStep;

    frameStep = (object->baseSpeed + object->extraSpeed) * x3_sefKeyframeStepBlock.trackStep;
    keyClass = line->angleKeys != 0 ? ((short *)line->angleKeys)[-9] : 0;
    if (keyClass == 0x3000 && x3_sefVectorMode == 0) {
        frameStep *= x3_MMathCalcLength((Vector4 *)request->kind256Matrix);
    }
    if (SEF_SCRATCHPAD(s32, 0x2B0) != 0) {
        frameStep *= SEF_SCRATCHPAD(float, 0x27C);
    }
    quaternion = (Vector4 *)&object->quaternion;
    x3_MMathQuatToMatrix((Vector4 *)rotation, quaternion);
    curve = &x3_sefMotionFloorCurve;
    if (curve->hermiteEnabled != 0) {
        Vector4 *hermitePoint = &SEF_SCRATCHPAD(Vector4, 0x1D0);
        float hermiteLength;

        if (!(object->flags & 2)) {
            object->flags |= 2;
            x3_vu0SetRotationFromDirection(rotation, (Vector4 *)&object->target, (Vector4 *)&object->origin);
        }
        if (curve->bounceScale != 0.0f) {
            x3_sefEvaluateKeyTrackPoint(object, rotation);
            *out = zgs_vec_sub_xyz(*hermitePoint, object->position);
            object->delta = *out;
            object->position = *hermitePoint;
            x3_rotationMatrixToQuaternion(quaternion, (Matrix4 *)rotation);
            x3_vu0NormalizeXyzwTo(quaternion, quaternion);
            return 0;
        }
        hermiteLength = x3_vu0CopyMatrixWithTranslation(&SEF_SCRATCHPAD(Vector4, 0x10), rotation,
                                                        (Vector4 *)&object->origin, (Vector4 *)&object->target);
        x3_MMathEvalHermiteKeys(hermitePoint, (struct MMathHermiteKey *)curve->keys, object->motionTime);
        *hermitePoint = sefCurvePointThroughMatrix(object, hermiteLength, *hermitePoint);
        *out = zgs_vec_sub_xyz(*hermitePoint, object->position);
        object->delta = *out;
        object->position = *hermitePoint;
        x3_xglMatrix2Quaternion(quaternion, rotation);
        x3_vu0NormalizeXyzwTo(quaternion, quaternion);
        return 0;
    }
    if (frameStep == 0.0f) {
        *out = zgs_vec_origin();
        return 1;
    }
    if (blend != 0.0f && kind != 0) {
        sefBlendBasis(basis, blend);
    } else {
        *workDirection = *basis;
    }
    if (blend != 0.0f || !(object->flags & 2)) {
        object->flags |= 2;
        basisRefreshed = 1;
        if (kind >= 32) {
            if (SEF_SCRATCHPAD(s32, 0x2D4) != 0) {
                x3_sefNormalizeDifference(workDirection, (Vector4 *)&object->target, (Vector4 *)&object->position,
                                          SEF_SCRATCHPAD(s32, 0x2D4));
                if (blend != 0.0f) {
                    if (x3_MMathCalcDistSquared((Vector4 *)&object->target, (Vector4 *)&object->position) <
                        frameStep * frameStep) {
                        *workDirection = zgs_vec_sub_xyz(object->target, object->position);
                    }
                }
            } else {
                selectedMatrix = &rotation;
                if (blend != 0.0f && x3_MMathCalcDistSquared((Vector4 *)&object->target, (Vector4 *)&object->position) <
                                         frameStep * frameStep) {
                    selectedMatrix = 0;
                    *workDirection = zgs_vec_sub_xyz(object->target, object->position);
                } else {
                    x3_vu0SetRotationFromDirection(*selectedMatrix, (Vector4 *)&object->target,
                                                   (Vector4 *)&object->position);
                }
            }
        } else if (kind == 16) {
            SefPoint *linked = x3_gSefLinkedMotionObject;

            if (linked != 0) {
                if (SEF_SCRATCHPAD(s32, 0x2D4) != 0) {
                    x3_sefNormalizeDifference(workDirection, (Vector4 *)&linked->delta, &x3_sefDefaultPoint,
                                              SEF_SCRATCHPAD(s32, 0x2D4));
                } else {
                    selectedMatrix = &rotation;
                    if (x3_sefSetSlotDirection(selectedMatrix, (Vector4 *)&linked->delta, x3_sefDefaultAxis) != 0) {
                        selectedMatrix = 0;
                        *workDirection = zgs_vec_origin();
                    }
                }
            }
        } else if (kind == 12) {
            if (request->source != 0) {
                selectedMatrix = (Matrix4 *)request->kind256Matrix;
            }
        }
    } else {
        if (SEF_SCRATCHPAD(s32, 0x2D4) != 0) {
            x3_MMathNormalizeVector2(workDirection, (Vector4 *)&object->delta);
        } else if (kind >= 9) {
            selectedMatrix = &rotation;
        }
    }
    work = *workDirection;
    if (selectedMatrix != 0) {
        /* rows 0 to 2 times x, y and z, and row 3 times 1 */
        work = zgs_vec_apply(*selectedMatrix, zgs_vec_make(work.x, work.y, work.z, 1.0f));
    }
    if (frameStep < 0.0f && !basisRefreshed) {
        work = zgs_vec_scale_xyz(work, -frameStep);
    } else {
        work = zgs_vec_scale_xyz(work, frameStep);
    }
    object->delta = work;
    *out = work;
    x3_xglMatrix2Quaternion(quaternion, rotation);
    return 1;
}

Vector4 *x3_MMathApplyMatrix(Vector4 *out, Matrix4 *matrix, const Vector4 *vector);

/* Copies point to savedBefore, transforms point by matrix in place, then copies the result to savedAfter. */
void x3_sefTransformPointSaved(Vector4 *point, Matrix4 *matrix, Vector4 *savedBefore, Vector4 *savedAfter) {
    QuadwordCopyT0(savedBefore, point);
    x3_MMathApplyMatrix(point, matrix, point);
    QuadwordCopyT0(savedAfter, point);
}

/* Transforms point by matrix when it differs from reference on x, y or z; otherwise copies value into point. */
void x3_sefTransformPointIfMoved(Vector4 *point, Vector4 *reference, Matrix4 *matrix, Vector4 *value) {
    if (point->x != reference->x || point->y != reference->y || point->z != reference->z) {
        x3_MMathApplyMatrix(point, matrix, point);
        return;
    }
    QuadwordCopyT0(point, value);
}

extern AlignedVector4 x3_gSefSavedPosA;
extern AlignedVector4 x3_gSefSavedPosB;
extern AlignedVector4 x3_gSefSavedSecondaryPosA;
extern AlignedVector4 x3_gSefSavedSecondaryPosB;

/* The point step's work values that sefLoadLineParameters copies to the work area. */
#define SefCpuBlockInt(o) SEF_SCRATCHPAD(int, o)
#define SefCpuBlockFloat(o) SEF_SCRATCHPAD(float, o)

/* Advances the motion of one point by one step: adds the delta from sefComputeMotionStep (kind, blend) to the
 * position, applies the step velocity and the per-frame drop once per whole frame, then clamps to the floor. The
 * matrices of the part transforms are in the work area (+0x50 to +0x1CF). */
void x3_sefAdvanceMotionState(SefPoint *state, s32 kind, f32 blend) {
    Vector4 velocityStep;
    Vector4 *tempDelta = &SEF_SCRATCHPAD(Vector4, 0x1E0);

    state->motionTime += x3_sefKeyframeStepBlock.trackStep;
    if (SefCpuBlockInt(0x2B0) != 0) {
        x3_sefTransformPointSaved((Vector4 *)&state->position, &SEF_SCRATCHPAD(Matrix4, 0x50), &x3_gSefSavedPosA,
                                  &x3_gSefSavedPosB);
    }
    if (SefCpuBlockInt(0x2B4) != 0) {
        x3_sefTransformPointSaved((Vector4 *)&state->position, &SEF_SCRATCHPAD(Matrix4, 0xD0), &x3_gSefSavedPosA,
                                  &x3_gSefSavedPosB);
        x3_sefTransformPointSaved((Vector4 *)&state->target, &SEF_SCRATCHPAD(Matrix4, 0x150),
                                  &x3_gSefSavedSecondaryPosA, &x3_gSefSavedSecondaryPosB);
    }
    if (!(state->flags & 1)) {
        if (x3_sefComputeMotionStep(tempDelta, state, kind, blend) == 0) {
            if (SefCpuBlockInt(0x2B0) != 0) {
                x3_MMathApplyMatrix((Vector4 *)&state->position, &SEF_SCRATCHPAD(Matrix4, 0x90),
                                    (Vector4 *)&state->position);
            }
            if (SefCpuBlockInt(0x2B4) != 0) {
                x3_MMathApplyMatrix((Vector4 *)&state->position, &SEF_SCRATCHPAD(Matrix4, 0x110),
                                    (Vector4 *)&state->position);
                x3_MMathApplyMatrix((Vector4 *)&state->target, &SEF_SCRATCHPAD(Matrix4, 0x190),
                                    (Vector4 *)&state->target);
            }
            return;
        }
        if (SefCpuBlockFloat(0x274) >= 0.0f || state->position.y != SefCpuBlockFloat(0x278)) {
            state->position = zgs_vec_add_xyz(state->position, *tempDelta);
        }
    } else {
        *tempDelta = zgs_vec_origin();
    }
    velocityStep = zgs_vec_scale_xyz(state->velocity, x3_sefKeyframeStepBlock.trackStep);
    if (SefCpuBlockInt(0x280) != 0) {
        state->position.y -= SefCpuBlockFloat(0x270);
    } else {
        s32 frame = (s32)state->motionTime;
        if (frame != state->frame) {
            state->velocity.y -= SefCpuBlockFloat(0x270);
            state->frame = frame;
        }
    }
    state->position = zgs_vec_add_xyz(state->position, velocityStep);
    if (SefCpuBlockInt(0x2B0) != 0) {
        x3_sefTransformPointIfMoved((Vector4 *)&state->position, &x3_gSefSavedPosB, &SEF_SCRATCHPAD(Matrix4, 0x90),
                                    &x3_gSefSavedPosA);
    }
    if (SefCpuBlockInt(0x2B4) != 0) {
        x3_sefTransformPointIfMoved((Vector4 *)&state->position, &x3_gSefSavedPosB, &SEF_SCRATCHPAD(Matrix4, 0x110),
                                    &x3_gSefSavedPosA);
        x3_sefTransformPointIfMoved((Vector4 *)&state->target, &x3_gSefSavedSecondaryPosB,
                                    &SEF_SCRATCHPAD(Matrix4, 0x190), &x3_gSefSavedSecondaryPosA);
    }
    if (SefCpuBlockFloat(0x274) > 0.0f) {
        if (state->position.y <= SefCpuBlockFloat(0x278)) {
            if (!(state->flags & 1)) {
                state->velocity = zgs_vec_add_xyz(*tempDelta, state->velocity);
            }
            state->flags |= 1;
            state->position.y = SefCpuBlockFloat(0x278);
            state->velocity = zgs_vec_scale_xyz(state->velocity, SefCpuBlockFloat(0x274));
            if (state->velocity.y < 0.0f) {
                state->velocity.y = -state->velocity.y;
            }
        }
    } else if (SefCpuBlockFloat(0x274) < 0.0f) {
        if (state->position.y <= SefCpuBlockFloat(0x278)) {
            state->position.y = SefCpuBlockFloat(0x278);
        }
    }
}

typedef struct SefMatrixEntry {
    int key;           /* +0x00 */
    int matrixIndex;   /* +0x04 */
    float position[3]; /* +0x08 */
    float rotation[3]; /* +0x14: x, y, z */
} SefMatrixEntry;

typedef struct SefMatrixTable {
    unsigned char unmodeled_00[0x8];
    unsigned int count; /* +0x08 */
    unsigned char unmodeled_0C[0x10 - 0x0C];
    SefMatrixEntry entries[1]; /* +0x10, the table continues past this first entry */
} SefMatrixTable;

/* sefRotateBlockUpdate works on a point: its start rotation (+0x40), the normalized rotation (+0x60), the angle
 * cursor's header value (+0x198), the angles (+0x1A0) and the flags. */

void x3_xglCurMatrixSet(const Matrix4 matrix);
void x3_xglCurMatrixGet(Matrix4 matrix);
void x3_xglCurMulTranslate(const float position[3]);
void x3_xglCurMulRotateX(float angle);
void x3_xglCurMulRotateY(float angle);
void x3_xglCurMulRotateZ(float angle);
void x3_tiVu0LoadIdentityMatrix(void);
/* The matrix table is the node table of the actor's motion package and the matrices are its joint matrices (the
 * original read them at +0xD8 and +0xF0 of the package, +0x560 of the actor). Loads table entry matrixKey into the
 * current matrix (scaled to unit length when scaleFlag is set),
 * applies the entry's translation and Z, Y, X rotations, and stores the result in out. Returns 0 when the key is
 * absent. */
int x3_sefLoadMatrixEntry(XenoActor *block, int matrixKey, Matrix4 out, int scaleFlag) {
    SefMatrixEntry *entry;
    Matrix4 scaledMatrix;
    float matrixLength;
    int i;
    SefMatrixEntry *entries;

    SefMatrixTable *table = (SefMatrixTable *)block->motionNodeTable;

    if (table == 0) {
        return 0;
    }
    entries = table->entries;
    entry = 0;
    for (i = 0; i < table->count; i++) {
        if (entries[i].key == matrixKey) {
            entry = &entries[i];
            break;
        }
    }
    if (entry == 0) {
        return 0;
    }
    if (scaleFlag != 0) {
        matrixLength = x3_MMathCalcLength((Vector4 *)block->jointMatrices[entry->matrixIndex].m);
        if (0.00001f <= matrixLength && matrixLength < 1.0f) {
            x3_MMathScaleMatrixRotS(&scaledMatrix, &block->jointMatrices[entry->matrixIndex].m, 1.0f / matrixLength);
            x3_xglCurMatrixSet(scaledMatrix);
        } else {
            x3_xglCurMatrixSet(block->jointMatrices[entry->matrixIndex].m);
        }
    } else {
        x3_tiVu0LoadIdentityMatrix();
    }
    if (entry->position[0] != 0.0f || entry->position[1] != 0.0f || entry->position[2] != 0.0f) {
        x3_xglCurMulTranslate(entry->position);
    }
    if (entry->rotation[2] != 0.0f) {
        x3_xglCurMulRotateZ(entry->rotation[2]);
    }
    if (entry->rotation[1] != 0.0f) {
        x3_xglCurMulRotateY(entry->rotation[1]);
    }
    if (entry->rotation[0] != 0.0f) {
        x3_xglCurMulRotateX(entry->rotation[0]);
    }
    x3_xglCurMatrixGet(out);
    return 1;
}

void *x3_vu0QuatToMatrix(Matrix4 *matrix, AlignedVector4 *quaternion);
void x3_rotationMatrixNormalizedToQuaternion(AlignedVector4 *quaternion, Matrix4 *matrix);
int x3_quaternionFromToRotation(AlignedVector4 *quaternion, AlignedVector4 *fromVector, AlignedVector4 *toVector);
AlignedVector4 *x3_vu0QuaternionMultiply(AlignedVector4 *product, AlignedVector4 *lhs, AlignedVector4 *rhs);
void *x3_vu0NormalizeXyzwTo(void *normalizedVector, void *inputVector);
int x3_sefDirectionToAngles(Vector4 *destination, const Vector4 *from, const Vector4 *to);
void x3_sefGetSourceMatrix(void *matrix, int kindBits);
Matrix4 *x3_MMathMulMatrix(Matrix4 *out, Matrix4 *rhs, Matrix4 *lhs);
int x3_sefLoadMatrixEntry(XenoActor *block, int matrixKey, Matrix4 out, int scaleFlag);

/* True when x, y and z are all +0 (the original tests the bits of the low doubleword and of z, so -0 is not zero). */
static int SefIsZeroVector(const AlignedVector4 *vector) {
    unsigned int words[3];
    memcpy(words, vector, sizeof(words));
    return (words[0] | words[1] | words[2]) == 0;
}

/* Writes into out the quaternion that turns sefDefaultAxis onto the normalized direction. */
static void SefSetAxisFromDirection(AlignedVector4 *out, AlignedVector4 *direction) {
    AlignedVector4 normalized;
    x3_MMathNormalizeVector2((Vector4 *)&normalized, (const Vector4 *)direction);
    x3_quaternionFromToRotation(out, (AlignedVector4 *)&x3_sefDefaultAxis[0], &normalized);
}

/* Recomputes the point's direction (+0x90) and matrix for kind: the direction comes from the key block, the linked
 * point or the quaternion (+0x60), selector picks the source, and the matrix is rebuilt from the quaternion. */
void x3_sefUpdateDirectionState(SefPoint *state, int selector, int kind, int flags) {
    AlignedVector4 direction;
    AlignedVector4 quaternion;
    Matrix4 deltaMatrix;
    int first = 0;
    int useDeltaMatrix;
    AlignedVector4 *directionTemp = &SEF_SCRATCHPAD(AlignedVector4, 0x1E0);

    if (kind == 0x4000 || kind == 0x2000) {
        first = 1;
    }
    useDeltaMatrix = 0;
    direction = state->row90;
    quaternion = state->row60;
    if (first || (flags & 2) || !(state->flags & 4)) {
        SefLinkedContext *keyBlock = &x3_sefRequestKeyBlock;
        state->flags |= 4;
        direction = zgs_vec_origin();
        if (kind == 0x2000) {
            *directionTemp = state->velocity;
            if (!(state->flags & 1)) {
                *directionTemp = zgs_vec_add_xyz(*directionTemp, state->delta);
            }
            if (!SefIsZeroVector(directionTemp)) {
                SefSetAxisFromDirection(&direction, directionTemp);
            }
        } else if (kind == 0x3000) {
            /* The original calls sefGetSourceMatrix with the matrix only. Its second argument register still holds
             * selector, which no call before this one has replaced. */
            if (x3_sefStepRefs.line->inUse & 0x40000) {
                x3_sefGetSourceMatrix(deltaMatrix, selector);
                x3_rotationMatrixNormalizedToQuaternion(&direction, &deltaMatrix);
            } else if (x3_sefVectorMode == 0) {
                state->flags |= 0x8000;
                x3_sefGetSourceMatrix(deltaMatrix, selector);
                zgs_vec_store(deltaMatrix[3], zgs_vec_origin());
                useDeltaMatrix = 1;
            }
        } else if (kind == 0x3001) {
            XenoActor *keyActor = 0;
            if (selector & 0x100) {
                keyActor = keyBlock->source;
                selector -= 0x101;
            } else if (selector & 0x200) {
                keyActor = keyBlock->target;
                selector -= 0x201;
            } else if (selector & 0x400) {
                keyActor = keyBlock->actors[0];
                selector -= 0x401;
            } else if (selector & 0x800) {
                keyActor = keyBlock->actors[1];
                selector -= 0x801;
            } else if (selector & 0x1000) {
                keyActor = keyBlock->actors[2];
                selector -= 0x1001;
            }
            if (x3_sefLoadMatrixEntry(keyActor, selector, deltaMatrix, 1) != 0) {
                x3_MMathMulMatrix(&deltaMatrix, (Matrix4 *)keyActor->localMatrix, &deltaMatrix);
                state->flags |= 0x8000;
                zgs_vec_store(deltaMatrix[3], zgs_vec_origin());
                useDeltaMatrix = 1;
            }
        } else if (selector == 0x10) {
            if (x3_gSefLinkedMotionObject != 0) {
                if (flags & 1) {
                    direction = state->quaternion;
                } else if (!SefIsZeroVector(&x3_gSefLinkedMotionObject->delta)) {
                    SefSetAxisFromDirection(&direction, &x3_gSefLinkedMotionObject->delta);
                }
            }
        } else if (selector == 0x100 && kind == selector) {
            memcpy(deltaMatrix, keyBlock->kind256Matrix, sizeof(float[3][4]));
            zgs_vec_store(deltaMatrix[3], zgs_vec_origin());
            useDeltaMatrix = 1;
        } else if (selector == 0x200 && kind == selector) {
            x3_rotationMatrixToQuaternion(&direction, (Matrix4 *)keyBlock->kind512Matrix);
        } else if (selector == 0x241 && kind == selector) {
            x3_rotationMatrixToQuaternion(&direction, (Matrix4 *)keyBlock->directionMatrix);
        } else if (selector >= 0x20) {
            AlignedVector4 *anchor = &state->position;
            if (!first) {
                anchor = &SEF_SCRATCHPAD(AlignedVector4, 0x230);
            }
            if (kind == 0x10) {
                if (x3_gSefLinkedMotionObject != 0) {
                    anchor = &x3_gSefLinkedMotionObject->position;
                }
            }
            if (selector == 0x21) {
                x3_sefDirectionToAngles((Vector4 *)&direction, (const Vector4 *)&state->target,
                                        (const Vector4 *)anchor);
            } else {
                x3_sefDirectionToAngles((Vector4 *)&direction, &SEF_SCRATCHPAD(Vector4, 0x240),
                                        (const Vector4 *)anchor);
            }
        } else {
            x3_vu0QuatToMatrix(&state->matrix, &quaternion);
            return;
        }
    } else if (selector < 0xD) {
        x3_vu0QuatToMatrix(&state->matrix, &quaternion);
        return;
    }
    {
        Matrix4 quatMatrix;
        AlignedVector4 crossed;
        if (useDeltaMatrix) {
            x3_vu0QuatToMatrix(&quatMatrix, &state->row60);
            x3_MMathMulMatrix(&state->matrix, &deltaMatrix, &quatMatrix);
            x3_rotationMatrixToQuaternion(&direction, &deltaMatrix);
            x3_vu0NormalizeXyzwTo(&state->row90, &direction);
        } else {
            x3_vu0NormalizeXyzwTo(&state->row90, &direction);
            x3_vu0QuaternionMultiply(&crossed, &state->row90, &quaternion);
            x3_vu0QuatToMatrix(&state->matrix, &crossed);
        }
    }
}

Vector4 *x3_vu0QuaternionRotateAboutY(Vector4 *destination, Vector4 *source, float scale);
Vector4 *x3_vu0QuaternionRotateAboutX(Vector4 *destination, Vector4 *source, float scale);
Vector4 *x3_vu0QuaternionRotateAboutZ(Vector4 *destination, Vector4 *source, float scale);
Vector4 *x3_quaternionFromAngleY(Vector4 *destination, float scale);
void x3_vu0SetCurrentRotationZ(float angle);

/* Rotates the block's source vector by its Y, X and Z angles and stores the normalized result. With
   computeNormalized == 0 it sets the current matrix to the rotation about Z by base + angles.z and stores it in the
   point's matrix. */
void x3_sefRotateBlockUpdate(SefPoint *rotateBlock, int computeNormalized) {
    Vector4 rotated;
    Vector4 *angles = (Vector4 *)&rotateBlock->angleCursor.value;

    if (computeNormalized != 0) {
        if ((rotateBlock->flags & 0x8) != 0) {
            QuadwordCopyT0(&rotated, &rotateBlock->startRotation);
            if (x3_sefRequestKeyBlock.activeLine != 0) {
                x3_vu0QuaternionMultiply(&rotated, &rotated,
                                         (Vector4 *)&x3_sefRequestKeyBlock.activeLine->baseRotation);
            }
            x3_vu0QuaternionRotateAboutY(&rotated, &rotated, angles->y);
            x3_vu0QuaternionRotateAboutX(&rotated, &rotated, angles->x);
            x3_vu0QuaternionRotateAboutZ(&rotated, &rotated, angles->z);
        } else {
            if (x3_sefRequestKeyBlock.activeLine != 0) {
                x3_vu0QuaternionRotateAboutY(&rotated, (Vector4 *)&x3_sefRequestKeyBlock.activeLine->baseRotation,
                                             angles->y);
                x3_vu0QuaternionRotateAboutX(&rotated, &rotated, angles->x);
                x3_vu0QuaternionRotateAboutZ(&rotated, &rotated, angles->z);
            } else {
                x3_quaternionFromAngleY(&rotated, angles->y);
                x3_vu0QuaternionRotateAboutX(&rotated, &rotated, angles->x);
                x3_vu0QuaternionRotateAboutZ(&rotated, &rotated, angles->z);
            }
        }
        x3_vu0NormalizeXyzwTo(&rotateBlock->row60, &rotated);
    } else {
        x3_vu0SetCurrentRotationZ(rotateBlock->angleCursor.track.sampled + angles->z);
        memcpy(rotateBlock->matrix, x3_vu0CurrentMatrix, sizeof(Matrix4));
    }
}

u32 x3_MMathRandomNext(void);

typedef struct SefImageAnimKey {
    s16 key; /* +0x00, 0x1000 ends the animation */
    s8 link; /* +0x02 */
    u8 unmodeled_03;
    s16 unmodeled_04[4];
    s16 group; /* +0x0C */
} SefImageAnimKey;

/* Advances the image animation of one point by delta. The time is the point's age and the cursor picks a packet of each
   of the line's two packet tables. A negative advance restarts it at a random key of the first group. Returns 1 or
   0x1000 when the animation entered a new key segment, otherwise 0. */
s32 x3_sefAdvanceImageAnimation(SefLineData *animState, SefPoint *track, s32 advance, f32 delta) {
    SefPointPacketCursor *cursor = &track->packets;
    f32 time = track->age;
    s32 frame = (s32)time;
    s32 curveFlags = x3_sefRequestKeyBlock.flags;
    SefImageAnimKey *keys = animState->animKeys;
    s32 keyIndex = cursor->index;
    SefImageAnimKey *currentKey = keys + keyIndex;
    s32 result = 0;
    SefImagePacket *segmentsA = animState->packets;
    SefImagePacket *segmentsB = animState->altPackets;
    u16 scanKeyTime;
    s16 currentKeyTime;
    s32 link;
    s32 nextKey;
    SefImagePacket *segmentA;
    SefImagePacket *segmentB;
    if (advance < 0) {
        s32 groupLength = 1;
        s32 i = 0;
        u32 randomOffset;
        currentKey = keys;
        if (currentKey[i].group != -1) {
            while (currentKey[i].group == currentKey[i + 1].group) {
                if (currentKey[i + 1].key == 0x1000) {
                    break;
                }
                groupLength++;
                i++;
            }
        }
        randomOffset = x3_MMathRandomNext() % groupLength;
        cursor->index = i;
        segmentA = &segmentsA[randomOffset];
        segmentB = &segmentsB[randomOffset];
        cursor->altPacket = segmentB;
        cursor->packet = segmentA;
        track->age = 0.0f;
        return 0;
    }
    currentKeyTime = currentKey->key;
    scanKeyTime = currentKey->key;
    if (currentKeyTime == 0x1000) {
        return 0;
    }
    if ((curveFlags & 8) != 0) {
        for (;; keyIndex++, currentKey = keys + keyIndex, scanKeyTime = currentKey->key) {
            s32 scanLink = currentKey->link;
            if ((s16)scanKeyTime == 0x1000) {
                return 0;
            }
            if (scanLink >= 0) {
                if (currentKey[1].key == 0x1000) {
                    continue;
                }
                return 0;
            }
            nextKey = keyIndex + 1;
            break;
        }
        result = 1;
        cursor->index = nextKey;
        cursor->packet = &segmentsA[nextKey];
        cursor->altPacket = &segmentsB[nextKey];
    } else if (cursor->packet->time <= (f32)frame) {
        link = currentKey->link;
        if (link >= 0) {
            s32 groupLength = 1;
            s32 j = link;
            u32 randomOffset;
            if (keys[j].group != -1) {
                while (keys[j].group == keys[j + 1].group) {
                    if (keys[j + 1].key == 0x1000) {
                        break;
                    }
                    groupLength++;
                    j++;
                }
            }
            randomOffset = x3_MMathRandomNext() % groupLength;
            cursor->index = j;
            result = 0x1000;
            cursor->packet = &segmentsA[link + randomOffset];
            cursor->altPacket = &segmentsB[link + randomOffset];
            track->age = segmentsA[link + randomOffset].time - segmentsA[0].time;
            track->age = track->age + delta;
            return 0x1000;
        } else if (link == -1) {
            if (currentKey[1].key != 0x1000) {
                s32 groupLength = 1;
                s32 j = keyIndex + 1;
                s32 oldIndex;
                u32 randomOffset;
                if (keys[j].group != -1) {
                    while (keys[j].group == keys[j + 1].group) {
                        if (keys[j + 1].key == 0x1000) {
                            break;
                        }
                        groupLength++;
                        j++;
                    }
                }
                randomOffset = x3_MMathRandomNext() % groupLength;
                oldIndex = cursor->index;
                cursor->index = j;
                segmentA = &segmentsA[oldIndex + randomOffset + 1];
                segmentB = &segmentsB[oldIndex + randomOffset + 1];
                cursor->altPacket = segmentB;
                cursor->packet = segmentA;
                track->age = track->age + delta;
                return 1;
            }
        } else if (link != -2) {
            if (currentKey[1].key == 0x1000) {
                return 0;
            }
        }
    }
    track->age = track->age + delta;
    return result;
}

short x3_sefSelectRunThreshold(SefTrackKey16 *keys);
void x3_sefBuildKindPairFrame(Matrix4 *destination, Vector4 *pointAOut, Vector4 *pointBOut, int kindA, int kindB);

extern SefEffectRecord *x3_sefCurrentEffectRecord;
Matrix4 *x3_sefResolveKindPoint(Vector4 *dest, const Vector4 *source, int kind);

/* Fills the work area's line values (offsets 0x230 to 0x2DC) and x3_sefStepRefs from the line, the effect record and
 * the floor curve, then builds the matrices the point step needs. */
void x3_sefLoadLineParameters(SefLineData *line) {
    SefTrackKey16 *angleKeys;
    int directionMode;
    int flags1;
    AlignedVector4 pointA;
    AlignedVector4 pointB;
    AlignedVector4 quat;

    x3_sefStepRefs.scaleKeys = line->scaleKeys;
    SefCpuBlockInt(0x284) = x3_sefCurrentEffectRecord->mapper;
    angleKeys = line->angleKeys;
    x3_sefStepRefs.drift = &line->drift;
    x3_sefStepRefs.angleKeys = angleKeys;
    x3_sefStepRefs.line = line;
    x3_sefStepRefs.driftVector = &line->driftVector;
    x3_sefStepRefs.speedKeys = line->speedKeys;
    x3_sefStepRefs.alphaKeys = line->alphaKeys;
    x3_sefStepRefs.colorKeys = line->colorKeys;
    x3_sefStepRefs.directionKeys = line->keys[4];
    SefCpuBlockInt(0x288) = angleKeys != 0 ? SEF_KEY_HEADER(angleKeys, -2) : 0;
    SefCpuBlockInt(0x28C) = angleKeys != 0 ? SEF_KEY_HEADER(angleKeys, -9) : 0;
    SefCpuBlockInt(0x290) = angleKeys != 0 ? SEF_KEY_HEADER(angleKeys, -1) : 0;
    directionMode = (unsigned short)line->directionMode;
    SefCpuBlockInt(0x29C) = (unsigned short)SEF_KEY_HEADER(line->keys[0], -2) - 16U < 2;
    SefCpuBlockInt(0x298) = directionMode == SefCpuBlockInt(0x288);
    SefCpuBlockInt(0x294) = directionMode;
    flags1 = line->inUse;
    SefCpuBlockInt(0x2A0) = flags1 & 1;
    SefCpuBlockInt(0x2A4) = (flags1 & 0x1000) && line->partKeys != 0;
    SefCpuBlockInt(0x2A8) = line->packets[0].resourceKind != 4 || SefCpuBlockInt(0x290) != 0;
    SefCpuBlockInt(0x2AC) = (line->driftWords.words[1] | line->driftWords.words[0]) != 0;
    SefCpuBlockInt(0x2B0) = ((unsigned int)line->inUse & 0x8001u) == 0x8001u;
    SefCpuBlockInt(0x2B4) = flags1 & 0x20000;
    SefCpuBlockInt(0x2B8) = line->constantKeys & 1;
    SefCpuBlockInt(0x2BC) = line->constantKeys & 2;
    SefCpuBlockInt(0x2C0) = line->constantKeys & 0x10;
    SefCpuBlockInt(0x2C4) = line->constantKeys & 8;
    SefCpuBlockInt(0x2C8) = line->constantKeys & 0x20;
    SefCpuBlockInt(0x280) = x3_sefMotionFloorCurve.drawFlags;
    SefCpuBlockFloat(0x270) = x3_sefMotionFloorCurve.gravityStep;
    SefCpuBlockFloat(0x274) = x3_sefMotionFloorCurve.bounceScale;
    SefCpuBlockFloat(0x278) = x3_sefMotionFloorCurve.floorY;
    SefCpuBlockInt(0x2D8) = line->inUse & 8;
    SefCpuBlockInt(0x2CC) = line->packets[0].flags & 0x10;
    SefCpuBlockInt(0x2D0) = -1;
    SefCpuBlockInt(0x2DC) = line->pointCount;
    if (line->partKeys != 0) {
        SefCpuBlockInt(0x2D0) = SEF_KEY_HEADER(line->partKeys, -1);
    }
    SefCpuBlockInt(0x2D4) = line->inUse & 0xC00;
    if (SefCpuBlockInt(0x28C) >= 32) {
        x3_sefResolveKindPoint(&SEF_SCRATCHPAD(Vector4, 0x230), 0, SefCpuBlockInt(0x28C));
    }
    if (SefCpuBlockInt(0x288) >= 32) {
        x3_sefResolveKindPoint(&SEF_SCRATCHPAD(Vector4, 0x240), 0, SefCpuBlockInt(0x288));
    }
    if (SefCpuBlockInt(0x2B0)) {
        float length = x3_MMathCalcLength((const Vector4 *)x3_sefRequestKeyBlock.kind256Matrix[0]);
        SefCpuBlockFloat(0x27C) = length;
        SefCpuBlockFloat(0x270) *= length;
        {
            int run = x3_sefSelectRunThreshold(line->keys[0]);
            x3_sefBuildKindPairFrame(&SEF_SCRATCHPAD(Matrix4, 0x50), (Vector4 *)&pointA, (Vector4 *)&pointB,
                                     SEF_KEY_HEADER(line->keys[0], -2), run);
        }
        x3_MMathInvertAffineMatrix(&SEF_SCRATCHPAD(Matrix4, 0x90), &SEF_SCRATCHPAD(float, 0x50));
    }
    if (SefCpuBlockInt(0x2B4)) {
        x3_sefGetSourceMatrix(SEF_SCRATCHPAD(Matrix4, 0xD0), SefCpuBlockInt(0x288));
        x3_rotationMatrixNormalizedToQuaternion(&quat, &SEF_SCRATCHPAD(Matrix4, 0xD0));
        x3_vu0QuatToMatrix(&SEF_SCRATCHPAD(Matrix4, 0xD0), &quat);
        memcpy(&SEF_SCRATCHPAD(Matrix4, 0x150), &SEF_SCRATCHPAD(Matrix4, 0xD0), sizeof(Matrix4));
        x3_sefResolveKindPoint(&SEF_SCRATCHPAD(Vector4, 0x100), 0, SEF_KEY_HEADER(line->keys[0], -2));
        x3_sefResolveKindPoint(&SEF_SCRATCHPAD(Vector4, 0x180), 0, SEF_KEY_HEADER(line->keys[2], -2));
        if (SefCpuBlockFloat(0x10C) == 0.0f) {
            SefCpuBlockFloat(0x10C) = 1.0f;
        }
        if (SefCpuBlockFloat(0x18C) == 0.0f) {
            SefCpuBlockFloat(0x18C) = 1.0f;
        }
        x3_MMathInvertAffineMatrix(&SEF_SCRATCHPAD(Matrix4, 0x110), &SEF_SCRATCHPAD(float, 0xD0));
        x3_MMathInvertAffineMatrix(&SEF_SCRATCHPAD(Matrix4, 0x190), &SEF_SCRATCHPAD(float, 0x150));
    }
}

extern s32 x3_sefActiveLineIndex;
extern s32 x3_gSefActiveLinkIndex;
void x3_sefAddLightPointsNearPoint(AlignedVector4 *p, s32 *c, f32 rad);

/* One event of a line's event list (the line's track 12 read as events, 0x40 bytes). */
typedef struct SqEv {
    s16 key;
    s16 life;
    s16 mode;
    s16 blend;
    s16 rgba[4];
    s16 parts[2];
    s16 maxS;
    s16 shrink;
    s16 spread;
    s16 ring;
    s16 img[2][2];
    f32 f24;
    f32 f28;
    s16 k2c;
    s16 k2e;
    s16 k30;
    s16 k32;
    s16 k34;
    s16 k36;
    f32 f38;
    s16 k3c[2];
} SqEv;

void x3_sefQueueEffectEvents(s16 time, u8 *cursor, const SqEv *events, const void *sef, s32 recIndex, s32 owner);

/* Returns the point of handle in the point pool, 0 when handle is out of range. */
static SefPoint *SefPointAt(s32 handle) {
    if (handle < 0 || handle >= x3_sefPtAllocCount) {
        return 0;
    }
    return &x3_sefPtAllocatorState->points[handle];
}

/* Returns the point of list when a line is active and list >= 0, else 0. */
static SefPoint *SefLinkedPointAt(s32 list) {
    if (x3_sefActiveLineIndex >= 0 && list >= 0) {
        return SefPointAt(list);
    }
    return 0;
}

void x3_sefTransformPartPoint(SefPoint *placement, Vector4 *resultPoint, int transformMode,
                              const Vector4 *offsetVector);
float x3_sefPlacePart(SefPoint *placement, Vector4 *resultPoint, int placeMode);
void x3_sefFreeLocalData(SefLocalData *lineData, unsigned int pointIndex);

/* Advances one live point of the line by its step: samples its tracks, moves it through its link and returns 1 while
   it is alive. A dead point is freed and returns 0. */
s32 x3_sefAdvanceParticle(SefLineData *swLoad, s32 index, s32 frame) {
    s32 handle;
    SefPoint *part;
    SefPoint *linkedPart;
    f32 spin;
    s32 flags;
    s32 link;
    Vector4 *partStart = &SEF_SCRATCHPAD(Vector4, 0x1F0);
    Vector4 *partEnd = &SEF_SCRATCHPAD(Vector4, 0x200);
    Vector4 *lightPoint = &SEF_SCRATCHPAD(Vector4, 0x210);

    (void)frame;
    handle = swLoad->pointHandles[index];
    if (handle >= 0) {
        part = SefPointAt(handle);
        if (part == 0) {
            return 0;
        }
        SefCpuBlockInt(0x2DC)--;
        x3_sefKeyframeStepBlock.trackStep = x3_sefKeyframeStepBlock.recordStep * part->speed;
        if (part->life < 8192.0f) {
            part->life -= x3_sefKeyframeStepBlock.trackStep;
        }
        if (part->life >= 0.0f) {
            spin = 0.0f;
            flags = SefCpuBlockInt(0x298);
            if (SefCpuBlockInt(0x2A4)) {
                x3_sefTransformPartPoint(part, partStart, SefCpuBlockInt(0x2D0), 0);
            } else {
                *partStart = part->position;
            }
            if (!SefCpuBlockInt(0x2C4)) {
                x3_sefSampleColorTrack(x3_sefStepRefs.colorKeys, &part->colorCursor,
                                       (const Vector4 *)&part->colorScale);
            }
            if (x3_sefStepRefs.alphaKeys) {
                /* The alpha cursor is the short form of a track cursor: the truncated sample reads and writes only
                 * its key index, its sample and its time. */
                x3_sefSampleTrackTruncated(x3_sefStepRefs.alphaKeys, (SefTrackCursor *)(void *)&part->alphaCursor);
            }
            if (!SefCpuBlockInt(0x2C8)) {
                x3_sefSampleTrack(x3_sefStepRefs.speedKeys, &part->speedCursor);
            }
            if (swLoad->partKeys) {
                x3_sefSampleVectorCurveTrack(swLoad->partKeys, &part->partCursor);
            }
            if (!SefCpuBlockInt(0x2B8) && x3_sefSampleVectorCurveTrack(x3_sefStepRefs.angleKeys, &part->angleCursor)) {
                x3_sefRotateBlockUpdate(part, SefCpuBlockInt(0x2A8));
            }
            if (!SefCpuBlockInt(0x2BC) &&
                x3_sefSampleVectorCurveTrack(x3_sefStepRefs.directionKeys, &part->directionCursor)) {
                x3_MMathNormalizeVector2((Vector4 *)&part->direction, (const Vector4 *)&part->direction);
            }
            link = part->parentPoint;
            x3_gSefActiveLinkIndex = link;
            linkedPart = SefLinkedPointAt(link);
            x3_gSefLinkedMotionObject = linkedPart;
            if (linkedPart != 0 && linkedPart->life == 0.0f) {
                x3_gSefActiveLinkIndex = -1;
                part->parentPoint = -1;
                x3_gSefLinkedMotionObject = 0;
            }
            if (!SefCpuBlockInt(0x2C0) && x3_sefSampleVectorCurveTrack(x3_sefStepRefs.scaleKeys, &part->scaleCursor)) {
                part->scale = zgs_vec_mul_xyz(part->scaleValue, part->baseScale);
            }
            memcpy(part->color, part->colorValue, sizeof(part->color));
            part->color[3] = (short)part->alphaCursor.sampleValue;
            if (SefCpuBlockInt(0x2AC)) {
                x3_sefAddVectorFraction((Vector4 *)&part->drift, (const Vector4 *)x3_sefStepRefs.driftVector);
            }
            if (SefCpuBlockInt(0x2CC)) {
                x3_sefAddLightPointsNearPoint((AlignedVector4 *)lightPoint, part->color,
                                              part->scaleValue.x *
                                                  x3_sefPlacePart(part, lightPoint, SefCpuBlockInt(0x2D0)));
            }
            if (SefCpuBlockInt(0x2D8)) {
                x3_sefAdvanceImageAnimation(swLoad, part, 0, x3_sefKeyframeStepBlock.trackStep);
            } else {
                part->age += x3_sefKeyframeStepBlock.trackStep;
            }
            if (swLoad->spinKeys) {
                x3_sefSampleTrack(swLoad->spinKeys, &part->spinCursor);
                spin = part->spin;
                if (spin != 0.0f) {
                    flags |= 2;
                }
            }
            if (SefCpuBlockInt(0x2A0)) {
                if (SefCpuBlockInt(0x29C) && x3_gSefLinkedMotionObject != 0) {
                    if (part->flags & 0x10) {
                        part->position = zgs_vec_add_xyz(part->position, x3_gSefLinkedMotionObject->offset);
                    } else {
                        part->flags |= 0x10;
                    }
                } else if (part->flags & 0x10) {
                    part->position = zgs_vec_add_xyz(part->position, *x3_sefStepRefs.drift);
                } else {
                    part->flags |= 0x10;
                }
            }
            /* The original also passes the life as a third integer argument, which the motion step does not read. */
            x3_sefAdvanceMotionState(part, SefCpuBlockInt(0x294), spin);
            if (SefCpuBlockInt(0x2A8)) {
                if (SefCpuBlockInt(0x2A0)) {
                    part->flags &= ~4;
                }
                x3_sefUpdateDirectionState(part, SefCpuBlockInt(0x288), SefCpuBlockInt(0x28C), flags);
            }
            if (SefCpuBlockInt(0x2A4)) {
                x3_sefTransformPartPoint(part, partEnd, SefCpuBlockInt(0x2D0), 0);
                part->offset = zgs_vec_sub_xyz(*partEnd, *partStart);
            } else {
                part->offset = zgs_vec_sub_xyz(part->position, *partStart);
            }
            if (swLoad->events != 0 && part->packets.packet->resourceKind == 6) {
                x3_sefQueueEffectEvents((s16)(int)((f32)swLoad->frame / 1000.0f - (f32)part->birthFrame),
                                        part->eventCursor, swLoad->events, part->packets.packet->image,
                                        x3_sefCurrentEffectRecord->recordIndex, handle);
            }
            if (x3_sefCurrentEffectRecord->effectKey == 0x1006402A) {
                part->position = x3_sefCurrentEffectRecord->position;
                part->scale = x3_sefCurrentEffectRecord->scale;
            }
            return 1;
        }
        part->life = 0.0f;
        x3_sefFreeLocalData(swLoad, index);
    }
    return 0;
}

/* Runs the line's points for this frame, then adds the alive count (scaled by the lane factor for an image of resource
   kind 4) to the tally lane chosen by the line kind and flags. Returns 1 when the request flags pass the 0x880 test,
   otherwise the alive count. */
int x3_sefStepLinePoints(SefLineData *object) {
    int aliveCount;
    int particleSlot;
    int tallyWeight;
    int laneFactor;
    int isKindEight;
    int lane;

    aliveCount = 0;
    if (object->pointCount != 0) {
        particleSlot = 0;
        x3_sefLoadLineParameters(object);
        if (SefCpuBlockInt(0x2DC) > 0) {
            do {
                aliveCount += x3_sefAdvanceParticle(object, particleSlot, 0);
                particleSlot++;
                if (particleSlot >= SEF_LINE_PARTICLE_COUNT) {
                    break;
                }
            } while (SefCpuBlockInt(0x2DC) > 0);
        }
        if (object->packets[0].resourceKind == 4) {
            isKindEight = 0;
            if (SEF_KEY_HEADER(object->keys[0], -2) == 8 || SefCpuBlockInt(0x294) == 8) {
                isKindEight = 1;
            }
            laneFactor = (SefCpuBlockInt(0x290) != 0) ? 17 : 14;
            laneFactor = ((object->packets[0].flags & 0x4000) != 0) ? laneFactor * 2 : laneFactor;
            laneFactor = laneFactor * aliveCount;
            tallyWeight = laneFactor;
            if (isKindEight != 0) {
                lane = 1;
            } else if ((object->inUse & 0x4000) != 0) {
                lane = 2;
            } else {
                lane = 0;
            }
            x3_sefEffectTallies[SefCpuBlockInt(0x284)].laneCounts[lane] += tallyWeight;
        } else {
            x3_sefEffectTallies[SefCpuBlockInt(0x284)].laneCounts[3] += aliveCount;
        }
    }
    if ((x3_sefRequestKeyBlock.flags & 0x880) == 0x80) {
        return 1;
    }
    if ((x3_sefRequestKeyBlock.flags & 0x800) != 0) {
        if (aliveCount <= 0) {
            object->lifeLeft = -0.1f;
        }
    }
    return aliveCount;
}

extern SefLocalData *x3_sefLineDataRecords;
int x3_sefAllocLineData(void);

/* Frees the point at pointIndex, marks its handle -1 and decrements pointCount. */
void x3_sefFreeLocalData(SefLocalData *lineData, unsigned int pointIndex) {
    if (pointIndex < SEF_LINE_PARTICLE_COUNT) {
        x3_sevFreePtAllocator(lineData->pointHandles[pointIndex]);
        lineData->pointHandles[pointIndex] = -1;
        if (lineData->pointCount != 0) {
            lineData->pointCount--;
        }
    }
}

/* Allocates a point handle into lineData at the next free index and returns that index, or -1. */
int x3_sefAllocLocalData(SefLocalData *lineData) {
    int pointIndex;
    int scanEnd;
    int pointHandle;

    pointIndex = lineData->cursor;
    scanEnd = (pointIndex - 1) & (SEF_LINE_PARTICLE_COUNT - 1);
    if (lineData->speedVariation == 0) {
        if (lineData->pointHandles[pointIndex] >= 0) {
            return -1;
        }
    } else {
        for (; pointIndex != scanEnd; pointIndex = (pointIndex + 1) & (SEF_LINE_PARTICLE_COUNT - 1)) {
            if (lineData->pointHandles[pointIndex] < 0) {
                break;
            }
        }
        if (pointIndex == scanEnd) {
            return -1;
        }
    }
    pointHandle = x3_sevAllocPtAllocator();
    if (pointHandle < 0) {
        return -1;
    }
    lineData->pointHandles[pointIndex] = pointHandle;
    lineData->cursor = (pointIndex + 1) & (SEF_LINE_PARTICLE_COUNT - 1);
    lineData->pointCount++;
    return pointIndex;
}

/* Frees every live point of a local line data block. */
void x3_sefDestroyLocalData(SefLocalData *lineData) {
    int i;

    for (i = 0; i < SEF_LINE_PARTICLE_COUNT && lineData->pointCount != 0; i++) {
        if (lineData->pointHandles[i] >= 0) {
            x3_sefFreeLocalData(lineData, i);
        }
    }
}

void x3_sefMemZero(void *zeroedMemory, int byteLength);

typedef struct SefLineScript {
    unsigned short tables[2]; /* +0x00: the key and line tables */
    float gravityPercent;     /* +0x04 */
    float floorHeight;        /* +0x08 */
    short bouncePercent;      /* +0x0C */
    short dropFlag;           /* +0x0E: nonzero drops the line (it is not attached) */
} SefLineScript;

static const unsigned char *sLineScriptBase;
extern s32 x3_gSefFieldTypeFlags[];

#define SEF_QUARTER_PI 0.7853982f

extern const DoublewordAlignedVector4 x3_gSefPositiveDirection;
extern const DoublewordAlignedVector4 x3_gSefNegativeDirection;
/* Address of halfword offset table[index] from base, null for an absent offset (sc_get.c). */
int x3_MMathIsVectorEqual(const Vector4 *first, const Vector4 *second);
AlignedVector4 *x3_quaternionFromAngleZ(AlignedVector4 *quaternion, f32 angle);
int x3_sefAnalyzeAnim(SefLineData *animObject);
void x3_sefMemFillWords(void *fillMemory, int fillPattern, int fillByteLength);
void x3_sefNoiseNextVector(Vector4 *pos);
void x3_sefGetPosition(Vector4 *resultPoint, const Vector4 *sourcePoint, int pointKind);

/* Copies the key vector to dest with w set to 1, the w of the origin vector. */
static inline void sefCopyKeyVectorW0(Vector4 *destination, const SefTrackKey16 *key) {
    destination->x = key->value[0];
    destination->y = key->value[1];
    destination->z = key->value[2];
    destination->w = 1.0f;
}

/* Stores the origin vector (0, 0, 0, 1) to row 0 of the line matrix. */
static inline void sefZeroMatrixRow0(SefLineData *line) {
    line->baseRotation = zgs_vec_origin();
}

/* Returns the angle tag halfword stored nine halfwords before angleKeys, 0 when there are no angle keys. */
static inline int sefGetAngleTag(SefLineData *line) {
    if (line->angleKeys != 0) {
        return ((short *)line->angleKeys)[-9];
    }
    return 0;
}

/* Nonzero when either doubleword of the vector is nonzero. */
static inline int sefIsVectorNonZero(DoublewordVector4 *vector) {
    return (vector->words[1] | vector->words[0]) != 0;
}

#define SEF_IMAGE_PACKET_COUNT 30
#define SEF_ALT_PACKET_COUNT 8

/* The animation object: its record list at +0x17C, the 30 image packets at +0x1A0 and the 8 alternate
 * packets after them at +0x560. */

/* Initializes one effect line: clears its state, takes the key and line table pointers from the script and
   derives its start frame, gravity, collision, rotation, scale and direction from the first key of each track. */
void x3_sefInitLine(SefLineData *line, s32 startTime, s32 startFrame, SefLineScript *lineScript, s32 lineLink,
                    s32 requestCount, s32 inUseFlags, s32 lineKind) {
    unsigned short *keyTable;
    unsigned short *lineTable;
    s32 countIsZero;
    s32 collisionScaled;
    s32 inUseBits;
    f32 gravityValue;
    f32 heightValue;
    s16 collisionValue;
    s16 dropFlag;
    SefAnalyzeRecord *images;
    s32 hasOrigin;
    f32 axisAngle;
    s32 angleTag;
    SefTrackKey16 **keyArray;

    keyTable = x3_scGetImmAdrImmIdx2(sLineScriptBase, lineScript->tables, 0);
    lineTable = x3_scGetImmAdrImmIdx2(sLineScriptBase, lineScript->tables, 1);
    gravityValue = lineScript->gravityPercent;
    heightValue = lineScript->floorHeight;
    collisionValue = lineScript->bouncePercent;
    dropFlag = lineScript->dropFlag;
    x3_sefMemZero(line, (int)sizeof(*line));
    x3_sefMemFillWords(line->pointHandles, -1, sizeof(line->pointHandles));
    line->cursor = 0;
    line->link = lineLink;
    line->pointCount = 0;
    line->count = 0;
    line->startTime = startTime;
    line->startFrameShort = startFrame;
    line->frame = 0;
    countIsZero = requestCount == 0;
    line->mode = countIsZero;
    if (startFrame == 0 || lineKind == 12) {
        line->mode = countIsZero | 2;
    }
    line->gravityPercent = (x3_gSefFieldTypeFlags[0] == 0) ? 0.0f : gravityValue;
    if (x3_gSefFieldTypeFlags[1] != 0) {
        collisionScaled = (s32)(f32)collisionValue;
    } else {
        collisionScaled = 0;
    }
    inUseBits = inUseFlags | 0x20;
    line->bouncePercent = collisionScaled;
    line->floorHeight = heightValue;
    line->emitFrame = -1000;
    line->kind = lineKind;
    line->inUse = line->inUse | inUseBits;
    line->reserved8A4 = 0;
    if (startFrame != 0) {
        line->lifeLeft = (f32)(startFrame - startTime);
    }
    if (dropFlag != 0) {
        line->inUse |= 0x100;
    }
    line->keys[0] = x3_scGetImmAdrImmIdx2(sLineScriptBase, keyTable, 0);
    line->keys[1] = x3_scGetImmAdrImmIdx2(sLineScriptBase, keyTable, 1);
    line->keys[2] = x3_scGetImmAdrImmIdx2(sLineScriptBase, keyTable, 2);
    line->keys[3] = x3_scGetImmAdrImmIdx2(sLineScriptBase, keyTable, 3);
    line->keys[4] = x3_scGetImmAdrImmIdx2(sLineScriptBase, keyTable, 4);
    line->keys[5] = x3_scGetImmAdrImmIdx2(sLineScriptBase, keyTable, 5);
    line->keys[6] = x3_scGetImmAdrImmIdx2(sLineScriptBase, keyTable, 6);
    line->extraKeys = x3_scGetImmAdrImmIdx2(sLineScriptBase, lineTable, 12);
    x3_sefNoiseNextVector(&line->noise);
    Vu0SefMulVectorXYZ(&line->noise, &line->noise, (Vector4 *)&line->keys[0][-1]);
    if (line->keys[1] != 0) {
        sefCopyKeyVectorW0(&line->firstVolume, line->keys[1]);
    }
    if (line->keys[3] != 0) {
        sefCopyKeyVectorW0(&line->secondVolume, line->keys[3]);
    }
    if (line->keys[0] != 0) {
        sefCopyKeyVectorW0(&line->positionValue, line->keys[0]);
        if (x3_sefSelectRunThreshold(line->keys[0]) >= 0) {
            line->inUse |= 0x8000;
        }
    }
    if (line->keys[2] != 0) {
        sefCopyKeyVectorW0(&line->secondPosition, line->keys[2]);
        if (x3_sefSelectRunThreshold(line->keys[2]) >= 0) {
            line->inUse |= 0x10000;
        }
    }
    if ((s16)lineTable[0] == 0x2000) {
        x3_sefCurrentEffectRecord->flags |= 0x4000000;
    }
    line->pointLife = lineTable[0];
    line->speedVariation = lineTable[2];
    line->scaleKeys = x3_scGetImmAdrImmIdx2(sLineScriptBase, lineTable, 4);
    line->angleKeys = x3_scGetImmAdrImmIdx2(sLineScriptBase, lineTable, 5);
    line->colorKeys = x3_scGetImmAdrImmIdx2(sLineScriptBase, lineTable, 6);
    line->alphaKeys = x3_scGetImmAdrImmIdx2(sLineScriptBase, lineTable, 7);
    line->partKeys = x3_scGetImmAdrImmIdx2(sLineScriptBase, lineTable, 8);
    line->spinKeys = x3_scGetImmAdrImmIdx2(sLineScriptBase, lineTable, 9);
    line->speedKeys = x3_scGetImmAdrImmIdx2(sLineScriptBase, lineTable, 11);
    images = x3_scGetImmAdrImmIdx2(sLineScriptBase, lineTable, 10);
    line->imageMode = ((unsigned char *)images)[-20];
    line->images = images;
    sefZeroMatrixRow0(line);
    if (line->angleKeys != 0) {
        Vector4 *origin;

        origin = (Vector4 *)&line->angleKeys[-2];
        hasOrigin = (*(s32 *)&origin->z | *(u64 *)origin) != 0;
        if (hasOrigin) {
            DoublewordAlignedVector4 positiveDirection;
            DoublewordAlignedVector4 negativeDirection;
            positiveDirection = x3_gSefPositiveDirection;
            negativeDirection = x3_gSefNegativeDirection;
            if (x3_MMathIsVectorEqual(origin, &positiveDirection)) {
                axisAngle = SEF_QUARTER_PI;
                line->inUse |= 0x40;
                x3_quaternionFromAngleZ(&line->baseRotation, axisAngle);
            } else if (x3_MMathIsVectorEqual(origin, &negativeDirection)) {
                axisAngle = -SEF_QUARTER_PI;
                line->inUse |= 0x40;
                x3_quaternionFromAngleZ(&line->baseRotation, axisAngle);
            } else if (x3_quaternionFromToRotation(&line->baseRotation, (AlignedVector4 *)&x3_sefDefaultAxis[0],
                                                   (AlignedVector4 *)&line->angleKeys[-2]) != 0) {
                line->inUse |= 0x40;
            }
            x3_vu0NormalizeXyzwTo(&line->baseRotation, &line->baseRotation);
        }
        if (line->angleKeys[1].key == SEF_TRACK_END_KEY) {
            line->constantKeys |= 0x1;
        }
    }
    if (line->speedKeys != 0) {
        if (line->speedKeys[1].key == SEF_TRACK_END_KEY) {
            line->constantKeys |= 0x20;
        }
        line->scaleTime = line->speedKeys[-1].sampleValue;
    }
    if (line->alphaKeys != 0 && line->alphaKeys[1].key == SEF_TRACK_END_KEY) {
        line->constantKeys |= 0x40;
    }
    if (line->scaleKeys != 0 && line->scaleKeys[1].key == SEF_TRACK_END_KEY) {
        line->constantKeys |= 0x10;
    }
    if (line->colorKeys != 0 && line->colorKeys[1].key == SEF_TRACK_END_KEY) {
        line->constantKeys |= 0x8;
    }
    if (line->keys[4] != 0) {
        Vector4 axis;

        line->directionMode = line->keys[4][-1].key;
        if (line->keys[4][1].key == SEF_TRACK_END_KEY) {
            sefCopyKeyVectorW0(&axis, line->keys[4]);
            if (*(u64 *)&axis == 0) {
                if (axis.z == 1.0f) {
                    line->inUse |= 0x400;
                } else if (axis.z == -1.0f) {
                    line->inUse |= 0x800;
                }
            }
            x3_MMathNormalizeVector2(&line->direction, &axis);
            line->constantKeys |= 0x2;
        }
    }
    if (line->images != 0) {
        line->driftVector.x = ((Vector4 *)line->images)[-1].x;
        line->driftVector.y = ((Vector4 *)line->images)[-1].y;
        line->driftVector.z = ((Vector4 *)line->images)[-1].z;
        line->driftVector.w = ((Vector4 *)line->images)[-1].w;
        if (sefIsVectorNonZero((DoublewordVector4 *)&line->driftVector)) {
            line->inUse |= 0x200;
        }
    }
    if (x3_sefAnalyzeAnim(line) >= 2) {
        line->inUse |= 0x8;
    }
    if (line->packets[0].flags & 0x20) {
        line->inUse |= 0x4000;
    }
    if (line->packets[0].flags & 0x80) {
        line->inUse |= 0x80;
    }
    keyArray = &line->keys[0];
    angleTag = sefGetAngleTag(line);
    if (x3_sefRequestKeyBlock.word2BC != 0 && angleTag == 0x3000) {
        if (line->inUse & 1) {
            if (!((unsigned short)SEF_KEY_HEADER(line->angleKeys, -1) & 7)) {
                line->inUse |= 0x20000;
                if ((s16)line->packets[0].resourceKind != 6) {
                    line->inUse |= 0x40000;
                }
            }
            if (!(line->inUse & 0x20000)) {
                line->inUse |= 0x6;
            }
        }
    }
    {
        unsigned int positionMode;

        positionMode = (unsigned short)keyArray[0][-1].key - 0x10;
        if (positionMode >= 2U) {
            s32 pointKind;

            if (!(line->inUse & 0x28000)) {
                pointKind = (short)keyArray[0][-1].key;
            } else {
                pointKind = 0;
            }
            x3_sefVectorMode = line->inUse & 0x6;
            x3_sefGetPosition(&line->position, 0, pointKind);
            x3_sefVectorMode = 0;
        }
    }
}

/* Number of entries of sefLineDataRecords. */
extern int x3_sefLineDataCount;

/* Claims the first free line record (its inUse flag becomes 32) and returns its index, or -1 when none is free. */
int x3_sefAllocLineData(void) {
    SefLocalData *line;
    int lineIndex;

    lineIndex = 0;
    if (x3_sefLineDataCount > 0) {
        line = x3_sefLineDataRecords;
        do {
            if (line->inUse == 0) {
                line->inUse = 32;
                return lineIndex;
            }
            line++;
        } while (++lineIndex < x3_sefLineDataCount);
    }
    return -1;
}

/* Destroys the local data of one line record and marks the record free. Indices out of range are ignored. */
void x3_sefFreeLineData(int lineIndex) {
    SefLocalData *line;

    if (lineIndex >= 0 && lineIndex < x3_sefLineDataCount) {
        line = 0;
        if (lineIndex >= 0) {
            line = x3_sefLineDataRecords + lineIndex;
        }
        x3_sefDestroyLocalData(line);
        line->inUse = 0;
    }
}

/* An animation record list ends at the record whose time is SEF_LIST_END. */
#define SEF_LIST_END 4096
#define SEF_IMAGE_PACKET_SCALE 0.005f
#define SEF_GS_PSMT8 0x13
#define SEF_GS_PSMT4 0x14

/* Fills the image packets of an animation object from its record table (image and palette lookups, GS TEX0 values) and
 * returns how many it made. */
/* The texture word of an image packet: the image by its base block and its palette by its block, the buffer width in
 * units of 64 pixels, the pixel format, the width and height exponents, the texture's alpha used, modulated by the
 * colour, and a palette of 32-bit colours loaded with the draw. x3_effect_texture finds the picture by the two blocks.
 */
static unsigned long long sefImageTexWord(const SvTypeListEntry *image, const SvTypeListEntry *palette, int format) {
    return ((unsigned long long)image->basePointer & 0x3FFF) |
           ((unsigned long long)((image->bufferWidthPixels >> 6) & 0x3F) << 14) |
           ((unsigned long long)(format & 0x3F) << 20) |
           ((unsigned long long)(image->textureWidthExponent & 0xF) << 26) |
           ((unsigned long long)(image->textureHeightExponent & 0xF) << 30) | (1ULL << 34) |
           ((unsigned long long)palette->basePointer & 0x3FFF) << 37 | (1ULL << 61);
}

int x3_sefAnalyzeAnim(SefLineData *animObject) {
    int packetCount;
    SefAnalyzeRecord *animRecords;
    SefImagePacket *imagePacket;
    SefImagePacket *altImagePacket;
    short *altPaletteId;
    int psm;

    animRecords = animObject->images;
    packetCount = 0;
    if (animRecords->time != SEF_LIST_END) {
        altImagePacket = animObject->altPackets;
        imagePacket = animObject->packets;
        do {
            int packetFlags;
            short mapperIndex;
            float animScale;
            SvTypeListEntry *image;
            SvTypeListEntry *palette;

            packetFlags = animRecords->flags;
            mapperIndex = x3_sefCurrentEffectRecord->mapper;
            if ((packetFlags & 0x10) != 0) {
                if (animRecords[packetCount].imageId == 0 || animRecords[packetCount].paletteId == 0) {
                    memset(imagePacket, 0, sizeof(*imagePacket));
                    imagePacket->resourceKind = 4;
                    imagePacket->flags = packetFlags;
                    break;
                }
            }
            if ((animRecords[packetCount].imageId & 0x100) != 0) {
                image = x3_svGetImageListItem(0, animRecords[packetCount].imageId);
                palette = x3_svGetImageListItem(0, animRecords[packetCount].paletteId);
            } else {
                image = x3_svGetImageListItem(mapperIndex, animRecords[packetCount].imageId);
                palette = x3_svGetImageListItem(mapperIndex, animRecords[packetCount].paletteId);
            }
            if (image != 0 && palette != 0) {
                if (packetCount < SEF_IMAGE_PACKET_COUNT) {
                    animScale = SEF_IMAGE_PACKET_SCALE;
                    imagePacket->flags = packetFlags;
                    imagePacket->time = animRecords[packetCount].time;
                    imagePacket->scaledWidth = image->width * animScale;
                    imagePacket->scaledHeight = image->height * animScale;
                    imagePacket->resourceKind = image->resourceKind;
                    psm = image->bitsPerPixel == 8 ? SEF_GS_PSMT8 : SEF_GS_PSMT4;
                    imagePacket->image = image->data;
                    imagePacket->palette = palette->data;
                    imagePacket->tex0 = sefImageTexWord(image, palette, psm);
                    if (animRecords[packetCount].secondaryImageId != 0 &&
                        *(altPaletteId = &animRecords[packetCount].secondaryPaletteId) != 0) {
                        image = x3_svGetImageListItem(mapperIndex, animRecords[packetCount].secondaryImageId);
                        palette = x3_svGetImageListItem(mapperIndex, *altPaletteId);
                        if (image != 0 && palette != 0) {
                            if (packetCount < SEF_ALT_PACKET_COUNT) {
                                imagePacket->flags |= 0x4000;
                                imagePacket[SEF_IMAGE_PACKET_COUNT].image = image->data;
                                imagePacket[SEF_IMAGE_PACKET_COUNT].scaledWidth = image->width * animScale;
                                imagePacket[SEF_IMAGE_PACKET_COUNT].scaledHeight = image->height * animScale;
                                imagePacket[SEF_IMAGE_PACKET_COUNT].resourceKind = image->resourceKind;
                                imagePacket[SEF_IMAGE_PACKET_COUNT].palette = palette->data;
                                psm = image->bitsPerPixel == 8 ? SEF_GS_PSMT8 : SEF_GS_PSMT4;
                                imagePacket[SEF_IMAGE_PACKET_COUNT].tex0 = sefImageTexWord(image, palette, psm);
                            }
                        } else {
                            memset(altImagePacket, 0, sizeof(*altImagePacket));
                        }
                    }
                }
            } else {
                memset(imagePacket, 0, sizeof(*imagePacket));
            }
            altImagePacket++;
            imagePacket++;
            packetCount++;
        } while (animRecords[packetCount].time != SEF_LIST_END);
    }
    return packetCount;
}

s32 x3_sefFindSearchKey(const SefSearchOwner *owner, s32 key);
f32 x3_sefGetEntryScale(const struct XenoActor *id);

extern SefEffectRecord *x3_sefEffectRecords;

/* Queues the effect requests of the event list from *cursor while the time has reached each event key, then
   stores the advanced cursor. When the first event part is 0x141, one request is queued per existing part 0x101 and up.
 */
void x3_sefQueueEffectEvents(s16 time, u8 *cursor, const SqEv *events, const void *sef, s32 recIndex, s32 owner) {
    SdvAlterRequest req;
    s32 eventIndex;
    s32 partIndex;

    if (events == 0 || cursor == 0) {
        return;
    }
    eventIndex = *cursor;
    while (time >= events[eventIndex].key && events[eventIndex].key < 0x1000) {
        SefEffectRecord *rec;
        s32 spFlagBit13;
        const void *addr;
        s32 layer;
        s32 imageId;
        s32 paletteId;
        const void *immContext;

        rec = &x3_sefEffectRecords[recIndex];
        spFlagBit13 = (x3_sefStepRefs.line->inUse >> 13) & 1;
        layer = rec->mapper;
        immContext = rec->scriptBase;
        if (events->k3c[0] >= 0) {
            addr = x3_scGetImmAdrImmIdx2(immContext, (unsigned short *)events->k3c, 0);
        } else {
            addr = 0;
        }
        memset(&req, 0, sizeof(req));
        req.actors = rec->actors;
        req.life = events[eventIndex].life;
        req.parts[0] = events[eventIndex].parts[0];
        req.parts[1] = events[eventIndex].parts[1];
        req.anchor.point = (short)owner;
        req.anchor.part = sef;
        req.maxSamples = events[eventIndex].maxS > 64 ? 64 : events[eventIndex].maxS;
        req.shrink = (unsigned short)events[eventIndex].shrink;
        req.mode = events[eventIndex].mode & 0xF;
        req.follow = events[eventIndex].mode >> 4;
        req.blend = events[eventIndex].blend;
        req.rgba[0] = events[eventIndex].rgba[0];
        req.rgba[1] = events[eventIndex].rgba[1];
        req.rgba[2] = events[eventIndex].rgba[2];
        req.rgba[3] = events[eventIndex].rgba[3];
        req.imageFrames = events[eventIndex].spread;
        req.length = events[eventIndex].ring;
        req.layer = (short)layer;
        req.owner = (short)recIndex;
        req.spread = events[eventIndex].k2c;
        req.spin = (unsigned short)events[eventIndex].k2e;
        req.ringSpacing = events[eventIndex].f24;
        req.timeBase = events[eventIndex].k30;
        req.height = events[eventIndex].f28;
        req.timeStep = events[eventIndex].k32;
        req.minDelta = events[eventIndex].k34 * 0.001f;
        req.driftMode = (unsigned short)events[eventIndex].k36;
        req.drift = events[eventIndex].f38 * 0.01f;
        if (spFlagBit13) {
            if (events[eventIndex].parts[0] & 0x100) {
                req.drift *= x3_sefGetEntryScale(rec->actors[0]);
            } else if (events[eventIndex].parts[0] & 0x200) {
                req.drift *= x3_sefGetEntryScale(rec->actors[1]);
            }
        }
        if (req.follow != 0 && req.maxSamples > 32) {
            req.maxSamples = 32;
        }
        for (partIndex = 0; partIndex < 2; partIndex++) {
            imageId = events[eventIndex].img[partIndex][0];
            paletteId = events[eventIndex].img[partIndex][1];
            if (imageId >= 0 && paletteId >= 0) {
                SvTypeListEntry *image;
                SvTypeListEntry *palette;
                s32 psm;

                image = x3_svGetImageListItem(layer, imageId);
                palette = x3_svGetImageListItem(layer, paletteId);
                if (image != 0 && palette != 0) {
                    psm = image->bitsPerPixel == 8 ? SEF_GS_PSMT8 : SEF_GS_PSMT4;
                    req.tex0[req.imageCount] = sefImageTexWord(image, palette, psm);
                    req.imageCount++;
                    req.layer = (short)layer;
                }
            }
        }
        if (events->parts[0] == 0x141) {
            for (partIndex = 0; partIndex < 0x33; partIndex++) {
                if (x3_sefFindSearchKey((const SefSearchOwner *)sef, partIndex) >= 0) {
                    req.parts[0] = partIndex + 0x101;
                    x3_sdvAllocAlter(&req, addr, spFlagBit13);
                }
            }
        } else {
            x3_sdvAllocAlter(&req, addr, spFlagBit13);
        }
        eventIndex++;
    }
    *cursor = eventIndex;
}

typedef union SefKeyVector {
    float f[4];
    short h[8];
    AlignedVector4 v;
} SefKeyVector;

typedef struct SefKeyChannels {
    SefKeyVector *k0;
    SefKeyVector *k4;
    SefKeyVector *k8;
    SefKeyVector *kc;
    SefKeyVector *k10;
    SefKeyVector *k14;
} SefKeyChannels;

extern unsigned short x3_gSefPendingLineHandle;
extern AlignedVector4 x3_gSefCurrentPartPosition;
void x3_sefEvalLinePoint(AlignedVector4 *out, SefLineData *line, float time);
void x3_sefEvalSecondLinePoint(AlignedVector4 *out, SefLineData *line, float time);
f32 x3_sefNoiseNext(void);
f32 x3_sefRandf(void);
int x3_sefAllocLocalData(SefLocalData *lineData);

/* The vector a key list keeps in front of its first key (its header: the random spread, w the base value). */
#define SEF_KEY_LIST_VECTOR(keys) (((const Vector4 *)(const void *)(keys))[-1])

/* The first key of a vector track as a point, w set to 1. */
static Vector4 SefFirstKeyPoint(const SefTrackKey16 *keys) {
    return zgs_vec_make(keys[0].value[0], keys[0].value[1], keys[0].value[2], 1.0f);
}

/* A random factor vector: (1, 1, 1, 1) less the random vector times the key list's spread, or one random factor for
 * the three lanes when the spread's y is negative. */
static void SefRandomFactor(AlignedVector4 *factor, const void *keys) {
    const Vector4 spread = SEF_KEY_LIST_VECTOR(keys);

    *factor = zgs_vec_make(1.0f, 1.0f, 1.0f, 1.0f);
    if (spread.y < 0.0f) {
        if (spread.x != 0.0f) {
            factor->x = factor->y = factor->z = 1.0f - x3_sefNoiseNext() * spread.x;
        }
    } else {
        AlignedVector4 noiseOffset;
        x3_sefNoiseNextVector((Vector4 *)&noiseOffset);
        noiseOffset = zgs_vec_mul_xyz(noiseOffset, spread);
        *factor = zgs_vec_sub_xyz(*factor, noiseOffset);
    }
}

/* Allocates one point of the line for the given kind and fills its positions, rotation, speed, scale and colour from
   the line's key lists. Returns the place in the line, or -1 when no place is free. */
int x3_sefSpawnLocalPart(SefLineData *localData, int kind, float scale) {
    AlignedVector4 rotVec;
    Matrix4 rotMatrix;
    int slotIndex;
    SefPoint *part;
    int rotKeyFlag;
    int hasRotation;
    float keyLength;

    slotIndex = x3_sefAllocLocalData(localData);
    if (slotIndex < 0) {
        return -1;
    }
    part = SefPointAt(localData->pointHandles[slotIndex]);
    if (part == 0) {
        return slotIndex;
    }
    x3_sefMemZero(part, sizeof(*part));
    memset(part->emitStamps, -1, sizeof(part->emitStamps));
    part->lineIndex = x3_gSefPendingLineHandle;
    part->parentPoint = kind;
    part->birthFrame = (short)(int)((float)localData->frame / 1000.0f);
    rotKeyFlag = 0;
    x3_sefEvalLinePoint(&part->position, localData, scale);
    x3_sefEvalSecondLinePoint(&part->target, localData, scale);
    part->parentPosition = x3_gSefCurrentPartPosition;
    part->origin = part->position;
    part->speed = 1.0f;
    part->life = (float)localData->pointLife;
    if (localData->speedVariation != 0) {
        part->speed += x3_sefNoiseNext() * ((float)localData->speedVariation * 0.01f);
    }
    x3_sefAdvanceImageAnimation(localData, part, -1, 1.0f);
    if (localData->angleKeys != 0) {
        rotKeyFlag = SEF_KEY_HEADER(localData->angleKeys, -1);
    }
    hasRotation = (part->packets.packet->resourceKind != 4 || rotKeyFlag != 0);
    if (localData->angleKeys != 0) {
        x3_sefNoiseNextVector((Vector4 *)&rotVec);
        rotVec = zgs_vec_mul_xyz(rotVec, SEF_KEY_LIST_VECTOR(localData->angleKeys));
        part->angleCursor.track.sampled = rotVec.z;
        if (hasRotation && sefIsVectorNonZero((DoublewordVector4 *)&rotVec)) {
            x3_MMathRotateMatrixYXZ(&rotMatrix, 0, (const Vector4 *)&rotVec);
            x3_xglMatrix2Quaternion((Vector4 *)&part->startRotation, rotMatrix);
            part->flags |= 8;
        }
    }
    if (localData->speedKeys != 0) {
        part->baseSpeed = localData->speedKeys[0].sampleValue;
        if (localData->scaleTime != 0.0f) {
            part->extraSpeed = x3_sefRandf() * localData->scaleTime;
        }
    }
    part->row60 = zgs_vec_origin();
    part->quaternion = zgs_vec_origin();
    part->row90 = zgs_vec_origin();
    if (localData->keys[4] != 0) {
        if (SEF_KEY_HEADER(localData->keys[4], -1) != 0) {
            Vector4 angles;
            x3_sefNoiseNextVector((Vector4 *)&part->angles);
            angles = SEF_KEY_LIST_VECTOR(localData->keys[4]);
            angles = zgs_vec_mul_xyz(angles, part->angles);
            part->angles = zgs_vec_scale_xyz(angles, 0.017453292f);
        }
        if (localData->constantKeys & 2) {
            part->direction = localData->direction;
        }
    } else {
        part->direction.w = 1.0f;
    }
    if (localData->partKeys != 0) {
        if (localData->partKeys[1].key == SEF_TRACK_END_KEY) {
            part->partValue = SefFirstKeyPoint(localData->partKeys);
        }
        if (SEF_KEY_HEADER(localData->partKeys, -1) != 0) {
            part->flags |= 0x20;
        }
    }
    if (localData->angleKeys != 0 && (localData->constantKeys & 1)) {
        part->angleCursor.value = SefFirstKeyPoint(localData->angleKeys);
        x3_sefRotateBlockUpdate(part, hasRotation);
        if (hasRotation) {
            x3_MMathQuatToMatrix((Vector4 *)part->matrix, (const Vector4 *)&part->row60);
        }
    }
    if (localData->alphaKeys != 0) {
        part->word1FC = SEF_KEY_HEADER(localData->alphaKeys, -2);
        if (localData->constantKeys & 0x40) {
            part->alphaCursor.sampleValue = (short)(int)localData->alphaKeys[0].sampleValue;
        }
    }
    part->scale.w = 1.0f;
    if (localData->scaleKeys != 0) {
        SefRandomFactor(&part->baseScale, localData->scaleKeys);
        part->baseScale = zgs_vec_scale_xyz(part->baseScale, SEF_KEY_LIST_VECTOR(localData->scaleKeys).w);
        if (localData->constantKeys & 0x10) {
            part->scaleValue = SefFirstKeyPoint(localData->scaleKeys);
            part->scale = zgs_vec_mul_xyz(part->scaleValue, part->baseScale);
        }
    } else {
        part->baseScale = zgs_vec_make(1.0f, 1.0f, 1.0f, 1.0f);
        part->scaleValue.w = 1.0f;
    }
    {
        int keyMode = 0;
        if (localData->angleKeys != 0) {
            keyMode = SEF_KEY_HEADER(localData->angleKeys, -9);
        }
        keyLength = x3_MMathCalcLength((const Vector4 *)x3_sefRequestKeyBlock.kind256Matrix[0]);
        if (keyMode == 0x3000 &&
            (localData->packets[0].resourceKind == 4 ||
             (localData->packets[0].resourceKind == 6 && !(localData->inUse & 1))) &&
            !(x3_sefVectorMode & 4)) {
            part->scale = zgs_vec_scale_xyz(part->scale, keyLength);
            part->baseScale = zgs_vec_scale_xyz(part->baseScale, keyLength);
        }
        if (localData->inUse & 0x8000) {
            part->scale = zgs_vec_scale_xyz(part->scale, keyLength);
            part->baseScale = zgs_vec_scale_xyz(part->baseScale, keyLength);
        }
    }
    if (localData->colorKeys != 0) {
        SefRandomFactor(&part->colorScale, localData->colorKeys);
        if (localData->constantKeys & 8) {
            /* colour = the colour scale times (key.xyz, 1), x, y and z clamped to 255, as integers */
            float lanes[4];
            int lane;

            lanes[0] = localData->colorKeys[0].value[0] * part->colorScale.x;
            lanes[1] = localData->colorKeys[0].value[1] * part->colorScale.y;
            lanes[2] = localData->colorKeys[0].value[2] * part->colorScale.z;
            lanes[3] = 1.0f;
            for (lane = 0; lane < 3; lane++) {
                lanes[lane] = zgs_vec_min(lanes[lane], 255.0f);
            }
            for (lane = 0; lane < 4; lane++) {
                part->colorValue[lane] = zgs_vec_to_fixed(lanes[lane], 0);
            }
        }
    } else {
        part->colorScale = zgs_vec_make(1.0f, 1.0f, 1.0f, 1.0f);
    }
    return slotIndex;
}
extern int x3_gSefPartTransformMode;
extern SefCameraMatrixBlock x3_sefCameraMatrixBlock;
extern unsigned short x3_gSefPartIdsKey141[];
extern unsigned short x3_gSefPartIdsKey142[];

/* The kind of key list i (0 the first position, 1 the second), 0 when the line flags in mask are set. */
#define SEF_KEY_TYPE_MASKED(l, m, i) (((l)->inUse & (m)) ? 0 : SEF_KEY_HEADER((l)->keys[(i) * 2], -2))

int x3_sefGetLinkedFlag(int linkedFlagIndex);

/* Emits the key-sampled parts of one local effect slot over its keyframe steps: through the line records when
   sefActiveLineIndex is set, otherwise through the two key blocks. Returns 0 when the slot has no time left, else 1. */
int x3_sefEmitLocalEffectSteps(SefLineData *localData, int slotIndex) {
    AlignedVector4 blendVec;
    int stepMs;
    int key0Flag;
    int key1Flag;
    int emitted;
    int repeatCount;
    int elapsedThousandths;
    int totalMs;
    int activeCount;
    int blendOffset;
    int i;
    int partKind;
    int j;
    int key0Value;
    int key1Value;
    int saved0Set;
    int saved1Set;
    int savedFlags;
    SefLineData *lineData;
    int key0Kind;
    SefPoint *part;
    unsigned short *partIds;
    AlignedVector4 *spVec0;
    AlignedVector4 *spVec1;
    unsigned short partId;
    float frac;
    float triangle;
    float timeLeft;
    float timeLeftNoLine;
    float ownerFrames;
    float lineFrames;
    float timeLeftNext;
    float ageDiff;
    stepMs = (int)((localData->intervalCursor.sampled + 0.0001f) * 1000.0f);
    key0Kind = SEF_KEY_HEADER(localData->keys[0], -2);
    key0Flag = key0Kind == 16 || key0Kind == 17;
    key1Flag = SEF_KEY_HEADER(localData->keys[2], -2) == 16 || SEF_KEY_HEADER(localData->keys[2], -2) == 17;
    emitted = 0;
    if (key0Kind & 0x100) {
        x3_sefCurrentEffectRecord->flags |= 0x10;
    }
    x3_gSefLinkedMotionObject = 0;
    x3_gSefPartTransformMode = -1;
    localData->drift = zgs_vec_origin();
    if (key0Kind == 1 || key0Kind == 2) {
        localData->drift = x3_sefCameraMatrixBlock.v80;
    } else if (key0Kind == 3 || key0Kind == 7) {
        localData->drift = zgs_vec_origin();
    }
    if (x3_sefRequestKeyBlock.flags & 0x80) {
        return 1;
    }
    if (localData->kind == 0 && localData->emitFrame >= 0 && localData->frame - localData->emitFrame < stepMs) {
        return 0;
    }
    if (stepMs == 0) {
        return 0;
    }
    repeatCount = localData->countCursor.sampleValue;
    if (!key0Flag) {
        int initialKey0 = SEF_KEY_TYPE_MASKED(localData, 0x28000, 0);
        x3_sefGetPosition(&x3_gSefCurrentPartPosition, 0, initialKey0);
    }
    totalMs = (int)((x3_sefKeyframeStepBlock.trackStep + 0.0001f) * 1000.0f);
    if (x3_sefActiveLineIndex >= 0) {
        lineData = &x3_sefLineDataRecords[x3_sefActiveLineIndex];
        activeCount = lineData->pointCount;
        if (lineData == 0) {
            return 1;
        }
        ownerFrames = (float)localData->frame / 1000.0f;
        lineFrames = (float)lineData->frame / 1000.0f;
        for (i = 0; i < 256 && activeCount > 0; i++) {
            partKind = lineData->pointHandles[i];
            if (partKind < 0) {
                continue;
            }
            activeCount--;
            x3_gSefActiveLinkIndex = partKind;
            timeLeft = localData->lifeLeft;
            x3_gSefLinkedMotionObject = part =
                x3_sefActiveLineIndex >= 0 ? &x3_sefPtAllocatorState->points[partKind] : 0;

            ageDiff = lineFrames - (float)part->birthFrame;
            if (localData->kind == 12) {
                if (ageDiff <= (float)(unsigned short)localData->startTime) {
                    continue;
                }
                if ((float)(unsigned short)localData->startFrameShort < ageDiff) {
                    continue;
                }
                if (part->emitStamps[slotIndex] >= 0 &&
                    ownerFrames - (float)part->emitStamps[slotIndex] < localData->intervalCursor.sampled) {
                    continue;
                }
            }
            blendOffset = 1.0f < ageDiff;
            for (elapsedThousandths = 0; elapsedThousandths < totalMs; elapsedThousandths += stepMs) {
                frac = (float)elapsedThousandths / 1000.0f;
                frac -= (float)(int)frac;
                triangle = frac >= 0.0f ? 1.0f - frac : -frac;
                frac = triangle;
                key0Kind = SEF_KEY_HEADER(localData->keys[0], -2);
                if (key0Kind == 17) {
                    {
                        int unsetIndex = -1;
                        if (lineData->partKeys != 0) {
                            x3_gSefPartTransformMode = SEF_KEY_HEADER(lineData->partKeys, -1);
                        } else {
                            x3_gSefPartTransformMode = unsetIndex;
                        }
                    }
                }
                if (key0Flag) {
                    if (x3_gSefLinkedMotionObject != 0) {
                        if (blendOffset && triangle != 0.0f) {
                            blendVec = zgs_vec_scale_xyz(x3_gSefLinkedMotionObject->offset, frac);
                            x3_gSefCurrentPartPosition =
                                zgs_vec_sub_xyz(x3_gSefLinkedMotionObject->parentPosition, blendVec);
                        } else {
                            x3_gSefCurrentPartPosition = x3_gSefLinkedMotionObject->parentPosition;
                        }
                    } else {
                        x3_sefGetPosition(&x3_gSefCurrentPartPosition, 0, SEF_KEY_HEADER(lineData->keys[0], -2));
                        key0Kind = SEF_KEY_HEADER(localData->keys[0], -2);
                    }
                }
                x3_sefGetPosition(&localData->emitPoint, &localData->positionValue, key0Kind);
                localData->emitPoint = zgs_vec_add_xyz(localData->emitPoint, localData->noise);
                x3_sefGetPosition(&localData->secondEmitPoint, &localData->secondPosition,
                                  SEF_KEY_HEADER(localData->keys[2], -2));
                if (key0Flag && x3_gSefLinkedMotionObject != 0 && blendOffset) {
                    localData->emitPoint = zgs_vec_sub_xyz(localData->emitPoint, blendVec);
                    localData->secondEmitPoint = zgs_vec_sub_xyz(localData->secondEmitPoint, blendVec);
                }
                for (j = 0; j < repeatCount; j++) {
                    x3_sefSpawnLocalPart(localData, partKind, triangle);
                }
                if (emitted == 0) {
                    emitted = 1;
                }
                if (localData->kind == 0 && !(localData->mode & 2)) {
                    timeLeftNext = timeLeft - x3_sefKeyframeStepBlock.recordStep;
                    if (timeLeft <= 0.0f && timeLeftNext <= 0.0f) {
                        break;
                    }
                    timeLeft = timeLeftNext;
                }
            }
            if (emitted && localData->kind == 12) {
                x3_gSefLinkedMotionObject->emitStamps[slotIndex] = (short)(int)ownerFrames;
            }
        }
    } else if (localData->kind == 0) {
        key0Value = SEF_KEY_TYPE_MASKED(localData, 0x28000, 0);
        key1Value = SEF_KEY_TYPE_MASKED(localData, 0x30000, 1);
        spVec0 = &SEF_SCRATCHPAD(AlignedVector4, 0x40);
        spVec1 = &SEF_SCRATCHPAD(AlignedVector4, 0x50);
        saved0Set = sefIsVectorNonZero((DoublewordVector4 *)spVec0);
        saved1Set = sefIsVectorNonZero((DoublewordVector4 *)spVec1);
        timeLeftNoLine = localData->lifeLeft;
        for (elapsedThousandths = 0; elapsedThousandths < totalMs; elapsedThousandths += stepMs) {
            savedFlags = x3_sefVectorMode;
            frac = (float)elapsedThousandths / 1000.0f;
            frac -= (float)(int)frac;
            if (frac < 0.0f) {
                frac = -frac;
            }
            if (!key0Flag) {
                if (key0Value == 63) {
                    x3_sefVectorMode = -1;
                }
                if (0.0f < frac && frac < 1.0f) {
                    if (saved0Set) {
                        x3_sefGetPosition(&localData->emitPoint, &localData->positionValue, key0Value);
                        x3_MMathLerpKeyPoint(&localData->emitPoint, &SEF_SCRATCHPAD(AlignedVector4, 0x40),
                                             &localData->emitPoint, frac);
                    } else {
                        x3_MMathLerpKeyPoint(&blendVec, &SEF_SCRATCHPAD(AlignedVector4, 0x0), &localData->positionValue,
                                             frac);
                        x3_sefGetPosition(&localData->emitPoint, &blendVec, key0Value);
                    }
                } else {
                    x3_sefGetPosition(&localData->emitPoint, &localData->positionValue, key0Value);
                }
                localData->emitPoint = zgs_vec_add_xyz(localData->emitPoint, localData->noise);
            }
            if (!key1Flag) {
                if (key1Value == 63) {
                    x3_sefVectorMode = -1;
                }
                if (0.0f < frac && frac < 1.0f) {
                    if (saved1Set) {
                        x3_sefGetPosition(&localData->secondEmitPoint, &localData->secondPosition, key1Value);
                        x3_MMathLerpKeyPoint(&localData->secondEmitPoint, &SEF_SCRATCHPAD(AlignedVector4, 0x50),
                                             &localData->secondEmitPoint, frac);
                    } else {
                        x3_MMathLerpKeyPoint(&blendVec, &SEF_SCRATCHPAD(AlignedVector4, 0x10),
                                             &localData->secondPosition, frac);
                        x3_sefGetPosition(&localData->secondEmitPoint, &blendVec, key1Value);
                    }
                } else {
                    x3_sefGetPosition(&localData->secondEmitPoint, &localData->secondPosition, key1Value);
                }
            }
            if (SEF_KEY_HEADER(localData->keys[0], -2) == 0x141 || SEF_KEY_HEADER(localData->keys[0], -2) == 0x142) {
                partIds = SEF_KEY_HEADER(localData->keys[0], -2) == 0x141 ? x3_gSefPartIdsKey141 : x3_gSefPartIdsKey142;
                for (i = 0; partIds[i] != 0; i++) {
                    partId = partIds[i];
                    if (x3_sefGetLinkedFlag(partId - 257)) {
                        x3_sefGetPosition(&x3_gSefCurrentPartPosition, 0, partId);
                        x3_sefGetPosition(&localData->emitPoint, &localData->positionValue, partId);
                        localData->emitPoint = zgs_vec_add_xyz(localData->emitPoint, localData->noise);
                        for (j = 0; j < repeatCount; j++) {
                            x3_sefSpawnLocalPart(localData, -1, frac);
                        }
                    }
                }
            } else {
                for (i = 0; i < repeatCount; i++) {
                    x3_sefSpawnLocalPart(localData, -1, frac);
                }
            }
            if (key1Value == 63) {
                x3_sefVectorMode = savedFlags;
            }
            if (emitted == 0) {
                emitted = 1;
            }
            if (!(localData->mode & 2)) {
                timeLeftNext = timeLeftNoLine - x3_sefKeyframeStepBlock.recordStep;
                if (timeLeftNoLine <= 0.0f && timeLeftNext <= 0.0f) {
                    break;
                }
                timeLeftNoLine = timeLeftNext;
            }
        }
    }
    if (emitted) {
        localData->emitFrame = localData->frame;
    }
    return 1;
}

void x3_sefFreeEffectData(SefEffectSlot *effectSlot, unsigned int lineSlot);

extern int x3_gSefWideFlagLineCount;
int x3_svInitItemDrawKind(SefPartTransform *partTransform, SefLineData *drawItem, struct XenoActor *scaleKey100,
                          struct XenoActor *scaleKey200);

/* Advances one line of an effect slot (lineSlot is its place in the slot): ages its life and frees it, with the lines
 * linked to it, when the life runs out (returns 0). Otherwise it refreshes the motion values, samples the line's
 * tracks, emits its points and steps them, and returns 1. */
int x3_sefUpdateLineRecord(SefEffectSlot *slot, SefLineData *line, int unusedArg, int lineSlot, int mode) {
    AlignedVector4 basePoint;
    int done = 0, i, j, pointKind;
    float lifeDelta;
    SefLineData *linkedLine;
    SefTrackKey16 *stateKey;
    SefPartTransform *itemDraw;
    SefPointMotion *drawState = &x3_sefMotionFloorCurve;

    (void)unusedArg;
    (void)mode;
    x3_sefKeyframeStepBlock.trackStep = x3_sefKeyframeStepBlock.recordStep;
    x3_sefVectorMode = line->inUse & 6;
    if (!(line->mode & 2) || (x3_sefRequestKeyBlock.flags & 0x800)) {
        lifeDelta = line->lifeLeft - x3_sefKeyframeStepBlock.recordStep;
        if (line->lifeLeft > 0.0f && lifeDelta <= 0.0f) {
            done = 1;
        }
        line->lifeLeft = lifeDelta;
        if (lifeDelta < 0.0f && line->frame != 0) {
            if (line->mode & 1) {
                line->lifeLeft = 0.0f;
                x3_sefFreeEffectData(slot, lineSlot);
                if (line->mode & 1) {
                    for (i = 0; i < 32; i++) {
                        if (i != lineSlot && slot->lineHandles[i] >= 0) {
                            linkedLine = &x3_sefLineDataRecords[slot->lineHandles[i]];
                            if (linkedLine->link == lineSlot) {
                                x3_sefFreeEffectData(slot, i);
                            }
                        }
                    }
                }
                return 0;
            } else if (line->count == 0) {
                line->lifeLeft = 0.0f;
                x3_sefFreeEffectData(slot, lineSlot);
                for (j = 0; j < 32; j++) {
                    if (j != lineSlot && slot->lineHandles[j] >= 0) {
                        linkedLine = &x3_sefLineDataRecords[slot->lineHandles[j]];
                        if (linkedLine->link == lineSlot && linkedLine->kind == 12) {
                            linkedLine->lifeLeft = -1.0f;
                            linkedLine->mode &= ~2;
                        }
                    }
                }
                return 0;
            }
        }
        if (line->lifeLeft < 0.0f) {
            line->lifeLeft = -1.0f;
        }
    }
    drawState->drawFlags = line->inUse & 0x100;
    drawState->gravityStep = line->gravityPercent * x3_sefKeyframeStepBlock.recordStep * 0.01f;
    drawState->bounceScale = (float)line->bouncePercent * 0.01f;
    drawState->floorY = line->floorHeight + drawState->floorBase;
    drawState->keys = line->keys[4];
    drawState->hermiteEnabled = drawState->keys != 0 ? SEF_KEY_HEADER(drawState->keys, -1) : 0;
    x3_sefRequestKeyBlock.activeLine = (line->inUse & 0x40) ? line : 0;
    if (line->inUse & 0x4000) {
        x3_gSefWideFlagLineCount++;
    }
    /* The emission points of the last step, kept for the blend of the sub-steps (sefEmitLocalEffectSteps). */
    SEF_SCRATCHPAD(AlignedVector4, 0x0) = line->positionValue;
    SEF_SCRATCHPAD(AlignedVector4, 0x10) = line->secondPosition;
    SEF_SCRATCHPAD(AlignedVector4, 0x20) = line->firstVolume;
    SEF_SCRATCHPAD(AlignedVector4, 0x30) = line->secondVolume;
    SEF_SCRATCHPAD(AlignedVector4, 0x40) = line->emitPoint;
    SEF_SCRATCHPAD(AlignedVector4, 0x50) = line->secondEmitPoint;
    x3_sefSampleVectorCurveTrack(line->keys[0], &line->positionCursor);
    x3_sefSampleVectorCurveTrack(line->keys[2], &line->secondCursor);
    x3_sefSampleVectorCurveTrack(line->keys[1], &line->firstVolumeCursor);
    x3_sefSampleVectorCurveTrack(line->keys[3], &line->secondVolumeCursor);
    x3_sefSampleKeyframeValue(line->countKeys, &line->countCursor);
    x3_sefSampleKeyframeTrack(line->intervalKeys, &line->intervalCursor);
    stateKey = line->angleKeys;
    drawState->keyMatched = 0;
    if (SEF_KEY_HEADER(stateKey, -2) == 0x241 && SEF_KEY_HEADER(stateKey, -9) == 0x241) {
        drawState->keyMatched = 1;
    }
    if (line->lifeLeft >= 0.0f || done) {
        x3_sefEmitLocalEffectSteps(line, lineSlot);
    } else if (SEF_KEY_HEADER(line->keys[0], -2) == 1 || SEF_KEY_HEADER(line->keys[0], -2) == 2) {
        line->drift = x3_sefCameraMatrixBlock.v80;
    } else if (SEF_KEY_HEADER(line->keys[0], -2) == 3 || SEF_KEY_HEADER(line->keys[0], -2) == 7) {
        line->drift = zgs_vec_origin();
    }
    if (SEF_KEY_HEADER(line->keys[0], -2) >= 0x20) {
        pointKind = (line->inUse & 0x28000) ? 0 : SEF_KEY_HEADER(line->keys[0], -2);
        basePoint = line->position;
        x3_sefGetPosition(&line->position, 0, pointKind);
        line->drift = zgs_vec_sub_xyz(line->position, basePoint);
    }
    itemDraw = &x3_gSdvCameraPartTransform;
    itemDraw->scaled = 0;
    if (line->inUse & 0x2000) {
        x3_svInitItemDrawKind(itemDraw, line, x3_sefCurrentEffectRecord->actors[0],
                              x3_sefCurrentEffectRecord->actors[1]);
        if (itemDraw->scaled != 0) {
            drawState->floorY += itemDraw->position.y - zgs_console_div(itemDraw->position.y, itemDraw->scale);
        }
    }
    x3_sefStepRefs.line = line;
    line->count = x3_sefStepLinePoints(line);
    line->frame += (int)((x3_sefKeyframeStepBlock.recordStep + 0.0001f) * 1000.0f);
    return 1;
}

/* Clears the line handles and tags of an effect slot, sets its events and kind and keeps only its flags high bit. */
void x3_sefInitEffectData(SefEffectSlot *effectSlot, const SefScriptEvent *events, int effectKind) {
    unsigned int effectFlags;

    memset(effectSlot->lineHandles, -1, sizeof(effectSlot->lineHandles));
    memset(effectSlot->lineTags, -1, sizeof(effectSlot->lineTags));
    effectSlot->events = events;
    effectFlags = effectSlot->flags & 0x7FFFFFFF;
    effectSlot->effectKind = effectKind;
    effectSlot->flags = effectFlags;
    effectSlot->lineCount = 0;
}

/* Frees all 32 effect data entries of a slot with an id, then clears its kind, id and flags. */
void x3_sefDestroyEffectData(SefEffectSlot *effectSlot) {
    int i;

    if (effectSlot->events != 0) {
        for (i = 0; i < 32; i++) {
            x3_sefFreeEffectData(effectSlot, i);
        }
    }
    effectSlot->effectKind = 0;
    effectSlot->events = 0;
    effectSlot->flags = 0;
}

extern s32 x3_gSefEffectSlotCursor;
extern s32 x3_sefEffectSlotCount;

/* Finds a free effect slot: scans the slot table circularly from the saved cursor gSefEffectSlotCursor,
 * claims the first slot whose id is 0 and moves the cursor past it. Returns -1 when none is free. */
s32 x3_sefFindFreeEffectSlot(void) {
    s32 sweepEnd = -1;
    s32 slot = x3_gSefEffectSlotCursor;
    s32 sweepStart = slot;

    while (slot != sweepEnd) {
        if (x3_sefEffectSlots[slot].events == 0) {
            x3_gSefEffectSlotCursor = (slot + 1) % x3_sefEffectSlotCount;
            return slot;
        }
        if (sweepEnd != sweepStart) {
            sweepEnd = sweepStart;
        }
        slot = (slot + 1) % x3_sefEffectSlotCount;
    }
    return -1;
}

/* Releases an effect slot: frees its 32 line records, clears its header and moves the free-slot cursor here. */
void x3_sefReleaseEffectSlot(s32 effectIndex) {
    SefEffectSlot *effectSlot;
    s32 lineSlot;

    if (effectIndex < 0 && !(effectIndex < x3_sefEffectSlotCount)) {
        return;
    }
    effectSlot = x3_sefGetEffectSlot(effectIndex);
    if (effectSlot == 0) {
        return;
    }
    for (lineSlot = 0; lineSlot < 32; lineSlot++) {
        x3_sefFreeEffectData(effectSlot, lineSlot);
    }
    effectSlot->flags = 0;
    effectSlot->effectKind = 0;
    x3_gSefEffectSlotCursor = effectIndex;
    effectSlot->events = 0;
}

/* Takes the next free line record for an effect slot (up to 32 per slot) and stores its tag.
 * Returns the record, or 0 when the slot is full or no line record is free. */
SefLocalData *x3_sefAllocEffectData(SefEffectSlot *effectSlot, int tag) {
    short *lineHandlePtr;
    unsigned int lineSlot;
    int lineHandle;

    lineSlot = effectSlot->lineCount;
    if (lineSlot >= 32) {
        return 0;
    }
    lineHandlePtr = &effectSlot->lineHandles[lineSlot];
    if (*lineHandlePtr >= 0) {
        return 0;
    }
    lineHandle = x3_sefAllocLineData();
    if (lineHandle < 0) {
        return 0;
    }
    *lineHandlePtr = lineHandle;
    effectSlot->lineTags[lineSlot] = tag;
    effectSlot->lineCount++;
    return &x3_sefLineDataRecords[lineHandle];
}

/* Releases line slot lineSlot of an effect slot, if it holds a line record. */
void x3_sefFreeEffectData(SefEffectSlot *effectSlot, unsigned int lineSlot) {
    short *lineHandlePtr;

    if (lineSlot < 32) {
        lineHandlePtr = &effectSlot->lineHandles[lineSlot];
        if (*lineHandlePtr >= 0) {
            x3_sefFreeLineData(*lineHandlePtr);
            *lineHandlePtr = -1;
        }
    }
}

void x3_sefSetEntryFlagsByKey(const struct XenoActor *key, int flagBits);
void x3_sefClearEntryFlagsByKey(const struct XenoActor *key, int flagBits);

/* Sets or clears flagBits on the request keys selected by wordMask: bit 0 picks key 0, bit 2 picks key 1.
 * A zero mask applies key 0 only. */
void x3_sefApplyRequestKeyBits(int wordMask, int flagBits, int setBits) {
    void (*applyBits)(const struct XenoActor *, int);

    applyBits = setBits ? x3_sefSetEntryFlagsByKey : x3_sefClearEntryFlagsByKey;
    if (wordMask == 0) {
        applyBits(x3_sefRequestKeyBlock.source, flagBits);
        return;
    }
    if (wordMask & 1) {
        applyBits(x3_sefRequestKeyBlock.source, flagBits);
    }
    if (wordMask & 4) {
        applyBits(x3_sefRequestKeyBlock.target, flagBits);
    }
}

void x3_sefSetEntryFlagsByKey(const struct XenoActor *key, int flagBits);

extern void x3_svSceneFlagsClear(int);
extern void x3_sbStudioCameraResetIfFlagged(void);

/* Returns the effect slot at handle when 0 <= handle < sefEffectSlotCount, else 0. */
static inline SefEffectSlot *SefLineSlotAt(int handle) {
    if (handle >= 0 && handle < x3_sefEffectSlotCount) {
        return &x3_sefEffectSlots[handle];
    }
    return 0;
}

/* Returns the line record at handle, 0 when handle is negative. */
static inline SefLineData *SefSlotLineAt(int handle) {
    if (handle < 0) {
        return 0;
    }
    return &x3_sefLineDataRecords[handle];
}

extern int x3_gSdvHitReceived;

/* Bit 28 of the slot flags marks the last live slot of a record (sefCountAndMarkActiveSlots), passed on to the
 * entry of the target when the slot runs. In the record flags it marks a new record until its third frame. */
#define SEF_LAST_SLOT_FLAG (1u << 28)
#define SEF_NEW_RECORD_FLAG (1u << 28)

/* Runs the timed script of the effect slot *slotHandle at time now: starts every script event that is due
 * (allocating a line record for each), advances the slot's line records and frees the slot when no record is
 * left. Returns 1 while the slot still runs, 0 once it has been released. */
int x3_sefRunEffectSlotScript(short *slotHandle, int now, int unusedArg, int mode) {
    SefEffectSlot *slot;
    int stopRequested;
    int requestHit;
    int elapsed;
    int liveCount;
    int i;
    int lineHandle;
    const SefScriptEvent *event;
    int frame;
    int link;
    int startTime;
    int tag;
    int count;
    int eventFlags;
    int linkFlag;
    int kind;
    SefLineScript *script;
    const short *entry;
    SefLineData *line;
    int entryKind;

    slot = SefLineSlotAt(*slotHandle);
    if (slot == 0) {
        return 0;
    }
    slot->flags &= 0x7FFFFFFF;
    if (slot->events == 0) {
        return 0;
    }
    if ((int)((x3_gSbStudioBlock[2] >> 2) & 3) == 0 && x3_sefRequestKeyBlock.waitHit == 0 &&
        !(slot->flags & 0x40000000) &&
        (float)slot->effectKind + x3_sefKeyframeStepBlock.recordStep * -5.0f <= (float)now && (slot->flags & 1)) {
        x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.target, 0x40000000);
        slot->flags |= 0x40000000;
    }
    if (now >= slot->effectKind) {
        stopRequested = x3_sefRequestKeyBlock.flags & 0x2000000;
        requestHit = x3_sefRequestKeyBlock.waitHit;
        if (slot->flags != 0) {
            if (slot->flags & 0x10) {
                slot->flags &= ~0x10;
                x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.target, 0x10);
            } else if (slot->flags & 8) {
                slot->flags &= ~8;
                x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.target, 8);
            }
            if (slot->flags & 4) {
                slot->flags &= ~4;
                x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.target, 4);
            }
            if (slot->flags & 2) {
                slot->flags &= ~2;
                x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.target, 2);
                if (stopRequested) {
                    x3_svSceneFlagsClear(1);
                    x3_sefCurrentEffectRecord->flags |= 0x40;
                    slot->flags &= ~2;
                    x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.source, 2);
                    x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.source, 0x8000000);
                    x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.target, 0x8000000);
                    x3_sbStudioCameraResetIfFlagged();
                }
            }
            if (slot->flags & 1) {
                slot->flags &= ~1;
                x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.target, 1);
                if (!requestHit) {
                    x3_sefReleaseEffectSlot(*slotHandle);
                    *slotHandle = -1;
                    return 0;
                }
                x3_gSdvHitReceived = 1;
            }
            if (slot->flags & SEF_LAST_SLOT_FLAG) {
                slot->flags &= ~SEF_LAST_SLOT_FLAG;
                x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.target, (int)SEF_LAST_SLOT_FLAG);
            }
            if (slot->flags & 0x40) {
                slot->flags &= ~0x40;
                x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.target, 0x40);
            }
            if (slot->flags & 0x20000000) {
                slot->flags &= ~0x20000000;
                x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.target, 0x20000000);
            }
            if (slot->flags & 0x20) {
                slot->flags &= ~0x20;
                x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.source, 0x20);
            }
            if (slot->flags & 0x80) {
                slot->flags &= ~0x80;
                x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.source, 0x80);
            } else if (slot->flags & 0x100) {
                slot->flags &= ~0x100;
                x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.source, 0x100);
            }
        }
        elapsed = now - slot->effectKind;
        if (SefSlotHasScript(slot->events)) {
            liveCount = 0;
            while (1) {
                event = &slot->events[slot->lineCount];
                link = event->link;
                startTime = event->startTime;
                tag = event->tag;
                count = event->count;
                eventFlags = event->flags;
                linkFlag = event->linkFlag;
                kind = event->kind;
                frame = event->frame;
                if (frame == 0) {
                    x3_sefCurrentEffectRecord->flags |= 0x4000000;
                }
                if (startTime >= 0x1000) {
                    break;
                }
                if (startTime <= elapsed) {
                    if (slot->lineCount >= 32) {
                        break;
                    }
                    script =
                        x3_scGetImmAdrImmIdx2(sLineScriptBase, (unsigned short *)slot->events, slot->lineCount * 7);
                    if (script == 0) {
                        break;
                    }
                    if (x3_gSefFieldTypeFlags[2] == 0) {
                        entry = x3_scGetImmAdrImmIdx2(sLineScriptBase, script->tables, 0);
                        entry = x3_scGetImmAdrImmIdx2(sLineScriptBase, (unsigned short *)entry, 0);
                        entryKind = entry[-2];
                        if (entryKind == 0x143 || entryKind == 0x243 || entryKind == 0x242) {
                            slot->lineCount++;
                            continue;
                        }
                    }
                    line = x3_sefAllocEffectData(slot, tag);
                    if (line == 0) {
                        break;
                    }
                    x3_sefInitLine(line, startTime, frame, script, link, count, eventFlags, kind);
                    if (linkFlag != 0) {
                        line->inUse |= 0x2000;
                        if (link >= 0) {
                            SefLineData *linkedLine = SefSlotLineAt(slot->lineHandles[link]);
                            if (linkedLine != 0) {
                                line->reserved8A4 = SEF_KEY_HEADER(linkedLine->keys[0], -2);
                            }
                        }
                    }
                    if (SEF_KEY_HEADER(line->keys[0], -2) == 0x11 && link >= 0) {
                        SefLineData *linkedLine = SefSlotLineAt(slot->lineHandles[link]);
                        if (linkedLine != 0) {
                            linkedLine->inUse |= 0x1000;
                        }
                    }
                    continue;
                }
                liveCount = startTime != 0x1000;
                break;
            }
            slot->flags |= 0x80000000;
            for (i = 0; i < 32; i++) {
                lineHandle = slot->lineHandles[i];
                if (lineHandle >= 0) {
                    line = &x3_sefLineDataRecords[lineHandle];
                    link = line->link;
                    if (link >= 0) {
                        link = slot->lineHandles[link];
                    }
                    /* The original stores a word here, its high half lands on gSefNoHandleSentinel, which nothing
                     * reads. */
                    x3_gSefPendingLineHandle = lineHandle;
                    x3_sefActiveLineIndex = link;
                    if (x3_sefUpdateLineRecord(slot, line, elapsed, i, mode)) {
                        liveCount++;
                    }
                }
            }
            if (liveCount == 0) {
                x3_sefReleaseEffectSlot(*slotHandle);
                *slotHandle = -1;
                return 0;
            }
        } else {
            x3_sefReleaseEffectSlot(*slotHandle);
            *slotHandle = -1;
            return 0;
        }
        return slot->events != 0;
    }
    return 1;
}

/* Zeroes the effect slot block (0x6978 bytes). */
void x3_sefClearEffectSlots(void) {
    memset(x3_sefEffectSlots, 0, sizeof(x3_sefEffectSlots));
}

/* The record block of this unit (the splat label of main/seft bss that sefLineDataRecords points to). */

/* Zeroes the line data block (0x5C4E0 bytes). */
void x3_sefClearLineRecordBlock(void) {
    memset(x3_sefLineDataPool, 0, sizeof(x3_sefLineDataPool));
}

extern int x3_sefEffectRecordCount;

/* Clears the first word of the record table (the handle class of record 0) and sets the link value and the first
 * slot id of every record to -1. */
void x3_sefClearEffectRecordTails(void) {
    int i;

    x3_sefEffectRecords[0].handleClass = 0;
    for (i = 0; i < x3_sefEffectRecordCount; i++) {
        x3_sefEffectRecords[i].linkValue = -1;
        x3_sefEffectRecords[i].slotIds[0] = -1;
    }
}

extern s32 x3_gSefAllocRecordCursor;

/* Claims the next free record (no slot list) for the slot list ownerId, scanning circularly from gSefAllocRecordCursor;
 * returns its index or -1. */
s32 x3_sefClaimAllocRecord(const unsigned short *ownerId) {

    s32 end = (x3_gSefAllocRecordCursor + x3_sefEffectRecordCount - 1) % x3_sefEffectRecordCount;
    s32 i = x3_gSefAllocRecordCursor;

    while (i != end) {
        i = i % x3_sefEffectRecordCount;
        if (x3_sefEffectRecords[i].slotList == 0) {
            x3_sefEffectRecords[i].slotList = ownerId;
            x3_sefEffectRecords[i].time = 0;
            x3_sefEffectRecords[i].linkValue = -1;
            x3_gSefAllocRecordCursor = (i + 1) % x3_sefEffectRecordCount;
            sefShowForgetRecord(i);
            return i;
        }
        i++;
    }
    return -1;
}

/* The studio block: word 0 bit 0 is the studio switch, word 2 holds the studio flags (bits 2-3 the studio mode). */
extern u64 x3_gSbStudioBlock[8];
#define SEF_STUDIO_MODE() ((int)((x3_gSbStudioBlock[2] >> 2) & 3))
extern void x3_sefReleaseSlotsByKey(s32, s32);
void x3_sefClearEntryTableSlot(s8 slotNumber);

/* Releases record recordIndex when it is in use: frees its slots and owner data, clears the record and drops one use
 * of its image list (releasing the file at the last use). */
void x3_sefReleaseEffectRecord(s32 recordIndex) {
    s32 j;
    SefEffectRecord *record;
    SvTypeList *list;

    if (recordIndex < 0 || recordIndex >= x3_sefEffectRecordCount) {
        return;
    }
    record = &x3_sefEffectRecords[recordIndex];
    if (record->inUse == 0) {
        return;
    }
    x3_sdvReleaseOwnerSpecials(&record->special);
    for (j = 0; j < 32; j++) {
        x3_sefReleaseEffectSlot(record->slotIds[j]);
        record->slotIds[j] = -1;
    }
    x3_sdvDestroyOwnerAlters(recordIndex);
    x3_sefReleaseSlotsByKey(recordIndex, 0);
    x3_sdvReleaseFlareBlock(&record->tail);
    record->inUse = 0;
    record->time = 0;
    record->flags = 0;
    record->effectKey = 0;
    sefShowForgetRecord(recordIndex);
    if (SEF_STUDIO_MODE() == 0) {
        x3_sefClearEntryTableSlot(record->bytes144[0]);
        x3_sefClearEntryTableSlot(record->bytes144[3]);
        x3_sefClearEntryTableSlot(record->bytes144[1]);
        x3_sefClearEntryTableSlot(record->bytes144[4]);
        x3_sefClearEntryTableSlot(record->bytes144[2]);
        x3_sefClearEntryTableSlot(record->bytes144[5]);
        record->bytes144[0] = -1;
        record->bytes144[3] = -1;
        record->bytes144[1] = -1;
        record->bytes144[4] = -1;
        record->bytes144[2] = -1;
        record->bytes144[5] = -1;
    }
    list = &x3_svResourceTypeLists[record->mapper];
    list->userCount--;
    if (list->userCount <= 0) {
        list->userCount = 0;
        if (SEF_STUDIO_MODE() == 0) {
            if (list->releaseWhenUnused != 0) {
                x3_srsReleaseEffectRecordsByResource(list->file, 1);
            }
        }
    }
}

/* Sets the hit flag 0x4000000 on record when the key list is a hit: a key of kind 0, or a key whose table entry
 * holds 0x2000 at immediate 1. The scan ends at the end key (time 0x1000). */
void x3_sefScanRecordKeysHit(SefEffectRecord *record, const SefScriptEvent *keys) {
    s32 j;

    for (j = 0;; j++) {
        s16 kind = keys[j].frame;

        if (keys[j].startTime >= 0x1000) {
            return;
        }
        if (kind == 0) {
            record->flags |= 0x4000000;
            return;
        }
        {
            const s16 *entry = x3_scGetImmAdrImmIdx2(sLineScriptBase, (unsigned short *)keys, j * 7);

            if (entry != 0) {
                if (*(const s16 *)x3_scGetImmAdrImmIdx2(sLineScriptBase, (unsigned short *)entry, 1) == 0x2000) {
                    record->flags |= 0x4000000;
                    return;
                }
            }
        }
    }
}

typedef struct SefSpawnItem {
    s16 id;
    s16 p2;
    s32 k4;
    s8 k8;
    u8 k9;
    u8 ka;
    u8 kb;
} SefSpawnItem;

/* Returns effect slot i when 0 <= i < sefEffectSlotCount, else 0. */
static inline SefEffectSlot *SefSpawnSlotAt(s32 i) {
    if (i >= 0 && i < x3_sefEffectSlotCount) {
        return &x3_sefEffectSlots[i];
    }
    return 0;
}

/* Spawns the items of the spawn list item into record recordIndex: allocates one effect slot per item (up to 32,
 * stopping at an item with id < 0), starts its key list and returns the count spawned. Remaining slot handles are set
 * to -1. */
s32 x3_sefSpawnRecordItems(const SefSpawnItem *item, s32 recordIndex, s32 flag) {
    SefEffectRecord *record = &x3_sefEffectRecords[recordIndex];
    s16 *slotHandles = record->slotIds;
    const SefSpawnItem *itemTable = item;
    s32 spawnCount = 0;
    s32 spawned;
    s32 slotIndex;
    SefEffectSlot *slotHeader;
    s32 applyK4;
    const SefScriptEvent *keyList;
    if (item->id >= 0) {
        do {
            slotIndex = x3_sefFindFreeEffectSlot();
            slotHeader = SefSpawnSlotAt(slotIndex);
            if (slotHeader == 0) {
                break;
            }
            slotHandles[spawnCount] = slotIndex;
            applyK4 = 1;
            item = &itemTable[spawnCount];
            if (spawnCount >= 32 || item->id < 0) {
                break;
            }
            if (item->ka >= 100) {
                keyList = x3_scGetImmAdrImmIdx2(sLineScriptBase, (unsigned short *)(const void *)item, 1);
            } else if (item->ka == 0 || x3_MMathRandomNext() % 100 >= item->ka) {
                keyList = 0;
                applyK4 = 0;
            } else {
                keyList = x3_scGetImmAdrImmIdx2(sLineScriptBase, (unsigned short *)(const void *)item, 1);
            }
            if (flag != 0) {
                if ((item->k4 & 3) == 0) {
                    keyList = 0;
                }
            }
            x3_sefInitEffectData(slotHeader, keyList != 0 ? keyList : SEF_SLOT_SCRIPT_MARKER(1), item->id);
            if (keyList != 0 && SEF_STUDIO_MODE() == 0) {
                x3_sefScanRecordKeysHit(record, keyList);
            }
            if (applyK4) {
                slotHeader->flags = item->k4;
            }
            slotHeader->timeScalePercent = item->k9;
            if (item->k8 >= 0) {
                /* B40: the original indexes the records with the slot index, so a slot index of 40 or more
                 * writes into the slot pool behind the records. Only the records are written here. */
                if (slotIndex < SEF_EFFECT_RECORD_POOL_COUNT) {
                    x3_sefEffectRecords[slotIndex].linkValue = itemTable[item->k8].k8;
                } else {
                    X3_ORIGINAL_DEFECT(B40, "a spawn item links a slot of 40 or more");
                }
            }
            spawnCount++;
        } while (item->id >= 0);
    }
    spawned = spawnCount;
    for (; spawnCount < 32; spawnCount++) {
        slotHandles[spawnCount] = -1;
    }
    return spawned;
}

s8 x3_sefClaimTableSlot(void);
s32 x3_sefGetBattlePoint(AlignedVector4 *o, s32 i, s32 t);

int x3_sefReadProbePoint(XenoActor *source, int pointIndex, Vector4 *out, int useCameraView);

void x3_sefSetMatrixOrUnit(Matrix4 *destinationMatrix, const XenoActor *sourceMatrix);
int x3_sefActorMulLocalMatrix(XenoActor *actor, int nodeKey, Matrix4 *combinedMatrix, int multiplyLocal);

const Vector4 x3_sefDefaultPoint = {0.0f, 0.0f, 0.0f, 1.0f};
const Vector4 x3_sefDefaultAxis[2] = {{0.0f, 0.0f, 1.0f, 1.0f}, {0.0f, 0.0f, -1.0f, 1.0f}};
const DoublewordAlignedVector4 x3_gSefPositiveDirection = {1.0f, 1.0f, 0.0f, 0.0f};
const DoublewordAlignedVector4 x3_gSefNegativeDirection = {1.0f, -1.0f, 0.0f, 0.0f};

/* Returns the direction slot bits of a position kind. The name is the one of the original,
 * although the bits mark direction slots, not hits. */
static int sefHitFlagsForKind(int kind) {
    int flagBits = 0;
    switch (kind) {
    case 0x3B: flagBits = 1; break;
    case 0x3D: flagBits = 2; break;
    case 0x40:
    case 0x41: flagBits = 0x2E; break;
    case 0x3E: flagBits = 0x10; break;
    case 0x3F: flagBits = 0x20; break;
    }
    return flagBits;
}

/* Claims the direction slots of effect record recordIndex: reads the line scripts of its 32 slots, marks which of the
 * position kinds 59 to 65 they use (one bit per kind), then fills the claimed slots with the matrices between the
 * source, the target and the other actors (not run when the camera select mode is set or the record is flagged 0x1000).
 */
void x3_sefClaimDirectionSlots(int recordIndex) {
    SefEffectRecord *record = &x3_sefEffectRecords[recordIndex];

    unsigned char directionBits = 0;
    int slotIndex;
    int keyIndex;
    SefEffectSlot *slotItems;
    AlignedVector4 subtrahend;
    AlignedVector4 minuend;
    if (((x3_gSbStudioBlock[2] >> 2) & 3) != 0) {
        return;
    }
    if (record->flags & 0x1000) {
        return;
    }
    for (slotIndex = 0; slotIndex < 32; slotIndex++) {
        slotItems = SefLineSlotAt(record->slotIds[slotIndex]);
        if (slotItems != 0 && SefSlotHasScript(slotItems->events)) {
            for (keyIndex = 0; slotItems != 0 && slotItems->events[keyIndex].startTime < 0x1000; keyIndex++) {
                const short *keyEntry1 =
                    x3_scGetImmAdrImmIdx2(record->scriptBase, (unsigned short *)slotItems->events, keyIndex * 7);
                if (keyEntry1 != 0) {
                    const short *keyEntry2 = x3_scGetImmAdrImmIdx2(record->scriptBase, (unsigned short *)keyEntry1, 0);
                    const short *keyEntry3 = x3_scGetImmAdrImmIdx2(record->scriptBase, (unsigned short *)keyEntry1, 1);
                    const short *keyEntry4 = x3_scGetImmAdrImmIdx2(record->scriptBase, (unsigned short *)keyEntry2, 0);
                    const short *keyEntry5 = x3_scGetImmAdrImmIdx2(record->scriptBase, (unsigned short *)keyEntry2, 2);
                    const short *keyEntry6 = x3_scGetImmAdrImmIdx2(record->scriptBase, (unsigned short *)keyEntry3, 5);
                    directionBits |= sefHitFlagsForKind(SEF_KEY_HEADER(keyEntry4, -2));
                    directionBits |= sefHitFlagsForKind(SEF_KEY_HEADER(keyEntry5, -2));
                    directionBits |= sefHitFlagsForKind(SEF_KEY_HEADER(keyEntry6, -2));
                    directionBits |= sefHitFlagsForKind(SEF_KEY_HEADER(keyEntry6, -9));
                    if (directionBits == 0x3F) {
                        break;
                    }
                }
            }
        }
        if (directionBits == 0x3F) {
            break;
        }
    }
    if (record->actors[0] != 0 && (directionBits & 0x11)) {
        Matrix4 *m;
        record->bytes144[0] = x3_sefClaimTableSlot();
        m = x3_sefGetActiveTableSlot(record->bytes144[0]);
        if (m != 0) {
            x3_sefSetMatrixOrUnit(m, record->actors[0]);
        }
        record->bytes144[3] = x3_sefClaimTableSlot();
        m = x3_sefGetActiveTableSlot(record->bytes144[3]);
        if (m != 0) {
            x3_sefActorMulLocalMatrix(record->actors[0], 3, m, 1);
        }
    } else {
        record->bytes144[0] = -1;
        record->bytes144[3] = -1;
    }
    if (record->actors[1] != 0 && (directionBits & 0x22)) {
        Matrix4 *m;
        record->bytes144[1] = x3_sefClaimTableSlot();
        m = x3_sefGetActiveTableSlot(record->bytes144[1]);
        if (m != 0) {
            x3_sefSetMatrixOrUnit(m, record->actors[1]);
        }
        record->bytes144[4] = x3_sefClaimTableSlot();
        m = x3_sefGetActiveTableSlot(record->bytes144[4]);
        if (m != 0) {
            x3_sefActorMulLocalMatrix(record->actors[1], 3, m, 1);
        }
    } else {
        record->bytes144[1] = -1;
        record->bytes144[4] = -1;
    }
    if (record->actors[0] != 0 && record->actors[1] != 0 && (directionBits & 0xC)) {
        Matrix4 *m;
        record->bytes144[2] = x3_sefClaimTableSlot();
        m = x3_sefGetActiveTableSlot(record->bytes144[2]);
        if (m != 0) {
            x3_sefGetBattlePoint(&minuend, 1, 1);
            x3_sefGetBattlePoint(&subtrahend, 1, 0);
            subtrahend.y = 0.0f;
            minuend.y = 0.0f;
            x3_sefSetSlotDirectionBetween(m, (Vector4 *)&minuend, (Vector4 *)&subtrahend, &x3_sefDefaultAxis[0]);
            /* Row 3 from the matrix of the target's slot, claimed above with the same bits. */
            Matrix4 *targetMatrix = x3_sefGetActiveTableSlot(record->bytes144[1]);
            /* B39: when the table has no free slot the original reads the row from address 0x30. */
            if (targetMatrix != 0) {
                memcpy((*m)[3], (*targetMatrix)[3], sizeof((*m)[3]));
            } else {
                X3_ORIGINAL_DEFECT(B39, "the direction table had no slot for a target's matrix");
            }
        } else {
            record->bytes144[2] = -1;
        }
    } else if (record->actors[1] != 0 && (directionBits & 0xC)) {
        record->bytes144[2] = record->bytes144[1];
    } else {
        record->bytes144[2] = -1;
    }
    if (directionBits != 0) {
        Matrix4 *m;
        record->bytes144[5] = x3_sefClaimTableSlot();
        m = x3_sefGetActiveTableSlot(record->bytes144[5]);
        if (m != 0) {
            if (record->actors[0] != 0) {
                x3_sefReadProbePoint(record->actors[0], 3, (Vector4 *)(*m)[0], 0);
            }
            if (record->actors[1] != 0) {
                float entryScale;
                x3_sefReadProbePoint(record->actors[1], 3, (Vector4 *)(*m)[1], 0);
                entryScale = x3_sefGetEntryScale(record->actors[1]);
                (*m)[2][0] = 0.0f;
                (*m)[2][1] = 0.0f;
                (*m)[2][2] = entryScale * 0.1f;
                (*m)[2][3] = 1.0f;
            }
        } else {
            record->bytes144[5] = -1;
        }
    } else {
        record->bytes144[5] = -1;
    }
    record->flags |= 0x1000;
}

/* Returns the effect slot at index (0x6C bytes each) when in range, else 0. */
static inline SefEffectSlot *sefEffectSlotFor(int index) {
    if ((index >= 0) && (index < x3_sefEffectSlotCount)) {
        return &x3_sefEffectSlots[index];
    }
    return 0;
}

/* Counts the live slots of a schedule block, marks the last live one with SEF_LAST_SLOT_FLAG and returns the count. */
int x3_sefCountAndMarkActiveSlots(SefEffectRecord *schedule) {
    int count;
    int bestIndex;
    int i;

    count = 0;
    if (schedule != 0) {
        bestIndex = -1;
        for (i = 0; i < 32; i++) {
            SefEffectSlot *slot = sefEffectSlotFor(schedule->slotIds[i]);
            if ((slot != 0) && (slot->events != 0) && ((slot->flags & 1) != 0)) {
                count++;
                bestIndex = i;
            }
        }
        if (bestIndex >= 0) {
            SefEffectSlot *slot = sefEffectSlotFor(schedule->slotIds[bestIndex]);
            if (slot != 0) {
                slot->flags |= SEF_LAST_SLOT_FLAG;
            }
        }
    }
    return count;
}

int x3_svFindEffectMapperIndex(int kind);

/* Sets the stride (kind) and the keys of a sequence. */
static inline void sefBindHandle(SdvSequence *handle, short *address, int kind) {
    handle->stride = kind;
    handle->keys = address;
}

/* Schedules one effect record for the script at loadTag: binds its sequences from the table, reuses reuseIndex or
 * takes a free record, copies the actors and the key of the request and resets its state. Returns the record index,
 * or -1. */
int x3_sefScheduleEffectRecord(unsigned short *table, const SefLinkedContext *request, const Vector4 *offset,
                               const void *loadTag, int delayFrames, int reuseIndex, int flag, int loadFlags) {
    const unsigned char *savedLoadTag;
    short *windHandle;
    unsigned short *cameraHandle;
    short *specialHandle;
    short *alterHandle;
    short *effectSeqHandle;
    short *tailHandle;
    const Vector4 *source;
    SefEffectRecord *record;
    int recordIndex;
    int mapperIndex;
    int i;

    windHandle = x3_scGetImmAdrImmIdx2(loadTag, table, 0);
    cameraHandle = x3_scGetImmAdrImmIdx2(loadTag, table, 1);
    specialHandle = x3_scGetImmAdrImmIdx2(loadTag, table, 2);
    alterHandle = x3_scGetImmAdrImmIdx2(loadTag, table, 3);
    effectSeqHandle = x3_scGetImmAdrImmIdx2(loadTag, table, -1);
    tailHandle = x3_scGetImmAdrImmIdx2(loadTag, table, 5);
    table += 6;
    if (reuseIndex >= 0) {
        SefEffectRecord *reused;

        recordIndex = reuseIndex;
        reused = &x3_sefEffectRecords[recordIndex];
        reused->linkValue = -1;
        reused->slotList = table;
        reused->time = 0;
        sefShowForgetRecord(recordIndex);
    } else {
        recordIndex = x3_sefClaimAllocRecord(table);
    }
    if (recordIndex < 0) {
        return -1;
    }
    savedLoadTag = sLineScriptBase;
    sLineScriptBase = loadTag;
    record = &x3_sefEffectRecords[recordIndex];
    record->effectKey = request->effectKey;
    record->speed = request->scale;
    memcpy(&record->word78, &request->word20, sizeof(record->word78));
    record->actors[0] = request->source;
    record->actors[1] = request->target;
    for (i = 0; i < 4; i++) {
        record->actors[2 + i] = request->actors[i];
    }
    if (record->speed == 0.0f) {
        record->speed = 1.0f;
    }
    source = offset;
    if (source == 0) {
        source = &x3_sefDefaultPoint;
    }
    record->position = *source;
    record->rotation = zgs_vec_origin();
    record->delayFrames = delayFrames;
    record->scriptBase = loadTag;
    record->flags = flag ? 0x2000000 : 0;
    record->floatF4 = 0.0f;
    record->createdStep = x3_gSefExecSteps;
    record->handleClass = 0;
    record->recordIndex = recordIndex;
    record->color = zgs_vec_make(1.0f, 1.0f, 1.0f, 1.0f);
    memset(&record->camera, 0, sizeof(record->camera));
    memset(&record->special, 0, sizeof(record->special));
    memset(&record->alter, 0, sizeof(record->alter));
    memset(&record->effectSeq, 0, sizeof(record->effectSeq));
    memset(&record->wind, 0, sizeof(record->wind));
    memset(&record->tail, 0, sizeof(record->tail));
    memset(record->tail.headIds, -1, sizeof(record->tail.headIds));
    sefBindHandle(&record->effectSeq, effectSeqHandle, 10);
    sefBindHandle(&record->alter, alterHandle, 32);
    sefBindHandle(&record->special.sequence, specialHandle, 2);
    sefBindHandle(&record->wind, windHandle, 11);
    sefBindHandle(&record->tail.sequence, tailHandle, 0);
    /* The request block is passed on as the camera request, as in the original. */
    x3_sdvSelectCamera(&record->camera, loadTag, cameraHandle, request);
    record->scale = zgs_vec_make(1.0f, 1.0f, 1.0f, 1.0f);
    record->gate = 1;
    record->cullRadius = 8.0f;
    if (x3_sefSpawnRecordItems((SefSpawnItem *)table, recordIndex, loadFlags) == 0) {
        record->flags &= ~0x2000000;
    }
    sLineScriptBase = savedLoadTag;
    mapperIndex = x3_svFindEffectMapperIndex(request->effectKey);
    record->mapper = mapperIndex;
    record->liveSlotCount = x3_sefCountAndMarkActiveSlots(record);
    return recordIndex;
}

/* Schedules an effect record for tableId at the given request and offset, with the fixed 0 and 1 arguments. */
int x3_sefCreateScheduler(unsigned short *tableId, const SefLinkedContext *scheduleRequest,
                          const Vector4 *scheduleOffset, const void *loadTag, int reuseIndex) {
    return x3_sefScheduleEffectRecord(tableId, scheduleRequest, scheduleOffset, loadTag, 0, reuseIndex, 1, 0);
}

extern f32 x3_MMathMakeRandomSigned(void);

void x3_sefApplyMatrixVector(Vector4 *transformedVector, Matrix4 *matrix, Vector4 *vector);

/* Jitters the position of target from the noise of two probe points of the actor pathId, and sets the scale of
 * target for kind 2. */
void x3_sefApplyRequestJitter(const SefEffectRecord *source, SefEffectRecord *target, XenoActor *pathId) {
    AlignedVector4 delta;
    AlignedVector4 pointA;
    AlignedVector4 pointB;

    if (target != 0) {
        if (source->liveSlotCount >= 2) {
            x3_sefReadProbePoint(pathId, 2, (Vector4 *)&pointA, 0);
            x3_sefReadProbePoint(pathId, 3, (Vector4 *)&pointB, 0);
            delta = zgs_vec_sub_xyz(pointA, pointB);
            delta.x = x3_sefNoiseNext() * source->scalePercent * 0.01f;
            delta.y *= x3_MMathMakeRandomSigned();
            delta.z = x3_sefRandf() * source->scalePercent * 0.01f;
            x3_sefApplyMatrixVector((Vector4 *)&target->position, (Matrix4 *)pathId->localMatrix, (Vector4 *)&delta);
        }
        if (((unsigned short)source->word78 >> 8) == 2) {

            target->position.z = 0.0f;
            target->scalePercent = (u16)zgs_console_to_uint((x3_sefRandf() * 0.1f + 0.9f) * source->scalePercent);
        }
    }
}

/* Runs the effect callbacks of one request state. Kind 2 states (high byte of the
 * kind word is 2) use one fixed key: 0x136006 for kind 1, 0x136007 for kind 3.
 * Other states run sefApplyRequestJitter for every set bit of the 12-bit mask, with the
 * keys of gSefRequestKeys. */
/* Copies the head of a request (the actors, the effect key, the scale and the words up to +0x30), the part a
 * scheduled request carries. */
static void SefCopyRequestHead(SefLinkedContext *dst, const SefLinkedContext *src) {
    int i;

    dst->source = src->source;
    dst->target = src->target;
    for (i = 0; i < 4; i++) {
        dst->actors[i] = src->actors[i];
    }
    dst->effectKey = src->effectKey;
    dst->scale = src->scale;
    dst->word20 = src->word20;
    dst->word22 = src->word22;
    dst->word24 = src->word24;
    dst->word28 = src->word28;
    dst->word2C = src->word2C;
}

extern unsigned int x3_gSefRequestKeys[5];

SefEffectRecord *x3_sefCreateScheduledRequest(const SefLinkedContext *requestKey);

/* Runs the effect callbacks of one record. Kind 2 records (high byte of the low half of word78 is 2) use one fixed
 * key: 0x136006 for kind 1, 0x136007 for kind 3. Other records run sefApplyRequestJitter for every set bit of the
 * 12-bit mask in the high half of word78, with the keys of gSefRequestKeys. */
void x3_sefRunRequestCallbacks(SefEffectRecord *state) {
    SefLinkedContext frame;
    unsigned int kindLow;
    unsigned int mask;
    unsigned int bit;
    int index;
    int i;

    kindLow = (unsigned char)state->word78;
    if (kindLow == 0) {
        return;
    }
    mask = ((unsigned int)state->word78 >> 16) & 0xfff;
    memset(&frame, 0, sizeof(frame));
    /* The record's actors, key and speed become the head of the request. The word after them is cleared. */
    frame.source = state->actors[0];
    frame.target = state->actors[1];
    for (i = 0; i < 4; i++) {
        frame.actors[i] = state->actors[i + 2];
    }
    frame.effectKey = state->effectKey;
    frame.scale = state->speed;
    if (frame.target == 0) {
        frame.target = frame.source;
    }
    if (((unsigned short)state->word78 >> 8) == 2) {
        if (kindLow == 1) {
            frame.effectKey = 0x136006;
        } else if (kindLow == 3) {
            frame.effectKey = 0x136007;
        } else {
            return;
        }
        x3_sefApplyRequestJitter(state, x3_sefCreateScheduledRequest(&frame), frame.target);
        return;
    }
    if (mask == 0) {
        return;
    }
    bit = 1;
    for (index = 0; index < 5; index++) {
        if ((mask & bit) != 0) {
            frame.effectKey = (int)x3_gSefRequestKeys[index];
            x3_sefApplyRequestJitter(state, x3_sefCreateScheduledRequest(&frame), frame.target);
        }
        bit <<= 1;
    }
}

/* Returns 1 when the camera select bits (bits 2-3 of gCameraSelectFlags) are 2,
 * the mode that reads the probe view from the linked camera. */
int x3_sefCameraSelectIsLinked(void) {
    int cameraSelect = (x3_gSbStudioBlock[2] >> 2) & 3;

    return cameraSelect == 2;
}

int x3_sefCopyProbeView(Matrix4 *destination, const XenoActor *source);
static int sefShowCopyProbeView(Matrix4 *destination, const XenoActor *source, const Matrix4 *view, int linked);

/* Copies the probe view of an actor into destination: its second joint matrix when the camera select is 2 and the
 * actor has joint matrices, else its local matrix. Returns 1 when linked. */
int x3_sefCopyProbeView(Matrix4 *destination, const XenoActor *source) {
    const Matrix4 *view;
    int found;

    found = 0;
    view = (const Matrix4 *)source->localMatrix;
    if (x3_sefCameraSelectIsLinked() != 0 && source->jointMatrices != 0) {
        view = (const Matrix4 *)source->jointMatrices[1].m;
        found = 1;
    }
    if (destination != 0) {
        if (!sefShowCopyProbeView(destination, source, view, found)) {
            memcpy(destination, view, sizeof(Matrix4));
        }
    }
    return found;
}

extern const Matrix4 x3_MMathUnitMatrix;

/* Copies the probe view of the actor sourceMatrix into destinationMatrix, or stores the unit matrix when there is no
 * actor. */
void x3_sefSetMatrixOrUnit(Matrix4 *destinationMatrix, const XenoActor *sourceMatrix) {
    if (sourceMatrix != 0) {
        x3_sefCopyProbeView(destinationMatrix, sourceMatrix);
        return;
    }
    /* Rows 0 to 2 of the unit matrix, row 3 the origin (0, 0, 0, 1). */
    memcpy(destinationMatrix, x3_MMathUnitMatrix, sizeof(float[3][4]));
    zgs_vec_store((*destinationMatrix)[3], zgs_vec_origin());
}

#define SEF_KEY_VIEW (&x3_sefRequestKeyBlock)

extern Vector4 x3_gSefDepthOffsetVector;
SefEntry *x3_sefFindEntryById(const struct XenoActor *key);

/* Fills the request key block from the source, the target and four
 * actors: their entries, matrices and the direction matrix. The studio
 * mode (bits 2-3 of x3_gSbStudioBlock[2]) decides whether actors 2 and 3 count.
 * Sets the scale, which the original kept in the z of the depth offset vector. */
void x3_sefFillRequestKeyBlock(struct XenoActor *source, struct XenoActor *target, struct XenoActor *actor0,
                               struct XenoActor *actor1, struct XenoActor *actor2, struct XenoActor *actor3) {
    Vector4 subtrahend;
    Vector4 minuend;

    SEF_KEY_VIEW->source = source;
    SEF_KEY_VIEW->target = target;
    SEF_KEY_VIEW->actors[0] = actor0;
    SEF_KEY_VIEW->actors[1] = actor1;
    if (((int)((x3_gSbStudioBlock[2] >> 2) & 3)) == 0) {
        SEF_KEY_VIEW->actors[2] = actor2;
        SEF_KEY_VIEW->actors[3] = actor3;
    } else {
        SEF_KEY_VIEW->actors[2] = 0;
        SEF_KEY_VIEW->actors[3] = 0;
    }
    SEF_KEY_VIEW->objectTable = x3_sefFindEntryById(source);
    SEF_KEY_VIEW->kindTables[0] = ((int)((x3_gSbStudioBlock[2] >> 2) & 3)) != 1 ? x3_sefFindEntryById(target) : 0;
    SEF_KEY_VIEW->kindTables[1] = x3_sefFindEntryById(actor0);
    SEF_KEY_VIEW->kindTables[2] = x3_sefFindEntryById(actor1);
    if (((int)((x3_gSbStudioBlock[2] >> 2) & 3)) == 0) {
        SEF_KEY_VIEW->kindTables[3] = x3_sefFindEntryById(actor2);
        SEF_KEY_VIEW->kindTables[4] = x3_sefFindEntryById(actor3);
    } else {
        SEF_KEY_VIEW->kindTables[3] = 0;
        SEF_KEY_VIEW->kindTables[4] = 0;
    }
    if (source != 0) {
        x3_sefSetMatrixOrUnit((Matrix4 *)SEF_KEY_VIEW->kind256Matrix, source);
    } else {
        Vu0CopyUnitMatrix(SEF_KEY_VIEW->kind256Matrix, x3_MMathUnitMatrix);
    }
    x3_sefSetMatrixOrUnit((Matrix4 *)SEF_KEY_VIEW->kind512Matrix, target);
    x3_sefSetMatrixOrUnit((Matrix4 *)SEF_KEY_VIEW->actorMatrices[0], actor0);
    x3_sefSetMatrixOrUnit((Matrix4 *)SEF_KEY_VIEW->actorMatrices[1], actor1);
    if (((int)((x3_gSbStudioBlock[2] >> 2) & 3)) == 0) {
        x3_sefSetMatrixOrUnit((Matrix4 *)SEF_KEY_VIEW->actorMatrices[2], actor2);
        x3_sefSetMatrixOrUnit((Matrix4 *)SEF_KEY_VIEW->actorMatrices[3], actor3);
    } else {
        Vu0CopyUnitMatrix(SEF_KEY_VIEW->actorMatrices[2], x3_MMathUnitMatrix);
        Vu0CopyUnitMatrix(SEF_KEY_VIEW->actorMatrices[3], x3_MMathUnitMatrix);
    }
    if (source != 0) {
        x3_sefGetBattlePoint(&minuend, 1, 1);
        x3_sefGetBattlePoint(&subtrahend, 1, 0);
        subtrahend.y = 0;
        minuend.y = 0;
        x3_sefSetSlotDirectionBetween(SEF_KEY_VIEW->directionMatrix, &minuend, &subtrahend, &x3_sefDefaultAxis[0]);
        {
            memcpy(SEF_KEY_VIEW->directionMatrix[3], SEF_KEY_VIEW->kind512Matrix[3],
                   sizeof(SEF_KEY_VIEW->directionMatrix[3]));
        }
    } else {
        QuadwordCopyMatrixT0(SEF_KEY_VIEW->directionMatrix, SEF_KEY_VIEW->kind512Matrix);
    }
    if (x3_sefCurrentEffectRecord != 0 && x3_sefCurrentEffectRecord->scalePercent != 0) {
        x3_gSefDepthOffsetVector.z = (float)x3_sefCurrentEffectRecord->scalePercent * 0.01f;
    } else {
        x3_gSefDepthOffsetVector.z = x3_sefGetEntryScale(target) * 0.1f;
    }
}

struct XglCamera;

/* For each eligible record of the effect table (not in studio mode 0): the record clock, in thousandths of a frame,
 * is compared with the start frames of the record's slots; a slot that has started sets the camera default time
 * scale from its scale byte at 0x6B and the step state takes the scaled frame step. Records with an active slot
 * then run sefRunRequestCallbacks. */
void x3_sefApplySlotTimeScale(SefEffectRecord *records) {
    SefEffectRecord *record;
    short *slotIdCursor;
    SefEffectSlot *slot;
    XglCamera *camera;
    int i;
    int k;
    int recordFrame;
    int activeCount;
    const float thousandthsPerFrame = 1000.0f;
    float unitScale;

    if (SEF_STUDIO_MODE() != 0) {
        return;
    }
    i = 0;
    if (x3_sefEffectRecordCount > 0) {
        record = records;
        do {
            activeCount = 0;
            if (record->inUse != 0 && record->gate != 0 && (record->flags & 0x400502) == 0 &&
                record->delayFrames <= 0) {
                recordFrame = (int)((float)record->time / thousandthsPerFrame);
                if (recordFrame >= 4095) {
                    recordFrame = 4092;
                }
                slotIdCursor = record->slotIds;
                for (k = 31; k >= 0; k--, slotIdCursor++) {
                    slot = sefEffectSlotFor(*slotIdCursor);
                    if (slot == 0) {
                        continue;
                    }
                    if (recordFrame < slot->effectKind) {
                        continue;
                    }
                    activeCount += slot->flags & 1;
                    if (slot->timeScalePercent < 0) {
                        continue;
                    }
                    unitScale = 1.0f;
                    camera = x3_xglStudioGetCamera2(0);
                    camera->defaultScale = (float)slot->timeScalePercent * 0.01f;
                    camera = x3_xglStudioGetCamera2(0);
                    if (__builtin_fabsf(camera->defaultScale - unitScale) < 0.000001f) {
                        camera = x3_xglStudioGetCamera2(0);
                        camera->defaultScale = unitScale;
                    }
                    camera = x3_xglStudioGetCamera2(0);
                    x3_sefKeyframeStepBlock.frameStep =
                        (float)(int)(((camera->defaultScale *
                                       ((float)x3_sefKeyframeStepBlock.stepThousandths / thousandthsPerFrame)) +
                                      0.0001f) *
                                     thousandthsPerFrame) /
                        thousandthsPerFrame;
                }
                if (activeCount != 0) {
                    x3_sefRunRequestCallbacks(record);
                }
            }
            record++;
        } while (++i < x3_sefEffectRecordCount);
    }
}

int x3_sefBuildEffectMatrix(const Vector4 *rotation, const Vector4 *translation, const Vector4 *scale,
                            Matrix4 *effectMatrix);

/* Adds the lane tallies of every line of the record's slots to the tally of its model:
 * one term per line, sized by its header and tail words and entry count. */
void x3_sefAddSlotLaneTallies(SefEffectRecord *record) {
    s32 slotIndex;
    s32 slotLine;

    record->position.w = 1.0f;
    if (x3_sefBuildEffectMatrix((const Vector4 *)&record->rotation, (const Vector4 *)&record->position,
                                (const Vector4 *)&record->scale, 0) != 0) {
        record->flags |= 0x1000000;
    } else {
        record->flags &= ~0x1000000u;
    }
    for (slotIndex = 0; slotIndex < 32; slotIndex++) {
        SefEffectSlot *slot = SefLineSlotAt(record->slotIds[slotIndex]);
        /* A slot counts once its events are past the first marker (a word compare of 2 or more on the console). */
        if (slot != 0 && slot->events != 0 && slot->events != SEF_SLOT_SCRIPT_MARKER(1)) {
            for (slotLine = 0; slotLine < 32; slotLine++) {
                s32 lineId = slot->lineHandles[slotLine];
                SefLineData *line;
                if (lineId < 0) {
                    continue;
                }
                line = &x3_sefLineDataRecords[lineId];
                if (line->count != 0) {
                    if ((short)line->packets[0].resourceKind == 4) {
                        s32 isTwoLane = 0;
                        s32 tailWord;
                        s32 laneCount;
                        if (SEF_KEY_HEADER(line->keys[0], -2) == 8 || (unsigned short)line->directionMode == 8) {
                            isTwoLane = 1;
                        }
                        tailWord = 0;
                        if (line->angleKeys != 0) {
                            tailWord = SEF_KEY_HEADER(line->angleKeys, -1);
                        }
                        laneCount = tailWord != 0 ? 17 : 14;
                        if (line->packets[0].flags & 0x4000) {
                            laneCount *= 2;
                        }
                        laneCount *= line->count;
                        if (isTwoLane) {
                            x3_sefEffectTallies[record->mapper].laneCounts[1] += laneCount;
                        } else if (line->inUse & 0x4000) {
                            x3_sefEffectTallies[record->mapper].laneCounts[2] += laneCount;
                        } else {
                            x3_sefEffectTallies[record->mapper].laneCounts[0] += laneCount;
                        }
                    } else {
                        x3_sefEffectTallies[record->mapper].laneCounts[3] += line->count;
                    }
                }
            }
        }
    }
}

/* Rebases the effect record's clock and the times of its slots, lines and points by one
 * 5000000 step (the points by 5000) when the clock is above 0xFA0000. */
void x3_sefRebaseRecordTimes(SefEffectRecord *record) {
    s32 index;
    s32 pointIndex;
    s32 timeIndex;
    s32 timeShift;

    if (record->time > 0xFA0000) {
        timeShift = 5000000;
        record->time -= timeShift;
        for (index = 0; index < 32; index++) {
            SefEffectSlot *slot = SefLineSlotAt(record->slotIds[index]);
            if (slot != 0) {
                /* The inner loop reuses index: the match requires this nested form. */
                for (index = 0; index < 32; index++) {
                    SefLineData *line = SefSlotLineAt(slot->lineHandles[index]);
                    if (line != 0) {
                        line->frame -= timeShift;
                        line->emitFrame -= timeShift;
                        for (pointIndex = 0; pointIndex < 256; pointIndex++) {
                            SefPoint *point = SefPointAt(line->pointHandles[pointIndex]);
                            if (point != 0) {
                                if (point->birthFrame - 5000 < 0) {
                                    point->birthFrame = 0;
                                } else {
                                    point->birthFrame -= 5000;
                                }
                                for (timeIndex = 0; timeIndex < 32; timeIndex++) {
                                    if (point->emitStamps[timeIndex] - 5000 < 0) {
                                        point->emitStamps[timeIndex] = 0;
                                    } else {
                                        point->emitStamps[timeIndex] -= 5000;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

extern int x3_gSefRecordKeyLatch;
extern int x3_gSefLatchedRecordKeyWord;
void x3_battleCameraSetPhase(s32 nextBattlePhase);
extern SefCameraMatrixBlock x3_sefCameraMatrixBlock;
void x3_sefUpdateEntryLights(void);
void x3_sefRebuildEntryTable(void);
void x3_sefRefreshProbePoints(void);
void x3_sdvExecActorSweepSeq(SdvSequence *sequence);
void x3_sdvWindUpdateKeys(SdvSequence *sequence, int effectKey, unsigned short effectSubkey);
void x3_sdvWindReleaseSlots(int key, int subkey);
void x3_sefHandOverLightPoints(void);

#define SEF_TIME_ROUNDING 0.0001f

/* Converts a frame count to thousandths of a frame, with the small SEF_TIME_ROUNDING bias. */
static inline int sefFramesToThousandths(float x) {
    return (int)((x + SEF_TIME_ROUNDING) * 1000.0f);
}

/* Rounds a frame count to a whole number of thousandths of a frame. */
static inline float sefRoundFrames(float x) {
    return (float)sefFramesToThousandths(x) / 1000.0f;
}

void x3_sefTickGroupTimers(void);
void x3_sefResetEntryFlagsAndOrigin(void);
XglCamera *x3_xglStudioGetActiveCamera(void);
void x3_sefGetGroupCenter(float *center, int owner, unsigned short key);

/* Runs one frame of the effect records: ticks each live record (or finishes it when its
 * link value is negative), and returns 1 while some record is still pending. */
int x3_sefRunEffectRecords(SefEffectRecord *only) {
    int pendingCount = 0;
    int anyPlaying = 0;
    int recordIndex;
    int slotIndex;
    int recordFlag2;
    int activeCount;
    int wholeFrames;
    SefEffectRecord *record;
    XglCamera *activeCamera;
    float timeFrames;
    x3_gSefWideFlagLineCount = 0;
    x3_sefVectorMode = 0;
    x3_sefUpdateEntryLights();
    x3_sefRebuildEntryTable();
    x3_sefRefreshProbePoints();
    x3_sefTickGroupTimers();
    x3_sefResetEntryFlagsAndOrigin();
    x3_gSbStudioBlock[2] &= ~(u64)0x20;
    activeCamera = x3_xglStudioGetActiveCamera();
    if (x3_sefCameraMatrixBlock.w94 != 0) {
        memcpy(&x3_sefCameraMatrixBlock.m40, &x3_sefCameraMatrixBlock.m0, sizeof(M4));
    } else {
        memcpy(&x3_sefCameraMatrixBlock.m40, &activeCamera->travel.transform, sizeof(M4));
        x3_sefCameraMatrixBlock.w94 = 1;
    }
    memcpy(&x3_sefCameraMatrixBlock.m0, &activeCamera->travel.transform, sizeof(M4));
    x3_sefCameraMatrixBlock.m0.r[3].y = 0.0f;
    x3_sefCameraMatrixBlock.p90 = &activeCamera->travel.inverseTransform;
    x3_sefCameraMatrixBlock.m40.r[3].y = 0.0f;
    /* The camera motion of this frame: xyz of the difference, w of the current row. */
    x3_sefCameraMatrixBlock.v80 = zgs_vec_sub_xyz(x3_sefCameraMatrixBlock.m0.r[3], x3_sefCameraMatrixBlock.m40.r[3]);
    x3_sefKeyframeStepBlock.frameStep = sefRoundFrames(x3_xglStudioGetCamera2(0)->defaultScale *
                                                       ((float)x3_sefKeyframeStepBlock.stepThousandths / 1000.0f));
    if (only == 0) {
        x3_sefApplySlotTimeScale(x3_sefEffectRecords);
    }
    for (recordIndex = 0; recordIndex < x3_sefEffectRecordCount; recordIndex++) {
        record = &x3_sefEffectRecords[recordIndex];
        recordFlag2 = record->flags & 2;
        activeCount = 0;
        if (only != 0 && record != only) {
            continue;
        }
        if (record->slotList != 0) {
            if (record->flags & 0x400000) {
                x3_sefCurrentEffectRecord = record;
                x3_sefAddSlotLaneTallies(record);
                if (record->gate != 0) {
                    x3_sdvStartSlotEvents(&record->special);
                }
            } else {
                if (record->delayFrames > 0) {
                    record->delayFrames--;
                    pendingCount++;
                    continue;
                }
                x3_gSefRecordKeyLatch = record->effectKey;
                sLineScriptBase = record->scriptBase;
                x3_sefCurrentEffectRecord = record;
                x3_sefKeyframeStepBlock.recordStep = sefRoundFrames(record->speed * x3_sefKeyframeStepBlock.frameStep);
                timeFrames = (float)record->time / 1000.0f;
                record->time += sefFramesToThousandths(x3_sefKeyframeStepBlock.recordStep);
                /* The key, the speed and word78 of the record become the key words of the request block. */
                x3_sefRequestKeyBlock.effectKey = record->effectKey;
                x3_sefRequestKeyBlock.scale = record->speed;
                x3_sefRequestKeyBlock.word20 = (unsigned short)record->word78;
                x3_sefRequestKeyBlock.word22 = (unsigned short)((unsigned int)record->word78 >> 16);
                x3_sefRequestKeyBlock.flags = (int)record->flags;
                x3_sefRequestKeyBlock.kind1VectorY = record->floatF4;
                x3_sefRequestKeyBlock.word2BC = recordFlag2;
                x3_sefFillRequestKeyBlock(record->actors[0], record->actors[1], record->actors[2], record->actors[3],
                                          record->actors[4], record->actors[5]);
                x3_sefClaimDirectionSlots(recordIndex);
                x3_sefMotionFloorCurve.floorBase = 0.0f;
                if (((x3_gSefRecordKeyLatch >> 28) & 3) == 1 && record->actors[0] != 0) {
                    x3_sefMotionFloorCurve.floorBase = record->actors[0]->position.y;
                }
                x3_sefGetGroupCenter(&x3_sefEffectEntryTable.originVector.x, x3_gSefRecordKeyLatch,
                                     record->createdStep);
                record->position.w = 1.0f;
                if (x3_sefBuildEffectMatrix((const Vector4 *)&record->rotation, (const Vector4 *)&record->position,
                                            (const Vector4 *)&record->scale, 0)) {
                    record->flags |= 0x1000000;
                } else {
                    record->flags &= ~0x1000000u;
                }
                if (!recordFlag2 && (record->flags & SEF_NEW_RECORD_FLAG) && timeFrames > 2.0f) {
                    record->flags &= ~SEF_NEW_RECORD_FLAG;
                    x3_sefSetEntryFlagsByKey(x3_sefRequestKeyBlock.source, 4);
                }
                wholeFrames = (int)timeFrames;
                for (slotIndex = 0; slotIndex < 32; slotIndex++) {
                    if (x3_sefRunEffectSlotScript(&record->slotIds[slotIndex], wholeFrames, 0, recordIndex)) {
                        activeCount++;
                    }
                }
                if (!(record->flags & 0x40)) {
                    anyPlaying |= x3_sdvCameraScheduleUpdate(&record->camera, timeFrames);
                    if (anyPlaying) {
                        /* Studio switch on, or studio mode other than 1, and the camera phase not yet set. */
                        if ((x3_gSbStudioBlock[0] & 1) != 0 || SEF_STUDIO_MODE() != 1) {
                            if ((x3_gSbStudioBlock[2] & 1) == 0) {
                                x3_battleCameraSetPhase(1);
                                x3_gSbStudioBlock[2] |= 1;
                            }
                        }
                    }
                }
                if (!recordFlag2) {
                    x3_sdvExecActorSweepSeq(&record->effectSeq);
                    x3_sdvWindUpdateKeys(&record->wind, record->effectKey, record->createdStep);
                }
                x3_sdvFeedOwnerSpecials(&record->special, record->scriptBase);
                x3_sdvStartSequenceAlters(&record->alter, &record->request, record->mapper, recordIndex,
                                          record->scriptBase);
                x3_sdvFlareUpdateOwner(&record->tail, record->scriptBase, (int)timeFrames);
                if (record->gate != 0) {
                    x3_sdvStartSlotEvents(&record->special);
                }
                if (activeCount == 0) {
                    if (!recordFlag2) {
                        x3_sdvWindReleaseSlots(record->effectKey, record->createdStep);
                    }
                    if (record->linkValue < 0 && !(record->flags & 0x20)) {
                        x3_sefReleaseEffectRecord(recordIndex);
                        continue;
                    }
                    for (slotIndex = 0; slotIndex < 32; slotIndex++) {
                        x3_sefReleaseEffectSlot(record->slotIds[slotIndex]);
                        record->slotIds[slotIndex] = -1;
                    }
                    record->time = (int)(float)record->linkValue;
                    x3_sefSpawnRecordItems((const SefSpawnItem *)(const void *)record->slotList, recordIndex, 0);
                    recordIndex--;
                    continue;
                }
                x3_sefRebaseRecordTimes(record);
                if (!(record->flags & 0x40)) {
                    pendingCount++;
                }
            }
        }
        record->flags &= ~9u;
    }
    x3_sefHandOverLightPoints();
    x3_sefVectorMode = 0;
    return pendingCount > 0;
}

extern SefEntryTableShort x3_sefEffectEntryTable;
void x3_xglLightSetDefaults(XenoLight *light);

/* Calls xglLightSetDefaults on the light of every live effect entry (owner set, mode value not 2) while cameraSelect is
 * 0. */
void x3_sefUpdateEntryLights(void) {
    int index;

    if ((int)((x3_gSbStudioBlock[2] >> 2) & 3) == 0) {
        for (index = 0; index < x3_sefEffectEntryTable.effectEntryCount; index++) {
            SefEntry *entry = &x3_sefEffectEntryTable.effectEntries[index];

            if (entry->owner != 0 && entry->modeValue != 2) {
                x3_xglLightSetDefaults(&entry->owner->light);
            }
        }
    }
}

/* Adds or updates the entry of object: a new entry takes mode value and a half height from sefReadProbePoint and its
 * camera scale (the y scale of the actor when cameraSelect is 0), clamped to [0.25, 4]. Does nothing past 24 entries.
 */
void x3_sefRegisterEntry(XenoActor *object, int value) {
    int index;
    Vector4 scratch;

    for (index = 0; index < x3_sefEffectEntryTable.effectEntryCount; index++) {
        if (x3_sefEffectEntryTable.effectEntries[index].owner == object) {
            break;
        }
    }
    if (index == x3_sefEffectEntryTable.effectEntryCount && index < 24) {
        SefEntry *entry = &x3_sefEffectEntryTable.effectEntries[index];

        x3_sefEffectEntryTable.effectEntryCount++;
        entry->owner = object;
        entry->modeZero = 0;
        entry->modeValue = value;
        if (x3_sefReadProbePoint(object, 0, &scratch, 0) != 0) {
            entry->halfHeight = scratch.y * 0.5f;
            if ((int)((x3_gSbStudioBlock[2] >> 2) & 3) == 0) {
                entry->halfHeight *= object->scale.y;
            }
        }
        if (entry->halfHeight > 4.0f) {
            entry->halfHeight = 4.0f;
        } else if (entry->halfHeight < 0.25f) {
            entry->halfHeight = 0.25f;
        }
    }
}

/* The record of one of the 40 actor slots (sefGetActorSlot): the two actors that get effect entries. */

/* Clears the entry table, then registers the actors of each live record without flag 0x400 and of the 40 actor
 * slots of sefGetActorSlot. */
void x3_sefRebuildEntryTable(void) {
    s32 index;
    const SefEffectGroup *object;

    x3_sefEffectEntryTable.effectEntryCount = 0;
    x3_sefEffectEntryTable.originVector = zgs_vec_origin();
    for (index = 0; index < 24; index++) {
        SefEntry *entry = &x3_sefEffectEntryTable.effectEntries[index];

        entry->owner = 0;
        entry->modeZero = 0;
        entry->modeValue = 0;
        entry->unmodeled_1592 = 0;
        entry->effectEntryFlags = 0;
        entry->clearedVector0 = zgs_vec_origin();
        entry->clearedVector1 = zgs_vec_origin();
    }
    for (index = 0; index < x3_sefEffectRecordCount; index++) {
        SefEffectRecord *record = &x3_sefEffectRecords[index];

        if (record->inUse != 0 && !(record->flags & 0x400)) {
            if (record->actors[0] != 0) {
                x3_sefRegisterEntry(record->actors[0], 1);
            }
            if (record->actors[1] != 0) {
                x3_sefRegisterEntry(record->actors[1], 0);
            }
            if (record->actors[2] != 0) {
                x3_sefRegisterEntry(record->actors[2], 2);
            }
            if (record->actors[3] != 0) {
                x3_sefRegisterEntry(record->actors[3], 2);
            }
            if (SEF_STUDIO_MODE() == 0) {
                if (record->actors[4] != 0) {
                    x3_sefRegisterEntry(record->actors[4], 2);
                }
                if (record->actors[5] != 0) {
                    x3_sefRegisterEntry(record->actors[5], 2);
                }
            }
        }
    }
    for (index = 0; index < 40; index++) {
        object = x3_sefGetActorSlot(index);
        if (object != 0) {
            if (object->sourceActor != 0) {
                x3_sefRegisterEntry(object->sourceActor, 1);
            }
            if (object->targetActor != 0) {
                x3_sefRegisterEntry(object->targetActor, 0);
            }
        }
    }
}

/* Sets flagBits in the effect entry of the actor key; the first entry is tested before the scan. */
void x3_sefSetEntryFlagsByKey(const struct XenoActor *key, int flagBits) {
    SefEntry *foundEntry;
    int effectEntryIndex;

    if (key == 0) {
        return;
    }
    effectEntryIndex = 0;
    if (x3_sefEffectEntryTable.effectEntryCount <= 0) {
        return;
    }
    if (x3_sefEffectEntryTable.effectEntries[0].owner == key) {
        x3_sefEffectEntryTable.effectEntries[0].effectEntryFlags |= flagBits;
        return;
    }
nextEntry:
    effectEntryIndex++;
candidateCheck:
    if (effectEntryIndex >= x3_sefEffectEntryTable.effectEntryCount) {
        return;
    }
    foundEntry = &x3_sefEffectEntryTable.effectEntries[effectEntryIndex];
    if (foundEntry->owner != key) {
        goto nextEntry;
    }
    foundEntry->effectEntryFlags |= flagBits;
}

/* Clears flagBits in the effect entry of the actor key; the first entry is tested before the scan. */
void x3_sefClearEntryFlagsByKey(const struct XenoActor *key, int flagBits) {
    SefEntry *foundEntry;
    int effectEntryIndex;

    if (key == 0) {
        return;
    }
    foundEntry = &x3_sefEffectEntryTable.effectEntries[0];
    effectEntryIndex = 0;
    if (x3_sefEffectEntryTable.effectEntryCount <= 0) {
        return;
    }
    if (foundEntry->owner != key) {
        goto candidateLoop;
        do {
            foundEntry = 0;
        candidateLoop:
            effectEntryIndex++;
            if (effectEntryIndex >= x3_sefEffectEntryTable.effectEntryCount) {
                return;
            }
            foundEntry = &x3_sefEffectEntryTable.effectEntries[effectEntryIndex];
        } while (foundEntry->owner != key);
    }
    foundEntry->effectEntryFlags &= ~flagBits;
}

int x3_tiMRPackageGetNodeMatrix(TiMRPackage *pMRPack, u32 key, Matrix4 nodeMatrix, int useGlobalMatrix);

/* Multiplies the actor's local matrix into out when apply is set; an actor without a block gets the identity and
 * returns 0. */
int x3_sefActorMulLocalMatrix(XenoActor *actor, int nodeKey, Matrix4 *combinedMatrix, int multiplyLocal) {
    if (actor == 0) {
        Vu0CopyUnitMatrix(combinedMatrix, &x3_MMathUnitMatrix);
        return 0;
    }
    /* The original leaves multiplyLocal in the register of the last argument, so it also selects the global matrix. */
    if (x3_tiMRPackageGetNodeMatrix(&actor->motionPack, nodeKey, *combinedMatrix, multiplyLocal) == 0) {
        return 0;
    }
    if (multiplyLocal != 0) {
        x3_MMathMulMatrix(combinedMatrix, (Matrix4 *)actor->localMatrix, combinedMatrix);
    }
    return 1;
}

int x3_tiMRPackageGetNodePoint(TiMRPackage *pMRPack, u32 key, Vector4 *nodePoint, int useGlobalMatrix);

/* Reads point pointIndex of the probe source's package node into out. A nonzero useCameraView maps it through the
 * source's camera view; otherwise it is mapped through the inverse of the matrix sefCopyProbeView builds for the
 * source, when that builds one. Returns 0 only when the point cannot be read. */
int x3_sefReadProbePoint(XenoActor *source, int pointIndex, Vector4 *out, int useCameraView) {
    Matrix4 sourceMatrix;
    Matrix4 inverseMatrix;

    if (x3_tiMRPackageGetNodePoint(&source->motionPack, pointIndex, out, 1) == 0) {
        return 0;
    }
    if (useCameraView != 0) {
        x3_MMathApplyMatrix(out, (Matrix4 *)source->localMatrix, out);
    } else {
        if (x3_sefCopyProbeView(&sourceMatrix, source) != 0) {
            x3_MMathInvertAffineMatrix(&inverseMatrix, &sourceMatrix[0][0]);
            x3_MMathApplyMatrix(out, &inverseMatrix, out);
        }
    }
    return 1;
}

const Vector4 x3_sefStudioPatternEven[16] = {{0.0f, 2.0f, 2.0f, 1.0f},
                                             {0.400000006f, 0.800000012f, 2.0f, 1.0f},
                                             {-0.200000003f, 1.10000002f, 2.0f, 1.0f},
                                             {0.400000006f, 0.800000012f, 2.0f, 1.0f},
                                             {0.200000003f, 1.10000002f, 2.0f, 1.0f},
                                             {-0.100000001f, 0.0f, 2.0f, 1.0f},
                                             {-0.100000001f, 0.600000024f, 2.0f, 1.0f},
                                             {0.100000001f, 0.0f, 2.0f, 1.0f},
                                             {0.100000001f, 0.600000024f, 2.0f, 1.0f},
                                             {0.0f, 0.0f, 2.0f, 1.0f},
                                             {0.0f, 0.0f, 2.0f, 1.0f},
                                             {0.0f, 0.0f, 2.0f, 1.0f},
                                             {0.0f, 0.0f, 2.0f, 1.0f},
                                             {0.0f, 1.70000005f, 2.0f, 1.0f},
                                             {0.0f, 1.54999995f, 2.1500001f, 1.0f},
                                             {0.0f, 1.29999995f, 2.1500001f, 1.0f}};
const Vector4 x3_sefStudioPatternOdd[16] = {{0.0f, 2.0f, -2.0f, 1.0f},
                                            {0.400000006f, 0.800000012f, -2.0f, 1.0f},
                                            {-0.200000003f, 1.10000002f, -2.0f, 1.0f},
                                            {0.400000006f, 0.800000012f, -2.0f, 1.0f},
                                            {0.200000003f, 1.10000002f, -2.0f, 1.0f},
                                            {-0.100000001f, 0.0f, -2.0f, 1.0f},
                                            {-0.100000001f, 0.600000024f, -2.0f, 1.0f},
                                            {0.100000001f, 0.0f, -2.0f, 1.0f},
                                            {0.100000001f, 0.600000024f, -2.0f, 1.0f},
                                            {0.0f, 0.0f, -2.0f, 1.0f},
                                            {0.0f, 0.0f, -2.0f, 1.0f},
                                            {0.0f, 0.0f, -2.0f, 1.0f},
                                            {0.0f, 0.0f, -2.0f, 1.0f},
                                            {0.0f, 1.70000005f, -2.0f, 1.0f},
                                            {0.0f, 1.54999995f, -1.85000002f, 1.0f},
                                            {0.0f, 1.29999995f, -1.85000002f, 1.0f}};
/* Refreshes the probe points of every effect entry with an object: the local matrices and the local and camera points
 * of each of its 51 indices. An entry whose model has no key takes the studio pattern (sefStudioPatternOdd for odd
 * entries, sefStudioPatternEven otherwise) instead, when the studio flag is on. */
void x3_sefRefreshProbePoints(void) {
    s32 effectEntryIndex;
    s32 pointIndex;

    for (effectEntryIndex = 0; effectEntryIndex < x3_sefEffectEntryTable.effectEntryCount; effectEntryIndex++) {
        SefEntry *entry = &x3_sefEffectEntryTable.effectEntries[effectEntryIndex];

        if (entry->owner != 0) {
            const TiNodeTable *nodeTable = entry->owner->motionPack.nodeTable;

            memset(entry->pointFlags, 0, sizeof(entry->pointFlags));
            if (nodeTable != 0 && nodeTable->count != 0) {
                for (pointIndex = 0; pointIndex < 0x33; pointIndex++) {
                    if (x3_sefActorMulLocalMatrix(entry->owner, pointIndex, (Matrix4 *)entry->matrices[pointIndex],
                                                  1) != 0 &&
                        x3_sefReadProbePoint(entry->owner, pointIndex, &entry->localPoints[pointIndex], 0) != 0 &&
                        x3_sefReadProbePoint(entry->owner, pointIndex, &entry->cameraPoints[pointIndex], 1) != 0) {
                        entry->pointFlags[pointIndex] = 1;
                        /* A point at the origin (x, y and z zero) is marked unusable through its w. */
                        if (entry->cameraPoints[pointIndex].x == 0.0f && entry->cameraPoints[pointIndex].y == 0.0f &&
                            entry->cameraPoints[pointIndex].z == 0.0f) {
                            entry->cameraPoints[pointIndex].w = 0.0f;
                        }
                    }
                }
            } else if ((x3_gSbStudioBlock[2] & 1) != 0) {
                const Vector4 *pattern = (effectEntryIndex & 1) ? x3_sefStudioPatternOdd : x3_sefStudioPatternEven;

                for (pointIndex = 0; pointIndex < 16; pointIndex++) {
                    memcpy(entry->matrices[pointIndex][3], &pattern[pointIndex], sizeof(Vector4));
                    entry->cameraPoints[pointIndex] = pattern[pointIndex];
                }
            }
        }
    }
}

/* Returns the effect entry of the actor key, scanning the table in order; null for key 0 or no match. */
SefEntry *x3_sefFindEntryById(const struct XenoActor *key) {
    SefEntryTableShort *effectTable;
    SefEntry *foundEntry;
    int i;

    if (key != 0) {
        effectTable = &x3_sefEffectEntryTable;
        for (i = 0; i < effectTable->effectEntryCount; i++) {
            foundEntry = &effectTable->effectEntries[i];
            if (foundEntry->owner == key) {
                return foundEntry;
            }
        }
    }
    return 0;
}

/* Returns the halfHeight scale of the entry of the actor id; 1.0 when no entry has that id. */
f32 x3_sefGetEntryScale(const struct XenoActor *id) {
    SefEntry *foundEntry;
    f32 scale;

    foundEntry = x3_sefFindEntryById(id);
    scale = 1.0f;
    if (foundEntry != 0) {
        scale = foundEntry->halfHeight;
    }
    return scale;
}

extern s32 x3_sefSetupPending;
void x3_sefSetSceneMode(s32 mode);

/* Runs the pending setup callback (message 0x1709) when one is pending, then sets scene mode 1. */
void x3_sefFlushPendingEffectSetup(void) {
    if (x3_sefSetupPending != 0) {
        /* JP: sefInitEffectCf(void)をymInitTypeEffect(YMINIT_CF_TYPE)に変えてください
         * EN: Change sefInitEffectCf(void) to ymInitTypeEffect(YMINIT_CF_TYPE). */
        x3_debugLogSourcePosition("seft.euc.c", 0x1709,
                                  "sefInitEffectCf(void)\244\362ymInitTypeEffect(YMINIT_CF_TYPE)"
                                  "\244\313\312\321\244\250\244\306\244\257\244\300\244\265\244\244");
    }
    x3_sefSetSceneMode(1);
}

extern s32 x3_sefTeardownPending;
void x3_sefResetEffectWorld(void);

/* Runs the pending teardown callback (message 0x1719) once when pending, then resets the effect world. */
void x3_sefFlushPendingEffectTeardown(void) {
    if (x3_sefTeardownPending != 0) {
        /* JP: sefDestroyEffectCf(void)をymDestroyEffect(void)に変えてください
         * EN: Change sefDestroyEffectCf(void) to ymDestroyEffect(void). */
        x3_debugLogSourcePosition("seft.euc.c", 0x1719,
                                  "sefDestroyEffectCf(void)\244\362ymDestroyEffect(void)"
                                  "\244\313\312\321\244\250\244\306\244\257\244\300\244\265\244\244");
        x3_sefTeardownPending = 0;
    }
    x3_sefResetEffectWorld();
}

const Matrix4 x3_vu0IdentityMatrix = {
    {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};

void x3_sefAdvanceStepCounter(void);
void x3_sdvExecAlters(void);
void x3_sefUpdateAllEffectGroups(void);

/* One effect step: clears the frame tallies, advances the step counter, runs the alters and sefUpdateAllEffectGroups,
 * then sums the tallies and clears the frame flags. */
void x3_sefRunEffectStep(void) {
    memset(x3_sefEffectTallies, 0, sizeof(SefEffectTally) * 45);
    x3_sefAdvanceStepCounter();
    x3_sdvExecAlters();
    x3_sefUpdateAllEffectGroups();
    x3_sefSumEffectTallies();
    x3_gSefLatchedRecordKeyWord = 0;
    x3_gSdvHitReceived = 0;
}

/* The slots of the render state's final packet callbacks that hold the effect draws. */
#define SEF_RENDER_HOOK_GLOW_PAGE 1   /* +0x20 */
#define SEF_RENDER_HOOK_DRAW_2D 4     /* +0x2C */
#define SEF_RENDER_HOOK_DRAW_3D 8     /* +0x3C */
#define SEF_RENDER_HOOK_FLAGGED_3D 16 /* +0x5C */

void x3_sefDrawGlowPageSprites(void);
void x3_sefDrawEffect2D(void);
void x3_sefDrawEffect3DFlagged(void);
extern void x3_pxyGlowPendingSet(void);

/* The render state calls its hooks with the frame packet, which the effect draws do not use. */
static void sefGlowPageHook(XglPacket *packet) {
    (void)packet;
    x3_sefDrawGlowPageSprites();
}

static void sefDraw2DHook(XglPacket *packet) {
    (void)packet;
    x3_sefDrawEffect2D();
}

static void sefDraw3DHook(XglPacket *packet) {
    (void)packet;
    x3_sefDrawEffect3DCallback();
}

static void sefDraw3DFlaggedHook(XglPacket *packet) {
    (void)packet;
    x3_sefDrawEffect3DFlagged();
}

/* Installs the effect draw callbacks in the render state. A pending 3D draw (sefGetDraw3DFlag or
 * sefGetDraw3DOverride) also calls pxyGlowPendingSet, and the flagged 3D callback is installed only when cameraSelect
 * is 1. */
void x3_sefInstallDrawCallbacks(void) {
    int cameraSelect;

    x3_gRenderStateBlock.finalPacketCallbacks[SEF_RENDER_HOOK_DRAW_2D] = sefDraw2DHook;
    x3_gRenderStateBlock.finalPacketCallbacks[SEF_RENDER_HOOK_GLOW_PAGE] = sefGlowPageHook;
    if (x3_sefGetDraw3DFlag() != 0 || x3_sefGetDraw3DOverride() != 0) {
        x3_pxyGlowPendingSet();
    }
    x3_gRenderStateBlock.finalPacketCallbacks[SEF_RENDER_HOOK_DRAW_3D] = sefDraw3DHook;
    cameraSelect = (int)((x3_gSbStudioBlock[2] >> 2) & 3);
    if (cameraSelect == 1) {
        x3_gRenderStateBlock.finalPacketCallbacks[SEF_RENDER_HOOK_FLAGGED_3D] = sefDraw3DFlaggedHook;
    }
}

/* Clears the four draw callbacks. */
void x3_sefResetDrawState(void) {
    x3_gRenderStateBlock.finalPacketCallbacks[SEF_RENDER_HOOK_FLAGGED_3D] = 0;
    x3_gRenderStateBlock.finalPacketCallbacks[SEF_RENDER_HOOK_DRAW_3D] = 0;
    x3_gRenderStateBlock.finalPacketCallbacks[SEF_RENDER_HOOK_GLOW_PAGE] = 0;
    x3_gRenderStateBlock.finalPacketCallbacks[SEF_RENDER_HOOK_DRAW_2D] = 0;
}

extern int x3_sefDrawEnabled;
s16 x3_sefGetDraw2DOverride(void);
void x3_sefGetCameraPos(Matrix4 *dest);
void x3_svDrawScene2D(void);

/*
 * PORT: values of the effects that a picture between two logic frames shows on their way (sefShowBegin).
 *
 * The first draw pass of each logic frame keeps the values as the logic frame left them, and the values that the
 * same record kept in the logic frame before become its start (x3_sefShowKeep). A picture puts the shown values in
 * before its draw passes and gives the logic frame's back after them, so the game's code only ever sees the logic
 * frame's values, and the picture at 1 is the original's. A record that a logic frame takes anew (a point, an effect
 * record, an emission, a transform, a trail) has no start and shows its place at once, and so does a value that
 * something wrote after the keep.
 */
static SefShowKept sefShowPoints[SEF_PT_POOL_COUNT];
static SefShowKept sefShowRecords[SEF_EFFECT_RECORD_POOL_COUNT];
/* The table the records were kept from: records moved to another block are other records. */
static SefEffectRecord *sefShowRecordTable;
static unsigned long long sefShowLogic = SEF_SHOW_NONE;
static int sefShowDepth;
static int sefShowPutDone;

/*
 * PORT: actor probe entries (x3_sefEffectEntryTable) and probe views (x3_sefCopyProbeView) between two logic frames.
 * Matched by actor owner rather than entry index so spawning/releasing effects never pairs two different actors.
 */
#define SEF_SHOW_ENTRY_COUNT 24
#define SEF_SHOW_PROBE_POINTS 51
#define SEF_SHOW_PROBE_CUT 24.0f
#define SEF_SHOW_PROBE_VIEW_COUNT 64
#define SEF_SHOW_PROBE_VIEW_CUT 8.0f

typedef struct SefShowEntrySnapshot {
    const struct XenoActor *owner;
    float matrices[SEF_SHOW_PROBE_POINTS][4][4];
    Vector4 cameraPoints[SEF_SHOW_PROBE_POINTS];
    Vector4 localPoints[SEF_SHOW_PROBE_POINTS];
    float move[SEF_SHOW_PROBE_POINTS];
    unsigned char valid[SEF_SHOW_PROBE_POINTS];
    unsigned char paired[SEF_SHOW_PROBE_POINTS];
    unsigned char putMask[SEF_SHOW_PROBE_POINTS];
    int beforeIndex;
    unsigned char put;
} SefShowEntrySnapshot;

typedef struct SefShowProbeView {
    const XenoActor *actor;
    int linked;
    Matrix4 matrix;
    float move;
    int beforeIndex;
    unsigned char paired;
} SefShowProbeView;

static SefShowEntrySnapshot sefShowEntryBanks[2][SEF_SHOW_ENTRY_COUNT];
static int sefShowEntryBankCount[2];
static unsigned long long sefShowEntryBankLogic[2] = {SEF_SHOW_NONE, SEF_SHOW_NONE};
static int sefShowEntryBank;

static SefShowProbeView sefShowProbeViewBanks[2][SEF_SHOW_PROBE_VIEW_COUNT];
static int sefShowProbeViewBankCount[2];
static unsigned long long sefShowProbeViewBankLogic[2] = {SEF_SHOW_NONE, SEF_SHOW_NONE};
static int sefShowProbeViewBank;

static float sefShowDistance3(const float a[4], const float b[4]) {
    float dx = a[0] - b[0];
    float dy = a[1] - b[1];
    float dz = a[2] - b[2];

    return zgs_console_sqrt(dx * dx + dy * dy + dz * dz);
}

static void sefShowForgetEntries(void) {
    sefShowEntryBankCount[0] = 0;
    sefShowEntryBankCount[1] = 0;
    sefShowEntryBankLogic[0] = SEF_SHOW_NONE;
    sefShowEntryBankLogic[1] = SEF_SHOW_NONE;
}

static void sefShowForgetProbeViews(void) {
    sefShowProbeViewBankCount[0] = 0;
    sefShowProbeViewBankCount[1] = 0;
    sefShowProbeViewBankLogic[0] = SEF_SHOW_NONE;
    sefShowProbeViewBankLogic[1] = SEF_SHOW_NONE;
}

static void sefShowEntriesKeep(unsigned long long logic) {
    const int prevBank = sefShowEntryBank;
    const int curBank = prevBank ^ 1;
    const int follows = sefShowEntryBankLogic[prevBank] != SEF_SHOW_NONE && sefShowEntryBankLogic[prevBank] + 1 == logic;
    int count = x3_sefEffectEntryTable.effectEntryCount;
    int i;
    int j;
    int p;

    if (count < 0) {
        count = 0;
    } else if (count > SEF_SHOW_ENTRY_COUNT) {
        count = SEF_SHOW_ENTRY_COUNT;
    }
    sefShowEntryBank = curBank;
    sefShowEntryBankLogic[curBank] = logic;
    sefShowEntryBankCount[curBank] = count;
    for (i = 0; i < count; i++) {
        const SefEntry *entry = &x3_sefEffectEntryTable.effectEntries[i];
        SefShowEntrySnapshot *cur = &sefShowEntryBanks[curBank][i];

        cur->owner = entry->owner;
        cur->beforeIndex = -1;
        cur->put = 0;
        memset(cur->putMask, 0, sizeof(cur->putMask));
        if (entry->owner == 0) {
            memset(cur->valid, 0, sizeof(cur->valid));
            memset(cur->paired, 0, sizeof(cur->paired));
            continue;
        }
        memcpy(cur->matrices, entry->matrices, sizeof(cur->matrices));
        memcpy(cur->cameraPoints, entry->cameraPoints, sizeof(cur->cameraPoints));
        memcpy(cur->localPoints, entry->localPoints, sizeof(cur->localPoints));
        for (p = 0; p < SEF_SHOW_PROBE_POINTS; p++) {
            cur->valid[p] = (unsigned char)(entry->pointFlags[p] & 1);
            cur->paired[p] = 0;
            cur->move[p] = 0.0f;
        }
        if (!follows) {
            continue;
        }
        for (j = 0; j < sefShowEntryBankCount[prevBank]; j++) {
            if (sefShowEntryBanks[prevBank][j].owner == entry->owner) {
                const SefShowEntrySnapshot *prev = &sefShowEntryBanks[prevBank][j];

                cur->beforeIndex = j;
                for (p = 0; p < SEF_SHOW_PROBE_POINTS; p++) {
                    if (prev->valid[p] && cur->valid[p]) {
                        float move = sefShowDistance3(prev->matrices[p][3], cur->matrices[p][3]);
                        const float last = prev->paired[p] ? prev->move[p] : 0.0f;

                        if (prev->cameraPoints[p].w != 0.0f && cur->cameraPoints[p].w != 0.0f) {
                            const float prevCam[4] = {prev->cameraPoints[p].x, prev->cameraPoints[p].y,
                                                      prev->cameraPoints[p].z, prev->cameraPoints[p].w};
                            const float curCam[4] = {cur->cameraPoints[p].x, cur->cameraPoints[p].y,
                                                     cur->cameraPoints[p].z, cur->cameraPoints[p].w};
                            const float camMove = sefShowDistance3(prevCam, curCam);

                            if (camMove > move) {
                                move = camMove;
                            }
                        }
                        if (move <= 2.0f * last + SEF_SHOW_PROBE_CUT) {
                            cur->paired[p] = 1;
                            cur->move[p] = move;
                        }
                    }
                }
                break;
            }
        }
    }
}

static void sefShowEntriesPut(unsigned long long logic, float r) {
    const int curBank = sefShowEntryBank;
    const int prevBank = curBank ^ 1;
    int count;
    int i;
    int p;

    if (!(r < 1.0f) || sefShowEntryBankLogic[curBank] != logic) {
        return;
    }
    count = x3_sefEffectEntryTable.effectEntryCount;
    if (count > sefShowEntryBankCount[curBank]) {
        count = sefShowEntryBankCount[curBank];
    }
    for (i = 0; i < count; i++) {
        SefEntry *entry = &x3_sefEffectEntryTable.effectEntries[i];
        SefShowEntrySnapshot *cur = &sefShowEntryBanks[curBank][i];
        const SefShowEntrySnapshot *prev;

        cur->put = 0;
        if (entry->owner == 0 || entry->owner != cur->owner || cur->beforeIndex < 0) {
            continue;
        }
        prev = &sefShowEntryBanks[prevBank][cur->beforeIndex];
        for (p = 0; p < SEF_SHOW_PROBE_POINTS; p++) {
            unsigned char mask = 0;

            if (!cur->paired[p]) {
                cur->putMask[p] = 0;
                continue;
            }
            if (memcmp(entry->matrices[p], cur->matrices[p], sizeof(Matrix4)) == 0 &&
                memcmp(prev->matrices[p], cur->matrices[p], sizeof(Matrix4)) != 0) {
                x3_XenoActorStepMatrixAt(entry->matrices[p], prev->matrices[p], cur->matrices[p], r);
                mask |= 1;
            }
            if (prev->cameraPoints[p].w != 0.0f && cur->cameraPoints[p].w != 0.0f &&
                memcmp(&entry->cameraPoints[p], &cur->cameraPoints[p], sizeof(Vector4)) == 0 &&
                memcmp(&prev->cameraPoints[p], &cur->cameraPoints[p], sizeof(float) * 3) != 0) {
                entry->cameraPoints[p].x =
                    prev->cameraPoints[p].x + (cur->cameraPoints[p].x - prev->cameraPoints[p].x) * r;
                entry->cameraPoints[p].y =
                    prev->cameraPoints[p].y + (cur->cameraPoints[p].y - prev->cameraPoints[p].y) * r;
                entry->cameraPoints[p].z =
                    prev->cameraPoints[p].z + (cur->cameraPoints[p].z - prev->cameraPoints[p].z) * r;
                entry->cameraPoints[p].w = cur->cameraPoints[p].w;
                mask |= 2;
            }
            if (memcmp(&entry->localPoints[p], &cur->localPoints[p], sizeof(Vector4)) == 0 &&
                memcmp(&prev->localPoints[p], &cur->localPoints[p], sizeof(float) * 3) != 0) {
                entry->localPoints[p].x =
                    prev->localPoints[p].x + (cur->localPoints[p].x - prev->localPoints[p].x) * r;
                entry->localPoints[p].y =
                    prev->localPoints[p].y + (cur->localPoints[p].y - prev->localPoints[p].y) * r;
                entry->localPoints[p].z =
                    prev->localPoints[p].z + (cur->localPoints[p].z - prev->localPoints[p].z) * r;
                entry->localPoints[p].w = cur->localPoints[p].w;
                mask |= 4;
            }
            cur->putMask[p] = mask;
            if (mask != 0) {
                cur->put = 1;
            }
        }
    }
}

static void sefShowEntriesTake(void) {
    const int curBank = sefShowEntryBank;
    int count = x3_sefEffectEntryTable.effectEntryCount;
    int i;
    int p;

    if (count > sefShowEntryBankCount[curBank]) {
        count = sefShowEntryBankCount[curBank];
    }
    for (i = 0; i < count; i++) {
        SefEntry *entry = &x3_sefEffectEntryTable.effectEntries[i];
        SefShowEntrySnapshot *cur = &sefShowEntryBanks[curBank][i];

        if (!cur->put) {
            continue;
        }
        cur->put = 0;
        if (entry->owner != cur->owner) {
            memset(cur->putMask, 0, sizeof(cur->putMask));
            continue;
        }
        for (p = 0; p < SEF_SHOW_PROBE_POINTS; p++) {
            const unsigned char mask = cur->putMask[p];

            if (mask == 0) {
                continue;
            }
            cur->putMask[p] = 0;
            if (mask & 1) {
                memcpy(entry->matrices[p], cur->matrices[p], sizeof(Matrix4));
            }
            if (mask & 2) {
                entry->cameraPoints[p] = cur->cameraPoints[p];
            }
            if (mask & 4) {
                entry->localPoints[p] = cur->localPoints[p];
            }
        }
    }
}

static void sefShowProbeViewCollect(const XenoActor *actor, int curBank, int prevBank, int follows) {
    int linked;
    const Matrix4 *view;
    SefShowProbeView *slot;
    int i;

    if (actor == 0) {
        return;
    }
    linked = (x3_sefCameraSelectIsLinked() != 0 && actor->jointMatrices != 0) ? 1 : 0;
    view = linked ? (const Matrix4 *)actor->jointMatrices[1].m : (const Matrix4 *)actor->localMatrix;
    for (i = 0; i < sefShowProbeViewBankCount[curBank]; i++) {
        if (sefShowProbeViewBanks[curBank][i].actor == actor && sefShowProbeViewBanks[curBank][i].linked == linked) {
            return;
        }
    }
    if (sefShowProbeViewBankCount[curBank] >= SEF_SHOW_PROBE_VIEW_COUNT) {
        return;
    }
    slot = &sefShowProbeViewBanks[curBank][sefShowProbeViewBankCount[curBank]++];
    slot->actor = actor;
    slot->linked = linked;
    memcpy(slot->matrix, view, sizeof(Matrix4));
    slot->beforeIndex = -1;
    slot->paired = 0;
    slot->move = 0.0f;
    if (!follows) {
        return;
    }
    for (i = 0; i < sefShowProbeViewBankCount[prevBank]; i++) {
        const SefShowProbeView *prev = &sefShowProbeViewBanks[prevBank][i];

        if (prev->actor == actor && prev->linked == linked) {
            const float move = sefShowDistance3(prev->matrix[3], slot->matrix[3]);
            const float last = prev->paired ? prev->move : 0.0f;

            if (move <= 2.0f * last + SEF_SHOW_PROBE_VIEW_CUT) {
                slot->beforeIndex = i;
                slot->paired = 1;
                slot->move = move;
            }
            break;
        }
    }
}

static void sefShowProbeViewsKeep(unsigned long long logic, int recordCount) {
    const int prevBank = sefShowProbeViewBank;
    const int curBank = prevBank ^ 1;
    const int follows =
        sefShowProbeViewBankLogic[prevBank] != SEF_SHOW_NONE && sefShowProbeViewBankLogic[prevBank] + 1 == logic;
    int entryCount = x3_sefEffectEntryTable.effectEntryCount;
    int i;
    int a;

    if (entryCount < 0) {
        entryCount = 0;
    } else if (entryCount > SEF_SHOW_ENTRY_COUNT) {
        entryCount = SEF_SHOW_ENTRY_COUNT;
    }
    sefShowProbeViewBank = curBank;
    sefShowProbeViewBankLogic[curBank] = logic;
    sefShowProbeViewBankCount[curBank] = 0;
    for (i = 0; i < recordCount; i++) {
        if (x3_sefEffectRecords[i].inUse == 0) {
            continue;
        }
        for (a = 0; a < 6; a++) {
            sefShowProbeViewCollect(x3_sefEffectRecords[i].actors[a], curBank, prevBank, follows);
        }
    }
    for (i = 0; i < entryCount; i++) {
        sefShowProbeViewCollect(x3_sefEffectEntryTable.effectEntries[i].owner, curBank, prevBank, follows);
    }
}

static int sefShowCopyProbeView(Matrix4 *destination, const XenoActor *source, const Matrix4 *view, int linked) {
    const int curBank = sefShowProbeViewBank;
    const int prevBank = curBank ^ 1;
    const int count = sefShowProbeViewBankCount[curBank];
    float r;
    int i;

    if (!sefShowPutDone || sefShowProbeViewBankLogic[curBank] != sefShowLogic) {
        return 0;
    }
    r = x3_StepShown;
    if (!(r < 1.0f)) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        const SefShowProbeView *cur = &sefShowProbeViewBanks[curBank][i];

        if (cur->actor == source && cur->linked == linked) {
            if (cur->paired && cur->beforeIndex >= 0 && memcmp(cur->matrix, view, sizeof(Matrix4)) == 0) {
                const SefShowProbeView *prev = &sefShowProbeViewBanks[prevBank][cur->beforeIndex];

                if (memcmp(prev->matrix, cur->matrix, sizeof(Matrix4)) != 0) {
                    x3_XenoActorStepMatrixAt(*destination, prev->matrix, cur->matrix, r);
                    return 1;
                }
            }
            return 0;
        }
    }
    return 0;
}

/* Bitwise equality: a value counts as untouched only when it holds the very value written. */
static int sefShowSame(float a, float b) {
    u32 bitsA;
    u32 bitsB;

    memcpy(&bitsA, &a, sizeof(bitsA));
    memcpy(&bitsB, &b, sizeof(bitsB));
    return bitsA == bitsB;
}

void x3_sefShowKeep(SefShowKept *kept, float *const *values, int count, unsigned long long logic) {
    int i;

    kept->paired = kept->logic != SEF_SHOW_NONE && kept->logic + 1 == logic;
    for (i = 0; i < count; i++) {
        kept->start[i] = kept->end[i];
        kept->end[i] = *values[i];
    }
    kept->logic = logic;
    kept->put = 0;
}

void x3_sefShowPut(SefShowKept *kept, float *const *values, int count, float r) {
    int i;

    kept->put = 0;
    if (!kept->paired || !(r < 1.0f)) {
        return;
    }
    for (i = 0; i < count; i++) {
        if (!sefShowSame(*values[i], kept->end[i]) || sefShowSame(kept->start[i], kept->end[i])) {
            continue;
        }
        kept->shown[i] = kept->start[i] + (kept->end[i] - kept->start[i]) * r;
        *values[i] = kept->shown[i];
        kept->put |= (unsigned short)(1u << i);
    }
}

void x3_sefShowTake(SefShowKept *kept, float *const *values, int count) {
    int i;

    for (i = 0; i < count && kept->put != 0; i++) {
        if ((kept->put & (1u << i)) && sefShowSame(*values[i], kept->shown[i])) {
            *values[i] = kept->end[i];
        }
    }
    kept->put = 0;
}

void x3_sefShowForget(SefShowKept *kept) {
    kept->logic = SEF_SHOW_NONE;
    kept->paired = 0;
    kept->put = 0;
}

int x3_sefShowDiffers(const SefShowKept *kept, int count, float r, float *place) {
    float distance = 0.0f;
    int differs = 0;
    int i;

    for (i = 0; i < count; i++) {
        float value = kept->end[i];

        if (kept->paired && r < 1.0f && !sefShowSame(kept->start[i], kept->end[i])) {
            value = kept->start[i] + (kept->end[i] - kept->start[i]) * r;
        }
        if (!sefShowSame(value, kept->end[i])) {
            differs = 1;
            if (i < 3) {
                distance += (value - kept->end[i]) * (value - kept->end[i]);
            }
        }
    }
    *place = zgs_console_sqrt(distance);
    return differs;
}

/* The values of a point that move: its place, its scale, the sampled value of its part and the place of its matrix. */
static void sefShowPointValues(SefPoint *point, float *values[SEF_SHOW_VALUES_MAX]) {
    int component;

    for (component = 0; component < 3; component++) {
        values[component] = &(&point->position.x)[component];
        values[3 + component] = &(&point->scale.x)[component];
        values[6 + component] = &(&point->partValue.x)[component];
        values[9 + component] = &point->matrix[3][component];
    }
}

#define SEF_SHOW_POINT_VALUES 12

/* The values of an effect record that move: its place and its scale. */
static void sefShowRecordValues(SefEffectRecord *record, float *values[SEF_SHOW_VALUES_MAX]) {
    int component;

    for (component = 0; component < 3; component++) {
        values[component] = &(&record->position.x)[component];
        values[3 + component] = &(&record->scale.x)[component];
    }
}

#define SEF_SHOW_RECORD_VALUES 6

static int sefShowRecordCount(void) {
    return x3_sefEffectRecordCount < SEF_EFFECT_RECORD_POOL_COUNT ? x3_sefEffectRecordCount
                                                                  : SEF_EFFECT_RECORD_POOL_COUNT;
}

/* A point that the allocator hands out anew. */
static void sefShowForgetPoint(int handle) {
    if (handle >= 0 && handle < SEF_PT_POOL_COUNT) {
        x3_sefShowForget(&sefShowPoints[handle]);
    }
}

/* An effect record that is taken anew or released. */
static void sefShowForgetRecord(int index) {
    if (index >= 0 && index < SEF_EFFECT_RECORD_POOL_COUNT) {
        x3_sefShowForget(&sefShowRecords[index]);
    }
}

/* Keeps the values of the logic frame that the picture belongs to, once per logic frame. */
static void sefShowKeepAll(unsigned long long logic) {
    float *values[SEF_SHOW_VALUES_MAX];
    int count = sefShowRecordCount();
    int i;

    if (sefShowRecordTable != x3_sefEffectRecords) {
        sefShowRecordTable = x3_sefEffectRecords;
        for (i = 0; i < SEF_EFFECT_RECORD_POOL_COUNT; i++) {
            x3_sefShowForget(&sefShowRecords[i]);
        }
        sefShowForgetEntries();
        sefShowForgetProbeViews();
    }
    for (i = 0; i < SEF_PT_POOL_COUNT; i++) {
        sefShowPointValues(&x3_sefPtAllocatorState->points[i], values);
        x3_sefShowKeep(&sefShowPoints[i], values, SEF_SHOW_POINT_VALUES, logic);
    }
    for (i = 0; i < count; i++) {
        if (x3_sefEffectRecords[i].inUse == 0) {
            x3_sefShowForget(&sefShowRecords[i]);
            continue;
        }
        sefShowRecordValues(&x3_sefEffectRecords[i], values);
        x3_sefShowKeep(&sefShowRecords[i], values, SEF_SHOW_RECORD_VALUES, logic);
    }
    sefShowEntriesKeep(logic);
    sefShowProbeViewsKeep(logic, count);
    x3_sefGroupShowKeep(logic);
    x3_sdvShowKeep(logic);
}

/* Before a draw pass of the effects: the values of the picture. Draw passes may nest; the outer one does it. */
static void sefShowBegin(void) {
    float *values[SEF_SHOW_VALUES_MAX];
    unsigned long long logic;
    int count;
    float r;
    int i;

    if (sefShowDepth++ != 0 || !zstep_active()) {
        return;
    }
    logic = x3_xglStepPictureLogicFrame();
    if (logic != sefShowLogic) {
        sefShowLogic = logic;
        sefShowKeepAll(logic);
    }
    r = x3_StepShown;
    if (!(r < 1.0f)) {
        return;
    }
    sefShowPutDone = 1;
    count = sefShowRecordCount();
    for (i = 0; i < SEF_PT_POOL_COUNT; i++) {
        if (sefShowPoints[i].paired && sefShowPoints[i].logic == logic) {
            sefShowPointValues(&x3_sefPtAllocatorState->points[i], values);
            x3_sefShowPut(&sefShowPoints[i], values, SEF_SHOW_POINT_VALUES, r);
        }
    }
    for (i = 0; i < count; i++) {
        if (sefShowRecords[i].paired && sefShowRecords[i].logic == logic) {
            sefShowRecordValues(&x3_sefEffectRecords[i], values);
            x3_sefShowPut(&sefShowRecords[i], values, SEF_SHOW_RECORD_VALUES, r);
        }
    }
    sefShowEntriesPut(logic, r);
    x3_sefGroupShowPut(r);
    x3_sdvShowPut(r);
}

/* After a draw pass of the effects: the logic frame's values back. */
static void sefShowEnd(void) {
    float *values[SEF_SHOW_VALUES_MAX];
    int count;
    int i;

    if (--sefShowDepth != 0 || !sefShowPutDone) {
        return;
    }
    sefShowPutDone = 0;
    count = sefShowRecordCount();
    for (i = 0; i < SEF_PT_POOL_COUNT; i++) {
        if (sefShowPoints[i].put != 0) {
            sefShowPointValues(&x3_sefPtAllocatorState->points[i], values);
            x3_sefShowTake(&sefShowPoints[i], values, SEF_SHOW_POINT_VALUES);
        }
    }
    for (i = 0; i < count; i++) {
        if (sefShowRecords[i].put != 0) {
            sefShowRecordValues(&x3_sefEffectRecords[i], values);
            x3_sefShowTake(&sefShowRecords[i], values, SEF_SHOW_RECORD_VALUES);
        }
    }
    sefShowEntriesTake();
    x3_sefGroupShowTake();
    x3_sdvShowTake();
}

static unsigned int sefStepChecks;

static void sefShowAuditMatrix(const float from[4][4], const float to[4][4], int id, unsigned long long logic,
                               float reached) {
    Matrix4 shown;
    float place;
    float turn = 0.0f;
    int row;
    int col;

    x3_XenoActorStepMatrixAt(shown, from, to, reached >= 1.0f ? 1.0f : reached);
    for (row = 0; row < 3; row++) {
        for (col = 0; col < 3; col++) {
            const float d = fabsf(shown[row][col] - to[row][col]);

            if (d > turn) {
                turn = d;
            }
        }
    }
    place = sefShowDistance3(shown[3], to[3]);
    if (fabsf(reached - 1.0f) > 1.0e-4f || place > 1.0e-3f || turn > 1.0e-4f) {
        x3_step_pose_mismatch(X3_STEP_POSE_EFFECT, id, logic, reached, place, turn);
    }
    x3_step_pose_count(X3_STEP_POSE_EFFECT, ++sefStepChecks);
}

void x3_sefStepAudit(unsigned long long logic, float reached) {
    int count = sefShowRecordCount();
    float place;
    int i;
    int p;

    for (i = 0; i < SEF_PT_POOL_COUNT; i++) {
        if (sefShowPoints[i].paired && sefShowPoints[i].logic + 1 == logic) {
            if (x3_sefShowDiffers(&sefShowPoints[i], SEF_SHOW_POINT_VALUES, reached, &place)) {
                x3_step_pose_mismatch(X3_STEP_POSE_EFFECT, i, logic, reached, place, 0.0f);
            }
            x3_step_pose_count(X3_STEP_POSE_EFFECT, ++sefStepChecks);
        }
    }
    for (i = 0; i < count; i++) {
        if (sefShowRecords[i].paired && sefShowRecords[i].logic + 1 == logic) {
            if (x3_sefShowDiffers(&sefShowRecords[i], SEF_SHOW_RECORD_VALUES, reached, &place)) {
                x3_step_pose_mismatch(X3_STEP_POSE_EFFECT, SEF_PT_POOL_COUNT + i, logic, reached, place, 0.0f);
            }
            x3_step_pose_count(X3_STEP_POSE_EFFECT, ++sefStepChecks);
        }
    }
    if (sefShowEntryBankLogic[sefShowEntryBank] != SEF_SHOW_NONE &&
        sefShowEntryBankLogic[sefShowEntryBank] + 1 == logic) {
        const int curBank = sefShowEntryBank;
        const int prevBank = curBank ^ 1;

        for (i = 0; i < sefShowEntryBankCount[curBank]; i++) {
            const SefShowEntrySnapshot *cur = &sefShowEntryBanks[curBank][i];

            if (cur->beforeIndex < 0) {
                continue;
            }
            for (p = 0; p < SEF_SHOW_PROBE_POINTS; p++) {
                if (cur->paired[p]) {
                    sefShowAuditMatrix(sefShowEntryBanks[prevBank][cur->beforeIndex].matrices[p], cur->matrices[p],
                                       0x40000 + i * SEF_SHOW_PROBE_POINTS + p, logic, reached);
                }
            }
        }
    }
    if (sefShowProbeViewBankLogic[sefShowProbeViewBank] != SEF_SHOW_NONE &&
        sefShowProbeViewBankLogic[sefShowProbeViewBank] + 1 == logic) {
        const int curBank = sefShowProbeViewBank;
        const int prevBank = curBank ^ 1;

        for (i = 0; i < sefShowProbeViewBankCount[curBank]; i++) {
            const SefShowProbeView *cur = &sefShowProbeViewBanks[curBank][i];

            if (cur->paired && cur->beforeIndex >= 0) {
                sefShowAuditMatrix(sefShowProbeViewBanks[prevBank][cur->beforeIndex].matrix, cur->matrix, 0x50000 + i,
                                   logic, reached);
            }
        }
    }
    x3_sefGroupShowAudit(logic, reached);
    x3_sdvShowAudit(logic, reached);
}

/* Draws the 2D effect scene when drawing is enabled and a 2D draw is requested. */
void x3_sefDrawEffect2D(void) {
    if (x3_sefDrawEnabled != 0) {
        if (x3_sefGetDraw2DFlag() != 0 || x3_sefGetDraw2DOverride() != 0) {
            /* PORT: the values of the picture for the draw (sefShowBegin). */
            sefShowBegin();
            x3_sefGetCameraPos(x3_sefCameraMatrix);
            x3_svDrawScene2D();
            sefShowEnd();
        }
    }
}

void x3_svDrawSceneEffects(void);

/* Draws the sprites of the lines with mode flag 0x4000 into the work page of the glow pass (svDrawSceneEffects) when
 * drawing is enabled and a 3D draw is requested. Despite the 3D in the name no model is drawn. */
void x3_sefDrawGlowPageSprites(void) {
    if (x3_sefDrawEnabled != 0) {
        if (x3_sefGetDraw3DFlag() != 0 || x3_sefGetDraw3DOverride() != 0) {
            /* PORT: the values of the picture for the draw (sefShowBegin). */
            sefShowBegin();
            x3_sefGetCameraPos(x3_sefCameraMatrix);
            x3_svDrawSceneEffects();
            sefShowEnd();
        }
    }
}

void x3_svDrawEffectRecords3D(void);

/* Draws the 3D effect records; flags 0x40000400 of the game loop runtime reset the draw state instead. */
void x3_sefDrawEffectRecords3D(void) {
    if (x3_gGameLoopRuntimeStorage.loopFlags & 0x40000400) {
        x3_sefResetDrawState();
        return;
    }
    if (x3_sefDrawEnabled != 0) {
        /* PORT: the values of the picture for the draw (sefShowBegin). */
        sefShowBegin();
        x3_sefGetCameraPos(x3_sefCameraMatrix);
        x3_svDrawEffectRecords3D();
        sefShowEnd();
    }
}

s32 x3_sefGetDrawEnabledFlag(void);

/* Draws the screen-space sprites of the lines of item kind 8 (svDrawSceneSprites) when drawing is enabled and
 * sefGetDrawEnabledFlag is set. */
void x3_sefDrawEffect3D(void) {
    extern s32 x3_sefGetDrawEnabledFlag();
    if ((x3_sefDrawEnabled != 0) && (x3_sefGetDrawEnabledFlag() != 0)) {
        /* PORT: the values of the picture for the draw (sefShowBegin). */
        sefShowBegin();
        x3_svDrawSceneSprites();
        sefShowEnd();
    }
}

/* Callback of the 3D draw slot: draws the screen-space sprites (sefDrawEffect3D). */
void x3_sefDrawEffect3DCallback(void) {
    x3_sefDrawEffect3D();
}

extern s32 x3_sefDraw3DForced;

/* Callback of the flagged 3D draw slot: one sefDrawEffect3D call with sefDraw3DForced set. */
void x3_sefDrawEffect3DFlagged(void) {
    x3_sefDraw3DForced = 1;
    x3_sefDrawEffect3D();
    x3_sefDraw3DForced = 0;
}

/* Creates a scheduler record for a positive request key: the key is copied into the request block, scScriptLookup gives
 * the slot range it needs, and the new record gets flags 0x140, loses SEF_NEW_RECORD_FLAG and gains 0x800000 when
 * sefScriptKind is 0x3D. Returns the record, or null when nothing was created. */
SefEffectRecord *x3_sefCreateScheduledRequest(const SefLinkedContext *requestKey) {
    s32 count;
    ScScript *script;
    int recordIndex;
    SefEffectRecord *record = 0;

    if (requestKey->effectKey > 0) {
        SefCopyRequestHead(&x3_sefRequestKeyBlock, requestKey);
    }
    if (requestKey->effectKey <= 0) {
        return 0;
    }
    script = x3_scScriptLookup(x3_sefRequestKeyBlock.effectKey, &count, 0, 0);
    if (script == 0) {
        return 0;
    }
    /* The slot table sits count halfwords after the start of the script. */
    recordIndex = x3_sefCreateScheduler((unsigned short *)((unsigned char *)script + count * 2), &x3_sefRequestKeyBlock,
                                        0, script, -1);
    if (recordIndex >= 0) {
        record = &x3_sefEffectRecords[recordIndex];
        record->flags |= 0x140;
        record->flags &= ~SEF_NEW_RECORD_FLAG;
        if (x3_sefScriptKind == 0x3D) {
            record->flags |= 0x800000;
        }
    }
    return record;
}

#define SefTrackKey16 SefTrackKey16_sef_132
/* Row-major 4x4 float matrix. */
#define SEF_TABLE_RECORD_SIZE 0xA70

SefEffectRecord *x3_sefGetScheduler(void);

/* One 0x40-byte slot of the table at gSefDirectionSlots (0x24 slots). activeScale at +0x3C is the in-use value: 0 marks
 * a free slot. */
typedef struct SefEffectTableSlot {
    unsigned char unmodeled_00[0x3C];
    f32 activeScale; /* +0x3C */
} SefEffectTableSlot;

extern SefEffectTableSlot x3_gSefDirectionSlots[36];

/* Clears the whole 0x900-byte slot table. */
void x3_sefClearEntryTable(void) {
    memset(x3_gSefDirectionSlots, 0, sizeof(x3_gSefDirectionSlots));
}

/* Claims the first free slot (activeScale 0 becomes 1.0) and returns its index, or -1 when all 36 slots are in use. */
s8 x3_sefClaimTableSlot(void) {
    s32 index;

    for (index = 0; index < 36; index++) {
        if (x3_gSefDirectionSlots[index].activeScale == 0.0f) {
            x3_gSefDirectionSlots[index].activeScale = 1.0f;
            return index;
        }
    }
    return -1;
}

/* Clears the 0x40-byte slot slotNumber of the slot table; slot numbers from 36 up are ignored. */
void x3_sefClearEntryTableSlot(s8 slotNumber) {
    s8 signedSlotNumber;
    u32 unsignedSlotNumber;

    signedSlotNumber = slotNumber;
    unsignedSlotNumber = signedSlotNumber & 0xFF;
    if (unsignedSlotNumber < 0x24U) {
        memset(&x3_gSefDirectionSlots[signedSlotNumber], 0, sizeof(x3_gSefDirectionSlots[0]));
    }
}

/* Packs an effect handle: class 3 is the id with 0x30000000 set; other classes pack class, id and tag. */
s32 x3_sefMakeEffectHandle(s32 handleClass, s32 handleId, s32 handleTag) {
    if (handleClass == 3) {
        return handleId | 0x30000000;
    }
    return (handleClass << 0x1C) | (handleId << 0xC) | handleTag;
}

/* Returns the linked context stored in the request key block. */
SefLinkedContext *x3_sefGetRequestKeys(void) {
    return &x3_sefRequestKeyBlock;
}

/* Returns point allocatorIndex of the point pool, or null when the index is out of range. */
SefPoint *x3_sevGetPtAllocator2(int allocatorIndex) {
    if (allocatorIndex < 0 || allocatorIndex >= x3_sefPtAllocCount) {
        return 0;
    }
    return &x3_sefPtAllocatorState->points[allocatorIndex];
}

/* Returns effect slot effectIndex, or null when the index is out of range. */
SefEffectSlot *x3_sefGetEffectSlot(int effectIndex) {
    if ((effectIndex >= 0) && (effectIndex < x3_sefEffectSlotCount)) {
        return &x3_sefEffectSlots[effectIndex];
    }
    return 0;
}

/* Returns line-data record effectEntryIndex, or null for a negative index. */
SefLineData *x3_sefGetLineAdr(int lineIndex) {
    if (lineIndex < 0) {
        return 0;
    }
    return &x3_sefLineDataRecords[lineIndex];
}

/* Returns the table slot at index (a byte below 0x24) when its activeScale is set, else null. */
void *x3_sefGetActiveTableSlot(int index) {
    s8 slotNumber;
    u32 unsignedSlotNumber;
    SefEffectTableSlot *slot;

    slotNumber = index;
    unsignedSlotNumber = slotNumber & 0xFF;
    if (unsignedSlotNumber < 0x24U) {
        if (x3_gSefDirectionSlots[slotNumber].activeScale != 0.0f) {
            slot = &x3_gSefDirectionSlots[slotNumber];
            return slot;
        }
    }
    return 0;
}

/* Clears the 0x438-byte effect tally array. */
void x3_sefClearEffectTallies(void) {
    memset(x3_sefEffectTallies, 0, sizeof(x3_sefEffectTallies));
}

/* Returns the base of the effect record table. */
SefEffectRecord *x3_sefGetScheduler(void) {
    return x3_sefEffectRecords;
}

/* Returns the record most recently stored by sefDestroyRecordEffects (the current record). */
SefEffectRecord *x3_sefGetNowScheduler(void) {
    return x3_sefCurrentEffectRecord;
}

/* Returns point allocatorIndex of the point pool as the parent, or null for a negative index. */
SefPoint *x3_sefGetParentLine(int checkedIndex, int allocatorIndex) {
    SefPoint *parentPoint;

    if (checkedIndex >= 0 && allocatorIndex >= 0) {
        parentPoint = 0;
        if (allocatorIndex < x3_sefPtAllocCount) {
            parentPoint = &x3_sefPtAllocatorState->points[allocatorIndex];
        }
        return parentPoint;
    }
    return 0;
}

#undef SefTrackKey16

/* Sets the slot direction matrix so that sefDefaultAxis points along direction. */
void x3_sefSetSlotDirectionDefaultAxis(f32 (*directionMatrix)[4][4], Vector4 *direction) {
    x3_sefSetSlotDirection((Matrix4 *)directionMatrix, direction, &x3_sefDefaultAxis[0]);
}

/* Writes into directionMatrix the rotation from sefDefaultAxis to the normalized direction (quaternionFromToRotation)
 * and returns 1; a zero direction leaves the matrix alone and returns 0. */
int x3_sefSetSlotDirectionFromVector(Matrix4 *directionMatrix, const Vector4 *direction) {
    Vector4 normalized;
    int isZeroDirection;

    /* The x, y and z words are tested as bits, so a negative zero counts as not zero. */
    isZeroDirection =
        (zgs_vec_float_bits(direction->x) | zgs_vec_float_bits(direction->y) | zgs_vec_float_bits(direction->z)) == 0;
    if (isZeroDirection == 0) {
        AlignedVector4 axis = x3_sefDefaultAxis[0];
        AlignedVector4 to;

        x3_MMathNormalizeVector2(&normalized, direction);
        to = normalized;
        x3_quaternionFromToRotation((AlignedVector4 *)(*directionMatrix)[0], &axis, &to);
        return 1;
    }
    return 0;
}

/* Sets the slot direction matrix from sefDefaultAxis to the difference minuend - subtrahend. */
void x3_sefSetSlotDirectionBetweenDefaultAxis(void *slotMatrix, Vector4 *minuend, Vector4 *subtrahend) {
    x3_sefSetSlotDirectionBetween(slotMatrix, minuend, subtrahend, &x3_sefDefaultAxis[0]);
}

void x3_sefMemFillWords(void *dest, int value, int size);
float x3_sefNoiseNext(void);
float x3_sefRandf(void);

/* The pools the .sdata pointers address: effect records, effect slots, line data and the part ring with its entries. */
SefEffectRecord x3_gSefEffectRecordPool[SEF_EFFECT_RECORD_POOL_COUNT];
SefEffectSlot x3_sefEffectSlots[SEF_EFFECT_SLOT_POOL_COUNT];
/* The markers a slot without a script holds in place of its events. */
const SefScriptEvent x3_sefSlotScriptMarkers[3];
SefLineData x3_sefLineDataPool[SEF_LINE_DATA_POOL_COUNT];
SefPointPool x3_sefPointPool;
short x3_sefPtFreeSlots[1104];
AlignedVector4 x3_gSefCurrentPartPosition;
/* The draw flags the getters return are fields of the last tally. */
SefEffectTally x3_sefEffectTallies[45];
AlignedVector4 x3_gSefSavedPosA;
AlignedVector4 x3_gSefSavedPosB;
AlignedVector4 x3_gSefSavedSecondaryPosA;
AlignedVector4 x3_gSefSavedSecondaryPosB;

/* The arc tangent of n / 1024, n = 0..1024 (the original read it through the uncached mirror of the memory). */
float x3_gSrsAtanTable[1025] = {
    0.0f,      0.000977f, 0.001953f, 0.00293f,  0.003906f, 0.004883f, 0.005859f, 0.006836f, 0.007812f, 0.008789f,
    0.009765f, 0.010742f, 0.011718f, 0.012695f, 0.013671f, 0.014647f, 0.015624f, 0.0166f,   0.017576f, 0.018553f,
    0.019529f, 0.020505f, 0.021481f, 0.022457f, 0.023433f, 0.024409f, 0.025385f, 0.026361f, 0.027337f, 0.028313f,
    0.029288f, 0.030264f, 0.03124f,  0.032215f, 0.033191f, 0.034166f, 0.035142f, 0.036117f, 0.037092f, 0.038068f,
    0.039043f, 0.040018f, 0.040993f, 0.041968f, 0.042942f, 0.043917f, 0.044892f, 0.045866f, 0.046841f, 0.047815f,
    0.048789f, 0.049764f, 0.050738f, 0.051712f, 0.052686f, 0.053659f, 0.054633f, 0.055607f, 0.05658f,  0.057554f,
    0.058527f, 0.0595f,   0.060473f, 0.061446f, 0.062419f, 0.063392f, 0.064364f, 0.065337f, 0.066309f, 0.067281f,
    0.068253f, 0.069225f, 0.070197f, 0.071169f, 0.07214f,  0.073112f, 0.074083f, 0.075054f, 0.076025f, 0.076996f,
    0.077967f, 0.078937f, 0.079908f, 0.080878f, 0.081848f, 0.082818f, 0.083788f, 0.084757f, 0.085727f, 0.086696f,
    0.087665f, 0.088634f, 0.089603f, 0.090572f, 0.09154f,  0.092509f, 0.093477f, 0.094445f, 0.095413f, 0.09638f,
    0.097348f, 0.098315f, 0.099282f, 0.100249f, 0.101215f, 0.102182f, 0.103148f, 0.104114f, 0.10508f,  0.106046f,
    0.107012f, 0.107977f, 0.108942f, 0.109907f, 0.110872f, 0.111836f, 0.1128f,   0.113764f, 0.114728f, 0.115692f,
    0.116655f, 0.117619f, 0.118582f, 0.119544f, 0.120507f, 0.121469f, 0.122431f, 0.123393f, 0.124355f, 0.125316f,
    0.126278f, 0.127239f, 0.128199f, 0.12916f,  0.13012f,  0.13108f,  0.13204f,  0.132999f, 0.133959f, 0.134918f,
    0.135876f, 0.136835f, 0.137793f, 0.138751f, 0.139709f, 0.140666f, 0.141624f, 0.142581f, 0.143537f, 0.144494f,
    0.14545f,  0.146406f, 0.147361f, 0.148317f, 0.149272f, 0.150227f, 0.151181f, 0.152136f, 0.15309f,  0.154043f,
    0.154997f, 0.15595f,  0.156903f, 0.157855f, 0.158808f, 0.15976f,  0.160711f, 0.161663f, 0.162614f, 0.163565f,
    0.164515f, 0.165465f, 0.166415f, 0.167365f, 0.168314f, 0.169263f, 0.170212f, 0.17116f,  0.172108f, 0.173056f,
    0.174004f, 0.174951f, 0.175898f, 0.176844f, 0.17779f,  0.178736f, 0.179682f, 0.180627f, 0.181572f, 0.182516f,
    0.18346f,  0.184404f, 0.185348f, 0.186291f, 0.187234f, 0.188177f, 0.189119f, 0.190061f, 0.191002f, 0.191943f,
    0.192884f, 0.193825f, 0.194765f, 0.195705f, 0.196644f, 0.197583f, 0.198522f, 0.199461f, 0.200399f, 0.201336f,
    0.202274f, 0.203211f, 0.204147f, 0.205083f, 0.206019f, 0.206955f, 0.20789f,  0.208825f, 0.209759f, 0.210693f,
    0.211627f, 0.21256f,  0.213493f, 0.214426f, 0.215358f, 0.216289f, 0.217221f, 0.218152f, 0.219083f, 0.220013f,
    0.220943f, 0.221872f, 0.222801f, 0.22373f,  0.224658f, 0.225586f, 0.226514f, 0.227441f, 0.228367f, 0.229294f,
    0.23022f,  0.231145f, 0.23207f,  0.232995f, 0.233919f, 0.234843f, 0.235767f, 0.23669f,  0.237612f, 0.238535f,
    0.239456f, 0.240378f, 0.241299f, 0.242219f, 0.24314f,  0.244059f, 0.244979f, 0.245898f, 0.246816f, 0.247734f,
    0.248652f, 0.249569f, 0.250486f, 0.251402f, 0.252318f, 0.253233f, 0.254149f, 0.255063f, 0.255977f, 0.256891f,
    0.257804f, 0.258717f, 0.25963f,  0.260542f, 0.261453f, 0.262364f, 0.263275f, 0.264185f, 0.265095f, 0.266004f,
    0.266913f, 0.267821f, 0.268729f, 0.269637f, 0.270544f, 0.27145f,  0.272357f, 0.273262f, 0.274167f, 0.275072f,
    0.275976f, 0.27688f,  0.277784f, 0.278687f, 0.279589f, 0.280491f, 0.281392f, 0.282293f, 0.283194f, 0.284094f,
    0.284994f, 0.285893f, 0.286791f, 0.28769f,  0.288587f, 0.289485f, 0.290381f, 0.291278f, 0.292173f, 0.293069f,
    0.293963f, 0.294858f, 0.295752f, 0.296645f, 0.297538f, 0.29843f,  0.299322f, 0.300214f, 0.301105f, 0.301995f,
    0.302885f, 0.303774f, 0.304663f, 0.305552f, 0.30644f,  0.307327f, 0.308214f, 0.3091f,   0.309986f, 0.310872f,
    0.311757f, 0.312641f, 0.313525f, 0.314409f, 0.315291f, 0.316174f, 0.317056f, 0.317937f, 0.318818f, 0.319698f,
    0.320578f, 0.321458f, 0.322336f, 0.323215f, 0.324092f, 0.32497f,  0.325846f, 0.326723f, 0.327598f, 0.328474f,
    0.329348f, 0.330222f, 0.331096f, 0.331969f, 0.332842f, 0.333714f, 0.334585f, 0.335456f, 0.336327f, 0.337197f,
    0.338066f, 0.338935f, 0.339803f, 0.340671f, 0.341538f, 0.342405f, 0.343271f, 0.344137f, 0.345002f, 0.345867f,
    0.346731f, 0.347594f, 0.348457f, 0.34932f,  0.350182f, 0.351043f, 0.351904f, 0.352764f, 0.353624f, 0.354483f,
    0.355342f, 0.3562f,   0.357057f, 0.357914f, 0.358771f, 0.359627f, 0.360482f, 0.361337f, 0.362191f, 0.363045f,
    0.363898f, 0.36475f,  0.365602f, 0.366454f, 0.367305f, 0.368155f, 0.369005f, 0.369854f, 0.370703f, 0.371551f,
    0.372398f, 0.373245f, 0.374092f, 0.374938f, 0.375783f, 0.376628f, 0.377472f, 0.378316f, 0.379159f, 0.380001f,
    0.380843f, 0.381684f, 0.382525f, 0.383365f, 0.384205f, 0.385044f, 0.385883f, 0.386721f, 0.387558f, 0.388395f,
    0.389231f, 0.390067f, 0.390902f, 0.391736f, 0.39257f,  0.393403f, 0.394236f, 0.395068f, 0.3959f,   0.396731f,
    0.397562f, 0.398391f, 0.399221f, 0.40005f,  0.400878f, 0.401705f, 0.402532f, 0.403359f, 0.404184f, 0.40501f,
    0.405834f, 0.406658f, 0.407482f, 0.408305f, 0.409127f, 0.409949f, 0.41077f,  0.41159f,  0.41241f,  0.41323f,
    0.414049f, 0.414867f, 0.415684f, 0.416501f, 0.417318f, 0.418134f, 0.418949f, 0.419764f, 0.420578f, 0.421391f,
    0.422204f, 0.423016f, 0.423828f, 0.424639f, 0.42545f,  0.42626f,  0.427069f, 0.427878f, 0.428686f, 0.429493f,
    0.4303f,   0.431107f, 0.431912f, 0.432717f, 0.433522f, 0.434326f, 0.435129f, 0.435932f, 0.436734f, 0.437536f,
    0.438337f, 0.439137f, 0.439937f, 0.440736f, 0.441534f, 0.442332f, 0.44313f,  0.443926f, 0.444722f, 0.445518f,
    0.446313f, 0.447107f, 0.447901f, 0.448694f, 0.449486f, 0.450278f, 0.45107f,  0.45186f,  0.45265f,  0.45344f,
    0.454229f, 0.455017f, 0.455805f, 0.456592f, 0.457378f, 0.458164f, 0.458949f, 0.459734f, 0.460518f, 0.461301f,
    0.462084f, 0.462866f, 0.463648f, 0.464429f, 0.465209f, 0.465989f, 0.466768f, 0.467546f, 0.468324f, 0.469101f,
    0.469878f, 0.470654f, 0.47143f,  0.472204f, 0.472979f, 0.473752f, 0.474525f, 0.475298f, 0.476069f, 0.47684f,
    0.477611f, 0.478381f, 0.47915f,  0.479919f, 0.480687f, 0.481454f, 0.482221f, 0.482988f, 0.483753f, 0.484518f,
    0.485283f, 0.486046f, 0.486809f, 0.487572f, 0.488334f, 0.489095f, 0.489856f, 0.490616f, 0.491375f, 0.492134f,
    0.492893f, 0.49365f,  0.494407f, 0.495164f, 0.495919f, 0.496674f, 0.497429f, 0.498183f, 0.498936f, 0.499689f,
    0.500441f, 0.501192f, 0.501943f, 0.502693f, 0.503443f, 0.504192f, 0.50494f,  0.505688f, 0.506435f, 0.507181f,
    0.507927f, 0.508673f, 0.509417f, 0.510161f, 0.510905f, 0.511647f, 0.512389f, 0.513131f, 0.513872f, 0.514612f,
    0.515352f, 0.516091f, 0.516829f, 0.517567f, 0.518304f, 0.519041f, 0.519777f, 0.520512f, 0.521247f, 0.521981f,
    0.522715f, 0.523447f, 0.52418f,  0.524911f, 0.525642f, 0.526373f, 0.527102f, 0.527832f, 0.52856f,  0.529288f,
    0.530015f, 0.530742f, 0.531468f, 0.532193f, 0.532918f, 0.533642f, 0.534366f, 0.535089f, 0.535811f, 0.536533f,
    0.537254f, 0.537975f, 0.538694f, 0.539414f, 0.540132f, 0.54085f,  0.541568f, 0.542284f, 0.543001f, 0.543716f,
    0.544431f, 0.545145f, 0.545859f, 0.546572f, 0.547284f, 0.547996f, 0.548707f, 0.549418f, 0.550128f, 0.550837f,
    0.551546f, 0.552254f, 0.552962f, 0.553668f, 0.554375f, 0.55508f,  0.555785f, 0.55649f,  0.557194f, 0.557897f,
    0.558599f, 0.559301f, 0.560003f, 0.560703f, 0.561403f, 0.562103f, 0.562802f, 0.5635f,   0.564198f, 0.564895f,
    0.565591f, 0.566287f, 0.566982f, 0.567676f, 0.56837f,  0.569064f, 0.569756f, 0.570449f, 0.57114f,  0.571831f,
    0.572521f, 0.573211f, 0.5739f,   0.574588f, 0.575276f, 0.575963f, 0.57665f,  0.577336f, 0.578021f, 0.578706f,
    0.57939f,  0.580073f, 0.580756f, 0.581439f, 0.58212f,  0.582801f, 0.583482f, 0.584162f, 0.584841f, 0.58552f,
    0.586198f, 0.586875f, 0.587552f, 0.588228f, 0.588903f, 0.589578f, 0.590253f, 0.590927f, 0.5916f,   0.592272f,
    0.592944f, 0.593615f, 0.594286f, 0.594956f, 0.595626f, 0.596295f, 0.596963f, 0.597631f, 0.598298f, 0.598964f,
    0.59963f,  0.600295f, 0.60096f,  0.601624f, 0.602287f, 0.60295f,  0.603612f, 0.604274f, 0.604935f, 0.605595f,
    0.606255f, 0.606914f, 0.607573f, 0.608231f, 0.608888f, 0.609545f, 0.610201f, 0.610857f, 0.611512f, 0.612166f,
    0.61282f,  0.613473f, 0.614126f, 0.614778f, 0.615429f, 0.61608f,  0.61673f,  0.61738f,  0.618029f, 0.618677f,
    0.619325f, 0.619972f, 0.620619f, 0.621265f, 0.62191f,  0.622555f, 0.623199f, 0.623843f, 0.624486f, 0.625128f,
    0.62577f,  0.626411f, 0.627052f, 0.627692f, 0.628332f, 0.62897f,  0.629609f, 0.630246f, 0.630883f, 0.63152f,
    0.632156f, 0.632791f, 0.633426f, 0.63406f,  0.634694f, 0.635327f, 0.635959f, 0.636591f, 0.637222f, 0.637852f,
    0.638482f, 0.639112f, 0.639741f, 0.640369f, 0.640996f, 0.641623f, 0.64225f,  0.642876f, 0.643501f, 0.644126f,
    0.64475f,  0.645373f, 0.645996f, 0.646619f, 0.647241f, 0.647862f, 0.648482f, 0.649102f, 0.649722f, 0.650341f,
    0.650959f, 0.651577f, 0.652194f, 0.65281f,  0.653426f, 0.654042f, 0.654657f, 0.655271f, 0.655884f, 0.656497f,
    0.65711f,  0.657722f, 0.658333f, 0.658944f, 0.659554f, 0.660164f, 0.660773f, 0.661381f, 0.661989f, 0.662596f,
    0.663203f, 0.663809f, 0.664415f, 0.66502f,  0.665624f, 0.666228f, 0.666831f, 0.667434f, 0.668036f, 0.668638f,
    0.669239f, 0.669839f, 0.670439f, 0.671038f, 0.671637f, 0.672235f, 0.672833f, 0.67343f,  0.674026f, 0.674622f,
    0.675217f, 0.675812f, 0.676406f, 0.677f,    0.677593f, 0.678185f, 0.678777f, 0.679368f, 0.679959f, 0.680549f,
    0.681139f, 0.681728f, 0.682317f, 0.682904f, 0.683492f, 0.684079f, 0.684665f, 0.685251f, 0.685836f, 0.68642f,
    0.687005f, 0.687588f, 0.688171f, 0.688753f, 0.689335f, 0.689916f, 0.690497f, 0.691077f, 0.691657f, 0.692236f,
    0.692814f, 0.693392f, 0.693969f, 0.694546f, 0.695122f, 0.695698f, 0.696273f, 0.696848f, 0.697422f, 0.697995f,
    0.698568f, 0.699141f, 0.699712f, 0.700284f, 0.700854f, 0.701425f, 0.701994f, 0.702563f, 0.703132f, 0.7037f,
    0.704267f, 0.704834f, 0.7054f,   0.705966f, 0.706532f, 0.707096f, 0.70766f,  0.708224f, 0.708787f, 0.70935f,
    0.709912f, 0.710473f, 0.711034f, 0.711594f, 0.712154f, 0.712713f, 0.713272f, 0.71383f,  0.714388f, 0.714945f,
    0.715502f, 0.716058f, 0.716613f, 0.717168f, 0.717723f, 0.718277f, 0.71883f,  0.719383f, 0.719935f, 0.720487f,
    0.721038f, 0.721589f, 0.722139f, 0.722689f, 0.723238f, 0.723786f, 0.724334f, 0.724882f, 0.725429f, 0.725975f,
    0.726521f, 0.727066f, 0.727611f, 0.728156f, 0.728699f, 0.729243f, 0.729785f, 0.730328f, 0.730869f, 0.731411f,
    0.731951f, 0.732491f, 0.733031f, 0.73357f,  0.734109f, 0.734646f, 0.735184f, 0.735721f, 0.736257f, 0.736793f,
    0.737329f, 0.737864f, 0.738398f, 0.738932f, 0.739465f, 0.739998f, 0.74053f,  0.741062f, 0.741593f, 0.742124f,
    0.742654f, 0.743184f, 0.743713f, 0.744242f, 0.74477f,  0.745298f, 0.745825f, 0.746352f, 0.746878f, 0.747403f,
    0.747928f, 0.748453f, 0.748977f, 0.749501f, 0.750024f, 0.750546f, 0.751068f, 0.75159f,  0.752111f, 0.752631f,
    0.753151f, 0.753671f, 0.75419f,  0.754708f, 0.755226f, 0.755744f, 0.756261f, 0.756777f, 0.757293f, 0.757809f,
    0.758324f, 0.758838f, 0.759352f, 0.759865f, 0.760378f, 0.760891f, 0.761403f, 0.761914f, 0.762425f, 0.762936f,
    0.763446f, 0.763955f, 0.764464f, 0.764973f, 0.76548f,  0.765988f, 0.766495f, 0.767001f, 0.767507f, 0.768013f,
    0.768518f, 0.769022f, 0.769526f, 0.77003f,  0.770533f, 0.771036f, 0.771538f, 0.772039f, 0.77254f,  0.773041f,
    0.773541f, 0.774041f, 0.77454f,  0.775038f, 0.775537f, 0.776034f, 0.776531f, 0.777028f, 0.777524f, 0.77802f,
    0.778515f, 0.77901f,  0.779504f, 0.779998f, 0.780491f, 0.780984f, 0.781477f, 0.781968f, 0.78246f,  0.782951f,
    0.783441f, 0.783931f, 0.784421f, 0.78491f,  0.785398f,
};
unsigned short x3_gSefPartIdsKey141[32] = {0x104, 0x105, 0x106, 0x107, 0x108, 0x109, 0x10A, 0x10B, 0x10C, 0x10D, 0x10E,
                                           0x10F, 0x110, 0x111, 0x112, 0x113, 0x114, 0x115, 0x116, 0x117, 0x118, 0x119,
                                           0x11A, 0x11B, 0x11C, 0x11D, 0x11E, 0x11F, 0x0,   0x0,   0x0,   0x0};
unsigned short x3_gSefPartIdsKey142[20] = {0x106, 0x108, 0x109, 0x10A, 0x10B, 0x10C, 0x10D, 0x10E, 0x10F, 0x110,
                                           0x111, 0x112, 0x113, 0x114, 0x115, 0x116, 0x0,   0x0,   0x0,   0x0};
unsigned int x3_gSefRequestKeys[5] = {0x136004, 0x136001, 0x136003, 0x136002, 0x136005};
SefCameraMatrixBlock x3_sefCameraMatrixBlock = {0};
/* The frame step in thousandths of a frame, in frames, scaled and for the tracks (gSdvFrameDelta and sefTrackFrameStep
 * are its last words). */
SefKeyframeStepBlock x3_sefKeyframeStepBlock;
/* The request key block (sevInitPtAllocator clears its 736 bytes). */
SefLinkedContext x3_sefRequestKeyBlock;
SefEntryTableShort x3_sefEffectEntryTable = {0};
_Alignas(16) unsigned char x3_sefGroupTimers[256] = {0};
SefPointMotion x3_sefMotionFloorCurve;
/* The three flags of the field type (sefSetFieldType): gravity, the second word and the script skip. The original's
 * symbol gSefScriptSkipWords is the third. */
s32 x3_gSefFieldTypeFlags[3] = {0};
SefEffectTableSlot x3_gSefDirectionSlots[36] = {0};
unsigned char x3_gSefZeroedWordBlock[144] = {0};
s32 x3_gSefWideFlagLineCount = 0;
s32 x3_sefVectorMode = 0;
s32 x3_sefDraw3DForced = 0;
SefEffectRecord *x3_sefEffectRecords = x3_gSefEffectRecordPool;
s32 x3_gSefAllocRecordCursor = 0;
SefEffectSlot *x3_gSefEffectSlotBasePointer = x3_sefEffectSlots;
s32 x3_gSefEffectSlotCursor = 0;
SefLineData *x3_sefLineDataRecords = x3_sefLineDataPool;
SefPointPool *x3_sefPtAllocatorState = &x3_sefPointPool;
/* The work area of the effect step (sefGeometry.h) and its pointers. */
SefScratchpad x3_sefScratchpad;
SefStepRefs x3_sefStepRefs;
int x3_sefEffectRecordCount = 40;
int x3_sefEffectSlotCount = SEF_EFFECT_SLOT_POOL_COUNT;
int x3_sefLineDataCount = SEF_LINE_DATA_POOL_COUNT;
int x3_sefPtAllocCount = SEF_PT_POOL_COUNT;
unsigned short x3_gSefPendingLineHandle = 0xFFFF;
unsigned short x3_gSefNoHandleSentinel = 0xFFFF;
s32 x3_sefActiveLineIndex = -1;
int x3_sefDrawEnabled = 0;
int x3_gSefReservedFlagWord = 0;
int x3_gSefLatchedRecordKeyWord = 0;
int x3_gSdvHitReceived = 0;
float *x3_srsAtanTable = x3_gSrsAtanTable;
s32 x3_sefSetupPending = 1;
s32 x3_sefTeardownPending = 1;
SefEffectRecord *x3_sefCurrentEffectRecord = 0;
int x3_gSefRecordKeyLatch = 0;
s32 x3_gSefActiveLinkIndex = 0;
SefPoint *x3_gSefLinkedMotionObject = 0;
int x3_gSefPartTransformMode = 0;
