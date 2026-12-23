/*
 * OV02 original TU 75: 0x00aa6348..0x00aa6518 (4 functions)
 */
#include "common.h"
#include "main/battle_shared.h"
#include "ov02/robo.h"
#include "ov02/kmisc.h"
#include "x3_cheats.h"

typedef int s32;

/* Advances the actor's move script when its unit has a motion actor (the unit's motionActor is not null). */
void x3_battleActorAdvanceMoveScript(BattleActor *actor) {
    BattleUnitSide *owner;

    owner = actor->battleUnit;
    if (owner == 0) {
        return;
    }
    if (owner->motionActor == 0) {
        return;
    }
    x3_moveScriptAdvance(&actor->moveScript, x3_xglCameraGetFrameStep());
}

void x3_unitSetCommandUnitIndex(BattleActor *actor, s32 commandArg);

/* Stores the actor's unit index and hands it to unitSetCommandUnitIndex (ov02/robo_history). */
void x3_battleActorStoreAndRefresh(BattleActor *actor, s32 storedValue) {
    actor->targetSlot = storedValue;
    x3_unitSetCommandUnitIndex(actor, storedValue);
}

/* Adds delta to the actor's hp (BattleStats.hp of its unit). A result below 0 becomes 0; a result above maxHp
 * becomes maxHp. */
void x3_battleHpAddClamped(BattleActor *actor, s32 delta) {
    BattleUnitSide *owner;
    BattleStats *hpStoreStats;
    BattleStats *hpReadStats;
    BattleStats *resultStats;
    BattleStats *hpZeroStats;
    BattleStats *hpMaxCheckStats;
    BattleStats *hpCheckStats;
    BattleStats *capStoreStats;
    BattleStats *hpMaxSourceStats;

    if (delta < 0 && x3_cheat_no_damage() && actor != 0 && actor->battleKey > 0 &&
        actor->battleKey < BATTLE_UNIT_COUNT) {
        return;
    }
    owner = actor->battleUnit;
    hpStoreStats = 0;
    if (owner != 0) {
        hpStoreStats = owner->stats;
    }
    hpReadStats = 0;
    if (owner != 0) {
        hpReadStats = owner->stats;
    }
    resultStats = 0;
    hpStoreStats->hp = hpReadStats->hp + delta;
    if (owner != 0) {
        resultStats = owner->stats;
    }
    if (resultStats->hp < 0) {
        hpZeroStats = 0;
        if (owner != 0) {
            hpZeroStats = owner->stats;
        }
        hpZeroStats->hp = 0;
        return;
    }
    hpMaxCheckStats = 0;
    if (owner != 0) {
        hpMaxCheckStats = owner->stats;
    }
    hpCheckStats = 0;
    if (owner != 0) {
        hpCheckStats = owner->stats;
    }
    if (hpMaxCheckStats->maxHp < hpCheckStats->hp) {
        capStoreStats = 0;
        if (owner != 0) {
            capStoreStats = owner->stats;
        }
        hpMaxSourceStats = 0;
        if (owner != 0) {
            hpMaxSourceStats = owner->stats;
        }
        capStoreStats->hp = hpMaxSourceStats->maxHp;
    }
}

/* Adds delta to the actor's ep (BattleStats.ep of its unit). A result below 0 becomes 0; a result above maxEp
 * becomes maxEp. */
void x3_battleEpAddClamped(BattleActor *actor, s32 delta) {
    BattleUnitSide *owner;
    BattleStats *epStoreStats;
    BattleStats *epReadStats;
    BattleStats *resultStats;
    BattleStats *epZeroStats;
    BattleStats *epMaxCheckStats;
    BattleStats *epCheckStats;
    BattleStats *capStoreStats;
    BattleStats *epMaxSourceStats;

    if (delta < 0 && x3_cheat_infinite_ep() && actor != 0 && actor->battleKey > 0 &&
        actor->battleKey < BATTLE_UNIT_COUNT) {
        return;
    }
    owner = actor->battleUnit;
    epStoreStats = 0;
    if (owner != 0) {
        epStoreStats = owner->stats;
    }
    epReadStats = 0;
    if (owner != 0) {
        epReadStats = owner->stats;
    }
    resultStats = 0;
    epStoreStats->ep = epReadStats->ep + delta;
    if (owner != 0) {
        resultStats = owner->stats;
    }
    if (resultStats->ep < 0) {
        epZeroStats = 0;
        if (owner != 0) {
            epZeroStats = owner->stats;
        }
        epZeroStats->ep = 0;
        return;
    }
    epMaxCheckStats = 0;
    if (owner != 0) {
        epMaxCheckStats = owner->stats;
    }
    epCheckStats = 0;
    if (owner != 0) {
        epCheckStats = owner->stats;
    }
    if (epMaxCheckStats->maxEp < epCheckStats->ep) {
        capStoreStats = 0;
        if (owner != 0) {
            capStoreStats = owner->stats;
        }
        epMaxSourceStats = 0;
        if (owner != 0) {
            epMaxSourceStats = owner->stats;
        }
        capStoreStats->ep = epMaxSourceStats->maxEp;
    }
}
