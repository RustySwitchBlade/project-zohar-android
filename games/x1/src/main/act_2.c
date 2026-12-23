#include <stdlib.h>
#include "x1_frame.h"
#include "x1_step_audit.h"
#include "zohar/zmem.h"
#include "main/xgl_thread.h"
#include "common.h"
#include "engine/zgs_console_float.h"
#include "act_1.h"
#include "act_2.h"
#include "anm.h"
#include "camera.h"
#include "jnt.h"
#include "look.h"
#include "mdl.h"
#include "res_get_path.h"
#include "main/anm.h"
#include "main/nml_model_set.h"
#include "main/act_1.h"
#include "main/res_get_path.h"
#include "main/jnt.h"
#include "main/exm_1.h"
#include "main/field_step.h"
#include "main/jc_face.h"
#include "main/enemy_1.h"
#include "main/act_2.h"
#include "main/fcv2.h"
#include "main/look.h"
#include "main/matrix_print.h"
#include "main/xgl_light.h"
#include "main/xgl_studio.h"
#include "quadword.h"
#include "main/game_loop_state.h"
#include "x1_item_key.h"

/* Animation slot constants. */
#define ANIM_MOTION_CLEAR 0x80000000U /* ACT_setMotion id that drops the current motion */
#define ANIM_DATA_ID_MASK 0x7ff
#define ANIM_DATA_ID_NONE 0xffff                /* currentDataId / nextDataId with nothing queued */
#define ANIM_SPEED_DEFAULT 0.033333335f         /* one frame per 1/30 s tick */
#define ANIM_BLEND_DURATION_DEFAULT 0.26666668f /* 8 ticks */

/* Accessory and relation ids understood by ACT_setArms / ACT_setRelation.
 * The skeleton's accessory record holds 40 ids, one fewer than the count. */
#define ACT_ACCESSORY_COUNT 0x29
#define ACT_ACCESSORY_ARMS 0x108
#define ACT_RELATION_JOINT_FLAG 0x8000 /* relation is an accessory selector */
#define ACT_RELATION_KIND_MASK 0x7f00
#define ACT_RELATION_KIND_ARMS 0x100
#define ACT_RELATION_KIND_FACE 0x200
#define ACT_RELATION_INDEX_MASK 0x7fff
#define ACT_JOINT_SEBO 36
#define ACT_JOINT_HEAD 48 /* the face model hangs off the head joint */
#define ACT_JOINT_HAND 0x42
#define ACT_PART_FACE 0x46414345 /* "FACE" */

/* ACT_setHumanHand: each half of `hand` selects a hand model, 0x80 means none. */
#define HAND_SELECT_MASK 0x87
#define HAND_SELECT_NONE 0x80
#define HAND_SUFFIX_LEFT 0x5f4c0000  /* "_L" */
#define HAND_SUFFIX_RIGHT 0x5f520000 /* "_R" */
#define HAND_FULL_NAME_MASK 0xffffffff
#define HAND_SUFFIX_ONLY_MASK 0xffff0000

/* A shape binding as the skeleton file holds it: the joint whose matrix carries
 * the weight and the shape identifier passed to the model renderer. */
typedef struct ActorShapeBinding {
    unsigned char unmodeled_00[2];
    unsigned short jointIndex;
    unsigned short shapeId;
} ActorShapeBinding;

enum { HAND_NAME, HAND_SUFFIX, HAND_NAME_MASK, HAND_SUFFIX_MASK };

extern EnemyWorkEntry x1_enepc[16];

static void ACT_updateMotionCore(Actor *x1_actor, int pause);
static void ACT_modelDrawSub(Actor *x1_actor);
static void ACT_updateMotionSub(Actor *x1_actor, int pause);
static void ACT_clearUploadedPose(const Actor *actor);

/* Entry functions of the model library that main/nml_model_set.h does not declare. */
extern void x1_nmlModelSetPointLight(unsigned int index, const Vector4 *position, const Vector4 *color);
extern void x1_nmlModelSetShapeId(int shapeId, float weight);
extern void x1_nmlModelSetScale(const Vector4 *scale);
extern void x1_nmlModelSetParent(void *parent);
extern int x1_nmlModelSetAxisSymmetry(float symmetry);
extern void x1_nmlModelSetFaceModel(int enabled);
extern void x1_nmlModelSetHumanModel(int enabled);
extern void x1_nmlModelSetPixelAlpha(int alpha);
extern void x1_nmlModelSetPartsPixelAlpha(int partId, int alpha);
extern void x1_nmlModelSetShadowHeight(float height);
extern int x1_nmlModelAskNonLinearCamera(void);
extern float x1_xglPointLengthXZ(const Vector4 *point1, const Vector4 *point2);
extern StudioLight *x1_xglStudioGetLight2(void);

/* The event cameras. The records hold real pointers: a xeno/Camera object names
 * its camera by number (x1_script_peers.h). */
CameraWork x1_tcamera[8] = {0};

static unsigned int tblHand[9] = {0x54453030, 0x54453031, 0x54453032, 0x54453033, 0x54453034,
                                  0x54453035, 0x54453036, 0x54453037, 0};

float x1_newsToDirection[16] = {0.0f,
                             3.1415927410125732f,
                             1.5707963705062866f,
                             2.3561944961547852f,
                             -1.5707963705062866f,
                             -2.3561944961547852f,
                             0.0f,
                             0.0f,
                             0.0f,
                             0.0f,
                             0.78539818525314331f,
                             0.0f,
                             -0.78539818525314331f,
                             0.0f,
                             0.0f,
                             0.0f};

/* The name of a model file, in its header. */
static const char *actModelName(const void *model) {
    return (const char *)model + 0x10;
}

/*
 * Rebuilds actor's joint matrices from its position, rotation and scale, then
 * resets the joint work for both the current and the previous matrices.
 */
void x1_ACT_resetMatrix(Actor *x1_actor) {
    JntMatrix *matrices = x1_actor->jointMatrices;
    void *move = x1_actor->move;
    void *model = x1_actor->modelResource;
    JntMatrix *previous;
    JntProducer *producer;
    JntWork *work = x1_JNT_getWork();

    x1_ACT_clearPoseState(x1_actor);
    if (!(move && matrices)) {
        return;
    }
    x1_CUR_MATRIX_Unit4s();
    x1_CUR_MATRIX_SetT(&(x1_actor->position));
    x1_CUR_MATRIX_Rx4s((const int *)&(x1_actor->rotation.x));
    x1_CUR_MATRIX_Ry4s((const int *)&(x1_actor->rotation.y));
    x1_CUR_MATRIX_Rz4s((const int *)&(x1_actor->rotation.z));
    x1_CUR_MATRIX_Sxyz4s(&x1_actor->scale);
    x1_CUR_MATRIX_Get(matrices->elements);
    previous = x1_actor->previousJointMatrices;
    QuadwordCopyMatrix(previous, matrices);
    {
        unsigned int flagsBits = 0x8000;

        do {
            x1_JNT_setFlags(flagsBits);
        } while (0);
    }
    do {
        x1_JNT_setModel(model, move);
        producer = &x1_actor->jointProducer;
    } while (0);
    x1_JNT_setMatrix((x1_actor)->jointMatrices);
    work->channel_start_index = 0u;
    work->current_index = 0u;
    producer->deferred_count = 0u;
    work->producer = producer;
    work->current_frame = 0u;
    x1_JNT_resetMatrix(work, work->channels);
    x1_JNT_setMatrix((x1_actor)->previousJointMatrices);
    work->channel_start_index = 0;
    work->current_index = 0;
    producer->deferred_count = 0;
    work->producer = producer;
    work->current_frame = 0;
    x1_JNT_resetMatrix(work, work->channels);
}

/* Detaches actor from its parent: frees its attachment slot and removes it from the child list. */
void x1_ACT_resetParent(Actor *x1_actor, Actor *parent) {
    int childIndex;
    int followingIndex;
    JntProducer *producer = &x1_actor->jointProducer;

    x1_JNT_initProducer(producer);
    for (childIndex = 0; childIndex < parent->childCount; childIndex++) {
        if (parent->children[childIndex] == x1_actor) {
            if (x1_actor->attachmentIndex >= 0) {
                parent->attachmentUsed[x1_actor->attachmentIndex] = 0;
                parent->attachmentCount--;
            }
            x1_actor->attachmentIndex = -1;
            for (followingIndex = childIndex; followingIndex < parent->childCount - 1; followingIndex++) {
                parent->children[followingIndex] = parent->children[followingIndex + 1];
            }
            parent->childCount--;
            break;
        }
    }
    x1_actor->parent = 0;
}

/*
 * Links actor under parent. Returns 0 when the parent's child table is full: the
 * original wrote the link past the table, into the parent's draw environment.
 */
static int actAddChild(Actor *x1_actor, Actor *parent) {
    if (parent->childCount >= ACTOR_CHILD_MAX) {
        printf("ACT_setParent: actor %d has no room for another child\n", parent->number);
        return 0;
    }
    x1_actor->parent = parent;
    parent->children[parent->childCount] = x1_actor;
    parent->childCount++;
    return 1;
}

/*
 * Attaches actor to parent at joint, when the parent has a free attachment slot.
 * flags & 1 shares the parent's matrix resource; flags & 2 copies the joint
 * chain instead of using JC_setParent.
 */
Actor *x1_ACT_setParent(Actor *x1_actor, int type, Actor *parent, int joint, int flags) {
    int slot;
    int slotIndex;
    JntProducer *producer;
    ActorAttachment *attachment;

    if (!actAddChild(x1_actor, parent)) {
        return x1_actor;
    }
    if ((flags & 1) != 0) {
        x1_actor->matrixResource = parent->matrixResource;
        if ((x1_actor->flags & 0x4000) != 0) {
            x1_actor->model[0].texture = parent->matrixResource;
        }
    }
    if (parent->attachmentCount < 8) {
        slot = -1;
        for (slotIndex = 0; slotIndex < 8; slotIndex++) {
            if (parent->attachmentUsed[slotIndex] == 0) {
                slot = slotIndex;
                break;
            }
        }
        if (slot >= 0) {
            parent->attachmentUsed[slot] = 1;
            x1_actor->attachmentIndex = slot;
            attachment = &parent->attachments[slot];
            producer = &x1_actor->jointProducer;
            attachment->type = type;
            attachment->joint = joint;
            parent->attachmentCount++;
            attachment->matrix = &parent->jointMatrices;
            x1_JNT_initProducer(producer);
            if ((flags & 2) != 0) {
                x1_JNT_addConsumer(producer, 0, x1_JC_copyChain, attachment);
            } else {
                x1_JNT_addConsumer(producer, 0, x1_JC_setParent, attachment);
            }
        }
    }
    return x1_actor;
}

/*
 * Like ACT_setParent, but the joint consumer is the given filter function
 * instead of JC_setParent or JC_copyChain.
 */
Actor *x1_ACT_setParent2(Actor *x1_actor, int type, Actor *parent, int joint, int flags,
                      JntProductionConsumer filter) {
    int slot;
    int slotIndex;
    JntProducer *producer;
    ActorAttachment *attachment;

    if (!actAddChild(x1_actor, parent)) {
        return x1_actor;
    }
    if ((flags & 1) != 0) {
        x1_actor->matrixResource = parent->matrixResource;
        if ((x1_actor->flags & 0x4000) != 0) {
            x1_actor->model[0].texture = parent->matrixResource;
        }
    }
    if (parent->attachmentCount < 8) {
        slot = -1;
        for (slotIndex = 0; slotIndex < 8; slotIndex++) {
            if (parent->attachmentUsed[slotIndex] == 0) {
                slot = slotIndex;
                break;
            }
        }
        if (slot >= 0) {
            parent->attachmentUsed[slot] = 1;
            x1_actor->attachmentIndex = slot;
            attachment = &parent->attachments[slot];
            producer = &x1_actor->jointProducer;
            attachment->type = type;
            attachment->joint = joint;
            parent->attachmentCount++;
            attachment->matrix = &parent->jointMatrices;
            x1_JNT_addConsumer(producer, 0, filter, attachment);
        }
    }
    return x1_actor;
}

/* Returns the move element id of actor's joint producer, looking it up on first use. */
int x1_ACT_jointGetMoveElementID(Actor *x1_actor) {
    if (x1_actor->jointProducer.move_element_id < 0) {
        if (x1_actor->move != 0) {
            x1_actor->jointProducer.move_element_id = x1_JNT_getMoveElement(x1_actor->move);
        } else {
            x1_actor->jointProducer.move_element_id = 0;
        }
    }
    return x1_actor->jointProducer.move_element_id;
}

/* Returns the joint id of accessoryId from actor's accessory table, or -1 when there is none. */
int x1_ACT_jointGetAccessories(Actor *x1_actor, unsigned int accessoryId) {
    ActorAccessoryJointTable *accessories;
    ActorAccessoryJointTable *emptyTable;
    int result = -1;

    accessories = x1_actor->jointProducer.accessory_joints;
    if (accessories == 0) {
        x1_actor->jointProducer.accessory_joints = x1_JNT_getAccessories(x1_actor->move);
        accessories = x1_actor->jointProducer.accessory_joints;
    }
    emptyTable = 0;
    if (accessories != emptyTable && accessoryId < ACT_ACCESSORY_COUNT) {
        result = accessories->jointId[accessoryId];
    }
    return result;
}

/* For the arms accessory, detaches actor from other and clears other's hand models. */
void x1_ACT_resetArms(Actor *x1_actor, Actor *other, int acc_id) {
    if (acc_id == ACT_ACCESSORY_ARMS) {
        x1_ACT_resetParent(x1_actor, other);
        x1_ACT_setHumanHand(other, 0);
    }
}

/*
 * Attaches actor to parent as an accessory. Plain accessory ids use the
 * accessory joint table and return 0 when it has no joint. The arms id attaches
 * to the hand joint and sets the hand models.
 */
Actor *x1_ACT_setArms(Actor *x1_actor, Actor *parent, unsigned int accessoryId, int flags) {
    int joint;

    if ((accessoryId & 0xff00) == 0) {
        joint = x1_ACT_jointGetAccessories(parent, accessoryId);
        if (joint > 0) {
            x1_actor = x1_ACT_setParent(x1_actor, 0, parent, joint, flags);
        } else {
            x1_actor = 0;
        }
    } else if (accessoryId == ACT_ACCESSORY_ARMS) {
        x1_actor = x1_ACT_setParent(x1_actor, 2, parent, ACT_JOINT_HAND, flags | 2);
        x1_ACT_setHumanHand(parent, 0x8007);
    }
    return x1_actor;
}

/*
 * Attaches actor to parent from a relation word. A relation with the joint
 * flag picks an accessory, arms or face attachment by its kind; any other
 * relation is a plain joint index.
 */
Actor *x1_ACT_setRelation(Actor *x1_actor, Actor *parent, int relation, int flags) {
    int joint;
    int type;
    JntProductionConsumer filter;

    if ((relation & ACT_RELATION_JOINT_FLAG) != 0) {
        switch (relation & ACT_RELATION_KIND_MASK) {
        case 0:
            joint = x1_ACT_jointGetAccessories(parent, relation & ACT_RELATION_INDEX_MASK);
            type = 0;
            filter = x1_JC_setParent;
            break;
        case ACT_RELATION_KIND_ARMS:
            filter = x1_JC_copyChain;
            joint = ACT_JOINT_HAND;
            type = 2;
            x1_ACT_setHumanHand(parent, 0x8007);
            break;
        case ACT_RELATION_KIND_FACE:
            filter = x1_JC_face;
            joint = ACT_JOINT_HEAD;
            type = 2;
            x1_ACT_setVisible(parent, ACT_PART_FACE, 0);
            break;
        default:
            joint = 0;
            type = 0;
            filter = x1_JC_setParent;
            break;
        }
    } else {
        joint = relation & ACT_RELATION_INDEX_MASK;
        type = 0;
        filter = x1_JC_setParent;
    }
    return x1_ACT_setParent2(x1_actor, type, parent, joint, flags, filter);
}

/*
 * Attaches actor to parent's head joint (type 2, id faceId). On success it
 * hides the parent's own FACE part, ACT_PART_FACE ("FACE" read from the most-
 * to least-significant byte).
 */
Actor *x1_ACT_setFace(Actor *x1_actor, Actor *parent, int faceId) {
    Actor *result;

    result = x1_ACT_setParent(x1_actor, 2, parent, ACT_JOINT_HEAD, faceId);
    if (result != 0) {
        x1_ACT_setVisible(parent, ACT_PART_FACE, 0);
    }
    return result;
}

void *x1_ACT_animGetUserData(Actor *x1_actor) {
    return x1_actor->animation.animUserData;
}

int x1_ACT_animCheckData(Actor *x1_actor) {
    return x1_FCV2_checkData(x1_actor->animation.animData);
}

/*
 * Updates the motion of a root actor and then its children. A child is only
 * flagged with 0x1000 when the root has that flag set. The update produces the pose of the logic
 * frame, with the actor's transform as the logic has it, and x1_ACT_updateMotionShown the one of
 * the picture in its place.
 */
static void ACT_updateMotionCore(Actor *x1_actor, int pause) {
    const float since = x1_StepSince;
    int childIndex;
    Actor **children;

    if (x1_actor->parent != 0) {
        return;
    }
    /* When sub-frame posing is active (dt < 1), x1_ACT_updateMotionShown immediately follows
     * with the actor's shown transform and interpolated pose at reached = dt. Hold look-at
     * angle stepping during the logic-frame pose so look tracking advances once at the actual
     * shown pose instead of chasing the future logic-frame pose. */
    if (x1_Step.dt < 1.0f) {
        x1_StepSince = 0.0f;
    }
    ACT_updateMotionSub(x1_actor, pause);
    if (x1_actor->childCount > 0) {
        if ((x1_actor->flags & 0x1000) == 0) {
            children = x1_actor->children;
            for (childIndex = 0; childIndex < x1_actor->childCount; childIndex++) {
                ACT_updateMotionSub(children[childIndex], pause);
            }
        } else {
            children = x1_actor->children;
            for (childIndex = 0; childIndex < x1_actor->childCount; childIndex++) {
                children[childIndex]->flags |= 0x1000;
            }
        }
    }
    x1_StepSince = since;
}

void x1_ACT_updateMotionLogic(Actor *x1_actor) {
    ACT_updateMotionCore(x1_actor, 0);
}

void x1_ACT_updateMotion(Actor *x1_actor) {
    ACT_updateMotionCore(x1_actor, 0);
    x1_ACT_updateMotionShown(x1_actor);
}

void x1_ACT_updateMotionPause(Actor *x1_actor) {
    ACT_updateMotionCore(x1_actor, 1);
    x1_ACT_updateMotionShown(x1_actor);
}

/*
 * Starts the queued next motion when queue has flag 0x1000 set. GameLoopState[1]
 * is skipped while enepc[0] holds an encounter lock.
 */
static inline void ACT_runQueuedMotion(Actor *x1_actor, ActorAnimSlot *queue) {
    if ((queue->flags & 0x1000) && queue->nextDataId != ANIM_DATA_ID_NONE) {
        if (x1_actor != x1_GameLoopState.controlled_actor || x1_enepc[0].encount_lock == 0) {
            x1_ACT_setMotion2(x1_actor, queue->nextDataId, queue->animQueuedFlags);
        }
    }
}

/* What the update of a logic frame produced an actor's pose from, so that the frames between two
 * logic frames can produce the pose of their own moment: the same motion, further along. */
#define ACT_POSE_SHAPE_MAX 32

typedef struct ActorPoseRecord {
    unsigned char valid;
    unsigned char posed;         /* a pose of a later moment replaced the update's since */
    unsigned char wokenFromClip; /* child woken from parent clip on a sub-frame; keep posing until next logic frame */
    unsigned char fromBlended;   /* previous logic frame blended with bit 2 and this frame just ended the blend */
    short inUseId;
    unsigned int slotFlags;
    unsigned int animFlags;
    unsigned int channelMask;
    float frame;
    float reverseLimit, forwardLimit;
    float from;           /* the frame of the logic frame before */
    float blendEndFrame;
    float blendDuration;
    float fromBlendEndFrame;
    float fromBlendDuration;
    float clipR;
    int pauseCounter;
    unsigned char continuing;
    unsigned char cut;    /* the actor stands elsewhere or plays something else at once */
    unsigned int serial;  /* the logic frame that wrote the record */
    void *motion;         /* the motion data that the update played */
    float speed;
    void *animData;
    const void *jointMatrices;
    const void *previousJointMatrices;
    Vector4 rootTranslation;
    /* The expression weights of the logic frame's pose: the joints that carry a shape weight in their
     * translation (ActorShapeBinding) and the weight each held. */
    int shapeCount;
    int shapeJoints[ACT_POSE_SHAPE_MAX];
    float shapeWeights[ACT_POSE_SHAPE_MAX];
} ActorPoseRecord;

/*
 * Produces an actor's joints for one moment of its motion: rebuilds the root matrix from the
 * actor's transform, sets up the joint layer (blending from the previous pose while the slot
 * blends) and runs the joint production at poseFrame. slotFlags are the slot's flags as they
 * were when the logic frame's update began, and animFlags as they were when it produced its pose.
 * When record is non-null, reads animation parameters from the logic-frame snapshot so sub-frame
 * posing stays consistent even if a later update queued a new motion for the next logic frame.
 */
static void ACT_producePose(Actor *x1_actor, unsigned int slotFlags, unsigned int animFlags, float poseFrame,
                            int swapBuffers, const ActorPoseRecord *record, int useFromBlend) {
    ActorAnimationState *animation = &x1_actor->animation;
    ActorAnimSlot *slot = &animation->slot;
    const float speed = record != 0 ? record->speed : slot->speed;
    const float reverseLimit = record != 0 ? record->reverseLimit : slot->reverseLimit;
    const float forwardLimit = record != 0 ? record->forwardLimit : slot->forwardLimit;
    const float slotFrame = record != 0 ? record->frame : slot->frame;
    const float blendEndFrame = record != 0 ? (useFromBlend ? record->fromBlendEndFrame : record->blendEndFrame)
                                            : animation->blendEndFrame;
    const float blendDuration = record != 0 ? (useFromBlend ? record->fromBlendDuration : record->blendDuration)
                                            : animation->blendDuration;
    const float clipR = record != 0 ? record->clipR : animation->blendWork[3];
    const unsigned int channelMask = record != 0 ? record->channelMask : slot->channelMask;
    const int pauseCounter = record != 0 ? (useFromBlend ? 0 : record->pauseCounter) : x1_actor->pauseCounter;
    void *animData = record != 0 ? record->animData : animation->animData;
    unsigned int flags;
    void *model = x1_actor->modelResource;
    void *move = x1_actor->move;
    void *matrices = x1_actor->jointMatrices;
    float frame;
    int didSwap = 0;
    int pending;

    /* Rebuilds the joint matrix from the actor's transform. */
    x1_CUR_MATRIX_Unit4s();
    x1_CUR_MATRIX_SetT(&x1_actor->position);
    x1_CUR_MATRIX_Rx4s((const int *)&x1_actor->rotation.x);
    x1_CUR_MATRIX_Ry4s((const int *)&x1_actor->rotation.y);
    x1_CUR_MATRIX_Rz4s((const int *)&x1_actor->rotation.z);
    x1_CUR_MATRIX_Sxyz4s(&x1_actor->scale);
    x1_CUR_MATRIX_Get(((JntMatrix *)matrices)->elements);
    x1_actor->flags &= ~0x1000;
    if (swapBuffers) {
        /* Swaps the current and previous matrix buffers when the slot asks for it. */
        if ((slotFlags & 0x10000) != 0) {
            void *swapTmp;
            void *valueTmp;

            swapTmp = x1_actor->jointMatrices;
            valueTmp = x1_actor->valueRecords;
            x1_actor->jointMatrices = x1_actor->previousJointMatrices;
            x1_actor->previousJointMatrices = swapTmp;
            x1_actor->animation.slot.bufferIndex = (x1_actor->animation.slot.bufferIndex + 1u) & 1u;
            swapTmp = x1_actor->staticValueRecords;
            x1_actor->staticValueRecords = valueTmp;
            x1_actor->valueRecords = swapTmp;
            QuadwordCopyMatrix(x1_actor->jointMatrices, x1_actor->previousJointMatrices);
            didSwap = 1;
        }
    }
    x1_FCV2_setStep(speed);
    x1_JNT_animSetFlags(animFlags);
    /* Blends from the previous pose while the slot has flag 2 and the actor is not paused; otherwise uses the plain
     * flags. */
    if ((slotFlags & 2) != 0 && pauseCounter == 0) {
        unsigned int pausedFlags = 0x8002u;

        if (1 == x1_actor->kind) {
            pausedFlags = 0x8082u;
        }
        if ((x1_actor->flags & 0x200) != 0) {
            pausedFlags |= 0x100;
        }
        if ((x1_actor->flags & 8) != 0 && (x1_actor->drawEnv.flags & 0x100) == 0) {
            pausedFlags |= 0x200;
        }
        if (model != 0) {
            if (strstr(actModelName(model), "chaos") != 0) {
                pausedFlags |= 0x40000;
            }
            if (strstr(actModelName(model), "boss_016") != 0 || strstr(actModelName(model), "boss_019") != 0) {
                pausedFlags |= 0x20000;
            }
        }
        x1_JNT_setFlags(pausedFlags);
        /* A blend of zero duration (a battle move to a target closer than one step sets
         * one) divides by zero. The console's result keeps the weight finite, and an IEEE
         * infinity would turn the weight and every joint matrix into NaN. */
        frame = 1.0f - (blendEndFrame - poseFrame) * zgs_console_div(1.0f, blendDuration);
        /* A pose of a moment between two logic frames keeps the blend inside its range: a
         * blend of no length is done, and one whose end the moment lies before weighs
         * nothing less than the pose before. */
        if (poseFrame != slotFrame || useFromBlend) {
            if (!(blendDuration > 0.0f) || frame > 1.0f) {
                frame = 1.0f;
            } else if (!(frame > 0.0f)) {
                frame = 0.0f;
            }
        }
        x1_JNT_setInterpMatrix(x1_actor->previousJointMatrices, frame);
        x1_JNT_setCurve(x1_actor->staticValueRecords, x1_actor->valueRecords);
    } else {
        unsigned int plainFlags = 0x8000u;

        if ((x1_actor->flags & 0x200) != 0) {
            plainFlags = 0x8100;
        }

        if ((x1_actor->flags & 8) != 0 && (x1_actor->drawEnv.flags & 0x100) == 0) {
            plainFlags |= 0x200;
        }
        x1_JNT_setFlags(plainFlags);
    }
    x1_JNT_setClipR(clipR);
    if (x1_FCV2_checkData(animData) != 0 && animData != 0) {
        animData = 0;
        if (record == 0) {
            animation->animData = 0;
        }
    }
    x1_JNT_setModel(model, move);
    x1_JNT_setFCurve(animData, channelMask);
    x1_JNT_setMatrix(x1_actor->jointMatrices);
    x1_JNT_setCurve(x1_actor->staticValueRecords, x1_actor->valueRecords);
    /* Clamps the frame to the forward or reverse limit, by playback direction. */
    frame = poseFrame;
    if (0.0f <= speed) {
        if (forwardLimit < frame) {
            frame = forwardLimit;
        }
    } else {
        if (frame < reverseLimit) {
            frame = reverseLimit;
        }
    }
    x1_JNT_startProduction(frame, &x1_actor->jointProducer, x1_actor);
    x1_JNT_getRootTrans(&x1_actor->rootTranslation);
    pending = x1_actor->jointProducer.pending_output;
    if ((pending & 0x10) != 0) {
        x1_actor->flags |= 0x2000;
    } else if ((pending & 8) == 0 && didSwap) {
        /* A buffer swap moved stale previousJointMatrices into jointMatrices, and joint
         * production did not overwrite them (e.g. JNT_WORK_NO_PACK from an out-of-range motion
         * index such as ST1862's Durandal pod door, or 0x08000000 skip). Undo the swap so
         * jointMatrices keeps its previous valid pose and its existing 0x2000 dirty state. */
        void *swapTmp = x1_actor->jointMatrices;
        void *valueTmp = x1_actor->valueRecords;

        x1_actor->jointMatrices = x1_actor->previousJointMatrices;
        x1_actor->previousJointMatrices = swapTmp;
        x1_actor->animation.slot.bufferIndex = (x1_actor->animation.slot.bufferIndex + 1u) & 1u;
        swapTmp = x1_actor->staticValueRecords;
        x1_actor->staticValueRecords = valueTmp;
        x1_actor->valueRecords = swapTmp;
        QuadwordCopyMatrix(x1_actor->jointMatrices, x1_actor->previousJointMatrices);
        x1_actor->previous_joint_matrices = x1_actor->jointMatrices;
    }
    flags = animFlags;
    if ((pending & 0x40) != 0) {
        if ((flags & 0x10000000) != 0) {
            x1_actor->flags = (x1_actor->flags | 0x1000) & 0xffffdfff;
        } else if ((pending & 0x200) != 0) {
            /* Hidden abort (pending & 0x200) returns early with partial joints. */
            x1_actor->flags &= ~0x2000u;
        }
    }
    if ((pending & 0x10) != 0 || (pending & 0x40) != 0 || (didSwap && (pending & 8) != 0)) {
        ACT_clearUploadedPose(x1_actor);
    }
}

/*
 * The moment of a motion that a picture shows. The update of a logic frame produces the pose of
 * the clock's frame, and the picture of that logic frame's end shows it beside the positions of
 * that end. A picture that shows the part `reached` of the logic frame (0 to 1) shows the
 * motion on its way there: from the frame of the logic frame before, `from`, by the clock's
 * speed, and no further than the motion's limits (a loop that starts over has its end on that
 * way). At reached 1 it is the clock's frame itself. A motion that the logic frame before did
 * not play has no way to show, and shows its frame.
 */
static float ACT_poseMoment(float frame, float from, float speed, float reached, int continuing, float reverseLimit,
                            float forwardLimit) {
    float moment;

    if (reached == 1.0f || !continuing) {
        return frame;
    }
    if ((speed >= 0.0f && frame >= from) || (speed < 0.0f && frame <= from)) {
        /* The clock went on: the way is the stretch between its two frames. */
        return from + (frame - from) * reached;
    }
    /* The clock started over: the way runs on to the limit it passed. */
    moment = from + speed * reached;
    if (moment > forwardLimit) {
        moment = forwardLimit;
    }
    if (moment < reverseLimit) {
        moment = reverseLimit;
    }
    return moment;
}

/* The joints of the actor's pose that carry the weight of a shape (an expression of the face) in
 * lane z of their translation. */
static int ACT_shapeJoints(Actor *x1_actor, int joints[ACT_POSE_SHAPE_MAX]) {
    const int limit =
        (int)(sizeof(x1_actor->jointProducer.deferred_limits) / sizeof(x1_actor->jointProducer.deferred_limits[0]));
    const int maxCount = limit < ACT_POSE_SHAPE_MAX ? limit : ACT_POSE_SHAPE_MAX;
    int count = x1_actor->jointProducer.deferred_count;
    int i;

    if (count > maxCount) {
        count = maxCount;
    }
    for (i = 0; i < count; i++) {
        joints[i] = x1_actor->jointProducer.deferred_limits[i]->jointIndex;
    }
    return count < 0 ? 0 : count;
}

/*
 * Whether two morph-target weights lie in the same continuous blend bucket of
 * stage_shape_blend (zr_scene.cpp). Non-negative weights are continuous across
 * a single [k, k + 1] pair (including its upper endpoint k + 1, where shift = k + 1
 * with fraction 0 matches shift = k with fraction 1), while crossing across an
 * interior integer (e.g. 2.0 -> 0.0 or 1.5 -> 0.2) sweeps through an unrelated
 * intermediate morph target. Negative weights truncate toward zero and are
 * discontinuous at every negative integer boundary.
 */
static int ACT_shapeWeightSameBucket(float a, float b) {
    if (!(a == a) || !(b == b) || (a < 0.0f) != (b < 0.0f)) {
        return 0;
    }
    if (a < 0.0f) {
        if (a < -1e7f || b < -1e7f) {
            return 0;
        }
        return (int)a == (int)b;
    }
    {
        const float lo = a < b ? a : b;
        const float hi = a < b ? b : a;
        int base;

        if (hi - lo > 1.0f || hi > 1e7f) {
            return 0;
        }
        base = (int)lo;
        return hi <= (float)(base + 1);
    }
}

/*
 * Whether a recorded logic-frame pose can still be safely reproduced on sub-frames.
 * A child whose sequence handler queued a new motion for the next logic frame after
 * its parent's update keeps its matrix buffers and recorded FCV2 data intact, so it
 * can still step smoothly on this logic frame instead of freezing the whole family.
 */
static int ACT_poseRecordCanStep(const Actor *actor, const ActorPoseRecord *record) {
    if (actor == 0 || !record->valid || actor->inUseId == 0 || record->inUseId != actor->inUseId) {
        return 0;
    }
    if (actor->jointMatrices != record->jointMatrices ||
        actor->previousJointMatrices != record->previousJointMatrices) {
        return 0;
    }
    if (actor->animation.animData != record->animData && record->animData != 0 &&
        x1_FCV2_checkData(record->animData) != 0) {
        return 0;
    }
    return 1;
}

static ActorPoseRecord sPoseRecords[ACTOR_COUNT];

/* The pose of the logic frame before, for the pictures that mix it with the logic frame's own. */
#define ACT_POSE_KEEP_JOINTS 256
static JntMatrix sPoseBefore[ACT_POSE_KEEP_JOINTS];


/* The hair of an actor (main/exm_1.c) and the joints that the last logic frame produced, which
 * the hair of the next one goes on from: the pictures between the two pose the actor in the same
 * matrices. */
typedef struct ActorHairRecord {
    unsigned int serial; /* the logic frame that wrote the record, 0 for none */
    short in_use_id;
    int joints;
    const void *matrices; /* the matrices that the logic frame produced */
    Matrix produced[EX_HAIR_JOINTS];
    ExHairRecord hair;
} ActorHairRecord;

static ActorHairRecord sHairRecords[ACTOR_COUNT];
/*
 * Tracks when an actor's current jointMatrices buffer has already been converted in place by
 * x1_JNT_setModelMatrix(). Multiple actors can share a single modelResource; when one holds its
 * pose across >30 FPS sub-frames (0x2000 clear) while a sibling overwrites the shared model's
 * matrix tables, ACT_modelDrawSub re-applies this buffer with x1_JNT_applyModelMatrix().
 */
typedef struct ActorUploadedPose {
    unsigned char valid;
    short inUseId;
    const void *matrices;
    const void *model;
    const void *move;
} ActorUploadedPose;

static ActorUploadedPose sUploadedPose[ACTOR_COUNT];
/* Counts the logic frames, to tell a record of the logic frame before from an older one. */
static unsigned int sPoseSerial = 1;
static uint32_t sPoseCameraCuts;
/* The actor table, under a name that the functions' own actor parameter does not hide. */
static Actor *const sActors = x1_actor;

static int ACT_actorIndex(const Actor *actor) {
    if (actor == 0 || (uintptr_t)actor < (uintptr_t)sActors ||
        (uintptr_t)actor >= (uintptr_t)(sActors + ACTOR_COUNT)) {
        return -1;
    }
    return (int)(actor - sActors);
}

static void ACT_markUploadedPose(const Actor *actor, const void *model, const void *move) {
    int index = ACT_actorIndex(actor);

    if (index < 0 || actor->inUseId == 0 || actor->jointMatrices == 0 || model == 0 || move == 0) {
        return;
    }
    sUploadedPose[index].valid = 1;
    sUploadedPose[index].inUseId = actor->inUseId;
    sUploadedPose[index].matrices = actor->jointMatrices;
    sUploadedPose[index].model = model;
    sUploadedPose[index].move = move;
}

static void ACT_clearUploadedPose(const Actor *actor) {
    int index = ACT_actorIndex(actor);

    if (index < 0) {
        return;
    }
    sUploadedPose[index].valid = 0;
    sUploadedPose[index].inUseId = 0;
    sUploadedPose[index].matrices = 0;
    sUploadedPose[index].model = 0;
    sUploadedPose[index].move = 0;
}

static int ACT_hasUploadedPose(const Actor *actor, const void *model, const void *move) {
    int index = ACT_actorIndex(actor);
    const ActorUploadedPose *uploaded;

    if (index < 0 || actor->inUseId == 0 || actor->jointMatrices == 0 || model == 0 || move == 0) {
        return 0;
    }
    uploaded = &sUploadedPose[index];
    return uploaded->valid && uploaded->inUseId == actor->inUseId && uploaded->matrices == actor->jointMatrices &&
           uploaded->model == model && uploaded->move == move;
}

/* Forgets the poses of the logic frame before, as a logic frame begins, and gives each actor
 * back the root translation that its update produced: the logic reads that one. */
void x1_ACT_stepLogicFrame(void) {
    int index;

    sPoseSerial++;
    sPoseCameraCuts = x1_frame_camera_cuts();
    for (index = 0; index < ACTOR_COUNT; index++) {
        if (sPoseRecords[index].posed && sActors[index].inUseId != 0 &&
            sPoseRecords[index].inUseId == sActors[index].inUseId) {
            sActors[index].rootTranslation = sPoseRecords[index].rootTranslation;
        }
        sPoseRecords[index].valid = 0;
        sPoseRecords[index].posed = 0;
        sPoseRecords[index].wokenFromClip = 0;
    }
}

void x1_ACT_clearPoseState(Actor *actor) {
    int index;

    if (actor == 0 || (uintptr_t)actor < (uintptr_t)sActors ||
        (uintptr_t)actor >= (uintptr_t)(sActors + ACTOR_COUNT)) {
        return;
    }
    index = (int)(actor - sActors);
    sPoseRecords[index].valid = 0;
    sPoseRecords[index].posed = 0;
    sPoseRecords[index].wokenFromClip = 0;
    sPoseRecords[index].serial = 0;
    sPoseRecords[index].inUseId = 0;
    sHairRecords[index].serial = 0;
    sHairRecords[index].in_use_id = 0;
    sHairRecords[index].hair.chains = 0;
    ACT_clearUploadedPose(actor);
}

void x1_ACT_clearAllPoseStates(void) {
    int index;

    for (index = 0; index < ACTOR_COUNT; index++) {
        sPoseRecords[index].valid = 0;
        sPoseRecords[index].posed = 0;
        sPoseRecords[index].wokenFromClip = 0;
        sPoseRecords[index].serial = 0;
        sPoseRecords[index].inUseId = 0;
        sHairRecords[index].serial = 0;
        sHairRecords[index].in_use_id = 0;
        sHairRecords[index].hair.chains = 0;
        sUploadedPose[index].valid = 0;
        sUploadedPose[index].inUseId = 0;
        sUploadedPose[index].matrices = 0;
        sUploadedPose[index].model = 0;
        sUploadedPose[index].move = 0;
    }
}

/* The length of a row of three. */
static float ACT_rowLength(const float *row) {
    return __builtin_sqrtf(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
}

/*
 * Mixes the pose before into the pose in matrices: each axis of a joint's turn mixed and brought
 * back to the length the two poses give it, its place mixed. Lane w keeps the values of the pose
 * in matrices.
 */
static void ACT_mixPose(JntMatrix *matrices, const JntMatrix *before, int joints, float reached) {
    int j;

    /* Joint 0 is the actor's world placement matrix (identical for both poses); mix skeleton joints 1..joints-1. */
    for (j = 1; j < joints; j++) {
        const float (*a)[4] = before[j].elements;
        float (*m)[4] = matrices[j].elements;
        int row;
        int column;
        int degenerate = 0;

        for (row = 0; row < 3; row++) {
            if (ACT_rowLength(a[row]) <= 1e-6f || ACT_rowLength(m[row]) <= 1e-6f) {
                degenerate = 1;
                break;
            }
        }
        if (degenerate) {
            continue;
        }
        for (row = 0; row < 3; row++) {
            const float lengthBefore = ACT_rowLength(a[row]);
            const float lengthLast = ACT_rowLength(m[row]);
            const float length = lengthBefore + (lengthLast - lengthBefore) * reached;
            float mixed;

            for (column = 0; column < 3; column++) {
                m[row][column] = a[row][column] + (m[row][column] - a[row][column]) * reached;
            }
            mixed = ACT_rowLength(m[row]);
            if (mixed > 1e-6f) {
                for (column = 0; column < 3; column++) {
                    m[row][column] *= length / mixed;
                }
            }
        }
        for (column = 0; column < 3; column++) {
            m[3][column] = a[3][column] + (m[3][column] - a[3][column]) * reached;
        }
    }
}

/*
 * The pose of a picture between two logic frames of the same motion: the poses of the two moments
 * the original showed, the logic frame before (from) and the logic frame's own (frame), both
 * produced at the actor's placement of this picture, mixed by the part reached. The original only
 * ever read the motion's curves at the moments of its logic frames; curves read at a moment between
 * two of them can swing far off both (a hand that leaves its place on the waist for a few
 * pictures). Producing both poses with the same code keeps every joint in the space the game keeps
 * it in, and a face that hangs from the head follows the head of this picture.
 */
static int ACT_poseBetween(Actor *x1_actor, ActorPoseRecord *record, float reached, int joints) {
    Vector4 rootBefore;
    Vector4 headPosBefore;
    Vector4 savedLookAngles[2];
    Vector4 fromLookAngles[2];
    float savedEyeYaw[2];
    float savedEyePitch[2];
    float fromEyeYaw[2];
    float fromEyePitch[2];
    Actor *lookOwner = x1_actor->parent != 0 ? x1_actor->parent : x1_actor;
    const float since = x1_StepSince;
    const int tick = x1_Step.tick;
    const unsigned int fromSlotFlags = record->fromBlended ? (record->slotFlags | 2u) : record->slotFlags;
    int clippedFrom;
    int clippedTo;

    /* Advance look tracking independently on both endpoint poses from the same starting look
     * state, then blend the resulting look angles, eye angles, and head position by reached.
     * This removes the 30 Hz sawtooth where intermediate sub-frames chased the frozen `from`
     * spine pose before snapping to `frame` on the logic-frame boundary.
     * When a motion blend just finished on this logic frame (fromBlended), reproduce the
     * previous logic frame's blended ending pose so sub-frame 1 does not snap to unblended. */
    if (since > 0.0f) {
        savedLookAngles[0] = lookOwner->cleared600[0];
        savedLookAngles[1] = lookOwner->cleared600[1];
        savedEyeYaw[0] = lookOwner->look_eyes[0].yaw;
        savedEyePitch[0] = lookOwner->look_eyes[0].pitch;
        savedEyeYaw[1] = lookOwner->look_eyes[1].yaw;
        savedEyePitch[1] = lookOwner->look_eyes[1].pitch;
    }
    x1_Step.tick = 0;
    ACT_producePose(x1_actor, fromSlotFlags, record->animFlags, record->from, 0, record, record->fromBlended);
    clippedFrom = (x1_actor->flags & 0x1000u) != 0 || (x1_actor->jointProducer.pending_output & 0x240u) == 0x240u;
    if (!clippedFrom) {
        memcpy(sPoseBefore, x1_actor->jointMatrices, (size_t)joints * sizeof(JntMatrix));
        rootBefore = x1_actor->rootTranslation;
        headPosBefore = x1_actor->look_head_position;
        if (since > 0.0f) {
            fromLookAngles[0] = lookOwner->cleared600[0];
            fromLookAngles[1] = lookOwner->cleared600[1];
            fromEyeYaw[0] = lookOwner->look_eyes[0].yaw;
            fromEyePitch[0] = lookOwner->look_eyes[0].pitch;
            fromEyeYaw[1] = lookOwner->look_eyes[1].yaw;
            fromEyePitch[1] = lookOwner->look_eyes[1].pitch;
        }
    }
    if (since > 0.0f) {
        lookOwner->cleared600[0] = savedLookAngles[0];
        lookOwner->cleared600[1] = savedLookAngles[1];
        lookOwner->look_eyes[0].yaw = savedEyeYaw[0];
        lookOwner->look_eyes[0].pitch = savedEyePitch[0];
        lookOwner->look_eyes[1].yaw = savedEyeYaw[1];
        lookOwner->look_eyes[1].pitch = savedEyePitch[1];
    }
    ACT_producePose(x1_actor, record->slotFlags, record->animFlags, record->frame, 0, record, 0);
    x1_StepSince = since;
    x1_Step.tick = tick;
    clippedTo = (x1_actor->flags & 0x1000u) != 0 || (x1_actor->jointProducer.pending_output & 0x240u) == 0x240u;
    if (clippedFrom || clippedTo) {
        /* If either pose aborted early on frustum/hidden clip, its joints 1..N were not produced:
         * never blend stale or partial joint matrices into the live pose. */
        return 0;
    }
    ACT_mixPose(x1_actor->jointMatrices, sPoseBefore, joints, reached);
    x1_actor->rootTranslation.x = rootBefore.x + (x1_actor->rootTranslation.x - rootBefore.x) * reached;
    x1_actor->rootTranslation.y = rootBefore.y + (x1_actor->rootTranslation.y - rootBefore.y) * reached;
    x1_actor->rootTranslation.z = rootBefore.z + (x1_actor->rootTranslation.z - rootBefore.z) * reached;
    x1_actor->look_head_position.x = headPosBefore.x + (x1_actor->look_head_position.x - headPosBefore.x) * reached;
    x1_actor->look_head_position.y = headPosBefore.y + (x1_actor->look_head_position.y - headPosBefore.y) * reached;
    x1_actor->look_head_position.z = headPosBefore.z + (x1_actor->look_head_position.z - headPosBefore.z) * reached;
    if (since > 0.0f) {
        int r;

        for (r = 0; r < 2; r++) {
            lookOwner->cleared600[r].x =
                fromLookAngles[r].x + (lookOwner->cleared600[r].x - fromLookAngles[r].x) * reached;
            lookOwner->cleared600[r].y =
                fromLookAngles[r].y + (lookOwner->cleared600[r].y - fromLookAngles[r].y) * reached;
            lookOwner->cleared600[r].z =
                fromLookAngles[r].z + (lookOwner->cleared600[r].z - fromLookAngles[r].z) * reached;
            lookOwner->cleared600[r].w =
                fromLookAngles[r].w + (lookOwner->cleared600[r].w - fromLookAngles[r].w) * reached;
            lookOwner->look_eyes[r].yaw = fromEyeYaw[r] + (lookOwner->look_eyes[r].yaw - fromEyeYaw[r]) * reached;
            lookOwner->look_eyes[r].pitch =
                fromEyePitch[r] + (lookOwner->look_eyes[r].pitch - fromEyePitch[r]) * reached;
        }
    }
    return 1;
}

static void ACT_poseMotionSub(Actor *x1_actor, float reached) {
    ActorPoseRecord *record = &sPoseRecords[x1_actor - sActors];
    void *matrices = x1_actor->jointMatrices;
    void *model = x1_actor->modelResource;
    void *move = x1_actor->move;
    int joints;
    int usedBetween = 0;

    /* A motion that the logic changed after the update starts with the next logic frame;
     * sub-frames continue posing the logic frame's recorded motion unless buffers swapped. */
    if (!ACT_poseRecordCanStep(x1_actor, record)) {
        return;
    }
    if (0x408 == (x1_actor->flags & 0x408)) {
        return;
    }
    if (matrices == 0 || (model != 0 && memcmp(model, "lex", 3) != 0) || (0 != move && memcmp(move, "JNT", 3) != 0)) {
        return;
    }
    /* The root translation that the update produced, as the logic left it. */
    if (!record->posed) {
        record->rootTranslation = x1_actor->rootTranslation;
        record->posed = 1;
    }
    {
        const JntHairIdSource *skeleton = move;
        ActorHairRecord *hairRec = &sHairRecords[x1_actor - sActors];
        const ExHairRecord *showHair =
            (hairRec->serial == sPoseSerial && hairRec->in_use_id == x1_actor->inUseId && hairRec->hair.chains > 0)
                ? &hairRec->hair
                : 0;

        const int cut = record->cut || x1_frame_camera_cuts() != sPoseCameraCuts;

        joints = skeleton != 0 ? skeleton->channel_limit : 0;
        x1_EXM_hairShow(showHair, cut ? 1.0f : reached);
        if (!cut && reached < 1.0f && record->continuing && joints > 0 && joints <= ACT_POSE_KEEP_JOINTS) {
            usedBetween = ACT_poseBetween(x1_actor, record, reached, joints);
        } else {
            const float poseReached = cut ? 1.0f : reached;

            x1_FCV2_setBetween(poseReached < 1.0f);
            ACT_producePose(x1_actor, record->slotFlags, record->animFlags,
                            ACT_poseMoment(record->frame, record->from, record->speed, poseReached, record->continuing,
                                           record->reverseLimit, record->forwardLimit),
                            0, record, 0);
            x1_FCV2_setBetween(0);
        }
    }
    /* The whole part of a shape weight picks the pair of shapes that its fraction mixes
     * (stage_shape_blend of zr_scene.cpp). Compare both the starting weight (from sPoseBefore)
     * and the interpolated weight against the logic frame's weight so stepping across a morph
     * target boundary (e.g. 2.0 -> 0.0) never flashes an intermediate target on later sub-frames. */
    for (int i = 0; i < record->shapeCount; i++) {
        const int joint = record->shapeJoints[i];
        float *weight = &((JntMatrix *)matrices + joint)->elements[3][2];
        const float target = record->shapeWeights[i];

        if (usedBetween && joint >= 0 && joint < joints) {
            const float fromWeight = sPoseBefore[joint].elements[3][2];

            if (!ACT_shapeWeightSameBucket(fromWeight, target)) {
                *weight = target;
                continue;
            }
        }
        if (!ACT_shapeWeightSameBucket(*weight, target)) {
            *weight = target;
        }
    }
    x1_EXM_hairSolve(0);
}

/*
 * Poses a child whose parent is unclipped at the shown moment. When the parent was clipped on
 * the logic frame, the child was flagged 0x1000 without running ACT_updateMotionSub and has no
 * valid pose record; produce its pose at its current slot frame so its attachment updates and
 * 0x1000 clears cleanly, and remember wokenFromClip so subsequent sub-frames of the same logic
 * frame keep updating the child's attachment to the moving parent.
 */
static void ACT_poseChild(Actor *child, float reached) {
    ActorPoseRecord *record;

    if (child == 0 || child->inUseId == 0) {
        return;
    }
    record = &sPoseRecords[child - sActors];
    if (record->valid && record->inUseId == child->inUseId) {
        ACT_poseMotionSub(child, reached);
        return;
    }
    if (((child->flags & 0x1000) == 0 && !(record->wokenFromClip && record->inUseId == child->inUseId)) ||
        0x408 == (child->flags & 0x408)) {
        return;
    }
    if (child->jointMatrices == 0 ||
        (child->modelResource != 0 && memcmp(child->modelResource, "lex", 3) != 0) ||
        (child->move != 0 && memcmp(child->move, "JNT", 3) != 0)) {
        return;
    }
    {
        const float since = x1_StepSince;
        const int tick = x1_Step.tick;

        if (record->inUseId != child->inUseId) {
            record->valid = 0;
            record->posed = 0;
            record->serial = 0;
            record->inUseId = child->inUseId;
        }
        if (!record->posed) {
            record->rootTranslation = child->rootTranslation;
            record->posed = 1;
        }
        record->wokenFromClip = 1;
        x1_StepSince = 0.0f;
        x1_Step.tick = 0;
        x1_EXM_hairSolve(0);
        ACT_producePose(child, child->animation.slot.flags, child->animation.slot.flags,
                        child->animation.slot.frame, 0, 0, 0);
        x1_StepSince = since;
        x1_Step.tick = tick;
    }
}

/*
 * The pose of the picture that the piece which starts a logic frame belongs to: the update
 * produced the one of the logic frame's end and took the piece's time. Nothing at the original
 * rate, where the picture shows that end.
 */
void x1_ACT_updateMotionShown(Actor *root) {
    const int tick = x1_Step.tick;
    int childIndex;

    if (x1_Step.dt == 1.0f || root->inUseId == 0 || root->parent != 0 || !sPoseRecords[root - sActors].valid ||
        sPoseRecords[root - sActors].inUseId != root->inUseId) {
        return;
    }
    x1_Step.tick = 0;
    ACT_poseMotionSub(root, x1_Step.dt);
    for (childIndex = 0; childIndex < root->childCount; childIndex++) {
        if ((root->flags & 0x1000) == 0) {
            ACT_poseChild(root->children[childIndex], x1_Step.dt);
        } else {
            root->children[childIndex]->flags |= 0x1000;
        }
    }
    x1_Step.tick = tick;
}

/*
 * The logic frame's own pose, with its hair: the pose before is the one of the logic frame
 * before, wherever the pictures between have posed the actor since.
 */
static void ACT_produceLogicPose(Actor *x1_actor, unsigned int slotFlags) {
    ActorAnimSlot *slot = &x1_actor->animation.slot;
    ActorHairRecord *record = &sHairRecords[x1_actor - sActors];
    const JntHairIdSource *skeleton = x1_actor->move;
    const int joints = skeleton != 0 ? skeleton->channel_limit : 0;
    const int swap = (slotFlags & 0x10000) != 0;
    int follows;

    if (!zstep_active() || joints <= 0 || joints > EX_HAIR_JOINTS) {
        record->serial = 0;
        record->hair.chains = 0;
        x1_EXM_hairSolve(0);
        ACT_producePose(x1_actor, slotFlags, slot->flags, slot->frame, swap, 0, 0);
        return;
    }
    follows = record->serial != 0 && (record->serial == sPoseSerial || record->serial + 1 == sPoseSerial) &&
              record->in_use_id == x1_actor->inUseId && record->joints == joints &&
              record->matrices == x1_actor->previous_joint_matrices;
    if (follows) {
        memcpy(x1_actor->previous_joint_matrices, record->produced, (size_t)joints * sizeof(Matrix));
    }
    x1_EXM_hairSolve(&record->hair);
    ACT_producePose(x1_actor, slotFlags, slot->flags, slot->frame, swap, 0, 0);
    x1_EXM_hairSolve(0);
    if ((x1_actor->jointProducer.pending_output & 0x10) != 0 &&
        (x1_actor->jointProducer.pending_output & 0x40) == 0) {
        x1_EXM_hairKeep(&record->hair, x1_actor->jointMatrices, joints, follows);
        memcpy(record->produced, x1_actor->jointMatrices, (size_t)joints * sizeof(Matrix));
        record->serial = sPoseSerial;
        record->in_use_id = x1_actor->inUseId;
        record->joints = joints;
        record->matrices = x1_actor->jointMatrices;
    } else {
        record->serial = 0;
        record->hair.chains = 0;
    }
}

/*
 * The check of a developer (the environment variable X1_STEP_AUDIT): produces each actor's pose
 * once more for the moment of the logic frame's own pose, with no time gone by since it. Nothing
 * of the actor's record may change then. A word that does change belongs to something that
 * advances once per pose instead of by the time between poses, and is reported once, with its
 * offset in the record.
 */
static void ACT_auditPose(Actor *x1_actor) {
    static unsigned char reported[sizeof(Actor) / 4 + 1];
    static Actor before;
    ActorPoseRecord *record = &sPoseRecords[x1_actor - sActors];
    const float since = x1_StepSince;
    const ZstepPiece piece = x1_Step;
    unsigned int word;

    if (!ACT_poseRecordCanStep(x1_actor, record)) {
        return;
    }
    memcpy(&before, x1_actor, sizeof(Actor));
    x1_StepSince = 0.0f;
    x1_Step.dt = 0.0f;
    x1_Step.tick = 0;
    ACT_poseMotionSub(x1_actor, x1_StepPhase);
    x1_StepSince = since;
    x1_Step = piece;
    for (word = 0; word < sizeof(Actor) / 4; word++) {
        unsigned int old_value, new_value;

        memcpy(&old_value, (const char *)&before + word * 4, 4);
        memcpy(&new_value, (const char *)x1_actor + word * 4, 4);
        if (old_value != new_value && !reported[word]) {
            reported[word] = 1;
            x1_step_audit_word((int)(x1_actor - sActors),
                               x1_actor->modelResource ? actModelName(x1_actor->modelResource) : 0, word * 4, old_value,
                               new_value);
        }
    }
}

/*
 * The check of the drawn poses, with time frozen (X1_STEP_FREEZE): after the actors are drawn,
 * each actor's joint matrices must be what they were after the draw before, on a frame that
 * starts no logic frame. The first matrix that differs is reported once per actor.
 */
void x1_ACT_stepAuditDraw(void) {
    static unsigned char *copies[ACTOR_COUNT];
    static size_t sizes[ACTOR_COUNT];
    static unsigned char reported[ACTOR_COUNT];
    int index;

    if (x1_step_audit_mode() == 3) {
        /* The check of jumps: how far any joint moved against its actor's root since the draw
         * before. A pose that falls apart for a frame shows as a far larger move than the
         * motion around it. The largest move of each drawn frame is reported. */
        float largest = 0.0f;
        int who = -1;

        for (index = 0; index < ACTOR_COUNT; index++) {
            Actor *actor = &sActors[index];
            const float *now;
            const float *before;
            size_t size, joint;

            if (actor->inUseId == 0 || actor->jointMatrices == 0) {
                sizes[index] = 0;
                continue;
            }
            now = (const float *)actor->jointMatrices;
            size = zmem_block_size(now) - (size_t)((const unsigned char *)now - (const unsigned char *)zmem_block_base(now));
            if (size > 64 * 128) {
                size = 64 * 128;
            }
            if (sizes[index] == size) {
                before = (const float *)copies[index];
                for (joint = 1; joint * 64 + 64 <= size; joint++) {
                    float dx = (now[joint * 16 + 12] - now[12]) - (before[joint * 16 + 12] - before[12]);
                    float dy = (now[joint * 16 + 13] - now[13]) - (before[joint * 16 + 13] - before[13]);
                    float dz = (now[joint * 16 + 14] - now[14]) - (before[joint * 16 + 14] - before[14]);
                    float move = dx * dx + dy * dy + dz * dz;

                    if (move > largest && move < 1.0e12f) {
                        largest = move;
                        who = index;
                    }
                }
            } else {
                copies[index] = (unsigned char *)realloc(copies[index], size);
                sizes[index] = size;
            }
            memcpy(copies[index], now, size);
        }
        x1_step_audit_jump(who, x1_StepDrawTick, largest);
        return;
    }
    if (!x1_step_freeze()) {
        return;
    }
    for (index = 0; index < ACTOR_COUNT; index++) {
        Actor *actor = &sActors[index];
        const unsigned char *block;
        size_t size;

        if (actor->inUseId == 0 || actor->jointMatrices == 0) {
            sizes[index] = 0;
            continue;
        }
        block = (const unsigned char *)actor->jointMatrices;
        size = zmem_block_size(block) - (size_t)(block - (const unsigned char *)zmem_block_base(block));
        if (size > 64 * 256) {
            size = 64 * 256;
        }
        if (!x1_StepDrawTick && sizes[index] == size && !reported[index] && memcmp(copies[index], block, size) != 0) {
            size_t at;

            for (at = 0; at + 4 <= size && memcmp(copies[index] + at, block + at, 4) == 0; at += 4) {
            }
            {
                size_t joints[64];
                int count = 0;
                size_t m;

                for (m = 0; m * 64 + 64 <= size && count < 64; m++) {
                    if (memcmp(copies[index] + m * 64, block + m * 64, 64) != 0) {
                        joints[count++] = m;
                    }
                }
                reported[index] = 1;
                x1_step_audit_matrices(index, actor->modelResource ? actModelName(actor->modelResource) : 0,
                                       actor->parent ? (int)(actor->parent - sActors) : -1, joints, count,
                                       at % 64 / 4, *(const float *)(copies[index] + at),
                                       *(const float *)(block + at));
            }
        }
        if (sizes[index] != size) {
            copies[index] = (unsigned char *)realloc(copies[index], size);
            sizes[index] = size;
        }
        memcpy(copies[index], block, size);
    }
}

/* The audit's pass over every actor that has a pose. */
static void ACT_auditPass(void) {
    int index;

    for (index = 0; index < ACTOR_COUNT; index++) {
        Actor *root = &sActors[index];
        int childIndex;

        if (root->inUseId == 0 || root->parent != 0 || !sPoseRecords[index].valid ||
            sPoseRecords[index].inUseId != root->inUseId) {
            continue;
        }
        ACT_auditPose(root);
        for (childIndex = 0; childIndex < root->childCount; childIndex++) {
            ACT_auditPose(root->children[childIndex]);
        }
    }
}

/*
 * The audit of a piece: two passes of poses with no time gone by. The first compares each
 * actor's record. Between the first and the second the whole game memory must stay as it is,
 * and every allocation that does not is reported once, with the first offset that changed.
 */
static void ACT_auditPoses(void) {
    static unsigned char *snapshot;
    static size_t snapshot_size;
    static void *reported[256];
    static int reported_count;
    const unsigned char *base = (const unsigned char *)zmem_range_base();
    ZmemInfo info;
    size_t at;

    static unsigned int pieces;

    /* The copy of the game memory is heavy: one piece in sixteen takes it. */
    if ((pieces++ & 15) != 0) {
        ACT_auditPass();
        return;
    }
    /* X1_STEP_AUDIT=2 compares the logic frame's own poses with the first pass instead. */
    if (x1_step_audit_mode() != 2) {
        ACT_auditPass();
    }
    zmem_info(&info);
    if (snapshot_size < info.committed_bytes) {
        snapshot = (unsigned char *)realloc(snapshot, info.committed_bytes);
        snapshot_size = info.committed_bytes;
    }
    memcpy(snapshot, base, info.committed_bytes);
    ACT_auditPass();
    for (at = 0; at + 8 <= info.committed_bytes; at += 8) {
        void *block;
        int known;

        if (memcmp(snapshot + at, base + at, 8) == 0) {
            continue;
        }
        block = zmem_block_base(base + at);
        for (known = 0; known < reported_count && reported[known] != block; known++) {
        }
        if (known == reported_count && reported_count < 256) {
            unsigned int old_value, new_value;

            reported[reported_count++] = block;
            memcpy(&old_value, snapshot + at, 4);
            memcpy(&new_value, base + at, 4);
            {
                int owner;
                const char *name = 0;

                for (owner = 0; owner < ACTOR_COUNT; owner++) {
                    if (sActors[owner].inUseId != 0 && sActors[owner].jointMatrices != 0 &&
                        zmem_block_base(sActors[owner].jointMatrices) == block && sActors[owner].modelResource) {
                        name = actModelName(sActors[owner].modelResource);
                    }
                }
                x1_step_audit_memory(zmem_block_size(base + at), name,
                                     block ? (size_t)(base + at - (const unsigned char *)block) : at, old_value,
                                     new_value);
            }
        }
    }
}

/* The same for one actor and the actors attached to it: for code that draws an actor of its own
 * on frames between two logic frames (the models of the menus). */
/*
 * Whether an actor and the actors that hang from it keep the logic frame's poses on the pictures
 * between logic frames: when the motion of one that hangs from it changed after the update (a face
 * that starts a blink or an expression under the body), that one keeps the logic frame's pose, and
 * a body posed at a later moment would move its head away from it: the face would slide off the
 * head. The whole family then shows the logic frame's poses, as the original's picture did.
 */
static int ACT_familyHolds(Actor *root) {
    int childIndex;

    for (childIndex = 0; childIndex < root->childCount; childIndex++) {
        Actor *child = root->children[childIndex];
        const ActorPoseRecord *record;

        if (child == 0 || child->inUseId == 0) {
            continue;
        }
        record = &sPoseRecords[child - sActors];
        if (record->valid && record->inUseId == child->inUseId && !ACT_poseRecordCanStep(child, record)) {
            return 1;
        }
    }
    return 0;
}

void x1_ACT_stepMotionActor(Actor *root, float reached) {
    int index = (int)(root - sActors);
    int childIndex;

    if (index < 0 || index >= ACTOR_COUNT || root->inUseId == 0 || root->parent != 0 || !sPoseRecords[index].valid ||
        sPoseRecords[index].inUseId != root->inUseId || ACT_familyHolds(root)) {
        return;
    }
    ACT_poseMotionSub(root, reached);
    if (root->childCount > 0) {
        if ((root->flags & 0x1000) == 0) {
            for (childIndex = 0; childIndex < root->childCount; childIndex++) {
                ACT_poseChild(root->children[childIndex], reached);
            }
        } else {
            for (childIndex = 0; childIndex < root->childCount; childIndex++) {
                root->children[childIndex]->flags |= 0x1000;
            }
        }
    }
}

/* Poses again the actors that x1_FieldStepShow moved after their motion update (field_step.c). */
void x1_ACT_stepMotionMoved(void) {
    const float since = x1_StepSince;
    const int tick = x1_Step.tick;
    int index;

    x1_StepSince = 0.0f;
    x1_Step.tick = 0;
    for (index = 0; index < ACTOR_COUNT; index++) {
        Actor *moved = &sActors[index];
        float reached;

        if (moved->inUseId != 0 && x1_ActStepPoseAgain(moved, &reached)) {
            x1_ACT_stepMotionActor(moved->parent != 0 ? moved->parent : moved, reached);
        }
    }
    x1_StepSince = since;
    x1_Step.tick = tick;
}

/*
 * Produces the pose of every actor whose motion the last logic frame updated, for a picture
 * that shows the part `reached` of the logic frame: the motion's clock stays the logic's, and
 * the pose mixes the poses of the logic frame before and the logic frame's own (ACT_poseBetween),
 * or is read at the moment of the frame being drawn (ACT_poseMoment) when the motion did not go on.
 */
void x1_ACT_stepMotion(float reached) {
    int index;

    if (x1_step_audit_mode()) {
        ACT_auditPoses();
    }

    for (index = 0; index < ACTOR_COUNT; index++) {
        Actor *root = &sActors[index];
        int childIndex;

        if (root->inUseId == 0 || root->parent != 0 || !sPoseRecords[index].valid ||
            sPoseRecords[index].inUseId != root->inUseId || ACT_familyHolds(root)) {
            continue;
        }
        ACT_poseMotionSub(root, reached);
        if (root->childCount > 0) {
            if ((root->flags & 0x1000) == 0) {
                for (childIndex = 0; childIndex < root->childCount; childIndex++) {
                    ACT_poseChild(root->children[childIndex], reached);
                }
            } else {
                for (childIndex = 0; childIndex < root->childCount; childIndex++) {
                    root->children[childIndex]->flags |= 0x1000;
                }
            }
        }
    }
}

/*
 * Advances one actor's animation by a frame: counts down its pause, transition
 * and hold counters, applies the queued motion, rebuilds and swaps the joint
 * matrices, and runs the joint production.
 */
static void ACT_updateMotionSub(Actor *x1_actor, int pause) {
    ActorAnimationState *animation = &x1_actor->animation;
    ActorAnimSlot *slot = &animation->slot;
    ActorAnimSlot *pending = slot;
    unsigned int slotFlags = slot->flags;
    unsigned int flags = slotFlags;
    void *matrices;
    void *model;
    void *move;
    float frame;

    /* Counts down the pause counter, unless the update is paused. */
    if (pause == 0) {
        if (x1_actor->pauseCounter > 0) {
            x1_actor->pauseCounter--;
        } else {
            x1_actor->pauseCounter = 0;
        }
    }
    if (0x408 == (x1_actor->flags & 0x408)) {
        return;
    }
    /* Counts down the transition and hold frames. */
    if (0 != x1_actor->transitionFrames) {
        x1_actor->transitionFrames -= 1;
        x1_actor->animation.slot.flags &= 0xbfffffff;
        flags = pending->flags;
    } else if (x1_actor->holdFrames >= 0) {
        x1_actor->holdFrames = x1_actor->holdFrames + -1;
        x1_actor->animation.slot.flags |= 0x40000000;
        if (0 > x1_actor->holdFrames) {
            x1_actor->animation.slot.flags &= 0xbfffffff;
        }
        flags = pending->flags;
    }
    ACT_runQueuedMotion(x1_actor, pending);
    slot = &animation->slot;
    model = x1_actor->modelResource;
    move = x1_actor->move;
    matrices = x1_actor->jointMatrices;
    /* The model file starts with "lex" and the skeleton file with "JNT". */
    if (matrices == 0 || (model != 0 && memcmp(model, "lex", 3) != 0) || (0 != move && memcmp(move, "JNT", 3) != 0)) {
        return;
    }
    {
        /* The pose is produced from the clock as it stands before this update moves it. */
        ActorPoseRecord *record = &sPoseRecords[x1_actor - sActors];
        const int prevContinuing = record->serial + 1 == sPoseSerial && record->inUseId == x1_actor->inUseId &&
                                   record->motion == animation->animData;
        const int prevBlended = prevContinuing && (record->slotFlags & 2u) != 0 && record->pauseCounter == 0;
        const float prevBlendEndFrame = record->blendEndFrame;
        const float prevBlendDuration = record->blendDuration;

        /* The motion goes on from the logic frame before when that one played the same data. */
        record->continuing = prevContinuing;
        record->cut = !record->continuing && (slotFlags & 2) == 0;
        /* A clock that started over shows its way to the end only when it is the same stretch
         * of the same motion that starts again: a loop. Anything else (another entry of the
         * pack, other limits, a motion set again that blends in from the pose before) has no
         * way to show. */
        if (record->continuing && ((slot->speed >= 0.0f && slot->frame < record->frame) ||
                                   (slot->speed < 0.0f && slot->frame > record->frame))) {
            record->continuing = (slot->flags & 8) != 0 && (slotFlags & 2) == 0 &&
                                 record->reverseLimit == slot->reverseLimit &&
                                 record->forwardLimit == slot->forwardLimit;
        }
        if (!record->continuing && (slotFlags & 2) == 0) {
            record->cut = 1;
        }
        /* A clock that a script put further on in the same motion than it plays in a logic frame
         * does not run through what lies between, and an actor that was put elsewhere does not go
         * through it either: the motion and the hair show the logic frame's own pose at once. */
        if (record->continuing) {
            const float step =
                __builtin_fabsf(slot->speed) > ANIM_SPEED_DEFAULT ? __builtin_fabsf(slot->speed) : ANIM_SPEED_DEFAULT;
            const float way = slot->frame - record->frame;

            if ((slot->speed >= 0.0f ? way : -way) > step * 1.5f) {
                record->continuing = 0;
                record->cut = 1;
            }
        }
        if (x1_frame_camera_cuts() != sPoseCameraCuts ||
            x1_ActStepPlaced(x1_actor->parent != 0 ? x1_actor->parent : x1_actor)) {
            record->continuing = 0;
            record->cut = 1;
        }
        record->from = record->frame;
        record->fromBlended = record->continuing && prevBlended && (slotFlags & 2u) == 0 && (slotFlags & 0x10000u) == 0;
        record->fromBlendEndFrame = prevBlendEndFrame;
        record->fromBlendDuration = prevBlendDuration;
        record->serial = sPoseSerial;
        record->inUseId = x1_actor->inUseId;
        record->motion = animation->animData;
        record->slotFlags = slotFlags;
        record->frame = slot->frame;
        record->speed = slot->speed;
        record->animFlags = slot->flags;
        record->channelMask = slot->channelMask;
        record->reverseLimit = slot->reverseLimit;
        record->forwardLimit = slot->forwardLimit;
        record->blendEndFrame = animation->blendEndFrame;
        record->blendDuration = animation->blendDuration;
        record->clipR = animation->blendWork[3];
        record->pauseCounter = x1_actor->pauseCounter;
        ACT_produceLogicPose(x1_actor, slotFlags);
        record->shapeCount = x1_actor->jointMatrices != 0 ? ACT_shapeJoints(x1_actor, record->shapeJoints) : 0;
        for (int i = 0; i < record->shapeCount; i++) {
            record->shapeWeights[i] = ((JntMatrix *)x1_actor->jointMatrices + record->shapeJoints[i])->elements[3][2];
        }
        record->animData = animation->animData;
        record->jointMatrices = x1_actor->jointMatrices;
        record->previousJointMatrices = x1_actor->previousJointMatrices;
        record->posed = 0;
        record->wokenFromClip = 0;
        record->valid = 1;
    }
    if ((slotFlags & 0x10000) != 0) {
        slot->flags = slot->flags & 0xfffeffff;
    }
    x1_ANM_update(&animation->clock);
}

/*
 * Applies the actor's draw environment to the model renderer: Z write, stencil,
 * transparency, fog and point lights, each when its flag bit is set.
 */
void x1_ACT_setDrawEnv(Actor *x1_actor) {
    ActorDrawEnv *environment = &x1_actor->drawEnv;
    unsigned int flags = environment->flags;
    int lightIndex;

    x1_nmlModelSetZwrite(flags & 2);
    x1_nmlModelSetStencil(flags & 4);
    if ((flags & 1) != 0) {
        x1_nmlModelSetToumei(flags & 1);
        x1_nmlModelSetAlpha(environment->alpha);
        x1_nmlModelSetTransparency(environment->transparency);
    }
    if ((flags & 8) != 0) {
        x1_nmlModelSetFogCol((const Vector4 *)environment->fogColor);
        x1_nmlModelSetFogDist(environment->fogDistance[0], environment->fogDistance[1], environment->fogDistance[2],
                           environment->fogDistance[3]);
    }
    if ((flags & 0x20) != 0) {
        for (lightIndex = 0; lightIndex < 3; lightIndex++) {
            x1_nmlModelSetPointLight(lightIndex, (const Vector4 *)environment->lightPosition[lightIndex],
                                  (const Vector4 *)environment->lightColor[lightIndex]);
        }
    }
}

/* Draws a root actor, then its children unless the actor has flag 0x1008. */
void x1_ACT_modelDraw(Actor *x1_actor) {
    Actor **children;
    int childIndex;

    if (x1_actor->parent == 0) {
        ACT_modelDrawSub(x1_actor);
        if ((x1_actor->flags & 0x1008) == 0) {
            if (x1_actor->childCount > 0) {
                children = x1_actor->children;
                for (childIndex = 0; childIndex < x1_actor->childCount; childIndex++) {
                    ACT_modelDrawSub(children[childIndex]);
                }
            }
        }
    }
}

static void ACT_applyDeferredShapes(const Actor *x1_actor) {
    int i;

    if ((x1_actor->drawEnv.flags & 0x400) != 0) {
        return;
    }
    for (i = 0; i < x1_actor->jointProducer.deferred_count; i++) {
        ActorShapeBinding *shapeRecord = x1_actor->jointProducer.deferred_limits[i];
        JntMatrix *jointRow = (JntMatrix *)x1_actor->jointMatrices + shapeRecord->jointIndex;

        x1_nmlModelSetShapeId(shapeRecord->shapeId, jointRow->elements[3][2]);
    }
}

/*
 * Draws one actor's model. Pending deferred shape bindings are applied first,
 * then the light, scale and render state are set, and the model is submitted.
 */
static void ACT_modelDrawSub(Actor *x1_actor) {
    void *model;
    void *matrixResource;
    void *move;
    JntMatrix *matrices;
    Actor *parent;
    Actor *root;
    unsigned int flagsNow;
    Matrix4 matrixBuffer;
    AlignedVector4 scaleVector;
    void (*drawHook)(Actor *);
    int lightFlag;
    int i;
    short (*partAlpha)[2];
    unsigned int texMode;
    unsigned int parentFlags;

    if ((x1_actor->flags & 0x1008) != 0) {
        return;
    }
    model = x1_actor->modelResource;
    matrixResource = x1_actor->matrixResource;
    move = x1_actor->move;
    if (model == 0) {
        return;
    }
    if (move != 0 && (x1_actor->flags & 0x2000) != 0) {
        x1_JNT_animSetFlags(x1_actor->animation.slot.flags);
        x1_JNT_setFlags(0x8000);
        x1_JNT_setModel(model, move);
        x1_JNT_setMatrix(x1_actor->jointMatrices);
        x1_JNT_setModelMatrix();
        ACT_applyDeferredShapes(x1_actor);
        x1_actor->flags &= 0xffffdfffu;
        ACT_markUploadedPose(x1_actor, model, move);
        matrices = x1_actor->jointMatrices;
    } else if (move != 0 && ACT_hasUploadedPose(x1_actor, model, move)) {
        x1_JNT_animSetFlags(x1_actor->animation.slot.flags);
        x1_JNT_setFlags(0x8000);
        x1_JNT_setModel(model, move);
        x1_JNT_setMatrix(x1_actor->jointMatrices);
        x1_JNT_applyModelMatrix();
        ACT_applyDeferredShapes(x1_actor);
        matrices = x1_actor->jointMatrices;
    } else {
        matrices = x1_actor->jointMatrices;
    }
    lightFlag = 1;
    x1_MATRIX_convert4(matrixBuffer, matrices->elements);
    drawHook = x1_actor->draw;
    flagsNow = x1_actor->flags;
    parent = x1_actor->parent;
    if ((flagsNow & ACTOR_FLAG_TRANSLUCENT) == 0) {
        /* The original called the hook when its address lay in the program's code. */
        if (drawHook != 0) {
            drawHook(x1_actor);
            flagsNow = x1_actor->flags;
        } else if (parent != 0) {
            parentFlags = parent->flags;
            if ((parentFlags & 0x8000) != 0) {
                x1_nmlModelSetLight(&parent->light.color_modifier_matrix, &parent->light.normal_matrix);
                lightFlag = 0;
                parentFlags = parent->flags;
            }
            drawHook = parent->draw;
            if ((parentFlags & ACTOR_FLAG_TRANSLUCENT) != 0) {
                x1_ACT_setDrawEnv(parent);
            } else {
                if (drawHook != 0) {
                    drawHook(parent);
                }
            }
            flagsNow = x1_actor->flags;
        }
    } else {
        x1_ACT_setDrawEnv(x1_actor);
        flagsNow = x1_actor->flags;
    }
    if ((flagsNow & 0x8000) != 0) {
        x1_xglLightCalcMatrix(&x1_actor->light);
        x1_nmlModelSetLight(&x1_actor->light.color_modifier_matrix, &x1_actor->light.normal_matrix);
    } else if (lightFlag) {
        StudioLight *light = x1_xglStudioGetLight2();
        x1_xglLightCalcMatrix(light);
        x1_nmlModelSetLight(&light->color_modifier_matrix, &light->normal_matrix);
    }
    scaleVector = x1_actor->scale;
    if (parent != 0) {
        scaleVector.x *= parent->scale.x;
        scaleVector.y *= parent->scale.y;
        scaleVector.z *= parent->scale.z;
    }
    x1_nmlModelSetScale(&scaleVector);
    /* Sets the cull bit when the actor is farther from the camera than its cull distance. The bit
     * stays with the actor until the camera jumps. */
    if (((x1_actor->drawEnv.renderLevel & 0x80) != 0) && x1_nmlModelAskNonLinearCamera() != 0) {
        StudioCamera *camera = x1_xglStudioSelectGetActiveCamera(0);
        x1_actor->drawEnv.renderLevel = x1_actor->drawEnv.renderLevel & 0xfffffeff;
        if (x1_actor->drawEnv.cameraCullDistance < x1_xglPointLengthXZ(&x1_actor->globalPosition, &camera->position.vector)) {
            x1_actor->drawEnv.renderLevel = x1_actor->drawEnv.renderLevel | 0x100;
        }
    }
    /* A child model takes the parent's window and render level; a root model sets its shadow texture. */
    if (parent != 0) {
        if (x1_actor->kind == 1 && (parent->drawEnv.flags & 0x80) != 0) {
            x1_nmlModelClear();
            return;
        }
        x1_nmlModelSetParent(parent->modelResource);
        x1_nmlModelSetWindow(parent->windowId);
        x1_nmlModelSetRenderLevel(parent->drawEnv.renderLevel);
        if ((parent->drawEnv.flags & 0x10) != 0) {
            x1_nmlModelSetAxisSymmetry(parent->position.y);
        }
    } else {
        for (i = 0; i < x1_actor->mapShadowPartCount; i = i + 1) {
            x1_nmlModelSetMapShadowParts(x1_actor->mapShadowPartIds[i]);
        }
        texMode = 0;
        switch (x1_actor->shadow_kind) {
        case 5: x1_nmlModelSetTexMap(1, x1_actor->shadowSize, x1_actor->shadowClipScale); break;
        case 10:
            texMode = 0x40000;
            x1_nmlModelSetTexMap(texMode | 1, x1_actor->shadowSize, x1_actor->shadowClipScale);
            break;
        case 6: x1_nmlModelSetTexMap(3, x1_actor->shadowSize, x1_actor->shadowClipScale); break;
        case 7:
            texMode = 0x10000;
            x1_nmlModelSetTexMap(texMode | 1, x1_actor->shadowSize, x1_actor->shadowClipScale);
            break;
        case 8:
            texMode = 0x20000;
            x1_nmlModelSetTexMap(texMode | 1, x1_actor->shadowSize, x1_actor->shadowClipScale);
            break;
        case 9: x1_nmlModelSetTexMap(0x30000, x1_actor->shadowSize, x1_actor->shadowClipScale); break;
        default: break;
        }
        x1_nmlModelSetWindow(x1_actor->windowId);
        x1_nmlModelSetRenderLevel(x1_actor->drawEnv.renderLevel);
        if ((x1_actor->drawEnv.flags & 0x10) != 0) {
            x1_nmlModelSetAxisSymmetry(x1_actor->position.y);
        }
    }
    /* The render services' own shadows: the model casts where the original draws the shadow of
     * the actor at the root of its family (a face, hair or a weapon with its body). */
    root = x1_actor;
    for (i = 0; i < 8 && root->parent != 0; i++) {
        root = root->parent;
    }
    x1_nmlModelSetShadowCaster(root->shadow_kind, root->shadowSize);
    /* Per-model render state, then the draw call. */
    x1_nmlModelSetFaceModel(x1_actor->kind == 1);
    x1_nmlModelSetHumanModel(x1_actor->humanKind);
    x1_nmlModelSetSortOffset(x1_actor->sortOffset);
    x1_nmlModelSetPixelAlpha(x1_actor->drawEnv.pixelAlpha);
    i = 0;
    if (x1_actor->drawEnv.partAlphaCount >= 1) {
        partAlpha = x1_actor->drawEnv.partAlpha;
        do {
            x1_nmlModelSetPartsPixelAlpha((*partAlpha)[1], (*partAlpha)[0]);
            i = i + 1;
            partAlpha++;
        } while (i < x1_actor->drawEnv.partAlphaCount);
    }
    if ((x1_actor->drawEnv.flags & 0x200) != 0) {
        x1_nmlModelSetClip(1);
    }
    if ((x1_actor->drawEnv.flags & 0x40) != 0) {
        x1_nmlModelSetShadowHeight(0.0f);
    }
    /* Draws through the actor's own model when flag 0x4000 is set, else through the shared model entry. */
    X1_KEY_OWNER_ACTOR(x1_actor);
    if ((x1_actor->flags & 0x4000) != 0) {
        x1_MDL_draw(&x1_actor->model[0], &matrixBuffer);
        x1_nmlModelGetGblPosition(&x1_actor->globalPosition);
    } else {
        x1_nmlModelSetTexture(matrixResource);
        x1_nmlModelSetPlace(&matrixBuffer);
        x1_MDL_partsSetVisible(&x1_actor->model[0]);
        x1_nmlModelEntry(model);
        x1_nmlModelGetGblPosition(&x1_actor->globalPosition);
    }
    X1_KEY_OWNER_END();
    (void)move;
    (void)scaleVector;
}

/*
 * Creates the actor's model from its resource. With a move, the actor's joint
 * matrices start after the base and extra joints.
 */
void x1_ACT_setModelWrapper(Actor *x1_actor, int unused) {
    MdlHandle *modelState = x1_actor->model;
    void *resource = x1_actor->modelResource;
    JntHairIdSource *move = x1_actor->move;
    void *matrixResource = x1_actor->matrixResource;
    JntStaticChannel *channels;

    if (resource != 0) {
        if (move == 0) {
            x1_MDL_create(modelState, resource);
            return;
        }
        x1_MDL_create(modelState, resource);
        /* The part table of the skeleton file follows its primary and secondary joints. */
        channels = x1_JNT_getRootElement(move);
        modelState->texture = matrixResource;
        x1_actor->flags |= 0x4000;
        modelState->parts = (MdlPart *)&channels[move->primary_id + move->secondary_id];
    }
}

/*
 * Loads actor's model, matrices and move from resource resourceId, retrying with
 * the low byte cleared. For an id without a sub-id, the actor's face actor is
 * also created.
 */
void x1_ACT_loadResource(Actor *x1_actor, int resourceId) {
    int fileId = resourceId & 0x00ffffff;
    ActorResource *resource = x1_RES_loadFile(-1, 0, fileId, 0);
    void *model;
    void *matrices;
    void *move;
    Actor *face;

    if (0 == resource) {
        if ((fileId & 0x00ff0000) == 0) {
            resource = x1_RES_loadFile(-1, 0, fileId & 0x00ffff00, 0);
        }
    }
    if (0 != resource) {
        model = resource->model;
        matrices = resource->matrices;
        move = resource->move;
    } else {
        model = 0;
        matrices = 0;
        move = 0;
    }
    x1_actor->modelResource = model;
    x1_actor->matrixResource = matrices;
    x1_actor->move = move;
    x1_ACT_allocMatrix(x1_actor, -1);
    x1_ACT_setModelWrapper(x1_actor, 0);
    if (0 == (resourceId & 0x00fff000u)) {
        int kind = x1_actor->inUseId;

        {
            if (0x600 >= (kind & 0x00ffff00)) {
                face = x1_ACT_create(-2, kind + 0x10000);
                /* The original used the result without a test. A full table gives null. */
                if (face == 0) {
                    printf("ACT_loadResource: no free actor for the face of %04x\n", kind);
                } else if (x1_ACT_loadResource(face, kind + 0x10000), face->modelResource != 0) {
                    face->shadow_kind = 0u;
                    face->flags &= ~0x20;
                    x1_ACT_initMotion(face);
                    x1_ACT_setRelation(face, x1_actor, 0x8200u, 1);
                } else {
                    x1_ACT_dispose2(face, 1u);
                }
            }
        }
        x1_ACT_setHumanHand(x1_actor, 0);
        if (0 == move) {
            x1_actor->shadow_kind = 0;
            x1_actor->flags &= ~0x20;
        }
    }
}

/* No-op: reads no argument and changes no state. */
void x1_ACT_initMTNResource(void) {}

/* No-op. */
void x1_ACT_resourceInit(void) {}

/*
 * Resets actor's animation slot and blend state, sets up its joint producer
 * with the default consumers, and adds the eye and head look consumers.
 */
void x1_ACT_initMotion(Actor *x1_actor) {
    static float min[3];
    static float max[3];
    ActorAnimationState *animation = &x1_actor->animation;
    ActorAnimSlot *slot = &animation->slot;
    int enemyIndex;
    Vector4 *cleared = x1_actor->cleared600;
    unsigned short channelMask = 0x1ff;
    int flags = 8;

    slot->currentDataId = ANIM_DATA_ID_NONE;
    slot->nextDataId = ANIM_DATA_ID_NONE;
    slot->flags = flags;
    slot->channelMask = channelMask;
    slot->speed = ANIM_SPEED_DEFAULT;
    animation->blendDuration = ANIM_BLEND_DURATION_DEFAULT;
    animation->blendWork[2] = 0;
    animation->blendWork[0] = 0;
    animation->blendWork[1] = 0;
    animation->blendWork[3] = 0;
    animation->animData = 0;
    QuadwordZero(&cleared[0]);
    QuadwordZero(&cleared[1]);
    x1_actor->attachmentCount = 0;
    x1_JNT_initProducer(&x1_actor->jointProducer);
    x1_JNT_addConsumer(&x1_actor->jointProducer, 0, x1_JNT_computeMatrix, 0);

    do {
        if (x1_actor->modelResource != 0 && strstr(actModelName(x1_actor->modelResource), "_face") != 0) {
            x1_JNT_addConsumer(&x1_actor->jointProducer, 5, x1_LOOK_eyeL_cont, x1_actor);
            x1_JNT_addConsumer(&x1_actor->jointProducer, 8, x1_LOOK_eyeR_cont, x1_actor);
            break;
        }

        enemyIndex = x1_actor->number;
        if (enemyIndex < ENEMY_COUNT) {
            x1_enepc[enemyIndex].look_target.lookat_point = 0;
            x1_enepc[enemyIndex].look_target.control = 0;
            x1_enepc[enemyIndex].look_angles.x = x1_enepc[enemyIndex].look_angles.y = x1_enepc[enemyIndex].look_angles.z = 0.0f;
            x1_enepc[enemyIndex].look_limits.minimum = min;
            x1_enepc[enemyIndex].look_limits.maximum = max;
            min[0] = -0.52359879f;
            min[1] = -1.39626348f;
            min[2] = max[0] = 0.52359879f;
            max[1] = 1.39626348f;
            max[2] = 1.91986215f;
        }
        x1_JNT_addConsumer(&x1_actor->jointProducer, ACT_JOINT_SEBO, x1_LOOK_sebo_cont, x1_actor);
        x1_JNT_addConsumer(&x1_actor->jointProducer, ACT_JOINT_HEAD, x1_LOOK_head_cont, x1_actor);
    } while (0);
}

/*
 * Sets the current motion of actor to motionId. ANIM_MOTION_CLEAR drops the
 * motion and resets the joint matrices instead.
 */
void x1_ACT_setMotion(Actor *x1_actor, int motionId) {
    ActorAnimationState *animation = &x1_actor->animation;
    ActorAnimSlot *slot = &animation->slot;

    if (motionId == ANIM_MOTION_CLEAR) {
        void *move;
        void *model;

        x1_ACT_resetMatrix(x1_actor);
        animation->animPack = 0;
        animation->animData = 0;
        animation->animUserData = 0;
        animation->slot.flags &= 0xdfffeff6;
        animation->slot.speed = ANIM_SPEED_DEFAULT;
        animation->slot.currentDataId = 0;
        animation->slot.frame = 0;
        animation->slot.reverseLimit = 0;
        animation->slot.forwardLimit = 0;
        move = x1_actor->move;
        model = x1_actor->modelResource;
        x1_JNT_setFlags(0x8000);
        x1_JNT_setModel(model, move);
        x1_JNT_setMatrix(x1_actor->jointMatrices);
        x1_JNT_setModelMatrix();
        ACT_markUploadedPose(x1_actor, model, move);
        return;
    }
    if (slot->currentDataId == motionId && (slot->flags & 0x20000000) == 0) {
        return;
    }
    slot->currentDataId = motionId & ANIM_DATA_ID_MASK;
    slot->nextDataId = ANIM_DATA_ID_NONE;
    slot->animQueuedFlags = 0;
    x1_ANM_reset(&animation->clock, x1_actor->animPackTables[(motionId >> 8) & 7]);
    slot->flags = (slot->flags & 0xdffffff6) | 0x10000;
}

/*
 * Starts motion motionId on actor with flags; ANIM_MOTION_CLEAR drops the motion
 * instead. Requesting the current motion only ORs in flags. A new motion is
 * queued as the next one while flag 2 is set in the slot, unless flag 0x20 is
 * set, which starts it at once.
 */
void x1_ACT_setMotion2(Actor *x1_actor, int motionId, unsigned int flags) {
    ActorAnimationState *animation = &x1_actor->animation;
    ActorAnimSlot *slot = &animation->slot;
    unsigned int slotFlags;
    unsigned int bank;

    if (motionId == ANIM_MOTION_CLEAR) {
        void *move;
        void *model;

        x1_ACT_resetMatrix(x1_actor);
        slot->currentDataId = 0u;
        animation->animPack = (void *)0;
        animation->animData = 0u;
        animation->animUserData = 0u;
        slot->flags &= 0xdfffeff6u;
        slot->frame = 0.0f;
        slot->speed = ANIM_SPEED_DEFAULT;
        slot->reverseLimit = 0.0f;
        slot->forwardLimit = 0.0f;
        move = x1_actor->move;
        model = x1_actor->modelResource;
        x1_JNT_setFlags(0x8000u);
        x1_JNT_setModel(model, move);
        x1_JNT_setMatrix(x1_actor->jointMatrices);
        x1_JNT_setModelMatrix();
        ACT_markUploadedPose(x1_actor, model, move);
    } else {
        if (slot->currentDataId != motionId || (flags & 0x20000000) != 0) {
            if (slot->currentDataId == motionId) {
                slotFlags = slot->flags;
            } else {
                slotFlags = slot->flags;
                if (0 == (slotFlags & 0x2)) {
                    flags |= 0x10000;
                } else if (slot->nextDataId == ANIM_DATA_ID_NONE) {
                    void *swapTmp;
                    void *valueTmp;

                    if (0 == (slotFlags & 0x20u)) {
                        slot->nextDataId = motionId;
                        slot->animQueuedFlags = flags;
                        slot->forwardLimit = animation->blendEndFrame;
                        return;
                    }
                    bank = (motionId >> 8) & 7;
                    if (x1_PACK_getEntry(x1_actor->animPackTables[bank], motionId & 0xff) != 0) {
                        swapTmp = x1_actor->jointMatrices;
                        valueTmp = x1_actor->valueRecords;
                        x1_actor->jointMatrices = x1_actor->previousJointMatrices;
                        x1_actor->previousJointMatrices = swapTmp;
                        x1_actor->animation.slot.bufferIndex = (x1_actor->animation.slot.bufferIndex + 1) & 1;
                        swapTmp = x1_actor->staticValueRecords;
                        x1_actor->staticValueRecords = valueTmp;
                        x1_actor->valueRecords = swapTmp;
                        QuadwordCopyMatrix(x1_actor->jointMatrices, x1_actor->previousJointMatrices);
                        ACT_clearUploadedPose(x1_actor);
                    }
                    animation->previousDataId = slot->currentDataId;
                    slot->nextDataId = ANIM_DATA_ID_NONE;
                    slot->currentDataId = motionId & ANIM_DATA_ID_MASK;
                    flags &= 0xdfffffff;
                    slot->flags = (slot->flags & 0xdffffff7) | flags;
                    slot->animQueuedFlags = 0;
                    x1_ANM_reset(&animation->clock, x1_actor->animPackTables[bank]);
                    return;
                }
            }
            animation->previousDataId = slot->currentDataId;
            slot->nextDataId = ANIM_DATA_ID_NONE;
            slot->currentDataId = motionId & ANIM_DATA_ID_MASK;
            flags &= 0xdfffffff;
            slot->flags = (slotFlags & 0xdffffff6) | flags;
            slot->animQueuedFlags = 0;
            bank = (motionId >> 8) & 7;
            x1_ANM_reset(&animation->clock, x1_actor->animPackTables[bank]);
        } else {
            flags &= 0xdfffffff;
            slot->flags |= flags;
        }
    }
}

void *x1_ACT_animGetData(Actor *x1_actor, unsigned int dataId) {
    dataId &= ANIM_DATA_ID_MASK;
    return x1_PACK_getEntry(x1_actor->animPackTables[dataId >> 8], dataId & 0xff);
}

void x1_ACT_animGetCurrent(Actor *x1_actor) {
    ActorAnimSlot *slot = &x1_actor->animation.slot;

    x1_ANM_getEntry(&x1_actor->animation.clock, x1_actor->animPackTables[(slot->currentDataId >> 8) & 7]);
}

/* Loads the animation pack for id from bank into the actor's pack table 0, with a default pack as fallback. */
void x1_ACT_loadMotion(Actor *x1_actor, int id, int bank) {
    unsigned short kind;
    int kindFlags;
    void *pack;

    if ((id & 0x00ff0000) != 0) {
        return;
    }
    id &= 0x00ffffff;
    kindFlags = x1_actor->inUseId & 0xf000;
    kind = x1_actor->inUseId;
    if (kindFlags == 0x5000 || kindFlags == 0x6000) {
        x1_actor->animPackTables[0] = 0;
        x1_ACT_setMotion(x1_actor, 0x8000);
        return;
    }
    bank = bank == 2 ? 1 : bank;
    pack = 0;
    if (x1_GameLoopState.current_event_id <= 0x0fffffff) {
        pack = x1_RES_loadFile(-1, 2, ((unsigned int)bank << 24) + id, 0);
        if (pack == 0) {
            pack = x1_RES_loadFile(-1, 2, 0x01000001, 0);
            kind = x1_actor->inUseId;
        } else {
            kind = x1_actor->inUseId;
        }
    }
    x1_actor->animPackTables[0] = pack;
    if ((kind & 0xf000) != 0x5000 && (kind & 0xf000) != 0x6000) {
        x1_ACT_setMotion(x1_actor, 0x8000);
    }
}

/* Sets pack table slot to motion for target, or for every actor when target is 0. */
void x1_ACT_initExMotion(Actor *target, unsigned int slot, void *motion) {
    int i;

    if (target == 0) {
        for (i = 0; i < ACTOR_COUNT; i++) {
            x1_actor[i].animPackTables[slot] = motion;
        }
        return;
    }

    target->animPackTables[slot] = motion;
}

/* Shows or hides model part; part numbers from 128 up are group parts. */
void x1_ACT_setVisible(Actor *x1_actor, int part, int visible) {
    if ((unsigned int)part >= 128) {
        x1_MDL_setGroupVisible(x1_actor->model, part, visible);
    } else {
        x1_MDL_setVisible(x1_actor->model, part, visible);
    }
}

/*
 * Shows the hand models selected by hand: bits 0-7 pick the right hand and
 * bits 8-15 the left, with 0x80 meaning none. Other hand models are hidden first.
 */
void x1_ACT_setHumanHand(Actor *x1_actor, int hand) {
    int left;
    int right;
    int handNameIndex;
    unsigned int pattern[4];

    if ((x1_actor->flags & 0x4000) != 0) {
        right = hand & HAND_SELECT_MASK;
        left = (hand >> 8) & HAND_SELECT_MASK;
        if (left != right) {
            if (left != HAND_SELECT_NONE) {
                for (handNameIndex = 0; tblHand[handNameIndex] != 0; handNameIndex++) {
                    pattern[HAND_SUFFIX] = HAND_SUFFIX_LEFT;
                    pattern[HAND_NAME_MASK] = HAND_FULL_NAME_MASK;
                    pattern[HAND_SUFFIX_MASK] = HAND_SUFFIX_ONLY_MASK;
                    pattern[HAND_NAME] = tblHand[handNameIndex];
                    x1_MDL_setNameVisible(x1_actor->model, (const int *)pattern, 0);
                }
                pattern[HAND_NAME] = tblHand[left];
                pattern[HAND_SUFFIX] = HAND_SUFFIX_LEFT;
                pattern[HAND_NAME_MASK] = HAND_FULL_NAME_MASK;
                pattern[HAND_SUFFIX_MASK] = HAND_SUFFIX_ONLY_MASK;
                x1_MDL_setNameVisible(x1_actor->model, (const int *)pattern, 1);
            }
            if (right != HAND_SELECT_NONE) {
                for (handNameIndex = 0; tblHand[handNameIndex] != 0; handNameIndex++) {
                    pattern[HAND_SUFFIX] = HAND_SUFFIX_RIGHT;
                    pattern[HAND_NAME_MASK] = HAND_FULL_NAME_MASK;
                    pattern[HAND_SUFFIX_MASK] = HAND_SUFFIX_ONLY_MASK;
                    pattern[HAND_NAME] = tblHand[handNameIndex];
                    x1_MDL_setNameVisible(x1_actor->model, (const int *)pattern, 0);
                }
                pattern[HAND_NAME] = tblHand[right];
                pattern[HAND_SUFFIX] = HAND_SUFFIX_RIGHT;
                pattern[HAND_NAME_MASK] = HAND_FULL_NAME_MASK;
                pattern[HAND_SUFFIX_MASK] = HAND_SUFFIX_ONLY_MASK;
                x1_MDL_setNameVisible(x1_actor->model, (const int *)pattern, 1);
            }
        } else if (left != HAND_SELECT_NONE) {
            for (handNameIndex = 0; tblHand[handNameIndex] != 0; handNameIndex++) {
                pattern[HAND_SUFFIX] = 0;
                pattern[HAND_NAME_MASK] = HAND_FULL_NAME_MASK;
                pattern[HAND_SUFFIX_MASK] = 0;
                pattern[HAND_NAME] = tblHand[handNameIndex];
                x1_MDL_setNameVisible(x1_actor->model, (const int *)pattern, 0);
            }
            pattern[HAND_NAME] = tblHand[left];
            pattern[HAND_SUFFIX] = 0;
            pattern[HAND_NAME_MASK] = HAND_FULL_NAME_MASK;
            pattern[HAND_SUFFIX_MASK] = 0;
            x1_MDL_setNameVisible(x1_actor->model, (const int *)pattern, 1);
        }
    }
}




