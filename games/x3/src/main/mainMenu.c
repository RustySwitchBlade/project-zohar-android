#include "common.h"
#include "x3_cheats.h"
#include "x3_frame.h"
#include "main/menuStatusWindows.h"
#include "main/partyRoster.h"
#include "main/pagedTable.h"
#include "main/keyGuide.h"
#include "main/mainMenu.h"
#include "main/optionsSceneReturn.h"
#include "main/systemMessageTable.h"
#include "main/padStatus.h"
#include "main/xgl_pad.h"
#include "main/fontQueue.h"
#include "main/xglFontDraw.h"
#include "main/battle_stats.h"
#include "main/game_movie.h"
#include "main/nml_model_set.h"
#include "main/runtime.h"
#include "main/sound_driver.h"
#include "main/xgl_pad.h"
#include "main/vibration.h"
#include "main/screenMonitor.h"
#include "main/poolBlock.h"
#include "main/gameLoopRuntime.h"
#include "main/gameLoop.h"
#include "main/xglFontEscape.h"
#include "main/shardField.h"
#include "main/skillBoardBackground.h"
#include "main/cameraActor.h"
#include "main/sheetFrame.h"
#include "main/helpLine.h"
#include "main/equipSkill.h"
#include "main/mcSaveImage.h"
#include "main/xglFontQueue.h"
#include "main/fontSprite.h"
#include "main/databaseScreen.h"
#include "main/segmentFile.h"
#include "main/xgl_cd.h"
#include "main/xgl_font.h"
#include "main/xgl_light.h"
#include "main/xgl_render.h"
#include "main/step_loop.h"
#include "main/xgl_thread.h"

/* The clear colour of the main menu: black with the scene's own alpha, which the menu never changed. */
#define MAIN_MENU_CLEAR_COLOR 0x80000000u
#include "main/memPool.h"
#include "x3_memory.h"
#include "ov02/battle_data_records.h"
#include "ov02/battle_text.h"
#include "ov02/battle_unit_slots.h"
#include "ov02/calc.h"
#include "ov02/exp_record.h"
#include "x3_text.h"
#include "x3_options_tabs.h"
#include "x3_autosave.h"

/* PagedTable.flags bit of the table that takes the pad. */
#define SCENE_RECORD_ACTIVE 0x8

void x3_systemMessageTableDisable(void);
void x3_menuBgClearSections(void);

/* The menu pool lives in the fixed window of the game memory layer (x3_memory.h). */
/* Defined over a partial view of the skill-board camera actor. */
void x3_skillBoardFadeIn(CameraActor *cameraActor);
void x3_skillBoardFadeOut(CameraActor *cameraActor);
void x3_skillBoardFadeUpdate(CameraActor *cameraActor);
void x3_skillBoardDrawModel(CameraActor *cameraActor);
void x3_skillBoardDrawPasses(CameraActor *cameraActor);

extern s8 x3_gVsyncsPerFrame;
/* Read as an array: a u8 scalar is reached gp-relative, the original addresses it with lui. */
#include "main/mcSaveImage.h" /* the option bytes are bytes of the save image */

/* An entry of gInventoryListEntries: the inventory category and the range of its item ids the list shows (items
   1..0x6B and 0x6C.. of category 1; 1..0x30, 0x31..0x60 and 0x61..0x80 of category 3). */
#define INVENTORY_LIST_CATEGORY_MASK 0xF
#define INVENTORY_LIST_SECOND_RANGE 0x10
#define INVENTORY_LIST_FIRST_RANGE 0x20
/* By list entry (INVENTORY_LIST_*): ten entries for roster 0, then ten for roster 1. */
s8 x3_gInventoryListEntries[20] = {
    0x01, 0x02, 0x03, 0x13, 0x23, 0x11, 0x04, 0x05, 0x06, 0x07,
    0x11, 0x04, 0x05, 0x06, 0x07, 0x01, 0x02, 0x03, 0x13, 0x23,
};
/* By inventory category: the last item id the list shows. */
u8 x3_gInventoryCategoryLastItem[8] = {0x00, 0xAE, 0x50, 0x80, 0x20, 0x10, 0x10, 0x2E};
/* The list kind of each entry of page 5's list: five entries for roster 0, then five for roster 1. */
s8 x3_gStatusPageListKinds[10] = {0, 1, 2, 3, 4, 0, 5, 4, 0, 0};

/* The menu block (mainMenuAllocate), used only here. */
static MainMenu *gMainMenu;
/* PORT: the key guide of the options page, further down. */
static void optionsPageKeyGuide(int moreHelp);
/* The follow-up actions mainMenuRun runs once the menu closes. */
s8 x3_gMainMenuExitActions = 0;
/* PORT: nonzero when the player chose the Save row (saves.save_anywhere), read by gameScene.c. */
int x3_gMainMenuSaveChosen = 0;
static int mainMenuSaveAllowed = 0;
static int mainMenuSaveShown = 0;

/* PORT: adds or removes the Save row at the end of the main list so toggling saves.save_anywhere in Options takes
 * effect as soon as the player returns to the main page. */
static void mainMenuSyncSaveRow(void) {
    PagedTable *pageTable = &gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table;
    int want = mainMenuSaveAllowed && x3_save_anywhere_on();

    if (want == mainMenuSaveShown) {
        return;
    }
    if (want) {
        x3_pagedTableAppend(pageTable, (void *)x3_save_anywhere_label(), PAGED_TABLE_KEY_FIXED_FRAME | 1);
        mainMenuSaveShown = 1;
    } else {
        x3_pagedTableSetCount(pageTable, pageTable->filledEntryCount - 1);
        mainMenuSaveShown = 0;
    }
}

/* Set / clear keyBits in entry keyIndex's key of keyTable. Written out in place (or with a table pointer local) the
   address goes to another register; an s32 keyBits keeps 0x8000 in a register (or, not ori). */
static inline void pagedTableKeySet(PagedTable *keyTable, s32 keyIndex, u16 keyBits) {
    if (keyTable->capacity != 0) {
        keyTable->entryKeys[keyIndex].flags |= keyBits;
    }
}

static inline void pagedTableKeyClear(PagedTable *keyTable, s32 keyIndex, u16 keyBits) {
    if (keyTable->capacity != 0) {
        keyTable->entryKeys[keyIndex].flags &= ~keyBits;
    }
}

/* Set / clear bits of a table's flags; plain flags |= / &= ~ in place did not match. */
static inline void tableSetFlags(PagedTable *table, s32 flags) {
    table->flags |= flags;
}

static inline void tableClearFlags(PagedTable *table, s32 flags) {
    table->flags &= ~flags;
}

/* Stores shouldSwap (nonzero: swap) in swapTargets; when the flag changes, the primary and secondary step goals trade
 * places. */
void x3_sceneSetSwapTargets(s32 shouldSwap) {
    MainMenu *menu = gMainMenu;
    s16 primaryTarget;
    u16 secondaryTarget;
    s32 swap;

    swap = shouldSwap > 0;
    if (menu->swapTargets != swap) {
        primaryTarget = menu->primaryStep.targetLevel;
        secondaryTarget = menu->secondaryStep.targetLevel;
        menu->swapTargets = swap;
        menu->secondaryStep.targetLevel = primaryTarget;
        menu->primaryStep.targetLevel = secondaryTarget;
    }
}

/* Sets the step goals of the field main menu: activeStepTarget goes to the primary step, or to the secondary step while
   swapTargets is set; the other step gets 0. */
void x3_sceneSetStepTargets(s32 activeStepTarget) {

    if (gMainMenu->swapTargets != 0) {
        x3_setSteppedTarget(&gMainMenu->primaryStep, 0);
        x3_setSteppedTarget(&gMainMenu->secondaryStep, activeStepTarget);
        return;
    }
    x3_setSteppedTarget(&gMainMenu->primaryStep, activeStepTarget);
    x3_setSteppedTarget(&gMainMenu->secondaryStep, 0);
}

/* Makes recordToActivate the menu's active record: the previous record loses SCENE_RECORD_ACTIVE, the new one gets it
   and its wavePhase is reset. A null record only clears the previous one. */
void x3_sceneSetActiveRecord(PagedTable *recordToActivate) {
    PagedTable *previousRecord;
    s32 previousStatusBits;
    s32 activeStatusBits;

    previousRecord = gMainMenu->activeRecord;
    if (previousRecord != 0) {
        previousStatusBits = previousRecord->flags & ~SCENE_RECORD_ACTIVE;
        previousRecord->flags = previousStatusBits;
    }
    gMainMenu->activeRecord = recordToActivate;
    if (recordToActivate != 0) {
        recordToActivate->wavePhase = 0;
        activeStatusBits = recordToActivate->flags | SCENE_RECORD_ACTIVE;
        recordToActivate->flags = activeStatusBits;
    }
}

/* Mirrors setupFlags bits 0x8 and 0x10 into controlBits bits 0x1 and 0x2, then forwards the request to
   keyGuideSetStandard. The menu pointer is read in each arm of the first test and kept for the second: the
   original loads the global once per arm and never again. */
void x3_sceneKeyGuideSetup(s32 setupFlags, const char *buttonText) {
    MainMenu *menu;

    if (setupFlags & 8) {
        menu = gMainMenu;
        menu->controlBits |= MAIN_MENU_CONTROL_ROSTER_KEYS;
    } else {
        menu = gMainMenu;
        menu->controlBits &= ~MAIN_MENU_CONTROL_ROSTER_KEYS;
    }
    if (setupFlags & 0x10) {
        menu->controlBits |= MAIN_MENU_CONTROL_MAIN_KEYS;
    } else {
        menu->controlBits &= ~MAIN_MENU_CONTROL_MAIN_KEYS;
    }
    x3_keyGuideSetStandard(setupFlags, buttonText);
}

/* Clears pendingMode and moves the requested mode into activeMode. */
void x3_sceneCommitMode(void) {
    gMainMenu->pendingMode = 0;
    gMainMenu->activeMode = gMainMenu->requestedMode;
}

/* Moves the cursor of rosterTable[0] one entry per step until its roster id is not one of the ids 8..12 the cursor may
   not select, and stores that id as the character of cameraActor. */
void x3_sceneRosterCursorSkipReserved(s32 stepBackward) {
    s32 rosterId;

    rosterId = x3_battleRosterEntryIdGet(gMainMenu->rosterTable[0].cursor, 0);
    while (rosterId >= BATTLE_ROSTER0_CURSOR_ENTRY_ID_LIMIT && rosterId < BATTLE_ROSTER1_FIRST_ENTRY_ID) {
        if (stepBackward != 0) {
            x3_pagedTableMoveCursor(&gMainMenu->rosterTable[0], -1);
        } else {
            x3_pagedTableMoveCursor(&gMainMenu->rosterTable[0], 1);
        }
        rosterId = x3_battleRosterEntryIdGet(gMainMenu->rosterTable[0].cursor, 0);
    }
    gMainMenu->skillBoardView.character = rosterId;
}

/* Sets controlBits 0x20 and marks (key flag disabled) every rosterTable entry whose roster id is one of 8..12. */
void x3_sceneLockRosterEntries(void) {
    s32 filledEntryCount = gMainMenu->rosterTable[0].filledEntryCount;
    s32 i;
    s32 id;

    gMainMenu->controlBits |= MAIN_MENU_CONTROL_ROSTER_LOCKED;
    for (i = 0; i < filledEntryCount; i++) {
        id = x3_battleRosterEntryIdGet(i, 0);
        if (id >= BATTLE_ROSTER0_CURSOR_ENTRY_ID_LIMIT && id < BATTLE_ROSTER1_FIRST_ENTRY_ID) {
            PagedTable *table = &gMainMenu->rosterTable[0];

            if (table->capacity != 0) {
                table->entryKeys[i].flags |= PAGED_TABLE_KEY_DISABLED;
            }
        }
    }
}

/* Clears controlBits 0x20 and the disabled key flag of every rosterTable entry. */
void x3_sceneUnlockRosterEntries(void) {
    s32 filledEntryCount = gMainMenu->rosterTable[0].filledEntryCount;
    s32 i;

    gMainMenu->controlBits &= ~MAIN_MENU_CONTROL_ROSTER_LOCKED;
    for (i = 0; i < filledEntryCount; i++) {
        PagedTable *table = &gMainMenu->rosterTable[0];
        /* plain flags &= ~PAGED_TABLE_KEY_DISABLED did not match */
        s32 disabledMask = ~PAGED_TABLE_KEY_DISABLED;

        if (table->capacity != 0) {
            table->entryKeys[i].flags &= disabledMask;
        }
    }
}

/* Forgets the field main menu and clears the buffer cursor, the payload sections and the memory-card options. */
void x3_sceneReset(void) {
    gMainMenu = 0;
    x3_systemMessageTableDisable();
    x3_menuBgClearSections();
    x3_xglMcOptionsReset();
    /* PORT: the options are the program's settings. */
    x3_xglMcOptionsApply();
}

/* Shows bodyText under titleText in the centred window; the callers pass messageTextGet results. */
void x3_sceneShowMessagePair(const char *bodyText, const char *titleText) {
    x3_xglFontSetAlphaScale(0x80);
    x3_xglFontResetState();
    x3_fontQueueColorState(0x40000000);
    x3_fontQueueSprite(CELL_GS_X(0), CELL_GS_Y(0), CELL_GS_X(0x200), CELL_GS_Y(0x1C0));
    x3_centeredTextWindowDraw(0x100, 0xA0, titleText, bodyText);
}

/* Shows message 0x139 as the body under message 0x5A as the title in the centred window. */
void x3_sceneShowMsgPair139(void) {
    const char *bodyText;
    const char *titleText;

    bodyText = x3_messageTextGet(0x139);
    titleText = x3_messageTextGet(0x5A);
    x3_sceneShowMessagePair(bodyText, titleText);
}

/* Shows message 0x1D1 as the body under message 0x5A as the title in the centred window. */
void x3_sceneShowMsgPair1D1(void) {
    const char *bodyText;
    const char *titleText;

    bodyText = x3_messageTextGet(0x1D1);
    titleText = x3_messageTextGet(0x5A);
    x3_sceneShowMessagePair(bodyText, titleText);
}

/* Shows message 0xD7 as the body under message 0x5A as the title in the centred window. */
void x3_sceneShowMsgPairD7(void) {
    const char *bodyText;
    const char *titleText;

    bodyText = x3_messageTextGet(0xD7);
    titleText = x3_messageTextGet(0x5A);
    x3_sceneShowMessagePair(bodyText, titleText);
}

/* Shows message 0xE5 as the body under message 0xE4 as the title in the centred window. */
void x3_sceneShowMsgPairE5(void) {
    const char *bodyText;
    const char *titleText;

    bodyText = x3_messageTextGet(0xE5);
    titleText = x3_messageTextGet(0xE4);
    x3_sceneShowMessagePair(bodyText, titleText);
}

/* Shows message 0xE7 as the body under message 0xE4 as the title in the centred window. */
void x3_sceneShowMsgPairE7(void) {
    const char *bodyText;
    const char *titleText;

    bodyText = x3_messageTextGet(0xE7);
    titleText = x3_messageTextGet(0xE4);
    x3_sceneShowMessagePair(bodyText, titleText);
}

/* Shows message 0xE8 as the body under message 0xE9 as the title in the centred window. */
void x3_sceneShowMsgPairE8(void) {
    const char *bodyText;
    const char *titleText;

    bodyText = x3_messageTextGet(0xE8);
    titleText = x3_messageTextGet(0xE9);
    x3_sceneShowMessagePair(bodyText, titleText);
}

/* Shows message 0x166 as the body under message 0xE4 as the title in the centred window. */
void x3_sceneShowMsgPair166(void) {
    const char *bodyText;
    const char *titleText;

    bodyText = x3_messageTextGet(0x166);
    titleText = x3_messageTextGet(0xE4);
    x3_sceneShowMessagePair(bodyText, titleText);
}

/* Shows message 0x167 as the body under message 0xE4 as the title in the centred window. */
void x3_sceneShowMsgPair167(void) {
    const char *bodyText;
    const char *titleText;

    bodyText = x3_messageTextGet(0x167);
    titleText = x3_messageTextGet(0xE4);
    x3_sceneShowMessagePair(bodyText, titleText);
}

/* Seeds the random generator from the clock and, when roster 0 has entries, allocates and clears the 0x10E0-byte
 * field main menu block. Returns 1 on success, 0 when roster 0 is empty. mainMenuScreenOpen passes its start options,
 * which are not read. */
s32 x3_mainMenuAllocate(s32 startOptions) {
    XglClock clock;
    MainMenu *menu;
    s32 rosterZeroCount;
    s32 succeeded;

    x3_xglClockReadBcd(&clock);
    x3_xglFRandSeed(clock.second);
    rosterZeroCount = x3_battleRosterEntryIdCountGet(0);
    succeeded = rosterZeroCount;
    if (succeeded != 0) {
        x3_menuDrawListInit();
        x3_pagedTablePoolInit();
        x3_xglPadSetRepeat(0, 0xF000, 0x12C, 3);
        menu = x3_memPoolAlloc(sizeof(MainMenu));
        gMainMenu = menu;
        memset(menu, 0, sizeof(MainMenu));
        x3_systemMessageTableEnable();
        succeeded = 1;
    }
    return succeeded;
}

/* Sets the flags of a roster table pair: 0x1 on the roster table, 0x11 on its pick table. A helper because the
   original takes both table addresses first; the four field statements in place fold the offsets into the loads. */
static inline void rosterTablePairFlagsSet(PagedTable *rosterTable, PagedTable *pickTable) {
    rosterTable->flags |= 1;
    pickTable->flags |= 0x11;
}

/* Start options of mainMenuInit (startOptions bits). */
#define MAIN_MENU_START_ROSTER 0x1
#define MAIN_MENU_START_AUTOPLAY 0x2
#define MAIN_MENU_START_SEGMENT_FILE 0x4
#define MAIN_MENU_START_DATABASE 0x8

/* Opens the field main menu: the roster and roster-pick tables of both rosters, the tables of every page, the main
   list (entry 6 only when the roster is unlocked, entry 9 only during a scene return), the draw callbacks and
   page 0. Start options: 0x1 the roster the menu opens on, 0x2 autoplay from the gated entry, 0x4 the main list
   starts on entry 6 with the message window, 0x8 on the entry after it. */
void x3_mainMenuInit(s32 startOptions) {
    PagedTable *pageTable;
    s32 i;
    s32 itemId;
    s32 openRoster;
    s32 autoplay;
    s32 systemEntryRequested;
    s32 startCursor;

    autoplay = startOptions & MAIN_MENU_START_AUTOPLAY;
    x3_inventoryMoneyAdd(0);
    startCursor = 0;
    if (autoplay) {
        x3_gBattleRosterTable.unlockFlags |= 2;
    }
    x3_xglRenderClearColor(MAIN_MENU_CLEAR_COLOR);
    gMainMenu->pageUpdate = 0;
    gMainMenu->activeRecord = 0;
    x3_pagedTableInit(&gMainMenu->rosterTable[0], 7);
    x3_pagedTableSetPageSizes(&gMainMenu->rosterTable[0], 7, 0);
    x3_pagedTableInit(&gMainMenu->rosterPickTable[0], 7);
    x3_pagedTableSetPageSizes(&gMainMenu->rosterPickTable[0], 7, 0);
    for (i = 0; i < x3_battleRosterEntryIdCountGet(0); i++) {
        x3_pagedTableAppend(&gMainMenu->rosterTable[0], PAGED_TABLE_VALUE(i), 2);
        x3_pagedTableAppend(&gMainMenu->rosterPickTable[0], PAGED_TABLE_VALUE(i), 2);
    }
    rosterTablePairFlagsSet(&gMainMenu->rosterTable[0], &gMainMenu->rosterPickTable[0]);
    x3_pagedTableInit(&gMainMenu->rosterTable[1], 4);
    x3_pagedTableSetPageSizes(&gMainMenu->rosterTable[1], 4, 0);
    x3_pagedTableInit(&gMainMenu->rosterPickTable[1], 4);
    x3_pagedTableSetPageSizes(&gMainMenu->rosterPickTable[1], 4, 0);
    for (i = 0; i < x3_battleRosterEntryIdCountGet(1); i++) {
        x3_pagedTableAppend(&gMainMenu->rosterTable[1], PAGED_TABLE_VALUE(i), 2);
        x3_pagedTableAppend(&gMainMenu->rosterPickTable[1], PAGED_TABLE_VALUE(i), 2);
    }
    rosterTablePairFlagsSet(&gMainMenu->rosterTable[1], &gMainMenu->rosterPickTable[1]);
    openRoster = startOptions & MAIN_MENU_START_ROSTER;
    x3_pagedTableSeek(&gMainMenu->rosterTable[0], x3_gSaveGameHeader.menuCursors[1]);
    x3_pagedTableSeek(&gMainMenu->rosterTable[1], x3_gSaveGameHeader.menuCursors[2]);
    x3_pagedTableInit(&gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table, 10);
    x3_pagedTableInit(&gMainMenu->pages[MAIN_MENU_PAGE_EQUIP].lists[0].table, 6);
    x3_pagedTableInit(&gMainMenu->pages[MAIN_MENU_PAGE_EQUIP].lists[1].table, 0x100);
    x3_pagedTableInit(&gMainMenu->pages[MAIN_MENU_PAGE_STATUS].lists[0].table, 3);
    x3_pagedTableInit(&gMainMenu->pages[MAIN_MENU_PAGE_STATUS].lists[1].table, 0x80);
    x3_pagedTableInit(&gMainMenu->pages[MAIN_MENU_PAGE_ROSTER_ORDER].lists[0].table, 3);
    x3_pagedTableInit(&gMainMenu->pages[MAIN_MENU_PAGE_ROSTER_ORDER].lists[1].table, 8);
    x3_pagedTableInit(&gMainMenu->pages[MAIN_MENU_PAGE_ITEM].lists[0].table, 0x38);
    x3_pagedTableInit(&gMainMenu->pages[MAIN_MENU_PAGE_ITEM].lists[1].table, 0xC0);
    x3_pagedTableInit(&gMainMenu->pages[MAIN_MENU_PAGE_ETHER].lists[0].table, 10);
    x3_pagedTableInit(&gMainMenu->pages[MAIN_MENU_PAGE_SKILL_BOARD].lists[0].table, 2);
    x3_pagedTableInit(&gMainMenu->pages[MAIN_MENU_PAGE_SKILL_BOARD].lists[1].table, 0x40);
    x3_pagedTableInit(&gMainMenu->pages[MAIN_MENU_PAGE_OPTIONS].lists[0].table, 8);
    x3_pagedTableInit(&gMainMenu->inventoryTable, 0x200);

    /* the main list: entry n opens page n + 1; i counts the positions filled so far */
    pageTable = &gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table;
    x3_pagedTableSetPageSizes(pageTable, 10, 0);
    i = 0;
    x3_pagedTableAppend(pageTable, (void *)0, 5);
    i++;
    x3_pagedTableAppend(pageTable, (void *)1, 5);
    if (openRoster) {
        pageTable->entryKeys[i].flags |= PAGED_TABLE_KEY_DISABLED;
    }
    i++;
    x3_pagedTableAppend(pageTable, (void *)2, 0x105);
    gMainMenu->gatedMainEntry = i;
    i++;
    systemEntryRequested = startOptions & MAIN_MENU_START_DATABASE;
    x3_pagedTableAppend(pageTable, (void *)3, 5);
    i++;
    x3_pagedTableAppend(pageTable, (void *)4, 5);
    i++;
    x3_pagedTableAppend(pageTable, (void *)5, 5);
    if (x3_battleRosterEntryIdCountGet(openRoster) < 2 || systemEntryRequested) {
        pageTable->entryKeys[i].flags |= PAGED_TABLE_KEY_DISABLED;
    }
    i++;
    if (x3_gBattleRosterTable.unlockFlags & 1) {
        x3_pagedTableAppend(pageTable, (void *)6, 5);
        if (startOptions & MAIN_MENU_START_SEGMENT_FILE) {
            startCursor = i;
        }
        i++;
    }
    x3_pagedTableAppend(pageTable, (void *)7, 5);
    if (systemEntryRequested) {
        startCursor = i;
    }
    x3_pagedTableAppend(pageTable, (void *)8, 5);
    if (GAME_LOOP_BLOCK->loopFlags & LOOP_FLAG_SCENE_RETURN) {
        x3_pagedTableAppend(pageTable, (void *)9, 0x8005);
    }
    mainMenuSaveShown = 0;
    mainMenuSaveAllowed =
        !(startOptions & (MAIN_MENU_START_AUTOPLAY | MAIN_MENU_START_SEGMENT_FILE | MAIN_MENU_START_DATABASE)) &&
        !(GAME_LOOP_BLOCK->loopFlags & LOOP_FLAG_SCENE_RETURN) && x3_save_anywhere_field_ready();
    mainMenuSyncSaveRow();
    x3_pagedTableSetTextBox(pageTable, 0, 0xAC, 0x19);
    pageTable->navOptions |= 0x100;
    x3_pagedTableSeek(pageTable, x3_gSaveGameHeader.menuCursors[0]);

    pageTable = &gMainMenu->pages[MAIN_MENU_PAGE_OPTIONS].lists[0].table;
    x3_pagedTableSetPageSizes(pageTable, 10, 0);
    x3_pagedTableAppend(pageTable, (void *)0, 2);
    x3_pagedTableAppend(pageTable, (void *)1, 2);
    x3_pagedTableAppend(pageTable, (void *)2, 2);
    x3_pagedTableAppend(pageTable, (void *)3, 2);
    x3_pagedTableAppend(pageTable, (void *)6, 2);
    x3_pagedTableSetTextBox(pageTable, 0, 0xC0, 0x16);
    pageTable->navOptions |= 0x80;

    /* the item page lists the held items of category 8, padded with hidden entries to 0x38 */
    pageTable = &gMainMenu->pages[MAIN_MENU_PAGE_ITEM].lists[0].table;
    x3_pagedTableSetPageSizes(pageTable, 9, 0xB0);
    for (i = 0; i < 0x7F; i++) {
        itemId = i + 1;
        if (x3_itemCountGet(8, itemId) > 0) {
            x3_pagedTableAppend(pageTable, PAGED_TABLE_VALUE(itemId), 2);
        }
    }
    for (i = pageTable->filledEntryCount; i < 0x38; i++) {
        x3_pagedTableAppend(pageTable, (void *)0, 0x102);
    }
    pageTable->flags |= 4;
    x3_pagedTableSetTextBox(pageTable, 0, 0x154, 0x16);

    for (i = MAIN_MENU_PAGE_COUNT - 1; i >= 0; i--) {
        gMainMenu->pageDraw[i] = 0;
    }
    gMainMenu->pageDraw[MAIN_MENU_PAGE_MAIN] = x3_mainPageDraw;
    gMainMenu->pageDraw[MAIN_MENU_PAGE_EQUIP] = x3_equipPageDraw;
    gMainMenu->pageDraw[MAIN_MENU_PAGE_STATUS] = x3_statusPageDraw;
    gMainMenu->pageDraw[7] = x3_segmentFilePageDraw;
    gMainMenu->pageDraw[8] = x3_databasePageDraw;
    gMainMenu->pageDraw[MAIN_MENU_PAGE_ROSTER_ORDER] = x3_rosterOrderPageDraw;
    gMainMenu->pageDraw[MAIN_MENU_PAGE_ITEM] = x3_itemPageDraw;
    gMainMenu->pageDraw[MAIN_MENU_PAGE_ETHER] = x3_etherPageDraw;
    gMainMenu->pageDraw[MAIN_MENU_PAGE_SKILL_BOARD] = x3_skillBoardPageDraw;
    gMainMenu->pageDraw[MAIN_MENU_PAGE_OPTIONS] = x3_optionsPageDraw;
    x3_keyGuideReset();
    x3_helpLineReset();
    x3_skillBoardFadeClear(&gMainMenu->skillBoardView);
    gMainMenu->openingTick = 0;
    gMainMenu->previousPage = 0;
    gMainMenu->currentPage = 0;
    gMainMenu->startPending = 0;
    gMainMenu->requestedMode = openRoster;
    gMainMenu->swapTargets = gMainMenu->requestedMode;
    x3_sceneSetStepTargets(0x80);
    x3_setSteppedValue(&gMainMenu->colorScaleStep, 0x80, 0x80);
    x3_skillBgLoadSections();
    if (x3_poolBlockLargestFree() > 0x1007FF) {
        gMainMenu->controlBits |= MAIN_MENU_CONTROL_SYNOPSIS;
    }
    x3_mainMenuSetPage(MAIN_MENU_PAGE_MAIN);
    if (autoplay) {
        x3_clearStatusBits(0xFFFF, 0xFFFF);
        gMainMenu->controlBits |= MAIN_MENU_CONTROL_AUTOPLAY;
        x3_pagedTableSeek(&gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table, gMainMenu->gatedMainEntry);
        return;
    }
    if (startOptions & (MAIN_MENU_START_SEGMENT_FILE | MAIN_MENU_START_DATABASE)) {
        x3_pagedTableSeek(&gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table, startCursor & 0xFFFF);
        if (startOptions & MAIN_MENU_START_SEGMENT_FILE) {
            gMainMenu->messageDraw = x3_sceneShowMsgPair167;
            x3_sceneSetActiveRecord(0);
            return;
        }
    }
}

/* Stores the cursors of the main list and the two rosters in gSaveGameHeader, waits for the CD, frees the menu block
   and clears the background colour. */
void x3_mainMenuFree(void) {
    x3_xglPadSetDefaults();
    x3_gSaveGameHeader.menuCursors[0] = gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table.cursor;
    x3_gSaveGameHeader.menuCursors[1] = gMainMenu->rosterTable[0].cursor;
    x3_gSaveGameHeader.menuCursors[2] = gMainMenu->rosterTable[1].cursor;
    x3_Vibration_Stop();
    while (x3_xglCdServiceIfPending()) {
        x3_menuFrameStep();
    }
    x3_skillBgFlushEmpty();
    x3_shardFieldRelease(&gMainMenu->backgroundBlock);
    x3_memPoolFree(gMainMenu);
    gMainMenu = 0;
    mainMenuSaveShown = 0;
    mainMenuSaveAllowed = 0;
    x3_statusCardShownStatSet(0);
    x3_xglRenderClearColor(MAIN_MENU_CLEAR_COLOR);
}

/* Draws one frame of the menu: the skill-board camera or the shard field, every page that still fades out, the
   previous and the current page, the two roster bars, the Yes/No prompt on the main list and, as openingTick
   passes 0x15, 0x31 and 0x51, the page counter, the frame and the help bar; then the message window. */
void x3_mainMenuDraw(void) {
    u32 openingAlpha;
    s32 page;
    s32 drawAlpha;
    s32 pageCount;
    s32 rosterDrawFlags;
    /* a byte: as an s32 masked with 0xFF the fades load the tick as a halfword and call the setter twice */
    u8 fadeAlpha;
    ScreenPoint position;

    if (gMainMenu->openingTick < 0x10) {
        openingAlpha = gMainMenu->openingTick << 3;
    } else {
        openingAlpha = 0x80;
    }
    x3_xglFontFlush();
    x3_xglFontSetDigitStep(0xA);
    x3_xglFontSetAlphaScale(0x80);
    x3_fontQueueSpriteReset();
    x3_skillBoardFadeUpdate(&gMainMenu->skillBoardView);
    if (gMainMenu->skillBoardView.steppedValues[0].level > 0) {
        /* the low byte of the level: "& 0xFF" loads the halfword and masks it */
        x3_xglFontSetAlphaScale((u8)gMainMenu->skillBoardView.steppedValues[0].level);
        x3_skillBoardDrawModel(&gMainMenu->skillBoardView);
        drawAlpha = 0x80 - gMainMenu->skillBoardView.steppedValues[0].level;
        if (drawAlpha > 0) {
            x3_xglFontSetAlphaScale(((openingAlpha * drawAlpha) >> 7) & 0xFF);
            /* shardFieldUpdate takes the ShardField view of the same block */
            x3_shardFieldUpdate((ShardField *)&gMainMenu->backgroundBlock);
        }
        x3_xglFontBindAtlas();
        x3_xglFontSetAlphaScale((u8)gMainMenu->skillBoardView.steppedValues[0].level);
        x3_skillBoardDrawPasses(&gMainMenu->skillBoardView);
    } else {
        x3_xglFontSetAlphaScale(openingAlpha & 0xFF);
        x3_shardFieldUpdate((ShardField *)&gMainMenu->backgroundBlock);
    }
    x3_xglFontSetAlphaScale(0x80);

    for (page = 0; page < MAIN_MENU_PAGE_COUNT; page++) {
        if (gMainMenu->currentPage != page && gMainMenu->previousPage != page && gMainMenu->pageDraw[page] != 0 &&
            gMainMenu->pages[page].drawAlpha != 0) {
            x3_xglFontResetState();
            gMainMenu->pageDraw[page]((u8)gMainMenu->pages[page].drawAlpha);
        }
        /* PORT: a draw run between two logic frames (x3_StepDrawRun) keeps drawAlpha at its shown value. */
        if (!x3_StepDrawRun) {
            s16 alphaBefore;

            x3_StepShownLogical(&gMainMenu->pages[page].drawAlpha);
            alphaBefore = gMainMenu->pages[page].drawAlpha;
            if (gMainMenu->currentPage == page) {
                gMainMenu->pages[page].drawAlpha += x3_gVsyncsPerFrame << 4;
                if (gMainMenu->pages[page].drawAlpha >= 0x80) {
                    gMainMenu->pages[page].drawAlpha = 0x80;
                }
            } else {
                gMainMenu->pages[page].drawAlpha -= x3_gVsyncsPerFrame << 4;
                if (gMainMenu->pages[page].drawAlpha <= 0) {
                    gMainMenu->pages[page].drawAlpha = 0;
                }
            }
            x3_StepShownMoved(&gMainMenu->pages[page].drawAlpha, X3_STEP_SHOWN_SHORT, &alphaBefore);
        } else {
            x3_StepShownAgain(&gMainMenu->pages[page].drawAlpha);
        }
    }

    drawAlpha = gMainMenu->pages[gMainMenu->previousPage].drawAlpha;
    if (gMainMenu->currentPage != gMainMenu->previousPage && gMainMenu->pageDraw[gMainMenu->previousPage] != 0 &&
        drawAlpha != 0) {
        x3_xglFontResetState();
        gMainMenu->pageDraw[gMainMenu->previousPage](drawAlpha & 0xFF);
    }
    drawAlpha = gMainMenu->pages[gMainMenu->currentPage].drawAlpha;
    if (gMainMenu->pageDraw[gMainMenu->currentPage] != 0 && drawAlpha != 0) {
        x3_xglFontResetState();
        gMainMenu->pageDraw[gMainMenu->currentPage](drawAlpha & 0xFF);
    }

    x3_xglFontSetColorScale(gMainMenu->colorScaleStep.level);
    if (gMainMenu->primaryStep.level != 0) {
        x3_xglFontResetState();
        x3_xglFontSetAlphaScale(gMainMenu->primaryStep.level & 0xFF);
        rosterDrawFlags = (gMainMenu->controlBits & MAIN_MENU_CONTROL_ROSTER_MARKS) >> 2;
        if (gMainMenu->controlBits & 0x80) {
            rosterDrawFlags |= 4;
        }
        x3_rosterCardsDraw(0xEF, rosterDrawFlags, &gMainMenu->rosterTable[0], &gMainMenu->rosterPickTable[0]);
    }
    if (gMainMenu->secondaryStep.level != 0) {
        x3_xglFontResetState();
        x3_xglFontSetAlphaScale(gMainMenu->secondaryStep.level & 0xFF);
        x3_rosterCardsDraw(0xEF, (gMainMenu->controlBits & MAIN_MENU_CONTROL_ROSTER_MARKS) ? 3 : 1,
                           &gMainMenu->rosterTable[1], &gMainMenu->rosterPickTable[1]);
    }
    x3_xglFontSetColorScale(0x80);
    x3_xglFontResetState();
    if (gMainMenu->currentPage == MAIN_MENU_PAGE_MAIN) {
        x3_choicePromptDraw(&gMainMenu->prompt, 0, 0xAE);
    }

    if (gMainMenu->openingTick > 0x14) {
        pageCount = gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table.filledEntryCount;
        if ((GAME_LOOP_BLOCK->loopFlags & LOOP_FLAG_SCENE_RETURN) || mainMenuSaveShown) {
            pageCount--;
        }
        if (gMainMenu->openingTick < 0x24) {
            fadeAlpha = (gMainMenu->openingTick - 0x14) << 3;
        } else {
            fadeAlpha = 0x80;
        }
        x3_xglFontSetAlphaScale(fadeAlpha);
        position.x = CELL_GS_X(0x1DB);
        position.y = CELL_GS_Y(0xB);
        /* PORT: the page counter keeps to the right edge of a wider picture. */
        x3_frame_anchor_set(ZR_ANCHOR_RIGHT);
        if (gMainMenu->currentPage != MAIN_MENU_PAGE_MAIN) {
            x3_pageTabsDraw(&position, gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table.cursor, pageCount,
                            x3_messageTextGet(PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(
                                                  &gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table)) +
                                              0x32));
        } else {
            x3_pageTabsDraw(&position, 0, pageCount, 0);
        }
        x3_frame_anchor_set(ZR_ANCHOR_CENTRE);
        x3_xglFontSetAlphaScale(0x80);
    }
    if (gMainMenu->openingTick > 0x30) {
        if (gMainMenu->openingTick < 0x40) {
            fadeAlpha = (gMainMenu->openingTick - 0x30) << 3;
        } else {
            fadeAlpha = 0x80;
        }
        x3_xglFontSetAlphaScale(fadeAlpha);
        x3_helpLineDrawRow(0x19F);
        x3_xglFontSetAlphaScale(0x80);
    }
    if (gMainMenu->openingTick > 0x50) {
        if (gMainMenu->openingTick < 0x60) {
            fadeAlpha = (gMainMenu->openingTick - 0x50) << 3;
        } else {
            fadeAlpha = 0x80;
        }
        x3_xglFontSetAlphaScale(fadeAlpha);
        x3_keyGuideDrawAt(0x18E - x3_helpLineGetOffset());
        x3_helpBarTextFlush();
    }
    if (gMainMenu->messageDraw != 0) {
        gMainMenu->messageDraw();
    }
    x3_xglFontSetAlphaScale(0x80);
}

/* Makes page current and enters it: clears the page's steps, fades and modes, then sets the page's update callback,
   pad record, roster bars and help text. Page 10 opens the Yes/No prompt over the main list instead. */
void x3_mainMenuSetPage(s32 page) {
    MainMenuPage *pageState;
    PagedTable *mainPageTable;
    s32 mainCursor;
    PagedTable *firstRoster;
    PagedTable *secondRoster;

    if (page == MAIN_MENU_PAGE_PROMPT) {
        gMainMenu->controlBits |= MAIN_MENU_CONTROL_PROMPT_OPEN;
        x3_choicePromptInit(&gMainMenu->prompt, x3_messageTextGet(0x310), 1, 0);
        x3_helpLineSetText(x3_messageTextGet(0x311));
        x3_sceneKeyGuideSetup(7, 0);
        /* the cursor is read before the capacity test: reading it inside the if loads it from mainPageTable after the
           branch */
        mainCursor = gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table.cursor;
        mainPageTable = &gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table;
        if (mainPageTable->capacity != 0) {
            mainPageTable->entryKeys[mainCursor].flags |= PAGED_TABLE_KEY_DIMMED;
        }
        x3_sceneSetActiveRecord(0);
        return;
    }
    gMainMenu->controlBits &= ~MAIN_MENU_CONTROL_PROMPT_OPEN;
    x3_rosterEntriesMarkApplicable(0);
    /* through pointers: indexed rosterTable[n].flags folds the offsets and moves the stores after the page change */
    firstRoster = &gMainMenu->rosterTable[0];
    secondRoster = &gMainMenu->rosterTable[1];
    firstRoster->flags &= ~0x40;
    secondRoster->flags &= ~0x40;
    gMainMenu->previousPage = gMainMenu->currentPage;
    gMainMenu->currentPage = page;
    pageState = &gMainMenu->pages[page];
    pageState->step = 0;
    pageState->previousStep = 0;
    pageState->roster = gMainMenu->requestedMode & 1;
    pageState->lists[0].mode = 0;
    pageState->lists[1].mode = 0;
    x3_setSteppedValue(&pageState->alpha, 0, 0);
    x3_setSteppedValue(&pageState->lists[0].fade, 0, 0);
    x3_setSteppedValue(&pageState->lists[1].fade, 0, 0);
    x3_setSteppedTarget(&gMainMenu->colorScaleStep, 0x80);
    x3_sceneUnlockRosterEntries();
    switch (page) {
    case MAIN_MENU_PAGE_MAIN:
    default:
        mainMenuSyncSaveRow();
        x3_sceneCommitMode();
        if (gMainMenu->controlBits & MAIN_MENU_CONTROL_SYNOPSIS) {
            x3_sceneKeyGuideSetup(0x27, gMainMenu->requestedMode != 0 ? 0 : x3_messageTextGet(0x24));
        } else {
            x3_sceneKeyGuideSetup(7, gMainMenu->requestedMode != 0 ? 0 : x3_messageTextGet(0x24));
        }
        x3_sceneSetActiveRecord(&gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table);
        gMainMenu->pageUpdate = x3_mainPageUpdate;
        x3_sceneSetSwapTargets(gMainMenu->requestedMode);
        x3_sceneSetStepTargets(0x80);
        x3_helpBarTextSet(0);
        break;
    case MAIN_MENU_PAGE_EQUIP:
        x3_sceneKeyGuideSetup(0x17, 0);
        x3_sceneSetActiveRecord(0);
        gMainMenu->pageUpdate = x3_equipPageUpdate;
        x3_setSteppedValue(&gMainMenu->inventoryFade, 0, 0);
        x3_sceneSetSwapTargets(gMainMenu->requestedMode);
        x3_equipPageSetStep(1);
        x3_sceneLockRosterEntries();
        break;
    case MAIN_MENU_PAGE_STATUS:
        x3_sceneKeyGuideSetup(0x17, 0);
        x3_sceneSetActiveRecord(0);
        gMainMenu->pageUpdate = x3_statusPageUpdate;
        x3_sceneSetSwapTargets(gMainMenu->requestedMode);
        x3_statusPageSetStep(1);
        break;
    case MAIN_MENU_PAGE_ROSTER_ORDER:
        gMainMenu->pageUpdate = x3_rosterOrderPageUpdate;
        x3_sceneSetActiveRecord(0);
        x3_sceneSetSwapTargets(gMainMenu->requestedMode);
        if (gMainMenu->controlBits & MAIN_MENU_CONTROL_ROSTER_ORDER_RETURN) {
            x3_rosterOrderPageSetStep(1);
        } else {
            x3_rosterOrderPageSetStep(2);
        }
        break;
    case MAIN_MENU_PAGE_ITEM:
        gMainMenu->pageUpdate = x3_itemPageUpdate;
        x3_sceneSetActiveRecord(0);
        x3_sceneSetSwapTargets(gMainMenu->requestedMode);
        x3_itemPageSetStep(1);
        break;
    case MAIN_MENU_PAGE_ETHER:
        x3_sceneKeyGuideSetup(0x17, 0);
        gMainMenu->pageUpdate = x3_etherPageUpdate;
        x3_sceneSetActiveRecord(0);
        x3_sceneSetSwapTargets(gMainMenu->requestedMode);
        x3_etherPageSetStep(2);
        break;
    case MAIN_MENU_PAGE_SKILL_BOARD:
        x3_sceneKeyGuideSetup(0x17, 0);
        gMainMenu->pageUpdate = x3_skillBoardPageUpdate;
        x3_sceneSetActiveRecord(0);
        x3_sceneSetSwapTargets(0);
        x3_skillBoardPageSetStep(2);
        x3_sceneLockRosterEntries();
        break;
    case MAIN_MENU_PAGE_OPTIONS:
        /* PORT: the page opens on the game's options, and its key guide names the buttons of the tabs. */
        x3_options_tabs_open(optionsPageKeyGuide);
        gMainMenu->pageUpdate = x3_optionsPageUpdate;
        x3_sceneSetStepTargets(0);
        x3_sceneSetActiveRecord(&gMainMenu->pages[MAIN_MENU_PAGE_OPTIONS].lists[0].table);
        x3_setSteppedValue(&gMainMenu->pages[MAIN_MENU_PAGE_OPTIONS].alpha, 0, 0);
        if (x3_gSaveImage.cursorMemoryOff) {
            x3_pagedTableSeek(&gMainMenu->pages[MAIN_MENU_PAGE_OPTIONS].lists[0].table, 0);
        }
        break;
    case MAIN_MENU_PAGE_SEGMENT_FILE:
        x3_segmentFileInit();
        gMainMenu->pageUpdate = x3_segmentFilePageUpdate;
        x3_sceneSetActiveRecord(0);
        x3_sceneSetStepTargets(0);
        gMainMenu->controlBits |= MAIN_MENU_CONTROL_NO_EXIT;
        x3_helpBarTextSet(0);
        break;
    case MAIN_MENU_PAGE_DATABASE:
        x3_databaseScreenInit();
        x3_helpLineSetText(0);
        gMainMenu->pageUpdate = x3_databasePageUpdate;
        x3_sceneSetActiveRecord(0);
        x3_sceneSetStepTargets(0);
        gMainMenu->controlBits |= MAIN_MENU_CONTROL_NO_EXIT;
        x3_helpBarTextSet(0);
        break;
    }
}

/* Leaves the current page for page: shuts down what the old page started, resets the four roster tables (cursor
   unlit, bit 0x40 of altPageSize and bits 0x20/0x40 of flags cleared) and animates them for 8 frames, hands the
   page's draw alpha over and enters page, then the step the pending mode asks for. */
void x3_saveLoadMenuSwitchPage(s32 page) {
    MainMenu *menu;
    MainMenu *pendingMenu;
    PagedTable *roster0Pick;
    PagedTable *roster1Pick;
    PagedTable *roster0Table;
    PagedTable *roster1Table;
    s32 frame;
    s32 keepRosterBars;

    /* Never set; an unconditional reset did not match. */
    keepRosterBars = 0;

    switch (gMainMenu->currentPage) {
    case MAIN_MENU_PAGE_ITEM:
    case MAIN_MENU_PAGE_SKILL_BOARD:
        gMainMenu->controlBits &= ~0x80;
        x3_statusCardShownStatSet(0);
        break;
    case 7:
        gMainMenu->controlBits &= ~MAIN_MENU_CONTROL_NO_EXIT;
        x3_segmentFileRelease();
        break;
    case 8:
        gMainMenu->controlBits &= ~MAIN_MENU_CONTROL_NO_EXIT;
        x3_databaseScreenShutdown();
        break;
    }
    x3_sceneSetSwapTargets(gMainMenu->requestedMode);
    x3_sceneSetStepTargets(0x80);
    x3_setSteppedValue(&gMainMenu->skillBoardView.steppedValues[0], 0, 0);
    menu = gMainMenu;
    if (!keepRosterBars) {
        roster0Pick = &menu->rosterPickTable[0];
        roster1Pick = &menu->rosterPickTable[1];
        roster0Table = &menu->rosterTable[0];
        roster1Table = &menu->rosterTable[1];
        /* altPageSize is a u16; plain altPageSize &= ~0x40 did not match. */
        roster0Pick->flags |= PAGED_TABLE_CURSOR_UNLIT;
        roster0Pick->navOptions = (s16)roster0Pick->navOptions & ~0x40;
        roster1Pick->flags |= PAGED_TABLE_CURSOR_UNLIT;
        roster1Pick->navOptions = (s16)roster1Pick->navOptions & ~0x40;
        roster0Table->flags |= PAGED_TABLE_CURSOR_UNLIT;
        roster0Table->navOptions = (s16)roster0Table->navOptions & ~0x40;
        roster1Table->flags |= PAGED_TABLE_CURSOR_UNLIT;
        roster1Table->navOptions = (s16)roster1Table->navOptions & ~0x40;
        roster0Pick->flags &= ~0x60;
        roster1Pick->flags &= ~0x60;
        roster0Table->flags &= ~0x60;
        roster1Table->flags &= ~0x60;
    }
    for (frame = 0; frame < 8; frame++) {
        x3_pagedTableAnimateSlots(&gMainMenu->rosterPickTable[0]);
        x3_pagedTableAnimateSlots(&gMainMenu->rosterPickTable[1]);
        x3_pagedTableAnimateSlots(&gMainMenu->rosterTable[0]);
        x3_pagedTableAnimateSlots(&gMainMenu->rosterTable[1]);
    }
    gMainMenu->pages[page].drawAlpha = gMainMenu->pages[gMainMenu->currentPage].drawAlpha;
    gMainMenu->pages[gMainMenu->currentPage].drawAlpha = 0;
    /* Read through a local: reading gMainMenu->pendingMode directly did not match. */
    pendingMenu = gMainMenu;
    if (pendingMenu->pendingMode == 0) {
        x3_mainMenuSetPage(page);
    } else {
        switch (page) {
        case MAIN_MENU_PAGE_EQUIP:
            if (pendingMenu->pendingMode == 2) {
                x3_mainMenuSetPage(page);
                x3_equipPageSetStep(2);
                x3_equipPageSetStep(3);
            } else {
                x3_mainMenuSetPage(page);
                x3_equipPageSetStep(2);
            }
            break;
        case MAIN_MENU_PAGE_STATUS:
            if (pendingMenu->pendingMode == 2) {
                x3_mainMenuSetPage(page);
                x3_statusPageSetStep(2);
                x3_statusPageSetStep(3);
            } else {
                x3_mainMenuSetPage(page);
                x3_statusPageSetStep(2);
            }
            break;
        case MAIN_MENU_PAGE_SKILL_BOARD:
            if (pendingMenu->pendingMode == 2) {
                x3_mainMenuSetPage(page);
                x3_skillBoardPageSetStep(8);
            } else {
                x3_mainMenuSetPage(page);
            }
            break;
        case MAIN_MENU_PAGE_ROSTER_ORDER:
            x3_mainMenuSetPage(page);
            x3_rosterOrderPageSetStep(2);
            break;
        default: x3_mainMenuSetPage(page); break;
        /* one body shared with default did not match */
        case 8: x3_mainMenuSetPage(page); break;
        }
    }
    gMainMenu->pages[page].alpha.level = gMainMenu->pages[page].alpha.targetLevel;
    gMainMenu->pages[page].lists[0].fade.level = gMainMenu->pages[page].lists[0].fade.targetLevel;
    gMainMenu->pages[page].lists[1].fade.level = gMainMenu->pages[page].lists[1].fade.targetLevel;
}

/* The equip page slots: 0..4 are roster 0, 5..9 roster 1 (slot 10 is the skill list). */
#define EQUIP_SLOTS_PER_ROSTER 5

/* Update of the main list: shows the help text of the current entry and opens the page of a chosen entry; with
   the message window shown it only waits for it to be closed, with the prompt open for the answer. */
void x3_mainPageUpdate(s32 status, s32 statusBits) {
    PagedTable *table = &gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table;
    s32 isSaveEntry =
        mainMenuSaveShown && (x3_pagedTableGetKeyAt(table, table->cursor) & PAGED_TABLE_KEY_KIND_MASK) == 1;
    s32 entry = isSaveEntry ? -1 : PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(table));

    if (gMainMenu->messageDraw != 0) {
        x3_pagedTableAnimateSlots(table);
        if (x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
            x3_seVoiceStartDefault(8);
            gMainMenu->messageDraw = 0;
            x3_sceneSetActiveRecord(table);
            return;
        }
    } else if (gMainMenu->controlBits & MAIN_MENU_CONTROL_PROMPT_OPEN) {
        if (x3_choicePromptUpdate(&gMainMenu->prompt, 1)) {
            if (gMainMenu->prompt.state == 0) {
                gMainMenu->startPending = 2;
                x3_gMainMenuExitActions |= 2;
                x3_seVoiceStartDefault(7);
            } else {
                pagedTableKeyClear(&gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table,
                                   gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table.cursor, PAGED_TABLE_KEY_DIMMED);
                x3_mainMenuSetPage(MAIN_MENU_PAGE_MAIN);
                x3_seVoiceStartDefault(8);
            }
        }
    } else {
        x3_helpLineSetText(isSaveEntry ? x3_save_anywhere_help() : x3_messageTextGet(entry + 0xC8));
        x3_pagedTableAnimateSlots(table);
        if (status != 0) {
            if (status > 0) {
                gMainMenu->controlBits &= ~0x80;
                if (isSaveEntry) {
                    x3_gMainMenuSaveChosen = 1;
                    gMainMenu->startPending = 1;
                } else {
                    x3_mainMenuSetPage(entry + 1);
                }
            }
        } else if (x3_menuPadCancelPressed()) {
            x3_seVoiceStartDefault(7);
            gMainMenu->startPending = 1;
        }
        if (x3_menuPadStatusGet()->pressed & PAD_SQUARE) {
            if (gMainMenu->requestedMode == 0) {
                if (gMainMenu->controlBits & 0x80) {
                    gMainMenu->controlBits &= ~0x80;
                } else {
                    gMainMenu->controlBits |= 0x80;
                }
                x3_seVoiceStartDefault(6);
            }
        }
        if (gMainMenu->controlBits & MAIN_MENU_CONTROL_SYNOPSIS) {
            if ((x3_menuPadStatusGet()->pressed & (PAD_L2 | PAD_R2)) && !x3_xglCdGetServicePending()) {
                x3_gSaveImage.savedState.storyProgress = x3_storyProgressGet();
                x3_synopsisViewer(0);
            }
        }
        x3_choicePromptUpdate(&gMainMenu->prompt, 0);
    }
}

/* Draws page 0: the main list once the menu has been open 9 frames, then from frame 21 the guest caption box, the
   item count and the play time, fading in over frames 21 to 35. */
void x3_mainPageDraw(s32 rawAlpha) {
    s32 fontAlpha = rawAlpha & 0xFF;
    s32 fadeAlpha;
    XglClock clock;

    x3_fontQueueColorState(0x80808080);
    x3_xglFontSetAlphaScale(fontAlpha);
    if (gMainMenu->openingTick >= 9) {
        s32 listY = 0x2F;

        /* PORT: when Save adds a tenth row while a guest box sits at 0x120, lift the list so they do not touch. */
        if (mainMenuSaveShown && gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table.filledEntryCount > 9 &&
            (x3_gBattleRosterTable.firstGuestEntryId != 0 || x3_gBattleRosterTable.secondGuestEntryId != 0)) {
            listY = 0x1F;
        }
        x3_pagedTableDrawPage(&gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table, 0x10, listY,
                              gMainMenu->openingTick - 8);
    }
    if (gMainMenu->openingTick < 0x15) {
        return;
    }
    if (gMainMenu->openingTick < 0x24) {
        s32 fadeLevel = gMainMenu->openingTick - 0x14;

        /* scaled in its own statement: "(openingTick - 0x14) * 8" folds to "openingTick * 8 - 0xA0" */
        fadeLevel *= 8;
        fadeAlpha = ((fadeLevel * fontAlpha) >> 7) & 0xFF;
    } else {
        fadeAlpha = fontAlpha;
    }
    x3_xglFontSetAlphaScale(fadeAlpha);
    if (x3_gBattleRosterTable.firstGuestEntryId != 0 || x3_gBattleRosterTable.secondGuestEntryId != 0) {
        if (!(GAME_LOOP_BLOCK->loopFlags & LOOP_FLAG_SCENE_RETURN)) {
            /* the ids are read unsigned (lbu): the s8 fields alone load them signed */
            x3_rectDrawCaptionPairBox(0x11, 0x120, (u8)x3_gBattleRosterTable.firstGuestEntryId,
                                      (u8)x3_gBattleRosterTable.secondGuestEntryId);
        }
    }
    x3_labelledValueBoxDraw(0x11, 0x14A, x3_itemCountGet(0xA, 0));
    x3_xglClockReadBcd(&clock);
    x3_playTimeBoxDraw(0x11, 0x167, x3_xglClockDayTime2UInt(&clock) - x3_gSaveGameHeader.startTime);
    x3_xglFontSetAlphaScale(0x80);
}

/* Fills the equip page's detail list for the selected roster entry; the slots of roster 1 follow the five of
   roster 0. */
void x3_equipPageFillDetail(void) {
    MainMenu *menu = gMainMenu;
    PagedTable *detailTable = &menu->pages[MAIN_MENU_PAGE_EQUIP].lists[1].table;
    MainMenuPage *page = &menu->pages[MAIN_MENU_PAGE_EQUIP];
    s32 roster = page->roster;
    s32 cursor = page->lists[0].table.cursor;
    s32 slot;

    slot = cursor + EQUIP_SLOTS_PER_ROSTER;
    if (roster == 0) {
        slot = cursor;
    }
    x3_equipMenuTableFill(detailTable, x3_battleRosterEntryIdGet(menu->rosterTable[roster].cursor, roster),
                          gMainMenu->collectedIds, slot);
}

/* Formats message 0xF3 with the text of message 0x7B + messageOffset into sheetText and shows it as the sheet. */
void x3_sheetShowFormattedMessage(char *sheetText, s32 messageOffset) {
    const char *formatText;
    const char *entryText;

    formatText = x3_messageTextGet(0xF3);
    entryText = x3_messageTextGet(messageOffset + 0x7B);
    sprintf(sheetText, formatText, entryText);
    x3_helpLineSetText(0);
    x3_helpLineSetText(sheetText);
}

/* Fills table with the keys (category << 8) | item of the items held or worn: with recentOnly the aged entries from
   the newest one, otherwise every item of the ten categories of the roster's list. Nothing is done when the table
   already holds the same kind of list. */
void x3_inventoryTableBuild(PagedTable *table, s32 recentOnly, s32 roster) {
    AgedEntry entry;
    s32 i;
    s32 listEntry;
    s32 category;
    s32 firstItemId;
    s32 itemId;
    s32 lastItemId;

    if (gMainMenu->inventoryBuiltKind == recentOnly + 1) {
        return;
    }
    gMainMenu->inventoryBuiltKind = recentOnly + 1;
    x3_pagedTableSetPageSizes(table, 7, 0x30);
    if (recentOnly != 0) {
        for (i = 0; i < XGL_MC_AGED_ENTRY_COUNT; i++) {
            entry = *x3_xglMcTableGetAgedEntry(i);
            if (entry.category == 0 || entry.itemId == 0) {
                break;
            }
            if (x3_itemCountGet(entry.category, entry.itemId) > 0 ||
                x3_equipItemWornByParty(entry.category, entry.itemId)) {
                x3_pagedTableAppend(table, PAGED_TABLE_VALUE(((entry.category << 8) | entry.itemId)), 2);
            }
        }
    } else {
        for (i = 0; i < 10; i++) {
            listEntry = x3_gInventoryListEntries[roster ? i + 10 : i];
            category = listEntry & INVENTORY_LIST_CATEGORY_MASK;
            firstItemId = 1;
            lastItemId = x3_gInventoryCategoryLastItem[category] + 1;
            if (category == 1) {
                if (listEntry & INVENTORY_LIST_SECOND_RANGE) {
                    firstItemId = 0x6C;
                } else {
                    lastItemId = 0x6C;
                }
            } else if (category == 3) {
                if (listEntry & INVENTORY_LIST_SECOND_RANGE) {
                    firstItemId = 0x31;
                    lastItemId = 0x61;
                } else if (listEntry & INVENTORY_LIST_FIRST_RANGE) {
                    lastItemId = 0x31;
                } else {
                    firstItemId = 0x61;
                    lastItemId = 0x81;
                }
            }
            for (itemId = firstItemId; itemId < lastItemId; itemId++) {
                if (x3_itemCountGet(category, itemId) > 0 || x3_equipItemWornByParty(category, itemId)) {
                    x3_pagedTableAppend(table, PAGED_TABLE_VALUE(((category << 8) | itemId)), 2);
                }
            }
        }
    }
}

/* With a table: counts in applicableEntryCount the entries of the item's roster that can equip the table's current
   item, disables the others and marks the ones that wear it. Without one: clears both marks in both rosters. */
void x3_rosterEntriesMarkApplicable(PagedTable *table) {
    s32 category;
    s32 itemId;
    s32 roster;
    s32 entryCount;
    s32 i;
    s32 character;

    gMainMenu->applicableEntryCount = 0;
    if (table != 0 && table->filledEntryCount != 0) {
        x3_rosterEntriesMarkApplicable(0);
        /* itemId holds the whole key first: a separate key local moves the item id to another register */
        itemId = PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(table));
        category = itemId >> 8;
        itemId &= 0xFF;
        roster = x3_itemEquipSlotGet(category, itemId) >= EQUIP_SLOTS_PER_ROSTER;
        x3_sceneSetSwapTargets(roster);
        entryCount = x3_battleRosterEntryIdCountGet(roster);
        for (i = 0; i < entryCount; i++) {
            character = x3_battleRosterEntryIdGet(i, roster);
            if (x3_itemCharacterCanEquip(character, category, itemId)) {
                gMainMenu->applicableEntryCount++;
            } else {
                pagedTableKeySet(&gMainMenu->rosterTable[roster], i, PAGED_TABLE_KEY_DISABLED);
            }
            if (x3_equipItemIsWorn(character, category, itemId)) {
                pagedTableKeySet(&gMainMenu->rosterTable[roster], i, PAGED_TABLE_KEY_FIXED_FRAME);
            }
        }
    } else {
        /* a separate index: reusing roster here gives the roster of the item branch a lower register */
        s32 clearedRoster;

        for (clearedRoster = 0; clearedRoster < 2; clearedRoster++) {
            entryCount = x3_battleRosterEntryIdCountGet(clearedRoster);
            for (i = 0; i < entryCount; i++) {
                pagedTableKeyClear(&gMainMenu->rosterTable[clearedRoster], i,
                                   PAGED_TABLE_KEY_DISABLED | PAGED_TABLE_KEY_FIXED_FRAME);
            }
        }
    }
}

/* 1 when some entry of roster 0 or roster 1 can equip the item (category, itemId), else 0. */
s32 x3_rosterAnyCanEquip(s32 category, s32 itemId) {
    s32 roster;
    s32 character;
    s32 entryCount;
    s32 characterId;

    for (roster = 0; roster < 2; roster++) {
        entryCount = x3_battleRosterEntryIdCountGet(roster);
        for (character = 0; character < entryCount; character++) {
            characterId = x3_battleRosterEntryIdGet(character, roster);
            if (x3_itemCharacterCanEquip(characterId, category, itemId)) {
                return 1;
            }
        }
    }
    return 0;
}

/* Opens the equip page on the item (category << 8) | item: the roster shown, the item's slot in the list and the
   item in the detail list. */
void x3_equipPageSelectItem(u32 itemKey) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_EQUIP];
    PagedTable *detailTable;
    s32 itemId = itemKey & 0xFF;
    s32 slot;
    s32 entryCount;
    s32 i;

    /* the category stays in the parameter: a local for it copies the key to another register first */
    itemKey >>= 8;
    page->roster = gMainMenu->swapTargets & 1;
    x3_rosterEntriesMarkApplicable(0);
    x3_sceneLockRosterEntries();
    page->lists[0].mode = 0;
    x3_equipPageSetStep(3);
    slot = x3_itemEquipSlotGet(itemKey, itemId);
    if (slot >= EQUIP_SLOTS_PER_ROSTER) {
        x3_pagedTableSeek(&page->lists[0].table, (slot - EQUIP_SLOTS_PER_ROSTER) & 0xFFFF);
    } else {
        x3_pagedTableSeek(&page->lists[0].table, slot & 0xFFFF);
    }
    /* the index is cleared before the page step: "for (i = 0; ...)" clears it after setSteppedValue */
    i = 0;
    x3_equipPageSetStep(4);
    x3_setSteppedValue(&page->lists[1].fade, 0x80, 0x80);
    entryCount = page->lists[1].table.filledEntryCount;
    detailTable = &page->lists[1].table;
    while (i < entryCount) {
        if (itemId == PAGED_TABLE_INT(x3_pagedTableGetEntryAt(detailTable, i))) {
            x3_pagedTableSeek(detailTable, i & 0xFFFF);
            break;
        }
        i++;
    }
    x3_pagedTableUpdatePending(detailTable);
    x3_tiSheetCopyFields(&page->sheet, detailTable);
    gMainMenu->pendingMode = 0;
}

/* Stores equipPairSlotOpen(statusIndex) in statusOut; the status bits 0x1F are cleared when that result is nonzero
   and set when it is zero. */
void x3_equipPairSlotOpenStore(u8 *statusOut, s32 statusIndex) {
    s8 statusByte;

    statusByte = x3_equipPairSlotOpen(statusIndex);
    *statusOut = statusByte;
    /* kept: the original tests the low byte of the stored s8 (andi 0xFF) */
    if (statusByte & 0xFF) {
        x3_clearStatusBits(0x1F, 0);
        return;
    }
    x3_setStatusBits(0x1F, 0);
}

/* 1 when enabled is nonzero and pad 0 holds L2, R2, L1, R1 or Triangle, else 0. */
s32 x3_padButtonPressedIf(s32 enabled) {
    if (enabled && (x3_padGetPortData(0)->pressed & (PAD_L2 | PAD_R2 | PAD_L1 | PAD_R1 | PAD_TRIANGLE))) {
        return 1;
    }
    return 0;
}

/* Update of the equip page: animates its lists and fades, then steps the page's state machine on the status of
   the active table, the pad and the sheet. The equipment slot is the list cursor, plus 5 for roster 1 (the E.S.
   units: slot 9 is the part that bounds the unit skills, slot 10 the skill list). */
void x3_equipPageUpdate(s32 status, s32 statusBits) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_EQUIP];
    MainMenu *menu;
    PagedTable *inventoryTable;
    PagedTable *firstRosterTable;
    PagedTable *secondRosterTable;
    const char *text;
    s32 cursor;
    s32 slot;
    s32 character;
    s32 previousPartId;
    s32 entryCount;
    s32 i;

    if (page->lists[0].mode != 0) {
        x3_pagedTableAnimateSlots(&page->lists[0].table);
    }
    if (page->lists[1].mode != 0) {
        x3_pagedTableAnimateSlots(&page->lists[1].table);
    }
    x3_stepValueTowardTarget(&page->lists[0].fade);
    x3_stepValueTowardTarget(&page->lists[1].fade);
    x3_stepValueTowardTarget(&page->alpha);
    x3_stepValueTowardTarget(&gMainMenu->inventoryFade);

    switch (page->step) {
    case 1:
    case 5:
    case 6:
    case 11:
    default:
        if (page->lists[0].table.cursor >= 2) {
            x3_helpLineSetText(x3_messageTextGet(page->lists[0].table.cursor + 0x384));
        } else if (gMainMenu->requestedMode != 0) {
            x3_helpLineSetText(x3_messageTextGet(0xD6 - page->lists[0].table.cursor));
        } else {
            x3_helpLineSetText(x3_messageTextGet(page->lists[0].table.cursor + 0xD5));
        }
        if (status == 0) {
            break;
        }
        if (status > 0) {
            if (status > 2) {
                page->choice = status - 2;
                x3_equipPageSetStep(9);
            } else {
                page->choice = 0;
                /* the menu pointer is read in each arm: read once before the if, the load is hoisted above the
                   branch */
                if (status == 1) {
                    menu = gMainMenu;
                    page->roster = menu->requestedMode;
                } else {
                    menu = gMainMenu;
                    page->roster = 1 - menu->requestedMode;
                }
                menu->activeMode = page->roster;
                x3_equipPageSetStep(2);
            }
        } else {
            page->choice = 0;
            x3_mainMenuSetPage(0);
        }
        break;

    case 2:
        x3_helpLineSetText(x3_messageTextGet(page->roster + 0xF4));
        if (status != 0) {
            if (status > 0) {
                x3_equipPageSetStep(3);
            } else {
                x3_equipPageSetStep(1);
            }
        } else if (x3_menuPadConfirmPressed()) {
            x3_equipPageSetStep(7);
        }
        break;

    case 3:
        x3_helpLineSetText(x3_messageTextGet(0xF2));
        if (statusBits != 0) {
            gMainMenu->equipCursor[page->roster] = page->lists[0].table.cursor;
            slot = page->lists[0].table.cursor;
            if (page->roster) {
                slot += EQUIP_SLOTS_PER_ROSTER;
            }
            if (page->selectedEntry != 0) {
                if (slot < 2 || slot > 4) {
                    page->selectedEntry = 0;
                }
            }
            if (page->selectedEntry == 0 && (slot >= 2 && slot <= 4)) {
                x3_sceneKeyGuideSetup(0x1F, x3_messageTextGet(0x21));
            } else {
                x3_sceneKeyGuideSetup(0x1F, 0);
            }
        }
        slot = page->lists[0].table.cursor;
        if (page->roster) {
            slot += EQUIP_SLOTS_PER_ROSTER;
        }
        if (page->selectedEntry != 0) {
            if (slot < 2 || slot > 4) {
                page->selectedEntry = 0;
                x3_sceneKeyGuideSetup(0x1F, 0);
            }
        } else if (x3_menuPadStatusGet()->pressed & PAD_SQUARE) {
            if (slot >= 2 && slot <= 4) {
                page->selectedEntry = 1;
                x3_sceneKeyGuideSetup(0x1F, 0);
                x3_seVoiceStartDefault(6);
            }
        }
        if (page->lists[1].fade.level == 0) {
            page->lists[0].table.navOptions &= ~0x40;
        }
        if (status == 0) {
            break;
        }
        if (status > 0) {
            x3_equipPageSetStep(4);
            page->lists[0].table.navOptions &= ~0x40;
        } else {
            if (page->selectedEntry != 0) {
                page->selectedEntry = 0;
                x3_sceneKeyGuideSetup(0x1F, x3_messageTextGet(0x21));
                break;
            }
            gMainMenu->controlBits &= ~MAIN_MENU_CONTROL_ROSTER_MARKS;
            x3_equipPageSetStep(2);
            page->lists[0].table.navOptions &= ~0x40;
        }
        break;

    case 4:
        slot = page->lists[0].table.cursor;
        if (page->roster) {
            slot += EQUIP_SLOTS_PER_ROSTER;
        }
        if (slot == 10) {
            x3_helpLineSetText(x3_messageTextGet(0xE6));
        } else {
            x3_sheetShowFormattedMessage(gMainMenu->sheetText, slot);
        }
        if (gMainMenu->controlBits & MAIN_MENU_CONTROL_ROSTER_MOVED) {
            x3_equipPageFillDetail();
            x3_tiSheetCopyFields(&page->sheet, &page->lists[1].table);
        }
        if (x3_pagedTableUpdate(&page->lists[0].table, &status) != 0 && status == 0) {
            gMainMenu->equipCursor[page->roster] = page->lists[0].table.cursor;
            x3_equipPageSetStep(4);
            x3_seVoiceStartDefault(1);
            if (page->selectedEntry == 0) {
                slot = page->lists[0].table.cursor;
                if (page->roster) {
                    slot += EQUIP_SLOTS_PER_ROSTER;
                }
                if ((slot >= 2 && slot <= 4) || slot == 10) {
                    text = x3_messageTextGet(0x21);
                } else {
                    text = 0;
                }
                x3_sceneKeyGuideSetup(0x1F, text);
            }
        }
        x3_tiSheetCopyTrailingField(&page->sheet, &page->lists[1].table);
        slot = page->lists[0].table.cursor;
        if (page->roster) {
            slot += EQUIP_SLOTS_PER_ROSTER;
        }
        if (page->selectedEntry != 0) {
            if ((slot < 2 || slot > 4) && slot != 10) {
                page->selectedEntry = 0;
                x3_sceneKeyGuideSetup(0x1F, 0);
            }
        } else if (x3_menuPadStatusGet()->pressed & PAD_SQUARE) {
            if ((slot >= 2 && slot <= 4) || slot == 10) {
                page->selectedEntry = 1;
                x3_sceneKeyGuideSetup(0x1F, 0);
                x3_seVoiceStartDefault(6);
            }
        }
        if (x3_menuPadConfirmPressed() && page->lists[1].table.filledEntryCount != 0) {
            previousPartId = 0;
            character = x3_battleRosterEntryIdGet(gMainMenu->rosterTable[page->roster].cursor, page->roster);
            if (slot == 5) {
                previousPartId = *x3_equipSlotGet(character, 6);
            }
            if (x3_equipSlotCommand(character, slot,
                                    PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(&page->lists[1].table))) != 0) {
                x3_seVoiceStartDefault(2);
                x3_gMainMenuExitActions |= 1;
                x3_tiSheetCopyTrailingField(&page->sheet, &page->lists[1].table);
                if (slot == 9) {
                    if (x3_unitSkillsClear(character) != 0) {
                        x3_equipPageSetStep(8);
                    }
                } else if (slot == 5) {
                    if (previousPartId != *x3_equipSlotGet(character, 6)) {
                        x3_equipPageSetStep(8);
                    }
                }
                x3_equipPairSlotOpenStore(&gMainMenu->equipPairOpen, character);
            } else {
                x3_seVoiceStartDefault(3);
            }
            break;
        }
        if (x3_menuPadCancelPressed()) {
            if (page->selectedEntry != 0) {
                page->selectedEntry = 0;
                if ((slot >= 2 && slot <= 4) || slot == 10) {
                    text = x3_messageTextGet(0x21);
                } else {
                    text = 0;
                }
                x3_sceneKeyGuideSetup(0x1F, text);
            } else if (gMainMenu->equipPairOpen != 0) {
                x3_equipPageSetStep(12);
            } else if (page->choice != 0) {
                x3_equipPageSetStep(9);
            } else {
                x3_equipPageSetStep(3);
                page->lists[0].table.navOptions |= 0x40;
            }
        } else if (x3_padButtonPressedIf(gMainMenu->equipPairOpen) != 0) {
            x3_equipPageSetStep(12);
        }
        break;

    case 7:
        if (x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
            x3_seVoiceStartDefault(8);
            x3_equipPageSetStep(page->previousStep);
        }
        break;

    case 8:
    case 12:
        if (x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
            x3_seVoiceStartDefault(8);
            x3_equipPageSetStep(4);
        }
        break;

    case 9:
        x3_tiSheetCopyTrailingField(&gMainMenu->inventorySheet, &gMainMenu->inventoryTable);
        x3_pagedTableAnimateSlots(&gMainMenu->inventoryTable);
        x3_pagedTableAnimateSlots(&gMainMenu->rosterTable[0]);
        x3_pagedTableAnimateSlots(&gMainMenu->rosterTable[1]);
        if (statusBits != 0) {
            x3_rosterEntriesMarkApplicable(&gMainMenu->inventoryTable);
        }
        if (x3_menuPadConfirmPressed()) {
            if (gMainMenu->inventoryTable.filledEntryCount != 0) {
                if (gMainMenu->applicableEntryCount != 0) {
                    entryCount = gMainMenu->rosterTable[gMainMenu->swapTargets].filledEntryCount;
                    if ((x3_pagedTableGetKeyAt(&gMainMenu->rosterTable[gMainMenu->swapTargets],
                                               gMainMenu->rosterTable[gMainMenu->swapTargets].cursor) &
                         PAGED_TABLE_KEY_DISABLED)) {
                        for (i = 0; i < entryCount; i++) {
                            if (!(x3_pagedTableGetKeyAt(&gMainMenu->rosterTable[gMainMenu->swapTargets], i) &
                                  PAGED_TABLE_KEY_DISABLED)) {
                                /* the index is passed as a u16 (andi 0xFFFF), as every pagedTableSeek caller here */
                                x3_pagedTableSeek(&gMainMenu->rosterTable[gMainMenu->swapTargets], i & 0xFFFF);
                                break;
                            }
                        }
                    }
                    if (gMainMenu->applicableEntryCount == 1) {
                        character = x3_battleRosterEntryIdGet(gMainMenu->rosterTable[gMainMenu->swapTargets].cursor,
                                                              gMainMenu->swapTargets);
                        if (character >= 8 && character <= 12) {
                            x3_seVoiceStartDefault(3);
                            x3_equipPageSetStep(7);
                        } else {
                            x3_seVoiceStartDefault(2);
                            x3_equipPageSelectItem(
                                PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(&gMainMenu->inventoryTable)));
                        }
                        break;
                    }
                    /* the cursor is read before the table pointer exists: through the pointer it shares its base */
                    cursor = gMainMenu->inventoryTable.cursor;
                    inventoryTable = &gMainMenu->inventoryTable;
                    if (inventoryTable->capacity != 0) {
                        inventoryTable->entryKeys[cursor].flags |= PAGED_TABLE_KEY_DIMMED;
                    }
                    x3_seVoiceStartDefault(2);
                    x3_equipPageSetStep(10);
                }
            } else {
                x3_seVoiceStartDefault(3);
            }
        } else if (x3_menuPadCancelPressed()) {
            x3_rosterEntriesMarkApplicable(0);
            x3_sceneLockRosterEntries();
            /* two table pointers: indexing the global directly interleaves the two read-modify-writes */
            firstRosterTable = &gMainMenu->rosterTable[0];
            secondRosterTable = &gMainMenu->rosterTable[1];
            firstRosterTable->flags &= ~0x40;
            secondRosterTable->flags &= ~0x40;
            x3_seVoiceStartDefault(8);
            x3_equipPageSetStep(1);
        }
        break;

    case 10:
        if (status > 0) {
            character = x3_battleRosterEntryIdGet(gMainMenu->rosterTable[gMainMenu->swapTargets].cursor,
                                                  gMainMenu->swapTargets);
            if (character >= 8 && character <= 12) {
                x3_seVoiceStartDefault(3);
                x3_equipPageSetStep(7);
            } else {
                x3_seVoiceStartDefault(2);
                x3_equipPageSelectItem(PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(&gMainMenu->inventoryTable)));
            }
        } else if (status < 0) {
            x3_equipPageSetStep(9);
        }
        break;
    }
}

/* Enters step of page 4 (equip): 1 the page's choice list, 2 the roster table, 3 the slot list, 4 the detail list of
   the slot, 7, 8 and 12 a message pair, 9 the inventory with the roster marks, 10 the roster table over the
   inventory; then sets the help bar text of the step. */
void x3_equipPageSetStep(s32 step) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_EQUIP];
    PagedTable *detailTable;
    PagedTable *inventoryTable;
    MainMenu *menu;
    s32 slot;
    s32 count;
    s32 i;

    page->previousStep = page->step;
    page->step = step;
    gMainMenu->messageDraw = 0;
    if (step != 7) {
        x3_setSteppedTarget(&gMainMenu->inventoryFade, 0);
    }
    switch (step) {
    case 1:
    default:
        gMainMenu->controlBits &= ~MAIN_MENU_CONTROL_ROSTER_MARKS;
        page->roster = gMainMenu->activeMode & 1;
        x3_setSteppedTarget(&gMainMenu->colorScaleStep, 0x40);
        tableSetFlags(&gMainMenu->rosterTable[gMainMenu->swapTargets], PAGED_TABLE_CURSOR_UNLIT);
        x3_pagedTableSetPageSizes(&page->lists[0].table, 4, 0);
        for (i = 0; i < 2; i++) {
            if (gMainMenu->requestedMode) {
                x3_pagedTableAppend(&page->lists[0].table, x3_messageTextGet(0xD3 - i), 1);
            } else {
                x3_pagedTableAppend(&page->lists[0].table, x3_messageTextGet(i + 0xD2), 1);
            }
        }
        pagedTableKeySet(&page->lists[0].table, page->lists[0].table.filledEntryCount - 1, PAGED_TABLE_KEY_RULE);
        x3_pagedTableAppend(&page->lists[0].table, x3_messageTextGet(0x384), 1);
        x3_pagedTableAppend(&page->lists[0].table, x3_messageTextGet(0x385), 1);
        x3_pagedTableSetTextBox(&page->lists[0].table, 0, 0xB4, 0x19);
        if (page->choice != 0) {
            x3_pagedTableSeek(&page->lists[0].table, page->choice + 1);
        } else {
            x3_pagedTableSeek(&page->lists[0].table, gMainMenu->requestedMode ^ page->roster);
        }
        page->lists[0].mode = 1;
        x3_setSteppedTarget(&page->lists[0].fade, 0x80);
        if (x3_battleRosterEntryIdCountGet(1) == 0) {
            pagedTableKeySet(&page->lists[0].table, 1, PAGED_TABLE_KEY_DISABLED);
        }
        x3_sceneSetActiveRecord(&page->lists[0].table);
        gMainMenu->pendingMode = 0;
        break;
    case 2:
        x3_sceneKeyGuideSetup(0x17, 0);
        x3_sceneSetSwapTargets(page->roster);
        x3_setSteppedTarget(&gMainMenu->colorScaleStep, 0x80);
        x3_sceneSetStepTargets(0x80);
        tableClearFlags(&gMainMenu->rosterTable[page->roster], PAGED_TABLE_CURSOR_UNLIT);
        x3_sceneSetActiveRecord(&gMainMenu->rosterTable[page->roster]);
        x3_setSteppedTarget(&page->lists[0].fade, 0);
        x3_setSteppedTarget(&page->alpha, 0);
        page->lists[1].mode = 0;
        gMainMenu->pendingMode = 1;
        break;
    case 3:
        x3_sceneKeyGuideSetup(0x1F, 0);
        x3_sceneSetStepTargets(0);
        tableSetFlags(&gMainMenu->rosterTable[page->roster], PAGED_TABLE_CURSOR_UNLIT);
        if (page->lists[0].mode != 2) {
            count = page->roster ? 6 : 5;
            x3_pagedTableSetPageSizes(&page->lists[0].table, count, 0);
            for (i = 0; i < count; i++) {
                x3_pagedTableAppend(&page->lists[0].table, PAGED_TABLE_VALUE(i), 2);
            }
            x3_pagedTableSetTextBox(&page->lists[0].table, 0, 0xE0, 0x2F);
        }
        page->lists[0].table.navOptions &= ~0x88;
        if (x3_gCursorMemoryOff[0] == 0) {
            x3_pagedTableSeek(&page->lists[0].table, gMainMenu->equipCursor[page->roster]);
        }
        x3_sceneSetActiveRecord(&page->lists[0].table);
        page->lists[0].mode = 2;
        x3_setSteppedTarget(&page->lists[0].fade, 0x80);
        x3_setSteppedTarget(&page->lists[1].fade, 0);
        x3_setSteppedTarget(&page->alpha, 0x80);
        page->selectedEntry = 0;
        slot = page->lists[0].table.cursor;
        if (page->roster) {
            slot += 5;
        }
        if (slot >= 2 && slot <= 4) {
            x3_sceneKeyGuideSetup(0x1F, x3_messageTextGet(0x21));
        } else {
            x3_sceneKeyGuideSetup(0x1F, 0);
        }
        gMainMenu->pendingMode = 2;
        break;
    case 4:
        detailTable = &page->lists[1].table;
        if (page->previousStep != 8 && page->previousStep != 12) {
            x3_pagedTableSetPageSizes(detailTable, 0xA, 0x20);
            x3_equipPageFillDetail();
            x3_tiSheetCopyFields(&page->sheet, detailTable);
        }
        x3_sceneSetActiveRecord(detailTable);
        page->lists[0].table.navOptions |= 0x88;
        page->lists[0].mode = 2;
        x3_setSteppedTarget(&page->lists[0].fade, 0);
        x3_setSteppedTarget(&page->lists[1].fade, 0x80);
        slot = page->lists[0].table.cursor;
        if (page->roster) {
            slot += 5;
        }
        x3_sceneKeyGuideSetup(0x1F, (page->selectedEntry == 0 && ((slot >= 2 && slot <= 4) || slot == 0xA))
                                        ? x3_messageTextGet(0x21)
                                        : 0);
        page->sheet.originX = CELL_GS_X(0x110);
        page->sheet.originY = CELL_GS_Y(0x89);
        page->sheet.columns = 1;
        page->sheet.rows = 0xA;
        page->sheet.valueColumn = 2;
        page->sheet.valueColumnB = 2;
        if (page->roster) {
            if (page->lists[0].table.cursor == 4) {
                page->sheet.cellWidthA = 0x900;
                page->sheet.cellWidthB = 0x200;
                page->sheet.cellWidthC = 0x200;
                page->sheet.title = 0;
                page->sheet.messageText = x3_messageTextGet(0xE3);
                page->sheet.textB = x3_messageTextGet(0x53);
                page->lists[1].mode = 2;
                break;
            } else if (page->lists[0].table.cursor == 5) {
                page->sheet.cellWidthA = 0x900;
                page->sheet.cellWidthB = 0x200;
                page->sheet.cellWidthC = 0x200;
                page->sheet.title = 0;
                page->sheet.messageText = x3_messageTextGet(0xEF);
                page->sheet.textB = x3_messageTextGet(0x53);
                page->lists[1].mode = 3;
                break;
            }
        }
        page->sheet.cellWidthA = 0xB00;
        page->sheet.cellWidthB = 0x200;
        page->sheet.cellWidthC = 0;
        page->sheet.title = 0;
        page->sheet.messageText = x3_messageTextGet(0x53);
        page->sheet.textB = 0;
        page->lists[1].mode = 1;
        break;
    case 7:
        x3_sceneKeyGuideSetup(7, 0);
        x3_sceneSetActiveRecord(0);
        gMainMenu->messageDraw = x3_sceneShowMsgPairD7;
        break;
    case 8:
        slot = page->lists[0].table.cursor;
        if (page->roster) {
            slot += 5;
        }
        x3_sceneKeyGuideSetup(7, 0);
        x3_sceneSetActiveRecord(0);
        gMainMenu->messageDraw = (slot == 5) ? x3_sceneShowMsgPairE7 : x3_sceneShowMsgPairE5;
        break;
    case 12:
        x3_sceneKeyGuideSetup(6, 0);
        x3_sceneSetActiveRecord(0);
        gMainMenu->messageDraw = x3_sceneShowMsgPairE8;
        x3_seVoiceStartDefault(3);
        break;
    case 9:
        inventoryTable = &gMainMenu->inventoryTable;
        gMainMenu->controlBits |= MAIN_MENU_CONTROL_ROSTER_MARKS;
        x3_sceneKeyGuideSetup(0x17, 0);
        x3_helpLineSetText(x3_messageTextGet(0x38A));
        tableSetFlags(&gMainMenu->rosterTable[0], PAGED_TABLE_CURSOR_UNLIT | 0x40);
        tableSetFlags(&gMainMenu->rosterTable[1], PAGED_TABLE_CURSOR_UNLIT | 0x40);
        x3_sceneSetStepTargets(0x80);
        x3_setSteppedTarget(&page->lists[0].fade, 0);
        x3_setSteppedTarget(&page->alpha, 0);
        x3_setSteppedTarget(&gMainMenu->inventoryFade, 0x80);
        page->lists[1].mode = 0;
        x3_inventoryTableBuild(inventoryTable, page->choice == 2, gMainMenu->requestedMode);
        /* Using menu everywhere or gMainMenu everywhere did not match. */
        menu = gMainMenu;
        pagedTableKeyClear(&menu->inventoryTable, menu->inventoryTable.cursor, PAGED_TABLE_KEY_DIMMED);
        if (page->previousStep == 1) {
            if (x3_gCursorMemoryOff[0] != 0) {
                x3_pagedTableSeek(inventoryTable, 0);
                menu = gMainMenu;
            }
        }
        inventoryTable->flags |= 0x44;
        menu->inventorySheet.originX = CELL_GS_X(0x10);
        menu->inventorySheet.originY = CELL_GS_Y(0x5E);
        menu->inventorySheet.columns = 1;
        gMainMenu->inventorySheet.rows = 7;
        gMainMenu->inventorySheet.valueColumn = 2;
        gMainMenu->inventorySheet.valueColumnB = 2;
        gMainMenu->inventorySheet.cellWidthA = 0xB00;
        gMainMenu->inventorySheet.cellWidthB = 0x200;
        gMainMenu->inventorySheet.cellWidthC = 0;
        gMainMenu->inventorySheet.title = 0;
        gMainMenu->inventorySheet.messageText = x3_messageTextGet(0x53);
        gMainMenu->inventorySheet.textB = 0;
        x3_tiSheetCopyFields(&gMainMenu->inventorySheet, inventoryTable);
        x3_rosterEntriesMarkApplicable(inventoryTable);
        x3_setSteppedTarget(&gMainMenu->colorScaleStep, 0x80);
        x3_sceneSetActiveRecord(inventoryTable);
        break;
    case 10:
        x3_sceneKeyGuideSetup(0x17, 0);
        x3_helpLineSetText(x3_messageTextGet(gMainMenu->swapTargets + 0x38B));
        tableClearFlags(&gMainMenu->rosterTable[gMainMenu->swapTargets], PAGED_TABLE_CURSOR_UNLIT);
        x3_sceneSetActiveRecord(&gMainMenu->rosterTable[gMainMenu->swapTargets]);
        x3_setSteppedTarget(&gMainMenu->inventoryFade, 0x80);
        break;
    }
    if (page->step == 1) {
        x3_helpBarTextSet(x3_messageTextGet(3));
    } else if (page->step >= 9) {
        x3_helpBarTextSet(x3_messageTextGet(page->choice + 0x383));
    } else {
        x3_helpBarTextSet(x3_messageTextGet(page->roster + 0xD2));
    }
}

/* Draws an equip page: the slot row of the character (one cell per slot, the two arrows and a panel frame per
   cell), the detail list of the items for the selected slot with their values and counts, the slot list of
   the table, the character panel and the caption of the item shown. At step 4 the item under the cursor is put
   on for the stats panel and taken off again; the stats before it are kept in savedStats. */
void x3_equipPageDrawPanel(u8 rawAlpha, MainMenuPage *page, PagedTable *rosterTable, BattleStats *savedStats) {
    ScreenPoint arrowPos;
    ScreenPoint framePos;
    void (*captionDraw)(s32 x, s32 y, char *text, s32 width);
    s32 character;
    s32 slot;
    s32 slotKind;
    s32 i;
    u32 colour;
    s32 itemId;
    s32 shownItem;
    s32 fadeAlpha; /* s32: as a u8 the product lands in the argument register at the two fade sites */
    s32 rowY;
    BattleStats *liveStats;

    if (page->roster) {
        captionDraw = x3_entryTextBoxTallDrawKeepColour;
    } else {
        captionDraw = x3_entryTextBoxDrawKeepColour;
    }
    x3_fontQueueColorState(0x80808080);
    character = x3_battleRosterEntryIdGet(rosterTable->cursor, page->roster);
    slot = page->roster ? page->lists[0].table.cursor + 5 : page->lists[0].table.cursor;
    slotKind = x3_slotKindResolve(slot);

    if (page->lists[1].fade.level != 0) {
        fadeAlpha = (rawAlpha * page->lists[1].fade.level) >> 7;
        x3_xglFontSetAlphaScale(fadeAlpha & 0xFF);
        if (page->lists[1].mode != 0) {
            if (page->lists[1].mode == 3) {
                x3_sheetFrameDrawLabelColumn(&page->sheet);
            }
            for (i = 0; i < page->lists[0].table.filledEntryCount; i++) {
                x3_xglFontSetColorScale((x3_pagedTableGetSlotByte(&page->lists[0].table, i) >> 1) + 0x40);
                x3_fontQueueColorState(0x80808080);
                x3_fontDrawRectOfCell(CELL_GS_X(0x180 + i * 0x1E - page->lists[0].table.filledEntryCount * 15),
                                      CELL_GS_Y(0x2F), page->roster ? i + 5 : i);
            }
            x3_xglFontSetColorScale(x3_menuPulseMidGet() + 0x40);
            arrowPos.x = CELL_GS_X(0x180 - page->lists[0].table.filledEntryCount * 15 - 17);
            arrowPos.y = CELL_GS_Y(0x2F) + (7 << 4);
            x3_fontQueueColorState(0x80562E2D);
            x3_fontDrawRotatedSpriteU143(&arrowPos, 3, 0x110, 0x110);
            arrowPos.x = CELL_GS_X(0x180 + page->lists[0].table.filledEntryCount * 15);
            x3_fontDrawRotatedSpriteU143(&arrowPos, 1, 0x110, 0x110);
            x3_xglFontSetColorScale(0x80);
            for (i = 0; i < page->lists[0].table.filledEntryCount; i++) {
                framePos.x = CELL_GS_X(0x180 + i * 0x1E - page->lists[0].table.filledEntryCount * 15);
                framePos.y = CELL_GS_Y(0x2F);
                /* the slot byte is shifted as a 64-bit value; a 32-bit shift gives a different sequence */
                x3_fontQueueColorState(((u64)x3_pagedTableGetSlotByte(&page->lists[0].table, i) << 24) | 0x71802F);
                x3_fontDrawPanelFrame(&framePos, 0x1E0, 0x200);
            }
            x3_sheetFrameDrawGrid(&page->sheet);
            x3_sheetFrameDrawBox(&page->sheet);
            for (i = 0; i < page->lists[1].table.filledEntryCount; i++) {
                itemId = PAGED_TABLE_INT(x3_pagedTableGetEntryAt(&page->lists[1].table, i));
                if (x3_sheetFramePosition(0, &page->sheet, i) != 0) {
                    /* a first slot-byte read whose value is not used precedes the colour choice */
                    x3_pagedTableGetSlotByte(&page->lists[1].table, i);
                    colour = x3_pagedTableGetSlotByte(&page->lists[1].table, i) >= 0x11 ? 0x80767B5D : 0x80626262;
                    if (itemId != 0) {
                        if (slotKind == 2 && itemId >= 0x41) {
                            colour = 0x80284680;
                        }
                        if (slotKind == 7) {
                            if (x3_unitSkillHas(character, itemId)) {
                                colour = 0x807F4743;
                                x3_sheetFrameDrawMarker(&page->sheet, i);
                            } else if (x3_pagedTableGetKeyAt(&page->lists[1].table, i) & PAGED_TABLE_KEY_DISABLED) {
                                colour = x3_colorBlendAverage(0x80000000, colour);
                            }
                        } else {
                            if (x3_equipSlotGet(character, slot)[0] == itemId) {
                                colour = 0x807F4743;
                            } else if (x3_pagedTableGetKeyAt(&page->lists[1].table, i) & PAGED_TABLE_KEY_DISABLED) {
                                colour = x3_colorBlendAverage(0x80000000, colour);
                            }
                        }
                    }
                    x3_sheetFrameSetCellAlpha(&page->sheet, i, x3_pagedTableGetSlotByte(&page->lists[1].table, i) >> 1);
                    if (itemId != 0) {
                        x3_sheetFrameDrawText(&page->sheet, i, colour, x3_itemTextGet(slotKind, itemId, 0));
                        switch (slotKind) {
                        case 6:
                            x3_sheetFrameDrawValue(&page->sheet, i, colour,
                                                   x3_itemDataGet(6, itemId)->equipment.capacity);
                            x3_sheetFrameDrawValueB(&page->sheet, i, colour, x3_itemCountGet(6, itemId));
                            break;
                        case 7:
                            x3_sheetFrameDrawValue(&page->sheet, i, colour, x3_itemDataGet(7, itemId)->equipment.cost);
                            x3_sheetFrameDrawValueB(&page->sheet, i, colour, x3_itemCountGet(7, itemId));
                            break;
                        default:
                            x3_sheetFrameDrawValue(&page->sheet, i, colour, x3_itemCountGet(slotKind, itemId));
                            break;
                        }
                    } else {
                        x3_sheetFrameDrawText(&page->sheet, i, colour, x3_messageTextGet(0xF0));
                    }
                }
            }
            x3_xglFontResetState();
        }
    }

    if (page->lists[0].fade.level != 0) {
        fadeAlpha = (rawAlpha * page->lists[0].fade.level) >> 7;
        x3_xglFontSetAlphaScale(fadeAlpha & 0xFF);
        switch (page->lists[0].mode) {
        case 1: x3_pagedTableDrawPage(&page->lists[0].table, 0x10, 0x2F, 0x80); break;
        case 2:
            for (i = 0; i < page->lists[0].table.filledEntryCount; i++) {
                if (page->lists[1].mode != 1 || i != page->lists[0].table.cursor) {
                    x3_xglFontSetColorScale((x3_pagedTableGetSlotByte(&page->lists[0].table, i) >> 1) + 0x40);
                    x3_equipSlotRowDraw(0x110, 0x2F + i * 0x2F, character, page->roster ? i + 5 : i);
                }
            }
            x3_xglFontResetState();
            x3_xglFontSetColorScale(0x80);
            for (i = 0; i < page->lists[0].table.filledEntryCount; i++) {
                framePos.x = CELL_GS_X(0x110);
                framePos.y = CELL_GS_Y(0x2F + i * 0x2F);
                /* the slot byte is shifted as a 64-bit value; a 32-bit shift gives a different sequence */
                x3_fontQueueColorState(((u64)x3_pagedTableGetSlotByte(&page->lists[0].table, i) << 24) | 0x71802F);
                x3_fontDrawPanelFrame(&framePos, 0xE00, 0x2F0);
            }
            break;
        }
    }

    if (page->lists[1].mode != 0) {
        rowY = page->lists[0].table.cursor * 0x2F + 0x2F;
        rowY += ((0x5A - rowY) * page->lists[1].fade.level) >> 7;
        x3_xglFontSetAlphaScale(rawAlpha);
        x3_equipSlotRowDraw(0x110, rowY, character, slot);
    }

    if (page->alpha.level != 0) {
        if (page->selectedEntry != 0) {
            x3_xglFontSetColorScale(0x40);
        }
        x3_xglFontSetAlphaScale(((rawAlpha * page->alpha.level) >> 7) & 0xFF);
        x3_fontQueueColorState(0x80808080);
        if (page->roster) {
            if (rosterTable->cursor < 3) {
                x3_xglFontQueueFrameCapUpper(CELL_GS_X(0x18), CELL_GS_Y(0x40));
            } else {
                x3_xglFontQueueFrameCapLower(CELL_GS_X(0x18), CELL_GS_Y(0x40));
            }
            x3_characterPanelDraw(0x29, 0x2F, character);
        } else {
            if (rosterTable->cursor < 3) {
                x3_xglFontQueueFrameCapUpper(CELL_GS_X(0x11), CELL_GS_Y(0x35));
            } else {
                x3_xglFontQueueFrameCapLower(CELL_GS_X(0x11), CELL_GS_Y(0x35));
            }
            x3_characterStatusPanelDraw(0x42, 0x2F, character);
        }
        if (page->step == 4) {
            s32 wornItem;
            s32 pairedItem = 0;
            s32 savedHp = 0;
            s32 savedEp = 0;
            s32 needsRestore = 1;

            liveStats = x3_battleEntrySlot(character);
            *savedStats = *x3_unitGetValueById(character);
            wornItem = x3_equipSlotGet(character, slot)[0];
            shownItem = PAGED_TABLE_INT(x3_pagedTableGetEntryAt(&page->lists[1].table, page->lists[1].table.cursor));
            if (slot == 5) {
                pairedItem = x3_equipSlotGet(character, 6)[0];
            }
            if (slot == 6) {
                pairedItem = x3_equipSlotGet(character, 5)[0];
                needsRestore = x3_equipDescriptorGet(pairedItem)->pairedItemId == 0;
            }
            if (needsRestore != 0) {
                savedHp = liveStats->hp;
                savedEp = liveStats->ep;
                if (slot == 0xA) {
                    if (x3_unitSkillHas(character, shownItem)) {
                        needsRestore = 0;
                    } else if (x3_unitSkillInstallUnchecked(character, shownItem) == 0) {
                        needsRestore = 0;
                    }
                } else {
                    x3_equipSlotItemSet(character, slot, shownItem, 0);
                }
            }
            if (slotKind == 3) {
                x3_fontQueueColorState(0x80284680);
            } else {
                x3_fontQueueColorState(0x80626262);
            }
            if (shownItem != 0) {
                captionDraw(0x10, 0x121, x3_itemTextGet(slotKind, shownItem, 1), 0xE0);
            } else {
                captionDraw(0x10, 0x121, slotKind == 6 ? x3_messageTextGet(0xD4) : 0, 0xE0);
            }
            if (page->roster) {
                x3_statTableShortDraw(0x10, 0xA1, character, savedStats);
            } else {
                x3_statTableDraw(0x10, 0x8D, character, savedStats);
            }
            if (needsRestore != 0) {
                if (slot == 0xA) {
                    if (x3_unitSkillHas(character, shownItem)) {
                        x3_unitSkillRemove(character, shownItem);
                    }
                } else {
                    x3_equipSlotItemSet(character, slot, wornItem, 0);
                    if (slot == 5) {
                        x3_equipSlotItemSet(character, 6, pairedItem, 0);
                    }
                    if (slot == 6) {
                        x3_equipSlotItemSet(character, 5, pairedItem, 0);
                    }
                }
                liveStats->hp = savedHp;
                liveStats->ep = savedEp;
            }
            if (page->selectedEntry != 0) {
                x3_xglFontResetState();
                x3_xglFontSetColorScale(0x80);
                x3_poolEntryListDraw(0x10, 0x2F, slotKind, shownItem);
            }
        } else {
            shownItem = x3_equipSlotGet(character, slot)[0];
            if (page->roster) {
                x3_statTableShortDraw(0x10, 0xA1, character, 0);
            } else {
                x3_statTableDraw(0x10, 0x8D, character, 0);
            }
            if (slotKind == 3) {
                x3_fontQueueColorState(0x80284680);
            } else {
                x3_fontQueueColorState(0x80626262);
            }
            if (shownItem != 0 && slotKind != 7) {
                captionDraw(0x10, 0x121, x3_itemTextGet(slotKind, shownItem, 1), 0xE0);
            } else {
                captionDraw(0x10, 0x121, 0, 0xE0);
            }
            if (page->selectedEntry != 0) {
                x3_xglFontResetState();
                x3_xglFontSetColorScale(0x80);
                x3_poolEntryListDraw(0x10, 0x2F, slotKind, shownItem);
            }
        }
        if (page->selectedEntry != 0) {
            x3_xglFontSetColorScale(0x80);
        }
    }
    x3_xglFontSetAlphaScale(rawAlpha);
}

/* Draws the equip page, then, while the inventory list is faded in, the selected item's slot panel and name and
   every visible inventory entry with its name and count. Entries worn by the party get PAGED_TABLE_KEY_FIXED_FRAME,
   items no roster entry can equip PAGED_TABLE_KEY_DISABLED. */
void x3_equipPageDraw(s32 rawAlpha) {
    s32 alpha = rawAlpha & 0xFF;
    MainMenu *menu = gMainMenu;
    MainMenuPage *page = &menu->pages[MAIN_MENU_PAGE_EQUIP];
    PagedTable *inventoryTable;
    s32 category;
    /* holds the key (category << 8) | item until the split: a separate key local moves the item id to another
       register */
    s32 itemId;
    s32 entry;
    u32 colour;

    x3_equipPageDrawPanel(alpha, page, &menu->rosterTable[page->roster], &menu->savedStats);
    if (gMainMenu->inventoryFade.level == 0) {
        return;
    }
    inventoryTable = &gMainMenu->inventoryTable;
    x3_xglFontSetAlphaScale(((alpha * gMainMenu->inventoryFade.level) >> 7) & 0xFF);
    x3_xglFontResetState();
    if (inventoryTable->filledEntryCount != 0) {
        itemId = PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(inventoryTable));
    } else {
        itemId = 0;
    }
    category = itemId >> 8;
    itemId &= 0xFF;
    x3_equipSlotRowDraw(0x10, 0x2F, 0, x3_itemEquipSlotGet(category, itemId));
    if (category == 3) {
        x3_fontQueueColorState(0x80284680);
    } else {
        x3_fontQueueColorState(0x80626262);
    }
    x3_entryTextBoxTallDrawKeepColour(0x10, 0x12D, x3_itemTextGet(category, itemId, 1), 0xE0);
    x3_sheetFrameDrawGrid(&gMainMenu->inventorySheet);
    x3_sheetFrameDrawBox(&gMainMenu->inventorySheet);
    for (entry = 0; entry < inventoryTable->filledEntryCount; entry++) {
        itemId = PAGED_TABLE_INT(x3_pagedTableGetEntryAt(inventoryTable, entry));
        category = itemId >> 8;
        itemId &= 0xFF;
        if (x3_sheetFramePosition(0, &gMainMenu->inventorySheet, entry) == 0) {
            continue;
        }
        /* the first slot byte read is not used */
        x3_pagedTableGetSlotByte(inventoryTable, entry);
        colour = 0x80767B5D;
        if (x3_pagedTableGetSlotByte(inventoryTable, entry) < 0x11) {
            colour = 0x80626262;
        }
        if (x3_pagedTableGetKeyAt(inventoryTable, entry) & PAGED_TABLE_KEY_DIMMED) {
            x3_sheetFrameDrawHighlight(&gMainMenu->inventorySheet, entry, 0x5AF98980);
        } else {
            x3_sheetFrameSetCellAlpha(&gMainMenu->inventorySheet, entry,
                                      (x3_pagedTableGetSlotByte(inventoryTable, entry) >> 1) & 0xFF);
        }
        if (itemId == 0) {
            continue;
        }
        if (x3_equipItemWornByParty(category, itemId)) {
            if (inventoryTable->capacity != 0) {
                inventoryTable->entryKeys[entry].flags |= PAGED_TABLE_KEY_FIXED_FRAME;
            }
        } else {
            if (inventoryTable->capacity != 0) {
                inventoryTable->entryKeys[entry].flags &= ~PAGED_TABLE_KEY_FIXED_FRAME;
            }
        }
        if (!x3_rosterAnyCanEquip(category, itemId)) {
            if (inventoryTable->capacity != 0) {
                inventoryTable->entryKeys[entry].flags |= PAGED_TABLE_KEY_DISABLED;
            }
        }
        if (x3_pagedTableGetKeyAt(inventoryTable, entry) & PAGED_TABLE_KEY_DIMMED) {
            colour = 0x807C4440;
        } else if (x3_pagedTableGetKeyAt(inventoryTable, entry) & PAGED_TABLE_KEY_FIXED_FRAME) {
            colour = 0x807F4743;
        } else if (category == 2 && itemId >= 0x41) {
            colour = 0x80284680;
        }
        if (x3_pagedTableGetKeyAt(inventoryTable, entry) & PAGED_TABLE_KEY_DISABLED) {
            colour = x3_colorBlendAverage(0x80000000, colour);
        }
        x3_sheetFrameDrawText(&gMainMenu->inventorySheet, entry, colour, x3_itemTextGet(category, itemId, 0));
        x3_sheetFrameDrawValue(&gMainMenu->inventorySheet, entry, colour, x3_itemCountGet(category, itemId));
    }
}

/* 1 when page 5's selection can be confirmed: list kind 5, or list kind 0 with the detail cursor at 2 or more on
   roster 0; never while choice is set. */
s32 x3_statusPageCanConfirm(void) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_STATUS];
    s32 kindIndex = page->selectedEntry;
    s32 listKind;
    s32 canConfirm;

    if (page->roster) {
        kindIndex += 5;
    }
    listKind = x3_gStatusPageListKinds[kindIndex];
    canConfirm = 0;
    if (page->choice == 0) {
        if (listKind == 5 || (listKind == 0 && page->lists[1].table.cursor >= 2 && !page->roster)) {
            canConfirm = 1;
        }
    }
    return canConfirm;
}

/* 1 when one of the learn groups 1..0x3C gives character 1..12 the entry (kind, id). */
s32 x3_learnGroupHasEntry(s32 character, s32 kind, s32 id) {
    s32 groupNumber;
    LearnGroup *group;

    if (character != 0 && character < 13) {
        character--;
        groupNumber = 1;
        /* Entered at the test: a plain for loop did not match. */
        switch (0) {
            do {
                group = x3_battleLevelLearnEntryGet(groupNumber);
                if (group != 0 && group->entries[character].kind == kind && group->entries[character].id == id) {
                    return 1;
                }
                groupNumber++;
            case 0:;
            } while (groupNumber < 0x3D);
        }
    }
    return 0;
}

/* Fills page 5's detail list with what the selected roster entry has of one list kind, keeps the detail cursor and
   lays out the frame sheet of the list. */
void x3_statusPageListBuild(s32 listKind) {
    MainMenu *menu = gMainMenu;
    MainMenuPage *page = &menu->pages[MAIN_MENU_PAGE_STATUS];
    s32 entryCount = 0;
    PagedTable *detailTable = &page->lists[1].table;
    s32 character = x3_battleRosterEntryIdGet(menu->rosterTable[page->roster].cursor, page->roster);
    s32 savedCursor = detailTable->cursor;
    BattleStats *stats;
    LearnGroup *group;
    s32 row;
    s32 column;
    s32 kindIndex;
    s32 i;
    /* Locals, not constants in the ternary: `? 2 : PAGED_TABLE_KEY_FIXED_FRAME | 2` did not match. */
    s32 baseKey;
    s32 fixedKey;

    switch (listKind) {
    /* list kind 0 and any other: a case 0 label next to default changes the switch dispatch */
    default:
        for (i = 0; i < 5; i++) {
            x3_pagedTableSetEntry(detailTable, entryCount++, PAGED_TABLE_VALUE((page->roster ? i + 5 : i)), 2);
        }
        break;
    case 1:
        for (i = 0; i <= SLOT_NUMBER_COUNT; i++) {
            baseKey = 2;
            fixedKey = baseKey | PAGED_TABLE_KEY_FIXED_FRAME;
            if (x3_etherIsLearned(character, i)) {
                x3_pagedTableSetEntry(detailTable, entryCount++, PAGED_TABLE_VALUE(i),
                                      x3_learnGroupHasEntry(character, GROUP_KIND_ETHER, i) == 0 ? baseKey : fixedKey);
            }
        }
        break;
    case 2:
        for (i = 0; i <= ITEM_NUMBER_COUNT; i++) {
            baseKey = 2;
            fixedKey = baseKey | PAGED_TABLE_KEY_FIXED_FRAME;
            if (x3_techAttackIsLearned(character, i)) {
                x3_pagedTableSetEntry(detailTable, entryCount++, PAGED_TABLE_VALUE(i),
                                      x3_learnGroupHasEntry(character, GROUP_KIND_TECH_ATTACK, i) == 0 ? baseKey
                                                                                                       : fixedKey);
            }
        }
        break;
    case 3:
        stats = x3_unitGetValueById(character);
        for (i = 1; i < 0x3D; i++) {
            group = x3_battleLevelLearnEntryGet(i);
            if (group != 0 && group->entries[character - 1].kind == GROUP_KIND_SKILL && i <= stats->expLevel) {
                x3_pagedTableSetEntry(detailTable, entryCount++, PAGED_TABLE_VALUE(group->entries[character - 1].id),
                                      PAGED_TABLE_KEY_FIXED_FRAME | 2);
            }
        }
        for (i = 0; i < 4; i++) {
            for (row = 0; row < 8; row++) {
                for (column = 0; column < 4; column++) {
                    if (x3_skillBoardNodeTypeGet(character, i, row, column) == 0 &&
                        x3_skillBoardNodeValueGet(character, i, row, column) > 0 &&
                        x3_skillBoardRowBitTest(character, i, row, column)) {
                        x3_pagedTableSetEntry(detailTable, entryCount++,
                                              PAGED_TABLE_VALUE(x3_skillBoardNodeValueGet(character, i, row, column)),
                                              2);
                    }
                }
            }
        }
        break;
    case 4:
        for (i = 0; i <= ACTION_KEY_NUMBER_COUNT; i++) {
            baseKey = 2;
            fixedKey = baseKey | PAGED_TABLE_KEY_FIXED_FRAME;
            if (x3_specialAttackIsLearned(character, i)) {
                x3_pagedTableSetEntry(detailTable, entryCount++, PAGED_TABLE_VALUE(i),
                                      x3_learnGroupHasEntry(character, GROUP_KIND_SPECIAL_ATTACK, i) == 0 ? baseKey
                                                                                                          : fixedKey);
            }
        }
        break;
    case 5:
        for (i = 0; i < 10; i++) {
            s16 *slot = x3_equipSlotGet(character, i + 10);

            if (*slot != 0) {
                x3_pagedTableSetEntry(detailTable, entryCount++, PAGED_TABLE_VALUE(*slot), 2);
            }
        }
        break;
    }
    detailTable->flags |= 4;
    detailTable->navOptions |= 0x80;
    x3_pagedTableSetCount(detailTable, entryCount);
    x3_pagedTableSeek(detailTable, savedCursor);
    x3_tiSheetCopyFields(&page->sheet, detailTable);
    kindIndex = page->selectedEntry;
    if (page->roster) {
        kindIndex += 5;
    }
    x3_helpLineSetText(x3_messageTextGet(x3_gStatusPageListKinds[kindIndex] + 0x104));
    if (x3_statusPageCanConfirm()) {
        x3_sceneKeyGuideSetup(0x1B, x3_messageTextGet(0x21));
    } else {
        x3_sceneKeyGuideSetup(0x1B, 0);
    }
    if (listKind == 4) {
        page->sheet.originX = CELL_GS_X(0x110);
        page->sheet.originY = CELL_GS_Y(0x4B);
        page->sheet.columns = 1;
        page->sheet.rows = 0xD;
        page->sheet.cellWidthA = 0x200;
        page->sheet.cellWidthB = 0xB00;
        page->sheet.cellWidthC = 0;
        page->sheet.valueColumn = 0;
        page->sheet.title = 0;
        page->sheet.messageText = 0;
    } else if (listKind == 5) {
        page->sheet.originX = CELL_GS_X(0x110);
        page->sheet.originY = CELL_GS_Y(0x5E);
        page->sheet.columns = 1;
        page->sheet.rows = 0xC;
        page->sheet.cellWidthA = 0xB00;
        page->sheet.cellWidthB = 0x200;
        page->sheet.valueColumn = 2;
        page->sheet.cellWidthC = 0;
        page->sheet.title = 0;
        page->sheet.messageText = x3_messageTextGet(0xEF);
    } else {
        page->sheet.originX = CELL_GS_X(0x110);
        page->sheet.originY = CELL_GS_Y(0x4B);
        page->sheet.columns = 1;
        page->sheet.rows = 0xD;
        page->sheet.cellWidthA = 0xD00;
        page->sheet.cellWidthB = 0;
        page->sheet.cellWidthC = 0;
        page->sheet.valueColumn = 0;
        page->sheet.title = 0;
        page->sheet.messageText = 0;
    }
}

/* Page 5: the main list's entry picks the roster, then left and right step through the list kinds of that roster
   (five for roster 0, three for roster 1) and the detail list is rebuilt for the kind shown. */
void x3_statusPageUpdate(s32 status, s32 statusBits) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_STATUS];
    s32 kindCount;
    s32 listKind;

    if (page->lists[0].mode) {
        x3_pagedTableAnimateSlots(&page->lists[0].table);
    }
    if (page->lists[1].mode) {
        x3_pagedTableAnimateSlots(&page->lists[1].table);
    }
    x3_stepValueTowardTarget(&page->lists[0].fade);
    x3_stepValueTowardTarget(&page->lists[1].fade);
    x3_stepValueTowardTarget(&page->alpha);
    /* "case 1" kept: without it the step tests run in another order; "break" instead of "return" in all but the
       last case does not match */
    switch (page->step) {
    case 1:
    default:
        if (gMainMenu->requestedMode) {
            x3_helpLineSetText(x3_messageTextGet(0xFB - page->lists[0].table.cursor));
        } else {
            x3_helpLineSetText(x3_messageTextGet(page->lists[0].table.cursor + 0xFA));
        }
        if (status != 0) {
            if (status > 0) {
                page->roster = gMainMenu->requestedMode ^ (status - 1);
                gMainMenu->activeMode = page->roster;
                x3_statusPageSetStep(2);
            } else {
                x3_mainMenuSetPage(MAIN_MENU_PAGE_MAIN);
            }
        }
        return;
    case 2:
        if (status != 0) {
            if (status > 0) {
                x3_statusPageSetStep(3);
            } else {
                x3_statusPageSetStep(1);
            }
        }
        return;
    case 3:
        kindCount = page->roster ? 3 : 5;
        if (statusBits != 0) {
            if (page->choice != 0) {
                /* one kindIndex per block: one function-wide local does not match */
                s32 kindIndex = page->selectedEntry;

                if (page->roster) {
                    kindIndex += 5;
                }
                listKind = x3_gStatusPageListKinds[kindIndex];
                if (!(listKind == 5 || (listKind == 0 && page->lists[1].table.cursor >= 2 && !page->roster))) {
                    page->choice = 0;
                }
            }
            if (x3_statusPageCanConfirm()) {
                x3_sceneKeyGuideSetup(0x1B, x3_messageTextGet(0x21));
            } else {
                x3_sceneKeyGuideSetup(0x1B, 0);
            }
        }
        if (gMainMenu->controlBits & MAIN_MENU_CONTROL_ROSTER_MOVED) {
            s32 kindIndex = page->selectedEntry;

            if (page->roster) {
                kindIndex += 5;
            }
            x3_statusPageListBuild(x3_gStatusPageListKinds[kindIndex]);
        }
        if ((x3_menuPadStatusGet()->pressed & PAD_SQUARE) && x3_statusPageCanConfirm()) {
            page->choice = page->roster ? 2 : 1;
            x3_sceneKeyGuideSetup(0x1B, 0);
            x3_seVoiceStartDefault(6);
        } else {
            if (x3_menuPadStatusGet()->pressed & PAD_LEFT) {
                if (page->selectedEntry != 0) {
                    page->selectedEntry--;
                } else {
                    page->selectedEntry = kindCount - 1;
                }
                x3_setSteppedValue(&page->alpha, -0x80, 0);
                page->choice = 0;
                {
                    s32 kindIndex = page->selectedEntry;

                    if (page->roster) {
                        kindIndex += 5;
                    }
                    x3_statusPageListBuild(x3_gStatusPageListKinds[kindIndex]);
                }
                x3_seVoiceStartDefault(1);
                gMainMenu->page5Cursor[page->roster] = page->selectedEntry;
            }
            if (x3_menuPadStatusGet()->pressed & PAD_RIGHT) {
                if (page->selectedEntry == kindCount - 1) {
                    page->selectedEntry = 0;
                } else {
                    page->selectedEntry = page->selectedEntry + 1;
                }
                x3_setSteppedValue(&page->alpha, 0x80, 0);
                page->choice = 0;
                {
                    s32 kindIndex = page->selectedEntry;

                    if (page->roster) {
                        kindIndex += 5;
                    }
                    x3_statusPageListBuild(x3_gStatusPageListKinds[kindIndex]);
                }
                x3_seVoiceStartDefault(1);
                gMainMenu->page5Cursor[page->roster] = page->selectedEntry;
            }
        }
        x3_tiSheetCopyTrailingField(&page->sheet, &page->lists[1].table);
        if (status < 0) {
            if (page->choice != 0) {
                page->choice = 0;
                if (x3_statusPageCanConfirm()) {
                    x3_sceneKeyGuideSetup(0x1B, x3_messageTextGet(0x21));
                } else {
                    x3_sceneKeyGuideSetup(0x1B, 0);
                }
                return;
            }
            x3_statusPageSetStep(2);
        }
        break;
    }
}

/* Enters step of page 5: the list of the two rosters, the roster bar of the page's roster, or the detail list of
   the selected entry. */
void x3_statusPageSetStep(s32 step) {
    MainMenu *menu = gMainMenu;
    MainMenuPage *page = &menu->pages[MAIN_MENU_PAGE_STATUS];
    PagedTable *rosterTable;
    PagedTableKey *key;
    s32 kindIndex;
    s32 i;

    if (page->step != step) {
        page->previousStep = page->step;
        page->step = step;
    }
    switch (step) {
    case 1:
    default:
        menu->controlBits &= ~MAIN_MENU_CONTROL_ROSTER_MARKS;
        page->roster = menu->activeMode & 1;
        x3_setSteppedTarget(&menu->colorScaleStep, 0x40);
        /* plain rosterTable[swapTargets].flags |= 1 folds the 0x20 field offset into the index sum */
        (gMainMenu->rosterTable + gMainMenu->swapTargets)->flags |= 1;
        x3_pagedTableSetPageSizes(&page->lists[0].table, 2, 0);
        for (i = 0; i < 2; i++) {
            if (gMainMenu->requestedMode) {
                x3_pagedTableAppend(&page->lists[0].table, x3_messageTextGet(0x52 - i), 1);
            } else {
                x3_pagedTableAppend(&page->lists[0].table, x3_messageTextGet(i + 0x51), 1);
            }
        }
        x3_pagedTableSetTextBox(&page->lists[0].table, 0, 0xA0, 0x19);
        /* called as returning nothing: calling through the u16 prototype did not match */
        ((void (*)(PagedTable *, s32))x3_pagedTableSeek)(&page->lists[0].table,
                                                         gMainMenu->requestedMode ^ page->roster);
        page->lists[0].mode = 1;
        x3_setSteppedTarget(&page->lists[0].fade, 0x80);
        x3_setSteppedValue(&page->lists[1].fade, 0, 0);
        if (x3_battleRosterEntryIdCountGet(1) == 0 && page->lists[0].table.capacity != 0) {
            /* plain entryKeys[1].flags |= ... moves the +2 into the lhu/sh offset */
            key = &page->lists[0].table.entryKeys[1];
            key->flags |= PAGED_TABLE_KEY_DISABLED;
        }
        x3_sceneSetActiveRecord(&page->lists[0].table);
        gMainMenu->pendingMode = 0;
        break;
    case 2:
        x3_helpLineSetText(x3_messageTextGet(page->roster + 0xF4));
        x3_sceneKeyGuideSetup(0x17, 0);
        x3_sceneSetSwapTargets(page->roster);
        x3_setSteppedTarget(&gMainMenu->colorScaleStep, 0x80);
        x3_sceneSetStepTargets(0x80);
        (gMainMenu->rosterTable + page->roster)->flags &= ~1;
        x3_sceneSetActiveRecord(&gMainMenu->rosterTable[page->roster]);
        x3_setSteppedTarget(&page->lists[0].fade, 0);
        x3_setSteppedTarget(&page->lists[1].fade, 0);
        gMainMenu->pendingMode = 1;
        break;
    case 3:
        if (x3_gSaveImage.cursorMemoryOff == 0) {
            page->selectedEntry = menu->page5Cursor[page->roster];
        } else {
            page->selectedEntry = 0;
        }
        x3_sceneSetStepTargets(0);
        x3_pagedTableSetPageSizes(&page->lists[1].table, 0xD, 0x20);
        kindIndex = page->selectedEntry;
        if (page->roster) {
            kindIndex += 5;
        }
        x3_statusPageListBuild(x3_gStatusPageListKinds[kindIndex]);
        x3_sceneSetActiveRecord(&page->lists[1].table);
        page->choice = 0;
        page->lists[1].mode = 2;
        page->lists[0].mode = 2;
        x3_setSteppedTarget(&page->lists[0].fade, 0x80);
        x3_setSteppedTarget(&page->lists[1].fade, 0x80);
        x3_setSteppedValue(&page->alpha, 0, 0);
        gMainMenu->pendingMode = 2;
        break;
    }
    x3_helpBarTextSet(x3_messageTextGet(4));
}

/* Draws page 5 for the selected roster entry: the list of the selected kind (0: the five equipment slots with the
   worn item's help text; 1..5: the entry texts of the slot, item, pool, action or motion table on the page's frame
   sheet, with the action levels or the motion costs beside them and the current entry's help text below), the
   character panel beside it, then the page's own list, the two scroll arrows and, while a choice is open, the
   entry list of the chosen slot. */
void x3_statusPageDraw(s32 rawAlpha) {
    ScreenPoint pos;
    s32 alpha = rawAlpha & 0xFF;
    s32 detailAlpha;
    s32 fadeScaled;
    s32 slideX;
    char *helpText;
    MainMenu *menu = gMainMenu;
    MainMenuPage *page = &menu->pages[MAIN_MENU_PAGE_STATUS];
    PagedTable *detailTable;
    void (*textBoxDraw)(s32 x, s32 y, char *text, s32 width);
    s32 character;
    s32 listKind;
    s32 kindIndex;
    s32 level;
    s32 entryNumber;
    s32 slot;
    s32 slotKind;
    u32 color;
    char *text;
    s32 i;

    x3_fontQueueColorState(0x80808080);
    character = x3_battleRosterEntryIdGet(gMainMenu->rosterTable[page->roster].cursor, page->roster);
    level = page->lists[1].fade.level;
    if (level != 0) {
        fadeScaled = alpha * level;
        detailAlpha = fadeScaled >> 7;
        fadeScaled = (0x80 - __builtin_abs(page->alpha.level)) * detailAlpha;
        x3_xglFontSetAlphaScale((fadeScaled >> 7) & 0xFF);
        slideX = page->alpha.level >> 1;
        kindIndex = page->selectedEntry;
        if (page->roster) {
            kindIndex += 5;
        }
        listKind = x3_gStatusPageListKinds[kindIndex];
        switch (listKind) {
        case 0:
            for (i = 0; i < 5; i++) {
                x3_equipSlotRowDraw(slideX + 0x110, 0x2F + i * 0x2F, character, page->roster ? i + 5 : i);
            }
            x3_xglFontResetState();
            for (i = 0; i < page->lists[1].table.filledEntryCount; i++) {
                /* the original shifts the sum: CELL_GS_X(slideX) + (0x110 << 4) changes the code */
                pos.x = CELL_GS_X(slideX + 0x110);
                pos.y = CELL_GS_Y(0x2F + i * 0x2F);
                x3_fontQueueColorState(((u64)x3_pagedTableGetSlotByte(&page->lists[1].table, i) << 24) | 0x71802F);
                x3_fontDrawPanelFrame(&pos, 0xE00, 0x2F0);
            }
            if (page->choice) {
                x3_xglFontSetColorScale(0x40);
            }
            if (page->roster) {
                x3_statTableShortDraw(slideX + 0x10, 0xA1, character, 0);
            } else {
                x3_statTableDraw(slideX + 0x10, 0x8D, character, 0);
            }
            slot = page->lists[1].table.cursor;
            if (page->roster) {
                slot += 5;
            }
            slotKind = x3_slotKindResolve(slot);
            textBoxDraw = page->roster ? x3_entryTextBoxTallDrawKeepColour : x3_entryTextBoxDrawKeepColour;
            if (slotKind == 3) {
                x3_fontQueueColorState(0x80284680);
            } else {
                x3_fontQueueColorState(0x80626262);
            }
            textBoxDraw(slideX + 0x10, 0x121, x3_itemTextGet(slotKind, *x3_equipSlotGet(character, slot), 1), 0xE0);
            if (page->choice) {
                x3_xglFontSetColorScale(0x80);
            }
            break;
        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
            /* the original shifts the sum: CELL_GS_X(slideX) + (0x110 << 4) changes the code */
            page->sheet.originX = CELL_GS_X(slideX + 0x110);
            detailTable = &menu->pages[MAIN_MENU_PAGE_STATUS].lists[1].table;
            helpText = 0;
            x3_sheetFrameDrawGrid(&menu->pages[MAIN_MENU_PAGE_STATUS].sheet);
            x3_sheetFrameDrawBox(&menu->pages[MAIN_MENU_PAGE_STATUS].sheet);
            for (i = 0; i < detailTable->filledEntryCount; i++) {
                color = x3_pagedTableGetSlotByte(detailTable, i);
                entryNumber = PAGED_TABLE_INT(x3_pagedTableGetEntryAt(detailTable, i));
                x3_sheetFrameSetCellAlpha(&page->sheet, i, (u8)(color >> 1));
                color = color > 0x10 ? 0x80767B5D : 0x80626262;
                if (x3_pagedTableGetKeyAt(detailTable, i) & PAGED_TABLE_KEY_FIXED_FRAME) {
                    color = 0x80AC5B5A;
                }
                switch (listKind) {
                case 1:
                default:
                    text = x3_battleEtherEntryTextGet(entryNumber, 0);
                    if (i == detailTable->cursor) {
                        helpText = x3_battleEtherEntryTextGet(entryNumber, 1);
                    }
                    break;
                case 2:
                    text = x3_battleArtsEntryTextGet(entryNumber, 0);
                    if (i == detailTable->cursor) {
                        helpText = x3_battleArtsEntryTextGet(entryNumber, 1);
                    }
                    break;
                case 3:
                    text = x3_battlePoolEntryTextGet(entryNumber, 0);
                    if (i == detailTable->cursor) {
                        helpText = x3_battlePoolEntryTextGet(entryNumber, 1);
                    }
                    break;
                case 4:
                    text = x3_battleSpecialEntryTextGet(entryNumber, 0);
                    if (i == detailTable->cursor) {
                        helpText = x3_battleSpecialEntryTextGet(entryNumber, 1);
                    }
                    break;
                case 5:
                    text = x3_battleEsDiskEntryTextGet(entryNumber, 0);
                    if (i == detailTable->cursor) {
                        helpText = x3_battleEsDiskEntryTextGet(entryNumber, 1);
                    }
                    x3_sheetFrameDrawValue(&page->sheet, i, color, x3_itemDataGet(7, entryNumber)->equipment.cost);
                    break;
                }
                if (listKind == 4) {
                    page->sheet.originX += 0x200;
                    x3_sheetFrameDrawText(&page->sheet, i, color, text);
                    page->sheet.originX -= 0x200;
                    if (x3_sheetFramePosition(&pos, &page->sheet, i)) {
                        x3_fontQueueColorState(color);
                        if (entryNumber == 0x11 || entryNumber == 0x15) {
                            level = x3_slotLevelGet(character);
                        } else {
                            level = x3_specialAttackLevelGet(character, entryNumber);
                        }
                        x3_xglFontDrawDigitsLower((pos.x + 0x160) & 0xFFFF, (pos.y + 0x20) & 0xFFFF, level, 0x10);
                    }
                } else {
                    x3_sheetFrameDrawText(&page->sheet, i, color, text);
                }
            }
            if (listKind == 5) {
                x3_equipSlotRowDraw(slideX + 0x110, 0x2F, character, 0xA);
                if (page->choice) {
                    x3_xglFontSetColorScale(0x40);
                }
                x3_statTableShortDraw(slideX + 0x10, 0xA1, character, 0);
                if (page->choice) {
                    x3_xglFontSetColorScale(0x80);
                }
            } else {
                x3_iconCaptionDraw(slideX + 0x110, 0x2F, listKind);
            }
            if (listKind == 4) {
                text = x3_messageTextGet(0xFF);
                x3_fontQueueColorState(0x80562E2D);
                x3_xglFontDrawStringScaled(page->sheet.originX - x3_xglFontTextWidth(text, 0xD) * 8 + 0x100,
                                           page->sheet.originY + 0x20, text, 0xD);
                if (character == 6 || character == 7) {
                    x3_skillPointsPanelDraw(slideX + 0x30, 0x100, character);
                }
            }
            x3_fontQueueColorState(0x80626262);
            if (page->choice) {
                x3_xglFontSetColorScale(0x40);
            }
            x3_entryTextBoxDrawKeepColour(slideX + 0x10, 0x121, helpText, 0xE0);
            if (page->choice) {
                x3_xglFontSetColorScale(0x80);
            }
            break;
        }
        x3_xglFontResetState();
        x3_xglFontSetAlphaScale(detailAlpha & 0xFF);
        x3_fontQueueColorState(0x80808080);
        if (page->choice) {
            x3_xglFontSetColorScale(0x40);
        }
        if (page->roster) {
            if (gMainMenu->rosterTable[page->roster].cursor < 3) {
                x3_xglFontQueueFrameCapUpper(CELL_GS_X(0x18), CELL_GS_Y(0x40));
            } else {
                x3_xglFontQueueFrameCapLower(CELL_GS_X(0x18), CELL_GS_Y(0x40));
            }
            x3_characterPanelDraw(0x29, 0x2F, character);
        } else {
            if (gMainMenu->rosterTable[page->roster].cursor < 3) {
                x3_xglFontQueueFrameCapUpper(CELL_GS_X(0x11), CELL_GS_Y(0x35));
            } else {
                x3_xglFontQueueFrameCapLower(CELL_GS_X(0x11), CELL_GS_Y(0x35));
            }
            x3_characterStatusPanelDraw(0x42, 0x2F, character);
        }
        if (page->choice) {
            x3_xglFontSetColorScale(0x80);
        }
    }
    level = page->lists[0].fade.level;
    if (level != 0) {
        level = (alpha * level) >> 7;
        x3_xglFontSetAlphaScale(level & 0xFF);
        switch (page->lists[0].mode) {
        case 1: x3_pagedTableDrawPage(&page->lists[0].table, 0x10, 0x2F, 0x80); break;
        case 2:
            x3_xglFontSetColorScale(x3_menuPulseMidGet() + 0x40);
            x3_fontQueueColorState(0x80562E2D);
            level = page->alpha.level;
            pos.x = level < 0 ? CELL_GS_X((level >> 5) + 2) : CELL_GS_X(2);
            pos.y = CELL_GS_Y(0xC8);
            x3_fontDrawRotatedSpriteU143(&pos, 3, 0x110, 0x110);
            level = page->alpha.level;
            pos.x = level > 0 ? CELL_GS_X((level >> 5) + 0x1EC) : CELL_GS_X(0x1EC);
            x3_fontDrawRotatedSpriteU143(&pos, 1, 0x110, 0x110);
            x3_xglFontSetColorScale(0x80);
            if (page->choice != 0) {
                if (page->choice == 1) {
                    slideX = *x3_equipSlotGet(character, page->lists[1].table.cursor);
                } else {
                    slideX = PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(&page->lists[1].table));
                    if (page->lists[1].table.filledEntryCount == 0) {
                        slideX = 0;
                    }
                }
                x3_xglFontResetState();
                x3_poolEntryListDraw(0x10, 0x2F, page->choice == 1 ? 3 : 7, slideX);
            }
            break;
        }
    }
    x3_xglFontSetAlphaScale(alpha);
}

/* Page 6: the main list's entry picks the roster; square on one of the first three roster entries moves the battle
   cursor to it, and a chosen entry is swapped with the one picked first. */
void x3_rosterOrderPageUpdate(s32 menuAction, s32 statusBits) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_ROSTER_ORDER];

    if (page->lists[0].mode) {
        x3_pagedTableAnimateSlots(&page->lists[0].table);
    }
    x3_stepValueTowardTarget(&page->lists[0].fade);
    x3_stepValueTowardTarget(&page->lists[1].fade);
    x3_stepValueTowardTarget(&page->alpha);
    /* "case 1" kept: without it the step tests run in another order; "break" instead of "return" in all but the
       last case does not match */
    switch (page->step) {
    case 1:
    default:
        x3_helpLineSetText(x3_messageTextGet(0x12F));
        if (menuAction != 0) {
            if (menuAction > 0) {
                page->roster = gMainMenu->requestedMode ^ (menuAction - 1);
                gMainMenu->activeMode = page->roster;
                x3_rosterOrderPageSetStep(2);
            } else {
                x3_mainMenuSetPage(MAIN_MENU_PAGE_MAIN);
            }
        }
        return;
    case 2:
        if (x3_menuPadStatusGet()->pressed & PAD_SQUARE) {
            if (gMainMenu->rosterTable[page->roster].cursor < BATTLE_ROSTER_CURSOR_ENTRY_COUNT) {
                if (x3_battleRosterCursorSet(gMainMenu->rosterTable[page->roster].cursor, page->roster)) {
                    x3_seVoiceStartDefault(2);
                    x3_gMainMenuExitActions |= 1;
                } else {
                    x3_seVoiceStartDefault(3);
                    x3_rosterOrderPageSetStep(7);
                }
            } else {
                x3_seVoiceStartDefault(3);
            }
        }
        if (menuAction != 0) {
            if (menuAction > 0) {
                x3_rosterOrderPageSetStep(5);
            } else {
                /* "gMainMenu->rosterTable[page->roster].flags" does not match */
                (gMainMenu->rosterTable + page->roster)->flags |= PAGED_TABLE_CURSOR_UNLIT;
                if (gMainMenu->controlBits & MAIN_MENU_CONTROL_ROSTER_ORDER_RETURN) {
                    x3_rosterOrderPageSetStep(1);
                } else {
                    x3_mainMenuSetPage(MAIN_MENU_PAGE_MAIN);
                }
            }
        }
        return;
    case 5:
        if (menuAction != 0) {
            if (menuAction > 0) {
                x3_battleRosterEntrySwap(menuAction - 1, gMainMenu->rosterPickTable[page->roster].cursor, page->roster);
                x3_gMainMenuExitActions |= 1;
                x3_rosterOrderPageSetStep(2);
            } else {
                /* one call after the if does not match */
                x3_rosterOrderPageSetStep(2);
            }
        }
        return;
    case 7:
        if (x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
            x3_seVoiceStartDefault(8);
            x3_rosterOrderPageSetStep(2);
        }
        break;
    }
}

/* Enters a step of page 6: step 2 hands the pad to the roster table, step 5 to the second cursor on it, step 7 shows
   message 0x139; every other step shows the page's own two-entry list that picks the roster. */
void x3_rosterOrderPageSetStep(s32 pageStep) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_ROSTER_ORDER];
    /* kept where the original does not reload the global; the global itself reloads it at every statement */
    MainMenu *menu;
    PagedTableKey *key;
    /* the test reads the bits through a local: tested in place, the clear below reuses the load */
    u16 controlBits;
    s32 i;

    if (page->step != pageStep) {
        page->previousStep = page->step;
        page->step = pageStep;
    }
    x3_sceneKeyGuideSetup(0x17, pageStep == 2 ? x3_messageTextGet(0x25) : 0);
    menu = gMainMenu;
    menu->messageDraw = 0;
    /* "case 1" kept: without it the step tests run in another order */
    switch (pageStep) {
    case 1:
    default:
        menu->controlBits &= ~MAIN_MENU_CONTROL_ROSTER_MARKS;
        page->roster = menu->activeMode & 1;
        x3_setSteppedTarget(&menu->colorScaleStep, 0x40);
        /* "rosterTable[x].flags" does not match at any of the four flag sites */
        (gMainMenu->rosterTable + gMainMenu->swapTargets)->flags |= PAGED_TABLE_CURSOR_UNLIT;
        x3_pagedTableSetPageSizes(&page->lists[0].table, 2, 0);
        for (i = 0; i < 2; i++) {
            if (gMainMenu->requestedMode) {
                x3_pagedTableAppend(&page->lists[0].table, (void *)x3_messageTextGet(0x52 - i), 1);
            } else {
                x3_pagedTableAppend(&page->lists[0].table, (void *)x3_messageTextGet(i + 0x51), 1);
            }
        }
        x3_pagedTableSetTextBox(&page->lists[0].table, 0, 0xA0, 0x19);
        /* the result is not read; with the u16 prototype the constant stored next takes another register */
        ((void (*)(PagedTable *, s32))x3_pagedTableSeek)(&page->lists[0].table,
                                                         gMainMenu->requestedMode ^ page->roster);
        page->lists[0].mode = 1;
        x3_setSteppedTarget(&page->lists[0].fade, 0x80);
        x3_setSteppedTarget(&page->lists[1].fade, 0);
        if (x3_battleRosterEntryIdCountGet(1) == 0 && page->lists[0].table.capacity != 0) {
            /* "page->lists[0].table.entryKeys[1].flags |= ..." does not match */
            key = &page->lists[0].table.entryKeys[1];
            key->flags |= PAGED_TABLE_KEY_DISABLED;
        }
        x3_sceneSetActiveRecord(&page->lists[0].table);
        x3_helpBarTextSet(x3_messageTextGet(5));
        gMainMenu->pendingMode = 0;
        break;
    case 2:
        controlBits = menu->controlBits;
        if (!(controlBits & MAIN_MENU_CONTROL_ROSTER_ORDER_RETURN)) {
            page->roster = menu->requestedMode & 1;
        }
        menu->controlBits &= ~MAIN_MENU_CONTROL_ROSTER_MARKS;
        x3_sceneSetSwapTargets(page->roster);
        x3_setSteppedTarget(&gMainMenu->colorScaleStep, 0x80);
        x3_sceneSetStepTargets(0x80);
        (gMainMenu->rosterTable + page->roster)->flags &= ~PAGED_TABLE_CURSOR_UNLIT;
        x3_sceneSetActiveRecord(&gMainMenu->rosterTable[page->roster]);
        x3_setSteppedTarget(&gMainMenu->colorScaleStep, 0x80);
        x3_setSteppedTarget(&page->lists[0].fade, 0);
        x3_helpLineSetText(x3_messageTextGet(page->roster + 0x132));
        (gMainMenu->rosterPickTable + page->roster)->flags |= PAGED_TABLE_CURSOR_UNLIT;
        x3_setSteppedTarget(&page->alpha, 0x80);
        x3_helpBarTextSet(x3_messageTextGet(0x12C));
        if (gMainMenu->controlBits & MAIN_MENU_CONTROL_ROSTER_ORDER_RETURN) {
            gMainMenu->pendingMode = 1;
        }
        break;
    case 5:
        x3_pagedTableSeek(&menu->rosterPickTable[page->roster], menu->rosterTable[page->roster].cursor);
        (gMainMenu->rosterPickTable + page->roster)->flags &= ~PAGED_TABLE_CURSOR_UNLIT;
        x3_setSteppedTarget(&page->alpha, 0);
        break;
    case 7:
        x3_sceneKeyGuideSetup(7, 0);
        x3_sceneSetActiveRecord(0);
        gMainMenu->messageDraw = x3_sceneShowMsgPair139;
        break;
    }
}

/* Draw callback of page 6: draws the roster order table, then the help text, each at its own alpha. */
void x3_rosterOrderPageDraw(s32 rawAlpha) {
    s32 fontAlpha = rawAlpha & 0xFF;
    /* needed so fontAlpha has a second live copy across the first xglFontSetAlphaScale call: a single fontAlpha
       used in both branches puts it in one register and drops one instruction. */
    s32 textAlpha = fontAlpha;
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_ROSTER_ORDER];
    s32 scaledAlpha;

    x3_fontQueueColorState(0x80808080);
    if (page->lists[0].fade.level != 0) {
        scaledAlpha = (fontAlpha * page->lists[0].fade.level) >> 7;
        x3_xglFontSetAlphaScale(scaledAlpha & 0xFF);
        x3_pagedTableDrawPage(&page->lists[0].table, 0x10, 0x2F, 0x80);
    }
    if (page->alpha.level != 0) {
        scaledAlpha = (textAlpha * page->alpha.level) >> 7;
        x3_xglFontSetAlphaScale(scaledAlpha & 0xFF);
        x3_entryTextBoxDraw(0x10, 0x12A, x3_messageTextGet(0x138), 0xD8);
    }
}

/* Fills page 1's detail list with the held category 0 items. When the menu opened on roster 1, the items of that
   roster (readyFlags 0x10) that are usable (0x1) come first and are taken out of the id list; every other held item
   follows, greyed unless its roster has members, usable and not 0x4. Items 0x39, 0x3A and 0x3B are drawn with a
   fixed frame and not greyed while gBattleRosterTable.unlockFlags lacks their bit. */
void x3_itemPageListBuild(void) {
    PagedTable *detailTable = &gMainMenu->pages[MAIN_MENU_PAGE_ITEM].lists[1].table;
    s32 heldCount = x3_inventoryHeldItemsCollect(gMainMenu->collectedIds, 0);
    ItemData *heldItem;
    s32 placedIndex;
    s32 key;
    s32 itemId;
    s32 i;

    x3_pagedTableSetCount(detailTable, heldCount);
    if (heldCount != 0) {
        placedIndex = 0;
        if (gMainMenu->requestedMode != 0) {
            for (i = 0; i < heldCount; i++) {
                heldItem = x3_itemDataGet(0, gMainMenu->collectedIds[i]);
                if ((heldItem->consumable.readyFlags & 0x10) && x3_battleRosterEntryIdCountGet(1) > 0 &&
                    (heldItem->consumable.readyFlags & 0x1)) {
                    x3_pagedTableSetEntry(detailTable, placedIndex++, PAGED_TABLE_VALUE(gMainMenu->collectedIds[i]), 2);
                    gMainMenu->collectedIds[i] = 0;
                }
            }
        }
        for (i = 0; i < heldCount; i++) {
            if (gMainMenu->collectedIds[i] != 0) {
                heldItem = x3_itemDataGet(0, gMainMenu->collectedIds[i]);
                key = 2 | PAGED_TABLE_KEY_DISABLED;
                /* clearing the bit keeps the original's branch; "key = 2" here compiles to a movn */
                if ((heldItem->consumable.readyFlags & 0x8) && x3_battleRosterEntryIdCountGet(0) > 0) {
                    key &= ~PAGED_TABLE_KEY_DISABLED;
                }
                if ((heldItem->consumable.readyFlags & 0x10) && x3_battleRosterEntryIdCountGet(1) > 0) {
                    key &= ~PAGED_TABLE_KEY_DISABLED;
                }
                if (heldItem->consumable.readyFlags & 0x4) {
                    key |= PAGED_TABLE_KEY_DISABLED;
                }
                if (!(heldItem->consumable.readyFlags & 0x1)) {
                    key |= PAGED_TABLE_KEY_DISABLED;
                }
                itemId = gMainMenu->collectedIds[i];
                if ((itemId == 0x39 && !(x3_gBattleRosterTable.unlockFlags & 0x4)) ||
                    (itemId == 0x3A && !(x3_gBattleRosterTable.unlockFlags & 0x8)) ||
                    (itemId == 0x3B && !(x3_gBattleRosterTable.unlockFlags & 0x10))) {
                    key &= ~PAGED_TABLE_KEY_DISABLED;
                    key |= PAGED_TABLE_KEY_FIXED_FRAME;
                }
                x3_pagedTableSetEntry(detailTable, placedIndex++, PAGED_TABLE_VALUE(gMainMenu->collectedIds[i]),
                                      (u16)key);
            }
        }
        x3_pagedTableSetTextBox(detailTable, 0, 0xA0, 0x19);
        detailTable->flags |= 0x44;
    } else {
        detailTable->navOptions |= 0x80;
    }
}

/* Update of the item page. In the item list the shown roster, the experience bit of the control bits and the stat
   marker follow the current item; choosing an item uses it at once (an entry keyed PAGED_TABLE_KEY_FIXED_FRAME) or
   opens the roster pick, cancel returns to the main list. */
void x3_itemPageUpdate(s32 menuAction, s32 statusBits) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_ITEM];
    PagedTable *detailTable;
    ItemData *shownItem = 0;
    s32 itemId;

    if (page->lists[0].mode) {
        x3_pagedTableAnimateSlots(&page->lists[0].table);
    }
    if (page->lists[1].mode) {
        x3_pagedTableAnimateSlots(&page->lists[1].table);
    }
    x3_stepValueTowardTarget(&page->lists[0].fade);
    x3_stepValueTowardTarget(&page->lists[1].fade);
    switch (page->step) {
    case 4:
    case 7:
    case 9:
    case 10:
    case 11:
    default:
        detailTable = &page->lists[1].table;
        x3_tiSheetCopyTrailingField(&page->sheet, detailTable);
        if (page->lists[1].table.filledEntryCount != 0) {
            shownItem = x3_itemDataGet(0, PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(detailTable)));
            /* readyFlags bits 0x08 and 0x10: 0x10 alone marks an item for roster 1, shown while roster 1 has entries */
            if ((shownItem->consumable.readyFlags & 0x18) == 0x10 && x3_battleRosterEntryIdCountGet(1) > 0) {
                page->roster = 1;
            } else {
                page->roster = 0;
            }
            x3_sceneSetSwapTargets(page->roster);
            if (shownItem->consumable.classFlags & ITEM_RESTORES_EXPERIENCE) {
                gMainMenu->controlBits |= 0x80;
            } else {
                gMainMenu->controlBits &= ~0x80;
            }
            if (shownItem->consumable.classFlags & ITEM_RESTORES_STATS) {
                if (shownItem->consumable.actionMask & ITEM_RAISES_PHYS_ATTACK) {
                    x3_statusCardShownStatSet(1);
                } else if (shownItem->consumable.actionMask & ITEM_RAISES_PHYS_DEFENCE) {
                    x3_statusCardShownStatSet(2);
                } else if (shownItem->consumable.actionMask & ITEM_RAISES_HIT_RATE) {
                    x3_statusCardShownStatSet(3);
                } else if (shownItem->consumable.actionMask & ITEM_RAISES_EVADE_RATE) {
                    x3_statusCardShownStatSet(4);
                } else if (shownItem->consumable.actionMask & ITEM_RAISES_MAG_ATTACK) {
                    x3_statusCardShownStatSet(5);
                } else if (shownItem->consumable.actionMask & ITEM_RAISES_MAG_DEFENCE) {
                    x3_statusCardShownStatSet(6);
                } else if (shownItem->consumable.actionMask & ITEM_RAISES_ROLL_BIAS) {
                    x3_statusCardShownStatSet(7);
                } else if (shownItem->consumable.actionMask & ITEM_RAISES_CRIT_RATE) {
                    x3_statusCardShownStatSet(8);
                } else if (shownItem->consumable.actionMask & ITEM_RAISES_GAUGE) {
                    x3_statusCardShownStatSet(9);
                } else {
                    x3_statusCardShownStatSet(0);
                }
            } else {
                x3_statusCardShownStatSet(0);
            }
        }
        if (menuAction != 0) {
            if (menuAction > 0) {
                itemId = PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(detailTable));
                if (x3_pagedTableGetKeyAt(detailTable, detailTable->cursor) & PAGED_TABLE_KEY_FIXED_FRAME) {
                    x3_seVoiceStartDefault(0x1E);
                    x3_inventoryCountAdd(0, itemId, -1);
                    if (itemId == 0x39) {
                        x3_gBattleRosterTable.unlockFlags |= 0x4;
                    }
                    if (itemId == 0x3A) {
                        x3_gBattleRosterTable.unlockFlags |= 0x8;
                    }
                    if (itemId == 0x3B) {
                        x3_gBattleRosterTable.unlockFlags |= 0x10;
                    }
                    pagedTableKeyClear(detailTable, detailTable->cursor, PAGED_TABLE_KEY_FIXED_FRAME);
                    pagedTableKeySet(detailTable, detailTable->cursor, PAGED_TABLE_KEY_DISABLED);
                    x3_itemPageSetStep(12);
                    return;
                } else {
                    x3_seVoiceStartDefault(2);
                    if (shownItem != 0 && (shownItem->consumable.flags & ITEM_TARGETS_PARTY)) {
                        x3_itemPageSetStep(6);
                        return;
                    } else {
                        x3_itemPageSetStep(5);
                        return;
                    }
                }
            } else {
                gMainMenu->controlBits &= ~0x88;
                x3_statusCardShownStatSet(0);
                x3_mainMenuSetPage(0);
                return;
            }
        } else {
            if ((page->lists[1].table.navOptions & 0x80) && x3_menuPadConfirmPressed()) {
                x3_seVoiceStartDefault(3);
                return;
            }
            if (x3_menuPadStatusGet()->pressed & PAD_SQUARE) {
                x3_seVoiceStartDefault(6);
                x3_itemPageSetStep(8);
                return;
            }
        }
        break;
    case 5:
    case 6:
        detailTable = &page->lists[1].table;
        itemId = PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(detailTable));
        if (menuAction == 0) {
            return;
        }
        if (menuAction > 0) {
            if (x3_itemCharacterUse(
                    x3_battleRosterEntryIdGet(gMainMenu->rosterTable[page->roster].cursor, page->roster), itemId)) {
                x3_seVoiceStartDefault(2);
                if (x3_inventoryCountGet(0, itemId) != 0) {
                    return;
                }
                x3_itemPageSetStep(4);
                x3_pagedTableSetSlotByte(detailTable, detailTable->cursor, 0x80);
                return;
            }
            x3_seVoiceStartDefault(3);
            return;
        }
        x3_itemPageSetStep(4);
        x3_pagedTableSetSlotByte(detailTable, detailTable->cursor, 0x80);
        return;
    case 8:
        if (menuAction < 0) {
            x3_itemPageSetStep(4);
            return;
        }
        break;
    case 12:
        if (x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
            x3_seVoiceStartDefault(8);
            x3_itemPageSetStep(4);
            x3_pagedTableSetSlotByte(&page->lists[1].table, page->lists[1].table.cursor, 0x80);
        }
        break;
    }
}

/* Enters step of the item page: 4 the item list, 5 and 6 the roster pick of an item used on one entry or on the
   whole party, 8 the page's own list (pad 0x80 in the item list), 12 the message after an item was used at once;
   any other step returns to the item list. Then shows the help text of the step. */
void x3_itemPageSetStep(s32 pageStep) {
    MainMenu *menu = gMainMenu;
    MainMenuPage *page = &menu->pages[MAIN_MENU_PAGE_ITEM];
    PagedTable *activeTable;
    PagedTable *firstRosterTable;
    PagedTable *secondRosterTable;

    if (page->step != pageStep) {
        page->previousStep = page->step;
        page->step = pageStep;
    }
    menu->messageDraw = 0;
    switch (pageStep) {
    case 1:
    case 2:
    case 3:
    case 7:
    case 9:
    case 10:
    case 11:
    default:
        if (x3_gCursorMemoryOff[0]) {
            x3_pagedTableSeek(&page->lists[0].table, 0);
        }
        x3_itemPageSetStep(4);
        break;
    case 4:
        activeTable = &page->lists[1].table;
        x3_sceneKeyGuideSetup(0x17, x3_messageTextGet(0x2A));
        x3_helpLineSetText(x3_messageTextGet(0x162));
        x3_setSteppedTarget(&gMainMenu->colorScaleStep, 0x40);
        x3_sceneSetStepTargets(0x80);
        /* menu is read again after the calls and each roster table has its own pointer: with
           gMainMenu->rosterTable[n] the stores fold into menu offsets and the block is loaded again */
        menu = gMainMenu;
        firstRosterTable = &menu->rosterTable[0];
        secondRosterTable = &menu->rosterTable[1];
        firstRosterTable->flags = (firstRosterTable->flags | 1) & ~0x60;
        /* signed: "altPageSize &= ~0x40" masks with andi 0xFFBF, the original with a register -0x41 */
        firstRosterTable->navOptions = (s16)firstRosterTable->navOptions & ~0x40;
        secondRosterTable->flags = (secondRosterTable->flags | 1) & ~0x60;
        secondRosterTable->navOptions = (s16)secondRosterTable->navOptions & ~0x40;
        if (page->previousStep == 1) {
            if (menu->itemPageOpened == 0 || x3_gCursorMemoryOff[0]) {
                x3_pagedTableSetPageSizes(activeTable, 10, 0x30);
                menu = gMainMenu;
            }
            menu->itemPageOpened = 1;
        }
        x3_itemPageListBuild();
        page->lists[1].mode = 1;
        x3_setSteppedTarget(&page->lists[1].fade, 0x80);
        x3_setSteppedTarget(&page->lists[0].fade, 0);
        x3_sceneSetActiveRecord(activeTable);
        x3_tiSheetCopyFields(&page->sheet, activeTable);
        page->sheet.originX = CELL_GS_X(0x10);
        page->sheet.originY = CELL_GS_Y(0x2F);
        page->sheet.columns = 1;
        page->sheet.rows = 10;
        page->sheet.valueColumn = 2;
        page->sheet.valueColumnB = 2;
        page->sheet.cellWidthA = 0x9E0;
        page->sheet.cellWidthB = 0x2A0;
        page->sheet.cellWidthC = 0;
        page->sheet.title = x3_messageTextGet(0x54);
        page->sheet.messageText = x3_messageTextGet(0x53);
        page->sheet.textB = 0;
        break;
    case 5:
    case 6:
        x3_sceneKeyGuideSetup(0x17, 0);
        x3_helpLineSetText(x3_messageTextGet(0x164));
        activeTable = &gMainMenu->rosterTable[page->roster];
        activeTable->flags = (activeTable->flags & ~1) | 0x40;
        if (pageStep == 6) {
            activeTable->flags |= 0x20;
            activeTable->navOptions |= 0x40;
        }
        x3_sceneSetActiveRecord(activeTable);
        x3_setSteppedTarget(&gMainMenu->colorScaleStep, 0x80);
        gMainMenu->controlBits |= MAIN_MENU_CONTROL_ROSTER_MARKS;
        break;
    case 8:
        x3_sceneKeyGuideSetup(0x13, 0);
        x3_helpLineSetText(x3_messageTextGet(0x161));
        x3_sceneSetStepTargets(0);
        page->lists[0].mode = 1;
        x3_setSteppedTarget(&page->lists[1].fade, 0);
        x3_setSteppedTarget(&page->lists[0].fade, 0x80);
        x3_sceneSetActiveRecord(&page->lists[0].table);
        break;
    case 12:
        x3_sceneKeyGuideSetup(7, 0);
        x3_sceneSetActiveRecord(0);
        gMainMenu->messageDraw = x3_sceneShowMsgPair166;
        break;
    }
    x3_helpBarTextSet(x3_messageTextGet(page->step >= 8 ? 0x15F : 0x15E));
}

/* Draws the item page: the item list (lists[1].table on the page's frame sheet, highlighted in steps 5..7 and 12,
   the item count beside each name, the help text of the current item below) at lists[1].fade, then the target list
   of the page's table on a sheet of its own at lists[0].fade, the help text of its current entry below. Greyed
   entries blend their colour with black. */
void x3_itemPageDraw(s32 rawAlpha) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_ITEM];
    PagedTable *detailTable;
    TiFrameSheet targetSheet;
    u32 color;
    s32 i;
    s32 alpha = rawAlpha & 0xFF;
    s32 fade; /* shared by both scaled alphas: the product written out at each call changes the code */

    x3_fontQueueColorState(0x80808080);
    if (page->lists[1].fade.level != 0) {
        /* assigned here: initialised at its declaration, the address is computed before the test */
        detailTable = &page->lists[1].table;
        fade = alpha * page->lists[1].fade.level >> 7;
        x3_xglFontSetAlphaScale(fade & 0xFF);
        x3_sheetFrameDrawGrid(&page->sheet);
        x3_sheetFrameDrawBox(&page->sheet);
        for (i = 0; i < detailTable->filledEntryCount; i++) {
            x3_pagedTableGetSlotByte(detailTable, i); /* read twice; the first value is not used */
            color = x3_pagedTableGetSlotByte(detailTable, i) > 0x10 ? 0x80767B5D : 0x80626262;
            if ((page->step >= 5 && page->step <= 7) || page->step == 12) {
                x3_sheetFrameDrawHighlight(&page->sheet, i, i == detailTable->cursor ? 0x5AF98980 : 0xF98980);
                if (i == detailTable->cursor) {
                    color = 0x80785C5A;
                }
            } else {
                x3_sheetFrameSetCellAlpha(&page->sheet, i, (x3_pagedTableGetSlotByte(detailTable, i) >> 1) & 0xFF);
            }
            if (x3_pagedTableGetKeyAt(detailTable, i) & PAGED_TABLE_KEY_DISABLED) {
                color = x3_colorBlendAverage(0x80000000, color);
            }
            x3_sheetFrameDrawText(&page->sheet, i, color,
                                  x3_itemTextGet(0, PAGED_TABLE_INT(x3_pagedTableGetEntryAt(detailTable, i)), 0));
            x3_sheetFrameDrawValue(&page->sheet, i, color,
                                   x3_inventoryCountGet(0, PAGED_TABLE_INT(x3_pagedTableGetEntryAt(detailTable, i))));
        }
        x3_fontQueueColorState(0x80626262);
        x3_entryTextBoxDrawKeepColour(
            0x10, 0x12A, x3_itemTextGet(0, PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(detailTable)), 1), 0xD8);
    }
    x3_xglFontResetState();
    x3_fontQueueColorState(0x80808080);
    if (page->lists[0].fade.level != 0) {
        targetSheet.originX = CELL_GS_X(0x56);
        targetSheet.originY = CELL_GS_Y(0x2F);
        targetSheet.columns = 1;
        targetSheet.cellWidthB = 0;
        targetSheet.rows = 9;
        targetSheet.cellWidthC = 0;
        targetSheet.cellWidthA = 0x1440;
        targetSheet.title = x3_messageTextGet(0x54);
        targetSheet.messageText = 0;
        targetSheet.textB = 0;
        x3_tiSheetCopyFields(&targetSheet, &page->lists[0].table);
        fade = alpha * page->lists[0].fade.level >> 7;
        x3_xglFontSetAlphaScale(fade & 0xFF);
        x3_sheetFrameDrawGrid(&targetSheet);
        x3_sheetFrameDrawBox(&targetSheet);
        for (i = 0; i < page->lists[0].table.filledEntryCount; i++) {
            x3_pagedTableGetSlotByte(&page->lists[0].table, i); /* read twice; the first value is not used */
            color = x3_pagedTableGetSlotByte(&page->lists[0].table, i) > 0x10 ? 0x80767B5D : 0x80626262;
            x3_sheetFrameSetCellAlpha(&targetSheet, i,
                                      (x3_pagedTableGetSlotByte(&page->lists[0].table, i) >> 1) & 0xFF);
            if (x3_pagedTableGetKeyAt(&page->lists[0].table, i) & PAGED_TABLE_KEY_DISABLED) {
                color = x3_colorBlendAverage(0x80000000, color);
                x3_sheetFrameDrawText(&targetSheet, i, color, x3_messageTextGet(0x165));
            } else {
                x3_sheetFrameDrawText(
                    &targetSheet, i, color,
                    x3_itemTextGet(8, PAGED_TABLE_INT(x3_pagedTableGetEntryAt(&page->lists[0].table, i)), 0));
            }
        }
        x3_fontQueueColorState(0x80626262);
        x3_entryTextBoxDrawKeepColour(
            0x10, 0x120,
            (x3_pagedTableGetKeyAt(&page->lists[0].table, page->lists[0].table.cursor) & PAGED_TABLE_KEY_DISABLED)
                ? 0
                : x3_itemTextGet(8, PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(&page->lists[0].table)), 1),
            0x1DE);
    }
    x3_xglFontSetAlphaScale(alpha);
}

/* Fills the ether page's table with the commands characterSlotValuesCollect gives for the character under the
   roster cursor; a command whose cost exceeds the character's EP is greyed. An empty list sets altPageSize bit 0x80. */
void x3_etherPageListBuild(void) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_ETHER];
    PagedTable *rosterTable;
    s32 character;
    BattleStats *characterStats;
    s32 etherCount;
    s32 i;
    s32 key;

    if (page->step == 2) {
        rosterTable = &gMainMenu->rosterTable[page->roster];
    } else {
        rosterTable = &gMainMenu->rosterPickTable[page->roster];
    }
    character = x3_battleRosterEntryIdGet(PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(rosterTable)), 0);
    characterStats = x3_unitGetValueById(character);
    etherCount = x3_characterSlotValuesCollect(character, gMainMenu->collectedIds);
    x3_pagedTableSetCount(&page->lists[0].table, etherCount);
    if (etherCount != 0) {
        for (i = 0; i < etherCount; i++) {
            key = 2;
            if (!x3_cheat_infinite_ep() &&
                characterStats->ep < x3_battleEtherEntryGet(gMainMenu->collectedIds[i])->baseCost) {
                key |= PAGED_TABLE_KEY_DISABLED;
            }
            x3_pagedTableSetEntry(&page->lists[0].table, i, PAGED_TABLE_VALUE(gMainMenu->collectedIds[i]), key);
        }
        x3_pagedTableSetTextBox(&page->lists[0].table, 0, 0xA0, 0x19);
        page->lists[0].table.flags |= 4;
        page->lists[0].table.navOptions &= ~0x80;
    } else {
        page->lists[0].table.navOptions |= 0x80;
    }
}

/* Update callback of the ether page: step 2 picks the caster in rosterTable, step 4 the ether, steps 5 and 6 the
   target (6: an ether for the whole party), which etherHealUse then heals. Back on the list when the caster's EP no
   longer covers the ether. Each case returns instead of breaking: with break its last calls are not tail calls. */
void x3_etherPageUpdate(s32 menuAction, s32 statusBits) {
    MainMenu *menu = gMainMenu;
    MainMenuPage *page = &menu->pages[MAIN_MENU_PAGE_ETHER];
    PagedTable *casterTable;
    BattleStats *casterStats;
    s32 targetRosterId;
    s32 casterRosterId;
    s32 etherId;

    if (page->lists[0].mode) {
        x3_pagedTableAnimateSlots(&page->lists[0].table);
    }
    x3_stepValueTowardTarget(&page->lists[0].fade);
    x3_stepValueTowardTarget(&page->alpha);
    switch (page->step) {
    /* the caster step; without its label the dispatch tests step < 4 instead of step < 5 */
    case 2:
    default:
        if (statusBits) {
            x3_etherPageListBuild();
        }
        if (menuAction == 0) {
            return;
        }
        if (menuAction > 0) {
            if (page->lists[0].table.filledEntryCount != 0) {
                x3_pagedTableSeek(&gMainMenu->rosterPickTable[page->roster],
                                  gMainMenu->rosterTable[page->roster].cursor);
                x3_etherPageSetStep(4);
                x3_seVoiceStartDefault(2);
            } else {
                x3_seVoiceStartDefault(3);
            }
        } else {
            /* through the table's address: rosterTable[roster].flags folds the two offsets into one */
            (&gMainMenu->rosterTable[page->roster])->flags |= 0x1;
            (&gMainMenu->rosterTable[page->roster])->flags &= ~0x40;
            x3_mainMenuSetPage(MAIN_MENU_PAGE_MAIN);
        }
        return;
    case 4:
        x3_tiSheetCopyTrailingField(&page->sheet, &page->lists[0].table);
        if (statusBits) {
            gMainMenu->etherCursor = page->lists[0].table.cursor;
        }
        if (menuAction == 0) {
            return;
        }
        if (menuAction > 0) {
            if (x3_battleEtherEntryGet(PAGED_TABLE_INT(x3_pagedTableGetEntryAt(&page->lists[0].table, menuAction - 1)))
                    ->flags &
                ITEM_TARGETS_PARTY) {
                x3_etherPageSetStep(6);
            } else {
                x3_etherPageSetStep(5);
            }
        } else {
            gMainMenu->controlBits &= ~MAIN_MENU_CONTROL_ROSTER_MARKS;
            x3_pagedTableSeek(&gMainMenu->rosterTable[page->roster], gMainMenu->rosterPickTable[page->roster].cursor);
            x3_etherPageSetStep(2);
        }
        return;
    case 5:
    case 6:
        /* the last call of this case is not a tail call: an early return for menuAction 0 makes it one */
        if (menuAction != 0) {
            if (menuAction > 0) {
                targetRosterId = x3_battleRosterEntryIdGet(gMainMenu->rosterTable[page->roster].cursor, page->roster);
                casterRosterId =
                    x3_battleRosterEntryIdGet(gMainMenu->rosterPickTable[page->roster].cursor, page->roster);
                if (x3_etherHealUse(casterRosterId, targetRosterId,
                                    PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(&page->lists[0].table)))) {
                    casterStats = x3_unitGetValueById(casterRosterId);
                    if (page->step == 2) {
                        casterTable = &gMainMenu->rosterTable[page->roster];
                    } else {
                        casterTable = &gMainMenu->rosterPickTable[page->roster];
                    }
                    etherId = PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(&page->lists[0].table));
                    if (!x3_cheat_infinite_ep() &&
                        casterStats->ep <
                            x3_unitEtherCostGet(
                                x3_battleRosterEntryIdGet(PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(casterTable)), 0),
                                etherId)) {
                        x3_etherPageSetStep(4);
                        x3_pagedTableSetSlotByte(&page->lists[0].table, page->lists[0].table.cursor, 0x80);
                    }
                    x3_seVoiceStartDefault(2);
                } else {
                    x3_seVoiceStartDefault(3);
                }
                return;
            }
            x3_etherPageSetStep(4);
            x3_pagedTableSetSlotByte(&page->lists[0].table, page->lists[0].table.cursor, 0x80);
        }
        break;
    }
}

/* Enters step of the ether page: 4 lists the caster's ethers, 5 and 6 pick the target (6 marks the whole party),
   any other step picks the caster and lays out the ether list. */
void x3_etherPageSetStep(s32 pageStep) {
    MainMenu *menu = gMainMenu;
    MainMenuPage *page = &menu->pages[MAIN_MENU_PAGE_ETHER];
    PagedTable *table;

    if (page->step != pageStep) {
        page->previousStep = page->step;
        page->step = pageStep;
    }
    switch (pageStep) {
    /* the caster pageStep; without its label the dispatch tests pageStep < 4 instead of pageStep < 5 */
    case 2:
    default:
        page->roster = 0;
        x3_setSteppedTarget(&menu->colorScaleStep, 0x80);
        gMainMenu->controlBits &= ~MAIN_MENU_CONTROL_ROSTER_MARKS;
        x3_helpLineSetText(x3_messageTextGet(0x190));
        /* through the table's address: rosterTable[roster].flags folds the two offsets into one */
        (&gMainMenu->rosterTable[page->roster])->flags &= ~0x1;
        (&gMainMenu->rosterTable[page->roster])->flags |= 0x40;
        (&gMainMenu->rosterPickTable[page->roster])->flags |= 0x1;
        /* one table local for the list here and the target roster in steps 5 and 6: with &page->lists[0].table in both
           calls the page pointer is not copied */
        table = &page->lists[0].table;
        x3_pagedTableSetPageSizes(table, 10, 0x20);
        x3_etherPageListBuild();
        page->lists[0].mode = 1;
        page->lists[0].table.flags |= 0x5;
        x3_setSteppedTarget(&page->lists[0].fade, 0x80);
        x3_sceneSetActiveRecord(&gMainMenu->rosterTable[page->roster]);
        x3_tiSheetCopyFields(&page->sheet, table);
        page->sheet.originX = CELL_GS_X(0x10);
        page->sheet.originY = CELL_GS_Y(0x2F);
        page->sheet.rows = 10;
        page->sheet.valueColumn = 3;
        page->sheet.valueColumnB = 2;
        page->sheet.cellWidthA = 0x9E << 4;
        page->sheet.cellWidthB = 0x2A << 4;
        page->sheet.columns = 1;
        page->sheet.cellWidthC = 0;
        page->sheet.title = x3_messageTextGet(0x54);
        page->sheet.messageText = x3_messageTextGet(0x3E);
        page->sheet.textB = 0;
        x3_setSteppedTarget(&page->alpha, 0);
        break;
    case 4:
        x3_helpLineSetText(x3_messageTextGet(0x191));
        (&gMainMenu->rosterTable[page->roster])->flags &= ~0x60;
        (&gMainMenu->rosterPickTable[page->roster])->flags &= ~0x1;
        (&gMainMenu->rosterTable[page->roster])->flags |= 0x1;
        page->lists[0].table.flags &= ~0x1;
        (&gMainMenu->rosterTable[page->roster])->navOptions &= ~0x40;
        x3_sceneSetActiveRecord(&page->lists[0].table);
        x3_etherPageListBuild();
        if (!x3_gCursorMemoryOff[0]) {
            x3_pagedTableSeek(&page->lists[0].table, gMainMenu->etherCursor);
        }
        x3_setSteppedTarget(&page->alpha, 0x80);
        break;
    case 5:
    case 6:
        x3_helpLineSetText(x3_messageTextGet(0x192));
        x3_setSteppedTarget(&gMainMenu->colorScaleStep, 0x80);
        gMainMenu->controlBits |= MAIN_MENU_CONTROL_ROSTER_MARKS;
        table = &gMainMenu->rosterTable[page->roster];
        table->flags &= ~0x1;
        table->flags |= 0x40;
        if (pageStep == 6) {
            table->flags |= 0x20;
            table->navOptions |= 0x40;
        }
        x3_sceneSetActiveRecord(table);
        break;
    }
    x3_helpBarTextSet(x3_messageTextGet(0x1));
}

/* Draw callback of the ether page: the ethers with their EP cost for the caster (highlighted while a target is
   picked), then the help text of the current ether. */
void x3_etherPageDraw(s32 rawAlpha) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_ETHER];
    PagedTable *casterTable;
    s32 alpha = rawAlpha & 0xFF;
    /* the faded alpha in its own local: inside the call's argument the product lands in another register */
    s32 fadedAlpha;
    s32 etherId;
    u32 colour;
    s32 i;

    x3_fontQueueColorState(0x80808080);
    if (page->step == 2) {
        casterTable = &gMainMenu->rosterTable[page->roster];
    } else {
        casterTable = &gMainMenu->rosterPickTable[page->roster];
    }
    if (page->lists[0].fade.level != 0) {
        fadedAlpha = (alpha * page->lists[0].fade.level) >> 7;
        x3_xglFontSetAlphaScale(fadedAlpha & 0xFF);
        x3_sheetFrameDrawGrid(&page->sheet);
        x3_sheetFrameDrawBox(&page->sheet);
        for (i = 0; i < page->lists[0].table.filledEntryCount; i++) {
            /* the slot byte is read twice; this first result is not used */
            x3_pagedTableGetSlotByte(&page->lists[0].table, i);
            if (x3_pagedTableGetSlotByte(&page->lists[0].table, i) > 0x10) {
                colour = 0x80767B5D;
            } else {
                colour = 0x80626262;
            }
            if (page->step >= 5) {
                x3_sheetFrameDrawHighlight(&page->sheet, i, (i == page->lists[0].table.cursor) ? 0x5AF98980 : 0xF98980);
                if (i == page->lists[0].table.cursor) {
                    colour = 0x80785C5A;
                }
            } else {
                x3_sheetFrameSetCellAlpha(&page->sheet, i, x3_pagedTableGetSlotByte(&page->lists[0].table, i) >> 1);
            }
            if (x3_pagedTableGetKeyAt(&page->lists[0].table, i) & PAGED_TABLE_KEY_DISABLED) {
                colour = x3_colorBlendAverage(0x80000000, colour);
            }
            etherId = PAGED_TABLE_INT(x3_pagedTableGetEntryAt(&page->lists[0].table, i));
            /* the record itself is not used: only its name is drawn */
            x3_battleEtherEntryGet(etherId);
            x3_sheetFrameDrawText(&page->sheet, i, colour, x3_battleEtherEntryTextGet(etherId, 0));
            x3_sheetFrameDrawValue(
                &page->sheet, i, colour,
                x3_unitEtherCostGet(
                    x3_battleRosterEntryIdGet(PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(casterTable)), 0), etherId));
        }
    }
    if (page->alpha.level != 0) {
        fadedAlpha = (alpha * page->alpha.level) >> 7;
        x3_xglFontSetAlphaScale(fadedAlpha & 0xFF);
        etherId = PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(&page->lists[0].table));
        x3_fontQueueColorState(0x80626262);
        x3_entryTextBoxDrawKeepColour(0x10, 0x12A, x3_battleEtherEntryTextGet(etherId, 1), 0xD8);
    }
    x3_xglFontSetAlphaScale(alpha);
}

/* Moves the skill-board cursor up to the nearest visible row (row 0 also resets the page), sizes the detail list
   (one entry for the last row, four otherwise) and greys its entries when the row cannot be learned. */
void x3_skillBoardPageListBuild(void) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_SKILL_BOARD];
    s32 i;

    for (;;) {
        if (x3_skillBoardRowVisible(gMainMenu->skillBoardView.character, gMainMenu->skillBoardView.page,
                                    gMainMenu->skillBoardView.row)) {
            break;
        }
        gMainMenu->skillBoardView.row--;
        if (gMainMenu->skillBoardView.row == 0) {
            gMainMenu->skillBoardView.page = 0;
            break;
        }
    }
    /* read as an array: the plain u8 declaration gives a gp-relative load, the original loads it by %hi/%lo */
    if (x3_gCursorMemoryOff[0]) {
        x3_pagedTableSeek(&page->lists[1].table, 0);
    }
    /* row 7 is the last row of a board page: one detail entry (the last-row learn), four otherwise */
    if (gMainMenu->skillBoardView.row == 7) {
        x3_pagedTableSetCount(&page->lists[1].table, 1);
    } else {
        x3_pagedTableSetCount(&page->lists[1].table, 4);
    }
    if (x3_skillBoardRowAvailable(gMainMenu->skillBoardView.character, gMainMenu->skillBoardView.page,
                                  gMainMenu->skillBoardView.row)) {
        for (i = 0; i < page->lists[1].table.filledEntryCount; i++) {
            /* without table the capacity is read at +0x78 from page instead of through a copy of the table */
            PagedTable *table = &page->lists[1].table;
            /* the mask stays in a register: plain "flags &= ~PAGED_TABLE_KEY_DISABLED" compiles to andi */
            s32 disabledMask = ~PAGED_TABLE_KEY_DISABLED;

            if (table->capacity != 0) {
                table->entryKeys[i].flags &= disabledMask;
            }
        }
    } else {
        for (i = 0; i < page->lists[1].table.filledEntryCount; i++) {
            PagedTable *table = &page->lists[1].table;

            if (table->capacity != 0) {
                table->entryKeys[i].flags |= PAGED_TABLE_KEY_DISABLED;
            }
        }
    }
}

/* One frame of the skill-board page: fades, the step's input (8 moves the board cursor, 9 picks a node, 10 runs the
   Yes/No prompt, 12 plays the last-row animation) and the detail list fade while the cursor rests. */
void x3_skillBoardPageUpdate(s32 status, s32 statusBits) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_SKILL_BOARD];
    PagedTable *detailTable;
    s32 roster;
    s32 boardPage;
    s32 boardRow;
    s32 cursor;
    s32 cost;
    const char *text;

    x3_stepValueTowardTarget(&page->alpha);
    x3_stepValueTowardTarget(&page->lists[1].fade);
    if (page->lists[0].mode != 0) {
        x3_pagedTableAnimateSlots(&page->lists[0].table);
    }
    if (page->lists[1].mode != 0) {
        x3_pagedTableAnimateSlots(&page->lists[1].table);
    }
    if (gMainMenu->controlBits & MAIN_MENU_CONTROL_ROSTER_MOVED) {
        if (page->step == 8 || page->step == 9) {
            roster = page->roster;
            gMainMenu->skillBoardView.character =
                x3_battleRosterEntryIdGet(gMainMenu->rosterTable[roster].cursor, roster);
            x3_skillBoardPageListBuild();
        }
    }
    switch (page->step) {
    case 2:
    case 3:
    case 4:
    default:
        if (status != 0) {
            if (status > 0) {
                x3_skillBoardPageSetStep(8);
            } else {
                gMainMenu->controlBits &= ~0x80;
                /* pointer form: rosterTable[page->roster].flags folds the offset into the load, swapping registers */
                (gMainMenu->rosterTable + page->roster)->flags |= 1;
                x3_mainMenuSetPage(0);
            }
        } else if (x3_menuPadConfirmPressed()) {
            x3_skillBoardPageSetStep(7);
        }
        break;
    case 8:
        boardPage = gMainMenu->skillBoardView.page;
        boardRow = gMainMenu->skillBoardView.row;
        /* the board pages sit in a column 2, 0, 1, 3; up and down pick the neighbour, left and right step the row.
           The tables are unsized: with [4] both share one stack slot */
        if (x3_menuPadStatusGet()->repeated & PAD_UP) {
            s32 pageAbove[] = {2, 0, 2, 1};
            boardPage = pageAbove[boardPage & 3];
        } else if (x3_menuPadStatusGet()->repeated & PAD_DOWN) {
            s32 pageBelow[] = {1, 3, 0, 3};
            boardPage = pageBelow[boardPage & 3];
        }
        if (x3_menuPadStatusGet()->repeated & PAD_LEFT) {
            boardRow--;
        }
        if (x3_menuPadStatusGet()->repeated & PAD_RIGHT) {
            boardRow++;
        }
        if (boardRow == 0) {
            boardPage = 0;
        }
        if (x3_menuPadStatusGet()->repeated & (PAD_UP | PAD_RIGHT | PAD_DOWN | PAD_LEFT)) {
            if (x3_skillBoardRowVisible(gMainMenu->skillBoardView.character, boardPage, boardRow)) {
                if (gMainMenu->skillBoardView.page != boardPage || gMainMenu->skillBoardView.row != boardRow) {
                    x3_seVoiceStartDefault(1);
                }
                gMainMenu->skillBoardView.page = boardPage;
                gMainMenu->skillBoardView.row = boardRow;
                x3_skillBoardPageListBuild();
            }
        }
        x3_tiSheetCopyTrailingField(&page->sheet, &page->lists[1].table);
        if (x3_menuPadStatusGet()->pressed & PAD_SQUARE) {
            x3_seVoiceStartDefault(6);
            gMainMenu->skillBoardView.nodeListHidden ^= 1;
            x3_sceneKeyGuideSetup(0x1F, x3_messageTextGet(gMainMenu->skillBoardView.nodeListHidden ? 0x2D : 0x26));
        } else if (x3_menuPadConfirmPressed()) {
            x3_seVoiceStartDefault(2);
            gMainMenu->skillBoardView.cursorLit = 0;
            x3_skillBoardPageSetStep(9);
        } else if (x3_menuPadCancelPressed()) {
            x3_seVoiceStartDefault(8);
            x3_skillBoardFadeOut(&gMainMenu->skillBoardView);
            x3_skillBoardPageSetStep(2);
        }
        break;
    case 9:
        x3_tiSheetCopyTrailingField(&page->sheet, &page->lists[1].table);
        if (x3_menuPadStatusGet()->pressed & PAD_SQUARE) {
            x3_seVoiceStartDefault(6);
            gMainMenu->skillBoardView.nodeListHidden ^= 1;
            x3_sceneKeyGuideSetup(0x1F, x3_messageTextGet(gMainMenu->skillBoardView.nodeListHidden ? 0x2D : 0x26));
        } else if (x3_menuPadConfirmPressed()) {
            if (!x3_skillBoardRowAvailable(gMainMenu->skillBoardView.character, gMainMenu->skillBoardView.page,
                                           gMainMenu->skillBoardView.row)) {
                x3_seVoiceStartDefault(3);
            } else if (!x3_skillBoardRowBitTest(gMainMenu->skillBoardView.character, gMainMenu->skillBoardView.page,
                                                gMainMenu->skillBoardView.row, page->lists[1].table.cursor)) {
                cost = x3_skillBoardNodeCostGet(gMainMenu->skillBoardView.character, gMainMenu->skillBoardView.page,
                                                gMainMenu->skillBoardView.row, page->lists[1].table.cursor);
                if (x3_expRecordGet(gMainMenu->skillBoardView.character)->skillPoints < cost) {
                    x3_seVoiceStartDefault(3);
                    page->selectedEntry = 0;
                    x3_skillBoardPageSetStep(11);
                } else {
                    x3_seVoiceStartDefault(2);
                    x3_skillBoardPageSetStep(10);
                }
            }
        } else if (status < 0) {
            x3_skillBoardPageSetStep(8);
        }
        break;
    case 10:
        if (x3_choicePromptUpdate(&gMainMenu->prompt, 1)) {
            detailTable = &page->lists[1].table;
            cursor = detailTable->cursor;
            if (detailTable->capacity != 0) {
                detailTable->entryKeys[cursor].flags &= ~PAGED_TABLE_KEY_DIMMED;
            }
            /* the cursor is read again here: passing the local drops the reload after the key store */
            x3_pagedTableSetSlotByte(detailTable, detailTable->cursor, 0x80);
            if (gMainMenu->prompt.state != 0) {
                x3_seVoiceStartDefault(8);
                x3_skillBoardPageSetStep(9);
            } else {
                x3_seVoiceStartDefault(0x1E);
                x3_skillBoardNodeLearn(gMainMenu->skillBoardView.character, gMainMenu->skillBoardView.page,
                                       gMainMenu->skillBoardView.row, page->lists[1].table.cursor);
                if (gMainMenu->skillBoardView.page < 2 &&
                    !x3_skillBoardLastRowNodeTest(gMainMenu->skillBoardView.character,
                                                  gMainMenu->skillBoardView.page) &&
                    x3_skillBoardRowAvailable(gMainMenu->skillBoardView.character, gMainMenu->skillBoardView.page, 7)) {
                    gMainMenu->skillBoardView.nodeListHidden = 0;
                    x3_skillBoardLastRowNodeLearn(gMainMenu->skillBoardView.character, gMainMenu->skillBoardView.page);
                    x3_skillBoardPageSetStep(12);
                } else {
                    x3_skillBoardPageSetStep(9);
                }
            }
        }
        break;
    case 11:
        if (x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
            x3_seVoiceStartDefault(8);
            x3_skillBoardPageSetStep(9);
        }
        break;
    case 12:
        x3_stepValueTowardTarget(&gMainMenu->skillBoardView.steppedValues[1]);
        if (gMainMenu->skillBoardView.row != 7 && gMainMenu->skillBoardView.steppedValues[1].level >= 0x400) {
            gMainMenu->skillBoardView.row = 7;
            x3_skillBoardPageListBuild();
            x3_seVoiceStartDefault(0x1E);
        }
        if (gMainMenu->skillBoardView.steppedValues[1].level == 0x1000) {
            if (x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
                x3_seVoiceStartDefault(2);
                x3_skillBoardPageSetStep(9);
            }
        }
        break;
    case 5:
        if (x3_skillBgIsReady()) {
            gMainMenu->autoplayTick = 0x90;
            x3_skillBoardPageSetStep(8);
        }
        break;
    case 6:
        if (x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
            page->choice++;
            text = x3_messageTextGet(page->choice * 2 + 0x352);
            x3_seVoiceStartDefault(2);
            if (text[0] == 'e' && text[1] == 0) {
                gMainMenu->controlBits &= ~MAIN_MENU_CONTROL_NO_EXIT;
                x3_skillBoardPageSetStep(8);
            }
        }
        break;
    case 7:
        if (x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
            x3_seVoiceStartDefault(8);
            x3_skillBoardPageSetStep(2);
        }
        break;
    }
    if (page->step == 8 || page->step == 9) {
        if (x3_menuPadStatusGet()->held != 0 || (gMainMenu->skillBoardView.nodeListHidden != 0 && page->step == 8)) {
            page->lists[0].fade.level = 0;
            x3_setSteppedValue(&page->lists[1].fade, 0, 0);
        } else if (page->lists[1].fade.targetLevel == 0) {
            page->lists[0].fade.level++;
            if (page->lists[0].fade.level >= 0x5A) {
                x3_setSteppedValue(&page->lists[1].fade, 0, 0x1E0);
            }
        }
    }
    if (page->step != 10) {
        x3_choicePromptUpdate(&gMainMenu->prompt, 0);
    }
}

/* Enters a step of the skill-board page: steps 1 to 4 build the four-entry node list and attach the board camera,
   5 and 6 leave the page, 7 shows the message window, 8 and 9 move the pad between the board and the node list,
   10 opens the Yes/No prompt, 11 shows the cannot-afford window and 12 starts the last-row animation. The menu local is
   read once before the switch; writing the global at each use reloads it inside the cases. */
void x3_skillBoardPageSetStep(s32 step) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_SKILL_BOARD];
    MainMenu *menu;
    PagedTable *detailTable;
    s32 cursor;
    s32 flagMask;

    x3_setSteppedValue(&page->lists[0].fade, 0, 0);
    x3_setSteppedValue(&page->lists[1].fade, 0, 0);
    if (page->step != step) {
        page->previousStep = page->step;
        page->step = step;
    }
    menu = gMainMenu;
    menu->messageDraw = 0;
    switch (step) {
    case 2:
    case 3:
    case 4:
    default:
        detailTable = &page->lists[1].table;
        menu->controlBits = (menu->controlBits & ~MAIN_MENU_CONTROL_ROSTER_MARKS) | 0x80;
        x3_sceneKeyGuideSetup(0x17, 0);
        page->roster = 0;
        x3_setSteppedTarget(&gMainMenu->colorScaleStep, 0x80);
        x3_sceneSetStepTargets(0x80);
        x3_setSteppedTarget(&page->alpha, 0);
        x3_helpLineSetText(x3_messageTextGet(0x1C3));
        /* pointer sum: the indexed form folds the field offset into the address */
        (gMainMenu->rosterTable + page->roster)->flags &= ~PAGED_TABLE_CURSOR_UNLIT;
        page->lists[0].mode = 0;
        x3_sceneSetActiveRecord(&gMainMenu->rosterTable[page->roster]);
        if (x3_gSaveImage.cursorMemoryOff) {
            x3_skillBoardCameraAttach(
                &gMainMenu->skillBoardView,
                x3_battleRosterEntryIdGet(gMainMenu->rosterTable[page->roster].cursor, page->roster), 0, 0);
        } else {
            x3_skillBoardCameraAttach(
                &gMainMenu->skillBoardView,
                x3_battleRosterEntryIdGet(gMainMenu->rosterTable[page->roster].cursor, page->roster),
                gMainMenu->skillBoardView.page, gMainMenu->skillBoardView.row);
        }
        x3_pagedTableSetPageSizes(detailTable, 4, 0x80);
        x3_pagedTableAppend(detailTable, (void *)0, 2);
        x3_pagedTableAppend(detailTable, (void *)1, 2);
        x3_pagedTableAppend(detailTable, (void *)2, 2);
        x3_pagedTableAppend(detailTable, (void *)3, 2);
        x3_pagedTableSetTextBox(detailTable, 0, 0xEC, 0x16);
        detailTable->flags |= PAGED_TABLE_CURSOR_UNLIT;
        gMainMenu->pendingMode = 0;
        break;
    case 8:
        detailTable = &page->lists[1].table;
        x3_sceneKeyGuideSetup(0x1F, x3_messageTextGet(menu->skillBoardView.nodeListHidden ? 0x2D : 0x26));
        x3_helpLineSetText(x3_messageTextGet(0x1C8));
        x3_sceneSetStepTargets(0);
        x3_skillBoardFadeIn(&gMainMenu->skillBoardView);
        x3_setSteppedTarget(&page->alpha, 0x80);
        x3_sceneSetActiveRecord(0);
        page->lists[1].mode = 2;
        gMainMenu->skillBoardView.character =
            x3_battleRosterEntryIdGet(gMainMenu->rosterTable[page->roster].cursor, page->roster);
        x3_skillBoardPageListBuild();
        detailTable->flags |= PAGED_TABLE_CURSOR_UNLIT;
        gMainMenu->skillBoardView.cursorLit = 1;
        gMainMenu->pendingMode = 2;
        break;
    case 9:
        detailTable = &page->lists[1].table;
        x3_sceneKeyGuideSetup(0x1F, x3_messageTextGet(menu->skillBoardView.nodeListHidden ? 0x2D : 0x26));
        x3_helpLineSetText(x3_messageTextGet(0x1C9));
        /* the mask local is needed: detailTable->flags &= ~PAGED_TABLE_CURSOR_UNLIT loads the word before the mask */
        flagMask = ~PAGED_TABLE_CURSOR_UNLIT;
        detailTable->flags &= flagMask;
        x3_sceneSetActiveRecord(detailTable);
        break;
    case 10:
        detailTable = &page->lists[1].table;
        cursor = detailTable->cursor; /* read before the capacity test, as the original orders the loads */
        if (detailTable->capacity != 0) {
            detailTable->entryKeys[cursor].flags |= PAGED_TABLE_KEY_DIMMED;
        }
        x3_sceneKeyGuideSetup(7, 0);
        x3_helpLineSetText(x3_messageTextGet(0x1CD));
        x3_sceneSetActiveRecord(0);
        x3_choicePromptInit(&gMainMenu->prompt, x3_messageTextGet(0x1CC), 1, 0x100);
        break;
    case 11:
        x3_sceneKeyGuideSetup(7, 0);
        x3_sceneSetActiveRecord(0);
        break;
    case 12:
        x3_sceneKeyGuideSetup(7, 0);
        x3_sceneSetActiveRecord(0);
        x3_setSteppedValue(&gMainMenu->skillBoardView.steppedValues[1], 0, 0x1000);
        break;
    case 5:
        x3_sceneKeyGuideSetup(0, 0);
        x3_sceneSetStepTargets(0);
        x3_setSteppedTarget(&page->alpha, 0);
        x3_helpLineSetText(0);
        gMainMenu->controlBits |= MAIN_MENU_CONTROL_NO_EXIT;
        break;
    case 6:
        x3_sceneKeyGuideSetup(0, 0);
        x3_sceneSetStepTargets(0);
        x3_setSteppedTarget(&page->alpha, 0x80);
        x3_helpLineSetText(0);
        x3_setStatusBits(0xFFFF, 0xFFFF);
        gMainMenu->controlBits &= ~MAIN_MENU_CONTROL_AUTOPLAY;
        page->choice = 0;
        break;
    case 7:
        x3_sceneKeyGuideSetup(7, 0);
        x3_sceneSetActiveRecord(0);
        gMainMenu->messageDraw = x3_sceneShowMsgPair1D1;
        break;
    }
    if (step == 5 || step == 6) {
        x3_helpBarTextSet(0);
    } else {
        x3_helpBarTextSet(x3_messageTextGet(2));
    }
}

/* Draws the skill-board page: the character and the board with the node list, the description of the node under
   the cursor, the legend of the three node cells, and the message window or prompt of steps 6, 10, 11 and 12. */
void x3_skillBoardPageDraw(s32 rawAlpha) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_SKILL_BOARD];
    s32 fontAlpha = rawAlpha & 0xFF;
    s32 fadedAlpha;
    s32 listY;
    PagedTable *detailTable;
    s32 nodeType;
    const char *titleText;
    const char *formatText;

    if (page->alpha.level != 0) {
        fadedAlpha = (fontAlpha * page->alpha.level) >> 7;
        x3_xglFontResetState();
        x3_xglFontSetAlphaScale(fadedAlpha & 0xFF);
        x3_fontQueueColorState(0x80808080);
        x3_characterExpPanelDraw(0x10, 0x2F, gMainMenu->skillBoardView.character);
        if (gMainMenu->skillBoardView.row > 0) {
            x3_slotHelpTextDraw(0xB0, 0x2F, gMainMenu->skillBoardView.character, gMainMenu->skillBoardView.page);
        }
        if (gMainMenu->skillBoardView.page == 3 && gMainMenu->skillBoardView.nodeListHidden) {
            listY = 0x80;
        } else {
            listY = 0x11E;
        }
        if ((!gMainMenu->skillBoardView.nodeListHidden && page->step >= 8) || page->step >= 9) {
            detailTable = &page->lists[1].table;
            x3_skillBoardNodeListDraw(0x10, listY, &gMainMenu->skillBoardView, detailTable);
            if (page->step >= 9) {
                /* row 7 is the last row of a board page */
                if (gMainMenu->skillBoardView.row == 7 &&
                    (x3_pagedTableGetKeyAt(detailTable, detailTable->cursor) & PAGED_TABLE_KEY_DISABLED)) {
                    x3_fontQueueColorState(0x80626262);
                    x3_entryTextBoxDrawKeepColour(0x110, listY, x3_messageTextGet(0x165), 0xE0);
                } else {
                    nodeType =
                        x3_skillBoardNodeTypeGet(gMainMenu->skillBoardView.character, gMainMenu->skillBoardView.page,
                                                 gMainMenu->skillBoardView.row, page->lists[1].table.cursor);
                    x3_entryTextBoxDrawByTable(
                        0x110, listY, nodeType,
                        x3_skillBoardNodeValueGet(gMainMenu->skillBoardView.character, gMainMenu->skillBoardView.page,
                                                  gMainMenu->skillBoardView.row, page->lists[1].table.cursor));
                }
            }
        }
    }
    if (page->lists[1].fade.level != 0) {
        fadedAlpha = (fontAlpha * page->lists[1].fade.level) >> 9;
        x3_xglFontSetAlphaScale(fadedAlpha & 0xFF);
        x3_entryTextBoxDraw(0x10, 0x8E, 0, 0x90);
        x3_fontQueueColorState(0x80808080);
        x3_fontDrawRectOfCell(CELL_GS_X(0x17), CELL_GS_Y(0xA1), 0xC);
        x3_fontDrawRectOfCell(CELL_GS_X(0x17), CELL_GS_Y(0xB7), 0xD);
        x3_fontDrawRectOfCell(CELL_GS_X(0x17), CELL_GS_Y(0xCD), 0xE);
        x3_xglFontPrintTitle();
        x3_xglFontPrintScaleEscape(0xE);
        x3_xglFontPrintShadowEffect(0, 0, 0);
        x3_xglFontSetColor(0x62, 0x62, 0x62);
        x3_xglFontPrintAlphaCommand(0x44, 0, 0x80);
        x3_xglFontPrintIndexed(0x3C, 0xA0, x3_messageTextGet(0x1F8));
        x3_xglFontPrintIndexed(0x3C, 0xB6, x3_messageTextGet(0x1F9));
        x3_xglFontPrintIndexed(0x3C, 0xCC, x3_messageTextGet(0x1FA));
    }
    x3_xglFontSetAlphaScale(fontAlpha);
    if (page->step == 11) {
        x3_xglFontResetState();
        x3_fontQueueColorState(0x40000000);
        x3_fontQueueSprite(CELL_GS_X(0), CELL_GS_Y(0), CELL_GS_X(0x200), CELL_GS_Y(0x1C0));
        titleText = x3_messageTextGet(0x5A);
        x3_centeredTextWindowDraw(0x100, 0xA0, titleText, x3_messageTextGet(page->selectedEntry + 0x1CA));
    }
    if (page->step == 10) {
        x3_xglFontResetState();
        x3_choicePromptDraw(&gMainMenu->prompt, 0, 0xAE);
    }
    if (page->step == 12 && gMainMenu->skillBoardView.steppedValues[1].level == 0x1000) {
        x3_xglFontResetState();
        x3_fontQueueColorState(0x40000000);
        x3_fontQueueSprite(CELL_GS_X(0), CELL_GS_Y(0), CELL_GS_X(0x200), CELL_GS_Y(0x1C0));
        formatText = x3_messageTextGet(0x1CE);
        sprintf(x3_gFontNumberBuffer, formatText, x3_messageTextGet(gMainMenu->skillBoardView.page + 0x1FB));
        x3_centeredTextWindowDraw(0x100, 0xA0, x3_gFontNumberBuffer,
                                  x3_messageTextGet(gMainMenu->skillBoardView.page + 0x1CF));
    }
    if (page->step == 6) {
        x3_xglFontResetState();
        x3_fontQueueColorState(0x40000000);
        x3_fontQueueSprite(CELL_GS_X(0), CELL_GS_Y(0), CELL_GS_X(0x200), CELL_GS_Y(0x1C0));
        titleText = x3_messageTextGet(page->choice * 2 + 0x352);
        x3_multiLineTextWindowDraw(0x100, 0xA0, titleText, x3_messageTextGet(page->choice * 2 + 0x353));
    }
    x3_xglFontSetAlphaScale(fontAlpha);
}

/* PORT: the key guide of the options page: the standard keys with the square button for a help of several pages,
 * and the buttons of the tabs (x3_options_tabs.h). */
static void optionsPageKeyGuide(int moreHelp) {
    x3_sceneKeyGuideSetup(0x17, moreHelp ? x3_options_tabs_help_key() : 0);
    x3_options_tabs_guide_add();
    x3_keyGuideCommit();
}

/* One update of the entry of the game's options under the cursor: the confirm button opens the monitor setup or
   resets the options, left and right switch an option. PORT: a function of its own, which the options that the title
   opens share (saveScreen.c). */
void x3_optionsEntryStep(s32 entry) {
    void *monitorBuffer;

    if (x3_menuPadConfirmPressed()) {
        switch (entry) {
        case 4:
            monitorBuffer = x3_memPoolAlloc(0x2800);
            x3_seVoiceStartDefault(2);
            x3_menuFrameStep();
            x3_monitorSetupRun(monitorBuffer);
            x3_memPoolFree(monitorBuffer);
            break;
        case 6:
            x3_xglMcOptionsReset();
            x3_monitorSetupRun(MONITOR_RESET);
            x3_seVoiceStartDefault(2);
            break;
        case 7: x3_seVoiceStartDefault(3); break;
        }
    } else if (x3_menuPadStatusGet()->pressed & (PAD_RIGHT | PAD_LEFT)) {
        switch (entry) {
        case 0:
            x3_gSaveImage.soundMode ^= 1;
            x3_soundDriverSetStreamMode(x3_gSaveImage.soundMode);
            x3_seVoiceStartDefault(1);
            break;
        case 1:
            x3_gSaveImage.subtitlesOn ^= 1;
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
        case 3:
            x3_gSaveImage.cursorMemoryOff ^= 1;
            x3_seVoiceStartDefault(1);
            break;
        case 5:
            x3_xglMcLanguageCycle(x3_menuPadStatusGet()->pressed & PAD_LEFT ? -1 : 1);
            x3_seVoiceStartDefault(1);
            break;
        case 8:
            x3_gSaveImage.messageSkip ^= 1;
            x3_seVoiceStartDefault(1);
            break;
        }
    }
}

/* Update of the options page: the selected entry's help text, the monitor setup, the option reset and the toggles of
   the save-image options; cancel closes the page. */
void x3_optionsPageUpdate(s32 status, s32 statusBits) {
    MainMenuPage *page = &gMainMenu->pages[MAIN_MENU_PAGE_OPTIONS];
    s32 entry;

    x3_helpBarTextSet(x3_messageTextGet(page->lists[0].mode != 0 ? 0x1C1 : 8));
    /* PORT: the tabs come first. The game's list takes the pad only while its tab is open. */
    if (page->lists[0].mode == 0) {
        switch (x3_options_tabs_update()) {
        case X3_OPTIONS_TABS_CHANGED:
            x3_sceneSetActiveRecord(x3_options_tabs_current() == 0 ? &page->lists[0].table : 0);
            x3_stepValueTowardTarget(&page->alpha);
            return;
        case X3_OPTIONS_TABS_PROGRAM: x3_stepValueTowardTarget(&page->alpha); return;
        case X3_OPTIONS_TABS_CANCEL:
            x3_seVoiceStartDefault(8);
            x3_mainMenuSetPage(MAIN_MENU_PAGE_MAIN);
            return;
        }
    }
    if (page->lists[0].mode == 0) {
        x3_pagedTableAnimateSlots(&page->lists[0].table);
        if (status < 0) {
            x3_mainMenuSetPage(MAIN_MENU_PAGE_MAIN);
        } else {
            entry = PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(&page->lists[0].table));
            x3_helpLineSetText(x3_messageTextGet(entry + 0x1A4));
            x3_optionsEntryStep(entry);
        }
    } else if (x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
        page->lists[0].mode = 0;
        x3_setSteppedTarget(&page->alpha, 0);
        optionsPageKeyGuide(0);
        x3_sceneSetActiveRecord(&page->lists[0].table);
        x3_seVoiceStartDefault(8);
    }
    /* PORT: what the player changed here becomes the program's settings. */
    x3_xglMcOptionsStore();
    x3_stepValueTowardTarget(&page->alpha);
}

/* Draw slot of MAIN_MENU_PAGE_OPTIONS: the option list at (0x30, 0x30), faded as page alpha rises (0x80 is invisible).
 */
void x3_optionsPageDraw(s32 rawAlpha) {
    s32 fontAlpha;
    MainMenuPage *options;

    fontAlpha = rawAlpha & 0xFF;
    options = &gMainMenu->pages[MAIN_MENU_PAGE_OPTIONS];
    x3_xglFontSetAlphaScale(((fontAlpha * (0x80 - options->alpha.level)) >> 7) & 0xFF);
    /* PORT: the tabs' names take the place of the list's first lines, and the list sits below them. A tab of the
     * program's settings draws its own list. */
    x3_options_tabs_draw(X3_OPTIONS_TABS_BAR_Y);
    if (x3_options_tabs_current() == 0) {
        x3_optionListDraw(X3_OPTIONS_TABS_X, X3_OPTIONS_TABS_LIST_Y, &options->lists[0].table, 0);
    } else {
        x3_options_tabs_list_draw(X3_OPTIONS_TABS_LIST_Y);
    }
    x3_xglFontSetAlphaScale(fontAlpha);
}

/* Page update of page 7, the Segment File screen (set up after segmentFileInit): ticks the screen and waits for
   segmentFileDone, then triangle starts the exit (startPending = 1) and any other state returns to page 0. */
void x3_segmentFilePageUpdate(s32 status, s32 statusBits) {
    x3_segmentFileStep();
    gMainMenu->controlBits |= MAIN_MENU_CONTROL_MAIN_KEYS;
    if (x3_segmentFileDone() == 0) {
        return;
    }
    gMainMenu->controlBits &= ~MAIN_MENU_CONTROL_NO_EXIT;
    x3_segmentFileRelease();
    if (x3_menuPadStatusGet()->pressed & PAD_TRIANGLE) {
        gMainMenu->startPending = 1;
        x3_seVoiceStartDefault(7);
        return;
    }
    x3_mainMenuSetPage(0);
}

/* Draw slot 7 (the Segment File page that segmentFilePageUpdate runs): sets the font alpha, updates the frame state and
 * queues the black sprite. */
void x3_segmentFilePageDraw(s32 rawAlpha) {
    x3_xglFontSetAlphaScale(rawAlpha & 0xFF);
    x3_segmentFileDraw();
    x3_fontQueueSpriteBlack();
}

/* Page update of page 8, the Database screen (set up after databaseScreenInit): ticks the screen and mirrors
   databaseTopChoiceShown into the main-keys control bit; once databaseExitRequested, it shuts the Database screen down,
   then triangle starts the exit (startPending = 1) and any other state returns to page 0. */
void x3_databasePageUpdate(s32 status, s32 statusBits) {
    s32 controlBits;

    x3_databaseScreenFrame();
    if (x3_databaseTopChoiceShown() != 0) {
        controlBits = gMainMenu->controlBits | MAIN_MENU_CONTROL_MAIN_KEYS;
    } else {
        controlBits = gMainMenu->controlBits & ~MAIN_MENU_CONTROL_MAIN_KEYS;
    }
    gMainMenu->controlBits = controlBits;
    if (x3_databaseExitRequested() == 0) {
        return;
    }
    gMainMenu->controlBits &= ~MAIN_MENU_CONTROL_NO_EXIT;
    x3_databaseScreenShutdown();
    if (x3_menuPadStatusGet()->pressed & PAD_TRIANGLE) {
        x3_seVoiceStartDefault(7);
        gMainMenu->startPending = 1;
        return;
    }
    x3_mainMenuSetPage(0);
}

/* Draw slot 8 (the Database page): sets the font alpha; only at full alpha (0x80) it runs databaseScreenDraw and queues
 * the black sprite. */
void x3_databasePageDraw(s32 rawAlpha) {
    s32 fontAlpha;

    fontAlpha = rawAlpha & 0xFF;
    x3_xglFontSetAlphaScale(fontAlpha);
    if (fontAlpha != 0x80) {
        return;
    }
    x3_databaseScreenDraw();
    x3_fontQueueSpriteBlack();
}

/* One frame of the menu: the roster and main-list keys, the gated main entry, the active table and the page update,
   the roster animations, the exit key, the autoplay run, the fades and the staged opening. */
void x3_mainMenuScreenUpdate(void) {
    /* holds the global where the original keeps it in one register, read again after each call; a statement that
       passes a field to a call reads the global itself */
    MainMenu *menu;
    /* the LOCKED and NO_EXIT tests read the bits through a local: tested in place, the branch slots reuse the load */
    u16 controlBits;
    s32 statusBits = 0;
    s32 status = 0;

    menu = gMainMenu;
    menu->controlBits &= ~MAIN_MENU_CONTROL_ROSTER_MOVED;
    if (menu->controlBits & MAIN_MENU_CONTROL_ROSTER_KEYS) {
        if (x3_menuPadStatusGet()->pressed & PAD_L1) {
            x3_pagedTableMoveCursor(&gMainMenu->rosterTable[gMainMenu->swapTargets], -1);
            gMainMenu->controlBits |= MAIN_MENU_CONTROL_ROSTER_MOVED;
            x3_seVoiceStartDefault(1);
        }
        if (x3_menuPadStatusGet()->pressed & PAD_R1) {
            x3_pagedTableMoveCursor(&gMainMenu->rosterTable[gMainMenu->swapTargets], 1);
            gMainMenu->controlBits |= MAIN_MENU_CONTROL_ROSTER_MOVED;
            x3_seVoiceStartDefault(1);
        }
        menu = gMainMenu;
        controlBits = menu->controlBits;
        if ((controlBits & MAIN_MENU_CONTROL_ROSTER_LOCKED) && menu->swapTargets == 0) {
            x3_sceneRosterCursorSkipReserved(x3_menuPadStatusGet()->pressed & PAD_L1);
            menu = gMainMenu;
        }
    }
    if (menu->controlBits & MAIN_MENU_CONTROL_MAIN_KEYS) {
        if (x3_menuPadStatusGet()->pressed & PAD_L2) {
            x3_pagedTableStepCursorUnmasked(&gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table, -1,
                                            PAGED_TABLE_KEY_FIXED_FRAME | PAGED_TABLE_KEY_DISABLED);
            x3_saveLoadMenuSwitchPage(
                PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(&gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table)) +
                1);
            x3_seVoiceStartDefault(6);
        }
        if (x3_menuPadStatusGet()->pressed & PAD_R2) {
            x3_pagedTableStepCursorUnmasked(&gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table, 1,
                                            PAGED_TABLE_KEY_FIXED_FRAME | PAGED_TABLE_KEY_DISABLED);
            x3_saveLoadMenuSwitchPage(
                PAGED_TABLE_INT(x3_pagedTableGetCurrentEntry(&gMainMenu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table)) +
                1);
            x3_seVoiceStartDefault(6);
        }
    }
    /* the gated main entry opens once a record is loaded and the font debug-print flag or unlock bit 0x2 is set */
    if (x3_skillBgIsReady() &&
        ((x3_xglFontGetFlags() & FONT_STATE_DEBUG_PRINT) || (x3_gBattleRosterTable.unlockFlags & 0x2))) {
        menu = gMainMenu;
        pagedTableKeyClear(&menu->pages[MAIN_MENU_PAGE_MAIN].lists[0].table, menu->gatedMainEntry,
                           PAGED_TABLE_KEY_DISABLED);
    } else {
        /* read in both arms: a single read after the if compiles to a register copy */
        menu = gMainMenu;
    }
    if (menu->activeRecord != 0) {
        statusBits = x3_pagedTableUpdate(menu->activeRecord, &status);
        menu = gMainMenu;
    }
    if (menu->pageUpdate != 0) {
        menu->pageUpdate(status, statusBits);
        menu = gMainMenu;
    }
    x3_pagedTableAnimateSlots(&menu->rosterTable[0]);
    x3_pagedTableAnimateSlots(&gMainMenu->rosterPickTable[0]);
    x3_pagedTableAnimateSlots(&gMainMenu->rosterTable[1]);
    x3_pagedTableAnimateSlots(&gMainMenu->rosterPickTable[1]);
    menu = gMainMenu;
    controlBits = menu->controlBits;
    if (!(controlBits & MAIN_MENU_CONTROL_NO_EXIT)) {
        if (x3_menuPadStatusGet()->pressed & PAD_TRIANGLE) {
            x3_seVoiceStartDefault(7);
            gMainMenu->startPending = 1;
        }
        menu = gMainMenu;
    }
    if ((menu->controlBits & MAIN_MENU_CONTROL_AUTOPLAY) && menu->autoplayTick < 0x400) {
        switch (++menu->autoplayTick) {
        case 0x3C:
            x3_seVoiceStartDefault(2);
            x3_mainMenuSetPage(MAIN_MENU_PAGE_SKILL_BOARD);
            menu = gMainMenu;
            break;
        case 0x64:
            x3_seVoiceStartDefault(2);
            x3_skillBoardPageSetStep(5);
            menu = gMainMenu;
            break;
        }
        if (menu->pages[MAIN_MENU_PAGE_SKILL_BOARD].step == 8 && menu->autoplayTick >= 0xB5) {
            x3_skillBoardPageSetStep(6);
        }
    }
    x3_keyGuideUpdate();
    x3_stepValueTowardTarget(&gMainMenu->primaryStep);
    x3_stepValueTowardTarget(&gMainMenu->secondaryStep);
    x3_stepValueTowardTarget(&gMainMenu->colorScaleStep);
    /* the global itself: through menu the last test reuses the stored tick instead of reading it again */
    if (gMainMenu->openingTick < 0xFF) {
        u16 openingBefore = gMainMenu->openingTick;

        /* "* 2" loads the byte signed and shifts once */
        gMainMenu->openingTick += x3_gVsyncsPerFrame << 1;
        x3_StepShownMoved(&gMainMenu->openingTick, X3_STEP_SHOWN_USHORT, &openingBefore);
        if (gMainMenu->openingTick == 0x50) {
            x3_xglPadSetRepeat(0, 0xF000, 10, 3);
        } else if (gMainMenu->openingTick >= 0x62) {
            x3_skillBgClearEmpty();
        }
    }
    if (gMainMenu->openingTick >= 0x41) {
        x3_helpLineUpdate();
    }
}

/* Runs the menu as a sub-sequence: one vsync per frame and a freshly initialised memory pool while mainMenuScreenOpen
   runs. Afterwards the pool is shut down and reset, the vsync count is restored, and gMainMenuExitActions bit 1 runs
   partyResourcesUpdate and bit 2 runs sceneReturnRestore. */
s32 x3_mainMenuRun(s32 startOptions) {
    s8 savedVsyncsPerFrame;
    s32 sequenceResult;
    u8 inProgressFlags;

    savedVsyncsPerFrame = x3_gVsyncsPerFrame;
    x3_gVsyncsPerFrame = 1;
    x3_memPoolInit(x3_memWindowAt(X3_WIN_MENU_POOL), X3_MEM_WINDOW_SIZE);
    sequenceResult = x3_mainMenuScreenOpen(startOptions);
    x3_pagedTablePoolShutdown();
    x3_memPoolReset();
    x3_gVsyncsPerFrame = savedVsyncsPerFrame;
    inProgressFlags = x3_gMainMenuExitActions;
    if (inProgressFlags & 1) {
        x3_partyResourcesUpdate();
        inProgressFlags = x3_gMainMenuExitActions;
    }
    if (inProgressFlags & 2) {
        x3_sceneReturnRestore();
    }
    return sequenceResult;
}

/* Opens the field main menu: option 0x10 becomes option 1, and option 1 is dropped when roster 1 is empty. When the
   menu block is allocated it runs mainMenuInit, mainMenuLoop and mainMenuFree and returns the loop's
   result, otherwise 0. */
s32 x3_mainMenuScreenOpen(s32 requested) {
    s32 sequenceResult;
    s32 startOptions;
    s32 isStarted;

    x3_gMainMenuExitActions = 0;
    x3_gMainMenuSaveChosen = 0;
    startOptions = requested;
    if (startOptions & 0x10) {
        startOptions = startOptions | 1;
        startOptions = startOptions & ~0x10;
    }
    if ((startOptions & 1) && x3_battleRosterEntryIdCountGet(1) == 0) {
        startOptions &= ~1;
    }
    isStarted = x3_mainMenuAllocate(startOptions);
    if (isStarted != 0) {
        x3_shardFieldInit(&gMainMenu->backgroundBlock);
        x3_seVoiceStartDefault(0xB);
        x3_mainMenuInit(startOptions);
        sequenceResult = x3_mainMenuLoop(startOptions);
        x3_mainMenuFree();
        isStarted = sequenceResult;
    }
    return isStarted;
}

/* Runs the menu one frame at a time until startPending is set: a status or loop abort sets it to 2, and while it is
   set swap command 0x1E (after an abort) or 5 is sent. Returns 0. */
s32 x3_mainMenuLoop(s32 startOptions) {
    for (;;) {
        /* PORT: a frame without the start of a logic frame draws the menu again (main/step_loop.h). */
        if (!x3_menuStepLoopFrameBegin()) {
            x3_menuStepLoopDrawRun(x3_mainMenuDraw);
            continue;
        }
        x3_mainMenuScreenUpdate();
        if (x3_menuPadSoftReset() != 0 || (GAME_LOOP_BLOCK->loopFlags & LOOP_FLAG_ABORT) != 0) {
            x3_gameAbortRequest();
            x3_gMainMenuSaveChosen = 0;
            gMainMenu->startPending = 2;
        }
        if (gMainMenu->startPending != 0) {
            x3_menuTransitionBegin(gMainMenu->startPending == 2 ? 0x1E : 5);
        }
        x3_pxyEnableFlag8();
        x3_menuDrawListAdd(x3_mainMenuDraw);
        x3_databaseNoop();
        if (gMainMenu->startPending != 0) {
            x3_menuStepLoopLeave();
            x3_menuFrameStep();
            break;
        }
        x3_menuStepLoopFrameEnd();
    }
    x3_menuTransitionEnd();
    return 0;
}
