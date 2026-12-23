#include "common.h"
#include "main/databaseContext.h"
#include "main/find_native_method.h"
#include "main/fontQueue.h"
#include "main/fontSprite.h"
#include "main/helpLine.h"
#include "main/itemNameLookup.h"
#include "main/keyGuide.h"
#include "main/memPool.h"
#include "main/menuPad.h"
#include "main/menuStatusWindows.h"
#include "main/njPlane.h"
#include "main/njString.h"
#include "main/noticeBox.h"
#include "main/padStatus.h"
#include "main/sb_vm.h"
#include "main/sineWaves.h"
#include "main/sound_driver.h"
#include "main/systemMessageTable.h"
#include "main/xc_decode.h"
#include "main/xglCdReadQueue.h"
#include "main/xglDirectQueueRecords.h"
#include "main/xglFontDraw.h"
#include "main/xgl_font.h"
#include "main/xgl_pad.h"
#include "x3_frame.h"
#include "shared.h"

int x3_sbNativeSegAddrOn(SbThread *thread, int *status);
int x3_sbNativeSegGetAddrOn(SbThread *thread, int *status);
int x3_sbNativeSegGetComplete(SbThread *thread, int *status);
int x3_sbNativeDatabaseSetFlag(SbThread *thread, int *status);
int x3_sbNativeDatabaseGetComplete(SbThread *thread, int *status);
int x3_sbNativeModelViewerSetFlag(SbThread *thread, int *status);

void x3_xglFontSetDepthIndex(int index);
int x3_xglFontGetDepthIndex(void);
s32 x3_partyOwnsItem(s32 category, s32 itemId);
void x3_njStringResetWindow(NjString *string);
void x3_njStringDrawWindow(NjString *string);
void x3_njStringDrawNumber(NjString *string, s32 number);
void x3_sineWavesAdvance(void);
void x3_menuPadUpdate(void);
void x3_keyGuideClearEntries(void);

extern SbNativeMethod x3_segmentFileNativeTable[];
extern SbNativeMethod x3_databaseNativeTable[];
extern SbNativeMethod x3_modelViewerNativeTable[];
void x3_scriptRegisterNatives(void);

/* Registers three native modules with the script VM: "seg" (the Segment File), "database" and "modelviewer". */
void x3_scriptRegisterNatives(void) {
    x3_sbNativeOwnerAdd("seg", x3_segmentFileNativeTable);
    x3_sbNativeOwnerAdd("database", x3_databaseNativeTable);
    x3_sbNativeOwnerAdd("modelviewer", x3_modelViewerNativeTable);
}

/* A text pointer as the signed bytes the font draw calls take. */
#define TEXT_S8(text) ((const s8 *)(text))

/* One of the 3 door frames of the Segment File screen: the two axes the slide steps (position, velocity and limit,
 * laid out as the axis stepper of njPlaneTint.c reads them), the door under it, the five planes, the three strings and
 * the condition bits. */
typedef struct PlaneObject {
    f32 positionX;
    f32 positionY;
    u8 unk_08[0x10 - 0x08];
    f32 velocityX;
    f32 velocityY;
    u8 unk_18[0x20 - 0x18];
    f32 limitX;
    f32 limitY;
    u8 unk_28[0x30 - 0x28];
    s8 cursorRow; /* the door number (1 to 15) of the loaded door */
    NjPlaneWithTail planeSlots[5];
    NjString strings[3];
    s32 isLeftShifted;
    s8 flags; /* bit 0 reached, bit 1 decoder owned, bit 2 prize owned */
} PlaneObject;

_Static_assert(offsetof(PlaneObject, velocityX) == 0x10, "the axis stepper reads the velocity at +0x10");
_Static_assert(offsetof(PlaneObject, limitX) == 0x20, "the axis stepper reads the limit at +0x20");
s32 x3_axisStepToLimit(void *axis);

/* One of the 15 Segment Address doors: whether the party owns its decoder and its prize. */
typedef struct SegmentDoor {
    u8 doorNumber;
    const char *stringLimitA;
    const char *stringLimitB;
    s8 hasDecoder;
    s8 hasPrize;
} SegmentDoor;

typedef struct SegmentKeyGuidePair {
    s32 button;
    const char *text;
} SegmentKeyGuidePair;

typedef struct SegmentFile {
    SegmentKeyGuidePair keyGuide[7];
    PlaneObject planeObjects[3];
    SegmentDoor doors[15];
    f32 detailPanelOrigin[2];
    f32 detailTitlePos[2];
    NjString textLayoutString;
    NjPlaneWithTail textLayoutPlaneA;
    NjPlaneWithTail textLayoutPlaneB;
    f32 layoutX;
    f32 layoutY;
    f32 layoutMarginA;
    f32 layoutMarginB;
    NjString layoutStrings[3];
    s32 slidePhase;
    s32 pollStatus;
    s32 frameDoor[3];
    s32 completeDoors[15];
    void *largePoolBuffer;
    void *smallPoolBuffer;
    s32 loadState;
    s32 lastSelectedRecord;
    const char *sheetText;
    s8 cursorFrame;
    s8 firstDoor;
    s8 cursorDoor;
    s8 completeSlot;
    s8 completeCount;
} SegmentFile;

/* One record of the door table, read by doorRecordRead. */
typedef struct DoorRecord {
    s32 unmodeled_00;
    const char *titleText;
    const char *nameText;
    s32 itemCategory;
    s32 itemId;
    const char *sheetText;
    const char *bodyText;
    const char *detailSheetText;
    const char *extraText;
} DoorRecord;

/* Input flags of the Segment File screen set by segmentFileInputUpdate: leave the screen, R2 pressed, L2 pressed. */
static s32 gSegmentFileLeaveFlag;
static s32 gSegmentFileR2Flag;
static s32 gSegmentFileL2Flag;
SegmentFile x3_gSegmentFile[1];
void x3_doorFlagsRefresh(void);
void x3_doorTableLoad(void);
const char *x3_doorTextGet(s32 subtableIndex);
void x3_doorIconsLoadStart(void);

/* Initialises gSegmentFile[0] (the Segment File state): slide phase, the frame door indices, the pool buffers for the
 * pictures, the door table, the key guide pairs, the door flags and the three result flags (cleared). */
void x3_segmentFileInit(void) {
    SegmentFile *screen = &x3_gSegmentFile[0];

    screen->slidePhase = 4;
    screen->frameDoor[1] = 1;
    screen->frameDoor[2] = 2;
    screen->cursorDoor = 0;
    screen->firstDoor = 0;
    screen->cursorFrame = 0;
    screen->frameDoor[0] = 0;
    screen->completeSlot = 0;
    screen->largePoolBuffer = x3_memPoolAlloc(0x54000);
    screen->smallPoolBuffer = x3_memPoolAlloc(0x20000);
    x3_doorTableLoad();
    screen->keyGuide[0].button = 0x10;
    screen->keyGuide[0].text = x3_doorTextGet(4);
    screen->keyGuide[1].button = 0x40;
    screen->keyGuide[1].text = x3_doorTextGet(3);
    screen->keyGuide[2].button = 0x20;
    screen->keyGuide[2].text = x3_doorTextGet(2);
    screen->keyGuide[3].button = 8;
    screen->keyGuide[3].text = x3_doorTextGet(1);
    screen->keyGuide[4].button = 4;
    screen->keyGuide[5].button = 2;
    screen->keyGuide[4].text = 0;
    screen->keyGuide[5].text = x3_messageTextGet(0x23);
    screen->keyGuide[6].button = 1;
    screen->keyGuide[6].text = 0;
    x3_doorIconsLoadStart();
    memset(screen->doors, 0, sizeof(screen->doors));
    x3_doorFlagsRefresh();
    x3_sineWavesReset();
    screen->lastSelectedRecord = 0;
    x3_xglPadSetRepeat(0, 0xF00C, 0xA, 3);
    x3_menuPadReset();
    screen->pollStatus = 0;
    gSegmentFileLeaveFlag = 0;
    gSegmentFileR2Flag = 0;
    gSegmentFileL2Flag = 0;
}

void x3_segmentFileLoadCursorDoor(void);
void x3_segmentFileDetailSetup(void);
void x3_segmentFileInputUpdate(void);
void x3_segmentFileSetupFrames(void);
void x3_segmentFileSlideStep(void);
void x3_segmentFileSlideInStart(void);

/* Per-frame update of the Segment File: the sine waves, the result flags, then the step of the current pollStatus
 * phase. */
void x3_segmentFileStep(void) {
    SegmentFile *screen = &x3_gSegmentFile[0];

    x3_sineWavesAdvance();
    x3_menuPadUpdate();
    x3_segmentFileInputUpdate();
    switch (screen->pollStatus) {
    case 0:
        x3_keyGuideClearEntries();
        x3_keyGuideAddEntry(screen->keyGuide[0].button, screen->keyGuide[0].text);
        x3_keyGuideAddEntry(screen->keyGuide[1].button, screen->keyGuide[1].text);
        x3_keyGuideAddEntry(screen->keyGuide[2].button, screen->keyGuide[2].text);
        x3_keyGuideAddEntry(screen->keyGuide[5].button, screen->keyGuide[5].text);
        x3_keyGuideAddEntry(screen->keyGuide[6].button, screen->keyGuide[6].text);
        x3_keyGuideCommit();
        x3_segmentFileSetupFrames();
        x3_segmentFileSlideInStart();
        break;
    case 1: x3_segmentFileSlideStep(); break;
    case 2:
        x3_keyGuideClearEntries();
        x3_keyGuideAddEntry(screen->keyGuide[0].button, screen->keyGuide[0].text);
        x3_keyGuideAddEntry(screen->keyGuide[1].button, screen->keyGuide[1].text);
        x3_keyGuideAddEntry(screen->keyGuide[3].button, screen->keyGuide[3].text);
        x3_keyGuideAddEntry(screen->keyGuide[4].button, screen->keyGuide[4].text);
        x3_keyGuideAddEntry(screen->keyGuide[5].button, screen->keyGuide[5].text);
        x3_keyGuideAddEntry(screen->keyGuide[6].button, screen->keyGuide[6].text);
        x3_keyGuideCommit();
        x3_segmentFileDetailSetup();
        break;
    case 3: x3_segmentFileLoadCursorDoor(); break;
    }
    x3_helpBarTextSet(x3_doorTextGet(0));
    x3_helpLineSetText(screen->sheetText);
}

void x3_segmentFileListDraw(void);
void x3_segmentFileDetailDraw(void);
void x3_segmentFileNoticeDraw(void);

/* Per-frame draw of the Segment File: phase 1 draws the list and phase 3 the detail view, then the completion notice
 * when bit 0x08 of gDatabaseEntryFlags[0] is set, then flushes the font queue. */
void x3_segmentFileDraw(void) {
    switch (x3_gSegmentFile[0].pollStatus) {
    case 1: x3_segmentFileListDraw(); break;
    case 3: x3_segmentFileDetailDraw(); break;
    }
    if (x3_gDatabaseEntryFlags[0] & 8) {
        x3_segmentFileNoticeDraw();
    }
    x3_xglFontFlush();
}

/* Releases the large and small pool buffers, clears loadState and resets the help bar text. */
void x3_segmentFileRelease(void) {
    x3_gSegmentFile[0].loadState = 0;
    x3_memPoolFree(x3_gSegmentFile[0].largePoolBuffer);
    x3_memPoolFree(x3_gSegmentFile[0].smallPoolBuffer);
    x3_helpBarTextSet(0);
}

void x3_segmentFileCursorUp(void);
void x3_segmentFileCursorDown(void);
void x3_completeDoorSelect(void);
s32 x3_segmentFileCrossPressed(void);
void x3_completeDoorNext(void);
void x3_completeDoorPrevious(void);

/* Reads the menu pad and sets gSegmentFileLeaveFlag/B/C (leave, R2, L2), while the notice is shown only circle is read
 * and clears bit 0x08 of gDatabaseEntryFlags[0]. */
void x3_segmentFileInputUpdate(void) {
    s32 flagByte;
    s32 pollStatus;
    s32 slidePhase;
    s32 polled;
    s32 flagA;

    gSegmentFileLeaveFlag = 0;
    flagByte = x3_gDatabaseEntryFlags[0];
    gSegmentFileR2Flag = 0;
    gSegmentFileL2Flag = 0;
    if ((flagByte & 8) != 0) {
        if ((x3_menuPadStatusGet()->repeated & 0x20) == 0) {
            return;
        }
        x3_gDatabaseEntryFlags[0] = x3_gDatabaseEntryFlags[0] & 0xF7;
        return;
    }
    pollStatus = x3_gSegmentFile[0].pollStatus;
    if (pollStatus == 1) {
        slidePhase = x3_gSegmentFile[0].slidePhase;
        if (slidePhase == pollStatus) {
            goto flagsTail;
        }
        if (slidePhase != 3) {
            x3_segmentFileCursorUp();
            x3_segmentFileCursorDown();
        }
    }
    slidePhase = x3_gSegmentFile[0].slidePhase;
    switch (slidePhase) {
    case 1:
    case 3: goto flagsTail;
    default: goto flagsSetupOther;
    }
flagsSetupOther:
    if ((x3_menuPadStatusGet()->repeated & 0x20) != 0) {
        x3_completeDoorSelect();
    }
    if ((x3_menuPadStatusGet()->repeated & 0x40) != 0) {
        polled = x3_segmentFileCrossPressed();
        flagA = gSegmentFileLeaveFlag;
        if (polled != 0) {
            flagA = 1;
        }
        gSegmentFileLeaveFlag = flagA;
    }
flagsTail:
    if ((x3_menuPadStatusGet()->repeated & 0x10) != 0) {
        gSegmentFileLeaveFlag = 1;
    }
    x3_completeDoorNext();
    if ((x3_menuPadStatusGet()->repeated & 4) != 0) {
        x3_completeDoorPrevious();
    }
    if ((x3_menuPadStatusGet()->repeated & 2) != 0) {
        gSegmentFileR2Flag = 1;
    }
    if ((x3_menuPadStatusGet()->repeated & 1) == 0) {
        return;
    }
    gSegmentFileL2Flag = 1;
}

/* Returns 1 when gSegmentFileLeaveFlag (leave the screen, set by segmentFileInputUpdate) is non-zero. */
s32 x3_segmentFileDone(void) {
    return gSegmentFileLeaveFlag != 0;
}

/* Returns 1 when gSegmentFileR2Flag (R2, set by segmentFileInputUpdate) is non-zero. No caller. */
s32 x3_segmentFileR2Pressed(void) {
    return gSegmentFileR2Flag != 0;
}

/* Returns 1 when gSegmentFileL2Flag (L2, set by segmentFileInputUpdate) is non-zero. No caller. */
s32 x3_segmentFileL2Pressed(void) {
    return gSegmentFileL2Flag != 0;
}

extern f32 x3_gDoorFrameBasePositions[];

void x3_doorFrameInit(PlaneObject *planeObject);
void x3_doorFrameSetPosition(PlaneObject *planeObject, f32 positionX, f32 positionY);
void x3_doorFrameLoadDoor(PlaneObject *planeObject, s32 recordIndex);

/* Slide setup: the three door frames, their positions and their door indices. */
void x3_segmentFileSetupFrames(void) {
    SegmentFile *screen = &x3_gSegmentFile[0];
    f32 planeX;

    x3_doorFrameInit(&screen->planeObjects[0]);
    /* PORT: park the door frames past the right edge of the wider picture while waiting to slide in. */
    planeX = 520.0f + (f32)(x3_frame_picture_extend() > 0 ? x3_frame_picture_extend() : 0);
    x3_doorFrameInit(&screen->planeObjects[1]);
    x3_doorFrameInit(&screen->planeObjects[2]);
    screen->planeObjects[0].isLeftShifted = 1;
    screen->firstDoor = screen->cursorDoor;
    screen->planeObjects[1].isLeftShifted = 0;
    screen->planeObjects[2].isLeftShifted = 0;
    screen->cursorFrame = 0;
    x3_doorFrameSetPosition(&screen->planeObjects[0], planeX, x3_gDoorFrameBasePositions[1]);
    x3_doorFrameSetPosition(&screen->planeObjects[1], planeX, x3_gDoorFrameBasePositions[3]);
    x3_doorFrameSetPosition(&screen->planeObjects[2], planeX, x3_gDoorFrameBasePositions[5]);
    x3_doorFrameLoadDoor(&screen->planeObjects[0], 0);
    x3_doorFrameLoadDoor(&screen->planeObjects[1], 1);
    x3_doorFrameLoadDoor(&screen->planeObjects[2], 2);
    screen->pollStatus = 1;
}

/* Steps the cursor frame index back by one, wrapping into the previous first door. */
static inline void cursorFrameUp(void) {
    x3_gSegmentFile[0].cursorFrame--;
    if (x3_gSegmentFile[0].cursorFrame < 0) {
        x3_gSegmentFile[0].cursorFrame = 0;
        x3_gSegmentFile[0].firstDoor--;
        if (x3_gSegmentFile[0].firstDoor < 0) {
            x3_gSegmentFile[0].firstDoor = 14;
        }
    }
}

/* Up key (0x1000): plays system sound 1 and moves the cursor one frame up (scrolling the ring of doors at the top)
 * unless the first door must be re-pressed. */
void x3_segmentFileCursorUp(void) {
    MenuPadStatus *status;

    status = x3_menuPadStatusGet();
    if (status->repeated & 0x1000) {
        if (x3_gSegmentFile[0].frameDoor[x3_gSegmentFile[0].cursorFrame] == 0) {
            if (x3_menuPadStatusGet()->pressed & 0x1000) {
                x3_seVoiceStartDefault(1);
                cursorFrameUp();
            }
        } else {
            x3_seVoiceStartDefault(1);
            cursorFrameUp();
        }
    }
}

/* Steps the cursor frame index forward by one, wrapping into the next first door. */
static inline void cursorFrameDown(void) {
    x3_gSegmentFile[0].cursorFrame++;
    if (x3_gSegmentFile[0].cursorFrame >= 3) {
        x3_gSegmentFile[0].cursorFrame = 2;
        x3_gSegmentFile[0].firstDoor++;
        if (x3_gSegmentFile[0].firstDoor >= 15) {
            x3_gSegmentFile[0].firstDoor = 0;
        }
    }
}

/* Down key (0x4000): plays system sound 1 and moves the cursor one frame down (scrolling the ring of doors at the
 * bottom) unless the last door must be re-pressed. */
void x3_segmentFileCursorDown(void) {
    MenuPadStatus *status;

    status = x3_menuPadStatusGet();
    if (status->repeated & 0x4000) {
        if (x3_gSegmentFile[0].frameDoor[x3_gSegmentFile[0].cursorFrame] == 14) {
            if (x3_menuPadStatusGet()->pressed & 0x4000) {
                x3_seVoiceStartDefault(1);
                cursorFrameDown();
            }
        } else {
            x3_seVoiceStartDefault(1);
            cursorFrameDown();
        }
    }
}

void x3_doorFrameResetX(PlaneObject *planeObject);
void x3_doorRecordRead(DoorRecord *record, s32 doorIndex);

/* Per-frame step of the door frames: sets the three frame doors from the first door, advances slide phases 1 and 3 once
 * the axes reach their limits, and reads the door under the cursor. */
void x3_segmentFileSlideStep(void) {
    SegmentFile *screen = &x3_gSegmentFile[0];
    DoorRecord record;
    s32 phase;
    u8 selected;

    screen->planeObjects[0].isLeftShifted = 0;
    screen->planeObjects[1].isLeftShifted = 0;
    screen->planeObjects[2].isLeftShifted = 0;
    screen->planeObjects[screen->cursorFrame].isLeftShifted = 1;
    phase = screen->firstDoor;
    screen->frameDoor[0] = phase;
    if (phase >= 15) {
        screen->frameDoor[0] = phase - 15;
    }
    screen->frameDoor[1] = phase + 1;
    if (phase + 1 >= 15) {
        screen->frameDoor[1] = phase - 14;
    }
    screen->frameDoor[2] = phase + 2;
    if (phase + 2 >= 15) {
        screen->frameDoor[2] = phase - 13;
    }
    selected = screen->frameDoor[screen->cursorFrame];
    screen->cursorDoor = selected;
    if ((s8)selected != screen->lastSelectedRecord) {
        x3_sineWavesReset();
    }
    x3_doorFrameLoadDoor(&screen->planeObjects[0], screen->frameDoor[0]);
    x3_doorFrameLoadDoor(&screen->planeObjects[1], screen->frameDoor[1]);
    x3_doorFrameLoadDoor(&screen->planeObjects[2], screen->frameDoor[2]);
    if (screen->slidePhase == 1) {
        if (x3_axisStepToLimit(&screen->planeObjects[0]) != 0) {
            if (x3_axisStepToLimit(&screen->planeObjects[1]) != 0) {
                if (x3_axisStepToLimit(&screen->planeObjects[2]) != 0) {
                    screen->slidePhase = 2;
                }
            }
        }
    }
    if (screen->slidePhase == 3) {
        if (x3_axisStepToLimit(&screen->planeObjects[0]) != 0) {
            if (x3_axisStepToLimit(&screen->planeObjects[1]) != 0) {
                if (x3_axisStepToLimit(&screen->planeObjects[2]) != 0) {
                    screen->slidePhase = 4;
                    screen->pollStatus = 2;
                }
            }
        }
    }
    x3_doorFrameResetX(&screen->planeObjects[0]);
    x3_doorFrameResetX(&screen->planeObjects[1]);
    x3_doorFrameResetX(&screen->planeObjects[2]);
    x3_doorRecordRead(&record, screen->cursorDoor);
    screen->lastSelectedRecord = screen->cursorDoor;
    screen->sheetText = record.sheetText;
}

extern f32 x3_gSegmentFilePanelPositions[];
void x3_doorFrameDraw(PlaneObject *planeObject);
void x3_doorFrameVeilDraw(PlaneObject *planeObject);
void x3_doorFrameBorderDraw(PlaneObject *planeObject);

/* Draws the door list (phase 1): the three door frames, the veils, the two scroll sprites and the glowing border of the
 * cursor frame. */
void x3_segmentFileListDraw(void) {
    PlaneObject *frames = x3_gSegmentFile[0].planeObjects;
    ScreenPoint position[2];
    s32 stateMask;
    s32 colorIndex;

    stateMask = x3_xglFontGetStateMask();
    colorIndex = x3_xglFontGetDepthIndex();
    x3_doorFrameDraw(&frames[0]);
    x3_doorFrameDraw(&frames[1]);
    x3_doorFrameDraw(&frames[2]);
    x3_xglFontFlush();
    x3_doorFrameVeilDraw(&frames[0]);
    x3_doorFrameVeilDraw(&frames[1]);
    x3_doorFrameVeilDraw(&frames[2]);
    position[0].x = ((s32)x3_gSegmentFilePanelPositions[0] << 4) + 28664;
    position[0].y = ((s32)x3_gSegmentFilePanelPositions[1] << 4) + 29176;
    position[1].x = ((s32)x3_gSegmentFilePanelPositions[2] << 4) + 28664;
    position[1].y = ((s32)x3_gSegmentFilePanelPositions[3] << 4) + 29176;
    x3_xglFontBindAtlas();
    x3_xglFontSetDepthIndex(0x00FFFF02);
    x3_fontQueueColorState((s32)((((u64)(u8)x3_sineWaveMidGet()) << 24) | 0x00804848));
    x3_fontDrawRotatedSpriteU143(&position[0], 0, 256, 256);
    x3_fontDrawRotatedSpriteU143(&position[1], 2, 256, 256);
    x3_fontQueueColorState(0x5A71802F);
    x3_doorFrameBorderDraw(&frames[0]);
    x3_doorFrameBorderDraw(&frames[1]);
    x3_doorFrameBorderDraw(&frames[2]);
    x3_fontQueueColorState(stateMask);
    x3_xglFontSetDepthIndex(colorIndex);
}

/* Slide-in setup: the door frame target positions and the -49.9 start speeds, then slidePhase = 1. */
void x3_segmentFileSlideInStart(void) {
    PlaneObject *frames = x3_gSegmentFile[0].planeObjects;
    f32 zero;

    frames[0].limitX = x3_gDoorFrameBasePositions[0] - 20.0f;
    frames[1].limitX = x3_gDoorFrameBasePositions[2];
    frames[2].limitX = x3_gDoorFrameBasePositions[4];
    frames[0].limitY = x3_gDoorFrameBasePositions[1];
    frames[1].limitY = x3_gDoorFrameBasePositions[3];
    frames[2].limitY = x3_gDoorFrameBasePositions[5];
    frames[0].velocityX = -49.9f;
    zero = 0.0f;
    frames[1].velocityX = -49.9f;
    frames[2].velocityX = -49.9f;
    frames[2].velocityY = zero;
    frames[1].velocityY = zero;
    frames[0].velocityY = zero;
    x3_gSegmentFile[0].slidePhase = 1;
}

/* Slide-out setup: the door frame target positions (the 520 / 49.9 layout values), then slidePhase = 3. */
void x3_segmentFileSlideOutStart(void) {
    PlaneObject *frames = x3_gSegmentFile[0].planeObjects;
    f32 left;
    f32 top;
    f32 right;
    f32 y0;
    f32 y1;
    f32 y2;

    /* PORT: slide the door frames past the right edge of the wider picture when leaving the list. */
    right = 520.0f + (f32)(x3_frame_picture_extend() > 0 ? x3_frame_picture_extend() : 0);
    left = 49.9f;
    top = 0.0f;
    y0 = x3_gDoorFrameBasePositions[1];
    y1 = x3_gDoorFrameBasePositions[3];
    y2 = x3_gDoorFrameBasePositions[5];
    frames[0].limitX = right;
    frames[1].limitX = right;
    frames[0].velocityX = left;
    frames[1].velocityX = left;
    frames[2].velocityY = top;
    frames[1].velocityY = top;
    frames[2].limitX = right;
    frames[0].limitY = y0;
    frames[1].limitY = y1;
    frames[2].limitY = y2;
    frames[2].velocityX = left;
    frames[0].velocityY = top;
    x3_gSegmentFile[0].slidePhase = 3;
}

void x3_detailTextPanelInit(void);
void x3_doorCounterInit(void);
void x3_detailTextPanelDraw(void);
void x3_doorCounterDraw(void);

/* Detail view setup: initialises frame 0 with the door under the cursor, the detail text layout and the counter
 * strings, then sets pollStatus to 3. */
void x3_segmentFileDetailSetup(void) {
    SegmentFile *segmentFile = &x3_gSegmentFile[0];
    PlaneObject *planeObject = &segmentFile->planeObjects[0];

    x3_doorFrameInit(planeObject);
    planeObject->isLeftShifted = 1;
    x3_doorFrameSetPosition(planeObject, x3_gDoorFrameBasePositions[0], x3_gDoorFrameBasePositions[1]);
    x3_doorFrameLoadDoor(planeObject, segmentFile->cursorDoor);
    x3_detailTextPanelInit();
    x3_doorCounterInit();
    segmentFile->pollStatus = 3;
}

void x3_detailDoorLoadBegin(void);
void x3_detailDoorLoadEnd(void);

/* Loads the door under the cursor into frame 0 and keeps its record word 7 as the sheet text. */
void x3_segmentFileLoadCursorDoor(void) {
    SegmentFile *segmentFile = &x3_gSegmentFile[0];
    DoorRecord record;

    x3_detailDoorLoadBegin();
    x3_doorFrameLoadDoor(&segmentFile->planeObjects[0], segmentFile->cursorDoor);
    x3_detailDoorLoadEnd();
    x3_doorRecordRead(&record, segmentFile->cursorDoor);
    segmentFile->sheetText = record.detailSheetText;
}

/* Draws the detail view (phase 3): the door frame, the text panel, the counter panel and the two side sprites. */
void x3_segmentFileDetailDraw(void) {
    ScreenPoint position[2];
    s32 stateMask;
    s32 colorIndex;

    x3_doorFrameDraw(&x3_gSegmentFile[0].planeObjects[0]);
    x3_detailTextPanelDraw();
    x3_doorCounterDraw();
    stateMask = x3_xglFontGetStateMask();
    colorIndex = x3_xglFontGetDepthIndex();
    position[0].x = ((s32)x3_gSegmentFilePanelPositions[4] << 4) + 28664;
    position[0].y = ((s32)x3_gSegmentFilePanelPositions[5] << 4) + 29176;
    position[1].x = ((s32)x3_gSegmentFilePanelPositions[6] << 4) + 28664;
    position[1].y = ((s32)x3_gSegmentFilePanelPositions[7] << 4) + 29176;
    x3_xglFontBindAtlas();
    x3_xglFontSetDepthIndex(0x00FFFF02);
    x3_fontQueueColorState((s32)((((u64)(s32)(128 - x3_sineWaveMidGet())) << 24) | 0x00804848));
    x3_fontDrawRotatedSpriteU143(&position[0], 3, 272, 272);
    x3_fontDrawRotatedSpriteU143(&position[1], 1, 272, 272);
    x3_fontQueueColorState(stateMask);
    x3_xglFontSetDepthIndex(colorIndex);
}

/* Empty hook: nothing to do when a state object begins. */
void x3_segmentFileDoorLoadBegin(void) {}

/* Empty hook: nothing to do when a state object ends. */
void x3_segmentFileDoorLoadEnd(void) {}

/* Initialises one door frame: its position, the five planes (origins and tints) and the three strings. */
void x3_doorFrameInit(PlaneObject *planeObject) {
    f32 zero;
    NjPlane *planeSlot0 = &planeObject->planeSlots[0].plane;
    NjPlane *planeSlot1 = &planeObject->planeSlots[1].plane;
    NjPlane *planeSlot2 = &planeObject->planeSlots[2].plane;
    NjPlane *planeSlot3 = &planeObject->planeSlots[3].plane;
    NjPlane *planeSlot4 = &planeObject->planeSlots[4].plane;

    zero = 0.0f;
    planeObject->positionY = zero;
    planeObject->positionX = zero;
    x3_njPlaneInit(planeSlot3);
    x3_njPlaneSetTint(planeSlot3, zero, zero, zero);
    x3_njPlaneSetSize(planeSlot3, 75.0f, 65.0f);
    x3_njPlaneInit(planeSlot4);
    x3_njPlaneSetSize(planeSlot4, 71.0f, 61.0f);
    x3_njPlaneInit(planeSlot0);
    x3_njPlaneSetTint(planeSlot0, zero, zero, zero);
    x3_njPlaneSetSize(planeSlot0, 26.0f, 10.0f);
    x3_njPlaneInit(planeSlot1);
    x3_njPlaneSetTint(planeSlot1, zero, zero, zero);
    x3_njPlaneSetSize(planeSlot1, 26.0f, 10.0f);
    x3_njPlaneInit(planeSlot2);
    x3_njPlaneSetTint(planeSlot2, zero, zero, zero);
    x3_njPlaneSetSize(planeSlot2, 26.0f, 10.0f);
    x3_njStringReset(&planeObject->strings[0]);
    x3_njStringSetTint(&planeObject->strings[0], 0x80808080);
    x3_njStringSetZoom(&planeObject->strings[0], 0xF, 0xF);
    x3_njStringSetFlags(&planeObject->strings[0], 0xC);
    x3_njStringReset(&planeObject->strings[1]);
    x3_njStringSetTint(&planeObject->strings[1], 0x80808080);
    x3_njStringSetZoom(&planeObject->strings[1], 0xF, 0xF);
    x3_njStringSetFlags(&planeObject->strings[1], 0xC);
    x3_njStringReset(&planeObject->strings[2]);
    x3_njStringSetTint(&planeObject->strings[2], 0x80808080);
    x3_njStringSetZoom(&planeObject->strings[2], 0xE, 0xE);
    x3_njStringSetFlags(&planeObject->strings[2], 0xC);
    planeObject->isLeftShifted = 0;
    planeObject->flags = 0;
}

/* Stores the position of a door frame. */
void x3_doorFrameSetPosition(PlaneObject *planeObject, f32 positionX, f32 positionY) {
    planeObject->positionX = positionX;
    planeObject->positionY = positionY;
}

extern unsigned char x3_gSegmentDoorStates[];

/* Loads one door into a door frame: its number, the two string limits and the three condition bits (reached, decoder
 * owned, prize owned). */
void x3_doorFrameLoadDoor(PlaneObject *planeObject, s32 doorIndex) {
    SegmentDoor *door = &x3_gSegmentFile[0].doors[doorIndex];

    planeObject->cursorRow = door->doorNumber;
    /* A1: nothing ever stores the two string limits of a door, so both strings are set to null text */
    x3_njStringSetLineText(&planeObject->strings[0], door->stringLimitA);
    x3_njStringSetLineText(&planeObject->strings[1], door->stringLimitB);
    planeObject->flags = 0;
    if (((s8 *)x3_gSegmentDoorStates)[doorIndex] != 0) {
        planeObject->flags = 1;
    }
    if (door->hasDecoder != 0) {
        planeObject->flags |= 2;
    }
    if (door->hasPrize != 0) {
        planeObject->flags |= 4;
    }
}

/* Resets the X position of a door frame: the base X (minus 20 when it is the cursor frame) while the slide phase is 2,
 * then re-stores the position. */
void x3_doorFrameResetX(PlaneObject *planeObject) {
    if (x3_gSegmentFile[0].slidePhase == 2) {
        if (planeObject->isLeftShifted != 0) {
            x3_doorFrameSetPosition(planeObject, x3_gDoorFrameBasePositions[0] - 20.0f, planeObject->positionY);
        } else {
            x3_doorFrameSetPosition(planeObject, x3_gDoorFrameBasePositions[0], planeObject->positionY);
        }
    }
    x3_doorFrameSetPosition(planeObject, planeObject->positionX, planeObject->positionY);
}

extern const char x3_gDoorMarkText[];
extern const char x3_gDoorColonText[];
extern const char x3_gDoorSlashText[];

#define GS_COORD(v) ((((v) + 0x700) << 4) - 8)

void x3_doorConditionMarkDraw(s32 cursorX, s32 cursorY, s32 selected);

/* Draws a rule of the frames: from (x0, y) to (x1, y) in the line colour. */
static void doorRuleDraw(f32 x0, f32 x1, f32 y, NjLineColour colour) {
    x3_njLineDraw(x0, y, x1, y, colour);
}

/* Draws one door frame: its box and rules, the name and caption texts, the condition marks, the three strings and the
 * planes. */
void x3_doorFrameDraw(PlaneObject *planeObject) {
    s32 stateMask;
    s32 colorIndex;
    s32 x;
    s32 y;
    f32 yFloat;
    NjLineColour color;
    DoorRecord record;
    FontRect rect;

    x = planeObject->positionX;
    y = planeObject->positionY;
    stateMask = x3_xglFontGetStateMask();
    colorIndex = x3_xglFontGetDepthIndex();
    yFloat = y;
    rect.left = GS_COORD(x);
    rect.top = GS_COORD(y + 32);
    rect.right = GS_COORD(x + 431);
    rect.bottom = GS_COORD(y + 135);
    x3_fontQueueColorState(0x73221E1D);
    x3_xglFontDrawBoxBlend(&rect, 2, 0x73221E1D, 1);
    rect.left = GS_COORD(x + 4);
    rect.top = GS_COORD(y + 36);
    rect.right = GS_COORD(x + 216);
    rect.bottom = GS_COORD(y + 54);
    x3_fontQueueRectTwoColors(&rect, 0x803A2823, 0x803A2823, 0x101);
    rect.left = GS_COORD(x + 216);
    rect.right = GS_COORD(x + 428);
    x3_fontQueueRectTwoColors(&rect, 0x803A2823, 0x003A2823, 0x101);
    x3_njPlaneSetOffset(&planeObject->planeSlots[0].plane, x + 0x187, y + 0x2D);
    x3_njPlaneSubmitGsRecords(&planeObject->planeSlots[0].plane);
    x3_njPlaneSetOffset(&planeObject->planeSlots[1].plane, x + 0x187, y + 0x3F);
    x3_njPlaneSubmitGsRecords(&planeObject->planeSlots[1].plane);
    x3_njPlaneSetOffset(&planeObject->planeSlots[2].plane, x + 0x187, y + 0x51);
    x3_njPlaneSubmitGsRecords(&planeObject->planeSlots[2].plane);
    x3_njLineColourSet(&color, 50, 55, 66, 128);
    doorRuleDraw(x + 107.0f, x + 107.0f + 177.0f, yFloat + 30.0f, color);
    doorRuleDraw(x + 107.0f, x + 107.0f + 177.0f, yFloat + 62.0f, color);
    doorRuleDraw(x + 107.0f, x + 107.0f + 177.0f, yFloat + 94.0f, color);
    x3_xglFontBindAtlas();
    x3_fontQueueColorState(0x80562E2D);
    x3_xglFontDrawStringScaled(GS_COORD(x + 12) & 0xFFF8, GS_COORD(y + 38) & 0xFFF8, TEXT_S8(x3_gDoorMarkText), 16);
    x3_xglFontDrawStringScaled(GS_COORD(x + 107) & 0xFFFF, GS_COORD(y + 64) & 0xFFF8, TEXT_S8(x3_doorTextGet(5)), 13);
    x3_xglFontDrawStringScaled(GS_COORD(x + 107) & 0xFFFF, GS_COORD(y + 96) & 0xFFF8, TEXT_S8(x3_doorTextGet(6)), 13);
    x3_fontQueueColorState(0x80545934);
    x3_xglFontDrawStringScaled(GS_COORD(x + 300) & 0xFFFF, GS_COORD(y + 76) & 0xFFFF, TEXT_S8(x3_doorTextGet(7)), 13);
    x3_xglFontDrawStringScaled(GS_COORD(x + 380) & 0xFFFF, GS_COORD(y + 76) & 0xFFFF, TEXT_S8(x3_gDoorColonText), 13);
    x3_xglFontDrawStringScaled(GS_COORD(x + 300) & 0xFFFF, GS_COORD(y + 94) & 0xFFFF, TEXT_S8(x3_doorTextGet(8)), 13);
    x3_xglFontDrawStringScaled(GS_COORD(x + 380) & 0xFFFF, GS_COORD(y + 94) & 0xFFFF, TEXT_S8(x3_gDoorColonText), 13);
    x3_xglFontDrawStringScaled(GS_COORD(x + 300) & 0xFFFF, GS_COORD(y + 112) & 0xFFFF, TEXT_S8(x3_doorTextGet(6)), 13);
    x3_xglFontDrawStringScaled(GS_COORD(x + 380) & 0xFFFF, GS_COORD(y + 112) & 0xFFFF, TEXT_S8(x3_gDoorColonText), 13);
    if (planeObject->flags == 7) {
        x3_fontQueueColorState(0x80865CFF);
        x3_xglFontDrawRightAligned16(GS_COORD(x + 419) & 0xFFF8, GS_COORD(y + 37) & 0xFFF8, TEXT_S8(x3_doorTextGet(11)),
                                     16);
        x3_doorConditionMarkDraw(x + 0x18B, y + 0x2F, 1);
        x3_doorConditionMarkDraw(x + 0x18B, y + 0x41, 1);
        x3_doorConditionMarkDraw(x + 0x18B, y + 0x53, 1);
    } else if (planeObject->flags == 0) {
        x3_fontQueueColorState(0x80AC5B5A);
        x3_xglFontDrawRightAligned16(GS_COORD(x + 419) & 0xFFF8, GS_COORD(y + 37) & 0xFFF8, TEXT_S8(x3_doorTextGet(9)),
                                     16);
    } else {
        if (planeObject->flags & 1) {
            x3_fontQueueColorState(0x80A8B369);
            x3_xglFontDrawRightAligned16(GS_COORD(x + 419) & 0xFFF8, GS_COORD(y + 37) & 0xFFF8,
                                         TEXT_S8(x3_doorTextGet(10)), 16);
            x3_doorConditionMarkDraw(x + 0x18B, y + 0x2F, 0);
        }
        if (planeObject->flags & 2) {
            x3_fontQueueColorState(0x80A8B369);
            x3_xglFontDrawRightAligned16(GS_COORD(x + 419) & 0xFFF8, GS_COORD(y + 37) & 0xFFF8,
                                         TEXT_S8(x3_doorTextGet(10)), 16);
            x3_doorConditionMarkDraw(x + 0x18B, y + 0x41, 0);
        }
        if (planeObject->flags & 4) {
            x3_fontQueueColorState(0x80A8B369);
            x3_xglFontDrawRightAligned16(GS_COORD(x + 419) & 0xFFF8, GS_COORD(y + 37) & 0xFFF8,
                                         TEXT_S8(x3_doorTextGet(10)), 16);
            x3_doorConditionMarkDraw(x + 0x18B, y + 0x53, 0);
        }
    }
    x3_doorRecordRead(&record, planeObject->cursorRow - 1);
    x3_njStringSetPosition(&planeObject->strings[0], x + 109, y + 42);
    if (planeObject->flags & 1) {
        x3_njStringSetLineText(&planeObject->strings[0], record.nameText);
    } else {
        x3_njStringSetLineText(&planeObject->strings[0], x3_doorTextGet(9));
    }
    x3_njStringDraw(&planeObject->strings[0]);
    x3_njStringSetPosition(&planeObject->strings[1], x + 109, y + 74);
    if (planeObject->flags & 4) {
        x3_njStringSetLineText(&planeObject->strings[1], x3_itemNameByCategory(record.itemCategory, record.itemId));
    } else {
        x3_njStringSetLineText(&planeObject->strings[1], x3_doorTextGet(9));
    }
    x3_njStringDraw(&planeObject->strings[1]);
    x3_njStringSetPosition(&planeObject->strings[2], x + 28, y + 3);
    x3_njStringSetLineText(&planeObject->strings[2], record.titleText);
    x3_njStringDraw(&planeObject->strings[2]);
    x3_njPlaneSetOffset(&planeObject->planeSlots[3].plane, x + 13, y + 29);
    x3_njPlaneSubmitGsRecords(&planeObject->planeSlots[3].plane);
    x3_njPlaneSetOffset(&planeObject->planeSlots[4].plane, x + 15, y + 31);
    if (planeObject->flags & 1) {
        if (x3_gSegmentFile[0].loadState >= 2) {
            x3_xglDirectQueueAppendTextureTrans(x3_gSegmentFile[0].smallPoolBuffer);
            x3_njPlaneDrawGlyph(&planeObject->planeSlots[4].plane, planeObject->cursorRow - 1, 2);
        }
    } else {
        x3_xglFontBindAtlas();
        x3_fontQueueColorState(0x80545934);
        x3_xglFontDrawStringScaled(GS_COORD(x + 17) & 0xFFF8, GS_COORD(y + 87) & 0xFFF8, TEXT_S8(x3_doorTextGet(9)), 13);
    }
    x3_fontQueueColorState(stateMask);
    x3_xglFontSetDepthIndex(colorIndex);
}

/* Draws the dark veil over a frame that is not under the cursor. */
void x3_doorFrameVeilDraw(PlaneObject *planeObject) {
    NjPlaneWithTail veil;

    if (planeObject->isLeftShifted == 0) {
        x3_njPlaneInit(&veil.plane);
        x3_njPlaneSetOffset(&veil.plane, planeObject->positionX, planeObject->positionY);
        x3_njPlaneSetSize(&veil.plane, 431.0f, 103.0f);
        x3_njPlaneSetTintWord(&veil.plane, 0x40000000);
        x3_njPlaneSubmitGsRecords(&veil.plane);
    }
}

/* Draws the glowing border of the frame under the cursor (only when it is the cursor frame). */
void x3_doorFrameBorderDraw(PlaneObject *planeObject) {
    ScreenPoint queuePos;
    s32 savedStateMask;
    s32 savedColorIndex;

    savedStateMask = x3_xglFontGetStateMask();
    savedColorIndex = x3_xglFontGetDepthIndex();
    if (planeObject->isLeftShifted != 0) {
        queuePos.x = ((s32)planeObject->positionX << 4) + 0x6FF8;
        queuePos.y = ((s32)planeObject->positionY << 4) + 0x71F8;
        x3_fontQueueColorState((s32)((u64)(s32)(x3_sineWaveMidGet() + 64) << 24 | 0x71802F));
        x3_fontDrawPanelFrame(&queuePos, 6896, 1648);
    }
    x3_fontQueueColorState(savedStateMask);
    x3_xglFontSetDepthIndex(savedColorIndex);
}

/* Draws a cursor at (cursorX, cursorY), the selected cursor is tinted and its level follows sineWaveMidGet, the other
 * one fades with it. */
void x3_doorConditionMarkDraw(s32 cursorX, s32 cursorY, s32 selected) {
    NjPlaneWithTail transformA;
    NjPlaneWithTail transformB;
    int alphaB;
    int alphaA;
    u32 randomA;
    u32 randomB;

    x3_njPlaneInit(&transformB.plane);
    x3_njPlaneSetSize(&transformB.plane, 18.0f, 6.0f);
    x3_njPlaneSetOffset(&transformB.plane, cursorX, cursorY);
    x3_njPlaneInit(&transformA.plane);
    x3_njPlaneSetMode(&transformA.plane, 0x20);
    x3_njPlaneSetSize(&transformA.plane, 38.0f, 20.0f);
    x3_njPlaneSetOffset(&transformA.plane, cursorX - 0xB, cursorY - 7);
    if (selected != 0) {
        x3_njPlaneSetTint(&transformA.plane, 95.0f, 255.0f, 227.0f);
        randomA = x3_sineWaveMidGet();
        x3_njPlaneSetLevel(&transformA.plane, 0x20 - (alphaA = (randomA >> 2) & 0xFF));
        x3_njPlaneDrawGlyph(&transformB.plane, 0x1D, 0);
    } else {
        x3_njPlaneSetTint(&transformA.plane, 128.0f, 137.0f, 249.0f);
        randomB = x3_sineWaveMidGet();
        alphaB = (randomB >> 2) & 0xFF;
        x3_njPlaneSetLevel(&transformA.plane, 0x20 - alphaB);
        x3_njPlaneDrawGlyph(&transformB.plane, 0x1E, 0);
    }
    x3_njPlaneDrawGlyph(&transformA.plane, 0x1F, 0);
}

/* Sets up the text layout block: its string and its two planes, and the cached origins of the text panel. */
void x3_detailTextPanelInit(void) {
    NjString *string = &x3_gSegmentFile[0].textLayoutString;
    NjPlane *planeA = &x3_gSegmentFile[0].textLayoutPlaneA.plane;
    NjPlane *planeB = &x3_gSegmentFile[0].textLayoutPlaneB.plane;

    x3_njStringResetWindow(string);
    x3_njStringSetZoomB(string, 15, 15);
    x3_njStringSetFlagsB(string, 100);
    x3_njStringSetVisibleLineSpan(string, 5);
    x3_njPlaneInit(planeA);
    x3_njPlaneSetSize(planeA, 124.0f, 140.0f);
    x3_njPlaneSetTint(planeA, 0.0f, 0.0f, 0.0f);
    x3_njPlaneInit(planeB);
    x3_njPlaneSetSize(planeB, 122.0f, 136.0f);
    x3_gSegmentFile[0].detailPanelOrigin[0] = 41.0f;
    x3_gSegmentFile[0].detailPanelOrigin[1] = 176.0f;
    x3_gSegmentFile[0].detailTitlePos[0] = 56.0f;
    x3_gSegmentFile[0].detailTitlePos[1] = 179.0f;
    x3_njStringSetPositionB(string, 55.0f, 194.0f);
}

/* Empty hook: nothing to do before a door is loaded. */
void x3_detailDoorLoadBegin(void) {}

/* Converts a screen X to the GS coordinate: x * 16 + 0x6FF8. */
static __inline__ s32 fontGsX(s32 x) {
    return x * 16 + 0x6FF8;
}

/* Converts a screen Y to the GS coordinate: y * 16 + 0x71F8. */
static __inline__ s32 fontGsY(s32 y) {
    return y * 16 + 0x71F8;
}

/* Draws the detail text panel: its frame and rules, the title text and the long text of the door, and the large
 * picture. */
void x3_detailTextPanelDraw(void) {
    SegmentFile *screen = &x3_gSegmentFile[0];
    s32 i;
    s32 panelX;
    s32 panelY;
    s32 textX;
    s32 textY;
    FontRect box;
    NjLineColour frameColor;
    DoorRecord record;
    u32 stateMask;
    u32 colorIndex;

    x3_doorRecordRead(&record, screen->cursorDoor);
    panelX = (s32)screen->detailPanelOrigin[0];
    panelY = (s32)screen->detailPanelOrigin[1];
    box.left = fontGsX(panelX);
    box.top = fontGsY(panelY);
    box.bottom = fontGsY(panelY + 137);
    box.right = fontGsX(panelX + 294);
    x3_fontQueueColorState(0x73221E1D);
    x3_xglFontDrawBoxBlend(&box, 2, 0x73221E1D, 1);
    x3_njLineColourSet(&frameColor, 50, 55, 66, 128);
    for (i = 0; i < 6; i++) {
        f32 lineY = screen->detailPanelOrigin[1] + 16.0f + (float)i * 22.0f;

        x3_njLineDraw(screen->detailPanelOrigin[0] + 3.0f, lineY, (screen->detailPanelOrigin[0] + 294.0f) - 3.0f, lineY,
                      frameColor);
    }
    stateMask = x3_xglFontGetStateMask();
    colorIndex = x3_xglFontGetDepthIndex();
    x3_xglFontBindAtlas();
    x3_fontQueueColorState(0x80562E2D);
    textX = (s32)screen->detailTitlePos[0];
    textY = (s32)screen->detailTitlePos[1];
    x3_xglFontDrawStringScaled(fontGsX(textX) & 0xfff8, fontGsY(textY) & 0xfff8, TEXT_S8(x3_doorTextGet(12)), 14);
    x3_fontQueueColorState(stateMask);
    x3_xglFontSetDepthIndex(colorIndex);
    screen->textLayoutString.layoutFirstVisibleLine = -1;
    x3_njStringSetText(&screen->textLayoutString, (unsigned char *)record.bodyText);
    x3_njStringDrawWindow(&screen->textLayoutString);
    x3_njPlaneSetOffset(&screen->textLayoutPlaneA.plane, screen->detailPanelOrigin[0] + 307.0f,
                        screen->detailPanelOrigin[1]);
    x3_njPlaneSubmitGsRecords(&screen->textLayoutPlaneA.plane);
    x3_njPlaneSetOffset(&screen->textLayoutPlaneB.plane, screen->detailPanelOrigin[0] + 307.0f + 1.0f,
                        screen->detailPanelOrigin[1] + 2.0f);
    if (screen->loadState == 5) {
        x3_xglDirectQueueAppendTextureTrans(screen->largePoolBuffer);
        x3_njPlaneDrawGlyph(&screen->textLayoutPlaneB.plane, screen->cursorDoor, 1);
    }
}

/* Sets the layout origins and the three layout strings (title, counter and value). */
void x3_doorCounterInit(void) {
    SegmentFile *screen = &x3_gSegmentFile[0];
    f32 yOffset;

    screen->layoutX = 178.0f;
    screen->layoutY = 322.0f;
    screen->layoutMarginA = 233.0f;
    screen->layoutMarginB = 324.0f;
    yOffset = 18.0f;
    x3_njStringReset(&screen->layoutStrings[0]);
    x3_njStringSetFlags(&screen->layoutStrings[0], 524);
    x3_njStringSetTint(&screen->layoutStrings[0], 0x80808080u);
    x3_njStringSetPosition(&screen->layoutStrings[0], screen->layoutX + 71.0f, screen->layoutY + yOffset);
    x3_njStringReset(&screen->layoutStrings[1]);
    x3_njStringSetFlags(&screen->layoutStrings[1], 12);
    x3_njStringSetTint(&screen->layoutStrings[1], 0x80808080u);
    x3_njStringSetPosition(&screen->layoutStrings[1], screen->layoutX + 74.0f, screen->layoutY + yOffset);
    x3_njStringSetZoom(&screen->layoutStrings[1], 8, 16);
    x3_njStringSetLineText(&screen->layoutStrings[1], x3_gDoorSlashText);
    x3_njStringReset(&screen->layoutStrings[2]);
    x3_njStringSetFlags(&screen->layoutStrings[2], 12);
    x3_njStringSetTint(&screen->layoutStrings[2], 0x80808080u);
    x3_njStringSetPosition(&screen->layoutStrings[2], screen->layoutX + 84.0f, screen->layoutY + yOffset);
    x3_njStringSetLineText(&screen->layoutStrings[2], x3_doorTextGet(14));
}

/* Empty hook: nothing to do after a door is loaded. */
void x3_detailDoorLoadEnd(void) {}

/* Draws the counter panel: its frame, the two rules, the title and the three counter strings. */
void x3_doorCounterDraw(void) {
    SegmentFile *screen = &x3_gSegmentFile[0];
    FontRect box;
    NjLineColour frameColor;
    u32 stateMask;
    u32 colorIndex;
    s32 panelX;
    s32 panelY;
    s32 textX;
    s32 textY;

    panelX = (s32)screen->layoutX;
    panelY = (s32)screen->layoutY;
    box.left = fontGsX(panelX);
    box.top = fontGsY(panelY);
    box.bottom = fontGsY(panelY + 50);
    box.right = fontGsX(panelX + 156);
    x3_fontQueueColorState(0x73221E1D);
    x3_xglFontDrawBoxBlend(&box, 2, 0x73221E1D, 1);
    x3_njLineColourSet(&frameColor, 50, 55, 66, 128);
    x3_njLineDraw(screen->layoutX + 3.0f, screen->layoutY + 17.0f, (screen->layoutX + 156.0f) - 3.0f,
                  screen->layoutY + 17.0f, frameColor);
    x3_njLineDraw(screen->layoutX + 3.0f, screen->layoutY + 39.0f, (screen->layoutX + 156.0f) - 3.0f,
                  screen->layoutY + 39.0f, frameColor);
    stateMask = x3_xglFontGetStateMask();
    colorIndex = x3_xglFontGetDepthIndex();
    x3_xglFontBindAtlas();
    x3_fontQueueColorState(0x80562E2D);
    textX = (s32)screen->layoutMarginA;
    textY = (s32)screen->layoutMarginB;
    x3_xglFontDrawStringScaled(fontGsX(textX) & 0xfff8, fontGsY(textY) & 0xfff8, TEXT_S8(x3_doorTextGet(13)), 16);
    x3_fontQueueColorState(stateMask);
    x3_xglFontSetDepthIndex(colorIndex);
    x3_njStringDrawNumber(&screen->layoutStrings[0], screen->cursorDoor + 1);
    x3_njStringDraw(&screen->layoutStrings[1]);
    x3_njStringDraw(&screen->layoutStrings[2]);
}

/* Zeroes the 15 door state bytes (indexes 0 to 14). */
void x3_doorStatesClear(void) {
    s32 i;

    for (i = 14; i >= 0; i--) {
        x3_gSegmentDoorStates[i] = 0;
    }
}

/* Stores the state byte of a door. */
void x3_doorStateSet(s32 doorIndex, s32 state) {
    x3_gSegmentDoorStates[doorIndex] = state;
}

/* Returns the state byte of a door. */
s8 x3_doorStateGet(s32 doorIndex) {
    return x3_gSegmentDoorStates[doorIndex];
}

/* Zeroes the decoder-owned flag of all 15 doors. */
void x3_doorDecoderFlagsClear(void) {
    s32 i;

    for (i = 14; i >= 0; i--) {
        x3_gSegmentFile[0].doors[i].hasDecoder = 0;
    }
}

/* Stores the decoder-owned flag of door doorIndex. */
void x3_doorDecoderFlagSet(s32 doorIndex, s32 flagValue) {
    x3_gSegmentFile[0].doors[doorIndex].hasDecoder = flagValue;
}

/* Returns the decoder-owned flag of door doorIndex. */
s8 x3_doorDecoderFlagGet(s32 doorIndex) {
    return x3_gSegmentFile[0].doors[doorIndex].hasDecoder;
}

/* Zeroes the prize-owned flag of all 15 doors. */
void x3_doorPrizeFlagsClear(void) {
    s32 i;

    for (i = 14; i >= 0; i--) {
        x3_gSegmentFile[0].doors[i].hasPrize = 0;
    }
}

/* Stores the prize-owned flag of door doorIndex. */
void x3_doorPrizeFlagSet(s32 doorIndex, s32 flagValue) {
    x3_gSegmentFile[0].doors[doorIndex].hasPrize = flagValue;
}

/* Returns the prize-owned flag of door doorIndex. */
s8 x3_doorPrizeFlagGet(s32 doorIndex) {
    return x3_gSegmentFile[0].doors[doorIndex].hasPrize;
}

/* Clears the door state bytes and the decoder and prize flags of all doors. */
void x3_doorFlagsClearAll(void) {
    x3_doorStatesClear();
    x3_doorDecoderFlagsClear();
    x3_doorPrizeFlagsClear();
}

/* Zeroes the first 15 door state bytes. */
void x3_doorStatesReset(void) {
    memset(x3_gSegmentDoorStates, 0, 0xF);
}

s32 x3_completeDoorsBuild(void);

/* Refreshes the 15 doors from the door table: the decoder and prize flags (item ownership) and the completion bits of
 * gDatabaseEntryFlags[0]. */
void x3_doorFlagsRefresh(void) {
    DoorRecord record;
    s32 i;

    for (i = 0; i < 15; i++) {
        SegmentDoor *door = &x3_gSegmentFile[0].doors[i];

        x3_doorRecordRead(&record, i);
        door->doorNumber = i + 1;
        if (x3_partyOwnsItem(8, i + 5) != 0) {
            door->hasDecoder = 1;
        } else {
            door->hasDecoder = 0;
        }
        if (x3_partyOwnsItem(record.itemCategory, record.itemId) != 0) {
            door->hasPrize = 1;
        } else {
            door->hasPrize = 0;
        }
    }
    if (x3_completeDoorsBuild() != 0) {
        if (!(x3_gDatabaseEntryFlags[0] & 0x10)) {
            x3_gDatabaseEntryFlags[0] = x3_gDatabaseEntryFlags[0] | 0x18;
        }
    }
}

/* Lists the doors whose three conditions are met (reached, decoder owned, prize owned), returns 1 when all 15 are
 * listed. */
s32 x3_completeDoorsBuild(void) {
    SegmentFile *screen = &x3_gSegmentFile[0];
    s32 i;
    s32 count = 0;

    for (i = 0; i < 15; i++) {
        if ((s8)x3_gSegmentDoorStates[i] != 0 && screen->doors[i].hasDecoder != 0 && screen->doors[i].hasPrize != 0) {
            screen->completeDoors[count] = i;
            count++;
        }
        screen->completeCount = count;
    }
    return screen->completeCount == 15;
}

static unsigned char gSegmentDoorTable[10240];

/* Requests the door table load (key 0x09000009) into gSegmentDoorTable and waits for the CD queue to drain. */
void x3_doorTableLoad(void) {
    XcLoadCommand packet;

    x3_xcBlockClear(&packet);
    packet.key = 0x09000009;
    packet.buffer = gSegmentDoorTable;
    x3_xcLoadFile(&packet);
    x3_xglCdWaitQueueDrain(0, 0, 0);
}

/* Reads the door record doorIndex (12 words per record) into record: words 1, 2 and 5 to 8 through tableResolveEntry
 * and words 3 and 4 through tableGetWord. */
void x3_doorRecordRead(DoorRecord *record, s32 doorIndex) {
    u8 *doorTable;
    s32 recordWordOffset;

    doorTable = &gSegmentDoorTable[x3_tableGetWord(gSegmentDoorTable, 1)];
    recordWordOffset = doorIndex * 0xC;
    record->titleText = x3_tableResolveEntry(doorTable, recordWordOffset + 1);
    record->nameText = x3_tableResolveEntry(doorTable, recordWordOffset + 2);
    record->itemCategory = x3_tableGetWord(doorTable, recordWordOffset + 3);
    record->itemId = x3_tableGetWord(doorTable, recordWordOffset + 4);
    record->sheetText = x3_tableResolveEntry(doorTable, recordWordOffset + 5);
    record->bodyText = x3_tableResolveEntry(doorTable, recordWordOffset + 6);
    record->detailSheetText = x3_tableResolveEntry(doorTable, recordWordOffset + 7);
    record->extraText = x3_tableResolveEntry(doorTable, recordWordOffset + 8);
}

/* Returns text subtableIndex of the sub-table the door table header (word 3) points to. */
const char *x3_doorTextGet(s32 subtableIndex) {
    s32 subtableOffset;

    subtableOffset = x3_tableGetWord(gSegmentDoorTable, 3);
    return x3_tableResolveEntry(&gSegmentDoorTable[subtableOffset], subtableIndex);
}

/* Circle on the list: plays system sound 2 for a complete door, selects it in the list of complete doors and starts the
 * slide out. */
void x3_completeDoorSelect(void) {
    s32 i;
    SegmentFile *screen = &x3_gSegmentFile[0];

    if (screen->pollStatus == 1) {
        if (screen->planeObjects[screen->cursorFrame].flags == 7) {
            x3_seVoiceStartDefault(2);
            x3_segmentFileSlideOutStart();
            if (screen->completeDoors[0] == screen->cursorDoor) {
                screen->completeSlot = 0;
            } else {
                for (i = 1; i < 15; i++) {
                    if (screen->completeDoors[i] == screen->cursorDoor) {
                        screen->completeSlot = i;
                        return;
                    }
                }
            }
        } else {
            x3_seVoiceStartDefault(3);
        }
    }
}

/* Plays system sound 6 and returns 1 while pollStatus is 1, a pollStatus of 3 is reset to 0. */
s32 x3_segmentFileCrossPressed(void) {
    x3_seVoiceStartDefault(6);
    if (x3_gSegmentFile[0].pollStatus == 1) {
        return 1;
    }
    if (x3_gSegmentFile[0].pollStatus == 3) {
        x3_gSegmentFile[0].pollStatus = 0;
    }
    return 0;
}

/* R1 in the detail view: steps to the next complete door (wrapping after the last one). */
void x3_completeDoorNext(void) {
    MenuPadStatus *status;

    status = x3_menuPadStatusGet();
    if (status->repeated & 8) {
        if (x3_gSegmentFile[0].pollStatus == 3) {
            if (x3_gSegmentFile[0].completeSlot == x3_gSegmentFile[0].completeCount - 1) {
                status = x3_menuPadStatusGet();
                if (status->pressed & 8) {
                    x3_seVoiceStartDefault(1);
                    x3_gSegmentFile[0].completeSlot = 0;
                }
            } else {
                x3_seVoiceStartDefault(1);
                x3_gSegmentFile[0].completeSlot = x3_gSegmentFile[0].completeSlot + 1;
                if (x3_gSegmentFile[0].completeCount - 1 < x3_gSegmentFile[0].completeSlot) {
                    x3_gSegmentFile[0].completeSlot = x3_gSegmentFile[0].completeCount - 1;
                }
            }
            x3_gSegmentFile[0].cursorDoor = x3_gSegmentFile[0].completeDoors[x3_gSegmentFile[0].completeSlot];
        }
    }
}

/* L1 in the detail view: steps to the previous complete door (wrapping before the first one). */
void x3_completeDoorPrevious(void) {
    MenuPadStatus *status;

    status = x3_menuPadStatusGet();
    if (status->repeated & 4) {
        if (x3_gSegmentFile[0].pollStatus == 3) {
            if (x3_gSegmentFile[0].completeSlot == 0) {
                status = x3_menuPadStatusGet();
                if (status->pressed & 4) {
                    x3_seVoiceStartDefault(1);
                    x3_gSegmentFile[0].completeSlot = x3_gSegmentFile[0].completeCount - 1;
                }
            } else {
                x3_seVoiceStartDefault(1);
                x3_gSegmentFile[0].completeSlot = x3_gSegmentFile[0].completeSlot - 1;
                if (x3_gSegmentFile[0].completeSlot < 0) {
                    x3_gSegmentFile[0].completeSlot = 0;
                }
            }
            x3_gSegmentFile[0].cursorDoor = x3_gSegmentFile[0].completeDoors[x3_gSegmentFile[0].completeSlot];
        }
    }
}

void x3_doorPicturesLoadStart(void);

/* Completion callback of the picture loads: moves the load state on (1 -> 2 starts the large picture load, 3 -> 4 ->
 * 5). The load state is the one of the Segment File, so the request's parameter is not needed. */
void x3_pictureLoadCallback(void *request) {
    SegmentFile *screen = &x3_gSegmentFile[0];
    s32 stepState;

    (void)request;
    stepState = screen->loadState;
    if (stepState == 1) {
        screen->loadState = 2;
        stepState = 2;
    }
    if (stepState == 3) {
        screen->loadState = 4;
        stepState = 4;
    }
    switch (stepState) {
    case 2: x3_doorPicturesLoadStart(); break;
    case 4: screen->loadState = 5; break;
    }
}

/* Starts the small door icon load (key 0x09010007), the load state goes to 1. */
void x3_doorIconsLoadStart(void) {
    XcLoadCommand command;

    x3_gSegmentFile[0].loadState = 1;
    x3_xcBlockClear(&command);
    command.key = 0x09010007;
    command.buffer = x3_gSegmentFile[0].smallPoolBuffer;
    command.completionCallback = x3_pictureLoadCallback;
    command.callbackParam = 0;
    x3_xcLoadFile(&command);
}

/* Starts the large door picture load (key 0x09010006), the load state goes to 3. */
void x3_doorPicturesLoadStart(void) {
    XcLoadCommand command;

    x3_gSegmentFile[0].loadState = 3;
    x3_xcBlockClear(&command);
    command.key = 0x09010006;
    command.buffer = x3_gSegmentFile[0].largePoolBuffer;
    command.completionCallback = x3_pictureLoadCallback;
    command.callbackParam = 0;
    x3_xcLoadFile(&command);
}

/* Builds and draws the completion notice box from door table texts 0xF (title) and 0x10 (body). */
void x3_segmentFileNoticeDraw(void) {
    NoticeBox box;

    x3_noticeBoxInit(&box);
    x3_noticeBoxSetTitle(&box, x3_doorTextGet(0xF));
    x3_noticeBoxLayout(&box, x3_doorTextGet(0x10));
    x3_noticeBoxDraw(&box);
}

extern const s32 x3_gSegmentDoorPrizePairs[30];

/* Counts the doors that are reached, have their decoder and whose prize pair of gSegmentDoorPrizePairs is owned. No
 * caller. */
s32 x3_doorsPrizeOwnedCount(void) {
    s32 count = 0;
    s32 index;

    for (index = 0; index < 15; index++) {
        if ((s8)x3_gSegmentDoorStates[index] > 0) {
            if (x3_partyOwnsItem(8, index + 5) != 0) {
                if (x3_partyOwnsItem(x3_gSegmentDoorPrizePairs[2 * index], x3_gSegmentDoorPrizePairs[2 * index + 1]) != 0) {
                    count++;
                }
            }
        }
    }
    return count;
}

/* The native method names (njPlane.c holds the strings) and the three tables of scriptRegisterNatives. */
extern const char x3_gGetCompleteMethodName[];
extern const char x3_gGetAddrOnMethodName[];
extern const char x3_gAddrOnMethodName[];
extern const char x3_gSetFlagMethodName[];

SbNativeMethod x3_segmentFileNativeTable[] = {
    {x3_gAddrOnMethodName, x3_sbNativeSegAddrOn, 2},
    {x3_gGetAddrOnMethodName, x3_sbNativeSegGetAddrOn, 1},
    {x3_gGetCompleteMethodName, x3_sbNativeSegGetComplete, 0},
    {0, 0, 0},
};

SbNativeMethod x3_databaseNativeTable[] = {
    {x3_gSetFlagMethodName, x3_sbNativeDatabaseSetFlag, 2},
    {x3_gGetCompleteMethodName, x3_sbNativeDatabaseGetComplete, 0},
    {0, 0, 0},
};

SbNativeMethod x3_modelViewerNativeTable[] = {
    {x3_gSetFlagMethodName, x3_sbNativeModelViewerSetFlag, 2},
    {0, 0, 0},
};

f32 x3_gDoorFrameBasePositions[8] = {41.0f, 63.0f, 41.0f, 166.0f, 41.0f, 269.0f, 0.0f, 0.0f};

f32 x3_gSegmentFilePanelPositions[8] = {248.0f, 45.0f, 248.0f, 373.0f, 15.0f, 181.0f, 480.0f, 181.0f};

unsigned char x3_gSegmentDoorStates[16] = {0};

/* The single-character strings of doorFrameDraw and doorCounterInit. */
const char x3_gDoorMarkText[4] = "*";

const char x3_gDoorColonText[4] = ":";

const char x3_gDoorSlashText[4] = "/";

/* The (category, id) prize pairs of doorsPrizeOwnedCount. */
const s32 x3_gSegmentDoorPrizePairs[30] = {3,   10, 5, 16, 8, 4, 1,   56, 8, 2, 8,   3, 3,   32, 3,
                                        109, 8,  1, 2,  6, 3, 119, 1,  7, 3, 108, 3, 120, 1,  18};
