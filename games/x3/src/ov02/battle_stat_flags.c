/*
 * Battle unit stat flags: the status bits of a unit in two rows (set, reset, turn countdown, end-of-turn
 * drains and the auto-revive of the defeated units). Battle overlay, original 0x00a93ea0..0x00a947e8.
 */
#include "common.h"
#include "ov02/unit_cmd.h"
#include "ov02/battle_stat_flags.h"
#include "ov02/battleMapRecord.h"
#include "ov02/calc_hit.h"
#include "ov02/unit_tbl.h"
#include "ov02/robo.h"
#include "ov02/boost_gauge.h"
#include "ov02/battle_action_state.h"
#include "ov02/battle_sef.h"
#include "ov02/battle_data_records.h"
#include "main/battle_shared.h"
#include "x3_cheats.h"

/* The stat codes start at STAT_CODE_BASE; statNumber is the index from it. */
#define STAT_CODE_BASE 0x7A

s32 x3_statCodeFromIndex(s32 statNumber) {
    return statNumber + STAT_CODE_BASE;
}

/* Index of the lowest set bit of mask; 0x20 when no bit is set. */
/* kept: the loop shape (flagMask copy, bitStep short, for(;;)) decides the emitted code; a plain for loop changes it.
 */
s32 x3_statFlagBitIndex(u32 mask) {
    u32 flagMask;
    s32 bitIndex;
    short bitStep;
    s32 bitMask;
    bitMask = 1;
    bitIndex = 0;
    bitStep = 1;
    if (!(mask & bitStep)) {
        for (;;) {
            bitIndex += bitStep;
            flagMask = mask;
            bitMask *= 2;
            if (bitIndex < 0x20) {
                if (!(flagMask & bitMask)) {
                    continue;
                }
            }
            break;
        }
    }
    return bitIndex;
}

/* Single bit mask of bitIndex. */
s32 x3_statFlagFromBitIndex(s32 bitIndex) {
    return 1 << bitIndex;
}

/* Value of the stat bit statMask in row (0 when row is 2 or more). */
int x3_calcStatGet(BattleUnit *battleUnit, int row, int statMask) {
    int bitIndex;

    if (row >= 2) {
        return 0;
    }
    bitIndex = x3_statFlagBitIndex(statMask);
    return battleUnit->stats->byBit[row][bitIndex];
}

/* Sets every bit of statMask in row (rows 0 and 1), through calcStatSetBit. */
void x3_calcStatSet(BattleUnit *battleUnit, s32 row, s32 statMask) {
    s32 bitMask;
    s32 bitIndex;

    if (row < 2) {
        bitMask = 1;
        for (bitIndex = 0; bitIndex < 0x20; bitIndex++) {
            if (statMask & bitMask) {
                x3_calcStatSetBit(battleUnit, row, statMask, bitIndex);
            }
            bitMask *= 2;
        }
    }
}

static int x3_cheat_is_party_stat_unit(const BattleUnit *battleUnit) {
    return battleUnit != 0 && battleUnit->stats != 0 && battleUnit->stats->lookupKey > 0 &&
           battleUnit->stats->lookupKey < BATTLE_UNIT_COUNT;
}

/* Stores the turns of bit bitIndex in row, unless a guard of the bit keeps the old value. */
void x3_calcStatSetBit(BattleUnit *battleUnit, s32 row, s32 statMask, s32 bitIndex) {
    s16 turns;

    if (row == 0 && x3_cheat_is_party_stat_unit(battleUnit)) {
        if (x3_cheat_no_damage() && (bitIndex == 12 || bitIndex == 14)) {
            return;
        }
        if (x3_cheat_no_break() && bitIndex == 0) {
            return;
        }
    }
    if (row == 0) {
        if (statMask == 0x2000) {
            if ((battleUnit->stats->motionFlags & 3) == 0) {
                return;
            }
        }
        if (statMask == 0x1000) {
            if (battleUnit->stats->byBit[0][bitIndex] > 0) {
                return;
            }
            if (x3_battleRollPercent(battleUnit->stats->gaugePercent) != 0) {
                return;
            }
        }
    }
    if (battleUnit->stats->modeNumber > 0 && battleUnit->stats->activeMode > 0) {
        return;
    }
    if (row == 0 && statMask == 0x4000) {
        if (battleUnit->stats->byBit[0][bitIndex] > 0) {
            return;
        }
    }
    turns = x3_battlePairEntryGet(row, bitIndex)->turns;
    battleUnit->stats->byBit[row][bitIndex] = turns;
}

/* Clears every bit of statMask in row, through calcStatClearBit. */
void x3_calcStatReset(BattleUnit *battleUnit, int row, int statMask) {
    int bitIndex;
    int bitMask;

    if (row < 2) {
        bitMask = 1;
        bitIndex = 0;
        do {
            if (statMask & bitMask) {
                x3_calcStatClearBit(battleUnit, row, statMask, bitIndex);
            }
            bitMask *= 2;
            bitIndex += 1;
        } while (bitIndex < 0x20);
    }
}

/* Clears the turns of bit bitIndex in row; statMaskUnused is the mask the caller passed and is not read. */
void x3_calcStatClearBit(BattleUnit *battleUnit, s32 row, s32 statMaskUnused, s32 bitIndex) {
    battleUnit->stats->byBit[row][bitIndex] = 0;
}

/* Mask of every bit that is set in row. */
s32 x3_calcStatRowMask(BattleUnit *battleUnit, s32 row) {
    s32 flagBit;
    s32 bitIndex;
    s32 mask;

    bitIndex = 0;
    mask = 0;
    do {
        flagBit = 1 << bitIndex;
        bitIndex += 1;
        if (x3_calcStatGet(battleUnit, row, flagBit) != 0) {
            mask = mask | flagBit;
        }
    } while (bitIndex < 0x20);
    return mask;
}

/* Counts every stat bit down by one turn; the break-amount reset of bit 1 of row 0 queues command 9. */
void x3_calcStatTurn(BattleUnit *battleUnit) {
    BattleStats *battleStats;
    s32 row;
    s32 bit;
    s32 turnsLeft;
    BattleUnitCommand turnCommand;

    battleStats = battleUnit->stats;
    for (row = 0; row < 2; row++) {
        for (bit = 0; bit < 0x20; bit++) {
            turnsLeft = battleStats->byBit[row][bit];
            if (turnsLeft > 0) {
                turnsLeft = turnsLeft - 1;
                if (turnsLeft <= 0) {
                    turnsLeft = 0;
                    if (row == 0 && bit == x3_statFlagBitIndex(1)) {
                        battleUnit->stats->breakAmount = 0;
                        turnCommand.command = 9;
                        x3_unitCommandQueuePush(battleUnit, &turnCommand);
                    }
                }
                battleStats->byBit[row][bit] = turnsLeft;
            }
        }
    }
    x3_unitUpdateStatSefs(battleUnit);
}

extern s32 x3_gRandomStatMasks[];

/* Queues command 0x18 while bit 0x1000 of row 0 is set, otherwise sets one random stat bit. */
void x3_unitRollRandomStat(BattleUnit *battleUnit) {
    BattleUnitCommand command;

    if (x3_calcStatGet(battleUnit, 0, 0x1000) == 1) {
        if (x3_cheat_no_damage() && x3_cheat_is_party_stat_unit(battleUnit)) {
            return;
        }
        command.command = 0x18;
        x3_unitCommandQueuePush(battleUnit, &command);
        battleUnit->targetingFlags |= BATTLE_UNIT_COMMAND_ACTIVE;
    } else {
        x3_calcStatSet(battleUnit, 0, x3_gRandomStatMasks[x3_rnd(5)]);
    }
}

/* While bit 0x4000 of row 0 is set, takes 40% of the maximum HP. No code calls it. */
void x3_battleUnitApplyFlagDamage(BattleUnit *battleUnit) {
    s32 damage;

    if (x3_calcStatGet(battleUnit, 0, 0x4000) == 1) {
        damage = battleUnit->stats->maxHp * 40; /* 40% of the maximum HP */
        x3_calcHp(battleUnit, -(damage / 100));
    }
}

/* End-of-turn HP, EP and break changes of the unit from its stat bits. */
void x3_unitTurnEndDrains(BattleUnit *battleUnit, CombatTarget *attackTarget) {
    s32 damage;
    s32 epDelta;
    s32 breakDelta;

    damage = 0;
    breakDelta = 0;
    epDelta = 0;
    if (x3_calcStatGet(battleUnit, 0, 0x8000) != 0 && attackTarget->unit != 0 && (u8)attackTarget->kindWord == 1) {
        if (battleUnit->stats->lastDamage > 0) {
            damage = battleUnit->stats->lastDamage;
        }
    }
    if (x3_calcStatGet(battleUnit, 0, 4) != 0) {
        damage += battleUnit->stats->maxHp / 5;
    }
    if (x3_calcStatGet(battleUnit, 1, 4) != 0) {
        damage -= battleUnit->stats->maxHp / 10;
    }
    if (x3_calcStatGet(battleUnit, 1, 8) != 0) {
        epDelta = -(battleUnit->stats->maxEp / 20);
    }
    if (x3_calcStatGet(battleUnit, 1, 0x10) != 0) {
        breakDelta = -(battleUnit->stats->maxBreak / 6);
    }
    if (x3_calcStatGet(battleUnit, 1, 0x100000) != 0) {
        battleUnit->stats->physAttack += 5;
    }
    if (x3_calcStatGet(battleUnit, 1, 0x200000) != 0) {
        battleUnit->stats->magAttack += 5;
    }
    if (x3_calcStatGet(battleUnit, 1, 0x400000) != 0) {
        battleUnit->stats->physDefence += 5;
    }
    if (x3_calcStatGet(battleUnit, 1, 0x800000) != 0) {
        battleUnit->stats->magDefence += 5;
    }
    if (damage > 0 && x3_cheat_no_damage() && battleUnit != 0 && battleUnit->stats != 0 &&
        battleUnit->stats->lookupKey > 0 && battleUnit->stats->lookupKey < BATTLE_UNIT_COUNT) {
        damage = 0;
    }
    if (damage != 0) {
        if (damage >= battleUnit->stats->hp) {
            damage = battleUnit->stats->hp - 1;
            if (damage < 0) {
                damage = 0;
            }
        }
        x3_calcHp(battleUnit, -damage);
        x3_unitShowTurnDamage(battleUnit, damage, 0);
        battleUnit->stats->mainEntryUnit = 0;
    }
    if (epDelta != 0) {
        x3_calcEp(battleUnit, -epDelta);
        x3_unitShowTurnDamage(battleUnit, epDelta, 1);
    }
    if (breakDelta != 0) {
        x3_calcBreak(battleUnit, breakDelta);
        x3_unitShowTurnDamage(battleUnit, breakDelta, 2);
    }
    if (x3_calcStatGet(battleUnit, 0, 0x1000) != 0) {
        x3_unitRollRandomStat(battleUnit);
    }
}

/* Auto-revive: every defeated (untargetable) unit with status 2 of row 1 comes back with its full maximum HP and every
 * one with status 1 with half of it; the status is cleared, the untargetable flag removed and the healing is shown. */
void x3_battleUnitsAutoRevive(void) {
    BattleUnit **battleUnitPtrs;
    BattleUnit *revivedUnit;
    int battleUnitTotal;
    int i;
    int negativeHeal;

    battleUnitTotal = x3_unitTblGet(2, &battleUnitPtrs);
    for (i = 0; i < battleUnitTotal; i++) {
        negativeHeal = 0;
        revivedUnit = battleUnitPtrs[i];
        if (revivedUnit == 0) {
            continue;
        }
        if (revivedUnit->targetingFlags & BATTLE_UNIT_UNTARGETABLE) {
            if (x3_calcStatGet(revivedUnit, 1, 2) != 0) {
                negativeHeal = -revivedUnit->stats->maxHp;
                x3_calcStatReset(revivedUnit, 1, 2);
            } else if (x3_calcStatGet(revivedUnit, 1, 1) != 0) {
                negativeHeal = revivedUnit->stats->maxHp / 2;
                negativeHeal = -negativeHeal;
                x3_calcStatReset(revivedUnit, 1, 1);
            }
        }
        if (negativeHeal != 0) {
            revivedUnit->targetingFlags =
                (revivedUnit->targetingFlags & ~BATTLE_UNIT_UNTARGETABLE) | BATTLE_UNIT_COMMAND_ACTIVE;
            x3_calcHp(revivedUnit, -negativeHeal);
            x3_unitShowTurnDamage(revivedUnit, negativeHeal, 3);
        }
    }
}

/* Random stat bit masks, picked by unitRollRandomStat. */
s32 x3_gRandomStatMasks[6] = {8, 16, 32, 64, 128, 256};
