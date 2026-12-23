/*
 * OV02 original TU 76: 0x00aa6518..0x00aa7160 (25 functions)
 */
#include "common.h"
#include "x3_original_defect.h"
#include "main/gameLoopRuntime.h"
#include "ov02/robo_res.h"
#include "ov02/robo_map.h"
#include "ov02/robo_order.h"
#include "ov02/robo_deadseq.h"
#include "ov02/robo_history.h"
#include "ov02/robo_kaogura.h"
#include "ov02/robo_menu.h"
#include "ov02/robo_pos.h"
#include "ov02/robo_script.h"
#include "ov02/robo_state.h"
#include "ov02/robo_think.h"
#include "ov02/robo_attackseq.h"
#include "ov02/robo_attackseq_state.h"
#include "ov02/robo_unit_natives.h"
#include "ov02/roboFacing.h"
#include "main/partyRoster.h"
#include "ov02/robo.h"
#include "ov02/battle_data_records.h"
#include "ov02/battle_stat_flags.h"
#include "ov02/item_pool_bonus.h"
#include "ov02/exp_record.h"
#include "ov02/battle_counters.h"
#include "ov02/robo_motion.h"
#include "ov02/robo_param.h"
#include "main/assert_fail.h"
#include "ov02/robo_battle.h"
#include "ov02/robo_battle_table.h"
#include "ov02/sound_effect.h"
#include "ov02/robo_cmd.h"
#include "main/runtime.h"
#include "main/battle_shared.h"
#include "x3_cheats.h"

/* The type of its definition in main/xgl_2.c; not declared in xgl_2.h: that header redefines the struct XglCamera of
 * main/battleMode.h, and main/filter.c needs a u32 declaration (1 byte differs with this one). */
unsigned short x3_xglSRand(void);

/* The actor key and the storyProgressGet range (first, one past the last) for which roboParamPointsAreFixed returns 1,
 * so that roboParamAdjustCurrent leaves the points alone. */
#define ROBO_FIXED_POINTS_KEY 0xD
#define ROBO_FIXED_POINTS_STATE_FIRST 0xBC
#define ROBO_FIXED_POINTS_STATE_END 0xC0

/* Unprototyped: roboParamAdjustCurrent passes a second argument that the definition does not take. */

/* Adds delta to the actor's current points (BattleStats.currentPoints of its unit). A result below 0 becomes 0; a
 * result above the cost of the current mode becomes that cost. Nothing happens while roboParamPointsAreFixed. */
void x3_roboParamAdjustCurrent(BattleActor *actor, s32 delta) {
    s32 modeCost;
    s32 clampedPoints;
    BattleUnitSide *actorUnit;
    BattleUnitSide *capUnit;
    BattleUnitSide *storeUnit;
    BattleStats *pointsStoreStats;
    BattleStats *pointsReadStats;
    BattleStats *pointsCheckStats;
    BattleStats *capCheckStats;
    BattleStats *pointsZeroStats;
    BattleStats *capStoreStats;

    if (delta < 0 && x3_cheat_max_anima() && actor != 0 && actor->battleKey > 0 &&
        actor->battleKey < BATTLE_UNIT_COUNT) {
        return;
    }
    if (x3_roboParamPointsAreFixed(actor) == 0) {
        actorUnit = actor->battleUnit;
        pointsStoreStats = 0;
        if (actorUnit != 0) {
            pointsStoreStats = actorUnit->stats;
        }
        pointsReadStats = 0;
        if (actorUnit != 0) {
            pointsReadStats = actorUnit->stats;
        }
        pointsCheckStats = 0;
        pointsStoreStats->currentPoints = pointsReadStats->currentPoints + delta;
        if (actorUnit != 0) {
            pointsCheckStats = actorUnit->stats;
        }
        if (pointsCheckStats->currentPoints < 0) {
            pointsZeroStats = 0;
            if (actorUnit != 0) {
                pointsZeroStats = actorUnit->stats;
            }
            pointsZeroStats->currentPoints = 0;
            return;
        }
        modeCost = x3_roboParamCurrentModeCost(actor);
        capUnit = actor->battleUnit;
        capCheckStats = 0;
        if (capUnit != 0) {
            capCheckStats = capUnit->stats;
        }
        if (modeCost < capCheckStats->currentPoints) {
            clampedPoints = x3_roboParamCurrentModeCost(actor);
            storeUnit = actor->battleUnit;
            capStoreStats = 0;
            if (storeUnit != 0) {
                capStoreStats = storeUnit->stats;
            }
            capStoreStats->currentPoints = clampedPoints;
        }
    }
}


/* The cost of the actor's current mode (BattleStats.modeNumber). */
s32 x3_roboParamCurrentModeCost(BattleActor *actor) {
    BattleStats *battleStats;

    battleStats = ROBO_ACTOR_STATS(actor);
    return x3_roboModeCostGet(actor, battleStats->modeNumber);
}

/* .rodata: the robo tables, in address order. One row per mode level 0..3: the percent of a technique's cost that the
 * level asks (read by the cost of a command, 100 for level 0) and the mode's frame count (BattleActor.modeWaitCount).
 * The mode costs follow: the cost of modes 0..3. */
typedef struct RoboModeRow {
    s32 costPercent; /* +0x00 */
    s32 waitCount;   /* +0x04 */
} RoboModeRow;

const RoboModeRow x3_gRoboModeRows[4] = {{100, 0}, {80, 2}, {75, 2}, {75, 3}};

const s32 x3_gRoboModeCostTable[4] = {0, 100, 200, 300};

const s32 x3_gRoboAnimaPointBaseTable[6] = {3, 1, 0, 0, 25, 0};

/* The current points of one level (BattleStats.currentPoints / ROBO_POINTS_PER_LEVEL is the level). */
#define ROBO_POINTS_PER_LEVEL 100
/* Entries of gRoboAnimaPointBaseTable ("s_anAnimaPointBaseTable" in its range assert), the base points gained at each
 * level. */
#define ROBO_ANIMA_BASE_LEVEL_COUNT 4

/* Adds anima points for amount to the actor's current points: the base of its level plus amount scaled by the pool
 * bonus (unit pool kind 0xD, subkind 1), over the rate of its current points. When the level went up, plays voice 0x22
 * if the points now equal the mode cost, else 0x21. */
void x3_roboParamAddAnimaPoints(BattleActor *actor, s32 amount) {
    s32 level;
    s32 levelRate;
    s32 levelBasePoints;
    s32 bonusScale;
    s32 poolBonus;
    s32 pointsBefore;
    s32 pointsDelta;

    x3_roboModeCostGet(actor, 3); /* the result is not used */
    level = ROBO_ACTOR_STATS(actor)->currentPoints / ROBO_POINTS_PER_LEVEL;
    if (amount > 0 && ROBO_ACTOR_STATS(actor)->activeMode <= 0 && ROBO_ACTOR_STATS(actor)->modeNumber != 0) {
        if ((u32)level >= ROBO_ANIMA_BASE_LEVEL_COUNT) {
            x3_assertFailed("0 <= nBaseLevel && nBaseLevel < (int)NUM_OF(s_anAnimaPointBaseTable)", "robo_param.euc.c",
                         0x57);
        }
        levelRate = ROBO_ACTOR_STATS(actor)->currentPoints * 2 / 3 + 100;
        levelBasePoints = x3_gRoboAnimaPointBaseTable[level];
        bonusScale = 100;
        if (x3_unitPoolBonusGet(actor->battleUnit, 0xD, 1, &poolBonus) != 0) {
            bonusScale = poolBonus + 100;
            /* JP: アニマブースト +%d％ scale:%d
             * EN: Anima boost +%d%% scale:%d */
            x3_debugLogSourcePosition("robo_param.euc.c", 0x65,
                                   "\245\242\245\313\245\336\245\326\241\274\245\271\245\310 +%d\241\363 scale:%d",
                                   poolBonus, bonusScale);
        }
        /* A separate statement: with the sum written as the call argument, after the points read, 49 words differ. */
        pointsDelta = levelBasePoints + amount * bonusScale / levelRate / 100;
        pointsBefore = ROBO_ACTOR_STATS(actor)->currentPoints;
        x3_roboParamAdjustCurrent(actor, pointsDelta);
        if (pointsBefore / ROBO_POINTS_PER_LEVEL < ROBO_ACTOR_STATS(actor)->currentPoints / ROBO_POINTS_PER_LEVEL) {
            if (ROBO_ACTOR_STATS(actor)->currentPoints == x3_roboParamCurrentModeCost(actor)) {
                x3_seStartDefaultVoice(0x22);
            } else {
                x3_seStartDefaultVoice(0x21);
            }
        }
    }
}

/* Adds delta to the delay of the actor (BattleActor.delay, the delay of the last turn), which stays between 0 and
 * ROBO_DELAY_MAX. */
void x3_roboParamAddDelay(BattleActor *actor, s32 delta) {
    s32 delay;

    delay = actor->delay + delta;
    actor->delay = delay;
    if (delay < 0) {
        actor->delay = 0;
        return;
    }
    if (delay > ROBO_DELAY_MAX) {
        actor->delay = ROBO_DELAY_MAX;
    }
}

/* Looks up the key table entry of the actor's battle key (unitCommandListGet). */
s16 *x3_roboKeyTableEntryGet(BattleActor *actor) {
    return x3_unitCommandListGet(actor->battleKey);
}

/* Stat statNumber of the actor's key record (actionKeys); BattleStats.fallbackValue without a record. */
s16 x3_roboKeySpecialTechGet(BattleActor *actor, s32 statNumber) {
    ExpRecord *keyRecord;
    BattleUnitSide *actorUnit;
    BattleStats *battleStats;

    keyRecord = x3_expRecordGet(actor->battleKey);
    if (keyRecord != 0) {
        return keyRecord->specialAttacks[statNumber];
    }
    actorUnit = actor->battleUnit;
    battleStats = 0;
    if (actorUnit != 0) {
        battleStats = actorUnit->stats;
    }
    return battleStats->fallbackValue;
}

/* Count statNumber (actionCounts[].sv) of the actor's key record; 0 without a record. */
s16 x3_roboKeyRecordSecondStat(BattleActor *actor, s32 statNumber) {
    ExpRecord *keyRecord;

    keyRecord = x3_expRecordGet(actor->battleKey);
    if (keyRecord != 0) {
        return keyRecord->actionCounts[statNumber].sv;
    }
    return 0;
}

/* Looks up the technique record entryNumber (battleCommandEntryGet). */
CombatCommand *x3_roboTechGet(s32 entryNumber) {
    return x3_battleCommandEntryGet(entryNumber);
}

/* BattleStats.maxHp times the scale percentage: 15 plus the unit pool bonus (kind 0xD, subkind 2). */
s32 x3_roboParamGetScaledValue(BattleActor *actor) {
    s32 bonus;
    s32 scale;
    BattleStats *battleStats;
    s32 scaled;
    BattleUnitSide *actorUnit;

    scale = 0xF;
    if (x3_unitPoolBonusGet(actor->battleUnit, 0xD, 2, &bonus) != 0) {
        scale = bonus + 0xF;
    }
    actorUnit = actor->battleUnit;
    battleStats = 0;
    if (actorUnit != 0) {
        battleStats = actorUnit->stats;
    }
    scaled = battleStats->maxHp * scale;
    return scaled / 100;
}

/* The EN cost of a technique: its base cost (CombatCommand.baseCost) times
 * the percent of the running Anima level (gRoboTableBlock at activeMode * 2), over 10; 0 without a record. */
s32 x3_roboTechEnCost(BattleActor *actor, CombatCommand *techRecord) {
    if (techRecord != 0) {
        return techRecord->baseCost * x3_gRoboModeRows[ROBO_ACTOR_STATS(actor)->activeMode].costPercent / 10;
    }
    return 0;
}


/* 1 when the actor has the fixed-points key and the save state index is in the fixed range (roboParamAdjustCurrent
 * then leaves the points alone); 0 otherwise. */
s32 x3_roboParamPointsAreFixed(BattleActor *actor) {
    s32 saveIndex;

    saveIndex = x3_storyProgressGet();
    if (actor->battleKey == ROBO_FIXED_POINTS_KEY && saveIndex >= ROBO_FIXED_POINTS_STATE_FIRST &&
        saveIndex < ROBO_FIXED_POINTS_STATE_END) {
        return 1;
    }
    return 0;
}

/* 1 when the points are not fixed, no mode is active and the current points cover the cost of modeNumber. */
s32 x3_roboParamCanStartMode(BattleActor *actor, s32 modeNumber) {
    BattleStats *battleStats;
    s32 cost;

    if (x3_roboParamPointsAreFixed(actor) == 0) {
        battleStats = ROBO_ACTOR_STATS(actor);
        if (battleStats->activeMode == 0) {
            if (x3_cheat_max_anima() && actor->battleKey > 0 && actor->battleKey < BATTLE_UNIT_COUNT &&
                modeNumber > 0 && modeNumber <= battleStats->modeNumber) {
                return 1;
            }
            cost = x3_roboModeCostGet(actor, modeNumber);
            battleStats = ROBO_ACTOR_STATS(actor);
            if (battleStats->currentPoints >= cost) {
                return 1;
            }
        }
    }
    return 0;
}

/* The cost of mode modeNumber from gRoboModeCostTable; unusedActor is not read. */
s32 x3_roboModeCostGet(BattleActor *unusedActor, s32 modeNumber) {
    return x3_gRoboModeCostTable[modeNumber];
}

/* Clears modeActive, counts the action id for the actor's key and adds it to the unit's battle counters. */
void x3_roboParamApplyId(BattleActor *actor, s32 id) {
    CombatCommand *command;

    actor->modeActive = 0;
    x3_specialAttackUseCountIncrement(actor->battleKey, id);
    command = x3_battleSpecialEntryGet(id);
    x3_battleCountersAddAction(actor->battleUnit, command, id);
}

/* 1 while the actor's mode is running, the unit's activeMode is mode and the key record has a value for mode - 1. */
s32 x3_roboModeIsActive(BattleActor *actor, s32 mode) {
    if (actor->modeActive != 0 && ROBO_ACTOR_STATS(actor)->activeMode > 0 &&
        ROBO_ACTOR_STATS(actor)->activeMode <= ROBO_MODE_COUNT && ROBO_ACTOR_STATS(actor)->activeMode == mode &&
        x3_roboKeySpecialTechGet(actor, mode - 1) != 0) {
        return 1;
    }
    return 0;
}

/* The turn order score: (100 - speed) * delay plus a roll from 1 to 9 (speed is typed here as BattleStats.speed, the
 * delay is the delay of the last turn). */
s32 x3_roboParamRollScore(BattleActor *actor) {
    u32 random;
    BattleUnitSide *actorUnit;
    BattleStats *battleStats;

    random = x3_xglSRand();
    actorUnit = actor->battleUnit;
    battleStats = 0;
    if (actorUnit != 0) {
        battleStats = actorUnit->stats;
    }
    return ((0x64 - battleStats->speed) * actor->delay) + (random % 9U) + 1;
}

/* Sets BattleActor.isLeader (the leader flag); when set, selects the roster cursor for the actor's roster index. */
void x3_roboParamSetActive(BattleActor *actor, s32 isActive) {
    s32 rosterIndex;

    if (isActive != 0) {
        actor->isLeader = 1;
        rosterIndex = x3_battleRosterEntryIdIndexGet(actor->battleKey);
        x3_battleRosterCursorSet(rosterIndex, 1);
        return;
    }
    actor->isLeader = 0;
}

/* Clears the mode wait count, the mode effect handle and modeActive, then the unit's activeMode. */
void x3_roboActorModeClear(BattleActor *actor) {
    BattleUnitSide *actorUnit;
    BattleStats *battleStats;

    actor->modeWaitCount = 0;
    actor->modeSefHandle = 0;
    actor->modeActive = 0;
    actorUnit = actor->battleUnit;
    battleStats = 0;
    if (actorUnit != 0) {
        battleStats = actorUnit->stats;
    }
    battleStats->activeMode = 0;
}


/* Starts mode modeNumber (1..ROBO_MODE_COUNT): sets the unit's activeMode, the mode wait count from the mode table and
 * the mode effect, spends the mode cost unless the actor's actorFlags has 0x40000, and sets the actor state 0x1C. */
void x3_roboActorModeStart(BattleActor *actor, s32 modeNumber) {
    s32 waitCount;
    s32 actorSlot;
    u32 zeroBasedMode;
    BattleUnitSide *actorUnit;
    BattleStats *battleStats;
    s32 modeCost;
    struct SefEffectObject *modeEffectHandle;

    zeroBasedMode = modeNumber - 1;
    if (zeroBasedMode >= ROBO_MODE_COUNT) {
        actorSlot = x3_roboBattleUnitSlot(actor);
        x3_assertFailedWithFormat("1 <= lv && lv <= 3", "robo_param.euc.c", 0x125, "%d %s lv:%d", actorSlot, actor->name,
                               modeNumber);
    }
    actorUnit = actor->battleUnit;
    battleStats = 0;
    if (actorUnit != 0) {
        battleStats = actorUnit->stats;
    }
    battleStats->activeMode = modeNumber;
    waitCount = x3_gRoboModeRows[modeNumber].waitCount;
    actor->modeActive = 1;
    actor->modeWaitCount = waitCount;
    x3_calcStatReset(actorUnit, 0, -1);
    x3_calcStatReset(actor->battleUnit, 1, -1);
    x3_battleActorPostResetEvents(actor);
    modeEffectHandle = x3_battleActorSpawnEvent(actor, 0, ROBO_EFFECT_CATEGORY, 0x14);
    actor->modeSefHandle = modeEffectHandle;
    if (!(actor->actorFlags & 0x40000)) {
        modeCost = x3_roboModeCostGet(actor, modeNumber);
        x3_roboParamAdjustCurrent(actor, -modeCost);
    }
    x3_battleActorStateSet(actor, 0x1C, 0, 0);
}

void x3_sefEffectHandleRelease(struct SefEffectObject *effectObject);

/* Ends the active mode (activeMode positive): releases its mode effect when there is one, then clears the mode. */
void x3_roboActorModeEnd(BattleActor *actor) {
    struct SefEffectObject *sefHandle;
    BattleUnitSide *actorUnit;
    BattleStats *battleStats;

    actorUnit = actor->battleUnit;
    battleStats = 0;
    if (actorUnit != 0) {
        battleStats = actorUnit->stats;
    }
    if (battleStats->activeMode <= 0) {
        return;
    }
    sefHandle = actor->modeSefHandle;
    if (sefHandle != 0) {
        x3_sefEffectHandleRelease(sefHandle);
    }
    x3_roboActorModeClear(actor);
}

/* Releases the mode effect of the actor when its unit and motion actor exist, and clears modeSefHandle. */
void x3_roboModeEffectRelease(BattleActor *actor) {
    struct SefEffectObject *sefHandle;
    BattleUnitSide *actorUnit;

    actorUnit = actor->battleUnit;
    if ((actorUnit != 0) && (actorUnit->motionActor != 0)) {
        sefHandle = actor->modeSefHandle;
        if (sefHandle != 0) {
            x3_sefEffectHandleRelease(sefHandle);
            actor->modeSefHandle = 0;
        }
    }
}

/* The robo key entry; only its kind byte (+0x07) is modeled. */
/* The value a robo key entry gives: the sequence index of the actor's unit (0 without a unit) by default, 200 for kind
 * 3, and for kind 4 that index plus 10 when the actor's battleKey is below 18 or plus 100 otherwise. */
s32 x3_roboKeyEntryValue(BattleActor *actor, const CombatCommand *entry) {
    BattleStats *battleStats;
    BattleStats *unitStats;
    s32 keyValue;

    battleStats = 0;
    if (actor->battleUnit != 0) {
        battleStats = actor->battleUnit->stats;
    }
    keyValue = battleStats->sequenceIndex;
    if (entry != 0) {
        switch (entry->kind) {
        case 3: keyValue = 200; break;
        case 4:
            if ((u32)actor->battleKey < 18) {
                unitStats = 0;
                if (actor->battleUnit != 0) {
                    unitStats = actor->battleUnit->stats;
                }
                keyValue = unitStats->sequenceIndex + 10;
            } else {
                unitStats = 0;
                if (actor->battleUnit != 0) {
                    unitStats = actor->battleUnit->stats;
                }
                keyValue = unitStats->sequenceIndex + 100;
            }
            break;
        }
    }
    return keyValue;
}

/* 1 when the actor is manually controlled (the unit's unk_8E is 3) or is the leader (BattleActor.isLeader); 0
 * otherwise. */
s32 x3_roboActorIsManual(BattleActor *actor) {
    BattleUnitSide *actorUnit;
    BattleStats *battleStats;

    /* B56: a unit without a battle actor (the isManual native asked about a unit slot that is not in the battle), or
     * an actor without a unit. The original read the fields through the null pointer. */
    if (actor == 0 || actor->battleUnit == 0) {
        X3_ORIGINAL_DEFECT(B56, "isManual asked about a unit that is not in the battle");
        return 0;
    }
    actorUnit = actor->battleUnit;
    battleStats = actorUnit->stats;
    if (battleStats->unk_8E == 3 || actor->isLeader != 0) {
        return 1;
    }
    return 0;
}

/* Sums the unit pool bonus of kind bonusKind and subkind bonusSubKind over the player units. Returns 1 when any player
 * had one; stores the sum in *bonusTotal when bonusTotal is not null. */
s32 x3_roboParamSumMatching(s32 bonusKind, s32 bonusSubKind, s32 *bonusTotal) {
    s32 bonus;
    s32 playerIndex;
    s32 visitedPlayers;
    s32 bonusSum;
    s32 anyMatch;
    BattleActor *actor;

    visitedPlayers = 0;
    bonusSum = 0;
    anyMatch = 0;
    do {
        playerIndex = visitedPlayers;
        visitedPlayers += 1;
        actor = x3_roboBattleUnitGet(playerIndex, "robo_param.euc.c", 0x185);
        if ((x3_battleActorHasUnitHandle(actor) != 0) &&
            (x3_unitPoolBonusGet(actor->battleUnit, bonusKind, bonusSubKind, &bonus) != 0)) {
            anyMatch = 1;
            bonusSum += bonus;
        }
    } while (visitedPlayers < ROBO_BATTLE_PLAYER_COUNT);
    if (bonusTotal != 0) {
        *bonusTotal = bonusSum;
    }
    return anyMatch;
}

/* The percent chance of a combination attack that roboAttackSeqUpdateCombination rolls against: the mode bonus of every
 * player unit plus the chance bonus of every queued tech; 0 unless the actor is the player's. */
const s32 x3_gRoboModeChanceBonus[4] = {0, 10, 20, 30};

void x3_roboCombinationChanceGet(BattleActor *actor, s32 *chance) {
    s32 modeBonusSum = 0;
    s32 techBonusSum = 0;
    s32 index;
    BattleActor *playerActor;
    CombatCommand *tech;

    if (x3_roboCurrentIsPlayer(actor) == 0) {
        *chance = 0;
        return;
    }
    for (index = 0; index < ROBO_BATTLE_PLAYER_COUNT; index++) {
        playerActor = x3_roboBattleUnitGet(index, "robo_param.euc.c", 0x1A3);
        if (x3_battleActorHasUnitHandle(playerActor) != 0) {
            modeBonusSum += x3_gRoboModeChanceBonus[ROBO_ACTOR_STATS(playerActor)->activeMode];
        }
    }
    for (index = 0; index < actor->commandCount; index++) {
        tech = x3_roboTechGet(x3_queueGetTechNumber(actor, actor->commands[index]));
        if (tech == 0) {
            x3_assertFailed("pTec", "robo_param.euc.c", 0x1AE);
        }
        techBonusSum += tech->unk_10;
    }
    *chance = modeBonusSum + techBonusSum;
}
