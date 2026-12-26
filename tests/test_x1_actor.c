/* The actor table, the motion step and the model draw of main/act_1.c and main/act_2.c
 * against the converted pack, with the real resource system, motion packs and skeleton code.
 *
 * The test creates the actor of a real character the way the game's creation code does:
 * ACT_create, ACT_initMotion, ACT_loadMotion and ACT_loadResource for character 2
 * (data\char\pc\kosmos.lex, .xtx and .jnt, and the motion pack data\motion\kosmos_cf.fpk).
 * ACT_loadResource also creates the actor of her face and hangs it on her head joint.
 *
 * The expected behaviour comes from documentation/libraries/actors.md and animation.md:
 *   - the table has 64 entries, an entry is free when its id is 0, slot -1 takes the first
 *     free entry and slot -2 the last
 *   - ANM_update adds the speed to the frame once per motion step. A looping clock that
 *     runs past its forward limit jumps back and sets the restart flags 0x1010. A clock
 *     that does not loop stays on the last frame and sets the finished flag 0x1000
 *   - a motion started with the blend flag 0x1 waits (0x2) until the frame passes the
 *     blend end, which is the start plus the blend duration of 8 frames
 *   - ACT_setMotion sets flag 0x10000 and the next motion step swaps the two matrix buffers
 *   - the model draw hands the model file, its texture set and the place made of the
 *     actor's first joint matrix to the model library, once per actor and frame
 * The model library is not linked: weak stand-ins record what the draw gives it.
 * Exit code 77 means that the pack is not there and the test was skipped. */
#include "main/game_loop_state.h"
#include "main/act_1.h"
#include "main/act_2.h"
#include "main/anm.h"
#include "main/enemy_1.h"
#include "main/jnt.h"
#include "main/matrix_print.h"
#include "main/mdl.h"
#include "main/nml_model_set.h"
#include "main/rsrc.h"
#include "main/xgl_cd.h"
#include "main/xgl_studio.h"
#include "main/xgl_thread.h"
#include "act_1.h"
#include "act_2.h"
#include "mdl.h"
#include "res_get_path.h"
#include "x1_files.h"
#include "x1_resource.h"
#include "zohar/zfs.h"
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
#define KOSMOS_ID 2
#define FRAMES 60
#define FRAME_TIME (1.0f / 30.0f)

void x1_overlay_init(void);

/* ---- Checks ---- */
static int failures;
static int checks;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            if (failures < 40)                                                                                         \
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
            if (failures < 40)                                                                                         \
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
            if (failures < 40)                                                                                         \
                printf("FAILED line %d: %s is %.7g, expected %.7g\n", __LINE__, #actual, actual_value,                 \
                       expected_value);                                                                                \
        }                                                                                                              \
    } while (0)

/* ---- Stand-ins for game symbols of files that this test does not link ---- */
#define STAND_IN __attribute__((weak))

STAND_IN GameLoopState x1_GameLoopState;
STAND_IN EnemyWorkEntry x1_enepc[ENEMY_COUNT];

STAND_IN DoublewordVector4 x1_EnemyTarget;
STAND_IN int x1_Get_EffectCode(int attr) {
    (void)attr;
    return 0;
}

/* The studio: one light and one camera at the origin. The real studio is not linked because
 * it brings the renderer and with it the model library. */
void x1_xglLightInit(StudioLight *light);
static StudioLight studio_light;
static StudioCamera studio_camera;
static int camera_flushes;
STAND_IN void x1_xglStudioFlushActiveCamera(void) {
    camera_flushes++;
}
STAND_IN StudioLight *x1_xglStudioGetLight2(void) {
    return &studio_light;
}
STAND_IN StudioCamera *x1_xglStudioSelectGetActiveCamera(int studio_index) {
    (void)studio_index;
    return &studio_camera;
}
STAND_IN StudioCamera *x1_xglStudioGetActiveCamera(void) {
    return &studio_camera;
}
STAND_IN void x1_xglStudioGetCamera(StudioCamera **camera, int camera_index) {
    (void)camera_index;
    *camera = &studio_camera;
}
STAND_IN StudioCamera *x1_xglStudioGetCamera2(int camera_id) {
    (void)camera_id;
    return &studio_camera;
}
/* The system threads of the studio and the renderer are defined below. */

/* The debug text of the actor code. */
STAND_IN void x1_DB_reset(int x, int y) {
    (void)x;
    (void)y;
}
STAND_IN void x1_DB_println(const char *format, ...) {
    (void)format;
}
STAND_IN void x1_DB_params(const char *params) {
    (void)params;
}

/* The resource system names the files below. This test loads a model and a motion pack by
 * number and reaches none of them. */
static int fade_set_calls;
static int map_reset_calls;
static int script_exec_calls;
static char script_loaded[256];
static int sound_effect_sends;
static int font_prints;
static int think_number = -1; /* the think file that the stand-in names, or none */
static char effect_loaded[64];
static int effect_memory_size = -1;
static unsigned int effect_memory_word;
static char preset_loaded[64];

/* Data of other files. The sizes are generous: the files that use them are not run. */
STAND_IN unsigned char x1_SaveData[0x20000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_SoundWork[0x10000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_PadData[0x100] __attribute__((aligned(16)));
STAND_IN unsigned char x1_MapUnit[0x20000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_UnduTest[0x100] __attribute__((aligned(16)));
STAND_IN unsigned char x1_UnduTemp[0x100] __attribute__((aligned(16)));
STAND_IN unsigned char x1_CfCameraDefine[0x4000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_actSequence[0x1000] __attribute__((aligned(16)));
STAND_IN short x1_EfTab_Code[15];
STAND_IN short x1_EfTab_Intr[15];
STAND_IN short x1_EfTab_Loop[15];
STAND_IN int x1_EneTerritoryID;
STAND_IN const char x1_GameEmptyName[8] = "";
STAND_IN const char x1_GameMcTestName[16] = "";
STAND_IN char x1_EWDefaultResourcePath[23] = "data\\scene\\";
STAND_IN void *x1_AdrsEnemyPreset;

/* The map table: one group with the map of the test's scene script, which gets id 0. */
static char map_name[] = "MC_PRO04";
static char *map_names[] = {map_name};
typedef struct TestMapGroup {
    char **names;
    int count;
} TestMapGroup;
STAND_IN TestMapGroup x1_maptbl[20] = {{map_names, 1}};
STAND_IN char *x1_MapGetName(int map_no) {
    return map_no == 0 ? map_name : 0;
}
STAND_IN const char *x1_MAP_getPath(void) {
    return "data\\map\\";
}
STAND_IN int x1_dataThinkNameGet(char *path, int scene_id) {
    (void)scene_id;
    if (think_number < 0) {
        path[0] = 0;
        return 0;
    }
    sprintf(path, "data\\yamamoto\\think\\think%03d.bin", think_number);
    return 1;
}

STAND_IN void x1_MapChangeFadeSet(void) {
    fade_set_calls++;
}
STAND_IN void x1_MapReset(void) {
    map_reset_calls++;
}
STAND_IN int x1_SCRIPT_load2(const char *path) {
    snprintf(script_loaded, sizeof(script_loaded), "%s", path);
    return 0;
}
STAND_IN void *x1_SCRIPT_exec2(void) {
    script_exec_calls++;
    return 0;
}
STAND_IN void x1_SCRIPT_fade(int time) {
    (void)time;
}
STAND_IN void x1_SCRIPT_frameLock2Battle(void) {}
STAND_IN int x1_SCRIPT_getCfTime(void) {
    return 0;
}
STAND_IN int x1_GameDiskChange(int disk) {
    (void)disk;
    return 0;
}
STAND_IN void x1_Intermission(int number) {
    (void)number;
}
STAND_IN void x1_GameMpeg2Play(char *name, int mode) {
    (void)name;
    (void)mode;
}
STAND_IN void x1_Enemy_LoadPreset(void *address, const char *name) {
    (void)address;
    snprintf(preset_loaded, sizeof(preset_loaded), "%s", name);
}
STAND_IN int x1_sefLoadEffectCfName(int cf_id, char *effect_name) {
    (void)cf_id;
    snprintf(effect_loaded, sizeof(effect_loaded), "%s", effect_name);
    return 0;
}
STAND_IN int x1_sefLoadMemoryEffectCfName(void *data, char *effect_name, int size) {
    snprintf(effect_loaded, sizeof(effect_loaded), "%s", effect_name);
    effect_memory_size = size;
    effect_memory_word = 0;
    if (data != 0 && size >= 4)
        memcpy(&effect_memory_word, data, 4);
    return 0;
}
STAND_IN void x1_xglSoundLoadEffect(const char *name, void *address, int bank) {
    (void)name;
    (void)address;
    (void)bank;
}
STAND_IN void x1_xglSoundSendEffect(void *swd, void *sed, int bank) {
    (void)swd;
    (void)sed;
    (void)bank;
    sound_effect_sends++;
}
STAND_IN void x1_xglSoundSendSmd(void *smd) {
    (void)smd;
}
STAND_IN int x1_xglSoundSendSmd2(void *smd, int bank) {
    (void)smd;
    (void)bank;
    return 0;
}
STAND_IN void x1_xglSoundSequenceNormal(int volume) {
    (void)volume;
}
STAND_IN void x1_xglSoundSequenceNormal2(int channel, int volume) {
    (void)channel;
    (void)volume;
}
STAND_IN int x1_xglSoundEffectCheckID(int id) {
    (void)id;
    return 0;
}
STAND_IN void x1_xglSoundEffectStopID(int id) {
    (void)id;
}
STAND_IN int x1_SsdCheckPlayEffectFileID(int file_id) {
    (void)file_id;
    return 0;
}
STAND_IN int x1_SsdGetResultValue(int *value) {
    *value = 0;
    return 0;
}
STAND_IN int x1_SsdGetSeqPlayStatus(int sequence) {
    (void)sequence;
    return 0;
}
STAND_IN void x1_xglFontDebugPrintf(int x, int y, const char *format, ...) {
    (void)x;
    (void)y;
    (void)format;
    font_prints++;
}
STAND_IN void x1_xglMatrixUnit(float matrix[4][4]) {
    int row;
    int column;

    for (row = 0; row < 4; row++)
        for (column = 0; column < 4; column++)
            matrix[row][column] = row == column ? 1.0f : 0.0f;
}
STAND_IN unsigned short x1_xglSRand(void) {
    static unsigned short value = 0x1234;

    value = (unsigned short)(value * 31 + 7);
    return value;
}
STAND_IN int x1_xglFlagsGet(int flag, int mode) {
    (void)flag;
    (void)mode;
    return 0;
}
STAND_IN char *x1_DB_pathGetShortPath(char *destination, const char *path, int size) {
    snprintf(destination, (size_t)size + 1, "%s", path);
    return destination;
}

/* Functions that the linked files name and this test never reaches. */
#define NOT_REACHED(name)                                                                                              \
    STAND_IN void name(void) {                                                                                         \
        printf("FAILED: the stand-in of %s was called\n", #name);                                                      \
        failures++;                                                                                                    \
    }
NOT_REACHED(x1_Actor_LookAt)
NOT_REACHED(x1_Actor_LookAt_Init)
NOT_REACHED(x1_Actor_LookAt_Release)
NOT_REACHED(x1_Actor_LookAt_Set)
NOT_REACHED(x1_Check_Actor)
NOT_REACHED(x1_CheckActorExist)
NOT_REACHED(x1_Check_EnemyBurn)
NOT_REACHED(x1_Check_EnemyElec)
NOT_REACHED(x1_Check_EnemyFound)
NOT_REACHED(x1_Check_Locater)
NOT_REACHED(x1_Enemy_FindByEar)
NOT_REACHED(x1_GameIdLightSet)
NOT_REACHED(x1_Get_MostNear_Actor)
NOT_REACHED(x1_HitCheckMapUnit)
NOT_REACHED(x1_HitCheckMapUnitPosSize)
NOT_REACHED(x1_HitCheckMapUnitWithNyuru)
NOT_REACHED(x1_Ladder_Main)
NOT_REACHED(x1_sefCreateEffectCf)
NOT_REACHED(x1_sefDeleteEffectCf)
NOT_REACHED(x1_Set_Shadow)
NOT_REACHED(x1_ShootMapUnit)
NOT_REACHED(x1_UnduCheck)
NOT_REACHED(x1_xglMatrixStackUnit)

/* The same for the ones that a header of this test declares. */
static void not_reached(const char *name) {
    printf("FAILED: the stand-in of %s was called\n", name);
    failures++;
}
STAND_IN int x1_CheckPointLine(const Vector4 *first, const Vector4 *second, const Vector4 *point) {
    not_reached(__func__);
    return 0;
}
STAND_IN int x1_CrossPointUwamono(const Vector4 *position, const Vector4 *previous, float radius, Vector4 *result) {
    not_reached(__func__);
    return 0;
}
STAND_IN int x1_HitCheckMapUnitPos(const Vector4 *position) {
    not_reached(__func__);
    return 0;
}
STAND_IN int x1_F2I(float value) {
    not_reached(__func__);
    return 0;
}
STAND_IN float x1_I2F(int value) {
    not_reached(__func__);
    return 0.0f;
}
STAND_IN float x1_xglCos(float angle) {
    not_reached(__func__);
    return 0.0f;
}
STAND_IN float x1_xglSin(float angle) {
    not_reached(__func__);
    return 0.0f;
}
STAND_IN void x1_xglMatrixStackRotX(float angle) {
    not_reached(__func__);
}
STAND_IN void x1_xglMatrixStackRotY(float angle) {
    not_reached(__func__);
}
STAND_IN void x1_xglMatrixStackRotZ(float angle) {
    not_reached(__func__);
}
STAND_IN void x1_xglMatrixStackTrans(const float translation[4]) {
    not_reached(__func__);
}

/* What the model library was given since the last reset. */
#define MAX_ENTRIES 8
typedef struct EntryRecord {
    const void *model;
    const char *texture;
    Matrix4 place;
    int has_place;
    Vector4 scale;
    int face_model;
    int window;
    int pixel_alpha;
    int parts_reported;
} EntryRecord;

static EntryRecord entries[MAX_ENTRIES];
static int entry_count;
static EntryRecord pending;
static int light_calls;
static int clear_calls;
static int clip_calls;
static int clip_result;
static int global_position_calls;

static void reset_records(void) {
    memset(entries, 0, sizeof(entries));
    memset(&pending, 0, sizeof(pending));
    entry_count = 0;
    light_calls = 0;
    clear_calls = 0;
    global_position_calls = 0;
}

STAND_IN void x1_nmlModelSetTexture(const char *texture) {
    pending.texture = texture;
}
STAND_IN void x1_nmlModelSetPlace(Matrix4 *place) {
    memcpy(pending.place, place, sizeof(Matrix4));
    pending.has_place = 1;
}
STAND_IN void x1_nmlModelSetPartsVisible(NmlModel *model, int partId, int visible) {
    (void)model;
    (void)partId;
    (void)visible;
    pending.parts_reported++;
}
STAND_IN void x1_nmlModelEntry(NmlModel *model) {
    pending.model = model;
    if (entry_count < MAX_ENTRIES)
        entries[entry_count] = pending;
    entry_count++;
    memset(&pending, 0, sizeof(pending));
}
STAND_IN void x1_nmlModelGetGblPosition(Vector4 *position) {
    /* The library gives the place of the model that was entered last. */
    if (entry_count > 0 && entry_count <= MAX_ENTRIES) {
        position->x = entries[entry_count - 1].place[3][0];
        position->y = entries[entry_count - 1].place[3][1];
        position->z = entries[entry_count - 1].place[3][2];
    }
    global_position_calls++;
}
STAND_IN void x1_nmlModelSetLight(Matrix4 *colorMatrix, Matrix4 *normalMatrix) {
    (void)colorMatrix;
    (void)normalMatrix;
    light_calls++;
}
STAND_IN void x1_nmlModelSetScale(const Vector4 *scale) {
    pending.scale = *scale;
}
STAND_IN void x1_nmlModelSetFaceModel(int enabled) {
    pending.face_model = enabled;
}
STAND_IN void x1_nmlModelSetWindow(u32 window) {
    pending.window = (int)window;
}
STAND_IN void x1_nmlModelSetPixelAlpha(int alpha) {
    pending.pixel_alpha = alpha;
}
STAND_IN void x1_nmlModelClear(void) {
    clear_calls++;
}
/* The view test of the model library: everything is in view unless clip_result overrides it. */
STAND_IN int x1_nmlModelCalcClip(Vector4 *position) {
    (void)position;
    clip_calls++;
    return clip_result;
}
STAND_IN int x1_nmlModelAskNonLinearCamera(void) {
    return 0;
}
STAND_IN void x1_nmlModelSetZwrite(int enabled) {
    (void)enabled;
}
STAND_IN void x1_nmlModelSetStencil(int enabled) {
    (void)enabled;
}
STAND_IN void x1_nmlModelSetToumei(int enabled) {
    (void)enabled;
}
STAND_IN void x1_nmlModelSetAlpha(u64 alpha) {
    (void)alpha;
}
STAND_IN void x1_nmlModelSetTransparency(float transparency) {
    (void)transparency;
}
STAND_IN void x1_nmlModelSetFogCol(const Vector4 *color) {
    (void)color;
}
STAND_IN void x1_nmlModelSetFogDist(float fogNear, float fogFar, float fogMin, float fogMax) {
    (void)fogNear;
    (void)fogFar;
    (void)fogMin;
    (void)fogMax;
}
STAND_IN void x1_nmlModelSetPointLight(unsigned int index, const Vector4 *position, const Vector4 *color) {
    (void)index;
    (void)position;
    (void)color;
}
STAND_IN void x1_nmlModelSetShapeId(int shapeId, float weight) {
    (void)shapeId;
    (void)weight;
}
STAND_IN void x1_nmlModelSetParent(void *parent) {
    (void)parent;
}
STAND_IN int x1_nmlModelSetRenderLevel(int level) {
    (void)level;
    return 0;
}
STAND_IN int x1_nmlModelSetAxisSymmetry(float symmetry) {
    (void)symmetry;
    return 0;
}
STAND_IN void x1_nmlModelSetMapShadowParts(int partId) {
    (void)partId;
}
STAND_IN void x1_nmlModelSetTexMap(int mode, int size, float weight) {
    (void)mode;
    (void)size;
    (void)weight;
}
STAND_IN void x1_nmlModelSetShadowCaster(int kind, int size) {
    (void)kind;
    (void)size;
}
STAND_IN void x1_nmlModelSetHumanModel(int enabled) {
    (void)enabled;
}
STAND_IN void x1_nmlModelSetSortOffset(float offset) {
    (void)offset;
}
STAND_IN void x1_nmlModelSetPartsPixelAlpha(int partId, int alpha) {
    (void)partId;
    (void)alpha;
}
STAND_IN void x1_nmlModelSetClip(int clip) {
    (void)clip;
}
STAND_IN void x1_nmlModelSetShadowHeight(float height) {
    (void)height;
}

/* ---- Helpers ---- */
static unsigned int live_blocks(void) {
    ZmemInfo info;

    zmem_info(&info);
    return info.live_blocks;
}

static int in_use_count(void) {
    int count = 0;
    int index;

    for (index = 0; index < ACTOR_COUNT; index++)
        count += x1_ACT_getInUseId(&x1_actor[index]) != 0;
    return count;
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

/* Number of matrices that differ between two poses. */
static int changed_matrices(const JntMatrix *first, const JntMatrix *second, int count) {
    int changed = 0;
    int index;

    for (index = 0; index < count; index++)
        changed += memcmp(&first[index], &second[index], sizeof(JntMatrix)) != 0;
    return changed;
}

/* ---- The table ---- */
static void test_table(void) {
    Actor *first;
    Actor *last;
    Actor *chosen;
    Actor *again;
    int index;

    x1_ACT_init();
    CHECK_INT(in_use_count(), 0);
    CHECK_INT(x1_ACT_matrixHeapUsed(), 0);
    for (index = 0; index < ACTOR_COUNT; index++) {
        CHECK_INT(x1_actor[index].flags, ACTOR_FLAGS_INITIAL);
        CHECK(x1_actor[index].update == 0 && x1_actor[index].draw == 0 && x1_actor[index].parent == 0);
        CHECK_INT(x1_actor[index].childCount, 0);
        CHECK_INT(x1_actor[index].attachmentIndex, -1);
        CHECK_INT(x1_actor[index].holdFrames, -1);
        CHECK(x1_actor[index].scale.x == 1.0f && x1_actor[index].scale.w == 1.0f);
        CHECK(x1_actor[index].modelResource == 0 && x1_actor[index].move == 0);
    }

    /* Slot -1 is the first free entry, -2 the last, a number that entry. */
    first = x1_ACT_create(-1, 0x0102);
    CHECK(first == &x1_actor[0]);
    CHECK_INT(first->number, 0);
    CHECK_INT(x1_ACT_getInUseId(first), 0x0102);
    CHECK_INT(first->kind, 0);
    /* An id without the 0xf000 bits is a character: shadow kind 4 of size 16. */
    CHECK_INT(first->shadow_kind, 4);
    CHECK_INT(first->shadowSize, 16);
    CHECK_NEAR(first->body_radius, 0.35f, 0);
    last = x1_ACT_create(-2, 0x11234);
    CHECK(last == &x1_actor[ACTOR_COUNT - 1]);
    CHECK_INT(last->number, ACTOR_COUNT - 1);
    CHECK_INT(x1_ACT_getInUseId(last), 0x1234);
    CHECK_INT(last->kind, 1);
    CHECK_INT(last->shadow_kind, 1);
    CHECK_INT(last->shadowSize, 80);
    chosen = x1_ACT_create(5, 7);
    CHECK(chosen == &x1_actor[5]);
    CHECK_INT(chosen->number, 5);
    CHECK(x1_ACT_create(-1, 9) == &x1_actor[1]);
    CHECK(x1_ACT_create(-2, 9) == &x1_actor[ACTOR_COUNT - 2]);
    CHECK_INT(in_use_count(), 5);
    CHECK(x1_ACT_create(ACTOR_COUNT, 9) == 0);
    CHECK(x1_ACT_create(-3, 9) == 0);
    CHECK_INT(in_use_count(), 5);

    /* A released entry is free and is the one that the next search finds. */
    first->update = x1_ACT_updateMotion;
    x1_ACT_dispose(first);
    CHECK_INT(x1_ACT_getInUseId(first), 0);
    CHECK(first->update == 0 && first->draw == 0);
    CHECK_INT(in_use_count(), 4);
    again = x1_ACT_create(-1, 0x0203);
    CHECK(again == first);
    CHECK_INT(x1_ACT_getInUseId(again), 0x0203);
    CHECK_INT(again->flags, ACTOR_FLAGS_INITIAL);

    /* A full table gives null. */
    for (index = 0; index < ACTOR_COUNT; index++)
        (void)x1_ACT_create(-1, 0x0300 + index);
    CHECK_INT(in_use_count(), ACTOR_COUNT);
    CHECK(x1_ACT_create(-1, 9) == 0);
    CHECK(x1_ACT_create(-2, 9) == 0);

    /* Parent and child links, and the release of a child. */
    x1_ACT_init();
    first = x1_ACT_create(-1, 1);
    last = x1_ACT_create(-1, 2);
    chosen = x1_ACT_create(-1, 3);
    CHECK(x1_ACT_setParent(last, 0, first, 4, 0) == last);
    CHECK(x1_ACT_setParent(chosen, 0, first, 9, 2) == chosen);
    CHECK_INT(first->childCount, 2);
    CHECK(first->children[0] == last && first->children[1] == chosen);
    CHECK(last->parent == first && chosen->parent == first);
    CHECK_INT(first->attachmentCount, 2);
    CHECK_INT(last->attachmentIndex, 0);
    CHECK_INT(chosen->attachmentIndex, 1);
    CHECK_INT(first->attachments[1].joint, 9);
    CHECK(first->attachments[1].matrix == &first->jointMatrices);
    CHECK_INT(last->jointProducer.count, 1);
    x1_ACT_dispose(last);
    CHECK_INT(first->childCount, 1);
    CHECK(first->children[0] == chosen);
    CHECK_INT(first->attachmentCount, 1);
    CHECK_INT(first->attachmentUsed[0], 0);
    CHECK_INT(first->attachmentUsed[1], 1);
    CHECK(last->parent == 0);
    x1_ACT_init();
}

/* ---- A real character ---- */
static JntMatrix *pose_copy;
static JntMatrix *pose_before;

/* One frame of the field loop's actor passes. */
static void run_frame(void) {
    reset_records();
    x1_ACT_update();
    x1_ACT_draw();
}

static void test_character(void) {
    unsigned int blocks_at_start;
    Actor *actor;
    Actor *face;
    ActorResource *resource;
    ActorAnimSlot *slot;
    JntHairIdSource *skeleton;
    FpkFcvPack *pack;
    Matrix4 expected_place;
    int joints;
    int frame;
    int changed_frames = 0;
    int wraps = 0;
    int largest_change = 0;
    float speed;
    void *matrices_before;

    x1_GameResourceInit(0, AREA);
    blocks_at_start = live_blocks();
    x1_ACT_init();
    x1_xglLightInit(&studio_light);

    /* Creation, in the order of the game's creation code. */
    actor = x1_ACT_create(0, KOSMOS_ID);
    CHECK(actor == &x1_actor[0]);
    x1_ACT_initMotion(actor);
    CHECK_INT(actor->animation.slot.currentDataId, 0xffff);
    CHECK_INT(actor->animation.slot.flags, 8);
    CHECK_NEAR(actor->animation.slot.speed, FRAME_TIME, 1e-7);
    CHECK_NEAR(actor->animation.blendDuration, 8 * FRAME_TIME, 1e-6);
    /* The default consumer, and the spine and head look-at consumers of a body. */
    CHECK_INT(actor->jointProducer.count, 3);
    x1_ACT_loadMotion(actor, KOSMOS_ID, 1);
    pack = actor->animPackTables[0];
    CHECK(pack != 0);
    if (pack == 0)
        return;
    CHECK_INT(pack->magic & 0xffffff, 0x4b5046); /* "FPK" */
    CHECK(pack == x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MOTION, (1 << 24) + KOSMOS_ID, 0));
    x1_ACT_loadResource(actor, KOSMOS_ID);
    resource = x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MODEL, KOSMOS_ID, 0);
    CHECK(resource != 0);
    if (resource == 0 || actor->modelResource == 0 || actor->move == 0)
        return;
    CHECK(actor->modelResource == resource->model);
    CHECK(actor->matrixResource == resource->matrices);
    CHECK(actor->move == resource->move);
    CHECK(memcmp(actor->modelResource, "lex", 3) == 0);
    CHECK(memcmp(actor->move, "JNT", 3) == 0);
    printf("model \"%.32s\", motion pack with %d entries\n", (const char *)actor->modelResource + 0x10,
           pack->entry_count);
    skeleton = actor->move;
    joints = skeleton->channel_limit;
    printf("skeleton: %d joints (%d + %d + %d + %d)\n", joints, skeleton->primary_id, skeleton->secondary_id,
           skeleton->additional_primary_count, skeleton->additional_secondary_count);
    CHECK(joints > 100 && joints <= JNT_ELEMENT_LIMIT);

    /* The matrices: two buffers of one matrix per joint, the rest pose in both. */
    CHECK(actor->jointMatrices != 0);
    CHECK((char *)actor->previousJointMatrices == (char *)actor->jointMatrices + (size_t)joints * sizeof(JntMatrix));
    CHECK(all_finite(actor->jointMatrices, joints));
    CHECK(all_finite(actor->previousJointMatrices, joints));
    /* The model draw record: the model file, its texture set and the part table of the skeleton file. */
    CHECK(actor->flags & 0x4000);
    CHECK(actor->model[0].entry == actor->modelResource);
    CHECK(actor->model[0].texture == actor->matrixResource);
    CHECK((unsigned char *)actor->model[0].parts ==
          (unsigned char *)x1_JNT_getRootElement(skeleton) +
              (size_t)(skeleton->primary_id + skeleton->secondary_id) * sizeof(JntStaticChannel));

    /* The face: the last free entry, kind 1, a child on the head joint that shares the texture set. */
    face = actor->childCount > 0 ? actor->children[0] : 0;
    CHECK(face != 0);
    if (face != 0) {
        CHECK(face == &x1_actor[ACTOR_COUNT - 1]);
        CHECK_INT((unsigned short)x1_ACT_getInUseId(face), KOSMOS_ID);
        CHECK_INT(face->kind, 1);
        CHECK(face->parent == actor);
        CHECK(face->modelResource != 0 && face->modelResource != actor->modelResource);
        CHECK(face->matrixResource == actor->matrixResource);
        CHECK_INT(face->shadow_kind, 0);
        CHECK_INT(face->attachmentIndex, 0);
        CHECK_INT(actor->attachments[0].joint, 48);
        CHECK(actor->attachments[0].matrix == &actor->jointMatrices);
        CHECK(face->staticValueRecords != 0 && face->valueRecords != 0);
        printf("face model \"%.32s\", %d joints\n", (const char *)face->modelResource + 0x10,
               ((JntHairIdSource *)face->move)->channel_limit);
        CHECK_INT(x1_ACT_matrixHeapUsed(), 2);
    } else {
        CHECK_INT(x1_ACT_matrixHeapUsed(), 1);
    }
    CHECK_INT(in_use_count(), face != 0 ? 2 : 1);

    /* A looping motion: entry 0 of the pack, the idle motion. */
    actor->update = x1_ACT_updateMotion;
    actor->position.x = 1.5f;
    actor->position.y = 0.25f;
    actor->position.z = -2.0f;
    actor->rotation.y = 0.5f;
    slot = &actor->animation.slot;
    slot->flags |= 8;
    matrices_before = actor->jointMatrices;
    x1_ACT_setMotion(actor, MOTION_ID_IDLE);
    CHECK_INT(slot->currentDataId, MOTION_ID_IDLE);
    CHECK(slot->flags & 0x10000);
    CHECK(actor->animation.animPack == pack);
    CHECK(actor->animation.animData == x1_PACK_getEntry(pack, 0));
    CHECK_NEAR(slot->frame, slot->reverseLimit, 0);
    CHECK(slot->forwardLimit > slot->reverseLimit);
    speed = slot->speed;
    CHECK(speed > 0.0f);
    printf("idle motion: %.4f to %.4f seconds, speed %.5f per frame\n", slot->reverseLimit, slot->forwardLimit, speed);

    pose_copy = malloc((size_t)joints * sizeof(JntMatrix));
    pose_before = malloc((size_t)joints * sizeof(JntMatrix));
    memcpy(pose_before, actor->jointMatrices, (size_t)joints * sizeof(JntMatrix));
    for (frame = 0; frame < FRAMES; frame++) {
        float frame_before = slot->frame;
        float sampled = frame_before;
        int changed;

        run_frame();

        /* The clock. */
        if (frame == 0) {
            /* The first step of a new motion swaps the buffers and clears the flag. */
            CHECK(actor->jointMatrices != matrices_before);
            CHECK(actor->previousJointMatrices == matrices_before);
            CHECK(!(slot->flags & 0x10000));
        } else {
            CHECK(actor->previousJointMatrices == matrices_before);
        }
        if (frame_before + speed > slot->forwardLimit) {
            wraps++;
            CHECK((slot->flags & 0x1010) == 0x1010);
            CHECK(slot->frame >= slot->reverseLimit && slot->frame < frame_before);
        } else {
            CHECK_NEAR(slot->frame, frame_before + speed, 1e-5);
        }
        (void)sampled;

        /* The pose. */
        memcpy(pose_copy, actor->jointMatrices, (size_t)joints * sizeof(JntMatrix));
        CHECK(all_finite(pose_copy, joints));
        changed = changed_matrices(pose_copy, pose_before, joints);
        changed_frames += changed > 0;
        if (changed > largest_change)
            largest_change = changed;
        memcpy(pose_before, pose_copy, (size_t)joints * sizeof(JntMatrix));
        /* The first matrix is the actor's own transform: three unit rows and the position. */
        CHECK_NEAR(pose_copy[0].elements[3][0], 1.5f, 1e-6);
        CHECK_NEAR(pose_copy[0].elements[3][1], 0.25f, 1e-6);
        CHECK_NEAR(pose_copy[0].elements[3][2], -2.0f, 1e-6);
        CHECK_NEAR(pose_copy[0].elements[0][0], cos(0.5), 1e-3);

        /* The draw: the body and then its face, each once. */
        CHECK_INT(entry_count, face != 0 ? 2 : 1);
        CHECK_INT(global_position_calls, entry_count);
        CHECK(entries[0].model == actor->modelResource);
        CHECK(entries[0].texture == actor->matrixResource);
        CHECK(entries[0].has_place);
        x1_MATRIX_convert4(expected_place, pose_copy[0].elements);
        CHECK(memcmp(entries[0].place, expected_place, sizeof(Matrix4)) == 0);
        CHECK_INT(entries[0].face_model, 0);
        CHECK_INT(entries[0].pixel_alpha, 117);
        CHECK(entries[0].scale.x == 1.0f && entries[0].scale.y == 1.0f && entries[0].scale.z == 1.0f);
        CHECK(entries[0].parts_reported > 0);
        CHECK_NEAR(actor->globalPosition.x, expected_place[3][0], 0);
        CHECK_NEAR(actor->globalPosition.z, expected_place[3][2], 0);
        if (face != 0) {
            CHECK(entries[1].model == face->modelResource);
            CHECK(entries[1].texture == actor->matrixResource);
            CHECK(entries[1].has_place);
            x1_MATRIX_convert4(expected_place, ((JntMatrix *)face->jointMatrices)[0].elements);
            CHECK(memcmp(entries[1].place, expected_place, sizeof(Matrix4)) == 0);
            CHECK_INT(entries[1].face_model, 1);
            CHECK(all_finite(face->jointMatrices, ((JntHairIdSource *)face->move)->channel_limit));
        }
        CHECK(light_calls >= entry_count);
    }
    printf("%d frames: the pose changed in %d, at most %d of %d matrices in one frame, %d loop restarts\n", FRAMES,
           changed_frames, largest_change, joints, wraps);
    /* The first frame builds the pose from the rest pose, the others move it. */
    CHECK(changed_frames >= FRAMES - 1 - wraps);
    CHECK(largest_change > joints / 4);

    /* The loop: within the length of the motion the clock jumps back once. */
    {
        int steps = (int)((slot->forwardLimit - slot->reverseLimit) / speed) + 2;
        int restarts = wraps;

        for (frame = 0; frame < steps && restarts == wraps; frame++) {
            float frame_before = slot->frame;

            run_frame();
            if (slot->frame < frame_before) {
                restarts++;
                CHECK(frame_before + speed > slot->forwardLimit);
                CHECK((slot->flags & 0x1010) == 0x1010);
            }
        }
        CHECK_INT(restarts, wraps + 1);
        CHECK(all_finite(actor->jointMatrices, joints));
    }

    /* A motion that blends in and does not loop: it waits for 8 frames, then plays to its
     * last frame and stays there with the finished flag. */
    if (pack->entry_count > 1 && x1_PACK_getEntry(pack, 1) != 0) {
        int waited = 0;
        int steps;
        float blend_start;

        slot->flags &= ~8u;
        x1_ACT_setMotion2(actor, 1, 1);
        CHECK_INT(slot->currentDataId, 1);
        CHECK_INT(actor->animation.previousDataId, MOTION_ID_IDLE);
        CHECK(slot->flags & 2);
        CHECK(slot->flags & 0x10000);
        blend_start = slot->frame;
        CHECK_NEAR(actor->animation.blendEndFrame, blend_start + 8 * FRAME_TIME, 1e-5);
        while ((slot->flags & 2) && waited < 20) {
            run_frame();
            waited++;
            CHECK(all_finite(actor->jointMatrices, joints));
        }
        printf("blend into motion 1: %d frames of waiting\n", waited);
        CHECK(waited >= 8 && waited <= 9);
        steps = (int)((slot->forwardLimit - slot->frame) / slot->speed) + 3;
        for (frame = 0; frame < steps && !(slot->flags & 0x1000); frame++)
            run_frame();
        CHECK(slot->flags & 0x1000);
        CHECK_NEAR(slot->frame, slot->forwardLimit, 1e-5);
        {
            float held = slot->frame;

            run_frame();
            CHECK_NEAR(slot->frame, held, 0);
            CHECK_INT(entry_count, face != 0 ? 2 : 1);
        }
    }

    /* A paused step leaves the clock where it is. */
    {
        float held;

        slot->flags |= 8;
        x1_ACT_setMotion(actor, MOTION_ID_IDLE);
        run_frame();
        held = slot->frame;
        x1_ACT_pauseUpdate();
        CHECK_NEAR(slot->frame, held, 0);
        CHECK(!(slot->flags & 0x80000));
        run_frame();
        CHECK_NEAR(slot->frame, held + slot->speed, 1e-5);
    }

    /* A hidden actor is neither stepped nor drawn. */
    {
        float held = slot->frame;

        actor->flags |= 0x408;
        run_frame();
        CHECK_INT(entry_count, 0);
        CHECK_NEAR(slot->frame, held, 0);
        actor->flags &= ~0x408u;
        run_frame();
        CHECK_INT(entry_count, face != 0 ? 2 : 1);
    }

    /* Chr.setVisible(false) sets flag 8 without pausing motion: the pose of the hidden character stops
     * early, as that of one out of view does. Both keep their root, so neither the pictures between two
     * logic frames nor a character that a script shows again after the poses of a logic frame jump to
     * the world's origin. What a hidden character holds goes by the flags (x1_MAP_drawUnitAt). */
    {
        JntMatrix *root;

        actor->flags |= 8u;
        run_frame();
        CHECK_INT(entry_count, 0);
        CHECK_INT(actor->jointProducer.pending_output & 0x240, 0x240);
        root = (JntMatrix *)actor->jointMatrices;
        CHECK_NEAR(root[0].elements[3][0], 1.5f, 1e-6);
        CHECK_NEAR(root[0].elements[3][1], 0.25f, 1e-6);
        CHECK_NEAR(root[0].elements[3][2], -2.0f, 1e-6);
        actor->flags &= ~8u;
        run_frame();
        CHECK_INT(entry_count, face != 0 ? 2 : 1);
        root = (JntMatrix *)actor->jointMatrices;
        CHECK_NEAR(root[0].elements[3][0], 1.5f, 1e-6);
        CHECK_NEAR(root[0].elements[3][1], 0.25f, 1e-6);
        CHECK_NEAR(root[0].elements[3][2], -2.0f, 1e-6);

        clip_result = 1;
        slot->flags |= 0x10000000u;
        run_frame();
        root = (JntMatrix *)actor->jointMatrices;
        CHECK_NEAR(root[0].elements[3][0], 1.5f, 1e-6);
        CHECK_NEAR(root[0].elements[3][1], 0.25f, 1e-6);
        CHECK_NEAR(root[0].elements[3][2], -2.0f, 1e-6);
        slot->flags &= ~0x10000000u;
        clip_result = 0;
        run_frame();
    }

    /* Dropping the motion gives the rest pose and an idle clock. */
    x1_ACT_setMotion(actor, (int)0x80000000u);
    CHECK(actor->animation.animData == 0 && actor->animation.animPack == 0);
    CHECK(all_finite(actor->jointMatrices, joints));

    /* Release: the face leaves its parent, the entries are free and their matrices too. */
    if (face != 0) {
        x1_ACT_dispose(face);
        CHECK_INT(actor->childCount, 0);
        CHECK_INT(actor->attachmentCount, 0);
        CHECK_INT(x1_ACT_matrixHeapUsed(), 1);
    }
    x1_ACT_dispose(actor);
    CHECK_INT(in_use_count(), 0);
    CHECK_INT(x1_ACT_matrixHeapUsed(), 0);
    CHECK(actor->modelResource == 0 && actor->move == 0 && actor->animPackTables[0] == 0);
    run_frame();
    CHECK_INT(entry_count, 0);

    /* The entry and the matrix memory are taken again by the next actor. */
    actor = x1_ACT_create(-1, KOSMOS_ID);
    CHECK(actor == &x1_actor[0]);
    x1_ACT_initMotion(actor);
    x1_ACT_loadMotion(actor, KOSMOS_ID, 1);
    x1_ACT_loadResource(actor, KOSMOS_ID);
    CHECK_INT(x1_ACT_matrixHeapUsed(), face != 0 ? 2 : 1);
    CHECK(actor->modelResource == resource->model);
    actor->update = x1_ACT_updateMotion;
    actor->animation.slot.flags |= 8;
    x1_ACT_setMotion(actor, MOTION_ID_IDLE);
    run_frame();
    CHECK_INT(entry_count, face != 0 ? 2 : 1);
    CHECK(all_finite(actor->jointMatrices, joints));
    x1_ACT_init();
    CHECK_INT(in_use_count(), 0);
    CHECK_INT(x1_ACT_matrixHeapUsed(), 0);

    /* The resources go back with the resource table. */
    free(pose_copy);
    free(pose_before);
    x1_GameResourceInit(0, AREA);
    CHECK_INT(live_blocks(), blocks_at_start);
}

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

void x1_ControlEntry(void *argument) {
    (void)argument;
    test_table();
    test_character();
    x1_GameResourceInit(0, AREA);
    x1_resource_mem_close();
    zrt_coop_request_exit(0);
}

int main(void) {
    FILE *probe = fopen(PACK_PATH, "rb");
    ZfsSystem *files;
    ZmemInfo info;

    zrt_float_mode_enter();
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
    x1_files_set_system(files);
    x1_overlay_init();
    x1_xglCdInitial();
    x1_xglThreadInitial();
    x1_xglThreadRotate();

    zmem_info(&info);
    CHECK_INT(info.live_blocks, 0);
    printf("%d checks, %d failures, %d clip tests\n", checks, failures, clip_calls);
    return failures ? 1 : 0;
}
