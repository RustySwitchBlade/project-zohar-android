/*
 * OV02 original TU 11: 0x00a0baf8..0x00a0c488 (4 functions)
 */
#include "common.h"
#include "main/step_loop.h"
#include "shared.h"
#include "main/e_battle_win_open.h"
#include "main/e_message.h"
#include "main/game.h"
#include "main/end_print.h"
#include "main/menu_1.h"
#include "main/menu_top_command_check.h"
/* The menu records of main/menu_top_command_check.c: MenuTopInfoPanel. */
#include "menu_top_command_check.h"
#include "main/party.h"
#include "main/xgl_dma.h"
#include "main/xgl_font.h"
#include "main/xgl_sound.h"
#include "ov02/title_game_init.h"
#include "ov02/title_hdd_install.h"
#include "ov02/tsk_umn_object_task_main.h"
#include "ov02/tsk_umn_simulation_pas.h"
#include "x1_frame.h"
#include "x1_text.h"

/* Entries the scenario list can hold; the list array adds the "end" row and the terminator. */
#define UMN_SIM_LIST_MAX 7
/* Scenario numbers (MenuScenarioNoGet) from which the next simulations are listed, in unlock order. */
#define UMN_SIM_UNLOCK_SCENARIO_1 115 /* unlocks three entries */
#define UMN_SIM_UNLOCK_SCENARIO_2 162
#define UMN_SIM_UNLOCK_SCENARIO_3 301
#define UMN_SIM_UNLOCK_SCENARIO_4 345
#define UMN_SIM_UNLOCK_SCENARIO_5 388

/* tskUmnSimulationList states (UmnSimulationListWork.state). */
enum {
    UMN_SIM_LIST_IDLE = 0,
    UMN_SIM_LIST_WAIT_OPEN = 10,
    UMN_SIM_LIST_SLIDE_IN = 20,
    UMN_SIM_LIST_SELECT = 30,
    UMN_SIM_LIST_SLIDE_OUT = 40
};

typedef struct UmnSimulationPasWork {
    unsigned char unmodeled_00;
    unsigned char state;
    unsigned char unmodeled_02[2];
    int kind;
    WindowDX window;
    EMessageParam message;
    WindowDXRect box;
} UmnSimulationPasWork;

typedef struct UmnSlideTargets {
    short window;
    short message;
} UmnSlideTargets;

/* The prefix of the information text, copied as 10 bytes. */
typedef union UmnInfoName {
    unsigned long long align;
    char text[10];
} UmnInfoName;

/*
 * The information line: "Simulate ", the simulation's name and ".". The original kept a
 * 10-byte buffer at the end of the work block and the longest line (28 bytes with its end)
 * ran on into the unused room before the next block. Here the buffer holds the longest
 * line.
 */
#define UMN_SIM_INFO_TEXT_SIZE 32

typedef struct UmnInfoWork {
    unsigned char mode;
    unsigned char opened;
    unsigned char unmodeled_02[2];
    unsigned char unmodeled_04[4];
    int color;
    WindowDX window;
    MenuTopInfoPanel info; /* drawn by MenuInfoWindow as the window's callback */
    char text_buf[UMN_SIM_INFO_TEXT_SIZE];
} UmnInfoWork;

typedef struct UmnListBody {
    short slide[2]; /* x and y of the window */
    int color;
    WindowSPCursor window;
    MenuListEntry items[UMN_SIM_LIST_MAX + 2];
} UmnListBody;

typedef struct UmnSimulationListWork {
    unsigned char state;
    unsigned char opened;
    unsigned char unmodeled_02[2];
    UmnListBody body;
} UmnSimulationListWork;

extern UmnInfoName x1_simulateInfoName;
extern const char x1_simulationEmptyText[];
static const char *ListText[7];
extern int x1_MenuScenarioNoGet(void);

static int UmnSimulationScriptNoTbl[] = {0x000300EF, 0x00040149, 0x00010333, 0x00010419,
                                         0x0001058B, 0x0001097D, 0x00010B35};
static const char *msg00_0_00A10888 = X1_TEXT_CELL(X1_TEXT_OV02_TSK_UMN_SIMULATION_PAS_MSG00_0_00_A10888);
/* JP: シミュレーション
 * EN: Simulation */
const char x1_simulationDebugLabel[] = "\245\267\245\337\245\345\245\354\241\274\245\267\245\347\245\363";

/*
 * The value a slide field has after the move of this pass. In a loop that draws between passes
 * (main/step_loop.h) the move leaves the field at the value shown, and the conditions of the
 * logic read the value the move reached. The field keeps the value shown. At the original rate
 * this is the field itself.
 */
static short simulationSlideLogical(short *field) {
    short logical = x1_StepShownLogical(field);

    x1_StepShownAgain(field);
    return logical;
}

/* Object task for the simulation window and its message. It opens them in UMN_TASK_INIT and slides them in and out with
 * the tab state. */
void x1_tskUmnSimulationPas(UmnObjectTask *task, void *data) {
    UmnSimulationPasWork *work = data;
    unsigned char simulation_state = x1_UmnWork.mode;

    /* A draw run (main/step_loop.h) draws a running task and starts and ends none. */
    if (x1_StepDrawRun && task->state != UMN_TASK_RUN) {
        return;
    }
    if (!x1_StepDrawRun && simulation_state != UMN_MODE_SIMULATION) {
        task->state = UMN_TASK_END;
    } else {
        switch (task->state) {
        case UMN_TASK_INIT: {
            int window_height = 32;
            unsigned char opening_state = 1;
            int message_x = 0x120;
            int message_y = 0x0b;

            work->kind = 0x00fffff0;
            x1_WindowDXSet(&work->window);
            work->window.x = -0x110;
            work->window.y = 8;
            work->window.style = work->kind;
            work->window.width = 312;
            work->window.height = window_height;
            work->window.state = opening_state;
            x1_frame_anchor_set(ZR_ANCHOR_LEFT);
            x1_WindowDXMain(&work->window);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
            work->window.state = simulation_state;
            x1_eMessageSet(&work->message, msg00_0_00A10888);
            work->message.mode = E_MODE_SHOW_START;
            work->message.x = message_x;
            work->message.y = message_y;
            work->state = opening_state;
            work->message.draw_parameter = work->kind + 2;
            break;
        }

        case UMN_TASK_RUN: {
            UmnSlideTargets targets;
            short *message_target;
            int tab_state = x1_UmnWork.tab_state;

            targets.window = -0x10;
            message_target = &targets.message;
            *message_target = 288;
            if (tab_state < UMN_STEP_ACTIVE + 1) {
                if (tab_state >= UMN_STEP_OPEN) {
                    targets.message = 16;
                } else {
                    targets.window = -312;
                }
            } else {
                targets.window = -312;
            }

            /* Slides the window and message toward their targets, then draws the message inside the window's scissor
             * area. */
            if (work->state != 0) {
                /* The caption slides in from the left edge, with its text and clip. */
                x1_frame_anchor_set(ZR_ANCHOR_LEFT);
                x1_MoveSlide(&work->window.x, &targets.window, 3.0f);
                x1_WindowDXMain(&work->window);
                work->box.x = work->window.x + 3;
                work->box.y = work->window.y + 3;
                work->box.style = work->kind;
                work->box.width = work->window.width - 6;
                work->box.height = work->window.height - 6;
                x1_endPrintExtFunc(work->kind, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_SET, &work->box);

                x1_MoveSlide(&work->message.x, message_target, 3.0f);
                if (work->message.x < 256) {
                    x1_eMessageMain(&work->message);
                }
                x1_endPrintExtFunc(work->kind, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_RESET, 0);
                x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
            }
            break;
        }
        }
    }
}

/* Prints the text of the information bar. The bar spans the picture and its text is laid out from the
 * bar's left end, so the text keeps that edge: a text that crossed the middle would be torn apart by the
 * span. */
/* Object task for the information bar. While a list entry is selected it shows that simulation's name and period text,
 * and it slides in and out with the tab state. */
void x1_tskUmnSimulationInfo(UmnObjectTask *task, void *data) {
    UmnInfoWork *work = data;
    unsigned char simulation_state = x1_UmnWork.mode;

    if (x1_StepDrawRun && task->state != UMN_TASK_RUN) {
        return;
    }
    if (!x1_StepDrawRun && simulation_state != UMN_MODE_SIMULATION) {
        task->state = UMN_TASK_END;
    } else {
        int command = task->state;

        switch (command) {
        case UMN_TASK_INIT: {
            MenuTopInfoPanel *pos;

            work->color = 0x00ff0000;
            __builtin_memcpy(work->text_buf, x1_simulationEmptyText, 1);
            work->opened = 0;
            work->mode = 0;
            x1_WindowDXSet(&work->window);
            work->window.x = -16;
            work->window.state = 0;
            work->window.y = 480;
            work->window.width = 544;
            work->window.height = 54;
            work->window.style = work->color;
            pos = &work->info;
            work->window.close_callback = x1_MenuInfoWindow;
            work->window.close_callback_arg = pos;
            pos->x = 0;
            work->window.state = WINDOWDX_STATE_OPEN;
            work->info.y = 0;
            work->info.text = 0;
            x1_frame_anchor_set(ZR_ANCHOR_SPAN);
            x1_WindowDXMain(&work->window);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
            work->window.state = simulation_state;
            break;
        }

        case UMN_TASK_RUN: {
            short slide_target = 386;
            unsigned char mode = work->mode;

            if (x1_StepDrawRun) {
                /* The text of the last pass stays. */
            } else if (mode != 0 && mode != command) {
                mode = 0;
            } else {
                int tab_state;

                if (mode == 0) {
                    work->mode = command;
                    work->opened = 1;
                }
                tab_state = x1_UmnWork.tab_state;
                if (tab_state < UMN_STEP_ACTIVE + 1) {
                    if (tab_state >= UMN_STEP_OPEN) {
                        if (x1_UmnWork.simulation.list_index >= 0) {
                            __builtin_memcpy(work->text_buf, x1_simulateInfoName.text, sizeof(x1_simulateInfoName.text));
                            strcat(work->text_buf, ListText[x1_UmnWork.simulation.list_index]);
                            strcat(work->text_buf, x1_text(X1_TEXT_OV02_SIMULATION_PERIOD_TEXT));
                        }
                    } else {
                        slide_target = 512;
                    }
                } else {
                    slide_target = 512;
                }
            }
            work->info.text = work->text_buf;
            x1_MoveSlide(&work->window.y, &slide_target, 3.0f);
            /* The information bar crosses the picture and slides in from below. */
            x1_frame_anchor_set(ZR_ANCHOR_SPAN);
            x1_WindowDXMain(&work->window);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
            break;
        }
        }
    }
}
/* Object task for the simulation list window. It fills the items from the unlocked simulations and runs the open,
 * slide, select and close states. */
void x1_tskUmnSimulationList(UmnObjectTask *task, void *data) {
    UmnSimulationListWork *list = data;
    unsigned char simulation_state = x1_UmnWork.mode;

    if (x1_StepDrawRun && task->state != UMN_TASK_RUN) {
        return;
    }
    if (!x1_StepDrawRun && simulation_state != UMN_MODE_SIMULATION) {
        task->state = UMN_TASK_END;
    } else {
        int command = x1_StepDrawRun ? -2 : task->state;

        if (x1_StepDrawRun) {
            x1_StepShownAgain(&list->body.slide[0]);
        }

        switch (command) {
        case UMN_TASK_INIT: {
            int i;
            MenuListEntry *terminator;

            list->body.slide[0] = 528;
            list->body.slide[1] = 112;
            list->body.color = 0x00FFFF00;

            /* One row per listed simulation, followed by an empty end row. */
            for (i = 0; i < x1_UmnWork.simulation.list_count; i++) {
                list->body.items[i].name = ListText[i];
                if ((x1_GameLoopState.flags & GAME_FLAG_ON_EVENT_SYMBOL) != 0) {
                    list->body.items[i].flag = 0;
                } else {
                    list->body.items[i].flag = 1;
                }
                list->body.items[i].amount = 0;
            }
            list->body.items[i].name = x1_simulationEmptyText;
            list->body.items[i].amount = 0;
            list->body.items[i].flag = 0;
            terminator = &list->body.items[i + 1];

            list->body.window.x = list->body.slide[0];
            list->body.window.y = list->body.slide[1];
            list->body.window.style = list->body.color;
            terminator->name = 0;
            list->body.window.draw_flags = WINDOWSP_DRAW_CURSORS | WINDOWSP_DRAW_MESSAGES;
            list->body.window.title = x1_text(X1_TEXT_OV02_SIMULATION_INFO_TITLE_TEXT);
            list->body.window.columns = 1;
            list->body.window.rows = UMN_SIM_LIST_MAX;
            list->body.window.width = 422;
            list->body.window.height = 174;
            list->body.window.items = list->body.items;
            x1_WindowSPSet(&list->body.window);
            list->body.window.state = WINDOWSP_STATE_OPEN | (WINDOWSP_OPEN_NO_ANIMATION << 4);
            list->opened = 0;
            list->state = UMN_SIM_LIST_IDLE;
            break;
        }

        case UMN_TASK_RUN:
            switch (list->state) {
            case UMN_SIM_LIST_IDLE:
                list->opened = 0;
                list->state = UMN_SIM_LIST_WAIT_OPEN;
                /* fallthrough */
            case UMN_SIM_LIST_WAIT_OPEN:
                if (x1_UmnWork.tab_state == UMN_STEP_ACTIVE) {
                    list->opened = 1;
                    list->state = UMN_SIM_LIST_SLIDE_IN;
                }
                break;
            case UMN_SIM_LIST_SLIDE_IN:
            case UMN_SIM_LIST_SLIDE_OUT: {
                short slide_target = 32;

                if (list->state != UMN_SIM_LIST_SLIDE_IN) {
                    slide_target = 528;
                } else {
                    slide_target = 32;
                }
                x1_MoveSlide(&list->body.slide[0], &slide_target, 3.0f);
                if (simulationSlideLogical(&list->body.slide[0]) == slide_target) {
                    if (list->state == UMN_SIM_LIST_SLIDE_IN) {
                        list->state = UMN_SIM_LIST_SELECT;
                    } else {
                        list->state = UMN_SIM_LIST_IDLE;
                    }
                }
                break;
            }
            case UMN_SIM_LIST_SELECT:
                x1_UmnWork.simulation.list_index = x1_WindowSPSelect(&list->body.window, x1_PadData.mappedRepeat);
                if (x1_UmnWork.tab_state != UMN_STEP_ACTIVE) {
                    list->state = UMN_SIM_LIST_SLIDE_OUT;
                }
                break;
            }
            break;
        }

        /* Keeps the window at the slide position while the list is open. */
        if (list->opened != 0) {
            list->body.window.x = list->body.slide[0];
            list->body.window.y = list->body.slide[1];
            /* The list slides in from the right edge. */
            x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
            x1_WindowSPMain(&list->body.window);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        }
    }
}
/* Runs one frame of the simulation menu. On open it creates the three object tasks and counts the unlocked simulations;
 * while active it handles selection and cancel; on leave it sets the chosen script and returns to the top level. */
int x1_UmnSimulation(void) {
    unsigned char state = x1_UmnWork.tab_state;

    /* A draw run (main/step_loop.h) changes nothing: the tasks draw. */
    if (x1_StepDrawRun) {
        x1_xglFontDebugPrintf(32, 208, x1_simulationDebugLabel);
        x1_xglFontDebugHex(0, 64, x1_UmnWork.tab_state, 2);
        return 0;
    }

    switch (state) {
    case UMN_STEP_INIT: {
        unsigned char *task_work = x1_UmnWorkAlign(x1_UmnWorkEnd);
        int scenario;

        /* The three work blocks one after the other from UmnWorkEnd, each on a 16-byte boundary. */
        x1_UmnObjectTaskCreate(x1_tskUmnSimulationPas, task_work);
        task_work = x1_UmnWorkAlign(task_work + sizeof(UmnSimulationPasWork));
        x1_UmnObjectTaskCreate(x1_tskUmnSimulationInfo, task_work);
        task_work = x1_UmnWorkAlign(task_work + sizeof(UmnInfoWork));
        x1_UmnObjectTaskCreate(x1_tskUmnSimulationList, task_work);

        scenario = x1_MenuScenarioNoGet();
        x1_UmnWork.simulation.list_count = 0;
        if (scenario >= UMN_SIM_UNLOCK_SCENARIO_5) {
            x1_UmnWork.simulation.list_count = 1;
        }
        if (scenario >= UMN_SIM_UNLOCK_SCENARIO_4) {
            x1_UmnWork.simulation.list_count++;
        }
        if (scenario >= UMN_SIM_UNLOCK_SCENARIO_3) {
            x1_UmnWork.simulation.list_count++;
        }
        if (scenario >= UMN_SIM_UNLOCK_SCENARIO_2) {
            x1_UmnWork.simulation.list_count++;
        }
        if (scenario >= UMN_SIM_UNLOCK_SCENARIO_1) {
            x1_UmnWork.simulation.list_count += 3;
        }
        x1_UmnWork.simulation.list_index = -1;
        if (x1_UmnWork.simulation.list_count == 0) {
            x1_UmnWork.tab_state = UMN_STEP_LEAVE;
        } else {
            x1_UmnWork.tab_state = UMN_STEP_OPEN;
        }
        break;
    }

    case UMN_STEP_OPEN:
        x1_UmnWork.tab_state = UMN_STEP_ACTIVE;
        x1_UmnWork.wait = UMN_WAIT_OPEN;
        /* The newly armed countdown is handled by the active state. */

    /* Circle picks the selected simulation (a buzzer when it cannot start); Cross cancels. */
    case UMN_STEP_ACTIVE:
        if (x1_UmnWork.wait == 0) {
            if (x1_UmnWork.simulation.list_index >= 0 && (x1_PadData.half_2a & PAD_CIRCLE) != 0) {
                if ((x1_GameLoopState.flags & GAME_FLAG_ON_EVENT_SYMBOL) != 0) {
                    x1_UmnWork.tab_state = UMN_STEP_LEAVE;
                    x1_UmnWork.simulation.pending_script = UmnSimulationScriptNoTbl[x1_UmnWork.simulation.list_index];
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                } else {
                    x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                }
            }
            if ((x1_PadData.half_2a & PAD_CROSS) != 0) {
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                x1_UmnWork.tab_state = UMN_STEP_LEAVE;
            }
        }
        break;

    case UMN_STEP_LEAVE: x1_UmnWork.tab_state = UMN_STEP_LEAVE_WAIT; x1_UmnWork.wait = UMN_WAIT_LEAVE;

    case UMN_STEP_LEAVE_WAIT:
        if (x1_UmnWork.wait == 0) {
            x1_UmnSimulationNo = x1_UmnWork.simulation.pending_script;
            x1_UmnChangeTopLevel(0);
        }
        break;
    }

    if (x1_UmnWork.wait != 0) {
        x1_UmnWork.wait--;
    }
    x1_xglFontDebugPrintf(32, 208, x1_simulationDebugLabel);
    x1_xglFontDebugHex(0, 64, x1_UmnWork.tab_state, 2);
    /* The original returned whatever xglFontDebugHex left in the result register. No caller reads it. */
    return 0;
}

int x1_UmnSimulationDrawable(void);

/* 1 while the simulator screen's tasks run: a draw run (main/step_loop.h) can draw it. */
int x1_UmnSimulationDrawable(void) {
    return x1_UmnWork.mode == UMN_MODE_SIMULATION && x1_UmnWork.tab_state != UMN_STEP_INIT;
}

static const char *ListText[7] = {
    X1_TEXT_CELL(X1_TEXT_OV02_SIM_KOSMOS_NAME),          X1_TEXT_CELL(X1_TEXT_OV02_SIM_WOGLINDE_NAME),
    X1_TEXT_CELL(X1_TEXT_OV02_SIM_PLEROMA_NAME),         X1_TEXT_CELL(X1_TEXT_OV02_SIM_BATTLESHIP_NAME),
    X1_TEXT_CELL(X1_TEXT_OV02_SIM_CATHEDRAL_SHIP_NAME),  X1_TEXT_CELL(X1_TEXT_OV02_SIM_ENCEPHALON_NAME),
    X1_TEXT_CELL(X1_TEXT_OV02_SIM_SONG_OF_NEPHILIM_NAME)};

const char x1_simulationEmptyText[8] = "";

UmnInfoName x1_simulateInfoName = {.text = X1_TEXT_ARRAY(X1_TEXT_OV02_SIMULATE_INFO_NAME_SIMULATE)};

/* TEXT: cells of the tables of this file that x1_text_mount fills. */
static const X1TextCell x1_text_cells[] = {
    X1_TEXT_POINTER_CELL(msg00_0_00A10888, X1_TEXT_OV02_TSK_UMN_SIMULATION_PAS_MSG00_0_00_A10888),
    X1_TEXT_POINTER_CELL(ListText[0], X1_TEXT_OV02_SIM_KOSMOS_NAME),
    X1_TEXT_POINTER_CELL(ListText[1], X1_TEXT_OV02_SIM_WOGLINDE_NAME),
    X1_TEXT_POINTER_CELL(ListText[2], X1_TEXT_OV02_SIM_PLEROMA_NAME),
    X1_TEXT_POINTER_CELL(ListText[3], X1_TEXT_OV02_SIM_BATTLESHIP_NAME),
    X1_TEXT_POINTER_CELL(ListText[4], X1_TEXT_OV02_SIM_CATHEDRAL_SHIP_NAME),
    X1_TEXT_POINTER_CELL(ListText[5], X1_TEXT_OV02_SIM_ENCEPHALON_NAME),
    X1_TEXT_POINTER_CELL(ListText[6], X1_TEXT_OV02_SIM_SONG_OF_NEPHILIM_NAME),
    X1_TEXT_ARRAY_CELL(x1_simulateInfoName.text, X1_TEXT_OV02_SIMULATE_INFO_NAME_SIMULATE),
};
X1_TEXT_CELLS(x1_text_cells)
