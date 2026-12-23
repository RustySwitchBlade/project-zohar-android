/*
 * OV02 original TU 13: 0x00a0de20..0x00a0e938 (5 functions)
 */
#include "x1_release.h"
#include "common.h"
#include "main/step_loop.h"
#include "shared.h"
#include "main/e_battle_win_open.h"
#include "main/e_message.h"
#include "main/e_number_main.h"
#include "main/end_print.h"
#include "main/menu_1.h"
#include "main/menu_top_command_check.h"
/* The menu records of main/menu_top_command_check.c: MenuTopInfoPanel. */
#include "menu_top_command_check.h"
#include "main/xgl_dma.h"
#include "main/xgl_font.h"
#include "main/xgl_sound.h"
#include "ov02/title_hdd_install.h"
#include "ov02/tsk_umn_object_task_main.h"
#include "ov02/tsk_umn_plugin_pas.h"
#include "ov02/umn_event_text_symbol_check.h"
#include "x1_frame.h"
#include "x1_text.h"

/* Plug-in slots (bits of the unlock flags, entries of plugin_folder). */
#define UMN_PLUGIN_SLOTS 16
/* Plug-ins the list shows (ids below this have a description); the list array adds the "end" row and the terminator. */
#define UMN_PLUGIN_LIST_MAX 6

/* A plug-in text record of umntxt.bin: the name, then the description at this offset. */
#define UMN_PLUGIN_DESCRIPTION_OFFSET 0x20

/* tskUmnPluginList phases (UmnPluginListWork.phase). */
enum {
    UMN_PLUGIN_LIST_IDLE = 0,
    UMN_PLUGIN_LIST_WAIT_OPEN = 10,
    UMN_PLUGIN_LIST_FILL = 20,
    UMN_PLUGIN_LIST_SLIDE_IN = 30,
    UMN_PLUGIN_LIST_SELECT = 40,
    UMN_PLUGIN_LIST_SLIDE_OUT = 50
};

struct UmnPluginInfoWork {
    unsigned char state;
    unsigned char opened;
    unsigned char unmodeled_02[6];
    int color;
    WindowDX window;
    MenuTopInfoPanel info; /* drawn by MenuInfoWindow as the window's callback */
};

struct UmnPluginPasWork {
    unsigned char unmodeled_00;
    unsigned char initialized;
    unsigned char unmodeled_02[2];
    int color;
    WindowDX window;
    EMessageParam message;
    WindowDXRect caption_rect; /* the scissor rectangle of the caption */
};

struct UmnPluginListWork {
    unsigned char phase;
    unsigned char redraw;
    unsigned char unmodeled_02[2];
    short slide_x;
    short slide_y;
    int color;
    WindowSPCursor window;
    MenuListEntry items[UMN_PLUGIN_LIST_MAX + 2];
};

struct UmnPluginExWinItem {
    short slide_x;
    short slide_y;
    ETagFontMainData tag;
    ERibbonMainData ribbon;
    ENumberMainData number;
};

struct UmnPluginExWin {
    unsigned char state;
    unsigned char redraw;
    unsigned char unmodeled_02[2];
    short x;
    short y;
    int style;
    struct UmnPluginExWinItem item[1];
};

extern const char x1_pluginListPhaseDebugFormat[];
static char msg00_1_00A10C48[5];

static const char *msg00_0_00A10C40 = X1_TEXT_CELL(X1_TEXT_OV02_PLUGIN_TITLE_TEXT);
unsigned char x1_plugin_folder[UMN_PLUGIN_SLOTS] = {0};
static const char pluginEmptyText[8] = "";
/* JP: プラグイン
 * EN: Plugin */
static const char pluginDebugLabel[16] = "\xA5\xD7\xA5\xE9\xA5\xB0\xA5\xA4\xA5\xF3";

/*
 * The value a slide field has after the move of this pass. In a loop that draws between passes
 * (main/step_loop.h) the move leaves the field at the value shown, and the conditions of the
 * logic read the value the move reached. The field keeps the value shown. At the original rate
 * this is the field itself.
 */
static short pluginSlideLogical(short *field) {
    short logical = x1_StepShownLogical(field);

    x1_StepShownAgain(field);
    return logical;
}

/* Object task for the plug-in caption window and its message. It opens them in UMN_TASK_INIT and slides them in and out
 * with the tab state. */
void x1_tskUmnPluginPas(UmnObjectTask *task, void *work_opaque) {
    struct UmnPluginPasWork *work = work_opaque;

    /* A draw run (main/step_loop.h) draws a running task and starts and ends none. */
    if (x1_StepDrawRun && task->state != UMN_TASK_RUN) {
        return;
    }
    if (!x1_StepDrawRun && x1_UmnWork.mode != UMN_MODE_PLUGIN) {
        task->state = UMN_TASK_END;
    } else {
        switch (task->state) {
        case UMN_TASK_INIT: {
            int label_x = 288;
            int label_y = 11;
            int label_font_size = 32;
            int initial_state = 1;
            int panel_color;
            work->color = 0x00FFFFF0;
            x1_WindowDXSet(&work->window);
            work->window.x = -272;
            work->window.style = work->color;
            work->window.y = 8;
            work->window.width = 272;
            work->window.height = label_font_size;
            work->window.state = initial_state;
            x1_frame_anchor_set(ZR_ANCHOR_LEFT);
            x1_WindowDXMain(&work->window);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
            work->window.state = WINDOWDX_STATE_READY;
            x1_eMessageSet(&work->message, msg00_0_00A10C40);
            work->message.mode = label_font_size;
            panel_color = work->color;
            work->message.x = label_x;
            work->message.y = label_y;
            work->initialized = initial_state;
            work->message.draw_parameter = panel_color + 2;
            break;
        }
        case UMN_TASK_RUN: {
            short slide_targets[2];
            short *label_target;
            int plugin_mode = x1_UmnWork.tab_state;
            int caption_mode;

            slide_targets[0] = -16;
            label_target = &slide_targets[1];
            *label_target = 288;
            if (plugin_mode < UMN_STEP_ACTIVE + 1) {
                if (plugin_mode >= UMN_STEP_OPEN) {
                    slide_targets[1] = 16;
                } else {
                    slide_targets[0] = -272;
                }
            } else {
                slide_targets[0] = -272;
            }
            /* Moves the window and label, then draws the label inside the caption's scissor area. */
            if (work->initialized != 0) {
                /* The caption slides in from the left edge, with its text and clip. */
                x1_frame_anchor_set(ZR_ANCHOR_LEFT);
                x1_MoveSlide(&work->window.x, &slide_targets[0], 3.0f);
                x1_WindowDXMain(&work->window);
                caption_mode = END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_SET;
                work->caption_rect.x = (unsigned short)work->window.x + 3;
                work->caption_rect.y = (unsigned short)work->window.y + 3;
                work->caption_rect.width = work->window.width - 6;
                work->caption_rect.height = work->window.height - 6;
                work->caption_rect.style = work->color;
                x1_endPrintExtFunc(work->color, caption_mode, &work->caption_rect);
                x1_MoveSlide(&work->message.x, label_target, 3.0f);
                if (work->message.x < 256) {
                    x1_eMessageMain(&work->message);
                }
                x1_endPrintExtFunc(work->color, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_RESET, 0);
                x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
            }
        } break;
        }
    }
}

/* Prints the text of the description bar. The bar spans the picture and its text is laid out from the
 * bar's left end, so the text keeps that edge: a text that crossed the middle would be torn apart by the
 * span. */
/* Object task for the plug-in description bar. It shows the description of the selected plug-in and slides with the tab
 * state. */
void x1_tskUmnPluginInfo(UmnObjectTask *task, void *work_opaque) {
    struct UmnPluginInfoWork *work = work_opaque;

    if (x1_StepDrawRun && task->state != UMN_TASK_RUN) {
        return;
    }
    if (!x1_StepDrawRun && x1_UmnWork.mode != UMN_MODE_PLUGIN) {
        task->state = UMN_TASK_END;
    } else {
        switch (task->state) {
        case UMN_TASK_INIT:
            work->color = 0x00FF0000;
            work->opened = 0;
            work->state = 0;
            x1_WindowDXSet(&work->window);
            work->window.x = -16;
            work->window.state = 0;
            work->window.y = 480;
            work->window.width = 544;
            work->window.height = 54;
            work->window.close_callback = x1_MenuInfoWindow;
            work->window.style = work->color;
            work->window.close_callback_arg = &work->info;
            work->info.x = 0;
            work->info.y = 0;
            work->info.text = 0;
            work->window.state = WINDOWDX_STATE_OPEN;
            x1_frame_anchor_set(ZR_ANCHOR_SPAN);
            x1_WindowDXMain(&work->window);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
            work->window.state = WINDOWDX_STATE_READY;
            break;
        case UMN_TASK_RUN: {
            short slide_target = 480;
            int plugin_mode = x1_UmnWork.tab_state;
            unsigned char plugin_id;

            if (plugin_mode < UMN_STEP_ACTIVE + 1) {
                if (plugin_mode >= UMN_STEP_OPEN) {
                    slide_target = 386;
                }
            }
            plugin_id = x1_UmnWork.entry;
            if (x1_StepDrawRun) {
                /* The text of the last pass stays. */
            } else if (plugin_id < UMN_PLUGIN_LIST_MAX) {
                /* The Japanese release's description starts one byte further. */
                work->info.text = x1_UmnPluginTextGet((signed char)plugin_id) + UMN_PLUGIN_DESCRIPTION_OFFSET +
                                  (x1_release_is_japanese() ? 1 : 0);
            } else {
                work->info.text = pluginEmptyText;
            }
            x1_MoveSlide(&work->window.y, &slide_target, 3.0f);
            /* The description bar crosses the picture and slides in from below. */
            x1_frame_anchor_set(ZR_ANCHOR_SPAN);
            x1_WindowDXMain(&work->window);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        } break;
        }
    }
}

/* Object task for the plug-in list window. It fills the items from plugin_folder, stores the selected plug-in in
 * UmnWork.entry, and runs the open, slide and close phases. */
void x1_tskUmnPluginList(UmnObjectTask *task, void *work_opaque) {
    struct UmnPluginListWork *work = work_opaque;
    int i;

    if (x1_StepDrawRun) {
        if (task->state != UMN_TASK_RUN) {
            return;
        }
    } else if (x1_UmnWork.mode != UMN_MODE_PLUGIN) {
        task->state = UMN_TASK_END;
        return;
    }
    if (x1_StepDrawRun) {
        x1_StepShownAgain(&work->slide_x);
    }
    switch (x1_StepDrawRun ? -2 : task->state) {
    case UMN_TASK_INIT:
        work->phase = UMN_PLUGIN_LIST_IDLE;
        work->redraw = 0;
        work->slide_x = 528;
        work->slide_y = 112;
        work->color = 0x00FF0000;
        work->window.x = 528;
        work->window.y = 112;
        work->window.style = 0x00FF0000;
        work->window.draw_flags = WINDOWSP_DRAW_CURSORS | WINDOWSP_DRAW_MESSAGES;
        work->window.title = x1_text(X1_TEXT_OV02_PLUGIN_LIST_TITLE_TEXT);
        work->window.rows = 10;
        work->window.columns = 1;
        work->window.width = 400;
        work->window.height = 246;
        work->window.items = 0;
        x1_WindowSPSet(&work->window);
        break;
    case UMN_TASK_RUN:
        switch (work->phase) {
        case UMN_PLUGIN_LIST_IDLE:
            work->redraw = 0;
            work->phase = UMN_PLUGIN_LIST_WAIT_OPEN;
            /* fallthrough */
        case UMN_PLUGIN_LIST_WAIT_OPEN:
            if (x1_UmnWork.tab_state == UMN_STEP_ACTIVE) {
                work->redraw = 1;
                work->phase = UMN_PLUGIN_LIST_FILL;
            }
            break;
        /* Fills the items from the unlocked plug-ins, shows the window, then starts the slide-in. */
        case UMN_PLUGIN_LIST_FILL:
            for (i = 0; i < x1_UmnWork.count; i++) {
                unsigned char plugin_id = x1_plugin_folder[i];

                work->items[i].name = x1_UmnPluginTextGet(plugin_id);
                work->items[i].amount = 0;
                work->items[i].flag = 0;
            }
            work->items[i].name = pluginEmptyText;
            work->items[i + 1].name = 0;
            work->window.items = work->items;
            x1_WindowSPItemChange(&work->window);
            work->window.state = WINDOWSP_STATE_OPEN | (WINDOWSP_OPEN_NO_ANIMATION << 4);
            /* The list slides in from the right edge. */
            x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
            x1_WindowSPMain(&work->window);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
            work->phase = UMN_PLUGIN_LIST_SLIDE_IN;
            /* fallthrough */
        case UMN_PLUGIN_LIST_SLIDE_IN: {
            short slide_target = 56;

            x1_MoveSlide(&work->slide_x, &slide_target, 3.0f);
            if (pluginSlideLogical(&work->slide_x) == slide_target) {
                work->phase = UMN_PLUGIN_LIST_SELECT;
            }
            break;
        }
        case UMN_PLUGIN_LIST_SELECT: {
            int selected = x1_WindowSPSelect(&work->window, x1_PadData.mappedRepeat);

            if (selected >= 0) {
                x1_UmnWork.list_cursor = selected;
                x1_UmnWork.entry = x1_plugin_folder[(signed char)selected];
            }
            if (x1_UmnWork.tab_state != UMN_STEP_ACTIVE) {
                work->phase = UMN_PLUGIN_LIST_SLIDE_OUT;
            }
            break;
        }
        case UMN_PLUGIN_LIST_SLIDE_OUT: {
            short slide_target = 528;

            x1_MoveSlide(&work->slide_x, &slide_target, 3.0f);
            if (pluginSlideLogical(&work->slide_x) == slide_target) {
                work->phase = UMN_PLUGIN_LIST_IDLE;
            }
            break;
        }
        }
        break;
    }
    if (work->redraw != 0) {
        work->window.x = work->slide_x;
        work->window.y = work->slide_y;
        work->window.style = work->color;
        x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
        x1_WindowSPMain(&work->window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
    }
    x1_xglFontDebugPrintf(0, 16, x1_pluginListPhaseDebugFormat, work->phase);
}

/* Object task for the plug-in counter ribbon. It shows the list cursor and the number of unlocked plug-ins, and slides
 * in and out with the tab state. */
void x1_tskUmnPluginExWin(UmnObjectTask *task, void *work_opaque) {
    struct UmnPluginExWin *work = work_opaque;
    int i;

    if (x1_StepDrawRun && task->state != UMN_TASK_RUN) {
        return;
    }
    if (!x1_StepDrawRun && x1_UmnWork.mode != UMN_MODE_PLUGIN) {
        task->state = UMN_TASK_END;
    } else {
        switch (task->state) {
        case UMN_TASK_INIT:
            work->x = 528;
            work->y = 32;
            work->style = 0x00FFFFF0;
            for (i = 0; i < 1; i++) {
                work->item[i].slide_x = -272;
                work->item[i].slide_y = 48;
                x1_eRibbonSet(&work->item[i].ribbon, 3);
                work->item[i].ribbon.width = 256;
                work->item[i].ribbon.height = 24;
                x1_eTagFontSet(&work->item[i].tag, msg00_1_00A10C48);
                x1_eNumberSet(&work->item[i].number, 0);
            }
            work->state = 0;
            work->redraw = 0;
            break;
        case UMN_TASK_RUN: {
            short slide_target = -272;
            int plugin_mode = x1_UmnWork.tab_state;
            if (plugin_mode < UMN_STEP_ACTIVE + 1) {
                if (plugin_mode >= UMN_STEP_OPEN) {
                    slide_target = 0;
                }
            }
            /* The counter ribbon slides in from the left edge. */
            x1_frame_anchor_set(ZR_ANCHOR_LEFT);
            for (i = 0; i < 1; i++) {
                x1_MoveSlide(&work->item[i].slide_x, &slide_target, 3.0f);
                work->item[i].ribbon.x = (unsigned short)work->item[i].slide_x;
                work->item[i].ribbon.y = (unsigned short)work->item[i].slide_y;
                work->item[i].ribbon.work = work->style;
                x1_eRibbonMain(&work->item[i].ribbon);
                work->item[i].tag.x = (unsigned short)work->item[i].slide_x + 188;
                work->item[i].tag.work = work->item[i].ribbon.work + 1;
                work->item[i].tag.y = (unsigned short)work->item[i].slide_y + 4;
                x1_eTagFontMain(&work->item[i].tag);
                work->item[i].number.x = (unsigned short)work->item[i].tag.x + 30;
                work->item[i].number.work = work->item[i].tag.work;
                work->item[i].number.format = 3;
                work->item[i].number.y = (unsigned short)work->item[i].tag.y;
                work->item[i].number.value = x1_UmnWork.list_cursor + (x1_UmnWork.count << 16) + 1;
                work->item[i].number.x1_digits = 2;
                x1_eNumberMain(&work->item[i].number);
            }
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        } break;
        }
    }
}

/* Runs one frame of the plug-in menu. On open it creates the four object tasks and builds plugin_folder from the
 * unlocked plug-ins; Cross leaves the menu, and leaving returns to the top level. */
void x1_UmnPlugin(void) {
    /* A draw run (main/step_loop.h) changes nothing: the tasks draw. */
    if (x1_StepDrawRun) {
        x1_xglFontDebugPrintf(32, 208, pluginDebugLabel);
        x1_xglFontDebugHex(0, 64, x1_UmnWork.tab_state, 2);
        return;
    }
    switch (x1_UmnWork.tab_state) {
    case UMN_STEP_INIT: {
        unsigned short unlocked_plugins;
        int plugin_index;
        unsigned char *task_work = x1_UmnWorkEnd;
        unsigned char *folder_cursor;
        UmnMailSaveData *save;

        /* Creates the four object tasks with their work blocks one after the other from
         * UmnWorkEnd, each on a 16-byte boundary. */
        x1_UmnObjectTaskCreate(x1_tskUmnPluginPas, task_work);
        task_work = x1_UmnWorkAlign(task_work + sizeof(struct UmnPluginPasWork));
        x1_UmnObjectTaskCreate(x1_tskUmnPluginInfo, task_work);
        folder_cursor = x1_plugin_folder;
        task_work = x1_UmnWorkAlign(task_work + sizeof(struct UmnPluginInfoWork));
        x1_UmnObjectTaskCreate(x1_tskUmnPluginList, task_work);
        task_work = x1_UmnWorkAlign(task_work + sizeof(struct UmnPluginListWork));
        x1_UmnObjectTaskCreate(x1_tskUmnPluginExWin, task_work);
        save = x1_UmnMailSaveData();
        x1_UmnWork.count = 0;
        x1_UmnWork.list_cursor = 0;
        memset(folder_cursor, 0, sizeof(x1_plugin_folder));
        unlocked_plugins = save->plugin_unlock_flags;
        /* plugin_folder receives the unlocked plug-ins in ascending order. */
        for (plugin_index = 0; plugin_index < UMN_PLUGIN_SLOTS; plugin_index++) {
            if (((int)unlocked_plugins >> plugin_index) & 1) {
                *folder_cursor++ = plugin_index;
                x1_UmnWork.count++;
            }
        }
        if (x1_UmnWork.count >= UMN_PLUGIN_LIST_MAX + 1) {
            x1_UmnWork.count = UMN_PLUGIN_LIST_MAX;
        }
        x1_UmnWork.tab_state = UMN_STEP_OPEN;
        x1_UmnWork.entry = x1_plugin_folder[x1_UmnWork.list_cursor];
        break;
    }
    case UMN_STEP_OPEN:
        x1_UmnWork.tab_state = UMN_STEP_ACTIVE;
        x1_UmnWork.wait = UMN_WAIT_OPEN;
        /* Falls through to the wait check. */
    case UMN_STEP_ACTIVE:
        if (x1_UmnWork.wait == 0 && (x1_PadData.half_2a & PAD_CROSS) != 0) {
            x1_UmnWork.tab_state = UMN_STEP_LEAVE;
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        }
        break;
    case UMN_STEP_LEAVE:
        x1_UmnWork.tab_state = UMN_STEP_LEAVE_WAIT;
        x1_UmnWork.wait = UMN_WAIT_LEAVE;
        /* Falls through to the wait check. */
    case UMN_STEP_LEAVE_WAIT:
        if (x1_UmnWork.wait == 0) {
            x1_UmnChangeTopLevel(0);
        }
        break;
    }

    if (x1_UmnWork.wait != 0) {
        x1_UmnWork.wait--;
    }
    x1_xglFontDebugPrintf(32, 208, pluginDebugLabel);
    x1_xglFontDebugHex(0, 64, x1_UmnWork.tab_state, 2);
}

int x1_UmnPluginDrawable(void);

/* 1 while the plug-in screen's tasks run: a draw run (main/step_loop.h) can draw it. */
int x1_UmnPluginDrawable(void) {
    return x1_UmnWork.mode == UMN_MODE_PLUGIN && x1_UmnWork.tab_state != UMN_STEP_INIT;
}

static char msg00_1_00A10C48[5] = X1_TEXT_ARRAY(X1_TEXT_OV02_TSK_UMN_PLUGIN_PAS_MSG00_1_00_A10_C48);

const char x1_pluginListPhaseDebugFormat[16] = "list : %2d";

/* TEXT: cells of the tables of this file that x1_text_mount fills. */
static const X1TextCell x1_text_cells[] = {
    X1_TEXT_POINTER_CELL(msg00_0_00A10C40, X1_TEXT_OV02_PLUGIN_TITLE_TEXT),
    X1_TEXT_ARRAY_CELL(msg00_1_00A10C48, X1_TEXT_OV02_TSK_UMN_PLUGIN_PAS_MSG00_1_00_A10_C48),
};
X1_TEXT_CELLS(x1_text_cells)
