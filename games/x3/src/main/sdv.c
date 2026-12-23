/*
 * The effect sequences: key sequences, the wind keys, the camera schedule, the special records and their slot events,
 * and the alters (ribbons and lines that trail parts).
 *
 * PORT: the alter strips are drawn through the effects layer (x3_effect.h) as the alter program drew them, in place of
 * the packets the original sent to it. Pointers held by the records are real pointers.
 */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "main/seft.h"
#include "shared.h"
#include "main/m_math.h"
#include "main/sdv.h"
#include "main/sefGeometry.h"
#include "main/xenoActor.h"
#include "main/Packet.h"
#include "main/xgl_2.h"
#include "vu0_macro.h"
#include "quadword.h"
#include "main/sv_get_image_item.h"
#include "main/sc_get.h"
#include "main/xgl_matrix_stack.h"
#include "main/xgl_render.h"

/* Defined in xgl_2.c, which no header declares yet. */
void x3_xglMatrix2Quaternion(Matrix *quaternionOut, Matrix *rotationMatrix);
#include "x3_draw.h"
#include "x3_effect.h"
#include "engine/zgs_vec.h"
#include "gs.h"
#include "main/filter.h"
#include "main/sefEffectTable.h"
#include "main/xgl_thread.h"
#include "x3_step_audit.h"
#define SDV_KEY_END 0x1000        /* the sequence has ended */
#define SDV_KEY_WAIT_HIT 0x4000   /* the row waits for the hit signal */
#define SDV_KEY_FRAME_MASK 0x3FFF /* frame of a hit-wait row */

/* Set when the battle reports a hit (sdata). */
extern int x3_gSdvHitReceived;

/* Returns the current row when the sequence reaches it (and advances to the next row), else -1. */
int x3_sdvCheckSeqKey(SdvSequence *sequence) {
    int reachedRow = -1;
    short key = sequence->keys[sequence->position * sequence->stride];
    SefLinkedContext *battleRequest = x3_sefGetRequestKeys();
    int hitFrame = key & SDV_KEY_FRAME_MASK;

    if ((key & SDV_KEY_WAIT_HIT) && x3_gSdvHitReceived != 0 && sequence->elapsed >= hitFrame) {
        if (battleRequest->waitHit == 0) {
            sequence->position++;
        } else {
            reachedRow = sequence->position++;
        }
    } else if (sequence->elapsed >= key) {
        reachedRow = sequence->position++;
    }
    return reachedRow;
}

/* Per-tick frame delta (sdata); index 0 is the step added to the sequence's elapsed time. */

/* Steps the sequence's frame counter (in thousandths, capped at 4095) and returns the row it reaches. */
int x3_sdvStepSequence(SdvSequence *sequence) {
    int thousandths;

    if (sequence->keys[sequence->position * sequence->stride] == SDV_KEY_END) {
        return SDV_KEY_END;
    }
    thousandths = (sequence->elapsed + x3_sefKeyframeStepBlock.recordStep + 0.0001f) * 1000.0f;
    sequence->elapsed = thousandths / 1000.0f;
    if (sequence->elapsed > 4095.0f) {
        sequence->elapsed = 4095.0f;
    }
    return x3_sdvCheckSeqKey(sequence);
}

/* Returns the row the sequence reaches (and advances past it), else -1. */
int x3_sdvProgressKey(short *keys, short *position, int stride, int elapsed) {
    int reachedRow = -1;
    int key = keys[*position * stride];
    SefLinkedContext *battleRequest = x3_sefGetRequestKeys();
    int waitsForHit = key & SDV_KEY_WAIT_HIT;

    key &= SDV_KEY_FRAME_MASK;
    if (key == SDV_KEY_END) {
        return SDV_KEY_END;
    }
    if (elapsed >= key) {
        if (waitsForHit) {
            unsigned char waitHit = battleRequest->waitHit;

            if (x3_gSdvHitReceived == 0 && waitHit == 0) {
                (*position)++;
            } else {
                reachedRow = (*position)++;
            }
        } else {
            reachedRow = (*position)++;
        }
    }
    return reachedRow;
}

/* One row of an actor sweep key sequence: the flags pick the actor, the others are the sweep values
 * (the clip plane sweep of the actor, not a shadow). */
typedef struct SdvSweepKey {
    unsigned char unmodeled_00[2];
    short actorFlags;        /* +0x02 */
    signed char sweepActive; /* +0x04: 0 turns the sweep off */
    signed char moveState;   /* +0x05 */
    short velocity;          /* +0x06 tenths */
    short clipValue;         /* +0x08 hundredths */
    short angle;             /* +0x0A hundredths: start value of the sweep phase */
    short clipValue3;        /* +0x0C hundredths */
} SdvSweepKey;

#define SDV_KEY_SOURCE 0x100 /* the request's source actor */
#define SDV_KEY_TARGET 0x200 /* the request's target actor */

/* Steps an actor sweep key sequence and copies the row it reaches into the sweep and clip plane fields of the
 * request's actor that the row's flags pick (the fields the actor update XenoActorUpdateClipSweep reads). */
void x3_sdvExecActorSweepSeq(SdvSequence *sequence) {
    unsigned int reachedRow;
    SefLinkedContext *battleRequest;
    XenoActor *actor;
    SdvSweepKey *sweepKey;
    int actorFlags;
    int moveState;
    int sweepActive;
    int clipValue3Hundredths;
    int velocityTenths;
    int clipValueHundredths;
    int angleHundredths;
    float velocity;
    float clipValue;
    float angle;
    float clipValue3;

    if (sequence == 0 || sequence->keys == 0) {
        return;
    }
    reachedRow = x3_sdvStepSequence(sequence);
    if (reachedRow >= SDV_KEY_END) {
        return;
    }
    battleRequest = x3_sefGetRequestKeys();
    actor = 0;
    sweepKey = (SdvSweepKey *)(sequence->keys + reachedRow * sequence->stride);
    clipValue3Hundredths = sweepKey->clipValue3;
    velocityTenths = sweepKey->velocity;
    clipValueHundredths = sweepKey->clipValue;
    angleHundredths = sweepKey->angle;
    actorFlags = sweepKey->actorFlags;
    moveState = sweepKey->moveState;
    sweepActive = sweepKey->sweepActive;
    velocity = velocityTenths * 0.1f;
    clipValue = clipValueHundredths * 0.01f;
    angle = angleHundredths * 0.01f;
    clipValue3 = clipValue3Hundredths * 0.01f;
    if (actorFlags & SDV_KEY_TARGET) {
        actor = battleRequest->target;
    } else if (actorFlags & SDV_KEY_SOURCE) {
        actor = battleRequest->source;
    }
    if (actor != 0) {
        actor->sweepPhase = angle;
        actor->clipValue = clipValue;
        actor->sweepSpeed = velocity;
        actor->sweepActive = sweepActive;
        actor->clipValue3 = clipValue3;
        actor->moveState = moveState;
    }
}

void x3_sdvWindClearFirstSlot(void);
void x3_sdvWindResetSlots(void);
void x3_sdvWindReleaseSlots(int key, int subkey);
void x3_tiWindDirSetEnabled(u32 index, int enabled);
void x3_tiWindPointSetEnabled(u32 index, int enabled);

/* One wind slot: the effect key and sub-key that own it and the kind of its wind (the wind key
 * table's kind: 0 directional, else point). Four slots, the same count as the directional and
 * point wind tables of TiWindBase. */
typedef struct TiWindSlot {
    int key;
    unsigned short subkey;
    short windKind;
} TiWindSlot;

extern TiWindSlot x3_gSdvWindSlotArray[4];

/* Stores key, subkey and windKind in the first empty wind slot (key 0) and returns
 * its index, or -1 when all four slots are in use. */
int x3_sdvWindAcquireSlot(int key, unsigned short subkey, int windKind) {
    TiWindSlot *windSlot;
    int i;

    windSlot = x3_gSdvWindSlotArray;
    for (i = 0; i < 4; i++) {
        if (windSlot->key == 0) {
            windSlot->key = key;
            windSlot->subkey = subkey;
            windSlot->windKind = windKind;
            return i;
        }
        windSlot++;
    }
    return -1;
}

/* Releases every wind slot owned by key and subkey (key 0 matches all slots):
 * each one is disabled and cleared. */
void x3_sdvWindReleaseSlots(int key, int subkey) {
    TiWindSlot *windSlot;
    int i;

    windSlot = x3_gSdvWindSlotArray;
    for (i = 0; i < 4; i++) {
        if (key == 0 || (windSlot->key == key && windSlot->subkey == (subkey & 0xFFFF))) {
            x3_tiWindDirSetEnabled(i, 0);
            x3_tiWindPointSetEnabled(i, 0);
            windSlot->key = 0;
            windSlot->subkey = 0;
            windSlot->windKind = 0;
        }
        windSlot++;
    }
}

/* Index of the wind slot whose key and subkey match, or -1. */
int x3_sdvWindFindSlot(int key, unsigned short subkey) {
    TiWindSlot *windSlot;
    int i;

    windSlot = x3_gSdvWindSlotArray;
    for (i = 0; i < 4; i++) {
        if (windSlot->key == key && windSlot->subkey == subkey) {
            return i;
        }
        windSlot++;
    }
    return -1;
}

/* Clears the first wind slot only (sizeof of one entry). */
void x3_sdvWindClearFirstSlot(void) {
    memset(x3_gSdvWindSlotArray, 0, sizeof(x3_gSdvWindSlotArray[0]));
}

/* Releases all wind slots and clears the first one. */
void x3_sdvWindResetSlots(void) {
    x3_sdvWindReleaseSlots(0, 0);
    x3_sdvWindClearFirstSlot();
}

typedef struct TiWindKey {
    short frame;             /* +0x00 */
    short positionKind;      /* +0x02 sefGetPosition kind of the offset */
    short positionOffset[3]; /* +0x04 */
    short rangeUpper;        /* +0x0A phase bounds */
    short rangeLower;        /* +0x0C */
    short radius;            /* +0x0E negative: global wind; 0 or TIWIND_RADIUS_OFF and beyond: wind off */
    short direction[3];      /* +0x10 directional wind only */
} TiWindKey;

#define TIWIND_RADIUS_OFF 20000

/* The key rows of a sequence seen as halfword runs (SdvSequence.keys) or as TiWindKey rows. */
typedef union TiWindRowView {
    short *halves;
    TiWindKey *rows;
} TiWindRowView;

/* A vector the code writes component by component through .vector. */
typedef union SdvVectorView {
    Vector4 vector;
} SdvVectorView;

int x3_sdvStepSequence(SdvSequence *sequence);
void x3_sefGetPosition(Vector4 *dest, const Vector4 *source, int kind);
void x3_tiWindPointSetPosition(u32 index, const float *position);
void x3_tiWindPointSetSpeed(u32 index, float speed);
void x3_tiWindPointSetRange(u32 index, float upper, float lower);
void x3_tiWindPointSetRadius(u32 index, float radius, int global);
void x3_tiWindDirSetPosition(u32 index, const float *position);
void x3_tiWindDirSetDirection(u32 index, float x, float y, float z);
void x3_tiWindDirSetSpeed(u32 index, float speed);
void x3_tiWindDirSetRange(u32 index, float upper, float lower);
void x3_tiWindDirSetRadius(u32 index, float radius, int global);
Vector4 *x3_MMathNormalizeVector2(Vector4 *destination, const Vector4 *source);

#define TIWIND_BLEND(member)                                                                                           \
    activeRow->member =                                                                                                \
        (nextRow->member == currentRow->member                                                                         \
             ? currentRow->member                                                                                      \
             : (currentRow->member + (((nextRow->member - currentRow->member) * blendT + 0x80) >> 8)) & 0xFFFF)

/* Steps a wind key sequence and applies the key it reaches (interpolated towards the next key)
 * to the wind slot of key and subkey, acquiring one when needed: the point or directional wind
 * of the table's kind is placed, given its speed, range and radius and enabled; a radius of 0
 * or TIWIND_RADIUS_OFF and beyond disables it and releases the slot. */
void x3_sdvWindUpdateKeys(SdvSequence *sequence, int effectKey, unsigned short effectSubkey) {
    TiWindKey blendedKey;
    SdvVectorView windVector;
    TiWindRowView keyRowView;
    AlignedVector4 windPosition;
    TiWindKey *activeRow;
    TiWindKey *currentRow;
    TiWindKey *nextRow;
    int keyRowIndex;
    int found;
    int windKind;
    int speed;
    int elapsed;
    int rowFrame;
    int nextRowFrame;
    int blendT;
    int windSlotIndex;
    int enabled;
    int radius;

    if (sequence == 0 || sequence->keys == 0) {
        return;
    }
    keyRowIndex = x3_sdvStepSequence(sequence);
    if (keyRowIndex < 0) {
        keyRowIndex = sequence->position - 1;
    }
    if (keyRowIndex < 0) {
        keyRowIndex = 0;
    }
    if (keyRowIndex == 4096) {
        return;
    }
    found = 0;
    activeRow = &blendedKey;
    keyRowView.halves = sequence->keys + keyRowIndex * sequence->stride;
    currentRow = keyRowView.rows;
    nextRow = currentRow + 1;
    elapsed = sequence->elapsed;
    speed = sequence->keys[-2];
    windKind = sequence->keys[-1];
    rowFrame = currentRow->frame;
    if (rowFrame != 4096 && elapsed >= rowFrame) {
        nextRowFrame = nextRow->frame;
        if (nextRowFrame >= 4096) {
            activeRow = currentRow;
            found = 1;
        } else if (rowFrame != nextRowFrame) {
            blendT = ((elapsed - rowFrame) << 8) / (nextRowFrame - rowFrame);
            TIWIND_BLEND(positionOffset[0]);
            TIWIND_BLEND(positionOffset[1]);
            TIWIND_BLEND(positionOffset[2]);
            TIWIND_BLEND(radius);
            TIWIND_BLEND(rangeUpper);
            TIWIND_BLEND(rangeLower);
            TIWIND_BLEND(direction[0]);
            TIWIND_BLEND(direction[1]);
            TIWIND_BLEND(direction[2]);
            found = 1;
            activeRow->positionKind = currentRow->positionKind;
        }
    }
    if (found == 0) {
        return;
    }
    windSlotIndex = x3_sdvWindFindSlot(effectKey, effectSubkey);
    if (windSlotIndex < 0) {
        windSlotIndex = x3_sdvWindAcquireSlot(effectKey, effectSubkey, windKind);
        if (windSlotIndex < 0) {
            return;
        }
    }
    windVector.vector.x = activeRow->positionOffset[0] * 0.01f;
    windVector.vector.y = activeRow->positionOffset[1] * 0.01f;
    windVector.vector.z = activeRow->positionOffset[2] * 0.01f;
    windVector.vector.w = 1.0f;
    x3_sefGetPosition(&windPosition, &windVector.vector, activeRow->positionKind);
    if (windKind != 0) {
        x3_tiWindDirSetEnabled(windSlotIndex, 0);
        x3_tiWindPointSetPosition(windSlotIndex, &windPosition.x);
        x3_tiWindPointSetSpeed(windSlotIndex, speed * 0.01f);
        x3_tiWindPointSetRange(windSlotIndex, activeRow->rangeUpper * 0.01f, activeRow->rangeLower * 0.01f);
        enabled = 0;
        radius = activeRow->radius;
        if (radius != 0 && radius < TIWIND_RADIUS_OFF) {
            enabled = 1;
        }
        if (enabled) {
            if (radius < 0) {
                x3_tiWindPointSetRadius(windSlotIndex, 0.0f, 1);
            } else {
                x3_tiWindPointSetRadius(windSlotIndex, radius * 0.01f, 0);
            }
            x3_tiWindPointSetEnabled(windSlotIndex, 1);
        } else {
            x3_tiWindPointSetEnabled(windSlotIndex, 0);
            x3_sdvWindReleaseSlots(effectKey, effectSubkey);
        }
    } else {
        x3_tiWindPointSetEnabled(windSlotIndex, 0);
        x3_tiWindDirSetPosition(windSlotIndex, &windPosition.x);
        windVector.vector.x = activeRow->direction[0] * 0.01f;
        windVector.vector.y = activeRow->direction[1] * 0.01f;
        windVector.vector.z = activeRow->direction[2] * 0.01f;
        windVector.vector.w = 1.0f;
        x3_MMathNormalizeVector2(&windVector.vector, &windVector.vector);
        x3_tiWindDirSetDirection(windSlotIndex, windVector.vector.x, windVector.vector.y, windVector.vector.z);
        x3_tiWindDirSetSpeed(windSlotIndex, speed * 0.01f);
        x3_tiWindDirSetRange(windSlotIndex, activeRow->rangeUpper * 0.01f, activeRow->rangeLower * 0.01f);
        enabled = 0;
        radius = activeRow->radius;
        if (radius != 0 && radius < TIWIND_RADIUS_OFF) {
            enabled = 1;
        }
        if (enabled) {
            if (radius < 0) {
                x3_tiWindDirSetRadius(windSlotIndex, 0.0f, 1);
            } else {
                x3_tiWindDirSetRadius(windSlotIndex, radius * 0.01f, 0);
            }
            x3_tiWindDirSetEnabled(windSlotIndex, 1);
        } else {
            x3_tiWindDirSetEnabled(windSlotIndex, 0);
            x3_sdvWindReleaseSlots(effectKey, effectSubkey);
        }
    }
}

/* Picks one camera script by a random roll weighted by the four weights, or the override camera when the request
 * search bits select it (the override id list below holds only its terminator, so cameraRequest->word2C never
 * selects it); loads its four key channels into schedule and returns the camera (null when none). */
const void *x3_sdvSelectCamera(SdvCameraSchedule *schedule, const void *scriptBase, unsigned short *cameraEntryTable,
                               const SefLinkedContext *cameraRequest) {
    int cameraWeights[5];
    const void *cameraScripts[5];
    int overrideIds[1];
    int cameraRoll;
    const void *selectedCamera;
    int cumulativeWeight;
    int i;
    int searchFlagBits;
    int useOverrideCamera;
    unsigned short *cameraChannelTable;

    selectedCamera = 0;
    cameraRoll = rand() % 100;
    if (cameraEntryTable == 0 || scriptBase == 0) {
        return 0;
    }
    for (i = 0; i < 5; i++) {
        cameraScripts[i] = x3_scGetImmAdrImmIdx2(scriptBase, cameraEntryTable, i * 2);
        cameraWeights[i] = x3_scGetImmNumIdx(cameraEntryTable, i * 2 + 1);
    }
    useOverrideCamera = 0;
    searchFlagBits = cameraRequest->word28 & 0x300;
    if (searchFlagBits == 0x300 || searchFlagBits == 0x200 || searchFlagBits == 0x100) {
        useOverrideCamera = 1;
    }
    /* The id list is terminated by its first non-positive entry and starts with -1, so the loop below never runs. */
    overrideIds[0] = -1;
    for (i = 0; overrideIds[i] > 0; i++) {
        if (cameraRequest->word2C == overrideIds[i]) {
            useOverrideCamera = 1;
            break;
        }
    }
    if (((x3_gSbStudioBlock[2] >> 4) & 1) != 0) {
        return 0;
    }
    if (useOverrideCamera != 0 && cameraScripts[4] != 0) {
        selectedCamera = cameraScripts[4];
    } else {
        cumulativeWeight = 0;
        for (i = 0; i < 4; i++) {
            cumulativeWeight += cameraWeights[i];
            if (cameraRoll < cumulativeWeight && cameraScripts[i] != 0) {
                selectedCamera = cameraScripts[i];
                break;
            }
        }
    }
    if (selectedCamera != 0) {
        cameraChannelTable = (unsigned short *)(uintptr_t)selectedCamera;
        schedule->channels[0].keys = (short *)x3_scGetImmAdrImmIdx2(scriptBase, cameraChannelTable, 0);
        schedule->channels[1].keys = (short *)x3_scGetImmAdrImmIdx2(scriptBase, cameraChannelTable, 1);
        schedule->channels[2].keys = (short *)x3_scGetImmAdrImmIdx2(scriptBase, cameraChannelTable, 2);
        schedule->channels[3].keys = (short *)x3_scGetImmAdrImmIdx2(scriptBase, cameraChannelTable, 3);
    }
    schedule->camera = selectedCamera;
    schedule->animation = 0;
    return selectedCamera;
}

typedef struct SdvCameraPoint {
    Vector4 point;           /* +0x00 */
    Vector4 placementVector; /* +0x10: placement x, y, z and w = 1 */
} SdvCameraPoint;

/* Builds one camera point from the three placement values, scaled by 10 when flags bit 1 is set and by 0.01; flags
 * bit 0 first initializes the part transform gSdvCameraPartTransform from the battle request, which also gives the
 * scale. The point is then converted by sefGetPosition for kind. */
void x3_sdvBuildCameraPoint(SdvCameraPoint *point, int positionKind, short *placement, int placementFlags) {
    int placementIsTens;
    SefLinkedContext *battleRequest;
    float partScale;

    battleRequest = x3_sefGetRequestKeys();
    placementIsTens = (placementFlags >> 1) & 1;
    placementFlags &= 1;
    partScale = 1.0f;
    memset(point, 0, sizeof(*point));
    if (placementFlags) {
        x3_sefInitPartTransform(&x3_gSdvCameraPartTransform, positionKind, battleRequest->source,
                                battleRequest->target);
        if (x3_gSdvCameraPartTransform.scaled != 0) {
            partScale = x3_gSdvCameraPartTransform.scale;
        }
    }
    if (placementIsTens != 0) {
        point->placementVector.x = (float)(placement[0] * 10);
    } else {
        point->placementVector.x = (float)placement[0];
    }
    if (placementIsTens != 0) {
        point->placementVector.y = (float)(placement[1] * 10);
    } else {
        point->placementVector.y = (float)placement[1];
    }
    if (placementIsTens != 0) {
        point->placementVector.z = (float)(placement[2] * 10);
    } else {
        point->placementVector.z = (float)placement[2];
    }
    point->placementVector.w = 1.0f;
    Vu0SefScaleVectorXYZ(&point->placementVector, &point->placementVector, 0.01f);
    Vu0SefScaleVectorXYZ(&point->placementVector, &point->placementVector, partScale);
    x3_sefGetPosition(&point->point, &point->placementVector, positionKind);
}

int x3_sdvProgressKey(short *keys, short *position, int stride, int elapsed);
void x3_cameraIndexedLookAt(const Vector4 *point, int frames, int curveIndex);
void x3_cameraIndexedPosition(const Vector4 *point, int frames, int curveIndex);
void x3_cameraIndexedOrbit(const Vector4 *point, int frames, int curveIndex);
void x3_cameraIndexedFov(int frames, int curveIndex, float weight);
void x3_cameraIndexedRoll(int frames, int curveIndex, float amount);
void x3_cameraWaveSlotStart(int wave, int value, Vector4 *amplitude, Vector4 *phase, int cycles, int remaining);
void x3_cameraWaveSlotUpdate(int wave, int value, Vector4 *amplitude, Vector4 *phase, int cycles, int remaining);

/* The original's calls to sdvBuildCameraPoint below also passed a fifth argument, a zero word the function ignores. */

/* Constant vectors read by the alters: gSdvForwardAxis and gSdvDefaultDelta are (0,0,-1,1), gSdvUpAxisVector is
 * (0,1,0,1), gSdvSignFlipVector is (-1,-1,1,1). */
const AlignedVector4 x3_gSdvForwardAxis = {0.0f, 0.0f, -1.0f, 1.0f};

const AlignedVector4 x3_gSdvDefaultDelta = {0.0f, 0.0f, -1.0f, 1.0f};

const AlignedVector4 x3_gSdvUpAxisVector = {0.0f, 1.0f, 0.0f, 1.0f};

const AlignedVector4 x3_gSdvSignFlipVector = {-1.0f, -1.0f, 1.0f, 1.0f};

/* Plays the key row of one camera channel at frame: kinds 0 and 1 apply camera points (the row and the next one), kind
 * 2 applies the two blend angles, kind 3 applies up to three wave entries. Returns 0 when the channel is at its end
 * row, else 1. */
int x3_sdvCameraChannelPlay(int channelKind, SdvScheduleChannel *channel, float frame) {
    int keySizes[4] = {8, 8, 4, 16};
    int keySize;
    short *keys;
    int keyRowIndex;
    short *key;
    short *nextKey;
    int remaining;
    int frameSpan;
    SdvCameraPoint nextPoint;
    SdvCameraPoint point;

    keySize = keySizes[channelKind];
    keys = channel->keys;
    keyRowIndex = x3_sdvProgressKey(keys, (short *)channel, keySize, (int)frame);
    if (keyRowIndex == SDV_KEY_END) {
        return 0;
    }
    if (keyRowIndex < 0) {
        return 1;
    }
    key = keys + keyRowIndex * keySize;
    nextKey = key + keySize;
    frameSpan = (nextKey[0] & SDV_KEY_FRAME_MASK) - (key[0] & SDV_KEY_FRAME_MASK);
    remaining = frameSpan;
    if (remaining < 0) {
        return 1;
    }
    if ((nextKey[0] & SDV_KEY_FRAME_MASK) > SDV_KEY_END) {
        return 1;
    }
    if ((nextKey[0] & SDV_KEY_FRAME_MASK) == SDV_KEY_END) {
        if (keyRowIndex != 0) {
            return 1;
        }
        remaining = 0;
    }
    if (channelKind == 1) {
        if (keyRowIndex == 0) {
            x3_sdvBuildCameraPoint(&point, key[7], key + 4, key[3]);
            x3_cameraIndexedLookAt(&point.point, 0, 0);
        }
        if (remaining != 0) {
            x3_sdvBuildCameraPoint(&nextPoint, key[7], nextKey + 4, key[3]);
            x3_cameraIndexedLookAt(&nextPoint.point, remaining, key[1] & 0xFF);
        }
    } else if (channelKind == 0) {
        if (keyRowIndex == 0) {
            x3_sdvBuildCameraPoint(&point, key[7], key + 4, key[3]);
            x3_cameraIndexedPosition(&point.point, 0, 0);
        }
        if (remaining != 0) {
            x3_sdvBuildCameraPoint(&nextPoint, key[7], nextKey + 4, key[3]);
            if ((unsigned short)key[1] & 0x100) {
                x3_cameraIndexedOrbit(&nextPoint.point, remaining, (unsigned short)key[1] & 0xFF);
            } else {
                x3_cameraIndexedPosition(&nextPoint.point, remaining, (unsigned short)key[1] & 0xFF);
            }
        }
    } else if (channelKind == 2) {
        if (keyRowIndex == 0) {
            float piValue = 3.14159265f;
            x3_cameraIndexedFov(0, 0, (float)key[2] / 180.0f * piValue);
            x3_cameraIndexedRoll(0, 0, (float)key[3] / 180.0f * piValue);
        }
        if (remaining != 0) {
            float piValue = 3.14159265f;
            x3_cameraIndexedFov(remaining, key[1] & 0xFF, (float)nextKey[2] / 180.0f * piValue);
            x3_cameraIndexedRoll(remaining, key[1] & 0xFF, (float)nextKey[3] / 180.0f * piValue);
        }
    } else if (channelKind == 3) {
        int waveTable[18] = {1, 2, 3, 11, 12, 13, 4, 5, 6, 2, 4, 8, 18, 20, 24, 34, 36, 40};
        Vector4 waveAmplitude;
        Vector4 wavePhase;
        int i = 0;
        int j;
        int waveKind = 0;

        if (key[1] != 0) {
            /* kept: the goto loop; do/while spellings changed the emitted code */
        nextWaveEntry: {
            float amplitudeX;
            float amplitudeY;
            float amplitudeZ;
            float phaseX;
            float phaseY;
            float phaseZ;
            float cycles;

            if ((key[i * 5 + 1] & 2) != 0) {
                amplitudeX = (float)key[i * 5 + 2] / 100.0f / 180.0f * 3.14159265f;
                amplitudeY = (float)key[i * 5 + 3] / 100.0f / 180.0f * 3.14159265f;
                amplitudeZ = (float)key[i * 5 + 4] / 100.0f / 180.0f * 3.14159265f;
                phaseX = (float)nextKey[i * 5 + 2] / 100.0f / 180.0f * 3.14159265f;
                phaseY = (float)nextKey[i * 5 + 3] / 100.0f / 180.0f * 3.14159265f;
                phaseZ = (float)nextKey[i * 5 + 4] / 100.0f / 180.0f * 3.14159265f;
                cycles = key[i * 5 + 5];
            } else {
                amplitudeX = (float)key[i * 5 + 2] / 100.0f;
                amplitudeY = (float)key[i * 5 + 3] / 100.0f;
                amplitudeZ = (float)key[i * 5 + 4] / 100.0f;
                phaseX = (float)nextKey[i * 5 + 2] / 100.0f;
                phaseY = (float)nextKey[i * 5 + 3] / 100.0f;
                phaseZ = (float)nextKey[i * 5 + 4] / 100.0f;
                cycles = key[i * 5 + 5];
            }
            for (j = 0; j < 9; j++) {
                if (waveTable[9 + j] == key[i * 5 + 1]) {
                    waveKind = waveTable[j];
                    break;
                }
            }
            wavePhase.w = 1.0f;
            waveAmplitude.x = amplitudeX;
            waveAmplitude.y = amplitudeY;
            waveAmplitude.z = amplitudeZ;
            waveAmplitude.w = 1.0f;
            wavePhase.x = phaseX;
            wavePhase.y = phaseY;
            wavePhase.z = phaseZ;
            if (keyRowIndex == 0) {
                x3_cameraWaveSlotStart(i, waveKind, &waveAmplitude, &wavePhase, (int)cycles, frameSpan);
            } else {
                x3_cameraWaveSlotUpdate(i, waveKind, &waveAmplitude, &wavePhase, (int)cycles, frameSpan);
            }
            i++;
        }
            if (i < 3) {
                waveKind = 0;
                if (key[i * 5 + 1] != 0) {
                    goto nextWaveEntry;
                }
            }
        }
    }
    return 1;
}

void x3_sbStudioCameraReset(void);

typedef struct SdvCameraFlags {
    u32 active : 1;
    u32 playing : 1;
    u32 unused : 30;
} SdvCameraFlags;

typedef struct SdvStudioBlock {
    u64 enabled : 1;
    u64 unmodeled_00_high : 63;
    u64 unmodeled_08;
    u64 unmodeled_10_bit0 : 1;
    u64 ready : 1;
    u64 studioMode : 2;
    u64 unmodeled_10_bit4 : 1;
    u64 changed : 1;
    u64 unmodeled_10_high : 58;
} SdvStudioBlock;

/* The studio flags word (gSbStudioBlock) as bit fields. */
#define gSbStudioBlockView (*(SdvStudioBlock *)(*(unsigned long long (*)[]) & x3_gSbStudioBlock))

/* Runs the camera channels of schedule at frame: channels 0 and 1 run only when channel 1 has keys, channel 2 and 3 run
 * when they have keys. The return value is the OR of the results of channels 0 to 2, each 1 while its track plays and 0
 * at its end row (channel 3 does not contribute). Does nothing while the studio block is in mode 2 or not ready, or
 * when the schedule has no camera. Marks the studio block changed when it is on and a channel is active. */
int x3_sdvCameraScheduleUpdate(SdvCameraSchedule *cameraSchedule, float frame) {
    SdvCameraFlags channelFlags;

    *(u32 *)&channelFlags = 0;
    if (gSbStudioBlockView.studioMode == 2 || gSbStudioBlockView.ready == 0 || cameraSchedule == 0 ||
        cameraSchedule->camera == 0) {
        return 0;
    }
    if (frame == 0.0f) {
        x3_sbStudioCameraReset();
    }
    if (cameraSchedule->channels[1].keys != 0) {
        channelFlags.active = 1;
        channelFlags.playing = x3_sdvCameraChannelPlay(0, &cameraSchedule->channels[0], frame);
        if (cameraSchedule->channels[1].keys != 0) {
            channelFlags.active = 1;
            channelFlags.playing |= x3_sdvCameraChannelPlay(1, &cameraSchedule->channels[1], frame);
        }
    }
    if (cameraSchedule->channels[2].keys != 0) {
        channelFlags.active = 1;
        channelFlags.playing |= x3_sdvCameraChannelPlay(2, &cameraSchedule->channels[2], frame);
    }
    if (cameraSchedule->channels[3].keys != 0) {
        channelFlags.active = 1;
        x3_sdvCameraChannelPlay(3, &cameraSchedule->channels[3], frame);
    }
    if (gSbStudioBlockView.enabled && channelFlags.active) {
        gSbStudioBlockView.changed = 1;
    }
    return channelFlags.playing;
}

void x3_sefMemZero(void *dest, int size);
void x3_gifStateClearModeHook(void);

#define SDV_ALTER_COUNT 49
#define SDV_SPECIAL_COUNT 32

XglCamera *x3_xglStudioGetActiveCamera(void);
SefEffectRecord *x3_sefGetNowScheduler(void);
SefEffectRecord *x3_sefGetScheduler(void);
void x3_sefGetCameraPos(Matrix4 *destMatrix);
void x3_sefApplyMatrixVector(Vector4 *transformedVector, Matrix4 *matrix, Vector4 *vector);
int x3_sefBuildEffectMatrix(const Vector4 *rotation, const Vector4 *translation, const Vector4 *scale,
                            Matrix4 *effectMatrix);
extern const AlignedVector4 x3_gSdvOriginPoint;

/* out.xyz = left.xyz + right.xyz, out.w = left.w (vadd.xyz). */
static inline void sdvAddXYZ(Vector4 *out, const Vector4 *left, const Vector4 *right) {
    Vector4 result = *left;

    result.x = left->x + right->x;
    result.y = left->y + right->y;
    result.z = left->z + right->z;
    *out = result;
}

/* out.xyz = left.xyz - right.xyz, out.w = left.w (vsub.xyz). */
static inline void sdvSubXYZ(Vector4 *out, const Vector4 *left, const Vector4 *right) {
    Vector4 result = *left;

    result.x = left->x - right->x;
    result.y = left->y - right->y;
    result.z = left->z - right->z;
    *out = result;
}

/* out.xyz = left.xyz * right.xyz, out.w = left.w (vmul.xyz). */
static inline void sdvMulXYZ(Vector4 *out, const Vector4 *left, const Vector4 *right) {
    Vector4 result = *left;

    result.x = left->x * right->x;
    result.y = left->y * right->y;
    result.z = left->z * right->z;
    *out = result;
}

/* Projects one point: kind 8 writes a pixel position from point and depth and returns 1. Otherwise the point goes to
 * world space (through localMatrix, else sefGetPosition), is placed by the part transform or the effect matrix of the
 * current record and is projected into screen. Returns 0 when clipped, else 1 with screenSize holding the projected x
 * and y extent of the size it held. screen gets the fixed point position MMathRotTransPersClip writes (x and y in
 * pixels with the original's drawing origin taken away, z the depth). */
int x3_sdvProjectEffectPoint(int screen[4], const int point[4], int positionKind, int depth, float screenSize[4],
                             int usePartTransform, Matrix4 *localMatrix) {
    AlignedVector4 worldPos;
    AlignedVector4 scaledPoint;
    Vector4 size;
    union {
        Matrix4 m;
        AlignedVector4 rows[4];
    } cameraPos, modelView, effectMatrix;
    int secondVertex[4];
    XglCamera *camera;
    SefLinkedContext *scaleKeys;
    SefEffectRecord *scheduler;
    Matrix4 *viewMatrix;
    int schedulerEffectFlag;
    int useLocalMatrix;

    if (positionKind == 8) {
        memcpy(screen, point, sizeof(int) * 4);
        screen[0] += 0x100;
        screen[1] += 0xE0;
        screen[2] = depth << 8;
        return 1;
    }
    camera = x3_xglStudioGetActiveCamera();
    scaleKeys = x3_sefGetRequestKeys();
    scheduler = x3_sefGetNowScheduler();
    viewMatrix = &camera->volume[0].viewMatrix;
    schedulerEffectFlag = scheduler != 0 ? scheduler->flags & 0x1000000 : 0;
    useLocalMatrix = localMatrix != 0 && (positionKind & 0x100);
    /* vitof0 on every lane, then the xyz scale by 0.01 */
    scaledPoint.x = (float)point[0];
    scaledPoint.y = (float)point[1];
    scaledPoint.z = (float)point[2];
    scaledPoint.w = (float)point[3];
    scaledPoint.x = scaledPoint.x * 0.01f;
    scaledPoint.y = scaledPoint.y * 0.01f;
    scaledPoint.z = scaledPoint.z * 0.01f;
    scaledPoint.w = 1.0f;
    x3_sefGetCameraPos(&cameraPos.m);
    x3_MMathMulMatrix(&modelView.m, viewMatrix, &cameraPos.m);
    if (useLocalMatrix) {
        x3_MMathApplyMatrix(&worldPos, localMatrix, &scaledPoint);
    } else {
        x3_sefGetPosition(&worldPos, &scaledPoint, positionKind);
    }
    if (scheduler != 0) {
        if (usePartTransform) {
            SefPartTransform *partTransform = &x3_gSdvCameraPartTransform;

            x3_sefInitPartTransform(partTransform, positionKind, scaleKeys->source, scaleKeys->target);
            if (schedulerEffectFlag) {
                x3_sefBuildEffectMatrix(&scheduler->rotation, &scheduler->position, &scheduler->scale, &effectMatrix.m);
            }
            if (useLocalMatrix) {
                /* the translation row of localMatrix with w 1 becomes the part's position and matrix row */
                memcpy(&partTransform->position, (*localMatrix)[3], sizeof(Vector4));
                partTransform->position.w = 1.0f;
                partTransform->matrixRows[3] = partTransform->position;
            }
            if (partTransform->scaled != 0) {
                sdvSubXYZ(&worldPos, &worldPos, &partTransform->position);
                if (schedulerEffectFlag) {
                    x3_sefApplyMatrixVector(&worldPos, &effectMatrix.m, &worldPos);
                    sdvAddXYZ(&partTransform->matrixRows[3], &partTransform->matrixRows[3], &effectMatrix.rows[3]);
                }
                x3_MMathMulMatrix(&cameraPos.m, viewMatrix, &partTransform->matrix);
                x3_MMathScaleMatrixRotS(&modelView.m, &modelView.m, partTransform->scale);
                viewMatrix = &cameraPos.m;
            }
        } else if (schedulerEffectFlag) {
            sdvAddXYZ(&worldPos, &worldPos, &scheduler->position);
            x3_MMathScaleMatrix(&modelView.m, &modelView.m, &scheduler->scale);
        }
    }
    x3_MMathApplyMatrix(&modelView.rows[3], viewMatrix, &worldPos);
    if (x3_MMathRotTransPersClip((Vector4 *)screen, camera, &modelView.m, &x3_gSdvOriginPoint) != 0) {
        return 0;
    }
    memcpy(&size, screenSize, sizeof(size));
    x3_MMathRotTransPersClip((Vector4 *)secondVertex, camera, &modelView.m, &size);
    screenSize[0] = abs(screen[0] - secondVertex[0]) >> 4;
    screenSize[1] = abs(screen[1] - secondVertex[1]) >> 4;
    {
        int frameWidth = x3_gRenderStateBlock.frame_width;
        int projectedX = screen[0] >> 4;

        /* PORT: all callers feed 512-wide filter.c space stretched via ZR_ANCHOR_FILL; remap wide
         * projected X back into [0 .. 512] so off-center impacts are not displaced horizontally twice. */
        if (frameWidth > ZR_GAME_WIDTH) {
            screen[0] = ((projectedX - (2048 - frameWidth / 2)) * ZR_GAME_WIDTH) / frameWidth;
        } else {
            screen[0] = projectedX - 0x700;
        }
    }
    screen[1] = (screen[1] >> 4) - 0x720;
    if (depth != 0) {
        screen[2] += depth << 8;
        if (screen[2] > 0xF00000) {
            screen[2] = 0xF00000;
        }
    }
    return 1;
}

/* Clears every special record and the gif mode hook state. */
void x3_sdvResetSpecialWork(void) {
    memset(x3_gSdvSpecialRecords, 0, sizeof(x3_gSdvSpecialRecords));
    x3_gifStateClearModeHook();
}

/* The first special record from 1 whose table is null, or 0 when all are taken. */
int x3_sdvFindFreeSpecialWork(void) {
    int freeSpecialSlot;

    for (freeSpecialSlot = 1; freeSpecialSlot < SDV_SPECIAL_COUNT; freeSpecialSlot++) {
        if (x3_gSdvSpecialRecords[freeSpecialSlot].table == 0) {
            return freeSpecialSlot;
        }
    }
    return 0;
}

/* Clears the record of one special slot; slot 0 is kept. */
void x3_sdvClearSpecialRecord(int specialSlot) {
    if (specialSlot > 0) {
        memset(&x3_gSdvSpecialRecords[specialSlot], 0, sizeof(SdvSpecialRecord));
    }
}

/* The special record of an id, or null when the id is out of range. */
static inline SdvSpecialRecord *specialRecordAt(int id) {
    if ((unsigned int)id >= SDV_SPECIAL_COUNT) {
        return 0;
    }
    return &x3_gSdvSpecialRecords[id];
}

/* Gives back the special records of an owner: each id above zero releases its slot when the record still plays,
   then the id and its channel are cleared. */
void x3_sdvReleaseOwnerSpecials(SdvSlotOwner *owner) {
    int i;

    if (owner == 0 || owner->sequence.keys == 0) {
        return;
    }
    i = 0;
    if (owner->sequence.position <= 0) {
        return;
    }
    do {
        int id = owner->specialIds[i];

        if (id > 0) {
            SdvSpecialRecord *record = specialRecordAt(id);

            if (record->table != 0) {
                record->table = 0;
                x3_slotReleaseChecked(owner->channels[i], 1);
                x3_sdvClearSpecialRecord(id);
            }
            owner->specialIds[i] = 0;
            owner->channels[i] = 0;
        }
        i++;
        if (i >= owner->sequence.position) {
            break;
        }
    } while (i < 6);
}

Matrix4 *x3_sefResolveKindPoint(Vector4 *dest, const Vector4 *sourcePoint, int kind);
void x3_sefGetEmissionOffset(Vector4 *dest, const Vector4 *params, const Vector4 *source, int kind);
extern const Matrix4 x3_MMathUnitMatrix;

/* Fills the matrix and the integer vector of a special record from its key table: the matrix is the table's, or the
   unit matrix when the table has none; transform 0x16 clears the vector. */
void x3_sdvSetupEffectEntry(SdvSpecialRecord *record) {
    AlignedVector4 transformed;
    AlignedVector4 keyVector;
    int transform;
    int tableSelector;
    Matrix4 *tableMatrix;

    record->keyIndex = 0;
    record->windowed = 0;
    record->time = 0.0f;
    if (record->table != 0) {
        tableSelector = record->table->mode;
        transform = record->table->transform;
        tableMatrix = x3_sefResolveKindPoint(&keyVector, &x3_gSdvOriginPoint, tableSelector);
        if (tableMatrix != 0) {
            record->windowed = 1;
            memcpy(record->matrix, *tableMatrix, sizeof(Matrix4));
        } else {
            record->windowed = 0;
            memcpy(record->matrix, x3_MMathUnitMatrix, sizeof(Matrix4));
        }
        if (transform != 0x16) {
            keyVector.x = record->table->vector[0];
            keyVector.y = record->table->vector[1];
            keyVector.z = record->table->vector[2];
            x3_sefGetEmissionOffset(&transformed, &keyVector, 0, transform);
            /* vftoi0 on every lane */
            record->offset[0] = (int)transformed.x;
            record->offset[1] = (int)transformed.y;
            record->offset[2] = (int)transformed.z;
            record->offset[3] = (int)transformed.w;
        } else {
            x3_sefMemZero(record->offset, 16);
        }
    }
}

#define SDV_LERP(start, end, fraction)                                                                                 \
    ((end) == (start) ? (float)(start) : (float)((end) - (start)) * (fraction) + (float)(start))

/* Steps the key segment of a special track to its new time and interpolates its current key. Returns the id while the
   track plays; releases the slot (and returns 0) once the track has run past its last key. */
int x3_sdvStepSpecialTrack(signed char id, signed char slot) {
    SdvSpecialRecord *track;
    const SdvKeyframe *key;
    const SdvKeyframe *nextKey;
    const SdvKeyframe *trailingKey;
    float fraction;
    int i;

    track = specialRecordAt(id);
    if (track == 0 || track->table == 0) {
        return id;
    }
    key = &track->table->keys[track->keyIndex];
    nextKey = key + 1;
    trailingKey = nextKey;
    if (key->frame != 0x1000 && (key->frame == 0x2000 || !(track->time < (float)key->frame))) {
        if (nextKey->frame != 0x2000 && track->time >= (float)key->frame && nextKey->frame >= 0x1000) {
            track->table = 0;
            goto slotReleasePath;
        }
        if (key->frame == 0x2000 && nextKey->frame >= 0x1000) {
            track->key = *key;
            track->key.frame = 0;
        } else if (key->frame != nextKey->frame) {
            fraction = zgs_console_div((track->time - (float)key->frame), (float)(nextKey->frame - key->frame));
            for (i = 0; i < 15; i++) {
                track->key.components[i] = (short)(int)SDV_LERP(key->components[i], nextKey->components[i], fraction);
            }
        }
    }
    if (!(track->time < 4096.0f) || key->frame == 0x2000) {
        return id;
    }
    track->time = (float)(int)((track->time + x3_sefKeyframeStepBlock.recordStep + 0.0001f) * 1000.0f) / 1000.0f;
    if (track->time >= (float)nextKey->frame) {
        goto advanceSegment;
    releaseTrack:
        track->table = 0;
    slotReleasePath:
        x3_slotReleaseChecked(slot, 0);
        x3_sdvClearSpecialRecord(id);
        return 0;
    advanceSegment:
        track->keyIndex++;
        nextKey++;
        if (trailingKey->frame != 0x2000 && track->time >= (float)trailingKey->frame && nextKey->frame >= 0x1000) {
            goto releaseTrack;
        }
        trailingKey++;
        if (track->time >= (float)nextKey->frame) {
            goto advanceSegment;
        }
    }
    return id;
}

typedef signed char s8;

typedef int s32;

int x3_sdvFindFreeSpecialWork(void);
int x3_sdvCheckSeqKey(SdvSequence *sequence);

/* Keeps the special records of a sequence owner fed: each key that comes due takes a free record and starts its
   effect, then every owned record is stepped by sdvStepSpecialTrack. base is the script base of the key lookup. */
void x3_sdvFeedOwnerSpecials(SdvSlotOwner *owner, const void *base) {
    s32 i;
    u32 sequenceTime;

    if (owner == 0 || owner->sequence.keys == 0) {
        return;
    }
    sequenceTime = x3_sdvStepSequence(&owner->sequence);
    while (sequenceTime < 0x1000) {
        for (i = 0; i < 6; i++) {
            if (owner->specialIds[i] <= 0) {
                owner->specialIds[i] = x3_sdvFindFreeSpecialWork();
                owner->channels[i] = 0;
                if (owner->specialIds[i] > 0) {
                    SdvSpecialRecord *record = specialRecordAt(owner->specialIds[i]);

                    record->table = x3_scGetImmAdrImmIdx2(
                        base, (unsigned short *)(owner->sequence.keys + sequenceTime * owner->sequence.stride), 1);
                    x3_sdvSetupEffectEntry(record);
                    break;
                }
            }
        }
        if (i == 6) {
            break;
        }
        sequenceTime = x3_sdvCheckSeqKey(&owner->sequence);
    }
    for (i = 0; i < owner->sequence.position; i++) {
        if (i >= 6) {
            break;
        }
        owner->specialIds[i] = x3_sdvStepSpecialTrack(owner->specialIds[i], owner->channels[i]);
    }
}

extern s32 x3_gSefRecordKeyLatch;

/* 1 while the effect key of the running record (latched in gSefRecordKeyLatch by sefRunEffectRecords, so not an
 * address) lies in the window 0x1013FFFF < key <= 0x1014D003, else 0. */
s32 x3_sdvEffectKeyInWindow(void) {
    s32 keyIsInWindow;

    keyIsInWindow = 0;
    if (x3_gSefRecordKeyLatch <= 0x1014D003) {
        keyIsInWindow = x3_gSefRecordKeyLatch > 0x1013FFFF;
    }
    return keyIsInWindow;
}

extern short x3_gSdvSizeThresholds[];
void x3_sefGetMatrixPoint(Vector4 *destination, Vector4 *source, int mode);
XglCamera *x3_xglStudioSelectGetActiveCamera(int index);

/* The setup words of a slot event are integers: the effect record of the event goes in as its index plus one (0 for
 * none). The original stored the record's address in the word. */
static int sdvSetupWordOfRecord(const SefEffectRecord *record) {
    if (record == 0) {
        return 0;
    }
    return (int)(record - x3_sefGetScheduler()) + 1;
}

SefEffectRecord *x3_sdvSetupWordRecord(int word) {
    if (word <= 0) {
        return 0;
    }
    return &x3_sefGetScheduler()[word - 1];
}

/* Normalizes direction in place through MMathNormalizeVector2. */
static inline void normalizeInPlace(Vector4 *direction) {
    x3_MMathNormalizeVector2(direction, direction);
}

/* The origin point (0,0,0,1) of the perspective clip and of the table transform. */
const AlignedVector4 x3_gSdvOriginPoint = {0.0f, 0.0f, 0.0f, 1.0f};

/* SdvSlotData.mode: the event arguments are absolute coordinates, not scaled to the located target. */
#define SDV_ALTER_MODE_SINGLE 8

/* SdvSlotEntry.frame: the effectEntry is always due. */
#define SDV_ENTRY_ALWAYS_DUE 0x2000

/* Starts (update == 0) or updates the slot effect of one event: decodes the opcode's arguments into the setup words
   and hands them to the slot system; slot receives the slot number. */
void x3_sdvApplySlotEvent(signed char *slot, SdvSpecialRecord *event, int update) {
    int position[4];
    int located[4];
    float scale[4];
    int setup[15];
    AlignedVector4 vector;
    Matrix4 matrix;
    double percentScale;
    const SdvKeyTable *effectData;
    const SdvKeyframe *dueEntry;
    const SdvKeyframe *effectEntries;
    short *eventArgs;
    int opcode;
    int targetId;
    int argumentMode;
    Matrix4 *window;
    int sizeOrDepth;
    unsigned int tableIndex;
    int schedulerBit22;
    int depth;
    unsigned long long *studioBlock;
    unsigned short kindWord;
    int windowActive;
    XglCamera *camera;

    if (event == 0) {
        return;
    }
    effectData = event->table;
    if (effectData == 0) {
        return;
    }
    effectEntries = effectData->keys;
    kindWord = effectData->kind;
    eventArgs = event->args;
    dueEntry = &effectEntries[event->keyIndex];
    argumentMode = effectData->mode;
    opcode = kindWord & 0xFF;
    targetId = (short)kindWord >> 8;
    windowActive = x3_sdvEffectKeyInWindow();
    if (event->windowed != 0 && windowActive != 0) {
        window = &event->matrix;
    } else {
        window = 0;
    }
    memset(setup, 0, sizeof(setup));
    if (dueEntry->frame != SDV_ENTRY_ALWAYS_DUE && (float)dueEntry->frame > event->time) {
        return;
    }
    Vu0SetOrigin(position);

    switch (opcode) {
    case 4:
        setup[0] = eventArgs[1];
        setup[1] = eventArgs[2];
        setup[2] = eventArgs[3];
        setup[3] = eventArgs[4];
        setup[4] = eventArgs[5];
        setup[5] = eventArgs[6];
        setup[6] = eventArgs[7];
        setup[7] = eventArgs[8];
        break;
    case 5:
        setup[0] = (unsigned short)eventArgs[1] << 8;
        setup[1] = eventArgs[2] + 0x100;
        setup[2] = eventArgs[3] + 0xE0;
        setup[3] = eventArgs[4];
        setup[4] = eventArgs[5];
        sizeOrDepth = 1;
        for (tableIndex = 0; tableIndex < 9; tableIndex++) {
            if (x3_gSdvSizeThresholds[tableIndex] >= eventArgs[6]) {
                sizeOrDepth = x3_gSdvSizeThresholds[tableIndex];
                break;
            }
        }
        setup[5] = sizeOrDepth;
        setup[6] = eventArgs[7];
        setup[7] = eventArgs[8];
        setup[8] = eventArgs[9];
        setup[9] = eventArgs[10];
        setup[10] = eventArgs[11];
        break;
    case 6:
        setup[0] = (unsigned short)eventArgs[1] << 8;
        setup[1] = eventArgs[2] + 0x100;
        setup[2] = eventArgs[3] + 0xE0;
        setup[3] = eventArgs[4];
        setup[4] = eventArgs[5];
        setup[5] = eventArgs[6];
        setup[6] = eventArgs[7];
        setup[7] = eventArgs[8];
        break;
    case 9:
        setup[0] = eventArgs[1];
        setup[1] = eventArgs[2];
        setup[2] = eventArgs[3];
        setup[3] = eventArgs[4];
        setup[4] = eventArgs[5];
        break;
    case 29:
        setup[0] = eventArgs[1];
        setup[1] = eventArgs[2];
        setup[2] = eventArgs[3];
        setup[3] = eventArgs[4];
        setup[4] = eventArgs[5];
        setup[5] = eventArgs[6];
        break;
    case 12:
        position[0] = eventArgs[2] + event->offset[0];
        position[1] = eventArgs[3] + event->offset[1];
        position[2] = eventArgs[4] + event->offset[2];
        Vu0SetOrigin(scale);
        scale[0] = 5.12f;
        scale[1] = 4.48f;
        if (x3_sdvProjectEffectPoint(located, position, argumentMode, (unsigned short)eventArgs[1], scale, targetId,
                                     window) != 0) {
            setup[0] = located[2];
            setup[1] = located[0];
            setup[2] = located[1];
            setup[3] = eventArgs[5];
            setup[4] = eventArgs[6];
            setup[5] = eventArgs[7];
            setup[6] = eventArgs[8];
        }
        break;
    case 38:
        position[0] = eventArgs[2] + event->offset[0];
        position[1] = eventArgs[3] + event->offset[1];
        position[2] = eventArgs[4] + event->offset[2];
        Vu0SetOrigin(scale);
        scale[0] = 100.0f;
        scale[1] = 100.0f;
        if (x3_sdvProjectEffectPoint(located, position, argumentMode, (unsigned short)eventArgs[1], scale, targetId,
                                     window) != 0) {
            float factor = scale[0] * 0.0001f;

            setup[0] = located[2];
            setup[1] = located[0];
            setup[2] = located[1];
            if (argumentMode == SDV_ALTER_MODE_SINGLE) {
                setup[3] = eventArgs[5];
                setup[4] = eventArgs[6];
                setup[5] = eventArgs[7];
            } else {
                setup[3] = eventArgs[5] * factor;
                setup[4] = eventArgs[6];
                setup[5] = eventArgs[7] * factor;
            }
            setup[6] = eventArgs[8];
            setup[7] = eventArgs[9];
            setup[8] = eventArgs[9];
            setup[9] = eventArgs[11];
            setup[10] = eventArgs[12];
            setup[11] = eventArgs[13];
        }
        break;
    case 14:
        vector.x = eventArgs[2] + event->offset[0];
        vector.y = eventArgs[3] + event->offset[1];
        vector.z = eventArgs[4] + event->offset[2];
        vector.w = 1.0f;
        normalizeInPlace(&vector);
        x3_xglVectorScaleXYZ(&vector, &vector, eventArgs[5]);
        camera = x3_xglStudioSelectGetActiveCamera(0);
        x3_sefGetMatrixPoint(&vector, &vector, argumentMode);
        vector.w = 1.0f;
        x3_xglMatrixUnit(matrix);
        x3_xglMatrixRotY(matrix, matrix, camera->travel.rotation.y);
        x3_xglMatrixRotX(matrix, matrix, camera->travel.rotation.x);
        x3_xglMatrixRotZ(matrix, matrix, camera->travel.rotation.z);
        x3_MMathInvertAffineMatrix(&matrix, matrix[0]);
        x3_xglVectorMulMat(&vector, matrix, &vector);
        setup[0] = (unsigned short)eventArgs[1] << 8;
        setup[1] = vector.x;
        setup[2] = vector.y;
        setup[5] = eventArgs[6];
        setup[6] = eventArgs[7];
        setup[7] = eventArgs[8];
        break;
    case 13:
        position[0] = eventArgs[2] + event->offset[0];
        position[1] = eventArgs[3] + event->offset[1];
        position[2] = eventArgs[4] + event->offset[2];
        Vu0SetOrigin(scale);
        scale[0] = 100.0f;
        scale[1] = 100.0f;
        if (x3_sdvProjectEffectPoint(located, position, argumentMode, (unsigned short)eventArgs[1], scale, targetId,
                                     window) != 0) {
            float factor = scale[0] * 0.0001f;

            setup[0] = located[2];
            setup[1] = located[0];
            setup[2] = located[1];
            if (argumentMode == SDV_ALTER_MODE_SINGLE) {
                setup[3] = eventArgs[5];
                setup[4] = eventArgs[6];
                setup[5] = eventArgs[7];
                setup[7] = eventArgs[9];
            } else {
                setup[3] = eventArgs[5] * factor;
                setup[4] = eventArgs[6] * factor;
                setup[5] = eventArgs[7] * factor;
                setup[7] = eventArgs[9] * factor;
            }
            setup[6] = eventArgs[8];
            setup[8] = eventArgs[10];
            setup[9] = eventArgs[11];
            setup[10] = eventArgs[12];
            setup[11] = eventArgs[13];
            setup[12] = eventArgs[14];
            setup[13] = eventArgs[15];
        }
        break;
    case 17:
    case 18:
        position[0] = eventArgs[2] + event->offset[0];
        position[1] = eventArgs[3] + event->offset[1];
        position[2] = eventArgs[4] + event->offset[2];
        Vu0SetOrigin(scale);
        scale[0] = 100.0f;
        scale[1] = 100.0f;
        if (x3_sdvProjectEffectPoint(located, position, argumentMode, (unsigned short)eventArgs[1], scale, targetId,
                                     window) != 0) {
            float factor = scale[0] * 0.0001f;

            setup[0] = located[2];
            setup[1] = located[0];
            setup[2] = located[1];
            if (argumentMode == SDV_ALTER_MODE_SINGLE) {
                setup[3] = eventArgs[5];
                setup[4] = eventArgs[6];
                setup[5] = eventArgs[7];
                setup[6] = eventArgs[8];
                setup[7] = eventArgs[9];
            } else {
                setup[3] = eventArgs[5] * factor;
                setup[4] = eventArgs[6] * factor;
                setup[5] = eventArgs[7] * factor;
                setup[6] = eventArgs[8] * factor;
                setup[7] = eventArgs[9] * factor;
            }
            setup[8] = eventArgs[10];
            setup[9] = eventArgs[11];
            setup[10] = eventArgs[12];
        }
        break;
    case 20:
        setup[0] = (unsigned short)eventArgs[1] << 8;
        setup[1] = eventArgs[2];
        setup[2] = eventArgs[3];
        setup[3] = eventArgs[4];
        setup[4] = eventArgs[5];
        setup[5] = eventArgs[6];
        setup[6] = eventArgs[7];
        setup[7] = eventArgs[8];
        break;
    case 25:
        setup[0] = eventArgs[1] + event->offset[0];
        setup[1] = eventArgs[2] + event->offset[1];
        if (argumentMode == SDV_ALTER_MODE_SINGLE) {
            sizeOrDepth = (unsigned short)eventArgs[3] << 8;
        } else {
            sizeOrDepth = eventArgs[3] + event->offset[2];
        }
        setup[2] = sizeOrDepth;
        setup[3] = eventArgs[4];
        setup[4] = eventArgs[5];
        setup[5] = eventArgs[6];
        setup[6] = eventArgs[7];
        setup[7] = eventArgs[8];
        setup[8] = eventArgs[9];
        setup[9] = eventArgs[10];
        setup[10] = eventArgs[11] | (eventArgs[12] << 8) | (eventArgs[13] << 16) | (eventArgs[14] << 24);
        setup[11] = argumentMode | (targetId << 16);
        setup[12] = sdvSetupWordOfRecord(x3_sefGetNowScheduler());
        setup[14] = eventArgs[15];
        break;
    case 27:
        setup[0] = eventArgs[1] + event->offset[0];
        setup[1] = eventArgs[2] + event->offset[1];
        if (argumentMode == SDV_ALTER_MODE_SINGLE) {
            depth = (unsigned short)eventArgs[3] << 8;
        } else {
            depth = eventArgs[3] + event->offset[2];
        }
        setup[2] = depth;
        setup[3] = eventArgs[4];
        setup[4] = eventArgs[5];
        setup[5] = eventArgs[6];
        setup[6] = eventArgs[7];
        setup[7] = eventArgs[8];
        setup[8] = eventArgs[9];
        setup[9] = eventArgs[10];
        setup[10] = eventArgs[11];
        setup[11] = eventArgs[12] | (eventArgs[13] << 16);
        setup[12] = eventArgs[14];
        setup[13] = argumentMode | (targetId << 16);
        setup[14] = sdvSetupWordOfRecord(x3_sefGetNowScheduler());
        break;
    case 21:
        setup[0] = (unsigned short)eventArgs[1] << 8;
        setup[1] = eventArgs[2];
        setup[2] = eventArgs[3];
        setup[3] = eventArgs[4];
        break;
    case 37:
        setup[0] = (unsigned short)eventArgs[1] << 8;
        setup[1] = eventArgs[2];
        setup[2] = eventArgs[3];
        break;
    case 22:
        position[0] = eventArgs[2] + event->offset[0];
        position[1] = eventArgs[3] + event->offset[1];
        position[2] = eventArgs[4] + event->offset[2];
        Vu0SetOrigin(scale);
        percentScale = 0.01;
        scale[0] = ZGS_DOUBLE_TO_FLOAT(eventArgs[6] * percentScale);
        scale[1] = ZGS_DOUBLE_TO_FLOAT(eventArgs[7] * percentScale);
        if (x3_sdvProjectEffectPoint(located, position, argumentMode, (unsigned short)eventArgs[1], scale, targetId,
                                     window) != 0) {
            setup[0] = located[2];
            setup[1] = eventArgs[8];
            setup[2] = eventArgs[9];
            setup[3] = eventArgs[10];
            setup[4] = eventArgs[11];
            setup[5] = eventArgs[12];
            setup[6] = eventArgs[13];
            setup[7] = eventArgs[5];
            setup[8] = located[0];
            setup[9] = located[1];
            if (argumentMode == SDV_ALTER_MODE_SINGLE) {
                setup[10] = eventArgs[6];
                setup[11] = eventArgs[7];
            } else {
                setup[10] = scale[0];
                setup[11] = scale[1];
            }
        }
        break;
    case 19:
    case 23:
        setup[0] = (unsigned short)eventArgs[1] << 8;
        setup[1] = eventArgs[2];
        setup[2] = eventArgs[3];
        setup[3] = eventArgs[4];
        setup[4] = eventArgs[5];
        setup[5] = eventArgs[6];
        setup[6] = eventArgs[7];
        break;
    case 11:
    case 24:
        setup[0] = (unsigned short)eventArgs[1] << 8;
        setup[1] = eventArgs[2];
        setup[2] = eventArgs[3];
        setup[3] = eventArgs[4];
        setup[4] = eventArgs[5];
        setup[5] = eventArgs[6];
        setup[6] = eventArgs[7];
        setup[7] = eventArgs[8];
        setup[8] = eventArgs[9];
        break;
    case 26:
        position[0] = eventArgs[2] + event->offset[0];
        position[1] = eventArgs[3] + event->offset[1];
        position[2] = eventArgs[4] + event->offset[2];
        Vu0SetOrigin(scale);
        percentScale = 0.01;
        scale[0] = ZGS_DOUBLE_TO_FLOAT(eventArgs[5] * percentScale);
        scale[1] = ZGS_DOUBLE_TO_FLOAT(eventArgs[6] * percentScale);
        if (x3_sdvProjectEffectPoint(located, position, argumentMode, (unsigned short)eventArgs[1], scale, targetId,
                                     window) != 0) {
            setup[0] = located[2];
            setup[1] = located[0];
            setup[2] = located[1];
            if (argumentMode == SDV_ALTER_MODE_SINGLE) {
                setup[3] = eventArgs[5];
                setup[4] = eventArgs[6];
            } else {
                setup[3] = scale[0];
                setup[4] = scale[1];
            }
            setup[5] = eventArgs[7];
            setup[6] = eventArgs[8];
            setup[7] = eventArgs[9];
            setup[8] = eventArgs[10];
        }
        break;
    default: return;
    }

    /* copies bit 22 of the scheduler flags into bit 32 of studio block word 5 */
    studioBlock = (unsigned long long *)x3_gSbStudioBlock;
    if (x3_sefGetNowScheduler() != 0) {
        schedulerBit22 = (x3_sefGetNowScheduler()->flags >> 22) & 1;
    } else {
        schedulerBit22 = 0;
    }
    studioBlock[5] = (studioBlock[5] & ~((unsigned long long)1 << 32)) | ((unsigned long long)schedulerBit22 << 32);
    if (update != 0) {
        *slot = x3_slotUpdateMode1(*slot, opcode, setup);
    } else {
        *slot = x3_slotSetupMode0(*slot, opcode, setup);
    }
}

/* Starts the slot effects of an owner: each of its first six entries names a special record (its event) and the slot
   that plays it; an id out of range starts nothing. */
void x3_sdvStartSlotEvents(SdvSlotOwner *list) {
    int i;

    for (i = 0; i < list->sequence.position && i < 6; i++) {
        x3_sdvApplySlotEvent(&list->channels[i], specialRecordAt(list->specialIds[i]), 0);
    }
}

/* One key row of an alter sequence (in the loaded effect file). */
typedef struct SdvAlterEvent {
    unsigned char unmodeled_00[2];
    short life;               /* +0x02 */
    unsigned short mode;      /* +0x04 low nibble the mode, high 12 bits the follow flag */
    unsigned short blend;     /* +0x06 */
    unsigned short rgba[4];   /* +0x08 */
    unsigned short parts[2];  /* +0x10 */
    short maxSamples;         /* +0x14 */
    unsigned short shrink;    /* +0x16 */
    short imageFrames;        /* +0x18 */
    short length;             /* +0x1A */
    short images[2][2];       /* +0x1C */
    float ringSpacing;        /* +0x24 */
    float height;             /* +0x28 */
    unsigned short spread;    /* +0x2C */
    unsigned short spin;      /* +0x2E */
    unsigned short timeBase;  /* +0x30 */
    unsigned short timeStep;  /* +0x32 */
    short minDelta;           /* +0x34 in 1/1000 */
    unsigned short driftMode; /* +0x36 */
    float drift;              /* +0x38 downward drift per step (times 0.01 in the request) */
    short scriptEntry;        /* +0x3C */
} SdvAlterEvent;

/* One point of an alter ring. */
typedef union SdvAlterPoint {
    AlignedVector4 vector;
    float f[4];
} SdvAlterPoint;

/* One alter record (0xE70 bytes on the console; sdvInitAlter zeroes all of it). */
typedef struct SdvAlter {
    AlignedVector4 orientation; /* +0x000: the rotation of the trailing ring, a quaternion */
    union {
        Matrix4 matrix; /* +0x010 */
        AlignedVector4 matrixRows[4];
    };
    SdvAlterPoint points[2][64];     /* +0x050: two 64-point rings */
    AlignedVector4 quats[33];        /* +0x850: heading quaternions, newest first */
    AlignedVector4 heading;          /* +0xA60 */
    AlignedVector4 lastDelta;        /* +0xA70 */
    AlignedVector4 position;         /* +0xA80 */
    AlignedVector4 previousPosition; /* +0xA90 */
    SdvAlterRequest request;         /* +0xAA0 */
    float texturePhases[64];         /* +0xB08 */
    float progress;                  /* +0xC08 */
    float angles[32];                /* +0xC0C */
    unsigned char unmodeled_C8C[4];
    float radii[32]; /* +0xC90 */
    unsigned char unmodeled_D10[4];
    float driftValues[64];                 /* +0xD14 */
    short frame;                           /* +0xE14: the samples drawn */
    unsigned short index;                  /* +0xE16: the point written this step */
    unsigned short active;                 /* +0xE18 */
    unsigned short wrapped;                /* +0xE1A */
    short serial;                          /* +0xE1C */
    signed char specialSlot;               /* +0xE1E: the special record sdvClearSpecialRecord clears */
    signed char ownedSlot;                 /* +0xE1F: the slot of the special record's event */
    unsigned char segmentSubdivisions[64]; /* +0xE20: Hermite sub steps per segment */
    signed char effectTarget;              /* +0xE60: the partArg argument of sdvAllocAlter */
} SdvAlter;

SdvAlter x3_gSdvAlters[SDV_ALTER_COUNT];

/*
 * PORT: the trails between two logic frames (see sefShowBegin in seft.c). A trail takes a sample per logic frame. A
 * picture at the part r below 1 draws the newest sample r of the way from the sample before it, and, when the step
 * kept the count of samples, the oldest drawn one r of the way from the sample that the step dropped, which stays
 * in the ring behind it. A trail that follows a part moves with the place of its matrix. The samples are given back
 * after the draw.
 */
#define SDV_ALTER_POINT_COUNT 64
#define SDV_ALTER_STEP_CUT 24.0f

typedef struct SdvAlterShow {
    unsigned long long logic; /* the logic frame kept last, SEF_SHOW_NONE for none */
    unsigned short index;     /* the alter's index and sample count as kept */
    short frame;
    unsigned char head; /* the picture may move the newest sample */
    unsigned char tail; /* and the oldest drawn one */
    unsigned char put;  /* 1: the head is the picture's now, 2: the tail */
    unsigned char matrixValid;
    unsigned char matrixPaired;
    unsigned char matrixPut;
    float matrixMove;
    Matrix4 matrixStart; /* a trail that follows a part: its full placement matrix */
    Matrix4 matrixEnd;
    Matrix4 matrixShown;
    Vector4 headSaved[2];
    Vector4 headShown[2];
    Vector4 tailSaved[2];
    Vector4 tailShown[2];
} SdvAlterShow;

static SdvAlterShow sdvAlterShow[SDV_ALTER_COUNT];

static float sdvAlterMatrixDistance(const float a[4], const float b[4]) {
    float dx = a[0] - b[0];
    float dy = a[1] - b[1];
    float dz = a[2] - b[2];

    return zgs_console_sqrt(dx * dx + dy * dy + dz * dz);
}

static void sdvAlterShowKeep(int i, unsigned long long logic) {
    SdvAlter *alter = &x3_gSdvAlters[i];
    SdvAlterShow *show = &sdvAlterShow[i];
    int paired;

    if (alter->active == 0) {
        show->logic = SEF_SHOW_NONE;
        show->matrixValid = 0;
        show->matrixPaired = 0;
        show->matrixPut = 0;
        show->matrixMove = 0.0f;
        return;
    }
    paired = show->logic != SEF_SHOW_NONE && show->logic + 1 == logic;
    show->head = 0;
    show->tail = 0;
    if (alter->request.follow != 0) {
        if (paired && show->matrixValid) {
            const float move = sdvAlterMatrixDistance(show->matrixEnd[3], alter->matrix[3]);
            const float last = show->matrixPaired ? show->matrixMove : 0.0f;

            memcpy(show->matrixStart, show->matrixEnd, sizeof(Matrix4));
            if (move <= 2.0f * last + SDV_ALTER_STEP_CUT) {
                show->matrixPaired = 1;
                show->matrixMove = move;
            } else {
                show->matrixPaired = 0;
                show->matrixMove = 0.0f;
            }
        } else {
            show->matrixPaired = 0;
            show->matrixMove = 0.0f;
        }
        memcpy(show->matrixEnd, alter->matrix, sizeof(Matrix4));
        show->matrixValid = 1;
        show->matrixPut = 0;
    } else {
        show->matrixValid = 0;
        show->matrixPaired = 0;
        show->matrixPut = 0;
        show->matrixMove = 0.0f;
        if (paired && alter->index == ((show->index + 1) & (SDV_ALTER_POINT_COUNT - 1)) && alter->frame >= 2) {
            show->head = 1;
            show->tail = alter->frame == show->frame && alter->frame < SDV_ALTER_POINT_COUNT &&
                         (alter->wrapped != 0 || alter->index > alter->frame);
        }
    }
    show->logic = logic;
    show->index = alter->index;
    show->frame = alter->frame;
}

static void sdvAlterShowSample(Vector4 *sample, const Vector4 *from, float r) {
    sample->x = from->x + (sample->x - from->x) * r;
    sample->y = from->y + (sample->y - from->y) * r;
    sample->z = from->z + (sample->z - from->z) * r;
}

static int sdvAlterShowSame(const Vector4 *a, const Vector4 *b) {
    return memcmp(a, b, sizeof(float) * 3) == 0;
}

static void sdvAlterShowPut(int i, unsigned long long logic, float r) {
    SdvAlter *alter = &x3_gSdvAlters[i];
    SdvAlterShow *show = &sdvAlterShow[i];
    int newest = (alter->index - 1) & (SDV_ALTER_POINT_COUNT - 1);
    int j;

    show->put = 0;
    show->matrixPut = 0;
    if (alter->active == 0 || show->logic != logic) {
        return;
    }
    if (alter->request.follow != 0) {
        if (show->matrixPaired && r < 1.0f && memcmp(alter->matrix, show->matrixEnd, sizeof(Matrix4)) == 0 &&
            memcmp(show->matrixStart, show->matrixEnd, sizeof(Matrix4)) != 0) {
            x3_XenoActorStepMatrixAt(alter->matrix, show->matrixStart, show->matrixEnd, r);
            memcpy(show->matrixShown, alter->matrix, sizeof(Matrix4));
            show->matrixPut = 1;
        }
        return;
    }
    if (show->head && alter->index == show->index && alter->frame == show->frame) {
        for (j = 0; j < 2; j++) {
            Vector4 *sample = &alter->points[j][newest].vector;

            show->headSaved[j] = *sample;
            sdvAlterShowSample(sample, &alter->points[j][(newest - 1) & (SDV_ALTER_POINT_COUNT - 1)].vector, r);
            show->headShown[j] = *sample;
        }
        show->put |= 1;
    }
    if (show->tail && alter->index == show->index && alter->frame == show->frame) {
        const int oldest = (newest - alter->frame + 1) & (SDV_ALTER_POINT_COUNT - 1);
        const int dropped = (newest - alter->frame) & (SDV_ALTER_POINT_COUNT - 1);

        for (j = 0; j < 2; j++) {
            Vector4 *sample = &alter->points[j][oldest].vector;

            show->tailSaved[j] = *sample;
            sdvAlterShowSample(sample, &alter->points[j][dropped].vector, r);
            show->tailShown[j] = *sample;
        }
        show->put |= 2;
    }
}

static void sdvAlterShowTake(int i) {
    SdvAlter *alter = &x3_gSdvAlters[i];
    SdvAlterShow *show = &sdvAlterShow[i];
    int newest = (alter->index - 1) & (SDV_ALTER_POINT_COUNT - 1);
    int j;

    if (show->matrixPut != 0) {
        if (memcmp(alter->matrix, show->matrixShown, sizeof(Matrix4)) == 0) {
            memcpy(alter->matrix, show->matrixEnd, sizeof(Matrix4));
        }
        show->matrixPut = 0;
    }
    /* The tail first: with two samples drawn the oldest one is the sample before the newest. */
    if (show->put & 2) {
        const int oldest = (newest - alter->frame + 1) & (SDV_ALTER_POINT_COUNT - 1);

        for (j = 0; j < 2; j++) {
            if (sdvAlterShowSame(&alter->points[j][oldest].vector, &show->tailShown[j])) {
                alter->points[j][oldest].vector = show->tailSaved[j];
            }
        }
    }
    if (show->put & 1) {
        for (j = 0; j < 2; j++) {
            if (sdvAlterShowSame(&alter->points[j][newest].vector, &show->headShown[j])) {
                alter->points[j][newest].vector = show->headSaved[j];
            }
        }
    }
    show->put = 0;
}

static void sdvAlterShowForget(int i) {
    sdvAlterShow[i].logic = SEF_SHOW_NONE;
    sdvAlterShow[i].put = 0;
    sdvAlterShow[i].matrixValid = 0;
    sdvAlterShow[i].matrixPaired = 0;
    sdvAlterShow[i].matrixPut = 0;
    sdvAlterShow[i].matrixMove = 0.0f;
}

void x3_sdvShowKeep(unsigned long long logic) {
    int i;

    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        sdvAlterShowKeep(i, logic);
    }
    x3_sdvFlareShowKeep(logic);
}

void x3_sdvShowPut(float r) {
    int i;

    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        if (sdvAlterShow[i].logic != SEF_SHOW_NONE) {
            sdvAlterShowPut(i, sdvAlterShow[i].logic, r);
        }
    }
    x3_sdvFlareShowPut(r);
}

void x3_sdvShowTake(void) {
    int i;

    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        sdvAlterShowTake(i);
    }
    x3_sdvFlareShowTake();
}

static unsigned int sdvShowChecks;

void x3_sdvShowAudit(unsigned long long logic, float reached) {
    int i;

    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        const SdvAlterShow *show = &sdvAlterShow[i];

        if (show->matrixPaired && show->logic != SEF_SHOW_NONE && show->logic + 1 == logic) {
            Matrix4 shown;
            float place;
            float turn = 0.0f;
            int row;
            int col;

            x3_XenoActorStepMatrixAt(shown, show->matrixStart, show->matrixEnd, reached >= 1.0f ? 1.0f : reached);
            for (row = 0; row < 3; row++) {
                for (col = 0; col < 3; col++) {
                    const float d = fabsf(shown[row][col] - show->matrixEnd[row][col]);

                    if (d > turn) {
                        turn = d;
                    }
                }
            }
            place = sdvAlterMatrixDistance(shown[3], show->matrixEnd[3]);
            if (fabsf(reached - 1.0f) > 1.0e-4f || place > 1.0e-3f || turn > 1.0e-4f) {
                x3_step_pose_mismatch(X3_STEP_POSE_EFFECT, 0x30000 + i, logic, reached, place, turn);
            }
            x3_step_pose_count(X3_STEP_POSE_EFFECT, ++sdvShowChecks);
        }
    }
    x3_sdvFlareShowAudit(logic, reached);
}

int x3_sdvAllocAlter(const SdvAlterRequest *alterRequest, const void *specialTag, int partArg);
int x3_sefGetLinkedFlag(int linkedPart);
extern unsigned short x3_gSdvLinkedPartsFirst[];
extern unsigned short x3_gSdvLinkedPartsSecond[];

/* Starts the alters of one sequence: each key of the sequence fills an SdvAlterRequest from its SdvAlterEvent and
   starts it through sdvAllocAlter. Keys whose first part is 321 or 322 start once per linked part of
   gSdvLinkedPartsFirst or gSdvLinkedPartsSecond instead. */
void x3_sdvStartSequenceAlters(SdvSequence *sequence, SdvSefRequest *sefRequest, int layer, int owner,
                               const void *scriptBase) {
    SdvAlterRequest alterRequest;
    SdvAlterEvent *keyEvent;
    SvTypeListEntry *imageItem;
    SvTypeListEntry *paletteItem;
    unsigned short *partIds;
    const SdvKeyTable *specialTable;
    int keyStep;
    int i;
    int partIndex;
    short imageIndex;
    short paletteIndex;
    int pixelStorage;
    unsigned short firstPartId;

    if (sequence == 0) {
        return;
    }
    if (sequence->keys == 0) {
        return;
    }
    for (keyStep = x3_sdvStepSequence(sequence); (unsigned int)keyStep < 4096; keyStep = x3_sdvCheckSeqKey(sequence)) {
        keyEvent = (SdvAlterEvent *)&sequence->keys[keyStep * sequence->stride];
        if (keyEvent->scriptEntry >= 0) {
            specialTable = x3_scGetImmAdrImmIdx2(scriptBase, (unsigned short *)&keyEvent->scriptEntry, 0);
        } else {
            specialTable = 0;
        }
        memset(&alterRequest, 0, sizeof(alterRequest));
        alterRequest.life = keyEvent->life;
        alterRequest.parts[0] = keyEvent->parts[0];
        alterRequest.actors = sefRequest->actors;
        alterRequest.parts[1] = keyEvent->parts[1];
        alterRequest.maxSamples = keyEvent->maxSamples > 64 ? 64 : keyEvent->maxSamples;
        alterRequest.shrink = keyEvent->shrink;
        alterRequest.mode = keyEvent->mode & 0xF;
        alterRequest.follow = (short)keyEvent->mode >> 4;
        alterRequest.blend = keyEvent->blend;
        alterRequest.rgba[0] = keyEvent->rgba[0];
        alterRequest.rgba[1] = keyEvent->rgba[1];
        alterRequest.rgba[2] = keyEvent->rgba[2];
        alterRequest.rgba[3] = keyEvent->rgba[3];
        alterRequest.imageFrames = keyEvent->imageFrames;
        alterRequest.length = keyEvent->length;
        alterRequest.layer = layer;
        alterRequest.owner = owner;
        alterRequest.spread = keyEvent->spread;
        alterRequest.ringSpacing = keyEvent->ringSpacing;
        alterRequest.spin = keyEvent->spin;
        alterRequest.height = keyEvent->height;
        alterRequest.timeBase = keyEvent->timeBase;
        alterRequest.timeStep = keyEvent->timeStep;
        alterRequest.minDelta = keyEvent->minDelta * 0.001f;
        alterRequest.drift = keyEvent->drift * 0.01f;
        alterRequest.driftMode = keyEvent->driftMode;
        if (alterRequest.follow != 0 && alterRequest.maxSamples > 32) {
            alterRequest.maxSamples = 32;
        }
        for (i = 0; i < 2; i++) {
            imageIndex = keyEvent->images[i][0];
            paletteIndex = keyEvent->images[i][1];
            if (imageIndex >= 0 && paletteIndex >= 0) {
                imageItem = x3_svGetImageListItem(layer, imageIndex);
                paletteItem = x3_svGetImageListItem(layer, paletteIndex);
                if (imageItem != 0 && paletteItem != 0) {
                    pixelStorage = imageItem->bitsPerPixel == 8 ? GS_PSMT8 : GS_PSMT4;
                    alterRequest.tex0[alterRequest.imageCount] =
                        svTextureWord(imageItem->basePointer, imageItem->bufferWidthPixels >> 6, pixelStorage,
                                      imageItem->textureWidthExponent, imageItem->textureHeightExponent, 1, 0,
                                      paletteItem->basePointer, 0, 0, 0, 1);
                    alterRequest.imageCount++;
                    alterRequest.layer = layer;
                }
            }
        }
        firstPartId = keyEvent->parts[0];
        if ((unsigned int)(firstPartId - 321) < 2) {
            partIds = (short)firstPartId == 321 ? x3_gSdvLinkedPartsFirst : x3_gSdvLinkedPartsSecond;
            for (partIndex = 0; partIds[partIndex] != 0; partIndex++) {
                if (x3_sefGetLinkedFlag(partIds[partIndex] - 257) != 0) {
                    alterRequest.parts[0] = partIds[partIndex];
                    x3_sdvAllocAlter(&alterRequest, specialTable, 0);
                }
            }
        } else {
            x3_sdvAllocAlter(&alterRequest, specialTable, 0);
        }
    }
}

/* Zeroes one alter record. */
void x3_sdvInitAlter(SdvAlter *alter) {
    x3_sefMemZero(alter, sizeof(*alter));
    if (alter >= x3_gSdvAlters && alter < x3_gSdvAlters + SDV_ALTER_COUNT) {
        sdvAlterShowForget((int)(alter - x3_gSdvAlters));
    }
}

extern int x3_sdvAlterSerial;
extern const AlignedVector4 x3_gSdvForwardAxis;
extern const AlignedVector4 x3_gSdvDefaultDelta;
extern const AlignedVector4 x3_gSdvSignFlipVector;
float x3_sefRandf(void);
void x3_sefNoiseNextVector(Vector4 *dest);
void x3_sefGetPartKindPoint(Vector4 *dest, unsigned char *partRef, int kind, int applyScale);

#define SDV_ALTER_RADIUS_RANDOM 0.1f
#define SDV_ALTER_RADIUS_UNIT 0.001f
#define SDV_ALTER_NOISE_ANGLE 0.17453292f
#define SDV_DEG_TO_RAD 0.017453292f
#define SDV_PI 3.1415927f

#define SEF_RECORD_BUILDS_MATRIX 0x01000000

/* Claims a free alter slot for alterRequest and returns (serial << 16) | slot, or -1 when all SDV_ALTER_COUNT slots are
   busy. partArg is stored as the alter's effect target and passed to sefGetPartKindPoint. Alters with follow set also
   get their start position, orientation, heading and sample ring here. */
int x3_sdvAllocAlter(const SdvAlterRequest *alterRequest, const void *specialTag, int partArg) {
    const SdvKeyTable *specialTable = specialTag;
    AlignedVector4 position;
    union {
        Matrix4 m;
        AlignedVector4 rows[4];
    } matrix;
    AlignedVector4 normal;
    AlignedVector4 tangent;
    SdvAlter *alter;
    SdvSpecialRecord *specialRecord;
    SefEffectRecord *effect;
    SefPoint *targetPoint;
    int hasTarget;
    int i;
    int k;
    int maxSamples;
    float radius;
    float angle;

    hasTarget = 0;
    if (alterRequest->anchor.point >= 0) {
        hasTarget = alterRequest->anchor.part != 0;
    }
    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        if (x3_gSdvAlters[i].active == 0) {
            alter = &x3_gSdvAlters[i];
            sdvAlterShowForget(i);
            x3_sdvAlterSerial++;
            x3_sdvAlterSerial &= 0xFF;
            alter->request = *alterRequest;
            alter->active = 1;
            alter->serial = x3_sdvAlterSerial;
            alter->frame = 0;
            alter->index = 0;
            alter->progress = 0.0f;
            alter->effectTarget = partArg;
            if (specialTable != 0) {
                alter->specialSlot = x3_sdvFindFreeSpecialWork();
            } else {
                alter->specialSlot = -1;
            }
            alter->ownedSlot = 0;
            if (alter->specialSlot > 0) {
                specialRecord = specialRecordAt(alter->specialSlot);
                specialRecord->table = specialTable;
                x3_sdvSetupEffectEntry(specialRecord);
            }
            if (alterRequest->follow != 0) {
                maxSamples = alterRequest->maxSamples;
                radius = x3_sefRandf() * SDV_ALTER_RADIUS_RANDOM;
                if (hasTarget != 0) {
                    x3_sefGetPartKindPoint(&position, (unsigned char *)&alter->request.anchor, alterRequest->parts[0],
                                           partArg);
                    effect = &x3_sefGetScheduler()[alterRequest->owner];
                    if ((effect->ownerGroupFlags & SEF_RECORD_BUILDS_MATRIX) != 0) {
                        x3_sefBuildEffectMatrix(&effect->rotation, &effect->position, &effect->scale, &matrix.m);
                        x3_MMathApplyMatrix(&position, &matrix.m, &position);
                    }
                } else {
                    x3_sefGetPosition(&position, 0, alterRequest->parts[0]);
                }
                alter->position = position;
                alter->previousPosition = position;
                x3_sefNoiseNextVector(&normal);
                normal.x *= SDV_ALTER_NOISE_ANGLE;
                normal.y *= SDV_ALTER_NOISE_ANGLE;
                normal.z *= SDV_ALTER_NOISE_ANGLE;
                x3_MMathRotateMatrixXYZ(&matrix.m, 0, &normal);
                x3_xglMatrix2Quaternion((void *)&alter->orientation, (void *)&matrix.m);
                if (hasTarget != 0) {
                    targetPoint = x3_sevGetPtAllocator2(alterRequest->anchor.point);
                    sdvSubXYZ(&tangent, &targetPoint->position, &targetPoint->target);
                    x3_MMathNormalizeVector2(&tangent, &tangent);
                    alter->heading = tangent;
                    alter->lastDelta = tangent;
                    for (k = 0; k < SDV_SPECIAL_COUNT; k++) {
                        sdvMulXYZ(&alter->quats[k], &alter->quats[k], &x3_gSdvSignFlipVector);
                        x3_MMathQuatBetweenVectors(&alter->quats[k], &alter->quats[k], &tangent);
                    }
                } else {
                    alter->heading = x3_gSdvForwardAxis;
                    alter->lastDelta = x3_gSdvDefaultDelta;
                    for (k = 0; k < SDV_SPECIAL_COUNT; k++) {
                        sdvMulXYZ(&alter->quats[k], &alter->quats[k], &x3_gSdvSignFlipVector);
                        x3_MMathQuatBetweenVectors(&alter->quats[k], &alter->quats[k], &x3_gSdvForwardAxis);
                    }
                }
                angle = x3_sefRandf() * SDV_PI;
                for (k = 0; k <= maxSamples; k++) {
                    SdvAlterPoint *samplePoint = &alter->points[0][k];

                    Vu0SetOrigin(samplePoint);
                    Vu0SetOrigin(&alter->points[1][k]);
                    samplePoint->vector.z = (float)-k * alter->request.ringSpacing;
                    alter->angles[k] = (float)(alter->request.spread / maxSamples * k) * SDV_DEG_TO_RAD + angle;
                    alter->radii[k] =
                        radius + (float)(alter->request.timeBase + k * alter->request.timeStep) * SDV_ALTER_RADIUS_UNIT;
                }
            }
            return (x3_sdvAlterSerial << 16) | i;
        }
    }
    return -1;
}

/* Releases the alter's owned slot and special record, then zeroes the alter. */
void x3_sdvDestroyAlter(SdvAlter *alter) {
    x3_slotReleaseChecked(alter->ownedSlot, 0);
    x3_sdvClearSpecialRecord(alter->specialSlot);
    x3_sefMemZero(alter, sizeof(*alter));
    if (alter >= x3_gSdvAlters && alter < x3_gSdvAlters + SDV_ALTER_COUNT) {
        sdvAlterShowForget((int)(alter - x3_gSdvAlters));
    }
}

/* Destroys the alters of one owner, in record order. */
void x3_sdvDestroyOwnerAlters(int owner) {
    int i;

    if (owner < 0) {
        return;
    }
    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        if (x3_gSdvAlters[i].active != 0 && x3_gSdvAlters[i].request.owner == owner) {
            x3_sdvDestroyAlter(&x3_gSdvAlters[i]);
        }
    }
}

void x3_sefMergeMatrixPos(Matrix4 *destinationMatrix, Matrix4 *matrix, const Vector4 *position);
void x3_sefFillRequestKeyBlock(struct XenoActor *source, struct XenoActor *target, struct XenoActor *actor0,
                               struct XenoActor *actor1, struct XenoActor *actor2, struct XenoActor *actor3);
int x3_vu0VectorSlerp(AlignedVector4 *outVector, AlignedVector4 *startVector, AlignedVector4 *endVector, float blend);

/* Maps a negative index back into a ring of 64 entries. */
static inline int wrapIndex(int index) {
    if (index < 0) {
        index += 64;
    }
    return index;
}

/* 1 when x, y or z of the vector is nonzero, else 0; the w lane is not tested. */
static inline int vecNonZero(const AlignedVector4 *vector) {
    int words[3];

    memcpy(words, vector, sizeof(words));
    return (words[0] | words[1] | words[2]) != 0;
}

/* Sets matrix to the unit matrix with its translation row set to point (w = 1). */
static inline void setTranslationMatrix(Matrix4 *matrix, const AlignedVector4 *point) {
    memcpy(*matrix, x3_MMathUnitMatrix, sizeof(Matrix4));
    (*matrix)[3][0] = point->x;
    (*matrix)[3][1] = point->y;
    (*matrix)[3][2] = point->z;
    (*matrix)[3][3] = 1.0f;
}

/* Advances one alter through the sample steps of the step block. It returns at once when its owner record is stopped
   or flagged 0x400000, and destroys the alter when its life is spent and no frames remain. Otherwise it moves the
   sample count, records the part positions along the ring and updates the texture phases and the sub step count of
   each segment. */
void x3_sdvStepAlter(SdvAlter *alter) {
    AlignedVector4 delta;
    union {
        Matrix4 m;
        AlignedVector4 rows[4];
    } localMatrix, inverse, effectMatrix;
    AlignedVector4 axisA;
    AlignedVector4 axisB;
    float sinFirst;
    float sinValue;
    SdvAlterRequest *alterRequest = &alter->request;
    AlignedVector4 *position;
    AlignedVector4 *previousPosition;
    struct XenoActor **requestActors;
    SefLinkedContext *sefBuffer;
    SefEffectRecord *emitterRecord;
    SefEffectRecord *followRecord;
    int hidden = 0;
    int follow = alterRequest->follow;
    int hasEmitter = 0;
    int partCount;
    float length;
    float stepTime;
    float alignment;
    int i;
    int sampleSlot;
    int prevIndex;
    int lastSampleSlot;
    int prevPrevIndex;

    if (alterRequest->anchor.part != 0) {
        if (alterRequest->anchor.point >= 0) {
            hasEmitter = 1;
        }
    }
    if (alterRequest->owner >= 0) {
        SefEffectRecord *owner = x3_sefGetScheduler() + alterRequest->owner;

        if (owner->flags & 0x80) {
            hidden = 1;
        }
        if (owner->flags & 0x400000) {
            return;
        }
        if (owner->delayFrames > 0) {
            return;
        }
        x3_sefKeyframeStepBlock.recordStep = owner->speed;
    }
    if (hasEmitter) {
        if (x3_sevGetPtAllocator2(alterRequest->anchor.point)->life <= 0.0f) {
            x3_sdvDestroyAlter(alter);
            return;
        }
    }
    for (stepTime = 0.0f; stepTime < x3_sefKeyframeStepBlock.frameStep; stepTime += 1.0f) {
        alter->specialSlot = x3_sdvStepSpecialTrack(alter->specialSlot, alter->ownedSlot);
        if (alterRequest->life != 8192.0f) {
            alterRequest->life -= x3_sefKeyframeStepBlock.recordStep;
        }
        if (hidden) {
            if (alter->frame > 0) {
                alter->frame--;
            }
        } else if (alterRequest->life > 0.0f) {
            if (alter->frame < 64 && alter->frame < alter->request.maxSamples) {
                alter->frame++;
            }
        } else {
            alter->frame -= alter->request.shrink;
        }
        if (alter->frame > 0) {
            /* The original copied the six actors into the request key block before filling it; the fill writes all of
               them again. */
            requestActors = alterRequest->actors;
            sefBuffer = x3_sefGetRequestKeys();
            sefBuffer->source = requestActors[0];
            sefBuffer->target = requestActors[1];
            x3_sefFillRequestKeyBlock(requestActors[0], requestActors[1], requestActors[2], requestActors[3],
                                      requestActors[4], requestActors[5]);
            if (follow) {
                position = &alter->position;
                previousPosition = &alter->previousPosition;
                *previousPosition = *position;
                if (hasEmitter) {
                    x3_sefGetPartKindPoint(position, (unsigned char *)&alterRequest->anchor, alterRequest->parts[0],
                                           alter->effectTarget);
                    followRecord = x3_sefGetScheduler() + alterRequest->owner;
                    if (followRecord->flags & 0x1000000) {
                        x3_sefBuildEffectMatrix(&followRecord->rotation, &followRecord->position, &followRecord->scale,
                                                &effectMatrix.m);
                        x3_MMathApplyMatrix(position, &effectMatrix.m, position);
                    }
                } else {
                    x3_sefGetPosition(position, 0, alterRequest->parts[0]);
                }
                sdvSubXYZ(&delta, previousPosition, position);
                if (requestActors[0] != 0) {
                    x3_sefMergeMatrixPos(&alter->matrix, (Matrix4 *)requestActors[0]->localMatrix, position);
                } else {
                    setTranslationMatrix(&alter->matrix, position);
                }
                memcpy(localMatrix.m, alter->matrix, sizeof(Matrix4));
                Vu0SetOrigin(&localMatrix.rows[3]);
                x3_MMathInvertAffineMatrix(&inverse.m, &localMatrix.m[0][0]);
                x3_MMathQuatToMatrix(localMatrix.rows, &alter->orientation);
                x3_MMathMulMatrix(&alter->matrix, &alter->matrix, &localMatrix.m);
                x3_MMathApplyMatrix(&delta, &inverse.m, &delta);
                length = x3_MMathCalcLength(&delta);
                x3_MMathNormalizeVector2(&delta, &delta);
                if (length < alter->request.minDelta) {
                    delta = alter->lastDelta;
                } else {
                    alter->lastDelta = delta;
                }
                x3_vu0VectorSlerp(&alter->heading, &alter->heading, &delta, (float)alterRequest->parts[1] * 0.01f);
                for (i = 32; i > 0; i--) {
                    alter->quats[i] = alter->quats[i - 1];
                }
                sdvMulXYZ(&delta, &alter->heading, &x3_gSdvSignFlipVector);
                x3_MMathQuatBetweenVectors(&alter->quats[0], &delta, &x3_gSdvForwardAxis);
                Vu0Sin(sinFirst, alter->angles[0]);
                length = sinFirst * alter->radii[0];
                for (i = 0; i < 32; i++) {
                    SdvAlterPoint *point = &alter->points[1][i];

                    alter->angles[i] += (float)-alter->request.spin * 0.017453292f;
                    point->f[0] = 0.0f;
                    point->f[2] = 0.0f;
                    Vu0Sin(sinValue, alter->angles[i]);
                    point->f[1] = sinValue * alter->radii[i];
                    sdvAddXYZ(&point->vector, &point->vector, &alter->points[0][i].vector);
                    point->f[1] -= length;
                }
                for (i = 0; i < alter->frame; i++) {
                    sampleSlot = alter->index - 1 - i;
                    if (sampleSlot < 0) {
                        sampleSlot += 64;
                    }
                    if (alterRequest->driftMode == 0) {
                        alter->driftValues[sampleSlot] += alterRequest->drift * x3_sefKeyframeStepBlock.recordStep;
                    } else {
                        alter->driftValues[sampleSlot] = alterRequest->drift * x3_sefKeyframeStepBlock.recordStep;
                    }
                    alter->points[0][sampleSlot].f[1] -= alter->driftValues[sampleSlot];
                }
            } else {
                partCount = 2;
                if (alterRequest->mode == 8) {
                    partCount = 1;
                }
                if (hasEmitter) {
                    emitterRecord = x3_sefGetScheduler() + alterRequest->owner;
                    if (emitterRecord->flags & 0x1000000) {
                        x3_sefBuildEffectMatrix(&emitterRecord->rotation, &emitterRecord->position,
                                                &emitterRecord->scale, &effectMatrix.m);
                        x3_MMathApplyMatrix(&alter->position, &effectMatrix.m, &alter->position);
                    }
                    for (i = 0; i < partCount; i++) {
                        x3_sefGetPartKindPoint(&alter->points[i][alter->index].vector,
                                               (unsigned char *)&alterRequest->anchor, alterRequest->parts[i],
                                               alter->effectTarget);
                        if (emitterRecord->flags & 0x1000000) {
                            x3_MMathApplyMatrix(&alter->points[i][alter->index].vector, &effectMatrix.m,
                                                &alter->points[i][alter->index].vector);
                        }
                    }
                    alter->driftValues[alter->index] = 0.0f;
                } else {
                    for (i = 0; i < partCount; i++) {
                        x3_sefGetPosition(&alter->points[i][alter->index].vector, 0, alterRequest->parts[i]);
                    }
                    alter->driftValues[alter->index] = 0.0f;
                }
                for (i = 0; i < alter->frame; i++) {
                    sampleSlot = alter->index - 1 - i;
                    if (sampleSlot < 0) {
                        sampleSlot += 64;
                    }
                    if (alterRequest->driftMode == 0) {
                        alter->driftValues[sampleSlot] += alterRequest->drift * x3_sefKeyframeStepBlock.recordStep;
                    } else {
                        alter->driftValues[sampleSlot] = alterRequest->drift * x3_sefKeyframeStepBlock.recordStep;
                    }
                    alter->points[0][sampleSlot].f[1] -= alter->driftValues[sampleSlot];
                    alter->points[1][sampleSlot].f[1] -= alter->driftValues[sampleSlot];
                }
            }
            if (alterRequest->mode >= 3 && alterRequest->mode <= 7) {
                float progress = alter->progress;

                alter->progress = progress + zgs_console_div(alter->request.length, (float)alter->request.maxSamples);
                if (alterRequest->mode == 3) {
                    if (alter->wrapped == 0) {
                        alter->texturePhases[alter->index] = progress;
                    } else {
                        alter->texturePhases[alter->index] = 4.0f;
                    }
                }
                if (alterRequest->mode == 4) {
                    alter->texturePhases[alter->index] = progress;
                    if (alter->progress > 1.0f) {
                        alter->progress -= 1.0f;
                        for (i = 0; i < alter->frame; i++) {
                            sampleSlot = wrapIndex(alter->index - i);
                            alter->texturePhases[sampleSlot] -= 1.0f;
                        }
                    }
                }
            }
            if (alterRequest->mode == 2) {
                alter->progress -= zgs_console_div(alter->request.length, (2.0f * (float)alter->request.maxSamples));
                if (alter->progress < -1.0f) {
                    alter->progress += 1.0f;
                    for (i = 0; i < alter->frame; i++) {
                        sampleSlot = wrapIndex(alter->index - i);
                        alter->texturePhases[sampleSlot] += 1.0f;
                    }
                }
            }
            if (alter->frame >= 2) {
                if (alter->wrapped) {
                    lastSampleSlot = alter->index;
                    prevIndex = lastSampleSlot - 1;
                    if (prevIndex < 0) {
                        prevIndex = 63;
                    }
                    prevPrevIndex = prevIndex - 1;
                    if (prevPrevIndex < 0) {
                        prevPrevIndex = 63;
                    }
                } else {
                    lastSampleSlot = alter->index;
                    prevIndex = lastSampleSlot - 1;
                    if (prevIndex < 0) {
                        prevIndex = 0;
                    }
                    prevPrevIndex = prevIndex - 1;
                    if (prevPrevIndex < 0) {
                        prevPrevIndex = 0;
                    }
                }
                sdvSubXYZ(&axisA, &alter->points[0][prevIndex].vector, &alter->points[0][prevPrevIndex].vector);
                x3_MMathNormalizeVector2(&axisA, &axisA);
                sdvSubXYZ(&axisB, &alter->points[0][lastSampleSlot].vector, &alter->points[0][prevIndex].vector);
                x3_MMathNormalizeVector2(&axisB, &axisB);
                {
                    double dot = x3_MMathVectorDotProduct(&axisA, &axisB);
                    if (dot < 0) {
                        dot = -dot;
                    }
                    alignment = ZGS_DOUBLE_TO_FLOAT(dot);
                }
                if (alignment >= 1.0f) {
                    alter->segmentSubdivisions[prevPrevIndex] = alter->segmentSubdivisions[prevIndex] = 1;
                } else if (alignment > 0.95f) {
                    alter->segmentSubdivisions[prevPrevIndex] = alter->segmentSubdivisions[prevIndex] = 3;
                } else if (alignment > 0.85f) {
                    alter->segmentSubdivisions[prevPrevIndex] = alter->segmentSubdivisions[prevIndex] = 6;
                } else if (alignment > 0.3f) {
                    alter->segmentSubdivisions[prevPrevIndex] = alter->segmentSubdivisions[prevIndex] = 8;
                } else if (alignment != 0.0f || vecNonZero(&axisA)) {
                    alter->segmentSubdivisions[prevPrevIndex] = alter->segmentSubdivisions[prevIndex] = 8;
                } else {
                    alter->segmentSubdivisions[prevPrevIndex] = alter->segmentSubdivisions[prevIndex] = 1;
                }
            }
            if (alterRequest->drift == 0.0f || !(alterRequest->life <= 0.0f)) {
                alter->index++;
            }
            if (alter->index >= 64) {
                alter->wrapped = 1;
                alter->index &= 63;
            }
        } else if (alterRequest->life < 0.0f) {
            x3_sdvDestroyAlter(alter);
        }
    }
}

/* The draw state the alters were drawn with, as the original sent it to the alter program before the strips: TEST_1
 * 0x5000D (alpha test greater than 0, depth test greater or equal), TEX1_1 0x60 (bilinear), ZBUF_1 with depth writes
 * masked, the clamp (5, u and v clamped, for the repeating mode, 4 otherwise) and the blend of the request. */
#define SDV_ALTER_TEST 0x5000DULL

/* ALPHA_1 per alter blend mode: normal (Cs - Cd) * As + Cd, (Cs - 0) * As + Cd, (0 - Cs) * As + Cd with FIX 0x80
 * (the original's table, 0x8000000042), and (Cs - Cd) * FIX + Cd. */
const u64 x3_sdvAlphaBlendTable[4] = {0x44ULL, 0x48ULL, 0x8000000042ULL, 0x6AULL};

#define SDV_ALTER_MODE_REPEAT 3
#define SDV_ALTER_FOLLOW_LINE 2
/* The most Hermite steps of one segment (sdvStepAlter sets 1, 3, 6 or 8) and the vertices of one strip. */
#define SDV_ALTER_MAX_STEPS 8
#define SDV_ALTER_STRIP_VERTICES (2 * (SDV_ALTER_MAX_STEPS + 1))

/* The thirds the alter program cut a ribbon into, as Episode II's alter program held them. */
#define SDV_ALTER_THIRD 0.333332986f
#define SDV_ALTER_TWO_THIRDS 0.666665971f

extern s32 x3_svEffectSceneFlag;
void x3_svLoadDrawViewMatrix(void);
void x3_svBuildDrawStatePacket(void);
void x3_sefPacketFlush(void);

/* A vertex of an alter strip as the program read it: texture position (s, t and q), colour and position. */
typedef struct SdvAlterVertex {
    float st[4];
    int rgba[4];
    float xyz[4];
} SdvAlterVertex;

/* A homogeneous clip-space alter vertex with its texture coordinates and colour, for near-plane
 * clipping. */
typedef struct SdvAlterClipVertex {
    float clip[4];
    float st[3];
    float rgba[4];
} SdvAlterClipVertex;

/* Whether all four lanes of a clip-space point are finite (rejects NaN and infinity). */
static int sdvAlterClipFinite(const float point[4]) {
    return (point[0] - point[0] == 0.0f) && (point[1] - point[1] == 0.0f) && (point[2] - point[2] == 0.0f) &&
           (point[3] - point[3] == 0.0f);
}

/* Transforms one alter vertex through the active effects clip matrix (w 1) into homogeneous clip
 * space. Returns 1 when finite, 0 otherwise. */
static int sdvAlterTransformClip(SdvAlterClipVertex *out, const SdvAlterVertex *vertex) {
    const float (*clip)[4] = (const float (*)[4])x3_effect_view_clip();
    int lane;

    for (lane = 0; lane < 4; lane++) {
        out->clip[lane] = vertex->xyz[0] * clip[0][lane] + vertex->xyz[1] * clip[1][lane];
        out->clip[lane] = out->clip[lane] + vertex->xyz[2] * clip[2][lane];
        out->clip[lane] = out->clip[lane] + clip[3][lane];
    }
    out->st[0] = vertex->st[0];
    out->st[1] = vertex->st[1];
    out->st[2] = vertex->st[2];
    for (lane = 0; lane < 4; lane++) {
        out->rgba[lane] = (float)vertex->rgba[lane];
    }
    return sdvAlterClipFinite(out->clip);
}

/* Linearly interpolates an edge from inside (dIn > 0) to outside (dOut < 0) onto the near clip
 * plane (clip.z + clip.w == 0, where clip.z / clip.w == -1 maps to reversed-Z 0xFFFFFF). */
static void sdvAlterClipLerpNear(SdvAlterClipVertex *out, const SdvAlterClipVertex *inVert,
                                 const SdvAlterClipVertex *outVert, float dIn, float dOut) {
    float t = zgs_console_div(dIn, dIn - dOut);
    int lane;

    if (t < 0.0f) {
        t = 0.0f;
    } else if (t > 1.0f) {
        t = 1.0f;
    }
    out->clip[0] = inVert->clip[0] + (outVert->clip[0] - inVert->clip[0]) * t;
    out->clip[1] = inVert->clip[1] + (outVert->clip[1] - inVert->clip[1]) * t;
    out->clip[3] = inVert->clip[3] + (outVert->clip[3] - inVert->clip[3]) * t;
    out->clip[2] = -out->clip[3];
    for (lane = 0; lane < 3; lane++) {
        out->st[lane] = inVert->st[lane] + (outVert->st[lane] - inVert->st[lane]) * t;
    }
    for (lane = 0; lane < 4; lane++) {
        out->rgba[lane] = inVert->rgba[lane] + (outVert->rgba[lane] - inVert->rgba[lane]) * t;
    }
}

/* Clips a triangle against the homogeneous near plane clip.z + clip.w >= 0. Returns 0, 3 or 4. */
static int sdvAlterClipTriangleNear(SdvAlterClipVertex out[4], const SdvAlterClipVertex in[3]) {
    int outCount = 0;
    int i;

    for (i = 0; i < 3; i++) {
        int next = (i + 1 < 3) ? i + 1 : 0;
        float d0 = in[i].clip[2] + in[i].clip[3];
        float d1 = in[next].clip[2] + in[next].clip[3];

        if (d0 >= 0.0f) {
            out[outCount++] = in[i];
            if (d0 > 0.0f && d1 < 0.0f) {
                sdvAlterClipLerpNear(&out[outCount++], &in[i], &in[next], d0, d1);
            }
        } else if (d1 > 0.0f) {
            sdvAlterClipLerpNear(&out[outCount++], &in[next], &in[i], d1, d0);
        }
    }
    return outCount;
}

/* Minimum clip w accepted for perspective division and maximum GS screen coordinate accepted before
 * x3_effect_vertex's independent +-1e6 clamp would bend edges across the screen. */
#define SDV_NEAR_MIN_W 1.0e-4f
#define SDV_SCREEN_MAX 65536.0f

/* Whether a projected primitive has finite, bounded screen coordinates and overlaps the visible frame. */
static int sdvAlterProjectedVisible(const float (*divided)[3], int count) {
    const float *scale = x3_effect_view_scale();
    const float *offset = x3_effect_view_offset();
    int frameWidth = x3_gRenderStateBlock.frame_width > 0 ? x3_gRenderStateBlock.frame_width : 512;
    int frameHeight = x3_gRenderStateBlock.frame_height > 0 ? x3_gRenderStateBlock.frame_height : 448;
    float left = 2048.0f - (float)(frameWidth / 2);
    float right = left + (float)frameWidth;
    float top = 2048.0f - (float)(frameHeight / 2);
    float bottom = top + (float)frameHeight;
    int allLeft = 1;
    int allRight = 1;
    int allTop = 1;
    int allBottom = 1;
    int i;

    for (i = 0; i < count; i++) {
        float sx = divided[i][0] * scale[0] + offset[0];
        float sy = divided[i][1] * scale[1] + offset[1];

        if (!(sx >= -SDV_SCREEN_MAX && sx <= SDV_SCREEN_MAX && sy >= -SDV_SCREEN_MAX && sy <= SDV_SCREEN_MAX)) {
            return 0;
        }
        if (sx >= left) {
            allLeft = 0;
        }
        if (sx <= right) {
            allRight = 0;
        }
        if (sy >= top) {
            allTop = 0;
        }
        if (sy <= bottom) {
            allBottom = 0;
        }
    }
    return !(allLeft || allRight || allTop || allBottom);
}

/* Projects a validated clip-space alter vertex (w > 0) to a 2D interface vertex and stores its
 * divided NDC coordinates into dividedOut. */
static void sdvAlterProject(Zr2dVertex *out, float dividedOut[3], const float clip[4], const float st[3],
                            const int rgba[4], const float stScale[2]) {
    float q;
    float s = st[0];
    float t = st[1];

    q = zgs_console_div(1.0f, clip[3]);
    dividedOut[0] = clip[0] * q;
    dividedOut[1] = clip[1] * q;
    dividedOut[2] = clip[2] * q;
    if (st[2] != 0.0f) {
        s = zgs_console_div(s, st[2]);
        t = zgs_console_div(t, st[2]);
    }
    x3_effect_vertex(out, dividedOut, s * stScale[0], t * stScale[1], st[2] * q, x3_effect_rgba(rgba));
}

/* Projects a clipped alter vertex, rounding its interpolated colour lanes back to integers. */
static void sdvAlterProjectClip(Zr2dVertex *out, float dividedOut[3], const SdvAlterClipVertex *vertex,
                                const float stScale[2]) {
    int rgba[4];
    int lane;

    for (lane = 0; lane < 4; lane++) {
        float value = vertex->rgba[lane];

        rgba[lane] = (int)(value >= 0.0f ? value + 0.5f : value - 0.5f);
    }
    sdvAlterProject(out, dividedOut, vertex->clip, vertex->st, rgba, stScale);
}

/* Draws a triangle strip of count vertices as the program kicked it: triangles completely outside
 * the near or far planes are skipped, and triangles straddling the near plane are clipped in
 * homogeneous clip space before dividing by w so depth stays exact. */
static void sdvAlterDrawBand(const ZrState *state, const SdvAlterVertex *band, int count, const float stScale[2]) {
    SdvAlterClipVertex clipVerts[SDV_ALTER_STRIP_VERTICES];
    float dividedVerts[SDV_ALTER_STRIP_VERTICES][3];
    Zr2dVertex projected[SDV_ALTER_STRIP_VERTICES];
    Zr2dVertex triangles[6 * SDV_ALTER_STRIP_VERTICES];
    unsigned char valid[SDV_ALTER_STRIP_VERTICES];
    unsigned char inNear[SDV_ALTER_STRIP_VERTICES];
    unsigned char pastFar[SDV_ALTER_STRIP_VERTICES];
    int used = 0;
    int i;

    for (i = 0; i < count; i++) {
        valid[i] = (unsigned char)sdvAlterTransformClip(&clipVerts[i], &band[i]);
        inNear[i] = (unsigned char)(valid[i] && clipVerts[i].clip[3] > SDV_NEAR_MIN_W &&
                                    clipVerts[i].clip[2] + clipVerts[i].clip[3] >= 0.0f);
        pastFar[i] = (unsigned char)(valid[i] && clipVerts[i].clip[2] > clipVerts[i].clip[3]);
        if (inNear[i]) {
            sdvAlterProject(&projected[i], dividedVerts[i], clipVerts[i].clip, band[i].st, band[i].rgba, stScale);
        }
        if (i >= 2 && valid[i] && valid[i - 1] && valid[i - 2] &&
            !(pastFar[i] && pastFar[i - 1] && pastFar[i - 2])) {
            if (inNear[i] && inNear[i - 1] && inNear[i - 2]) {
                if (sdvAlterProjectedVisible(&dividedVerts[i - 2], 3)) {
                    triangles[used++] = projected[i - 2];
                    triangles[used++] = projected[i - 1];
                    triangles[used++] = projected[i];
                }
            } else if (inNear[i] || inNear[i - 1] || inNear[i - 2]) {
                SdvAlterClipVertex tri[3];
                SdvAlterClipVertex clipped[4];
                float outDivided[4][3];
                Zr2dVertex outVerts[4];
                int clipCount;
                int clippedAllFar = 1;
                int ok = 1;
                int k;

                tri[0] = clipVerts[i - 2];
                tri[1] = clipVerts[i - 1];
                tri[2] = clipVerts[i];
                clipCount = sdvAlterClipTriangleNear(clipped, tri);
                if (clipCount >= 3) {
                    for (k = 0; k < clipCount; k++) {
                        if (!sdvAlterClipFinite(clipped[k].clip) || !(clipped[k].clip[3] > SDV_NEAR_MIN_W)) {
                            ok = 0;
                            break;
                        }
                        if (!(clipped[k].clip[2] > clipped[k].clip[3])) {
                            clippedAllFar = 0;
                        }
                        sdvAlterProjectClip(&outVerts[k], outDivided[k], &clipped[k], stScale);
                    }
                    if (ok && !clippedAllFar && sdvAlterProjectedVisible(outDivided, clipCount)) {
                        triangles[used++] = outVerts[0];
                        triangles[used++] = outVerts[1];
                        triangles[used++] = outVerts[2];
                        if (clipCount == 4) {
                            triangles[used++] = outVerts[0];
                            triangles[used++] = outVerts[2];
                            triangles[used++] = outVerts[3];
                        }
                    }
                }
            }
        }
    }
    if (used > 0) {
        x3_effect_draw(state, X3_EFFECT_TRIANGLES, triangles, used);
    }
}

/* Draws one alter strip as the alter program did, with the effects' clip matrix and screen:
 * - a line strip (lines set): segments straddling the near plane are clipped in homogeneous clip
 *   space before dividing by w;
 * - a ribbon: its vertices come in pairs, one on each edge, cut into three bands along its length (the inner edges at
 *   one third and two thirds of the way from the first edge to the second, with the second texture coordinate at 1/3
 *   and 2/3 there), drawn one after the other. */
static void sdvAlterDrawStrip(const SdvAlterVertex *in, int count, int lines, u64 tex0, u64 alpha, unsigned int clamp) {
    ZrState state;
    float stScale[2];
    int i;

    if (count > SDV_ALTER_STRIP_VERTICES) {
        count = SDV_ALTER_STRIP_VERTICES;
    }
    if (!x3_effect_state(&state, tex0, SDV_ALTER_TEST, alpha, clamp, stScale)) {
        return;
    }
    if (lines) {
        SdvAlterClipVertex clipVerts[SDV_ALTER_STRIP_VERTICES];
        float dividedVerts[SDV_ALTER_STRIP_VERTICES][3];
        Zr2dVertex projected[SDV_ALTER_STRIP_VERTICES];
        unsigned char valid[SDV_ALTER_STRIP_VERTICES];
        unsigned char inNear[SDV_ALTER_STRIP_VERTICES];
        unsigned char pastFar[SDV_ALTER_STRIP_VERTICES];

        for (i = 0; i < count; i++) {
            valid[i] = (unsigned char)sdvAlterTransformClip(&clipVerts[i], &in[i]);
            inNear[i] = (unsigned char)(valid[i] && clipVerts[i].clip[3] > SDV_NEAR_MIN_W &&
                                        clipVerts[i].clip[2] + clipVerts[i].clip[3] >= 0.0f);
            pastFar[i] = (unsigned char)(valid[i] && clipVerts[i].clip[2] > clipVerts[i].clip[3]);
            if (inNear[i]) {
                sdvAlterProject(&projected[i], dividedVerts[i], clipVerts[i].clip, in[i].st, in[i].rgba, stScale);
            }
            if (i >= 1 && valid[i] && valid[i - 1] && !(pastFar[i] && pastFar[i - 1])) {
                if (inNear[i] && inNear[i - 1]) {
                    if (sdvAlterProjectedVisible(&dividedVerts[i - 1], 2)) {
                        x3_effect_draw(&state, X3_EFFECT_LINE_STRIP, &projected[i - 1], 2);
                    }
                } else if (inNear[i] || inNear[i - 1]) {
                    float d0 = clipVerts[i - 1].clip[2] + clipVerts[i - 1].clip[3];
                    float d1 = clipVerts[i].clip[2] + clipVerts[i].clip[3];
                    SdvAlterClipVertex mid;
                    float segDivided[2][3];
                    Zr2dVertex seg[2];

                    if (inNear[i - 1] && d0 > 0.0f && d1 < 0.0f) {
                        sdvAlterClipLerpNear(&mid, &clipVerts[i - 1], &clipVerts[i], d0, d1);
                        if (sdvAlterClipFinite(mid.clip) && mid.clip[3] > SDV_NEAR_MIN_W &&
                            !(pastFar[i - 1] && mid.clip[2] > mid.clip[3])) {
                            memcpy(segDivided[0], dividedVerts[i - 1], sizeof(segDivided[0]));
                            seg[0] = projected[i - 1];
                            sdvAlterProjectClip(&seg[1], segDivided[1], &mid, stScale);
                            if (sdvAlterProjectedVisible(segDivided, 2)) {
                                x3_effect_draw(&state, X3_EFFECT_LINE_STRIP, seg, 2);
                            }
                        }
                    } else if (inNear[i] && d1 > 0.0f && d0 < 0.0f) {
                        sdvAlterClipLerpNear(&mid, &clipVerts[i], &clipVerts[i - 1], d1, d0);
                        if (sdvAlterClipFinite(mid.clip) && mid.clip[3] > SDV_NEAR_MIN_W &&
                            !(pastFar[i] && mid.clip[2] > mid.clip[3])) {
                            sdvAlterProjectClip(&seg[0], segDivided[0], &mid, stScale);
                            memcpy(segDivided[1], dividedVerts[i], sizeof(segDivided[1]));
                            seg[1] = projected[i];
                            if (sdvAlterProjectedVisible(segDivided, 2)) {
                                x3_effect_draw(&state, X3_EFFECT_LINE_STRIP, seg, 2);
                            }
                        }
                    }
                }
            }
        }
    } else {
        SdvAlterVertex bands[3][SDV_ALTER_STRIP_VERTICES];

        for (i = 0; i + 1 < count; i += 2) {
            const SdvAlterVertex *a = &in[i];
            const SdvAlterVertex *b = &in[i + 1];
            float third[4];
            float twoThirds[4];
            int lane;

            for (lane = 0; lane < 3; lane++) {
                float edge = b->xyz[lane] - a->xyz[lane];

                third[lane] = a->xyz[lane] + edge * SDV_ALTER_THIRD;
                twoThirds[lane] = a->xyz[lane] + edge * SDV_ALTER_TWO_THIRDS;
            }
            third[3] = twoThirds[3] = 1.0f;
            bands[0][i] = *a;
            bands[0][i + 1] = *b;
            memcpy(bands[0][i + 1].st, a->st, sizeof(a->st));
            bands[0][i + 1].st[1] = SDV_ALTER_THIRD;
            memcpy(bands[0][i + 1].xyz, third, sizeof(third));
            bands[1][i] = bands[0][i + 1];
            memcpy(bands[1][i].rgba, a->rgba, sizeof(a->rgba));
            bands[1][i + 1] = *b;
            bands[1][i + 1].st[1] = SDV_ALTER_TWO_THIRDS;
            memcpy(bands[1][i + 1].xyz, twoThirds, sizeof(twoThirds));
            bands[2][i] = bands[1][i + 1];
            memcpy(bands[2][i].rgba, a->rgba, sizeof(a->rgba));
            bands[2][i + 1] = *b;
        }
        count &= ~1;
        for (i = 0; i < 3; i++) {
            sdvAlterDrawBand(&state, bands[i], count, stScale);
        }
    }
}

/* With a special record the original first cleared the alpha of the whole frame (a 512 x 448 sprite of alpha 0 with
 * only the alpha written, depth test ALWAYS), so that the slot effect of the record, updated after the strips, reads
 * the alpha the strips leave. */
static void sdvAlterClearFrameAlpha(void) {
    ZrState state;

    x3_draw_state(&state);
    x3_draw_test_word(&state, 0x30000);
    state.color_mask = ZR_WRITE_A;
    state.anchor = ZR_ANCHOR_FILL;
    x3_draw_fill(&state, 0, 0, 512, 448, 0, 0);
}

/* The colour of an alter as the original kept it: three ints scaled by the record's colour and the alpha, in one
 * quadword that the clamp reads as floats. */
typedef union SdvAlterColor {
    Vector4 vector;
    unsigned int rgba[4];
} SdvAlterColor;

/* 1 when the follow code is SDV_ALTER_FOLLOW_LINE, else 0. */
static inline int sdvFollowIsFlat(int follow) {
    return follow == SDV_ALTER_FOLLOW_LINE;
}

/* Draws one alter record: its ring of points (or the heading quaternions when it follows a part) becomes strips of
   textured or line vertices, one strip a segment, each Hermite step of the segment one pair of vertices. */
void x3_sdvAlterDraw(SdvAlter *alter) {
    Vector4 tangents[2];
    float edges[2][SDV_ALTER_MAX_STEPS + 1][4];
    AlignedVector4 positions[32];
    SdvAlterColor color;
    SdvAlterVertex strip[SDV_ALTER_STRIP_VERTICES];
    union {
        Matrix4 m;
        AlignedVector4 rows[4];
    } heading;
    int previousPoint;
    int lastPoint;
    Vector4 *turned;
    SdvAlterPoint *points;
    float progress;
    float lengthStep;
    float alpha;
    float alphaStep;
    float parameterStep;
    float parameter;
    int ringIndex;
    int packets;
    int sides;
    int side;
    int step;
    int nextPoint;
    int i;
    int vertexCount;
    int newestIndex;
    int segmentCount;
    SdvAlterRequest *alterRequest;
    int drewStrip;
    int follow;
    int drawAsLines;
    SefEffectRecord *record;
    int hasSpecial;
    float alphaValue;
    u64 tex0;
    u64 blend;
    unsigned int clamp;

    alterRequest = &alter->request;
    newestIndex = alter->index - 1;
    segmentCount = alter->frame;
    drewStrip = 0;
    progress = alter->progress;
    follow = alterRequest->follow;
    drawAsLines = 0;
    if (sdvFollowIsFlat(follow) || alterRequest->mode == SDV_ALTER_MODE_SINGLE) {
        drawAsLines = 1;
    }
    record = x3_sefGetScheduler() + alter->request.owner;
    hasSpecial = alter->specialSlot > 0;
    if (segmentCount < 2) {
        return;
    }
    color.rgba[0] = alter->request.rgba[0];
    color.rgba[1] = alter->request.rgba[1];
    color.rgba[2] = alter->request.rgba[2];
    color.rgba[3] = 0;
    color.rgba[0] = zgs_console_to_uint((float)color.rgba[0] * record->color.x);
    color.rgba[1] = zgs_console_to_uint((float)color.rgba[1] * record->color.y);
    color.rgba[2] = zgs_console_to_uint((float)color.rgba[2] * record->color.z);
    x3_MMathClampVectorXYZ(&color.vector, &color.vector, 0.0f, 255.0f);
    if (alterRequest->drift != 0.0f && alterRequest->life < 0.0f) {
        return;
    }
    alpha = 0.0f;
    lengthStep = zgs_console_div(alter->request.length, (float)alter->request.maxSamples);
    progress += lengthStep * (float)(segmentCount - 1);
    if (alterRequest->imageCount != 0 && !x3_StepDrawRun) {
        alterRequest->imageTime += 1.0f;
        if (alterRequest->imageTime >= alterRequest->imageFrames) {
            alterRequest->imageTime = 0.0f;
            alterRequest->image++;
            if (alterRequest->image >= alterRequest->imageCount) {
                alterRequest->image = 0;
            }
        }
    }
    /* The texture applies to ribbons with images; lines are never textured. */
    tex0 = alterRequest->imageCount != 0 && !drawAsLines ? alter->request.tex0[alterRequest->image] : 0;
    clamp = alterRequest->mode == SDV_ALTER_MODE_REPEAT ? 5 : 4;
    blend = x3_sdvAlphaBlendTable[alterRequest->blend];
    x3_effect_view_set_clamp(clamp);
    if (hasSpecial) {
        sdvAlterClearFrameAlpha();
    }
    vertexCount = 0;
    if (follow != 0) {
        for (i = 0; i < segmentCount; i++) {
            x3_MMathQuatToMatrix(heading.rows, &alter->quats[i]);
            x3_MMathApplyMatrix(&positions[i], &heading.m, &alter->points[1][i].vector);
        }
    }
    for (i = segmentCount - 2; i >= 0; i--) {
        int currentPoint;
        int isFlat;

        packets = alter->segmentSubdivisions[segmentCount - 2 - i];
        if (packets > SDV_ALTER_MAX_STEPS) {
            packets = SDV_ALTER_MAX_STEPS;
        }
        parameterStep = zgs_console_div(1.0f, (float)packets);
        alphaValue = (float)alter->request.rgba[3] * record->color.w;
        if (alterRequest->drift != 0.0f) {
            int halfSamples = alterRequest->maxSamples / 2;
            if (alterRequest->life < (float)halfSamples) {
                alphaValue = zgs_console_div(alphaValue * alterRequest->life, (float)halfSamples);
            }
        }
        alphaStep = zgs_console_div(zgs_console_div(alphaValue, (float)(segmentCount - 1)), (float)packets);
        lengthStep = zgs_console_div(alter->request.length, (float)alter->request.maxSamples);
        lengthStep = zgs_console_div(lengthStep, (float)packets);
        if (follow != 0) {
            if (i == 0) {
                previousPoint = 0;
                currentPoint = 0;
            } else {
                previousPoint = i - 1;
                currentPoint = i;
            }
            if (i >= segmentCount - 2) {
                nextPoint = i + 1;
                lastPoint = nextPoint;
            } else {
                nextPoint = i + 1;
                lastPoint = i + 2;
            }
        } else {
            ringIndex = (newestIndex - i) & 0x3F;
            if (i == 0) {
                previousPoint = ringIndex;
                currentPoint = ringIndex;
            } else {
                previousPoint = (ringIndex + 1) & 0x3F;
                currentPoint = ringIndex;
            }
            if (i >= segmentCount - 2) {
                nextPoint = (ringIndex - 1) & 0x3F;
                lastPoint = nextPoint;
            } else {
                nextPoint = (ringIndex - 1) & 0x3F;
                lastPoint = (ringIndex - 2) & 0x3F;
            }
        }
        if (follow != 0) {
            isFlat = alterRequest->follow == SDV_ALTER_FOLLOW_LINE;
            turned = positions;
            x3_MMathCalcHermitePrm(&tangents[0], &tangents[1], &turned[previousPoint], &turned[currentPoint],
                                   &turned[nextPoint], &turned[lastPoint]);
            parameter = 0.0f;
            for (step = 0; step <= packets; step++) {
                x3_MMathCalcHermite(edges[0][step], &tangents[0], &tangents[1], &turned[currentPoint],
                                    &turned[nextPoint], parameter);
                memcpy(edges[1][step], edges[0][step], sizeof(edges[0][step]));
                if (!isFlat) {
                    edges[0][step][1] += alter->request.height;
                    edges[1][step][1] -= alter->request.height;
                }
                parameter += parameterStep;
            }
        } else {
            sides = alterRequest->mode == SDV_ALTER_MODE_SINGLE ? 1 : 2;
            for (side = 0; side < sides; side++) {
                points = alter->points[side];
                x3_MMathCalcHermitePrm(&tangents[0], &tangents[1], &points[previousPoint].vector,
                                       &points[currentPoint].vector, &points[nextPoint].vector,
                                       &points[lastPoint].vector);
                parameter = 0.0f;
                for (step = 0; step <= packets; step++) {
                    x3_MMathCalcHermite(edges[side][step], &tangents[0], &tangents[1], &points[currentPoint].vector,
                                        &points[nextPoint].vector, parameter);
                    parameter += parameterStep;
                }
            }
        }
        if (alterRequest->mode >= 3 && alterRequest->mode <= 7) {
            progress = alter->texturePhases[currentPoint];
            lengthStep = zgs_console_div((alter->texturePhases[nextPoint] - progress), (float)packets);
        }
        for (step = packets; step >= 0; step--) {
            color.rgba[3] = zgs_console_to_uint(alpha);
            if (drawAsLines) {
                SdvAlterVertex *vertex = &strip[vertexCount++];

                memset(vertex, 0, sizeof(*vertex));
                vertex->st[2] = 1.0f;
                memcpy(vertex->rgba, color.rgba, sizeof(vertex->rgba));
                if (alterRequest->follow == SDV_ALTER_FOLLOW_LINE) {
                    x3_MMathApplyMatrix((Vector4 *)vertex->xyz, &alter->matrix, (Vector4 *)edges[0][step]);
                } else {
                    memcpy(vertex->xyz, edges[0][step], sizeof(vertex->xyz));
                }
            } else {
                for (side = 0; side < 2; side++) {
                    SdvAlterVertex *vertex = &strip[vertexCount++];

                    /* s the texture phase, t 0 on the first edge and 1 on the second, q 1 */
                    vertex->st[0] = progress;
                    vertex->st[1] = side != 0 ? 1.0f : 0.0f;
                    vertex->st[2] = 1.0f;
                    vertex->st[3] = 0.0f;
                    memcpy(vertex->rgba, color.rgba, sizeof(vertex->rgba));
                    if (follow != 0) {
                        x3_MMathApplyMatrix((Vector4 *)vertex->xyz, &alter->matrix, (Vector4 *)edges[side][step]);
                    } else {
                        memcpy(vertex->xyz, edges[side][step], sizeof(vertex->xyz));
                    }
                }
            }
            if (step > 0) {
                progress -= lengthStep;
                alpha += alphaStep;
            }
        }
        sdvAlterDrawStrip(strip, vertexCount, drawAsLines, tex0, blend, clamp);
        drewStrip = 1;
        vertexCount = 0;
    }
    if (drewStrip) {
        x3_sefPacketFlush();
        if (hasSpecial) {
            x3_sdvApplySlotEvent(&alter->ownedSlot, specialRecordAt(alter->specialSlot), 1);
        }
    }
}

/* Zeroes every alter of gSdvAlters. */
void x3_sdvInitAlters(void) {
    int i;

    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        x3_sdvInitAlter(&x3_gSdvAlters[i]);
    }
}

/* Destroys every alter of gSdvAlters. */
void x3_sdvDestroyAlters(void) {
    int i;

    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        x3_sdvDestroyAlter(&x3_gSdvAlters[i]);
    }
}

/* Steps every active alter of gSdvAlters. */
void x3_sdvExecAlters(void) {
    int i;

    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        if (x3_gSdvAlters[i].active != 0) {
            x3_sdvStepAlter(&x3_gSdvAlters[i]);
        }
    }
}

/* Steps the active alters of the effect record ownerRecord. */
void x3_sdvExecOwnerAlters(SefEffectRecord *ownerRecord) {
    s32 i;

    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        if (x3_gSdvAlters[i].active != 0 && x3_gSdvAlters[i].request.owner == ownerRecord->recordIndex) {
            x3_sdvStepAlter(&x3_gSdvAlters[i]);
        }
    }
}

/* Whether the scene draws the alters: no scene effect, and the studio off or its draw word set. */
static int sdvAltersShown(void) {
    return x3_svEffectSceneFlag == 0 &&
           (((s32)(x3_gSbStudioBlock[0] & 1)) == 0 || ((unsigned long long)x3_gSbStudioBlock[4] >> 32) != 0);
}

/* Draws the alters of one layer whose owning effect record has its gate set. The scene state is built once, before
   the first alter drawn. */
void x3_sdvDrawAlters(s32 layer) {
    SefEffectRecord *record;
    s32 i;
    s32 stateBuilt = 0;

    if (sdvAltersShown()) {
        for (i = 0; i < SDV_ALTER_COUNT; i++) {
            if (x3_gSdvAlters[i].active != 0 && x3_gSdvAlters[i].request.layer == layer) {
                record = x3_sefGetScheduler() + x3_gSdvAlters[i].request.owner;
                if (record != 0 && record->gate != 0) {
                    if (!stateBuilt) {
                        stateBuilt = 1;
                        x3_svLoadDrawViewMatrix();
                        x3_svBuildDrawStatePacket();
                    }
                    x3_sdvAlterDraw(&x3_gSdvAlters[i]);
                }
            }
        }
    }
}

/* Draws the alters that belong to owner, under the same scene gate as sdvDrawAlters. */
void x3_sdvAlterDrawOwned(s32 owner) {
    s32 i;
    s32 stateBuilt = 0;

    if (sdvAltersShown()) {
        for (i = 0; i < SDV_ALTER_COUNT; i++) {
            if (x3_gSdvAlters[i].active != 0 && x3_gSdvAlters[i].request.owner == owner) {
                if (!stateBuilt) {
                    stateBuilt = 1;
                    x3_svLoadDrawViewMatrix();
                    x3_svBuildDrawStatePacket();
                }
                x3_sdvAlterDraw(&x3_gSdvAlters[i]);
            }
        }
    }
}

/* Size thresholds (2^n - 1, then zeros) searched by the slot event sizeOrDepth. */
short x3_gSdvSizeThresholds[] = {1, 3, 7, 15, 31, 63, 127, 255, 511, 0, 0, 0};

/* Linked part ids (260..287, then zeros) used by the sequence alters of first part 321. */
unsigned short x3_gSdvLinkedPartsFirst[] = {260, 261, 262, 263, 264, 265, 266, 267, 268, 269, 270,
                                            271, 272, 273, 274, 275, 276, 277, 278, 279, 280, 281,
                                            282, 283, 284, 285, 286, 287, 0,   0,   0,   0};

/* Linked part ids (262..278, then zeros) used by the sequence alters of first part 322. */
unsigned short x3_gSdvLinkedPartsSecond[] = {262, 264, 265, 266, 267, 268, 269, 270, 271, 272,
                                             273, 274, 275, 276, 277, 278, 0,   0,   0,   0};

int x3_sdvAlterSerial = 0;

TiWindSlot x3_gSdvWindSlotArray[4];

SdvSpecialRecord x3_gSdvSpecialRecords[32];
