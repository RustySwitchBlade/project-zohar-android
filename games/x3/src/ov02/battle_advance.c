/*
 * Battle advance: the turn loop of the battle. It picks the next unit, runs the unit's command
 * menu, queues the commands and the turn result motions.
 * Original TU 0: 0x00a80000..0x00a81558 (33 functions)
 */
#include "common.h"
#include "ov02/unit_tbl.h"
#include "main/xgl_pad.h"
#include "ov02/battle_data_records.h"
#include "ov02/unit_cmd.h"
#include "ov02/battle_counters.h"
#include "ov02/battle_think.h"
#include "ov02/actionSession.h"
#include "ov02/unit_target_submit.h"
#include "ov02/battle_turn_order.h"
#include "ov02/scene_layout_text.h"
#include "ov02/battle_menu.h"
#include "ov02/battle_unit_panel.h"
#include "ov02/cursor_memory.h"
#include "ov02/battle_sef.h"
#include "ov02/target_queue.h"
#include "ov02/data_vpad.h"
#include "ov02/combat_session_place.h"
#include "ov02/calc_hit.h"
#include "ov02/battle_advance.h"
#include "x3_battle_tools.h"
#include "ov02/robo.h"
#include "main/battle_shared.h"
#include "ov02/battle_stat_flags.h"
#include "ov02/battle_sound_slots.h"
#include "ov02/command_usable.h"

/* gAdvanceBlock.advanceStatus values, set by advanceCheckResult: the enemies are all down (victory), the party is all
 * down (defeat), the party escaped (releaseSide 1), the enemies fled (releaseSide 2). */
#define ADVANCE_STATUS_VICTORY 1
#define ADVANCE_STATUS_DEFEAT 2
#define ADVANCE_STATUS_ESCAPED 3
#define ADVANCE_STATUS_ENEMIES_FLED 4

/* The menu timer (gAdvanceMenuTimer): held up or down sets it to ADVANCE_MENU_TIMER_HOLD, and the primary
 * target is applied when it reaches ADVANCE_MENU_TIMEOUT. */
#define ADVANCE_MENU_TIMEOUT 0x12C
#define ADVANCE_MENU_TIMER_HOLD 0x12D

/* Sound effects of the advance menus: CIRCLE confirms (2), an empty choice is refused (3),
 * CROSS cancels (6). */
#define SE_VOICE_CONFIRM 2
#define SE_VOICE_REFUSE 3
#define SE_VOICE_CANCEL 6

static AdvanceBlock gAdvanceBlock;

/* Clears the advance block and makes it pending at step 1. */
void x3_advanceInit(void) {
    memset(&gAdvanceBlock, 0, sizeof(gAdvanceBlock));
    gAdvanceBlock.pending = 1;
    gAdvanceBlock.x3_memoryCodeEventScreenDraw = 0;
}

AdvanceBlock *x3_advanceBlockGet(void) {
    return &gAdvanceBlock;
}

/* Runs one frame of the advance: the boost input, the pending step and the state machine.
 * Returns whether the battle is finished. */
s32 x3_advanceUpdate(void) {
    x3_advanceBoostInput();
    if (gAdvanceBlock.pending != 0) {
        x3_advanceStepPending();
    }
    if (gAdvanceBlock.x3_memoryCodeEventScreenDraw != 0) {
        x3_contextAdvanceState();
    }
    return x3_advanceIsFinished();
}

/* Runs the pending step: 1 picks the next unit and falls through to 2, which waits until the
 * target is ready and then falls through to 3, which runs the current entry. */
void x3_advanceStepPending(void) {
    switch (gAdvanceBlock.pending) {
    case 1:
        x3_advanceNextUnit();
        /* fallthrough */
    case 2:
        if (x3_advanceTargetReady() == 0) {
            return;
        }
    case 3: x3_advanceRunCurrentEntry(0);
    }
}

/* Picks the next unit of the turn order. A finished round faces the units front, clears the
 * counters and resets the vpad. Then the unit becomes the target and script event 4 is sent. */
void x3_advanceNextUnit(void) {
    ScriptEvent event;
    s32 turnOrderCount;
    BattleUnit *battleUnit;

    if (x3_battleTurnOrderIsDone() != 0) {
        x3_battleUnitsFaceFront();
        gAdvanceBlock.roundCount = gAdvanceBlock.roundCount + 1;
        x3_battleTurnOrderNewRound();
        x3_dataVPadReset();
    }
    battleUnit = x3_battleTurnOrderNext(&turnOrderCount);
    gAdvanceBlock.pending = 2;
    gAdvanceBlock.target = battleUnit;
    /* PORT: the battle report counts the turn. */
    x3_battle_tools_turn(battleUnit, gAdvanceBlock.roundCount);
    if (turnOrderCount > 0) {
        x3_vpadApplyCountLimit(battleUnit, turnOrderCount);
    }
    x3_vpadTurnOrderPanelUpdate(turnOrderCount);
    x3_battleEntryClearFlag2000(gAdvanceBlock.target);
    x3_battleTextSceneEnd();
    event.unit = gAdvanceBlock.target;
    x3_unitScriptEventSend(4, &event);
}

/* Returns 1 and moves to pending 3 once the target has no queued commands left or is broken. */
s32 x3_advanceTargetReady(void) {
    if (x3_unitCommandQueueDone(gAdvanceBlock.target) != 0 || x3_unitIsBroken(gAdvanceBlock.target) != 0) {
        gAdvanceBlock.step = 0;
        gAdvanceBlock.pending = 3;
        gAdvanceBlock.scriptWaitStep = 0;
        x3_vpadClearPending();
        return 1;
    }
    return 0;
}

/* Runs the current target: a broken unit gets its end command, a unit with targetingFlags bit 4
 * waits for its script, any other unit runs its command menu. */
void x3_advanceRunCurrentEntry(s32 advanceArg) {
    BattleUnit *currentAdvanceEntry;

    currentAdvanceEntry = gAdvanceBlock.target;
    if (x3_unitIsBroken(currentAdvanceEntry) != 0) {
        x3_contextQueueEnd(currentAdvanceEntry);
        return;
    }
    if (currentAdvanceEntry->targetingFlags & 4) {
        if (x3_advanceScriptWait(currentAdvanceEntry) != 0) {
            x3_advanceEntryEnd(currentAdvanceEntry);
        }
    } else if (!(x3_dataVPadReadButtons(0) & (PAD_R2 | PAD_R1)) && (x3_advanceMenuUpdate(currentAdvanceEntry) != 0)) {
        x3_advanceEntryEnd(currentAdvanceEntry);
    }
}

/* Queues the end command (kind 9) for a unit and ends its entry. */
void x3_contextQueueEnd(BattleUnit *battleUnit) {
    BattleCommand endCommand;

    endCommand.kind = 9;
    x3_actionCommandQueueAdd(battleUnit, &endCommand);
    x3_advanceEntryEnd(battleUnit);
}

/* Ends the entry of a unit: it is kept in unk_28 and unk_34, its flag bit 0x10 is cleared, the
 * advance state becomes 1 and the target is cleared. */
void x3_advanceEntryEnd(BattleUnit *battleUnit) {
    gAdvanceBlock.lastEndedUnit = battleUnit;
    gAdvanceBlock.turnEndUnit = battleUnit;
    battleUnit->targetingFlags &= ~0x10;
    gAdvanceBlock.x3_memoryCodeEventScreenDraw = 1;
    gAdvanceBlock.pending = 0;
    gAdvanceBlock.target = 0;
    x3_cursorMemoryClearWhenDisabled(battleUnit);
}

/* Sends script event 1 once, then waits for the script result. Returns 1 when the wait is over. */
s32 x3_advanceScriptWait(BattleUnit *battleUnit) {
    ScriptEvent event;

    switch (gAdvanceBlock.scriptWaitStep) {
    case 0:
        x3_sbLastResultClear();
        event.unit = battleUnit;
        x3_unitScriptEventSend(1, &event);
        gAdvanceBlock.scriptWaitStep = 1;
    case 1:
        if (x3_sbLastResultGet() != 0) {
            gAdvanceBlock.scriptWaitStep = 2;
        }
        return 0;
    case 2: return 1;
    }
    return 0;
}

void x3_battleCameraResetFacing(void);

void x3_advanceFillCommand(BattleUnit *battleUnit, BattleCommand *command, BattleUnit *target);

/*
 * The command menu of a unit: the state machine on gAdvanceBlock.step reads the pad, builds the
 * menu and picks an entry (SE on each choice). A chosen entry kind queues its command. Returns 1
 * when the command is the end command (kind 9).
 */
s32 x3_advanceMenuUpdate(BattleUnit *battleUnit) {
    BattleCommand command;
    s32 buttons;
    s32 menuValue;
    CombatCommand *selectedEntry;
    s16 *keyCursor;

    buttons = x3_dataVPadReadButtons(1);
    switch (gAdvanceBlock.step) {
    case 0:
        x3_advanceReset(battleUnit);
        gAdvanceBlock.entry = 0;
        gAdvanceBlock.step = 1;
    case 1: x3_advanceMainMenuUpdate(battleUnit); break;
    case 2: x3_advanceEntryKindSet9(battleUnit); break;
    case 3:
        gAdvanceBlock.entryIndex = 0;
        if (battleUnit->stats->lookupKey < BATTLE_UNIT_COUNT) {
            keyCursor = x3_unitCommandListGet(battleUnit->stats->lookupKey);
            keyCursor += gAdvanceBlock.entryIndex;
            selectedEntry = x3_battleCommandEntryGet(*keyCursor);
            gAdvanceBlock.entry = selectedEntry;
            x3_targetQueueBuild(gAdvanceBlock.target, selectedEntry);
            gAdvanceBlock.step = 5;
        } else {
            x3_buildSmallSlotTable(battleUnit);
            gAdvanceBlock.step = 4;
        }
        break;
    case 4:
        menuValue = x3_activeSlotGetNumber(battleUnit);
        if (buttons & PAD_CIRCLE) {
            if (menuValue != 0) {
                gAdvanceBlock.entryIndex = menuValue - 1;
                keyCursor = x3_unitCommandListGet(battleUnit->stats->lookupKey);
                keyCursor += gAdvanceBlock.entryIndex;
                selectedEntry = x3_battleCommandEntryGet(*keyCursor);
                gAdvanceBlock.entry = selectedEntry;
                x3_targetQueueBuild(gAdvanceBlock.target, selectedEntry);
                x3_seVoiceStartDefaultCall(SE_VOICE_CONFIRM);
                x3_vpadSmallMenuClose();
                gAdvanceBlock.step = 5;
            }
        } else if (buttons & PAD_CROSS) {
            x3_seVoiceStartDefaultCall(SE_VOICE_CANCEL);
            x3_vpadSmallMenuClose();
            gAdvanceBlock.step = 0;
        }
        break;
    case 5:
        x3_targetQueueShow(battleUnit);
        gAdvanceBlock.pickedTarget = x3_targetQueueCursorTarget(battleUnit);
        if (buttons & PAD_CIRCLE) {
            x3_advanceEntryKindSet1(battleUnit);
            x3_seVoiceStartDefaultCall(SE_VOICE_CONFIRM);
            x3_sceneDisableBlockFlags();
            gAdvanceBlock.step = 2;
        } else if (buttons & PAD_CROSS) {
            x3_seVoiceStartDefaultCall(SE_VOICE_CANCEL);
            x3_sceneDisableBlockFlags();
            gAdvanceBlock.step = 0;
        }
        break;
    case 6:
        x3_vpadArtsMenuBuild(battleUnit);
        x3_unitCamShotTargetPrimary(battleUnit);
        gAdvanceBlock.step = 7;
    case 7:
        menuValue = x3_vpadArtsMenuSelect(battleUnit);
        if (buttons & PAD_CIRCLE) {
            if (menuValue != 0) {
                gAdvanceBlock.entryIndex = menuValue;
                selectedEntry = x3_battleArtsEntryGet(menuValue);
                gAdvanceBlock.entry = selectedEntry;
                x3_targetQueueBuild(battleUnit, selectedEntry);
                x3_seVoiceStartDefaultCall(SE_VOICE_CONFIRM);
                x3_vpadArtsMenuClose();
                x3_battleTextSceneEnd();
                gAdvanceBlock.step = 8;
            } else {
                x3_seVoiceStartDefaultCall(SE_VOICE_REFUSE);
            }
        } else if (buttons & PAD_CROSS) {
            x3_seVoiceStartDefaultCall(SE_VOICE_CANCEL);
            x3_vpadArtsMenuClose();
            x3_battleTextSceneEnd();
            gAdvanceBlock.step = 0;
        }
        break;
    case 8:
        x3_targetQueueShow(battleUnit);
        gAdvanceBlock.pickedTarget = x3_targetQueueCursorTarget(battleUnit);
        if (buttons & PAD_CIRCLE) {
            x3_advanceEntryKindSet2(battleUnit);
            x3_seVoiceStartDefaultCall(SE_VOICE_CONFIRM);
            x3_sceneDisableBlockFlags();
            gAdvanceBlock.step = 2;
        } else if (buttons & PAD_CROSS) {
            x3_seVoiceStartDefaultCall(SE_VOICE_CANCEL);
            x3_sceneDisableBlockFlags();
            gAdvanceBlock.step = 6;
        }
        break;
    case 9:
        x3_vpadEtherMenuBuild(battleUnit);
        x3_unitCamShotTargetPrimary(battleUnit);
        gAdvanceBlock.step = 0xA;
    case 10:
        menuValue = x3_vpadEtherMenuSelect(battleUnit);
        if (buttons & PAD_CIRCLE) {
            if (menuValue != 0) {
                gAdvanceBlock.entryIndex = menuValue;
                selectedEntry = x3_battleEtherEntryGet(menuValue);
                gAdvanceBlock.entry = selectedEntry;
                x3_targetQueueBuild(battleUnit, selectedEntry);
                x3_seVoiceStartDefaultCall(SE_VOICE_CONFIRM);
                x3_vpadEtherMenuClose();
                x3_battleTextSceneEnd();
                if (gAdvanceBlock.entry->flags & 1) {
                    x3_battleCameraResetFacing();
                }
                gAdvanceBlock.step = 0xB;
            } else {
                x3_seVoiceStartDefaultCall(SE_VOICE_REFUSE);
            }
        } else if (buttons & PAD_CROSS) {
            x3_seVoiceStartDefaultCall(SE_VOICE_CANCEL);
            x3_vpadEtherMenuClose();
            x3_battleTextSceneEnd();
            gAdvanceBlock.step = 0;
        }
        break;
    case 11:
        x3_targetQueueShow(battleUnit);
        gAdvanceBlock.pickedTarget = x3_targetQueueCursorTarget(battleUnit);
        if (buttons & PAD_CIRCLE) {
            x3_advanceEntryKindSet3(battleUnit);
            x3_seVoiceStartDefaultCall(SE_VOICE_CONFIRM);
            x3_sceneDisableBlockFlags();
            gAdvanceBlock.step = 2;
        } else if (buttons & PAD_CROSS) {
            x3_seVoiceStartDefaultCall(SE_VOICE_CANCEL);
            x3_sceneDisableBlockFlags();
            gAdvanceBlock.step = 9;
        }
        break;
    case 12:
        x3_vpadBattleItemMenuBuild(battleUnit);
        x3_unitCamShotTargetPrimary(battleUnit);
        gAdvanceBlock.step = 0xD;
    case 13:
        menuValue = x3_vpadBattleItemMenuSelect(battleUnit);
        if (buttons & PAD_CIRCLE) {
            if (menuValue != 0) {
                gAdvanceBlock.entryIndex = menuValue;
                selectedEntry = x3_battleItemRecordGet(menuValue);
                gAdvanceBlock.entry = selectedEntry;
                x3_targetQueueBuild(battleUnit, selectedEntry);
                x3_seVoiceStartDefaultCall(SE_VOICE_CONFIRM);
                x3_vpadBattleItemMenuClose();
                x3_battleTextSceneEnd();
                if (gAdvanceBlock.entry->flags & 1) {
                    x3_battleCameraResetFacing();
                }
                gAdvanceBlock.step = 0xE;
            } else {
                x3_seVoiceStartDefaultCall(SE_VOICE_REFUSE);
            }
        } else if (buttons & PAD_CROSS) {
            x3_seVoiceStartDefaultCall(SE_VOICE_CANCEL);
            x3_vpadBattleItemMenuClose();
            x3_battleTextSceneEnd();
            gAdvanceBlock.step = 0;
        }
        break;
    case 14:
        x3_targetQueueShow(battleUnit);
        gAdvanceBlock.pickedTarget = x3_targetQueueCursorTarget(battleUnit);
        if (buttons & PAD_CIRCLE) {
            x3_advanceEntryKindSet5(battleUnit);
            x3_seVoiceStartDefaultCall(SE_VOICE_CONFIRM);
            x3_sceneDisableBlockFlags();
            gAdvanceBlock.step = 2;
        } else if (buttons & PAD_CROSS) {
            x3_seVoiceStartDefaultCall(SE_VOICE_CANCEL);
            x3_sceneDisableBlockFlags();
            gAdvanceBlock.step = 0xC;
        }
        break;
    case 15:
        x3_vpadActionMenuBuild(battleUnit);
        x3_unitCamShotTargetPrimary(battleUnit);
        gAdvanceBlock.step = 0x10;
    case 16:
        menuValue = x3_vpadActionMenuSelect(battleUnit);
        if (buttons & PAD_CIRCLE) {
            if (menuValue != 0) {
                gAdvanceBlock.entryIndex = menuValue;
                selectedEntry = x3_battleSpecialEntryGet(menuValue);
                gAdvanceBlock.entry = selectedEntry;
                x3_targetQueueBuild(battleUnit, selectedEntry);
                x3_seVoiceStartDefaultCall(SE_VOICE_CONFIRM);
                x3_vpadActionMenuClose();
                x3_battleTextSceneEnd();
                gAdvanceBlock.step = 0x11;
            } else {
                x3_seVoiceStartDefaultCall(SE_VOICE_REFUSE);
            }
        } else if (buttons & PAD_CROSS) {
            x3_seVoiceStartDefaultCall(SE_VOICE_CANCEL);
            x3_vpadActionMenuClose();
            x3_battleTextSceneEnd();
            gAdvanceBlock.step = 0;
        }
        break;
    case 17:
        x3_targetQueueShow(battleUnit);
        gAdvanceBlock.pickedTarget = x3_targetQueueCursorTarget(battleUnit);
        if (buttons & PAD_CIRCLE) {
            if (x3_unitSpecialAttackUsable(battleUnit, gAdvanceBlock.entryIndex) != 0) {
                x3_advanceEntryKindSet4(battleUnit);
                x3_seVoiceStartDefaultCall(SE_VOICE_CONFIRM);
                x3_sceneDisableBlockFlags();
                gAdvanceBlock.step = 2;
            } else {
                x3_seVoiceStartDefaultCall(SE_VOICE_REFUSE);
                x3_sceneDisableBlockFlags();
                gAdvanceBlock.step = 0xF;
            }
        } else if (buttons & PAD_CROSS) {
            x3_seVoiceStartDefaultCall(SE_VOICE_CANCEL);
            x3_sceneDisableBlockFlags();
            gAdvanceBlock.step = 0xF;
        }
        break;
    case 18:
        x3_advanceEntryKindSet6(battleUnit);
        x3_unitCamShotTargetTertiary(battleUnit);
        gAdvanceBlock.step = 2;
        break;
    case 19:
        x3_vpadReservePanelsUpdate(battleUnit);
        x3_unitCamShotTargetPrimary(battleUnit);
        gAdvanceBlock.step = 0x14;
    case 20:
        menuValue = x3_activeSlotGetValue(battleUnit);
        if (buttons & PAD_CIRCLE) {
            if (menuValue != 0) {
                x3_advanceEntryKindSet7(battleUnit);
                x3_cursorMemoryClearWhenEnabled(battleUnit);
                x3_seVoiceStartDefaultCall(SE_VOICE_CONFIRM);
                x3_vpadReserveMenuClose();
                x3_battleTextSceneEnd();
                gAdvanceBlock.entryIndex = menuValue;
                gAdvanceBlock.step = 2;
            } else {
                x3_seVoiceStartDefaultCall(SE_VOICE_REFUSE);
            }
        } else if (buttons & PAD_CROSS) {
            x3_seVoiceStartDefaultCall(SE_VOICE_CANCEL);
            x3_vpadReserveMenuClose();
            x3_battleTextSceneEnd();
            gAdvanceBlock.step = 0;
        }
        break;
    case 21:
        x3_advanceEntryKindSet8(battleUnit);
        gAdvanceBlock.step = 2;
        break;
    }

    if (gAdvanceBlock.entryKind != 0 && gAdvanceBlock.entryKind != 0xA) {
        x3_advanceFillCommand(battleUnit, &command, gAdvanceBlock.pickedTarget);
        x3_actionCommandQueueAdd(battleUnit, &command);
        if (gAdvanceBlock.entryKind == 9) {
            return 1;
        }
    }
    return 0;
}

/*
 * While R1 or R2 is held, gives the Boost to the party unit picked by the pad: SQUARE picks
 * slot 0, TRIANGLE slot 1 and CIRCLE slot 2; without one of them nothing is applied. Returns 1 while
 * R1 or R2 is held.
 */
s32 x3_advanceBoostInput(void) {
    BattleUnit **units;
    s32 pressed;
    s32 pickedSlot;

    if (x3_dataVPadReadButtons(0) & (PAD_R2 | PAD_R1)) {
        x3_vpadActionEnable();
        pickedSlot = 0;
        pressed = x3_dataVPadReadButtons(1);
        if (!(pressed & PAD_SQUARE)) {
            pickedSlot = 1;
            if (!(pressed & PAD_TRIANGLE)) {
                pickedSlot = (pressed & PAD_CIRCLE) ? 2 : -1;
            }
        }
        if (pickedSlot != -1) {
            x3_unitTblGet(0, &units);
            if (units[pickedSlot] != 0 && x3_calcBoostChk(units[pickedSlot], 1) != 0) {
                x3_unitBoostApply(units[pickedSlot], 1);
                x3_counterBlockIncrementBoost();
                x3_vpadActionDisable();
            } else {
                x3_seVoiceStartDefaultCall(SE_VOICE_REFUSE);
            }
        }
        return 1;
    }
    x3_vpadActionDisable();
    return 0;
}

/*
 * Gives the Boost to boostedUnit: stores it in the Boost grid column boostColumn (1 costs one stock), binds the vpad
 * lane with the flag for a lookup key at or above BATTLE_UNIT_COUNT, spawns effect 0x12 and plays SE 0x20.
 */
void x3_unitBoostApply(BattleUnit *boostedUnit, s32 boostColumn) {
    s32 lookupKey;
    int isBelowUnitCount;
    s32 isAtOrAboveUnitCount;
    lookupKey = boostedUnit->stats->lookupKey;
    isBelowUnitCount = lookupKey < BATTLE_UNIT_COUNT;
    isAtOrAboveUnitCount = isBelowUnitCount == 0;
    x3_boostGridStore(boostedUnit, boostColumn);
    x3_vpadBindLookupKey(boostedUnit, isAtOrAboveUnitCount, boostColumn);
    x3_unitSpawnSef(boostedUnit, ROBO_EFFECT_CATEGORY, 0x12);
    x3_seVoiceStartDefaultCall(0x20);
}

/* Frames the main menu has been open; reset by advanceReset. */
static s32 gAdvanceMenuTimer;

/* Enables the vpad for the unit, clears the entry kind and the menu timer. */
void x3_advanceReset(BattleUnit *battleUnit) {
    x3_battleUnitVPadEnable(battleUnit);
    gAdvanceBlock.entryKind = 0;
    gAdvanceMenuTimer = 0;
}

void x3_cellMarkerSetActor(struct XenoActor *actor);

/* One row of the table that maps a panel line id to the first menu step of its command. */
typedef struct AdvancePhaseEntry {
    s32 panelLine;
    s32 menuStep;
} AdvancePhaseEntry;

extern AdvancePhaseEntry x3_gPanelLineMenuSteps[];

/*
 * The main menu of the advance: holding up or down sets the menu timer, the primary target is
 * applied at ADVANCE_MENU_TIMEOUT, CIRCLE picks the step of the panel line (the slot value) from gPanelLineMenuSteps
 * (the table ends with a zero line) and CROSS clears the pending state. The timer then counts up.
 */
void x3_advanceMainMenuUpdate(BattleUnit *battleUnit) {
    s32 pressed;
    s32 held;
    s32 panelLine;
    s32 i;

    pressed = x3_dataVPadReadButtons(1);
    held = x3_dataVPadReadButtons(2);
    panelLine = x3_vpadSlotValueGet(battleUnit);
    if (held & (PAD_UP | PAD_DOWN)) {
        gAdvanceMenuTimer = ADVANCE_MENU_TIMER_HOLD;
    }
    if (gAdvanceMenuTimer == ADVANCE_MENU_TIMEOUT) {
        x3_unitCamShotTargetPrimary(battleUnit);
        x3_cellMarkerSetActor(0);
    }
    if (pressed & PAD_CIRCLE) {
        if (panelLine != 0) {
            x3_seVoiceStartDefaultCall(SE_VOICE_CONFIRM);
            x3_vpadDisableChannels();
            gAdvanceBlock.step = 2;
            for (i = 0; x3_gPanelLineMenuSteps[i].panelLine != 0; i++) {
                if (panelLine == x3_gPanelLineMenuSteps[i].panelLine) {
                    gAdvanceBlock.step = x3_gPanelLineMenuSteps[i].menuStep;
                    break;
                }
            }
            if (gAdvanceMenuTimer >= ADVANCE_MENU_TIMEOUT) {
                if (panelLine == 1 || panelLine == 8 || panelLine == 9) {
                    x3_battleTextSceneEnd();
                }
            }
        } else {
            x3_seVoiceStartDefaultCall(SE_VOICE_REFUSE);
        }
    } else if (pressed & PAD_CROSS) {
        x3_vpadClearPending();
    }
    gAdvanceMenuTimer++;
}

/* Sets the entry kind of the advance to N (the command kind the menu chose). */
void x3_advanceEntryKindSet9(BattleUnit *battleUnit) {
    gAdvanceBlock.entryKind = 9;
}

void x3_advanceEntryKindSet1(BattleUnit *battleUnit) {
    gAdvanceBlock.entryKind = 1;
}

void x3_advanceEntryKindSet2(BattleUnit *battleUnit) {
    gAdvanceBlock.entryKind = 2;
}

void x3_advanceEntryKindSet3(BattleUnit *battleUnit) {
    gAdvanceBlock.entryKind = 3;
}

void x3_advanceEntryKindSet5(BattleUnit *battleUnit) {
    gAdvanceBlock.entryKind = 5;
}

void x3_advanceEntryKindSet4(BattleUnit *battleUnit) {
    gAdvanceBlock.entryKind = 4;
}

void x3_advanceEntryKindSet6(BattleUnit *battleUnit) {
    gAdvanceBlock.entryKind = 6;
}

void x3_advanceEntryKindSet7(BattleUnit *battleUnit) {
    gAdvanceBlock.entryKind = 7;
}

void x3_advanceEntryKindSet8(BattleUnit *battleUnit) {
    gAdvanceBlock.entryKind = 8;
}

/*
 * Fills the command from the entry kind and the picked index. Entry kinds 1 to 5 look up their menu
 * entry by the picked index; kinds 6 to 9 only set the command kind.
 */
void x3_advanceFillCommand(BattleUnit *battleUnit, BattleCommand *command, BattleUnit *target) {
    s16 *keyCursor;

    command->argument = gAdvanceBlock.entryIndex;
    command->target = target;
    switch (gAdvanceBlock.entryKind) {
    case 1:
        command->kind = 1;
        keyCursor = x3_unitCommandListGet(battleUnit->stats->lookupKey) + gAdvanceBlock.entryIndex;
        command->command = x3_battleCommandEntryGet(*keyCursor);
        break;
    case 2:
        command->kind = 2;
        command->command = x3_battleArtsEntryGet(gAdvanceBlock.entryIndex);
        break;
    case 3:
        command->kind = 3;
        command->command = x3_battleEtherEntryGet(gAdvanceBlock.entryIndex);
        break;
    case 5:
        command->kind = 4;
        command->command = x3_battleItemRecordGet(gAdvanceBlock.entryIndex);
        break;
    case 4:
        command->kind = 5;
        command->command = x3_battleSpecialEntryGet(gAdvanceBlock.entryIndex);
        break;
    case 6: command->kind = 0x1B; break;
    case 7: command->kind = 6; break;
    case 8: command->kind = 7; break;
    case 9: command->kind = 9; break;
    default: command->kind = 0; break;
    }
}

/*
 * The advance state: 1 starts the queued monster commands and moves to 2, 2 polls them.
 * kept: the case 3 label sits inside the if of case 2 and the block is reached through a pointer to
 * the block pointer; the original has this shape and only this shape is STRICT.
 */
void x3_contextAdvanceState(void) {
    AdvanceBlock *advanceBlock = &gAdvanceBlock;
    AdvanceBlock **advanceBlockPtr;
    advanceBlockPtr = &advanceBlock;
    switch (advanceBlock->x3_memoryCodeEventScreenDraw) {
    case 1: x3_contextStartAdvance(); (*advanceBlockPtr)->x3_memoryCodeEventScreenDraw = 2;

    case 2:
        if (x3_contextPollAdvance() != 0) {
        case 3: x3_contextFinishAdvance();
        }
        return;
    }
}

/* Starts the queued monster commands. */
void x3_contextStartAdvance(void) {
    x3_actionCommandQueueRun();
}

/*
 * Polls the monster queues. Returns 1 and moves to state 3 when the slot queue is empty; otherwise
 * the state goes back to 1.
 */
s32 x3_contextPollAdvance(void) {
    if (x3_actionStepQueueRun() == 0) {
        if (x3_actionCommandQueueEmpty() != 0) {
            gAdvanceBlock.x3_memoryCodeEventScreenDraw = 3;
            return 1;
        }
        gAdvanceBlock.x3_memoryCodeEventScreenDraw = 1;
    }
    return 0;
}

/*
 * Finishes the turn of the unit in unk_28 (unitStatTurn) once no flagged unit is left: the record
 * block is cleared, the block becomes pending at step 1 and the result is checked.
 */
s32 x3_contextFinishAdvance(void) {
    if (x3_unitCountCommandActive(2) == 0) {
        x3_unitStatTurn(gAdvanceBlock.turnEndUnit);
        /* PORT: the battle tools learn that the unit's turn is over. */
        x3_battle_tools_turn_end(gAdvanceBlock.turnEndUnit);
        x3_battleRecordBlockClear();
        gAdvanceBlock.x3_memoryCodeEventScreenDraw = 0;
        gAdvanceBlock.turnEndUnit = 0;
        gAdvanceBlock.pending = 1;
        x3_advanceCheckResult();
        return 1;
    }
    return 0;
}

/* Returns 1 when the advance status is set (1 to 4, see ADVANCE_STATUS_*). */
s32 x3_advanceIsFinished(void) {
    switch (gAdvanceBlock.advanceStatus) {
    case ADVANCE_STATUS_VICTORY:
    case ADVANCE_STATUS_DEFEAT:
    case ADVANCE_STATUS_ESCAPED:
    case ADVANCE_STATUS_ENEMIES_FLED: return 1;
    }
    return 0;
}

/*
 * Sets advanceStatus from the live units of each side and from releaseSide (1 or 2), which also
 * resets the event flags.
 */
void x3_advanceCheckResult(void) {
    gAdvanceBlock.advanceStatus = 0;
    if (x3_unitLiveNumGet(0) == 0) {
        gAdvanceBlock.advanceStatus = ADVANCE_STATUS_DEFEAT;
    }
    if (x3_unitLiveNumGet(1) == 0) {
        gAdvanceBlock.advanceStatus = ADVANCE_STATUS_VICTORY;
    }
    if (gAdvanceBlock.releaseSide == 1) {
        gAdvanceBlock.advanceStatus = ADVANCE_STATUS_ESCAPED;
        x3_sceneLayoutTextClearNow();
    }
    if (gAdvanceBlock.releaseSide == 2) {
        gAdvanceBlock.advanceStatus = ADVANCE_STATUS_ENEMIES_FLED;
        x3_sceneLayoutTextClearNow();
    }
}

/*
 * Queues the result motion of the advance status. VICTORY queues command 0x10 or 8 for each
 * targetable party unit and plays the sound of the unit in unk_34 (or of the first free side 0
 * unit). DEFEAT queues commands 0x19 (code 0x96) and 9 for each targetable enemy unit. Then the
 * camera move and the vpad task are stopped.
 */
void x3_advanceQueueResultMotion(void) {
    BattleUnitCommand command;
    BattleUnit **units;
    BattleUnit *motionUnit;
    s32 sideUnitCount;
    s32 i;

    switch (gAdvanceBlock.advanceStatus) {
    case ADVANCE_STATUS_VICTORY:
        sideUnitCount = x3_unitTblGet(0, &units);
        for (i = 0; i < sideUnitCount; i++) {
            if (units[i] != 0 && !(units[i]->targetingFlags & BATTLE_UNIT_UNTARGETABLE)) {
                if (!(x3_gBattleRequest.battleFlags & 4))
                    command.command = 0x10;
                else
                    command.command = 8;
                x3_unitCommandQueuePush(units[i], &command);
            }
        }
        if (!(x3_gBattleRequest.battleFlags & 4)) {
            motionUnit = x3_advanceBlockGet()->lastEndedUnit;
            if (motionUnit != 0) {
                if ((motionUnit->targetingFlags & BATTLE_UNIT_UNTARGETABLE) ||
                    x3_calcStatGet(motionUnit, 0, 0x1000) != 0) {
                    for (i = 0; i < sideUnitCount; i++) {
                        if (units[i] != 0 && !(units[i]->targetingFlags & BATTLE_UNIT_UNTARGETABLE) &&
                            x3_calcStatGet(units[i], 0, 0x1000) == 0) {
                            motionUnit = units[i];
                            break;
                        }
                    }
                }
                if (motionUnit != 0) {
                    x3_unitCamShotTargetIfSet(motionUnit);
                    x3_unitSoundPlay(motionUnit, 2);
                }
            }
        }
        break;
    case ADVANCE_STATUS_DEFEAT:
        sideUnitCount = x3_unitTblGet(1, &units);
        for (i = 0; i < sideUnitCount; i++) {
            if (units[i] != 0 && !(units[i]->targetingFlags & BATTLE_UNIT_UNTARGETABLE)) {
                command.command = 0x19;
                command.code = 0x96;
                x3_unitCommandQueuePush(units[i], &command);
                command.command = 9;
                x3_unitCommandQueuePush(units[i], &command);
            }
        }
        x3_unitCamShotAllFlagged();
        break;
    }
    x3_vpadSceneFlagsClear();
    x3_vpadTaskStop();
}

/* Returns the advance status (see ADVANCE_STATUS_*). */
s32 x3_advanceStatusGet(void) {
    return gAdvanceBlock.advanceStatus;
}

/* .data: maps the panel line ids of the advance menu to their first menu step (0x48 bytes; the last entry is the zero
 * terminator). */
AdvancePhaseEntry x3_gPanelLineMenuSteps[9] = {{1, 3},  {2, 6},  {3, 9},  {5, 12}, {4, 15},
                                            {6, 18}, {7, 19}, {8, 21}, {0, 0}};

/* .bss: the uninitialized data of this file, in address order. */
static AdvanceBlock gAdvanceBlock;
static s32 gAdvanceMenuTimer;
