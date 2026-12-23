/* ---- head of former main/tu362.c ---- */
#include "common.h"
#include "x3_frame.h"
#include "zohar/zr.h"

typedef signed char s8;

typedef int s32;

void x3_bannerStart(void);
void x3_bannerSetIcon(s8 sceneLinkSetting);

/* ---- former main/tu362.c ---- */
void x3_startBonusBannerShow(s8 sceneLinkFlag) {
    x3_bannerSetIcon(sceneLinkFlag);
    x3_bannerStart();
}

void x3_bannerStop(void);

/* Clears the start bonus banner counters (bannerStop). */
void x3_flushPending(void) {
    x3_bannerStop();
}

static s8 gSceneSharedMode;

/* Stores the shared scene mode byte in gSceneSharedMode. */
void x3_sceneSharedModeSet(s8 sceneSharedMode) {
    gSceneSharedMode = sceneSharedMode;
}

typedef unsigned char u8;

typedef float f32;

typedef short s16;

#include "main/njPlane.h"
#include "shared.h"
#include "main/hudPanels.h"
#include "main/hudSequence.h"
#include "main/xgl_pad.h"
#include "main/planeHost.h"
#include "main/partyRoster.h"
#include "main/sceneStateBlock.h"
#include "main/battleHudWidgets.h"
#include "main/battleMarkerData.h"
#include "main/xenoActor.h"
#include "main/xgl_matrix_stack.h"
#include "main/xgl_2.h"
#include "x3_nj_draw.h"
#include "main/menuStatusWindows.h"
#include "main/xglFontDraw.h"
#include "main/fontQueue.h"
#include "main/fontSprite.h"
#include "main/sineWaves.h"
#include "main/step_loop.h"
#include "main/xgl_thread.h"
#include "ov02/battle_text.h"
#include "zohar/zstep.h"

void x3_drawEntryReset(DrawEntry *drawEntry);
void x3_drawEntrySetPosition(DrawEntry *drawEntry, s32 x, s32 y);
void x3_drawEntrySetLength(DrawEntry *drawEntry, s32 length);
void x3_drawEntrySetAlpha(DrawEntry *drawEntry, s32 alpha);
void x3_drawEntrySetScale(DrawEntry *drawEntry, s32 fill);
void x3_drawEntrySetFlag(DrawEntry *drawEntry, s8 palette);
void x3_hudGaugeBarDraw(DrawEntry *drawEntry);
const char *x3_hudTextLookup(s32 index);
void x3_njPlaneQueueTexturedRect(NjPlane *plane);
void x3_njPlaneSetBounds(NjPlane *plane, s32 boundX, s32 boundY, s32 boundWidth, s32 boundHeight);
void x3_slotSetLevel(SlotRecord *levelSlot, f32 level);
void x3_slotSetPosition(SlotRecord *positionedSlot, f32 x, f32 y);
extern s32 x3_gSlotLayoutTableA[];
extern s32 x3_gSlotLayoutTableB[];
SlotRecord x3_gLayoutSlotRecords[3];
void x3_slotSetHomePosition(SlotRecord *slot, f32 x, f32 y);

/* The global slot record of the target panel, the record after the three party panels of gLayoutSlotRecords. */
SlotRecord x3_gTargetPanel[1];

/* Places the three visible slots for layoutIndex from table A, or table B when useSecondTable
   is set (slotSetHomePosition for A, slotSetPosition for B). */
void x3_slotLayoutUpdate(s32 layoutIndex, s32 useSecondTable) {
    f32 layoutIndexFloat;
    f32 minPosition0;
    f32 minPosition1;
    f32 minPosition2;
    f32 slotOffset0;
    f32 slotOffset1;
    f32 position0;
    f32 position1;
    f32 position2;
    f32 levelScale;
    SlotRecord *secondVisibleSlot;
    SlotRecord *thirdVisibleSlot;

    if (useSecondTable != 0) {
        f32 layoutIndexFloat;
        f32 minPosition0;
        f32 minPosition1;
        f32 minPosition2;
        f32 slotOffset0;
        f32 slotOffset1;
        f32 position0;
        f32 position1;
        f32 position2;
        f32 levelScale;
        SlotRecord *secondVisibleSlot;
        SlotRecord *thirdVisibleSlot;

        layoutIndexFloat = (f32)layoutIndex;
        minPosition0 = (f32)x3_gSlotLayoutTableB[0];
        slotOffset0 = layoutIndexFloat - 4.0f;
        position0 = minPosition0 - (slotOffset0 * 10.0f);
        if (position0 < minPosition0) {
            position0 = minPosition0;
        }
        levelScale = 19.166666f;
        x3_slotSetPosition(x3_gLayoutSlotRecords, position0, (f32)x3_gSlotLayoutTableB[1]);
        x3_slotSetLevel(x3_gLayoutSlotRecords, (layoutIndexFloat - 2.0f) * levelScale);
        minPosition1 = (f32)x3_gSlotLayoutTableB[2];
        slotOffset1 = layoutIndexFloat - 6.0f;
        position1 = minPosition1 - (slotOffset1 * 10.0f);
        if (position1 < minPosition1) {
            position1 = minPosition1;
        }
        secondVisibleSlot = &x3_gLayoutSlotRecords[1];
        x3_slotSetPosition(secondVisibleSlot, position1, (f32)x3_gSlotLayoutTableB[3]);
        x3_slotSetLevel(secondVisibleSlot, slotOffset0 * levelScale);
        minPosition2 = (f32)x3_gSlotLayoutTableB[4];
        position2 = minPosition2 - ((layoutIndexFloat - 8.0f) * 10.0f);
        if (position2 < minPosition2) {
            position2 = minPosition2;
        }
        thirdVisibleSlot = &x3_gLayoutSlotRecords[2];
        x3_slotSetPosition(thirdVisibleSlot, position2, (f32)x3_gSlotLayoutTableB[5]);
        x3_slotSetLevel(thirdVisibleSlot, slotOffset1 * levelScale);
        return;
    }
    layoutIndexFloat = (f32)layoutIndex;
    minPosition0 = (f32)x3_gSlotLayoutTableA[0];
    slotOffset0 = layoutIndexFloat - 4.0f;
    position0 = minPosition0 - (slotOffset0 * 10.0f);
    if (position0 < minPosition0) {
        position0 = minPosition0;
    }
    levelScale = 19.166666f;
    x3_slotSetHomePosition(x3_gLayoutSlotRecords, position0, (f32)x3_gSlotLayoutTableA[1]);
    x3_slotSetLevel(x3_gLayoutSlotRecords, (layoutIndexFloat - 2.0f) * levelScale);
    minPosition1 = (f32)x3_gSlotLayoutTableA[2];
    slotOffset1 = layoutIndexFloat - 6.0f;
    position1 = minPosition1 - (slotOffset1 * 10.0f);
    if (position1 < minPosition1) {
        position1 = minPosition1;
    }
    secondVisibleSlot = &x3_gLayoutSlotRecords[1];
    x3_slotSetHomePosition(secondVisibleSlot, position1, (f32)x3_gSlotLayoutTableA[3]);
    x3_slotSetLevel(secondVisibleSlot, slotOffset0 * levelScale);
    minPosition2 = (f32)x3_gSlotLayoutTableA[4];
    position2 = minPosition2 - ((layoutIndexFloat - 8.0f) * 10.0f);
    if (position2 < minPosition2) {
        position2 = minPosition2;
    }
    thirdVisibleSlot = &x3_gLayoutSlotRecords[2];
    x3_slotSetHomePosition(thirdVisibleSlot, position2, (f32)x3_gSlotLayoutTableA[5]);
    x3_slotSetLevel(thirdVisibleSlot, slotOffset1 * levelScale);
}

typedef struct FloatPair {
    f32 x;
    f32 y;
} FloatPair;

extern s32 x3_gHudOffsetLimits[];
s32 x3_hudSlotOffsetClamp(s32 index, FloatPair pair);
s32 x3_stateSlotStoreClamped(s32 index, s32 unclampedValue);

/* Sets the four slot pairs and the four clamped stored values from one counter (0..100); returns
   the result of the last pair call. tu357 sceneLevelStep passes its counterA and keeps the result. */
s32 x3_sceneSlotPairsUpdate(s32 counter) {
    FloatPair pairs[4];
    s32 *layoutTable;
    s32 lastPairResult;
    f32 counterFloat;
    f32 counterScale;

    layoutTable = x3_gHudOffsetLimits;
    counterFloat = (f32)counter;
    counterScale = 19.166666f;
    pairs[0].x = counterFloat * 10.0f;
    pairs[1].x = (counterFloat - 2.0f) * 10.0f;
    pairs[2].x = (counterFloat - 4.0f) * 10.0f;
    pairs[3].x = (counterFloat - 6.0f) * 10.0f;
    pairs[0].y = (f32)layoutTable[1];
    pairs[1].y = (f32)layoutTable[3];
    pairs[2].y = (f32)layoutTable[5];
    pairs[3].y = (f32)layoutTable[7];
    x3_hudSlotOffsetClamp(0, pairs[0]);
    x3_hudSlotOffsetClamp(1, pairs[1]);
    x3_hudSlotOffsetClamp(2, pairs[2]);
    lastPairResult = x3_hudSlotOffsetClamp(3, pairs[3]);
    x3_stateSlotStoreClamped(0, (s32)(counterFloat * counterScale));
    x3_stateSlotStoreClamped(1, (s32)((counterFloat - 2.0f) * counterScale));
    x3_stateSlotStoreClamped(2, (s32)((counterFloat - 4.0f) * counterScale));
    x3_stateSlotStoreClamped(3, (s32)((counterFloat - 6.0f) * counterScale));
    return lastPairResult;
}

/* Zeroes the four fade words of the command list A state. */
void x3_stateTailClear(s32 state) {
    x3_gCommandListA.fade[0] = 0;
    x3_gCommandListA.fade[1] = 0;
    x3_gCommandListA.fade[2] = 0;
    x3_gCommandListA.fade[3] = 0;
}

static s32 gSelectedPanelChanged;

/* Returns 1 when the selected panel changed in the last sceneSlotPairUpdate (gSelectedPanelChanged), else 0. */
s32 x3_counterGetValue(void) {
    return gSelectedPanelChanged;
}

static s8 gSelectedSlot[3];
static f32 gPulsePhase;
static s32 gPlaneLevel;
static f32 gPulseScale;

void x3_slotRecordReinit(SlotRecord *slot);
void x3_labelRecordReset(void);

/* Resets the three visible slot records, the label record and the pulse and slot globals. */
void x3_slotSystemReset(void) {
    s32 slotIndex;

    for (slotIndex = 0; slotIndex < 3; slotIndex++) {
        x3_slotRecordReinit(&x3_gLayoutSlotRecords[slotIndex]);
    }
    x3_labelRecordReset();
    gSelectedSlot[0] = 0;
    gPulsePhase = 0;
    gPlaneLevel = 0;
    gPulseScale = 0;
}

/* Returns the record of a visible slot (index 0..2), or the target panel record for any other index. */
SlotRecord *x3_slotRecordFetch(s32 visibleSlotIndex) {
    if (visibleSlotIndex < 3) {
        return &x3_gLayoutSlotRecords[visibleSlotIndex];
    }
    return x3_gTargetPanel;
}

/* The slot setters below store one word of the record of a visible slot (index 0..2) or of the target panel for any
   other index. The original reached the visible slots through one label per word and the target panel through
   another, which were the same member of the same record. */

/* Stores storedWord in the shown flag. */
void x3_slotSetWordA(s32 visibleSlotIndex, s32 storedWord) {
    x3_slotRecordFetch(visibleSlotIndex)->gaugesShown = storedWord;
}

/* Stores the panel text. */
void x3_slotSetWordB(s32 visibleSlotIndex, const char *storedText) {
    x3_slotRecordFetch(visibleSlotIndex)->textRef = storedText;
}

/* Stores the pair (pairFirst, pairSecond) in the pairA words. */
void x3_slotSetPairA(s32 visibleSlotIndex, s32 pairFirst, s32 pairSecond) {
    SlotRecord *slot = x3_slotRecordFetch(visibleSlotIndex);

    slot->pairAFirst = pairFirst;
    slot->pairASecond = pairSecond;
}

/* Stores the pair in the pairC words, the counter pair. */
void x3_slotSetCounterPairs(s32 visibleSlotIndex, s32 pairFirst, s32 pairSecond) {
    SlotRecord *slot = x3_slotRecordFetch(visibleSlotIndex);

    slot->pairCFirst = pairFirst;
    slot->pairCSecond = pairSecond;
}

/* Stores the pair (pairFirst, pairSecond) in the pairB words. */
void x3_slotSetPairB(s32 visibleSlotIndex, s32 pairFirst, s32 pairSecond) {
    SlotRecord *slot = x3_slotRecordFetch(visibleSlotIndex);

    slot->pairBFirst = pairFirst;
    slot->pairBSecond = pairSecond;
}

/* Stores storedWord in the table C word (stepStart). */
void x3_slotSetWordC(s32 visibleSlotIndex, s32 storedWord) {
    x3_slotRecordFetch(visibleSlotIndex)->stepStart = storedWord;
}

/* Stores storedWord in the table D word. */
void x3_slotSetWordD(s32 visibleSlotIndex, s32 storedWord) {
    x3_slotRecordFetch(visibleSlotIndex)->wordD = storedWord;
}

/* Stores storedWord in the table E word (the linked index). */
void x3_slotSetWordE(s32 visibleSlotIndex, s32 storedWord) {
    x3_slotRecordFetch(visibleSlotIndex)->wordE = storedWord;
}

/* Stores storedWord in the table F word (maskA) with bits 20..23 cleared (mask 0xFF0FFFFF) for a visible slot (index
   0..2), and as it is for the target panel. */
void x3_slotSetWordMaskedF(s32 visibleSlotIndex, s32 storedWord) {
    if (visibleSlotIndex < 3) {
        x3_gLayoutSlotRecords[visibleSlotIndex].maskA = storedWord & 0xFF0FFFFF;
        return;
    }
    x3_gTargetPanel->maskA = storedWord;
}

/* Stores storedWord in the table G word (maskB). */
void x3_slotSetWordG(s32 visibleSlotIndex, s32 storedWord) {
    x3_slotRecordFetch(visibleSlotIndex)->maskB = storedWord;
}

/* Copies five style bytes into the slot record; the source order 0, 1, 3, 2, 4 is the record order of the data. */
void x3_slotSetStyleBytes(s32 visibleSlotIndex, SlotTail *tail) {
    const u8 *styleSource = (const u8 *)tail;
    SlotRecord *slot = x3_slotRecordFetch(visibleSlotIndex);

    slot->shade[0] = styleSource[0];
    slot->shade[1] = styleSource[1];
    slot->shade[2] = styleSource[3];
    slot->shade[3] = styleSource[2];
    slot->shade[4] = styleSource[4];
}

/* Stores storedWord in the table H word (maskC). */
void x3_slotSetWordH(s32 visibleSlotIndex, s32 storedWord) {
    x3_slotRecordFetch(visibleSlotIndex)->maskC = storedWord;
}

/* Selects the current slot in gSelectedSlot[0]; an index of 3 or more selects 3 (none). */
void x3_slotSelectCurrent(s32 slotIndex) {
    if (slotIndex < 3) {
        gSelectedSlot[0] = slotIndex;
    } else {
        gSelectedSlot[0] = 3;
    }
}

/* Returns the table E word of the selected slot (gSelectedSlot), or 0 when it is out of range. */
s32 x3_slotGetCurrentWordE(void) {
    if (gSelectedSlot[0] < 3) {
        return x3_gLayoutSlotRecords[gSelectedSlot[0]].wordE;
    }
    return 0;
}

/* Returns the shown flag of a visible slot (index 0..2) or of the target panel. */
s32 x3_slotGetWordA(s32 visibleSlotIndex) {
    return x3_slotRecordFetch(visibleSlotIndex)->gaugesShown;
}

/* Calls njStringLayoutAll on the text string of a visible slot (index 0..2) or of the target panel. */
s32 x3_slotQueryI(s32 visibleSlotIndex) {
    return x3_njStringLayoutAll(&x3_slotRecordFetch(visibleSlotIndex)->text);
}

/* Returns home_x of slot record 0 (gLayoutSlotRecords). */
f32 x3_partyPanelHomeX(void) {
    return x3_gLayoutSlotRecords[0].home_x;
}

/* Returns the table E word of a visible slot (index 0..2) or of the target panel. */
s32 x3_slotGetWordE(s32 visibleSlotIndex) {
    return x3_slotRecordFetch(visibleSlotIndex)->wordE;
}

/* Places the three visible slots: layout table A for mode 0 (slotSetHomePosition), table B for mode 1
 * (slotSetPosition). */
void x3_slotLayoutPlaceAll(s32 layoutMode) {
    switch (layoutMode) {
    case 0:
        x3_slotSetHomePosition(&x3_gLayoutSlotRecords[0], (f32)x3_gSlotLayoutTableA[0], (f32)x3_gSlotLayoutTableA[1]);
        x3_slotSetHomePosition(&x3_gLayoutSlotRecords[1], (f32)x3_gSlotLayoutTableA[2], (f32)x3_gSlotLayoutTableA[3]);
        x3_slotSetHomePosition(&x3_gLayoutSlotRecords[2], (f32)x3_gSlotLayoutTableA[4], (f32)x3_gSlotLayoutTableA[5]);
        return;
    case 1:
        x3_slotSetPosition(&x3_gLayoutSlotRecords[0], (f32)x3_gSlotLayoutTableB[0], (f32)x3_gSlotLayoutTableB[1]);
        x3_slotSetPosition(&x3_gLayoutSlotRecords[1], (f32)x3_gSlotLayoutTableB[2], (f32)x3_gSlotLayoutTableB[3]);
        x3_slotSetPosition(&x3_gLayoutSlotRecords[2], (f32)x3_gSlotLayoutTableB[4], (f32)x3_gSlotLayoutTableB[5]);
        break;
    }
}

float x3_xglSin(float angle);

void x3_hudSlotSecondUpdate(SlotRecord *slot);

void x3_hudSlotFourthUpdate(SlotRecord *s);
void x3_targetPanelUpdate(s8 flag);

/* Advances the pulse phase (gPulsePhase by 0.19634955f, wrapped at 6.2831855f), updates the pulse level and
   factor, then draws the three visible slots for drawMode 0 or 1. */
void x3_slotPulseUpdate(s32 drawMode) {
    gPulsePhase += 0.19634955f;
    if (6.2831855f < gPulsePhase) {
        gPulsePhase = 0.0f;
    }
    gPlaneLevel = (s32)((x3_xglSin(gPulsePhase) + 1.0f) * 16.0f);
    gPulseScale = x3_xglSin(gPulsePhase) + 1.0f;
    switch (drawMode) {
    case 0:
        x3_hudSlotSecondUpdate(&x3_gLayoutSlotRecords[0]);
        x3_hudSlotSecondUpdate(&x3_gLayoutSlotRecords[1]);
        x3_hudSlotSecondUpdate(&x3_gLayoutSlotRecords[2]);
        x3_targetPanelUpdate(0);
        return;
    case 1:
        x3_hudSlotFourthUpdate(&x3_gLayoutSlotRecords[0]);
        x3_hudSlotFourthUpdate(&x3_gLayoutSlotRecords[1]);
        x3_hudSlotFourthUpdate(&x3_gLayoutSlotRecords[2]);
        x3_targetPanelUpdate(1);
        break;
    }
}

const s32 x3_gPlaneOffsetTable[16] = {-2, 0, -1, -1, 0, -2, 1, -1, 2, 0, 1, 1, 0, 2, -1, 1};

const f32 x3_gF32PairZeroTwo[2] = {0.0f, 2.0f};

const s32 x3_gHudRingOffsets[18] = {-2, 0, -1, -1, 0, -2, 1, -1, 2, 0, 1, 1, 0, 2, -1, 1, 0, 0};

void x3_xglFontBindAtlas();
void x3_njPlaneInit(NjPlane *plane);
void x3_njPlaneSetOffset(NjPlane *plane, f32 x, f32 y);
void x3_njPlaneSetLevel(NjPlane *plane, f32 level);
void x3_njPlaneSetMode(NjPlane *plane, s32 mode);
void x3_njPlaneDrawGlyph();

/* Draws eight plane glyphs around the anchored slot's anchor position plus gPlaneOffsetTable,
   when draw_count is positive. */
void x3_slotDrawPlanes(SlotRecord *anchoredSlot) {
    NjPlaneWithTail planeBuffer;
    s32 base_x;
    s32 base_y;
    s32 offset_x;
    s32 offset_y;
    s32 plane_index;
    const s32 *planeOffsets;

    base_x = (s32)(anchoredSlot->anchor_x + 30.0f);
    base_y = (s32)(anchoredSlot->anchor_y + 5.0f);
    if (anchoredSlot->draw_count > 0) {
        x3_xglFontBindAtlas();
        planeOffsets = x3_gPlaneOffsetTable;
        for (plane_index = 0; plane_index < 8; plane_index++) {
            x3_njPlaneInit(&planeBuffer.plane);
            x3_njPlaneSetTint(&planeBuffer.plane, 128.0f, 128.0f, 128.0f);
            x3_njPlaneSetLevel(&planeBuffer.plane, (f32)gPlaneLevel);
            x3_njPlaneSetMode(&planeBuffer.plane, 0x22);
            offset_x = planeOffsets[0];
            offset_y = planeOffsets[1];
            planeOffsets += 2;
            x3_njPlaneSetOffset(&planeBuffer.plane, (f32)(base_x + offset_x), (f32)(base_y + offset_y));
            x3_njPlaneDrawGlyph(&planeBuffer.plane, 0x89, 0);
        }
    }
}

#include "main/selectPanel.h"

typedef struct NjPlaneBuffer {
    NjPlane plane;
    u8 planeMatrix[0x40];
} NjPlaneBuffer;

SlotRecord;
void x3_hudSlotThirdDrawRing(SlotRecord *slot);

/* Font coordinates: sub-pixel units, 8-aligned, offset to the screen origin. */
#define FONT_SCREEN_X(value) ((((s32)(value) << 4) + 0x6FF8) & 0xFFF8)
#define FONT_SCREEN_Y(value) ((((s32)(value) << 4) + 0x71F8) & 0xFFF8)

/* Draws the three visible HUD slot panels, labels, counters and status glyphs for mode 0 or 1, saving and restoring
 * font state. */
void x3_hudSlotPanelsDraw(s32 mode) {
    NjPlaneBuffer planeBuffers[3];
    s32 visibleSlotIndex;
    s32 savedColor;
    s32 savedMask;
    s32 level;
    s32 labelAlpha;
    s32 step;

    savedColor = x3_xglFontGetDepthIndex();
    x3_xglFontSetDepthIndex(0xFFFF01);
    savedMask = x3_xglFontGetStateMask();
    switch (mode) {
    case 0:
        for (visibleSlotIndex = 0; visibleSlotIndex < 3; visibleSlotIndex++) {
            if (x3_gLayoutSlotRecords[visibleSlotIndex].textRef == 0) {
                continue;
            }
            level = x3_gLayoutSlotRecords[visibleSlotIndex].level;
            if (level > 64) {
                level = 64;
            }
            x3_njPlaneInit(&planeBuffers[visibleSlotIndex].plane);
            x3_njPlaneSetSize(&planeBuffers[visibleSlotIndex].plane,
                              (f32)(0x200 - x3_gSlotLayoutTableA[visibleSlotIndex * 2]), 21.0f);
            x3_njPlaneSetOffset(&planeBuffers[visibleSlotIndex].plane, x3_gLayoutSlotRecords[visibleSlotIndex].home_x,
                                x3_gLayoutSlotRecords[visibleSlotIndex].home_y);
            x3_njPlaneSetLevel(&planeBuffers[visibleSlotIndex].plane, (f32)level);
            x3_fontQueueColorState((s32)((long long)x3_gLayoutSlotRecords[visibleSlotIndex].level << 24 | 0x808080));
            if (x3_gLayoutSlotRecords[visibleSlotIndex].gaugesShown != 0) {
                s32 textAlpha;
                x3_fontQueueDepthTest(0);
                if (visibleSlotIndex == gSelectedSlot[0]) {
                    x3_njPlaneSetLevel(&planeBuffers[visibleSlotIndex].plane, (f32)(x3_sineWaveFastGet() + 42));
                    x3_njPlaneSetTint(&planeBuffers[visibleSlotIndex].plane, 95.0f, 255.0f, 227.0f);
                    x3_njPlaneQueueTexturedRect(&planeBuffers[visibleSlotIndex].plane);
                    x3_njStringSetTint(&x3_gLayoutSlotRecords[visibleSlotIndex].text, 0x80767B5D);
                } else {
                    x3_njPlaneSetTint(&planeBuffers[visibleSlotIndex].plane, 0.0f, 0.0f, 0.0f);
                    x3_njPlaneQueueTexturedRect(&planeBuffers[visibleSlotIndex].plane);
                    x3_njStringSetTint(&x3_gLayoutSlotRecords[visibleSlotIndex].text, 0x80626262);
                }
                if (x3_gEffectPool[0].refreshFlag != 0 && x3_gTargetPanel->wordE < 18) {
                    if (x3_gEffectPool[1].refreshFlag != 0) {
                        x3_njPlaneSetLevel(&planeBuffers[visibleSlotIndex].plane, (f32)(x3_sineWaveFastGet() + 42));
                        x3_njPlaneSetTint(&planeBuffers[visibleSlotIndex].plane, 95.0f, 128.0f, 255.0f);
                        x3_njPlaneQueueTexturedRect(&planeBuffers[visibleSlotIndex].plane);
                        x3_njStringSetTint(&x3_gLayoutSlotRecords[visibleSlotIndex].text, 0x80767B5D);
                    } else if (x3_gLayoutSlotRecords[visibleSlotIndex].wordE == x3_gTargetPanel->wordE) {
                        x3_njPlaneSetLevel(&planeBuffers[visibleSlotIndex].plane, (f32)(x3_sineWaveFastGet() + 42));
                        x3_njPlaneSetTint(&planeBuffers[visibleSlotIndex].plane, 95.0f, 128.0f, 255.0f);
                        x3_njPlaneQueueTexturedRect(&planeBuffers[visibleSlotIndex].plane);
                        x3_njStringSetTint(&x3_gLayoutSlotRecords[visibleSlotIndex].text, 0x80767B5D);
                    }
                }
                x3_hudGaugeBarDraw(&x3_gLayoutSlotRecords[visibleSlotIndex].labelEntryC);
                if (x3_gLayoutSlotRecords[visibleSlotIndex].displayMode == 0 &&
                    x3_gLayoutSlotRecords[visibleSlotIndex].slideStep == 0) {
                    textAlpha = x3_gLayoutSlotRecords[visibleSlotIndex].level;
                } else {
                    textAlpha = x3_gLayoutSlotRecords[visibleSlotIndex].draw_count;
                }
                x3_hudGaugeBarDraw(&x3_gLayoutSlotRecords[visibleSlotIndex].label);
                x3_hudGaugeBarDraw(&x3_gLayoutSlotRecords[visibleSlotIndex].labelEntryB);
                x3_xglFontBindAtlas();
                x3_fontQueueColorState((s32)((long long)textAlpha << 24 | 0x545934));
                x3_xglFontDrawStringScaled(FONT_SCREEN_X(x3_gLayoutSlotRecords[visibleSlotIndex].label_x),
                                           FONT_SCREEN_Y(x3_gLayoutSlotRecords[visibleSlotIndex].label_y),
                                           x3_hudTextLookup(0), 13);
                x3_fontQueueColorState((s32)((long long)textAlpha << 24 | 0x562E2D));
                x3_xglFontDrawStringScaled(FONT_SCREEN_X(x3_gLayoutSlotRecords[visibleSlotIndex].anchor_x),
                                           FONT_SCREEN_Y(x3_gLayoutSlotRecords[visibleSlotIndex].anchor_y),
                                           x3_hudTextLookup(1), 13);
                if (x3_gLayoutSlotRecords[visibleSlotIndex].pairAFirst == 0) {
                    x3_fontQueueColorState((s32)((long long)textAlpha << 24 | 0x80));
                } else if (x3_gLayoutSlotRecords[visibleSlotIndex].pairAFirst * 4 <=
                           x3_gLayoutSlotRecords[visibleSlotIndex].pairASecond) {
                    x3_fontQueueColorState((s32)((long long)textAlpha << 24 | 0x146771));
                } else {
                    x3_fontQueueColorState((s32)((long long)textAlpha << 24 | 0x808080));
                }
                x3_xglFontDrawDigits(FONT_SCREEN_X(x3_gLayoutSlotRecords[visibleSlotIndex].counter_x),
                                     FONT_SCREEN_Y(x3_gLayoutSlotRecords[visibleSlotIndex].counter_y),
                                     x3_gLayoutSlotRecords[visibleSlotIndex].pairAFirst, 15);
                x3_fontQueueColorState((s32)((long long)textAlpha << 24 | 0x808080));
                x3_xglFontDrawDigits(FONT_SCREEN_X(x3_gLayoutSlotRecords[visibleSlotIndex].number_x),
                                     FONT_SCREEN_Y(x3_gLayoutSlotRecords[visibleSlotIndex].number_y),
                                     x3_gLayoutSlotRecords[visibleSlotIndex].pairCFirst, 15);
                x3_njStringSetLineText(&x3_gLayoutSlotRecords[visibleSlotIndex].text,
                                       x3_gLayoutSlotRecords[visibleSlotIndex].textRef);
                x3_njStringDraw(&x3_gLayoutSlotRecords[visibleSlotIndex].text);
                x3_njStringDraw(&x3_gLayoutSlotRecords[visibleSlotIndex].labelString);
                x3_fontQueueColorState(0x808080);
                x3_njPlaneDrawGlyph(&x3_gLayoutSlotRecords[visibleSlotIndex].planes[10].plane, 124, 0);
                x3_njPlaneDrawGlyph(&x3_gLayoutSlotRecords[visibleSlotIndex].planes[11].plane, 125, 0);
            }
            x3_gLayoutSlotRecords[visibleSlotIndex].lastMode = x3_gLayoutSlotRecords[visibleSlotIndex].displayMode;
        }
        break;
    case 1:
        for (visibleSlotIndex = 0; visibleSlotIndex < 3; visibleSlotIndex++) {
            if (x3_gLayoutSlotRecords[visibleSlotIndex].textRef == 0) {
                continue;
            }
            level = x3_gLayoutSlotRecords[visibleSlotIndex].level;
            if (level > 64) {
                level = 64;
            }
            x3_njPlaneInit(&planeBuffers[visibleSlotIndex].plane);
            x3_njPlaneSetSize(&planeBuffers[visibleSlotIndex].plane,
                              (f32)(0x200 - x3_gSlotLayoutTableB[visibleSlotIndex * 2]), 21.0f);
            x3_njPlaneSetOffset(&planeBuffers[visibleSlotIndex].plane, x3_gLayoutSlotRecords[visibleSlotIndex].home_x,
                                x3_gLayoutSlotRecords[visibleSlotIndex].home_y);
            x3_njPlaneSetLevel(&planeBuffers[visibleSlotIndex].plane, (f32)level);
            x3_fontQueueColorState((s32)((long long)x3_gLayoutSlotRecords[visibleSlotIndex].level << 24 | 0x808080));
            if (x3_gLayoutSlotRecords[visibleSlotIndex].gaugesShown != 0) {
                x3_fontQueueDepthTest(0);
                if (visibleSlotIndex == gSelectedSlot[0]) {
                    x3_njPlaneSetLevel(&planeBuffers[visibleSlotIndex].plane, (f32)(x3_sineWaveFastGet() + 42));
                    x3_njPlaneSetTint(&planeBuffers[visibleSlotIndex].plane, 95.0f, 255.0f, 227.0f);
                    x3_njPlaneQueueTexturedRect(&planeBuffers[visibleSlotIndex].plane);
                    x3_njStringSetTint(&x3_gLayoutSlotRecords[visibleSlotIndex].text, 0x80767B5D);
                } else {
                    x3_njPlaneSetTint(&planeBuffers[visibleSlotIndex].plane, 0.0f, 0.0f, 0.0f);
                    x3_njPlaneQueueTexturedRect(&planeBuffers[visibleSlotIndex].plane);
                    x3_njStringSetTint(&x3_gLayoutSlotRecords[visibleSlotIndex].text, 0x80626262);
                }
                if (x3_gEffectPool[0].refreshFlag != 0 && x3_gTargetPanel->wordE < 18) {
                    if (x3_gEffectPool[1].refreshFlag != 0) {
                        x3_njPlaneSetLevel(&planeBuffers[visibleSlotIndex].plane, (f32)(x3_sineWaveFastGet() + 42));
                        x3_njPlaneSetTint(&planeBuffers[visibleSlotIndex].plane, 95.0f, 128.0f, 255.0f);
                        x3_njPlaneQueueTexturedRect(&planeBuffers[visibleSlotIndex].plane);
                        x3_njStringSetTint(&x3_gLayoutSlotRecords[visibleSlotIndex].text, 0x80767B5D);
                    } else if (x3_gLayoutSlotRecords[visibleSlotIndex].wordE == x3_gTargetPanel->wordE) {
                        x3_njPlaneSetLevel(&planeBuffers[visibleSlotIndex].plane, (f32)(x3_sineWaveFastGet() + 42));
                        x3_njPlaneSetTint(&planeBuffers[visibleSlotIndex].plane, 95.0f, 128.0f, 255.0f);
                        x3_njPlaneQueueTexturedRect(&planeBuffers[visibleSlotIndex].plane);
                        x3_njStringSetTint(&x3_gLayoutSlotRecords[visibleSlotIndex].text, 0x80767B5D);
                    }
                }
                if (x3_gLayoutSlotRecords[visibleSlotIndex].displayMode == 0 &&
                    x3_gLayoutSlotRecords[visibleSlotIndex].slideStep == 0) {
                    labelAlpha = x3_gLayoutSlotRecords[visibleSlotIndex].level;
                } else {
                    labelAlpha = x3_gLayoutSlotRecords[visibleSlotIndex].draw_count;
                }
                x3_hudGaugeBarDraw(&x3_gLayoutSlotRecords[visibleSlotIndex].label);
                x3_xglFontBindAtlas();
                x3_fontQueueColorState((s32)((long long)labelAlpha << 24 | 0x545934));
                x3_xglFontDrawStringScaled(FONT_SCREEN_X(x3_gLayoutSlotRecords[visibleSlotIndex].label_x),
                                           FONT_SCREEN_Y(x3_gLayoutSlotRecords[visibleSlotIndex].label_y),
                                           x3_hudTextLookup(0), 13);
                if (x3_gLayoutSlotRecords[visibleSlotIndex].pairAFirst == 0) {
                    x3_fontQueueColorState((s32)((long long)labelAlpha << 24 | 0x80));
                } else if (x3_gLayoutSlotRecords[visibleSlotIndex].pairAFirst * 4 <=
                           x3_gLayoutSlotRecords[visibleSlotIndex].pairASecond) {
                    x3_fontQueueColorState((s32)((long long)labelAlpha << 24 | 0x146771));
                } else {
                    x3_fontQueueColorState((s32)((long long)labelAlpha << 24 | 0x808080));
                }
                x3_xglFontDrawDigits(FONT_SCREEN_X(x3_gLayoutSlotRecords[visibleSlotIndex].counter_x),
                                     FONT_SCREEN_Y(x3_gLayoutSlotRecords[visibleSlotIndex].counter_y),
                                     x3_gLayoutSlotRecords[visibleSlotIndex].pairAFirst, 15);
                x3_fontQueueColorState((s32)((long long)labelAlpha << 24 | 0x808080));
                if (x3_gLayoutSlotRecords[visibleSlotIndex].stepStart != 0 &&
                    x3_gLayoutSlotRecords[visibleSlotIndex].pairAFirst > 0) {
                    step = x3_gLayoutSlotRecords[visibleSlotIndex].stepStart - 1;
                    if (step > 2) {
                        step = 2;
                    }
                    if (step < 0) {
                        step = 0;
                    }
                    x3_njPlaneDrawGlyph(&x3_gLayoutSlotRecords[visibleSlotIndex].planes[0].plane, 36, 0);
                    x3_njPlaneDrawGlyph(&x3_gLayoutSlotRecords[visibleSlotIndex].planes[2].plane, step + 128, 0);
                    x3_slotDrawPlanes((SlotRecord *)&x3_gLayoutSlotRecords[visibleSlotIndex]);
                } else {
                    if (labelAlpha > 96) {
                        labelAlpha = 96;
                    }
                    x3_njPlaneDrawGlyph(&x3_gLayoutSlotRecords[visibleSlotIndex].planes[0].plane, 32, 0);
                    if (x3_gLayoutSlotRecords[visibleSlotIndex].stage == 0) {
                        x3_njPlaneDrawGlyph(&x3_gLayoutSlotRecords[visibleSlotIndex].planes[1].plane, 33, 0);
                    } else if (x3_gLayoutSlotRecords[visibleSlotIndex].stage == 1) {
                        if (x3_gLayoutSlotRecords[visibleSlotIndex].stepEnd == 1) {
                            x3_njPlaneDrawGlyph(&x3_gLayoutSlotRecords[visibleSlotIndex].planes[1].plane, 33, 0);
                        } else {
                            x3_njPlaneDrawGlyph(&x3_gLayoutSlotRecords[visibleSlotIndex].planes[2].plane, 33, 0);
                            x3_njPlaneDrawGlyph(&x3_gLayoutSlotRecords[visibleSlotIndex].planes[1].plane, 34, 0);
                        }
                    } else if (x3_gLayoutSlotRecords[visibleSlotIndex].stage == 2) {
                        if (x3_gLayoutSlotRecords[visibleSlotIndex].stepEnd == 2) {
                            x3_njPlaneDrawGlyph(&x3_gLayoutSlotRecords[visibleSlotIndex].planes[1].plane, 34, 0);
                        } else {
                            x3_njPlaneDrawGlyph(&x3_gLayoutSlotRecords[visibleSlotIndex].planes[2].plane, 34, 0);
                            x3_njPlaneDrawGlyph(&x3_gLayoutSlotRecords[visibleSlotIndex].planes[1].plane, 35, 0);
                        }
                    }
                    x3_hudSlotThirdDrawRing((SlotRecord *)&x3_gLayoutSlotRecords[visibleSlotIndex]);
                }
                x3_fontQueueColorState((s32)((long long)labelAlpha << 24 | 0xCC728E));
                x3_xglFontDrawUnsignedNumber(FONT_SCREEN_X(x3_gLayoutSlotRecords[visibleSlotIndex].number_x),
                                             FONT_SCREEN_Y(x3_gLayoutSlotRecords[visibleSlotIndex].number_y),
                                             x3_gLayoutSlotRecords[visibleSlotIndex].stage, 15);
                x3_njStringSetLineText(&x3_gLayoutSlotRecords[visibleSlotIndex].text,
                                       x3_gLayoutSlotRecords[visibleSlotIndex].textRef);
                x3_njStringDraw(&x3_gLayoutSlotRecords[visibleSlotIndex].text);
                x3_njStringDraw(&x3_gLayoutSlotRecords[visibleSlotIndex].labelString);
                x3_fontQueueColorState(0x808080);
                x3_njPlaneDrawGlyph(&x3_gLayoutSlotRecords[visibleSlotIndex].planes[10].plane, 124, 0);
                x3_njPlaneDrawGlyph(&x3_gLayoutSlotRecords[visibleSlotIndex].planes[11].plane, 125, 0);
            }
            x3_gLayoutSlotRecords[visibleSlotIndex].lastMode = x3_gLayoutSlotRecords[visibleSlotIndex].displayMode;
        }
        break;
    }
    x3_fontQueueColorState(savedMask);
    x3_xglFontSetDepthIndex(savedColor);
}

/* Converts a pixel x to the GS 12.4 coordinate used by the font queue rects (x * 16 plus the window offset). */
static __inline__ s32 gsCoordX(s32 x) {
    return x * 16 + 0x6FF8;
}

/* Converts a pixel y to the GS 12.4 coordinate used by the font queue rects (y * 16 plus the window offset). */
static __inline__ s32 gsCoordY(s32 y) {
    return y * 16 + 0x71F8;
}

/* Draws the target panel record's value bars, value label and gauge (its SlotRecord view) when its two enable words
   are set. drawMode 0 also draws the second label line; the font colour and state are saved and restored. */
void x3_targetPanelDraw(s32 drawMode) {
    FontRect barRect;
    FontRect markerRect;
    NjPlaneBuffer planeBuffer;
    s32 savedColourIndex;
    s32 savedStateMask;
    s32 barRowY;

    savedColourIndex = x3_xglFontGetDepthIndex();
    if (!(x3_gEffectPool[0].actor != 0 && x3_gEffectPool[0].projected != 0 && x3_gEffectPool[0].refreshFlag != 0 &&
          x3_gEffectPool[0].changed != 0)) {
        x3_gTargetPanel->gaugesShown = 0;
        return;
    }
    x3_xglFontSetDepthIndex(0xFFFF01);
    savedStateMask = x3_xglFontGetStateMask();
    x3_fontQueueColorState(0x80808080);
    switch (drawMode) {
    case 0:
        if (x3_gTargetPanel[0].gaugesShown != 0 && x3_gTargetPanel[0].onScreen != 0) {
            s32 colour;
            s32 barIndex;
            s32 barX;
            s32 labelAlpha;
            s32 labelWidth;
            s32 halfWidth;
            s32 quarterWidth;
            NjString *labelText;
            if (x3_gTargetPanel[0].displayMode >= 2) {
                x3_hudGaugeBarDraw(&x3_gTargetPanel[0].label);
                x3_hudGaugeBarDraw(&x3_gTargetPanel[0].labelEntryC);
            }
            x3_njPlaneDrawGlyph(&x3_gTargetPanel[0].planes[5].plane, 0x7A, 0);
            x3_njPlaneDrawGlyph(&x3_gTargetPanel[0].planes[6].plane, 0x7A, 0);
            x3_njPlaneDrawGlyph(&x3_gTargetPanel[0].planes[7].plane, 0x7A, 0);
            x3_njPlaneDrawGlyph(&x3_gTargetPanel[0].planes[8].plane, 0x7A, 0);
            x3_njPlaneDrawGlyph(&x3_gTargetPanel[0].planes[9].plane, 0x7A, 0);
            x3_xglFontBindAtlas();
            x3_njPlaneInit(&planeBuffer.plane);
            x3_njPlaneSetMode(&planeBuffer.plane, 2);
            barIndex = 0;
            x3_njPlaneSetTint(&planeBuffer.plane, 196.0f, 196.0f, 196.0f);
            barRowY = (s32)(x3_gTargetPanel[0].home_y + 3.0f);
            do {
                barX = (s32)(x3_gTargetPanel[0].home_x - 62.0f + (f32)(barIndex * 24));
                colour = (s32)(((long long)x3_gTargetPanel[0].levels[barIndex] << 24) | 0x808080);
                x3_fontQueueColorState(colour);
                if ((unsigned int)(barIndex - 1) < 2U) {
                    x3_fontDrawAtlasCell(((barX * 16) + 0x70A8) & 0xFFF8, (unsigned short)gsCoordY(barRowY + 2),
                                         barIndex);
                } else {
                    x3_fontDrawAtlasCell(((barX * 16) + 0x70C8) & 0xFFF8, (unsigned short)gsCoordY(barRowY + 2),
                                         barIndex);
                }
                x3_njPlaneSetOffset(&planeBuffer.plane, (f32)(barX + 2), (f32)(barRowY + 18));
                x3_njPlaneSetLevel(&planeBuffer.plane, (f32)x3_gTargetPanel[0].levels[barIndex]);
                if (x3_gTargetPanel[0].shade[barIndex] != 0) {
                    x3_njPlaneDrawGlyph(&planeBuffer.plane, x3_gTargetPanel[0].shade[barIndex] + 117, 0);
                }
                barIndex++;
            } while (barIndex < 5);
            if (x3_gTargetPanel[0].displayMode >= 3) {
                labelText = &x3_gTargetPanel[0].labelString;
                labelWidth = x3_njStringLayoutAll(labelText);
                labelAlpha = x3_gTargetPanel[0].alphaCount;
                if (labelAlpha >= 65) {
                    labelAlpha = 64;
                }
                colour = labelAlpha << 24;
                halfWidth = labelWidth / 2;
                quarterWidth = labelWidth / 4;
                barRect.left = gsCoordX((s32)x3_gTargetPanel[0].home_x - halfWidth);
                barRect.top = gsCoordY((s32)x3_gTargetPanel[0].labelString.y);
                barRect.right = gsCoordX((s32)x3_gTargetPanel[0].home_x - quarterWidth);
                barRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].labelString.y + 22);
                x3_fontQueueRectTwoColors(&barRect, 0, colour, 0x101);
                barRect.left = gsCoordX((s32)x3_gTargetPanel[0].home_x - quarterWidth);
                barRect.top = gsCoordY((s32)x3_gTargetPanel[0].labelString.y);
                barRect.right = gsCoordX(((s32)x3_gTargetPanel[0].home_x));
                barRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].labelString.y + 22);
                x3_fontQueueRectTwoColors(&barRect, colour, colour, 0x101);
                barRect.left = gsCoordX(((s32)x3_gTargetPanel[0].home_x));
                barRect.top = gsCoordY((s32)x3_gTargetPanel[0].labelString.y);
                barRect.right = gsCoordX((s32)x3_gTargetPanel[0].home_x + quarterWidth);
                barRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].labelString.y + 22);
                x3_fontQueueRectTwoColors(&barRect, colour, colour, 0x101);
                barRect.left = gsCoordX((s32)x3_gTargetPanel[0].home_x + quarterWidth);
                barRect.top = gsCoordY((s32)x3_gTargetPanel[0].labelString.y);
                barRect.right = gsCoordX((s32)x3_gTargetPanel[0].home_x + halfWidth);
                barRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].labelString.y + 22);
                x3_fontQueueRectTwoColors(&barRect, colour, 0, 0x101);
                x3_njStringDraw(labelText);
            }
            if ((s8)x3_gTargetPanel[0].displayMode > 0) {
                barRect.left = gsCoordX(((s32)x3_gTargetPanel[0].bubbleLeft));
                barRect.top = gsCoordY((s32)x3_gTargetPanel[0].bubbleTop);
                barRect.right = gsCoordX((((s32)x3_gTargetPanel[0].bubbleLeft) + x3_gTargetPanel[0].bubbleWidth / 4));
                barRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].bubbleTop + 22);
                x3_fontQueueRectTwoColors(&barRect, 0, 0x40000000, 0x101);
                barRect.left = gsCoordX((((s32)x3_gTargetPanel[0].bubbleLeft) + x3_gTargetPanel[0].bubbleWidth / 4));
                barRect.top = gsCoordY((s32)x3_gTargetPanel[0].bubbleTop);
                barRect.right = gsCoordX((((s32)x3_gTargetPanel[0].bubbleLeft) + x3_gTargetPanel[0].bubbleWidth / 2));
                barRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].bubbleTop + 22);
                x3_fontQueueRectTwoColors(&barRect, 0x40000000, 0x40000000, 0x101);
                markerRect.left =
                    gsCoordX((((s32)x3_gTargetPanel[0].bubbleRight) - x3_gTargetPanel[0].bubbleWidth / 2));
                markerRect.top = gsCoordY((s32)x3_gTargetPanel[0].bubbleBottom);
                markerRect.right =
                    gsCoordX((((s32)x3_gTargetPanel[0].bubbleRight) - x3_gTargetPanel[0].bubbleWidth / 4));
                markerRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].bubbleBottom + 22);
                x3_fontQueueRectTwoColors(&markerRect, 0x40000000, 0x40000000, 0x101);
                markerRect.left =
                    gsCoordX((((s32)x3_gTargetPanel[0].bubbleRight) - x3_gTargetPanel[0].bubbleWidth / 4));
                markerRect.top = gsCoordY((s32)x3_gTargetPanel[0].bubbleBottom);
                markerRect.right = gsCoordX(((s32)x3_gTargetPanel[0].bubbleRight));
                markerRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].bubbleBottom + 22);
                x3_fontQueueRectTwoColors(&markerRect, 0x40000000, 0, 0x101);
                x3_njStringSetLineText(&x3_gTargetPanel[0].text, x3_gTargetPanel[0].textRef);
                x3_njStringDraw(&x3_gTargetPanel[0].text);
                x3_njPlaneDrawGlyph(&x3_gTargetPanel[0].planes[4].plane, 0x7B, 0);
                x3_njPlaneDrawGlyph(&x3_gTargetPanel[0].planes[3].plane, 0x7B, 0);
            }
        }
        break;
    case 1:
        if (x3_gTargetPanel[0].gaugesShown != 0 && x3_gTargetPanel[0].onScreen != 0) {
            s32 colour;
            s32 barIndex;
            s32 barX;
            s32 labelAlpha;
            s32 labelWidth;
            s32 halfWidth;
            s32 quarterWidth;
            NjString *labelText;
            if (x3_gTargetPanel[0].displayMode >= 2) {
                x3_hudGaugeBarDraw(&x3_gTargetPanel[0].label);
            }
            x3_njPlaneDrawGlyph(&x3_gTargetPanel[0].planes[5].plane, 0x7A, 0);
            x3_njPlaneDrawGlyph(&x3_gTargetPanel[0].planes[6].plane, 0x7A, 0);
            x3_njPlaneDrawGlyph(&x3_gTargetPanel[0].planes[7].plane, 0x7A, 0);
            x3_njPlaneDrawGlyph(&x3_gTargetPanel[0].planes[8].plane, 0x7A, 0);
            x3_njPlaneDrawGlyph(&x3_gTargetPanel[0].planes[9].plane, 0x7A, 0);
            x3_xglFontBindAtlas();
            x3_njPlaneInit(&planeBuffer.plane);
            x3_njPlaneSetMode(&planeBuffer.plane, 2);
            barIndex = 0;
            x3_njPlaneSetTint(&planeBuffer.plane, 196.0f, 196.0f, 196.0f);
            barRowY = (s32)(x3_gTargetPanel[0].home_y + 3.0f);
            do {
                barX = (s32)(x3_gTargetPanel[0].home_x - 62.0f + (f32)(barIndex * 24));
                colour = (s32)(((long long)x3_gTargetPanel[0].levels[barIndex] << 24) | 0x808080);
                x3_fontQueueColorState(colour);
                if ((unsigned int)(barIndex - 1) < 2U) {
                    x3_fontDrawAtlasCell(((barX * 16) + 0x70A8) & 0xFFF8, (unsigned short)gsCoordY(barRowY + 2),
                                         barIndex);
                } else {
                    x3_fontDrawAtlasCell(((barX * 16) + 0x70C8) & 0xFFF8, (unsigned short)gsCoordY(barRowY + 2),
                                         barIndex);
                }
                x3_njPlaneSetOffset(&planeBuffer.plane, (f32)(barX + 2), (f32)(barRowY + 18));
                x3_njPlaneSetLevel(&planeBuffer.plane, (f32)x3_gTargetPanel[0].levels[barIndex]);
                if (x3_gTargetPanel[0].shade[barIndex] != 0) {
                    x3_njPlaneDrawGlyph(&planeBuffer.plane, x3_gTargetPanel[0].shade[barIndex] + 117, 0);
                }
                barIndex++;
            } while (barIndex < 5);
            if (x3_gTargetPanel[0].displayMode >= 3) {
                labelText = &x3_gTargetPanel[0].labelString;
                labelWidth = x3_njStringLayoutAll(labelText);
                labelAlpha = x3_gTargetPanel[0].alphaCount;
                if (labelAlpha >= 65) {
                    labelAlpha = 64;
                }
                colour = labelAlpha << 24;
                halfWidth = labelWidth / 2;
                quarterWidth = labelWidth / 4;
                barRect.left = gsCoordX((s32)x3_gTargetPanel[0].x - halfWidth);
                barRect.top = gsCoordY((s32)x3_gTargetPanel[0].labelString.y);
                barRect.right = gsCoordX((s32)x3_gTargetPanel[0].x - quarterWidth);
                barRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].labelString.y + 22);
                x3_fontQueueRectTwoColors(&barRect, 0, colour, 0x101);
                barRect.left = gsCoordX((s32)x3_gTargetPanel[0].x - quarterWidth);
                barRect.top = gsCoordY((s32)x3_gTargetPanel[0].labelString.y);
                barRect.right = gsCoordX(((s32)x3_gTargetPanel[0].x));
                barRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].labelString.y + 22);
                x3_fontQueueRectTwoColors(&barRect, colour, colour, 0x101);
                barRect.left = gsCoordX(((s32)x3_gTargetPanel[0].x));
                barRect.top = gsCoordY((s32)x3_gTargetPanel[0].labelString.y);
                barRect.right = gsCoordX((s32)x3_gTargetPanel[0].x + quarterWidth);
                barRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].labelString.y + 22);
                x3_fontQueueRectTwoColors(&barRect, colour, colour, 0x101);
                barRect.left = gsCoordX((s32)x3_gTargetPanel[0].x + quarterWidth);
                barRect.top = gsCoordY((s32)x3_gTargetPanel[0].labelString.y);
                barRect.right = gsCoordX((s32)x3_gTargetPanel[0].x + halfWidth);
                barRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].labelString.y + 22);
                x3_fontQueueRectTwoColors(&barRect, colour, 0, 0x101);
                x3_njStringDraw(labelText);
            }
            if ((s8)x3_gTargetPanel[0].displayMode > 0) {
                barRect.left = gsCoordX(((s32)x3_gTargetPanel[0].bubbleLeft));
                barRect.top = gsCoordY((s32)x3_gTargetPanel[0].bubbleTop);
                barRect.right = gsCoordX((((s32)x3_gTargetPanel[0].bubbleLeft) + x3_gTargetPanel[0].bubbleWidth / 4));
                barRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].bubbleTop + 22);
                x3_fontQueueRectTwoColors(&barRect, 0, 0x40000000, 0x101);
                barRect.left = gsCoordX((((s32)x3_gTargetPanel[0].bubbleLeft) + x3_gTargetPanel[0].bubbleWidth / 4));
                barRect.top = gsCoordY((s32)x3_gTargetPanel[0].bubbleTop);
                barRect.right = gsCoordX((((s32)x3_gTargetPanel[0].bubbleLeft) + x3_gTargetPanel[0].bubbleWidth / 2));
                barRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].bubbleTop + 22);
                x3_fontQueueRectTwoColors(&barRect, 0x40000000, 0x40000000, 0x101);
                markerRect.left =
                    gsCoordX((((s32)x3_gTargetPanel[0].bubbleRight) - x3_gTargetPanel[0].bubbleWidth / 2));
                markerRect.top = gsCoordY((s32)x3_gTargetPanel[0].bubbleBottom);
                markerRect.right =
                    gsCoordX((((s32)x3_gTargetPanel[0].bubbleRight) - x3_gTargetPanel[0].bubbleWidth / 4));
                markerRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].bubbleBottom + 22);
                x3_fontQueueRectTwoColors(&markerRect, 0x40000000, 0x40000000, 0x101);
                markerRect.left =
                    gsCoordX((((s32)x3_gTargetPanel[0].bubbleRight) - x3_gTargetPanel[0].bubbleWidth / 4));
                markerRect.top = gsCoordY((s32)x3_gTargetPanel[0].bubbleBottom);
                markerRect.right = gsCoordX(((s32)x3_gTargetPanel[0].bubbleRight));
                markerRect.bottom = gsCoordY((s32)x3_gTargetPanel[0].bubbleBottom + 22);
                x3_fontQueueRectTwoColors(&markerRect, 0x40000000, 0, 0x101);
                x3_njStringSetLineText(&x3_gTargetPanel[0].text, x3_gTargetPanel[0].textRef);
                x3_njStringDraw(&x3_gTargetPanel[0].text);
                x3_njPlaneDrawGlyph(&x3_gTargetPanel[0].planes[4].plane, 0x7B, 0);
                x3_njPlaneDrawGlyph(&x3_gTargetPanel[0].planes[3].plane, 0x7B, 0);
            }
        }
        break;
    }
    x3_gTargetPanel[0].lastMode = (u8)x3_gTargetPanel[0].displayMode;
    x3_fontQueueColorState(savedStateMask);
    x3_xglFontSetDepthIndex(savedColourIndex);
}

/* Resets one SlotRecord: clears it, initialises its planes, draw entries and label string, and zeroes the
   words the other slot functions read. */
void x3_slotRecordReinit(SlotRecord *slot) {
    f32 zeroFloat;

    memset(slot, 0, sizeof(SlotRecord));
    x3_njStringReset(&slot->text);
    x3_njPlaneInit(&slot->planes[0].plane);
    x3_njPlaneInit(&slot->planes[1].plane);
    x3_njPlaneInit(&slot->planes[10].plane);
    x3_njPlaneInit(&slot->planes[11].plane);
    x3_drawEntryReset(&slot->label);
    x3_drawEntrySetLength(&slot->label, 65);
    x3_drawEntrySetFlag(&slot->label, 1);
    x3_drawEntryReset(&slot->labelEntryB);
    x3_drawEntrySetLength(&slot->labelEntryB, 54);
    x3_drawEntrySetFlag(&slot->labelEntryB, 2);
    x3_drawEntryReset(&slot->labelEntryC);
    x3_drawEntrySetLength(&slot->labelEntryC, 54);
    x3_drawEntrySetFlag(&slot->labelEntryC, 3);
    x3_njStringReset(&slot->labelString);
    x3_njStringSetZoom(&slot->labelString, 15, 15);
    x3_njStringSetFlags(&slot->labelString, 2060);
    slot->pairASecond = 0;
    slot->pairAFirst = 0;
    zeroFloat = 0.0f;
    slot->number_y = zeroFloat;
    slot->number_x = zeroFloat;
    slot->counter_y = zeroFloat;
    slot->counter_x = zeroFloat;
    slot->anchor_y = zeroFloat;
    slot->anchor_x = zeroFloat;
    slot->label_y = zeroFloat;
    slot->label_x = zeroFloat;
    slot->slotFloat164 = zeroFloat;
    slot->slotFloat160 = zeroFloat;
    slot->pairCSecond = 0;
    slot->pairCFirst = 0;
    slot->pairBSecond = 0;
    slot->pairBFirst = 0;
    slot->stage = 0;
    slot->gaugesShown = 0;
    slot->onScreen = 0;
    slot->maskB = 0;
    slot->maskA = 0;
    slot->maskC = 0;
    memset(slot->shade, 0, 5);
    memset(slot->effects, 0, 10 * sizeof(slot->effects[0]));
    slot->resetByteB = -1;
    slot->resetByteA = 0;
    slot->alphaCount = 0;
    slot->slideTimer = 0;
    slot->draw_count = 0;
    slot->slideStep = 0;
    slot->lastMode = 0;
    slot->displayMode = 0;
    slot->wordE = 0;
}

/* Stores level in levelSlot->level, clamped to 0..128. */
void x3_slotSetLevel(SlotRecord *levelSlot, f32 level) {
    f32 clampedLevel;

    clampedLevel = level;
    if (clampedLevel > 128.0f) {
        clampedLevel = 128.0f;
    }
    if (clampedLevel < 0.0f) {
        clampedLevel = 0.0f;
    }
    levelSlot->level = (s16)(int)(clampedLevel);
}

/* Sets displayMode on the three slots at gLayoutSlotRecords. */
void x3_slotSetDisplayModeAll(s8 displayMode) {
    SlotRecord *visibleSlots = x3_gLayoutSlotRecords;

    visibleSlots[0].displayMode = displayMode;
    visibleSlots[1].displayMode = displayMode;
    visibleSlots[2].displayMode = displayMode;
}

/* Resets the label record, the target panel record (its planes, draw entries and label string). */
void x3_labelRecordReset(void) {
    SlotRecord *slot;
    f32 zero;

    slot = x3_gTargetPanel;
    x3_njStringReset(&slot->text);
    x3_njPlaneInit(&slot->planes[0].plane);
    x3_njPlaneInit(&slot->planes[1].plane);
    x3_njPlaneInit(&slot->planes[3].plane);
    x3_njPlaneInit(&slot->planes[4].plane);
    x3_njPlaneInit(&slot->planes[5].plane);
    x3_njPlaneInit(&slot->planes[6].plane);
    x3_njPlaneInit(&slot->planes[7].plane);
    x3_njPlaneInit(&slot->planes[8].plane);
    x3_njPlaneInit(&slot->planes[9].plane);
    x3_njPlaneSetMode(&slot->planes[4].plane, 2);
    x3_njPlaneSetMode(&slot->planes[3].plane, 2);
    x3_njPlaneSetMode(&slot->planes[5].plane, 2);
    x3_njPlaneSetMode(&slot->planes[6].plane, 2);
    x3_njPlaneSetMode(&slot->planes[7].plane, 2);
    x3_njPlaneSetMode(&slot->planes[8].plane, 2);
    x3_njPlaneSetMode(&slot->planes[9].plane, 2);
    x3_njStringReset(&slot->labelString);
    x3_njStringSetZoom(&slot->labelString, 15, 15);
    x3_njStringSetFlags(&slot->labelString, 2188);
    slot->levels[4] = 0;
    slot->levels[3] = 0;
    slot->levels[5] = 100;
    slot->levels[2] = 0;
    slot->levels[1] = 0;
    slot->levels[0] = 0;
    x3_drawEntryReset(&slot->label);
    x3_drawEntrySetLength(&slot->label, 60);
    x3_drawEntrySetFlag(&slot->label, 1);
    x3_drawEntrySetAlpha(&slot->label, 128);
    x3_drawEntryReset(&slot->labelEntryB);
    x3_drawEntrySetLength(&slot->labelEntryB, 60);
    x3_drawEntrySetFlag(&slot->labelEntryB, 2);
    x3_drawEntrySetAlpha(&slot->labelEntryB, 128);
    x3_drawEntryReset(&slot->labelEntryC);
    x3_drawEntrySetLength(&slot->labelEntryC, 60);
    x3_drawEntrySetFlag(&slot->labelEntryC, 3);
    x3_drawEntrySetAlpha(&slot->labelEntryC, 128);
    slot->pairASecond = 0;
    zero = 0.0f;
    slot->pairAFirst = 0;
    slot->anchor_y = zero;
    slot->anchor_x = zero;
    slot->label_y = zero;
    slot->label_x = zero;
    slot->slotFloat164 = zero;
    slot->slotFloat160 = zero;
    slot->pairCSecond = 0;
    slot->pairCFirst = 0;
    slot->pairBSecond = 0;
    slot->pairBFirst = 0;
    slot->displayMode = 0;
    slot->gaugesShown = 0;
    slot->onScreen = 0;
    slot->maskB = 0;
    slot->maskA = 0;
    memset(slot->shade, 0, 5);
    memset(slot->effects, 0, 10 * sizeof(slot->effects[0]));
    slot->resetByteB = -1;
    slot->resetByteA = 0;
    slot->alphaCount = 0;
    slot->slideTimer = 0;
    slot->draw_count = 0;
    slot->slideStep = 0;
    slot->lastMode = 0;
    slot->displayMode = 0;
    slot->resetHalf = 0;
}

/* Stores storedByte in the display mode (the info level) of the target panel record. */
void x3_targetPanelSetInfoLevel(s32 storedByte) {
    x3_gTargetPanel->displayMode = storedByte;
}

/* Places one visible slot at (x, y): sets its home and position, the label, the text and the two planes. */
void x3_slotSetHomePosition(SlotRecord *slot, f32 x, f32 y) {
    slot->x = x;
    slot->y = y;
    slot->home_x = x;
    slot->home_y = y;
    x3_drawEntrySetLength(&slot->label, 65);
    x3_drawEntrySetPosition(&slot->labelEntryC, (s32)(slot->x + (f32)x3_gSlotLayoutTableA[14]),
                            (s32)(slot->y + (f32)x3_gSlotLayoutTableA[15]));
    x3_njStringSetPosition(&slot->text, slot->x + (f32)x3_gSlotLayoutTableA[16], slot->y - 1.0f);
    x3_njStringSetZoom(&slot->text, 14, 14);
    x3_njStringSetColor(&slot->text, 196, 196, 196);
    x3_njStringSetFlags(&slot->text, 0xA0C);
    x3_njPlaneSetMode(&slot->planes[10].plane, 2);
    x3_njPlaneSetMode(&slot->planes[11].plane, 2);
}

/* Sets the slot's position and home, the label position (plus table B offsets), the text
   position, zoom, colour and flags, and the mode of both planes. */
void x3_slotSetPosition(SlotRecord *positionedSlot, f32 x, f32 y) {
    f32 labelX;
    f32 labelY;

    positionedSlot->x = x;
    positionedSlot->y = y;
    positionedSlot->home_x = x;
    positionedSlot->home_y = y;
    labelX = x + (f32)x3_gSlotLayoutTableB[6];
    labelY = y + (f32)x3_gSlotLayoutTableB[7];
    positionedSlot->label_x = labelX;
    positionedSlot->label_y = labelY;
    x3_drawEntrySetLength(&positionedSlot->label, 0x4E);
    x3_drawEntrySetPosition(&positionedSlot->label, (s32)(positionedSlot->x + (f32)x3_gSlotLayoutTableB[8]),
                            (s32)(positionedSlot->y + (f32)x3_gSlotLayoutTableB[9]));
    x3_njStringSetPosition(&positionedSlot->text, positionedSlot->x + (f32)x3_gSlotLayoutTableB[12], positionedSlot->y);
    x3_njStringSetZoom(&positionedSlot->text, 0xE, 0xE);
    x3_njStringSetColor(&positionedSlot->text, 0xC4, 0xC4, 0xC4);
    x3_njStringSetFlags(&positionedSlot->text, 0xA0C);
    x3_njPlaneSetMode(&positionedSlot->planes[10].plane, 2);
    x3_njPlaneSetMode(&positionedSlot->planes[11].plane, 2);
}

extern f32 x3_gFallbackBubbleOffsets[];

/* Places the target panel record at (x, y): its on-screen flag, home position, text, bubble box and
   the five plane strips. */
void x3_targetPanelLayout(f32 x, f32 y) {
    s32 planeIndex;

    x3_gTargetPanel->x = x;
    x3_gTargetPanel->y = y;
    if (x < 0.0f || x > 512.0f || y < 0.0f || y > 448.0f) {
        x3_gTargetPanel->onScreen = 0;
    } else {
        x3_gTargetPanel->onScreen = 1;
    }
    x3_gTargetPanel->home_x = x3_gTargetPanel->x;
    x3_gTargetPanel->home_y = x3_gTargetPanel->y + 34.0f;
    if (x3_gTargetPanel->home_y > 258.0f) {
        x3_gTargetPanel->home_x = x3_gTargetPanel->x + 100.0f;
        x3_gTargetPanel->home_y = x3_gTargetPanel->y - 32.0f;
        if (x3_gTargetPanel->home_x > 390.0f) {
            x3_gTargetPanel->home_x = x3_gTargetPanel->x - 100.0f;
        }
    }
    if (x3_gTargetPanel->home_x > 450.0f) {
        x3_gTargetPanel->home_x = 440.0f;
    }
    if (x3_gTargetPanel->home_x < 72.0f) {
        x3_gTargetPanel->home_x = 72.0f;
    }
    x3_njStringSetZoom(&x3_gTargetPanel->text, 14, 14);
    x3_njStringSetTint(&x3_gTargetPanel->text, 0x80626262);
    x3_njStringSetLineText(&x3_gTargetPanel->text, x3_gTargetPanel->textRef);
    if (x3_gTargetPanel->x - (f32)(x3_njStringLayoutAll(&x3_gTargetPanel->text) / 2 + 20) < 0.0f) {
        x3_gTargetPanel->bubbleLeft = 10.0f;
        x3_gTargetPanel->bubbleRight =
            x3_gTargetPanel->bubbleLeft + (f32)x3_njStringLayoutAll(&x3_gTargetPanel->text) + 20.0f;
        x3_njStringSetPosition(&x3_gTargetPanel->text, x3_gTargetPanel->bubbleLeft + 10.0f,
                               x3_gTargetPanel->y + x3_gFallbackBubbleOffsets[1]);
        x3_njStringSetFlags(&x3_gTargetPanel->text, 0x80C);
    } else if (x3_gTargetPanel->x + (f32)(x3_njStringLayoutAll(&x3_gTargetPanel->text) / 2 + 20) > 512.0f) {
        x3_gTargetPanel->bubbleLeft = (f32)(472 - x3_njStringLayoutAll(&x3_gTargetPanel->text));
        x3_gTargetPanel->bubbleRight =
            x3_gTargetPanel->bubbleLeft + (f32)x3_njStringLayoutAll(&x3_gTargetPanel->text) + 20.0f;
        x3_njStringSetPosition(&x3_gTargetPanel->text, x3_gTargetPanel->bubbleLeft + 10.0f,
                               x3_gTargetPanel->y + x3_gFallbackBubbleOffsets[1]);
        x3_njStringSetFlags(&x3_gTargetPanel->text, 0x80C);
    } else {
        x3_gTargetPanel->bubbleLeft =
            x3_gTargetPanel->x - (f32)(x3_njStringLayoutAll(&x3_gTargetPanel->text) / 2) - 10.0f;
        x3_gTargetPanel->bubbleRight =
            x3_gTargetPanel->x + (f32)(x3_njStringLayoutAll(&x3_gTargetPanel->text) / 2) + 10.0f;
        x3_njStringSetPosition(&x3_gTargetPanel->text, x3_gTargetPanel->x,
                               x3_gTargetPanel->y + x3_gFallbackBubbleOffsets[1]);
        x3_njStringSetFlags(&x3_gTargetPanel->text, 0x88C);
    }
    x3_gTargetPanel->bubbleBottom = x3_gTargetPanel->y + x3_gFallbackBubbleOffsets[1];
    x3_gTargetPanel->bubbleTop = x3_gTargetPanel->y + x3_gFallbackBubbleOffsets[1];
    x3_gTargetPanel->bubbleWidth = (s32)(x3_gTargetPanel->bubbleRight - x3_gTargetPanel->bubbleLeft);
    for (planeIndex = 0; planeIndex < 5; planeIndex++) {
        x3_njPlaneSetOffset(&x3_gTargetPanel->planes[5 + planeIndex].plane,
                            x3_gTargetPanel->home_x - 62.0f + (f32)(planeIndex * 24), x3_gTargetPanel->home_y);
    }
}

/* Gauge length of value out of limit, scaled by scale: 0 when limit is 0, otherwise raised to at least 1 and
 * floored to 0 at or below zero. */
static inline s32 gaugeScale(f32 value, f32 limit, f32 scale) {
    f32 ratio;

    ratio = limit;
    if (ratio == 0.0f) {
        ratio = 0.0f;
    } else {
        ratio = zgs_console_div(value, ratio) * scale;
        if (ratio < 1.0f) {
            ratio = 1.0f;
        }
        if (ratio <= 0.0f) {
            ratio = 0.0f;
        }
    }
    return (s32)ratio;
}

/* Per-frame update of one HUD slot (SlotRecord): slides it in and out, places its labels,
 * planes and string, collects the effect ids from the mask bits and sets the three gauge scales. */
void x3_hudSlotSecondUpdate(SlotRecord *slot) {
    Vector4 labelPos;
    Vector4 pairPos;
    Vector4 stringPos;
    s32 effectCount;
    s32 i;
    s32 alpha;

    if (slot->lastMode == 0) {
        if (slot->displayMode > 0) {
            slot->slideStep = 0;
            slot->slideTimer = 0;
            slot->resetByteA = 0;
        }
    }
    if (slot->lastMode > 0 && slot->displayMode == 0) {
        slot->slideTimer = 3;
    }
    if (slot->prevMaskA != slot->maskA || slot->prevMaskB != slot->maskB) {
        slot->resetByteA = 0;
        slot->resetByteB = 0;
    }
    if (slot->displayMode > 0) {
        slot->slideStep++;
        if (slot->slideStep >= 5) {
            slot->slideStep = 4;
        }
        if (slot->resetByteB >= 0) {
            slot->slideTimer++;
            if (slot->slideTimer >= 31) {
                if (slot->resetByteB > 0) {
                    slot->slideTimer = 0;
                    slot->resetByteA++;
                    if (slot->resetByteB < slot->resetByteA) {
                        slot->resetByteA = 0;
                    }
                } else {
                    slot->slideTimer = 30;
                }
            }
        }
    } else {
        slot->slideStep--;
        if (slot->slideStep < 0) {
            slot->slideStep = 0;
        }
        slot->slideTimer--;
        if (slot->slideTimer < 0) {
            slot->slideTimer = 0;
        }
    }
    labelPos.x = slot->x + x3_gSlotLayoutTableA[8] + (slot->slideStep * 6);
    labelPos.y = slot->y + x3_gSlotLayoutTableA[9];
    pairPos.x = slot->x + x3_gSlotLayoutTableA[12] + (slot->slideStep * 6);
    pairPos.y = slot->y + x3_gSlotLayoutTableA[13];
    x3_drawEntrySetPosition(&slot->label, (s32)labelPos.x, (s32)labelPos.y);
    x3_drawEntrySetPosition(&slot->labelEntryB, (s32)pairPos.x, (s32)pairPos.y);
    if (slot->slideTimer < 4) {
        stringPos.x = slot->x + x3_gSlotLayoutTableA[8] + ((3 - slot->slideTimer) * 6);
    } else {
        stringPos.x = slot->x + x3_gSlotLayoutTableA[8];
    }
    stringPos.y = slot->y;
    x3_njStringSetPosition(&slot->labelString, stringPos.x, stringPos.y);
    slot->label_x = slot->x + x3_gSlotLayoutTableA[6] + (slot->slideStep * 6);
    slot->label_y = slot->y + x3_gSlotLayoutTableA[7];
    slot->anchor_x = slot->x + x3_gSlotLayoutTableA[10] + (slot->slideStep * 6);
    slot->anchor_y = slot->y + x3_gSlotLayoutTableA[11];
    slot->counter_x = slot->x + x3_gSlotLayoutTableA[20] + (slot->slideStep * 6);
    slot->counter_y = slot->y;
    slot->number_x = slot->x + x3_gSlotLayoutTableA[22] + (slot->slideStep * 6);
    slot->number_y = slot->y;
    x3_njPlaneSetOffset(&slot->planes[10].plane, slot->x + x3_gSlotLayoutTableA[18] + (slot->slideStep * 6), slot->y);
    x3_njPlaneSetOffset(&slot->planes[11].plane, slot->x + x3_gSlotLayoutTableA[18] + (slot->slideStep * 6),
                        slot->y + x3_gSlotLayoutTableA[19]);
    effectCount = 0;
    for (i = 0; i < 24; i++) {
        if ((slot->maskA >> i) & 1) {
            slot->effects[effectCount++] = x3_battlePairEntryTextGet(1, i, 0);
        }
    }
    if (slot->maskA != 0) {
        x3_njPlaneSetTintWord(&slot->planes[10].plane, (u64)(x3_sineWaveFastGet() * 2 + 64) << 24 | 0x808080);
    } else {
        x3_njPlaneSetTintWord(&slot->planes[10].plane, 0x808080);
    }
    for (i = 0; i < 16; i++) {
        if ((slot->maskB >> i) & 1) {
            slot->effects[effectCount++] = x3_battlePairEntryTextGet(0, i, 0);
        }
    }
    slot->resetByteB = effectCount - 1;
    if (effectCount <= 0 && slot->pairAFirst > 0) {
        slot->effects[0] = x3_stringTableGet(65);
        slot->resetByteB = 0;
    }
    if (slot->pairAFirst == 0) {
        slot->effects[0] = x3_stringTableGet(104);
        slot->resetByteB = 0;
    }
    if (slot->maskB != 0) {
        x3_njPlaneSetTintWord(&slot->planes[11].plane, (u64)(x3_sineWaveFastGet() * 2 + 64) << 24 | 0x808080);
    } else {
        x3_njPlaneSetTintWord(&slot->planes[11].plane, 0x808080);
    }
    if (slot->resetByteB >= 0) {
        x3_njStringSetLineText(&slot->labelString, slot->effects[slot->resetByteA]);
    } else {
        x3_njStringSetLineText(&slot->labelString, 0);
    }
    if (slot->gaugesShown != 0) {
        x3_drawEntrySetScale(&slot->label, gaugeScale(slot->pairAFirst, slot->pairASecond, 65.0f));
        x3_drawEntrySetScale(&slot->labelEntryB, gaugeScale(slot->pairCFirst, slot->pairCSecond, 54.0f));
        x3_drawEntrySetScale(&slot->labelEntryC, gaugeScale(slot->pairBFirst, slot->pairBSecond, 54.0f));
    }
    x3_njStringSetAlpha(&slot->text, slot->level);
    for (i = 0; i < 10; i++) {
        x3_njPlaneSetLevel(&slot->planes[i].plane, slot->level);
    }
    slot->draw_count = 128 - slot->slideStep * 42;
    if (slot->draw_count >= 128) {
        slot->draw_count = 128;
    }
    if (slot->draw_count <= 0) {
        slot->draw_count = 0;
    }
    slot->alphaCount = slot->slideTimer * 42;
    if (slot->alphaCount >= 128) {
        slot->alphaCount = 128;
    }
    if (slot->alphaCount <= 0) {
        slot->alphaCount = 0;
    }
    if (slot->displayMode == 0 && slot->slideStep == 0) {
        alpha = slot->level;
    } else {
        alpha = slot->draw_count;
    }
    x3_drawEntrySetAlpha(&slot->label, alpha);
    x3_drawEntrySetAlpha(&slot->labelEntryB, alpha);
    x3_drawEntrySetAlpha(&slot->labelEntryC, slot->level);
    x3_njStringSetAlpha(&slot->labelString, slot->alphaCount);
    slot->prevMaskA = slot->maskA;
    slot->prevMaskB = slot->maskB;
}

/* Draws the eight-plane ring around a HUD slot at its anchor, only when the slot is the last one of the plane
 * index and its draw count is positive. Each plane is placed from the offset pairs in gHudRingOffsets and drawn at
 * frame + 33. */
void x3_hudSlotThirdDrawRing(SlotRecord *slot) {
    NjPlaneWithTail ringPlane;
    s32 anchorX;
    s32 anchorY;
    s32 frameIndex;
    s32 ringIndex;

    anchorX = (s32)slot->anchor_x;
    anchorY = (s32)slot->anchor_y;
    frameIndex = slot->stage - 1;
    if (frameIndex < 0) {
        frameIndex = 0;
    }
    if (slot->stepEnd == slot->stage && slot->stepEnd > 0 && slot->draw_count > 0) {
        for (ringIndex = 0; ringIndex < 8; ringIndex++) {
            x3_njPlaneInit(&ringPlane.plane);
            x3_njPlaneSetTint(&ringPlane.plane, 128.0f, 128.0f, 128.0f);
            x3_njPlaneSetLevel(&ringPlane.plane, (f32)((x3_sineWaveMidGet() >> 1) & 0xff));
            x3_njPlaneSetMode(&ringPlane.plane, 0x22);
            x3_njPlaneSetOffset(&ringPlane.plane, (f32)(anchorX + x3_gHudRingOffsets[ringIndex * 2]),
                                (f32)(anchorY + x3_gHudRingOffsets[ringIndex * 2 + 1]));
            x3_njPlaneDrawGlyph(&ringPlane.plane, frameIndex + 33, 0);
        }
    }
}

void x3_njPlaneSetSize(NjPlane *, f32, f32);

/* Per-frame update of the fourth HUD slot (SlotRecord): slides it, places its labels, planes and
 * string, collects the effect ids from the mask bits, sets the gauge scales of the bar planes and the
 * draw levels. */
void x3_hudSlotFourthUpdate(SlotRecord *slot) {
    FloatPair labelPos;
    FloatPair stringPos;
    f32 gaugeRatio;
    f32 gaugeValue;
    f32 gaugeLimit;
    f32 gaugeFull;
    s32 alpha;
    s32 i;
    s32 planeIndex;
    s32 effectCount;
    s32 mask;

    slot->stage = slot->pairBFirst / 100;
    slot->stepEnd = slot->pairBSecond / 100;
    if (slot->lastMode == 0) {
        if (slot->displayMode > 0) {
            slot->slideStep = 0;
            slot->slideTimer = 0;
            slot->resetByteA = 0;
        }
    }
    if (slot->lastMode > 0 && slot->displayMode == 0) {
        slot->slideTimer = 3;
    }
    if (slot->prevMaskA != slot->maskA || slot->prevMaskB != slot->maskB) {
        slot->resetByteA = 0;
        slot->resetByteB = 0;
    }
    if (slot->displayMode > 0) {
        slot->slideStep++;
        if (slot->slideStep >= 5) {
            slot->slideStep = 4;
        }
        if (slot->resetByteB >= 0) {
            slot->slideTimer++;
            if (slot->slideTimer >= 31) {
                if (slot->resetByteB > 0) {
                    slot->slideTimer = 0;
                    slot->resetByteA++;
                    if (slot->resetByteB < slot->resetByteA) {
                        slot->resetByteA = 0;
                    }
                } else {
                    slot->slideTimer = 30;
                }
            }
        }
    } else {
        slot->slideStep--;
        if (slot->slideStep < 0) {
            slot->slideStep = 0;
        }
        slot->slideTimer--;
        if (slot->slideTimer < 0) {
            slot->slideTimer = 0;
        }
    }
    labelPos.x = slot->x + x3_gSlotLayoutTableB[8] + (slot->slideStep * 6);
    labelPos.y = slot->y + x3_gSlotLayoutTableB[9];
    x3_drawEntrySetPosition(&slot->label, (s32)labelPos.x, (s32)labelPos.y);
    if (slot->slideTimer < 4) {
        stringPos.x = slot->x + x3_gSlotLayoutTableB[8] + ((3 - slot->slideTimer) * 6);
    } else {
        stringPos.x = slot->x + x3_gSlotLayoutTableB[8];
    }
    stringPos.y = slot->y;
    x3_njStringSetPosition(&slot->labelString, stringPos.x, stringPos.y);
    slot->label_x = slot->x + x3_gSlotLayoutTableB[6] + (slot->slideStep * 6);
    slot->label_y = slot->y + x3_gSlotLayoutTableB[7];
    slot->anchor_x = slot->x + x3_gSlotLayoutTableB[10] + (slot->slideStep * 6);
    slot->anchor_y = slot->y + x3_gSlotLayoutTableB[11];
    slot->counter_x = slot->x + x3_gSlotLayoutTableB[16] + (slot->slideStep * 6);
    slot->counter_y = slot->y;
    effectCount = 0;
    for (i = 0; i < 24; i++) {
        if ((slot->maskA >> i) & 1) {
            slot->effects[effectCount++] = x3_battlePairEntryTextGet(1, i, 0);
        }
    }
    if (slot->maskA != 0) {
        x3_njPlaneSetTintWord(&slot->planes[10].plane, (u64)(x3_sineWaveFastGet() * 2 + 64) << 24 | 0x808080);
    } else {
        x3_njPlaneSetTintWord(&slot->planes[10].plane, 0x808080);
    }
    for (i = 0; i < 16; i++) {
        mask = slot->maskB;
        if (i != 0 && ((mask >> i) & 1)) {
            slot->effects[effectCount++] = x3_battlePairEntryTextGet(0, i, 0);
        }
    }
    slot->resetByteB = effectCount - 1;
    if (effectCount <= 0) {
        if (slot->pairAFirst > 0) {
            slot->effects[0] = x3_stringTableGet(65);
            slot->resetByteB = 0;
        }
    }
    if (slot->pairAFirst == 0) {
        slot->effects[0] = x3_stringTableGet(104);
        slot->resetByteB = 0;
    }
    if (slot->maskB & -2) {
        x3_njPlaneSetTintWord(&slot->planes[11].plane, (u64)(x3_sineWaveFastGet() * 2 + 64) << 24 | 0x808080);
    } else {
        x3_njPlaneSetTintWord(&slot->planes[11].plane, 0x808080);
    }
    if (slot->resetByteB >= 0) {
        x3_njStringSetLineText(&slot->labelString, slot->effects[slot->resetByteA]);
    } else {
        x3_njStringSetLineText(&slot->labelString, 0);
    }
    x3_njPlaneSetOffset(&slot->planes[10].plane, slot->x + x3_gSlotLayoutTableB[14] + (slot->slideStep * 6), slot->y);
    x3_njPlaneSetOffset(&slot->planes[11].plane, slot->x + x3_gSlotLayoutTableB[14] + (slot->slideStep * 6),
                        slot->y + x3_gSlotLayoutTableB[15]);
    if (slot->gaugesShown != 0) {
        gaugeValue = (f32)slot->pairAFirst;
        gaugeLimit = (f32)slot->pairASecond;
        if (gaugeLimit == 0.0f) {
            gaugeRatio = 0.0f;
        } else {
            gaugeRatio = zgs_console_div(gaugeValue, gaugeLimit) * 78.0f;
            if (gaugeRatio < 1.0f) {
                gaugeRatio = 1.0f;
            }
            if (gaugeRatio <= 0.0f) {
                gaugeRatio = 0.0f;
            }
        }
        x3_drawEntrySetScale(&slot->label, (s32)gaugeRatio);
        gaugeValue = (f32)slot->pairCFirst;
        gaugeLimit = (f32)slot->pairCSecond;
        if (gaugeLimit == 0.0f) {
            gaugeRatio = 0.0f;
        } else {
            gaugeRatio = zgs_console_div(gaugeValue, gaugeLimit) * 54.0f;
            if (gaugeRatio < 1.0f) {
                gaugeRatio = 1.0f;
            }
            if (gaugeRatio <= 0.0f) {
                gaugeRatio = 0.0f;
            }
        }
        x3_drawEntrySetScale(&slot->labelEntryB, (s32)gaugeRatio);
        gaugeValue = (f32)(slot->pairBFirst % 100);
        gaugeFull = 100.0f;
        if (slot->stepEnd == slot->stage) {
            gaugeValue = gaugeFull;
        }
        if (gaugeFull == 0.0f) {
            gaugeRatio = 0.0f;
        } else {
            gaugeRatio = zgs_console_div(gaugeValue, gaugeFull) * 47.0f;
            if (gaugeRatio < 1.0f) {
                gaugeRatio = 1.0f;
            }
            if (gaugeRatio <= 0.0f) {
                gaugeRatio = 0.0f;
            }
        }
        x3_njPlaneSetMode(&slot->planes[1].plane, 16);
        x3_njPlaneSetTint(&slot->planes[1].plane, 128.0f, 128.0f, 128.0f);
        x3_njPlaneSetLevel(&slot->planes[1].plane, 96.0f);
        x3_njPlaneSetSize(&slot->planes[1].plane, gaugeRatio, 15.0f);
        x3_njPlaneSetBounds(&slot->planes[1].plane, 0, 0, (s32)gaugeRatio, 15);
    }
    x3_njStringSetAlpha(&slot->text, slot->level);
    for (planeIndex = 0; planeIndex < 10; planeIndex++) {
        x3_njPlaneSetLevel(&slot->planes[planeIndex].plane, slot->level);
    }
    slot->draw_count = 128 - slot->slideStep * 42;
    if (slot->draw_count >= 128) {
        slot->draw_count = 128;
    }
    if (slot->draw_count <= 0) {
        slot->draw_count = 0;
    }
    slot->alphaCount = slot->slideTimer * 42;
    if (slot->alphaCount >= 128) {
        slot->alphaCount = 128;
    }
    if (slot->alphaCount <= 0) {
        slot->alphaCount = 0;
    }
    if (slot->displayMode == 0 && slot->slideStep == 0) {
        alpha = slot->level;
    } else {
        alpha = slot->draw_count;
    }
    x3_drawEntrySetAlpha(&slot->label, alpha);
    x3_drawEntrySetAlpha(&slot->labelEntryB, alpha);
    x3_drawEntrySetAlpha(&slot->labelEntryC, slot->level);
    x3_njStringSetAlpha(&slot->labelString, slot->alphaCount);
    if (slot->displayMode == 0 && slot->slideStep == 0) {
        alpha = slot->level;
    } else {
        alpha = slot->draw_count;
    }
    if (slot->stepStart != 0 && slot->pairAFirst > 0) {
        slot->stage = slot->stage - slot->stepStart;
        if (slot->stage <= 0) {
            slot->stage = 0;
        }
        x3_njPlaneSetOffset(&slot->planes[2].plane, slot->x + x3_gSlotLayoutTableB[22] + (slot->slideStep * 6),
                            slot->y + x3_gSlotLayoutTableB[23]);
        x3_njPlaneSetMode(&slot->planes[2].plane, 2);
        x3_njPlaneSetTint(&slot->planes[2].plane, 128.0f, 128.0f, 128.0f);
        x3_njPlaneSetLevel(&slot->planes[2].plane, (f32)alpha);
        x3_njPlaneSetOffset(&slot->planes[0].plane, slot->anchor_x, slot->anchor_y);
        x3_njPlaneSetMode(&slot->planes[0].plane, 2);
        x3_njPlaneSetLevel(&slot->planes[0].plane, (f32)alpha);
        x3_njPlaneSetOffset(&slot->planes[1].plane,
                            slot->x + x3_gSlotLayoutTableB[20] + (4.0f - gPulseScale * 2.0f) + (slot->slideStep * 6),
                            slot->y - x3_gSlotLayoutTableB[21] + (4.0f - gPulseScale * 2.0f));
        x3_njPlaneSetMode(&slot->planes[1].plane, 32);
        x3_njPlaneSetSize(&slot->planes[1].plane, gPulseScale * 4.0f + 24.0f, gPulseScale * 4.0f + 24.0f);
        x3_njPlaneSetTint(&slot->planes[1].plane, 95.0f, 255.0f, 227.0f);
        x3_njPlaneSetLevel(&slot->planes[1].plane, gPlaneLevel);
    } else {
        slot->anchor_x = slot->x + x3_gSlotLayoutTableB[10] + (slot->slideStep * 6);
        slot->anchor_y = slot->y + 4.0f;
        x3_njPlaneSetOffset(&slot->planes[0].plane, slot->anchor_x, slot->anchor_y);
        x3_njPlaneSetMode(&slot->planes[0].plane, 2);
        x3_njPlaneSetLevel(&slot->planes[0].plane, (f32)alpha);
        x3_njPlaneSetOffset(&slot->planes[1].plane, slot->anchor_x, slot->anchor_y);
        x3_njPlaneSetMode(&slot->planes[1].plane, 16);
        x3_njPlaneSetTint(&slot->planes[1].plane, 128.0f, 128.0f, 128.0f);
        x3_njPlaneSetLevel(&slot->planes[1].plane, (f32)alpha);
        if (alpha > 96) {
            alpha = 96;
        }
        if (slot->stage > 0) {
            x3_njPlaneSetOffset(&slot->planes[2].plane, slot->anchor_x, slot->anchor_y);
            x3_njPlaneSetMode(&slot->planes[2].plane, 2);
            x3_njPlaneSetTint(&slot->planes[2].plane, 96.0f, 96.0f, 96.0f);
            x3_njPlaneSetLevel(&slot->planes[2].plane, (f32)alpha);
        }
    }
    slot->number_x = slot->x + x3_gSlotLayoutTableB[18] + (slot->slideStep * 6);
    slot->number_y = slot->y + x3_gSlotLayoutTableB[19];
    slot->prevMaskA = slot->maskA;
    slot->prevMaskB = slot->maskB;
}

/* Target panel record as the SlotRecord view used by targetPanelUpdate and its neighbours. */
/* Scales current/maximum to a 60-step gauge length. Values below 1.0 are raised to 1. A maximum of 0 (a panel with no
 * target yet) divides by zero, which the console answers with its largest number, and the length is then the largest
 * integer. */
static inline s32 gaugeScaleView(f32 current, s32 maximum) {
    f32 scale;

    scale = zgs_console_div(current, (f32)maximum) * 60.0f;
    if (scale < 1.0f) {
        scale = 1.0f;
    }
    if (scale <= 0.0f) {
        scale = 0.0f;
    }
    return zgs_console_to_int(scale);
}

/* Per-frame update of the target panel (gTargetPanel, read through the SlotRecord view):
 * blink counters, the label and gauge draws (compact when the flag is set), the effect queue from the mask bits,
 * the bubble planes and the reset counter. */
void x3_targetPanelUpdate(s8 compactLayout) {
    s32 i;
    s32 effectCount;
    s32 bubbleAlpha;
    s32 bubbleSteps;
    s32 fadeLevel;
    f32 gaugeValue;

    x3_gTargetPanel[0].stage = x3_gTargetPanel[0].pairBFirst / 100;
    x3_gTargetPanel[0].stepEnd = x3_gTargetPanel[0].pairBSecond / 100;
    if (x3_gTargetPanel[0].displayMode == 3 && x3_gTargetPanel[0].lastMode == 0) {
        x3_gTargetPanel[0].slideStep = 0;
        x3_gTargetPanel[0].slideTimer = 0;
        x3_gTargetPanel[0].resetByteA = 0;
    }
    if (x3_gTargetPanel[0].lastMode > 0 && x3_gTargetPanel[0].displayMode == 0) {
        x3_gTargetPanel[0].slideTimer = 3;
    }
    if (x3_gTargetPanel[0].prevMaskA != x3_gTargetPanel[0].maskA ||
        x3_gTargetPanel[0].prevMaskB != x3_gTargetPanel[0].maskB) {
        x3_gTargetPanel[0].resetByteA = 0;
        x3_gTargetPanel[0].resetByteB = 0;
    }
    if (x3_gTargetPanel[0].displayMode == 3) {
        x3_gTargetPanel[0].slideStep += 1;
        if (x3_gTargetPanel[0].slideStep >= 4) {
            x3_gTargetPanel[0].slideStep = 3;
        }
        if (x3_gTargetPanel[0].resetByteB >= 0) {
            x3_gTargetPanel[0].slideTimer += 1;
            if (x3_gTargetPanel[0].slideTimer >= 31) {
                if (x3_gTargetPanel[0].resetByteB > 0) {
                    x3_gTargetPanel[0].slideTimer = 0;
                    x3_gTargetPanel[0].resetByteA += 1;
                    if (x3_gTargetPanel[0].resetByteB < x3_gTargetPanel[0].resetByteA) {
                        x3_gTargetPanel[0].resetByteA = 0;
                    }
                } else {
                    x3_gTargetPanel[0].slideTimer = 30;
                }
            }
        }
    } else {
        x3_gTargetPanel[0].slideStep -= 1;
        if (x3_gTargetPanel[0].slideStep < 0) {
            x3_gTargetPanel[0].slideStep = 0;
        }
        x3_gTargetPanel[0].slideTimer -= 1;
        if (x3_gTargetPanel[0].slideTimer < 0) {
            x3_gTargetPanel[0].slideTimer = 0;
        }
    }
    if (compactLayout != 0) {
        x3_drawEntrySetLength(&x3_gTargetPanel[0].label, 60);
        x3_drawEntrySetPosition(&x3_gTargetPanel[0].label, (s32)(x3_gTargetPanel[0].x - 30.0f),
                                (s32)(x3_gTargetPanel[0].y - 45.0f));
        gaugeValue = (f32)x3_gTargetPanel[0].pairAFirst;
        x3_drawEntrySetScale(&x3_gTargetPanel[0].label, gaugeScaleView(gaugeValue, x3_gTargetPanel[0].pairASecond));
        gaugeValue = (f32)x3_gTargetPanel[0].pairCFirst;
        x3_drawEntrySetScale(&x3_gTargetPanel[0].labelEntryB,
                             gaugeScaleView(gaugeValue, x3_gTargetPanel[0].pairCSecond));
    } else {
        x3_drawEntrySetLength(&x3_gTargetPanel[0].label, 60);
        x3_drawEntrySetPosition(&x3_gTargetPanel[0].label, (s32)(x3_gTargetPanel[0].x - 30.0f),
                                (s32)(x3_gTargetPanel[0].y - 50.0f));
        gaugeValue = (f32)x3_gTargetPanel[0].pairAFirst;
        x3_drawEntrySetScale(&x3_gTargetPanel[0].label, gaugeScaleView(gaugeValue, x3_gTargetPanel[0].pairASecond));
        gaugeValue = (f32)x3_gTargetPanel[0].pairCFirst;
        x3_drawEntrySetScale(&x3_gTargetPanel[0].labelEntryB,
                             gaugeScaleView(gaugeValue, x3_gTargetPanel[0].pairCSecond));
        x3_drawEntrySetLength(&x3_gTargetPanel[0].labelEntryC, 60);
        x3_drawEntrySetPosition(&x3_gTargetPanel[0].labelEntryC, (s32)(x3_gTargetPanel[0].x - 30.0f),
                                (s32)(x3_gTargetPanel[0].y - 40.0f));
        gaugeValue = (f32)x3_gTargetPanel[0].pairBFirst;
        x3_drawEntrySetScale(&x3_gTargetPanel[0].labelEntryC,
                             gaugeScaleView(gaugeValue, x3_gTargetPanel[0].pairBSecond));
    }
    x3_gTargetPanel[0].alphaCount = x3_gTargetPanel[0].slideTimer * 42;
    if (x3_gTargetPanel[0].alphaCount >= 128) {
        x3_gTargetPanel[0].alphaCount = 128;
    }
    if (x3_gTargetPanel[0].alphaCount <= 0) {
        x3_gTargetPanel[0].alphaCount = 0;
    }
    x3_njStringSetAlpha(&x3_gTargetPanel[0].labelString, x3_gTargetPanel[0].alphaCount);
    effectCount = 0;
    for (i = 0; i < 24; i++) {
        if ((x3_gTargetPanel[0].maskA >> i) & 1) {
            x3_gTargetPanel[0].effects[effectCount++] = x3_battlePairEntryTextGet(1, i, 0);
        }
    }
    for (i = 0; i < 16; i++) {
        if ((x3_gTargetPanel[0].maskB >> i) & 1) {
            x3_gTargetPanel[0].effects[effectCount++] = x3_battlePairEntryTextGet(0, i, 0);
        }
    }
    x3_gTargetPanel[0].resetByteB = effectCount - 1;
    if (effectCount <= 0 && x3_gTargetPanel[0].pairAFirst > 0) {
        x3_gTargetPanel[0].effects[0] = x3_stringTableGet(65);
        x3_gTargetPanel[0].resetByteB = 0;
    }
    x3_njStringSetPosition(&x3_gTargetPanel[0].labelString,
                           x3_gTargetPanel[0].home_x + (f32)((3 - x3_gTargetPanel[0].slideStep) * 6),
                           x3_gTargetPanel[0].home_y + 80.0f - 34.0f);
    if (x3_gTargetPanel[0].resetByteB >= 0) {
        x3_njStringSetLineText(&x3_gTargetPanel[0].labelString,
                               x3_gTargetPanel[0].effects[x3_gTargetPanel[0].resetByteA]);
    } else {
        x3_njStringSetLineText(&x3_gTargetPanel[0].labelString, 0);
    }
    bubbleAlpha = x3_gTargetPanel[0].resetHalf * 16;
    bubbleSteps = x3_gTargetPanel[0].resetHalf;
    if (bubbleAlpha > 128) {
        bubbleAlpha = 128;
    }
    if (x3_gTargetPanel[0].resetHalf >= 7) {
        bubbleSteps = 6;
    }
    if (bubbleAlpha < 0) {
        bubbleAlpha = 0;
    }
    if (x3_gTargetPanel[0].lastMode == 3 && x3_gTargetPanel[0].displayMode < 2) {
        x3_gTargetPanel[0].levels[5] = 0;
    }
    for (i = 0; i < 5; i++) {
        if (x3_gTargetPanel[0].displayMode < 3) {
            x3_gTargetPanel[0].levels[i] = 0;
        } else {
            x3_gTargetPanel[0].levels[i] = 96;
        }
        if (x3_gTargetPanel[0].levels[i] > 96) {
            x3_gTargetPanel[0].levels[i] = 96;
        }
        if (x3_gTargetPanel[0].levels[i] < 0) {
            x3_gTargetPanel[0].levels[i] = 0;
        }
        fadeLevel = x3_gTargetPanel[0].levels[i];
        if (fadeLevel > 64) {
            fadeLevel = 64;
        }
        x3_njPlaneSetTint(&x3_gTargetPanel[0].planes[5 + i].plane, 128.0f, 128.0f, 128.0f);
        x3_njPlaneSetLevel(&x3_gTargetPanel[0].planes[5 + i].plane, (f32)fadeLevel);
    }
    x3_njPlaneSetOffset(&x3_gTargetPanel[0].planes[4].plane,
                        x3_gTargetPanel[0].bubbleLeft - 8.0f - (f32)(6 - bubbleSteps),
                        x3_gTargetPanel[0].bubbleTop - 1.0f);
    x3_njPlaneSetTint(&x3_gTargetPanel[0].planes[4].plane, 128.0f, 128.0f, 128.0f);
    x3_njPlaneSetLevel(&x3_gTargetPanel[0].planes[4].plane, (f32)bubbleAlpha);
    x3_njPlaneSetOffset(&x3_gTargetPanel[0].planes[3].plane,
                        x3_gTargetPanel[0].bubbleRight - 8.0f + (f32)(6 - bubbleSteps),
                        x3_gTargetPanel[0].bubbleBottom - 1.0f);
    x3_njPlaneSetTint(&x3_gTargetPanel[0].planes[3].plane, 128.0f, 128.0f, 128.0f);
    x3_njPlaneSetLevel(&x3_gTargetPanel[0].planes[3].plane, (f32)bubbleAlpha);
    x3_gTargetPanel[0].resetHalf += 1;
    if (x3_gTargetPanel[0].displayMode < 2) {
        x3_gTargetPanel[0].levels[5] += 1;
    }
    if (x3_gTargetPanel[0].levels[5] >= 101) {
        x3_gTargetPanel[0].levels[5] = 100;
    }
    if (x3_gTargetPanel[0].resetHalf >= 101) {
        x3_gTargetPanel[0].resetHalf = 100;
    }
    x3_gTargetPanel[0].prevMaskA = x3_gTargetPanel[0].maskA;
    x3_gTargetPanel[0].prevMaskB = x3_gTargetPanel[0].maskB;
}

/* Clears the target panel's reset half and bytes, calls targetPanelUpdate(0), then zeroes 40
   words of its label. */
void x3_targetPanelReset(void) {
    SlotRecord *targetPanel;

    targetPanel = x3_gTargetPanel;
    targetPanel->resetHalf = 0;
    x3_targetPanelUpdate(0);
    targetPanel->resetByteA = 0;
    targetPanel->resetByteB = 0;
    memset(targetPanel->effects, 0, sizeof(targetPanel->effects));
}

s32 x3_gSlotLayoutTableA[24] = {248, 341, 248, 366, 248, 391, 109, 3,  108, 13, 180, 3,
                                179, 13,  48,  13,  100, 0,   240, 11, 172, 0,  232, 0};

s32 x3_gSlotLayoutTableB[24] = {220, 341, 220, 366, 220, 391, 121, 3, 120, 13, 201, 4,
                                112, 0,   272, 11,  193, 0,   252, 3, 225, 5,  208, 2};

/* ---- head of former main/tu364.c ---- */
typedef unsigned short u16;

void x3_commandListStateAInit(void);
/* merge: prototype of the definition below */
void x3_njPlaneBlockInit(void);
void x3_njPlaneNoopStep(void);
/* merge: prototype of the definition below */
void x3_hudTextLoad(void);

/* ---- former main/tu364.c ---- */
void x3_commandListSystemInit(void) {
    x3_hudTextLoad();
    x3_commandListStateAInit();
    x3_njPlaneBlockInit();
    x3_njPlaneNoopStep();
}

void x3_commandListModeALayout(void);
/* merge: prototype of the definition below */
void x3_commandListModeBLayout(void);

/* merge: prototype of the definition below */
void x3_commandListUpdateModes(void) {
    if (x3_gCommandListA.enabled != 0) {
        x3_commandListModeALayout();
    }
    if (x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0) {
        x3_commandListModeBLayout();
    }
}

void x3_commandListModeBFadeOut(void);

/* merge: prototype of the definition below */
void x3_commandListTickModeBOff(void) {
    if (x3_gNjPlaneRegistryStorage.modeState.modeB.enabled == 0) {
        x3_commandListModeBFadeOut();
    }
}

void x3_commandListModeBDraw(void);

/* Draws mode B when it is active. */
void x3_commandListTickModeB(void) {
    if (x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0) {
        x3_commandListModeBDraw();
    }
}

/* Clears the number of entries of the mode A list (the command list pending flag). */
void x3_commandListClearPendingFlag(void) {
    x3_gCommandListA.pendingValue = 0;
}

/* Appends one entry to the mode A list (x3_gCommandListA.entries) while fewer than 10 are pending. The value words of
 * the entry are written as 0 and the entry count grows by one. */
void x3_commandListModeAAppendEntry(PackCall *call) {
    s32 entryIndex = x3_gCommandListA.pendingValue;

    if (entryIndex < 10) {
        x3_gCommandListA.entries[entryIndex].value = 0;
        x3_gCommandListA.entries[entryIndex].text = call->text;
        x3_gCommandListA.entries[entryIndex].pick = call->sheetText;
        x3_gCommandListA.entries[entryIndex].value2 = 0;
        x3_gCommandListA.entries[entryIndex].entryIndex = call->index;
        x3_gCommandListA.entries[entryIndex].flag = call->w16;
        x3_gCommandListA.pendingValue = entryIndex + 1;
    }
}

/* Clears the number of entries of the mode B list (the command list status latch). */
void x3_commandListClearStatusLatch(void) {
    x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount = 0;
}

/* Appends one entry of the package source to the mode B list (the registry entries) while fewer than 128 are pending.
 */
void x3_commandListModeBAppendEntry(PackCall *call) {
    s32 entryIndex = x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount;

    if (entryIndex < 128) {
        x3_gNjPlaneRegistryStorage.head.entries[entryIndex].value = call->w8;
        x3_gNjPlaneRegistryStorage.head.entries[entryIndex].text = call->text;
        x3_gNjPlaneRegistryStorage.head.entries[entryIndex].pick = call->sheetText;
        x3_gNjPlaneRegistryStorage.head.entries[entryIndex].value2 = call->w12;
        x3_gNjPlaneRegistryStorage.head.entries[entryIndex].entryIndex = call->index;
        x3_gNjPlaneRegistryStorage.head.entries[entryIndex].flag = call->w16;
        x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount = entryIndex + 1;
    }
}

/* Arms pack mode B the first time it is called while disabled: enables the registry, clears its three state
 * words and deactivates mode A. */
void x3_commandListArmModeB(void) {
    if (x3_gNjPlaneRegistryStorage.modeState.modeB.enabled == 0) {
        x3_gNjPlaneRegistryStorage.modeState.modeB.enabled = 1;
        x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow = 0;
        x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
        x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 0;
        x3_gCommandListA.enabled = 0;
    }
}

/* Arms mode A: when the njPlane registry is enabled, disables it, sets mode A active and clears the pack entries. */
void x3_commandListArmModeA(void) {
    if (x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0) {
        x3_gNjPlaneRegistryStorage.modeState.modeB.enabled = 0;
        x3_gCommandListA.enabled = 1;
        memset(x3_gNjPlaneRegistryStorage.head.entries, 0, sizeof(x3_gNjPlaneRegistryStorage.head.entries));
    }
}

s32 x3_commandListStateAIndexGet();
s32 x3_njPlaneCurrentGet();

/* Returns the current pack value: mode A's table entry when mode A is enabled, else the
   njPlane registry entry when enabled, else 0. */
const char *x3_commandListCurrentValue(void) {
    const char *currentPackValue;

    currentPackValue = 0;
    if (x3_gCommandListA.enabled != 0) {
        currentPackValue = x3_gCommandListA.entries[x3_commandListStateAIndexGet()].pick;
    } else {
        if (x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0) {
            currentPackValue = x3_gNjPlaneRegistryStorage.head.entries[x3_njPlaneCurrentGet()].pick;
        }
    }
    return currentPackValue;
}

void x3_commandListStateASeek(s32 requestedValue);
void x3_commandListModeBSplitWindow(s32 limit);

/* Seeks mode A to requestedValue, or splits mode B's window at requestedValue when mode B is
   active. */
void x3_commandListStepCurrent(s32 requestedValue) {
    if (x3_gCommandListA.enabled != 0) {
        x3_commandListStateASeek(requestedValue);
        return;
    }
    if (!(x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0)) {
        return;
    }
    {
        x3_commandListModeBSplitWindow(requestedValue);
    }
}

/* Returns the current pack id: the mode A state index, or the njPlane current value in mode B,
   else 0. */
s32 x3_commandListGetCurrentId(void) {
    s32 currentPackId;

    currentPackId = 0;
    if (x3_gCommandListA.enabled != 0) {
        currentPackId = x3_commandListStateAIndexGet();
    } else if (x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0) {
        currentPackId = x3_njPlaneCurrentGet();
    }
    return currentPackId;
}

s32 x3_stateATailValueGet();
s32 x3_commandListModeBSelectedValue();

/* Returns the current pack field: the mode A tail value, or the mode B selected value, else 0. */
s32 x3_commandListGetCurrentField(void) {
    s32 currentPackField;

    currentPackField = 0;
    if (x3_gCommandListA.enabled != 0) {
        currentPackField = x3_stateATailValueGet();
    } else if (x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0) {
        currentPackField = x3_commandListModeBSelectedValue();
    }
    return currentPackField;
}

/* Clears mode A's current entry, stage and frame counters and the three njPlane registry words
   at 0x11694..0x1169C. */
void x3_commandListClearStates(void) {
    x3_gCommandListA.currentEntryNumber = 0;
    x3_gCommandListA.stageCounter = 0;
    x3_gCommandListA.frameCounter = 0;
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow = 0;
    x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 0;
}

/* Clears mode A's current entry, stage and frame counters. */
void x3_commandListClearStateA(void) {
    x3_gCommandListA.currentEntryNumber = 0;
    x3_gCommandListA.stageCounter = 0;
    x3_gCommandListA.frameCounter = 0;
}

/* Clears the three njPlane registry words at 0x11694..0x1169C. */
void x3_commandListClearStateB(void) {
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow = 0;
    x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 0;
}

void x3_commandListStateAStepStage(void);
/* merge: prototype of the definition below */
void x3_commandListModeBClampWindow(void);

/* merge: prototype of the definition below */
void x3_commandListFinishCurrent(void) {
    if (x3_gCommandListA.enabled != 0) {
        x3_commandListStateAStepStage();
        return;
    }
    if (!(x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0)) {
        return;
    }
    {
        x3_commandListModeBClampWindow();
    }
}

s32 x3_commandListStateAStepBack();
void x3_commandListModeBShrinkWindow(void);

/* merge: prototype of the definition below */
void x3_commandListFlushCurrent(void) {
    if (x3_gCommandListA.enabled != 0) {
        x3_commandListStateAStepBack();
        return;
    }
    if (!(x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0)) {
        return;
    }
    {
        x3_commandListModeBShrinkWindow();
    }
}

void x3_commandListModeBResetWindow(void);
void x3_commandListTickStateA(void);

/* Mode A step: while mode A is enabled it writes the state A words 0x844..0x84C from the pending count and
 * clears the three registry mode B words; otherwise it calls commandListModeBResetWindow while mode B is active. */
void x3_commandListTickStateA(void) {
    s32 pendingValue;

    if (x3_gCommandListA.enabled != 0) {
        s32 nextStageCounter;

        pendingValue = x3_gCommandListA.pendingValue;
        nextStageCounter = pendingValue - 3;
        x3_gCommandListA.frameCounter = 2;
        x3_gCommandListA.stageCounter = nextStageCounter;
        x3_gCommandListA.currentEntryNumber = pendingValue - 1;
        x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow = 0;
        x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
        x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 0;
    } else if (x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0) {
        x3_commandListModeBResetWindow();
    }
}

s32 x3_commandListGetCurrentId(void);
s32 x3_commandListModeACountdown();
void x3_commandListModeBStep(void);

/* merge: prototype of the definition below */
void x3_commandListUpdateByState(void) {
    if (x3_commandListGetCurrentId() == 0) {
        if (x3_padGetPortData(0)->pressed & 0x1000) {
            x3_commandListTickStateA();
            return;
        }
        return;
    }
    if (x3_gCommandListA.enabled != 0) {
        x3_commandListModeACountdown();
        return;
    }
    if (x3_gNjPlaneRegistryStorage.modeState.modeB.enabled == 0) {
        return;
    }
    x3_commandListModeBStep();
}

void x3_commandListModeAAdvance(void);
void x3_commandListModeBAdvance(void);

/* Per-frame check of the active pack mode (A, else B): when the current id is the last pending entry and pad
 * bit 0x4000 of x3_padGetPortData(0)->pressed is set the state is cleared, otherwise the mode advances. */
void x3_commandListCheckCurrentEntry(void) {
    if (x3_gCommandListA.enabled != 0) {
        if (x3_commandListGetCurrentId() == x3_gCommandListA.pendingValue - 1) {
            if (x3_padGetPortData(0)->pressed & 0x4000) {
                x3_commandListClearStateA();
            }
        } else {
            x3_commandListModeAAdvance();
        }
    } else if (x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0) {
        if (x3_commandListGetCurrentId() == x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1) {
            if (x3_padGetPortData(0)->pressed & 0x4000) {
                x3_commandListClearStateB();
            }
        } else {
            x3_commandListModeBAdvance();
        }
    }
}

void x3_commandListModeBUpdateSteps(void);

/* Runs the mode B update steps when mode B is active. */
void x3_commandListUpdateModeB(void) {
    if (x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0) {
        x3_commandListModeBUpdateSteps();
    }
}

void x3_commandListModeBRefreshSteps(void);

/* Runs the mode B refresh steps when mode B is active. */
void x3_commandListRefreshModeB(void) {
    if (x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0) {
        x3_commandListModeBRefreshSteps();
    }
}

/* Returns mode A's pending value when mode A is enabled, else the njPlane registry pending
   value when enabled, else 0. */
s32 x3_commandListGetPendingValue(void) {
    if (x3_gCommandListA.enabled != 0) {
        return x3_gCommandListA.pendingValue;
    }
    if (!(x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0)) {
        return 0;
    }
    return x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount;
}

/* Initialises command list state A: the offset plane, the three entry planes and the state words (enabled, the 321.0
 * origin y, the counters and the fade words). */
void x3_commandListStateAInit(void) {
    s32 entryPlaneIndex;

    x3_njPlaneInit(&x3_gCommandListA.offsetPlane.plane);
    for (entryPlaneIndex = 0; entryPlaneIndex < 3; entryPlaneIndex++) {
        x3_subHostInit(&x3_gCommandListA.entryPlanes[entryPlaneIndex], 14);
    }
    memset(x3_gCommandListA.entries, 0, sizeof(x3_gCommandListA.entries));
    x3_njPlaneSetMode(&x3_gCommandListA.offsetPlane.plane, 2);
    x3_gCommandListA.enabled = 1;
    x3_gCommandListA.originY = 321.0f;
    x3_gCommandListA.pendingValue = 0;
    x3_gCommandListA.frameCounter = 0;
    x3_gCommandListA.stageCounter = 0;
    x3_gCommandListA.currentEntryNumber = 0;
    x3_gCommandListA.originX = 0.0f;
    x3_gCommandListA.fade[0] = 0;
    x3_gCommandListA.fade[1] = 0;
    x3_gCommandListA.fade[2] = 0;
    x3_gCommandListA.fade[3] = 0;
}

/* Stores origin + offset for slot index, clamping offset to the limits gHudOffsetLimits[index]; returns 1 when the
 * clamped offset sits exactly on both limits. */
s32 x3_hudSlotOffsetClamp(s32 index, FloatPair offset) {
    if (offset.x > x3_gHudOffsetLimits[index * 2]) {
        offset.x = x3_gHudOffsetLimits[index * 2];
    }
    if (offset.y > x3_gHudOffsetLimits[index * 2 + 1]) {
        offset.y = x3_gHudOffsetLimits[index * 2 + 1];
    }
    x3_gCommandListA.slotPosition[index][0] = x3_gCommandListA.originX + offset.x;
    x3_gCommandListA.slotPosition[index][1] = x3_gCommandListA.originY + offset.y;
    if (offset.x == x3_gHudOffsetLimits[index * 2] && offset.y == x3_gHudOffsetLimits[index * 2 + 1]) {
        return 1;
    }
    return 0;
}

/* Stores value clamped to 0..0x80 as fade level index of the command list (the levels of its three entry planes and of
 * its frame). Returns 1 when it was above 0x80. */
s32 x3_stateSlotStoreClamped(s32 index, s32 unclampedValue) {
    s32 overflowed;
    s32 clampedValue;

    clampedValue = unclampedValue;
    overflowed = 0;
    if (clampedValue >= 0x81) {
        clampedValue = 0x80;
        overflowed = 1;
    }
    if (clampedValue < 0) {
        clampedValue = 0;
        overflowed = 0;
    }
    x3_gCommandListA.fade[index] = clampedValue;
    return overflowed;
}

/* Seeks state A to requestedValue, clamped to the last pending entry: the stage counter takes up to
 * pending - 3 and the frame counter the rest; the current entry number is their sum. */
void x3_commandListStateASeek(s32 requestedValue) {
    if (x3_gCommandListA.pendingValue - 1 < requestedValue) {
        requestedValue = x3_gCommandListA.pendingValue - 1;
    }
    if (x3_gCommandListA.pendingValue < 4) {
        x3_gCommandListA.frameCounter = requestedValue;
        x3_gCommandListA.stageCounter = 0;
    } else if (requestedValue < x3_gCommandListA.pendingValue - 3) {
        x3_gCommandListA.stageCounter = requestedValue;
        x3_gCommandListA.frameCounter = 0;
    } else {
        x3_gCommandListA.stageCounter = x3_gCommandListA.pendingValue - 3;
        x3_gCommandListA.frameCounter = requestedValue - (x3_gCommandListA.pendingValue - 3);
    }
    x3_gCommandListA.currentEntryNumber = x3_gCommandListA.stageCounter + x3_gCommandListA.frameCounter;
}

/* Returns the index of the current entry of the mode A list. */
s32 x3_commandListStateAIndexGet(void) {
    return x3_gCommandListA.currentEntryNumber;
}

/* Reads the number of the entry the current entry number selects. */
s32 x3_stateATailValueGet(void) {
    return x3_gCommandListA.entries[x3_gCommandListA.currentEntryNumber].entryIndex;
}

/* Steps the state A stage counter by three, clamped to the last pending stage, and recomputes the current
 * entry number as stage + frame. */
void x3_commandListStateAStepStage(void) {
    if (x3_gCommandListA.enabled != 0) {
        s32 pending = x3_gCommandListA.pendingValue;
        s32 limit = pending - 3;
        if (x3_gCommandListA.stageCounter >= limit) {
            x3_gCommandListA.stageCounter = limit;
            x3_gCommandListA.frameCounter = pending - limit - 1;
        } else {
            s32 nextStage = x3_gCommandListA.stageCounter + 3;
            x3_gCommandListA.stageCounter = nextStage;
            if (pending < 3) {
                x3_gCommandListA.stageCounter = 0;
            } else if (limit < nextStage) {
                x3_gCommandListA.stageCounter = limit;
            }
        }
    }
    x3_gCommandListA.currentEntryNumber = x3_gCommandListA.stageCounter + x3_gCommandListA.frameCounter;
}

/* Steps the state A stage counter back by three (to zero at the start), recomputes the current entry
 * number as stage + frame and returns it. */
s32 x3_commandListStateAStepBack(void) {
    if (x3_gCommandListA.enabled != 0) {
        s32 previousStage = x3_gCommandListA.stageCounter - 3;
        if (x3_gCommandListA.stageCounter == 0) {
            x3_gCommandListA.stageCounter = 0;
            x3_gCommandListA.frameCounter = 0;
        } else {
            x3_gCommandListA.stageCounter = previousStage;
            if (x3_gCommandListA.pendingValue < 3 || previousStage < 0) {
                x3_gCommandListA.stageCounter = 0;
            }
        }
    }
    x3_gCommandListA.currentEntryNumber = x3_gCommandListA.stageCounter + x3_gCommandListA.frameCounter;
    return x3_gCommandListA.currentEntryNumber;
}

/* Mode A countdown (commandListUpdateByState while mode A is active): counts the frame down, then the stage,
 * and returns their sum as the current entry number. */
s32 x3_commandListModeACountdown(void) {
    if (x3_gCommandListA.enabled != 0) {
        x3_gCommandListA.frameCounter -= 1;
        if (x3_gCommandListA.frameCounter < 0) {
            x3_gCommandListA.frameCounter = 0;
            x3_gCommandListA.stageCounter -= 1;
            if (x3_gCommandListA.stageCounter < 0) {
                x3_gCommandListA.stageCounter = 0;
            }
        }
    }
    x3_gCommandListA.currentEntryNumber = x3_gCommandListA.stageCounter + x3_gCommandListA.frameCounter;
    return x3_gCommandListA.currentEntryNumber;
}

/* Mode A step (commandListCheckCurrentEntry) while the current entry is not the last one: advances the frame and
 * stage counters towards the pending value, then stores their sum as the current entry number. */
void x3_commandListModeAAdvance(void) {
    if (x3_gCommandListA.enabled != 0) {
        s32 pendingValue = x3_gCommandListA.pendingValue;
        if (pendingValue != 0) {
            s32 newFrameCounter = x3_gCommandListA.frameCounter + 1;
            x3_gCommandListA.frameCounter = newFrameCounter;
            if (pendingValue >= 4) {
                if (newFrameCounter >= 3) {
                    s32 newStageCounter = x3_gCommandListA.stageCounter + 1;
                    x3_gCommandListA.frameCounter = 2;
                    x3_gCommandListA.stageCounter = newStageCounter;
                    if (pendingValue - 3 < newStageCounter) {
                        x3_gCommandListA.stageCounter = pendingValue - 3;
                    }
                }
            } else if (pendingValue - 1 < newFrameCounter) {
                x3_gCommandListA.frameCounter = pendingValue - 1;
            }
        }
    }
    x3_gCommandListA.currentEntryNumber = x3_gCommandListA.stageCounter + x3_gCommandListA.frameCounter;
}

void x3_hudShadowRuleDraw(s32 x, s32 y, s32 a, s32 b);

/* Mode A layout (commandListUpdateModes while mode A is active): places the offset and the three entry planes,
 * sets each visible entry text, and gives the cursor entry its highlight style. */
void x3_commandListModeALayout(void) {
    s32 packEntryIndex;
    SubHost *entryPlane;

    x3_njPlaneSetOffset(&x3_gCommandListA.offsetPlane.plane, x3_gCommandListA.slotPosition[0][0],
                        x3_gCommandListA.slotPosition[0][1]);
    for (packEntryIndex = 0; packEntryIndex < 3; packEntryIndex++) {
        x3_njPlaneSetPlacement(&x3_gCommandListA.entryPlanes[packEntryIndex].plane, 144, 25,
                               x3_gCommandListA.slotPosition[packEntryIndex + 1][0],
                               x3_gCommandListA.slotPosition[packEntryIndex + 1][1]);
        x3_subHostSetTextOffset(&x3_gCommandListA.entryPlanes[packEntryIndex], 7.0f, 1.0f, 16, 16);
    }
    x3_gCommandListA.currentEntryNumber = x3_gCommandListA.stageCounter + x3_gCommandListA.frameCounter;

    for (packEntryIndex = 0; packEntryIndex < 3; packEntryIndex++) {
        entryPlane = &x3_gCommandListA.entryPlanes[packEntryIndex];
        x3_subHostSetText(entryPlane, x3_gCommandListA.entries[x3_gCommandListA.stageCounter + packEntryIndex].text);
        if (x3_gCommandListA.entries[x3_gCommandListA.stageCounter + packEntryIndex].flag != 0) {
            if (packEntryIndex == x3_gCommandListA.frameCounter) {
                x3_subHostSetFrameLevel(entryPlane, x3_sineWaveFastGet() + 42);
                x3_subHostSetTint(entryPlane, 0x80767b5dULL);
            } else {
                x3_subHostSetFrameLevel(entryPlane, 0);
                x3_subHostSetTint(entryPlane, 0x80656565ULL);
            }
        } else {
            if (packEntryIndex == x3_gCommandListA.frameCounter) {
                x3_subHostSetFrameLevel(entryPlane, x3_sineWaveFastGet() + 42);
            } else {
                x3_subHostSetFrameLevel(entryPlane, 0);
            }
            x3_subHostSetTint(entryPlane, 0x80323232ULL);
        }
    }
}

s32 x3_xglFontGetAlphaScale(void);
void x3_xglFontSetAlphaScale(s32 alphaScale);

/* Mode B fade-out (commandListTickModeBOff while mode B is inactive): draws the three planes and the box at
 * the fade level, then restores the font colour and alpha saved on entry. */
void x3_commandListModeBFadeOut(void) {
    s32 savedAlphaScale;
    s32 savedColorIndex;
    s32 savedAlphaByte;
    FontRect boxRect;
    s32 originY;
    s32 originX;
    s32 planeIndex;

    savedAlphaScale = x3_xglFontGetAlphaScale();
    savedColorIndex = x3_xglFontGetDepthIndex();
    x3_fontQueueDepthTest(0);
    savedAlphaByte = savedAlphaScale & 0xff;

    for (planeIndex = 0; planeIndex < 3; planeIndex++) {
        x3_njPlaneSetLevelInt(&x3_gCommandListA.entryPlanes[planeIndex].plane, x3_gCommandListA.fade[planeIndex]);
        x3_subHostSetAlpha(&x3_gCommandListA.entryPlanes[planeIndex], x3_gCommandListA.fade[planeIndex]);
    }

    originX = (s32)x3_gCommandListA.originX;
    originY = (s32)x3_gCommandListA.originY;
    boxRect.left = ((originX + 0x6FF) << 4) + 8;
    boxRect.top = ((originY + 0x732) << 4) + 8;
    boxRect.right = ((originX + 0x714) << 4) + 8;
    boxRect.bottom = (originY << 4) + 0x77D8;
    x3_njPlaneSetLevel(&x3_gCommandListA.offsetPlane.plane, x3_gCommandListA.fade[0]);
    x3_njPlaneDrawGlyph(&x3_gCommandListA.offsetPlane.plane, 20, 0);
    x3_hudShadowRuleDraw((s32)x3_gCommandListA.originX, (s32)(x3_gCommandListA.originY + 16.0f), 165,
                         x3_gCommandListA.fade[0]);

    if (x3_gCommandListA.pendingValue < 3) {
        x3_gCommandListA.pendingValue = 3;
    }
    x3_xglFontSetDepthIndex(0x00ffff01);
    x3_xglFontSetAlphaScale((unsigned char)x3_gCommandListA.fade[3]);
    x3_scrollBarDraw(&boxRect, x3_gCommandListA.pendingValue, 3, x3_gCommandListA.stageCounter);
    x3_xglFontSetAlphaScale(savedAlphaByte);
    for (planeIndex = 0; planeIndex < 3; planeIndex++) {
        x3_subHostDrawFrame(&x3_gCommandListA.entryPlanes[planeIndex]);
    }
    for (planeIndex = 0; planeIndex < 3; planeIndex++) {
        x3_subHostPlaceString(&x3_gCommandListA.entryPlanes[planeIndex]);
    }
    x3_xglFontSetDepthIndex(savedColorIndex);
    x3_xglFontSetAlphaScale(savedAlphaByte);
}

void x3_reservePanelReset(void);
void x3_njStateNoOp(void);

/* Initialises the njPlane block of mode B: the five slot planes (the last one tinted and levelled), 128 primary and
 * secondary strings, the entries and the registry fields. */
void x3_njPlaneBlockInit(void) {
    s32 stringIndex;
    NjPlane *lastSlotPlane;
    NjPlaneRegistryHead *block = &x3_gNjPlaneRegistryStorage.head;

    for (stringIndex = 0; stringIndex < 4; stringIndex++) {
        x3_njPlaneInit(&block->planeSlots[stringIndex].plane);
    }
    lastSlotPlane = &block->planeSlots[4].plane;
    x3_njPlaneInit(lastSlotPlane);
    x3_njPlaneSetTint(lastSlotPlane, 95.0f, 255.0f, 227.0f);
    x3_njPlaneSetLevel(lastSlotPlane, 90.0f);
    for (stringIndex = 0; stringIndex < 0x80; stringIndex++) {
        x3_njStringReset(&block->text[0][stringIndex]);
        x3_njStringSetFlags(&block->text[0][stringIndex], 0x80C);
        x3_njStringReset(&block->text[1][stringIndex]);
        x3_njStringSetFlags(&block->text[1][stringIndex], 0xA0C);
        x3_njStringSetZoom(&block->text[1][stringIndex], 0x10, 0x10);
    }
    memset(block->entries, 0, sizeof(block->entries));
    x3_reservePanelReset();
    x3_njStateNoOp();
    x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount = 0;
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 0;
    x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow = 0;
    x3_gNjPlaneRegistryStorage.modeState.modeB.enabled = 0;
    x3_gNjPlaneRegistryStorage.modeState.modeB.layoutMode = 0;
}

/* Intentionally empty step hook. */
void x3_njPlaneNoopStep(void) {}

/* Stores pendingValue as the layout mode the mode B list is armed with. */
void x3_njPlanePendingSet(s32 pendingValue) {
    x3_gNjPlaneRegistryStorage.modeState.modeB.layoutMode = pendingValue;
}

/* Mode B window split (commandListStepCurrent): splits the requested row limit into the selected entry and the
 * scroll base for the current mode. */
void x3_commandListModeBSplitWindow(s32 rowLimit) {
    if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1 < rowLimit) {
        rowLimit = x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1;
    }
    switch (x3_gNjPlaneRegistryStorage.modeState.modeB.layoutMode) {
    case 1:
    case 8:
    case 9:
        if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount >= 4) {
            if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 3 < rowLimit) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase =
                    x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 3;
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                    rowLimit - x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount + 3;
            } else {
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = rowLimit;
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
            }
        } else {
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = rowLimit;
            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
        }
        break;
    case 6:
        if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount < 8) {
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = rowLimit;
            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
        } else if (rowLimit <= x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 7) {
            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = rowLimit;
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 0;
        } else {
            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase =
                x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 7;
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                rowLimit - x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount + 7;
        }
        break;
    case 2:
    case 3:
    case 4:
        if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount < 15) {
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = rowLimit;
            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
        } else if (rowLimit & 1) {
            if (rowLimit - 1 <= x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 14) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = rowLimit - 1;
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 1;
            } else if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount & 1) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase =
                    x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 13;
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                    rowLimit - x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount + 13;
            } else {
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase =
                    x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 14;
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                    rowLimit - x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount + 14;
            }
        } else {
            if (rowLimit <= x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 14) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = rowLimit;
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 0;
            } else if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount & 1) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase =
                    x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 13;
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                    rowLimit - x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount + 13;
            } else {
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase =
                    x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 14;
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                    rowLimit - x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount + 14;
            }
        }
        break;
    case 5:
    case 10:
        x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = rowLimit;
        x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
        break;
    case 0:
    case 7:
    default: break;
    }
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow = x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase +
                                                             x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry;
}

/* Returns the selected row of the mode B list. */
s32 x3_njPlaneCurrentGet(void) {
    return x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow;
}

/* Mode B selected value (commandListGetCurrentField): the value of the entry at the selected row. */
s32 x3_commandListModeBSelectedValue(void) {
    return x3_gNjPlaneRegistryStorage.head.entries[x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow].entryIndex;
}

/* Mode B window reset (commandListTickStateA, mode B setup): recomputes the selected entry and scroll base from the
 * entry count and the mode, then the selected row. */
void x3_commandListModeBResetWindow(void) {
    switch (x3_gNjPlaneRegistryStorage.modeState.modeB.layoutMode) {
    case 0:
    case 7: break;
    case 1:
    case 6:
    case 8:
    case 9:
        x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 6;
        if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount < 7) {
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1;
        }
        x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase =
            x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 7;
        if (x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase < 0) {
            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
        }
        break;
    case 2:
    case 3:
    case 4:
        if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount & 1) {
            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase =
                x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 13;
            if (x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase < 0) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
            }
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount -
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase - 1;
        } else {
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 13;
            if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount < 14) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                    x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1;
            }
            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase =
                x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 14;
            if (x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase < 0) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
            }
        }
        break;
    case 5:
    case 10:
        x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
        x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
            x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1;
        break;
    }
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow = x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase +
                                                             x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry;
}

/* Mode B window clamp (commandListFinishCurrent): keeps the selected entry and scroll base inside the
 * entry count for the current mode. */
void x3_commandListModeBClampWindow(void) {
    switch (x3_gNjPlaneRegistryStorage.modeState.modeB.layoutMode) {
    case 0:
    case 1: break;
    case 2:
    case 3:
    case 4:
        if (x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase >=
            x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 14) {
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount -
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase - 1;
        } else {
            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase += 14;
            if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount < 14) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
            } else if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 14 <
                       x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase) {
                if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount & 1) {
                    x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase =
                        x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 13;
                } else {
                    x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase =
                        x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 14;
                }
            }
            if (!(x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry <
                  x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount -
                      x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase)) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                    x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount -
                    x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase - 1;
            }
        }
        break;
    case 5:
    case 6:
    case 7:
    case 8:
    case 9:
    case 10: break;
    }
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow = x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase +
                                                             x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry;
}

/* Mode B window shrink (commandListFlushCurrent): for modes 2-4 moves the scroll base back by one step and
 * clears the selected entry. */
void x3_commandListModeBShrinkWindow(void) {
    switch (x3_gNjPlaneRegistryStorage.modeState.modeB.layoutMode) {
    case 0:
    case 1: break;
    case 2:
    case 3:
    case 4:
        x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase -= 14;
        if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount < 14 ||
            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase < 0) {
            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
        }
        x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 0;
        break;
    case 5:
    case 6:
    case 7:
    case 8:
    case 9:
    case 10: break;
    }
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow = x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase +
                                                             x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry;
}

/* Mode B step (commandListUpdateByState while mode B is active): per mode, moves the selected entry and
 * the scroll base by one or two rows, with the idle check of entry 196 in mode 10. */
void x3_commandListModeBStep(void) {
    s32 selectedBefore;
    s32 isIdle;

    if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount > 0) {
        switch (x3_gNjPlaneRegistryStorage.modeState.modeB.layoutMode) {
        case 0:
        case 7: break;
        case 1:
        case 5:
        case 6:
        case 8:
        case 9:
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry -= 1;
            if (x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry < 0) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 0;
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase -= 1;
                if (x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase < 0) {
                    x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
                }
            }
            break;
        case 10:
            isIdle = x3_gNjPlaneRegistryStorage.modeState.modeB.valueTable->secondName == 0;
            selectedBefore = x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry;
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = selectedBefore - 1;
            if (isIdle && x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry == 1) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = selectedBefore - 2;
            }
            if (x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry < 0) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 0;
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase -= 1;
                if (x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase < 0) {
                    x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
                }
            }
            break;
        case 2:
        case 3:
        case 4:
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry -= 2;
            if (x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry & 1) {
                if (x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry < 0) {
                    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 1;
                    if (x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase > 0) {
                        x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase -= 2;
                        if (x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase < 0) {
                            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
                        }
                    }
                }
            } else {
                if (x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry < 0) {
                    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 0;
                    if (x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase > 0) {
                        x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase -= 2;
                        if (x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase < 0) {
                            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
                        }
                    }
                }
            }
            break;
        }
    }
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow = x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry +
                                                             x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase;
}

/* Mode B step (commandListCheckCurrentEntry) while the current entry is not the last one: moves the selected entry and
 * the scroll base forward, keeping the window inside the entry count. */
void x3_commandListModeBAdvance(void) {
    s32 selectedNext;
    s32 scrollLimit;
    s32 isIdle;

    if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount > 0) {
        switch (x3_gNjPlaneRegistryStorage.modeState.modeB.layoutMode) {
        case 0:
        case 7: break;
        case 1:
        case 5:
        case 6:
        case 8:
        case 9:
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry += 1;
            if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount >= 8 &&
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry >= 7) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 6;
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase += 1;
                if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 7 <
                    x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase) {
                    x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase =
                        x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 7;
                }
            } else if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount < 8) {
                if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1 <
                    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry) {
                    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                        x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1;
                }
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
            }
            break;
        case 10:
            isIdle = x3_gNjPlaneRegistryStorage.modeState.modeB.valueTable->secondName == 0;
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry += 1;
            if (isIdle && x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry == 1) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 0;
            }
            if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1 <
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                    x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1;
            }
            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = 0;
            break;
        case 2:
        case 3:
        case 4:
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry += 2;
            selectedNext = x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry;
            if ((x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount & 1) != 0) {
                if ((selectedNext & 1) != 0) {
                    if (selectedNext >= 14) {
                        x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase += 2;
                        x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 13;
                        scrollLimit = 2 * ((x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount + 1) / 2) - 14;
                        if (scrollLimit < x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase) {
                            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = scrollLimit;
                        }
                    }
                    if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount -
                            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase - 1 <
                        x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry) {
                        x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                            x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount -
                            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase - 1;
                    }
                } else {
                    if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount < 15) {
                        if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1 < selectedNext) {
                            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                                x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1;
                        }
                    } else if (selectedNext >= 13) {
                        x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase += 2;
                        x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 12;
                        scrollLimit = 2 * ((x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount + 1) / 2) - 14;
                        if (scrollLimit < x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase) {
                            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = scrollLimit;
                        }
                    }
                }
            } else {
                if ((selectedNext & 1) != 0) {
                    if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount >= 15) {
                        if (selectedNext >= 14) {
                            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase += 2;
                            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 13;
                            if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 14 <
                                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase) {
                                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase =
                                    x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 14;
                            }
                        }
                    } else {
                        if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1 < selectedNext) {
                            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                                x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1;
                        }
                    }
                } else {
                    if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount >= 15) {
                        if (selectedNext >= 13) {
                            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase += 2;
                            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 12;
                            if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 14 <
                                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase) {
                                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase =
                                    x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 14;
                            }
                        }
                    } else {
                        if (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 1 < selectedNext) {
                            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                                x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount - 2;
                        }
                    }
                }
            }
            break;
        }
    }
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow = x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry +
                                                             x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase;
}

/* Mode B step counters (commandListUpdateModeB): counts the selected entry in its step table and sets the
 * value table cell when the entry is below 2. */
void x3_commandListModeBUpdateSteps(void) {
    s32 packEntryCount;

    switch (x3_gNjPlaneRegistryStorage.modeState.modeB.layoutMode) {
    case 0:
    case 1:
    case 5:
    case 6:
    case 7:
    case 8:
    case 9:
    default: break;
    case 10:
        x3_gNjPlaneRegistryStorage.modeState.modeB
            .stepCounts[x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry] += 1;
        if (x3_gNjPlaneRegistryStorage.modeState.modeB
                .stepCounts[x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry] >= 4) {
            x3_gNjPlaneRegistryStorage.modeState.modeB
                .stepCounts[x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry] = 3;
        }
        if (x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry == 0) {
            x3_gNjPlaneRegistryStorage.modeState.modeB.valueTable->firstSelectedValue =
                x3_gNjPlaneRegistryStorage.modeState.modeB.valueTable
                    ->candidateValues[x3_gNjPlaneRegistryStorage.modeState.modeB.stepCounts[0]];
        } else if (x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry == 1) {
            x3_gNjPlaneRegistryStorage.modeState.modeB.valueTable->secondSelectedValue =
                x3_gNjPlaneRegistryStorage.modeState.modeB.valueTable
                    ->candidateValues[x3_gNjPlaneRegistryStorage.modeState.modeB.stepCounts[1]];
        }
        break;
    case 2:
    case 3:
    case 4:
        packEntryCount = x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount;
        if (packEntryCount > 0) {
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry += 1;
            if (packEntryCount - 1 < x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry +
                                         x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry =
                    packEntryCount - x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase - 1;
            } else if (x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry >= 14) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 12;
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase += 2;
            }
        }
        break;
    }
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow = x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry +
                                                             x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase;
}

/* Mode B refresh (commandListRefreshModeB): steps the selected entry down and keeps the scroll base inside the
 * range. */
void x3_commandListModeBRefreshSteps(void) {
    s32 packEntryCount;
    s32 scrollLimit;

    switch (x3_gNjPlaneRegistryStorage.modeState.modeB.layoutMode) {
    case 0:
    case 1:
    case 5:
    case 6:
    case 7:
    case 8:
    case 9:
    default: break;
    case 10:
        x3_gNjPlaneRegistryStorage.modeState.modeB
            .stepCounts[x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry] -= 1;
        if (x3_gNjPlaneRegistryStorage.modeState.modeB
                .stepCounts[x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry] < 0) {
            x3_gNjPlaneRegistryStorage.modeState.modeB
                .stepCounts[x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry] = 0;
        }
        if (x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry == 0) {
            x3_gNjPlaneRegistryStorage.modeState.modeB.valueTable->firstSelectedValue =
                x3_gNjPlaneRegistryStorage.modeState.modeB.valueTable
                    ->candidateValues[x3_gNjPlaneRegistryStorage.modeState.modeB.stepCounts[0]];
        } else if (x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry == 1) {
            x3_gNjPlaneRegistryStorage.modeState.modeB.valueTable->secondSelectedValue =
                x3_gNjPlaneRegistryStorage.modeState.modeB.valueTable
                    ->candidateValues[x3_gNjPlaneRegistryStorage.modeState.modeB.stepCounts[1]];
        }
        break;
    case 2:
    case 3:
    case 4:
        packEntryCount = x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount;
        if (packEntryCount > 0) {
            x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry -= 1;
            if (x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase == 0) {
                if (x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry < 0) {
                    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 0;
                }
            } else if (x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry < 0) {
                x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry = 1;
                scrollLimit = x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase - 2;
                if (scrollLimit < 0) {
                    scrollLimit = 0;
                }
                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase = scrollLimit;
            }
        }
        break;
    }
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow = x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry +
                                                             x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase;
}

void x3_njPlaneSetMatrix(NjPlane *plane, const NjMatrix *matrix);
void x3_njPlaneSetCurrentOffset(f32, f32);
void x3_drawObjectSetPosition(DrawObject *drawObject, f32 x, f32 y);
void x3_reservePanelUpdate(void);
void x3_esChoicePanelLayout(void);
extern s32 x3_gEsChoicePanelPosition[2];

/* Mode B layout (commandListUpdateModes while mode B is active): panel geometry per mode, entry rows,
 * cursor plane and scene links for the mode, then the highlight colours. */
void x3_commandListModeBLayout(void) {
    s32 packEntryIndex;
    f32 cursorX;
    f32 cursorY;

    switch (x3_gNjPlaneRegistryStorage.modeState.modeB.layoutMode) {
    case 1:
    case 9:
        x3_gNjPlaneRegistryStorage.head.headerX = 21.0f;
        x3_gNjPlaneRegistryStorage.head.headerY = 325.0f;
        x3_gNjPlaneRegistryStorage.head.originX = 198.0f;
        x3_gNjPlaneRegistryStorage.head.originY = 90.0f;
        x3_njPlaneSetTint(&x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane, 29.0f, 30.0f, 34.0f);
        x3_njPlaneSetLevel(&x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane, 115.0f);
        x3_njPlaneSetOffset(&x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane,
                            x3_gNjPlaneRegistryStorage.head.headerX, x3_gNjPlaneRegistryStorage.head.headerY);
        x3_njPlaneSetSize(&x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane, 163.0f,
                          x3_gNjPlaneRegistryStorage.head.originY);
        x3_njPlaneSetTint(&x3_gNjPlaneRegistryStorage.head.planeSlots[1].plane, 29.0f, 30.0f, 34.0f);
        x3_njPlaneSetLevel(&x3_gNjPlaneRegistryStorage.head.planeSlots[1].plane, 115.0f);
        x3_njPlaneSetOffset(&x3_gNjPlaneRegistryStorage.head.planeSlots[1].plane,
                            x3_gNjPlaneRegistryStorage.head.headerX + 163.0f, x3_gNjPlaneRegistryStorage.head.headerY);
        x3_njPlaneSetSize(&x3_gNjPlaneRegistryStorage.head.planeSlots[1].plane, 35.0f,
                          x3_gNjPlaneRegistryStorage.head.originY);
        cursorX = x3_gNjPlaneRegistryStorage.head.headerX + 3.0f;
        cursorY = x3_gNjPlaneRegistryStorage.head.headerY + 14.0f +
                  x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry * 25.0f;
        x3_njPlaneSetSize(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane,
                          x3_gNjPlaneRegistryStorage.head.originX - 8.0f, 24.0f);
        x3_njPlaneSetOffset(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane, cursorX, cursorY);
        for (packEntryIndex = 0; packEntryIndex < x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount;
             packEntryIndex++) {
            x3_njStringSetPosition(&x3_gNjPlaneRegistryStorage.head.text[0][packEntryIndex],
                                   x3_gNjPlaneRegistryStorage.head.headerX + 8.0f,
                                   x3_gNjPlaneRegistryStorage.head.headerY + 14.0f + packEntryIndex * 25.0f);
            x3_njStringSetFlags(&x3_gNjPlaneRegistryStorage.head.text[0][packEntryIndex], 0x80C);
            x3_njStringSetLineText(&x3_gNjPlaneRegistryStorage.head.text[0][packEntryIndex],
                                   x3_gNjPlaneRegistryStorage.head.entries[packEntryIndex].text);
            x3_njStringSetPosition(&x3_gNjPlaneRegistryStorage.head.text[1][packEntryIndex],
                                   x3_gNjPlaneRegistryStorage.head.headerX + 194.0f,
                                   x3_gNjPlaneRegistryStorage.head.headerY + 18.0f + packEntryIndex * 25.0f);
            x3_njStringSetZoom(&x3_gNjPlaneRegistryStorage.head.text[1][packEntryIndex], 13, 16);
        }
        break;
    case 8:
        x3_gNjPlaneRegistryStorage.head.headerX = 21.0f;
        x3_gNjPlaneRegistryStorage.head.headerY = 325.0f;
        x3_gNjPlaneRegistryStorage.head.originX = 198.0f;
        x3_gNjPlaneRegistryStorage.head.originY = 90.0f;
        x3_njPlaneSetTint(&x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane, 29.0f, 30.0f, 34.0f);
        x3_njPlaneSetLevel(&x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane, 115.0f);
        x3_njPlaneSetOffset(&x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane,
                            x3_gNjPlaneRegistryStorage.head.headerX, x3_gNjPlaneRegistryStorage.head.headerY);
        x3_njPlaneSetSize(&x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane, x3_gNjPlaneRegistryStorage.head.originX,
                          x3_gNjPlaneRegistryStorage.head.originY);
        cursorX = x3_gNjPlaneRegistryStorage.head.headerX + 3.0f;
        cursorY = x3_gNjPlaneRegistryStorage.head.headerY + 14.0f +
                  x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry * 25.0f;
        x3_njPlaneSetSize(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane,
                          x3_gNjPlaneRegistryStorage.head.originX - 8.0f, 24.0f);
        x3_njPlaneSetOffset(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane, cursorX, cursorY);
        for (packEntryIndex = 0; packEntryIndex < x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount;
             packEntryIndex++) {
            x3_njStringSetPosition(&x3_gNjPlaneRegistryStorage.head.text[0][packEntryIndex],
                                   x3_gNjPlaneRegistryStorage.head.headerX + 8.0f,
                                   x3_gNjPlaneRegistryStorage.head.headerY + 14.0f + packEntryIndex * 25.0f);
            x3_njStringSetFlags(&x3_gNjPlaneRegistryStorage.head.text[0][packEntryIndex], 0x80C);
            x3_njStringSetLineText(&x3_gNjPlaneRegistryStorage.head.text[0][packEntryIndex],
                                   x3_gNjPlaneRegistryStorage.head.entries[packEntryIndex].text);
        }
        break;
    case 2:
    case 3:
    case 4:
        x3_gNjPlaneRegistryStorage.head.headerX = 48.0f;
        x3_gNjPlaneRegistryStorage.head.headerY = 101.0f;
        x3_gNjPlaneRegistryStorage.sheetBox.originX = 0x72F8;
        x3_gNjPlaneRegistryStorage.sheetBox.originY = 0x7848;
        x3_gNjPlaneRegistryStorage.sheetBox.cellWidthA = 0xA00;
        x3_gNjPlaneRegistryStorage.sheetBox.cellWidthB = 0x280;
        x3_gNjPlaneRegistryStorage.sheetBox.entryCount = x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount;
        x3_gNjPlaneRegistryStorage.sheetBox.rows = 7;
        x3_gNjPlaneRegistryStorage.sheetBox.columns = 2;
        x3_gNjPlaneRegistryStorage.sheetBox.valueColumn = 2;
        x3_gNjPlaneRegistryStorage.sheetBox.scrollEntry = x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase;
        break;
    case 5:
        x3_gNjPlaneRegistryStorage.head.headerX = 89.0f;
        x3_gNjPlaneRegistryStorage.head.headerY = 156.0f;
        x3_drawObjectSetPosition(&x3_gNjPlaneRegistryStorage.drawObjects[0], 85.0f, 172.0f);
        x3_drawObjectSetPosition(&x3_gNjPlaneRegistryStorage.drawObjects[1], 85.0f, 194.0f);
        x3_drawObjectSetPosition(&x3_gNjPlaneRegistryStorage.drawObjects[2], 85.0f, 216.0f);
        x3_drawObjectSetPosition(&x3_gNjPlaneRegistryStorage.drawObjects[3], 85.0f, 238.0f);
        x3_reservePanelUpdate();
        cursorX = x3_gNjPlaneRegistryStorage.head.headerX + 3.0f;
        cursorY = x3_gNjPlaneRegistryStorage.head.headerY + 15.0f +
                  x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry * 22.0f;
        x3_njPlaneSetSize(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane, 325.0f, 22.0f);
        x3_njPlaneSetOffset(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane, cursorX, cursorY);
        break;
    case 6:
        x3_gNjPlaneRegistryStorage.head.headerX = 48.0f;
        x3_gNjPlaneRegistryStorage.head.headerY = 101.0f;
        cursorY = x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry * 22.0f + 116.0f;
        x3_njPlaneSetSize(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane, 394.0f, 22.0f);
        x3_njPlaneSetOffset(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane, 51.0f, cursorY);
        for (packEntryIndex = 0; packEntryIndex < 7; packEntryIndex++) {
            x3_njStringSetPosition(&x3_gNjPlaneRegistryStorage.head.text[0][packEntryIndex],
                                   x3_gNjPlaneRegistryStorage.head.headerX + 16.0f,
                                   x3_gNjPlaneRegistryStorage.head.headerY + 15.0f + packEntryIndex * 22.0f);
            x3_njStringSetLineText(&x3_gNjPlaneRegistryStorage.head.text[0][packEntryIndex],
                                   x3_gNjPlaneRegistryStorage.head
                                       .entries[x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + packEntryIndex]
                                       .text);
        }
        break;
    case 10:
        x3_njPlaneSetCurrentOffset(x3_gEsChoicePanelPosition[0], x3_gEsChoicePanelPosition[1]);
        x3_esChoicePanelLayout();
        break;
    case 0:
    case 7: break;
    }
    switch (x3_gNjPlaneRegistryStorage.modeState.modeB.layoutMode) {
    case 0:
    case 5:
    case 7: break;
    case 8:
        x3_gNjPlaneRegistryStorage.head.headerText[0] = x3_hudTextLookup(6);
        x3_gNjPlaneRegistryStorage.head.headerText[1] = x3_hudTextLookup(4);
        break;
    case 9:
        x3_gNjPlaneRegistryStorage.head.headerText[0] = x3_hudTextLookup(11);
        x3_gNjPlaneRegistryStorage.head.headerText[1] = x3_hudTextLookup(4);
        break;
    case 1:
    case 10:
        x3_gNjPlaneRegistryStorage.head.headerText[0] = x3_hudTextLookup(13);
        x3_gNjPlaneRegistryStorage.head.headerText[1] = x3_hudTextLookup(3);
        break;
    case 2:
        x3_gNjPlaneRegistryStorage.sheetBox.title = x3_hudTextLookup(10);
        x3_gNjPlaneRegistryStorage.sheetBox.messageText = x3_hudTextLookup(5);
        break;
    case 3:
        x3_gNjPlaneRegistryStorage.sheetBox.title = x3_hudTextLookup(9);
        x3_gNjPlaneRegistryStorage.sheetBox.messageText = x3_hudTextLookup(1);
        break;
    case 4:
        x3_gNjPlaneRegistryStorage.sheetBox.title = x3_hudTextLookup(8);
        x3_gNjPlaneRegistryStorage.sheetBox.messageText = x3_hudTextLookup(1);
        break;
    case 6:
        x3_gNjPlaneRegistryStorage.sheetBox.title = x3_hudTextLookup(11);
        x3_gNjPlaneRegistryStorage.sheetBox.messageText = x3_hudTextLookup(7);
        break;
    }
    if (x3_gNjPlaneRegistryStorage.modeState.modeB.layoutMode != 10) {
        for (packEntryIndex = 0; packEntryIndex < x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount;
             packEntryIndex++) {
            if (x3_gNjPlaneRegistryStorage.head.entries[packEntryIndex].flag != 0) {
                if (packEntryIndex == x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry) {
                    x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[0][packEntryIndex], 0x80767B5D);
                    x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[1][packEntryIndex], 0x80767B5D);
                } else {
                    x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[0][packEntryIndex], 0x80656565);
                    x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[1][packEntryIndex], 0x80656565);
                }
            } else {
                x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[0][packEntryIndex], 0x80323232);
                x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[1][packEntryIndex], 0x80323232);
            }
        }
    }
    x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow = x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry +
                                                             x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase;
}

void x3_reservePanelFrameDraw(s32 a, s32 b);
void x3_drawThreeColumnPanel(s32 a, s32 b);
void x3_esChoicePanelDraw(void);
void x3_drawObjectRefresh(DrawObject *drawObject);

/* Mode B draw (commandListTickModeB): frame, header and entry rows for the current layoutMode.
 * Modes 2-4 draw the sheet, mode 5 the object list and mode 6 the numbered rows. */
void x3_commandListModeBDraw(void) {
    NjLineColour lineColour;
    FontRect rect;
    s32 rectLeft;
    s32 rectTop;
    s32 rectRight;
    s32 rectBottom;
    s32 stateMask;
    s32 colorIndex;
    s32 i;
    s32 waveValue;
    f32 lineY;
    const int anchor = x3_frame_anchor();

    stateMask = x3_xglFontGetStateMask();
    colorIndex = x3_xglFontGetDepthIndex();
    if (x3_gNjPlaneRegistryStorage.modeState.modeB.enabled != 0) {
        const s8 layoutMode = x3_gNjPlaneRegistryStorage.modeState.modeB.layoutMode;

        /* PORT: narrow left command lists stay at the left edge, wide centered sheets and choice panels stay centered. */
        if (layoutMode == 1 || layoutMode == 8 || layoutMode == 9)
            x3_frame_anchor_set(ZR_ANCHOR_LEFT);
        else
            x3_frame_anchor_set(ZR_ANCHOR_CENTRE);
        switch (layoutMode) {
        case 1:
        case 9:
            x3_njPlaneDrawBoxBlend(&x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane, 0x11, 0x73312A29, 1);
            x3_njPlaneDrawBoxBlend(&x3_gNjPlaneRegistryStorage.head.planeSlots[1].plane, 0x11, 0x73312A29, 1);
            x3_njLineColourSet(&lineColour, 50, 55, 66, 128);
            for (i = 0; i < x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount; i++) {
                lineY = x3_gNjPlaneRegistryStorage.head.headerY + 14.0f + i * 25.0f;
                x3_njLineDraw(x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane.offset_x + 3.0f, lineY,
                              x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane.offset_x +
                                  x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane.width - 3.0f,
                              lineY, lineColour);
                lineY = x3_gNjPlaneRegistryStorage.head.headerY + 14.0f + i * 25.0f;
                x3_njLineDraw(x3_gNjPlaneRegistryStorage.head.planeSlots[1].plane.offset_x + 3.0f, lineY,
                              x3_gNjPlaneRegistryStorage.head.planeSlots[1].plane.offset_x +
                                  x3_gNjPlaneRegistryStorage.head.planeSlots[1].plane.width - 3.0f,
                              lineY, lineColour);
            }
            x3_fontQueueColorState(0x80562E2D);
            x3_xglFontDrawStringScaled(((s32)x3_gNjPlaneRegistryStorage.head.headerX * 16 + 0x70E8) & 0xFFF8,
                                       ((s32)x3_gNjPlaneRegistryStorage.head.headerY * 16 + 0x7218) & 0xFFF8,
                                       x3_gNjPlaneRegistryStorage.head.headerText[0], 13);
            x3_xglFontDrawStringScaled(((s32)x3_gNjPlaneRegistryStorage.head.headerX * 16 + 0x7AB8) & 0xFFF8,
                                       ((s32)x3_gNjPlaneRegistryStorage.head.headerY * 16 + 0x7218) & 0xFFF8,
                                       x3_gNjPlaneRegistryStorage.head.headerText[1], 13);
            waveValue = x3_sineWaveFastGet();
            x3_njPlaneSetLevel(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane, (waveValue + 42));
            x3_njPlaneDrawRectTwoColors(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane);
            rectLeft = rectRight = ((s32)x3_gCommandListA.originX) * 16;
            rectTop = rectBottom = (s32)x3_gCommandListA.originY * 16;
            rectRight += 0x7148;
            rectBottom += 0x77D8;
            rect.left = rectLeft + 0x6FF8;
            rect.top = rectTop + 0x7328;
            rect.right = rectRight;
            rect.bottom = rectBottom;
            x3_scrollBarDraw(&rect, 3, 3, 0);
            for (i = 0; i < x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount; i++) {
                x3_njStringDraw(&x3_gNjPlaneRegistryStorage.head.text[0][i]);
                if (x3_gNjPlaneRegistryStorage.head.entries[i].flag != 0) {
                    if (i == x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry) {
                        x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[0][i], 0x80767B5DULL);
                        x3_fontQueueColorState(0x80767B5D);
                    } else {
                        x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[0][i], 0x80656565ULL);
                        x3_fontQueueColorState(0x80656565);
                    }
                } else {
                    x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[0][i], 0x80323232ULL);
                    x3_fontQueueColorState(0x80323232);
                }
                rect.left = (s16)((s32)x3_gNjPlaneRegistryStorage.head.text[1][i].x * 16 + 0x6FF8);
                rect.top = (s16)((s32)x3_gNjPlaneRegistryStorage.head.text[1][i].y * 16 + 0x71F8);
                x3_xglFontDrawDigitsLower((u16)rect.left, (u16)rect.top,
                                          x3_gNjPlaneRegistryStorage.head.entries[i].value, 16);
            }
            break;
        case 8:
            x3_njPlaneDrawBoxBlend(&x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane, 0x11, 0x73312A29, 1);
            x3_njLineColourSet(&lineColour, 50, 55, 66, 128);
            for (i = 0; i < x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount; i++) {
                lineY = x3_gNjPlaneRegistryStorage.head.headerY + 14.0f + i * 25.0f;
                x3_njLineDraw(x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane.offset_x + 3.0f, lineY,
                              x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane.offset_x +
                                  x3_gNjPlaneRegistryStorage.head.planeSlots[0].plane.width - 3.0f,
                              lineY, lineColour);
                lineY = x3_gNjPlaneRegistryStorage.head.headerY + 14.0f + i * 25.0f;
                x3_njLineDraw(x3_gNjPlaneRegistryStorage.head.planeSlots[1].plane.offset_x + 3.0f, lineY,
                              x3_gNjPlaneRegistryStorage.head.planeSlots[1].plane.offset_x +
                                  x3_gNjPlaneRegistryStorage.head.planeSlots[1].plane.width - 3.0f,
                              lineY, lineColour);
            }
            x3_fontQueueColorState(0x80562E2D);
            x3_xglFontDrawStringScaled(((s32)x3_gNjPlaneRegistryStorage.head.headerX * 16 + 0x70E8) & 0xFFF8,
                                       ((s32)x3_gNjPlaneRegistryStorage.head.headerY * 16 + 0x7218) & 0xFFF8,
                                       x3_gNjPlaneRegistryStorage.head.headerText[0], 13);
            waveValue = x3_sineWaveFastGet();
            x3_njPlaneSetLevel(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane, (waveValue + 42));
            x3_njPlaneDrawRectTwoColors(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane);
            rectLeft = rectRight = ((s32)x3_gCommandListA.originX) * 16;
            rectTop = rectBottom = (s32)x3_gCommandListA.originY * 16;
            rectRight += 0x7148;
            rectBottom += 0x77D8;
            rect.left = rectLeft + 0x6FF8;
            rect.top = rectTop + 0x7328;
            rect.right = rectRight;
            rect.bottom = rectBottom;
            x3_scrollBarDraw(&rect, 3, 3, 0);
            for (i = 0; i < x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount; i++) {
                x3_njStringDraw(&x3_gNjPlaneRegistryStorage.head.text[0][i]);
                if (x3_gNjPlaneRegistryStorage.head.entries[i].flag != 0) {
                    if (i == x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry) {
                        x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[0][i], 0x80767B5DULL);
                        x3_fontQueueColorState(0x80767B5D);
                    } else {
                        x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[0][i], 0x80656565ULL);
                        x3_fontQueueColorState(0x80656565);
                    }
                } else {
                    x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[0][i], 0x80323232ULL);
                    x3_fontQueueColorState(0x80323232);
                }
            }
            break;
        case 2:
        case 3:
        case 4:
            x3_xglFontSetDepthIndex(0xFFFFF1);
            x3_sheetFrameDrawGrid(&x3_gNjPlaneRegistryStorage.sheetBox);
            waveValue = x3_sineWaveFastGet();
            x3_sheetFrameSetCellAlpha(&x3_gNjPlaneRegistryStorage.sheetBox,
                                      x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow, (waveValue + 42) & 0xFF);
            for (i = 0; i < 14; i++) {
                if (x3_gNjPlaneRegistryStorage.head.entries[x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i]
                        .text != 0) {
                    if (x3_gNjPlaneRegistryStorage.head
                            .entries[x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i]
                            .flag != 0) {
                        if (x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow ==
                            x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i) {
                            x3_sheetFrameDrawText(
                                &x3_gNjPlaneRegistryStorage.sheetBox,
                                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i, 0x80767B5D,
                                x3_gNjPlaneRegistryStorage.head
                                    .entries[x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i]
                                    .text);
                            x3_sheetFrameDrawValue(
                                &x3_gNjPlaneRegistryStorage.sheetBox,
                                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i, 0x80767B5D,
                                x3_gNjPlaneRegistryStorage.head
                                    .entries[x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i]
                                    .value);
                        } else {
                            x3_sheetFrameDrawText(
                                &x3_gNjPlaneRegistryStorage.sheetBox,
                                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i, 0x80656565,
                                x3_gNjPlaneRegistryStorage.head
                                    .entries[x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i]
                                    .text);
                            x3_sheetFrameDrawValue(
                                &x3_gNjPlaneRegistryStorage.sheetBox,
                                x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i, 0x80656565,
                                x3_gNjPlaneRegistryStorage.head
                                    .entries[x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i]
                                    .value);
                        }
                    } else {
                        x3_sheetFrameDrawText(&x3_gNjPlaneRegistryStorage.sheetBox,
                                              x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i, 0x80323232,
                                              x3_gNjPlaneRegistryStorage.head
                                                  .entries[x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i]
                                                  .text);
                        x3_sheetFrameDrawValue(&x3_gNjPlaneRegistryStorage.sheetBox,
                                               x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i, 0x80323232,
                                               x3_gNjPlaneRegistryStorage.head
                                                   .entries[x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i]
                                                   .value);
                    }
                }
            }
            /* PORT: pass a local copy to x3_sheetFrameDrawBox so between-frame draw runs (x3_StepDrawRun)
             * still see the un-halved sheetBox.entryCount and sheetBox.scrollEntry set by ModeBLayout. */
            {
                TiFrameSheet scrollSheet = x3_gNjPlaneRegistryStorage.sheetBox;

                scrollSheet.entryCount = (x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount + 1) / 2;
                scrollSheet.scrollEntry = x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase / 2;
                x3_sheetFrameDrawBox(&scrollSheet);
            }
            break;
        case 5:
            x3_xglFontSetDepthIndex(0xFFFFF1);
            x3_reservePanelFrameDraw(85, 156);
            waveValue = x3_sineWaveFastGet();
            x3_njPlaneSetLevel(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane, (waveValue + 42));
            x3_njPlaneDrawRectTwoColors(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane);
            for (i = 0; i < x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount; i++) {
                if (x3_gNjPlaneRegistryStorage.modeState.modeB.selectedRow == i) {
                    x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.drawObjects[i].stringHeader, 0x80767B5DULL);
                } else {
                    x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.drawObjects[i].stringHeader, 0x80656565ULL);
                }
            }
            if (x3_gNjPlaneRegistryStorage.drawObjectActive[0] != 0) {
                x3_drawObjectRefresh(&x3_gNjPlaneRegistryStorage.drawObjects[0]);
            }
            if (x3_gNjPlaneRegistryStorage.drawObjectActive[1] != 0) {
                x3_drawObjectRefresh(&x3_gNjPlaneRegistryStorage.drawObjects[1]);
            }
            if (x3_gNjPlaneRegistryStorage.drawObjectActive[2] != 0) {
                x3_drawObjectRefresh(&x3_gNjPlaneRegistryStorage.drawObjects[2]);
            }
            if (x3_gNjPlaneRegistryStorage.drawObjectActive[3] != 0) {
                x3_drawObjectRefresh(&x3_gNjPlaneRegistryStorage.drawObjects[3]);
            }
            break;
        case 6:
            x3_drawThreeColumnPanel(48, 101);
            rect.left = -29704;
            rect.top = 30792;
            rect.right = -29448;
            rect.bottom = -31800;
            x3_scrollBarDraw(&rect, x3_gNjPlaneRegistryStorage.modeState.modeB.packEntryCount, 7,
                             x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase);
            waveValue = x3_sineWaveFastGet();
            x3_njPlaneSetLevel(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane, (waveValue + 42));
            x3_njPlaneDrawRectTwoColors(&x3_gNjPlaneRegistryStorage.head.planeSlots[4].plane);
            for (i = 0; i < 7; i++) {
                if (x3_gNjPlaneRegistryStorage.head.entries[x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i]
                        .flag != 0) {
                    if (i == x3_gNjPlaneRegistryStorage.modeState.modeB.selectedEntry) {
                        x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[0][i], 0x80767B5DULL);
                        x3_fontQueueColorState(0x80767B5D);
                    } else {
                        x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[0][i], 0x80656565ULL);
                        x3_fontQueueColorState(0x80656565);
                    }
                } else {
                    x3_njStringSetTint(&x3_gNjPlaneRegistryStorage.head.text[0][i], 0x80323232ULL);
                    x3_fontQueueColorState(0x80323232);
                }
                if (x3_gNjPlaneRegistryStorage.head.entries[x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i]
                        .text != 0) {
                    rect.left = (s16)((s32)(x3_gNjPlaneRegistryStorage.head.headerX + 314.0f) * 16 + 0x6FF8);
                    rect.top = (s16)((s32)(x3_gNjPlaneRegistryStorage.head.headerY + 18.0f + i * 22.0f) * 16 + 0x71F8);
                    x3_xglFontDrawDigitsLower((u16)rect.left, (u16)rect.top,
                                              x3_gNjPlaneRegistryStorage.head
                                                  .entries[x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i]
                                                  .value2,
                                              16);
                    rect.left = (s16)((s32)(x3_gNjPlaneRegistryStorage.head.headerX + 376.0f) * 16 + 0x6FF8);
                    rect.top = (s16)((s32)(x3_gNjPlaneRegistryStorage.head.headerY + 18.0f + i * 22.0f) * 16 + 0x71F8);
                    x3_xglFontDrawDigitsLower((u16)rect.left, (u16)rect.top,
                                              x3_gNjPlaneRegistryStorage.head
                                                  .entries[x3_gNjPlaneRegistryStorage.modeState.modeB.scrollBase + i]
                                                  .value,
                                              16);
                }
                x3_njStringDraw(&x3_gNjPlaneRegistryStorage.head.text[0][i]);
            }
            break;
        case 10: x3_esChoicePanelDraw(); break;
        case 0:
        case 7:
        default: break;
        }
    }
    x3_frame_anchor_set(anchor);
    x3_fontQueueColorState(stateMask);
    x3_xglFontSetDepthIndex(colorIndex);
}

/* ---- head of former main/tu367.c ---- */
extern const s32 x3_gEquipPosToJointTable[20];

typedef struct BattleEntry {
    u8 unmodeled_00[0x1A];
    unsigned short kind;
    u8 unmodeled_1C[0x38 - 0x1C];
} BattleEntry;

BattleEntry *x3_batUnitRecordGet(s32 index);

/* ---- former main/tu367.c ---- */
/* For equipPosition 18..194 returns 15, 16 or 17 by the low two bits of the record batUnitRecordGet gives;
   otherwise returns gEquipPosToJointTable[equipPosition]. */
s32 x3_unitPortraitGlyph(s32 equipPosition) {
    BattleEntry *characterInfo;

    if ((equipPosition - 18) < 177U) {
        characterInfo = x3_batUnitRecordGet(equipPosition);
        if ((characterInfo->kind & 3) == 0) {
            return 15;
        }
        if ((characterInfo->kind & 3) == 1) {
            return 17;
        }
        if ((characterInfo->kind & 3) == 2) {
            return 16;
        }
    }
    return x3_gEquipPosToJointTable[equipPosition];
}

/* The 20-entry word table read by unitPortraitGlyph (its .rodata). */
const s32 x3_gEquipPosToJointTable[20] = {0, 1, 7, 4, 5, 2, 6, 3, 9, 10, 8, 0, 0, 11, 12, 13, 14, 0, 0, 0};

/* Stores value into the used flags of the turn order lane at index (negative indices are ignored). */
void x3_slotUsedFlagSet(s32 slotNumber, s32 usedFlag) {
    if (slotNumber >= 0) {
        x3_gTurnOrderLane.table_3840[slotNumber] = usedFlag;
    }
}

/* Stores value into the queued word of the group selected by index (only groups 0 and 1 are set this way). */
void x3_sceneRecordFlagWordSet(u32 sceneRecordNumber, s32 sceneFlagValue) {
    if (sceneRecordNumber < 2U) {
        x3_gTurnOrderLane.groups[sceneRecordNumber].queued = sceneFlagValue;
    }
}

/* ---- head of former main/tu368.c ---- */
#include "gs.h"
#include "main/xgl_direct_queue.h"
#include "main/xgl_2.h"
#include "main/xenoActor.h"

/* Cell array of the plane group: 0xC0-byte cells from +0x140 on, passed to the cell helpers by address. */
typedef struct PlaneCellArray {
    u8 unk_000[0x140];
    u8 cells[14][0xC0];
} PlaneCellArray;

/* Object of the plane group: three NjPlane records plus the words this TU reads and writes. */
#include "main/sceneStateBlock.h"

/* ---- former main/tu368.c ---- */
void x3_planeGroupInit(PlaneGroup *planeGroup) {
    NjPlane *plane;

    plane = &planeGroup->plane_f0;
    x3_njPlaneInit(plane);
    x3_njPlaneInit(&planeGroup->plane_1b0);
    x3_njPlaneInit(&planeGroup->plane_270);
    x3_njPlaneSetTint(plane, 13.0f, 13.0f, 24.0f);
}

/* Sets the origin of plane_f0 to (originX, originY); plane_1b0 and plane_270 get (originX - 4, 2), clamped at 0. */
void x3_planeGroupSetOrigins(PlaneGroup *planeGroup, s32 originX, s32 originY) {
    s32 leftX;

    leftX = originX - 4;
    if (leftX < 0) {
        leftX = 0;
    }
    x3_njPlaneSetSize(&planeGroup->plane_f0, originX, originY);
    x3_njPlaneSetSize(&planeGroup->plane_1b0, leftX, 2.0f);
    x3_njPlaneSetSize(&planeGroup->plane_270, leftX, 2.0f);
}

/* Positions the three planes of the group: plane_f0 at (x, y), the two tinted planes at x + 2
   and y + 2 (the third one relative to plane_f0's origin_y). */
void x3_planeGroupSetOffset(PlaneGroup *planeGroup, f32 x, f32 y) {
    f32 shiftedX;

    x3_njPlaneSetOffset(&planeGroup->plane_f0, x, y);
    shiftedX = x + 2.0f;
    x3_njPlaneSetOffset(&planeGroup->plane_1b0, shiftedX, y + 2.0f);
    x3_njPlaneSetOffset(&planeGroup->plane_270, shiftedX, (y + planeGroup->plane_f0.height) - 4.0f);
}

/* Sets the tint of the two tinted planes (plane_1b0, plane_270) from integer r, g, b. */
void x3_planeGroupSetTint(PlaneGroup *planeGroup, s32 x, s32 y, s32 z) {
    f32 tintR;
    f32 tintG;
    f32 tintB;

    tintR = x;
    tintG = y;
    tintB = z;
    x3_njPlaneSetTint(&planeGroup->plane_1b0, tintR, tintG, tintB);
    x3_njPlaneSetTint(&planeGroup->plane_270, tintR, tintG, tintB);
}

/* Tints the two highlight planes red when highlightFlag is set, then submits the three planes
   of the group. */
void x3_planeGroupRefresh(PlaneGroup *planeGroup) {
    NjPlane *tintedPlaneA;
    NjPlane *tintedPlaneB;

    tintedPlaneA = &planeGroup->plane_1b0;
    tintedPlaneB = &planeGroup->plane_270;
    if (planeGroup->highlightFlag != 0) {
        x3_njPlaneSetTint(tintedPlaneA, 255.0f, 0.0f, 0.0f);
        x3_njPlaneSetTint(tintedPlaneB, 255.0f, 0.0f, 0.0f);
    }
    x3_njPlaneSubmitGsRecords(&planeGroup->plane_f0);
    x3_njPlaneSubmitGsRecords(tintedPlaneA);
    x3_njPlaneSubmitGsRecords(tintedPlaneB);
}

typedef enum GroupState { GROUP_STATE_NONE } GroupState;

extern s32 x3_gSceneOriginTable[6];

/* Resets a PlaneGroupAlt: plane_30 is placed at (26, 45), the planes are initialized, and the layout and state fields
 * are set. */
void x3_planeGroupReset(PlaneGroup *planeGroup) {
    x3_njPlaneInit(&planeGroup->plane_30);
    x3_njPlaneSetSize(&planeGroup->plane_30, 26.0f, 45.0f);
    x3_planeGroupInit(planeGroup);
    planeGroup->enabled = 0;
    planeGroup->originX = 30;
    planeGroup->originY = 57;
    planeGroup->labelX = x3_gSceneOriginTable[0];
    planeGroup->activityMode = 5;
    planeGroup->x = 0;
    planeGroup->y = 0;
    planeGroup->phase = 0;
    planeGroup->depth = 0;
    planeGroup->scale = 0;
    planeGroup->labelY = 0;
    planeGroup->stateWords[0] = 0;
    planeGroup->stateWords[1] = 0;
    planeGroup->stateWords[2] = 0;
    planeGroup->stateWords[3] = 0;
    planeGroup->rowValue = 0;
    planeGroup->queued = 0;
    planeGroup->highlightFlag = 0;
}

/* Sets the position (posX, posY), the level from gSceneOriginTable[0], alpha 128 and clears the remaining fields. */
void x3_planeGroupSetPosition(PlaneGroup *planeGroup, f32 posX, f32 posY) {
    planeGroup->labelX = x3_gSceneOriginTable[0];
    planeGroup->alpha = 128.0f;
    planeGroup->y = posY;
    planeGroup->planeOffsetX = 0;
    planeGroup->planeOffsetY = 0;
    planeGroup->planeTintX = 0;
    planeGroup->planeTintY = 0;
    planeGroup->depth = 0;
    planeGroup->scale = 0;
    planeGroup->labelY = 0;
    planeGroup->x = posX;
}

/* Stores value at tableIndex of gTurnOrderLane.queue when wrapped is set (indices from wrapLimit on are
   shifted up by wrapLimit), otherwise in the queue unshifted. */
void x3_sceneWordTableStore(s32 tableIndex, s32 value, s32 wrapped) {
    if (wrapped != 0) {
        if (tableIndex < x3_gTurnOrderLane.currentIndex) {
            x3_gTurnOrderLane.queue[tableIndex] = value;
        } else {
            x3_gTurnOrderLane.queue[tableIndex + x3_gTurnOrderLane.currentIndex] = value;
        }
    } else {
        x3_gTurnOrderLane.queue[tableIndex] = value;
    }
}

/* Writes tableValue into the kinds table at tableIndex. */
void x3_valueTableSet(s32 tableIndex, s32 tableValue) {
    x3_gTurnOrderLane.kinds[tableIndex] = tableValue;
}

/* Stores alpha in the plane group. */
void x3_planeGroupSetAlpha(PlaneGroup *planeGroup, s32 alpha) {
    planeGroup->alpha = alpha;
}

/* Runs one frame of the PlaneGroupOther animation, selected by stage: 2 resets, 3 steps the slide (counter 0..8), 4
 * pulses, 5 and 1/6 reset the group. */
void x3_planeGroupStageStep(PlaneGroup *planeGroup) {
    NjPlane *activePlane;
    s32 advancedCounter;
    f32 counterAsFloat;
    s32 planeOriginX;
    s32 planeOriginY;

    switch (planeGroup->activityMode) {
    case 2:
        activePlane = &planeGroup->plane_30;
        x3_njPlaneSetSize(activePlane, 26.0f, 45.0f);
        planeGroup->planeOffsetX = 0.0f;
        planeGroup->planeOffsetY = 0.0f;
        planeGroup->planeTintX = 0.0f;
        planeGroup->planeTintY = 0.0f;
        x3_njPlaneSetTint(activePlane, 77.0f, 77.0f, 77.0f);
        planeGroup->originX = 30;
        planeGroup->originY = 57;
        x3_planeGroupSetOrigins(planeGroup, 30, 57);
        x3_planeGroupSetTint(planeGroup, 9, 10, 11);
        break;
    case 3:
        if (planeGroup->phase < 9) {
            activePlane = &planeGroup->plane_30;
            advancedCounter = planeGroup->phase + 1;
            planeGroup->phase = advancedCounter;
            counterAsFloat = advancedCounter;
            x3_njPlaneSetSize(activePlane, 26.0f - counterAsFloat * 2.6f, 45.0f - counterAsFloat * 4.5f);
            planeGroup->planeOffsetX = planeGroup->planeOffsetX + 1.3f;
            planeGroup->planeOffsetY = planeGroup->planeOffsetY + 2.25f;
            x3_njPlaneSetTint(activePlane, 128.0f, 128.0f, 128.0f);
            planeGroup->alpha = 128.0f;
            planeOriginX = (30.0f - planeGroup->phase * 3.0f);
            planeOriginY = (57.0f - planeGroup->phase * 5.7f);
            planeGroup->planeTintX = planeGroup->planeTintX + 1.5f;
            planeGroup->planeTintY = planeGroup->planeTintY + 2.85f;
            x3_planeGroupSetOrigins(planeGroup, planeOriginX, planeOriginY);
            x3_planeGroupSetTint(planeGroup, 9, 10, 11);
            break;
        }
        planeGroup->alpha = 0.0f;
        activePlane = &planeGroup->plane_30;
        break;
    case 4:
        if (planeGroup->phase == 0) {
            planeGroup->scale = 3.5f;
        } else if (planeGroup->phase < 8) {
            planeGroup->labelY = 448.0f;
            planeGroup->scale = planeGroup->scale + 2.0f;
        }
        x3_planeGroupSlideToLabelY(planeGroup);
        activePlane = &planeGroup->plane_30;
        planeGroup->phase = planeGroup->phase + 1;
        break;
    case 5:
        activePlane = &planeGroup->plane_30;
        planeGroup->phase = 0;
        planeGroup->planeOffsetX = 0.0f;
        planeGroup->planeOffsetY = 0.0f;
        planeGroup->planeTintX = 0.0f;
        planeGroup->planeTintY = 0.0f;
        x3_njPlaneSetSize(activePlane, 26.0f, 45.0f);
        x3_njPlaneSetTint(activePlane, 128.0f, 128.0f, 128.0f);
        planeGroup->alpha = 0.0f;
        planeGroup->originX = 30;
        planeGroup->originY = 57;
        x3_planeGroupSetOrigins(planeGroup, 30, 57);
        x3_planeGroupSetOffset(planeGroup, planeGroup->x, planeGroup->y);
        x3_planeGroupSetTint(planeGroup, 105, 179, 168);
        break;
    case 1:
    case 6:
        activePlane = &planeGroup->plane_30;
        planeGroup->phase = 0;
        planeGroup->planeOffsetX = 0.0f;
        planeGroup->planeOffsetY = 0.0f;
        planeGroup->planeTintX = 0.0f;
        planeGroup->planeTintY = 0.0f;
        x3_njPlaneSetSize(activePlane, 26.0f, 45.0f);
        x3_njPlaneSetTint(activePlane, 128.0f, 128.0f, 128.0f);
        planeGroup->originX = 30;
        planeGroup->originY = 57;
        x3_planeGroupSetOrigins(planeGroup, 30, 57);
        x3_planeGroupSetOffset(planeGroup, planeGroup->x, planeGroup->y);
        x3_planeGroupSetTint(planeGroup, 105, 179, 168);
        if (planeGroup->highlightFlag != 0) {
            x3_planeGroupSetTint(planeGroup, 255, 0, 0);
        }
        break;
    case 0:
    default: activePlane = &planeGroup->plane_30; break;
    }
    x3_njPlaneSetOffset(activePlane, (planeGroup->x + 2.0f) + planeGroup->planeOffsetX,
                        (planeGroup->y + 6.0f) + planeGroup->planeOffsetY);
    x3_planeGroupSetOffset(planeGroup, planeGroup->x + planeGroup->planeTintX, planeGroup->y + planeGroup->planeTintY);
}

s32 x3_unitPortraitGlyph(s32 arg0);

/* When unitPortraitGlyph(unk_344) gives a nonzero jointId and unk_338 is set: levels all four planes, refreshes and
 * calls njPlaneDrawGlyph with jointId. */
void x3_planeGroupSecondUpdate(PlaneGroup *planeGroup) {
    s32 jointId;

    jointId = x3_unitPortraitGlyph(planeGroup->enabled);
    if (jointId != 0) {
        if (planeGroup->activityMode != 0) {
            x3_njPlaneSetLevel(&planeGroup->plane_30, planeGroup->alpha);
            x3_njPlaneSetLevel(&planeGroup->plane_f0, planeGroup->alpha);
            x3_njPlaneSetLevel(&planeGroup->plane_1b0, planeGroup->alpha);
            x3_njPlaneSetLevel(&planeGroup->plane_270, planeGroup->alpha);
            x3_planeGroupRefresh(planeGroup);
            x3_njPlaneDrawGlyph(&planeGroup->plane_30, jointId, 0);
        }
    }
}

/* The vertex register value of a position in pixels: (value + the drawing origin) * 16. */
#define PLANE_GS_X(x) ((u32)zgs_console_to_ulong(((x) + 1792.0f) * 16.0f))
#define PLANE_GS_Y(y) ((u32)zgs_console_to_ulong(((y) + 1824.0f) * 16.0f))

/* Adds the four vertices of a quad to a triangle strip: the first two without a kick, the others completing its two
 * triangles. The corners are the offsets (left, top) and (right, bottom) from the position. */
static void x3_planeGroupStripQuad(X3NjBuilder *builder, f32 baseX, f32 baseY, f32 left, f32 top, f32 right, f32 bottom,
                                   u32 depth) {
    x3_njb_vertex_held(builder, PLANE_GS_X(baseX + left), PLANE_GS_Y(baseY + top), depth);
    x3_njb_vertex_held(builder, PLANE_GS_X(baseX + left), PLANE_GS_Y(baseY + bottom), depth);
    x3_njb_vertex(builder, PLANE_GS_X(baseX + right), PLANE_GS_Y(baseY + top), depth);
    x3_njb_vertex(builder, PLANE_GS_X(baseX + right), PLANE_GS_Y(baseY + bottom), depth);
}

/* Draws the framed quad of the plane group at the offset and with the level of plane_30: a clear quad, then three
 * nested quads in black, white and black. The original wrote the registers of the draw itself, the draw service now
 * takes the same vertices from a builder. */
void x3_planeGroupFrameIndicatorDraw(PlaneGroup *planeGroup) {
    X3NjBuilder builder;
    f32 baseX = planeGroup->plane_30.offset_x;
    f32 baseY = planeGroup->plane_30.offset_y;
    u32 levelAlpha = zgs_console_to_uint(planeGroup->plane_30.level) << 24;

    x3_njb_init(&builder);
    x3_njb_blend_word(&builder, 0x8000000044ULL);
    x3_njb_scissor(&builder, 0, 0x1FF, 0, 0x1BF);
    x3_njb_test_word(&builder, 0x70003);
    x3_njb_begin(&builder, X3_NJB_TRIANGLE_STRIP, 0);
    x3_njb_color(&builder, 0);
    x3_planeGroupStripQuad(&builder, baseX, baseY, 0.0f, 0.0f, 26.0f, 45.0f, 0x00FFFF04);
    x3_njb_color(&builder, levelAlpha);
    x3_planeGroupStripQuad(&builder, baseX, baseY, -5.0f, -6.0f, 31.0f, 51.0f, 0x00FFFF01);
    x3_njb_color(&builder, levelAlpha | 0xFFFFFF);
    x3_planeGroupStripQuad(&builder, baseX, baseY, -3.0f, -4.0f, 29.0f, 49.0f, 0x00FFFF02);
    x3_njb_color(&builder, levelAlpha);
    x3_planeGroupStripQuad(&builder, baseX, baseY, -2.0f, -2.0f, 28.0f, 47.0f, 0x00FFFF03);
    x3_njb_end(&builder);
}

/* Adds one quad of the level indicator to its strip: the corners are the vertex values of the original, in sixteenths
 * of a pixel from the origin. */
static void x3_levelIndicatorQuad(X3NjBuilder *builder, s32 baseX16, s32 baseY16, s32 left, s32 top, s32 right,
                                  s32 bottom, u32 depth) {
    x3_njb_vertex_held(builder, baseX16 + (left << 4), baseY16 + (top << 4), depth);
    x3_njb_vertex_held(builder, baseX16 + (left << 4), baseY16 + (bottom << 4), depth);
    x3_njb_vertex(builder, baseX16 + (right << 4), baseY16 + (top << 4), depth);
    x3_njb_vertex(builder, baseX16 + (right << 4), baseY16 + (bottom << 4), depth);
}

/* Draws the level indicator: one tinted plane with the glyph, then four quads of a triangle strip at the
 * gSceneOriginTable origin in black and white at the level. */
void x3_levelIndicatorDraw(s32 level) {
    NjPlaneWithTail levelPlane;
    X3NjBuilder builder;
    s32 baseX16;
    s32 baseY16;
    u32 levelAlpha;

    x3_njPlaneInit(&levelPlane.plane);
    x3_njPlaneSetOffset(&levelPlane.plane, (x3_gSceneOriginTable[0] - 7), (x3_gSceneOriginTable[1] + 55));
    x3_njPlaneSetTint(&levelPlane.plane, 128.0f, 128.0f, 128.0f);
    x3_njPlaneSetLevel(&levelPlane.plane, level);
    x3_njPlaneSetMode(&levelPlane.plane, 2);
    x3_njPlaneDrawGlyph(&levelPlane.plane, 127, 0);
    levelAlpha = (u32)level << 24;
    baseX16 = x3_gSceneOriginTable[0] << 4;
    baseY16 = x3_gSceneOriginTable[1] << 4;
    x3_njb_init(&builder);
    x3_njb_blend_word(&builder, 0x8000000044ULL);
    x3_njb_scissor(&builder, 0, 0x1FF, 0, 0x1BF);
    x3_njb_test_word(&builder, 0x70003);
    x3_njb_begin(&builder, X3_NJB_TRIANGLE_STRIP, 0);
    x3_njb_color(&builder, 0);
    x3_levelIndicatorQuad(&builder, baseX16, baseY16, 0x702, 0x726, 0x71C, 0x753, 0x00FFFF04);
    x3_njb_color(&builder, levelAlpha);
    x3_levelIndicatorQuad(&builder, baseX16, baseY16, 0x6FD, 0x720, 0x721, 0x759, 0x00FFFF01);
    x3_njb_color(&builder, levelAlpha | 0xFFFFFF);
    x3_levelIndicatorQuad(&builder, baseX16, baseY16, 0x6FF, 0x722, 0x71F, 0x757, 0x00FFFF02);
    x3_njb_color(&builder, levelAlpha);
    x3_levelIndicatorQuad(&builder, baseX16, baseY16, 0x700, 0x724, 0x71E, 0x755, 0x00FFFF03);
    x3_njb_end(&builder);
}

typedef struct PlaneOffsetPair {
    s32 x;
    s32 y;
} PlaneOffsetPair;

typedef struct PlaneOffsetTable {
    PlaneOffsetPair pairs[8];
} PlaneOffsetTable;

extern const s32 x3_gLevelMarkerOffsets[4][4];

/* Draws the level marker once per entry of the 8-entry offset table read from gLevelMarkerOffsets, offset from
 * gSceneOriginTable. */
void x3_levelMarkersDraw(s32 level) {
    NjPlaneWithTail levelRecord;
    PlaneOffsetTable markerDeltas;
    s32 originX;
    s32 originY;
    s32 markerIndex;
    PlaneOffsetPair *markerDelta;

    originX = x3_gSceneOriginTable[0] - 7;
    markerDeltas = *(PlaneOffsetTable *)((const s32(*)[4]) & x3_gLevelMarkerOffsets);
    originY = x3_gSceneOriginTable[1] + 55;
    x3_njPlaneInit(&levelRecord.plane);
    x3_njPlaneSetTint(&levelRecord.plane, 128.0f, 128.0f, 128.0f);
    x3_njPlaneSetLevel(&levelRecord.plane, level);
    x3_njPlaneSetMode(&levelRecord.plane, 34);
    markerDelta = markerDeltas.pairs;
    for (markerIndex = 0; markerIndex < 8; markerIndex++, markerDelta++) {
        x3_njPlaneSetOffset(&levelRecord.plane, originX + markerDelta->x, originY + markerDelta->y);
        x3_njPlaneDrawGlyph(&levelRecord.plane, 127, 0);
    }
}

/* Intentionally empty sync hook. */
void x3_planeGroupNoopSync(void) {}

/* Intentionally empty reset hook. */
void x3_planeGroupNoopReset(void) {}

typedef enum SceneQueueState { SCENE_QUEUE_IDLE, SCENE_QUEUE_PENDING } SceneQueueState;

typedef enum SceneActivityMode {
    SCENE_ACTIVITY_0,
    SCENE_ACTIVITY_1,
    SCENE_ACTIVITY_2,
    SCENE_ACTIVITY_3,
    SCENE_ACTIVITY_4,
    SCENE_ACTIVITY_5,
    SCENE_ACTIVITY_6
} SceneActivityMode;

/* Synchronizes window plane groups 4..15 from the queue tables (or shifts by queueTail when useQueueTables is zero). */
void x3_sceneWindowSlotsSync(s8 useQueueTables) {
    s32 i;
    s32 blocked = 0;

    if (useQueueTables != 0) {
        for (i = 0; i < 12; i++) {
            if (x3_gTurnOrderLane.queue[i] != 0 && !blocked) {
                if (x3_gTurnOrderLane.kinds[i] == 6 && x3_gTurnOrderLane.groups[i + 4].activityMode == 1) {
                    x3_gTurnOrderLane.kinds[i] = x3_gTurnOrderLane.groups[i + 4].activityMode;
                }
                x3_gTurnOrderLane.groups[i + 4].enabled = x3_gTurnOrderLane.queue[i];
                {
                    s32 activityMode = x3_gTurnOrderLane.kinds[i];
                    s32 queued = x3_gTurnOrderLane.table_3840[i];

                    x3_gTurnOrderLane.groups[i + 4].queued = queued;
                    x3_gTurnOrderLane.groups[i + 4].activityMode = activityMode;
                }
            } else {
                x3_gTurnOrderLane.groups[i + 4].enabled = 0;
                blocked = 1;
                x3_gTurnOrderLane.groups[i + 4].activityMode = 0;
                x3_gTurnOrderLane.groups[i + 4].queued = 0;
            }
        }
    } else {
        for (i = 0; i < 12; i++) {
            s32 firstWindowSlot = x3_gTurnOrderLane.prevWindowCursor < 0 ? 0 : x3_gTurnOrderLane.prevWindowCursor;

            if (i == firstWindowSlot) {
                x3_gTurnOrderLane.groups[i + 4].enabled = x3_gTurnOrderLane.queue[x3_gTurnOrderLane.headMark];
                {
                    s32 activityMode = x3_gTurnOrderLane.kinds[x3_gTurnOrderLane.headMark];
                    s32 queued = x3_gTurnOrderLane.table_3840[x3_gTurnOrderLane.headMark];

                    x3_gTurnOrderLane.groups[i + 4].queued = queued;
                    x3_gTurnOrderLane.groups[i + 4].activityMode = activityMode;
                }
            } else if (i >= x3_gTurnOrderLane.windowCursor) {
                s32 queueIndex = x3_gTurnOrderLane.currentIndex + (i - x3_gTurnOrderLane.windowCursor);

                x3_gTurnOrderLane.groups[i + 4].enabled = x3_gTurnOrderLane.queue[queueIndex];
                {
                    s32 activityMode = x3_gTurnOrderLane.kinds[queueIndex];
                    s32 queued = x3_gTurnOrderLane.table_3840[queueIndex];

                    x3_gTurnOrderLane.groups[i + 4].queued = queued;
                    x3_gTurnOrderLane.groups[i + 4].activityMode = activityMode;
                }
            } else {
                x3_gTurnOrderLane.groups[i + 4].enabled = x3_gTurnOrderLane.queue[i];
                x3_gTurnOrderLane.groups[i + 4].activityMode = x3_gTurnOrderLane.kinds[i];
                x3_gTurnOrderLane.groups[i + 4].queued = x3_gTurnOrderLane.table_3840[i];
            }
        }
        if (x3_gTurnOrderLane.flagAccepted != 0 && x3_gTurnOrderLane.flagDone != 0 &&
            x3_gTurnOrderLane.statusFlag >= 0) {
            s32 windowCursorIndex = x3_gTurnOrderLane.windowCursor;

            x3_gTurnOrderLane.flagDone = 0;
            x3_gTurnOrderLane.flagAccepted = 0;
            x3_gTurnOrderLane.groups[0].enabled = x3_gTurnOrderLane.groups[windowCursorIndex + 4].enabled;
        }
    }
}

typedef enum SlotModeView {
    SLOT_MODE_0View,
    SLOT_MODE_1View,
    SLOT_MODE_2View,
    SLOT_MODE_3View,
    SLOT_MODE_4View,
    SLOT_MODE_5View,
    SLOT_MODE_6
} SlotModeView;

/* Keeps slot slotNumber clear of the earlier slots down to windowCursor: a slot in mode 1 pushes anchorX to 28 past its
 * anchor, otherwise the depth is set (-17.5 or -3.5). */
void x3_sceneSlotAvoidOverlap(s32 slotNumber) {
    s32 previousSlot;

    if (slotNumber == 0) {
        return;
    }
    if (x3_gTurnOrderLane.groups[slotNumber + 4].activityMode == 6) {
        for (previousSlot = slotNumber - 1; previousSlot >= x3_gTurnOrderLane.windowCursor; previousSlot--) {
            if (previousSlot >= 0) {
                s32 scanActivityMode = x3_gTurnOrderLane.groups[previousSlot + 4].activityMode;

                if (scanActivityMode == 1) {
                    f32 minAnchorX = x3_gTurnOrderLane.groups[previousSlot + 4].x + 28.0f;

                    if (x3_gTurnOrderLane.groups[slotNumber + 4].x < minAnchorX) {
                        x3_gTurnOrderLane.groups[slotNumber + 4].x = minAnchorX;
                        x3_gTurnOrderLane.groups[slotNumber + 4].depth = 0.0f;
                        x3_gTurnOrderLane.groups[slotNumber + 4].activityMode = scanActivityMode;
                        x3_gTurnOrderLane.kinds[slotNumber] = scanActivityMode;
                    } else {
                        x3_gTurnOrderLane.groups[slotNumber + 4].depth = -17.5f;
                    }
                }
            }
        }
    } else {
        for (previousSlot = slotNumber - 1; previousSlot >= x3_gTurnOrderLane.windowCursor; previousSlot--) {
            if (previousSlot >= 0) {
                s32 scanActivityMode = x3_gTurnOrderLane.groups[previousSlot + 4].activityMode;

                if (scanActivityMode == 1 || scanActivityMode == 5) {
                    f32 minAnchorX = x3_gTurnOrderLane.groups[previousSlot + 4].x + 28.0f;

                    if (x3_gTurnOrderLane.groups[slotNumber + 4].x < minAnchorX) {
                        x3_gTurnOrderLane.groups[slotNumber + 4].x = minAnchorX;
                        x3_gTurnOrderLane.groups[slotNumber + 4].depth = 0.0f;
                        if (scanActivityMode == 6) {
                            x3_gTurnOrderLane.groups[previousSlot + 4].activityMode = 1;
                        }
                    } else {
                        x3_gTurnOrderLane.groups[slotNumber + 4].depth = -3.5f;
                    }
                }
            }
        }
    }
}

/* Stores counterValue as the index of the current turn. */
void x3_counterSet(s32 counterValue) {
    x3_gTurnOrderLane.currentIndex = counterValue;
}

/* Zeroes 32 cells of the scene queue and table_37C0 in the scene state block. */
void x3_sceneWordTablesClear(void) {
    s32 tableCellIndex;

    for (tableCellIndex = 0; tableCellIndex < 32; tableCellIndex++) {
        x3_gTurnOrderLane.queue[tableCellIndex] = 0;
        x3_gTurnOrderLane.kinds[tableCellIndex] = 0;
    }
}

/* Clears all 16 plane groups of gTurnOrderLane, seeds active slots 0..11 from queue/table_37C0 (setting mode 5 on
 * inactive slots), and resets the state cursors. */
void x3_sceneSlotGroupsReset(void) {
    s32 slotIndex;
    s32 initialAlpha = 0;

    memset(&x3_gTurnOrderLane.groups[4], 0, 12 * sizeof(PlaneGroup));
    memset(&x3_gTurnOrderLane.groups[0], 0, 4 * sizeof(PlaneGroup));
    for (slotIndex = 0; slotIndex < 32; slotIndex++) {
        if (slotIndex < 12 && x3_gTurnOrderLane.queue[slotIndex] != 0 && x3_gTurnOrderLane.kinds[slotIndex] != 0) {
            f32 anchorX = (f32)x3_gSceneOriginTable[0] + slotIndex * 28.0f;
            f32 anchorY = (f32)x3_gSceneOriginTable[1];
            s32 activityMode;

            x3_gTurnOrderLane.groups[slotIndex + 4].enabled = x3_gTurnOrderLane.queue[slotIndex];
            x3_gTurnOrderLane.groups[slotIndex + 4].x = anchorX + 38.0f;
            x3_gTurnOrderLane.groups[slotIndex + 4].y = anchorY;
            x3_gTurnOrderLane.groups[slotIndex + 4].labelX = anchorX;
            x3_gTurnOrderLane.groups[slotIndex + 4].labelY = anchorY;
            x3_gTurnOrderLane.groups[slotIndex + 4].depth = -19.0f / 3.0f;
            activityMode = x3_gTurnOrderLane.kinds[slotIndex];
            x3_gTurnOrderLane.levels[slotIndex] = 0;
            x3_gTurnOrderLane.groups[slotIndex + 4].pendingMode = activityMode;
            x3_gTurnOrderLane.groups[slotIndex + 4].rowValue = 0;
            x3_gTurnOrderLane.groups[slotIndex + 4].activityMode = activityMode;
            x3_gTurnOrderLane.groups[slotIndex + 4].alpha = initialAlpha;
        } else {
            x3_gTurnOrderLane.queue[slotIndex] = 0;
            x3_gTurnOrderLane.kinds[slotIndex] = 5;
            x3_gTurnOrderLane.table_3840[slotIndex] = 0;
        }
    }
    x3_gTurnOrderLane.laneMode = 1;
    x3_gTurnOrderLane.currentIndex = 0;
    x3_gTurnOrderLane.queueHead = 0;
    x3_gTurnOrderLane.headMark = 0;
    x3_gTurnOrderLane.windowCursor = 0;
    x3_gTurnOrderLane.activeSlot = 0;
    x3_gTurnOrderLane.resetCounter = 0;
    x3_gTurnOrderLane.modeChangePending = 0;
    x3_gTurnOrderLane.flagDone = 0;
    x3_gTurnOrderLane.prevWindowCursor = 0;
}

s32 x3_axisStepToLimit(PlaneGroup *planeGroup);

/* Per frame: fades in the groups 4..15 that resetCounter selects, runs their stage, counts the owned groups, then sets
 * the alpha of groups 0..3 from their slot mode. */
void x3_sceneGroupsFrameUpdate(void) {
    s32 i;
    s32 ownedGroupCount = 0;

    for (i = 0; i < 12; i++) {
        if (i < x3_gTurnOrderLane.resetCounter / 2) {
            x3_axisStepToLimit(&x3_gTurnOrderLane.groups[i + 4]);
            x3_gTurnOrderLane.levels[i] = (x3_gTurnOrderLane.levels[i] + 64.0f / 3.0f);
            if (x3_gTurnOrderLane.levels[i] > 128.0f) {
                x3_gTurnOrderLane.levels[i] = 128;
            }
            x3_planeGroupSetAlpha(&x3_gTurnOrderLane.groups[i + 4], x3_gTurnOrderLane.levels[i]);
            x3_gTurnOrderLane.groups[i + 4].rowValue++;
        }
        if (x3_gTurnOrderLane.groups[i + 4].enabled != 0) {
            ownedGroupCount++;
        }
        x3_planeGroupStageStep(&x3_gTurnOrderLane.groups[i + 4]);
    }
    for (i = 0; i < 4; i++) {
        u32 slotActivityMode = x3_gTurnOrderLane.groups[i].activityMode;

        switch (slotActivityMode) {
        case 4:
            x3_gTurnOrderLane.levels[12 + i] = (x3_gTurnOrderLane.levels[12 + i] - 16.0f);
            if (x3_gTurnOrderLane.levels[12 + i] < 0.0f) {
                x3_gTurnOrderLane.levels[12 + i] = 0;
            }
            break;
        case 3: {
            s32 slotQueueTarget = x3_gTurnOrderLane.groups[i].pendingMode;

            if (slotQueueTarget == 2 || slotQueueTarget == 4) {
                x3_gTurnOrderLane.levels[12 + i] = 0;
                x3_gTurnOrderLane.groups[i].activityMode = slotQueueTarget;
                x3_gTurnOrderLane.groups[i].phase = 9;
            }
        } break;
        case 1: x3_gTurnOrderLane.levels[12 + i] = 128; break;
        default: x3_gTurnOrderLane.levels[12 + i] = 128; break;
        }
        x3_planeGroupSetAlpha(&x3_gTurnOrderLane.groups[i], x3_gTurnOrderLane.levels[12 + i]);
        x3_planeGroupStageStep(&x3_gTurnOrderLane.groups[i]);
    }
    x3_gTurnOrderLane.resetCounter++;
    if (x3_gTurnOrderLane.groups[ownedGroupCount + 3].rowValue >= 13) {
        x3_gTurnOrderLane.flagDone = 0;
        x3_gTurnOrderLane.modeChangePending = 1;
    }
}

/* Returns 1 when the scene status flag is 1. */
s32 x3_turnLaneIsOpening(void) {
    return x3_gTurnOrderLane.laneMode == 1;
}

/* Enables slot (clamped to 0..1) with enabled as its 0x344 word, unless it is already enabled in state 1. Sets both
 * group origins from gSceneOriginTable[2..5]; returns 0 when refused, else 1. */
s32 x3_sceneSlotEnable(s32 slotNumber, s32 enabled) {
    s32 *anchorValues;

    if (slotNumber >= 2) {
        slotNumber = 1;
    }
    if (x3_gTurnOrderLane.groups[slotNumber].enabled != 0 && x3_gTurnOrderLane.groups[slotNumber].activityMode == 1) {
        return 0;
    }
    {
        x3_gTurnOrderLane.groups[slotNumber].enabled = enabled;
        x3_gTurnOrderLane.groups[slotNumber].activityMode = 1;
        x3_planeGroupSetAlpha((PlaneGroup *)&x3_gTurnOrderLane.groups[slotNumber], 128);
        anchorValues = &x3_gSceneOriginTable[2];
        x3_gTurnOrderLane.groups[0].x = anchorValues[0];
        x3_gTurnOrderLane.groups[0].y = anchorValues[1];
        x3_gTurnOrderLane.groups[1].x = anchorValues[2];
        x3_gTurnOrderLane.groups[1].y = anchorValues[3];
        x3_gTurnOrderLane.groups[0].labelX = anchorValues[0];
        x3_gTurnOrderLane.groups[0].labelY = anchorValues[1];
        x3_gTurnOrderLane.groups[1].labelX = anchorValues[2];
        x3_gTurnOrderLane.groups[1].labelY = anchorValues[3];
    }
    return 1;
}

/* Sets the activity mode of scene slot slotNumber unless the new mode is 1 (the active value). */
void x3_slotActivityModeSet(s32 slotNumber, s32 newActivityMode) {
    if (newActivityMode != 1) {
        x3_gTurnOrderLane.groups[slotNumber].activityMode = newActivityMode;
    }
}

/* Sets the highlight flag of scene group slotNumber to 1 when amount is positive, else 0. */
void x3_slotSetFlagPositive(s32 slotNumber, s32 amount) {
    x3_gTurnOrderLane.groups[slotNumber].highlightFlag = 0;
    if (amount > 0) {
        x3_gTurnOrderLane.groups[slotNumber].highlightFlag = 1;
    }
}

typedef enum SceneMode {
    SCENE_MODE_0,
    SCENE_MODE_1,
    SCENE_MODE_2,
    SCENE_MODE_3,
    SCENE_MODE_4,
    SCENE_MODE_5,
    SCENE_MODE_6
} SceneMode;

/* Pops the slot queue: shifts the 0x3740 queue, moves a slot that has an owner into group 3, then sets up the active
 * group (word_38C8 + 4) and the tail group from the queue. */
void x3_sceneSlotQueuePop(s32 slotNumber) {
    s32 shiftIndex;
    f32 slotHomeX;
    f32 slotHomeY;
    f32 homeX;
    f32 homeY;

    x3_gTurnOrderLane.groups[3].enabled = 0;
    x3_gTurnOrderLane.cursor = x3_gTurnOrderLane.currentIndex;
    x3_gTurnOrderLane.activeSlot = x3_gTurnOrderLane.windowCursor;
    for (shiftIndex = 31; shiftIndex > x3_gTurnOrderLane.currentIndex; shiftIndex--) {
        if (shiftIndex > 0) {
            x3_gTurnOrderLane.queue[shiftIndex] = x3_gTurnOrderLane.queue[shiftIndex - 1];
        }
    }
    if (x3_gTurnOrderLane.groups[slotNumber].activityMode == 3 ||
        x3_gTurnOrderLane.groups[slotNumber].activityMode == 4) {
        x3_gTurnOrderLane.queue[x3_gTurnOrderLane.currentIndex + 1] = x3_gTurnOrderLane.groups[slotNumber].enabled;
        x3_gTurnOrderLane.word_38C4 = slotNumber + 1;
    }
    if (x3_gTurnOrderLane.groups[slotNumber].enabled != 0) {
        x3_gTurnOrderLane.groups[3] = x3_gTurnOrderLane.groups[slotNumber];
        slotHomeX = x3_gSceneOriginTable[slotNumber * 2 + 2];
        slotHomeY = x3_gSceneOriginTable[slotNumber * 2 + 3];
        x3_gTurnOrderLane.groups[3].enabled = x3_gTurnOrderLane.groups[slotNumber].enabled;
        x3_gTurnOrderLane.groups[3].activityMode = x3_gTurnOrderLane.groups[slotNumber].activityMode;
        x3_gTurnOrderLane.groups[3].y = slotHomeY;
        x3_gTurnOrderLane.groups[3].x = slotHomeX;
        x3_gTurnOrderLane.groups[3].labelX = slotHomeX;
        x3_gTurnOrderLane.groups[3].labelY = 448.0f;
        x3_gTurnOrderLane.groups[3].scale = 6.0f;
        x3_gTurnOrderLane.groups[3].depth = 0.0f;
        x3_gTurnOrderLane.groups[slotNumber].enabled = 0;
        x3_gTurnOrderLane.groups[slotNumber].activityMode = 0;
        x3_gTurnOrderLane.groups[slotNumber].highlightFlag = 0;
    }
    x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4].enabled =
        x3_gTurnOrderLane.queue[x3_gTurnOrderLane.currentIndex];
    {
        f32 newGroupX = x3_gSceneOriginTable[0];
        s32 queuedMode = x3_gTurnOrderLane.kinds[x3_gTurnOrderLane.currentIndex];

        x3_gTurnOrderLane.levels[x3_gTurnOrderLane.activeSlot] = 128;
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4].activityMode = (SceneMode)queuedMode;
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4].x = newGroupX;
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4].y = x3_gSceneOriginTable[1];
    }
    x3_planeGroupSetAlpha(&x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4],
                          x3_gTurnOrderLane.levels[x3_gTurnOrderLane.activeSlot]);
    for (shiftIndex = 0; shiftIndex < 12; shiftIndex++) {
        x3_planeGroupStageStep(&x3_gTurnOrderLane.groups[shiftIndex + 4]);
    }
    homeX = x3_gSceneOriginTable[0];
    homeY = x3_gSceneOriginTable[1];
    x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4].activityMode =
        x3_gTurnOrderLane.kinds[x3_gTurnOrderLane.cursor];
    x3_gTurnOrderLane.laneMode = 2;
    x3_gTurnOrderLane.groups[x3_gTurnOrderLane.word_38C4 - 1].enabled = 0;
    x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].enabled =
        x3_gTurnOrderLane.queue[x3_gTurnOrderLane.cursor];
    x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].x = homeX;
    x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].y = homeY;
    x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].labelX = homeX;
    {
        s32 queuedMode = x3_gTurnOrderLane.kinds[x3_gTurnOrderLane.cursor];

        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].activityMode = queuedMode;
        x3_gTurnOrderLane.queue[x3_gTurnOrderLane.cursor + 1] = x3_gTurnOrderLane.queue[x3_gTurnOrderLane.cursor];
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].labelY = homeY;
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].depth = 0.0f;
        x3_gTurnOrderLane.kinds[x3_gTurnOrderLane.cursor + 1] = x3_gTurnOrderLane.kinds[x3_gTurnOrderLane.cursor];
    }
    x3_gTurnOrderLane.windowCursor = x3_gTurnOrderLane.activeSlot;
    if (x3_gTurnOrderLane.groups[0].enabled != 0 || x3_gTurnOrderLane.groups[1].enabled != 0) {
        x3_gTurnOrderLane.modeChangePending = 0;
        x3_gTurnOrderLane.laneMode = 4;
    }
}

typedef enum SlotMode {
    SLOT_MODE_0,
    SLOT_MODE_1,
    SLOT_MODE_2,
    SLOT_MODE_3,
    SLOT_MODE_4,
    SLOT_MODE_5,
    SLOT_MODE_9 = 9
} SlotMode;

/* Activates the queued slot slotNumber (slots 0 and 1 move into group 2 unless their mode is 3 or 4), then sets the
 * active slot from the queue and runs the 12 group stages. */
void x3_sceneSlotActivate(s32 slotNumber) {
    s32 loopIndex;
    SlotMode queuedMode;

    x3_gTurnOrderLane.activeSlot = x3_gTurnOrderLane.windowCursor;
    x3_gTurnOrderLane.cursor = x3_gTurnOrderLane.currentIndex;
    if (x3_gTurnOrderLane.groups[slotNumber].enabled != 0) {
        if (x3_gTurnOrderLane.groups[slotNumber].activityMode != SLOT_MODE_4 &&
            x3_gTurnOrderLane.groups[slotNumber].activityMode != SLOT_MODE_3) {
            x3_gTurnOrderLane.groups[2].enabled = 0;
            for (loopIndex = 31; loopIndex > x3_gTurnOrderLane.currentIndex; loopIndex--) {
                if (loopIndex > 0) {
                    x3_gTurnOrderLane.queue[loopIndex] = x3_gTurnOrderLane.queue[loopIndex - 1];
                }
            }
            x3_gTurnOrderLane.queue[x3_gTurnOrderLane.currentIndex + 1] = x3_gTurnOrderLane.groups[slotNumber].enabled;
            switch (slotNumber) {
            case 0:
                if (x3_gTurnOrderLane.groups[0].enabled != 0) {
                    x3_gTurnOrderLane.groups[2].activityMode = x3_gTurnOrderLane.groups[0].activityMode;
                    x3_gTurnOrderLane.groups[2] = x3_gTurnOrderLane.groups[0];
                    x3_gTurnOrderLane.groups[2].depth = 6.0f;
                    x3_gTurnOrderLane.groups[2].x = x3_gSceneOriginTable[2];
                    x3_gTurnOrderLane.groups[2].labelX = x3_gSceneOriginTable[0];
                    x3_gTurnOrderLane.groups[2].y = x3_gSceneOriginTable[3];
                    x3_gTurnOrderLane.groups[2].labelY = x3_gSceneOriginTable[1];
                    x3_gTurnOrderLane.groups[0].highlightFlag = 0;
                    x3_gTurnOrderLane.groups[2].scale = 0;
                    x3_gTurnOrderLane.groups[0].activityMode = 0;
                    x3_gTurnOrderLane.groups[0].enabled = 0;
                }
                break;
            case 1:
                if (x3_gTurnOrderLane.groups[1].enabled != 0) {
                    x3_gTurnOrderLane.groups[2].activityMode = x3_gTurnOrderLane.groups[1].activityMode;
                    x3_gTurnOrderLane.groups[2] = x3_gTurnOrderLane.groups[1];
                    x3_gTurnOrderLane.groups[2].depth = 6.0f;
                    x3_gTurnOrderLane.groups[2].x = x3_gSceneOriginTable[4];
                    x3_gTurnOrderLane.groups[2].labelX = x3_gSceneOriginTable[0];
                    x3_gTurnOrderLane.groups[2].y = x3_gSceneOriginTable[5];
                    x3_gTurnOrderLane.groups[2].labelY = x3_gSceneOriginTable[1];
                    x3_gTurnOrderLane.groups[1].highlightFlag = 0;
                    x3_gTurnOrderLane.groups[2].scale = 0;
                    x3_gTurnOrderLane.groups[1].activityMode = 0;
                    x3_gTurnOrderLane.groups[1].enabled = 0;
                }
                break;
            }
        }
    }
    x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4].enabled =
        x3_gTurnOrderLane.queue[x3_gTurnOrderLane.currentIndex];
    queuedMode = x3_gTurnOrderLane.kinds[x3_gTurnOrderLane.currentIndex];
    if (queuedMode == 1) {
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4].activityMode = queuedMode;
    } else {
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4].activityMode = SLOT_MODE_5;
    }
    x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4].x = x3_gSceneOriginTable[0];
    x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4].y = x3_gSceneOriginTable[1];
    x3_gTurnOrderLane.levels[x3_gTurnOrderLane.activeSlot] = 128;
    x3_planeGroupSetAlpha(&x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4],
                          x3_gTurnOrderLane.levels[x3_gTurnOrderLane.activeSlot]);
    for (loopIndex = 0; loopIndex < 12; loopIndex++) {
        x3_planeGroupStageStep(&x3_gTurnOrderLane.groups[loopIndex + 4]);
    }
    x3_gTurnOrderLane.laneMode = 4;
    x3_gTurnOrderLane.modeChangePending = 0;
    x3_gTurnOrderLane.resetCounter = 0;
}

/* Per frame: while slot 2 is enabled, steps the active slot (mode, position, level fade) and the four groups, and sets
 * flagF8 when group 2 reports done. */
void x3_sceneSlotStep(void) {
    s32 groupTwoFinished;
    s32 cursorMode;

    if (x3_gTurnOrderLane.groups[2].enabled != 0) {
        cursorMode = x3_gTurnOrderLane.kinds[x3_gTurnOrderLane.cursor];
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4].activityMode = cursorMode;
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4].labelX = x3_gSceneOriginTable[0] - 28.0f;
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4].labelY = x3_gSceneOriginTable[1];
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4].depth = -3.5f;
        if (cursorMode == 2) {
            x3_axisStepToLimit(&x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4]);
        }
        x3_gTurnOrderLane.levels[x3_gTurnOrderLane.activeSlot] -= 16.0f;
        if (x3_gTurnOrderLane.levels[x3_gTurnOrderLane.activeSlot] < 0.0f) {
            x3_gTurnOrderLane.levels[x3_gTurnOrderLane.activeSlot] = 0;
        }
        x3_planeGroupSetAlpha(&x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4],
                              x3_gTurnOrderLane.levels[x3_gTurnOrderLane.activeSlot]);
        x3_planeGroupStageStep(&x3_gTurnOrderLane.groups[x3_gTurnOrderLane.activeSlot + 4]);
        groupTwoFinished = x3_axisStepToLimit(&x3_gTurnOrderLane.groups[2]);
        x3_planeGroupSetAlpha(&x3_gTurnOrderLane.groups[2], 128);
        x3_planeGroupStageStep(&x3_gTurnOrderLane.groups[0]);
        x3_planeGroupStageStep(&x3_gTurnOrderLane.groups[1]);
        x3_planeGroupStageStep(&x3_gTurnOrderLane.groups[2]);
        x3_planeGroupStageStep(&x3_gTurnOrderLane.groups[3]);
        x3_gTurnOrderLane.resetCounter++;
        if (groupTwoFinished != 0) {
            x3_gTurnOrderLane.modeChangePending = 1;
        }
    }
}

typedef enum SceneWindowSlot { SCENE_WINDOW_SLOT_0 = 0 } SceneWindowSlot;

/* Advances the active window slot when group 2 is enabled: copies origin/highlight/mode into the tail group, resets
 * modeChangePending and updates windowCursor, headMark, queueHead and groups 2/3. */
void x3_sceneWindowAdvance(void) {
    s32 tailSlot;
    s32 nextSlot;
    s32 highlightValue;
    f32 homeX;
    f32 homeY;
    SceneStateBlock *state;
    s32 *highlightDst;

    if (x3_gTurnOrderLane.groups[2].enabled != 0) {
        state = &x3_gTurnOrderLane;
        x3_gTurnOrderLane.laneMode = 2;
        homeX = x3_gSceneOriginTable[0];
        homeY = x3_gSceneOriginTable[1];
        highlightValue = x3_gTurnOrderLane.groups[2].highlightFlag;
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].x = homeX;
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].y = homeY;
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].labelX = homeX;
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].labelY = homeY;
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].depth = 0.0f;
        highlightDst = &x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].highlightFlag;
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].enabled =
            x3_gTurnOrderLane.queue[x3_gTurnOrderLane.currentIndex];
        tailSlot = x3_gTurnOrderLane.currentIndex;
        nextSlot = x3_gTurnOrderLane.activeSlot;
        x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].activityMode = x3_gTurnOrderLane.kinds[tailSlot];
        x3_gTurnOrderLane.modeChangePending = 0;
        *highlightDst = highlightValue;
        x3_gTurnOrderLane.windowCursor = nextSlot;
        if (nextSlot == 0) {
            x3_gTurnOrderLane.headMark = tailSlot;
        } else {
            x3_gTurnOrderLane.headMark = tailSlot - 1;
        }
        state->queueHead = tailSlot;
        x3_gTurnOrderLane.groups[2].enabled = 0;
        x3_gTurnOrderLane.groups[3].enabled = 0;
    }
}

/* Fills the records after the enabled ones from values: each value > 0 enables one record and places it, the rest get x
 * 540; then runs the stage of all 12 records. */
void x3_sceneRecordsFill(s32 *queuedValues, s32 queuedRecordCount) {
    s32 recordCursor;
    s32 enabledRecordCount;
    s32 queuedFillEnd;
    s32 *queuedValueCursor;
    s32 queuedValue;

    enabledRecordCount = 0;
    for (recordCursor = 0; recordCursor < 12; recordCursor++) {
        if (x3_gTurnOrderLane.groups[4 + recordCursor].enabled != 0) {
            enabledRecordCount += 1;
        }
    }
    recordCursor = enabledRecordCount;
    if (recordCursor < 12) {
        queuedFillEnd = recordCursor + queuedRecordCount;
        queuedValueCursor = queuedValues;
        for (; recordCursor < 12; recordCursor++) {
            if (recordCursor < queuedFillEnd) {
                queuedValue = *queuedValueCursor;
                if (queuedValue > 0) {
                    x3_gTurnOrderLane.kinds[recordCursor] = 6;
                    x3_gTurnOrderLane.queue[recordCursor] = queuedValue;
                    queuedValueCursor++;
                    x3_gTurnOrderLane.groups[4 + recordCursor].x = (recordCursor * 38.0f) + 512.0f;
                    x3_gTurnOrderLane.groups[4 + recordCursor].depth = -17.5f;
                    x3_gTurnOrderLane.groups[4 + recordCursor].enabled = queuedValue;
                    x3_gTurnOrderLane.groups[4 + recordCursor].y = x3_gSceneOriginTable[1];
                    x3_gTurnOrderLane.groups[4 + recordCursor].labelY = x3_gSceneOriginTable[1];
                    x3_gTurnOrderLane.groups[4 + recordCursor].labelX = x3_gSceneOriginTable[0];
                    x3_gTurnOrderLane.groups[4 + recordCursor].activityMode = x3_gTurnOrderLane.kinds[recordCursor];
                } else {
                    x3_gTurnOrderLane.groups[4 + recordCursor].x = 540.0f;
                }
            } else {
                x3_gTurnOrderLane.groups[4 + recordCursor].x = 540.0f;
            }
        }
    }
    for (recordCursor = 0; recordCursor < 12; recordCursor++) {
        x3_planeGroupStageStep(&x3_gTurnOrderLane.groups[4 + recordCursor]);
    }
}

/* Counts the consecutive scene slots from group 4 (up to 12) whose activityMode is not 1,
   stopping at the first active one. */
s32 x3_slotCountIdle(void) {
    s32 idleSlotCount = 0;

    while (idleSlotCount < 12 && x3_gTurnOrderLane.groups[4 + idleSlotCount].activityMode != 1) {
        idleSlotCount += 1;
    }
    return idleSlotCount;
}

/* Synchronizes window plane groups 4..15 from the queue tables (or shifts by queueTail when fromTables is zero). */
void x3_sceneWindowSlotsSync(s8 fromTables);
extern void x3_sceneSlotAvoidOverlap(s32 index);

const s32 x3_gLevelMarkerOffsets[4][4] = {{-2, 0, -1, -1}, {0, -2, 1, -1}, {2, 0, 1, 1}, {0, 2, -1, 1}};

/* Scene window update: the window cursor steps forward when the queue moved (jumpToTail moves it to the queue
   tail), the groups 4..15 get their level step and mode transition, then the groups 0..3 do the same. Ends with
   counterLimit = 2. */
void x3_sceneWindowUpdate(s8 jumpToTail) {
    s32 groupIndex;
    s32 pendingMode;

    x3_sceneWindowSlotsSync(jumpToTail);
    if (x3_gTurnOrderLane.currentIndex != x3_gTurnOrderLane.queueHead) {
        x3_gTurnOrderLane.windowCount = 0;
        x3_gTurnOrderLane.prevWindowCursor = x3_gTurnOrderLane.windowCursor;
        x3_gTurnOrderLane.windowCursor = x3_gTurnOrderLane.windowCursor + 1;
    }
    if (jumpToTail != 0) {
        x3_gTurnOrderLane.prevWindowCursor = x3_gTurnOrderLane.windowCursor;
        x3_gTurnOrderLane.windowCursor = x3_gTurnOrderLane.currentIndex;
    }
    x3_gTurnOrderLane.windowCount++;
    if (x3_gTurnOrderLane.windowCount > 16.0f) {
        x3_gTurnOrderLane.windowCount = 16;
    }
    x3_sceneWindowSlotsSync(jumpToTail);
    for (groupIndex = 11; groupIndex >= 0; groupIndex--) {
        switch ((SlotMode)x3_gTurnOrderLane.groups[groupIndex + 4].activityMode) {
        case SLOT_MODE_6:
            x3_gTurnOrderLane.levels[groupIndex] += 8.0f;
            if (x3_gTurnOrderLane.levels[groupIndex] > 128.0f) {
                x3_gTurnOrderLane.levels[groupIndex] = 128;
            }
            x3_gTurnOrderLane.groups[groupIndex + 4].depth = -17.5f;
            x3_axisStepToLimit(&x3_gTurnOrderLane.groups[groupIndex + 4]);
            break;
        case SLOT_MODE_1:
        case SLOT_MODE_5:
            x3_gTurnOrderLane.groups[groupIndex + 4].y = x3_gSceneOriginTable[1];
            x3_gTurnOrderLane.groups[groupIndex + 4].labelY = x3_gSceneOriginTable[1];
            x3_gTurnOrderLane.groups[groupIndex + 4].scale = 0;
            x3_gTurnOrderLane.groups[groupIndex + 4].labelX = x3_gSceneOriginTable[0];
            x3_gTurnOrderLane.groups[groupIndex + 4].depth = -3.5f;
            x3_gTurnOrderLane.levels[groupIndex] = 128;
            x3_axisStepToLimit(&x3_gTurnOrderLane.groups[groupIndex + 4]);
            break;
        case SLOT_MODE_2:
            if (x3_gTurnOrderLane.groups[groupIndex + 4].pendingMode != 3) {
                x3_gTurnOrderLane.levels[groupIndex] -= 16.0f;
                x3_gTurnOrderLane.groups[groupIndex + 4].labelX = x3_gSceneOriginTable[0] - 28.0f;
                x3_gTurnOrderLane.groups[groupIndex + 4].depth = -3.5f;
                if (x3_gTurnOrderLane.levels[groupIndex] < 0.0f) {
                    x3_gTurnOrderLane.levels[groupIndex] = 0;
                }
                x3_gTurnOrderLane.groups[groupIndex + 4].labelX = x3_gSceneOriginTable[0] - 28.0f;
                x3_axisStepToLimit(&x3_gTurnOrderLane.groups[groupIndex + 4]);
            } else {
                x3_gTurnOrderLane.groups[groupIndex + 4].activityMode = SLOT_MODE_3;
            }
            break;
        case SLOT_MODE_4:
            if (x3_gTurnOrderLane.groups[groupIndex + 4].pendingMode == 3) {
                x3_gTurnOrderLane.levels[groupIndex] = 0;
            } else {
                x3_gTurnOrderLane.levels[groupIndex] -= 16.0f;
                if (x3_gTurnOrderLane.levels[groupIndex] < 0.0f) {
                    x3_gTurnOrderLane.levels[groupIndex] = 0;
                    x3_gTurnOrderLane.groups[groupIndex + 4].y = x3_gSceneOriginTable[1];
                    x3_gTurnOrderLane.groups[groupIndex + 4].labelY = x3_gSceneOriginTable[1];
                    x3_gTurnOrderLane.groups[groupIndex + 4].scale = 0;
                    x3_gTurnOrderLane.groups[groupIndex + 4].depth = -3.5f;
                    x3_axisStepToLimit(&x3_gTurnOrderLane.groups[groupIndex + 4]);
                }
            }
            break;
        case SLOT_MODE_3:
            pendingMode = x3_gTurnOrderLane.groups[groupIndex + 4].pendingMode;
            if (pendingMode == 2 || pendingMode == 4) {
                x3_gTurnOrderLane.levels[groupIndex] = 0;
                x3_gTurnOrderLane.groups[groupIndex + 4].activityMode = pendingMode;
                x3_gTurnOrderLane.groups[groupIndex + 4].phase = 9;
            }
            break;
        }
        x3_planeGroupSetAlpha(&x3_gTurnOrderLane.groups[groupIndex + 4], x3_gTurnOrderLane.levels[groupIndex]);
        x3_sceneSlotAvoidOverlap(groupIndex);
        x3_planeGroupStageStep(&x3_gTurnOrderLane.groups[groupIndex + 4]);
        x3_gTurnOrderLane.groups[groupIndex + 4].pendingMode = x3_gTurnOrderLane.groups[groupIndex + 4].activityMode;
    }
    for (groupIndex = 0; groupIndex < 4; groupIndex++) {
        switch ((SlotMode)x3_gTurnOrderLane.groups[groupIndex].activityMode) {
        case 4:
            x3_gTurnOrderLane.levels[12 + groupIndex] -= 16.0f;
            if (x3_gTurnOrderLane.levels[12 + groupIndex] < 0.0f) {
                x3_gTurnOrderLane.levels[12 + groupIndex] = 0;
            }
            break;
        case 3: {
            s32 next = x3_gTurnOrderLane.groups[groupIndex].pendingMode;
            if (next == 2 || next == 4) {
                x3_gTurnOrderLane.levels[12 + groupIndex] = 0;
                x3_gTurnOrderLane.groups[groupIndex].activityMode = next;
                x3_gTurnOrderLane.groups[groupIndex].phase = 9;
            }
        } break;
        case 1: x3_gTurnOrderLane.levels[12 + groupIndex] = 128; break;
        default: x3_gTurnOrderLane.levels[12 + groupIndex] = 128; break;
        }
        x3_planeGroupSetAlpha(&x3_gTurnOrderLane.groups[groupIndex], x3_gTurnOrderLane.levels[12 + groupIndex]);
        x3_planeGroupStageStep(&x3_gTurnOrderLane.groups[groupIndex]);
    }
    x3_gTurnOrderLane.laneMode = 2;
}

/* Returns the scene status flag byte. */
s8 x3_sceneStatusFlagGet(void) {
    return x3_gTurnOrderLane.laneMode;
}

/* Returns 1 when group 0 or group 1 is enabled and active (activityMode 1), else 0. */
s32 x3_slotPairActive(void) {
    if (((x3_gTurnOrderLane.groups[0].enabled != 0) && (x3_gTurnOrderLane.groups[0].activityMode == 1)) ||
        ((x3_gTurnOrderLane.groups[1].enabled != 0) && (x3_gTurnOrderLane.groups[1].activityMode == 1))) {
        return 1;
    }
    return 0;
}

/* Sets flagDone when flagRequested is set, then syncs the window slots (sceneWindowSlotsSync(0)). */
void x3_sceneFlagRequestAcknowledge(void) {
    if (x3_gTurnOrderLane.flagRequested != 0) {
        x3_gTurnOrderLane.flagDone = 1;
    }
    x3_sceneWindowSlotsSync(0);
}

/* Clears the whole scene state block (0x3900 bytes). */
void x3_sceneStateBlockClear(void) {
    memset(&x3_gTurnOrderLane, 0, 0x3900);
}

extern s32 x3_gSceneStatePrevWord;
extern s32 x3_gSelectedPanelIndex[1];
extern void x3_slotSelectCurrent(s32 state);
extern s32 x3_slotGetWordE(s32 visibleSlotIndex);
extern void x3_damageMarkerAClear(void);

/* The scene state word gSelectedPanelIndex[0] (current state) and its previous copy gSceneStatePrevWord. */
static inline void sceneStateWordSet(s32 state) {
    x3_gSelectedPanelIndex[0] = state;
}

/* Returns the scene state word (gSelectedPanelIndex[0]). */
static inline s32 sceneStateWordGet(void) {
    return x3_gSelectedPanelIndex[0];
}

/* Slot-pair scene update: flags the requests while a slot is not idle, runs the counterLimit step (1, 2 or 4), then
   looks up the visible slot index of the window group, sets the state word (the selected panel index, 4 when no panel
   matches) and sets gSelectedPanelChanged when it changed. */
void x3_sceneSlotPairUpdate(s8 jumpToTail) {
    s32 visibleSlotIndex;

    if (x3_gTurnOrderLane.queueHead != x3_gTurnOrderLane.currentIndex) {
        x3_gTurnOrderLane.headMark = x3_gTurnOrderLane.queueHead;
    }
    if ((x3_gTurnOrderLane.groups[0].enabled != 0 && x3_gTurnOrderLane.groups[0].activityMode != SLOT_MODE_4) ||
        (x3_gTurnOrderLane.groups[1].enabled != 0 && x3_gTurnOrderLane.groups[1].activityMode != SLOT_MODE_4)) {
        x3_gTurnOrderLane.flagRequested = 1;
    } else {
        x3_gTurnOrderLane.flagRequested = 0;
        x3_gTurnOrderLane.flagF0 = 0;
    }
    if (x3_gTurnOrderLane.flagRequested != 0) {
        if (x3_gTurnOrderLane.kinds[x3_gTurnOrderLane.currentIndex] == 4) {
            x3_gTurnOrderLane.flagF0 = 1;
        }
    }
    switch (x3_gTurnOrderLane.laneMode) {
    case 1: x3_sceneGroupsFrameUpdate(); break;
    case 2:
        if (x3_gTurnOrderLane.flagF0 == 0) {
            x3_sceneWindowUpdate(jumpToTail);
        }
        x3_gTurnOrderLane.queueHead = x3_gTurnOrderLane.currentIndex;
        break;
    case 4: x3_sceneSlotStep(); break;
    }
    if (x3_gTurnOrderLane.groups[0].enabled == x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].enabled) {
        x3_gTurnOrderLane.statusFlag = 0;
        x3_gTurnOrderLane.flagAccepted = 1;
    } else {
        x3_gTurnOrderLane.flagAccepted = 0;
    }
    sceneStateWordSet(4);
    for (visibleSlotIndex = 0; visibleSlotIndex < 3; visibleSlotIndex++) {
        if (x3_gTurnOrderLane.groups[x3_gTurnOrderLane.windowCursor + 4].enabled == x3_slotGetWordE(visibleSlotIndex)) {
            x3_gSelectedPanelIndex[0] = visibleSlotIndex;
            break;
        }
    }
    x3_slotSelectCurrent(sceneStateWordGet());
    if (sceneStateWordGet() != x3_gSceneStatePrevWord) {
        gSelectedPanelChanged = 1;
        x3_stateTailClear(sceneStateWordGet());
        x3_damageMarkerAClear();
    } else {
        gSelectedPanelChanged = 0;
    }
    x3_gSceneStatePrevWord = sceneStateWordGet();
}

extern const char x3_gSceneModeNamePhase[8];
extern const char x3_gSceneModeNameNormal[8];
extern const char x3_gSceneModeNameBoost[8];
extern const char x3_gSceneDebugFormatMode[16];
extern const char x3_gSceneDebugFormatCounters[40];
extern const char x3_gSceneDebugFormatRow[24];
void x3_xglFontDebugPrintf(s32 x, s32 y, const char *format, ...);

/* Debug text overlay: prints the counterLimit mode name (PHASE, NORMAL or BOOST) with flagRequested, the four debug
   counters and the 12 debug rows (debugTable with each slot's debugRowValue). */
void x3_sceneDebugTextOverlay(void) {
    u8 modeName[0x14];
    s32 rowIndex;

    memset(modeName, 0, 0x14);
    switch (x3_gTurnOrderLane.laneMode) {
    case 1:
        *(s32 *)modeName = *(const s32 *)x3_gSceneModeNamePhase;
        *(unsigned short *)(modeName + 4) = *(const unsigned short *)(x3_gSceneModeNamePhase + 4);
        break;
    case 2:
        *(s32 *)modeName = *(const s32 *)x3_gSceneModeNameNormal;
        *(unsigned short *)(modeName + 4) = *(const unsigned short *)(x3_gSceneModeNameNormal + 4);
        *(modeName + 6) = *(const u8 *)(x3_gSceneModeNameNormal + 6);
        break;
    case 4:
        *(s32 *)modeName = *(const s32 *)x3_gSceneModeNameBoost;
        *(unsigned short *)(modeName + 4) = *(const unsigned short *)(x3_gSceneModeNameBoost + 4);
        break;
    }
    x3_xglFontDebugPrintf(0, 0, x3_gSceneDebugFormatMode, modeName, x3_gTurnOrderLane.flagRequested);
    x3_xglFontDebugPrintf(0, 10, x3_gSceneDebugFormatCounters, x3_gTurnOrderLane.currentIndex,
                          x3_gTurnOrderLane.windowCursor, x3_gTurnOrderLane.queueHead, x3_gTurnOrderLane.headMark);
    for (rowIndex = 0; rowIndex < 12; rowIndex++) {
        x3_xglFontDebugPrintf(0, 0x28 + rowIndex * 10, x3_gSceneDebugFormatRow, rowIndex,
                              x3_gTurnOrderLane.table_3840[rowIndex], x3_gTurnOrderLane.groups[4 + rowIndex].queued);
    }
}

/* Scene plane pass: runs planeGroupSecondUpdate on the groups 4..15 (from debugValue on) and 0..3, then sets up one
   NjPlane per group 4..15 (offset, origin, tint, mode) and gives the rows 7..12 that are active their level. */
void x3_scenePlanePassSubmit(void) {
    NjPlaneBuffer planes[12];
    s32 rowIndex;

    for (rowIndex = x3_gTurnOrderLane.windowCursor; rowIndex < 12; rowIndex++) {
        x3_planeGroupSecondUpdate(&x3_gTurnOrderLane.groups[4 + rowIndex]);
    }
    for (rowIndex = 0; rowIndex < 4; rowIndex++) {
        x3_planeGroupSecondUpdate(&x3_gTurnOrderLane.groups[rowIndex]);
    }
    for (rowIndex = 0; rowIndex < 12; rowIndex++) {
        x3_njPlaneInit(&planes[rowIndex].plane);
        x3_njPlaneSetOffset(&planes[rowIndex].plane, x3_gTurnOrderLane.groups[4 + rowIndex].x,
                            x3_gTurnOrderLane.groups[4 + rowIndex].y);
        x3_njPlaneSetSize(&planes[rowIndex].plane, x3_gTurnOrderLane.groups[4 + rowIndex].originX,
                          x3_gTurnOrderLane.groups[4 + rowIndex].originY);
        x3_njPlaneSetTint(&planes[rowIndex].plane, 64.0f, 128.0f, 128.0f);
        x3_njPlaneSetMode(&planes[rowIndex].plane, 32);
        if (x3_gTurnOrderLane.groups[4 + rowIndex].enabled != 0) {
            if (x3_gTurnOrderLane.groups[4 + rowIndex].activityMode == 1 ||
                x3_gTurnOrderLane.groups[4 + rowIndex].activityMode == 3) {
                if ((unsigned)(x3_gTurnOrderLane.groups[4 + rowIndex].rowValue - 7) < 6) {
                    x3_njPlaneSetLevel(&planes[rowIndex].plane,
                                       (12 - x3_gTurnOrderLane.groups[4 + rowIndex].rowValue) * 25.6f);
                    x3_njPlaneSubmitGsRecords(&planes[rowIndex].plane);
                }
            }
        }
    }
}

float x3_xglSin(float angle);

/* Marker pass over the scene groups: runs planeGroupSecondUpdate on the groups 4..15 and 0..3, draws a marker plane for
   each group with a queued row and activityMode 1 or 6 (x/y offset, origin, tint, level sineWaveFastGet() + 16),
   then levelIndicatorDraw(128) and levelMarkersDraw with the sine of the wave counter. */
void x3_sceneMarkerPass(void) {
    NjPlaneBuffer plane;
    s32 i;

    for (i = 0; i < 12; i++) {
        x3_planeGroupSecondUpdate(&x3_gTurnOrderLane.groups[4 + i]);
    }
    for (i = 0; i < 4; i++) {
        x3_planeGroupSecondUpdate(&x3_gTurnOrderLane.groups[i]);
    }
    for (i = 0; i < 12; i++) {
        PlaneGroup *group = &x3_gTurnOrderLane.groups[4 + i];

        if (group->queued != 0) {
            if (group->activityMode == 1 || group->activityMode == 6) {
                x3_njPlaneInit(&plane.plane);
                x3_njPlaneSetSize(&plane.plane, group->originX - 2, group->originY - 8);
                x3_njPlaneSetOffset(&plane.plane, group->x + 1.0f, group->y + 4.0f);
                x3_njPlaneSetTint(&plane.plane, 128.0f, 128.0f, 128.0f);
                x3_njPlaneSetLevel(&plane.plane, x3_sineWaveFastGet() + 16);
                x3_njPlaneSetMode(&plane.plane, 32);
                x3_njPlaneSubmitGsRecords(&plane.plane);
            }
        }
    }
    for (i = 0; i < 4; i++) {
        PlaneGroup *group = &x3_gTurnOrderLane.groups[i];

        if (group->queued != 0) {
            if (group->activityMode == 1 || group->activityMode == 6) {
                x3_njPlaneInit(&plane.plane);
                x3_njPlaneSetSize(&plane.plane, group->originX - 2, group->originY - 8);
                x3_njPlaneSetOffset(&plane.plane, group->x + 1.0f, group->y + 4.0f);
                x3_njPlaneSetTint(&plane.plane, 128.0f, 128.0f, 128.0f);
                x3_njPlaneSetLevel(&plane.plane, x3_sineWaveFastGet() + 16);
                x3_njPlaneSetMode(&plane.plane, 32);
                x3_njPlaneSubmitGsRecords(&plane.plane);
            }
        }
    }
    x3_levelIndicatorDraw(128);
    x3_levelMarkersDraw((s32)(x3_xglSin(x3_gTurnOrderLane.windowCount * 0.19634955f) * 16.0f));
}

/* Plane pass: planeGroupSecondUpdate on the groups 4..15, then on the first 4 scene groups of gTurnOrderLane, then
   levelIndicatorDraw(0x80). */
void x3_scenePlanePassRecords(void) {
    s32 i;

    for (i = 0; i < 12; i++) {
        x3_planeGroupSecondUpdate(&x3_gTurnOrderLane.groups[4 + i]);
    }
    for (i = 0; i < 4; i++) {
        x3_planeGroupSecondUpdate(&x3_gTurnOrderLane.groups[i]);
    }
    x3_levelIndicatorDraw(0x80);
}

/* Sets the scene counter limit to 8 and clears the reset counter. */
void x3_sceneCounterLimitReset(void) {
    x3_gTurnOrderLane.laneMode = 8;
    x3_gTurnOrderLane.resetCounter = 0;
}

/* Fade pass: resetCounter counts up to 5, alpha = 128 - 32 * resetCounter (not below 0); every group 4..15 and 0..3
   whose activityMode is 1 gets that alpha and planeGroupSecondUpdate, then levelIndicatorDraw(alpha). */
void x3_sceneFadePass(void) {
    s32 alpha;
    s32 groupIndex;

    x3_gTurnOrderLane.resetCounter++;
    if (x3_gTurnOrderLane.resetCounter >= 6) {
        x3_gTurnOrderLane.resetCounter = 5;
    }
    alpha = 128 - x3_gTurnOrderLane.resetCounter * 32;
    if (alpha < 0) {
        alpha = 0;
    }
    for (groupIndex = 4; groupIndex < 16; groupIndex++) {
        if (x3_gTurnOrderLane.groups[groupIndex].activityMode == 1) {
            x3_planeGroupSetAlpha(&x3_gTurnOrderLane.groups[groupIndex], alpha);
            x3_planeGroupSecondUpdate(&x3_gTurnOrderLane.groups[groupIndex]);
        }
    }
    for (groupIndex = 0; groupIndex < 4; groupIndex++) {
        if (x3_gTurnOrderLane.groups[groupIndex].activityMode == 1) {
            x3_planeGroupSetAlpha(&x3_gTurnOrderLane.groups[groupIndex], alpha);
            x3_planeGroupSecondUpdate(&x3_gTurnOrderLane.groups[groupIndex]);
        }
    }
    x3_levelIndicatorDraw(alpha);
}

/* Advances the active window slot when group 2 is enabled: copies origin/highlight/mode into the tail group, resets
 * modeChangePending and updates windowCursor, headMark, queueHead and groups 2/3. */
void x3_sceneWindowAdvance(void);

/* Dispatches the group update of the current counterLimit: 1 runs scenePlanePassSubmit (modeChangePending moves it to
   2), 2 runs sceneMarkerPass, 4 runs scenePlanePassRecords (and sceneWindowAdvance when modeChangePending), 8 runs
   sceneFadePass. Clears flagDone. */
void x3_sceneDispatchGroupUpdate(void) {
    switch (x3_gTurnOrderLane.laneMode) {
    case 1:
        x3_scenePlanePassSubmit();
        if (x3_gTurnOrderLane.modeChangePending != 0) {
            x3_gTurnOrderLane.laneMode = 2;
            x3_gTurnOrderLane.modeChangePending = 0;
        }
        break;
    case 2: x3_sceneMarkerPass(); break;
    case 4:
        x3_scenePlanePassRecords();
        if (x3_gTurnOrderLane.modeChangePending != 0) {
            x3_sceneWindowAdvance();
        }
        break;
    case 8: x3_sceneFadePass(); break;
    }
    x3_gTurnOrderLane.flagDone = 0;
}

XglCamera *x3_xglStudioGetActiveCamera(void);
void x3_xenoActorTransformJointPoint(XenoActor *actor, s32 jointIndex, Vector4 *jointPosition);
void x3__CurMatrixSet(Matrix4 *matrix);
void x3__CurSetViewScaleTrans(Vector4 *scale, Vector4 *translation);
s32 x3__CurRotTransPersClipScreen(ScreenVector4 *screenOut, const Vector4 *point);
extern f32 x3_gJointPointY;

/* Joint point of an actor: transforms joint 1 into jointPoint. copyOnly == 0 also stores its y in gJointPointY and,
   when the projected y moved more than 30 from result->w, replaces result with the actor position and that y.
   copyOnly != 0 copies the joint point into result. */
void x3_xenoActorJointPointTransform(XenoActor *actor, Vector4 *result, s8 copyOnly) {
    AlignedVector4 jointPoint;
    ScreenVector4 screenPoint;
    XglCamera *camera;
    f32 jointY;
    f32 screenY;
    f32 screenDelta;

    if (copyOnly == 0) {
        x3_xenoActorTransformJointPoint(actor, 1, &jointPoint);
        jointPoint.x = actor->position.x;
        jointPoint.z = actor->position.z;
        jointY = jointPoint.y;
        x3_gJointPointY = jointY;
        camera = x3_xglStudioGetActiveCamera();
        x3__CurMatrixSet(&camera->volume[0].viewMatrix);
        x3__CurSetViewScaleTrans(&camera->screen.screenScale, &camera->screen.screenOffset);
        x3__CurRotTransPersClipScreen(&screenPoint, &jointPoint);
        screenY = screenPoint.y / 16 - 0x720;
        screenDelta = screenY - result->w;
        if (screenDelta < 0) {
            screenDelta = -screenDelta;
        }
        if (screenDelta > 30.0f) {
            result->x = actor->position.x;
            result->y = jointY;
            result->z = actor->position.z;
            result->w = screenY;
        }
    } else {
        x3_xenoActorTransformJointPoint(actor, 1, &jointPoint);
        *result = jointPoint;
    }
}

static f32 sReticleSpinA;
static f32 sReticleSpinB;
/* PORT: logic-frame snapshots of target reticle spin/position/fade and damage markers A/B so
 * draw runs re-project with the interpolated camera and animate smoothly at 120+ fps. */
typedef struct ReticleStepSnap {
    s32 valid;
    Vector4 prevViewVector;
    s32 prevFadeLevel;
    s32 curFadeLevel;
    uint64_t logic;
} ReticleStepSnap;

typedef struct MarkerAStepSnap {
    s32 valid;
    f32 prevCount[3];
    f32 curCount[3];
    f32 prevTimer[3];
    f32 curTimer[3];
} MarkerAStepSnap;

typedef struct MarkerBStepSnap {
    s32 valid;
    f32 prevCount[4];
    f32 curCount[4];
    f32 prevTimer[4];
    f32 curTimer[4];
} MarkerBStepSnap;

static f32 sReticleSpinAPrev;
static f32 sReticleSpinACur;
static f32 sReticleSpinBPrev;
static f32 sReticleSpinBCur;
static uint64_t sReticleSpinLogic = ~(uint64_t)0;
static ReticleStepSnap sReticleStep[8];
static MarkerAStepSnap sMarkerAStep[5];
static uint64_t sMarkerALogic = ~(uint64_t)0;
static MarkerBStepSnap sMarkerBStep[5];
static uint64_t sMarkerBLogic = ~(uint64_t)0;

static s32 hudMarkerRound(f32 value) {
    return value < 0.0f ? -(s32)(0.5f - value) : (s32)(value + 0.5f);
}

static void reticleApplyPose(ReticleRecord *effect, f32 screenX, f32 screenY, f32 spinA, f32 spinB, s32 fadeLevel);
void x3_reticleInit(ReticleRecord *reticle);

/* Initialises the eight reticles with reticleInit and clears the reticle spin angles
   sReticleSpinA and sReticleSpinB. */
void x3_reticlesInit(void) {
    s32 reticleIndex;

    for (reticleIndex = 0; reticleIndex < 8; reticleIndex++) {
        x3_reticleInit(&x3_gEffectPool[reticleIndex]);
    }

    sReticleSpinA = 0;
    sReticleSpinB = 0;
    sReticleSpinAPrev = 0.0f;
    sReticleSpinACur = 0.0f;
    sReticleSpinBPrev = 0.0f;
    sReticleSpinBCur = 0.0f;
    sReticleSpinLogic = ~(uint64_t)0;
    memset(sReticleStep, 0, sizeof(sReticleStep));
}

/* Clears the follow flag of the eight reticles. */
void x3_effectPoolClearTails(void) {
    s32 reticleIndex;

    for (reticleIndex = 0; reticleIndex < 8; reticleIndex++) {
        x3_gEffectPool[reticleIndex].refreshFlag = 0;
    }
}

void x3_reticleSetActor(ReticleRecord *reticle, struct XenoActor *actor);

/* Updates the 8 reticles of the pool: without an actor every record is released, otherwise the actor is given to the
 * records that do not follow one yet. */
void x3_reticleAssignActor(struct XenoActor *actor) {
    s32 reticleIndex;

    for (reticleIndex = 0; reticleIndex < 8; reticleIndex++) {
        if (actor == 0) {
            x3_reticleSetActor(&x3_gEffectPool[reticleIndex], 0);
        } else if (x3_gEffectPool[reticleIndex].refreshFlag == 0) {
            x3_reticleSetActor(&x3_gEffectPool[reticleIndex], actor);
        }
    }
}

void x3_reticleUpdate(ReticleRecord *obj);

/* Reticle tick: sReticleSpinB rises and sReticleSpinA falls by 3 degrees per call (wrapped to 0..2pi). Records that
   follow an actor run reticleUpdate, the others get their counter cleared. */
void x3_reticlesTick(void) {
    const f32 spinStep = 0.05235987902f;
    const f32 twoPi = 6.283185482f;
    s32 reticleIndex;

    if (x3_StepDrawRun) {
        return;
    }
    sReticleSpinBPrev = sReticleSpinB;
    sReticleSpinB = sReticleSpinB + spinStep;
    if (sReticleSpinB > twoPi) {
        sReticleSpinB = 0.0f;
        sReticleSpinBPrev = -spinStep;
    }
    sReticleSpinBCur = sReticleSpinB;
    sReticleSpinAPrev = sReticleSpinA;
    sReticleSpinA = sReticleSpinA - spinStep;
    if (sReticleSpinA < 0.0f) {
        sReticleSpinA = twoPi;
        sReticleSpinAPrev = twoPi + spinStep;
    }
    sReticleSpinACur = sReticleSpinA;
    sReticleSpinLogic = x3_xglStepLogicFrame();
    for (reticleIndex = 0; reticleIndex < 8; reticleIndex++) {
        if (x3_gEffectPool[reticleIndex].refreshFlag != 0 && x3_gEffectPool[reticleIndex].actor != 0) {
            x3_reticleUpdate(&x3_gEffectPool[reticleIndex]);
        } else {
            x3_gEffectPool[reticleIndex].counter = 0;
            sReticleStep[reticleIndex].valid = 0;
        }
    }
}

void x3_reticleDraw(ReticleRecord *reticle);

/* Plane pass over the reticles of gEffectPool, from the last record (index 7) down: a record that follows an actor and
   has its position projected and its view vector refreshed gets reticleDraw. */
void x3_effectPoolPlanePass(void) {
    const int stepping = zstep_active();
    const uint64_t picLogic = x3_xglStepPictureLogicFrame();
    const int interpSpin = stepping && x3_StepShown < 1.0f && sReticleSpinLogic == picLogic;
    const f32 r = x3_StepShown;
    const f32 spinA = interpSpin ? sReticleSpinAPrev + (sReticleSpinACur - sReticleSpinAPrev) * r : sReticleSpinA;
    const f32 spinB = interpSpin ? sReticleSpinBPrev + (sReticleSpinBCur - sReticleSpinBPrev) * r : sReticleSpinB;
    XglCamera *camera = stepping ? x3_xglStudioGetActiveCamera() : 0;
    int laidOutTarget = 0;
    s32 reticleIndex;

    for (reticleIndex = 7; reticleIndex >= 0; reticleIndex--) {
        ReticleRecord *reticle = &x3_gEffectPool[reticleIndex];

        if (reticle->refreshFlag != 0 && reticle->projected != 0 && reticle->changed != 0) {
            if (stepping && camera != 0) {
                const ReticleStepSnap *snap = &sReticleStep[reticleIndex];
                const int interpReticle = x3_StepShown < 1.0f && snap->valid && snap->logic == picLogic;
                Vector4 viewPos = reticle->viewVector;
                ScreenVector4 screenPoint;
                f32 screenX;
                f32 screenY;
                s32 fadeLevel;

                if (interpReticle) {
                    viewPos.x = snap->prevViewVector.x + (reticle->viewVector.x - snap->prevViewVector.x) * r;
                    viewPos.y = snap->prevViewVector.y + (reticle->viewVector.y - snap->prevViewVector.y) * r;
                    viewPos.z = snap->prevViewVector.z + (reticle->viewVector.z - snap->prevViewVector.z) * r;
                    fadeLevel = x3_StepShownBetween(snap->prevFadeLevel, snap->curFadeLevel, r);
                } else {
                    fadeLevel = reticle->counter * 8 - 0x78;
                    if (fadeLevel < 0) {
                        fadeLevel = 0;
                    }
                    if (fadeLevel >= 0x81) {
                        fadeLevel = 0x80;
                    }
                }
                x3__CurMatrixSet(&camera->volume[0].viewMatrix);
                x3__CurSetViewScaleTrans(&camera->screen.screenScale, &camera->screen.screenOffset);
                x3__CurRotTransPersClipScreen(&screenPoint, &viewPos);
                screenX = (f32)screenPoint.x / 16.0f - 1792.0f;
                screenY = (f32)screenPoint.y / 16.0f - 1824.0f;
                reticleApplyPose(reticle, screenX, screenY, spinA, spinB, fadeLevel);
                if (!laidOutTarget && reticle->actor != 0) {
                    x3_targetPanelLayout(screenX, screenY);
                    laidOutTarget = 1;
                }
            }
            x3_reticleDraw(reticle);
        }
    }
}

/* Clears the actor and the previous actor of the eight reticles. */
void x3_reticlesClearActors(void) {
    s32 reticleIndex;

    for (reticleIndex = 0; reticleIndex < 8; reticleIndex++) {
        x3_gEffectPool[reticleIndex].actor = 0;
        x3_gEffectPool[reticleIndex].prevActor = 0;
        sReticleStep[reticleIndex].valid = 0;
    }
}

/* Sets the colour set of the eight reticles (0 blue, 1 orange, 2 red). */
void x3_reticleSetColourSet(s32 colourSet) {
    s32 reticleIndex;

    for (reticleIndex = 0; reticleIndex < 8; reticleIndex++) {
        x3_gEffectPool[reticleIndex].colourSet = colourSet;
    }
}

/* The corner offsets of a reticle, as an x and a y for each of the 16 corners. */
static const f32 sReticleCorners[16][2] = {
    {-39.5f, -39.5f}, {-39.5f, 0.5f}, {0.5f, -39.5f},  {0.5f, 0.5f},    {-0.5f, -39.5f}, {-0.5f, 0.5f},
    {39.5f, -39.5f},  {39.5f, 0.5f},  {-39.5f, -0.5f}, {-39.5f, 39.5f}, {0.5f, -0.5f},   {0.5f, 39.5f},
    {-0.5f, -0.5f},   {-0.5f, 39.5f}, {39.5f, -0.5f},  {39.5f, 39.5f},
};

/* Initialises one reticle: init, size and mode of the ten plane cells (four corner glyphs, six scaled glyphs) and of
   the four line cells, the sixteen corner offsets, then clears the actors and the state words. */
void x3_reticleInit(ReticleRecord *reticle) {
    static const s32 cellModes[10] = {0, 4, 8, 12, 0, 4, 8, 12, 4, 8};
    s32 cellIndex;

    for (cellIndex = 0; cellIndex < 10; cellIndex++) {
        x3_njPlaneInit(&reticle->cells[cellIndex].plane);
        x3_njPlaneSetSize(&reticle->cells[cellIndex].plane, 40.0f, 40.0f);
        if (cellModes[cellIndex] != 0) {
            x3_njPlaneSetMode(&reticle->cells[cellIndex].plane, cellModes[cellIndex]);
        }
    }
    x3_njPlaneInit(&reticle->cells[10].plane);
    x3_njPlaneSetSize(&reticle->cells[10].plane, 68.0f, 2.0f);
    x3_njPlaneInit(&reticle->cells[11].plane);
    x3_njPlaneSetSize(&reticle->cells[11].plane, 2.0f, 68.0f);
    x3_njPlaneInit(&reticle->cells[12].plane);
    x3_njPlaneSetSize(&reticle->cells[12].plane, 12.0f, 2.0f);
    x3_njPlaneInit(&reticle->cells[13].plane);
    x3_njPlaneSetSize(&reticle->cells[13].plane, 2.0f, 14.0f);
    for (cellIndex = 0; cellIndex < 16; cellIndex++) {
        reticle->corners[cellIndex / 4].vectors[cellIndex % 4].x = sReticleCorners[cellIndex][0];
        reticle->corners[cellIndex / 4].vectors[cellIndex % 4].y = sReticleCorners[cellIndex][1];
    }
    reticle->unmodeled_20 = 0;
    reticle->actor = 0;
    reticle->prevActor = 0;
    reticle->refreshFlag = 0;
    reticle->projected = 0;
    reticle->changed = 0;
    reticle->colourSet = 0;
    reticle->counter = 0;
}

/* Head bookkeeping of one reticle for the actor: 0 clears its follow flag, an actor that another following record
   already heads sets changed; otherwise the record takes it, zeroes its view vector and counter when the actor
   changed, and sets the follow flag. */
void x3_reticleSetActor(ReticleRecord *reticle, struct XenoActor *actor) {
    s32 recordIndex;
    s32 alreadyHeaded;
    f32 zeroValue;

    alreadyHeaded = 0;
    if (actor == 0) {
        reticle->refreshFlag = 0;
        return;
    }
    reticle->changed = 0;
    for (recordIndex = 0; recordIndex < 8; recordIndex++) {
        if (x3_gEffectPool[recordIndex].refreshFlag != 0 && x3_gEffectPool[recordIndex].actor == actor) {
            alreadyHeaded = 1;
        }
    }
    if (alreadyHeaded != 0) {
        reticle->changed = 1;
        return;
    }
    reticle->actor = actor;
    if (actor != reticle->prevActor) {
        zeroValue = 0.0f;
        reticle->counter = 0;
        reticle->viewVector.w = zeroValue;
        reticle->viewVector.z = zeroValue;
        reticle->viewVector.y = zeroValue;
        reticle->viewVector.x = zeroValue;
    }
    reticle->refreshFlag = 1;
}

void x3_targetPanelLayout(f32 x, f32 y);
void x3_targetPanelReset(void);

/* Sets the tints of the cells of a reticle for a colour set: the eight corner glyphs, the two scaled glyphs that fade
   in with fadeLevel, and the two pairs of lines. */
static void x3_reticleSetTints(ReticleRecord *reticle, u32 glyphTint, u32 fadeColour, u32 outerLineTint,
                               u32 innerLineTint, s32 fadeLevel) {
    s32 cellIndex;

    for (cellIndex = 0; cellIndex < 8; cellIndex++) {
        x3_njPlaneSetTintWord(&reticle->cells[cellIndex].plane, glyphTint);
    }
    x3_njPlaneSetTintWord(&reticle->cells[8].plane, (((long long)fadeLevel << 24) | fadeColour));
    x3_njPlaneSetTintWord(&reticle->cells[9].plane, (((long long)fadeLevel << 24) | fadeColour));
    x3_njPlaneSetTintWord(&reticle->cells[10].plane, outerLineTint);
    x3_njPlaneSetTintWord(&reticle->cells[11].plane, outerLineTint);
    x3_njPlaneSetTintWord(&reticle->cells[12].plane, innerLineTint);
    x3_njPlaneSetTintWord(&reticle->cells[13].plane, innerLineTint);
}

/* Applies screen position, spin angles and fade tint to a reticle's 14 cells without advancing state. */
static void reticleApplyPose(ReticleRecord *effect, f32 screenX, f32 screenY, f32 spinA, f32 spinB, s32 fadeLevel) {
    s32 blockIndex;
    s32 rowIndex;

    for (blockIndex = 0; blockIndex < 4; blockIndex++) {
        for (rowIndex = 0; rowIndex < 4; rowIndex++) {
            effect->spinB[blockIndex].vectors[rowIndex].x = effect->spinA[blockIndex].vectors[rowIndex].x =
                effect->corners[blockIndex].vectors[rowIndex].x;
            effect->spinB[blockIndex].vectors[rowIndex].y = effect->spinA[blockIndex].vectors[rowIndex].y =
                effect->corners[blockIndex].vectors[rowIndex].y;
        }
    }

    x3_xglMatrixUnit(effect->spinMatrixA);
    x3_xglMatrixRotZ(effect->spinMatrixA, effect->spinMatrixA, spinA);
    x3_xglMatrixUnit(effect->spinMatrixB);
    x3_xglMatrixRotZ(effect->spinMatrixB, effect->spinMatrixB, spinB);

    for (blockIndex = 0; blockIndex < 4; blockIndex++) {
        for (rowIndex = 0; rowIndex < 4; rowIndex++) {
            x3_xglVectorMulMat(&effect->spinA[blockIndex].vectors[rowIndex], effect->spinMatrixA,
                               &effect->spinA[blockIndex].vectors[rowIndex]);
        }
        for (rowIndex = 0; rowIndex < 4; rowIndex++) {
            effect->spinA[blockIndex].vectors[rowIndex].x = effect->spinA[blockIndex].vectors[rowIndex].x + screenX;
            effect->spinA[blockIndex].vectors[rowIndex].y = effect->spinA[blockIndex].vectors[rowIndex].y + screenY;
        }
        for (rowIndex = 0; rowIndex < 4; rowIndex++) {
            x3_xglVectorMulMat(&effect->spinB[blockIndex].vectors[rowIndex], effect->spinMatrixB,
                               &effect->spinB[blockIndex].vectors[rowIndex]);
        }
        for (rowIndex = 0; rowIndex < 4; rowIndex++) {
            effect->spinB[blockIndex].vectors[rowIndex].x = effect->spinB[blockIndex].vectors[rowIndex].x + screenX;
            effect->spinB[blockIndex].vectors[rowIndex].y = effect->spinB[blockIndex].vectors[rowIndex].y + screenY;
        }
    }

    x3_njPlaneSetMatrix(&effect->cells[4].plane, &effect->spinA[0].matrix);
    x3_njPlaneSetMatrix(&effect->cells[5].plane, &effect->spinA[1].matrix);
    x3_njPlaneSetMatrix(&effect->cells[6].plane, &effect->spinA[2].matrix);
    x3_njPlaneSetMatrix(&effect->cells[7].plane, &effect->spinA[3].matrix);
    x3_njPlaneSetMatrix(&effect->cells[8].plane, &effect->spinB[1].matrix);
    x3_njPlaneSetMatrix(&effect->cells[9].plane, &effect->spinB[2].matrix);

    x3_njPlaneSetOffset(&effect->cells[10].plane, screenX - 34.0f, screenY - 1.0f);
    x3_njPlaneSetOffset(&effect->cells[11].plane, screenX - 1.0f, screenY - 34.0f);
    x3_njPlaneSetOffset(&effect->cells[12].plane, screenX - 6.0f, screenY - 1.0f);
    x3_njPlaneSetOffset(&effect->cells[13].plane, screenX - 1.0f, screenY - 7.0f);
    for (blockIndex = 0; blockIndex < 4; blockIndex++) {
        x3_njPlaneSetOffset(&effect->cells[blockIndex].plane, screenX + effect->corners[blockIndex].vectors[0].x,
                            screenY + effect->corners[blockIndex].vectors[0].y);
    }

    switch (effect->colourSet) {
    case 1: x3_reticleSetTints(effect, 0x731FA3BF, 0x1FA3BF, 0x1A5FE3FF, 0x335FE3FF, fadeLevel); break;
    case 2: x3_reticleSetTints(effect, 0x73BF401F, 0xBF401F, 0x1AFF805F, 0x33FF805F, fadeLevel); break;
    case 0:
    default: x3_reticleSetTints(effect, 0x73A3BF1F, 0xA3BF1F, 0x1AE3FF5F, 0x33E3FF5F, fadeLevel); break;
    }
}

/* Per-tick update of one reticle: advances its counter (capped at 0x1E) and the fade clamp, re-reads the joint point of
   the actor when the follow flag is set, spins two 4x4 matrices by the pool angles sReticleSpinA / sReticleSpinB,
   moves the corner vectors and the plane cell offsets to the projected screen point, then sets the cell tints for
   colour set 0..2 and calls targetPanelLayout when the record changed. */
void x3_reticleUpdate(ReticleRecord *effect) {
    ScreenVector4 screenPoint;
    struct XglCamera *camera;
    s32 fadeLevel;
    s32 prevFadeLevel;
    Vector4 prevViewVector;
    int sameActor;
    f32 screenX;
    f32 screenY;
    s32 poolIndex;

    poolIndex = (s32)(effect - x3_gEffectPool);
    prevFadeLevel = effect->counter * 8 - 0x78;
    if (prevFadeLevel < 0) {
        prevFadeLevel = 0;
    }
    if (prevFadeLevel >= 0x81) {
        prevFadeLevel = 0x80;
    }
    prevViewVector = effect->viewVector;
    /* Only interpolate from the previous logic frame's viewVector when that frame actually populated
     * it (changed != 0 -> sReticleStep[poolIndex].valid != 0). On a target switch, reticleSetActor
     * zeroes viewVector to world origin (0,0,0) and the first update leaves changed == 0 while
     * advancing prevActor, so the next update must snap to the new target instead of lerping from
     * world origin. */
    sameActor = effect->actor != 0 && effect->actor == effect->prevActor && effect->projected != 0 &&
                poolIndex >= 0 && poolIndex < 8 && sReticleStep[poolIndex].valid != 0;

    effect->counter = effect->counter + 1;
    if (effect->counter >= 0x1F) {
        effect->counter = 0x1E;
    }
    fadeLevel = effect->counter * 8 - 0x78;
    if (fadeLevel < 0) {
        fadeLevel = 0;
    }
    if (fadeLevel >= 0x81) {
        fadeLevel = 0x80;
    }
    if (effect->prevActor != effect->actor) {
        x3_targetPanelReset();
    }
    effect->changed = 0;
    if (effect->refreshFlag != 0) {
        if ((effect->actor != 0 && effect->actor == effect->prevActor) || effect->prevActor == 0) {
            if (x3_gTargetPanel[0].pairAFirst == 0) {
                x3_xenoActorJointPointTransform(effect->actor, &effect->viewVector, 1);
            } else {
                x3_xenoActorJointPointTransform(effect->actor, &effect->viewVector, 0);
            }
            effect->changed = 1;
        }
    }
    if (poolIndex >= 0 && poolIndex < 8) {
        if (effect->changed != 0) {
            sReticleStep[poolIndex].prevViewVector = sameActor ? prevViewVector : effect->viewVector;
            sReticleStep[poolIndex].prevFadeLevel = sameActor ? prevFadeLevel : fadeLevel;
            sReticleStep[poolIndex].curFadeLevel = fadeLevel;
            sReticleStep[poolIndex].valid = 1;
            sReticleStep[poolIndex].logic = x3_xglStepLogicFrame();
        } else {
            sReticleStep[poolIndex].valid = 0;
        }
    }
    camera = x3_xglStudioGetActiveCamera();
    x3__CurMatrixSet(&camera->volume[0].viewMatrix);
    x3__CurSetViewScaleTrans(&camera->screen.screenScale, &camera->screen.screenOffset);
    x3__CurRotTransPersClipScreen(&screenPoint, &effect->viewVector);

    screenX = (f32)(screenPoint.x / 16 - 0x700);
    screenY = (f32)(screenPoint.y / 16 - 0x720);
    reticleApplyPose(effect, screenX, screenY, sReticleSpinA, sReticleSpinB, fadeLevel);

    effect->projected = 1;
    effect->prevActor = effect->actor;
    if (effect->refreshFlag != 0) {
        if (effect->actor != 0 && effect->changed != 0) {
            x3_targetPanelLayout(screenX, screenY);
        }
    }
}

void x3_njPlaneDrawFontCellQuad(NjPlane *plane, s32 rowIndex, s32 cellGroupIndex);

/* Draws the 14 cells of a reticle: four glyphs (0x25), six font cell quads (0x26, 0x27) and four GS record
   submissions. */
void x3_reticleDraw(ReticleRecord *reticle) {
    s32 cellIndex;

    for (cellIndex = 0; cellIndex < 4; cellIndex++) {
        x3_njPlaneDrawGlyph(&reticle->cells[cellIndex].plane, 0x25, 0);
    }
    for (cellIndex = 4; cellIndex < 8; cellIndex++) {
        x3_njPlaneDrawFontCellQuad(&reticle->cells[cellIndex].plane, 0x26, 0);
    }
    x3_njPlaneDrawFontCellQuad(&reticle->cells[8].plane, 0x27, 0);
    x3_njPlaneDrawFontCellQuad(&reticle->cells[9].plane, 0x27, 0);
    for (cellIndex = 10; cellIndex < 14; cellIndex++) {
        x3_njPlaneSubmitGsRecords(&reticle->cells[cellIndex].plane);
    }
}

/* Registers an actor in the 5-slot damage marker table A gDamageMarkerTableA (AuxSlot): nothing when the actor is
   already there; otherwise the first inactive slot takes it when channelMask is non-zero: flags = channelMask, the
   joint point, and a 128 timer with count 0 for each channel bit (4 -> channel 0, 2 -> channel 1, 1 -> channel 2). */
void x3_damageMarkerARegisterActor(XenoActor *actor, s32 channelMask) {
    s32 slot;

    for (slot = 0; slot < 5; slot++) {
        if (x3_gDamageMarkerTableA[slot].actor == actor) {
            break;
        }
    }
    if (slot != 5) {
        return;
    }
    for (slot = 0; slot < 5; slot++) {
        if (x3_gDamageMarkerTableA[slot].active == 0 && channelMask > 0) {
            x3_gDamageMarkerTableA[slot].flags = channelMask;
            x3_gDamageMarkerTableA[slot].actor = actor;
            x3_xenoActorJointPointTransform(actor, &x3_gDamageMarkerTableA[slot].position, 0);
            if (x3_gDamageMarkerTableA[slot].flags & 4) {
                x3_gDamageMarkerTableA[slot].timer[0] = 128.0f;
                x3_gDamageMarkerTableA[slot].count[0] = 0;
            }
            if (x3_gDamageMarkerTableA[slot].flags & 2) {
                x3_gDamageMarkerTableA[slot].timer[1] = 128.0f;
                x3_gDamageMarkerTableA[slot].count[1] = 0;
            }
            if (x3_gDamageMarkerTableA[slot].flags & 1) {
                x3_gDamageMarkerTableA[slot].timer[2] = 128.0f;
                x3_gDamageMarkerTableA[slot].count[2] = 0;
            }
            x3_gDamageMarkerTableA[slot].active = 1;
            memset(&sMarkerAStep[slot], 0, sizeof(sMarkerAStep[slot]));
            break;
        }
    }
}

/* Clears the 0x140-byte damage marker table A (gDamageMarkerTableA). */
void x3_damageMarkerAClear(void) {
    memset(x3_gDamageMarkerTableA, 0, 0x140);
    memset(sMarkerAStep, 0, sizeof(sMarkerAStep));
    sMarkerALogic = ~(uint64_t)0;
}

/* Damage marker table A tick: an active slot whose channels all have timer 0 (lowestLiveChannel == 3) is cleared;
   otherwise the channels with a timer fade by 8 (count saturates at 0x7F) and the slot takes the projected screen point
   of its position. An inactive slot is cleared (memset 0x40). */
void x3_damageMarkerATick(void) {
    struct XglCamera *camera;
    ScreenVector4 screenPoint;
    ScreenPoint screenPixel;
    AuxSlot *damageMarkersA;
    f32 *screenWords;
    s32 lowestLiveChannel;
    s32 slotIndex;
    s32 channelIndex;

    if (x3_StepDrawRun) {
        return;
    }
    damageMarkersA = x3_gDamageMarkerTableA;
    for (slotIndex = 0; slotIndex < 5; slotIndex++) {
        if (damageMarkersA[slotIndex].active != 0) {
            lowestLiveChannel = 3;
            for (channelIndex = 2; channelIndex >= 0; channelIndex--) {
                if (x3_gDamageMarkerTableA[slotIndex].timer[channelIndex] > 0.0f) {
                    lowestLiveChannel = channelIndex;
                }
            }
            if (lowestLiveChannel == 3) {
                memset(&x3_gDamageMarkerTableA[slotIndex], 0, 0x40);
                memset(&sMarkerAStep[slotIndex], 0, sizeof(sMarkerAStep[slotIndex]));
            } else {
                for (channelIndex = 0; channelIndex < 3; channelIndex++) {
                    sMarkerAStep[slotIndex].prevCount[channelIndex] =
                        (f32)x3_gDamageMarkerTableA[slotIndex].count[channelIndex];
                    sMarkerAStep[slotIndex].prevTimer[channelIndex] =
                        x3_gDamageMarkerTableA[slotIndex].timer[channelIndex];
                }
                for (channelIndex = 2; channelIndex >= 0; channelIndex--) {
                    if (x3_gDamageMarkerTableA[slotIndex].timer[channelIndex] != 0.0f) {
                        if (x3_gDamageMarkerTableA[slotIndex].count[channelIndex] >= 4) {
                            x3_gDamageMarkerTableA[slotIndex].timer[channelIndex] =
                                x3_gDamageMarkerTableA[slotIndex].timer[channelIndex] - 8.0f;
                        }
                        x3_gDamageMarkerTableA[slotIndex].count[channelIndex]++;
                        if (x3_gDamageMarkerTableA[slotIndex].count[channelIndex] >= 0x7F) {
                            x3_gDamageMarkerTableA[slotIndex].count[channelIndex] = 0x7F;
                        }
                        if (x3_gDamageMarkerTableA[slotIndex].timer[channelIndex] < 0.0f) {
                            x3_gDamageMarkerTableA[slotIndex].timer[channelIndex] = 0.0f;
                        }
                        if (x3_gDamageMarkerTableA[slotIndex].count[channelIndex] < 8) {
                            break;
                        }
                    }
                }
                for (channelIndex = 0; channelIndex < 3; channelIndex++) {
                    sMarkerAStep[slotIndex].curCount[channelIndex] =
                        (f32)x3_gDamageMarkerTableA[slotIndex].count[channelIndex];
                    sMarkerAStep[slotIndex].curTimer[channelIndex] =
                        x3_gDamageMarkerTableA[slotIndex].timer[channelIndex];
                }
                sMarkerAStep[slotIndex].valid = 1;
                sMarkerALogic = x3_xglStepLogicFrame();
                camera = ((struct XglCamera * (*)(void)) x3_xglStudioGetActiveCamera)();
                x3__CurMatrixSet(&camera->volume[0].viewMatrix);
                x3__CurSetViewScaleTrans(&camera->screen.screenScale, &camera->screen.screenOffset);
                if (x3__CurRotTransPersClipScreen(&screenPoint, &x3_gDamageMarkerTableA[slotIndex].position) != 0) {
                    return;
                }
                screenWords = &damageMarkersA[slotIndex].screenY;
                screenPixel.x = screenPoint.x / 16 - 0x700;
                screenPixel.y = screenPoint.y / 16 - 0x720;
                screenWords[-1] = (f32)screenPixel.x;
                screenWords[0] = (f32)(screenPixel.y - 16) - 1.0f;
            }
        } else {
            memset(&x3_gDamageMarkerTableA[slotIndex], 0, 0x40);
            memset(&sMarkerAStep[slotIndex], 0, sizeof(sMarkerAStep[slotIndex]));
        }
    }
    sMarkerALogic = x3_xglStepLogicFrame();
}

/* Damage marker texts of table A: for each active slot, one hudLabelDraw call per channel bit whose count is non-zero
   (4 -> channel 0, kind 6; 2 -> channel 1, kind 4; 1 -> channel 2, kind 3), at (markerX, markerY - count * 2 - 16),
   priority 18, value = the channel timer. */
void x3_damageMarkerATexts(void) {
    const int stepping = zstep_active();
    const uint64_t picLogic = x3_xglStepPictureLogicFrame();
    const int interp = stepping && x3_StepShown < 1.0f && sMarkerALogic == picLogic;
    const f32 r = x3_StepShown;
    XglCamera *camera = stepping ? x3_xglStudioGetActiveCamera() : 0;
    HudLabel text = {0};
    s32 slotIndex;
    f32 markerX;
    f32 markerY;

    for (slotIndex = 0; slotIndex < 5; slotIndex++) {
        if (x3_gDamageMarkerTableA[slotIndex].active != 0) {
            const MarkerAStepSnap *snap = &sMarkerAStep[slotIndex];
            f32 countVal[3];
            f32 timerVal[3];
            s32 ch;

            markerX = x3_gDamageMarkerTableA[slotIndex].screenX;
            markerY = x3_gDamageMarkerTableA[slotIndex].screenY;
            if (stepping && camera != 0) {
                ScreenVector4 screenPoint;

                x3__CurMatrixSet(&camera->volume[0].viewMatrix);
                x3__CurSetViewScaleTrans(&camera->screen.screenScale, &camera->screen.screenOffset);
                if (x3__CurRotTransPersClipScreen(&screenPoint, &x3_gDamageMarkerTableA[slotIndex].position) == 0) {
                    markerX = (f32)screenPoint.x / 16.0f - 1792.0f;
                    markerY = (f32)screenPoint.y / 16.0f - 1824.0f - 17.0f;
                }
            }
            for (ch = 0; ch < 3; ch++) {
                if (interp && snap->valid) {
                    countVal[ch] = snap->prevCount[ch] + (snap->curCount[ch] - snap->prevCount[ch]) * r;
                    timerVal[ch] = snap->prevTimer[ch] + (snap->curTimer[ch] - snap->prevTimer[ch]) * r;
                } else {
                    countVal[ch] = (f32)x3_gDamageMarkerTableA[slotIndex].count[ch];
                    timerVal[ch] = x3_gDamageMarkerTableA[slotIndex].timer[ch];
                }
            }
            if ((x3_gDamageMarkerTableA[slotIndex].flags & 4) && x3_gDamageMarkerTableA[slotIndex].count[0] != 0) {
                text.draw.x = hudMarkerRound(markerX);
                text.draw.y = hudMarkerRound(markerY - countVal[0] * 2.0f - 16.0f);
                text.draw.planeMode = 0;
                text.draw.fontSize = 18;
                text.draw.level = timerVal[0];
                text.kind = 6;
                x3_hudLabelDraw(&text);
            }
            if ((x3_gDamageMarkerTableA[slotIndex].flags & 2) && x3_gDamageMarkerTableA[slotIndex].count[1] != 0) {
                text.draw.x = hudMarkerRound(markerX);
                text.draw.y = hudMarkerRound(markerY - countVal[1] * 2.0f - 16.0f);
                text.draw.planeMode = 0;
                text.draw.fontSize = 18;
                text.draw.level = timerVal[1];
                text.kind = 4;
                x3_hudLabelDraw(&text);
            }
            if ((x3_gDamageMarkerTableA[slotIndex].flags & 1) && x3_gDamageMarkerTableA[slotIndex].count[2] != 0) {
                text.draw.x = hudMarkerRound(markerX);
                text.draw.y = hudMarkerRound(markerY - countVal[2] * 2.0f - 16.0f);
                text.draw.planeMode = 0;
                text.draw.fontSize = 18;
                text.draw.level = timerVal[2];
                text.kind = 3;
                x3_hudLabelDraw(&text);
            }
        }
    }
}

/* Registers an actor in damage marker table B (gDamageMarkerSetB) (MarkerSlot) unless it is there: the first free
   slot takes it, flags = channelMask and the joint point (XenoActorMulVector). Bit 2 sets last.timer3 = 128 and clears
   flags, bit 4 / 8 / 0x10 restart channel 2 / 1 / 0 (timer 128, count 0). Then last.active = 1. */
void x3_damageMarkerBRegisterActor(XenoActor *actor, s32 channelMask) {
    s32 slotIndex;

    for (slotIndex = 0; slotIndex < 5; slotIndex++) {
        if (x3_gDamageMarkerSetB[slotIndex].actor == actor) {
            break;
        }
    }
    if (slotIndex == 5) {
        for (slotIndex = 0; slotIndex < 5; slotIndex++) {
            if (x3_gDamageMarkerSetB[slotIndex].last.active == 0) {
                x3_gDamageMarkerSetB[slotIndex].flags = channelMask;
                x3_gDamageMarkerSetB[slotIndex].actor = actor;
                x3_XenoActorMulVector(actor, 2, &x3_gDamageMarkerSetB[slotIndex].position, 1);
                if (x3_gDamageMarkerSetB[slotIndex].flags & 2) {
                    x3_gDamageMarkerSetB[slotIndex].last.timer3 = 128.0f;
                    x3_gDamageMarkerSetB[slotIndex].flags = 0;
                }
                if (x3_gDamageMarkerSetB[slotIndex].flags & 4) {
                    x3_gDamageMarkerSetB[slotIndex].timer[2] = 128.0f;
                    x3_gDamageMarkerSetB[slotIndex].count[2] = 0;
                }
                if (x3_gDamageMarkerSetB[slotIndex].flags & 8) {
                    x3_gDamageMarkerSetB[slotIndex].timer[1] = 128.0f;
                    x3_gDamageMarkerSetB[slotIndex].count[1] = 0;
                }
                if (x3_gDamageMarkerSetB[slotIndex].flags & 0x10) {
                    x3_gDamageMarkerSetB[slotIndex].timer[0] = 128.0f;
                    x3_gDamageMarkerSetB[slotIndex].count[0] = 0;
                }
                x3_gDamageMarkerSetB[slotIndex].last.active = 1;
                memset(&sMarkerBStep[slotIndex], 0, sizeof(sMarkerBStep[slotIndex]));
                break;
            }
        }
    }
}

/* Clears the 0x140-byte damage marker table B (gDamageMarkerSetB). */
void x3_damageMarkerBClear(void) {
    memset(x3_gDamageMarkerSetB, 0, 0x140);
    memset(sMarkerBStep, 0, sizeof(sMarkerBStep));
    sMarkerBLogic = ~(uint64_t)0;
}

typedef struct MarkerPoint {
    s32 x;
    s32 y;
} MarkerPoint;

/* Damage marker table B tick over gDamageMarkerSetB: an active slot with no live timer clears itself and ends the pass,
   otherwise its timers fade like damageMarkerATick and it takes the projected point (screenX, screenY - 1). An inactive
   slot is cleared. Channels 0 to 2 use timer and count of the slot, channel 3 the word at +0x34 and the flags. */
void x3_damageMarkerBTick(void) {
    ScreenVector4 screenPoint;
    MarkerPoint screenPixel;
    XglCamera *camera;
    s32 slotIndex;
    s32 channelIndex;
    s32 firstLiveChannel;

    if (x3_StepDrawRun) {
        return;
    }
    for (slotIndex = 0; slotIndex < 5; slotIndex++) {
        MarkerSlot *slot = &x3_gDamageMarkerSetB[slotIndex];
        f32 *timers[4] = {&slot->timer[0], &slot->timer[1], &slot->timer[2], &slot->last.timer3};
        s8 *counts[4] = {&slot->count[0], &slot->count[1], &slot->count[2], &slot->flags};

        if (slot->last.active != 0) {
            firstLiveChannel = 4;
            for (channelIndex = 3; channelIndex >= 0; channelIndex--) {
                if (*timers[channelIndex] > 0.0f) {
                    firstLiveChannel = channelIndex;
                }
            }
            if (firstLiveChannel == 4) {
                memset(slot, 0, 0x40);
                memset(&sMarkerBStep[slotIndex], 0, sizeof(sMarkerBStep[slotIndex]));
                sMarkerBLogic = x3_xglStepLogicFrame();
                return;
            }
            for (channelIndex = 0; channelIndex < 4; channelIndex++) {
                sMarkerBStep[slotIndex].prevCount[channelIndex] = (f32)*counts[channelIndex];
                sMarkerBStep[slotIndex].prevTimer[channelIndex] = *timers[channelIndex];
            }
            for (channelIndex = 3; channelIndex >= 0; channelIndex--) {
                f32 *timer = timers[channelIndex];
                s8 *count = counts[channelIndex];

                if (*timer == 0.0f) {
                    continue;
                }
                if (*count >= 4) {
                    *timer -= 8.0f;
                }
                *count += 1;
                if (*count >= 127) {
                    *count = 127;
                }
                if (*timer < 0.0f) {
                    *timer = 0.0f;
                }
                if (*count < 8) {
                    break;
                }
            }
            for (channelIndex = 0; channelIndex < 4; channelIndex++) {
                sMarkerBStep[slotIndex].curCount[channelIndex] = (f32)*counts[channelIndex];
                sMarkerBStep[slotIndex].curTimer[channelIndex] = *timers[channelIndex];
            }
            sMarkerBStep[slotIndex].valid = 1;
            sMarkerBLogic = x3_xglStepLogicFrame();
            camera = x3_xglStudioGetActiveCamera();
            x3__CurMatrixSet(&camera->volume[0].viewMatrix);
            x3__CurSetViewScaleTrans(&camera->screen.screenScale, &camera->screen.screenOffset);
            if (x3__CurRotTransPersClipScreen(&screenPoint, &slot->position) != 0) {
                return;
            }
            screenPixel.x = screenPoint.x / 16 - 1792;
            screenPixel.y = screenPoint.y / 16 - 1824;
            slot->screenX = screenPixel.x;
            slot->screenY = screenPixel.y - 1.0f;
        } else {
            memset(slot, 0, 0x40);
            memset(&sMarkerBStep[slotIndex], 0, sizeof(sMarkerBStep[slotIndex]));
        }
    }
    sMarkerBLogic = x3_xglStepLogicFrame();
}

/* Damage marker texts of table B (gDamageMarkerSetB): for each active slot, one hudLabelDraw call per channel bit, at
   (markerX, markerY - n * 2 - 16) with priority 18: bit 2 uses last.timer3 and kind 12 (n = flags), bit 4 channel 2
   (kind 13), bit 8 channel 1 (kind 14), bit 0x10 channel 0 (kind 15). */
void x3_damageMarkerBTexts(void) {
    const int stepping = zstep_active();
    const uint64_t picLogic = x3_xglStepPictureLogicFrame();
    const int interp = stepping && x3_StepShown < 1.0f && sMarkerBLogic == picLogic;
    const f32 r = x3_StepShown;
    XglCamera *camera = stepping ? x3_xglStudioGetActiveCamera() : 0;
    HudLabel text = {0};
    MarkerSlot *slot;
    s32 slotIndex;
    f32 markerX;
    f32 markerY;

    for (slotIndex = 0; slotIndex < 5; slotIndex++) {
        if (x3_gDamageMarkerSetB[slotIndex].last.active != 0) {
            const MarkerBStepSnap *snap = &sMarkerBStep[slotIndex];
            f32 countVal[4];
            f32 timerVal[4];
            s32 ch;

            slot = &x3_gDamageMarkerSetB[slotIndex];
            markerX = slot->screenX;
            markerY = slot->screenY;
            if (stepping && camera != 0) {
                ScreenVector4 screenPoint;

                x3__CurMatrixSet(&camera->volume[0].viewMatrix);
                x3__CurSetViewScaleTrans(&camera->screen.screenScale, &camera->screen.screenOffset);
                if (x3__CurRotTransPersClipScreen(&screenPoint, &slot->position) == 0) {
                    markerX = (f32)screenPoint.x / 16.0f - 1792.0f;
                    markerY = (f32)screenPoint.y / 16.0f - 1824.0f - 1.0f;
                }
            }
            if (interp && snap->valid) {
                for (ch = 0; ch < 4; ch++) {
                    countVal[ch] = snap->prevCount[ch] + (snap->curCount[ch] - snap->prevCount[ch]) * r;
                    timerVal[ch] = snap->prevTimer[ch] + (snap->curTimer[ch] - snap->prevTimer[ch]) * r;
                }
            } else {
                countVal[0] = (f32)slot->count[0];
                countVal[1] = (f32)slot->count[1];
                countVal[2] = (f32)slot->count[2];
                countVal[3] = (f32)slot->flags;
                timerVal[0] = slot->timer[0];
                timerVal[1] = slot->timer[1];
                timerVal[2] = slot->timer[2];
                timerVal[3] = slot->last.timer3;
            }
            if ((slot->flags & 2) && slot->flags != 0) {
                text.draw.x = hudMarkerRound(markerX);
                text.draw.y = hudMarkerRound(markerY - countVal[3] * 2.0f - 16.0f);
                text.draw.planeMode = 0;
                text.draw.fontSize = 18;
                text.draw.level = timerVal[3];
                text.kind = 12;
                x3_hudLabelDraw(&text);
            }
            if ((slot->flags & 4) && slot->count[2] != 0) {
                text.draw.x = hudMarkerRound(markerX);
                text.draw.y = hudMarkerRound(markerY - countVal[2] * 2.0f - 16.0f);
                text.draw.planeMode = 0;
                text.draw.fontSize = 18;
                text.draw.level = timerVal[2];
                text.kind = 13;
                x3_hudLabelDraw(&text);
            }
            if ((slot->flags & 8) && slot->count[1] != 0) {
                text.draw.x = hudMarkerRound(markerX);
                text.draw.y = hudMarkerRound(markerY - countVal[1] * 2.0f - 16.0f);
                text.draw.planeMode = 0;
                text.draw.fontSize = 18;
                text.draw.level = timerVal[1];
                text.kind = 14;
                x3_hudLabelDraw(&text);
            }
            if ((slot->flags & 0x10) && slot->count[0] != 0) {
                text.draw.x = hudMarkerRound(markerX);
                text.draw.y = hudMarkerRound(markerY - countVal[0] * 2.0f - 16.0f);
                text.draw.planeMode = 0;
                text.draw.fontSize = 18;
                text.draw.level = timerVal[0];
                text.kind = 15;
                x3_hudLabelDraw(&text);
            }
        }
    }
}

typedef struct ScreenProbe {
    u8 unk_00[0x20];
    Vector4 position;
} ScreenProbe;

/* Projects probe->position through the active camera: returns 1 when the point is not clipped and lies in the 512x448
 * window, 0 otherwise. */
s32 x3_screenProbeIsOnScreen(ScreenProbe *probe) {
    XglCamera *camera;
    ScreenVector4 screen;
    ScreenPoint pt;
    s32 isOnScreen;

    camera = x3_xglStudioGetActiveCamera();
    x3__CurMatrixSet(&camera->volume[0].viewMatrix);
    x3__CurSetViewScaleTrans(&camera->screen.screenScale, &camera->screen.screenOffset);
    if (x3__CurRotTransPersClipScreen(&screen, &probe->position) != 0) {
        return 0;
    }
    pt.x = screen.x / 16 - 0x700;
    pt.y = screen.y / 16 - 0x720;
    isOnScreen = pt.x <= 512;
    if (pt.x < 0) {
        isOnScreen = 0;
    }
    if (pt.y < 0) {
        isOnScreen = 0;
    } else if (pt.y > 448) {
        isOnScreen = 0;
    }
    return isOnScreen;
}

f32 x3_gJointPointY = 0;

s32 x3_gSceneStatePrevWord = 0;

s32 x3_gSelectedPanelIndex[1] = {4};

const char x3_gSceneModeNamePhase[8] = "PHASE";

const char x3_gSceneModeNameNormal[8] = "NORMAL";

const char x3_gSceneModeNameBoost[8] = "BOOST";

const char x3_gSceneDebugFormatMode[16] = "\x0d"
                                          "\x00"
                                          "%s,%02d";

const char x3_gSceneDebugFormatCounters[40] = "\x0d"
                                              "\x00"
                                              "c:%02d,v:%02d, o:%02d, o2:%02d";

const char x3_gSceneDebugFormatRow[24] = "\x0d"
                                         "\x00"
                                         "X:[%02d]:%d,%d";

CommandListAState x3_gCommandListA;

/* .bss/.sbss, autobss: the uninitialized data of this file, in address order. */
static s32 gSelectedPanelChanged;

/* The slot the menu has chosen (3: none), for the achievements (port/x3_achievements.c). */
int x3_achSelectedSlot(void) {
    return gSelectedSlot[0];
}
