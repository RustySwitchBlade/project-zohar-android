/*
 * OV02 original TU 78: 0x00aa7890..0x00aab628 (43 functions)
 */
#include "common.h"
#include "ov02/battle_model_load.h"
#include "ov04/cd_read.h"
#include "main/filter.h"
#include "ov02/battle_sound_slots.h"
#include "ov02/robo_map.h"
#include "ov02/robo_deadseq.h"
#include "ov02/robo_history.h"
#include "ov02/robo_kaogura.h"
#include "ov02/robo_pos.h"
#include "ov02/robo_script.h"
#include "ov02/robo_state.h"
#include "ov02/robo_think.h"
#include "ov02/robo_attackseq_state.h"
#include "ov02/robo_unit_natives.h"
#include "ov02/roboFacing.h"
#include "quadword.h"
#include "main/assert_fail.h"
#include "ov02/robo_param.h"
#include "ov02/calc_hit.h"
#include "ov02/battle_data_records.h"
#include "ov02/movescript.h"
#include "ov02/robo.h"
#include "ov02/robo_motion.h"
#include "ov02/robo_cmd.h"
#include "ov02/robo_menu.h"
#include "ov02/robo_res.h"
#include "ov02/sound_effect.h"
#include "x3_memory.h"
#include "x3_sb_ref.h"
#include "ov02/robo_attackseq.h"
#include "ov02/robo_battle.h"
#include "ov02/battle_text.h"
#include "main/sefEffectRuntime.h"
#include "main/xgl_matrix_stack.h"
#include "main/xgl_pad.h"
#include "ov02/kaogura.h"
#include "ov02/robo_order.h"
#include "main/runtime.h"

/* The type of its definition in main/xgl_2.c; not declared in xgl_2.h: that header redefines the struct XglCamera of
 * main/battleMode.h, and main/filter.c needs a u32 declaration (1 byte differs with this one). */
unsigned short x3_xglSRand(void);
void x3_scSampleEnableSet(void);
extern const char x3_gRoboSourceFile[];

const char x3_gRoboSourceFile[32] = "robo_attackseq_state.euc.c";


/* Moves actor to its home position at its current height and the unit in the slot of actor->targetSlot to that unit's
 * own home position, then submits the queued command (type 0). */
void x3_roboCommandSubmitFromHome(BattleActor *actor) {
    RoboCommandInfo commandInfo;
    Vector4 position;
    BattleActor *otherActor;
    s32 techNumber;
    CombatCommand *tech;
    s32 queueAtStart;

    otherActor = (BattleActor *)x3_roboBattleUnitGet(actor->targetSlot, x3_gRoboSourceFile, 0x88);
    techNumber = x3_queueGetTechNumber(actor, x3_queueGetCurrent(actor));
    queueAtStart = x3_queueIsAtStart(actor);
    tech = x3_roboTechGet(techNumber);
    QuadwordCopy(&position, &actor->homePosition);
    position.y = actor->position.y;
    x3_battleActorSetPosition(actor, &position);
    x3_battleActorSetPosition(otherActor, &otherActor->homePosition);
    x3_queueGetCommandInfo(actor, x3_queueGetCurrent(actor), &commandInfo);
    x3_queueAdvance(actor);
    x3_roboCommandSubmit(0, actor, otherActor, tech, commandInfo.name, 0, 0, queueAtStart, 1);
    x3_scSampleEnableSet();
    x3_roboRecordShowActors();
}

/* The two words ahead of the pending command, cleared together. The do/while is a codegen device: written as plain
 * statements (or as a static inline function) the scheduler lets the restore of ra move ahead of the stores:
 * roboAttackSeqBeginEvasion differs by 3 words and roboAttackSeqBeginCounter by 4. */
#define ROBO_ATTACK_SEQ_CLEAR_PENDING(seq)                                                                             \
    do {                                                                                                               \
        (seq)->pendingCount = 0;                                                                                       \
        (seq)->pendingHandle = 0;                                                                                      \
    } while (0)

/* Submits the queued command of commandUnit as kind 1: its current queue entry is looked up, advanced and sent to
 * roboCommandSubmit with the unit handle of the unit at its unitIndex. */
void x3_roboCommandSubmitQueued(BattleActor *commandUnit) {
    RoboCommandInfo commandInfo;
    s32 techNumber;
    CombatCommand *tech;
    s32 queueAtStart;
    void *unitHandle;
    s32 queueIndex;
    s32 queueIndexAgain;

    unitHandle = x3_roboBattleUnitGet(commandUnit->targetSlot, x3_gRoboSourceFile, 0xA7);
    queueIndex = x3_queueGetCurrent(commandUnit);
    techNumber = x3_queueGetTechNumber(commandUnit, queueIndex);
    queueAtStart = x3_queueIsAtStart(commandUnit);
    tech = x3_roboTechGet(techNumber);
    queueIndexAgain = x3_queueGetCurrent(commandUnit);
    x3_queueGetCommandInfo(commandUnit, queueIndexAgain, &commandInfo);
    x3_queueAdvance(commandUnit);
    x3_roboCommandSubmit(1, commandUnit, unitHandle, tech, commandInfo.name, 0, 0, queueAtStart, 0);
    x3_scSampleEnableSet();
    x3_roboRecordShowActors();
}


/* Submits the action of paramIndex (kind 2) through its action entry; a missing entry is an assert. */
void x3_roboCommandSubmitLookup(BattleActor *commandUnit, s32 paramIndex) {
    char *submitExtra;
    void *unitHandle;
    s32 keyRecord;
    void *actionHandle;

    unitHandle = x3_roboBattleUnitGet(commandUnit->targetSlot, x3_gRoboSourceFile, 0xBC);
    keyRecord = x3_roboKeySpecialTechGet(commandUnit, paramIndex);
    submitExtra = x3_battleSpecialEntryTextGet(keyRecord, 0);
    actionHandle = x3_battleSpecialEntryGet(keyRecord);
    if (actionHandle == 0) {
        x3_assertFailed("pSpec", x3_gRoboSourceFile, 0xC1);
    }
    x3_queueAdvance(commandUnit);
    x3_roboCommandSubmit(2, commandUnit, unitHandle, actionHandle, submitExtra, 0, keyRecord, 0, 0);
}

/* Submits the battle slot of commandTargetIndex (kind 3); a missing slot is an assert. */
void x3_roboCommandSubmitSlot(BattleActor *commandUnit) {
    CombatCommand *battleSlot;
    char *submitExtra;
    void *unitHandle;

    unitHandle = x3_roboBattleUnitGet(commandUnit->secondarySlot, x3_gRoboSourceFile, 0xCB);
    battleSlot = x3_battleItemRecordGet(commandUnit->commandTargetIndex);
    submitExtra = x3_battleItemRecordTextGet(commandUnit->commandTargetIndex, 0);
    if (battleSlot == 0) {
        x3_assertFailed("pItem", x3_gRoboSourceFile, 0xCF);
    }
    x3_queueAdvance(commandUnit);
    x3_roboCommandSubmit(3, commandUnit, unitHandle, battleSlot, submitExtra, commandUnit->commandTargetIndex, 0, 0, 0);
    x3_roboRecordShowActors();
}

/* Handler that does nothing. */
void x3_roboEmptyCallback(void) {}

/* Status callback that reports no status. */
s32 x3_roboStatusNone(void) {
    return 0;
}

#include "main/xc_decode.h"

/* Starts a new command record in the session's attacker table: the count and the target count are cleared, the
 * command enters as the first attacker (the index is the count read back and incremented), and the attacker's
 * fields are written from the arguments and the actor's unit. */
void x3_combatSessionBeginCommand(BattleActor *actor, CombatCommand *tech, s32 commandId) {
    CombatSession *session;
    BattleCombatant *attacker;

    session = x3_battleRecordBlockGet();
    session->count = 0;
    session->targetCount = 0;
    attacker = &session->attackers[session->count++];
    attacker->commandId = commandId;
    attacker->command = tech;
    attacker->unit = (BattleUnit *)actor->battleUnit;
}

/* Appends the actor's battle unit to the record block's actor list unless it is already there, and points the unit's
 * stats at the block's first entry. */
void x3_roboRecordAddActor(BattleActor *actor) {
    CombatSession *recordBlock;
    BattleCombatant *mainEntry;
    BattleStats *battleStats;
    CombatTarget *actorSlot;
    s32 i;

    recordBlock = x3_battleRecordBlockGet();
    mainEntry = recordBlock->attackers;
    x3_roboBattleActorFindByUnit(mainEntry->unit);
    for (i = 0; i < recordBlock->targetCount; i++) {
        if (recordBlock->targets[i].unit == actor->battleUnit) {
            return;
        }
    }
    battleStats = actor->battleUnit->stats;
    actorSlot = &recordBlock->targets[recordBlock->targetCount++];
    battleStats->mainEntryLink = mainEntry->command;
    actorSlot->unit = actor->battleUnit;
    actorSlot->accumulated = 0;
    battleStats->mainEntryUnit = mainEntry->unit;
}

/* 1 when the target of the session evades the attack (the evasion roll). */
s32 x3_roboSessionTargetEvades(void) {
    CombatSession *battleRecordBlock;
    battleRecordBlock = x3_battleRecordBlockGet();
    return x3_combatSessionTargetEvades(battleRecordBlock) != 0;
}

/* 1 when the target of the session can counter (the counter roll). */
s32 x3_roboSessionCanCounter(void) {
    CombatSession *battleRecordBlock;
    battleRecordBlock = x3_battleRecordBlockGet();
    return x3_combatSessionCanCounter(battleRecordBlock) != 0;
}


/* Clears the 0x10 bytes at +0x230 of every record actor that has a unit handle, hands the record entries and each actor
 * slot to battleUnitSetValueByKind, and posts the next record state once the primary one is ready. */
void x3_roboRecordApplyActors(void) {
    CombatSession *recordBlock;
    BattleCombatant *entries;
    BattleActor *actor;
    s32 i;

    x3_roboAttackSeqGetState();
    recordBlock = x3_battleRecordBlockGet();
    /* Held in a local from here: recordBlock->attackers at the call differs by 15 words. */
    entries = recordBlock->attackers;
    for (i = 0; i < recordBlock->targetCount; i++) {
        actor = x3_roboBattleActorFindByUnit(recordBlock->targets[i].unit);
        if (x3_battleActorHasUnitHandle(actor) != 0) {
            actor->hitReactFlag = 0;
            actor->damageEffect = 0;
            actor->mode4Requested = 0;
            actor->mode1Requested = 0;
        }
    }
    for (i = 0; i < recordBlock->targetCount; i++) {
        x3_battleUnitSetValueByKind(entries, &recordBlock->targets[i]);
    }
    if (x3_roboSessionTargetEvades() != 0) {
        x3_roboAttackSeqBeginEvasion();
    }
}

/* CombatCommand.flags bit: no combination attack roll or step for this tech. */
#define ROBO_TECH_FLAG_NO_COMBINATION 0x08
/* String table entries announcing one and two further attackers of a combination attack. */
#define ROBO_COMBINATION_TEXT_ONE 0x3D
#define ROBO_COMBINATION_TEXT_TWO 0x3E


/* Once the queue of the target is used up, rolls the chance of a combination attack (the original calls the attack
 * count nAttackerNum and the attack done nAttackerCurrent). A won roll announces one or two further attackers; while
 * some remain, the units' saved stats are overridden before the first and state 5 is selected. */
void x3_roboAttackSeqUpdateCombination(void) {
    RoboAttackSeq *attackSeq;
    CombatSession *recordBlock;
    BattleActor *battleActor;
    s32 exhausted;
    s32 chance;
    s32 i;
    unsigned short roll;

    attackSeq = x3_roboAttackSeqGetState();
    recordBlock = x3_battleRecordBlockGet();
    exhausted = x3_queueIsExhausted(attackSeq->attackers[0]);
    if (recordBlock->phase != 0 || exhausted == 0) {
        return;
    }
    /* Two ifs: one `||` condition merges the two byte loads into one halfword test (4 words shorter). */
    if (attackSeq->tech->kind != 0) {
        return;
    }
    if ((attackSeq->tech->flags & ROBO_TECH_FLAG_NO_COMBINATION) != 0) {
        return;
    }
    if (attackSeq->combinationState == 0) {
        roll = x3_xglSRand() % 100;
        x3_roboCombinationChanceGet(attackSeq->attackActor, &chance);
        if (roll < chance && attackSeq->attackerCount >= 2) {
            /* The call is written in both branches: with the text index in a local and one call after them 10 words
             * differ. */
            if (ROBO_ACTOR_STATS(attackSeq->attackActor)->activeMode > 0 && attackSeq->attackerCount == 3) {
                attackSeq->combinationState = 2;
                attackSeq->combinationAttackersGranted = 2;
                x3_battleEntryStartDefault(x3_stringTableEntryGet(ROBO_COMBINATION_TEXT_TWO));
            } else {
                attackSeq->combinationState = 2;
                attackSeq->combinationAttackersGranted = 1;
                x3_battleEntryStartDefault(x3_stringTableEntryGet(ROBO_COMBINATION_TEXT_ONE));
            }
        } else {
            attackSeq->combinationState = 1;
            attackSeq->startDelayFrames = 10;
        }
    }
    if (attackSeq->combinationState == 2) {
        if (attackSeq->attackerCurrent < attackSeq->combinationAttackersGranted) {
            if (attackSeq->attackerCurrent == 0) {
                x3_roboAttackSeqSaveStats();
                for (i = 0; i < ROBO_BATTLE_UNIT_COUNT; i++) {
                    battleActor = x3_roboBattleUnitGet(i, x3_gRoboSourceFile, 0x1E3);
                    if (x3_battleActorHasUnitHandle(battleActor) != 0) {
                        if (i >= 0 && i < ROBO_BATTLE_PLAYER_COUNT) {
                            ROBO_ACTOR_STATS(battleActor)->hitRate = 99;
                        } else {
                            ROBO_ACTOR_STATS(battleActor)->evadeRate = 0;
                        }
                    }
                }
            }
            x3_roboAttackSeqSelectState(5, 0, x3_gRoboSourceFile, 0x1F2);
        } else {
            attackSeq->startDelayFrames = 10;
        }
    }
}

/* Gap below which two actors are near. */
#define ROBO_NEAR_DISTANCE 30.0f
/* Frames the idle counter runs before the start buttons (circle, cross) are polled. */
#define ROBO_IDLE_INPUT_FRAMES 0x14
/* roboActorsHaveHeightGap: the low actor must be below ROBO_GROUND_HEIGHT, and the high actor at least
 * ROBO_ABOVE_HEIGHT above it. */
#define ROBO_GROUND_HEIGHT 4.0f
#define ROBO_ABOVE_HEIGHT 10.0f

s32 x3_roboActorsHaveHeightGap(BattleActor *lowActor, BattleActor *highActor) {
    if (x3_roboMapIsAirField(x3_roboBattleStateBlockGet()) != 0) {
        return 0;
    }
    if (lowActor->position.y >= ROBO_GROUND_HEIGHT) {
        return 0;
    }
    if (highActor->position.y - lowActor->position.y < ROBO_ABOVE_HEIGHT) {
        return 0;
    }
    return 1;
}

/* Starts the evasion script of the target: marks the target script pending and the session phase 3. */
void x3_roboAttackSeqBeginEvasion(void) {
    RoboAttackSeq *attackSeq;
    CombatSession *recordBlock;
    s32 slotFlags;

    attackSeq = x3_roboAttackSeqGetState();
    recordBlock = x3_battleRecordBlockGet();
    slotFlags = recordBlock->targets[0].kindWord;
    attackSeq->targetScriptPending = 1;
    recordBlock->phase = 3;
    recordBlock->targets[0].kindWord = slotFlags & 0xFF00;
    attackSeq->combinationState = 1;
    ROBO_ATTACK_SEQ_CLEAR_PENDING(attackSeq);
}


void x3_roboAttackSeqApplyParams(void) {
    RoboAttackSeq *attackSeq;
    BattleActor *requestTarget;
    s32 category;

    attackSeq = x3_roboAttackSeqGetState();
    requestTarget = attackSeq->requestTarget;
    category = x3_moveScriptCategoryGet(attackSeq->categoryBit);
    x3_roboAttackSeqStartMoveScript(requestTarget, category);
}

/* Starts a new command record in the session's attacker table: the count and the target count are cleared, the *
 * command enters as the first attacker (the index is the count read back and incremented), and the attacker's * fields
 * are written from the arguments and the actor's unit. */
/* Places the actors of the attack at the start of the sequence, in the frame of the attack matrix (turned half a circle
 * when the * attacker is an enemy). The class flags of the running tech select the layout: the targets at their home
 * positions, or the * attacker and the request target facing each other (the distance between them follows the unit
 * percents and, without * fixedDistance, the move distance). */

/* Starts the queued attack with the roles exchanged: the request target becomes the attack actor and the previous
 * attack actor the new request target; both are reset and sent the attack start, and the battle entry is started with
 * actionFlags. */
static inline void roboAttackSeqStartSwapped(s32 actionFlags) {
    RoboAttackSeq *attackSeq;
    BattleActor *requestTarget;
    BattleActor *previousActor;
    s32 commandId;
    s32 techNumber;
    CombatCommand *tech;
    RoboCommandInfo commandInfo;

    attackSeq = x3_roboAttackSeqGetState();
    commandId = x3_roboCommandWeaponFirstGet(attackSeq->requestTarget);
    techNumber = x3_queueGetTechNumber(attackSeq->requestTarget, commandId);
    tech = x3_roboTechGet(techNumber);
    requestTarget = attackSeq->requestTarget;
    previousActor = attackSeq->attackActor;
    x3_roboBattleClearMode();
    x3_combatSessionBeginCommand(requestTarget, tech, 0);
    x3_roboRecordAddActor(previousActor);
    x3_battleActorStateReset(requestTarget, &previousActor->position);
    x3_battleActorStateReset(previousActor, &requestTarget->position);
    x3_roboRecordApplyActors();
    x3_queueGetCommandInfo(requestTarget, commandId, &commandInfo);
    attackSeq->attackActor = requestTarget;
    attackSeq->tech = tech;
    attackSeq->attackName = commandInfo.name;
    attackSeq->requestTarget = previousActor;
    attackSeq->unk_20 = 0;
    attackSeq->moveDistance = 0.0f;
    x3_battleActorStateSet(requestTarget, 1, 0, 0);
    x3_battleActorStateSet(previousActor, 1, 0, 0);
    x3_roboAttackSeqSetupFlags(attackSeq->attackActor, attackSeq->requestTarget, attackSeq->tech);
    x3_roboAttackSeqPlaceActors(1);
    x3_seStartDefaultVoice(0x23);
    x3_battleEntryStartWithMode(commandInfo.name, attackSeq->attackActor, actionFlags);
}

void x3_roboAttackSeqStartSwappedFlagsOne(void) {
    roboAttackSeqStartSwapped(1);
}

/* Starts the counter: marks the attack start pending and the session phase 2. */
void x3_roboAttackSeqBeginCounter(void) {
    RoboAttackSeq *attackSeq;
    CombatSession *recordBlock;

    attackSeq = x3_roboAttackSeqGetState();
    recordBlock = x3_battleRecordBlockGet();
    recordBlock->phase = 2;
    attackSeq->combinationState = 1;
    attackSeq->attackStartPending = 1;
    ROBO_ATTACK_SEQ_CLEAR_PENDING(attackSeq);
}

void x3_roboAttackSeqStartSwappedFlagsTwo(void) {
    roboAttackSeqStartSwapped(2);
}


/* The 32-bit word of a technique record that the request to the battle script carries (the script cannot hold a
 * 64-bit pointer): its script reference number (x3_sb_ref), read back by tecParaGet via x3_sb_deref. */
static s32 x3_roboTechRequestWord(const CombatCommand *tech) {
    return x3_sb_ref((void *)tech);
}

/* Spawns the effect of an attack from actor to target: the request takes both motion actors, the attack's effect
 * group, the actor's members and the target's percent. targetSlot->kindWord (+0x10) selects the request flags. */
void x3_roboAttackSpawnEffect(BattleActor *actor, BattleActor *targetActor, CombatCommand *tech,
                           CombatTarget *targetSlot) {
    SefSpawnRequest spawnRequest;

    if (targetActor == 0) {
        x3_assertFailed("pDefender", x3_gRoboSourceFile, 0x29F);
    }
    x3_sefRequestInitAttached(&spawnRequest);
    spawnRequest.sourceActor = actor->battleUnit != 0 ? actor->battleUnit->motionActor : 0;
    spawnRequest.target = targetActor->battleUnit != 0 ? targetActor->battleUnit->motionActor : 0;
    spawnRequest.effectKey = (x3_roboKeyEntryValue(actor, tech) << 0xC) | tech->eventId;
    spawnRequest.children[0] = actor->members[0];
    spawnRequest.children[1] = actor->members[1];
    spawnRequest.children[2] = actor->members[3];
    spawnRequest.spawnCounter = ROBO_ACTOR_STATS(targetActor)->percent / 2;
    if ((targetSlot->kindWord & 0xFF) == 0) {
        spawnRequest.unk_3A &= 0xFF00;
    } else {
        /* Plain form: spawnRequest.unk_3A & 0xFF00 written into both unk_3A stores; the original keeps that value in
         * one register, so the masked high byte is a named local (the plain form differed by 3 words). */
        unsigned short upper = spawnRequest.unk_3A & 0xFF00;
        spawnRequest.unk_3A = upper | 1;
        spawnRequest.unk_3C = (spawnRequest.unk_3C & 0xF000) | (tech->element & 0xFFFE);
        if (((targetSlot->kindWord >> 8) & 2) != 0) {
            spawnRequest.unk_3A = upper | 0x201;
        }
    }
    targetActor->damageEffect = x3_sefSpawnEffectFromRequest(&spawnRequest);
}

const char x3_gRoboAttackSeqTecAssertText[16] = "pAS->pTec";

const char x3_gRoboAttackSeqZeroText[8] = "0";

/* JP: %s 未対応アトリビュート pDef->hitAtr 0x%X
 * EN: %s: unsupported attribute pDef->hitAtr 0x%X */
const char x3_gRoboAttackSeqUnsupportedAtrFormat[48] = "%s \xcc"
                                                    "\xa4"
                                                    "\xc2"
                                                    "\xd0"
                                                    "\xb1"
                                                    "\xfe"
                                                    "\xa5"
                                                    "\xa2"
                                                    "\xa5"
                                                    "\xc8"
                                                    "\xa5"
                                                    "\xea"
                                                    "\xa5"
                                                    "\xd3"
                                                    "\xa5"
                                                    "\xe5"
                                                    "\xa1"
                                                    "\xbc"
                                                    "\xa5"
                                                    "\xc8"
                                                    " pDef->hitAtr 0x%X";

/* JP: %s スーパーノックバック scale:%f
 * EN: %s: super knockback scale:%f */
const char x3_gRoboAttackSeqSuperKnockbackFormat[40] = "%s \xa5"
                                                    "\xb9"
                                                    "\xa1"
                                                    "\xbc"
                                                    "\xa5"
                                                    "\xd1"
                                                    "\xa1"
                                                    "\xbc"
                                                    "\xa5"
                                                    "\xce"
                                                    "\xa5"
                                                    "\xc3"
                                                    "\xa5"
                                                    "\xaf"
                                                    "\xa5"
                                                    "\xd0"
                                                    "\xa5"
                                                    "\xc3"
                                                    "\xa5"
                                                    "\xaf"
                                                    " scale:%f";

const char x3_gRoboAttackSeqThinkName[8] = "think";

/* JP: %s ノックバック禁止技 scale:%f
 * EN: %s: knockback-prohibited move scale:%f */
const char x3_gRoboAttackSeqNoKnockbackFormat[32] = "%s \xa5"
                                                 "\xce"
                                                 "\xa5"
                                                 "\xc3"
                                                 "\xa5"
                                                 "\xaf"
                                                 "\xa5"
                                                 "\xd0"
                                                 "\xa5"
                                                 "\xc3"
                                                 "\xa5"
                                                 "\xaf"
                                                 "\xb6"
                                                 "\xd8"
                                                 "\xbb"
                                                 "\xdf"
                                                 "\xb5"
                                                 "\xbb"
                                                 " scale:%f";

const f32 x3_gRoboLookKeys[3][2] = {
    {0.0f, 0.0f},
    {5.0f, 3.5f},
    {10.0f, 5.0f},
};

const f32 x3_gRoboAttackSeqOffsetVector[4] = {
    0.0f,
    0.0f,
    -40.0f,
    1.0f,
};

const char x3_gRoboAttackSeqAttackerCountAssertText[48] = "pAS->nAttackerCurrent + 1 < pAS->nAttackerNum";

void x3_roboAttackSeqDamageHit(BattleActor *actor, BattleActor *other, BattleActor *partner, BattleCombatant *attackerRecord,
                            CombatTarget *target);

/* Applies one target's hit of the running attack: counts it on the actor and on the attack (both clamped to 999), plays
 * the voices of the tech's element bits, dispatches on the hit kind (1 runs roboAttackSeqDamageHit, 2 releases the
 * owner) and asks for owner mode 1 when the target's stats match the tech's stat mask. */
void x3_roboAttackSeqApplyHit(BattleActor *actor, CombatTarget *tgt) {
    RoboAttackSeq *attackSeq;
    CombatSession *session;
    BattleCombatant *firstAttacker;
    BattleActor *attacker;
    BattleActor *target;

    attackSeq = x3_roboAttackSeqGetState();
    session = x3_battleRecordBlockGet();
    firstAttacker = &session->attackers[0];
    attacker = attackSeq->attackActor;
    target = attackSeq->attackers[0];
    if ((tgt->kindWord >> 8) & 2) {
        actor->unk_240 = 1;
    } else {
        actor->unk_240 += 1;
        if (actor->unk_240 >= 1000) {
            actor->unk_240 = 999;
        }
        attackSeq->pendingCount += 1;
        if (attackSeq->pendingCount >= 1000) {
            attackSeq->pendingCount = 999;
        }
    }
    tgt->unit->stats->unk_D8 = actor->unk_240;
    x3_battleUnitSetValueByKindSecondary(firstAttacker, tgt);
    if (attackSeq->tech == 0) {
        x3_assertFailed(x3_gRoboAttackSeqTecAssertText, x3_gRoboSourceFile, 0x2E1);
    }
    if (attackSeq->tech->actionKind == 8) {
        x3_battleActorPostEndEvent(actor);
    }
    if (attackSeq->tech->element & 2) {
        x3_seStartDefaultVoice(0x2C);
    }
    if (attackSeq->tech->element & 4) {
        x3_seStartDefaultVoice(0x2D);
    }
    if (attackSeq->tech->element & 8) {
        x3_seStartDefaultVoice(0x2E);
    }
    if (attackSeq->tech->element & 0x10) {
        x3_seStartDefaultVoice(0x2F);
    }
    switch (tgt->kindWord & 0xFF) {
    case 1: x3_roboAttackSeqDamageHit(actor, attacker, target, firstAttacker, tgt); break;
    case 2:
        if ((tgt->kindWord >> 8) & 1) {
            x3_actorOwnerHandleRelease(actor, tgt->result, 2);
        } else if ((tgt->kindWord >> 8) & 2) {
            x3_actorOwnerHandleRelease(actor, tgt->result, 4);
        } else {
            x3_actorOwnerHandleRelease(actor, tgt->result, 0);
        }
        x3_publishEntryRecords();
        break;
    default:
        x3_assertWarnFormatted(x3_gRoboAttackSeqZeroText, x3_gRoboSourceFile, 0x301, x3_gRoboAttackSeqUnsupportedAtrFormat,
                            actor->name, tgt->kindWord & 0xFF);
        break;
    }
    if (tgt->unit->stats->unk_24 & attackSeq->tech->statMask) {
        x3_requestOwnerMode1(actor);
    }
}

float x3_xglWrapAngleSigned(float angle);

/* Reacts to a hit of kind 1 on actor: adds the damage to the attack's pending total, gives the partner anima points
 * when both actors are on the same side, starts the actor's hit state (chosen by the kind bits and by whether other is
 * within a quarter turn of it), then prints the message and starts the other actor's vector rows. */
void x3_roboAttackSeqDamageHit(BattleActor *actor, BattleActor *other, BattleActor *partner, BattleCombatant *attackerRecord,
                            CombatTarget *target) {
    RoboAttackSeq *attackSeq;
    struct XenoActor *motionActor;
    s32 kindHitModeTwo;
    s32 kindHitModeFour;
    s32 superKnockback;
    s32 techNoKnockback;
    s32 partnerIsPlayer;
    s32 animaAmount;
    s32 hitMode;
    s32 isWithinQuarterTurn;
    s32 otherTableRow;
    f32 knockbackScale;

    attackSeq = x3_roboAttackSeqGetState();
    kindHitModeFour = (target->kindWord >> 9) & 1;
    kindHitModeTwo = (target->kindWord >> 8) & 1;
    motionActor = 0;
    if (actor->battleUnit != 0) {
        motionActor = actor->battleUnit->motionActor;
    }
    superKnockback = (u32)(((u64)x3_sefActorFlagsGet(motionActor) << 0x20) >> 0x26) & 1;
    techNoKnockback = (attackSeq->tech->moveFlags & 0x80) != 0;
    attackSeq->pendingHandle += target->result;
    partnerIsPlayer = x3_roboCurrentIsPlayer(partner);
    if (partnerIsPlayer == x3_roboCurrentIsPlayer(other)) {
        animaAmount = target->result < 0 ? -target->result : target->result;
        x3_roboParamAddAnimaPoints(partner, animaAmount);
    }
    hitMode = 0;
    if (kindHitModeTwo) {
        hitMode = 2;
    } else if (kindHitModeFour) {
        hitMode = 4;
    }
    x3_battleActorDamageNumberSubmit(actor, hitMode, attackSeq->pendingHandle, actor->unk_240,
                                  *(s32 *)attackSeq->unmodeled_48, target->result, target->unk_1C);
    *(s32 *)attackSeq->unmodeled_48 = 1;
    x3_publishEntryRecords();
    if ((u8)target->kindWord == 1) {
        isWithinQuarterTurn = 1;
        if (other != 0 && !(__builtin_fabsf(x3_xglWrapAngleSigned(other->rotation.y - actor->rotation.y)) >= 1.5707964f)) {
            isWithinQuarterTurn = 0;
        }
        if (kindHitModeFour) {
            x3_battleActorStateSet(actor, 4, 0, 0);
            x3_battleActorSoundStart(actor, 2);
        } else if (isWithinQuarterTurn) {
            if (!kindHitModeTwo && !superKnockback) {
                x3_battleActorStateSet(actor, 29, 0, 0);
                x3_battleActorSoundStart(actor, 4);
            } else {
                x3_battleActorStateSet(actor, 30, 0, 0);
                x3_battleActorSoundStart(actor, 5);
                x3_seStartDefaultVoice(43);
            }
        } else {
            x3_battleActorStateSet(actor, 31, 0, 0);
            x3_battleActorSoundStart(actor, 5);
        }
        if (superKnockback) {
            knockbackScale = 4.0f;
            x3_debugLogSourcePosition(x3_gRoboSourceFile, 849, x3_gRoboAttackSeqSuperKnockbackFormat, other->name,
                                   knockbackScale);
        } else {
            if (kindHitModeFour && actor->hitReactFlag != 0) {
                knockbackScale = 0.5f;
            } else if (kindHitModeTwo && actor->hitReactFlag != 0) {
                knockbackScale = 1.5f;
            } else {
                knockbackScale = 1.0f;
            }
        }
        if (actor->hitReactFlag != 0) {
            otherTableRow = x3_roboUnitTblIndexFind(other);
            x3_roboScriptEnqueueRequest(x3_gRoboAttackSeqThinkName, 2, actor, otherTableRow, x3_roboTechRequestWord(attackSeq->tech));
        }
        if (techNoKnockback != 0) {
            x3_debugLogSourcePosition(x3_gRoboSourceFile, 866, x3_gRoboAttackSeqNoKnockbackFormat, other->name, knockbackScale);
        } else {
            x3_roboTargetStartVectorRows(other, actor, knockbackScale);
        }
        if (x3_roboSessionCanCounter() != 0) {
            x3_roboAttackSeqBeginCounter();
        }
    }
}

/* Three (time, value) key pairs handed to vectorRowsInit. */
extern const f32 x3_gRoboLookKeys[3][2];

/* Starts the vector rows of target along the attacker-to-target look direction and turns target to the reverse of it,
 * flipped back when it already faces within a quarter turn of it. */
void x3_roboTargetStartVectorRows(BattleActor *attacker, BattleActor *targetActor, f32 scale) {
    Vector4 look;
    Vector4 rotation;

    x3_xglVectorLookRotation(&look, &attacker->position, &targetActor->position);
    x3_vectorRowsInit(&targetActor->vectorRows, (void *)x3_gRoboLookKeys, 3, &look, scale);
    rotation.x = 0.0f;
    rotation.y = look.y + PI_F;
    rotation.z = 0.0f;
    rotation.w = 1.0f;
    if (__builtin_fabsf(x3_xglWrapAngleSigned(targetActor->targetRotation.y - look.y)) < HALF_PI_F) {
        rotation.y += PI_F;
    }
    x3_battleActorSetRotation(targetActor, &rotation);
}


void x3_roboBattleClearMode(void) {
    x3_roboEffectsCleanup(0);
}

float x3_xglPointLengthXZ(Vector4 *startPoint, Vector4 *endPoint);

/* Returns whether the gap between the two actors, less both radii (percent / 100), is below ROBO_NEAR_DISTANCE. */
s32 x3_roboActorsAreNear(BattleActor *firstActor, BattleActor *secondActor) {
    f32 distance;

    distance = x3_xglPointLengthXZ(&firstActor->position, &secondActor->position);
    return distance -
               (ROBO_ACTOR_STATS(firstActor)->percent / 100.0f + ROBO_ACTOR_STATS(secondActor)->percent / 100.0f) <
           ROBO_NEAR_DISTANCE;
}

void x3_roboAttackSeqResetPending(void) {
    RoboAttackSeq *attackSeq;

    attackSeq = x3_roboAttackSeqGetState();
    x3_queueClearCommands(attackSeq->attackers[0]);
    attackSeq->pendingCount = 0;
    attackSeq->pendingHandle = 0;
}

/* Places the actors of the attack at the start of the sequence, in the frame of the attack matrix (turned half a circle
 * for an enemy attacker). The class flags of the running tech choose the layout: the targets at their home positions,
 * or the attacker and the request target facing each other at a distance from the unit percents (the move distance
 * without fixedDistance). */
void x3_roboAttackSeqPlaceActors(s32 fixedDistance) {
    RoboAttackSeq *attackSeq;
    CombatSession *session;
    Matrix4 matrix;
    s32 i;

    attackSeq = x3_roboAttackSeqGetState();
    session = x3_battleRecordBlockGet();
    x3_xglMatrixStackUnit();
    if (x3_roboCurrentIsEnemy(attackSeq->attackActor) != 0) {
        x3_xglMatrixStackRotY(PI_F);
    }
    x3_xglMatrixStackSave(matrix);
    if ((attackSeq->tech->flags & 8) != 0) {
        if ((attackSeq->tech->flags & 1) != 0) {
            f32 height = attackSeq->attackActor->position.y;
            if (attackSeq->tech->kind == 4) {
                height = 30.0f;
            }
            for (i = 0; i < session->targetCount; i++) {
                BattleActor *actor = x3_roboBattleActorFindByUnit(session->targets[i].unit);
                DoublewordVector4 position = {{actor->homePosition.x, height, actor->homePosition.z, 1.0f}};
                DoublewordVector4 rotation = {{0.0f, actor->homeRotation.vector.y, 0.0f, 1.0f}};
                x3_battleActorSetPosition(actor, &position.vector);
                x3_battleActorSetRotation(actor, &rotation.vector);
            }
        } else if ((attackSeq->tech->flags & 2) != 0) {
            DoublewordVector4 position = {{0.0f, attackSeq->attackActor->position.y, 40.0f, 1.0f}};
            DoublewordVector4 rotation = {{0.0f, attackSeq->attackActor->homeRotation.vector.y, 0.0f, 1.0f}};
            if (attackSeq->tech->kind == 4) {
                position.vector.y = 30.0f;
            }
            x3_xglVectorMulMat(&position.vector, matrix, &position.vector);
            x3_battleActorSetPosition(attackSeq->attackActor, &position.vector);
            x3_battleActorSetRotation(attackSeq->attackActor, &rotation.vector);
            for (i = 0; i < session->targetCount; i++) {
                BattleActor *actor = x3_roboBattleActorFindByUnit(session->targets[i].unit);
                DoublewordVector4 targetPosition = {
                    {actor->homePosition.x, position.vector.y, actor->homePosition.z, 1.0f}};
                DoublewordVector4 targetRotation = {{0.0f, actor->homeRotation.vector.y, 0.0f, 1.0f}};
                x3_battleActorSetPosition(actor, &targetPosition.vector);
                x3_battleActorSetRotation(actor, &targetRotation.vector);
            }
        }
    } else if ((attackSeq->tech->flags & 4) != 0) {
        for (i = 0; i < session->targetCount; i++) {
            BattleActor *actor = x3_roboBattleActorFindByUnit(session->targets[i].unit);
            DoublewordVector4 position = {{actor->position.x, actor->position.y, actor->position.z, 1.0f}};
            DoublewordVector4 rotation = {{0.0f, actor->homeRotation.vector.y, 0.0f, 1.0f}};
            if (attackSeq->tech->kind == 4) {
                actor->position.y = 30.0f;
            }
            x3_xglVectorMulMat(&position.vector, matrix, &position.vector);
            x3_battleActorSetPosition(actor, &position.vector);
            x3_battleActorSetRotation(actor, &rotation.vector);
        }
    } else if ((attackSeq->tech->flags & 1) != 0) {
        for (i = 0; i < session->targetCount; i++) {
            BattleActor *actor = x3_roboBattleActorFindByUnit(session->targets[i].unit);
            DoublewordVector4 position = {{actor->position.x, actor->position.y, actor->position.z, 1.0f}};
            DoublewordVector4 rotation = {{0.0f, actor->homeRotation.vector.y, 0.0f, 1.0f}};
            if (attackSeq->tech->kind == 4) {
                actor->position.y = 30.0f;
            }
            x3_xglVectorMulMat(&position.vector, matrix, &position.vector);
            x3_battleActorSetPosition(actor, &position.vector);
            x3_battleActorSetRotation(actor, &rotation.vector);
        }
    } else if ((attackSeq->tech->flags & 2) != 0) {
        DoublewordVector4 attackerPosition = {{0.0f, attackSeq->attackActor->position.y, 0.0f, 1.0f}};
        DoublewordVector4 attackerRotation = {{0.0f, attackSeq->attackActor->homeRotation.vector.y, 0.0f, 1.0f}};
        DoublewordVector4 requestPosition = {{0.0f, attackSeq->requestTarget->position.y, 0.0f, 1.0f}};
        DoublewordVector4 requestRotation = {{0.0f, attackSeq->requestTarget->homeRotation.vector.y, 0.0f, 1.0f}};
        f32 distance;

        if (fixedDistance != 0) {
            distance =
                attackSeq->attackActor->distanceMargin + ROBO_ACTOR_STATS(attackSeq->requestTarget)->percent / 100.0f;
            attackerPosition.vector.y = requestPosition.vector.y;
        } else {
            distance = ROBO_ACTOR_STATS(attackSeq->attackActor)->percent / 100.0f + attackSeq->moveDistance +
                       ROBO_ACTOR_STATS(attackSeq->requestTarget)->percent / 100.0f;
        }
        attackerPosition.vector.z = distance * 0.5f;
        requestPosition.vector.z = -distance * 0.5f;
        if (attackSeq->tech->kind == 4) {
            requestPosition.vector.y = 30.0f;
            attackerPosition.vector.y = 30.0f;
        }
        x3_xglVectorMulMat(&attackerPosition.vector, matrix, &attackerPosition.vector);
        x3_battleActorSetPosition(attackSeq->attackActor, &attackerPosition.vector);
        x3_battleActorSetRotation(attackSeq->attackActor, &attackerRotation.vector);
        x3_xglVectorMulMat(&requestPosition.vector, matrix, &requestPosition.vector);
        x3_battleActorSetPosition(attackSeq->requestTarget, &requestPosition.vector);
        x3_battleActorSetRotation(attackSeq->requestTarget, &requestRotation.vector);
    }
    attackSeq->keyRangeResetRequested = 1;
}

s32 x3_roboActorTableRelease(void) {
    CombatSession *actorTable;
    BattleActor *mainActor;
    CombatTarget *actorSlot;
    BattleActor *actor;
    BattleUnitSide *slotUnit;
    s32 loopCount;
    s32 actorCount;

    loopCount = 0;
    actorTable = x3_battleRecordBlockGet();
    mainActor = x3_roboBattleActorFindByUnit(actorTable->attackers[0].unit);
    x3_battleActorStateSet(mainActor, 1, 0, 0);
    x3_battleActorRequestSlotState(mainActor);
    actorCount = actorTable->targetCount;
    if (actorCount > 0) {
        actorSlot = actorTable->targets;
        do {
            slotUnit = actorSlot->unit;
            actorSlot += 1;
            loopCount += 1;
            actor = x3_roboBattleActorFindByUnit(slotUnit);
            x3_battleActorStateSet(actor, 1, 0, 0);
            x3_battleActorRequestSlotState(actor);
            actorCount = actorTable->targetCount;
            actorCount = loopCount < actorCount;
        } while (actorCount != 0);
    }
    return actorCount;
}

/* Only fetches the attack sequence block and does nothing with it; it deactivates nothing. */
void x3_roboAttackSeqPoll(void) {
    x3_roboAttackSeqGetState();
}


/* Plays one battle-record attack (idleFrames 0 to 30): at 0 it loads the entry's data files and sets the actors up, at
 * 10 and 20 it waits for the queued CD reads and the sound, at 30 it finishes the entry, applies the command to the
 * attacker, spawns the effect on every target with a handle and selects state 4. */
void x3_roboAttackSeqPlayActionEntry(void) {
    RoboAttackSeq *attackSeq;
    CombatSession *session;
    CombatCommand *actionEntry;
    CombatTarget *targetWalker;
    CombatTarget *targetCursor;
    BattleActor *actor;
    XcLoadCommand loadCommand;
    s32 dmaAddress;
    s32 i;

    attackSeq = x3_roboAttackSeqGetState();
    session = x3_battleRecordBlockGet();
    actionEntry = x3_battleSpecialEntryGet(attackSeq->actionEntryNumber);
    if (attackSeq->idleFrames == 0) {
        dmaAddress = attackSeq->actionEntryNumber;
        x3_xcBlockClear(&loadCommand);
        dmaAddress = dmaAddress + 0x30100AC;
        loadCommand.key = dmaAddress;
        loadCommand.buffer = x3_memWindowAt(X3_WIN_ACTION_MODEL);
        loadCommand.channel = 0;
        loadCommand.completionCallback = 0;
        loadCommand.callbackParam = 0;
        x3_xcLoadFile(&loadCommand);
        if (actionEntry->templateId != 0) {
            dmaAddress = x3_weaponModelFileKeyGet(actionEntry->templateId);
            x3_xcBlockClear(&loadCommand);
            loadCommand.key = dmaAddress;
            loadCommand.buffer = x3_memWindowAt(X3_WIN_ACTION_TEMPLATE);
            loadCommand.channel = 0;
            loadCommand.completionCallback = 0;
            loadCommand.callbackParam = 0;
            x3_xcLoadFile(&loadCommand);
        }
        x3_roboSoftResetAllowClear();
        x3_roboAttackSeqSetupFlags(attackSeq->attackActor, attackSeq->requestTarget, attackSeq->tech);
        x3_roboRecordShowActors();
        x3_roboAttackSeqPlaceActors(0);
        if (x3_battleActorIsStateActive(attackSeq->attackActor) == 0) {
            x3_battleActorStateSet(attackSeq->attackActor, 1, 0, 0);
        }
        x3_battleCameraShotSet(15, attackSeq->attackActor, attackSeq->requestTarget);
        attackSeq->idleFrames = 10;
    }
    if (attackSeq->idleFrames == 10) {
        if (x3_xglCdReadQueuedCount(0) == 0) {
            x3_battleActorAttachActionPayload(attackSeq->attackActor, attackSeq->actionEntryNumber);
            attackSeq->idleFrames = 20;
        }
    }
    if (attackSeq->idleFrames == 20) {
        if (x3_seReleaseIfReady() != 0) {
            attackSeq->idleFrames = 30;
        }
    }
    if (attackSeq->idleFrames != 30) {
        return;
    }
    x3_roboSoftResetAllowSet();
    x3_battleActorFinishEntry(attackSeq->attackActor);
    x3_publishEntryRecords();
    x3_battleEntryStartWithMode(attackSeq->attackName, attackSeq->attackActor, 0);
    x3_roboParamApplyId(attackSeq->attackActor, attackSeq->actionEntryNumber);
    x3_battleActorHandleCommand(attackSeq->attackActor, attackSeq->tech);
    if (actionEntry->templateId != 0) {
        x3_roboActorMountWeapon(attackSeq->attackActor, 3);
    }
    attackSeq->startRequested = 0;
    x3_battleActorStateSet(attackSeq->attackActor, 27, 0, 0);
    x3_battleActorRequestSlotState(attackSeq->attackActor);
    i = 0;
    if (session->targetCount > 0) {
        targetWalker = session->targets;
        targetCursor = session->targets;
        do {
            actor = x3_roboBattleActorFindByUnit(targetCursor->unit);
            if (x3_battleActorHasUnitHandle(actor) != 0) {
                x3_battleActorStateSet(actor, 1, 0, 0);
                x3_battleActorRequestSlotState(actor);
                x3_roboAttackSpawnEffect(attackSeq->attackActor, actor, attackSeq->tech, targetWalker);
            }
            targetWalker++;
            targetCursor++;
            i++;
        } while (i < session->targetCount);
    }
    x3_roboAttackSeqSelectState(4, 0, x3_gRoboSourceFile, 1262);
}


/* Second start stage of the attack (idleFrames 0 to 30): at 0 it announces the attack and loads the attacker's action
 * model, at 10 and 20 it waits for the queued CD reads and the sound, at 30 it sets up the flags, spawns the effects on
 * the targets with a handle and selects state 6 for a command of kind 3 with id 26, else state 4. */
void x3_roboAttackSeqStartEffects(void) {
    RoboAttackSeq *attackSeq;
    CombatSession *combatSession;
    BattleCombatant *firstAttacker;
    BattleActor *targetActor;
    s32 i;

    attackSeq = x3_roboAttackSeqGetState();
    x3_battleItemRecordGet(attackSeq->attackActor->commandTargetIndex);
    if (attackSeq->idleFrames == 0) {
        x3_battleCameraShotSet(0x13, attackSeq->attackActor,
                            x3_roboBattleUnitGet(attackSeq->attackActor->secondarySlot, x3_gRoboSourceFile, 0x4FB));
        x3_battleEntryStartWithMode(attackSeq->attackName, attackSeq->attackActor, 0);
        x3_battleActorStateSet(attackSeq->attackActor, 5, 0, 0);
        x3_actionModelLoad(4, attackSeq->attackActor->commandTargetIndex);
        x3_roboSoftResetAllowClear();
        attackSeq->idleFrames = 10;
    }
    if (attackSeq->idleFrames == 10) {
        if (x3_xglCdReadQueuedCount(0) == 0) {
            x3_roboExtEffectPayloadLoad();
            attackSeq->idleFrames = 20;
        }
    }
    if (attackSeq->idleFrames == 20) {
        if (x3_seReleaseIfReady() != 0) {
            attackSeq->idleFrames = 30;
        }
    }
    if (attackSeq->idleFrames == 30 && x3_battleActorIsStateActive(attackSeq->attackActor) != 0) {
        combatSession = x3_battleRecordBlockGet();
        x3_roboSoftResetAllowSet();
        x3_roboAttackSeqSetupFlags(attackSeq->attackActor, attackSeq->requestTarget, attackSeq->tech);
        x3_roboAttackSeqPlaceActors(0);
        if (attackSeq->tech->flags & 8) {
            x3_battleCameraShotSet(0x15, attackSeq->attackActor,
                                x3_roboBattleUnitGet(attackSeq->attackActor->secondarySlot, x3_gRoboSourceFile, 0x527));
        } else {
            x3_battleCameraShotSet(0x14, attackSeq->attackActor,
                                x3_roboBattleUnitGet(attackSeq->attackActor->secondarySlot, x3_gRoboSourceFile, 0x529));
        }
        attackSeq->startRequested = 0;
        x3_battleActorHandleCommand(attackSeq->attackActor, attackSeq->tech);
        for (i = 0; i < combatSession->targetCount; i++) {
            targetActor = x3_roboBattleActorFindByUnit(combatSession->targets[i].unit);
            if (x3_battleActorHasUnitHandle(targetActor) != 0) {
                x3_roboAttackSpawnEffect(attackSeq->attackActor, targetActor, attackSeq->tech, &combatSession->targets[i]);
            }
        }
        firstAttacker = &combatSession->attackers[0];
        if (firstAttacker->command->kind == 3 && firstAttacker->commandId == 26) {
            x3_roboAttackSeqSelectState(6, 0, x3_gRoboSourceFile, 0x53E);
        } else {
            x3_roboAttackSeqSelectState(4, 0, x3_gRoboSourceFile, 0x540);
        }
    }
}

#include "vu0_macro.h"

/* Declarations of functions of other files that have no header yet. */

void x3_moveScriptEndAttack(MoveScriptPlayer *pPl);
s32 x3_moveScriptIsAttackEndDue(MoveScriptPlayer *pPl);
s32 x3_faceCutInIsFinished(s32 cutInNumber, s32 timerLimit);

/* Drives the attack's motion stages (idleFrames 0 to 0x32, then the swapped stages 0x64 to 0x12C): it starts the
 * attacker's move script, waits for the motion and the script end, and at 0x32 sets the attacker's state from the
 * tech's code, applies the command, spawns the effects on the targets and selects state 4 (or starts the next round).
 */
void x3_roboAttackSeqUpdateMotion(void) {
    RoboAttackSeq *attackSeq;
    CombatSession *combatSession;
    BattleActor *targetActor;
    s32 motionPhase;
    CombatTarget *targetCursor;
    s32 i;
    s32 attackFlags;

    attackSeq = x3_roboAttackSeqGetState();
    if (attackSeq->idleFrames == 0) {
        x3_roboAttackSeqSetupFlags(attackSeq->attackActor, attackSeq->requestTarget, attackSeq->tech);
        x3_battleEntryStartWithMode(attackSeq->attackName, attackSeq->attackActor, 0);
        if ((attackSeq->tech->flags & 0xD) != 0) {
            attackSeq->idleFrames = 0x32;
            x3_roboAttackSeqPlaceActors(0);
            x3_roboActorTableRelease();
        } else {
            x3_roboAttackSeqPlaceActors(attackSeq->attackFlags & 0x4);
            attackFlags = attackSeq->attackFlags;
            if ((attackFlags & 0x1) == 0) {
                if ((attackFlags & 0x4) != 0) {
                    attackSeq->idleFrames = 0x32;
                } else {
                    if (attackSeq->moveSelectBit3 != 0) {
                        x3_battleCameraShotSet(0x6, attackSeq->attackActor, attackSeq->requestTarget);
                    } else {
                        x3_battleCameraShotSet(0x4, attackSeq->attackActor, attackSeq->requestTarget);
                    }
                    if (attackSeq->unk_20 != 0) {
                        x3_battleActorStateSet(attackSeq->attackActor, 0x6, 0, 0);
                        x3_battleActorRequestSlotState(attackSeq->attackActor);
                        attackSeq->idleFrames = 0x9;
                    } else {
                        x3_roboActorTableRelease();
                        x3_roboAttackSeqStartAttackerScript();
                        attackSeq->idleFrames = 0xB;
                    }
                }
            } else {
                if ((attackFlags & 0x4) != 0) {
                    x3_battleCameraShotSet(0x3, attackSeq->attackActor, attackSeq->requestTarget);
                } else if (attackSeq->moveSelectBit3 != 0) {
                    x3_battleCameraShotSet(0x5, attackSeq->attackActor, attackSeq->requestTarget);
                } else {
                    x3_battleCameraShotSet(0x2, attackSeq->attackActor, attackSeq->requestTarget);
                }
                x3_battleActorStateSet(attackSeq->attackActor, 0x1, 0, 0);
                x3_battleActorRequestSlotState(attackSeq->attackActor);
                x3_roboActorTableRelease();
                x3_roboAttackSeqStartAttackerScript();
                attackSeq->idleFrames = 0xB;
            }
        }
    }
    if (attackSeq->idleFrames == 0x9) {
        if (attackSeq->attackActor->motionEnded != 0) {
            x3_roboAttackSeqStartAttackerScript();
            attackSeq->idleFrames = 0xB;
        }
    }
    if (attackSeq->idleFrames == 0xB) {
        if (x3_moveScriptIsAttackEndDue(&attackSeq->attackActor->moveScript)) {
            x3_moveScriptEndAttack(&attackSeq->attackActor->moveScript);
            attackSeq->idleFrames = 0x32;
        }
    }
    if (attackSeq->idleFrames == 0x64) {
        x3_roboAttackSeqStartSwappedFlagsTwo();
        x3_battleCameraShotSet(0x9, attackSeq->attackActor, attackSeq->requestTarget);
        attackSeq->idleFrames = 0x12C;
    }
    if (attackSeq->idleFrames == 0xC8) {
        x3_roboAttackSeqStartSwappedFlagsOne();
        x3_battleCameraShotSet(0x9, attackSeq->attackActor, attackSeq->requestTarget);
        attackSeq->idleFrames = 0x12C;
    }
    if (attackSeq->idleFrames == 0x12C) {
        if (x3_filterCutInIdle()) {
            attackSeq->idleFrames = 0x32;
        }
    }
    if (attackSeq->idleFrames != 0x32) {
        return;
    }
    combatSession = x3_battleRecordBlockGet();
    attackSeq->startRequested = 0;
    if ((attackSeq->tech->flags & 0x8) != 0) {
        x3_battleCameraShotSet(0xB, attackSeq->attackActor, attackSeq->requestTarget);
        x3_battleActorStateSet(attackSeq->attackActor, attackSeq->tech->code, 0, 0);
    } else if ((attackSeq->attackFlags & 0x1) == 0) {
        x3_battleCameraShotSet(0x9, attackSeq->attackActor, attackSeq->requestTarget);
        x3_battleActorStateSet(attackSeq->attackActor, attackSeq->tech->code - 7, 0, 0);
        x3_battleActorRequestSlotState(attackSeq->requestTarget);
    } else {
        motionPhase = attackSeq->tech->code;
        attackSeq->attackActor->facesScriptTarget = 1;
        if (x3_roboActorsHaveHeightGap(attackSeq->attackActor, attackSeq->requestTarget)) {
            x3_battleCameraShotSet(0x8, attackSeq->attackActor, attackSeq->requestTarget);
        }
        x3_battleActorStateSet(attackSeq->attackActor, motionPhase, 0, 0);
    }
    i = 0;
    x3_battleActorHandleCommand(attackSeq->attackActor, attackSeq->tech);
    if (combatSession->targetCount > 0) {
        targetCursor = combatSession->targets;
        for (; i < combatSession->targetCount; i++) {
            targetActor = x3_roboBattleActorFindByUnit(targetCursor->unit);
            if (x3_battleActorHasUnitHandle(targetActor)) {
                x3_roboAttackSpawnEffect(attackSeq->attackActor, targetActor, attackSeq->tech, &combatSession->targets[i]);
            }
            targetCursor++;
        }
    }
    if (attackSeq->attackerCurrent > 0) {
        x3_roboAttackSeqStart(attackSeq->attackers[attackSeq->attackerCurrent - 1]);
    }
    x3_roboAttackSeqSelectState(0x4, 0, x3_gRoboSourceFile, 0x611);
}


/* Runs the target stages of the attack: idleFrames 0 waits for the request target's script, 5 for its move script to
 * end, and 10 starts each target's move script, combination attack or dead sequence, then waits for the start and
 * selects state 3 or 0. */
void x3_roboAttackSeqUpdateTargets(void) {
    RoboAttackSeq *attackSeq;
    CombatSession *record;
    BattleActor *attackActor;
    BattleActor *targetActor;
    BattleActor *requestTargetActor;
    BattleStats *unitBattleStats;
    u64 attackerMotionFlags;
    u64 targetMotionFlags;
    u64 requestMotionFlags;
    s32 i;
    s32 suspended;
    s32 exhausted;
    s32 category;
    s32 enabled;
    s32 targetHp;
    struct XenoActor *actorMotion;

    attackSeq = x3_roboAttackSeqGetState();
    attackActor = attackSeq->attackActor;
    actorMotion = 0;
    if (attackActor->battleUnit != 0) {
        actorMotion = attackActor->battleUnit->motionActor;
    }
    attackerMotionFlags = (u32)x3_sefActorFlagsGet(actorMotion);
    suspended = 0;
    record = x3_battleRecordBlockGet();
    exhausted = x3_queueIsExhausted(attackSeq->attackers[0]);

    if (attackSeq->idleFrames == 0) {
        if (attackSeq->targetScriptPending != 0) {
            requestMotionFlags = (u32)x3_sefActorFlagsGet(
                attackSeq->requestTarget->battleUnit != 0 ? attackSeq->requestTarget->battleUnit->motionActor : 0);
            if ((requestMotionFlags & 0x40000000) != 0) {
                attackSeq->targetScriptPending = 0;
                x3_roboAttackSeqResetPending();
                x3_roboAttackSeqApplyParams();
                attackSeq->idleFrames = 5;
            }
        } else {
            attackSeq->idleFrames = 10;
        }
    }
    if (attackSeq->idleFrames == 5) {
        requestTargetActor = attackSeq->requestTarget;
        if (x3_moveScriptIsEnable(&requestTargetActor->moveScript) != 0) {
            if (x3_moveScriptIsFinished(&requestTargetActor->moveScript) != 0) {
                x3_filterCutInStart();
                x3_roboAttackSeqSelectState(3, 200, x3_gRoboSourceFile, 0x63e);
            }
        }
    }
    if (attackSeq->idleFrames == 10) {
        if ((attackerMotionFlags & 2) != 0) {
            attackSeq->startRequested = 1;
        }
        for (i = 0; i < record->targetCount; i++) {
            struct XenoActor *targetMotion;
            targetActor = x3_roboBattleActorFindByUnit(record->targets[i].unit);
            if (x3_battleActorHasUnitHandle(targetActor) == 0) {
                continue;
            }
            targetMotion = 0;
            if (targetActor->battleUnit != 0) {
                targetMotion = targetActor->battleUnit->motionActor;
            }
            targetMotionFlags = (u32)x3_sefActorFlagsGet(targetMotion);
            if ((targetMotionFlags & 0x20000000) != 0) {
                x3_soundSlotAlternateStart();
            }
            enabled = x3_moveScriptIsEnable(&targetActor->moveScript);
            if (enabled != 0 && x3_moveScriptIsFinished(&targetActor->moveScript) == 0) {
                suspended = 1;
                continue;
            }
            if (enabled == 0) {
                if ((targetMotionFlags & 0x40000000) != 0) {
                    if ((attackSeq->tech->flags & 8) != 0) {
                        x3_roboAttackSeqStartMoveScript(targetActor, 9);
                    } else {
                        category = x3_moveScriptCategoryGet(attackSeq->categoryBit);
                        x3_roboAttackSeqStartMoveScript(targetActor, category);
                        attackSeq->combinationState = 1;
                    }
                    x3_requestOwnerMode4(targetActor);
                    x3_roboAttackSeqResetPending();
                    continue;
                }
                if ((s32)(targetMotionFlags & 1) == 0) {
                    continue;
                }
                x3_roboAttackSeqApplyHit(targetActor, &record->targets[i]);
                if (targetActor->hitReactFlag != 0) {
                    unitBattleStats = 0;
                    if (targetActor->battleUnit != 0) {
                        unitBattleStats = targetActor->battleUnit->stats;
                    }
                    targetHp = unitBattleStats->hp;
                    if (targetHp == 0) {
                        if (attackSeq->tech->kind == 4) {
                            x3_notifyOwnerHandle(targetActor);
                        }
                        attackSeq->attackStartPending = 0;
                        x3_roboDeadseqStart(targetActor);
                        if (exhausted == 0) {
                            if (x3_roboAttackSeqRetargetPlayer(attackSeq->attackers[0]) == 0) {
                                x3_roboAttackSeqResetPending();
                            }
                        }
                    } else {
                        x3_roboAttackSeqUpdateCombination();
                    }
                }
            }
        }
        if (attackSeq->attackStartPending != 0) {
            if (attackSeq->startRequested != 0) {
                attackSeq->attackStartPending = 0;
                x3_roboAttackSeqResetPending();
                x3_filterCutInStart();
                x3_roboAttackSeqSelectState(3, 100, x3_gRoboSourceFile, 0x6a2);
                return;
            }
        } else if (suspended == 0) {
            if (attackSeq->startRequested != 0 && attackSeq->startDelayFrames > 0) {
                attackSeq->startDelayFrames = attackSeq->startDelayFrames - 1;
            }
            if (x3_roboAttackSeqIsStartReady() != 0) {
                x3_roboAttackSeqSetState(attackSeq->attackers[0], attackSeq->tech->kind != 0);
                x3_roboAttackSeqSelectState(0, 0, x3_gRoboSourceFile, 0x6b7);
                return;
            }
        }
    }
}

s32 x3_roboAttackSeqIsStartReady(void) {
    RoboAttackSeq *attackSeq;
    attackSeq = x3_roboAttackSeqGetState();
    if (attackSeq->startRequested != 0 && attackSeq->startDelayFrames <= 0 && x3_faceCutInsAllFree() != 0) {
        return 1;
    }
    return 0;
}

s32 x3_padPressedAll(PadRecord *pad, s32 buttons);
void x3_analysisPanelSetEnable(s32 enableCursor);

/* The analysis state of the attack sequence (as_state_analyze): waits for the start motion and some idle frames, then
 * for a Circle or Cross press that requests the start, then selects state 1. */
void x3_roboAttackSeqUpdateAnalyze(void) {
    PadRecord *padPort;
    s32 idleFrame;
    struct XenoActor *motionActor;
    RoboAttackSeq *attackSeq;
    BattleUnitSide *attackUnit;

    attackSeq = x3_roboAttackSeqGetState();
    idleFrame = attackSeq->idleFrames;
    if (idleFrame == 0) {
        attackUnit = attackSeq->attackActor->battleUnit;
        motionActor = 0;
        if (attackUnit != 0) {
            motionActor = attackUnit->motionActor;
        }
        if (x3_sefActorFlagsGet(motionActor) & 2) {
            x3_analysisPanelSetEnable(1);
            attackSeq->idleFrames += 1;
        }
    } else if (idleFrame < ROBO_IDLE_INPUT_FRAMES) {
        attackSeq->idleFrames = idleFrame + 1;
    } else {
        padPort = x3_padGetPortData(0);
        if ((x3_padPressedAll(padPort, PAD_CIRCLE) != 0) || (x3_padPressedAll(padPort, PAD_CROSS) != 0)) {
            attackSeq->startRequested = 1;
        }
    }
    if (attackSeq->startRequested == 0) {
        return;
    }
    x3_analysisPanelSetEnable(0);
    x3_roboAttackSeqSetState(attackSeq->attackers[0], 1);
    x3_roboAttackSeqSelectState(0, 0, x3_gRoboSourceFile, 0x6E4);
}

/* Starts the next round of the attack (idleFrames 10 once the sound slot is free): the round's attacker takes over the
 * attack, is placed at pi/3 from the previous attacker's facing and turned to face the request target, then its attack
 * starts (message 13 when the tech has flag 0x20, else 12). */
void x3_roboAttackSeqStartNextRound(void) {
    RoboAttackSeq *attackSeq;
    s32 randomFlag;
    BattleActor *roundActor;
    BattleActor *previousAttacker;
    BattleStats *attackerBattleStats;
    BattleStats *requestTargetBattleStats;
    DoublewordVector4 rotation;
    DoublewordVector4 startPosition;
    DoublewordVector4 attackOffset;
    float flankAngle;
    float homogeneousW;
    float distance;
    float selfRate;
    float otherRate;

    attackSeq = x3_roboAttackSeqGetState();
    if (attackSeq->idleFrames == 0) {
        randomFlag = x3_xglSRand() & 1;
        x3_roboFaceCutInStart(attackSeq->attackers[attackSeq->attackerCurrent + 1], randomFlag);
        attackSeq->idleFrames = 10;
    }
    if (attackSeq->idleFrames != 10) {
        return;
    }
    if (x3_faceCutInIsFinished(0, 20) == 0) {
        return;
    }
    flankAngle = 1.0471976f;
    attackOffset.words[0] = ((DoublewordVector4 *)x3_gRoboAttackSeqOffsetVector)->words[0];
    attackOffset.words[1] = ((DoublewordVector4 *)x3_gRoboAttackSeqOffsetVector)->words[1];
    if (attackSeq->attackerCurrent + 1 >= attackSeq->attackerCount) {
        x3_assertFailed(x3_gRoboAttackSeqAttackerCountAssertText, x3_gRoboSourceFile, 1789);
    }
    previousAttacker = attackSeq->attackActor;
    /* kept: the doubleword view of homePosition; a plain Vector4 store compiles differently. */
    ((DoublewordVector4 *)&previousAttacker->homePosition)->vector.y = previousAttacker->position.y;
    attackSeq->attackerCurrent++;
    roundActor = attackSeq->attackers[attackSeq->attackerCurrent];
    attackSeq->attackActor = roundActor;
    attackSeq->tech = x3_roboTechGet(x3_queueGetTechNumber(attackSeq->attackActor, x3_roboCommandWeaponFirstGet(roundActor)));
    x3_combatSessionBeginCommand(attackSeq->attackActor, attackSeq->tech, 0);
    x3_roboRecordAddActor(attackSeq->requestTarget);
    x3_battleActorStateReset(attackSeq->attackActor, &attackSeq->requestTarget->position);
    x3_battleActorStateReset(attackSeq->requestTarget, &attackSeq->attackActor->position);
    x3_roboRecordApplyActors();
    attackSeq->moveSelectBit1 = 1;
    x3_roboAttackSeqSetupFlags(attackSeq->attackActor, attackSeq->requestTarget, attackSeq->tech);
    x3_xglVectorLookRotation(&rotation.vector, &attackSeq->attackActor->position, &attackSeq->requestTarget->position);
    if (x3_xglWrapAngleSigned(rotation.vector.y) < 0.0f) {
        flankAngle = -flankAngle;
    }
    x3_xglMatrixStackUnit();
    x3_xglMatrixStackRotY(rotation.vector.y + flankAngle);
    x3_xglMatrixStackMulVector(&attackOffset.vector, &attackOffset.vector);
    Vu0AddVectorXYZ(&startPosition.vector, &attackSeq->attackActor->position, &attackOffset.vector);
    homogeneousW = 1.0f;
    startPosition.vector.w = homogeneousW;
    x3_xglVectorLookRotation(&rotation.vector, &startPosition.vector, &attackSeq->requestTarget->position);
    rotation.vector.z = 0.0f;
    rotation.vector.x = 0.0f;
    rotation.vector.w = homogeneousW;
    distance = x3_xglPointLengthXZ(&startPosition.vector, &attackSeq->requestTarget->position);
    attackerBattleStats = attackSeq->attackActor->battleUnit != 0 ? attackSeq->attackActor->battleUnit->stats : 0;
    selfRate = (float)attackerBattleStats->percent / 100.0f;
    requestTargetBattleStats =
        attackSeq->requestTarget->battleUnit != 0 ? attackSeq->requestTarget->battleUnit->stats : 0;
    otherRate = (float)requestTargetBattleStats->percent / 100.0f;
    attackSeq->moveDistance = distance - (selfRate + otherRate);
    x3_battleActorSetPosition(attackSeq->attackActor, &startPosition.vector);
    x3_battleActorSetRotation(attackSeq->attackActor, &rotation.vector);
    x3_battleActorApplyModeFlags(attackSeq->attackActor, 3);
    attackSeq->attackActor->alpha = 0.0f;
    x3_battleActorStateSet(attackSeq->attackActor, 1, 0, 0);
    x3_battleActorRequestSlotState(attackSeq->attackActor);
    x3_roboAttackSeqStartAttackerScript();
    if (attackSeq->tech->flags & 0x20) {
        x3_battleCameraShotSet(13, attackSeq->attackActor, attackSeq->requestTarget);
    } else {
        x3_battleCameraShotSet(12, attackSeq->attackActor, attackSeq->requestTarget);
    }
    x3_roboAttackSeqSelectState(3, 11, x3_gRoboSourceFile, 1854);
}

/* The states of the attack sequence, indexed by stateIndex. */
/* Selects the handler of stateIndex, falling back to entry 0; file and line are unused. The entries are copied member
 * by member: a struct assignment compiles to unaligned doubleword moves (46 words instead of 39). */
void x3_roboAttackSeqSelectState(s32 stateIndex, s32 idleFrameValue, const char *file, s32 line) {
    extern const RoboAttackSeqHandler x3_gRoboAttackSeqStates[ROBO_ATTACK_SEQ_STATE_COUNT];
    RoboAttackSeq *attackSeq;
    s32 i;

    attackSeq = x3_roboAttackSeqGetState();
    x3_roboEmptyCallback();
    attackSeq->idleFrames = idleFrameValue;
    attackSeq->handler.callback = x3_gRoboAttackSeqStates[0].callback;
    attackSeq->handler.name = x3_gRoboAttackSeqStates[0].name;
    for (i = 1; i < ROBO_ATTACK_SEQ_STATE_COUNT; i++) {
        if (x3_gRoboAttackSeqStates[i].callback == x3_gRoboAttackSeqStates[stateIndex].callback) {
            attackSeq->handler.callback = x3_gRoboAttackSeqStates[i].callback;
            attackSeq->handler.name = x3_gRoboAttackSeqStates[i].name;
            break;
        }
    }
}

void x3_battleEpAddClamped(BattleActor *actor, s32 delta);
extern const char x3_gRoboAttackSeqTrgInfoFormat[];

/* Submits a queued command to the attack sequence: stores the attack kind, name, tech and actors, builds the attacker
 * list (the actor, then up to three player units), subtracts the attacker's EP cost, adds its gauge, records the
 * targets chosen by the tech's flags and selects the attack state by the tech's kind (0 -> 3, 3 -> 2, 4 -> 1). */
void x3_roboCommandSubmit(s32 attackKind, BattleActor *actor, BattleActor *target, CombatCommand *tech, const char *name,
                       s32 commandId, s32 actionEntryNumber, s32 queueAtStart, s32 moveSelectBit3) {
    RoboAttackSeq *attackSeq;
    s32 enemyFlag;
    CombatSession *recordBlock;
    s32 i;
    s32 attackerSlot;
    s32 isPlayer;
    BattleActor *slotActor;

    attackSeq = x3_roboAttackSeqGetState();
    enemyFlag = x3_roboCurrentIsEnemy(actor);
    recordBlock = x3_battleRecordBlockGet();
    attackSeq->unk_1C = attackKind;
    attackSeq->attackPhase = 1;
    isPlayer = x3_roboCurrentIsPlayer(actor);
    attackSeq->unk_20 = queueAtStart;
    attackSeq->actionEntryNumber = actionEntryNumber;
    attackSeq->combinationState = isPlayer == 0;
    attackSeq->startDelayFrames = 0;
    attackSeq->attackName = name;
    attackSeq->moveSelectBit3 = moveSelectBit3;
    recordBlock->phase = 0;
    attackSeq->startRequested = 0;
    attackSeq->attackActor = actor;
    attackSeq->requestTarget = target;
    attackSeq->tech = tech;
    attackSeq->moveSelectBit1 = 0;
    x3_vectorRowsZero(&target->vectorRows);
    x3_roboBattleClearMode();
    attackSeq->attackerCurrent = 0;
    attackSeq->attackerCount = 0;
    attackerSlot = attackSeq->attackerCount;
    attackSeq->attackers[attackerSlot] = attackSeq->attackActor;
    attackSeq->attackerCount = attackerSlot + 1;
    if (x3_roboCurrentIsPlayer(attackSeq->attackActor) != 0) {
        for (i = 0; i < ROBO_BATTLE_PLAYER_COUNT; i++) {
            slotActor = x3_roboBattleUnitGet(i, x3_gRoboSourceFile, 1949);
            if (attackSeq->attackerCount >= 3) {
                break;
            }
            if (attackSeq->attackActor != slotActor && x3_battleActorHasUnitHandle(slotActor) != 0) {
                attackSeq->attackers[attackSeq->attackerCount] = slotActor;
                attackSeq->attackerCount += 1;
            }
        }
    }
    x3_battleEpAddClamped(attackSeq->attackActor, -x3_roboTechEnCost(attackSeq->attackActor, attackSeq->tech));
    x3_roboParamAddDelay(attackSeq->attackActor, attackSeq->tech->unk_0E & 0xf);
    x3_publishEntryRecords();
    x3_combatSessionBeginCommand(actor, tech, commandId);
    if ((tech->flagsHalfword & 0xa) == 0xa) {
        for (i = 0; i < ROBO_BATTLE_UNIT_COUNT; i++) {
            slotActor = x3_roboBattleUnitGet(i, x3_gRoboSourceFile, 1972);
            if (x3_battleActorHasUnitHandle(slotActor) != 0 && enemyFlag != x3_roboCurrentIsEnemy(slotActor)) {
                x3_roboRecordAddActor(slotActor);
            }
        }
    } else if ((tech->flags & 0x8) != 0 && (tech->flags & 0x1) != 0) {
        for (i = 0; i < ROBO_BATTLE_UNIT_COUNT; i++) {
            slotActor = x3_roboBattleUnitGet(i, x3_gRoboSourceFile, 1982);
            if (x3_battleActorHasUnitHandle(slotActor) != 0 && enemyFlag == x3_roboCurrentIsEnemy(slotActor)) {
                x3_roboRecordAddActor(slotActor);
            }
        }
    } else if ((tech->flags & 0x2) != 0 || (tech->flags & 0x1) != 0) {
        x3_roboRecordAddActor(target);
    } else if ((tech->flags & 0x4) != 0) {
        x3_roboRecordAddActor(actor);
    } else {
        x3_assertFailedWithFormat(x3_gRoboAttackSeqZeroText, x3_gRoboSourceFile, 2002, x3_gRoboAttackSeqTrgInfoFormat, tech->flags);
    }
    x3_roboRecordApplyActors();
    if (tech->kind == 0) {
        if ((tech->flags & 0x2) != 0) {
            x3_roboFacingOffsetSet(x3_roboBattleStateBlockGet(), actor, target);
        } else {
            x3_roboFacingOffsetClear(x3_roboBattleStateBlockGet());
        }
        x3_roboAttackSeqSelectState(3, 0, x3_gRoboSourceFile, 2017);
    } else if (tech->kind == 3) {
        x3_roboFacingOffsetClear(x3_roboBattleStateBlockGet());
        x3_roboAttackSeqSelectState(2, 0, x3_gRoboSourceFile, 2023);
    } else if (tech->kind == 4) {
        x3_roboFacingOffsetClear(x3_roboBattleStateBlockGet());
        x3_roboAttackSeqSelectState(1, 0, x3_gRoboSourceFile, 2029);
    }
}

void x3_roboRecordShowActors(void) {
    RoboAttackSeq *attackSeq;
    CombatSession *recordBlock;
    BattleActor *mainActor;
    BattleActor *actor;
    s32 i;

    attackSeq = x3_roboAttackSeqGetState();
    recordBlock = x3_battleRecordBlockGet();
    mainActor = x3_roboBattleActorFindByUnit(recordBlock->attackers[0].unit);
    for (i = 0; i < ROBO_BATTLE_UNIT_COUNT; i++) {
        actor = x3_roboBattleUnitGet(i, x3_gRoboSourceFile, 0x7FC);
        if (x3_battleActorHasUnitHandle(actor) != 0) {
            x3_battleActorHide(actor);
        }
    }
    x3_battleActorApplyModeFlags(mainActor, 3);
    x3_battleActorStateReset(mainActor, &attackSeq->requestTarget->position);
    for (i = 0; i < recordBlock->targetCount; i++) {
        actor = x3_roboBattleActorFindByUnit(recordBlock->targets[i].unit);
        x3_battleActorApplyModeFlags(actor, 3);
        x3_battleActorStateReset(actor, &mainActor->position);
    }
}

extern const char x3_gRoboAttackSeqStateDeactiveName[];
extern const char x3_gRoboAttackSeqStateSpecialLoadingName[];
extern const char x3_gRoboAttackSeqStateItemLoadingName[];
extern const char x3_gRoboAttackSeqStateAttackStartName[];
extern const char x3_gRoboAttackSeqStateAttackHitName[];
extern const char x3_gRoboAttackSeqStateCombinationStartName[];
extern const char x3_gRoboAttackSeqStateAnalyzeName[];

const RoboAttackSeqHandler x3_gRoboAttackSeqStates[ROBO_ATTACK_SEQ_STATE_COUNT] = {
    {x3_roboAttackSeqPoll, x3_gRoboAttackSeqStateDeactiveName},
    {x3_roboAttackSeqPlayActionEntry, x3_gRoboAttackSeqStateSpecialLoadingName},
    {x3_roboAttackSeqStartEffects, x3_gRoboAttackSeqStateItemLoadingName},
    {x3_roboAttackSeqUpdateMotion, x3_gRoboAttackSeqStateAttackStartName},
    {x3_roboAttackSeqUpdateTargets, x3_gRoboAttackSeqStateAttackHitName},
    {x3_roboAttackSeqStartNextRound, x3_gRoboAttackSeqStateCombinationStartName},
    {x3_roboAttackSeqUpdateAnalyze, x3_gRoboAttackSeqStateAnalyzeName},
};

const char x3_gRoboAttackSeqStateAnalyzeName[24] = "as_state_analyze";

const char x3_gRoboAttackSeqStateCombinationStartName[32] = "as_state_combination_start";

const char x3_gRoboAttackSeqStateAttackHitName[24] = "as_state_attack_hit";

const char x3_gRoboAttackSeqStateAttackStartName[24] = "as_state_attack_start";

const char x3_gRoboAttackSeqStateItemLoadingName[24] = "as_state_item_loading";

const char x3_gRoboAttackSeqStateSpecialLoadingName[32] = "as_state_special_loading";

const char x3_gRoboAttackSeqStateDeactiveName[24] = "as_state_deactive";

const char x3_gRoboAttackSeqTrgInfoFormat[16] = "trgInfo 0x%X";

/* Starts the attack actor's move script towards the request target, over the attack's move distance plus the actor's
 * stats percent / 100 less its distanceMargin; a failed start is reported with the assert printer. */
void x3_roboAttackSeqStartAttackerScript(void) {
    RoboAttackSeq *attackSeq;
    MoveScriptParam moveParam;
    s32 selectFlags;
    s32 oddUnit;

    attackSeq = x3_roboAttackSeqGetState();
    if (attackSeq->attackActor == 0) {
        x3_assertFailed("pAS->pAttacker", x3_gRoboSourceFile, 0x817);
    }
    if (attackSeq->requestTarget == 0) {
        x3_assertFailed("pAS->pDefender", x3_gRoboSourceFile, 0x818);
    }
    x3_battleActorStateReset(attackSeq->attackActor, &attackSeq->requestTarget->position);
    /* The separate oddUnit local is a codegen device: selectFlags = (roboSpecialFlagsGet() & 1) != 0 loads
     * moveSelectBit1 and moveSelectBit3 later (6 words differ). */
    oddUnit = x3_roboSpecialFlagsGet() & 1;
    selectFlags = oddUnit != 0;
    if (attackSeq->moveSelectBit1 != 0) {
        selectFlags |= MVS_SELECT_BIT_1;
    }
    if (attackSeq->moveSelectBit3 != 0) {
        selectFlags |= MVS_SELECT_BIT_3;
    }
    /* The category and distance are written as arguments: with both in locals 9 words differ. */
    x3_moveScriptParamInit(&moveParam, x3_moveScriptCategoryGet(attackSeq->attackFlags), selectFlags,
                        &attackSeq->attackActor->position, &attackSeq->requestTarget->position,
                        ROBO_ACTOR_STATS(attackSeq->attackActor)->percent / 100.0f + attackSeq->moveDistance -
                            attackSeq->attackActor->distanceMargin);
    if (x3_moveScriptStart(&attackSeq->attackActor->moveScript, &moveParam) == 0) {
        /* JP: bSuccess攻撃行動の検索に失敗 %s cate:%d flag:0x%X
         * EN: bSuccess: attack action search failed %s cate:%d flag:0x%X */
        x3_assertFailedWithFormat(
            "bSuccess", x3_gRoboSourceFile, 0x830,
            "\271\266\267\342\271\324\306\260\244\316\270\241\272\367\244\313\274\272\307\324 %s cate:%d flag:0x%X",
            attackSeq->attackName, moveParam.category, attackSeq->attackFlags);
    }
}

/* Builds the move script parameters for the attack on targetActor (from the target's position to the attacking
 * actor's) and starts the target's move script; a failed start is reported with the assert printer. */
void x3_roboAttackSeqStartMoveScript(BattleActor *targetActor, s32 category) {
    RoboAttackSeq *attackSeq;
    MoveScriptParam moveParam;

    attackSeq = x3_roboAttackSeqGetState();
    if (attackSeq->attackActor == 0) {
        x3_assertFailed("pAS->pAttacker", x3_gRoboSourceFile, 0x83B);
    }
    if (targetActor == 0) {
        x3_assertFailed("pDefender", x3_gRoboSourceFile, 0x83C);
    }
    x3_battleActorStateReset(targetActor, &attackSeq->attackActor->position);
    x3_moveScriptParamInit(&moveParam, category, x3_roboSpecialFlagsGet() & 1, &targetActor->position,
                        &attackSeq->attackActor->position, attackSeq->moveDistance);
    if (x3_moveScriptStart(&targetActor->moveScript, &moveParam) == 0) {
        /* JP: bSuccess回避行動の検索に失敗 %s cate:%d flag:0x%X
         * EN: bSuccess: evasion action search failed %s cate:%d flag:0x%X */
        x3_assertWarnFormatted(
            "bSuccess", x3_gRoboSourceFile, 0x850,
            "\262\363\310\362\271\324\306\260\244\316\270\241\272\367\244\313\274\272\307\324 %s cate:%d flag:0x%X",
            attackSeq->attackName, moveParam.category, attackSeq->categoryBit);
    }
}

void x3_roboAttackSeqStart(BattleActor *targetActor) {
    if (targetActor == 0) {
        x3_assertFailed("pOld", x3_gRoboSourceFile, 0x856);
    }
    x3_battleActorReset(targetActor);
    x3_battleActorStateReset(targetActor, 0);
}

/* Sets up the attack flags from the two actors (range, which is higher) and the slot record, and from them the move
 * distance: 0 for a near attack with the shot flag (REFRESH_ON_DONE), or near and level without it, else
 * ROBO_ATTACK_MOVE_DISTANCE. categoryBit gets 3 or 2. The early returns are a codegen device: one combined condition
 * with an if/else around the distance differs by 13 words. */
void x3_roboAttackSeqSetupFlags(BattleActor *firstActor, BattleActor *secondActor, CombatCommand *slotCommand) {
    RoboAttackSeq *attackSeq;
    s32 attackFlags;
    s32 categoryBit;

    attackSeq = x3_roboAttackSeqGetState();
    attackFlags = x3_roboActorsAreNear(firstActor, secondActor) != 0 ? ROBO_ATTACK_FLAG_NEAR : 0;
    categoryBit = 2;
    switch (x3_moveScriptDiffHeightGet(secondActor->position.y - firstActor->position.y)) {
    case MVS_DIFFHEIGHT_DOWN: attackFlags |= ROBO_ATTACK_FLAG_TARGET_BELOW; break;
    case MVS_DIFFHEIGHT_UP: attackFlags |= ROBO_ATTACK_FLAG_TARGET_ABOVE; break;
    }
    if ((slotCommand->flags & BATTLE_SLOT_SHOT) != 0) {
        attackFlags |= ROBO_ATTACK_FLAG_SHOT;
        categoryBit = 3;
    }
    attackSeq->categoryBit = categoryBit;
    attackSeq->attackFlags = attackFlags;
    if ((attackFlags & ROBO_ATTACK_FLAG_SHOT) != 0) {
        if ((attackFlags & ROBO_ATTACK_FLAG_NEAR) != 0) {
            attackSeq->moveDistance = 0.0f;
            return;
        }
    } else if ((attackFlags & (ROBO_ATTACK_FLAG_NEAR | ROBO_ATTACK_FLAG_TARGET_ABOVE |
                               ROBO_ATTACK_FLAG_TARGET_BELOW)) == ROBO_ATTACK_FLAG_NEAR) {
        attackSeq->moveDistance = 0.0f;
        return;
    }
    attackSeq->moveDistance = ROBO_ATTACK_MOVE_DISTANCE;
}

/* JP: 自分より遅い敵を発見
 * EN: Found an enemy slower than self */
const char x3_gRoboAttackSeqSlowerEnemyFoundText[24] = "\xbc"
                                                    "\xab"
                                                    "\xca"
                                                    "\xac"
                                                    "\xa4"
                                                    "\xe8"
                                                    "\xa4"
                                                    "\xea"
                                                    "\xc3"
                                                    "\xd9"
                                                    "\xa4"
                                                    "\xa4"
                                                    "\xc5"
                                                    "\xa8"
                                                    "\xa4"
                                                    "\xf2"
                                                    "\xc8"
                                                    "\xaf"
                                                    "\xb8"
                                                    "\xab"
                                                    "";

/* JP: 自分より遅い敵がいないので若い順に決定
 * EN: No enemy slower than self, so chosen in youngest-first order */
const char x3_gRoboAttackSeqYoungestOrderText[40] = "\xbc"
                                                 "\xab"
                                                 "\xca"
                                                 "\xac"
                                                 "\xa4"
                                                 "\xe8"
                                                 "\xa4"
                                                 "\xea"
                                                 "\xc3"
                                                 "\xd9"
                                                 "\xa4"
                                                 "\xa4"
                                                 "\xc5"
                                                 "\xa8"
                                                 "\xa4"
                                                 "\xac"
                                                 "\xa4"
                                                 "\xa4"
                                                 "\xa4"
                                                 "\xca"
                                                 "\xa4"
                                                 "\xa4"
                                                 "\xa4"
                                                 "\xce"
                                                 "\xa4"
                                                 "\xc7"
                                                 "\xbc"
                                                 "\xe3"
                                                 "\xa4"
                                                 "\xa4"
                                                 "\xbd"
                                                 "\xe7"
                                                 "\xa4"
                                                 "\xcb"
                                                 "\xb7"
                                                 "\xe8"
                                                 "\xc4"
                                                 "\xea"
                                                 "";

/* JP: %s 攻撃対象変更 next:%d
 * EN: %s attack target changed, next:%d */
const char x3_gRoboAttackSeqTargetChangeFormat[24] = "%s \xb9"
                                                  "\xb6"
                                                  "\xb7"
                                                  "\xe2"
                                                  "\xc2"
                                                  "\xd0"
                                                  "\xbe"
                                                  "\xdd"
                                                  "\xca"
                                                  "\xd1"
                                                  "\xb9"
                                                  "\xb9"
                                                  " next:%d";


/* Picks a new target for a player actor whose target is gone: the first living enemy from its order slot on (the
 * slower-enemy message), else the first living unit of its side's slot range (the youngest-order message). It stores
 * the unit index in the actor and returns 1, or returns 0 when the actor is not a player or no target is found. */
s32 x3_roboAttackSeqRetargetPlayer(BattleActor *actor) {
    s32 unitAtOrderSlot[ROBO_BATTLE_UNIT_COUNT];
    s32 sideFirstSlot;
    s32 sideEndSlot;
    s32 actorOrderSlot;
    s32 retargetUnit;
    s32 i;
    BattleActor *slotActor;
    BattleStats *unitBattleStats;

    if (x3_roboCurrentIsPlayer(actor) != 0) {
        actorOrderSlot = x3_roboOrderEntryFindByKey(x3_roboBattleUnitSlot(actor));
        x3_battleActorSideSlotRange(actor, 1, &sideFirstSlot, &sideEndSlot);
        retargetUnit = -1;
        for (i = 0; i < ROBO_BATTLE_UNIT_COUNT; i++) {
            unitAtOrderSlot[i] = -1;
        }
        i = ROBO_BATTLE_PLAYER_COUNT;
        while (i < ROBO_BATTLE_UNIT_COUNT) {
            slotActor = (BattleActor *)x3_roboBattleUnitGet(i, x3_gRoboSourceFile, 2211);
            if (x3_battleActorHasUnitHandle(slotActor) != 0) {
                unitBattleStats = 0;
                if (slotActor->battleUnit != 0) {
                    unitBattleStats = slotActor->battleUnit->stats;
                }
                if (unitBattleStats->hp > 0) {
                    unitAtOrderSlot[x3_roboOrderEntryFindByKey(x3_roboBattleUnitSlot(slotActor))] = i;
                }
            }
            i++;
        }
        for (i = actorOrderSlot; i < ROBO_BATTLE_UNIT_COUNT; i++) {
            if (unitAtOrderSlot[i] != -1) {
                x3_debugLogSourcePosition(x3_gRoboSourceFile, 2228, x3_gRoboAttackSeqSlowerEnemyFoundText);
                retargetUnit = unitAtOrderSlot[i];
                break;
            }
        }
        if (retargetUnit == -1) {
            i = sideFirstSlot;
            while (i < sideEndSlot) {
                slotActor = (BattleActor *)x3_roboBattleUnitGet(i, x3_gRoboSourceFile, 2238);
                if (x3_battleActorHasUnitHandle(slotActor) != 0) {
                    unitBattleStats = slotActor->battleUnit != 0 ? slotActor->battleUnit->stats : 0;
                    if (unitBattleStats->hp > 0) {
                        retargetUnit = i;
                        x3_debugLogSourcePosition(x3_gRoboSourceFile, 2241, x3_gRoboAttackSeqYoungestOrderText);
                        break;
                    }
                }
                i++;
            }
        }
        if (retargetUnit != -1) {
            actor->unk_270 = retargetUnit;
            actor->unk_26C = 1;
            x3_debugLogSourcePosition(x3_gRoboSourceFile, 2252, x3_gRoboAttackSeqTargetChangeFormat, actor->name, retargetUnit);
            return 1;
        }
    }
    return 0;
}
