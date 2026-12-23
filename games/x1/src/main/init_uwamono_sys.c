#include "common.h"
#include "shared.h"
#include "main/xgl_dma.h"
#include "main/xgl_2.h"
#include "main/sef.h"
#include "main/enemy_1.h"
#include "main/map_1.h"
#include "main/map_2.h"
#include "map_2.h"
#include "main/exm_2.h"
#include "main/game_loop_state.h"
#include "main/init_uwamono_sys.h"
#include "main/act_1.h"
#include "main/act_2.h"
#include "main/get.h"
#include "main/karakama_test.h"
#include "map_create_unit_peer.h"
#include "nml_model_set.h"
#include "main/outer_product.h"
#include "main/pause_menu_page_uwamono.h"
#include "main/script.h"
#include "main/set_motion.h"
#include "main/ssd_1.h"
#include "main/Undulate.h"
#include "main/vibration.h"
#include "main/xgl_cd.h"
#include "main/xgl_font.h"
#include "main/xgl_sound.h"
#include "x1_field_screens.h"
#include "x1_nml.h"
#include "engine/zgs_vec.h"
#include "zohar/zmem.h"

/*
 * The map object system (uwamono, "things placed on top"): the objects that stand on a
 * map and have game rules. The resident models of the item boxes, symbols and traps,
 * creation through Toolkit.getPeer, the breakable parts of the map model, the hidden
 * enemies and items behind them, shooting at objects, and the collision of actors, points
 * and segments with the objects.
 *
 * The objects are map units (MapUnitRecord, main/exm_2.h). Their state lives in the work
 * area UwamonoWork at +0x1a0, which the scripts fill with Unit.setArgs. The original read
 * the records through a dozen views of its own with the console's offsets. The port uses
 * the named members of MapUnitRecord, Actor and GameLoopState.
 */

#define UWAMONO_SYMBOL_PHASE_STEP 0.05f
#define WIND_POSITION_W 0.3f
#define WIND_DECAY 0.1f
#define UWAMONO_HIT_RADIUS_PADDING 0.1f
#define CROSS_CHECK_MAP_UNIT_HEIGHT 0.6f
#define SAVE_SYMBOL_PHASE_STEP 0.05f
#define SHOP_SYMBOL_PHASE_STEP 0.05f

/* uwamono_dat capacity (resident muobj models and textures) and the karakama tables read at start-up. */
#define UWAMONO_DAT_SIZE 0x50000
#define ITEM_BOX_TABLE_SIZE 0x12C8
#define EVT_ITEM_TABLE_SIZE 0x7F80
_Static_assert(sizeof(x1_ItemBoxTbl) == ITEM_BOX_TABLE_SIZE && sizeof(x1_EvtItemTbl) == EVT_ITEM_TABLE_SIZE,
               "the karakama tables have the sizes of their files");

/* Actors collide against a unit at 1.5 times their radius. */
#define UWAMONO_RADIUS_SCALE 1.5f
#define UWAMONO_BOX_HIT_MARGIN 0.15f
#define UWAMONO_AIM_HEIGHT_RANGE 0.3f
/* PORT: the range for a breakable part after a load away from a save point (x1_KowareLoadedAt). */
#define UWAMONO_AIM_HEIGHT_RANGE_LOADED 1.0f
/* The reach of a save or event symbol (game.c, SYMBOL_TRIGGER_RADIUS). */
#define UWAMONO_SAVE_SYMBOL_RADIUS 0.7f
#define UWAMONO_CROSS_HEIGHT_RANGE 0.3f
#define UWAMONO_BOUNCE_DAMPING 0.25f

/* Segment/unit crossing results: no crossing, and the "far away" start of the nearest search. */
#define CROSS_POINT_NONE (-1000.0f)
#define CROSS_POINT_FAR 65535.0f

/* Actor.flags: the actor is hidden (inactive). */
#define UWAMONO_ACTOR_HIDDEN 0x8

/* A breakable part is hidden and flagged broken on its third frame after the hit. */
#define UWAMONO_KOWARE_HIDE_COUNT 3

/* UnduParam.attrMask bit the box push sets on the actor's ground query. */
#define UWAMONO_UNDU_QUERY_NYURU 0x4000
/* UnduParam.attrMask: the query that probes the ground under an object. */
#define UWAMONO_UNDU_QUERY_PROBE 0x1000

/* An id beyond the resident range that Unit_CreateUwamono loads no model resource for. */
#define UWAMONO_ID_NO_LOAD 0x7013

/* Sound effect ids (xglSoundEffectNormalID) and the effect-resource ids (sefCreateEffectCf) used here. */
enum {
    UWAMONO_SE_CURSOR_MOVE = 3,
    UWAMONO_SE_AIM_LOCK = 0x10001,
    UWAMONO_SE_SHOOT = 0x10002,
    UWAMONO_SE_BREAK_MATERIAL0 = 0x10003, /* also the fallback */
    UWAMONO_SE_BREAK_MATERIAL1 = 0x10006,
    UWAMONO_SE_BREAK_MATERIAL2 = 0x10007
};

enum {
    UWAMONO_EFFECT_SHOT = 0x2de,
    UWAMONO_EFFECT_CURSOR = 0x2e2,      /* aim cursor on a unit that is not the current target */
    UWAMONO_EFFECT_CURSOR_AIMED = 0x2e3 /* aim cursor on the current target */
};

/* SchedulerState.flags of the aim cursor and the shot: 0x400 cleared, 0x4 set on the cursor. */
#define UWAMONO_EFFECT_FLAG_CLEARED 0x400
#define UWAMONO_EFFECT_FLAG_CURSOR 0x4

/* GameLoopState.shoot_control */
enum {
    UWAMONO_AIM_ENABLED = 0x1,      /* shooting at map units is possible */
    UWAMONO_AIM_HEIGHT_CHECK = 0x2, /* require the unit within UWAMONO_AIM_HEIGHT_RANGE of the actor's height */
    UWAMONO_AIM_LOOK_GROUND = 0x4,  /* test the line of sight against the ground (undulation) */
    UWAMONO_AIM_LOOK_UNITS = 0x8    /* test the line of sight against other map units */
};

/* GameLoopState.flags while the shoot motion plays. */
enum {
    UWAMONO_SYSTEM_SHOOT_MOTION = 0x4000,
    UWAMONO_SYSTEM_SHOOT_BUSY = 0x8000 /* blocks AimMapUnit */
};
#define UWAMONO_SHOOT_MOTION 14
/* Actor.attribute_flags bits of a conveyor floor, which release the aim. */
#define UWAMONO_CONVEYOR_ATTRIBUTE 0x0F000000
/* AnmSlot.flags bit that the shot clears while the motion plays. */
#define UWAMONO_SHOOT_ANIM_FLAG 8

/* Sound id layout: bank in bits 16..19, entry in the low 16 bits; 0xFFFF marks an unloaded bank. */
#define SOUND_ID_MAX 0xFFFFF
#define SOUND_ID_ENTRY_MASK 0xFFFF
#define SOUND_BANK_EMPTY 0xFFFF
#define UWAMONO_BGM_FADE_FRAMES 0x12C

/* DrawRadar: dot centre and range in GS fixed point, dot half size, radar units per world unit. */
#define RADAR_CENTER_X 0x8B00
#define RADAR_CENTER_Y 0x8900
#define RADAR_DEPTH 0xFFFFFF
#define RADAR_DOT_HALF_SIZE 0x20
#define RADAR_RANGE 0x3E1
#define RADAR_SCALE 64.0f

/* The nmlModelDirectSend mode of the sight lines, mode 5: copied data. */
#define UWAMONO_LINE_DIRECT_MODE 5

/* A point of the drawing space as xglRotTransPers writes it: x and y with 4 fraction bits,
 * the depth as an integer, and 1 / w. */
typedef union UwamonoScreenPoint {
    Vector4 vector;
    ZgsVecScreenPoint point;
} UwamonoScreenPoint;

/* A colour of the debug primitives, 0 to 255 per channel and alpha on the original scale. */
typedef struct UwamonoColor {
    int red;
    int green;
    int blue;
    int alpha;
} UwamonoColor;

/* One aim candidate of AimMapUnit. */
typedef struct UwamonoAimCandidate {
    int unitIndex;
    UwamonoScreenPoint screen;
    float distance;
} UwamonoAimCandidate;

/*
 * A sight line of SortLine, kept in the model library's frame memory until the flush
 * draws it. The original queued a line strip of the console's drawing commands (one
 * colour, the two screen points) as direct data of mode 5.
 */
typedef struct UwamonoSightLine {
    int x[2];
    int y[2];
    uint32_t z[2];
    uint32_t rgba;
} UwamonoSightLine;

extern MapUnitRecord x1_MapUnit[MAP_UNIT_COUNT];
extern Actor x1_actor[ACTOR_COUNT];
extern EnemyWorkEntry x1_enepc[ENEMY_COUNT];
extern UnitSequenceEntry x1_unitSequence[MAP_UNIT_COUNT];
extern unsigned char *x1_WorkEnd;

extern const char x1_createUwamonoUnitOverflowFormat[32];
extern const char x1_createKowaremonoUnitOverflowFormat[];
extern const float x1_mapUnitHitHeightScale;
extern const float x1_mapUnitHitBelowMargin;
extern const float x1_mapUnitPosHitHeightScale;
extern const float x1_mapUnitPosHitBelowMargin;
extern const float x1_crossActorHeightLimit;
extern const char x1_fieldResidentOverflowFormat[];
extern const char x1_uwamonoDatUsageFormat[];
extern const char x1_karakamaItemboxPath[];
extern const char x1_karakamaEvtItemPath[];
extern const char x1_lexFileExtension[];
extern const char x1_xtxFileExtension[];
extern const char x1_alreadyMapUnitFormat[];
extern const char x1_createUwamonoOverflowFormat[];
extern const char x1_setSizeFormat[];
extern const char x1_xyzVectorFormat[];
extern const char x1_illegalUwaNullFormat[];
extern const char x1_illegalUwamonoTypeFormat[];
extern const char x1_hitCheckMatrixFormat[];
extern const char x1_hitCheckPosFormat[];
extern const char x1_hitCheckLenRadiusFormat[];
extern const char x1_matrixHitLabel[];
extern const char x1_hitCheckLenFormat[];
extern const char x1_hitCheckXFormat[];
extern const char x1_hitCheckYFormat[];
extern const char x1_hitCheckZFormat[];
extern const char x1_hitCheckUFormat[];
extern const char x1_hitCheckVFormat[];
extern const char x1_hitCheckWFormat[];
extern const char x1_illegalKowareKindFormat[];
extern const char x1_breakableCreateErrorFormat[];
extern const char x1_createKowaremonoFormat[];
extern const char x1_brokenMethodName[];
extern const char x1_kowareDeleteFormat[];
extern float x1_activeCursolMinScale;
extern float x1_activeCursolScaleFloor;
extern float x1_nyuruCircleRadiusMargin;
extern float x1_nyuruMatrixStillThreshold;
extern float x1_nyuruMatrixStillEpsilon;
extern const char x1_shootMapUnitFormat[];
extern float x1_shootMotionSpeed;
extern float x1_shootProgressThreshold;
extern const float x1_uwamonoAreaHeightScale;
extern const float x1_uwamonoAreaLowerMargin;
extern float x1_crossCheckMapUnitPadding;
extern float x1_uwamonoMaxFallVelocity;
extern float x1_uwamonoGravity;
extern float x1_uwamonoFloorOffset;
extern float x1_uwamonoLandStopVelocity;
extern float x1_uwamonoBounceStopVelocity;
extern float x1_uwamonoHitHeightPadding;
extern float x1_aimMapUnitLookEpsilon;
extern float x1_nyuruCornerRadius;

/* The kinds' setups of other files: doors (init_map_door.c), traps (init_map_trap.c),
 * item boxes and item symbols (create_evt_item_get_task.c) and the drill (init_drill.c). */
extern void x1_InitMapDoor(MapUnitRecord *unit);
extern void x1_InitDrill(MapUnitRecord *unit);
extern void x1_InitMapTrap(MapUnitRecord *unit);
extern void x1_MAP_updateUnitTrap(MapUnitRecord *unit);
extern void x1_InitItemBox(MapUnitRecord *unit);
extern void x1_InitItemSymbol(MapUnitRecord *unit);
extern void x1_InitSpecialSymbol(MapUnitRecord *unit);
extern void x1_MAP_updateUnitItemBox(MapUnitRecord *unit);
extern void x1_MAP_drawUnitItemBox(MapUnitRecord *unit);
extern void x1_MAP_updateUnitItemSymbol(MapUnitRecord *unit);

/* Defined in pause_menu_page_uwamono.c, the field object debug page. */
extern void x1_DispCollUwamono(void);

/* Defined in Undulate.c: the ground query moves the sample by the move vector. */
extern void x1_UnduParamInit(UnduParam *query);
extern float x1_UnduCheck(float *sample, void *move, UnduParam *query);

/* Defined in outer_product.c. */
extern int x1_CheckCrossLine(const Vector4 *first_start, const Vector4 *first_end, const Vector4 *second_start,
                             const Vector4 *second_end);
extern void x1_CalcCrossPoint(const Vector4 *first, const Vector4 *second, const Vector4 *third,
                              const Vector4 *fourth, Vector4 *out);
extern int x1_CheckCrossCircle(const Vector4 *start, const Vector4 *end, const Vector4 *center, float radius);

/* Defined in exm_2.c: the wind that hair and cloth follow. */
extern void x1_EXM_SetWindStruct(EXM_WindState *state);

/* Defined in enemy_1.c. */
extern void x1_ACT_updateEnemy(Actor *self);

/* Defined in sef.c. */
extern void x1_sefDeleteEffectCf(SchedulerState *scheduler);

/* Defined in xgl_2.c. */
extern float x1_xglRotTransPers(Vector4 *out, Matrix4 matrix, Vector4 *point, int camera_id);

void x1_MAP_updateUnitSaveSymbol(MapUnitRecord *unit);
void x1_MAP_updateUnitShopSymbol(MapUnitRecord *unit);
void x1_MAP_updateUnitSymbol(MapUnitRecord *unit);
void x1_MAP_updateUnitKoware(MapUnitRecord *unit);
void x1_MapPartsShowUnit(MapUnitRecord *unit);
void x1_UwamonoPartsShow(void);
void x1_MAP_updateUnitHide(MapUnitRecord *unit);
void x1_MAP_updateUnitEnemy(Actor *enemy);
void x1_InitMapParts(MapUnitRecord *unit);
void x1_InitMapKoware(MapUnitRecord *unit);
void x1_InitSaveSymbol(MapUnitRecord *unit);
void x1_InitShopSymbol(MapUnitRecord *unit);
void x1_InitEvsSymbol(MapUnitRecord *unit);
void x1_InitRetSymbol(MapUnitRecord *unit);
void x1_CheckUwamonoHeight(MapUnitRecord *unit);
void x1_UwamonoBgmFunc(MapUnitRecord *unit);
int x1_HitCheckBox(Actor *x1_actor, MapUnitRecord *unit);
int x1_HitCheckBoxCorner(Actor *x1_actor, MapUnitRecord *unit);
int x1_HitCheckCorner(Actor *x1_actor, MapUnitRecord *unit);
int x1_HitCheckNyuru(Actor *x1_actor, MapUnitRecord *unit);
static int NyuruCircle(Actor *x1_actor, const MapUnitRecord *unit);
static int NyuruMatrix(Actor *x1_actor, MapUnitRecord *unit, int mode);
static void NyuruCorner(Actor *x1_actor, MapUnitRecord *unit);
void x1_CrossPointUwamonoAt(const Vector4 *first, const Vector4 *second, MapUnitRecord *unit, Vector4 *result);
void x1_CalcNearCrossPointCircle(const Vector4 *from, const Vector4 *to, MapUnitRecord *unit, Vector4 *out);
void x1_CalcNearCrossPointBox(const Vector4 *first, const Vector4 *second, MapUnitRecord *unit, Vector4 *result);
void x1_CheckNearPoint(const Vector4 *origin, const Vector4 *candA, const Vector4 *candB, Vector4 *out);
int x1_UwamonoAreaCheck(const Vector4 *position, MapUnitRecord *unit, float radius);
int x1_AreaCheckBox(const Vector4 *position, MapUnitRecord *unit, float radius);
int x1_CrossCheckMapUnitAt(Vector4 *first, Vector4 *second, MapUnitRecord *unit);
int x1_CrossCheckMapUnitCircle(const Vector4 *from, const Vector4 *to, MapUnitRecord *unit);
int x1_CrossCheckMapUnitBox(Vector4 *first, Vector4 *second, MapUnitRecord *unit);
int x1_AimHeightCheck(MapUnitRecord *unit);
int x1_AimMapUnit(void);
int x1_AimMapUnitLookCheck(MapUnitRecord *target);
static float CheckCornerDist(const Vector4 *position, MapUnitRecord *unit);
int x1_HitCheckUwamono(MapUnitRecord *self);
int x1_HitCheckUwamonoAt(MapUnitRecord *self, MapUnitRecord *unit);
int x1_HitCheckBoxUwamono(MapUnitRecord *self, MapUnitRecord *unit);
void x1_DrawSprite(const UwamonoScreenPoint *position, const UwamonoColor *color, int width, int height);
void x1_SortLine(const UwamonoScreenPoint *from, const UwamonoScreenPoint *to, int mode);

/* Loading resident field objects, followed by their hexadecimal identifier. */
const char x1_loadResidentObjectFormat[24] = "\xBE\xEF\xC3\xF3\xBE\xE5\xCA\xAA\xA5\xED\xA1\xBC\xA5\xC9 %x\n";

const char x1_illegalPartsTypeFormat[24] = "Illegal Parts Type %d\n";

const char x1_createSaveSymbolFormat[32] = "Create Save Symbol %f %f %f\n";

const char x1_createShopSymbolFormat[32] = "Create Shop Symbol %f %f %f\n";

/* The resident models and their texture sets, in uwamono_dat (UWAMONO_ID_RESIDENT_FIRST + index). */
void *x1_uwares_tbl[UWAMONO_RESIDENT_COUNT] = {0};

void *x1_xtxres_tbl[UWAMONO_RESIDENT_COUNT] = {0};

/* The wind that a breaking object blows on hair and cloth: a point wind at the object. */
EXM_WindState x1_uwaWind = {0};

UwamonoKowareKind x1_KowareKind_t[KOWARE_KIND_COUNT] = {{.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 1.0f, 0.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 601,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 2.0f, 0.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 602,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 3.0f, 0.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 603,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 1.0f, 1.0f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 604,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 2.0f, 1.0f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 605,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 3.0f, 1.0f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 606,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 1.0f, 1.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 607,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 2.0f, 1.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 608,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {3.0f, 3.0f, 1.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 609,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 1.0f, 0.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 628,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 2.0f, 0.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 629,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 3.0f, 0.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 630,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 1.0f, 1.0f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 631,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 2.0f, 1.0f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 632,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 3.0f, 1.0f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 633,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 1.0f, 1.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 634,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 2.0f, 1.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 635,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 3.0f, 1.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 636,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {2.5f, 2.0f, 2.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 637,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.25f, 1.0f, 1.0f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 658,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.25f, 2.0f, 1.0f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 659,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.25f, 3.0f, 1.0f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 660,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 1.0f, 1.0f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 661,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 2.0f, 1.0f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 662,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 3.0f, 1.0f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 663,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.75f, 1.0f, 1.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 664,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.75f, 2.0f, 1.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 665,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.75f, 3.0f, 1.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 666,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.25f, 2.0f, 2.0f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 667,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 1.0f, 0.25f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 688,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 2.0f, 0.25f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 689,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 3.0f, 0.25f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 690,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 1.0f, 0.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 691,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 2.0f, 0.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 692,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 3.0f, 0.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 693,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 1.0f, 0.75f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 694,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 2.0f, 0.75f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 695,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 3.0f, 0.75f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 696,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {2.0f, 2.0f, 1.25f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 697,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.125f, 2.25f, 0.75f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 718,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.75f, 2.25f, 0.125f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 719,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 4.0f, 0.5f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 601,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.875f, 4.0f, 0.3f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 601,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.375f, 2.25f, 0.125f, 0.0f},
                                                      .material = 0,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 601,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 1.0f, 0.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 610,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 2.0f, 0.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 611,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 3.0f, 0.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 612,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 1.0f, 1.0f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 613,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 2.0f, 1.0f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 614,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 3.0f, 1.0f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 615,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 1.0f, 1.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 616,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 2.0f, 1.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 617,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {3.0f, 3.0f, 1.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 618,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 1.0f, 0.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 638,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 2.0f, 0.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 639,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 3.0f, 0.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 640,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 1.0f, 1.0f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 641,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 2.0f, 1.0f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 642,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 3.0f, 1.0f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 643,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 1.0f, 1.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 644,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 2.0f, 1.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 645,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 3.0f, 1.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 646,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {2.5f, 2.0f, 2.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 647,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.25f, 1.0f, 1.0f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 668,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.25f, 2.0f, 1.0f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 669,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.25f, 3.0f, 1.0f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 670,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 1.0f, 1.0f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 671,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 2.0f, 1.0f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 672,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 3.0f, 1.0f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 673,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.75f, 1.0f, 1.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 674,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.75f, 2.0f, 1.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 675,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.75f, 3.0f, 1.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 676,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.25f, 2.0f, 2.0f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 677,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 1.0f, 0.25f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 698,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 2.0f, 0.25f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 699,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 3.0f, 0.25f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 700,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 1.0f, 0.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 701,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 2.0f, 0.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 702,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 3.0f, 0.5f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 703,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 1.0f, 0.75f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 704,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 2.0f, 0.75f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 705,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 3.0f, 0.75f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 706,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {2.0f, 2.0f, 1.25f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 707,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 1.0f, 0.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 619,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 2.0f, 0.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 620,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 3.0f, 0.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 621,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 1.0f, 1.0f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 622,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 2.0f, 1.0f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 623,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 3.0f, 1.0f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 624,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 1.0f, 1.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 625,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 2.0f, 1.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 626,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {3.0f, 3.0f, 1.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 627,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 1.0f, 0.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 648,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 2.0f, 0.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 649,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 3.0f, 0.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 650,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 1.0f, 1.0f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 651,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 2.0f, 1.0f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 652,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 3.0f, 1.0f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 653,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 1.0f, 1.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 654,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 2.0f, 1.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 655,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 3.0f, 1.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 656,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 1,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {2.5f, 2.0f, 2.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 657,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.25f, 1.0f, 1.0f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 678,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.25f, 2.0f, 1.0f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 679,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.25f, 3.0f, 1.0f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 680,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 1.0f, 1.0f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 681,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 2.0f, 1.0f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 682,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.5f, 3.0f, 1.0f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 683,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.75f, 1.0f, 1.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 684,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.75f, 2.0f, 1.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 685,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.75f, 3.0f, 1.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 686,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.25f, 2.0f, 2.0f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 687,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 1.0f, 0.25f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 708,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 2.0f, 0.25f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 709,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 3.0f, 0.25f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 710,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 1.0f, 0.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 711,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 2.0f, 0.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 712,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.0f, 3.0f, 0.5f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 713,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 1.0f, 0.75f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 714,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 2.0f, 0.75f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 715,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {1.5f, 3.0f, 0.75f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 716,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {2.0f, 2.0f, 1.25f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 717,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.125f, 2.25f, 0.75f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 601,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.75f, 2.25f, 0.125f, 0.0f},
                                                      .material = 1,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 601,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.125f, 2.25f, 0.75f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 601,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {0.75f, 2.25f, 0.125f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 601,
                                                      .unmodeled_28 = 0ULL},
                                                     {.shape = 2,
                                                      .unmodeled_01 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                                      .dimensions = {2.866f, 2.859f, 0.025f, 0.0f},
                                                      .material = 2,
                                                      .unmodeled_21 = {0, 0, 0},
                                                      .effectNo = 601,
                                                      .unmodeled_28 = 0ULL}};

/* The resident models and texture sets of the map objects, in the game range, where the
 * model library takes a model by its address. Allocated on the first start of a play
 * session and kept for the program's life, as the original's static area. */
static unsigned char *uwamono_dat;

/* The map model's part matrices, one 4 by 4 matrix per part, and their number. The
 * original found them at the byte offset +0x50 of the model file. Null without a map
 * model. */
static Matrix4 *UwamonoMapParts(NmlModel **model_out, int *count) {
    SubMapLoadState *map = x1_GameLoopState.map;
    NmlModel *model = map != 0 ? map->lex_file : 0;

    *model_out = model;
    if (model == 0) {
        *count = 0;
        return 0;
    }
    *count = model->partCount;
    return (Matrix4 *)((unsigned char *)model + model->weightedMatrixOffset);
}

/* The map model, whose parts the breakables show and hide. */
static NmlModel *UwamonoMapModel(void) {
    SubMapLoadState *map = x1_GameLoopState.map;

    return map != 0 ? map->lex_file : 0;
}

/* Reads one resident file to dataEnd and registers its twin, which stays for the session as
 * the data does (the resource resets of Game release the twins of the scenes' files). Returns
 * the next free byte, aligned to 16. */
static unsigned char *UwamonoReadResident(const char *path, unsigned char *dataEnd, void **slot) {
    int size;

    *slot = dataEnd;
    size = x1_xglCdReadFile(path, dataEnd, 0, 1);
    if (size > 0) {
        x1_nml_twin_register_resident(path, dataEnd);
        dataEnd += size;
    }
    return (unsigned char *)(((uintptr_t)dataEnd + 15) & ~(uintptr_t)15);
}

/* Reads the resident model and texture pairs into uwamono_dat, then the karakama item tables. */
void x1_InitUwamonoSys(void) {
    static ZmemScope *scope;
    char path[128];
    const char *paths[UWAMONO_RESIDENT_COUNT] = {
        "data\\obj\\muobj\\MU_001", "data\\obj\\muobj\\MU_002",  "data\\obj\\muobj\\MU_003",
        "data\\obj\\muobj\\MU_004", "data\\obj\\muobj\\Tre_001", "data\\obj\\muobj\\Save_P",
        "data\\obj\\muobj\\Shop_P", "data\\obj\\muobj\\Tre_002", "data\\obj\\muobj\\MU_009",
        "data\\obj\\muobj\\MU_010", "data\\obj\\muobj\\MU_011",  "data\\obj\\muobj\\MU_012",
        "data\\obj\\muobj\\MU_013", "data\\obj\\muobj\\MU_014"};
    unsigned char *dataEnd;
    int index;
    int size;

    if (uwamono_dat == 0) {
        scope = zmem_scope_open(ZMEM_SESSION, "x1 uwamono resident objects");
        uwamono_dat = zmem_alloc(scope, UWAMONO_DAT_SIZE, 64, "uwamono_dat");
    }
    dataEnd = uwamono_dat;
    for (index = 0; index < UWAMONO_RESIDENT_COUNT && dataEnd != 0; index++) {
        /* The original read past the end of the area when the files were larger. Each file
         * has to fit here: the next one is measured before it is read. */
        memset(path, 0, sizeof(path));
        strcpy(path, paths[index]);
        strcat(path, x1_lexFileExtension);
        if ((size_t)(dataEnd - uwamono_dat) + (size_t)x1_xglCdGetFileSize(path) > UWAMONO_DAT_SIZE)
            break;
        dataEnd = UwamonoReadResident(path, dataEnd, &x1_uwares_tbl[index]);

        memset(path, 0, sizeof(path));
        strcpy(path, paths[index]);
        strcat(path, x1_xtxFileExtension);
        if ((size_t)(dataEnd - uwamono_dat) + (size_t)x1_xglCdGetFileSize(path) > UWAMONO_DAT_SIZE)
            break;
        dataEnd = UwamonoReadResident(path, dataEnd, &x1_xtxres_tbl[index]);
    }

    size = (int)(dataEnd - uwamono_dat);
    if (index < UWAMONO_RESIDENT_COUNT) {
        printf(x1_fieldResidentOverflowFormat, size / 1024);
    } else {
        printf(x1_uwamonoDatUsageFormat, size / 1024, index);
    }

    memset(x1_ItemBoxTbl, 0, sizeof(x1_ItemBoxTbl));
    memset(x1_EvtItemTbl, 0, sizeof(x1_EvtItemTbl));
    if (x1_WorkEnd != 0) {
        unsigned char *workEnd = x1_WorkEnd;

        x1_xglCdReadFile(x1_karakamaItemboxPath, workEnd, 0, 1);
        memcpy(x1_ItemBoxTbl, workEnd, ITEM_BOX_TABLE_SIZE);
        x1_xglCdReadFile(x1_karakamaEvtItemPath, workEnd, 0, 1);
        memcpy(x1_EvtItemTbl, workEnd, EVT_ITEM_TABLE_SIZE);
    }

    x1_GameLoopState.shoot_control |= UWAMONO_AIM_ENABLED | UWAMONO_AIM_HEIGHT_CHECK;
    x1_GameLoopState.shoot_range = 3.0f;
}

/*
 * Returns the unit for a resource id. Serials below UWAMONO_SERIAL_RESOURCE_BASE
 * reuse an active unit with the same serial; otherwise a new unit is created.
 * The uwamono state is reset to its defaults.
 */
MapUnitRecord *x1_Unit_CreateUwamono(int index, int resourceId) {
    int slot;
    float identityScale;
    MapUnitRecord *unit = 0;
    UwamonoWork *work;
    UnitSequenceEntry *sequence;

    if (resourceId < UWAMONO_SERIAL_RESOURCE_BASE) {
        for (slot = 0; slot < MAP_UNIT_COUNT; slot++) {
            if (resourceId != x1_MapUnit[slot].serial) {
                continue;
            }
            if ((x1_MapUnit[slot].flags & MAP_UNIT_ACTIVE) == 0) {
                continue;
            }
            if (x1_printflg != 0) {
                printf(x1_alreadyMapUnitFormat, resourceId);
            }
            unit = &x1_MapUnit[slot];
            break;
        }
    }

    if (unit == 0) {
        unit = x1_MAP_createUnit(index, resourceId);
        if (unit == 0) {
            printf(x1_createUwamonoOverflowFormat);
            return 0;
        }
    }

    /* Load the resource unless the id is in the special or symbol ranges, or is 0x7013. */
    if (resourceId >= UWAMONO_SERIAL_RESOURCE_BASE + 1 &&
        ((unsigned int)(resourceId - UWAMONO_ID_SPECIAL_FIRST) >= UWAMONO_ID_SPECIAL_COUNT) &&
        ((unsigned int)(resourceId - UWAMONO_ID_SYMBOL_FIRST) >= UWAMONO_ID_SYMBOL_COUNT) &&
        (resourceId != UWAMONO_ID_NO_LOAD)) {
        x1_MAP_loadUnitResource(unit, resourceId);
    }

    identityScale = 1.0f;
    unit->flags = MAP_UNIT_ACTIVE | MAP_UNIT_NO_DRAW;
    unit->basis = unit->matrix;
    unit->actionNo = 0;
    unit->sequenceNo = 0;
    unit->sequenceSub = 0;
    unit->actionSub = 0;
    unit->position.x = 0.0f;
    unit->position.y = 0.0f;
    unit->position.z = 0.0f;
    unit->position.w = identityScale;

    work = &unit->uwamono;
    memset(work, 0, sizeof(*work));
    work->linkUnit = -1;
    work->kind = -1;
    work->hideActor = -1;
    work->shape = -1;
    work->fall = -1;
    work->material = -1;
    work->loopSound = -1;
    work->aimMask = -1;
    work->soundId = -1;
    work->closeSound = -1;
    work->effectNo = -1;
    work->methodArg = -1;
    unit->update = x1_InitUwamono;

    sequence = &x1_unitSequence[unit->slot];
    sequence->flags = 0;
    sequence->state = 0;
    sequence->pivot_x = 0;
    sequence->pivot_y = 0;
    sequence->pivot_z = 0;
    *mapSequencePivotW(sequence) = identityScale;
    sequence->axis_x = identityScale;
    sequence->axis_y = 0;
    sequence->axis_z = 0;
    sequence->mode = 0;
    sequence->method = 0;
    memset(sequence->unmodeled_18, 0, sizeof(sequence->unmodeled_18));
    sequence->transSequence = 0;
    sequence->rotateSequence = 0;
    sequence->motionSequence = 0;
    sequence->axis_w = identityScale;
    sequence->scaleSequence = 0;

    return unit;
}

/*
 * Gives a unit the resident model and texture set of its id, 0x7001 to 0x700E (the 14
 * entries of uwares_tbl and xtxres_tbl). 0x7012, the sound emitter, has none.
 */
void x1_MAP_LoadUwamonoResource(MapUnitRecord *unit, int resourceId) {
    int index;

    /* The original passed no value for the %x of the message. */
    printf(x1_loadResidentObjectFormat, resourceId);
    if (resourceId != UWAMONO_ID_SOUND && resourceId >= UWAMONO_SERIAL_RESOURCE_BASE) {
        index = resourceId - UWAMONO_ID_RESIDENT_FIRST;
        /* The original read outside the tables for an id beyond them. */
        if (index < 0 || index >= UWAMONO_RESIDENT_COUNT)
            return;
        unit->resourceStatus = x1_xtxres_tbl[index];
        unit->model = x1_uwares_tbl[index];
    }
}

/* Takes the map part unit->serial's matrix from the map model as the unit's basis, and its
 * translation and Y rotation as the unit's position and rotation. */
void x1_GetPartsPos(MapUnitRecord *unit) {
    NmlModel *model;
    int count;
    Matrix4 *table = UwamonoMapParts(&model, &count);
    float (*entry)[4];

    /* The original read the table of whatever was at the map's address. Without a map
     * model, or for a part it does not have, the unit keeps its own matrix. */
    if (table == 0 || unit->serial < 0 || unit->serial >= count)
        return;
    entry = table[unit->serial];

    unit->basis = entry;
    unit->position.x = entry[3][0];
    unit->position.y = entry[3][1];
    unit->position.z = entry[3][2];
    unit->position.w = 1.0f;
    unit->rotation.x = 0.0f;
    unit->rotation.y = atan2f(entry[2][0], entry[2][2]);
    unit->rotation.z = 0.0f;
}

/* An enemy ran into the object: signal 2 breaks it without firing it. */
void x1_SendBrokenSignal(MapUnitRecord *unit) {
    unit->uwamono.signal = 2;
}

/*
 * Sets a breakable part's dimensions from its base size, or from its kind
 * table entry when no base size is set, then applies the size offsets.
 */
void x1_GetPartsSize(MapUnitRecord *unit) {
    UwamonoWork *work = &unit->uwamono;
    short kindIndex = work->kind;

    /* The original read outside the kind table for a kind that the script left out. */
    if (kindIndex < 0 || kindIndex >= KOWARE_KIND_COUNT)
        kindIndex = 0;
    if (work->shape == -1) {
        work->shape = x1_KowareKind_t[kindIndex].shape;
    }
    if (work->size[0] > 0.0f) {
        unit->dimensions.x = work->size[0] * 0.5f;
        unit->dimensions.y = work->size[1];
        unit->dimensions.z = work->size[2] * 0.5f;
        if (x1_printflg != 0) {
            printf(x1_setSizeFormat);
            printf(x1_xyzVectorFormat, (double)work->size[0], (double)work->size[1], (double)work->size[2]);
        }
    } else {
        unit->dimensions = x1_KowareKind_t[kindIndex].dimensions;
    }
    unit->dimensions.x += work->sizeOffset[0] * 0.5f;
    unit->dimensions.y += work->sizeOffset[1];
    unit->dimensions.z += work->sizeOffset[2] * 0.5f;
    if (work->material == -1) {
        work->material = x1_KowareKind_t[kindIndex].material;
    }
    if (work->effectNo == -1) {
        work->effectNo = x1_KowareKind_t[kindIndex].effectNo;
    }
}

/* Deletes the unit's effects, and stops its loop sound when it plays one. */
void x1_ClearUwamonoEffect(MapUnitRecord *unit) {
    int i;

    for (i = 0; i < 3; i++) {
        if (unit->effectCf[i] != 0) {
            x1_sefDeleteEffectCf(unit->effectCf[i]);
            unit->effectCf[i] = 0;
        }
    }
    if (unit->uwamono.loopSound > 0) {
        x1_xglSoundEffectStopID(unit->uwamono.loopSound, unit->slot + 1);
        unit->uwamono.loopSound = -1;
    }
}

signed char x1_GetUwamonoSignal(MapUnitRecord *unit) {
    return unit->uwamono.signal;
}

/* The first update of a map object, one frame after its creation, when the script has
 * written its arguments: probes the ground under it, then runs the setup of its type. */
void x1_InitUwamono(MapUnitRecord *unit) {
    UwamonoWork *work = &unit->uwamono;
    UnduParam parameters;

    unit->flags &= ~MAP_UNIT_NO_DRAW;
    if (work->type == 0) {
        printf(x1_illegalUwaNullFormat, unit->serial, unit->slot);
        unit->serial = -1;
        unit->update = 0;
        return;
    }

    if (work->fall == -1) {
        work->fall = 0;
    }
    x1_UnduParamInit(&parameters);
    parameters.header = x1_UnduDataGetHeader(0, UNDU_HEADER_DIRECT);
    if (work->useHeightTable != 0) {
        parameters.attrMask |= UNDU_QUERY_HEIGHT_TABLE;
    }
    if (x1_UnduCheck(&unit->position.x, 0, &parameters) == UNDU_NO_HEIGHT && work->useHeightTable == 0) {
        work->fall = 0;
    }

    if (unit->serial < UWAMONO_SERIAL_RESOURCE_BASE) {
        x1_InitMapParts(unit);
        return;
    }

    switch (work->type) {
    case UWAMONO_TYPE_ITEM_BOX: x1_InitItemBox(unit); return;
    case UWAMONO_TYPE_ITEM_SYMBOL: x1_InitItemSymbol(unit); return;
    case UWAMONO_TYPE_TRAP: x1_InitMapTrap(unit); return;
    case UWAMONO_TYPE_SAVE_SYMBOL: x1_InitSaveSymbol(unit); return;
    case UWAMONO_TYPE_SHOP_SYMBOL: x1_InitShopSymbol(unit); return;
    case UWAMONO_TYPE_EVS_SYMBOL: x1_InitEvsSymbol(unit); return;
    case UWAMONO_TYPE_RET_SYMBOL: x1_InitRetSymbol(unit); return;
    case UWAMONO_TYPE_SPECIAL_SYMBOL: x1_InitSpecialSymbol(unit); return;
    default:
        printf(x1_illegalUwamonoTypeFormat, work->type);
        unit->update = 0;
        return;
    }
}

/* Dispatches a map part to the setup of its type; an unknown type stops the unit. */
void x1_InitMapParts(MapUnitRecord *unit) {
    unit->model = 0;
    switch (unit->uwamono.type) {
    case UWAMONO_TYPE_KOWARE: x1_InitMapKoware(unit); break;
    case UWAMONO_TYPE_DOOR: x1_InitMapDoor(unit); break;
    case UWAMONO_TYPE_DRILL: x1_InitDrill(unit); break;
    default:
        printf(x1_illegalPartsTypeFormat, unit->uwamono.type);
        unit->update = 0;
        break;
    }
}

/*
 * Initializes a breakable map part: reads its position and size, sets its update
 * and makes its model part visible. An out-of-range serial is reported and
 * disables the part.
 */
void x1_InitMapKoware(MapUnitRecord *unit) {
    NmlModel *model;
    int partCount;
    UwamonoWork *work = &unit->uwamono;
    short kindIndex = work->kind;

    UwamonoMapParts(&model, &partCount);
    if (kindIndex < 0) {
        printf(x1_illegalKowareKindFormat, kindIndex);
    }
    x1_GetPartsPos(unit);
    x1_GetPartsSize(unit);
    if (work->aimMask == -1) {
        work->aimMask = 1;
    }
    unit->flags = 0;
    unit->update = x1_MAP_updateUnitKoware;
    x1_CreateUwamonoCommon(unit);
    x1_SetHideObject(unit);
    if (unit->serial >= 0 && unit->serial < partCount) {
        x1_nmlModelSetPartsVisible(model, unit->serial, 1);
    } else {
        printf(x1_breakableCreateErrorFormat, unit->serial);
        unit->serial = -1;
        unit->update = 0;
    }
    if (x1_printflg != 0) {
        printf(x1_createKowaremonoFormat, unit->serial, kindIndex, (double)unit->position.x, (double)unit->position.y,
               (double)unit->position.z);
    }
}

/* The placement matrix of a symbol from its position and rotation, which is also its basis. */
static void UwamonoSymbolMatrix(MapUnitRecord *unit) {
    x1_xglMatrixStackUnit();
    x1_xglMatrixStackTrans(&unit->position.x);
    x1_xglMatrixStackRotX(unit->rotation.x);
    x1_xglMatrixStackRotY(unit->rotation.y);
    x1_xglMatrixStackRotZ(unit->rotation.z);
    x1_xglMatrixStackSave(unit->matrix);
    unit->basis = unit->matrix;
}

/* Initializes a save point symbol: the resident Save_P model, its placement, its update. */
void x1_InitSaveSymbol(MapUnitRecord *unit) {
    UwamonoWork *work = &unit->uwamono;

    unit->resourceStatus = x1_xtxres_tbl[5];
    unit->model = x1_uwares_tbl[5];
    UwamonoSymbolMatrix(unit);

    if (work->shape == -1) {
        work->shape = 0;
    }
    work->aimMask = 0;
    unit->update = x1_MAP_updateUnitSaveSymbol;
    unit->flags |= MAP_UNIT_ACTIVE;
    unit->flags |= MAP_UNIT_SAVE_SYMBOL;

    if (x1_printflg != 0) {
        printf(x1_createSaveSymbolFormat, (double)unit->position.x, (double)unit->position.y, (double)unit->position.z);
    }
}

/* Initializes a shop symbol: the resident Shop_P model, its placement, its update. */
void x1_InitShopSymbol(MapUnitRecord *unit) {
    UwamonoWork *work = &unit->uwamono;

    unit->resourceStatus = x1_xtxres_tbl[6];
    unit->model = x1_uwares_tbl[6];
    UwamonoSymbolMatrix(unit);

    if (work->shape == -1) {
        work->shape = 0;
    }
    work->aimMask = 0;
    unit->update = x1_MAP_updateUnitShopSymbol;
    unit->flags |= MAP_UNIT_ACTIVE;
    unit->flags |= MAP_UNIT_SHOP_SYMBOL;

    if (x1_printflg != 0) {
        printf(x1_createShopSymbolFormat, (double)unit->position.x, (double)unit->position.y, (double)unit->position.z);
    }
}

/* Initializes an EVS symbol: its placement and its update. It keeps the model of its id. */
void x1_InitEvsSymbol(MapUnitRecord *unit) {
    UwamonoWork *work = &unit->uwamono;

    UwamonoSymbolMatrix(unit);
    if (work->shape == -1) {
        work->shape = 0;
    }
    work->aimMask = 0;
    unit->update = x1_MAP_updateUnitSymbol;
    unit->flags = unit->flags | MAP_UNIT_ACTIVE;
    if (x1_printflg == 0)
        return;
    printf(x1_createShopSymbolFormat, (double)unit->position.x, (double)unit->position.y, (double)unit->position.z);
}

/* Initializes a return symbol: its placement and its update. It keeps the model of its id. */
void x1_InitRetSymbol(MapUnitRecord *unit) {
    UwamonoWork *work = &unit->uwamono;

    UwamonoSymbolMatrix(unit);
    if (work->shape == -1) {
        work->shape = 0;
    }
    work->aimMask = 0;
    unit->update = x1_MAP_updateUnitSymbol;
    unit->flags |= MAP_UNIT_ACTIVE;

    if (x1_printflg != 0) {
        printf(x1_createShopSymbolFormat, (double)unit->position.x, (double)unit->position.y, (double)unit->position.z);
    }
}

/*
 * Links the surprises of a new object: an enemy actor that stays hidden at the object
 * until it breaks, and a hidden unit (an item box, an item symbol, a breakable or a trap)
 * that appears where the object was.
 */
void x1_SetHideObject(MapUnitRecord *created) {
    UwamonoWork *work = &created->uwamono;
    signed char actorIndex = work->hideActor;
    signed char mapUnitIndex;

    if (actorIndex >= 0 && actorIndex < ACTOR_COUNT) {
        unsigned char slot = created->slot;
        Actor *enemy = &x1_actor[actorIndex];

        enemy->update = x1_MAP_updateUnitEnemy;
        /* The original wrote the enemy record of the actor's number without a check. */
        if (enemy->number < ENEMY_COUNT) {
            x1_enepc[enemy->number].action = 0;
            x1_enepc[enemy->number].hidden_unit = slot;
        }
        enemy->position = created->position;
        enemy->rotation.x = 0.0f;
        enemy->rotation.y = 0.0f;
        enemy->rotation.z = 0.0f;
        x1_ACT_updateEnemy(enemy);
        enemy->flags |= UWAMONO_ACTOR_HIDDEN;
    }

    mapUnitIndex = work->linkUnit;
    if (mapUnitIndex >= 0 && mapUnitIndex < MAP_UNIT_COUNT) {
        MapUnitRecord *unit = &x1_MapUnit[mapUnitIndex];
        SchedulerState *effect = unit->effectCf[0];
        NmlModel *model;
        int partCount;

        UwamonoMapParts(&model, &partCount);
        unit->hide_link = created->slot;
        unit->position = created->position;
        unit->update = x1_MAP_updateUnitHide;
        unit->flags |= MAP_UNIT_HIDDEN | MAP_UNIT_NO_DRAW;
        unit->draw = 0;
        if (effect != 0) {
            effect->display = 0;
        }
        if (unit->uwamono.type == UWAMONO_TYPE_KOWARE) {
            if (unit->serial >= 0 && unit->serial < partCount) {
                x1_nmlModelSetPartsVisible(model, unit->serial, 0);
                return;
            }
            printf(x1_breakableCreateErrorFormat, unit->serial);
            unit->serial = -1;
            unit->update = 0;
        }
    }
}

/* Hides the model part of every breakable part recorded in the shoot list. */
void x1_GameStateRestoreKoware(void) {
    int index = 0;

    while (index < MAP_UNIT_COUNT && x1_GameLoopState.shoot_units[index] != -1) {
        NmlModel *model = UwamonoMapModel();

        if (model != 0)
            x1_nmlModelSetPartsVisible(model, x1_GameLoopState.shoot_units[index], 0);
        ++index;
    }
}

/* Clears the shoot list, runs the update of each active map unit, then unlocks the units. */
void x1_SetMapUwamono(void) {
    MapUnitRecord *unit = x1_MapUnit;
    short *shootUnit = x1_GameLoopState.shoot_units;
    int remaining = MAP_UNIT_COUNT - 1;

    do {
        *shootUnit++ = -1;
        if (unit->flags & MAP_UNIT_ACTIVE) {
            if (unit->update)
                unit->update(unit);
        }
        --remaining;
        ++unit;
    } while (remaining >= 0);
    x1_UnlockMapUnit();
}

/*
 * PORT: where a loaded save placed the player, kept as long as the shoot list: until the scene
 * changes. The console saves only at symbols. A save made anywhere else (saves.save_anywhere, the
 * automatic save) can load behind a breakable part that the player had broken to get there and that
 * the scene has made again. Some of those parts can only be aimed at from their other side, because
 * the floor behind them is lower than UWAMONO_AIM_HEIGHT_RANGE allows (MC_KAS16, part 15), and the
 * player could not leave.
 */
static int kowareLoaded;
static Vector4 kowareLoadedPosition;

void x1_KowareLoadedAt(const Vector4 *position) {
    kowareLoaded = 1;
    kowareLoadedPosition = *position;
}

/* 1 when the scene was entered by a save that was made away from its save and event symbols. */
static int KowareLoadedAwayFromSymbol(void) {
    int index;

    if (!kowareLoaded)
        return 0;
    for (index = 0; index < MAP_UNIT_COUNT; index++) {
        const MapUnitRecord *unit = &x1_MapUnit[index];

        if (unit->serial == -1 || !(unit->flags & MAP_UNIT_ACTIVE))
            continue;
        if (!(unit->flags & MAP_UNIT_SAVE_SYMBOL) && unit->uwamono.type != UWAMONO_TYPE_EVS_SYMBOL)
            continue;
        if (x1_CheckDist3D(&kowareLoadedPosition, &unit->position) < UWAMONO_SAVE_SYMBOL_RADIUS)
            return 0;
    }
    return 1;
}

/* Fills the shoot list with -1 and unlocks the map units. */
void x1_ResetShootSys(void) {
    int index;

    kowareLoaded = 0;
    for (index = MAP_UNIT_COUNT - 1; index >= 0; index--) {
        x1_GameLoopState.shoot_units[index] = -1;
    }
    x1_UnlockMapUnit();
}

/* Creates a trap at a position and Y rotation with a cleared work area. */
MapUnitRecord *x1_CreateUwamono(float x, float y, float z, float rotationY, int resourceId) {
    MapUnitRecord *unit = x1_MAP_createUnit(-1, resourceId);
    UwamonoWork *work;
    int inactiveValue;

    if (unit == 0) {
        printf(x1_createUwamonoUnitOverflowFormat);
        return 0;
    }
    x1_MAP_loadUnitResource(unit, resourceId);
    work = &unit->uwamono;
    memset(work, 0, sizeof(*work));
    inactiveValue = -1;
    work->damageRadius = 3.0f;
    work->fall = 1;
    work->linkUnit = inactiveValue;
    work->hideActor = inactiveValue;
    work->material = inactiveValue;
    work->aimMask = 1;
    unit->position.x = x;
    unit->position.y = y;
    unit->position.z = z;
    unit->position.w = 1.0f;
    unit->rotation.y = rotationY;
    unit->rotation.x = 0.0f;
    unit->rotation.z = 0.0f;
    x1_InitMapTrap(unit);
    return unit;
}

/* Creates a breakable map part at its parts-table position, with the shape, dimensions and
 * material of its kind. */
MapUnitRecord *x1_CreateKowaremono(short resourceId, short kindIndex) {
    MapUnitRecord *unit = x1_MAP_createUnit(-1, resourceId);
    UwamonoWork *work;

    if (unit == 0) {
        printf(x1_createKowaremonoUnitOverflowFormat);
        return 0;
    }
    /* The original read outside the kind table for a kind beyond it. */
    if (kindIndex < 0 || kindIndex >= KOWARE_KIND_COUNT)
        kindIndex = 0;
    x1_GetPartsPos(unit);
    work = &unit->uwamono;
    if (work->shape == -1) {
        work->shape = x1_KowareKind_t[kindIndex].shape;
    }
    unit->dimensions = x1_KowareKind_t[kindIndex].dimensions;
    if (work->material == -1) {
        work->material = x1_KowareKind_t[kindIndex].material;
    }
    unit->flags = 0;
    x1_CreateUwamonoCommon(unit);
    unit->update = x1_MAP_updateUnitKoware;
    return unit;
}

void x1_CreateUwamonoCommon(MapUnitRecord *unit) {
    unit->actionNo = 0;
    unit->flags |= MAP_UNIT_ACTIVE;
    unit->sequenceNo = 0;
    unit->sequenceSub = 0;
    unit->actionSub = 0;
}

/*
 * Per-frame update of a breakable part. On its first hit it is recorded in the
 * shoot list and plays the break effects and sound. Its model is hidden after
 * UWAMONO_KOWARE_HIDE_COUNT frames, and the part is removed after its frame limit.
 */
void x1_MAP_updateUnitKoware(MapUnitRecord *unit) {
    UwamonoWork *work = &unit->uwamono;
    int slot;

    if (work->aimMask != 0) {
        x1_DrawActiveCursol(unit);
    }
    x1_UwamonoCommonFunc(unit);

    switch (unit->actionSub) {
    case 0:
        if (work->signal == 0) {
            return;
        }
        unit->actionSub = 1;
        for (slot = 0; slot < MAP_UNIT_COUNT; slot++) {
            if (x1_GameLoopState.shoot_units[slot] == -1) {
                x1_GameLoopState.shoot_units[slot] = unit->serial;
                break;
            }
        }

        x1_Vibration_Set_Strong(255, 32, 30);
        x1_UwamonoBrokenSe(unit);
        x1_sefCreateEffectCf(work->effectNo, &unit->position, &unit->rotation);
        x1_ClearUwamonoEffect(unit);
        x1_SetUwaWind(unit);
        if (work->methodArg != -1) {
            x1_GameLoopState.event_sub_id = 0;
            x1_CallMethod_I(x1_brokenMethodName, work->methodArg);
        }
        return;
    case 1: break;
    default: return;
    }
    unit->sequenceNo++;
    if (unit->sequenceNo >= UWAMONO_KOWARE_HIDE_COUNT) {
        NmlModel *model = UwamonoMapModel();

        if (model != 0)
            x1_nmlModelSetPartsVisible(model, unit->serial, 0);
        unit->flags |= MAP_UNIT_BROKEN;
    }
    if (work->frameLimit < unit->sequenceNo) {
        if (x1_printflg != 0) {
            printf(x1_kowareDeleteFormat, unit->serial, unit->slot);
        }
        unit->update = 0;
        unit->flags = 0;
        unit->serial = -1;
        x1_EXM_ClearWindStruct();
    }
}

/* Keeps an enemy hidden in an object hidden until the object breaks, then lets it out
 * where the object was, turned to the player. */
void x1_MAP_updateUnitEnemy(Actor *enemy) {
    unsigned char linkedUnitId = enemy->number < ENEMY_COUNT ? x1_enepc[enemy->number].hidden_unit : 0;

    if (linkedUnitId >= MAP_UNIT_COUNT || !x1_MapUnit[linkedUnitId].actionSub) {
        enemy->flags |= UWAMONO_ACTOR_HIDDEN;
    } else {
        enemy->position = x1_MapUnit[linkedUnitId].position;
        enemy->flags &= ~UWAMONO_ACTOR_HIDDEN;
        enemy->update = x1_ACT_updateEnemy;
        x1_GameLoopState.event_sub_id = 0;
        enemy->target_angle = (enemy->rotation.y =
                                   x1_Get_Angle(&enemy->position, &x1_GameLoopState.controlled_actor->position));
    }
}

/*
 * Per-frame update of a hidden map unit: follows its linked unit while that unit
 * is active, then sets the update and draw functions for its kind.
 */
void x1_MAP_updateUnitHide(MapUnitRecord *unit) {
    UwamonoWork *work = &unit->uwamono;
    SchedulerState *effect;
    MapUnitRecord *linked = &x1_MapUnit[unit->hide_link < MAP_UNIT_COUNT ? unit->hide_link : 0];

    if (linked->actionSub == 0) {
        unit->flags |= MAP_UNIT_HIDDEN;
        work->fall = 0;
        effect = unit->effectCf[0];
        if (effect != 0) {
            effect->display = 0;
        }
        return;
    }

    unit->position = linked->position;
    unit->flags &= ~MAP_UNIT_HIDDEN;
    work->fall = 1;
    effect = unit->effectCf[0];
    if (effect != 0) {
        effect->display = 1;
    }
    unit->basis[3][0] = unit->position.x;
    unit->basis[3][1] = unit->position.y;
    unit->basis[3][2] = unit->position.z;

    switch (work->type) {
    case UWAMONO_TYPE_ITEM_BOX:
        unit->update = x1_MAP_updateUnitItemBox;
        unit->draw = x1_MAP_drawUnitItemBox;
        break;
    case UWAMONO_TYPE_ITEM_SYMBOL:
        unit->flags &= ~MAP_UNIT_NO_DRAW;
        unit->update = x1_MAP_updateUnitItemSymbol;
        break;
    case UWAMONO_TYPE_KOWARE: {
        NmlModel *model;
        int partCount;

        UwamonoMapParts(&model, &partCount);
        unit->flags &= ~MAP_UNIT_NO_DRAW;
        unit->update = x1_MAP_updateUnitKoware;
        if (unit->serial < 0 || unit->serial >= partCount) {
            printf(x1_breakableCreateErrorFormat, unit->serial);
            unit->serial = -1;
            unit->update = 0;
        } else {
            x1_nmlModelSetPartsVisible(model, unit->serial, 1);
        }
        break;
    }
    case UWAMONO_TYPE_TRAP:
        unit->flags &= ~MAP_UNIT_NO_DRAW;
        unit->update = x1_MAP_updateUnitTrap;
        break;
    default: break;
    }
}

void x1_MAP_updateUnitSaveSymbol(MapUnitRecord *unit) {
    unit->rotation.y += SAVE_SYMBOL_PHASE_STEP;
    if (x1_CheckDist3D(&x1_GameLoopState.controlled_actor->position, &unit->position) < 0.0f)
        return;
}

void x1_MAP_updateUnitShopSymbol(MapUnitRecord *unit) {
    unit->rotation.y += SHOP_SYMBOL_PHASE_STEP;
    if (x1_CheckDist3D(&x1_GameLoopState.controlled_actor->position, &unit->position) < 0.0f)
        return;
}

void x1_MAP_updateUnitSymbol(MapUnitRecord *unit) {
    unit->rotation.y = unit->rotation.y + UWAMONO_SYMBOL_PHASE_STEP;
}

/* Blows a point wind from the middle of the unit's height on hair and cloth. */
void x1_SetUwaWind(MapUnitRecord *unit) {
    EXM_WindState *wind = &x1_uwaWind;
    float heightDelta;

    wind->mode = 2;
    wind->direction = unit->position;
    heightDelta = unit->height * 0.5f;
    wind->direction.w = WIND_POSITION_W;
    wind->shake_power = WIND_DECAY;
    wind->shake_time = 1.0f;
    wind->shake_rad = 0.0f;
    wind->direction.y += heightDelta;
    x1_EXM_SetWindStruct(wind);
}

/* Plays the break sound: the unit's own sound id when set, otherwise the one for its material. */
void x1_UwamonoBrokenSe(MapUnitRecord *unit) {
    UwamonoWork *work = &unit->uwamono;
    int soundId = work->soundId;
    int channel = unit->slot + 1;

    if (soundId != -1) {
        x1_xglSoundEffectNormalID(soundId, channel);
        return;
    }
    switch (work->material) {
    case 0: x1_xglSoundEffectNormalID(UWAMONO_SE_BREAK_MATERIAL0, channel); break;
    case 1: x1_xglSoundEffectNormalID(UWAMONO_SE_BREAK_MATERIAL1, channel); break;
    case 2: x1_xglSoundEffectNormalID(UWAMONO_SE_BREAK_MATERIAL2, channel); break;
    default: x1_xglSoundEffectNormalID(UWAMONO_SE_BREAK_MATERIAL0, channel); break;
    }
}

/* Creates an aim cursor effect on the unit, scaled by its size between floor and 2. */
static SchedulerState *UwamonoCreateCursor(MapUnitRecord *unit, int effectNo, float floor) {
    SchedulerState *effect = x1_sefCreateEffectCf(effectNo, 0, 0);
    float scale;

    if (effect == 0)
        return 0;
    scale = (unit->dimensions.x + unit->dimensions.y + unit->dimensions.z) / 3.0f;
    scale = scale * floor;
    effect->casterUnit = unit;
    effect->flags = (effect->flags & ~UWAMONO_EFFECT_FLAG_CLEARED) | UWAMONO_EFFECT_FLAG_CURSOR;
    if (scale < floor)
        scale = floor;
    if (scale > 2.0f)
        scale = 2.0f;
    effect->scale.z = scale;
    effect->scale.y = scale;
    effect->scale.x = scale;
    return effect;
}

/*
 * Shows the cursor effect of a selectable unit: the aimed cursor on the aimed
 * unit, the plain cursor on the others, and none when the unit is signalled or
 * not selectable. effectCf[1] is the plain cursor and effectCf[2] the aimed cursor.
 */
void x1_DrawActiveCursol(MapUnitRecord *unit) {
    if (unit->uwamono.signal == 1 || !(unit->flags & MAP_UNIT_SELECTABLE)) {
        if (unit->effectCf[1] != 0) {
            x1_sefDeleteEffectCf(unit->effectCf[1]);
            unit->effectCf[1] = 0;
        }
        if (unit->effectCf[2] != 0) {
            x1_sefDeleteEffectCf(unit->effectCf[2]);
            unit->effectCf[2] = 0;
        }
    } else if (x1_GameLoopState.aim_unit_index == unit->slot) {
        if (unit->effectCf[1] != 0) {
            x1_sefDeleteEffectCf(unit->effectCf[1]);
            unit->effectCf[1] = 0;
        }
        if (unit->effectCf[2] == 0) {
            unit->effectCf[2] = UwamonoCreateCursor(unit, UWAMONO_EFFECT_CURSOR_AIMED, x1_activeCursolMinScale);
        }
    } else {
        if (unit->effectCf[2] != 0) {
            x1_sefDeleteEffectCf(unit->effectCf[2]);
            unit->effectCf[2] = 0;
        }
        if (unit->effectCf[1] == 0) {
            unit->effectCf[1] = UwamonoCreateCursor(unit, UWAMONO_EFFECT_CURSOR, x1_activeCursolScaleFloor);
        }
    }
}

/* Nonzero when the unit takes part in the collision: alive, shown to it, with a shape. */
static int UwamonoCollides(const MapUnitRecord *unit) {
    return unit->serial != -1 && !(unit->flags & MAP_UNIT_HIDDEN) && unit->uwamono.shape != 0 &&
           (unit->flags & MAP_UNIT_ACTIVE);
}

/* Returns the index of the first active, visible map unit whose collision test hits the actor, or -1. */
int x1_HitCheckMapUnit(Actor *x1_actor) {
    int index = 0;

    do {
        MapUnitRecord *unit = &x1_MapUnit[index];
        if (UwamonoCollides(unit) && x1_HitCheckMapUnitAt(x1_actor, unit)) {
            return index;
        }
        ++index;
    } while (index < MAP_UNIT_COUNT);
    return -1;
}

/*
 * Collision test that pushes the actor out of the map units it hits. Returns 1
 * when the actor was pushed clear of every hit unit, otherwise 0.
 */
int x1_HitCheckMapUnitWithNyuru(Actor *x1_actor) {
    int candidates[MAP_UNIT_COUNT];
    int count;
    int index;
    int candidate;
    AlignedVector4 position;
    Vector4 displacement;
    UnduParam savedQuery;

    for (index = MAP_UNIT_COUNT - 1; index >= 0; index--) {
        candidates[index] = -1;
    }

    count = 0;
    for (index = 0; index < MAP_UNIT_COUNT; index++) {
        MapUnitRecord *unit = &x1_MapUnit[index];
        if (UwamonoCollides(unit) && x1_HitCheckMapUnitAt(x1_actor, unit)) {
            candidates[count] = index;
            count++;
        }
    }

    if (count == 0) {
        return 0;
    }
    if (count == 1) {
        return x1_HitCheckNyuru(x1_actor, &x1_MapUnit[candidates[0]]);
    }

    /* Try each candidate in turn: keep the first push that clears every unit, otherwise restore the position and cancel
     * the move. */
    candidate = 0;
    while (candidate < MAP_UNIT_COUNT && candidates[candidate] != -1) {
        MapUnitRecord *unit = &x1_MapUnit[candidates[candidate]];

        position = x1_actor->position;
        displacement = x1_actor->velocity;
        savedQuery = x1_actor->ground_query;
        switch (unit->uwamono.shape) {
        case UWAMONO_SHAPE_CIRCLE: NyuruCircle(x1_actor, unit); break;
        case UWAMONO_SHAPE_BOX: NyuruMatrix(x1_actor, unit, 1); break;
        }

        if (x1_HitCheckMapUnit(x1_actor) == -1) {
            return 1;
        }

        x1_actor->position = position;
        x1_actor->velocity = displacement;
        x1_actor->ground_query = savedQuery;
        candidate++;
    }

    x1_actor->position.x -= x1_actor->velocity.x;
    x1_actor->position.z -= x1_actor->velocity.z;
    x1_actor->velocity.x = 0.0f;
    x1_actor->velocity.z = 0.0f;
    return 0;
}

/* Like HitCheckMapUnit, but scans downward. The original started at index 64, one past the
 * last unit, and stopped before index 0. The port starts at the last unit. */
int x1_HitCheckMapUnitReverse(Actor *x1_actor) {
    int index = MAP_UNIT_COUNT - 1;

    do {
        MapUnitRecord *unit = &x1_MapUnit[index];
        if (UwamonoCollides(unit) && x1_HitCheckMapUnitAt(x1_actor, unit))
            return index;
        --index;
    } while (index > 0);
    return -1;
}

/*
 * Tests a point against the map units: HitCheckMapUnitPosSize with a radius
 * of 0.0f.
 */
int x1_HitCheckMapUnitPos(const Vector4 *position) {
    return x1_HitCheckMapUnitPosSize(position, 0.0f);
}

/*
 * The point test of one unit. The original filled the position and the radius of an actor
 * record on the stack and passed it as the actor. The tests read nothing else of it.
 */
static unsigned int UwamonoHitPosAt(const Vector4 *position, float radius, MapUnitRecord *unit);

/* Returns the index of the first active map unit that a point with the given radius hits, or -1.
 * Unlike the actor tests it also sees hidden units. */
int x1_HitCheckMapUnitPosSize(const Vector4 *position, float radius) {
    int index = 0;

    do {
        MapUnitRecord *unit = &x1_MapUnit[index];
        if (unit->serial != -1 && unit->uwamono.shape && (unit->flags & MAP_UNIT_ACTIVE) &&
            UwamonoHitPosAt(position, radius, unit)) {
            return index;
        }
        ++index;
    } while (index < MAP_UNIT_COUNT);
    return -1;
}

/* The actor test of one unit (HitCheckMapUnitAt) for a position and a radius. */
static int UwamonoHitAt(const Vector4 *point, float radius, MapUnitRecord *unit);

/* Like HitCheckMapUnitPosSize with a zero radius, but scans downward and with the actor test
 * of HitCheckMapUnitAt. The original started at index 64, one past the last unit, and
 * stopped before index 0. The port starts at the last unit. */
int x1_HitCheckMapUnitPosReverse(Vector4 *position) {
    int index = MAP_UNIT_COUNT - 1;

    do {
        MapUnitRecord *unit = &x1_MapUnit[index];
        if (unit->serial != -1 && unit->uwamono.shape && (unit->flags & MAP_UNIT_ACTIVE) &&
            UwamonoHitAt(position, 0.0f, unit))
            return index;
        --index;
    } while (index > 0);
    return -1;
}

/* The box tests of a position and a radius (HitCheckBox, HitCheckBoxCorner, HitCheckCorner). */
static int UwamonoHitBox(const Vector4 *point, float radius, const MapUnitRecord *unit);
static int UwamonoHitBoxCorner(const Vector4 *point, float radius, const MapUnitRecord *unit);
static int UwamonoHitCorner(const Vector4 *point, float radius, const MapUnitRecord *unit);

/* Tests the actor against one map unit by height, then by its circle or box shape. Returns 1 on a hit. */
int x1_HitCheckMapUnitAt(Actor *x1_actor, MapUnitRecord *unit) {
    return UwamonoHitAt(&x1_actor->position, x1_actor->body_radius, unit);
}

static int UwamonoHitAt(const Vector4 *point, float radius, MapUnitRecord *unit) {
    if (unit->position.y + unit->dimensions.y * x1_mapUnitHitHeightScale < point->y) {
        return 0;
    }
    if (point->y < unit->position.y - x1_mapUnitHitBelowMargin) {
        return 0;
    }

    switch (unit->uwamono.shape) {
    case UWAMONO_SHAPE_CIRCLE: {
        float distance = x1_CheckDist2D(point, &unit->position);
        float collisionRadius = radius + unit->dimensions.x;
        if (!(distance < collisionRadius)) {
            return 0;
        }
        return 1;
    }
    case UWAMONO_SHAPE_BOX: return UwamonoHitBox(point, radius, unit);
    }
    return 0;
}

static unsigned int UwamonoHitPosAt(const Vector4 *position, float radius, MapUnitRecord *unit) {
    float unitY = unit->position.y;
    float actorY = position->y;

    if (unitY + unit->dimensions.y * x1_mapUnitPosHitHeightScale < actorY) {
        return 0;
    }
    if (actorY < unitY - x1_mapUnitPosHitBelowMargin) {
        return 0;
    }
    switch (unit->uwamono.shape) {
    case UWAMONO_SHAPE_CIRCLE:
        if (x1_CheckDist2D(position, &unit->position) < radius + unit->dimensions.x) {
            return 1;
        }
        return 0;
    case UWAMONO_SHAPE_BOX: return UwamonoHitBoxCorner(position, radius, unit);
    default: return 0;
    }
}

/* Tests a point against one map unit by height, then by its shape. Returns nonzero on a hit. */
unsigned int x1_HitCheckMapUnitPosAt(Actor *x1_actor, MapUnitRecord *unit) {
    return UwamonoHitPosAt(&x1_actor->position, x1_actor->body_radius, unit);
}

/* Tests a circle actor against a box unit in the box's own X and Z axes. Returns nonzero when they overlap. */
int x1_HitCheckBox(Actor *x1_actor, MapUnitRecord *unit) {
    return UwamonoHitBox(&x1_actor->position, x1_actor->body_radius, unit);
}

static int UwamonoHitBox(const Vector4 *point, float radius, const MapUnitRecord *unit) {
    const float (*basis)[4];
    Vector4 dimensions = unit->dimensions;
    Vector4 position = unit->position;
    float unitX;
    float actorX;
    float actorZ;
    float basisX;
    float basisZ;
    float halfWidth;
    float margin;
    float testDistance;
    float depth;
    float depthSquared;
    float differenceX;
    float differenceZ;
    float axisX;
    float deltaZ;

    /* Begin with unit-relative X before reconstructing projected world X. */
    unitX = position.x;
    actorX = point->x;
    actorZ = point->z;
    deltaZ = actorZ - position.z;
    basis = (const float (*)[4])unit->basis;
    axisX = actorX - unitX;
    /* The saved transform's first row supplies the horizontal box axis. */
    testDistance = axisX * basis[0][0] + deltaZ * basis[0][2];
    halfWidth = dimensions.x;
    margin = radius * UWAMONO_RADIUS_SCALE;
    if (halfWidth + margin < __builtin_fabsf(testDistance)) {
        return 0;
    }
    depth = dimensions.z + margin;
    depthSquared = depth * depth;
    basisZ = basis[0][2];
    basisX = basis[0][0];
    axisX = testDistance * basisX + unitX;
    differenceX = actorX - axisX;
    deltaZ = testDistance * basisZ + position.z;
    differenceZ = actorZ - deltaZ;
    /* The final test measures squared residual distance from the box axis. */
    testDistance = differenceX * differenceX + differenceZ * differenceZ;
    return testDistance < depthSquared;
}

/* Tests an actor against a box unit, falling back to HitCheckCorner when the actor is beyond the box's width. */
int x1_HitCheckBoxCorner(Actor *x1_actor, MapUnitRecord *unit) {
    return UwamonoHitBoxCorner(&x1_actor->position, x1_actor->body_radius, unit);
}

static int UwamonoHitBoxCorner(const Vector4 *point, float radius, const MapUnitRecord *unit) {
    int outsideWidth = 0;
    Vector4 dimensions = unit->dimensions;
    Vector4 position = unit->position;
    float basisX;
    float basisZ;
    float actorX;
    float actorZ;
    float testDistance;
    float offsetX;
    float offsetZ;
    float differenceX;
    float differenceZ;
    float depth;

    actorX = point->x;
    actorZ = point->z;
    basisX = unit->basis[0][0];
    basisZ = unit->basis[0][2];
    offsetX = actorX - position.x;
    offsetZ = actorZ - position.z;
    testDistance = offsetX * basisX + offsetZ * basisZ;
    if (dimensions.x + radius * UWAMONO_RADIUS_SCALE < __builtin_fabsf(testDistance)) {
        return 0;
    }
    if (dimensions.x < __builtin_fabsf(testDistance)) {
        outsideWidth = 1;
    }
    offsetX = testDistance * basisX + position.x;
    differenceX = actorX - offsetX;
    offsetZ = testDistance * basisZ + position.z;
    differenceZ = actorZ - offsetZ;
    depth = dimensions.z + radius * UWAMONO_RADIUS_SCALE;
    testDistance = differenceX * differenceX + differenceZ * differenceZ;
    if (testDistance < depth * depth) {
        if (dimensions.z * dimensions.z < testDistance && outsideWidth == 1) {
            return UwamonoHitCorner(point, radius, unit) != 0;
        }
        return 1;
    }
    return 0;
}

/* Tests the actor against the four corners of a box unit; returns 1 when any corner is within the actor's radius. */
int x1_HitCheckCorner(Actor *x1_actor, MapUnitRecord *unit) {
    return UwamonoHitCorner(&x1_actor->position, x1_actor->body_radius, unit);
}

static int UwamonoHitCorner(const Vector4 *point, float radius, const MapUnitRecord *unit) {
    const float (*basis)[4] = (const float (*)[4])unit->basis;
    Vector4 corners[4];
    Vector4 center = unit->position;
    Vector4 halfSize = unit->dimensions;

    corners[0].x = center.x + (halfSize.x * basis[0][0] + halfSize.z * basis[2][0]);
    corners[0].y = center.y;
    corners[0].z = center.z + (halfSize.x * basis[0][2] + halfSize.z * basis[2][2]);
    if (x1_CheckDist2D(point, &corners[0]) < radius * UWAMONO_RADIUS_SCALE) {
        return 1;
    }

    corners[1].x = center.x - (halfSize.z * basis[0][2] + halfSize.x * basis[2][2]);
    corners[1].y = center.y;
    corners[1].z = center.z + (halfSize.z * basis[0][0] + halfSize.x * basis[2][0]);
    if (x1_CheckDist2D(point, &corners[1]) < radius * UWAMONO_RADIUS_SCALE) {
        return 1;
    }

    corners[2].x = center.x - (halfSize.x * basis[0][0] + halfSize.z * basis[2][0]);
    corners[2].y = center.y;
    corners[2].z = center.z - (halfSize.x * basis[0][2] + halfSize.z * basis[2][2]);
    if (x1_CheckDist2D(point, &corners[2]) < radius * UWAMONO_RADIUS_SCALE) {
        return 1;
    }

    corners[3].x = center.x + (halfSize.z * basis[0][2] + halfSize.x * basis[2][2]);
    corners[3].y = center.y;
    corners[3].z = center.z - (halfSize.z * basis[0][0] + halfSize.x * basis[2][0]);
    return x1_CheckDist2D(point, &corners[3]) < radius * UWAMONO_RADIUS_SCALE;
}

/*
 * Debug probe for a box unit: holding circle or cross turns the unit about Y, and
 * the box matrix and distances are printed to the debug font. Always returns 0.
 */
int x1_HitCheckBoxTest(Actor *x1_actor, MapUnitRecord *unit) {
    float (*basis)[4];
    Vector4 dimensions;
    Vector4 center;
    float nearestX;
    float nearestY;
    float nearestZ;
    float dx;
    float dy;
    float dz;
    float radiusSquared;
    float distance;

    basis = unit->basis;
    dimensions = unit->dimensions;
    if (x1_PadData.half_28 & PAD_CIRCLE) {
        unit->rotation.y += 0.05f;
        UwamonoSymbolMatrix(unit);
        unit->basis = basis;
    }
    if (x1_PadData.half_28 & PAD_CROSS) {
        unit->rotation.y -= 0.05f;
        UwamonoSymbolMatrix(unit);
        unit->basis = basis;
    }

    /* Print the four matrix rows to the debug font. */
    x1_xglFontDebugPrintf(8, 0x80, x1_hitCheckMatrixFormat, (double)basis[0][0], (double)basis[0][1],
                          (double)basis[0][2]);
    x1_xglFontDebugPrintf(8, 0x88, x1_hitCheckMatrixFormat, (double)basis[1][0], (double)basis[1][1],
                          (double)basis[1][2]);
    x1_xglFontDebugPrintf(8, 0x90, x1_hitCheckMatrixFormat, (double)basis[2][0], (double)basis[2][1],
                          (double)basis[2][2]);
    x1_xglFontDebugPrintf(8, 0x98, x1_hitCheckPosFormat, (double)basis[3][0], (double)basis[3][1],
                          (double)basis[3][2]);

    center = unit->position;
    center.x = unit->position.x - ((dimensions.x * basis[0][0] + dimensions.z * basis[2][0]) * 0.5f);
    center.y = unit->position.y;
    center.z = unit->position.z - ((dimensions.x * basis[0][2] + dimensions.z * basis[2][2]) * 0.5f);
    nearestX = x1_actor->position.x - center.x;
    nearestY = x1_actor->position.y - center.y;
    nearestZ = x1_actor->position.z - center.z;
    distance = (nearestX * basis[0][0]) + (nearestY * basis[0][1]) + (nearestZ * basis[0][2]);
    x1_xglFontDebugPrintf(8, 0x3C, x1_hitCheckLenFormat, (double)distance);

    if (distance < 0.0f) {
        return 0;
    }
    if (unit->dimensions.x < distance) {
        return 0;
    }
    nearestX = distance * basis[0][0] + center.x;
    nearestY = distance * basis[0][1] + center.y;
    nearestZ = distance * basis[0][2] + center.z;
    x1_xglFontDebugPrintf(8, 0x18, x1_hitCheckXFormat, (double)nearestX);
    x1_xglFontDebugPrintf(8, 0x20, x1_hitCheckYFormat, (double)nearestY);
    x1_xglFontDebugPrintf(8, 0x28, x1_hitCheckZFormat, (double)nearestZ);

    dx = x1_actor->position.x - nearestX;
    dy = x1_actor->position.y - nearestY;
    dz = x1_actor->position.z - nearestZ;
    radiusSquared = unit->dimensions.z * unit->dimensions.z;
    distance = (dx * dx) + (dy * dy) + (dz * dz);
    x1_xglFontDebugPrintf(8, 0x54, x1_hitCheckUFormat, (double)dx);
    x1_xglFontDebugPrintf(8, 0x5C, x1_hitCheckVFormat, (double)dy);
    x1_xglFontDebugPrintf(8, 0x64, x1_hitCheckWFormat, (double)dz);
    x1_xglFontDebugPrintf(8, 0x6C, x1_hitCheckLenRadiusFormat, (double)distance, (double)radiusSquared);
    if (distance < radiusSquared) {
        x1_xglFontDebugPrintf(8, 8, x1_matrixHitLabel);
    }

    return 0;
}

/* Pushes the actor out of one unit (circle or box). Returns 1 when the push leaves it clear of every map unit,
 * otherwise 0. */
int x1_HitCheckNyuru(Actor *x1_actor, MapUnitRecord *unit) {
    AlignedVector4 position = x1_actor->position;
    Vector4 displacement = x1_actor->velocity;
    UnduParam savedQuery = x1_actor->ground_query;
    int mapIndex = -1;

    switch (unit->uwamono.shape) {
    case UWAMONO_SHAPE_CIRCLE:
        if (!NyuruCircle(x1_actor, unit)) {
            return 0;
        }
        mapIndex = x1_HitCheckMapUnit(x1_actor);
        break;
    case UWAMONO_SHAPE_BOX:
        if (!NyuruMatrix(x1_actor, unit, 0)) {
            return 0;
        }
        mapIndex = x1_HitCheckMapUnit(x1_actor);
        break;
    }
    if (mapIndex != -1) {
        x1_actor->position = position;
        x1_actor->velocity = displacement;
        x1_actor->ground_query = savedQuery;
        x1_actor->position.x -= x1_actor->velocity.x;
        x1_actor->position.z -= x1_actor->velocity.z;
        x1_actor->velocity.x = 0.0f;
        x1_actor->velocity.z = 0.0f;
        return 0;
    }
    return 1;
}

/*
 * The ground under the slid actor: its height, or the move undone without valid
 * same-level ground.
 *
 * The original NyuruGround ORed UWAMONO_UNDU_QUERY_NYURU (0x4000) into attrMask
 * and never cleared it, forcing UnduCheck to discard the cached floor triangle
 * and run a full-mesh search at the reconstructed pre-move position (pos - vel).
 * When float32 round-trip cancellation drifts (pos + vel) - vel by 1 ULP across
 * a tight floor edge or seam under an overhead level (such as the Encephalon
 * cave behind the breakable wall in cf2500 / MC_KAS16), the full-mesh search
 * misses the lower floor and UnduCheck's SAME_LEVEL|FLOOR_BELOW fallback accepts
 * the overhead roof, popping the player onto the ceiling. Keeping the cached
 * floor triangle walk and rejecting upward jumps beyond query.limit prevents
 * snapping onto overhead levels while preserving smooth wall sliding.
 */
static int NyuruGround(Actor *x1_actor) {
    AlignedVector4 origin = x1_actor->position;
    UnduParam savedQuery = x1_actor->ground_query;
    float height;

    height = x1_UnduCheck(&x1_actor->position.x, &x1_actor->velocity, &x1_actor->ground_query);
    if (height == UNDU_NO_HEIGHT ||
        ((savedQuery.attrMask & UNDU_QUERY_SAME_LEVEL) && height > origin.y + savedQuery.limit)) {
        x1_actor->position = origin;
        x1_actor->ground_query = savedQuery;
        return 0;
    }
    x1_actor->position.y = height;
    return 1;
}

/*
 * Slides the actor around a circular unit along its displacement, then checks the
 * ground height there. Returns 0 and undoes the move when no ground height is found.
 */
static int NyuruCircle(Actor *x1_actor, const MapUnitRecord *unit) {
    float gapZ;
    float gapX;
    float displacementLength;
    float displacementAngle;
    float movedAngle;
    float scale;
    float angleCorrection;
    float combinedRadius;
    float distance;
    Vector4 target;

    displacementLength =
        __builtin_sqrtf(x1_actor->velocity.x * x1_actor->velocity.x + x1_actor->velocity.z * x1_actor->velocity.z);

    displacementAngle = x1_Get_Angle(&x1_actor->position, &unit->position);
    combinedRadius = x1_actor->body_radius + unit->dimensions.x;
    x1_actor->position.x -= x1_actor->velocity.x;
    x1_actor->position.z -= x1_actor->velocity.z;
    movedAngle = x1_Get_Angle(&x1_actor->position, &unit->position);

    target.x = unit->position.x - combinedRadius * x1_xglSin(displacementAngle);
    target.z = unit->position.z - combinedRadius * x1_xglCos(displacementAngle);
    gapX = x1_actor->position.x - target.x;
    gapZ = x1_actor->position.z - target.z;
    distance = __builtin_sqrtf(gapX * gapX + gapZ * gapZ);
    scale = (displacementLength - distance) * 0.25f;
    angleCorrection = zgs_console_div(scale, unit->dimensions.x * 2.0f);
    if (0.0f < movedAngle - displacementAngle) {
        displacementAngle -= angleCorrection;
    } else {
        displacementAngle += angleCorrection;
    }

    combinedRadius = x1_actor->body_radius + unit->dimensions.x + x1_nyuruCircleRadiusMargin;
    target.x = unit->position.x - combinedRadius * x1_xglSin(displacementAngle);
    target.z = unit->position.z - combinedRadius * x1_xglCos(displacementAngle);
    x1_actor->velocity.x = target.x - x1_actor->position.x;
    x1_actor->velocity.z = target.z - x1_actor->position.z;
    return NyuruGround(x1_actor);
}

/* Turns the actor's move into a slide along the box axis (ax, az). */
static void NyuruSlide(Actor *x1_actor, const Vector4 *direction, float distance, float ax, float az) {
    float projection = direction->x * ax + direction->z * az;

    x1_actor->velocity.x = projection * ax * distance;
    x1_actor->velocity.z = projection * az * distance;
}

/*
 * Slides the actor along the box unit's X or Z axis, whichever side it is on.
 * Returns 0 when no ground height is found; mode 0 also halves stalled moves.
 */
static int NyuruMatrix(Actor *x1_actor, MapUnitRecord *unit, int mode) {
    float (*basis)[4] = unit->basis;
    Vector4 dims = unit->dimensions;
    float dx = x1_actor->velocity.x;
    float dz = x1_actor->velocity.z;
    float remainingX = x1_actor->position.x - dx;
    float remainingZ = x1_actor->position.z - dz;
    float distanceSquared = dx * dx + dz * dz;
    float distance;
    float relativeX;
    float relativeZ;
    float alongX;
    Vector4 direction;

    x1_actor->position.x = remainingX;
    x1_actor->position.z = remainingZ;
    relativeX = remainingX - unit->position.x;
    relativeZ = remainingZ - unit->position.z;
    alongX = relativeX * basis[0][0] + relativeZ * basis[0][2];
    distance = zgs_console_sqrt(distanceSquared);
    if (distance == 0.0f) {
        return 0;
    }
    direction.x = x1_actor->velocity.x / distance;
    direction.z = x1_actor->velocity.z / distance;
    direction.y = 0.0f;

    /* Inside the box's X extent the X axis is the wall to slide along, otherwise the Z axis. */
    if (__builtin_fabsf(alongX) < dims.x + x1_actor->body_radius * UWAMONO_RADIUS_SCALE) {
        NyuruSlide(x1_actor, &direction, distance, basis[0][0], basis[0][2]);
        if (__builtin_fabsf(x1_actor->velocity.x) < x1_nyuruMatrixStillThreshold &&
            __builtin_fabsf(x1_actor->velocity.z) < x1_nyuruMatrixStillThreshold && mode == 0) {
            if (alongX > dims.x) {
                x1_actor->velocity.x = basis[0][0] * distance * 0.5f;
                x1_actor->velocity.z = basis[0][2] * distance * 0.5f;
            } else if (alongX < -dims.x) {
                x1_actor->velocity.x = -basis[0][0] * distance * 0.5f;
                x1_actor->velocity.z = -basis[0][2] * distance * 0.5f;
            }
        }
    } else {
        NyuruSlide(x1_actor, &direction, distance, basis[2][0], basis[2][2]);
        if (__builtin_fabsf(x1_actor->velocity.x) < x1_nyuruMatrixStillEpsilon &&
            __builtin_fabsf(x1_actor->velocity.z) < x1_nyuruMatrixStillEpsilon && mode == 0) {
            alongX = relativeX * basis[2][0] + relativeZ * basis[2][2];
            if (alongX > dims.z) {
                x1_actor->velocity.x = basis[2][0] * distance * 0.5f;
                x1_actor->velocity.z = basis[2][2] * distance * 0.5f;
            } else if (alongX < -dims.z) {
                x1_actor->velocity.x = -basis[2][0] * distance * 0.5f;
                x1_actor->velocity.z = -basis[2][2] * distance * 0.5f;
            }
        }
    }
    return NyuruGround(x1_actor);
}

/*
 * Like NyuruMatrix for a box unit. For mode 0 it first tries NyuruCorner when the
 * actor is at a corner. Returns 0 when no ground height is found.
 */
int x1_NyuruBox(Actor *x1_actor, MapUnitRecord *unit, int mode) {
    float (*basis)[4] = unit->basis;
    Vector4 dims = unit->dimensions;
    Vector4 normal;
    float dx;
    float dz;
    float distance;
    float relativeX;
    float relativeZ;
    float alongX;

    if (mode == 0 && x1_HitCheckCorner(x1_actor, unit)) {
        NyuruCorner(x1_actor, unit);
        return 1;
    }
    dx = x1_actor->velocity.x;
    dz = x1_actor->velocity.z;
    x1_actor->position.x -= dx;
    x1_actor->position.z -= dz;
    relativeX = x1_actor->position.x - unit->position.x;
    relativeZ = x1_actor->position.z - unit->position.z;
    alongX = relativeX * basis[0][0] + relativeZ * basis[0][2];
    distance =
        __builtin_sqrtf(x1_actor->velocity.x * x1_actor->velocity.x + x1_actor->velocity.z * x1_actor->velocity.z);
    if (distance == 0.0f) {
        return 0;
    }

    normal.x = x1_actor->velocity.x / distance;
    normal.y = 0.0f;
    normal.z = x1_actor->velocity.z / distance;
    if (__builtin_fabsf(alongX) < dims.x + x1_actor->body_radius * UWAMONO_RADIUS_SCALE) {
        NyuruSlide(x1_actor, &normal, distance, basis[0][0], basis[0][2]);
    } else {
        NyuruSlide(x1_actor, &normal, distance, basis[2][0], basis[2][2]);
    }
    return NyuruGround(x1_actor);
}

/* Pushes the actor away from the nearest corner of a box unit, treating that corner as a small circle of
 * nyuruCornerRadius. */
static void NyuruCorner(Actor *x1_actor, MapUnitRecord *unit) {
    float (*basis)[4] = unit->basis;
    Vector4 nearest;
    Vector4 candidate;
    Vector4 center = unit->position;
    Vector4 dimensions = unit->dimensions;
    MapUnitRecord adjustedUnit;
    float nearestDistance;
    float distance;
    float actorRadius;
    float adjustedRadius;

    /* Start from one corner and keep the nearest of the four. */
    nearest.x = center.x + (dimensions.x * basis[0][0] + dimensions.z * basis[2][0]);
    nearest.y = center.y;
    nearest.z = center.z + (dimensions.x * basis[0][2] + dimensions.z * basis[2][2]);
    nearest.w = center.w;
    candidate = nearest;
    candidate.x = center.x - (dimensions.z * basis[0][2] + dimensions.x * basis[2][2]);
    candidate.y = center.y;
    candidate.z = center.z + (dimensions.z * basis[0][0] + dimensions.x * basis[2][0]);
    nearestDistance = x1_CheckDist2D(&x1_actor->position, &nearest);
    distance = x1_CheckDist2D(&x1_actor->position, &candidate);
    if (nearestDistance > distance) {
        nearest = candidate;
    }

    candidate.x = center.x - (dimensions.x * basis[0][0] + dimensions.z * basis[2][0]);
    candidate.y = center.y;
    candidate.z = center.z - (dimensions.x * basis[0][2] + dimensions.z * basis[2][2]);
    nearestDistance = x1_CheckDist2D(&x1_actor->position, &nearest);
    distance = x1_CheckDist2D(&x1_actor->position, &candidate);
    if (nearestDistance > distance) {
        nearest = candidate;
    }

    candidate.x = center.x + (dimensions.z * basis[0][2] + dimensions.x * basis[2][2]);
    candidate.y = center.y;
    candidate.z = center.z - (dimensions.z * basis[0][0] + dimensions.x * basis[2][0]);
    nearestDistance = x1_CheckDist2D(&x1_actor->position, &nearest);
    distance = x1_CheckDist2D(&x1_actor->position, &candidate);
    if (nearestDistance > distance) {
        nearest = candidate;
    }

    adjustedUnit = *unit;
    adjustedUnit.position = nearest;
    actorRadius = x1_actor->body_radius;
    adjustedRadius = actorRadius * UWAMONO_RADIUS_SCALE;
    adjustedUnit.dimensions.z = adjustedRadius;
    adjustedUnit.dimensions.x = adjustedRadius;
    x1_actor->body_radius = x1_nyuruCornerRadius;
    NyuruCircle(x1_actor, &adjustedUnit);
    x1_actor->body_radius = actorRadius;
}

/*
 * Per-frame shot control. While the aim is set and the square button is pressed it
 * starts the shoot motion. During the motion it signals the aimed unit and releases
 * the aim and shoot flags after frame 0.5.
 */
void x1_ShootMapUnit(void) {
    Actor *x1_actor = x1_GameLoopState.controlled_actor;
    int unitIndex;
    float threshold;

    if (x1_actor->attribute_flags & UWAMONO_CONVEYOR_ATTRIBUTE) {
        x1_UnlockMapUnit();
        return;
    }
    if (x1_dispflg == 1) {
        x1_DispDebugUwamono();
    }
    if (x1_collflg == 1) {
        x1_DispCollUwamono();
    }

    if (x1_actor->animation.slot.currentDataId != UWAMONO_SHOOT_MOTION) {
        if (!(x1_GameLoopState.flags & UWAMONO_SYSTEM_SHOOT_BUSY)) {
            x1_AimMapUnit();
            if ((x1_PadData.half_2a & PAD_SQUARE) && x1_GameLoopState.aim_unit_index != -1) {
                SchedulerState *effect;

                unitIndex = x1_GameLoopState.aim_unit_index;
                x1_actor->target_angle = x1_Get_Angle(&x1_actor->position, &x1_MapUnit[unitIndex].position);
                effect = x1_sefCreateEffectCf(UWAMONO_EFFECT_SHOT, 0, 0);
                if (effect != 0) {
                    effect->caster = x1_actor;
                    effect->flags &= ~UWAMONO_EFFECT_FLAG_CLEARED;
                }
                x1_actor->animation.slot.speed = x1_shootMotionSpeed;
                x1_GameLoopState.flags |= UWAMONO_SYSTEM_SHOOT_MOTION | UWAMONO_SYSTEM_SHOOT_BUSY;
                x1_ACT_setMotion(x1_actor, UWAMONO_SHOOT_MOTION);
                x1_actor->animation.slot.flags = x1_actor->animation.slot.flags & ~UWAMONO_SHOOT_ANIM_FLAG;
                x1_xglSoundEffectNormalID(UWAMONO_SE_SHOOT, 0);
            }
        }
        if (x1_actor->animation.slot.currentDataId != UWAMONO_SHOOT_MOTION) {
            return;
        }
    }

    unitIndex = x1_GameLoopState.aim_unit_index;
    if (x1_actor->animation.slot.frame > x1_shootProgressThreshold && x1_actor->animation.slot.frame < 0.36f) {
        x1_Vibration_Set_Weak(4);
    }
    /* Signal the aimed unit once the motion passes the threshold frame. The original read
     * the unit before the first one when the shoot motion played without an aim. */
    threshold = 0.36f;
    if (threshold < x1_actor->animation.slot.frame && unitIndex >= 0 && unitIndex < MAP_UNIT_COUNT) {
        if (x1_MapUnit[unitIndex].uwamono.signal == 0) {
            if (x1_printflg != 0) {
                printf(x1_shootMapUnitFormat, x1_GameLoopState.aim_unit_index);
            }
            x1_Enemy_FindByEar(x1_actor, &x1_MapUnit[unitIndex].position);
            x1_MapUnit[unitIndex].uwamono.signal = 1;
        }
    }
    /* After frame 0.5 release the aim and shoot flags. */
    if (x1_actor->animation.slot.frame > 0.5f) {
        x1_GameLoopState.aim_unit_index = -1;
        x1_GameLoopState.flags &= ~UWAMONO_SYSTEM_SHOOT_MOTION;
        x1_GameLoopState.flags &= ~UWAMONO_SYSTEM_SHOOT_BUSY;
        x1_actor->animation.slot.flags |= UWAMONO_SHOOT_ANIM_FLAG;
    }
}

/*
 * Finds where a moving point (from previous to position, with the given radius)
 * first hits a map unit, and writes the stop point to result. Returns 1 on a hit;
 * otherwise returns 0 with result set to previous.
 */
int x1_CrossPointUwamono(const Vector4 *position, const Vector4 *previous, float radius, Vector4 *result) {
    int candidates[MAP_UNIT_COUNT];
    Vector4 nearStart;
    Vector4 nearEnd;
    Vector4 farStart;
    Vector4 farEnd;
    Vector4 normal;
    Vector4 candidate;
    int count;
    float scaledRadius;
    float reach;
    int i;

    normal.w = 1.0f;
    normal.x = position->x - previous->x;
    normal.z = position->z - previous->z;
    normal.y = 0.0f;
    scaledRadius = radius * UWAMONO_RADIUS_SCALE;
    reach = normal.x * normal.x + normal.y * normal.y + normal.z * normal.z;
    reach = zgs_console_sqrt(reach) + scaledRadius;
    for (i = MAP_UNIT_COUNT - 1; i >= 0; i--) {
        candidates[i] = -1;
    }
    count = 0;
    for (i = 0; i < MAP_UNIT_COUNT; i++) {
        MapUnitRecord *unit = &x1_MapUnit[i];
        if (unit->serial != -1 && !(unit->flags & MAP_UNIT_HIDDEN) &&
            !(UWAMONO_CROSS_HEIGHT_RANGE < __builtin_fabsf(position->y - unit->position.y)) &&
            unit->uwamono.shape != 0 && (unit->flags & MAP_UNIT_ACTIVE) && x1_UwamonoAreaCheck(position, unit, reach)) {
            candidates[count] = i;
            count++;
        }
    }

    result->x = CROSS_POINT_FAR;
    result->z = CROSS_POINT_FAR;
    result->y = CROSS_POINT_NONE;
    if (count == 0) {
        *result = *previous;
        return 0;
    }

    x1_xglVectorNormal(&normal, &normal);
    nearStart = *position;
    nearEnd = *previous;
    farStart = *position;
    farEnd = *previous;
    farEnd.w = farStart.w = nearEnd.w = nearStart.w = 1.0f;
    nearStart.x += scaledRadius * normal.z;
    nearStart.z -= scaledRadius * normal.x;
    nearEnd.x += scaledRadius * normal.z;
    nearEnd.z -= scaledRadius * normal.x;
    farStart.x -= scaledRadius * normal.z;
    farStart.z += scaledRadius * normal.x;
    farEnd.x -= scaledRadius * normal.z;
    farEnd.z += scaledRadius * normal.x;

    /* Intersect the near and far edges of the swept radius with each candidate, and keep the nearest point. */
    for (i = 0; i < MAP_UNIT_COUNT; i++) {
        MapUnitRecord *unit;
        if (candidates[i] == -1) {
            break;
        }
        unit = &x1_MapUnit[candidates[i]];
        x1_CrossPointUwamonoAt(&nearStart, &nearEnd, unit, &candidate);
        if (candidate.y != CROSS_POINT_NONE) {
            x1_CheckNearPoint(position, &candidate, result, result);
        }
        x1_CrossPointUwamonoAt(&farStart, &farEnd, unit, &candidate);
        if (candidate.y != CROSS_POINT_NONE) {
            x1_CheckNearPoint(position, &candidate, result, result);
        }
        candidate.x = position->x - unit->position.x;
        candidate.z = position->z - unit->position.z;
        if ((normal.x * candidate.x + normal.z * candidate.z) > 0.0f &&
            x1_CheckPointLine(&nearStart, &nearEnd, &unit->position) !=
                x1_CheckPointLine(&farStart, &farEnd, &unit->position)) {
            x1_CrossPointUwamonoAt(position, &unit->position, unit, &candidate);
            x1_CheckNearPoint(position, &candidate, result, result);
        }
    }

    if (result->y == CROSS_POINT_NONE) {
        *result = *previous;
        return 0;
    }
    /* Pull the stop point back by the radius along the movement. */
    nearEnd.x = position->x - result->x;
    nearEnd.y = position->y;
    nearEnd.z = position->z - result->z;
    reach = normal.x * nearEnd.x + normal.z * nearEnd.z;
    reach -= scaledRadius;
    if (reach < 0.0f) {
        *result = *position;
        return 1;
    }
    result->x = position->x - reach * normal.x;
    result->y = position->y;
    result->z = position->z - reach * normal.z;
    return 1;
}

/* Intersects a segment with one map unit, using the circle or box test for its shape. A unit of
 * another shape leaves result as it was, as in the original. */
void x1_CrossPointUwamonoAt(const Vector4 *first, const Vector4 *second, MapUnitRecord *unit, Vector4 *result) {
    switch (unit->uwamono.shape) {
    case UWAMONO_SHAPE_CIRCLE: x1_CalcNearCrossPointCircle(first, second, unit, result); return;
    case UWAMONO_SHAPE_BOX: x1_CalcNearCrossPointBox(first, second, unit, result); break;
    }
}

/* Writes the point where a segment reaches a circular unit's edge; out->y is CROSS_POINT_NONE when the segment misses.
 */
void x1_CalcNearCrossPointCircle(const Vector4 *from, const Vector4 *to, MapUnitRecord *unit, Vector4 *out) {
    Vector4 delta;
    Vector4 direction;
    float distance;

    if (x1_CrossCheckMapUnitCircle(from, to, unit)) {
        delta = *from;
        delta.y = unit->position.y;
        zgs_vec_store(&delta, zgs_vec_sub_xyz(zgs_vec_load(&unit->position), zgs_vec_load(from)));
        x1_xglVectorLength(&distance, &delta);
        x1_xglVectorNormal(&direction, &delta);
        distance -= unit->dimensions.x;
        if (distance < 0.0f) {
            *out = *from;
        } else {
            out->x = from->x + distance * direction.x;
            out->y = from->y;
            out->z = from->z + distance * direction.z;
        }
    } else {
        out->y = CROSS_POINT_NONE;
    }
}

/* The four corners of a box unit in the XZ plane, in the order of the original's edge walk. */
static void UwamonoBoxCorners(const MapUnitRecord *unit, float halfX, float halfZ, Vector4 corners[4]) {
    float (*basis)[4] = unit->basis;
    Vector4 center = unit->position;

    corners[0].x = center.x + (halfX * basis[0][0] + halfZ * basis[2][0]);
    corners[0].y = center.y;
    corners[0].z = center.z + (halfX * basis[0][2] + halfZ * basis[2][2]);
    corners[1].x = center.x - (halfZ * basis[0][2] + halfX * basis[2][2]);
    corners[1].y = center.y;
    corners[1].z = center.z + (halfZ * basis[0][0] + halfX * basis[2][0]);
    corners[2].x = center.x - (halfX * basis[0][0] + halfZ * basis[2][0]);
    corners[2].y = center.y;
    corners[2].z = center.z - (halfX * basis[0][2] + halfZ * basis[2][2]);
    corners[3].x = center.x + (halfZ * basis[0][2] + halfX * basis[2][2]);
    corners[3].y = center.y;
    corners[3].z = center.z - (halfZ * basis[0][0] + halfX * basis[2][0]);
}

/* Writes the nearest crossing of a segment with a box unit's four edges to result; result->y is CROSS_POINT_NONE when
 * there is none. */
void x1_CalcNearCrossPointBox(const Vector4 *first, const Vector4 *second, MapUnitRecord *unit, Vector4 *result) {
    Vector4 corners[4];
    Vector4 candidate = {0};
    int edge;

    result->y = CROSS_POINT_NONE;
    candidate.y = first->y;
    UwamonoBoxCorners(unit, unit->radius, unit->depth, corners);
    for (edge = 0; edge < 4; edge++) {
        const Vector4 *edgeStart = &corners[edge];
        const Vector4 *edgeEnd = &corners[(edge + 1) & 3];

        if (x1_CheckCrossLine(first, second, edgeStart, edgeEnd)) {
            x1_CalcCrossPoint(first, second, edgeStart, edgeEnd, &candidate);
            if (edge != 0 && result->y != CROSS_POINT_NONE) {
                x1_CheckNearPoint(first, &candidate, result, result);
            } else {
                *result = candidate;
            }
        }
    }
}

/* Writes whichever of the two candidate points is nearer to origin into out. */
void x1_CheckNearPoint(const Vector4 *origin, const Vector4 *candA, const Vector4 *candB, Vector4 *out) {
    Vector4 delta;
    float lenA;
    float lenB;

    delta = zgs_vec_sub_xyz(*origin, *candA);
    x1_xglVectorLength(&lenA, &delta);

    delta = zgs_vec_sub_xyz(*origin, *candB);
    x1_xglVectorLength(&lenB, &delta);

    if (lenA < lenB)
        *out = *candA;
    else
        *out = *candB;
}

/* Returns 1 when a point with the given radius lies inside a unit's circle or box, within the unit's height range. */
int x1_UwamonoAreaCheck(const Vector4 *position, MapUnitRecord *unit, float radius) {
    float positionY = position->y;
    float unitY = unit->position.y;
    float lowerHeight;

    if (positionY > unitY + unit->dimensions.y * x1_uwamonoAreaHeightScale)
        return 0;
    lowerHeight = unitY - x1_uwamonoAreaLowerMargin;
    if (positionY < lowerHeight)
        return 0;
    switch (unit->uwamono.shape) {
    case UWAMONO_SHAPE_CIRCLE: {
        float distance = x1_CheckDist2D(position, &unit->position);
        float limit = radius + unit->dimensions.x;
        if (distance < limit)
            return 1;
        break;
    }
    case UWAMONO_SHAPE_BOX:
        if (x1_AreaCheckBox(position, unit, radius) != 0)
            return 1;
        break;
    default: break;
    }
    return 0;
}

/* Returns 1 when a point with the given radius lies inside a box unit's footprint along its X and Z axes. */
int x1_AreaCheckBox(const Vector4 *position, MapUnitRecord *unit, float radius) {
    float pointX = position->x;
    float pointZ = position->z;
    float unitX = unit->position.x;
    float unitZ = unit->position.z;
    float (*matrix)[4] = unit->basis;
    float offsetX;
    float offsetZ;
    float differenceZ;
    float basisZ;
    float basisX;
    float projection;
    float depth;

    offsetX = pointX - unitX;
    offsetZ = pointZ - unitZ;
    projection = offsetX * matrix[0][0] + offsetZ * matrix[0][2];
    if (unit->dimensions.x + radius < __builtin_fabsf(projection)) {
        return 0;
    }
    depth = unit->dimensions.z + radius;
    basisZ = matrix[0][2];
    basisX = matrix[0][0];
    offsetX = pointX - (projection * basisX + unitX);
    differenceZ = pointZ - (projection * basisZ + unitZ);
    offsetZ = differenceZ * differenceZ;
    if (offsetX * offsetX + offsetZ < depth * depth) {
        return 1;
    }
    return 0;
}

/* Returns the index of the first map unit, other than the aimed one itself and the
 * invisible collision boxes, that the segment from `from` to the aimed unit crosses, or -1. */
int x1_CrossCheckMapUnitAim(Vector4 *from, MapUnitRecord *aim) {
    int index = 0;

    do {
        MapUnitRecord *unit = &x1_MapUnit[index];

        if (unit->serial != -1 && unit->serial != UWAMONO_ID_COLLISION) {
            unsigned int flags = unit->flags;
            if (!(flags & MAP_UNIT_HIDDEN) && unit->slot != aim->slot && unit->uwamono.shape &&
                (flags & MAP_UNIT_ACTIVE) && x1_CrossCheckMapUnitAt(from, &aim->position, unit)) {
                return index;
            }
        }
        ++index;
    } while (index < MAP_UNIT_COUNT);
    return -1;
}

/* Returns the index of the first active map unit that the segment from `from` to `to` crosses, or -1. */
int x1_CrossCheckMapUnit(Vector4 *from, Vector4 *to) {
    int index = 0;

    do {
        MapUnitRecord *unit = &x1_MapUnit[index];
        if (UwamonoCollides(unit) && x1_CrossCheckMapUnitAt(from, to, unit)) {
            return index;
        }
        ++index;
    } while (index < MAP_UNIT_COUNT);
    return -1;
}

/* Returns the index of the first visible actor, other than the source, whose circle the segment from the source to `to`
 * crosses, or -1. */
int x1_CrossCheckActor(Actor *source, const Vector4 *to) {
    int index;
    for (index = 0; index < ACTOR_COUNT; ++index) {
        if (!(x1_crossActorHeightLimit < __builtin_fabsf(source->position.y - x1_actor[index].position.y)) &&
            x1_actor[index].inUseId >= 0 && !(x1_actor[index].flags & UWAMONO_ACTOR_HIDDEN) &&
            x1_actor[index].modelResource != 0 && index != source->number &&
            x1_CheckCrossCircle(&source->position, to, &x1_actor[index].position, x1_actor[index].body_radius)) {
            return index;
        }
    }
    return -1;
}

/* Tests a segment against one map unit by height, then by its circle or box shape. */
int x1_CrossCheckMapUnitAt(Vector4 *first, Vector4 *second, MapUnitRecord *unit) {
    if (CROSS_CHECK_MAP_UNIT_HEIGHT < __builtin_fabsf(first->y - unit->position.y))
        return 0;
    switch (unit->uwamono.shape) {
    case UWAMONO_SHAPE_CIRCLE: return x1_CrossCheckMapUnitCircle(first, second, unit);
    case UWAMONO_SHAPE_BOX: return x1_CrossCheckMapUnitBox(first, second, unit);
    default: return 0;
    }
}

/* Returns 1 when the segment from `from` to `to` passes within a circular unit. */
int x1_CrossCheckMapUnitCircle(const Vector4 *from, const Vector4 *to, MapUnitRecord *unit) {
    Vector4 middle;
    Vector4 direction;
    float radius;
    float halfLength;
    float projection;
    float projectedX;
    float offsetX;
    float offsetZ;
    int hit;

    direction.x = to->x - from->x;
    direction.y = 0.0f;
    direction.z = to->z - from->z;
    direction.w = 0.0f;
    radius = unit->dimensions.x;
    halfLength = __builtin_sqrtf(direction.x * direction.x + direction.z * direction.z) * 0.5f;
    x1_xglVectorNormal(&direction, &direction);
    halfLength += radius;
    hit = 0;
    middle.x = from->x + (to->x - from->x) * 0.5f;
    middle.z = from->z + (to->z - from->z) * 0.5f;
    offsetX = unit->position.x - middle.x;
    offsetZ = unit->position.z - middle.z;
    projection = offsetX * direction.x + offsetZ * direction.z;
    if (!(halfLength < __builtin_fabsf(projection))) {
        projectedX = projection * direction.x;
        offsetX = unit->position.x - (projectedX + middle.x);
        offsetZ = unit->position.z - (projection * direction.z + middle.z);
        hit = 1;
        if (!(offsetX * offsetX + offsetZ * offsetZ < radius * radius)) {
            hit = 0;
        }
    }
    return hit;
}

/* Returns 1 when the segment from `first` to `second` crosses any edge of a box unit, widened by
 * crossCheckMapUnitPadding. */
int x1_CrossCheckMapUnitBox(Vector4 *first, Vector4 *second, MapUnitRecord *unit) {
    Vector4 corners[4];
    Vector4 extents = unit->dimensions;

    extents.x += x1_crossCheckMapUnitPadding;
    extents.z += x1_crossCheckMapUnitPadding;
    UwamonoBoxCorners(unit, extents.x, extents.z, corners);
    if (x1_CheckCrossLine(first, second, &corners[0], &corners[1]) != 0) {
        return 1;
    }
    if (x1_CheckCrossLine(first, second, &corners[1], &corners[2]) != 0) {
        return 1;
    }
    if (x1_CheckCrossLine(first, second, &corners[2], &corners[3]) != 0) {
        return 1;
    }
    return x1_CheckCrossLine(first, second, &corners[3], &corners[0]) != 0;
}

/* Clears the selectable flag on every map unit, deletes their cursor effects and clears the aim index. */
void x1_UnlockMapUnit(void) {
    int index;

    for (index = 0; index < MAP_UNIT_COUNT; index++) {
        MapUnitRecord *unit = &x1_MapUnit[index];

        unit->flags &= ~MAP_UNIT_SELECTABLE;
        if (unit->effectCf[1] != 0) {
            x1_sefDeleteEffectCf(unit->effectCf[1]);
            unit->effectCf[1] = 0;
        }
        if (unit->effectCf[2] != 0) {
            x1_sefDeleteEffectCf(unit->effectCf[2]);
            unit->effectCf[2] = 0;
        }
    }
    x1_GameLoopState.aim_unit_index = -1;
}

/* Returns the index of the selectable map unit nearest the actor within the selection distance, or -1. */
int x1_CheckNearMapUnit(void) {
    Actor *x1_actor = x1_GameLoopState.controlled_actor;
    float nearest = x1_GameLoopState.shoot_range + 1000.0f;
    int selected = -1;
    int index;

    for (index = 0; index < MAP_UNIT_COUNT; index++) {
        MapUnitRecord *unit = &x1_MapUnit[index];

        if (x1_CheckBrokenMapUnit(unit) & 1) {
            if (unit->flags & MAP_UNIT_SELECTABLE) {
                float distance = CheckCornerDist(&x1_actor->position, unit);
                if (distance < nearest) {
                    nearest = distance;
                    selected = index;
                }
            }
        }
    }
    if (nearest < x1_GameLoopState.shoot_range) {
        return selected;
    }
    return -1;
}

/* Returns the unit's aim mask (bit 0 the player can aim at it, bit 1 an enemy breaks it), or 0
 * when the unit is inactive, not drawn, already signalled or has no mask. */
int x1_CheckBrokenMapUnit(MapUnitRecord *unit) {
    unsigned int flags;
    int aimMask;

    if (unit->serial == -1)
        return 0;
    flags = unit->flags;
    if (!(flags & MAP_UNIT_ACTIVE))
        return 0;
    if (flags & MAP_UNIT_NO_DRAW)
        return 0;
    if (unit->uwamono.signal == 1)
        return 0;
    aimMask = unit->uwamono.aimMask;
    return aimMask == -1 ? 0 : aimMask;
}

/* Returns 1 when the aim height check is off, or when the unit is within UWAMONO_AIM_HEIGHT_RANGE of the actor's
 * height. PORT: a breakable part has the wider range after a load away from a save point. */
int x1_AimHeightCheck(MapUnitRecord *unit) {
    Actor *heightReference = x1_GameLoopState.controlled_actor;
    float difference;

    if (!(x1_GameLoopState.shoot_control & UWAMONO_AIM_HEIGHT_CHECK))
        return 1;
    difference = __builtin_fabsf(heightReference->position.y - unit->position.y);
    if (difference < UWAMONO_AIM_HEIGHT_RANGE)
        return 1;
    return unit->uwamono.type == UWAMONO_TYPE_KOWARE && difference < UWAMONO_AIM_HEIGHT_RANGE_LOADED &&
           KowareLoadedAwayFromSymbol();
}

/*
 * Chooses the aim target among the units in range and steps it with R1 and L1.
 * Returns the selected unit index, or the first candidate's index when none is selected.
 */
int x1_AimMapUnit(void) {
    UwamonoScreenPoint actorScreen;
    UwamonoAimCandidate candidates[MAP_UNIT_COUNT + 2];
    UwamonoAimCandidate savedCandidate;
    Vector4 actorPosition;
    Vector4 unitPosition;
    int candidateCount;
    int selectedFound;
    UwamonoAimCandidate *candidate;
    Actor *x1_actor = x1_GameLoopState.controlled_actor;
    int index;

    actorPosition = x1_actor->position;
    actorPosition.y += 1.0f;
    x1_xglRotTransPers(&actorScreen.vector, 0, &actorPosition, 0);
    candidateCount = 0;
    selectedFound = 0;
    candidate = candidates;
    /* The original left the entry behind the last candidate as the previous frame had it,
     * and the list reads up to it. The port clears the list. */
    for (index = 0; index < MAP_UNIT_COUNT + 2; index++) {
        candidates[index].unitIndex = -1;
    }

    for (index = 0; index < MAP_UNIT_COUNT; ++index) {
        MapUnitRecord *unit = &x1_MapUnit[index];
        unsigned int oldFlags = unit->flags;
        float distance;

        unit->flags &= ~MAP_UNIT_SELECTABLE;
        candidate->unitIndex = -1;
        if (!(x1_CheckBrokenMapUnit(unit) & 1)) {
            continue;
        }
        if (!x1_AimHeightCheck(unit)) {
            continue;
        }

        distance = CheckCornerDist(&x1_actor->position, unit);
        if (x1_GameLoopState.shoot_range < distance) {
            continue;
        }
        if (!x1_AimMapUnitLookCheck(unit)) {
            continue;
        }

        if ((oldFlags & MAP_UNIT_SELECTABLE) == 0) {
            x1_xglSoundEffectNormalID(UWAMONO_SE_AIM_LOCK, 0);
        }
        candidate->distance = distance;
        unitPosition = unit->position;
        unitPosition.y += 0.5f * unit->dimensions.y;
        unit->flags = unit->flags | MAP_UNIT_SELECTABLE;
        if (x1_GameLoopState.aim_unit_index == index) {
            selectedFound = 1;
        }
        candidate->unitIndex = index;
        x1_xglRotTransPers(&candidate->screen.vector, 0, &unitPosition, 0);
        ++candidateCount;
        ++candidate;
    }

    if (candidateCount < 2) {
        x1_GameLoopState.aim_unit_index = candidates[0].unitIndex;
        if (candidates[0].unitIndex != -1) {
            x1_SortLine(&actorScreen, &candidates[0].screen, 1);
        }
        return candidates[0].unitIndex;
    }

    /* Bubble-sort the candidates by screen x, restarting after each swap. */
    index = 1;
    if (candidates[1].unitIndex != -1) {
        for (;;) {
            if (candidates[index - 1].screen.point.x > candidates[index].screen.point.x) {
                savedCandidate = candidates[index];
                candidates[index] = candidates[index - 1];
                candidates[index - 1] = savedCandidate;
                index = 0;
            }
            ++index;
            if (!(index < MAP_UNIT_COUNT && candidates[index].unitIndex != -1)) {
                break;
            }
        }
    }

    /* Draw a sight line to each candidate, highlighting the selected one. */
    for (index = 0; index < MAP_UNIT_COUNT - 1 && candidates[index].unitIndex != -1; ++index) {
        x1_SortLine(&actorScreen, &candidates[index].screen,
                    x1_GameLoopState.aim_unit_index == candidates[index].unitIndex ? 1 : 0);
    }

    if (!selectedFound) {
        x1_GameLoopState.aim_unit_index = x1_CheckNearMapUnit();
    }

    /* R1 and L1 step the selection to the next and previous candidate. */
    if (x1_PadData.half_2a & PAD_R1) {
        x1_xglSoundEffectNormalID(UWAMONO_SE_CURSOR_MOVE, 0);
        for (index = 0; index <= candidateCount; ++index) {
            if (x1_GameLoopState.aim_unit_index == candidates[index].unitIndex) {
                if (candidates[index + 1].unitIndex == -1) {
                    x1_GameLoopState.aim_unit_index = candidates[0].unitIndex;
                } else {
                    x1_GameLoopState.aim_unit_index = candidates[index + 1].unitIndex;
                }
                return x1_GameLoopState.aim_unit_index;
            }
        }
    }

    if (x1_PadData.half_2a & PAD_L1) {
        x1_xglSoundEffectNormalID(UWAMONO_SE_CURSOR_MOVE, 0);
        for (index = candidateCount - 1; index >= 0; --index) {
            if (x1_GameLoopState.aim_unit_index == candidates[index].unitIndex) {
                if (index == 0) {
                    x1_GameLoopState.aim_unit_index = candidates[candidateCount - 1].unitIndex;
                } else {
                    x1_GameLoopState.aim_unit_index = candidates[index - 1].unitIndex;
                }
                return x1_GameLoopState.aim_unit_index;
            }
        }
    }

    return candidates[0].unitIndex;
}

/*
 * Returns 1 when the aim target is in view from the actor: no other unit blocks the
 * line (when UWAMONO_AIM_LOOK_UNITS is set), and the ground check reaches the
 * target (when UWAMONO_AIM_LOOK_GROUND is set).
 */
int x1_AimMapUnitLookCheck(MapUnitRecord *target) {
    Actor *listener = x1_GameLoopState.controlled_actor;
    UnduParam query;
    AlignedVector4 position;
    Vector4 direction;
    float result;

    if ((x1_GameLoopState.shoot_control & UWAMONO_AIM_LOOK_UNITS) != 0 &&
        x1_CrossCheckMapUnitAim(&listener->position, target) != -1) {
        return 0;
    }
    if ((x1_GameLoopState.shoot_control & UWAMONO_AIM_LOOK_GROUND) == 0) {
        return 1;
    }

    x1_UnduParamInit(&query);
    query.header = x1_UnduDataGetHeader(0x305, UNDU_HEADER_DIRECT);
    if (query.header == 0) {
        query.header = x1_UnduDataGetHeader(0, UNDU_HEADER_DIRECT);
        if ((listener->status_flags & UNDU_QUERY_HEIGHT_TABLE) != 0) {
            query.attrMask |= UNDU_QUERY_HEIGHT_TABLE;
        }
    }
    position = listener->position;
    direction.x = target->position.x - listener->position.x;
    direction.y = target->position.y - listener->position.y;
    direction.z = target->position.z - listener->position.z;
    direction.w = 1.0f;
    query.attrMask = UWAMONO_UNDU_QUERY_PROBE | UNDU_QUERY_FLOOR_BELOW | UNDU_QUERY_SAME_LEVEL;
    result = x1_UnduCheck(&position.x, &direction, &query);
    if (result == UNDU_NO_HEIGHT) {
        return 0;
    }
    if (!(__builtin_fabsf(position.x - target->position.x) < x1_aimMapUnitLookEpsilon)) {
        return 0;
    }
    return __builtin_fabsf(position.z - target->position.z) < x1_aimMapUnitLookEpsilon;
}

/* Returns the distance from a point to a unit's outline: to the circle's edge, or for a box to its nearest corner. */
static float CheckCornerDist(const Vector4 *position, MapUnitRecord *unit) {
    Vector4 corner;
    float distance;

    switch (unit->uwamono.shape) {
    case UWAMONO_SHAPE_CIRCLE: distance = x1_CheckDist2D(position, &unit->position) - unit->dimensions.x; break;
    case UWAMONO_SHAPE_BOX: {
        float offsetX = __builtin_fabsf(position->x - unit->position.x);
        float offsetZ;

        corner = unit->dimensions;
        if (offsetX < corner.x) {
            corner.x = offsetX;
        }
        offsetZ = __builtin_fabsf(position->z - unit->position.z);
        if (offsetZ < corner.z) {
            corner.z = offsetZ;
        }
        distance = x1_CheckDist2D(position, &unit->position);
        distance -= __builtin_sqrtf(corner.x * corner.x + corner.z * corner.z);
        break;
    }
    default: distance = x1_CheckDist2D(position, &unit->position); break;
    }
    return distance;
}

/*
 * Per-frame update shared by the map objects: runs the unit's sequences, lets it fall,
 * keeps the translation of its basis (its own matrix or its map part's) at its position,
 * and plays its loop sound.
 */
void x1_UwamonoCommonFunc(MapUnitRecord *unit) {
    UwamonoWork *work = &unit->uwamono;

    if (unit->serial < UWAMONO_SERIAL_RESOURCE_BASE) {
        x1_MAP_updateUnitPartsSequence(unit);
    } else {
        x1_MAP_updateUnitSequence(unit);
    }

    if (work->fall != 0) {
        x1_CheckUwamonoHeight(unit);
    }

    unit->basis[3][0] = unit->position.x;
    unit->basis[3][1] = unit->position.y;
    unit->basis[3][2] = unit->position.z;

    if (work->loopSound > 0) {
        x1_UwamonoBgmFunc(unit);
    }
}

/* Writes the map parts of the uwamono units (breakable parts, traps, item boxes and symbols that
 * stand on a map part) for the transform the picture shows between two logic frames. The
 * field loop calls it after x1_MapPartsShow, on every piece for which that wrote the parts. The
 * logic writes each part again from its logical values on its next logic frame. */
void x1_UwamonoPartsShow(void) {
    MapUnitRecord *unit = x1_MapUnit;
    int i;

    for (i = 0; i < MAP_UNIT_COUNT; i++, unit++) {
        if (unit->serial < 0 || unit->serial >= UWAMONO_SERIAL_RESOURCE_BASE) {
            continue;
        }
        if (unit->update == x1_MAP_updateUnitKoware || unit->update == x1_MAP_updateUnitTrap ||
            unit->update == x1_MAP_updateUnitItemBox || unit->update == x1_MAP_updateUnitItemSymbol) {
            x1_MapPartsShowUnit(unit);
        }
    }
}

/* Plays the unit's loop sound at its position, or, when projectSound is set, at the point of the
 * line along the unit's X axis that is nearest the player. */
void x1_UwamonoBgmFunc(MapUnitRecord *unit) {
    UwamonoWork *work = &unit->uwamono;
    AlignedVector4 soundPosition;

    if (work->projectSound == 0) {
        soundPosition = unit->position;
    } else {
        float x = unit->position.x;
        float y = unit->position.y;
        float z = unit->position.z;
        const float *direction = unit->basis[0];
        Actor *player = x1_GameLoopState.controlled_actor;
        float projection = (player->position.x - x) * direction[0] + (player->position.y - y) * direction[1] +
                           (player->position.z - z) * direction[2];

        soundPosition.x = x + projection * direction[0];
        soundPosition.y = y + projection * direction[1];
        soundPosition.z = z + projection * direction[2];
        soundPosition.w = 1.0f;
    }
    x1_xglSoundEffectPosID(work->loopSound, &soundPosition.x, 1, unit->slot + 1);
}

/* Fades out the loop sound of every active unit that plays one. */
void x1_UwamonoBgmFadeOut(void) {
    MapUnitRecord *unit = x1_MapUnit;
    int i;
    int loopSound;
    int bank;
    unsigned short handle;

    for (i = 0; i < MAP_UNIT_COUNT; i++, unit++) {
        if (!(unit->flags & MAP_UNIT_ACTIVE)) {
            continue;
        }
        loopSound = unit->uwamono.loopSound;
        if (loopSound < 0) {
            continue;
        }
        if (loopSound > SOUND_ID_MAX) {
            continue;
        }
        bank = loopSound >> 16;
        handle = x1_SoundWork.effect_banks[bank].handle;
        if (handle == SOUND_BANK_EMPTY) {
            continue;
        }
        x1_SsdFadeoutEffect((handle << 16) + (loopSound & SOUND_ID_ENTRY_MASK), UWAMONO_BGM_FADE_FRAMES, unit->slot + 1);
    }
}

/* Applies gravity to the unit, then bounces it off the ground or off a unit below it. */
void x1_CheckUwamonoHeight(MapUnitRecord *unit) {
    UwamonoWork *work = &unit->uwamono;
    float floorHeight;
    UnduParam query;

    x1_UnduParamInit(&query);
    query.header = x1_UnduDataGetHeader(0, UNDU_HEADER_DIRECT);
    if (work->useHeightTable != 0) {
        query.attrMask |= UNDU_QUERY_HEIGHT_TABLE;
    } else {
        query.attrMask = UWAMONO_UNDU_QUERY_PROBE | UNDU_QUERY_SAME_LEVEL;
    }

    floorHeight = x1_UnduCheck(&unit->position.x, 0, &query);
    if (unit->fall_velocity > x1_uwamonoMaxFallVelocity) {
        unit->fall_velocity -= x1_uwamonoGravity;
    }

    unit->position.y += unit->fall_velocity;
    if (floorHeight > unit->position.y) {
        unit->fall_velocity = -unit->fall_velocity * UWAMONO_BOUNCE_DAMPING;
        unit->position.y = floorHeight + x1_uwamonoFloorOffset;
        if (unit->fall_velocity < x1_uwamonoLandStopVelocity) {
            unit->flags |= MAP_UNIT_LANDED;
            unit->fall_velocity = 0.0f;
        }
    } else {
        int hitIndex = x1_HitCheckUwamono(unit);
        float hitHeight;
        float reboundVelocity;
        if (hitIndex == -1) {
            return;
        }
        hitHeight = x1_MapUnit[hitIndex].position.y + x1_MapUnit[hitIndex].dimensions.y + x1_uwamonoHitHeightPadding;
        reboundVelocity = -unit->fall_velocity;
        unit->fall_velocity = UWAMONO_BOUNCE_DAMPING * reboundVelocity;
        unit->position.y = hitHeight;
        if (unit->fall_velocity < x1_uwamonoBounceStopVelocity) {
            unit->fall_velocity = 0.0f;
        }
    }
}

/* Returns the index of the first unbroken, visible, active map unit other than self that
 * self's position hits, or -1. */
int x1_HitCheckUwamono(MapUnitRecord *self) {
    int index = 0;

    do {
        MapUnitRecord *unit = &x1_MapUnit[index];

        if (unit->serial != -1 && unit->slot != self->slot) {
            unsigned int flags = unit->flags;
            if (!(flags & MAP_UNIT_BROKEN)) {
                if (!(flags & MAP_UNIT_HIDDEN) && unit->uwamono.shape && (flags & MAP_UNIT_ACTIVE) &&
                    x1_HitCheckUwamonoAt(self, unit)) {
                    return index;
                }
            }
        }
        ++index;
    } while (index < MAP_UNIT_COUNT);
    return -1;
}

/* Tests self's position against one unit by height, then by its circle or box shape. Returns 1 on a hit. */
int x1_HitCheckUwamonoAt(MapUnitRecord *self, MapUnitRecord *unit) {
    float actorHeight = self->position.y;
    float baseHeight = unit->position.y;

    if (!(actorHeight < baseHeight) && !(baseHeight + unit->dimensions.y < actorHeight)) {
        switch (unit->uwamono.shape) {
        case UWAMONO_SHAPE_CIRCLE:
            if (x1_CheckDist2D(&self->position, &unit->position) < unit->dimensions.x + UWAMONO_HIT_RADIUS_PADDING)
                return 1;
            return 0;
        case UWAMONO_SHAPE_BOX: return x1_HitCheckBoxUwamono(self, unit);
        default: return 0;
        }
    }
    return 0;
}

/* Tests self's position against a box unit's footprint along its own axes, widened by
 * UWAMONO_BOX_HIT_MARGIN. Returns nonzero on a hit. */
int x1_HitCheckBoxUwamono(MapUnitRecord *self, MapUnitRecord *unit) {
    Vector4 position = unit->position;
    float (*matrix)[4] = unit->basis;
    float margin;
    float actorX = self->position.x;
    float actorZ = self->position.z;
    float offsetZ;
    float offsetX;
    float testDistance;
    float depth;
    float differenceX;
    float differenceZ;
    float depthSquared;

    offsetZ = actorZ - position.z;
    offsetX = actorX - position.x;
    testDistance = offsetX * matrix[0][0] + offsetZ * matrix[0][2];
    margin = UWAMONO_BOX_HIT_MARGIN;
    if (__builtin_fabsf(testDistance) > unit->dimensions.x + margin) {
        return 0;
    }
    offsetX = testDistance * matrix[0][0] + position.x;
    differenceX = actorX - offsetX;
    offsetZ = testDistance * matrix[0][2] + position.z;
    differenceZ = actorZ - offsetZ;
    testDistance = differenceX * differenceX + differenceZ * differenceZ;
    depth = unit->dimensions.z + margin;
    depthSquared = depth * depth;
    return testDistance < depthSquared;
}

/*
 * Draws the radar: a red dot at the centre for the player, and a yellow dot for each
 * visible enemy within RADAR_RANGE, offset by RADAR_SCALE.
 */
void x1_DrawRadar(void) {
    UwamonoColor color;
    UwamonoScreenPoint position;
    const Actor *listener = x1_GameLoopState.controlled_actor;
    int index;

    color.red = 0xFF;
    color.green = 0;
    color.blue = 0;
    color.alpha = 0x80;
    position.point.x = RADAR_CENTER_X;
    position.point.y = RADAR_CENTER_Y;
    position.point.z = RADAR_DEPTH;
    position.point.w = 0.0f;
    x1_DrawSprite(&position, &color, RADAR_DOT_HALF_SIZE, RADAR_DOT_HALF_SIZE);

    color.red = 0xFF;
    color.green = 0xFF;
    color.blue = 0;
    color.alpha = 0x80;
    for (index = 0; index < ACTOR_COUNT; index++) {
        const Actor *candidate = &x1_actor[index];
        float diffX;
        float diffZ;
        int x;
        int z;
        int absX;
        int absZ;

        if (candidate->inUseId < 0 || (candidate->flags & UWAMONO_ACTOR_HIDDEN) != 0 || !candidate->modelResource ||
            index == listener->number) {
            continue;
        }
        diffZ = candidate->position.z - listener->position.z;
        diffX = candidate->position.x - listener->position.x;
        position.point.x = RADAR_CENTER_X;
        position.point.y = RADAR_CENTER_Y;
        z = (int)(diffZ * RADAR_SCALE);
        x = (int)(diffX * RADAR_SCALE);
        absX = x < 0 ? -x : x;
        absZ = z < 0 ? -z : z;
        if (absX < RADAR_RANGE && absZ < RADAR_RANGE) {
            position.point.x = x + RADAR_CENTER_X;
            position.point.y = z + RADAR_CENTER_Y;
            x1_DrawSprite(&position, &color, RADAR_DOT_HALF_SIZE, RADAR_DOT_HALF_SIZE);
        }
    }
}

/*
 * Draws one flat sprite centred on position, with the given colour and half sizes, into the
 * frame being built. The original added a sprite of the console's drawing commands to the
 * current packet list: alpha blending (Cs - Cd) * As + Cd, depth test always, the depth of
 * the point.
 */
void x1_DrawSprite(const UwamonoScreenPoint *position, const UwamonoColor *color, int width, int height) {
    ZrFrame *frame = x1_screen_frame();
    ZrState state;
    Zr2dVertex corners[2];
    uint32_t rgba;
    uint32_t depth;

    if (frame == 0) {
        return;
    }
    rgba = x1_screen_rgba((unsigned int)color->red, (unsigned int)color->green, (unsigned int)color->blue,
                          (unsigned int)color->alpha);
    depth = x1_screen_depth((uint32_t)position->point.z);
    zr_state_default(&state);
    state.blend = ZR_BLEND_NORMAL;
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.depth_write = 1;
    zr_2d_set_state(frame, &state);
    x1_screen_vertex(&corners[0], position->point.x - width, position->point.y - height, depth, rgba, 0.0f, 0.0f);
    x1_screen_vertex(&corners[1], position->point.x + width, position->point.y + height, depth, rgba, 0.0f, 0.0f);
    zr_2d_sprite(frame, corners);
}

/* Draws a queued sight line at its place in the model library's flush. The original's line
 * strip set no test of its own and was drawn with the model library's depth test. */
static void UwamonoDrawSightLine(void *user) {
    const UwamonoSightLine *line = user;
    ZrFrame *frame = x1_screen_frame();
    ZrState state;
    Zr2dVertex vertices[2];
    int i;

    if (frame == 0) {
        return;
    }
    zr_state_default(&state);
    state.depth_test = ZR_DEPTH_GEQUAL;
    state.depth_write = 1;
    zr_2d_set_state(frame, &state);
    for (i = 0; i < 2; i++) {
        x1_screen_vertex(&vertices[i], line->x[i], line->y[i], line->z[i], line->rgba, 0.0f, 0.0f);
    }
    zr_2d_lines(frame, vertices, 2);
}

/*
 * Draws a sight line between two screen points: blue when mode is 1 (selected),
 * red otherwise. It is drawn only when lineflg is set and both points have a
 * non-negative depth.
 */
void x1_SortLine(const UwamonoScreenPoint *from, const UwamonoScreenPoint *to, int mode) {
    UwamonoSightLine *line;

    if (from->point.z < 0 || to->point.z < 0 || !x1_lineflg) {
        return;
    }
    line = x1_nml_frame_alloc(sizeof(*line));
    if (line == 0) {
        return;
    }
    if (mode == 1) {
        line->rgba = x1_screen_rgba(0, 0, 255, 0);
    } else {
        line->rgba = x1_screen_rgba(255, 0, 0, 0);
    }
    line->x[0] = from->point.x;
    line->y[0] = from->point.y;
    line->z[0] = x1_screen_depth((uint32_t)from->point.z);
    line->x[1] = to->point.x;
    line->y[1] = to->point.y;
    line->z[1] = x1_screen_depth((uint32_t)to->point.z);
    x1_nmlModelDirectDraw(UWAMONO_LINE_DIRECT_MODE, UwamonoDrawSightLine, line);
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
/* JP: ■■■上物常駐物オーバーフロー %dK byte■■■
 * EN: === Field object resident overflow %dK bytes === */
const char x1_fieldResidentOverflowFormat[48] =
    "\242\243\242\243\242\243\276\345\312\252\276\357\303\363\312\252\245\252\241\274\245\320\241\274\245\325\245\355"
    "\241\274 %dK byte\242\243\242\243\242\243\n";

const char x1_uwamonoDatUsageFormat[40] = "use uwamono dat=%dK byte obj count=%d\n";

const char x1_karakamaItemboxPath[32] = "data\\karakama\\itembox.dat";

const char x1_karakamaEvtItemPath[32] = "data\\karakama\\evtitem.dat";

const char x1_alreadyMapUnitFormat[24] = "ID=%d already MapUnit\n";

const char x1_createUwamonoOverflowFormat[32] = "Create Uwamono over flow!\n";

const char x1_setSizeFormat[16] = "SetSize\n";

const char x1_xyzVectorFormat[16] = "x=%f y=%f z=%f\n";

const char x1_illegalUwaNullFormat[40] = "Illegal UWA_NULL!  id=%d serial=%d\n";

const char x1_illegalUwamonoTypeFormat[40] = "Illegal Uwamono Type %d\n";

const char x1_illegalKowareKindFormat[32] = "Illegal Koware Kind = %d\n";

/* JP: 壊れ物生成エラー パーツナンバーが不正です %d
 * EN: Breakable creation error: invalid part number %d */
const char x1_breakableCreateErrorFormat[48] =
    "\262\365\244\354\312\252\300\270\300\256\245\250\245\351\241\274 "
    "\245\321\241\274\245\304\245\312\245\363\245\320\241\274\244\254\311\324\300\265\244\307\244\271 %d\n";

const char x1_createKowaremonoFormat[56] = "Create Kowaremono id=%d kind=%d pos x=%f y=%f z=%f\n";

const char x1_createUwamonoUnitOverflowFormat[32] = "Create Uwamono unit over flow!\n";

const char x1_createKowaremonoUnitOverflowFormat[40] = "Create Kowaremono unit over flow!\n";

const char x1_kowareDeleteFormat[40] = "unit koware delete id=0x%x serial=%d\n";

const char x1_hitCheckMatrixFormat[16] = "MAT %f %f %f";

const char x1_hitCheckPosFormat[16] = "POS %f %f %f";

const char x1_hitCheckLenRadiusFormat[16] = "len=%f r=%f";

const char x1_matrixHitLabel[16] = "MATRIX_HIT";

const char x1_shootMapUnitFormat[32] = "Act Shoot MapUnit=%d\n";

float x1_activeCursolMinScale = 0.55000001192092896f;

float x1_activeCursolScaleFloor = 0.55000001192092896f;

const float x1_mapUnitHitHeightScale = 0.89999997615814209f;

const float x1_mapUnitHitBelowMargin = 1.7999999523162842f;

const float x1_mapUnitPosHitHeightScale = 0.89999997615814209f;

const float x1_mapUnitPosHitBelowMargin = 1.7999999523162842f;

float x1_nyuruCircleRadiusMargin = 0.0099999997764825821f;

float x1_nyuruMatrixStillThreshold = 0.0010000000474974513f;

float x1_nyuruMatrixStillEpsilon = 0.0010000000474974513f;

float x1_nyuruCornerRadius = 0.0099999997764825821f;

float x1_shootMotionSpeed = 0.033333335071802139f;

float x1_shootProgressThreshold = 0.20000000298023224f;

const float x1_uwamonoAreaHeightScale = 0.89999997615814209f;

const float x1_uwamonoAreaLowerMargin = 1.7999999523162842f;

const float x1_crossActorHeightLimit = 0.30000001192092896f;

float x1_crossCheckMapUnitPadding = 0.10000000149011612f;

float x1_aimMapUnitLookEpsilon = 0.0099999997764825821f;

float x1_uwamonoMaxFallVelocity = -0.60000002384185791f;

float x1_uwamonoGravity = 0.05000000074505806f;

float x1_uwamonoFloorOffset = 0.0010000000474974513f;

float x1_uwamonoLandStopVelocity = 0.05000000074505806f;

float x1_uwamonoBounceStopVelocity = 0.10000000149011612f;

float x1_uwamonoHitHeightPadding = 0.0010000000474974513f;

const char x1_lexFileExtension[8] = ".lex";

const char x1_xtxFileExtension[8] = ".xtx";

const char x1_brokenMethodName[8] = "broken";

const char x1_hitCheckLenFormat[8] = "len=%f";

const char x1_hitCheckXFormat[8] = "x=%f";

const char x1_hitCheckYFormat[8] = "y=%f";

const char x1_hitCheckZFormat[8] = "z=%f";

const char x1_hitCheckUFormat[8] = "u=%f";

const char x1_hitCheckVFormat[8] = "v=%f";

const char x1_hitCheckWFormat[8] = "w=%f";
