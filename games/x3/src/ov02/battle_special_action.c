/*
 * Battle special actions of the commands with moveFlags bit 1: Steal (ethers 0x3E and 0x3F) with its message, the
 * special sequences 0x41 to 0x44 and the request prompts (battle overlay).
 */
#include "common.h"
#include "main/xgl_pad.h"
#include "ov02/unit_cmd.h"
#include "ov02/battle_stat_flags.h"
#include "ov02/battle_special_action.h"
#include "ov02/actionSession.h"
#include "ov02/battle_model_load.h"
#include "ov02/battle_turn_order.h"
#include "ov02/scene_layout_text.h"
#include "ov02/battle_inventory.h"
#include "ov02/battle_sef.h"
#include "ov02/battle_text.h"
#include "ov02/battleMapRecord.h"
#include "ov02/battle_data_records.h"
#include "ov02/calc_hit.h"
#include "ov02/robo.h"
#include "shared.h"
#include "ov02/unit_tbl.h"
#include "ov02/unit_motion.h"
#include "ov02/battle_action_state.h"
#include "main/xenoActor.h"
#include "x3_cheats.h"
#include "main/filter.h"
#include "main/battleHudWidgets.h"

/* Frames that step 0 of the special action counts before its sequence starts. */
#define SPECIAL_ACTION_WAIT_FRAMES 0x10

/* Step counter of the special action (gDropActionStep) and frames counted in step 0 (gDropActionFrames). */
static int gDropActionStep;

static int gDropActionFrames;

/* Arms the request prompt of a special action: command kinds 2 (command 0x40) and 3 (command 0x1A). */
void x3_battleSpecialActionArm(BattleCombatant *combatant) {
    CombatSession *session;
    BattleUnit *dropTargetHandle;
    int commandKind;

    session = x3_battleRecordBlockGet();
    commandKind = combatant->command->kind;
    gDropActionStep = 0;
    gDropActionFrames = 0;
    dropTargetHandle = session->targets[0].unit;
    switch (commandKind) {
    case 2:
        if (combatant->commandId == 0x40) {
            return x3_battleSpecialActionPromptArm(dropTargetHandle);
        }
        break;
    case 3:
        if (combatant->commandId == 0x1A) {
            x3_battleSpecialActionPromptArm(dropTargetHandle);
        }
        break;
    }
}

/* Clears the resource counters of the actor that the special action uses. */
void x3_actorResourcesReset(XenoActor *actor) {
    actor->rsrc[11] = 0;
    actor->rsrc[4] = 0;
    actor->rsrc[9] = 0;
    actor->rsrc[0] = 0;
    actor->rsrc[1] = 0;
    actor->rsrc[2] = 0;
}

extern s32 x3_gSpecialActionFirstScratchpadCommand[];

extern s32 x3_gSpecialActionSecondScratchpadCommand[];




void x3_sefReleaseGroupMatches(XenoActor *actor, s32 group);


int x3_xglCdReadQueuedCount(int mode);

void x3_actorSuppressFogThisFrame(void);

void x3_sefReleaseUnflaggedRecords(void);

void x3_XenoActorSetFaceBlendFrames(XenoActor *actor, float value);

void x3_XenoActorRequestLocalBlendB(XenoActor *actor);

void x3_XenoActorSetFaceMode(XenoActor *actor, s32 selector);

/*
 * Runs one frame of the special action of the attacker: Steal (ethers 0x3E, 0x3F) rolls the theft and waits for its
 * message; the special actions 0x41 to 0x44 run steps 0-11 (scratchpad commands, SEF release, unit model rebind).
 * Returns 1 when the action is over, 0 while it still runs.
 */
s32 x3_battleSpecialActionUpdate(BattleCombatant *attacker) {
    BattleUnitCommand queuedCommand;
    CombatSession *session;
    CombatTarget *dropTarget;
    XenoActor *actor;
    s32 i;

    session = x3_battleRecordBlockGet();
    dropTarget = &session->targets[0];
    switch (attacker->command->kind) {
    case 2:
        switch (attacker->commandId) {
        case 0x3E:
        case 0x3F:
            if (gDropActionStep == 0) {
                if (x3_actionActorHasSefFlagOne(attacker, dropTarget) != 0) {
                    x3_battleUnitTrySteal(dropTarget->unit, (attacker->commandId == 0x3E) ? 0x32 : 0x4B);
                    gDropActionStep++;
                }
            } else {
                if (x3_battleStealMessageDone() != 0) {
                    x3_sceneLayoutTextClearNow();
                    return 1;
                }
            }
            break;
        case 0x41:
        case 0x42:
        case 0x43:
        case 0x44:
            switch (gDropActionStep) {
            case 0:
                if (gDropActionFrames >= SPECIAL_ACTION_WAIT_FRAMES) {
                    gDropActionStep++;
                }
                gDropActionFrames++;
                break;
            case 1:
                x3_filterGlobalFadeInStart(x3_gSpecialActionFirstScratchpadCommand);
                gDropActionStep++;
                break;
            case 3:
                attacker->unit->targetingFlags |= 0x1000;
                x3_sefReleaseGroupMatches(attacker->unit->motionActor, (ROBO_EFFECT_CATEGORY << 12) | 0x12);
                x3_unitSendAttackSefs(attacker->unit);
                x3_unitSetDrawFlagTree(attacker->unit);
                attacker->unit->motionActor->resetFlags |= 0x2000;
                for (i = 0; i < 4; i++) {
                    if (attacker->unit->children[i] != 0) {
                        x3_XenoActorReleaseChild(attacker->unit->motionActor, attacker->unit->children[i]);
                    }
                }
                x3_actorResourcesReset(attacker->unit->motionActor);
                x3_actionDispatchDefault(x3_statCodeFromIndex(attacker->commandId), attacker->unit->stats->tblSlot);
                gDropActionStep++;
                /* fall through */
            case 4:
                if (x3_xglCdReadQueuedCount(3) != 0) {
                    return 0;
                }
                gDropActionStep++;
                x3_filterGlobalFadeAwayStart(x3_gSpecialActionFirstScratchpadCommand);
                /* fall through */
            case 5:
                x3_unitModelBind(attacker->unit, x3_statCodeFromIndex(attacker->commandId));
                actor = attacker->unit->motionActor;
                actor->resetFlags &= ~0x2000;
                actor->resetFlags |= 2;
                actor->drawFlags |= 0x80000000;
                x3_unitClearDrawFlagTree(attacker->unit);
                x3_unitSetChildFlags(attacker->unit);
                x3_battleActionBlockStart(session);
                gDropActionStep++;
                /* fall through */
            case 6:
                x3_actorSuppressFogThisFrame();
                x3_actionApplyHits(attacker);
                if (x3_actionSefReady(attacker) == 0) {
                    break;
                }
                gDropActionStep++;
                x3_filterGlobalFadeInStart(x3_gSpecialActionSecondScratchpadCommand);
                return 0;
            case 2:
            case 7:
                if (x3_slotGlobalFadeFramesLeft() > 0) {
                    return 0;
                }
                gDropActionStep++;
                break;
            case 8:
                x3_sefReleaseUnflaggedRecords();
                x3_unitSendAttackSefs(attacker->unit);
                x3_unitSetDrawFlagTree(attacker->unit);
                attacker->unit->motionActor->resetFlags |= 0x2000;
                x3_actorResourcesReset(attacker->unit->motionActor);
                x3_actionDispatchDefault(attacker->unit->stats->lookupKey, attacker->unit->stats->tblSlot);
                gDropActionStep++;
                /* fall through */
            case 9:
                if (x3_xglCdReadQueuedCount(3) != 0) {
                    return 0;
                }
                gDropActionStep++;
                x3_filterGlobalFadeAwayStart(x3_gSpecialActionSecondScratchpadCommand);
                return 0;
            case 10:
                x3_unitModelBind(attacker->unit, attacker->unit->stats->lookupKey);
                actor = attacker->unit->motionActor;
                actor->resetFlags &= ~0x2000;
                actor->resetFlags &= ~2;
                actor->drawFlags &= 0x7FFFFFFF;
                x3_XenoActorSetFaceBlendFrames(actor, 0.0f);
                x3_XenoActorRequestLocalBlendB(actor);
                x3_XenoActorSetFaceMode(actor, 0);
                attacker->unit->targetingFlags &= ~0x1000;
                gDropActionStep++;
                break;
            case 11:
                x3_battleUnitRefreshActionCode(attacker->unit);
                x3_unitClearDrawFlagTree(attacker->unit);
                x3_unitRefreshPhase(attacker->unit);
                return 1;
            }
            break;
        case 0x40: return x3_battleSpecialActionPromptConsume();
        }
        break;
    case 3:
        if (attacker->commandId == 0x1A) {
            return x3_battleSpecialActionPromptConsume();
        }
        break;
    case 1:
        switch (attacker->commandId) {
        case 0x26:
        case 0x27:
        case 0x28:
        case 0x29:
            if (x3_unitIsActorDone(attacker->unit) != 0) {
                queuedCommand.command = 0x17;
                x3_unitCommandQueuePush(attacker->unit, &queuedCommand);
                return 1;
            }
            break;
        }
        break;
    }
    return 0;
}


/* Turns the voice cursor on for the request prompt of a special action. The handle is not used. */
void x3_battleSpecialActionPromptArm(BattleUnit *dropTargetHandle) {
    x3_analysisPanelSetEnable(1);
}

/* Waits for a confirm button; turns the voice cursor off and returns 1 when one is pressed. */
s32 x3_battleSpecialActionPromptConsume(void) {
    if (!(x3_dataVPadReadButtons(1) & (PAD_CIRCLE | PAD_CROSS))) {
        return 0;
    }
    x3_analysisPanelSetEnable(0);
    return 1;
}

/* BattleUnit.targetingFlags bit: the unit has already been robbed (each enemy can be stolen from once). */
#define UNIT_FLAG_ROBBED 0x20

static char battleDropMessage[128];
static int gDropMessageFrames;

/*
 * Steal: the steal item of the enemy (firstCategory and firstId of its drop record) goes into the inventory when the
 * roll of percent succeeds and the unit was not robbed before; then the message of the result is shown (strings 36 to
 * 39).
 */
void x3_battleUnitTrySteal(BattleUnit *battleUnit, int percent) {
    DropRecord *dropRecord;
    char *recordName;
    int category;
    int itemId;

    dropRecord = x3_battleDropRecordGet(battleUnit->stats->lookupKey);
    category = dropRecord->firstCategory;
    itemId = dropRecord->firstId;
    if (category == 0 || (battleUnit->targetingFlags & UNIT_FLAG_ROBBED) != 0) {
        category = 0;
    }
    if (category == 0) {
        strcpy(battleDropMessage, x3_stringTableGet(39));
    } else if (x3_cheat_guaranteed_steal() || x3_battleRollPercent(percent) != 0) {
        battleUnit->targetingFlags |= UNIT_FLAG_ROBBED;
        x3_battleInventoryAddOne(category, itemId);
        strcpy(battleDropMessage, x3_stringTableGet(36));
        recordName = x3_battleRecordNameByKind(category, itemId);
        strcat(battleDropMessage, recordName);
        strcat(battleDropMessage, x3_stringTableGet(37));
    } else {
        strcpy(battleDropMessage, x3_stringTableGet(38));
    }
    x3_sceneLayoutTextShow(battleDropMessage);
    gDropMessageFrames = 0;
}

/* Frame counter of the steal message: done when a confirm button is pressed or after 0x3D calls. */
s32 x3_battleStealMessageDone(void) {
    s32 buttons;
    s32 frames;

    buttons = x3_dataVPadReadButtons(1) & (PAD_CIRCLE | PAD_CROSS);
    frames = ++gDropMessageFrames;
    if (buttons || frames >= 0x3D) {
        return 1;
    }
    return 0;
}

/* Sets the 0x2000 reset flag of the motion actor and dispatches the action of the unit. */
void x3_battleUnitSetResetFlagAndDispatch(BattleUnit *battleUnit, s32 actionSlot) {
    s32 actorResetFlags;
    struct XenoActor *actor;
    struct BattleStats *battleStats;

    x3_unitSetDrawFlagTree(battleUnit);
    actor = battleUnit->motionActor;
    battleStats = battleUnit->stats;
    actorResetFlags = actor->resetFlags | 0x2000;
    actor->resetFlags = actorResetFlags;
    x3_actionDispatchDefault(actionSlot, battleStats->tblSlot);
}

/* .data: the scratchpad command words of the special sequences 0x41 to 0x44 (gSpecialActionFirstScratchpadCommand,
 * gSpecialActionSecondScratchpadCommand). */
s32 x3_gSpecialActionFirstScratchpadCommand[6] = {6, 0, 0, 0, 128, 0};
s32 x3_gSpecialActionSecondScratchpadCommand[6] = {4, 0, 0, 0, 128, 0};

/* .bss: the uninitialized data of this file, in address order. */
static int gDropActionStep;
static int gDropActionFrames;
static char battleDropMessage[128];
static int gDropMessageFrames;
