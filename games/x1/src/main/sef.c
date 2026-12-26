#include "common.h"
#include "main/game_loop_state.h"
#include "main/xgl_2.h"
#include "main/xgl_render.h"
#include "shared.h"
#include "sef.h"
#include "main/srs.h"
#include "main/sef.h"
#include "main/act_1.h"
#include "main/act_2.h"
#include "main/exm_2.h"
#include "main/m_math.h"
#include "main/matrix_print.h"
#include "main/sc_get.h"
#include "main/sdv.h"
#include "main/sef_print.h"
#include "main/sm_initilize.h"
#include "main/sv_get_image_item.h"
#include "main/xgl_sound.h"
#include "main/xgl_studio.h"
#include "quadword.h"
#include "x1_effect.h"
#include "x1_run_report.h"
#include "x1_freecam.h"
#include "engine/zgs_vec.h"
#include "x1_pick.h"

#include <math.h>
#include "x1_item_key.h"
#include "x1_frame.h"
#include "main/xgl_thread.h"

#define circle_angle_scale_literal (0.01745329238474369f)

#define effect_scale_literal_0_1 (0.10000000149011612f)
#define SEF_ACTOR_LIGHT_FLAG 0x00008000u
/* SchedulerState.flags bit 0x40: finished (sefCheckFinish), or created
 * detached (sefCreateEffect2). sefIsFinishEffect skips such schedulers. */
#define SEF_SCHED_FINISHED 0x40

/* The effect random generator: the ANSI C linear congruential step
 * seed = seed * 1103515245 + 12345, taking bits 16..30 as a 15-bit sample. */
#define SEF_RAND_MULTIPLIER 0x41C64E6Du
#define SEF_RAND_INCREMENT 0x3039u
#define SEF_RAND_MASK 0x7FFF

/* Effect memory pool and the battle image buffer, in bytes. */
#define SEF_EFFECT_BUFFER_SIZE 0xD4800
#define SEF_BATTLE_IMAGE_SIZE 0x40000

/* Boss character ids [0x97, 0xba]. */
#define SEF_BOSS_ID_FIRST 0x97
#define SEF_BOSS_ID_COUNT 0x24

/* SefImageItem repeats the mapper's item: the two have to stay the same record. */
_Static_assert(sizeof(SefImageItem) == sizeof(SvTypeListEntry) &&
                   offsetof(SefImageItem, resource_kind) == offsetof(SvTypeListEntry, resourceKind) &&
                   offsetof(SefImageItem, width) == offsetof(SvTypeListEntry, width) &&
                   offsetof(SefImageItem, height) == offsetof(SvTypeListEntry, height) &&
                   offsetof(SefImageItem, name) == offsetof(SvTypeListEntry, name),
               "SefImageItem and SvTypeListEntry");

/* Position-source codes of sefGetPoint / sefCalcLocalMatrix / sefMoveParticle. */
#define SEF_POINT_PARENT 4 /* the parent particle */
#define SEF_POINT_VECTOR 5 /* the centre of the battle actors */
#define SEF_POINT_CASTER 256
#define SEF_POINT_CASTER_NULL 257 /* + null index, SEF_POINT_NULL_COUNT of them */
#define SEF_POINT_TARGET 512
#define SEF_POINT_TARGET_NULL 513 /* + null index */
#define SEF_POINT_WEAPON 1024     /* + weapon null index */
#define SEF_POINT_CASTER_ALT 2048
#define SEF_POINT_CASTER_NULL_ALT 2049 /* caster null while battle flag 2 is set */
#define SEF_POINT_DAMAGE_NULL 529      /* picks SEF_TARGET_DAMAGE_NULL_A or _B */
#define SEF_POINT_NULL_COUNT 16
#define SEF_POINT_NULL_ALT_OFFSET 1792 /* SEF_POINT_CASTER_NULL_ALT - SEF_POINT_CASTER_NULL */
#define SEF_POINT_CASTER_BIT 0x100
#define SEF_POINT_TARGET_BIT 0x200
#define SEF_POINT_WEAPON_BIT 0x400
#define SEF_POINT_ALT_BIT 0x800
#define SEF_POINT_FLAG_MASK 0xe000 /* loop-mode flags above the point code */

/* EffectData.category: low 10 bits are the start frame, the rest are flags. */
#define SEF_CATEGORY_FRAME_MASK 0x3ff
#define SEF_CATEGORY_SE_SIGNAL 0x800
#define SEF_CATEGORY_WAIT_SPECIAL 0x1000
#define SEF_CATEGORY_HIT_SIGNAL 0x2000
#define SEF_CATEGORY_FINISH 0x4000

/* Frame counter limit (line data and script binding), and the command start-time / key markers. */
#define SEF_LINE_FRAME_LIMIT 0x3FF
#define SEF_START_TIME_END_OF_LIST 0x400
#define SEF_START_TIME_FINAL 0x1000
#define SEF_KEY_END_CONSTANT 0x400 /* single static key, evaluated once */

/* Effect-number placeholders resolved by sefCnvDeathEffectNo / sefCnvWaitEffectNo,
 * and the base of the generic death effects (+ kind * 3 + size offset). */
#define SEF_EFFECT_NO_DEATH 0x4000
#define SEF_EFFECT_NO_WAIT 0x4001
#define SEF_DEATH_EFFECT_BASE 2603

/* Effect-number blocks bound to a character (sefSearchMapperIndex2). */
#define SEF_WEAPON_EFFECT_FIRST 0xAF0
#define SEF_WEAPON_EFFECT_COUNT 0xC8
#define SEF_EFFECT_SLOT_COUNT 24
#define SEF_BATTLE_ACTOR_MAX 24
#define SEF_DRAW_FLAG_PENDING 0x04000000

#define SEF_SCHEDULER_REWIND_FLAG 1
#define SEF_TARGET_DAMAGE_NULL_A 527
#define SEF_TARGET_DAMAGE_NULL_B 528

#define SEF_SAVE_PRM_COUNT SEF_SCHEDULER_COUNT
#define UNIFORM_SCALE_KEY_UNIT (0.009999999776482582f)
#define PARTICLE_SIZE_SCALE (0.009999999776482582f)
#define INV_32768 (3.0518509447574615e-05f)
#define RANDOM_JITTER_SCALE (3.0518509447574615e-05f)

/* Entries of the arctangent table: the angles of the ratios 0/1024 to 1024/1024. */
#define SEF_ATAN_COUNT 1025

typedef struct SefBossDeathEffect {
    short character_id;
    unsigned short effect_no;
} SefBossDeathEffect;

/* A battle actor that takes part in the running effects, with the light the effects give it. */
typedef struct SefBattleActor {
    AlignedVector4 light_direction;
    AlignedVector4 light_accumulator;
    AlignedVector4 light_position;
    AlignedVector4 actor_position;
    struct Actor *x1_actor;
    short excluded;
    short lightCount;
    short hitSignal;
    short schedulerLightCount;
    short seSignal;
} SefBattleActor;

typedef struct SefBattleActorTbl {
    SefBattleActor actors[SEF_BATTLE_ACTOR_MAX];
    AlignedVector4 center; /* point code 5 reads it */
    int count;
} SefBattleActorTbl;

/* The late drawing hooks of the render step in which the 2D pass runs: slot 2 in battle,
 * slot 5 on the field. The screen filters use slot 4 and the hooks run in the order of
 * their slots. */
#define SEF_DRAW_SLOT_BATTLE 2
#define SEF_DRAW_SLOT_FIELD 5

/* The particle pool: the records, then a ring of the handles that are free. The ring is
 * empty when head and tail are equal, so it holds one handle less than there are records. */
typedef struct SefPtAllocatorState {
    SefParticle records[SEF_PARTICLE_COUNT];
    short freeSlots[SEF_PARTICLE_COUNT];
    unsigned int head;
    unsigned int tail;
} SefPtAllocatorState;

/* sefPushEffect's saved copy of a live scheduler, restored by sefPopEffect. */
typedef struct SefSavePrm {
    AlignedVector4 position;
    AlignedVector4 rotation;
    AlignedVector4 scale;
    SceneObject savedActive;
    struct Actor *caster;
    struct Actor *target;
    struct MapUnitRecord *casterUnit;
    struct MapUnitRecord *targetUnit;
    int flags;
    short effectNo;
    signed char display;
} SefSavePrm;

extern const char x1_addEnemyFailedFormat[];

extern const float x1_sef_rand_unit_scale_literal;

extern const float x1_analyzeAnimScale;
extern float x1_randomRotationDegToRad;
extern const char x1_characterIdMissingFormat[];
extern float x1_collisionProgressScale;
extern float x1_lightRangeScale;
extern const char x1_badRangeParamFormat[];
extern const float x1_offsetRadiusScale;
extern const float x1_spherePosScale;
extern const float x1_circlePosScale;
extern const float x1_rotateXDegToRad;
extern const float x1_rotateZDegToRad;
extern const float x1_invShortMax;
extern const float x1_offsetYScale;
extern float x1_particleSizeScale;
extern const float x1_gravityScale;
extern const float x1_heightScale;
extern const float x1_globalPositionScale;
extern const float x1_parentPositionScale;
extern const float x1_positionSourceScale;
extern const char x1_lineEmptyMessage[];

void x1_sefFreeScheduler(unsigned int scheduler_index);

extern void x1_MMathDivVectorS(Vector4 *dest, Vector4 *source, float divisor);
float x1_MMathCalcLength(float *vec);
extern Matrix4 *x1_MMathRotateMatrixXYZ(Matrix4 *out, Matrix4 *matrix, const Vector4 *angles);
int x1_sefSearchMapperIndex2(int effect_id, int number, int category);
void x1_sefGetPoint(Vector4 *position, const unsigned char *source, int mode);

static void sefGetDirMatrix(Matrix4 *dest, Vector4 *dir);
static float sefRandf(void);
void x1_sefGetCubePosBtm(Vector4 *pos, const int *extent);
static void sefGetOfsRange(Vector4 *position, const int *offsets, int index);
extern Matrix4 *x1_MMathRotateMatrixX(Matrix4 *out, Matrix4 *matrix, float angle);
extern Matrix4 *x1_MMathRotateMatrixY(Matrix4 *out, Matrix4 *matrix, float angle);
extern Matrix4 *x1_MMathRotateMatrixZ(Matrix4 *out, Matrix4 *matrix, float angle);
static void sevFreePtAllocator(unsigned int handle);
static void sefFreeLineData(int line_index);
static void sefFreeEffectData(EffectData *effect, unsigned int index);
static void sefDestroyEffectData(EffectData *effect);
void x1_sefInitScheduler(void);
void x1_sefDrawEffect2D(void);
static int sefCnvEtEffectNo(int effect_no, int character_id);
void x1_sefFreeSchedulerCf(SchedulerState *scheduler);

static SchedulerState *sefCreateEffectCf2(int effectNo, const Vector4 *position, const Vector4 *orientation,
                                          int schedulerIndex);

void x1_sefLerpIVectorA(const void *keys, void *vector);
extern Vector4 *x1_MMathApplyMatrix(Vector4 *destination, const void *matrix, const Vector4 *point);
extern Vector4 *x1_MMathSpecialVectorSub(Vector4 *destination, const Vector4 *first, const Vector4 *second,
                                      float parameter);
static int sefExecLineGlobalData(SefLineData *line_data, int frame);
void x1_sefGetParentMatrix(SchedulerState *scheduler, int index, Matrix4 *matrix);
static int sefExecLineLocalData(SefLineData *line_data, unsigned short frame);
static void sefCnvWaitEffectNo(SefEffectRequest *request);
void x1_sefDeleteEffect2(SchedulerState *scheduler);
static void sefGetSpherePos(Vector4 *position, float radius);
static int sefAnimate(SefLineData *line, SefParticle *particle, int advance);
static void sefAddLightActor(const Vector4 *position, const int *light);
extern void *x1_MMathNormalizeVector2(void *destination, const Vector4 *source);
extern float x1_MMathVectorDotProduct(const Vector4 *first, const Vector4 *second);
static int sefFreeLocalData(SefLineData *line, unsigned int index);
static void sefAnalyzeAnim(SefLineData *line);

static void sefInitLineData(SefLineData *line, int start_time, int frame, const SefLineScriptHeader *line_script,
                            int link_index, int count, int flags);

static void sefSetHitSignal(Actor *x1_actor);
static void sefSetSeSignal(Actor *x1_actor);
void x1_sefExecLoadQue(void);
static int sefSetReverseDir(int effect_id, int category);
static void sefInitBattlePrm(void);
static void sefSetLightFlag(void);

static SefBossDeathEffect _sefBossDeathPrm_4[36];

/* The line whose particles the current line follows, or -1. */
static int _parentLine = -1;

/* Gravity, bounce factor and ground height of the line that is being stepped. */
static float _gravity = 0.0f;

static float _colision = 0.0f;

static float _height = 0.0f;

/* Set while the current effect is mirrored along Z. */
static short _revDirZ = 0;

static short _initialize = 0;

/* One-frame signals shared with the timelines and the battle code. */
short x1__hitFlag = 0;

short x1__hitSignal = 0;

short x1__seSignal = 0;

/* 1 in battle, 0 on the field. */
short x1__sefBattleMode = 0;

/*
 * The arctangent table: entry i is the angle of the ratio i / 1024, as the original's
 * table held it, rounded to six decimal places. The original was 1025 constants in the
 * executable. The port computes the same values on the first use.
 */
static float atanTbl_0[SEF_ATAN_COUNT];
static int atanTblReady;

static int revEft_3[10] = {0x0b03, 0x0b04, 0x0afd, 0x0b07, 0x0b05, 0x0b32, 0x0b31, 0x0afb, 0x0afe, 0x0b06};

Matrix4 x1__invView = {0};

static unsigned int sefRandSeed = 0x12345678;

static unsigned short steftTbl[17];

static int _schridx_1;

static SefBossDeathEffect _sefBossDeathPrm_4[36] = {
    {.character_id = 151, .effect_no = 2683}, {.character_id = 152, .effect_no = 2686},
    {.character_id = 153, .effect_no = 2689}, {.character_id = 154, .effect_no = 2692},
    {.character_id = 155, .effect_no = 2695}, {.character_id = 156, .effect_no = 2698},
    {.character_id = 157, .effect_no = 2701}, {.character_id = 158, .effect_no = 2704},
    {.character_id = 159, .effect_no = 2707}, {.character_id = 160, .effect_no = 2710},
    {.character_id = 161, .effect_no = 2713}, {.character_id = 162, .effect_no = 2716},
    {.character_id = 163, .effect_no = 2719}, {.character_id = 164, .effect_no = 2722},
    {.character_id = 165, .effect_no = 2725}, {.character_id = 166, .effect_no = 2728},
    {.character_id = 167, .effect_no = 2731}, {.character_id = 168, .effect_no = 2734},
    {.character_id = 169, .effect_no = 2737}, {.character_id = 170, .effect_no = 2740},
    {.character_id = 171, .effect_no = 2743}, {.character_id = 172, .effect_no = 2746},
    {.character_id = 173, .effect_no = 2749}, {.character_id = 174, .effect_no = 2752},
    {.character_id = 175, .effect_no = 2755}, {.character_id = 176, .effect_no = 2758},
    {.character_id = 177, .effect_no = 2761}, {.character_id = 178, .effect_no = 2764},
    {.character_id = 179, .effect_no = 2767}, {.character_id = 180, .effect_no = 2770},
    {.character_id = 181, .effect_no = 2773}, {.character_id = 182, .effect_no = 2776},
    {.character_id = 183, .effect_no = 2779}, {.character_id = 184, .effect_no = 2689},
    {.character_id = 185, .effect_no = 2692}, {.character_id = 186, .effect_no = 2740}};

static unsigned short steftTbl[17] = {0, 2510, 2506, 2502, 2526, 2518, 2514, 2522, 0, 0, 0, 0, 0, 0, 0, 0, 0};

Vector4 x1__defLight[15] = {{.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f}, {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f},
                         {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f}, {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f},
                         {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f}, {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f},
                         {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f}, {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f},
                         {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f}, {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f},
                         {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f}, {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f},
                         {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f}, {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f},
                         {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f}};

Matrix4 x1_sefDummy = {{0.0f}};

Matrix4 x1_sefDummy2 = {{0.0f}};

static SefBattleActorTbl _battleActor[1];

/* The particle of the parent line that the current particle follows, or -1. */
static int _nowParentLocal;

static int _sefLoadEftQue;

/* The context of the scheduler that is being stepped. */
static SefBattleData _battleData;

static SefPtAllocatorState _ptAlloc;

/* The lines, shared by all schedulers. */
static SefLineData _lineData[SEF_LINE_COUNT];

/* The effect pool, into which the effect files are read (x1_effect_pool_memory). */
static void *_eftBuffer;

static SrsBattlePrm _battlePrm;

static SchedulerState _scheduler[SEF_SCHEDULER_COUNT];

static SchedulerState *_nowScheduler;

static SefSavePrm _savePrm[SEF_SAVE_PRM_COUNT];

/* The effect script table of the scheduler that is being stepped or created. */
static short *_nowScriptAdr;

static const Vector4 _zeroPos_004CBF00 = {0.0f, 0.0f, 0.0f, 1.0f};

static const int offset_2[5] = {0, 0, 1, 2, 2};

/*
 * Stand-ins for tracks that a line's tables leave out. Every table of the shipped files
 * has its tracks G0 to G5 and G7 to G9. The original read the bottom of memory through a
 * null entry. The port reads a track of one constant zero key, and an empty image list.
 */
static const short sefEmptyTrack[] = {0, 0, 0, 0, 0, 0, 0, 0, -1, SEF_KEY_END_CONSTANT};
static const short sefEmptyScalarTrack[] = {0, 0, 0, 0, -1, SEF_KEY_END_CONSTANT};
static const short sefEmptyKeys[] = {0, 0, -1, SEF_KEY_END_CONSTANT};
static const short sefEmptyImages[] = {SEF_KEY_END_CONSTANT, 0, -2, 0};
static const short sefEmptyLocalTable[] = {0, 0, 0, 0, 0, 0, 0, 0, 0};

static const char addPlayerFailedMessage[24] = {(char)0xA5, (char)0xAD, (char)0xA5, (char)0xE3, (char)0xA5, (char)0xE9,
                                                (char)0xA4, (char)0xAC, (char)0xC4, (char)0xC9, (char)0xB2, (char)0xC3,
                                                (char)0xA4, (char)0xC7, (char)0xA4, (char)0xAD, (char)0xA4, (char)0xDE,
                                                (char)0xA4, (char)0xBB, (char)0xA4, (char)0xF3, 0,          0};

static const short sefEmptyVolume[] = {0, 0, 0, 0, 0, 0, -1, SEF_KEY_END_CONSTANT};

static void sefBuildAtanTable(void) {
    int index;

    for (index = 0; index < SEF_ATAN_COUNT; index++) {
        double angle = (double)atanf((float)index / 1024.0f);

        atanTbl_0[index] = ZGS_DOUBLE_TO_FLOAT(floor(angle * 1000000.0 + 0.5) / 1000000.0);
    }
    atanTblReady = 1;
}

/* Returns the angle in radians for the pair (x, y), using the atanTbl_0
 * lookup and the signs of x and y to pick the quadrant. */
float x1_srsAtan2(float x, float y) {
    int y_is_positive = y >= 0.0f;
    int x_is_positive = x >= 0.0f;
    float result = 0.0f;
    float angle;

    if (!atanTblReady) {
        sefBuildAtanTable();
    }
    if (y == 0.0f) {
        if (x != 0.0f) {
            if (x_is_positive) {
                result = 1.5707964f;
            } else {
                result = -1.5707964f;
            }
        }
    } else if (x == 0.0f) {
        if (!y_is_positive) {
            result = 3.1415927f;
        }
    } else {
        if (!y_is_positive) {
            y = -y;
        }
        if (!x_is_positive) {
            x = -x;
        }

        if (x <= y) {
            angle = atanTbl_0[(int)zgs_console_div(x * 1024.0f, y)];
            if (y_is_positive) {
                if (!x_is_positive) {
                    angle = -angle;
                }
            } else if (x_is_positive) {
                angle = 3.1415927f - angle;
            } else {
                angle += 3.1415927f;
            }
        } else {
            angle = atanTbl_0[(int)zgs_console_div(y * 1024.0f, x)];
            if (y_is_positive) {
                if (x_is_positive) {
                    angle = 1.5707964f - angle;
                } else {
                    angle = -(1.5707964f - angle);
                }
            } else if (x_is_positive) {
                angle += 1.5707964f;
            } else {
                angle = 4.712389f - angle;
            }
        }
        result = angle;
    }
    return result;
}

/* Advances the effect random seed and returns a sample in [0, 1). */
static float sefRandf(void) {
    unsigned int seed = sefRandSeed;
    unsigned int next_seed;
    int sample;

    next_seed = seed * SEF_RAND_MULTIPLIER;
    next_seed += SEF_RAND_INCREMENT;
    sefRandSeed = next_seed;
    sample = (next_seed >> 16) & SEF_RAND_MASK;
    return (float)sample * x1_sef_rand_unit_scale_literal;
}

/* True when character_id falls in the boss ID range [0x97, 0xba]. */
static int sefIsBossID(int character_id) {
    return (unsigned int)(character_id - SEF_BOSS_ID_FIRST) < SEF_BOSS_ID_COUNT;
}

/* Zeroes size bytes at dest: whole 16-byte blocks first, then the trailing words. Up to
 * three bytes behind the last whole word stay as they were. */
void x1_sefMemZero(void *dest, int size) {
    if (size > 0) {
        memset(dest, 0, (size_t)size & ~(size_t)3);
    }
}

/* Builds matrix from the translation, then applies the XYZ rotation of angles and the scale. */
void x1_sefCalcRotTransSMatrix(Vector4 *angles, Vector4 *translation, Vector4 *scale, Matrix4 *matrix) {
    /* The identity with row 3 = (translation.xyz, 1). The translation is read first. */
    Vector4 position = zgs_vec_with_w(*translation, 1.0f);

    zgs_vec_identity(*matrix);
    zgs_vec_set_row(*matrix, 3, position);
    x1_MMathRotateMatrixXYZ(matrix, matrix, angles);
    x1_MMathScaleMatrix(matrix, matrix, scale);
}

static void sefCalcInvView(Matrix4 *matrix) {
    StudioCamera *camera = x1_xglStudioGetActiveCamera();

    zgs_vec_identity(*matrix);
    x1_MMathRotateMatrixYXZ(matrix, matrix, &camera->rotation.vector);
}

/*
 * Returns the _srsMemRes slot that holds effect_id, looked up by its category
 * (effect, weapon or character table), or 0 when no slot matches.
 */
int x1_sefSearchMapperIndex2(int effect_id, int number, int category) {
    int index;
    int column;
    int weapon_id;
    int character_id;

    if (category == SRS_RES_BATTLE_IMAGE) {
        return SRS_RES_BATTLE_IMAGE;
    }
    if (category == SRS_RES_CF_IMAGE) {
        return SRS_RES_CF_IMAGE;
    }
    if ((unsigned int)(category - SRS_RES_EFFECT) < SEF_EFFECT_SLOT_COUNT) {
        for (index = 0; index < SEF_EFFECT_SLOT_COUNT; index++) {
            if (x1__srsMemRes.effectData[index] != 0 && x1__srsMemRes.no[SRS_RES_EFFECT + index] == effect_id) {
                return index + SRS_RES_EFFECT;
            }
        }
        return 0;
    }

    if ((unsigned int)(effect_id - SEF_WEAPON_EFFECT_FIRST) < SEF_WEAPON_EFFECT_COUNT) {
        weapon_id = x1_srsEftNoWeaponEffectID(effect_id);
        if (weapon_id <= 0) {
            return 0;
        }
        for (index = 0; index < 3; index++) {
            for (column = 0; column < 3; column++) {
                if (x1__srsMemRes.weaponData[index][column] != 0 &&
                    x1__srsMemRes.no[index * 3 + column + SRS_RES_WEAPON] == weapon_id) {
                    return index * 3 + column + SRS_RES_WEAPON;
                }
            }
        }
        return 0;
    }

    if (((unsigned int)effect_id < 0x64U) || ((unsigned int)(effect_id - 0xF0) < 0x9DU) ||
        ((unsigned int)(effect_id - 0x9C4) < 0x64U) || ((unsigned int)(effect_id - 0xA78) < 0x6AU)) {
        /* The character of the request that is being served. The original read it from the
         * battle block and did not use the number its caller had worked out. */
        character_id = _battleData.request.character_id;
        for (index = 0; index < 3; index++) {
            if (character_id != 0 && _battlePrm.charNo[index] == character_id) {
                return index * 3 + SRS_RES_WEAPON;
            }
        }
        for (index = 0; index < 3; index++) {
            if (character_id != 0 && _battlePrm.enemyNo[index] == character_id) {
                return index + SRS_RES_COMBO;
            }
        }
    }
    return 0;
}

int x1_sefSearchMapperIndex(int effect_id) {
    int number;
    int category;

    x1_srsAnalyzeEftNo(effect_id, &number, &category);
    return x1_sefSearchMapperIndex2(effect_id, number, category);
}

/*
 * What the picture shows between two logic frames.
 *
 * The effects keep the original's logic: their scripts, emissions, keys, ages, signals and
 * deletions advance once per logic frame, in sefLogicFrame. A frame shorter than a logic frame
 * shows the particles and the effects' places part of the way along the step of their logic
 * frame: each value is drawn at the part of the logic frame that the picture reaches
 * (x1_StepPhase when the frame is drawn) between its value before the logic frame and its value
 * after it, as the actors are (field_step.c). A picture that reaches the end of a logic frame
 * shows the logic's values exactly, and the next logic frame starts from them.
 *
 * Positions, scales, sizes and the translation of the parent matrices move this way. Colours,
 * alpha, rotations and the trails keep the value of their logic frame.
 */
/* The ambient dimming and the screen filters of the special effects (sdv.c). */
void x1_sdvShow(float reached);
void x1_sdvShowFinish(void);

#define SEF_SHOW_PARTICLE_VALUES 12 /* position, scale, size, parent translation: x, y, z each */
#define SEF_SHOW_SCHEDULER_VALUES 6 /* the translation of the world and the local matrix */
#define SEF_SHOW_VALUES_MAX SEF_SHOW_PARTICLE_VALUES

enum { SEF_SHOW_NONE, SEF_SHOW_STARTED, SEF_SHOW_SHOWN };

typedef struct SefShowRecord {
    unsigned char state;
    unsigned short live; /* one bit per value that moves on the pictures of the logic frame */
    float start[SEF_SHOW_VALUES_MAX];
    float end[SEF_SHOW_VALUES_MAX];
    float shown[SEF_SHOW_VALUES_MAX];
} SefShowRecord;

static SefShowRecord sefShowParticles[SEF_PARTICLE_COUNT];
static SefShowRecord sefShowSchedulers[SEF_SCHEDULER_COUNT];
/* The logic frame each scheduler was stepped in last: its matrices have a start only when the
 * logic frame before stepped it too. */
static unsigned int sefSchedulerStepped[SEF_SCHEDULER_COUNT];
static unsigned int sefLogicSerial = 2;

static float *sefShowComponent(Vector4 *vector, int component) {
    return component == 0 ? &vector->x : component == 1 ? &vector->y : &vector->z;
}

static void sefShowParticleValues(SefParticle *particle, float *values[SEF_SHOW_PARTICLE_VALUES]) {
    int component;

    for (component = 0; component < 3; component++) {
        values[component] = sefShowComponent(&particle->position, component);
        values[3 + component] = sefShowComponent(&particle->scale, component);
        values[6 + component] = sefShowComponent(&particle->sizeTrack.vector.floats, component);
        values[9 + component] = &particle->parentMatrix[3][component];
    }
}

static void sefShowSchedulerValues(SchedulerState *scheduler, float *values[SEF_SHOW_SCHEDULER_VALUES]) {
    int component;

    for (component = 0; component < 3; component++) {
        values[component] = &scheduler->worldMatrix[3][component];
        values[3 + component] = &scheduler->localMatrix[3][component];
    }
}

/* Bitwise equality: a value counts as untouched only when it holds the very value written. */
static int sefShowSame(float a, float b) {
    u32 bits_a;
    u32 bits_b;

    __builtin_memcpy(&bits_a, &a, sizeof(bits_a));
    __builtin_memcpy(&bits_b, &b, sizeof(bits_b));
    return bits_a == bits_b;
}

/* The part of the logic frame that the frame being drawn reaches. A loop of whole logic frames
 * draws each one at its end. */
static float sefShowReached(void) {
    float reached = x1_StepPhase;

    if (!(reached > 0.0f && reached < 1.0f)) {
        return 1.0f;
    }
    return reached;
}

static void sefShowStart(SefShowRecord *record, float *const *values, int count) {
    int i;

    record->state = SEF_SHOW_STARTED;
    for (i = 0; i < count; i++) {
        record->start[i] = *values[i];
    }
}

static void sefShowAt(SefShowRecord *record, float *const *values, int count, float reached) {
    int first = 0;
    int i;

    if (record->state == SEF_SHOW_STARTED) {
        record->live = 0;
        for (i = 0; i < count; i++) {
            record->end[i] = *values[i];
            if (!sefShowSame(record->end[i], record->start[i])) {
                record->live |= (unsigned short)(1u << i);
            }
        }
        record->state = SEF_SHOW_SHOWN;
        first = 1;
    }
    if (record->state != SEF_SHOW_SHOWN) {
        return;
    }
    for (i = 0; i < count; i++) {
        float value;

        if (!(record->live & (1u << i))) {
            continue;
        }
        /* A value that something else wrote since the last picture is left as written. */
        if (!first && !sefShowSame(*values[i], record->shown[i])) {
            record->live &= (unsigned short)~(1u << i);
            continue;
        }
        if (reached >= 1.0f) {
            value = record->end[i];
        } else {
            value = record->start[i] + (record->end[i] - record->start[i]) * reached;
        }
        record->shown[i] = value;
        *values[i] = value;
    }
}

static void sefShowFinish(SefShowRecord *record, float *const *values, int count) {
    int i;

    if (record->state == SEF_SHOW_SHOWN) {
        for (i = 0; i < count; i++) {
            if ((record->live & (1u << i)) && sefShowSame(*values[i], record->shown[i])) {
                *values[i] = record->end[i];
            }
        }
    }
    record->state = SEF_SHOW_NONE;
}

/* Gives every value that a picture moved its logical value back, before a logic frame runs. */
static void sefShowFinishAll(void) {
    float *values[SEF_SHOW_VALUES_MAX];
    int index;

    x1_sdvShowFinish();
    for (index = 0; index < SEF_PARTICLE_COUNT; index++) {
        if (sefShowParticles[index].state != SEF_SHOW_NONE) {
            sefShowParticleValues(&_ptAlloc.records[index], values);
            sefShowFinish(&sefShowParticles[index], values, SEF_SHOW_PARTICLE_VALUES);
        }
    }
    for (index = 0; index < SEF_SCHEDULER_COUNT; index++) {
        if (sefShowSchedulers[index].state != SEF_SHOW_NONE) {
            sefShowSchedulerValues(&_scheduler[index], values);
            sefShowFinish(&sefShowSchedulers[index], values, SEF_SHOW_SCHEDULER_VALUES);
        }
    }
}

/* Places every particle and effect at the part `reached` of its logic frame's step, and shows
 * the ambient dimming and the screen filters there too. */
static void sefShowAll(float reached) {
    float *values[SEF_SHOW_VALUES_MAX];
    int index;

    x1_sdvShow(reached);
    for (index = 0; index < SEF_PARTICLE_COUNT; index++) {
        if (sefShowParticles[index].state != SEF_SHOW_NONE) {
            sefShowParticleValues(&_ptAlloc.records[index], values);
            sefShowAt(&sefShowParticles[index], values, SEF_SHOW_PARTICLE_VALUES, reached);
        }
    }
    for (index = 0; index < SEF_SCHEDULER_COUNT; index++) {
        if (sefShowSchedulers[index].state != SEF_SHOW_NONE) {
            sefShowSchedulerValues(&_scheduler[index], values);
            sefShowAt(&sefShowSchedulers[index], values, SEF_SHOW_SCHEDULER_VALUES, reached);
        }
    }
}

/* A particle that a logic frame steps: its values before the step. */
static void sefShowStartParticle(int handle) {
    float *values[SEF_SHOW_PARTICLE_VALUES];

    if (handle < 0 || handle >= SEF_PARTICLE_COUNT) {
        return;
    }
    sefShowParticleValues(&_ptAlloc.records[handle], values);
    sefShowStart(&sefShowParticles[handle], values, SEF_SHOW_PARTICLE_VALUES);
}

/* A scheduler that a logic frame steps: its matrices before the step, when the logic frame
 * before stepped it too. A scheduler that runs twice in one logic frame (a restart of its
 * loop) keeps the start of the first run. */
static void sefShowStartScheduler(int index) {
    float *values[SEF_SHOW_SCHEDULER_VALUES];

    if (sefSchedulerStepped[index] + 1 == sefLogicSerial) {
        sefShowSchedulerValues(&_scheduler[index], values);
        sefShowStart(&sefShowSchedulers[index], values, SEF_SHOW_SCHEDULER_VALUES);
    } else if (sefSchedulerStepped[index] != sefLogicSerial) {
        sefShowSchedulers[index].state = SEF_SHOW_NONE;
    }
    sefSchedulerStepped[index] = sefLogicSerial;
}

/* A scheduler that ends or begins: it has no step to show. */
static void sefShowForgetScheduler(int index) {
    if (index >= 0 && index < SEF_SCHEDULER_COUNT) {
        sefSchedulerStepped[index] = 0;
        sefShowSchedulers[index].state = SEF_SHOW_NONE;
    }
}

/*
 * Clears the particle records and the scheduler context, then fills the
 * allocator's ring of free handles with the indices 0 to 0x3ff.
 * sefInitEffect is its only caller.
 */
static void sevInitPtAllocator(void) {
    int index;

    memset(&_ptAlloc, 0, sizeof(_ptAlloc));
    memset(&_battleData, 0, sizeof(_battleData));
    memset(sefShowParticles, 0, sizeof(sefShowParticles));
    for (index = 0; index < SEF_PARTICLE_COUNT; index++) {
        _ptAlloc.freeSlots[index] = (short)index;
    }
}

static int sevAllocPtAllocator(void) {
    unsigned int head = _ptAlloc.head;
    unsigned int next_head = (head + 1) & (SEF_PARTICLE_COUNT - 1);

    if (next_head == _ptAlloc.tail)
        return -1;

    _ptAlloc.head = next_head;
    sefShowParticles[_ptAlloc.freeSlots[head]].state = SEF_SHOW_NONE;
    /* The handle names a new particle: its model gets keys of its own. */
    x1_key_born(X1_KEY_EFFECT_PARTICLE, _ptAlloc.freeSlots[head]);
    return _ptAlloc.freeSlots[head];
}

static void sevFreePtAllocator(unsigned int handle) {
    unsigned int tail = _ptAlloc.tail;
    unsigned int next_tail;

    if (handle < SEF_PARTICLE_COUNT && _ptAlloc.head != tail) {
        sefShowParticles[handle].state = SEF_SHOW_NONE;
        _ptAlloc.freeSlots[tail] = (short)handle;
        next_tail = (tail + 1u) & (SEF_PARTICLE_COUNT - 1);
        _ptAlloc.tail = next_tail;
    }
}

/* The particle of the parent line that the current particle follows, or null. */
static SefParticle *sefParentParticle(void) {
    if (_parentLine >= 0 && _nowParentLocal >= 0) {
        return &_ptAlloc.records[_nowParentLocal];
    }
    return 0;
}

/* Advances a SefKey3 cursor by one frame, following the key's jump when its frame is reached. */
static void sefProgressKey3(const SefKey3 *keys, SefProgressCursor *state) {
    int frame = state->frame + 1;

    state->frame = frame;
    if (frame < 1024) {
        const SefKey3 *key = keys + state->key_index;

        if (key->frame != 1024 && frame >= key[1].frame) {
            if (key[1].jump >= 0) {
                state->key_index = key[1].jump;
                key = &keys[state->key_index];
                state->frame = key->frame;
            } else {
                state->key_index++;
            }
        }
    }
}

/* Advances a SefKey5 cursor by one frame and returns the key holding the current frame. */
static const SefKey5 *sefProgressKey5(const SefKey5 *keys, SefProgressCursor *state) {
    int key_index = state->key_index;
    int frame = state->frame + 1;
    const SefKey5 *key = keys + key_index;
    short jump;

    state->frame = frame;
    if (frame < 1024) {
        if (key->end_frame != 1024 && frame >= key[1].end_frame) {
            key++;
            jump = key->jump;
            if (jump >= 0) {
                state->key_index = jump;
                key = keys + jump;
                state->frame = key->end_frame;
            } else {
                state->key_index = key_index + 1;
            }
        }
    }
    return key;
}

/*
 * The four 16-bit words of words (lowest first) as four signed 32-bit integers: the sign of
 * each word (pcgth against zero) and the two interleaved (pextlh).
 */
static void sefUnpackWords(int32_t widened[4], uint64_t words) {
    x1_quadword zero = {0, 0};
    x1_quadword source = {words, 0};
    x1_quadword sign = x1_quadword_pcgth(zero, source);
    x1_quadword interleaved = x1_quadword_pextlh(sign, source);

    __builtin_memcpy(widened, &interleaved, 16);
}

/* Four integers as floats, without fraction bits. */
static Vector4 sefIntsToFloats(const int32_t ints[4]) {
    return zgs_vec_make(zgs_vec_from_fixed(ints[0], 0), zgs_vec_from_fixed(ints[1], 0), zgs_vec_from_fixed(ints[2], 0),
                       zgs_vec_from_fixed(ints[3], 0));
}

/*
 * The interpolation of the key vectors: the four words of first and of second widened and
 * converted to floats, then x, y and z = (second - first) * factor + first. Lane w is the
 * float of the fourth word of second.
 */
static Vector4 sefLerpWords(uint64_t first, uint64_t second, float factor) {
    int32_t first_ints[4];
    int32_t second_ints[4];
    Vector4 from;
    Vector4 to;

    sefUnpackWords(first_ints, first);
    sefUnpackWords(second_ints, second);
    from = sefIntsToFloats(first_ints);
    to = sefIntsToFloats(second_ints);
    to.x = (to.x - from.x) * factor + from.x;
    to.y = (to.y - from.y) * factor + from.y;
    to.z = (to.z - from.z) * factor + from.z;
    return to;
}

/* Stores the four lanes of value at dest as integers, without fraction bits. */
static void sefStoreFixed(void *dest, Vector4 value) {
    int32_t ints[4] = {zgs_vec_to_fixed(value.x, 0), zgs_vec_to_fixed(value.y, 0), zgs_vec_to_fixed(value.z, 0),
                       zgs_vec_to_fixed(value.w, 0)};

    __builtin_memcpy(dest, ints, 16);
}

/* Converts the vector of the key at keys to floats and stores it at dest with w = 1, without interpolation. */
static void sefLerpVectorA(const void *keys, Vector4 *dest) {
    /* The key's frame word is shifted out, so the three vector words and a zero remain. */
    uint64_t words = x1_doubleword_load(keys) >> 16;
    int32_t ints[4];

    sefUnpackWords(ints, words);
    *dest = zgs_vec_with_w(sefIntsToFloats(ints), 1.0f);
}

/* Interpolates the float vector at the cursor of state_data. Returns 0 once the keys end. */
int x1_sefLerpVector(const SefKey5 *keys, void *state_data) {
    SefProgressState *state = state_data;
    const SefKey5 *key;
    Vector4 *vector = &state->vector.floats;
    short start_frame;
    short end_frame;

    key = keys + state->x1_cursor.key_index;
    if (key[1].end_frame == 1024) {
        return 0;
    }

    key = sefProgressKey5(keys, &state->x1_cursor);
    start_frame = key->end_frame;
    end_frame = key[1].end_frame;
    if (start_frame != end_frame) {
        float factor = zgs_console_div((float)(state->x1_cursor.frame - start_frame), (float)(end_frame - start_frame));
        const SefKey5 *next_key = key + 1;

        *vector = sefLerpWords(x1_doubleword_load(key) >> 16, x1_doubleword_load(next_key) >> 16, factor);
        vector->w = 1.0f;
    } else {
        sefLerpVectorA(key, vector);
    }
    return 1;
}

/* Runs sefLerpVector, then scales the vector of the state by 0.1. */
static int sefLerpVectorSC(const SefKey5 *keys, SefProgressState *state) {
    int status = x1_sefLerpVector(keys, state);
    float scale = effect_scale_literal_0_1;

    if (status != 0) {
        state->vector.floats = zgs_vec_scale_xyz(state->vector.floats, scale);
    }

    return status;
}

/* Widens four signed 16-bit words at keys to four 32-bit integers at vector. These are
 * integers, not floats. */
void x1_sefLerpIVectorA(const void *keys, void *vector) {
    x1_quadword zero = {0, 0};
    x1_quadword source = {x1_doubleword_load(keys), 0};
    x1_quadword sign = x1_quadword_pcgth(zero, source);

    x1_quadword_store(vector, x1_quadword_pextlh(sign, source));
}

/* Interpolates the integer key vector at the cursor into state->vector. The fourth lane
 * receives the jump word of the next key. */
void x1_sefLerpIVector(const SefKey5 *keys, SefProgressState *state) {
    const SefKey5 *key = keys + state->x1_cursor.key_index;
    Vector4 *vector = &state->vector.floats;
    short start_frame;
    short end_frame;
    float factor;
    const SefKey5 *next_key;

    if (key[1].end_frame == 1024) {
        return;
    }

    key = sefProgressKey5(keys, &state->x1_cursor);
    start_frame = key->end_frame;
    end_frame = key[1].end_frame;
    if (start_frame != end_frame) {
        factor = zgs_console_div((float)(state->x1_cursor.frame - start_frame), (float)(end_frame - start_frame));
        next_key = key + 1;

        sefStoreFixed(vector,
                      sefLerpWords(x1_doubleword_load(key->vector), x1_doubleword_load(next_key->vector), factor));
        return;
    }
    x1_sefLerpIVectorA(key->vector, vector);
}

/* Scalar form of sefLerpIVector: fills state->vector.ints, storing the negated jump index in ints[3]. */
void x1_sefLerpIVector2(const SefKey5 *keys, SefProgressState *state) {
    const SefKey5 *key = keys + state->x1_cursor.key_index;
    SefIntFloatVector *vector = &state->vector;
    int start_frame;
    int end_frame;
    int factor;

    if (key[1].end_frame != 1024) {
        key = sefProgressKey5(keys, &state->x1_cursor);
        start_frame = key->end_frame;
        end_frame = key[1].end_frame;
        if (start_frame != end_frame) {
            factor = ((state->x1_cursor.frame - start_frame) << 16) / (end_frame - start_frame);
            vector->ints[0] = (((key[1].vector[0] - key->vector[0]) * factor) >> 16) + key->vector[0];
            vector->ints[1] = (((key[1].vector[1] - key->vector[1]) * factor) >> 16) + key->vector[1];
            vector->ints[2] = (((key[1].vector[2] - key->vector[2]) * factor) >> 16) + key->vector[2];
            vector->ints[3] = -((((key[1].jump - key->jump) * factor) >> 16) + key->jump);
            return;
        }
    }
    vector->ints[0] = key->vector[0];
    vector->ints[1] = key->vector[1];
    vector->ints[2] = key->vector[2];
    vector->ints[3] = -key->jump;
}

/* Interpolates a float value from the SefKey3 keys into state->value. Key values are in hundredths. */
void x1_sefLerpFloat(const SefKey3 *keys, SefFloatProgressState *state) {
    const SefKey3 *key;
    float fraction;

    key = &keys[state->x1_cursor.key_index];
    if (key[1].frame != 1024) {
        sefProgressKey3(keys, &state->x1_cursor);
        key = &keys[state->x1_cursor.key_index];
        if (key->frame != key[1].frame) {
            fraction =
                zgs_console_div((float)(state->x1_cursor.frame - key->frame), (float)(key[1].frame - key->frame));
            state->value = ((float)(key[1].value - key->value) * fraction + (float)key->value) * 0.01f;
            return;
        }
    }
    state->value = (float)key->value * 0.01f;
}

/* Interpolates an integer value from the SefKey3 keys into state->value. */
void x1_sefLerpInt(const SefKey3 *keys, SefIntegerProgressState *state) {
    const SefKey3 *key;
    int frame_delta;
    int frame_offset;
    int key_index;
    float fraction;

    key = &keys[state->x1_cursor.key_index];
    if (key->frame == 1024) {
        state->value = key->value;
    } else if (key[1].frame == 1024) {
        state->value = key->value;
    } else {
        sefProgressKey3(keys, &state->x1_cursor);
        key_index = state->x1_cursor.key_index;
        key = &keys[key_index];
        if (key->frame != key[1].frame) {
            frame_delta = key[1].frame - key->frame;
            frame_offset = state->x1_cursor.frame - key->frame;
            fraction = zgs_console_div((float)frame_offset, (float)frame_delta);
            state->value = (short)(int)((float)(key[1].value - key->value) * fraction + (float)key->value);
        } else {
            state->value = key->value;
        }
    }
}

static void sefProgressInt(const SefKey3 *keys, SefIntegerProgressState *state) {
    sefProgressKey3(keys, &state->x1_cursor);
    state->value = keys[state->x1_cursor.key_index].value;
}

/* Whether x, y or z of a vector has a bit set. A negative zero counts as set. */
static inline int sefIsNonZeroVector(const Vector4 *vector) {
    return (zgs_vec_float_bits(vector->x) | zgs_vec_float_bits(vector->y) | zgs_vec_float_bits(vector->z)) != 0;
}

/*
 * Sets matrix to the actor's joint matrix for accessory joint index + 8. When
 * that matrix is empty it falls back to the actor's transform, and to the
 * identity when there is no actor.
 */
void x1_sefGetMotionNullMatrix(Matrix4 *matrix, Actor *x1_actor, int index) {
    int joint;

    if (x1_actor != 0) {
        joint = x1_ACT_jointGetAccessories(x1_actor, index + 8);
        if (joint >= 0 && x1_actor->jointMatrices != 0) {
            QuadwordCopyMatrixT0(matrix, &((Matrix4 *)x1_actor->jointMatrices)[joint]);
            if (sefIsNonZeroVector((const Vector4 *)(*matrix)[3])) {
                return;
            }
        }
        x1_sefCalcRotTransSMatrix(&x1_actor->rotation, &x1_actor->position, &x1_actor->scale, matrix);
        return;
    }
    zgs_vec_identity(*matrix);
}

/* Sets position to the translation of the actor's null joint index (accessory joint index + 8), or to y = 20 when the
 * joint is missing. */
void x1_sefGetNullPosition(Vector4 *position, Actor *x1_actor, unsigned int index, int flag) {
    int joint;
    Matrix4 *matrices;

    (void)flag;
    if (x1_actor != 0 && index < 16) {
        joint = x1_ACT_jointGetAccessories(x1_actor, index + 8);
        matrices = x1_actor->jointMatrices;
        if (joint < 0 || matrices == 0) {
            position->y = 20.0f;
        } else {
            QuadwordCopyT0(position, matrices[joint][3]);
        }
    }
}

/* Like sefGetNullPosition, but takes the accessory joint index directly, with y = 20 when the joint is missing. */
void x1_sefGetWeaponPosition(Vector4 *position, Actor *x1_actor, unsigned int index) {
    int joint;
    Matrix4 *matrices;

    if (x1_actor != 0 && index < 8) {
        joint = x1_ACT_jointGetAccessories(x1_actor, index);
        matrices = x1_actor->jointMatrices;
        if (joint < 0 || matrices == 0) {
            position->y = 20.0f;
        } else {
            QuadwordCopyT0(position, matrices[joint][3]);
        }
    }
}

/*
 * Resolves the point code part to a position in position, then applies the
 * offset in source: through the matrix of the chosen block when there is one,
 * otherwise by plain addition. source is a vector of four floats.
 */
void x1_sefGetPoint(Vector4 *position, const unsigned char *source, int part) {
    SefBattleData *battle;
    Matrix4 *point_block = 0;
    Matrix4 *copy_base = 0;
    short has_source;
    Matrix4 point_copy;
    Vector4 offset;

    memcpy(&offset, source, sizeof(offset));
    has_source = (short)sefIsNonZeroVector(&offset);
    *position = zgs_vec_origin();
    battle = &_battleData;

    if ((battle->flags & 2) != 0) {
        if ((unsigned int)(part - SEF_POINT_CASTER_NULL) < SEF_POINT_NULL_COUNT) {
            part += SEF_POINT_NULL_ALT_OFFSET;
        }
    }
    if (part == SEF_POINT_DAMAGE_NULL) {
        part = (battle->request.size >= 2) ? SEF_TARGET_DAMAGE_NULL_A : SEF_TARGET_DAMAGE_NULL_B;
    }

    /* Choose the matrix block for the point code, or fill position directly. */
    if (part < 4 || part == SEF_POINT_CASTER_ALT) {
    } else if (part == SEF_POINT_CASTER) {
        if (battle->request.source != 0) {
            point_block = &battle->casterMatrix;
        }
    } else if (part == SEF_POINT_TARGET) {
        if (battle->request.target != 0) {
            point_block = &battle->targetMatrix;
        }
    } else if ((part & SEF_POINT_CASTER_BIT) != 0) {
        x1_sefGetNullPosition(position, battle->request.source, part - SEF_POINT_CASTER_NULL, 1);
        copy_base = &battle->casterMatrix;
    } else if ((part & SEF_POINT_TARGET_BIT) != 0) {
        x1_sefGetNullPosition(position, battle->request.target, part - SEF_POINT_TARGET_NULL, 0);
        copy_base = &battle->targetMatrix;
    } else if ((part & 0x1000) != 0) {
    } else if (part == SEF_POINT_PARENT) {
        SefParticle *parent = sefParentParticle();

        if (parent != 0) {
            QuadwordCopyT0(position, &parent->position);
        }
    } else if ((part & SEF_POINT_WEAPON_BIT) != 0) {
        /* The parent of the request is the weapon's actor here. */
        x1_sefGetWeaponPosition(position, (Actor *)battle->request.parent, part - SEF_POINT_WEAPON);
        copy_base = &battle->casterMatrix;
    } else if (part == SEF_POINT_VECTOR) {
        QuadwordCopyT0(position, &_battleActor->center);
    } else if ((part & SEF_POINT_ALT_BIT) != 0) {
        x1_sefGetNullPosition(position, battle->request.source, part - SEF_POINT_CASTER_NULL_ALT, 1);
        x1_MMathApplyMatrix(position, battle->casterMatrix, position);
    }

    /* A null of an actor: the rotation of the actor's block with the null's position. */
    if (copy_base != 0) {
        x1_quadword_store(point_copy[0], x1_quadword_load((*copy_base)[0]));
        x1_quadword_store(point_copy[1], x1_quadword_load((*copy_base)[1]));
        x1_quadword_store(point_copy[2], x1_quadword_load((*copy_base)[2]));
        x1_quadword_store(point_copy[3], x1_quadword_load(position));
        point_block = &point_copy;
    }

    /* Apply the offset through the chosen block, or add it to position. */
    if (point_block) {
        if (has_source) {
            x1_MMathApplyMatrix(position, point_block, &offset);
        } else {
            QuadwordCopyT0(position, (*point_block)[3]);
        }
    } else {
        *position = zgs_vec_add_xyz(*position, offset);
    }
}

void x1_sefGetPosition(Vector4 *position, void *source, int mode) {
    const unsigned char *point = source;

    if (point == 0) {
        point = (const unsigned char *)&_zeroPos_004CBF00;
    }
    x1_sefGetPoint(position, point, mode);
    position->w = 1.0f;
}

/* Random point on a circle of the given radius in the XZ plane, with y = 0. */
static void sefGetCirclePos(Vector4 *pos, float radius) {
    float angle = sefRandf() * 360.0f * circle_angle_scale_literal;
    float x_unit;
    float z_unit;

    x_unit = zgs_vec_cos(angle);
    pos->x = x_unit * radius;

    z_unit = zgs_vec_sin(angle);

    pos->y = 0.0f;
    pos->w = 1.0f;
    pos->z = z_unit * radius;
}

/* The reciprocal of the length of x, y and z of v: the root, moved through a sum with zero,
 * then one divided by it. */
static float sefInverseLength(Vector4 v) {
    float length = 0.0f + zgs_vec_root(zgs_vec_dot_xyz(v, v));

    return zgs_vec_quotient(1.0f, length);
}

/* Random point on a sphere of the given radius, built from three random components. */
static void sefGetSpherePos(Vector4 *position, float radius) {
    int random_vector[4];
    unsigned int seed_1;
    unsigned int seed_2;
    unsigned int seed_3;
    float component_center;
    Vector4 centered;
    Vector4 unit;

    component_center = 16384.0f;
    seed_1 = sefRandSeed * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
    seed_2 = seed_1 * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
    seed_3 = seed_2 * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
    sefRandSeed = seed_3;
    random_vector[0] = (seed_1 >> 16) & SEF_RAND_MASK;
    random_vector[1] = (seed_2 >> 16) & SEF_RAND_MASK;
    random_vector[2] = (seed_3 >> 16) & SEF_RAND_MASK;
    random_vector[3] = 0;

    /* The three components around the centre of their range, normalised, times the radius. */
    centered = sefIntsToFloats(random_vector);
    centered = zgs_vec_make(centered.x - component_center, centered.y - component_center, centered.z - component_center,
                           centered.w);
    unit = zgs_vec_with_w(zgs_vec_scale_xyz(centered, sefInverseLength(centered)), 1.0f);
    *position = zgs_vec_scale_xyz(unit, radius);
}

/* Random point in the box spanned by extent, from the base upward, scaled by 0.1. */
void x1_sefGetCubePosBtm(Vector4 *pos, const int *extent) {
    Vector4 extent_vector;
    Vector4 random_vector;
    Vector4 *random_position;
    unsigned int seed_1;
    unsigned int seed_2;
    unsigned int seed_3;
    int random_x;
    int random_y;
    int random_z;
    float random_scale;
    float final_scale;
    float half_scale;

    extent_vector = sefIntsToFloats(extent);
    random_vector.w = 0.0f;
    random_position = &random_vector;

    random_scale = 3.051851e-05f;
    seed_1 = sefRandSeed * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
    seed_2 = seed_1 * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
    seed_3 = seed_2 * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
    sefRandSeed = seed_3;
    random_x = (seed_1 >> 16) & SEF_RAND_MASK;
    random_y = (seed_2 >> 16) & SEF_RAND_MASK;
    random_z = (seed_3 >> 16) & SEF_RAND_MASK;
    random_vector.x = (float)random_x * random_scale;
    random_vector.y = (float)random_y * random_scale;
    random_vector.z = (float)random_z * random_scale;

    *random_position = zgs_vec_mul_xyz(*random_position, extent_vector);
    extent_vector.y = 0.0f;

    half_scale = 0.5f;
    extent_vector = zgs_vec_scale_xyz(extent_vector, half_scale);

    *random_position = zgs_vec_sub_xyz(*random_position, extent_vector);

    final_scale = 0.1f;
    *pos = zgs_vec_scale_xyz(*random_position, final_scale);
}

static void sefGetCubePosTop(Vector4 *pos, const int *extent) {
    x1_sefGetCubePosBtm(pos, extent);
    pos->y = -pos->y;
}

/* Random point in the box spanned by extent, centred on the origin, scaled by 0.1. */
static void sefGetCubePos(Vector4 *pos, const int *extent) {
    Vector4 extent_vector;
    Vector4 random_vector;
    unsigned int seed_1;
    unsigned int seed_2;
    unsigned int seed_3;
    int random_x;
    int random_y;
    int random_z;
    float random_scale;
    float final_scale;
    float half_scale;

    extent_vector = sefIntsToFloats(extent);
    random_vector.w = 0.0f;

    random_scale = 3.051851e-05f;
    seed_1 = sefRandSeed * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
    seed_2 = seed_1 * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
    seed_3 = seed_2 * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
    sefRandSeed = seed_3;
    random_x = (seed_1 >> 16) & SEF_RAND_MASK;
    random_y = (seed_2 >> 16) & SEF_RAND_MASK;
    random_z = (seed_3 >> 16) & SEF_RAND_MASK;
    random_vector.x = (float)random_x * random_scale;
    random_vector.y = (float)random_y * random_scale;
    random_vector.z = (float)random_z * random_scale;

    random_vector = zgs_vec_mul_xyz(random_vector, extent_vector);

    half_scale = 0.5f;
    extent_vector = zgs_vec_scale_xyz(extent_vector, half_scale);

    random_vector = zgs_vec_sub_xyz(random_vector, extent_vector);

    final_scale = 0.1f;
    *pos = zgs_vec_scale_xyz(random_vector, final_scale);
}

/*
 * Places position inside the shape selected by index: 0 a sphere, 1 a sphere's
 * surface, 2 a cube, 3 the cube's top, 4 its bottom, 5 a rotated circle and 6 a
 * circle with a random height. The sizes come from offsets. An unknown index
 * traces an error.
 */
static void sefGetOfsRange(Vector4 *position, const int *offsets, int index) {
    *position = zgs_vec_origin();

    if (index == 0) {
        float radius;

        if (!offsets[0]) {
            return;
        }
        radius = (float)offsets[0] * x1_offsetRadiusScale;
        sefGetSpherePos(position, radius * sefRandf());
        return;
    }
    if (index == 1) {
        if (!offsets[0]) {
            return;
        }
        sefGetSpherePos(position, (float)offsets[0] * x1_spherePosScale);
        return;
    }
    if (index == 2) {
        sefGetCubePos(position, offsets);
        return;
    }
    if (index == 3) {
        sefGetCubePosTop(position, offsets);
        return;
    }
    if (index == 4) {
        x1_sefGetCubePosBtm(position, offsets);
        return;
    }
    if (index == 5) {
        Matrix4 rotation;
        Vector4 circle_position;

        sefGetCirclePos(&circle_position, (float)offsets[0] * x1_circlePosScale);
        zgs_vec_identity(rotation);

        if (offsets[1] != 0) {
            x1_MMathRotateMatrixX(&rotation, &rotation, (float)offsets[1] * x1_rotateXDegToRad);
        }
        if (offsets[2] != 0) {
            x1_MMathRotateMatrixZ(&rotation, &rotation, (float)offsets[2] * x1_rotateZDegToRad);
        }
        x1_MMathApplyMatrix(position, &rotation, &circle_position);
        return;
    }
    if (index == 6) {
        unsigned int seed = sefRandSeed * SEF_RAND_MULTIPLIER;
        float range = (float)offsets[0];
        int sample;

        seed += SEF_RAND_INCREMENT;
        sample = (seed >> 16) & SEF_RAND_MASK;
        sefRandSeed = seed;
        sefGetCirclePos(position, (float)sample * x1_invShortMax * range * x1_offsetYScale);
        position->y = sefRandf() * (float)offsets[1] * x1_offsetYScale;
        return;
    }
    x1_tracePrint(x1_badRangeParamFormat, index);
}

/* a * s - b * t and a * s + b * t on all four lanes, each product rounded on its own. */
static Vector4 sefMulSub(Vector4 a, float s, Vector4 b, float t) {
    return zgs_vec_make(a.x * s - b.x * t, a.y * s - b.y * t, a.z * s - b.z * t, a.w * s - b.w * t);
}

static Vector4 sefMulAdd(Vector4 a, float s, Vector4 b, float t) {
    return zgs_vec_make(a.x * s + b.x * t, a.y * s + b.y * t, a.z * s + b.z * t, a.w * s + b.w * t);
}

/*
 * Builds in dest the rotation that points along dir, from the yaw and pitch angles of
 * dir: the yaw turns the unit rows of x and z, the pitch then turns the unit row of y and
 * the turned z row. Row 3 is the origin. The rows are computed whole from the unit rows, so
 * their zero lanes are products with zero (signed zeros as the original gave them).
 */
static void sefGetDirMatrix(Matrix4 *dest, Vector4 *dir) {
    Vector4 source = *dir;
    Vector4 flipped;
    Vector4 angle = zgs_vec_origin();
    float xz_length;
    float pitch_cos;
    float yaw_cos;
    float pitch_sin;
    float yaw_sin;
    Vector4 unit_x = zgs_vec_make(1.0f, 0.0f, 0.0f, 0.0f);
    Vector4 unit_y = zgs_vec_make(0.0f, 1.0f, 0.0f, 0.0f);
    Vector4 unit_z = zgs_vec_make(0.0f, 0.0f, 1.0f, 0.0f);
    Vector4 row_x;
    Vector4 turned_z;

    /* x and z negated (subtracted from zero), y kept. Lane w of the original's vector was a
     * register lane left by earlier code: nothing reads it, so the port keeps source.w. */
    flipped = zgs_vec_make(0.0f - source.x, source.y, 0.0f - source.z, source.w);
    angle.y = x1_srsAtan2(flipped.x, flipped.z);
    xz_length = 0.0f + zgs_vec_root(flipped.x * flipped.x + flipped.z * flipped.z);
    angle.x = x1_srsAtan2(flipped.y, xz_length);

    pitch_cos = 0.0f + zgs_vec_cos(0.0f + angle.x);
    yaw_cos = 0.0f + zgs_vec_cos(0.0f + angle.y);
    pitch_sin = 0.0f + zgs_vec_sin(0.0f + angle.x);
    yaw_sin = 0.0f + zgs_vec_sin(0.0f + angle.y);

    row_x = sefMulSub(unit_x, yaw_cos, unit_z, yaw_sin);
    turned_z = sefMulAdd(unit_z, yaw_cos, unit_x, yaw_sin);
    zgs_vec_set_row(*dest, 0, row_x);
    zgs_vec_set_row(*dest, 1, sefMulAdd(unit_y, pitch_cos, turned_z, pitch_sin));
    zgs_vec_set_row(*dest, 2, sefMulSub(turned_z, pitch_cos, unit_y, pitch_sin));
    zgs_vec_set_row(*dest, 3, zgs_vec_origin());
}

/* Builds in dest the direction matrix for the vector source_a - source_b. */
void x1_sefGetVecMatrix(Matrix4 *dest, Vector4 *source_a, Vector4 *source_b) {
    Vector4 dir;

    dir = zgs_vec_sub_xyz(*source_a, *source_b);
    sefGetDirMatrix(dest, &dir);
}

/* Turns source by matrix, the direction matrix sefGetDirMatrix has just built, with z
 * negated (subtracted from zero) first. The original kept the matrix rows in registers
 * between the two functions. */
static void sefGetDirVector(const Matrix4 *matrix, Vector4 *dest, const Vector4 *source) {
    Vector4 v = *source;

    v.z = 0.0f - v.z;
    *dest = zgs_vec_apply(*matrix, v);
}

static void sefGetStartPos(Vector4 *position, SefLineData *line) {
    sefGetOfsRange(position, line->startVolume.vector.ints, line->global.startVolume->shape);
    *position = zgs_vec_add_xyz(line->position, *position);
}

static void sefGetTargetPos(Vector4 *position, SefLineData *line) {
    sefGetOfsRange(position, line->targetVolume.vector.ints, line->global.targetVolume->shape);
    *position = zgs_vec_add_xyz(line->targetPosition, *position);
}

/* Writes the speed of the particle to position. mode picks the direction source. */
static void sefGetSpeed(Vector4 *position, SefParticle *particle, int mode, int option) {
    Vector4 vector;
    Vector4 *source;
    SefParticle *parent;
    float speed;
    Vector4 *out;

    source = &particle->directionTrack.vector.floats;
    speed = particle->speedTrack.value + particle->randomSpeed;
    out = position;
    if (0.0f == speed) {
        *out = zgs_vec_origin();
        return;
    }

    if (option != 0 && mode != 0) {
        x1_MMathSpecialVectorSub(&vector, source, source, (float)option);
    } else {
        QuadwordCopyT0(&vector, source);
    }

    if (mode >= 5) {
        x1_sefGetVecMatrix(&particle->localMatrix, &particle->targetPosition, &particle->position);
        sefGetDirVector(&particle->localMatrix, &vector, &vector);
    } else {
        if (mode == 4) {
            parent = sefParentParticle();
            if (parent != 0) {
                sefGetDirMatrix(&particle->localMatrix, &parent->direction);
                sefGetDirVector(&particle->localMatrix, &vector, &vector);
            }
        } else if (mode == 3) {
            speed = 10.0f * speed;
        } else if (mode == 1) {
            if (_battleData.request.source != 0) {
                x1_MMathApplyMatrix(&vector, _battleData.casterMatrix, &vector);
            }
        }
    }

    /* The direction is kept as it is, the speed goes to the caller scaled. */
    particle->direction = vector;
    *out = zgs_vec_scale_xyz(vector, speed);
}

/*
 * Advances one particle by a frame: adds its speed while it is not flagged,
 * applies gravity and the offset, and bounces it off the _height plane when
 * _colision is set. arg0 is the particle, arg1 the global tracks of its line
 * and arg2 the value of the line's move track.
 */
void x1_sefMoveParticle(void *arg0, void *arg1, int arg2) {
    SefParticle *particle = arg0;
    const SefLineGlobalKeys *global = arg1;
    Vector4 speed = {0.0f, 0.0f, 0.0f, 0.0f};
    int target;

    target = global->direction->head[0];
    if (target == SEF_POINT_DAMAGE_NULL) {
        target = (_battleData.request.size >= 2) ? SEF_TARGET_DAMAGE_NULL_A : SEF_TARGET_DAMAGE_NULL_B;
    }
    if (_battleData.attached != 0) {
        if ((unsigned int)(target - SEF_POINT_CASTER_NULL) < SEF_POINT_NULL_COUNT) {
            target += SEF_POINT_NULL_ALT_OFFSET;
        }
        if ((_nowScheduler->flags & 0x1400) == 0x1000) {
            QuadwordCopyMatrixT0(&particle->parentMatrix, &_battleData.parentMatrix);
            particle->parentScale = _battleData.parentScale;
        }
    }

    if (particle->collided == 0) {
        sefGetSpeed(&speed, particle, target, arg2);
        particle->position = zgs_vec_add_xyz(particle->position, speed);
    }
    particle->drift.y = particle->drift.y - _gravity;
    particle->position = zgs_vec_add_xyz(particle->position, particle->drift);
    if (_colision != 0.0f) {
        if (particle->position.y <= _height) {
            float colision;
            if (particle->collided == 0) {
                particle->drift = zgs_vec_add_xyz(speed, particle->drift);
            }
            particle->collided = 1;
            colision = _colision;
            particle->position.y = _height;
            particle->drift = zgs_vec_scale_xyz(particle->drift, colision);
            if (particle->drift.y < 0.0f) {
                particle->drift.y = -particle->drift.y;
            }
        }
    }
}

/*
 * Builds the particle's localMatrix for the point code target, then multiplies in
 * baseMatrix when the rotation of the particle is not zero. The matrix comes from
 * the parent particle's direction, a copy of baseMatrix, a direction toward
 * the target, a direction toward the line's point, or the identity.
 */
static void sefCalcLocalMatrix(SefParticle *record, int target, int previous_target) {
    SefBattleData *battle = &_battleData;
    int in_battle = battle->attached;

    target &= ~SEF_POINT_FLAG_MASK;
    if (in_battle != 0 && (unsigned int)(target - SEF_POINT_CASTER_NULL) < SEF_POINT_NULL_COUNT) {
        target += SEF_POINT_NULL_ALT_OFFSET;
    }
    if (target == SEF_POINT_DAMAGE_NULL) {
        target = (battle->request.size >= 2) ? SEF_TARGET_DAMAGE_NULL_A : SEF_TARGET_DAMAGE_NULL_B;
    }

    if (target == SEF_POINT_PARENT) {
        SefParticle *parent = sefParentParticle();

        if (parent != 0 && target != previous_target) {
            sefGetDirMatrix(&record->localMatrix, &parent->direction);
        }
    } else if (target == 1) {
        /* The base matrix becomes the local one. */
        QuadwordCopyMatrixT0(&record->localMatrix, &record->baseMatrix);
        return;
    } else if (in_battle != 0 && (target & SEF_POINT_TARGET_BIT) != 0) {
        Vector4 direction;

        direction = zgs_vec_add_xyz(record->position, _nowScheduler->position);
        x1_sefGetVecMatrix(&record->localMatrix, &battle->pointVector, &direction);
    } else if (target >= SEF_POINT_VECTOR) {
        x1_sefGetVecMatrix(&record->localMatrix, &battle->pointVector, &record->position);
    } else {
        zgs_vec_identity(record->localMatrix);
    }

    /* x and y are tested by their bits, z as a number. */
    if ((zgs_vec_float_bits(record->rotationSum.x) | zgs_vec_float_bits(record->rotationSum.y)) != 0 ||
        record->rotationSum.z != 0.0f) {
        x1_MMathMulMatrix(&record->localMatrix, &record->localMatrix, &record->baseMatrix);
    }
}

/* Multiplies x, y and z of a vector by the factor from degrees to radians, in place. */
static void sefDegreesToRadians(Vector4 *vector) {
    *vector = zgs_vec_scale_xyz(*vector, 0.017453292f);
}

/*
 * Converts the particle's rotation from degrees to radians in place, then sums
 * randomRotation and the rotation into rotationSum. When update is nonzero,
 * baseMatrix is rebuilt from the angles selected by flags: the XYZ rotation of
 * parentMatrix, or Y, Z and X rotations, or a YXZ or XYZ rotation of the sum.
 * update == 0 stops after the sum.
 */
static void sefCalcRotChange(SefParticle *particle, int flags, int update) {
    Vector4 *rotation = &particle->rotationTrack.vector.floats;

    sefDegreesToRadians(rotation);

    particle->rotationSum = zgs_vec_add_xyz(particle->randomRotation, *rotation);

    if (update == 0) {
        return;
    }

    if ((flags & 0xffff1fff) == 1) {
        if (flags & 0x4000) {
            x1_MMathRotateMatrixY(&particle->baseMatrix, (Matrix4 *)0, particle->rotationSum.y);
            x1_MMathRotateMatrixZ(&particle->baseMatrix, &particle->baseMatrix, particle->rotationSum.z);
            x1_MMathRotateMatrixX(&particle->baseMatrix, &particle->baseMatrix, particle->rotationSum.x);
        } else {
            x1_MMathRotateMatrixXYZ(&particle->baseMatrix, &particle->parentMatrix, rotation);
        }
        return;
    }

    if ((flags & 0x6000) == 0) {
        x1_MMathRotateMatrixYXZ(&particle->baseMatrix, (Matrix4 *)0, &particle->rotationSum);
        return;
    }

    if (flags & 0x4000) {
        x1_MMathRotateMatrixY(&particle->baseMatrix, (Matrix4 *)0, particle->rotationSum.y);
        x1_MMathRotateMatrixZ(&particle->baseMatrix, &particle->baseMatrix, particle->rotationSum.z);
        x1_MMathRotateMatrixX(&particle->baseMatrix, &particle->baseMatrix, particle->rotationSum.x);
        return;
    }

    if (flags & 0x2000) {
        x1_MMathRotateMatrixXYZ(&particle->baseMatrix, (Matrix4 *)0, &particle->rotationSum);
        return;
    }
}

/* Steps the particles of a line by one frame. Returns the number of live particles. */
static int sefExecLineLocalData(SefLineData *line_data, unsigned short frame) {
    SefParticle *particle;
    short *handle_pointer;
    int active_count = 0;
    int add_light = 0;
    const SefKey5 *scale_keys = line_data->scaleKeys != 0 ? line_data->scaleKeys->keys : 0;
    const SefKey5 *rotation_keys = line_data->rotationKeys != 0 ? line_data->rotationKeys->keys : 0;
    const SefKey3 *speed_keys = line_data->global.speed->keys;
    const SefKey3 *alpha_keys = line_data->alphaKeys != 0 ? line_data->alphaKeys->keys : 0;
    const SefKey5 *direction_keys = line_data->global.direction->keys;
    int loop_mode = line_data->rotationKeys != 0 ? line_data->rotationKeys->head[0] : 0;
    /* The word in front of the rotation track belongs to it. */
    int previous_mode = line_data->rotationKeys != 0 ? ((const short *)line_data->rotationKeys)[-1] : 0;
    int update_parent;
    int update_scaled_size;
    int update_rotation;
    int index;
    int component_result;
    int point_part;
    short reverse_direction;
    Vector4 direction;
    float inverse_length;

    (void)frame;
    update_parent = (_nowScheduler->flags & 0x800) != 0 && (line_data->line_flags & 0x400) == 0;
    update_scaled_size = line_data->global.direction->head[0] != 3 && line_data->sizeKeys != 0;
    reverse_direction = _revDirZ;
    point_part = loop_mode & ~SEF_POINT_FLAG_MASK;
    if (point_part >= SEF_POINT_VECTOR) {
        x1_sefGetPoint(&_battleData.pointVector, (const unsigned char *)&_zeroPos_004CBF00, point_part);
    }

    index = 0;
    handle_pointer = line_data->particles;
    loop_mode = previous_mode != 0 ? loop_mode | 0x8000 : loop_mode;
    /* Step each particle slot in turn. A slot whose particle is done is released. */
    for (; index < SEF_LINE_PARTICLE_COUNT; index++, handle_pointer++) {
        short handle = *handle_pointer;
        if (handle >= 0) {
            particle = &_ptAlloc.records[handle];
            particle->age++;
            if (particle->age >= 1024) {
                particle->age = 1023;
            }
            if (particle->age <= particle->life) {
                /* A particle's first step gives it the values it is born with (its scale goes from
                 * 0 to the first key's): the pictures of that logic frame show them at once, as the
                 * original's picture does, and do not grow it from nothing, which left a light that
                 * renews its particle dark for the rest of that logic frame. */
                if (particle->age > 1) {
                    sefShowStartParticle(handle);
                } else {
                    sefShowParticles[handle].state = SEF_SHOW_NONE;
                }
                component_result = 0;
                update_rotation = particle->anim.renderType != 4 || previous_mode != 0;
                if (scale_keys != 0) {
                    x1_sefLerpIVector(scale_keys, &particle->scaleTrack);
                }
                if (rotation_keys != 0 && x1_sefLerpVector(rotation_keys, &particle->rotationTrack)) {
                    sefCalcRotChange(particle, loop_mode, update_rotation);
                }
                if (line_data->colorKeys != 0) {
                    x1_sefLerpIVector(line_data->colorKeys, &particle->colorTrack);
                }
                if (alpha_keys != 0) {
                    x1_sefLerpInt(alpha_keys, &particle->alphaTrack);
                }
                if (line_data->sizeKeys != 0 && x1_sefLerpVector(line_data->sizeKeys, &particle->sizeTrack) &&
                    update_scaled_size) {
                    particle->sizeTrack.vector.floats =
                        zgs_vec_scale_xyz(particle->sizeTrack.vector.floats, x1_particleSizeScale);
                }
                x1_sefLerpFloat(speed_keys, &particle->speedTrack);
                if (x1_sefLerpVector(direction_keys, &particle->directionTrack) && reverse_direction != 0) {
                    particle->directionTrack.vector.floats.z = -particle->directionTrack.vector.floats.z;
                }
                if (line_data->lightKeys != 0 && add_light == 0) {
                    x1_sefLerpIVector2(line_data->lightKeys, &particle->lightTrack);
                    if (particle->lightTrack.vector.ints[0] != 0 || particle->lightTrack.vector.ints[1] != 0 ||
                        particle->lightTrack.vector.ints[2] != 0) {
                        sefAddLightActor(&line_data->lightPosition, particle->lightTrack.vector.ints);
                        add_light = 1;
                    }
                }

                _nowParentLocal = particle->parentHandle;
                /* The scale is the scale track in 1/64 plus the random scale. The direction is
                 * normalised with w = 1 and stored after the image step, as the original did. */
                direction = particle->directionTrack.vector.floats;
                inverse_length = sefInverseLength(direction);
                particle->scale =
                    zgs_vec_add_xyz(particle->randomScale,
                                   zgs_vec_scale_xyz(sefIntsToFloats(particle->scaleTrack.vector.ints), 0.015625f));
                /* The colour of the colour track, with the alpha of the alpha track in the fourth word. */
                particle->color[0] = particle->colorTrack.vector.ints[0];
                particle->color[1] = particle->colorTrack.vector.ints[1];
                particle->color[2] = particle->colorTrack.vector.ints[2];
                particle->color[3] = particle->alphaTrack.value;
                sefAnimate(line_data, particle, particle->animTimer);
                particle->directionTrack.vector.floats =
                    zgs_vec_with_w(zgs_vec_scale_xyz(direction, inverse_length), 1.0f);
                if (line_data->moveKeys != 0) {
                    x1_sefLerpInt(line_data->moveKeys, &particle->moveTrack);
                    component_result = particle->moveTrack.value;
                }
                if (update_parent) {
                    particle->position = zgs_vec_add_xyz(particle->position, line_data->positionDelta);
                }
                x1_sefMoveParticle(particle, &line_data->global, component_result);
                if (update_rotation) {
                    sefCalcLocalMatrix(particle, loop_mode, line_data->global.direction->head[0]);
                }
                active_count++;
            } else {
                particle->life = 0;
                sefFreeLocalData(line_data, index);
            }
        }
    }
    return (_battleData.flags & 0x100) == 0 ? active_count : 1;
}

/* Returns the particle handle in slot index to the allocator and clears the slot. */
static int sefFreeLocalData(SefLineData *line, unsigned int index) {
    if (index < SEF_LINE_PARTICLE_COUNT) {
        sevFreePtAllocator(line->particles[index]);
        line->particles[index] = -1;
        return -1;
    }
    return (int)index;
}

/* Takes a free slot from the handle table, searching from the cursor, and gives it a particle handle. Returns the slot
 * or -1. */
static int sefAllocLocalData(SefLineData *data) {
    int index;
    int end;
    int handle;

    index = data->allocCursor;
    end = (index - 1) & (SEF_LINE_PARTICLE_COUNT - 1);
    for (; index != end; index = (index + 1) & (SEF_LINE_PARTICLE_COUNT - 1)) {
        if (data->particles[index] < 0) {
            break;
        }
    }
    if (index == end) {
        return -1;
    }
    handle = sevAllocPtAllocator();
    if (handle < 0) {
        return -1;
    }
    data->particles[index] = handle;
    data->allocCursor = (index + 1) & (SEF_LINE_PARTICLE_COUNT - 1);
    return index;
}

static void sefDestroyLocalData(SefLineData *data) {
    int index;

    for (index = 0; index < SEF_LINE_PARTICLE_COUNT; index++) {
        if (data->particles[index] >= 0) {
            sefFreeLocalData(data, index);
        }
    }
}

/* Random offset in [-range / 2, range / 2) for the range word, or 0 when the range is 0. */
static __inline__ float sefLineRandomOffset(const short *range_word) {
    int range = *range_word;
    unsigned int seed;
    int sample;

    if (range != 0) {
        seed = sefRandSeed * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
        sefRandSeed = seed;
        sample = (seed >> 16) & SEF_RAND_MASK;
        return (float)(sample % range - range / 2);
    }
    return 0.0f;
}

/* A place of the script table that a table entry names, or the stand-in when the entry is empty. */
static const void *sefTrackOr(const unsigned short *table, int index, const void *stand_in) {
    const void *track = x1_scGetImmPtrImmIdx2(_nowScriptAdr, table, index);

    return track != 0 ? track : stand_in;
}

/*
 * Initializes a line from its script header: the timers and the gravity,
 * collision and height inputs, the places of its tracks, a random origin
 * offset and the initial position.
 */
static void sefInitLineData(SefLineData *line_data, int start_time, int frame, const SefLineScriptHeader *line_script,
                            int link_index, int global_data_count, int has_line_flag) {
    const unsigned short *key_table;
    const unsigned short *line_table;
    const SefLineGlobalKeys *global;
    short gravity_input;
    short height_input;
    short collision_input;
    int source_mode;
    float vector_scale;

    key_table = x1_scGetImmPtrImmIdx2(_nowScriptAdr, line_script->table_indices, 0);
    line_table = x1_scGetImmPtrImmIdx2(_nowScriptAdr, line_script->table_indices, 1);
    gravity_input = line_script->gravity;
    collision_input = line_script->collision;
    height_input = line_script->height;

    memset(line_data, 0, sizeof(*line_data));
    memset(line_data->particles, -1, sizeof(line_data->particles));

    if (start_time == SEF_START_TIME_FINAL) {
        start_time = 0;
    }
    if (has_line_flag != 0) {
        line_data->line_flags = 0x401;
    } else {
        line_data->line_flags = 1;
    }

    line_data->timer = frame - start_time;
    line_data->link_index = link_index;
    line_data->start_time = start_time;
    line_data->loop_mode = frame;
    line_data->global_data_count = global_data_count;
    line_data->gravity = (float)gravity_input * x1_gravityScale;
    line_data->collision_progress = collision_input;
    line_data->height = (float)height_input * x1_heightScale;
    line_data->allocCursor = 0;
    line_data->local_result = 0;
    line_data->frame = 0;

    if (_nowScheduler->flags & SEF_SCHED_NO_ATTACH) {
        line_data->line_flags |= 0x400;
    }

    if (key_table != 0) {
        line_data->global.position = sefTrackOr(key_table, 0, sefEmptyTrack);
        line_data->global.startVolume = sefTrackOr(key_table, 1, sefEmptyVolume);
        line_data->global.target = sefTrackOr(key_table, 2, sefEmptyTrack);
        line_data->global.targetVolume = sefTrackOr(key_table, 3, sefEmptyVolume);
        line_data->global.direction = sefTrackOr(key_table, 4, sefEmptyTrack);
        line_data->global.speed = sefTrackOr(key_table, 5, sefEmptyScalarTrack);
        line_data->global.light = x1_scGetImmPtrImmIdx2(_nowScriptAdr, key_table, 6);
        line_data->global.emitCount = sefTrackOr(key_table, 7, sefEmptyKeys);
        line_data->global.emitInterval = sefTrackOr(key_table, 8, sefEmptyKeys);
        line_data->global.images = sefTrackOr(key_table, 9, sefEmptyImages);
    } else {
        line_data->global.position = (const SefTrack5 *)sefEmptyTrack;
        line_data->global.startVolume = (const SefVolumeTrack *)sefEmptyVolume;
        line_data->global.target = (const SefTrack5 *)sefEmptyTrack;
        line_data->global.targetVolume = (const SefVolumeTrack *)sefEmptyVolume;
        line_data->global.direction = (const SefTrack5 *)sefEmptyTrack;
        line_data->global.speed = (const SefTrack3 *)sefEmptyScalarTrack;
        line_data->global.light = 0;
        line_data->global.emitCount = (const SefKey3 *)sefEmptyKeys;
        line_data->global.emitInterval = (const SefKey3 *)sefEmptyKeys;
        line_data->global.images = (const SefAnimRecord *)sefEmptyImages;
    }
    if (line_table == 0) {
        line_table = (const unsigned short *)sefEmptyLocalTable;
    }
    global = &line_data->global;

    /* Random origin offset, from the range words of the position track. */
    line_data->originOffset.x = sefLineRandomOffset(&global->position->head[1]);
    line_data->originOffset.y = sefLineRandomOffset(&global->position->head[2]);
    line_data->originOffset.z = sefLineRandomOffset(&global->position->head[3]);

    /* A track of one constant key is evaluated here, once. */
    if (global->startVolume->keys[1].end_frame == SEF_KEY_END_CONSTANT) {
        x1_sefLerpIVectorA(global->startVolume->keys[0].vector, line_data->startVolume.vector.ints);
    }
    if (global->targetVolume->keys[1].end_frame == SEF_KEY_END_CONSTANT) {
        x1_sefLerpIVectorA(global->targetVolume->keys[0].vector, line_data->targetVolume.vector.ints);
    }

    if (global->position->keys[1].end_frame == SEF_KEY_END_CONSTANT) {
        sefLerpVectorA(&global->position->keys[0], &line_data->positionTrack.vector.floats);
        vector_scale = x1_globalPositionScale;
        line_data->positionTrack.vector.floats = zgs_vec_scale_xyz(line_data->positionTrack.vector.floats, vector_scale);
    }
    if (global->target->keys[1].end_frame == SEF_KEY_END_CONSTANT) {
        sefLerpVectorA(&global->target->keys[0], &line_data->targetTrack.vector.floats);
        vector_scale = x1_parentPositionScale;
        line_data->targetTrack.vector.floats = zgs_vec_scale_xyz(line_data->targetTrack.vector.floats, vector_scale);
    }
    if (global->light != 0 && global->light->keys[1].end_frame == SEF_KEY_END_CONSTANT) {
        sefLerpVectorA(&global->light->keys[0], &line_data->lightTrack.vector.floats);
        vector_scale = x1_positionSourceScale;
        line_data->lightTrack.vector.floats = zgs_vec_scale_xyz(line_data->lightTrack.vector.floats, vector_scale);
    }

    line_data->particleLife = line_table[0];
    line_data->particleLifeSpread = line_table[1];
    line_data->scaleKeys = x1_scGetImmPtrImmIdx2(_nowScriptAdr, line_table, 2);
    line_data->rotationKeys = x1_scGetImmPtrImmIdx2(_nowScriptAdr, line_table, 3);
    line_data->colorKeys = x1_scGetImmPtrImmIdx2(_nowScriptAdr, line_table, 4);
    line_data->alphaKeys = x1_scGetImmPtrImmIdx2(_nowScriptAdr, line_table, 5);
    line_data->sizeKeys = x1_scGetImmPtrImmIdx2(_nowScriptAdr, line_table, 6);
    line_data->moveKeys = x1_scGetImmPtrImmIdx2(_nowScriptAdr, line_table, 7);
    line_data->lightKeys = x1_scGetImmPtrImmIdx2(_nowScriptAdr, line_table, 8);

    sefAnalyzeAnim(line_data);

    /* Initial position, from the point code in the first word of the position track. */
    source_mode = global->position->head[0];
    if (source_mode != 4) {
        x1_sefGetPosition(&line_data->position, &line_data->positionTrack.vector.floats, source_mode);
    }
}

static int sefAllocLineData(void) {
    int line_index;

    for (line_index = 0; line_index < SEF_LINE_COUNT; line_index++) {
        if (_lineData[line_index].line_flags == 0) {
            _lineData[line_index].line_flags = 1;
            return line_index;
        }
    }
    return -1;
}

/* Releases the particles of a line and marks the line free. */
static void sefFreeLineData(int line_index) {
    if ((unsigned int)line_index < SEF_LINE_COUNT) {
        sefDestroyLocalData(&_lineData[line_index]);
        _lineData[line_index].line_flags = 0;
    }
}

/*
 * Fills the image entries of a line from the records of its image list: the mapper items
 * of each record's image and colour table, the half size of the image and the frame at
 * which the record ends. An entry whose items are missing is cleared. The line has room
 * for 32 entries and records behind them are only looked up.
 */
static void sefAnalyzeAnim(SefLineData *line) {
    const SefAnimRecord *records = line->global.images;
    int accumulated = 0;
    int index = 0;
    float scale;

    if (records->image_id <= 0) {
        return;
    }
    scale = x1_analyzeAnimScale;
    do {
        const SefImageItem *item_a;
        const SefImageItem *item_b;
        int type = _nowScheduler->mapperIndex;

        item_a = x1_svGetImageListItem(type, records[index].image_id);
        item_b = x1_svGetImageListItem(type, records[index].alt_image_id);
        if (item_a != 0 && item_b != 0) {
            /* The flag of the first record serves every entry. */
            int flag = records->flag;

            if (index < SEF_LINE_IMAGE_COUNT) {
                SefAnimBlock *block = &line->images[index];

                block->halfWidth = (float)item_a->width * scale;
                block->halfHeight = (float)item_a->height * scale;
                block->renderType = item_a->resource_kind;
                block->image = item_a;
                block->palette = item_b;
                accumulated = (records[index].time != 1024) ? accumulated + records[index].time : 1024;
                block->firstFlag = flag > 0;
                block->totalTime = (short)accumulated;
            }
        } else if (index < SEF_LINE_IMAGE_COUNT) {
            memset(&line->images[index], 0, sizeof(line->images[index]));
        }
        index++;
    } while (records[index].image_id > 0);
}

/*
 * Steps the image of a particle. A negative advance, or the rewind bit of the scheduler,
 * shows the first image of the line again. Otherwise advance is the particle's image
 * timer: when it reaches the end of the current record the record's jump picks the next
 * one. Returns 1 for a step to the next record, 4096 for a jump, 0 otherwise.
 */
static int sefAnimate(SefLineData *line, SefParticle *particle, int advance) {
    const SefAnimRecord *records = line->global.images;
    int key = particle->animIndex;
    const SefAnimRecord *current = records + key;
    int advanced = 0;
    int found = 0;
    int result = 0;
    unsigned int scan = (unsigned int)_battleData.flags;
    short value;
    unsigned short frame_bits;
    short first_frame;

    if (advance < 0 || (scan & 1) != 0) {
        particle->anim = line->images[0];
        particle->animIndex = 0;
        particle->animTimer = 0;
        return 0;
    }
    first_frame = current->time;
    frame_bits = current->time;
    if (first_frame == 1024) {
        return 0;
    }
    if ((scan & 8) != 0) {
        for (scan = key;; scan++, current = records + scan, frame_bits = current->time) {
            int scan_jump = current->jump;

            if ((short)frame_bits == 1024) {
                return 0;
            }
            if (scan_jump >= 0) {
                if (current[1].time == 1024) {
                    continue;
                }
                return 0;
            }
            particle->animIndex = scan;
            found = 1;
            break;
        }
    }
    if (found) {
        particle->animIndex++;
        result = 1;
        advanced = 1;
    } else {
        value = particle->anim.totalTime;
        if (advance >= value) {
            int jump = current->jump;

            if (jump >= 0) {
                particle->animIndex = jump;
                result = 4096;
                if (jump == 0) {
                    particle->animTimer = 0;
                } else if (jump <= SEF_LINE_IMAGE_COUNT) {
                    particle->animTimer = line->images[jump - 1].totalTime;
                }
            } else if (jump == -1) {
                if (current[1].time != 1024) {
                    particle->animIndex++;
                    result = 1;
                }
            } else if (jump == -2) {
                result = 0;
            } else {
                if (current[1].time == 1024) {
                    return 0;
                }
            }
            advanced = 1;
        }
    }
    if (advanced && (unsigned int)particle->animIndex < SEF_LINE_IMAGE_COUNT) {
        particle->anim = line->images[particle->animIndex];
    }
    particle->animTimer = particle->animTimer + 1;
    return result;
}

/*
 * Creates one particle of the line in a free slot, setting its start and target
 * positions, life, rotation, scale, colour and size from the line's tracks.
 * parentHandle is the particle of the parent line it is emitted for, or -1.
 * Returns the slot index, or -1 when no slot is free.
 */
int x1_sefCreateParticle(SefLineData *data, int parentHandle) {
    SefBattleData *battle;
    SefParticle *particle;
    const SefTrack5 *rotation_track;
    const SefTrack5 *scale_track;
    const SefTrack5 *direction_track;
    int key_flag;
    Vector4 spread;
    Vector4 jitter;
    int count;
    int index;
    int result;
    int update;
    short angle;
    short handle;
    unsigned int seed_1;
    unsigned int seed_2;
    unsigned int seed_3;
    float random_x;
    float random_y;
    float random_z;
    float uniform_jitter;

    index = sefAllocLocalData(data);
    result = -1;
    if (index >= 0) {
        handle = data->particles[index];
        particle = &_ptAlloc.records[handle];
        rotation_track = data->rotationKeys;
        scale_track = data->scaleKeys;
        direction_track = data->global.direction;

        memset(particle, 0, sizeof(*particle));
        sefGetStartPos(&particle->position, data);
        sefGetTargetPos(&particle->targetPosition, data);
        particle->age = 0;
        particle->life = data->particleLife;
        count = (short)data->particleLifeSpread;
        if (count > 0) {
            sefRandSeed = sefRandSeed * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
            particle->life += (short)((int)((sefRandSeed >> 16) & SEF_RAND_MASK) % count);
        }
        sefAnimate(data, particle, -1);

        if (rotation_track != 0) {
            spread.x = (float)rotation_track->head[1];
            spread.y = (float)rotation_track->head[2];
            spread.z = (float)rotation_track->head[3];
            spread.w = 0.0f;
            jitter.x = sefRandf();
            jitter.y = sefRandf();
            jitter.z = sefRandf();
            jitter.w = 0.0f;
            jitter = zgs_vec_mul_xyz(jitter, spread);
            spread = zgs_vec_scale_xyz(spread, 0.5f);
            particle->randomRotation = zgs_vec_sub_xyz(jitter, spread);
            particle->randomRotation = zgs_vec_scale_xyz(particle->randomRotation, x1_randomRotationDegToRad);
            battle = &_battleData;
            if (battle->attached != 0) {
                QuadwordCopyMatrixT0(&particle->parentMatrix, &battle->parentMatrix);
                particle->parentScale = battle->parentScale;
            } else if (rotation_track->head[0] == 1) {
                x1_MMathRotateMatrixYXZ(&particle->parentMatrix, 0, &particle->randomRotation);
            }
        }

        particle->randomSpeed = sefRandf() * (float)data->global.speed->head[0] * UNIFORM_SCALE_KEY_UNIT;
        particle->parentHandle = parentHandle;

        /* Scale: a flat default without a scale track, else the track's constant key. */
        if (scale_track == 0) {
            particle->scaleTrack.vector.ints[2] = 64;
            particle->scaleTrack.vector.ints[1] = 64;
            particle->scaleTrack.vector.ints[0] = 64;
        } else if (scale_track->keys[1].end_frame == 1024) {
            x1_sefLerpIVectorA(scale_track->keys[0].vector, particle->scaleTrack.vector.ints);
        }

        if (data->colorKeys != 0 && data->colorKeys[1].end_frame == 1024) {
            x1_sefLerpIVectorA(data->colorKeys[0].vector, particle->colorTrack.vector.ints);
        }

        if (direction_track->keys[1].end_frame == 1024) {
            sefLerpVectorA(&direction_track->keys[0], &particle->directionTrack.vector.floats);
            if (_revDirZ != 0) {
                particle->directionTrack.vector.floats.z = -particle->directionTrack.vector.floats.z;
            }
        }

        /* Size from the size track, in hundredths unless the direction mode is 3. */
        if (data->sizeKeys != 0 && data->sizeKeys[1].end_frame == 1024) {
            sefLerpVectorA(&data->sizeKeys[0], &particle->sizeTrack.vector.floats);
            if (direction_track->head[0] != 3) {
                particle->sizeTrack.vector.floats =
                    zgs_vec_scale_xyz(particle->sizeTrack.vector.floats, PARTICLE_SIZE_SCALE);
            }
        }

        if (rotation_track != 0 && rotation_track->keys[1].end_frame == 1024) {
            sefLerpVectorA(&rotation_track->keys[0], &particle->rotationTrack.vector.floats);
            update = 0;
            key_flag = ((const short *)rotation_track)[-1];
            angle = rotation_track->head[0];
            if (particle->anim.renderType != 4 || key_flag != 0) {
                update = 1;
            }
            sefCalcRotChange(particle, angle, update);
        }
        particle->rotationSum = zgs_vec_add_xyz(particle->randomRotation, particle->rotationTrack.vector.floats);

        if (data->alphaKeys != 0) {
            particle->blend = (unsigned char)data->alphaKeys->head[0];
        }

        particle->scale.w = 1.0f;
        particle->randomScale.w = 1.0f;
        /* Random scale: one random value per axis, or a single shared value. */
        if (scale_track != 0) {
            if (scale_track->head[3] == 0) {
                short range_x;
                short range_y;
                short range_z;
                float scale_k;
                range_x = scale_track->head[0];
                range_y = scale_track->head[1];
                range_z = scale_track->head[2];
                scale_k = INV_32768;
                seed_1 = sefRandSeed * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
                random_x = (float)(int)((seed_1 >> 16) & SEF_RAND_MASK);
                seed_2 = seed_1 * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
                random_y = (float)(int)((seed_2 >> 16) & SEF_RAND_MASK);
                seed_3 = seed_2 * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
                random_z = (float)(int)((seed_3 >> 16) & SEF_RAND_MASK);
                sefRandSeed = seed_3;
                particle->randomScale.x = random_x * (float)range_x * scale_k * 0.015625f;
                particle->randomScale.y = random_y * (float)range_y * scale_k * 0.015625f;
                particle->randomScale.z = random_z * (float)range_z * scale_k * 0.015625f;
            } else {
                short range;
                float rand_value;
                unsigned int seed;

                range = scale_track->head[0];
                seed = sefRandSeed * SEF_RAND_MULTIPLIER + SEF_RAND_INCREMENT;
                sefRandSeed = seed;
                rand_value = (float)(int)((seed >> 16) & SEF_RAND_MASK);
                uniform_jitter = rand_value * (float)range * RANDOM_JITTER_SCALE * 0.015625f;
                particle->randomScale.x = uniform_jitter;
                particle->randomScale.y = uniform_jitter;
                particle->randomScale.z = uniform_jitter;
            }
        }
        result = index;
    }
    return result;
}

/*
 * Moves the emitter and the place its particles go to, from the line's position
 * and target tracks, and emits particles once every emitInterval frames.
 */
static int sefExecLineGlobalData(SefLineData *line_data, int frame) {
    SefBattleData *battle;
    Vector4 initial_position;
    Matrix4 parent_matrix;
    int global_per_particle;
    int parent_per_particle;
    int particle_count;
    int emit_count;
    int count;
    int parent_line;
    short point_handle;
    unsigned int global_mode;
    int position_code = line_data->global.position->head[0];
    int target_code = line_data->global.target->head[0];

    particle_count = line_data->emitInterval.value;
    /* Point code 4, the parent particle, is resolved again for each live particle of the parent line. */
    global_per_particle = position_code == 4;
    parent_per_particle = target_code == 4;
    line_data->global_data_state = 0;
    if (particle_count <= 0) {
        return 1;
    }
    battle = &_battleData;
    if ((battle->flags & 0x100) != 0) {
        return 1;
    }
    global_mode = (unsigned short)position_code;
    if ((global_mode & 0x1000) && _nowScheduler != 0) {
        unsigned int scheduler_flags = _nowScheduler->flags;

        _nowScheduler->flags = scheduler_flags | 0x80;
        if (position_code >= 0x1001 && (battle->request.source != 0 || battle->casterUnit != 0)) {
            _nowScheduler->flags = scheduler_flags | 0x1080;
            x1_sefGetParentMatrix(_nowScheduler, (short)global_mode - 0x1000, &parent_matrix);
        }
    }
    QuadwordCopyT0(&initial_position, &line_data->position);
    if (!global_per_particle) {
        x1_sefGetPosition(&line_data->position, &line_data->positionTrack.vector.floats, position_code);
        line_data->position = zgs_vec_add_xyz(line_data->position, line_data->originOffset);
    }
    if (!parent_per_particle) {
        x1_sefGetPosition(&line_data->targetPosition, &line_data->targetTrack.vector.floats, target_code);
    }
    /* Emit on this frame: per live particle of the parent line, or emitCount particles without one. */
    if (frame % particle_count == 0) {
        emit_count = line_data->emitCount.value;
        if (_parentLine >= 0) {
            SefLineData *parent_data = &_lineData[_parentLine];

            for (parent_line = 0; parent_line < SEF_LINE_PARTICLE_COUNT; parent_line++) {
                point_handle = parent_data->particles[parent_line];
                if (point_handle >= 0) {
                    _nowParentLocal = point_handle;
                    if (global_per_particle) {
                        x1_sefGetPosition(&line_data->position, &line_data->positionTrack.vector.floats,
                                       position_code);
                        line_data->position = zgs_vec_add_xyz(line_data->position, line_data->originOffset);
                    }
                    if (parent_per_particle) {
                        x1_sefGetPosition(&line_data->targetPosition, &line_data->targetTrack.vector.floats,
                                       target_code);
                    }
                    if (emit_count > 0) {
                        count = emit_count;
                        do {
                            x1_sefCreateParticle(line_data, point_handle);
                        } while (--count != 0);
                    }
                }
            }
        } else {
            if (emit_count > 0) {
                parent_line = emit_count;
                do {
                    x1_sefCreateParticle(line_data, -1);
                } while (--parent_line != 0);
            }
        }
    }
    line_data->positionDelta = zgs_vec_sub_xyz(line_data->position, initial_position);
    return 1;
}

/* Runs one frame of a line. Returns 0 once the line has ended. */
static int sefExecLineData(SefLineData *line_data) {
    unsigned short frame = line_data->frame;

    line_data->global_result = -1;
    if (line_data->loop_mode != 0) {
        line_data->timer--;
        if (line_data->timer < 0 && (line_data->global_data_count == 0 || line_data->local_result == 0)) {
            line_data->timer = 0;
            return 0;
        }
    }
    if (line_data->timer < 0) {
        line_data->timer = -1;
    }

    _gravity = line_data->gravity;
    _height = line_data->height;
    _colision = (float)line_data->collision_progress * x1_collisionProgressScale;
    sefLerpVectorSC(line_data->global.position->keys, &line_data->positionTrack);
    sefLerpVectorSC(line_data->global.target->keys, &line_data->targetTrack);
    if (line_data->global.light != 0) {
        sefLerpVectorSC(line_data->global.light->keys, &line_data->lightTrack);
        x1_sefGetPosition(&line_data->lightPosition, &line_data->lightTrack.vector.floats,
                       line_data->global.light->head[0]);
    }
    x1_sefLerpIVector(line_data->global.startVolume->keys, &line_data->startVolume);
    x1_sefLerpIVector(line_data->global.targetVolume->keys, &line_data->targetVolume);
    sefProgressInt(line_data->global.emitCount, &line_data->emitCount);
    sefProgressInt(line_data->global.emitInterval, &line_data->emitInterval);

    if (line_data->timer < 0 || sefExecLineGlobalData(line_data, frame) != 0) {
        line_data->local_result = sefExecLineLocalData(line_data, frame);
        line_data->frame++;
        if (line_data->frame == SEF_LINE_FRAME_LIMIT) {
            if (line_data->loop_mode == 0) {
                line_data->frame -= line_data->emitInterval.value;
                if (line_data->frame == 0) {
                    line_data->frame = 1;
                }
            } else {
                line_data->frame = SEF_LINE_FRAME_LIMIT - 1;
            }
        }
    }
    return 1;
}

static void sefInitEffectData(EffectData *effect, int owner, const SefEffectCommand *commands, int effect_no,
                              int category) {
    memset(effect->lineHandles, -1, SEF_EFFECT_LINE_COUNT);
    effect->owner = owner;
    effect->commands = commands;
    effect->effect_no = (short)effect_no;
    effect->category = (short)category;
    effect->frame = 0;
    effect->flags = 0;
}

static void sefDestroyEffectData(EffectData *effect) {
    int index;

    if (effect->owner != SEF_SLOT_EMPTY) {
        for (index = 0; index < SEF_EFFECT_LINE_COUNT; index++) {
            sefFreeEffectData(effect, index);
        }
    }
    effect->owner = SEF_SLOT_EMPTY;
    effect->commands = 0;
}

static SefLineData *sefAllocEffectData(EffectData *effect) {
    int index = effect->flags;
    signed char *slot;
    int line_index;

    if ((unsigned int)index >= SEF_EFFECT_LINE_COUNT) {
        return 0;
    }
    slot = effect->lineHandles + index;
    if (*slot >= 0) {
        return 0;
    }
    line_index = sefAllocLineData();
    if (line_index < 0) {
        return 0;
    }
    *slot = line_index;
    effect->active = 1;
    effect->flags++;
    return &_lineData[line_index];
}

static void sefFreeEffectData(EffectData *effect, unsigned int index) {
    if (index < SEF_EFFECT_LINE_COUNT) {
        signed char *handle = &effect->lineHandles[index];

        if (*handle >= 0) {
            sefFreeLineData(*handle);
            *handle = -1;
        }
    }
}

static void sefCheckFinish(int effect_no, int condition) {
    (void)effect_no;
    if (condition & SEF_CATEGORY_FINISH) {
        _nowScheduler->flags |= SEF_SCHED_FINISHED;
    }
}

/*
 * Runs one frame of an effect slot: applies its signal and finish flags,
 * starts the commands that are due as lines, and steps its lines.
 * Returns 0 once the slot has ended.
 */
int x1_sefExecEffectData(EffectData *effect, int frame, short *active_count) {
    SefEffectRequest *battle;
    SefLineData *line;
    SefLineData *linked;
    int running;
    int index;
    int j;
    int link_index;
    unsigned int category_word;
    int category;
    short finish_condition;
    unsigned char battle_active;

    effect->frame = 0;
    if (effect->owner == SEF_SLOT_EMPTY) {
        return 0;
    }

    if (frame == (effect->category & SEF_CATEGORY_FRAME_MASK)) {
        if ((effect->active & 0x10) != 0) {
            X1_OVERLAY_CALL(1, x1_mapDispOn)(0);
        } else if ((effect->active & 0x20) != 0) {
            X1_OVERLAY_CALL(1, x1_mapDispOff)(0);
            _nowScheduler->flags |= 0x4000;
        }
    }

    if ((effect->category & SEF_CATEGORY_WAIT_SPECIAL) != 0) {
        if ((unsigned char)_battleData.request.special == 0) {
            sefDestroyEffectData(effect);
            effect->frame = 1;
            return 0;
        }
        if (*active_count != 0) {
            sefCheckFinish(frame, effect->category);
            effect->category = (short)frame;
            *active_count = 0;
        }
    }

    category = effect->category;
    finish_condition = category;
    if ((effect->category & (SEF_CATEGORY_HIT_SIGNAL | SEF_CATEGORY_SE_SIGNAL)) != 0 &&
        frame >= (category & SEF_CATEGORY_FRAME_MASK)) {
        battle = &_battleData.request;
        battle_active = (unsigned char)battle->special;
        sefCheckFinish(frame, finish_condition);
        if ((effect->category & SEF_CATEGORY_HIT_SIGNAL) != 0) {
            x1__hitSignal = 1;
            sefSetHitSignal(battle->target);
        }
        if ((effect->category & SEF_CATEGORY_SE_SIGNAL) != 0) {
            x1__seSignal = 1;
            sefSetSeSignal(battle->target);
        }
        if (battle_active == 0) {
            sefDestroyEffectData(effect);
            effect->frame = 1;
            return 0;
        }
        effect->category = (short)frame;
        *active_count = 0;
    }

    category_word = (unsigned short)effect->category;
    if ((category_word & (SEF_CATEGORY_HIT_SIGNAL | SEF_CATEGORY_WAIT_SPECIAL | SEF_CATEGORY_FINISH)) ==
            SEF_CATEGORY_FINISH &&
        frame == (effect->category & SEF_CATEGORY_FRAME_MASK)) {
        effect->category = (short)frame;
        _nowScheduler->flags |= SEF_SCHED_FINISHED;
    }
    if (frame >= effect->category) {
        frame -= effect->category;
        if (effect->owner != SEF_SLOT_COMMANDS) {
            sefDestroyEffectData(effect);
            effect->frame = 1;
            return 0;
        }

        running = 0;
        for (;;) {
            const SefEffectCommand *command;
            const SefLineScriptHeader *line_script;
            int script_index;
            int start_time;
            int command_frame;
            short count;
            short command_flags;

            script_index = effect->flags;
            command = effect->commands + script_index;
            start_time = command->start_time;
            command_frame = command->frame;
            count = command->count;
            command_flags = command->flags;
            link_index = command->link_index;

            if (start_time < 1024) {
                if (frame >= start_time) {
                    if (script_index < SEF_EFFECT_LINE_COUNT) {
                        line_script = x1_scGetImmPtrImmIdx2(_nowScriptAdr, &command->data_offset, 0);
                        if (line_script != 0) {
                            line = sefAllocEffectData(effect);
                            if (line != 0) {
                                sefInitLineData(line, start_time, command_frame, line_script, link_index, count,
                                                command_flags);
                                if (start_time != SEF_START_TIME_FINAL) {
                                    continue;
                                }
                            } else {
                                x1_tracePrint(x1_lineEmptyMessage);
                            }
                        }
                    }
                } else if (start_time != SEF_START_TIME_END_OF_LIST) {
                    running = 1;
                }
            }
            break;
        }

        effect->frame = 1;
        /* Step every live line. A line that has ended is freed, along with the lines linked to it. */
        for (index = 0; index < SEF_EFFECT_LINE_COUNT; index++) {
            int handle;

            handle = effect->lineHandles[index];
            if (handle < 0) {
                continue;
            }
            line = &_lineData[handle];
            link_index = line->link_index;
            if ((unsigned int)link_index < SEF_EFFECT_LINE_COUNT) {
                link_index = effect->lineHandles[link_index];
            } else {
                link_index = -1;
            }
            _parentLine = link_index;
            if (sefExecLineData(line) != 0) {
                running++;
                continue;
            }
            sefFreeEffectData(effect, index);
            if (line->global_data_count != 0) {
                continue;
            }
            for (j = 0; j < SEF_EFFECT_LINE_COUNT; j++) {
                int linked_handle;

                if (j == index) {
                    continue;
                }
                linked_handle = effect->lineHandles[j];
                if (linked_handle < 0) {
                    continue;
                }
                linked = &_lineData[linked_handle];
                if (linked->link_index == index) {
                    sefFreeEffectData(effect, j);
                }
            }
        }

        if (running == 0) {
            sefDestroyEffectData(effect);
            effect->frame = 1;
            return 0;
        }
        return effect->owner != SEF_SLOT_EMPTY;
    }
    return 1;
}

/* Clears the scheduler table and resets each scheduler's script binding and effect slots. */
void x1_sefInitScheduler(void) {
    int index;
    int count;

    memset(_scheduler, 0, sizeof(_scheduler));
    memset(_lineData, 0, sizeof(_lineData));
    memset(sefShowSchedulers, 0, sizeof(sefShowSchedulers));
    memset(sefSchedulerStepped, 0, sizeof(sefSchedulerStepped));
    for (index = 0; index < SEF_SCHEDULER_COUNT; index++) {
        ScriptBinding *binding = &_scheduler[index].scriptBinding;

        binding->script_id = -1;
        binding->task_id = -1;
        binding->link_id = -1;
        for (count = 0; count < SEF_EFFECT_COUNT; count++) {
            sefInitEffectData(&_scheduler[index].effects[count], SEF_SLOT_EMPTY, 0, -1, 0);
        }
    }
}

/*
 * Claims a free scheduler for the descriptor list, searching from _schridx_1, and binds
 * it to the current script and task. Returns the scheduler's index, or -1.
 */
static int sefAllocScheduler(const SefEffectDescriptor *descriptors) {
    int x1_start = _schridx_1;
    int end = (x1_start + 127) % 128;
    int index = x1_start;

    while (index != end) {
        SchedulerState *scheduler;

        index %= SEF_SCHEDULER_COUNT;
        scheduler = &_scheduler[index];
        if (scheduler->inUse == 0) {
            scheduler->scriptBinding.link_id = -1;
            scheduler->scriptBinding.script_id = x1__nowScript;
            scheduler->scriptBinding.task_id = x1__nowEvent;
            scheduler->inUse = 1;
            sefShowForgetScheduler(index);
            scheduler->descriptors = descriptors;
            _schridx_1 = (index + 1) % 128;
            scheduler->scriptBinding.state = 0;
            return index;
        }
        index++;
    }
    return -1;
}

/* Releases a scheduler: stops its sound, destroys its effect data and clears its binding. */
void x1_sefFreeSchedulerCf(SchedulerState *scheduler) {
    int soundId;
    int i;

    if (scheduler != 0 && scheduler->inUse != 0) {
        sefShowForgetScheduler((int)(scheduler - _scheduler));
        soundId = scheduler->soundId;
        if (soundId > 0) {
            x1_xglSoundEffectStopID(soundId, 0);
            scheduler->soundId = 0;
        }
        for (i = 0; i < SEF_EFFECT_COUNT; i++) {
            sefDestroyEffectData(&scheduler->effects[i]);
        }
        scheduler->scriptBinding.state = 0;
        scheduler->inUse = 0;
        scheduler->descriptors = 0;
        scheduler->scriptBinding.script_id = -1;
        scheduler->scriptBinding.task_id = -1;
    }
}

/*
 * Releases the scheduler at scheduler_index: destroys its effect data, drops
 * its script's count and clears its binding. Schedulers with flags 0x202
 * are released by sefFreeSchedulerCf.
 */
void x1_sefFreeScheduler(unsigned int scheduler_index) {
    int script_id;
    int i;
    SchedulerState *scheduler;

    if (scheduler_index >= SEF_SCHEDULER_COUNT) {
        return;
    }
    scheduler = &_scheduler[scheduler_index];
    if (scheduler->inUse == 0) {
        return;
    }
    if ((scheduler->flags & 0x202) != 0) {
        x1_sefFreeSchedulerCf(scheduler);
        return;
    }
    sefShowForgetScheduler((int)scheduler_index);
    for (i = 0; i < SEF_EFFECT_COUNT; i++) {
        sefDestroyEffectData(&scheduler->effects[i]);
    }
    script_id = scheduler->scriptBinding.script_id;
    if (script_id >= 0 && script_id < SCRIPT_COUNT) {
        --x1__scriptWork[script_id].activeTasks;
    }
    scheduler->inUse = 0;
    scheduler->descriptors = 0;
    scheduler->scriptBinding.script_id = -1;
    scheduler->scriptBinding.task_id = -1;
    scheduler->scriptBinding.state = 0;
}

/* Frees every scheduler bound to script_index. */
void x1_sefDestroyScriptScheduler(int script_index) {
    int index;

    index = 0;
    do {
        if (_scheduler[index].scriptBinding.script_id == script_index) {
            x1_sefFreeScheduler(index);
        }
        index++;
    } while (index < SEF_SCHEDULER_COUNT);
}

/* Frees every scheduler bound to script_index and task_index. */
void x1_sefDestroyScriptScheduler2(int script_index, int task_index) {
    int index;

    index = 0;
    do {
        if (_scheduler[index].scriptBinding.script_id == script_index &&
            _scheduler[index].scriptBinding.task_id == task_index) {
            x1_sefFreeScheduler(index);
        }
        index++;
    } while (index < SEF_SCHEDULER_COUNT);
}

static inline void sefInitializeDescriptorEffect(EffectData *effect, const SefEffectDescriptor *entry,
                                                 int scheduler_index, ScriptBinding *binding,
                                                 const SefEffectDescriptor *descriptors) {
    const SefEffectCommand *commands = x1_scGetImmPtrImmIdx2(_nowScriptAdr, &entry->script_offset, 0);

    sefInitEffectData(effect, commands != 0 ? SEF_SLOT_COMMANDS : SEF_SLOT_SIGNALS, commands, scheduler_index,
                      entry->category);
    if (entry->setting >= 0) {
        binding->link_id = descriptors[entry->setting].category;
    }
}

static inline void sefApplyDescriptorCommand(EffectData *effect, short command) {
    if (command == -0x200) {
        effect->active |= 0x10;
    } else if (command == -0x201) {
        effect->active |= 0x20;
    }
}

/*
 * Fills the effect slots of scheduler_index from the descriptor entries, then
 * empties each slot that has no descriptor.
 */
static void sefInitEffectTbl(const SefEffectDescriptor *entry, int scheduler_index, int init_flags) {
    int index = 0;
    SchedulerState *scheduler = &_scheduler[scheduler_index];
    EffectData *effects = scheduler->effects;
    const SefEffectDescriptor *descriptors = entry;
    /* A descriptor with this setting is filled only when bit 0 of init_flags is set. */
    int init_only_setting = -0x100;

    if (entry->category >= 0) {
        do {
            EffectData *effect = &effects[index];

            if (entry->setting != init_only_setting || (init_flags & 1) != 0) {
                sefInitializeDescriptorEffect(effect, entry, scheduler_index, &scheduler->scriptBinding, descriptors);
            }
            sefApplyDescriptorCommand(effect, entry->setting);
            entry++;
            index++;
        } while (entry->category >= 0 && index < SEF_EFFECT_COUNT);
    }
    for (; index < SEF_EFFECT_COUNT; index++) {
        effects[index].owner = SEF_SLOT_EMPTY;
        effects[index].commands = 0;
    }
}

/*
 * Creates a scheduler from the scheduler record at record, a place inside the script
 * table that starts at table: copies the request, sets its position, the heads of its
 * timelines and its effect slots. index names the scheduler when it is nonnegative,
 * otherwise a free one is taken. delay is in frames. Returns the scheduler's index, or -1
 * when none is free.
 */
int x1_sefCreateScheduler2(unsigned short *record, void *parameters, void *position, short *table, int delay,
                           int index) {
    int number;
    int category;
    int scheduler_index;
    short *saved_script_adr;
    const unsigned short *sound_events;
    const unsigned short *camera_table;
    const unsigned short *special_events;
    const unsigned short *alter_events;
    const SefEffectDescriptor *descriptors;
    const void *origin;
    SchedulerState *scheduler;
    SefEffectRequest *request = parameters;
    int script_id;

    /* EFFECT3 passes a null record when the script leaves one of its two schedulers out.
     * The original read a record from the bottom of memory and started a scheduler from
     * whatever it found there. */
    if (record == 0 || table == 0) {
        return -1;
    }
    sound_events =x1_scGetImmPtrImmIdx2(table, record, 0);
    camera_table = x1_scGetImmPtrImmIdx2(table, record, 1);
    special_events = x1_scGetImmPtrImmIdx2(table, record, 2);
    alter_events = x1_scGetImmPtrImmIdx2(table, record, 3);
    descriptors = (const SefEffectDescriptor *)(record + 4);

    if (index >= SEF_SCHEDULER_COUNT) {
        return -1;
    }
    if (index >= 0) {
        scheduler_index = index;
        _scheduler[scheduler_index].inUse = 1;
        _scheduler[scheduler_index].descriptors = descriptors;
        _scheduler[scheduler_index].scriptBinding.link_id = -1;
        _scheduler[scheduler_index].scriptBinding.script_id = x1__nowScript;
        _scheduler[scheduler_index].scriptBinding.task_id = x1__nowEvent;
        _scheduler[scheduler_index].scriptBinding.state = 0;
    } else {
        scheduler_index = sefAllocScheduler(descriptors);
    }
    if (scheduler_index < 0) {
        return -1;
    }
    scheduler = &_scheduler[scheduler_index];
    sefShowForgetScheduler(scheduler_index);

    /* Copies the request and sets the caster, target and position fields. */
    origin = position;
    saved_script_adr = _nowScriptAdr;
    _nowScriptAdr = table;
    scheduler->request = *request;
    scheduler->caster = request->source;
    scheduler->targetUnit = 0;
    scheduler->casterUnit = 0;
    scheduler->target = request->target;
    if (origin == 0) {
        origin = &_zeroPos_004CBF00;
    }
    QuadwordCopyT0(&scheduler->position, origin);
    QuadwordZero(&scheduler->rotation);
    scheduler->savedActive = 0;
    scheduler->scriptAddress = table;
    scheduler->delayFrames = (short)delay;
    scheduler->flags = 0;
    scheduler->signalByte = 0;
    scheduler->schedulerIndex = (short)scheduler_index;
    /* Clears the sound, camera, special and alter blocks, then sets the heads of the three timelines and
     * selects the camera. */
    memset(&scheduler->sound, 0, sizeof(scheduler->sound));
    memset(&scheduler->cameraChoice, 0, sizeof(scheduler->cameraChoice));
    memset(&scheduler->special, 0, sizeof(scheduler->special));
    memset(&scheduler->specialWork, 0, sizeof(scheduler->specialWork));
    memset(&scheduler->alter, 0, sizeof(scheduler->alter));
    scheduler->sound.events = sound_events;
    scheduler->sound.stride = 4;
    scheduler->alter.stride = 18;
    scheduler->special.stride = 2;
    scheduler->alter.events = alter_events;
    scheduler->special.table = table;
    scheduler->special.events = special_events;
    x1_sdvSelectCamera(&scheduler->cameraChoice, table, camera_table);
    /* The lanes of (0, 0, 0, 1) raised to its lane w. */
    scheduler->scale = zgs_vec_make(1.0f, 1.0f, 1.0f, 1.0f);
    scheduler->display = 1;
    scheduler->effectSpeed = 3.0f;
    /* The script that runs now counts this scheduler. Without a script (an index of -1) the
     * original wrote in front of the script records. */
    script_id = scheduler->scriptBinding.script_id;
    if (script_id >= 0 && script_id < SCRIPT_COUNT) {
        x1__scriptWork[script_id].activeTasks += 1;
    }
    sefInitEffectTbl(descriptors, scheduler_index, request->initFlags);
    _nowScriptAdr = saved_script_adr;
    x1_srsAnalyzeEftNo(request->effect_no, &number, &category);
    scheduler->effectNumber = (short)number;
    scheduler->category = (short)category;
    scheduler->mapperIndex = x1_sefSearchMapperIndex(request->effect_no);
    return scheduler_index;
}

int x1_sefCreateScheduler(unsigned short *record, void *parameters, void *position, short *table, int index) {
    return x1_sefCreateScheduler2(record, parameters, position, table, 0, index);
}

/*
 * Creates a scheduler that no effect script made: a field effect or a detached one. It is
 * bound to no script. The original bound it to the script that had run last and counted
 * it on that script's record, which the release of such a scheduler (sefFreeSchedulerCf)
 * never takes back: the record could then not end, and the end of that script freed the
 * scheduler with it.
 */
static int sefCreateUnboundScheduler(unsigned short *record, void *parameters, void *position, short *table,
                                     int index) {
    int saved_script = x1__nowScript;
    int saved_event = x1__nowEvent;
    int result;

    x1__nowScript = -1;
    x1__nowEvent = -1;
    result = x1_sefCreateScheduler(record, parameters, position, table, index);
    x1__nowScript = saved_script;
    x1__nowEvent = saved_event;
    return result;
}

static int sefGetSizeOffset(int index) {
    return offset_2[index];
}

/* Creates the reaction effects selected by the battle request's special value, mode bits and reaction mask. */
void x1_sefCreateReactionEffect(void) {
    SefEffectRequest block;
    unsigned short special;
    SefEffectRequest *battle;
    int kind;
    int mode;
    unsigned int reaction;
    int index;
    int created;
    int bit;
    unsigned short character;

    battle = &_battleData.request;
    special = battle->special;
    kind = (unsigned char)special;
    reaction = battle->reaction_mask;
    if (!kind) {
        return;
    }
    mode = special >> 8;
    created = 0;
    block = *battle;
    block.special = 0;
    block.reaction_mask = 0;
    block.reaction_mask_high = 0;
    if (block.target == 0) {
        block.target = block.source;
        block.character_id_copy = block.character_id;
        block.size_copy = block.size;
    }
    if (mode & 0x22) {
        block.effect_no = 0xa34 + sefGetSizeOffset(block.size_copy);
        x1_scCreateScript((ScriptTaskParameters *)&block);
    }
    if (mode & 0x10) {
        block.effect_no = sefGetSizeOffset(block.size_copy) + 0xa37;
        x1_scCreateScript((ScriptTaskParameters *)&block);
    }
    if (reaction != 0) {
        bit = 1;
        for (index = 0; index < 8; index++) {
            if (reaction & bit) {
                created++;
                block.effect_no = 0xa5b + index;
                x1_scCreateScript((ScriptTaskParameters *)&block);
            }
            bit <<= 1;
        }
    }
    if ((mode & 1) && !created) {
        block.effect_no = 0xa64;
        x1_scCreateScript((ScriptTaskParameters *)&block);
    }
    if (kind != 3) {
        if (kind != 1) {
            return;
        }
    }
    if ((battle->reactionGate & 1) == 0) {
        return;
    }
    character = block.character_id_copy;
    if ((unsigned int)character - 0x22u < 3u || (unsigned int)character - 0x99u < 2u) {
        block.effect_no = 0xa63;
        x1_scCreateScript((ScriptTaskParameters *)&block);
    }
}

float x1_sefGetMatrixScale(float *matrix) {
    return x1_MMathCalcLength(matrix);
}

/*
 * Builds in matrix the parent matrix of a scheduler from its caster, or from
 * its caster unit when there is no caster actor. When a matrix is built, its
 * inverse becomes the caster matrix of the scheduler context.
 */
void x1_sefGetParentMatrix(SchedulerState *scheduler, int index, Matrix4 *matrix) {
    Actor *target;
    MapUnitRecord *parent;
    Actor *child;
    Matrix4 accessoryMatrix;
    Matrix4 selected;
    Matrix4 base;
    int matrixIndex;

    if ((scheduler->flags & 2) == 0) {
        return;
    }

    target = scheduler->caster;
    if (target != 0) {
        if (scheduler->flags & 0x80) {
            x1_sefGetMotionNullMatrix(matrix, target, index);
        } else {
            x1_sefCalcRotTransSMatrix(&target->rotation, &target->position, &target->scale, matrix);
        }
        if (scheduler->caster->parent != 0 && scheduler->caster->jointMatrices != 0) {
            x1_MATRIX_convert4(accessoryMatrix, ((Matrix4 *)scheduler->caster->jointMatrices)[0]);
            x1_MMathMulMatrix(matrix, &accessoryMatrix, matrix);
        }
    } else if (scheduler->casterUnit != 0) {
        parent = scheduler->casterUnit;
        x1_sefCalcRotTransSMatrix(&parent->rotation, &parent->position, &parent->scale, matrix);
        child = scheduler->casterUnit->parent_peer;
        if (child != 0 && child->jointMatrices != 0) {
            Matrix4 *accessory = child->jointMatrices;

            matrixIndex = scheduler->casterUnit->parentMatrixIndex;
            if (matrixIndex >= 0) {
                if (matrixIndex & 0x8000) {
                    QuadwordCopyMatrixT0(selected, accessory[matrixIndex & 0x7fff]);
                    selected[0][3] = selected[1][3] = selected[2][3] = 0.0f;
                    x1_xglMatrixStackLoad(selected);
                } else {
                    /* The effects on what a hidden character holds go away with it (x1_MAP_drawUnitAt). */
                    if ((child->flags & ACTOR_FLAG_HIDDEN) != 0 &&
                        (child->jointProducer.pending_output & 0x240) == 0x240) {
                        x1_xglMatrixUnit(base);
                    } else {
                        QuadwordCopyMatrixT0(base, accessory[0]);
                    }
                    QuadwordCopyMatrixT0(selected, accessory[matrixIndex & 0x7fff]);
                    base[0][3] = base[1][3] = base[2][3] = selected[0][3] = selected[1][3] = selected[2][3] = 0.0f;
                    x1_xglMatrixStackLoad(base);
                    x1_xglMatrixStackMul(selected);
                }
                x1_xglMatrixStackMul(*matrix);
                x1_xglMatrixStackSave(*matrix);
            }
        }
    } else {
        /* Nothing to follow. */
        zgs_vec_identity(*matrix);
        QuadwordCopyMatrixT0(&_battleData.parentMatrix, *matrix);
        _battleData.parentScale = 1.0f;
        return;
    }
    QuadwordCopyMatrixT0(&_battleData.parentMatrix, *matrix);
    _battleData.parentScale = x1_sefGetMatrixScale(&_battleData.parentMatrix[0][0]);
    x1_xglMatrixInverse(_battleData.casterMatrix, *matrix);
}

/*
 * Runs every scheduler for one frame: loads its state into the scheduler
 * context, runs its effect slots and its sound, camera, special and alter
 * timelines, and releases the schedulers that have ended. Returns whether a
 * scheduler is still active.
 */
int x1_sefExecScheduler(void) {
    SchedulerState *scheduler;
    SefBattleData *battle = &_battleData;
    short hit_flag;
    int active_count = 0;
    int index;
    int restarted = -1;

    x1_sdvExecAmbient();
    sefInitBattlePrm();
    x1_sdvClearSpecialWork();
    x1_sefExecLoadQue();

    for (index = 0; index < SEF_SCHEDULER_COUNT; index++) {
        int effect_alive = 0;
        int running;
        int k;

        scheduler = &_scheduler[index];
        running = (unsigned short)scheduler->flags & 0x2;
        hit_flag = x1__hitFlag;

        /* Schedulers that are in use and displayed are stepped. The others are skipped. */
        if (scheduler->inUse != 0 && scheduler->display != 0) {
            if (X1_OVERLAY_CALL(1, x1_MMvIsPlaying)() != 0) {
                active_count += 1;
                continue;
            }
            if (scheduler->delayFrames > 0) {
                scheduler->delayFrames -= 1;
                active_count += 1;
                continue;
            }
            if (running != 0) {
                if (scheduler->casterUnit != 0 && scheduler->casterUnit->serial < 0) {
                    x1_sefFreeScheduler(index);
                    continue;
                }
                if (scheduler->caster != 0 && scheduler->caster->inUseId <= 0) {
                    x1_sefFreeScheduler(index);
                    continue;
                }
            }

            /* The scheduler's request with its present caster and target. */
            battle->request = scheduler->request;
            battle->request.source = scheduler->caster;
            battle->request.target = scheduler->target;
            battle->casterUnit = scheduler->casterUnit;
            battle->targetUnit = scheduler->targetUnit;
            battle->flags = scheduler->flags;
            battle->attached = running;

            if (scheduler->effectNo == 55 && hit_flag != 0) {
                scheduler->nusumeResult = battle->request.special = X1_OVERLAY_CALL(1, x1_nusumeGet)();
            }

            x1__nowScript = scheduler->scriptBinding.script_id;
            x1__nowEvent = scheduler->scriptBinding.task_id;
            _nowScriptAdr = scheduler->scriptAddress;
            x1__nowEftNo = scheduler->effectNo;
            battle->rotated = sefIsNonZeroVector(&scheduler->rotation);
            _nowScheduler = scheduler;
            sefShowStartScheduler(index);
            x1_sefCalcRotTransSMatrix(&scheduler->rotation, &scheduler->position, &scheduler->scale,
                                   &scheduler->localMatrix);

            zgs_vec_identity(battle->casterMatrix);
            zgs_vec_identity(battle->targetMatrix);

            if (running != 0) {
                x1_sefGetParentMatrix(scheduler, 0, &scheduler->worldMatrix);
            } else {
                zgs_vec_identity(scheduler->worldMatrix);
                if (scheduler->caster != 0) {
                    x1_sefCalcRotTransSMatrix(&scheduler->caster->rotation, &scheduler->caster->position,
                                           &scheduler->caster->scale, &battle->casterMatrix);
                }
            }
            if (scheduler->target != 0) {
                x1_sefCalcRotTransSMatrix(&scheduler->target->rotation, &scheduler->target->position,
                                       &scheduler->target->scale, &battle->targetMatrix);
            }

            battle->effectSpeed = scheduler->effectSpeed;
            sefSetReverseDir(scheduler->effectNo, (short)scheduler->requestParam);
            /* Run this scheduler's effect slots. */
            for (k = 0; k < SEF_EFFECT_COUNT; k++) {
                if (x1_sefExecEffectData(&scheduler->effects[k], scheduler->scriptBinding.state, &hit_flag) != 0) {
                    effect_alive += 1;
                }
            }

            x1_sdvScheduleSound(&scheduler->sound);
            x1_sdvScheduleCamera(&scheduler->cameraChoice);
            x1_sdvExecSpecial(&scheduler->special, &scheduler->specialWork);
            x1_sdvScheduleAlter(&scheduler->alter, &scheduler->request);

            /* A hit creates the reaction effects on the scheduler's first hit. The count is kept on the scheduler. */
            if (x1__hitFlag != 0 || x1__hitSignal != 0) {
                if (scheduler->signalByte == 0) {
                    x1_sefCreateReactionEffect();
                }
                scheduler->signalByte = scheduler->signalByte + 1;
            }
            if (!(x1_GameLoopState.flags & SEF_DRAW_FLAG_PENDING)) {
                x1_sdvDrawSpecial(&scheduler->special, &scheduler->specialWork);
            }

            if (effect_alive == 0) {
                if (_nowScheduler->flags & 0x4000) {
                    _nowScheduler->flags &= ~0x4000;
                    X1_OVERLAY_CALL(1, x1_mapDispOn)(0);
                }
                if (scheduler->scriptBinding.link_id < 0 && (scheduler->flags & SEF_SCHED_FORCE_LOOP) == 0) {
                    x1_sefFreeScheduler(index);
                    continue;
                }
                /* The scheduler loops: its slots are filled again and it runs once more on this frame, from
                 * its loop frame. */
                for (k = 0; k < SEF_EFFECT_COUNT; k++) {
                    sefDestroyEffectData(&scheduler->effects[k]);
                }
                scheduler->scriptBinding.state = scheduler->scriptBinding.link_id;
                sefInitEffectTbl(scheduler->descriptors, index, scheduler->initFlags);
                /* A scheduler whose slots all end at once, again after the restart, would never leave
                 * this loop in the original. It waits for the next frame here. */
                if (restarted != index) {
                    restarted = index;
                    index -= 1;
                }
                continue;
            } else {
                scheduler->scriptBinding.state++;
                if (scheduler->scriptBinding.state == SEF_LINE_FRAME_LIMIT) {
                    scheduler->scriptBinding.state = SEF_LINE_FRAME_LIMIT - 1;
                }
                if ((scheduler->flags & SEF_SCHED_FINISHED) == 0) {
                    active_count += 1;
                }
            }
        }
        scheduler->flags &= ~9;
    }

    sefSetLightFlag();
    return active_count > 0;
}

/* Returns 1 when scheduler_index is out of range or its scheduler is not in use. */
int x1_sefIsDeadSchduler(unsigned int scheduler_index) {

    if (scheduler_index >= SEF_SCHEDULER_COUNT) {
        return 1;
    }
    return _scheduler[scheduler_index].inUse == 0;
}

/* Sets _revDirZ when the effect is in the reversed-direction list for its category. Returns it. */
static int sefSetReverseDir(int effect_id, int category) {
    int normalized_id;
    unsigned int index;

    if ((unsigned int)(category - 0x18) < 8) {
        normalized_id = effect_id;
        if ((unsigned int)(effect_id - 0xB54) < 0x63) {
            normalized_id = effect_id - 0x64;
        }

        for (index = 0; index < 10; index++) {
            if (normalized_id == revEft_3[index]) {
                _revDirZ = 1;
                return 1;
            }
        }
    }

    _revDirZ = 0;
    return 0;
}

/*
 * Rebuilds the battle actor table from the active schedulers that run
 * effect_no, adding their caster and target actors.
 */
void x1_sefCreateBattleActorTbl(short effect_no) {
    SchedulerState *scheduler;
    int scheduler_index;
    int actor_index;

    if ((unsigned int)(effect_no - 0x9c4) < 0x11f) {
        return;
    }

    memset(_battleActor, 0, sizeof(_battleActor));
    for (scheduler_index = 0; scheduler_index < SEF_SCHEDULER_COUNT; scheduler_index++) {
        scheduler = &_scheduler[scheduler_index];
        if (scheduler->inUse == 0) {
            continue;
        }
        if (scheduler->flags & 0x202) {
            continue;
        }
        if (scheduler->effectNo != effect_no) {
            continue;
        }

        if (scheduler->caster != 0) {
            for (actor_index = 0;
                 actor_index < _battleActor->count && _battleActor->actors[actor_index].x1_actor != scheduler->caster;
                 actor_index++) {
            }
            if (actor_index == _battleActor->count && actor_index < SEF_BATTLE_ACTOR_MAX) {
                _battleActor->actors[actor_index].x1_actor = scheduler->caster;
                _battleActor->actors[actor_index].schedulerLightCount = scheduler->targetLightCount;
                _battleActor->actors[actor_index].excluded = 1;
                _battleActor->count = actor_index + 1;
            }
        }

        if (scheduler->target != 0) {
            for (actor_index = 0;
                 actor_index < _battleActor->count && _battleActor->actors[actor_index].x1_actor != scheduler->target;
                 actor_index++) {
            }
            if (actor_index == _battleActor->count && actor_index < SEF_BATTLE_ACTOR_MAX) {
                _battleActor->actors[actor_index].schedulerLightCount = scheduler->sourceLightCount;
                _battleActor->actors[actor_index].x1_actor = scheduler->target;
                _battleActor->actors[actor_index].excluded = 0;
                _battleActor->count = actor_index + 1;
            }
        }
    }
}

/* Clears the light and signal counts of each battle actor and sets the centre to the average actor position. */
static void sefInitBattlePrm(void) {
    SefBattleActor *record;
    Actor *x1_actor;
    Vector4 *position;
    int count = 0;
    int i;

    _battleActor->center = zgs_vec_origin();
    for (i = 0; i < _battleActor->count; i++) {
        record = &_battleActor->actors[i];
        x1_actor = record->x1_actor;
        record->lightCount = 0;
        record->hitSignal = 0;
        record->seSignal = 0;
        if (x1_actor != 0 && record->excluded == 0) {
            position = &x1_actor->position;
            _battleActor->center = zgs_vec_add_xyz(_battleActor->center, *position);
            count++;
        }
    }
    if (count != 0) {
        x1_MMathDivVectorS(&_battleActor->center, &_battleActor->center, (float)count);
    }
}

/* Sets target to the average position of the battle actors that are not excluded. */
void x1_sefCaclAllTarget(Vector4 *target) {
    SefBattleActor *record;
    Actor *x1_actor;
    Vector4 *position;
    int count = 0;
    int i;

    *target = zgs_vec_origin();
    for (i = 0; i < _battleActor->count; i++) {
        record = &_battleActor->actors[i];
        x1_actor = record->x1_actor;
        if (x1_actor != 0 && record->excluded == 0) {
            position = &x1_actor->position;
            *target = zgs_vec_add_xyz(*target, *position);
            count++;
        }
    }
    if (count != 0) {
        x1_MMathDivVectorS(target, target, (float)count);
    }
}

static void sefSetLightFlag(void) {
    SefBattleActor *record;
    Actor *x1_actor;
    int i;

    for (i = 0; i < _battleActor->count; i++) {
        record = &_battleActor->actors[i];
        x1_actor = record->x1_actor;
        if (x1_actor == 0) {
            continue;
        }
        if (record->lightCount > 0) {
            x1_actor->flags |= SEF_ACTOR_LIGHT_FLAG;
        } else {
            x1_actor->flags &= ~SEF_ACTOR_LIGHT_FLAG;
        }
    }
}

static void sefSetHitSignal(Actor *x1_actor) {
    SefBattleActor *record;
    int i;

    if (x1_actor != 0) {
        for (i = 0; i < _battleActor->count; i++) {
            record = &_battleActor->actors[i];
            if (record->x1_actor == x1_actor) {
                record->hitSignal++;
                break;
            }
        }
    }
}

int x1_sefIsHitActor(Actor *x1_actor) {
    SefBattleActor *record;
    int i;

    if (x1_actor != 0) {
        for (i = 0; i < _battleActor->count; i++) {
            record = &_battleActor->actors[i];
            if (record->x1_actor == x1_actor) {
                return record->hitSignal != 0;
            }
        }
    }
    return 0;
}

static void sefSetSeSignal(Actor *x1_actor) {
    SefBattleActor *record;
    int i;

    if (x1_actor != 0) {
        for (i = 0; i < _battleActor->count; i++) {
            record = &_battleActor->actors[i];
            if (record->x1_actor == x1_actor) {
                record->seSignal++;
                break;
            }
        }
    }
}

int x1_sefIsSeSignal(Actor *x1_actor) {
    SefBattleActor *record;
    int i;

    if (x1_actor != 0) {
        for (i = 0; i < _battleActor->count; i++) {
            record = &_battleActor->actors[i];
            if (record->x1_actor == x1_actor) {
                return record->seSignal != 0;
            }
        }
    }
    return 0;
}

/*
 * Gives the light at position to each battle actor within its range that has
 * no light yet, weighted by the distance to that actor. light is the colour
 * in three integers and the range in the fourth.
 */
static void sefAddLightActor(const Vector4 *position, const int *light) {
    float range_squared = (float)light[3] * x1_lightRangeScale;
    int actor_index;
    SefBattleActor *battle_actor;
    Vector4 *lights;
    Vector4 actor_position;
    Vector4 difference;
    float distance_squared;
    float weight;

    range_squared *= range_squared;

    for (actor_index = 0; actor_index < _battleActor->count; actor_index++) {
        battle_actor = &_battleActor->actors[actor_index];
        if (battle_actor->x1_actor == 0 || battle_actor->lightCount != 0) {
            continue;
        }

        memset(&actor_position, 0, sizeof(actor_position));
        x1_sefGetNullPosition(&actor_position, battle_actor->x1_actor, 0, 1);
        difference = zgs_vec_sub_xyz(*position, actor_position);
        distance_squared = x1_MMathVectorDotProduct(&difference, &difference);
        if (!(distance_squared < range_squared)) {
            continue;
        }

        lights = battle_actor->x1_actor->light.parameters;
        weight = zgs_console_div(range_squared - distance_squared, range_squared) * 0.0078125f;
        if (battle_actor->lightCount == 0) {
            /* The default light set: the seven light quadwords and the two matrices behind them. */
            memcpy(&battle_actor->x1_actor->light, x1__defLight, sizeof(x1__defLight));
            battle_actor->light_accumulator = zgs_vec_origin();
            x1_MMathNormalizeVector2(&battle_actor->light_direction, &difference);
            QuadwordCopyT0(&lights[6], &battle_actor->light_direction);
            battle_actor->x1_actor->flags |= SEF_ACTOR_LIGHT_FLAG;
            QuadwordCopyT0(&battle_actor->light_position, position);
            QuadwordCopyT0(&battle_actor->actor_position, &actor_position);
        }

        /* The colour times the weight is added to the actor's sum, and the sum to its fifth light quadword. */
        battle_actor->light_accumulator =
            zgs_vec_add_xyz(battle_actor->light_accumulator, zgs_vec_scale_xyz(sefIntsToFloats(light), weight));
        battle_actor->x1_actor->flags |= SEF_ACTOR_LIGHT_FLAG;
        lights[5] = zgs_vec_add_xyz(lights[5], battle_actor->light_accumulator);
        battle_actor->lightCount++;
    }
}

/* Counts the records of the engine's tables that are taken. */
void x1_sefGetCounts(X1EffectCounts *counts) {
    int index;
    int slot;

    memset(counts, 0, sizeof(*counts));
    for (index = 0; index < SEF_SCHEDULER_COUNT; index++) {
        if (_scheduler[index].inUse != 0) {
            counts->schedulers++;
        }
    }
    for (index = 0; index < SEF_LINE_COUNT; index++) {
        if (_lineData[index].line_flags != 0) {
            counts->lines++;
            for (slot = 0; slot < SEF_LINE_PARTICLE_COUNT; slot++) {
                if (_lineData[index].particles[slot] >= 0) {
                    counts->particles++;
                }
            }
        }
    }
    /* The handles between tail and head of the ring are out. */
    counts->freeParticles =
        X1_EFFECT_PARTICLE_HANDLES - (int)((_ptAlloc.head - _ptAlloc.tail) & (SEF_PARTICLE_COUNT - 1));
}

/* Initializes the effect system: memory pools, the particle allocator, schedulers, script and special work. */
void x1_sefInitEffect(void) {
    _eftBuffer = x1_effect_pool_memory(SEF_EFFECT_BUFFER_SIZE);
    x1_smInitilize(_eftBuffer, SEF_EFFECT_BUFFER_SIZE);
    x1_sresInitMemoryRes();
    x1_srsInitCdRead();
    sevInitPtAllocator();
    x1_svInitImageMapper();
    x1_sefInitScheduler();
    x1_scInitScript();
    memset(&_battlePrm, 0, sizeof(_battlePrm));
    memset(&_battleData, 0, sizeof(_battleData));
    x1_sdvInitSpecialWork();
    x1_sdvInitAmbient();
    x1_sresLoadCommonMemory();
    _sefLoadEftQue = 0;
    _initialize = 1;
}

/* The enemy characters whose packs stay loaded after their slot is released, and whether
 * a boss has joined. The original kept both inside the battle parameter block, in bytes
 * that the loader of the packs does not read. */
static short sefEnemyPack[3];
static int sefHasBoss;

static void sefClearBattlePrm(void) {
    memset(&_battlePrm, 0, sizeof(_battlePrm));
    memset(sefEnemyPack, 0, sizeof(sefEnemyPack));
    sefHasBoss = 0;
}

/* The 2D pass as a late drawing hook of the render step. */
static void sefDrawEffect2DHook(XglPacket *packet) {
    (void)packet;
    /* The 2D effects are projected from the world: they follow the free camera (x1_freecam.h). */
    x1_freecam_scope_begin();
    x1_sefDrawEffect2D();
    x1_freecam_scope_end();
}

/* Switches the effect system to battle mode, drawing through the battle callback. */
void x1_sefInitEffectBattle(void) {
    x1__sefBattleMode = 1;
    x1_sdvInitAlters();
    x1_sefDestroyEffect();

    x1_sRender.final_packet_callback[SEF_DRAW_SLOT_BATTLE] = sefDrawEffect2DHook;
    x1_sRender.final_packet_callback[SEF_DRAW_SLOT_FIELD] = 0;
    if (x1__srsMemRes.battleImage == 0) {
        x1__srsMemRes.no[SRS_RES_BATTLE_IMAGE] = -1;
        x1__srsMemRes.battleImage = x1_smAlloc(SEF_BATTLE_IMAGE_SIZE);
    }
}

/* Switches the effect system to CF mode: loads the CF memory and draws through the CF callback. */
void x1_sefInitEffectCf(void) {
    x1__sefBattleMode = 0;
    x1_sefDestroyEffectCf();
    x1_sresLoadCfMemory();

    x1_sRender.final_packet_callback[SEF_DRAW_SLOT_BATTLE] = 0;
    x1_sRender.final_packet_callback[SEF_DRAW_SLOT_FIELD] = sefDrawEffect2DHook;
}

/* The party and enemy slots whose effect packs are loaded. */
static inline SrsBattlePrm *sefBattleParameters(void) {
    return &_battlePrm;
}

/*
 * Puts character_id in a free player slot with its three setup values and
 * reloads the battle data. Reports through tracePrint when no slot is free.
 */
void x1_sefSetupPlayer(int character_id, int setup_value_1, int setup_value_2, int setup_value_3) {
    int index;

    if (character_id == 0xbd) {
        return;
    }
    for (index = 0; index < 3; index++) {
        if (sefBattleParameters()->charNo[index] == character_id) {
            return;
        }
    }
    for (index = 0; index < 3; index++) {
        if (sefBattleParameters()->charNo[index] == 0) {
            SrsBattlePrm *parameters = sefBattleParameters();

            parameters->charNo[index] = character_id;
            parameters->weaponEffect[index][0] = setup_value_1;
            parameters->weaponEffect[index][1] = setup_value_2;
            parameters->weaponEffect[index][2] = setup_value_3;
            parameters->charReload[index] = 1;
            x1_sefSetupEffect();
            return;
        }
    }
    x1_tracePrint(addPlayerFailedMessage, character_id);
}

/*
 * Puts character_id in a free enemy slot and reloads the battle data; a boss
 * character also sets has_boss. Reports through tracePrint when no slot is free.
 */
void x1_sefSetupEnemy(int character_id) {
    int index;

    if (character_id <= 0) {
        return;
    }
    for (index = 0; index < 3; index++) {
        if (sefEnemyPack[index] == character_id ||
            sefBattleParameters()->enemyNo[index] == character_id) {
            sefBattleParameters()->enemyNo[index] = character_id;
            return;
        }
    }
    for (index = 0; index < 3; index++) {
        if (sefBattleParameters()->enemyNo[index] == 0) {
            if (sefEnemyPack[index] > 0) {
                x1_sresFreeReloaderMemoryNo(index + 3);
            }
            if (sefIsBossID(character_id)) {
                sefHasBoss = 1;
            }
            sefBattleParameters()->enemyNo[index] = character_id;
            sefEnemyPack[index] = character_id;
            sefBattleParameters()->enemyReload[index] = 1;
            x1_sefSetupEffect();
            return;
        }
    }
    x1_tracePrint(x1_addEnemyFailedFormat, character_id);
}

/* Clears effect_id from the player or enemy slot that holds it. */
void x1_sefReleaseID(int effect_id) {
    int index;

    for (index = 0; index < 3; index++) {
        if (sefBattleParameters()->charNo[index] == effect_id) {
            x1_sresFreeReloaderMemoryNo(index);
            sefBattleParameters()->charNo[index] = 0;
            sefBattleParameters()->weaponEffect[index][0] = 0;
            sefBattleParameters()->weaponEffect[index][1] = 0;
            sefBattleParameters()->weaponEffect[index][2] = 0;
            sefBattleParameters()->charReload[index] = 0;
            return;
        }
    }

    for (index = 0; index < 3; index++) {
        if (sefBattleParameters()->enemyNo[index] == effect_id) {
            sefEnemyPack[index] = effect_id;
            sefBattleParameters()->enemyNo[index] = 0;
            sefBattleParameters()->enemyReload[index] = 0;
            return;
        }
    }

    x1_tracePrint(x1_characterIdMissingFormat, effect_id);
}

void x1_sefSetupEffect(void) {
    x1_sresLoadBattleData(&_battlePrm);
}

int x1_sefIsEntryBoss(void) {
    return sefHasBoss;
}

/*
 * Clears the battle state: kills the effects and scripts, frees the reloader
 * memory, and resets the battle parameter, data and actor blocks.
 */
void x1_sefDestroyEffect(void) {
    _sefLoadEftQue = 0;
    x1_sefKillEffect(-1);
    x1_sdvInitAmbient();
    x1_scDestroyScriptAll();
    x1_sresFreeReloaderMemory(1);
    sefClearBattlePrm();
    memset(&_battleData, 0, sizeof(_battleData));
    memset(_battleActor, 0, sizeof(_battleActor));
    x1_sdvDestroyAlters();
}

/* Clears the effect state like sefDestroyEffect, but frees the CF reloader memory. */
void x1_sefDestroyEffectCf(void) {
    _sefLoadEftQue = 0;
    x1_sefKillEffect(-1);
    x1_sdvInitAmbient();
    x1_scDestroyScriptAll();
    x1_sresFreeReloaderMemory(0);
    sefClearBattlePrm();
    memset(&_battleData, 0, sizeof(_battleData));
    memset(_battleActor, 0, sizeof(_battleActor));
    x1_sdvDestroyAlters();
}

void x1_sefLoadEffect(int effect_no, int character_id) {
    if (effect_no > 0) {
        x1_svFileLoadScript(0, sefCnvEtEffectNo(effect_no, character_id));
    }
}

int x1_sefCheckLoad(void) {
    if (_sefLoadEftQue != 0) {
        return 1;
    }
    return x1_srsLeaveCdRead() > 0;
}

/* Runs one logic frame of the scripts and effect alters, then clears the hit and sound signals. */
static void sefLogicFrame(void) {
    sefShowFinishAll();
    sefLogicSerial++;
    x1_scExecEffect();
    x1_sdvExecAlters();
    x1__hitFlag = 0;
    x1__hitSignal = 0;
    x1__seSignal = 0;
}

/*
 * The effects' step of a drawn frame. Their logic runs once per logic frame, when the frame
 * being drawn holds the start of one (x1_StepDrawTick), so a loop that calls this once per
 * drawn frame advances the effects by the frame's length at any frame rate. Then every
 * particle and effect is placed where the frame reaches along its logic frame's step.
 */
void x1_sefExecEffect(void) {
    if (x1_StepDrawTick) {
        sefLogicFrame();
    }
    sefShowAll(sefShowReached());
}

/* The battle loop runs the effects' logic on the piece that starts a logic frame and places them
 * once per drawn frame, at the part that the frame reaches, in separate calls. */
void x1_sefExecEffectLogic(void);
void x1_sefShowFrame(void);
void x1_sefShowRestore(void);

/* One logic frame of the effects, without placing them. */
void x1_sefExecEffectLogic(void) {
    sefLogicFrame();
}

/* Places every particle and effect, the ambient dimming and the screen filters where the frame
 * being drawn reaches along its logic frame's step (x1_StepPhase). */
void x1_sefShowFrame(void) {
    sefShowAll(sefShowReached());
}

/* Gives the effects the values of their logic frame back: for a loop that reads them before its
 * next logic frame runs the effects. */
void x1_sefShowRestore(void) {
    sefShowFinishAll();
}

/* Runs frame_count logic frames of the effects at once. */
void x1_sefProgressEffect(int frame_count) {
    int remaining;

    if (frame_count > 0) {
        remaining = frame_count;
        do {
            sefLogicFrame();
            remaining--;
        } while (remaining != 0);
        /* The values of the last of them stay as the logic left them. */
        sefShowFinishAll();
    }
}

/* Draws the scheduler effects, after updating the inverse view matrix; skipped while a draw is pending. */
void x1_sefDrawEffect(void) {
    if (_initialize != 0) {
        if (!(x1_GameLoopState.flags & SEF_DRAW_FLAG_PENDING)) {
            sefCalcInvView(&x1__invView);
            /* Sprites, trails and effect objects stand in the world: their own class of draws. */
            x1_frame_layer_begin(ZR_LAYER_EFFECTS);
            x1_svDrawScheduler();
            x1_frame_layer_end();
        }
    }
}

void x1_sefDrawEffect3D(void) {
    if (_initialize != 0) {
        if (!(x1_GameLoopState.flags & SEF_DRAW_FLAG_PENDING)) {
            X1_PICK_TAG(X1_PICK_TAG_EFFECTS);
            x1_svDrawScheduler3D();
            X1_PICK_TAG(X1_PICK_TAG_NONE);
        }
    }
}

void x1_sefDrawEffect2D(void) {
    if (_initialize != 0) {
        if (!(x1_GameLoopState.flags & SEF_DRAW_FLAG_PENDING)) {
            X1_PICK_TAG(X1_PICK_TAG_EFFECTS);
            x1_svDrawScheduler2D();
            X1_PICK_TAG(X1_PICK_TAG_NONE);
        }
    }
}

/*
 * Replaces the death-effect placeholder in request with an effect number: the
 * boss table for boss characters, otherwise by the kind flags and the size.
 */
static void sefCnvDeathEffectNo(SefEffectRequest *request) {
    int character_id;
    int kind;
    unsigned int i;

    if (request->effect_no == SEF_EFFECT_NO_DEATH) {
        character_id = request->character_id;
        kind = 0;
        if (sefIsBossID(character_id)) {
            for (i = 0; i < SEF_BOSS_ID_COUNT; i++) {
                if (request->character_id == _sefBossDeathPrm_4[i].character_id) {
                    request->effect_no = _sefBossDeathPrm_4[i].effect_no;
                    return;
                }
            }
        } else {
            if (request->flags & 0x2000) {
                kind = 1;
            } else if (request->flags & 0x1000) {
                kind = 2;
            } else {
                kind = 0;
            }
        }
        request->effect_no = kind * 3 + sefGetSizeOffset(request->size) + SEF_DEATH_EFFECT_BASE;
        request->target = request->source;
        request->character_id_copy = request->character_id;
        request->size_copy = request->size;
    }
}

/* Replaces the wait-effect placeholder in request with the character's wait effect number, or 0 when it has none. */
static void sefCnvWaitEffectNo(SefEffectRequest *request) {
    int character_id;

    if (request->effect_no == SEF_EFFECT_NO_WAIT) {
        character_id = (unsigned short)request->character_id;
        if ((unsigned int)(character_id - 1) < 16) {
            character_id = (short)character_id;
            request->effect_no = steftTbl[character_id];
        } else if ((unsigned short)(character_id - SEF_BOSS_ID_FIRST) < SEF_BOSS_ID_COUNT) {
            character_id = (short)character_id;
            request->effect_no = x1_srsGetBossWaitEftNo(character_id);
        } else {
            request->effect_no = 0;
        }
    }
}

/* Deletes every scheduler that runs the wait effect of character_id. */
void x1_sefDeleteEffectWait(int character_id) {
    SefEffectRequest request;
    int index;

    memset(&request, 0, sizeof(request));
    request.character_id = character_id;
    request.effect_no = SEF_EFFECT_NO_WAIT;
    sefCnvWaitEffectNo(&request);
    if (request.effect_no > 0) {
        index = 0;
        for (;;) {
            if (_scheduler[index].inUse != 0 && _scheduler[index].effectNo == request.effect_no) {
                x1_sefDeleteEffect2(&_scheduler[index]);
            }
            if (++index >= SEF_SCHEDULER_COUNT) {
                break;
            }
        }
    }
}

/* Shifts effect_no by a small offset that depends on whether character_id is 1 or 2. */
static int sefCnvEtEffectNo(int effect_no, int character_id) {
    if ((unsigned int)effect_no - 0x7ebu < 3u) {
        if (character_id != 2) {
            effect_no -= 3;
        }
    } else if ((unsigned int)effect_no - 0x7e8u < 3u) {
        if (character_id == 2) {
            effect_no += 3;
        }
    } else if ((unsigned int)effect_no - 0x7f8u < 2u) {
        if (character_id != 1) {
            effect_no -= 2;
        }
    } else if ((unsigned int)effect_no - 0x7f6u < 2u && character_id == 1) {
        effect_no += 2;
    }
    return effect_no;
}

/* Creates a script effect from request, through the battle request block. Effect 55 also sets special. */
void x1_sefCreateEffect(SefEffectRequest *request) {
    SefEffectRequest *script_request;

    if (request->effect_no > 0) {
        x1_run_report_battle_event(X1_BATTLE_EVENT_EFFECT, 0, request->effect_no, 0);
        if (request->effect_no == 55) {
            request->special = 1;
        }
        script_request = &_battleData.request;
        *script_request = *request;
        _battleData.startPosition = zgs_vec_origin();
        sefCnvDeathEffectNo(script_request);
        x1_scCreateScript((ScriptTaskParameters *)script_request);
    }
}

/* Creates a detached scheduler for the request's effect and returns it, or 0 when the effect has no script. */
SchedulerState *x1_sefCreateEffect2(SefEffectRequest *request) {
    SefEffectRequest *script_request;
    short *script_data;
    int script_index;
    int scheduler_index;
    SchedulerState *result = 0;

    if (request->effect_no <= 0 || (script_request = &_battleData.request, *script_request = *request,
                                    sefCnvWaitEffectNo(script_request), request->effect_no <= 0)) {
        return 0;
    }
    x1_run_report_battle_event(X1_BATTLE_EVENT_EFFECT, 0, script_request->effect_no, 0);
    script_data = x1_scAnalyzeScriptCf(script_request->effect_no, &script_index);
    if (script_data == 0) {
        return 0;
    }
    scheduler_index =
        sefCreateUnboundScheduler((unsigned short *)(script_data + script_index), script_request, 0, script_data, -1);
    if (scheduler_index >= 0) {
        result = &_scheduler[scheduler_index];
        result->flags |= 0x200 | SEF_SCHED_FINISHED;
        if ((unsigned int)((unsigned short)request->effect_no - 2630) < 7) {
            result->caster = request->target;
            result->flags = (result->flags & ~0x400) | 2;
        }
    }
    return result;
}

void x1_sefDeleteEffect2(SchedulerState *scheduler) {
    x1_sefFreeSchedulerCf(scheduler);
}

int x1_sefLoadEffectCf(int cf_id, int effect_no) {
    x1_srsFileLoadCf(cf_id, effect_no);
    return 0;
}

int x1_sefLoadEffectCfName(int cf_id, char *effect_name) {
    int effect_no = x1_srsEffectNameToID(effect_name);

    if (effect_no > 0) {
        x1_srsFileLoadCf(cf_id, effect_no);
    }
    return 0;
}

int x1_sefLoadMemoryEffectCf(void *data, int effect_no, int size) {
    x1_srsMemoryLoadCf(data, effect_no, size);
    return 0;
}

int x1_sefLoadMemoryEffectCfName(void *data, char *effect_name, int size) {
    int effect_no = x1_srsEffectNameToID(effect_name);

    if (effect_no > 0) {
        x1_srsMemoryLoadCf(data, effect_no, size);
    }
    return 0;
}

/*
 * Creates a scheduler for effectNo at position, with orientation copied into
 * its rotation when given. schedulerIndex is used when nonnegative. Returns
 * the scheduler, or 0 when the effect has no script.
 */
static SchedulerState *sefCreateEffectCf2(int effectNo, const Vector4 *position, const Vector4 *orientation,
                                          int schedulerIndex) {
    SchedulerState *scheduler = 0;
    short *script;
    int count;
    SefEffectRequest request;
    int index;

    if (effectNo <= 0) {
        return 0;
    }
    script = x1_scAnalyzeScriptCf(effectNo, &count);
    if (script == 0) {
        return 0;
    }
    memset(&request, 0, sizeof(request));
    request.effect_no = effectNo;
    index = sefCreateUnboundScheduler((unsigned short *)(script + count), &request, (void *)position, script,
                               schedulerIndex);
    if (index >= 0) {
        scheduler = &_scheduler[index];
        sefShowForgetScheduler(index);
        scheduler->flags |= 0x412;
        if (orientation != 0) {
            QuadwordCopyT0(&scheduler->rotation, orientation);
        }
    }
    return scheduler;
}

SchedulerState *x1_sefCreateEffectCf(int effectNo, const Vector4 *position, const Vector4 *orientation) {
    return sefCreateEffectCf2(effectNo, position, orientation, -1);
}

void x1_sefDeleteEffectCf(SchedulerState *scheduler) {
    x1_sefFreeSchedulerCf(scheduler);
}

void x1_sefRewindEffectCf(SchedulerState *scheduler) {
    if (scheduler != 0) {
        scheduler->flags |= SEF_SCHEDULER_REWIND_FLAG;
    }
}

/* Releases the particles of every line of the scheduler. The lines themselves stay. */
void x1_sefClearEffectCf(SchedulerState *scheduler) {
    EffectData *effect;
    int handle;
    int i;
    int j;

    if (scheduler != 0) {
        effect = scheduler->effects;
        for (i = 0; i < SEF_EFFECT_COUNT; i++) {
            if (effect->owner != SEF_SLOT_EMPTY) {
                for (j = 0; j < SEF_EFFECT_LINE_COUNT; j++) {
                    handle = effect->lineHandles[j];
                    if (handle >= 0) {
                        sefDestroyLocalData(&_lineData[handle]);
                    }
                }
            }
            effect++;
        }
    }
}

/* Returns 0 while a battle movie plays. Otherwise returns 1 when no scheduler that is in use and not finished runs
 * effect_no. An effect_no of 0 stands for every scheduler. */
int x1_sefIsFinishEffect(int effect_no) {
    int active_count = 0;
    int scheduler_index;

    if (X1_OVERLAY_CALL(1, x1_MMvIsPlaying)() != 0) {
        return 0;
    }

    for (scheduler_index = 0; scheduler_index < SEF_SCHEDULER_COUNT; scheduler_index++) {
        SchedulerState *scheduler = &_scheduler[scheduler_index];

        if (scheduler->inUse != 0 && (scheduler->flags & SEF_SCHED_FINISHED) == 0) {
            if (effect_no == 0 || scheduler->effectNo == effect_no) {
                active_count++;
            }
        }
    }

    return active_count == 0;
}

/* Returns 1 when effect_no is not positive or no in-use scheduler maps to it. */
int x1_sefIsFinishEffect2(int effect_no) {
    int index;
    int running;

    running = 0;
    if (effect_no <= 0) {
        return 1;
    }
    for (index = 0; index < SEF_SCHEDULER_COUNT; index++) {
        if (_scheduler[index].inUse != 0 && sefCnvEtEffectNo(_scheduler[index].request.effect_no,
                                                             _scheduler[index].request.character_id) == effect_no) {
            running++;
        }
    }
    return running == 0;
}

void x1_sefSetLoadQue(int effect_no) {
    _sefLoadEftQue = effect_no;
}

int *x1_sefGetLoadQue(void) {
    return &_sefLoadEftQue;
}

void x1_sefExecLoadQue(void) {
    if (_sefLoadEftQue > 0) {
        x1_svFileLoadScript(0, _sefLoadEftQue);
    }
}

/* Frees the schedulers running effect_no, or every scheduler when effect_no is negative. */
void x1_sefKillEffect(int effect_no) {
    int index;

    for (index = 0; index < SEF_SCHEDULER_COUNT; index++) {
        if (_scheduler[index].inUse != 0 && (effect_no < 0 || _scheduler[index].effectNo == effect_no)) {
            x1_sefFreeScheduler(index);
        }
    }
}

void x1_sefHitEffect(void) {
    x1__hitFlag = 1;
}

/* Saves the state of every in-use scheduler into _savePrm. */
void x1_sefPushEffect(void) {
    int index;

    memset(_savePrm, 0, sizeof(_savePrm));
    for (index = 0; index < SEF_SAVE_PRM_COUNT; index++) {
        if (_scheduler[index].inUse != 0) {
            QuadwordCopyT0(&_savePrm[index].position, &_scheduler[index].position);
            QuadwordCopyT0(&_savePrm[index].rotation, &_scheduler[index].rotation);
            QuadwordCopyT0(&_savePrm[index].scale, &_scheduler[index].scale);
            _savePrm[index].savedActive = _scheduler[index].savedActive;
            _savePrm[index].caster = _scheduler[index].caster;
            _savePrm[index].target = _scheduler[index].target;
            _savePrm[index].casterUnit = _scheduler[index].casterUnit;
            _savePrm[index].targetUnit = _scheduler[index].targetUnit;
            _savePrm[index].flags = _scheduler[index].flags;
            _savePrm[index].effectNo = _scheduler[index].request.effect_no;
            _savePrm[index].display = _scheduler[index].display;
        }
    }
}

/*
 * Kills all effects, restores the schedulers saved by sefPushEffect, clears the
 * save area, and then calls sefProgressEffect(10).
 */
void x1_sefPopEffect(void) {
    SefSavePrm *save;
    int index;

    x1_sefKillEffect(-1);
    for (index = 0; index < SEF_SAVE_PRM_COUNT;) {
        if (_savePrm[index].savedActive != 0) {
            sefCreateEffectCf2(_savePrm[index].effectNo, &_savePrm[index].position, &_savePrm[index].rotation, index);
            QuadwordCopyT0(&_scheduler[index].scale, &_savePrm[index].scale);
            save = &_savePrm[index];
            _scheduler[index].savedActive = save->savedActive;
            _scheduler[index].caster = save->caster;
            _scheduler[index].target = save->target;
            _scheduler[index].casterUnit = save->casterUnit;
            _scheduler[index].targetUnit = save->targetUnit;
            _scheduler[index].flags = save->flags;
            _scheduler[index].display = save->display;
        }
        index++;
    }
    memset(_savePrm, 0, sizeof(_savePrm));
    x1_sefProgressEffect(10);
}

/* The context of the scheduler that is being stepped: a SefBattleData. */
unsigned char *x1_sefGetBattleData(void) {
    return (unsigned char *)&_battleData;
}

/* The damage null of the target for the size class of the current request. */
int x1_sefGetDmgNull(void) {
    return (_battleData.request.size >= 2) ? SEF_TARGET_DAMAGE_NULL_A : SEF_TARGET_DAMAGE_NULL_B;
}

/* The particle with a handle: a SefParticle. */
unsigned char *x1_sevGetPtAllocator(int allocator_index) {
    return (unsigned char *)&_ptAlloc.records[allocator_index];
}

void *x1_sevGetPtAllocator2(int allocator_index) {
    return &_ptAlloc.records[allocator_index];
}

/* The line with an index: a SefLineData. */
void *x1_sefGetLineAdr(int line_index) {
    if (line_index < 0) {
        return 0;
    }
    return &_lineData[line_index];
}

SchedulerState *x1_sefGetScheduler(void) {
    return _scheduler;
}

SchedulerState *x1_sefGetNowScheduler(void) {
    return _nowScheduler;
}

unsigned char *x1_sefGetParentLine(int line, int parent_local) {
    if (line >= 0 && parent_local >= 0) {
        return (unsigned char *)&_ptAlloc.records[parent_local];
    }
    return 0;
}

/* dest = float(scale_source) * scale + addend, for integer key vectors. */
void x1_sefScaleIVectorAdd(void *dest, void *scale_source, void *addend, float scale) {
    int32_t ints[4];
    Vector4 sum;

    __builtin_memcpy(ints, scale_source, 16);
    sum = zgs_vec_load(addend);
    zgs_vec_store(dest, zgs_vec_add_xyz(sum, zgs_vec_scale_xyz(sefIntsToFloats(ints), scale)));
}

/* Converts the vector at src from degrees to radians and stores it at dst. */
void x1_sefDeg2RadVector(Vector4 *dst, Vector4 *src) {
    *dst = zgs_vec_scale_xyz(*src, 0.017453292f);
}

void x1_sefMergeMatrixPos(Matrix4 *dest, Matrix4 *matrix, Vector4 *position) {
    QuadwordMergeMatrixPosition(dest, matrix, position);
}

/* dest = first + (next - first) * factor, where first is a key and next the key behind it. */
void x1_sefLerpVectorB(void *first, Vector4 *dest, float factor) {
    void *second = (char *)first + 10;

    *dest = sefLerpWords(x1_doubleword_load(first) >> 16, x1_doubleword_load(second) >> 16, factor);
}

/* Like sefLerpVectorB, on the four words at first and the four words 10 bytes behind them, with the result stored
 * as integers. */
void x1_sefLerpIVectorB(void *first, Vector4 *dest, float factor) {
    void *second = (char *)first + 10;

    sefStoreFixed(dest, sefLerpWords(x1_doubleword_load(first), x1_doubleword_load(second), factor));
}


/* Defined here, not with the data above: moving it before the functions that use it changes the original code or data
 * order. */
const char x1_badRangeParamFormat[24] = "bad range prm : %d";

const char x1_lineEmptyMessage[16] = "line empty!!";

/* JP: 敵キャラが追加できません : %d
 * EN: Cannot add enemy character : %d */
const char x1_addEnemyFailedFormat[32] =
    "\305\250\245\255\245\343\245\351\244\254\304\311\262\303\244\307\244\255\244\336\244\273\244\363 : %d";

/* JP: 指定ＩＤのキャラ(%d)は存在しません!!
 * EN: Character with the given ID (%d) does not exist!! */
const char x1_characterIdMissingFormat[40] = "\273\330\304\352\243\311\243\304\244\316\245\255\245\343\245\351(%d)"
                                          "\244\317\302\270\272\337\244\267\244\336\244\273\244\363!!";

const float x1_sef_rand_unit_scale_literal = 3.0518509447574615e-05f;

const float x1_offsetRadiusScale = 0.10000000149011612f;

const float x1_spherePosScale = 0.10000000149011612f;

const float x1_circlePosScale = 0.10000000149011612f;

const float x1_rotateXDegToRad = 0.01745329238474369f;

const float x1_rotateZDegToRad = 0.01745329238474369f;

const float x1_invShortMax = 3.0518509447574615e-05f;

const float x1_offsetYScale = 0.10000000149011612f;

float x1_particleSizeScale = 0.0099999997764825821f;

const float x1_gravityScale = 0.0010000000474974513f;

const float x1_heightScale = 0.0099999997764825821f;

const float x1_globalPositionScale = 0.10000000149011612f;

const float x1_parentPositionScale = 0.10000000149011612f;

const float x1_positionSourceScale = 0.10000000149011612f;

const float x1_analyzeAnimScale = 0.004999999888241291f;

float x1_randomRotationDegToRad = 0.01745329238474369f;

float x1_collisionProgressScale = 0.0099999997764825821f;

float x1_lightRangeScale = 0.0099999997764825821f;


int x1__nowEftNo = 0;
