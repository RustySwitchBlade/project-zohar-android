/* The battle pilot of the port, see x2_battle_pilot.h. */
#include "x2_battle_pilot.h"

#include "x2_battle_report.h"
#include "x2_battle_tools.h"
#include "main/game_data.h"
#include "main/pad.h"
#include "main/pad_buttons.h"
#include "ov01/battle_init.h"
#include "ov01/choice_menu.h"
#include "ov01/data_box.h"
#include "ov01/unit_cmd.h"
#include "ov01/unit_tbl.h"

#include <string.h>

/* Frames between two presses of a chain, which lets the hit of the first play, and before the
 * first press of a unit's input. */
#define PRESS_GAP 45
#define FIRST_WAIT 20
/* Frames between the Circle presses outside a unit's input. */
#define TAP_GAP 12
/* Frames of one unit's input after which the chain is given up for a wait. */
#define INPUT_LIMIT 900
/* Frames one step of a menu plan may take before the plan backs out. */
#define STEP_LIMIT 90
/* Under this percent of its hit points a party member is healed. */
#define HEAL_PERCENT 35
#define ITEM_USES_MAX 3
/* The unit flags of the target selection: the stage bits in BattleState.flags, the highlight and the
 * think-controlled bit of a unit. */
#define STAGE_CURSOR 0x4
#define UNIT_HIGHLIGHT 0x10
#define UNIT_THINK 0x20
/* The command panel's rows (battle_init.c's slot rows): the wait is the first row of the first column and the
 * items the third. */
#define ROW_WAIT 0
#define ROW_ITEMS 2
#define PARTY_KEY_LIMIT 16

typedef enum Plan { PLAN_NONE, PLAN_ATTACK, PLAN_ITEM, PLAN_WAIT, PLAN_BACK } Plan;

static struct {
    int enabled;
    unsigned long frame;
    BattleUnit *unit;     /* the unit the plan is for */
    unsigned long turn;   /* the turn count when the plan began */
    Plan plan;
    int sequence;         /* attack: the presses of the chain done */
    int first_zone;       /* the chain: 0 Square Square, 1 Triangle Triangle, 2 Square Triangle, 3 Triangle Square */
    int wait;             /* frames to hold before the next press */
    int unit_frames;      /* frames the unit has had the input */
    int step_frames;      /* frames in the current menu step */
    int last_mode;
    int items_used;
    int item_failed;
    int visited;          /* the item plan has reached the target of the item */
    int attack_flip;
    unsigned long tap_frame;
} pilot;

void x2_battle_pilot_enable(int on) {
    pilot.enabled = on != 0;
}

int x2_battle_pilot_enabled(void) {
    return pilot.enabled;
}

void x2_battle_pilot_begin(void) {
    const int enabled = pilot.enabled;
    const int flip = pilot.attack_flip;

    memset(&pilot, 0, sizeof(pilot));
    pilot.enabled = enabled;
    pilot.attack_flip = flip;
}

void x2_battle_pilot_end(void) {
    pilot.unit = 0;
    pilot.plan = PLAN_NONE;
}

/* The lowest hit point percent among the living party units, 100 when there is none. */
static int lowest_percent(void) {
    BattleUnit **units;
    int count = x2_unitTblGet(0, &units);
    int i, lowest = 100;

    for (i = 0; i < count; i++) {
        const StatBlock *stats;

        if (!units[i] || (units[i]->flags & UNIT_FLAG_DOWN))
            continue;
        stats = units[i]->stats;
        if (stats->maxHp > 0) {
            const int percent = (int)((long long)stats->hp * 100 / stats->maxHp);

            if (percent < lowest)
                lowest = percent;
        }
    }
    return lowest;
}

static int plan_ok_for_item(BattleUnit *unit) {
    return pilot.items_used < ITEM_USES_MAX && !pilot.item_failed && lowest_percent() < HEAL_PERCENT &&
           x2_dataSlotKeyTest(unit, 13) != 0;
}

/* The press of the plan this frame, or 0. */
static int attack_press(void) {
    /* The chains of three presses that the key table has for every character: the zones in turn. */
    static const int chain[4][3] = {{PAD_SQUARE, PAD_SQUARE, PAD_CIRCLE},
                                    {PAD_TRIANGLE, PAD_TRIANGLE, PAD_CIRCLE},
                                    {PAD_SQUARE, PAD_TRIANGLE, PAD_CIRCLE},
                                    {PAD_TRIANGLE, PAD_SQUARE, PAD_CIRCLE}};
    int button;

    if (pilot.wait > 0) {
        pilot.wait--;
        return 0;
    }
    button = chain[pilot.first_zone][pilot.sequence];
    pilot.sequence++;
    pilot.wait = PRESS_GAP;
    if (pilot.sequence >= 3)
        pilot.sequence = 0;
    return button;
}

/* Moves the command panel's cursor to the row of the first column and presses Circle. */
static int panel_press(int row) {
    if (pilot.wait > 0) {
        pilot.wait--;
        return 0;
    }
    pilot.wait = 2;
    if (x2_menuWepSpPanelCursorGet() != 0)
        return PAD_LEFT;
    if (x2_menuWepSpPanelRowCountGet() < row)
        return PAD_DOWN;
    if (x2_menuWepSpPanelRowCountGet() > row)
        return PAD_UP;
    return PAD_CIRCLE;
}

/* The press of a menu plan from the state of the battle menu. */
static int menu_press(BattleUnit *unit, int mode) {
    const int target_row = pilot.plan == PLAN_ITEM ? ROW_ITEMS : ROW_WAIT;

    (void)unit;
    if (mode != pilot.last_mode) {
        pilot.last_mode = mode;
        pilot.step_frames = 0;
        pilot.wait = 3;
    }
    if (pilot.step_frames++ > STEP_LIMIT) {
        /* A step that does not go on: back out and let the plan fall to the next. */
        x2_battle_report_pilot(unit->stats->key, X2_BATTLE_PILOT_GIVE_UP, mode);
        if (pilot.plan == PLAN_ITEM)
            pilot.item_failed = 1;
        pilot.plan = PLAN_BACK;
        pilot.step_frames = 0;
    }
    if (pilot.plan == PLAN_BACK) {
        if (mode == BATTLE_MENU_KEYS) {
            pilot.plan = PLAN_NONE;
            return 0;
        }
        pilot.wait = 3;
        return PAD_CROSS;
    }
    if (pilot.wait > 0) {
        pilot.wait--;
        return 0;
    }
    switch (mode) {
    case BATTLE_MENU_KEYS: return PAD_CROSS;
    case BATTLE_MENU_PANEL: return panel_press(target_row);
    case BATTLE_MENU_ITEMS:
    case BATTLE_MENU_ITEM_TARGET: return PAD_CIRCLE;
    default: return 0;
    }
}

/* The plan for the unit that has the input now. */
static int unit_input(BattleUnit *unit) {
    const BattleState *state = x2_manWorkGet();
    const int mode = state->menuMode;
    const unsigned long turn = x2_battle_report_turns();

    if (unit != pilot.unit || turn != pilot.turn) {
        pilot.unit = unit;
        pilot.turn = turn;
        pilot.plan = PLAN_NONE;
        pilot.sequence = 0;
        pilot.unit_frames = 0;
        pilot.item_failed = 0;
        pilot.visited = 0;
        pilot.wait = FIRST_WAIT;
        pilot.last_mode = -1;
    }
    pilot.unit_frames++;
    if (pilot.plan == PLAN_NONE && pilot.wait > 0)
        pilot.wait--;
    if (pilot.plan == PLAN_NONE && mode == BATTLE_MENU_KEYS && pilot.wait <= 0) {
        if (plan_ok_for_item(unit)) {
            pilot.plan = PLAN_ITEM;
            pilot.items_used++;
            x2_battle_report_pilot(unit->stats->key, X2_BATTLE_PILOT_ITEM, lowest_percent());
        } else {
            pilot.plan = PLAN_ATTACK;
            pilot.first_zone = pilot.attack_flip++ & 3;
            pilot.sequence = 0;
            pilot.wait = 0;
            x2_battle_report_pilot(unit->stats->key, X2_BATTLE_PILOT_ATTACK, pilot.first_zone);
        }
    }
    if (pilot.unit_frames > INPUT_LIMIT && pilot.plan != PLAN_WAIT && pilot.plan != PLAN_BACK) {
        pilot.plan = PLAN_BACK; /* back out of whatever is open, then wait */
        pilot.unit_frames = INPUT_LIMIT - STEP_LIMIT;
        x2_battle_report_pilot(unit->stats->key, X2_BATTLE_PILOT_WAIT, mode);
        pilot.wait = 0;
    }
    switch (pilot.plan) {
    case PLAN_ATTACK:
        /* A menu that is open (a refused chain does not open one) or a key held: leave it to the chain. */
        return mode == BATTLE_MENU_KEYS || mode == BATTLE_MENU_KEY_HELD ? attack_press() : 0;
    case PLAN_ITEM:
        if (mode == BATTLE_MENU_ITEM_TARGET)
            pilot.visited = 1;
        if (pilot.visited && (mode == BATTLE_MENU_KEYS || mode == BATTLE_MENU_END)) {
            /* The item was used: the rest of the input is an attack. */
            pilot.plan = PLAN_NONE;
            pilot.item_failed = 1;
            return 0;
        }
        return menu_press(unit, mode);
    case PLAN_WAIT:
        return menu_press(unit, mode);
    case PLAN_BACK:
        if (mode == BATTLE_MENU_KEYS) {
            /* Backed out: from here the unit waits. */
            pilot.plan = pilot.unit_frames >= INPUT_LIMIT - STEP_LIMIT ? PLAN_WAIT : PLAN_NONE;
            pilot.last_mode = -1;
            pilot.wait = 3;
            return 0;
        }
        pilot.wait = 3;
        return PAD_CROSS;
    default: return 0;
    }
}

/* True when a party unit has the input: the cursor stage of the target selection holds a unit that
 * the think scripts do not run. */
static BattleUnit *input_unit(void) {
    const BattleState *state = x2_manWorkGet();
    BattleUnit *unit = state->current;

    if (!(state->flags & STAGE_CURSOR) || !unit || unit->stats == 0)
        return 0;
    if ((unit->flags & UNIT_THINK) || !(unit->flags & UNIT_HIGHLIGHT) || unit->stats->key >= PARTY_KEY_LIMIT)
        return 0;
    return unit;
}

void x2_battle_pilot_pad(void) {
    PadRecord *pad = &x2_PadData[0];
    int buttons = 0;

    if (!pilot.enabled)
        return;
    pilot.frame++;
    if (x2_battle_tools_in_battle()) {
        BattleUnit *unit = input_unit();

        if (unit) {
            buttons = unit_input(unit);
        } else {
            pilot.unit = 0;
            pilot.plan = PLAN_NONE;
            /* Messages, the victory and the enemies' turns do not need the buttons, but a message waits for
             * Circle. */
            if (pilot.frame - pilot.tap_frame >= TAP_GAP) {
                pilot.tap_frame = pilot.frame;
                buttons = PAD_CIRCLE;
            }
        }
    } else if (x2_battle_tools_after_battle() && x2_gameWork.encounterReaction != -1) {
        /* The result screens read Circle, held and pressed. */
        if (pilot.frame - pilot.tap_frame >= TAP_GAP) {
            pilot.tap_frame = pilot.frame;
            buttons = PAD_CIRCLE;
        }
    } else {
        return;
    }
    /* The battle reads the pressed, held and repeated words of the direction group and the button words. */
    pad->directionPressed = (unsigned short)buttons;
    pad->directionHeld = (unsigned short)buttons;
    pad->directionRepeated = (unsigned short)buttons;
    pad->pressed = (unsigned short)buttons;
    pad->held = (unsigned short)buttons;
    pad->repeated = (unsigned short)buttons;
}
