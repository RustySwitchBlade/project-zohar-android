/*
 * The item inventory seen by the battle: the character mask of a unit, the item count (99 in the test play), and taking
 * or adding one item.
 */
#include "common.h"
#include "shared.h"
#include "main/gameLoopRuntime.h"
#include "main/battle_shared.h"
#include "ov02/battle_inventory.h"
#include "x3_cheats.h"

/* Item counts run 0..INVENTORY_ITEM_MAX; the add path stops below INVENTORY_ITEM_MAX + 1. */
#define INVENTORY_ITEM_MAX 99

extern u16 x3_gCharacterMasks[];

/* Returns the character bit of the unit key (keys count from 1), 0 for a key past BATTLE_UNIT_COUNT; the mask that the
 * learn checks compare with the action masks of tech attacks and special attacks. */
u16 x3_battleCharacterMaskGet(s32 tableRow) {
    if (!(tableRow < BATTLE_UNIT_COUNT)) {
        return 0;
    }
    return x3_gCharacterMasks[tableRow - 1];
}

/* Item count seen in battle: INVENTORY_ITEM_MAX while gBattleStatusBlock.statusWords[0] is 1. */
s32 x3_battleItemCountGet(s32 itemId) {
    if (x3_gBattleStatusBlock.statusWords[0] == 1) {
        return INVENTORY_ITEM_MAX;
    }
    return x3_itemCountGet(0, itemId);
}

/* Uses one item of the category (1-based) when the count is above zero. */
void x3_battleInventoryTakeOne(s32 category, s32 itemId) {
    s32 categoryIndex;
    s32 battleItemTotal;

    if (x3_cheat_no_item_consume()) {
        return;
    }
    categoryIndex = category - 1;
    battleItemTotal = x3_itemCountGet(categoryIndex, itemId) - 1;
    if (battleItemTotal >= 0) {
        x3_itemCountSet(categoryIndex, itemId, battleItemTotal);
    }
}

/* Adds one item of the category (1-based) while the count stays at or below INVENTORY_ITEM_MAX. */
void x3_battleInventoryAddOne(s32 category, s32 itemId) {
    s32 categoryIndex;
    s32 battleItemTotal;

    categoryIndex = category - 1;
    battleItemTotal = x3_itemCountGet(categoryIndex, itemId) + 1;
    if (battleItemTotal < INVENTORY_ITEM_MAX + 1) {
        x3_itemCountSet(categoryIndex, itemId, battleItemTotal);
    }
}

/* .data: the bit of each battle unit row; rows count from 1. */
u16 x3_gCharacterMasks[18] = {1,     2, 4, 8,      0x10,   0x20,   0x40,   0x80, 0x100,
                           0x200, 0, 0, 0x1000, 0x2000, 0x4000, 0x8000, 0,    0};
