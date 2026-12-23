/*
 * Battle hit calculation: Break gauge, command costs, the combat session block, evade, chain and counter checks, hit
 * rate, attack and defence, damage, critical rolls, drains and the Boost gauge gain. kept: calcHitDmg only matches with
 * unitKillCountAdd defined before it in the same file.
 */
#include "common.h"
#include "main/battle_shared.h"
#include "ov02/unit_tbl.h"
#include "ov02/battle_data_records.h"
#include "ov02/battle_stat_flags.h"
#include "ov02/item_pool_bonus.h"
#include "ov02/exp_record.h"
#include "ov02/battleMapRecord.h"
#include "ov02/boost_gauge.h"
#include "ov02/calc_hit.h"
#include "x3_battle_tools.h"
#include "x3_cheats.h"
#include "shared.h"
#include "ov02/robo.h"
#include "ov02/battle_unit_slots.h"
#include "ov02/calc.h"

/* target->kindWord low byte: what calcHpDmg applies to the target (1 and 2 are HP, 3 and 4 EP, 7 and 8 the drains). */
#define COMBAT_KIND_HP_DAMAGE 1
#define COMBAT_KIND_HP_HEAL 2
#define COMBAT_KIND_EP_DAMAGE 3
#define COMBAT_KIND_EP_HEAL 4
#define COMBAT_KIND_HP_DRAIN 7
#define COMBAT_KIND_EP_DRAIN 8
#define COMBAT_KIND_BREAK_GAIN 9
#define COMBAT_KIND_BREAK_LOSS 10

static inline int x3_cheat_is_party_unit(const BattleUnit *unit) {
    return unit != 0 && unit->stats != 0 && unit->stats->lookupKey > 0 && unit->stats->lookupKey < BATTLE_UNIT_COUNT;
}

static inline int x3_cheat_is_enemy_unit(const BattleUnit *unit) {
    return unit != 0 && unit->stats != 0 && unit->stats->lookupKey >= BATTLE_UNIT_COUNT;
}

/* Adds amount to the Break gauge of the unit, clamped to 0..maxBreak (nothing while motion flag 0x800 or status 0x2000
 * of row 1 is set); a full gauge sets the broken status (bit 1 of row 0). */
void x3_calcBreak(BattleUnit *unit, s32 amount) {
    s32 breakValue;

    if (amount > 0 && x3_cheat_no_break() && x3_cheat_is_party_unit(unit)) {
        return;
    }

    if (unit->stats->motionFlags & 0x800) {
        return;
    }
    if (x3_calcStatGet(unit, 1, 0x2000) != 0) {
        return;
    }
    breakValue = unit->stats->breakAmount + amount;
    if (breakValue < 0) {
        breakValue = 0;
    } else if (unit->stats->maxBreak < breakValue) {
        breakValue = unit->stats->maxBreak;
    }
    if (breakValue >= unit->stats->maxBreak) {
        if (x3_calcStatGet(unit, 0, 1) == 0) {
            x3_calcStatSet(unit, 0, 1);
        }
    }
    unit->stats->breakAmount = breakValue;
}

s32 x3_unitIsBroken(BattleUnit *unit) {
    if (!(unit->targetingFlags & BATTLE_UNIT_UNTARGETABLE) && x3_calcStatGet(unit, 0, 1) != 0) {
        return 1;
    }
    return 0;
}

/* The EP cost of a command entry (callers compare it with stats->ep). Kinds 1 and 2 are halved by pool bonus 0xA/1 (the
 * sign word rounds a negative cost down) and set to 1 by pool bonus 0xA/2. */
s32 x3_entryCostGet(BattleUnit *unit, CombatCommand *costEntry) {
    s32 halvedCost;
    s8 entryCost;
    u32 costSignWord;
    u32 costKindIndex;
    u8 baseCost;

    baseCost = costEntry->baseCost;
    costKindIndex = (u8)costEntry->kind - 1;
    costSignWord = baseCost << 0x18;
    entryCost = baseCost;
    if (costKindIndex < 2U) {
        if (x3_unitPoolBonusGet(unit, 0xA, 1, 0) != 0) {
            halvedCost = entryCost + (costSignWord >> 0x1F);
            entryCost = halvedCost >> 1;
        }
        if (x3_unitPoolBonusGet(unit, 0xA, 2, 0) != 0) {
            entryCost = 1;
        }
    }
    return entryCost;
}

/* Adds to the unit's kill counter (BattleStats.killCount, used for special attack levels), clamped to 0..999. */
void x3_unitKillCountAdd(BattleUnit *unit, s32 amount) {
    s32 value = unit->stats->killCount + amount;

    if (value < 0) {
        value = 0;
    } else if (value >= 1000) {
        value = 999;
    }
    unit->stats->killCount = value;
}

void x3_battleEntryClearFlag2000(BattleUnit *unit) {
    unit->targetingFlags &= ~0x2000;
}

void x3_unitStatTurn(BattleUnit *unit) {
    x3_calcStatTurn(unit);
}

static CombatSession gBattleSessionState;

void x3_battleRecordBlockClear(void) {
    memset(&gBattleSessionState, 0, sizeof(gBattleSessionState));
}

CombatSession *x3_battleRecordBlockGet(void) {
    return &gBattleSessionState;
}

#define CLAMP_VALUE(value, low, high)                                                                                  \
    ((value) < (low) ? ((value) = (low)) : (value) > (high) ? ((value) = (high)) : (value))

extern s32 x3_gHitTypeBonusFlags[];
extern s32 x3_gDamageTypeBonusFlags[];

/* Whether the target of the session dodges the attacker's command: a pool bonus of the target, then the target's and
 * the attacker's facing and motion flags, then a chance of 10 (100 with stat 0x80000) plus the bonus, minus the
 * attacker's penalty. */
s32 x3_combatSessionTargetEvades(CombatSession *session) {
    BattleCombatant *attacker = &session->attackers[0];
    CombatTarget *target = &session->targets[0];
    s32 chance;
    s32 penalty;
    s32 bonus;

    if (x3_unitPoolBonusGet(target->unit, 7, 1, 0) == 0) {
        return 0;
    }
    if (target->unit->targetingFlags & BATTLE_UNIT_FACING_AWAY) {
        return 0;
    }
    if (attacker->command->flags & 0x68) {
        return 0;
    }
    if (x3_unitIsBroken(target->unit) != 0) {
        return 0;
    }
    if (attacker->command->handlerKind == 2 || attacker->command->actionKind != 1) {
        return 0;
    }
    if (!(target->unit->stats->motionFlags & 0x800)) {
        if (x3_battleCommandEntryGet(x3_unitCommandListGet(target->unit->stats->lookupKey)[1])->flags &
            BATTLE_SLOT_SINGLE_REACTION) {
            if (!(attacker->unit->stats->motionFlags & 0x10) ||
                (attacker->unit->targetingFlags & BATTLE_UNIT_FACING_AWAY)) {
                return 0;
            }
        }
    }
    chance = 10;
    if (x3_calcStatGet(target->unit, 1, 0x80000) != 0) {
        chance = 100;
    }
    penalty = x3_unitPoolBonusGet(attacker->unit, 8, 1, 0) ? 100 : 0;
    if (x3_unitPoolBonusGet(target->unit, 7, 8, &bonus) != 0) {
        chance += bonus;
    }
    chance -= penalty;
    if (chance < 0) {
        chance = 0;
    } else if (chance > 100) {
        chance = 100;
    }
    return x3_rnd(100) < chance;
}

/* Whether the target of the session can chain the attacker's command: a pool bonus of the attacker, the command's
 * slot number, the session phase and the target's kind, then a chance of 30 (0 with the target's pool bonus 8/4)
 * plus the attacker's bonus. */
s32 x3_combatSessionCanChain(CombatSession *session) {
    CombatTarget *target = &session->targets[0];
    BattleCombatant *attacker = &session->attackers[0];
    s32 reactionSlot;
    s32 chance;
    s32 bonus;
    s16 *slotKeys;

    if (x3_unitPoolBonusGet(attacker->unit, 7, 4, 0) == 0) {
        return 0;
    }
    if ((attacker->command->unk_1E & 0xF) == 0) {
        return 0;
    }
    if (session->phase == 3) {
        return 0;
    }
    if (attacker->command->flagsHalfword & 0x28) {
        return 0;
    }
    if ((target->kindWord & 0xFF) != 1 && (target->kindWord & 0xFF) != 3 && (target->kindWord & 0xFF) != 0xB) {
        return 0;
    }
    if (target->unit->stats->hp == 0) {
        return 0;
    }
    reactionSlot = (attacker->command->unk_1E & 0xF) - 1;
    if (!(attacker->unit->stats->motionFlags & 0x800)) {
        slotKeys = x3_unitCommandListGet(attacker->unit->stats->lookupKey) + reactionSlot;
        if (x3_battleCommandEntryGet(*slotKeys)->flags & BATTLE_SLOT_SINGLE_REACTION) {
            if (!(target->unit->stats->motionFlags & 0x10) ||
                (target->unit->targetingFlags & BATTLE_UNIT_FACING_AWAY)) {
                return 0;
            }
        }
    }
    chance = 30;
    if (x3_unitPoolBonusGet(target->unit, 8, 4, 0) != 0) {
        chance = 0;
    }
    if (x3_unitPoolBonusGet(attacker->unit, 7, 0x20, &bonus) != 0) {
        chance += bonus;
    }
    return x3_rnd(100) < chance;
}

/* Whether the target counters the attacker: the target must be alive, able to act (not broken, not facing away) and in
 * phase 0, then a chance of 25 (100 with stat 0x40000) plus the target's bonus, minus the attacker's penalty. */
s32 x3_combatSessionCanCounter(CombatSession *session) {
    CombatTarget *target = &session->targets[0];
    BattleCombatant *attacker = &session->attackers[0];
    s32 chance;
    s32 penalty;
    s32 bonus;

    if (target->unit->stats->hp == 0) {
        return 0;
    }
    if (target->unit->targetingFlags & BATTLE_UNIT_FACING_AWAY) {
        return 0;
    }
    if (x3_unitIsBroken(target->unit) != 0) {
        return 0;
    }
    if (x3_unitPoolBonusGet(target->unit, 7, 2, 0) == 0) {
        return 0;
    }
    if (session->phase != 0) {
        return 0;
    }
    if (attacker->command->flags & 0x68) {
        return 0;
    }
    if ((target->kindWord & 0xFF) != 1 && (target->kindWord & 0xFF) != 3) {
        return 0;
    }
    if (!(target->unit->stats->motionFlags & 0x800)) {
        if (x3_battleCommandEntryGet(x3_unitCommandListGet(target->unit->stats->lookupKey)[2])->flags &
            BATTLE_SLOT_SINGLE_REACTION) {
            if (!(attacker->unit->stats->motionFlags & 0x10) ||
                (attacker->unit->targetingFlags & BATTLE_UNIT_FACING_AWAY)) {
                return 0;
            }
        }
    }
    chance = 25;
    if (x3_calcStatGet(target->unit, 1, 0x40000) != 0) {
        chance = 100;
    }
    penalty = x3_unitPoolBonusGet(attacker->unit, 8, 2, 0) ? 100 : 0;
    if (x3_unitPoolBonusGet(target->unit, 7, 0x10, &bonus) != 0) {
        chance += bonus;
    }
    penalty = chance - penalty;
    return x3_rnd(100) < penalty;
}

/* Sets the target's outcome and kind word for a command that is not a slot action: the hit roll of calcHitRate decides
 * between a hit, a miss and a critical. */
void x3_calcHit(BattleCombatant *attacker, CombatTarget *target) {
    s32 actionKind;
    s32 moveFlagBit2;
    s32 moveFlagBit8;
    s32 pairFlag;
    s32 hitResult;
    s32 outcomeCode;
    s32 bonus;

    pairFlag = 0;
    actionKind = attacker->command->actionKind;
    moveFlagBit2 = attacker->command->moveFlags & 2;
    moveFlagBit8 = attacker->command->moveFlags & 8;
    switch (actionKind) {
    case 0:
        target->outcome = 8;
        outcomeCode = 0xB;
        break;
    case 1:
    case 6:
        if (attacker->command->handlerKind == 0) {
            if (x3_unitPoolBonusGet(attacker->unit, 3, 0x10, 0) != 0) {
                actionKind = 6;
                moveFlagBit2 |= 2;
            }
            if (x3_unitPoolBonusGet(attacker->unit, 3, 8, 0) != 0) {
                actionKind = 6;
                moveFlagBit2 &= ~2;
            }
        }
        pairFlag = x3_battleUnitPairFlagTest(attacker, target);
        hitResult = 0;
        if (pairFlag == 0) {
            hitResult = x3_calcHitRate(attacker, target);
        }
        if (hitResult == 2) {
            target->outcome = 0xC;
            outcomeCode = 0;
            break;
        }
        if (moveFlagBit2 != 0) {
            outcomeCode = (actionKind == 6) ? 8 : 3;
        } else if (moveFlagBit8 != 0) {
            outcomeCode = 9;
        } else {
            outcomeCode = (actionKind == 6) ? 7 : 1;
        }
        if (hitResult == 1) {
            target->outcome = 0xD;
            outcomeCode |= 0x200;
            if (x3_unitPoolBonusGet(target->unit, 9, 1, &bonus) != 0) {
                x3_calcStatSet(target->unit, 1, bonus);
            }
        } else {
            target->outcome = 0xB;
        }
        break;
    case 2:
        if (moveFlagBit2 != 0) {
            outcomeCode = 4;
        } else {
            outcomeCode = (moveFlagBit8 != 0) ? 0xA : 2;
        }
        target->outcome = 0x11;
        break;
    case 3:
        target->outcome = 0x12;
        outcomeCode = 0x802;
        break;
    case 4:
        target->outcome = 0x11;
        outcomeCode = 5;
        break;
    case 5:
        target->outcome = 0x11;
        outcomeCode = 6;
        break;
    default:
        target->outcome = 0xB;
        outcomeCode = 1;
        break;
    }
    target->flags = (target->flags & 0xFF) | ((pairFlag & 0xFF) << 8);
    target->kindWord = outcomeCode;
}

/* The outcome of an item or slot entry: its record class from battleGetRecordClass, bit 3 of the high byte picks the
 * outcome. */
void x3_calcHitItem(BattleCombatant *attacker, CombatTarget *target) {
    s32 recordClass;

    recordClass = x3_battleGetRecordClass(attacker->unit, target->unit, attacker->commandId);
    target->kindWord = recordClass;
    if ((recordClass >> 8) & 8) {
        target->outcome = 0x12;
    } else {
        target->outcome = 0x11;
    }
    target->flags = target->flags & 0xFF;
}

void x3_battleUnitSetValueByKind(BattleCombatant *attacker, CombatTarget *target) {
    if (attacker->command->handlerKind == 2) {
        x3_calcHitItem(attacker, target);
        return;
    }
    x3_calcHit(attacker, target);
}

/* The hit rate of the attacker: its hit stat, raised by stat 0x100 and lowered by stats 0x2000 and 0x80. */
s32 x3_calcHitParaGet(BattleCombatant *attacker, CombatTarget *target) {
    BattleUnit *unit;
    s32 value;

    unit = attacker->unit;
    value = unit->stats->hitRate;
    if (x3_calcStatGet(unit, 1, 0x100) != 0) {
        value += value / 2;
    }
    if (x3_calcStatGet(unit, 0, 0x2000) != 0 || x3_calcStatGet(unit, 0, 0x80) != 0) {
        value -= value / 2;
    }
    return value;
}

/* The evade rate of the target, changed like calcHitParaGet. */
s32 x3_calcEvadeRate(BattleCombatant *attacker, CombatTarget *target) {
    BattleUnit *unit;
    s32 value;

    unit = target->unit;
    value = unit->stats->evadeRate;
    if (x3_calcStatGet(unit, 1, 0x100) != 0) {
        value += value / 2;
    }
    if (x3_calcStatGet(unit, 0, 0x2000) != 0 || x3_calcStatGet(unit, 0, 0x80) != 0) {
        value -= value / 2;
    }
    return value;
}

s8 x3_unitCritRateGet(BattleUnit *unit) {
    return unit->stats->critRate;
}

/* The hit roll: 0 is a miss, 1 a hit, 2 an evade or a counter-style outcome. The roll is 0..100, lowered by the
 * difference of hit and evade and by a spread that depends on the crit rates of both units. */
s32 x3_calcHitRate(BattleCombatant *attacker, CombatTarget *target) {
    s32 motionFlags;
    s32 hitValue;
    s32 evadeValue;
    s32 critBias;
    s32 roll;
    s32 limit;
    s32 diff;
    s32 spreadRoll;
    s32 attackerCritRate;

    if (target->unit->stats->hp == 0) {
        return 0;
    }
    if (x3_unitIsBroken(target->unit) != 0) {
        return 0;
    }
    if (attacker->command->moveFlags & 0x40) {
        return 0;
    }
    motionFlags = target->unit->stats->motionFlags;
    if (x3_calcStatGet(target->unit, 1, 0x10000) != 0 && !(motionFlags & 8)) {
        if (x3_unitPoolBonusGet(attacker->unit, 8, 0x10, 0) == 0) {
            return 2;
        }
    } else if (x3_calcStatGet(target->unit, 1, 0x20000) != 0 && !(motionFlags & 4)) {
        if (x3_unitPoolBonusGet(attacker->unit, 8, 8, 0) == 0) {
            return 1;
        }
    }
    hitValue = x3_calcHitParaGet(attacker, target);
    attackerCritRate = x3_unitCritRateGet(attacker->unit);
    evadeValue = x3_calcEvadeRate(attacker, target);
    critBias = attackerCritRate - x3_unitCritRateGet(target->unit);
    CLAMP_VALUE(critBias, 0, 99);
    diff = hitValue - evadeValue;
    roll = x3_rnd(100);
    spreadRoll = x3_rnd(critBias * 2);
    hitValue = roll - diff - spreadRoll / 10;
    CLAMP_VALUE(hitValue, 0, 100);
    limit = attacker->command->unk_0F;
    if (attacker->unit->stats->motionFlags & 0x800) {
        limit += target->stepCount * 2;
    }
    if (limit < hitValue) {
        if (x3_rnd(100) < evadeValue && !(motionFlags & 8)) {
            if (x3_unitPoolBonusGet(attacker->unit, 8, 0x10, 0) == 0) {
                return 2;
            }
        }
        if (!(motionFlags & 4)) {
            if (x3_unitPoolBonusGet(attacker->unit, 8, 8, 0) == 0) {
                return 1;
            }
        }
    }
    if (target->unit->targetingFlags & 0x2000) {
        if (!(motionFlags & 4)) {
            return 1;
        }
    }
    return 0;
}

/* 1 when the attacker is not on the 0x80 flag and the target has BATTLE_UNIT_FACING_AWAY, else 0 (the flag is the
 * pair flag of the outcome). */
s32 x3_battleUnitPairFlagTest(BattleCombatant *attacker, CombatTarget *target) {
    s32 pairFlagsMatch;

    pairFlagsMatch = 1;
    if (!(attacker->unit->targetingFlags & 0x80)) {
        pairFlagsMatch = BATTLE_UNIT_FACING_AWAY;
        pairFlagsMatch = (target->unit->targetingFlags & pairFlagsMatch) != 0;
    }
    return pairFlagsMatch;
}

/* Applies a command's damage to one target: the result of calcDmg is added to the target's accumulated damage, the
 * break gauge moves by the command's unk_10 (doubled by stat 0x400), HP or EP changes, and a kill with the command's
 * move flags 0x10 or 0x20 awards a skill point. */
void x3_calcHitDmg(BattleCombatant *attacker, CombatTarget *target) {
    s32 damage;
    s32 breakDelta;
    s32 motionState;

    if ((target->kindWord & 0xFF) == 0 || (target->kindWord & 0xFF) == 5 || (target->kindWord & 0xFF) == 6 ||
        (target->kindWord & 0xFF) == 0xB) {
        return;
    }
    damage = x3_calcDmg(attacker, target);
    {
        u8 kind = (u8)(target->kindWord & 0xFF);
        if (x3_cheat_no_damage() && x3_cheat_is_party_unit(target->unit) &&
            (kind == COMBAT_KIND_HP_DAMAGE || kind == COMBAT_KIND_HP_DRAIN) && damage > 0) {
            damage = 0;
            target->altResult = 0;
            target->unk_1C = 0;
        }
        if (x3_cheat_infinite_ep() && x3_cheat_is_party_unit(target->unit) &&
            (kind == COMBAT_KIND_EP_DAMAGE || kind == COMBAT_KIND_EP_DRAIN) && damage > 0) {
            damage = 0;
            target->altResult = 0;
        }
        if (x3_cheat_no_break() && x3_cheat_is_party_unit(target->unit) && kind == COMBAT_KIND_BREAK_GAIN &&
            damage > 0) {
            damage = 0;
        }
        if (x3_cheat_one_hit_kill() && x3_cheat_is_party_unit(attacker->unit) &&
            x3_cheat_is_enemy_unit(target->unit) && !(target->unit->targetingFlags & BATTLE_UNIT_UNTARGETABLE) &&
            target->unit->stats->hp > 0 && (kind == COMBAT_KIND_HP_DAMAGE || kind == COMBAT_KIND_HP_DRAIN) &&
            damage > 0) {
            if (damage < target->unit->stats->hp) {
                damage = target->unit->stats->hp;
            }
        }
    }
    target->accumulated += damage;
    target->stepCount++;
    target->kindWord &= ~0x1000;
    target->result = damage;
    breakDelta = attacker->command->unk_10;
    if (x3_calcStatGet(attacker->unit, 1, 0x400) != 0) {
        breakDelta *= 2;
    }
    if (!(target->unit->stats->motionFlags & 0x800)) {
        x3_calcBreak(target->unit, breakDelta);
    }
    target->flags = (target->flags & 0xFF00) | ((target->kindWord >> 8) & 1);
    /* PORT: the battle report gives the hit points that change in calcHpDmg to the attacker. */
    x3_battle_tools_hit_begin(attacker->unit, target->unit, target->kindWord & 0xFF, damage);
    x3_calcHpDmg(attacker, target);
    x3_battle_tools_hit_end();
    target->unit->stats->mainEntryUnit = attacker->unit;
    target->unit->stats->mainEntryLink = attacker->command;
    if (target->unit->stats->hp == 0 && !(target->unit->targetingFlags & 0x40)) {
        motionState = target->unit->stats->motionFlags & 3;
        if ((attacker->command->moveFlags & 0x10) && motionState == 0) {
            x3_unitKillCountAdd(attacker->unit, 1);
            target->unit->targetingFlags |= 0x40;
        }
        if ((attacker->command->moveFlags & 0x20) && motionState == 1) {
            x3_unitKillCountAdd(attacker->unit, 1);
            target->unit->targetingFlags |= 0x40;
        }
    }
}

/* Applies an item or slot entry to one target: its amount from battleSlotAmountGet (a second amount for the 0x302
 * kind word), then battleSlotApply. */
void x3_calcHitDmgItem(BattleCombatant *attacker, CombatTarget *target) {
    s32 slotAmount;

    slotAmount = x3_battleSlotAmountGet(attacker->unit, target->unit, attacker->commandId,
                                     x3_battleItemRecordGet(attacker->commandId)->actionKind);
    target->result = slotAmount;
    target->accumulated += slotAmount;
    target->stepCount++;
    if ((attacker->command->kindHalfword & 0x3FF) == 0x302) {
        target->altResult = x3_battleSlotAmountGet(attacker->unit, target->unit, attacker->commandId, 2);
    }
    target->flags &= 0xFF00;
    x3_battleSlotApply(attacker->unit, target->unit, attacker->commandId);
}

void x3_battleUnitSetValueByKindSecondary(BattleCombatant *attacker, CombatTarget *target) {
    if (attacker->command->handlerKind == 2) {
        x3_calcHitDmgItem(attacker, target);
        return;
    }
    x3_calcHitDmg(attacker, target);
}

/* Marks the target's state (the low byte of flags) as 2 when it is broken (adds 0xF to its wait weight) or dead. */
void x3_calcHitStateStep(BattleCombatant *attacker, CombatTarget *target) {
    s32 targetStateBits;
    u8 combatKind;

    combatKind = (target->kindWord & 0xFF);
    if (combatKind != 0 && combatKind != 5 && combatKind != 6 && combatKind != 0xB &&
        attacker->command->handlerKind != 2) {
        targetStateBits = target->flags & 0xFF;
        if (x3_unitIsBroken(target->unit) != 0) {
            targetStateBits = 2;
            target->kindWord |= 0x1000;
            target->unit->stats->waitWeight += 0xF;
        }
        if (target->unit->stats->hp == 0) {
            target->outcome = 0xB;
            targetStateBits = 2;
            target->kindWord &= ~0x200;
        }
        target->flags = (target->flags & 0xFF00) | targetStateBits;
    }
}

/* The attack value of the command: the physical or magic attack stat (by handlerKind), plus the special attack level
 * bonus of party units for kind 4; times 4. */
s32 x3_calcAtk(BattleCombatant *attacker) {
    CombatCommand *command;
    s32 value;

    command = attacker->command;
    if (command->handlerKind == 0) {
        value = attacker->unit->stats->physAttack;
    } else {
        value = attacker->unit->stats->magAttack;
    }
    if (command->kind == 4) {
        if (attacker->unit->stats->lookupKey < BATTLE_UNIT_COUNT) {
            if (command->moveFlags & 4) {
                value += x3_slotLevelGet(attacker->unit->stats->lookupKey) * 10;
            } else {
                /* The call passes a third argument that the function does not take: without it command is not kept in
                 * a2. */
                value += ((s32 (*)(s32, s32, CombatCommand *))x3_specialAttackLevelGet)(attacker->unit->stats->lookupKey,
                                                                                     attacker->commandId, command) *
                         5;
            }
        }
    }
    return value * 4;
}

/* The defence value against the command: the target's physical or magic defence (by handlerKind), times 3. */
s32 x3_calcDef(BattleCombatant *attacker, CombatTarget *target) {
    s32 bonusBase;
    BattleUnit *unit;

    unit = target->unit;
    if (attacker->command->handlerKind == 0) {
        bonusBase = unit->stats->physDefence;
    } else {
        bonusBase = unit->stats->magDefence;
    }
    return bonusBase * 3;
}

/* The damage of one target for the target's kind word: the attack and defence scale by the command's power for the
 * damage kinds (with a random part, type flags, pool bonuses, stats and the element resist), a quarter of the attack
 * for the heal kinds, the target's max break for the break kinds. The result is divided by the command's unk_0E
 * high nibble plus one. */
s32 x3_calcDmg(BattleCombatant *attacker, CombatTarget *target) {
    s32 attackStat;
    s32 defenseStat;
    s32 damage;
    s32 stepDamage;
    s32 damageTypeFlags;
    s32 bonusPercent;
    s32 ignoredOut;
    s32 combatKind;

    attackStat = x3_calcAtk(attacker);
    defenseStat = x3_calcDef(attacker, target);

    switch ((target->kindWord & 0xFF)) {
    case COMBAT_KIND_HP_DAMAGE:
    case COMBAT_KIND_EP_DAMAGE:
    case COMBAT_KIND_HP_DRAIN:
    case COMBAT_KIND_EP_DRAIN:
        damage = (attackStat * attacker->command->power) / 20 - defenseStat;
        if (damage > 0) {
            damage += x3_rnd(damage / 20);
        }
        damageTypeFlags = x3_calcTypeFlags(attacker, target);
        stepDamage = damage;
        if (damageTypeFlags & 2) {
            damage += damage / 2;
        }
        if (damageTypeFlags & 4) {
            damage += stepDamage;
        }
        if (damageTypeFlags & 8) {
            damage += stepDamage * 2;
        }
        stepDamage = damage;
        if (x3_unitPoolBonusGet(target->unit, 2, x3_gHitTypeBonusFlags[attacker->unit->stats->motionFlags & 3], 0) != 0) {
            damage -= damage / 2;
        }
        if (attacker->command->handlerKind == 0) {
            if (x3_unitPoolBonusGet(target->unit, 2, 8, &bonusPercent) != 0) {
                damage -= stepDamage * bonusPercent / 100;
            }
        }
        if (attacker->command->handlerKind == 1) {
            if (x3_unitPoolBonusGet(target->unit, 2, 0x10, &bonusPercent) != 0) {
                damage -= stepDamage * bonusPercent / 100;
            }
        }
        stepDamage = damage;
        if (x3_calcStatGet(attacker->unit, 1, 0x4000) != 0) {
            damage += damage * 2;
        } else if (x3_calcStatGet(attacker->unit, 1, 0x40) != 0) {
            damage += damage / 4;
        }
        if (attacker->command->handlerKind == 0) {
            if (x3_calcStatGet(attacker->unit, 0, 0x2000) != 0 || x3_calcStatGet(attacker->unit, 0, 8) != 0) {
                damage -= stepDamage / 4;
            }
        } else {
            if (x3_calcStatGet(attacker->unit, 0, 0x2000) != 0 || x3_calcStatGet(attacker->unit, 0, 0x10) != 0) {
                damage -= stepDamage / 4;
            }
        }
        if (x3_calcStatGet(target->unit, 1, 0x8000) != 0) {
            damage -= stepDamage * 90 / 100;
        } else if (x3_calcStatGet(target->unit, 1, 0x80) != 0) {
            damage -= stepDamage / 4;
        }
        if (attacker->command->handlerKind == 0) {
            if (x3_calcStatGet(target->unit, 0, 0x2000) != 0 || x3_calcStatGet(target->unit, 0, 0x20) != 0) {
                damage += stepDamage / 4;
            }
        } else {
            if (x3_calcStatGet(target->unit, 0, 0x2000) != 0 || x3_calcStatGet(target->unit, 0, 0x40) != 0) {
                damage += stepDamage / 4;
            }
        }
        CLAMP_VALUE(damage, 0, 99999);
        switch (x3_calcElementResist(attacker, target)) {
        case 1: damage = damage / 2; break;
        case 2: damage = 0; break;
        case 3: damage = -damage; break;
        case 4: damage += damage / 2; break;
        }
        if ((!x3_cheat_always_crit() || damage > 0) && x3_calcCritRoll(attacker, target, damageTypeFlags) != 0) {
            damage *= 2;
            target->kindWord |= 0x100;
        } else {
            target->kindWord &= ~0x100;
        }
        bonusPercent = target->unit->stats->unk_D8;
        if (bonusPercent >= 2) {
            /* The original clamps to 1..20; the lower bound cannot be hit here. */
            if (bonusPercent <= 0) {
                bonusPercent = 1;
            } else if (bonusPercent >= 0x15) {
                bonusPercent = 0x14;
            }
            target->unk_1C = damage * (bonusPercent * 5 - 5) / 100;
            damage += target->unk_1C;
        } else {
            target->unk_1C = 0;
        }
        if ((target->kindWord >> 8) & 2) {
            if (x3_unitPoolBonusGet(target->unit, 2, 0x20, &bonusPercent) != 0) {
                bonusPercent = 0x32 - bonusPercent;
                if (bonusPercent < 0) {
                    bonusPercent = 0;
                } else if (bonusPercent > 0x32) {
                    bonusPercent = 0x32;
                }
                damage = damage * bonusPercent / 100;
            } else {
                damage = damage / 2;
            }
        }
        if (attacker->command->element == 1) {
            if (x3_unitPoolBonusGet(attacker->unit, 3, 1, &ignoredOut) == 0) {
                if (x3_calcStatGet(target->unit, 1, 0x1000) != 0) {
                    damage = 0;
                }
            }
        }
        if (attacker->command->moveFlags & 0x200) {
            damage = 0x29A;
        }
        combatKind = (target->kindWord & 0xFF);
        if (combatKind == COMBAT_KIND_EP_DRAIN) {
            damage = 0x14;
        }
        if (combatKind < 9) {
            if (combatKind >= COMBAT_KIND_HP_DRAIN) {
                target->altResult = x3_calcDrainAmount(target->unit, damage, combatKind);
            }
        }
        break;
    case COMBAT_KIND_HP_HEAL:
    case COMBAT_KIND_EP_HEAL:
        damage = (attackStat / 4) * attacker->command->power;
        if (x3_unitPoolBonusGet(attacker->unit, 0xC, 1, &bonusPercent) != 0) {
            damage += damage * bonusPercent / 100;
        }
        break;
    case 5:
    case 6: damage = 0; break;
    case COMBAT_KIND_BREAK_GAIN:
    case COMBAT_KIND_BREAK_LOSS: damage = target->unit->stats->maxBreak * attacker->command->power / 20; break;
    default: damage = 0; break;
    }

    damage = damage / ((attacker->command->unk_0E >> 4) + 1);
    CLAMP_VALUE(damage, -99999, 99999);
    target->unk_1C = target->unk_1C / ((attacker->command->unk_0E >> 4) + 1);
    return damage;
}

/* The type flags of the damage: the command's value for its select row (the target's motion flags 0..3), or with a
 * damage type bonus of the attacker. */
s32 x3_calcTypeFlags(BattleCombatant *attacker, CombatTarget *target) {
    BattleUnit *unit;
    CombatCommand *command;
    s32 select;
    s32 value;
    s32 bonus;

    unit = target->unit;
    command = attacker->command;
    select = unit->stats->motionFlags & 3;
    if (command->kind == 1) {
        value = command->values[select];
    } else if (command->kind == 4) {
        value = command->values[select];
    } else {
        value = 0;
    }
    if (x3_unitPoolBonusGet(attacker->unit, 0xE, x3_gDamageTypeBonusFlags[select], &bonus) != 0) {
        value |= bonus;
    }
    return value;
}

s8 x3_calcElementResist(BattleCombatant *attacker, CombatTarget *target) {
    s32 elementKind;
    s32 bonus;

    elementKind = attacker->command->element;
    if (elementKind == 1) {
        elementKind = x3_unitPoolBonusGet(attacker->unit, 3, 1, &bonus) != 0 ? bonus : elementKind;
    }
    return target->unit->stats->resist[x3_flagsFirstSetBit(elementKind)];
}

/* The index of the lowest set bit of bitField, counting from 0; the search stops at bit 4 (or the first bit set). */
s32 x3_flagsFirstSetBit(s32 bitField) {
    s32 bitIndex;
    s32 bitMask;
    unsigned int lowBit;
    bitMask = 1;
    bitIndex = 0;
    lowBit = 1;
    if (!(bitField & lowBit)) {
        for (;;) {
            bitIndex += 1;
            bitMask *= 2;
            if (bitIndex < 5) {
                if (!(bitField & bitMask)) {
                    continue;
                }
            }
            break;
        }
    }
    return bitIndex;
}

/* 1 on a critical: the attacker's crit rate plus a roll is compared with the defender's crit rate plus a roll, with
 * 25 added for a broken or flagged target and 100 with stat 0x800. */
s32 x3_calcCritRoll(BattleCombatant *attacker, CombatTarget *target, s32 damageTypeFlags) {
    s32 critScore;
    s32 attackerCritRate;
    s32 defenderCritRate;
    s32 roll;

    if (attacker->command->moveFlags & 0x100) {
        return 0;
    }
    if ((target->kindWord >> 8) & 2) {
        return 0;
    }
    if (x3_cheat_always_crit() && x3_cheat_is_party_unit(attacker->unit) && x3_cheat_is_enemy_unit(target->unit)) {
        return 1;
    }
    attackerCritRate = attacker->unit->stats->critRate;
    defenderCritRate = target->unit->stats->critRate;
    roll = x3_rnd(10);
    critScore = (attackerCritRate + roll) - (defenderCritRate + x3_rnd(10));
    if (x3_unitIsBroken(target->unit) != 0) {
        critScore += 25;
    }
    if (((target->flags >> 8) & 0xFF) == 1) {
        critScore += 25;
    }
    if (damageTypeFlags & 1) {
        critScore += 25;
    }
    if (x3_calcStatGet(attacker->unit, 1, 0x800) != 0) {
        critScore = 100;
    }
    if (critScore < x3_rnd(100)) {
        return 0;
    }
    return 1;
}

/* The amount a drain kind takes from the unit: 30% of it for kind 7 (its HP), all of it for kind 8 (its EP), each
 * capped by the unit's stat and clamped at 0. */
s32 x3_calcDrainAmount(BattleUnit *unit, s32 amount, s32 drainKind) {
    s32 available;

    if (drainKind == COMBAT_KIND_HP_DRAIN) {
        amount = amount * 30 / 100;
        if (amount < 0) {
            amount = 0;
        } else {
            available = unit->stats->hp;
            if (available < amount) {
                amount = available;
            }
        }
    } else if (drainKind == COMBAT_KIND_EP_DRAIN) {
        if (amount < 0) {
            amount = 0;
        } else {
            available = unit->stats->ep;
            if (available < amount) {
                amount = available;
            }
        }
    }
    return amount;
}

/* Applies target->result to the target's HP or EP, or to its break gauge, by the kind word; the drain kinds also add
 * altResult to the attacker. */
void x3_calcHpDmg(BattleCombatant *attacker, CombatTarget *target) {
    switch ((target->kindWord & 0xFF)) {
    case COMBAT_KIND_HP_DAMAGE: x3_calcHp(target->unit, -target->result); return;
    case COMBAT_KIND_EP_DAMAGE: x3_calcEp(target->unit, -target->result); return;
    case COMBAT_KIND_HP_HEAL: x3_calcHp(target->unit, target->result); return;
    case COMBAT_KIND_EP_HEAL: x3_calcEp(target->unit, target->result); return;
    case 5:
    case 6: return;
    case COMBAT_KIND_HP_DRAIN:
        x3_calcHp(target->unit, -target->result);
        x3_calcHp(attacker->unit, target->altResult);
        return;
    case COMBAT_KIND_EP_DRAIN:
        x3_calcEp(target->unit, -target->result);
        x3_calcEp(attacker->unit, target->altResult);
        return;
    case COMBAT_KIND_BREAK_GAIN: x3_calcBreak(target->unit, target->result); return;
    case COMBAT_KIND_BREAK_LOSS:
        if (x3_unitIsBroken(target->unit) != 0) {
            break;
        }
        x3_calcBreak(target->unit, -target->result);
        break;
    }
}

/* The boost gauge of the attacker grows by 20 per multiplier (1, 3 with stat 0x200, plus one for the 0x100 flag of
 * the kind word and one more when the target's stat 0 matches the status turns); a half amount with the kind word's
 * flag 2. In phase 3 the target loses the same amount. */
void x3_calcBoostGain(BattleCombatant *attacker, CombatTarget *target) {
    s32 multiplier = 1;
    s32 statBitIndex;
    s32 brokenStatValue;
    s32 progressGain;

    if ((target->kindWord & 0xFF) == 0) {
        return;
    }
    if (attacker->command->handlerKind == 2 || attacker->command->actionKind != 1 || attacker->command->kind == 4) {
        return;
    }
    if (target->accumulated <= 0) {
        return;
    }
    multiplier = (x3_calcStatGet(attacker->unit, 1, 0x200) == 0) ? 1 : 3;
    multiplier += (target->kindWord >> 8) & 1;
    statBitIndex = x3_statFlagBitIndex(1);
    brokenStatValue = x3_calcStatGet(target->unit, 0, 1);
    if (brokenStatValue == x3_battlePairEntryGet(0, statBitIndex)->turns) {
        multiplier++;
    }
    progressGain = multiplier * 20;
    if ((target->kindWord >> 8) & 2) {
        progressGain = progressGain / 2;
    }
    x3_boostGaugeAddProgressCurrent(attacker->unit, progressGain);
    if (x3_battleRecordBlockGet()->phase == 3) {
        x3_boostGaugeAddProgressCurrent(target->unit, -progressGain);
    }
}

/* Refills HP and EP of every character slot (keys 1 to BATTLE_UNIT_COUNT - 1) to their maximums. */
void x3_battleEntriesResetToMax(s32 reserved0, s32 reserved1) {
    s32 copiedStatValue;
    s32 hasMoreSlots;
    s32 battleEntryKey;
    BattleStats *battleEntry;
    BattleStats *sourceBattleStats;

    /* kept: the do-while body runs once per slot from 1 with the loop test after the key increment. */
    battleEntryKey = 1;
    do {
        battleEntry = x3_battleEntrySlot(battleEntryKey);
        sourceBattleStats = x3_unitGetValueById(battleEntryKey);
        battleEntryKey += 1;
        copiedStatValue = sourceBattleStats->maxHp;
        hasMoreSlots = battleEntryKey < BATTLE_UNIT_COUNT;
        battleEntry->ep = sourceBattleStats->maxEp;
        battleEntry->hp = copiedStatValue;
    } while (hasMoreSlots != 0);
}

/* .bss: the uninitialized data of this file, in address order. */
static CombatSession gBattleSessionState;

/* Bonus flag tables: gHitTypeBonusFlags is indexed by motionFlags & 3, gDamageTypeBonusFlags by the select value of
 * calcDmg. */
s32 x3_gHitTypeBonusFlags[4] = {1, 2, 4, 0};
s32 x3_gDamageTypeBonusFlags[4] = {1, 2, 4, 0};
