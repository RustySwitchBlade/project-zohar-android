#include "common.h"
#include "main/menuStatusWindows.h"
#include "main/messageRuntime.h"
#include "shared.h"

#include "main/saveScreen.h"
#include "main/xgl_render.h"
#include "main/xgl_cd.h"
#include "main/optionsSceneReturn.h"
#include "main/screenMonitor.h"
#include "main/xglDebugFile.h"
#include "main/partyRoster.h"
#include "main/pagedTable.h"
#include "main/mcSaveImage.h"
#include "main/padStatus.h"
#include "main/fontQueue.h"
#include "main/fontWidth.h"
#include "ov02/battle_unit_slots.h"
#include "main/helpLine.h"
#include "main/keyGuide.h"
#include "main/systemMessageTable.h"
#include "main/xglFontDraw.h"
#include "main/runtime.h"
#include "main/gameLoop.h"
#include "main/xgl_mc_request.h"
#include "main/xgl_jpeg.h"
#include "engine/zgs_console_float.h"
#include "engine/zgs_save_picture.h"
#include "x3_autosave.h"
#include "x3_draw.h"
#include "x3_frame.h"
#include "x3_picture.h"
#include "x3_save_picture.h"
#include "x3_memory.h"
#include "zohar/zsv.h"
#include "main/memPool.h"
#include "main/filter.h"
#include "main/xgl_font.h"
#include "main/xgl_pad.h"
#include <stdint.h>
#include "main/stageState.h"
#include "main/vibration.h"
#include "main/xglFontEscape.h"

#include "main/fontSprite.h"
#include "main/cameraShared.h"
#include "main/shardField.h"
#include "main/mainMenu.h"
#include "main/step_loop.h"
#include "main/xgl_thread.h"
#include "x3_options_tabs.h"
u8 *x3_resCmdFormatText(u8 *cursor, const char *format, int value, int flag);

/* A menu step: setup != 0 prepares it, 0 runs one frame. */
typedef void (*SaveMenuCallback)(int setup);
/* Draws one screen at the given alpha. */
typedef void (*SaveDrawCallback)(unsigned char alpha);

void x3_saveScreenShowSheet(const char *sheetText, int withSetup, SaveMenuCallback nextMenu, SaveDrawCallback nextDraw);

struct SaveScreenRecordRow {
    unsigned short key;
    unsigned short extra;
};

/* Text id of each record kind (key = record id / 10); the row { 0, 0xFFFF } ends the table. The three zero rows after
 * it keep the next object, the quadword-aligned thumbnail DMA packet, on its 16-byte boundary. */
struct SaveScreenRecordRow x3_saveScreenRecordTable[60] = {
    {0x324, 0x302},  {0x2BF, 0x303}, {0x2C5, 0x304}, {0x346, 0x305}, {0x34F, 0x306}, {0x358, 0x307}, {0x35F, 0x308},
    {0x2DA, 0x309},  {0x2E3, 0x30A}, {0x2F8, 0x30B}, {0x065, 0x2BC}, {0x068, 0x2BC}, {0x06B, 0x2BC}, {0x06F, 0x2BD},
    {0x07C, 0x2BE},  {0x083, 0x2BE}, {0x07E, 0x2BE}, {0x086, 0x2BE}, {0x0A4, 0x2BF}, {0x0AF, 0x2BF}, {0x0B5, 0x2BF},
    {0x0B8, 0x2BF},  {0x0BE, 0x2BF}, {0x0C3, 0x2BF}, {0x0C9, 0x2BF}, {0x090, 0x2C0}, {0x0D5, 0x2C1}, {0x0D8, 0x2C1},
    {0x0E2, 0x2C1},  {0x0F1, 0x2C2}, {0x0F5, 0x2C2}, {0x10F, 0x2C3}, {0x113, 0x2C3}, {0x123, 0x2C4}, {0x137, 0x2C5},
    {0x157, 0x2C6},  {0x161, 0x2C6}, {0x163, 0x2C6}, {0x167, 0x2C6}, {0x127, 0x2C4}, {0x13F, 0x2C5}, {0x143, 0x2C5},
    {0x174, 0x2C7},  {0x182, 0x2C8}, {0x194, 0x2C9}, {0x1B1, 0x2CA}, {0x1B3, 0x2CB}, {0x1B6, 0x2CC}, {0x1BC, 0x2CD},
    {0x1BE, 0x2CE},  {0x1C2, 0x2CE}, {0x197, 0x2C9}, {0x19B, 0x2C9}, {0x19F, 0x2C9}, {0x1A3, 0x2C9}, {0x1C4, 0x2CE},
    {0x000, 0xFFFF}, {0x000, 0x000}, {0x000, 0x000}, {0x000, 0x000},
};

/*
 * Looks up the row of saveScreenRecordTable whose key is recordId / 10 (row 0 when none matches). Returns the row's
 * text id (rows 10 and up, id = row + 0x2C6) or else its extra value; when outPair is set, the record words +0x08 and
 * +0x0C get the extra value and the text id.
 */
int x3_saveScreenRecordLookup(int *outPair, int recordId) { /* outPair: the two text ids of a McFileEntry */
    int rowExtra = 0;
    int rowTextId;
    int rowIndex;

    if (outPair != 0) {
        outPair[0] = 0;
        outPair[1] = 0;
    }
    rowTextId = 0;
    rowIndex = 0;
    while (1) {
        if (recordId / 10 == x3_saveScreenRecordTable[rowIndex].key) {
            rowExtra = x3_saveScreenRecordTable[rowIndex].extra;
            rowTextId = (rowIndex >= 10) ? rowIndex + 0x2C6 : 0;
            break;
        }
        if (x3_saveScreenRecordTable[rowIndex].key == 0 && x3_saveScreenRecordTable[rowIndex].extra == 0xFFFF) {
            rowIndex = 0;
            break;
        }
        rowIndex++;
    }
    if (outPair != 0) {
        outPair[0] = rowExtra;
        outPair[1] = rowTextId;
    }
    return (rowTextId != 0) ? rowTextId : rowExtra;
}

struct McSlots {
    unsigned char fileIndexes[5];     /* file entry index per slot */
    unsigned char fileStatusBytes[5]; /* cleared by saveScreenClearStatusBytes */
};

/* The save screen state block at gSaveScreen (0x5BB40 bytes). */
struct McScreen {
    unsigned char fileUsed[100]; /* +0x000: card directory, nonzero = the file exists */
    unsigned char lastSavedFile; /* +0x064 */
    unsigned char unmodeled_065[0x2000 - 0x65];
    SaveImage picture;                   /* +0x2000: file being loaded */
    int scanBuffer[4];                   /* +0x150B0: the result word xglMcRequest fills */
    unsigned char thumbnails[5][0xE000]; /* +0x150C0: one decoded picture per slot */
    signed char message[0x80];           /* +0x5B0C0 */
    ShardFieldBlock fields;              /* +0x5B140 */
    SaveDrawCallback draw;               /* +0x5B480 */
    SaveDrawCallback drawFading;         /* +0x5B484 */
    SaveMenuCallback menu;               /* +0x5B488 */
    SaveDrawCallback nextDraw;           /* +0x5B48C */
    SaveMenuCallback nextMenu;           /* +0x5B490 */
    char textBuffer[0x100];              /* +0x5B494: the formatted text of messageText */
    const char *messageText;             /* +0x5B594 */
    PagedTable portTable;                /* +0x5B598: menu of the two card ports (not built: one folder) */
    PagedTable fileTable;                /* +0x5B5D4: menu of the files */
    ChoicePrompt gauge;                  /* +0x5B610 */
    McFileList fileList;                 /* +0x5B61C */
    signed char lastFile;                /* +0x5BB0C */
    signed char cursorRow;               /* +0x5BB0D */
    signed char fileCount;               /* +0x5BB0E */
    unsigned char ringAlpha[3];          /* +0x5BB0F: one level per ring slot */
    struct McSlots slots;                /* +0x5BB12 */
    short fade;                          /* +0x5BB1C: fade step, full at 16 */
    short fadeLevel;                     /* +0x5BB1E: the level value saveScreenBeginLevelFade sets */
    unsigned char port;                  /* +0x5BB20 */
    unsigned char levelIndex[1];         /* +0x5BB21 */
    unsigned char mode;                  /* +0x5BB22 */
    unsigned char uiState;               /* +0x5BB23 */
    unsigned char requestBits[1];        /* +0x5BB24 */
    signed char messagePending;          /* +0x5BB25 */
    signed char cardBusy;                /* +0x5BB26 */
    signed char fadeStage;               /* +0x5BB27 */
    unsigned char fadeProgress[1];       /* +0x5BB28 */
    signed char cardReadPending;         /* +0x5BB29 */
    unsigned char loadingSlot;           /* +0x5BB2A */
    signed char fileImageReady;          /* +0x5BB2B */
    signed char clearDataFound;          /* +0x5BB2C */
    signed char unmodeled_5BB2D;
    signed char displayState; /* +0x5BB2E: set to 2 by saveScreenConfirmNewGame */
    signed char fileLoaded;   /* +0x5BB2F */
    unsigned char portAsked;  /* PORT: the first turn of a card menu took the save folder */
    unsigned char unmodeled_5BB31[0xF];
};
extern struct McScreen *x3_gSaveScreen;

/*
 * PORT: the autosave row (port/x3_autosave.c). While the list shows it, it is the list's first row,
 * above file 1, and the rows of the save files follow it: row r shows file r - 1. Its record, image
 * and decoded thumbnail lie outside McScreen and McFileList, which keep their sizes, so that the
 * screen without the row is the original's. The row is only loaded from.
 */
#define SAVE_SLOT_COUNT 50
#define SAVE_ROW_COUNT (SAVE_SLOT_COUNT + saveAutoShown)

static int saveAutoShown;                   /* 1 while the list shows the autosave row */
static int saveAutoChosen;                  /* the load reads the autosave */
static McFileEntry saveAutoRecord;          /* the autosave row's record */
static SaveImage saveAutoImage;             /* the autosave image read for its record and load */
static unsigned char saveAutoThumb[0xE000]; /* decoded 128 x 112 thumbnail of the autosave */
static unsigned char saveAutoLabel[48];
static unsigned char saveAutoAge[32];
static unsigned char saveAutoEmpty[48];
static unsigned char saveAutoLocked[48];

static int save_row_is_auto(int row) {
    return saveAutoShown && row == 0;
}

/* The file slot a row shows, and the row of a file slot. */
static int save_row_slot(int row) {
    return row - saveAutoShown;
}

static int save_slot_row(int slot) {
    return slot + saveAutoShown;
}

static McFileEntry *save_row_record(int row) {
    return save_row_is_auto(row) ? &saveAutoRecord : &x3_gSaveScreen->fileList.fileEntries[save_row_slot(row)];
}

/* Formats text (a messageTextGet result) with value into the screen message; clears the message when text is 0. */
void x3_saveScreenSetFormattedMessage(const char *text, int value) {
    if (text != 0) {
        sprintf(&x3_gSaveScreen->message[0], text, value);
        return;
    }
    x3_gSaveScreen->message[0] = 0;
}

void x3_seVoiceStartDefault(unsigned int handle);

/*
 * Sets the menu step: a nonzero menu is set up and stored as screen->menu. With none, the display state is set to 1
 * (after the default voice when the screen mode is not 2).
 */
void x3_saveScreenSetMenu(SaveMenuCallback menu, SaveDrawCallback draw) {
    struct McScreen *screen;

    if (menu != 0) {
        menu(1);
    }
    screen = x3_gSaveScreen;
    screen->menu = menu;
    if (menu != 0) {
        return;
    }
    if (screen->mode != 2) {
        x3_seVoiceStartDefault(7);
        screen = x3_gSaveScreen;
    }
    screen->displayState = 1;
}

/*
 * Makes draw the current screen when it changed (the old one fades out), and steps the file list
 * alpha values. Falls through without a return value.
 */
int x3_saveScreenSetDraw(SaveDrawCallback draw) {
    struct McScreen *screen;
    struct McScreen *last;
    SaveDrawCallback previousDraw;

    screen = x3_gSaveScreen;
    if (draw != screen->draw) {
        x3_setSteppedValue(&screen->fileList.fadingAlpha, screen->fileList.drawAlpha.level, 0);
        x3_setSteppedValue(&x3_gSaveScreen->fileList.drawAlpha, 0, 0x80);
        last = x3_gSaveScreen;
        previousDraw = last->draw;
        last->draw = draw;
        last->drawFading = previousDraw;
    }
    return 0;
}

/* Sets the menu step, then the screen. */
int x3_saveScreenSetMenuAndDraw(SaveMenuCallback menu, SaveDrawCallback draw) {
    x3_saveScreenSetMenu(menu, draw);
    return x3_saveScreenSetDraw(draw);
}

/* Selects the message sheet: resets the sheet to 0, then sets it to sheetIndex. */
void x3_saveScreenSetMessage(const char *sheetText) {
    x3_helpLineSetText(0);
    x3_helpLineSetText(sheetText);
}

/* Formats format with value and flag into the buffer at cursor and returns the buffer (a plain sprintf helper; the
   name comes from the script command ";mpeg2" whose resCommandTable entry holds its address, it has nothing to do
   with MPEG). */
u8 *x3_resCmdFormatText(u8 *cursor, const char *format, int value, int flag) {
    sprintf(cursor, format, value, flag);
    return cursor;
}

/* Formats text into the screen's text buffer with value and flag; returns the buffer. */
u8 *x3_saveScreenFormatText(const char *text, int value, int flag) {
    return x3_resCmdFormatText(&x3_gSaveScreen->textBuffer[0], text, value, flag);
}

/* Stores the message text id and marks the message pending. */
void x3_saveScreenSetMessageText(const char *text) {
    struct McScreen *screen = x3_gSaveScreen;

    screen->messageText = text;
    screen->messagePending = 1;
}

void x3_saveScreenPortMenuUpdate(s32 setup);
void x3_saveScreenDrawMenu(u8 alpha);
void x3_saveScreenHandleError(struct McScreen *screen, unsigned short cardResult);
void x3_xglMcReset(void);

/*
 * Handles a card error: card results 1, 2 and 255 are not errors. Otherwise clears the file state, shows the
 * error message and resets the card.
 */
void x3_saveScreenHandleCardResult(void) {
    u16 result = x3_gSaveScreen->fileList.portResult[x3_gSaveScreen->port];

    if ((u16)(result - 1) < 2 || result == 255) {
        return;
    }
    x3_gSaveScreen->messagePending = 0;
    x3_gSaveScreen->cardBusy = 0;
    x3_gSaveScreen->fadeStage = 0;
    x3_saveScreenHandleError(x3_gSaveScreen, result);
    x3_gSaveScreen->cardReadPending = 0;
    x3_xglMcReset();
    x3_saveScreenShowSheet(x3_saveScreenFormatText(x3_gSaveScreen->messageText, x3_gSaveScreen->port + 1, 0), 1,
                           x3_saveScreenPortMenuUpdate, x3_saveScreenDrawMenu);
    x3_seVoiceStartDefault(3);
}

void x3_saveScreenSetupMenuHandler(int arg0);
void x3_saveScreenPlainMenuHandler(int arg0);

/* Shows the sheet text sheetText with its cancel and done callbacks; withSetup picks the setup or the plain menu
   handler. */
void x3_saveScreenShowSheet(const char *sheetText, int withSetup, SaveMenuCallback nextMenu,
                            SaveDrawCallback nextDraw) {
    struct McScreen *screen;

    x3_saveScreenSetMessage(sheetText);
    screen = x3_gSaveScreen;
    screen->nextMenu = nextMenu;
    screen->nextDraw = nextDraw;
    x3_saveScreenSetMenuAndDraw(withSetup != 0 ? x3_saveScreenSetupMenuHandler : x3_saveScreenPlainMenuHandler, 0);
}

int x3_menuPadConfirmPressed(void);
void x3_keyGuideClearEntries(void);
s32 x3_menuPadCancelPressed(void);

/* Menu handler: setup != 0 clears the setup status; otherwise, in ready mode 0x20 or 0x40, runs the stored event. */
void x3_saveScreenSetupMenuHandler(int setup) {
    struct McScreen *screen;

    if (setup != 0) {
        x3_keyGuideClearEntries();
        x3_keyGuideAddEntry(0x40, x3_messageTextGet(0x1F));
        x3_keyGuideAddEntry(0x20, 0);
        x3_keyGuideCommit();
        return;
    }
    if (x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
        SaveMenuCallback menu;
        SaveDrawCallback draw;

        screen = x3_gSaveScreen;
        menu = screen->nextMenu;
        do {
            draw = x3_gSaveScreen->nextDraw;
        } while (0);
        x3_saveScreenSetMenuAndDraw(menu, draw);
        x3_seVoiceStartDefault(8);
        screen = x3_gSaveScreen;
        screen->nextMenu = 0;
        screen->nextDraw = 0;
    }
}

/* Menu handler: setup != 0 clears the setup status; otherwise, in ready mode 0x20, runs the stored event. */
void x3_saveScreenPlainMenuHandler(int setup) {
    struct McScreen *screen;
    struct McScreen *after;

    if (setup != 0) {
        x3_keyGuideClearEntries();
        x3_keyGuideAddEntry(0x20, 0);
        x3_keyGuideCommit();
        return;
    }
    if (x3_menuPadConfirmPressed()) {
        SaveMenuCallback menu;
        SaveDrawCallback draw;

        screen = x3_gSaveScreen;
        menu = screen->nextMenu;
        do {
            draw = x3_gSaveScreen->nextDraw;
        } while (0);
        x3_saveScreenSetMenuAndDraw(menu, draw);
        x3_seVoiceStartDefault(8);
        after = x3_gSaveScreen;
        after->nextMenu = 0;
        after->nextDraw = 0;
    }
}

/* Opens the Yes/No prompt with text (startOnSecond != 0 highlights the second answer) and stores nextMenu and nextDraw,
   which become the menu and draw callbacks when the first answer is chosen (the second answer returns to the active
   menu). Requests state 6. */
void x3_saveScreenStartGauge(const char *text, int startOnSecond, SaveMenuCallback nextMenu,
                             SaveDrawCallback nextDraw) {
    struct McScreen *screen;

    x3_choicePromptInit(&x3_gSaveScreen->gauge, text, startOnSecond, 0);
    screen = x3_gSaveScreen;
    screen->nextMenu = nextMenu;
    screen->nextDraw = nextDraw;
    x3_keyGuideSetStandard(6, 0);
    x3_gSaveScreen->requestBits[0] = 1;
}

/* Per-frame step of the prompt request: when it finishes, the first answer installs the stored nextMenu and nextDraw,
   the other answer returns to the active menu; the stored callbacks are cleared. */
void x3_saveScreenGaugeStep(void) {
    if (x3_choicePromptUpdate(&x3_gSaveScreen->gauge, 1)) {
        if (x3_gSaveScreen->gauge.state == 0) {
            x3_saveScreenSetMenuAndDraw(x3_gSaveScreen->nextMenu, x3_gSaveScreen->nextDraw);
            x3_seVoiceStartDefault(2);
        } else {
            if (x3_gSaveScreen->draw == 0) {
                x3_saveScreenSetDraw(x3_gSaveScreen->drawFading);
            }
            if (x3_gSaveScreen->menu != 0) {
                x3_gSaveScreen->menu(1);
            }
            x3_seVoiceStartDefault(8);
        }
        x3_gSaveScreen->requestBits[0] &= 0xFE;
        x3_gSaveScreen->nextMenu = 0;
        x3_gSaveScreen->nextDraw = 0;
    }
}

/* Card error step: clears request bit 0x01 and advances the gauge phase (choicePromptClose). */
void x3_saveScreenHandleError(struct McScreen *screen, unsigned short cardResult) {
    x3_gSaveScreen->requestBits[0] &= 0xFE;
    x3_choicePromptClose(&x3_gSaveScreen->gauge);
}

/* Sets the gauge flag 0x80 and request bit 0x02 (a request is pending). */
void x3_saveScreenSetRequestFlag(void) {
    x3_gSaveScreen->gauge.fadeOut = 0x80;
    x3_gSaveScreen->requestBits[0] |= 2;
}

/* Starts the level fade: stage 1 at progress 0x80, level = levelIndex * 0x670 - fileList.fadeBase. */
void x3_saveScreenBeginLevelFade(void) {
    x3_gSaveScreen->fadeStage = 1;
    x3_gSaveScreen->fadeProgress[0] = 0x80;
    x3_gSaveScreen->fadeLevel = (x3_gSaveScreen->levelIndex[0] * 0x670) - x3_gSaveScreen->fileList.fadeBase;
}

/* Moves fade stage 1 to stage 2 while the fade byte is not negative; otherwise the stage returns to 0. */
void x3_saveScreenStepFlagB(void) {
    if (((s8)x3_gSaveScreen->fadeProgress[0] >= 0) && (x3_gSaveScreen->fadeStage == 1)) {
        x3_gSaveScreen->fadeStage = 2;
        return;
    }
    x3_gSaveScreen->fadeStage = 0;
}

extern signed char x3_gVsyncsPerFrame;

/* Steps the fade byte of gSaveScreen once per frame: stage 1 fades out to zero, stage 2 fades in until it turns
 * negative and returns to stage 0. */
void x3_saveScreenStepFade(void) {
    if (x3_gSaveScreen->fadeStage == 1) {
        if (x3_gSaveScreen->fadeProgress[0] != 0) {
            u8 before = x3_gSaveScreen->fadeProgress[0];

            x3_gSaveScreen->fadeProgress[0] = x3_gSaveScreen->fadeProgress[0] - ((u8)x3_gVsyncsPerFrame << 4);
            x3_StepShownMoved(&x3_gSaveScreen->fadeProgress[0], X3_STEP_SHOWN_BYTE, &before);
            return;
        }
    }
    if (x3_gSaveScreen->fadeStage == 2) {
        if ((signed char)x3_gSaveScreen->fadeProgress[0] >= 0) {
            u8 before = x3_gSaveScreen->fadeProgress[0];

            x3_gSaveScreen->fadeProgress[0] = x3_gSaveScreen->fadeProgress[0] + ((u8)x3_gVsyncsPerFrame << 4);
            x3_StepShownMoved(&x3_gSaveScreen->fadeProgress[0], X3_STEP_SHOWN_BYTE, &before);
        } else {
            u8 stageBefore = (u8)x3_gSaveScreen->fadeStage;

            x3_gSaveScreen->fadeStage = 0;
            x3_StepShownMoved(&x3_gSaveScreen->fadeStage, X3_STEP_SHOWN_BYTE_HELD, &stageBefore);
        }
    }
}

/* Clears the five slot file status bytes. */
void x3_saveScreenClearStatusBytes(void) {
    s32 slot;

    slot = 0;
    do {
        x3_gSaveScreen->slots.fileStatusBytes[slot] = 0;
        slot++;
    } while (slot < 5);
}

/* Clears the file state and picture state of all 50 file entries, then the slot status bytes. */
void x3_saveScreenClearRecords(void) {
    s32 fileEntryIndex;

    for (fileEntryIndex = 0; fileEntryIndex < 50; fileEntryIndex++) {
        x3_gSaveScreen->fileList.fileEntries[fileEntryIndex].fileState = 0;
        x3_gSaveScreen->fileList.fileEntries[fileEntryIndex].pictureState = 0;
    }
    x3_saveScreenClearStatusBytes();
}

/* Fills record from saveFile: a file that fails the check gets fileState 4, a loaded one fileState 2 and the play
 * time, row and row flag of its slot record. */
static int saveScreenFillRecord(McFileEntry *record, SaveImage *saveFile) {
    if (x3_xglMcImageChecksum(saveFile, 0) == 0) {
        record->fileState = 4;
        return 0;
    }
    record->fileState = 2;
    record->playTime = x3_xglClockDayTime2UInt(&saveFile->playTime);
    record->unmodeled04 = saveFile->savedState.money;
    record->row = saveFile->rosterTable.rosterPair.rosters[0].cursor;
    /* The pointer sum: entryIds[row] swaps the operands of the address addition. */
    record->row = *(saveFile->rosterTable.rosterPair.rosters[0].entryIds + (unsigned short)record->row);
    /* The key slots of the image are in the file's byte layout, the level is the byte at the member's offset. */
    record->rowSecond =
        (signed char)saveFile->battle.keySlots[(unsigned short)record->row - 1][offsetof(BattleStats, expLevel)];
    record->rowFlag = saveFile->clearMark;
    x3_saveScreenRecordLookup(record->textIds, saveFile->savedState.saveTag);
    return 1;
}

/* Reads one card file from saveFile (the picture buffer): a file that fails the check gets fileState 4, a loaded one
 * fileState 2 and the play time, row and row flag of its slot record. */
int x3_saveScreenLoadFileRecord(int slotIndex, SaveImage *saveFile) {
    return saveScreenFillRecord(&x3_gSaveScreen->fileList.fileEntries[slotIndex], saveFile);
}

/* Gives every free file entry (fileState 0) a state: 1 while the card's free space holds another 95 blocks, else 3.
 * Returns how many entries got state 1. */
s32 x3_saveScreenGrantFileStates(void) {
    s32 cardFreeBlocks;
    s32 i;
    s32 grantedCount;
    McFileEntry *fileEntryFlags;
    unsigned char grantedFileState;

    grantedCount = 0;
    cardFreeBlocks = x3_gSaveScreen->fileList.freeSize;
    for (i = 0; i < 50; i++) {
        fileEntryFlags = &x3_gSaveScreen->fileList.fileEntries[i];
        if (fileEntryFlags->fileState == 0) {
            if (cardFreeBlocks >= 95) {
                grantedFileState = 1;
                cardFreeBlocks -= 95;
                grantedCount++;
            } else {
                grantedFileState = 3;
            }
            fileEntryFlags->fileState = grantedFileState;
        }
    }
    return grantedCount;
}

/* The picture area the thumbnail is encoded from: base 0x3800 of the picture memory, 8 blocks (512 pixels) wide. */
#define SAVE_THUMBNAIL_AREA_BASE 0x3800
#define SAVE_THUMBNAIL_AREA_WIDTH 8
#define SAVE_THUMBNAIL_WIDTH 128
#define SAVE_THUMBNAIL_HEIGHT 112
/* The encoded thumbnail has to fit the 0x1000 bytes of the image. */
#define SAVE_THUMBNAIL_BYTES 0x1000

/* The frame read back for the reduced copy, and the reduced copy, which stays registered as the area the encoder
 * reads. */
#define SAVE_FRAME_WIDTH 512
#define SAVE_FRAME_HEIGHT 448
static unsigned char saveThumbnailFrame[SAVE_FRAME_WIDTH * SAVE_FRAME_HEIGHT * 4];
static unsigned char saveThumbnailCopy[SAVE_THUMBNAIL_WIDTH * SAVE_THUMBNAIL_HEIGHT * 4];

/* The texel of the frame at (x, y), clamped to its edges. */
static const unsigned char *saveFrameTexel(int x, int y) {
    if (x < 0) {
        x = 0;
    } else if (x >= SAVE_FRAME_WIDTH) {
        x = SAVE_FRAME_WIDTH - 1;
    }
    if (y < 0) {
        y = 0;
    } else if (y >= SAVE_FRAME_HEIGHT) {
        y = SAVE_FRAME_HEIGHT - 1;
    }
    return saveThumbnailFrame + ((size_t)y * SAVE_FRAME_WIDTH + x) * 4;
}

/*
 * Makes the reduced copy of the screen the thumbnail is encoded from, and registers it as the area of picture memory at
 * SAVE_THUMBNAIL_AREA_BASE that the encoder reads (x3_picture_area_set).
 *
 * The original drew the draw buffer as one sprite with bilinear filtering from (-0.5, -0.5625) to (127.5, 111.4375)
 * with texels (0, 0) to (512, 448), so the 128 x 112 rectangle at the origin of that area held the 512 x 448 frame
 * reduced. The reduction is computed here from the last finished frame with the same filter: each pixel is the bilinear
 * mix of the four texels around the place the sprite's texture fell at its centre. An unreadable frame gives a black
 * thumbnail.
 */
static void saveThumbnailMakeCopy(void) {
    int x;
    int y;
    int channel;

    memset(saveThumbnailCopy, 0, sizeof(saveThumbnailCopy));
    if (x3_picture_read(0, 0, 0, SAVE_FRAME_WIDTH, SAVE_FRAME_HEIGHT, saveThumbnailFrame) == 0) {
        for (y = 0; y < SAVE_THUMBNAIL_HEIGHT; y++) {
            /* The texel position at the pixel's sample point, less half a texel to the texel centres. */
            float v = (y + 0.5625f) * SAVE_FRAME_HEIGHT / (float)SAVE_THUMBNAIL_HEIGHT - 0.5f;
            int v0 = (int)(v + 1.0f) - 1;
            float fv = v - (float)v0;

            for (x = 0; x < SAVE_THUMBNAIL_WIDTH; x++) {
                float u = (x + 0.5f) * SAVE_FRAME_WIDTH / (float)SAVE_THUMBNAIL_WIDTH - 0.5f;
                int u0 = (int)(u + 1.0f) - 1;
                float fu = u - (float)u0;
                const unsigned char *a = saveFrameTexel(u0, v0);
                const unsigned char *b = saveFrameTexel(u0 + 1, v0);
                const unsigned char *c = saveFrameTexel(u0, v0 + 1);
                const unsigned char *d = saveFrameTexel(u0 + 1, v0 + 1);

                for (channel = 0; channel < 4; channel++) {
                    float top = a[channel] + (b[channel] - a[channel]) * fu;
                    float bottom = c[channel] + (d[channel] - c[channel]) * fu;

                    saveThumbnailCopy[(y * SAVE_THUMBNAIL_WIDTH + x) * 4 + channel] =
                        (unsigned char)zgs_console_to_uint(top + (bottom - top) * fv + 0.5f);
                }
            }
        }
    }
    x3_picture_area_set(SAVE_THUMBNAIL_AREA_BASE, saveThumbnailCopy, SAVE_THUMBNAIL_WIDTH, SAVE_THUMBNAIL_HEIGHT);
}

/* Encodes the save icon (the 128 x 112 picture of the frame) into jpegBuffer at the given quality (10 when quality is
 * 0 or less). Returns the encoded size. */
int x3_saveThumbnailEncode(int quality, unsigned char *jpegBuffer) {
    JpegEncodeRequest encodeRequest;

    saveThumbnailMakeCopy();
    memset(&encodeRequest, 0, sizeof(encodeRequest));
    encodeRequest.outputBuffer = jpegBuffer;
    encodeRequest.frameBufferBase = SAVE_THUMBNAIL_AREA_BASE;
    encodeRequest.frameBufferWidth = SAVE_THUMBNAIL_AREA_WIDTH;
    encodeRequest.width = SAVE_THUMBNAIL_WIDTH;
    encodeRequest.height = SAVE_THUMBNAIL_HEIGHT;
    encodeRequest.originX = 0;
    encodeRequest.originY = 0;
    if (quality <= 0) {
        encodeRequest.luminanceQuality = 10;
        encodeRequest.chrominanceQuality = 10;
    } else {
        encodeRequest.luminanceQuality = quality;
        encodeRequest.chrominanceQuality = quality;
    }
    encodeRequest.samplingMode = JPEG_SAMPLING_444;
    x3_xglJpegEncode(&encodeRequest);
    return encodeRequest.outputSize;
}

/* Screen x to the units of the font queue's sprites: x * 16 plus the 0x7000 origin. */
static inline int gsPrimitiveX(int x) {
    x <<= 4;
    x += 0x7000;
    return x;
}

/* Screen y to the units of the font queue's sprites: y * 16 plus the 0x7200 origin. */
static inline int gsPrimitiveY(int y) {
    y <<= 4;
    y += 0x7200;
    return y;
}

/* Tracks which save-thumbnail buffers have already been uploaded to their ZrImage since last decode. */
#define SAVE_ICON_CACHE_SLOTS 16

typedef struct SaveIconCacheEntry {
    const void *buffer;
    ZrImage *image;
    uint64_t generation;
} SaveIconCacheEntry;

static SaveIconCacheEntry saveIconCache[SAVE_ICON_CACHE_SLOTS];
static int saveIconCacheNext;

static void saveIconCacheInvalidate(const void *buffer) {
    int i;

    for (i = 0; i < SAVE_ICON_CACHE_SLOTS; i++) {
        if (saveIconCache[i].buffer == buffer) {
            saveIconCache[i].buffer = 0;
            saveIconCache[i].image = 0;
            saveIconCache[i].generation = 0;
        }
    }
}

static int saveIconCacheIsUploaded(const void *buffer, ZrImage *image, uint64_t generation) {
    int i;

    if (generation == 0) {
        return 0;
    }
    for (i = 0; i < SAVE_ICON_CACHE_SLOTS; i++) {
        if (saveIconCache[i].buffer == buffer && saveIconCache[i].image == image &&
            saveIconCache[i].generation == generation) {
            return 1;
        }
    }
    return 0;
}

static void saveIconCacheRecord(const void *buffer, ZrImage *image, uint64_t generation) {
    int i;

    for (i = 0; i < SAVE_ICON_CACHE_SLOTS; i++) {
        if (saveIconCache[i].buffer == buffer || saveIconCache[i].buffer == 0) {
            saveIconCache[i].buffer = buffer;
            saveIconCache[i].image = image;
            saveIconCache[i].generation = generation;
            return;
        }
    }
    saveIconCache[saveIconCacheNext].buffer = buffer;
    saveIconCache[saveIconCacheNext].image = image;
    saveIconCache[saveIconCacheNext].generation = generation;
    saveIconCacheNext = (saveIconCacheNext + 1) % SAVE_ICON_CACHE_SLOTS;
}

/* Draws the 128 x 112 save-icon sprite of pictureData (decoded pixels of 32 bits) at (screenX, screenY), 80 x 70
 * pixels large: first a black sprite of the fade alpha behind it, then the picture as one bilinearly filtered, clamped
 * sprite blended by the fixed fade alpha (equivalent to the original's destination-alpha blend without a full-screen
 * GPU capture or per-slot font flush). */
void x3_saveScreenDrawIcon(int screenX, int screenY, void *pictureData, unsigned char alpha) {
    ZrFrame *frame;
    ZrImage *image;
    ZrState state;
    X3DrawVertex corners[2];
    int width = SAVE_THUMBNAIL_WIDTH;
    int height = SAVE_THUMBNAIL_HEIGHT;
    int x0;
    int y0;

    x3_fontQueueColorState((int)((unsigned int)alpha << 24));
    x3_fontQueueSprite((gsPrimitiveX(screenX) - 0x28) & 0xFFF8, (gsPrimitiveY(screenY) - 0x28) & 0xFFF8,
                       (gsPrimitiveX(screenX) + 0x518) & 0xFFF8, (gsPrimitiveY(screenY) + 0x478) & 0xFFF8);
    x3_fontQueueColorState((int)(((unsigned int)alpha << 24) | 0x808080u));
    frame = x3_frame_current();
    if (frame == 0 || pictureData == 0) {
        return;
    }
    /* PORT: above the original resolution, the save's sharper picture where it has one (x3_save_picture.h). */
    image = zgs_save_picture_image(x3_save_picture_game(), pictureData, &width, &height);
    if (image == 0) {
        uint64_t generation;

        width = SAVE_THUMBNAIL_WIDTH;
        height = SAVE_THUMBNAIL_HEIGHT;
        image = x3_picture_image(pictureData, SAVE_THUMBNAIL_WIDTH, SAVE_THUMBNAIL_HEIGHT);
        if (image == 0) {
            return;
        }
        generation = x3_picture_image_generation(pictureData);
        if (!saveIconCacheIsUploaded(pictureData, image, generation)) {
            zr_image_update(image, pictureData);
            saveIconCacheRecord(pictureData, image, generation);
        }
    }
    {
        const int scaledAlpha = x3_xglFontScaleAlpha(alpha);

        if (scaledAlpha <= 0) {
            return;
        }
        x0 = X3_DRAW_X(gsPrimitiveX(screenX));
        y0 = X3_DRAW_Y(gsPrimitiveY(screenY));
        x3_draw_state(&state);
        x3_draw_test(&state, 0, 0, 0, 0, 0, 0, 1, 1);
        x3_draw_depth_write(&state, 0);
        if (scaledAlpha >= 0x80) {
            x3_draw_blend(&state, 0, 0, 0, 0, 0);
        } else {
            x3_draw_blend(&state, 0, 1, 2, 1, scaledAlpha);
        }
    }
    x3_draw_filter(&state, 1);
    state.color_mask = ZR_WRITE_RGB;
    state.clamp_u = 1;
    state.clamp_v = 1;
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = image;
    state.texture_alpha = 0;
    state.texture_function = ZR_TFX_MODULATE;
    memset(corners, 0, sizeof(corners));
    corners[0].x = x0;
    corners[0].y = y0;
    corners[1].x = x0 + 0x500;
    corners[1].y = y0 + 0x460;
    corners[1].u = width << 4;
    corners[1].v = height << 4;
    corners[0].rgba = corners[1].rgba = ((unsigned int)alpha << 24) | 0x808080u;
    x3_frame_layer_begin(ZR_LAYER_INTERFACE);
    x3_draw_primitives(&state, X3_DRAW_SPRITES, corners, 2, width, height);
    x3_frame_layer_end();
}

/* Decodes the thumbnail JPEG stored at +0x58 of the save image saveImage into the slot buffer decodedDestination (128 x
 * 112 pixels of 32 bits), and hands the picture beside it to the sharper picture of the slot storeSlot of the save
 * store (x3_save_picture.h). */
void x3_saveThumbnailDecode(unsigned char *decodedDestination, SaveImage *saveImage, int storeSlot) {
    JpegDecodeControl decode;

    memset(&decode, 0, sizeof(decode));
    decode.jpegBytes = saveImage->thumbnail;
    decode.decodedBuffer = decodedDestination;
    x3_xglJpegDecode(&decode);
    saveIconCacheInvalidate(decodedDestination);
    zgs_save_picture_load(x3_save_picture_game(), decodedDestination, storeSlot, saveImage->thumbnail);
}

/* PORT: fills the autosave row's record and thumbnail from the autosave slot (port/x3_autosave.c): an image read and
 * checked by its checksum, a damaged one, or none yet. The image is kept for the load. */
static void save_auto_record_load(void) {
    int state;

    if (!saveAutoShown) {
        return;
    }
    x3_autosave_entry_texts(saveAutoLabel, saveAutoEmpty, saveAutoLocked, (int)sizeof(saveAutoLabel));
    saveAutoAge[0] = 0;
    memset(&saveAutoRecord, 0, sizeof(saveAutoRecord));
    state = x3_autosave_slot_state(0);
    if (state == ZSV_SLOT_ABSENT) {
        saveAutoRecord.fileState = 1;
        return;
    }
    if (state != ZSV_SLOT_VALID || x3_autosave_read(&saveAutoImage, (unsigned)sizeof(saveAutoImage)) != Z_OK) {
        saveAutoRecord.fileState = 4;
        return;
    }
    if (!saveScreenFillRecord(&saveAutoRecord, &saveAutoImage)) {
        return;
    }
    x3_saveThumbnailDecode(saveAutoThumb, &saveAutoImage, ZSV_SLOT_AUTOSAVE);
    saveAutoRecord.pictureState = 2;
    x3_autosave_age_text(saveAutoAge, (int)sizeof(saveAutoAge));
}

/* Returns 1 when fileIndex is one of the five file indexes that start at fileTable.scrollLimit - cursorRow + 49 (mod
 * row count). */
int x3_saveScreenFileInWindow(s32 fileIndex) {
    s32 rowCount = SAVE_ROW_COUNT;
    s32 targetRow = save_slot_row(fileIndex);
    s32 windowRow;
    s32 i;

    windowRow = x3_gSaveScreen->fileTable.cursor - x3_gSaveScreen->cursorRow + rowCount - 1;
    for (i = 0; i < 5; i++) {
        windowRow %= rowCount;
        if (targetRow == windowRow) {
            return 1;
        }
        windowRow++;
    }
    return 0;
}

/* Starts loading file fileIndex of the card into slot: the slot's previous file loses its pictureState, the file's
 * picture buffer is cleared and an xglMcRequest read (command 4) fills it. */
void x3_saveScreenStartSlotLoad(s32 loadSlot, s32 fileIndex) {
    McFileRequest cardRequest;
    s32 pictureSize;

    if (x3_gSaveScreen->cardReadPending == 0) {
        if (x3_gSaveScreen->slots.fileStatusBytes[loadSlot] == 2) {
            x3_gSaveScreen->fileList.fileEntries[x3_gSaveScreen->slots.fileIndexes[loadSlot]].pictureState = 0;
        }
        pictureSize = sizeof(SaveImage);
        x3_gSaveScreen->slots.fileStatusBytes[loadSlot] = 1;
        x3_gSaveScreen->slots.fileIndexes[loadSlot] = fileIndex;
        x3_gSaveScreen->fileList.fileEntries[fileIndex].thumbnailSlot = loadSlot;
        x3_gSaveScreen->fileList.fileEntries[fileIndex].pictureState = 1;
        memset(&x3_gSaveScreen->picture, 0, pictureSize);
        cardRequest.saveNumber = fileIndex;
        cardRequest.contentsSize = pictureSize;
        cardRequest.bufferAddress = &x3_gSaveScreen->picture;
        cardRequest.callback = 0;
        x3_xglMcRequest(x3_gSaveScreen->port, 4, &cardRequest, x3_gSaveScreen->scanBuffer);
        x3_gSaveScreen->loadingSlot = loadSlot;
        x3_gSaveScreen->cardReadPending = 1;
    }
}

/* Finishes the card read of the loading slot: marks the slot loaded (status 2), then decodes the file's header
 * (saveScreenLoadFileRecord, only for fileState 5) and its thumbnail, unless that header read fails. */
void x3_saveScreenFinishSlotLoad(void) {
    signed char slotIndex;
    s32 fileIndex;

    if (x3_gSaveScreen->fileList.portResult[x3_gSaveScreen->port] == 255) {
        return;
    }
    slotIndex = (signed char)x3_gSaveScreen->loadingSlot;
    fileIndex = x3_gSaveScreen->slots.fileIndexes[slotIndex];
    x3_gSaveScreen->slots.fileStatusBytes[slotIndex] = 2;
    x3_gSaveScreen->fileList.fileEntries[fileIndex].pictureState = 2;
    if (!(x3_gSaveScreen->fileList.fileEntries[fileIndex].fileState == 5 &&
          x3_saveScreenLoadFileRecord(fileIndex, &x3_gSaveScreen->picture) == 0)) {
        x3_saveThumbnailDecode(x3_gSaveScreen->thumbnails[slotIndex], &x3_gSaveScreen->picture, fileIndex);
    }
    x3_gSaveScreen->cardReadPending = 0;
}

/* Loads fileIndex into the first slot that is empty or holds a file outside the window (saveScreenFileInWindow). */
void x3_saveScreenLoadFileIntoFreeSlot(s32 fileIndex) {
    s32 i;

    for (i = 0; i < 5; i++) {
        if (x3_gSaveScreen->slots.fileStatusBytes[i] == 0 ||
            (x3_gSaveScreen->slots.fileStatusBytes[i] == 2 &&
             !x3_saveScreenFileInWindow(x3_gSaveScreen->slots.fileIndexes[i]))) {
            x3_saveScreenStartSlotLoad(i, fileIndex);
            return;
        }
    }
}

/* The five files around the cursor whose pictures are loaded, as offsets from the window start. */
signed char x3_gSaveWindowOffsets[5] = {0, 1, 2, -1, 3};

/* Once no card read is pending, starts the load of every file of the five-file window that is marked 2 or 5 and
 * not loaded yet. */
void x3_saveScreenStartPendingLoads(void) {
    s32 rowCount = SAVE_ROW_COUNT;
    s32 windowStart;
    s32 i;
    s32 rowIndex;
    s32 fileIndex;
    McFileEntry *fileEntryFlags;

    if (x3_gSaveScreen->cardReadPending != 0) {
        x3_saveScreenFinishSlotLoad();
    }
    if (x3_gSaveScreen->cardReadPending != 0) {
        return;
    }
    windowStart = x3_gSaveScreen->fileTable.cursor - x3_gSaveScreen->cursorRow + rowCount;
    windowStart %= rowCount;
    for (i = 0; i < 5; i++) {
        rowIndex = (windowStart + x3_gSaveWindowOffsets[i] + rowCount) % rowCount;
        if (save_row_is_auto(rowIndex)) {
            continue;
        }
        fileIndex = save_row_slot(rowIndex);
        fileEntryFlags = &x3_gSaveScreen->fileList.fileEntries[fileIndex];
        if ((fileEntryFlags->fileState == 2 || fileEntryFlags->fileState == 5) && fileEntryFlags->pictureState == 0) {
            x3_saveScreenLoadFileIntoFreeSlot(fileIndex);
        }
    }
}

extern s16 x3_gGameBootMode;
void x3_dataModeSaveAnswerSet(s32 index);
void x3_saveScreenFileListUpdate(s32 setup);

/* The first menu of the screen. PORT: there is one save folder and no choice between two memory card slots, so the
 * menu of the two slots and Cancel is gone. The first turn here, once the folder answers, takes it as the first slot
 * as Circle on its row did and goes to the list of the files. Any return to this menu (after an error sheet) leaves
 * the screen, as Cancel did. Cancel and Triangle leave at once, and in boot mode 2 they answer the data mode. */
void x3_saveScreenPortMenuUpdate(s32 setup) {
    if (setup != 0) {
        x3_keyGuideClearEntries();
        x3_keyGuideAddEntry(0x20, x3_messageTextGet(0x1E));
        x3_keyGuideCommit();
        x3_saveScreenSetMessage(0);
        x3_gSaveScreen->messagePending = 0;
        return;
    }
    if (x3_gSaveScreen->portAsked == 0) {
        u16 cardResult = x3_gSaveScreen->fileList.portResult[0];

        if (cardResult == 1 || cardResult == 2) {
            x3_gSaveScreen->portAsked = 1;
            x3_gSaveScreen->port = 0;
            x3_saveScreenSetMenuAndDraw(x3_saveScreenFileListUpdate, x3_saveScreenDrawMenu);
            return;
        }
    }
    if (x3_gSaveScreen->portAsked != 0 || (x3_menuPadStatusGet()->pressed & 0x50)) {
        if (x3_gGameBootMode == 2) {
            if (x3_menuPadStatusGet()->pressed & 0x40) {
                x3_seVoiceStartDefault(2);
                x3_dataModeSaveAnswerSet(2);
            } else {
                x3_seVoiceStartDefault(7);
                x3_dataModeSaveAnswerSet(1);
            }
            x3_gSaveScreen->displayState = 1;
        } else {
            x3_saveScreenSetMenuAndDraw(0, 0);
        }
    }
}

void x3_xglFontPrintTitle(void);
void x3_xglFontPrintShadowEffect(s32 a, s32 b, s32 c);
void x3_xglFontSetColor(s32 red, s32 green, s32 blue);

/* PORT: the original drew here the panel of the memory card slots and Cancel, with the selected slot lit while its
 * directory was read. The saves are in one folder, so the panel is gone (x3_saveScreenPortMenuUpdate). */
void x3_saveScreenDrawMenu(u8 alpha) {
    (void)alpha;
}

void x3_saveScreenSetRequestFlag(void);
void x3_menuFrameStep(void);

void x3_saveScreenClearRecords(void);

void x3_saveScreenMenuStep(s32 setup);
void x3_saveScreenDrawFileList(u8 alpha);

/* Save-file list screen. setup starts the card directory read (command 2) and builds the file table; otherwise
 * the uiState machine reads the free space, then counts the saved files and grants the file entries. */
void x3_saveScreenFileListUpdate(s32 setup) {
    McFileRequest cardRequest;
    s32 i;
    s32 fileIndex;
    s32 grantedCount;
    PagedTable *fileMenu;

    if (setup != 0) {
        x3_gSaveScreen->uiState = 0;
        x3_saveScreenSetMessage(x3_saveScreenFormatText(x3_messageTextGet(0x291), x3_gSaveScreen->port + 1, 0));
        x3_saveScreenSetMessageText(x3_messageTextGet(0x28C));
        x3_keyGuideSetStandard(0, 0);
        x3_gSaveScreen->cardBusy = 0;
        x3_mcFileListScrollInit(&x3_gSaveScreen->fileList, 0xC6, 4);
        x3_mcFileListScrollAdd(&x3_gSaveScreen->fileList, x3_gSaveScreen->fileList.scrollLimit);
        fileMenu = &x3_gSaveScreen->fileTable;
        x3_pagedTableSetPageSizes(fileMenu, 3, 0);
        for (i = 0; i < SAVE_ROW_COUNT; i++) {
            x3_pagedTableAppend(fileMenu, (void *)(intptr_t)i, 2);
        }
        fileMenu->flags |= 0x16;
        x3_gSaveScreen->cursorRow = 0;
        x3_gSaveScreen->ringAlpha[0] = -0x80;
        x3_gSaveScreen->ringAlpha[1] = 0;
        x3_gSaveScreen->ringAlpha[2] = 0;
        saveAutoChosen = 0;
        x3_saveScreenClearRecords();
        x3_xglMcReset();
        cardRequest.saveNumber = -1;
        cardRequest.bufferAddress = x3_gSaveScreen;
        cardRequest.contentsSize = 0;
        cardRequest.callback = 0;
        x3_xglMcRequest(x3_gSaveScreen->port, 2, &cardRequest, x3_gSaveScreen->scanBuffer);
        return;
    }
    switch (x3_gSaveScreen->uiState) {
    case 0:
        if (x3_gSaveScreen->fileList.portResult[x3_gSaveScreen->port] != 0xFF) {
            s32 startSlot;
            s32 startRow;

            x3_gSaveScreen->fileCount = 0;
            for (fileIndex = 0; fileIndex < 50; fileIndex++) {
                if (x3_gSaveScreen->fileUsed[fileIndex] != 0) {
                    x3_gSaveScreen->fileList.fileEntries[fileIndex].fileState = 5;
                    x3_gSaveScreen->fileCount++;
                }
            }
            save_auto_record_load();
            x3_gSaveScreen->lastFile = x3_gSaveScreen->lastSavedFile;
            if (x3_gSaveGameHeader.port != x3_gSaveScreen->port) {
                x3_gSaveGameHeader.fileIndex = -1;
            }
            if (x3_gSaveGameHeader.fileIndex == 0xFF) {
                startSlot = (u16)x3_gSaveScreen->lastFile;
            } else {
                startSlot = x3_gSaveGameHeader.fileIndex;
            }
            startRow = save_slot_row(startSlot);
            /* PORT: the load screen opens on the autosave row when it is the newest save. */
            if (saveAutoShown && x3_gSaveScreen->mode != 0 && x3_autosave_newer_than(startSlot)) {
                startRow = 0;
            }
            x3_pagedTableSeek(&x3_gSaveScreen->fileTable, startRow);
            if (saveAutoShown && startRow == 1) {
                x3_gSaveScreen->cursorRow = 1;
                x3_gSaveScreen->ringAlpha[0] = 0;
                x3_gSaveScreen->ringAlpha[1] = -0x80;
                x3_gSaveScreen->ringAlpha[2] = 0;
            }
            x3_gSaveScreen->uiState = 1;
        }
        break;
    case 1:
        x3_xglMcRequest(x3_gSaveScreen->port, 1, 0, &x3_gSaveScreen->fileList.freeSize);
        x3_gSaveScreen->uiState = 10;
        break;
    case 10:
        if (x3_gSaveScreen->fileList.portResult[x3_gSaveScreen->port] != 0xFF) {
            if (x3_gSaveScreen->fileList.portResult[x3_gSaveScreen->port] == 2) {
                x3_gSaveScreen->fileList.freeSize = 0x2000;
            }
            x3_gSaveScreen->uiState = 11;
        }
        break;
    default: x3_gSaveScreen->uiState++; break;
    case 16:
        grantedCount = x3_saveScreenGrantFileStates();
        x3_gSaveScreen->cardBusy = 0;
        if (x3_gSaveScreen->fileCount == 0 && grantedCount == 0 && x3_gSaveScreen->mode == 0) {
            x3_saveScreenShowSheet(x3_saveScreenFormatText(x3_messageTextGet(0x28D), 0x5F, 0), 1,
                                   x3_saveScreenPortMenuUpdate, x3_saveScreenDrawMenu);
            return;
        }
        x3_gSaveScreen->fileList.scroll = x3_gSaveScreen->fileList.fadeBase = x3_gSaveScreen->fileList.scrollTarget =
            (x3_gSaveScreen->fileTable.cursor - x3_gSaveScreen->cursorRow) * 0x670 - 0x3F0;
        x3_saveScreenSetMenuAndDraw(x3_saveScreenMenuStep, x3_saveScreenDrawFileList);
        break;
    }
    x3_mcFileListScrollStep(&x3_gSaveScreen->fileList, 1);
}

void x3_saveScreenLoadState(s32 setup);
void x3_saveScreenSaveState(s32 setup);

typedef struct SaveScreenRef {
    struct McScreen *screen;
} SaveScreenRef;

/* Reads gSaveScreen through a struct view: the plain global read compiles differently. */
static inline struct McScreen *saveScreen(void) {
    return ((SaveScreenRef *)&x3_gSaveScreen)->screen;
}

/* Save screen step. setup != 0 enters the screen. Otherwise the cursor moves over
   the file list with the up and down pad state, the three cursor rings fade, and
   the chosen file starts its message and its load or save screen. */
void x3_saveScreenMenuStep(s32 setup) {
    s32 ringIndex;
    s32 rowCount;
    s32 lastRow;
    PagedTable *fileTable;

    if (setup != 0) {
        x3_saveScreenSetMessage(x3_messageTextGet(saveScreen()->mode + 0x292));
        x3_saveScreenSetMessageText(x3_messageTextGet(0x28C));
        x3_keyGuideSetStandard(7, 0);
        x3_saveScreenStepFlagB();
        x3_saveScreenSetFormattedMessage(x3_messageTextGet(saveScreen()->mode + 0x25D), saveScreen()->port + 1);
        saveScreen()->fileList.scroll = saveScreen()->fileList.scrollTarget = saveScreen()->fileList.fadeBase;
        return;
    }
    rowCount = SAVE_ROW_COUNT;
    lastRow = rowCount - 1;
    fileTable = &saveScreen()->fileTable;
    x3_pagedTableAnimateSlots(fileTable);
    if ((x3_menuPadStatusGet()->repeated & 0x1000) && !(x3_menuPadStatusGet()->held & 0x4000) &&
        (fileTable->cursor != 0 || (x3_menuPadStatusGet()->pressed & 0x1000))) {
        x3_pagedTableMoveCursor(fileTable, -1);
        if (saveScreen()->cursorRow > 0) {
            saveScreen()->cursorRow--;
        } else {
            saveScreen()->fileList.fadeBase -= 0x670;
        }
        fileTable->firstVisible = (fileTable->cursor - saveScreen()->cursorRow + rowCount) % rowCount;
        if (fileTable->cursor == lastRow) {
            saveScreen()->fileList.scroll += rowCount * 0x670;
            saveScreen()->fileList.scrollTarget += rowCount * 0x670;
            saveScreen()->fileList.fadeBase += rowCount * 0x670;
        }
        x3_seVoiceStartDefault(1);
    }
    if ((x3_menuPadStatusGet()->repeated & 0x4000) && !(x3_menuPadStatusGet()->held & 0x1000) &&
        (fileTable->cursor != lastRow || (x3_menuPadStatusGet()->pressed & 0x4000))) {
        x3_pagedTableMoveCursor(fileTable, 1);
        if (saveScreen()->cursorRow < 2) {
            saveScreen()->cursorRow++;
        } else {
            saveScreen()->fileList.fadeBase += 0x670;
        }
        fileTable->firstVisible = (fileTable->cursor - saveScreen()->cursorRow + rowCount) % rowCount;
        if (fileTable->cursor == 0) {
            saveScreen()->fileList.scroll -= rowCount * 0x670;
            saveScreen()->fileList.scrollTarget -= rowCount * 0x670;
            saveScreen()->fileList.fadeBase -= rowCount * 0x670;
        }
        x3_seVoiceStartDefault(1);
    }
    for (ringIndex = 0; ringIndex < 3; ringIndex++) {
        u8 alphaBefore = saveScreen()->ringAlpha[ringIndex];

        if (saveScreen()->cursorRow == ringIndex) {
            if (saveScreen()->ringAlpha[ringIndex] < 0x80) {
                saveScreen()->ringAlpha[ringIndex] += (u8)x3_gVsyncsPerFrame * 16;
            }
        } else if (saveScreen()->ringAlpha[ringIndex] > 0) {
            saveScreen()->ringAlpha[ringIndex] -= (u8)x3_gVsyncsPerFrame * 16;
        }
        x3_StepShownMoved(&saveScreen()->ringAlpha[ringIndex], X3_STEP_SHOWN_BYTE, &alphaBefore);
    }
    x3_saveScreenStartPendingLoads();
    if (x3_menuPadConfirmPressed() && (saveScreen()->mode != 0 || saveScreen()->fileImageReady != 0)) {
        saveScreen()->levelIndex[0] = saveScreen()->fileTable.cursor;
        if (save_row_is_auto(saveScreen()->levelIndex[0]) && saveScreen()->mode == 0) {
            /* PORT: the autosave row is only loaded from: show the locked sheet, as for an unusable slot. */
            x3_seVoiceStartDefault(3);
            x3_saveScreenShowSheet((const char *)saveAutoLocked, 1, x3_saveScreenMenuStep, x3_saveScreenDrawFileList);
            x3_saveScreenBeginLevelFade();
        } else {
            switch (save_row_record(saveScreen()->levelIndex[0])->fileState) {
            case 0:
            case 5:
            default: x3_seVoiceStartDefault(3); break;
            case 1:
                if (saveScreen()->mode != 0) {
                    x3_seVoiceStartDefault(3);
                    x3_saveScreenShowSheet(save_row_is_auto(saveScreen()->levelIndex[0]) ? (const char *)saveAutoEmpty
                                                                                         : x3_messageTextGet(0x29F),
                                           1, x3_saveScreenMenuStep, x3_saveScreenDrawFileList);
                    x3_saveScreenBeginLevelFade();
                    break;
                }
            case 2:
                x3_seVoiceStartDefault(2);
                x3_saveScreenSetDraw(0);
                x3_saveScreenBeginLevelFade();
                if (save_row_record(saveScreen()->levelIndex[0])->fileState == 1) {
                    x3_saveScreenSetMessage(
                        x3_saveScreenFormatText(x3_messageTextGet(0x294), saveScreen()->port + 1, 0));
                } else {
                    x3_saveScreenSetMessage(x3_saveScreenFormatText(x3_messageTextGet(saveScreen()->mode + 0x295),
                                                                    saveScreen()->port + 1, 0));
                }
                x3_saveScreenStartGauge(x3_messageTextGet(saveScreen()->mode + 0x26F), saveScreen()->mode == 0,
                                        saveScreen()->mode != 0 ? x3_saveScreenLoadState : x3_saveScreenSaveState, 0);
                break;
            case 3:
                x3_seVoiceStartDefault(3);
                if (saveScreen()->mode != 0) {
                    x3_saveScreenShowSheet(x3_messageTextGet(0x29F), 1, x3_saveScreenMenuStep,
                                           x3_saveScreenDrawFileList);
                    x3_saveScreenBeginLevelFade();
                } else {
                    x3_saveScreenShowSheet(x3_saveScreenFormatText(x3_messageTextGet(0x28D), 0x5F, 0), 1,
                                           x3_saveScreenMenuStep, x3_saveScreenDrawFileList);
                    x3_saveScreenBeginLevelFade();
                }
                break;
            case 4:
                x3_seVoiceStartDefault(3);
                x3_saveScreenShowSheet(x3_messageTextGet(saveScreen()->mode + 0x29D), 1, x3_saveScreenMenuStep,
                                       x3_saveScreenDrawFileList);
                x3_saveScreenBeginLevelFade();
                break;
            }
        }
    } else if (x3_menuPadCancelPressed() && saveScreen()->cardReadPending == 0) {
        x3_seVoiceStartDefault(8);
        x3_saveScreenSetMenuAndDraw(x3_saveScreenPortMenuUpdate, x3_saveScreenDrawMenu);
    } else if ((x3_menuPadStatusGet()->pressed & 0x10) && saveScreen()->cardReadPending == 0) {
        x3_saveScreenSetMenuAndDraw(0, 0);
    }
}

/* Draws one column of the save file list. packedGlyphs holds the glyph index above
   bit 8 and the glyph count in its low byte (the register is reused after the first sprite).
   The glyph kinds are the message ids from firstTextId on. */
void x3_saveScreenDrawGlyphColumn(s32 column, s32 firstTextId, s32 packedGlyphs, s32 colour) {
    s32 drawn;
    s32 cellPosition;
    s32 cellX;
    char *lineText;
    s32 glyphIndex;
    u8 alpha;

    drawn = 0;
    glyphIndex = packedGlyphs >> 8;
    alpha = colour >> 24;
    x3_fontQueueColorState(alpha << 24);
    x3_fontQueueSprite(29480, (((column + 1848) << 4) + 8) & 0xfff8, 30824, (((column + 1922) << 4) + 8) & 0xfff8);
    packedGlyphs &= 0xff;
    x3_fontQueueColorState(((u64)alpha << 24) | 0x404040);
    x3_fontQueueSprite(29512, (((column + 1850) << 4) + 8) & 0xfff8, 30792, (((column + 1920) << 4) + 8) & 0xfff8);
    x3_fontQueueColorState(colour);
    column = column - packedGlyphs * 8 + 64;
    if (packedGlyphs != 0) {
        cellPosition = column * 16 + 29176;
        do {
            cellX = cellPosition & 0xffff;
            cellPosition += 256;
            lineText = x3_messageTextGet(firstTextId + drawn);
            drawn++;
            x3_xglFontDrawRightAlignedHalfCell(30152, cellX, lineText, glyphIndex);
        } while (drawn < packedGlyphs);
    }
}

/* Fade product alpha * scale shifted down by 7, so a scale of 128 is full strength. */
static inline unsigned long long alphaMul(s32 scale, s32 alpha) {
    return (unsigned long long)(alpha * scale) >> 7;
}

void x3_saveScreenDrawFileRow(s32 fileIndex, s32 row, u8 alpha);

/* Draws one save file row: the frame, the file number and the details of the file
   state (record->fileState). row is the screen row, alpha the fade. */
void x3_saveScreenDrawFileRow(s32 fileIndex, s32 row, u8 alpha) {
    FontRect rect;
    char numberText[16];
    int isAuto = save_row_is_auto(fileIndex);
    McFileEntry *record = save_row_record(fileIndex);
    unsigned long long shade = (unsigned long long)alphaMul(alpha, 115) << 24;
    u16 rowY = ((row + 0x71F) << 4) + 8;
    u32 playSeconds;

    rect.left = 0x7288;
    rect.top = rowY;
    rect.right = 0x8D78;
    rect.bottom = rowY + 0x670;
    x3_fontQueueColorState(shade | 0x221E1D);
    x3_xglFontDrawBoxBlend(&rect, 2, 0, 0);
    if (isAuto) {
        /* PORT: the autosave row's amber frame, matching Episode II's autosave row. */
        u32 borderColour = ((u32)alpha << 24) | 0x104C80u;
        x3_fontQueueBevelFrame(&rect, 2, (int)borderColour, (int)borderColour);
    }
    rect.left = 0x72C8;
    rect.top = rowY + 0x40;
    rect.right = rect.left + 0x1A80;
    rect.bottom = rect.top + 0x120;
    if (isAuto) {
        x3_fontQueueRectTwoColors(&rect, ((u32)alpha << 24) | 0x103452u, 0x103452u, 0x101);
        x3_fontQueueColorState((int)(((u32)alpha << 24) | 0x186880u));
    } else {
        x3_fontQueueRectTwoColors(&rect, ((unsigned long long)alpha << 24) | 0x3A2827, 0x3A2827, 0x101);
        x3_fontQueueColorState(((unsigned long long)alpha << 24) | 0x804443);
    }
    x3_xglFontDrawCharScaled(0x7348, rowY + 0x60, 42, 16);
    x3_xglFontPrintTitle();
    x3_xglFontPrintAlphaCommand(0x44, 0, alpha);
    x3_xglFontPrintShadowEffect(0, 0, 0);
    x3_xglFontPrintScaleEscape(14);
    if (isAuto) {
        x3_xglFontSetColor(0x80, 0x68, 0x18);
        x3_xglFontPrintIndexed(69, row + 3, (const char *)saveAutoLabel);
        x3_xglFontSetColor(128, 128, 128);
    } else {
        x3_xglFontPrintIndexed(
            69, row + 3, x3_resCmdFormatText(numberText, x3_messageTextGet(609), save_row_slot(fileIndex) + 1, 0));
    }
    switch (record->fileState) {
    case 2:
        x3_xglFontSetColor(90, 91, 172);
        x3_xglFontPrintScaleEscape(13);
        x3_xglFontPrintIndexed(151, row + 3, x3_messageTextGet((u16)record->row + 679));
        x3_fontQueueColorState(((unsigned long long)alpha << 24) | 0x545934);
        x3_xglFontDrawStringScaled(0x7ED8, rowY + 0x70, x3_messageTextGet(60), 13);
        x3_xglFontDrawStringScaled(0x8348, rowY + 0x70, x3_messageTextGet(610), 13);
        x3_xglFontDrawStringScaled(0x8348, rowY + 0x1A0, x3_messageTextGet(87), 13);
        x3_fontQueueColorState(((unsigned long long)alpha << 24) | 0xAC5B5A);
        x3_xglFontDrawDigits(0x8158, rowY + 0x40, (u16)record->rowSecond, 16);
        x3_fontQueueColorState(((unsigned long long)alpha << 24) | 0x626262);
        /* Play time in seconds, clamped to 999:59:59 (0x36EE7F). */
        playSeconds = record->playTime > 0x36EE7F ? 0x36EE7F : record->playTime;
        x3_xglFontDrawDigitsMinTwo(0x8CB8, rowY + 0x40, playSeconds % 60, 16);
        playSeconds /= 60;
        x3_xglFontDrawDigitsMinTwo(0x8AB8, rowY + 0x40, playSeconds % 60, 16);
        playSeconds /= 60;
        x3_xglFontDrawDigits(0x88A8, rowY + 0x40, playSeconds, 16);
        x3_xglFontDrawCharScaled(0x88D8, rowY + 0x50, 58, 16);
        x3_xglFontDrawCharScaled(0x8AE8, rowY + 0x50, 58, 16);
        x3_xglFontDrawDigits(0x8BC8, rowY + 0x160, record->unmodeled04, 16);
        x3_xglFontDrawStringScaled(0x8C08, rowY + 0x180, x3_messageTextGet(92), 16);
        x3_fontQueueColorState(shade | 0x423732);
        x3_fontQueueLine(0x7938, rowY + 0x310, 0x8C38, rowY + 0x310);
        x3_fontQueueLine(0x7938, rowY + 0x470, 0x8C38, rowY + 0x470);
        x3_fontQueueLine(0x7938, rowY + 0x5D0, 0x8C38, rowY + 0x5D0);
        x3_xglFontPrintScaleEscape(16);
        x3_xglFontSetColor(128, 128, 128);
        if (record->textIds[0] != 0) {
            x3_xglFontPrintIndexed(150, row + 49, x3_messageTextGet(record->textIds[0]));
        }
        if (record->textIds[1] != 0) {
            x3_xglFontPrintIndexed(150, row + 71, x3_messageTextGet(record->textIds[1]));
        }
        if ((u8)record->rowFlag != 0) {
            x3_xglFontPrintScaleEscape(14);
            x3_xglFontPrintIndexed(169, row + 26, x3_messageTextGet(642));
        }
        if (isAuto && saveAutoAge[0] != 0) {
            s32 ageX = 150;

            if ((u8)record->rowFlag != 0) {
                s32 ageWidth = (x3_xglFontGetFormattedWidth((const char *)saveAutoAge) * 13) >> 4;
                ageX = 300 - ageWidth;
                if (ageX < 235) {
                    ageX = 235;
                }
            }
            x3_xglFontSetColor(0x80, 0x68, 0x18);
            x3_xglFontPrintScaleEscape(13);
            x3_xglFontPrintIndexed(ageX, row + 26, (const char *)saveAutoAge);
            x3_xglFontSetColor(128, 128, 128);
        }
        if (record->pictureState == 2) {
            x3_saveScreenDrawIcon(53, row + 27,
                                  isAuto ? saveAutoThumb : x3_gSaveScreen->thumbnails[record->thumbnailSlot], alpha);
            x3_xglFontBindAtlas();
        } else {
            x3_saveScreenDrawGlyphColumn(row, 612, 0xC02, ((unsigned long long)alpha << 24) | 0x562E2D);
        }
        break;
    case 1:
        x3_xglFontPrintScaleEscape(16);
        x3_xglFontPrintIndexed(149, row + 50,
                               isAuto ? (const char *)saveAutoEmpty : x3_messageTextGet(x3_gSaveScreen->mode + 618));
        if (isAuto) {
            x3_saveScreenDrawGlyphColumn(row, 0, 0xC00, ((unsigned long long)alpha << 24) | 0x545934);
        } else {
            x3_saveScreenDrawGlyphColumn(row, 611, 0xC01, ((unsigned long long)alpha << 24) | 0x545934);
        }
        break;
    case 3:
        x3_xglFontPrintScaleEscape(16);
        x3_xglFontPrintIndexed(149, row + 50, x3_messageTextGet(x3_gSaveScreen->mode + 620));
        x3_saveScreenDrawGlyphColumn(row, 614, 0xC02, ((unsigned long long)alpha << 24) | 0x562E2D);
        break;
    case 4:
        x3_xglFontPrintScaleEscape(16);
        x3_xglFontPrintIndexed(149, row + 50, x3_messageTextGet(622));
        x3_saveScreenDrawGlyphColumn(row, 616, 0xB02, ((unsigned long long)alpha << 24) | 0x16164A);
        break;
    default: x3_saveScreenDrawGlyphColumn(row, 612, 0xC02, ((unsigned long long)alpha << 24) | 0x562E2D); break;
    }
}

/* Draws the whole save file list (rows at the scroll position), the three cursor
   rings and the two picture frames. alpha is the fade of the screen. */
void x3_saveScreenDrawFileList(u8 alpha) {
    s32 rowY;
    s32 loopIndex;
    s32 scroll;
    s32 fadeBase;
    s32 scrollTarget;
    s32 scrollPosition;
    s32 nextRowY;
    s32 rowFade;
    s32 tableRow;
    ScreenPoint queuePos;
    PagedTable *fileTable = &x3_gSaveScreen->fileTable;

    x3_xglFontSetAlphaScale(alpha);
    /* PORT: a draw run between two logic frames (x3_StepDrawRun) keeps the file list scroll at its shown value. */
    if (!x3_StepDrawRun) {
        s32 scrollBefore;

        x3_StepShownLogical(&x3_gSaveScreen->fileList.scroll);
        scrollBefore = x3_gSaveScreen->fileList.scroll;
        scroll = scrollBefore;
        fadeBase = x3_gSaveScreen->fileList.fadeBase;
        scrollTarget = x3_gSaveScreen->fileList.scrollTarget;
        scrollPosition = scroll + (scroll - scrollTarget + ((fadeBase - scroll) >> 3));
        x3_gSaveScreen->fileList.scroll = scrollPosition;
        x3_gSaveScreen->fileList.scrollTarget = scrollPosition;
        x3_StepShownMoved(&x3_gSaveScreen->fileList.scroll, X3_STEP_SHOWN_INT, &scrollBefore);
        scrollPosition = x3_gSaveScreen->fileList.scroll;
    } else {
        x3_StepShownAgain(&x3_gSaveScreen->fileList.scroll);
        scrollPosition = x3_gSaveScreen->fileList.scroll;
    }
    {
        s32 rowCount = SAVE_ROW_COUNT;

        rowY = -rowCount * 1648 - scrollPosition;
        for (loopIndex = -rowCount; loopIndex < rowCount * 2; loopIndex++) {
            nextRowY = rowY + 1648;
            if ((u32)nextRowY < 8816) {
                if (rowY < 1008) {
                    rowFade = 128 - ((1008 - rowY) >> 3);
                } else if (rowY >= 4305) {
                    rowFade = 128 - ((rowY - 4304) >> 3);
                } else {
                    rowFade = 128;
                }
                tableRow = (loopIndex + rowCount) % rowCount;
                x3_xglFontSetColorScale((u8)(((u32)x3_pagedTableGetSlotByte(fileTable, tableRow) >> 1) + 96));
                if (rowFade > 0) {
                    if (x3_gSaveScreen->fadeStage == 0 || tableRow != x3_gSaveScreen->levelIndex[0]) {
                        x3_saveScreenDrawFileRow(tableRow, rowY >> 4, (u8)rowFade);
                    }
                }
            }
            rowY = nextRowY;
        }
    }
    x3_xglFontSetColorScale(128);
    x3_xglFontResetState();
    queuePos.x = 29320;
    queuePos.y = 30184;
    for (loopIndex = 0; loopIndex < 3; loopIndex++) {
        x3_fontQueueColorState((alphaMul(x3_menuPulseFastGet() / 2 + 64, x3_gSaveScreen->ringAlpha[loopIndex]) << 24) |
                               0x71802F);
        x3_fontDrawPanelFrame(&queuePos, 6896, 1648);
        queuePos.y += 1648;
    }
    x3_xglFontSetColorScale((u8)(x3_menuPulseMidGet() + 64));
    x3_fontQueueColorState(0x80562E2D);
    queuePos.x = 32632;
    queuePos.y = 29896;
    x3_fontDrawRotatedSpriteU143(&queuePos, 0, 272, 272);
    queuePos.y = -30392;
    x3_fontDrawRotatedSpriteU143(&queuePos, 2, 272, 272);
    x3_xglFontSetColorScale(128);
}

/* Draws the fading level row (levelIndex[0]) at the position that fadeLevel and fadeProgress give, at full alpha. */
void x3_saveScreenDrawLevel(void) {
    s32 scaled;
    s32 level;

    scaled = (x3_gSaveScreen->fadeLevel - 0x3F0) * x3_gSaveScreen->fadeProgress[0];
    level = (scaled >> 7) + 0x3F0;
    x3_saveScreenDrawFileRow(x3_gSaveScreen->levelIndex[0], level >> 4, 0x80);
}

extern char *x3_gFontEscapeBuffer;
extern char x3_gSaveIconEmptyTitleText[];

/* Builds the title text of the save icon shown in the memory card browser (the leader's name, the level as two digits,
   and the clear word when the place is 7600, loop flag 0x08000000 or the image clear mark is set).
   fileBuffer is the create request's buffer and fileNumber the save number, both handed on to xglMcSetIconTitle. */
void x3_saveScreenBuildIconTitle(McCreateFileTable *fileBuffer, s32 fileNumber) {
    char *iconTitleText;
    char *titleText;
    char *tensText;
    char *onesText;
    char *labelText;
    BattleStats *rosterEntry;
    s32 level;

    iconTitleText = x3_gFontEscapeBuffer;
    titleText = x3_gSaveIconEmptyTitleText;
    tensText = titleText;
    rosterEntry = x3_unitGetValueById(x3_battleRosterCursorEntryIdGet(0));
    level = rosterEntry->expLevel;
    onesText = x3_messageTextGet(level % 10 + 631);
    if (level >= 10) {
        tensText = x3_messageTextGet((level / 10) % 10 + 631);
    }
    if (GAME_LOOP_BLOCK->placeNumber == 7600 || (GAME_LOOP_BLOCK->loopFlags & 0x08000000) != 0 ||
        x3_gSaveClearMark[0] != 0) {
        titleText = x3_messageTextGet(641);
    }
    labelText = x3_messageTextGet(630);
    sprintf(iconTitleText, labelText, x3_messageTextGet(x3_battleRosterCursorEntryIdGet(0) + 679), tensText, onesText,
            titleText);
    x3_xglMcSetIconTitle(fileBuffer, fileNumber, iconTitleText);
}

extern McCreateFileTable *x3_gSaveFileBuffer;

/* Card state machine of the save: setup != 0 enters it. Builds the icon title, sends CREATE and
   then SAVE of the packed image, shows the result and waits for the menu. */
void x3_saveScreenSaveState(s32 setup) {
    McFileRequest cardRequest;
    McFileList *list;
    s32 saveSlot;

    if (setup != 0) {
        saveAutoChosen = 0;
        x3_gSaveScreen->uiState = 0;
        x3_mcFileListScrollInit(&x3_gSaveScreen->fileList, 0xC6, 0x160);
        x3_saveScreenSetMessage(x3_saveScreenFormatText(x3_messageTextGet(0x297), x3_gSaveScreen->port + 1, 0));
        x3_gSaveScreen->cardBusy = 3;
        x3_saveScreenSetMessageText(x3_messageTextGet(0x299));
        x3_keyGuideSetStandard(0, 0);
        x3_saveScreenSetRequestFlag();
        return;
    }
    saveSlot = save_row_slot(x3_gSaveScreen->levelIndex[0]);
    switch (x3_gSaveScreen->uiState) {
    case 0:
        if (x3_gSaveScreen->cardReadPending != 0) {
            x3_saveScreenStartPendingLoads();
            break;
        }
        {
            McCreateFileTable *file = x3_gSaveFileBuffer;

            cardRequest.saveNumber = saveSlot;
            cardRequest.bufferAddress = file;
            cardRequest.contentsSize = 0;
            cardRequest.callback = 0;
            x3_saveScreenBuildIconTitle(file, cardRequest.saveNumber + 1);
            x3_xglMcRequest(x3_gSaveScreen->port, 6, &cardRequest, x3_gSaveScreen->scanBuffer);
            x3_gSaveScreen->uiState = 1;
        }
        break;
    case 1:
        list = &x3_gSaveScreen->fileList;
        list->position = 0x50;
        if (list->portResult[x3_gSaveScreen->port] == 0xFF) {
            break;
        }
        x3_gSaveScreen->uiState = 10;
    case 10:
        if (x3_gSaveScreen->cardReadPending != 0) {
            x3_saveScreenStartPendingLoads();
            break;
        }
        cardRequest.saveNumber = saveSlot;
        cardRequest.bufferAddress = &x3_gSaveImage;
        cardRequest.contentsSize = sizeof(x3_gSaveImage);
        cardRequest.callback = 0;
        x3_xglMcImagePack();
        x3_xglMcRequest(x3_gSaveScreen->port, 5, &cardRequest, x3_gSaveScreen->scanBuffer);
        x3_gSaveScreen->uiState = 11;
        x3_mcFileListScrollAdd(&x3_gSaveScreen->fileList, x3_gSaveScreen->fileList.scrollLimit);
        break;
    case 11:
        if (x3_gSaveScreen->fileList.portResult[x3_gSaveScreen->port] != 0xFF) {
            x3_gSaveScreen->uiState = 12;
        }
        break;
    case 12:
        if (x3_gSaveScreen->fileList.scrollLimit == x3_gSaveScreen->fileList.shownPosition) {
            x3_gSaveScreen->fileList.fileEntries[saveSlot].fileState = 2;
            if (x3_gSaveScreen->fileList.fileEntries[saveSlot].pictureState == 2) {
                x3_saveThumbnailDecode(
                    x3_gSaveScreen->thumbnails[x3_gSaveScreen->fileList.fileEntries[saveSlot].thumbnailSlot],
                    &x3_gSaveImage, saveSlot);
            } else {
                x3_saveScreenStartPendingLoads();
            }
            x3_saveScreenLoadFileRecord(saveSlot, &x3_gSaveImage);
            x3_saveScreenSetMessageText(x3_messageTextGet(0x28C));
            x3_gSaveScreen->cardBusy = 0;
            x3_saveScreenHandleError(x3_gSaveScreen, 0);
            x3_saveScreenSetMessage(x3_messageTextGet(0x29B));
            x3_keyGuideClearEntries();
            x3_keyGuideAddEntry(0x10, x3_messageTextGet(0x20));
            x3_keyGuideAddEntry(0x40, x3_messageTextGet(0x1F));
            x3_keyGuideAddEntry(0x20, 0);
            x3_keyGuideCommit();
            x3_gSaveScreen->uiState = 20;
            x3_gSaveGameHeader.port = x3_gSaveScreen->port;
            x3_gSaveGameHeader.fileIndex = saveSlot;
            x3_gSaveScreen->fileLoaded = 1;
            x3_seVoiceStartDefault(0x1C);
        }
        break;
    case 20:
        if (x3_gSaveScreen->cardReadPending != 0) {
            x3_saveScreenStartPendingLoads();
            break;
        }
        if (x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
            if (x3_menuPadConfirmPressed()) {
                x3_seVoiceStartDefault(2);
            } else {
                x3_seVoiceStartDefault(8);
            }
            x3_saveScreenSetMenuAndDraw(x3_saveScreenMenuStep, x3_saveScreenDrawFileList);
        } else if (x3_menuPadStatusGet()->pressed & 0x10) {
            x3_saveScreenSetMenuAndDraw(0, 0);
        }
        break;
    }
    x3_mcFileListScrollStep(&x3_gSaveScreen->fileList, 2);
}

/* Card state machine of the load: setup != 0 enters it. One LOAD request (command 4) straight into
   the save image, then the same wait for the menu. */
void x3_saveScreenLoadState(s32 setup) {
    McFileRequest cardRequest;

    if (setup != 0) {
        saveAutoChosen = save_row_is_auto(x3_gSaveScreen->levelIndex[0]);
        x3_gSaveScreen->uiState = 0;
        x3_mcFileListScrollInit(&x3_gSaveScreen->fileList, 0xC6, 0xA);
        x3_saveScreenSetMessage(x3_saveScreenFormatText(x3_messageTextGet(0x298), x3_gSaveScreen->port + 1, 0));
        x3_gSaveScreen->cardBusy = 3;
        x3_mcFileListScrollAdd(&x3_gSaveScreen->fileList, x3_gSaveScreen->fileList.scrollLimit);
        x3_saveScreenSetMessageText(x3_messageTextGet(0x29A));
        x3_keyGuideSetStandard(0, 0);
        x3_saveScreenSetRequestFlag();
        return;
    }
    switch (x3_gSaveScreen->uiState) {
    case 0:
        if (x3_gSaveScreen->cardReadPending != 0) {
            x3_saveScreenStartPendingLoads();
            break;
        }
        if (saveAutoChosen) {
            /* PORT: the autosave is already in saveAutoImage; no card read is needed. */
            memcpy(&x3_gSaveImage, &saveAutoImage, sizeof(x3_gSaveImage));
            x3_gSaveScreen->uiState = 2;
            break;
        }
        cardRequest.saveNumber = save_row_slot(x3_gSaveScreen->levelIndex[0]);
        cardRequest.bufferAddress = &x3_gSaveImage;
        cardRequest.contentsSize = sizeof(x3_gSaveImage);
        cardRequest.callback = 0;
        x3_xglMcRequest(x3_gSaveScreen->port, 4, &cardRequest, x3_gSaveScreen->scanBuffer);
        x3_gSaveScreen->uiState = 1;
        break;
    case 1:
        if (x3_gSaveScreen->fileList.portResult[x3_gSaveScreen->port] != 0xFF) {
            x3_gSaveScreen->uiState = 2;
        }
        break;
    case 2:
        if (x3_gSaveScreen->fileList.scrollLimit == x3_gSaveScreen->fileList.shownPosition) {
            x3_gSaveScreen->cardBusy = 0;
            x3_saveScreenHandleError(x3_gSaveScreen, 0);
            x3_saveScreenSetMessage(x3_messageTextGet(0x29C));
            x3_keyGuideClearEntries();
            x3_keyGuideAddEntry(0x40, x3_messageTextGet(0x9F));
            x3_keyGuideAddEntry(0x20, 0);
            x3_keyGuideCommit();
            x3_gSaveScreen->uiState = 20;
            x3_gSaveScreen->messagePending = 0;
            /* PORT: loading the autosave leaves the last manual slot as it was. */
            if (!saveAutoChosen) {
                x3_gSaveGameHeader.port = x3_gSaveScreen->port;
                x3_gSaveGameHeader.fileIndex = save_row_slot(x3_gSaveScreen->levelIndex[0]);
            }
            x3_monitorSetupRun(0);
            x3_seVoiceStartDefault(0x1C);
        }
        break;
    default:
        if (x3_gSaveScreen->uiState >= 0x3D || x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
            x3_saveScreenSetMenuAndDraw(0, 0);
            x3_gSaveScreen->displayState = 2;
        } else {
            x3_gSaveScreen->uiState++;
        }
        break;
    }
    x3_mcFileListScrollStep(&x3_gSaveScreen->fileList, 1);
}

void x3_fontQueueSpriteReset(void);
void x3_gaugeBarDrawAt(void *list, s32 a, s32 b);
void x3_xglFontPrintOutlineEffect(s32 a, s32 b, s32 c, s32 d);

/* The fade alpha: fade * 8 while fade is below 16, otherwise full (0x80). */
static inline s32 saveScreenFadeAlpha(void) {
    if (x3_gSaveScreen->fade < 16) {
        return (u8)(x3_gSaveScreen->fade << 3);
    }
    return 0x80;
}

/* Draws the save screen each frame: the file list and rings, the level and the card
   busy text, the clock, the frame sheet and the status message. */
void x3_saveScreenDraw(void) {
    XglClock clock;
    const char *text;

    x3_xglFontFlush();
    x3_xglFontSetDigitStep(10);
    x3_xglFontSetAlphaScale(0x80);
    x3_fontQueueSpriteReset();
    x3_xglFontSetAlphaScale(saveScreenFadeAlpha());
    x3_shardFieldUpdate((ShardField *)&x3_gSaveScreen->fields);
    x3_xglFontBindAtlas();
    if (x3_gSaveScreen->drawFading != 0 && x3_gSaveScreen->fileList.fadingAlpha.level != 0) {
        x3_gSaveScreen->drawFading(x3_gSaveScreen->fileList.fadingAlpha.level);
        x3_xglFontResetState();
    }
    if (x3_gSaveScreen->draw != 0 && x3_gSaveScreen->fileList.drawAlpha.level != 0) {
        x3_gSaveScreen->draw(x3_gSaveScreen->fileList.drawAlpha.level);
        x3_xglFontResetState();
    }
    x3_xglFontSetAlphaScale(0x80);
    if (x3_gSaveScreen->fadeStage != 0) {
        x3_saveScreenDrawLevel();
        x3_xglFontResetState();
    }
    x3_xglFontSetAlphaScale(0x80);
    x3_choicePromptDraw(&x3_gSaveScreen->gauge, x3_gSaveScreen->requestBits[0] & 2,
                        x3_gSaveScreen->mode >= 2 ? 0x10C : 0xAE);
    if (x3_gSaveScreen->cardBusy != 0) {
        x3_gaugeBarDrawAt(&x3_gSaveScreen->fileList, 0x9F, 0x111);
        if (x3_gSaveScreen->cardBusy & 2) {
            text = x3_messageTextGet(x3_gSaveScreen->mode + 0x271);
            x3_xglFontPrintTitle();
            x3_xglFontPrintScaleEscape(12);
            x3_xglFontSetColor(0x34, 0x59, 0x54);
            x3_xglFontPrintOutlineEffect(0, 0, 0, 2);
            x3_xglFontPrintIndexed(0x100 - ((x3_xglFontGetFormattedWidth((const char *)text) * 12) >> 5), 0x100, text);
        }
    }
    x3_xglClockReadBcd(&clock);
    x3_playTimeBoxDraw(0x200, 0x1C0, x3_xglClockDayTime2UInt(&clock) - x3_gSaveGameHeader.startTime);
    x3_xglFontSetAlphaScale(saveScreenFadeAlpha());
    x3_helpLineDrawRow(0x19F);
    x3_xglFontSetAlphaScale(0x80);
    x3_xglFontSetAlphaScale(saveScreenFadeAlpha());
    x3_keyGuideDrawAt(0x18E - x3_helpLineGetOffset());
    if (x3_gSaveScreen->message[0] != 0) {
        x3_helpBarDraw(0, 11, x3_gSaveScreen->message, 0);
    }
    x3_xglFontSetAlphaScale(0x80);
}

/* Allocates the save screen state block (0x5BB40 bytes) from the pool, zeroes it and makes it gSaveScreen. Returns 1.
 */
s32 x3_saveScreenCreate(void) {
    struct McScreen *screen;

    x3_menuDrawListInit();
    x3_pagedTablePoolInit();
    /* PORT: the block has the size of the state as built here (0x5BB40 bytes on the console): its pointers are
     * wider, and the console's size left the last fields outside the block. */
    screen = (struct McScreen *)x3_memPoolAlloc(sizeof(*screen));
    x3_gSaveScreen = screen;
    memset(screen, 0, sizeof(*screen));
    x3_systemMessageTableEnable();
    return 1;
}

extern char *x3_gSaveImagePath;

char x3_gSaveIconPathTemplateText[24] = "mnu\\xx\\icon.bin";

/* Completion callback of the save file read: 4 marks the file image ready, -2 and -1 read it again. */
void x3_saveFileReadCallback(s32 fileReadState, s32 unusedA, s32 unusedB) {
    switch (fileReadState) {
    case 4: x3_gSaveScreen->fileImageReady = 1; break;
    case 0:
    case 1:
    case 2:
    case 3: break;
    case -2:
    case -1: do { x3_xglCdReadFile(x3_gSaveImagePath, x3_gSaveFileBuffer, 1, x3_saveFileReadCallback);
        } while (0);
        break;
    }
}

s32 x3_xglCdServiceIfPending(void);
void x3_pxySetColorScale(Vector4 *colorScale);
void x3_pxyEnableFlag8(void);
void x3_messageSystemStep(void);
void x3_XenoActorDisp(void);

/* One frame of the game behind the save screen: the slot setup of a running place, the colour scale of the models, the
 * messages and the actors, then the menu frame. */
static void saveScreenBackdropFrame(void) {
    if (GAME_LOOP_BLOCK->loopFlags & 0x40) {
        x3_slotSetupMode0(0xA0, 0x22, GAME_LOOP_BLOCK->scriptParamSlots);
    }
    x3_pxySetColorScale(&x3_stateBlockGet()->vector850);
    x3_pxyEnableFlag8();
    x3_messageSystemStep();
    x3_XenoActorDisp();
    x3_menuFrameStep();
}

/* PORT: pre-captured field thumbnail taken right before opening the main menu (saves.save_anywhere), so choosing Save
 * from the main menu cross-fades straight into the save screen without flashing back to the field. */
static unsigned char sPreCaptureThumbnail[0xE000];
static int sPreCaptureValid = 0;
static int sSaveFromMenu = 0;
static int sSaveSessionFromMenu = 0;

void x3_savePreCaptureFieldThumbnail(void) {
    s32 thumbnailQuality = 75;

    memset(sPreCaptureThumbnail, 0, sizeof(sPreCaptureThumbnail));
    while (x3_saveThumbnailEncode(thumbnailQuality, sPreCaptureThumbnail) > SAVE_THUMBNAIL_BYTES &&
           thumbnailQuality > 0) {
        thumbnailQuality -= 25;
    }
    zgs_save_picture_take(x3_save_picture_game(), sPreCaptureThumbnail);
    sPreCaptureValid = 1;
}

void x3_saveDiscardPreCapture(void) {
    sPreCaptureValid = 0;
    zgs_save_picture_release(x3_save_picture_game());
}

void x3_saveSetFromMenu(int from_menu) {
    sSaveFromMenu = from_menu != 0;
}

/* Builds the save screen menus, the first thumbnail and the file read for the current mode, then waits for the CD read.
 */
void x3_saveScreenSetup(void) {
    unsigned char *thumbnailBuffer;
    s32 thumbnailQuality;

    /* PORT: the autosave row (port/x3_autosave.c) is shown on Save and Load screens only. */
    saveAutoShown = (x3_gSaveScreen->mode == 0 || x3_gSaveScreen->mode == 1) ? x3_autosave_entry_shown() : 0;
    saveAutoChosen = 0;
    memset(&saveAutoRecord, 0, sizeof(saveAutoRecord));
    x3_pagedTableInit(&x3_gSaveScreen->fileTable, SAVE_ROW_COUNT);
    x3_gSaveScreen->fileList.portResult[0] = x3_gSaveScreen->fileList.portResult[1] = 0;
    x3_gSaveScreen->fade = 0;
    x3_choicePromptInit(&x3_gSaveScreen->gauge, 0, 0, 0);
    x3_keyGuideReset();
    x3_helpLineReset();
    x3_gSaveScreen->portAsked = 0;
    if (x3_gSaveScreen->mode == 0) {
        if (sSaveSessionFromMenu && sPreCaptureValid) {
            memcpy(x3_gSaveThumbnailEncoded, sPreCaptureThumbnail, SAVE_THUMBNAIL_BYTES);
            sPreCaptureValid = 0;
        } else {
            thumbnailBuffer = (unsigned char *)x3_memPoolAlloc(0xE000);
            memset(thumbnailBuffer, 0, 0xE000);
            thumbnailQuality = 75;
            while (x3_saveThumbnailEncode(thumbnailQuality, thumbnailBuffer) > SAVE_THUMBNAIL_BYTES &&
                   thumbnailQuality > 0) {
                thumbnailQuality -= 25;
            }
            /* PORT: the sharper picture of the same frame, written beside the image that holds this thumbnail
             * (engine/zgs_save_picture.h). */
            zgs_save_picture_take(x3_save_picture_game(), thumbnailBuffer);
            memcpy(x3_gSaveThumbnailEncoded, thumbnailBuffer, SAVE_THUMBNAIL_BYTES);
            x3_memPoolFree(thumbnailBuffer);
        }
        x3_gSaveFileBuffer = (McCreateFileTable *)x3_memPoolAlloc(0x4000);
        x3_gSaveScreen->fileImageReady = 0;
        x3_xglGetLanguageCode(x3_gSaveImagePath + 4);
        x3_xglCdReadFile(x3_gSaveImagePath, x3_gSaveFileBuffer, 1, x3_saveFileReadCallback);
        if (x3_gSaveScreen->unmodeled_5BB2D != 0 || sSaveSessionFromMenu != 0) {
            while (x3_xglCdServiceIfPending()) {
                x3_menuFrameStep();
            }
        } else {
            s32 command[5] = {10, 0, 0, 0, 0x80};

            x3_filterGlobalFadeInStart(command);
            while (x3_xglCdServiceIfPending()) {
                saveScreenBackdropFrame();
            }
            x3_filterGlobalFadeAwayStart(command);
        }
    } else {
        x3_gSaveFileBuffer = 0;
    }
    x3_saveScreenSetMenuAndDraw(x3_saveScreenPortMenuUpdate, x3_saveScreenDrawMenu);
    x3_xglPadSetRepeat(0, 0xF000, 10, 3);
}

void x3_xglPadSetDefaults(void);
void x3_Vibration_Stop(void);

/* Tears the save screen down: stops the pad and the vibration, waits for the card, frees the buffers and the screen. */
void x3_saveScreenDestroy(void) {
    x3_xglPadSetDefaults();
    x3_xglMcReset();
    x3_Vibration_Stop();
    while (x3_xglCdServiceIfPending() != 0) {
        x3_menuFrameStep();
    }
    /* PORT: the sharper pictures of the slots and the one taken for this screen's save. */
    zgs_save_picture_release(x3_save_picture_game());
    saveAutoShown = 0;
    saveAutoChosen = 0;
    x3_shardFieldRelease(&x3_gSaveScreen->fields);
    if (x3_gSaveFileBuffer != 0) {
        x3_memPoolFree(x3_gSaveFileBuffer);
    }
    x3_gSaveFileBuffer = 0;
    x3_memPoolFree(x3_gSaveScreen);
    x3_gSaveScreen = 0;
}

s32 x3_saveScreenSession(s32 mode);
s32 x3_saveScreenLoop(void);

/* One save screen session: syncs the card, optionally runs a frame, then runs the screen with its own pool. */
s32 x3_saveScreenRun(s32 mode) {
    s32 savedVsyncsPerFrame;
    s32 screenResult;
    int fromMenu = 0;

    if (mode == 0) {
        fromMenu = sSaveFromMenu;
        sSaveFromMenu = 0;
    }
    savedVsyncsPerFrame = x3_gVsyncsPerFrame;
    /* The original synced the card between two steps of its service. The card layer answers at once. */
    x3_xglMcMain();
    x3_xglMcMain();
    if (mode == 0 && !fromMenu) {
        if (x3_slotTransitionFramesLeft() != 0) {
            return 0;
        }
        saveScreenBackdropFrame();
    }
    x3_gVsyncsPerFrame = 1;
    x3_memPoolInit(x3_memWindowAt(X3_WIN_MENU_POOL), 0x100000);
    sSaveSessionFromMenu = fromMenu;
    screenResult = x3_saveScreenSession(mode);
    sSaveSessionFromMenu = 0;
    if (sPreCaptureValid) {
        x3_saveDiscardPreCapture();
    }
    x3_pagedTablePoolShutdown();
    x3_memPoolReset();
    x3_gVsyncsPerFrame = savedVsyncsPerFrame;
    return screenResult;
}

/* PORT: the mode of the options that the title opens (x3_saveScreenOptionsRun): the save screen's ground, frame, help
 * line and key guide around the list of the main menu's options page, with the tabs of the program's settings
 * (x3_options_tabs.h). No file is read or written. */
#define SAVE_SCREEN_MODE_OPTIONS 5
void x3_saveOptionsMenuUpdate(s32 setup);
void x3_saveOptionsDraw(unsigned char alpha);

extern u8 x3_gEpisodeTwoBonusFlag;
void x3_saveConfirmMenu(int setup);
void x3_saveChoiceBoxDraw(unsigned char alpha);
void x3_saveFileMenuUpdate(s32 setup);
void x3_saveScreenDrawLabel(unsigned char alpha);

/* Runs the save screen for mode: creates it, builds its menus, runs the loop and frees it again. */
s32 x3_saveScreenSession(s32 mode) {
    PagedTable *fileMenu;
    s32 sessionResult;
    s32 abortRequested;

    x3_gEpisodeTwoBonusFlag = 0;
    if (x3_saveScreenCreate() == 0) {
        return 0;
    }
    if (mode == 4) {
        mode = 0;
        x3_gSaveScreen->unmodeled_5BB2D = 1;
    }
    x3_gSaveScreen->mode = mode;
    x3_saveScreenSetup();
    x3_shardFieldInit(&x3_gSaveScreen->fields);
    if (mode == 2) {
        fileMenu = &x3_gSaveScreen->fileTable;
        x3_pagedTableSetPageSizes(fileMenu, 10, 0);
        x3_pagedTableAppend(fileMenu, (void *)0, 2);
        x3_pagedTableAppend(fileMenu, (void *)1, 2);
        x3_pagedTableAppend(fileMenu, (void *)2, 2);
        x3_pagedTableSetTextBox(fileMenu, 0, 192, 22);
        abortRequested = x3_gEpisodeTwoBonusFlag;
        fileMenu->navOptions |= 0x180;
        if (abortRequested != 0) {
            x3_saveScreenSetMenuAndDraw(x3_saveFileMenuUpdate, x3_saveScreenDrawLabel);
        } else {
            x3_saveScreenSetMenuAndDraw(x3_saveConfirmMenu, x3_saveChoiceBoxDraw);
        }
    } else {
        x3_seVoiceStartDefault(11);
        if (mode == SAVE_SCREEN_MODE_OPTIONS) {
            /* PORT: the list of the main menu's options page. */
            fileMenu = &x3_gSaveScreen->fileTable;
            x3_pagedTableSetPageSizes(fileMenu, 10, 0);
            x3_pagedTableAppend(fileMenu, (void *)0, 2);
            x3_pagedTableAppend(fileMenu, (void *)1, 2);
            x3_pagedTableAppend(fileMenu, (void *)2, 2);
            x3_pagedTableAppend(fileMenu, (void *)3, 2);
            x3_pagedTableAppend(fileMenu, (void *)6, 2);
            x3_pagedTableSetTextBox(fileMenu, 0, 0xC0, 0x16);
            fileMenu->navOptions |= 0x180;
            x3_saveScreenSetMenuAndDraw(x3_saveOptionsMenuUpdate, x3_saveOptionsDraw);
        }
    }
    sessionResult = x3_saveScreenLoop();
    x3_saveScreenDestroy();
    return sessionResult;
}

/* One frame of the save screen: the card result, the list alphas and the fade, then the menu callback. */
void x3_saveScreenStepFrame(void) {
    u32 cardStatus;

    cardStatus = (u32)x3_xglMcMain();
    x3_gSaveScreen->fileList.portResult[0] = (u16)cardStatus;
    x3_gSaveScreen->fileList.portResult[1] = (u16)(cardStatus >> 16);
    x3_stepValueTowardTarget(&x3_gSaveScreen->fileList.fadingAlpha);
    x3_stepValueTowardTarget(&x3_gSaveScreen->fileList.drawAlpha);
    if ((short)x3_gSaveScreen->fade < 255) {
        s16 fadeBefore = x3_gSaveScreen->fade;

        x3_gSaveScreen->fade = x3_gSaveScreen->fade + (((s32)((u32)(u8)x3_gVsyncsPerFrame << 24)) >> 23);
        x3_StepShownMoved(&x3_gSaveScreen->fade, X3_STEP_SHOWN_SHORT, &fadeBefore);
    }
    if (x3_gSaveScreen->messagePending != 0) {
        x3_saveScreenHandleCardResult();
    }
    if ((signed char)x3_gSaveScreen->requestBits[0] & 1) {
        x3_saveScreenGaugeStep();
    } else {
        if (x3_gSaveScreen->menu != 0) {
            x3_gSaveScreen->menu(0);
        }
        x3_choicePromptUpdate(&x3_gSaveScreen->gauge, 0);
    }
    if (x3_gSaveScreen->fadeStage != 0) {
        x3_saveScreenStepFade();
    }
    x3_keyGuideUpdate();
    x3_helpLineUpdate();
}

s32 x3_menuPadSoftReset(void);
void x3_gameAbortRequest(void);
void x3_menuTransitionBegin(s32 command);
void x3_menuTransitionEnd(void);

/* Runs the save screen frames until a menu leaves; returns 1 when a file was loaded or the screen ends in state 2. */
s32 x3_saveScreenLoop(void) {
    s32 cmd[5];
    s32 result;

    for (;;) {
        /* PORT: a frame without the start of a logic frame draws the save screen again (main/step_loop.h). */
        if (!x3_menuStepLoopFrameBegin()) {
            x3_menuStepLoopDrawRun(x3_saveScreenDraw);
            continue;
        }
        x3_saveScreenStepFrame();
        if (x3_gSaveScreen->messagePending == 0) {
            if (x3_menuPadSoftReset() != 0 || (GAME_LOOP_BLOCK->loopFlags & 0x4000000) != 0) {
                x3_gameAbortRequest();
                x3_gSaveScreen->displayState = 3;
            }
        }
        if (x3_gSaveScreen->displayState != 0) {
            if (x3_gSaveScreen->mode == 0 || x3_gSaveScreen->displayState == 2) {
                x3_menuTransitionBegin(5);
            }
        }
        x3_pxyEnableFlag8();
        if (x3_gSaveScreen->displayState != 3) {
            x3_menuDrawListAdd(x3_saveScreenDraw);
        }
        if (x3_gSaveScreen->displayState != 0) {
            x3_menuStepLoopLeave();
            x3_menuFrameStep();
            if (x3_gSaveScreen->mode == 0 || x3_gSaveScreen->displayState == 2) {
                x3_menuTransitionEnd();
            }
            break;
        }
        x3_menuStepLoopFrameEnd();
    }
    if (x3_gSaveScreen->displayState == 3) {
        memset(cmd, 0, sizeof(cmd));
        cmd[4] = 0x80;
        x3_filterGlobalFadeAwayStart(cmd);
    }
    result = 0;
    if (x3_gSaveScreen->displayState == 2 || x3_gSaveScreen->fileLoaded == 1) {
        result = 1;
    }
    return result;
}

void x3_savePortMenuUpdate(s32 setup);
void x3_saveDialogAnswer(unsigned char alpha);

/* The confirm dialog of the save screen: a nonzero setup opens it, otherwise it waits for the answer. */
void x3_saveConfirmMenu(int setup) {
    if (setup != 0) {
        /* PORT: the question starts a new turn of the card menu behind it, which takes the save folder once and
         * comes back here after the check's message. */
        x3_gSaveScreen->portAsked = 0;
        x3_saveScreenSetMessage(x3_messageTextGet(825));
        x3_saveScreenSetFormattedMessage(0, 0);
        x3_saveScreenStartGauge(x3_messageTextGet(824), 0, x3_savePortMenuUpdate, x3_saveDialogAnswer);
        x3_keyGuideClearEntries();
        if (x3_gSaveScreen->mode == 2) {
            x3_keyGuideAddEntry(64, x3_messageTextGet(158));
        } else {
            x3_keyGuideAddEntry(64, x3_messageTextGet(31));
        }
        x3_keyGuideAddEntry(32, x3_messageTextGet(30));
        x3_keyGuideCommit();
    } else {
        struct McScreen *screen = x3_gSaveScreen;

        if ((signed char)screen->requestBits[0] == 0) {
            if (screen->mode == 3) {
                x3_saveScreenSetMenuAndDraw(0, 0);
            } else {
                x3_saveScreenSetMenuAndDraw(x3_saveFileMenuUpdate, x3_saveScreenDrawLabel);
            }
        }
    }
}

/* Draws the save options box: one row for each message from 820 up to a blank one (at most four), then their text. */
void x3_saveChoiceBoxDraw(unsigned char alpha) {
    FontRect box;
    s32 lineCount;
    s32 i;
    s32 textWidth;
    s32 x;

    lineCount = 0;
    for (i = 0; i < 4; i++) {
        if (*(char *)x3_messageTextGet(820 + i) == ' ') {
            break;
        }
        lineCount++;
    }
    x3_xglFontSetAlphaScale(alpha);
    box.left = 29688;
    box.top = 30856;
    box.right = -29688;
    box.bottom = 31112 + lineCount * 352;
    x3_fontQueueColorState(0x73221E1D);
    x3_xglFontDrawBoxBlend(&box, 2, 0, 0);
    box.top = 30968;
    x3_fontQueueColorState(0x73423732);
    if (lineCount + 1 > 0) {
        i = lineCount + 1;
        do {
            x3_fontQueueLine(29720, box.top, 35816, box.top);
            box.top += 352;
        } while (--i != 0);
    }
    x3_xglFontPrintTitle();
    x3_xglFontPrintShadowEffect(0, 0, 0);
    box.top = 112;
    for (i = 0; i < lineCount; i++) {
        textWidth = x3_xglFontGetFormattedWidth((const char *)x3_messageTextGet(820 + i));
        x = 256 - (textWidth >> 1);
        x3_xglFontPrintIndexed(x, box.top, (const char *)x3_messageTextGet(820 + i));
        box.top += 22;
    }
}

/* Clears the story progress word of the saved state (the original named it gSavedStoryProgress) and sets displayState
 * to 2: the answer of the new game configuration. */
void x3_saveScreenConfirmNewGame(s32 setup) {
    (void)setup;
    x3_gSaveImage.savedState.storyProgress = 0;
    x3_gSaveScreen->displayState = 2;
}

void x3_saveSlotListUpdate(int listLoadRequested);

/* The menu that picks the card with the Episode II clear data. PORT: there is one save folder and no choice between
 * two memory card slots, so the menu of the slots is gone. The first turn here, once the folder answers, takes the
 * folder as the first slot and starts the scan. Any return here (after an error sheet) and Cancel and Triangle go back
 * to the confirm dialog. */
void x3_savePortMenuUpdate(s32 setup) {
    if (setup != 0) {
        x3_keyGuideSetStandard(6, 0);
        x3_gSaveScreen->messagePending = 0;
        x3_saveScreenSetMessage(0);
        return;
    }
    if (x3_gSaveScreen->portAsked == 0) {
        u16 cardResult = x3_gSaveScreen->fileList.portResult[0];

        if (cardResult == 1 || cardResult == 2) {
            x3_gSaveScreen->portAsked = 1;
            x3_gSaveScreen->port = 0;
            x3_saveScreenSetMenuAndDraw(x3_saveSlotListUpdate, x3_saveDialogAnswer);
            return;
        }
    }
    if (x3_gSaveScreen->portAsked != 0 || (x3_menuPadStatusGet()->pressed & 0x50)) {
        x3_seVoiceStartDefault(8);
        x3_saveScreenSetMenuAndDraw(x3_saveConfirmMenu, x3_saveChoiceBoxDraw);
    }
}

/* Dialog answer callback: forwards the low byte of the answer to saveScreenDrawMenu. */
void x3_saveDialogAnswer(unsigned char alpha) {
    x3_saveScreenDrawMenu(alpha);
}

/* Clears flags in the key flags of row index of table, when the table has entries. */
static inline void saveMenuKeyClearAlt(PagedTable *table, s32 index, unsigned short flags) {
    if (table->capacity != 0) {
        table->entryKeys[index].flags &= ~flags;
    }
}

/* Sets flags in the key flags of row index of table, when the table has entries. */
static inline void saveMenuKeySetAlt(PagedTable *table, s32 index, unsigned short flags) {
    if (table->capacity != 0) {
        table->entryKeys[index].flags |= flags;
    }
}

void x3_padVibrationSmallStart(s32 value);
void x3_soundDriverSetStreamMode(s32 mode);

/* The file list menu callback: a setup call shows its messages; otherwise it handles the buttons on the selected row.
 */
void x3_saveFileMenuUpdate(s32 setup) {
    s32 selection;

    if (setup != 0) {
        x3_saveScreenSetFormattedMessage(x3_messageTextGet(0x341), 0);
        saveMenuKeyClearAlt(&x3_gSaveScreen->fileTable, x3_gSaveScreen->fileTable.cursor, 0x800);
        x3_keyGuideClearEntries();
        x3_keyGuideAddEntry(0x40, x3_messageTextGet(0x2B));
        x3_keyGuideAddEntry(0x20, x3_messageTextGet(0x1E));
        x3_keyGuideCommit();
        return;
    }
    x3_pagedTableAnimateSlots(&x3_gSaveScreen->fileTable);
    x3_helpLineSetText(
        x3_messageTextGet((s32)(intptr_t)x3_pagedTableGetCurrentEntry(&x3_gSaveScreen->fileTable) + 0x1A4));
    if (x3_pagedTableUpdate(&x3_gSaveScreen->fileTable, &selection)) {
        x3_seVoiceStartDefault(1);
    } else if (x3_menuPadConfirmPressed() &&
               (s32)(intptr_t)x3_pagedTableGetCurrentEntry(&x3_gSaveScreen->fileTable) == 4) {
        MonitorMenuBuffer *saveFileBuffer = (MonitorMenuBuffer *)x3_memPoolAlloc(0x2800);
        x3_seVoiceStartDefault(2);
        x3_menuFrameStep();
        x3_monitorSetupRun(saveFileBuffer);
        x3_memPoolFree(saveFileBuffer);
    } else if (x3_menuPadCancelPressed()) {
        saveMenuKeySetAlt(&x3_gSaveScreen->fileTable, x3_gSaveScreen->fileTable.cursor, 0x800);
        x3_helpLineSetText(x3_messageTextGet(0x340));
        x3_saveScreenStartGauge(x3_messageTextGet(0x33F), 0, x3_saveScreenConfirmNewGame, 0);
        x3_seVoiceStartDefault(6);
    } else if (x3_menuPadStatusGet()->pressed & 0xA000) {
        switch ((s32)(intptr_t)x3_pagedTableGetCurrentEntry(&x3_gSaveScreen->fileTable)) {
        case 0:
            x3_gSaveImage.soundMode ^= 1;
            x3_soundDriverSetStreamMode(x3_gSaveImage.soundMode);
            x3_seVoiceStartDefault(1);
            break;
        case 1:
            x3_gSaveImage.subtitlesOn ^= 1;
            x3_seVoiceStartDefault(1);
            break;
        case 8:
            x3_gSaveImage.messageSkip ^= 1;
            x3_seVoiceStartDefault(1);
            break;
        case 2:
            x3_gSaveImage.vibrationOff ^= 1;
            if (x3_gSaveImage.vibrationOff == 0) {
                x3_Vibration_Stop();
                x3_padVibrationSmallStart(10);
                x3_Vibration_Set_Strong(0x80, 0x10, 0x3C);
            }
            x3_seVoiceStartDefault(1);
            break;
        case 5:
            x3_xglMcLanguageCycle(x3_menuPadStatusGet()->pressed & 0x8000 ? -1 : 1);
            x3_seVoiceStartDefault(1);
            break;
        }
    }
    /* PORT: what the player changed here becomes the program's settings. */
    x3_xglMcOptionsStore();
}

/* Draws the file table at 0x30, 0x78 with the low byte of alpha as the font alpha. */
void x3_saveScreenDrawLabel(unsigned char alpha) {
    x3_xglFontSetAlphaScale(alpha);
    x3_optionListDraw(0x30, 0x78, &x3_gSaveScreen->fileTable, 0);
}

/* PORT: whether the player closed the options that the title opened, rather than the run being stopped under them. */
static int saveOptionsClosed;

/* PORT: the key guide of the options: OK, Back, the square button for a help of several pages and the buttons of the
 * tabs. */
static void saveOptionsKeyGuide(int moreHelp) {
    x3_keyGuideSetStandard(6, moreHelp ? x3_options_tabs_help_key() : 0);
    x3_options_tabs_guide_add();
    x3_keyGuideCommit();
}

static void saveOptionsClose(void) {
    x3_seVoiceStartDefault(8);
    saveOptionsClosed = 1;
    x3_gSaveScreen->displayState = 1;
}

/* PORT: the menu callback of the options: a setup call names the screen and opens the tabs. Otherwise the tabs come
 * first and the game's list takes the pad while its tab is open, as on the options page of the main menu. Cancel
 * leaves the screen. */
void x3_saveOptionsMenuUpdate(s32 setup) {
    PagedTable *table = &x3_gSaveScreen->fileTable;
    s32 selection;
    s32 entry;

    if (setup != 0) {
        x3_saveScreenSetFormattedMessage(x3_messageTextGet(8), 0);
        x3_options_tabs_open(saveOptionsKeyGuide);
        return;
    }
    switch (x3_options_tabs_update()) {
    case X3_OPTIONS_TABS_CHANGED:
    case X3_OPTIONS_TABS_PROGRAM: return;
    case X3_OPTIONS_TABS_CANCEL: saveOptionsClose(); return;
    }
    x3_pagedTableAnimateSlots(table);
    entry = (s32)(intptr_t)x3_pagedTableGetCurrentEntry(table);
    x3_helpLineSetText(x3_messageTextGet(entry + 0x1A4));
    if (x3_pagedTableUpdate(table, &selection)) {
        x3_seVoiceStartDefault(1);
    } else if (x3_menuPadCancelPressed()) {
        saveOptionsClose();
    } else {
        x3_optionsEntryStep(entry);
    }
    x3_xglMcOptionsStore();
}

/* PORT: draws the options: the row of the tabs' names and the list of the open tab. */
void x3_saveOptionsDraw(unsigned char alpha) {
    x3_xglFontSetAlphaScale(alpha);
    x3_options_tabs_draw(X3_OPTIONS_TABS_BAR_Y);
    if (x3_options_tabs_current() == 0) {
        x3_optionListDraw(X3_OPTIONS_TABS_X, X3_OPTIONS_TABS_LIST_Y, &x3_gSaveScreen->fileTable, 0);
    } else {
        x3_options_tabs_list_draw(X3_OPTIONS_TABS_LIST_Y);
    }
}

/* PORT: runs the options for the title. Returns 1 when the player closed them. */
int x3_saveScreenOptionsRun(void) {
    saveOptionsClosed = 0;
    x3_saveScreenRun(SAVE_SCREEN_MODE_OPTIONS);
    return saveOptionsClosed;
}

void x3_saveBonusNoticeMenu(s32 setup);

/* Menu of the Episode II notice (no write is confirmed here): a setup call shows message 0x342 (the clear data was
   accepted) and sets gEpisodeTwoBonusFlag, the Episode II bonus flag; otherwise it opens the file list. */
void x3_saveBonusNoticeMenu(s32 setup) {
    if (setup != 0) {
        x3_saveScreenSetMessage(x3_messageTextGet(0x342));
        x3_gEpisodeTwoBonusFlag = 1;
        x3_keyGuideClearEntries();
        x3_keyGuideAddEntry(0x40, x3_messageTextGet(0x9F));
        x3_keyGuideAddEntry(0x20, 0);
        x3_keyGuideCommit();
        return;
    }
    if (x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
        x3_seVoiceStartDefault(2);
        x3_gSaveScreen->mode == 3 ? x3_saveScreenSetMenuAndDraw(0, 0)
                                  : x3_saveScreenSetMenuAndDraw(x3_saveFileMenuUpdate, x3_saveScreenDrawLabel);
    }
}

void x3_saveBonusNoticeDraw(unsigned char alpha);

const char x3_gSaveWriteConfirmEscapeText[8] = {0x15, 0x02, 0x01, 0x16};

/* Draws the Episode II data notice box: the save options box, then the two lines of messages 829 and 830. */
void x3_saveBonusNoticeDraw(unsigned char alpha) {
    FontRect box;
    s32 i;

    x3_saveChoiceBoxDraw(alpha);
    x3_xglFontSetAlphaScale(alpha);
    box.left = 29688;
    box.top = -32072;
    box.right = -29688;
    box.bottom = -30792;
    x3_fontQueueColorState(0x73272120);
    x3_xglFontDrawBoxBlend(&box, 2, 0, 0);
    x3_fontQueueColorState(0x73554643);
    x3_fontQueueSprite(box.left + 64, box.top + 64, box.right + 0xFFC0, box.top + 432);
    box.top = -31592;
    x3_fontQueueColorState(0x73423732);
    for (i = 0; i < 3; i++) {
        x3_fontQueueLine(29720, box.top, 35816, box.top);
        box.top += 352;
    }
    x3_fontQueueColorState(0x80562E2D);
    x3_xglFontDrawStringScaled(29816, 0x8338, (u8 *)x3_messageTextGet(829), 16);
    x3_xglFontPrintTitle();
    x3_xglFontPrintShadowEffect(0, 0, 0);
    x3_xglFontPrintScaleEscape(15);
    x3_xglFontPrintIndexed(0, 0, x3_gSaveWriteConfirmEscapeText);
    x3_xglFontPrintIndexed(72, 298, (const char *)x3_messageTextGet(830));
}

s32 x3_saveCardRequestCallback(s32 mode, void *flagPtr);

/* Card request callback: -2 and -3 set the ui state; mode 3 records that Episode II clear data was found when its
   answer byte is nonzero (the field clearDataFound). */
s32 x3_saveCardRequestCallback(s32 mode, void *flagPtr) {
    const unsigned char *clearDataByte = flagPtr;

    if (mode == -2) {
        x3_gSaveScreen->uiState = 1;
    } else if (mode == -3) {
        x3_gSaveScreen->uiState = 2;
    } else if (mode == 3) {
        if (*clearDataByte != 0) {
            x3_gSaveScreen->clearDataFound = 1;
        }
    }
    return 0;
}

/* Save slot list callback. A load request starts the card directory read (command 8), or goes to state 1 when the
 * port result is 2. Otherwise the uiState machine reports a card error (state 0), waits for the write confirm (state 1)
 * and shows the port sheet (state 2). */
void x3_saveSlotListUpdate(int listLoadRequested) {
    McFileRequest cardRequest;

    if (listLoadRequested != 0) {
        x3_gSaveScreen->uiState = 0;
        x3_saveScreenSetMessage(x3_saveScreenFormatText(x3_messageTextGet(0x291), x3_gSaveScreen->port + 1, 0));
        x3_keyGuideSetStandard(0, 0);
        x3_gSaveScreen->cardBusy = 1;
        x3_mcFileListScrollInit(&x3_gSaveScreen->fileList, 198, 8);
        x3_mcFileListScrollAdd(&x3_gSaveScreen->fileList, x3_gSaveScreen->fileList.scrollLimit);
        x3_gSaveScreen->clearDataFound = 0;
        if (x3_gSaveScreen->fileList.portResult[x3_gSaveScreen->port] == 2) {
            x3_gSaveScreen->uiState = 1;
            return;
        }
        cardRequest.saveNumber = -1;
        cardRequest.bufferAddress = x3_gSaveScreen;
        cardRequest.contentsSize = 0;
        cardRequest.callback = x3_saveCardRequestCallback;
        x3_xglMcRequest(x3_gSaveScreen->port, 8, &cardRequest, x3_gSaveScreen->scanBuffer);
        return;
    }
    switch (x3_gSaveScreen->uiState) {
    case 0: {
        struct McScreen *screen = x3_gSaveScreen;
        unsigned short cardResult = screen->fileList.portResult[screen->port];

        if ((unsigned short)(cardResult - 1) >= 2 && cardResult != 0xFF) {
            screen->messagePending = 0;
            x3_gSaveScreen->cardBusy = 0;
            x3_gSaveScreen->fadeStage = 0;
            x3_saveScreenHandleError(screen, cardResult);
            x3_gSaveScreen->cardReadPending = 0;
            x3_xglMcReset();
            x3_saveScreenShowSheet(x3_saveScreenFormatText(x3_messageTextGet(0x28C), x3_gSaveScreen->port + 1, 0), 1,
                                   x3_savePortMenuUpdate, x3_saveDialogAnswer);
        }
        break;
    }
    case 1:
        if (x3_gSaveScreen->fileList.scrollLimit == x3_gSaveScreen->fileList.shownPosition) {
            x3_gSaveScreen->cardBusy = 0;
            if (x3_gSaveScreen->clearDataFound != 0) {
                x3_seVoiceStartDefault(9);
                x3_saveScreenSetMenuAndDraw(x3_saveBonusNoticeMenu, x3_saveBonusNoticeDraw);
            } else {
                x3_saveScreenShowSheet(x3_messageTextGet(0x33C), 1, x3_savePortMenuUpdate, x3_saveDialogAnswer);
            }
        }
        break;
    case 2:
        x3_gSaveScreen->cardBusy = 0;
        x3_saveScreenShowSheet(x3_saveScreenFormatText(x3_messageTextGet(0x28C), x3_gSaveScreen->port + 1, 0), 1,
                               x3_savePortMenuUpdate, x3_saveDialogAnswer);
        break;
    }
    x3_mcFileListScrollStep(&x3_gSaveScreen->fileList, 1);
}

struct McScreen *x3_gSaveScreen = 0;
McCreateFileTable *x3_gSaveFileBuffer = 0;
char x3_gSaveIconEmptyTitleText[4] = {0};
char *x3_gSaveImagePath = x3_gSaveIconPathTemplateText;
u8 x3_gEpisodeTwoBonusFlag = 0;
