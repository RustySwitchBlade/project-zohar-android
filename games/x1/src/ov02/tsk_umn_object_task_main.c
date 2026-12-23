/*
 * OV02 original TU 5: 0x00a023a8..0x00a02d68 (7 functions)
 */
#include "main/step_loop.h"
#include "common.h"
#include "shared.h"
#include "main/e_battle_win_open.h"
#include "main/end_print.h"
#include "main/game.h"
#include "main/game_snap_shot.h"
#include "main/look_at_player.h"
#include "main/menu_model.h"
#include "main/menu_pages_draw.h"
#include "main/res_get_path.h"
#include "main/vibration.h"
#include "main/party.h"
#include "main/xgl_cd.h"
#include "main/xgl_light.h"
#include "main/xgl_render.h"
#include "main/ssd_1.h"
#include "xgl_2.h"
#include "main/xgl_sound.h"
#include "main/xgl_studio.h"
#include "main/xgl_task.h"
#include "main/xgl_thread.h"
#include "ov02/ov02.h"
#include "ov02/task_umn_top_win.h"
#include "ov02/title_game_init.h"
#include "ov02/title_hdd_install.h"
#include "ov02/tsk_umn_object_task_main.h"
#include "ov02/tsk_umn_plugin_pas.h"
#include "ov02/tsk_umn_simulation_pas.h"
#include "ov02/tsk_umn_mail_pas.h"
#include "ov02/tya_uml.h"
#include "ov02/umn_event_text_symbol_check.h"
#include "ov02/umn_guno_data_base_get.h"
#include "ov02/umn_interface2.h"
#include "ov02/umn_procurator.h"
#include "x1_nml.h"
#include "x1_picture.h"
#include "zohar/zr.h"

/*
 * The memory block UmnMain reserves (UmnMemory): MenuModel memory comes first;
 * UmnInit places the cube texture, the cube model, the texture archive and
 * the task area at these offsets.
 */
#define UMN_ARENA_SIZE 0x480000
#define UMN_MODEL_MEMORY_SIZE 0x200000
#define UMN_CUBE_XTX_OFFSET 0x180000
#define UMN_CUBE_LEX_OFFSET 0x190000
#define UMN_TEXTURE_OFFSET 0x1A0000
#define UMN_WORK_OFFSET 0x1E0800
#define UMN_MEMORY_NEXT_OFFSET 0x220800

/* Entries of the two task schedulers (umn_task and task_xmx). */
#define UMN_TASK_COUNT 0x20

/* Sequence slot and volume the Umnmode.SMD plays at. */
#define UMN_SEQUENCE_SLOT 4
#define UMN_SEQUENCE_VOLUME 0x7F

typedef struct UmnLightTable {
    XglLightVector ambient;
    XglLightVector parallel[3];
    XglLightVector direction[3];
} UmnLightTable;

extern unsigned char *x1_MenuModelWorkTop;
extern void x1_xglRenderClearDepth(void);
extern void x1_GameCFSoundMenuPurge(int flag);
extern void x1_GameCFSoundMenuReload(void);
extern const UmnLightTable x1_objectLightTable;
extern XglTaskScheduler *x1_MenuModelTask;
/* Each says whether the task its file runs can be drawn on a draw run (main/step_loop.h). */
int x1_UmnTopMenuDrawable(void);
int x1_UmnBgCubeDrawable(void);
int x1_UmnPluginDrawable(void);
int x1_UmnSimulationDrawable(void);
int x1_UmnDataBaseDrawable(void);
int x1_UmnMailDrawable(void);

/*
 * The frame copies of the original: endPrintDirectFrameCopy copied one picture buffer to
 * another, given by their bases (the fields width, height and flip_base of sRender name the
 * three buffers). The umn copies the picture that was shown last into the draw buffer and
 * then into the flip buffer, which DrawUmnInterface2 fades out over the first frames. The
 * port's endPrintDirectFrameCopy captures the picture drawn so far for a copy into the flip
 * buffer (main/end_print.c).
 */
static void UmnFrameCopy(int source_base, int destination_base) {
    x1_endPrintDirectFrameCopy(0, source_base, destination_base);
}

/*
 * Task callback for a UMN object task: runs its worker while the task is initializing
 * or running, and removes the task once it has ended. The mode UMN_MODE_NONE ends it.
 */
int x1_tskUmnObjectTaskMain(XglTaskPrefix *base) {
    UmnObjectTask *task = (UmnObjectTask *)base;
    UmnObjectTaskWorker worker = task->worker;

    /* A draw run (main/step_loop.h) draws the tasks that run: it starts and ends none and
     * checks no mode. */
    if (x1_StepDrawRun) {
        if (task->state == UMN_TASK_RUN)
            worker(task, task->data);
        return 0;
    }
    if (x1_UmnWork.mode == UMN_MODE_NONE)
        task->state = UMN_TASK_END;

    switch (task->state) {
    case UMN_TASK_INIT:
        worker(task, task->data);
        task->state = UMN_TASK_RUN;
        /* fall through */
    case UMN_TASK_RUN: worker(task, task->data); break;
    case UMN_TASK_END: x1_xglTaskWaitRemove(base); break;
    }
    return 0;
}

/* Adds an object task with the given worker and data to the UMN scheduler. */
void x1_UmnObjectTaskCreate(UmnObjectTaskWorker worker, void *data) {
    XglTaskScheduler *scheduler = x1_umn_task;
    UmnObjectTask *task =
        (UmnObjectTask *)x1_xglTaskEntryNext(scheduler, x1_tskUmnObjectTaskMain, scheduler != 0 ? scheduler->active_tail : 0);
    int i;

    task->state = UMN_TASK_INIT;
    task->worker = worker;
    task->data = data;
    for (i = UMN_TASK_CLEAR_COUNT - 1; i >= 0; --i)
        task->zeroedOnCreate[i] = 0;
}

/* Clears the section state rows, then sets the top-level mode and resets the tab state. */
void x1_UmnChangeTopLevel(int level) {
    /* The original cleared the seven quadwords from +0x10 to the end of the record. */
    memset(&x1_UmnWork.wait_or_moving, 0, sizeof(UmnWorkData) - offsetof(UmnWorkData, wait_or_moving));

    x1_UmnWork.mode = level;
    x1_UmnWork.tab_state = 0;
    x1_UmnProcuratorSet();
}

/* "data\\endou\\umn\\cube.xtx", "data\\endou\\umn\\cube.lex" and
 * "data\\endou\\umn\\umn00.xtx" filename buffers loaded below. */
static const char bgCubeTexturePath[24] = "data\\endou\\umn\\cube.xtx";
static const char bgCubeModelPath[24] = "data\\endou\\umn\\cube.lex";
static const char umnTexturePath[32] = "data\\endou\\umn\\umn00.xtx";
static const char umnModeWaveBankPath[32] = "data\\sound\\smd\\Umnmode.SWD";
static const char umnModeSequencePath[32] = "data\\sound\\smd\\Umnmode.SMD";

/*
 * Reads the plugin texts into the work area and the cube and umn textures and the cube model
 * into their fixed buffers. The model library draws the twins of the cube's files and the
 * window toolkit the pictures of the umn texture set, which are registered for the buffers.
 */
static void UmnFirstLoad(void) {
    x1_UmnWorkEnd = x1_UmnTextLoad(x1_UmnWorkEnd, 0);
    x1_xglCdReadFile(bgCubeTexturePath, x1_UmnBgCubeXtx, 0, 1);
    x1_nml_twin_register_file(bgCubeTexturePath, x1_UmnBgCubeXtx);
    x1_xglCdReadFile(bgCubeModelPath, x1_UmnBgCubeLex, 0, 1);
    x1_nml_twin_register_file(bgCubeModelPath, x1_UmnBgCubeLex);
    x1_xglCdReadFile(umnTexturePath, x1_UmnTexAddr, 0, 1);
    x1_picture_set_load(x1_UmnTexAddr, umnTexturePath);
}

/*
 * Initializes the UMN subsystems in order: the sound bank and sequence, the cube and
 * texture buffers, the two task schedulers, then the interface, cube, battle-win,
 * mail and history modules.
 */
static void UmnInit(void) {
    unsigned char *buffer;
    unsigned char *base;
    unsigned char *next;

    x1_endPrintInit();
    x1_GameCFSoundMenuPurge(1);
    x1_UmnSimulationNo = 0;
    x1_xglRenderClearDepth();

    buffer = x1_UmnWorkAlign(x1_UmnMemory);
    x1_xglCdReadFile(umnModeWaveBankPath, buffer, 0, 1);
    x1_xglSoundSendSwd(buffer, -5);
    while (x1_SsdSpuDmaCompleted(0))
        ;

    x1_xglCdReadFile(umnModeSequencePath, buffer, 0, 1);
    x1_xglSoundSendSmd2(buffer, UMN_SEQUENCE_SLOT);
    x1_xglSoundSequenceNormal2(UMN_SEQUENCE_SLOT, UMN_SEQUENCE_VOLUME);
    x1_xglFSrand(0.12345679f);
    x1_tyaUmlDispInit();
    x1_tyaUmlDispInit2(x1_UmnMemory);

    base = x1_UmnMemory;
    x1_UmnBgCubeXtx = base + UMN_CUBE_XTX_OFFSET;
    x1_UmnBgCubeLex = base + UMN_CUBE_LEX_OFFSET;
    x1_UmnTexAddr = base + UMN_TEXTURE_OFFSET;
    x1_UmnWorkEndTop = base + UMN_WORK_OFFSET;
    x1_UmnMemory = base + UMN_MEMORY_NEXT_OFFSET;
    x1_UmnWorkEnd = x1_UmnWorkEndTop;
    x1_umn_task = (XglTaskScheduler *)x1_UmnWorkEndTop;
    x1_UmnWorkEnd = x1_xglTaskInitial(x1_UmnWorkEndTop, UMN_TASK_COUNT, 0);

    x1_task_xmx = (XglTaskScheduler *)x1_UmnWorkEnd;
    x1_UmnWorkEnd = x1_xglTaskInitial(x1_UmnWorkEnd, UMN_TASK_COUNT, 0);
    x1_UmnWorkEnd = x1_UmnInterface2Init(x1_UmnWorkEnd);
    x1_UmnWorkEnd = x1_UmnBgCubeInit(x1_UmnWorkEnd);
    x1_UmnWorkEnd = x1_eBattleWinInit2(x1_UmnWorkEnd);
    x1_UmnWorkEnd = x1_UmnMailHeaderCreate(x1_UmnWorkEnd);
    next = x1_UmnHistoryTreeLoad(x1_UmnWorkEnd);

    x1_UmnEventTextMakeWork = next;
    x1_UmnWorkEnd = next + UMN_EVENT_TEXT_BUFFER_SIZE;
}

/* 1 when the umn scheduler has tasks and every one of them runs: none starts or ends in a
 * draw run (main/step_loop.h). */
static int UmnTasksRunning(void) {
    const XglTaskPrefix *task;
    int found = 0;

    if (x1_umn_task == 0) {
        return 0;
    }
    for (task = x1_umn_task->active_head; task != 0; task = task->next) {
        if (task->callback != x1_tskUmnObjectTaskMain || ((const UmnObjectTask *)task)->state != UMN_TASK_RUN) {
            return 0;
        }
        found = 1;
    }
    return found;
}

/*
 * Whether the screen can draw on a frame without a pass (main/step_loop.h): every screen of
 * the terminal, with its tasks and the background cube running, and no menu model that
 * cannot be drawn. Each screen says which of its own states it can draw.
 */
static int UmnDrawable(void) {
    int screen;

    if (x1_UmnSimulationNo != 0 || x1_UmnInterface2 == 0 || !x1_UmnBgCubeDrawable()) {
        return 0;
    }
    switch (x1_UmnWork.mode) {
    case UMN_MODE_TOP_MENU: screen = x1_UmnTopMenuDrawable(); break;
    case UMN_MODE_MAIL: screen = UmnTasksRunning() && x1_UmnMailDrawable(); break;
    case UMN_MODE_DATA_BASE: screen = UmnTasksRunning() && x1_UmnDataBaseDrawable(); break;
    case UMN_MODE_SIMULATION: screen = UmnTasksRunning() && x1_UmnSimulationDrawable(); break;
    case UMN_MODE_PLUGIN: screen = UmnTasksRunning() && x1_UmnPluginDrawable(); break;
    default: screen = 0; break;
    }
    return screen && x1_MenuTasksDrawable();
}

/*
 * Top-level UMN loop: runs the current mode each frame until the mode is cleared, then
 * tears the menu models down.
 */
void x1_UmnMain(void) {
    X1StepPass umnPass = X1_STEP_PASS_INIT;

    UmnFrameCopy(x1_sRender.width << 5, x1_sRender.height << 5);
    x1_xglSleep();

    UmnFrameCopy(x1_sRender.height << 5, x1_sRender.flip_base << 5);

    x1_UmnMemory = x1_MenuModelWorkTop;
    memset(x1_UmnMemory, 0, UMN_ARENA_SIZE);

    UmnInit();
    x1_MenuLoadInit();
    x1_MenuModelMemoryInit(x1_UmnMemory, UMN_MODEL_MEMORY_SIZE);
    x1_MenuModelMemorySet(0);

    x1_UmnModelUkn = 0;
    x1_UmnModelSon = 0;
    x1_UmnChangeTopLevel(UMN_MODE_TOP_MENU);
    UmnFirstLoad();

    /* Per frame: run the current mode, then update the UI, the tasks and the menu model. One
     * pass per logic frame, run at once for a press (main/step_loop.h). A screen that draws
     * without its logic runs on the frames between passes as a draw run. */
    for (;;) {
        int run = x1_StepPassBegin(&umnPass);

        x1_StepPassDrawable(&umnPass, UmnDrawable());
        if (!run && !x1_StepDrawRun) {
            x1_StepPassEnd(&umnPass);
            continue;
        }
        if (run)
            x1_GameSnapShotCheck();
        if (x1_StepDrawRun) {
            /* The screens that UmnDrawable accepts. */
            switch (x1_UmnWork.mode) {
            case UMN_MODE_TOP_MENU: x1_UmnTopMenu(); break;
            case UMN_MODE_MAIL: x1_UmnMail(0); break;
            case UMN_MODE_DATA_BASE: x1_UmnDataBase(); break;
            case UMN_MODE_SIMULATION: (void)x1_UmnSimulation(); break;
            case UMN_MODE_PLUGIN: x1_UmnPlugin(); break;
            default: break;
            }
        } else {
            switch (x1_UmnWork.mode) {
            case UMN_MODE_TOP_MENU: x1_UmnTopMenu(); break;
            case UMN_MODE_MAIL: x1_UmnMail(0); break;
            case UMN_MODE_DATA_BASE: x1_UmnDataBase(); break;
            case UMN_MODE_SIMULATION: x1_UmnSimulation(); break;
            case UMN_MODE_PLUGIN: x1_UmnPlugin(); break;
            default: x1_UmnChangeTopLevel(UMN_MODE_TOP_MENU); break;
            }
        }

        x1_endPrintExtFunc(0, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
        x1_UmnInterface2Main();
        x1_xglTaskExecute(x1_task_xmx);
        if (x1_StepDrawRun) {
            /* The menu models enter their actors again with the pose of the last pass. Their
             * loader, which a pass runs with them, has no part in a draw run. */
            x1_xglTaskExecute(x1_MenuModelTask);
        } else {
            x1_MenuModelMain();
        }
        x1_xglTaskExecute(x1_umn_task);
        x1_StepPassEnd(&umnPass);

        if (x1_UmnWork.mode != UMN_MODE_NONE) {
            if (x1_UmnSimulationNo == 0)
                continue;
            x1_UmnWork.mode = UMN_MODE_NONE;
        }
        break;
    }
    x1_StepPassLeave(&umnPass);
    x1_tyaUmlDispCacheClear();

    /* Tear down: copy the last frame, run the remaining tasks and break every menu model. */
    UmnFrameCopy(x1_sRender.width << 5, x1_sRender.height << 5);
    x1_xglTaskExecute(x1_task_xmx);
    x1_xglTaskExecute(x1_umn_task);
    x1_MenuModelAllBreak();
    x1_xglSleep();
    x1_GameCFSoundMenuReload();
}

/*
 * Runs the UMN mail screen for menuId as its own entry: sets up lights and memory, waits
 * for the menu model to become active, runs the mail loop while the mode stays on mail,
 * then restores the game state.
 */
void x1_UmnMain2(int menuId) {
    StudioLight *light;
    UmnLightTable lights;
    unsigned char *arena;

    UmnFrameCopy(x1_sRender.width << 5, x1_sRender.height << 5);
    x1_xglSleep();
    UmnFrameCopy(x1_sRender.height << 5, x1_sRender.flip_base << 5);

    /* Save the game state and enter UMN. */
    x1_GameLoopState.flags |= GAME_FLAG_UMN;
    x1_MenuCfTaikiPush();
    x1_MenuGameDataPush();
    x1_GameCFSoundMenuPurge(0);
    x1_MenuLoadInit();
    x1_xglStudioChange(0);
    /* Set the studio lights from objectLightTable. */
    light = x1_xglStudioGetLight2();
    lights = x1_objectLightTable;
    x1_xglLightIntensityAmbient(light, &lights.ambient.quadword);
    x1_xglLightIntensityParallel(light, 0, &lights.parallel[0].quadword);
    x1_xglLightDirection(light, 0, &lights.direction[0].value);
    x1_xglLightIntensityParallel(light, 1, &lights.parallel[1].quadword);
    x1_xglLightDirection(light, 1, &lights.direction[1].value);
    x1_xglLightIntensityParallel(light, 2, &lights.parallel[2].quadword);
    x1_xglLightDirection(light, 2, &lights.direction[2].value);

    x1_UmnMemory = x1_GameResourceWorkAlloc(UMN_ARENA_SIZE);
    arena = x1_UmnMemory;
    memset(x1_UmnMemory, 0, UMN_ARENA_SIZE);

    UmnInit();
    x1_MenuLoadInit();
    x1_UmnWorkEnd = x1_MenuModelInit(x1_UmnWorkEnd);
    x1_MenuModelMemoryInit(x1_UmnMemory, UMN_MODEL_MEMORY_SIZE);
    x1_MenuModelMemorySet(0);

    x1_UmnModelUkn = 0;
    x1_UmnModelSon = 0;
    x1_UmnChangeTopLevel(UMN_MODE_MAIL);
    UmnFirstLoad();
    x1_MenuFontLoad(1, 0);
    x1_WindowTexLoad(0, 1);
    x1_WindowTexLoad(0, 2);

    /* Wait for the menu model to become active, updating the UI each frame. */
    {
        X1StepPass waitPass = X1_STEP_PASS_INIT;

        for (;;) {
            int run = x1_StepPassBegin(&waitPass);

            /* The frames between passes draw the interface's fade and the models as the last
             * pass left them while no model unit ends or closes a sub window. */
            x1_StepPassDrawable(&waitPass, x1_MenuModelTask != 0 && x1_MenuTasksDrawable());
            if (!run && !x1_StepDrawRun) {
                x1_StepPassEnd(&waitPass);
                continue;
            }
            if (run && x1_UmnModelUkn != 0 && x1_UmnModelUkn->active != 0) {
                break;
            }
            x1_UmnInterface2Main();
            if (x1_StepDrawRun) {
                x1_xglTaskExecute(x1_MenuModelTask);
            } else {
                x1_MenuModelMain();
            }
            x1_StepPassEnd(&waitPass);
        }
        x1_StepPassLeave(&waitPass);
    }

    if (x1_UmnWork.mode == UMN_MODE_MAIL) {
        X1StepPass mailPass = X1_STEP_PASS_INIT;

        do {
            int run = x1_StepPassBegin(&mailPass);

            x1_StepPassDrawable(&mailPass, UmnDrawable());
            if (!run && !x1_StepDrawRun) {
                x1_StepPassEnd(&mailPass);
                continue;
            }
            if (run) {
                x1_GameSnapShotCheck();
            }
            x1_UmnMail(menuId);
            x1_UmnInterface2Main();
            x1_endPrintExtFunc(0, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
            x1_xglTaskExecute(x1_task_xmx);
            if (x1_StepDrawRun) {
                x1_xglTaskExecute(x1_MenuModelTask);
            } else {
                x1_MenuModelMain();
            }
            x1_xglTaskExecute(x1_umn_task);
            if (!x1_StepDrawRun)
                x1_VibrationEngine();
            x1_StepPassEnd(&mailPass);
        } while (x1_UmnWork.mode == UMN_MODE_MAIL);
        x1_StepPassLeave(&mailPass);
    }

    /* Leave UMN: release UML page/database caches, restore the game state and reload its resources. */
    x1_tyaUmlDispCacheClear();
    x1_MenuLoadCancel();
    UmnFrameCopy(x1_sRender.width << 5, x1_sRender.height << 5);
    x1_xglTaskExecute(x1_task_xmx);
    x1_xglTaskExecute(x1_umn_task);
    x1_MenuModelAllBreak();
    /* The borrowed block goes back to the field: the twins and texture sets registered for
     * the cube, the textures and the models read into it are taken back (MainMenu does the
     * same for the block of the menu). */
    x1_nml_twin_release_range(arena, UMN_ARENA_SIZE);
    x1_picture_set_release_range(arena, UMN_ARENA_SIZE);
    x1_xglSleep();
    x1_MenuCfTaikiPop();
    x1_MenuFontLoad(0, 0);
    x1_WindowTexLoad(0, 0);
    x1_GameResourceWorkReload();
    x1_GameCfPlayerLoadResource(1);
    x1_MenuGameDataPop();
    x1_GameCFSoundMenuReload();
    x1_GameLoopState.flags &= ~GAME_FLAG_UMN;
}

const UmnLightTable x1_objectLightTable = {
    {.value = {0.3f, 0.3f, 0.3f, 1.0f}},
    {{.value = {0.5f, 0.5f, 0.5f, 1.0f}}, {.value = {0.5f, 0.5f, 0.5f, 1.0f}}, {.value = {0.5f, 0.5f, 0.5f, 1.0f}}},
    {{.value = {1.0f, 1.0f, 0.5f, 1.0f}}, {.value = {-1.0f, 1.0f, 0.5f, 1.0f}}, {.value = {0.0f, 1.0f, 0.5f, 1.0f}}},
};
