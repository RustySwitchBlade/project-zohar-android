/* Player control and the player's resources (main/look_at_player.c) against the converted
 * pack, with the real resource system, map code, collision queries, actor table and motion
 * code.
 *
 * The test loads the resources of the first field scene, data\scene\cf0210.txt, through the
 * scene loader. Its first command, `player`, reads the party leader's model, textures,
 * skeletons and motion pack into the player's block. The scene also loads the first field
 * map, MC_VOK21. The player is created as the game creates it (ACT_create in slot 0 with id
 * 1, Player_System_Init) and given the files of the player's block as Chr.setPlayer does.
 * Pad input goes through the input module and the game's pad layer (main/xgl_pad.c).
 *
 * The expected values come from documentation/game/field.md ("The player"):
 *   - stick deflections below 32 of 128 stand still, 32 to 95 walk, 96 and more run, and
 *     the speed in world units per frame is the deflection times 0.0008
 *   - the stick direction is continuous 360° (atan2f of the unfiltered left stick with a
 *     radial dead zone) and turned by the yaw of the field camera (CfCameraDefine[0] angles[1]),
 *     so up walks away from the camera
 *   - the player turns a quarter of the remaining angle per frame
 *   - gravity is -0.05 per frame and the floor mesh (UnduCheck) gives the height
 *   - the speed picks the idle (0), walk (1) or run (3) motion
 * and from documentation/game/map-and-units.md: UnduGet(x, z) is the floor height and
 * -1000 where there is no floor.
 *
 * A second scene, data\scene\cf1820.txt, has the lift between cf1820 and cf1710: its platform
 * is a floor of the height-table kind, whose height the lift's task writes into the floor height
 * table once per logic frame (main/tya_elevator_task.c). The test holds the player on it, as the
 * ride's script does (Runtime.setPlayerControl(false), Chr.setElevatorMode(1)), moves the table
 * as the lift does, and runs the field loop's pieces (main/game.c, main/field_step.c) at 30, 120
 * and 240 pictures a second: held before the ride, held after the player's move in the logic
 * frame in which the lift starts, and held and put on the platform after the move, as the rides'
 * scripts in the game do in a logic frame in which the lift writes a new floor. On the same floor,
 * in and outside elevator mode, a hold after the move comes while the player turns and falls, as
 * a talk's can (main/game.c runs x1_checkTalkPoint after the player's move), at even and uneven
 * pieces: alone, with the map's colour or the lift's floor changing after the move, and with the
 * script putting her elsewhere or writing her heading, her turn or her fall speed. Where the
 * remaining pieces of such a logic frame run as they did before the held player's whole steps, and
 * where a value is changed by some amount instead of set, the test prints how far the logic
 * frames' starts are from the original rate's and does not check it.
 *
 * Exit code 77 means that the pack is not there and the test was skipped.
 * The stand-ins below are weak, so that a build that links the real function of a file
 * ported later takes that one. */
#include "main/act_1.h"
#include "main/act_2.h"
#include "main/enemy_1.h"
#include "main/field_step.h"
#include "main/game_loop_state.h"
#include "main/get.h"
#include "main/jnt.h"
#include "main/look_at_player.h"
#include "main/near_dir.h"
#include "main/map_1.h"
#include "main/maptbl.h"
#include "main/Undulate.h"
#include "main/xgl_cd.h"
#include "main/xgl_pad.h"
#include "main/xgl_render.h"
#include "main/xgl_thread.h"
#include "act_1.h"
#include "res_get_path.h"
#include "x1_files.h"
#include "x1_resource.h"
#include "zohar/zfs.h"
#include "zohar/zi.h"
#include "zohar/zmem.h"
#include "zohar/zrt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "x1_test_data.h"

#undef printf

#define PACK_PATH X1_TEST_MAIN_PACK
#define AREA 0x01000000
#define FIRST_FIELD_SCENE 210 /* a field scene id has no event bit: data\\scene\\cf0210.txt */
#define MAP_VOK21 36
#define LIFT_SCENE 1820 /* data\\scene\\cf1820.txt: the lift between cf1820 and cf1710 */
#define GAMEPAD_ID 9
#define AXIS_LEFT_X 0
#define AXIS_LEFT_Y 1
#define PLAYER_CHARACTER 1 /* the party leader of a new game */
#define PLAYER_ID 1        /* GameInit: ACT_create(0, 1) */
#define WALK_RATE 0.0008f
#define RUN_STEP (127.0f * WALK_RATE)
#define PI 3.14159265f

void x1_overlay_init(void);
void x1_overlay_load(int overlay);
void x1_GameResourceInit(int unused_area, int size);
void x1_Player_System_Init(Actor *player_actor);
void x1_GameCfPlayerMove(void);
void x1_GameCfPlayerPiece(void);
void x1_GameCfPlayerPieceStop(void);
void x1_GameCfPlayerMoveInit(void);
void x1_xglPadInitial(void);
void x1_ACT_setModelWrapper(Actor *actor, int unused);
void x1_ACT_setHumanHand(Actor *actor, int hand);
void x1_ACT_setRelation(Actor *child, Actor *parent, int joint, int mode);
float x1_UnduCheck(float *sample, void *output, UnduParam *query);
void x1_UnduParamInit(UnduParam *query);
extern XglPadRecord x1_PadData[2];

/* ---- Checks ---- */
static int failures;
static int checks;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            if (failures < 60)                                                                                         \
                printf("FAILED line %d: %s\n", __LINE__, #condition);                                                  \
        }                                                                                                              \
    } while (0)

#define CHECK_INT(actual, expected)                                                                                    \
    do {                                                                                                               \
        long long actual_value = (actual);                                                                             \
        long long expected_value = (expected);                                                                         \
        checks++;                                                                                                      \
        if (actual_value != expected_value) {                                                                          \
            failures++;                                                                                                \
            if (failures < 60)                                                                                         \
                printf("FAILED line %d: %s is %lld, expected %lld\n", __LINE__, #actual, actual_value,                 \
                       expected_value);                                                                                \
        }                                                                                                              \
    } while (0)

#define CHECK_NEAR(actual, expected, tolerance)                                                                        \
    do {                                                                                                               \
        double actual_value = (actual);                                                                                \
        double expected_value = (expected);                                                                            \
        checks++;                                                                                                      \
        if (!(fabs(actual_value - expected_value) <= (tolerance))) {                                                   \
            failures++;                                                                                                \
            if (failures < 60)                                                                                         \
                printf("FAILED line %d: %s is %.7g, expected %.7g\n", __LINE__, #actual, actual_value,                 \
                       expected_value);                                                                                \
        }                                                                                                              \
    } while (0)

#define STAND_IN __attribute__((weak))

/* The record of the game loop (main/game.c). */
GameLoopState x1_GameLoopState;

/* ---- Stand-ins of files that are not linked ---- */
typedef struct TestFadeState {
    u8 unmodeled_00[0x10];
    u8 state;
    u8 unmodeled_11[3];
} TestFadeState;
extern TestFadeState x1_tsk;

/* The model library: the test draws nothing. */
STAND_IN void x1_nmlModelSetLight(Matrix4 *colorMatrix, Matrix4 *normalMatrix) {}
STAND_IN void x1_nmlModelSetTexture(const char *texture) {}
STAND_IN void x1_nmlModelSetMapEntry(void) {}
STAND_IN void x1_nmlModelSetMulColor(const Vector4 *color) {}
STAND_IN int x1_nmlModelSetRenderLevel(int level) {
    return 0;
}
STAND_IN void x1_nmlModelSetPlace(Matrix4 *place) {}
STAND_IN void x1_nmlModelSetClip(int clip) {}
STAND_IN void x1_nmlModelEntry(void *model) {}
STAND_IN void x1_nmlModelSetSortOffset(float offset) {}
STAND_IN void x1_nmlModelSetMapShadowParts(int partId) {}
STAND_IN void x1_nmlModelSetTexMap(int mode, int size, float weight) {}
STAND_IN void x1_nmlModelSetShadowCaster(int kind, int size) {}
STAND_IN void x1_nmlModelSetToumei(int enabled) {}
STAND_IN void x1_nmlModelSetZwrite(int enabled) {}
STAND_IN void x1_nmlModelSetStencil(int enabled) {}
STAND_IN void x1_nmlModelSetFilter(int filter, float start, float end) {}
STAND_IN void x1_nmlModelSetTransparency(float transparency) {}
STAND_IN void x1_nmlModelSetReflTransparency(float transparency) {}
STAND_IN void x1_nmlModelSetShadowMapEntry(void) {}
STAND_IN void x1_nmlModelGetGblPosition(Vector4 *position) {
    position->x = position->y = position->z = 0.0f;
    position->w = 1.0f;
}
STAND_IN void x1_nmlModelSetPartsVisible(void *model, int partId, int visible) {}
STAND_IN void x1_nmlModelSetMapLastInit(void) {}
STAND_IN void x1_nmlModelSetFadeInCancel(int frames) {}
STAND_IN void x1_nmlModelSetFadeOutCancel(int frames) {}
STAND_IN void x1_nmlModelSendBackBufferSignal(void) {}
STAND_IN void x1_nmlModelSetGlobalFogDist(float a, float b, float c, float d) {}
STAND_IN void x1_nmlModelSetGlobalFogCol(const Vector4 *color) {}
STAND_IN void x1_xglCullingMapSet(const void *cullingMap) {}
STAND_IN int x1_dataThinkDataSet(int thinkNo, const void *data) {
    return 0;
}
STAND_IN int x1_dataThinkNameGet(char *path, int scene_id) {
    path[0] = 0;
    return 0;
}

/* The rest of the model library that the actor code names. None of them is reached by the
 * player's movement, and each answers 0. */
#define MODEL_STAND_IN(name)                                                                                           \
    STAND_IN long name() {                                                                                             \
        return 0;                                                                                                      \
    }
MODEL_STAND_IN(x1_nmlModelAskNonLinearCamera)
MODEL_STAND_IN(x1_nmlModelClear)
MODEL_STAND_IN(x1_nmlModelSetAlpha)
MODEL_STAND_IN(x1_nmlModelSetAxisSymmetry)
MODEL_STAND_IN(x1_nmlModelSetFaceModel)
MODEL_STAND_IN(x1_nmlModelSetFogCol)
MODEL_STAND_IN(x1_nmlModelSetFogDist)
MODEL_STAND_IN(x1_nmlModelSetHumanModel)
MODEL_STAND_IN(x1_nmlModelSetParent)
MODEL_STAND_IN(x1_nmlModelSetPartsPixelAlpha)
MODEL_STAND_IN(x1_nmlModelSetPixelAlpha)
MODEL_STAND_IN(x1_nmlModelSetPointLight)
MODEL_STAND_IN(x1_nmlModelSetScale)
MODEL_STAND_IN(x1_nmlModelSetShadowHeight)
MODEL_STAND_IN(x1_nmlModelSetShapeId)
MODEL_STAND_IN(x1_nmlModelSetWindow)
MODEL_STAND_IN(x1_nmlModelCalcClip)

/* The renderer, as far as the map change fade reaches it. */
STAND_IN XglRenderState x1_sRender;
STAND_IN void x1_xglRenderDrawFlipPk(XglPacket *packet) {}

/* The studio: one light and the studio cameras. */
static StudioLight test_light;
static StudioCamera test_cameras[8];
STAND_IN StudioLight *x1_xglStudioGetLight2(void) {
    return &test_light;
}
STAND_IN void x1_xglLightCalcMatrix(StudioLight *lightSet) {}
STAND_IN StudioCamera *x1_xglStudioGetCamera2(int index) {
    return &test_cameras[index & 7];
}
STAND_IN void x1_xglStudioGetCamera(StudioCamera **camera, int index) {
    *camera = &test_cameras[index & 7];
}
STAND_IN StudioCamera *x1_xglStudioGetActiveCamera(void) {
    return &test_cameras[0];
}
STAND_IN StudioCamera *x1_xglStudioSelectGetActiveCamera(int studio_index) {
    return &test_cameras[0];
}
STAND_IN void x1_xglStudioFlushActiveCamera(void) {}

/* The script machine, which a scene resource script ends in. */
static char script_loaded[256];
STAND_IN int x1_SCRIPT_load2(const char *path) {
    snprintf(script_loaded, sizeof(script_loaded), "%s", path);
    return 0;
}
STAND_IN void *x1_SCRIPT_exec2(void) {
    return 0;
}
STAND_IN void x1_SCRIPT_fade(int time) {}
STAND_IN void x1_SCRIPT_frameLock2Battle(void) {}
/* The field timer: input is read from its third frame on. */
STAND_IN int x1_SCRIPT_getCfTime(void) {
    return 100;
}
STAND_IN int x1_GameDiskChange(int disk) {
    return 0;
}
STAND_IN void x1_Intermission(int number) {}
STAND_IN void x1_GameMpeg2Play(char *name, int mode) {}
static char preset_loaded[64];
STAND_IN void x1_Enemy_LoadPreset(void *address, const char *name) {
    snprintf(preset_loaded, sizeof(preset_loaded), "%s", name);
}
STAND_IN int x1_sefLoadEffectCfName(int cf_id, char *effect_name) {
    return 0;
}
STAND_IN int x1_sefLoadMemoryEffectCfName(void *data, char *effect_name, int size) {
    return 0;
}
STAND_IN void *x1_sefCreateEffectCf(int code, int a, int b) {
    return 0;
}
STAND_IN void x1_sefDeleteEffectCf(void *effect) {}

/* The sound driver. */
static char leader_bank[64];
STAND_IN void x1_xglSoundLoadEffect(const char *name, void *address, int bank) {
    if (bank == 2)
        snprintf(leader_bank, sizeof(leader_bank), "%s", name);
}
STAND_IN void x1_xglSoundSendEffect(void *swd, void *sed, int bank) {}
STAND_IN void x1_xglSoundSendSmd(void *smd) {}
STAND_IN int x1_xglSoundSendSmd2(void *smd, int bank) {
    return 0;
}
STAND_IN void x1_xglSoundSequenceNormal(int volume) {}
STAND_IN void x1_xglSoundSequenceNormal2(int channel, int volume) {}
STAND_IN int x1_xglSoundEffectCheckID(int id, int arg) {
    return 0;
}
STAND_IN void x1_xglSoundEffectStopID(int id, int arg) {}
STAND_IN int x1_SsdCheckPlayEffectFileID(int file_id) {
    return 0;
}
STAND_IN int x1_SsdGetResultValue(int *value) {
    *value = 0;
    return 0;
}
STAND_IN int x1_SsdGetSeqPlayStatus(int sequence) {
    return 0;
}
STAND_IN void x1_xglFontDebugPrintf(int x, int y, const char *format, ...) {}
STAND_IN unsigned short x1_xglSRand(void) {
    static unsigned short value = 0x1234;

    value = (unsigned short)(value * 31 + 7);
    return value;
}
/* No story flag is set: the leader keeps its model and motion set. */
STAND_IN int x1_xglFlagsGet(int flag, int mode) {
    return 0;
}
STAND_IN char *x1_DB_pathGetShortPath(char *destination, const char *path, int size) {
    snprintf(destination, (size_t)size + 1, "%s", path);
    return destination;
}
STAND_IN void x1_DB_reset(int x, int y) {}
STAND_IN void x1_DB_println(const char *format, ...) {}
STAND_IN void x1_DB_params(const char *params) {}
STAND_IN void x1_LOG(const char *format, ...) {}

/* The enemies: none is in the scene. */
STAND_IN int x1_Check_EnemyBurn(void) {
    return 0;
}
STAND_IN int x1_Check_EnemyElec(void) {
    return 0;
}
STAND_IN int x1_Check_EnemyFound(void) {
    return 0;
}
STAND_IN void x1_Enemy_FindByEar(Actor *player, const Vector4 *position) {}

/* Ladders (main/get_ladder.c): the scene has none. The real file brings the script machine. */
STAND_IN int x1_Ladder_Main(Actor *player) {
    return 0;
}
/* The event locators (main/call_java_method.c), which start scripts. */
static int locator_checks;
STAND_IN void x1_Check_Locater(Actor *player) {
    locator_checks++;
}

/* The actor helpers of files this test does not link (main/game_radar.c, main/enemy_1.c,
 * main/set_motion.c, main/init_uwamono_sys.c), with the behaviour the test relies on. */
STAND_IN int x1_CheckActorExist(Actor *actor) {
    return actor->inUseId > 0 && !(actor->flags & 8);
}
STAND_IN int x1_Get_EffectCode(int attr) {
    int i;

    attr &= 0xff00;
    for (i = 0; i < 15; i++)
        if (attr == 0x8100 + 0x100 * i)
            return i;
    return -1;
}
STAND_IN int x1_Get_MostNear_Actor(Actor *player) {
    return player->number;
}
static int look_at_calls;
STAND_IN void x1_Actor_LookAt(Actor *actor) {
    look_at_calls++;
}
STAND_IN void x1_Actor_LookAt_Set(Actor *actor, int mode, Vector4 *target) {}
STAND_IN void x1_Actor_LookAt_Release(Actor *actor, int mode) {}
STAND_IN void x1_Actor_LookAt_Init(Actor *actor) {}
/* The floor light (main/game_id_light_set.c): the built build still probes through the
 * scratchpad address there (follow-up game_id_light_set.c:58-64). */
static int light_calls;
STAND_IN void x1_GameIdLightSet(Actor *actor, UnduParam *query) {
    light_calls++;
}
static int shadow_calls;
STAND_IN void x1_Set_Shadow(Actor *actor) {
    shadow_calls++;
}
/* No map unit is placed by this scene. */
STAND_IN int x1_HitCheckMapUnit(void *actor) {
    return -1;
}
/* A circle in the way while block_radius is not 0: the step is taken back as the real function
 * takes it back when no push clears the player of every unit. */
static float block_radius;
static Vector4 block_at;
STAND_IN int x1_HitCheckMapUnitWithNyuru(void *actor) {
    Actor *stepped = actor;

    if (block_radius == 0.0f || hypotf(stepped->position.x - block_at.x, stepped->position.z - block_at.z) >= block_radius)
        return 1;
    stepped->position.x -= stepped->velocity.x;
    stepped->position.z -= stepped->velocity.z;
    stepped->velocity.x = 0.0f;
    stepped->velocity.z = 0.0f;
    return 0;
}
STAND_IN void x1_ShootMapUnit(void) {
    printf("FAILED: the stand-in of x1_ShootMapUnit was called\n");
    failures++;
}
STAND_IN int x1_HitCheckMapUnitPos(const Vector4 *position) {
    return -1;
}
STAND_IN int x1_HitCheckMapUnitPosSize(const Vector4 *position, float size) {
    return -1;
}
STAND_IN int x1_CrossPointUwamono(const Vector4 *position, const Vector4 *previous, float radius, Vector4 *result) {
    return 0;
}

/* Data of other files. */
STAND_IN ActSequenceEntry x1_actSequence[64];
STAND_IN StudioLight x1_GameIdLight[16];
STAND_IN unsigned char x1_GameBgDrawType2Param[0x100] __attribute__((aligned(16)));
STAND_IN unsigned char x1_UnduTest[0x100] __attribute__((aligned(16)));
STAND_IN unsigned char x1_UnduTemp[0x100] __attribute__((aligned(16)));
STAND_IN unsigned char x1_SaveData[0x20000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_SoundWork[0x10000] __attribute__((aligned(16)));
STAND_IN EnemyWorkEntry x1_enepc[ENEMY_COUNT];
STAND_IN DoublewordVector4 x1_EnemyTarget;
STAND_IN short x1_EfTab_Code[15];
STAND_IN short x1_EfTab_Intr[15] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
STAND_IN short x1_EfTab_Loop[15];
STAND_IN int x1_EneTerritoryID;
STAND_IN const char x1_GameEmptyName[8] = "";
STAND_IN const char x1_GameMcTestName[16] = "MC_TEST";
STAND_IN char x1_EWDefaultResourcePath[23] = "data\\scene\\";
STAND_IN unsigned char x1_UseTestPath;
STAND_IN void *x1_AdrsEnemyPreset;

/* ---- The four system threads ---- */
void x1_xglRenderEntry(void *argument) {
    (void)argument;
    for (;;)
        x1_xglSleep();
}

void x1_xglStudioEntry(void *argument) {
    (void)argument;
    for (;;)
        x1_xglSleep();
}

/* ---- Pad input through the input module ---- */
static void stick(int x, int y) {
    ZpEvent e;

    memset(&e, 0, sizeof(e));
    e.type = ZP_EVENT_GAMEPAD_AXIS;
    e.a = GAMEPAD_ID;
    e.b = AXIS_LEFT_X;
    e.c = x;
    zi_handle_event(&e);
    e.b = AXIS_LEFT_Y;
    e.c = y;
    zi_handle_event(&e);
}

static void pad_frame(void) {
    zi_frame_advance();
    x1_xglPadRead();
}

/* ---- The player ---- */
static Actor *player;
static Actor *companion;

/* What Chr.setPlayer (main/chr.c) gives the player when the player's block is loaded. */
static void attach_player_block(void) {
    unsigned char *block = x1_GameCfPlayerBlock();

    ACTOR_RESOURCES(player)[0] = block + 0x0;
    ACTOR_RESOURCES(player)[1] = block + 0x70800;
    ACTOR_RESOURCES(player)[2] = block + 0xb1000;
    ACTOR_RESOURCES(player)[3] = block + 0xe7000;
    x1_ACT_allocMatrix(player, 0xaa);
    x1_ACT_setModelWrapper(player, 0);
    companion = x1_ACT_create(-2, PLAYER_CHARACTER + 0x10000);
    if (companion != 0) {
        ACTOR_RESOURCES(companion)[0] = block + 0xb4000;
        ACTOR_RESOURCES(companion)[2] = block + 0xe6000;
        ACTOR_RESOURCES(companion)[1] = 0;
        x1_ACT_allocMatrix(companion, 0x33);
        x1_ACT_setModelWrapper(companion, 0);
        companion->shadow_kind = 0;
        companion->flags &= ~0x20;
        x1_ACT_initMotion(companion);
        x1_ACT_setRelation(companion, player, 0x8000 | 0x200, 1);
    }
    x1_ACT_setHumanHand(player, 0);
    x1_ACT_setMotion(player, 0x8000);
    player->update = 0;
}

static int all_finite(const JntMatrix *matrices, int count) {
    int index;
    int element;

    for (index = 0; index < count; index++)
        for (element = 0; element < 16; element++)
            if (!isfinite(matrices[index].flat[element]))
                return 0;
    return 1;
}

static float floor_at(float x, float z) {
    return x1_UnduGet(x, z);
}

static float wrap_angle(float angle) {
    while (angle > PI)
        angle -= 2.0f * PI;
    while (angle < -PI)
        angle += 2.0f * PI;
    return angle;
}

static void wait_reads(void) {
    int rounds = 0;

    while (x1_xglCdSync() && rounds < 100000) {
        x1_xglSleep();
        rounds++;
    }
}

static unsigned int file_word(const unsigned char *bytes) {
    unsigned int word;

    memcpy(&word, bytes, 4);
    return word;
}

static void test_player(void) {
    unsigned char *block;
    int i;
    int slot = -1;
    float yaw = 0.7f;
    float x0;
    float z0;

    x1_GameResourceInit(0, AREA);
    memset(&x1_GameLoopState, 0, sizeof(x1_GameLoopState));
    /* The party leader: character 1, at +0x100a4 of the save block. */
    x1_SaveData[0x100a4] = PLAYER_CHARACTER;
    x1_SaveData[0x100a5] = 0;

    /* GameInit: the actor table, the move parameters and the player in slot 0. */
    x1_ACT_init();
    x1_GameCfPlayerMoveInit();
    player = x1_ACT_create(0, PLAYER_ID);
    CHECK(player == &x1_actor[0]);
    x1_GameLoopState.controlled_actor = player;
    x1_ACT_initMotion(player);
    x1_Player_System_Init(player);
    CHECK_INT(player->status_flags, 0x1910);

    /* The scene's resources: `player` in slot 0 is the player's block. */
    x1_GameResourceLoad(FIRST_FIELD_SCENE);
    wait_reads();
    block = x1_GameCfPlayerBlock();
    CHECK(block != 0);
    CHECK(block == x1_GameResource[0].address);
    CHECK_INT(x1_GameResource[0].size, 0x12a000);
    for (i = 0; i < GAME_RESOURCE_COUNT; i++)
        if (x1_GameResource[i].state == RES_TYPE_MAP && x1_GameResource[i].handle == MAP_VOK21)
            slot = i;
    CHECK(slot >= 0);
    printf("scene cf0210: player block %p, map MC_VOK21 in slot %d, script \"%s\", leader bank \"%s\"\n",
           (void *)block, slot, script_loaded, leader_bank);
    if (block == 0 || slot < 0)
        return;
    /* The files of the block carry their tags. */
    CHECK_INT(file_word(block + 0x0) & 0xffffff, 0x78656c);
    CHECK_INT(file_word(block + 0x70800) & 0xffffff, 0x585458);
    CHECK_INT(file_word(block + 0xb1000) & 0xffffff, 0x544e4a);
    CHECK_INT(file_word(block + 0xb4000) & 0xffffff, 0x78656c);
    CHECK_INT(file_word(block + 0xe6000) & 0xffffff, 0x544e4a);
    CHECK_INT(file_word(block + 0xe7000) & 0xffffff, 0x4b5046);
    /* A second `player` command finds the block loaded and reads nothing. */
    {
        unsigned char saved = block[0xe7004];

        block[0xe7004] = (unsigned char)(saved ^ 0x5a);
        x1_GameCfPlayerLoadResource(0);
        wait_reads();
        CHECK_INT(block[0xe7004], saved ^ 0x5a);
        block[0xe7004] = saved;
    }

    {
        char path[256];

        x1_RES_GetMdlFileName(path, PLAYER_CHARACTER);
        printf("player model \"%s\" (\"%.32s\"), skeleton %d joints, companion model \"%.32s\"\n", path,
               (const char *)block + 0x10, ((const JntHairIdSource *)(block + 0xb1000))->channel_limit,
               (const char *)block + 0xb4000 + 0x10);
    }
    attach_player_block();
    CHECK(player->modelResource == block);
    CHECK(player->move == block + 0xb1000);
    CHECK(player->animPackTables[0] == block + 0xe7000);

    /* The scene's `player_lock` command locks the pad until its event script lets go. */
    CHECK_INT(x1_GameLoopState.flags & 0x8000, 0x8000);
    x1_GameLoopState.flags &= ~0x8000u;

    /* Map change to the first entrance of the map. */
    x1_MapChangeResource(slot, 0);
    x1_tsk.state = 0;
    x1_sRender.final_packet_callback[3] = 0;
    printf("player at entrance 0: (%.4f, %.4f, %.4f) yaw %.4f, floor %.4f\n", player->position.x, player->position.y,
           player->position.z, player->rotation.y, floor_at(player->position.x, player->position.z));
    CHECK(floor_at(player->position.x, player->position.z) != UNDU_NO_HEIGHT);

    /* The pad layer with a connected gamepad. */
    x1_xglPadInitial();
    for (i = 0; i < 10; i++)
        pad_frame();

    /* Standing: idle motion, the player falls onto the floor. */
    x1_CfCameraDefine[0].angles.values[1] = yaw;
    stick(0, 0);
    for (i = 0; i < 30; i++) {
        pad_frame();
        x1_GameCfPlayerMove();
    }
    CHECK_INT(player->animation.slot.currentDataId, MOTION_ID_IDLE);
    CHECK_NEAR(player->position.y, floor_at(player->position.x, player->position.z), 1e-4);
    CHECK_NEAR(player->rotation.w, 0.0, 0.0);

    /* Walking: half a push straight up. */
    stick(0, -16384);
    pad_frame();
    printf("pad: axis %d %d, buttons %04x\n", x1_PadData[0].axis[2], x1_PadData[0].axis[3], x1_PadData[0].buttons);
    CHECK(x1_PadData[0].axis[3] < -32 && x1_PadData[0].axis[3] > -96);
    {
        int deflection = -x1_PadData[0].axis[3];
        float speed = (float)deflection * WALK_RATE;
        float heading = PI + yaw; /* up: atan2(0, -d) = pi */
        int frames;

        x0 = player->position.x;
        z0 = player->position.z;
        x1_GameCfPlayerMove();
        printf("walk: deflection %d, speed %.5f per frame, first step (%.5f, %.5f)\n", deflection, speed,
               player->position.x - x0, player->position.z - z0);
        CHECK_NEAR(player->rotation.w, speed, 1e-6);
        CHECK_NEAR(player->target_angle, heading, 1e-5);
        CHECK_NEAR(player->position.x - x0, sinf(heading) * speed, 2e-4);
        CHECK_NEAR(player->position.z - z0, cosf(heading) * speed, 2e-4);
        for (frames = 1; frames < 20; frames++) {
            float before = wrap_angle(player->target_angle - player->rotation.y);

            pad_frame();
            x1_GameCfPlayerMove();
            /* The turn takes a quarter of the remaining angle. */
            if (frames < 4)
                CHECK_NEAR(wrap_angle(player->target_angle - player->rotation.y), before * 0.75f, 1e-3);
            CHECK_NEAR(player->position.y, floor_at(player->position.x, player->position.z), 1e-4);
        }
        CHECK_INT(player->animation.slot.currentDataId, MOTION_ID_WALK);
        printf("walk: 20 frames from (%.4f, %.4f) to (%.4f, %.4f)\n", x0, z0, player->position.x, player->position.z);
    }

    /* Running: a full push to the right. */
    stick(32767, 0);
    pad_frame();
    {
        int deflection = x1_PadData[0].axis[2];
        float speed = (float)deflection * WALK_RATE;
        float heading = atan2f((float)deflection, 0.0f) + yaw;

        x0 = player->position.x;
        z0 = player->position.z;
        x1_GameCfPlayerMove();
        printf("run: deflection %d, speed %.5f per frame, first step (%.5f, %.5f)\n", deflection, speed,
               player->position.x - x0, player->position.z - z0);
        CHECK(deflection >= 96);
        CHECK_NEAR(player->rotation.w, speed, 1e-6);
        CHECK_NEAR(player->target_angle, heading, 1e-5);
        CHECK_NEAR(player->position.x - x0, sinf(heading) * speed, 2e-4);
        CHECK_NEAR(player->position.z - z0, cosf(heading) * speed, 2e-4);
        for (i = 0; i < 10; i++) {
            pad_frame();
            x1_GameCfPlayerMove();
        }
        CHECK_INT(player->animation.slot.currentDataId, MOTION_ID_RUN);
        /* The motion pack drives the skeleton: the run motion is found and the pose is finite. */
        CHECK(player->animation.animData != 0);
        CHECK(all_finite(player->jointMatrices, ((const JntHairIdSource *)player->move)->channel_limit));
    }

    /* Releasing the stick: idle again. */
    stick(0, 0);
    for (i = 0; i < 20; i++) {
        pad_frame();
        x1_GameCfPlayerMove();
    }
    CHECK_INT(player->animation.slot.currentDataId, MOTION_ID_IDLE);

    /* True 360-degree analog steering without 22.5-degree quantization or per-axis cardinal
     * snapping: an angle slightly off-cardinal (where axis[2] is zeroed by the 32-unit axial
     * dead zone) still steers smoothly on both logic frames and high-FPS piece frames, while a
     * sub-threshold radial deflection stays idle. */
    {
        float raw_x;
        float raw_y;
        float expected;

        /* Off-cardinal with |x| < 32 (axis[2] == 0, position[2] != 0) and |y| large. */
        stick(4500, -30000);
        pad_frame();
        CHECK_INT(x1_PadData[0].axis[2], 0);
        CHECK(x1_PadData[0].position[2] > 0 && x1_PadData[0].position[2] < 32);
        raw_x = (float)x1_PadData[0].position[2];
        raw_y = (float)x1_PadData[0].position[3];
        expected = atan2f(raw_x, raw_y) + yaw;
        x1_Step.dt = 0.25f;
        x1_GameCfPlayerMove();
        CHECK_NEAR(player->target_angle, expected, 1e-5);
        CHECK(fabsf(wrap_angle(player->target_angle - (PI + yaw))) > 0.05f);
        /* High-FPS piece frame reads the same unfiltered stick without cardinal snapping. */
        stick(5000, -30000);
        zi_frame_advance();
        x1_GameCfPlayerPiece();
        CHECK(fabsf(wrap_angle(player->target_angle - (PI + yaw))) > 0.05f);
        CHECK(fabsf(player->target_angle - expected) > 1e-3f);
        /* Intermediate angle between 22.5-degree sectors is not quantized. */
        stick(10000, -28000);
        pad_frame();
        raw_x = (float)x1_PadData[0].position[2];
        raw_y = (float)x1_PadData[0].position[3];
        expected = atan2f(raw_x, raw_y) + yaw;
        x1_Step.dt = 1.0f;
        x1_GameCfPlayerMove();
        CHECK_NEAR(player->target_angle, expected, 1e-5);
        /* Sub-threshold radial stick stays idle. */
        stick(4000, -4000);
        pad_frame();
        x1_GameCfPlayerMove();
        CHECK_NEAR(player->rotation.w, 0.0, 0.0);
        stick(0, 0);
        pad_frame();
        x1_GameCfPlayerMove();
    }

    /* Walls: 120 frames of running in each of eight directions from the entrance. The
     * player stays on the floor, and a run that ends at a wall stops there. */
    {
        int direction;
        int stopped = 0;

        for (direction = 0; direction < 8; direction++) {
            float angle = (float)direction * PI / 4.0f;
            int frame;
            int off_floor = 0;
            float tail_distance = 0.0f;
            float sx;
            float sz;

            x1_MapChangeResource(slot, 0);
            x1_tsk.state = 0;
            x1_sRender.final_packet_callback[3] = 0;
            x1_UnduParamInit(&player->ground_query);
            x1_CfCameraDefine[0].angles.values[1] = angle;
            stick(0, -32767);
            sx = player->position.x;
            sz = player->position.z;
            for (frame = 0; frame < 120; frame++) {
                float px = player->position.x;
                float pz = player->position.z;
                float height;

                pad_frame();
                x1_GameCfPlayerMove();
                height = floor_at(player->position.x, player->position.z);
                if (height == UNDU_NO_HEIGHT || fabsf(player->position.y - height) > 1e-3f)
                    off_floor++;
                if (frame >= 90)
                    tail_distance += hypotf(player->position.x - px, player->position.z - pz);
            }
            CHECK_INT(off_floor, 0);
            printf("wall run %d (heading %.3f): from (%.3f, %.3f) to (%.3f, %.3f, %.3f), %.3f units, last 30 frames "
                   "%.4f\n",
                   direction, angle + PI, sx, sz, player->position.x, player->position.y, player->position.z,
                   hypotf(player->position.x - sx, player->position.z - sz), tail_distance);
            /* Without a wall, 120 frames at 0.1016 units would be 12.2 units. */
            if (tail_distance < 0.1f)
                stopped++;
            stick(0, 0);
            for (frame = 0; frame < 5; frame++) {
                pad_frame();
                x1_GameCfPlayerMove();
            }
        }
        printf("wall runs that ended at a wall: %d of 8\n", stopped);
        CHECK(stopped >= 1);
    }

    /* Event lines with the player's steps on eight pieces of each logic frame: the ways of the
     * checks join, so a line anywhere on the run is crossed once. */
    {
        Vector4 checked;
        Vector4 first;
        Vector4 ends[2];
        int crossings = 0;
        int frame;
        int piece;

        x1_MapChangeResource(slot, 0);
        x1_tsk.state = 0;
        x1_sRender.final_packet_callback[3] = 0;
        x1_UnduParamInit(&player->ground_query);
        x1_CfCameraDefine[0].angles.values[1] = yaw;
        stick(0, -32767);
        x1_Step.dt = 0.125f;
        memset(ends, 0, sizeof(ends));
        for (frame = 0; frame < 12; frame++) {
            pad_frame();
            x1_GameCfPlayerMove();
            if (frame == 0) {
                first = player->position;
            } else {
                CHECK(player->previous_position.x == checked.x && player->previous_position.z == checked.z);
                if (frame == 1) {
                    /* Across the run, at a place that the player passes on a piece. */
                    float dx = player->position.x - first.x;
                    float dz = player->position.z - first.z;

                    CHECK(hypotf(dx, dz) > 0.05f);
                    ends[0] = ends[1] = first;
                    ends[0].x += dx * 0.5f - dz * 50.0f;
                    ends[0].z += dz * 0.5f + dx * 50.0f;
                    ends[1].x += dx * 0.5f + dz * 50.0f;
                    ends[1].z += dz * 0.5f - dx * 50.0f;
                }
                crossings += x1_Check_CrossingOver(&ends[0], &ends[1], &player->previous_position, &player->position) == 1;
            }
            checked = player->position;
            for (piece = 1; piece < 8; piece++)
                x1_GameCfPlayerPiece();
            CHECK(player->position.x != checked.x || player->position.z != checked.z);
        }
        CHECK_INT(crossings, 1);

        /* A player that a script puts elsewhere has no way from where it was: put there after the
         * pieces, and put there between the check and the pieces. */
        player->position.x = first.x;
        player->position.z = first.z;
        pad_frame();
        x1_GameCfPlayerMove();
        CHECK(player->previous_position.x == first.x && player->previous_position.z == first.z);
        player->position.x = first.x;
        player->position.z = first.z;
        for (piece = 1; piece < 8; piece++)
            x1_GameCfPlayerPiece();
        pad_frame();
        x1_GameCfPlayerMove();
        CHECK(player->previous_position.x == first.x && player->previous_position.z == first.z);
        x1_Step.dt = 1.0f;
        stick(0, 0);
        pad_frame();
        x1_GameCfPlayerMove();
    }

    /* A map unit in the way of a run whose steps are taken on eight pieces of each logic frame: the
     * unit stops the player, and no piece moves the player by more than its part of a step. */
    {
        const float step = RUN_STEP / 8.0f;
        float longest = 0.0f;
        float distance = 0.0f;
        int frame;
        int piece;

        x1_MapChangeResource(slot, 0);
        x1_tsk.state = 0;
        x1_sRender.final_packet_callback[3] = 0;
        x1_UnduParamInit(&player->ground_query);
        x1_CfCameraDefine[0].angles.values[1] = yaw;
        block_at = player->position;
        block_at.x += sinf(PI + yaw) * 1.5f;
        block_at.z += cosf(PI + yaw) * 1.5f;
        block_radius = 0.8f;
        stick(0, -32767);
        x1_Step.dt = 0.125f;
        for (frame = 0; frame < 30; frame++) {
            pad_frame();
            for (piece = 0; piece < 8; piece++) {
                const Vector4 before = player->position;
                float moved;

                if (piece == 0)
                    x1_GameCfPlayerMove();
                else
                    x1_GameCfPlayerPiece();
                moved = hypotf(player->position.x - before.x, player->position.z - before.z);
                longest = moved > longest ? moved : longest;
                distance += moved;
            }
        }
        printf("a unit in the way: %.4f units in 30 frames, the longest piece %.5f of %.5f\n", distance, longest, step);
        CHECK(distance > 0.3f && distance < 2.5f);
        CHECK(longest < step * 1.5f);
        x1_Step.dt = 1.0f;
        stick(0, 0);
        pad_frame();
        x1_GameCfPlayerMove();
        block_radius = 0.0f;
    }

    x1_ACT_init();
    x1_GameLoopState.controlled_actor = 0;
    x1_UnduInit(0);
}

/* ---- A held player on a lift ---- */

/* A floor's attribute in the walk mesh (main/Undulate.c): its kind, and for the height-table kind
 * the entry of the floor height table that gives its height. */
#define UNDU_ATTRIBUTE_KIND_MASK 0xe000u
#define UNDU_ATTRIBUTE_KIND_HEIGHT_TABLE 0x4000u
#define UNDU_ATTRIBUTE_HEIGHT_SLOT_MASK 0x1f00u
#define CHR_STATUS_ELEVATOR 0x20 /* Chr.setElevatorMode(1): the ground query reads the table */
/* main/game.h, which declares what the stand-ins above replace: */
#define PLAYER_LOCK 0x8000u      /* GAME_LOOP_FLAG_PLAYER_LOCK: the pad is ignored */
#define FIELD_MODE_CF_MAIN 2     /* GAME_MODE_CF_MAIN: the field mode */
#define FIELD_STEP_JUMP 2.0f     /* main/game.c */
#define RIDE_FRAMES 40           /* logic frames of a ride */
#define RIDE_SETTLED 4           /* logic frames the checks leave out at a ride's start */
#define RIDE_HELD_LATE 6         /* the logic frame of a ride whose hold comes after the move */
#define RIDE_RELEASED 30         /* the logic frame in which a ride that ends early ends */
#define RIDE_PLACED_BELOW 0.025f /* how far below the floor a ride's script puts her (cf1710's) */
#define RIDE_MAX_PIECES 8
#define TURN_TARGET 1.5f        /* the way the stick last pointed the player, in radians */
#define TURN_HELD 2             /* the logic frame of a turn whose hold comes after the move */
#define TURN_LIFT_STEP 0.065f   /* how far the lift moves her floor in a logic frame */
#define TURN_PLACED_HEIGHT 0.5f /* where a script puts her above the floor */
#define TURN_PLACED_HIGH 3.0f   /* and high above it: she is in the air for many logic frames */
#define TURN_PLACED_BESIDE 0.1f /* how far beside where she stands a script puts her */
#define TURN_NEW_HEADING 0.3f   /* how far from TURN_TARGET a script turns her heading */
#define TURN_WRITTEN 0.2f       /* the turn that a script writes */
#define TURN_THROWN -0.1f       /* the fall speed that a script writes */
#define TURN_RAISED 0.2f        /* how far up or down something moves her from where she is */
#define TURN_FALL_ADDED 0.1f    /* by how much something changes her fall speed */
#define UNEVEN_PIECES 4
#define UNEVEN_SETS 3

/* Pieces of uneven length, as the display rate's pacing can give them: the hold's logic frame
 * with its pieces about even, with nearly all of it in the first piece, and in the last. */
static const float uneven_pieces[UNEVEN_SETS][UNEVEN_PIECES] = {
    {0.05f, 0.30f, 0.35f, 0.30f}, {0.9f, 0.04f, 0.03f, 0.03f}, {0.02f, 0.03f, 0.05f, 0.9f}};

/* The floor of the height-table kind with the largest area in the walk mesh that the player's
 * ground query reads: the lift's platform. */
typedef struct LiftFloor {
    int slot;
    float area;
    float x;
    float z;
} LiftFloor;

static void lift_floor_visit(void *user, const UnduDebugTriangle *triangle) {
    LiftFloor *floor = user;
    const unsigned int attribute = (unsigned int)triangle->attribute;
    const float *a = triangle->corner[0];
    const float *b = triangle->corner[1];
    const float *c = triangle->corner[2];
    float area;

    if ((attribute & UNDU_ATTRIBUTE_KIND_MASK) != UNDU_ATTRIBUTE_KIND_HEIGHT_TABLE)
        return;
    area = 0.5f * fabsf((b[0] - a[0]) * (c[2] - a[2]) - (c[0] - a[0]) * (b[2] - a[2]));
    if (area <= floor->area)
        return;
    floor->area = area;
    floor->slot = (int)((attribute & UNDU_ATTRIBUTE_HEIGHT_SLOT_MASK) >> 8);
    floor->x = (a[0] + b[0] + c[0]) / 3.0f;
    floor->z = (a[2] + b[2] + c[2]) / 3.0f;
}

/* What a ride shows: the player's logical height when each logic frame starts, and the height
 * that each picture shows, which the field camera follows too. */
typedef struct LiftRide {
    float start[RIDE_FRAMES];
    float shown[RIDE_FRAMES][RIDE_MAX_PIECES];
    int camera_off;
    int light_pieces;
    int shadow_pieces;
} LiftRide;

/*
 * Rides the lift for RIDE_FRAMES logic frames, each in `pieces` pieces, with the field loop's
 * order (x1_Game, x1_GameModeCfMain, GameCfPiece): on the piece that starts a logic frame the step
 * records end and begin, the player's move runs, then the scripts, the field camera and the lift's
 * task, which writes its new height into the floor height table, and the records are shown; on
 * every other piece the player's piece and the records' piece run.
 *
 * held_from < 0: the script holds the player before the ride, and the lift moves from logic frame
 * 0 on. held_from >= 0: the player stands on the lift with control until logic frame held_from,
 * in which the script holds her after her move and the lift writes its first new floor; with
 * `placed` the script also puts her RIDE_PLACED_BELOW under the floor as the move found it. The
 * rides' scripts in the game hold her after her move too (Runtime.setPlayerControl(false)) and put
 * her on the platform, in a logic frame in which the lift writes a new floor.
 *
 * `frames`: the lift writes its last new floor in logic frame `frames` - 1, and the script gives
 * the control back in that logic frame, after her move.
 */
static void lift_ride(const LiftFloor *floor, float bottom, float step, int pieces, int held_from, int placed,
                      int frames, LiftRide *ride) {
    const float dt = 1.0f / (float)pieces;
    const int moving_from = held_from < 0 ? 0 : held_from;
    float *height = &x1_GameLoopState.attribute_heights[floor->slot];
    int frame;
    int piece;
    int i;

    memset(ride, 0, sizeof(*ride));
    *height = bottom;
    x1_UnduParamInit(&player->ground_query);
    player->status_flags = 0x1910 | CHR_STATUS_ELEVATOR;
    player->position.x = floor->x;
    player->position.y = bottom;
    player->position.z = floor->z;
    player->velocity.x = player->velocity.y = player->velocity.z = 0.0f;
    /* Held as the ride's script holds it (Runtime.setPlayerControl(false)), in the field mode. */
    if (held_from < 0)
        x1_GameLoopState.flags |= PLAYER_LOCK;
    else
        x1_GameLoopState.flags &= ~PLAYER_LOCK;
    x1_GameLoopState.kind = FIELD_MODE_CF_MAIN;
    /* Standing on the lift at the bottom, at the original rate. */
    x1_Step.dt = 1.0f;
    x1_Step.tick = 1;
    for (i = 0; i < 4; i++) {
        x1_FieldStepTick();
        x1_GameCfPlayerPieceStop();
        x1_ActStepBeginAll(FIELD_STEP_JUMP);
        x1_GameCfPlayerMove();
        x1_FieldStepShow();
    }
    for (frame = 0; frame < RIDE_FRAMES; frame++) {
        for (piece = 0; piece < pieces; piece++) {
            x1_Step.dt = dt;
            x1_Step.tick = piece == 0;
            if (piece == 0) {
                Vector4 camera;

                x1_FieldStepTick();
                x1_GameCfPlayerPieceStop();
                x1_StepPhase = 0.0f;
                ride->start[frame] = player->position.y;
                x1_ActStepBeginAll(FIELD_STEP_JUMP);
                x1_GameCfPlayerMove();
                if (frame == held_from) {
                    x1_GameLoopState.flags |= PLAYER_LOCK;
                    if (placed)
                        player->position.y = *height - RIDE_PLACED_BELOW;
                }
                /* The field camera reads the player here, before the lift moves. */
                x1_ActStepShownPosition(player, &camera);
                if (frame >= moving_from && frame < frames)
                    *height += step;
                if (frame == frames - 1)
                    x1_GameLoopState.flags &= ~PLAYER_LOCK;
                x1_FieldStepShow();
                if (fabsf(camera.y - player->position.y) > 1e-5f)
                    ride->camera_off++;
            } else {
                const int lights = light_calls;
                const int shadows = shadow_calls;

                x1_GameCfPlayerPiece();
                x1_FieldStepPiece();
                ride->light_pieces += light_calls != lights;
                ride->shadow_pieces += shadow_calls != shadows;
            }
            ride->shown[frame][piece] = player->position.y;
            x1_StepPhase += dt;
        }
    }
    x1_FieldStepTick();
    x1_GameCfPlayerPieceStop();
    x1_Step.dt = 1.0f;
    x1_Step.tick = 1;
    x1_GameLoopState.kind = 0;
    x1_GameLoopState.flags &= ~PLAYER_LOCK;
}

/* The largest difference between two moves of the pictures within one logic frame, from logic
 * frame `first` to the one before `end`. */
static float lift_uneven(const LiftRide *ride, int pieces, int first, int end) {
    float worst = 0.0f;
    int frame;
    int piece;

    for (frame = first; frame < end; frame++) {
        const float move = ride->shown[frame][0] - ride->shown[frame - 1][pieces - 1];

        for (piece = 1; piece < pieces; piece++) {
            const float next = ride->shown[frame][piece] - ride->shown[frame][piece - 1];

            worst = fabsf(next - move) > worst ? fabsf(next - move) : worst;
        }
    }
    return worst;
}

/* The largest difference of the logical height at the start of a logic frame from the original
 * rate's. */
static float lift_apart(const LiftRide *ride, const LiftRide *original) {
    float worst = 0.0f;
    int frame;

    for (frame = 0; frame < RIDE_FRAMES; frame++) {
        const float apart = fabsf(ride->start[frame] - original->start[frame]);

        worst = apart > worst ? apart : worst;
    }
    return worst;
}

/* The player's turn, logical height and fall speed when each logic frame starts. */
typedef struct HeldTurn {
    float rotation[RIDE_FRAMES];
    float height[RIDE_FRAMES];
    float fall[RIDE_FRAMES];
} HeldTurn;

/* How often a script wrote her turn back through degrees, and how often that gave another value
 * than the one read. */
static int turns_back;
static int written_back;

/* What happens after the player's move in the logic frame in which a script holds her. */
enum {
    HELD_ONLY,              /* the script holds her, as the start of a talk does */
    HELD_MAP_COLOUR,        /* and the map's colour changes, which shares its record with the table */
    HELD_PLACED_BESIDE,     /* and the script puts her beside where she stands (Chr.setPos) */
    HELD_PLACED_HEADING,    /* beside where she stands, with a new heading */
    HELD_PLACED_ABOVE,      /* at TURN_PLACED_HEIGHT above the floor while she falls */
    HELD_PLACED_HIGH,       /* at TURN_PLACED_HIGH while she falls: in the air for many logic frames */
    HELD_PLACED_AIR,        /* beside her place while she falls: her height is left alone */
    HELD_PLACED_TURNED,     /* beside her place at TURN_PLACED_HEIGHT, with her turn written too */
    HELD_PLACED_RESTING,    /* at TURN_PLACED_HEIGHT while she stands and does not turn */
    HELD_PLACED_LANDED,     /* beside her place on the floor while she falls, with her fall speed cleared */
    HELD_PLACED_THROWN,     /* at TURN_PLACED_HEIGHT while she stands, with a fall speed written */
    HELD_PLACED_TURN_BACK,  /* beside her place, with her turn read and written back (Chr.getRotate, Chr.setRotate) */
    HELD_PLACED_LIFT,       /* beside her place while the lift writes a new floor in every logic frame */
    HELD_PLACED_NEW_TURN,   /* beside her place, with a new heading and her turn written */
    HELD_EXACT,             /* the events up to here end every logic frame as the original rate does */
    HELD_LIFT = HELD_EXACT, /* the lift writes a new floor for her, then in every logic frame */
    HELD_HEADING,           /* the script gives her a new heading and leaves her where she is */
    HELD_TURN_WRITTEN,      /* the script writes her turn and leaves her where she is */
    HELD_RAISED,            /* something moves her up by some way while she falls */
    HELD_LOWERED,           /* or down */
    HELD_RAISED_BESIDE,     /* or up and sideways */
    HELD_PLACED_TURNED_BY,  /* the script puts her beside her place, and her turn changes by some way */
    HELD_PLACED_FALL_ADDED, /* and the same placement, with her fall speed changed by some way */
    HELD_EVENTS
};

static const char *const held_events[HELD_EVENTS] = {"held",
                                                     "held as the map's colour changes",
                                                     "held and put beside her place",
                                                     "held and put beside her place with a new heading",
                                                     "held and put at 0.5 above the floor",
                                                     "held and put at 3.0 above the floor",
                                                     "held and put beside her place in the air",
                                                     "held, put elsewhere and turned",
                                                     "held and put at 0.5 above the floor at rest",
                                                     "held and put on the floor with her fall speed cleared",
                                                     "held and put at 0.5 above the floor at rest with a fall speed",
                                                     "held and put beside her place with her turn written back",
                                                     "held as the lift moves and put beside her place",
                                                     "held, put beside her place with a new heading and turned",
                                                     "held as the lift moves",
                                                     "held with a new heading",
                                                     "held with her turn written",
                                                     "held and moved up by some way",
                                                     "held and moved down by some way",
                                                     "held and moved beside and up by some way",
                                                     "held, put beside her place and turned by some way",
                                                     "held, put beside her place, fall speed changed by some way"};

/* Whether the event's run starts with her standing on the floor, and without a turn to make. */
static int held_stands(int event) {
    return event == HELD_PLACED_BESIDE || event == HELD_PLACED_HEADING || event == HELD_HEADING ||
           event == HELD_PLACED_RESTING || event == HELD_PLACED_THROWN;
}

/*
 * The player is `above` the lift's floor, turned away from TURN_TARGET, with control and nothing
 * on the stick: she turns, and falls unless she stands, for RIDE_FRAMES logic frames, each in
 * `pieces` pieces (0 and below: the uneven pieces of set -pieces), in the field loop's order as in
 * lift_ride. In logic frame TURN_HELD a script holds her after her move, as the start of a talk
 * does (x1_checkTalkPoint runs after the player's move in main/game.c, and the talk sets the lock:
 * main/script.c), and `event` happens. `elevator`: her floor comes from the floor height table
 * (Chr.setElevatorMode(1), which about 35 scenes set for their whole stay).
 */
static void held_turn(const LiftFloor *floor, float above, int pieces, int elevator, int event, HeldTurn *turn) {
    const int count = pieces > 0 ? pieces : UNEVEN_PIECES;
    float *height = &x1_GameLoopState.attribute_heights[floor->slot];
    int frame;
    int piece;

    memset(turn, 0, sizeof(*turn));
    *height = 0.0f;
    x1_GameLoopState.map_color.x = 0.5f;
    x1_UnduParamInit(&player->ground_query);
    player->status_flags = 0x1910 | (elevator ? CHR_STATUS_ELEVATOR : 0);
    player->position.x = floor->x;
    player->position.y = above;
    player->position.z = floor->z;
    player->velocity.x = player->velocity.y = player->velocity.z = 0.0f;
    player->rotation.y = event == HELD_PLACED_RESTING || event == HELD_PLACED_THROWN ? TURN_TARGET : 0.0f;
    player->target_angle = TURN_TARGET;
    x1_GameLoopState.flags &= ~PLAYER_LOCK;
    x1_GameLoopState.kind = FIELD_MODE_CF_MAIN;
    for (frame = 0; frame < RIDE_FRAMES; frame++) {
        for (piece = 0; piece < count; piece++) {
            x1_Step.dt = pieces > 0 ? 1.0f / (float)pieces : uneven_pieces[-pieces][piece];
            x1_Step.tick = piece == 0;
            if (piece == 0) {
                x1_FieldStepTick();
                x1_GameCfPlayerPieceStop();
                x1_StepPhase = 0.0f;
                turn->rotation[frame] = player->rotation.y;
                turn->height[frame] = player->position.y;
                turn->fall[frame] = player->velocity.y;
                x1_ActStepBeginAll(FIELD_STEP_JUMP);
                x1_GameCfPlayerMove();
                if (frame == TURN_HELD) {
                    x1_GameLoopState.flags |= PLAYER_LOCK;
                    if (event == HELD_MAP_COLOUR)
                        x1_GameLoopState.map_color.x += 0.25f;
                    if (event == HELD_PLACED_BESIDE || event == HELD_PLACED_HEADING || event == HELD_PLACED_AIR ||
                        event == HELD_PLACED_TURNED || event == HELD_PLACED_LANDED)
                        player->position.x = floor->x + TURN_PLACED_BESIDE;
                    if (event == HELD_PLACED_ABOVE || event == HELD_PLACED_TURNED || event == HELD_PLACED_RESTING ||
                        event == HELD_PLACED_THROWN)
                        player->position.y = TURN_PLACED_HEIGHT;
                    if (event == HELD_PLACED_LANDED) {
                        player->position.y = 0.0f;
                        player->velocity.y = 0.0f;
                    }
                    if (event == HELD_PLACED_THROWN)
                        player->velocity.y = TURN_THROWN;
                    if (event == HELD_RAISED || event == HELD_RAISED_BESIDE)
                        player->position.y += TURN_RAISED;
                    if (event == HELD_LOWERED)
                        player->position.y -= TURN_RAISED;
                    if (event == HELD_RAISED_BESIDE)
                        player->position.x += TURN_PLACED_BESIDE;
                    if (event == HELD_PLACED_TURNED_BY || event == HELD_PLACED_FALL_ADDED ||
                        event == HELD_PLACED_TURN_BACK || event == HELD_PLACED_LIFT || event == HELD_PLACED_NEW_TURN)
                        player->position.x = floor->x + TURN_PLACED_BESIDE;
                    if (event == HELD_PLACED_TURN_BACK) {
                        /* Chr.getRotate and Chr.setRotate (main/chr.c): through the script object's degrees. */
                        volatile float degrees = player->rotation.y / 3.1415927f * 180.0f;
                        const float turned = player->rotation.y;

                        player->rotation.y = degrees / 180.0f * 3.1415927f;
                        turns_back += 1;
                        written_back += player->rotation.y != turned;
                    }
                    if (event == HELD_PLACED_TURNED_BY)
                        player->rotation.y += TURN_WRITTEN;
                    if (event == HELD_PLACED_FALL_ADDED)
                        player->velocity.y += TURN_FALL_ADDED;
                    if (event == HELD_PLACED_HIGH)
                        player->position.y = TURN_PLACED_HIGH;
                    if (event == HELD_PLACED_HEADING || event == HELD_HEADING || event == HELD_PLACED_NEW_TURN)
                        player->target_angle = TURN_TARGET + TURN_NEW_HEADING;
                    if (event == HELD_PLACED_TURNED || event == HELD_TURN_WRITTEN || event == HELD_PLACED_NEW_TURN)
                        player->rotation.y = TURN_WRITTEN;
                }
                if ((event == HELD_LIFT || event == HELD_PLACED_LIFT) && frame >= TURN_HELD)
                    *height += TURN_LIFT_STEP;
                x1_FieldStepShow();
            } else {
                x1_GameCfPlayerPiece();
                x1_FieldStepPiece();
            }
            x1_StepPhase += x1_Step.dt;
        }
    }
    x1_FieldStepTick();
    x1_GameCfPlayerPieceStop();
    x1_Step.dt = 1.0f;
    x1_Step.tick = 1;
    x1_GameLoopState.kind = 0;
    x1_GameLoopState.flags &= ~PLAYER_LOCK;
    x1_GameLoopState.map_color.x = 0.5f;
    *height = 0.0f;
}

/*
 * A hold after the move, in and outside elevator mode, while she turns and falls. The remaining
 * pieces of that logic frame take her steps without the stick, and the logic frames after it take
 * her whole steps: her turn and height when each logic frame starts are the original rate's, also
 * when the map's colour changes, which shares its record with the floor height table. A script
 * that also puts her elsewhere leaves her there for the rest of the logic frame, as the original
 * does, with the rest of the turn and of the fall that the original's whole step had made before
 * the script: on the ground or in the air, for a short or a long fall, with her height, her
 * heading, her turn or her fall speed written or left alone, and while the lift moves her floor.
 * A script that reads her turn and writes it back leaves it as her step's: the value comes back
 * from the script object's degrees with other last bits, and the rest of the turn is still added.
 *
 * Her fall speed at the logic frames' starts is compared too.
 *
 * Eight events are printed and not checked. In three the remaining pieces of the logic frame run
 * as they did before the held player's whole steps, against what the script or the lift changed
 * after the move: the lift writing a new floor under her without a placement (she meets it a
 * logic frame early), a new heading alone (she turns towards it a logic frame early), and her turn
 * written alone (she turns on from it). In the other five a value is changed by some amount
 * where the checked events set it: her height while she falls (up, down, up and sideways), and
 * with a placement her turn or her fall speed. A changed value cannot be told from one that a
 * script has set, so it stays, and the rest of that logic frame's fall, turn or gain in speed is
 * missing from it, where the steps on the remaining pieces made it before.
 */
static void test_held_turn(const LiftFloor *floor) {
    /* She lands within a logic frame, not at its end, or is still in the air long after the hold. */
    static const float aboves[] = {0.31f, 0.27f, 1.5f};
    static const int rates[] = {4, 8, 0, -1, -2}; /* 120 and 240 pictures a second, the uneven sets */
    static HeldTurn original;
    static HeldTurn turn;
    int event;
    int a;
    int e;
    int r;
    int frame;

    turns_back = 0;
    written_back = 0;
    for (event = 0; event < HELD_EVENTS; event++) {
        for (a = 0; a < (int)(sizeof(aboves) / sizeof(aboves[0])); a++) {
            const float above = held_stands(event) ? 0.0f : aboves[a];

            if (held_stands(event) && a > 0)
                break;
            for (e = 0; e < 2; e++) {
                held_turn(floor, above, 1, e, event, &original);
                /* The hold comes while she still turns, and falls unless she stands. */
                if (event != HELD_PLACED_RESTING && event != HELD_PLACED_THROWN)
                    CHECK(original.rotation[TURN_HELD] > 0.1f && original.rotation[TURN_HELD] < TURN_TARGET - 0.5f);
                if (above > 0.0f)
                    CHECK(original.height[TURN_HELD] > 0.05f);
                else
                    CHECK_NEAR(original.height[TURN_HELD], 0.0, 1e-5);
                for (r = 0; r < (int)(sizeof(rates) / sizeof(rates[0])); r++) {
                    float turned = 0.0f;
                    float fell = 0.0f;
                    float sped = 0.0f;
                    char pieces[16];

                    held_turn(floor, above, rates[r], e, event, &turn);
                    for (frame = 0; frame < RIDE_FRAMES; frame++) {
                        const float rotation = fabsf(turn.rotation[frame] - original.rotation[frame]);
                        const float height = fabsf(turn.height[frame] - original.height[frame]);
                        const float fall = fabsf(turn.fall[frame] - original.fall[frame]);

                        turned = rotation > turned ? rotation : turned;
                        fell = height > fell ? height : fell;
                        sped = fall > sped ? fall : sped;
                    }
                    if (rates[r] > 0)
                        snprintf(pieces, sizeof(pieces), "%d pieces", rates[r]);
                    else
                        snprintf(pieces, sizeof(pieces), "uneven pieces %d", -rates[r]);
                    printf("%s after the move while turning from %.4f at %.4f, %s, %s: the logic frames' starts "
                           "differ from the original rate's by up to %.5f in the turn, %.5f in height and %.5f in fall "
                           "speed%s\n",
                           held_events[event], original.rotation[TURN_HELD], original.height[TURN_HELD],
                           e ? "in elevator mode" : "outside elevator mode", pieces, turned, fell, sped,
                           event < HELD_EXACT ? "" : " (not checked)");
                    if (event < HELD_EXACT) {
                        CHECK_NEAR(turned, 0.0, 1e-5);
                        CHECK_NEAR(fell, 0.0, 1e-5);
                        CHECK_NEAR(sped, 0.0, 1e-5);
                    }
                }
            }
        }
    }
    /* The case is only met when the way through degrees does change the value. */
    printf("her turn written back through degrees came back changed in %d of %d runs\n", written_back, turns_back);
    CHECK(turns_back > 0 && written_back == turns_back);
}

#define RELEASE_FRAMES 4 /* logic frames of a release */
#define RELEASE_FRAME 1  /* the logic frame in which the script gives the control back */

/*
 * The script gives the control back after the player's move (Runtime.setPlayerControl(true)) while
 * the stick is pushed: `way` gets how far she is from where she stood when each logic frame
 * starts. The original moves her from the next logic frame on.
 */
static void held_release(const LiftFloor *floor, int pieces, float way[RELEASE_FRAMES]) {
    float *height = &x1_GameLoopState.attribute_heights[floor->slot];
    int frame;
    int piece;

    *height = 0.0f;
    x1_UnduParamInit(&player->ground_query);
    player->status_flags = 0x1910 | CHR_STATUS_ELEVATOR;
    player->position.x = floor->x;
    player->position.y = 0.0f;
    player->position.z = floor->z;
    player->velocity.x = player->velocity.y = player->velocity.z = 0.0f;
    x1_GameLoopState.flags |= PLAYER_LOCK;
    x1_GameLoopState.kind = FIELD_MODE_CF_MAIN;
    stick(0, -32767);
    for (frame = 0; frame < RELEASE_FRAMES; frame++) {
        for (piece = 0; piece < pieces; piece++) {
            x1_Step.dt = 1.0f / (float)pieces;
            x1_Step.tick = piece == 0;
            if (piece == 0) {
                pad_frame();
                x1_FieldStepTick();
                x1_GameCfPlayerPieceStop();
                x1_StepPhase = 0.0f;
                way[frame] = hypotf(player->position.x - floor->x, player->position.z - floor->z);
                x1_ActStepBeginAll(FIELD_STEP_JUMP);
                x1_GameCfPlayerMove();
                if (frame == RELEASE_FRAME)
                    x1_GameLoopState.flags &= ~PLAYER_LOCK;
                x1_FieldStepShow();
            } else {
                x1_GameCfPlayerPiece();
                x1_FieldStepPiece();
            }
            x1_StepPhase += x1_Step.dt;
        }
    }
    stick(0, 0);
    pad_frame();
    x1_FieldStepTick();
    x1_GameCfPlayerPieceStop();
    x1_Step.dt = 1.0f;
    x1_Step.tick = 1;
    x1_GameLoopState.kind = 0;
    x1_GameLoopState.flags &= ~PLAYER_LOCK;
}

/* The control given back after the move: the stick moves her from the next logic frame on, as at
 * the original rate, and not on the remaining pieces of that logic frame. */
static void test_held_release(const LiftFloor *floor) {
    static const int rates[] = {4, 8};
    float original[RELEASE_FRAMES];
    float way[RELEASE_FRAMES];
    int r;

    held_release(floor, 1, original);
    CHECK_NEAR(original[RELEASE_FRAME + 1], 0.0, 1e-6);
    CHECK(original[RELEASE_FRAME + 2] > 0.05f);
    for (r = 0; r < (int)(sizeof(rates) / sizeof(rates[0])); r++) {
        held_release(floor, rates[r], way);
        printf("control given back after the move with the stick pushed, %d pieces: she has walked %.4f at the "
               "next logic frame's start and %.4f at the one after (the original rate: %.4f and %.4f)\n",
               rates[r], way[RELEASE_FRAME + 1], way[RELEASE_FRAME + 2], original[RELEASE_FRAME + 1],
               original[RELEASE_FRAME + 2]);
        CHECK_NEAR(way[RELEASE_FRAME + 1], original[RELEASE_FRAME + 1], 1e-5);
        CHECK_NEAR(way[RELEASE_FRAME + 2], original[RELEASE_FRAME + 2], 2e-4);
    }
}

static void test_held_player_on_lift(void) {
    static const float steps[] = {0.065f, 0.025f, -0.065f}; /* ST1820 and ST1710's lift speeds */
    static const int rates[] = {4, 8};                      /* 120 and 240 pictures a second */
    /* The hold before the ride; after the move with the player put on the lift; after the move;
     * and before a ride that ends early. */
    static const int holds[] = {-1, RIDE_HELD_LATE, RIDE_HELD_LATE, -1};
    static const int placements[] = {0, 1, 0, 0};
    static const int lengths[] = {RIDE_FRAMES, RIDE_FRAMES, RIDE_FRAMES, RIDE_RELEASED};
    static const char *const hows[] = {"held before the ride", "held after the move and put on the lift",
                                       "held after the move", "held before a ride that ends early"};
    static LiftRide original;
    static LiftRide ride;
    LiftFloor floor;
    const LayoutHeader *mesh;
    unsigned char *block;
    int slot = -1;
    int i;
    int s;
    int h;
    int r;

    x1_GameResourceInit(0, AREA);
    memset(&x1_GameLoopState, 0, sizeof(x1_GameLoopState));
    x1_SaveData[0x100a4] = PLAYER_CHARACTER;
    x1_SaveData[0x100a5] = 0;
    x1_ACT_init();
    x1_GameCfPlayerMoveInit();
    player = x1_ACT_create(0, PLAYER_ID);
    x1_GameLoopState.controlled_actor = player;
    x1_ACT_initMotion(player);
    x1_Player_System_Init(player);
    x1_GameResourceLoad(LIFT_SCENE);
    wait_reads();
    block = x1_GameCfPlayerBlock();
    CHECK(block != 0);
    for (i = 0; i < GAME_RESOURCE_COUNT; i++)
        if (x1_GameResource[i].state == RES_TYPE_MAP)
            slot = i;
    CHECK(slot >= 0);
    if (block == 0 || slot < 0)
        return;
    attach_player_block();
    x1_GameLoopState.flags &= ~PLAYER_LOCK;
    x1_MapChangeResource(slot, 0);
    x1_tsk.state = 0;
    x1_sRender.final_packet_callback[3] = 0;

    memset(&floor, 0, sizeof(floor));
    floor.slot = -1;
    mesh = x1_UnduDataGetHeader(0, UNDU_HEADER_DIRECT);
    CHECK(mesh != 0);
    if (mesh != 0)
        x1_UnduDebugMesh(mesh, lift_floor_visit, &floor);
    printf("scene cf1820: map handle %d in slot %d, lift floor at (%.3f, %.3f), %.3f square units, height table "
           "entry %d\n",
           x1_GameResource[slot].handle, slot, floor.x, floor.z, floor.area, floor.slot);
    CHECK(floor.slot > 0 && floor.slot < GAME_ATTRIBUTE_HEIGHT_COUNT);
    if (floor.slot <= 0 || floor.slot >= GAME_ATTRIBUTE_HEIGHT_COUNT)
        return;

    for (s = 0; s < (int)(sizeof(steps) / sizeof(steps[0])); s++) {
        const float bottom = steps[s] > 0.0f ? 0.0f : 2.6f;

        for (h = 0; h < (int)(sizeof(holds) / sizeof(holds[0])); h++) {
            const int held_from = holds[h];
            const int placed = placements[h];
            const int frames = lengths[h];
            const int moving_from = held_from < 0 ? 0 : held_from;
            /* The logic frame in which the script holds her after the move runs its remaining
             * pieces as before; with her put on the lift she stays there, as in the original. */
            const int even_from = held_from < 0 ? RIDE_SETTLED : held_from + 1;
            const int exact = held_from < 0 || placed;
            const int shown = frames < RIDE_FRAMES ? frames : held_from < 0 ? 11 : held_from;

            /* At the original rate every piece is a logic frame: the player's whole step, as the
             * original takes it, from a floor that moved by a whole step. */
            lift_ride(&floor, bottom, steps[s], 1, held_from, placed, frames, &original);
            printf("%s, %+.3f a logic frame, 30 a second: from %.4f to %.4f, logic frames %d to %d move %.4f %.4f "
                   "%.4f\n",
                   hows[h], steps[s], original.start[0], original.start[RIDE_FRAMES - 1], shown, shown + 3,
                   original.start[shown + 1] - original.start[shown],
                   original.start[shown + 2] - original.start[shown + 1],
                   original.start[shown + 3] - original.start[shown + 2]);
            CHECK(fabsf(original.start[RIDE_FRAMES - 1] - original.start[0]) >
                  fabsf(steps[s]) * (frames - moving_from - 4));
            for (r = 0; r < (int)(sizeof(rates) / sizeof(rates[0])); r++) {
                const int pieces = rates[r];
                float uneven;
                float apart;

                lift_ride(&floor, bottom, steps[s], pieces, held_from, placed, frames, &ride);
                uneven = lift_uneven(&ride, pieces, even_from, frames);
                apart = lift_apart(&ride, &original);
                printf("%s, %+.3f a logic frame, %d pieces: logic frame %d shows", hows[h], steps[s], pieces, shown);
                for (i = 0; i < pieces; i++)
                    printf(" %+.4f", ride.shown[shown][i] -
                                         (i == 0 ? ride.shown[shown - 1][pieces - 1] : ride.shown[shown][i - 1]));
                printf("; moves within a held logic frame differ by up to %.5f, the logic frames' starts by up to "
                       "%.5f from the original rate's%s\n",
                       uneven, apart, exact ? "" : " (not checked)");
                /* Every picture of a held logic frame moves the player by the same part of its
                 * step, and the camera with it: no picture jumps to the lift's new floor, none
                 * falls in a burst. */
                CHECK_NEAR(uneven, 0.0, 1e-4);
                CHECK_INT(ride.camera_off, 0);
                /* The logic sees the original's heights. Held after the move without being put
                 * elsewhere, she meets the lift's first new floor on the remaining pieces of that
                 * logic frame, a logic frame early: printed above. */
                if (exact)
                    CHECK_NEAR(apart, 0.0, 1e-5);
                /* The pieces still show every actor's light blend (main/game_id_light_set.c) and
                 * turn the shadow, as the player's own steps on them do. */
                CHECK_INT(ride.light_pieces, RIDE_FRAMES * (pieces - 1));
                CHECK_INT(ride.shadow_pieces, RIDE_FRAMES * (pieces - 1));
            }
        }
    }
    test_held_turn(&floor);
    test_held_release(&floor);

    x1_ACT_init();
    x1_GameLoopState.controlled_actor = 0;
    x1_UnduInit(0);
}

void x1_ControlEntry(void *argument) {
    (void)argument;
    x1_overlay_load(1);
    test_player();
    test_held_player_on_lift();
    x1_GameResourceInit(0, AREA);
    x1_resource_mem_close();
    zrt_coop_request_exit(0);
}

int main(void) {
    FILE *probe;
    ZfsSystem *files;
    ZpEvent added;

    zrt_float_mode_enter();
    probe = fopen(PACK_PATH, "rb");
    if (!probe) {
        printf("skipped: %s does not exist\n", PACK_PATH);
        return 77;
    }
    fclose(probe);
    if (zmem_reserve(ZMEM_DEFAULT_RANGE) != 0) {
        printf("cannot reserve the game memory\n");
        return 1;
    }
    files = zfs_create(2);
    if (!files || zfs_mount_pack(files, PACK_PATH, 0, 0) != 0) {
        printf("cannot mount %s\n", PACK_PATH);
        return 1;
    }
    zi_init();
    memset(&added, 0, sizeof(added));
    added.type = ZP_EVENT_GAMEPAD_ADDED;
    added.a = GAMEPAD_ID;
    zi_handle_event(&added);

    x1_files_set_system(files);
    x1_overlay_init();
    x1_xglCdInitial();
    x1_xglThreadInitial();
    x1_xglThreadRotate();

    printf("%d checks, %d failures, %u limit events\n", checks, failures, x1_resource_limit_count());
    return failures ? 1 : 0;
}
