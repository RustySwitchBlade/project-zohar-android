/*
 * Whether a battle command can be used now: its cost is paid and it has enough targets, for tech attacks, ethers,
 * special attacks and items.
 */
#include "common.h"
#include "main/battle_shared.h"
#include "ov02/battle_data_records.h"
#include "ov02/battle_target.h"
#include "ov02/boost_gauge.h"
#include "ov02/calc_hit.h"
#include "ov02/robo.h"
#include "shared.h"
#include "ov02/command_usable.h"
#include "x3_cheats.h"

struct BattleUnit;

/* The number of targets that combatSessionCollectTargets finds for the command entry. */
s32 x3_unitCountCommandTargets(BattleUnit *battleUnit, void *commandEntry) {
    BattleCombatant targetRequest;

    targetRequest.unit = battleUnit;
    targetRequest.command = commandEntry;
    return x3_combatSessionCollectTargets(&targetRequest, 0);
}

#include "main/xenoActor.h"
#include "ov02/unit_tbl.h"

/* A tech attack is usable when the unit has its EP cost and more targets than the flag 0x80 asks for (one more with it
 * set). */
s32 x3_unitTechAttackUsable(BattleUnit *battleUnit, s32 techAttackNumber) {
    CombatCommand *techAttack;
    s32 slotUsableFlags;
    s32 flagMask;
    techAttack = x3_battleArtsEntryGet(techAttackNumber);
    if (!(x3_cheat_infinite_ep() && battleUnit->stats->lookupKey > 0 &&
          battleUnit->stats->lookupKey < BATTLE_UNIT_COUNT) &&
        !(battleUnit->stats->ep >= x3_entryCostGet(battleUnit, techAttack))) {
        return 0;
    }
    slotUsableFlags = techAttack->flags;
    flagMask = 0x80;
    return x3_unitCountCommandTargets(battleUnit, techAttack) > ((slotUsableFlags & flagMask) != 0);
}

/* An ether is usable when the unit has its EP cost and at least one target. */
s32 x3_unitEtherUsable(BattleUnit *battleUnit, s32 etherNumber) {
    CombatCommand *ether;

    ether = x3_battleEtherEntryGet(etherNumber);
    if (!(x3_cheat_infinite_ep() && battleUnit->stats->lookupKey > 0 &&
          battleUnit->stats->lookupKey < BATTLE_UNIT_COUNT) &&
        !(battleUnit->stats->ep >= x3_entryCostGet(battleUnit, ether))) {
        return 0;
    }
    return x3_unitCountCommandTargets(battleUnit, ether) > 0;
}

/* A special attack is usable when the unit's Boost stock covers its cost and it has at least one target. */
s32 x3_unitSpecialAttackUsable(BattleUnit *battleUnit, s32 specialAttackNumber) {
    CombatCommand *specialAttack;
    s32 boostStock;

    specialAttack = x3_battleSpecialEntryGet(specialAttackNumber);
    boostStock = x3_boostGaugeGet(battleUnit)->stock;
    if (!(x3_cheat_max_boost() && battleUnit->stats->lookupKey > 0 &&
          battleUnit->stats->lookupKey < BATTLE_UNIT_COUNT) &&
        !(boostStock >= x3_entryCostGet(battleUnit, specialAttack))) {
        return 0;
    }
    return x3_unitCountCommandTargets(battleUnit, specialAttack) > 0;
}

/* An item is usable when it has at least one target. kept: the two calls to unitCountCommandTargets decide the emitted
 * code. */
s32 x3_unitItemUsable(BattleUnit *battleUnit, s32 itemNumber) {
    CombatCommand *item;

    item = x3_battleItemRecordGet(itemNumber);
    if (x3_unitCountCommandTargets(battleUnit, item) <= 0) {
        return 0;
    }
    return x3_unitCountCommandTargets(battleUnit, item) > 0;
}
