#include "x2_overlay.h"
#include "x2_achievements.h"

#include "common.h"
#include "main/xgl_render.h"
#include "main/game_data.h"
#include "main/msg_slot_core.h"
#include "main/pt_member.h"
#include "main/xgl_mc_request.h"
#include "ov01/battle_init.h"
#include "ov01/calc.h"
#include "ov01/choice_menu.h"
#include "ov01/data_record_get.h"
#include "ov01/sb_vm.h"
#include "ov01/scene.h"
#include "ov01/unit_cmd.h"
#include "x2_script_hooks.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

extern MsgWindow x2_msgWindow;

/* The set's two discs. The second has a program of its own, so its data carry both serial numbers. */
static const ZGameAchievementDisc kDiscs[] = {
    {"SLUS-20892, SLUS-21133", 0, "1ed66275ae625a901408161803875a19"},
    {"SLUS-20892", 0, "1ed66275ae625a901408161803875a19"},
    {"SLUS-21133", 0, "3fbbc0056dca779ccfcce9941badb1e6"},
};

extern SaveBattleSlots x2_battleSlotTable;
extern int x2_slotRecordTable[0x100];
extern short x2_dataBoxQuantityTable1[0x100];
extern short x2_dataBoxQuantityTable2[0x100];
extern short x2_dataBoxQuantityTable3[0x100];
extern short x2_dataBoxQuantityTable4[0x100];
extern PartyTakenBits x2_ptMemberTakenTable[10];
extern unsigned char x2_questFlags[];
extern int x2_achSwimsuitShown(void); /* main/save_screen.c */
extern int x2_battleResultState;
extern unsigned char x2_mapSceneScriptBuffer[0x20000];

/* The values the set reads are laid out as the original had them; these hold the port's copies to it. */
_Static_assert(sizeof(GameWork) == 0x1B30 && offsetof(GameWork, resourceId) == 0x20 &&
                   offsetof(GameWork, eventFlags) == 0x1520 && offsetof(GameWork, panelValue) == 0x1B24,
               "the game's work block");
_Static_assert(sizeof(StatBlock) == 0x108 && offsetof(StatBlock, expLevel) == 0x13 && offsetof(StatBlock, hp) == 0x5C &&
                   offsetof(StatBlock, key) == 0x62,
               "a battle block");
_Static_assert(sizeof(SaveBattleSlots) == 16 * 0x108 && sizeof(PartyTakenBits) == 0x2B &&
                   offsetof(struct EventSlot, skillPointMultiplier) == 8,
               "the tables");
_Static_assert(offsetof(SbThread, sp) == 4, "a script thread");

/* Blocks the port keeps whole, in the original's layout. */
typedef struct Mapped {
    uint32_t address, size;
    const void *start;
} Mapped;

static const Mapped kMapped[] = {
    {0x002B5D90, sizeof(GameWork), &x2_gameWork},                   /* the map, the event flags, the timers */
    {0x003C6DC0, sizeof(x2_mapSceneScriptBuffer), x2_mapSceneScriptBuffer}, /* the map's script and its variables */
    {0x003ECA40, 0x24, x2_questFlags},                              /* the good samaritan jobs */
    {0x0061B380, sizeof(x2_battleSlotTable), &x2_battleSlotTable},  /* the characters' battle blocks */
    {0x0061C400, sizeof(x2_slotRecordTable), x2_slotRecordTable},   /* what each has learned */
    {0x0061C800, 0x200, x2_dataBoxQuantityTable1},                  /* the items held, by kind */
    {0x0061CA00, 0x200, x2_dataBoxQuantityTable2},
    {0x0061CC00, 0x200, x2_dataBoxQuantityTable3},
    {0x0061CE00, 0x200, x2_dataBoxQuantityTable4},
    {0x0069D8F8, sizeof(x2_battleResultState), &x2_battleResultState}, /* the step of the results screen */
    {0x006A5880, sizeof(x2_ptMemberTakenTable), x2_ptMemberTakenTable}, /* the skill lines */
};

/* The original's addresses of what needs more than a copy. */
#define ENDING_ADDRESS 0x0011FBB4     /* two words that the ending leaves behind */
#define PUZZLE_TEXT_ADDRESS 0x00888800   /* "lass Upg" of the bookstore puzzle's reward line in the original's memory */
#define SWIMSUIT_TEXT_ADDRESS 0x008DAF3C /* "Geri" of "Geriatric Swimsuit" in the original's print queue */
#define UNIT_MODELS_ADDRESS 0x00804930 /* three halfwords: the models of the party's units in battle */
#define UNIT_SLOTS_ADDRESS 0x00ABBDF0 /* nine unit objects */
#define UNIT_SLOT_SIZE 0x1F0u
/* 0x00ABDE0C (move flag) is untraced and intentionally left unmapped so rcheevos disables only that achievement. */
#define MENU_CURSOR_ADDRESS 0x00AC109C /* the battle command menu: column, then row */
#define PARTY_POOL_ADDRESS 0x00AC16A0
#define ENEMY_POOL_ADDRESS 0x00AC1EE0
#define EVENT_SLOT_ADDRESS 0x00AC2460
#define SCENE_FRAMES_ADDRESS 0x00AC4194
#define SCRIPT_DEPTH_ADDRESS 0x00AC51CC /* the stack in use by the first script thread */
/* The first block of the resource area, which starts at 0x1000000, where a battle's script is read to. The place is
 * the port's own measure of it, laid out as the original's. */
#define BATTLE_SCRIPT_ADDRESS 0x0112D600
#define BATTLE_SCRIPT_SIZE 0x12000

#define MAP_ID_GAME_END 0x1B91 /* game_over.c's name */

/* Whether the message window shows the reward of the bookstore's hardest puzzle, "You obtained Class Upgrade C
 * x10!". The set knows it by those letters where the original had the line in memory. */
static int puzzle_reward_shown(void) {
    for (int i = 0; i <= x2_msgWindow.current_index && i < MSG_SLOT_COUNT; i++) {
        const MsgSlot *slot = &x2_msgWindow.slots[i];

        if (slot->slot_type == MSG_SLOT_TYPE_TEXT && (slot->flags & MSG_SLOT_ACTIVE) && slot->u.text.start != NULL &&
            strstr(slot->u.text.start, "Class Upgrade C") != NULL)
            return 1;
    }
    return 0;
}

/* The models of the party's units, in the order of their unit slots, as the original's loader listed them. */
static void unit_models(uint16_t models[3]) {
    int count = 0;

    memset(models, 0, 3 * sizeof(models[0]));
    if (x2_overlay_current() != 1)
        return;
    for (int i = 0; i < 9 && count < 3; i++) {
        const BattleUnit *unit = x2_achUnitSlot(i);

        if (!(unit->slotFlags & OV01_OBJECT_IN_USE) || unit->stats == NULL || unit->stats->key <= 0 ||
            unit->stats->key >= 16)
            continue;
        const unsigned char *record = x2_batUnitRecordGet(unit->stats->key);
        if (record != NULL)
            memcpy(&models[count++], record + 0x1E, sizeof(models[0]));
    }
}

/* One word of a unit object, which the port lays out otherwise. */
static int unit_word(int index, uint32_t offset, uint32_t *word) {
    switch (offset) {
    case 0x134:
    case 0x138:
    case 0x140:
        break;
    default:
        return 0; /* not kept: the bytes are unmapped, not zero */
    }
    if (x2_overlay_current() != 1) {
        *word = 0;
        return 1;
    }
    const BattleUnit *unit = x2_achUnitSlot(index);

    switch (offset) {
    case 0x134: *word = (uint32_t)unit->commandQueue.lastIndex; return 1;
    case 0x138: *word = (uint32_t)unit->commandQueue.flag; return 1; /* the frames the command has waited */
    case 0x140: *word = (uint32_t)unit->commandCode; return 1;
    default: return 0;
    }
}

static int read_byte(uint32_t address, uint8_t *out) {
    for (size_t i = 0; i < sizeof kMapped / sizeof kMapped[0]; i++) {
        const Mapped *m = &kMapped[i];

        if (address >= m->address && address - m->address < m->size) {
            *out = ((const uint8_t *)m->start)[address - m->address];
            return 1;
        }
    }

    uint32_t word = 0, at = 0;

    if (address >= ENDING_ADDRESS && address < ENDING_ADDRESS + 8) {
        at = address - ENDING_ADDRESS;
        if (x2_gameWork.mapId == MAP_ID_GAME_END)
            word = at < 4 ? 0x01938000u : 0x100u;
    } else if (address >= UNIT_MODELS_ADDRESS && address < UNIT_MODELS_ADDRESS + 6) {
        uint16_t models[3];

        unit_models(models);
        *out = ((const uint8_t *)models)[address - UNIT_MODELS_ADDRESS];
        return 1;
    } else if (address >= SWIMSUIT_TEXT_ADDRESS && address < SWIMSUIT_TEXT_ADDRESS + 4) {
        *out = x2_achSwimsuitShown() ? (uint8_t)"Geri"[address - SWIMSUIT_TEXT_ADDRESS] : 0;
        return 1;
    } else if (address >= PUZZLE_TEXT_ADDRESS && address < PUZZLE_TEXT_ADDRESS + 8) {
        *out = puzzle_reward_shown() ? (uint8_t)"lass Upg"[address - PUZZLE_TEXT_ADDRESS] : 0;
        return 1;
    } else if (address >= UNIT_SLOTS_ADDRESS && address < UNIT_SLOTS_ADDRESS + 9 * UNIT_SLOT_SIZE) {
        const uint32_t offset = (address - UNIT_SLOTS_ADDRESS) % UNIT_SLOT_SIZE;

        at = offset & 3;
        if (!unit_word((int)((address - UNIT_SLOTS_ADDRESS) / UNIT_SLOT_SIZE), offset - at, &word))
            return 0;
    } else if (address >= MENU_CURSOR_ADDRESS && address < MENU_CURSOR_ADDRESS + 8) {
        at = address - MENU_CURSOR_ADDRESS;
        word = x2_overlay_current() == 1
                   ? (uint32_t)(at < 4 ? x2_menuWepSpPanelCursorGet() : x2_menuWepSpPanelRowCountGet())
                   : 0;
    } else if (address >= PARTY_POOL_ADDRESS && address < PARTY_POOL_ADDRESS + 8 * sizeof(StatBlock)) {
        *out = x2_overlay_current() == 1 ? ((const uint8_t *)x2_achBattlePool(0))[address - PARTY_POOL_ADDRESS] : 0;
        return 1;
    } else if (address >= ENEMY_POOL_ADDRESS && address < ENEMY_POOL_ADDRESS + 5 * sizeof(StatBlock)) {
        *out = x2_overlay_current() == 1 ? ((const uint8_t *)x2_achBattlePool(1))[address - ENEMY_POOL_ADDRESS] : 0;
        return 1;
    } else if (address >= EVENT_SLOT_ADDRESS && address < EVENT_SLOT_ADDRESS + sizeof(struct EventSlot)) {
        *out = x2_overlay_current() == 1 ? ((const uint8_t *)x2_actStepCounterGet())[address - EVENT_SLOT_ADDRESS] : 0;
        return 1;
    } else if (address >= SCENE_FRAMES_ADDRESS && address < SCENE_FRAMES_ADDRESS + 4) {
        at = address - SCENE_FRAMES_ADDRESS;
        word = x2_overlay_current() == 1 ? (uint32_t)x2_ov01SceneFrameCount() : 0;
    } else if (address >= SCRIPT_DEPTH_ADDRESS && address < SCRIPT_DEPTH_ADDRESS + 4) {
        at = address - SCRIPT_DEPTH_ADDRESS;
        word = x2_overlay_current() == 1 ? (uint32_t)x2_sbThreadTableGet()[0].sp : 0;
    } else if (address >= BATTLE_SCRIPT_ADDRESS && address < BATTLE_SCRIPT_ADDRESS + BATTLE_SCRIPT_SIZE) {
        /* Zero before the field has taken the block. */
        *out = x2_gameLinks.resBuffer != NULL
                   ? ((const uint8_t *)x2_gameLinks.resBuffer)[address - BATTLE_SCRIPT_ADDRESS]
                   : 0;
        return 1;
    } else {
        return 0;
    }
    *out = (uint8_t)(word >> (8 * (at & 3)));
    return 1;
}

/* A read that leaves what the port knows reads as nothing, as a whole. */
static uint32_t read_mapped(uint32_t address, uint8_t *buffer, uint32_t num_bytes) {
    for (uint32_t i = 0; i < num_bytes; i++)
        if (!read_byte(address + i, &buffer[i]))
            return 0;
    return num_bytes;
}

/* The frames of the 60 Hz screens. The set counts the step of the results screen, which is one. */
static uint64_t screen_frames(void) {
    return x2_xglRenderPaces[X2_RENDER_PACE_FIELD].fieldMillionths / 1000000u;
}

static int at_title(void) {
    return x2_overlay_current() == 2; /* the logos and the title */
}

const ZGameAchievements x2_achievements = {
    .discs = kDiscs,
    .disc_count = sizeof kDiscs / sizeof kDiscs[0],
    .read = read_mapped,
    .screen_frames = screen_frames,
    .at_title = at_title,
};
