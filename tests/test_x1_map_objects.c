/* The map objects (main/init_uwamono_sys.c, create_evt_item_get_task.c, init_map_door.c,
 * init_map_trap.c) against the converted pack: Game() entered in the field scene cf0209 the
 * way a story jump enters it, with the real script host, the real resource system and the
 * real map, until its script has created its objects through Toolkit.getPeer.
 *
 * The expected behaviour comes from documentation/game/map-and-units.md:
 *   - Toolkit.getPeer of a xeno.Uwamono calls Unit_CreateUwamono, which takes a map unit,
 *     marks it active and not drawn, sets the work area's optional values to -1 and installs
 *     InitUwamono; the first update reads the type that the script wrote with Unit.setArgs
 *   - an item box (type 4) takes the resident box model (0x7008: Tre_002), a box shape of
 *     0.3 by 0.5 by 0.2 and MAP_updateUnitItemBox and MAP_drawUnitItemBox
 *   - a door (type 1) is a part of the map model: its basis is the part's matrix, its
 *     position the matrix's translation
 *   - HitCheckMapUnit and HitCheckMapUnitPosSize return the first active, visible unit whose
 *     shape overlaps the circle (actors count with 1.5 times their radius against a box),
 *     CrossCheckMapUnit and CrossPointUwamono test a segment against the shapes
 *   - writing 1 to the signal byte (+0x1A4) opens the box: it plays its sound, queues the
 *     item get task, which gives the item of its ItemBoxTbl row and sets the story flag
 *     ITEM_COLLECTED_FLAG_BASE + itemNo, and runs the opening animation to state 3
 *
 * The box is opened the way a script does it: Unit.setArgs(4, 1, 1) on its object.
 *
 * Exit code 77 means that the pack is not there and the test was skipped. */
#include "main/Undulate.h"
#include "main/act_1.h"
#include "main/data.h"
#include "main/exm_2.h"
#include "main/find_native_method.h"
#include "main/game.h"
#include "main/game_loop_state.h"
#include "main/init_uwamono_sys.h"
#include "main/init_vm.h"
#include "main/jni.h"
#include "main/jthread.h"
#include "main/res_get_path.h"
#include "main/script.h"
#include "main/toolkit.h"
#include "main/xgl_cd.h"
#include "main/xgl_flags.h"
#include "main/xgl_thread.h"
#include "nml_model_set.h"
#include "main/control_entry.h"
#include "init_vm.h"
#include "jni.h"
#include "res_get_path.h"
#include "x1_files.h"
#include "x1_script_mem.h"
#include "zohar/zdbg.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"
#include "zohar/zrt.h"
#include "zohar/zstep.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "x1_test_data.h"

#undef printf

#define PACK_PATH X1_TEST_MAIN_PACK
#define SCENE_EVENT 209 /* data\scene\cf0209.txt: a corridor with an item box and a door */
#define FRAME_LIMIT 600
#define SETTLE_FRAMES 20 /* frames after the scene's first frame before the checks */
#define ITEM_COLLECTED_FLAG_BASE 0x79EC7
#define ITEM_BOX_SERIAL 0x7008
#define ITEM_BOX_RESIDENT 7 /* Tre_002 */
#define DOOR_SERIAL 0x0d

extern MapUnitRecord x1_MapUnit[MAP_UNIT_COUNT];
extern Actor x1_actor[ACTOR_COUNT];
float x1_UnduCheck(float *sample, void *move, UnduParam *param);
void x1_UnduParamInit(UnduParam *param);
void x1_MAP_updateUnitItemBox(MapUnitRecord *unit);
void x1_MAP_drawUnitItemBox(MapUnitRecord *unit);
void x1_MAP_updateUnitDoor(MapUnitRecord *unit);
void x1_MAP_updateUnitSpecialSymbol(MapUnitRecord *unit);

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

/* The movie player: a movie ends at once. */
void x1_GameMpeg2Play(char *name, int mode) {
    (void)name;
    (void)mode;
}

/* The capture of the shown picture that the map change fade takes needs a picture. */
void x1_xglRenderDrawFlipPk(void *packet) {
    (void)packet;
}

/* ---- Unit.getPeer calls of the scene ---- */
static int uwamono_peers;

static int test_hook(JThread *thread, JavaMethod *method, VMSlot *arguments, VMSlot *result, int bound) {
    (void)thread;
    (void)arguments;
    (void)result;
    (void)bound;
    if (method != 0 && method->name != 0 && strcmp(method->name->bytes, "getPeer") == 0)
        uwamono_peers++;
    return 0;
}

/* ---- Calling a native of the library the way the interpreter does ---- */
static JThread *caller;
static VMSlot slots[8];

static JavaMethod *native_method(const char *class_name, const char *name, const char *descriptor) {
    JavaClass *clazz = x1_loadClass(x1_loadConstString(class_name, -1), 0);

    for (int index = 0; clazz && index < clazz->methodCount; index++) {
        JavaMethod *candidate = &clazz->methods[index];

        if (candidate->name && candidate->descriptor && strcmp(candidate->name->bytes, name) == 0 &&
            strcmp(candidate->descriptor->bytes, descriptor) == 0)
            return candidate;
    }
    return 0;
}

/* Unit.setArgs(offset, value, size) on the object of a unit. */
static int unit_set_args(MapUnitRecord *unit, int offset, int value, int size) {
    JavaMethod *method = native_method("xeno/Unit", "setArgs", "(III)V");

    if (method == 0 || unit->sequence == 0)
        return 0;
    if (caller == 0)
        caller = x1_JNI_createThread(JTHREAD_KIND_DEFAULT, 4, 64);
    x1_slotSetPtr(&slots[0], unit->sequence);
    slots[1].i = offset;
    slots[2].i = value;
    slots[3].i = size;
    x1_callNativeMethod(caller, method, slots, slots);
    return 1;
}

/* ---- The checks, run from the frame hook ---- */
static int frames;
static int scene_frames;
static int done;
static MapUnitRecord *box;
static int box_index;
static int open_frame = -1;
static int box_states_seen;
static int item_before;
static int money_before;
static int open_checked;

static int find_unit(int serial) {
    for (int i = 0; i < MAP_UNIT_COUNT; i++) {
        if (x1_MapUnit[i].serial == serial && (x1_MapUnit[i].flags & MAP_UNIT_ACTIVE))
            return i;
    }
    return -1;
}

/* A probe actor at a place, with the body radius of the actors. */
static Actor probe;

static void probe_at(const Vector4 *position, float radius) {
    memset(&probe, 0, sizeof(probe));
    probe.position = *position;
    probe.body_radius = radius;
}

static void check_objects(void) {
    int door_index;
    MapUnitRecord *door;
    SubMapLoadState *map = x1_GameLoopState.map;
    NmlModel *map_model = map != 0 ? map->lex_file : 0;
    Vector4 point;
    Vector4 start;
    Vector4 end;
    Vector4 result;
    float along;
    int hits;

    printf("frame %d: %d Toolkit.getPeer calls, map %d\n", frames, uwamono_peers, x1_GameLoopState.map_number);
    for (int i = 0; i < MAP_UNIT_COUNT; i++) {
        const MapUnitRecord *unit = &x1_MapUnit[i];

        if (unit->serial != -1)
            printf("  unit %2d serial %#06x type %2d flags %#010x shape %2d pos %7.3f %7.3f %7.3f dims %.2f %.2f "
                   "%.2f\n",
                   i, (unsigned)(unsigned short)unit->serial, unit->uwamono.type, unit->flags, unit->uwamono.shape,
                   unit->position.x, unit->position.y, unit->position.z, unit->dimensions.x, unit->dimensions.y,
                   unit->dimensions.z);
    }
    CHECK(uwamono_peers > 0);

    /* The resident objects of InitUwamonoSys. */
    for (int i = 0; i < UWAMONO_RESIDENT_COUNT; i++) {
        CHECK(x1_uwares_tbl[i] != 0 && x1_nmlModelLexDataCheck(x1_uwares_tbl[i]) == 0);
        CHECK(x1_xtxres_tbl[i] != 0 && memcmp(x1_xtxres_tbl[i], "XTX", 3) == 0);
    }
    CHECK_NEAR(x1_GameLoopState.shoot_range, 3.0, 0.0);

    /* The item box. */
    box_index = find_unit(ITEM_BOX_SERIAL);
    CHECK(box_index >= 0);
    if (box_index < 0)
        return;
    box = &x1_MapUnit[box_index];
    CHECK_INT(box->uwamono.type, UWAMONO_TYPE_ITEM_BOX);
    CHECK(box->sequence != 0); /* the Java object of Toolkit.getPeer */
    CHECK(box->update == x1_MAP_updateUnitItemBox);
    CHECK(box->draw == x1_MAP_drawUnitItemBox);
    CHECK((box->flags & (MAP_UNIT_ACTIVE | MAP_UNIT_ITEM_BOX)) == (MAP_UNIT_ACTIVE | MAP_UNIT_ITEM_BOX));
    CHECK(box->model == x1_uwares_tbl[ITEM_BOX_RESIDENT]);
    CHECK(box->resourceStatus == x1_xtxres_tbl[ITEM_BOX_RESIDENT]);
    CHECK(box->part_matrix != 0 && (unsigned char *)box->part_matrix > (unsigned char *)box->model);
    CHECK_INT(box->uwamono.shape, UWAMONO_SHAPE_BOX);
    CHECK_NEAR(box->dimensions.x, 0.3, 1e-6);
    CHECK_NEAR(box->dimensions.y, 0.5, 1e-6);
    CHECK_NEAR(box->dimensions.z, 0.2, 1e-6);
    CHECK(box->basis == box->matrix);
    CHECK_INT(box->actionSub, 0);
    CHECK((short)box->uwamono.itemNo >= 0 && (short)box->uwamono.itemNo < ITEM_BOX_COUNT);
    CHECK_INT(x1_xglFlagsGet1(ITEM_COLLECTED_FLAG_BASE + (short)box->uwamono.itemNo), 0);
    printf("item box: unit %d, item %d (category %d, entry %d, count %d, money %d), linked unit %d\n", box_index,
           (short)box->uwamono.itemNo, x1_ItemBoxTbl[box->uwamono.itemNo].category,
           x1_ItemBoxTbl[box->uwamono.itemNo].index, x1_ItemBoxTbl[box->uwamono.itemNo].count,
           x1_ItemBoxTbl[box->uwamono.itemNo].money, box->uwamono.linkUnit);

    /* The door: a part of the map model. */
    door_index = find_unit(DOOR_SERIAL);
    CHECK(door_index >= 0);
    if (door_index >= 0 && map_model != 0) {
        Matrix4 *parts = (Matrix4 *)((unsigned char *)map_model + map_model->weightedMatrixOffset);

        door = &x1_MapUnit[door_index];
        CHECK_INT(door->uwamono.type, UWAMONO_TYPE_DOOR);
        CHECK(door->update == x1_MAP_updateUnitDoor);
        CHECK(door->basis == parts[DOOR_SERIAL]);
        CHECK_NEAR(door->position.x, parts[DOOR_SERIAL][3][0], 1e-6);
        CHECK_NEAR(door->position.z, parts[DOOR_SERIAL][3][2], 1e-6);
    }

    /* Actors against the box: inside, at the edge of the margin along the box's width, and
     * outside it. A box counts an actor with 1.5 times its radius. */
    probe_at(&box->position, 0.35f);
    hits = x1_HitCheckMapUnit(&probe);
    CHECK_INT(hits, box_index);
    CHECK_INT(x1_HitCheckMapUnitPosSize(&box->position, 0.0f), box_index);
    CHECK_INT(x1_HitCheckMapUnitPos(&box->position), box_index);
    along = box->dimensions.x + 0.35f * 1.5f - 0.05f;
    point = box->position;
    point.x += along * box->basis[0][0];
    point.z += along * box->basis[0][2];
    probe_at(&point, 0.35f);
    CHECK_INT(x1_HitCheckMapUnit(&probe), box_index);
    along = box->dimensions.x + 0.35f * 1.5f + 0.05f;
    point = box->position;
    point.x += along * box->basis[0][0];
    point.z += along * box->basis[0][2];
    probe_at(&point, 0.35f);
    CHECK(x1_HitCheckMapUnit(&probe) != box_index);
    /* Above the box's height an actor passes over it, below its foot by more than 1.8 too. */
    point = box->position;
    point.y += box->dimensions.y * 0.9f + 0.1f;
    probe_at(&point, 0.35f);
    CHECK(x1_HitCheckMapUnit(&probe) != box_index);

    /* A segment through the box crosses it, one beside it does not. */
    start = box->position;
    end = box->position;
    start.x -= 2.0f * box->basis[2][0];
    start.z -= 2.0f * box->basis[2][2];
    end.x += 2.0f * box->basis[2][0];
    end.z += 2.0f * box->basis[2][2];
    CHECK_INT(x1_CrossCheckMapUnit(&start, &end), box_index);
    start.x += 3.0f * box->basis[0][0];
    start.z += 3.0f * box->basis[0][2];
    end.x += 3.0f * box->basis[0][0];
    end.z += 3.0f * box->basis[0][2];
    CHECK(x1_CrossCheckMapUnit(&start, &end) != box_index);

    /* A move toward the box stops before it: the stop point lies on the segment, nearer to
     * the start than the box's centre. */
    start = box->position;
    end = box->position;
    start.x -= 2.0f * box->basis[2][0];
    start.z -= 2.0f * box->basis[2][2];
    end.x += 2.0f * box->basis[2][0];
    end.z += 2.0f * box->basis[2][2];
    CHECK_INT(x1_CrossPointUwamono(&start, &end, 0.35f, &result), 1);
    {
        float to_box = hypotf(box->position.x - start.x, box->position.z - start.z);
        float to_stop = hypotf(result.x - start.x, result.z - start.z);

        CHECK(to_stop < to_box);
        CHECK_NEAR(result.y, start.y, 1e-6);
    }

    /* The box is closed: the aim mask of an item box is 0, so neither the player nor an enemy
     * breaks it. */
    CHECK_INT(x1_CheckBrokenMapUnit(box), 0);

    /* Open it the way the scripts do: the signal byte through Unit.setArgs. */
    if (x1_ItemBoxTbl[box->uwamono.itemNo].money != 0) {
        money_before = x1_dataMoneyBoxChk();
    } else {
        item_before = x1_dataBoxChk(x1_ItemBoxTbl[box->uwamono.itemNo].category,
                                     x1_ItemBoxTbl[box->uwamono.itemNo].index);
    }
    CHECK(unit_set_args(box, 4, 1, 1));
    CHECK_INT(box->uwamono.signal, 1);
    open_frame = frames;
}

static void check_open(void) {
    const ItemBoxEntry *row = &x1_ItemBoxTbl[box->uwamono.itemNo];

    printf("frame %d: box state %d, sequence %d, states seen %#x\n", frames, box->actionSub, box->sequenceNo,
           box_states_seen);
    CHECK_INT(box->actionSub, 3);
    /* The signal is read on the next update, which goes on to state 1 at once. */
    CHECK_INT(box_states_seen, 0xe);
    CHECK_INT(box->sequenceNo, 17);
    CHECK_INT(x1_xglFlagsGet1(ITEM_COLLECTED_FLAG_BASE + (short)box->uwamono.itemNo), 1);
    if (row->money != 0) {
        CHECK_INT(x1_dataMoneyBoxChk(), money_before + row->money);
    } else {
        /* One for a count of 1, else the count up to the display limit. */
        int given = row->count == 1 ? 1 : row->count > DATA_BOX_QUANTITY_MAX ? DATA_BOX_QUANTITY_MAX : row->count;
        int expected = item_before + (given > 0 ? given : 0);

        if (expected > DATA_BOX_QUANTITY_MAX)
            expected = DATA_BOX_QUANTITY_MAX;
        CHECK_INT(x1_dataBoxChk(row->category, row->index), expected);
    }
    /* The box plays its opening with the resident lid matrix turned. */
    CHECK(box->flags & MAP_UNIT_NO_DRAW);
    CHECK(box->update == x1_MAP_updateUnitItemBox);
    if (box->uwamono.linkUnit >= 0) {
        MapUnitRecord *owner = &x1_MapUnit[box->uwamono.linkUnit];

        CHECK_INT(owner->uwamono.signal, 1);
        CHECK_NEAR(owner->position.x, box->position.x, 1e-6);
    }
    open_checked = 1;
}

static void end_of_frame(void) {
    frames++;
    if (x1_GameLoopState.current_event_id == SCENE_EVENT && x1_GameLoopState.map != 0)
        scene_frames++;
    if (open_frame < 0 && scene_frames == SETTLE_FRAMES && !done) {
        check_objects();
        if (open_frame < 0)
            done = 1;
    } else if (open_frame >= 0 && !done) {
        box_states_seen |= 1 << box->actionSub;
        if (frames == open_frame + 30) {
            check_open();
            done = 1;
        }
    }
    if (done || frames >= FRAME_LIMIT)
        x1_GameLoopState.flags |= GAME_FLAG_QUIT;
}

static void frame_hook(int stage) {
    if (stage == GAME_HOOK_FRAME_END)
        end_of_frame();
}

/* GameRadarInit runs after Game() has cleared the frame hook: the test installs its own. */
void x1_GameRadarInit(void) {
    x1_GameLoopState.frame_hook = frame_hook;
}

/* The scene's start ends the capture tool (Runtime.CaptureEnd), which puts back the frame
 * hook it found before a capture: none. No capture runs here, so the test's hook stays. */
void x1_tyaCaptureEnd(void) {}

/* ---- The test ---- */
static int reports[3];

static bool on_assert(void *user, int kind, const char *file, int line, const char *text) {
    (void)user;
    (void)file;
    (void)line;
    if (kind >= 0 && kind < 3)
        reports[kind]++;
    printf("report %d: %s\n", kind, text);
    return true;
}

void x1_overlay_load(int overlay);
void x1_InitializeSystem(void);
void x1_TitleGameInit(void);

void x1_ControlEntry(void *argument) {
    (void)argument;
    x1_setNativeHook(test_hook);
    memset(&x1_GameLoopState, 0, sizeof(x1_GameLoopState));
    x1_GameLoopState.current_event_id = SCENE_EVENT;
    x1_GameLoopState.kindDetail = 0;
    x1_overlay_load(1);
    x1_Game();

    printf("frames run: %d, %d in the scene\n", frames, scene_frames);
    CHECK(open_frame >= 0);
    CHECK(open_checked);
    printf("reports: %d invariant, %d limit, %d original bug\n", reports[0], reports[1], reports[2]);
    CHECK_INT(reports[0], 0);
    zrt_coop_request_exit(0);
}

/* The render and studio threads have nothing to do without a picture. */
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

static ZpkPack *pack;
static ZfsSystem *files;

/*
 * Regression check for the Encephalon cave (cf2500 / MC_KAS16) behind breakable wall part[15]:
 * sliding against part[15] at 30/60/120/240 Hz must keep Shion on the cave floor (never snap
 * up onto the overhead cave roof at y ~= +2.5), must not leak 0x4000 into attrMask, and must
 * still allow smooth horizontal wall sliding.
 */
static void check_cf2500_cave_nyuru(void) {
    ZfsFile *fid = zfs_open(files, "data\\map\\MC_KAS16.id");
    ZfsFile *flex = zfs_open(files, "data\\map\\MC_KAS16.lex");
    ZmemScope *scope;
    void *id_data;
    unsigned char *lex_data;
    int id_size, lex_size;
    NmlModel *model;
    Matrix4 *parts;
    const float dts[4] = {1.0f, 0.5f, 0.25f, 0.125f};
    int di, ang, step;
    int pops = 0;

    CHECK(fid != 0);
    CHECK(flex != 0);
    if (!fid || !flex) {
        if (fid) zfs_close(fid);
        if (flex) zfs_close(flex);
        return;
    }

    scope = zmem_scope_open(ZMEM_SESSION, "cf2500_cave");
    id_size = (int)zfs_size(fid);
    id_data = zmem_alloc(scope, (size_t)id_size + 16u, 16u, "MC_KAS16.id");
    zfs_read(fid, 0, id_data, id_size);
    zfs_close(fid);

    lex_size = (int)zfs_size(flex);
    lex_data = zmem_alloc(scope, (size_t)lex_size + 16u, 16u, "MC_KAS16.lex");
    zfs_read(flex, 0, lex_data, lex_size);
    zfs_close(flex);

    x1_UnduInit((union UnduColiBlob *)id_data);
    model = (NmlModel *)lex_data;
    parts = (Matrix4 *)(lex_data + model->weightedMatrixOffset);

    for (di = 0; di < MAP_UNIT_COUNT; di++) {
        x1_MapUnit[di].serial = -1;
    }
    x1_MapUnit[0].serial = 15;
    x1_MapUnit[0].flags = MAP_UNIT_ACTIVE;
    x1_MapUnit[0].uwamono.type = UWAMONO_TYPE_KOWARE;
    x1_MapUnit[0].uwamono.shape = UWAMONO_SHAPE_BOX;
    x1_MapUnit[0].basis = parts[15];
    x1_MapUnit[0].position.x = parts[15][3][0];
    x1_MapUnit[0].position.y = parts[15][3][1];
    x1_MapUnit[0].position.z = parts[15][3][2];
    x1_MapUnit[0].position.w = 1.0f;
    x1_MapUnit[0].dimensions.x = 1.0f;
    x1_MapUnit[0].dimensions.y = 2.0f;
    x1_MapUnit[0].dimensions.z = 0.5f;

    for (di = 0; di < 4; di++) {
        float dt = dts[di];
        for (ang = 0; ang < 360; ang += 1) {
            float a1 = (float)ang * (6.2831853f / 360.0f);
            Actor *p = &x1_actor[0];
            memset(p, 0, sizeof(*p));
            x1_UnduParamInit(&p->ground_query);
            p->status_flags = 0x1910;
            p->body_radius = 0.25f;
            p->position.x = -17.0f;
            p->position.y = -0.45f;
            p->position.z = 6.50f;
            p->position.w = 1.0f;
            p->position.y = x1_UnduCheck(&p->position.x, 0, &p->ground_query);

            for (step = 0; step < 200; step++) {
                float a = (step < 60) ? a1 : ((step / 8) % 2 == 0 ? a1 : a1 + 2.8f);
                Vector4 before = p->position;
                UnduParam query_before = p->ground_query;
                float fall;
                float fh;

                p->velocity.x = sinf(a) * 0.1016f;
                p->velocity.z = cosf(a) * 0.1016f;
                p->acceleration.y = -0.05f;
                fall = zstep_fall(p->velocity.y, p->acceleration.y, dt);
                p->velocity.y = fall;
                if (dt != 1.0f) {
                    p->velocity.x *= dt;
                    p->velocity.z *= dt;
                }
                p->position.x += p->velocity.x;
                p->position.z += p->velocity.z;
                x1_HitCheckMapUnitWithNyuru(p);
                if (p->position.y > 0.5f) {
                    pops++;
                    break;
                }
                p->velocity.x = p->position.x - before.x;
                p->velocity.z = p->position.z - before.z;
                p->status_flags = (p->status_flags & 0xfff8) | 2;
                p->position.x = before.x;
                p->position.z = before.z;
                fh = x1_UnduCheck(&p->position.x, &p->velocity, &p->ground_query);
                if (fh != UNDU_NO_HEIGHT && p->position.y < fh) {
                    p->position.y = fh;
                    p->velocity.y = 0.0f;
                }
                if (x1_HitCheckMapUnit(p) != -1) {
                    p->position = before;
                    p->ground_query = query_before;
                }
                if (p->position.y > 0.5f) {
                    pops++;
                    break;
                }
            }
            CHECK((p->status_flags & 0x4000) == 0);
        }
    }
    CHECK_INT(pops, 0);

    /* Confirm smooth horizontal sliding along part[15] still works. */
    {
        Actor *p = &x1_actor[0];
        float start_x;
        memset(p, 0, sizeof(*p));
        x1_UnduParamInit(&p->ground_query);
        p->status_flags = 0x1910;
        p->body_radius = 0.25f;
        p->position.x = -17.08f;
        p->position.y = -0.38f;
        p->position.z = 6.72f;
        p->position.w = 1.0f;
        p->position.y = x1_UnduCheck(&p->position.x, 0, &p->ground_query);
        start_x = p->position.x;
        for (step = 0; step < 30; step++) {
            Vector4 before = p->position;
            UnduParam query_before = p->ground_query;
            float fh;
            p->velocity.x = sinf(0.7f) * 0.1016f * 0.5f;
            p->velocity.z = cosf(0.7f) * 0.1016f * 0.5f;
            p->velocity.y = -0.025f;
            p->position.x += p->velocity.x;
            p->position.z += p->velocity.z;
            x1_HitCheckMapUnitWithNyuru(p);
            p->velocity.x = p->position.x - before.x;
            p->velocity.z = p->position.z - before.z;
            p->status_flags = (p->status_flags & 0xfff8) | 2;
            p->position.x = before.x;
            p->position.z = before.z;
            fh = x1_UnduCheck(&p->position.x, &p->velocity, &p->ground_query);
            if (fh != UNDU_NO_HEIGHT && p->position.y < fh) {
                p->position.y = fh;
                p->velocity.y = 0.0f;
            }
            if (x1_HitCheckMapUnit(p) != -1) {
                p->position = before;
                p->ground_query = query_before;
            }
        }
        CHECK(p->position.x - start_x > 0.10f);
        CHECK(p->position.y < 0.0f);
    }

    zmem_scope_close(scope);
}

int main(void) {
    FILE *probe_file = fopen(PACK_PATH, "rb");
    setvbuf(stdout, 0, _IONBF, 0);
    if (!probe_file) {
        printf("skipped: %s does not exist\n", PACK_PATH);
        return 77;
    }
    fclose(probe_file);
    zrt_float_mode_enter();
    if (zmem_reserve(ZMEM_DEFAULT_RANGE) != 0) {
        printf("cannot reserve the game range\n");
        return 1;
    }
    zdbg_set_assert_handler(on_assert, 0);
    files = zfs_create(2);
    if (!files || zfs_mount_pack(files, PACK_PATH, 0, &pack) != 0) {
        printf("cannot mount %s\n", PACK_PATH);
        return 1;
    }
    x1_files_set_system(files);
    /* The work area and the subsystems, as the boot of the game sets them up. */
    x1_InitializeSystem();
    x1_xglThreadInitial();
    x1_xglThreadRotate();
    check_cf2500_cave_nyuru();
    x1_script_mem_close();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
