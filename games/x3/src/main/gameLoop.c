#include "common.h"
#include "shared.h"
#include "main/soundCommand.h"
#include "main/gameLoop.h"
#include "main/interactTargets.h"
#include "main/stageState.h"
#include "main/xgl_2.h"
#include "main/control_entry.h"
#include "main/pxyProfile.h"
#include "main/runtime.h"
#include "main/xgl_font.h"

#include "quadword.h"
#include "vu0_macro.h"
#include "main/messageRuntime.h"
#include "main/sound_driver.h"
#include "main/xgl_pad.h"
#include "main/optionsSceneReturn.h"
#include "x3_text.h"
#include "main/gameRoutineStack.h"
#include "main/gameScene.h"
#include "main/rg_dispmodel.h"
#include "main/sefEffectRuntime.h"
#include "main/seft.h"
#include "x3_overlay.h"
#include "x3_memory.h"
#include "x3_cheats.h"
#include "main/poolBlock.h"
#include "zohar/zlog.h"
#include "main/xgl_render.h"

#include "main/gameLoopRuntime.h"
#include "main/filter.h"
#include "main/xgl_thread.h"
#include "main/xgl_studio.h"
#include "main/xenoActor.h"
#include "main/nml_model_set.h"
#include "main/elevator.h"
#include "main/playerController.h"
#include "x3_step_audit.h"
#include "x3_frame.h"
#include "x3_minimap.h"
/* slotSetupMode0 arguments used under LOOP_FLAG_SLOT_SETUP. */
#define GAME_LOOP_SLOT_INDEX 0xA0
#define GAME_LOOP_SLOT_SETUP_VALUE 0x22
/* GameLoopBlock.displayFlags bit: apply the GIF state timings. */
#define GAME_LOOP_DISPLAY_FLAG_TIMINGS 1

extern const char *x3_gProfileAiLabel;
extern const char *x3_gProfileCameraLabel;
extern const char *x3_gProfileActorDoitLabel;
extern const char *x3_gProfileActorDispLabel;
extern const char *x3_gProfileTalkLabel;
extern const char *x3_gProfileObjLabel;
extern signed char x3_gVsyncsPerFrame;

/* Callees of the game loop (prototypes as their owning TUs declare them, or as far as known). */
int x3_soundWaitAndInitSlots(void);
void x3_synopsisShow(void);
void x3_soundCueUpdate(void);
void x3_gameLoopStartMenuUpdate(void);
void x3_gameLoopSceneUpdate(void);
void x3_gameLoopSceneDisplay(void);
void x3_pxySetTranslucentFirstAll(void);
void x3_XenoActorSetShadowPlanes(float a, float b);
void x3_pxySetFieldMode(s32 enabled);
void x3_pxySetSyncMode(s32 syncMode);
void x3_pxySetColorScale(Vector4 *color);
void x3_pxyEnableFlag8(void);
void x3_messageSystemStep(void);
void x3_cameraActorFalloffUpdate(void);
float x3_pxyProfileEndMs(const char *name);
void x3_XenoActorDisp(void);
XglCamera *x3_xglStudioGetActiveCamera(void);
void x3_VibrationEngine(void);
Vector4 *x3_MMathCalcDirVector(Vector4 *outVector, const Vector4 *fromPoint, const Vector4 *toPoint);
Matrix4 *x3_MMathRotateMatrixY(Matrix4 *outMatrix, Matrix4 *matrix, float angle);
Matrix4 *x3_MMathInvertAffineMatrix(Matrix4 *outMatrix, float *inputMatrix);
void x3_RgDispModelLatchPrevious(void);
void x3_sbRunThreads(void);
void x3_elevatorStepAll(void);
void x3_slotRunCallbacks(void);
void x3_mapUnitUpdateAll(void);
void x3_XenoActorDoit(void);
void x3_cameraUpdateFrame(void);
void x3_mapUnitEffectsPass(void);
void x3_sefFrameUpdate(void);
float x3_pxyProfileGetMsUnchecked(const char *name);

static unsigned long long gameFieldBeginLogic = ~0ull;

/* PORT: the part at which the draws of the frame show what moves between two logic frames. While a
 * battle encounter or place change runs (LOOP_FLAG_BUSY), the field ends its frame as a whole logic
 * frame so the transition captures the logic frame's state. */
static void gameFieldStepShown(void) {
    x3_StepShown = (GAME_LOOP_BLOCK->loopFlags & LOOP_FLAG_BUSY) ? 1.0f : x3_StepReached;
}

/* PORT: begins a frame of a loop that advances by pieces (main/xgl_thread.h), with the field's pose
 * checks at each logic frame boundary. */
int x3_GameStepFrameBegin(void) {
    ZstepPiece pieces[2];
    int count;
    float reached;
    int tick;

    if (!zstep_active()) {
        x3_StepReached = 1.0f;
        x3_StepShown = 1.0f;
        return 1;
    }
    count = x3_xglStepPieces(pieces);
    reached = x3_StepReached + (count == 2 ? pieces[0].dt : 0.0f);
    tick = x3_xglStepFrameBegin();
    if (tick && !x3_step_freeze() && x3_step_pose()) {
        const unsigned long long logic = x3_xglStepLogicFrame();

        x3_xglStudioStepAudit(logic, reached);
        x3_XenoActorStepAudit(logic, reached);
        x3_playerStepAudit(logic, reached);
        x3_mapUnitPartsStepAudit(logic, reached);
        x3_elevatorStepAudit(logic, reached);
        x3_sefStepAudit(logic, reached);
    }
    return tick;
}

static int gameFieldFrameBegin(void) {
    const int tick = x3_GameStepFrameBegin();

    gameFieldStepShown();
    return tick;
}

/* PORT: draws the field's logic frame again for the remaining pieces of a logic frame when a loop of
 * whole frames takes over in the middle of it (x3_xglSleepFinish). */
void x3_GameFieldDrawAgain(void) {
    x3_pxyFrameSettingsAgain();
    x3_XenoActorDrawAgainBegin();
    x3_mapUnitPartsStepShow(x3_StepShown);
    x3_elevatorStepShow(x3_StepShown);
    x3_XenoActorDisp();
}

/* PORT: a frame that holds no start of a logic frame draws the field again as the logic frame before
 * it left it, at x3_StepShown / x3_StepReached, without advancing any game state. */
static void gameFieldDrawRun(void) {
    GameLoopBlock *loopBlock = GAME_LOOP_BLOCK;

    x3_StepDrawRun = 1;
    x3_xglStudioStepShow(x3_StepReached);
    x3_pxyFrameSettingsAgain();
    x3_XenoActorDrawAgainBegin();
    if (!(loopBlock->loopFlags & LOOP_FLAG_START_MENU_OPEN)) {
        x3_playerStepShow(x3_StepShown);
    }
    x3_mapUnitPartsStepShow(x3_StepShown);
    x3_elevatorStepShow(x3_StepShown);
    x3_XenoActorDisp();
    x3_minimap_queue();
    x3_xglSleepFrame();
    x3_StepDrawRun = 0;
}

/* Game loop: clears the loop flags and shows the synopsis, returning at once when LOOP_FLAG_ABORT is set. Otherwise
 * it resets the scheduler and runs gameRoutineStackRun once per frame: with LOOP_FLAG_FRAME_ENABLED the sound and
 * cue updates, and with LOOP_FLAG_SCENE_ENABLED the profile reset, the start menu, the scene update and the scene
 * display. After the loop it waits for the sound and initialises the slots. */
void x3_Game(void) {
    GameLoopBlock *loopBlock;
    int fieldPieces = 0;

    x3_xglSleep();
    loopBlock = GAME_LOOP_BLOCK;
    loopBlock->loopFlags = 0;
    x3_gVsyncsPerFrame = 2;
    x3_synopsisShow();
    if (loopBlock->loopFlags & LOOP_FLAG_ABORT) {
        return;
    }
    x3_gameRoutineStackReset();
    x3_gameRoutineReplace(x3_gameRuntimeFullReset, 0);
    x3_xglSleep();
    for (;;) {
        unsigned long long fieldBeginLogic;

        /* PORT: a frame shorter than a logic frame advances in pieces (zstep.h). The field runs its
         * logic frame on the piece that starts one; a frame that holds no start of a logic frame runs
         * the field's draw code again (gameFieldDrawRun). */
        if (fieldPieces) {
            if (!gameFieldFrameBegin()) {
                gameFieldDrawRun();
                continue;
            }
        } else if (zstep_active()) {
            x3_xglStepFrameBegin();
            gameFieldStepShown();
        }
        fieldBeginLogic = x3_xglStepLogicFrame();
        gameFieldBeginLogic = fieldBeginLogic;
        if (!x3_gameRoutineStackRun()) {
            break;
        }
        /* Reassigned each frame; the second set also keeps the pointer's base unknown to the scheduler. */
        loopBlock = GAME_LOOP_BLOCK;
        fieldPieces = 0;
        if (loopBlock->loopFlags & LOOP_FLAG_FRAME_ENABLED) {
            x3_musicQueueUpdate();
            x3_soundCueUpdate();
            if (loopBlock->loopFlags & LOOP_FLAG_SCENE_ENABLED) {
                if (zstep_active()) {
                    if (x3_xglStepLogicFrame() == fieldBeginLogic) {
                        gameFieldStepShown();
                    } else {
                        x3_StepShown = 1.0f;
                    }
                }
                x3_pxyProfileClearEntries();
                x3_gameLoopStartMenuUpdate();
                x3_gameLoopSceneUpdate();
                if (zstep_active() && x3_xglStepLogicFrame() != fieldBeginLogic) {
                    x3_StepShown = 1.0f;
                }
                x3_gameLoopSceneDisplay();
                if (!(loopBlock->loopFlags & LOOP_FLAG_BUSY) && x3_xglStepLogicFrame() == fieldBeginLogic) {
                    fieldPieces = 1;
                    x3_xglSleepFrame();
                    continue;
                }
            }
        }
        x3_xglSleep();
    }
    x3_soundWaitAndInitSlots();
}

/* Each call keeps its VU0 result in its own 16-byte stack slot, which gives the original's frame layout. */
static inline float GameLoopSin(float angle) {
    Vector4 sinSlot;

    Vu0Sin(sinSlot.x, angle);
    return sinSlot.x;
}

/* Cosine through Vu0Cos, with the same stack slot as GameLoopSin. */
static inline float GameLoopCos(float angle) {
    Vector4 cosSlot;

    Vu0Cos(cosSlot.x, angle);
    return cosSlot.x;
}

/* Per-frame scene update: vibration, the camera-aim view setup and the draw state, then the script threads, the
 * map flags and the timed object, actor, camera and effect updates, which fill the profile fields of GameLoopBlock. */
void x3_gameLoopSceneUpdate(void) {
    GameLoopBlock *loopBlock;
    GameLoopBlock *timings;
    XglCamera *camera;
    Vector4Elements aimPoint;
    int loopFlags;

    x3_VibrationEngine();
    loopBlock = GAME_LOOP_BLOCK;
    loopFlags = loopBlock->loopFlags;
    /* The local and the member are mixed on purpose: using only one of the two in this test does not match. */
    if ((loopFlags & LOOP_FLAG_START_MENU_OPEN) && !(loopBlock->loopFlags & LOOP_FLAG_STEP_FRAME)) {
        return;
    }

    /* Aim point: the camera position plus the unit view vector built from its pitch (x) and yaw (y). */
    camera = x3_xglStudioGetActiveCamera();
    loopBlock->camera = camera;
    aimPoint.component[0] = -GameLoopSin(camera->travel.rotation.y) * GameLoopCos(camera->travel.rotation.x);
    aimPoint.component[1] = GameLoopSin(camera->travel.rotation.x);
    aimPoint.component[2] = -GameLoopCos(camera->travel.rotation.y) * GameLoopCos(camera->travel.rotation.x);
    /* component[3] is never written, as in the original. */
    Vu0SefAddVectorXYZ(&aimPoint, &aimPoint, &camera->travel.position);
    x3_MMathCalcDirVector(&loopBlock->viewDirection, &camera->travel.position, &aimPoint.vector);
    QuadwordCopyMatrixT0(loopBlock->viewMatrix, loopBlock->camera->volume[0].viewMatrix);
    x3_MMathRotateMatrixY(&loopBlock->rotationMatrix, 0, loopBlock->camera->travel.rotation.y);
    x3_MMathInvertAffineMatrix(&loopBlock->inverseViewMatrix, (float *)loopBlock->viewMatrix);
    x3_pxySetFieldMode(1);
    if (loopBlock->displayFlags & GAME_LOOP_DISPLAY_FLAG_TIMINGS) {
        x3_gifStateSetTimings(1, 0x80, 1);
    } else {
        x3_gifStateResetTimings();
    }
    x3_RgDispModelLatchPrevious();
    /* A second pointer taken after the draw setup: reassigning loopBlock instead changes the register allocation. */
    timings = GAME_LOOP_BLOCK;
    if (timings->loopFlags & LOOP_FLAG_RUN_SCRIPTS) {
        x3_sbRunThreads();
    }
    x3_elevatorStepAll();
    x3_pxyProfileBegin(x3_gProfileAiLabel);
    x3_slotRunCallbacks();
    timings->aiMs = x3_pxyProfileEndMs(x3_gProfileAiLabel);
    x3_pxyProfileBegin(x3_gProfileObjLabel);
    x3_mapUnitUpdateAll();
    timings->objMs = x3_pxyProfileEndMs(x3_gProfileObjLabel);
    x3_pxyProfileBegin(x3_gProfileActorDoitLabel);
    x3_XenoActorDoit();
    timings->actorMs = x3_pxyProfileEndMs(x3_gProfileActorDoitLabel);
    x3_pxyProfileBegin(x3_gProfileCameraLabel);
    x3_cameraUpdateFrame();
    timings->cameraMs = x3_pxyProfileEndMs(x3_gProfileCameraLabel);
    x3_interactTargetFrameDriver();
    x3_mapUnitEffectsPass();
    x3_pxyProfileBegin(x3_text(X3_TEXT_MAIN_PROFILE_EFFECT_LABEL));
    x3_sefFrameUpdate();
    timings->effectMs = x3_pxyProfileEndMs(x3_text(X3_TEXT_MAIN_PROFILE_EFFECT_LABEL));
    timings->pxyFlushMs = x3_pxyProfileGetMsUnchecked("pxyFlush");
}

/* Scene display: slot setup, texture drops, shadow planes, header scan, sync and colour scale state, then the movie
 * step, camera falloff and actor display, each timed into a GameLoopBlock field. */
void x3_gameLoopSceneDisplay(void) {
    GameLoopBlock *loopBlock = GAME_LOOP_BLOCK;

    int loopFlags = loopBlock->loopFlags;

    if (loopFlags & LOOP_FLAG_SLOT_SETUP) {
        /* The script parameter slots are the send block of the slot. */
        x3_slotSetupMode0(GAME_LOOP_SLOT_INDEX, GAME_LOOP_SLOT_SETUP_VALUE, loopBlock->scriptParamSlots);
        loopFlags = loopBlock->loopFlags;
    }
    if (loopFlags & LOOP_FLAG_DROP_TEX_MAPS) {
        x3_pxySetTranslucentFirstAll();
    }
    x3_XenoActorSetShadowPlanes(loopBlock->shadowPlaneTop, loopBlock->shadowPlaneBottom);
    x3_pxySetFieldMode(1);
    x3_pxySetSyncMode(2);
    x3_pxySetColorScale(&x3_stateBlockGet()->vector850);
    x3_pxyEnableFlag8();
    x3_pxyProfileBegin(x3_gProfileTalkLabel);
    x3_messageSystemStep();
    x3_cameraActorFalloffUpdate();
    loopBlock->talkMs = x3_pxyProfileEndMs(x3_gProfileTalkLabel);
    if (zstep_active()) {
        if (!(loopBlock->loopFlags & LOOP_FLAG_START_MENU_OPEN)) {
            x3_playerStepShow(x3_StepShown);
        }
        x3_mapUnitPartsStepKeep(x3_xglStepLogicFrame());
        x3_mapUnitPartsStepShow(x3_StepShown);
        x3_elevatorStepShow(x3_StepShown);
        /* PORT: keep the model library's pre-draw frame settings before XenoActorDisp so per-actor
         * drawFlags bits are not leaked into the start of draw runs. */
        x3_pxyFrameSettingsKeep();
    }
    /* PORT: keep and apply the picture camera before XenoActorDisp so model/map culling matches the
     * camera pxyFlush draws with, and notify the renderer on camera cuts. */
    if (!(loopBlock->loopFlags & LOOP_FLAG_BUSY) && x3_xglStepLogicFrame() == gameFieldBeginLogic) {
        x3_xglStudioStepKeep(gameFieldBeginLogic);
        if (x3_xglStudioStepCut(0)) {
            x3_frame_camera_cut();
        }
        if (zstep_active()) {
            x3_xglStudioStepShow(x3_StepReached);
        }
    }
    x3_pxyProfileBegin(x3_gProfileActorDispLabel);
    x3_XenoActorDisp();
    loopBlock->actorDispMs = x3_pxyProfileEndMs(x3_gProfileActorDispLabel);
    x3_minimap_queue();
}

/* Profile overlay: when LOOP_SUBFLAG_SHOW_PROFILE is set, prints the phase timings of GameLoopBlock, one line each. */
void x3_gameLoopDrawProfile(void) {
    GameLoopBlock *loopBlock = GAME_LOOP_BLOCK;
    char text[32];

    if (loopBlock->subFlags & LOOP_SUBFLAG_SHOW_PROFILE) {
        sprintf(text, "\022\010\020actor  %4.1f", loopBlock->actorMs);
        x3_xglFontDebugPrintf(8, 0x1E, text);
        sprintf(text, "\022\010\020disp   %4.1f", loopBlock->actorDispMs + loopBlock->pxyFlushMs);
        x3_xglFontDebugPrintf(8, 0x28, text);
        sprintf(text, "\022\010\020camera %4.1f", loopBlock->cameraMs);
        x3_xglFontDebugPrintf(8, 0x32, text);
        sprintf(text, "\022\010\020AI     %4.1f", loopBlock->aiMs);
        x3_xglFontDebugPrintf(8, 0x3C, text);
        sprintf(text, "\022\010\020effect %4.1f", loopBlock->effectMs);
        x3_xglFontDebugPrintf(8, 0x46, text);
        sprintf(text, "\022\010\020talk   %4.1f", loopBlock->talkMs);
        x3_xglFontDebugPrintf(8, 0x50, text);
        sprintf(text, "\022\010\020obj    %4.1f", loopBlock->objMs);
        x3_xglFontDebugPrintf(8, 0x5A, text);
    }
}

/* The labels of the profile's stretches. The label of the effects, "Effect", is a word of the games' text and comes
 * from the text table (profile_effect_label). */
extern char x3_gProfileLabelAi[];

const char *x3_gProfileAiLabel = x3_gProfileLabelAi;
const char x3_gProfileCameraText[] = "Camera";
const char x3_gProfileActorDoitText[] = "ActorDoit";
const char x3_gProfileActorDispText[] = "ActorDisp";
const char x3_gProfileTalkText[] = "Talk";
const char *x3_gProfileCameraLabel = x3_gProfileCameraText;
const char *x3_gProfileActorDoitLabel = x3_gProfileActorDoitText;
const char *x3_gProfileActorDispLabel = x3_gProfileActorDispText;
const char *x3_gProfileTalkLabel = x3_gProfileTalkText;
/* A profile name slot left empty; nothing reads it. */
const char *x3_gProfileSpareLabel = 0;
char x3_gProfileObjText[] = "Obj";
const char *x3_gProfileObjLabel = x3_gProfileObjText;

typedef int s32;

typedef short s16;

#define gGameLoopRuntime (*GAME_LOOP_BLOCK)

extern PadRecord x3_PadData[];
s32 x3_padStartAndSoftResetHeld(void);
void x3_placeChangeRequest(s16 slotId, s16 slotIndex);
void x3_gameAbortRequest(void);
void x3_xglFontSelectFinalCallback(s32 flag);
void x3_soundDriverSetOutputMode(s32 mode);
void x3_soundSlotSetLevelIfStill(s32 slot, s32 level);
void x3_gameClearRuntimeFlag(void);
void x3_seVoiceStartDefault(unsigned int handle);

/* Per-frame start menu handler. START opens the menu once the frame countdown ends; a second START after 16 steps
 * closes it. While the menu is open, the soft reset combo closes it and releases the fixed slots, and button 0x10 with
 * a valid slotId requests a change to that value slot. */
void x3_gameLoopStartMenuUpdate(void) {
    u16 held;
    u16 pressed;

    held = x3_PadData[0].held;
    gGameLoopRuntime.loopFlags &= ~LOOP_FLAG_STEP_FRAME;
    pressed = x3_PadData[0].pressed;
    if (gGameLoopRuntime.frameCountdown > 0) {
        gGameLoopRuntime.frameCountdown--;
        return;
    }
    if (!(gGameLoopRuntime.loopFlags & LOOP_FLAG_BUSY) && !(held & 0x100) && (pressed & PAD_START)) {
        if (!(gGameLoopRuntime.loopFlags & LOOP_FLAG_START_MENU_OPEN)) {
            gGameLoopRuntime.loopFlags |= LOOP_FLAG_START_MENU_OPEN;
            gGameLoopRuntime.stepCount = 0;
            x3_xglFontSelectFinalCallback(gGameLoopRuntime.nextPlaceNumber > 0);
            x3_slotSetAllPaused(1);
            x3_xglClockSampleDayTime();
            x3_musicQueuePause();
            x3_soundDriverSetOutputMode(1);
            x3_soundSlotSetLevelIfStill(1, 1);
            x3_seVoiceStartDefault(0x1A);
            return;
        }
        if (gGameLoopRuntime.stepCount < 16) {
            return;
        }
        gGameLoopRuntime.loopFlags &= ~LOOP_FLAG_START_MENU_OPEN;
        x3_gameClearRuntimeFlag();
        x3_slotSetAllPaused(0);
        x3_xglClockShiftStartTime();
        x3_musicQueueResume(16);
        x3_soundDriverSetOutputMode(0);
        x3_soundSlotSetLevelIfStill(1, 0);
        x3_seVoiceStartDefault(0x1A);
        return;
    }
    if (!(gGameLoopRuntime.loopFlags & LOOP_FLAG_START_MENU_OPEN)) {
        return;
    }
    gGameLoopRuntime.stepCount++;
    if (x3_padStartAndSoftResetHeld() != 0) {
        gGameLoopRuntime.loopFlags &= ~LOOP_FLAG_START_MENU_OPEN;
        x3_gameClearRuntimeFlag();
        x3_slotSetAllPaused(0);
        x3_slotReleaseFixedSlots();
        x3_xglClockShiftStartTime();
        x3_musicQueueFadeStop(0);
        x3_soundDriverSetOutputMode(0);
        x3_gameAbortRequest();
        return;
    }
    if (!(pressed & 0x10)) {
        return;
    }
    if (gGameLoopRuntime.nextPlaceNumber <= 0) {
        return;
    }
    gGameLoopRuntime.loopFlags &= ~(LOOP_FLAG_START_MENU_OPEN | LOOP_FLAG_RUN_SCRIPTS);
    x3_gameClearRuntimeFlag();
    x3_slotSetAllPaused(0);
    x3_slotReleaseSlot1();
    x3_xglClockShiftStartTime();
    x3_musicQueueResume(32);
    x3_soundDriverSetOutputMode(0);
    x3_seVoiceStartDefault(2);
    x3_placeChangeRequest(gGameLoopRuntime.nextPlaceNumber, gGameLoopRuntime.nextEntryMarker);
}

void x3_poolBlockWalkReport(void);
void x3_debugMenuLoop(void);
s32 x3_battleAlwaysEnabled(void);
void x3_cycleStepIdle(void);

/* Debug pad combos: 0x100 with pressed 1 walks the pool block report; 4 with 0x400 toggles subFlags bit 1; 1 with 0x200
 * opens the debug menu and with 0x400 calls battleAlwaysEnabled. While subFlags bit 1 is set, cycleStepIdle runs every
 * frame. */
void x3_gameLoopDebugPadUpdate(void) {
    s32 held;
    s32 pressed;

    pressed = x3_PadData[0].pressed;
    held = x3_PadData[0].held;
    if (held & 0x100) {
        if (pressed & 1) {
            x3_poolBlockWalkReport();
        }
    }
    if (held & 4) {
        if (pressed & 0x400) {
            gGameLoopRuntime.subFlags ^= 2;
        }
    }
    if (held & 1) {
        if (pressed & 0x200) {
            x3_debugMenuLoop();
        }
        if ((pressed & 0x400) && x3_gameLoopOverlayIsCurrent(2, "battleAlwaysEnabled")) {
            x3_battleAlwaysEnabled();
        }
    }
    if (gGameLoopRuntime.subFlags & 2) {
        x3_cycleStepIdle();
    }
}

/* The work buffer of a sound source is a place in the pool (the original passed its address as a word). */
void *x3_soundWorkSource(s32 source, void *buffer, s32 size);
s32 x3_soundWorkBufferSize(s32);
s32 x3_soundWorkSourcesInit(void);

/* Sets up the four sound work sources: clears them, finds or allocates the 0x100000 byte pool block tagged 0xCF800000,
 * and splits it between source 0 (size of buffer 7) and source 1 (size of buffer 8). Returns 0 when the allocation
 * fails. */
s32 x3_soundWorkSourcesInit(void) {
    s32 workSourceIndex;
    u8 *workBufferAddress;
    s32 firstSourceSize;

    workSourceIndex = 0;
    do {
        x3_soundWorkSource(workSourceIndex, 0, 0);
        workSourceIndex += 1;
    } while (workSourceIndex < 4);
    workBufferAddress = (u8 *)x3_poolBlockFindByTag(0, 1, 0xCF800000, -1);
    if (workBufferAddress == 0) {
        workBufferAddress = (u8 *)x3_poolBlockAlloc(0x100000);
        if (workBufferAddress == 0) {
            return 0;
        }
        x3_poolBlockTagWordSet(workBufferAddress, 1, 0xCF800000);
    }
    firstSourceSize = x3_soundWorkBufferSize(7);
    x3_soundWorkSource(0, workBufferAddress, firstSourceSize);
    workBufferAddress += firstSourceSize;
    x3_soundWorkSource(1, workBufferAddress, x3_soundWorkBufferSize(8));
    return 1;
}

typedef signed char s8;

s32 x3_soundSlotStatus(s32);
void x3_xglSleep(void);

/* Resets the sound slots, waits until slots 0 and 1 report status 0, then clears work sources 0 to 3. Always returns 1.
 */
s32 x3_soundWaitAndInitSlots(void) {
    s32 soundSlotIndex;
    s32 workSourceCount;
    s32 statusOrSource; /* kept shared: slot status in the first loop, work source in the second */

    soundSlotIndex = 0;
    x3_soundSlotsReset();
    do {
        /* PORT: treat an unopened slot (-1) or stream error (6) as idle so the loop cannot deadlock. */
        while ((statusOrSource = x3_soundSlotStatus(soundSlotIndex)) > 0 && statusOrSource != 6) {
            x3_xglSleep();
        }
        soundSlotIndex += 1;
    } while (soundSlotIndex < 2);
    workSourceCount = 0;
    statusOrSource = 0;
    do {
        workSourceCount += 1;
        x3_soundWorkSource(statusOrSource, 0, 0);
        statusOrSource = workSourceCount;
    } while (workSourceCount < 4);
    return 1;
}

RgDispModel *x3_RgDispModelFindByActor(XenoActor *actor);

/* Preloads the place behind the nearest exit: when loop flag 0x400000 is clear, finds the player unit, takes the jump
 * point nearest its position and loads the place it leads to with gameIdFileLoad (mode 1). */
void x3_jumpPointPreload(void) {
    RgDispModel *playerUnit;
    JumpPoint *jumpPoint;

    if (!(gGameLoopRuntime.loopFlags & 0x400000)) {
        playerUnit = x3_RgDispModelFindByKey(0);
        if (playerUnit != 0) {
            jumpPoint = x3_jumpPointNearest(&playerUnit->position);
            if (jumpPoint != 0) {
                x3_gameIdFileLoad(jumpPoint->destinationPlace, 1);
            }
        }
    }
}

/* Leaves the place by an exit. Standing on a ground kind whose high bits are not 0x100 clears subFlags bit 0x10.
 * Otherwise the jump point of the exit (kind low byte + 1) is looked up: none found sets subFlags bit 0x10, one found
 * clears it and requests the place change to it. The ground kind is the kind of the triangle under the actor, in its
 * collision object. */
void x3_playerExitTriangleCheck(void) {
    RgDispModel *playerUnit;
    JumpPoint *jumpPoint;
    s32 groundKind;
    s32 currentSubFlags;

    playerUnit = x3_RgDispModelFindByKey(0);
    if (playerUnit == 0) {
        return;
    }
    groundKind = playerUnit->actor->collision[0].kind;
    if ((groundKind & ~0xFF) != 0x100) {
        gGameLoopRuntime.subFlags &= ~0x10;
        return;
    }
    jumpPoint = x3_jumpPointFind((groundKind & 0xFF) + 1);
    if (jumpPoint == 0) {
        currentSubFlags = gGameLoopRuntime.subFlags;
        if ((currentSubFlags & 0x10) == 0) {
            gGameLoopRuntime.subFlags = currentSubFlags | 0x10;
        }
    } else {
        gGameLoopRuntime.subFlags &= ~0x10;
        x3_placeChangeRequest(jumpPoint->destinationPlace, jumpPoint->destinationEntry);
        return;
    }
}

/* The kind bit of the enemy units of the field (RgDispModel.spawnKind). */
#define GAME_LOOP_ENEMY_UNIT_KIND 4

/* Enemy contact test: returns 1 when the player unit exists without flag 0x200 (blinking) and the unit of the actor it
 * touched is an enemy, otherwise 0. */
s32 x3_playerEnemyContact(void) {
    RgDispModel *playerUnit;
    RgDispModel *contactUnit;

    if (x3_cheat_no_encounters()) {
        return 0;
    }
    playerUnit = x3_RgDispModelFindByKey(0);
    if (playerUnit == 0) {
        return 0;
    }
    if (playerUnit->modelFlags & 0x200) {
        return 0;
    }
    contactUnit = x3_RgDispModelFindByActor(x3_gameScenePlayerProbe(playerUnit)->entry);
    if (contactUnit == 0) {
        return 0;
    }
    return contactUnit->spawnKind == GAME_LOOP_ENEMY_UNIT_KIND;
}

/* Returns 1 when START was pressed this frame while the soft reset combination (PAD_SOFT_RESET_HELD) is held, otherwise
 * 0. */
s32 x3_padStartAndSoftResetHeld(void) {
    unsigned short pressed;
    unsigned short held;

    pressed = x3_PadData[0].pressed;
    held = x3_PadData[0].held;
    if (pressed & PAD_START) {
        if ((held & PAD_SOFT_RESET_HELD) == PAD_SOFT_RESET_HELD) {
            return 1;
        }
    }
    return 0;
}

/* The effect of the warning. */
#define WARNING_EFFECT_KEY 0x10064024

void x3_sefRequestInitPlaced(SefSpawnRequest *request);
void x3_sefEffectHandleRelease(struct SefEffectObject *effectObject);
s32 x3_fieldAiWarningOn(void);

/* Keeps the warning effect in step with fieldAiWarningOn(): spawns it when the bit is set and no handle is held,
 * releases the handle when the bit is clear. The request was a block of 32 words on the stack with the key in word
 * 11; it is the request type now. */
void x3_warningEffectUpdate(void) {
    SefSpawnRequest effectSetup;

    if (x3_fieldAiWarningOn() != 0) {
        gGameLoopRuntime.loopFlags |= LOOP_FLAG_WARNING_EFFECT;
    } else {
        gGameLoopRuntime.loopFlags &= ~LOOP_FLAG_WARNING_EFFECT;
    }
    if (gGameLoopRuntime.loopFlags & LOOP_FLAG_WARNING_EFFECT) {
        if (gGameLoopRuntime.effectHandle == 0) {
            x3_sefRequestInitPlaced(&effectSetup);
            effectSetup.effectKey = WARNING_EFFECT_KEY;
            gGameLoopRuntime.effectHandle = x3_sefSpawnEffectFromRequest(&effectSetup);
        }
    } else if (gGameLoopRuntime.effectHandle != 0) {
        x3_sefEffectHandleRelease(gGameLoopRuntime.effectHandle);
        gGameLoopRuntime.effectHandle = 0;
    }
}

/* Releases the warning effect handle, if one is held, and clears LOOP_FLAG_WARNING_EFFECT. */
void x3_warningEffectRelease(void) {
    struct SefEffectObject *effectHandle;

    effectHandle = gGameLoopRuntime.effectHandle;
    gGameLoopRuntime.loopFlags &= ~LOOP_FLAG_WARNING_EFFECT;
    if (effectHandle != 0) {
        x3_sefEffectHandleRelease(effectHandle);
        gGameLoopRuntime.effectHandle = 0;
    }
}

extern u16 x3_gReplayRequest[];

/* Requests a place change unless one is pending: the current place moves to the previous fields, the new place and
 * entry are stored and LOOP_FLAG_SLOT_CHANGE_PENDING is set. The change runs through gameRoutineReplace with
 * gameSceneEndShutdown when boot mode 2 leaves its end place, otherwise with gameSceneEndEnvironment. */
void x3_placeChangeRequest(s16 slotId, s16 slotIndex) {
    GameLoopBlock *loopRuntime;
    s32 loopFlags;
    s32 newFlags;

    loopRuntime = &gGameLoopRuntime;
    loopFlags = loopRuntime->loopFlags;
    if (loopFlags & LOOP_FLAG_SLOT_CHANGE_PENDING) {
        return;
    }
    newFlags = (loopFlags | LOOP_FLAG_SLOT_CHANGE_PENDING) & ~LOOP_FLAG_MUSIC_FADE;
    loopRuntime->previousPlaceNumber = loopRuntime->placeNumber;
    loopRuntime->previousEntryMarker = loopRuntime->entryMarker;
    loopRuntime->placeNumber = slotId;
    loopRuntime->entryMarker = slotIndex;
    loopRuntime->loopFlags = newFlags;
    if (newFlags & LOOP_FLAG_KEEP_PICTURE) {
        loopRuntime->loopFlags = newFlags & ~LOOP_FLAG_KEEP_PICTURE;
        x3_xglRenderClearFrame();
    }
    if (x3_gGameBootMode == 2 && loopRuntime->previousPlaceNumber == (s16)x3_gReplayRequest[2]) {
        x3_gameRoutineReplace(x3_gameSceneEndShutdown, 0);
        return;
    }
    x3_gameRoutineReplace(x3_gameSceneEndEnvironment, 1);
}

/* Position variant of the place change request (placeChangeRequest): stores the position vector as the entry position,
 * sets the pending flags and starts the change with gameSceneEndEnvironment. */
void x3_placeChangeToPosition(s16 slotId, DoublewordVector4 *position) {
    GameLoopBlock *loopRuntime;
    s32 currentFlags;
    unsigned short previousSlotId;
    unsigned short previousSlotIndex;

    loopRuntime = &gGameLoopRuntime;
    currentFlags = loopRuntime->loopFlags;
    if (currentFlags & LOOP_FLAG_SLOT_CHANGE_PENDING) {
        return;
    }
    previousSlotId = loopRuntime->placeNumber;
    previousSlotIndex = loopRuntime->entryMarker;
    loopRuntime->previousPlaceNumber = previousSlotId;
    loopRuntime->loopFlags = (currentFlags | LOOP_FLAG_ENTRY_POSITION | LOOP_FLAG_SLOT_CHANGE_PENDING) &
                             ~LOOP_FLAG_MUSIC_FADE;
    loopRuntime->previousEntryMarker = previousSlotIndex;
    loopRuntime->placeNumber = slotId;
    loopRuntime->entryMarker = 0xFFFF;
    loopRuntime->entryPosition[0] = position->vector.x;
    loopRuntime->entryPosition[1] = position->vector.y;
    loopRuntime->entryPosition[2] = position->vector.z;
    loopRuntime->entryPosition[3] = position->vector.w;
    x3_gameRoutineReplace(x3_gameSceneEndEnvironment, 1);
}

/* Stores a battle request (called by the natives encount and encountBoss); it starts no effect. A positive mode sets
 * LOOP_FLAG_BATTLE_GROUP (the request names its own enemies); an audibleFlag of 0 sets LOOP_FLAG_BATTLE_NO_GAME_OVER (a
 * defeat does not end the game). */
void x3_battleRequestSet(s32 effectMode, s32 first, s32 second, s32 third, s32 audibleFlag) {
    gGameLoopRuntime.loopFlags = (gGameLoopRuntime.loopFlags | 0x10000) & 0xFFFDFF7F;
    if (effectMode > 0) {
        gGameLoopRuntime.loopFlags |= LOOP_FLAG_BATTLE_GROUP;
    }
    if (audibleFlag == 0) {
        gGameLoopRuntime.loopFlags |= LOOP_FLAG_BATTLE_NO_GAME_OVER;
    }
    gGameLoopRuntime.effectMode = effectMode;
    gGameLoopRuntime.param160 = first;
    gGameLoopRuntime.param164 = second;
    gGameLoopRuntime.param168 = third;
}

/* Sets LOOP_FLAG_ABORT, the abort flag: the place shuts down and the session ends. */
void x3_gameAbortRequest(void) {
    gGameLoopRuntime.loopFlags |= LOOP_FLAG_ABORT;
}

/* The original called functions of the battle overlay (and of the minigame overlay) at their fixed addresses, which
 * was right only while that overlay was loaded. The port calls them by name and checks first that the overlay is the
 * current one. The battle overlay is current for the whole session, so the check fails only when the port's own
 * overlay switch is wrong, and then the call is left out with a report. */
int x3_gameLoopOverlayIsCurrent(int overlay, const char *function) {
    static int reported;

    if (x3_overlay_current() == overlay) {
        return 1;
    }
    if (!reported) {
        reported = 1;
        zlog_write(zlog_channel("x3.overlay"), ZLOG_WARN, "%s of overlay %d called while overlay %d is loaded", function,
                   overlay, x3_overlay_current());
    }
    return 0;
}

s32 x3_streamInstallPoll(s32);
s32 x3_gameLoopLoadFirstStream(s32);
void x3_sceneSetupPair(void);
void x3_minigameMainLoop(void);
void x3_xglCdLoadOverlay(int overlay);

/* Runs the minigame: loads overlay 4 and calls its main loop, loads overlay 2 back, clears the render frame, selects
 * song 0, re-initialises the sound work sources, puts the field's sound streams back and resets the battle scene
 * script and the sound slot table (sceneSetupPair of the battle overlay). */
void x3_minigameRun(void) {
    x3_xglCdLoadOverlay(4);
    if (x3_gameLoopOverlayIsCurrent(4, "minigameMainLoop")) {
        x3_minigameMainLoop();
    }
    x3_xglCdLoadOverlay(2);
    x3_xglRenderClearFrame();
    x3_soundLayoutModeSelect(0);
    x3_soundWorkSourcesInit();
    x3_streamInstallPoll(1);
    x3_gameLoopLoadFirstStream(1);
    if (x3_gameLoopOverlayIsCurrent(2, "sceneSetupPair")) {
        x3_sceneSetupPair();
    }
}

void x3_xglCdReadQueueClear(void);
void x3_xcLoadTablesReset(void);
void x3_clearSaveTables(void);
void x3_stateBlockClear(void);
void x3_sbNativeOwnersReset(void);
void x3_musicQueueReset(void);
void x3_soundCueResetAtSystemReset(void);
void x3_xglPadSetDefaults(void);
void x3_xglRenderClearDepth(void);
void x3_xglRenderLockClear(void);
void x3_xglPacketSetSendMode(s32 mode);
void x3_Vibration_Stop(void);
void x3_sefResetEffectSystem(void);
void x3_partyCostumesReset(void);
void x3_battleInit(void);
void x3_battleSendCommandAndWait(void);
void x3_systemMessageTableEnable(void);

/* Clears the render frame and the render lock, then starts the debug stage menu with gameEnterPadRepeatState. */
static inline void clearRenderThenSlotSet(void) {
    x3_xglRenderClearFrame();
    x3_xglRenderLockClear();
    x3_gameRoutineReplace(x3_gameEnterPadRepeatState, 0);
}

/* Full runtime reset at boot or reset: re-initialises the pool, CD queue, tables, sound, pad, render and effect
 * systems, zeroes the game loop block, then starts the state chosen by gGameBootMode (0 default, 1 saved placement, 2
 * restored state, -1 and -2 clear the render and set the pad repeat slot). The pool lies in upper memory, where the
 * original placed it. */
void x3_gameRuntimeFullReset(GameRoutineFrame *frame) {
    GameLoopBlock *loopRuntime;

    (void)frame;
    x3_poolInit(x3_memUpperAt(X3_UPPER_POOL), X3_MEM_UPPER_SIZE);
    x3_xglCdReadQueueClear();
    x3_xcLoadTablesReset();
    x3_memoryBanksReserve(1);
    x3_soundWorkSourcesInit();
    x3_residentFileRequest();
    loopRuntime = &gGameLoopRuntime;
    memset(loopRuntime, 0, sizeof(*loopRuntime));
    loopRuntime->colorBlue = 0;
    loopRuntime->colorGreen = 0;
    loopRuntime->unk_017 = 0x80;
    loopRuntime->colorRed = 0;
    loopRuntime->musicKey = 0;
    x3_clearSaveTables();
    x3_mapUnitTableClear();
    x3_stateBlockClear();
    x3_sbNativeOwnersReset();
    x3_gameLoopResetRpcState();
    x3_musicQueueReset();
    x3_soundCueResetAtSystemReset();
    x3_xglPadSetDefaults();
    x3_soundLayoutModeSelect(0);
    x3_xglRenderClearDepth();
    x3_xglRenderLockClear();
    x3_xglPacketSetSendMode(0);
    x3_Vibration_Stop();
    x3_sefResetEffectSystem();
    x3_partyCostumesReset();
    if (x3_gameLoopOverlayIsCurrent(2, "battleInit")) {
        x3_battleInit();
        x3_battleSendCommandAndWait();
    }
    x3_menuAtlasLoadForStoryProgress(1);
    x3_systemMessageTableEnable();
    loopRuntime->displayFlags = 0;
    loopRuntime->loopFlags |= LOOP_FLAG_FRAME_ENABLED;
    loopRuntime->subFlags |= 0x10010000;
    x3_poolBlockWalkReport();
    switch (x3_gGameBootMode) {
    case 0:
    default: x3_gameRoutineReplace(x3_gameStartDefaultMap, 0); return;
    case 1: x3_gameRoutineReplace(x3_gameStartSavedPlacement, 0); return;
    case 2: x3_gameRoutineReplace(x3_gameStartRequestedMap, 0); return;
    case -2:
    case -1: clearRenderThenSlotSet(); return;
    }
}

s16 x3_gPreviousPlaceNumbers[] = {0, 0};
GameLoopBlock x3_gGameLoopRuntimeStorage;
