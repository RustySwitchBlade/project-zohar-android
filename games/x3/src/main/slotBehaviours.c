#include "common.h"
#include "shared.h"
#include "vu0_macro.h"
#include "x3_sb_ref.h"
#include "main/actorMotionLength.h"
#include "main/fieldAiSlots.h"
#include "main/m_math.h"
#include "main/pathAgent.h"
#include "main/undulate.h"
#include "main/xenoActor.h"
#include "main/xzSegmentBox.h"
#include "main/walkMesh.h"
#include "x3_cheats.h"

typedef struct SectionRecordHead {
    unsigned char unk_00[0xE];
    u16 doneFlag; /* +0x0E: 1 when the entry is ready */
} SectionRecordHead;

typedef union VectorBlock16 {
    f32 vector[4];
    unsigned long long words[2];
} VectorBlock16;

typedef struct KindDataHead {
    s16 limit; /* +0x00 */
    s16 index; /* +0x02 */
    unsigned char unk_04[0x4];
    s32 mode08; /* +0x08 */
    unsigned char unk_0C[0x4];
} KindDataHead;

typedef struct RoutePoint {
    VectorBlock16 head; /* +0x00 */
    s32 value10;        /* +0x10 */
    s32 value14;        /* +0x14 */
    f32 value18;        /* +0x18 */
    unsigned char unk_1C[0x4];
} RoutePoint;

typedef struct BehaviourRecord {
    unsigned char unk_00[0x4];
    s32 variant; /* +0x04 */
    unsigned char unk_08[0xE - 0x8];
    u16 state; /* +0x0E: state of the record machine */
    union {
        DoublewordAlignedVector4 vector10; /* +0x10: copied to the stack by ld/sd and read by lqc2 */
        unsigned char anchor[0x10];        /* +0x10: reference point of the XZ distance test */
        VectorBlock16 headBlock;           /* +0x10: record head copied into the work */
    };
    f32 homeFacing;      /* +0x20 */
    f32 territoryRadius; /* +0x24 */
    unsigned char unk_28[0x4];
    f32 giveUpDistance; /* +0x2C */
    f32 walkSpeed;      /* +0x30 */
    f32 runSpeed;       /* +0x34 */
    f32 senseValues[3]; /* +0x38 */
    s16 firstPause;     /* +0x44 */
    s16 legsPerPause;   /* +0x46 */
    s16 secondPause;    /* +0x48 */
    unsigned char unk_4A[0x2];
    s16 stepCount; /* +0x4C */
    unsigned char unk_4E[0x2];
    union {
        KindDataHead subBlock;             /* +0x50 */
        unsigned char subBlockBytes[0x10]; /* +0x50: its address goes to slotRecordAppendSubBlock */
        struct {
            f32 value50; /* +0x50 */
            f32 value54; /* +0x54 */
            s32 value58; /* +0x58 */
            s16 value5C; /* +0x5C */
            s16 value5E; /* +0x5E */
        };
    };
    union {
        f32 value60; /* +0x60 */
        s16 value60Half;
    };
    union {
        s32 value64; /* +0x64 */
        f32 value64Float;
    };
} BehaviourRecord;

typedef struct RecordDoneView {
    unsigned char unk_00[0xE];
    u16 state; /* +0x0E */
} RecordDoneView;

/* A view of the work block for the behaviour programs: the head holds the record that the state machine copies and the
 * values it writes into the records, the part from +0x7C is the work block tail of fieldAiSlots.h. */
typedef struct BehaviourWork {
    union {
        VectorBlock16 head; /* +0x00: record head copied by the state machine */
        struct {
            f32 value00;
            f32 value04; /* +0x04 */
            f32 value08;
            f32 value0C; /* +0x0C */
        };
    };
    unsigned char unk_10[0x20 - 0x10];
    AlignedVector4 vector20; /* +0x20: destination of the VU0 subtract in behaviourWriteRandomPointStep */
    unsigned char unk_30[0x50 - 0x30];
    f32 value50; /* +0x50 */
    unsigned char unk_54[0x8];
    f32 value5C;      /* +0x5C */
    f32 value60;      /* +0x60 */
    s32 recordFormat; /* +0x64: 1 and 0x3E8 select the record variants */
    unsigned char unk_68[0x4];
    s32 rangeEnd;   /* +0x6C */
    s32 rangeStart; /* +0x70 */
    unsigned char unk_74[0x7C - 0x74];
    FIELDAI_WORK_TAIL_T(BehaviourRecord, KindDataHead, RecordDoneView, SectionRecordHead, RoutePoint);
} BehaviourWork;
FIELDAI_WORK_VIEW_CHECK(BehaviourWork);

typedef struct BehaviourKindArg {
    unsigned char unk_00[0xC];
    u16 kind; /* +0xC */
} BehaviourKindArg;

void x3_slotInstallBehaviour(SlotBinding *owner, BehaviourKindArg *event);

/* Stores a handler and the record that chose it in the saved handler of a slot runtime. */
static inline void setSlotHandler(SlotRuntime *runtime, s32 handlerIndex, SlotHandler handler, void *recordEntry) {
    runtime->savedValues[handlerIndex].record = recordEntry;
    runtime->savedValues[handlerIndex].handler = handler;
}

/* Fills the handler table of a slot (its runtime): nine slots, each set from the record kind (11..29) of its entry.
 * Slot 6 calls slotInstallBehaviour instead. The handlers are function pointers here, the console stored their
 * addresses. */
void x3_slotBuildSectionHandlers(SlotBinding *binding) {
    SlotRuntime *runtime = binding->runtime;
    u32 handlerIndex;
    u8 *recordEntry;

    for (handlerIndex = 0; handlerIndex < 8; handlerIndex++) {
        recordEntry = runtime->sectionBase + x3_accumulateTableBytes(handlerIndex + 1);
        if (handlerIndex == 6) {
            x3_slotInstallBehaviour(binding, (BehaviourKindArg *)recordEntry);
            continue;
        }
        switch (((BehaviourKindArg *)recordEntry)->kind) {
        case 11: setSlotHandler(runtime, handlerIndex, x3_npcHeadLookAtPoint, recordEntry); break;
        case 12: setSlotHandler(runtime, handlerIndex, x3_npcHeadLookAtSlot, recordEntry); break;
        case 13: setSlotHandler(runtime, handlerIndex, x3_npcTurnWithSpeed, recordEntry); break;
        case 14: setSlotHandler(runtime, handlerIndex, x3_npcTurnThreeTimesSpeed, recordEntry); break;
        case 15: setSlotHandler(runtime, handlerIndex, x3_npcTurnTowardSlot, recordEntry); break;
        case 16: setSlotHandler(runtime, handlerIndex, x3_npcTurnTowardTarget, recordEntry); break;
        case 17: setSlotHandler(runtime, handlerIndex, x3_npcTurnToFixedAngle, recordEntry); break;
        case 19: setSlotHandler(runtime, handlerIndex, x3_npcMotionBySpeed, recordEntry); break;
        case 20: setSlotHandler(runtime, handlerIndex, x3_npcMotionForFrames, recordEntry); break;
        case 21: setSlotHandler(runtime, handlerIndex, x3_npcMotionForFramesBySpeed, recordEntry); break;
        case 22: setSlotHandler(runtime, handlerIndex, x3_npcSteerStand, recordEntry); break;
        case 23: setSlotHandler(runtime, handlerIndex, x3_npcSteerStep, recordEntry); break;
        case 24: setSlotHandler(runtime, handlerIndex, x3_npcSteerAlongPath, recordEntry); break;
        case 25: setSlotHandler(runtime, handlerIndex, x3_npcSteerAlongPathSlowing, recordEntry); break;
        case 26: setSlotHandler(runtime, handlerIndex, x3_npcSteerStraightToPoint, recordEntry); break;
        case 27: setSlotHandler(runtime, handlerIndex, x3_npcSteerToTarget, recordEntry); break;
        case 28: setSlotHandler(runtime, handlerIndex, x3_npcSteerAroundEllipse, recordEntry); break;
        case 18: setSlotHandler(runtime, handlerIndex, x3_npcSenseCheck, recordEntry); break;
        case 29: setSlotHandler(runtime, handlerIndex, x3_npcReactionRuleCheck, recordEntry); break;
        }
    }
}

/* Finds the next active binding of kind 1 from *slotCursor (not flagged 0x10000): writes its kind to *bindingKind,
 * moves the cursor past it and returns its actor, 0 when no binding is left. */
XenoActor *x3_slotBodyScanNext(s32 *slotCursor, s32 *bindingKind) {
    SlotBinding *binding;
    unsigned int slotIndex;
    s32 bindingFlags;

    binding = x3_slotBindingFetch(*slotCursor);
    for (slotIndex = *slotCursor; slotIndex < 128; slotIndex++, binding++) {
        bindingFlags = binding->bindingBits;
        if ((bindingFlags & SLOT_BIND_BEHAVIOUR) == 0) {
            continue;
        }
        if ((bindingFlags & 0xf) != 1) {
            continue;
        }
        if ((bindingFlags & 0x10000) != 0) {
            continue;
        }
        if ((bindingFlags & 0x20000000) != 0) {
            *bindingKind = 0;
        } else if ((bindingFlags & 0x500000) != 0) {
            *bindingKind = 0;
        } else if ((bindingFlags & 0x40000000) != 0) {
            if ((bindingFlags & 0x80000000) != 0) {
                *bindingKind = (bindingFlags & 0xff00) != 0 ? (bindingFlags & 0xf) : 3;
            } else {
                *bindingKind = bindingFlags & 0xf;
            }
        } else {
            *bindingKind = 2;
        }
        *slotCursor = slotIndex + 1;
        return x3_slotBindingActor(binding);
    }
    return 0;
}

s32 x3_isOutsideRadiusXZ(const Vector4 *targetPosition, const Vector4 *objectPosition, f32 radius);
int x3_isOtherCenterInRotatedBox(Vector4 *selfCenter, Vector4 *otherCenter, Vector4 *box);

/* Returns the ground height under probe: the top of the first solid slot entry it overlaps, otherwise the collision ray
 * of UnduCheck (the probe position y when the ray misses). */
float x3_standingHeightGet(XenoActor *probe) {
    XenoActor *candidate;
    SlotBinding *bindingView;
    int slotIndex;
    int bindingFlags;
    float probeMargin;
    float groundY;
    float radiusFactor;
    DoublewordAlignedVector4 box;
    DoublewordAlignedVector4 extents;

    radiusFactor = 0.9f;
    if (probe->shape == 0) {
        probeMargin = probe->radius * radiusFactor;
    } else {
        probeMargin = 0.0f;
    }
    slotIndex = 0;
    do {
        bindingView = x3_slotBindingFetch(slotIndex);
        candidate = x3_slotBindingActor(bindingView);
        if (candidate == probe) {
            continue;
        }
        bindingFlags = bindingView->bindingBits;
        if ((bindingFlags & 0x10000) != 0) {
            continue;
        }
        if ((bindingFlags & SLOT_BIND_BEHAVIOUR) == 0) {
            continue;
        }
        if ((bindingFlags & 0xf) != 1) {
            continue;
        }
        if (candidate->position.y + candidate->extents.y < probe->position.y) {
            continue;
        }
        if (probe->position.y < candidate->position.y) {
            continue;
        }
        if (candidate->shape == 0) {
            if (x3_isOutsideRadiusXZ(&probe->position, &candidate->position,
                                     candidate->radius * radiusFactor + probeMargin) != 0) {
                continue;
            }
            if (candidate->radius == 0.0f) {
                continue;
            }
            groundY = candidate->position.y + candidate->extents.y;
            return groundY;
        } else {
            if (candidate->shape != 1) {
                continue;
            }
            extents.x = candidate->radius + (probeMargin + probeMargin);
            extents.y = candidate->rotation.y;
            extents.z = candidate->extents.z + (probeMargin + probeMargin);
            extents.w = candidate->extents.w + probeMargin;
            box = extents;
            if (x3_isOtherCenterInRotatedBox(&probe->position, &candidate->position, &box) == 0) {
                continue;
            }
            if (candidate->radius == 0.0f) {
                continue;
            }
            if (candidate->extents.z == 0.0f) {
                continue;
            }
            groundY = candidate->position.y + candidate->extents.y;
            return groundY;
        }
    } while (++slotIndex < 128);
    groundY = x3_UnduCheck(&probe->position, 0, probe->collision);
    if (groundY == -1000.0f) {
        return probe->position.y;
    }
    return groundY;
}

/* The steering record of a slot, as the slide code reads it: the push vector at +0x10 and its speed factor in w. */
typedef struct SlotPushTarget {
    unsigned char unk_00[0x10];
    Vector4 push; /* +0x10 */
} SlotPushTarget;

s32 x3_xzSegmentRangeTest(f32 *circleRange, f32 *unitDirection, f32 *sweepFrom, f32 *sweepTo);
int x3_xzBoxSegmentPush(Vector4 *pushOut, Vector4 *unitDirection, const Vector4 *box, const Vector4 *lineFrom,
                        const Vector4 *lineTo, float radius);

/* outputVector.xyz = leftVector.xyz + rightVector.xyz, w is leftVector.w. */
static inline void sefAddVector(Vector4 *outputVector, const Vector4 *leftVector, const Vector4 *rightVector) {
    Vu0AddVectorXYZ(outputVector, leftVector, rightVector);
}

/* outputVector.xyz = minuend.xyz - subtrahend.xyz, w is minuend.w. */
static inline void sefSubVector(Vector4 *outputVector, const Vector4 *minuend, const Vector4 *subtrahend) {
    Vu0SubVectorXYZ(outputVector, minuend, subtrahend);
}

/* outputVector.xyz = vector.xyz * scale, w is vector.w. */
static inline void sefScaleVector(Vector4 *outputVector, const Vector4 *vector, float scale) {
    Vu0SefScaleVectorXYZ(outputVector, vector, scale);
}

/* outputVector.xyz += addend.xyz, w is kept. */
static inline void sefAccumulateVector(Vector4 *outputVector, const Vector4 *addend) {
    Vu0AddVectorXYZ(outputVector, outputVector, addend);
}

/* target->push.xyz -= subtrahend.xyz. */
static inline void sefSubPushVector(SlotPushTarget *target, const Vector4 *subtrahend) {
    Vu0SubVectorXYZ(&target->push, &target->push, subtrahend);
}

/* Slide query for a behaviour work: tests the slot shapes (kind 0 segment, kind 1 box) that the work moves through and
 * accumulates their push into pushSum, when any slot hit, out = dir + pushSum. */
void x3_slideSweepSlotPush(Vector4 *out, FieldAiWorkBlock *workBlock, Vector4 *dir) {
    BehaviourWork *work = (BehaviourWork *)workBlock;
    AlignedVector4 slidePosition;
    union {
        AlignedVector4 vector;
        s32 words[4];
    } segmentView;
    AlignedVector4 scaledPush;
    AlignedVector4 hitPoint;
    AlignedVector4 pushSum;
    AlignedVector4 boxParams;
    SlotBinding *slot;
    XenoActor *shape;
    s32 slotIndex;
    s32 hitCount;
    s32 actorId;
    s32 ignoredSlotIndex;
    MoveRequest *subjectTypeInfo;
    u32 subjectFlags;
    f32 hitScale;
    f32 radius;
    f32 height;
    SlotRuntime *targetOwner;
    SlotPushTarget *pushTarget;
    AlignedVector4 *pushSumPtr;
    AlignedVector4 *scaledPtr;

    hitCount = 0;
    pushSumPtr = &pushSum;
    memset(pushSumPtr, 0, 16);
    height = work->actorState->extents.y;
    radius = work->actorState->radius;
    ignoredSlotIndex = -1;
    actorId = x3_lastMoverGet();
    subjectFlags = work->bindingFlags->bindingBits;
    subjectTypeInfo = (MoveRequest *)work->runtime->savedValues[0].record;
    if ((subjectFlags & 0x40010000) != 0x40000000) {
        return;
    }
    if (subjectFlags & 0x80000000) {
        ignoredSlotIndex = ((subjectFlags & 0xFF00) >> 8) - 1;
    }
    sefAddVector(&slidePosition, &work->actorState->position, dir);
    hitScale = 1.0f;
    scaledPtr = &scaledPush;
    for (slotIndex = 0; slotIndex < 128; slotIndex++) {
        slot = x3_slotBindingFetch(slotIndex);
        if ((slot->bindingBits & SLOT_BIND_BEHAVIOUR) == 0) {
            continue;
        }
        if ((slot->bindingBits & 0xF) != 1) {
            continue;
        }
        if ((slot->bindingBits & 0x10000) != 0) {
            continue;
        }
        if ((slot->bindingBits & 0x40000000) != 0) {
            if (slotIndex < actorId) {
                if ((slot->bindingBits & 0x500000) == 0) {
                    if ((slot->bindingBits & 0x300000) == 0) {
                        continue;
                    }
                }
            }
            if (slotIndex == ignoredSlotIndex) {
                continue;
            }
        }
        if (slotIndex == work->packetHandle) {
            continue;
        }
        shape = x3_slotBindingActor(slot);
        if (shape->position.y + shape->extents.y < slidePosition.y) {
            continue;
        }
        if (slidePosition.y + height < shape->position.y) {
            continue;
        }
        if (shape->shape == 0) {
            segmentView.vector.z = radius + shape->radius;
            if (x3_xzSegmentRangeTest(&segmentView.vector.x, &hitPoint.x, &slidePosition.x, &shape->position.x) == 0) {
                continue;
            }
        } else if (shape->shape == 1) {
            boxParams.x = shape->radius;
            boxParams.y = shape->rotation.y;
            boxParams.z = shape->extents.z;
            boxParams.w = radius + shape->extents.w;
            if (x3_xzBoxSegmentPush(&segmentView.vector, &hitPoint, &boxParams, &slidePosition, &shape->position,
                                    radius) == 0) {
                continue;
            }
        } else {
            continue;
        }
        work->runtime->followFlag = slotIndex + 1;
        if ((slot->bindingBits & 0x40300000) != 0x40000000) {
            segmentView.vector.y = 0.0f;
            sefAccumulateVector(pushSumPtr, &segmentView.vector);
            sefAccumulateVector(&slidePosition, &segmentView.vector);
            hitCount++;
        } else {
            targetOwner = slot->runtime;
            pushTarget = (SlotPushTarget *)targetOwner->savedValues[0].record;
            segmentView.vector.y = 0.0f;
            if ((slot->bindingBits & 0x500000) != 0) {
                sefScaleVector(scaledPtr, &segmentView.vector, hitScale);
                sefAccumulateVector(pushSumPtr, scaledPtr);
                sefAccumulateVector(&slidePosition, scaledPtr);
                hitCount++;
            } else {
                if ((slot->bindingBits & 0x80000000) != 0 &&
                    ((slot->bindingBits & 0xFF00) >> 8) - 1 == work->packetHandle) {
                    sefScaleVector(scaledPtr, &segmentView.vector, hitScale);
                } else {
                    targetOwner->followFlag = work->packetHandle;
                    sefScaleVector(scaledPtr, &segmentView.vector, subjectTypeInfo->vec10.vector.w);
                    sefAccumulateVector(pushSumPtr, scaledPtr);
                    hitCount++;
                    sefScaleVector(scaledPtr, &segmentView.vector, pushTarget->push.w);
                }
                sefSubPushVector(pushTarget, scaledPtr);
            }
        }
    }
    if (hitCount != 0) {
        sefAddVector(out, dir, pushSumPtr);
    }
    x3_lastMoverSet(work->packetHandle);
}

/* Returns 0 when position lies inside the first radius of the work or inside the radius of an active slot binding (kind
 * 0: radius, kind 1: the radius at +0x1C), 1 when no such overlap exists. */
s32 x3_bodyPositionClear(Vector4 *position, BehaviourWork *radiusPair) {
    SlotBinding *slotBinding;
    XenoActor *runtimeEntry;
    float secondRadius;
    s32 slotIndex;

    secondRadius = radiusPair->actorState->radius;
    if (x3_isOutsideRadiusXZ(&radiusPair->targetActor->position, position,
                             radiusPair->targetActor->radius + secondRadius) == 0) {
        return 0;
    }
    slotBinding = x3_slotBindingFetch(0);
    for (slotIndex = 0; slotIndex < 128; slotIndex++, slotBinding++) {
        if ((slotBinding->bindingBits & SLOT_BIND_BEHAVIOUR) == 0) {
            continue;
        }
        if ((slotBinding->bindingBits & 0xf) != 1) {
            continue;
        }
        runtimeEntry = x3_slotBindingActor(slotBinding);
        if (runtimeEntry->shape == 0) {
            if (x3_isOutsideRadiusXZ(&runtimeEntry->position, position, runtimeEntry->radius + secondRadius) == 0) {
                return 0;
            }
        } else if (runtimeEntry->shape == 1) {
            if (x3_isOutsideRadiusXZ(&runtimeEntry->position, position, runtimeEntry->extents.w + secondRadius) == 0) {
                return 0;
            }
        }
    }
    return 1;
}

/* Writes the position of the work block (the vector at +0x00) from the actor position, the step vector at +0x30 and the
 * home point of the behaviour record. When the radius gap is not positive it copies the step vector itself. The vector
 * unit code of the console keeps the intermediate vectors in registers, this follows the same operations. */
void x3_behaviourClampToArea(FieldAiWorkBlock *workBlock) {
    BehaviourWork *work = (BehaviourWork *)workBlock;
    BehaviourRecord *source;
    XenoActor *target;
    Vector4 *offset;
    Vector4 *position;
    float distance;
    float distanceSquared;
    float lengthSquared;
    float length;
    float reciprocal;
    Vector4 newPosition;
    Vector4 toHome;
    Vector4 result;

    source = work->behaviour;
    target = work->actorSlot;
    position = (Vector4 *)&work->head;
    offset = (Vector4 *)&workBlock->vec30.vector;
    distance = source->territoryRadius - target->radius;
    if (distance <= 0.0f) {
        *position = *offset;
        return;
    }
    newPosition = zgs_vec_add(zgs_vec_load(&target->position), zgs_vec_load(offset));
    toHome = zgs_vec_sub_xyz(newPosition, zgs_vec_load(&source->vector10));
    distanceSquared = distance * distance;
    lengthSquared = toHome.x * toHome.x + toHome.z * toHome.z;
    if (distanceSquared < lengthSquared) {
        length = zgs_console_sqrt(lengthSquared);
        reciprocal = zgs_console_div(1.0f, length);
        result = zgs_vec_make(toHome.x * reciprocal, toHome.y * reciprocal, toHome.z * reciprocal, 0.0f);
        result.x = result.x * (distance - length);
        result.y = result.y * (distance - length);
        result.z = result.z * (distance - length);
        result.x = result.x + offset->x;
        result.y = result.y + offset->y;
        result.z = result.z + offset->z;
        /* the w lane that the vector unit stores is left over from an earlier use and nothing reads it */
        result.w = offset->w;
        *position = result;
    } else {
        *position = *offset;
    }
}

Vector4 *x3_MMathNormalizeVector2(Vector4 *destination, const Vector4 *source);

/* Writes slideDisplacement only when the dot product of the unit direction with offset (x and z) is negative. The scale
 * is |dot| - 0.2 as a float, clamped to [0.2, 0.8]. */
void x3_slideDisplacementGet(Vector4 *slideDisplacement, const Vector4 *direction, const Vector4 *offset) {
    Vector4 unitDirection;
    Vector4 scaledOffset;
    f32 directionLength;
    double dotMagnitude;
    f32 dot;
    f32 productX;
    f32 productZ;
    f32 unitX;

    directionLength = x3_MMathCalcLength(direction);
    x3_MMathNormalizeVector2(&unitDirection, direction);
    unitX = unitDirection.x;
    productX = unitX * offset->x;
    productZ = unitDirection.z * offset->z;
    dot = productX + productZ;
    if (dot < 0.0f) {
        dotMagnitude = dot;
        if (dotMagnitude < 0.0) {
            dotMagnitude = ZGS_DOUBLE(0.0 - dotMagnitude);
        }
        dot = ZGS_DOUBLE_TO_FLOAT(dotMagnitude - 0.2f);
        if (0.8f < dot) {
            dot = 0.8f;
        }
        if (dot < 0.2f) {
            dot = 0.2f;
        }
        Vu0SefScaleVectorXYZ(&scaledOffset, offset, dot);
        Vu0AddVectorXYZ(&unitDirection, &scaledOffset, &unitDirection);
        x3_MMathNormalizeVector2(&unitDirection, &unitDirection);
        Vu0SefScaleVectorXYZ(slideDisplacement, &unitDirection, directionLength);
    }
}

void x3_projectPointOntoSegment(Vector4 *projected, Vector4 *segmentEndpointA, Vector4 *segmentEndpointB,
                                Vector4 *point);
s32 x3_elevatorTestBox(s32 elevatorIndex);
void x3_elevatorBoxPush(s32 elevatorIndex, Vector4 *outVec, Vector4 *addend, XenoActor *pose);
float x3_xglSin(float angle);
float x3_xglCos(float angle);

/* outputVector.xyz += addend.xyz, w is kept. */
static inline void sefAddAssignVector(Vector4 *outputVector, const Vector4 *addend) {
    Vu0AddVectorXYZ(outputVector, outputVector, addend);
}

/* outputVector.xyz += addend.xyz, w is kept. */
static inline void sefAddSlideSumVector(Vector4 *outputVector, const Vector4 *addend) {
    Vu0AddVectorXYZ(outputVector, outputVector, addend);
}

/* Resolves actor movement dir against active slot bindings: accumulates slide and push displacements, pushes slot
 * targets back, records the first non-slide hit, clamps out to the length of dir, and applies the map-flag adjustment
 * (elevatorBoxPush). Returns 1 when at least one collision occurred. */
s32 x3_actorSlideMove(Vector4 *out, XenoActor *actor, Vector4 *dir, SlideProbeHit *hit) {
    AlignedVector4 slidePosition;
    union {
        AlignedVector4 vector;
        s32 words[4];
    } segment;
    AlignedVector4 scaledPush;
    AlignedVector4 hitPoint;
    AlignedVector4 pushSum;
    AlignedVector4 slideSum;
    AlignedVector4 slideDir;
    AlignedVector4 boxParams;
    s32 scanCursor;
    s32 scanKind;
    s32 hitCount;
    s32 hasSlide;
    XenoActor *hitEntry;
    SlotRuntime *owner;
    SlotPushTarget *target;
    SlotRuntime *slideOwner;
    SlotPushTarget *slideTarget;
    u32 slidePointPair;
    f32 scale;
    f32 radius;
    f32 height;
    f32 pushDot;
    f32 dirLength;
    f32 outLength;
    u32 mapFlags;
    s32 elevatorIndex;
    MapRecordGroup *colliderTable;

    memset(&pushSum, 0, 16);
    memset(&slideSum, 0, 16);
    scanCursor = 0;
    hitCount = 0;
    scanKind = 0;
    hasSlide = 0;
    height = actor->extents.y;
    radius = actor->radius;
    sefAddVector(&slidePosition, &actor->position, dir);
    hit->entry = 0;
    slidePointPair = actor->collision[0].hitEdge;
    colliderTable = actor->collision[0].block;
    if (slidePointPair != 0) {
        if (colliderTable != 0) {
            x3_projectPointOntoSegment(&slideDir, &colliderTable->vertices[slidePointPair & 0xFFFF],
                                       &colliderTable->vertices[slidePointPair >> 16], &actor->position);
            slideDir.y = 0.0f;
            sefSubVector(&slideDir, &actor->position, &slideDir);
            hasSlide = 1;
            x3_MMathNormalizeVector2(&slideDir, &slideDir);
        }
    }
    scale = 1.0f;
    while ((hitEntry = x3_slotBodyScanNext(&scanCursor, &scanKind)) != 0) {
        if (hitEntry->position.y + hitEntry->extents.y < slidePosition.y) {
            continue;
        }
        if (slidePosition.y + height < hitEntry->position.y) {
            continue;
        }
        if (hitEntry->shape == 0) {
            segment.vector.z = radius + hitEntry->radius;
            if (x3_xzSegmentRangeTest(&segment.vector.x, &hitPoint.x, &slidePosition.x, &hitEntry->position.x) == 0) {
                continue;
            }
        } else if (hitEntry->shape == 1) {
            boxParams.x = hitEntry->radius;
            boxParams.y = hitEntry->rotation.y;
            boxParams.z = hitEntry->extents.z;
            boxParams.w = radius + hitEntry->extents.w;
            if (x3_xzBoxSegmentPush(&segment.vector, &hitPoint, &boxParams, &slidePosition, &hitEntry->position,
                                    radius) == 0) {
                continue;
            }
        } else {
            continue;
        }
        if (scanKind == 0) {
            segment.vector.y = 0.0f;
            if (hasSlide != 0) {
                x3_slideDisplacementGet(&segment.vector, &segment.vector, &slideDir);
            }
            sefAddSlideSumVector(&slideSum, &segment.vector);
            sefAddAssignVector(&slidePosition, &segment.vector);
            hitCount++;
        } else if (scanKind == 2) {
            slideOwner = x3_slotBindingFetch(scanCursor - 1)->runtime;
            slideTarget = (SlotPushTarget *)slideOwner->savedValues[0].record;
            if (slideTarget != 0) {
                segment.vector.y = 0.0f;
                if (hasSlide != 0) {
                    x3_slideDisplacementGet(&segment.vector, &segment.vector, &slideDir);
                }
                sefAddSlideSumVector(&slideSum, &segment.vector);
                sefAddAssignVector(&slidePosition, &segment.vector);
                hitCount++;
            }
        } else {
            owner = x3_slotBindingFetch(scanCursor - 1)->runtime;
            target = (SlotPushTarget *)owner->savedValues[0].record;
            if (target != 0) {
                segment.vector.y = 0.0f;
                if (scanKind == 3) {
                    sefScaleVector(&scaledPush, &segment.vector, scale);
                    sefSubPushVector(target, &scaledPush);
                } else {
                    if (x3_fieldAiTalkRunning() == 0) {
                        sefScaleVector(&scaledPush, &segment.vector, target->push.w);
                        sefAddAssignVector(&pushSum, &scaledPush);
                        sefAddAssignVector(&slidePosition, &scaledPush);
                        hitCount++;
                    }
                    sefScaleVector(&scaledPush, &segment.vector, scale - target->push.w);
                    sefSubPushVector(target, &scaledPush);
                }
                owner->followFlag = 1000;
            }
        }
        if (hit->entry == 0) {
            if (scanKind != 0) {
                hit->entry = hitEntry;
                hit->localX = -hitPoint.x * x3_xglSin(actor->rotation.y) + -hitPoint.z * x3_xglCos(actor->rotation.y);
                hit->localZ =
                    hitPoint.x * x3_xglSin(hitEntry->rotation.y) + hitPoint.z * x3_xglCos(hitEntry->rotation.y);
            }
        }
    }
    if (hitCount != 0) {
        pushDot = dir->x * pushSum.x + dir->z * pushSum.z;
        dirLength = x3_MMathCalcLength(dir);
        if (pushDot < 0.0f) {
            Vu0SefAddVectorXYZ(out, dir, &pushSum);
            sefAddAssignVector(out, &slideSum);
        } else {
            Vu0SefAddVectorXYZ(out, dir, &slideSum);
        }
        outLength = x3_MMathCalcLength(out);
        if (dirLength != 0.0f) {
            if (dirLength < outLength) {
                x3_MMathNormalizeVector2(&segment.vector, out);
                sefScaleVector(out, &segment.vector, dirLength);
            }
        }
    }
    mapFlags = actor->collision[0].kind;
    if ((mapFlags & 0xFFFFFF00) == 0x200) {
        elevatorIndex = mapFlags & 0xF;
        if (x3_elevatorTestBox(elevatorIndex) != 0) {
            x3_elevatorBoxPush(elevatorIndex, out, out, actor);
        }
    }
    return hitCount != 0;
}

s32 x3_warningOffFramesGet();

/* Noticing state from the sense record (section 5) of the slot: 0 when there is none, 2 or 4 when the character senses
 * the player, 1 or 3 while it does not (flag 0x02000000 selects the 1/2 pair, which also needs the warning counter to
 * be zero). */
s32 x3_npcNoticeState(BehaviourWork *work) {
    SectionRecordHead *senseRecord;

    if ((work->bindingFlags->bindingBits & 0x02000000) != 0) {
        if (x3_cheat_enemies_ignore()) {
            return 1;
        }
        if (x3_warningOffFramesGet() == 0) {
            senseRecord = (SectionRecordHead *)work->runtime->savedValues[4].record;
            work->cachedMotionRecord = senseRecord;
            if (senseRecord == 0) {
                return 0;
            }
            if (senseRecord->doneFlag == 1) {
                return 2;
            }
        }
        return 1;
    }
    senseRecord = (SectionRecordHead *)work->runtime->savedValues[4].record;
    work->cachedMotionRecord = senseRecord;
    if (senseRecord == 0) {
        return 0;
    }
    if (senseRecord->doneFlag == 1) {
        return 4;
    }
    return 3;
}

/* Stores (SectionRecordHead *)runtime->savedValues[1].record in work->cachedMotionRecord; returns 1 when that motion
 * record's doneFlag is 1 (the motion finished). */
s32 x3_npcMotionDone(BehaviourWork *work) {
    SectionRecordHead *motionRecord;

    motionRecord = (SectionRecordHead *)work->runtime->savedValues[1].record;
    work->cachedMotionRecord = motionRecord;
    return motionRecord->doneFlag == 1;
}

/* Sets the range of work: with flag 0x02000000 a random pick (start 4 with end behaviour->secondPause, or
 * start 0 with end behaviour->firstPause); otherwise start 0 with end behaviour->secondPause. An end of -1 is resolved
 * by actorMotionLength. */
void x3_npcPickPauseFrames(BehaviourWork *work) {
    if ((work->bindingFlags->bindingBits & 0x02000000) != 0) {
        if ((u16)(x3_xglSRand() & 1) != 0) {
            work->rangeStart = 4;
            work->rangeEnd = work->behaviour->secondPause;
        } else {
            work->rangeStart = 0;
            work->rangeEnd = work->behaviour->firstPause;
        }
    } else {
        work->rangeStart = 0;
        work->rangeEnd = work->behaviour->secondPause;
    }
    if (work->rangeEnd == -1) {
        work->rangeEnd = x3_actorMotionLength((struct XenoActor *)work->actorState, work->rangeStart);
    }
}

s32 x3_isOutsideRadius3D(void *, void *, f32);

/* Returns 1 when the player is outside behaviour->giveUpDistance (3D) or the warning counter (warningOffFramesGet) is
 * nonzero, i.e. the chase ends; otherwise 0. */
s32 x3_npcChaseShouldEnd(BehaviourWork *work) {
    s32 needsUpdate;

    if (x3_cheat_enemies_ignore() && work != 0 && work->bindingFlags != 0 &&
        (work->bindingFlags->bindingBits & 0x02000000) != 0) {
        return 1;
    }
    if ((x3_isOutsideRadius3D(&work->targetActor->position, &work->actorState->position,
                              work->behaviour->giveUpDistance) != 0) ||
        (needsUpdate = x3_warningOffFramesGet(), (needsUpdate != 0))) {
        needsUpdate = 1;
    }
    return needsUpdate;
}

void x3_slotRecordPutFloat(f32);

/* difference.xyz = minuend.xyz - subtrahend.xyz (VU0 vsub.xyz); w is minuend.w. */
static inline void subtractVectorXYZ(AlignedVector4 *difference, const AlignedVector4 *minuend,
                                     const DoublewordAlignedVector4 *subtrahend) {
    Vu0SubVectorXYZ(difference, minuend, subtrahend);
}

void x3_slotRecordAppendSubBlock(void *);

/* Steps a probe point up to 10 times toward the block behaviour (UnduCheck, bodyPositionClear checks), then
 * writes the work record through slotRecordOpenAt and slotRecordPutFloat. */
void x3_behaviourWriteRandomPointStep(BehaviourWork *work) {
    AlignedVector4 probePosition;
    BehaviourRecord *behaviour;
    MapRecord *savedProbeRecord;
    s32 probeCount;
    s32 probeResult;
    SlotBinding *bindingFlags;
    s32 flagWord;

    work->value50 = (work->behaviour->territoryRadius - work->actorState->radius) * 0.99f;
    work->collision.block = work->actorState->collision[0].block;
    work->collision.record = 0;
    x3_UnduCheck(&work->behaviour->vector10, 0, &work->collision);
    probeCount = 0;
    do {
        savedProbeRecord = work->collision.record;
        x3_vectorRandomOffsetXZ(&probePosition, &work->behaviour->vector10, work->value50);
        behaviour = work->behaviour;
        subtractVectorXYZ(&work->vector20, &probePosition, &behaviour->vector10);
        probePosition = behaviour->vector10;
        probeCount++;
        x3_UnduCheck(&probePosition, &work->vector20, &work->collision);
        work->collision.record = savedProbeRecord;
        probeResult = x3_bodyPositionClear(&probePosition, work);
        if (probeResult != 0) {
            break;
        }
    } while (probeCount < 10);

    x3_slotRecordOpen(work->packetHandle, 0, 0, 2);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 1, 26);
    x3_slotRecordAppendSubBlock(0);
    x3_slotRecordAppendSubBlock(&probePosition);
    x3_slotRecordPutFloat(work->value5C);
    x3_slotRecordFlushNoop();

    bindingFlags = work->bindingFlags;
    flagWord = (bindingFlags->bindingBits & 0x7fffffff) | 0x40000000;
    bindingFlags->bindingBits = flagWord;
    if (flagWord & 0x02000000) {
        x3_slotRecordOpenAt(work->packetHandle, 0, 5, 18);
        x3_slotRecordPutFloat(work->behaviour->senseValues[0]);
        x3_slotRecordPutFloat(work->behaviour->senseValues[1]);
        x3_slotRecordPutFloat(work->behaviour->senseValues[2]);
        x3_slotRecordFlushNoop();
    } else {
        x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0);
        x3_slotRecordFlushNoop();
    }
    x3_slotRecordOpenAt(work->packetHandle, 0, 3, 14);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 4, 0);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 2, 19);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 6, 29);
    x3_slotRecordFlushNoop();
}

/* Writes a block record (type 2): the sub-block pair, value5C, behaviour value60 and value64, then the position when
 * flag 0x02000000 is set. Sets flag bit 30 and clears bit 31. */
void x3_behaviourWriteArcStep(BehaviourWork *work) {
    SlotBinding *streamFlagWord;
    s32 updatedFlags;

    x3_slotRecordOpen(work->packetHandle, 0, 0, 2);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 1, 0x1C);
    x3_slotRecordAppendSubBlock(0);
    x3_slotRecordAppendSubBlock(work->behaviour->subBlockBytes);
    x3_slotRecordPutFloat(work->value5C);
    x3_slotRecordPutFloat(work->behaviour->value60);
    x3_slotRecordPutWord(work->behaviour->value64);
    x3_slotRecordFlushNoop();
    streamFlagWord = work->bindingFlags;
    updatedFlags = (streamFlagWord->bindingBits & 0x7FFFFFFF) | 0x40000000;
    streamFlagWord->bindingBits = updatedFlags;
    if (updatedFlags & 0x02000000) {
        x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0x12);
        x3_slotRecordPutFloat(work->behaviour->senseValues[0]);
        x3_slotRecordPutFloat(work->behaviour->senseValues[1]);
        x3_slotRecordPutFloat(work->behaviour->senseValues[2]);
        x3_slotRecordFlushNoop();
    } else {
        x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0);
        x3_slotRecordFlushNoop();
    }
    x3_slotRecordOpenAt(work->packetHandle, 0, 3, 0xE);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 4, 0);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 2, 0x13);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 6, 0x1D);
    x3_slotRecordFlushNoop();
}

/* Writes a state record: type 6 when recordFormat is 1000, otherwise type 5 with recordFormat as a halfword. Then sets
 * flag bit 30 and clears bit 31. */
void x3_behaviourWriteFollowSlotStep(BehaviourWork *work) {
    SlotBinding *streamFlagWord;
    s32 updatedFlags;
    s32 packetHandle;

    packetHandle = work->packetHandle;
    if (work->recordFormat == 0x3E8) {
        x3_slotRecordOpen(packetHandle, 0, 0, 6);
        x3_slotRecordAppendSubBlock(0);
        x3_slotRecordPutFloat(work->actorState->radius);
        x3_slotRecordFlushNoop();
    } else {
        x3_slotRecordOpen(packetHandle, 0, 0, 5);
        x3_slotRecordAppendSubBlock(0);
        x3_slotRecordPutFloat(work->actorState->radius);
        x3_slotRecordPutHalfword(work->recordFormat);
        x3_slotRecordFlushNoop();
    }
    x3_slotRecordOpenAt(work->packetHandle, 0, 1, 0x18);
    x3_slotRecordAppendSubBlock(0);
    x3_slotRecordAppendSubBlock(0);
    x3_slotRecordPutFloat(work->value5C);
    x3_slotRecordFlushNoop();
    streamFlagWord = work->bindingFlags;
    updatedFlags = (streamFlagWord->bindingBits & 0x7FFFFFFF) | 0x40000000;
    streamFlagWord->bindingBits = updatedFlags;
    x3_slotRecordOpenAt(work->packetHandle, 0, 3, 0xE);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 4, 0xC);
    x3_slotRecordPutWord(work->recordFormat);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 2, 0x13);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 6, 0x1D);
    x3_slotRecordFlushNoop();
}

/* Writes a range record (type 1): the position when flag 0x02000000 is set, then rangeStart and rangeEnd as halfwords.
 * Clears flag bits 30 and 31, then runs UnduCheck on the actor position block. */
void x3_behaviourWriteStandRangeStep(BehaviourWork *work) {
    SlotBinding *streamFlagWord;
    s32 updatedFlags;
    XenoActor *actorState;

    x3_slotRecordOpen(work->packetHandle, 0, 0, 1);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 1, 0x16);
    x3_slotRecordFlushNoop();
    streamFlagWord = work->bindingFlags;
    updatedFlags = streamFlagWord->bindingBits & 0x3FFFFFFF;
    streamFlagWord->bindingBits = updatedFlags;
    if (updatedFlags & 0x02000000) {
        x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0x12);
        x3_slotRecordPutFloat(work->behaviour->senseValues[0]);
        x3_slotRecordPutFloat(work->behaviour->senseValues[1]);
        x3_slotRecordPutFloat(work->behaviour->senseValues[2]);
        x3_slotRecordFlushNoop();
    } else {
        x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0);
        x3_slotRecordFlushNoop();
    }
    x3_slotRecordOpenAt(work->packetHandle, 0, 3, 0);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 4, 0);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 2, 0x14);
    x3_slotRecordPutHalfword(work->rangeStart);
    x3_slotRecordPutHalfword(work->rangeEnd);
    x3_slotRecordPutHalfword(0);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 6, 0x1D);
    x3_slotRecordFlushNoop();
    actorState = work->actorState;
    x3_UnduCheck(&actorState->position, 0, actorState->collision);
}

/* Writes a mode record (type 1): the position when flag 0x02000000 is set, a field 3 payload (value60 and word 1000 for
 * recordFormat 1, otherwise value50 and value60), then rangeStart and rangeEnd as halfwords. Clears flag bits 30 and
 * 31, then runs UnduCheck on the actor position block. */
void x3_behaviourWriteStandFaceStep(BehaviourWork *work) {
    SlotBinding *streamFlagWord;
    s32 updatedFlags;
    s32 packetHandle;
    XenoActor *actorState;

    x3_slotRecordOpen(work->packetHandle, 0, 0, 1);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 1, 0x16);
    x3_slotRecordFlushNoop();
    streamFlagWord = work->bindingFlags;
    updatedFlags = streamFlagWord->bindingBits & 0x3FFFFFFF;
    streamFlagWord->bindingBits = updatedFlags;
    if (updatedFlags & 0x02000000) {
        x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0x12);
        x3_slotRecordPutFloat(work->behaviour->senseValues[0]);
        x3_slotRecordPutFloat(work->behaviour->senseValues[1]);
        x3_slotRecordPutFloat(work->behaviour->senseValues[2]);
        x3_slotRecordFlushNoop();
    } else {
        x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0);
        x3_slotRecordFlushNoop();
    }
    packetHandle = work->packetHandle;
    if (work->recordFormat == 1) {
        x3_slotRecordOpenAt(packetHandle, 0, 3, 0xF);
        x3_slotRecordPutFloat(work->value60);
        x3_slotRecordPutWord(0x3E8);
        x3_slotRecordFlushNoop();
    } else {
        x3_slotRecordOpenAt(packetHandle, 0, 3, 0x11);
        x3_slotRecordPutFloat(work->value50);
        x3_slotRecordPutFloat(work->value60);
        x3_slotRecordFlushNoop();
    }
    x3_slotRecordOpenAt(work->packetHandle, 0, 4, 0);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 2, 0x14);
    x3_slotRecordPutHalfword(work->rangeStart);
    x3_slotRecordPutHalfword(work->rangeEnd);
    x3_slotRecordPutHalfword(0);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 6, 0x1D);
    x3_slotRecordFlushNoop();
    actorState = work->actorState;
    x3_UnduCheck(&actorState->position, 0, actorState->collision);
}

/* Writes a simple record (type 1): value5C, the position when flag 0x02000000 is set, then rangeStart and rangeEnd as
 * halfwords. Sets flag bit 30 and clears bit 31. */
void x3_behaviourWriteStepToPointStep(BehaviourWork *work) {
    SlotBinding *streamFlagWord;
    s32 updatedFlags;

    x3_slotRecordOpen(work->packetHandle, 0, 0, 1);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 1, 0x17);
    x3_slotRecordAppendSubBlock(0);
    x3_slotRecordAppendSubBlock(0);
    x3_slotRecordPutFloat(work->value5C);
    x3_slotRecordFlushNoop();
    streamFlagWord = work->bindingFlags;
    updatedFlags = (streamFlagWord->bindingBits & 0x7FFFFFFF) | 0x40000000;
    streamFlagWord->bindingBits = updatedFlags;
    if (updatedFlags & 0x02000000) {
        x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0x12);
        x3_slotRecordPutFloat(work->behaviour->senseValues[0]);
        x3_slotRecordPutFloat(work->behaviour->senseValues[1]);
        x3_slotRecordPutFloat(work->behaviour->senseValues[2]);
        x3_slotRecordFlushNoop();
    } else {
        x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0);
        x3_slotRecordFlushNoop();
    }
    x3_slotRecordOpenAt(work->packetHandle, 0, 3, 0xE);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 4, 0);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 2, 0x15);
    x3_slotRecordPutHalfword(work->rangeStart);
    x3_slotRecordPutHalfword(work->rangeEnd);
    x3_slotRecordPutHalfword(0);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 6, 0x1D);
    x3_slotRecordFlushNoop();
}

/* Writes a minimal record (type 2): value5C and the position unconditionally. Clears flag bits 30 and 31. */
void x3_behaviourWriteGoToPointStep(BehaviourWork *work) {
    SlotBinding *streamFlagWord;

    x3_slotRecordOpen(work->packetHandle, 0, 0, 2);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 1, 0x1B);
    x3_slotRecordAppendSubBlock(0);
    x3_slotRecordAppendSubBlock(work);
    x3_slotRecordPutFloat(work->value5C);
    x3_slotRecordFlushNoop();
    streamFlagWord = work->bindingFlags;
    streamFlagWord->bindingBits &= 0x3FFFFFFF;
    x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0x12);
    x3_slotRecordPutFloat(work->behaviour->senseValues[0]);
    x3_slotRecordPutFloat(work->behaviour->senseValues[1]);
    x3_slotRecordPutFloat(work->behaviour->senseValues[2]);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 3, 0xE);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 4, 0);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 2, 0x13);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 6, 0x1D);
    x3_slotRecordFlushNoop();
}

/* Writes the record of a behaviour work (second variant). Its flag word gets bit 30 set and bit 31 cleared. */
void x3_behaviourWriteFollowAgentStep(BehaviourWork *work) {
    SlotBinding *streamFlagWord;
    s32 updatedFlags;

    x3_slotRecordOpen(work->packetHandle, 0, 0, 4);
    x3_slotRecordAppendSubBlock(work);
    x3_slotRecordPutFloat(work->actorState->radius);
    x3_slotRecordPutWord(0);
    x3_slotRecordPutWord(0);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 1, 0x18);
    x3_slotRecordAppendSubBlock(0);
    x3_slotRecordAppendSubBlock(0);
    x3_slotRecordPutFloat(work->value5C);
    x3_slotRecordFlushNoop();
    streamFlagWord = work->bindingFlags;
    updatedFlags = (streamFlagWord->bindingBits & 0x7FFFFFFF) | 0x40000000;
    streamFlagWord->bindingBits = updatedFlags;
    if (updatedFlags & 0x02000000) {
        x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0x12);
        x3_slotRecordPutFloat(work->behaviour->senseValues[0]);
        x3_slotRecordPutFloat(work->behaviour->senseValues[1]);
        x3_slotRecordPutFloat(work->behaviour->senseValues[2]);
        x3_slotRecordFlushNoop();
    } else {
        x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0);
        x3_slotRecordFlushNoop();
    }
    x3_slotRecordOpenAt(work->packetHandle, 0, 3, 0xE);
    x3_slotRecordFlushNoop();
    work->value04 = work->value04 + work->actorState->extents.y;
    work->value0C = 1.0f;
    x3_slotRecordOpenAt(work->packetHandle, 0, 4, 0xB);
    x3_slotRecordAppendSubBlock(work);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 2, 0x13);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 6, 0x1D);
    x3_slotRecordFlushNoop();
}

typedef struct HalfwordView {
    s16 value;
} HalfwordView;

/* Writes the record of a behaviour work (third variant). behaviour->value58 == 1000 selects the first record header;
 * both paths share the tail that sets flag bit 30 and clears bit 31. */
void x3_behaviourWriteFollowAtDistanceStep(BehaviourWork *work) {
    SlotBinding *streamFlagWord;
    s32 updatedFlags;

    if (work->behaviour->value58 == 1000) {
        x3_slotRecordOpen(work->packetHandle, 0, 0, 6);
        x3_slotRecordAppendSubBlock(0);
        x3_slotRecordPutFloat(work->actorState->radius);
        x3_slotRecordPutWord(0);
        x3_slotRecordPutWord(0);
        x3_slotRecordFlushNoop();
    } else {
        x3_slotRecordOpen(work->packetHandle, 0, 0, 5);
        x3_slotRecordAppendSubBlock(0);
        x3_slotRecordPutFloat(work->actorState->radius);
        x3_slotRecordPutHalfword(((HalfwordView *)&work->behaviour->value58)->value);
        x3_slotRecordFlushNoop();
    }
    x3_slotRecordOpenAt(work->packetHandle, 0, 1, 0x19);
    x3_slotRecordAppendSubBlock(0);
    x3_slotRecordAppendSubBlock(0);
    x3_slotRecordPutFloat(work->value5C);
    x3_slotRecordPutFloat(work->behaviour->value50);
    x3_slotRecordPutFloat(work->behaviour->value54);
    x3_slotRecordFlushNoop();
    streamFlagWord = work->bindingFlags;
    updatedFlags = (streamFlagWord->bindingBits & 0x7FFFFFFF) | 0x40000000;
    streamFlagWord->bindingBits = updatedFlags;
    x3_slotRecordOpenAt(work->packetHandle, 0, 3, 0x10);
    x3_slotRecordPutFloat(0.1f);
    x3_slotRecordPutWord(work->behaviour->value58);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 4, 0xC);
    x3_slotRecordPutWord(work->behaviour->value58);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 2, 0x13);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 6, 0x1D);
    x3_slotRecordFlushNoop();
}

/* Writes the record of a behaviour work (fourth variant). Its flag word gets bits 30 and 31 set and its record
 * counter (bits 8..15) advanced; behaviour->value58 == 1000 resets the counter to 0. */
void x3_behaviourWriteOrbitStep(BehaviourWork *work) {
    SlotBinding *streamFlagWord;
    s32 recordCounter;

    if (work->behaviour->value58 == 1000) {
        x3_slotRecordOpen(work->packetHandle, 0, 0, 9);
        x3_slotRecordAppendSubBlock(0);
        x3_slotRecordPutFloat(work->actorState->radius);
        x3_slotRecordPutHalfword(0);
        x3_slotRecordPutHalfword(work->behaviour->value5C);
        x3_slotRecordPutHalfword(work->behaviour->value5E);
        x3_slotRecordPutHalfword(work->behaviour->value60Half);
        x3_slotRecordPutFloat(work->behaviour->value64Float);
        x3_slotRecordFlushNoop();
    } else {
        x3_slotRecordOpen(work->packetHandle, 0, 0, 8);
        x3_slotRecordAppendSubBlock(0);
        x3_slotRecordPutFloat(work->actorState->radius);
        x3_slotRecordPutHalfword(work->behaviour->value58);
        x3_slotRecordPutHalfword(work->behaviour->value5C);
        x3_slotRecordPutHalfword(work->behaviour->value5E);
        x3_slotRecordPutHalfword(work->behaviour->value60Half);
        x3_slotRecordPutFloat(work->behaviour->value64Float);
        x3_slotRecordFlushNoop();
    }
    x3_slotRecordOpenAt(work->packetHandle, 0, 1, 25);
    x3_slotRecordAppendSubBlock(0);
    x3_slotRecordAppendSubBlock(0);
    x3_slotRecordPutFloat(work->value5C);
    x3_slotRecordPutFloat(work->behaviour->value50);
    x3_slotRecordPutFloat(work->behaviour->value54);
    x3_slotRecordFlushNoop();
    streamFlagWord = work->bindingFlags;
    streamFlagWord->bindingBits |= 0xC0000000;
    recordCounter = work->behaviour->value58;
    if (recordCounter == 1000) {
        streamFlagWord->bindingBits = streamFlagWord->bindingBits & 0xFFFF00FF;
    } else {
        recordCounter = recordCounter + 1;
        streamFlagWord->bindingBits = (streamFlagWord->bindingBits & 0xFFFF00FF) + ((recordCounter & 0xFF) << 8);
    }
    x3_slotRecordOpenAt(work->packetHandle, 0, 3, 14);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 4, 12);
    x3_slotRecordPutWord(work->behaviour->value58);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 2, 19);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(work->packetHandle, 0, 6, 29);
    x3_slotRecordFlushNoop();
}

void x3_walkMeshRandomTriangleCentroid(Vector4 *destination, MapRecordGroup *mesh);

/* Request handler: a four-state machine on request->state: 0 writes the first record and moves to 1; 1 waits
 * for (SectionRecordHead *)runtime->savedValues[0].record to be ready, then moves to 2; 2 writes the second record and
 * moves to 3; 3 waits for the load again and returns to 0. */
void x3_npcBehaviourRoundTrip(void) {
    BehaviourWork *work;
    RecordDoneView *request;

    work = (BehaviourWork *)x3_fieldAiWorkBlockGet();
    request = (RecordDoneView *)x3_fieldAiCurrentRecordGet();
    work->request = request;
    if (request->state == 0) {
        DoublewordAlignedVector4 recordBlock = {-18.71f, 0.0f, 0.29f, 1.0f};

        request->state = 1;
        x3_walkMeshRandomTriangleCentroid(&recordBlock, work->actorState->collision[0].block);
        x3_slotRecordOpen(work->packetHandle, 0, 0, 4);
        x3_slotRecordAppendSubBlock(&recordBlock);
        x3_slotRecordPutFloat(1.8f);
        x3_slotRecordPutWord(0);
        x3_slotRecordPutWord(0);
        x3_slotRecordFlushNoop();
        x3_slotRecordOpenAt(work->packetHandle, 0, 1, 0x18);
        x3_slotRecordAppendSubBlock(0);
        x3_slotRecordAppendSubBlock(0);
        x3_slotRecordPutFloat(0.03f);
        x3_slotRecordFlushNoop();
        work->bindingFlags->bindingBits = (work->bindingFlags->bindingBits & 0x7FFFFFFF) | 0x40000000;
        x3_slotRecordOpenAt(work->packetHandle, 0, 3, 0xE);
        x3_slotRecordFlushNoop();
        x3_slotRecordOpenAt(work->packetHandle, 0, 4, 0xB);
        x3_slotRecordAppendSubBlock(&recordBlock);
        x3_slotRecordFlushNoop();
        x3_slotRecordOpenAt(work->packetHandle, 0, 2, 0x13);
        x3_slotRecordFlushNoop();
        x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0);
        x3_slotRecordFlushNoop();
        x3_slotRecordOpenAt(work->packetHandle, 0, 6, 0x1D);
        x3_slotRecordFlushNoop();
        (work->bindingFlags)->stateFlags |= 1;
    } else if (request->state == 1) {
        work->cachedMotionRecord = (SectionRecordHead *)work->runtime->savedValues[0].record;
        if (work->cachedMotionRecord->doneFlag == 1) {
            request->state = 2;
        }
        return;
    } else if (request->state == 2) {
        request->state = 3;
        x3_slotRecordOpen(work->packetHandle, 0, 0, 6);
        x3_slotRecordAppendSubBlock(0);
        x3_slotRecordPutFloat(1.8f);
        x3_slotRecordPutWord(0);
        x3_slotRecordPutWord(0);
        x3_slotRecordFlushNoop();
        x3_slotRecordOpenAt(work->packetHandle, 0, 1, 0x18);
        x3_slotRecordAppendSubBlock(0);
        x3_slotRecordAppendSubBlock(0);
        x3_slotRecordPutFloat(0.03f);
        x3_slotRecordFlushNoop();
        work->bindingFlags->bindingBits = (work->bindingFlags->bindingBits & 0x7FFFFFFF) | 0x40000000;
        x3_slotRecordOpenAt(work->packetHandle, 0, 3, 0xE);
        x3_slotRecordFlushNoop();
        x3_slotRecordOpenAt(work->packetHandle, 0, 4, 0xC);
        x3_slotRecordPutWord(0x3E8);
        x3_slotRecordFlushNoop();
        x3_slotRecordOpenAt(work->packetHandle, 0, 2, 0x13);
        x3_slotRecordFlushNoop();
        x3_slotRecordOpenAt(work->packetHandle, 0, 5, 0);
        x3_slotRecordFlushNoop();
        x3_slotRecordOpenAt(work->packetHandle, 0, 6, 0x1D);
        x3_slotRecordFlushNoop();
        (work->bindingFlags)->stateFlags |= 1;
    } else if (request->state == 3) {
        work->cachedMotionRecord = (SectionRecordHead *)work->runtime->savedValues[0].record;
        if (work->cachedMotionRecord->doneFlag == 1) {
            request->state = 0;
        }
        return;
    }
}

/* Behaviour program: a state machine on work->behaviour->state (0..4) that writes the record routePoints and
 * sets the doneFlag bit of the flag word; state 4 waits for the cached load and returns to 0. */
void x3_npcBehaviourWander(void) {
    BehaviourWork *work;
    s32 loadStatus;

    work = (BehaviourWork *)x3_fieldAiWorkBlockGet();
    switch (work->behaviour->state) {
    case 0:
        work->value5C = work->behaviour->walkSpeed;
        x3_behaviourWriteRandomPointStep(work);
        work->behaviour->state = 1;
        work->behaviour->stepCount = 0;
        (work->bindingFlags)->stateFlags |= 1;
        return;
    case 1:
        loadStatus = x3_npcNoticeState(work);
        if (loadStatus == 2) {
            work->rangeStart = 3;
            work->rangeEnd = x3_actorMotionLength((struct XenoActor *)work->actorState, 3);
            work->recordFormat = 1;
            x3_behaviourWriteStandFaceStep(work);
            (work->bindingFlags)->stateFlags |= 1;
            work->behaviour->state = loadStatus;
            return;
        }
        work->cachedMotionRecord = (SectionRecordHead *)work->runtime->savedValues[0].record;
        if (work->cachedMotionRecord->doneFlag != 1) {
            return;
        }
        work->behaviour->stepCount = work->behaviour->stepCount + 1;
        if (work->behaviour->stepCount >= work->behaviour->legsPerPause) {
            x3_npcPickPauseFrames(work);
            work->value5C = work->behaviour->runSpeed;
            x3_behaviourWriteStepToPointStep(work);
            (work->bindingFlags)->stateFlags |= 1;
            work->behaviour->state = 4;
            work->behaviour->stepCount = 0;
            return;
        }
        work->value5C = work->behaviour->walkSpeed;
        x3_behaviourWriteRandomPointStep(work);
        (work->bindingFlags)->stateFlags |= 1;
        return;
    case 2:
        if (x3_npcMotionDone(work) == 0) {
            return;
        }
        work->recordFormat = 1000;
        work->value5C = work->behaviour->runSpeed;
        x3_behaviourWriteFollowSlotStep(work);
        (work->bindingFlags)->stateFlags |= 1;
        work->behaviour->state = 3;
        return;
    case 3:
        x3_npcRaiseWarning();
        if (x3_npcChaseShouldEnd(work) == 0) {
            return;
        }
        work->rangeStart = 0;
        work->rangeEnd = work->behaviour->firstPause;
        x3_behaviourWriteStandRangeStep(work);
        (work->bindingFlags)->stateFlags |= 1;
        work->behaviour->state = 4;
        return;
    case 4:
        if (x3_npcMotionDone(work) == 0) {
            return;
        }
        work->behaviour->state = 0;
        work->behaviour->stepCount = 0;
        return;
    default: return;
    }
}

s32 x3_isPointInsideRotatedEllipse(Vector4 *point, void *factors, f32 angle);
void x3_positionOnRotatedEllipse(Vector4 *outPosition, Vector4 *basePosition, Vector4 *ellipseParam, f32 angle);

/* Behaviour program: a state machine on behaviour->state (0..5) that writes one record per step
 * and returns to state 0 when the work is done. */
void x3_npcBehaviourEllipse(void) {
    BehaviourWork *work;
    BehaviourRecord *behaviour;
    s32 loadStatus;
    work = (BehaviourWork *)x3_fieldAiWorkBlockGet();
    behaviour = work->behaviour;
    switch (behaviour->state) {
    case 0:
        work->value5C = behaviour->walkSpeed;
        x3_behaviourWriteArcStep(work);
        (work->bindingFlags)->stateFlags |= 1;
        work->behaviour->state = 1;
        return;
    case 1:
        loadStatus = x3_npcNoticeState(work);
        if (loadStatus != 2) {
            return;
        }
        work->rangeStart = 3;
        work->rangeEnd = x3_actorMotionLength((struct XenoActor *)work->actorState, 3);
        work->recordFormat = 1;
        x3_behaviourWriteStandFaceStep(work);
        (work->bindingFlags)->stateFlags |= 1;
        work->behaviour->state = loadStatus;
        return;
    case 2:
        if (x3_npcMotionDone(work) == 0) {
            return;
        }
        work->recordFormat = 0x3E8;
        work->value5C = work->behaviour->runSpeed;
        x3_behaviourWriteFollowSlotStep(work);
        (work->bindingFlags)->stateFlags |= 1;
        work->behaviour->state = 3;
        return;
    case 3:
        x3_npcRaiseWarning();
        if (x3_npcChaseShouldEnd(work) == 0) {
            return;
        }
        work->rangeStart = 0;
        work->rangeEnd = work->behaviour->firstPause;
        x3_behaviourWriteStandRangeStep(work);
        (work->bindingFlags)->stateFlags |= 1;
        work->behaviour->state = 4;
        return;
    case 4:
        if (x3_npcMotionDone(work) == 0) {
            return;
        }
        x3_positionOnRotatedEllipse((Vector4 *)work, &work->actorState->position, (Vector4 *)&work->behaviour->value50,
                                    work->behaviour->value60);
        work->value5C = work->behaviour->walkSpeed;
        x3_behaviourWriteFollowAgentStep(work);
        (work->bindingFlags)->stateFlags |= 1;
        work->behaviour->state = 5;
        return;
    case 5:
        if (x3_npcNoticeState(work) == 2) {
            work->recordFormat = 0x3E8;
            work->value5C = work->behaviour->runSpeed;
            x3_behaviourWriteFollowSlotStep(work);
            (work->bindingFlags)->stateFlags |= 1;
            work->behaviour->state = 3;
        } else {
            if (x3_isPointInsideRotatedEllipse(&work->actorState->position, &work->behaviour->value50,
                                               work->behaviour->value60) != 0 ||
                (work->cachedMotionRecord = (SectionRecordHead *)work->runtime->savedValues[0].record,
                 work->cachedMotionRecord->doneFlag == 1)) {
                work->behaviour->state = 0;
            }
        }
        return;
    default: return;
    }
}

/* kept apart: record head (VectorBlock16) at +0x10 and its record-machine fields differ from BehaviourRecord */
/* kept apart: record head at +0x00 and record table fields differ from BehaviourWork */
/* Behaviour program (record writer) on behaviour->state (0..8 and 12): writes the range, mode and state routePoints as
 * the load and cache checks of each state allow. */
void x3_npcBehaviourStand(void) {
    BehaviourWork *work;

    work = (BehaviourWork *)x3_fieldAiWorkBlockGet();
    switch (work->behaviour->state) {
    case 0:
        work->rangeStart = 0;
        work->rangeEnd = work->behaviour->firstPause;
        x3_behaviourWriteStandRangeStep(work);
        work->bindingFlags->stateFlags |= 1;
        work->behaviour->state = 1;
        break;
    case 1:
        if (work->behaviour->variant != 0) {
            if (x3_npcNoticeState(work) == 2) {
                work->rangeStart = 3;
                work->rangeEnd = x3_actorMotionLength((struct XenoActor *)work->actorState, 3);
                work->recordFormat = 1;
                x3_behaviourWriteStandFaceStep(work);
                work->bindingFlags->stateFlags |= 1;
                work->behaviour->state = 12;
            }
        } else {
            if (x3_npcNoticeState(work) == 2) {
                work->recordFormat = 1;
                work->rangeEnd = work->behaviour->firstPause;
                work->rangeStart = 0;
                x3_behaviourWriteStandFaceStep(work);
                work->bindingFlags->stateFlags |= 1;
                work->behaviour->state = 5;
            }
        }
        break;
    case 12:
        if (x3_npcMotionDone(work)) {
            work->recordFormat = 1000;
            work->value5C = work->behaviour->runSpeed;
            x3_behaviourWriteFollowSlotStep(work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 2;
        }
        break;
    case 2:
        x3_npcRaiseWarning();
        if (x3_npcChaseShouldEnd(work) != 0) {
            work->rangeStart = 0;
            work->rangeEnd = work->behaviour->firstPause;
            x3_behaviourWriteStandRangeStep(work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 3;
        }
        break;
    case 3:
        if (x3_npcMotionDone(work)) {
            work->head = work->behaviour->headBlock;
            work->value5C = work->behaviour->walkSpeed;
            x3_behaviourWriteFollowAgentStep(work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 4;
        }
        break;
    case 4:
        if (x3_npcNoticeState(work) == 2) {
            work->rangeStart = 3;
            work->rangeEnd = x3_actorMotionLength((struct XenoActor *)work->actorState, 3);
            work->recordFormat = 1;
            x3_behaviourWriteStandFaceStep(work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 12;
        } else if (x3_isOutsideRadiusXZ(&work->behaviour->vector10, &work->actorState->position,
                                        work->actorState->radius) == 0) {
            work->rangeStart = 0;
            work->rangeEnd = work->behaviour->firstPause;
            work->value50 = work->behaviour->homeFacing;
            work->recordFormat = 0;
            x3_behaviourWriteStandFaceStep(work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 1;
        }
        break;
    case 5:
        if (x3_npcNoticeState(work) == 1) {
            work->rangeStart = 0;
            work->rangeEnd = work->behaviour->firstPause;
            x3_behaviourWriteStandRangeStep(work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 6;
        }
        break;
    case 6:
        if (x3_npcMotionDone(work)) {
            work->rangeStart = 0;
            work->rangeEnd = work->behaviour->firstPause;
            work->value50 = work->behaviour->homeFacing;
            work->recordFormat = 0;
            x3_behaviourWriteStandFaceStep(work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 1;
        } else if (work->behaviour->variant == 0) {
            if (x3_npcNoticeState(work) == 2) {
                work->recordFormat = 1;
                work->rangeEnd = work->behaviour->firstPause;
                work->rangeStart = 0;
                x3_behaviourWriteStandFaceStep(work);
                work->bindingFlags->stateFlags |= 1;
                work->behaviour->state = 5;
            }
        }
        break;
    case 7:
        work->rangeEnd = work->behaviour->firstPause;
        work->value50 = work->behaviour->homeFacing;
        work->rangeStart = 0;
        work->recordFormat = 0;
        x3_behaviourWriteStandFaceStep(work);
        work->bindingFlags->stateFlags |= 1;
        work->behaviour->state = 8;
        break;
    case 8:
        if (x3_npcMotionDone(work)) {
            work->rangeStart = 0;
            work->rangeEnd = work->behaviour->firstPause;
            x3_behaviourWriteStandRangeStep(work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 1;
        }
        break;
    default: break;
    }
}

/* kept apart: +0x1C is senseRecord here, steeringRecord in SlotBehaviourView */
/* kept apart: KindDataHead at +0x50 and record fields differ from BehaviourRecord */
/* kept apart: record head at +0x00 and sub-block fields differ from BehaviourWork */
typedef struct RouteWalkWork {
    DoublewordAlignedVector4 head; /* +0x00: record head copied by the state machine */
    unsigned char unk_10[0x40];
    f32 value50; /* +0x50 */
    unsigned char unk_54[0x8];
    f32 value5C;      /* +0x5C */
    f32 value60;      /* +0x60 */
    s32 recordFormat; /* +0x64: 1 and 0x3E8 select the record variants */
    unsigned char unk_68[0x4];
    s32 rangeEnd;   /* +0x6C */
    s32 rangeStart; /* +0x70 */
    unsigned char unk_74[0x7C - 0x74];
    FIELDAI_WORK_TAIL_T(BehaviourRecord, KindDataHead, void, SectionRecordHead, Vector4);
} RouteWalkWork;
FIELDAI_WORK_VIEW_CHECK(RouteWalkWork);

/* walkSubject.xyz -= &right->position.xyz (VU0 vsub.xyz); w is kept. */
static inline void routeSubXYZ(RouteWalkWork *walkSubject, XenoActor *right) {
    Vu0SubVectorXYZ((Vector4 *)walkSubject, (Vector4 *)walkSubject, &right->position);
}

/* Behaviour program (route walk, types 4 and 5): steps subBlock->index through the record table (limit 2 or more) on
 * the state machine behaviour->state (0..6, 13) and writes the mode, minimal and range routePoints of each step. */
void x3_npcBehaviourPatrol(void) {
    RouteWalkWork *work;

    work = (RouteWalkWork *)x3_fieldAiWorkBlockGet();
    work->subBlock = &work->behaviour->subBlock;
    if (work->subBlock->limit < 2) {
        return;
    }
    switch (work->behaviour->state) {
    case 0:
        work->subBlock->index = 0;
        work->behaviour->stepCount = 0;
        work->head = work->routePoints[work->subBlock->index];
        work->value5C = work->behaviour->walkSpeed;
        x3_behaviourWriteGoToPointStep((BehaviourWork *)work);
        work->bindingFlags->stateFlags |= 1;
        work->behaviour->state = 1;
        break;
    case 1:
        work->recordFormat = x3_npcNoticeState((BehaviourWork *)work);
        if (work->recordFormat == 2) {
            work->rangeStart = 3;
            work->rangeEnd = x3_actorMotionLength((struct XenoActor *)work->actorState, 3);
            work->recordFormat = 1;
            x3_behaviourWriteStandFaceStep((BehaviourWork *)work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 13;
        } else if (work->recordFormat == 4) {
            if (work->subBlock->index > 1000) {
                work->recordFormat = work->subBlock->index - 1000;
            } else {
                work->recordFormat = work->subBlock->index;
            }
            work->head = work->routePoints[work->recordFormat];
            routeSubXYZ(work, work->actorState);
            work->rangeEnd = work->behaviour->firstPause;
            work->rangeStart = 0;
            work->value50 = atan2f(work->head.x, work->head.z);
            work->recordFormat = 0;
            x3_behaviourWriteStandFaceStep((BehaviourWork *)work);
            x3_slotRecordOpenAt(work->packetHandle, 0, 5, 18);
            x3_slotRecordPutFloat(work->behaviour->senseValues[0]);
            x3_slotRecordPutFloat(work->behaviour->senseValues[1]);
            x3_slotRecordPutFloat(work->behaviour->senseValues[2]);
            x3_slotRecordFlushNoop();
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 6;
        } else {
            work->cachedMotionRecord = (SectionRecordHead *)work->runtime->savedValues[0].record;
            if (work->cachedMotionRecord->doneFlag != 1) {
                break;
            }
            if (work->behaviour->variant != 0) {
                if (work->subBlock->index > 1000) {
                    work->subBlock->index = work->subBlock->index - 1;
                    if (work->subBlock->index < 1001) {
                        work->subBlock->index = 0;
                    }
                } else {
                    work->subBlock->index = work->subBlock->index + 1;
                    if (work->subBlock->index >= work->subBlock->limit) {
                        work->subBlock->index = work->subBlock->index + 998;
                        if (work->subBlock->index < 1001) {
                            work->subBlock->index = 0;
                        }
                    }
                }
                if (work->subBlock->index > 1000) {
                    work->recordFormat = work->subBlock->index - 1000;
                } else {
                    work->recordFormat = work->subBlock->index;
                }
            } else {
                work->subBlock->index = work->subBlock->index + 1;
                if (work->subBlock->index >= work->subBlock->limit) {
                    work->subBlock->index = 0;
                }
                work->recordFormat = work->subBlock->index;
            }
            work->behaviour->stepCount += 1;
            if ((s16)work->behaviour->stepCount >= work->behaviour->legsPerPause) {
                x3_npcPickPauseFrames((BehaviourWork *)work);
                x3_behaviourWriteStandRangeStep((BehaviourWork *)work);
                work->behaviour->stepCount = 0;
                work->bindingFlags->stateFlags |= 1;
                work->behaviour->state = 2;
            } else {
                work->head = work->routePoints[work->recordFormat];
                work->value5C = work->behaviour->walkSpeed;
                x3_behaviourWriteGoToPointStep((BehaviourWork *)work);
                work->bindingFlags->stateFlags |= 1;
                work->behaviour->state = 1;
            }
        }
        break;
    case 2:
        if (x3_npcNoticeState((BehaviourWork *)work) == 2) {
            work->rangeStart = 3;
            work->rangeEnd = x3_actorMotionLength((struct XenoActor *)work->actorState, 3);
            work->recordFormat = 1;
            x3_behaviourWriteStandFaceStep((BehaviourWork *)work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 13;
        } else if (x3_npcMotionDone((BehaviourWork *)work)) {
            work->behaviour->stepCount = 0;
            if (work->subBlock->index > 1000) {
                work->recordFormat = work->subBlock->index - 1000;
            } else {
                work->recordFormat = work->subBlock->index;
            }
            work->head = work->routePoints[work->recordFormat];
            work->value5C = work->behaviour->walkSpeed;
            x3_behaviourWriteGoToPointStep((BehaviourWork *)work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 1;
        }
        break;
    case 13:
        if (x3_npcMotionDone((BehaviourWork *)work)) {
            work->recordFormat = 1000;
            work->value5C = work->behaviour->runSpeed;
            x3_behaviourWriteFollowSlotStep((BehaviourWork *)work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 3;
        }
        break;
    case 3:
        x3_npcRaiseWarning();
        if (x3_npcChaseShouldEnd((BehaviourWork *)work) != 0) {
            work->rangeStart = 0;
            work->rangeEnd = work->behaviour->firstPause;
            x3_behaviourWriteStandRangeStep((BehaviourWork *)work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 4;
        }
        break;
    case 4:
        if (x3_npcMotionDone((BehaviourWork *)work)) {
            if (work->subBlock->index > 1000) {
                work->recordFormat = work->subBlock->index - 1000;
            } else {
                work->recordFormat = work->subBlock->index;
            }
            work->head = work->routePoints[work->recordFormat];
            work->value5C = work->behaviour->walkSpeed;
            x3_behaviourWriteFollowAgentStep((BehaviourWork *)work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 5;
        }
        break;
    case 5:
        if (x3_npcNoticeState((BehaviourWork *)work) == 2) {
            work->rangeStart = 3;
            work->rangeEnd = x3_actorMotionLength((struct XenoActor *)work->actorState, 3);
            work->recordFormat = 1;
            x3_behaviourWriteStandFaceStep((BehaviourWork *)work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 13;
        } else {
            work->cachedMotionRecord = (SectionRecordHead *)work->runtime->savedValues[0].record;
            if (work->cachedMotionRecord->doneFlag == 1) {
                work->behaviour->state = 1;
            }
        }
        break;
    case 6:
        if (x3_npcNoticeState((BehaviourWork *)work) == 3) {
            if (work->subBlock->index > 1000) {
                work->recordFormat = work->subBlock->index - 1000;
            } else {
                work->recordFormat = work->subBlock->index;
            }
            work->head = work->routePoints[work->recordFormat];
            work->value5C = work->behaviour->walkSpeed;
            x3_behaviourWriteGoToPointStep((BehaviourWork *)work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 1;
        }
        break;
    default: break;
    }
}

typedef struct KindDataWindow {
    s16 count; /* +0x00 */
    s16 index; /* +0x02 */
    unsigned char unk_04[0xC];
} KindDataWindow;

/* kept apart: KindDataWindow at +0x50 differs from BehaviourRecord subBlock */
typedef struct PoseRouteEntry {
    DoublewordAlignedVector4 head; /* +0x00 */
    s32 rangeEnd;                  /* +0x10 */
    s32 rangeStart;                /* +0x14 */
    f32 value18;                   /* +0x18 */
    unsigned char unk_1C[0x4];
} PoseRouteEntry;

/* kept apart: record head at +0x00 and entry fields differ from BehaviourWork */
typedef struct PoseRouteWork {
    DoublewordAlignedVector4 head00; /* +0x00: entry head copied by the state machine */
    unsigned char unk_10[0x40];
    f32 value50; /* +0x50 */
    unsigned char unk_54[0x8];
    f32 value5C;      /* +0x5C */
    f32 value60;      /* +0x60 */
    s32 recordFormat; /* +0x64: 1 and 0x3E8 select the record variants */
    unsigned char unk_68[0x4];
    s32 rangeEnd;   /* +0x6C */
    s32 rangeStart; /* +0x70 */
    unsigned char unk_74[0x7C - 0x74];
    FIELDAI_WORK_TAIL_T(BehaviourRecord, KindDataHead, RecordDoneView, SectionRecordHead, PoseRouteEntry);
} PoseRouteWork;
FIELDAI_WORK_VIEW_CHECK(PoseRouteWork);

/* Behaviour program (pose route, type 7): a state machine on behaviour->state (0..5, 14) that copies
 * entries[index].head into the work and writes the mode, state and range routePoints. */
void x3_npcBehaviourPoseRoute(void) {
    BehaviourWork *work;
    PoseRouteWork *view;
    PoseRouteEntry *entry;

    work = (BehaviourWork *)x3_fieldAiWorkBlockGet();
    view = (PoseRouteWork *)work;
    view->subBlock = &view->behaviour->subBlock;
    switch (view->behaviour->state) {
    case 0:
        view->subBlock->index = 0;
        view->head00 = view->routePoints[0].head;
        view->value5C = view->behaviour->walkSpeed;
        x3_behaviourWriteFollowAgentStep(work);
        (view->bindingFlags)->stateFlags |= 1;
        view->behaviour->state = 1;
        break;
    case 1:
        if (x3_npcNoticeState(work) == 2) {
            view->rangeStart = 3;
            view->rangeEnd = x3_actorMotionLength((struct XenoActor *)view->actorState, 3);
            view->recordFormat = 1;
            x3_behaviourWriteStandFaceStep(work);
            (view->bindingFlags)->stateFlags |= 1;
            view->behaviour->state = 14;
            break;
        }
        view->cachedMotionRecord = (SectionRecordHead *)view->runtime->savedValues[0].record;
        if (view->cachedMotionRecord->doneFlag != 1) {
            break;
        }
        entry = view->routePoints;
        entry += view->subBlock->index;
        if (entry->rangeEnd != 0) {
            view->value50 = entry->value18;
            view->rangeStart = entry->rangeStart;
            view->rangeEnd = entry->rangeEnd;
            view->recordFormat = 0;
            view->value60 = view->behaviour->walkSpeed + view->behaviour->walkSpeed;
            x3_behaviourWriteStandFaceStep(work);
            (view->bindingFlags)->stateFlags |= 1;
            view->behaviour->state = 2;
        } else {
            view->behaviour->state = 3;
        }
        view->subBlock->index = view->subBlock->index + 1;
        if (view->subBlock->index >= view->subBlock->limit) {
            view->subBlock->index = 0;
        }
        break;
    case 2:
        if (x3_npcNoticeState(work) == 2) {
            view->rangeStart = 3;
            view->rangeEnd = x3_actorMotionLength((struct XenoActor *)view->actorState, 3);
            view->recordFormat = 1;
            x3_behaviourWriteStandFaceStep(work);
            (view->bindingFlags)->stateFlags |= 1;
            view->behaviour->state = 14;
            break;
        }
        if (x3_npcMotionDone(work) != 0) {
            view->behaviour->state = 3;
        }
        break;
    case 3:
        view->head00 = view->routePoints[view->subBlock->index].head;
        view->value5C = view->behaviour->walkSpeed;
        x3_behaviourWriteFollowAgentStep(work);
        (view->bindingFlags)->stateFlags |= 1;
        view->behaviour->state = 1;
        break;
    case 14:
        if (x3_npcMotionDone(work) != 0) {
            view->recordFormat = 1000;
            view->value5C = view->behaviour->runSpeed;
            x3_behaviourWriteFollowSlotStep(work);
            (view->bindingFlags)->stateFlags |= 1;
            view->behaviour->state = 4;
        }
        break;
    case 4:
        x3_npcRaiseWarning();
        if (x3_npcChaseShouldEnd(work) != 0) {
            view->rangeStart = 0;
            view->rangeEnd = view->behaviour->firstPause;
            x3_behaviourWriteStandRangeStep(work);
            (view->bindingFlags)->stateFlags |= 1;
            view->behaviour->state = 5;
        }
        break;
    case 5:
        if (x3_npcMotionDone(work) != 0) {
            view->head00 = view->routePoints[view->subBlock->index].head;
            view->value5C = view->behaviour->walkSpeed;
            x3_behaviourWriteFollowAgentStep(work);
            (view->bindingFlags)->stateFlags |= 1;
            view->behaviour->state = 1;
        }
        break;
    }
}

/* kept apart: +0x1C is senseRecord here, steeringRecord in SlotBehaviourView */

/* kept apart: KindDataHead at +0x50 and record fields differ from BehaviourRecord */
typedef struct FollowBehaviourRecord {
    unsigned char unk_00[0x4];
    s32 variant; /* +0x04 */
    unsigned char unk_08[0x6];
    u16 state;                         /* +0x0E: state of the record machine, 15 cases */
    DoublewordAlignedVector4 vector10; /* +0x10: record head copied into the work */
    f32 homeFacing;                    /* +0x20 */
    f32 territoryRadius;               /* +0x24 */
    unsigned char unk_28[0x4];
    f32 giveUpDistance; /* +0x2C */
    f32 walkSpeed;      /* +0x30 */
    f32 runSpeed;       /* +0x34 */
    f32 senseValues[3]; /* +0x38 */
    s16 firstPause;     /* +0x44 */
    s16 legsPerPause;   /* +0x46 */
    unsigned char unk_48[0x4];
    u16 stepCount; /* +0x4C */
    unsigned char unk_4E[0x2];
    KindDataHead subBlock; /* +0x50: its address goes to slotRecordAppendSubBlock */
    f32 value60;           /* +0x60 */
    s32 value64;           /* +0x64 */
} FollowBehaviourRecord;

/* kept apart: record head at +0x00 and sub-block fields differ from BehaviourWork */
typedef struct FollowWork {
    DoublewordAlignedVector4 head; /* +0x00: record head copied by the state machine */
    unsigned char unk_10[0x40];
    f32 value50; /* +0x50 */
    unsigned char unk_54[0x8];
    f32 value5C;      /* +0x5C */
    f32 value60;      /* +0x60 */
    s32 recordFormat; /* +0x64: 1 and 0x3E8 select the record variants */
    unsigned char unk_68[0x4];
    s32 rangeEnd;   /* +0x6C */
    s32 rangeStart; /* +0x70 */
    unsigned char unk_74[0x7C - 0x74];
    FIELDAI_WORK_TAIL_T(FollowBehaviourRecord, KindDataHead, void, SectionRecordHead, Vector4);
} FollowWork;
FIELDAI_WORK_VIEW_CHECK(FollowWork);

/* Behaviour program (wander and follow a leader, types 8 and 9): position is the target actor position for mode08 1000,
 * otherwise the position of the slot binding named by mode08; state machine on behaviour->state. */
void x3_npcBehaviourFollowLeader(void) {
    BehaviourWork *work;
    FollowWork *view;
    Vector4 *position;

    work = (BehaviourWork *)x3_fieldAiWorkBlockGet();
    view = (FollowWork *)work;
    if (view->behaviour->subBlock.mode08 == 1000) {
        position = &view->targetActor->position;
    } else {
        position = &x3_slotBindingActor(x3_slotBindingFetch(view->behaviour->subBlock.mode08))->position;
    }

    switch (view->behaviour->state) {
    case 0:
        view->value5C = view->behaviour->walkSpeed;
        x3_behaviourWriteRandomPointStep(work);
        view->behaviour->state = 1;
        view->behaviour->stepCount = 0;
        view->bindingFlags->stateFlags |= 1;
        break;
    case 1:
        if (x3_npcNoticeState(work) == 2) {
            view->rangeStart = 3;
            view->rangeEnd = x3_actorMotionLength((struct XenoActor *)view->actorState, 3);
            view->recordFormat = 1;
            x3_behaviourWriteStandFaceStep(work);
            view->bindingFlags->stateFlags |= 1;
            view->behaviour->state = 14;
        } else if (x3_isOutsideRadiusXZ(&view->behaviour->vector10, position,
                                        view->behaviour->territoryRadius - view->targetActor->radius) == 0) {
            view->value5C = view->behaviour->runSpeed;
            if (view->behaviour->variant != 0) {
                x3_behaviourWriteOrbitStep(work);
            } else {
                x3_behaviourWriteFollowAtDistanceStep(work);
            }
            view->bindingFlags->stateFlags |= 1;
            view->behaviour->state = 3;
        } else {
            view->cachedMotionRecord = (SectionRecordHead *)view->runtime->savedValues[0].record;
            if (view->cachedMotionRecord->doneFlag != 1) {
                break;
            }
            view->behaviour->stepCount += 1;
            if ((s16)view->behaviour->stepCount >= view->behaviour->legsPerPause) {
                view->rangeStart = 0;
                view->rangeEnd = view->behaviour->firstPause;
                x3_behaviourWriteStandRangeStep(work);
                view->bindingFlags->stateFlags |= 1;
                view->behaviour->state = 2;
                view->behaviour->stepCount = 0;
            } else {
                view->value5C = view->behaviour->walkSpeed;
                x3_behaviourWriteRandomPointStep(work);
                view->bindingFlags->stateFlags |= 1;
            }
        }
        break;
    case 2:
        if (x3_npcNoticeState(work) == 2) {
            view->rangeStart = 3;
            view->rangeEnd = x3_actorMotionLength((struct XenoActor *)view->actorState, 3);
            view->recordFormat = 1;
            x3_behaviourWriteStandFaceStep(work);
            view->bindingFlags->stateFlags |= 1;
            view->behaviour->state = 14;
        } else if (x3_isOutsideRadiusXZ(&view->behaviour->vector10, position,
                                        view->behaviour->territoryRadius - view->targetActor->radius) == 0) {
            view->value5C = view->behaviour->runSpeed;
            if (view->behaviour->variant != 0) {
                x3_behaviourWriteOrbitStep(work);
            } else {
                x3_behaviourWriteFollowAtDistanceStep(work);
            }
            view->bindingFlags->stateFlags |= 1;
            view->behaviour->state = 3;
        } else {
            goto outsideReady;
        }
        break;
    notOutside:
        view->value5C = view->behaviour->runSpeed;
        if (view->behaviour->variant != 0) {
            x3_behaviourWriteOrbitStep(work);
        } else {
            x3_behaviourWriteFollowAtDistanceStep(work);
        }
        view->bindingFlags->stateFlags |= 1;
        view->behaviour->state = 3;
        break;
    outsideReady:
        if (x3_npcMotionDone(work)) {
            view->behaviour->state = 0;
            view->behaviour->stepCount = 0;
        }
        break;
    case 3:
        if (x3_npcNoticeState(work) == 2) {
            view->rangeStart = 3;
            view->rangeEnd = x3_actorMotionLength((struct XenoActor *)view->actorState, 3);
            view->recordFormat = 1;
            x3_behaviourWriteStandFaceStep(work);
            view->bindingFlags->stateFlags |= 1;
            view->behaviour->state = 14;
        } else if (x3_isOutsideRadiusXZ(&view->behaviour->vector10, position,
                                        view->behaviour->territoryRadius - view->targetActor->radius) != 0) {
            view->behaviour->state = 0;
            view->behaviour->stepCount = 0;
        }
        break;
    case 14:
        if (x3_npcMotionDone(work)) {
            view->recordFormat = 1000;
            view->value5C = view->behaviour->runSpeed;
            x3_behaviourWriteFollowSlotStep(work);
            view->bindingFlags->stateFlags |= 1;
            view->behaviour->state = 4;
        }
        break;
    case 4:
        x3_npcRaiseWarning();
        if (x3_npcChaseShouldEnd(work) != 0) {
            view->rangeStart = 0;
            view->rangeEnd = view->behaviour->firstPause;
            x3_behaviourWriteStandRangeStep(work);
            view->bindingFlags->stateFlags |= 1;
            view->behaviour->state = 5;
        }
        break;
    case 5:
        if (x3_npcMotionDone(work)) {
            view->behaviour->state = 0;
        }
        break;
    default: break;
    }
}

/* Empty handler: a slot state with no action installs it (see npcBehaviourVisitOthers). */
void x3_slotBehaviourNoop(void) {}

typedef struct RecordHeadBytes {
    unsigned long long word0;
    unsigned long long word1;
} RecordHeadBytes;

/* kept apart: record header at +0x00 and probe fields differ from BehaviourWork */
typedef struct HideWork {
    RecordHeadBytes header; /* +0x00 */
    unsigned char unk_10[0x40];
    f32 value50; /* +0x50 */
    unsigned char unk_54[0x8];
    f32 value5C;      /* +0x5C */
    f32 value60;      /* +0x60 */
    s32 recordFormat; /* +0x64: 1 and 0x3E8 select the record variants */
    unsigned char unk_68[0x4];
    s32 rangeEnd;   /* +0x6C */
    s32 rangeStart; /* +0x70 */
    unsigned char unk_74[0x7C - 0x74];
    FIELDAI_WORK_TAIL_T(BehaviourRecord, void, void, SectionRecordHead, RecordHeadBytes);
} HideWork;
FIELDAI_WORK_VIEW_CHECK(HideWork);

s32 x3_walkMeshSegmentClear(void *, void *, void *, void *);
s32 x3_walkMeshFindHidingCentroid(void *, void *, void *, void *, f32);

/* Behaviour program (hide from the player, type 11) on behaviour->state (0..3): state 0 writes the mode record; state 1
 * waits for walkMeshSegmentClear, state 2 for walkMeshFindHidingCentroid (then writes the header record); state 3
 * returns to 1 when the recorded position is outside isOutsideRadiusXZ. */
void x3_npcBehaviourHide(void) {
    HideWork *work;
    s32 state;

    work = (HideWork *)x3_fieldAiWorkBlockGet();
    state = work->behaviour->state;
    switch (state) {
    case 0: {
        work->rangeStart = 0;
        work->rangeEnd = work->behaviour->firstPause;
        work->recordFormat = 1;
        x3_behaviourWriteStandFaceStep((BehaviourWork *)work);
        work->behaviour->stepCount = 0;
        work->bindingFlags->stateFlags |= 1;
        work->behaviour->state = 1;
        break;
    }
    case 1: {
        if (x3_walkMeshSegmentClear(&work->targetActor->position, &work->actorState->position,
                                    work->targetActor->collision, work->actorState->collision) != 0) {
            work->behaviour->state = 2;
        }
        break;
    }
    case 2: {
        XenoActor *targetState = work->targetActor;
        XenoActor *actorState = work->actorState;
        if (x3_walkMeshFindHidingCentroid(work, &targetState->position, &actorState->position, actorState->collision,
                                          2.0f) != 0) {
            RecordHeadBytes *record;

            work->value5C = work->behaviour->runSpeed;
            record = work->routePoints;
            x3_behaviourWriteFollowAgentStep((BehaviourWork *)work);
            *record = work->header;
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 3;
        }
        break;
    }
    case 3: {
        if (x3_isOutsideRadiusXZ((Vector4 *)work->routePoints, &work->actorState->position,
                                 work->actorState->radius * 1.4f) == 0) {
            work->rangeStart = 0;
            work->recordFormat = 1;
            work->rangeEnd = work->behaviour->firstPause;
            x3_behaviourWriteStandFaceStep((BehaviourWork *)work);
            work->bindingFlags->stateFlags |= 1;
            work->behaviour->state = 1;
        }
        break;
    }
    }
}

/* Empty handler: a slot state with no action installs it (see npcBehaviourVisitOthers). */
void x3_slotBehaviourNoopSecond(void) {}

/* kept apart: record head at +0x00 and scan fields differ from BehaviourWork */

typedef struct VisitCursor {
    s16 slot;         /* +0x00 */
    s16 previousSlot; /* +0x02 */
    s16 scanIndex;    /* +0x04 */
} VisitCursor;

typedef struct VisitScan {
    s32 index;
    s32 value;
} VisitScan;

typedef struct VisitBindingRef {
    unsigned char unk_00[0x4];
    XenoActor *target; /* +0x4 */
} VisitBindingRef;

void x3_slotInstanceInit(s32 slotNumber, s32 initialValue);
void x3_slotDisarmTalkHandler(s32 slotNumber);

/* Slot scanner on behaviour->state (0..3): state 0 resets the cursor and writes the range record; state 1 scans
 * the slot bindings for the next candidate (slotBodyScanNext); state 2 binds the found slot and writes its
 * routePoints; state 3 waits for the cache and disarms the slot. */
void x3_npcBehaviourVisitOthers(void) {
    BehaviourWork *work;
    PoseRouteWork *view;
    BehaviourRecord *behaviour;
    VisitCursor *cursor;
    XenoActor *scanTarget;
    XenoActor *boundTarget;
    SlotBinding *binding;
    VisitScan scan;

    work = (BehaviourWork *)x3_fieldAiWorkBlockGet();
    view = (PoseRouteWork *)work;
    behaviour = view->behaviour;
    cursor = (VisitCursor *)behaviour->subBlockBytes;
    switch (behaviour->state) {
    case 0:
        cursor->slot = -1;
        cursor->previousSlot = -1;
        cursor->scanIndex = 0;
        view->rangeStart = 0;
        view->rangeEnd = behaviour->firstPause;
        x3_behaviourWriteStandRangeStep(work);
        (view->bindingFlags)->stateFlags |= 1;
        view->behaviour->state = 1;
        break;
    case 1:
        scan.index = cursor->scanIndex;
        scanTarget = x3_slotBodyScanNext(&scan.index, &scan.value);
        if (scanTarget != 0) {
            cursor->scanIndex = scan.index;
            scan.index = scan.index - 1;
            if (scan.value == 0) {
                break;
            }
            if (view->packetHandle == scan.index || scan.index == cursor->slot) {
                break;
            }
            if (x3_isOutsideRadiusXZ(&scanTarget->position, &view->actorState->position,
                                     view->behaviour->territoryRadius) != 0) {
                break;
            }
            view->value5C = view->behaviour->runSpeed;
            view->recordFormat = scan.index;
            x3_behaviourWriteFollowSlotStep(work);
            (view->bindingFlags)->stateFlags |= 1;
            cursor->slot = scan.index;
            view->behaviour->state = 2;
        } else {
            cursor->scanIndex = 0;
        }
        break;
    case 2:
        binding = x3_slotBindingFetch(cursor->slot);
        boundTarget = x3_slotBindingActor(binding);
        if (x3_isOutsideRadiusXZ(&boundTarget->position, &view->actorState->position,
                                 (view->actorState->radius + boundTarget->radius) * 1.1f) == 0) {
            Vu0SubVectorXYZ((Vector4 *)work, &boundTarget->position, &view->actorState->position);
            view->rangeEnd = view->behaviour->firstPause;
            view->rangeStart = 0;
            view->value50 = atan2f(view->head00.x, view->head00.z);
            view->recordFormat = 0;
            x3_behaviourWriteStandFaceStep(work);
            (view->bindingFlags)->stateFlags |= 1;
            view->behaviour->state = 3;
            x3_slotInstanceInit(cursor->slot, view->packetHandle);
        } else if (x3_isOutsideRadiusXZ(&boundTarget->position, &view->behaviour->vector10,
                                        view->behaviour->territoryRadius) != 0) {
            view->rangeStart = 0;
            view->rangeEnd = view->behaviour->firstPause;
            x3_behaviourWriteStandRangeStep(work);
            (view->bindingFlags)->stateFlags |= 1;
            view->behaviour->state = 3;
        }
        break;
    case 3:
        if (x3_npcMotionDone(work) != 0) {
            view->behaviour->state = 1;
            x3_slotDisarmTalkHandler(cursor->slot);
        }
        break;
    }
}

/* Installs the behaviour handler for a record kind (0x1E..0x28) into owner->slot and stores the event as its
 * argument; other kinds leave the slot unchanged. */
void x3_slotInstallBehaviour(SlotBinding *owner, BehaviourKindArg *event) {
    SlotHandler handler;

    switch (event->kind) {
    case 0x28: handler = x3_npcBehaviourRoundTrip; break;
    case 0x1E: handler = x3_npcBehaviourWander; break;
    case 0x1F: handler = x3_npcBehaviourEllipse; break;
    case 0x20: handler = x3_npcBehaviourStand; break;
    case 0x21: handler = x3_npcBehaviourPatrol; break;
    case 0x22: handler = x3_npcBehaviourPoseRoute; break;
    case 0x23: handler = x3_npcBehaviourFollowLeader; break;
    case 0x24: handler = x3_slotBehaviourNoop; break;
    case 0x25: handler = x3_npcBehaviourHide; break;
    case 0x26: handler = x3_slotBehaviourNoopSecond; break;
    case 0x27: handler = x3_npcBehaviourVisitOthers; break;
    default: return;
    }
    setSlotHandler(owner->runtime, 6, handler, event);
}
