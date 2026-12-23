/*
 * Battle spoils: the result record of the battle (experience, skill points, the money, the Finish Strike shares and the
 * dropped items so far) and the drops added by every defeated enemy.
 */
#include "common.h"
#include "main/battle_shared.h"
#include "ov02/item_pool_bonus.h"
#include "ov02/battleMapRecord.h"
#include "ov02/battle_data_records.h"
#include "ov02/battle_drops.h"
#include "ov02/calc_hit.h"
#include "ov02/robo.h"
#include "x3_cheats.h"
#include "shared.h"

/* unitPoolBonusGet kind of the drop bonuses. Its sub kinds pick the experience (2), the first value (1), the skill
 * points (4) and the item chance (8) of unitRollDrops. */
#define POOL_BONUS_KIND_DROP 6
#define DROP_BONUS_SUB_EXP 2
#define DROP_BONUS_SUB_VALUE 1
#define DROP_BONUS_SUB_SKILL_POINTS 4
#define DROP_BONUS_SUB_ITEM_CHANCE 8

/* CombatCommand.kind 4 also adds half of each drop value to the matching scene counter (kept as a number: its meaning
 * is not proven). */
#define DROP_ACTION_KIND_HALF_BONUS 4

static unsigned char gBattleSpoils[108];

/* Clears the result record of the battle (the rewards so far). */
void x3_battleSpoilsReset(void) {
    memset(gBattleSpoils, 0, sizeof(BattleSpoils));
}

/* The result record of the battle (the storage that battleSpoilsReset clears). */
BattleSpoils *x3_battleSpoilsGet(void) {
    return (BattleSpoils *)gBattleSpoils;
}

/* Adds the rewards of a defeated enemy to the result record: the three values of its drop record, each with a pool
 * bonus, then one item roll (chanceA with item A, else chanceB with item B) when the record has an item. */
void x3_unitRollDrops(BattleUnit *defeatedUnit) {
    s32 amount;
    BattleUnit *owner = defeatedUnit->stats->mainEntryUnit;
    CombatCommand *action = defeatedUnit->stats->mainEntryLink;
    BattleSpoils *spoils;
    DropRecord *dropRecord;
    s32 dropValue;
    s32 bonusValue;

    if (owner == 0 || action == 0) {
        return;
    }
    if (defeatedUnit->stats->lookupKey < BATTLE_UNIT_COUNT) {
        return;
    }
    spoils = (BattleSpoils *)gBattleSpoils;
    dropRecord = x3_battleDropRecordGet(defeatedUnit->stats->lookupKey);
    dropValue = dropRecord->exp;
    bonusValue = 0;
    if (action->kind == DROP_ACTION_KIND_HALF_BONUS) {
        bonusValue = dropValue / 2;
        spoils->bonusExp += bonusValue;
    }
    if (x3_unitPoolBonusGet(owner, POOL_BONUS_KIND_DROP, DROP_BONUS_SUB_EXP, &amount) != 0) {
        bonusValue += dropValue * amount / 100;
    }
    spoils->exp += dropValue + bonusValue;
    dropValue = dropRecord->money;
    bonusValue = 0;
    if (action->kind == DROP_ACTION_KIND_HALF_BONUS) {
        bonusValue = dropValue / 2;
        spoils->bonusMoney += bonusValue;
    }
    if (x3_unitPoolBonusGet(owner, POOL_BONUS_KIND_DROP, DROP_BONUS_SUB_VALUE, &amount) != 0) {
        bonusValue += dropValue * amount / 100;
    }
    spoils->moneyEarned += dropValue + bonusValue;
    dropValue = dropRecord->skillPoints;
    bonusValue = 0;
    if (action->kind == DROP_ACTION_KIND_HALF_BONUS) {
        bonusValue = dropValue / 2;
        spoils->bonusSkillPoints += bonusValue;
    }
    if (x3_unitPoolBonusGet(owner, POOL_BONUS_KIND_DROP, DROP_BONUS_SUB_SKILL_POINTS, &amount) != 0) {
        bonusValue += dropValue * amount / 100;
    }
    spoils->skillPoints += dropValue + bonusValue;
    if (x3_cheat_guaranteed_drops()) {
        if (dropRecord->categoryA != 0 && dropRecord->itemNumberA != 0 && spoils->itemCount < 10) {
            spoils->itemCategories[spoils->itemCount] = dropRecord->categoryA;
            spoils->itemNumbers[spoils->itemCount] = dropRecord->itemNumberA;
            spoils->itemCount++;
        }
        if (dropRecord->categoryB != 0 && dropRecord->itemNumberB != 0 && spoils->itemCount < 10) {
            spoils->itemCategories[spoils->itemCount] = dropRecord->categoryB;
            spoils->itemNumbers[spoils->itemCount] = dropRecord->itemNumberB;
            spoils->itemCount++;
        }
    } else {
        bonusValue = dropRecord->chanceA;
        if (x3_unitPoolBonusGet(owner, POOL_BONUS_KIND_DROP, DROP_BONUS_SUB_ITEM_CHANCE, &amount) != 0) {
            bonusValue += bonusValue * amount / 100;
        }
        if (x3_battleRollPercent(bonusValue) != 0 && dropRecord->categoryA != 0 && spoils->itemCount < 10) {
            spoils->itemCategories[spoils->itemCount] = dropRecord->categoryA;
            spoils->itemNumbers[spoils->itemCount] = dropRecord->itemNumberA;
            spoils->itemCount++;
        } else if (x3_battleRollPercent(dropRecord->chanceB) != 0 && dropRecord->categoryB != 0 &&
                   spoils->itemCount < 10) {
            spoils->itemCategories[spoils->itemCount] = dropRecord->categoryB;
            spoils->itemNumbers[spoils->itemCount] = dropRecord->itemNumberB;
            spoils->itemCount++;
        }
    }
}

/* .bss: the uninitialized data of this file, in address order. */
static unsigned char gBattleSpoils[108];
