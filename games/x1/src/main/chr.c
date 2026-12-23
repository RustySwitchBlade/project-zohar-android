#include "common.h"
#include "debug_break.h"
#include "chr.h"
#include "main/game_loop_state.h"
#include "main/field_step.h"
#include "main/init_vm.h"
#include "main/jni.h"
#include "main/jthread.h"
#include "main/toolkit.h"
#include "quadword.h"
#include "main/find_native_method.h"
#include "res_get_path.h"
#include "jni.h"
#include "x1_script_mem.h"
#include "x1_script_peers.h"

extern void x1_ActStepScriptTransform(const Actor *x1_actor, unsigned int mask);

/* Bind a following target together with the enabled rotation axes. */
#define CHR_SET_FOLLOW_TARGET(rotation_value, target_value, flags_value)                                               \
    do {                                                                                                               \
        (rotation_value)->target = (target_value);                                                                     \
        (rotation_value)->face_flags = (flags_value);                                                                  \
    } while (0)


#define CLEAR_SEQUENCE_STATE_FLAGS(sequence)                                                                           \
    do {                                                                                                               \
        (sequence)->state_flags = 0;                                                                                   \
    } while (0)

#define SET_THREAD_ACTOR_WAIT(thread, x1_actor)                                                                        \
    do {                                                                                                               \
        (thread)->wait_target.object = (x1_actor);                                                                     \
        (thread)->wait_kind = JTHREAD_WAIT_ACTOR;                                                                      \
        (thread)->resume_frames = (thread)->frame_depth;                                                               \
        (thread)->flags |= 4;                                                                                          \
    } while (0)

#define SET_THREAD_WAIT_RESUME(thread)                                                                                 \
    do {                                                                                                               \
        (thread)->resume_frames = (thread)->frame_depth;                                                               \
        (thread)->flags |= 1;                                                                                          \
    } while (0)

/* Name interning and class-field resolution are the two VM operations
 * performed by this native. Its field descriptor is deliberately discarded. */
#define CHR_RESOLVE_PEER_DESCRIPTOR()                                                                                  \
    do {                                                                                                               \
        SceneString *peer_name = x1_loadConstString(x1_chr_peer_string, -1);                                           \
        (void)x1_lookupClassField(x1_classJava_xeno_Chr, peer_name, 0);                                                \
    } while (0)

/* Script rates are per second. The sequences step once per frame. */
#define CHR_FRAMES_PER_SECOND 30.0f

/* ActSequence channel bits (state_flags and channel_mask): one per animated channel. */
enum {
    CHR_CHANNEL_MOVE = 0x1,
    CHR_CHANNEL_ROT_X = 0x2,
    CHR_CHANNEL_ROT_Y = 0x4,
    CHR_CHANNEL_ROT_Z = 0x8,
    CHR_CHANNEL_ROT_ALL = 0xe,
    CHR_CHANNEL_MOTION = 0x10,
    CHR_CHANNEL_SCALE_X = 0x20,
    CHR_CHANNEL_SCALE_Y = 0x40,
    CHR_CHANNEL_SCALE_Z = 0x80,
    CHR_CHANNEL_SCALE_ALL = 0xe0
};

/* Rotation record face_flags: the axes that are being driven. */
enum { CHR_FACE_AXIS_X = 0x1, CHR_FACE_AXIS_Y = 0x2, CHR_FACE_AXIS_Z = 0x4 };

/* Actor.flags bits the natives of this class set and clear. */
enum {
    CHR_ACTOR_BUSY = 0x2,               /* a sequence or script wait is running on the actor */
    CHR_ACTOR_HIDDEN = 0x8,             /* setVisible(false) */
    CHR_ACTOR_COLLISION = 0x40,         /* setCollision(true) */
    CHR_ACTOR_NO_RADAR = 0x80,          /* dispRadar(false) */
    CHR_ACTOR_MOTION_NO_UPDATE = 0x400, /* setMotNoUpdate(1) */
    CHR_ACTOR_POINT_LIGHT = 0x800       /* set by the point light setters, cleared by setFilter */
};

/* Actor.status_flags bits. */
enum {
    CHR_STATUS_EDGE_FALL = 0x8, /* setEdgeFall */
    CHR_STATUS_ELEVATOR = 0x20  /* setElevatorMode */
};

/* Actor.drawEnv.flags bits. */
enum {
    CHR_DRAW_SYMMETRY_Y = 0x10,        /* setSymmetryY */
    CHR_DRAW_POINT_LIGHT = 0x20,       /* point light colours/positions are set */
    CHR_DRAW_MOTION_NO_UPDATE = 0x100, /* setMotNoUpdate(2) */
    CHR_DRAW_CLIP = 0x200,             /* setClip */
    CHR_DRAW_IGNORE_SHAPE = 0x400      /* ignoreShape */
};

/* Actor.look_mode, set by the look_* natives. */
enum { CHR_LOOK_DEFAULT = 1, CHR_LOOK_CAMERA = 2, CHR_LOOK_POINT = 3, CHR_LOOK_CHAR = 4, CHR_LOOK_UNIT = 5 };

/* setFilter selectors with a draw handler. */
enum { CHR_FILTER_GUNO = 2, CHR_FILTER_STEALTH = 3 };

/* setParent: a joint with this bit set names a relation rather than a model joint. */
#define CHR_JOINT_RELATION 0x8000
/* ACT_setArms accessory id of the right-hand weapon. */
#define CHR_ARMS_WEAPON_R 0x108

#define CHR_POINT_LIGHT_COUNT 3
#define CHR_POINT_LIGHT_COUNT_UNSIGNED 3U
#define CHR_MAP_SHADOW_PART_MAX 8
#define CHR_PART_ALPHA_MAX 4
/* Motion numbers with a bit in the top byte are absolute ids. Others are 1-based. */
#define CHR_MOTION_ABSOLUTE_MASK 0xff000000
#define CHR_MOTION_DEFAULT_BLEND 8

/* setPlayer: the player model's fixed resource layout (GameResource[0]) and matrix counts. */
#define CHR_PLAYER_RESOURCE_SIZE 0x12a000
#define CHR_PLAYER_MODEL_OFFSET 0x0
#define CHR_PLAYER_TEXTURE_OFFSET 0x70800
#define CHR_PLAYER_JOINT_OFFSET 0xb1000
#define CHR_PLAYER_SUB_MODEL_OFFSET 0xb4000
#define CHR_PLAYER_SUB_JOINT_OFFSET 0xe6000
#define CHR_PLAYER_MOTION_OFFSET 0xe7000
#define CHR_PLAYER_MATRIX_COUNT 0xaa
#define CHR_PLAYER_SUB_MATRIX_COUNT 0x33
#define CHR_PLAYER_SUB_ID_BASE 0x10000

/* Runtime Java fields occupy one VM value word. The descriptor
 * supplies its byte offset. Its declared Java/native kind selects
 * the integer, floating or reference representation below. No fixed
 * Java-object field positions are assumed. The "peer" field of a Chr holds
 * the peer handle of its actor (x1_script_actor_ref), where the original
 * held the actor's address. */
typedef union ChrFieldValue {
    zref peer;
    float floating;
    u32 bits;
    zref object;
} ChrFieldValue;

_Static_assert(sizeof(ChrFieldValue) == 4, "a field of a script object is one word");

/* system.evt's xeno/Chr.mtnGetRoot descriptor is
 * (ILxeno/util/Vector4f;)V. The receiver and its two explicit arguments
 * occupy consecutive VM words, as the Unit implementation also reads at
 * offsets 0, 4 and 8. The destination is a Java Vector4f object. */
typedef struct ChrMotionRootCall {
    zref object;
    int root_kind;
    zref destination;
} ChrMotionRootCall;

typedef union ChrMoveArgument {
    int integer;
    float floating;
    zref object;
    u8 byte;
} ChrMoveArgument;

struct ChrMoveCall {
    zref object;
    ChrMoveArgument argument[3];
    u8 wait;
};

typedef union {
    int integer;
    float floating;
    zref object;
} ChrRotArgument;

/*
 * Call block of the rate-follow forms Java_xeno_Chr_rot{X,Z}__Ljava_lang_Object_FZ
 * (target object, then rate). CHR_rotX/CHR_rotZ read its target word as a
 * plain record field: a read through ChrRotCall's argument union (alias
 * set 0) is scheduled ahead of the JavaField offset load instead. Their
 * mode selects the record, so they take the call block untyped.
 */
typedef struct ChrRotRateFollowCall {
    zref object;
    zref target; /* +0x04 */
    float rate;         /* +0x08 */
    u8 wait;            /* +0x0c */
} ChrRotRateFollowCall;

struct ChrRotCall {
    zref object;
    ChrRotArgument first;
    ChrRotArgument second;
    u8 wait;
};

typedef union {
    int integer;
    float floating;
    u16 half;
    u8 byte;
} ChrMotionArgument;

struct ChrMotionCall {
    zref object;
    ChrMotionArgument argument[7];
};

typedef struct ChrSavedPartyPrefix {
    unsigned char unmodeled_00[0x100a4];
    u16 player_character_id;
} ChrSavedPartyPrefix;

/* JNI argument slots carry either object references or raw scalar bits. */
typedef union ChrVmArgumentSlot {
    zref object;
    u32 bits;
    float floating;
} ChrVmArgumentSlot;

typedef struct ChrStartCall {
    zref object;
    int mode;
    zref method_name; /* a java.lang.String */
} ChrStartCall;

struct ChrDropShadowEntry {
    union {
        u32 key;
        struct {
            unsigned short mask;
            unsigned short value;
        } fields;
    } match;
    unsigned char *tokens;
};

struct ChrShadowBytesCall {
    zref object;
    zref bytes; /* a byte[] */
};

extern float x1_chrRotXFramesDegToRad;
extern float x1_chrRotXRateDegToRad;
extern float x1_chrRotXStepDegToRad;
extern float x1_chrRotZFramesDegToRad;
extern float x1_chrRotZRateDegToRad;
extern float x1_chrRotZStepDegToRad;

extern const char x1_chrIdKey[];
extern float x1_chrRotYFramesDegToRad;
extern float x1_chrRotYRateDegToRad;
extern float x1_chrRotYStepDegToRad;
extern struct ChrDropShadowEntry x1_DropShadowDefineTable[10];

/*
 * CHR_moveXZ is local to this file. The move trampolines below call it with
 * a mode. Overload -> mode: IFFZ 0, FFFZ 1, I,Object,Z 2, Object,F,Z 3.
 */
static void CHR_moveXZ(int mode, JThread *thread, ChrMoveCall *arguments, u32 *failure_result);

/*
 * CHR_rotX/CHR_rotY/CHR_rotZ are local to this file. The rotation trampolines
 * below call them with a mode. Overload -> mode: FFZ 1, IFZ 0, I,Object,Z 2,
 * Object,F,Z 3 (same as CHR_sclX).
 */
static void CHR_rotX(int mode, JThread *thread, void *call_block, u32 *failure_result);

static void CHR_rotY(int mode, JThread *thread, ChrRotCall *arguments, u32 *failure_result);

static void CHR_rotZ(int mode, JThread *thread, void *call_block, u32 *failure_result);

/*
 * CHR_motion is local to this file. The mtn trampolines below call it with a
 * mode. Overload -> mode: IIIIIFZ 1, IIFZ 0.
 */
static void CHR_motion(int mode, JThread *thread, ChrMotionCall *arguments, u32 *failure_result);

/* The actor functions the natives call, as main/act_2.c defines them. Its headers are not
 * included because chr.h declares setVisible and setArms differently. */
void x1_ACT_setModelWrapper(Actor *x1_actor, int unused);
Actor *x1_ACT_setRelation(Actor *x1_actor, Actor *parent, int relation, int flags);
void x1_ACT_setHumanHand(Actor *x1_actor, int hand);
void x1_ACT_setMotion(Actor *x1_actor, int motionId);
void x1_ACT_initMotion(Actor *x1_actor);
Actor *x1_ACT_setParent(Actor *x1_actor, int type, Actor *parent, int joint, int flags);

extern void x1_ACT_updateSequence(Actor *x1_actor);
extern void x1_ACT_filterGuno(Actor *x1_actor);
extern void x1_ACT_filterStealth(Actor *x1_actor);
extern void x1_SEQ_moveChr(Actor *x1_actor);
extern void x1_SEQ_moveXZ(Actor *x1_actor);
extern void x1_ACT_updateDefault(Actor *x1_actor);
extern void x1_ACT_updatePlayer(Actor *x1_actor);
extern void x1_ACT_updateMPack(Actor *x1_actor);
extern int x1_SCRIPT_methodClearGet(void);

const char x1_chr_algorithm_string[] = "algorithm";

/* The offset that relative moves, turns and scales start from when the Chr's algorithm
 * does not ask for the actor's own values. */
static float chrDefaultOffset[4] = {0.0f, 0.0f, 0.0f, 0.0f};
#define defaultOffset chrDefaultOffset

/*
 * The script object of a reference from an argument slot. Null for a null reference and,
 * after a report, for a bad one. The natives that test the object's class themselves use
 * this one.
 */
static SceneObject chrObject(zref reference) {
    return x1_JNI_objectFromRef(reference, sizeof(ObjectHeader));
}

/*
 * The same with the class checked: the object has to be a xeno.Chr. The original trusted
 * the reference. A native that gets null here does nothing.
 */
static SceneObject chrReceiver(zref reference) {
    return x1_script_instance(reference, x1_classJava_xeno_Chr);
}

/*
 * The actor behind the "peer" field of a Chr object. The field holds the actor's peer
 * handle. Null when the object is null, when its peer field is null (reported, the original
 * followed the null pointer) and when the field holds anything but the handle of an actor
 * (reported by x1_script_actor). A native that gets null does nothing.
 */
static Actor *chrPeer(SceneObject object, const JavaField *peer_field) {
    zref reference;

    if (object == 0 || peer_field == 0) {
        return 0;
    }
    reference = JNI_FIELD_REF(object, peer_field->offset);
    if (reference == 0) {
        x1_script_peer_missing("xeno/Chr");
        return 0;
    }
    return x1_script_actor(reference);
}

/* The bytes of a java.lang.String argument, which the original read out of the string's
 * value record. Null for a null string and, after a report, for a bad one. */
static const char *chrStringBytes(zref string) {
    int length;

    if (string == 0) {
        return 0;
    }
    return x1_JNI_getStringBytes(string, &length);
}

/* The record of a xeno.util.Spline argument. The sequence keeps its address, as the original
 * did. Null after a report when the reference is not a spline. */
static ChrSpline *chrSpline(zref reference) {
    if (x1_script_instance(reference, x1_classJava_xeno_util_Spline) == 0) {
        return 0;
    }
    return x1_script_ref(reference, sizeof(ChrSpline));
}

/* The actor of another Chr that a native received as an Object argument. */
static Actor *chrArgumentPeer(zref reference, const JavaField *peer_field) {
    return chrPeer(chrReceiver(reference), peer_field);
}

/* The bytes of a Java array argument and their count in elements of element_size bytes.
 * Null after a report when the reference or the array's data is bad. */
static void *chrArray(zref reference, unsigned int element_size, int *length) {
    VMArrayHeader *array = x1_script_ref(reference, sizeof(VMArrayHeader));
    void *data;

    *length = 0;
    if (array == 0 || array->length < 0) {
        return 0;
    }
    data = x1_script_ref(array->data, (size_t)array->length * element_size);
    if (data != 0) {
        *length = array->length;
    }
    return data;
}

const char x1_chr_peer_string[] = "peer";

const char x1_chrTranslateXKey[] = "px";

const char x1_chrTranslateYKey[] = "py";

const char x1_chrTranslateZKey[] = "pz";

const char x1_chrRotateXKey[] = "rx";

const char x1_chrRotateYKey[] = "ry";

const char x1_chrRotateZKey[] = "rz";

float x1_chrRotXFramesDegToRad = 3.1415927410125732f;

float x1_chrRotXRateDegToRad = 3.1415927410125732f;

float x1_chrRotXStepDegToRad = 3.1415927410125732f;

float x1_chrRotYFramesDegToRad = 3.1415927410125732f;

float x1_chrRotYRateDegToRad = 3.1415927410125732f;

float x1_chrRotYStepDegToRad = 3.1415927410125732f;

float x1_chrRotZFramesDegToRad = 3.1415927410125732f;

float x1_chrRotZRateDegToRad = 3.1415927410125732f;

float x1_chrRotZStepDegToRad = 3.1415927410125732f;

const char x1_chrIdKey[3] = "id";

/*
 * Makes the actor that the player controls the peer of the object: the second word of the
 * game loop's record, which the original copied into the peer field. The port stores the
 * actor's peer handle.
 */
void x1_Java_xeno_Chr_getPlayer__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    JNI_FIELD_REF(object, peer_field->offset) = x1_script_actor_ref(x1_GameLoopState.controlled_actor);
}

/*
 * Sets up the player and its companion actor when the player model resource
 * is loaded, otherwise reuses the stored peer. The player becomes
 * GameLoopState[1].
 */
void x1_Java_xeno_Chr_setPlayer__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *field;
    Actor *player;
    Actor *created_actor;
    SceneObject object;
    u16 player_id;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    player_id = ((ChrSavedPartyPrefix *)x1_SaveData)->player_character_id;

    if ((x1_GameResource[0].size == CHR_PLAYER_RESOURCE_SIZE) && (x1_GameResource[1].state == 9)) {
        unsigned char *block = x1_GameResource[0].address;

        field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrIdKey, -1), 0);
        *(u32 *)(object + field->offset) = player_id;
        player = x1_getPeer_Chr(object);
        if (player == 0) {
            return;
        }

        /* The files of the player's model lie at fixed places of the first resource block.
         * The original named them by their addresses, 0x01000000 for the block. */
        ACTOR_RESOURCES(player)[0] = block + CHR_PLAYER_MODEL_OFFSET;
        ACTOR_RESOURCES(player)[1] = block + CHR_PLAYER_TEXTURE_OFFSET;
        ACTOR_RESOURCES(player)[2] = block + CHR_PLAYER_JOINT_OFFSET;
        ACTOR_RESOURCES(player)[3] = block + CHR_PLAYER_MOTION_OFFSET;
        x1_ACT_allocMatrix(player, CHR_PLAYER_MATRIX_COUNT);
        x1_ACT_setModelWrapper(player, 0);

        created_actor = x1_ACT_create(-2, player_id + CHR_PLAYER_SUB_ID_BASE);
        ACTOR_RESOURCES(created_actor)[0] = block + CHR_PLAYER_SUB_MODEL_OFFSET;
        ACTOR_RESOURCES(created_actor)[2] = block + CHR_PLAYER_SUB_JOINT_OFFSET;
        ACTOR_RESOURCES(created_actor)[1] = (void *)0;
        x1_ACT_allocMatrix(created_actor, CHR_PLAYER_SUB_MATRIX_COUNT);
        x1_ACT_setModelWrapper(created_actor, 0);
        created_actor->shadow_kind = 0;
        created_actor->flags &= ~0x20;
        x1_ACT_initMotion(created_actor);
        x1_ACT_setRelation(created_actor, player, CHR_JOINT_RELATION | 0x200, 1);
        x1_ACT_setHumanHand(player, 0);
        x1_ACT_setMotion(player, 0x8000);
    } else {
        field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
        player = chrPeer(object, field);
        if (player == 0) {
            return;
        }
    }

    player->update = 0;
    x1_GameLoopState.controlled_actor = player;
}

/*
 * Queues a move of the Chr's actor in X and Z, or toward another Chr, using
 * the argument layout of the given mode. Waits on the thread when wait is set.
 */
static void CHR_moveXZ(int mode, JThread *thread, ChrMoveCall *arguments, u32 *failure_result) {
    JavaField *peer_field;
    JavaField *algorithm_field;
    Actor *peer;
    const float *source;
    ActSequenceEntry *entry;
    SequenceState *sequence;
    MoveTrack *move;
    Actor *chr_peer;
    SceneObject object;
    u8 wait;

    wait = 0;
    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    entry = &x1_actSequence[peer->number];
    sequence = &entry->state;
    move = &entry->move_channel.move;
    sequence->channel_mask = CHR_CHANNEL_MOVE;
    sequence->state_flags |= CHR_CHANNEL_MOVE;

    algorithm_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_algorithm_string, -1), 0);
    if (*(u32 *)(object + algorithm_field->offset) & 1) {
        source = &peer->position.x;
    } else {
        source = defaultOffset;
    }

    switch (mode) {
    case 0:
        move->frames = arguments->argument[0].integer;
        move->target.x = arguments->argument[1].floating + source[0];
        move->target.z = arguments->argument[2].floating + source[2];
        sequence->handler[0] = x1_SEQ_moveXZ;
        wait = arguments->wait;
        break;
    case 1:
        move->frames = -1;
        move->target.x = arguments->argument[0].floating + source[0];
        move->target.z = arguments->argument[1].floating + source[2];
        move->target.w = arguments->argument[2].floating / CHR_FRAMES_PER_SECOND;
        sequence->handler[0] = x1_SEQ_moveXZ;
        wait = arguments->wait;
        break;
    case 2:
        peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
        chr_peer = chrArgumentPeer(arguments->argument[1].object, peer_field);
        if (chr_peer == 0) {
            break;
        }
        move->frames = arguments->argument[0].integer;
        move->target_actor = chr_peer;
        sequence->handler[0] = x1_SEQ_moveChr;
        wait = arguments->argument[2].byte;
        break;
    case 3:
        peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
        chr_peer = chrArgumentPeer(arguments->argument[0].object, peer_field);
        if (chr_peer == 0) {
            break;
        }
        move->frames = -1;
        move->target_actor = chr_peer;
        move->target.w = arguments->argument[1].floating / CHR_FRAMES_PER_SECOND;
        sequence->handler[0] = x1_SEQ_moveChr;
        wait = arguments->argument[2].byte;
        break;
    }

    if (wait == 1) {
        peer->flags |= CHR_ACTOR_BUSY;
        if (thread->kind != wait && (thread->flags & 0x40) == 0) {
            return;
        }
        if ((thread->flags & 0x40) != 0) {
            SET_THREAD_ACTOR_WAIT(thread, peer);
        }
        SET_THREAD_WAIT_RESUME(thread);
    }
}

void x1_Java_xeno_Chr_move__IFFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrMoveCall *arguments = (ChrMoveCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_moveXZ(0, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_move__FFFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrMoveCall *arguments = (ChrMoveCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_moveXZ(1, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_move__ILjava_lang_Object_Z(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrMoveCall *arguments = (ChrMoveCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_moveXZ(2, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_move__Ljava_lang_Object_FZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrMoveCall *arguments = (ChrMoveCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_moveXZ(3, thread, arguments, failure_result);
}

/* Starts a spline move of the Chr's actor over frames. Waits when wait is set. */
void x1_Java_xeno_Chr_move__Lxeno_util_Spline_IZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrSplineCall *arguments = (ChrSplineCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    JavaField *peer_field;
    Actor *peer;
    ActSequenceEntry *entry;
    SequenceState *sequence;
    SplineTrack *track;
    SceneObject object;
    ChrSpline *spline;
    int frames;
    int wait;

    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    entry = &x1_actSequence[peer->number];
    sequence = &entry->state;
    track = &entry->move_channel.spline;
    sequence->channel_mask = CHR_CHANNEL_MOVE;
    sequence->state_flags |= CHR_CHANNEL_MOVE;
    x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_algorithm_string, -1), 0);
    spline = chrSpline(arguments->spline);
    if (spline == 0) {
        return;
    }
    frames = arguments->frames;
    wait = arguments->wait;
    track->flags = frames;
    sequence->handler[0] = x1_SEQ_moveSPL;
    track->spline = spline;
    track->last_frame = spline->last_frame;
    if (wait == 1) {
        peer->flags |= CHR_ACTOR_BUSY;
        if (thread->kind != wait && (thread->flags & 0x40) == 0)
            return;
        if ((thread->flags & 0x40) != 0) {
            thread->wait_target.object = peer;
            thread->wait_kind = JTHREAD_WAIT_ACTOR;
            thread->resume_frames = thread->frame_depth;
            thread->flags |= 4;
        }
        thread->resume_frames = thread->frame_depth;
        thread->flags |= 1;
    }
}

/* Starts a spline rotation of the Chr's actor on all rotation axes. Waits when wait is set. */
void x1_Java_xeno_Chr_rotate__Lxeno_util_Spline_IZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrSplineCall *arguments = (ChrSplineCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    JavaField *peer_field;
    Actor *peer;
    ActSequenceEntry *entry;
    SequenceState *sequence;
    SplineTrack *track;
    SceneObject object;
    ChrSpline *spline;
    int frames;
    int wait;

    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    entry = &x1_actSequence[peer->number];
    sequence = &entry->state;
    track = &entry->rotation_channel.spline;
    sequence->channel_mask = CHR_CHANNEL_ROT_ALL;
    sequence->state_flags |= CHR_CHANNEL_ROT_ALL;
    x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_algorithm_string, -1), 0);
    spline = chrSpline(arguments->spline);
    if (spline == 0) {
        return;
    }
    frames = arguments->frames;
    wait = arguments->wait;
    track->flags = frames;
    sequence->handler[1] = x1_SEQ_rotateSPL;
    track->spline = spline;
    track->last_frame = spline->last_frame;
    if (wait == 1) {
        peer->flags |= CHR_ACTOR_BUSY;
        if (thread->kind != wait && (thread->flags & 0x40) == 0)
            return;
        if ((thread->flags & 0x40) != 0) {
            thread->wait_target.object = peer;
            thread->wait_kind = JTHREAD_WAIT_ACTOR;
            thread->resume_frames = thread->frame_depth;
            thread->flags |= 4;
        }
        thread->resume_frames = thread->frame_depth;
        thread->flags |= 1;
    }
}

/*
 * Sets the X-axis rotation of the Chr's actor for the given mode. Waits on
 * the thread when wait is set.
 */
static void CHR_rotX(int mode, JThread *thread, void *call_block, u32 *failure_result) {
    ChrRotCall *arguments = call_block;
    ChrRotRateFollowCall *rate_follow = call_block;
    JavaField *peer_field;
    JavaField *algorithm_field;
    Actor *peer;
    float *rotation_source;
    SequenceState *sequence;
    ActSequenceEntry *entry;
    RotationTrack *rotation;
    SceneObject object;
    Actor *target_peer;
    u8 wait;

    wait = 0;
    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    algorithm_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_algorithm_string, -1), 0);

    rotation_source = (*(u32 *)(object + algorithm_field->offset) & 1) != 0 ? &peer->rotation.x : defaultOffset;

    entry = &x1_actSequence[peer->number];
    sequence = &entry->state;
    SEQUENCE_ROTATION_HANDLER(sequence) = x1_SEQ_rotate;
    sequence->state_flags |= CHR_CHANNEL_ROT_X;
    rotation = &entry->rotation_channel.rotation;

    switch (mode) {
    case 0:
        rotation->duration[0] = arguments->first.integer;
        rotation->face_flags &= ~CHR_FACE_AXIS_X;
        rotation->goal[0] = ((arguments->second.floating + rotation_source[0]) / 180.0f) * x1_chrRotXFramesDegToRad;
        wait = arguments->wait;
        break;
    case 1:
        rotation->duration[0] = -1;
        rotation->face_flags &= ~CHR_FACE_AXIS_X;
        rotation->goal[0] = ((arguments->first.floating + rotation_source[0]) / 180.0f) * x1_chrRotXRateDegToRad;
        rotation->step[0] = ((arguments->second.floating / 180.0f) * x1_chrRotXRateDegToRad) / CHR_FRAMES_PER_SECOND;
        wait = arguments->wait;
        break;
    case 2: {
        u32 updated_axis_flags;

        /* The original reads the target's actor through the offset of the "algorithm"
         * field, not of "peer". The word there is no peer handle, so the port reports it and
         * leaves the axis as it is. */
        target_peer = chrArgumentPeer(arguments->second.object, algorithm_field);
        if (target_peer == 0) {
            break;
        }
        updated_axis_flags = rotation->face_flags | CHR_FACE_AXIS_X;
        rotation->duration[0] = arguments->first.integer;
        CHR_SET_FOLLOW_TARGET(rotation, target_peer, updated_axis_flags);
        wait = arguments->wait;
        break;
    }
    case 3:
        /* The original reads the target's actor through the offset of the "algorithm"
         * field, not of "peer". The word there is no peer handle, so the port reports it and
         * leaves the axis as it is. */
        target_peer = chrArgumentPeer(rate_follow->target, algorithm_field);
        if (target_peer == 0) {
            break;
        }
        rotation->face_flags |= CHR_FACE_AXIS_X;
        rotation->duration[0] = -1;
        rotation->target = target_peer;
        rotation->step[0] = ((arguments->second.floating / 180.0f) * x1_chrRotXStepDegToRad) / CHR_FRAMES_PER_SECOND;
        wait = arguments->wait;
        break;
    }

    if (wait == 1) {
        peer->flags |= CHR_ACTOR_BUSY;
        if (thread->kind != wait && (thread->flags & 0x40) == 0)
            return;
        if ((thread->flags & 0x40) != 0) {
            thread->wait_target.object = peer;
            thread->wait_kind = JTHREAD_WAIT_ACTOR;
            thread->resume_frames = thread->frame_depth;
            thread->flags |= 4;
        }
        thread->resume_frames = thread->frame_depth;
        thread->flags |= 1;
    }
}

/*
 * Sets the Y-axis rotation of the Chr's actor for the given mode. Waits on
 * the thread when wait is set.
 */
static void CHR_rotY(int mode, JThread *thread, ChrRotCall *arguments, u32 *failure_result) {
    JavaField *peer_field;
    JavaField *algorithm_field;
    Actor *peer;
    float *rotation_source;
    SequenceState *sequence;
    ActSequenceEntry *entry;
    RotationTrack *rotation;
    SceneObject object;
    Actor *target_peer;
    u8 wait;

    wait = 0;
    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    algorithm_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_algorithm_string, -1), 0);

    rotation_source = (*(u32 *)(object + algorithm_field->offset) & 1) != 0 ? &peer->rotation.x : defaultOffset;

    entry = &x1_actSequence[peer->number];
    sequence = &entry->state;
    SEQUENCE_ROTATION_HANDLER(sequence) = x1_SEQ_rotate;
    sequence->state_flags |= CHR_CHANNEL_ROT_Y;
    rotation = &entry->rotation_channel.rotation;

    switch (mode) {
    case 0:
        rotation->duration[1] = arguments->first.integer;
        rotation->face_flags &= ~CHR_FACE_AXIS_Y;
        rotation->goal[1] = ((arguments->second.floating + rotation_source[1]) / 180.0f) * x1_chrRotYFramesDegToRad;
        wait = arguments->wait;
        break;
    case 1:
        rotation->duration[1] = -1;
        rotation->face_flags &= ~CHR_FACE_AXIS_Y;
        rotation->goal[1] = ((arguments->first.floating + rotation_source[1]) / 180.0f) * x1_chrRotYRateDegToRad;
        rotation->step[1] = ((arguments->second.floating / 180.0f) * x1_chrRotYRateDegToRad) / CHR_FRAMES_PER_SECOND;
        wait = arguments->wait;
        break;
    case 2: {
        u32 updated_axis_flags;

        peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
        target_peer = chrArgumentPeer(arguments->second.object, peer_field);
        if (target_peer == 0) {
            break;
        }
        updated_axis_flags = rotation->face_flags | CHR_FACE_AXIS_Y;
        rotation->duration[1] = arguments->first.integer;
        CHR_SET_FOLLOW_TARGET(rotation, target_peer, updated_axis_flags);
        wait = arguments->wait;
        break;
    }
    case 3:
        peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
        target_peer = chrArgumentPeer(arguments->first.object, peer_field);
        if (target_peer == 0) {
            break;
        }
        rotation->duration[1] = -1;
        rotation->face_flags |= CHR_FACE_AXIS_Y;
        rotation->target = target_peer;
        rotation->step[1] = ((arguments->second.floating / 180.0f) * x1_chrRotYStepDegToRad) / CHR_FRAMES_PER_SECOND;
        wait = arguments->wait;
        break;
    }

    if (wait == 1) {
        peer->flags |= CHR_ACTOR_BUSY;
        if (thread->kind != wait && (thread->flags & 0x40) == 0)
            return;
        if ((thread->flags & 0x40) != 0) {
            thread->wait_target.object = peer;
            thread->wait_kind = JTHREAD_WAIT_ACTOR;
            thread->resume_frames = thread->frame_depth;
            thread->flags |= 4;
        }
        thread->resume_frames = thread->frame_depth;
        thread->flags |= 1;
    }
}

/*
 * Sets the Z-axis rotation of the Chr's actor for the given mode. Waits on
 * the thread when wait is set.
 */
static void CHR_rotZ(int mode, JThread *thread, void *call_block, u32 *failure_result) {
    ChrRotCall *arguments = call_block;
    ChrRotRateFollowCall *rate_follow = call_block;
    JavaField *peer_field;
    JavaField *algorithm_field;
    Actor *peer;
    float *rotation_source;
    SequenceState *sequence;
    ActSequenceEntry *entry;
    RotationTrack *rotation;
    SceneObject object;
    Actor *target_peer;
    u8 wait;

    wait = 0;
    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    algorithm_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_algorithm_string, -1), 0);

    rotation_source = (*(u32 *)(object + algorithm_field->offset) & 1) != 0 ? &peer->rotation.x : defaultOffset;

    entry = &x1_actSequence[peer->number];
    sequence = &entry->state;
    SEQUENCE_ROTATION_HANDLER(sequence) = x1_SEQ_rotate;
    sequence->state_flags |= CHR_CHANNEL_ROT_Z;
    rotation = &entry->rotation_channel.rotation;

    switch (mode) {
    case 0:
        rotation->duration[2] = arguments->first.integer;
        rotation->face_flags &= ~CHR_FACE_AXIS_Z;
        rotation->goal[2] = ((arguments->second.floating + rotation_source[2]) / 180.0f) * x1_chrRotZFramesDegToRad;
        wait = arguments->wait;
        break;
    case 1:
        rotation->duration[2] = -1;
        rotation->face_flags &= ~CHR_FACE_AXIS_Z;
        rotation->goal[2] = ((arguments->first.floating + rotation_source[2]) / 180.0f) * x1_chrRotZRateDegToRad;
        rotation->step[2] = ((arguments->second.floating / 180.0f) * x1_chrRotZRateDegToRad) / CHR_FRAMES_PER_SECOND;
        wait = arguments->wait;
        break;
    case 2: {
        u32 updated_axis_flags;

        /* The original reads the target's actor through the offset of the "algorithm"
         * field, not of "peer". The word there is no peer handle, so the port reports it and
         * leaves the axis as it is. */
        target_peer = chrArgumentPeer(arguments->second.object, algorithm_field);
        if (target_peer == 0) {
            break;
        }
        updated_axis_flags = rotation->face_flags | CHR_FACE_AXIS_Z;
        rotation->duration[2] = arguments->first.integer;
        CHR_SET_FOLLOW_TARGET(rotation, target_peer, updated_axis_flags);
        wait = arguments->wait;
        break;
    }
    case 3:
        /* The original reads the target's actor through the offset of the "algorithm"
         * field, not of "peer". The word there is no peer handle, so the port reports it and
         * leaves the axis as it is. */
        target_peer = chrArgumentPeer(rate_follow->target, algorithm_field);
        if (target_peer == 0) {
            break;
        }
        rotation->face_flags |= 2;
        rotation->duration[2] = -1;
        rotation->target = target_peer;
        rotation->step[2] = ((arguments->second.floating / 180.0f) * x1_chrRotZStepDegToRad) / CHR_FRAMES_PER_SECOND;
        wait = arguments->wait;
        break;
    }

    if (wait == 1) {
        peer->flags |= CHR_ACTOR_BUSY;
        if (thread->kind != wait && (thread->flags & 0x40) == 0)
            return;
        if ((thread->flags & 0x40) != 0) {
            thread->wait_target.object = peer;
            thread->wait_kind = JTHREAD_WAIT_ACTOR;
            thread->resume_frames = thread->frame_depth;
            thread->flags |= 4;
        }
        thread->resume_frames = thread->frame_depth;
        thread->flags |= 1;
    }
}

void x1_Java_xeno_Chr_rotX__FFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrRotCall *arguments = (ChrRotCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_rotX(1, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_rotX__IFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrRotCall *arguments = (ChrRotCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_rotX(0, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_rotX__ILjava_lang_Object_Z(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrRotCall *arguments = (ChrRotCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_rotX(2, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_rotX__Ljava_lang_Object_FZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrRotRateFollowCall *arguments = (ChrRotRateFollowCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_rotX(3, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_rotY__FFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrRotCall *arguments = (ChrRotCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_rotY(1, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_rotY__IFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrRotCall *arguments = (ChrRotCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_rotY(0, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_rotY__ILjava_lang_Object_Z(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrRotCall *arguments = (ChrRotCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_rotY(2, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_rotY__Ljava_lang_Object_FZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrRotCall *arguments = (ChrRotCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_rotY(3, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_rotZ__FFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrRotCall *arguments = (ChrRotCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_rotZ(1, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_rotZ__IFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrRotCall *arguments = (ChrRotCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_rotZ(0, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_rotZ__ILjava_lang_Object_Z(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrRotCall *arguments = (ChrRotCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_rotZ(2, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_rotZ__Ljava_lang_Object_FZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrRotRateFollowCall *arguments = (ChrRotRateFollowCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_rotZ(3, thread, arguments, failure_result);
}

/*
 * Selects the actor's update handler for the start mode. Mode 1 also binds
 * the named script method to the Chr's thread.
 */
void x1_Java_xeno_Chr_start__ILjava_lang_Object_(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrStartCall *arguments = (ChrStartCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    int mode;
    SceneObject object;
    JavaField *peer_field;
    Actor *peer;
    SequenceState *state;

    (void)thread;
    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    state = &x1_actSequence[peer->number].state;
    mode = arguments->mode;
    state->cleared_on_init = mode;
    switch (mode) {
    case 0: peer->update = x1_ACT_updateDefault; break;
    case 4:
        state->cleared_on_init = 4;
        peer->update = x1_ACT_updateSequence;
        state->state_flags = 0;
        return;
    /* Mode 1 runs a script method on the Chr's thread. */
    case 1: {
        JavaClass *scene_class;
        const char *method_name;
        int method_name_length;
        JavaMethod *method;
        JThread *chr_thread;

        scene_class = x1_JNI_getObjectClass(object);
        method_name = x1_JNI_getStringBytes(arguments->method_name, &method_name_length);
        /* The original followed a null or a bad string. */
        if (scene_class == 0 || method_name == 0) {
            return;
        }
        CLEAR_SEQUENCE_STATE_FLAGS(state);
        if (x1_SCRIPT_methodClearGet() != 0) {
            state->handler[0] = 0;
            state->handler[1] = 0;
            peer->flags &= ~CHR_ACTOR_BUSY;
            state->handler[2] = 0;
            state->flags = 0;
            state->handler[3] = 0;
        }
        method = x1_findMethod(scene_class, x1_loadConstString(method_name, method_name_length), x1_TYPE_Void);
        state->cleared_on_init_run[0] = method;
        chr_thread = x1_JTHREAD_get(object);
        if (chr_thread != 0) {
            chr_thread->method = method;
            chr_thread->reset = x1_JTHREAD_defaultChr;
            x1_JNI_initThread(chr_thread);
            chr_thread->flags |= 0x10;
        }
        state->cleared_on_init = 1;
        peer->update = x1_ACT_updateSequence;
        state->handler[1] = 0;
        state->handler[2] = 0;
        state->handler[3] = 0;
        state->handler[0] = 0;
        return;
    }
    case 2:
        state->cleared_on_init = 2;
        peer->update = x1_ACT_updatePlayer;
        break;
    case 3: break;
    case 5:
        state->state_flags = 0;
        state->flags = 0;
        peer->update = x1_ACT_updateMPack;
        break;
    }
}

/*
 * Stops the Chr: clears the 0x10 flag of its thread and copies the actor's
 * position and rotation into the translate and rotate fields.
 */
void x1_Java_xeno_Chr_stop__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrObjectCall *arguments = (ChrObjectCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    JavaField *field;
    Actor *peer;
    JThread *chr_thread;
    SceneObject object;

    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, field);
    if (peer == 0) {
        return;
    }
    chr_thread = x1_JTHREAD_get(object);
    if (chr_thread != 0) {
        chr_thread->flags &= ~0x10;
    }
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrTranslateXKey, -1), 0);
    *(float *)(object + field->offset) = peer->position.x;
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrTranslateYKey, -1), 0);
    *(float *)(object + field->offset) = peer->position.y;
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrTranslateZKey, -1), 0);
    *(float *)(object + field->offset) = peer->position.z;
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrRotateXKey, -1), 0);
    *(float *)(object + field->offset) = peer->rotation.x;
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrRotateYKey, -1), 0);
    *(float *)(object + field->offset) = peer->rotation.y;
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrRotateZKey, -1), 0);
    *(float *)(object + field->offset) = peer->rotation.z;
}

/*
 * Queues a motion on the Chr's actor. Mode 0 passes the motion, flags, speed
 * and wait. Mode 1 also passes the loop range and blend. Waits on the thread
 * when wait is set.
 */
static void CHR_motion(int mode, JThread *thread, ChrMotionCall *arguments, u32 *failure_result) {
    JavaField *peer_field;
    Actor *peer;
    ActSequenceEntry *entry;
    SequenceState *sequence;
    MotionTrack *track;
    SceneObject object;
    int wait;
    int number;

    wait = 0;
    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    entry = &x1_actSequence[peer->number];
    sequence = &entry->state;
    sequence->handler[2] = x1_SEQ_motion;
    sequence->state_flags |= CHR_CHANNEL_MOTION;
    track = &entry->motion;

    switch (mode) {
    case 0:
        number = arguments->argument[0].integer;
        if (number & CHR_MOTION_ABSOLUTE_MASK)
            track->motion = number;
        else
            track->motion = number - 1;
        track->flags = arguments->argument[1].integer;
        track->speed = arguments->argument[2].floating;
        wait = arguments->argument[3].byte;
        track->loop_start = -1;
        track->loop_end = -1;
        track->blend = CHR_MOTION_DEFAULT_BLEND;
        break;
    case 1:
        number = arguments->argument[0].integer;
        if (number & CHR_MOTION_ABSOLUTE_MASK)
            track->motion = number;
        else
            track->motion = number - 1;
        track->loop_start = arguments->argument[1].half;
        track->loop_end = arguments->argument[2].half;
        track->blend = arguments->argument[3].byte;
        track->flags = arguments->argument[4].integer;
        track->speed = arguments->argument[5].floating;
        wait = arguments->argument[6].byte;
        break;
    }

    if (wait == 1) {
        peer->flags |= CHR_ACTOR_BUSY;
        if (thread->kind != wait && (thread->flags & 0x40) == 0)
            return;
        if ((thread->flags & 0x40) != 0) {
            thread->wait_target.object = peer;
            thread->wait_kind = JTHREAD_WAIT_ACTOR;
            thread->resume_frames = thread->frame_depth;
            thread->flags |= 4;
        }
        thread->resume_frames = thread->frame_depth;
        thread->flags |= 1;
    }
}

void x1_Java_xeno_Chr_mtn__IIIIIFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrMotionCall *arguments = (ChrMotionCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_motion(1, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_mtn__IIFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrMotionCall *arguments = (ChrMotionCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_motion(0, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_signal__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrSignalCall *arguments = (ChrSignalCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->signal = arguments->value;
}

void x1_Java_xeno_Chr_getSignal__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrObjectCall *arguments = (ChrObjectCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    *failure_result = peer->signal;
}

void x1_Java_xeno_Chr_setRotate__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrObjectCall *arguments = (ChrObjectCall *)x1_slots;
    JavaField *field;
    Actor *peer;
    Vector4 *rotation;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, field);
    if (peer == 0) {
        return;
    }
    rotation = &peer->rotation;

    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrRotateXKey, -1), 0);
    rotation->x = *(float *)(object + field->offset) / 180.0f * 3.1415927f;
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrRotateYKey, -1), 0);
    rotation->y = *(float *)(object + field->offset) / 180.0f * 3.1415927f;
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrRotateZKey, -1), 0);
    rotation->z = *(float *)(object + field->offset) / 180.0f * 3.1415927f;
    x1_ActStepScriptTransform(peer, 0x38u);
}

/*
 * Copies the Chr's translate fields into the actor's position and sets status
 * bit 0x1000.
 */
void x1_Java_xeno_Chr_setTranslate__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrObjectCall *arguments = (ChrObjectCall *)x1_slots;
    JavaField *field;
    Actor *peer;
    Vector4 *position;
    SceneObject object;
    float z;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, field);
    if (peer == 0) {
        return;
    }
    position = &peer->position;

    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrTranslateXKey, -1), 0);
    position->x = *(float *)(object + field->offset);
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrTranslateYKey, -1), 0);
    position->y = *(float *)(object + field->offset);
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrTranslateZKey, -1), 0);
    z = *(float *)(object + field->offset);

    peer->status_flags |= 0x1000;
    position->z = z;
    peer->translate_y = position->y;
    if (peer->moved_hair_mode & 1) {
        peer->moved_hair_mode = 2;
    }
    x1_ActStepScriptTransform(peer, 0x07u);
}

void x1_Java_xeno_Chr_getRotate__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    JavaField *field;
    Actor *peer;
    Vector4 *rotation;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, field);
    if (peer == 0) {
        return;
    }
    rotation = &peer->rotation;

    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrRotateXKey, -1), 0);
    *(float *)(object + field->offset) = rotation->x / 3.1415927f * 180.0f;
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrRotateYKey, -1), 0);
    *(float *)(object + field->offset) = rotation->y / 3.1415927f * 180.0f;
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrRotateZKey, -1), 0);
    *(float *)(object + field->offset) = rotation->z / 3.1415927f * 180.0f;
}

void x1_Java_xeno_Chr_getTranslate__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    JavaField *field;
    Actor *peer;
    Vector4 *position;
    SceneObject object;

    /* Each Java field has a runtime class offset, rather than a fixed C member. */
    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, field);
    if (peer == 0) {
        return;
    }
    position = &peer->position;

    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrTranslateXKey, -1), 0);
    *(float *)(object + field->offset) = position->x;
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrTranslateYKey, -1), 0);
    *(float *)(object + field->offset) = position->y;
    field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chrTranslateZKey, -1), 0);
    *(float *)(object + field->offset) = position->z;
}

void x1_Java_xeno_Chr_setVisible__Z(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrBoolCall *arguments = (ChrBoolCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    if (arguments->flag != 0) {
        peer->flags &= ~CHR_ACTOR_HIDDEN;
    } else {
        peer->flags |= CHR_ACTOR_HIDDEN;
    }
}

void x1_Java_xeno_Chr_setVisible__IZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrVisibleCall *arguments = (ChrVisibleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    x1_ACT_setVisible(peer, arguments->part, arguments->visible);
}

void x1_Java_xeno_Chr_setCollision__Z(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrBoolCall *arguments = (ChrBoolCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    if (arguments->flag != 0) {
        peer->flags |= CHR_ACTOR_COLLISION;
    } else {
        peer->flags &= ~CHR_ACTOR_COLLISION;
    }
}

void x1_Java_xeno_Chr_setHand__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    x1_ACT_setHand(peer, arguments->first.integer);
}

/* Copies count bytes from src to dst. */
static void copyArgs(u8 *dst, u8 *src, int count) {
    u8 byte;

    if (count > 0) {
        count--;
        if (count >= 0) {
            do {
                byte = *src;
                src++;
                count--;
                *dst = byte;
                dst++;
            } while (count >= 0);
        }
    }
}

/*
 * Copies size bytes of value into the actor's argument area at offset. Sizes
 * outside 1 to 4 write nothing.
 */
void x1_Java_xeno_Chr_setArgs__III(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrArgsWordCall *arguments = (ChrArgsWordCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    int value;
    SceneObject object;
    int offset;
    int size;

    value = arguments->value;
    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    offset = arguments->offset;
    size = arguments->size;
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    if ((unsigned int)(size - 1) < 4U) {
        copyArgs((u8 *)&peer->args + offset, (u8 *)&value, size);
    }
}

/*
 * Reads size bytes (1 to 4) from the actor's argument area at offset into
 * *result. Other sizes leave *result unchanged.
 */
void x1_Java_xeno_Chr_getArgs__II(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrArgsReadCall *arguments = (ChrArgsReadCall *)x1_slots;
    int *result = (int *)x1_slotResult;
    JavaField *peer_field;
    Actor *peer;
    int value;
    SceneObject object;
    int offset;
    int size;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    offset = arguments->offset;
    size = arguments->size;
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    if ((unsigned int)(size - 1) < 4U) {
        copyArgs((u8 *)&value, (u8 *)&peer->args + offset, size);
        *result = value;
    }
}

/*
 * Stores the source call's second and first integers as two words at offset
 * in the actor's argument area.
 */
void x1_Java_xeno_Chr_setArgs__ILjava_lang_Object_I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrArgsObjectCall *arguments = (ChrArgsObjectCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    const ChrScaleCall *source;
    int offset;
    SceneObject object;
    int second;
    int first;

    /* The source object is read like a call block: its two words behind the class word. */
    source = x1_JNI_objectFromRef(arguments->source, offsetof(ChrScaleCall, wait));
    if (source == 0) {
        return;
    }
    offset = arguments->offset;
    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    second = source->second.integer;
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    first = source->first.integer;
    ((int *)((u8 *)&peer->args + offset))[0] = second;
    ((int *)((u8 *)&peer->args + offset))[1] = first;
}

void x1_Java_xeno_Chr_getSerial__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    unsigned int *result = (unsigned int *)x1_slotResult;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    result[0] = peer->number;
}

void x1_Java_xeno_Chr_getState__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrObjectCall *arguments = (ChrObjectCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    JavaField *peer_field;
    Actor *peer;
    unsigned char slot;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    slot = peer->number;
    *failure_result = x1_actSequence[slot].state.state_flags;
}

/* Resolves the peer field descriptor and discards it. No motion root is written. */
void x1_Java_xeno_Chr_mtnGetRoot__ILxeno_util_Vector4f_(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrMotionRootCall *arguments = (ChrMotionRootCall *)x1_slots;
    ChrResultValue *result = (ChrResultValue *)x1_slotResult;
    CHR_RESOLVE_PEER_DESCRIPTOR();
}

void x1_Java_xeno_Chr_setScale__FFF(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrVector3Call *arguments = (ChrVector3Call *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->scale.x = arguments->x;
    peer->scale.y = arguments->y;
    peer->scale.z = arguments->z;
    x1_ActStepScriptTransform(peer, 0x1c0u);
}

void x1_Java_xeno_Chr_getScale__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrObjectCall *arguments = (ChrObjectCall *)x1_slots;
    ChrResultValue *result = (ChrResultValue *)x1_slotResult;
    static void *scale_record;
    ChrScaleVector *scale;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    /* The original kept one static vector for every call. Bytecode reads its fields, so the
     * port keeps the one vector in the range of script references. */
    scale = x1_script_shared_record(&scale_record, sizeof(ChrScaleVector), "x1 Chr.getScale vector");
    if (scale == 0) {
        result->reference = 0;
        return;
    }
    scale->x = peer->scale.x;
    scale->y = peer->scale.y;
    scale->z = peer->scale.z;
    scale->w = peer->scale.w;
    result->reference = x1_JNI_bindRecord(scale, x1_classJava_xeno_util_Vector4f);
}

/* Starts a spline scale of the Chr's actor on all scale axes. Waits when wait is set. */
void x1_Java_xeno_Chr_scale__Lxeno_util_Spline_IZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrSplineCall *arguments = (ChrSplineCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    JavaField *peer_field;
    Actor *peer;
    ActSequenceEntry *entry;
    SequenceState *sequence;
    SplineTrack *track;
    SceneObject object;
    ChrSpline *spline;
    int wait;

    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    entry = &x1_actSequence[peer->number];
    sequence = &entry->state;
    track = &entry->scale_channel.spline;
    sequence->channel_mask = CHR_CHANNEL_SCALE_ALL;
    sequence->state_flags |= CHR_CHANNEL_SCALE_ALL;
    x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_algorithm_string, -1), 0);
    spline = chrSpline(arguments->spline);
    if (spline == 0) {
        return;
    }
    wait = arguments->wait;
    sequence->handler[3] = x1_SEQ_scaleSPL;
    track->spline = spline;
    track->last_frame = spline->last_frame;
    if (wait == 1) {
        peer->flags |= CHR_ACTOR_BUSY;
        if (thread->kind != wait && (thread->flags & 0x40) == 0)
            return;
        if ((thread->flags & 0x40) != 0) {
            thread->wait_target.object = peer;
            thread->wait_kind = JTHREAD_WAIT_ACTOR;
            thread->resume_frames = thread->frame_depth;
            thread->flags |= 4;
        }
        thread->resume_frames = thread->frame_depth;
        thread->flags |= 1;
    }
}

/*
 * Sets the X scale of the Chr's actor for the given mode. The goal is offset
 * by the actor's current scale when the algorithm flag bit is set. Waits on
 * the thread when wait is set.
 */
static void CHR_sclX(int mode, JThread *thread, ChrScaleCall *arguments, u32 *failure_result) {
    JavaField *peer_field;
    JavaField *algorithm_field;
    Actor *peer;
    float *scale_source;
    SequenceState *sequence;
    ActSequenceEntry *entry;
    ScaleTrack *scale;
    SceneObject object;
    int wait;

    wait = 0;
    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    /*
     * `peer` and `algorithm` are fields of the Java class xeno.Chr, so their
     * position inside the object is the offset the JVM hands back at run time
     * and not a layout this file can name.
     */
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    algorithm_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_algorithm_string, -1), 0);

    scale_source = &peer->scale.x;
    if ((*(u32 *)(object + algorithm_field->offset) & 1) == 0)
        scale_source = defaultOffset;

    entry = &x1_actSequence[peer->number];
    sequence = &entry->state;
    SEQUENCE_SCALE_HANDLER(sequence) = x1_SEQ_scale;
    sequence->state_flags |= CHR_CHANNEL_SCALE_X;
    scale = &entry->scale_channel.scale;

    /* Mode 0 runs for a frame count. Mode 1 scales at a rate per second. */
    switch (mode) {
    case 0:
        scale->duration[0] = arguments->first.integer;
        scale->goal[0] = arguments->second.floating + scale_source[0];
        wait = arguments->wait;
        break;
    case 1:
        scale->duration[0] = -1;
        scale->goal[0] = arguments->first.floating + scale_source[0];
        scale->step[0] = arguments->second.floating / CHR_FRAMES_PER_SECOND;
        wait = arguments->wait;
        break;
    }

    if (wait == 1) {
        peer->flags |= CHR_ACTOR_BUSY;
        /*
         * `wait` is 1 here, and kind 1 is the thread getPeer_Chr creates for a
         * character: a blocking sclX only suspends the character's own thread,
         * or a thread carrying flag 0x40.
         */
        if (thread->kind != wait && (thread->flags & 0x40) == 0)
            return;
        if ((thread->flags & 0x40) != 0) {
            thread->wait_target.object = peer;
            thread->wait_kind = JTHREAD_WAIT_ACTOR;
            thread->resume_frames = thread->frame_depth;
            thread->flags |= 4;
        }
        thread->resume_frames = thread->frame_depth;
        thread->flags |= 1;
    }
}

void x1_Java_xeno_Chr_sclX__FFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_sclX(1, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_sclX__IFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_sclX(0, thread, arguments, failure_result);
}

static void CHR_sclY(int mode, JThread *thread, ChrScaleCall *arguments, u32 *failure_result) {
    JavaField *peer_field;
    JavaField *algorithm_field;
    Actor *peer;
    float *scale_source;
    SequenceState *sequence;
    ActSequenceEntry *entry;
    ScaleTrack *scale;
    SceneObject object;
    int wait;

    wait = 0;
    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    /*
     * `peer` and `algorithm` are fields of the Java class xeno.Chr, so their
     * position inside the object is the offset the JVM hands back at run time
     * and not a layout this file can name.
     */
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    algorithm_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_algorithm_string, -1), 0);

    scale_source = &peer->scale.x;
    if ((*(u32 *)(object + algorithm_field->offset) & 1) == 0)
        scale_source = defaultOffset;

    entry = &x1_actSequence[peer->number];
    sequence = &entry->state;
    SEQUENCE_SCALE_HANDLER(sequence) = x1_SEQ_scale;
    sequence->state_flags |= CHR_CHANNEL_SCALE_Y;
    scale = &entry->scale_channel.scale;

    switch (mode) {
    case 0:
        scale->duration[1] = arguments->first.integer;
        scale->goal[1] = arguments->second.floating + scale_source[1];
        wait = arguments->wait;
        break;
    case 1:
        scale->duration[1] = -1;
        scale->goal[1] = arguments->first.floating + scale_source[1];
        scale->step[1] = arguments->second.floating / CHR_FRAMES_PER_SECOND;
        wait = arguments->wait;
        break;
    }

    if (wait == 1) {
        peer->flags |= CHR_ACTOR_BUSY;
        /*
         * `wait` is 1 here, and kind 1 is the thread getPeer_Chr creates for a
         * character: a blocking sclY only suspends the character's own thread,
         * or a thread carrying flag 0x40.
         */
        if (thread->kind != wait && (thread->flags & 0x40) == 0)
            return;
        if ((thread->flags & 0x40) != 0) {
            thread->wait_target.object = peer;
            thread->wait_kind = JTHREAD_WAIT_ACTOR;
            thread->resume_frames = thread->frame_depth;
            thread->flags |= 4;
        }
        thread->resume_frames = thread->frame_depth;
        thread->flags |= 1;
    }
}

void x1_Java_xeno_Chr_sclY__FFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_sclY(1, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_sclY__IFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_sclY(0, thread, arguments, failure_result);
}

static void CHR_sclZ(int mode, JThread *thread, ChrScaleCall *arguments, u32 *failure_result) {
    JavaField *peer_field;
    JavaField *algorithm_field;
    Actor *peer;
    float *scale_source;
    SequenceState *sequence;
    ActSequenceEntry *entry;
    ScaleTrack *scale;
    SceneObject object;
    int wait;

    wait = 0;
    object = chrObject(arguments->object);
    if (x1_JNI_isInstanceOf(object, x1_classJava_xeno_Chr) == 0) {
        *failure_result = 0;
        return;
    }

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    /*
     * `peer` and `algorithm` are fields of the Java class xeno.Chr, so their
     * position inside the object is the offset the JVM hands back at run time
     * and not a layout this file can name.
     */
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    algorithm_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_algorithm_string, -1), 0);

    scale_source = &peer->scale.x;
    if ((*(u32 *)(object + algorithm_field->offset) & 1) == 0)
        scale_source = defaultOffset;

    entry = &x1_actSequence[peer->number];
    sequence = &entry->state;
    SEQUENCE_SCALE_HANDLER(sequence) = x1_SEQ_scale;
    sequence->state_flags |= CHR_CHANNEL_SCALE_Z;
    scale = &entry->scale_channel.scale;

    switch (mode) {
    case 0:
        scale->duration[2] = arguments->first.integer;
        scale->goal[2] = arguments->second.floating + scale_source[2];
        wait = arguments->wait;
        break;
    case 1:
        scale->duration[2] = -1;
        scale->goal[2] = arguments->first.floating + scale_source[2];
        scale->step[2] = arguments->second.floating / CHR_FRAMES_PER_SECOND;
        wait = arguments->wait;
        break;
    }

    if (wait == 1) {
        peer->flags |= CHR_ACTOR_BUSY;
        /*
         * `wait` is 1 here, and kind 1 is the thread getPeer_Chr creates for a
         * character: a blocking sclZ only suspends the character's own thread,
         * or a thread carrying flag 0x40.
         */
        if (thread->kind != wait && (thread->flags & 0x40) == 0)
            return;
        if ((thread->flags & 0x40) != 0) {
            thread->wait_target.object = peer;
            thread->wait_kind = JTHREAD_WAIT_ACTOR;
            thread->resume_frames = thread->frame_depth;
            thread->flags |= 4;
        }
        thread->resume_frames = thread->frame_depth;
        thread->flags |= 1;
    }
}

void x1_Java_xeno_Chr_sclZ__FFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_sclZ(1, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_sclZ__IFZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    CHR_sclZ(1, thread, arguments, failure_result);
}

void x1_Java_xeno_Chr_rotCNS__ILjava_lang_Object_(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {}

void x1_Java_xeno_Chr_rotCNS__IFFF(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    JavaField *peer_field;
    Actor *peer;

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(chrReceiver(arguments->object), peer_field);
    if (peer == 0) {
        return;
    }
}

void x1_Java_xeno_Chr_setRotCNSParam__IFFFFF(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    JavaField *peer_field;
    Actor *peer;

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(chrReceiver(arguments->object), peer_field);
    if (peer == 0) {
        return;
    }
}

void x1_Java_xeno_Chr_relax__II(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    u32 *failure_result = (u32 *)x1_slotResult;
    JavaField *peer_field;
    Actor *peer;

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(chrReceiver(arguments->object), peer_field);
    if (peer == 0) {
        return;
    }
}

void x1_Java_xeno_Chr_getFlags__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    unsigned int *result = (unsigned int *)x1_slotResult;
    JavaField *peer_field;
    Actor *peer;

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(chrReceiver(arguments->object), peer_field);
    if (peer == 0) {
        return;
    }
    result[0] = peer->flags;
}

void x1_Java_xeno_Chr_setFlags__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(chrReceiver(arguments->object), peer_field);
    if (peer == 0) {
        return;
    }
    peer->flags = arguments->first.integer;
}

void x1_Java_xeno_Chr_setEdgeFall__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrIntCall *arguments = (ChrIntCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(chrReceiver(arguments->object), peer_field);
    if (peer == 0) {
        return;
    }
    if (arguments->value == 0) {
        /* Also clears every other status_flags bit: the mask is 8, not ~8. */
        peer->status_flags &= CHR_STATUS_EDGE_FALL;
    } else {
        peer->status_flags |= CHR_STATUS_EDGE_FALL;
    }
}

void x1_Java_xeno_Chr_setShadow__II(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrShadowCall *arguments = (ChrShadowCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(chrReceiver(arguments->object), peer_field);
    if (peer == 0) {
        return;
    }
    peer->flags |= 0x20;
    peer->shadow_kind = arguments->kind;
    peer->shadowSize = arguments->size;
}

/*
 * Selects an unused DropShadowDefineTable entry (key 0xFFFF0000), tags it with
 * the actor's inUseId and copies the shadow byte tokens into it up to the -1
 * terminator. Hits DEBUG_BREAK() when no entry is selected.
 */
void x1_Java_xeno_Chr_setShadow__aB(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    struct ChrShadowBytesCall *arguments = (struct ChrShadowBytesCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    struct ChrDropShadowEntry *entry;
    struct ChrDropShadowEntry *selected;
    const signed char *source;
    int source_length;
    unsigned char *destination;
    unsigned short shadow_flags;

    (void)thread;
    source = chrArray(arguments->bytes, 1, &source_length);
    if (source == 0) {
        return;
    }
    destination = 0;
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(chrReceiver(arguments->object), peer_field);
    if (peer == 0) {
        return;
    }
    shadow_flags = peer->inUseId;
    selected = 0;
    for (entry = x1_DropShadowDefineTable; entry->tokens != 0; entry++) {
        if (entry->match.fields.mask == 0xFFFF && entry->match.fields.value == shadow_flags) {
            break;
        }
        if (entry->match.key == 0xFFFF0000) {
            selected = entry;
        }
    }
    if (selected == 0) {
        DEBUG_BREAK();
        /* The original went on and copied the tokens to a null destination. */
        return;
    } else {
        selected->match.fields.value = shadow_flags;
        selected->match.fields.mask = 0xFFFF;
        destination = selected->tokens;
    }

    if (*source != -1) {
        int terminator = -1;
        do {
            destination[0] = (unsigned char)source[0];
            destination[1] = (unsigned char)source[1];
            destination[2] = (unsigned char)source[2];
            source += 3;
            destination += 3;
        } while (source[-3] != terminator || *source != terminator);
    }
    destination[0] = (unsigned char)source[0];
    destination[1] = (unsigned char)source[1];
    destination[2] = (unsigned char)source[2];
}

void x1_Java_xeno_Chr_setID__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(chrReceiver(arguments->object), peer_field);
    if (peer == 0) {
        return;
    }
    peer->data_header = x1_UnduDataGetHeader(0, arguments->first.integer);
    peer->status_flags |= 0x1000;
}

void x1_Java_xeno_Chr_setElevatorMode__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrIntCall *arguments = (ChrIntCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;

    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(chrReceiver(arguments->object), peer_field);
    if (peer == 0) {
        return;
    }
    if (arguments->value == 0) {
        /* Also clears every other status_flags bit: the mask is 0x20, not ~0x20. */
        peer->status_flags &= CHR_STATUS_ELEVATOR;
    } else {
        peer->status_flags |= CHR_STATUS_ELEVATOR;
    }
}

/*
 * Links the Chr's actor to the other Chr's actor: as a relation when the joint
 * has CHR_JOINT_RELATION set, otherwise as a parent.
 */
void x1_Java_xeno_Chr_setParent__Lxeno_Chr_III(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrParentCall *arguments = (ChrParentCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    Actor *other;
    SceneObject object;
    int joint;
    int type;
    int id;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    joint = arguments->joint;
    id = arguments->id;
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    type = arguments->type;
    other = chrArgumentPeer(arguments->other, peer_field);
    if (other == 0) {
        return;
    }
    if (joint & CHR_JOINT_RELATION) {
        x1_ACT_setRelation(peer, other, joint, id);
    } else {
        x1_ACT_setParent(peer, type, other, joint, id);
    }
}

void x1_Java_xeno_Chr_setMotionFlags__IZ(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrMotionFlagsCall *arguments = (ChrMotionFlagsCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;
    int mask;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    mask = arguments->mask;
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    if (arguments->enabled != 0) {
        peer->animation.slot.flags |= mask;
    } else {
        peer->animation.slot.flags &= ~mask;
    }
}

/*
 * Sets the actor's draw filter for the selector and clears its point light
 * flag. result receives the word for the selector.
 */
void x1_Java_xeno_Chr_setFilter__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrIntCall *arguments = (ChrIntCall *)x1_slots;
    ChrResultValue *result = (ChrResultValue *)x1_slotResult;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    switch (arguments->value) {
    case 0:
        peer->draw = 0;
        peer->flags &= ~CHR_ACTOR_POINT_LIGHT;
        result->word = -1;
        break;
    case 1:
        peer->flags &= ~CHR_ACTOR_POINT_LIGHT;
        result->word = -1;
        break;
    case CHR_FILTER_GUNO:
        peer->flags &= ~CHR_ACTOR_POINT_LIGHT;
        peer->draw = x1_ACT_filterGuno;
        result->word = 4;
        break;
    case CHR_FILTER_STEALTH:
        peer->flags &= ~CHR_ACTOR_POINT_LIGHT;
        peer->draw = x1_ACT_filterStealth;
        result->word = 4;
        break;
    }
}

/*
 * The draw values of an actor that a script may animate frame by frame and that only the draw
 * reads: the filter values, the point lights and the alphas. A script that writes one on two logic
 * frames in a row by a step of at most these limits moves it, and the picture shows the move along
 * the logic frame (x1_FieldStepScript). The logical value is given back when the next logic frame
 * starts, before the logic runs. The filter values are the transparency and three filter
 * parameters, taken together as the length of the change. The other readers of these fields
 * (the draw hooks of the actor in near_dir.c and act_2.c) run in the draw. The logic writes the
 * transparency of some actors itself (the player's fade, the enemies, the robot game), which a
 * record leaves as written.
 */
#define CHR_MOVE_FILTER 1.0f
#define CHR_MOVE_LIGHT_COLOR 0.3f
#define CHR_MOVE_LIGHT_POSITION 2.0f
#define CHR_MOVE_ALPHA 64.0f

_Static_assert(offsetof(ActorDrawEnv, filter_param) == offsetof(ActorDrawEnv, transparency) + sizeof(float),
               "the filter values are four floats in a row");

void x1_Java_xeno_Chr_setFilterParam__aF(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrFilterParamCall *arguments = (ChrFilterParamCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    ChrFilterParamValue *value;
    int value_count;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    value = chrArray(arguments->array, sizeof(float), &value_count);
    /* The original read four floats whatever the length of the array. */
    if (value == 0 || value_count < 4) {
        return;
    }
    x1_FieldStepScript(&peer->drawEnv.transparency, 4, 0, CHR_MOVE_FILTER);
    peer->drawEnv.transparency = value->components[0];
    peer->drawEnv.filter_param[0] = value->components[3];
    peer->drawEnv.filter_param[1] = value->components[2];
    peer->drawEnv.filter_param[2] = value->components[1];
}

void x1_Java_xeno_Chr_setClip__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrIntCall *arguments = (ChrIntCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    if (arguments->value != 0) {
        peer->drawEnv.flags |= CHR_DRAW_CLIP;
    } else {
        peer->drawEnv.flags &= ~CHR_DRAW_CLIP;
    }
}

void x1_Java_xeno_Chr_setSymmetryY__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrIntCall *arguments = (ChrIntCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    if (arguments->value != 0) {
        peer->drawEnv.flags |= CHR_DRAW_SYMMETRY_Y;
    } else {
        peer->drawEnv.flags &= ~CHR_DRAW_SYMMETRY_Y;
    }
}

void x1_Java_xeno_Chr_setSortOffset__F(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->sortOffset = arguments->first.floating;
}

/*
 * Sets the point light colour at the index and enables the point light.
 * Indices outside 0 to 2 do nothing.
 */
void x1_Java_xeno_Chr_setPointLightCol__IFFF(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    struct ChrPointLightCall *arguments = (struct ChrPointLightCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    if ((unsigned int)arguments->index.integer < CHR_POINT_LIGHT_COUNT_UNSIGNED) {
        u32 actor_flags;
        int blue_index;
        float blue_value;

        actor_flags = peer->flags;
        x1_FieldStepScript(peer->drawEnv.lightColor[arguments->index.integer], 3, 0, CHR_MOVE_LIGHT_COLOR);
        peer->flags = actor_flags | CHR_ACTOR_POINT_LIGHT;
        peer->drawEnv.lightColor[arguments->index.integer][0] = arguments->x.floating;
        peer->drawEnv.lightColor[arguments->index.integer][1] = arguments->y.floating;
        blue_index = arguments->index.integer;
        blue_value = arguments->z.floating;
        peer->drawEnv.flags |= CHR_DRAW_POINT_LIGHT;
        peer->drawEnv.lightColor[blue_index][2] = blue_value;
    }
}

/*
 * Sets the point light position at the index and enables the point light.
 * Indices outside 0 to 2 do nothing.
 */
void x1_Java_xeno_Chr_setPointLightPos__IFFF(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    struct ChrPointLightCall *arguments = (struct ChrPointLightCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    if ((unsigned int)arguments->index.integer < CHR_POINT_LIGHT_COUNT_UNSIGNED) {
        u32 actor_flags;
        int blue_index;
        float blue_value;

        actor_flags = peer->flags;
        x1_FieldStepScript(peer->drawEnv.lightPosition[arguments->index.integer], 3, 0, CHR_MOVE_LIGHT_POSITION);
        peer->flags = actor_flags | CHR_ACTOR_POINT_LIGHT;
        peer->drawEnv.lightPosition[arguments->index.integer][0] = arguments->x.floating;
        peer->drawEnv.lightPosition[arguments->index.integer][1] = arguments->y.floating;
        blue_index = arguments->index.integer;
        blue_value = arguments->z.floating;
        peer->drawEnv.flags |= CHR_DRAW_POINT_LIGHT;
        peer->drawEnv.lightPosition[blue_index][2] = blue_value;
    }
}

/* Clears the point light colours and the point light draw flag. */
void x1_Java_xeno_Chr_setPointLightReset__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrObjectCall *arguments = (ChrObjectCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;
    int index;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    for (index = 0; index < CHR_POINT_LIGHT_COUNT; index++) {
        QuadwordZero(&peer->drawEnv.lightColor[index]);
    }
    peer->drawEnv.flags &= ~CHR_DRAW_POINT_LIGHT;
}

void x1_Java_xeno_Chr_talkto__Ljava_lang_String_(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrTalkCall *arguments = (ChrTalkCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    /* The actor keeps the address of the string's bytes: the name of the script method that
     * main/script.c runs when the player talks to the character. */
    peer->talk_method_name = chrStringBytes(arguments->message);
}

void x1_Java_xeno_Chr_touchto__Ljava_lang_String_(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrTalkCall *arguments = (ChrTalkCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    /* The actor keeps the address of the string's bytes: the name of the script method that
     * main/script.c runs when the player touchs to the character. */
    peer->touch_method_name = chrStringBytes(arguments->message);
}

/*
 * Finds the first child actor of kind 1 when the value is 0x1000000. The
 * result word is cleared to 0 first.
 */
void x1_Java_xeno_Chr_childGetPeer__II(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrIntCall *arguments = (ChrIntCall *)x1_slots;
    ChrResultValue *result = (ChrResultValue *)x1_slotResult;
    JavaField *peer_field;
    Actor *peer;
    Actor *child;
    SceneObject object;
    int i;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    result->word = 0;
    if (arguments->value == 0x1000000) {
        /* The original walked childCount entries, also past the seven that the record
         * names. The port stops at the end of the array. The child is returned as its
         * peer handle, which Chr.setPeer takes. */
        for (i = 0; i < peer->childCount && i < (int)(sizeof(peer->children) / sizeof(peer->children[0])); i++) {
            child = peer->children[i];
            if (child != 0 && child->kind == 1) {
                result->reference = x1_script_actor_ref(child);
                break;
            }
        }
    }
}

/*
 * Attaches the other Chr's actor as this Chr's peer and clears its sequence
 * state. Does nothing for a null peer.
 */
void x1_Java_xeno_Chr_setPeer__Ljava_lang_Object_(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrWeaponCall *arguments = (ChrWeaponCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SequenceState *sequence;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    /* The argument is a peer handle. One that does not name an actor is reported and
     * treated like null. */
    peer = x1_script_actor(arguments->other.peer);
    if (peer != 0) {
        peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
        peer->update = x1_ACT_updateSequence;
        peer->frame_counter = 0;
        JNI_FIELD_REF(object, peer_field->offset) = arguments->other.peer;
        peer->signal = 0;
        sequence = &x1_actSequence[peer->number].state;
        peer->java_object = object;
        sequence->flags = 0;
        sequence->state_flags = 0;
        sequence->cleared_on_init = 0;
        sequence->cleared_on_init_run[0] = 0;
        sequence->cleared_on_init_run[1] = 0;
        sequence->cleared_on_init_run[2] = 0;
        sequence->cleared_on_init_run[3] = 0;
        sequence->handler[0] = 0;
        sequence->handler[1] = 0;
        sequence->handler[2] = 0;
        sequence->handler[3] = 0;
    }
}

void x1_Java_xeno_Chr_dispRadar__Z(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrBoolCall *arguments = (ChrBoolCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    if (arguments->flag != 0) {
        peer->flags &= ~CHR_ACTOR_NO_RADAR;
    } else {
        peer->flags |= CHR_ACTOR_NO_RADAR;
    }
}

void x1_Java_xeno_Chr_look_camera__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->look_mode = CHR_LOOK_CAMERA;
}

void x1_Java_xeno_Chr_look_char__Ljava_lang_Object_(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrWeaponCall *arguments = (ChrWeaponCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    Actor *target;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    target = chrArgumentPeer(arguments->other.object, peer_field);
    if (target == 0) {
        return;
    }
    peer->look_mode = CHR_LOOK_CHAR;
    peer->look_target = target;
}

void x1_Java_xeno_Chr_look_unit__Ljava_lang_Object_(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrWeaponCall *arguments = (ChrWeaponCall *)x1_slots;
    JavaField *peer_field;
    JavaField *unit_peer_field;
    Actor *peer;
    void *target;
    SceneObject unit;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    unit_peer_field = x1_lookupClassField(x1_classJava_xeno_Unit, x1_loadConstString(x1_chr_peer_string, -1), 0);
    unit = x1_script_instance(arguments->other.object, x1_classJava_xeno_Unit);
    target = unit != 0 ? x1_script_unit(JNI_FIELD_REF(unit, unit_peer_field->offset)) : 0;
    if (target == 0) {
        return;
    }
    peer->look_mode = CHR_LOOK_UNIT;
    peer->look_target = target;
}

/*
 * Sets the look mode to default and clears the look target, eye control and
 * look vectors. The look and eye speeds become 1.
 */
void x1_Java_xeno_Chr_look_default__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrObjectCall *arguments = (ChrObjectCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->look_mode = CHR_LOOK_DEFAULT;
    peer->look_eye_control = 0;
    peer->look_target = 0;
    QuadwordZero(&peer->look_clear_600[0]);
    QuadwordZero(&peer->look_clear_600[4]);
    QuadwordZero(&peer->look_point[0]);
    QuadwordZero(&peer->look_clear_640[0]);
    QuadwordZero(&peer->look_clear_640[4]);
    QuadwordZero(&peer->look_eye_angle[0]);
    peer->look_speed = 1.0f;
    peer->look_eye_speed = 1.0f;
}

void x1_Java_xeno_Chr_look_point__FFF(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrVmArgumentSlot *arguments = (ChrVmArgumentSlot *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;
    float x;
    float y;
    float z;

    object = chrReceiver(arguments[0].object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->look_mode = CHR_LOOK_POINT;
    __builtin_memcpy(&x, &arguments[1].bits, sizeof(x));
    peer->look_point[0] = x;
    __builtin_memcpy(&y, &arguments[2].bits, sizeof(y));
    peer->look_point[1] = y;
    __builtin_memcpy(&z, &arguments[3].bits, sizeof(z));
    peer->look_point[2] = z;
}

void x1_Java_xeno_Chr_look_eye_set__FF(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->look_eye_angle[0] = arguments->first.floating * 3.1415927f / 180.0f;
    peer->look_eye_angle[1] = arguments->second.floating * 3.1415927f / 180.0f;
    peer->look_eye_control = 14;
}

void x1_Java_xeno_Chr_look_eye_control__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->look_eye_control = arguments->first.integer;
}

void x1_Java_xeno_Chr_look_speed__F(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->look_speed = arguments->first.floating;
}

void x1_Java_xeno_Chr_look_eye_speed__F(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->look_eye_speed = arguments->first.floating;
}

void x1_Java_xeno_Chr_renderCommand__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->drawEnv.renderLevel = arguments->first.integer;
}

void x1_Java_xeno_Chr_shadow_clip_scale__F(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->shadowClipScale = arguments->first.floating;
}

void x1_Java_xeno_Chr_shadow_map_id__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrShadowMapIdCall *arguments = (ChrShadowMapIdCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;
    int *count;
    int index;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    if (peer->mapShadowPartCount < CHR_MAP_SHADOW_PART_MAX) {
        count = &peer->mapShadowPartCount;
        index = *count;
        *count = index + 1;
        peer->mapShadowPartIds[index] = arguments->id;
    }
}

void x1_Java_xeno_Chr_shadow_map_reset__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->mapShadowPartCount = 0;
}

void x1_Java_xeno_Chr_hairStop__II(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->transitionFrames = arguments->first.integer;
    peer->holdFrames = arguments->second.integer;
}

void x1_Java_xeno_Chr_pixelAlpha__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    x1_FieldStepScriptInt(&peer->drawEnv.pixelAlpha, CHR_MOVE_ALPHA);
    peer->drawEnv.pixelAlpha = arguments->first.integer;
}

void x1_Java_xeno_Chr_pixelAlphaParts__II(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;
    int count;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    count = peer->drawEnv.partAlphaCount;
    if (count < CHR_PART_ALPHA_MAX) {
        /* The slot moves only when it held the same part on the logic frame before. */
        if (peer->drawEnv.partAlpha[count][1] == arguments->first.integer)
            x1_FieldStepScriptShort(&peer->drawEnv.partAlpha[count][0], CHR_MOVE_ALPHA);
        peer->drawEnv.partAlpha[count][0] = arguments->second.integer;
        peer->drawEnv.partAlpha[count][1] = arguments->first.integer;
        peer->drawEnv.partAlphaCount = count + 1;
    }
}

void x1_Java_xeno_Chr_pixelAlphaPartsReset__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrScaleCall *arguments = (ChrScaleCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    peer->drawEnv.partAlphaCount = 0;
}

/*
 * Sets the motion-no-update state: 1 sets the actor flag, 2 sets the draw
 * flag, and 0 clears both.
 */
void x1_Java_xeno_Chr_setMotNoUpdate__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrIntCall *arguments = (ChrIntCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    switch (arguments->value) {
    case 0:
        peer->flags &= ~CHR_ACTOR_MOTION_NO_UPDATE;
        peer->drawEnv.flags &= ~CHR_DRAW_MOTION_NO_UPDATE;
        break;
    case 1:
        peer->flags |= CHR_ACTOR_MOTION_NO_UPDATE;
        peer->drawEnv.flags &= ~CHR_DRAW_MOTION_NO_UPDATE;
        break;
    case 2:
        peer->flags &= ~CHR_ACTOR_MOTION_NO_UPDATE;
        peer->drawEnv.flags |= CHR_DRAW_MOTION_NO_UPDATE;
        break;
    }
}

/* Attaches the other Chr's actor to this Chr as the right-hand weapon. */
void x1_Java_xeno_Chr_setWeaponR__Lxeno_Chr_(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrWeaponCall *arguments = (ChrWeaponCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    Actor *other_peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    other_peer = chrArgumentPeer(arguments->other.object, peer_field);
    if (other_peer == 0) {
        return;
    }
    x1_ACT_setArms(peer, other_peer, CHR_ARMS_WEAPON_R, 2);
}

/* Detaches the other Chr's actor from this Chr's right-hand weapon. */
void x1_Java_xeno_Chr_resetWeaponR__Lxeno_Chr_(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrWeaponCall *arguments = (ChrWeaponCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    Actor *other_peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    other_peer = chrArgumentPeer(arguments->other.object, peer_field);
    if (other_peer == 0) {
        return;
    }
    x1_ACT_resetArms(peer, other_peer, CHR_ARMS_WEAPON_R);
}

void x1_Java_xeno_Chr_resetHand__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {}

void x1_Java_xeno_Chr_resetEnv__(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {}

void x1_Java_xeno_Chr_ignoreShape__I(JThread *thread, VMSlot *x1_slots, VMSlot *x1_slotResult) {
    ChrIntCall *arguments = (ChrIntCall *)x1_slots;
    JavaField *peer_field;
    Actor *peer;
    SceneObject object;

    object = chrReceiver(arguments->object);
    if (object == 0) {
        return;
    }
    peer_field = x1_lookupClassField(x1_classJava_xeno_Chr, x1_loadConstString(x1_chr_peer_string, -1), 0);
    peer = chrPeer(object, peer_field);
    if (peer == 0) {
        return;
    }
    if (arguments->value != 0) {
        peer->drawEnv.flags |= CHR_DRAW_IGNORE_SHAPE;
    } else {
        peer->drawEnv.flags &= ~CHR_DRAW_IGNORE_SHAPE;
    }
}
