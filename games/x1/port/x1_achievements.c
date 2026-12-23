#include "x1_overlay.h"
#include "x1_achievements.h"

#include "main/enemy_1.h"
#include "main/exm_2.h"
#include "main/find_native_method.h"
#include "x1_script_debug.h"
#include "x1_script_mem.h"
#include "main/game_loop_state.h"
#include "main/msg_init.h"
#include "main/sc_get.h"
#include "main/sdv.h"
#include "main/xgl_mc.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The North American disc, and the undub made from it, which has the same boot program. The
 * Japanese disc has no set. */
static const ZGameAchievementDisc kDiscs[] = {
    {"SLUS-20469", 0, "ec63a5dd23ee76bc5e270d5af5840a2b"},
    {"Undub v1.0b", 0, "ec63a5dd23ee76bc5e270d5af5840a2b"},
};

/* Battle state that is private to its file (src/ov01). */
extern const void *x1_achUnitRecords(int enemies, int *count, unsigned int *stride);
extern const void *x1_achBattleCursor(void);
extern const void *x1_achStatCommand(void);
extern const void *x1_achCameraParam(void);
extern const void *x1_achThinkContexts(unsigned int *size);
extern const void *x1_achEventTimer(void);
extern const void *x1_achDrawCounters(void);
extern const void *x1_achOwnedCards(unsigned int *size);
extern const void *x1_achRobotGame(void);
extern const void *x1_achIntermission(void);
extern unsigned char *x1_WindowTexAddrGet(int texture_slot);
extern const void *x1_achWindowTextTail(void);

/* A time code that one of three ways to the arrival at Second Miltia tests. The port does not keep it;
 * read as zero that way never counts, and the two others, which it does keep, still do. */
static const uint32_t kNotKept;
extern MapUnitRecord x1_MapUnit[MAP_UNIT_COUNT];
extern MsgBuffer x1_msg_buffer[];
extern EnemyWorkEntry x1_enepc[];

_Static_assert(offsetof(EnemyWorkEntry, chase_frame) == 0x6E && offsetof(ScriptTask, parameters) == 0x30,
               "the fields of the original");

/* A range of the original memory and where the port keeps it now, byte for byte as the original laid
 * it out. The table is filled from the addresses the set reads. */
typedef struct Mapped {
    uint32_t address, size;
    const void *(*where)(uint32_t *limit); /* the start of the range now, null while it does not exist */
    int overlay;                           /* owning overlay number, or 0 for main program memory */
} Mapped;

/* Defined in main/sdv.c; no header declares them. */
extern unsigned char x1_orgData[33][0x180];
extern GamePlayerRecord x1_plChaData[16];

_Static_assert(sizeof(x1_plChaData) == 0xA80 && sizeof(x1_itmBox) == 0x1FE, "the tables of the original");

#define WHERE(name, object)                    \
    static const void *name(uint32_t *limit) { \
        (void)limit;                           \
        return object;                         \
    }
WHERE(save_data, x1_SaveData)
WHERE(unit_records, x1_orgData)
WHERE(character_records, x1_plChaData)
WHERE(item_box, x1_itmBox)
WHERE(weapon_box, x1_wpnBox)
WHERE(event_box, x1_evtBox)
WHERE(think_buffer, x1_thinkBuf)
/* The loop state holds pointers, so its fields lie elsewhere than in the original: field by field. */
WHERE(mode, &x1_GameLoopState.kind)
WHERE(scene, &x1_GameLoopState.flags)
_Static_assert(offsetof(GameLoopState, entrance) == offsetof(GameLoopState, map_number) + 2, "map number, then entrance");

/* The map number and the entrance. A jump sets the event at once and the map while it loads, which took the console
 * many frames: the sets look for the new event on the map it came from. The port loads within one frame, so the map
 * number that they see keeps its value for one check after the event has changed. */
static struct {
    int16_t map, entrance;
} seen_place;
static int32_t seen_event;
static int16_t previous_map; /* the map number of the check before */
static int place_seen;

static const void *map_number(uint32_t *limit) {
    (void)limit;
    if (!place_seen)
        return &x1_GameLoopState.map_number;
    seen_place.entrance = x1_GameLoopState.entrance;
    return &seen_place;
}

WHERE(battle_cursor, x1_achBattleCursor())
WHERE(stat_command, x1_achStatCommand())
WHERE(camera_param, x1_achCameraParam())
WHERE(event_timer, x1_achEventTimer())

WHERE(draw_counters, x1_achDrawCounters())
/* Single fields of native structures, at the original's place of each. */
WHERE(chase_frame, &x1_enepc[11].chase_frame)
/* The first script task as the original laid it out: 0x70 bytes in which its three pointers take 4
 * bytes each. The port's struct holds 8-byte pointers, so it is copied into that layout. */
#define TASK_POINTERS (3 * sizeof(void *))
#define TASK_PLAIN (sizeof(ScriptTaskParameters) - TASK_POINTERS)
#define TASK_TAIL (offsetof(ScriptTask, unmodeled_6A) + 6 - offsetof(ScriptTask, branch_depth))
_Static_assert(offsetof(ScriptTaskParameters, missile_subtype) == TASK_POINTERS && TASK_PLAIN == 0x18 &&
                   offsetof(ScriptTask, branch_depth) == 0x30 + sizeof(ScriptTaskParameters) && TASK_TAIL == 0x1C,
               "the script task of the original");

static const void *script_task(uint32_t *limit) {
    static unsigned char view[0x70];
    (void)limit;
    const ScriptTask *task = &x1__scriptWork[0].tasks[0];
    const void *const pointers[3] = {task->parameters.source, task->parameters.target, task->parameters.parent};
    memcpy(view, task, 0x30);
    for (int i = 0; i < 3; i++) {
        const uint32_t low = (uint32_t)(uintptr_t)pointers[i];
        const uint32_t encoded = pointers[i] ? (low ? low : 1u) : 0u;
        memcpy(view + 0x30 + 4 * i, &encoded, 4);
    }
    memcpy(view + 0x3C, (const unsigned char *)&task->parameters + TASK_POINTERS, TASK_PLAIN);
    memcpy(view + 0x54, (const unsigned char *)task + offsetof(ScriptTask, branch_depth), TASK_TAIL);
    return view;
}
WHERE(message_state, &x1_msg_buffer[0].active)

static const void *owned_cards(uint32_t *limit) {
    unsigned int size = 0;
    const void *base = x1_achOwnedCards(&size);
    *limit = size;
    return base;
}

WHERE(robot_game, x1_achRobotGame())
WHERE(window_tail, x1_achWindowTextTail())
WHERE(arrival_time_code, &kNotKept)
WHERE(intermission, x1_achIntermission())

/* The window texture buffer. The results after a battle load the menu's texture over the field's,
 * and the set counts battles by one of the pixels that then change. */
static const void *window_texture(uint32_t *limit) {
    static const unsigned char none[0x40800];
    (void)limit;
    const unsigned char *texture = x1_WindowTexAddrGet(0);
    return texture ? texture : none;
}

/* The drill minigame's stage script (scene ST0160) marks a cleared round in its field SUCCESS,
 * which lay in the script machine's memory. 0 while that script is not there. */
static const void *drill_success(uint32_t *limit) {
    static const unsigned char none[4];
    (void)limit;
    for (const JThread *t = x1_script_debug_first_thread(); t; t = x1_script_debug_next_thread(t)) {
        if (!t->object || !x1_script_ptr_ok(t->object, sizeof(ObjectHeader)))
            continue;
        const JavaClass *clazz = x1_objectClass(t->object);
        if (!clazz || !clazz->name || !clazz->name->bytes || !clazz->fields || strcmp(clazz->name->bytes, "ST0160") != 0)
            continue;
        for (int i = clazz->staticFieldCount; i < clazz->fieldCount; i++) {
            const struct SceneField *field = &clazz->fields[i];
            if (field->name && field->name->bytes && strcmp(field->name->bytes, "SUCCESS") == 0) {
                if (field->location.offset >= 0 &&
                    x1_script_ptr_ok((const unsigned char *)t->object + field->location.offset, 1))
                    return (const unsigned char *)t->object + field->location.offset;
                return none;
            }
        }
    }
    return none;
}

static const void *think_contexts(uint32_t *limit) {
    unsigned int size = 0;
    const void *base = x1_achThinkContexts(&size);
    *limit = size;
    return base;
}

/* The units of a battle: records of 0x180 bytes in the original, which here have their pointers
 * after them and so lie farther apart. */
#define UNIT_RECORD 0x180u
static const struct {
    uint32_t address, count;
} kUnits[] = {{0x00A57E90, 7}, {0x00A58910, 5}};

static uint32_t read_units(uint32_t address, uint8_t *buffer, uint32_t size) {
    for (int side = 0; side < 2; side++) {
        const uint32_t offset = address - kUnits[side].address;
        if (address < kUnits[side].address || offset >= kUnits[side].count * UNIT_RECORD)
            continue;
        const uint32_t within = offset % UNIT_RECORD;
        const uint32_t n = size < UNIT_RECORD - within ? size : UNIT_RECORD - within;
        if (x1_overlay_current() != 1) {
            memset(buffer, 0, n);
            return n;
        }
        int count;
        unsigned int stride;
        const uint8_t *base = (const uint8_t *)x1_achUnitRecords(side, &count, &stride);
        const uint32_t record = offset / UNIT_RECORD;
        if (!base || count <= 0 || record >= (uint32_t)count || stride < UNIT_RECORD)
            return 0;
        memcpy(buffer, base + (size_t)record * stride + within, n);
        return n;
    }
    return 0;
}

/* The work area of a map unit's kind, which keeps the original's offsets within itself
 * (main/exm_2.h). The record around it does not. */
#define MAP_UNITS 0x0047AD20u
#define MAP_UNIT_RECORD 0x300u
#define MAP_UNIT_WORK 0x1A0u
#define MAP_UNIT_WORK_SIZE 0x80u

static uint32_t read_map_units(uint32_t address, uint8_t *buffer, uint32_t size) {
    const uint32_t offset = address - MAP_UNITS;
    if (address < MAP_UNITS || offset >= MAP_UNIT_COUNT * MAP_UNIT_RECORD)
        return 0;
    const uint32_t within = offset % MAP_UNIT_RECORD - MAP_UNIT_WORK;
    if (within >= MAP_UNIT_WORK_SIZE) /* also before the area: the difference wraps */
        return 0;
    const uint32_t n = size < MAP_UNIT_WORK_SIZE - within ? size : MAP_UNIT_WORK_SIZE - within;
    memcpy(buffer, x1_MapUnit[offset / MAP_UNIT_RECORD].work_area + within, n);
    return n;
}

static const Mapped kMapped[] = {
    {0x0033868C, 4, mode, 0},             /* kind, kindDetail */
    {0x00338690, 0x14, scene, 0},         /* flags, base_flags, current_event_id, event_sub_id, shoot_control */
    {0x001F4C08, 4, arrival_time_code, 0},
    {0x001F4E00, 0xC, robot_game, 12},    /* the A.G.W.S. battle (ov12): wins, then the stage */
    {0x003386D0, 4, map_number, 0},       /* map_number, entrance */
    {0x003A010E, 2, chase_frame, 0},      /* enepc[11] */
    {0x0040D3A0, 0x140, draw_counters, 0},
    {0x0041E3D0, 0x70, script_task, 0},
    {0x00422940, 0x3180, unit_records, 0},
    {0x00425AC0, 0xA80, character_records, 0},
    {0x00426540, 0x1FE, item_box, 0},
    {0x00426740, 0x1FE, weapon_box, 0},
    {0x00426D40, 0x1FE, event_box, 0},
    {0x00436F40, 0x4000, think_buffer, 0},
    {0x004917B0, MC_SAVE_DATA_SIZE, save_data, 0},
    {0x004DD7C6, 2, window_tail, 0},      /* tcomponent[0].queue.tail */
    {0x008FC200, 0x40800, window_texture, 0},
    {0x00998768, 4, message_state, 0},    /* msg_buffer[0] */
    {0x00AFFD08, 1, drill_success, 0},
    {0x00C008D0, 4, intermission, 0},
    {0x00A57B58, 8, battle_cursor, 1},    /* scenarioPtr: count, index (ov01) */
    {0x00A57B74, 4, stat_command, 1},     /* statUnit.cmd (ov01) */
    {0x00A57B84, 4, camera_param, 1},     /* camEv.param (ov01) */
    {0x00A59A10, 0x1D0, think_contexts, 1}, /* ov01 */
    {0x00A5A2E4, 4, event_timer, 1},      /* ov01 */
    {0x00A4FA20, 150 * 2, owned_cards, 10}, /* ov10 */
};

static uint32_t read_mapped(uint32_t address, uint8_t *buffer, uint32_t size) {
    for (size_t i = 0; i < sizeof(kMapped) / sizeof(kMapped[0]); i++) {
        const Mapped *m = &kMapped[i];
        if (address < m->address || address - m->address >= m->size)
            continue;
        const uint32_t offset = address - m->address;
        if (m->overlay != 0 && x1_overlay_current() != m->overlay) {
            const uint32_t n = size < m->size - offset ? size : m->size - offset;
            memset(buffer, 0, n);
            return n;
        }
        uint32_t limit = m->size;
        const uint8_t *base = (const uint8_t *)m->where(&limit);
        if (!base)
            return 0;
        const uint32_t avail = limit < m->size ? limit : m->size;
        if (offset >= avail)
            return 0;
        const uint32_t n = size < avail - offset ? size : avail - offset;
        memcpy(buffer, base + offset, n);
        return n;
    }
    const uint32_t n = read_units(address, buffer, size);
    return n ? n : read_map_units(address, buffer, size);
}

/* Overlay 2 is the title and, while the program says so, the U.M.N. terminal. */
static int at_title(void) {
    return x1_overlay_current() == 2 && !x1_overlay_umn_running();
}

/* At the title nothing is kept, so that the place left does not show as the old map of a save loaded next. */
static void new_frame(void) {
    if (at_title()) {
        place_seen = 0;
        return;
    }
    seen_place.map = place_seen && seen_event != x1_GameLoopState.current_event_id ? previous_map
                                                                                    : x1_GameLoopState.map_number;
    previous_map = x1_GameLoopState.map_number;
    seen_event = x1_GameLoopState.current_event_id;
    place_seen = 1;
}

const ZGameAchievements x1_achievements = {
    kDiscs,
    (int)(sizeof(kDiscs) / sizeof(kDiscs[0])),
    read_mapped,
    NULL, /* screen_frames: its 60 Hz screens count logic frames */
    new_frame,
    at_title,
};
