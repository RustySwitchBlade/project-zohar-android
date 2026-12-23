#include "common.h"
#include "main/text_marker.h"
#include "main/sef.h"
#include "x2_battle_report.h"
#include "x2_cheats.h"
#include "main/xenoActor.h"
#include "ov01/mons_slot_run.h"
#include "ov01/obj_slot.h"
#include "ov01/data_file_load.h"
#include "main/game_camera.h"
#include "ov01/data_unit_org_get.h"
#include "ov01/unit_cmd.h"
#include "ov01/mons_slot.h"
#include "ov01/unit_tbl.h"
#include "ov01/unit_fade.h"
#include "ov01/mons_slot_show.h"
#include "ov01/calc.h"
#include "ov01/cmd_exec.h"
#include "ov01/data_record_get.h"
#include "ov01/think_dispatch.h"
#include "ov01/data_box.h"
#include "ov01/menu.h"
#include "ov01/choice_menu.h"
#include "ov01/scene_load.h"
#include "ov01/menu_unit_panel_open.h"
#include "ov01/menu_icon_list.h"
#include "ov01/menu_combo_panel.h"
#include "ov01/menu_panel.h"
#include "ov01/deco_flags.h"
#include "ov01/screen_flash.h"
#include "ov01/screen_fill.h"
#include "ov01/handle_state.h"
#include "ov01/snd_play.h"

/* Command list entries; the fifo ring runs over them. */
#define CMD_LIST_COUNT 0x20

/* One cmdList entry (0x20 bytes in the original): the unit, then the command body. */
typedef struct CmdListEntry {
    BattleUnit *unit;
    CmdListBody body;
} CmdListEntry;

extern CmdListEntry x2_cmdList[CMD_LIST_COUNT];
/* The command fifo ring (struct FifoRing, ov01/obj_slot.h). */
extern struct FifoRing x2_cmdFifo; /* the fifo over the cmdList entries */

/* Records of eventQueueTable (eventQueueReserve stops at this count). */
#define EVENT_QUEUE_COUNT 0x40

extern EventQueueEntry x2_eventQueueTable[EVENT_QUEUE_COUNT];
extern int x2_eventQueueCount;
extern int x2_eventQueueCursor;
/* Cleared with the event queue: eventRetryCount counts the runs of a record whose
 * handler is not done yet, eventStepStarted is a handler's own flag (unitBindRequest
 * sets it once the bind load runs); both are cleared when a record is done. */
extern int x2_eventRetryCount;
extern int x2_eventStepStarted;


/* cmdSystemInit: clears the command list and fifo, the event table and its counters. The four counters are
 * cleared in one chained assignment: as four statements gcc loads their addresses in the other order. */
void x2_cmdSystemInit(void) {
    memset(x2_cmdList, 0, sizeof(x2_cmdList));
    x2_fifoInit(&x2_cmdFifo, CMD_LIST_COUNT);
    memset(x2_eventQueueTable, 0, sizeof(x2_eventQueueTable));
    x2_eventStepStarted = x2_eventRetryCount = x2_eventQueueCursor = x2_eventQueueCount = 0;
}

/* cmdListPtrGet: the command fifo and the command list, through two out pointers. */
void x2_cmdListPtrGet(void **fifo_out, void **list_out) {
    *fifo_out = &x2_cmdFifo;
    *list_out = x2_cmdList;
}

/* cmdListSet: queues one unit's command record at the fifo's write position. */
void x2_cmdListSet(BattleUnit *unit, CmdListBody *command) {
    void *fifo;
    void *list;
    CmdListEntry *entry;

    x2_cmdListPtrGet(&fifo, &list);
    entry = (CmdListEntry *)list + x2_fifoEdGet(fifo);
    entry->unit = unit;
    entry->body = *command;
    x2_fifoPush(fifo);
}

int x2_cmdExecute(BattleUnit *unit, CmdListBody *command);

/* battleExecNorm: clears the event queue counters, then runs the head command of the list unless its unit is
 * down and pops it; returns 0 when the list is empty, else 1. */
int x2_battleExecNorm(void) {
    void *fifo;
    void *list;
    CmdListEntry *entry;
    BattleUnit *unit;
    CmdListBody *body;

    /* One chained assignment: four separate stores give the same stores with the lui order reversed. */
    x2_eventStepStarted = x2_eventRetryCount = x2_eventQueueCursor = x2_eventQueueCount = 0;
    x2_cmdListPtrGet(&fifo, &list);
    if (x2_fifoNumGet(fifo) == 0) {
        return 0;
    }
    entry = (CmdListEntry *)list + x2_fifoStGet(fifo);
    unit = entry->unit;
    body = &entry->body;
    if (!(unit->flags & UNIT_FLAG_DOWN)) {
        x2_cmdExecute(unit, body);
    }
    x2_fifoPop(fifo);
    return 1;
}

/* cmdExecute: runs one command body, a switch on its kind, queueing events on the way. Its command record
 * (UnitCommandRecord, cmd_exec.h) is queued as a CmdListBody (eventQueueAddUnitCommand) and run as the unit's
 * Ov01Command. UNIT_CMD_TURN_AIM carries its aim point in Ov01Command.point and, in the attackKind word that becomes
 * Ov01Command.poseIndex (read by unitCmdTurn), whether the unit turns to that point. */

/* The key row entry a unit takes over as its technique when calcStatusHitRoll turns a command on it. */
#define KEY_ROW_SWAP_CODE 2
/* A unit that only poses in place instead of moving to its target: a target in battle state 3, or a target with
 * default code bit 0 against a technique with hit flag 0x200 used by unit key 2 or 4. */
#define TARGET_STATE_STAND_OFF 3
#define TARGET_DEFAULT_CODE_STAND_OFF 1
#define TEC_HIT_STAND_OFF 0x200
#define STAND_OFF_UNIT_KEY_A 4
#define STAND_OFF_UNIT_KEY_B 2
/* Techniques with these codes make the unit wait for code step CODE_WAIT_STEP first (UNIT_CMD_CODE_WAIT). */
#define TEC_CODE_WAIT_FIRST 0x22
#define TEC_CODE_WAIT_COUNT 4
#define CODE_WAIT_STEP 4
/* The move commands (UNIT_CMD_MOVE_CHA .. UNIT_CMD_MOVE_POS_HOVER) a target may still be running. */
#define UNIT_CMD_MOVES_COUNT (UNIT_CMD_MOVE_POS_HOVER - UNIT_CMD_MOVE_CHA + 1)
/* StatBlock.facing is in radians; the spawn request takes the angle in whole degrees. */
#define RADIANS_PER_DEGREE 0.017453292f

void x2_eventQueueAdd(int kind, EventQueueArgs *args);
void x2_eventQueueAddUnitCommand(BattleUnit *object, CmdListBody *args);
void x2_cmdAttackQueueAndSpend(BattleUnit *unit, CmdListBody *command);
void x2_cmdCombinedEtherRun(BattleUnit *unit, CmdListBody *command, EventQueueArgs *args);
void x2_cmdPairRun(BattleUnit *unit, CmdListBody *command, EventQueueArgs *args);
BattleUnit *x2_cmdFindFirstTarget(BattleUnit *unit, CmdListBody *body);

/*
 * Runs one command body of unit (the head of the command list) and queues the events and unit commands it needs.
 * A technique, lookup or item command finds its first target (calcStatusHitRoll may turn a technique on the
 * attacker: the target then acts with its key row technique), moves or poses the unit, aims a technique at all
 * targets, and runs the action through the pair, the stock or the plain path. The think end brings the unit back,
 * a swap spawns the unit's replacement, a leave command goes to every unit of the side. Returns 0 when a command
 * finds no target, else 1.
 * Forms that keep the original's code: every case ends with break and one return 1 follows the switch (the case
 * tails then cross-jump as in the original), the think end sets code before command, and the swap reads all its
 * values before it stores them.
 */
int x2_cmdExecute(BattleUnit *unit, CmdListBody *body) {
    UnitCommandRecord command;
    EventQueueArgs args;
    BattleUnit **units;
    BattleUnit *target;
    BattleUnit *other;
    BattleUnit *swap;
    Ov01Command *current;
    StatBlock *stats;
    float *point;
    TableKeyRow *keyRow;
    int flagged;
    int count;
    int found;
    int code;
    int index;
    int angle;
    int i;
    int swapped;

    /* PORT: the battle report: who acts with what. */
    x2_battle_report_command(unit->stats->key, body->command, body->code, body->pairIndex);
    switch (body->command) {
    case CMD_KIND_TECHNIQUE:
    case CMD_KIND_LOOKUP:
    case CMD_KIND_ITEM:
        args.unit = unit;
        x2_eventQueueAdd(EVENT_KIND_WAIT_UNIT_QUEUE, &args);
        if (body->command == CMD_KIND_TECHNIQUE) {
            body->code = x2_battleEffectResolve(unit, body->code, (BattleUnit *)body->arg.target);
        }
        target = x2_cmdFindFirstTarget(unit, body);
        if (target == 0) {
            return 0;
        }
        if (body->command == CMD_KIND_TECHNIQUE && x2_calcStatusHitRoll(unit, target, body->code) != 0) {
            swap = target;
            target = unit;
            unit = swap;
            body->arg.target = (intptr_t)target;
            swapped = 1;
            keyRow = x2_tableKeyRowGet(unit->stats->key);
            body->code = keyRow->entries[KEY_ROW_SWAP_CODE];
            unit->stats->counterGauge = 0;
            x2_menuPanelShow();
            target = x2_cmdFindFirstTarget(unit, body);
            if (target == 0) {
                return 0;
            }
        } else {
            swapped = 0;
        }
        unit->commandTarget = (intptr_t)target;
        unit->commandCode = body->code;
        if (body->command != CMD_KIND_ITEM) {
            flagged = x2_tecRecordGet(body->code)->flags & TEC_FLAG_SCRIPT_FLAGGED;
            if (flagged == 0 &&
                (target->stats->breakState == TARGET_STATE_STAND_OFF ||
                 ((target->stats->defaultHeightZone & TARGET_DEFAULT_CODE_STAND_OFF) &&
                  (x2_tecRecordGet(body->code)->hitFlags & TEC_HIT_STAND_OFF) &&
                  (unit->stats->key == STAND_OFF_UNIT_KEY_A || unit->stats->key == STAND_OFF_UNIT_KEY_B)))) {
                if (!(unit->flags & UNIT_FLAG_POSED_OUT)) {
                    if (unit->flags & UNIT_FLAG_MOVED_OUT) {
                        command.body.command = UNIT_CMD_PHASE_0E_WAIT;
                        x2_eventQueueAddUnitCommand(unit, &command.body);
                    } else {
                        command.body.command = UNIT_CMD_POSE_ARRIVE;
                        x2_eventQueueAddUnitCommand(unit, &command.body);
                    }
                    unit->flags |= UNIT_FLAG_POSED_OUT;
                }
            } else if (flagged == 0 && !(unit->flags & (UNIT_FLAG_MOVED_OUT | UNIT_FLAG_POSED_OUT))) {
                command.body.command = UNIT_CMD_MOVE_CHA;
                x2_eventQueueAddUnitCommand(unit, &command.body);
                unit->flags |= UNIT_FLAG_MOVED_OUT;
            }
            if (body->command == CMD_KIND_TECHNIQUE && flagged != 0 &&
                x2_tecRecordGet(body->code)->techClass != TEC_GATE_PAIR) {
                if (!(x2_tecRecordGet(body->code)->flags & TEC_TARGET_ALL)) {
                    command.full.command = UNIT_CMD_TURN_AIM;
                    command.body.attackKind = 0;
                    x2_eventQueueAddUnitCommand(unit, &command.body);
                } else if (unit->stats->key < UNIT_KEY_OTHER_FIRST && x2_tecRecordGet(body->code)->code == 0) {
                    /* Aims at the middle of the targets the technique applies to. */
                    point = command.full.point;
                    found = 0;
                    point[0] = point[1] = point[2] = 0.0f;
                    count = x2_unitTblGet(x2_calcTrg2PE(unit, x2_tecRecordGet(body->code)->flags), &units);
                    for (i = 0; i < count; i++) {
                        other = units[i];
                        if (other == 0 || (other->flags & UNIT_FLAG_DOWN)) {
                            continue;
                        }
                        if (x2_battleEffectApplies(unit, body->code, other) != 0) {
                            found++;
                            point[0] += units[i]->pose.position.x;
                            point[2] += units[i]->pose.position.z;
                        }
                    }
                    point[0] = zgs_console_div(point[0], (float)found);
                    point[2] = zgs_console_div(point[2], (float)found);
                    command.full.command = UNIT_CMD_TURN_AIM;
                    command.body.attackKind = 1;
                    x2_eventQueueAddUnitCommand(unit, &command.body);
                }
                if ((unsigned int)(body->code - TEC_CODE_WAIT_FIRST) < TEC_CODE_WAIT_COUNT) {
                    command.full.command = UNIT_CMD_CODE_WAIT;
                    command.full.code = CODE_WAIT_STEP;
                    command.full.arg.wait = 1;
                    x2_eventQueueAddUnitCommand(unit, &command.body);
                }
                current = x2_objCmdPtrGet(&target->commandQueue);
                if (current != 0 && (unsigned int)(current->command - UNIT_CMD_MOVE_CHA) < UNIT_CMD_MOVES_COUNT) {
                    args.unit = target;
                    x2_eventQueueAdd(EVENT_KIND_WAIT_UNIT_QUEUE, &args);
                }
            }
            args.unit = unit;
            x2_eventQueueAdd(EVENT_KIND_WAIT_UNIT_QUEUE, &args);
        }
        args.unit = unit;
        args.tecIndex = body->code;
        args.pairIndex = body->pairIndex;
        x2_eventQueueAdd(EVENT_KIND_ACTION_LOAD, &args);
        x2_eventQueueAdd(EVENT_KIND_LOADS_IDLE, &args);
        x2_eventQueueAdd(EVENT_KIND_ATTACH, &args);
        if (x2_tecRecordGet(body->code)->techClass == TEC_GATE_PAIR) {
            x2_cmdPairRun(unit, body, &args);
            x2_actEntryFlagSet(body->pairIndex);
        } else if (x2_tecRecordGet(body->code)->techClass == TEC_GATE_COMBINED_ETHER) {
            x2_cmdCombinedEtherRun(unit, body, &args);
        } else {
            x2_eventQueueAddUnitCommand(unit, body);
            if ((unsigned int)(body->command - CMD_KIND_LOOKUP) <= CMD_KIND_ITEM - CMD_KIND_LOOKUP) {
                x2_eventQueueAdd(EVENT_KIND_WAIT_UNIT_QUEUE, &args);
            }
            x2_cmdAttackQueueAndSpend(unit, body);
            x2_statEffOff(unit);
            if (x2_tecRecordGet(body->code)->techClass == TEC_GATE_SLOT_MARK) {
                x2_calcEtherDisableSet(body->pairIndex);
            }
        }
        if (swapped == 1) {
            command.body.command = CMD_KIND_THINK_END;
            x2_eventQueueAddUnitCommand(unit, &command.body);
        }
        break;
    case CMD_KIND_THINK_END:
        if (unit->flags & UNIT_FLAG_POSED_OUT) {
            command.full.code = unit->stats->posIndex;
            command.full.command = UNIT_CMD_POSE_ARRIVE_WAIT;
            x2_eventQueueAddUnitCommand(unit, &command.body);
        } else if (unit->flags & UNIT_FLAG_MOVED_OUT) {
            command.full.code = unit->stats->posIndex;
            command.full.command = UNIT_CMD_MOVE_POS;
            x2_eventQueueAddUnitCommand(unit, &command.body);
        }
        unit->flags &= ~UNIT_FLAGS_ACTION;
        x2_eventQueueAddUnitCommand(unit, body);
        x2_eventQueueAdd(EVENT_KIND_RESOLVE_STATUS, 0);
        x2_eventQueueAdd(EVENT_KIND_REMOVE_DEFEATED, 0);
        x2_eventQueueAdd(EVENT_KIND_STATUS_QUEUE_WAIT, 0);
        break;
    case CMD_KIND_SWAP:
        x2_eventQueueAddUnitCommand(unit, body);
        args.unit = unit;
        x2_eventQueueAdd(EVENT_KIND_WAIT_UNIT_QUEUE, &args);
        code = body->code;
        stats = unit->stats;
        angle = stats->facing / RADIANS_PER_DEGREE;
        index = stats->posIndex;
        args.actions = code;
        args.tecIndex = index;
        args.pairIndex = angle;
        x2_eventQueueAdd(EVENT_KIND_SPAWN, &args);
        x2_eventQueueAdd(EVENT_KIND_LOADS_IDLE, &args);
        x2_eventQueueAdd(EVENT_KIND_BIND, &args);
        command.body.command = UNIT_CMD_STREAM_PLAY;
        x2_eventQueueAddUnitCommand(unit, &command.body);
        break;
    case CMD_KIND_LEAVE:
        count = x2_unitTblGet(unit->stats->key >= UNIT_KEY_OTHER_FIRST, &units);
        for (i = 0; i < count; i++) {
            if (units[i] != 0) {
                x2_eventQueueAddUnitCommand(units[i], body);
            }
        }
        break;
    default: x2_eventQueueAddUnitCommand(unit, body); break;
    }
    return 1;
}

BattleUnit *x2_unitPairPartnerFind(BattleUnit *unit, int value);

/* Unit command indices (CmdListBody.command) the two command handlers below queue. */
#define CMD_EVENT_MOTION_3 3
#define CMD_EVENT_MOTION_9 9

/* A pair command: queues stream open, loads idle, stream bind and pair begin (args target
 * set to the partner unitPairPartnerFind finds for the command's pair record), the command
 * for the unit and the partner, motion 9 for the partner, the follow-up and the pair end. */
void x2_cmdPairRun(BattleUnit *unit, CmdListBody *command, EventQueueArgs *args) {
    BattleUnit *partner;
    CmdListBody motion;

    partner = x2_unitPairPartnerFind(unit, command->pairIndex);
    x2_eventQueueAdd(EVENT_KIND_STREAM_OPEN, args);
    x2_eventQueueAdd(EVENT_KIND_LOADS_IDLE, args);
    x2_eventQueueAdd(EVENT_KIND_STREAM_BIND, args);
    args->target = partner;
    x2_eventQueueAdd(EVENT_KIND_PAIR_BEGIN, args);
    x2_eventQueueAddUnitCommand(unit, command);
    x2_eventQueueAddUnitCommand(partner, command);
    motion.command = CMD_EVENT_MOTION_9;
    x2_eventQueueAddUnitCommand(partner, &motion);
    x2_cmdAttackQueueAndSpend(unit, command);
    x2_eventQueueAdd(EVENT_KIND_PAIR_END, args);
}

/* A stock command: the stocked unit (args target) gets the stock begin and motion 3,
 * pays the EP calcTakeEpGet gives for the args tec, then the command runs for the unit
 * (wait for its queue, then the follow-up) and the stocked unit ends with motion 9 and
 * the boost clear. */
void x2_cmdCombinedEtherRun(BattleUnit *unit, CmdListBody *command, EventQueueArgs *args) {
    BattleUnit *stocked;
    CmdListBody motion;

    stocked = x2_actStockGet()->x2_boost[1];
    args->target = stocked;
    x2_eventQueueAdd(EVENT_KIND_STOCK_BEGIN, args);
    motion.command = CMD_EVENT_MOTION_3;
    x2_eventQueueAddUnitCommand(stocked, &motion);
    x2_calcEp(stocked, -x2_calcTakeEpGet(stocked, args->tecIndex));
    x2_eventQueueAddUnitCommand(unit, command);
    x2_eventQueueAdd(EVENT_KIND_WAIT_UNIT_QUEUE, args);
    x2_cmdAttackQueueAndSpend(unit, command);
    motion.command = CMD_EVENT_MOTION_9;
    x2_eventQueueAddUnitCommand(stocked, &motion);
    x2_eventQueueAdd(EVENT_KIND_STOCK_BOOST_CLEAR, args);
}

/*
 * cmdFindFirstTarget (proposed cmdFindFirstTarget): builds the task record of a command
 * body and returns the first target tgtFindFirst finds for it. Only cmdExecute calls it.
 */
BattleUnit *x2_cmdFindFirstTarget(BattleUnit *unit, CmdListBody *body) {
    struct AttackCommand record;
    int id;
    int kind;

    record.attacker = unit;
    record.actionIdx = body->code;
    id = body->pairIndex;
    kind = body->attackKind;
    record.id = id;
    record.kind = kind;
    return x2_tgtFindFirst(&record, (BattleUnit *)body->arg.target);
}

int x2_cmdTechniqueAttackQueue(struct AttackCommand *owner, struct BattleUnit *value);
void x2_cmdItemAttackQueue(struct AttackCommand *owner, struct BattleUnit *value);

/* Boost progress a technique command of gateFlag TEC_GATE_NONE, 6, 7 or 8 gives its unit: CMD_BOOST_PROGRESS, on
 * act step CMD_BOOST_ACT_STEP CMD_BOOST_PROGRESS_STEP, or CMD_BOOST_PROGRESS_ROLLED when the CMD_BOOST_ROLL_PERCENT
 * roll fails. */
#define CMD_BOOST_PROGRESS 10
#define CMD_BOOST_ACT_STEP 1
#define CMD_BOOST_PROGRESS_STEP 50
#define CMD_BOOST_PROGRESS_ROLLED 30
#define CMD_BOOST_ROLL_PERCENT 10
/* The current value a large unit (UNIT_KEY_LARGE_*) gets back for a technique command of gateFlag 6..8. */
#define CMD_LARGE_CURRENT_BONUS 25

/* Runs a command of unit against its target (commandTarget): an item through cmdItemAttackQueue, anything else through
 * cmdTechniqueAttackQueue. Then the boost progress of a technique, the EP cost, the level record's cost for
 * TEC_GATE_SHOW_CHILD, and the large unit's current bonus. */
void x2_cmdAttackQueueAndSpend(BattleUnit *unit, CmdListBody *command) {
    struct AttackCommand owner;
    TecRecord *tec;
    int x2_boost;
    BattleUnit *target;

    target = (BattleUnit *)unit->commandTarget;
    owner.attacker = unit;
    owner.actionIdx = command->code;
    owner.id = command->pairIndex;
    if (command->command == CMD_KIND_ITEM) {
        owner.kind = command->command;
        x2_cmdItemAttackQueue(&owner, target);
    } else {
        owner.kind = command->command;
        x2_cmdTechniqueAttackQueue(&owner, target);
    }
    tec = x2_tecRecordGet(owner.actionIdx);
    if (command->command == CMD_KIND_TECHNIQUE) {
        if (tec->techClass == TEC_GATE_NONE || tec->techClass == 6 || tec->techClass == 7 || tec->techClass == 8) {
            x2_boost = CMD_BOOST_PROGRESS;
            if (x2_actStepCounterValue() == CMD_BOOST_ACT_STEP) {
                x2_boost = CMD_BOOST_PROGRESS_STEP;
                if (x2_ov01RollPercent(CMD_BOOST_ROLL_PERCENT) == 0) {
                    x2_boost = CMD_BOOST_PROGRESS_ROLLED;
                }
            }
            x2_calcBp(unit, x2_boost);
        }
    }
    x2_calcEp(unit, -x2_calcTakeEpGet(unit, owner.actionIdx));
    if (tec->techClass == TEC_GATE_SHOW_CHILD) {
        x2_unitCurrentAdd(unit, -x2_attackLevelRecordGet(owner.id)->requiredLevel);
    }
    if (unit->stats->key >= UNIT_KEY_LARGE_FIRST && unit->stats->key < UNIT_KEY_LARGE_FIRST + UNIT_KEY_LARGE_COUNT) {
        if (command->command == CMD_KIND_TECHNIQUE) {
            if (tec->techClass >= 6 && tec->techClass <= 8) {
                x2_unitCurrentAdd(unit, CMD_LARGE_CURRENT_BONUS);
            }
        }
    }
}

int x2_unitJobTypeAtk(struct AttackCommand *command, struct BattleUnit *target, TecRecord *tec);

int x2_cmdTechniqueAttackQueue(struct AttackCommand *owner, struct BattleUnit *value) {
    TecRecord *entry;
    int slot;
    int result;

    entry = x2_tecRecordGet(owner->actionIdx);
    slot = entry->kindBits.slot;
    result = slot < 8;
    if (result != 0 && slot >= 0) {
        result = x2_unitJobTypeAtk(owner, value, entry);
    }
    return result;
}

void x2_cmdItemAttackQueue(struct AttackCommand *owner, struct BattleUnit *value) {
    x2_unitJobTypeAtk(owner, value, x2_tecRecordGet(owner->actionIdx));
}

/* HitRecord.hitMode: the hit kind in the low byte, the flags byte above it. */
#define HIT_MODE_KIND_MASK 0xFF
#define HIT_MODE_FLAGS_SHIFT 8
#define HIT_MODE_FLAGS_MASK 0xFF
/* The hit kinds, as calcHpDmg applies them: no hit (no damage, nothing inflicted), HP and EP loss and gain, two
 * kinds that change neither (calcStatAtk skips HIT_KIND_NO_INFLICT), HP and EP taken over by the attacker
 * (calcDmg: a share of the target's maximum up to its current value, or its maximum but 1), and the kind
 * unitJobTypeAtk gives the hit of a technique without a hit kind. */
#define HIT_KIND_NONE 0
#define HIT_KIND_PLAIN 1
#define HIT_KIND_HP_GAIN 2
#define HIT_KIND_EP_LOSS 3
#define HIT_KIND_EP_GAIN 4
#define HIT_KIND_STATUS 5
#define HIT_KIND_NO_INFLICT 6
#define HIT_KIND_HP_DRAIN_SHARE 7
#define HIT_KIND_HP_DRAIN_MAX 8
#define HIT_KIND_EP_DRAIN_SHARE 9
#define HIT_KIND_EP_DRAIN_MAX 10
#define HIT_KIND_TEC_NONE 0xB
/* The flags byte of HitRecord.hitMode (bits 8 to 15): bit 8 critical hit, bit 9 blocked. */
#define HIT_FLAG_CRITICAL 0x1
#define HIT_FLAG_BLOCKED 0x2

int x2_actionTransformSlotGet(int id);
void x2_eventQueueAddAttackAction(struct AttackCommand *command);
void x2_eventQueueAddAttackHit(struct HitRecord *args);
extern int x2_attackStartedState;

/* Queues an attack: a kind-5 record per target (tgtFindNext walks them) with its hit record and the unit command
 * the target answers with, the attack itself as a kind-4 record (twice with the partner for a pair technique), and
 * a kind-3 record with both counts. Returns 0 for an unknown hit kind. */
int x2_unitJobTypeAtk(struct AttackCommand *command, struct BattleUnit *target, TecRecord *tec) {
    struct HitRecord hit;
    EventQueueArgs counts;
    struct AttackCommand pair;
    int kind;
    int flags;
    int hits;

    hits = 0;
    do {
        if (tec->kindBits.kind != 0) {
            hit.target = target;
            x2_calcHitDmg(command, &hit);
            kind = hit.hitMode.word & 0xFF;
            flags = (hit.hitMode.word >> 8) & 0xFF;
            x2_manWorkGet()->hitDamage = hit.damage;
            x2_manWorkGet()->hitMode = hit.hitMode.word;
            switch (kind) {
            case 0: hit.reaction = UNIT_CMD_JUMP_EFFECT; break;
            case 1:
            case 3:
            case 7:
            case 8:
            case 9:
            case 10:
                if (flags & 2) {
                    hit.reaction = UNIT_CMD_HOVER_EFFECT;
                } else {
                    hit.reaction = UNIT_CMD_MODE_DISPATCH;
                }
                break;
            case 2:
            case 4:
                if (flags & 8) {
                    hit.reaction = UNIT_CMD_PHASE_2B_WAIT;
                } else {
                    hit.reaction = UNIT_CMD_CLEAR_ACTIVE;
                }
                break;
            case 5:
            case 6: hit.reaction = UNIT_CMD_DEACTIVATE; break;
            default: return 0;
            }
            target->stats->source = STAT_SOURCE_OF(command->attacker);
            target->stats->sourceAction = command->actionIdx;
        } else {
            memset(&hit, 0, sizeof(hit));
            hit.target = target;
            hit.reaction = 0;
            hit.hitMode.word = (hit.hitMode.word & 0xFF00) | 0xB;
        }
        x2_eventQueueAddAttackHit(&hit);
        hits++;
    } while ((target = x2_tgtFindNext()) != 0);
    x2_eventQueueAddAttackAction(command);
    kind = 1;
    command->attacker->stats->waitWeight += x2_unitRecordStateGet(command->attacker, command->actionIdx);
    if (x2_tecRecordGet(command->actionIdx)->techClass == 1) {
        kind = 2;
        pair = *command;
        pair.attacker = x2_unitPairPartnerFind(command->attacker, command->id);
        x2_eventQueueAddAttackAction(&pair);
    }
    if (x2_actionTransformSlotGet(command->actionIdx) != 0) {
        x2_attackStartedState = 1;
    } else {
        x2_attackStartedState = 0;
    }
    counts.actions = kind;
    counts.hits = hits;
    x2_eventQueueAdd(EVENT_KIND_ATTACK, &counts);
    return 1;
}

/* The partner of unit in pair record value: the first unit of side 0 that is
 * not held and has the other key of the pair; 0 when there is none. */
BattleUnit *x2_unitPairPartnerFind(BattleUnit *unit, int value) {
    DoubleTechRecord *pair;
    BattleUnit **units;
    BattleUnit *other;
    int key;
    int count;
    int i;

    pair = x2_pairLinkGet(value);
    if (pair->slotFirst == unit->stats->key) {
        key = pair->slotSecond;
    } else {
        key = pair->slotFirst;
    }
    count = x2_unitTblGet(0, &units);
    for (i = 0; i < count; i++) {
        other = units[i];
        if (other != 0 && !(other->flags & UNIT_FLAG_DOWN)) {
            if (other->stats->key == key) {
                return other;
            }
        }
    }
    return 0;
}

/* For the command kinds CMD_KIND_TECHNIQUE, CMD_KIND_LOOKUP and CMD_KIND_ITEM: whether the sef entry of the
 * attacker's actor has flag 1; 0 otherwise. */
int x2_attackSefFlag1Check(BattleUnit *attacker, int kind) {
    if (kind != CMD_KIND_TECHNIQUE && kind != CMD_KIND_LOOKUP && kind != CMD_KIND_ITEM) {
        return 0;
    }
    return x2_sefIsHitActor(attacker->unit) != 0;
}

/* Queues the reaction command of hit for its target (the mode, effect and activity commands; others are
 * ignored). The mode dispatch takes the hit's words at +0x0C and +0x10 as its code and wait, and the face
 * target. When the running command and the new one are both mode or effect commands, the running one is dropped
 * first. */
void x2_scenarioBatExecDst(BattleUnit **faceTarget, struct HitRecord *hit) {
    Ov01Command command;
    Ov01Command *current;

    switch (hit->reaction) {
    case UNIT_CMD_MODE_DISPATCH:
        command.command = UNIT_CMD_MODE_DISPATCH;
        command.code = hit->followResult;
        command.arg.wait = hit->backAttack;
        if (faceTarget != 0) {
            command.faceTarget = *faceTarget;
        } else {
            command.faceTarget = 0;
        }
        break;
    case UNIT_CMD_HOVER_EFFECT: command.command = UNIT_CMD_HOVER_EFFECT; break;
    case UNIT_CMD_JUMP_EFFECT: command.command = UNIT_CMD_JUMP_EFFECT; break;
    case UNIT_CMD_CLEAR_ACTIVE: command.command = UNIT_CMD_CLEAR_ACTIVE; break;
    case UNIT_CMD_PHASE_2B_WAIT: command.command = UNIT_CMD_PHASE_2B_WAIT; break;
    case UNIT_CMD_DEACTIVATE: command.command = UNIT_CMD_DEACTIVATE; break;
    default: return;
    }
    current = x2_objCmdPtrGet(&hit->target->commandQueue);
    if (current != 0 && (current->command == UNIT_CMD_MODE_DISPATCH || current->command == UNIT_CMD_MODE_START ||
                         current->command == UNIT_CMD_HOVER_EFFECT || current->command == UNIT_CMD_MOVE_RATIO)) {
        if (hit->reaction == UNIT_CMD_MODE_DISPATCH || hit->reaction == UNIT_CMD_MODE_START ||
            hit->reaction == UNIT_CMD_HOVER_EFFECT) {
            x2_objCmdNext(&hit->target->commandQueue);
        }
    }
    x2_unitCmdSet(hit->target, &command);
}

int x2_tecEffectGroupGet(BattleUnit *unit, TecRecord *tec);

int x2_attackEffectsFinished(struct AttackCommand *owner) {
    TecRecord *entry;
    int status;

    entry = x2_tecRecordGet(owner->actionIdx);
    status = x2_tecEffectGroupGet(owner->attacker, entry);
    return x2_unitEffectKeyFree(owner->attacker, status, entry->effectRecord) != 0;
}

/* hitPopNumCreate: forwards a hit's target, damage and hit mode to objDmgNumCreate (fourth argument 0). */
void x2_hitPopNumCreate(struct AttackCommand *command, struct HitRecord *hit) {
    x2_objDmgNumCreate(hit->target, hit->damage, hit->hitMode.word, 0);
}

/* eventQueueNext: the record at the read cursor, or 0 when the queue is drained. */
void *x2_eventQueueNext(void) {
    if (x2_eventQueueCursor < x2_eventQueueCount) {
        return x2_eventQueueTable + x2_eventQueueCursor;
    }
    return 0;
}

/* eventQueueReserve: the next free record (the appenders fill it), or 0 when the table is full. */
void *x2_eventQueueReserve(void) {
    if (x2_eventQueueCount < EVENT_QUEUE_COUNT) {
        return x2_eventQueueTable + x2_eventQueueCount;
    }
    return 0;
}

#include "shared.h"
#include "ov01/event_stock.h"

extern BattleUnit *x2_ov01LastUnit;
extern struct DataEntry *x2_ov01ModelEntry;

/*
 * eventQueueFindAttackAction: the ordinal'th kind-4 record counting back from the last
 * one, or 0 when the table holds fewer.
 */
EventQueueEntry *x2_eventQueueFindAttackAction(int ordinal) {
    int remaining;
    int matches;
    EventQueueEntry *entry;

    remaining = x2_eventQueueCursor - 1;
    matches = 0;
    if (remaining >= 0) {
        entry = x2_eventQueueTable + remaining;
        for (;;) {
            if (entry->kind == 4) {
                if (matches == ordinal) {
                    return entry;
                }
                matches += 1;
            }
            remaining -= 1;
            entry -= 1;
            if (remaining < 0) {
                break;
            }
        }
    }
    return 0;
}

/*
 * eventQueueFindAttackHit: the ordinal'th kind-5 record counting back from the last
 * one, or 0 when the table holds fewer.
 */
EventQueueEntry *x2_eventQueueFindAttackHit(int ordinal) {
    int remaining;
    int matches;
    EventQueueEntry *entry;

    remaining = x2_eventQueueCursor - 1;
    matches = 0;
    if (remaining >= 0) {
        entry = x2_eventQueueTable + remaining;
        for (;;) {
            if (entry->kind == 5) {
                if (matches == ordinal) {
                    return entry;
                }
                matches += 1;
            }
            remaining -= 1;
            entry -= 1;
            if (remaining < 0) {
                break;
            }
        }
    }
    return 0;
}

/* eventQueueAddUnitCommand: appends a kind-1 record holding the unit and the command body. The body's attackKind
 * word is also the Ov01Command.poseIndex the unit reads (the same word in the original). */
void x2_eventQueueAddUnitCommand(BattleUnit *object, CmdListBody *args) {
    EventQueueEntry *entry = x2_eventQueueReserve();

    entry->kind = 1;
    entry->data.kind1.object = object;
    entry->data.kind1.args.body = *args;
    entry->data.kind1.args.full.poseIndex = args->attackKind;
    x2_eventQueueCount++;
}

/* eventQueueAddAttackAction: appends a kind-4 record holding the attack command. */
void x2_eventQueueAddAttackAction(struct AttackCommand *command) {
    EventQueueEntry *entry = x2_eventQueueReserve();

    entry->kind = 4;
    entry->data.attack = *command;
    x2_eventQueueCount++;
}

/* eventQueueAddAttackHit: appends a kind-5 record with a 0x2C-byte payload. */
void x2_eventQueueAddAttackHit(struct HitRecord *args) {
    EventQueueEntry *entry = x2_eventQueueReserve();

    entry->kind = 5;
    entry->data.kind5 = *args;
    x2_eventQueueCount++;
}

/* eventQueueAdd: appends a record of the given kind, copying 0x10 bytes when a source is given. */
void x2_eventQueueAdd(int kind, EventQueueArgs *args) {
    EventQueueEntry *entry = x2_eventQueueReserve();

    entry->kind = kind;
    if (args != 0) {
        entry->data.args = *args;
    }
    x2_eventQueueCount++;
}

/* Event kinds with a handler in eventQueueHandlers. */
#define EVENT_KIND_COUNT 0x15

/* Handlers by record kind: nonzero when the record is done. */
/* The table has three more (empty) slots than kinds. */
#define EVENT_HANDLER_SLOTS 24
extern int (*x2_eventQueueHandlers[EVENT_HANDLER_SLOTS])();

/* eventQueueRun: calls the handler of each queued record's kind. A record whose
 * handler is not done yet stops the drain (eventRetryCount counts the retries); a done
 * record clears both handler counters and is consumed. 0 also for an unknown kind. */
int x2_eventQueueRun(void) {
    EventQueueEntry *entry;

    for (entry = x2_eventQueueNext(); entry != 0; entry = x2_eventQueueNext()) {
        if (!(entry->kind < EVENT_KIND_COUNT)) {
            return 0;
        }
        if (x2_eventQueueHandlers[entry->kind](entry) == 0) {
            x2_eventRetryCount++;
            return 0;
        }
        x2_eventRetryCount = 0;
        x2_eventStepStarted = 0;
        x2_eventQueueCursor++;
    }
    return 1;
}

int x2_eventNoneRun(void) {
    return 1;
}

/* unitScriptEventSend kinds of eventUnitCommand: a technique of gateFlag TEC_GATE_NONE or 6..8 (the flagged kind
 * for a technique with TEC_FLAG_SCRIPT_FLAGGED), and the unit commands it reports. */
#define TECHNIQUE_SCRIPT_EVENT 1
#define TECHNIQUE_FLAGGED_SCRIPT_EVENT 2
#define MOVE_CHA_SCRIPT_EVENT 3
#define PHASE_0E_WAIT_SCRIPT_EVENT 11
#define POSE_ARRIVE_WAIT_SCRIPT_EVENT 13

/*
 * Kind-1 event handler: appends the queued command to the unit's command queue, keeps the unit and command kind in
 * BattleState for the kinds CMD_KIND_TECHNIQUE..CMD_KIND_ITEM and CMD_KIND_SNAPSHOT, and reports a technique of
 * gateFlag TEC_GATE_NONE or 6..8 and the unit commands UNIT_CMD_MOVE_CHA, UNIT_CMD_PHASE_0E_WAIT and
 * UNIT_CMD_POSE_ARRIVE_WAIT to the unit's script with the index of the command's target. Returns 1.
 */
int x2_eventUnitCommand(EventQueueEntry *entry) {
    UnitScriptEvent event;
    BattleUnit *unit;
    BattleUnit *target;
    CmdListBody *command;
    TecRecord *tec;
    int kind;

    command = &entry->data.kind1.args.body;
    unit = entry->data.kind1.object;
    x2_unitCmdSet(unit, &entry->data.kind1.args.full);
    if (command->command > CMD_KIND_NONE &&
        (command->command <= CMD_KIND_ITEM || command->command == CMD_KIND_SNAPSHOT)) {
        x2_manWorkGet()->object = unit;
        x2_manWorkGet()->commandKind = command->command;
    }
    event.unit = unit;
    target = (BattleUnit *)unit->commandTarget;
    switch (command->command) {
    case CMD_KIND_TECHNIQUE:
        tec = x2_tecRecordGet(command->code);
        if (tec->techClass == TEC_GATE_NONE || tec->techClass == 6 || tec->techClass == 7 || tec->techClass == 8) {
            kind = (tec->flags & TEC_FLAG_SCRIPT_FLAGGED) ? TECHNIQUE_FLAGGED_SCRIPT_EVENT : TECHNIQUE_SCRIPT_EVENT;
            event.words[0] = x2_unitNoGet(target);
            event.words[1] = command->code;
            x2_unitScriptEventSend(kind, &event);
        }
        break;
    case UNIT_CMD_MOVE_CHA:
        event.words[0] = x2_unitNoGet(target);
        x2_unitScriptEventSend(MOVE_CHA_SCRIPT_EVENT, &event);
        break;
    case UNIT_CMD_PHASE_0E_WAIT:
        event.words[0] = x2_unitNoGet(target);
        x2_unitScriptEventSend(PHASE_0E_WAIT_SCRIPT_EVENT, &event);
        break;
    case UNIT_CMD_POSE_ARRIVE_WAIT:
        event.words[0] = x2_unitNoGet(target);
        x2_unitScriptEventSend(POSE_ARRIVE_WAIT_SCRIPT_EVENT, &event);
        break;
    }
    return 1;
}

/*
 * eventWaitUnitQueue (proposed eventWaitUnitQueue): the kind-2 handler of the event table
 * eventQueueHandlers. The handler's result is unitQueueIsEmpty's result, which the drain
 * reads (nonzero: the queue is empty and the event is done). The original had no return
 * statement and left that result in the return register; here it is returned.
 */
int x2_eventWaitUnitQueue(EventQueueEntry *entry) {
    return x2_unitQueueIsEmpty(entry->data.args.unit);
}

/* The script message of a hit (unitScriptPairEventSend, words[1]): the hit's flags byte, and this bit for a hit of kind
 * HIT_KIND_NONE. */
#define SCRIPT_HIT_NONE 0x40
/* The child of the attacker that a TEC_GATE_SHOW_CHILD technique shows for the attack (unitSlotResume) and hides
 * again at the end (unitSlotPause). */
#define TEC_GATE_CHILD 2

extern int x2_attackStep;
/* The action and hit counts of the last attack event that finished. */
extern int x2_attackLastActions;
extern int x2_attackLastHits;
void x2_attackEffectsStart(EventQueueEntry *event);
void x2_scenarioMtd(struct AttackCommand *command);
int x2_attackHitApply(struct AttackCommand *command, struct HitRecord *hit);
void x2_unitsMarkUninvolved(int actions, int hits);
void x2_unitsUninvolvedClear(void);
void x2_unitSlotResume(BattleUnit *object, int index);
void x2_unitSlotPause(BattleUnit *object, int index);
int x2_attackHitsShow(EventQueueEntry *entry, struct AttackCommand *command);
int x2_flowSpecProcInit(EventQueueEntry *entry, struct AttackCommand *command);
int x2_flowSpecProc(EventQueueEntry *entry, struct AttackCommand *command);

/*
 * The EVENT_KIND_ATTACK handler (eventQueueHandlers). The first call (attackStartedState clear; unitJobTypeAtk sets it
 * for a transform) starts the effects, the units' stats and the action stream and marks the uninvolved units, and
 * returns 0. The later calls run each action: actions with hitFlags bit 0 through flowSpecProcInit once and
 * flowSpecProc until done, the others show their hits (attackHitsShow) and free their effect key. Once all are
 * done the hit targets get their flags cleared and their script message, and 1 is returned.
 */
int x2_eventAttackRun(EventQueueEntry *entry) {
    UnitScriptPairEvent message;
    struct AttackCommand *command;
    struct HitRecord *hit;
    int actions;
    int hits;
    int done;
    int i;
    int mode;
    int flag;

    done = 0;
    actions = entry->data.args.actions;
    hits = entry->data.args.hits;
    if (x2_attackStartedState == 0) {
        x2_attackEffectsStart(entry);
        for (i = 0; i < actions; i++) {
            x2_statEffOff(x2_eventQueueFindAttackAction(i)->data.attack.attacker);
        }
        command = &x2_eventQueueFindAttackAction(0)->data.attack;
        x2_unitPlayActionSound(command->attacker, command->actionIdx);
        x2_unitsMarkUninvolved(actions, hits);
        if (x2_tecRecordGet(command->actionIdx)->techClass == TEC_GATE_SHOW_CHILD) {
            x2_unitSlotResume(command->attacker, TEC_GATE_CHILD);
        }
        x2_attackStartedState = 1;
        return 0;
    }
    for (i = 0; i < actions; i++) {
        command = &x2_eventQueueFindAttackAction(i)->data.attack;
        x2_scenarioMtd(command);
        if (x2_tecRecordGet(command->actionIdx)->hitFlags & 1) {
            if (x2_eventStepStarted == 0) {
                if (x2_flowSpecProcInit(entry, command) != 0) {
                    x2_eventStepStarted = 1;
                    x2_attackStep = 0;
                }
            } else {
                done += x2_flowSpecProc(entry, command);
            }
        } else {
            x2_attackHitsShow(entry, command);
            done += x2_attackEffectsFinished(command);
        }
    }
    if (done < actions) {
        return 0;
    }
    for (i = 0; i < actions; i++) {
        command = &x2_eventQueueFindAttackAction(i)->data.attack;
        x2_unitSlotsClear(command->attacker, command->actionIdx);
    }
    command = &x2_eventQueueFindAttackAction(0)->data.attack;
    for (i = 0; i < hits; i++) {
        hit = &x2_eventQueueFindAttackHit(i)->data.kind5;
        x2_unitHitFlagsClear(hit->target);
        if (hit->target->flags & UNIT_FLAG_SCRIPT_EVENTS) {
            message.unit = hit->target;
            command = &x2_eventQueueFindAttackAction(0)->data.attack;
            message.other = command->attacker;
            message.words[0] = command->actionIdx;
            mode = hit->hitMode.word;
            flag = (mode & HIT_MODE_KIND_MASK) != HIT_KIND_NONE ? 0 : SCRIPT_HIT_NONE;
            message.words[1] = ((mode >> HIT_MODE_FLAGS_SHIFT) & HIT_MODE_FLAGS_MASK) | flag;
            x2_unitScriptPairEventSend(UNIT_SCRIPT_KIND_PAIR, &message);
        }
        if (x2_tecRecordGet(command->actionIdx)->techClass == TEC_GATE_SHOW_CHILD) {
            x2_unitSlotPause(command->attacker, TEC_GATE_CHILD);
        }
        x2_attackHitApply(command, hit);
    }
    x2_attackLastActions = actions;
    x2_attackLastHits = hits;
    x2_unitsUninvolvedClear();
    return 1;
}

/*
 * Holder of the table pointer unitTblGet returns. Codegen: a plain `BattleUnit **` local whose address is passed
 * gets a stack slot of alias set 0, so the unit and actor flag stores in the unit loops kill its load for gcse load
 * PRE (one more reload per loop than the original); the slot of a struct member keeps the original's register.
 */
struct UnitTableRef {
    BattleUnit **units;
};

/* XenoActor.drawFlags bit unitsMarkUninvolved sets on the actors that take no part in the queued action and clears
 * on the others (unitsUninvolvedClear clears it on all). */
#define ACTOR_DRAW_UNINVOLVED 0x4000000

/* Unit keys that always count as involved. */
#define UNIT_KEY_ALWAYS_INVOLVED_A 0x7D
#define UNIT_KEY_ALWAYS_INVOLVED_B 0x1F
#define UNIT_KEY_ALWAYS_INVOLVED_C 0x7C

/* Marks every unit that is neither the attacker of one of the last `actions` kind-4 records nor the target of one
 * of the last `hits` kind-5 records; units with keys 0x7D, 0x1F and 0x7C always count as involved. */
void x2_unitsMarkUninvolved(int actions, int hits) {
    struct UnitTableRef table;
    int count;
    int i;
    int j;
    int involved;

    count = x2_unitTblGet(UNIT_SIDE_ALL, &table.units);
    for (i = 0; i < count; i++) {
        if (table.units[i] == 0) {
            continue;
        }
        involved = 0;
        for (j = 0; j < actions; j++) {
            if (x2_eventQueueFindAttackAction(j)->data.attack.attacker == table.units[i]) {
                involved = 1;
                break;
            }
        }
        for (j = 0; j < hits; j++) {
            if (x2_eventQueueFindAttackHit(j)->data.kind5.target == table.units[i]) {
                involved = 1;
                break;
            }
        }
        if (table.units[i]->stats->key == UNIT_KEY_ALWAYS_INVOLVED_A ||
            table.units[i]->stats->key == UNIT_KEY_ALWAYS_INVOLVED_B ||
            table.units[i]->stats->key == UNIT_KEY_ALWAYS_INVOLVED_C) {
            involved = 1;
        }
        if (involved == 0) {
            table.units[i]->unit->drawFlags |= ACTOR_DRAW_UNINVOLVED;
        } else {
            table.units[i]->unit->drawFlags &= ~ACTOR_DRAW_UNINVOLVED;
        }
    }
}

void x2_unitsUninvolvedClear(void) {
    BattleUnit **actors;
    BattleUnit **cursor;
    BattleUnit *actor;
    struct XenoActor *unit;
    int count;
    int remaining;

    count = x2_unitTblGet(2, &actors);
    if (count > 0) {
        cursor = actors;
        remaining = count;
        do {
            actor = *cursor;
            cursor += 1;
            if (actor != 0) {
                unit = actor->unit;
                unit->drawFlags &= 0xFBFFFFFF;
            }
            remaining -= 1;
        } while (remaining != 0);
    }
}

int x2_counterProc(struct AttackCommand *command, struct HitRecord *hit);
/* Defined below in this file. */

/* Row 3 status that brings back a unit the hit takes down with 1 HP (and is used up); the row 1 and row 2
 * status that a HIT_KIND_PLAIN hit clears, with its chance in percent per row. */
#define STAT3_ENDURE 0x400
#define STAT_HIT_CLEARS 0x20
#define HIT_CLEAR_CHANCE_ROW1 50
#define HIT_CLEAR_CHANCE_ROW2 10
/* The current value a TEC_GATE_CURRENT_DRAIN technique takes from the target. */
#define TEC_CURRENT_DRAIN_AMOUNT 100
/* What the hit of a technique with gateFlag TEC_GATE_NONE, 6, 7 or 8 gives: percent to the attacker (more for a
 * taken hit) and boost progress to the target on ACT_STEP_ADD_BOOST. */
#define HIT_PERCENT_TAKEN 20
#define HIT_PERCENT_PLAIN 10
#define HIT_BOOST_PROGRESS 10
/* The actStepCounterValue values at which a technique hit takes the target's act stock and adds boost progress. */
#define ACT_STEP_TAKE_STOCK 5
#define ACT_STEP_ADD_BOOST 7
/* menuStatPanelNew kind shown when a hit takes act stock. */
#define STAT_PANEL_STOCK_LOST 5

/*
 * Applies one hit of an attack to its target and returns 1: the HP damage (calcUseItem for a lookup attack),
 * the endure status, the wake rolls, the inflicted and cured statuses, the technique's drain, the attacker's percent
 * and the target's stock and boost on the counter steps, the act stock roll, and UNIT_CMD_FINISH_REFRESH when the
 * hit changes whether the target is low on HP.
 */
int x2_attackHitApply(struct AttackCommand *command, struct HitRecord *hit) {
    Ov01Command refresh;
    int stockIndex;
    TecRecord *tec;
    int wasLow;
    int isLow;
    int result;
    int removed;
    int bit;
    int i;

    wasLow = x2_partyUnitHpLow(hit->target);
    if (command->kind == CMD_KIND_ITEM) {
        result = x2_calcUseItem(command->attacker, hit->target, command->id);
    } else {
        result = x2_calcHpDmg(command->attacker, hit->target, hit->hitMode.word, hit->damage);
    }
    if (result == 0 && x2_calcStatGet(hit->target, STAT_ROW_3, STAT3_ENDURE) != 0) {
        x2_calcHp(hit->target, 1);
        result = 1;
        x2_calcStatReset(hit->target, STAT_ROW_3, STAT3_ENDURE);
    }
    if (hit->hitMode.kind == HIT_KIND_PLAIN) {
        if (x2_calcStatGet(hit->target, STAT_ROW_1, STAT_HIT_CLEARS) != 0 && x2_ov01RollPercent(HIT_CLEAR_CHANCE_ROW1) != 0) {
            x2_calcStatReset(hit->target, STAT_ROW_1, STAT_HIT_CLEARS);
        }
        if (x2_calcStatGet(hit->target, STAT_ROW_2, STAT_HIT_CLEARS) != 0 && x2_ov01RollPercent(HIT_CLEAR_CHANCE_ROW2) != 0) {
            x2_calcStatReset(hit->target, STAT_ROW_2, STAT_HIT_CLEARS);
        }
    }
    if (hit->inflictRow != 0) {
        for (bit = 1, i = 15; i >= 0; i--, bit <<= 1) {
            if (hit->inflictMask & bit) {
                x2_calcStatSet(hit->target, hit->inflictRow, bit);
            }
        }
    }
    if (hit->cureRow != 0) {
        for (bit = 1, i = 15; i >= 0; i--, bit <<= 1) {
            if (hit->cureMask & bit) {
                x2_calcStatReset(hit->target, hit->cureRow, bit);
            }
        }
    }
    tec = x2_tecRecordGet(command->actionIdx);
    if (tec->techClass == TEC_GATE_CURRENT_DRAIN) {
        x2_unitCurrentAdd(hit->target, -TEC_CURRENT_DRAIN_AMOUNT);
    }
    if (command->kind == CMD_KIND_TECHNIQUE &&
        (tec->techClass == TEC_GATE_NONE || tec->techClass == 6 || tec->techClass == 7 || tec->techClass == 8)) {
        x2_unitPercentAdd(command->attacker, ((hit->hitMode.word >> HIT_MODE_FLAGS_SHIFT) & HIT_FLAG_CRITICAL)
                                              ? HIT_PERCENT_TAKEN
                                              : HIT_PERCENT_PLAIN);
        if (x2_actStepCounterValue() == ACT_STEP_TAKE_STOCK &&
            (hit->hitMode.word & HIT_MODE_KIND_MASK) == HIT_KIND_PLAIN && command->attacker != hit->target) {
            removed = 0;
            while (x2_actStockRemoveStock(hit->target, &stockIndex) != 0) {
                if (stockIndex > 0) {
                    x2_menuStockDead(stockIndex);
                }
                removed = 1;
            }
            if (removed) {
                x2_calcTurnEnd(hit->target);
                x2_menuStatPanelNew(STAT_PANEL_STOCK_LOST);
            }
        }
    }
    if ((hit->hitMode.word >> HIT_MODE_FLAGS_SHIFT) & HIT_FLAG_CRITICAL) {
        x2_unitPercentAdd(hit->target, -(hit->target->stats->counterGauge / 2));
    }
    if (command->kind == CMD_KIND_TECHNIQUE &&
        (tec->techClass == TEC_GATE_NONE || tec->techClass == 6 || tec->techClass == 7 || tec->techClass == 8)) {
        if (x2_actStepCounterValue() == ACT_STEP_ADD_BOOST) {
            x2_calcBp(hit->target, HIT_BOOST_PROGRESS);
        }
    }
    if (result != 0 && command->kind == CMD_KIND_TECHNIQUE) {
        x2_counterProc(command, hit);
    }
    isLow = x2_partyUnitHpLow(hit->target);
    if (result != 0 && ((wasLow == 0 && isLow != 0) || (wasLow != 0 && isLow == 0))) {
        refresh.command = UNIT_CMD_FINISH_REFRESH;
        x2_unitCmdSet(hit->target, &refresh);
    }
    return 1;
}

/*
 * counterProc (proposed counterProc): rolls the act-stock chance of the unit
 * of an entry, with two effect-code rolls for the low keys, and grants act stock
 * when a roll hits and calcBoostChk accepts the unit.
 */
int x2_counterProc(struct AttackCommand *command, struct HitRecord *hit) {
    BattleUnit *object;
    int chanceHit;
    int flags;
    int requestFlags;

    object = hit->target;
    if (x2_tecRecordGet(command->actionIdx)->flags & TEC_TARGET_ALL) {
        return 0;
    }
    if (object->stats->key < 0x10) {
        chanceHit = x2_actLevelChanceRoll(object, command->actionIdx) != 0;
        if (x2_calcSkillEquChk(object, 0x2B) != 0) {
            flags = hit->hitMode.word;
            if ((flags >> 8) & 1) {
                if (x2_ov01RollPercent(0x19) != 0) {
                    chanceHit = 1;
                }
            }
        }
        if (x2_calcSkillEquChk(object, 0x33) != 0 && (object->flags & 0x4000)) {
            requestFlags = hit->hitMode.word;
            if (((requestFlags >> 8) & 2) != 0 || !(requestFlags & 0xFF)) {
                if (x2_ov01RollPercent(0x32) != 0) {
                    chanceHit = 1;
                }
            }
        }
    } else {
        chanceHit = x2_actLevelChanceRoll(object, command->actionIdx) != 0;
    }
    if (chanceHit == 1 && x2_calcBoostChk(object, 0) != 0) {
        x2_calcBoost(object, 0);
        x2_unitEffectStart(object, 0x140, 7);
        x2_seVoiceStartTagged(2, 1);
    }
    return 1;
}

/* Bit of the actor's sef entry flags (sefGetEntryFlags) that lets attackHitsShow show the hit panels. */
#define SEF_ENTRY_SHOW_HIT 0x4
/* The hit effects attackHitsShow starts on a target: group 0x136, the low key per step state and for a taken hit. */
#define HIT_EFFECT_GROUP 0x136
#define HIT_EFFECT_TAKEN 0x11
#define HIT_EFFECT_STEP1 0x12
#define HIT_EFFECT_STEP2 0x14
#define HIT_EFFECT_STEP3 0x13

/*
 * Shows the hits of a kind-3 attack event (entry) of command: per kind-5 record, once per attack and target, the
 * stat panels of the hit while the target's sef entry allows it; then, for the attack kinds of attackSefFlag1Check, the
 * target's reaction command, its unit panel (the target cursor's unit) and the hit effects. A jump-effect reaction
 * is queued only once per target. Returns 1.
 */
int x2_attackHitsShow(EventQueueEntry *entry, struct AttackCommand *command) {
    struct HitRecord *hit;
    int hits;
    int i;
    int mode;
    int kind;
    int flags;
    int effect;

    hits = entry->data.args.hits;
    for (i = 0; i < hits; i++) {
        hit = &x2_eventQueueFindAttackHit(i)->data.kind5;
        mode = hit->hitMode.word;
        kind = mode & HIT_MODE_KIND_MASK;
        flags = (mode >> HIT_MODE_FLAGS_SHIFT) & HIT_MODE_FLAGS_MASK;
        if (x2_sefGetEntryFlags(hit->target->unit) & SEF_ENTRY_SHOW_HIT) {
            x2_hitPopNumCreate(command, hit);
            x2_menuComboPanelStart(hit->target);
            if (!(hit->target->flags & UNIT_FLAG_HIT_PANELS)) {
                if (kind == HIT_KIND_NONE) {
                    x2_menuStatPanelNew(MENU_STAT_PANEL_NO_HIT);
                } else if (flags & HIT_FLAG_BLOCKED) {
                    x2_menuStatPanelNew(MENU_STAT_PANEL_BLOCKED);
                }
                if (flags & HIT_FLAG_CRITICAL) {
                    if (x2_actStepCounterGet()->bonusFlag == 1) {
                        x2_menuStatPanelNew(MENU_STAT_PANEL_CRITICAL_BONUS);
                    } else {
                        x2_menuStatPanelNew(MENU_STAT_PANEL_CRITICAL);
                    }
                }
                if (hit->backAttack == 1) {
                    x2_menuStatPanelNew(MENU_STAT_PANEL_BACK_ATTACK);
                }
                hit->target->flags |= UNIT_FLAG_HIT_PANELS;
            }
        }
        if (x2_attackSefFlag1Check(command->attacker, command->kind) != 0) {
            if (hit->reaction == UNIT_CMD_JUMP_EFFECT && (hit->target->flags & UNIT_FLAG_HIT_REACTED)) {
                continue;
            }
            x2_scenarioBatExecDst(&command->attacker, hit);
            /* HIT_KIND_STATUS and HIT_KIND_NO_INFLICT change neither HP nor EP (calcHpDmg): no unit panel or
             * effects. */
            if (kind != HIT_KIND_NONE && kind != HIT_KIND_STATUS && kind != HIT_KIND_NO_INFLICT) {
                if (x2_tgtUnitGet() == hit->target) {
                    x2_menuIconListAppend(hit->target);
                }
                if (!(hit->target->flags & UNIT_FLAG_HIT_REACTED)) {
                    if (x2_tgtUnitGet() == hit->target) {
                        x2_menuUnitPanelOpen(hit->target, hit->stepState);
                        x2_menuComboPanelStart(hit->target);
                        x2_menuStatPanelOpen(x2_actStepCounterGet()->stepState);
                    }
                    switch (hit->stepState) {
                    case 1: effect = HIT_EFFECT_STEP1; break;
                    case 2: effect = HIT_EFFECT_STEP2; break;
                    case 3: effect = HIT_EFFECT_STEP3; break;
                    default: effect = 0; break;
                    }
                    if (effect != 0 && kind == HIT_KIND_PLAIN) {
                        x2_unitEffectStart(hit->target, HIT_EFFECT_GROUP, effect);
                    }
                    if (flags & HIT_FLAG_CRITICAL) {
                        x2_unitEffectStart(hit->target, HIT_EFFECT_GROUP, HIT_EFFECT_TAKEN);
                    }
                }
            }
            hit->target->flags |= UNIT_FLAG_HIT_REACTED;
        }
    }
    return 1;
}

/* Special actions (AttackCommand.actionIdx) that flowSpecProcInit resolves and flowSpecProc steps through. */
enum {
    SPECIAL_ACTION_CURE_ALL = 0x38,         /* clears every status row of the target (calcStatResetCha) */
    SPECIAL_ACTION_HALVE_HP = 0x2A4,        /* clears the attacker's status rows 1 and 2 and halves its HP */
    SPECIAL_ACTION_CURE_ALL_2 = 0x2C3,      /* as SPECIAL_ACTION_CURE_ALL */
    SPECIAL_ACTION_ITEM_PICK = 0x2C4,       /* picks a random item (specInoriProc) */
    SPECIAL_ACTION_LEVEL_UP = 0x2C5,        /* the target gains a level */
    SPECIAL_ACTION_BOOST = 0x2C6,           /* the attacker gains a boost stock */
    SPECIAL_ACTION_STATUS_TEXT = 0x2C8,     /* shows the target's status text */
    SPECIAL_ACTION_STEAL = 0x2C9,           /* drops the target's first item half the time */
    SPECIAL_ACTION_TRANSFORM_FIRST = 0x2D5, /* 0x2D5..0x2D7: the attacker transforms */
    SPECIAL_ACTION_TRANSFORM_LAST = 0x2D7,
    SPECIAL_ACTION_STATUS_STEAL = 0x2F6 /* shows the status text, then drops the target's first item */
};
/* calcStatReset mask of every status of a row. */
#define STAT_ROW_ALL 0xFFFF

void x2_specAnalyzeProc(BattleUnit *unit);
void x2_unitTransformBegin(BattleUnit *unit, int action);

/*
 * Resolves the special action of command (an attack event, entry) on the first hit's target. A command that is no
 * transform and that attackSefFlag1Check refuses returns 0; otherwise 1 (the item pick and the steal resolve in
 * flowSpecProc).
 */
int x2_flowSpecProcInit(EventQueueEntry *entry, struct AttackCommand *command) {
    struct HitRecord *hit;

    if (x2_actionTransformSlotGet(command->actionIdx) == 0 && x2_attackSefFlag1Check(command->attacker, command->kind) == 0) {
        return 0;
    }
    hit = &x2_eventQueueFindAttackHit(0)->data.kind5;
    switch (command->actionIdx) {
    case SPECIAL_ACTION_HALVE_HP:
        x2_calcStatReset(command->attacker, STAT_ROW_1, STAT_ROW_ALL);
        x2_calcStatReset(command->attacker, STAT_ROW_2, STAT_ROW_ALL);
        x2_calcHp(command->attacker, -(command->attacker->stats->hp / 2));
        break;
    case SPECIAL_ACTION_CURE_ALL:
    case SPECIAL_ACTION_CURE_ALL_2:
        x2_calcStatResetCha(hit->target);
        x2_attackHitsShow(entry, command);
        break;
    case SPECIAL_ACTION_LEVEL_UP: x2_unitLevelAdd(hit->target, 1); break;
    case SPECIAL_ACTION_BOOST: x2_calcBc(command->attacker, 1); break;
    case SPECIAL_ACTION_STATUS_TEXT: x2_specAnalyzeProc(hit->target); break;
    case SPECIAL_ACTION_TRANSFORM_FIRST ... SPECIAL_ACTION_TRANSFORM_LAST:
        x2_unitTransformBegin(command->attacker, command->actionIdx);
        x2_screenFillStart();
        break;
    case SPECIAL_ACTION_STATUS_STEAL: x2_specAnalyzeProc(hit->target); break;
    case SPECIAL_ACTION_ITEM_PICK:
    case SPECIAL_ACTION_STEAL: break;
    }
    return 1;
}

/* The steps of a transforming action (actionTransformSlotGet gives its model): attackStep runs through them. */
enum {
    ATTACK_STEP_TRANSFORM, /* swap the attacker's model to the transform slot */
    ATTACK_STEP_FILL_IN,   /* hold the screen fill for ATTACK_FILL_FRAMES */
    ATTACK_STEP_RESOLVE,   /* resolve the attack (attackHitsShowAndWait), start the screen fill */
    ATTACK_STEP_RECREATE,  /* recreate the unit */
    ATTACK_STEP_RESTORE,   /* bind the battle slot's data again, show the monster slots */
    ATTACK_STEP_RESET,     /* reset the battle units */
    ATTACK_STEP_FILL_OUT   /* hold the screen fill again, then done */
};
#define ATTACK_FILL_FRAMES 3

/* The percent chance of the target's first drop for the two stealing actions (specNusumuProc): the steal takes it
 * half the time, the status steal always (else the second drop). */
#define STEAL_CHANCE_HALF 50
#define STEAL_CHANCE_SURE 100

extern int x2_attackStep;
extern int x2_attackFillWait;
extern int x2_attackStartedState;
void x2_specNusumuProc(BattleUnit *target, int value);
int x2_attackHitsShowAndWait(EventQueueEntry *entry, struct AttackCommand *owner);
void x2_unitRecreate(BattleUnit *owner);
void x2_battleUnitsReset(void);
void x2_specInoriProc(void);

/*
 * One step of the special actions of a queued attack (attackStep counts their steps); returns 1 when the action
 * is done. Plain actions resolve at once (attackEffectsFinished); the item pick and the steal free their effect key
 * first, the transforms swap the attacker, the status steal waits for the text block. Unknown actions return 0.
 */
int x2_flowSpecProc(EventQueueEntry *entry, struct AttackCommand *command) {
    struct MonsSlot **slots;
    struct HitRecord *hit;
    TecRecord *tec;
    struct DataSlot *slot;
    int done;

    done = 0;
    hit = &x2_eventQueueFindAttackHit(0)->data.kind5;
    tec = x2_tecRecordGet(command->actionIdx);
    switch (command->actionIdx) {
    case SPECIAL_ACTION_CURE_ALL:
    case SPECIAL_ACTION_HALVE_HP:
    case SPECIAL_ACTION_CURE_ALL_2:
    case SPECIAL_ACTION_LEVEL_UP:
    case SPECIAL_ACTION_BOOST: done = x2_attackEffectsFinished(command); break;
    case SPECIAL_ACTION_ITEM_PICK:
        if (x2_attackStep == 0) {
            if (x2_unitEffectKeyFree(command->attacker, x2_tecEffectGroupGet(command->attacker, tec), tec->effectRecord) !=
                0) {
                x2_specInoriProc();
                x2_attackStep++;
            }
        } else if (x2_battleMsgEndChk() != 0) {
            done = 1;
        }
        break;
    case SPECIAL_ACTION_STATUS_TEXT:
        if (x2_analyzePanelIsActive() == 0) {
            done = 1;
        }
        break;
    case SPECIAL_ACTION_STEAL:
        if (x2_attackStep == 0) {
            if (x2_unitEffectKeyFree(command->attacker, x2_tecEffectGroupGet(command->attacker, tec), tec->effectRecord) !=
                0) {
                x2_specNusumuProc(hit->target, STEAL_CHANCE_HALF);
                x2_attackStep++;
            }
        } else if (x2_battleMsgEndChk() != 0) {
            done = 1;
        }
        break;
    case SPECIAL_ACTION_TRANSFORM_FIRST ... SPECIAL_ACTION_TRANSFORM_LAST:
        switch (x2_attackStep) {
        case ATTACK_STEP_TRANSFORM:
            if (x2_dataCdSync() != 0) {
                break;
            }
            if (x2_sefCheckLoad() != 0) {
                break;
            }
            slot = x2_dataSlotFind(x2_actionTransformSlotGet(command->actionIdx));
            if (slot == 0) {
                return 1;
            }
            x2_unitBindActors(x2_ov01LastUnit, slot);
            x2_unitUnbind(x2_ov01LastUnit);
            x2_attackStartedState = 0;
            command->attacker = x2_ov01LastUnit;
            x2_unitAttachChild(x2_ov01LastUnit, x2_ov01ModelEntry, 0);
            x2_unitSetTimedPhase(x2_ov01LastUnit, 1);
            x2_attackFillWait = 0;
            x2_attackStep++;
            break;
        case ATTACK_STEP_FILL_IN:
            if (x2_attackFillWait >= ATTACK_FILL_FRAMES) {
                x2_screenFillEnd();
                x2_attackStep++;
            }
            x2_attackFillWait++;
            break;
        case ATTACK_STEP_RESOLVE:
            if (x2_attackHitsShowAndWait(entry, command) == 0) {
                break;
            }
            x2_screenFillStart();
            x2_attackStep++;
            break;
        case ATTACK_STEP_RECREATE:
            x2_unitRecreate(x2_ov01LastUnit);
            x2_attackStep++;
            break;
        case ATTACK_STEP_RESTORE:
            if (x2_dataCdSync() != 0) {
                break;
            }
            if (x2_sefCheckLoad() != 0) {
                break;
            }
            slot = x2_dataSlotFind(x2_manWorkGet()->slotIndex);
            if (slot == 0) {
                return 1;
            }
            x2_unitBindActors(x2_ov01LastUnit, slot);
            x2_statEffOn(x2_ov01LastUnit);
            command->attacker = x2_ov01LastUnit;
            x2_monsActiveSlotsGet(&slots);
            x2_monsSlotShow(slots[0]);
            x2_attackStep++;
            break;
        case ATTACK_STEP_RESET:
            x2_battleUnitsReset();
            x2_attackFillWait = 0;
            x2_attackStep++;
            break;
        case ATTACK_STEP_FILL_OUT:
            if (x2_attackFillWait >= ATTACK_FILL_FRAMES) {
                x2_screenFillEnd();
                done = 1;
            }
            x2_attackFillWait++;
            break;
        }
        break;
    case SPECIAL_ACTION_STATUS_STEAL:
        switch (x2_attackStep) {
        case 0:
            if (x2_analyzePanelIsActive() == 0) {
                x2_attackStep++;
            }
            break;
        case 1:
            x2_specNusumuProc(hit->target, STEAL_CHANCE_SURE);
            x2_attackStep++;
            break;
        default: done = x2_battleMsgEndChk() != 0; break;
        }
        break;
    }
    return done;
}

/* One weighted group of itemPickGroups: a roll below threshold picks one of its count items. */
typedef struct ItemPickGroup {
    int threshold;
    int count;
    int *items;
} ItemPickGroup;

#define ITEM_PICK_GROUPS 4

extern ItemPickGroup x2_itemPickGroups[ITEM_PICK_GROUPS];
/* The 0x80-byte message line specInoriProc builds, and the text "!" appended after the item name. */
extern char x2_itemPickText[];
const char x2_itemPickTextEnd[] = "!";


/* specInoriProc: rnd() picks one item from four weighted groups of itemPickGroups;
 * the item is added to the data box and its name is shown. */
void x2_specInoriProc(void) {
    int roll;
    int item;
    int i;

    roll = x2_rnd(99);
    item = 0;
    for (i = 0; i < ITEM_PICK_GROUPS; i++) {
        if (roll < x2_itemPickGroups[i].threshold) {
            item = x2_itemPickGroups[i].items[x2_rnd(x2_itemPickGroups[i].count - 1)];
            break;
        }
    }
    x2_dataBoxIncCategory1(item);
    strcpy(x2_itemPickText, x2_tableStringGet(1, 1));
    strcat(x2_itemPickText, x2_hitActionTextGet(item, 0));
    strcat(x2_itemPickText, x2_itemPickTextEnd);
    x2_msgPutObject(0x14, 0x120, x2_itemPickText, 0x2D, 0x1AC, 0x28);
}

/* StatBlock.flags bits specAnalyzeProc turns into the text mode (1 or 2). */
#define UNIT_TEXT_MODE_1 0x200
#define UNIT_TEXT_MODE_2 0x400
/* StatBlock.attributeReaction entries specAnalyzeProc marks (values from 0x15 on). */
#define UNIT_TEXT_SLOT_COUNT 8
#define UNIT_TEXT_SLOT_MARKED 0x15

/* Shows the status text block of unit: HP and EP with their caps, its table key
 * record, the text mode from the stat flags and the marked status slots as bits. */
void x2_specAnalyzeProc(BattleUnit *unit) {
    AnalyzeStats block;
    StatBlock *stats;
    struct EnemyRewardRecord *record;
    int mode;
    int bits;
    int i;

    stats = unit->stats;
    record = x2_enemyRewardRecordGet(stats->key);
    block.hp = stats->hp;
    block.maxHp = stats->maxHp;
    block.ep = stats->ep;
    block.maxEp = stats->maxEp;
    block.exp = record->exp;
    block.skillPoints = record->skillPoints;
    block.classPoints = record->classPoints;
    block.rareItemKind = record->firstCategory;
    block.rareItem = record->firstId;
    block.itemKind = record->secondCategory;
    block.item = record->secondId;
    mode = 1;
    if (!(stats->flags & UNIT_TEXT_MODE_1)) {
        mode = 0;
        if (stats->flags & UNIT_TEXT_MODE_2) {
            mode = 2;
        }
    }
    block.attackType = mode;
    bits = 0;
    for (i = 0; i < UNIT_TEXT_SLOT_COUNT; i++) {
        if (unit->stats->attributeReaction[i] >= UNIT_TEXT_SLOT_MARKED) {
            bits |= 1 << i;
        }
    }
    block.attributes = bits;
    x2_analyzePanelStart(0x14, 0x64, &block);
}

/* BattleUnit.flags bits of the data box drops already taken from a unit: the first and the second pair of its
 * EnemyRewardRecord. */
#define UNIT_FLAG_DROP_FIRST 0x10000
#define UNIT_FLAG_DROP_SECOND 0x8000
/* The data box category whose names itemTextGet gives (the others: hitActionTextGet). */
#define DATA_BOX_CATEGORY_2 2

/*
 * The data box drop of a unit: with chance percent its first pair, else (or when that is empty or taken) its
 * second; a pair is taken once. Composes the drop message ("<name> ..." or the nothing text) in itemPickText and
 * shows it.
 */
void x2_specNusumuProc(BattleUnit *unit, int percent) {
    struct EnemyRewardRecord *record;
    char *name;
    int category;
    int id;

    record = x2_enemyRewardRecordGet(unit->stats->key);
    if ((x2_cheat_guaranteed_rare_steal() || x2_ov01RollPercent(percent) != 0) && record->firstId != 0 &&
        !(unit->flags & UNIT_FLAG_DROP_FIRST)) {
        category = record->firstCategory;
        id = record->firstId;
        unit->flags |= UNIT_FLAG_DROP_FIRST;
    } else if (record->secondId != 0 && !(unit->flags & UNIT_FLAG_DROP_SECOND)) {
        category = record->secondCategory;
        id = record->secondId;
        unit->flags |= UNIT_FLAG_DROP_SECOND;
    } else {
        category = -1;
        id = 0;
    }
    if (id != 0) {
        if (category == DATA_BOX_CATEGORY_2) {
            name = x2_itemTextGet(id, 0);
        } else {
            name = x2_hitActionTextGet(id, 0);
        }
        strcpy(x2_itemPickText, x2_tableStringGet(2, 1));
        strcat(x2_itemPickText, name);
        strcat(x2_itemPickText, x2_itemPickTextEnd);
        x2_dataBoxInc(category, id);
    } else {
        strcpy(x2_itemPickText, x2_tableStringGet(3, 1));
    }
    x2_msgPutObject(0x14, 0x120, x2_itemPickText, 0x2D, 0x1AC, 0x28);
}

/* The sef gate the transform closes (owner 0). */
#define TRANSFORM_SEF_GATE 0x37
/* Half a turn in radians (pi): the facing of the transformed unit and of the pair units in eventPairBegin. */
#define ANGLE_HALF_TURN 3.1415927f

/*
 * Starts the transform of unit by action: keeps its key as the battle slot index and its facing as the battle
 * scale, rebinds the side-2 units, removes the unit and creates the transformed one (actionTransformSlotGet) as
 * ov01LastUnit facing pi, loads its data and hides the first monster slot.
 */
void x2_unitTransformBegin(BattleUnit *unit, int action) {
    struct MonsSlot **slots;
    BattleUnit **units;
    BattleUnit *other;
    int count;
    int i;
    int key;
    int posIndex;
    int model;

    x2_manWorkGet()->slotIndex = unit->stats->key;
    count = x2_unitTblGet(2, &units);
    for (i = 0; i < count; i++) {
        other = units[i];
        if (other != 0) {
            other->unit->drawFlags &= ~ACTOR_STATE_UNBOUND;
            x2_unitBindSetup(other);
        }
    }
    posIndex = unit->stats->posIndex;
    key = unit->stats->key;
    x2_manWorkGet()->scale = unit->stats->facing;
    x2_sefReleaseID(unit->stats->sequenceIndex);
    x2_unitRemove(unit);
    model = x2_actionTransformSlotGet(action);
    x2_ov01LastUnit = x2_unitPlCreate(model);
    x2_unitClearSnapshot(unit);
    unit->stats->posIndex = posIndex;
    x2_unitSetAngleRadians(x2_ov01LastUnit, 3.1415927f);
    x2_dataUnitFileLoad(model);
    x2_dataSlotFlagClear(key);
    x2_monsActiveSlotsGet(&slots);
    x2_monsSlotHide(slots[0]);
    x2_sefSetGateForId(0, TRANSFORM_SEF_GATE);
    x2_decoFlagsSetAll();
}

int x2_attackHitsShowAndWait(EventQueueEntry *entry, struct AttackCommand *owner) {
    x2_attackHitsShow(entry, owner);
    return x2_attackEffectsFinished(owner);
}

/*
 * unitRecreate (proposed unitRecreate): replaces the owner unit by a new one created at
 * the battle index, keeping the owner's level and the battle scale; the data slot of
 * the owner's key is released first.
 */
void x2_unitRecreate(BattleUnit *owner) {
    f32 scale;
    int level;
    int index;

    level = owner->stats->posIndex;
    scale = x2_manWorkGet()->scale;
    x2_dataSlotFlagClear(owner->stats->key);
    x2_dataSlotRelease(owner->stats->key);
    x2_unitRemove(owner);
    index = x2_manWorkGet()->slotIndex;
    x2_ov01LastUnit = x2_unitPlCreate(index);
    x2_unitLoadSnapshot(owner, level);
    x2_unitSetAngleRadians(x2_ov01LastUnit, scale);
    x2_dataUnitFileLoad(index);
    x2_unitEffectFilesSetup(index);
}

/*
 * battleUnitsReset (proposed battleUnitsReset): sets bit 1 of every unit's object flags,
 * resets the battle index to 0, calls sefSetGateForId(1, 0x37) and clears the deco flags.
 */
void x2_battleUnitsReset(void) {
    BattleUnit **items;
    int count;
    int index;
    BattleUnit *owner;

    index = 0;
    count = x2_unitTblGet(2, &items);
    if (count > 0) {
        do {
            owner = items[index];
            index += 1;
            if (owner != 0) {
                owner->unit->drawFlags |= ACTOR_STATE_UNBOUND;
                x2_unitUnbind(owner);
            }
        } while (index < count);
    }
    x2_manWorkGet()->slotIndex = 0;
    x2_sefSetGateForId(1, 0x37);
    x2_decoFlagsClearAll();
}

/* Maps the ids 0x2D5..0x2D7 to 0x8D..0x8F, any other id to 0. */
int x2_actionTransformSlotGet(int id) {
    int value;

    switch (id) {
    case 0x2D5: value = 0x8D; break;
    case 0x2D6: value = 0x8E; break;
    case 0x2D7: value = 0x8F; break;
    default: value = 0; break;
    }
    return value;
}

/* Effect key ranges of the unit's own sequence: keys 700..733 move up by 100 for a technique of extent below 8. */
#define TEC_EFFECT_SEQUENCE_FIRST 700
#define TEC_EFFECT_SEQUENCE_COUNT 34
#define TEC_EFFECT_SEQUENCE_SHIFT 100

/* The effect group a technique uses for the unit (the high half of the key unitEffectKeyFree tests), by the
 * technique's gateFlag: fixed groups, the unit's sequence + 10, or the unit's sequence. */
int x2_tecEffectGroupGet(BattleUnit *unit, TecRecord *tec) {
    int group;

    switch (tec->techClass) {
    case 2:
    case 3: group = 0; break;
    case 9: group = 200; break;
    case 4: group = unit->stats->sequenceIndex + 10; break;
    case 1: group = 50; break;
    case 5: group = 14; break;
    case 6:
    case 7:
    case 8:
    default:
        group = unit->stats->sequenceIndex;
        if ((unsigned int)(group - TEC_EFFECT_SEQUENCE_FIRST) < TEC_EFFECT_SEQUENCE_COUNT) {
            if (tec->effectRecord < 8) {
                group += TEC_EFFECT_SEQUENCE_SHIFT;
            }
        }
        break;
    }
    return group;
}

/* EffectRequest.hitCode: the low twelve bits carry the low byte of the technique's actionBits (hits of kind
 * HIT_KIND_PLAIN), the top four bits the target's flags & 3 (EFFECT_HIT_ROW_OTHER for the other hits). */
#define EFFECT_HIT_CODE 0x0FFF
#define EFFECT_HIT_ROW 0xF000
#define EFFECT_HIT_ROW_SHIFT 12
#define EFFECT_HIT_ROW_OTHER 3

/* Starts the effects of a kind-3 attack event: per kind-4 record the technique's effect on the attacker (and its
 * pair partner, gateFlag 1), once per kind-5 record (hit) with that hit's target. A pair technique runs only its
 * first record. */
void x2_attackEffectsStart(EventQueueEntry *event) {
    struct EffectRequest request;
    struct AttackCommand *attack;
    struct HitRecord *hit;
    TecRecord *tec;
    BattleUnit *partner;
    StatBlock *stats;
    int actions;
    int hits;
    int i;
    int j;
    unsigned short hitMode;

    actions = event->data.args.actions;
    hits = event->data.args.hits;
    for (i = 0; i < actions; i++) {
        memset(&request, 0, sizeof(request));
        attack = &x2_eventQueueFindAttackAction(i)->data.attack;
        tec = x2_tecRecordGet(attack->actionIdx);
        request.key = (x2_tecEffectGroupGet(attack->attacker, tec) << EFFECT_KEY_GROUP_SHIFT) | tec->effectRecord;
        request.mode = attack->attacker->stats->state;
        if (tec->techClass == TEC_GATE_PAIR) {
            partner = x2_unitPairPartnerFind(attack->attacker, attack->id);
            stats = attack->attacker->stats;
            if (stats->key == x2_pairLinkGet(attack->id)->slotFirst) {
                request.head = attack->attacker->unit;
                request.partner = partner->unit;
                request.parts[0] = attack->attacker->children[0];
                request.parts[1] = attack->attacker->children[1];
                request.parts[2] = partner->children[0];
                request.parts[3] = partner->children[1];
            } else {
                request.head = partner->unit;
                request.partner = attack->attacker->unit;
                request.parts[0] = partner->children[0];
                request.parts[1] = partner->children[1];
                request.parts[2] = attack->attacker->children[0];
                request.parts[3] = attack->attacker->children[1];
            }
        } else {
            request.head = attack->attacker->unit;
            request.parts[0] = attack->attacker->children[0];
            request.parts[1] = attack->attacker->children[1];
            request.parts[2] = attack->attacker->children[2];
        }
        for (j = 0; j < hits;) {
            hit = &x2_eventQueueFindAttackHit(j++)->data.kind5;
            /* hitMode is read before the target stores and stored after the state; other orders schedule
             * the loads and stores differently. */
            hitMode = hit->hitMode.word;
            request.target = hit->target->unit;
            request.targetState = hit->target->stats->state;
            request.hitMode = hitMode;
            if ((unsigned char)hitMode == HIT_KIND_PLAIN) {
                /* Three separate updates of the halfword, as the original stores it three times. */
                request.hitCode &= EFFECT_HIT_ROW;
                request.hitCode =
                    (request.hitCode | (unsigned char)x2_tecRecordGet(attack->actionIdx)->attributeBits) & EFFECT_HIT_CODE;
                request.hitCode |= (hit->target->stats->flags & 3) << EFFECT_HIT_ROW_SHIFT;
            } else {
                request.hitCode = (request.hitCode & EFFECT_HIT_CODE) | (EFFECT_HIT_ROW_OTHER << EFFECT_HIT_ROW_SHIFT);
            }
            x2_sefCreateEffect(&request);
        }
        if (tec->techClass == TEC_GATE_PAIR) {
            break;
        }
    }
}

/* Starts effect (keyHigh, keyLow) on the unit's actor. */
void x2_unitEffectStart(BattleUnit *object, int keyHigh, int keyLow) {
    struct EffectRequest request;

    memset(&request, 0, sizeof(request));
    request.key = (keyHigh << 0xC) | keyLow;
    request.head = object->unit;
    request.target = object->unit;
    x2_sefCreateEffect(&request);
}

/* Large units (UNIT_KEY_LARGE_*, the slots with linkedSlots) start their effects in mode 3, the others in mode 2. */

/* Starts effect (keyHigh, keyLow) on the unit's actor, in mode 3 for unit keys 11..15, else 2. */
void x2_unitEffectStartMode(BattleUnit *object, int keyHigh, int keyLow) {
    struct EffectRequest request;
    int mode;

    memset(&request, 0, sizeof(request));
    mode = ((unsigned int)(object->stats->keyUnsigned - UNIT_KEY_LARGE_FIRST) < UNIT_KEY_LARGE_COUNT) ? 3 : 2;
    request.key = (keyHigh << EFFECT_KEY_GROUP_SHIFT) | keyLow;
    request.head = object->unit;
    request.mode = mode;
    request.target = object->unit;
    x2_sefCreateEffect(&request);
}

/* The effect of the unit's own sequence group that statEffOn, statEffOff and battleExecDead switch
 * (sefApplyRecordMode): record 8 of the group. */
#define SEQUENCE_EFFECT_RECORD 8
#define SEQUENCE_EFFECT_KEY(sequence) (((sequence) << EFFECT_KEY_GROUP_SHIFT) | SEQUENCE_EFFECT_RECORD)

void x2_statEffOn(BattleUnit *object) {
    x2_sefApplyRecordMode(object->unit, (object->stats->sequenceIndex << 0xc) | 8, 3);
    x2_statEffProc(object);
}

void x2_statEffOff(BattleUnit *object) {
    x2_sefApplyRecordMode(object->unit, (object->stats->sequenceIndex << 0xC) | 8, 2);
    x2_sefApplyRecordMode(object->unit, 0x12C001, 1);
    x2_sefApplyRecordMode(object->unit, 0x12C002, 1);
    x2_sefApplyRecordMode(object->unit, 0x12C003, 1);
}

/* Status aura effects of a unit: effect group 0x12C, records 1..3 (one per state statEffProc tells apart). */
#define AURA_GROUP 0x12C
#define AURA_KEY(record) ((AURA_GROUP << 12) | (record))

/*
 * Shows the status aura that matches the unit's state (stat 2 at level 1, stat 2 at any level, stat 1 at any
 * level), starting it when it does not run yet, and switches the other two auras off (mode 1). Nothing for a unit
 * with flag 2.
 */
void x2_statEffProc(BattleUnit *object) {
    if (object->flags & UNIT_FLAG_HIDDEN) {
        return;
    }
    if (x2_calcStatGet(object, 2, 1)) {
        if (!x2_sefOwnerPairInUse(object->unit, AURA_KEY(3))) {
            x2_unitEffectStart(object, AURA_GROUP, 3);
        }
        x2_sefApplyRecordMode(object->unit, AURA_KEY(2), 1);
        x2_sefApplyRecordMode(object->unit, AURA_KEY(1), 1);
    } else if (x2_calcStatGet(object, 2, 0xFFFF)) {
        if (!x2_sefOwnerPairInUse(object->unit, AURA_KEY(2))) {
            x2_unitEffectStart(object, AURA_GROUP, 2);
        }
        x2_sefApplyRecordMode(object->unit, AURA_KEY(3), 1);
        x2_sefApplyRecordMode(object->unit, AURA_KEY(1), 1);
    } else if (x2_calcStatGet(object, 1, 0xFFFF)) {
        if (!x2_sefOwnerPairInUse(object->unit, AURA_KEY(1))) {
            x2_unitEffectStart(object, AURA_GROUP, 1);
        }
        x2_sefApplyRecordMode(object->unit, AURA_KEY(3), 1);
        x2_sefApplyRecordMode(object->unit, AURA_KEY(2), 1);
    } else {
        x2_sefApplyRecordMode(object->unit, AURA_KEY(1), 1);
        x2_sefApplyRecordMode(object->unit, AURA_KEY(2), 1);
        x2_sefApplyRecordMode(object->unit, AURA_KEY(3), 1);
    }
}

void x2_unitSlotShowPart(BattleUnit *object);
void x2_unitSlotHidePart(BattleUnit *object);
void x2_unitSlotShowHidePart(BattleUnit *object, int index);
void x2_unitSlotHideShowPart(BattleUnit *object, int index);
struct FadeTask *x2_unitSlotFadeInStart(BattleUnit *object, int index);
struct FadeTask *x2_unitSlotFadeOutStart(BattleUnit *object, int index);

/* Bits of the attacker's sef entry flags (sefGetEntryFlags) that scenarioMtd acts on, named by the call each
 * one triggers. */
#define SEF_ENTRY_DECO_CLEAR 0x2           /* decoFlagsClearAll */
#define SEF_ENTRY_SLOT0_HIDE_SHOW 0x10     /* unitSlotHideShowPart(unit, 0) */
#define SEF_ENTRY_SLOT0_SHOW_HIDE 0x20     /* unitSlotShowHidePart(unit, 0) */
#define SEF_ENTRY_SLOT1_HIDE_SHOW 0x40     /* unitSlotHideShowPart(unit, 1) */
#define SEF_ENTRY_SLOT1_SHOW_HIDE 0x80     /* unitSlotShowHidePart(unit, 1) */
#define SEF_ENTRY_SLOT0_OUT 0x100          /* slot 0 fades out or pauses */
#define SEF_ENTRY_SLOT0_IN 0x200           /* slot 0 fades in or resumes */
#define SEF_ENTRY_SLOT1_OUT 0x400          /* slot 1 fades out or pauses */
#define SEF_ENTRY_SLOT1_IN 0x800           /* slot 1 fades in or resumes */
#define SEF_ENTRY_SCRIPT_EVENT 0x1000      /* unitScriptEventSend(SEF_ENTRY_SCRIPT_EVENT_KIND) */
#define SEF_ENTRY_PLAY_ACTION_SOUND 0x2000 /* unitPlayActionSound with the action index */
#define SEF_ENTRY_SLOT_FADE 0x4000         /* the slot in/out bits fade instead of pause/resume */
#define SEF_ENTRY_SLOT1_PART_HIDE 0x10000  /* unitSlotHidePart */
#define SEF_ENTRY_SLOT1_PART_SHOW 0x20000  /* unitSlotShowPart */
#define SEF_ENTRY_MONS_PARTS_HIDE 0x40000  /* hides the "ck_sc3m" parts of the first monster slot */
#define SEF_ENTRY_SIDE1_UNBIND 0x800000    /* unitUnbind on every side-1 unit */
#define SEF_ENTRY_SELECTOR_MASK 0xF000000  /* unitSetSelector(unit, field - 1) when nonzero */
#define SEF_ENTRY_SELECTOR_SHIFT 24
#define SEF_ENTRY_SIDE1_BIND 0x10000000      /* unitBindSetup on every side-1 unit */
#define SEF_ENTRY_MONS_SLOT1_HIDE 0x20000000 /* monsSlotHide on the second monster slot */
#define SEF_ENTRY_DECO_SET 0x40000000        /* decoFlagsSetAll */

/* The unitScriptEventSend kind SEF_ENTRY_SCRIPT_EVENT sends. */
#define SEF_ENTRY_SCRIPT_EVENT_KIND 12

/*
 * Runs the scene actions of an attack: the flags of the sef entry of the attacker's actor (sefGetEntryFlags) select
 * them bit by bit: show/hide the actor slots and parts, fade or pause the slots (SEF_ENTRY_SLOT_FADE picks
 * fading), hide the two "ck_sc3m" parts of the first monster slot, set the unit's selector
 * (SEF_ENTRY_SELECTOR_MASK), unbind or bind the side-1 units, hide the second monster slot, set or clear the deco
 * flags, send a script event and play the action sound (unitPlayActionSound).
 */
void x2_scenarioMtd(struct AttackCommand *command) {
    UnitScriptEvent event;
    BattleUnit *unit;
    unsigned int flags;
    unsigned int selector;

    unit = command->attacker;
    flags = x2_sefGetEntryFlags(unit->unit);
    if (flags & SEF_ENTRY_SLOT0_HIDE_SHOW) {
        x2_unitSlotHideShowPart(unit, 0);
    }
    if (flags & SEF_ENTRY_SLOT0_SHOW_HIDE) {
        x2_unitSlotShowHidePart(unit, 0);
    }
    if (flags & SEF_ENTRY_SLOT1_HIDE_SHOW) {
        x2_unitSlotHideShowPart(unit, 1);
    }
    if (flags & SEF_ENTRY_SLOT1_SHOW_HIDE) {
        x2_unitSlotShowHidePart(unit, 1);
    }
    if (flags & SEF_ENTRY_SLOT1_PART_HIDE) {
        x2_unitSlotHidePart(unit);
    }
    if (flags & SEF_ENTRY_SLOT1_PART_SHOW) {
        x2_unitSlotShowPart(unit);
    }
    if (flags & SEF_ENTRY_SLOT_FADE) {
        if (flags & SEF_ENTRY_SLOT0_OUT) {
            x2_unitSlotFadeOutStart(unit, 0);
        }
        if (flags & SEF_ENTRY_SLOT0_IN) {
            x2_unitSlotFadeInStart(unit, 0);
        }
        if (flags & SEF_ENTRY_SLOT1_OUT) {
            x2_unitSlotFadeOutStart(unit, 1);
        }
        if (flags & SEF_ENTRY_SLOT1_IN) {
            x2_unitSlotFadeInStart(unit, 1);
        }
    } else {
        if (flags & SEF_ENTRY_SLOT0_OUT) {
            x2_unitSlotPause(unit, 0);
        }
        if (flags & SEF_ENTRY_SLOT0_IN) {
            x2_unitSlotResume(unit, 0);
        }
        if (flags & SEF_ENTRY_SLOT1_OUT) {
            x2_unitSlotPause(unit, 1);
        }
        if (flags & SEF_ENTRY_SLOT1_IN) {
            x2_unitSlotResume(unit, 1);
        }
    }
    /* Each block keeps its own slots/units local: the original gives all four their own stack word. */
    if (flags & SEF_ENTRY_MONS_PARTS_HIDE) {
        struct MonsSlot **slots;

        x2_monsActiveSlotsGet(&slots);
        x2_XenoActorHidePart(slots[0]->actor, "ck_sc3m01");
        x2_XenoActorHidePart(slots[0]->actor, "ck_sc3m02");
    }
    selector = flags & SEF_ENTRY_SELECTOR_MASK;
    if (selector != 0) {
        x2_unitSetSelector(unit, (selector >> SEF_ENTRY_SELECTOR_SHIFT) - 1);
    }
    if (flags & SEF_ENTRY_SIDE1_UNBIND) {
        BattleUnit **units;
        int count;
        int i;

        count = x2_unitTblGet(1, &units);
        for (i = 0; i < count; i++) {
            if (units[i] != 0) {
                x2_unitUnbind(units[i]);
            }
        }
    }
    if (flags & SEF_ENTRY_SIDE1_BIND) {
        BattleUnit **units;
        int count;
        int i;

        count = x2_unitTblGet(1, &units);
        for (i = 0; i < count; i++) {
            if (units[i] != 0) {
                x2_unitBindSetup(units[i]);
            }
        }
    }
    if (flags & SEF_ENTRY_MONS_SLOT1_HIDE) {
        struct MonsSlot **slots;

        x2_monsActiveSlotsGet(&slots);
        if (slots[1] != 0) {
            x2_monsSlotHide(slots[1]);
        }
    }
    if (flags & SEF_ENTRY_DECO_SET) {
        x2_decoFlagsSetAll();
    }
    if (flags & SEF_ENTRY_DECO_CLEAR) {
        x2_decoFlagsClearAll();
    }
    if (flags & SEF_ENTRY_SCRIPT_EVENT) {
        event.unit = unit;
        x2_unitScriptEventSend(SEF_ENTRY_SCRIPT_EVENT_KIND, &event);
    }
    if (flags & SEF_ENTRY_PLAY_ACTION_SOUND) {
        x2_unitPlayActionSound(unit, command->actionIdx);
    }
}

/* unitSlotResume: clears the pause bit of the slot and sets its alpha to 1.0. */
void x2_unitSlotResume(BattleUnit *object, int index) {
    struct XenoActor *unit;

    unit = object->children[index];
    if (unit != 0) {
        unit->drawFlags &= ~4;
        unit->alpha = 1.0f;
    }
}

/* unitSlotPause: sets the pause bit of the slot and its alpha to 0. */
void x2_unitSlotPause(BattleUnit *object, int index) {
    struct XenoActor *unit;

    unit = object->children[index];
    if (unit != 0) {
        unit->alpha = 0;
        unit->drawFlags |= 4;
    }
}

extern const char *x2_ov01Slot1Part;

/* unitSlotShowPart (proposed unitSlotShowPart): shows part ov01Slot1Part of slot 1 when the slot exists. */
void x2_unitSlotShowPart(BattleUnit *object) {
    struct XenoActor *unit;

    unit = object->children[1];
    if (unit != 0) {
        x2_XenoActorShowPart(unit, x2_ov01Slot1Part);
    }
}

/* unitSlotHidePart (proposed unitSlotHidePart): hides part ov01Slot1Part of slot 1 when the slot exists. */
void x2_unitSlotHidePart(BattleUnit *object) {
    struct XenoActor *unit;

    unit = object->children[1];
    if (unit != 0) {
        x2_XenoActorHidePart(unit, x2_ov01Slot1Part);
    }
}

/* The part of the unit's own actor that stands in for a slot actor (unitSlotShowHidePart hides it while the slot
 * is shown, unitSlotHideShowPart shows it while the slot is paused). */
extern const char *x2_ov01UnitSlotPart;

/* Shows slot index of the unit (clears the pause bit, alpha 1) and hides part ov01UnitSlotPart of its actor. */
void x2_unitSlotShowHidePart(BattleUnit *object, int index) {
    struct XenoActor *unit;

    unit = object->children[index];
    if (unit != 0) {
        unit->drawFlags &= ~ACTOR_STATE_HIDDEN;
        unit->alpha = 1.0f;
        x2_XenoActorHidePart(object->unit, x2_ov01UnitSlotPart);
    }
}

/* Pauses slot index of the unit (alpha 0, pause bit) and shows part ov01UnitSlotPart of its actor. */
void x2_unitSlotHideShowPart(BattleUnit *object, int index) {
    struct XenoActor *unit;

    unit = object->children[index];
    if (unit != 0) {
        unit->alpha = 0;
        unit->drawFlags |= ACTOR_STATE_HIDDEN;
        x2_XenoActorShowPart(object->unit, x2_ov01UnitSlotPart);
    }
}

/* Fades slot index of the unit in (unitSlotFadeIn). */
struct FadeTask *x2_unitSlotFadeInStart(BattleUnit *object, int index) {
    return x2_unitSlotFadeIn(object, index);
}

/* Fades slot index of the unit out (unitSlotFadeOut). */
struct FadeTask *x2_unitSlotFadeOutStart(BattleUnit *object, int index) {
    return x2_unitSlotFadeOut(object, index);
}

int x2_eventAttackActionSkip(void) {
    return 1;
}

int x2_eventAttackHitSkip(void) {
    return 1;
}

/*
 * Loads what the action of request needs: the motion entries of its technique (one, or two for a pair technique,
 * the partner's first when the unit is not the pair's first slot), the model of a gateFlag-5 technique's target
 * record (joint in pairSecond[2]) and its effect group. Returns 1.
 */
int x2_actionResourcesLoad(EventQueueEntry *entry) {
    BattleUnit *unit;
    int value;
    TecRecord *tec;
    SpecialAttackRecord *record;
    int first;
    int second;
    int group;

    unit = entry->data.args.unit;
    tec = x2_tecRecordGet(entry->data.args.tecIndex);
    value = entry->data.args.pairIndex;
    x2_ov01ModelEntry = 0;
    if (tec->motionIndex != 0) {
        if (tec->techClass == TEC_GATE_PAIR) {
            if (x2_pairLinkGet(value)->slotFirst == unit->stats->key) {
                first = 0;
                second = 1;
            } else {
                first = 1;
                second = 0;
            }
            x2_ov01ModelEntry = x2_dataMotEntryLoad(tec->motionIndex, first, 0);
            x2_ov01ModelEntry = x2_dataMotEntryLoad(tec->motionIndex, second, 1);
        } else {
            x2_ov01ModelEntry = x2_dataMotEntryLoad(tec->motionIndex, 0, 0);
        }
    }
    if (tec->techClass == TEC_GATE_TARGET_MODEL) {
        record = x2_attackTargetRecordGet(value);
        if (record->modelIndex != 0) {
            unit->stats->pairSecond[2] = record->modelJoint;
            x2_ov01ModelEntry = x2_dataModelEntryLoad(record->modelIndex);
        }
    }
    group = x2_tecEffectGroupGet(unit, tec);
    x2_sefLoadEffect((group << EFFECT_KEY_GROUP_SHIFT) | tec->effectRecord, group);
    return 1;
}

/* 1 once no CD read and no load wait is pending. */
int x2_ov01LoadsIdle(void) {
    if (x2_dataCdSync() == 0) {
        if (x2_sefCheckLoad() == 0) {
            return 1;
        }
    }
    return 0;
}

/*
 * unitAttachRequest (proposed unitAttachRequest): the kind-8 event handler. It attaches
 * the requested unit to the model entry in ov01ModelEntry; when the slot's state is 1 it
 * also attaches the handle that unitPairPartnerFind matches for the request's value.
 */
int x2_unitAttachRequest(EventQueueEntry *entry) {
    BattleUnit *unit;

    if (x2_ov01ModelEntry != 0) {
        unit = entry->data.args.unit;
        x2_unitAttachChild(unit, x2_ov01ModelEntry, 0);
        if (x2_tecRecordGet(entry->data.args.tecIndex)->techClass == 1) {
            x2_unitAttachChild(x2_unitPairPartnerFind(unit, entry->data.args.pairIndex), x2_ov01ModelEntry, 1);
        }
    }
    return 1;
}

/*
 * unitSpawnFromRequest (proposed unitSpawnFromRequest): the kind-9 event handler. It creates
 * the requested unit (unitPlCreate for ids outside 0x10..0x8C, else unitEnCreate),
 * loads its snapshot and angle, loads its data and keeps it in ov01LastUnit with flag 8.
 */
int x2_unitSpawnFromRequest(EventQueueEntry *entry) {
    int id;
    int index;
    int value;

    id = entry->data.args.actions;
    index = entry->data.args.tecIndex;
    value = entry->data.args.pairIndex;
    if ((u32)(id - 0x10) >= 0x7D) {
        x2_ov01LastUnit = x2_unitPlCreate(id);
    } else {
        x2_ov01LastUnit = x2_unitEnCreate(id);
    }
    x2_unitLoadSnapshot(x2_ov01LastUnit, index);
    x2_unitSetAngleDegrees(x2_ov01LastUnit, value);
    x2_dataUnitFileLoad(id);
    x2_unitEffectFilesSetup(id);
    x2_ov01LastUnit->flags |= 8;
    return 1;
}

/* Bind event handler: binds the data slot of request id to ov01LastUnit, fades
 * it in and starts the load (returns 0); on the next calls returns 1 once the
 * load is done. 0 also when the slot is not found. */
int x2_unitBindRequest(EventQueueEntry *entry) {
    struct DataSlot *slot;

    if (x2_eventStepStarted == 0) {
        slot = x2_dataSlotFind(entry->data.args.actions);
        if (slot == 0) {
            return 0;
        }
        x2_unitBindActors(x2_ov01LastUnit, slot);
        x2_unitFadeIn(x2_ov01LastUnit);
        x2_statEffOn(x2_ov01LastUnit);
        x2_ov01LoadRequest(slot);
        x2_eventStepStarted = 1;
    } else if (x2_ov01LoadIsDone() != 0) {
        return 1;
    }
    return 0;
}

/* Object flags a unit loses when it leaves the action stock here (UNIT_FLAG_STOCKED and two more). */
#define UNIT_FLAGS_STOCK_CLEAR 0x4208

/* Battle unit keys from this one on are monsters (pool B); below are the party slots. */
#define UNIT_KEY_POOL_B_FIRST 16

/* menuStatPanelNew kind battleExecDead opens for a defeated monster in action step 2. */
#define STAT_PANEL_DEFEAT 7

/* unitScriptEventSend kind battleExecDead sends for a unit that is taken out, with the index of its source. */
#define DEFEAT_SCRIPT_EVENT 8

/*
 * For every unit: a unit that cannot act or has no HP left (and is not the battle state's last object) is taken out
 * of the action stock; then, once its move commands are queued, a monster adds its battle result, arms the menus,
 * releases its sequence and aura effects (and opens stat panel 7 in action step 2 when its key record has a step
 * rate), a party unit releases its effects through statEffOff; both report to the unit's script (event 8) with
 * the index of the unit's source. Returns 1.
 */
int x2_battleExecDead(void) {
    UnitScriptEvent event;
    struct UnitTableRef table;
    int stockIndex;
    int count;
    int i;

    count = x2_unitTblGet(UNIT_SIDE_ALL, &table.units);
    for (i = 0; i < count; i++) {
        if (table.units[i] == 0) {
            continue;
        }
        if (x2_calcBattleChk(table.units[i]) == 0 || table.units[i]->stats->hp == 0) {
            if (table.units[i] != x2_manWorkGet()->lastObject) {
                while (x2_actStockRemove(table.units[i], &stockIndex) != 0) {
                    if (stockIndex > 0) {
                        x2_menuStockDead(stockIndex);
                    }
                }
                table.units[i]->flags &= ~UNIT_FLAGS_STOCK_CLEAR;
            }
        }
        if (x2_unitCmdDeadSet(table.units[i]) == 0) {
            continue;
        }
        if (table.units[i]->stats->key >= UNIT_KEY_POOL_B_FIRST) {
            x2_monsGainSet(table.units[i]);
            x2_menuUnitPanelArmTimer();
            x2_menuIconListClose();
            x2_menuComboPanelArmTick();
            x2_sefApplyRecordMode(table.units[i]->unit, SEQUENCE_EFFECT_KEY(table.units[i]->stats->sequenceIndex),
                               SEF_RECORD_MODE_RELEASE);
            x2_sefApplyRecordMode(table.units[i]->unit, AURA_KEY(1), SEF_RECORD_MODE_RELEASE);
            x2_sefApplyRecordMode(table.units[i]->unit, AURA_KEY(2), SEF_RECORD_MODE_RELEASE);
            x2_sefApplyRecordMode(table.units[i]->unit, AURA_KEY(3), SEF_RECORD_MODE_RELEASE);
            if (x2_actStepCounterValue() == 2 && x2_enemyRewardRecordGet(table.units[i]->stats->key)->skillPoints != 0) {
                x2_menuStatPanelNew(STAT_PANEL_DEFEAT);
            }
        } else {
            x2_statEffOff(table.units[i]);
        }
        event.unit = table.units[i];
        if (table.units[i]->stats->source != 0) {
            event.words[0] = x2_unitNoGet(STAT_SOURCE(table.units[i]->stats));
        } else {
            event.words[0] = 0;
        }
        x2_unitScriptEventSend(DEFEAT_SCRIPT_EVENT, &event);
    }
    return 1;
}

int x2_stat1Proc(BattleUnit *unit, int commandKind, int hitDamage, int hitMode);

/*
 * battleResolveStatus (proposed battleResolveStatus): the kind-12 event handler. While the
 * battle object has status bits in rows 1-3 it waits for its queue (returns 0); then it
 * resolves the object and each unit with state 0: HP adjust, level add and act stock
 * for bit 0x4000 of row 3, HP adjust for bit 0x400, and both bits are cleared.
 */
int x2_battleResolveStatus(void) {
    BattleUnit **units;
    BattleUnit *object;
    BattleUnit *unit;
    int commandKind;
    int hitDamage;
    int hitMode;
    int count;
    int i;
    int result;

    object = x2_manWorkGet()->object;
    commandKind = x2_manWorkGet()->commandKind;
    hitDamage = x2_manWorkGet()->hitDamage;
    hitMode = x2_manWorkGet()->hitMode;
    if (object != 0 && (x2_calcStatGet(object, 1, 0xFFFF) != 0 || x2_calcStatGet(object, 2, 0xFFFF) != 0 ||
                        x2_calcStatGet(object, 3, 0xFFFF) != 0)) {
        result = x2_unitQueueIsEmpty(object);
        if (result == 0) {
            return 0;
        }
        x2_stat1Proc(object, commandKind, hitDamage, hitMode);
    }
    count = x2_unitTblGet(2, &units);
    for (i = 0; i < count; i++) {
        unit = units[i];
        if (unit != 0 && unit->stats->hp == 0) {
            if (x2_calcStatGet(unit, 3, 0x4000) != 0) {
                x2_calcHp(units[i], 1);
                x2_unitLevelAdd(units[i], 3);
                if (x2_calcBoostChk(units[i], 0) != 0) {
                    x2_calcBoost(units[i], 0);
                    x2_unitEffectStart(units[i], 0x140, 7);
                    x2_seVoiceStartTagged(2, 1);
                }
                x2_calcStatReset(units[i], 3, 0x4000);
                x2_calcStatProtectReset(units[i], 3, 0x4000);
            } else if (x2_calcStatGet(units[i], 3, 0x400) != 0) {
                x2_calcHp(units[i], 1);
                x2_calcStatReset(units[i], 3, 0x400);
                x2_calcStatProtectReset(units[i], 3, 0x400);
            }
        }
    }
    return 1;
}

/* The statuses stat1Proc applies at the end of a step (calcStatGet rows 1 to 3). */
#define STAT1_HP_DRAIN 0x2         /* row 1: loses a tenth of maxHp */
#define STAT2_HP_DRAIN 0x2         /* row 2: loses a quarter of maxHp */
#define STAT2_HIT_REPEAT 0x1000    /* row 2: takes the step's plain hit damage again */
#define STAT1_EP_DRAIN 0x100       /* row 1: loses STATUS_EP_DRAIN EP */
#define STAT3_EP_REGEN 0x1000      /* row 3: gains STATUS_EP_REGEN EP */
#define STAT1_CURRENT_DRAIN 0x4000 /* row 1: loses a quarter of currentMax */
#define STAT2_CURRENT_DRAIN 0x4000 /* row 2: loses half of currentMax */
#define STATUS_EP_DRAIN 5
#define STATUS_EP_REGEN 2
/* objDmgNumCreate kinds (as calcHpDmg numbers the hit kinds) and the flag of an amount from a status; the amounts
 * of one step are shown STATUS_AMOUNT_DELAY frames apart. */
#define AMOUNT_HP_LOSS 1
#define AMOUNT_HP_GAIN 2
#define AMOUNT_EP_LOSS 3
#define AMOUNT_EP_GAIN 4
#define AMOUNT_STATUS 0x400
#define STATUS_AMOUNT_DELAY 50

/*
 * Applies the end-of-step statuses of unit: HP from the hit damage (a HIT_KIND_PLAIN hit with STAT2_HIT_REPEAT) and
 * the HP drains, EP from STAT1_EP_DRAIN and STAT3_EP_REGEN, current from the current drains. Each nonzero change is
 * queued as the unit's reaction, applied and shown (objDmgNumCreate). Returns 1 and clears the unit's source when
 * anything changed. commandKind is not used.
 */
int x2_stat1Proc(BattleUnit *unit, int commandKind, int hitDamage, int hitMode) {
    struct HitRecord hit;
    int hp;
    int ep;
    int current;
    int delay;
    int delta;
    int kind;

    hp = 0;
    current = 0;
    delay = 0;
    if ((hitMode & HIT_MODE_KIND_MASK) == HIT_KIND_PLAIN && x2_calcStatGet(unit, STAT_ROW_2, STAT2_HIT_REPEAT)) {
        hp = hitDamage;
    }
    if (x2_calcStatGet(unit, STAT_ROW_1, STAT1_HP_DRAIN)) {
        hp += unit->stats->maxHp / 10;
    }
    if (x2_calcStatGet(unit, STAT_ROW_2, STAT2_HP_DRAIN)) {
        hp += unit->stats->maxHp / 4;
    }
    ep = 0;
    if (x2_calcStatGet(unit, STAT_ROW_1, STAT1_EP_DRAIN)) {
        ep = STATUS_EP_DRAIN;
    }
    if (x2_calcStatGet(unit, STAT_ROW_3, STAT3_EP_REGEN)) {
        ep -= STATUS_EP_REGEN;
    }
    if (x2_calcStatGet(unit, STAT_ROW_1, STAT1_CURRENT_DRAIN)) {
        current = unit->stats->esEnergyMax / 4;
    }
    if (x2_calcStatGet(unit, STAT_ROW_2, STAT2_CURRENT_DRAIN)) {
        current += unit->stats->esEnergyMax / 2;
    }
    /* PORT: Cheats — suppress HP DoT, EP drain, and E.S. current drain on party units while preserving regen. */
    {
        const int unitIdx = x2_unitNoGet(unit);
        const int isParty =
            unitIdx >= 0 ? (unitIdx < 3) : (unit != 0 && unit->stats != 0 && unit->stats->key >= 1 && unit->stats->key < 16);

        if (isParty) {
            if (x2_cheat_no_damage() && hp > 0) {
                hp = 0;
            }
            if (x2_cheat_infinite_ep() && x2_calcStatGet(unit, STAT_ROW_1, STAT1_EP_DRAIN)) {
                ep -= STATUS_EP_DRAIN;
            }
            if (x2_cheat_max_stock() && current > 0) {
                current = 0;
            }
        }
    }
    if (hp != 0) {
        if (hp > 0) {
            hit.reaction = UNIT_CMD_MODE_DISPATCH;
        } else {
            hit.reaction = UNIT_CMD_CLEAR_ACTIVE;
        }
        hit.target = unit;
        hit.damage = hp;
        hit.followResult = 0;
        hit.backAttack = 0;
        x2_scenarioBatExecDst(0, &hit);
        /* The negation is written after the queue call (sched1 hoists it above the call, after the
         * argument setup); written before the call it lands between the two argument moves. */
        delta = -hp;
        x2_calcHp(unit, delta);
        kind = hp > 0 ? AMOUNT_HP_LOSS : AMOUNT_HP_GAIN;
        x2_objDmgNumCreate(unit, hp < 0 ? delta : hp, kind | AMOUNT_STATUS, delay);
        delay += STATUS_AMOUNT_DELAY;
    }
    if (ep != 0) {
        if (ep > 0) {
            hit.reaction = UNIT_CMD_MODE_DISPATCH;
        } else {
            hit.reaction = UNIT_CMD_CLEAR_ACTIVE;
        }
        hit.target = unit;
        hit.damage = ep;
        hit.followResult = 0;
        hit.backAttack = 0;
        x2_scenarioBatExecDst(0, &hit);
        delta = -ep;
        x2_calcEp(unit, delta);
        kind = ep > 0 ? AMOUNT_EP_LOSS : AMOUNT_EP_GAIN;
        x2_objDmgNumCreate(unit, ep < 0 ? delta : ep, kind | AMOUNT_STATUS, delay);
        delay += STATUS_AMOUNT_DELAY;
    }
    if (current != 0) {
        if (current > 0) {
            hit.reaction = UNIT_CMD_MODE_DISPATCH;
        } else {
            hit.reaction = UNIT_CMD_CLEAR_ACTIVE;
        }
        hit.target = unit;
        hit.damage = current;
        hit.followResult = 0;
        hit.backAttack = 0;
        x2_scenarioBatExecDst(0, &hit);
        delta = -current;
        x2_unitCurrentAdd(unit, delta);
        kind = current > 0 ? AMOUNT_EP_LOSS : AMOUNT_EP_GAIN;
        x2_objDmgNumCreate(unit, current < 0 ? delta : current, kind | AMOUNT_STATUS, delay);
    }
    if (hp != 0 || ep != 0 || current != 0) {
        unit->stats->source = 0;
        return 1;
    }
    return 0;
}

/* Row-3 statuses that bring a down unit back when the battle step ends (stat2Proc): with its full
 * maxHp, or with half of it. */
#define STAT3_REVIVE_FULL 0x800
#define STAT3_REVIVE_HALF 0x2000

int x2_stat2Proc(void);

/* Waits (returns 0) while a side-2 unit with a revive status (row 3) still has queued commands; then runs
 * stat2Proc and returns 1. */
int x2_battleStatusQueueWait(void) {
    BattleUnit **units;
    BattleUnit *unit;
    int count;
    int i;

    count = x2_unitTblGet(2, &units);
    for (i = 0; i < count; i++) {
        unit = units[i];
        if (unit != 0) {
            if (x2_calcStatGet(unit, 3, STAT3_REVIVE_FULL) != 0 || x2_calcStatGet(unit, 3, STAT3_REVIVE_HALF) != 0) {
                if (x2_unitQueueIsEmpty(unit) == 0) {
                    return 0;
                }
            }
        }
    }
    x2_stat2Proc();
    return 1;
}

/* Brings back every down side-2 unit with a revive status: clears the status, queues
 * UNIT_CMD_PHASE_2B_WAIT, restores maxHp (or half of it), clears UNIT_FLAG_DOWN and shows the amount
 * (objDmgNumCreate with flags 0x802). Returns 1. */
int x2_stat2Proc(void) {
    Ov01Command command;
    BattleUnit **units;
    BattleUnit *unit;
    int count;
    int i;
    int amount;
    int shown;

    count = x2_unitTblGet(2, &units);
    for (i = 0; i < count; i++) {
        unit = units[i];
        amount = 0;
        if (unit == 0) {
            continue;
        }
        if (unit->flags & UNIT_FLAG_DOWN) {
            if (x2_calcStatGet(unit, 3, STAT3_REVIVE_FULL) != 0) {
                amount = unit->stats->maxHp;
                x2_calcStatReset(unit, 3, STAT3_REVIVE_FULL);
                x2_calcStatProtectReset(unit, 3, STAT3_REVIVE_FULL);
            } else if (x2_calcStatGet(unit, 3, STAT3_REVIVE_HALF) != 0) {
                amount = unit->stats->maxHp / 2;
                x2_calcStatReset(unit, 3, STAT3_REVIVE_HALF);
                x2_calcStatProtectReset(unit, 3, STAT3_REVIVE_HALF);
            }
        }
        if (amount != 0) {
            command.command = UNIT_CMD_PHASE_2B_WAIT;
            x2_unitCmdSet(unit, &command);
            x2_calcHp(unit, amount);
            unit->flags &= ~UNIT_FLAG_DOWN;
            shown = -amount;
            if (amount >= 0) {
                shown = amount;
            }
            x2_objDmgNumCreate(unit, shown, 0x802, 0);
        }
    }
    return 1;
}

extern struct MonsSlot *x2_ov01StreamSlot;

/*
 * ov01StreamOpen (proposed ov01StreamOpen): the kind-14 event handler. It stores the
 * MonsSlot that monsSlotCreate creates (monsSlotCreate, mons_slot.c) in ov01StreamSlot and opens
 * data stream 0x43.
 */
int x2_ov01StreamOpen(void) {
    x2_ov01StreamSlot = x2_monsSlotCreate();
    x2_dataStreamOpen(0x43, 1);
    return 1;
}

/* Once data stream 0x43 (opened by ov01StreamOpen) is found, hands it to the
 * MonsSlot in ov01StreamSlot (monsSlotCopyParams) and returns 1; 0 until then. */
int x2_ov01StreamBind(void) {
    struct DataStreamEntry *stream = x2_dataStreamFind(0x43);

    if (stream == 0) {
        return 0;
    }
    x2_monsSlotCopyParams(x2_ov01StreamSlot, stream);
    return 1;
}

/*
 * The pair technique events place three units: the commanding unit (args unit), its partner (args target) and the
 * unit's partner object. Index 0 is the unit, 1 the partner, 2 the partner object: pairEventPos holds the spots
 * eventPairBegin moves them to, pairSavedPos and pairSavedAngle the positions and facing angles it replaced, which
 * eventPairEnd puts back.
 */
extern DoublewordAlignedVector4 x2_pairEventPos[3];
extern DoublewordAlignedVector4 x2_pairSavedPos[3];
extern float x2_pairSavedAngle[3];

/* The unit key whose slot 0 is resumed for the pair techniques PAIR_SLOT_PAIR_A and PAIR_SLOT_PAIR_B (and paused
 * again at the end). */
#define PAIR_SLOT_UNIT_KEY 3
#define PAIR_SLOT_PAIR_A 10
#define PAIR_SLOT_PAIR_B 16
/* The partner object key that stands at a fixed depth instead of -unitDefArea. */
#define PAIR_FIXED_DEPTH_KEY 0x8C
#define PAIR_FIXED_DEPTH -10.0f

/*
 * EVENT_KIND_PAIR_BEGIN handler. Step 0 takes the pair's required level off both units, binds every unit again,
 * hides the first monster slot, sets the default sef gate for the technique and starts the screen flash (returns
 * 0). Step 1 counts ATTACK_FILL_FRAMES calls and, as the original does, falls through into step 2 on every call.
 * Step 2 moves the partner, the unit and (unless the technique has TEC_TARGET_ALL) the unit's partner object to their
 * pairEventPos spots, saving positions and angles, unbinds them, hides the first monster slot, shows the stream slot
 * and returns 1.
 * The positions are copied with __builtin_memcpy: a struct assignment from an array element moves the vector with
 * ldl/ldr, and its stores keep the partner object's stats load from staying after them.
 */
int x2_eventPairBegin(EventQueueEntry *entry) {
    struct MonsSlot **slots;
    BattleUnit **units;
    BattleUnit *object;
    BattleUnit *other;
    struct XenoActor *actor;
    int tecIndex;
    int pairIndex;
    int count;
    int i;

    tecIndex = entry->data.args.tecIndex;
    pairIndex = entry->data.args.pairIndex;
    switch (x2_eventStepStarted) {
    case 0:
        object = entry->data.args.unit;
        x2_unitLevelAdd(object, -x2_pairLinkGet(pairIndex)->requiredLevel);
        object = entry->data.args.target;
        x2_unitLevelAdd(object, -x2_pairLinkGet(pairIndex)->requiredLevel);
        count = x2_unitTblGet(UNIT_SIDE_ALL, &units);
        for (i = 0; i < count; i++) {
            other = units[i];
            if (other != 0) {
                other->unit->drawFlags &= ~ACTOR_STATE_UNBOUND;
                x2_unitBindSetup(other);
            }
        }
        x2_monsActiveSlotsGet(&slots);
        x2_monsSlotHide(slots[0]);
        x2_sefSetGateDefault(0, x2_tecRecordGet(tecIndex)->effectRecord);
        x2_decoFlagsSetAll();
        x2_screenFlashStart();
        x2_attackFillWait = 0;
        x2_eventStepStarted++;
        break;
    case 1:
        if (x2_attackFillWait >= ATTACK_FILL_FRAMES) {
            x2_eventStepStarted = 2;
        } else {
            x2_attackFillWait++;
        }
        /* fall through */
    case 2:
        object = entry->data.args.target;
        actor = object->unit;
        __builtin_memcpy(&x2_pairSavedPos[1], &actor->position, sizeof(Vector4));
        __builtin_memcpy(&actor->position, &x2_pairEventPos[1], sizeof(Vector4));
        x2_pairSavedAngle[1] = actor->rotation.y;
        actor->rotation.y = ANGLE_HALF_TURN;
        x2_unitUnbind(object);
        if (object->stats->key == PAIR_SLOT_UNIT_KEY &&
            (pairIndex == PAIR_SLOT_PAIR_A || pairIndex == PAIR_SLOT_PAIR_B)) {
            x2_unitSlotResume(object, 0);
        }
        object = entry->data.args.unit;
        actor = object->unit;
        __builtin_memcpy(&x2_pairSavedPos[0], &actor->position, sizeof(Vector4));
        __builtin_memcpy(&actor->position, &x2_pairEventPos[0], sizeof(Vector4));
        x2_pairSavedAngle[0] = actor->rotation.y;
        actor->rotation.y = ANGLE_HALF_TURN;
        x2_unitUnbind(object);
        if (object->stats->key == PAIR_SLOT_UNIT_KEY &&
            (pairIndex == PAIR_SLOT_PAIR_A || pairIndex == PAIR_SLOT_PAIR_B)) {
            x2_unitSlotResume(object, 0);
        }
        if (!(x2_tecRecordGet(tecIndex)->flags & TEC_TARGET_ALL)) {
            object = (BattleUnit *)object->commandTarget;
            actor = object->unit;
            __builtin_memcpy(&x2_pairSavedPos[2], &actor->position, sizeof(Vector4));
            __builtin_memcpy(&actor->position, &x2_pairEventPos[2], sizeof(Vector4));
            if (object->stats->key == PAIR_FIXED_DEPTH_KEY) {
                actor->position.z = PAIR_FIXED_DEPTH;
            } else {
                actor->position.z = -x2_unitDefArea(object);
            }
            x2_pairSavedAngle[2] = actor->rotation.y;
            actor->rotation.y = 0.0f;
            x2_unitUnbind(object);
        }
        x2_monsActiveSlotsGet(&slots);
        x2_monsSlotHide(slots[0]);
        x2_monsSlotShow(x2_ov01StreamSlot);
        return 1;
    }
    return 0;
}

/* unitScriptEventSend kind of the pair end, with the commanding unit. */
#define PAIR_END_SCRIPT_EVENT 12

/*
 * EVENT_KIND_PAIR_END handler. Step 0 binds the partner and the unit again (pausing slot 0 of the PAIR_SLOT_UNIT_KEY
 * unit for the pair techniques PAIR_SLOT_PAIR_A and PAIR_SLOT_PAIR_B) and the unit's partner object unless the
 * technique has TEC_TARGET_ALL, hides the stream slot and starts the screen flash (returns 0). Step 1 counts
 * ATTACK_FILL_FRAMES calls and falls through into step 2 on every call, as in eventPairBegin. Step 2 puts the saved
 * positions and angles back, unbinds every unit, releases the stream slot, shows the first monster slot, refreshes
 * the partner's value, clears the second stock boost, sets the default sef gate, clears the deco flags, sends the
 * pair end script event for the unit and returns 1.
 */
int x2_eventPairEnd(EventQueueEntry *entry) {
    UnitScriptEvent event;
    BattleUnit **units;
    struct MonsSlot **slots;
    BattleUnit *object;
    BattleUnit *other;
    struct XenoActor *actor;
    int tecIndex;
    int pairIndex;
    int count;
    int i;

    tecIndex = entry->data.args.tecIndex;
    pairIndex = entry->data.args.pairIndex;
    switch (x2_eventStepStarted) {
    case 0:
        object = entry->data.args.target;
        x2_unitBindSetup(object);
        if (object->stats->key == PAIR_SLOT_UNIT_KEY &&
            (pairIndex == PAIR_SLOT_PAIR_A || pairIndex == PAIR_SLOT_PAIR_B)) {
            x2_unitSlotPause(object, 0);
        }
        object = entry->data.args.unit;
        x2_unitBindSetup(object);
        if (object->stats->key == PAIR_SLOT_UNIT_KEY &&
            (pairIndex == PAIR_SLOT_PAIR_A || pairIndex == PAIR_SLOT_PAIR_B)) {
            x2_unitSlotPause(object, 0);
        }
        if (!(x2_tecRecordGet(tecIndex)->flags & TEC_TARGET_ALL)) {
            x2_unitBindSetup((BattleUnit *)object->commandTarget);
        }
        x2_monsSlotHide(x2_ov01StreamSlot);
        x2_screenFlashStart();
        x2_attackFillWait = 0;
        x2_eventStepStarted++;
        break;
    case 1:
        if (x2_attackFillWait >= ATTACK_FILL_FRAMES) {
            x2_eventStepStarted = 2;
        } else {
            x2_attackFillWait++;
        }
        /* fall through */
    case 2:
        object = entry->data.args.target;
        actor = object->unit;
        __builtin_memcpy(&actor->position, &x2_pairSavedPos[1], sizeof(Vector4));
        actor->rotation.y = x2_pairSavedAngle[1];
        object = entry->data.args.unit;
        actor = object->unit;
        __builtin_memcpy(&actor->position, &x2_pairSavedPos[0], sizeof(Vector4));
        actor->rotation.y = x2_pairSavedAngle[0];
        if (!(x2_tecRecordGet(tecIndex)->flags & TEC_TARGET_ALL)) {
            object = (BattleUnit *)object->commandTarget;
            actor = object->unit;
            __builtin_memcpy(&actor->position, &x2_pairSavedPos[2], sizeof(Vector4));
            actor->rotation.y = x2_pairSavedAngle[2];
        }
        count = x2_unitTblGet(UNIT_SIDE_ALL, &units);
        for (i = 0; i < count; i++) {
            other = units[i];
            if (other != 0) {
                other->unit->drawFlags |= ACTOR_STATE_UNBOUND;
                x2_unitUnbind(other);
            }
        }
        x2_monsSlotRelease(x2_ov01StreamSlot);
        x2_monsActiveSlotsGet(&slots);
        x2_monsSlotShow(slots[0]);
        x2_calcTurnEnd(entry->data.args.target);
        x2_actStockClearBoost1();
        x2_sefSetGateDefault(1, x2_tecRecordGet(tecIndex)->effectRecord);
        x2_decoFlagsClearAll();
        event.unit = entry->data.args.unit;
        x2_unitScriptEventSend(PAIR_END_SCRIPT_EVENT, &event);
        return 1;
    }
    return 0;
}

/* Data of this TU, in address order. */
extern const char x2_kosmosRightArmPartName[];
extern const char x2_jinScabbardHiltPartName[];

const char *x2_ov01UnitSlotPart = x2_kosmosRightArmPartName;
const char *x2_ov01Slot1Part = x2_jinScabbardHiltPartName;
int x2_itemPickFallbackItems[3] = {1, 5, 11};
int x2_itemPickCommonItems[2] = {12, 13};
int x2_itemPickUncommonItems[3] = {21, 2, 6};
int x2_itemPickRareItems[4] = {8, 15, 25, 26};
ItemPickGroup x2_itemPickGroups[ITEM_PICK_GROUPS] = {
    {3, 4, x2_itemPickRareItems},
    {12, 3, x2_itemPickUncommonItems},
    {50, 2, x2_itemPickCommonItems},
    {100, 3, x2_itemPickFallbackItems},
};
DoublewordAlignedVector4 x2_pairEventPos[3] = {
    {0.0f, 0.0f, 0.0f, 1.0f},
    {0.0f, 0.0f, 0.0f, 1.0f},
    {0.0f, 0.0f, 0.0f, 1.0f},
};
int (*x2_eventQueueHandlers[EVENT_HANDLER_SLOTS])() = {
    x2_eventNoneRun,
    x2_eventUnitCommand,
    x2_eventWaitUnitQueue,
    x2_eventAttackRun,
    x2_eventAttackActionSkip,
    x2_eventAttackHitSkip,
    x2_actionResourcesLoad,
    x2_ov01LoadsIdle,
    x2_unitAttachRequest,
    x2_unitSpawnFromRequest,
    x2_unitBindRequest,
    x2_battleExecDead,
    x2_battleResolveStatus,
    x2_battleStatusQueueWait,
    x2_ov01StreamOpen,
    x2_ov01StreamBind,
    x2_eventPairBegin,
    x2_eventPairEnd,
    x2_eventCombinedEtherBegin,
    x2_eventActStockBoostClear,
    x2_eventWaitCountdown,
};
DoublewordAlignedVector4 x2_pairSavedPos[3] = {0};
float x2_pairSavedAngle[3] = {0};

CmdListEntry x2_cmdList[CMD_LIST_COUNT];
struct FifoRing x2_cmdFifo;
EventQueueEntry x2_eventQueueTable[EVENT_QUEUE_COUNT];
int x2_eventQueueCount;
int x2_eventQueueCursor;
int x2_eventRetryCount;
int x2_eventStepStarted;
int x2_attackFillWait;
int x2_attackStartedState;
BattleUnit *x2_ov01LastUnit;
struct MonsSlot *x2_ov01StreamSlot;
struct DataEntry *x2_ov01ModelEntry;
int x2_attackLastActions;
int x2_attackLastHits;
int x2_attackStep;
char x2_itemPickText[128];
