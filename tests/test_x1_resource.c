/* The game's resource system against the converted pack: resource ids and paths, the
 * resource table on allocations, resets, the scene archive reader, a scene resource script,
 * the checks that stand for the original's fixed sizes, resource arenas and model handles.
 *
 * The expected values come from the original code of main/res_get_path.c and from the
 * layouts in documentation/architecture/files-and-resources.md:
 *   - a model block is a 16-byte header and its .lex, .xtx and .jnt files, each rounded up
 *     to 16 bytes, and the table counts the block rounded up to 64 bytes
 *   - a map block is a 96-byte header and its .lex, .xtx, .id and think files
 *   - a scene archive starts with the size of its table in bytes and one end offset for
 *     each entry, and the entries start at the first 64-byte boundary behind the table
 *   - a resource script is lines of "<slot> <command> <arguments>" between #scn and #end
 * Exit code 77 means that the pack is not there and the test was skipped.
 *
 * The stand-ins below are weak, so that a build that links the real function of a file
 * ported later takes that one. */
#include "main/mdl.h"
#include "main/nml_model_set.h"
#include "main/rsrc.h"
#include "main/xgl_cd.h"
#include "main/xgl_thread.h"
#include "main/xgl_timer0.h"
#include "mdl.h"
#include "res_get_path.h"
#include "x1_files.h"
#include "x1_resource.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"
#include "zohar/zrt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "x1_test_data.h"

#undef printf

#define PACK_PATH X1_TEST_MAIN_PACK
#define RENDER_PACK_PATH X1_TEST_RENDER_PACK
#define SECTOR 2048
#define AREA 0x01000000
#define MODEL_HEADER 16
#define MAP_HEADER 0x60
#define ARCHIVE_PATH "data\\scene\\cf0010.a"
#define ARX_MAGIC 0x00585241u
#define SCRIPT_SCENE (0x10000000 + 2011) /* data\scene\ev2011.txt */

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

/* ---- Stand-ins for game symbols of files that this test does not link ---- */
#define STAND_IN __attribute__((weak))

/* What the stand-ins saw. */
static int act_init_calls;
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
STAND_IN unsigned char x1_GameLoopState[0x2A030] __attribute__((aligned(16)));
STAND_IN unsigned char x1_SaveData[0x20000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_SoundWork[0x10000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_PadData[0x100] __attribute__((aligned(16)));
STAND_IN unsigned char x1_actor[0x100000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_MapUnit[0x20000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_enepc[0x10000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_UnduTest[0x100] __attribute__((aligned(16)));
STAND_IN unsigned char x1_UnduTemp[0x100] __attribute__((aligned(16)));
STAND_IN unsigned char x1_CfCameraDefine[0x4000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_actSequence[0x1000] __attribute__((aligned(16)));
STAND_IN unsigned char x1_EnemyTarget[0x1000] __attribute__((aligned(16)));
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

STAND_IN void x1_ACT_init(void) {
    act_init_calls++;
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

/* The model library, as far as MDL_draw reaches it. */
static const void *drawn_model;
static const char *drawn_texture;
static unsigned int parts_seen[4];
STAND_IN void x1_nmlModelSetTexture(const char *texture) {
    drawn_texture = texture;
}
STAND_IN void x1_nmlModelSetPlace(Matrix4 *place) {
    (void)place;
}
STAND_IN void x1_nmlModelSetPartsVisible(NmlModel *model, int partId, int visible) {
    (void)model;
    if (visible)
        parts_seen[partId >> 5] |= 1u << (partId & 31);
}
STAND_IN void x1_nmlModelEntry(NmlModel *model) {
    drawn_model = model;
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
NOT_REACHED(x1_Get_EffectCode)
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
NOT_REACHED(x1_UnduDataGetHeader)
NOT_REACHED(x1_UnduParamInit)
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

/* ---- Direct access to the pack ---- */
static ZfsSystem *files;

static int round_up(int value, int unit) {
    return (value + unit - 1) & -unit;
}

/* The size of a file of the pack, or -1. */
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

/* True when memory holds exactly the file at path. */
static int same_as_file(const void *memory, const char *path) {
    int size;
    unsigned char *bytes = pack_read(path, &size);
    int same = bytes != 0 && memory != 0 && memcmp(memory, bytes, (size_t)size) == 0;

    free(bytes);
    return same;
}

static unsigned int live_blocks(void) {
    ZmemInfo info;

    zmem_info(&info);
    return info.live_blocks;
}

/* The blocks that the allocator freed since the list was emptied. */
#define MAX_FREED 512
static void *freed[MAX_FREED];
static int freed_count;
static void note_free(void *base, size_t size) {
    (void)size;
    if (freed_count < MAX_FREED)
        freed[freed_count] = base;
    freed_count++;
}
static int was_freed(const void *base) {
    int i;

    for (i = 0; i < freed_count && i < MAX_FREED; i++)
        if (freed[i] == base)
            return 1;
    return 0;
}

/* The size that the table counts for a model: header and files, rounded up to 64. */
static int model_span(const char *base_path, int with_texture, int with_joints) {
    char path[300];
    int total = MODEL_HEADER;
    int size;

    snprintf(path, sizeof(path), "%s.lex", base_path);
    size = pack_size(path);
    if (size <= 0)
        return -1;
    total += round_up(size, 16);
    snprintf(path, sizeof(path), "%s.xtx", base_path);
    size = pack_size(path);
    if (with_texture && size > 0)
        total += round_up(size, 16);
    snprintf(path, sizeof(path), "%s.jnt", base_path);
    size = pack_size(path);
    if (with_joints && size > 0)
        total += round_up(size, 16);
    return round_up(total, 64);
}

/* Checks the files of a model block against the pack. */
static void check_model_files(const ResourceFileSet *set, const char *base_path, int with_texture, int with_joints) {
    char path[300];

    CHECK(set != 0);
    if (set == 0)
        return;
    snprintf(path, sizeof(path), "%s.lex", base_path);
    CHECK(same_as_file(set->first_file, path));
    snprintf(path, sizeof(path), "%s.xtx", base_path);
    if (with_texture && pack_size(path) > 0)
        CHECK(same_as_file(set->second_file, path));
    else
        CHECK(set->second_file == 0);
    snprintf(path, sizeof(path), "%s.jnt", base_path);
    if (with_joints && pack_size(path) > 0)
        CHECK(same_as_file(set->third_file, path));
    else if (!with_joints)
        CHECK(set->third_file == 0);
}

/* ---- Resource ids and paths ---- */
static void test_paths(void) {
    static const int ids[] = {0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x0021, 0x0101, 0x0107, 0x030A, 0x601F};
    char path[300];
    char file[320];
    int i;
    int found = 0;

    /* The scene directories: index 0 is the one of the disc, an index past the table is 0. */
    x1_ScenePath = 0;
    CHECK_STR(x1_RES_getPath(), "data\\scene\\");
    x1_ScenePath = 1;
    CHECK_STR(x1_RES_getPath(), "data\\scene\\test\\");
    x1_ScenePath = 20;
    CHECK_STR(x1_RES_getPath(), "data\\scene\\");
    CHECK_INT(x1_ScenePath, 0);

    /* The documentation's examples: character 1 of the first group, its face, the stand-in
     * of id 0, a second name of an entry, and the test directory of the debug flag. */
    x1_RES_GetMdlFileName(path, 0x0001);
    CHECK_STR(path, "data\\char\\pc\\shion4");
    x1_RES_GetMdlFileName(path, 0x0001 | 0x10000);
    CHECK_STR(path, "data\\char\\pc\\shion_face");
    x1_RES_GetMdlFileName(path, 0);
    CHECK_STR(path, "data\\char\\dummy");
    x1_RES_GetMdlFileName(path, 0x10000);
    CHECK_STR(path, "data\\char\\dummy_face");
    x1_RES_GetMdlFileName(path, 0x0002);
    CHECK_STR(path, "data\\char\\pc\\kosmos");
    x1_RES_GetMdlFileName(path, 0x0101);
    CHECK_STR(path, "data\\char\\npc\\marglis");
    x1_ModelPath = 1;
    x1_RES_GetMdlFileName(path, 0x0001);
    CHECK_STR(path, "data\\test\\char\\pc\\shion4");
    x1_ModelPath = 0;

    /* Ids of several categories and groups name models that the pack has. */
    for (i = 0; i < (int)(sizeof(ids) / sizeof(ids[0])); i++) {
        x1_RES_GetMdlFileName(path, ids[i]);
        snprintf(file, sizeof(file), "%s.lex", path);
        if (pack_size(file) > 0)
            found++;
        else
            printf("id 0x%04x: %s is not in the pack\n", ids[i], file);
    }
    CHECK_INT(found, (int)(sizeof(ids) / sizeof(ids[0])));

    /* Motion ids: every id of a character's list gives the base pack of the character. */
    CHECK_STR(x1_RES_GetMotBaseName(1), "shion_cf");
    CHECK_STR(x1_RES_GetMotBaseName(9), "shion_cf");
    CHECK_STR(x1_RES_GetMotBaseName(2), "kosmos_cf");
    CHECK_STR(x1_RES_GetMotBaseName(60000), "shion_cf");
}

/* ---- Loading by id and type, and the table ---- */
static void test_loads(void) {
    ResourceFileSet *shion;
    ResourceFileSet *kosmos;
    ResourceFileSet *face;
    unsigned char *motion;
    unsigned char *named;
    unsigned char *plain;
    unsigned char *movie;
    SubMapLoadState *map;
    unsigned int blocks;
    int used;
    int size;
    int slot;
    int expected;

    x1_GameResourceInit(0, AREA);
    blocks = live_blocks();
    CHECK(x1_GameResource[0].address != 0);
    CHECK_INT(x1_GameResource[0].state, GAME_RESOURCE_FREE);
    CHECK_INT(x1_GameResource[0].size, AREA);
    CHECK(x1_GameResource[1].address == 0);
    CHECK_INT(x1_RES_GetEnemySeBank(0x0101), -1);

    /* Character 1 with its texture set and joints, into the first free slot. */
    shion = x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MODEL, 0x0001, 0);
    CHECK(shion != 0);
    CHECK_INT(x1_GameResourceGetIndex(shion), 0);
    CHECK_INT(x1_GameResource[0].state, RES_TYPE_MODEL);
    CHECK_INT(x1_GameResource[0].handle, 0x0001);
    expected = model_span("data\\char\\pc\\shion4", 1, 1);
    CHECK_INT(x1_GameResource[0].size, expected);
    CHECK_INT(expected, round_up(MODEL_HEADER + round_up(pack_size("data\\char\\pc\\shion4.lex"), 16) +
                                     round_up(pack_size("data\\char\\pc\\shion4.xtx"), 16) +
                                     round_up(pack_size("data\\char\\pc\\shion4.jnt"), 16),
                                 64));
    check_model_files(shion, "data\\char\\pc\\shion4", 1, 1);
    if (shion != 0) {
        CHECK(shion->second_file != 0 && shion->third_file != 0);
        /* The files lie in the slot's own allocation, behind the header, in load order. */
        CHECK(zmem_block_base(shion->first_file) == (void *)shion);
        CHECK(zmem_block_base(shion->third_file) == (void *)shion);
        CHECK((unsigned char *)shion->first_file == (unsigned char *)shion + sizeof(ResourceFileSet));
        CHECK((unsigned char *)shion->first_file < (unsigned char *)shion->second_file &&
              (unsigned char *)shion->second_file < (unsigned char *)shion->third_file);
        CHECK(zmem_block_size(shion) >= (size_t)expected);
    }
    /* The next slot is the first free one and has the rest of the area. */
    CHECK(x1_GameResource[1].address != 0 && x1_GameResource[1].address != (unsigned char *)shion);
    CHECK_INT(x1_GameResource[1].state, GAME_RESOURCE_FREE);
    CHECK_INT(x1_GameResource[1].size, AREA - expected);
    CHECK(x1_GameResource[2].address == 0);
    CHECK_INT(live_blocks(), blocks + 1);
    used = expected;

    /* A second request finds the loaded model, also when it asks for no joints. */
    CHECK(x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MODEL, 0x0001, 0) == (void *)shion);
    CHECK(x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MODEL_NO_JOINTS, 0x0001, 0) == (void *)shion);
    CHECK_INT(x1_GameResourceSearch(RES_TYPE_MODEL, 0x0001), 0);
    CHECK_INT(x1_GameResourceSearch(RES_TYPE_MODEL, 0x0002), -1);
    CHECK_INT(live_blocks(), blocks + 1);

    /* A model without joints, then the same model with them: the joints go to a slot of
     * their own and the model's header points at them. */
    kosmos = x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MODEL_NO_JOINTS, 0x0002, 0);
    CHECK_INT(x1_GameResourceGetIndex(kosmos), 1);
    CHECK_INT(x1_GameResource[1].state, RES_TYPE_MODEL_NO_JOINTS);
    expected = model_span("data\\char\\pc\\kosmos", 1, 0);
    CHECK_INT(x1_GameResource[1].size, expected);
    check_model_files(kosmos, "data\\char\\pc\\kosmos", 1, 0);
    used += expected;
    CHECK(x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MODEL, 0x0002, 0) == (void *)kosmos);
    CHECK_INT(x1_GameResource[2].state, RES_TYPE_JOINTS);
    CHECK_INT(x1_GameResource[2].handle, 0x0002);
    expected = round_up(pack_size("data\\char\\pc\\kosmos.jnt"), 64);
    CHECK_INT(x1_GameResource[2].size, expected);
    used += expected;
    if (kosmos != 0) {
        CHECK(kosmos->third_file == (void *)x1_GameResource[2].address);
        CHECK(same_as_file(kosmos->third_file, "data\\char\\pc\\kosmos.jnt"));
    }

    /* A face model has no texture set. Its id goes through the face table. */
    face = x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MODEL, 0x0001 | 0x10000, 0);
    CHECK_INT(x1_GameResourceGetIndex(face), 3);
    CHECK_INT(x1_GameResource[3].handle, 0x10001);
    expected = model_span("data\\char\\pc\\shion_face", 0, 1);
    CHECK_INT(x1_GameResource[3].size, expected);
    check_model_files(face, "data\\char\\pc\\shion_face", 0, 1);
    used += expected;

    /* A motion pack by id is the pack file itself. Another id of the same character finds it. */
    motion = x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MOTION, 1, 0);
    CHECK_INT(x1_GameResourceGetIndex(motion), 4);
    CHECK_INT(x1_GameResource[4].state, RES_TYPE_MOTION);
    CHECK_INT(x1_GameResource[4].handle, 1);
    size = pack_size("data\\motion\\shion_cf.fpk");
    CHECK_INT(x1_GameResource[4].size, round_up(size, 64));
    CHECK(same_as_file(motion, "data\\motion\\shion_cf.fpk"));
    used += round_up(size, 64);
    CHECK(x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MOTION, 9, 0) == (void *)motion);

    /* A motion pack by name: stored as a motion with the slot number in its id. */
    named = x1_RES_loadFileName(5, RES_TYPE_MOTION_NAMED, "allen_cf", 0);
    CHECK_INT(x1_GameResourceGetIndex(named), 5);
    CHECK_INT(x1_GameResource[5].state, RES_TYPE_MOTION);
    CHECK_INT(x1_GameResource[5].handle, 5 | 0x03000000);
    size = pack_size("data\\motion\\allen_cf.fpk");
    CHECK_INT(x1_GameResource[5].size, round_up(size, 64));
    CHECK(same_as_file(named, "data\\motion\\allen_cf.fpk"));
    used += round_up(size, 64);

    /* A plain file under data\ with 64 bytes left free in front of it. */
    plain = x1_RES_loadFileName(RES_LOAD_ANY_BLOCK, RES_TYPE_FILE | (0x40 << 16), "font1.tex", 0);
    CHECK_INT(x1_GameResourceGetIndex(plain), 6);
    CHECK_INT(x1_GameResource[6].handle, 6);
    size = pack_size("data\\font1.tex");
    CHECK_INT(x1_GameResource[6].size, round_up(size + 0x40, 64));
    CHECK(plain != 0 && same_as_file(plain + 0x40, "data\\font1.tex"));
    used += round_up(size + 0x40, 64);

    /* A small movie by number. */
    movie = x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MOVIE, 2027, 0);
    CHECK_INT(x1_GameResourceGetIndex(movie), 7);
    CHECK_INT(x1_GameResource[7].state, RES_TYPE_MOVIE);
    size = pack_size("data\\movie\\small\\mvs2027.ipu");
    CHECK_INT(x1_GameResource[7].size, round_up(size, 64));
    CHECK(same_as_file(movie, "data\\movie\\small\\mvs2027.ipu"));
    used += round_up(size, 64);

    /* A map: the header with the unit matrix, and the map's files with a think file. */
    think_number = 0;
    x1_overlay_load(1);
    map = x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MAP, 0, 0);
    think_number = -1;
    CHECK_INT(x1_GameResourceGetIndex(map), 8);
    CHECK_INT(x1_GameResource[8].state, RES_TYPE_MAP);
    expected = round_up(MAP_HEADER + round_up(pack_size("data\\map\\MC_PRO04.lex"), 16) +
                            round_up(pack_size("data\\map\\MC_PRO04.xtx"), 16) +
                            round_up(pack_size("data\\map\\MC_PRO04.id"), 16) +
                            round_up(round_up(pack_size("data\\yamamoto\\think\\think000.bin"), SECTOR), 16),
                        64);
    CHECK_INT(x1_GameResource[8].size, expected);
    used += expected;
    if (map != 0) {
        CHECK(map->matrix == map->matrix_storage);
        CHECK(map->matrix[0][0] == 1.0f && map->matrix[1][1] == 1.0f && map->matrix[3][3] == 1.0f &&
              map->matrix[0][1] == 0.0f);
        CHECK(same_as_file(map->lex_file, "data\\map\\MC_PRO04.lex"));
        CHECK(same_as_file(map->texture_file, "data\\map\\MC_PRO04.xtx"));
        CHECK(same_as_file(map->id_file, "data\\map\\MC_PRO04.id"));
        CHECK(same_as_file(map->think_file, "data\\yamamoto\\think\\think000.bin"));
        CHECK(zmem_block_base(map->think_file) == (void *)map);
    }

    /* A resource whose file is missing takes no slot. */
    CHECK_INT(pack_size("data\\texture\\fm0001.xtx"), -1);
    CHECK(x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_TEXTURE, 1, 0) == 0);
    CHECK(x1_RES_loadFileName(RES_LOAD_ANY_BLOCK, RES_TYPE_FILE, "no_such_file.bin", 0) == 0);
    CHECK_INT(x1_GameResource[9].state, GAME_RESOURCE_FREE);
    CHECK_INT(x1_GameResource[9].size, AREA - used);
    CHECK(x1_GameResource[10].address == 0);
    /* A slot behind the first free one has no place and is refused. */
    CHECK(x1_RES_loadFile(12, RES_TYPE_MOTION, 1, 0) == 0);
    CHECK(x1_GameResource[12].address == 0);
    /* Nine resources and the marker of the first free slot. */
    CHECK_INT(live_blocks(), blocks + 9);

    /* The model that was loaded first is still what the pack holds. */
    check_model_files(shion, "data\\char\\pc\\shion4", 1, 1);

    /* ---- Reset from a slot onward ---- */
    {
        void *old[10];
        int first_three = x1_GameResource[0].size + x1_GameResource[1].size + x1_GameResource[2].size;

        for (slot = 0; slot < 10; slot++)
            old[slot] = x1_GameResource[slot].address;
        blocks = live_blocks();
        freed_count = 0;
        zmem_set_free_hook(note_free);
        sound_effect_sends = 0;
        x1_GameResourceReset(3);
        zmem_set_free_hook(0);
        /* Slots 3 to 8 and the old marker are freed, and slot 3 gets a marker. */
        CHECK_INT(live_blocks(), blocks - 6);
        for (slot = 3; slot < 10; slot++)
            CHECK(was_freed(old[slot]));
        for (slot = 0; slot < 3; slot++) {
            CHECK(!was_freed(old[slot]));
            CHECK(x1_GameResource[slot].address == old[slot]);
        }
        CHECK_INT(x1_GameResource[3].state, GAME_RESOURCE_FREE);
        CHECK_INT(x1_GameResource[3].handle, 0);
        CHECK_INT(x1_GameResource[3].size, AREA - first_three);
        CHECK(x1_GameResource[3].address != 0);
        for (slot = 4; slot < GAME_RESOURCE_COUNT; slot++) {
            if (x1_GameResource[slot].address != 0 || x1_GameResource[slot].size != 0 ||
                x1_GameResource[slot].state != GAME_RESOURCE_FREE)
                break;
        }
        CHECK_INT(slot, GAME_RESOURCE_COUNT);
        /* The reset clears the eight enemy sound banks. */
        CHECK_INT(sound_effect_sends, 8);
        /* The earlier resources are intact, and the search no longer finds the later ones. */
        check_model_files(shion, "data\\char\\pc\\shion4", 1, 1);
        check_model_files(kosmos, "data\\char\\pc\\kosmos", 1, 1);
        CHECK_INT(x1_GameResourceSearch(RES_TYPE_MOTION, 1), -1);
        CHECK_INT(x1_GameResourceSearch(RES_TYPE_MODEL, 0x0002), -1);
        CHECK_INT(x1_GameResourceSearch(RES_TYPE_MODEL_NO_JOINTS, 0x0002), 1);
        /* The next load takes the slot of the reset. */
        motion = x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MOTION, 1, 0);
        CHECK_INT(x1_GameResourceGetIndex(motion), 3);
        CHECK(same_as_file(motion, "data\\motion\\shion_cf.fpk"));

        /* A reset of slot 0 frees every resource. */
        blocks = live_blocks();
        x1_GameResourceReset(0);
        CHECK_INT(live_blocks(), blocks - 4);
        CHECK_INT(x1_GameResource[0].size, AREA);
        CHECK_INT(x1_GameResource[0].state, GAME_RESOURCE_FREE);
        CHECK(x1_GameResource[1].address == 0);
    }
}

/* ---- The scene archive ---- */
#define MAX_MEMBERS 256
typedef struct Member {
    unsigned int offset; /* in the archive file */
    int stored;
    int packed;
    int size; /* in memory */
} Member;

/* Walks an archive by the documented layout, without the game's reader. Returns the
 * number of entries. */
static int walk_archive(const unsigned char *archive, int archive_size, Member *members) {
    unsigned int table_bytes;
    unsigned int data;
    unsigned int previous = 0;
    unsigned int end;
    unsigned int word[4];
    int count;
    int i;

    memcpy(&table_bytes, archive, 4);
    count = (int)(table_bytes / 4);
    data = (table_bytes + 4 + 63) & ~63u;
    if (count > MAX_MEMBERS || data > (unsigned int)archive_size)
        return -1;
    for (i = 0; i < count; i++) {
        memcpy(&end, archive + 4 + 4 * i, 4);
        members[i].offset = data + previous;
        members[i].stored = (int)(end - previous);
        members[i].packed = 0;
        members[i].size = members[i].stored;
        if (members[i].stored >= 16) {
            memcpy(word, archive + members[i].offset, 16);
            if (word[0] == ARX_MAGIC) {
                members[i].packed = 1;
                members[i].size = (int)word[1];
            }
        }
        if (members[i].offset + (unsigned int)members[i].stored > (unsigned int)archive_size)
            return -1;
        previous = end;
    }
    return count;
}

static void test_archive(void) {
    static Member members[MAX_MEMBERS];
    int archive_size;
    unsigned char *archive = pack_read(ARCHIVE_PATH, &archive_size);
    unsigned char *buffer;
    int count;
    int packed = 0;
    int largest = 0;
    int mismatched = 0;
    int raw_differ = 0;
    int i;
    int size;
    unsigned int blocks;

    CHECK(archive != 0);
    if (archive == 0)
        return;
    count = walk_archive(archive, archive_size, members);
    CHECK(count > 0);
    if (count <= 0)
        return;
    for (i = 0; i < count; i++) {
        packed += members[i].packed;
        if (members[i].size > largest)
            largest = members[i].size;
        /* Every entry is padded to 64 bytes. */
        if (members[i].stored % 64 != 0)
            mismatched++;
    }
    CHECK_INT(mismatched, 0);
    printf("%s: %d bytes, %d entries, %d of them packed, largest %d bytes in memory\n", ARCHIVE_PATH, archive_size,
           count, packed, largest);
    CHECK(packed > 0 && packed < count);

    /* The reader by itself: every entry in order, with the size and bytes of the walk. */
    x1_GameResourceInit(0, AREA);
    blocks = live_blocks();
    CHECK_INT(x1_RES_arcOpen("data\\scene\\no_such_scene.a"), 0);
    CHECK_INT(x1_RES_arcNext(0, 0), -1);
    CHECK_INT(x1_RES_arcOpen(ARCHIVE_PATH), count);
    CHECK_INT(live_blocks(), blocks + 1);
    buffer = malloc((size_t)largest + 64);
    mismatched = 0;
    for (i = 0; i < count; i++) {
        CHECK_INT(x1_RES_arcLeft(), count - i);
        memset(buffer, 0xA5, (size_t)largest + 64);
        size = x1_RES_arcNext(buffer, largest + 64);
        if (size != members[i].size) {
            mismatched++;
            printf("entry %d: the reader gives %d bytes, the walk %d\n", i, size, members[i].size);
        }
        if (!members[i].packed && size > 0 && memcmp(buffer, archive + members[i].offset, (size_t)size) != 0)
            raw_differ++;
        /* Nothing is written behind the entry, beyond the word that the expander completes. */
        if (size > 0 && buffer[(size + 3) & ~3] != 0xA5)
            raw_differ++;
    }
    CHECK_INT(mismatched, 0);
    CHECK_INT(raw_differ, 0);
    /* The archive closes behind its last entry, and its memory is freed with it. */
    CHECK_INT(x1_RES_arcLeft(), 0);
    CHECK_INT(x1_RES_arcNext(0, 0), -1);
    x1_RES_arcClose();
    CHECK_INT(live_blocks(), blocks);

    /* A null address only measures, and moves on to the next entry. */
    CHECK_INT(x1_RES_arcOpen(ARCHIVE_PATH), count);
    CHECK_INT(x1_RES_arcNext(0, 0), members[0].size);
    CHECK_INT(x1_RES_arcNext(0, 0), members[1].size);
    CHECK_INT(x1_RES_arcLeft(), count - 2);
    x1_RES_arcClose();

    /* The loaders on the open archive. The script of this scene loads two sound banks, a
     * sequence and seven sound banks of two files, 17 entries, and then the model
     * CID_ALLEN (id 0x0107) from entries 17 to 19 and its motion pack from entry 20. The
     * names are not used: each resource is the next entries, whatever its id. */
    CHECK_INT(x1_RES_arcOpen(ARCHIVE_PATH), count);
    mismatched = 0;
    for (i = 0; i < 17; i++) {
        unsigned char *entry = x1_RES_loadFile(i, RES_TYPE_TEXTURE, 0, 0);

        if (entry == 0 || x1_GameResource[i].size != round_up(members[i].size, 64) ||
            x1_GameResource[i].state != RES_TYPE_TEXTURE ||
            (!members[i].packed && memcmp(entry, archive + members[i].offset, (size_t)members[i].size) != 0))
            mismatched++;
    }
    CHECK_INT(mismatched, 0);
    if (count >= 21) {
        ResourceFileSet *allen = x1_RES_loadFile(17, RES_TYPE_MODEL, 0x0001, 0);
        unsigned char *pack;

        CHECK(allen != 0);
        CHECK_INT(x1_GameResource[17].size,
                  round_up(MODEL_HEADER + round_up(members[17].size, 16) + round_up(members[18].size, 16) +
                               round_up(members[19].size, 16),
                           64));
        /* Packed entries expand to the files that the pack holds under the model's name. */
        CHECK(members[17].packed);
        CHECK_INT(members[17].size, pack_size("data\\char\\npc\\allen.lex"));
        check_model_files(allen, "data\\char\\npc\\allen", 1, 1);
        pack = x1_RES_loadFile(18, RES_TYPE_MOTION, 1, 0);
        CHECK_INT(x1_GameResource[18].size, round_up(members[20].size, 64));
        CHECK(same_as_file(pack, "data\\motion\\allen_cf.fpk"));
        CHECK_INT(x1_RES_arcLeft(), count - 21);
        /* A plain file never comes from the archive. */
        CHECK(same_as_file(x1_RES_loadFileName(19, RES_TYPE_FILE, "scene\\ev1000.txt", 0), "data\\scene\\ev1000.txt"));
        CHECK_INT(x1_RES_arcLeft(), count - 21);
        /* An effect takes one entry, which the effect library gets as memory, and leaves
         * nothing in its slot. */
    }
    /* The rest of the entries, and then the reader falls back to named files. */
    mismatched = 0;
    for (i = 21; i < count; i++) {
        if (x1_RES_arcNext(0, 0) != members[i].size)
            mismatched++;
    }
    CHECK_INT(mismatched, 0);
    CHECK_INT(x1_RES_arcLeft(), 0);
    CHECK(same_as_file(x1_RES_loadFile(20, RES_TYPE_MOTION, 1, 0), "data\\motion\\shion_cf.fpk"));
    x1_RES_arcClose();
    x1_GameResourceReset(0);
    CHECK_INT(live_blocks(), blocks);

    /* Reading ahead: the script and the archive of the scene are read in the background,
     * and the table's memory holds the archive until the table is set up again. */
    x1_GameResourcePreLoad(10);
    CHECK_INT(live_blocks(), blocks + 1);
    x1_GameResourceInit(0, AREA);
    CHECK_INT(x1_xglCdSync(), 0);
    CHECK_INT(live_blocks(), blocks);

    free(buffer);
    free(archive);
}

/* ---- A real scene resource script ---- */
static void test_script(void) {
    /* data\scene\ev2011.txt:
     *   reset 0
     *   0 loadmap MC_PRO04      1 loadact AID_031       2 loadact CID_MARGLIS
     *   3 loadface CID_MARGLIS  4 loadact CID_MOMO_H    5 loadface CID_MOMO_H
     *   6 loadact CID_U_SOLD    script SCE02001B
     * The ids are those of the name tables: category * 0x1000 + group * 0x100 + entry. */
    static const struct {
        int id;
        int face;
    } expected[] = {{0x601F, 0}, {0x0101, 0}, {0x0101, 1}, {0x0021, 0}, {0x0021, 1}, {0x030A, 0}};
    char path[300];
    int script_size;
    unsigned char *script = pack_read("data\\scene\\ev2011.txt", &script_size);
    SubMapLoadState *map;
    unsigned int blocks;
    int used;
    int span;
    int i;

    CHECK(script != 0 && script_size > 4 && memcmp(script, "#scn", 4) == 0);
    CHECK(script != 0 && strstr((const char *)script, "loadmap\t\tMC_PRO04") != 0);
    free(script);

    x1_GameResourceInit(0, AREA);
    blocks = live_blocks();
    x1_ScenePath = 0;
    script_loaded[0] = 0;
    script_exec_calls = 0;
    fade_set_calls = 0;
    map_reset_calls = 0;
    /* Something in the table that the script's "reset 0" has to free. */
    CHECK(x1_GameResourceAlloc(0x1000) != 0);
    x1_GameResourceLoad(SCRIPT_SCENE);

    /* The map, six models and the marker of the first free slot. */
    CHECK_INT(live_blocks(), blocks + 7);
    map = (SubMapLoadState *)x1_GameResource[0].address;
    CHECK_INT(x1_GameResource[0].state, RES_TYPE_MAP);
    CHECK_INT(x1_GameResource[0].handle, 0);
    used = round_up(MAP_HEADER + round_up(pack_size("data\\map\\MC_PRO04.lex"), 16) +
                        round_up(pack_size("data\\map\\MC_PRO04.xtx"), 16) +
                        round_up(pack_size("data\\map\\MC_PRO04.id"), 16),
                    64);
    CHECK_INT(x1_GameResource[0].size, used);
    if (map != 0 && x1_GameResource[0].state == RES_TYPE_MAP) {
        CHECK(same_as_file(map->lex_file, "data\\map\\MC_PRO04.lex"));
        CHECK(same_as_file(map->id_file, "data\\map\\MC_PRO04.id"));
        CHECK(map->think_file == 0);
    }
    CHECK_INT(fade_set_calls, 1);
    CHECK_INT(map_reset_calls, 1);
    for (i = 0; i < 6; i++) {
        int slot = i + 1;
        int id = expected[i].id | (expected[i].face ? 0x10000 : 0);

        CHECK_INT(x1_GameResource[slot].state, RES_TYPE_MODEL);
        CHECK_INT(x1_GameResource[slot].handle, id);
        x1_RES_GetMdlFileName(path, id);
        span = model_span(path, !expected[i].face, 1);
        CHECK(span > 0);
        CHECK_INT(x1_GameResource[slot].size, span);
        if (x1_GameResource[slot].state == RES_TYPE_MODEL)
            check_model_files((ResourceFileSet *)x1_GameResource[slot].address, path, !expected[i].face, 1);
        used += span;
    }
    x1_RES_GetMdlFileName(path, 0x0101);
    CHECK_STR(path, "data\\char\\npc\\marglis");
    x1_RES_GetMdlFileName(path, 0x10021);
    CHECK_STR(path, "data\\char\\pc\\momo_h_face");
    CHECK_INT(x1_GameResource[7].state, GAME_RESOURCE_FREE);
    CHECK_INT(x1_GameResource[7].size, AREA - used);
    CHECK(x1_GameResource[7].address != 0);
    CHECK(x1_GameResource[8].address == 0);
    /* The last command names the scene's script volume. */
    CHECK_STR(script_loaded, "data\\scene\\SCE02001B.evt");
    CHECK_INT(script_exec_calls, 1);
    printf("scene script ev2011: 7 slots, %d of %d bytes of the area in use\n", used, AREA);

    /* The same scene once more: the script's reset frees the first load. */
    x1_GameResourceLoad(SCRIPT_SCENE);
    CHECK_INT(live_blocks(), blocks + 7);
    CHECK_INT(x1_GameResource[7].size, AREA - used);

    /* data\scene\ev2041.txt ends with "6 loadeffect ef30205a": the effect library gets the
     * name, and the slot is in use with no bytes of the area. */
    effect_loaded[0] = 0;
    x1_GameResourceLoad(0x10000000 + 2041);
    CHECK_INT(x1_GameResource[1].handle, 0x0021);
    CHECK_INT(x1_GameResource[3].handle, 0x0006);
    CHECK_INT(x1_GameResource[4].handle, 0x10006);
    CHECK_INT(x1_GameResource[5].handle, 0x030A);
    CHECK_INT(x1_GameResource[6].state, RES_TYPE_EFFECT);
    CHECK_INT(x1_GameResource[6].size, 0);
    CHECK(x1_GameResource[6].address != 0);
    CHECK_STR(effect_loaded, "ef30205a");
    CHECK_INT(x1_GameResource[7].state, GAME_RESOURCE_FREE);
    CHECK(x1_GameResource[7].address != 0 && x1_GameResource[7].address != x1_GameResource[6].address);
    CHECK_STR(script_loaded, "data\\scene\\SCE02004B.evt");
    /* Seven slots in use again and the marker. */
    CHECK_INT(live_blocks(), blocks + 7);
    x1_GameResourceLoad(SCRIPT_SCENE);
    CHECK_INT(live_blocks(), blocks + 7);

    /* A scene without a script loads nothing and leaves the table as it is. */
    x1_GameResourceLoad(9998);
    CHECK_INT(live_blocks(), blocks + 7);
    x1_GameResourceReset(0);
    CHECK_INT(live_blocks(), blocks);
}

/* ---- Blocks, temporary memory and the checks of the original's sizes ---- */
static void test_limits(void) {
    unsigned char *block;
    unsigned char *grown;
    unsigned char *work;
    unsigned char *second;
    ResourceFileSet *shion;
    unsigned int limits;
    unsigned int blocks;
    int span = model_span("data\\char\\pc\\shion4", 1, 1);
    int i;

    /* Blocks of GameResourceAlloc: rounded up to 64, zero, a slot each. */
    x1_GameResourceInit(0, AREA);
    blocks = live_blocks();
    block = x1_GameResourceAlloc(0xd0);
    CHECK(block != 0);
    CHECK_INT(x1_GameResourceGetIndex(block), 0);
    CHECK_INT(x1_GameResource[0].size, 0x100);
    CHECK_INT(x1_GameResource[0].state, RES_TYPE_ALLOC);
    CHECK_INT(x1_GameResource[1].size, AREA - 0x100);
    CHECK_INT((long long)zmem_block_size(block), 0x100);
    for (i = 0; i < 0x100; i++)
        if (block[i] != 0)
            break;
    CHECK_INT(i, 0x100);
    memset(block, 0x5A, 0x100);
    /* A block that grows moves and keeps its contents. The table follows. */
    grown = x1_GameResourceRealloc(block, 0x1001);
    CHECK(grown != 0 && grown != block);
    CHECK_INT(x1_GameResourceGetIndex(grown), 0);
    CHECK_INT(x1_GameResource[0].size, 0x1040);
    CHECK_INT(x1_GameResource[1].size, AREA - 0x1040);
    CHECK(grown != 0 && grown[0] == 0x5A && grown[0xFF] == 0x5A && grown[0x100] == 0);
    /* A block that shrinks stays, and only the last used slot can change. */
    CHECK(x1_GameResourceRealloc(grown, 0x40) == grown);
    CHECK_INT(x1_GameResource[0].size, 0x40);
    CHECK_INT(x1_GameResource[1].size, AREA - 0x40);
    second = x1_GameResourceAlloc(0);
    CHECK(second != 0 && second != grown);
    CHECK_INT(x1_GameResource[1].size, 0);
    CHECK(x1_GameResourceRealloc(grown, 0x80) == 0);
    CHECK(x1_GameResourceRealloc(&i, 0x80) == 0);
    CHECK_INT(live_blocks(), blocks + 2);

    /* Temporary memory: as large as the free part of the area, and it stays in place
     * while resources are loaded. */
    work = x1_GameResourceGetFreeAddr();
    CHECK(work != 0);
    CHECK(x1_GameResourceGetFreeSize() >= AREA - 0x40);
    CHECK(zmem_block_size(work) >= (size_t)(AREA - 0x40));
    CHECK(work != x1_GameResource[2].address);
    shion = x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MODEL, 0x0001, 0);
    CHECK(x1_GameResourceGetFreeAddr() == (void *)work);
    check_model_files(shion, "data\\char\\pc\\shion4", 1, 1);

    /* A borrow that fits the free part: no reload when the screen closes. */
    limits = x1_resource_limit_count();
    act_init_calls = 0;
    fade_set_calls = 0;
    CHECK(x1_GameResourceWorkAlloc(0x500000) == work);
    x1_GameResourceWorkReload();
    CHECK_INT(act_init_calls, 0);
    CHECK_INT(fade_set_calls, 1);
    CHECK_INT(x1_resource_limit_count(), limits);

    /* The 128 slots: the table fills up, and then nothing more can be taken. */
    x1_GameResourceInit(0, AREA);
    for (i = 0; i < GAME_RESOURCE_COUNT; i++)
        if (x1_GameResourceAlloc(0x40) == 0)
            break;
    CHECK_INT(i, GAME_RESOURCE_COUNT);
    CHECK(x1_GameResourceAlloc(0x40) == 0);
    CHECK(x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MOTION, 1, 0) == 0);
    CHECK_INT(x1_GameResource[GAME_RESOURCE_COUNT - 1].state, RES_TYPE_ALLOC);

    /* An area smaller than the model: the load succeeds, the table cuts the size to what
     * was free as the original did, and the event is counted. */
    x1_GameResourceInit(0, 0x80000);
    limits = x1_resource_limit_count();
    CHECK(span > 0x80000);
    shion = x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MODEL, 0x0001, 0);
    CHECK(shion != 0);
    CHECK_INT(x1_resource_limit_count(), limits + 1);
    CHECK_INT(x1_GameResource[0].size, 0x80000);
    CHECK_INT(x1_GameResource[1].size, 0);
    CHECK_INT(x1_GameResource[1].state, GAME_RESOURCE_FREE);
    check_model_files(shion, "data\\char\\pc\\shion4", 1, 1);

    /* A borrow larger than the free part: the block is there and damages nothing, and the
     * scene loads again when the screen closes, as it did in the original. */
    x1_GameResourceInit(0, AREA);
    x1_GameResourceLoad(SCRIPT_SCENE);
    blocks = live_blocks();
    limits = x1_resource_limit_count();
    act_init_calls = 0;
    fade_set_calls = 0;
    script_exec_calls = 0;
    work = x1_GameResourceWorkAlloc(AREA);
    CHECK(work != 0 && zmem_block_size(work) >= (size_t)AREA);
    CHECK_INT(x1_resource_limit_count(), limits + 1);
    memset(work, 0xEE, AREA);
    check_model_files((ResourceFileSet *)x1_GameResource[2].address, "data\\char\\npc\\marglis", 1, 1);
    x1_resource_options.reload_after_borrow = 1;
    x1_GameResourceWorkReload();
    CHECK_INT(act_init_calls, 1);
    CHECK_INT(script_exec_calls, 1);
    CHECK_INT(x1_GameResource[0].state, RES_TYPE_MAP);
    CHECK_INT(x1_GameResource[6].state, RES_TYPE_MODEL);
    /* With the option off the same borrow leaves the scene as it is. */
    x1_resource_options.reload_after_borrow = 0;
    act_init_calls = 0;
    fade_set_calls = 0;
    x1_GameResourceWorkAlloc(AREA);
    x1_GameResourceWorkReload();
    CHECK_INT(act_init_calls, 0);
    CHECK_INT(fade_set_calls, 1);

    /* The table's page for the debug font: 16 rows. */
    font_prints = 0;
    x1_GameResourceDump(1);
    CHECK_INT(font_prints, 16);
    x1_GameResourceReset(0);
}

/* ---- Script commands that take a loader of their own ---- */
static void test_loaders(void) {
    static Member members[MAX_MEMBERS];
    int archive_size;
    unsigned char *archive = pack_read(ARCHIVE_PATH, &archive_size);
    int count = archive != 0 ? walk_archive(archive, archive_size, members) : 0;
    unsigned int word = 0;
    unsigned int blocks;

    CHECK(count > 2);
    if (count <= 2)
        return;
    x1_GameResourceInit(0, AREA);
    blocks = live_blocks();
    /* An enemy preset from the archive goes to the preset buffer, as far as the buffer's
     * allocation reaches, and its slot stays empty. */
    x1_AdrsEnemyPreset = x1_resource_alloc((size_t)members[1].size + 64, "test preset buffer");
    CHECK_INT(x1_RES_arcOpen(ARCHIVE_PATH), count);
    CHECK_INT(x1_RES_arcNext(0, 0), members[0].size);
    /* The commands of a script are reached through a script. This test has none with an
     * archive that it can run, so the entry is taken as the preset command takes it. */
    CHECK_INT(x1_RES_arcNext(x1_AdrsEnemyPreset, (int)zmem_block_size(x1_AdrsEnemyPreset)), members[1].size);
    CHECK(memcmp(x1_AdrsEnemyPreset, archive + members[1].offset, (size_t)members[1].size) == 0);
    /* An entry that does not fit its block is not copied. */
    memcpy(&word, archive + members[0].offset, 4);
    x1_RES_arcClose();
    CHECK_INT(x1_RES_arcOpen(ARCHIVE_PATH), count);
    memset(x1_AdrsEnemyPreset, 0, 16);
    CHECK_INT(x1_RES_arcNext(x1_AdrsEnemyPreset, 64), members[0].size);
    CHECK(members[0].size > 64 && memcmp(x1_AdrsEnemyPreset, &word, 4) != 0);
    x1_RES_arcClose();
    x1_resource_free(x1_AdrsEnemyPreset);
    x1_AdrsEnemyPreset = 0;
    CHECK_INT(live_blocks(), blocks);
    free(archive);
}

/* ---- Resource arenas ---- */
static void test_arena(void) {
    enum { ARENA_BYTES = 0x4000, ITEMS = 8 };
    unsigned char *memory = x1_resource_alloc(ARENA_BYTES, "test arena");
    RsrcManager *arena;
    RsrcItem *item;
    char directory[] = "data\\scene\\";
    char name[] = "ev1000.txt";
    char other[] = "ev1032.txt";
    char *first;
    char *second;
    char *owned;
    char *file;
    char *file_two;
    int owner_a;
    int owner_b;
    int size;

    arena = x1_RSRC_create(memory, ARENA_BYTES, ITEMS);
    /* The manager is the end of the block, the item table lies in front of it. */
    CHECK((unsigned char *)arena + sizeof(RsrcManager) == memory + ARENA_BYTES);
    CHECK((unsigned char *)arena->items == (unsigned char *)arena - ITEMS * sizeof(RsrcItem));
    CHECK_INT(arena->heap_bound, ARENA_BYTES - ITEMS * sizeof(RsrcItem) - sizeof(RsrcManager));
    CHECK((unsigned char *)arena->heap_origin == memory);
    CHECK_INT(x1_RSRC_check(arena, 0x100), 0);
    CHECK_INT(x1_RSRC_check(arena, ARENA_BYTES), 1);

    /* Allocations by number and by owner. */
    first = x1_RSRC_alloc(arena, 0x21, 7);
    second = x1_RSRC_alloc(arena, 0x40, 8);
    owned = x1_RSRC_allocOwner(arena, 0x80, &owner_a);
    CHECK((unsigned char *)first == memory && second == first + 0x30 && owned == second + 0x40);
    CHECK_INT(arena->item_count, 3);
    item = x1_RSRC_getItem(arena, second);
    CHECK(item != 0 && item->size == 0x40 && item->key.value == 8);
    CHECK(x1_RSRC_getItem2(arena, 7) == x1_RSRC_getItem(arena, first));
    CHECK(x1_RSRC_getItem2(arena, 99) == 0);
    /* An owner gives back what it has, and the next allocation that fits reuses it. */
    memset(owned, 0x77, 0x80);
    x1_RSRC_inactiveOwner(arena, &owner_b);
    CHECK(x1_RSRC_getDirtyItem(arena, 0x10) == 0);
    x1_RSRC_inactiveOwner(arena, &owner_a);
    CHECK(x1_RSRC_getDirtyItem(arena, 0x10) == x1_RSRC_getItem(arena, owned));
    CHECK(x1_RSRC_allocOwner(arena, 0x60, &owner_b) == (void *)owned);
    CHECK(owned[0] == 0 && owned[0x7F] == 0);
    CHECK_INT(arena->item_count, 3);
    x1_RSRC_inactiveSource(arena, 7);
    CHECK(x1_RSRC_getDirtyItem(arena, 0) == x1_RSRC_getItem(arena, first));

    /* A file of the pack as an item, found again by its name. */
    file = x1_RSRC_loadFile2(arena, directory, name);
    CHECK(file != 0 && same_as_file(file, "data\\scene\\ev1000.txt"));
    size = pack_size("data\\scene\\ev1000.txt");
    item = x1_RSRC_getItem(arena, file);
    CHECK(item != 0 && item->key.name == file + round_up(size, 16) && strcmp(item->key.name, name) == 0);
    CHECK(item != 0 && (int)item->size == round_up(size, 16) + 16);
    CHECK(x1_RSRC_loadFile2(arena, directory, name) == (void *)file);
    CHECK(x1_RSRC_searchFile(arena, name) == (void *)file);
    CHECK_INT(arena->item_count, 4);
    CHECK(x1_RSRC_loadFile(arena, name) == (void *)file);
    CHECK(x1_RSRC_loadFile2(arena, directory, "no_such_file.rc") == 0);
    file_two = x1_RSRC_loadFile2(arena, directory, other);
    CHECK(file_two != 0 && same_as_file(file_two, "data\\scene\\ev1032.txt"));
    /* A file that does not fit with its last sector is refused. */
    CHECK(x1_RSRC_loadFile2(arena, "data\\", "font1.tex") == 0);
    CHECK_INT(arena->item_count, 5);

    /* Compaction keeps the selected items and moves a file with its name. */
    x1_RSRC_getItem(arena, file_two)->flags |= 0x0002;
    x1_RSRC_dispose(arena, 0);
    CHECK_INT(arena->item_count, 1);
    CHECK((unsigned char *)arena->items[0].data == memory);
    CHECK(same_as_file(memory, "data\\scene\\ev1032.txt"));
    CHECK(strcmp(arena->items[0].key.name, other) == 0);
    CHECK(x1_RSRC_searchFile(arena, other) == (void *)memory);
    x1_RSRC_init(arena);
    CHECK_INT(arena->item_count, 0);
    CHECK(arena->heap_cursor == arena->heap_origin);
    x1_resource_free(memory);
}

/* ---- Model handles ---- */
static void test_model_handle(void) {
    static MdlResource resource;
    static struct MdlPart parts[40];
    static MdlHandle handle;
    static const char texture[] = "texture";
    int name[4] = {0x41424344, 0x45464748, -1, -1};
    int i;

    resource.partCount = 40;
    for (i = 0; i < 4; i++) {
        resource.copiedData[i].x = (float)(i + 1);
        resource.copiedData[i].w = (float)(10 * i);
    }
    for (i = 0; i < 40; i++)
        parts[i].group = i < 35 ? 0x01000000 : 0x02000000; /* groups 1 and 2, stored big-endian */
    parts[38].name[0] = 0x44434241;
    parts[38].name[1] = 0x48474645;

    memset(&handle, 0xFF, sizeof(handle));
    x1_MDL_create(&handle, &resource);
    CHECK(handle.entry == (void *)&resource);
    CHECK(handle.parts == 0);
    CHECK(handle.visibleParts[0] == 0xffffffffu && handle.visibleParts[3] == 0xffffffffu);
    CHECK(handle.copiedData[1].x == 3.0f && handle.copiedData[2].x == 2.0f && handle.copiedData[0].x == 4.0f);

    handle.parts = parts;
    handle.texture = texture;
    CHECK_INT(x1_MDL_setGroupVisible(&handle, 2, 0), 5);
    CHECK(handle.visibleParts[1] == (0xffffffffu & ~0xF8u));
    CHECK_INT(x1_MDL_setNameVisible(&handle, name, 1), 1);
    CHECK(handle.visibleParts[1] == (0xffffffffu & ~0xB8u));
    x1_MDL_setVisible(&handle, 3, 0);
    CHECK(handle.visibleParts[0] == 0xfffffff7u);

    memset(parts_seen, 0, sizeof(parts_seen));
    x1_MDL_draw(&handle, 0);
    CHECK(drawn_model == (void *)&resource);
    CHECK(drawn_texture == texture);
    /* 40 parts were reported: all but part 3 and parts 35, 36, 37 and 39. */
    CHECK(parts_seen[0] == 0xfffffff7u && parts_seen[1] == 0x47u);
}

/* ---- The four system threads ---- */
static int service_turns_of_others;

void x1_xglRenderEntry(void *argument) {
    (void)argument;
    for (;;) {
        service_turns_of_others++;
        x1_xglSleep();
    }
}

void x1_xglStudioEntry(void *argument) {
    (void)argument;
    for (;;) {
        service_turns_of_others++;
        x1_xglSleep();
    }
}

void x1_ControlEntry(void *argument) {
    (void)argument;
    test_paths();
    test_loads();
    test_archive();
    test_script();
    test_limits();
    test_loaders();
    test_arena();
    test_model_handle();
    x1_GameResourceInit(0, AREA);
    x1_resource_mem_close();
    zrt_coop_request_exit(0);
}

int main(void) {
    FILE *probe = fopen(PACK_PATH, "rb");
    ZmemInfo info;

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
    /* The render pack is mounted when it is there. The resource system reads the main pack. */
    probe = fopen(RENDER_PACK_PATH, "rb");
    if (probe) {
        fclose(probe);
        if (zfs_mount_pack(files, RENDER_PACK_PATH, 0, 0) != 0) {
            printf("cannot mount %s\n", RENDER_PACK_PATH);
            return 1;
        }
    }

    x1_files_set_system(files);
    x1_overlay_init();
    x1_xglCdInitial();
    x1_xglThreadInitial();
    x1_xglThreadRotate();

    zmem_info(&info);
    CHECK_INT(info.live_blocks, 0);
    printf("%d checks, %d failures, %u limit events, %d turns of the stand-in threads\n", checks, failures,
           x1_resource_limit_count(), service_turns_of_others);
    return failures ? 1 : 0;
}
