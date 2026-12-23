#include "common.h"
#include "main/equipSkill.h"
#include "main/pagedTable.h"
#include "main/battle_shared.h"
#include "main/gameLoopRuntime.h"
#include "main/partyRoster.h"
#include "ov02/battle_data_records.h"
#include "ov02/battle_text.h"
#include "ov02/battle_unit_slots.h"
#include "ov02/exp_record.h"
#include "x3_cheats.h"

/* One row of an upper skill-board page (pages 2 and 3): four node entries {type << 8 | value} and the cost of
   learning each. */
typedef struct SkillBoardUpperRow {
    u16 nodes[4]; /* +0x00 */
    u16 costs[4]; /* +0x08 */
} SkillBoardUpperRow;

/* Collects every item id 1..0xBF of category whose inventory count is > 0 into itemIds[]; returns the count. */
s32 x3_inventoryHeldItemsCollect(u8 *itemIds, s32 category) {
    s32 itemId;
    s32 count;

    count = 0;
    for (itemId = 1; itemId < 0xC0; itemId++) {
        if (x3_itemCountGet(category, itemId) > 0) {
            itemIds[count] = itemId;
            count++;
        }
    }
    return count;
}

extern unsigned char x3_gPagedEntryKindTable[];

/* Equip-slot kind of a paged entry id: gPagedEntryKindTable for ids below 0xB, 7 for every id from 0xB up. */
s32 x3_slotKindResolve(s32 pagedEntryId) {
    if (!(pagedEntryId < 0xB)) {
        return 7;
    }
    return x3_gPagedEntryKindTable[pagedEntryId];
}

extern signed char x3_gItemCategoryEquipSlots[];

/* The equip slot an item of category goes in (gItemCategoryEquipSlots); -1 when it cannot be equipped. Slot 0 items
 * from 0x6C up go in slot 6 or 5 by their descriptor, slot 2 items in slot 3, 4 or 2 by their equipment type. */
s32 x3_itemEquipSlotGet(s32 category, s32 itemId) {
    s32 slot;
    EquipDescriptor *desc;
    u16 type;

    slot = x3_gItemCategoryEquipSlots[category];
    if (slot == 0) {
        if (itemId >= 0x6C) {
            desc = x3_equipDescriptorGet(itemId);
            if (desc->flags == 0) {
                slot = 6;
            } else {
                desc = x3_equipDescriptorGet(itemId);
                if (desc->flags == 1) {
                    slot = 5;
                }
            }
        }
    } else if (slot == 2) {
        type = x3_itemDataGet(category, itemId)->equipment.equipType;
        switch (type) {
        case 2: slot = 3; break;
        case 1: slot = 4; break;
        case 4: break;
        default: slot = -1; break;
        }
    }
    return slot;
}

/* Can character equip/use the item (category,itemId): characterMask bit (character - 1). */
s32 x3_itemCharacterCanEquip(s32 character, s32 category, s32 itemId) {
    ItemData *item;
    s32 bit;

    item = x3_itemDataGet(category, itemId);
    if (item == 0 || character == 0) {
        return 0;
    }
    bit = 1 << (character - 1);
    return (bit & item->equipment.characterMask) != 0;
}

/* Address of the item id in equipment slot `slot` of character: slots 0, 5 and 6 sit in the character's
   gBattleRosterTable record (0 and 5 share newGameDefaults[0]); the others are in the character's BattleStats: slot 1
   armor, 2..4 accessories, 7 frame, 8 generator, 9 cpu and 10..19 disks. */
s16 *x3_equipSlotGet(s32 character, s32 slot) {
    BattleStats *stats = x3_unitGetValueById(character);
    s16 *slotItem;

    switch (slot) {
    case 0: slotItem = &x3_gBattleRosterTable.characters[character].newGameDefaults[0]; break;
    case 1: slotItem = &stats->armor; break;
    case 2:
    case 3:
    case 4: slotItem = &stats->accessories[slot - 2]; break;
    case 5:
    case 6: slotItem = &x3_gBattleRosterTable.characters[character].newGameDefaults[slot - 5]; break;
    case 7: slotItem = &stats->frame; break;
    case 8: slotItem = &stats->generator; break;
    case 9: slotItem = &stats->cpu; break;
    case 10:
    default: slotItem = &stats->disks[slot - 10]; break;
    }
    return slotItem;
}

/* Is itemId equipped by character in a slot of slotKind: slotKind 7 is the unit-skill slots (unitSkillHas),
 * otherwise the 10 equipment slots are scanned for the first whose slotKindResolve matches slotKind. */
s32 x3_equipItemIsWorn(s32 character, s32 slotKind, s32 itemId) {
    s32 slot;
    s16 *slotItem;

    if (itemId == 0) {
        return 0;
    }
    if (slotKind == 7) {
        return x3_unitSkillHas(character, itemId) != 0;
    }
    for (slot = 0; slot < 0xA; slot++) {
        if (x3_slotKindResolve(slot) == slotKind) {
            slotItem = x3_equipSlotGet(character, slot);
            if (*slotItem == itemId) {
                return 1;
            }
        }
    }
    return 0;
}

/* Puts itemId (0 = none) into equipment slot `slot` of character and returns the item it replaces; clear empties the
   slot instead of storing itemId. battleEntryEquip is told of every change: for slot kind 1 the old item and its paired
   item are taken off first, and a paired item of the new one goes into the other slot of the 5/6 pair. */
s32 x3_equipSlotItemSet(s32 character, s32 slot, s32 itemId, s32 clear) {
    s32 kind;
    s16 *slotItem;
    s32 oldItemId;
    EquipDescriptor *desc;

    kind = x3_slotKindResolve(slot);
    slotItem = x3_equipSlotGet(character, slot);
    oldItemId = *slotItem;
    if (kind == 1) {
        if (oldItemId != 0) {
            desc = x3_equipDescriptorGet(oldItemId);
            x3_battleEntryEquip(character, 2, 0, desc->flags & 1);
            if (desc->pairedItemId != 0 && desc->pairedItemId != oldItemId) {
                x3_battleEntryEquip(character, 2, 0, x3_equipDescriptorGet(desc->pairedItemId)->flags & 1);
            }
        }
        if (itemId != 0) {
            desc = x3_equipDescriptorGet(itemId);
            x3_battleEntryEquip(character, kind + 1, itemId, desc->flags & 1);
            if (desc->pairedItemId != 0) {
                if (slot == 5) {
                    if (desc->pairedItemId != itemId) {
                        x3_equipSlotItemSet(character, 6, desc->pairedItemId, 1);
                    } else {
                        x3_equipSlotItemSet(character, 6, 0, 1);
                    }
                } else if (desc->pairedItemId != itemId) {
                    x3_battleEntryEquip(character, kind + 1, desc->pairedItemId,
                                     x3_equipDescriptorGet(desc->pairedItemId)->flags & 1);
                }
            }
        }
    } else if (kind == 3) {
        x3_battleEntryEquip(character, 4, itemId, slot - 2);
    } else {
        x3_battleEntryEquip(character, kind + 1, itemId, 0);
    }
    if (clear) {
        *slotItem = 0;
    } else {
        *slotItem = itemId;
    }
    return oldItemId;
}

/* Equip command: puts itemId (0 = none) into slot of character when the inventory holds it, keeps the 5/6 pair
   consistent and moves the old and new items between the slot and the inventory. Slot kind 7 (unit skills) goes to
   unitSkillToggle. Returns 1 when the slot changed. */
s32 x3_equipSlotCommand(s32 character, s32 slot, s32 itemId) {
    s32 kind;
    s32 oldItemId;

    kind = x3_slotKindResolve(slot);
    if (kind == 7) {
        return x3_unitSkillToggle(character, itemId);
    }
    if (itemId != 0 && x3_itemCountGet(kind, itemId) == 0) {
        return 0;
    }
    if (slot == 6 && x3_equipDescriptorGet(*x3_equipSlotGet(character, 5))->pairedItemId != 0) {
        return 0;
    }
    if (slot == 5 && x3_equipDescriptorGet(itemId)->pairedItemId != 0) {
        x3_equipSlotCommand(character, 6, 0);
    }
    oldItemId = x3_equipSlotItemSet(character, slot, itemId, 0);
    if (itemId == oldItemId) {
        return 0;
    }
    if (itemId != 0) {
        x3_inventoryCountAdd(kind, itemId, -1);
    }
    if (oldItemId != 0) {
        x3_inventoryCountAdd(kind, oldItemId, 1);
    }
    return 1;
}

/* Char 13..17: slot 5's item has no paired item and slot 6 is empty. */
s8 x3_equipPairSlotOpen(s32 character) {
    s16 *slot5;
    s16 *slot6;
    EquipDescriptor *desc;

    if (character < 0xD || character > 0x11) {
        return 0;
    }
    slot5 = x3_equipSlotGet(character, 5);
    desc = x3_equipDescriptorGet(*slot5);
    if (desc->pairedItemId == 0) {
        slot6 = x3_equipSlotGet(character, 6);
        if (*slot6 == 0) {
            return 1;
        }
    }
    return 0;
}

/* Item data record of itemId in category, from the overlay table of that category (category 0 by default): the
   ov02/battle_data_records entry getter of the category returns the ItemData member of that category. */
ItemData *x3_itemDataGet(s32 category, s32 itemId) {
    void *item;

    switch (category) {
    default:
    case 0: item = x3_battleItemRecordGet(itemId); break;
    case 1: item = x3_battleWeaponEntryGet(itemId); break;
    case 2: item = x3_battleArmorEntryGet(itemId); break;
    case 3: item = x3_battleAccessoryEntryGet(itemId); break;
    case 4: item = x3_battleEsFrameEntryGet(itemId); break;
    case 5: item = x3_battleEsGeneratorEntryGet(itemId); break;
    case 6: item = x3_battleEsCpuEntryGet(itemId); break;
    case 7: item = x3_battleEsDiskEntryGet(itemId); break;
    }
    return item;
}

/* Item price (unaligned u32): category 0 at CombatCommand.price (+0x20), categories 1..7 at EquipRecord.price
 * (+0x08). NULL-safe. */
s32 x3_itemPriceGet(s32 category, ItemData *item) {
    if (item == 0) {
        return 0;
    }
    if (category == 0) {
        return item->consumable.price;
    }
    return item->equipment.price;
}

/* Text textKind (0 and 1 in the callers) of itemId in category, from the overlay text getter of that category
   (category 0 by default). */
char *x3_itemTextGet(s32 category, s32 itemId, s32 textKind) {
    char *text;

    switch (category) {
    default:
    case 0: text = x3_battleItemRecordTextGet(itemId, textKind); break;
    case 1: text = x3_battleWeaponEntryTextGet(itemId, textKind); break;
    case 2: text = x3_battleArmorEntryTextGet(itemId, textKind); break;
    case 3: text = x3_battleAccessoryEntryTextGet(itemId, textKind); break;
    case 4: text = x3_battleEsFrameEntryTextGet(itemId, textKind); break;
    case 5: text = x3_battleEsGeneratorEntryTextGet(itemId, textKind); break;
    case 6: text = x3_battleEsCpuEntryTextGet(itemId, textKind); break;
    case 7: text = x3_battleEsDiskEntryTextGet(itemId, textKind); break;
    case 8: text = x3_battleKeyItemTextGet(itemId, textKind); break;
    }
    return text;
}

/* Returns the inventory count of item in category (gInventoryTable). */
s32 x3_inventoryCountGet(s32 category, s32 item) {
    return x3_itemCountGet(category, item);
}

/* Adds delta to the inventory count of itemId in category and clamps it to 0..99. Returns the new count, as the
 * itemCountSet setter (partyRoster.c) returns the value it stores. */
s32 x3_inventoryCountAdd(s32 category, s32 itemId, s32 delta) {
    s32 count;

    count = x3_inventoryCountGet(category, itemId) + delta;
    if (count < 0) {
        count = 0;
    }
    if (count > 99) {
        count = 99;
    }
    x3_gInventoryTable[itemId + category * INVENTORY_CATEGORY_CAPACITY] = count;
    return count;
}

/* Whole-party branch of itemCharacterUse: usable when any member of the item's roster (readyFlags bit 0x10) is below
 * max HP or EP; then applies the item through the roster's first member and removes one from the inventory. */
s32 x3_itemPartyUse(ItemData *item, s32 itemId) {
    s32 canUse;
    s32 i, count;
    u32 readyFlags;
    s32 roster;
    s32 classFlags;
    s32 rosterId;
    BattleStats *stats;

    canUse = 0;
    i = 0;
    readyFlags = item->consumable.readyFlags;
    roster = (readyFlags >> 4) & 1;
    count = x3_battleRosterEntryIdCountGet(roster);
    /* The plain `for (i = 0; i < count; i++)` and `while (i < count)` loops compile to a slt/beq entry test
       and another register order; the original tests count > 0 once and runs a do-while. */
    if (count > 0) {
        do {
            stats = x3_unitGetValueById(x3_battleRosterEntryIdGet(i++, roster));
            classFlags = item->consumable.classFlags;
            if ((classFlags & ITEM_RESTORES_HP) && stats->hp != stats->maxHp) {
                canUse = 1;
            }
            if ((classFlags & ITEM_RESTORES_EP) && stats->ep != stats->maxEp) {
                canUse = 1;
            }
            if (canUse) {
                break;
            }
        } while (i < count);
    }
    if (canUse) {
        rosterId = x3_battleRosterEntryIdGet(0, roster);
        x3_unitUseItemOnTargets(rosterId, rosterId, itemId);
        if (!x3_cheat_no_item_consume()) {
            x3_inventoryCountAdd(0, itemId, -1);
        }
    }
    return canUse;
}

/* Uses item (category 0) on character: checks the relevant stat caps for the item's effect bits (classFlags),
 * applies it and removes one from the inventory. The whole-party target (ITEM_TARGETS_PARTY) is
 * delegated to itemPartyUse with a tail call. */
s32 x3_itemCharacterUse(s32 character, s32 itemId) {
    ItemData *item = x3_itemDataGet(0, itemId);
    s32 canUse = 0;
    BattleStats *status;
    ExpRecord *expRecord;
    s32 classFlags;
    u16 raisedStats;
    s32 newCount;

    if (item->consumable.flags & ITEM_TARGETS_PARTY) {
        return x3_itemPartyUse(item, itemId);
    }

    status = x3_unitGetValueById(character);
    expRecord = &x3_gExpRecords[character - 1];
    classFlags = item->consumable.classFlags;

    if ((classFlags & ITEM_RESTORES_HP) && status->hp != status->maxHp) {
        canUse = 1;
    }
    if ((classFlags & ITEM_RESTORES_EP) && status->ep != status->maxEp) {
        canUse = 1;
    }
    if ((classFlags & ITEM_RESTORES_EXPERIENCE) && expRecord->skillPoints < 99999) {
        canUse = 1;
    }
    if (classFlags & ITEM_RESTORES_STATS) {
        raisedStats = item->consumable.actionMask;
        if ((raisedStats & ITEM_RAISES_PHYS_ATTACK) && status->physAttack < 999) {
            canUse = 1;
        }
        if ((raisedStats & ITEM_RAISES_PHYS_DEFENCE) && status->physDefence < 999) {
            canUse = 1;
        }
        if ((raisedStats & ITEM_RAISES_HIT_RATE) && status->hitRate < 99) {
            canUse = 1;
        }
        if ((raisedStats & ITEM_RAISES_EVADE_RATE) && status->evadeRate < 99) {
            canUse = 1;
        }
        if ((raisedStats & ITEM_RAISES_MAG_ATTACK) && status->magAttack < 999) {
            canUse = 1;
        }
        if ((raisedStats & ITEM_RAISES_MAG_DEFENCE) && status->magDefence < 999) {
            canUse = 1;
        }
        if ((raisedStats & ITEM_RAISES_ROLL_BIAS) && status->speed < 99) {
            canUse = 1;
        }
        if ((raisedStats & ITEM_RAISES_CRIT_RATE) && status->critRate < 99) {
            canUse = 1;
        }
        if ((raisedStats & ITEM_RAISES_MAX_HP) && status->maxHp < 9999) {
            canUse = 1;
        }
        if ((raisedStats & ITEM_RAISES_MAX_EP) && status->maxEp < 999) {
            canUse = 1;
        }
        if ((raisedStats & ITEM_RAISES_GAUGE) && status->gaugePercent < 100) {
            canUse = 1;
        }
    }
    if (classFlags & ITEM_ALWAYS_USABLE) {
        canUse = 1;
    }

    if (canUse) {
        newCount = x3_inventoryCountGet(0, itemId) - 1;
        if (newCount < 0) {
            newCount = 0;
        }
        x3_unitUseItemOnTargets(character, character, itemId);
        if (!x3_cheat_no_item_consume()) {
            x3_itemCountSet(0, itemId, newCount);
        }
    }
    return canUse;
}

/* The zero-terminated list of values 1..7 characterSlotValuesCollect tests. */
const u8 x3_gCharacterSlotValues[] = {1, 2, 3, 4, 5, 6, 7, 0};

/* Copies every value of gCharacterSlotValues that etherIsLearned accepts for character into values[];
   returns the count. */
s32 x3_characterSlotValuesCollect(s32 character, u8 *values) {
    s32 i;
    s32 count;

    count = 0;
    for (i = 0; x3_gCharacterSlotValues[i] != 0; i++) {
        if (x3_etherIsLearned(character, x3_gCharacterSlotValues[i]) != 0) {
            values[count] = x3_gCharacterSlotValues[i];
            count++;
        }
    }
    return count;
}

/* Out-of-battle use of a healing entry of the EP-cost slot table (battleEtherEntryGet): whole-party entries
   (ITEM_TARGETS_PARTY) are usable when any roster-0 member is below max HP, the others when character is; then
   applies it (unitUseEtherOnTargets). casterId is only forwarded to unitUseEtherOnTargets. */
s32 x3_etherHealUse(s32 casterId, s32 character, s32 slotId) {
    s32 i, count;
    s32 needsHeal;
    s32 rosterId;
    BattleStats *stats;

    needsHeal = 0;
    if (x3_battleEtherEntryGet(slotId)->flags & ITEM_TARGETS_PARTY) {
        count = x3_battleRosterEntryIdCountGet(0);
        for (i = 0; i < count; i++) {
            rosterId = x3_battleRosterEntryIdGet(i, 0);
            stats = x3_unitGetValueById(rosterId);
            if (stats->hp != stats->maxHp) {
                needsHeal = 1;
                break;
            }
        }
    } else {
        stats = x3_unitGetValueById(character);
        needsHeal = (stats->hp != stats->maxHp);
    }
    if (needsHeal) {
        x3_unitUseEtherOnTargets(casterId, character, slotId);
    }
    return needsHeal;
}

/* The EquipRecord.equipType each of the slots 2..4 takes ({4, 2, 1}, indexed by slot - 2; the shop screen
   (shopScreen.c) keeps its own copy, gEquipKindTypes). */
extern u8 x3_gEquipSlotKindTypes[];

/* Collects into itemIds[] every item id 1..0xBF character can put into slot: slot 0 refuses descriptors with flags
   bit 1, slots 5 and 6 take only items whose descriptor names that slot, slots 2..4 only their equipment type.
   Returns the count. */
s32 x3_equipCandidatesCollect(s32 character, u8 *itemIds, s32 slot) {
    s32 kind;
    s32 count;
    s32 itemId;

    count = 0;
    kind = x3_slotKindResolve(slot);
    for (itemId = 1; itemId < 0xC0; itemId++) {
        if (!x3_itemCharacterCanEquip(character, kind, itemId)) {
            continue;
        }
        if (slot == 0 && (x3_equipDescriptorGet(itemId)->flags & 2)) {
            continue;
        }
        if (slot == 5 && x3_equipDescriptorGet(itemId)->flags != 1) {
            continue;
        }
        if (slot == 6 && x3_equipDescriptorGet(itemId)->flags != 0) {
            continue;
        }
        if ((u32)(slot - 2) < 3 && x3_itemDataGet(kind, itemId)->equipment.equipType != x3_gEquipSlotKindTypes[slot - 2]) {
            continue;
        }
        itemIds[count++] = itemId;
    }
    return count;
}

/* Fills the equip menu table for character's slot: a blank "take off" row first for slots 1..4 and 9, then every
   item equipCandidatesCollect lists. An item the inventory has none of is listed only when a party member wears it;
   its key gets 0x100 (greyed) then, and when the character cannot equip it. The cursor lands on the item equipped
   now; the keys start at 0x102 instead of 2 for slot 6 when slot 5's item has a paired item. */
void x3_equipMenuTableFill(PagedTable *table, s32 character, u8 *itemIds, s32 slot) {
    s32 kind;
    s32 count;
    s32 baseKey;
    s32 entry;
    s32 cursor;
    s32 i;
    s32 itemId;
    s32 key;

    baseKey = 2;
    kind = x3_slotKindResolve(slot);
    count = x3_equipCandidatesCollect(character, itemIds, slot);
    if (slot == 6 && x3_equipDescriptorGet(*x3_equipSlotGet(character, 5))->pairedItemId != 0) {
        baseKey = 2 | PAGED_TABLE_KEY_DISABLED;
    }
    entry = 0;
    if ((slot >= 1 && slot <= 4) || slot == 9) {
        x3_pagedTableSetEntry(table, entry++, 0, 2);
    }
    cursor = -1;
    if (count != 0) {
        for (i = 0; i < count; i++) {
            key = baseKey;
            itemId = itemIds[i];
            if (kind != 7 && *x3_equipSlotGet(character, slot) == itemId) {
                cursor = entry;
            } else if (kind == 7) {
                if (x3_unitSkillHas(character, itemId)) {
                    if (cursor == -1) {
                        cursor = entry;
                    }
                } else if (x3_itemCountGet(7, itemId) == 0) {
                    if (!x3_unitSkillAnyHas(itemId)) {
                        continue;
                    }
                    key |= PAGED_TABLE_KEY_DISABLED;
                }
            } else if (x3_itemCountGet(kind, itemId) == 0) {
                if (!x3_equipItemWearerCount(kind, itemId)) {
                    continue;
                }
                key |= PAGED_TABLE_KEY_DISABLED;
            }
            if (!x3_itemCharacterCanEquip(character, kind, itemId)) {
                key |= PAGED_TABLE_KEY_DISABLED;
            }
            x3_pagedTableSetEntry(table, entry++, PAGED_TABLE_VALUE(itemId), (u16)key);
        }
        x3_pagedTableSetTextBox(table, 0, 0xA0, 0x19);
        table->flags |= 4;
    }
    if (cursor == -1) {
        cursor = 0;
    }
    x3_pagedTableSetCount(table, entry);
    x3_pagedTableSeek(table, (u16)cursor);
    x3_pagedTableUpdatePending(table);
    table->flags |= 4;
    x3_pagedTableSetTextBox(table, 0, 0xB0, 0x16);
    table->navOptions |= 0x80;
}

/* Counts the party members (rosters 0 and 1) who have itemId equipped in a slot of slotKind. */
s32 x3_equipItemWearerCount(s32 slotKind, s32 itemId) {
    s32 roster;
    s32 count;
    s32 i;
    s32 rosterCount;
    s32 entryId;

    count = 0;
    for (roster = 0; roster < 2; roster++) {
        rosterCount = x3_battleRosterEntryIdCountGet(roster);
        for (i = 0; i < rosterCount; i++) {
            entryId = x3_battleRosterEntryIdGet(i, roster);
            if (x3_equipItemIsWorn(entryId, slotKind, itemId)) {
                count++;
            }
        }
    }
    return count;
}

/* Whether any party member (rosters 0 and 1) has itemId equipped in a slot of slotKind. */
s32 x3_equipItemWornByParty(s32 slotKind, s32 itemId) {
    s32 roster;
    s32 i;
    s32 rosterCount;
    s32 entryId;

    for (roster = 0; roster < 2; roster++) {
        rosterCount = x3_battleRosterEntryIdCountGet(roster);
        for (i = 0; i < rosterCount; i++) {
            entryId = x3_battleRosterEntryIdGet(i, roster);
            if (x3_equipItemIsWorn(entryId, slotKind, itemId)) {
                return 1;
            }
        }
    }
    return 0;
}

/* The packed slot byte of the skill board at page and row of character: byte (page >> 1) * 8 + row of the character's
   record in gBattleRosterTable. The original read it through a flat byte view with a record stride of 0x24, which is
   the same byte. Page 0..3 and row 0..7 stay inside the 0x20 bytes of the record. */
static u8 *skillBoardSlotByte(s32 character, s32 page, s32 row) {
    return &x3_gBattleRosterTable.characters[character].recordSlotBits[((page >> 1) * 8) + row];
}

/* Whether the skill-board bit of character at page, row and column is set: bit column (+4 on odd pages) of the
   packed slot byte of that row. */
s32 x3_skillBoardRowBitTest(s32 character, s32 page, s32 row, s32 column) {
    s32 selectedBits;
    u8 *packedSlotByte;

    packedSlotByte = skillBoardSlotByte(character, page, row);
    selectedBits = (*packedSlotByte) & (1 << (column + ((page & 1) * 4)));
    return selectedBits != 0;
}

void x3_skillBoardNodeLearn(s32 character, s32 page, s32 row, s32 column);

/* Learns the row-7 node (column 0) of a page of character. */
void x3_skillBoardLastRowNodeLearn(s32 character, s32 page) {
    x3_skillBoardNodeLearn(character, page, 7, 0);
}

/* Tests whether the row-7 node of a page of character is learned. */
s32 x3_skillBoardLastRowNodeTest(s32 character, s32 page) {
    return x3_skillBoardRowBitTest(character, page, 7, 0);
}

/* Skill-board nibble of character at page and row: odd pages use the high nibble of the packed slot byte. */
s32 x3_skillBoardRowNibbleGet(s32 character, s32 page, s32 row) {
    u8 slotBits;
    slotBits = *skillBoardSlotByte(character, page, row);
    if (page & 1) {
        slotBits >>= 4;
    }
    return slotBits & 0xF;
}

/* Whether gBattleRosterTable.unlockFlags has unlockBit set: 0x04, 0x08 and 0x10 open rows 1-2, 3-4 and 5-6 of the
   skill-board pages 2 and 3. */
static inline s32 skillBoardRowsUnlocked(s32 unlockBit) {
    return (x3_gBattleRosterTable.unlockFlags & unlockBit) != 0;
}

/* Whether the skill-board row of character at page is open: row 7 needs every node of rows 0..6 learned (row 0 is
   shared by both pages of a pair); on pages 0 and 1 a row opens once every node of the row before it is learned; on
   pages 2 and 3 the unlock flags open rows 1-2, 3-4 and 5-6. learned holds the all-learned flag in the row 7 loop and
   the previous row's nibble below (one variable: a separate one lets the compiler drop the sltu of learned != 0). */
s32 x3_skillBoardRowAvailable(s32 character, s32 page, s32 row) {
    s32 learned;
    s32 previousPage;
    s32 i;

    if (row == 7) {
        learned = 0;
        for (i = 0; i < 7; i++) {
            if (x3_skillBoardRowNibbleGet(character, (i != 0) ? page : (page & ~1), i) == 0xF) {
                learned = 1;
            } else {
                learned = 0;
                break;
            }
        }
        return learned != 0;
    }
    if (page >= 2) {
        switch (row) {
        case 0:
        default: return 0;
        case 1:
        case 2: return skillBoardRowsUnlocked(0x4);
        case 3:
        case 4: return skillBoardRowsUnlocked(0x8);
        case 5:
        case 6: return skillBoardRowsUnlocked(0x10);
        }
    }
    if (row == 0) {
        return 1;
    }
    previousPage = page;
    if (row == 1) {
        previousPage -= page & 1;
    }
    learned = x3_skillBoardRowNibbleGet(character, previousPage, row - 1);
    return learned == 0xF;
}

/* Slot kind of a mode: 8 for modes 0 and 1, 7 from mode 2 up. The first argument is not read; the callers pass the
   character or the slot source there. */
s32 x3_slotKindFromMode(s32 unused, s32 mode) {
    return (!(mode < 2)) ? (7) : (8);
}

/* Whether the skill-board cell at page and row can be shown: every row of pages 0 and 1 except row 0 of page 1;
   rows 1-2, 3-4 and 5-6 of pages 2 and 3 once their unlock flag is set. */
s32 x3_skillBoardRowVisible(s32 character, s32 page, s32 row) {
    if ((page == 0) || (page == 1)) {
        if ((row == 0) && (page == 0)) {
            return 1;
        }
        if (row == 7) {
            return 1;
        }
        return (row >= 1) && (row <= 6);
    }
    if ((page == 2) || (page == 3)) {
        switch (row) {
        case 1:
        case 2: return skillBoardRowsUnlocked(0x4);
        case 3:
        case 4: return skillBoardRowsUnlocked(0x8);
        case 5:
        case 6: return skillBoardRowsUnlocked(0x10);
        }
    }
    return 0;
}

/* Skill-board node entries {type << 8 | value} of characters 1..7: pages 0 and 1 by [character - 1][page][row][column]
   (rows 0..7), pages 2 and 3 by [character - 1][page & 1][row - 1] (rows 1..6), each with its own cost. The costs of
   the pages 0 and 1 nodes depend on the row only: gSkillBoardRowCosts[row] (25, 35, 50, 70, 100, 200, 300). */
const u16 x3_gSkillBoardNodes[7][2][8][4] = {
    {
        /* character 1 */
        {
            {0x0117, 0x010A, 0x0124, 0x0136},
            {0x0114, 0x0115, 0x0116, 0x010B},
            {0x010E, 0x0061, 0x0061, 0x005D},
            {0x0125, 0x0137, 0x0127, 0x0139},
            {0x011B, 0x011C, 0x011D, 0x011E},
            {0x0126, 0x0138, 0x010F, 0x005D},
            {0x010C, 0x0128, 0x013A, 0x013F},
            {0x014B, 0x0000, 0x0000, 0x0000},
        },
        {
            {0x0000, 0x0000, 0x0000, 0x0000},
            {0x0205, 0x0059, 0x005D, 0x005F},
            {0x0207, 0x004F, 0x005F, 0x0060},
            {0x0209, 0x0059, 0x0051, 0x0066},
            {0x0204, 0x0146, 0x0052, 0x0053},
            {0x0201, 0x020A, 0x0059, 0x005D},
            {0x0202, 0x0206, 0x0050, 0x0066},
            {0x014E, 0x0000, 0x0000, 0x0000},
        },
    },
    {
        /* character 2 */
        {
            {0x020C, 0x0059, 0x005C, 0x005F},
            {0x0059, 0x005F, 0x005F, 0x0065},
            {0x0213, 0x005F, 0x005F, 0x0065},
            {0x0059, 0x005F, 0x0060, 0x0063},
            {0x0214, 0x0060, 0x0063, 0x0065},
            {0x0211, 0x005F, 0x005F, 0x0065},
            {0x020E, 0x0212, 0x005D, 0x005F},
            {0x0149, 0x0000, 0x0000, 0x0000},
        },
        {
            {0x0000, 0x0000, 0x0000, 0x0000},
            {0x0059, 0x005F, 0x0064, 0x0064},
            {0x004F, 0x0052, 0x005C, 0x005F},
            {0x0253, 0x005F, 0x0064, 0x0064},
            {0x0053, 0x0059, 0x005F, 0x0064},
            {0x0215, 0x005F, 0x0064, 0x0066},
            {0x020F, 0x0254, 0x005D, 0x005F},
            {0x0151, 0x0000, 0x0000, 0x0000},
        },
    },
    {
        /* character 3 */
        {
            {0x0124, 0x012A, 0x0130, 0x0136},
            {0x0127, 0x012D, 0x0133, 0x0139},
            {0x0125, 0x012B, 0x0131, 0x0137},
            {0x0128, 0x012E, 0x0134, 0x013A},
            {0x0126, 0x012C, 0x0132, 0x0138},
            {0x0129, 0x012F, 0x0135, 0x013B},
            {0x0120, 0x0121, 0x005E, 0x005E},
            {0x014C, 0x0000, 0x0000, 0x0000},
        },
        {
            {0x0000, 0x0000, 0x0000, 0x0000},
            {0x0219, 0x0059, 0x005F, 0x005F},
            {0x0218, 0x021B, 0x005F, 0x005F},
            {0x0114, 0x0115, 0x0116, 0x0117},
            {0x021A, 0x013E, 0x0050, 0x005F},
            {0x0216, 0x0146, 0x005B, 0x005E},
            {0x0217, 0x021C, 0x004F, 0x0051},
            {0x014A, 0x0000, 0x0000, 0x0000},
        },
    },
    {
        /* character 4 */
        {
            {0x021D, 0x0059, 0x005C, 0x0060},
            {0x0059, 0x0060, 0x0062, 0x0064},
            {0x0255, 0x0060, 0x0062, 0x0064},
            {0x005A, 0x0060, 0x0062, 0x0064},
            {0x021E, 0x005A, 0x005D, 0x0060},
            {0x021F, 0x0115, 0x005B, 0x0060},
            {0x0256, 0x005B, 0x005E, 0x0060},
            {0x014F, 0x0000, 0x0000, 0x0000},
        },
        {
            {0x0000, 0x0000, 0x0000, 0x0000},
            {0x0221, 0x005F, 0x0063, 0x0063},
            {0x0059, 0x005C, 0x005F, 0x0066},
            {0x0222, 0x0059, 0x005C, 0x0052},
            {0x0224, 0x0053, 0x005F, 0x0065},
            {0x0223, 0x0229, 0x0114, 0x005F},
            {0x0225, 0x005F, 0x005D, 0x0066},
            {0x0148, 0x0000, 0x0000, 0x0000},
        },
    },
    {
        /* character 5 */
        {
            {0x022D, 0x005F, 0x0061, 0x0060},
            {0x022B, 0x005F, 0x0061, 0x0063},
            {0x0234, 0x0059, 0x005F, 0x0061},
            {0x0232, 0x0053, 0x005F, 0x0066},
            {0x0231, 0x0050, 0x0052, 0x005F},
            {0x022E, 0x0233, 0x0054, 0x005C},
            {0x0236, 0x0051, 0x005D, 0x005F},
            {0x014C, 0x0000, 0x0000, 0x0000},
        },
        {
            {0x0000, 0x0000, 0x0000, 0x0000},
            {0x0059, 0x0060, 0x0062, 0x0064},
            {0x0235, 0x0059, 0x0060, 0x0062},
            {0x0257, 0x005A, 0x005C, 0x0060},
            {0x005A, 0x0060, 0x0062, 0x0064},
            {0x022F, 0x0060, 0x0062, 0x0065},
            {0x0237, 0x0258, 0x005B, 0x005D},
            {0x014D, 0x0000, 0x0000, 0x0000},
        },
    },
    {
        /* character 6 */
        {
            {0x0238, 0x0239, 0x012A, 0x0130},
            {0x010B, 0x0059, 0x005C, 0x0060},
            {0x0115, 0x0116, 0x0119, 0x011A},
            {0x010E, 0x023D, 0x0243, 0x005F},
            {0x0240, 0x0111, 0x0113, 0x005D},
            {0x0244, 0x0241, 0x010C, 0x0050},
            {0x0242, 0x023E, 0x023B, 0x0051},
            {0x0150, 0x0000, 0x0000, 0x0000},
        },
        {
            {0x0000, 0x0000, 0x0000, 0x0000},
            {0x013C, 0x0118, 0x0061, 0x005C},
            {0x0114, 0x0117, 0x011B, 0x011C},
            {0x012D, 0x0133, 0x012B, 0x0131},
            {0x013D, 0x012E, 0x0134, 0x0112},
            {0x012C, 0x0132, 0x012F, 0x0135},
            {0x0122, 0x0120, 0x0121, 0x005D},
            {0x0149, 0x0000, 0x0000, 0x0000},
        },
    },
    {
        /* character 7 */
        {
            {0x0248, 0x005C, 0x005F, 0x0061},
            {0x012A, 0x0130, 0x0136, 0x005F},
            {0x0249, 0x0061, 0x0063, 0x0065},
            {0x012B, 0x0131, 0x0137, 0x0061},
            {0x024B, 0x012C, 0x0132, 0x0138},
            {0x024C, 0x024E, 0x0050, 0x005F},
            {0x0246, 0x024F, 0x005D, 0x0066},
            {0x0147, 0x0000, 0x0000, 0x0000},
        },
        {
            {0x0000, 0x0000, 0x0000, 0x0000},
            {0x0101, 0x010A, 0x0104, 0x0062},
            {0x0102, 0x005C, 0x0061, 0x0065},
            {0x0119, 0x011A, 0x0117, 0x0062},
            {0x0105, 0x010E, 0x010D, 0x0061},
            {0x0103, 0x0108, 0x010B, 0x011E},
            {0x0106, 0x005D, 0x0061, 0x0066},
            {0x014E, 0x0000, 0x0000, 0x0000},
        },
    },
};

const SkillBoardUpperRow x3_gSkillBoardUpperNodes[7][2][6] = {
    {
        /* character 1 */
        {
            {{0x012A, 0x0130, 0x0059, 0x005C}, {50, 50, 50, 50}},
            {{0x012D, 0x0133, 0x0118, 0x0061}, {50, 50, 50, 40}},
            {{0x012B, 0x0131, 0x0119, 0x011A}, {100, 100, 150, 150}},
            {{0x012E, 0x0134, 0x0111, 0x0112}, {150, 150, 100, 100}},
            {{0x012C, 0x0132, 0x0120, 0x0121}, {300, 300, 400, 400}},
            {{0x013C, 0x013D, 0x0107, 0x0110}, {400, 400, 999, 800}},
        },
        {
            {{0x005F, 0x0060, 0x0061, 0x0062}, {40, 40, 40, 40}},
            {{0x005F, 0x0060, 0x0061, 0x0062}, {40, 40, 40, 40}},
            {{0x005F, 0x0060, 0x0061, 0x0062}, {80, 80, 80, 80}},
            {{0x0059, 0x005C, 0x0063, 0x0063}, {100, 100, 80, 80}},
            {{0x0054, 0x005A, 0x005C, 0x0066}, {400, 300, 300, 250}},
            {{0x0129, 0x012F, 0x0135, 0x013B}, {400, 400, 400, 400}},
        },
    },
    {
        /* character 2 */
        {
            {{0x0101, 0x0104, 0x011D, 0x0117}, {50, 70, 40, 40}},
            {{0x0140, 0x0118, 0x013E, 0x011E}, {30, 40, 40, 40}},
            {{0x0102, 0x0105, 0x010B, 0x0108}, {100, 150, 80, 100}},
            {{0x010D, 0x010E, 0x0111, 0x0112}, {100, 100, 100, 100}},
            {{0x0103, 0x0106, 0x010C, 0x0109}, {300, 400, 200, 300}},
            {{0x013D, 0x0120, 0x0110, 0x0054}, {400, 400, 800, 400}},
        },
        {
            {{0x005F, 0x005F, 0x0061, 0x0061}, {40, 40, 40, 40}},
            {{0x0127, 0x012D, 0x0133, 0x0139}, {70, 70, 70, 70}},
            {{0x0119, 0x011A, 0x011B, 0x011C}, {150, 150, 150, 150}},
            {{0x0128, 0x012E, 0x0134, 0x013A}, {150, 150, 150, 150}},
            {{0x0114, 0x0115, 0x0116, 0x0113}, {400, 400, 400, 300}},
            {{0x0129, 0x012F, 0x0135, 0x013B}, {400, 400, 400, 400}},
        },
    },
    {
        /* character 3 */
        {
            {{0x010A, 0x0118, 0x011E, 0x0061}, {40, 40, 40, 40}},
            {{0x010B, 0x011D, 0x0062, 0x0062}, {70, 50, 40, 40}},
            {{0x0119, 0x011A, 0x011B, 0x011C}, {150, 150, 150, 150}},
            {{0x010D, 0x0113, 0x0111, 0x0112}, {100, 100, 100, 100}},
            {{0x010C, 0x013F, 0x0062, 0x0062}, {200, 300, 250, 250}},
            {{0x013C, 0x013D, 0x0122, 0x0110}, {400, 400, 800, 800}},
        },
        {
            {{0x005F, 0x0060, 0x0061, 0x0062}, {40, 40, 40, 40}},
            {{0x0059, 0x005C, 0x005F, 0x005F}, {50, 50, 40, 40}},
            {{0x0060, 0x0060, 0x0063, 0x0063}, {80, 80, 80, 80}},
            {{0x0059, 0x005C, 0x005F, 0x005F}, {100, 100, 80, 80}},
            {{0x0052, 0x0053, 0x0054, 0x0063}, {400, 400, 400, 250}},
            {{0x005A, 0x005C, 0x005F, 0x005F}, {300, 300, 250, 250}},
        },
    },
    {
        /* character 4 */
        {
            {{0x0101, 0x0104, 0x011D, 0x0117}, {50, 70, 40, 40}},
            {{0x0140, 0x0118, 0x013E, 0x011E}, {30, 40, 40, 40}},
            {{0x0102, 0x0105, 0x0113, 0x0108}, {100, 150, 100, 100}},
            {{0x010D, 0x010E, 0x0111, 0x0112}, {100, 100, 100, 100}},
            {{0x0103, 0x0106, 0x013F, 0x0109}, {300, 400, 300, 300}},
            {{0x0116, 0x0110, 0x004F, 0x0054}, {400, 800, 400, 400}},
        },
        {
            {{0x005F, 0x005F, 0x0061, 0x0061}, {40, 40, 40, 40}},
            {{0x0127, 0x012D, 0x0133, 0x0139}, {70, 70, 70, 70}},
            {{0x0119, 0x011A, 0x011B, 0x011C}, {150, 150, 150, 150}},
            {{0x0128, 0x012E, 0x0134, 0x013A}, {150, 150, 150, 150}},
            {{0x013C, 0x013D, 0x0120, 0x0121}, {400, 400, 400, 400}},
            {{0x0129, 0x012F, 0x0135, 0x013B}, {400, 400, 400, 400}},
        },
    },
    {
        /* character 5 */
        {
            {{0x0101, 0x0104, 0x010A, 0x0117}, {50, 70, 40, 40}},
            {{0x0140, 0x0118, 0x013E, 0x011E}, {30, 40, 40, 40}},
            {{0x0102, 0x0105, 0x010B, 0x0108}, {100, 150, 80, 100}},
            {{0x010D, 0x010E, 0x0111, 0x0112}, {100, 100, 100, 100}},
            {{0x0103, 0x0106, 0x010C, 0x0109}, {300, 400, 200, 300}},
            {{0x013D, 0x0122, 0x0110, 0x004F}, {400, 800, 800, 400}},
        },
        {
            {{0x0124, 0x012A, 0x0130, 0x0136}, {50, 50, 50, 50}},
            {{0x0127, 0x012D, 0x0133, 0x0139}, {70, 70, 70, 70}},
            {{0x0125, 0x012B, 0x0131, 0x0137}, {100, 100, 100, 100}},
            {{0x0128, 0x012E, 0x0134, 0x013A}, {150, 150, 150, 150}},
            {{0x0126, 0x012C, 0x0132, 0x0138}, {300, 300, 300, 300}},
            {{0x0129, 0x012F, 0x0135, 0x013B}, {400, 400, 400, 400}},
        },
    },
    {
        /* character 6 */
        {
            {{0x0140, 0x011D, 0x013E, 0x011E}, {30, 50, 40, 40}},
            {{0x0124, 0x0136, 0x0127, 0x0139}, {50, 50, 70, 70}},
            {{0x010F, 0x010D, 0x0059, 0x005C}, {150, 100, 100, 100}},
            {{0x0125, 0x0137, 0x0128, 0x013A}, {100, 100, 150, 150}},
            {{0x0126, 0x0138, 0x0129, 0x013B}, {300, 300, 400, 400}},
            {{0x0107, 0x0109, 0x013F, 0x0146}, {999, 300, 300, 200}},
        },
        {
            {{0x005F, 0x0060, 0x0061, 0x0062}, {40, 40, 40, 40}},
            {{0x0059, 0x005C, 0x005F, 0x0061}, {50, 50, 40, 40}},
            {{0x005F, 0x0060, 0x0061, 0x0062}, {80, 80, 80, 80}},
            {{0x0059, 0x005C, 0x005F, 0x0061}, {100, 100, 80, 80}},
            {{0x0052, 0x0053, 0x004F, 0x0066}, {400, 400, 400, 250}},
            {{0x005A, 0x005C, 0x005F, 0x0061}, {300, 300, 250, 250}},
        },
    },
    {
        /* character 7 */
        {
            {{0x0140, 0x011D, 0x013E, 0x0118}, {30, 50, 40, 40}},
            {{0x0116, 0x0063, 0x0063, 0x0064}, {50, 40, 40, 40}},
            {{0x0114, 0x0115, 0x011B, 0x011C}, {150, 150, 150, 150}},
            {{0x010F, 0x0111, 0x0112, 0x0113}, {150, 100, 100, 100}},
            {{0x010C, 0x0109, 0x0146, 0x013F}, {200, 300, 200, 300}},
            {{0x013C, 0x013D, 0x0122, 0x0110}, {400, 400, 800, 800}},
        },
        {
            {{0x0059, 0x005C, 0x005F, 0x0061}, {50, 50, 40, 40}},
            {{0x012D, 0x0133, 0x0139, 0x0064}, {70, 70, 70, 40}},
            {{0x005A, 0x005D, 0x0060, 0x0062}, {100, 100, 80, 80}},
            {{0x012E, 0x0134, 0x013A, 0x0066}, {150, 150, 150, 80}},
            {{0x0052, 0x0053, 0x0054, 0x004F}, {400, 400, 400, 400}},
            {{0x0129, 0x012F, 0x0135, 0x013B}, {400, 400, 400, 400}},
        },
    },
};

const u16 x3_gSkillBoardRowCosts[8] = {25, 35, 50, 70, 100, 200, 300, 0};

/* Type (high byte) of the skill-board node at page, row and column of character; 0 for row 0 of pages 2 and up. */
u8 x3_skillBoardNodeTypeGet(s32 character, s32 page, s32 row, s32 column) {
    if (page >= 2) {
        page &= 1;
        row--;
        if (row < 0) {
            return 0;
        }
        return x3_gSkillBoardUpperNodes[character - 1][page][row].nodes[column] >> 8;
    }
    return x3_gSkillBoardNodes[character - 1][page][row][column] >> 8;
}

/* Value (low byte) of the same skill-board node. */
s32 x3_skillBoardNodeValueGet(s32 character, s32 page, s32 row, s32 column) {
    if (page >= 2) {
        page &= 1;
        row--;
        if (row < 0) {
            return 0;
        }
        return (u8)x3_gSkillBoardUpperNodes[character - 1][page][row].nodes[column];
    }
    return (u8)x3_gSkillBoardNodes[character - 1][page][row][column];
}

/* Cost of the skill-board node at page, row and column of character; 0 for row 0 of pages 2 and up. */
u16 x3_skillBoardNodeCostGet(s32 character, s32 page, s32 row, s32 column) {
    if (page >= 2) {
        page &= 1;
        row--;
        if (row < 0) {
            return 0;
        }
        return x3_gSkillBoardUpperNodes[character - 1][page][row].costs[column];
    }
    return x3_gSkillBoardRowCosts[row];
}

#define SKILL_BOARD_ITEM_NODE_FIRST 0x59
#define SKILL_BOARD_ITEM_NODE_LAST 0x66

/* Applies an item node (values 0x59..0x66) of the skill board: uses the item it stands for on character. */
void x3_skillBoardItemNodeApply(s32 character, s32 nodeValue) {
    u8 itemIds[] = {0x37, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x1D, 0x1E, 0x1F, 0x20, 0x22, 0x21, 0x23, 0x24};

    if (nodeValue >= SKILL_BOARD_ITEM_NODE_FIRST && nodeValue <= SKILL_BOARD_ITEM_NODE_LAST) {
        x3_unitUseItemOnTargets(character, character, itemIds[nodeValue - SKILL_BOARD_ITEM_NODE_FIRST]);
    }
}

/* The bytes 3, 4, 5, 6, 7 and three zeros that follow the item id table of skillBoardItemNodeApply in .rodata. They
   are not item ids and nothing in the game reads them. */
const u8 x3_gSkillBoardItemIdTrailer[8] = {3, 4, 5, 6, 7, 0, 0, 0};

/* Learns the skill-board node at page, row and column of character: sets its slot bit, applies the node by type
   and pays its cost from the character's experience points (clamped at 0). */
void x3_skillBoardNodeLearn(s32 character, s32 page, s32 row, s32 column) {
    s32 nodeValue;
    s32 nodeType;
    ExpRecord *expRecord;
    s32 expPoints;

    *skillBoardSlotByte(character, page, row) |= 1 << (column + ((page & 1) * 4));
    nodeType = x3_skillBoardNodeTypeGet(character, page, row, column);
    nodeValue = x3_skillBoardNodeValueGet(character, page, row, column);
    switch (nodeType) {
    case 2: x3_techAttackLearn(character, nodeValue); break;
    case 1: x3_etherLearn(character, nodeValue); break;
    case 0:
        if (x3_skillIsLearned(character, nodeValue) || (nodeValue >= 0x5E && nodeValue <= 0x66)) {
            x3_skillBoardItemNodeApply(character, nodeValue);
        } else {
            x3_skillLearn(character, nodeValue);
        }
        break;
    case 3: x3_specialAttackLearn(character, nodeValue); break;
    }
    expRecord = x3_expRecordGet(character);
    expPoints = expRecord->skillPoints - x3_skillBoardNodeCostGet(character, page, row, column);
    if (expPoints < 0) {
        expPoints = 0;
    }
    expRecord->skillPoints = expPoints;
}

extern EquipDescriptor x3_gEquipDescriptors[];

/* Equipment descriptor of item id; ids from 0xAE on get entry 0. */
EquipDescriptor *x3_equipDescriptorGet(s32 itemId) {
    s32 idx;

    idx = itemId;
    if (idx < 0 || !(idx < 0xAE)) {
        idx = 0;
    }
    return &x3_gEquipDescriptors[idx];
}

/* Char >= 13: returns every installed unit skill (equipment slots 10..19) to the inventory and clears them and the
 * skill count/cost. Returns whether the character had any skill installed. */
s32 x3_unitSkillsClear(s32 character) {
    s32 slot;
    s32 itemId;
    s16 *slotItem;
    s32 hadAny;

    if (character < 0xD) {
        return 0;
    }
    hadAny = x3_gBattleRosterTable.characters[character].skillCount != 0;
    x3_gBattleRosterTable.characters[character].skillCost = 0;
    x3_gBattleRosterTable.characters[character].skillCount = 0;
    for (slot = 0; slot < 0xA; slot++) {
        slotItem = x3_equipSlotGet(character, slot + 0xA);
        itemId = *slotItem;
        if (itemId != 0) {
            x3_inventoryCountAdd(7, itemId, 1);
            x3_battleEntryEquip(character, 8, 0, slot);
        }
    }
    return hadAny;
}

/* True if character (an E.S. unit, id 0xD and up) has skill itemId installed among the first skillCount non-empty
   unit-skill slots (equipment slots 10..19). */
s32 x3_unitSkillHas(s32 character, s32 itemId) {
    s32 skillCount;
    s32 found;
    s32 index;
    s16 value;

    if (character < 0xD) {
        return 0;
    }
    skillCount = x3_gBattleRosterTable.characters[character].skillCount;
    found = 0;
    for (index = 0; index < 0xA && found < skillCount; index++) {
        value = *x3_equipSlotGet(character, index + 0xA);
        if (value == itemId) {
            return 1;
        }
        if (value != 0) {
            found++;
        }
    }
    return 0;
}

/* True if any roster-1 member (the E.S. units) has skill itemId installed. */
s32 x3_unitSkillAnyHas(s32 itemId) {
    s32 count;
    s32 i;
    s32 entryId;

    count = x3_battleRosterEntryIdCountGet(1);
    for (i = 0; i < count; i++) {
        entryId = x3_battleRosterEntryIdGet(i, 1);
        if (x3_unitSkillHas(entryId, itemId)) {
            return 1;
        }
    }
    return 0;
}

/* Installs unit skill itemId into the first empty unit-skill slot of character (an E.S. unit, id 0xD and up) when it
   has fewer than 10 skills, does not have this one yet and its slot-9 part can carry the summed cost. Returns whether
   it was installed. */
s32 x3_unitSkillInstall(s32 character, s32 itemId) {
    ItemData *part;
    ItemData *skill;
    s32 slot;

    if (character < 0xD) {
        return 0;
    }
    if (x3_gBattleRosterTable.characters[character].skillCount >= 0xA) {
        return 0;
    }
    part = x3_itemDataGet(6, *x3_equipSlotGet(character, 9));
    if (part == 0) {
        return 0;
    }
    skill = x3_itemDataGet(7, itemId);
    if (skill == 0) {
        return 0;
    }
    if (x3_unitSkillHas(character, itemId)) {
        return 0;
    }
    if (part->equipment.capacity < skill->equipment.cost + x3_gBattleRosterTable.characters[character].skillCost) {
        return 0;
    }
    for (slot = 0; slot < 0xA; slot++) {
        if (*x3_equipSlotGet(character, slot + 0xA) == 0) {
            x3_battleEntryEquip(character, 8, itemId, slot);
            x3_gBattleRosterTable.characters[character].skillCount++;
            x3_gBattleRosterTable.characters[character].skillCost += skill->equipment.cost;
            return 1;
        }
    }
    return 0;
}

/* Installs unit skill itemId into the first empty unit-skill slot (equipment slots 10..19) of character (an E.S.
   unit, id 0xD and up) without the capacity test of unitSkillInstall, and adds it to the skill count and cost. Returns
   whether it was installed. */
s32 x3_unitSkillInstallUnchecked(s32 character, s32 itemId) {
    ItemData *item;
    s32 slot;

    if (character < 0xD) {
        return 0;
    }
    if (x3_gBattleRosterTable.characters[character].skillCount >= 0xA) {
        return 0;
    }
    item = x3_itemDataGet(7, itemId);
    if (item == 0) {
        return 0;
    }
    for (slot = 0; slot < 0xA; slot++) {
        if (*x3_equipSlotGet(character, slot + 0xA) == 0) {
            x3_battleEntryEquip(character, 8, itemId, slot);
            x3_gBattleRosterTable.characters[character].skillCount++;
            x3_gBattleRosterTable.characters[character].skillCost += item->equipment.cost;
            return 1;
        }
    }
    return 0;
}

/* Removes unit skill itemId from character (an E.S. unit, id 0xD and up): clears its slot and takes it off the skill
   count and summed cost. */
void x3_unitSkillRemove(s32 character, s32 itemId) {
    ItemData *skill;
    s32 slot;

    if (character < 0xD) {
        return;
    }
    if (x3_gBattleRosterTable.characters[character].skillCount == 0) {
        return;
    }
    skill = x3_itemDataGet(7, itemId);
    if (skill == 0) {
        return;
    }
    for (slot = 0; slot < 0xA; slot++) {
        if (*x3_equipSlotGet(character, slot + 0xA) == itemId) {
            x3_battleEntryEquip(character, 8, 0, slot);
            x3_gBattleRosterTable.characters[character].skillCount--;
            x3_gBattleRosterTable.characters[character].skillCost -= skill->equipment.cost;
            return;
        }
    }
}

/* Toggles unit skill itemId on character: if already installed, removes it and returns it to inventory; otherwise
   installs it from inventory when one is held and there is capacity. Returns 1 when it removed or installed it. */
s32 x3_unitSkillToggle(s32 character, s32 itemId) {
    if (x3_unitSkillHas(character, itemId)) {
        x3_unitSkillRemove(character, itemId);
        x3_inventoryCountAdd(7, itemId, 1);
        return 1;
    }
    if (x3_inventoryCountGet(7, itemId) > 0 && x3_unitSkillInstall(character, itemId)) {
        x3_inventoryCountAdd(7, itemId, -1);
        return 1;
    }
    return 0;
}

/* Number of the record's skill slots 10..19 (see main/equipSkill.h) that hold a nonzero value. */
s32 x3_recordActiveSlotCount(s32 recordNumber) {
    s32 slotNumber;
    s32 activeSlotIndex;
    s32 activeSlotCount;

    activeSlotIndex = 0;
    activeSlotCount = 0;
    do {
        slotNumber = activeSlotIndex + 0xA;
        if ((*x3_equipSlotGet(recordNumber, slotNumber)) != 0) {
            activeSlotCount = activeSlotCount + 1;
        }
        activeSlotIndex += 1;
    } while (activeSlotIndex < 0xA);
    return activeSlotCount;
}

unsigned char x3_gPagedEntryKindTable[16] = {0x01, 0x02, 0x03, 0x03, 0x03, 0x01, 0x01, 0x04,
                                          0x05, 0x06, 0x07, 0,    0,    0,    0,    0};

signed char x3_gItemCategoryEquipSlots[16] = {-1, 0, 1, 2, 7, 8, 9, 10, 11, -1, 0, 0, 0, 0, 0, 0};

unsigned char x3_gEquipSlotKindTypes[8] = {0x04, 0x02, 0x01, 0, 0, 0, 0, 0};

EquipDescriptor x3_gEquipDescriptors[176] = {
    {0x02, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00},
    {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x01, 0x18}, {0x01, 0x19}, {0x01, 0x00}, {0x01, 0x00},
    {0x01, 0x00}, {0x01, 0x00}, {0x01, 0x19}, {0x01, 0x00}, {0x01, 0x00}, {0x01, 0x00}, {0x01, 0x00}, {0x01, 0x00},
    {0x02, 0x00}, {0x02, 0x00}, {0x03, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00},
    {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x01, 0x26}, {0x02, 0x00}, {0x01, 0x28},
    {0x02, 0x00}, {0x01, 0x2a}, {0x02, 0x00}, {0x01, 0x2c}, {0x02, 0x00}, {0x01, 0x2e}, {0x02, 0x00}, {0x01, 0x30},
    {0x02, 0x00}, {0x03, 0x00}, {0x03, 0x00}, {0x03, 0x00}, {0x01, 0x35}, {0x02, 0x00}, {0x01, 0x37}, {0x02, 0x00},
    {0x01, 0x39}, {0x02, 0x00}, {0x01, 0x3b}, {0x02, 0x00}, {0x01, 0x35}, {0x01, 0x37}, {0x01, 0x39}, {0x01, 0x3b},
    {0x03, 0x00}, {0x01, 0x42}, {0x02, 0x00}, {0x01, 0x44}, {0x02, 0x00}, {0x01, 0x46}, {0x02, 0x00}, {0x01, 0x48},
    {0x02, 0x00}, {0x01, 0x4a}, {0x02, 0x00}, {0x01, 0x4c}, {0x02, 0x00}, {0x01, 0x4e}, {0x02, 0x00}, {0x01, 0x50},
    {0x02, 0x00}, {0x01, 0x52}, {0x02, 0x00}, {0x01, 0x54}, {0x02, 0x00}, {0x01, 0x56}, {0x02, 0x00}, {0x01, 0x58},
    {0x02, 0x00}, {0x01, 0x5a}, {0x02, 0x00}, {0x01, 0x5c}, {0x02, 0x00}, {0x01, 0x5e}, {0x02, 0x00}, {0x01, 0x60},
    {0x02, 0x00}, {0x00, 0x00}, {0x01, 0x00}, {0x01, 0x00}, {0x01, 0x65}, {0x02, 0x00}, {0x01, 0x67}, {0x02, 0x00},
    {0x02, 0x00}, {0x02, 0x00}, {0x02, 0x00}, {0x02, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x01, 0x00}, {0x01, 0x00},
    {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x01, 0xad}, {0x01, 0xae},
    {0x01, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x02, 0x00}, {0x02, 0x00}, {0x02, 0x00}, {0x01, 0x00}, {0x01, 0x00},
    {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x01, 0x86}, {0x01, 0x87},
    {0x01, 0x88}, {0x01, 0x89}, {0x01, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x01, 0x8d}, {0x01, 0x00}, {0x00, 0x00},
    {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00},
    {0x00, 0x00}, {0x01, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x00, 0x00}, {0x02, 0x00}, {0x01, 0x9f}, {0x02, 0x00},
    {0x01, 0xa1}, {0x02, 0x00}, {0x02, 0x00}, {0x01, 0xa2}, {0x01, 0xa5}, {0x02, 0x00}, {0x01, 0xa6}, {0x01, 0xa7},
    {0x01, 0xa8}, {0x01, 0xa9}, {0x02, 0x00}, {0x02, 0x00}, {0x02, 0x00}, {0x02, 0x00}, {0x02, 0x00}, {0x00, 0x00},
};
