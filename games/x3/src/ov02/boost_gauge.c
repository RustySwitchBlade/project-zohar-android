/*
 * Battle Boost gauges (side 0 and side 1), HP and EP clamping, and the quarter-HP check.
 */
#include "common.h"
#include "main/battle_shared.h"
#include "ov02/unit_tbl.h"
#include "ov02/item_pool_bonus.h"
#include "ov02/calc_hit.h"
#include "ov02/boost_gauge.h"
#include "ov02/robo.h"
#include "x3_battle_tools.h"
#include "x3_cheats.h"

/* Boost gauge limits: the stock a gauge starts with, the stock count at which it is clamped, and the progress per
 * stock. */
#define BOOST_STOCK_BASE 3
#define BOOST_STOCK_LIMIT 10
#define BOOST_PROGRESS_PER_STOCK 100
/* Divisor of the max HP that counts as "at a quarter of HP". */
#define QUARTER_HP_DIVISOR 4
/* Gauges kept in gBoostGaugeTable, one per side. */
#define BOOST_GAUGE_COUNT 2

extern s32 x3_gSavedBoostStock;
extern s32 x3_gSavedBoostProgress;

/* Clears both gauges, restores the saved stock and progress of gauge 0 and clears the battle record block. */
void x3_boostGaugeTableInit(void) {
    memset(x3_gBoostGaugeTable, 0, sizeof(x3_gBoostGaugeTable));
    x3_gBoostGaugeTable[0].maxStock = BOOST_STOCK_BASE;
    x3_gBoostGaugeTable[1].maxStock = BOOST_STOCK_BASE;
    x3_gBoostGaugeTable[0].stock = x3_gSavedBoostStock;
    x3_gBoostGaugeTable[0].progress = x3_gSavedBoostProgress;
    if (x3_cheat_max_boost()) {
        x3_gBoostGaugeTable[0].stock = x3_gBoostGaugeTable[0].maxStock;
        x3_gBoostGaugeTable[0].progress = 0;
    }
    x3_battleRecordBlockClear();
}

/* Saves the stock and progress of gauge 0 for the next table init. */
void x3_boostGaugeSave(void) {
    x3_gSavedBoostStock = x3_gBoostGaugeTable[0].stock;
    x3_gSavedBoostProgress = x3_gBoostGaugeTable[0].progress;
}

/* Units whose lookup key is below BATTLE_UNIT_COUNT use gauge 0, the others gauge 1. */
struct BoostGauge *x3_boostGaugeGet(BattleUnit *battleUnit) {
    if (battleUnit->stats->lookupKey < BATTLE_UNIT_COUNT) {
        return &x3_gBoostGaugeTable[0];
    }
    return &x3_gBoostGaugeTable[1];
}

void x3_boostGaugeAddProgress(struct BoostGauge *gauge, int amount);

struct BoostGauge *x3_boostGaugeAt(s32 gaugeIndex) {
    return &x3_gBoostGaugeTable[gaugeIndex];
}

/*
 * Recomputes the max stock of a side: the base plus the pool bonus of each of its units,
 * clamped to [0, BOOST_STOCK_LIMIT - 1]. A stock at or above the new max is set to the max.
 */
void x3_boostGaugeUpdateMax(s32 side) {
    BattleUnit **sideUnits;
    s32 stockBonus;
    s32 sideUnitCount;
    s32 i;

    if ((u32)side >= BOOST_GAUGE_COUNT) {
        return;
    }
    x3_gBoostGaugeTable[side].maxStock = BOOST_STOCK_BASE;
    sideUnitCount = x3_unitTblGet(side, &sideUnits);
    for (i = 0; i < sideUnitCount; i++) {
        /* kept: pool bonus id 0xF, its role is not proven */
        if (sideUnits[i] != 0 && x3_unitPoolBonusGet(sideUnits[i], 0xF, 1, &stockBonus) != 0) {
            x3_gBoostGaugeTable[side].maxStock += stockBonus;
            if (x3_gBoostGaugeTable[side].maxStock < 0) {
                x3_gBoostGaugeTable[side].maxStock = 0;
            } else if (x3_gBoostGaugeTable[side].maxStock >= BOOST_STOCK_LIMIT) {
                x3_gBoostGaugeTable[side].maxStock = BOOST_STOCK_LIMIT - 1;
            }
        }
    }
    if (x3_gBoostGaugeTable[side].stock >= x3_gBoostGaugeTable[side].maxStock) {
        x3_gBoostGaugeTable[side].stock = x3_gBoostGaugeTable[side].maxStock;
        x3_gBoostGaugeTable[side].progress = 0;
    }
    if (side == 0 && x3_cheat_max_boost()) {
        x3_gBoostGaugeTable[0].stock = x3_gBoostGaugeTable[0].maxStock;
        x3_gBoostGaugeTable[0].progress = 0;
    }
}

void x3_boostGaugeAddStockCurrent(BattleUnit *battleUnit, s32 amount) {
    struct BoostGauge *gauge;
    gauge = x3_boostGaugeGet(battleUnit);
    x3_boostGaugeAddStock(gauge, amount);
}

/*
 * Adds stock, clamped to [0, maxStock]. The progress is cleared unless the gauge is still
 * below its max after a gain, or still below 100 after a loss.
 */
void x3_boostGaugeAddStock(struct BoostGauge *gauge, int amount) {
    int newStock;
    int progressKept;

    if (amount < 0 && x3_cheat_max_boost() && gauge == &x3_gBoostGaugeTable[0]) {
        return;
    }
    newStock = gauge->stock + amount;

    if (newStock < 0) {
        newStock = 0;
    } else if (gauge->maxStock < newStock) {
        newStock = gauge->maxStock;
    }
    gauge->stock = newStock;
    if (amount > 0) {
        progressKept = gauge->stock < gauge->maxStock;
    } else {
        progressKept = gauge->progress < BOOST_PROGRESS_PER_STOCK;
    }
    if (!progressKept) {
        gauge->progress = 0;
    }
}

void x3_boostGaugeAddProgressCurrent(BattleUnit *battleUnit, s32 amount) {
    struct BoostGauge *gauge;
    gauge = x3_boostGaugeGet(battleUnit);
    x3_boostGaugeAddProgress(gauge, amount);
}

/*
 * Adds progress. Each full BOOST_PROGRESS_PER_STOCK gives one stock. The progress stays 0
 * while the gauge is at its max stock.
 */
void x3_boostGaugeAddProgress(struct BoostGauge *gauge, int amount) {
    int nextProgress;

    if (amount < 0 && x3_cheat_max_boost() && gauge == &x3_gBoostGaugeTable[0]) {
        return;
    }
    nextProgress = gauge->progress + amount;
    if (nextProgress < 0) {
        nextProgress = 0;
    } else if (nextProgress >= BOOST_PROGRESS_PER_STOCK) {
        x3_boostGaugeAddStock(gauge, 1);
        nextProgress -= BOOST_PROGRESS_PER_STOCK;
    }
    if (gauge->stock >= gauge->maxStock) {
        nextProgress = 0;
    }
    gauge->progress = nextProgress;
}

/* Adds to the HP of a battleUnit, clamped to [0, maxHp]. Returns nonzero when HP is left. */
s32 x3_calcHp(BattleUnit *battleUnit, s32 amount) {
    s32 newHp;

    if (amount < 0 && x3_cheat_no_damage() && battleUnit != 0 && battleUnit->stats != 0 &&
        battleUnit->stats->lookupKey > 0 && battleUnit->stats->lookupKey < BATTLE_UNIT_COUNT) {
        amount = 0;
    }
    newHp = battleUnit->stats->hp + amount;

    if (newHp < 0) {
        newHp = 0;
    } else if (battleUnit->stats->maxHp < newHp) {
        newHp = battleUnit->stats->maxHp;
    }
    /* PORT: the battle report counts the change and the tester's switches may hold it or take every point. */
    newHp = x3_battle_tools_hp(battleUnit, battleUnit->stats->hp, newHp);
    battleUnit->stats->hp = newHp;
    return newHp != 0;
}

/* Adds to the EP of a battleUnit, clamped to [0, maxEp]. */
void x3_calcEp(BattleUnit *battleUnit, s32 amount) {
    s32 newEp;

    if (amount < 0 && x3_cheat_infinite_ep() && battleUnit != 0 && battleUnit->stats != 0 &&
        battleUnit->stats->lookupKey > 0 && battleUnit->stats->lookupKey < BATTLE_UNIT_COUNT) {
        amount = 0;
    }
    newEp = battleUnit->stats->ep + amount;

    if (newEp < 0) {
        newEp = 0;
    } else if (battleUnit->stats->maxEp < newEp) {
        newEp = battleUnit->stats->maxEp;
    }
    battleUnit->stats->ep = newEp;
}

/* Returns 1 when a targetable battleUnit with HP left has at most a quarter of its max HP. */
s32 x3_unitIsAtQuarter(BattleUnit *battleUnit) {
    if (!(battleUnit->targetingFlags & BATTLE_UNIT_UNTARGETABLE) && battleUnit->stats->hp != 0 &&
        battleUnit->stats->maxHp / QUARTER_HP_DIVISOR >= battleUnit->stats->hp) {
        return 1;
    }
    return 0;
}

/* .bss: the two boost gauges (gauge 1 is the entry at 0x00ABCD14), then the 8 bytes after them. */
struct BoostGauge x3_gBoostGaugeTable[2];
u8 x3_gBoostGaugeTail[8];
