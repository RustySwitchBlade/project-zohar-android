/* The steps of a place: loading, the frame of play, the battle chain and the shutdown chains, with the debug stage
 * menu. For the port the steps take the work frame of the step stack as a typed argument, the views of the game loop
 * block, the game state block and the map units are replaced by their real types, the battle overlay is called by name
 * after a check that it is loaded, and the vector unit stores became plain C. */
#include "common.h"
#include "x3_original_defect.h"
#include "main/xgl_font.h"
#include "main/soundCommand.h"
#include "main/sound_driver.h"
#include "main/runtime.h"
#include "main/gameLoop.h"
#include "x3_autosave.h"
#include "x3_boot.h"
#include "x3_debug_tools.h"
#include "x3_quick_heal.h"
#include "main/xgl_pad.h"

#include "main/xgl_render.h"
#include "quadword.h"
#include "main/battle_shared.h"
#include "main/partyRoster.h"
#include "main/gameLoopRuntime.h"
#include "main/optionsSceneReturn.h"
#include "main/mcSaveImage.h"
#include "main/mainMenu.h"
#include "main/gameRoutineStack.h"
#include "main/gameScene.h"
#include "main/stageState.h"
#include "main/rg_dispmodel.h"
#include "main/xenoActor.h"
#include "main/xglCdReadQueue.h"
#include "main/poolBlock.h"
#include "main/trap.h"
#include "main/doorSpawner.h"
#include "main/sefLinkedObject.h"
#include "main/undulate.h"
#include "main/m_math.h"
#include "main/vibration.h"
#include "main/messageControl.h"
#include "main/messageRuntime.h"
#include "main/face_point.h"
#include "main/cameraShared.h"

#include "main/partyNatives.h"
#include "main/sb_vm.h"
#include "main/cameraModule.h"
#include "main/game_camera.h"
#include "main/characterResourceTable.h"
#include "main/saveScreen.h"
#include "main/sbNativeOwners.h"
#include "main/sb_natives.h"
#include "main/idModule.h"
#include "main/sc_get.h"
#include "main/soundCue.h"
#include "main/TiDynamicsColl.h"
#include "main/Packet.h"
#include "main/elevator.h"
#include "main/game_movie.h"
#include "main/filter.h"
typedef long long s64;

extern PadRecord x3_PadData[];

#define gGameLoopRuntime (*GAME_LOOP_BLOCK)
#define gPadData (x3_PadData[0])

RgDispModel *x3_RgDispModelFindByActor(XenoActor *actor);

void x3_sefResetWorldAndPackages(void);
void x3_njPlaneSetHook(s32 installHook);
void x3_gameClearRuntimeFlag(void);

/* Clears the loop flags 0x110 and shuts down the per-scene subsystems (battle win state, movie, sound, rumble, actor
 * pool, render frame). */
void x3_gameResetRuntimeState(GameRoutineFrame *frame) {
    (void)frame;
    x3_gMainMenuSaveChosen = 0;
    gGameLoopRuntime.loopFlags &= ~0x110;
    x3_sefResetWorldAndPackages();
    x3_slotReleaseFixedSlots();
    x3_njPlaneSetHook(0);
    x3_gameClearRuntimeFlag();
    x3_cameraActorFalloffReset();
    x3_messageSystemShutdown();
    x3_soundCueSnapshotSave();
    x3_musicQueueReset();
    x3_soundCueResetAtSystemReset();
    x3_mapUnitTableClear();
    x3_XenoActorPoolInitDefault();
    x3_Vibration_Stop();
    x3_xglPacketSetSendMode(0);
    x3_xglRenderClearFrame();
    x3_gameRoutineStackPop(0);
}

void x3_gameOverScreen(void);

/* Shuts the task queue down: clears the state twice, then runs gameOverScreen. */
void x3_gameStopTasks(GameRoutineFrame *frame) {
    (void)frame;
    x3_gameRoutineStackPop(0);
    x3_gameRoutineStackPop(0);
    x3_gameOverScreen();
}

/* Button masks of the pad halfwords (PadRecord.held/pressed/repeated, SDK bit layout). */
enum PadButton {
    PAD_BUTTON_SELECT = 0x100,
    PAD_BUTTON_START = 0x800,
    PAD_BUTTON_UP = 0x1000,
    PAD_BUTTON_RIGHT = 0x2000,
    PAD_BUTTON_DOWN = 0x4000,
    PAD_BUTTON_LEFT = 0x8000,
    PAD_BUTTON_L1 = 0x4,
    PAD_BUTTON_R1 = 0x8,
    PAD_BUTTON_TRIANGLE = 0x10,
    PAD_BUTTON_CIRCLE = 0x20
};

/* Rows of the debug stage menu (debugStageMenuStep). */
enum DebugMenuRow {
    DEBUG_MENU_ROW_MODE,
    DEBUG_MENU_ROW_NUMBER,
    DEBUG_MENU_ROW_ENTRY,
    DEBUG_MENU_ROW_RESTORE,
    DEBUG_MENU_ROW_LAST = DEBUG_MENU_ROW_RESTORE
};

#define DEBUG_MENU_MODE_LAST 2
#define DEBUG_MENU_NUMBER_MAX 9999
#define DEBUG_MENU_ENTRY_LAST 14

/* The map selection handed from the debug menu to gameStartSelectedMap in the work frame: the pushed step starts with
 * a copy of the frame. */
typedef struct DebugSelection {
    s16 mapId;
    s16 rosterId;
} DebugSelection;

_Static_assert(sizeof(DebugSelection) <= sizeof(GameRoutineFrame), "the selection fits the work frame");

/* Sets the pad repeat for every port, clears the frame and runs the debug stage menu (debugStageMenuStep) as the next
 * step. */
void x3_gameEnterPadRepeatState(GameRoutineFrame *frame) {
    (void)frame;
    x3_xglPadSetRepeat(-1, 0xF00C, 5, 1);
    x3_xglRenderClearFrame();
    x3_gameRoutineReplace(x3_debugStageMenuStep, 1);
}

/* One row of the debug stage menu table gDebugMenuEntries. */
typedef struct DebugMenuEntry {
    s16 id;
    s16 unk_02;
    char *name;
} DebugMenuEntry;


extern s32 x3_gDebugMenuRow;
extern s32 x3_gDebugMenuMode;
extern s32 x3_gDebugMenuNumber;
extern s32 x3_gDebugMenuEntryIndex;

extern char *x3_gDebugMenuModeNames[];


/* Debug stage menu: four rows (mode, map number, table entry, restore). Circle on the number row hands the map to
 * gameStartSelectedMap. */
void x3_debugStageMenuStep(GameRoutineFrame *frame) {
    extern const DebugMenuEntry x3_gDebugMenuEntries[];
    DebugSelection *selection = (DebugSelection *)frame;
    char title[64];
    s32 held = gPadData.held | gPadData.directionHeld;
    s32 pressed = gPadData.pressed | gPadData.directionPressed;
    s32 repeated = gPadData.repeated | gPadData.directionRepeated;
    if ((held & PAD_BUTTON_SELECT) && (pressed & PAD_BUTTON_START)) {
        x3_gameRoutineReplace(x3_gameResetRuntimeState, 0);
        return;
    }
    if (pressed & PAD_BUTTON_UP) {
        x3_gDebugMenuRow = x3_gDebugMenuRow > 0 ? x3_gDebugMenuRow - 1 : DEBUG_MENU_ROW_LAST;
    }
    if (pressed & PAD_BUTTON_DOWN) {
        x3_gDebugMenuRow = x3_gDebugMenuRow < DEBUG_MENU_ROW_LAST ? x3_gDebugMenuRow + 1 : 0;
    }
    switch (x3_gDebugMenuRow) {
    case DEBUG_MENU_ROW_MODE:
        if (repeated & PAD_BUTTON_LEFT) {
            x3_gDebugMenuMode = x3_gDebugMenuMode > 0 ? x3_gDebugMenuMode - 1 : DEBUG_MENU_MODE_LAST;
        }
        if (repeated & PAD_BUTTON_RIGHT) {
            x3_gDebugMenuMode = x3_gDebugMenuMode < DEBUG_MENU_MODE_LAST ? x3_gDebugMenuMode + 1 : 0;
        }
        /* The map mode of the game loop block holds the mode. */
        gGameLoopRuntime.unk_1C4 = x3_gDebugMenuMode;
        break;
    case DEBUG_MENU_ROW_NUMBER:
        if (repeated & PAD_BUTTON_LEFT) {
            x3_gDebugMenuNumber = x3_gDebugMenuNumber > 0 ? x3_gDebugMenuNumber - 1 : DEBUG_MENU_NUMBER_MAX;
        }
        if (repeated & PAD_BUTTON_RIGHT) {
            x3_gDebugMenuNumber = x3_gDebugMenuNumber < DEBUG_MENU_NUMBER_MAX ? x3_gDebugMenuNumber + 1 : 0;
        }
        if (repeated & PAD_BUTTON_L1) {
            x3_gDebugMenuNumber = x3_gDebugMenuNumber >= 100 ? x3_gDebugMenuNumber - 100 : x3_gDebugMenuNumber + 9900;
        }
        if (repeated & PAD_BUTTON_R1) {
            x3_gDebugMenuNumber = x3_gDebugMenuNumber < 9899 ? x3_gDebugMenuNumber + 100 : x3_gDebugMenuNumber - 9900;
        }
        if (pressed & PAD_BUTTON_CIRCLE) {
            if (x3_gDebugMenuNumber) {
                selection->mapId = x3_gDebugMenuNumber;
                selection->rosterId = x3_gDebugMenuEntries[x3_gDebugMenuEntryIndex].id;
                x3_gameRoutineReplace(x3_gameEnterPadRepeatState, 0);
                x3_gameRoutineStackPush(x3_gameStartSelectedMap, 0);
            }
        }
        break;
    case DEBUG_MENU_ROW_ENTRY:
        if (repeated & PAD_BUTTON_LEFT) {
            x3_gDebugMenuEntryIndex = x3_gDebugMenuEntryIndex > 0 ? x3_gDebugMenuEntryIndex - 1 : DEBUG_MENU_ENTRY_LAST;
        }
        if (repeated & PAD_BUTTON_RIGHT) {
            x3_gDebugMenuEntryIndex = x3_gDebugMenuEntryIndex < DEBUG_MENU_ENTRY_LAST ? x3_gDebugMenuEntryIndex + 1 : 0;
        }
        break;
    case DEBUG_MENU_ROW_RESTORE:
        if (pressed & PAD_BUTTON_CIRCLE) {
            if (x3_saveScreenRun(1)) {
                x3_stateRestore(&x3_gSaveImage.savedState);
                x3_gDebugMenuNumber = x3_gSaveImage.savedState.saveTag;
            }
        }
        break;
    }
    sprintf(title, "\022\010\010Compiled on %s %s", "Jul 12 2006", "13:22:53");
    x3_xglFontDebugPrintf(16, 16, title);
    x3_xglFontDebugPrintf(16, 32, "Map :%s", x3_gDebugMenuModeNames[x3_gDebugMenuMode]);
    x3_xglFontDebugPrintf(16, 42, "No. :%4d", x3_gDebugMenuNumber);
    x3_xglFontDebugPrintf(16, 52, "MDL :%s", x3_gDebugMenuEntries[x3_gDebugMenuEntryIndex].name);
    x3_xglFontDebugPrintf(16, 62, "MCLOAD");
    x3_xglFontDebugPrintf(8, x3_gDebugMenuRow * 10 + 32, ">");
}

/* Applies a map selection: stores its map id, resets the party for the chosen roster id (1..10 and 13..16 are the
 * others) and continues in gameLoadMapStep. */
void x3_gameStartSelectedMap(GameRoutineFrame *frame) {
    const DebugSelection *selection = (const DebugSelection *)frame;
    s32 memberIndex;
    s32 rosterId;

    gGameLoopRuntime.placeNumber = (u16)selection->mapId;
    gGameLoopRuntime.entryMarker = 0xFFFF;
    rosterId = selection->rosterId;
    if (rosterId >= 0) {
        gGameLoopRuntime.cursorEntryId = rosterId;
        memberIndex = 0;
        x3_battleRosterPairReset();
        x3_battleRosterEntryIdAdd(rosterId);
        do {
            if (memberIndex + 1 != rosterId) {
                x3_battleRosterEntryIdAdd(memberIndex + 1);
            }
            memberIndex++;
        } while (memberIndex < 10);
        memberIndex = 0;
        do {
            if (memberIndex + 13 != rosterId) {
                x3_battleRosterEntryIdAdd(memberIndex + 13);
            }
            memberIndex++;
        } while (memberIndex < 4);
        if (rosterId < 13) {
            x3_battleCurrentRosterIndexSet(0);
            x3_battleRosterCursorSet(0, 0);
        } else {
            x3_battleCurrentRosterIndexSet(1);
            x3_battleRosterCursorSet(0, 1);
        }
    }
    x3_xglPadSetDefaults();
    x3_gameRoutineReplace(x3_gameLoadMapStep, 0);
}

void x3_databaseFlagsClear(void);

/* Starts map 7000 with the default roster, clears the script tables and continues in gameLoadMapStep. */
void x3_gameStartDefaultMap(GameRoutineFrame *frame) {
    (void)frame;
    gGameLoopRuntime.unk_1C4 = 0;
    gGameLoopRuntime.placeNumber = 7000;
    gGameLoopRuntime.entryMarker = 0xFFFF;
    {
        /* PORT: the game argument scene= replaces the first place and its entry key. */
        int place, entry;

        if (x3_boot_apply_start_scene(&place, &entry)) {
            gGameLoopRuntime.placeNumber = place;
            gGameLoopRuntime.entryMarker = entry < 0 ? 0xFFFF : entry;
        }
    }
    x3_battleRosterPairReset();
    x3_battleCurrentRosterIndexSet(0);
    x3_battleRosterEntryIdAdd(1);
    x3_battleRosterEntryIdAdd(8);
    x3_battleRosterEntryIdAdd(7);
    x3_battleRosterCursorSet(0, 0);
    x3_databaseFlagsClear();
    x3_gameRoutineReplace(x3_gameLoadMapStep, 0);
}

/* Starts the saved placement: copies the saved state's place and position into the game loop block and restores its
 * state. A save made in place 7600 starts again in place 1440. */
void x3_gameStartSavedPlacement(GameRoutineFrame *frame) {
    StateSaveImage *placement = &x3_gSaveImage.savedState;

    (void)frame;
    gGameLoopRuntime.placeNumber = (u16)placement->saveTag;
    gGameLoopRuntime.entryMarker = 0xFFFF;
    gGameLoopRuntime.unk_1C4 = 0;
    gGameLoopRuntime.entryPosition[0] = placement->positionX;
    gGameLoopRuntime.entryPosition[1] = placement->positionY;
    gGameLoopRuntime.entryPosition[2] = placement->positionZ;
    gGameLoopRuntime.entryPosition[3] = placement->positionW;
    gGameLoopRuntime.loopFlags |= LOOP_FLAG_ENTRY_POSITION;
    x3_stateRestore(placement);
    x3_xglMcImageUnpack();
    if (x3_bitmapTestBit(0xc7)) {
        gGameLoopRuntime.loopFlags |= 0x8000000;
    }
    if ((s16)gGameLoopRuntime.placeNumber == 0x1db0) {
        gGameLoopRuntime.placeNumber = 0x5a0;
        gGameLoopRuntime.entryPosition[0] = 8.2f;
        gGameLoopRuntime.entryPosition[1] = 1.2f;
        gGameLoopRuntime.entryPosition[2] = 4.31f;
        gGameLoopRuntime.entryPosition[3] = 0;
        x3_storyProgressSet(0x16e);
    }
    x3_gameRoutineReplace(x3_gameLoadMapStep, 0);
}

extern u16 x3_gReplayRequest[];

/* Starts the map requested through gReplayRequest (map id and two flag bits), restores the saved state and continues in
 * gameLoadMapStep. */
void x3_gameStartRequestedMap(GameRoutineFrame *frame) {
    u16 *mapRequest = x3_gReplayRequest;
    s32 requestBits;

    (void)frame;
    gGameLoopRuntime.entryMarker = 0xFFFF;
    gGameLoopRuntime.placeNumber = mapRequest[1];
    gGameLoopRuntime.unk_1C4 = 0;
    x3_stateRestore(&x3_gSaveImage.savedState);
    x3_xglMcImageUnpack();
    x3_battleRosterPairReset();
    x3_battleCurrentRosterIndexSet(0);
    x3_battleRosterEntryIdAdd(1);
    x3_battleRosterCursorSet(0, 0);
    requestBits = mapRequest[0];

    if (requestBits & 1) {
        gGameLoopRuntime.loopFlags |= LOOP_FLAG_RANDOM_ROLL;
    }
    if (requestBits & 2) {
        gGameLoopRuntime.loopFlags |= 0x02000000;
    }
    x3_gameRoutineReplace(x3_gameLoadMapStep, 0);
}

const char x3_gDebugValueFormat[24] = "NO MAP [%4d]";

/* Prints the place number left in the work frame at the debug position; start or circle returns to the loop. */
void x3_debugPrintValue(GameRoutineFrame *frame) {
    s16 printedValue;

    memcpy(&printedValue, frame->bytes, sizeof(printedValue));
    x3_xglFontDebugPrintf(8, 0x20, x3_gDebugValueFormat, printedValue);
    if (gPadData.pressed & (PAD_BUTTON_START | PAD_BUTTON_CIRCLE)) {
        x3_gameRoutineStackPop(0);
    }
}


/* Prepares the next scene load: sets the wait counters to 15, stops rumble, loads the requested map and falls back to
 * the value printer, with the place number in the work frame, when the load fails. */
void x3_gameLoadMapStep(GameRoutineFrame *frame) {
    x3_gameRoutineReplace(x3_gameWaitSceneLoad, 0);
    x3_xglClockSampleDayTime();
    x3_intermissionScreenRun();
    gGameLoopRuntime.frameCountdown = 15;
    gGameLoopRuntime.waitFrames = 15;
    gGameLoopRuntime.scaleObject = 0;
    x3_Vibration_Stop();
    x3_mapUnitTableClear();
    if (x3_gameIdFileLoad((s16)gGameLoopRuntime.placeNumber, 0) == 0) {
        s16 mapId = (s16)gGameLoopRuntime.placeNumber;

        memcpy(frame->bytes, &mapId, sizeof(mapId));
        x3_gameRoutineReplace(x3_debugPrintValue, 0);
    }
    gGameLoopRuntime.displayFlags = 0;
}


/* PORT: the debug overlay's field gate and map swap (port/x3_debug_actions.c). Weak: a program without the debug
 * files has neither. */
__attribute__((weak)) int x3_debug_gate(void);
__attribute__((weak)) int x3_debug_map_swap(int key);

/* Waits for the load, sets loop flag 0x20000000 from the scene transition and commits the state block. Before the
 * commit, the committed list is the place being left and the pending list the place being entered. */
void x3_gameWaitSceneLoad(GameRoutineFrame *frame) {
    GameStateBlock *sceneStateBlock;
    SceneResourceList *sceneRecord;
    SceneResourceList *runtimeSceneRecord;
    u32 sceneKind;

    (void)frame;
    sceneStateBlock = x3_stateBlockGet();
    runtimeSceneRecord = &sceneStateBlock->pendingRecord;
    sceneRecord = &sceneStateBlock->committedRecord;
    if (x3_xglCdReadQueuedCount(2) != 0) {
        return;
    }
    sceneKind = sceneRecord->sceneKind;
    gGameLoopRuntime.loopFlags &= ~LOOP_FLAG_MUSIC_FADE;
    switch (sceneKind) {
    case 0:
    case 1:
    case 3:
        switch (runtimeSceneRecord->sceneKind) {
        case 4:
        case 5:
        case 6:
            gGameLoopRuntime.loopFlags |= LOOP_FLAG_MUSIC_FADE;
            x3_musicQueueFadeStop(8);
            break;
        }
        break;
    case 4:
    case 5:
        x3_musicQueueClear();
        gGameLoopRuntime.musicKey = 0;
        break;
    }
    if (runtimeSceneRecord->sceneKind == 2) {
        gGameLoopRuntime.musicKey = 0;
    }
    x3_stateBlockCommit();
    /* PORT: the map that the debug overlay's x3.map asked for, in place of the one the place's list names. */
    if (x3_debug_map_swap) {
        sceneRecord->mapKey = x3_debug_map_swap(sceneRecord->mapKey);
    }
    x3_gameRoutineReplace(x3_gameSetupSceneMemory, 1);
}


/* Sets up the memory banks for the scene kind in the state block, then starts its scene handle (sceneSlotLoadRequest).
 */
void x3_gameSetupSceneMemory(GameRoutineFrame *frame) {
    SceneResourceList *scene;

    (void)frame;
    scene = &x3_stateBlockGet()->committedRecord;
    gGameLoopRuntime.loopFlags = (gGameLoopRuntime.loopFlags & 0x3FF00000) | 3;
    x3_poolReleaseNonMatching(1, 0xCF000000, 0xFF000000);
    x3_memoryBanksReset(240);
    x3_memoryBanksReserve(1);
    switch (scene->sceneKind) {
    default:
    case 0:
        gGameLoopRuntime.loopFlags &= ~1;
        x3_memoryBanksReset(12);
        x3_memoryBanksReserve(2);
        break;
    case 1:
        gGameLoopRuntime.loopFlags = (gGameLoopRuntime.loopFlags & ~1) | 0x20;
        x3_memoryBanksReserve(14);
        break;
    case 2:
        x3_memoryBanksReset(8);
        x3_memoryBanksReserve(6);
        x3_musicQueueClear();
        break;
    case 3:
        x3_memoryBanksReset(12);
        x3_memoryBanksReserve(2);
        break;
    case 4:
        x3_memoryBanksReset(12);
        x3_memoryBanksReserve(2);
        x3_sceneSlotIdsClear(1);
        x3_soundCueSnapshotSave();
        break;
    case 5:
        x3_memoryBanksReset(8);
        x3_memoryBanksReserve(6);
        x3_sceneSlotIdsClear(1);
        x3_soundCueSnapshotSave();
        break;
    case 6:
        x3_memoryBanksReset(12);
        x3_memoryBanksReserve(2);
        x3_sceneSlotIdsClear(1);
        x3_soundCueSnapshotSave();
        break;
    }
    if (scene->mapKey != 0) {
        gGameLoopRuntime.loopFlags &= ~2;
        x3_stateBlockSetHead(gGameLoopRuntime.unk_1C4);
        x3_sceneSlotLoadRequest(scene->mapKey, 0, 0);
    }
    x3_sbPlaceScriptLoad((s16)gGameLoopRuntime.placeNumber, 0);
    x3_gameRoutineReplace(x3_gameInitSceneSubsystems, 1);
}

void x3_sefResetWorldAndFiles(void);
void x3_slotMemoryLayoutInit(s32 layoutSlotCount);
void x3_sefSetSceneMode(s32 sceneMode);

/* Initializes the scene subsystems (camera, culling map, actor pool, map flags) and clears the runtime handles. */
void x3_gameInitSceneSubsystems(GameRoutineFrame *frame) {
    SceneResourceList *sceneRecord;
    GameStateBlock *sceneStateBlock;

    (void)frame;
    sceneStateBlock = x3_stateBlockGet();
    sceneRecord = &sceneStateBlock->committedRecord;
    x3_studioCameraInit();
    x3_studioMainCameraSetup();
    x3_xglCullingMapClear();
    x3_Vibration_Stop();
    x3_XenoActorPoolInitDefault();
    x3_tiGlobalCollClearHandle();
    x3_sefResetWorldAndFiles();
    x3_sefSetSceneMode(1);
    x3_elevatorTableReset();
    x3_slotMemoryLayoutInit(20);
    x3_battleRosterCacheRefresh();
    x3_gameLoopRebuildQueue();
    gGameLoopRuntime.nextPlaceNumber = 0;
    gGameLoopRuntime.nextEntryMarker = -1;
    gGameLoopRuntime.effectHandle = 0;
    gGameLoopRuntime.activeHandle = 0;
    gGameLoopRuntime.pendingHandle = 0;
    gGameLoopRuntime.scale16C = x3_characterInfoHasFlag800(gGameLoopRuntime.cursorEntryId) ? 5.0f : 1.0f;
    gGameLoopRuntime.trapCount = 0;
    memset(gGameLoopRuntime.scriptParamSlots, 0, sizeof(gGameLoopRuntime.scriptParamSlots));
    x3_residentFileRequest();
    x3_menuAtlasLoadForStoryProgress(0);
    if (sceneRecord->sceneKind != 4) {
        x3_partyResourcesRequest();
    }
    x3_gameRoutineReplace(x3_sceneRecordUpdate, 0);
}

int x3_GameSynopsisCrossfadeWait(void);
s32 x3_sceneListSubmitKeys(SceneResourceList *table);
s32 x3_gameLoopLoadStreams(void);
s32 x3_streamInstallPoll(s32 resetRequested);

/* Per-frame scene update: resets the state block, runs the streams and picks the next step by the loop flags. */
void x3_sceneRecordUpdate(GameRoutineFrame *frame) {
    SceneResourceList *sceneRecord;
    GameStateBlock *sceneBlock;

    (void)frame;
    sceneRecord = &x3_stateBlockGet()->committedRecord;
    if (x3_slotLoadedId(0) == 0) {
        return;
    }
    x3_stateBlockReset();
    if (!(gGameLoopRuntime.loopFlags & 2)) {
        x3_slotZeroLoadDecode();
        x3_stageSetup();
    }
    x3_gameLoopLoadStreams();
    if (sceneRecord->sceneKind != 4) {
        sceneBlock = x3_stateBlockGet();
        x3_sceneListSubmitKeys(&sceneBlock->committedRecord);
    }
    x3_xglCdWaitQueueDrain(0, 1, 0);
    x3_soundCueReset();
    x3_streamInstallPoll(1);
    x3_gameLoopLoadFirstStream(0);
    x3_GameSynopsisCrossfadeWait();
    if (gGameLoopRuntime.loopFlags & LOOP_FLAG_ABORT) {
        x3_gameRoutineReplace(x3_gameAbortSceneShutdown, 0);
        return;
    }
    x3_xglClockShiftStartTime();
    if (!(gGameLoopRuntime.loopFlags & LOOP_FLAG_KEEP_PICTURE)) {
        x3_xglRenderClearFrame();
    }
    x3_xglRenderLockClear();
    x3_gameRoutineReplace(x3_gameSetupSceneNatives, 0);
}

void x3_xevSetMode(s32 driveStatus);
/* The event name of the place (the first record of its list); the original passed its address as a word. */
void x3_eventViewerResetStart(const char *eventName);
void x3_eventViewerCdPoll(void);
void x3_enepcRegisterNatives(void);
void x3_scriptRegisterNatives(void);
void x3_batNativesRegister(void);
void x3_sbRegisterNativeOwner(void);
RgDispModel *x3_playerSlotCreate(void);
void x3_mapUnitSetPosition(RgDispModel *slot, AlignedVector4 *newPosition);
void x3_mapUnitSetRotation(RgDispModel *slot, AlignedVector4 *newRotation);
void x3_cameraSetCurrent(XenoActor *actor);
/* The player's actor (the original passed its address as a word). */
void x3_fieldAiSetPlayerActor(XenoActor *actor);

/* Sets a vector to (0, 0, 0, 1), the vector unit's constant register that the original stored. */
static inline void gameSceneVectorClear(AlignedVector4 *vector) {
    vector->x = 0.0f;
    vector->y = 0.0f;
    vector->z = 0.0f;
    vector->w = 1.0f;
}

/* Registers the natives and the camera of the new scene and picks the next step by the scene state (6 starts
 * gameStartSbImageClearColor). The player unit is created and put at the stored position or at its entry marker,
 * whose angle is in 4096 steps per turn. */
void x3_gameSetupSceneNatives(GameRoutineFrame *frame) {
    GameStateBlock *sceneStateBlock;
    SceneResourceList *sceneRecord;
    RgDispModel *sceneSlot;
    AlignedVector4 placement;
    f32 zoom;

    (void)frame;
    sceneStateBlock = x3_stateBlockGet();
    sceneRecord = &sceneStateBlock->committedRecord;
    if (gGameLoopRuntime.loopFlags & LOOP_FLAG_MUSIC_FADE) {
        if (x3_musicQueueCountGet() != 0) {
            return;
        }
        if (x3_soundSlotSetVolume(0, 0, -1) != 0) {
            return;
        }
    }
    if (sceneRecord->sceneKind == 4) {
        x3_xevSetMode(1);
        x3_eventViewerResetStart((const char *)sceneRecord->effectRecords[0].assetName);
        x3_eventViewerCdPoll();
    }
    x3_sbNativeOwnersInit();
    x3_cameraInitModule();
    x3_cameraInit();
    x3_messageSystemInit();
    x3_sbRegisterIdNatives();
    x3_enepcRegisterNatives();
    x3_addDefaultNativeOwner();
    x3_scriptRegisterNatives();
    x3_sbNativeOwnersRegister();
    if (x3_gameLoopOverlayIsCurrent(2, "batNativesRegister")) {
        x3_batNativesRegister();
        x3_sbRegisterNativeOwner();
    }
    sceneSlot = x3_playerSlotCreate();
    if (sceneSlot != 0) {
        gGameLoopRuntime.scaleObject = sceneSlot;
        if (gGameLoopRuntime.loopFlags & LOOP_FLAG_ENTRY_POSITION) {
            gameSceneVectorClear(&placement);
            placement.x = gGameLoopRuntime.entryPosition[0];
            placement.y = gGameLoopRuntime.entryPosition[1];
            placement.z = gGameLoopRuntime.entryPosition[2];
            x3_mapUnitSetPosition(sceneSlot, &placement);
            gameSceneVectorClear(&placement);
            placement.y = gGameLoopRuntime.entryPosition[3];
            x3_mapUnitSetRotation(sceneSlot, &placement);
        } else {
            DoublewordVector4 markerPosition;

            gameSceneVectorClear(&placement);
            zoom = x3_markerPositionGet(&markerPosition, (s16)gGameLoopRuntime.entryMarker) * 0.0015339807f;
            /* The original let markerPositionGet write into the cleared vector itself. */
            placement = markerPosition.vector;
            x3_mapUnitSetPosition(sceneSlot, &placement);
            gameSceneVectorClear(&placement);
            placement.y = zoom;
            x3_mapUnitSetRotation(sceneSlot, &placement);
        }
        x3_cameraSetCurrent(sceneSlot->actor);
        x3_fieldAiSetPlayerActor(sceneSlot->actor);
        gGameLoopRuntime.shadowPlaneTop = 2.0f;
        gGameLoopRuntime.shadowPlaneBottom = -2.0f;
        if (sceneSlot->modelFlags & 0x100) {
            gGameLoopRuntime.shadowPlaneTop = 10.0f;
            gGameLoopRuntime.shadowPlaneBottom = -10.0f;
        }
    }
    if (sceneRecord->sceneKind == 6) {
        x3_gameRoutineReplace(x3_gameStartSbImageClearColor, 0);
    } else {
        x3_gameRoutineReplace(x3_gameStartSbImage, 0);
    }
}

struct SbImageHeader;
s32 x3_sbLoadedFileGet(s32 ownerIndex);
unsigned char *x3_sbNativeBufferGet(s32 nativeBufferId);
int x3_sbImageLinkImports(struct SbImageHeader *image, struct SbImageHeader *library);
void x3_sbStartImage(struct SbImageHeader *image);

/* Starts the script image of the current native owner, then clears the color bytes in gameSendSceneColor. The
 * original passed one argument to sbImageLinkImports, which leaves the library in the second argument register as
 * the caller left it: the port passes none (B54: sbImageLinkImports called with one argument). */
void x3_gameStartSbImage(GameRoutineFrame *frame) {
    struct SbImageHeader *image;

    (void)frame;
    if ((gGameLoopRuntime.loopFlags & LOOP_FLAG_KEEP_PICTURE) || (x3_slotTransitionFramesLeft() == 0)) {
        x3_slotReleaseFixedSlots();
        if (x3_sbLoadedFileGet(0) != 0) {
            image = (struct SbImageHeader *)x3_sbNativeBufferGet(0);
            gGameLoopRuntime.loopFlags |= 0x10;
            x3_sbImageLinkImports(image, 0);
            x3_sbStartImage(image);
        }
        x3_gameRoutineReplace(x3_gameSendSceneColor, 0);
    }
}

extern s32 x3_gScratchpadColorCommand[];

/* Sends the stored color to the renderer as a fade command, clears it with the environment color and enters
 * gameStartPlaceMusic (which starts the music of the place). The command block is a table of the original's data,
 * not the scratchpad. */
void x3_gameSendSceneColor(GameRoutineFrame *frame) {
    s32 *commandBlock;

    (void)frame;
    if (!(gGameLoopRuntime.loopFlags & LOOP_FLAG_KEEP_PICTURE)) {
        commandBlock = x3_gScratchpadColorCommand;
        commandBlock[1] = gGameLoopRuntime.colorRed;
        commandBlock[2] = gGameLoopRuntime.colorGreen;
        commandBlock[3] = gGameLoopRuntime.colorBlue;
        x3_filterPrevFadeAwayStart(commandBlock);
    }
    gGameLoopRuntime.colorBlue = 0;
    gGameLoopRuntime.colorGreen = 0;
    gGameLoopRuntime.colorRed = 0;
    x3_gEnvFlags.color.red = x3_gEnvFlags.color.green = x3_gEnvFlags.color.blue = 0;
    gGameLoopRuntime.loopFlags = (gGameLoopRuntime.loopFlags & 0xFF3FFFFF) | 0x100;
    x3_gameRoutineReplace(x3_gameStartPlaceMusic, 0);
}

s32 x3_sbBattleScriptLoad(s32 fileKey, s32 channel);

/* Re-applies the music of the place and the handles; the place pair 0xDAC (current) / 0xDB6 (previous) clears the pad
 * directions and buttons. */
void x3_gameStartPlaceMusic(GameRoutineFrame *frame) {
    (void)frame;
    x3_poolBlockWalkReport();
    if (gGameLoopRuntime.loopFlags & LOOP_FLAG_MUSIC_FADE) {
        x3_musicQueuePlay(gGameLoopRuntime.musicKey, -1, 8, 0x20);
    } else {
        x3_musicQueuePlay(gGameLoopRuntime.musicKey, -1, 0, 0x20);
    }
    if (gGameLoopRuntime.pendingHandle != 0) {
        x3_sbBattleScriptLoad(gGameLoopRuntime.pendingHandle, 1);
    }
    if (gGameLoopRuntime.activeHandle != 0) {
        x3_sceneSlotLoadRequest(gGameLoopRuntime.activeHandle, 1, 1);
    }
    if (gGameLoopRuntime.placeNumber == 0xDAC && gGameLoopRuntime.previousPlaceNumber == 0xDB6) {
        gPadData.leftY = 0;
        gPadData.leftX = 0;
        gPadData.position[3] = 0;
        gPadData.position[2] = 0;
        gPadData.held = 0;
    }
    x3_gameRoutineReplace(x3_gameMainPlayStep, 0);
}

/* Variant of gameStartSbImage plus the color clear, entered from gameSetupSceneNatives when the scene state is 6. */
void x3_gameStartSbImageClearColor(GameRoutineFrame *frame) {
    struct SbImageHeader *image;

    (void)frame;
    if (x3_xglCdReadQueuedCount(0) == 0 && x3_slotTransitionFramesLeft() == 0) {
        x3_slotReleaseFixedSlots();
        gGameLoopRuntime.colorBlue = 0;
        gGameLoopRuntime.colorGreen = 0;
        gGameLoopRuntime.colorRed = 0;
        x3_gEnvFlags.color.blue = 0;
        x3_gEnvFlags.color.green = 0;
        x3_gEnvFlags.color.red = 0;
        gGameLoopRuntime.loopFlags = (gGameLoopRuntime.loopFlags & 0xFF3FFFFF) | 0x100;
        x3_poolBlockWalkReport();
        x3_gameRoutineReplace(x3_gameMainPlayStep, 0);
        if (x3_sbLoadedFileGet(0) != 0) {
            image = (struct SbImageHeader *)x3_sbNativeBufferGet(0);
            x3_sbImageLinkImports(image, 0);
            x3_sbStartImage(image);
            gGameLoopRuntime.loopFlags |= 0x10;
        }
    }
}

extern const s32 x3_gMainPlayTriangleParams[];
void x3_njPlaneSetRange(s32 requestedRange, s32 rangeExtent);
void x3_cameraCaptureOrRestoreSlots(s32 captureCamera);
/* The send block of the fade (the original passed its address as a word). */

/* Kept: the inline helper decides how the flag test is scheduled. */
static inline s32 gameLoopPlaneFlagSet() {
    return gGameLoopRuntime.loopFlags & 0x20;
}

/* Parameters (0x14, 1) of the filterCrossFadeStart call on the leader change of gameMainPlayStep. */
const s32 x3_gMainPlayTriangleParams[2] = {0x14, 0x01};

/* The flag of the player unit that asks for the next leader of the party. */
#define GAME_SCENE_UNIT_LEADER_CHANGE (1u << 28)

/* Main play step of the scene loop: updates the plane hook, opens the main menu on triangle, changes the leader and
 * handles the pending requests that switch to other steps. */
void x3_gameMainPlayStep(GameRoutineFrame *frame) {
    RgDispModel *actorSlot = x3_RgDispModelFindByKey(0);
    u16 pressedButtons = gPadData.pressed;
    s32 planeHookActive;

    (void)frame;
    if (x3_padStartAndSoftResetHeld()) {
        x3_gameAbortRequest();
    }
    x3_MMathRandomNext();
    planeHookActive = gameLoopPlaneFlagSet() != 0;
    if (actorSlot && !(actorSlot->modelFlags & 0x400000)) {
        planeHookActive = 0;
    }
    if (planeHookActive) {
        x3_njPlaneSetRange(x3_itemCountGet(0, 0x38), gGameLoopRuntime.trapCount == 0);
    }
    x3_njPlaneSetHook(planeHookActive);
    x3_warningEffectUpdate();
    if (gGameLoopRuntime.loopFlags & LOOP_FLAG_ABORT) {
        x3_gMainMenuSaveChosen = 0;
        x3_gameRoutineReplace(x3_gameAbortSceneShutdown, 0);
        return;
    }
    if (gGameLoopRuntime.loopFlags & 0x10000) {
        x3_gMainMenuSaveChosen = 0;
        gGameLoopRuntime.loopFlags |= LOOP_FLAG_BUSY;
        x3_gameRoutineStackPush(x3_gameRequestScriptedBattle, 0);
        return;
    }
    /* PORT: the field gate of the debug overlay (x3_debug_actions.h): the debug option's pad chords and the tester's
     * requests. A request that changes the field's course (a travel, a battle, a screen) ends the step here. */
    if (x3_debug_gate && x3_debug_gate()) {
        x3_gMainMenuSaveChosen = 0;
        return;
    }
    /* PORT: fallback if x3_gMainMenuSaveChosen was set outside the Triangle main-menu path below (e.g. a script or
     * debug command): wait for any active transition to finish so the save screen captures a clean field frame. */
    if (x3_gMainMenuSaveChosen) {
        if ((gGameLoopRuntime.loopFlags & (1 | 0x4800 | LOOP_FLAG_SCENE_RETURN)) || !actorSlot ||
            !(actorSlot->modelFlags & 0x400000) || actorSlot->block.player.mode) {
            x3_gMainMenuSaveChosen = 0;
        } else if (x3_slotTransitionFramesLeft() == 0) {
            x3_gMainMenuSaveChosen = 0;
            x3_cameraCaptureOrRestoreSlots(1);
            x3_soundDriverSetOutputMode(1);
            x3_soundSlotSetLevelIfStill(1, 1);
            x3_saveScreenRun(0);
            x3_cameraCaptureOrRestoreSlots(0);
            x3_soundDriverSetOutputMode(0);
            x3_soundSlotSetLevelIfStill(1, 0);
            gGameLoopRuntime.waitFrames = 5;
            actorSlot->previousStateBits &= 0xfff2ffff;
            return;
        } else {
            return;
        }
    }
    if (gGameLoopRuntime.loopFlags & 1) {
        return;
    }
    if (!actorSlot) {
        return;
    }
    if (!(gGameLoopRuntime.loopFlags & 0x4800) && (actorSlot->modelFlags & 0x400000) &&
        !actorSlot->block.player.mode) {
        if (pressedButtons & PAD_BUTTON_TRIANGLE) {
            int saveChosen;

            if (x3_save_anywhere_field_ready()) {
                x3_savePreCaptureFieldThumbnail();
            }
            x3_cameraCaptureOrRestoreSlots(1);
            x3_soundDriverSetOutputMode(1);
            x3_soundSlotSetLevelIfStill(1, 1);
            x3_mainMenuRun((actorSlot->modelFlags >> 8) & 1);
            saveChosen = x3_gMainMenuSaveChosen != 0 && !(gGameLoopRuntime.loopFlags & LOOP_FLAG_ABORT);
            x3_gMainMenuSaveChosen = 0;
            if (saveChosen) {
                x3_saveSetFromMenu(1);
                x3_saveScreenRun(0);
            } else {
                x3_saveDiscardPreCapture();
            }
            x3_cameraCaptureOrRestoreSlots(0);
            x3_soundDriverSetOutputMode(0);
            x3_soundSlotSetLevelIfStill(1, 0);
            gGameLoopRuntime.waitFrames = 5;
            actorSlot->previousStateBits &= 0xfff2ffff;
            if (saveChosen) {
                return;
            }
        } else if ((pressedButtons & PAD_R3) && x3_slotTransitionFramesLeft() == 0 &&
                   x3_slotGlobalFadeFramesLeft() == 0 && x3_xglRenderGlobalFadeValueGet() >= 0 &&
                   (x3_gMessageBlock.talkWindow.statusBits & 1) == 0 &&
                   (x3_gMessageBlock.selectBox.boxFlags & 1) == 0 &&
                   (x3_gMessageBlock.eventWindow[0].statusBits & 1) == 0 &&
                   (x3_gMessageBlock.eventWindow[1].statusBits & 1) == 0 &&
                   !(x3_debug_tools_enabled() && (gPadData.held & (PAD_L1 | PAD_L2))) && x3_quick_heal_on()) {
            /* PORT: field.quick_heal: heals the party to full HP using items and healing ethers per
             * field.quick_heal_priority. */
            if (x3_quick_heal_trigger()) {
                gGameLoopRuntime.waitFrames = 5;
                actorSlot->previousStateBits &= 0xfff2ffff;
                return;
            }
        }
        if (gGameLoopRuntime.waitFrames > 0) {
            gGameLoopRuntime.waitFrames--;
        } else if (actorSlot->modelFlags & GAME_SCENE_UNIT_LEADER_CHANGE) {
            if (x3_battleCurrentRosterCursorAdvance()) {
                x3_filterCrossFadeStart(x3_gMainPlayTriangleParams);
                gGameLoopRuntime.loopFlags |= 8;
                actorSlot->modelFlags &= 0xefbfffff;
                x3_gameRoutineStackPush(x3_gamePartySwitchStart, 0);
                return;
            }
        }
    }
    x3_jumpPointPreload();
    x3_playerExitTriangleCheck();
    if (x3_playerEnemyContact()) {
        gGameLoopRuntime.loopFlags |= LOOP_FLAG_BUSY;
        x3_gameRoutineStackPush(x3_gameRequestContactBattle, 0);
        return;
    }
}

extern const s32 x3_gSlotVectorSaveParams[];

/* Parameters (5, 0, 0, 0, 0x80, 0) of the filterPrevFadeAwayStart call in gamePartySwitchStart. */
const s32 x3_gSlotVectorSaveParams[6] = {5, 0, 0, 0, 0x80, 0};

_Static_assert(sizeof(AlignedVector4) <= sizeof(GameRoutineFrame), "the saved vector fits the work frame");

/* Copies the player unit's previous position into the work frame, runs partyResourcesUpdate under loop flag 0x40000000
 * and waits in gamePartySwitchWait. */
void x3_gamePartySwitchStart(GameRoutineFrame *frame) {
    RgDispModel *actorSlot;

    actorSlot = x3_RgDispModelFindByKey(0);
    memcpy(frame->bytes, &actorSlot->prevPosition, sizeof(AlignedVector4));
    gGameLoopRuntime.loopFlags |= 0x40000000;
    x3_partyResourcesUpdate();
    gGameLoopRuntime.loopFlags &= 0xBFFFFFFF;
    x3_filterPrevFadeAwayStart(x3_gSlotVectorSaveParams);
    x3_gameRoutineReplace(x3_gamePartySwitchWait, 0);
}

/* Writes the saved vector of the work frame back into the player unit's previous position when the fade ends and sets
 * its flag 0x400000. */
void x3_gamePartySwitchWait(GameRoutineFrame *frame) {
    RgDispModel *actorSlot;

    if (x3_slotTransitionFramesLeft() == 0) {
        gGameLoopRuntime.loopFlags &= ~8;
        actorSlot = x3_RgDispModelFindByKey(0);
        actorSlot->modelFlags |= 0x400000;
        memcpy(&actorSlot->prevPosition, frame->bytes, sizeof(AlignedVector4));
        x3_gameRoutineStackPop(0);
    }
}

/* Fills the battle request from the enemy unit the player touched (contact battle; the unit must be of the enemy kind)
 * and goes to gameSuspendPlaceScript. */
void x3_gameRequestContactBattle(GameRoutineFrame *frame) {
    RgDispModel *actorSlot;
    SlideProbeHit *player;
    RgDispModel *enemyUnit;
    BattleRequest *battleRequest;
    s32 threadMode;
    s32 enemyFlags;

    (void)frame;
    actorSlot = x3_RgDispModelFindByKey(0);
    player = x3_gameScenePlayerProbe(actorSlot);
    enemyUnit = x3_RgDispModelFindByActor(player->entry);
    battleRequest = &x3_gBattleRequest;
    if (enemyUnit == 0) {
        gGameLoopRuntime.loopFlags &= ~LOOP_FLAG_BUSY;
        x3_gameRoutineStackPop(0);
        return;
    }
    if (enemyUnit->spawnKind != GAME_SCENE_ENEMY_KIND) {
        gGameLoopRuntime.loopFlags &= ~LOOP_FLAG_BUSY;
        x3_gameRoutineStackPop(0);
        return;
    }
    battleRequest->unk_00 = enemyUnit->block.castCharacter.variantId;
    battleRequest->unk_04 = (s16)gGameLoopRuntime.queueCount;
    _Static_assert(sizeof(battleRequest->unk_08) == sizeof(gGameLoopRuntime.queue), "the queue of the request");
    bcopy(gGameLoopRuntime.queue, battleRequest->unk_08, sizeof(battleRequest->unk_08));
    battleRequest->battleFlags = 0;
    if (player->localX < 0.0f) {
        threadMode = (player->localZ < 0.0f) ? 2 : 3;
    } else {
        threadMode = (player->localZ < 0.0f) ? 2 : 0;
    }
    enemyFlags = enemyUnit->modelFlags;
    battleRequest->battleMode = threadMode;
    battleRequest->enemySlot = -1;
    battleRequest->enemyRecord = enemyUnit;
    if (enemyFlags & 0x40000000) {
        battleRequest->battleMode = 0;
    }
    if (actorSlot->modelFlags & 0x100) {
        battleRequest->battleFlags |= 1;
    }
    if (enemyFlags & 0x20000000) {
        battleRequest->battleFlags |= 2;
    }
    if (gGameLoopRuntime.loopFlags & 0x40000) {
        battleRequest->battleFlags |= 4;
    }
    if (gGameLoopRuntime.loopFlags & 0x80000) {
        battleRequest->battleFlags |= 0x10;
    }
    if (enemyFlags & 0x2000) {
        battleRequest->battleFlags |= 8;
    }
    x3_gameRoutineReplace(x3_gameSuspendPlaceScript, 1);
}

/* Fills the battle request for a scripted battle: from the game loop block when flag 0x20000 is set, otherwise from
 * the unit found by its key. */
void x3_gameRequestScriptedBattle(GameRoutineFrame *frame) {
    BattleRequest *battleRequest;
    RgDispModel *actorSlot;
    s32 loopFlags;

    (void)frame;
    actorSlot = x3_RgDispModelFindByKey(0);
    battleRequest = &x3_gBattleRequest;
    battleRequest->battleFlags = 0;
    battleRequest->enemySlot = -1;
    battleRequest->battleMode = 0;
    battleRequest->enemyRecord = 0;
    if (actorSlot->modelFlags & 0x100) {
        battleRequest->battleFlags = 1;
    }
    loopFlags = gGameLoopRuntime.loopFlags;
    if (loopFlags & 0x40000) {
        battleRequest->battleFlags |= 4;
    }
    if (loopFlags & 0x80000) {
        battleRequest->battleFlags |= 0x10;
    }
    if (loopFlags & LOOP_FLAG_BATTLE_GROUP) {
        battleRequest->unk_00 = gGameLoopRuntime.param160;
        battleRequest->unk_04 = gGameLoopRuntime.effectMode;
        battleRequest->unk_08[0] = gGameLoopRuntime.param160;
        battleRequest->unk_08[1] = gGameLoopRuntime.param164;
        battleRequest->unk_08[2] = gGameLoopRuntime.param168;
        battleRequest->battleFlags |= 2;
    } else {
        actorSlot = x3_RgDispModelFindByKey(gGameLoopRuntime.param160);
        if (!actorSlot) {
            gGameLoopRuntime.loopFlags &= 0x7ffeffff;
            x3_gameRoutineStackPop(0);
            return;
        }
        battleRequest->unk_00 = actorSlot->block.castCharacter.variantId;
        battleRequest->unk_04 = (s16)gGameLoopRuntime.queueCount;
        bcopy(gGameLoopRuntime.queue, battleRequest->unk_08, sizeof(battleRequest->unk_08));
        battleRequest->enemyRecord = actorSlot;
        if (actorSlot->modelFlags & 0x20000000) {
            battleRequest->battleFlags |= 2;
        }
        if (actorSlot->modelFlags & 0x2000) {
            battleRequest->battleFlags |= 8;
        }
    }
    x3_gameRoutineReplace(x3_gameSuspendPlaceScript, 1);
}

void x3_shatterTransitionStart(void);
void x3_sbThreadsSuspend(struct SbImageHeader *key);
void x3_seVoiceStartDefault(unsigned int handle);

/* Battle encounter step: marks the enemy's script thread slot, suspends the place script threads, stops the fade, saves
 * the sound cue snapshot, plays sound 0x1F and starts the actor setup step. The original read the thread slot of the
 * enemy before it tested the unit for null; the port reads it after the test. */
void x3_gameSuspendPlaceScript(GameRoutineFrame *frame) {
    s32 threadFlags;
    s32 threadSlot;

    (void)frame;
    if ((x3_gBattleRequest.enemyRecord != 0) && (x3_gBattleRequest.enemyRecord->block.castCharacter.playingHandle >= 0)) {
        threadFlags = x3_gBattleRequest.battleFlags | BATTLE_REQUEST_SLOT_SAVED;
        x3_gBattleRequest.battleFlags = threadFlags;
        threadSlot = x3_gBattleRequest.enemyRecord->block.castCharacter.playingHandle;
        x3_gBattleRequest.enemySlot = threadSlot;
    }
    x3_sbThreadsSuspend((struct SbImageHeader *)x3_sbNativeBufferGet(0));
    x3_musicQueueFadeStop(0);
    x3_soundCueSnapshotSave();
    x3_seVoiceStartDefault(0x1F);
    x3_shatterTransitionStart();
    x3_gameRoutineReplace(x3_gameActorSetupStep, 0);
}

/* The player unit (the original passed its address as a word). */
void x3_playerEngineSoundStop(RgDispModel *playerUnit);
void x3_sefBufferOwnedEffects(void);
void x3_xenoActorFreezeAll(s32 bitIsSet);

/* Stops the player's engine sound, resets the actor attributes and enters the battle (gameRunBattle). */
void x3_gameActorSetupStep(GameRoutineFrame *frame) {
    (void)frame;
    x3_playerEngineSoundStop(x3_RgDispModelFindByKey(0));
    x3_warningEffectRelease();
    x3_xenoActorFreezeAll(1);
    x3_sefBufferOwnedEffects();
    x3_sefSetSceneMode(0);
    x3_Vibration_Stop();
    gGameLoopRuntime.loopFlags &= ~0x100;
    x3_gameRoutineReplace(x3_gameRunBattle, 1);
}


/* Waits for the transition, sets up the camera and sound, runs the battle, then continues in gameResetSlotAndResume
 * (or leaves through gameAbortSceneShutdown on the abort flag). */
void x3_gameRunBattle(GameRoutineFrame *frame) {
    (void)frame;
    if (x3_xglCdReadQueuedCount(3) == 0) {
        x3_soundDriverCheckStatus(0x13);
        x3_cameraStepPending(1);
        x3_battleRequestRun();
        x3_cameraStepPending(0);
        if (gGameLoopRuntime.loopFlags & LOOP_FLAG_ABORT) {
            gGameLoopRuntime.loopFlags = gGameLoopRuntime.loopFlags & (~0x100);
            x3_gameRoutineStackPop(0);
            x3_gameRoutineReplace(x3_gameAbortSceneShutdown, 0);
            return;
        }
        x3_soundLayoutModeSelect(0);
        x3_partyResourcesUpdate();
        x3_gameLoopLoadFirstStream(1);
        x3_gameLoopLoadSoundStream();
        x3_soundCueSnapshotRestore();
        x3_musicQueuePlay(gGameLoopRuntime.musicKey, -1, 0, 0x20);
        x3_gameRoutineReplace(x3_gameResetSlotAndResume, 0);
    }
}

void x3_sbThreadsResume(struct SbImageHeader *key);
void x3_XenoActorRewindToRange(XenoActor *actor);
void x3_XenoActorSetMode(XenoActor *actor, int motionSlot);
s32 x3_sbEventMessagePost(s32 messageKind, s32 messageFirstWord, s32 messageSecondWord);

/* Clears the player's motion and mode, resumes the threads and sets up the next step (gameApplyResumeAction). */
void x3_gameResetSlotAndResume(GameRoutineFrame *frame) {
    RgDispModel *actorSlot;
    PlayerKindBlock *motion;
    BattleRequest *battleRequest;
    XenoActor *model;

    (void)frame;
    actorSlot = x3_RgDispModelFindByKey(0);
    battleRequest = &x3_gBattleRequest;
    if (actorSlot != 0) {
        motion = &actorSlot->block.player;
        model = actorSlot->actor;
        actorSlot->stateBits &= 0xFFF2FFFF;
        motion->inputMagnitude = motion->previousMagnitude = 0.0f;
        motion->appliedMode = 0;
        motion->requestedMode = 0;
        x3_XenoActorRewindToRange(model);
        x3_XenoActorSetMode(model, 0);
    }
    x3_sbThreadsResume((struct SbImageHeader *)x3_sbNativeBufferGet(0));
    gGameLoopRuntime.loopFlags &= ~LOOP_FLAG_BUSY;
    if (gGameLoopRuntime.loopFlags & 0x10000) {
        x3_sbEventMessagePost(3, battleRequest->resumeAction, gGameLoopRuntime.param160);
    } else if (battleRequest->enemyRecord != 0) {
        x3_sbEventMessagePost(3, battleRequest->resumeAction, battleRequest->enemyRecord->lookupKey);
    } else {
        /* B55: a contact battle without an enemy unit. The original read its key through a null pointer. */
        X3_ORIGINAL_DEFECT(B55, "a contact battle ended without an enemy unit");
        x3_sbEventMessagePost(3, battleRequest->resumeAction, 0);
    }
    x3_gameRoutineReplace(x3_gameApplyResumeAction, 0);
}

void x3_mapUnitModeSet(RgDispModel *slot, s32 mode);
void x3_sefSetFogOverride(Vector4 *fogParams, Vector4 *fogColor);

/* Applies the result of the battle (1: the enemy was beaten and its unit goes, 2: a defeat ends the game unless the
 * battle cannot end it), applies the fog of the map again and starts the wait-frames step. */
void x3_gameApplyResumeAction(GameRoutineFrame *frame) {
    GameStateBlock *sceneStateBlock;
    RgDispModel *actorSlot;
    RgDispModel *enemyUnit;
    BattleRequest *battleRequest;
    s32 saveWordBit;
    s32 loopFlag21;

    (void)frame;
    sceneStateBlock = x3_stateBlockGet();
    actorSlot = x3_RgDispModelFindByKey(0);
    battleRequest = &x3_gBattleRequest;
    switch (battleRequest->resumeAction) {
    case 0:
    case 3:
    case 4: break;
    case 1:
        enemyUnit = battleRequest->enemyRecord;
        if (enemyUnit != 0) {
            loopFlag21 = (gGameLoopRuntime.loopFlags >> 21) & 1;
            saveWordBit = enemyUnit->block.castCharacter.sourceId;
            if (saveWordBit != 0) {
                x3_saveWordSetBit(saveWordBit, loopFlag21, 1);
            }
            x3_mapUnitRelease(enemyUnit);
        }
        break;
    case 2:
        if ((gGameLoopRuntime.loopFlags & LOOP_FLAG_BATTLE_NO_GAME_OVER) == 0) {
            gGameLoopRuntime.loopFlags &= 0xFFFFFEFF;
            x3_xglRenderClearFrame();
            x3_gameRoutineReplace(x3_gameStopTasks, 0);
            x3_gameRoutineStackPush(x3_gameResetRuntimeState, 0);
            return;
        }
        break;
    }
    x3_sefSetSceneMode(1);
    x3_sefReplayBufferedEffects();
    /* The fog distances and colour of the map model (+0x2C0 and +0x2D0 of its actor in the original). */
    if (sceneStateBlock->stageModel != 0) {
        x3_sefSetFogOverride((Vector4 *)sceneStateBlock->stageModel->fogDistances,
                             (Vector4 *)sceneStateBlock->stageModel->colorBlock);
    }
    x3_xenoActorFreezeAll(0);
    x3_trapClearAll();
    x3_castCharacterStunsCut();
    if (actorSlot != 0) {
        x3_mapUnitModeSet(actorSlot, 90);
    }
    x3_gameRoutineReplace(x3_gameStartWaitFrames, 0);
}

/* Sets the wait counter to 30 and the loop flag 0x100, then ends this step. */
void x3_gameStartWaitFrames(GameRoutineFrame *frame) {
    s32 newLoopFlags;

    (void)frame;
    newLoopFlags = (gGameLoopRuntime.loopFlags | 0x100) & 0xFFFCFFFF;
    gGameLoopRuntime.waitFrames = 0x1E;
    gGameLoopRuntime.loopFlags = newLoopFlags;
    x3_gameRoutineStackPop(0);
}

extern const s32 x3_gSceneEnvironmentParams[];

void x3_xglRenderClearDepth(void);

/* Parameters (0x1E, 1) of the filterCrossFadeStart call in gameSceneEndEnvironment. */
const s32 x3_gSceneEnvironmentParams[2] = {0x1E, 0x01};

/* Scene-end environment step: calls gameIdFileLoad for the new place, then clears the depth for the 6xxx places or
 * applies the place color to the environment; stops sound slot 1 unless the scene state is 4, queues the default
 * request and shuts the camera falloff and the message system down when loop flag 2 is clear. Continues in
 * gameResetFlagsAndAdvance. */
void x3_gameSceneEndEnvironment(GameRoutineFrame *frame) {
    SceneResourceList *sceneRecord = &x3_stateBlockGet()->committedRecord;
    s16 placeNumber;

    (void)frame;
    gGameLoopRuntime.loopFlags |= LOOP_FLAG_BUSY;
    placeNumber = (s16)gGameLoopRuntime.placeNumber;
    x3_gameIdFileLoad(placeNumber, 1);
    if (placeNumber / 1000 == 6) {
        gGameLoopRuntime.loopFlags |= LOOP_FLAG_KEEP_PICTURE;
        x3_xglRenderClearDepth();
    } else {
        x3_filterCrossFadeStart(x3_gSceneEnvironmentParams);
        x3_xglRenderClearFrame();
        x3_gEnvFlags.color.red = gGameLoopRuntime.colorRed;
        x3_gEnvFlags.color.green = gGameLoopRuntime.colorGreen;
        x3_gEnvFlags.color.blue = gGameLoopRuntime.colorBlue;
    }
    if (sceneRecord->sceneKind != 4) {
        x3_soundSlotStop(1);
    }
    x3_scQueueDefaultRequest();
    if (!(gGameLoopRuntime.loopFlags & 2)) {
        x3_cameraActorFalloffReset();
        x3_messageSystemShutdown();
    }
    x3_gameRoutineReplace(x3_gameResetFlagsAndAdvance, 0);
}

void x3_sefResetSceneEffects(void);

/* Clears the scene loop flags and goes back to gameLoadMapStep. */
void x3_gameResetFlagsAndAdvance(GameRoutineFrame *frame) {
    s32 newLoopFlags;
    s32 newLoopFlagsHigh;

    (void)frame;
    newLoopFlags = gGameLoopRuntime.loopFlags & (~0xB10);
    newLoopFlagsHigh = gGameLoopRuntime.subFlags & 0xFFFF0000;
    gGameLoopRuntime.loopFlags = newLoopFlags;
    gGameLoopRuntime.subFlags = newLoopFlagsHigh;
    x3_sefResetSceneEffects();
    x3_njPlaneSetHook(0);
    x3_soundCueReset();
    x3_gameRoutineReplace(x3_gameLoadMapStep, 1);
}

extern const s32 x3_gSceneShutdownParams[];

/* Parameters (0x1E, 1) of the filterCrossFadeStart call in gameSceneEndShutdown. */
const s32 x3_gSceneShutdownParams[2] = {0x1E, 0x01};

/* Scene-end shutdown: sets the busy flag, clears the environment color, shuts the camera falloff and the message
 * system down (when loop flag 2 is clear) and clears flag 0x10, then calls xglCdReadQueueDrop(3) and waits in
 * gameResetFlagsAndWait. */
void x3_gameSceneEndShutdown(GameRoutineFrame *frame) {
    s32 skipShutdown;

    (void)frame;
    gGameLoopRuntime.loopFlags |= LOOP_FLAG_BUSY;
    x3_filterCrossFadeStart(x3_gSceneShutdownParams);
    x3_gEnvFlags.color.red = 0;
    x3_gEnvFlags.color.green = 0;
    x3_gEnvFlags.color.blue = 0;
    skipShutdown = gGameLoopRuntime.loopFlags & 2;
    if (!skipShutdown) {
        x3_cameraActorFalloffReset();
        x3_messageSystemShutdown();
        gGameLoopRuntime.loopFlags &= ~0x10;
    }
    x3_xglCdReadQueueDrop(3);
    x3_gameRoutineReplace(x3_gameResetFlagsAndWait, 0);
}

void x3_sefResetEffectWorld(void);

/* Clears the scene loop flags and waits for the scene to finish. */
void x3_gameResetFlagsAndWait(GameRoutineFrame *frame) {
    s32 newLoopFlags;
    s32 newLoopFlagsHigh;

    (void)frame;
    newLoopFlags = gGameLoopRuntime.loopFlags & 0xFCFFF4EF;
    newLoopFlagsHigh = gGameLoopRuntime.subFlags & 0xFFFF0000;
    gGameLoopRuntime.loopFlags = newLoopFlags;
    gGameLoopRuntime.subFlags = newLoopFlagsHigh;
    x3_sefResetEffectWorld();
    x3_njPlaneSetHook(0);
    x3_gameRoutineReplace(x3_gameWaitSceneDone, 1);
}

/* Returns to gameResetRuntimeState when the fade has ended. */
void x3_gameWaitSceneDone(GameRoutineFrame *frame) {
    (void)frame;
    x3_xglCdWaitQueueDrain(3, 1, 0);
    if (x3_slotTransitionFramesLeft() == 0) {
        x3_gameRoutineReplace(x3_gameResetRuntimeState, 0);
    }
}

/* Same as gameSceneEndShutdown without the busy flag; used on the abort path. */
void x3_gameAbortSceneShutdown(GameRoutineFrame *frame) {
    s32 loopFlags;
    s32 skipShutdown;

    (void)frame;
    loopFlags = gGameLoopRuntime.loopFlags;
    x3_gEnvFlags.color.red = 0;
    x3_gEnvFlags.color.green = 0;
    x3_gEnvFlags.color.blue = 0;
    skipShutdown = loopFlags & 2;
    if (!skipShutdown) {
        x3_cameraActorFalloffReset();
        x3_messageSystemShutdown();
        gGameLoopRuntime.loopFlags &= ~0x10;
    }
    x3_xglCdReadQueueDrop(3);
    x3_gameRoutineReplace(x3_gameResetFlagsAndFinish, 0);
}

/* Clears the scene loop flags and finishes in gameFinishSceneReset. */
void x3_gameResetFlagsAndFinish(GameRoutineFrame *frame) {
    s32 newLoopFlags;
    s32 newLoopFlagsHigh;

    (void)frame;
    newLoopFlags = gGameLoopRuntime.loopFlags & 0xF8FFF4EF;
    newLoopFlagsHigh = gGameLoopRuntime.subFlags & 0xFFFF0000;
    gGameLoopRuntime.loopFlags = newLoopFlags;
    gGameLoopRuntime.subFlags = newLoopFlagsHigh;
    x3_sefResetEffectWorld();
    x3_njPlaneSetHook(0);
    x3_gameRoutineReplace(x3_gameFinishSceneReset, 1);
}

/* Initializes the map collision and returns to gameResetRuntimeState. */
void x3_gameFinishSceneReset(GameRoutineFrame *frame) {
    (void)frame;
    x3_xglCdWaitQueueDrain(3, 1, 0);
    x3_mapCollisionInit(NULL);
    x3_gameRoutineReplace(x3_gameResetRuntimeState, 0);
}

s32 x3_gSaveBitmapA[32] = {0};
unsigned char x3_gSaveFlagBytes[32] = {0};
s32 x3_gSaveWordTable[128] = {0};
s32 x3_gSaveBitmapB[32] = {0};
signed char x3_gInventoryTable[1728] = {0};
char *x3_gDebugMenuModeNames[4] = {"NORMAL", "TEST", "CHECK", 0};
s32 x3_gScratchpadColorCommand[8] = {0x1E, 0, 0, 0, 0x80, 0, 0, 0};

const DebugMenuEntry x3_gDebugMenuEntries[15] = {
    {1, 0, "SHION"},  {2, 0, "JIN"},      {3, 0, "MOMO"},   {4, 0, "ZIGGY"},   {5, 0, "KOSMOS"},
    {6, 0, "CHAOS"},  {7, 0, "JR"},       {8, 0, "MIYUKI"}, {9, 0, "CANNAN"},  {10, 0, "ALLEN"},
    {13, 0, "ASHER"}, {14, 0, "ZEBULUN"}, {15, 0, "DINAN"}, {16, 0, "REUBEN"}, {-1, -1, "NO CHANGE"},
};

s32 x3_gDebugMenuRow = 1;
s32 x3_gDebugMenuMode = 0;
s32 x3_gDebugMenuNumber = 0;
s32 x3_gDebugMenuEntryIndex = 0;
