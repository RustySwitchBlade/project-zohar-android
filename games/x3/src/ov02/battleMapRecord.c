#include "common.h"
#include "main/filter.h"
#include "ov02/battleMapRecords.h"
#include "ov02/unit_side_table.h"
#include "ov02/batNativesMapLook.h"
#include "ov02/scene_load.h"
#include "ov02/battleMapRecord.h"
#include "ov02/boost_gauge.h"
#include "x3_battle_tools.h"
#include "x3_cheats.h"
#include "x3_frame.h"
#include "shared.h"
#include "main/gameLoop.h"
#include "main/control_entry.h"

unsigned short x3_xglSRand(void);
#include "main/undulate.h"
#include "main/xenoActor.h"
#include "main/xgl_2.h"
#include "main/nml_model_set.h"
#include "main/xgl_studio.h"
#include "main/xgl_thread.h"

struct XenoActor;

struct XenoActor *x3_XenoActorAlloc(void);

struct BattleMapRecord;

/*
 * gBattleMapActive is the one-entry table of battle map record (BattleMapRecord) pointers and gBattleMapActiveCount its
 * count: battleMapActiveInsert fills the entry and bumps the count, battleMapActiveRemove clears it and drops the
 * count.
 */
static struct BattleMapRecord *gBattleMapActive;
static int gBattleMapActiveCount;
struct BattleMapRecord *x3_battleMapRecordInit(s32 initArgument);
void monsSlotEmptyUpdate(void);
int x3_battleMapActiveInsert(struct BattleMapRecord *mapRecord);

static s32 gBattleSceneFrameCount;

void x3_battleSceneFrameCountReset(void) {
    gBattleSceneFrameCount = 0;
}

static s32 gBattleSceneLoopState;
void x3_pxySetFieldMode(s32 enabled);
void x3_pxyEnableFlag8(void);
void x3_sbRunThreads(void);
void x3_XenoActorDoit(void);
void x3_sefFrameUpdate(void);
void x3_battleCameraUpdate(void);
void x3_XenoActorDisp(void);
void x3_sceneFrameUpdate(void);

/*
 * PORT: a frame that holds no start of a logic frame draws the battle again as the logic frame
 * before it left it, with no time gone by (x3_StepDrawRun): the cameras and the actors at the
 * part of the logic frame that the picture shows, the settings of the model library's frame that
 * the logic frame gave, and in the render step what the logic frame's hooks and text drew.
 */
static void battleSceneDrawRun(void) {
    x3_StepDrawRun = 1;
    x3_StepShown = x3_StepReached;
    x3_xglStudioStepShow(x3_StepReached);
    x3_pxyFrameSettingsAgain();
    x3_XenoActorDrawAgainBegin();
    x3_XenoActorDisp();
    x3_sefFrameUpdate();
    x3_xglSleepFrame();
    x3_StepDrawRun = 0;
}

/* The battle scene loop: runs the per-frame updates until the soft reset is pressed or battleSceneIsDone says the
 * scene is over. Each frame that runs counts into gBattleSceneFrameCount.
 *
 * PORT: a frame shorter than a logic frame advances in pieces (zstep.h). The battle runs its logic frame on the
 * piece that starts one, and a frame that holds no start of a logic frame runs the battle's draw code again
 * (battleSceneDrawRun). */
void x3_battleSceneLoop(void) {
    gBattleSceneLoopState = 0;
    for (;;) {
        if (!x3_GameStepFrameBegin()) {
            battleSceneDrawRun();
            continue;
        }
        x3_StepShown = x3_StepReached;
        if (x3_battleSoftResetPressed() != 0) {
            break;
        }
        x3_pxySetFieldMode(1);
        x3_pxyEnableFlag8();
        x3_battleMapColorApply();
        if (x3_battleSceneSkipFrameHook() == 0) {
            x3_sbRunThreads();
            x3_battleRunUpdateAll();
            x3_slotSetAllPaused(0);
            x3_XenoActorDoit();
            x3_sefFrameUpdate();
            x3_battleCameraUpdate();
            /* PORT: keep the model library's pre-draw frame settings before XenoActorDisp so per-actor
             * drawFlags bits are not leaked into the start of draw runs. */
            if (zstep_active()) {
                x3_pxyFrameSettingsKeep();
            }
            /* PORT: keep and apply the picture camera before XenoActorDisp so model/map culling matches
             * the camera pxyFlush draws with, and notify the renderer on camera cuts. */
            x3_xglStudioStepKeep(x3_xglStepLogicFrame());
            if (x3_xglStudioStepCut(0)) {
                x3_frame_camera_cut();
            }
            x3_xglStudioStepShow(x3_StepReached);
            x3_XenoActorDisp();
            x3_sceneFrameUpdate();
            /* PORT: the battle tools' frame (Boost stock switch, effect probe). */
            x3_battle_tools_frame();
            if (x3_cheat_max_boost()) {
                struct BoostGauge *gauge = x3_boostGaugeAt(0);
                if (gauge != 0) {
                    gauge->stock = gauge->maxStock;
                    gauge->progress = 0;
                }
            }
            if (x3_battleSceneIsDone() != 0) {
                break;
            }
            gBattleSceneFrameCount++;
        }
        x3_xglSleepFrame();
    }
    x3_xglStudioStepRestore();
    x3_StepShown = 1.0f;
}

#include "main/pad_data.h"

/* 1 when START is pressed and every bit of PAD_SOFT_RESET_HELD is held (this also sets gSoftResetPressed and the
 * gameAbortRequest flag); 0 otherwise. */
extern s32 x3_gSoftResetPressed;
s32 x3_battleSoftResetPressed(void) {
    s32 mask;

    if (x3_PadData[0].pressed & PAD_START) {
        mask = PAD_SOFT_RESET_HELD;
        if ((x3_PadData[0].directionHeld & mask) == mask) {
            x3_gameAbortRequest();
            x3_gSoftResetPressed = 1;
            return 1;
        }
    }
    return 0;
}

/* Always returns 0, so battleSceneLoop runs its frame updates on every pass (a null frame-skip hook). */
s32 x3_battleSceneSkipFrameHook(void) {
    return 0;
}

s32 x3_battleSceneFrameCountGet(void) {
    return gBattleSceneFrameCount;
}

static DoublewordVector4 gBattleMapColor;

/* Resets the map colour to white (1.0 in all four components) and empties the active map record table. */
void x3_battleMapReset(void) {
    gBattleMapColor.vector.x = gBattleMapColor.vector.y = gBattleMapColor.vector.z = gBattleMapColor.vector.w = 1.0f;
    gBattleMapActive = 0;
    gBattleMapActiveCount = 0;
}

/* Stores the two doublewords of color as the map colour (the mapColor native). */
void x3_battleMapColorStore(DoublewordVector4 *color) {
    gBattleMapColor.words[0] = color->words[0];
    gBattleMapColor.words[1] = color->words[1];
}

void x3_pxySetColorScale(void *);

/* Applies the map colour as the colour scale of the draw path. */
void x3_battleMapColorApply(void) {
    x3_pxySetColorScale(&gBattleMapColor);
}

/*
 * battleMapRecordCreate: makes a new battle map record (BattleMapRecord, the model of the battle map, not a monster)
 * with battleMapRecordInit and inserts it with battleMapActiveInsert. Returns the record, or 0 when battleMapRecordInit
 * fails. Callers: battleStreamOpen, battleStepOpenHandles.
 */
struct BattleMapRecord *x3_battleMapRecordCreate(s32 initArgument) {
    struct BattleMapRecord *mapRecord;

    mapRecord = x3_battleMapRecordInit(initArgument);
    if (mapRecord != 0) {
        x3_battleMapActiveInsert(mapRecord);
    }
    return mapRecord;
}

void x3_battleMapAllocActor(struct BattleMapRecord *mapRecord);

/* Claims a free map record, stores initArgument and clears its callback and init words, then allocates its actor.
 * Returns 0 when no record is free. */
struct BattleMapRecord *x3_battleMapRecordInit(s32 initArgument) {
    struct BattleMapRecord *mapRecord;

    mapRecord = (BattleMapRecord *)x3_battleMapRecordClaim();
    if (mapRecord == 0) {
        return mapRecord;
    }
    mapRecord->initArgument = initArgument;
    mapRecord->callback = 0;
    mapRecord->draw = 0;
    mapRecord->initWord0C = 0;
    x3_battleMapAllocActor(mapRecord);
    return mapRecord;
}

struct XenoActor *x3_XenoActorAlloc(void);

/* Allocates the actor of a map record (the model of the battle map), starts it hidden, puts it at the origin and sets
 * its rotation.y from batMapAngleGet. */
void x3_battleMapAllocActor(struct BattleMapRecord *mapRecord) {
    struct XenoActor *actor = x3_XenoActorAlloc();

    mapRecord->actor = actor;
    actor->drawFlags |= ACTOR_STATE_HIDDEN;
    actor->position.x = actor->position.y = actor->position.z = 0.0f;
    actor->rotation.y = x3_batMapAngleGet();
}

void x3_XenoActorRelease(struct XenoActor *actor);
int x3_battleMapActiveRemove(struct BattleMapRecord *slot);

/* Releases the record's slot and its actor, then removes the record from the active table (returns that result). */
int x3_battleMapRelease(struct BattleMapRecord *mapRecord) {
    x3_battleMapRecordRelease(mapRecord);
    x3_XenoActorRelease(mapRecord->actor);
    return x3_battleMapActiveRemove(mapRecord);
}

/* Clears ACTOR_STATE_HIDDEN in the actor's draw flags. */
void x3_battleMapShowActor(struct BattleMapRecord *mapRecord) {
    struct XenoActor *actor;

    actor = mapRecord->actor;
    actor->drawFlags &= ~ACTOR_STATE_HIDDEN;
}

/* Sets ACTOR_STATE_HIDDEN in the actor's draw flags. */
void x3_battleMapHideActor(struct BattleMapRecord *mapRecord) {
    struct XenoActor *actor;

    actor = mapRecord->actor;
    actor->drawFlags |= ACTOR_STATE_HIDDEN;
}

/* gBattleMapNumber: the map number of the battle, set and read by battleMapNumberSet and battleMapNumberGet;
 * battleMapRecordCreate(battleMapNumberGet()) creates the map record with it. */
extern s32 x3_gBattleMapNumber;

void x3_battleMapNumberSet(s32 newMapNumber) {
    x3_gBattleMapNumber = newMapNumber;
}

s32 x3_battleMapNumberGet(void) {
    return x3_gBattleMapNumber;
}

/* Stores the address of gBattleMapActive in activeSlotsOut and returns 1. */
int x3_battleMapActiveGet(struct BattleMapRecord ***activeSlotsOut) {
    *activeSlotsOut = &gBattleMapActive;
    return 1;
}

/* Stores the map record in the active table when its entry is free; returns 1 when it did, 0 when the entry is taken.
 */
int x3_battleMapActiveInsert(struct BattleMapRecord *mapRecord) {
    /* kept: the pointer locals decide the emitted order (the direct global form is NOTSTRICT). */
    struct BattleMapRecord **activeSlot = &gBattleMapActive;
    int *activeSlotCount = &gBattleMapActiveCount;

    if (*activeSlot == 0) {
        *activeSlot = mapRecord;
        *activeSlotCount = *activeSlotCount + 1;
        return 1;
    }
    return 0;
}

/* Empties the active table entry when it holds the map record; returns 1 when it did, 0 otherwise. */
int x3_battleMapActiveRemove(struct BattleMapRecord *mapRecord) {
    struct BattleMapRecord **activeSlot = &gBattleMapActive;
    int *activeSlotCount = &gBattleMapActiveCount;

    if (*activeSlot == mapRecord) {
        *activeSlot = 0;
        *activeSlotCount = *activeSlotCount - 1;
        return 1;
    }
    return 0;
}

/* rnd: uniform integer in 0..upperBound. The same name and signature are extern in the other battle-overlay TUs and in
 * X1. */
int x3_rnd(int upperBound) {
    return x3_xglSRand() % (upperBound + 1);
}

/* battleRollPercent: 1 with probability percent/100 (rnd(99) + 1 is 1..100). */
int x3_battleRollPercent(int percent) {
    if (percent < x3_rnd(99) + 1) {
        return 0;
    }
    return 1;
}

/* .data: gBattleMapNumber (the map number), the only initialized object of this file. */
s32 x3_gBattleMapNumber = 1;

/* .bss: the uninitialized data of this file, in address order. */
static s32 gBattleSceneFrameCount;
static s32 gBattleSceneLoopState;
static struct BattleMapRecord *gBattleMapActive;
static int gBattleMapActiveCount;
static DoublewordVector4 gBattleMapColor;
