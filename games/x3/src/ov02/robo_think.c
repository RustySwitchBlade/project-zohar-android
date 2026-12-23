/*
 * Original TU 94: 0x00ab3200..0x00ab4ab8 (29 functions)
 */
#include "common.h"
#include "main/sb_vm.h"
#include "ov02/item_pool_bonus.h"
#include "ov02/robo_param.h"
#include "ov02/robo_res.h"
#include "ov02/robo_map.h"
#include "ov02/robo_motion.h"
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
#include "ov02/robo.h"
#include "ov02/battle_data_records.h"
#include "ov02/battle_inventory.h"
#include "ov02/battle_stat_flags.h"
#include "ov02/command_usable.h"
#include "main/assert_fail.h"
#include "ov02/kmisc.h"
#include "ov02/robo_battle.h"
#include "ov02/robo_cmd.h"
#include "main/find_native_method.h"
#include "ov02/battle_camera_shot.h"

typedef int s32;

typedef unsigned char u8;

typedef float f32;

typedef unsigned int u32;

typedef short s16;

/* The hp percent scale: hp * 100 / maxHp (the hit threshold uses 100 - percent as the rest). */
#define ROBO_HP_PERCENT_FULL 0x64

typedef struct RoboThinkTable {
    f32 keys[8];
    s32 targetModes[5]; /* the target modes of rolls 0 to 4; roll 9 is the last of targetModesTail: one table of ten, */
    s32 targetModesTail[5]; /* indexed by the rolls 0 to 9 (declared as two arrays, kept for the codegen) */
} RoboThinkTable;

typedef struct RoboThinkRow {
    s32 unk_00[3];
    RoboThinkTable thinkTable;
} RoboThinkRow;

extern SbNativeMethod x3_gRoboNativeMethods[];

const char x3_gRoboMethodNameDamageKind[16] = "damageKind";

const char x3_gRoboMethodNameSetAlpha[16] = "setAlpha";

const char x3_gRoboMethodNameIsManual[16] = "isManual";

const char x3_gRoboMethodNameSpecialFlag[16] = "specialFlag";

const char x3_gRoboMethodNameMapRotXY[16] = "mapRotXY";

const char x3_gRoboMethodNameHideCursor[16] = "hideCursor";

const char x3_gRoboMethodNameShowCursor[16] = "showCursor";

const char x3_gRoboMethodNameTutorial[16] = "tutorial";

const char x3_gRoboMethodNameMenuCtrl[16] = "menuCtrl";

const char x3_gRoboMethodNameCheckLeader[16] = "checkLeader";

const char x3_gRoboMethodNameMsgClose[16] = "msgClose";

const char x3_gRoboMethodNameMsgWait[8] = "msgWait";

const char x3_gRoboMethodNameMsgOpen[8] = "msgOpen";

const char x3_gRoboMethodNameDispSkillName[16] = "dispSkillName";

const char x3_gRoboMethodNameFlagOn[8] = "flagOn";

const char x3_gRoboMethodNameCheckSpecial[16] = "checkSpecial";

const char x3_gRoboMethodNameCheckAnima[16] = "checkAnima";

const char x3_gRoboMethodNameGetInstance[16] = "getInstance";

const char x3_gRoboMethodNameSearch[8] = "search";

const char x3_gRoboMethodNameSearchBIC[16] = "searchBIC";

const char x3_gRoboMethodNameKaoWait[8] = "kaoWait";

const char x3_gRoboMethodNameKaoOpen2[16] = "kaoOpen2";

const char x3_gRoboMethodNameKaoOpen[8] = "kaoOpen";

const char x3_gRoboMethodNameEventEnd[16] = "eventEnd";

const char x3_gRoboMethodNameEventStart[16] = "eventStart";

const char x3_gRoboMethodNameAddAnimaPoint[16] = "addAnimaPoint";

const char x3_gRoboMethodNameSetTargetBIC[16] = "setTargetBIC";

const char x3_gRoboMethodNameSetTarget[16] = "setTarget";

const char x3_gRoboMethodNameDispTecList[16] = "dispTecList";

const char x3_gRoboMethodNameTerminateCmd[16] = "terminateCmd";

const char x3_gRoboMethodNameAddCmd[8] = "addCmd";

/* The script native damageKind: returns the kind of the current E.S. attack (roboAttackSeqKindGet). */
int x3_roboScriptNativeDamageKind(SbThread *thread, int *status) {
    return x3_roboAttackSeqKindGet();
}

/* Registers the robo native owner. */
void x3_sbRegisterNativeOwner(void) {
    x3_sbNativeOwnerAdd("robo", x3_gRoboNativeMethods);
}

const char x3_gRoboConsoleColorOn[16] = "\x1b"
                                     "[1;37m\x1b"
                                     "[42m";

const char x3_gRoboLineFormat[8] = "%s\n";

const char x3_gRoboConsoleColorOff[16] = "\x1b"
                                      "[40m\x1b"
                                      "[m";

const s32 x3_gRoboStateClassA[10] = {0, 0, 0, 0, 0, 0, 0, 2, 2, 2};

const s32 x3_gRoboStateClassB[10] = {0, 0, 2, 2, 2, 1, 1, 2, 2, 2};

const RoboThinkRow x3_gRoboThinkWeightRows[4] = {
    {{1, 1, 20}, {{0.0f, 0.0f, 30.0f, 20.0f, 60.0f, 60.0f, 100.0f, 100.0f}, {3, 3, 3, 3, 3}, {1, 1, 4, 2, 2}}},
    {{1, 0, 0}, {{0.0f, 0.0f, 30.0f, 0.0f, 60.0f, 40.0f, 100.0f, 80.0f}, {3, 3, 3, 3, 3}, {3, 3, 3, 2, 2}}},
    {{0, 1, 60}, {{0.0f, 0.0f, 30.0f, 30.0f, 60.0f, 75.0f, 100.0f, 100.0f}, {3, 3, 3, 3, 4}, {4, 4, 2, 2, 2}}},
    {{1, 1, 0}, {{0.0f, 0.0f, 30.0f, 20.0f, 60.0f, 75.0f, 100.0f, 100.0f}, {2, 2, 2, 2, 2}, {2, 2, 2, 2, 2}}},
};

const s32 x3_gRoboStatIds[6] = {8, 16, 32, 64, 128, 256};

const s32 x3_gRoboOwnedStatIdsC[4] = {21, 22, 23, 24};

const s32 x3_gRoboOwnedStatIdsD[4] = {22, 24, 21, 23};

const s32 x3_gRoboOwnedStatIdsA[2] = {23, 24};

const s32 x3_gRoboOwnedStatIdsB[2] = {24, 23};

const s32 x3_gRoboOwnedStatIdsE[2] = {25, 0};

const char x3_gRoboDebugVarNameRobo[8] = "pRobo";

const char x3_gRoboThinkSourceFile[24] = "robo_think.euc.c";

const char x3_gRoboDebugVarNameThinkData[16] = "pThinkData";

/* JP: pThinkData取得に失敗 %s
 * EN: Failed to get pThinkData %s */
const char x3_gRoboDebugFailThinkData[24] = "pThinkData\xbc"
                                         "\xe8"
                                         "\xc6"
                                         "\xc0"
                                         "\xa4"
                                         "\xcb"
                                         "\xbc"
                                         "\xba"
                                         "\xc7"
                                         "\xd4"
                                         " %s";

const char x3_gRoboThinkDataFormat[16] = "thinkData:0x%X";

const char x3_gRoboAssertCmdNotEmpty[24] = "!RoboCmdIsEmpty(pRobo)";

/* JP: BIC:%s 何も出来ないのはおかしいぞ
 * EN: BIC:%s Nothing can be done here, that is odd */
const char x3_gRoboBicNoActionMessage[40] = "BIC:%s \xb2"
                                         "\xbf"
                                         "\xa4"
                                         "\xe2"
                                         "\xbd"
                                         "\xd0"
                                         "\xcd"
                                         "\xe8"
                                         "\xa4"
                                         "\xca"
                                         "\xa4"
                                         "\xa4"
                                         "\xa4"
                                         "\xce"
                                         "\xa4"
                                         "\xcf"
                                         "\xa4"
                                         "\xaa"
                                         "\xa4"
                                         "\xab"
                                         "\xa4"
                                         "\xb7"
                                         "\xa4"
                                         "\xa4"
                                         "\xa4"
                                         "\xbe"
                                         "";

const char x3_gRoboAssertListCount[24] = "nCount < nListSize";

/* JP: アニマを使うまでもない target:%d my:%d diff:%d
 * EN: Not worth using anima: target:%d my:%d diff:%d */
const char x3_gRoboAnimaSkipMessage[48] = "\xa5"
                                       "\xa2"
                                       "\xa5"
                                       "\xcb"
                                       "\xa5"
                                       "\xde"
                                       "\xa4"
                                       "\xf2"
                                       "\xbb"
                                       "\xc8"
                                       "\xa4"
                                       "\xa6"
                                       "\xa4"
                                       "\xde"
                                       "\xa4"
                                       "\xc7"
                                       "\xa4"
                                       "\xe2"
                                       "\xa4"
                                       "\xca"
                                       "\xa4"
                                       "\xa4"
                                       " target:%d my:%d diff:%d";

const char x3_gRoboCmdDebugFormat[32] = "cmd:%d %s cost:%d/%d rnd:%d";

const s32 x3_gRoboAttackPercentTable[12] = {50, 80, 100, 80, 100, 0, 60, 95, 100, 85, 100, 0};

const char x3_gRoboAssertAttackPerCount[32] = "nFlag < NUM_OF(s_aAttackPer)";

const char x3_gRoboTargetDebugFormat[24] = "%s t[%d] %d,%d,%d";

#include "main/ee_stdarg.h"


/* Debug log with a source position (file, line, format, ...): formats the message and prints it between the
 * colour-on and colour-off escapes. The source position is not printed. */
void x3_roboDebugLog(const char *file, s32 line, const char *format, ...) {
    va_list formatArgs;
    char formattedText[0x100];

    va_start(formatArgs, format);
    vsprintf(formattedText, format, formatArgs);
    printf(x3_gRoboConsoleColorOn);
    printf(x3_gRoboLineFormat, formattedText);
    va_end(formatArgs);
    printf(x3_gRoboConsoleColorOff);
}

unsigned short x3_xglSRand(void);

/* Think step of one actor: rolls 0 to 9 and picks a state id, from the class A/B tables when the actor is an enemy (the
 * entry of battleEnemyFlagsGet decides the action mode), else from its weight row, then starts the status and mode
 * actions. */
void x3_roboThinkActor(BattleActor *roboActor) {
    unsigned short roll;
    s16 *shortEntry;
    s16 thinkDataValue;
    s32 actionMode;
    const RoboThinkRow *row;
    const RoboThinkTable *weightTable;
    s32 stateId;

    roll = x3_xglSRand() % 10U;
    if (roboActor == 0) {
        x3_assertFailed(x3_gRoboDebugVarNameRobo, x3_gRoboThinkSourceFile, 201);
    }
    if (x3_roboCurrentIsEnemy(roboActor) != 0) {
        shortEntry = x3_battleEnemyFlagsGet(roboActor->battleKey);
        if (shortEntry == 0) {
            x3_assertFailedWithFormat(x3_gRoboDebugVarNameThinkData, x3_gRoboThinkSourceFile, 211, x3_gRoboDebugFailThinkData,
                                   roboActor->name);
        }
        thinkDataValue = *shortEntry;
        x3_roboDebugLog(x3_gRoboThinkSourceFile, 214, x3_gRoboThinkDataFormat, thinkDataValue);
        actionMode = ((thinkDataValue & 0xf) == 1);
        if ((thinkDataValue & 0xf0) == 0) {
            stateId = x3_gRoboStateClassA[roll];
        } else {
            stateId = x3_gRoboStateClassB[roll];
        }
        x3_roboSelectTargetByMode(roboActor, stateId);
        x3_roboThinkAnimaOrSpecial(roboActor, 50);
        x3_roboStartModeAction(roboActor, actionMode);
    } else {
        row = &x3_gRoboThinkWeightRows[ROBO_ACTOR_STATS(roboActor)->unk_8E];
        weightTable = &row->thinkTable;
        x3_roboSelectTargetByMode(roboActor, weightTable->targetModes[roll]);
        x3_roboThinkPartyHeal(roboActor, (const ScalarKey *)weightTable->keys, 4);
        x3_roboThinkHealMostEndangered(roboActor, row->unk_00[1], (const ScalarKey *)weightTable->keys, 4);
        x3_roboThinkCureStatus(roboActor, row->unk_00[2]);
        x3_roboThinkAnimaOrSpecial(roboActor, x3_roboLevelDeltaChance(roboActor));
        x3_roboStartModeAction(roboActor, 2);
    }
    if (x3_queueIsEmpty(roboActor) != 0) {
        x3_assertFailedWithFormat(x3_gRoboAssertCmdNotEmpty, x3_gRoboThinkSourceFile, 261, x3_gRoboBicNoActionMessage,
                               roboActor->name);
    }
}

/* Does nothing: the body of an empty native (it is never listed in the native table). */
void x3_roboNoOp(BattleActor *actor) {}

/* Collects the slots of roboGetSideRange's side range whose unit has a battle handle into targets, up to capacity;
 * an overflow reports the assertion "nCount < nListSize" at line 299 and still stores the slot. Returns the count. */

s32 x3_roboCollectSideTargets(BattleActor *roboActor, s32 sameSide, s32 *targets, s32 capacity) {
    s32 sideFirstSlot;
    s32 sideEndSlot;
    s32 battleSlot;
    s32 count;
    BattleActor *actor;

    count = 0;
    x3_roboGetSideRange(roboActor, sameSide, &sideFirstSlot, &sideEndSlot);
    for (battleSlot = sideFirstSlot; battleSlot < sideEndSlot; battleSlot++) {
        actor = x3_roboBattleUnitGet(battleSlot, x3_gRoboThinkSourceFile, 298);
        if (x3_battleActorHasUnitHandle(actor) != 0) {
            if (count >= capacity) {
                x3_assertFailed(x3_gRoboAssertListCount, x3_gRoboThinkSourceFile, 299);
            }
            targets[count] = battleSlot;
            count++;
        }
    }
    return count;
}


/* Collects the target slots of the own side of the actor (no command is started). */
s32 x3_roboCollectOwnSide(BattleActor *roboActor, s32 *targets, s32 capacity) {
    return x3_roboCollectSideTargets(roboActor, 1, targets, capacity);
}

/* Collects the target slots of the opposing side of the actor (no command is started). */
s32 x3_roboCollectOtherSide(BattleActor *roboActor, s32 *targets, s32 capacity) {
    return x3_roboCollectSideTargets(roboActor, 0, targets, capacity);
}

typedef struct RoboWeaponEntry {
    s32 statId;
    CombatCommand *command;
    const char *name;
} RoboWeaponEntry;

/* Collects the affordable weapon commands of the unit into entries, up to capacity (an overflow asserts); each entry
 * holds the stat id, the command name and the command. Returns the count. */
s32 x3_roboCollectAffordableWeapons(BattleActor *roboActor, RoboWeaponEntry *weaponEntries, s32 capacity) {
    RoboCommandInfo commandInfo;
    RoboWeaponEntry *weaponEntry;
    s32 count;
    s32 statId;

    count = 0;
    weaponEntry = weaponEntries;
    for (statId = ROBO_COMMAND_WEAPON_FIRST; statId < ROBO_COMMAND_WEAPON_FIRST + ROBO_COMMAND_WEAPON_COUNT; statId++) {
        x3_queueGetCommandInfo(roboActor, statId, &commandInfo);
        if (commandInfo.affordable == 0) {
            continue;
        }
        if (count >= capacity) {
            x3_assertFailed(x3_gRoboAssertListCount, x3_gRoboThinkSourceFile, 332);
        }
        weaponEntry->statId = statId;
        weaponEntry->name = commandInfo.name;
        count++;
        weaponEntry->command = x3_roboTechGet(x3_queueGetTechNumber(roboActor, statId));
        weaponEntry++;
    }
    return count;
}

/* The hp of the left unit minus the hp of the right unit (a side without stats counts as 0 hp). */
s32 x3_roboPairStatDelta(const void *leftSlot, const void *rightSlot) {
    const s32 *leftId = leftSlot;
    const s32 *rightId = rightSlot;
    BattleActor *leftUnit;
    BattleActor *rightUnit;
    BattleUnitSide *rightSide;
    BattleUnitSide *leftSide;
    BattleStats *leftStats;
    BattleStats *rightStats;

    leftUnit = x3_roboBattleUnitGet(*leftId, x3_gRoboThinkSourceFile, 0x15B);
    rightUnit = x3_roboBattleUnitGet(*rightId, x3_gRoboThinkSourceFile, 0x15C);
    rightStats = 0;
    leftSide = leftUnit->battleUnit;
    leftStats = 0;
    if (leftSide != 0) {
        leftStats = leftSide->stats;
    }
    rightSide = rightUnit->battleUnit;
    if (rightSide != 0) {
        rightStats = rightSide->stats;
    }
    return leftStats->hp - rightStats->hp;
}

/* Chance percent of the action roll: 50 for an enemy actor, 0 when the target is at a lower level (a debug line reports
 * the level gap), else 20 (gap below 5), 30 (gap 5 to 9) or 40 (gap 10 or more). */
s32 x3_roboLevelDeltaChance(BattleActor *roboActor) {
    BattleActor *targetActor;
    s32 levelDelta;
    s32 chancePercent;

    if (x3_roboCurrentIsEnemy(roboActor) != 0) {
        return 50;
    }
    targetActor = x3_roboBattleUnitGet(roboActor->targetSlot, x3_gRoboThinkSourceFile, 361);
    levelDelta = ROBO_ACTOR_STATS(targetActor)->expLevel - ROBO_ACTOR_STATS(roboActor)->expLevel;
    if (levelDelta < 0) {
        x3_roboDebugLog(x3_gRoboThinkSourceFile, 365, x3_gRoboAnimaSkipMessage, ROBO_ACTOR_STATS(targetActor)->expLevel,
                     ROBO_ACTOR_STATS(roboActor)->expLevel, levelDelta);
    }
    if (levelDelta < 0) {
        return 0;
    }
    chancePercent = 30;
    if (levelDelta < 5) {
        return 20;
    }
    if (levelDelta >= 10) {
        chancePercent = 40;
    }
    return chancePercent;
}

/* The combat command of statId when the unit can use that stat and the item count is positive, else 0. */
CombatCommand *x3_roboUnitOwnedStat(BattleActor *roboActor, s32 statId) {
    s32 isUsable;
    CombatCommand *ownedStat;

    isUsable = x3_unitItemUsable(roboActor->battleUnit, statId);
    ownedStat = x3_battleItemRecordGet(statId);
    if ((isUsable != 0) && (x3_battleItemCountGet(statId) > 0)) {
        return ownedStat;
    }
    return 0;
}

/* The OR of the stat ids (gRoboStatIds, six of them) that the unit's calcStatGet reports as set. */
s32 x3_roboUnitOwnedStatMask(BattleActor *roboActor) {
    s32 statIdIndex;
    s32 ownedStatMask;
    const s32 *statIdCursor;

    statIdCursor = x3_gRoboStatIds;
    ownedStatMask = 0;
    for (statIdIndex = 0; statIdIndex < 6; statIdIndex++) {
        if (x3_calcStatGet(roboActor->battleUnit, 0, *statIdCursor) != 0) {
            ownedStatMask |= *statIdCursor;
        }
        statIdCursor += 1;
    }
    return ownedStatMask;
}

/* The first stat id from 1 to 64 whose owned command has its actionKind sharing a bit with actionMask; with
 * requireFlag set the command's flags must also have bit 0x8. Returns that id, or 0 when none matches. */
s32 x3_roboFindOwnedStatId(BattleActor *roboActor, s32 actionMask, s32 requireFlag) {
    s32 statId;
    s32 foundStatId;
    CombatCommand *ownedStat;

    foundStatId = 0;
    for (statId = 1; statId < 65; statId++) {
        ownedStat = x3_roboUnitOwnedStat(roboActor, statId);
        if (ownedStat == 0) {
            continue;
        }
        if ((ownedStat->actionKind & actionMask) == 0) {
            continue;
        }
        if ((requireFlag == 0) || ((ownedStat->flags & 0x8) != 0)) {
            foundStatId = statId;
            break;
        }
    }
    return foundStatId;
}


/* Starts the action for actorId: modes 0 and 1 through roboQueueWeaponCommands, any other mode through
 * roboQueueAttackRoll. */
void x3_roboStartModeAction(BattleActor *roboActor, s32 actionMode) {
    if (actionMode == 0) {
        x3_roboQueueWeaponCommands(roboActor, actionMode);
        return;
    }
    if (actionMode == 1) {
        x3_roboQueueWeaponCommands(roboActor, actionMode);
        return;
    }
    x3_roboQueueAttackRoll(roboActor);
}

void x3_roboQueueWeaponCommands(BattleActor *roboActor, s32 actionMode) {
    RoboCommandInfo commandInfo;
    s32 affordable[ROBO_COMMAND_WEAPON_COUNT];
    s32 affordableCount;
    s32 i;
    s32 statId;
    s32 pickIndex;
    s32 pickWeight;

    if (x3_queueIsEmpty(roboActor) != 0) {
        for (;;) {
            affordableCount = 0;
            for (i = 0; i < 3; i++) {
                statId = ROBO_COMMAND_WEAPON_FIRST + i;
                x3_queueGetCommandInfo(roboActor, statId, &commandInfo);
                if (commandInfo.affordable != 0) {
                    affordable[affordableCount] = statId;
                    affordableCount++;
                }
            }
            if (affordableCount == 0) {
                break;
            }
            for (i = 0; i < affordableCount; i++) {
                pickWeight = (i == affordableCount - 1) ? 100 : (5 - i) * 10;
                if ((s32)(x3_xglSRand() % 100U) < pickWeight) {
                    pickIndex = (actionMode == 0) ? i : affordableCount - 1 - i;
                    x3_queueGetCommandInfo(roboActor, affordable[pickIndex], &commandInfo);
                    x3_roboDebugLog(x3_gRoboThinkSourceFile, 473, x3_gRoboCmdDebugFormat, pickIndex, commandInfo.name,
                                 commandInfo.cost, ROBO_ACTOR_STATS(roboActor)->maxEp, pickWeight);
                    x3_queuePush(roboActor, affordable[pickIndex]);
                    break;
                }
            }
        }
        x3_queueAssertNotEmptyAndFlag(roboActor);
    }
}

/* Fills the queue with random affordable weapon commands while the queue is empty and some weapon is affordable,
 * then asserts the queue is not empty. */
void x3_roboQueueRandomWeapon(BattleActor *roboActor) {
    RoboCommandInfo commandInfo;
    s32 affordable[ROBO_COMMAND_WEAPON_COUNT];
    s32 affordableCount;
    s32 i;
    s32 statId;

    if (x3_queueIsEmpty(roboActor) != 0) {
        for (;;) {
            affordableCount = 0;
            for (i = 0; i < 3; i++) {
                statId = ROBO_COMMAND_WEAPON_FIRST + i;
                x3_queueGetCommandInfo(roboActor, statId, &commandInfo);
                if (commandInfo.affordable != 0) {
                    affordable[affordableCount] = statId;
                    affordableCount++;
                }
            }
            if (affordableCount == 0) {
                break;
            }
            x3_queuePush(roboActor, affordable[(s32)x3_xglSRand() % affordableCount]);
        }
        x3_queueAssertNotEmptyAndFlag(roboActor);
    }
}

/* Queues attack commands for an empty queue: each round rolls against the attack percent row of the unit (mode from
 * unk_8E and the tech flag). An affordable pick is queued and the round repeats; an unaffordable pick falls back to a
 * random affordable weapon, and the loop ends when none is affordable. */
void x3_roboQueueAttackRoll(BattleActor *roboActor) {
    RoboCommandInfo commandInfo;
    s32 affordable[ROBO_COMMAND_WEAPON_COUNT];
    s32 percentMode;
    const s32 *percentRow;
    s32 affordableCount;
    s32 i;
    s32 selectedIndex;
    const s32 *rowEntry;
    s32 statId;
    unsigned short roll;

    if (x3_queueIsEmpty(roboActor) != 0) {
        x3_queueGetCommandInfo(roboActor, ROBO_COMMAND_WEAPON_FIRST + 1, &commandInfo);
        if (ROBO_ACTOR_STATS(roboActor)->unk_8E != 1) {
            percentMode = 0;
        } else {
            percentMode = 2;
        }
        if (commandInfo.hasTech == 0) {
            percentMode |= 1;
        }
        if ((unsigned int)percentMode >= 4) {
            x3_assertFailed(x3_gRoboAssertAttackPerCount, x3_gRoboThinkSourceFile, 537);
        }
        percentRow = &x3_gRoboAttackPercentTable[percentMode * 3];
        x3_debugLogSourcePosition(x3_gRoboThinkSourceFile, 540, x3_gRoboTargetDebugFormat, roboActor->name, percentMode,
                               percentRow[0], percentRow[1], percentRow[2]);
        for (;;) {
            roll = x3_xglSRand() % 100U;
            selectedIndex = 0;
            affordableCount = 0;
            for (i = 0; i < 3; i++) {
                rowEntry = &percentRow[i];
                if (roll < *rowEntry) {
                    selectedIndex = i;
                    break;
                }
            }
            statId = ROBO_COMMAND_WEAPON_FIRST + selectedIndex;
            x3_queueGetCommandInfo(roboActor, statId, &commandInfo);
            if (commandInfo.affordable != 0) {
                x3_queuePush(roboActor, statId);
                continue;
            }
            for (i = 0; i < 3; i++) {
                x3_queueGetCommandInfo(roboActor, ROBO_COMMAND_WEAPON_FIRST + i, &commandInfo);
                if (commandInfo.affordable != 0) {
                    affordable[affordableCount] = ROBO_COMMAND_WEAPON_FIRST + i;
                    affordableCount++;
                }
            }
            if (affordableCount == 0) {
                break;
            }
            x3_queuePush(roboActor, affordable[(s32)x3_xglSRand() % affordableCount]);
        }
        x3_queueAssertNotEmptyAndFlag(roboActor);
    }
}

/* Interpolates the danger threshold for the unit's hp percent (hp * 100 / maxHp) and writes the threshold
 * and the percent through the out parameters; a failed interpolation reports a message instead. */
void x3_roboUnitDangerPercent(BattleActor *roboActor, const ScalarKey *keys, s32 keyCount, s32 *thresholdOut,
                           s32 *percentOut) {
    f32 hitThreshold;
    BattleStats *ownerStats;
    BattleStats *ownerBase;
    s32 percent;
    s32 divisor;
    s32 scaledTotal;
    s32 hitThresholdInt;
    BattleUnitSide *owner;

    ownerStats = 0;
    owner = roboActor->battleUnit;
    if (owner != 0) {
        ownerStats = owner->stats;
    }
    ownerBase = 0;
    scaledTotal = ownerStats->hp * ROBO_HP_PERCENT_FULL;
    if (owner != 0) {
        ownerBase = owner->stats;
    }
    divisor = ownerBase->maxHp;
    percent = scaledTotal / divisor;
    if (x3_scalarKeysInterpolate(keys, keyCount, &hitThreshold, (ROBO_HP_PERCENT_FULL - percent)) == 0) {
        /* JP: 危険度判定に失敗！！ %s
         * EN: Danger level judgment failed!! %s */
        x3_debugLogSourcePosition(x3_gRoboThinkSourceFile, 0x253,
                               "\264\355\270\261\305\331\310\275\304\352\244\313\274\272\307\324\241\252\241\252 %s",
                               roboActor->name);
        return;
    }
    hitThresholdInt = (s32)hitThreshold;
    *thresholdOut = hitThresholdInt;
    *percentOut = percent;
}

/* Calculates the hit threshold of every unit of the list (the own-side slot list of roboCollectOwnSide, 13 entries)
 * that reaches the threshold floor, and writes the averages through the out parameters. Returns the number of units
 * that counted. */
s32 x3_roboAverageHitThreshold(BattleActor *roboActor, const ScalarKey *keys, s32 keyCount, s32 *thresholdOut,
                            s32 *percentOut) {
    s32 commandList[16];
    s32 commandCount;
    s32 listPosition;
    s32 matchCount;
    s32 hitThreshold;
    s32 hitPercent;
    BattleActor *unit;

    commandCount = x3_roboCollectOwnSide(roboActor, commandList, 13);
    *thresholdOut = 0;
    *percentOut = 0;
    matchCount = 0;
    for (listPosition = 0; listPosition < commandCount; listPosition++) {
        unit = x3_roboBattleUnitGet(commandList[listPosition], x3_gRoboThinkSourceFile, 614);
        x3_roboUnitDangerPercent(unit, keys, keyCount, &hitThreshold, &hitPercent);
        if (hitThreshold >= 31) {
            *thresholdOut += hitThreshold;
            matchCount++;
            *percentOut += hitPercent;
        }
    }
    if (matchCount != 0) {
        *thresholdOut = *thresholdOut / matchCount;
        *percentOut = *percentOut / matchCount;
    }
    return matchCount;
}

/* Walks the stat id list and applies the first stat the unit owns to the target: queues the pair and
 * restarts the queue with command value 0x12 (the original's id). */
void x3_roboUnitApplyFirstOwned(BattleActor *roboActor, BattleActor *targetActor, const s32 *statIdList, s32 statIdCount) {
    const s32 *statIdCursor;
    s32 statIdIndex;
    s32 hasMore;
    s32 statId;
    s32 battleSlot;

    statIdCursor = statIdList;
    statIdIndex = 0;
    for (;;) {
        hasMore = statIdIndex < statIdCount;
        statIdIndex += 1;
        if (hasMore == 0) {
            break;
        }
        statId = *statIdCursor;
        statIdCursor += 1;
        if (x3_roboUnitOwnedStat(roboActor, statId) != 0) {
            battleSlot = x3_roboBattleUnitSlot(targetActor);
            x3_queueSetPair(roboActor, statId, battleSlot);
            x3_queueRestartWithValue(roboActor, 0x12);
            break;
        }
    }
}

/* Party-wide healing decision: when the roll under the threshold hits, applies stat set A if hpPercent >= limit, else
 * set B. limit is 0x2D plus a roll of 0 to 9 (kept: the 0x2D base is the original's). The condition below keeps the
 * original's evaluation order, which decides the emitted code. */
void x3_roboThinkPartyHeal(BattleActor *roboActor, const ScalarKey *keys, s32 keyCount) {
    s32 hitThreshold;
    s32 hpPercent;
    s32 isHit;
    s32 limit;
    u32 hitRoll;
    u32 limitRoll;
    u32 hitRollPercent;

    /* JP: 全体 危険度:%d％ HP:%d％
     * EN: Overall danger:%d%% HP:%d%% */
    if ((x3_queueIsEmpty(roboActor) != 0) &&
        (x3_roboAverageHitThreshold(roboActor, keys, keyCount, &hitThreshold, &hpPercent) >= 2) &&
        (x3_roboDebugLog(x3_gRoboThinkSourceFile, 0x299, "\301\264\302\316 \264\355\270\261\305\331:%d\241\363 HP:%d\241\363",
                      hitThreshold, hpPercent),
         hitRoll = x3_xglSRand(), hitRollPercent = hitRoll % 100U, isHit = (s32)hitRollPercent < hitThreshold,
         (isHit != 0))) {
        limitRoll = x3_xglSRand();
        limit = (limitRoll % 10U) + 0x2D;
        if (hpPercent >= limit) {
            x3_roboUnitApplyFirstOwned(roboActor, roboActor, x3_gRoboOwnedStatIdsA, 2);
            return;
        }
        x3_roboUnitApplyFirstOwned(roboActor, roboActor, x3_gRoboOwnedStatIdsB, 2);
    }
}

/* JP: %s 危険度:%d％ HP:%d/%d(%d％)
 * EN: %s danger:%d%% HP:%d/%d(%d%%) */
const char x3_gRoboDangerFormat[32] = "%s \xb4"
                                   "\xed"
                                   "\xb8"
                                   "\xb1"
                                   "\xc5"
                                   "\xd9"
                                   ":%d\xa1"
                                   "\xf3"
                                   " HP:%d/%d(%d\xa1"
                                   "\xf3"
                                   ")";

const char x3_gRoboAssertCountPositive[16] = "0 < nCount";

const char x3_gRoboAssertTargetSet[24] = "pRobo->nTarget != -1";

/* JP: 多分、勝敗がついてるのに思考を実行しようとしました
 * EN: Probably tried to run the thinking although the battle outcome was already decided */
const char x3_gRoboMsgThinkAfterEnd[56] = "\xc2"
                                       "\xbf"
                                       "\xca"
                                       "\xac"
                                       "\xa1"
                                       "\xa2"
                                       "\xbe"
                                       "\xa1"
                                       "\xc7"
                                       "\xd4"
                                       "\xa4"
                                       "\xac"
                                       "\xa4"
                                       "\xc4"
                                       "\xa4"
                                       "\xa4"
                                       "\xa4"
                                       "\xc6"
                                       "\xa4"
                                       "\xeb"
                                       "\xa4"
                                       "\xce"
                                       "\xa4"
                                       "\xcb"
                                       "\xbb"
                                       "\xd7"
                                       "\xb9"
                                       "\xcd"
                                       "\xa4"
                                       "\xf2"
                                       "\xbc"
                                       "\xc2"
                                       "\xb9"
                                       "\xd4"
                                       "\xa4"
                                       "\xb7"
                                       "\xa4"
                                       "\xe8"
                                       "\xa4"
                                       "\xa6"
                                       "\xa4"
                                       "\xc8"
                                       "\xa4"
                                       "\xb7"
                                       "\xa4"
                                       "\xde"
                                       "\xa4"
                                       "\xb7"
                                       "\xa4"
                                       "\xbf"
                                       "";

const char x3_gRoboTargetLabelHpMax[32] = "==== thinkTarget:HPMAX ====";

const char x3_gRoboTargetLabelHpMin[32] = "==== thinkTarget:HPMIN ====";

const char x3_gRoboTargetLabelRandom[32] = "==== thinkTarget:RANDOM ====";

const char x3_gRoboTargetLabelLeader[32] = "==== thinkTarget:LEADER ====";

const char x3_gRoboTargetLabelLast[40] = "==== thinkTarget:LAST ====";

/* Heals the most endangered ally: the own-side unit with the highest danger threshold (at least 16) is the target, when
 * the list is the flagged command list: the unit with the highest threshold (at least 16) is the target. The danger
 * line is printed, then the roll under that threshold applies the owned stats of the target. */
void x3_roboThinkHealMostEndangered(BattleActor *roboActor, s32 restartFlag, const ScalarKey *keys, s32 keyCount) {
    s32 commandList[16];
    s32 commandCount;
    s32 listPosition;
    s32 hitThreshold;
    s32 hitPercent;
    s32 bestThreshold;
    s32 bestPercent;
    s32 limit;
    BattleActor *bestUnit;
    BattleActor *unit;
    BattleUnitSide *owner;
    BattleStats *ownerStats;
    BattleStats *ownerBase;

    bestUnit = 0;
    bestThreshold = 0;
    bestPercent = 0;
    if (x3_queueIsEmpty(roboActor) != 0) {
        commandCount = x3_roboCollectOwnSide(roboActor, commandList, 13);
        for (listPosition = 0; listPosition < commandCount; listPosition++) {
            unit = x3_roboBattleUnitGet(commandList[listPosition], x3_gRoboThinkSourceFile, 694);
            x3_roboUnitDangerPercent(unit, keys, keyCount, &hitThreshold, &hitPercent);
            if (hitThreshold >= 16 && bestThreshold < hitThreshold) {
                bestUnit = x3_roboBattleUnitGet(commandList[listPosition], x3_gRoboThinkSourceFile, 697);
                bestPercent = hitPercent;
                bestThreshold = hitThreshold;
            }
        }
        if (bestUnit != 0) {
            owner = bestUnit->battleUnit;
            x3_roboDebugLog(x3_gRoboThinkSourceFile, 0x2C1, x3_gRoboDangerFormat, bestUnit->name, bestThreshold,
                         (owner != 0 ? owner->stats : 0)->hp, (owner != 0 ? owner->stats : 0)->maxHp, bestPercent);
            if ((s32)(x3_xglSRand() % 100U) < bestThreshold) {
                limit = (s32)(x3_xglSRand() % 10U) + 0x2D;
                if (bestPercent >= limit) {
                    x3_roboUnitApplyFirstOwned(roboActor, bestUnit, x3_gRoboOwnedStatIdsC, 4);
                } else {
                    x3_roboUnitApplyFirstOwned(roboActor, bestUnit, x3_gRoboOwnedStatIdsD, 4);
                }
                if (x3_queueIsEmpty(roboActor) != 0 && roboActor == bestUnit && restartFlag != 0) {
                    x3_queueRestartWithValue(roboActor, 5);
                }
            }
        }
    }
}

/* Status cure decision: walks the own-side slot list for the first unit that owns a stat. On a hit of the chance roll,
 * the owner's self branch restarts the queue with value 5 when the pool bonus is set, else the first owned stat is
 * applied. */
void x3_roboThinkCureStatus(BattleActor *roboActor, s32 chancePercent) {
    s32 commandList[16];
    s32 commandCount;
    s32 index;
    s32 rollPercent;
    s32 poolBonus;
    BattleActor *owner;
    BattleActor *unit;

    owner = 0;
    if (x3_queueIsEmpty(roboActor) != 0) {
        commandCount = x3_roboCollectOwnSide(roboActor, commandList, 13);
        for (index = 0; index < commandCount; index++) {
            unit = x3_roboBattleUnitGet(commandList[index], x3_gRoboThinkSourceFile, 733);
            if (x3_roboUnitOwnedStatMask(unit) != 0) {
                owner = unit;
                break;
            }
        }
        if (owner != 0) {
            rollPercent = (s32)(x3_xglSRand() % 100U);
            if (rollPercent < chancePercent) {
                if (owner == roboActor) {
                    if (x3_unitPoolBonusGet(owner->battleUnit, 13, 4, &poolBonus) != 0) {
                        x3_queueRestartWithValue(owner, 5);
                        return;
                    }
                }
                x3_roboUnitApplyFirstOwned(roboActor, owner, x3_gRoboOwnedStatIdsE, 1);
            }
        }
    }
}


/* Decides the Anima start or the special: this reads the unit's mode fields (BattleStats modeNumber and activeMode):
 * while activeMode is 0 it may queue command modeNumber + 0xB (chance percent), otherwise, if roboModeIsActive accepts
 * activeMode, activeMode + 0xE. */
void x3_roboThinkAnimaOrSpecial(BattleActor *roboActor, s32 chance) {
    BattleUnitSide *startSide;
    BattleUnitSide *activeSide;
    BattleUnitSide *unitSide;
    BattleStats *modeStats;
    BattleStats *activeCheckStats;
    BattleStats *modeCheckStats;
    BattleStats *activeStats;
    BattleStats *startEntryStats;
    BattleStats *activeEntryStats;

    if (!(x3_queueIsEmpty(roboActor) != 0)) {
        return;
    }
    unitSide = roboActor->battleUnit;
    modeStats = 0;
    if (unitSide != 0) {
        modeStats = unitSide->stats;
    }
    if ((modeStats->modeNumber) != 0) {
        activeCheckStats = 0;
        if (unitSide != 0) {
            activeCheckStats = unitSide->stats;
        }
        if ((activeCheckStats->activeMode) == 0) {
            modeCheckStats = 0;
            if (unitSide != 0) {
                modeCheckStats = unitSide->stats;
            }
            if ((x3_roboParamCanStartMode(roboActor, modeCheckStats->modeNumber) != 0) &&
                (((s32)(x3_xglSRand() % 100U)) < chance)) {
                startSide = roboActor->battleUnit;
                startEntryStats = 0;
                if (startSide != 0) {
                    startEntryStats = startSide->stats;
                }
                x3_queueRestartWithValue(roboActor, (startEntryStats->modeNumber) + 0xB);
            }
        } else {
            activeStats = 0;
            if (unitSide != 0) {
                activeStats = unitSide->stats;
            }
            if (x3_roboModeIsActive(roboActor, activeStats->activeMode) != 0) {
                activeSide = roboActor->battleUnit;
                activeEntryStats = 0;
                if (activeSide != 0) {
                    activeEntryStats = activeSide->stats;
                }
                x3_queueRestartWithValue(roboActor, (activeEntryStats->activeMode) + 0xE);
            }
        }
    }
}

/* Starts a command with the flag clear, then stores a random slot of its list as the unit target (asserts when the list
 * is empty; a -1 target reports a message). */
void x3_roboPickRandomTarget(BattleActor *roboActor) {
    s32 commandList[16];
    s32 commandCount;
    s32 listByteOffset;
    s32 chosenTarget;

    commandCount = x3_roboCollectOtherSide(roboActor, commandList, 13);
    if (commandCount <= 0) {
        x3_assertFailed(x3_gRoboAssertCountPositive, x3_gRoboThinkSourceFile, 788);
    }
    listByteOffset = ((s32)x3_xglSRand() % commandCount) << 2;
    chosenTarget = commandList[listByteOffset >> 2];
    roboActor->targetSlot = chosenTarget;
    if (chosenTarget == -1) {
        x3_assertFailedWithFormat(x3_gRoboAssertTargetSet, x3_gRoboThinkSourceFile, 792, x3_gRoboMsgThinkAfterEnd, listByteOffset);
    }
}

/* Starts a command of the unit with the flag set and stores the slot of the first active unit in its list. */
void x3_roboPickActiveTarget(BattleActor *roboActor) {
    s32 commandList[16];
    s32 commandCount;
    s32 index;
    BattleActor *unit;

    commandCount = x3_roboCollectOwnSide(roboActor, commandList, 13);
    if (commandCount <= 0) {
        x3_assertFailed(x3_gRoboAssertCountPositive, x3_gRoboThinkSourceFile, 805);
    }
    for (index = 0; index < commandCount; index++) {
        unit = x3_roboBattleUnitGet(commandList[index], x3_gRoboThinkSourceFile, 808);
        if (unit->isLeader != 0) {
            roboActor->targetSlot = unit->targetSlot;
            break;
        }
    }
    if (roboActor->targetSlot == -1) {
        x3_assertFailedWithFormat(x3_gRoboAssertTargetSet, x3_gRoboThinkSourceFile, 817, x3_gRoboMsgThinkAfterEnd);
    }
}

/* Starts a command of the unit and stores the slot picked from its list: the last one or the first one. */
void x3_roboPickTargetByRank(BattleActor *roboActor, s32 useLast) {
    s32 commandList[16];
    s32 commandCount;

    commandCount = x3_roboCollectOtherSide(roboActor, commandList, 13);
    if (commandCount <= 0) {
        x3_assertFailed(x3_gRoboAssertCountPositive, x3_gRoboThinkSourceFile, 830);
    }
    qsort(commandList, commandCount, sizeof(commandList[0]), x3_roboPairStatDelta);
    if (useLast != 0) {
        roboActor->targetSlot = commandList[commandCount - 1];
    } else {
        roboActor->targetSlot = commandList[0];
    }
    if (roboActor->targetSlot == -1) {
        x3_assertFailedWithFormat(x3_gRoboAssertTargetSet, x3_gRoboThinkSourceFile, 848, x3_gRoboMsgThinkAfterEnd);
    }
}

/* Picks a target by the think mode: HPMAX, HPMIN, RANDOM, LEADER or LAST. */
void x3_roboSelectTargetByMode(BattleActor *roboActor, u32 targetMode) {
    switch (targetMode) {
    case 0:
        x3_roboDebugLog(x3_gRoboThinkSourceFile, 0x358, x3_gRoboTargetLabelHpMax);
        x3_roboPickTargetByRank(roboActor, 1);
        return;
    case 1:
        x3_roboDebugLog(x3_gRoboThinkSourceFile, 0x35C, x3_gRoboTargetLabelHpMin);
        x3_roboPickTargetByRank(roboActor, 0);
        return;
    case 2:
        x3_roboDebugLog(x3_gRoboThinkSourceFile, 0x360, x3_gRoboTargetLabelRandom);
        x3_roboPickRandomTarget(roboActor);
        return;
    case 3:
        x3_roboDebugLog(x3_gRoboThinkSourceFile, 0x364, x3_gRoboTargetLabelLeader);
        x3_roboPickActiveTarget(roboActor);
        return;
    case 4: x3_roboDebugLog(x3_gRoboThinkSourceFile, 0x368, x3_gRoboTargetLabelLast); break;
    }
}

const char x3_gRoboStateNameDummy[8] = "DUMMY";

const char x3_gRoboStateNameTurnStart[16] = "TURNSTART";

const char x3_gRoboStateNameReserverLoad[16] = "RESERVER_LOAD";

const char x3_gRoboStateNameReserverCreate[16] = "RESERVER_CREATE";

const char x3_gRoboStateNameWinner[8] = "WINNER";

const char x3_gRoboStateNameNeedleWait[16] = "NEEDLE_WAIT";

const char x3_gRoboStateNameDeadseqWait[16] = "DEADSEQ_WAIT";

const char x3_gRoboStateNameStart[8] = "START";

const char x3_gRoboStateNameDisable[8] = "DISABLE";

SbNativeMethod x3_gRoboNativeMethods[32] = {
    {x3_gRoboMethodNameAddCmd, x3_roboVmObjectSetValue, 2},
    {x3_gRoboMethodNameTerminateCmd, x3_roboVmObjectReset, 1},
    {x3_gRoboMethodNameDispTecList, x3_roboScriptNativeNoOp, 1},
    {x3_gRoboMethodNameSetTarget, x3_roboVmUnitStoreResult, 2},
    {x3_gRoboMethodNameSetTargetBIC, x3_roboScriptNativeSetUnitIndex, 2},
    {x3_gRoboMethodNameAddAnimaPoint, x3_roboScriptNativeAddPoints, 2},
    {x3_gRoboMethodNameEventStart, x3_roboScriptNativeStopWait, 1},
    {x3_gRoboMethodNameEventEnd, x3_roboScriptNativeEventEndWait, 0},
    {x3_gRoboMethodNameKaoOpen, x3_roboVmDispatchFourArgs, 4},
    {x3_gRoboMethodNameKaoOpen2, x3_roboVmDispatchKeyed, 4},
    {x3_gRoboMethodNameKaoWait, x3_roboScriptNativeFaceCutInsWait, 0},
    {x3_gRoboMethodNameSearchBIC, x3_roboScriptNativeFindByKey, 2},
    {x3_gRoboMethodNameSearch, x3_roboMethodSearchTarget, 2},
    {x3_gRoboMethodNameGetInstance, x3_roboVmUnitGetValue, 1},
    {x3_gRoboMethodNameCheckAnima, x3_roboScriptNativeCanStartMode, 2},
    {x3_gRoboMethodNameCheckSpecial, x3_roboScriptNativeModeActive, 2},
    {x3_gRoboMethodNameFlagOn, x3_roboVmUnitAddFlags, 2},
    {x3_gRoboMethodNameDispSkillName, x3_roboVmStartEntry, 1},
    {x3_gRoboMethodNameMsgOpen, x3_roboVmMessageWindowStart, 4},
    {x3_gRoboMethodNameMsgWait, x3_roboWaitMessageWindowEnabled, 0},
    {x3_gRoboMethodNameMsgClose, x3_roboVmMessageWindowStop, 0},
    {x3_gRoboMethodNameCheckLeader, x3_roboScriptFirstLivingPartyIndex, 0},
    {x3_gRoboMethodNameMenuCtrl, x3_roboScriptNativeMenuCtrl, 2},
    {x3_gRoboMethodNameTutorial, x3_roboScriptNativeTutorial, 0},
    {x3_gRoboMethodNameShowCursor, x3_roboScriptNativeShowCursor, 2},
    {x3_gRoboMethodNameHideCursor, x3_roboScriptNativeHideCursor, 0},
    {x3_gRoboMethodNameMapRotXY, x3_roboScriptNativeMapRotXY, 2},
    {x3_gRoboMethodNameSpecialFlag, x3_roboScriptNativeSpecialFlag, 1},
    {x3_gRoboMethodNameIsManual, x3_roboScriptNativeIsManual, 1},
    {x3_gRoboMethodNameSetAlpha, x3_roboScriptNativeSetAlpha, 2},
    {x3_gRoboMethodNameDamageKind, x3_roboScriptNativeDamageKind, 0},
    {0, 0, 0},
};

/* Names of the battle flow states; no function reads this table. */
const char *x3_gRoboStateNames[10] = {
    x3_gRoboStateNameDisable,      x3_gRoboStateNameStart,
    x3_gRoboStateNameDeadseqWait,  x3_gRoboStateNameNeedleWait,
    x3_gRoboStateNameWinner,       x3_gRoboStateNameReserverCreate,
    x3_gRoboStateNameReserverLoad, x3_gRoboStateNameTurnStart,
    x3_gRoboStateNameDummy,        0,
};
