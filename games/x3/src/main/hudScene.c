#include "common.h"
#include "main/helpLine.h"
#include "main/keyGuide.h"
#include "main/hudSceneStorage.h"
#include "main/hudSequence.h"
#include "ov02/data_vpad.h"
#include "main/sceneStateLayout.h"


typedef int s32;
s32 x3_battleHudBenchOpen(void);
#include "main/hudPanels.h"
#include "main/hudSceneCalls.h"
#include "main/selectPanel.h"
#include "main/step_loop.h"
#include "main/xgl_render.h"
#include "main/xgl_thread.h"
#include "main/gs_packet_setup.h"
#include "x3_frame.h"
#include "zohar/zstep.h"

s32 x3_databaseReturnFalse(void);
void x3_databaseNoop(void);
extern s32 (*x3_gRenderCallback)(void);

/* Installs battleHudBenchOpen as the pending-step hook and runs it until it returns non-zero,
   calling databaseReturnFalse/databaseNoop and xglSleep between tries. */
void x3_sceneBattleHudBenchRun(void) {
    s32 hookResult;

    x3_gRenderCallback = x3_battleHudBenchOpen;
    do {
        hookResult = x3_gRenderCallback();
        if (x3_databaseReturnFalse()) {
            x3_databaseNoop();
        }
        x3_xglSleep();
    } while (hookResult == 0);
}

typedef signed char s8;

typedef unsigned char u8;

typedef float f32;


typedef struct KeyGuidePairs {
    s32 firstSelector;
    const char *firstText; /* the HUD texts are pointers into the loaded text table */
    s32 secondSelector;
    const char *secondText;
} KeyGuidePairs;

#define gGameLoopCallback (x3_gRenderStateBlock.finalPacketCallbacks[X3_RENDER_HOOK_GAME_LOOP])
static KeyGuidePairs gKeyGuidePairs;
extern f32 x3_gHudTimer;

/* PORT: previous and current logic-frame HUD values for smooth interpolation in 60/120+ fps battle draws. */
typedef struct HudSceneStepKept {
    uint64_t logic;
    f32 hudTimerPrev, hudTimerCur;
    s32 keyGuideAlphaPrev, keyGuideAlphaCur;
    f32 level0Prev, level0Cur;
    f32 level1Prev, level1Cur;
    f32 level2Prev, level2Cur;
    s32 reticleRefresh[8];
} HudSceneStepKept;

static HudSceneStepKept sHudSceneStep = {
    ~(uint64_t)0, 0.0f, 0.0f, 0, 0, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, {0}};

#define gSceneState x3_gHudSceneStorage

void x3_sceneFrameUpdate(void);
void x3_keyGuideClearEntries(void);
void x3_sceneWordBlockReset(void);
void x3_sceneDrawLayers(XglPacket *packet);
void x3_sceneFlagsClearSlots(void);
void x3_boostGaugePlanesReset(void);
void x3_boostGaugeGroupsReset(void);
void x3_sceneCellPlaneReset(void);
void x3_sceneSharedModeSet(s8 mode);
void x3_slotSystemReset(void);
void x3_slotLayoutPlaceAll(s32 mode);
void x3_commandListSystemInit(void);
void x3_sceneStateBlockClear(void);
void x3_reticlesInit(void);
void x3_damageMarkerAClear(void);
void x3_damageMarkerBClear(void);
void x3_damageNumbersReset(void);
void x3_actionBannerInit(void);
void x3_hitReadoutInit(s8 layout);
void x3_battleMessageReset(void);
void x3_unitMarkersClear(void);
s32 x3_analysisPanelReset(void);
void x3_pointerRingInit(void);
void x3_bannerStateClear(void);
void x3_bannerSetPhase(s8 sceneStage);
const char *x3_hudTextLookup(s32 index);
void x3_sineWavesReset(void);

/* Initialises the scene: the key guide pairs (selectors 8 and 4 with the HUD text keys 0x29 and 0x28), the slot,
   layout, state, menu, effect, key guide, sheet, plane, sound and link subsystems, then clears the flags and sets
   gGameLoopCallback to sceneDrawLayers. */
void x3_sceneSystemsInit(void) {
    const char *firstTextId;
    const char *secondTextId;
    x3_commandListSystemInit();
    gKeyGuidePairs.firstSelector = 8;
    firstTextId = x3_hudTextLookup(0x29);
    gKeyGuidePairs.firstText = firstTextId;
    gKeyGuidePairs.secondSelector = 4;
    secondTextId = x3_hudTextLookup(0x28);
    gKeyGuidePairs.secondText = secondTextId;
    x3_slotSystemReset();
    x3_slotLayoutPlaceAll(0);
    x3_sceneStateBlockClear();
    gSceneState.active = 0;
    x3_boostGaugePlanesReset();
    x3_boostGaugeGroupsReset();
    x3_reticlesInit();
    x3_keyGuideReset();
    x3_keyGuideClearEntries();
    x3_keyGuideAddEntry(gKeyGuidePairs.firstSelector, gKeyGuidePairs.firstText);
    x3_keyGuideAddEntry(gKeyGuidePairs.secondSelector, gKeyGuidePairs.secondText);
    x3_keyGuideCommit();
    x3_helpLineReset();
    x3_damageNumbersReset();
    x3_damageMarkerAClear();
    x3_damageMarkerBClear();
    x3_hitReadoutInit(0);
    x3_actionBannerInit();
    x3_unitMarkersClear();
    x3_sceneCellPlaneReset();
    x3_analysisPanelReset();
    x3_battleMessageReset();
    x3_pointerRingInit();
    x3_bannerStateClear();
    x3_bannerSetPhase(0);
    x3_gHudTimer = 0.0f;
    sHudSceneStep.logic = ~(uint64_t)0;
    x3_sceneFlagsClearSlots();
    x3_sceneMaskBits[0] = 0xFFFF;
    x3_sceneMaskBits[1] = 0x4100;
    x3_sceneSharedModeSet(0);
    x3_sineWavesReset();
    x3_sceneFrameUpdate();
    x3_sceneWordBlockReset();
    gGameLoopCallback = x3_sceneDrawLayers;
}

/* Clears the scene draw hook gGameLoopCallback. */
void x3_sceneHookClear(void) {
    gGameLoopCallback = 0;
}

void x3_effectPoolClearTails(void);

/* Runs effectPoolClearTails as the scene hook step. */
void x3_sceneHookRunStep(void) {
    x3_effectPoolClearTails();
}

/* Resets the scene word block at 0xF50..0xF70 to its start-of-scene values. */
void x3_sceneWordBlockReset(void) {
    x3_gCellMarker.hudWords[3] = 1;
    x3_gSceneSecondWord[0] = 0;
    x3_gCellMarker.hudWords[0] = 0;
    x3_gCellMarker.hudWords[4] = 0;
    x3_gCellMarker.hudWords[2] = 0;
    /* kept: the empty do/while(0) is a scheduling barrier; removing it changes the emitted order */
    do {
    } while (0);
    x3_gCellMarker.hudWords[1] = 0;
}

/* Returns the last scene word of the cell marker block (hudWords[4]). */
s32 x3_sceneFirstWordGet(void) {
    return x3_gCellMarker.hudWords[4];
}

/* Clears counterA and counterB. */
void x3_sceneStateCountersClear(void) {
    x3_gCellMarker.hudWords[1] = 0;
    x3_gSceneSecondWord[0] = 0;
}

/* Returns the word at gSceneSecondWord. */
s32 x3_sceneSecondWordGet(void) {
    return x3_gSceneSecondWord[0];
}

s32 x3_counterGetValue(void);
void x3_commandListUpdateModes(void);
void x3_sceneCountersResetAndUpdatePacks(void);

/* When counterGetValue is non-zero, resets both scene counters and updates the pack modes. */
void x3_sceneCountersResetAndUpdatePacks(void) {
    if (x3_counterGetValue() != 0) {
        x3_gCellMarker.hudWords[1] = 0;
        x3_gSceneSecondWord[0] = 0;
        x3_sceneSlotPairsUpdate(0);
        x3_commandListUpdateModes();
    }
}

void x3_slotLayoutUpdate(s32 slot, s32 value);
void x3_boostPromptRowSet(s32 index, f32 value);
extern f32 x3_gBoostPromptRowMinimum[];
void x3_sceneLevelStep(void);

/* Advances the level counters by one step: the level (sceneWordF50) rises while the
   layout is open, three floats are clamped to 0..128, and the slots take clamped levels. */
void x3_sceneLevelStep(void) {
    HudSceneStorage *scene = &gSceneState;
    f32 level;
    f32 levelMinusTwo;
    s32 raise = 0;
    f32 levelScale;

    if (x3_gCellMarker.hudWords[3] != 0) {
        x3_gCellMarker.hudWords[0] += 1;
    }
    x3_gCellMarker.hudWords[1] += 1;
    if (x3_gCellMarker.hudWords[1] >= 101) {
        x3_gCellMarker.hudWords[1] = 100;
    }
    x3_slotLayoutUpdate(x3_gCellMarker.hudWords[0], 0);
    x3_gSceneSecondWord[0] = x3_sceneSlotPairsUpdate(x3_gCellMarker.hudWords[1]);

    level = (f32)x3_gCellMarker.hudWords[0];
    if (6.0f < level) {
        x3_gCellMarker.hudWords[2] = (s32)((level - 6.0f) * 19.166666f);
    }
    if (x3_gCellMarker.hudWords[2] >= 129) {
        x3_gCellMarker.hudWords[2] = 128;
        raise = 1;
    }

    levelScale = 19.166666f;
    scene->level0 = level * levelScale;
    if (128.0f < scene->level0) {
        scene->level0 = 128.0f;
    }
    if (scene->level0 < 0.0f) {
        scene->level0 = 0.0f;
    }
    levelMinusTwo = level - 2.0f;
    scene->level1 = levelMinusTwo * levelScale;
    if (128.0f < scene->level1) {
        scene->level1 = 128.0f;
    }
    if (scene->level1 < 0.0f) {
        scene->level1 = 0.0f;
    }
    scene->level2 = (level - 4.0f) * levelScale;
    if (128.0f < scene->level2) {
        scene->level2 = 128.0f;
    }
    if (scene->level2 < 0.0f) {
        scene->level2 = 0.0f;
    }

    x3_boostPromptRowSet(0, x3_gBoostPromptRowMinimum[0] - levelMinusTwo * 10.0f);
    x3_boostPromptRowSet(1, x3_gBoostPromptRowMinimum[0] - ((f32)x3_gCellMarker.hudWords[0] - 4.0f) * 10.0f);
    x3_boostPromptRowSet(2, x3_gBoostPromptRowMinimum[0] - ((f32)x3_gCellMarker.hudWords[0] - 6.0f) * 10.0f);

    if (raise != 0) {
        if (128.0f <= scene->level2) {
            x3_gCellMarker.hudWords[3] = 0;
            x3_gCellMarker.hudWords[4] = 1;
        }
    }
}

void x3_boostGaugeAnimate(void);
void x3_boostGaugeBarsUpdate(void);
void x3_sceneCellPlaneFollow(void);
void x3_slotPulseUpdate(s32 mode);
void x3_sceneSlotPairUpdate(s8 jumpToTail);
void x3_reticlesTick(void);
void x3_damageMarkerATick(void);
void x3_damageMarkerBTick(void);
void x3_damageNumbersStep(s32 mode);
void x3_actionBannerFadeUpdate(void);
void x3_hitReadoutUpdate(void);
void x3_battleMessageStep(void);
void x3_unitMarkersStep(void);
void x3_analysisPanelStep(void);
void x3_pointerRingStep(void);
void x3_bannerSlideUpdate(void);
void x3_sineWavesAdvance(void);

/* Advances the scene timer (wrapping at 2*pi) and runs the per-frame update chain. */
void x3_sceneFrameUpdate(void) {
    const int stepping = zstep_active();
    f32 timer;

    if (stepping) {
        sHudSceneStep.hudTimerPrev = x3_gHudTimer;
        sHudSceneStep.keyGuideAlphaPrev = x3_gCellMarker.hudWords[2];
        sHudSceneStep.level0Prev = gSceneState.level0;
        sHudSceneStep.level1Prev = gSceneState.level1;
        sHudSceneStep.level2Prev = gSceneState.level2;
    }
    timer = x3_gHudTimer + 0.2f;
    if (6.2831855f < timer) {
        x3_gHudTimer = 0.0f;
        if (stepping) {
            sHudSceneStep.hudTimerPrev = 0.0f;
        }
    } else {
        x3_gHudTimer = timer;
    }
    x3_sineWavesAdvance();
    x3_sceneLevelStep();
    x3_commandListUpdateModes();
    x3_reticlesTick();
    x3_slotPulseUpdate(0);
    x3_sceneSlotPairUpdate(0);
    x3_boostGaugeAnimate();
    x3_boostGaugeBarsUpdate();
    x3_actionBannerFadeUpdate();
    x3_damageNumbersStep(1);
    x3_damageMarkerATick();
    x3_hitReadoutUpdate();
    x3_damageMarkerBTick();
    x3_unitMarkersStep();
    x3_sceneCellPlaneFollow();
    x3_analysisPanelStep();
    x3_battleMessageStep();
    x3_keyGuideUpdate();
    x3_helpLineSetText(x3_commandListCurrentValue());
    x3_helpLineUpdate();
    x3_bannerSlideUpdate();
    x3_pointerRingStep();
    x3_sceneCountersResetAndUpdatePacks();
    if (stepping) {
        sHudSceneStep.hudTimerCur = x3_gHudTimer;
        sHudSceneStep.keyGuideAlphaCur = x3_gCellMarker.hudWords[2];
        sHudSceneStep.level0Cur = gSceneState.level0;
        sHudSceneStep.level1Cur = gSceneState.level1;
        sHudSceneStep.level2Cur = gSceneState.level2;
        sHudSceneStep.logic = x3_xglStepLogicFrame();
    }
}

void x3_xglFontBindAtlas(void);
void x3_xglFontFlush(void);
void x3_hudSheetFrameDraw(void);
void x3_hudKeyGuideDraw(s32 value);
s32 x3_xglFontGetAlphaScale(void);
void x3_xglFontSetAlphaScale(s32 alphaScale);
void x3_slotSetWordA(s32 slot, s32 value);
s32 x3_slotGetWordA(s32 slot);
void x3_sceneDispatchGroupUpdate(void);
void x3_wavePlaneDraw(void);
void x3_boostGaugeDraw(void);
void x3_effectPoolPlanePass(void);
void x3_targetPanelDraw(s32 mode);
void x3_reticlesClearActors(void);
void x3_commandListTickModeBOff(void);
void x3_hudSlotPanelsDraw(s32 mode);
void x3_boostPromptDraw(void);
void x3_breakGlowDraw(s32 slot);
void x3_commandListModeBDraw(void);
void x3_sceneCellUpdateIfEnabled(void);
void x3_actionBannerDraw(void);
void x3_damageMarkerATexts(void);
void x3_damageNumbersDraw(void);
void x3_damageMarkerBTexts(void);
void x3_hitReadoutDraw(void);
void x3_unitMarkersDraw(void);
void x3_analysisPanelDraw(s8 compact);
void x3_battleMessageDraw(void);
void x3_pointerRingDraw(void);
s32 x3_bannerDraw(void);
void x3_sceneHookRunStep(void);

/* Runs the per-frame scene layers; most are gated by a sceneFlags bit and a non-zero mask.
 *
 * PORT: each layer has its anchor in a wider picture (x3_frame_anchor_set). The turn order and its wave, the command
 * list with its help line and the hit readout keep to the left edge. The boost gauge, the party panels with their
 * boost prompts and break glows and the key guide keep to the right edge. What follows a unit of the scene (the
 * reticles, the target panel, the markers and the damage numbers) and the banners and messages stay as placed. */
void x3_sceneDrawLayers(XglPacket *packet) {
    const int interp =
        zstep_active() && x3_StepShown < 1.0f && sHudSceneStep.logic == x3_xglStepPictureLogicFrame();
    f32 savedHudTimer = 0.0f;
    s32 savedKeyGuideAlpha = 0;
    f32 savedLevel0 = 0.0f;
    f32 savedLevel1 = 0.0f;
    f32 savedLevel2 = 0.0f;
    s32 reticleIndex;

    (void)packet;
    if (interp) {
        const f32 r = x3_StepShown;

        savedHudTimer = x3_gHudTimer;
        savedKeyGuideAlpha = x3_gCellMarker.hudWords[2];
        savedLevel0 = gSceneState.level0;
        savedLevel1 = gSceneState.level1;
        savedLevel2 = gSceneState.level2;
        x3_gHudTimer = sHudSceneStep.hudTimerPrev + (sHudSceneStep.hudTimerCur - sHudSceneStep.hudTimerPrev) * r;
        x3_gCellMarker.hudWords[2] =
            x3_StepShownBetween(sHudSceneStep.keyGuideAlphaPrev, sHudSceneStep.keyGuideAlphaCur, r);
        gSceneState.level0 = sHudSceneStep.level0Prev + (sHudSceneStep.level0Cur - sHudSceneStep.level0Prev) * r;
        gSceneState.level1 = sHudSceneStep.level1Prev + (sHudSceneStep.level1Cur - sHudSceneStep.level1Prev) * r;
        gSceneState.level2 = sHudSceneStep.level2Prev + (sHudSceneStep.level2Cur - sHudSceneStep.level2Prev) * r;
    }
    if (x3_StepDrawRun) {
        for (reticleIndex = 0; reticleIndex < 8; reticleIndex++) {
            x3_gEffectPool[reticleIndex].refreshFlag = sHudSceneStep.reticleRefresh[reticleIndex];
        }
    } else if (zstep_active()) {
        for (reticleIndex = 0; reticleIndex < 8; reticleIndex++) {
            sHudSceneStep.reticleRefresh[reticleIndex] = x3_gEffectPool[reticleIndex].refreshFlag;
        }
    }
    x3_xglFontBindAtlas();
    if ((x3_sceneMaskBits[1] & 0x200) != 0 && x3_sceneMaskBits[0] != 0) {
        x3_slotSetWordA(0, 1);
    } else {
        x3_slotSetWordA(0, 0);
    }
    if ((x3_sceneMaskBits[1] & 0x400) != 0 && x3_sceneMaskBits[0] != 0) {
        x3_slotSetWordA(1, 1);
    } else {
        x3_slotSetWordA(1, 0);
    }
    if ((x3_sceneMaskBits[1] & 0x800) != 0 && x3_sceneMaskBits[0] != 0) {
        x3_slotSetWordA(2, 1);
    } else {
        x3_slotSetWordA(2, 0);
    }
    if ((x3_sceneMaskBits[1] & 0x1000) != 0 && x3_sceneMaskBits[0] != 0) {
        x3_slotSetWordA(3, 1);
    } else {
        x3_slotSetWordA(3, 0);
    }
    x3_xglFontBindAtlas();
    x3_frame_anchor_set(ZR_ANCHOR_LEFT);
    if ((x3_sceneMaskBits[1] & 0x8) != 0 && x3_sceneMaskBits[0] != 0) {
        if (x3_StepDrawRun) {
            x3_frame_keep_replay(X3_KEEP_BATTLE_TABLES);
        } else if (zstep_active()) {
            x3_frame_keep_begin();
            x3_sceneDispatchGroupUpdate();
            x3_frame_keep_end(X3_KEEP_BATTLE_TABLES);
        } else {
            x3_sceneDispatchGroupUpdate();
        }
        x3_wavePlaneDraw();
    }
    x3_frame_anchor_set(ZR_ANCHOR_RIGHT);
    if ((x3_sceneMaskBits[1] & 0x20) != 0 && x3_sceneMaskBits[0] != 0) {
        x3_boostGaugeDraw();
    }
    x3_frame_anchor_set(ZR_ANCHOR_CENTRE);
    if ((x3_sceneMaskBits[1] & 0x40) != 0 && x3_sceneMaskBits[0] != 0) {
        x3_effectPoolPlanePass();
        x3_targetPanelDraw(0);
    } else if (!x3_StepDrawRun) {
        x3_reticlesClearActors();
    }
    if ((x3_sceneMaskBits[1] & 0x1) != 0 && x3_sceneMaskBits[0] != 0) {
        x3_frame_anchor_set(ZR_ANCHOR_LEFT);
        x3_commandListTickModeBOff();
    }
    x3_frame_anchor_set(ZR_ANCHOR_RIGHT);
    x3_hudSlotPanelsDraw(0);
    if ((x3_sceneMaskBits[1] & 0x2000) != 0 && x3_sceneMaskBits[0] != 0) {
        x3_boostPromptDraw();
    }
    if (x3_slotGetWordA(0) != 0) {
        x3_breakGlowDraw(0);
    }
    if (x3_slotGetWordA(1) != 0) {
        x3_breakGlowDraw(1);
    }
    if (x3_slotGetWordA(2) != 0) {
        x3_breakGlowDraw(2);
    }
    /* PORT: slot 3 is the enemy target reticle (drawn under ZR_ANCHOR_CENTRE above), not a right-anchored party panel. */
    x3_frame_anchor_set(ZR_ANCHOR_CENTRE);
    if (x3_slotGetWordA(3) != 0) {
        x3_breakGlowDraw(3);
    }
    if ((x3_sceneMaskBits[1] & 0x2) != 0 && x3_sceneMaskBits[0] != 0) {
        x3_frame_anchor_set(ZR_ANCHOR_LEFT);
        x3_commandListModeBDraw();
        x3_hudSheetFrameDraw();
    } else if ((x3_sceneMaskBits[1] & 0x1) != 0 && x3_sceneMaskBits[0] != 0) {
        x3_frame_anchor_set(ZR_ANCHOR_CENTRE);
        x3_sceneCellUpdateIfEnabled();
    }
    x3_frame_anchor_set(ZR_ANCHOR_CENTRE);
    if ((x3_sceneMaskBits[1] & 0x4000) != 0 && x3_sceneMaskBits[0] != 0) {
        x3_actionBannerDraw();
    }
    if ((x3_sceneMaskBits[1] & 0x100) != 0 && x3_sceneMaskBits[0] != 0) {
        x3_damageMarkerATexts();
        x3_damageNumbersDraw();
        x3_damageMarkerBTexts();
    }
    x3_frame_anchor_set(ZR_ANCHOR_LEFT);
    x3_hitReadoutDraw();
    x3_frame_anchor_set(ZR_ANCHOR_CENTRE);
    if ((x3_sceneMaskBits[1] & 0x10) != 0 && x3_sceneMaskBits[0] != 0) {
        s32 savedAlpha = x3_xglFontGetAlphaScale();
        x3_xglFontSetAlphaScale((u8)x3_gCellMarker.hudWords[2]);
        x3_hudKeyGuideDraw(0xB);
        x3_xglFontSetAlphaScale(savedAlpha & 0xFF);
    }
    if ((x3_sceneMaskBits[1] & 0x80) != 0 && x3_sceneMaskBits[0] != 0) {
        x3_hudSheetFrameDraw();
    }
    x3_unitMarkersDraw();
    x3_analysisPanelDraw(0);
    x3_battleMessageDraw();
    x3_pointerRingDraw();
    x3_bannerDraw();
    x3_sceneHookRunStep();
    x3_xglFontFlush();
    if (interp) {
        x3_gHudTimer = savedHudTimer;
        x3_gCellMarker.hudWords[2] = savedKeyGuideAlpha;
        gSceneState.level0 = savedLevel0;
        gSceneState.level1 = savedLevel1;
        gSceneState.level2 = savedLevel2;
    }
}

/* Sets sceneMaskBits[0] to 0xFFFF when maskOn is non-zero, to 0 otherwise. */
void x3_sceneMaskSet(s32 maskOn) {
    if (maskOn != 0) {
        x3_sceneMaskBits[0] = 0xFFFF;
        return;
    }
    x3_sceneMaskBits[0] = 0;
}

s32 x3_commandListGetCurrentField(void);

/* Returns the current pack field from commandListGetCurrentField. */
s32 x3_sceneStateTick(void) {
    return x3_commandListGetCurrentField();
}

void x3_commandListClearPendingFlag(void);
void x3_commandListModeAAppendEntry(PackCall *call);

/* Calls commandListModeAAppendEntry for each menu line, passing a PackCall built from it. */
void x3_mrPackModeAAppendRecords(VPadMenuSlot *records, s32 count) {
    PackCall call;
    s32 i;

    x3_commandListClearPendingFlag();
    for (i = 0; i < count; i++) {
        call.index = i;
        call.text = records[i].name;
        call.sheetText = records[i].help;
        call.w8 = records[i].cost;
        call.w16 = records[i].isUsable;
        x3_commandListModeAAppendEntry(&call);
    }
}

void x3_njPlanePendingSet(s32 plane);
void x3_commandListArmModeB(void);

/* Opens a B command list: sets HUD flag 0x2; modes 2..5 and 7 pick a plane through njPlanePendingSet and call
 * commandListArmModeB, modes 1 and 6 only set the flag. */
void x3_hudCommandListOpen(s32 mode) {
    x3_sceneMaskBits[1] |= 2;
    switch (mode - 1) {
    case 0:
    case 5: break;
    case 1:
        x3_njPlanePendingSet(4);
        x3_commandListArmModeB();
        return;
    case 2:
        x3_njPlanePendingSet(3);
        x3_commandListArmModeB();
        return;
    case 4:
        x3_njPlanePendingSet(2);
        x3_commandListArmModeB();
        return;
    case 3:
        x3_njPlanePendingSet(6);
        x3_commandListArmModeB();
        return;
    case 6:
        x3_njPlanePendingSet(5);
        x3_commandListArmModeB();
        break;
    }
}

void x3_commandListArmModeA(void);

/* Clears scene flag 0x2 and arms pack mode A through commandListArmModeA. */
void x3_hudCommandListClose(void) {
    x3_sceneMaskBits[1] &= 0xFFFD;
    x3_commandListArmModeA();
}

void x3_commandListClearStatusLatch(void);
void x3_commandListModeBAppendEntry(PackCall *call);

/* Calls commandListModeBAppendEntry for each menu line, passing a PackCall built from it with a cleared status latch
 * (w12). */
void x3_mrPackModeBAppendLatchRecords(VPadMenuSlot *records, s32 count) {
    PackCall call;
    s32 i;

    x3_commandListClearStatusLatch();
    for (i = 0; i < count; i++) {
        call.index = i;
        call.text = records[i].name;
        call.sheetText = records[i].help;
        call.w8 = records[i].cost;
        call.w16 = records[i].isUsable;
        call.w12 = 0;
        x3_commandListModeBAppendEntry(&call);
    }
}

/* Calls commandListModeBAppendEntry for each action menu line, passing a PackCall built from it. */
void x3_mrPackModeBAppendWideRecords(BattleSlotLevelRecord *records, s32 count) {
    PackCall call;
    s32 i;

    x3_commandListClearStatusLatch();
    for (i = 0; i < count; i++) {
        call.index = i;
        call.text = records[i].name;
        call.sheetText = records[i].help;
        call.w8 = records[i].cost;
        call.w12 = records[i].level;
        call.w16 = records[i].isUsable;
        x3_commandListModeBAppendEntry(&call);
    }
}

void x3_commandListClearStates(void);

/* Clears the pack state blocks through commandListClearStates. */
void x3_sceneStateBlocksClear(void) {
    x3_commandListClearStates();
}

void x3_commandListTickStateA(void);

/* Ticks pack state A through commandListTickStateA. */
void x3_sceneStateRelease(void) {
    x3_commandListTickStateA();
}

void x3_commandListStepCurrent(s32 step);

/* Steps the current pack state through commandListStepCurrent. */
void x3_sceneStateDispatch(s32 line) {
    x3_commandListStepCurrent(line);
}

void x3_commandListUpdateByState(void);
void x3_commandListCheckCurrentEntry(void);
void x3_commandListRefreshModeB(void);
void x3_commandListUpdateModeB(void);
void x3_commandListFinishCurrent(void);
void x3_commandListFlushCurrent(void);

/* Dispatches the pack update for mode 1..6. */
void x3_mrPackDispatchMode(s32 mode) {
    switch (mode) {
    case 1: x3_commandListUpdateByState(); return;
    case 2: x3_commandListCheckCurrentEntry(); return;
    case 4: x3_commandListRefreshModeB(); return;
    case 3: x3_commandListUpdateModeB(); return;
    case 5: x3_commandListFinishCurrent(); return;
    case 6: x3_commandListFlushCurrent(); break;
    }
}

typedef struct SlotParam {
    const char *field00;
    s32 field04;
    s32 field08;
    s32 field0C;
    s32 field10;
    s32 field14;
    s32 field18;
    s32 field1C;
    s32 field20;
    s32 field24;
    s32 field28;
    SlotTail tail;
} SlotParam;

void x3_slotSetWordB(s32 slot, const char *value);
void x3_slotSetPairA(s32 slot, s32 a, s32 b);
void x3_slotSetCounterPairs(s32 slot, s32 a, s32 b);
void x3_slotSetPairB(s32 slot, s32 a, s32 b);
void x3_slotSetWordE(s32 slot, s32 value);
void x3_slotSetWordH(s32 slot, s32 value);
void x3_slotSetWordMaskedF(s32 slot, s32 value);
void x3_slotSetWordG(s32 slot, s32 value);
void x3_slotSetStyleBytes(s32 slot, SlotTail *tail);
void x3_reservePanelSetName(s32 slot, const char *value);
void x3_reservePanelSetHp(s32 slot, s32 a, s32 b);
void x3_reservePanelSetEp(s32 slot, s32 a, s32 b);
void x3_reservePanelSetBreak(s32 slot, s32 a, s32 b);

/* Copies the parameter record and passes its fields to the setters of slot slotIndex: 1..3 and 5 set scene slots 0..3,
   6..9 set the draw tables of slots 0..3. */
void x3_sceneSlotParamApply(s32 slotIndex, SlotParam *params) {
    SlotParam slotParams;
    SlotParam *record;

    slotParams = *params;
    record = &slotParams;
    switch (slotIndex) {
    case 1:
        x3_slotSetWordB(0, record->field00);
        x3_slotSetPairA(0, record->field04, record->field08);
        x3_slotSetCounterPairs(0, record->field0C, record->field10);
        x3_slotSetPairB(0, record->field14, record->field18);
        x3_slotSetWordE(0, record->field1C);
        x3_slotSetWordMaskedF(0, record->field24);
        x3_slotSetWordG(0, record->field28);
        x3_slotSetStyleBytes(0, &record->tail);
        x3_slotSetWordH(0, record->field20);
        break;
    case 2:
        x3_slotSetWordB(1, record->field00);
        x3_slotSetPairA(1, record->field04, record->field08);
        x3_slotSetCounterPairs(1, record->field0C, record->field10);
        x3_slotSetPairB(1, record->field14, record->field18);
        x3_slotSetWordE(1, record->field1C);
        x3_slotSetWordMaskedF(1, record->field24);
        x3_slotSetWordG(1, record->field28);
        x3_slotSetStyleBytes(1, &record->tail);
        x3_slotSetWordH(1, record->field20);
        break;
    case 3:
        x3_slotSetWordB(2, record->field00);
        x3_slotSetPairA(2, record->field04, record->field08);
        x3_slotSetCounterPairs(2, record->field0C, record->field10);
        x3_slotSetPairB(2, record->field14, record->field18);
        x3_slotSetWordE(2, record->field1C);
        x3_slotSetWordMaskedF(2, record->field24);
        x3_slotSetWordG(2, record->field28);
        x3_slotSetStyleBytes(2, &record->tail);
        x3_slotSetWordH(2, record->field20);
        break;
    case 5:
        x3_slotSetWordB(3, record->field00);
        x3_slotSetPairA(3, record->field04, record->field08);
        x3_slotSetCounterPairs(3, record->field0C, record->field10);
        x3_slotSetPairB(3, record->field14, record->field18);
        x3_slotSetWordE(3, record->field1C);
        x3_slotSetWordMaskedF(3, record->field24);
        x3_slotSetWordG(3, record->field28);
        x3_slotSetStyleBytes(3, &record->tail);
        x3_slotSetWordH(3, record->field20);
        break;
    case 6:
        x3_reservePanelSetName(0, record->field00);
        x3_reservePanelSetHp(0, record->field04, record->field08);
        x3_reservePanelSetEp(0, record->field0C, record->field10);
        x3_reservePanelSetBreak(0, record->field14, record->field18);
        break;
    case 7:
        x3_reservePanelSetName(1, record->field00);
        x3_reservePanelSetHp(1, record->field04, record->field08);
        x3_reservePanelSetEp(1, record->field0C, record->field10);
        x3_reservePanelSetBreak(1, record->field14, record->field18);
        break;
    case 8:
        x3_reservePanelSetName(2, record->field00);
        x3_reservePanelSetHp(2, record->field04, record->field08);
        x3_reservePanelSetEp(2, record->field0C, record->field10);
        x3_reservePanelSetBreak(2, record->field14, record->field18);
        break;
    case 9:
        x3_reservePanelSetName(3, record->field00);
        x3_reservePanelSetHp(3, record->field04, record->field08);
        x3_reservePanelSetEp(3, record->field0C, record->field10);
        x3_reservePanelSetBreak(3, record->field14, record->field18);
        break;
    }
}

void x3_targetPanelSetInfoLevel(s32 storedByte);

/* Passes infoLevel to targetPanelSetInfoLevel. */
void x3_sceneDataByteSet(s8 infoLevel) {
    x3_targetPanelSetInfoLevel(infoLevel);
}

void x3_slotSetDisplayModeAll(s8 value);

/* Passes displayMode to slotSetDisplayModeAll. */
void x3_sceneCellBytesSet(s8 displayMode) {
    x3_slotSetDisplayModeAll(displayMode);
}

void x3_counterSet(s32 value);

/* Passes counterAmount to counterSet, clamped to 0 when it is negative. */
void x3_counterSetNonNegative(s32 counterAmount) {
    x3_counterSet((counterAmount < 0) ? 0 : counterAmount);
}

/* Opens or closes the boost prompts: sets or clears flag 0x2000 and stores bitOn in headWord. */
void x3_hudBoostPromptsSetOpen(s32 bitOn) {
    if (bitOn != 0) {
        x3_sceneMaskBits[1] |= 0x2000;
    } else {
        x3_sceneMaskBits[1] &= 0xDFFF;
    }
    gSceneState.active = bitOn;
}

/* Sets or clears flag 0x1: the command menu of a unit is open. */
void x3_hudCommandMenuSetOpen(s32 bitOn) {
    if (bitOn != 0) {
        x3_sceneMaskBits[1] |= 0x1;
        return;
    }
    x3_sceneMaskBits[1] &= 0xFFFE;
}

/* Shows or hides party panel 1..3: sets or clears the 0x200/0x400/0x800 flag for mode 1..3; mode 4 sets or clears all
 * three. */
void x3_hudPartyPanelSetVisible(s32 mode, s32 bitOn) {
    if (mode == 4) {
        if (bitOn != 0) {
            x3_sceneMaskBits[1] |= 0xE00;
            return;
        }
        x3_sceneMaskBits[1] &= 0xF1FF;
        return;
    }
    if (mode == 1) {
        if (bitOn != 0) {
            x3_sceneMaskBits[1] |= 0x200;
            return;
        }
        x3_sceneMaskBits[1] &= 0xFDFF;
        return;
    }
    if (mode == 2) {
        if (bitOn != 0) {
            x3_sceneMaskBits[1] |= 0x400;
            return;
        }
        x3_sceneMaskBits[1] &= 0xFBFF;
        return;
    }
    if (mode == 3) {
        if (bitOn != 0) {
            x3_sceneMaskBits[1] |= 0x800;
            return;
        }
        x3_sceneMaskBits[1] &= 0xF7FF;
    }
}

/* Sets or clears scene flag 0x1000 from bitOn. */
void x3_hudTargetPanelSetVisible(s32 bitOn) {
    if (bitOn != 0) {
        x3_sceneMaskBits[1] |= 0x1000;
        return;
    }
    x3_sceneMaskBits[1] &= 0xEFFF;
}

/* Sets or clears scene flag 0x8 from bitOn. */
void x3_hudTurnLaneSetVisible(s32 bitOn) {
    if (bitOn != 0) {
        x3_sceneMaskBits[1] |= 8;
        return;
    }
    x3_sceneMaskBits[1] &= 0xFFF7;
}

/* Sets or clears scene flag 0x10 from bitOn. */
void x3_hudFadingTextSetVisible(s32 bitOn) {
    if (bitOn != 0) {
        x3_sceneMaskBits[1] |= 0x10;
        return;
    }
    x3_sceneMaskBits[1] &= 0xFFEF;
}

/* Sets or clears scene flag 0x20 from bitOn. */
void x3_hudBoostGaugesSetVisible(s32 bitOn) {
    if (bitOn != 0) {
        x3_sceneMaskBits[1] |= 0x20;
        return;
    }
    x3_sceneMaskBits[1] &= 0xFFDF;
}

/* Sets or clears scene flag 0x40 from bitOn; clearing it also calls reticleAssignActor. */
void x3_hudReticlesSetVisible(s32 bitOn) {
    if (bitOn != 0) {
        x3_sceneMaskBits[1] |= 0x40;
        return;
    }
    x3_sceneMaskBits[1] &= 0xFFBF;
    x3_reticleAssignActor(0);
}

/* Sets or clears scene flag 0x80 from bitOn. */
void x3_hudQueuedTextSetVisible(s32 bitOn) {
    if (bitOn != 0) {
        x3_sceneMaskBits[1] |= 0x80;
        return;
    }
    x3_sceneMaskBits[1] &= 0xFF7F;
}

/* Shows or hides the damage markers: sets or clears flag 0x100; clearing it also runs damageNumbersReset. */
void x3_hudDamageMarkersSetVisible(s32 bitOn) {
    if (bitOn != 0) {
        x3_sceneMaskBits[1] |= 0x100;
        return;
    }
    x3_sceneMaskBits[1] &= 0xFEFF;
    x3_damageNumbersReset();
}

void x3_slotUsedFlagSet(s32 index, s32 value);

/* Sets the slot-used flag of slotNumber. */
void x3_sceneIndexFlagSet(s32 slotNumber) {
    x3_slotUsedFlagSet(slotNumber, 1);
}

void x3_sceneRecordFlagWordSet(s32 index, s32 value);

/* Sets the record flag word of recordNumber to 1. */
void x3_sceneRecordFlagSet(s32 recordNumber) {
    x3_sceneRecordFlagWordSet(recordNumber, 1);
}

/* Clears the 32 slot-used flags and the two record flag words. */
void x3_sceneFlagsClearSlots(void) {
    s32 i;

    for (i = 0; i < 32; i++) {
        x3_slotUsedFlagSet(i, 0);
    }
    x3_sceneRecordFlagWordSet(0, 0);
    x3_sceneRecordFlagWordSet(1, 0);
}

s32 x3_turnLaneIsOpening(void);

/* Polls the status flag through turnLaneIsOpening. */
s32 x3_scenePollStatus(void) {
    return x3_turnLaneIsOpening();
}

/* Copies a SceneWordQuad from source into quadPair[0] (mode 0) or quadPair[1] (mode 1). */
void x3_sceneQuadPairSet(s32 mode, SceneWordQuad *source) {
    SceneWordQuad sourceQuad;

    sourceQuad = *source;
    if (mode == 0) {
        gSceneState.quadPair[0].word0 = sourceQuad.word0;
        gSceneState.quadPair[0].word1 = sourceQuad.word1;
        gSceneState.quadPair[0].word2 = sourceQuad.word2;
        gSceneState.quadPair[0].word3 = sourceQuad.word3;
    } else if (mode == 1) {
        gSceneState.quadPair[1].word0 = sourceQuad.word0;
        gSceneState.quadPair[1].word1 = sourceQuad.word1;
        gSceneState.quadPair[1].word2 = sourceQuad.word2;
        gSceneState.quadPair[1].word3 = sourceQuad.word3;
    }
}

/* The HUD scene block, shared with boostGauge.c. */
HudSceneStorage x3_gHudSceneStorage;

const s32 x3_gBoostSparkOffsets[18] = {
    -2, 0, -1, -1, 0, -2, 1, -1, 2, 0, 1, 1, 0, 2, -1, 1, 0, 0,
};
