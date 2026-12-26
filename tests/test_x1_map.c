/* Maps against the converted pack: the map table, loading a map through the scene loader
 * and through the map change, what MapReset installs, a frame of the map draw, the map
 * unit records with their sequences, and unloading.
 *
 * The expected values come from documentation/game/map-and-units.md and
 * documentation/formats/maps-and-field-data.md:
 *   - a map id is group * 100 + index, the table has 344 slots with 323 names, and the
 *     groups have the named slots and the files listed there
 *   - a map block is a header with a unit matrix and the map's .lex, .xtx, .id and think
 *     files, each as it is on disc
 *   - the .id file has its group table at the offset in its word at 0x0C, group 1 holds
 *     the entrances, and a locator is x, y, z and a yaw
 *   - the .lex file has its name at 0x10, its number of parts at 0x40 and the offset of
 *     its part matrices at 0x50
 *   - the 64 unit records start free: serial -1, scale 1
 * The files are read a second time straight from the pack, without the game's file layer,
 * and compared with what the game holds.
 *
 * Exit code 77 means that the pack is not there and the test was skipped.
 *
 * The stand-ins below are weak, so that a build that links the real function of a file
 * ported later takes that one. The stand-ins of the model library record their calls. */
#include "main/act_1.h"
#include "main/exm_2.h"
#include "main/game_loop_state.h"
#include "main/map_1.h"
#include "main/map_2.h"
#include "main/map_create_unit_peer.h"
#include "main/maptbl.h"
#include "main/mdl.h"
#include "main/nml_model_set.h"
#include "main/play.h"
#include "main/Undulate.h"
#include "main/xgl_cd.h"
#include "main/xgl_render.h"
#include "main/xgl_thread.h"
#include "map_2.h"
#include "map_create_unit_peer.h"
#include "res_get_path.h"
#include "x1_files.h"
#include "x1_resource.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"
#include "zohar/zrt.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "x1_test_data.h"

#undef printf

#define PACK_PATH X1_TEST_MAIN_PACK
#define AREA 0x01000000
#define MAP_HEADER 0x60
#define MAP_VOK21 36   /* group 0: araikabe, 13 TST, TEST, BTL01, then VOK01 at 16 with an empty slot for VOK17 */
#define MAP_KAS13 1212 /* group 12 starts with MC_KAS01 */
/* data\\scene\\ev1900.txt: the event battle on the first field map, a scene of the opening
 * chain whose resource script loads the map without the player's resources. */
#define FIRST_FIELD_SCENE (0x10000000 + 1900)
#define UNIT_MODEL 0x601F

/* ---- Checks ---- */
static int failures;
static int checks;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            printf("FAILED line %d: %s\n", __LINE__, #condition);                                                      \
        }                                                                                                              \
    } while (0)

#define CHECK_INT(actual, expected)                                                                                    \
    do {                                                                                                               \
        long long actual_value = (actual);                                                                             \
        long long expected_value = (expected);                                                                         \
        checks++;                                                                                                      \
        if (actual_value != expected_value) {                                                                          \
            failures++;                                                                                                \
            printf("FAILED line %d: %s is %lld, expected %lld\n", __LINE__, #actual, actual_value, expected_value);    \
        }                                                                                                              \
    } while (0)

#define CHECK_STR(actual, expected)                                                                                    \
    do {                                                                                                               \
        const char *actual_text = (actual);                                                                            \
        checks++;                                                                                                      \
        if (actual_text == 0 || strcmp(actual_text, (expected)) != 0) {                                                \
            failures++;                                                                                                \
            printf("FAILED line %d: %s is \"%s\", expected \"%s\"\n", __LINE__, #actual,                               \
                   actual_text ? actual_text : "(null)", (expected));                                                  \
        }                                                                                                              \
    } while (0)

#define CHECK_NEAR(actual, expected, tolerance)                                                                        \
    do {                                                                                                               \
        double actual_value = (actual);                                                                                \
        double expected_value = (expected);                                                                            \
        checks++;                                                                                                      \
        if (!(fabs(actual_value - expected_value) <= (tolerance))) {                                                   \
            failures++;                                                                                                \
            printf("FAILED line %d: %s is %g, expected %g\n", __LINE__, #actual, actual_value, expected_value);        \
        }                                                                                                              \
    } while (0)

#define STAND_IN __attribute__((weak))

/* The state of the map change fade (main/map_1.c): its level, 0 when no fade runs. */
typedef struct TestFadeState {
    u8 unmodeled_00[0x10];
    u8 state;
    u8 unmodeled_11[3];
} TestFadeState;
extern TestFadeState x1_tsk;
void x1_overlay_init(void);
void x1_overlay_load(int overlay);

STAND_IN GameLoopState x1_GameLoopState;
#define LOOP (&x1_GameLoopState)

/* ---- The calls that the stand-ins of the model library and of the other files saw ---- */
enum {
    CALL_SET_LIGHT = 1,
    CALL_SET_TEXTURE,
    CALL_SET_MAP_ENTRY,
    CALL_SET_MUL_COLOR,
    CALL_SET_RENDER_LEVEL,
    CALL_SET_PLACE,
    CALL_SET_CLIP,
    CALL_ENTRY,
    CALL_SET_SORT_OFFSET,
    CALL_SET_MAP_SHADOW_PARTS,
    CALL_SET_TEX_MAP,
    CALL_SET_TOUMEI,
    CALL_SET_ZWRITE,
    CALL_SET_STENCIL,
    CALL_SET_FILTER,
    CALL_SET_TRANSPARENCY,
    CALL_SET_REFL_TRANSPARENCY,
    CALL_SET_SHADOW_MAP_ENTRY,
    CALL_GET_GBL_POSITION,
    CALL_SET_PARTS_VISIBLE
};

typedef struct ModelCall {
    int kind;
    const void *pointer;
    const void *second;
    int integer;
    float values[4];
    Matrix4 matrix;
} ModelCall;

#define MAX_CALLS 512
static ModelCall calls[MAX_CALLS];
static int call_count;
static int parts_visible_calls;

static ModelCall *note_call(int kind) {
    ModelCall *call = &calls[call_count < MAX_CALLS ? call_count : MAX_CALLS - 1];

    memset(call, 0, sizeof(*call));
    call->kind = kind;
    call_count++;
    return call;
}

STAND_IN void x1_nmlModelSetLight(Matrix4 *colorMatrix, Matrix4 *normalMatrix) {
    ModelCall *call = note_call(CALL_SET_LIGHT);

    call->pointer = colorMatrix;
    call->second = normalMatrix;
}
STAND_IN void x1_nmlModelSetTexture(const char *texture) {
    note_call(CALL_SET_TEXTURE)->pointer = texture;
}
STAND_IN void x1_nmlModelSetMapEntry(void) {
    note_call(CALL_SET_MAP_ENTRY);
}
STAND_IN void x1_nmlModelSetMulColor(const Vector4 *color) {
    ModelCall *call = note_call(CALL_SET_MUL_COLOR);

    call->values[0] = color->x;
    call->values[1] = color->y;
    call->values[2] = color->z;
    call->values[3] = color->w;
}
STAND_IN int x1_nmlModelSetRenderLevel(int level) {
    note_call(CALL_SET_RENDER_LEVEL)->integer = level;
    return 0;
}
STAND_IN void x1_nmlModelSetPlace(Matrix4 *place) {
    ModelCall *call = note_call(CALL_SET_PLACE);

    call->pointer = place;
    memcpy(call->matrix, place, sizeof(Matrix4));
}
STAND_IN void x1_nmlModelSetClip(int clip) {
    note_call(CALL_SET_CLIP)->integer = clip;
}
STAND_IN void x1_nmlModelEntry(NmlModel *model) {
    note_call(CALL_ENTRY)->pointer = model;
}
STAND_IN void x1_nmlModelSetSortOffset(float offset) {
    note_call(CALL_SET_SORT_OFFSET)->values[0] = offset;
}
STAND_IN void x1_nmlModelSetMapShadowParts(int partId) {
    note_call(CALL_SET_MAP_SHADOW_PARTS)->integer = partId;
}
STAND_IN void x1_nmlModelSetTexMap(int mode, int size, float weight) {
    ModelCall *call = note_call(CALL_SET_TEX_MAP);

    call->integer = mode;
    call->values[0] = (float)size;
    call->values[1] = weight;
}
STAND_IN void x1_nmlModelSetToumei(int enabled) {
    note_call(CALL_SET_TOUMEI)->integer = enabled;
}
STAND_IN void x1_nmlModelSetZwrite(int enabled) {
    note_call(CALL_SET_ZWRITE)->integer = enabled;
}
STAND_IN void x1_nmlModelSetStencil(int enabled) {
    note_call(CALL_SET_STENCIL)->integer = enabled;
}
STAND_IN void x1_nmlModelSetFilter(int filter, float start, float end) {
    ModelCall *call = note_call(CALL_SET_FILTER);

    call->integer = filter;
    call->values[0] = start;
    call->values[1] = end;
}
STAND_IN void x1_nmlModelSetTransparency(float transparency) {
    note_call(CALL_SET_TRANSPARENCY)->values[0] = transparency;
}
STAND_IN void x1_nmlModelSetReflTransparency(float transparency) {
    note_call(CALL_SET_REFL_TRANSPARENCY)->values[0] = transparency;
}
STAND_IN void x1_nmlModelSetShadowMapEntry(void) {
    note_call(CALL_SET_SHADOW_MAP_ENTRY);
}
STAND_IN void x1_nmlModelSetShadowCaster(int kind, int size) {
    (void)kind;
    (void)size;
}
STAND_IN void x1_nmlModelGetGblPosition(Vector4 *position) {
    note_call(CALL_GET_GBL_POSITION)->pointer = position;
    position->x = 11.0f;
    position->y = 12.0f;
    position->z = 13.0f;
    position->w = 1.0f;
}
STAND_IN void x1_nmlModelSetPartsVisible(NmlModel *model, int partId, int visible) {
    (void)model;
    (void)partId;
    (void)visible;
    parts_visible_calls++;
}

static int map_last_init_calls;
static int fade_in_cancels;
static int fade_out_cancels;
static int back_buffer_signals;
static int flip_captures;
static const void *culling_map;
static int culling_calls;
static int think_calls;
static int think_map;
static const void *think_data;
static int think_number = -1; /* the think file that the stand-in names, or none */
static int script_exec_calls;
static char script_loaded[256];

STAND_IN void x1_nmlModelSetMapLastInit(void) {
    map_last_init_calls++;
}
STAND_IN void x1_nmlModelSetFadeInCancel(int frames) {
    fade_in_cancels += frames;
}
STAND_IN void x1_nmlModelSetFadeOutCancel(int frames) {
    fade_out_cancels += frames;
}
STAND_IN void x1_nmlModelSendBackBufferSignal(void) {
    back_buffer_signals++;
}
STAND_IN void x1_xglCullingMapSet(const void *cullingMap) {
    culling_map = cullingMap;
    culling_calls++;
}
STAND_IN int x1_dataThinkDataSet(int thinkNo, const void *data) {
    think_calls++;
    think_map = thinkNo;
    think_data = data;
    return 0;
}
/* The real function looks the map up in a table of the battle overlay. The test chooses. */
STAND_IN int x1_dataThinkNameGet(char *path, int scene_id) {
    (void)scene_id;
    if (think_number < 0) {
        path[0] = 0;
        return 0;
    }
    sprintf(path, "data\\yamamoto\\think\\think%03d.bin", think_number);
    return 1;
}

/* The renderer, as far as the map change fade reaches it. */
STAND_IN XglRenderState x1_sRender;
STAND_IN void x1_xglRenderDrawFlipPk(XglPacket *packet) {
    (void)packet;
    flip_captures++;
}

/* The studio light that the map draw asks for. */
static StudioLight test_light;
static int light_matrix_calls;
STAND_IN StudioLight *x1_xglStudioGetLight2(void) {
    return &test_light;
}
STAND_IN void x1_xglLightCalcMatrix(StudioLight *lightSet) {
    (void)lightSet;
    light_matrix_calls++;
}

/* The script machine, which a scene resource script ends in. */
STAND_IN int x1_SCRIPT_load2(const char *path) {
    snprintf(script_loaded, sizeof(script_loaded), "%s", path);
    return 0;
}
STAND_IN void *x1_SCRIPT_exec2(void) {
    script_exec_calls++;
    return 0;
}

/* The monitor unit (main/unit6003.c). */
STAND_IN void x1_unit6003_update(MapUnitRecord *unit) {
    (void)unit;
}

/* The time chart player, whose clock the motion pack update of a unit copies. */
static Play test_play;
STAND_IN Play *x1_PLAY_getCurrent(void) {
    return &test_play;
}

/* Data of other files. The sizes are generous: the files that use them are not run. */
STAND_IN unsigned char x1_SaveData[0x20000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_SoundWork[0x10000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_PadData[0x100] __attribute__((aligned(16)));
STAND_IN unsigned char x1_actor[0x100000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_enepc[0x10000] __attribute__((aligned(16)));
STAND_IN ActSequenceEntry x1_actSequence[64];
STAND_IN DoublewordVector4 x1_EnemyTarget;
STAND_IN short x1_EfTab_Code[15];
STAND_IN short x1_EfTab_Intr[15];
STAND_IN short x1_EfTab_Loop[15];
STAND_IN int x1_EneTerritoryID;
STAND_IN const char x1_GameEmptyName[8] = "";
/* Two names of the map table that main/game.c defines. */
STAND_IN const char x1_GameMcTestName[16] = "MC_TEST";
STAND_IN char x1_EWDefaultResourcePath[23] = "data\\scene\\";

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
    (void)name;
}
STAND_IN int x1_sefLoadEffectCfName(int cf_id, char *effect_name) {
    (void)cf_id;
    (void)effect_name;
    return 0;
}
STAND_IN int x1_sefLoadMemoryEffectCfName(void *data, char *effect_name, int size) {
    (void)data;
    (void)effect_name;
    (void)size;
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
STAND_IN void x1_ACT_init(void) {}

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
NOT_REACHED(x1_ACT_setHumanHand)
NOT_REACHED(x1_ACT_setModelWrapper)
NOT_REACHED(x1_ACT_setMotion2)
NOT_REACHED(x1_ACT_updateMotion)
NOT_REACHED(x1_ACT_updateMotionLogic)
NOT_REACHED(x1_ACT_updateMotionShown)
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

STAND_IN void x1_LOG(const char *format, ...) {
    (void)format;
}

/* Which map directory MAP_getPath gives (main/game.c). */
STAND_IN unsigned char x1_UseTestPath;
STAND_IN unsigned char x1_UnduTest[0x100] __attribute__((aligned(16)));
STAND_IN unsigned char x1_UnduTemp[0x100] __attribute__((aligned(16)));
STAND_IN void x1_GameCfPlayerLoadResource(int use_cache) {
    (void)use_cache;
}
static StudioCamera test_camera;
STAND_IN StudioCamera *x1_xglStudioGetCamera2(int index) {
    (void)index;
    return &test_camera;
}
/* The shortest turn between two angles (main/near_dir.c). This stand-in is right for turns
 * of less than half a circle, which is all the test asks for. */
STAND_IN float x1_nearDir(float from, float to) {
    return to - from;
}
STAND_IN void x1_SPL_getValueXYZ(float *destination, void *spline, float frame) {
    (void)spline;
    (void)frame;
    destination[0] = destination[1] = destination[2] = 0.0f;
    not_reached(__func__);
}

STAND_IN void *x1_AdrsEnemyPreset;
STAND_IN int x1_Get_EffectCode(int attr) {
    (void)attr;
    not_reached(__func__);
    return 0;
}

/* ---- Direct access to the pack ---- */
static ZfsSystem *files;

static int round_up(int value, int unit) {
    return (value + unit - 1) & -unit;
}

static int pack_size(const char *path) {
    ZfsFile *file = zfs_open(files, path);
    int size;

    if (!file)
        return -1;
    size = (int)zfs_size(file);
    zfs_close(file);
    return size;
}

/* The bytes of a file of the pack, read without the game's file layer. Null when absent. */
static unsigned char *pack_read(const char *path, int *size) {
    ZfsFile *file = zfs_open(files, path);
    unsigned char *bytes;

    *size = -1;
    if (!file)
        return 0;
    *size = (int)zfs_size(file);
    bytes = malloc((size_t)*size + 4);
    if (zfs_read(file, 0, bytes, *size) != 0) {
        free(bytes);
        bytes = 0;
        *size = -1;
    }
    zfs_close(file);
    return bytes;
}

static unsigned int word_at(const unsigned char *bytes, int offset) {
    unsigned int word;

    memcpy(&word, bytes + offset, 4);
    return word;
}

static unsigned int live_blocks(void) {
    ZmemInfo info;

    zmem_info(&info);
    return info.live_blocks;
}

/* The files of one map, read from the pack. */
typedef struct MapFiles {
    char name[16];
    unsigned char *lex;
    unsigned char *xtx;
    unsigned char *id;
    unsigned char *think;
    int lex_size;
    int xtx_size;
    int id_size;
    int think_size;
} MapFiles;

static void map_files_read(MapFiles *map, const char *name, int think) {
    char path[128];

    memset(map, 0, sizeof(*map));
    snprintf(map->name, sizeof(map->name), "%s", name);
    snprintf(path, sizeof(path), "data\\map\\%s.lex", name);
    map->lex = pack_read(path, &map->lex_size);
    snprintf(path, sizeof(path), "data\\map\\%s.xtx", name);
    map->xtx = pack_read(path, &map->xtx_size);
    snprintf(path, sizeof(path), "data\\map\\%s.id", name);
    map->id = pack_read(path, &map->id_size);
    map->think_size = -1;
    if (think >= 0) {
        snprintf(path, sizeof(path), "data\\yamamoto\\think\\think%03d.bin", think);
        map->think = pack_read(path, &map->think_size);
    }
}

static void map_files_free(MapFiles *map) {
    free(map->lex);
    free(map->xtx);
    free(map->id);
    free(map->think);
}

/* The entrances of an .id file, read by the documented layout: the group table at the
 * offset in the word at 0x0C, 8 bytes per group, group 1 with its count at +2 and the
 * offset of its locators at +4. */
static int entrance_count(const MapFiles *map) {
    unsigned int groups = word_at(map->id, 0x0C);

    if (map->id[3] < 2)
        return 0;
    return map->id[groups + 8 + 2] | map->id[groups + 8 + 3] << 8;
}

static const float *entrance(const MapFiles *map, int index) {
    unsigned int groups = word_at(map->id, 0x0C);
    unsigned int locators = word_at(map->id, (int)groups + 8 + 4);

    return (const float *)(const void *)(map->id + locators + 16 * (unsigned int)index);
}

/* ---- The map table ---- */
static void test_table(void) {
    /* Named slots and names with a .lex file per group, from the table of the map
     * directory in the documentation. */
    static const int named[19] = {53, 25, 0, 1, 2, 8, 2, 48, 17, 19, 1, 9, 41, 24, 25, 12, 5, 14, 17};
    static const int with_files[19] = {39, 24, 0, 1, 2, 8, 1, 25, 17, 16, 1, 9, 30, 24, 20, 12, 5, 14, 0};
    static const int last_id[19] = {57,   131,  -1,   300,  401,  507,  601,  747,  818, 918,
                                    1000, 1108, 1240, 1323, 1424, 1511, 1606, 1713, 1821};
    char path[128];
    int group;
    int index;
    int slots = 0;
    int names = 0;

    for (group = 0; group < 19; group++) {
        int group_names = 0;
        int group_files = 0;

        for (index = 0; index < x1_maptbl[group].count; index++) {
            char *name = x1_MapGetName(group * MAP_GROUP_SIZE + index);

            CHECK(name == x1_maptbl[group].names[index]);
            if (name != 0 && name[0] != 0) {
                group_names++;
                snprintf(path, sizeof(path), "data\\map\\%s.lex", name);
                if (pack_size(path) > 0)
                    group_files++;
            }
        }
        slots += x1_maptbl[group].count;
        names += group_names;
        CHECK_INT(group_names, named[group]);
        CHECK_INT(group_files, with_files[group]);
        CHECK_INT(x1_maptbl[group].count - 1, last_id[group] < 0 ? -1 : last_id[group] - group * MAP_GROUP_SIZE);
        /* The slot behind the last one of a group has no name. */
        CHECK(x1_MapGetName(group * MAP_GROUP_SIZE + x1_maptbl[group].count) == 0);
    }
    CHECK_INT(slots, 344);
    CHECK_INT(names, 323);
    CHECK_INT(x1_maptbl[19].count, 0);

    CHECK_STR(x1_MapGetName(MAP_VOK21), "MC_VOK21");
    CHECK_STR(x1_MapGetName(MAP_KAS13), "MC_KAS13");
    CHECK_STR(x1_MapGetName(0), "araikabe");
    CHECK_STR(x1_MapGetName(15), "MC_BTL01");
    CHECK_STR(x1_MapGetName(16), "MC_VOK01");
    CHECK_STR(x1_MapGetName(46), "MC_ELS01");
    CHECK_STR(x1_MapGetName(100), "MC_ELS01");
    CHECK_STR(x1_MapGetName(1200), "MC_KAS01");
    CHECK(x1_MapGetName(200) == 0);
    CHECK(x1_MapGetName(1900) == 0);
    CHECK(x1_MapGetName(MAP_ID_LIMIT + 1) == 0);

    /* The current map stands for a negative number. */
    LOOP->map_number = MAP_KAS13;
    CHECK_STR(x1_MapGetName(-1), "MC_KAS13");
    CHECK_INT(x1_MapGetNo(), MAP_KAS13);
    LOOP->map_number = 0;

    x1_UseTestPath = 1;
    CHECK_STR(x1_MAP_getPath(), "data\\map\\test\\");
    x1_UseTestPath = 2;
    CHECK_STR(x1_MAP_getPath(), "data\\map\\check\\");
    x1_UseTestPath = 3;
    CHECK_STR(x1_MAP_getPath(), "data\\map\\");
    x1_MapInit();
    CHECK_INT(x1_UseTestPath, 0);
    CHECK_STR(x1_MAP_getPath(), "data\\map\\");
    printf("map table: %d slots, %d names\n", slots, names);
}

/* ---- A loaded map against its files ---- */

/* The block of the current map holds the files as they are in the pack. */
static void check_map_bytes(const MapFiles *map, const SubMapLoadState *block) {
    CHECK(block != 0);
    if (block == 0)
        return;
    CHECK(map->lex != 0 && block->lex_file != 0 && memcmp(block->lex_file, map->lex, (size_t)map->lex_size) == 0);
    if (map->xtx != 0) {
        CHECK(block->texture_file != 0 && memcmp(block->texture_file, map->xtx, (size_t)map->xtx_size) == 0);
    } else {
        CHECK(block->texture_file == 0);
    }
    if (map->id != 0) {
        CHECK(block->id_file != 0 && memcmp(block->id_file, map->id, (size_t)map->id_size) == 0);
    } else {
        CHECK(block->id_file == 0);
    }
    if (map->think != 0) {
        CHECK(block->think_file != 0 && memcmp(block->think_file, map->think, (size_t)map->think_size) == 0);
    } else {
        CHECK(block->think_file == 0);
    }
}

/* What MapReset has to leave behind for the map: the block's parts, the collision file
 * installed in the collision module, the culling and think calls, the reset draw state. */
static void check_current_map(const MapFiles *map, int map_id, int slot) {
    SubMapLoadState *block = x1_MapGetResource();
    int row;
    int column;
    int count;
    int i;
    int used;

    CHECK_INT(x1_MapGetNo(), map_id);
    CHECK_STR(x1_MapGetName(-1), map->name);
    CHECK(block != 0 && block == LOOP->map);
    CHECK(block == (SubMapLoadState *)x1_GameResource[slot].address);
    CHECK_INT(x1_GameResource[slot].state, RES_TYPE_MAP);
    CHECK_INT(x1_GameResource[slot].handle, map_id);
    used = MAP_HEADER + round_up(map->lex_size, 16);
    if (map->xtx_size > 0)
        used += round_up(map->xtx_size, 16);
    if (map->id_size > 0)
        used += round_up(map->id_size, 16);
    if (map->think_size > 0)
        used += round_up(round_up(map->think_size, 2048), 16);
    CHECK_INT(x1_GameResource[slot].size, round_up(used, 64));
    if (block == 0)
        return;
    check_map_bytes(map, block);

    /* The placement is the unit matrix in the block's own storage. */
    CHECK(block->matrix == block->matrix_storage);
    for (row = 0; row < 4; row++)
        for (column = 0; column < 4; column++)
            CHECK(block->matrix[row][column] == (row == column ? 1.0f : 0.0f));

    /* The model: the documented header fields of the file in memory. */
    {
        NmlModel *model = block->lex_file;

        CHECK(memcmp(block->lex_file, "lex", 4) == 0);
        CHECK(((const char *)block->lex_file)[0x10] == '/');
        CHECK(strcasecmp((const char *)block->lex_file + 0x11, map->name) == 0);
        CHECK_INT(model->partCount, (int)word_at(map->lex, 0x40));
        CHECK_INT(model->weightedMatrixOffset, (int)word_at(map->lex, 0x50));
        CHECK(model->partCount >= 1 && model->partCount <= 935);
        CHECK(model->weightedMatrixOffset + model->partCount * 64 <= map->lex_size);
    }

    /* MapReset: the model went to the culling module, the think file to the battle data. */
    CHECK(culling_map == block->lex_file);
    CHECK_INT(think_map, map_id);
    CHECK(think_data == block->think_file);
    CHECK((LOOP->camera_flags & 0x80) != 0);
    CHECK((LOOP->flags & 0x30) == 0x30);
    CHECK_INT(LOOP->render_level, 0);
    CHECK_INT(LOOP->bg_clip, 0);
    CHECK(LOOP->map_color.x == 1.0f && LOOP->map_color.y == 1.0f && LOOP->map_color.z == 1.0f &&
          LOOP->map_color.w == 1.0f);

    /* The collision module answers from this map's .id file: every entrance that the file
     * holds comes back as the locator at its place in the block, with the file's values,
     * and the floor under it is the floor of this map. */
    count = map->id != 0 ? entrance_count(map) : 0;
    CHECK(map->id == 0 || count > 0);
    for (i = 0; i < count; i++) {
        const float *expected = entrance(map, i);
        LayoutHeader *header = x1_UnduDataGetHeader(0x201, 0x8000u + (unsigned int)i);

        CHECK(header != 0);
        if (header == 0)
            continue;
        CHECK((const unsigned char *)header ==
              (const unsigned char *)block->id_file + ((const unsigned char *)expected - map->id));
        CHECK(memcmp(header, expected, 16) == 0);
    }
    CHECK(x1_UnduDataGetHeader(0x201, 0x8000u + (unsigned int)count) == 0);
    /* The files are still what the pack holds after the collision module took the .id. */
    check_map_bytes(map, block);
}

/* A frame of the map draw: the calls of the original in their order. */
static void check_map_draw(const MapFiles *map) {
    SubMapLoadState *block = x1_MapGetResource();
    static const int clip0[] = {CALL_SET_LIGHT,        CALL_SET_TEXTURE, CALL_SET_MAP_ENTRY, CALL_SET_MUL_COLOR,
                                CALL_SET_RENDER_LEVEL, CALL_SET_PLACE,   CALL_SET_CLIP,      CALL_ENTRY};
    int lights = light_matrix_calls;
    int i;
    int row;
    int column;

    call_count = 0;
    LOOP->kind = 0;
    LOOP->render_level = 3;
    LOOP->map_color.x = 0.5f;
    x1_MapDraw();
    CHECK_INT(light_matrix_calls, lights + 1);
    CHECK_INT(call_count, map->xtx != 0 ? 8 : 7);
    if (call_count == 8) {
        for (i = 0; i < 8; i++)
            CHECK_INT(calls[i].kind, clip0[i]);
        CHECK(calls[0].pointer == &test_light.color_modifier_matrix);
        CHECK(calls[0].second == &test_light.normal_matrix);
        CHECK(calls[1].pointer == block->texture_file);
        CHECK(calls[3].values[0] == 0.5f && calls[3].values[1] == 1.0f && calls[3].values[2] == 1.0f &&
              calls[3].values[3] == 1.0f);
        CHECK_INT(calls[4].integer, 3);
        CHECK(calls[5].pointer == block->matrix);
        for (row = 0; row < 4; row++)
            for (column = 0; column < 4; column++)
                CHECK(calls[5].matrix[row][column] == (row == column ? 1.0f : 0.0f));
        CHECK_INT(calls[6].integer, 2);
        CHECK(calls[7].pointer == block->lex_file);
    }
    LOOP->render_level = 0;
    LOOP->map_color.x = 1.0f;

    /* The clip mode selects the other clip, and exactly one model is entered per frame. */
    call_count = 0;
    LOOP->bg_clip = 1;
    x1_MapDraw();
    CHECK_INT(calls[call_count - 2].kind, CALL_SET_CLIP);
    CHECK_INT(calls[call_count - 2].integer, 1);
    CHECK_INT(calls[call_count - 1].kind, CALL_ENTRY);
    LOOP->bg_clip = 0;

    /* Draw mode 2 takes the two change flags back, one per frame. */
    LOOP->kind = 2;
    LOOP->flags |= 0x30;
    x1_MapDraw();
    CHECK((LOOP->flags & 0x30) == 0x20);
    x1_MapDraw();
    CHECK((LOOP->flags & 0x30) == 0);
    x1_MapDraw();
    CHECK((LOOP->flags & 0x30) == 0);
    LOOP->kind = 0;
    check_map_bytes(map, block);
}

/* ---- Loading ---- */
static void test_first_field(void) {
    MapFiles map;
    unsigned int blocks;
    int script_size;
    unsigned char *script;
    int slot = -1;
    int i;
    int entrances;
    Actor *player = calloc(1, sizeof(Actor));

    think_number = -1;
    map_files_read(&map, "MC_VOK21", think_number);
    CHECK(map.lex != 0 && map.xtx != 0 && map.id != 0);

    /* The scene names the map in its resource script. */
    script = pack_read("data\\scene\\ev1900.txt", &script_size);
    CHECK(script != 0 && script_size > 4 && memcmp(script, "#scn", 4) == 0);
    CHECK(script != 0 && strstr((const char *)script, "loadmap\t\tMC_VOK21") != 0);
    free(script);

    x1_GameResourceInit(0, AREA);
    blocks = live_blocks();
    memset(&x1_GameLoopState, 0, offsetof(GameLoopState, restoreKind));
    LOOP->controlled_actor = player;
    x1_tsk.state = 0;
    culling_calls = 0;
    think_calls = 0;
    map_last_init_calls = 0;
    flip_captures = 0;
    fade_in_cancels = 0;
    fade_out_cancels = 0;
    script_exec_calls = 0;

    /* The scene loader: the game's own entry for a scene's resources. */
    x1_GameResourceLoad(FIRST_FIELD_SCENE);
    for (i = 0; i < GAME_RESOURCE_COUNT; i++)
        if (x1_GameResource[i].state == RES_TYPE_MAP && x1_GameResource[i].handle == MAP_VOK21)
            slot = i;
    CHECK(slot >= 0);
    CHECK(live_blocks() > blocks);
    printf("scene ev1900: map MC_VOK21 in slot %d, script \"%s\"\n", slot, script_loaded);
    if (slot >= 0) {
        check_current_map(&map, MAP_VOK21, slot);
        CHECK_INT(culling_calls, 1);
        CHECK_INT(think_calls, 1);
        CHECK_INT(map_last_init_calls, 1);
        /* The load command starts the change fade: the picture is kept, the fade level is
         * full and the fade is the renderer's fourth final callback. */
        CHECK_INT(flip_captures, 1);
        CHECK_INT(x1_tsk.state, 0x80);
        CHECK(x1_sRender.final_packet_callback[3] != 0);
        CHECK_INT(fade_in_cancels, 5);
        CHECK_INT(fade_out_cancels, 5);
        check_map_draw(&map);

        /* The fade: 32 frames from 0x80 in steps of 4, then the callback is gone. */
        back_buffer_signals = 0;
        for (i = 0; i < 31; i++) {
            x1_sRender.final_packet_callback[3](0);
            CHECK_INT(x1_tsk.state, 0x80 - 4 * (i + 1));
            CHECK(x1_sRender.final_packet_callback[3] != 0);
        }
        x1_sRender.final_packet_callback[3](0);
        CHECK_INT(x1_tsk.state, 0);
        CHECK(x1_sRender.final_packet_callback[3] == 0);
        CHECK_INT(back_buffer_signals, 32);

        /* While the fade countdown of the game loop runs, a change starts no fade. */
        LOOP->frame_countdown = 3;
        x1_MapChangeFadeSet();
        CHECK_INT(flip_captures, 1);
        CHECK(x1_sRender.final_packet_callback[3] == 0);
        LOOP->frame_countdown = 0;

        /* Runtime.setMap: the map of a slot becomes current again and the player goes to
         * an entrance. Every entrance of the file is tried. */
        entrances = entrance_count(&map);
        for (i = 0; i < entrances; i++) {
            const float *locator = entrance(&map, i);
            float height;

            LOOP->map = 0;
            LOOP->map_number = 0;
            x1_MapChangeResource(slot, i);
            CHECK_INT(x1_MapGetNo(), MAP_VOK21);
            CHECK(x1_MapGetResource() == (SubMapLoadState *)x1_GameResource[slot].address);
            CHECK_INT(LOOP->entrance, i);
            CHECK(player->position.x == locator[0] && player->position.y == locator[1] &&
                  player->position.z == locator[2]);
            CHECK(player->rotation.y == locator[3] && player->target_angle == locator[3]);
            /* The floor of the installed collision file lies under the entrance. */
            height = x1_UnduGet(locator[0], locator[2]);
            if (i == 0)
                printf("MC_VOK21: %d entrances, entrance 0 at (%g, %g, %g) yaw %g, floor %g\n", entrances, locator[0],
                       locator[1], locator[2], locator[3], height);
            CHECK(height != GROUND_HEIGHT_NONE);
        }
        CHECK_INT(flip_captures, 1 + entrances);
        x1_sRender.final_packet_callback[3] = 0;
        x1_tsk.state = 0;
        /* A slot that holds no map changes nothing. */
        x1_MapChangeResource(GAME_RESOURCE_COUNT - 1, 0);
        CHECK_INT(x1_MapGetNo(), MAP_VOK21);
        check_current_map(&map, MAP_VOK21, slot);
    }

    /* Unloading: the reset of the table frees every block of the scene. */
    x1_UnduInit(0);
    x1_GameResourceReset(0);
    CHECK_INT(live_blocks(), blocks);
    LOOP->map = 0;
    LOOP->controlled_actor = 0;
    free(player);
    map_files_free(&map);
}

static void test_large_map(void) {
    MapFiles map;
    unsigned int blocks;
    int slot = -1;
    int i;

    /* A think file for this map, so that the block has all four files. */
    think_number = 1;
    map_files_read(&map, "MC_KAS13", think_number);
    CHECK(map.lex != 0 && map.think != 0);
    printf("MC_KAS13: lex %d, xtx %d, id %d, think %d bytes\n", map.lex_size, map.xtx_size, map.id_size,
           map.think_size);

    x1_GameResourceInit(0, AREA);
    blocks = live_blocks();
    memset(&x1_GameLoopState, 0, offsetof(GameLoopState, restoreKind));
    culling_calls = 0;
    think_calls = 0;
    map_last_init_calls = 0;
    flip_captures = 0;

    /* The map change with its fade (the loader task and Runtime.setLocation). */
    x1_MapChange(MAP_KAS13);
    for (i = 0; i < GAME_RESOURCE_COUNT; i++)
        if (x1_GameResource[i].state == RES_TYPE_MAP)
            slot = i;
    CHECK_INT(slot, 0);
    CHECK_INT(live_blocks(), blocks + 1);
    CHECK_INT(flip_captures, 1);
    CHECK_INT(x1_tsk.state, 0x80);
    if (slot == 0) {
        check_current_map(&map, MAP_KAS13, 0);
        CHECK_INT(culling_calls, 1);
        CHECK_INT(think_calls, 1);
        CHECK_INT(map_last_init_calls, 1);
        check_map_draw(&map);
    }
    x1_sRender.final_packet_callback[3] = 0;
    x1_tsk.state = 0;

    /* The same map again without the fade: the table finds it and loads nothing. */
    x1_MapChange2(MAP_KAS13);
    CHECK_INT(live_blocks(), blocks + 1);
    CHECK_INT(flip_captures, 1);
    CHECK_INT(culling_calls, 2);
    CHECK(x1_MapGetResource() == (SubMapLoadState *)x1_GameResource[0].address);

    /* An id outside the table is ignored. */
    x1_MapChange2(MAP_ID_LIMIT);
    x1_MapChange2(-1);
    CHECK_INT(x1_MapGetNo(), MAP_KAS13);
    CHECK_INT(culling_calls, 2);

    /* A second map beside it: the first field map, which becomes current. */
    think_number = -1;
    {
        MapFiles second;

        map_files_read(&second, "MC_VOK21", -1);
        x1_MapChange2(MAP_VOK21);
        CHECK_INT(live_blocks(), blocks + 2);
        check_current_map(&second, MAP_VOK21, 1);
        /* The first block is untouched by the load of the second. */
        check_map_bytes(&map, (SubMapLoadState *)x1_GameResource[0].address);
        map_files_free(&second);
    }

    x1_UnduInit(0);
    x1_GameResourceReset(0);
    CHECK_INT(live_blocks(), blocks);
    LOOP->map = 0;

    /* A map without a resource draws nothing, and its reset installs nothing. */
    call_count = 0;
    x1_MapDraw();
    CHECK_INT(call_count, 0);
    culling_calls = 0;
    think_calls = 0;
    x1_MapReset();
    CHECK_INT(culling_calls, 0);
    CHECK_INT(think_calls, 0);
    CHECK(x1_UnduDataGetHeader(0x201, 0x8000) == 0);
    map_files_free(&map);
}

/* ---- Map units ---- */

/* The view through which the Unit.move natives fill the movement channel (main/unit.c). */
typedef struct NativeMoveChannel {
    void *source;
    int frames;
    unsigned char unmodeled_08[0x20 - 0x08];
    float target_x;
    unsigned char unmodeled_24[0x28 - 0x24];
    float target_z;
    float step;
} NativeMoveChannel;

static int group_calls;
static int *group_flags[4];
static void note_group(int *flags) {
    if (group_calls < 4)
        group_flags[group_calls] = flags;
    group_calls++;
}

static int draw_hook_calls;
static void draw_hook(MapUnitRecord *unit) {
    (void)unit;
    draw_hook_calls++;
}

static void test_units(void) {
    MapFiles map;
    MapUnitRecord *unit;
    MapUnitRecord *other;
    UnitSequenceEntry *sequence;
    SubMapLoadState *block;
    unsigned int blocks;
    int i;
    int free_units;

    /* A record holds real pointers and is larger than the original's 0x300 bytes. The model
     * draw record has to fit where the unit keeps it. */
    CHECK(sizeof(MapUnitRecord) >= 0x300);
    CHECK_INT(sizeof(x1_MapUnit) / sizeof(x1_MapUnit[0]), 64);
    if (sizeof(MdlHandle) > sizeof(x1_MapUnit[0].modelBlock))
        printf("note: the model draw record (%zu bytes) is larger than the unit's place for it (%zu bytes)\n",
               sizeof(MdlHandle), sizeof(x1_MapUnit[0].modelBlock));

    memset(x1_MapUnit, 0x5A, sizeof(x1_MapUnit));
    for (i = 0; i < MAP_UNIT_COUNT; i++) {
        x1_MapUnit[i].parent_peer = 0;
        x1_MapUnit[i].sequence = 0;
    }
    x1_MAP_initUnit();
    free_units = 0;
    for (i = 0; i < MAP_UNIT_COUNT; i++) {
        unit = &x1_MapUnit[i];
        if (unit->serial == -1)
            free_units++;
        CHECK(unit->flags == 0 && unit->update == 0 && unit->draw == 0 && unit->typeUpdate == 0);
        CHECK(unit->scale.x == 1.0f && unit->scale.y == 1.0f && unit->scale.z == 1.0f && unit->scale.w == 1.0f);
        CHECK(unit->position.x == 0.0f && unit->position.y == 0.0f && unit->position.z == 0.0f &&
              unit->position.w == 1.0f);
        CHECK(unit->modelPosition[3] == 1.0f && unit->resourceModel == 0 && unit->model == 0);
        CHECK(unit->render_command == 0 && unit->filter_mode == 0 && unit->sort_offset == 0);
        CHECK(unit->texMapMode == 0 && unit->texMapSize == 16 && unit->texMapWeight == 0.5f);
        CHECK(unit->shadow_map_count == 0 && unit->parent == 0 && unit->modelState == 0);
        CHECK(unit->effectCf[0] == 0 && unit->effectCf[1] == 0 && unit->effectCf[2] == 0);
    }
    CHECK_INT(free_units, 64);

    x1_MAP_initUnitSequance();
    for (i = 0; i < MAP_UNIT_COUNT; i++) {
        CHECK(x1_MapUnit[i].update == x1_MAP_updateUnitDefault);
        CHECK(x1_unitSequence[i].state == 0 && x1_unitSequence[i].flags == 0 && x1_unitSequence[i].mode == 0);
        CHECK(x1_unitSequence[i].transSequence == 0 && x1_unitSequence[i].scaleSequence == 0);
    }

    /* No unit draws or updates while all are free. */
    call_count = 0;
    x1_MAP_drawUnit();
    x1_MAP_updateUnit();
    CHECK_INT(call_count, 0);

    /* Creation: the first free slot, or the slot that the caller names. */
    unit = x1_MAP_createUnitPeer(-1, UNIT_MODEL);
    CHECK(unit == &x1_MapUnit[0]);
    /* Neither the reset of the records nor the creation touches the rotation. */
    CHECK(memcmp(&unit->rotation.x, "ZZZZ", 4) == 0);
    memset(&unit->rotation, 0, sizeof(unit->rotation));
    CHECK_INT(unit->slot, 0);
    CHECK_INT(unit->serial, UNIT_MODEL);
    CHECK_INT(unit->motion_mask, 0x1ff);
    CHECK(unit->update == 0 && unit->typeUpdate == 0 && unit->draw == 0);
    CHECK(unit->signal == 0 && unit->sequence == 0 && unit->sequenceNo == 0);
    CHECK(mapUnitAnim(unit)->speed == 0.033333335f);
    sequence = &x1_unitSequence[0];
    CHECK_INT(*mapSequenceGroup(sequence), -1);
    CHECK(sequence->pivot_x == 0.0f && *mapSequencePivotW(sequence) == 1.0f);
    CHECK(sequence->axis_x == 1.0f && sequence->axis_y == 0.0f && sequence->axis_w == 1.0f);

    other = x1_MAP_createUnit(5, 0x6025);
    CHECK(other == &x1_MapUnit[5]);
    CHECK_INT(other->slot, 5);
    CHECK(other->typeUpdate == x1_unit6003_update);
    other = x1_MAP_createUnit(-1, 7);
    CHECK(other == &x1_MapUnit[1]);
    for (i = 0; i < 61; i++)
        CHECK(x1_MAP_createUnit(-1, 100 + i) != 0);
    CHECK(x1_MAP_createUnit(-1, 999) == 0);
    for (i = 1; i < MAP_UNIT_COUNT; i++)
        x1_MapUnit[i].serial = -1;

    /* Groups: the callback gets the flags of the units of a group. */
    *mapSequenceGroup(&x1_unitSequence[3]) = 9;
    *mapSequenceGroup(&x1_unitSequence[40]) = 9;
    group_calls = 0;
    CHECK_INT(x1_MAP_callUnitGroup(9, note_group), 0);
    CHECK_INT(group_calls, 2);
    CHECK(group_flags[0] == (int *)&x1_MapUnit[3].flags && group_flags[1] == (int *)&x1_MapUnit[40].flags);
    *mapSequenceGroup(&x1_unitSequence[3]) = -1;
    *mapSequenceGroup(&x1_unitSequence[40]) = -1;

    /* The unit's model through the resource table, with a map loaded for the floor. */
    think_number = -1;
    map_files_read(&map, "MC_VOK21", -1);
    x1_GameResourceInit(0, AREA);
    blocks = live_blocks();
    memset(&x1_GameLoopState, 0, offsetof(GameLoopState, restoreKind));
    x1_MapChange2(MAP_VOK21);
    block = x1_MapGetResource();
    CHECK(block != 0);

    CHECK_INT(x1_MAP_loadUnitResource(unit, UNIT_MODEL), 0);
    CHECK_INT(x1_GameResource[1].state, RES_TYPE_MODEL_NO_JOINTS);
    CHECK_INT(x1_GameResource[1].handle, UNIT_MODEL);
    CHECK(unit->model != 0 && unit->resourceModel == unit->model);
    if (unit->model != 0) {
        ResourceFileSet *set = (ResourceFileSet *)x1_GameResource[1].address;
        MdlHandle *handle = (MdlHandle *)unit->modelBlock;

        CHECK(unit->model == set->first_file);
        CHECK(unit->resourceStatus == (const char *)set->second_file);
        CHECK(memcmp(unit->model, "lex", 4) == 0);
        CHECK(handle->entry == unit->model);
        CHECK(handle->visibleParts[0] == 0xffffffffu);
        printf("unit model 0x%04X: %d parts, texture set %s\n", UNIT_MODEL, ((NmlModel *)unit->model)->partCount,
               unit->resourceStatus != 0 ? "present" : "absent");
    }

    /* The default draw of a unit: the place from position, rotation and scale. */
    unit->position.x = 3.0f;
    unit->position.y = 4.0f;
    unit->position.z = 5.0f;
    unit->scale.x = 2.0f;
    unit->render_command = 6;
    unit->sort_offset = 7;
    unit->draw = draw_hook;
    unit->shadow_map_count = 0;
    call_count = 0;
    parts_visible_calls = 0;
    draw_hook_calls = 0;
    x1_MAP_drawUnit();
    CHECK_INT(draw_hook_calls, 1);
    CHECK(parts_visible_calls > 0);
    {
        int at = 0;

        if (unit->resourceStatus != 0) {
            CHECK_INT(calls[at].kind, CALL_SET_TEXTURE);
            CHECK(calls[at].pointer == unit->resourceStatus);
            at++;
        }
        CHECK_INT(calls[at].kind, CALL_SET_PLACE);
        CHECK(calls[at].matrix[3][0] == 3.0f && calls[at].matrix[3][1] == 4.0f && calls[at].matrix[3][2] == 5.0f);
        CHECK_NEAR(calls[at].matrix[0][0], 2.0f, 1e-6);
        CHECK_NEAR(calls[at].matrix[1][1], 1.0f, 1e-6);
        at++;
        CHECK_INT(calls[at].kind, CALL_SET_RENDER_LEVEL);
        CHECK_INT(calls[at].integer, 6);
        at++;
        CHECK_INT(calls[at].kind, CALL_SET_SORT_OFFSET);
        CHECK(calls[at].values[0] == 7.0f);
        at++;
        CHECK_INT(calls[at].kind, CALL_ENTRY);
        CHECK(calls[at].pointer == unit->model);
        at++;
        CHECK_INT(calls[at].kind, CALL_GET_GBL_POSITION);
        CHECK(calls[at].pointer == &unit->globalPosition);
        at++;
        CHECK_INT(call_count, at);
        CHECK(unit->globalPosition.x == 11.0f);
    }

    /* Clip, shadow parts, a texture map mode, a filter and the shadow map entry. */
    unit->flags |= 0x40 | 0x20;
    unit->shadow_map_count = 2;
    unit->shadow_map_ids[0] = 21;
    unit->shadow_map_ids[1] = 22;
    unit->texMapMode = 6;
    unit->filter_mode = 2;
    unit->transparency = 0.25f;
    unit->filterStart = 1.0f;
    unit->filterEnd = 2.0f;
    unit->reflTransparency = 0.75f;
    call_count = 0;
    x1_MAP_drawUnitAt(unit);
    {
        static const int expected[] = {CALL_SET_PLACE,
                                       CALL_SET_RENDER_LEVEL,
                                       CALL_SET_SORT_OFFSET,
                                       CALL_SET_CLIP,
                                       CALL_SET_MAP_SHADOW_PARTS,
                                       CALL_SET_MAP_SHADOW_PARTS,
                                       CALL_SET_TEX_MAP,
                                       CALL_SET_TOUMEI,
                                       CALL_SET_ZWRITE,
                                       CALL_SET_STENCIL,
                                       CALL_SET_FILTER,
                                       CALL_SET_TRANSPARENCY,
                                       CALL_SET_REFL_TRANSPARENCY,
                                       CALL_SET_SHADOW_MAP_ENTRY,
                                       CALL_ENTRY,
                                       CALL_GET_GBL_POSITION};
        int at = unit->resourceStatus != 0 ? 1 : 0;

        CHECK_INT(call_count, at + 16);
        for (i = 0; i < 16 && at + i < call_count; i++)
            CHECK_INT(calls[at + i].kind, expected[i]);
        CHECK_INT(calls[at + 3].integer, 1);
        CHECK_INT(calls[at + 4].integer, 21);
        CHECK_INT(calls[at + 5].integer, 22);
        CHECK_INT(calls[at + 6].integer, 0x40003);
        CHECK(calls[at + 6].values[0] == 16.0f && calls[at + 6].values[1] == 0.5f);
        CHECK_INT(calls[at + 10].integer, 2);
        CHECK(calls[at + 10].values[0] == 1.0f && calls[at + 10].values[1] == 2.0f);
        CHECK(calls[at + 11].values[0] == 0.25f && calls[at + 12].values[0] == 0.75f);
    }
    /* A hidden unit enters no model and still runs its own draw. */
    unit->flags = 4;
    call_count = 0;
    draw_hook_calls = 0;
    x1_MAP_drawUnitAt(unit);
    CHECK_INT(call_count, 0);
    CHECK_INT(draw_hook_calls, 1);
    unit->flags = 0;
    unit->draw = 0;
    unit->filter_mode = 0;
    unit->texMapMode = 0;
    unit->shadow_map_count = 0;

    /* A unit on a joint of an actor: the joint matrix, without its fourth column, times
     * the unit's own place. */
    {
        Actor *actor = calloc(1, sizeof(Actor));
        Matrix4 *joints = calloc(4, sizeof(Matrix4));
        int at;

        for (i = 0; i < 4; i++) {
            joints[i][0][0] = joints[i][1][1] = joints[i][2][2] = joints[i][3][3] = 1.0f;
            joints[i][3][0] = 100.0f * (float)i;
            joints[i][0][3] = 9.0f;
        }
        actor->jointMatrices = joints;
        unit->scale.x = 1.0f;
        unit->parent_peer = actor;
        unit->parentMatrixIndex = 0x8000 | 2;
        call_count = 0;
        x1_MAP_drawUnitAt(unit);
        at = unit->resourceStatus != 0 ? 1 : 0;
        CHECK_INT(calls[at].kind, CALL_SET_PLACE);
        CHECK_NEAR(calls[at].matrix[3][0], 203.0f, 1e-4);
        CHECK_NEAR(calls[at].matrix[3][1], 4.0f, 1e-4);
        CHECK_NEAR(calls[at].matrix[0][3], 0.0f, 1e-6);
        /* Without the joint flag the root matrix comes first. */
        unit->parentMatrixIndex = 3;
        joints[0][3][2] = 1000.0f;
        call_count = 0;
        x1_MAP_drawUnitAt(unit);
        CHECK_NEAR(calls[at].matrix[3][0], 303.0f, 1e-4);
        CHECK_NEAR(calls[at].matrix[3][2], 1005.0f, 1e-3);
        /* On a hidden actor whose pose stopped early the root counts as the identity: the unit goes away with
         * its holder. Shown again before the next pose, or hidden after this one, the two stay where they are. */
        for (i = 0; i < 4; i++) {
            actor->flags = (i & 1) ? ACTOR_FLAG_HIDDEN : 0;
            actor->jointProducer.pending_output = (i & 2) ? 0x244 : 0;
            call_count = 0;
            x1_MAP_drawUnitAt(unit);
            CHECK_NEAR(calls[at].matrix[3][0], 303.0f, 1e-4);
            CHECK_NEAR(calls[at].matrix[3][2], i == 3 ? 5.0f : 1005.0f, 1e-3);
        }
        actor->flags = 0;
        actor->jointProducer.pending_output = 0;
        unit->parent_peer = 0;
        unit->parentMatrixIndex = 0;
        free(joints);
        free(actor);
    }

    /* The default update keeps a unit with the follow flag on the floor of the map. */
    if (map.id != 0 && entrance_count(&map) > 0) {
        const float *locator = entrance(&map, 0);
        float floor = x1_UnduGet(locator[0], locator[2]);
        MapPosition point = {locator[0], 55.0f, locator[2]};

        CHECK(floor != GROUND_HEIGHT_NONE);
        x1_MAP_getHeight(&point);
        CHECK(point.y == floor);
        point.x = 1.0e6f;
        point.y = 55.0f;
        x1_MAP_getHeight(&point);
        CHECK(point.y == 55.0f);

        unit->position.x = locator[0];
        unit->position.y = floor + 50.0f;
        unit->position.z = locator[2];
        unit->flags = 0;
        x1_MAP_updateUnitDefault(unit);
        CHECK(unit->position.y == floor + 50.0f);
        unit->flags = 0x100;
        x1_MAP_updateUnitDefault(unit);
        CHECK(unit->position.y == floor);
        CHECK(unit->matrix[3][0] == locator[0] && unit->matrix[3][1] == floor && unit->matrix[3][2] == locator[2]);
        unit->flags = 0;
    }

    /* A walk to a point, filled in as the Unit.move native does: 10 frames to (13, 4). */
    {
        NativeMoveChannel *channel = (NativeMoveChannel *)&sequence->trans;
        int frames = 0;

        unit->position.x = 3.0f;
        unit->position.y = 0.0f;
        unit->position.z = 4.0f;
        unit->rotation.y = 0.0f;
        unit->flags = 2;
        sequence->flags = 0;
        sequence->state = 1;
        sequence->transSequence = x1_SEQ_moveUnitXZ;
        channel->frames = 10;
        channel->target_x = 13.0f;
        channel->target_z = 4.0f;
        unit->update = x1_MAP_updateUnitSequence;
        while (sequence->state != 0 && frames < 100) {
            x1_MAP_updateUnit();
            frames++;
            if (frames == 1) {
                CHECK_NEAR(channel->step, 1.0f, 1e-5);
                CHECK_NEAR(unit->position.x, 4.0f, 1e-4);
                CHECK_NEAR(unit->rotation.y, 1.5707964f, 1e-4);
            }
        }
        /* The walk ends on the frame that begins within one step of the target and moves on
         * that frame too, as the original does. */
        printf("walk of 10 units in 10 frames: step %.9g, %d frames, ends at x %.9g\n", channel->step, frames,
               unit->position.x);
        CHECK(frames >= 9 && frames <= 11);
        CHECK_NEAR(unit->position.x, 13.0f, 1.01);
        CHECK_NEAR(unit->position.z, 4.0f, 1e-3);
        CHECK((unit->flags & 2) == 0);
        CHECK(sequence->transSequence == 0 && sequence->flags == 0);
        CHECK_NEAR(unit->matrix[3][0], unit->position.x, 1e-6);
    }

    /* A turn and a scale by their channels: 8 frames each. */
    {
        UnitRotChannel *turn = &sequence->rotation;
        UnitScaleChannel *scale = &sequence->scale;
        int frames = 0;

        unit->rotation.y = 0.0f;
        unit->scale.x = 1.0f;
        sequence->flags = 0;
        sequence->state = 4 | 0x20;
        sequence->rotateSequence = x1_SEQ_rotateUnit;
        sequence->scaleSequence = x1_SEQ_scaleUnit;
        turn->flags = 0;
        turn->frames[1] = 8;
        turn->target[1] = 0.8f;
        scale->frames[0] = 8;
        scale->target[0] = 3.0f;
        while (sequence->state != 0 && frames < 100) {
            x1_MAP_updateUnit();
            frames++;
            if (frames == 4) {
                CHECK_NEAR(unit->rotation.y, 0.4f, 1e-4);
                CHECK_NEAR(unit->scale.x, 2.0f, 1e-4);
            }
        }
        CHECK(frames >= 8 && frames <= 9);
        CHECK(unit->rotation.y == 0.8f);
        CHECK(unit->scale.x == 3.0f);
        CHECK(sequence->rotateSequence == 0 && sequence->scaleSequence == 0);
        unit->scale.x = 1.0f;
        unit->rotation.y = 0.0f;
    }

    /* A unit that stands for a part of the map: its matrix goes into the part's slot of
     * the map model, and nothing else in the model changes. */
    if (block != 0 && block->lex_file != 0) {
        NmlModel *model = block->lex_file;
        int part = model->partCount - 1;
        size_t at = (size_t)model->weightedMatrixOffset + (size_t)part * 64;
        Matrix4 written;
        unsigned char *copy = malloc((size_t)map.lex_size);

        other = x1_MAP_createUnitPeer(-1, part);
        CHECK(other == &x1_MapUnit[1]);
        memset(&other->rotation, 0, sizeof(other->rotation));
        other->resourceModel = 0;
        other->position.x = 1.5f;
        other->position.y = 2.5f;
        other->position.z = 3.5f;
        other->flags = 0;
        x1_MAP_updateUnitPartsSequence(other);
        memcpy(written, (unsigned char *)block->lex_file + at, 64);
        CHECK(written[3][0] == 1.5f && written[3][1] == 2.5f && written[3][2] == 3.5f && written[0][0] == 1.0f);
        memcpy(copy, block->lex_file, (size_t)map.lex_size);
        memcpy(copy + at, map.lex + at, 64);
        CHECK(memcmp(copy, map.lex, (size_t)map.lex_size) == 0);
        /* A part number past the model's parts writes nothing. */
        memcpy((unsigned char *)block->lex_file + at, map.lex + at, 64);
        other->partIndex = (short)model->partCount;
        x1_MAP_updateUnitPartsSequence(other);
        CHECK(memcmp(block->lex_file, map.lex, (size_t)map.lex_size) == 0);
        /* A unit with a model of its own writes nothing either. */
        other->partIndex = (short)part;
        other->resourceModel = unit->model;
        x1_MAP_updateUnitPartsSequence(other);
        CHECK(memcmp(block->lex_file, map.lex, (size_t)map.lex_size) == 0);
        other->serial = -1;
        free(copy);
    }

    /* The end of the scene: the units are free again and the table is empty. */
    x1_MAP_initUnit();
    for (i = 0; i < MAP_UNIT_COUNT; i++)
        CHECK(x1_MapUnit[i].serial == -1 && x1_MapUnit[i].model == 0);
    x1_UnduInit(0);
    x1_GameResourceReset(0);
    CHECK_INT(live_blocks(), blocks);
    LOOP->map = 0;
    map_files_free(&map);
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
    /* The battle overlay is resident during field play: the map code calls its think data. */
    x1_overlay_load(1);
    test_table();
    test_first_field();
    test_large_map();
    test_units();
    x1_GameResourceInit(0, AREA);
    x1_resource_mem_close();
    zrt_coop_request_exit(0);
}

int main(void) {
    FILE *probe;
    ZmemInfo info;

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

    x1_files_set_system(files);
    x1_overlay_init();
    x1_xglCdInitial();
    x1_xglThreadInitial();
    x1_xglThreadRotate();

    zmem_info(&info);
    CHECK_INT(info.live_blocks, 0);
    printf("%d checks, %d failures, %u limit events\n", checks, failures, x1_resource_limit_count());
    return failures ? 1 : 0;
}
