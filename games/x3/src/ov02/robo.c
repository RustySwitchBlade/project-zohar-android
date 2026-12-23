/*
 * OV02 original TU 71: 0x00aa2268..0x00aa4a50 (50 functions)
 */
#include "common.h"
#include "ov02/battle_model_load.h"
#include "ov02/robo_map.h"
#include "ov02/robo_order.h"
#include "ov02/robo_history.h"
#include "ov02/robo_kaogura.h"
#include "ov02/robo_pos.h"
#include "ov02/robo_script.h"
#include "ov02/robo_state.h"
#include "ov02/robo_think.h"
#include "ov02/robo_attackseq.h"
#include "ov02/robo_attackseq_state.h"
#include "ov02/robo_unit_natives.h"
#include "ov02/roboFacing.h"
#include "quadword.h"
#include "shared.h"
#include "main/assert_fail.h"
#include "main/runtime.h"
#include "main/characterResourceTable.h"
#include "main/xgl_camera.h"
#include "ov02/robo.h"
#include "ov02/calc_hit.h"
#include "ov02/robo_motion.h"
#include "ov02/robo_cmd.h"
#include "ov02/robo_battle.h"
#include "ov02/robo_battle_table.h"
#include "ov02/unit_cmd.h"
#include "x3_cheats.h"
#include "main/xc_decode.h"
#include "main/sefEffectRuntime.h"
#include "x3_memory.h"

struct XenoActor *x3_XenoActorAlloc(void);
void x3_XenoActorRelease(struct XenoActor *actor);
#define ROBO_SEF_FLAG_HIT_REACT (1u << 28) /* set by the unit's effect: the actor plays its hit reaction */
#include "vu0_macro.h"
#include "ov02/boost_gauge.h"
#include "ov02/battle_stat_flags.h"
#include "ov02/unit_side_table.h"
#include "ov02/unit_tbl.h"
#include "ov02/calc.h"
#include "ov02/battle_sound_slots.h"
#include "ov02/robo_menu.h"
#include "ov02/robo_res.h"
#include "ov02/sound_effect.h"
#include "main/xgl_matrix_stack.h"
#include "main/xeno_actor_motion.h"
#include "ov02/battle_data_records.h"
#include "ov02/robo_deadseq.h"
#include "ov02/robo_param.h"

/* Declarations of functions of other files that have no header yet. */
int x3_itemLinksLoadFromChr(XenoActor *actor, u8 *pChr);
void x3_xenoActorSetMotionStateBit80(struct XenoActor *actor);

typedef signed char s8;

typedef int s32;

typedef short s16;

typedef long long s64;

typedef unsigned long long u64;

typedef unsigned int u32;

typedef float f32;

typedef unsigned char u8;

/* Effect ids of the status effects: the first set bit of each stat group's table, and the 0x4000 bit (0x1A, posted at
 * start). */
#define ROBO_EFFECT_STATUS_GROUP0 0x1C
#define ROBO_EFFECT_STATUS_GROUP1 0x1D
#define ROBO_EFFECT_STATUS_BIT_4000 0x1A
/* The effect group id packs the category above this shift and the event below it. */
#define SEF_GROUP_ID_CATEGORY_SHIFT 0xC
/* The share of max HP, in percent, that the end of the countdown status (0x4000, value 1) takes from the unit. */
#define COUNTDOWN_HP_PERCENT 0x50

/* True when the actor has a battle unit whose motion actor exists. */
s32 x3_battleActorHasUnitHandle(BattleActor *actor) {
    s32 hasUnitActor;
    BattleUnitSide *unitSide;

    hasUnitActor = 0;
    if (actor != 0) {
        unitSide = actor->battleUnit;
        if (unitSide != 0) {
            hasUnitActor = unitSide->motionActor != 0;
        }
    }
    return hasUnitActor;
}

/* Status effect bit tables: the first set bit of each stat group shows an effect. */
const s32 x3_gStatusEffectBits0[6] = {8, 16, 32, 64, 128, 256};

const s32 x3_gStatusEffectBits1[6] = {0x40, 0x80, 0x100, 0x200, 0x400, 0x136};

const char x3_gBattleSourceFile[16] = "robo.euc.c";

/* True when the battle slot holds a battle actor with a unit handle; slot -1 is none. */
s32 x3_battleSlotHasUnitHandle(s32 battleSlotIndex) {
    /* One combined guard: an early return for -1 followed by returning the comparison differs by 7 words, nested ifs
     * by 1. */
    if (battleSlotIndex == -1 ||
        x3_battleActorHasUnitHandle(x3_roboBattleUnitGet(battleSlotIndex, x3_gBattleSourceFile, 0x31)) == 0) {
        return 0;
    }
    return 1;
}

/* Initialises the battle actor of the given key from its table entry. */
void x3_battleActorInit(BattleActor *actor, s32 battleKey) {
    CharacterResourceEntry *gameOverEntry;

    gameOverEntry = x3_characterResourceGet(battleKey);
    if (gameOverEntry == 0) {
        /* JP: BIC:%dは無効なインデックスです
         * EN: BIC:%d is an invalid index */
        x3_assertFailedWithFormat(
            "pBICInfo", x3_gBattleSourceFile, 0x3F,
            "BIC:%d\244\317\314\265\270\372\244\312\245\244\245\363\245\307\245\303\245\257\245\271\244\307\244\271",
            battleKey);
    }
    memset(actor, 0, sizeof(BattleActor));
    actor->battleKey = battleKey;
    actor->entryKey = gameOverEntry->modelKey;
    actor->secondRecordKey = gameOverEntry->battleMotionPackKey;
    actor->name = x3_battleKeyNameGet(battleKey);
    actor->delay = 1;
    x3_queueReset(actor);
    actor->actorState = 0;
    actor->endAction = 0;
    actor->motionEndMargin = 0;
    actor->chainMotion = 0;
    actor->motionEnded = 1;
    QuadwordCopy(&actor->position, &x3_gDefaultSpringOffset);
    QuadwordCopy(&actor->targetPosition, &x3_gDefaultSpringOffset);
    QuadwordCopy(&actor->homePosition, &x3_gDefaultSpringOffset);
    QuadwordCopy(&actor->rotation, &x3_gDefaultSpringOffset);
    QuadwordCopy(&actor->targetRotation, &x3_gDefaultSpringOffset);
    QuadwordCopy(&actor->homeRotation.vector, &x3_gDefaultSpringOffset);
    actor->targetAlpha = 1.0f;
    actor->alpha = 1.0f;
    actor->distanceMargin = 15.0f;
    actor->turnCount = 1;
    actor->targetSlot = 0;
    actor->actorFlags = 1;
    x3_roboDeadseqSetFirstMotion(actor);
    x3_vectorRowsZero(&actor->vectorRows);
}

/* Callees defined further down this file. */

/* Removes the actor from the battle: its weapons and unit are released. With activateNext set and the actor active, the
 * next living player slot after its own is set active. */
void x3_battleActorRemove(BattleActor *actor, s32 activateNext) {
    s32 handOverSlot;
    s32 i;
    BattleActor *candidateUnit;
    BattleStats *candidateStats;

    if (x3_battleActorHasUnitHandle(actor) == 0) {
        return;
    }
    x3_roboActorModeEnd(actor);
    x3_battleActorHide(actor);
    for (i = 0; i < WPN_EQU_MAX; i++) {
        x3_battleActorReleaseWeapon(actor, i);
    }
    x3_battleActorReleaseUnit(actor);
    if (activateNext != 0) {
        actor->actorFlags |= 0x400;
        if (actor->isLeader != 0) {
            handOverSlot = x3_roboBattleUnitSlot(actor) + 1;
            for (i = 0; i < ROBO_BATTLE_PLAYER_COUNT; i++) {
                if (handOverSlot >= ROBO_BATTLE_PLAYER_COUNT) {
                    handOverSlot -= ROBO_BATTLE_PLAYER_COUNT;
                }
                candidateUnit = x3_roboBattleUnitGet(handOverSlot, x3_gBattleSourceFile, 0x9B);
                if (x3_battleActorHasUnitHandle(candidateUnit) != 0) {
                    candidateStats = ROBO_ACTOR_STATS(candidateUnit);
                    if (candidateStats->hp > 0) {
                        x3_roboParamSetActive(candidateUnit, 1);
                        break;
                    }
                }
            }
        }
    }
    x3_roboParamSetActive(actor, 0);
    x3_battleActorDetachUnitSide(actor);
}


/* Claims a unit side for the actor and gives it the actor's battle entry; asserts when either is missing. */
void x3_battleActorAttachUnitSide(BattleActor *actor) {
    BattleStats *entryForKey;
    BattleStats *acquiredEntry;
    BattleUnitSide *unitSide;
    BattleStats *resetBattleEntry;

    unitSide = x3_unitSideClaim();
    actor->battleUnit = unitSide;
    if (unitSide == 0) {
        x3_assertFailed("pRobo->pObjUnit", x3_gBattleSourceFile, 0xB5);
    }
    unitSide->targetingFlags = 0;
    x3_commandQueueInit(&unitSide->commandQueue, unitSide->commandQueueStorage, 0x20);
    entryForKey = x3_battleEntryFindByKey(actor->battleKey);
    acquiredEntry = x3_battleEntryAcquire(actor->battleUnit, actor->battleKey);
    actor->battleUnit->stats = acquiredEntry;
    if (acquiredEntry == 0) {
        x3_assertFailed("pRobo->pObjUnit->pUnitData", x3_gBattleSourceFile, 0xBD);
    }
    if (entryForKey == 0) {
        x3_unitSideInitEntry(actor->battleUnit, actor->battleKey);
    }
    ROBO_ACTOR_STATS(actor)->waitWeight = 1;
    resetBattleEntry = ROBO_ACTOR_STATS(actor);
    resetBattleEntry->soundSlot = -1;
    x3_roboActorModeClear(actor);
}

/* Releases the actor's unit side; an enemy also releases its battle entry. */
void x3_battleActorDetachUnitSide(BattleActor *actor) {
    x3_battleActorApplyPendingHalfTurn(actor);
    if (x3_roboCurrentIsEnemy(actor) != 0) {
        x3_battleEntryRelease(actor->battleUnit);
    }
    x3_unitSideRelease(actor->battleUnit);
    actor->battleUnit = 0;
}

const char x3_gBattleImageTypeName[8] = "image";

/* JP: リソース取得に失敗 %s chr:0x%X
 * EN: Resource acquisition failed %s chr:0x%X */
const char x3_gBattleResourceFailedFormat[32] =
    "\245\352\245\275\241\274\245\271\274\350\306\300\244\313\274\272\307\324 %s chr:0x%X";

const char x3_gBattleMdlAssertMessage[32] = "pAct->rsrc[XAct_Rsrc_MDL]";

/* JP: PXYが見つかりません %s
 * EN: PXY not found %s */
const char x3_gBattlePxyNotFoundFormat[24] = "PXY\244\254\270\253\244\304\244\253\244\352\244\336\244\273\244\363 %s";

const char x3_gBattleTexAssertMessage[32] = "pAct->rsrc[XAct_Rsrc_TEX]";

/* JP: TXYが見つかりません %s
 * EN: TXY not found %s */
const char x3_gBattleTxyNotFoundFormat[24] = "TXY\244\254\270\253\244\304\244\253\244\352\244\336\244\273\244\363 %s";

const char x3_gBattleXhrAssertMessage[32] = "pAct->rsrc[XAct_Rsrc_XHR]";

/* JP: XHRが見つかりません %s
 * EN: XHR not found %s */
const char x3_gBattleXhrNotFoundFormat[24] = "XHR\244\254\270\253\244\304\244\253\244\352\244\336\244\273\244\363 %s";

const char x3_gBattleEpfAssertMessage[32] = "pAct->rsrc[XAct_Rsrc_EPF]";

/* JP: EPFが見つかりません %s
 * EN: EPF not found %s */
const char x3_gBattleEpfNotFoundFormat[24] = "EPF\244\254\270\253\244\304\244\253\244\352\244\336\244\273\244\363 %s";

const char x3_gBattlePayloadAssert[16] = "bSuccess";

const char x3_gBattlePvSoundName[8] = "pvSound";

/* JP: キャラ常駐SEが見つかりません %s
 * EN: Character-resident SE not found %s */
const char x3_gBattleCharSeNotFoundFormat[32] =
    "\245\255\245\343\245\351\276\357\303\363SE\244\254\270\253\244\304\244\253\244\352\244\336\244\273\244\363 %s";

const char x3_gBattleXapAssertMessage[32] = "pAct->rsrc[XAct_Rsrc_XAP]";

/* JP: XAPが見つかりません %s
 * EN: XAP not found %s */
const char x3_gBattleXapNotFoundFormat[24] = "XAP\244\254\270\253\244\304\244\253\244\352\244\336\244\273\244\363 %s";

const char x3_gBattleUnoAssertMessage[16] = "uno != - 1";

/* JP: ユニットに空きがありません %s
 * EN: No free unit slot %s */
const char x3_gBattleNoFreeUnitFormat[32] =
    "\245\346\245\313\245\303\245\310\244\313\266\365\244\255\244\254\244\242\244\352\244\336\244\273\244\363 %s";

const char x3_gBattlePDeadName[8] = "pDead";

const char x3_gBattleWeaponKeyFormat[24] = "wpn:0x%X key:0x%X";

/* Builds the battle actor's motion actor from its table entries: the chr resources, the payload sections and the sound,
 * then loads the weapon slots of the unit. */
void x3_roboActorLoadModelResources(BattleActor *actor) {
    s32 slot;
    void *chrResource;
    void *secondRecordChr;
    void *firstSectionAddress;
    void *secondSectionAddress;
    void *thirdSectionAddress;
    s32 secondMissing;
    s32 thirdMissing;
    void *unitSectionAddress;
    XenoActor *motionActor;
    XcPayloadLinks *payloadBlock;
    XcPayloadLinks *payload;

    motionActor = x3_XenoActorAlloc();
    chrResource = x3_RgDispModelFindByName(actor->entryKey);
    if (chrResource == 0) {
        x3_assertFailedWithFormat(x3_gBattleImageTypeName, x3_gBattleSourceFile, 0xED, x3_gBattleResourceFailedFormat, actor->name,
                               actor->entryKey);
    }
    actor->battleUnit->motionActor = motionActor;
    actor->actorFlags |= 2;
    x3_itemLinksLoadFromChr(motionActor, chrResource);
    if (motionActor->rsrc[XAct_Rsrc_MDL] == 0) {
        x3_assertFailedWithFormat(x3_gBattleMdlAssertMessage, x3_gBattleSourceFile, 0xF5, x3_gBattlePxyNotFoundFormat, actor->name);
    }
    if (motionActor->rsrc[XAct_Rsrc_TEX] == 0) {
        x3_assertFailedWithFormat(x3_gBattleTexAssertMessage, x3_gBattleSourceFile, 0xF6, x3_gBattleTxyNotFoundFormat, actor->name);
    }
    if (motionActor->rsrc[XAct_Rsrc_XHR] == 0) {
        x3_assertWarnFormatted(x3_gBattleXhrAssertMessage, x3_gBattleSourceFile, 0xF8, x3_gBattleXhrNotFoundFormat, actor->name);
    }
    if (motionActor->rsrc[XAct_Rsrc_EntryTableC] == 0) {
        x3_assertWarnFormatted(x3_gBattleEpfAssertMessage, x3_gBattleSourceFile, 0xF9, x3_gBattleEpfNotFoundFormat, actor->name);
    }
    if (actor->secondRecordKey != 0) {
        secondRecordChr = x3_RgDispModelFindByName(actor->secondRecordKey);
        if (x3_xcLocatePayload(&payloadBlock, secondRecordChr) == 0) {
            x3_assertFailed(x3_gBattlePayloadAssert, x3_gBattleSourceFile, 0x101);
        }
        payload = payloadBlock;
        if (payload->firstPresent != 0) {
            firstSectionAddress = (u8 *)payload + payload->firstOffset;
        } else {
            firstSectionAddress = 0;
        }
        secondMissing = payload->secondPresent == 0;
        motionActor->rsrc[XAct_Rsrc_XAP] = firstSectionAddress;
        if (secondMissing == 0) {
            secondSectionAddress = (u8 *)payload + payload->secondOffset;
        } else {
            secondSectionAddress = 0;
        }
        thirdMissing = payload->thirdPresent == 0;
        actor->unitSefHandle = secondSectionAddress;
        if (thirdMissing == 0) {
            thirdSectionAddress = (u8 *)payload + payload->thirdOffset;
        } else {
            thirdSectionAddress = 0;
        }
        if (thirdSectionAddress == 0) {
            x3_assertWarnFormatted(x3_gBattlePvSoundName, x3_gBattleSourceFile, 0x108, x3_gBattleCharSeNotFoundFormat, actor->name);
        } else {
            x3_seBindObjectSound(actor, thirdSectionAddress);
        }
    }
    if (motionActor->rsrc[XAct_Rsrc_XAP] == 0) {
        x3_assertWarnFormatted(x3_gBattleXapAssertMessage, x3_gBattleSourceFile, 0x10F, x3_gBattleXapNotFoundFormat, actor->name);
    }
    x3_XenoActorRebuildBuffers(motionActor);
    x3_xenoActorSetMotionStateBit80(motionActor);
    motionActor->shadowKind = 0;
    unitSectionAddress = actor->unitSefHandle;
    motionActor->unmodeled_0a0 = 0.5f;
    motionActor->drawFlags &= ~4;
    x3_battleResourceRetain(unitSectionAddress);
    slot = 0;
    do {
        if (ROBO_ACTOR_STATS(actor)->weapons[slot] != 0) {
            x3_roboActorMountWeapon(actor, slot);
        }
        slot = slot + 1;
    } while (slot < 4);
    if (x3_roboCurrentIsPlayer(actor) != 0) {
        x3_unitTblSet(0, actor->battleUnit);
        return;
    }
    x3_unitTblSet(1, actor->battleUnit);
}


/* Releases the actor's unit: its sound slot for a player, its unit table entry, its sef handle and its motion actor. */
void x3_battleActorReleaseUnit(BattleActor *actor) {
    void *releasedSefHandle;
    struct XenoActor *unitActor;
    BattleUnitSide *unitSide;

    if (x3_roboCurrentIsPlayer(actor) != 0) {
        x3_unitSoundSlotRelease(actor->battleUnit);
    }
    x3_unitTblRemove(actor->battleUnit);
    releasedSefHandle = actor->unitSefHandle;
    if (releasedSefHandle != 0) {
        x3_battleResourceRelease(releasedSefHandle);
        actor->unitSefHandle = 0;
    }
    unitSide = actor->battleUnit;
    if (unitSide != 0) {
        unitActor = unitSide->motionActor;
        if (unitActor != 0) {
            x3_XenoActorRelease(unitActor);
            actor->battleUnit->motionActor = 0;
        }
    }
    actor->actorFlags &= ~2;
}


/* Binds the actor's model, the payloads and the weapon models of its unit slot, then copies the home position and
 * rotation of the found unit. */
void x3_roboActorBindGameOverEntry(BattleActor *actor) {
    CharacterResourceEntry *gameOverEntry;
    BattleActor *candidate;
    BattleActor *deadUnit;
    s32 freeSlot;
    s32 i;

    deadUnit = 0;
    gameOverEntry = x3_characterResourceGet(actor->battleKey);
    x3_battleActorAttachUnitSide(actor);
    if (x3_roboCurrentIsPlayer(actor) != 0) {
        freeSlot = -1;
        for (i = 0; i < 3; i++) {
            if (x3_unitTblEntryGet(i) == 0) {
                freeSlot = i;
                break;
            }
        }
        if (freeSlot == -1) {
            x3_assertFailedWithFormat(x3_gBattleUnoAssertMessage, x3_gBattleSourceFile, 356, x3_gBattleNoFreeUnitFormat,
                                   actor->name);
        }
        for (i = 0; i < 4; i++) {
            candidate = x3_roboBattleUnitGet(i, x3_gBattleSourceFile, 360);
            if ((candidate->actorFlags & 0x440) == 0x400) {
                deadUnit = candidate;
                break;
            }
        }
        if (deadUnit == 0) {
            x3_assertFailed(x3_gBattlePDeadName, x3_gBattleSourceFile, 369);
        }
        x3_RgDispModelBindNamed(gameOverEntry->modelKey, 0xCF010100 + freeSlot);
        x3_RgDispModelBindNamed(gameOverEntry->battleMotionPackKey, 0xCF020000 + freeSlot);
        if (ROBO_ACTOR_STATS(actor)->weapons[0] != 0) {
            x3_debugLogSourcePosition(x3_gBattleSourceFile, 376, x3_gBattleWeaponKeyFormat,
                                   x3_weaponModelFileKeyGet(ROBO_ACTOR_STATS(actor)->weapons[0]),
                                   0xCF010200 + freeSlot * 16);
            x3_RgDispModelBindNamed(x3_weaponModelFileKeyGet(ROBO_ACTOR_STATS(actor)->weapons[0]),
                                 0xCF010200 + freeSlot * 16);
        }
        if (ROBO_ACTOR_STATS(actor)->weapons[1] != 0) {
            x3_debugLogSourcePosition(x3_gBattleSourceFile, 381, x3_gBattleWeaponKeyFormat,
                                   x3_weaponModelFileKeyGet(ROBO_ACTOR_STATS(actor)->weapons[1]),
                                   0xCF010201 + freeSlot * 16);
            x3_RgDispModelBindNamed(x3_weaponModelFileKeyGet(ROBO_ACTOR_STATS(actor)->weapons[1]),
                                 0xCF010201 + freeSlot * 16);
        }
    } else {
        for (i = 4; i < 13; i++) {
            candidate = x3_roboBattleUnitGet(i, x3_gBattleSourceFile, 390);
            if ((candidate->actorFlags & 0x440) == 0x400) {
                deadUnit = candidate;
                break;
            }
        }
        if (deadUnit == 0) {
            x3_assertFailed(x3_gBattlePDeadName, x3_gBattleSourceFile, 399);
        }
    }
    deadUnit->actorFlags |= 0x40;
    QuadwordCopy(&actor->homePosition, &deadUnit->homePosition);
    QuadwordCopy(&actor->homeRotation, &deadUnit->homeRotation);
    x3_battleActorSetPosition(actor, &deadUnit->homePosition);
    x3_battleActorFaceHome(actor, 1);
    actor->targetSlot = deadUnit->targetSlot;
    actor->targetAlpha = 1.0f;
    actor->alpha = 1.0f;
    actor->actorFlags |= 0x20;
}

/* Resets the actor to its first motion, clears its commands and sets state 1. */
void x3_battleActorResetToStart(BattleActor *actor) {
    x3_roboDeadseqSetFirstMotion(actor);
    x3_vectorRowsZero(&actor->vectorRows);
    x3_roboActorModeEnd(actor);
    x3_queueClearCommands(actor);
    actor->turnCount = 1;
    actor->targetAlpha = 1.0f;
    actor->alpha = 1.0f;
    x3_battleActorStateSet(actor, 1, 0, 0);
    x3_battleActorRequestSlotState(actor);
}

/* Applies the sef flags of the unit's motion actor: 0x10 sets status bit 1, 0x8 clears status bits, 0x10000000 sets
 * hitReactFlag. */
void x3_battleActorApplyEntryFlags(BattleActor *actor) {
    struct XenoActor *unitActor;
    u64 unitSefFlags;
    BattleUnitSide *unitSide;
    BattleUnitSide *checkedUnitSide;
    unitSide = actor->battleUnit;
    unitActor = 0;
    if (unitSide != 0) {
        unitActor = unitSide->motionActor;
    }
    unitSefFlags = (u32)x3_sefActorFlagsGet(unitActor);
    checkedUnitSide = actor->battleUnit;
    if ((checkedUnitSide != 0) && (checkedUnitSide->motionActor != 0)) {
        if (unitSefFlags & 0x10) {
            x3_unitSetStatusBits(actor, 1);
            x3_debugLogSourcePosition(x3_gBattleSourceFile, 0x1D7, "%s MOTOFF", actor->name);
        }
        if (unitSefFlags & 8) {
            x3_unitClearStatusBits(actor, -2);
            x3_debugLogSourcePosition(x3_gBattleSourceFile, 0x1DB, "%s MOTON", actor->name);
        }
        if (unitSefFlags & ROBO_SEF_FLAG_HIT_REACT) {
            actor->hitReactFlag = 1;
        }
    }
}

/* The alias-set-0 view of a vector of the unit's motion actor: the stores through it make cc1 reload the unit pointer.
 */
#define UNIT_ACTOR_VIEW(unitActor, field) ((DoublewordVector4 *)&(unitActor)->field)
/* The motion actor of the actor's unit, null without a unit. */
#define ROBO_UNIT_ACTOR(actor) ((actor)->battleUnit != 0 ? (actor)->battleUnit->motionActor : 0)

float x3_xglWrapAngleSigned(float angle);
float x3_xglWrapAnglePositive(float angle);
int x3_xglWithinTolerance(float measuredValue, float reference, float tolerance);
float dptofp(double value);
double dpmul(double lhs, double rhs);
s32 x3_vectorRowsUpdate(VectorRows *rows, Vector4 *springOffset, f32 frameTime);
void x3_xglVectorLength(float *destination, const Vector4 *vector);
void x3_scWaterCrossingSample(XenoActor *actor);

/* Largest turn per frame of the facing angle, 20 degrees. */
#define BATTLE_ACTOR_TURN_LIMIT 0.34906587f

/* Moves the actor's rotation and position one frame towards their targets, copies them to the unit's motion actor and
 * smooths ratio towards ratioShadow */
void x3_roboActorSteerTowardTarget(BattleActor *actor) {
    Vector4 pushOffset;
    Vector4 stepVector;
    float distanceToTarget;
    float turnStep;
    float ratioStep;
    BattleActor *targetActor;
    struct XenoActor *positionXActor;
    struct XenoActor *positionYActor;
    struct XenoActor *positionZActor;
    struct XenoActor *rotationXActor;
    struct XenoActor *rotationYActor;
    s32 i;

    x3_roboBattleUnitSlot(actor);
    if (actor->battleUnit == 0) {
        return;
    }
    if (actor->battleUnit->motionActor == 0) {
        return;
    }
    if ((actor->actorFlags & 4) != 0 && actor->targetSlot != -1) {
        targetActor = x3_roboBattleUnitGet(actor->targetSlot, x3_gBattleSourceFile, 0x1EE);
        if (x3_battleActorHasUnitHandle(targetActor) != 0) {
            x3_xglVectorLookRotation(&pushOffset, &actor->position, &targetActor->position);
            QuadwordCopy(&stepVector, &actor->targetRotation);
            stepVector.y = pushOffset.y;
            x3_battleActorSetTargetRotation(actor, &stepVector);
        }
    }
    turnStep = dptofp(dpmul(dptofp(dpmul(x3_xglWrapAngleSigned(actor->targetRotation.y - actor->rotation.y), 0.3)), 0.3));
    if (turnStep < -BATTLE_ACTOR_TURN_LIMIT) {
        turnStep = -BATTLE_ACTOR_TURN_LIMIT;
    } else if (BATTLE_ACTOR_TURN_LIMIT < turnStep) {
        turnStep = BATTLE_ACTOR_TURN_LIMIT;
    }
    actor->rotation.y = x3_xglWrapAnglePositive(actor->rotation.y + turnStep);
    Vu0SubVectorXYZ(&stepVector, &actor->targetPosition, &actor->position);
    stepVector.w = 1.0f;
    x3_xglVectorLength(&distanceToTarget, &stepVector);
    x3_xglVectorScaleXYZ(&stepVector, &stepVector, 0.3f);
    Vu0AddVectorXYZ(&actor->position, &stepVector, &actor->position);
    if (x3_vectorRowsUpdate(&actor->vectorRows, &pushOffset, x3_xglCameraGetFrameStep()) != 0) {
        Vu0AddVectorXYZ(&actor->position, &actor->position, &pushOffset);
        Vu0AddVectorXYZ(&actor->targetPosition, &actor->targetPosition, &pushOffset);
    }
    if ((actor->actorFlags & 8) == 0) {
        x3_moveScriptClampHeight(&actor->position);
        x3_moveScriptClampHeight(&actor->targetPosition);
    }
    positionXActor = ROBO_UNIT_ACTOR(actor);
    UNIT_ACTOR_VIEW(positionXActor, position)->vector.x = actor->position.x;
    positionYActor = ROBO_UNIT_ACTOR(actor);
    UNIT_ACTOR_VIEW(positionYActor, position)->vector.y = actor->position.y;
    positionZActor = ROBO_UNIT_ACTOR(actor);
    UNIT_ACTOR_VIEW(positionZActor, position)->vector.z = actor->position.z;
    rotationXActor = ROBO_UNIT_ACTOR(actor);
    UNIT_ACTOR_VIEW(rotationXActor, rotation)->vector.x = actor->rotation.x;
    rotationYActor = ROBO_UNIT_ACTOR(actor);
    UNIT_ACTOR_VIEW(rotationYActor, rotation)->vector.y = actor->rotation.y;

    ratioStep = 0.15f;
    x3_battleActorHandleMotionEnd(actor);
    if (x3_xglWithinTolerance(actor->targetAlpha, actor->alpha, ratioStep) != 0) {
        actor->alpha = actor->targetAlpha;
    } else if (actor->targetAlpha < actor->alpha) {
        actor->alpha -= ratioStep;
        if (actor->alpha < actor->targetAlpha) {
            actor->alpha = actor->targetAlpha;
        }
    } else {
        actor->alpha += ratioStep;
        if (actor->targetAlpha < actor->alpha) {
            actor->alpha = actor->targetAlpha;
        }
    }
    if (x3_xglWithinTolerance(actor->alpha, 1.0f, 0.1f) != 0) {
        ROBO_UNIT_ACTOR(actor)->drawFlags &= ~0x10000;
        ROBO_UNIT_ACTOR(actor)->alpha = actor->alpha;
        for (i = 0; i < WPN_EQU_MAX; i++) {
            if (actor->members[i] != 0) {
                actor->members[i]->drawFlags &= ~0x10000;
                actor->members[i]->alpha = actor->alpha;
            }
        }
    } else {
        ROBO_UNIT_ACTOR(actor)->drawFlags |= 0x10000;
        ROBO_UNIT_ACTOR(actor)->alpha = actor->alpha;
        for (i = 0; i < WPN_EQU_MAX; i++) {
            if (actor->members[i] != 0) {
                actor->members[i]->drawFlags |= 0x10000;
                actor->members[i]->alpha = actor->alpha;
            }
        }
    }
    x3_scWaterCrossingSample(ROBO_UNIT_ACTOR(actor));
}

const char x3_gBattleTurnDebugFormat[48] = "Turn:%d Tar:%d Act:%d Mot:%d/%d F:%g(%d/%d)";
const char x3_gBattleAnimPackNullFormat[40] = "Turn:%d Tar:%d Act:%d AnimPack==NULL";
const char x3_gBattleEnAnDebugFormat[32] = "EN:%d/%d AN:%d/%d use:%d";

/* Runs the actor's motion callback while its unit has a motion actor. */
void x3_battleActorRunCallback(BattleActor *actor) {
    if (actor->battleUnit != 0 && actor->battleUnit->motionActor != 0) {
        actor->callback(actor);
    }
}


/* Removes an actor whose dead sequence is done (ROBO_ACTOR_FLAG_DEAD_SEQ_DONE), adds it to the dead list again and
 * clears the flag. */
void x3_battleActorRetireDeadSeq(BattleActor *actor) {
    if ((actor->actorFlags & ROBO_ACTOR_FLAG_DEAD_SEQ_DONE) != 0) {
        x3_battleActorRemove(actor, 1);
        x3_roboDeadListAdd(actor);
        actor->actorFlags &= ~ROBO_ACTOR_FLAG_DEAD_SEQ_DONE;
    }
}

static char gBattleDebugTextBuffer[256];

/* Formats the debug text of the actor into gBattleDebugTextBuffer: its motion slot and keys when the unit has keys,
 * otherwise the animation pack line, then the energy and cost line. */
void x3_roboActorDrawTurnDebug(BattleActor *actor) {
    s32 rangeStart;
    s32 rangeEnd;
    XenoActor *unitMotion;
    XenoActor *rangeMotion;
    XenoActor *slotMotion;
    XenoActor *currentSlotMotion;
    XenoActor *keyMotion;
    XenoActor *frameMotion;
    s32 keyBits;
    s32 updateCount;
    s32 unitIndex;
    s32 actorState;
    s16 currentSlot;
    s32 cost;
    char *debugText;
    char *debugBuffer;
    const char *turnFormat;

    if (x3_battleActorHasUnitHandle(actor) == 0) {
        return;
    }
    unitMotion = actor->battleUnit != 0 ? actor->battleUnit->motionActor : 0;
    if (unitMotion->motionKeys[1] != 0) {
        rangeMotion = actor->battleUnit != 0 ? actor->battleUnit->motionActor : 0;
        slotMotion = actor->battleUnit != 0 ? actor->battleUnit->motionActor : 0;
        x3_XenoActorGetSlotRange(rangeMotion, 0, slotMotion->currentMotionSlot, &rangeStart, &rangeEnd);
        debugText = gBattleDebugTextBuffer;
        turnFormat = x3_gBattleTurnDebugFormat;
        updateCount = actor->turnCount;
        unitIndex = actor->targetSlot;
        actorState = actor->actorState;
        currentSlotMotion = actor->battleUnit != 0 ? actor->battleUnit->motionActor : 0;
        currentSlot = currentSlotMotion->currentMotionSlot;
        keyMotion = actor->battleUnit != 0 ? actor->battleUnit->motionActor : 0;
        keyBits = *(s32 *)&keyMotion->motionKeys[1]->rangeMin;
        frameMotion = actor->battleUnit != 0 ? actor->battleUnit->motionActor : 0;
        sprintf(debugText, turnFormat, updateCount, unitIndex, actorState, currentSlot, keyBits, frameMotion->frame,
                rangeStart, rangeEnd);
    } else {
        sprintf(gBattleDebugTextBuffer, x3_gBattleAnimPackNullFormat, actor->turnCount, actor->targetSlot,
                actor->actorState);
    }
    cost = x3_roboParamCurrentModeCost(actor);
    debugBuffer = gBattleDebugTextBuffer;
    sprintf(debugBuffer, x3_gBattleEnAnDebugFormat, (actor->battleUnit != 0 ? actor->battleUnit->stats : 0)->ep,
            (actor->battleUnit != 0 ? actor->battleUnit->stats : 0)->maxEp,
            (actor->battleUnit != 0 ? actor->battleUnit->stats : 0)->currentPoints, cost,
            (actor->battleUnit != 0 ? actor->battleUnit->stats : 0)->activeMode);
}

static char gBattleLabelBuffer[32];

/* Formats the actor's slot and battle key into gBattleLabelBuffer and returns it. */
char *x3_battleActorLabel(BattleActor *actor) {
    s32 labelSlot;
    labelSlot = x3_roboBattleUnitSlot(actor);
    sprintf(gBattleLabelBuffer, "index:%d BIC:%d", labelSlot, actor->battleKey);
    return gBattleLabelBuffer;
}

void x3_XenoActorSetSolverPasses(XenoActor *actor, int value);

/* Sets the first word of the unit's motion actor to 0x1E. */
void x3_battleActorRequestSlotState(BattleActor *actor) {
    struct XenoActor *unitActor;
    BattleUnitSide *unitSide;

    unitSide = actor->battleUnit;
    unitActor = 0;
    if (unitSide != 0) {
        unitActor = unitSide->motionActor;
    }
    x3_XenoActorSetSolverPasses(unitActor, 0x1E);
}

/* Copies the new position to the actor's position and target position. */
void x3_battleActorSetPosition(BattleActor *actor, const Vector4 *newPosition) {
    QuadwordCopy(&actor->position, newPosition);
    QuadwordCopy(&actor->targetPosition, newPosition);
}

/* Copies the new position to the actor's target position. */
void x3_battleActorSetTargetPosition(BattleActor *actor, const Vector4 *newTargetPosition) {
    QuadwordCopy(&actor->targetPosition, newTargetPosition);
}

/* Copies the new rotation to the actor's rotation and target rotation. */
void x3_battleActorSetRotation(BattleActor *actor, const Vector4 *newRotation) {
    QuadwordCopy(&actor->rotation, newRotation);
    QuadwordCopy(&actor->targetRotation, newRotation);
}

/* Copies the new rotation to the actor's target rotation. */
void x3_battleActorSetTargetRotation(BattleActor *actor, const Vector4 *newTargetRotation) {
    QuadwordCopy(&actor->targetRotation, newTargetRotation);
}

/* Sets actorFlags bit 0x4; with turnToTarget, turns the rotation's y towards the battle actor at the actor's unitIndex.
 */
void x3_battleActorFaceTargetUnit(BattleActor *actor, s32 turnToTarget) {
    Vector4 rotation;
    Vector4 vector;
    BattleActor *targetActor;

    actor->actorFlags |= 4;
    if (turnToTarget != 0) {
        targetActor = x3_roboBattleUnitGet(actor->targetSlot, x3_gBattleSourceFile, 0x2E2);
        x3_xglVectorLookRotation(&rotation, &actor->position, &targetActor->position);
        QuadwordCopy(&vector, &actor->targetRotation);
        vector.y = rotation.y;
        x3_battleActorSetRotation(actor, &vector);
    }
}

/* Clears actorFlags bit 0x4 and makes the actor face home: at once (isStarting) or by turning towards the home
 * rotation. */
void x3_battleActorFaceHome(BattleActor *actor, s32 isStarting) {
    actor->actorFlags &= ~4;
    if (isStarting != 0) {
        x3_battleActorSetRotation(actor, &actor->homeRotation.vector);
        return;
    }
    x3_battleActorSetTargetRotation(actor, &actor->homeRotation.vector);
}

/* Minimum length of a battle actor's offset vector, the xglVectorLength threshold. */
#define BATTLE_ACTOR_MOVE_EPSILON 0.1f

/* True while the position or the rotation is further than BATTLE_ACTOR_MOVE_EPSILON from its target. */
s32 x3_battleActorIsMoving(BattleActor *actor) {
    Vector4 delta;
    float length;

    Vu0SubVectorXYZ(&delta, &actor->targetPosition, &actor->position);
    delta.w = 1.0f;
    x3_xglVectorLength(&length, &delta);
    if (length > BATTLE_ACTOR_MOVE_EPSILON) {
        return 1;
    }
    Vu0SubVectorXYZ(&delta, &actor->targetRotation, &actor->rotation);
    delta.x = x3_xglWrapAngleSigned(delta.x);
    delta.y = x3_xglWrapAngleSigned(delta.y);
    delta.z = x3_xglWrapAngleSigned(delta.z);
    delta.w = 1.0f;
    x3_xglVectorLength(&length, &delta);
    if (length > BATTLE_ACTOR_MOVE_EPSILON) {
        return 1;
    }
    return 0;
}

/* True for actorState 1 or 2. */
s32 x3_battleActorIsStateActive(BattleActor *actor) {
    return actor->actorState - 1 < 2U;
}

/* Players first, then enemies. */
const RoboSlotRange x3_gRoboSideSlotRanges[2] = {{0, 4}, {4, 13}};

/* Writes the slot range of the actor's side; advance selects the other side. */
void x3_battleActorSideSlotRange(BattleActor *actor, s32 advance, s32 *sideFirstSlot, s32 *sideEndSlot) {
    s32 side;
    s32 sideIndex;

    side = x3_roboCurrentIsEnemy(actor) != 0;
    if (advance) {
        side++;
    }
    /* Separate variable: masking side in place differs by 6 words. */
    sideIndex = side & 1;
    *sideFirstSlot = x3_gRoboSideSlotRanges[sideIndex].firstSlot;
    *sideEndSlot = x3_gRoboSideSlotRanges[sideIndex].endSlot;
}

/* The first slot of the opposing side that holds a battle actor with a unit handle, or -1. */
s32 x3_battleActorFirstOpponentSlot(BattleActor *actor) {
    s32 opponentFirstSlot;
    s32 opponentEndSlot;
    s32 opponentSlot;
    s32 found;

    found = -1;
    x3_battleActorSideSlotRange(actor, 1, &opponentFirstSlot, &opponentEndSlot);
    for (opponentSlot = opponentFirstSlot; opponentSlot < opponentEndSlot; opponentSlot++) {
        if (x3_battleActorHasUnitHandle(x3_roboBattleUnitGet(opponentSlot, x3_gBattleSourceFile, 0x338)) != 0) {
            found = opponentSlot;
            break;
        }
    }
    return found;
}

/* Same as battleActorFirstOpponentSlot with advance 0 and the 0x34C source line. */
s32 x3_battleActorFirstAllySlot(BattleActor *actor) {
    s32 allyFirstSlot;
    s32 allyEndSlot;
    s32 allySlot;
    s32 found;

    found = -1;
    x3_battleActorSideSlotRange(actor, 0, &allyFirstSlot, &allyEndSlot);
    for (allySlot = allyFirstSlot; allySlot < allyEndSlot; allySlot++) {
        if (x3_battleActorHasUnitHandle(x3_roboBattleUnitGet(allySlot, x3_gBattleSourceFile, 0x34C)) != 0) {
            found = allySlot;
            break;
        }
    }
    return found;
}

/* The stagger of the enemies' start frames: the slot ring, the frames between two enemies and the share of the
 * motion's range they are spread over. */
#define ENEMY_STAGGER_SLOTS 5
#define ENEMY_STAGGER_FRAMES 4.0f
#define ENEMY_STAGGER_RANGE_SHARE 0.4f

/* Resets the actor for a turn: command queue, state, slot and dispatch. An enemy also starts its motion at a stagger
 * offset within the motion's range. */
void x3_battleActorResetForTurn(BattleActor *actor) {
    struct XenoActor *motion;
    float staggerSpan;
    float staggerOffset;

    x3_roboBattleUnitSlot(actor);
    if (actor->battleUnit == 0 || actor->battleUnit->motionActor == 0) {
        return;
    }
    actor->unk_240 = 0;
    x3_unitCommandQueueReset(actor->battleUnit);
    x3_vectorRowsZero(&actor->vectorRows);
    x3_battleActorStateReset(actor, 0);
    if (x3_battleSlotHasUnitHandle(actor->targetSlot) == 0) {
        x3_battleActorStoreAndRefresh(actor, x3_battleActorFirstOpponentSlot(actor));
    }
    x3_battleActorSetPosition(actor, &actor->homePosition);
    x3_battleActorFaceHome(actor, 1);
    x3_battleActorStateSet(actor, 1, 0, 0);
    if (x3_roboCurrentIsEnemy(actor) != 0) {
        motion = actor->battleUnit != 0 ? actor->battleUnit->motionActor : 0;
        staggerSpan = (motion->motionKeys[0]->rangeMax - motion->motionKeys[0]->rangeMin) * ENEMY_STAGGER_RANGE_SHARE;
        staggerOffset = (float)((x3_roboBattleUnitSlot(actor) - ROBO_BATTLE_PLAYER_COUNT) % ENEMY_STAGGER_SLOTS) *
                        ENEMY_STAGGER_FRAMES;
        if (staggerOffset < staggerSpan) {
            motion->frame = motion->motionKeys[0]->rangeMin + staggerOffset;
            /* XenoActor.stateFlags is the start of motion state A, a TiMRState. */
            x3_tiMRStateSetPosition((TiMRState *)&motion->stateFlags, motion->frame);
        }
    }
    actor->targetAlpha = 1.0f;
    actor->alpha = 1.0f;
    x3_battleActorApplyModeFlags(actor, 3);
    x3_battleActorRequestSlotState(actor);
    x3_battleActorFaceHome(actor, 0);
}

/* Turns the home rotation half a turn when the unit faces away (BATTLE_UNIT_FACING_AWAY), then clears that bit. */
void x3_battleActorApplyPendingHalfTurn(BattleActor *actor) {
    BattleUnitSide *unitSide;

    unitSide = actor->battleUnit;
    if (unitSide->targetingFlags & BATTLE_UNIT_FACING_AWAY) {
        actor->homeRotation.vector.y += PI_F;
        unitSide->targetingFlags &= ~BATTLE_UNIT_FACING_AWAY;
    }
}

void x3_battleEpAddClamped(BattleActor *actor, s32 delta);

/* Begins the actor's entry: faces its target, clears targetingFlags bit 0x2000, adds its max EP, clears the commands
 * and publishes the entry records. */
void x3_battleActorBeginEntry(BattleActor *actor) {
    s32 unitFlagsCleared;
    BattleUnitSide *unitSide;
    BattleStats *battleEntry;

    x3_battleActorFaceTargetUnit(actor, 0);
    unitSide = actor->battleUnit;
    actor->delay = 1;
    unitFlagsCleared = unitSide->targetingFlags & ~0x2000;
    unitSide->targetingFlags = unitFlagsCleared;
    battleEntry = ROBO_ACTOR_STATS(actor);
    x3_battleEpAddClamped(actor, battleEntry->maxEp);
    x3_queueClearCommands(actor);
    x3_publishEntryRecords();
    x3_battleEntryInfoFromOwner(actor);
    x3_battleSourceRecordCommitPending(actor);
    x3_battleSourceMarkUnitSlots(actor->targetSlot);
}


/* End of the actor's action (it runs once, not per frame): counts down the running mode's wait, shows the member
 * actors 0 and 1, faces the unit home, sets actorFlags 0x8000 and counts the turn. */
void x3_battleActorEndAction(BattleActor *actor) {
    s32 waitCount;
    struct XenoActor *childActorA;
    struct XenoActor *childActorB;

    if (actor == 0) {
        x3_assertFailed("pRobo", x3_gBattleSourceFile, 0x3BF);
    }
    if (ROBO_ACTOR_STATS(actor)->activeMode > 0) {
        waitCount = actor->modeWaitCount;
        if (waitCount >= 2) {
            actor->modeWaitCount = waitCount - 1;
        } else if (waitCount == 1) {
            x3_roboActorModeEnd(actor);
        }
    }
    x3_soundSlotReleaseCurrent();
    x3_battleActorReleaseWeapon(actor, 3);
    childActorA = actor->members[0];
    if (childActorA != 0) {
        childActorA->drawFlags &= ~ACTOR_STATE_HIDDEN;
    }
    childActorB = actor->members[1];
    if (childActorB != 0) {
        childActorB->drawFlags &= ~ACTOR_STATE_HIDDEN;
    }
    x3_battleActorFaceHome(actor, 0);
    x3_battleSourceRecordClearSlots(actor);
    actor->actorFlags |= 0x8000;
    x3_publishEntryRecords();
    actor->turnCount += 1;
}

const char x3_gBattleMountDebugFormat[16] = "%s MOUNT:%d";

const char x3_gBattleRweaponAssertMessage[40] = "RWEAPON(pParent,nActorIndex) == NULL";

/* JP: リソース取得に失敗 %s biw:0x%X
 * EN: Resource acquisition failed %s biw:0x%X */
const char x3_gBattleBiwResourceFailedFormat[32] =
    "\245\352\245\275\241\274\245\271\274\350\306\300\244\313\274\272\307\324 %s biw:0x%X";

/* JP: PXYが見つかりません biw:0x%X
 * EN: PXY not found biw:0x%X */
const char x3_gBattleBiwPxyNotFoundFormat[32] =
    "PXY\244\254\270\253\244\304\244\253\244\352\244\336\244\273\244\363 biw:0x%X";

/* JP: TXYが見つかりません biw:0x%X
 * EN: TXY not found biw:0x%X */
const char x3_gBattleBiwTxyNotFoundFormat[32] =
    "TXY\244\254\270\253\244\304\244\253\244\352\244\336\244\273\244\363 biw:0x%X";

/* JP: XHRが見つかりません biw:0x%X
 * EN: XHR not found biw:0x%X */
const char x3_gBattleBiwXhrNotFoundFormat[32] =
    "XHR\244\254\270\253\244\304\244\253\244\352\244\336\244\273\244\363 biw:0x%X";

/* JP: EPFが見つかりません biw:0x%X
 * EN: EPF not found biw:0x%X */
const char x3_gBattleBiwEpfNotFoundFormat[32] =
    "EPF\244\254\270\253\244\304\244\253\244\352\244\336\244\273\244\363 biw:0x%X";

const char x3_gBattleXapExt1AssertMessage[32] = "pAct->rsrc[XAct_Rsrc_XAP_Ext1]";

/* JP: XAPが見つかりません biw:0x%X
 * EN: XAP not found biw:0x%X */
const char x3_gBattleBiwXapNotFoundFormat[32] =
    "XAP\244\254\270\253\244\304\244\253\244\352\244\336\244\273\244\363 biw:0x%X";


/* Checks the countdown status (stat 0x4000) of the actor at the end of its turn: when it is positive the countdown line
 * is shown, and at value 1 the countdown ends and takes COUNTDOWN_HP_PERCENT of the
 * unit's max HP. Returns whether the status was set. */
s32 x3_battleActorCountdownCheck(BattleActor *actor) {
    BattleStats *battleEntry;
    s32 countdownValue;
    s32 scaledAmount;
    s32 started;
    BattleUnitSide *unitSide;
    void *targetRoboUnit;
    const char *countdownText;

    started = 0;
    countdownValue = x3_calcStatGet(actor->battleUnit, 0, 0x4000);
    if (countdownValue > 0) {
        x3_entryTeardown();
        x3_roboEffectsCleanup(1);
        x3_battleActorApplyModeFlags(actor, 3);
        x3_battleActorSetPosition(actor, &actor->homePosition);
        x3_battleActorFaceHome(actor, 1);
        targetRoboUnit = x3_roboBattleUnitGet(actor->targetSlot, x3_gBattleSourceFile, 0x3F6);
        x3_battleCameraShotSet(0x10, actor, targetRoboUnit);
        countdownText = x3_stringTableEntryGet(countdownValue + 0x32);
        x3_battleEntryStartDefault(countdownText);
        if (countdownValue == 1) {
            x3_battleActorStateSet(actor, 0x1E, 0, 0);
            x3_seStartDefaultVoice(0x29);
            x3_battleActorSpawnEvent(actor, actor, ROBO_EFFECT_CATEGORY, 0xD);
            unitSide = actor->battleUnit;
            battleEntry = ROBO_ACTOR_STATS(actor);
            scaledAmount = (battleEntry->maxHp * COUNTDOWN_HP_PERCENT) / 100;
            if (x3_cheat_no_damage() && actor->battleKey > 0 && actor->battleKey < BATTLE_UNIT_COUNT) {
                scaledAmount = 0;
            }
            x3_calcHp(unitSide, -scaledAmount);
            x3_publishEntryRecords();
            if (scaledAmount > 0) {
                x3_battleUnitSubmitQueuedValue(actor, scaledAmount, 1);
            }
            x3_battleActorPostStartEvent(actor);
        } else {
            x3_battleActorStateSet(actor, 1, 0, 0);
        }
        started = 1;
        x3_battleActorRequestSlotState(actor);
    }
    x3_calcStatTurn(actor->battleUnit);
    return started;
}

/* True when the current mode is 1 or 2, or the actor is not below height 0.4. */
s32 x3_battleActorIsReady(BattleActor *actor) {
    s32 isReady;
    RoboBattleState *battleState;

    battleState = x3_roboBattleStateBlockGet();
    isReady = x3_roboMapIsAirField(battleState);
    if ((isReady != 0) || !(actor->position.y < 0.4f)) {
        isReady = 1;
    }
    return isReady;
}

void x3_xenoActorSetMotionStateBit80(struct XenoActor *actor);
int x3_XenoActorAttachChildToJoint(XenoActor *actor, XenoActor *child, int jointId);

/* Builds the weapon motion actor of one slot from the weapon chr model and its payload sections (slot 3 uses the fixed
 * payload at 0x00A19000) and stores it in members[slot]. */
void x3_roboActorMountWeapon(BattleActor *actor, s32 slot) {
    XenoActor *weaponMotionActor;
    BattleUnit *battleUnit;
    BattleStats *jointStats;
    BattleStats *weaponStats;
    XenoActor *unitMotion;
    XcPayloadLinks *payloadBlock;
    XcPayloadLinks *payload;
    s16 jointId;
    s16 weaponId;
    s32 altTexBase;
    void *chrResource;
    s32 payloadFound;
    void *firstSectionAddress;
    void *secondSectionAddress;
    void *thirdSectionAddress;
    void *entrySectionAddress;
    void *xapSectionAddress;
    s32 drawFlags;

    weaponMotionActor = x3_XenoActorAlloc();
    battleUnit = actor->battleUnit;
    jointStats = 0;
    if (battleUnit != 0) {
        jointStats = battleUnit->stats;
    }
    jointId = jointStats->joints[slot];
    weaponStats = battleUnit != 0 ? battleUnit->stats : 0;
    weaponId = weaponStats->weapons[slot];
    x3_debugLogSourcePosition(x3_gBattleSourceFile, 0x42A, x3_gBattleMountDebugFormat, actor->name, slot);
    if (actor->members[slot] != 0) {
        x3_assertFailed(x3_gBattleRweaponAssertMessage, x3_gBattleSourceFile, 0x42B);
    }
    if (slot == 3) {
        payloadFound = x3_xcLocatePayload(&payloadBlock, x3_memWindowAt(X3_WIN_ACTION_TEMPLATE));
    } else {
        altTexBase = x3_weaponModelFileKeyGet(weaponId);
        chrResource = x3_RgDispModelFindByName(altTexBase);
        if (chrResource == 0) {
            x3_assertFailedWithFormat(x3_gBattleImageTypeName, x3_gBattleSourceFile, 0x435, x3_gBattleBiwResourceFailedFormat,
                                   actor->name, weaponId);
        }
        payloadFound = x3_xcLocatePayload(&payloadBlock, chrResource);
    }
    if (payloadFound == 0) {
        x3_assertFailed(x3_gBattlePayloadAssert, x3_gBattleSourceFile, 0x43A);
    }
    payload = payloadBlock;
    if (payload->firstPresent != 0) {
        firstSectionAddress = (u8 *)payload + payload->firstOffset;
    } else {
        firstSectionAddress = 0;
    }
    weaponMotionActor->rsrc[XAct_Rsrc_MDL] = firstSectionAddress;
    if (payload->secondPresent != 0) {
        secondSectionAddress = (u8 *)payload + payload->secondOffset;
    } else {
        secondSectionAddress = 0;
    }
    weaponMotionActor->rsrc[XAct_Rsrc_TEX] = secondSectionAddress;
    if (payload->thirdPresent != 0) {
        thirdSectionAddress = (u8 *)payload + payload->thirdOffset;
    } else {
        thirdSectionAddress = 0;
    }
    weaponMotionActor->rsrc[XAct_Rsrc_XHR] = thirdSectionAddress;
    if (payload->fourthPresent != 0) {
        entrySectionAddress = (u8 *)payload + payload->fourthOffset;
    } else {
        entrySectionAddress = 0;
    }
    weaponMotionActor->rsrc[XAct_Rsrc_EntryTableC] = entrySectionAddress;
    if (weaponMotionActor->rsrc[XAct_Rsrc_MDL] == 0) {
        x3_assertFailedWithFormat(x3_gBattleMdlAssertMessage, x3_gBattleSourceFile, 0x441, x3_gBattleBiwPxyNotFoundFormat,
                               weaponId);
    }
    if (weaponMotionActor->rsrc[XAct_Rsrc_TEX] == 0) {
        x3_assertFailedWithFormat(x3_gBattleTexAssertMessage, x3_gBattleSourceFile, 0x442, x3_gBattleBiwTxyNotFoundFormat,
                               weaponId);
    }
    if (weaponMotionActor->rsrc[XAct_Rsrc_XHR] == 0) {
        x3_assertWarnFormatted(x3_gBattleXhrAssertMessage, x3_gBattleSourceFile, 0x443, x3_gBattleBiwXhrNotFoundFormat, weaponId);
    }
    if (weaponMotionActor->rsrc[XAct_Rsrc_EntryTableC] == 0) {
        x3_assertWarnFormatted(x3_gBattleEpfAssertMessage, x3_gBattleSourceFile, 0x444, x3_gBattleBiwEpfNotFoundFormat, weaponId);
    }
    payload = payloadBlock;
    if (slot == 3) {
        weaponMotionActor->rsrc[XAct_Rsrc_XAP] = 0;
        unitMotion = 0;
        if (actor->battleUnit != 0) {
            unitMotion = actor->battleUnit->motionActor;
        }
        weaponMotionActor->rsrc[XAct_Rsrc_5] = unitMotion->rsrc[XAct_Rsrc_5];
        if (weaponMotionActor->rsrc[XAct_Rsrc_5] == 0) {
            x3_assertWarnFormatted(x3_gBattleXapExt1AssertMessage, x3_gBattleSourceFile, 0x44A, x3_gBattleBiwXapNotFoundFormat,
                                weaponId);
        }
    } else {
        if (payload->fifthPresent != 0) {
            xapSectionAddress = (u8 *)payload + payload->fifthOffset;
        } else {
            xapSectionAddress = 0;
        }
        weaponMotionActor->rsrc[XAct_Rsrc_XAP] = xapSectionAddress;
        weaponMotionActor->rsrc[XAct_Rsrc_5] = 0;
        if (xapSectionAddress == 0) {
            x3_assertWarnFormatted(x3_gBattleXapAssertMessage, x3_gBattleSourceFile, 0x44E, x3_gBattleBiwXapNotFoundFormat,
                                weaponId);
        }
    }
    x3_XenoActorRebuildBuffers(weaponMotionActor);
    x3_xenoActorSetMotionStateBit80(weaponMotionActor);
    weaponMotionActor->shadowKind = 0;
    drawFlags = weaponMotionActor->drawFlags & ~4;
    weaponMotionActor->unmodeled_0a0 = 0.5f;
    weaponMotionActor->drawFlags = drawFlags;
    actor->members[slot] = weaponMotionActor;
    x3_XenoActorAttachChildToJoint(actor->battleUnit != 0 ? actor->battleUnit->motionActor : 0,
                                actor->members[slot], jointId);
}

/* The unit's motion actor, or 0 while the actor has no unit. */
static inline struct XenoActor *battleActorMotionActor(BattleActor *actor) {
    return actor->battleUnit != 0 ? actor->battleUnit->motionActor : 0;
}

int x3_XenoActorReleaseChild(XenoActor *parent, XenoActor *child);

/* Releases the weapon member at weaponIndex (0 to WPN_EQU_MAX - 1). */
void x3_battleActorReleaseWeapon(BattleActor *actor, s32 weaponIndex) {
    if (weaponIndex < 0 || weaponIndex >= WPN_EQU_MAX) {
        x3_assertFailed("0 <= nActorIndex && nActorIndex < WPN_EQU_MAX", x3_gBattleSourceFile, 0x466);
    }
    if (actor->members[weaponIndex] != 0) {
        x3_XenoActorReleaseChild(battleActorMotionActor(actor), actor->members[weaponIndex]);
        x3_XenoActorRelease(actor->members[weaponIndex]);
        actor->members[weaponIndex] = 0;
    }
}

/* Ends the dispatch mode, hides the motion actor and resets the actor's events. The flags are
 * written as two accessor reads: `|= ACTOR_STATE_HIDDEN` evaluates the accessor once (29 words instead of 33). */
void x3_battleActorHide(BattleActor *actor) {
    if (actor->battleUnit != 0 && actor->battleUnit->motionActor != 0) {
        x3_battleActorFaceHome(actor, 0);
        battleActorMotionActor(actor)->drawFlags = battleActorMotionActor(actor)->drawFlags | ACTOR_STATE_HIDDEN;
        x3_roboModeEffectRelease(actor);
        x3_battleActorPostResetEvents(actor);
    }
}

/* Applies the mode flags: bit 2 re-spawns the mode effect (event 0x15) when the unit's activeMode is positive; bit 1
 * spawns the status effects; the motion actor is shown. */
void x3_battleActorApplyModeFlags(BattleActor *actor, s32 actionFlags) {
    BattleUnitSide *checkedUnitSide;
    BattleUnitSide *unitSide;
    struct XenoActor *unitActor;
    struct XenoActor *checkedUnitActor;

    unitSide = actor->battleUnit;
    if ((unitSide != 0) && (unitSide->motionActor != 0)) {
        if (actionFlags & 2) {
            if (unitSide->stats->activeMode > 0) {
                x3_roboModeEffectRelease(actor);
                actor->modeSefHandle = x3_battleActorSpawnEvent(actor, 0, ROBO_EFFECT_CATEGORY, 0x15);
            }
        }
        if ((actionFlags & 1) != 0) {
            x3_battleActorSpawnStatusEffects(actor);
        }
        checkedUnitActor = 0;
        checkedUnitSide = actor->battleUnit;
        actor->targetAlpha = 1.0f;
        actor->alpha = 1.0f;
        if (checkedUnitSide != 0) {
            checkedUnitActor = checkedUnitSide->motionActor;
        }
        unitActor = 0;
        if (checkedUnitSide != 0) {
            unitActor = checkedUnitSide->motionActor;
        }
        checkedUnitActor->drawFlags = unitActor->drawFlags & ~ACTOR_STATE_HIDDEN;
    }
}

/* Clears the shadow ratio, releases the mode effect and posts the reset events. */
void x3_battleActorReset(BattleActor *actor) {
    actor->targetAlpha = 0;
    x3_roboModeEffectRelease(actor);
    x3_battleActorPostResetEvents(actor);
}

extern const char x3_gBattlePayloadAssert[];

/* Action model payload buffer handed to xcLocatePayload (PS2 0x00980000). */
#define BATTLE_PAYLOAD_ADDRESS x3_memWindowAt(X3_WIN_ACTION_MODEL)

/* the assert's format: no extended motion, with the BIC key and name */
/* Applies the action entry's weapon data to the actor and attaches the sections of the fixed payload: the first is
 * the extended motion, the second the result data, the third is the extended sound.
 * extMotion and resultData are pointers: stored as ints the function differs by 17 words, because the next section's
 * load cannot move above the store. */
void x3_battleActorAttachActionPayload(BattleActor *actor, s32 actionNumber) {
    CombatCommand *actionEntry;
    EquipRecord *weapon;
    s32 templateNo;
    XcPayloadLinks *payloadLinks;
    u8 *extSound;

    actionEntry = x3_battleSpecialEntryGet(actionNumber);
    templateNo = actionEntry->templateId;
    if (templateNo != 0) {
        ROBO_ACTOR_STATS(actor)->weapons[3] = templateNo;
        weapon = x3_battleWeaponEntryGet(templateNo);
        ROBO_ACTOR_STATS(actor)->joints[3] = weapon->joint;
    }
    if (x3_xcLocatePayload(&payloadLinks, BATTLE_PAYLOAD_ADDRESS) == 0) {
        x3_assertFailed(x3_gBattlePayloadAssert, x3_gBattleSourceFile, 0x4B6);
    }
    actor->extEffect = payloadLinks->secondPresent != 0 ? (u8 *)payloadLinks + payloadLinks->secondOffset : 0;
    actor->extMotion = payloadLinks->firstPresent != 0 ? (u8 *)payloadLinks + payloadLinks->firstOffset : 0;
    extSound = payloadLinks->thirdPresent != 0 ? (u8 *)payloadLinks + payloadLinks->thirdOffset : 0;
    if (actor->battleUnit == 0 || actor->battleUnit->motionActor == 0) {
        x3_assertFailed("RACTOR(pRobo)", x3_gBattleSourceFile, 0x4BC);
    }
    if (battleActorMotionActor(actor)->rsrc[XAct_Rsrc_XHR] == 0) {
        /* JP: XHRが無い bic:%d name:%s
         * EN: XHR missing bic:%d name:%s */
        x3_assertFailedWithFormat("RACTOR(pRobo)->rsrc[XAct_Rsrc_XHR]", x3_gBattleSourceFile, 0x4BD,
                               "XHR\244\254\314\265\244\244 bic:%d name:%s", actor->battleKey, actor->name);
    }
    if (actor->extMotion == 0) {
        /* JP: 拡張モーションが無い bic:%d name:%s
         * EN: Extended motion missing bic:%d name:%s */
        x3_assertFailedWithFormat(
            "pRobo->pExtMotion", x3_gBattleSourceFile, 0x4BE,
            "\263\310\304\245\245\342\241\274\245\267\245\347\245\363\244\254\314\265\244\244 bic:%d name:%s",
            actor->battleKey, actor->name);
    }
    if (extSound == 0) {
        /* JP: サウンドが見つかりません
         * EN: Sound not found */
        x3_assertWarnFormatted(
            "pExtSound", x3_gBattleSourceFile, 0x4C1,
            "\245\265\245\246\245\363\245\311\244\254\270\253\244\304\244\253\244\352\244\336\244\273\244\363");
    } else {
        x3_seCurrentBankSet(extSound);
    }
}

extern const char x3_gRoboExtEffectNotFoundFormat[];

/* Hides the member actors 0 and 1, stores the extended motion in the motion actor's rsrc[5] and loads the extended
 * effect (resultData). */
void x3_battleActorFinishEntry(BattleActor *actor) {
    BattleUnitSide *unitSide;
    struct XenoActor *childActorA;
    struct XenoActor *childActorB;
    struct XenoActor *unitActor;

    unitSide = actor->battleUnit;
    unitActor = 0;
    if (unitSide != 0) {
        unitActor = unitSide->motionActor;
    }
    childActorA = actor->members[0];
    unitActor->rsrc[5] = actor->extMotion;
    if (childActorA != 0) {
        childActorA->drawFlags |= ACTOR_STATE_HIDDEN;
    }
    childActorB = actor->members[1];
    if (childActorB != 0) {
        childActorB->drawFlags |= ACTOR_STATE_HIDDEN;
    }
    if (actor->extEffect == 0) {
        x3_assertWarnFormatted("pRobo->pExtEffect", x3_gBattleSourceFile, 0x4DB, x3_gRoboExtEffectNotFoundFormat, actor->name);
    }
    x3_roboExtEffectLoad(actor->extEffect);
}

/* Loads the second section of the fixed payload as the extended (special-move) effect and hands the third to the sound
 * state. */
/* Format text, then four words (0, 1, 2, 3) that no code reads. */
/* JP: %s 必殺技エフェクトが見つかりません
 * EN: %s special-move effect not found */
const char x3_gRoboExtEffectNotFoundFormat[64] =
    "%s "
    "\311\254\273\246\265\273\245\250\245\325\245\247\245\257\245\310\244\254\270\253\244\304\244\253\244\352\244\336"
    "\244\273\244\363\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\001\000\000\000\002\000\000"
    "\000\003";

void x3_roboExtEffectPayloadLoad(void) {
    XcPayloadLinks *payloadLinks;
    u8 *resultSection;
    u8 *soundSection;

    if (x3_xcLocatePayload(&payloadLinks, BATTLE_PAYLOAD_ADDRESS) == 0) {
        x3_assertFailed(x3_gBattlePayloadAssert, x3_gBattleSourceFile, 0x4E9);
    }
    resultSection = payloadLinks->secondPresent != 0 ? (u8 *)payloadLinks + payloadLinks->secondOffset : 0;
    soundSection = payloadLinks->thirdPresent != 0 ? (u8 *)payloadLinks + payloadLinks->thirdOffset : 0;
    x3_roboExtEffectLoad(resultSection);
    if (soundSection != 0) {
        x3_seCurrentBankSet(soundSection);
    }
}


/* Spawns effect event of category on the actor's motion actor; the children are its members 0, 1 and 3, and the target
 * is the target actor's motion actor (or none). Returns the handle. */
struct SefEffectObject *x3_battleActorSpawnEvent(BattleActor *actor, BattleActor *targetActor, s32 category, s32 event) {
    SefSpawnRequest spawnRequest;
    struct XenoActor *motionActor;

    x3_sefRequestInitAttached(&spawnRequest);
    /* The motion actor is read into a local before groupId is stored: calling the accessor in the actor store
     * differs by 2 words, and by 13 with groupId stored first. */
    motionActor = battleActorMotionActor(actor);
    spawnRequest.effectKey = (category << SEF_GROUP_ID_CATEGORY_SHIFT) | event;
    spawnRequest.sourceActor = motionActor;
    spawnRequest.children[0] = actor->members[0];
    spawnRequest.children[1] = actor->members[1];
    spawnRequest.children[2] = actor->members[3];
    if (targetActor != 0) {
        spawnRequest.target = battleActorMotionActor(targetActor);
        spawnRequest.spawnCounter = ROBO_ACTOR_STATS(targetActor)->percent / 2;
    } else {
        spawnRequest.target = 0;
        spawnRequest.spawnCounter = 0;
    }
    return x3_sefSpawnEffectFromRequest(&spawnRequest);
}

void x3_sefReleaseGroupMatches(struct XenoActor *sourceActor, s32 effectKey);

/* Releases the effect group of category and event on the unit's motion actor. */
void x3_battleActorPostEvent(BattleActor *actor, s32 category, s32 event) {
    struct XenoActor *unitActor;
    BattleUnitSide *unitSide;

    unitSide = actor->battleUnit;
    unitActor = 0;
    if (unitSide != 0) {
        unitActor = unitSide->motionActor;
    }
    x3_sefReleaseGroupMatches(unitActor, (category << SEF_GROUP_ID_CATEGORY_SHIFT) | event);
}

#define STATUS_EFFECT_BITS0_COUNT 6
#define STATUS_EFFECT_BITS1_COUNT 5

/* Starts the status effects of the unit: one for the first set bit of each table, and one for bit 0x4000. */
void x3_battleActorSpawnStatusEffects(BattleActor *actor) {
    s32 i;

    for (i = 0; i < STATUS_EFFECT_BITS0_COUNT; i++) {
        if (x3_calcStatGet(actor->battleUnit, 0, x3_gStatusEffectBits0[i]) != 0) {
            x3_battleActorSpawnEvent(actor, actor, ROBO_EFFECT_CATEGORY, ROBO_EFFECT_STATUS_GROUP0);
            break;
        }
    }
    if (x3_calcStatGet(actor->battleUnit, 0, 0x4000) != 0) {
        x3_battleActorSpawnEvent(actor, actor, ROBO_EFFECT_CATEGORY, ROBO_EFFECT_STATUS_BIT_4000);
    }
    for (i = 0; i < STATUS_EFFECT_BITS1_COUNT; i++) {
        if (x3_calcStatGet(actor->battleUnit, 1, x3_gStatusEffectBits1[i]) != 0) {
            x3_battleActorSpawnEvent(actor, actor, ROBO_EFFECT_CATEGORY, ROBO_EFFECT_STATUS_GROUP1);
            break;
        }
    }
}


/* Posts the status events 0x1C, 0x1D and 0x1A. */
void x3_battleActorPostResetEvents(BattleActor *actor) {
    x3_battleActorPostEvent(actor, ROBO_EFFECT_CATEGORY, ROBO_EFFECT_STATUS_GROUP0);
    x3_battleActorPostEvent(actor, ROBO_EFFECT_CATEGORY, ROBO_EFFECT_STATUS_GROUP1);
    x3_battleActorPostEvent(actor, ROBO_EFFECT_CATEGORY, ROBO_EFFECT_STATUS_BIT_4000);
}

/* Posts the start event (0x1A). */
void x3_battleActorPostStartEvent(BattleActor *actor) {
    x3_battleActorPostEvent(actor, ROBO_EFFECT_CATEGORY, ROBO_EFFECT_STATUS_BIT_4000);
}

/* Posts the end event (0x1C). */
void x3_battleActorPostEndEvent(BattleActor *actor) {
    x3_battleActorPostEvent(actor, ROBO_EFFECT_CATEGORY, ROBO_EFFECT_STATUS_GROUP0);
}

/* Starts sound soundNumber of the actor's unit. */
void x3_battleActorSoundStart(BattleActor *actor, s32 soundNumber) {
    x3_unitSoundSlotStart(actor->battleUnit, soundNumber);
}

/* Plays voice 0x25 for command sound code 0x62; any other command records its sound. */
void x3_battleActorHandleCommand(BattleActor *actor, CombatCommand *command) {
    if (command->soundCode == 0x62) {
        x3_seStartDefaultVoice(0x25);
        return;
    }
    x3_unitSoundStartRecord(actor->battleUnit, command);
}
