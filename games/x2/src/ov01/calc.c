#include "common.h"
#include "main/xgl_mc_request.h"
#include "main/pt_member.h"
#include "shared.h"
#include "ov01/calc.h"
#include "ov01/data_record_get.h"
#include "ov01/obj_slot.h"
#include "ov01/choice_menu.h"
#include "ov01/data_box.h"
#include "ov01/unit_tbl.h"
#include "ov01/effect_pos.h"
#include "x2_battle_report.h"
#include "x2_battle_tools.h"
#include "x2_cheats.h"
#include "x2_detectors.h"

#include "main/m_math_geom.h"
/*
 * Key limits of the battle entry pools. A key below BATTLE_SLOT_KEY_LIMIT names a party slot (slots 1 to 15,
 * battleSlotGet takes the slot index); keys from BATTLE_POOL_A_KEY_MIN take a pool-A entry, the keys in between
 * a pool-B entry (battleEntryAcquire).
 */
#define BATTLE_SLOT_KEY_LIMIT 16
#define BATTLE_POOL_A_KEY_MIN 141
#define BATTLE_ENTRY_POOL_A_COUNT 8
#define BATTLE_ENTRY_POOL_B_COUNT 5

/* Bit counts and caps of the slot records, the boost gauge, the unit flags and the action stock and step counter. */
#define SLOT_CODE_COUNT 59
#define SLOT_PAIR_COUNT 16
#define SLOT_MARK_COUNT 21
#define SLOT_TOTAL_CAP 99999999
#define SLOT_CAPPED_CAP 99999
#define STAT_CAP_PHYS 999
#define PERCENT_MAX 100
#define UNIT_LEVEL_MAX 3
#define BOOST_PROGRESS_PER_STOCK 50
#define STAT_FLAG_PERCENT_GATE 0x800
#define ACT_STEP_COUNT 4
#define ACT_STEP_HOLD 3

/*
 * Uninitialized storage of this file, in address order (only this file names these labels).
 * boostGaugeParty[0] is the party gauge and boostGaugeParty[1] the rest gauge (boostGaugeSelect picks one).
 */
static BattleUnit battleContextTable[2];
static StatBlock battleStateTable[2];
static StatBlock battleEntryPoolA[BATTLE_ENTRY_POOL_A_COUNT];
static StatBlock battleEntryPoolB[BATTLE_ENTRY_POOL_B_COUNT];
static struct ActStock actStock;
static struct BoostGauge boostGaugeParty[2];
static BattleUnit *tgtTbl[8];
static int tgtIdx;
static int tgtNum;
static struct EventSlot actStepCounter;
static struct BattleResult battleResult;
static BattleUnit partySnapshots[3];
static BattleUnit *partySnapshotPtrs[4];
static unsigned char actEntryFlags[24];
static unsigned char etherDisableFlags[8];

/* The battle blocks: the table that the save image holds (main/xgl_mc_request.h SaveBattleSlots), as blocks. */
extern SaveBattleSlots x2_battleSlotTable;
_Static_assert(sizeof(StatBlock) * 16 == sizeof(SaveBattleSlots), "sixteen battle blocks are the saved table");
#define BATTLE_SLOT_BLOCKS ((StatBlock *)x2_battleSlotTable.words)
extern int x2_startStockCount; /* main/m_se_obj.c */
/*
 * tgtFindFirst's candidate table: tgtNum entries of tgtTbl are filled in target-search
 * order, tgtIdx walks them out one at a time. The gap between tgtTbl and tgtIdx
 * (0x00a57e68..0x00a57e88, 0x20 bytes) is this array's only size evidence.
 */
extern int x2_battleMaskWordTable[];
extern unsigned char x2_slotRecordTable[];
/* Defined in this file (or still asm here). */
void x2_actStockInit(void);
void x2_monsGainInit(void);
void x2_actStepCounterSet(int step);
void x2_calcPara2OrgSub(BattleUnit *owner);
void x2_battleEntryLoad(StatBlock *entry, int key);
/*
 * Binds slot `key` to the battle block of the unit selected by contextIndex
 * (calcUseEtherMenu passes 1 for its targets, every other caller 0) and returns that unit. The slot is exported
 * into the block, the block becomes the unit's stats, and the slot's hp and ep are then clamped to the block's hp
 * cap and ep cap.
 */
BattleUnit *x2_calcTotalParaMenuSub(int key, int contextIndex);
/* calcHp: HP at +0x5C moves by delta, clamped to [0, max] (max is the unaligned int at +0x2); returns 1 while HP stays
 * above 0. calcHpDmg calls it. */
int x2_calcHitParaGet(BattleUnit *owner);
int x2_calcEvadeRate(BattleUnit *owner);
int x2_calcStatResist(BattleUnit *owner, int row, int statBit);
int x2_calcAttackStatusMask(BattleUnit *owner, int statusMask);
/* calcHit: maps the kind byte (+0x7) of a command record to the packed hit mode that calcHpDmg takes; calls calcHitRate
 * for attack kinds. */
int x2_calcHit(struct AttackCommand *action, struct HitRecord *hit);
/* calcDmg: damage of one attack from the attacker's and defender's stats, the command power and the status rows. */
int x2_calcDmg(struct AttackCommand *action, struct HitRecord *hit);
int x2_calcHitItem(struct AttackCommand *command, struct HitRecord *hit);
/* calcDmgItem: the value of one hit on the HP path (mode bits 0x1 and 0x8) or the EP path (bit 0x2): the action amount
 * scales the HP or EP cap, then the stat row 3 gate, the effect sum and the cap decide it. */
int x2_calcDmgItem(struct AttackCommand *command, struct HitRecord *hit, int mode, int resetGate);
int x2_calcHitRowGate(struct AttackCommand *command, struct HitRecord *hit);
signed char x2_unitStateFlagGet(BattleUnit *owner);
void x2_unitEntryKindAdd(BattleUnit *owner, int kind);
int x2_calcBackAttack(struct AttackCommand *action, struct HitRecord *hit);
int x2_calcSkillInit(BattleUnit *unit);
void x2_calcStatTurn(BattleUnit *owner);
signed char x2_calcStatDefTurnGet(int row, int statBit);
int x2_calcStatIdx2Bit(int statIdx);
int x2_calcStatInflictRate(struct AttackCommand *command, BattleUnit **targetSlot, int row, int statBit);
/* calcSkillInitSub: a bonus record flagged 0x8000 adds its value, scaled by calcSkill, to the unit's halfword at +0x8,
 * capped at 999. Other branches not evidenced here. */
void x2_calcSkillInitSub(BattleUnit *unit, int recordIdx);
int x2_calcSkillSub(BattleUnit *unusedUnit, int recordIdx, int flagMask, int codeMask);
SlotRecord *x2_slotRecordGet(BattleUnit *owner);
int x2_slotFlagSet(BattleUnit *owner, int bit);
int x2_slotFlagTest(BattleUnit *owner, int bit);
int x2_slotFlagClear(BattleUnit *owner, int bit);
int x2_slotCodeSet(BattleUnit *owner, int bit);
int x2_slotMarkSet(BattleUnit *owner, int bit);
int x2_slotMarkTest(BattleUnit *owner, int bit);
int x2_slotMarkClear(BattleUnit *owner, int bit);
void x2_calcPara2Org(void);
int x2_calcWct(BattleUnit *obj);
void x2_unitValueReset(BattleUnit *obj);
int x2_tgtFindChk(struct AttackCommand *record, BattleUnit *value);
struct BoostGauge *x2_boostGaugeGet(BattleUnit *unit);
int x2_boostGaugeAddProgress(struct BoostGauge *gauge, int amount);
void x2_brokenEnemyBitSet(int index);
signed char x2_actEntryFlagGet(int index);
signed char x2_calcEtherDisableGet(int index);

static int x2_cheat_is_party_unit(BattleUnit *unit) {
    int idx;

    if (unit == 0) {
        return 0;
    }
    idx = x2_unitNoGet(unit);
    if (idx >= 0) {
        return idx < 3;
    }
    return unit->stats != 0 && unit->stats->key >= 1 && unit->stats->key < BATTLE_SLOT_KEY_LIMIT;
}

static int x2_cheat_is_enemy_unit(BattleUnit *unit) {
    int idx;

    if (unit == 0) {
        return 0;
    }
    idx = x2_unitNoGet(unit);
    if (idx >= 0) {
        return idx >= 3;
    }
    return unit->stats != 0 && unit->stats->key >= BATTLE_SLOT_KEY_LIMIT && unit->stats->key < BATTLE_POOL_A_KEY_MIN;
}

/* Resets the battle work tables: both entry pools, the action stock, the boost gauges, the target list, the result and
 * the flag tables. */
void x2_battleWorkTablesReset(void) {
    int startStock;
    int maxStock;

    memset(battleEntryPoolA, 0, sizeof(battleEntryPoolA));
    memset(battleEntryPoolB, 0, sizeof(battleEntryPoolB));
    x2_actStockInit();
    memset(boostGaugeParty, 0, sizeof(boostGaugeParty));
    startStock = x2_startStockCount;
    boostGaugeParty[0].maxStock = 3;
    boostGaugeParty[0].stock = startStock;
    boostGaugeParty[1].maxStock = 3;
    maxStock = 3;
    if (maxStock <= (signed char)startStock) {
        boostGaugeParty[0].stock = maxStock;
        boostGaugeParty[0].progress = 50;
    }
    if (x2_cheat_max_boost()) {
        boostGaugeParty[0].stock = boostGaugeParty[0].maxStock;
        boostGaugeParty[0].progress = BOOST_PROGRESS_PER_STOCK;
    }
    boostGaugeParty[1].stock = 0;
    memset(tgtTbl, 0, sizeof(tgtTbl));
    tgtIdx = 0;
    tgtNum = 0;
    x2_actStepCounterSet(x2_rnd(2));
    x2_monsGainInit();
    memset(actEntryFlags, 0, 0x11);
    memset(etherDisableFlags, 0, 3);
}

void x2_unitEntryTableClear(BattleUnit *owner) {
    StatBlock *block = owner->stats;

    memset(block->hitZoneKind, 0, sizeof(block->hitZoneKind));
    memset(block->hitZoneMark, 0, sizeof(block->hitZoneMark));
    block->hitZoneCount = 0;
}

void x2_calcComboReset(BattleUnit *owner) {
    StatBlock *block = owner->stats;

    block->comboMask = 0;
    block->comboHits = 0;
}

/* Copies the battleMaskWordTable word of each bit set in stat4 into words, ends the list with 0 and returns the count.
 */
int x2_battleMaskWordsMember(int *words) {
    unsigned short mask;
    int bit;
    int count;

    mask = x2_ptGetStatusBlock()->memberMask;
    count = 0;
    for (bit = 0; bit < 16; bit++) {
        if ((mask >> bit) & 1) {
            words[count] = x2_battleMaskWordTable[bit];
            count++;
        }
    }
    words[count] = 0;
    return count;
}

/* Copies the battleMaskWordTable word of each bit set in stat6 into words, ends the list with 0 and returns the count.
 */
int x2_battleMaskWordsPresent(int *words) {
    unsigned short mask;
    int bit;
    int count;

    mask = x2_ptGetStatusBlock()->presentMask;
    count = 0;
    for (bit = 0; bit < 16; bit++) {
        if ((mask >> bit) & 1) {
            words[count] = x2_battleMaskWordTable[bit];
            count++;
        }
    }
    words[count] = 0;
    return count;
}

/* Returns the first of the eight battleEntryPoolA entries whose key is key, or 0. */
StatBlock *x2_battleEntryFindByKey(int key) {
    int index;

    for (index = 0; index < BATTLE_ENTRY_POOL_A_COUNT; index++) {
        if (battleEntryPoolA[index].key == key) {
            return &battleEntryPoolA[index];
        }
    }
    return 0;
}

/*
 * Allocates the entry for key. A key below 16 takes its pool-A entry when one exists, else the
 * first free pool-A entry; keys 16 to 140 take a free pool-B entry and the rest a free pool-A
 * entry. A free entry is one whose key is 0. Returns the entry, or 0 when none is free.
 */
StatBlock *x2_battleEntryAcquire(BattleUnit *unused, int key) {
    StatBlock *entry;
    int index;

    entry = 0;
    if (key < BATTLE_SLOT_KEY_LIMIT) {
        entry = x2_battleEntryFindByKey(key);
        if (entry != 0) {
            return entry;
        }
        for (index = 0; index < BATTLE_ENTRY_POOL_A_COUNT; index++) {
            if (battleEntryPoolA[index].key == 0) {
                battleEntryPoolA[index].key = key;
                entry = &battleEntryPoolA[index];
                break;
            }
        }
    } else if (key >= BATTLE_POOL_A_KEY_MIN) {
        for (index = 0; index < BATTLE_ENTRY_POOL_A_COUNT; index++) {
            if (battleEntryPoolA[index].key == 0) {
                battleEntryPoolA[index].key = key;
                entry = &battleEntryPoolA[index];
                break;
            }
        }
    } else {
        for (index = 0; index < BATTLE_ENTRY_POOL_B_COUNT; index++) {
            if (battleEntryPoolB[index].key == 0) {
                battleEntryPoolB[index].key = key;
                entry = &battleEntryPoolB[index];
                break;
            }
        }
    }
    return entry;
}

int x2_battleEntryRelease(BattleUnit *owner) {
    StatBlock *block = owner->stats;

    if (block != 0) {
        block->key = 0;
        return 1;
    }
    return 0;
}

/*
 * Exports entry `entry` to `out`: copies the whole entry, stores the byte of the lookup
 * record at +0x17, and for the slots 11 to 15 copies the code and flag marks of the slot
 * into `out` through two owner records.
 */
void x2_calcCopyParaMake(StatBlock *entry, StatBlock *out) {
    BattleUnit entryOwner;
    BattleUnit slotOwner;
    SlotRecord *slotRecord;
    int specialSlotKey;
    int statusKey;
    int markIndex;

    *out = *entry;
    out->inflictBase = ((StatBlock *)x2_batUnitRecordGet(entry->key))->inflictBase;
    if ((unsigned short)entry->key - 0xB < 5U) {
        specialSlotKey = 0xC;
        slotRecord = x2_slotRecordByIndex(entry->key);
        memset(slotRecord->codeBits, 0, 0xC);
        memset(slotRecord->flagBits, 0, 0x10);
        if (entry->linkedSlots[0] >= 1 && entry->linkedSlots[0] < BATTLE_SLOT_KEY_LIMIT) {
            entryOwner.stats = entry;
            slotOwner.stats = x2_battleSlotGet(entry->linkedSlots[0]);
            if (entry->key == specialSlotKey) {
                for (statusKey = 1; statusKey <= SLOT_CODE_COUNT; statusKey++) {
                    if (x2_slotCodeTest(&slotOwner, statusKey) != 0 && (x2_etherRecordGet(statusKey)->flags & 0x4000) != 0) {
                        x2_slotCodeSet(&entryOwner, statusKey);
                    }
                }
            }
            for (statusKey = 1; statusKey < 0x41; statusKey++) {
                if (x2_slotFlagTest(&slotOwner, statusKey) != 0 && (x2_skillRecordGet(statusKey)->slotFlags & 0x8000) != 0 &&
                    (x2_skillRecordGet(statusKey)->slotFlags & 0x2000) != 0) {
                    x2_slotFlagSet(&entryOwner, statusKey);
                }
            }
            for (markIndex = 0; markIndex < 4; markIndex++) {
                statusKey = slotOwner.stats->effectCode[markIndex];
                if (x2_skillRecordGet(statusKey)->slotFlags & 0x8000) {
                    out->effectCode[markIndex] = statusKey;
                }
            }
        }
    }
}

StatBlock *x2_battleSlotGet(int index) {
    if (index <= 0 || index >= BATTLE_SLOT_KEY_LIMIT) {
        return 0;
    }
    return &BATTLE_SLOT_BLOCKS[index - 1];
}

/* Commits the battleEntryPoolA entry found for each key from 1 to 15 through calcPara2OrgSub. */
void x2_calcPara2Org(void) {
    BattleUnit owner;
    StatBlock *entry;
    int key;

    for (key = 1; key < BATTLE_SLOT_KEY_LIMIT; key++) {
        entry = x2_battleEntryFindByKey(key);
        if (entry != 0) {
            owner.stats = entry;
            x2_calcPara2OrgSub(&owner);
        }
    }
}

void x2_calcPara2OrgSub(BattleUnit *owner) {
    StatBlock *block = owner->stats;
    StatBlock *slot = x2_battleSlotGet(block->key);

    slot->hp = block->hp;
    slot->ep = block->ep;
}

/* The first 0x5C bytes of a StatBlock, copied whole from the unit's record. */
typedef struct StatBlockHead StatBlockHead;

struct StatBlockHead {
    unsigned char unmodeled_00[0x2];
    UnalignedS32 maxHp UNALIGNED_MEMBER;
    short maxEp;
    unsigned char unmodeled_08[0x5C - 0x8];
};
_Static_assert(sizeof(StatBlockHead) == 0x5C, "the head of a StatBlock");

void x2_dataPlUnitInit(void) {
    int slotIndex;

    memset(x2_slotRecordTable, 0, 0x400);
    x2_startStockCount = 0;
    for (slotIndex = 1; slotIndex < BATTLE_SLOT_KEY_LIMIT; slotIndex++) {
        StatBlock *slot = x2_battleSlotGet(slotIndex);
        SlotRecord *record = x2_slotRecordByIndex(slotIndex);
        GrowthRecord *growthRow;
        ShortPair *pairRow;
        int valueIndex;

        x2_battleEntryLoad(slot, slotIndex);
        record->expCounter = x2_dataExpTblGet()[slot->expLevel].exp;
        growthRow = x2_growthRecordGet(slotIndex);
        for (valueIndex = 0; valueIndex < 8; valueIndex++) {
            record->growth[valueIndex] = growthRow->start[valueIndex];
        }
        pairRow = x2_slotPairRowGet(slotIndex);
        for (valueIndex = 0; valueIndex < 3; valueIndex++) {
            slot->pairFirst[valueIndex] = pairRow[valueIndex].first;
            slot->pairSecond[valueIndex] = pairRow[valueIndex].second;
        }
        switch (slotIndex) {
        case 11: x2_battleSlotLinkedSlotSet(11, 0, 2); break;
        case 12: x2_battleSlotLinkedSlotSet(12, 0, 6); break;
        case 13: x2_battleSlotLinkedSlotSet(13, 0, 7); break;
        }
        if (slotIndex == 2) {
            record->markBits[0] = 7;
        }
    }
    x2_slotPairSet(1);
}

void x2_battleEntryLoad(StatBlock *entry, int key) {
    memset(entry, 0, sizeof(StatBlock));
    *(StatBlockHead *)entry = *(StatBlockHead *)x2_batUnitRecordGet(key);
    entry->hp = entry->maxHp;
    entry->ep = entry->maxEp;
    entry->key = key;
}

void x2_dataDummySet_00A8B2C8(void) {}

/*
 * Activates the entry of owner for key. A key below 16 exports its entry to the slot
 * battleSlotGet selects; keys 16 to 140 load it; the rest export through the state's
 * slot index, clear three halfwords and record the key. The shared tail sets the
 * entry's unit values and tail-calls calcSkillInit.
 */
void x2_battleEntryActivate(BattleUnit *owner, int key) {
    StatBlock *entry;
    struct BattleState *battleState;
    int unitValue;
    int pairIndex;

    entry = owner->stats;
    if (key < BATTLE_SLOT_KEY_LIMIT) {
        x2_calcCopyParaMake(x2_battleSlotGet(key), entry);
    } else if (key >= BATTLE_POOL_A_KEY_MIN) {
        battleState = x2_manWorkGet();
        x2_calcCopyParaMake(x2_battleSlotGet(battleState->slotIndex), entry);
        for (pairIndex = 2; pairIndex >= 0; pairIndex--) {
            entry->pairFirst[pairIndex] = 0;
        }
        entry->key = key;
    } else {
        x2_battleEntryLoad(entry, key);
    }
    unitValue = x2_calcWct(owner);
    entry->stockCount = 0;
    entry->waitCounter = unitValue;
    entry->unitValueSaved = unitValue;
    entry->effectFlag72 = 3;
    entry->counterGauge = 0;
    entry->esEnergy = 0;
    entry->esEnergyMax = 200;
    x2_calcSkillInit(owner);
    /* PORT: Cheats — Max Stock & E.S. energy refill on battle entry activation for party units. */
    if (x2_cheat_max_stock() && (x2_cheat_is_party_unit(owner) || (key >= BATTLE_POOL_A_KEY_MIN && key <= 143))) {
        entry->stockCount = UNIT_LEVEL_MAX;
        entry->esEnergy = entry->esEnergyMax;
    }
}

/*
 * Binds slot `key` to the battle block of the unit selected by contextIndex
 * (calcUseEtherMenu passes 1 for its targets, every other caller 0) and returns that unit. The slot is exported into
 * the block, the block becomes the unit's stats, and the slot's hp and ep are then clamped to the block's hp cap and ep
 * cap.
 */
BattleUnit *x2_calcTotalParaMenuSub(int key, int contextIndex) {
    BattleUnit *unit;
    StatBlock *block;
    StatBlock *slot;

    x2_calcCopyParaMake(x2_battleSlotGet(key), &battleStateTable[contextIndex]);
    battleContextTable[contextIndex].stats = &battleStateTable[contextIndex];
    x2_calcSkillInit(&battleContextTable[contextIndex]);
    unit = &battleContextTable[contextIndex];
    slot = x2_battleSlotGet(key);
    block = unit->stats;
    if (block->maxHp < slot->hp) {
        slot->hp = block->maxHp;
    }
    if (block->maxEp < slot->ep) {
        slot->ep = block->maxEp;
    }
    return unit;
}

StatBlock *x2_calcTotalParaMenu(int key) {
    return x2_calcTotalParaMenuSub(key, 0)->stats;
}

int x2_calcTakeEpGetMenu(int key, int lookupKey) {
    BattleUnit *unit = x2_calcTotalParaMenuSub(key, 0);
    EtherRecord *entry = x2_etherRecordGet(lookupKey);

    return x2_calcTakeEpGet(unit, entry->tecIndex);
}

/*
 * calcUseEtherMenu: binds the attack's lookup entries to their contexts and runs each
 * target through calcHitDmg and calcHpDmg. The targets are the words battleMaskWordsPresent
 * fills when the flags byte has bit 8, else the one `targetKey`. Every target's slot is
 * committed, the lookup value adjusts the owner's EP, and the slot takes the owner's EP.
 */
int x2_calcUseEtherMenu(int attackerKey, int targetKey, int lookupKey) {
    int words[12];
    struct AttackHit attack;
    BattleUnit *owner;
    EtherRecord *lookup;
    struct TecRecord *technique;
    int count;
    int wordIndex;

    owner = x2_calcTotalParaMenuSub(attackerKey, 0);
    lookup = x2_etherRecordGet(lookupKey);
    attack.command.kind = 3;
    attack.command.actionIdx = lookup->tecIndex;
    attack.command.attacker = owner;
    attack.command.id = lookupKey;
    lookup = x2_etherRecordGet(lookupKey);
    technique = x2_tecRecordGet(lookup->tecIndex);
    if (technique->flags & 8) {
        count = x2_battleMaskWordsPresent(words);
    } else {
        words[0] = targetKey;
        count = 1;
    }
    for (wordIndex = 0; wordIndex < count; wordIndex++) {
        BattleUnit *unit = x2_calcTotalParaMenuSub(words[wordIndex], 1);

        attack.hit.target = unit;
        x2_calcHitDmg(&attack.command, &attack.hit);
        x2_calcHpDmg(attack.command.attacker, attack.hit.target, attack.hit.hitMode.word, attack.hit.damage);
        x2_calcPara2OrgSub(unit);
    }
    lookup = x2_etherRecordGet(lookupKey);
    x2_calcEp(owner, -x2_calcTakeEpGet(owner, lookup->tecIndex));
    x2_battleSlotGet(attackerKey)->ep = owner->stats->ep;
    return 1;
}

/* calcUseItemMenu: the word loop of calcUseEtherMenu without the attack record. Binds each target word, applies
 * calcUseItem to it and commits the slot. */
int x2_calcUseItemMenu(int targetKey, int lookupKey) {
    int words[12];
    struct UsableItemRecord *lookup;
    struct TecRecord *technique;
    int count;
    int remaining;
    int *wordPtr;

    lookup = x2_usableItemRecordGet(lookupKey);
    technique = x2_tecRecordGet(lookup->entry);
    if (technique->flags & 8) {
        count = x2_battleMaskWordsPresent(words);
    } else {
        words[0] = targetKey;
        count = 1;
    }
    if (count > 0) {
        remaining = count;
        wordPtr = words;
        do {
            BattleUnit *unit;

            remaining--;
            unit = x2_calcTotalParaMenuSub(*wordPtr, 0);
            wordPtr++;
            x2_calcUseItem(0, unit, lookupKey);
            x2_calcPara2OrgSub(unit);
        } while (remaining != 0);
    }
    if (!x2_cheat_no_item_consume()) {
        x2_dataBoxDecCategory1(lookupKey);
    }
    return 1;
}

/* dataEtherLearnSet: sets flag `flag` (1 to 64) of the slot's flag set. unitLearnMaskSet calls it for each set bit of a
 * mask. */
void x2_dataEtherLearnSet(int key, int flag) {
    BattleUnit *unit = x2_calcTotalParaMenuSub(key, 0);

    x2_slotFlagSet(unit, flag);
}

/* dataEtherLearnGet: true when flag `flag` of the slot's flag set is set. unitLearnMaskGet calls it. */
int x2_dataEtherLearnGet(int key, int flag) {
    BattleUnit *unit = x2_calcTotalParaMenuSub(key, 0);

    return x2_slotFlagTest(unit, flag);
}

/* dataEtherLearnClear: clears flag `flag` of the slot's flag set. unitLearnMaskSet calls it for each clear bit of a
 * mask. */
void x2_dataEtherLearnClear(int key, int flag) {
    BattleUnit *unit = x2_calcTotalParaMenuSub(key, 0);

    x2_slotFlagClear(unit, flag);
}

/* battleUnitHasEffectCode: true when the unit in slot `key` has effect code `code` (calcSkillEquChk).
 * unitFileIdGet calls it with code 0x3F. */
int x2_battleUnitHasEffectCode(int key, int code) {
    BattleUnit *unit = x2_calcTotalParaMenuSub(key, 0);

    return x2_calcSkillEquChk(unit, code);
}

/* dataSkillLearnSet: sets effect code `code` (1 to 59) of the slot. configLearnAllApply calls it for keys 1 to 10 and
 * codes 1 to 59. */
int x2_dataSkillLearnSet(int key, int code) {
    BattleUnit *unit = x2_calcTotalParaMenuSub(key, 0);

    return x2_slotCodeSet(unit, code);
}

/* dataSkillLearnGet: true when effect code `code` (1 to 59) of the slot is set. */
int x2_dataSkillLearnGet(int key, int code) {
    BattleUnit *unit = x2_calcTotalParaMenuSub(key, 0);

    return x2_slotCodeTest(unit, code);
}

/*
 * Set, test and clear of the 21-entry mark set at +0x3E of the slot record (slotMarkSet sets,
 * slotMarkTest tests, slotMarkClear clears). configLearnAllApply tail-calls battleSlotMarkSet with (2, 4).
 */
/* battleSlotMarkSet: sets mark `mark` (1 to 21) of the slot's mark set. */
void x2_battleSlotMarkSet(int key, int mark) {
    x2_slotMarkSet(x2_calcTotalParaMenuSub(key, 0), mark);
}

/* battleSlotMarkTest: reads mark `mark` (1 to 21) of the slot's mark set. */
int x2_battleSlotMarkTest(int key, int mark) {
    return x2_slotMarkTest(x2_calcTotalParaMenuSub(key, 0), mark);
}

/* battleSlotMarkClear: clears mark `mark` (1 to 21) of the slot's mark set. */
void x2_battleSlotMarkClear(int key, int mark) {
    x2_slotMarkClear(x2_calcTotalParaMenuSub(key, 0), mark);
}

/* Refreshes the hp and ep of the slots 1 to 15 from their battle blocks, then commits each. */
void x2_battleSlotsRestoreAll(void) {
    BattleUnit *unit;
    StatBlock *block;
    int key;

    for (key = 1; key < BATTLE_SLOT_KEY_LIMIT; key++) {
        unit = x2_calcTotalParaMenuSub(key, 0);
        block = unit->stats;
        block->hp = block->maxHp;
        block->ep = block->maxEp;
        x2_calcPara2OrgSub(unit);
    }
}

int x2_calcAccEquipOrg(int index, int slot, int equipId) {
    StatBlock *entry;

    if (index == 0 || index >= BATTLE_SLOT_KEY_LIMIT) {
        return 0;
    }
    if (slot >= 4) {
        return 0;
    }
    entry = x2_battleSlotGet(index);
    entry->equipId[slot] = equipId;
    return 1;
}

int x2_calcSkillEquipOrg(int index, int slot, int effectCode) {
    StatBlock *entry;

    if (index == 0 || index >= BATTLE_SLOT_KEY_LIMIT) {
        return 0;
    }
    if (slot >= 4) {
        return 0;
    }
    entry = x2_battleSlotGet(index);
    entry->effectCode[slot] = effectCode;
    return 1;
}

int x2_battleSlotLinkedSlotSet(int index, int pairIndex, int pairedId) {
    StatBlock *entry;

    if (index < 11 || index >= BATTLE_SLOT_KEY_LIMIT) {
        return 0;
    }
    if (pairIndex >= 2) {
        return 0;
    }
    entry = x2_battleSlotGet(index);
    entry->linkedSlots[pairIndex] = pairedId;
    return 1;
}

/* unitPercentAdd: adds amount to the percent at body+0x80 (clamped 0..100) only
 * while flag 0x800 of body+0x1C is set; returns 0 and changes nothing otherwise. */
int x2_unitPercentAdd(BattleUnit *unit, int amount) {
    StatBlock *body;
    int percent;

    body = unit->stats;
    if ((body->flags & STAT_FLAG_PERCENT_GATE) == 0) {
        return 0;
    }
    percent = body->counterGauge;
    percent += amount;
    if (percent < 0) {
        percent = 0;
    } else if (percent > PERCENT_MAX) {
        percent = PERCENT_MAX;
    }
    body->counterGauge = percent;
    return 1;
}

/* Adds amount to the stock of the unit's boost gauge (boostGaugeGet picks the gauge).
 * calcBoost calls it with -1 when a boost is spent. */
void x2_calcBc(BattleUnit *unit, int amount) {
    x2_boostGaugeAddStock(x2_boostGaugeGet(unit), amount);
}

/* Stock step: stock (+1) moves by amount, clamped to 0..maxStock (+0). A gain
 * that fills the gauge holds progress (+2) at 50; a non-positive change clears
 * a progress held at 50. */
int x2_boostGaugeAddStock(struct BoostGauge *gauge, int amount) {
    int stock;

    stock = gauge->stock + amount;
    if (stock < 0) {
        stock = 0;
    } else if (gauge->maxStock < stock) {
        stock = gauge->maxStock;
    }
    gauge->stock = stock;
    if (amount > 0) {
        if ((signed char)stock >= gauge->maxStock) {
            gauge->progress = BOOST_PROGRESS_PER_STOCK;
        }
    } else if (gauge->progress >= BOOST_PROGRESS_PER_STOCK) {
        gauge->progress = 0;
    }
    return 1;
}

/* Adds amount to the progress of the unit's boost gauge. Same unit note as
 * calcBc. Callers: cmdAttackQueueAndSpend and attackHitApply (cmd_exec.c). */
void x2_calcBp(BattleUnit *unit, int amount) {
    x2_boostGaugeAddProgress(x2_boostGaugeGet(unit), amount);
}

/* Progress step: progress (+2) moves by amount, floored at 0. Reaching 50
 * banks one stock through boostGaugeAddStock and subtracts 50; a full gauge pins
 * the progress at 50. Returns 1. */
int x2_boostGaugeAddProgress(struct BoostGauge *gauge, int amount) {
    int nextProgress;

    nextProgress = gauge->progress + amount;
    if (nextProgress < 0) {
        nextProgress = 0;
    } else if (nextProgress >= BOOST_PROGRESS_PER_STOCK) {
        x2_boostGaugeAddStock(gauge, 1);
        nextProgress = nextProgress - BOOST_PROGRESS_PER_STOCK;
        if (gauge->stock >= gauge->maxStock) {
            nextProgress = BOOST_PROGRESS_PER_STOCK;
        }
    }
    gauge->progress = (signed char)nextProgress;
    return 1;
}

int x2_unitLevelAdd(BattleUnit *unit, int amount) {
    StatBlock *body;
    int level;

    body = unit->stats;
    level = body->stockCount;
    level += amount;
    if (level < 0) {
        level = 0;
    } else if (level > UNIT_LEVEL_MAX) {
        level = UNIT_LEVEL_MAX;
    }
    body->stockCount = level;
    return 1;
}

/* Current-value step: body+0x82 moves by amount, floored at 0 and capped at
 * the max stored at body+0x84. Returns 1. */
int x2_unitCurrentAdd(BattleUnit *unit, int amount) {
    StatBlock *body;
    int current;

    if (amount < 0 && x2_cheat_max_stock() && x2_cheat_is_party_unit(unit)) {
        return 1;
    }
    body = unit->stats;
    current = body->esEnergy;
    current += amount;
    if (current < 0) {
        current = 0;
    } else if (body->esEnergyMax < current) {
        current = body->esEnergyMax;
    }
    body->esEnergy = current;
    return 1;
}

extern unsigned char x2_calcStatDefTurnTable[];
/*
 * The penalty table and the entry masks are one object: calcEntryMasks follows calcStatInflictPenaltyTable
 * at 0x00ac5a14, 4 bytes past an 8-aligned array start, so an array of its own cannot sit there.
 */
struct CalcTables {
    unsigned char inflictPenalty[44]; /* rows of 16 status bits, read by calcStatInflictPenaltyGet */
    int entryMasks[11];               /* entry masks, read by calcEntryMaskTest (index 1 to 10) */
};

extern struct CalcTables x2_calcTables;

/* calcHp: HP at +0x5C moves by delta, clamped to [0, max] (max is the unaligned int at +0x2); returns 1 while HP stays
 * above 0. calcHpDmg calls it. */
int x2_calcHp(BattleUnit *unit, int delta) {
    StatBlock *stats;
    int hp;
    int before;

    stats = unit->stats;
    hp = stats->hp;
    before = hp;
    hp += delta;
    if (hp < 0) {
        hp = 0;
    } else if (stats->maxHp < hp) {
        hp = stats->maxHp;
    }
    /* PORT: Cheats — No damage blocks HP loss on party units while allowing heals. */
    if (hp < before && x2_cheat_no_damage() && x2_cheat_is_party_unit(unit)) {
        hp = before;
    }
    /* PORT: the battle tools: the switches that hold or take hit points, and the battle report. */
    hp = x2_battle_tools_hp(unit, before, hp);
    stats->hp = hp;
    return hp != 0;
}

/* calcEp: EP halfword at +0x60 moves by delta, clamped to [0, max] (max is the halfword at +0x6); returns 1. */
int x2_calcEp(BattleUnit *unit, int delta) {
    StatBlock *block;
    int ep;

    /* PORT: Cheats — Infinite EP blocks EP loss on party units. */
    if (delta < 0 && x2_cheat_infinite_ep() && x2_cheat_is_party_unit(unit)) {
        return 1;
    }
    block = unit->stats;
    ep = block->ep;
    ep += delta;
    if (ep < 0) {
        ep = 0;
    } else if (block->maxEp < ep) {
        ep = block->maxEp;
    }
    block->ep = ep;
    return 1;
}

int x2_calcHitParaGet(BattleUnit *owner) {
    int hitRate;

    hitRate = owner->stats->hitRate;
    if (x2_calcStatGet(owner, 2, 4) != 0) {
        hitRate -= 40;
    } else if (x2_calcStatGet(owner, 1, 4) != 0) {
        hitRate -= 80;
    }
    if (hitRate < 0) {
        hitRate = 0;
    }
    return hitRate;
}

int x2_calcEvadeRate(BattleUnit *owner) {
    int rate;

    rate = owner->stats->evadeRate;
    if (x2_calcStatGet(owner, 2, 4) != 0) {
        rate -= 40;
    } else if (x2_calcStatGet(owner, 1, 4) != 0) {
        rate -= 80;
    }
    if (x2_calcSkillEquChk(owner, 28) != 0) {
        if ((owner->flags & 0x4000) != 0) {
            rate *= 2;
        }
    }
    if (rate < 0) {
        rate = 0;
    }
    return rate;
}

/* calcAtkPhy: sums the physical attack halfword at +0x8 with its status-row modifiers. */
int x2_calcAtkPhy(BattleUnit *unit) {
    int base;
    int statusMod;
    int buffMod;

    base = unit->stats->physAttack * 4;
    statusMod = 0;
    buffMod = 0;
    if (x2_calcStatGet(unit, 2, 0x8) != 0) {
        statusMod = -base / 2;
    } else if (x2_calcStatGet(unit, 1, 0x8) != 0) {
        statusMod = -base / 4;
    }
    if (x2_calcStatGet(unit, 4, 0x1000) != 0) {
        buffMod = base / 4;
    }
    if (x2_calcStatGet(unit, 4, 0x800) != 0) {
        buffMod = -base / 4;
    }
    return base + statusMod + buffMod;
}

/* calcAtkMag: as calcAtkPhy for the halfword at +0xC (magic attack); used by calcDmg. */
int x2_calcAtkMag(BattleUnit *unit) {
    int base;
    int statusMod;
    int buffMod;

    base = unit->stats->magAttack * 5;
    statusMod = 0;
    buffMod = 0;
    if (x2_calcStatGet(unit, 2, 0x40) != 0) {
        statusMod = -base / 2;
    } else if (x2_calcStatGet(unit, 1, 0x40) != 0) {
        statusMod = -base / 4;
    }
    if (x2_calcStatGet(unit, 4, 0x400) != 0) {
        buffMod = base / 4;
    }
    if (x2_calcStatGet(unit, 4, 0x200) != 0) {
        buffMod = -base / 4;
    }
    return base + statusMod + buffMod;
}

/* calcDefPhy: as calcAtkPhy for the halfword at +0xA (physical defence) on the defender. */
int x2_calcDefPhy(BattleUnit *unit) {
    int base;
    int statusMod;
    int buffMod;

    base = unit->stats->physDefence * 3;
    statusMod = 0;
    buffMod = 0;
    if (x2_calcStatGet(unit, 2, 0x10) != 0) {
        statusMod = -base / 2;
    } else if (x2_calcStatGet(unit, 1, 0x10) != 0) {
        statusMod = -base / 4;
    }
    if (x2_calcStatGet(unit, 4, 0x1000) != 0) {
        buffMod = -base / 4;
    }
    if (x2_calcStatGet(unit, 4, 0x800) != 0) {
        buffMod = base / 4;
    }
    return base + statusMod + buffMod;
}

/* calcDefMag: as calcAtkPhy for the halfword at +0xE (magic defence) on the defender. */
int x2_calcDefMag(BattleUnit *unit) {
    int base;
    int statusMod;
    int buffMod;

    base = unit->stats->magDefence * 4;
    statusMod = 0;
    buffMod = 0;
    if (x2_calcStatGet(unit, 2, 0x80) != 0) {
        statusMod = -base / 2;
    } else if (x2_calcStatGet(unit, 1, 0x80) != 0) {
        statusMod = -base / 4;
    }
    if (x2_calcStatGet(unit, 4, 0x400) != 0) {
        buffMod = -base / 4;
    }
    if (x2_calcStatGet(unit, 4, 0x200) != 0) {
        buffMod = base / 4;
    }
    return base + statusMod + buffMod;
}

unsigned char x2_calcActionPower(BattleUnit *unusedAttacker, int index) {
    struct TecRecord *record;

    record = x2_tecRecordGet(index);
    return record->power;
}

/* The resistance of rows 1 and 2 to the status bit (StatBlock.statResist), minus 20 when calcStatGet(row
 * 1, 0x200) is set, plus 10 when calcStatGet(row 3, 0x20) is set. */
int x2_calcStatResist(BattleUnit *owner, int row, int statBit) {
    int resist;
    int statIdx;

    if (row != 1 && row != 2) {
        return 0;
    }
    statIdx = x2_calcStatBit2Idx(statBit);
    resist = owner->stats->statResist[row - 1][statIdx];
    if (x2_calcStatGet(owner, 1, 512) != 0) {
        resist -= 20;
    }
    if (x2_calcStatGet(owner, 3, 32) != 0) {
        resist += 10;
    }
    return resist;
}

int x2_calcAttackStatusMask(BattleUnit *owner, int statusMask) {
    int statBits[6] = {1, 2, 4, 8, 16, 0};
    int i;

    if ((statusMask & 0x1f) != 0) {
        return statusMask;
    }
    for (i = 0; statBits[i] != 0; i++) {
        if (x2_calcStatGet(owner, 3, statBits[i]) != 0) {
            statusMask |= statBits[i];
        }
    }
    return statusMask;
}

int x2_calcTakeEpGet(BattleUnit *owner, int index) {
    int cost;

    cost = x2_tecRecordGet(index)->epCost;
    if (x2_calcSkillEquChk(owner, 41) != 0) {
        cost = cost / 2;
    }
    if (x2_calcSkillEquChk(owner, 49) != 0) {
        cost *= 2;
    }
    if (x2_calcStatGet(owner, 2, 256) != 0) {
        cost *= 2;
    }
    return cost;
}

/* calcHitDmg: fills a hit record for one target (its mode is set by calcHit). It returns nothing: its
 * callers' code needs a void result (unitJobTypeAtk keeps the hit word in $2), and the closing tecRecordGet call,
 * whose result is unused, compiles to the same tail call. */
void x2_calcHitDmg(struct AttackCommand *action, struct HitRecord *hit) {
    struct TecRecord *command;
    int packedMode;

    hit->inflictRow = 0;
    hit->inflictMask = 0;
    hit->cureRow = 0;
    hit->cureMask = 0;
    command = x2_tecRecordGet(action->actionIdx);
    if (command->type == 2) {
        hit->backAttack = 0;
        hit->hitMode.word = x2_calcHitItem(action, hit);
        command = x2_tecRecordGet(action->actionIdx);
        hit->damage = x2_calcDmgItem(action, hit, command->kindBits.kind, 0);
    } else {
        command = x2_tecRecordGet(action->actionIdx);
        if (command->kindBits.kind == 1) {
            hit->backAttack = x2_calcBackAttack(action, hit);
        } else {
            hit->backAttack = 0;
        }
        packedMode = x2_calcHit(action, hit);
        hit->hitMode.word = packedMode;
        if ((packedMode & 0xFF) == 0) {
            hit->damage = 0;
        } else {
            hit->damage = x2_calcDmg(action, hit);
        }
    }
    /* PORT: Cheats — No damage / Infinite EP / One-hit kill adjustments on resolved hit record. */
    if (hit->target != 0 && hit->target->stats != 0) {
        const int kind = hit->hitMode.word & 0xFF;

        if (x2_cheat_is_party_unit(hit->target)) {
            if (x2_cheat_no_damage() && (kind == 1 || kind == 7 || kind == 8)) {
                hit->damage = 0;
            }
            if (x2_cheat_infinite_ep() && (kind == 3 || kind == 9 || kind == 10)) {
                hit->damage = 0;
            }
        } else if (x2_cheat_one_hit_kill() && action->attacker != 0 &&
                   x2_cheat_is_party_unit(action->attacker) && x2_cheat_is_enemy_unit(hit->target) &&
                   (kind == 1 || kind == 7 || kind == 8) && !(hit->hitMode.word & 0x2000) &&
                   hit->damage > 0 && !(hit->target->flags & UNIT_FLAG_DOWN) &&
                   !(hit->target->stats->flags & 0x4000)) {
            const int inv = x2_battle_tools_invincible();

            if (inv != X2_INVINCIBLE_ENEMY && inv != X2_INVINCIBLE_BOTH) {
                if (hit->damage < hit->target->stats->hp) {
                    hit->damage = hit->target->stats->hp;
                }
            }
        }
    }
    x2_tecRecordGet(action->actionIdx);
}

/* calcHitRate: rnd(99) rolls checked against the record's bytes at +0x4 and +0x5 and the target's flags; returns 0, 1
 * or 2. Returns 0 when the unit's state byte at +0x70 is set. */
int x2_calcHitRate(struct AttackCommand *action, struct HitRecord *hit) {
    struct TecRecord *command;
    struct TecRecord *record;
    int hitRate;
    int evade;
    int margin;
    int roll;
    int sum;

    if (hit->target->stats->breakState != 0) {
        return 0;
    }
    if (x2_calcBattleChk(hit->target) == 0) {
        return 0;
    }
    if (hit->backAttack == 1) {
        return 0;
    }
    command = x2_tecRecordGet(action->actionIdx);
    hitRate = x2_calcHitParaGet(action->attacker);
    evade = x2_calcEvadeRate(hit->target);
    if (x2_calcStatGet(hit->target, 4, 0x2000) != 0 && (command->flags & 0x20) != 0) {
        hitRate -= 0x50;
        if (hitRate < 0) {
            hitRate = 0;
        }
    }
    record = x2_tecRecordGet(action->actionIdx);
    if ((record->hitFlags & 0x10) != 0) {
        return 0;
    }
    margin = evade - hitRate;
    sum = x2_rnd(99) + margin + 1;
    roll = sum < 0 ? 0 : sum;
    if (roll >= command->evadeThreshold && (hit->target->stats->flags & 0x40) == 0) {
        record = x2_tecRecordGet(action->actionIdx);
        if ((record->hitFlags & 0x8) == 0) {
            return 2;
        }
    }
    roll = x2_rnd(99) + margin + 1;
    if (roll < 0) {
        roll = 0;
    }
    if (roll < command->guardThreshold || (hit->target->stats->flags & 0x20) != 0) {
        return 0;
    }
    return 1;
}

/* calcHit: maps the kind byte (+0x7) of a command record to the packed hit mode that calcHpDmg takes; calls calcHitRate
 * for attack kinds. */
int x2_calcHit(struct AttackCommand *action, struct HitRecord *hit) {
    struct TecRecord *tec;
    int roll;
    int mode;

    tec = x2_tecRecordGet(action->actionIdx);
    switch (tec->kindBits.kind) {
    case 1:
        roll = x2_calcHitRate(action, hit);
        mode = (tec->hitFlags & 0x20) ? 3 : 1;
        if (roll == 1) {
            mode |= 0x200;
            break;
        }
        if (roll == 2) {
            mode = 0;
        }
        break;
    case 2: mode = (tec->hitFlags & 0x20) ? 4 : 2; break;
    case 3: mode = 2050; break;
    case 4: mode = 5; break;
    case 5: mode = 6; break;
    case 6:
        roll = x2_calcHitRate(action, hit);
        mode = (tec->hitFlags & 0x20) ? 9 : 7;
        if (roll == 1) {
            mode |= 0x200;
            break;
        }
        break;
    case 7:
        roll = x2_calcHitRate(action, hit);
        mode = (tec->hitFlags & 0x20) ? 10 : 8;
        if (roll == 1) {
            mode |= 0x200;
            break;
        }
        break;
    default: mode = 1; break;
    }
    return mode;
}

int x2_calcFollowKind(struct AttackCommand *command, struct HitRecord *query);
int x2_calcCrit(struct AttackCommand *command, struct HitRecord *hit, int damage);
int x2_calcStatAtk(struct AttackCommand *command, struct HitRecord *hit);
int x2_calcStatClr(struct AttackCommand *command, struct HitRecord *hit);
int x2_calcHitStateStep(struct AttackCommand *command, struct HitRecord *hit);
int x2_calcComboUpdate(struct AttackCommand *command, BattleUnit **targetSlot);

/* calcDmg: damage of one attack from the attacker's and defender's stats, the command power and the status rows. */
int x2_calcDmg(struct AttackCommand *action, struct HitRecord *hit) {
    struct TecRecord *command;
    int factor;
    int statBit;
    int attack;
    int defence;
    int value;
    int battleState;
    int amount;
    int statusMask;
    int slotHitCount;
    int slotValue;
    int damage;
    int modeIdx;
    int resultState;

    damage = 0;
    command = x2_tecRecordGet(action->actionIdx);
    switch (command->kindBits.kind) {
    case 1:
        if (command->type >= 2) {
            break;
        }
        if (command->type < 0) {
            break;
        }
        {
            if (command->type == 0) {
                attack = x2_calcAtkPhy(action->attacker);
                defence = x2_calcDefPhy(hit->target);
            } else {
                attack = x2_calcAtkMag(action->attacker);
                defence = x2_calcDefMag(hit->target);
            }
            value = x2_calcActionPower(action->attacker, action->actionIdx);
            amount = (attack * value) / 20 - defence;
            if (amount < 0) {
                amount = 0;
            } else {
                amount += x2_rnd(amount / 10 + 2);
            }
            battleState = hit->target->stats->breakState;
            damage = amount;
            switch (battleState) {
            case 1: damage += damage / 2; break;
            case 2:
            case 3: damage = amount * 2; break;
            default: break;
            }
            if (x2_calcSkillEquChk(action->attacker, 46) != 0) {
                int flag46;

                flag46 = x2_unitDownNumGet((action->attacker)->stats->key >= BATTLE_SLOT_KEY_LIMIT);
                damage += (amount * flag46) / 4;
            }
            if (x2_calcSkillEquChk(hit->target, 47) != 0) {
                int flag47;

                flag47 = x2_unitDownNumGet(hit->target->stats->key >= BATTLE_SLOT_KEY_LIMIT);
                damage -= (amount * flag47) / 4;
            }
            amount = damage;
            statusMask = x2_calcAttackStatusMask(action->attacker, command->attributeBits);
            if ((statusMask & x2_calcStatGet(hit->target, 4, 255)) != 0) {
                if (x2_calcStatGet(hit->target, 4, 256) != 0) {
                    damage -= damage / 2;
                } else {
                    damage -= damage / 4;
                }
            }
            if (x2_calcSkillEquChk(action->attacker, 49) != 0) {
                damage += amount;
            }
            if (x2_calcSkillEquChk(hit->target, 63) != 0) {
                damage += amount * (x2_rnd(5) + 10) / 100;
            }
            if (command->type == 1 && x2_actStepCounterValue() == 4) {
                damage += amount / 2;
            }
            amount = damage;
            damage = x2_calcCrit(action, hit, amount);
            x2_calcComboUpdate(action, &hit->target);

            factor = hit->target->stats->comboHits;
            if (factor >= 2) {
                damage += amount * (factor * 10 - 10) / 100;
            }
            slotHitCount = 0;
            factor = 20;
            for (statBit = 0; statBit < 8; statBit++) {
                if (((statusMask >> statBit) & 1) != 0) {
                    if (x2_ov01RollPercent(hit->target->stats->attributeReactionRoll[statBit]) != 0) {
                        slotValue = hit->target->stats->attributeReaction[statBit];
                        if (slotValue >= 0) {
                            factor = factor + slotValue - 20;
                            slotHitCount++;
                        } else {
                            slotHitCount++;
                            factor = slotValue;
                            break;
                        }
                    }
                }
            }
            if (slotHitCount > 0) {
                if (factor == 0) {
                    hit->hitMode.word |= 0x2000;
                    damage = 0;
                } else if (factor < 0) {
                    hit->hitMode.word = (hit->hitMode.word & 0xff00) | 0x1002;
                    damage = damage * -factor / 20;
                } else {
                    damage = damage * factor / 20;
                }
            }
            modeIdx = hit->target->stats->flags & 3;
            if ((modeIdx == 0 && (command->modeGuard[0] & 0x2) != 0) ||
                (modeIdx == 1 && (command->modeGuard[1] & 0x2) != 0) ||
                (modeIdx == 2 && (command->modeGuard[2] & 0x2) != 0)) {
                damage /= 2;
            }
            hit->stepState = x2_calcHitStateStep(action, hit);
            if (((hit->hitMode.word >> 8) & 0xff) == 2) {
                factor = 50;
                if (command->type != 0) {
                    factor = 25;
                }
                factor += x2_calcSkill(hit->target, 2048, 4096);
                damage -= damage * factor / 100;
            }
            if (x2_calcSkillEquChk(hit->target, 40) != 0) {
                damage = damage * 90 / 100;
            }
        }
        break;
    case 2:
    case 3: {
        if ((command->hitFlags & 0x400) != 0) {
            value = hit->target->stats->maxHp;
            amount = value * command->power / 20;
        } else {
            amount = x2_calcAtkMag(action->attacker) / 5 * command->power;
        }
        damage = 0;
        if (x2_calcStatGet(hit->target, 4, 256) != 0) {
            damage = amount / 4;
        }
        if (x2_calcStatGet(hit->target, 3, 256) != 0) {
            x2_calcStatReset(hit->target, 3, 256);
            damage += amount;
        }
        factor = x2_calcSkill(hit->target, 2048, 0x8000);
        if (factor > 0) {
            damage += amount * factor / 100;
        }
        if (command->type == 1 && x2_actStepCounterValue() == 4) {
            damage += amount / 2;
        }
        damage += amount;
    } break;
    case 4:
    case 5: break;
    case 6:
        if ((hit->hitMode.word & 0xff) == 7) {
            amount = hit->target->stats->maxHp;
            factor = hit->target->stats->hp;
        } else {
            amount = hit->target->stats->maxEp;
            factor = hit->target->stats->ep;
        }
        value = x2_calcActionPower(action->attacker, action->actionIdx);
        damage = amount * value / 20;
        if (factor < damage) {
            damage = factor;
        }
        if (((hit->hitMode.word >> 8) & 0x2) != 0) {
            damage -= damage / 2;
        }
        hit->stepState = x2_calcHitStateStep(action, hit);
        break;
    case 7:
        if ((hit->hitMode.word & 0xff) == 8) {
            damage = hit->target->stats->maxHp - 1;
        } else {
            damage = hit->target->stats->maxEp - 1;
        }
        if (((hit->hitMode.word >> 8) & 0x2) != 0) {
            damage -= damage / 2;
        }
        hit->stepState = x2_calcHitStateStep(action, hit);
        break;
    default: break;
    }
    if (damage < 0) {
        damage = 0;
    }
    x2_calcStatAtk(action, hit);
    x2_calcStatClr(action, hit);
    hit->followResult = x2_calcFollowKind(action, hit);
    resultState = hit->stepState;
    if (resultState == 1 && hit->target->stats->breakState == 0) {
        if (x2_ov01RollPercent(x2_calcSkill(action->attacker, 2048, 8192) + 50) != 0 &&
            x2_actStepCounterGet()->levelGranted == 0) {
            x2_unitLevelAdd(action->attacker, 1);
            x2_actStepCounterGet()->levelGranted = 1;
        }
    }
    return damage;
}

int x2_calcCrit(struct AttackCommand *command, struct HitRecord *hit, int damage) {
    struct TecRecord *tec;
    int chance;
    int factor;
    int hitFlags;
    int kind;
    int modeIdx;

    chance = 10;
    factor = 3;
    hitFlags = hit->hitMode.word;
    if (((hitFlags >> 8) & 2) == 0) {
        kind = hitFlags & 0xff;
        if (kind == 1) {
            if (x2_actStepCounterValue() == 0) {
                chance = 50;
            }
            modeIdx = hit->target->stats->flags & 3;
            tec = x2_tecRecordGet(command->actionIdx);
            if ((modeIdx == 0 && (tec->modeGuard[0] & 4) != 0) || (modeIdx == 1 && (tec->modeGuard[1] & 4) != 0) ||
                (modeIdx == 2 && (tec->modeGuard[2] & 4) != 0)) {
                chance += 50;
            }
            chance += x2_calcSkill(command->attacker, 2048, 1024);
            if (hit->backAttack == 1) {
                chance += 50;
            }
            if ((x2_cheat_always_crit() && x2_cheat_is_party_unit(command->attacker) &&
                 x2_cheat_is_enemy_unit(hit->target)) ||
                x2_ov01RollPercent(chance <= PERCENT_MAX ? chance : PERCENT_MAX) != 0) {
                if (x2_actStepCounterValue() == 0) {
                    if (x2_ov01RollPercent(10) != 0) {
                        factor = 4;
                        x2_actStepCounterGet()->bonusFlag = 1;
                    }
                }
                hit->hitMode.word |= 0x100;
                damage = damage * factor / 2;
            }
            return damage;
        }
    }
    return damage;
}

/*
 * calcStatAtk: the hit record's target may block the hit by its modeGuard byte
 * (chosen by the block's flags); otherwise the record takes the action's row and each bit
 * of the action that the roll passes, where the roll is the action's chance less
 * calcStatResist's value. Returns whether a bit was inflicted.
 */
int x2_calcStatAtk(struct AttackCommand *command, struct HitRecord *hit) {
    struct TecRecord *action;
    StatBlock *stats;
    unsigned int modeIdx;
    int statBit;
    int inflictRate;

    action = x2_tecRecordGet(command->actionIdx);
    if (action->row == 0) {
        return 0;
    }
    if (hit->hitMode.kind == 0 || hit->hitMode.kind == 6) {
        return 0;
    }
    stats = hit->target->stats;
    modeIdx = stats->flags & 3;
    if ((modeIdx == 0 && (action->modeGuard[0] & 1)) || (modeIdx == 1 && (action->modeGuard[1] & 1)) ||
        (modeIdx == 2 && (action->modeGuard[2] & 1))) {
        return 0;
    }
    hit->inflictRow = 0;
    hit->inflictMask = 0;
    statBit = 1;
    do {
        if ((action->bits & statBit) != 0) {
            inflictRate = action->inflictRate - x2_calcStatResist(hit->target, action->row, statBit);
            if (inflictRate > 0 && x2_ov01RollPercent(inflictRate) != 0) {
                hit->inflictRow = action->row;
                hit->inflictMask |= statBit;
            }
        }
        statBit <<= 1;
    } while (statBit != 0);
    return hit->inflictRow != 0;
}

/* calcStatClr: for each status bit of the action's row, the bit is cleared on the target when it is active there and
 * calcStatInflictRate's chance rolls. */
int x2_calcStatClr(struct AttackCommand *command, struct HitRecord *hit) {
    struct TecRecord *action;
    int curedBits;
    int statBit;
    int row;

    curedBits = 0;
    action = x2_tecRecordGet(command->actionIdx);
    if (action->kindBits.kind == 5) {
        statBit = 1;
        do {
            if (x2_calcStatGet(hit->target, action->row, statBit) != 0) {
                if (x2_ov01RollPercent(x2_calcStatInflictRate(command, &hit->target, action->row, statBit)) != 0) {
                    curedBits |= statBit;
                }
            }
            statBit <<= 1;
        } while (statBit != 0);
        if (curedBits != 0) {
            row = action->row;
            hit->cureMask = curedBits;
            hit->cureRow = row;
        } else {
            hit->cureRow = 0;
            hit->cureMask = 0;
        }
        return 1;
    }
    hit->cureRow = 0;
    hit->cureMask = 0;
    return 0;
}

/* Packed hit mode of the record's kind byte: bit 0 gives 2, else bit 1 gives 4, else bit 2 gives 6, else bit 3 gives 2
 * with the 0x800 flag, else 1. The hit record is not read. */
int x2_calcHitItem(struct AttackCommand *command, struct HitRecord *hit) {
    struct TecRecord *record;
    signed char kind;
    int mode;

    record = x2_tecRecordGet(command->actionIdx);
    kind = record->kindBits.kind;
    if ((kind & 1) != 0) {
        mode = 2;
    } else {
        mode = 4;
        if ((kind & 2) == 0) {
            mode = 6;
            if ((kind & 4) == 0) {
                if ((kind & 8) != 0) {
                    mode = 2;
                    mode |= 0x800;
                } else {
                    mode = 1;
                }
            }
        }
    }
    return mode;
}

/* calcDmgItem: the value of one hit on the HP path (mode bits 0x1 and 0x8) or the EP path (bit 0x2): the action amount
 * scales the HP or EP cap, then the stat row 3 gate, the effect sum and the cap decide it. */
int x2_calcDmgItem(struct AttackCommand *command, struct HitRecord *hit, int mode, int resetGate) {
    struct UsableItemRecord *action;
    BattleUnit *target;
    int amount;
    int value;
    int gateBonus;
    int effectBonus;

    value = 0;
    x2_tecRecordGet(command->actionIdx);
    action = x2_usableItemRecordGet(command->id);
    amount = action->amount;
    if (mode & 0x9) {
        target = hit->target;
        value = (target->stats->maxHp * amount) / 4;
        gateBonus = 0;
        if (x2_calcStatGet(target, 3, 256)) {
            gateBonus = value;
            if (resetGate) {
                x2_calcStatReset(hit->target, 3, 256);
            }
        }
        effectBonus = x2_calcSkill(hit->target, 0x800, 0x8000);
        if (effectBonus > 0) {
            effectBonus = (hit->target->stats->maxHp * effectBonus) / PERCENT_MAX;
        }
        value += gateBonus + effectBonus;
        if (hit->target->stats->maxHp < value) {
            value = hit->target->stats->maxHp;
        }
    } else if (mode & 0x2) {
        target = hit->target;
        value = (target->stats->maxEp * amount) / 4;
        gateBonus = 0;
        if (x2_calcStatGet(target, 3, 256)) {
            gateBonus = value;
            if (resetGate) {
                x2_calcStatReset(hit->target, 3, 256);
            }
        }
        value += gateBonus;
        if (hit->target->stats->maxEp < value) {
            value = hit->target->stats->maxEp;
        }
    }
    return value;
}

int x2_calcHitStateStep(struct AttackCommand *command, struct HitRecord *hit) {
    struct TecRecord *element;
    unsigned short unitFlags;
    unsigned short actionBits;
    int state;
    int oldState;
    int blocked;
    unsigned char hitKind;

    state = hit->target->stats->breakState;
    blocked = x2_calcHitRowGate(command, hit);
    oldState = (signed char)state;
    unitFlags = hit->target->stats->flags;
    element = x2_tecRecordGet(command->actionIdx);
    actionBits = element->attributeBits;
    element = x2_tecRecordGet(command->actionIdx);
    if (element->techClass == 0) {
        hitKind = hit->hitMode.kind;
        if (hitKind == 1) {
            switch (state) {
            case 0:
                if (blocked) {
                    state = 1;
                    x2_brokenEnemyBitSet(hit->target->stats->key);
                    hit->hitMode.word &= ~0x200;
                }
                if ((actionBits & 0x600) == 0x600) {
                    state = 3;
                    hit->target->stats->breakState = hitKind;
                } else if ((actionBits & 0x500) == 0x500) {
                    state = 2;
                    hit->target->stats->breakState = hitKind;
                }
                break;
            case 1:
                if ((actionBits & 0x100) != 0) {
                    if ((unitFlags & 0x8) == 0) {
                        state = 2;
                    } else {
                        x2_actStepCounterGet()->stepState = 2;
                    }
                } else if ((actionBits & 0x200) != 0) {
                    if ((unitFlags & 0x4) == 0) {
                        state = 3;
                    } else {
                        x2_actStepCounterGet()->stepState = 3;
                    }
                }
                break;
            case 2: state = 2; break;
            case 3: state = 3; break;
            default: return oldState;
            }
        }
    }
    return state;
}

/*
 * calcHitRowGate: walks up to four row gates of the attack's element; each live gate
 * takes the row status of unitStateFlagGet (the lowest set bit wins) and passes it to
 * unitEntryKindAdd. Then the live rows clear their entryMark when their entry is off,
 * and the result is 0 when any such row is off.
 */
int x2_calcHitRowGate(struct AttackCommand *command, struct HitRecord *hit) {
    StatBlock *stats;
    struct TecRecord *element;
    int rowsActive;
    int i;
    int gateCode;
    int stateBits;

    stats = hit->target->stats;
    if (stats->breakState != 0) {
        x2_unitEntryTableClear(hit->target);
    }
    if (stats->breakZones[0] == 0) {
        return 0;
    }
    if (stats->breakState != 0) {
        return 0;
    }
    element = x2_tecRecordGet(command->actionIdx);
    if (element->techClass == 0 && (stats->flags & 0x10) != 0 && hit->backAttack == 0) {
        x2_actStepCounterGet()->stepState = 1;
        return 0;
    }
    i = 0;
    while (i < 4) {
        element = x2_tecRecordGet(command->actionIdx);
        gateCode = element->strikeZones[i];
        i++;
        if (gateCode == 0) {
            break;
        }
        stateBits = gateCode & x2_unitStateFlagGet(hit->target);
        gateCode = stateBits;
        if ((stateBits & 1) != 0) {
            gateCode = 1;
        } else if ((stateBits & 2) != 0) {
            gateCode = 2;
        } else if ((stateBits & 4) != 0) {
            gateCode = 4;
        }
        x2_unitEntryKindAdd(hit->target, gateCode);
    }
    rowsActive = 1;
    for (i = 0; i < 4 && stats->breakZones[i] != 0; i++) {
        if ((stats->breakZones[i] & stats->hitZoneKind[i]) == 0) {
            stats->hitZoneMark[i] = 0;
            rowsActive = 0;
        } else {
            stats->hitZoneMark[i] = 1;
        }
    }
    return rowsActive;
}

/*
 * unitStateFlagGet: the bit flag of the unit's state byte (+0x70 of
 * the block at +0x144): 1 for state 3, 4 for state 2, else the block's default code.
 * Callers combine the result as a bit mask with 1, 2 and 4.
 */
signed char x2_unitStateFlagGet(BattleUnit *owner) {
    StatBlock *stats;

    stats = owner->stats;
    if (stats->breakState == 3) {
        return 1;
    }
    if (stats->breakState == 2) {
        return 4;
    }
    return stats->defaultHeightZone;
}

/* unitEntryKindAdd: appends one kind to the unit's entry table while it holds fewer than 8 entries (called by
 * calcHitRowGate). */
void x2_unitEntryKindAdd(BattleUnit *owner, int kind) {
    StatBlock *block;

    block = owner->stats;
    if (block->hitZoneCount < 8) {
        block->hitZoneKind[block->hitZoneCount++] = kind;
    }
}

/* unitEntriesAllMarked: 0 when the entry count is 0; 1 when it is negative; else 0 at the first entry whose mark byte
 * is 0, otherwise 1. */
int x2_unitEntriesAllMarked(BattleUnit *owner) {
    StatBlock *stats;
    int count;
    int idx;

    stats = owner->stats;
    count = stats->hitZoneCount;
    if (count == 0) {
        return 0;
    }
    idx = 0;
    if (count > 0) {
        do {
            if (stats->hitZoneMark[idx] == 0) {
                return 0;
            }
            idx++;
        } while (idx < stats->hitZoneCount);
    }
    return 1;
}

int x2_calcFollowKind(struct AttackCommand *command, struct HitRecord *query) {
    int followKind;
    int phase;
    int takenBit;

    phase = query->stepState;
    followKind = 0;
    if (phase) {
        switch (phase) {
        case 2: followKind = 3; break;
        case 1: followKind = 2; break;
        case 3: followKind = 4; break;
        }
    } else {
        int flags;

        flags = query->hitMode.word;
        if ((flags & 0xff) == 1) {
            takenBit = (flags >> 8) & 1;
            followKind = takenBit != 0;
        }
    }
    return followKind;
}

int x2_calcBackAttack(struct AttackCommand *action, struct HitRecord *hit) {
    return x2_unitIsInFacingArc(action->attacker, hit->target);
}

/* unitIsInFacingArc: true when the bearing from the first unit to the second lies within a quarter turn of the second
 * unit's facing (+0x6C of its block). */
int x2_unitIsInFacingArc(BattleUnit *origin, BattleUnit *target) {
    Vector4 *from;
    Vector4 *to;
    StatBlock *stats;
    float heading;
    float facing;
    float delta;
    float gap;

    if (origin == target) {
        return 0;
    }
    to = &target->pose.position;
    from = &origin->pose.position;
    heading = atan2f(to->x - from->x, to->z - from->z);
    stats = target->stats;
    facing = stats->facing;
    if (heading < 0.0f) {
        heading += 6.2831855f;
    }
    delta = heading - facing;
    if (delta < 0.0f) {
        delta = -delta;
    }
    if (6.2831855f - delta < delta) {
        delta = 6.2831855f - delta;
    }
    gap = delta - 1.5707964f;
    if (gap < 0.0f) {
        gap = -gap;
        if (0.000001f < gap) {
        } else {
            return 0;
        }
    } else {
        if (0.000001f < gap) {
        } else {
            return 0;
        }
    }
    return delta < 1.5707964f;
}

int x2_unitStateAdvance(BattleUnit *owner) {
    StatBlock *stats;
    signed char state;

    stats = owner->stats;
    state = stats->breakState;
    switch (state) {
    case 1:
    case 2: stats->breakState = 0; return 1;
    case 3: stats->breakState = 2; return 1;
    default: return 0;
    }
}

/* calcComboUpdate: hit counter on the target (+0xF4, capped at 99); restarts when the kind mask (+0xF0) does not
 * overlap. */
int x2_calcComboUpdate(struct AttackCommand *command, BattleUnit **targetSlot) {
    struct TecRecord *element;
    StatBlock *stats;
    int statusMask;

    element = x2_tecRecordGet(command->actionIdx);
    statusMask = x2_calcAttackStatusMask(command->attacker, element->attributeBits) & 0x1f;
    stats = (*targetSlot)->stats;
    if (stats->comboHits != 0 && (stats->comboMask & statusMask) != 0) {
        if (stats->comboHits < 99) {
            stats->comboHits = stats->comboHits + 1;
        }
    } else {
        stats->comboMask = statusMask;
        stats->comboHits = 1;
    }
    return 0;
}

int x2_calcHpDmg(BattleUnit *attacker, BattleUnit *target, int hitMode, int damage) {
    int result;

    /* PORT: the battle report: the hit begins, the hit points that change until its end are the attacker's. */
    x2_battle_report_hit_begin(attacker != 0 ? attacker->stats->key : -1, target->stats->key, hitMode & 0xff, damage);
    switch (hitMode & 0xff) {
    case 1: result = x2_calcHp(target, -damage); break;
    case 3: result = x2_calcEp(target, -damage); break;
    case 2: result = x2_calcHp(target, damage); break;
    case 4: result = x2_calcEp(target, damage); break;
    case 7:
    case 8:
        result = x2_calcHp(target, -damage);
        x2_calcHp(attacker, damage);
        break;
    case 9:
    case 10:
        result = x2_calcEp(target, -damage);
        x2_calcEp(attacker, damage);
        break;
    case 5:
    case 6:
    default: result = 1; break;
    }
    x2_battle_report_hit_end();
    return result;
}

/* calcUseItem: applies one filled hit record to its target: HP and EP, status set and clear, flags. */
int x2_calcUseItem(BattleUnit *source, BattleUnit *target, int lookupKey) {
    struct AttackHit attack;
    struct UsableItemRecord *action;
    struct TecRecord *entry;
    struct BoostGauge *gauge;
    int raised;
    short amount;
    int statRow;
    int statBit;
    int flags;

    action = x2_usableItemRecordGet(lookupKey);
    entry = x2_tecRecordGet(action->entry);
    amount = action->amount;
    attack.command.kind = 4;
    attack.hit.target = target;
    attack.command.attacker = source;
    attack.command.actionIdx = action->entry;
    attack.command.id = lookupKey;

    flags = entry->kindBits.effectFlags;
    if (flags & 0x1) {
        x2_calcHp(target, x2_calcDmgItem(&attack.command, &attack.hit, 1, 1));
        flags = entry->kindBits.effectFlags;
    }
    if (flags & 0x2) {
        x2_calcEp(target, x2_calcDmgItem(&attack.command, &attack.hit, 2, 1));
        flags = entry->kindBits.effectFlags;
    }
    if (flags & 0x4) {
        statRow = 1;
        if (amount != 0) {
            statRow = 2;
        }
        statBit = 1;
        do {
            if (x2_calcStatGet(attack.hit.target, statRow, statBit) != 0 &&
                x2_ov01RollPercent(x2_calcStatInflictRate(&attack.command, &attack.hit.target, statRow, statBit)) != 0) {
                x2_calcStatReset(target, statRow, statBit);
            }
            statBit *= 2;
        } while (statBit != 0);
        flags = entry->kindBits.effectFlags;
    }
    if (flags & 0x8) {
        x2_calcHp(target, x2_calcDmgItem(&attack.command, &attack.hit, 1, 1));
        flags = entry->kindBits.effectFlags;
    }
    if (flags & 0x10) {
        x2_slotRecordGet(target)->skillPointsGain += amount;
        if (x2_slotRecordGet(target)->skillPointsGain > SLOT_CAPPED_CAP) {
            x2_slotRecordGet(target)->skillPointsGain = SLOT_CAPPED_CAP;
        }
        flags = entry->kindBits.effectFlags;
    }
    if (flags & 0x20) {
        x2_slotRecordGet(target)->classPointsGain += amount;
        if (x2_slotRecordGet(target)->classPointsGain > SLOT_CAPPED_CAP) {
            x2_slotRecordGet(target)->classPointsGain = SLOT_CAPPED_CAP;
        }
        flags = entry->kindBits.effectFlags;
    }
    if (flags & 0x40) {
        /* case 2 passes mode 0x40, which calcDmgItem does not handle, so it adds 0 (original behaviour). */
        switch (amount) {
        case 0:
            gauge = x2_boostGaugeGet(target);
            raised = gauge->maxStockCount + 1;
            gauge->maxStockCount = (unsigned char)raised;
            if ((signed char)raised >= 6) {
                gauge->maxStockCount = 5;
            }
            if (gauge->progress >= BOOST_PROGRESS_PER_STOCK && gauge->stock < 5) {
                gauge->progress = 0;
            }
            break;
        case 1: x2_battleSlotsRestoreAll(); break;
        case 2: x2_calcHp(target, -x2_calcDmgItem(&attack.command, &attack.hit, 0x40, 1)); break;
        }
    }
    return 1;
}

/* calcStatusHitRoll: 1 when the target can be hit by the status roll: neither unit has flag 0x4, the record at index is
 * neither flagged 0x8 nor in state, the target's status block has flag 0x800 and the target has 0x4000, and
 * ov01RollPercent of the block's percent succeeds. */
int x2_calcStatusHitRoll(BattleUnit *source, BattleUnit *target, int actionIdx) {
    if (!(source != 0 && !(source->flags & UNIT_FLAG_DOWN) && target != 0 && !(target->flags & UNIT_FLAG_DOWN) &&
          !(x2_tecRecordGet(actionIdx)->flags & 8) && x2_tecRecordGet(actionIdx)->code == 0)) {
        return 0;
    }
    if (!(target->stats->flags & STAT_FLAG_PERCENT_GATE)) {
        return 0;
    }
    if (x2_tecRecordGet(actionIdx)->hitFlags & 4) {
        return 0;
    }
    if (!(target->flags & 0x4000)) {
        return 0;
    }
    return x2_ov01RollPercent(target->stats->counterGauge) != 0;
}

int x2_calcStatGet(BattleUnit *owner, int row, int mask) {
    StatBlock *stats;
    int value;

    if (row == 0) {
        return 0;
    }
    stats = owner->stats;
    value = stats->activeMask[row - 1] & mask;
    if (row >= 3 && row <= 4) {
        value |= stats->altMask[row] & mask;
    }
    return value;
}

int x2_calcStatSet(BattleUnit *unit, int row, int statBit) {
    int bitIdx;
    int turns;
    int effectSum;

    if (row == 0) {
        return 0;
    }
    if (row == 2 && (statBit & 0x1) != 0 && x2_cheat_no_damage() && x2_cheat_is_party_unit(unit)) {
        return 0;
    }
    if (row >= 1 && row <= 2) {
        if (row == 1) {
            if ((unit->stats->activeMask[0] & statBit) && !(statBit & 0x600)) {
                const int block_upgrade =
                    (statBit & 0x1) != 0 && x2_cheat_no_damage() && x2_cheat_is_party_unit(unit);
                if (!block_upgrade && x2_ov01RollPercent(20) != 0) {
                    x2_calcStatReset(unit, 1, statBit);
                    row = 2;
                }
            } else if ((unit->stats->activeMask[row] & statBit) && !(statBit & 0x600)) {
                return 0;
            }
        } else if (row == 2) {
            if ((unit->stats->activeMask[0] & statBit) && !(statBit & 0x1E00)) {
                x2_calcStatReset(unit, 1, statBit);
            }
        }
    }
    bitIdx = x2_calcStatBit2Idx(statBit);
    turns = x2_calcStatDefTurnGet(row, statBit);
    effectSum = x2_calcSkill(unit, 0x800, 0x800);
    if (effectSum > 0) {
        turns *= effectSum;
    }
    unit->stats->activeMask[row - 1] |= statBit;
    unit->stats->turnCount[row - 1][bitIdx] = turns;
    switch (row) {
    case 1:
        if (statBit & 0x1) {
            x2_calcStatReset(unit, 3, 0x40);
            x2_calcStatReset(unit, 3, 0x80);
        }
        if (statBit & 0x200) {
            x2_calcStatReset(unit, 3, 0x20);
        }
        break;
    case 3:
        if (statBit & 0x40) {
            x2_calcStatReset(unit, 1, 0x1);
            x2_calcStatReset(unit, 3, 0x80);
        }
        if (statBit & 0x80) {
            x2_calcStatReset(unit, 1, 0x1);
            x2_calcStatReset(unit, 3, 0x40);
        }
        if (statBit & 0x20) {
            x2_calcStatReset(unit, 1, 0x200);
        }
        break;
    case 4:
        if (statBit & 0x800) {
            x2_calcStatReset(unit, 4, 0x1000);
        }
        if (statBit & 0x1000) {
            x2_calcStatReset(unit, 4, 0x800);
        }
        if (statBit & 0x200) {
            x2_calcStatReset(unit, 4, 0x400);
        }
        if (statBit & 0x400) {
            x2_calcStatReset(unit, 4, 0x200);
        }
        break;
    }
    return 1;
}

/* calcStatProtectSet: sets mask bits in altMask[statIdx] for statIdx 3 and 4. */
int x2_calcStatProtectSet(BattleUnit *owner, int statIdx, int mask) {
    if (statIdx >= 3 && statIdx <= 4) {
        owner->stats->altMask[statIdx] |= mask;
    }
    return 1;
}

int x2_calcStatReset(BattleUnit *owner, int row, int mask) {
    StatBlock *stats;
    int bitIdx;

    if (row == 0) {
        return 0;
    }
    bitIdx = x2_calcStatBit2Idx(mask);
    stats = owner->stats;
    stats->activeMask[row - 1] &= ~mask;
    stats->turnCount[row - 1][bitIdx] = 0;
    return 1;
}

/* calcStatProtectReset: clears mask bits in altMask[statIdx] for statIdx 3 and 4. */
int x2_calcStatProtectReset(BattleUnit *owner, int statIdx, int mask) {
    if (statIdx >= 3 && statIdx <= 4) {
        owner->stats->altMask[statIdx] &= ~mask;
    }
    return 1;
}

/* calcStatResetCha: clears every row's activeMask and turn counts. */
void x2_calcStatResetCha(BattleUnit *owner) {
    int row;
    int col;

    row = 1;
    do {
        owner->stats->activeMask[row - 1] = 0;
        col = 0;
        do {
            owner->stats->turnCount[row - 1][col] = 0;
            col++;
        } while (col < 16);
        row++;
    } while (row < 5);
}

/* calcStatTurn: each turn, counts down the turn counts of the active statuses and clears those that run out. */
void x2_calcStatTurn(BattleUnit *owner) {
    int row;
    int col;
    StatBlock *stats;
    int nextRow;
    int count;

    stats = owner->stats;
    for (row = 0; row < 4; row++) {
        col = 0;
        nextRow = row + 1;
        do {
            if ((stats->activeMask[row] & x2_calcStatIdx2Bit(col)) != 0) {
                count = (signed char)stats->turnCount[row][col];
                if (count >= 0) {
                    count = count - 1;
                    if (count <= 0) {
                        x2_calcStatReset(owner, nextRow, x2_calcStatIdx2Bit(col));
                        count = 0;
                    }
                    stats->turnCount[row][col] = count;
                }
            }
            col++;
        } while (col < 16);
    }
}

/*
 * calcStatDefTurnGet: default turn count of status statBit in row, from calcStatDefTurnTable (row 1 to 4 only).
 * The table is 64 bytes, so row 4 (bytes 64 to 79 at row * 16) reads past its end into calcTables.inflictPenalty.
 */
signed char x2_calcStatDefTurnGet(int row, int statBit) {
    int bitIdx;

    if (row == 0 || row >= 5) {
        return 0;
    }
    bitIdx = x2_calcStatBit2Idx(statBit);
    return (signed char)x2_calcStatDefTurnTable[(row * 16) + bitIdx];
}

/*
 * The inverse of calcStatIdx2Bit below: the index of statBit's lowest set bit
 * among the 16 status bits calcStatSet, calcStatReset and calcStatDefTurnGet
 * index with it, or 16 when statBit holds none of them.
 */
int x2_calcStatBit2Idx(int statBit) {
    int statIdx;
    int mask;

    mask = 1;
    for (statIdx = 0; statIdx < 16; statIdx++) {
        if (statBit & mask) {
            break;
        }
        mask <<= 1;
    }
    return statIdx;
}

int x2_calcStatIdx2Bit(int statIdx) {
    return 1 << statIdx;
}

/*
 * calcStatInflictPenaltyGet: signed byte of calcTables.inflictPenalty for rows 1 and 2 and the status bit's index.
 * The table is 44 bytes, so row 2 bits 12 to 15 read past its end into calcTables.entryMasks.
 * calcStatInflictRate subtracts it from the chance when calcStatResist returns 0.
 */
signed char x2_calcStatInflictPenaltyGet(int row, int statBit) {
    int bitIdx;

    if (row == 0 || row >= 3) {
        return 0;
    }
    bitIdx = x2_calcStatBit2Idx(statBit);
    return (signed char)x2_calcTables.inflictPenalty[(row * 16) + bitIdx];
}

int x2_calcStatInflictRate(struct AttackCommand *command, BattleUnit **targetSlot, int row, int statBit) {
    int base;
    int rate;
    int penalty;

    if (command->kind == 4) {
        base = 200;
    } else {
        base = command->attacker->stats->inflictBase;
    }
    rate = base;
    rate += x2_calcSkill(*targetSlot, 0x800, 0x4000);
    if (x2_calcStatResist(*targetSlot, row, statBit) == 0) {
        penalty = x2_calcStatInflictPenaltyGet(row, statBit);
    } else {
        penalty = 0;
    }
    rate -= penalty;
    if (rate < 0) {
        rate = 0;
    }
    if (rate > PERCENT_MAX) {
        return PERCENT_MAX;
    }
    return rate;
}

/* calcSkillInit: refresh the unit's bonuses from its equipment, its effect codes and the slot table, then set its fixed
 * stat values. Always returns 1. */
int x2_calcSkillInit(BattleUnit *unit) {
    struct EsAccessoryRecord *equipItem;
    struct SkillRecord *statusRecord;
    int i;
    int code;

    for (i = 0; i < 4; i++) {
        if (unit->stats->equipId[i] != 0) {
            equipItem = x2_accessoryRecordGet(unit->stats->equipId[i]);
            code = equipItem->code;
            if (code != 0) {
                x2_calcSkillInitSub(unit, code);
            }
        }
    }
    for (i = 0; i < 4; i++) {
        code = unit->stats->effectCode[i];
        if (code != 0) {
            x2_calcSkillInitSub(unit, code);
        }
    }
    for (i = 1; i < 0x80; i++) {
        if (x2_slotFlagTest(unit, i) != 0) {
            statusRecord = x2_skillRecordGet(i);
            if ((statusRecord->slotFlags & 0x2000) != 0) {
                x2_calcSkillInitSub(unit, i);
            }
        }
    }
    if (x2_calcSkillEquChk(unit, 0xF) != 0) {
        unit->stats->effectFlag72 = 4;
    }
    if (x2_calcSkillEquChk(unit, 0x32) != 0) {
        unit->stats->stockCount = 1;
    }
    if (x2_calcSkillEquChk(unit, 0x3F) != 0) {
        unit->stats->counter12 += 1;
        if ((signed char)unit->stats->counter12 >= 0x10) {
            unit->stats->counter12 = 0xF;
        }
    }
    if (x2_calcSkillEquChk(unit, 0x63) != 0) {
        unit->stats->esEnergy = 100;
    }
    if (x2_calcSkillEquChk(unit, 0x64) != 0) {
        unit->stats->esEnergyMax = 300;
    }
    return 1;
}

/* calcSkillInitSub: a bonus record flagged 0x8000 adds its value, scaled by calcSkill, to the unit's halfword at +0x8,
 * capped at 999. Other branches not evidenced here. */
void x2_calcSkillInitSub(BattleUnit *unit, int recordIdx) {
    SkillRecord *record;
    StatBlock *stats;
    int value;
    int scale;
    int statIdx;
    int cellOffset;
    int cellsLeft;
    int rowBase;
    int cellMax;
    unsigned char *statCells;
    unsigned char *statCapCells;
    unsigned char *loopStatCells;
    unsigned char *loopStatCapCells;

    record = x2_skillRecordGet(recordIdx);
    stats = unit->stats;
    if (record->flags & 0x8000) {
        value = record->code & 0x7F;
        scale = x2_calcSkill(unit, 0x8000, 0x80);
        if (scale > 0) {
            value *= scale;
        }
        if (record->code & 0x8000) {
            stats->physAttack += value;
            if (stats->physAttack >= 1000) {
                stats->physAttack = STAT_CAP_PHYS;
            }
        }
        if (record->code & 0x4000) {
            stats->physDefence += value;
            if (stats->physDefence >= 1000) {
                stats->physDefence = STAT_CAP_PHYS;
            }
        }
        if (record->code & 0x2000) {
            stats->hitRate += value;
            if (stats->hitRate >= 101) {
                stats->hitRate = PERCENT_MAX;
            }
        }
        if (record->code & 0x1000) {
            stats->evadeRate += value;
            if (stats->evadeRate >= 101) {
                stats->evadeRate = PERCENT_MAX;
            }
        }
        if (record->code & 0x800) {
            stats->magAttack += value;
            if (stats->magAttack >= 1000) {
                stats->magAttack = STAT_CAP_PHYS;
            }
        }
        if (record->code & 0x400) {
            stats->magDefence += value;
            if (stats->magDefence >= 1000) {
                stats->magDefence = STAT_CAP_PHYS;
            }
        }
        if (record->code & 0x200) {
            stats->counter12 += value;
            if ((signed char)stats->counter12 >= 16) {
                stats->counter12 = 15;
            }
        }
        if (record->code & 0x100) {
            stats->maxHp += stats->maxHp * value / PERCENT_MAX;
            if ((unsigned short)unit->stats->key - 11 < 5U) {
                if (stats->maxHp > 99999) {
                    stats->maxHp = 99999;
                }
            } else if (stats->maxHp >= 10000) {
                stats->maxHp = 9999;
            }
            stats->maxEp += stats->maxEp * value / PERCENT_MAX;
            if (stats->maxEp >= 100) {
                stats->maxEp = 99;
            }
        }
    }
    if (record->flags & 0x4000) {
        x2_calcStatProtectSet(unit, record->flags & 0xF, record->code);
    }
    if (record->flags & 0x2000) {
        scale = ((record->flags & 0xF0) >> 4) * 5;
        value = record->flags & 0xF;
        if (value != 15) {
            statIdx = x2_calcStatBit2Idx(record->code);
            statCells = (unsigned char *)unit->stats + 8;
            cellOffset = value * 16;
            cellOffset += statIdx;
            cellOffset += 32;
            statCells[cellOffset] += scale;
            statCapCells = (unsigned char *)unit->stats + 8;
            if ((signed char)statCapCells[cellOffset] >= 101) {
                statCapCells[cellOffset] = PERCENT_MAX;
            }
        } else {
            value = 1;
            cellMax = PERCENT_MAX;
            rowBase = 16;
            for (; value < 3; value++) {
                cellOffset = rowBase + 32;
                cellsLeft = 15;
                do {
                    loopStatCells = (unsigned char *)unit->stats + 8;
                    loopStatCells[cellOffset] += scale;
                    loopStatCapCells = (unsigned char *)unit->stats + 8;
                    if ((signed char)loopStatCapCells[cellOffset] >= 101) {
                        loopStatCapCells[cellOffset] = cellMax;
                    }
                    cellOffset++;
                } while (--cellsLeft >= 0);
                rowBase += 16;
            }
        }
    }
}

/* calcSkill: sums calcSkillSub over the four equipment ids at +0x86 of the unit block (each item's halfword at +0xA is
 * the code). */
int x2_calcSkill(BattleUnit *unit, int flagMask, int codeMask) {
    struct EsAccessoryRecord *item;
    struct SkillRecord *record;
    int sum;
    int code;
    int i;

    sum = 0;
    for (i = 0; i < 4; i++) {
        if (unit->stats->equipId[i] != 0) {
            item = x2_accessoryRecordGet(unit->stats->equipId[i]);
            code = item->code;
            if (code != 0) {
                sum += x2_calcSkillSub(unit, code, flagMask, codeMask);
            }
        }
    }
    for (i = 0; i < 4; i++) {
        code = unit->stats->effectCode[i];
        if (code != 0) {
            sum += x2_calcSkillSub(unit, code, flagMask, codeMask);
        }
    }
    for (i = 1; i < 128; i++) {
        if (x2_slotFlagTest(unit, i) != 0) {
            record = x2_skillRecordGet(i);
            if ((record->slotFlags & 0x2000) != 0) {
                sum += x2_calcSkillSub(unit, i, flagMask, codeMask);
            }
        }
    }
    return sum;
}

/* calcSkillSub: low 7 bits of a record's code when its flags and code pass the masks, else 0. */
int x2_calcSkillSub(BattleUnit *unusedUnit, int recordIdx, int flagMask, int codeMask) {
    SkillRecord *record;
    int code;

    record = x2_skillRecordGet(recordIdx);
    if ((record->flags & flagMask) != 0) {
        code = record->code;
        if ((code & codeMask) != 0) {
            return code & 0x7F;
        }
    }
    return 0;
}

/* calcAccEquChk: true when the value is one of the four equipment ids (halfwords at +0x86). */
int x2_calcAccEquChk(BattleUnit *owner, int id) {
    StatBlock *block;
    int idx;

    block = owner->stats;
    for (idx = 0; idx < 4; idx++) {
        if (id == block->equipId[idx]) {
            return 1;
        }
    }
    return 0;
}

int x2_calcSkillEquChk(BattleUnit *unit, int effectCode) {
    SkillRecord *record;
    EsAccessoryRecord *item;
    int i;

    record = x2_skillRecordGet(effectCode);
    if ((record->slotFlags & 0x2000) != 0) {
        if (x2_slotFlagTest(unit, effectCode) != 0) {
            return 1;
        }
    } else {
        for (i = 0; i < 4; i++) {
            if (unit->stats->equipId[i] != 0) {
                item = x2_accessoryRecordGet(unit->stats->equipId[i]);
                if (effectCode == item->code) {
                    return 1;
                }
            }
        }
        for (i = 0; i < 4; i++) {
            if (effectCode == unit->stats->effectCode[i]) {
                return 1;
            }
        }
    }
    return 0;
}

/* calcSkillEquChkAll: true when a unit of side 0 (the party, unitTblGet) has effect code effectCode. menuTgtStatusDraw
 * calls it with 0x10. */
int x2_calcSkillEquChkAll(int effectCode) {
    BattleUnit **entries;
    BattleUnit *entry;
    int count;
    int idx;

    idx = 0;
    count = x2_unitTblGet(0, &entries);
    if (count > 0) {
        do {
            entry = entries[idx];
            idx++;
            if (entry != 0 && x2_calcSkillEquChk(entry, effectCode) != 0) {
                return 1;
            }
        } while (idx < count);
    }
    return 0;
}

/* ---- slot records and flags ---- */
/* Record for the owner's slot index, or 0 when the index is 16 or more. */
SlotRecord *x2_slotRecordGet(BattleUnit *owner) {
    int slot;

    slot = owner->stats->key;
    if (slot >= BATTLE_SLOT_KEY_LIMIT) {
        return 0;
    }
    return x2_slotRecordByIndex(slot);
}

/* Record for the slot index given, or 0 when the index is 16 or more. */
SlotRecord *x2_slotRecordByIndex(int index) {
    if (index >= BATTLE_SLOT_KEY_LIMIT) {
        return 0;
    }
    if (index == 0) {
        /* Record 0 lay right before slotRecordTable in the original, in the last 0x40 bytes of the battle block
         * table (its sixteenth block, which no slot uses). */
        return (SlotRecord *)((unsigned char *)&x2_battleSlotTable + sizeof(x2_battleSlotTable) - 0x40);
    }
    return (SlotRecord *)((index << 6) + (x2_slotRecordTable - 0x40));
}

int x2_slotFlagSet(BattleUnit *owner, int bit) {
    SlotRecord *record;

    if ((unsigned int)(bit - 1) >= 64) {
        return 0;
    }
    bit = bit - 1;
    record = x2_slotRecordGet(owner);
    record->flagBits[bit / 8] |= 1 << (bit % 8);
    return 1;
}

/* Tests flag bit 'bit' (1-based, 1..104) of the owner's slot record; returns 1 when set, 0 when clear, out of range or
 * the slot is 16 or more. */
int x2_slotFlagTest(BattleUnit *owner, int bit) {
    SlotRecord *record;

    if ((unsigned int)(bit - 1) >= 104) {
        return 0;
    }
    if (owner->stats->key >= BATTLE_SLOT_KEY_LIMIT) {
        return 0;
    }
    record = x2_slotRecordGet(owner);
    bit = bit - 1;
    return ((unsigned int)record->flagBitsSigned[bit / 8] >> (bit % 8)) & 1;
}

/* Clears flag bit 'bit' (1-based, 1..64) in the owner's slot record; returns 1 when the index is in range, 0 otherwise.
 */
int x2_slotFlagClear(BattleUnit *owner, int bit) {
    SlotRecord *record;

    if ((unsigned int)(bit - 1) >= 64) {
        return 0;
    }
    bit = bit - 1;
    record = x2_slotRecordGet(owner);
    record->flagBits[bit / 8] &= ~(1 << (bit % 8));
    return 1;
}

/* Sets code bit 'bit' (1-based, 1..59) in the owner's slot record; returns 1 when the index is in range, 0 otherwise.
 */
int x2_slotCodeSet(BattleUnit *owner, int bit) {
    SlotRecord *record;

    if ((unsigned int)(bit - 1) >= SLOT_CODE_COUNT) {
        return 0;
    }
    bit = bit - 1;
    record = x2_slotRecordGet(owner);
    record->codeBits[bit / 8] |= 1 << (bit % 8);
    return 1;
}

/* Tests code bit 'bit' (1-based, 1..59) of the owner's slot record; returns 1 when set, 0 when clear, out of range or
 * the slot is 16 or more. */
int x2_slotCodeTest(BattleUnit *owner, int bit) {
    SlotRecord *record;

    if ((unsigned int)(bit - 1) >= SLOT_CODE_COUNT) {
        return 0;
    }
    if (owner->stats->key >= BATTLE_SLOT_KEY_LIMIT) {
        return 0;
    }
    record = x2_slotRecordGet(owner);
    bit = bit - 1;
    return ((unsigned int)record->codeBitsSigned[bit / 8] >> (bit % 8)) & 1;
}

/* Sets pair bit 'index' (1-based, 1..16) in both slot records named by the link record for it; returns 1 when in range,
 * 0 otherwise. The parameter becomes the 0-based bit index after the link lookup. */
int x2_slotPairSet(int index) {
    DoubleTechRecord *link;
    SlotRecord *firstRecord;
    SlotRecord *secondRecord;
    int mask;

    if ((unsigned int)(index - 1) >= SLOT_PAIR_COUNT) {
        return 0;
    }
    link = x2_pairLinkGet(index);
    index = index - 1;
    mask = 1;
    firstRecord = x2_slotRecordByIndex(link->slotFirst);
    firstRecord->pairBits[index / 8] |= mask << (index % 8);
    secondRecord = x2_slotRecordByIndex(link->slotSecond);
    secondRecord->pairBits[index / 8] |= mask << (index % 8);
    return 1;
}

/* Reads pair bit 'index' (1-based, 1..16) of the slot record linked from the given index; returns 0 when the index is
 * out of range. The parameter becomes the 0-based bit index after the link lookup. */
int x2_slotPairTest(int index) {
    DoubleTechRecord *link;
    SlotRecord *record;

    if ((unsigned int)(index - 1) >= SLOT_PAIR_COUNT) {
        return 0;
    }
    link = x2_pairLinkGet(index);
    index = index - 1;
    record = x2_slotRecordByIndex(link->slotFirst);
    return ((unsigned int)record->pairBitsSigned[index / 8] >> (index % 8)) & 1;
}

/* Sets mark bit 'bit' (1-based, 1..21) of the owner's slot record; returns 1 when the index is in range, 0 otherwise.
 */
int x2_slotMarkSet(BattleUnit *owner, int bit) {
    SlotRecord *record;

    if ((unsigned int)(bit - 1) >= SLOT_MARK_COUNT) {
        return 0;
    }
    bit = bit - 1;
    record = x2_slotRecordGet(owner);
    record->markBits[bit / 8] |= 1 << (bit % 8);
    return 1;
}

/* Tests mark bit 'bit' (1-based, 1..21) of the owner's slot record; returns 1 when set, 0 when clear, out of range or
 * the slot is 16 or more. */
int x2_slotMarkTest(BattleUnit *owner, int bit) {
    SlotRecord *record;

    if ((unsigned int)(bit - 1) >= SLOT_MARK_COUNT) {
        return 0;
    }
    if (owner->stats->key >= BATTLE_SLOT_KEY_LIMIT) {
        return 0;
    }
    record = x2_slotRecordGet(owner);
    bit = bit - 1;
    return ((unsigned int)record->markBitsSigned[bit / 8] >> (bit % 8)) & 1;
}

/* Clears mark bit 'bit' (1-based, 1..21) of the owner's slot record; returns 1 when the index is in range, 0 otherwise.
 */
int x2_slotMarkClear(BattleUnit *owner, int bit) {
    SlotRecord *record;

    if ((unsigned int)(bit - 1) >= SLOT_MARK_COUNT) {
        return 0;
    }
    bit = bit - 1;
    record = x2_slotRecordGet(owner);
    record->markBits[bit / 8] &= ~(1 << (bit % 8));
    return 1;
}

/* ---- battle results and growth ---- */

/* Clears the battle result block. */
void x2_monsGainInit(void) {
    memset(&battleResult, 0, sizeof(battleResult));
}

/* Returns the battle result block. */
struct BattleResult *x2_monsGainPtrGet(void) {
    return &battleResult;
}

/*
 * Adds the battle result of one unit: the enemy reward record gives the experience, skill points,
 * class points and two (category, id) pairs; each pair is taken on a percent roll and stored in
 * the next free battle result slot. Without a source, rate still holds the skill point multiplier
 * (or 1) from the step above and is rolled as the first drop chance.
 */
void x2_monsGainSet(BattleUnit *unit) {
    int rate;
    struct EnemyRewardRecord *keyRecord;
    struct BattleResult *result;
    BattleUnit *source;
    int category;
    int id;

    category = 0;
    id = 0;
    source = STAT_SOURCE(unit->stats);
    result = x2_monsGainPtrGet();
    keyRecord = x2_enemyRewardRecordGet(unit->stats->key);
    result->exp += keyRecord->exp;
    if (x2_actStepCounterValue() == 2) {
        rate = x2_actStepCounterGet()->skillPointMultiplier;
    } else {
        rate = 1;
    }
    result->skillPointsTotal += keyRecord->skillPoints * rate;
    result->classPointsTotal += keyRecord->classPoints;
    if (x2_cheat_guaranteed_drops()) {
        if (keyRecord->firstCategory != 0 && keyRecord->firstId != 0 && !(unit->flags & 0x10000) && result->count < 8) {
            result->categories[result->count] = keyRecord->firstCategory;
            result->ids[result->count] = keyRecord->firstId;
            result->count += 1;
        }
        if (keyRecord->secondCategory != 0 && keyRecord->secondId != 0 && !(unit->flags & 0x8000) &&
            result->count < 8) {
            result->categories[result->count] = keyRecord->secondCategory;
            result->ids[result->count] = keyRecord->secondId;
            result->count += 1;
        }
    } else {
        if (source != 0) {
            rate = keyRecord->firstChance;
            rate += x2_calcSkill(source, 0x400, 0x2000);
            if (rate >= 101) {
                rate = PERCENT_MAX;
            }
        }
        if (x2_ov01RollPercent(rate) != 0 && !(unit->flags & 0x10000)) {
            category = keyRecord->firstCategory;
            id = keyRecord->firstId;
        } else if (x2_ov01RollPercent(keyRecord->secondChance) != 0 && !(unit->flags & 0x8000)) {
            category = keyRecord->secondCategory;
            id = keyRecord->secondId;
        }
        if (category != 0) {
            if (result->count < 8) {
                result->categories[result->count] = category;
                result->ids[result->count] = id;
                result->count += 1;
            }
        }
    }
}

/*
 * Party snapshots: clears partySnapshots and the first three entries of partySnapshotPtrs, copies each
 * party unit (unitTblGet side 0) into a slot of partySnapshots and stores that slot's address in
 * partySnapshotPtrs. Also saves the party's stock count in startStockCount.
 */

void x2_partySnapshotBuild(void) {
    BattleUnit **units;
    int count;
    BattleUnit *snapshots;
    int i;

    x2_calcPara2Org();
    x2_startStockCount = boostGaugeParty[0].stock;
    snapshots = partySnapshots;
    memset(snapshots, 0, sizeof(partySnapshots));
    memset(partySnapshotPtrs, 0, 3 * sizeof(partySnapshotPtrs[0]));
    count = x2_unitTblGet(0, &units);
    for (i = 0; i < count; i++) {
        if (units[i] != 0) {
            snapshots[i] = *units[i];
            partySnapshotPtrs[i] = &snapshots[i];
        }
    }
}

/* Stores the snapshot pointer table in *snapshots and returns the party size, 3. */
int x2_partySnapshotGet(BattleUnit ***snapshots) {
    *snapshots = partySnapshotPtrs;
    return 3;
}

void x2_calcDeadReset(void) {
    BattleUnit **snapshots[1];
    int count;
    int i;
    int key;
    StatBlock *slot;

    count = x2_partySnapshotGet(snapshots);
    for (i = 0; i < count; i++) {
        if (snapshots[0][i] == 0) {
            continue;
        }
        key = snapshots[0][i]->stats->key;
        if (key >= BATTLE_SLOT_KEY_LIMIT) {
            continue;
        }
        slot = x2_battleSlotGet(key);
        if ((snapshots[0][i]->flags & UNIT_FLAG_DOWN) != 0 || slot->hp == 0) {
            slot->hp = 1;
        }
    }
}

int x2_calcLvUp(int key, int gain, struct BattleResultRow *row);
void x2_battleAbsentUnitsApply(int lowKeys, int divisor);
void x2_calcResultSub(BattleUnit *unit, int *gains, int divisor, struct BattleResultRow *outRow);

/*
 * Closes a battle: counts the party units that are still up, hands the battle result pairs to the
 * data box, and fills one 28-byte row per party unit of keys below 16 (key, the three stat gains,
 * the levels and the hp and ep caps the experience granted). Returns the party size.
 */
int x2_calcResult(struct BattleResultRow *rows) {
    struct BattleResult *result;
    BattleUnit **snapshots;
    BattleUnit **partyList;
    StatBlock *slot;
    int count;
    int alive;
    int levelsBefore;
    int maxHpBefore;
    int maxEpBefore;
    int lowKey;
    int key;
    int i;

    lowKey = 1;
    alive = 0;
    result = x2_monsGainPtrGet();
    count = x2_partySnapshotGet(&snapshots);
    for (i = 0; i < count; i++) {
        if (snapshots[i] != 0 && (snapshots[i]->flags & UNIT_FLAG_DOWN) == 0) {
            alive++;
        }
    }
    for (i = 0; i < result->count; i++) {
        x2_dataBoxInc(result->categories[i], result->ids[i]);
    }
    /* PORT: Cheats — EXP / SP / CP multipliers in 64-bit arithmetic with pool caps scaled by alive shares. */
    {
        const int expMult = x2_cheat_exp_multiplier();
        const int spMult = x2_cheat_sp_multiplier();
        const int cpMult = x2_cheat_cp_multiplier();
        const int64_t shares = alive > 0 ? (int64_t)alive : 1;
        const int64_t expPoolCap = (int64_t)SLOT_TOTAL_CAP * shares;
        const int64_t ptPoolCap = (int64_t)SLOT_CAPPED_CAP * shares;

        if (expMult > 1 && result->exp > 0) {
            int64_t scaled = (int64_t)result->exp * (int64_t)expMult;
            result->exp = scaled > expPoolCap ? (int)expPoolCap : (int)scaled;
        }
        if (spMult > 1 && result->skillPointsTotal > 0) {
            int64_t scaled = (int64_t)result->skillPointsTotal * (int64_t)spMult;
            result->skillPointsTotal = scaled > ptPoolCap ? (int)ptPoolCap : (int)scaled;
        }
        if (cpMult > 1 && result->classPointsTotal > 0) {
            int64_t scaled = (int64_t)result->classPointsTotal * (int64_t)cpMult;
            result->classPointsTotal = scaled > ptPoolCap ? (int)ptPoolCap : (int)scaled;
        }
    }
    /* PORT: the battle report: what the battle paid. */
    x2_battle_report_result(result->exp, result->skillPointsTotal, result->classPointsTotal, result->count);
    for (i = 0; i < count; i++) {
        if (snapshots[i] == 0) {
            continue;
        }
        if (snapshots[i]->stats->key >= BATTLE_SLOT_KEY_LIMIT) {
            continue;
        }
        memset(rows, 0, sizeof(*rows));
        partyList = snapshots;
        key = partyList[i]->stats->key;
        rows->key = key;
        if ((partyList[i]->flags & UNIT_FLAG_DOWN) == 0) {
            x2_calcResultSub(partyList[i], &result->exp, alive, rows);
            slot = x2_battleSlotGet(key);
            levelsBefore = slot->expLevel;
            maxHpBefore = slot->maxHp;
            maxEpBefore = slot->maxEp;
            if (x2_calcLvUp(key, rows->expGain, rows) != 0) {
                rows->levelGain = slot->expLevel - levelsBefore;
                rows->maxHpGain = slot->maxHp - maxHpBefore;
                rows->maxEpGain = slot->maxEp - maxEpBefore;
            }
            lowKey = (unsigned)((unsigned short)snapshots[i]->stats->key - 1) < 10;
        }
        rows++;
    }
    x2_battleAbsentUnitsApply(lowKey, alive);
    return count;
}

/*
 * Pays the battle result to the units that were left out of the party snapshots: for each key
 * of the battle mask list that no snapshot unit carries, the unit is bound, its stat gains
 * and experience are taken from the result and its hp and ep are raised by a quarter of the
 * caps (half with effect code 20).
 */
void x2_battleAbsentUnitsApply(int lowKeys, int divisor) {
    struct BattleResult *result;
    int keys[12];
    int gains[20];
    struct BattleResultRow row;
    BattleUnit **snapshots;
    BattleUnit *unit;
    StatBlock *slot;
    int keyCount;
    int partyCount;
    int found;
    int key;
    int hp;
    int ep;
    int i;
    int j;

    result = x2_monsGainPtrGet();
    memset(gains, 0, sizeof(gains));
    keyCount = x2_battleMaskWordsMember(keys);
    partyCount = x2_partySnapshotGet(&snapshots);
    for (i = 0; i < keyCount; i++) {
        key = keys[i];
        found = 0;
        for (j = 0; j < partyCount; j++) {
            if (snapshots[j] != 0 && key == snapshots[j]->stats->key) {
                found = 1;
                break;
            }
        }
        if (found == 1) {
            continue;
        }
        if (lowKeys != 0 ? key >= 11 : key < 11) {
            continue;
        }
        if (x2_battleEntryFindByKey(key) == 0) {
            gains[0] = result->exp / 4 * 3;
        } else {
            gains[0] = result->exp;
        }
        unit = x2_calcTotalParaMenuSub(key, 0);
        slot = x2_battleSlotGet(key);
        row.key = key;
        x2_calcResultSub(unit, gains, divisor, &row);
        x2_calcLvUp(key, row.expGain, &row);
        hp = unit->stats->maxHp / 4;
        ep = unit->stats->maxEp / 4;
        if (x2_calcSkillEquChk(unit, 20) != 0) {
            hp *= 2;
            ep *= 2;
        }
        x2_calcHp(unit, hp);
        x2_calcEp(unit, ep);
        slot->hp = unit->stats->hp;
        slot->ep = unit->stats->ep;
    }
}

/*
 * Adds the three stat gains of unit to its slot record. A zero or negative
 * divisor clears out instead. Each gain is raised by its effect sum and the
 * record totals are capped.
 */
void x2_calcResultSub(BattleUnit *unit, int *gains, int divisor, struct BattleResultRow *outRow) {
    SlotRecord *record;
    int gain;
    int bonus;

    if (divisor <= 0) {
        memset(outRow, 0, sizeof(*outRow));
        return;
    }
    record = x2_slotRecordGet(unit);
    if (record == 0) {
        return;
    }

    gain = gains[0] / divisor;
    bonus = x2_calcSkill(unit, 0x400, 0x8000);
    if (bonus > 0) {
        int64_t total = (int64_t)gain + ((int64_t)gain * (int64_t)bonus) / PERCENT_MAX;
        gain = total > SLOT_TOTAL_CAP ? SLOT_TOTAL_CAP : (int)total;
    }
    {
        int64_t total = (int64_t)record->expGain + (int64_t)gain;
        record->expGain = total > SLOT_TOTAL_CAP ? SLOT_TOTAL_CAP : (int)total;
    }
    outRow->expGain = gain;

    gain = gains[1] / divisor;
    bonus = x2_calcSkill(unit, 0x400, 0x4000);
    if (x2_calcSkillEquChk(unit, 63) != 0) {
        bonus += 10;
    }
    if (bonus > 0) {
        int64_t total = (int64_t)gain + ((int64_t)gain * (int64_t)bonus) / PERCENT_MAX;
        gain = total > SLOT_CAPPED_CAP ? SLOT_CAPPED_CAP : (int)total;
    }
    {
        int64_t total = (int64_t)record->skillPointsGain + (int64_t)gain;
        record->skillPointsGain = total > SLOT_CAPPED_CAP ? SLOT_CAPPED_CAP : (int)total;
    }
    outRow->skillPointsGain = gain;

    gain = gains[2] / divisor;
    {
        int64_t total = (int64_t)record->classPointsGain + (int64_t)gain;
        record->classPointsGain = total > SLOT_CAPPED_CAP ? SLOT_CAPPED_CAP : (int)total;
    }
    outRow->classPointsGain = gain;
}

/*
 * Adds gain to the experience counter of unit key; each time the counter reaches zero the unit
 * steps up one level (unitGrowthStep raises its stats) until the counter is positive again or the
 * level is 99. Returns 1 when the unit was at a lower level and the gain was spent, 0 when it
 * was already at level 99 or the counter stayed positive.
 */
int x2_calcLvUp(int key, int gain, struct BattleResultRow *row) {
    SlotRecord *slot;
    StatBlock *stat;
    UnitExpEntry *table;

    slot = x2_slotRecordByIndex(key);
    stat = x2_battleSlotGet(key);
    table = x2_dataExpTblGet();
    if (stat->expLevel >= 99) {
        if (slot->expCounter < 0) {
            slot->expCounter = 0;
        }
        return 0;
    }
    slot->expCounter -= gain;
    if (slot->expCounter > 0) {
        return 0;
    }
    while (slot->expCounter <= 0 && stat->expLevel < 99) {
        stat->expLevel++;
        x2_battle_report_level(key, stat->expLevel);
        slot->expCounter += table[stat->expLevel].exp;
        x2_unitGrowthStep(key);
    }
    if (stat->expLevel >= 99 && slot->expCounter < 0) {
        slot->expCounter = 0;
    }
    return 1;
}

/*
 * Steps the eight growth values of party slot key toward the matching targets of its
 * GrowthRecord. Each step is a share of the gap, scaled to 100 - expLevel, and is
 * added to the stat index i feeds: the physical and magic attack and defence, the two
 * rates, the hp cap and maxEp, each capped.
 */
void x2_unitGrowthStep(int key) {
    GrowthRecord *target;
    SlotRecord *slot;
    StatBlock *stat;
    int i;

    target = x2_growthRecordGet(key);
    slot = x2_slotRecordByIndex(key);
    stat = x2_battleSlotGet(key);
    for (i = 0; i < 8; i++) {
        int step;
        int goal = target->target[i];
        int current = slot->growth[i];
        int next = (100 * (goal - current) / (100 - stat->expLevel) + 25) / 50 + current;

        slot->growth[i] = next;
        step = next - current;
        switch (i) {
        case 0: {
            int sum = (unsigned short)stat->physAttack + step;
            stat->physAttack = sum;
            if ((short)sum >= 1000) {
                stat->physAttack = STAT_CAP_PHYS;
            }
            break;
        }
        case 1: {
            int sum = (unsigned short)stat->physDefence + step;
            stat->physDefence = sum;
            if ((short)sum >= 1000) {
                stat->physDefence = STAT_CAP_PHYS;
            }
            break;
        }
        case 2: {
            int sum = (unsigned short)stat->magAttack + step;
            stat->magAttack = sum;
            if ((short)sum >= 1000) {
                stat->magAttack = STAT_CAP_PHYS;
            }
            break;
        }
        case 3: {
            int sum = (unsigned short)stat->magDefence + step;
            stat->magDefence = sum;
            if ((short)sum >= 1000) {
                stat->magDefence = STAT_CAP_PHYS;
            }
            break;
        }
        case 4: {
            int sum = (unsigned char)stat->hitRate + step;
            stat->hitRate = sum;
            if ((signed char)sum >= 101) {
                stat->hitRate = PERCENT_MAX;
            }
            break;
        }
        case 5: {
            int sum = (unsigned char)stat->evadeRate + step;
            stat->evadeRate = sum;
            if ((signed char)sum >= 101) {
                stat->evadeRate = PERCENT_MAX;
            }
            break;
        }
        case 6: {
            int sum = stat->maxHp + step;
            int hpCap = key >= 11 ? 99999 : 9999;
            stat->maxHp = sum;
            if (stat->maxHp > hpCap) {
                stat->maxHp = hpCap;
            }
            break;
        }
        case 7: {
            int sum = (unsigned short)stat->maxEp + step;
            stat->maxEp = sum;
            if ((short)sum >= 100) {
                stat->maxEp = 99;
            }
            break;
        }
        }
    }
}

/*
 * Clears the 0x4000 flag of the unit. A unit whose sub-record state is 2 also
 * queues command 28 on its command queue.
 */
void x2_calcTurnStart(BattleUnit *obj) {
    Ov01Command command;

    /* Detector hook: a unit's turn began (units with a key below 16 are the party's). */
    x2_detect_battle_turn(1, obj->stats->key < 16);
    /* PORT: the battle report: a unit's turn began. */
    x2_battle_report_turn(obj->stats->key, obj->stats->key >= 16);
    obj->flags &= ~0x4000;
    /* PORT: Cheats — top up Boost gauge and Stock / E.S. energy at party turn start. */
    if (x2_cheat_is_party_unit(obj)) {
        if (x2_cheat_max_boost()) {
            boostGaugeParty[0].stock = boostGaugeParty[0].maxStock;
            boostGaugeParty[0].progress = BOOST_PROGRESS_PER_STOCK;
        }
        if (x2_cheat_max_stock()) {
            obj->stats->stockCount = UNIT_LEVEL_MAX;
            obj->stats->esEnergy = obj->stats->esEnergyMax;
        }
    }
    if (obj->stats->breakState == 2) {
        command.command = 28;
        x2_unitCmdSet(obj, &command);
    }
}

/* Clears the dirty mark and the 0x208 flag bits, then recomputes the unit value. */
void x2_calcTurnEnd(BattleUnit *obj) {
    /* Detector hook: a unit's turn ended. */
    x2_detect_battle_turn(0, obj->stats->key < 16);
    obj->stats->dirty = 0;
    obj->flags &= ~0x208;
    x2_unitValueReset(obj);
    x2_calcStatTurn(obj);
    /* PORT: Cheats — refill Stock / E.S. energy at party turn end (without freezing mid-combo). */
    if (x2_cheat_max_stock() && x2_cheat_is_party_unit(obj)) {
        obj->stats->stockCount = UNIT_LEVEL_MAX;
        obj->stats->esEnergy = obj->stats->esEnergyMax;
    }
}

/* Resets valueLevel to 0 and stores the calculated value as unitValue and unitValueSaved. */
void x2_unitValueReset(BattleUnit *obj) {
    int derived;
    StatBlock *stat;

    derived = x2_calcWct(obj);
    stat = obj->stats;
    stat->waitWeight = 0;
    stat->waitCounter = derived;
    stat->unitValueSaved = derived;
}

/*
 * Level-based value: (level - bias) * 9 + 180, then the status tests of
 * calcStatGet for (group 1, mask 1), (group 3, mask 0x40) and (group 3,
 * mask 0x80) add or subtract shares of it.
 */
int x2_calcWct(BattleUnit *obj) {
    StatBlock *stat;
    int levelBase;
    int derived;
    int adjust;
    int penalty;

    adjust = 0;
    stat = obj->stats;
    levelBase = (stat->waitWeight - stat->valueBias) * 9;
    derived = levelBase + 180;
    if (x2_calcStatGet(obj, 1, 1) != 0) {
        adjust = derived / 2;
    }
    if (x2_calcStatGet(obj, 3, 0x40) != 0) {
        penalty = derived;
        if (derived < 0) {
            penalty = levelBase + 183;
        }
        adjust -= penalty >> 2;
    }
    if (x2_calcStatGet(obj, 3, 0x80) != 0) {
        adjust -= derived / 2;
    }
    return derived + adjust;
}

/*
 * For a unit that can resCmdAct (calcBattleChk), lowers unitValue by 1, and by 1
 * more when ov01RollPercent(30) rolls; never below 0. Returns the new value.
 */
int x2_calcWctDec(BattleUnit *obj) {
    int value;
    int rolled;

    value = obj->stats->waitCounter;
    if (x2_calcBattleChk(obj) != 0) {
        rolled = x2_ov01RollPercent(30) != 0;
        value = value - rolled - 1;
        if (value < 0) {
            value = 0;
        }
    }
    obj->stats->waitCounter = value;
    return value;
}

/*
 * Returns the signed state byte of record index, or 0 when unit has effect code 0x13.
 * The caller (unitJobTypeAtk) adds the result to the unit's valueLevel (+0x64).
 */
signed char x2_unitRecordStateGet(BattleUnit *unit, int index) {
    signed char state;

    state = x2_tecRecordGet(index)->waitWeight;
    if (x2_calcSkillEquChk(unit, 0x13) != 0) {
        state = 0;
    }
    return state;
}

/*
 * Returns 1 when exactly one of the two units has key (+0x62) below 16, the same
 * split calcTrg2PE reads; 0 when both or neither are below it. When it returns 1,
 * tgtSelectTurnEnd walks all units (team 2) instead of one target.
 */
int x2_unitSidesDiffer(BattleUnit *unitA, BattleUnit *unitB) {
    if (unitA->stats->key < BATTLE_SLOT_KEY_LIMIT) {
        if (unitB->stats->key < BATTLE_SLOT_KEY_LIMIT) {
            return 0;
        }
        return 1;
    }
    return unitB->stats->key < BATTLE_SLOT_KEY_LIMIT;
}

/*
 * Returns 1 for a unit whose flags (+0x0C) lack 0x4 and for which the status
 * tests of calcStatGet for (group 1, 0x20), (group 2, 0x20) and (group 2, 0x1)
 * are all clear; 0 otherwise, and for a null unit.
 */
int x2_calcBattleChk(BattleUnit *unit) {
    if (unit == 0 || (unit->flags & UNIT_FLAG_DOWN) != 0 || x2_calcStatGet(unit, 1, 0x20) != 0 ||
        x2_calcStatGet(unit, 2, 0x20) != 0 || x2_calcStatGet(unit, 2, 0x1) != 0) {
        return 0;
    }
    return 1;
}

/*
 * Whether the record for index applies to entity: the body's effect row and the record flags allow it, its status
 * has no 0x4000, its scale test passes when it has a code, and each code (up to four, ended by zero) matches the
 * entity's unit state. A negative index is first resolved by battleEffectResolve.
 */
int x2_battleEffectApplies(BattleUnit *command, int index, BattleUnit *entity) {
    struct TecRecord *record;
    int code;
    signed char *gateCursor;
    signed char *gate;
    int i;
    struct XenoActor *commandUnit;
    struct XenoActor *entityUnit;

    if (entity == 0) {
        return 0;
    }
    if (index < 0) {
        index = x2_battleEffectResolve(command, index, entity);
    }
    if (index == 0) {
        return 0;
    }
    record = x2_tecRecordGet(index);
    if ((x2_effectPosGet(entity->stats->posIndex)[3] & 2) != 0 && (record->flags & 0x20) == 0) {
        return 0;
    }
    if ((entity->stats->flags & 0x4000) != 0) {
        return 0;
    }
    commandUnit = command->unit;
    entityUnit = entity->unit;
    if (record->code != 0) {
        if (x2_MMathActorsInRangeByKind(record->code, commandUnit, entityUnit, (float)record->scale / 100.0f) == 0) {
            return 0;
        }
    }
    gate = record->strikeZones;
    i = 0;
    code = *gate;
    if (code != 0) {
        gateCursor = gate;
        do {
            code &= x2_unitStateFlagGet(entity);
            if (code == 0) {
                return 0;
            }
            i++;
            gateCursor++;
            if (i >= 4) {
                break;
            }
            code = *gateCursor;
        } while (code != 0);
    }
    return 1;
}

/*
 * Returns 0 when the unit's flag 4 is set or its key is 16 or more; otherwise 1 when the unaligned hp cap at
 * +0x2 of its StatBlock, divided by four, reaches the unit's hp at +0x5C, and 0 when it does not. The read
 * at +0x2 is unaligned (lwl/lwr in the original).
 */
int x2_partyUnitHpLow(BattleUnit *owner) {
    StatBlock *stats;

    if ((owner->flags & UNIT_FLAG_DOWN) == 0) {
        stats = owner->stats;
        if (stats->key < BATTLE_SLOT_KEY_LIMIT) {
            if (stats->maxHp / 4 >= stats->hp) {
                return 1;
            }
        }
    }
    return 0;
}

/* Returns 1 or 0 for the key test the flags select, 2 when neither test applies. */
int x2_calcTrg2PE(BattleUnit *entity, int flags) {
    if ((flags & 3) == 1 || (flags & 4) != 0) {
        if (entity->stats->key < BATTLE_SLOT_KEY_LIMIT) {
            return 0;
        }
        return 1;
    }
    return (flags & 3) == 2 ? entity->stats->key < BATTLE_SLOT_KEY_LIMIT : 2;
}

/*
 * For a negative index, returns the first id effectIdListGet lists for -index whose record passes the flag tests
 * against the entity's unit state, or 0; a non-negative index is returned unchanged.
 */
int x2_battleEffectResolve(BattleUnit *command, int index, BattleUnit *entity) {
    int id;
    int stateFlags;
    int listPos;
    signed char recordFlags;

    if (index < 0) {
        stateFlags = x2_unitStateFlagGet(entity);
        if (entity->stats->breakState != 3 && (command->flags & 0x80) != 0) {
            stateFlags &= ~1;
        }
        listPos = 0;
        do {
            int magnitude;
            short *idList;

            magnitude = index;
            if (index < 0) {
                int negated;

                negated = -index;
                magnitude = negated;
            }
            idList = x2_effectIdListGet(magnitude);
            id = idList[listPos];
            if (id != 0) {
                recordFlags = x2_tecRecordGet(id)->strikeZones[0];
                if (((recordFlags & 8) == 0 || entity->stats->breakState == 2) &&
                    ((recordFlags & 0x10) == 0 || (command->flags & 0x2000) != 0) && (stateFlags & recordFlags) != 0) {
                    return id;
                }
            }
            listPos++;
        } while (listPos < 3);
        return 0;
    }
    return index;
}

/*
 * Returns 0 when the effect row for index has its flags bit 0 set or when a unit on side 2 has index as its index;
 * 1 otherwise.
 */
int x2_effectPosIsFree(BattleUnit *unused_arg0, int index) {
    BattleUnit **units;
    int count;
    int i;

    if ((x2_effectPosGet(index)[3] & 1) != 0) {
        return 0;
    }
    count = x2_unitTblGet(2, &units);
    for (i = 0; i < count; i++) {
        if (units[i] != 0 && index == units[i]->stats->posIndex) {
            return 0;
        }
    }
    return 1;
}

/* Counts the effect indices for which effectPosIsFree returns 1; the first argument is passed unchanged to it. */
int x2_effectPosCountFree(BattleUnit *passthrough) {
    int count;
    int index;

    count = 0;
    for (index = 0; index < x2_effectPosGetCount(); index++) {
        if (x2_effectPosIsFree(passthrough, index)) {
            count++;
        }
    }
    return count;
}

/*
 * Copies into out the battleMaskWordTable words that the status block's word mask selects and that no unit's body
 * key matches, and returns how many; out may be null. A nonzero calcStatGet result returns 0.
 */
int x2_battleMaskWordsUnmatched(BattleUnit *entity, int *out) {
    int words[0x14];
    BattleUnit **units;
    PartyStatusBlock *block;
    int count;
    int unitCount;
    int i;
    int bit;
    int wordIndex;
    int unitIndex;
    int matched;

    if (x2_calcStatGet(entity, 2, 0xFFFF) != 0) {
        return 0;
    }
    block = x2_ptGetStatusBlock();
    count = 0;
    for (i = 0; i < 16; i++) {
        bit = 1 << i;
        if ((block->presentMask & bit) != 0) {
            words[count] = x2_battleMaskWordTable[i];
            count++;
        }
    }
    words[count] = 0;
    count = 0;
    unitCount = x2_unitTblGet(0, &units);
    if (words[0] != 0) {
        wordIndex = 0;
        do {
            matched = 0;
            for (unitIndex = 0; unitIndex < unitCount; unitIndex++) {
                if (units[unitIndex] != 0 && words[wordIndex] == units[unitIndex]->stats->key) {
                    matched = 1;
                    break;
                }
            }
            if (matched != 1) {
                if (out != 0) {
                    out[count] = words[wordIndex];
                }
                count++;
            }
            wordIndex++;
        } while (words[wordIndex] != 0);
    }
    return count;
}

/*
 * Collects into found the units the side of target selects whose flag 4 matches flag 0x10 of flags, skipping
 * empty slots and units whose status has 0x4000 set, and returns how many. Flag 4 of flags stores target alone
 * into found instead and returns 1.
 */
int x2_calcTgtUnitTbl(BattleUnit *target, int flags, BattleUnit **found) {
    BattleUnit **sideUnits;
    int sideCount;
    int foundCount;
    int unitIndex;

    foundCount = 0;
    if ((flags & 4) != 0) {
        if (found != 0) {
            *found = target;
        }
        foundCount = 1;
    } else {
        sideCount = x2_unitTblGet(x2_calcTrg2PE(target, flags), &sideUnits);
        for (unitIndex = 0; unitIndex < sideCount; unitIndex++) {
            BattleUnit *unit;

            unit = sideUnits[unitIndex];
            if (unit == 0 || (unit->stats->flags & 0x4000) != 0) {
                continue;
            }
            if ((flags & 0x10) == 0) {
                if ((unit->flags & UNIT_FLAG_DOWN) != 0) {
                    continue;
                }
            } else if ((unit->flags & UNIT_FLAG_DOWN) == 0) {
                continue;
            }
            if (found != 0) {
                found[foundCount] = sideUnits[unitIndex];
            }
            foundCount++;
        }
    }
    return foundCount;
}

/*
 * Whether the entry for index passes: the entity has no stat 0x400 of group 2, calcTgtUnitTbl finds a unit for the
 * entry's index record's flags, the entity's limit is not below calcTakeEpGet's value, and calcEtherDisableGet returns
 * 0.
 */
int x2_calcEthEnableChk(BattleUnit *entity, int index) {
    EtherRecord *lookupEntry;
    unsigned char tecFlags;
    int tecIndex;

    lookupEntry = x2_etherRecordGet(index);
    tecIndex = lookupEntry->tecIndex;
    tecFlags = x2_tecRecordGet(tecIndex)->flags;
    if (x2_calcStatGet(entity, 2, 0x400) != 0) {
        return 0;
    }
    if (x2_calcTgtUnitTbl(entity, tecFlags, 0) == 0) {
        return 0;
    }
    if (entity->stats->ep < x2_calcTakeEpGet(entity, tecIndex) &&
        !(x2_cheat_infinite_ep() && x2_cheat_is_party_unit(entity))) {
        return 0;
    }
    return x2_calcEtherDisableGet(index) == 0;
}

/* Whether target is a valid target of the record id: the record's flags byte selects the units (calcTgtUnitTbl). */
int x2_calcItmEnableChk(BattleUnit *target, int id) {
    struct UsableItemRecord *hitAction;
    unsigned char tecFlags;

    hitAction = x2_usableItemRecordGet(id);
    tecFlags = x2_tecRecordGet(hitAction->entry)->flags;
    if (x2_dataBoxChkCategory1(id) <= 0) {
        return 0;
    }
    return x2_calcTgtUnitTbl(target, tecFlags, 0) != 0;
}

int x2_calcEntryMaskTest(int index, int mask) {
    if (index == 0 || index >= 11) {
        return 0;
    }
    return (x2_calcTables.entryMasks[index] & mask) != 0;
}

/*
 * Stores into found the effect indices of the band the entity's key selects (11, 12 or 13) whose mask test
 * passes and whose required level the entity's value_84 does not fall below, and returns how many; any other
 * key returns 0.
 */
int x2_calcKeyBandRecords(BattleUnit *entity, int *found) {
    StatBlock *statBlock;
    struct EsSpecialRecord *record;
    unsigned short rawKey;
    unsigned short metricMask;
    short bandKey;
    int firstIndex;
    int lastIndex;
    int count;
    int index;

    statBlock = entity->stats;
    count = 0;
    rawKey = statBlock->key;
    if ((unsigned int)(rawKey - 11) >= 5) {
        return 0;
    }
    bandKey = rawKey;
    switch (bandKey) {
    case 11:
        firstIndex = 1;
        lastIndex = 7;
        break;
    case 12:
        firstIndex = 8;
        lastIndex = 14;
        break;
    case 13:
        firstIndex = 15;
        lastIndex = 21;
        break;
    default: return 0;
    }
    for (index = firstIndex; index <= lastIndex; index++) {
        record = x2_attackLevelRecordGet(index);
        metricMask = record->entryMask;
        if (x2_calcEntryMaskTest(statBlock->linkedSlots[1], metricMask) == 0) {
            continue;
        }
        if (statBlock->esEnergyMax < record->requiredLevel) {
            continue;
        }
        found[count] = index;
        count++;
    }
    return count;
}

/* Returns 1 when the entity's current value reaches the required level of the record index selects, 0 otherwise. */
int x2_calcCurrentMeetsRecord(BattleUnit *entity, int index) {
    struct EsSpecialRecord *levelRecord;

    levelRecord = x2_attackLevelRecordGet(index);
    if (entity->stats->esEnergy < levelRecord->requiredLevel) {
        return 0;
    }
    return 1;
}

/*
 * Stores into found the effect indices 0..16 whose record pairs the entity's key with the acting unit's key
 * in either order, and returns how many.
 */
int x2_calcKeyPairRecords(BattleUnit *entity, int *found) {
    BattleUnit *actingUnit;
    DoubleTechRecord *pairLink;
    short entityKey;
    short actingKey;
    int count;
    int index;

    count = 0;
    actingUnit = x2_actStockGet()->x2_boost[1];
    if (actingUnit == 0) {
        return 0;
    }
    entityKey = entity->stats->key;
    actingKey = actingUnit->stats->key;
    for (index = 0; index < 17; index++) {
        if (x2_slotPairTest(index) != 0 && x2_actEntryFlagGet(index) == 0) {
            pairLink = x2_pairLinkGet(index);
            if ((pairLink->slotFirst == entityKey && pairLink->slotSecond == actingKey) ||
                (pairLink->slotFirst == actingKey && pairLink->slotSecond == entityKey)) {
                found[count] = index;
                count++;
            }
        }
    }
    return count;
}

/* Whether both the entity and the acting unit reach the level record record_index requires. */
int x2_calcLevelsMeetRecord(BattleUnit *entity, int record_index) {
    BattleUnit *actingUnit;
    DoubleTechRecord *pairLink;

    actingUnit = x2_actStockGet()->x2_boost[1];
    if (actingUnit == 0) {
        return 0;
    }
    pairLink = x2_pairLinkGet(record_index);
    if (entity->stats->stockCount < pairLink->requiredLevel ||
        actingUnit->stats->stockCount < pairLink->requiredLevel) {
        return 0;
    }
    return 1;
}

/*
 * Collects into found the pair records 60..89 that hold code and whose partner code the acting unit satisfies,
 * and returns how many.
 */
int x2_calcPairedRecords(BattleUnit *unused, int code, int *found) {
    BattleUnit *actingUnit;
    unsigned char pairFirst;
    unsigned char pairSecond;
    int count;
    int index;

    count = 0;
    actingUnit = x2_actStockGet()->x2_boost[1];
    if (actingUnit == 0) {
        return 0;
    }
    for (index = 60; index < 90; index++) {
        pairFirst = x2_etherRecordGet(index)->firstCode;
        pairSecond = x2_etherRecordGet(index)->secondCode;
        if ((code == pairFirst && x2_slotCodeTest(actingUnit, pairSecond) != 0) ||
            (code == pairSecond && x2_slotCodeTest(actingUnit, pairFirst) != 0)) {
            found[count] = index;
            count++;
        }
    }
    return count;
}

/*
 * Returns 1 when calcEthEnableChk passes both for the entity and for the acting unit (the current entity of
 * actStockGet) with index, 0 otherwise.
 */
int x2_calcPairEntryUsable(BattleUnit *entity, int index) {
    BattleUnit *actingUnit;

    actingUnit = x2_actStockGet()->x2_boost[1];
    if (actingUnit == 0) {
        return 0;
    }
    if (x2_calcEthEnableChk(entity, index) == 0) {
        return 0;
    }
    return x2_calcEthEnableChk(actingUnit, index) != 0;
}

int x2_slotFlagCollect(BattleUnit *subject, int *found) {
    int count;
    int index;

    count = 0;
    for (index = 1; index < 11; index++) {
        if (x2_slotMarkTest(subject, index) != 0) {
            found[count] = index;
            count++;
        }
    }
    return count;
}

int x2_tgtSideAccepts(BattleUnit *obj, int id) {
    BattleUnit **sideUnits;
    struct SpecialAttackRecord *idRecord;
    int actionIndex;
    unsigned char tecFlags;
    int sideCount;
    int hits;
    int unitIndex;

    if (obj->stats->stockCount < x2_attackTargetRecordGet(id)->minLevel) {
        return 0;
    }
    idRecord = x2_attackTargetRecordGet(id);
    unitIndex = 0;
    hits = 0;
    actionIndex = idRecord->actionIndex;
    tecFlags = x2_tecRecordGet(actionIndex)->flags;
    sideCount = x2_unitTblGet(x2_calcTrg2PE(obj, tecFlags), &sideUnits);
    for (; unitIndex < sideCount; unitIndex++) {
        if (sideUnits[unitIndex] != 0) {
            if (x2_battleEffectApplies(obj, actionIndex, sideUnits[unitIndex]) != 0) {
                hits++;
            }
        }
    }
    return hits != 0;
}

/*
 * Units with key 3, 6 or 12 report 1 unless the event flags of cfEventGet
 * have 0x400 set; every other unit reports 0.
 */
int x2_calcCfEventKeyTest(BattleUnit *unit) {
    int eventFlags;

    if (unit != 0 && unit->stats != 0 &&
        (unit->stats->key == 3 || unit->stats->key == 6 || unit->stats->key == 12 ||
         (x2_cheat_anyone_escape() && unit->stats->key >= 1 && unit->stats->key < BATTLE_SLOT_KEY_LIMIT))) {
        eventFlags = x2_cfEventGet();
        if ((eventFlags & 0x400) == 0) {
            return 1;
        }
    }
    return 0;
}

BattleUnit *x2_tgtFindFirst(struct AttackCommand *record, BattleUnit *value) {
    BattleUnit *singleTarget[1];
    BattleUnit **sideUnits;
    BattleUnit *attacker;
    int actionFlags;
    int multiFlag;
    int valueAccepted;
    int sideCount;
    int side;
    int unitIndex;

    attacker = record->attacker;
    tgtIdx = 0;
    tgtNum = 0;
    tgtIdx = 0;
    actionFlags = x2_tecRecordGet(record->actionIdx)->flags;
    multiFlag = actionFlags & 0x8;
    if (multiFlag == 0) {
        valueAccepted = 0;
        if (value != 0 && x2_tgtFindChk(record, value)) {
            if (actionFlags & 4) {
                if (attacker == value) {
                    valueAccepted = 1;
                }
            } else if (actionFlags & 0x10) {
                if (value->flags & UNIT_FLAG_DOWN) {
                    valueAccepted = 1;
                }
            } else {
                if (!(value->flags & UNIT_FLAG_DOWN)) {
                    valueAccepted = 1;
                }
            }
        }
        if (valueAccepted == 1) {
            tgtTbl[0] = value;
            tgtNum = valueAccepted;
            return tgtTbl[tgtIdx++];
        }
    }
    if (actionFlags & 4) {
        singleTarget[0] = attacker;
        sideUnits = singleTarget;
        sideCount = 1;
    } else {
        if ((actionFlags & 3) == 3) {
            side = 2;
        } else if (actionFlags & 1) {
            if (attacker->stats->key >= BATTLE_SLOT_KEY_LIMIT) {
                side = 1;
            } else {
                side = 0;
            }
        } else {
            side = attacker->stats->key < BATTLE_SLOT_KEY_LIMIT;
        }
        sideCount = x2_unitTblGet(side, &sideUnits);
    }
    for (unitIndex = 0; unitIndex < sideCount; unitIndex++) {
        if (sideUnits[unitIndex] == 0 || !x2_tgtFindChk(record, sideUnits[unitIndex])) {
            continue;
        }
        if (actionFlags & 0x10) {
            if (!(sideUnits[unitIndex]->flags & UNIT_FLAG_DOWN)) {
                continue;
            }
        } else if (sideUnits[unitIndex]->flags & UNIT_FLAG_DOWN) {
            continue;
        }
        tgtTbl[tgtNum++] = sideUnits[unitIndex];
    }
    if (tgtNum == 0) {
        return 0;
    }
    if (multiFlag == 0) {
        tgtNum = 1;
    }
    return tgtTbl[tgtIdx++];
}

BattleUnit *x2_tgtFindNext(void) {
    if (tgtIdx >= tgtNum) {
        return 0;
    }
    return tgtTbl[tgtIdx++];
}

/* Whether the candidate unit value is an acceptable target for the command record. */
int x2_tgtFindChk(struct AttackCommand *record, BattleUnit *value) {
    return x2_battleEffectApplies(record->attacker, record->actionIdx, value) != 0;
}

/* Returns the entry at 0x00ac2430 when the unit's key is below 16, else the entry at 0x00ac2434. */
struct BoostGauge *x2_boostGaugeGet(BattleUnit *unit) {
    if (unit->stats->key < BATTLE_SLOT_KEY_LIMIT) {
        return &boostGaugeParty[0];
    }
    return &boostGaugeParty[1];
}

/* Returns the entry at 0x00ac2434 when flag is nonzero, else the entry at 0x00ac2430. */
struct BoostGauge *x2_boostGaugeSelect(int flag) {
    if (flag == 0) {
        return &boostGaugeParty[0];
    }
    return &boostGaugeParty[1];
}

/* Returns 1 when the stock slot at index 4 or index 5 of the actStockGet table is set, else 0. */
int x2_actStockHasBoost(void) {
    struct ActStock *stock;

    int hasBoost;

    stock = x2_actStockGet();
    if (stock->x2_boost[0] != 0) {
        hasBoost = 1;
    } else {
        stock = x2_actStockGet();
        if (stock->x2_boost[1] == 0) {
            return 0;
        }
        hasBoost = 1;
    }
    return hasBoost;
}

int x2_calcBoostChk(BattleUnit *obj, int id) {
    struct BoostGauge *gauge;
    int cannotAct;

    if (obj->stats->key >= 141) {
        return 0;
    }
    cannotAct = x2_calcBattleChk(obj) == 0;
    if (cannotAct) {
        return 0;
    }
    if ((obj->flags & 0x200) != 0 || x2_actStockGet()->x2_boost[id] != 0 || obj->stats->hp == 0 ||
        obj->stats->breakState == 3) {
        return 0;
    }
    gauge = x2_boostGaugeGet(obj);
    if (id == 1) {
        if (obj->stats->breakState == 2) {
            return 0;
        }
        if (x2_calcStatGet(obj, 2, 0x800) != 0) {
            return 0;
        }
        if (gauge->stock <= 0 && !(x2_cheat_max_boost() && x2_cheat_is_party_unit(obj))) {
            return 0;
        }
        if (obj->flags & UNIT_FLAG_STOCKED) {
            if (x2_calcSkillEquChk(obj, 44) == 0) {
                return 0;
            }
        }
    }
    return 1;
}

/*
 * Marks the unit with 0x200 and stores it in boost slot `slot` of the action stock;
 * slot 1 first spends a boost (calcBc with -1).
 */
void x2_calcBoost(BattleUnit *unit, int slot) {
    struct ActStock *stock;

    if (slot == 1 && !(x2_cheat_max_boost() && x2_cheat_is_party_unit(unit))) {
        x2_calcBc(unit, -1);
    }
    unit->flags |= 0x200;
    stock = x2_actStockGet();
    stock->x2_boost[slot] = unit;
}

/* Level-scaled chance roll for entry `index`: 0 when the entry has flag 4, else the roll of ov01RollPercent with the
 * owner's level, capped at 100. */
int x2_actLevelChanceRoll(BattleUnit *owner, int index) {
    struct TecRecord *techRecord;
    signed char chanceLevel;
    int rollPercent;

    techRecord = x2_tecRecordGet(index);
    if (techRecord->hitFlags & 4) {
        return 0;
    }
    rollPercent = PERCENT_MAX;
    chanceLevel = owner->stats->counterBoostChance;
    if (chanceLevel <= PERCENT_MAX) {
        rollPercent = chanceLevel;
    }
    return x2_ov01RollPercent(rollPercent) != 0;
}

struct EventSlot *x2_actStepCounterGet(void) {
    return &actStepCounter;
}

/* Sets the step counter to `step`; at step 3 it draws a hold of rnd() + 4 into +0x4, then draws a class 2, 4 or 10 by
 * rnd(100) into +0x8 and clears +0xC..+0x14. */
void x2_actStepCounterSet(int step) {
    struct EventSlot *counter;
    int roll;

    counter = x2_actStepCounterGet();
    counter->step = step;
    if (step == ACT_STEP_HOLD) {
        counter->hold = x2_rnd(3) + 4;
    }
    roll = x2_rnd(100);
    if (roll >= 96) {
        counter->skillPointMultiplier = 10;
    } else if (roll >= 61) {
        counter->skillPointMultiplier = 4;
    } else {
        counter->skillPointMultiplier = 2;
    }
    counter->cleared0C = 0;
    counter->bonusFlag = 0;
    counter->stepState = 0;
}

/* The current phase: the step, or the hold when the step is 3. */
int x2_actStepCounterValue(void) {
    struct EventSlot *counter;
    int step;

    counter = x2_actStepCounterGet();
    step = counter->step;
    if (step != ACT_STEP_HOLD) {
        return step;
    }
    return counter->hold;
}

/* Advances the step counter modulo 4 and sets it through actStepCounterSet. */
void x2_actStepCounterAdvance(void) {
    struct EventSlot *counter;
    int nextStep;

    counter = x2_actStepCounterGet();
    nextStep = counter->step + 1;
    counter->step = nextStep;
    if (nextStep >= ACT_STEP_COUNT) {
        counter->step = 0;
    }
    x2_actStepCounterSet(counter->step);
}

extern unsigned char x2_brokenEnemyBuf[];

void x2_sdvInitSpecialWork(void) {
    memset(&x2_brokenEnemyBuf, 0, 0x10);
}

/* Marks the enemy with key index (16..143) as broken: sets bit (index - 16) of the 16-byte table brokenEnemyBuf; other
 * indexes are ignored. */
void x2_brokenEnemyBitSet(int index) {
    int bit;

    bit = index - 16;
    if ((unsigned int)bit < 128U) {
        x2_brokenEnemyBuf[bit / 8] |= 1 << (bit % 8);
    }
}

/* Returns whether the enemy with key index is marked broken (bit (index - 16) of brokenEnemyBuf), or 0 outside 16..143.
 */
int x2_brokenEnemyBitGet(int index) {
    int bit;
    int byteIndex;

    bit = index - 16;
    if ((unsigned int)bit >= 128U) {
        return 0;
    }
    byteIndex = bit;
    if (bit < 0) {
        byteIndex = index - 9;
    }
    return ((unsigned int)x2_brokenEnemyBuf[byteIndex >> 3] >> (bit - (byteIndex >> 3) * 8)) & 1;
}

/* Marks entry `index` in the per-entry byte table actEntryFlags; the index is the key of tecRecordGet. */
void x2_actEntryFlagSet(int index) {
    actEntryFlags[index] = 1;
}

/* Reads the per-entry byte table actEntryFlags at `index`. */
signed char x2_actEntryFlagGet(int index) {
    return actEntryFlags[index];
}

/* Marks slot index - 0x37 (slots 0..2) of the table etherDisableFlags. */
void x2_calcEtherDisableSet(int index) {
    unsigned int slot;

    slot = index - 0x37;
    if (slot < 3U) {
        etherDisableFlags[slot] = 1;
    }
}

/* Reads slot index - 0x37 of etherDisableFlags; 0 outside slots 0..2. */
signed char x2_calcEtherDisableGet(int index) {
    unsigned int slot;

    slot = index - 0x37;
    if (!(slot < 3U)) {
        return 0;
    }
    return etherDisableFlags[slot];
}

void x2_actStockInit(void) {
    struct ActStock *stock;
    BattleUnit **slot;
    BattleUnit **end;
    int i;

    stock = x2_actStockGet();
    stock->max = 0;
    stock->pickCursor = 0;
    stock->lastPicked = 0;
    stock->pickSource = 1;
    slot = &stock->stock[ACT_STOCK_SLOTS - 1];
    for (i = 3; i >= 0; i--) {
        *slot = 0;
        slot--;
    }
    end = &stock->x2_boost[0];
    slot = &stock->x2_boost[1];
    i = slot - end;
    do {
        *slot = 0;
        slot--;
        i--;
    } while (i >= 0);
}

/* Returns the action-stock record. */
struct ActStock *x2_actStockGet(void) {
    return &actStock;
}

/* Half the side-2 units that pass the battle check (flag 4 skipped), rounded up, capped at 4: the action-stock limit.
 */
int x2_actStockMaxGet(void) {
    BattleUnit **units;
    BattleUnit *unit;
    int count;
    int eligible;
    int i;

    count = x2_unitTblGet(2, &units);
    eligible = 0;
    for (i = 0; i < count; i++) {
        unit = units[i];
        if (unit != 0 && (unit->flags & UNIT_FLAG_DOWN) == 0) {
            if (x2_calcBattleChk(unit) != 0) {
                eligible++;
            }
        }
    }
    if (eligible > 0) {
        if ((eligible * 5) % 10 >= 5) {
            eligible = eligible / 2 + 1;
        } else {
            eligible = eligible / 2;
        }
    }
    if (eligible >= 5) {
        return ACT_STOCK_SLOTS;
    }
    return eligible;
}

/* Nonzero when the stock is used up: pickCursor at or past max and both boost slots empty. */
int x2_actStockNeedsRefill(void) {
    struct ActStock *stock;
    BattleUnit **x2_boost;
    int max;
    int i;

    stock = x2_actStockGet();
    max = stock->max;
    if (stock->pickCursor < max) {
        return 0;
    }
    x2_boost = &stock->x2_boost[0];
    for (i = 0; i < ACT_STOCK_BOOST_SLOTS; i++) {
        if (*x2_boost != 0) {
            return 0;
        }
        x2_boost++;
    }
    return 1;
}

/* Refills the action stock: limit from actStockMaxGet, cursor and stock cleared, then the side-2 units that pass the
 * checks and lack flag 8 are stocked and flagged 8. */
void x2_actStockMake(void) {
    struct ActStock *stock;
    BattleUnit **units;
    BattleUnit *unit;
    BattleUnit **slot;
    int count;
    int stocked;
    int i;

    stock = x2_actStockGet();
    stocked = 0;
    stock->max = x2_actStockMaxGet();
    stock->pickCursor = 0;
    count = x2_unitTblGet(2, &units);
    slot = &stock->stock[ACT_STOCK_SLOTS - 1];
    for (i = 3; i >= 0; i--) {
        *slot = 0;
        slot--;
    }
    while (stocked < stock->max) {
        for (i = 0; i < count; i++) {
            if (units[i] != 0 && (units[i]->flags & UNIT_FLAG_DOWN) == 0) {
                if (x2_calcBattleChk(units[i]) != 0 && x2_calcWctDec(units[i]) == 0) {
                    unit = units[i];
                    if ((unit->flags & UNIT_FLAG_STOCKED) == 0) {
                        unit->flags |= UNIT_FLAG_STOCKED;
                        stock->stock[stocked] = unit;
                        stocked++;
                        if (stocked >= stock->max) {
                            break;
                        }
                    }
                }
            }
        }
    }
}

/* Hands out the next acting unit: refills when actStockNeedsRefill says so, takes boost1 and boost2 first, then the
 * stock in order, skips units with flag 4, keeps the pick in lastPicked. */
BattleUnit *x2_actStockPick(void) {
    struct ActStock *stock;
    BattleUnit *unit;
    BattleUnit **x2_boost;
    int i;
    int cursor;

    stock = x2_actStockGet();
    stock->pickSource = 1;
    do {
        if (x2_actStockNeedsRefill()) {
            x2_actStockMake();
            stock->pickSource = 0;
        }
        unit = 0;
        for (i = 0; i < ACT_STOCK_BOOST_SLOTS; i++) {
            x2_boost = &stock->x2_boost[i];
            if (*x2_boost != 0) {
                unit = *x2_boost;
                *x2_boost = 0;
                if (stock->pickCursor > 0) {
                    stock->stock[stock->pickCursor - 1] = 0;
                }
                stock->pickSource = 2;
                break;
            }
        }
        if (unit == 0) {
            cursor = stock->pickCursor;
            unit = stock->stock[cursor];
            if (cursor > 0) {
                stock->stock[cursor - 1] = 0;
            }
            stock->pickCursor = cursor + 1;
        }
        if (unit == 0 || (unit->flags & UNIT_FLAG_DOWN) != 0) {
            unit = 0;
        }
    } while (unit == 0);
    stock->lastPicked = unit;
    return unit;
}

/* Drops `unit` from the two boost slots or from the stock; *index receives its stock position, or -1. */
int x2_actStockRemove(BattleUnit *unit, int *stockIndex) {
    struct ActStock *stock;
    BattleUnit **x2_boost;
    int i;

    stock = x2_actStockGet();
    *stockIndex = -1;
    x2_boost = &stock->x2_boost[0];
    for (i = 0; i < ACT_STOCK_BOOST_SLOTS; i++) {
        if (x2_boost[i] == unit) {
            x2_boost[i] = 0;
            return 1;
        }
    }
    for (i = 0; i < stock->max; i++) {
        if (stock->stock[i] == unit) {
            *stockIndex = i;
            stock->stock[i] = 0;
            return 1;
        }
    }
    return 0;
}

/* Drops `unit` from the stock only; *index receives its stock position, or -1. */
int x2_actStockRemoveStock(BattleUnit *unit, int *stockIndex) {
    struct ActStock *stock;
    int i;

    stock = x2_actStockGet();
    *stockIndex = -1;
    for (i = 0; i < stock->max; i++) {
        if (stock->stock[i] == unit) {
            *stockIndex = i;
            stock->stock[i] = 0;
            return 1;
        }
    }
    return 0;
}

/* Clears the second boost slot (boost1); eventActStockBoostClear calls it. */
void x2_actStockClearBoost1(void) {
    x2_actStockGet()->x2_boost[1] = 0;
}

/* Names the overlay .data tables reach (the tables are not split per file yet). */
const char x2_kosmosRightArmPartName[] = "kosmos_udeR";
const char x2_jinScabbardHiltPartName[] = "jin_saya_tuka";

/* Initialized overlay data of this file (the mask and turn tables and the entry masks), in address order. */
int x2_battleMaskWordTable[12] = {1, 2, 3, 4, 5, 6, 7, 11, 12, 13, 0, 0};

unsigned char x2_calcStatDefTurnTable[64] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                          0x00, 0x00, 0x00, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05,
                                          0x05, 0x00, 0x00, 0x00, 0x05, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                          0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x03, 0x00, 0xFF, 0x00, 0x05, 0x05, 0x05, 0x05,
                                          0x05, 0x05, 0x05, 0x05, 0x05, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};

struct CalcTables x2_calcTables = {{0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05,
                                 0x05, 0x05, 0x05, 0x00, 0x00, 0x0F, 0x0A, 0x05, 0x05, 0x05, 0x0A,
                                 0x05, 0x05, 0x0F, 0x0A, 0x0A, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x19,
                                 0x14, 0x0F, 0x0F, 0x0F, 0x14, 0x0F, 0x0F, 0x19, 0x14, 0x14, 0x14},
                                {0x00140014, 0x00008000, 0x00004000, 0x00002000, 0x00001000, 0x00000800, 0x00000400,
                                 0x00000200, 0x00000000, 0x00000000, 0x00000000}};

/* The two pools of battle blocks, for the achievements (port/x2_achievements.c): the party's and the enemies'. */
void *x2_achBattlePool(int enemies) {
    return enemies ? (void *)battleEntryPoolB : (void *)battleEntryPoolA;
}
