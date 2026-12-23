#ifndef INCLUDE_OV01_CALC_H
#define INCLUDE_OV01_CALC_H

/* Functions of src/ov01/calc.c (the OV01 battle file) that other files call. */

#include "shared.h"
#include "ov01/unit_cmd.h"
#include "ov01/data_record_get.h"

int x2_battleUnitHasEffectCode(int key, int code);
/* Learn flags of a unit (LEARN ALL in the config debug menu, debug_entry.c). */
#define UNIT_LEARN_FLAG_COUNT 0x20

/* BattleUnit and StatBlock (its +0x144 block) are defined in unit_cmd.h. */

/*
 * The boost gauge of a side (boostGaugeParty[0] is the party gauge, boostGaugeParty[1] the rest gauge;
 * boostGaugeSelect picks one). stock is the number of banked boosts, capped by maxStock (counted up to 5 by
 * calcUseItem, through its unsigned view); progress counts toward the next stock and is held at 50
 * while the gauge is full.
 */
struct BoostGauge {
    union {
        signed char maxStock;
        unsigned char maxStockCount;
    }; /* +0x00 */
    signed char stock;          /* +0x01 */
    signed char progress;       /* +0x02 */
    unsigned char unmodeled_03; /* +0x03: pads the gauge to four bytes */
};

/* Slots of the action stock: four stocked units and two boost units. */
#define ACT_STOCK_SLOTS 4
#define ACT_STOCK_BOOST_SLOTS 2

/*
 * The action-stock record (the global actStock, X1 ActStock layout): stock[4] at +0x00,
 * boost[2] at +0x10 (calcBoost fills them), max at +0x18, pickCursor at +0x1C,
 * lastPicked at +0x20, pickSource at +0x24.
 */
struct ActStock {
    BattleUnit *stock[ACT_STOCK_SLOTS];
    BattleUnit *x2_boost[ACT_STOCK_BOOST_SLOTS];
    int max;
    int pickCursor;
    BattleUnit *lastPicked;
    int pickSource;
};

struct ActStock *x2_actStockGet(void);
int x2_battleEffectResolve(struct BattleUnit *command, int index, struct BattleUnit *entity);
int x2_calcStatusHitRoll(struct BattleUnit *source, struct BattleUnit *target, int actionIdx);
void x2_actEntryFlagSet(int index);
void x2_calcEtherDisableSet(int index);

/*
 * Hit record of one target: calcHitRate rolls for it and calcHitDmg fills it; the status
 * steps (calcCrit, calcHitStateStep, calcHitRowGate, calcFollowKind) read it.
 */
struct HitRecord {
    struct BattleUnit *target; /* +0x00 */
    int reaction;              /* +0x04: the UNIT_CMD_* the target answers with (unitJobTypeAtk) */
    int damage;                /* +0x08: calcDmg result (calcDmgItem for type 2) */
    int followResult;          /* +0x0c: calcFollowKind result, stored by calcDmg */
    /* +0x10: calcBackAttack's facing test for kind 1; 1 skips calcHitRate and adds 50 to calcCrit's chance */
    int backAttack;
    int stepState; /* +0x14: 1 to 3, written by calcHitRowGate and calcHitStateStep */
    union {
        /* calcHit result (calcHitItem for type 2): bit 8 set once taken, bit 9 blocks it */
        int word;
        unsigned char kind; /* its low byte: the hit kind calcStatAtk tests */
    } hitMode;              /* +0x18 */
    int inflictRow;         /* +0x1c: row calcStatAtk inflicts */
    int inflictMask;        /* +0x20: bits calcStatAtk inflicts */
    int cureRow;            /* +0x24: row calcStatClr clears */
    int cureMask;           /* +0x28: bits calcStatClr clears */
};

/*
 * Command record of one attack (16 bytes); tgtFindFirst reads its attacker and action. The cmd_exec.c command
 * handlers (cmdAttackQueueAndSpend builds it, cmdTechniqueAttackQueue, cmdItemAttackQueue, attackEffectsFinished) take
 * one too.
 */
struct AttackCommand {
    struct BattleUnit *attacker; /* +0x00 */
    int kind;                    /* +0x04: 4 selects the base chance 200 in calcStatInflictRate */
    int actionIdx;               /* +0x08: index tecRecordGet takes */
    int id;                      /* +0x0C: the lookup key (the third argument of calcUseItem) */
};

/* An attack command with the hit record of its current target, as calcUseEtherMenu and calcUseItem build
 * them on their frame. */
struct AttackHit {
    struct AttackCommand command; /* +0x00 */
    struct HitRecord hit;         /* +0x10 */
};
BattleUnit *x2_actStockPick(void);
int x2_calcBattleChk(BattleUnit *unit);

/*
 * Slot records: 0x40-byte records in slotRecordTable. Record k (k = slot index 0..15)
 * starts at 0x61C3C0 + k * 0x40, so slotRecordTable is record 1. slotRecordGet takes
 * the slot index from the owner's key (+0x62 of its block). The bit numbers passed in
 * are 1-based: code bits 1..59, flag bits 1..104, pair bits 1..16, mark bits 1..21.
 * The four test bodies read the bit arrays through their signed views.
 */
typedef struct SlotRecord SlotRecord;

struct SlotRecord {
    int expGain;              /* +0x00: experience gained, capped at 99999999 */
    int expCounter;           /* +0x04: the experience counter calcLvUp spends; it levels up at 0 */
    int skillPointsGain;      /* +0x08: skill points gained, capped at 99999 */
    int classPointsGain;      /* +0x0C: class points gained, capped at 99999 */
    unsigned short growth[8]; /* +0x10: growth values; dataPlUnitInit loads their start, unitGrowthStep steps them
                                 toward the GrowthRecord targets */
    union {
        unsigned char codeBits[8];
        signed char codeBitsSigned[8];
    }; /* +0x20 */
    unsigned char unmodeled_28[0x2C - 0x28];
    union {
        unsigned char flagBits[13];
        signed char flagBitsSigned[13];
    }; /* +0x2C */
    unsigned char unmodeled_39[0x3C - 0x39];
    union {
        unsigned char pairBits[2];
        signed char pairBitsSigned[2];
    }; /* +0x3C */
    union {
        unsigned char markBits[3];
        signed char markBitsSigned[3];
    }; /* +0x3E */
};

SlotRecord *x2_slotRecordByIndex(int index);
void x2_unitGrowthStep(int key);

/* Party slot and battle entry interface used by the menus and the debug config. */
StatBlock *x2_battleEntryFindByKey(int key);
StatBlock *x2_battleEntryAcquire(BattleUnit *unused, int key);
void x2_battleEntryActivate(BattleUnit *owner, int key);
int x2_battleSlotLinkedSlotSet(int index, int pairIndex, int pairedId);
void x2_battleSlotMarkSet(int key, int mark);
int x2_battleSlotMarkTest(int key, int mark);
void x2_battleSlotsRestoreAll(void);
int x2_calcAccEquipOrg(int index, int slot, int equipId);
int x2_calcSkillEquipOrg(int index, int slot, int effectCode);
int x2_actStockHasBoost(void);
void x2_calcDeadReset(void);
int x2_calcSkillEquChkAll(int effectCode);
StatBlock *x2_calcTotalParaMenu(int key);
int x2_calcTakeEpGetMenu(int key, int lookupKey);
int x2_calcUseEtherMenu(int attackerKey, int targetKey, int lookupKey);
void x2_calcTurnEnd(BattleUnit *obj);
void x2_dataEtherLearnClear(int key, int flag);
void x2_dataEtherLearnSet(int key, int flag);
int x2_dataSkillLearnGet(int key, int code);
int x2_dataSkillLearnSet(int key, int code);
void x2_partySnapshotBuild(void);
int x2_brokenEnemyBitGet(int index);
int x2_slotPairSet(int index);
int x2_unitIsInFacingArc(BattleUnit *origin, BattleUnit *target);

/* Turn, target search and combat helpers other battle files call. */
/* Sums calcSkillSub over the unit's equipment and effect codes (unit, flag mask, code mask). */
int x2_calcSkill(BattleUnit *unit, int flagMask, int codeMask);
int x2_calcSkillEquChk(BattleUnit *unit, int effectCode);
void x2_calcTurnStart(BattleUnit *obj);
void x2_calcComboReset(BattleUnit *owner);
signed char x2_unitRecordStateGet(BattleUnit *unit, int index);
int x2_unitSidesDiffer(BattleUnit *unitA, BattleUnit *unitB);
void x2_unitEntryTableClear(BattleUnit *owner);
int x2_unitStateAdvance(BattleUnit *owner);
int x2_unitEntriesAllMarked(BattleUnit *owner);
void x2_actStepCounterAdvance(void);
BattleUnit *x2_tgtFindFirst(struct AttackCommand *record, BattleUnit *value);
BattleUnit *x2_tgtFindNext(void);
int x2_effectPosIsFree(BattleUnit *unused_arg0, int index);
int x2_effectPosCountFree(BattleUnit *passthrough);
int x2_battleMaskWordsUnmatched(BattleUnit *entity, int *out);
int x2_calcCfEventKeyTest(BattleUnit *unit);
void x2_dataPlUnitInit(void);

/* Battle unit and action-stock prototypes. */
int x2_dataEtherLearnGet(int key, int flag);
struct StatBlock *x2_battleSlotGet(int index);
int x2_battleEffectApplies(struct BattleUnit *command, int index, struct BattleUnit *entity);
int x2_battleEntryRelease(struct BattleUnit *owner);
int x2_partyUnitHpLow(struct BattleUnit *owner);
int x2_calcTgtUnitTbl(struct BattleUnit *target, int flags, struct BattleUnit **found);
void x2_calcBc(struct BattleUnit *unit, int amount);
struct BoostGauge *x2_boostGaugeSelect(int flag);
int x2_calcStatBit2Idx(int statBit);
void x2_calcBoost(struct BattleUnit *unit, int slot);
int x2_calcBoostChk(struct BattleUnit *obj, int id);
int x2_calcEthEnableChk(struct BattleUnit *entity, int index);
/* Unit HP and status rows: calcHp returns 1 while HP stays above 0, calcStatGet the set bits of mask in
 * row, calcStatReset/calcStatProtectReset clear them (both return 1). */
int x2_calcHp(struct BattleUnit *unit, int delta);
/* EP moves by delta, clamped to [0, max]; returns 1. */
int x2_calcEp(struct BattleUnit *unit, int delta);
/* The status rows (the row argument of calcStatGet, calcStatReset, calcStatProtectReset and calcStatSet). */
#define STAT_ROW_1 1
#define STAT_ROW_2 2
#define STAT_ROW_3 3
int x2_calcStatGet(struct BattleUnit *owner, int row, int mask);
int x2_calcStatReset(struct BattleUnit *owner, int row, int mask);
int x2_calcStatProtectReset(struct BattleUnit *owner, int statIdx, int mask);
int x2_calcStatSet(struct BattleUnit *unit, int row, int statBit);
/* The hit of an attack on target: calcHpDmg with the hit mode and damage, calcUseItem for a lookup key. */
int x2_calcHpDmg(struct BattleUnit *attacker, struct BattleUnit *target, int hitMode, int damage);
int x2_calcUseItem(struct BattleUnit *source, struct BattleUnit *target, int lookupKey);
int x2_unitPercentAdd(struct BattleUnit *unit, int amount);
void x2_calcBp(struct BattleUnit *unit, int amount);
/* Clears every status row of the unit (active masks and turn counts). */
void x2_calcStatResetCha(struct BattleUnit *owner);
void x2_calcHitDmg(struct AttackCommand *action, struct HitRecord *hit);
int x2_calcTakeEpGet(struct BattleUnit *owner, int index);
int x2_slotCodeTest(struct BattleUnit *owner, int bit);
int x2_slotPairTest(int index);
int x2_calcItmEnableChk(struct BattleUnit *target, int id);
int x2_unitLevelAdd(struct BattleUnit *unit, int amount);
int x2_unitCurrentAdd(struct BattleUnit *unit, int amount);
int x2_boostGaugeAddStock(struct BoostGauge *gauge, int amount);
/* The record finders below write the indices they find to found and return their count. */
int x2_calcKeyBandRecords(struct BattleUnit *entity, int *found);
int x2_calcCurrentMeetsRecord(struct BattleUnit *entity, int index);
int x2_calcKeyPairRecords(struct BattleUnit *entity, int *found);
int x2_calcLevelsMeetRecord(struct BattleUnit *entity, int record_index);
int x2_calcPairedRecords(struct BattleUnit *unused, int code, int *found);
int x2_calcPairEntryUsable(struct BattleUnit *entity, int index);
int x2_slotFlagCollect(struct BattleUnit *subject, int *found);
int x2_tgtSideAccepts(struct BattleUnit *obj, int id);
int x2_actLevelChanceRoll(struct BattleUnit *owner, int index);
int x2_actStepCounterValue(void);
void x2_actStockClearBoost1(void);
/* Drops unit from the stock; *stockIndex receives its stock position, or -1. */
int x2_actStockRemoveStock(struct BattleUnit *unit, int *stockIndex);
/* Drops unit from the two boost slots or from the stock; *stockIndex receives its stock position, or -1. */
int x2_actStockRemove(struct BattleUnit *unit, int *stockIndex);
void x2_monsGainSet(struct BattleUnit *unit);
void x2_sdvInitSpecialWork(void);

/*
 * The 0x50-byte battle result block (battleResult): word totals at +0x00, +0x04 and +0x08; up to eight
 * (category, id) pairs of dropped items from +0x0C and +0x2C (dataBoxInc and dataBoxChk take them in
 * that order, battleResultBuildEntries of src/main/battle_result.c switches on the category); the pair count at +0x4C.
 */
struct BattleResult {
    int exp;              /* +0x00: experience summed by monsGainSet */
    int skillPointsTotal; /* +0x04: skill points summed, scaled by the phase-2 multiplier */
    int classPointsTotal; /* +0x08: class points summed by monsGainSet */
    int categories[8];    /* +0x0C: data box category of each pair */
    int ids[8];           /* +0x2C: data box id of each pair */
    int count;            /* +0x4C */
};

/*
 * One 28-byte row calcResult fills per party unit of keys below 16: the unit key, the three stat gains
 * calcResultSub adds to the slot record and the levels, hp cap and ep cap the experience granted.
 */
struct BattleResultRow {
    int key;             /* +0x00 */
    int expGain;         /* +0x04: experience */
    int skillPointsGain; /* +0x08: skill points */
    int classPointsGain; /* +0x0C: class points */
    int levelGain;       /* +0x10 */
    int maxHpGain;       /* +0x14 */
    int maxEpGain;       /* +0x18 */
};

/* Battle result block and party snapshot prototypes. */
struct BattleResult *x2_monsGainPtrGet(void);
int x2_calcResult(struct BattleResultRow *rows);
int x2_partySnapshotGet(BattleUnit ***snapshots);
void x2_battleWorkTablesReset(void);
int x2_calcTrg2PE(struct BattleUnit *entity, int flags);

/*
 * The Event Slot (actStepCounterGet): step runs 0..3; at step 3 `hold` is a random value of 4 or
 * more. actStepCounterSet draws the skill point multiplier and clears the words from +0xC.
 */
struct EventSlot {
    int step;                 /* +0x00 */
    int hold;                 /* +0x04 */
    int skillPointMultiplier; /* +0x08: 2, 4 or 10; monsGainSet's rate at phase 2 */
    union {
        int cleared0C;      /* +0x0C: cleared by actStepCounterSet */
        int levelGranted;   /* same word: set once calcDmg granted the attacker a level */
        int statPanelState; /* same word: menuUnitPanelOpen creates the stat panel while it is 1, then sets 2 */
    };
    int bonusFlag; /* +0x10: set by calcCrit's bonus roll */
    int stepState; /* +0x14: 1 to 3, set by calcHitStateStep and calcHitRowGate */
};

struct EventSlot *x2_actStepCounterGet(void);

#endif /* INCLUDE_OV01_CALC_H */
