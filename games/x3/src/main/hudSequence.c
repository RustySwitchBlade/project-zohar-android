#include "common.h"
#include "main/selectPanel.h"
#include "main/helpLine.h"
#include "main/keyGuide.h"
#include "main/hudPanels.h"
#include "main/hudSequence.h"
#include "main/damageNumbers.h"
#include "main/esEnGauge.h"
#include "main/sineWaves.h"
#include "main/xgl_font.h"
#include "main/xgl_render.h"
#include "main/xgl_thread.h"
#include "main/step_loop.h"
#include "main/gs_packet_setup.h"
#include "x3_frame.h"
#include "zohar/zstep.h"
int x3_bannerDraw(void);
void x3_bannerSetPhase(signed char sceneStage);
void x3_bannerSlideUpdate(void);
void x3_hitReadoutInit(signed char layout);
void x3_hitReadoutUpdate(void);

MainGlobals x3_gMainGlobals[1];

typedef struct SceneLinkCache {
    int unk_00;
    const char *sceneEntryFirst; /* the HUD texts are pointers into the loaded text table */
    int unk_08;
    const char *sceneEntrySecond;
} SceneLinkCache;

SceneLinkCache x3_gSceneLinkCache;
extern int x3_gLayoutPointTable[32];
extern float x3_gEsEnGaugePhase;

/* PORT: previous and current logic-frame E.S. HUD values for smooth interpolation in 60/120+ fps battle draws. */
typedef struct HudSequenceStepKept {
    uint64_t logic;
    float gaugePhasePrev, gaugePhaseCur;
    float counterBoxXPrev, counterBoxXCur;
    int counterBoxFadePrev, counterBoxFadeCur;
    int textAlphaPrev, textAlphaCur;
    int reticleRefresh[8];
} HudSequenceStepKept;

static HudSequenceStepKept sHudSeqStep = {~(uint64_t)0, 0.0f, 0.0f, 0.0f, 0.0f, 0, 0, 0, 0, {0}};
void x3_commandListSystemInit(void);
const char *x3_hudTextLookup(int id);
void x3_slotSystemReset(void);
void x3_slotLayoutPlaceAll(int value);
void x3_esEnGaugeInit(void);
void x3_reticlesInit(void);
void x3_sceneStateBlockClear(void);
void x3_keyGuideClearEntries(void);
void x3_helpLineReset(void);
void x3_damageNumbersReset(void);
void x3_damageMarkerAClear(void);
void x3_actionBannerInit(void);
void x3_unitMarkersClear(void);
int x3_analysisPanelReset(void);
void x3_battleMessageReset(void);
void x3_pointerRingInit(void);
void x3_bannerStateClear(void);
void x3_sceneSharedModeSet(signed char value);
void x3_sineWavesReset(void);
void x3_mainFrameUpdate(void);
void x3_sceneDispatchFrame(XglPacket *packet);
#define gGameLoopCallback (x3_gRenderStateBlock.finalPacketCallbacks[X3_RENDER_HOOK_GAME_LOOP])

/* Scene setup: clears the slot, effect, sound, sheet and cursor state, then installs sceneDispatchFrame as the frame
 * callback. */
void x3_sceneEnter(void) {
    SceneLinkCache *links = &x3_gSceneLinkCache;
    MainGlobals *mainGlobals = x3_gMainGlobals;
    int keyGuideValue;

    /* kept: the stored 4 comes from a local; a literal changes the emitted code. */
    keyGuideValue = 4;
    x3_commandListSystemInit();
    links->unk_00 = 8;
    links->sceneEntryFirst = x3_hudTextLookup(42);
    links->unk_08 = keyGuideValue;
    links->sceneEntrySecond = x3_hudTextLookup(40);
    x3_slotSystemReset();
    x3_slotLayoutPlaceAll(1);
    x3_esEnGaugeInit();
    x3_reticlesInit();
    x3_sceneStateBlockClear();
    mainGlobals->counterValue = 0;
    x3_keyGuideReset();
    x3_keyGuideClearEntries();
    x3_keyGuideAddEntry(links->unk_08, links->sceneEntrySecond);
    x3_keyGuideCommit();
    x3_helpLineReset();
    x3_damageNumbersReset();
    x3_damageMarkerAClear();
    x3_hitReadoutInit(1);
    x3_actionBannerInit();
    x3_unitMarkersClear();
    x3_analysisPanelReset();
    x3_battleMessageReset();
    x3_pointerRingInit();
    x3_bannerStateClear();
    x3_bannerSetPhase(1);
    mainGlobals->sequenceEnable = 0xffff;
    mainGlobals->sequenceFlags = 0;
    x3_sceneSharedModeSet(1);
    x3_gEsEnGaugePhase = 0.0f;
    sHudSeqStep.logic = ~(uint64_t)0;
    x3_sineWavesReset();
    mainGlobals->slideInFrames = 0;
    mainGlobals->listSlideFrames = 0;
    mainGlobals->slideInActive = 0;
    mainGlobals->slideInDone = 0;
    mainGlobals->running = 0;
    mainGlobals->listSlideResult = 0;
    mainGlobals->textAlpha = 0;
    x3_sineWavesReset();
    x3_mainFrameUpdate();
    gGameLoopCallback = x3_sceneDispatchFrame;
}

typedef float f32;

/* Clears game loop callback slot 0, the sceneEnter frame hook (sceneDispatchFrame). */
void x3_mainCallbackHookClear(void) {
    gGameLoopCallback = 0;
}

void x3_effectPoolClearTails(void);

/* Clears the effect pool tails through effectPoolClearTails. */
void x3_effectPoolTailsClearAll(void) {
    x3_effectPoolClearTails();
}

/* Counter box reset: clears the counter box fade, hold, index and sequence counter B, makes the cursor active and parks
 * it at table entries 28 and 29. */
void x3_counterBoxReset(void) {
    volatile MainGlobals *cursorState = x3_gMainGlobals;
    f32 startX = x3_gLayoutPointTable[28];
    f32 startY = x3_gLayoutPointTable[29];

    cursorState->counterBoxFade = 0;
    cursorState->slideInActive = 1;
    cursorState->slideInFrames = 0;
    x3_gMainGlobals->counterBoxX = startX;
    x3_gMainGlobals->counterBoxY = startY;
    /* kept: the empty do-while separates the two store groups; it decides the emitted order. */
    do {
    } while (0);
    x3_gMainGlobals->listSlideFrames = 0;
    x3_gMainGlobals->slideInDone = 0;
}

/* Starts the main sequence: sets running, sets sequence flag bit 0x0001 and clears both sequence reset counters. */
void x3_mainSequenceStart(void) {
    MainGlobals *globals = x3_gMainGlobals;
    int nextSequenceFlags;

    globals->running = 1;
    nextSequenceFlags = globals->sequenceFlags | 1;
    globals->sequenceFlags = nextSequenceFlags;
    globals->listSlideResult = 0;
    globals->listSlideFrames = 0;
}

/* Returns status word A (slideInDone of x3_gMainGlobals). */
int x3_mainGetStatusA(void) {
    return x3_gMainGlobals->slideInDone;
}

/* Returns status word B (listSlideResult of x3_gMainGlobals). */
int x3_mainGetStatusB(void) {
    return x3_gMainGlobals->listSlideResult;
}

typedef struct FloatPair {
    f32 lo;
    f32 hi;
} FloatPair;

int x3_sceneSlotPairsUpdate(int value);
void x3_slotLayoutUpdate(int value, int flag);
void x3_recordWordSet(int value);
void x3_esEnGaugeSetOrigin(FloatPair range);

/* Per-frame counter box update (counterBoxX/Y position, counterBoxFade alpha): advances the hold and sequence counters,
 * moves the slot layout and the record word, and sets the cursor position, mode and alpha scale from the table entries
 * 0, 28 and 29. */
void x3_counterBoxFrameUpdate(void) {
    MainGlobals *globals = x3_gMainGlobals;
    int *positionTable;
    FloatPair cursorRange;
    int cursorRecordValue;
    f32 xPosition;
    f32 rightEdgeX;
    f32 scaleFactor;
    f32 holdValue;
    f32 holdOffset;
    f32 positionStep;
    f32 alphaOffset;
    int scaleCap;

    if (globals->slideInActive != 0) {
        globals->slideInFrames++;
    }
    if (globals->running != 0) {
        globals->listSlideFrames++;
    }
    if (globals->listSlideFrames >= 101) {
        globals->listSlideFrames = 100;
    }
    holdOffset = 6.0f;
    x3_slotLayoutUpdate(globals->slideInFrames, 1);
    positionStep = 10.0f;
    globals->listSlideResult = x3_sceneSlotPairsUpdate(globals->listSlideFrames);

    positionTable = x3_gLayoutPointTable;
    cursorRange.hi = (f32)positionTable[1];
    xPosition = (f32)positionTable[0] + ((f32)globals->listSlideFrames - holdOffset) * positionStep;
    cursorRange.lo = xPosition;
    if ((f32)positionTable[0] < xPosition) {
        cursorRange.lo = (f32)positionTable[0];
    }
    x3_esEnGaugeSetOrigin(cursorRange);

    scaleCap = 128;
    alphaOffset = 4.0f;
    cursorRecordValue = (int)(((f32)globals->listSlideFrames - alphaOffset) * 19.166666f);
    scaleFactor = 19.166666f;
    if (cursorRecordValue >= 129) {
        cursorRecordValue = scaleCap;
    }
    if (cursorRecordValue < 0) {
        cursorRecordValue = 0;
    }
    x3_recordWordSet(cursorRecordValue);

    rightEdgeX = (f32)positionTable[28];
    holdValue = (f32)globals->slideInFrames;
    globals->counterBoxY = (f32)positionTable[29];
    xPosition = rightEdgeX - (holdValue - holdOffset) * positionStep;
    globals->counterBoxX = xPosition;
    if (xPosition < rightEdgeX) {
        globals->counterBoxX = rightEdgeX;
    }

    globals->counterBoxFade = (int)((holdValue - alphaOffset) * scaleFactor);
    if (globals->counterBoxFade >= 129) {
        globals->counterBoxFade = scaleCap;
    }
    if (globals->counterBoxFade < 0) {
        globals->counterBoxFade = 0;
    }

    if (holdOffset < holdValue) {
        globals->textAlpha = (int)((holdValue - holdOffset) * scaleFactor);
    }
    if (globals->textAlpha >= 129) {
        globals->textAlpha = scaleCap;
    }

    if (cursorRecordValue >= 128 && globals->textAlpha >= 128 && globals->counterBoxFade >= 128) {
        globals->slideInActive = 0;
        globals->slideInDone = 1;
    }
}

extern f32 x3_gEsEnGaugePhase;
void x3_slotPulseUpdate(int drawMode);
void x3_commandListUpdateModes(void);
void x3_sceneSlotPairUpdate(signed char jumpToTail);
void x3_reticlesTick(void);
void x3_damageMarkerATick(void);
void x3_actionBannerFadeUpdate(void);
void x3_battleMessageStep(void);
void x3_unitMarkersStep(void);
void x3_analysisPanelStep(void);
void x3_pointerRingStep(void);
void x3_counterBoxFrameUpdate(void);

/* Per-frame update: advances the plane ring sine phase (wraps to 0 past 2*PI, 6.2831855f), then steps the wave, cursor,
 * pack, effect, plane, sheet and sound subsystems. */
void x3_mainFrameUpdate(void) {
    const int stepping = zstep_active();
    f32 advancedSinePhase;

    if (stepping) {
        sHudSeqStep.gaugePhasePrev = x3_gEsEnGaugePhase;
        sHudSeqStep.counterBoxXPrev = x3_gMainGlobals->counterBoxX;
        sHudSeqStep.counterBoxFadePrev = x3_gMainGlobals->counterBoxFade;
        sHudSeqStep.textAlphaPrev = x3_gMainGlobals->textAlpha;
    }
    advancedSinePhase = x3_gEsEnGaugePhase + 0.2f;
    if (6.2831855f < advancedSinePhase) {
        x3_gEsEnGaugePhase = 0.0f;
        if (stepping) {
            sHudSeqStep.gaugePhasePrev = 0.0f;
        }
    } else {
        x3_gEsEnGaugePhase = advancedSinePhase;
    }
    x3_sineWavesAdvance();
    x3_counterBoxFrameUpdate();
    x3_commandListUpdateModes();
    x3_reticlesTick();
    x3_slotPulseUpdate(1);
    x3_esEnGaugeUpdateSpans();
    x3_sceneSlotPairUpdate(1);
    x3_helpLineSetText(x3_commandListCurrentValue());
    x3_helpLineUpdate();
    x3_damageNumbersStep(0);
    x3_damageMarkerATick();
    x3_hitReadoutUpdate();
    x3_unitMarkersStep();
    x3_actionBannerFadeUpdate();
    x3_analysisPanelStep();
    x3_battleMessageStep();
    x3_keyGuideUpdate();
    x3_bannerSlideUpdate();
    x3_pointerRingStep();
    if (stepping) {
        sHudSeqStep.gaugePhaseCur = x3_gEsEnGaugePhase;
        sHudSeqStep.counterBoxXCur = x3_gMainGlobals->counterBoxX;
        sHudSeqStep.counterBoxFadeCur = x3_gMainGlobals->counterBoxFade;
        sHudSeqStep.textAlphaCur = x3_gMainGlobals->textAlpha;
        sHudSeqStep.logic = x3_xglStepLogicFrame();
    }
}

void x3_xglFontSetAlphaScale(s32 alphaScale);
int x3_xglFontGetAlphaScale(void);
void x3_xglFontBindAtlas(void);
void x3_slotSetWordA(int slot, int value);
void x3_hudSlotPanelsDraw(int value);
void x3_targetPanelDraw(int value);
void x3_commandListTickModeBOff(void);
void x3_commandListTickModeB(void);
void x3_sceneDispatchGroupUpdate(void);
void x3_effectPoolPlanePass(void);
void x3_reticlesClearActors(void);
void x3_damageMarkerATexts(void);
void x3_damageNumbersDraw(void);
void x3_hudSheetFrameDraw(void);
void x3_hudKeyGuideDraw(int slot);
void x3_actionBannerDraw(void);
void x3_hitReadoutDraw(void);
void x3_battleMessageDraw(void);
void x3_unitMarkersDraw(void);
void x3_analysisPanelDraw(signed char compact);
void x3_pointerRingDraw(void);
void x3_esEnGaugeDraw(void);
void x3_layoutDrawCounterBox(void);
void x3_layoutDrawCaptionBox(void);

/* Per-frame dispatch: each sequenceFlags bit runs one subsystem when sequenceEnable is set; the bits are tested in this
 * order.
 *
 * PORT: each layer has its anchor in a wider picture (x3_frame_anchor_set), as in x3_sceneDrawLayers: the turn order,
 * the energy gauge, the command list, the hit readout and the caption box keep to the left edge, the counter box and
 * the party panels to the right edge. */
void x3_sceneDispatchFrame(XglPacket *packet) {
    const int interp =
        zstep_active() && x3_StepShown < 1.0f && sHudSeqStep.logic == x3_xglStepPictureLogicFrame();
    f32 savedGaugePhase = 0.0f;
    f32 savedCounterBoxX = 0.0f;
    int savedCounterBoxFade = 0;
    int savedTextAlpha = 0;
    int reticleIndex;
    int savedAlphaScale;

    (void)packet;
    if (interp) {
        const f32 r = x3_StepShown;

        savedGaugePhase = x3_gEsEnGaugePhase;
        savedCounterBoxX = x3_gMainGlobals->counterBoxX;
        savedCounterBoxFade = x3_gMainGlobals->counterBoxFade;
        savedTextAlpha = x3_gMainGlobals->textAlpha;
        x3_gEsEnGaugePhase =
            sHudSeqStep.gaugePhasePrev + (sHudSeqStep.gaugePhaseCur - sHudSeqStep.gaugePhasePrev) * r;
        x3_gMainGlobals->counterBoxX =
            sHudSeqStep.counterBoxXPrev + (sHudSeqStep.counterBoxXCur - sHudSeqStep.counterBoxXPrev) * r;
        x3_gMainGlobals->counterBoxFade =
            x3_StepShownBetween(sHudSeqStep.counterBoxFadePrev, sHudSeqStep.counterBoxFadeCur, r);
        x3_gMainGlobals->textAlpha =
            x3_StepShownBetween(sHudSeqStep.textAlphaPrev, sHudSeqStep.textAlphaCur, r);
    }
    if (x3_StepDrawRun) {
        for (reticleIndex = 0; reticleIndex < 8; reticleIndex++) {
            x3_gEffectPool[reticleIndex].refreshFlag = sHudSeqStep.reticleRefresh[reticleIndex];
        }
    } else if (zstep_active()) {
        for (reticleIndex = 0; reticleIndex < 8; reticleIndex++) {
            sHudSeqStep.reticleRefresh[reticleIndex] = x3_gEffectPool[reticleIndex].refreshFlag;
        }
    }

    if ((x3_gMainGlobals->sequenceFlags & 0x200) != 0 && x3_gMainGlobals->sequenceEnable != 0) {
        x3_slotSetWordA(0, 1);
    } else {
        x3_slotSetWordA(0, 0);
    }
    if ((x3_gMainGlobals->sequenceFlags & 0x400) != 0 && x3_gMainGlobals->sequenceEnable != 0) {
        x3_slotSetWordA(1, 1);
    } else {
        x3_slotSetWordA(1, 0);
    }
    if ((x3_gMainGlobals->sequenceFlags & 0x800) != 0 && x3_gMainGlobals->sequenceEnable != 0) {
        x3_slotSetWordA(2, 1);
    } else {
        x3_slotSetWordA(2, 0);
    }
    if ((x3_gMainGlobals->sequenceFlags & 0x1000) != 0 && x3_gMainGlobals->sequenceEnable != 0) {
        x3_slotSetWordA(3, 1);
    } else {
        x3_slotSetWordA(3, 0);
    }
    x3_xglFontBindAtlas();
    x3_frame_anchor_set(ZR_ANCHOR_LEFT);
    if ((x3_gMainGlobals->sequenceFlags & 0x20) != 0 && x3_gMainGlobals->sequenceEnable != 0) {
        if (x3_StepDrawRun) {
            x3_frame_keep_replay(X3_KEEP_BATTLE_TABLES);
        } else if (zstep_active()) {
            x3_frame_keep_begin();
            x3_sceneDispatchGroupUpdate();
            x3_frame_keep_end(X3_KEEP_BATTLE_TABLES);
        } else {
            x3_sceneDispatchGroupUpdate();
        }
    }
    x3_frame_anchor_set(ZR_ANCHOR_RIGHT);
    if ((x3_gMainGlobals->sequenceFlags & 8) != 0 && x3_gMainGlobals->sequenceEnable != 0) {
        x3_layoutDrawCounterBox();
    }
    x3_frame_anchor_set(ZR_ANCHOR_CENTRE);
    if ((x3_gMainGlobals->sequenceFlags & 0x10) != 0 && x3_gMainGlobals->sequenceEnable != 0) {
        x3_effectPoolPlanePass();
    } else if (!x3_StepDrawRun) {
        x3_reticlesClearActors();
    }
    x3_frame_anchor_set(ZR_ANCHOR_LEFT);
    if ((x3_gMainGlobals->sequenceFlags & 2) != 0 && x3_gMainGlobals->sequenceEnable != 0) {
        x3_esEnGaugeDraw();
    }
    if ((x3_gMainGlobals->sequenceFlags & 1) != 0 && x3_gMainGlobals->sequenceEnable != 0) {
        x3_commandListTickModeBOff();
        x3_commandListTickModeB();
    }
    x3_frame_anchor_set(ZR_ANCHOR_RIGHT);
    x3_hudSlotPanelsDraw(1);
    x3_frame_anchor_set(ZR_ANCHOR_CENTRE);
    x3_targetPanelDraw(1);
    x3_actionBannerDraw();
    x3_xglFontBindAtlas();
    if ((x3_gMainGlobals->sequenceFlags & 0x40) != 0 && x3_gMainGlobals->sequenceEnable != 0) {
        savedAlphaScale = x3_xglFontGetAlphaScale();
        x3_xglFontSetAlphaScale(*(unsigned char *)&x3_gMainGlobals->textAlpha);
        x3_hudKeyGuideDraw(0xB);
        x3_xglFontSetAlphaScale(savedAlphaScale & 0xFF);
    }
    if ((x3_gMainGlobals->sequenceFlags & 0x80) != 0 && x3_gMainGlobals->sequenceEnable != 0) {
        x3_hudSheetFrameDraw();
    }
    if ((x3_gMainGlobals->sequenceFlags & 0x100) != 0 && x3_gMainGlobals->sequenceEnable != 0) {
        x3_damageMarkerATexts();
        x3_damageNumbersDraw();
    }
    x3_frame_anchor_set(ZR_ANCHOR_LEFT);
    x3_hitReadoutDraw();
    x3_frame_anchor_set(ZR_ANCHOR_CENTRE);
    x3_unitMarkersDraw();
    if ((x3_gMainGlobals->sequenceFlags & 0x2000) != 0 && x3_gMainGlobals->sequenceEnable != 0) {
        x3_frame_anchor_set(ZR_ANCHOR_LEFT);
        x3_layoutDrawCaptionBox();
        x3_frame_anchor_set(ZR_ANCHOR_CENTRE);
    }
    x3_analysisPanelDraw(1);
    x3_battleMessageDraw();
    x3_pointerRingDraw();
    x3_bannerDraw();
    x3_effectPoolTailsClearAll();
    x3_xglFontFlush();
    if (interp) {
        x3_gEsEnGaugePhase = savedGaugePhase;
        x3_gMainGlobals->counterBoxX = savedCounterBoxX;
        x3_gMainGlobals->counterBoxFade = savedCounterBoxFade;
        x3_gMainGlobals->textAlpha = savedTextAlpha;
    }
}

s32 x3_commandListGetCurrentField(void);

/* Returns the current pack field read through commandListGetCurrentField (the original leaves the result in the return
 * register and the bench reads it there). */
s32 x3_mainReadPackCurrentField(void) {
    return x3_commandListGetCurrentField();
}

void x3_commandListClearPendingFlag(void);
void x3_commandListModeAAppendEntry(PackCall *call);

/* Clears the pending flag, then appends callCount pack calls to mode A. */
void x3_packAppendCallsModeA(PackCall *calls, int callCount) {
    int i;

    x3_commandListClearPendingFlag();
    for (i = 0; i < callCount; i++) {
        x3_commandListModeAAppendEntry(&calls[i]);
    }
}

void x3_commandListClearStatusLatch(void);
void x3_commandListModeBAppendEntry(PackCall *call);

/* Clears the status latch, then appends callCount pack calls to mode B. */
void x3_packAppendCallsModeB(PackCall *calls, int callCount) {
    int i;

    x3_commandListClearStatusLatch();
    for (i = 0; i < callCount; i++) {
        x3_commandListModeBAppendEntry(&calls[i]);
    }
}

/* Binds the njState entry through esChoicePanelBind. */
void x3_mainSelectEntry(EsChoiceEntry *entry) {
    x3_esChoicePanelBind(entry);
}

void x3_njPlanePendingSet(int kind);
void x3_commandListArmModeB(void);

/* Sets the pending value for pack packMode 1..7 (0 for any other packMode) and arms pack packMode B. */
void x3_packSetModeAndArm(int packMode) {
    switch (packMode) {
    case 1:
        x3_njPlanePendingSet(1);
        x3_commandListArmModeB();
        return;
    case 2:
        x3_njPlanePendingSet(2);
        x3_commandListArmModeB();
        return;
    case 3:
        x3_njPlanePendingSet(7);
        x3_commandListArmModeB();
        return;
    case 4:
        x3_njPlanePendingSet(1);
        x3_commandListArmModeB();
        return;
    case 5:
        x3_njPlanePendingSet(8);
        x3_commandListArmModeB();
        return;
    case 6:
        x3_njPlanePendingSet(9);
        x3_commandListArmModeB();
        return;
    case 7:
        x3_njPlanePendingSet(10);
        x3_commandListArmModeB();
        return;
    }
    if (packMode < 1 || packMode > 7) {
        x3_njPlanePendingSet(0);
        x3_commandListArmModeB();
    }
}

void x3_commandListArmModeA(void);

/* Resets the plane ring strings, then arms pack mode A. */
void x3_mainActorPrepare(void) {
    x3_esEnGaugeResetStrings();
    x3_commandListArmModeA();
}

void x3_slotSetWordB(int slot, const char *value);
void x3_slotSetPairA(int slot, int a, int b);
void x3_slotSetCounterPairs(int slot, int a, int b);
void x3_slotSetPairB(int slot, int a, int b);
void x3_slotSetWordC(int slot, int value);
void x3_slotSetWordE(int slot, int value);
void x3_slotSetWordD(int slot, int value);
void x3_slotSetWordMaskedF(int slot, int value);
void x3_slotSetWordG(int slot, int value);
void x3_slotSetStyleBytes(int slot, SlotTail *tail);
void x3_slotSetWordH(int slot, int value);

/* Copies slotNumber-set record rec into slotNumber 0..3 for modes 1, 2, 3 and 5 and returns 1; other modes return 0. */
int x3_sceneSlotRecordApply(int packMode, SlotSetRecord *rec) {
    int slotNumber;

    if (packMode == 1) {
        x3_slotSetWordB(0, rec->field00);
        x3_slotSetPairA(0, rec->field04, rec->field08);
        x3_slotSetCounterPairs(0, rec->field0C, rec->field10);
        x3_slotSetPairB(0, rec->field14, rec->field18);
        x3_slotSetWordC(0, rec->field1C);
        x3_slotSetWordE(0, rec->field24);
        x3_slotSetWordD(0, rec->field28);
        x3_slotSetWordMaskedF(0, rec->field30);
        x3_slotSetWordG(0, rec->field34);
        x3_slotSetStyleBytes(0, &rec->tail);
        slotNumber = 0;
    } else if (packMode == 2) {
        x3_slotSetWordB(1, rec->field00);
        x3_slotSetPairA(1, rec->field04, rec->field08);
        x3_slotSetCounterPairs(1, rec->field0C, rec->field10);
        x3_slotSetPairB(1, rec->field14, rec->field18);
        x3_slotSetWordC(1, rec->field1C);
        x3_slotSetWordE(1, rec->field24);
        x3_slotSetWordD(1, rec->field28);
        x3_slotSetWordMaskedF(1, rec->field30);
        x3_slotSetWordG(1, rec->field34);
        x3_slotSetStyleBytes(1, &rec->tail);
        slotNumber = 1;
    } else if (packMode == 3) {
        x3_slotSetWordB(2, rec->field00);
        x3_slotSetPairA(2, rec->field04, rec->field08);
        x3_slotSetCounterPairs(2, rec->field0C, rec->field10);
        x3_slotSetPairB(2, rec->field14, rec->field18);
        x3_slotSetWordC(2, rec->field1C);
        x3_slotSetWordE(2, rec->field24);
        x3_slotSetWordD(2, rec->field28);
        x3_slotSetWordMaskedF(2, rec->field30);
        x3_slotSetWordG(2, rec->field34);
        x3_slotSetStyleBytes(2, &rec->tail);
        slotNumber = 2;
    } else if (packMode == 5) {
        x3_slotSetWordB(3, rec->field00);
        x3_slotSetPairA(3, rec->field04, rec->field08);
        x3_slotSetCounterPairs(3, rec->field0C, rec->field10);
        x3_slotSetPairB(3, rec->field14, rec->field18);
        x3_slotSetWordC(3, rec->field1C);
        x3_slotSetWordE(3, rec->field24);
        x3_slotSetWordD(3, rec->field28);
        x3_slotSetWordMaskedF(3, rec->field30);
        x3_slotSetWordG(3, rec->field34);
        x3_slotSetStyleBytes(3, &rec->tail);
        slotNumber = 3;
    } else {
        return 0;
    }
    x3_slotSetWordH(slotNumber, rec->field2C);
    return 1;
}

void x3_targetPanelSetInfoLevel(int storedByte);

/* Sets the target panel info level through targetPanelSetInfoLevel. */
void x3_targetPanelInfoLevelSet(signed char infoLevel) {
    x3_targetPanelSetInfoLevel(infoLevel);
}

void x3_slotSetDisplayModeAll(signed char displayMode);

/* Sets the display mode of all party panels through slotSetDisplayModeAll. */
void x3_partyPanelsSetDisplayMode(signed char displayMode) {
    x3_slotSetDisplayModeAll(displayMode);
}

void x3_commandListClearStates(void);

/* Clears all pack states through commandListClearStates. */
void x3_mainClearPackStates(void) {
    x3_commandListClearStates();
}

void x3_commandListClearStateA(void);

/* Clears pack state A through commandListClearStateA. */
void x3_mainClearPackStateA(void) {
    x3_commandListClearStateA();
}

void x3_commandListClearStateB(void);

/* Clears pack state B through commandListClearStateB. */
void x3_mainClearPackStateB(void) {
    x3_commandListClearStateB();
}

void x3_commandListTickStateA(void);

/* Ticks pack state A through commandListTickStateA. */
void x3_mainTickSubsystemC(void) {
    x3_commandListTickStateA();
}

void x3_commandListStepCurrent(s32 step);

/* Steps the current pack entry through commandListStepCurrent, which takes the step the caller passes. */
void x3_mainStepPackCurrent(s32 step) {
    x3_commandListStepCurrent(step);
}

void x3_commandListUpdateByState(void);
void x3_commandListCheckCurrentEntry(void);
void x3_commandListUpdateModeB(void);
void x3_commandListRefreshModeB(void);
void x3_commandListFinishCurrent(void);
void x3_commandListFlushCurrent(void);

/* Dispatches the pack update for packMode 1..6. */
void x3_packDispatchUpdate(int packMode) {
    switch (packMode) {
    case 1: x3_commandListUpdateByState(); return;
    case 2: x3_commandListCheckCurrentEntry(); return;
    case 4: x3_commandListRefreshModeB(); return;
    case 3: x3_commandListUpdateModeB(); return;
    case 5: x3_commandListFinishCurrent(); return;
    case 6: x3_commandListFlushCurrent(); break;
    }
}
