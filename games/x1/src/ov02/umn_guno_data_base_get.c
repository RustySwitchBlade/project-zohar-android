/*
 * OV02 original TU 10: 0x00a097d8..0x00a0baf8 (10 functions)
 */
#include "common.h"
#include "main/step_loop.h"
#include "shared.h"
#include "main/e_battle_win_open.h"
#include "main/e_message.h"
#include "main/e_number_main.h"
#include "main/end_print.h"
#include "main/menu_model.h"
#include "main/menu_top_command_check.h"
#include "main/xgl_dma.h"
#include "main/xgl_font.h"
#include "main/xgl_sound.h"
#include "main/act_1.h"
#include "ov02/ov02.h"
#include "ov02/title_hdd_install.h"
#include "ov02/tsk_umn_object_task_main.h"
#include "ov02/tya_uml.h"
#include "ov02/umn_guno_data_base_get.h"
#include "x1_frame.h"
#include "x1_text.h"
/* Buttons that close the analysis window: the original tested them as bits 18, 19 and 21
 * of the doubleword of the held and pressed halfwords, which are pressed L1, R1 and circle. */
#define PAD_MOVE (PAD_L1 | PAD_R1 | PAD_CIRCLE)
#define UMN_KEYWORD_HIDDEN_X (-272)

/* Database records: ids UMN_DB_FIRST_ID.. in a table of UmnGunoDataBase entries based at UmnGunoDataBaseTop. */
#define UMN_DB_FIRST_ID 0x22
#define UMN_DB_ENTRY_COUNT 0x1D
/* Menu entries of the database top menu (list, keyword search, exit); the entry array adds a terminator. */
#define UMN_DB_MENU_ENTRIES 3
/* Rows of the name list: all of them exist, at most UMN_DB_NAME_SHOWN are filled; UmnWork.rows is capped at
 * UMN_DB_LIST_ROWS_MAX. */
#define UMN_DB_NAME_ROWS 14
#define UMN_DB_NAME_SHOWN 12
#define UMN_DB_LIST_ROWS_MAX 5
/* Help lines and arrow sprites of the extra window. */
#define UMN_DB_EXWIN_LINES 5
#define UMN_DB_EXWIN_ARROWS 2

/* UmnWork.tab_state steps of the database terminal beyond the common UMN_STEP_*. */
#define UMN_DB_STEP_LIST_OPEN 0x20
#define UMN_DB_STEP_LIST 0x21
#define UMN_DB_STEP_DETAIL_OPEN 0x30
#define UMN_DB_STEP_DETAIL 0x31
#define UMN_DB_STEP_KEYWORD_OPEN 0x50
#define UMN_DB_STEP_KEYWORD 0x51

/* UmnWork.cursor on the top menu. */
enum { UMN_DB_MENU_LIST, UMN_DB_MENU_KEYWORD, UMN_DB_MENU_EXIT };

/* tskUmnDataBaseName steps (UmnDataBaseNameWork.step). */
enum {
    UMN_DB_NAME_WAIT = 0,
    UMN_DB_NAME_PLACE = 10,
    UMN_DB_NAME_SLIDE_LIST = 11,
    UMN_DB_NAME_LIST_SHOWN = 12,
    UMN_DB_NAME_SLIDE_DETAIL = 20,
    UMN_DB_NAME_DETAIL_SHOWN = 22,
    UMN_DB_NAME_SLIDE_OUT = 30
};

/* tskUmnDataBaseAnalisis steps (UmnDataBaseAnalisisWork.step). */
enum {
    UMN_DB_ANALYSIS_IDLE = 0,
    UMN_DB_ANALYSIS_WAIT = 1,
    UMN_DB_ANALYSIS_OPEN = 0xA,
    UMN_DB_ANALYSIS_SHOWN = 0xC,
    UMN_DB_ANALYSIS_CLOSE = 0x14
};

/* tskUmnDataBaseMenu states (UmnDataBaseMenuWork.state). */
enum {
    UMN_DB_MENU_IDLE = 0,
    UMN_DB_MENU_WAIT_OPEN = 10,
    UMN_DB_MENU_BUILD = 20,
    UMN_DB_MENU_SLIDE_IN = 21,
    UMN_DB_MENU_SHOWN = 30,
    UMN_DB_MENU_SLIDE_OUT = 40
};

/* tskUmnDataBaseKeyWord steps (UmnDataBaseKeyWordWork.step). */
enum { UMN_DB_KEYWORD_IDLE = 0, UMN_DB_KEYWORD_WAIT = 1, UMN_DB_KEYWORD_OPEN = 10, UMN_DB_KEYWORD_SHOWN = 11 };

/* MenuModelUnit.extFuncFlag of the record model (UmnDataBaseModel). */
enum {
    UMN_DB_MODEL_INIT = 0,
    UMN_DB_MODEL_OPEN = 0xA,
    UMN_DB_MODEL_SHOWN = 0x14,
    UMN_DB_MODEL_CLOSE = 0x1E,
    UMN_DB_MODEL_CLOSING = 0x1F,
    UMN_DB_MODEL_DONE = 0x63
};

typedef struct UmnDataBaseInfoWork {
    unsigned char state;
    unsigned char opened;
    int color;
    WindowDX window;
    MenuTopInfoPanel info; /* the help line MenuInfoWindow draws */
} UmnDataBaseInfoWork;
typedef struct UmnDataBasePasWork {
    unsigned char unmodeled_00;
    unsigned char state;
    int kind;
    WindowDX window;
    EMessageParam message;
    WindowDXRect box; /* the clip of the message: the inside of the window */
} UmnDataBasePasWork;
typedef struct UmnDataBaseNameRow {
    unsigned short id;
    WindowDX window;
    EMessageParam message;
    ENumberMainData number;
} UmnDataBaseNameRow;
typedef struct UmnDataBaseNameWork {
    unsigned char step; /* screen step */
    unsigned char opened;
    unsigned char unmodeled_02;
    unsigned char count;
    unsigned int color;
    UmnDataBaseNameRow rows[UMN_DB_NAME_ROWS];
    ECursolMainData x1_cursor;
} UmnDataBaseNameWork;
/*
 * tskUmnDataBaseAnalisis has no work block: it keeps its step and its open flag in the
 * first two words its task record clears on creation (UmnObjectTask.zeroedOnCreate).
 */
#define UMN_DB_ANALYSIS_STEP(task) ((task)->zeroedOnCreate[0])
#define UMN_DB_ANALYSIS_OPENED(task) ((task)->zeroedOnCreate[1])
typedef struct UmnDataBaseMenuWork {
    unsigned char state;
    unsigned char opened;
    short x;
    short y;
    int color;
    int pending;
    WindowDX window;
    MenuTopMenuPanel info; /* the command list MenuSelectWindow draws */
    MenuTopCommandEntry entries[UMN_DB_MENU_ENTRIES + 1];
} UmnDataBaseMenuWork;
typedef struct UmnDataBaseExWinLine {
    short x;
    short y;
    EMessageParam message;
} UmnDataBaseExWinLine;

typedef struct UmnDataBaseExWinWork {
    unsigned char step;
    unsigned char opened;
    unsigned char unmodeled_002;
    unsigned char textShown;
    int color;
    UmnDataBaseExWinLine lines[UMN_DB_EXWIN_LINES];
    int drift[UMN_DB_EXWIN_ARROWS];
    ESprite sprites[UMN_DB_EXWIN_ARROWS];
} UmnDataBaseExWinWork;
typedef struct UmnDataBaseArrowSprites {
    short id[UMN_DB_EXWIN_ARROWS];
} UmnDataBaseArrowSprites;
typedef struct UmnDataBaseArrowSteps {
    int step[UMN_DB_EXWIN_ARROWS];
} UmnDataBaseArrowSteps;
typedef struct UmnDataBaseKeyWordWork {
    unsigned char step;
    unsigned char active;
    unsigned char visible;
    unsigned char messageShown;
    unsigned int color;
    WindowDX window;
    MenuTopMenuPanel list;
    ECursolMainData selectCursor;
    ECursolMainData indexCursor;
    TyaUmlDatabase disp;
    short x;
    short y;
    int indexNo;
    int selectNo;
    ETagFontMainData tag;
    ERibbonMainData ribbon;
    ENumberMainData number;
    EMessageParam message;
} UmnDataBaseKeyWordWork;

extern UmnGunoDataBase *x1_UmnGunoDataBaseTop;
/* The help line text of the database screen (msg00.0). */
static const char *msg00_0_00A106F8;
extern unsigned short x1_monster_folder[];
extern int x1_BW3BattleOrDataBase;
static const char *text2_2[3];
extern void x1_MenuModelControl(MenuModelUnit *unit);
extern void x1_MenuModelUnitBreak(MenuModelUnit *unit);
extern unsigned short x1_monster_folder[0x80];
extern const char x1_dataBaseEntryDebugFormat[];
extern const char x1_dataBaseListCursorDebugFormat[];
extern const char x1_dataBaseColumnRowDebugFormat[];
extern const char x1_dataBaseMovingDebugFormat[];

void x1_xglFontDebugPrintf(int x, int y, const char *format, ...);
void x1_eBattleWinMain3(void);
void x1_eBattleWinClose3(void);
void x1_xglSoundEffectNormalID(int sound_id, int variant);
/* Defined in main/e_number_main.c, which takes the sprite through two views of the record. */
void x1_eSpriteSet(void *sprite, short spriteId);
void x1_eSpriteMain(void *sprite);
int x1_UmnDataBaseMonsterCheck(int id);
int x1_UmnDataBaseAnalisisCheck(int id);
/* Declared here: main/window_tex_load.h names a type after this file's x1_UmnDataBase. */
int x1_MenuSelectMove(int selection, int count, int wrap);

/*
 * Returns the database record for id, or the table base when id is outside
 * the record range.
 */
UmnGunoDataBase *x1_UmnGunoDataBaseGet(int id) {
    UmnGunoDataBase *base = x1_UmnGunoDataBaseTop;

    if ((u32)(id - UMN_DB_FIRST_ID) < UMN_DB_ENTRY_COUNT) {
        return base + id - UMN_DB_FIRST_ID;
    }
    return base;
}

static const char *msg00_1_00A10700[3];

/*
 * The value a slide field has after the move of this pass. In a loop that draws between passes
 * (main/step_loop.h) the move leaves the field at the value shown, and the conditions of the
 * logic read the value the move reached. The field keeps the value shown. At the original rate
 * this is the field itself.
 */
static short dataBaseSlideLogical(short *field) {
    short logical = x1_StepShownLogical(field);

    x1_StepShownAgain(field);
    return logical;
}

/* The common head of the tasks: a draw run (main/step_loop.h) draws a running task and starts
 * and ends none. Returns 1 when the task has nothing to do. */
static int dataBaseTaskSkip(UmnObjectTask *task) {
    if (x1_StepDrawRun) {
        return task->state != UMN_TASK_RUN;
    }
    if (x1_UmnWork.mode != UMN_MODE_DATA_BASE) {
        task->state = UMN_TASK_END;
        return 1;
    }
    return 0;
}

/*
 * Where a row of the name list waits out of the picture: the left column off the left edge and the
 * right column off the right edge of the wide picture. The list lies in the middle as one
 * composed group, so the places are moved out by the picture's extension.
 */
static int dataBaseNameHiddenX(int index, int width) {
    int extend = x1_frame_picture_extend();

    return (index % 2) != 0 ? width + 544 - width - 16 + extend : -width - 16 - extend;
}

/*
 * The title window of the database screen with its message. The window and
 * the message slide in or out according to the terminal's current step.
 */
void x1_tskUmnDataBasePas(UmnObjectTask *task, void *data) {
    UmnDataBasePasWork *work = data;
    short slideTargets[4];
    short windowTarget;
    int i;

    if (dataBaseTaskSkip(task)) {
        return;
    }
    switch (task->state) {
    case UMN_TASK_INIT: {
        short messageX = 288;
        short messageY = 11;
        int messageMode = E_MODE_SHOW_START;

        work->kind = 0x00FFFFF0;
        x1_WindowDXSet(&work->window);
        work->window.x = -272;
        work->window.y = 8;
        work->window.style = work->kind;
        work->window.width = 272;
        work->window.state = WINDOWDX_STATE_OPEN;
        work->window.height = 32;
        x1_frame_anchor_set(ZR_ANCHOR_LEFT);
        x1_WindowDXMain(&work->window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        work->window.state = WINDOWDX_STATE_READY;
        x1_eMessageSet(&work->message, msg00_0_00A106F8);
        work->message.mode = messageMode;
        work->message.x = messageX;
        work->message.y = messageY;
        work->message.draw_parameter = work->kind + 2;
        i = 1;
        work->state = i;
        break;
    }
    case UMN_TASK_RUN: {
        short slideValue = 288;

        windowTarget = -16;
        for (i = 3; i >= 0; i--) {
            slideTargets[i] = slideValue;
        }
        /* The open, list, detail and keyword steps bring the message on screen; the others move it off. */
        switch (x1_UmnWork.tab_state) {
        case UMN_STEP_OPEN:
        case UMN_STEP_ACTIVE:
        case UMN_DB_STEP_LIST_OPEN:
        case UMN_DB_STEP_LIST:
        case UMN_DB_STEP_DETAIL_OPEN:
        case UMN_DB_STEP_DETAIL:
        case UMN_DB_STEP_KEYWORD_OPEN:
        case UMN_DB_STEP_KEYWORD: slideTargets[0] = 16; break;
        case 18:
        case 19:
        case 20:
        case 21:
        case 22:
        case 23:
        case 24:
        case 25:
        case 26:
        case 27:
        case 28:
        case 29:
        case 30:
        case 31:
        case 34:
        case 35:
        case 36:
        case 37:
        case 38:
        case 39:
        case 40:
        case 41:
        case 42:
        case 43:
        case 44:
        case 45:
        case 46:
        case 47:
        case 50:
        case 51:
        case 52:
        case 53:
        case 54:
        case 55:
        case 56:
        case 57:
        case 58:
        case 59:
        case 60:
        case 61:
        case 62:
        case 63:
        case 64:
        case 65:
        case 66:
        case 67:
        case 68:
        case 69:
        case 70:
        case 71:
        case 72:
        case 73:
        case 74:
        case 75:
        case 76:
        case 77:
        case 78:
        case 79:
        default: windowTarget = -272; break;
        }
        if (work->state != 0) {
            /* The title slides in from the left edge, with its text and clip. */
            x1_frame_anchor_set(ZR_ANCHOR_LEFT);
            x1_MoveSlide(&work->window.x, &windowTarget, 3.0f);
            x1_WindowDXMain(&work->window);
            work->box.x = work->window.x + 3;
            work->box.y = work->window.y + 3;
            work->box.style = work->kind;
            work->box.width = work->window.width - 6;
            work->box.height = work->window.height - 6;
            x1_endPrintExtFunc(work->kind, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_SET, &work->box);
            x1_MoveSlide(&work->message.x, &slideTargets[0], 3.0f);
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

/* Prints the text of the help line. The bar spans the picture and its text is laid out from the bar's
 * left end, so the text keeps that edge: a text that crossed the middle would be torn apart by the
 * span. */
/*
 * The help line at the bottom of the U.M.N. database screen: the frame the
 * task starts on builds the window, and from then on every frame points the
 * line at the help text of the entry the cursor is on and slides the window
 * to the height the terminal's current step asks for.
 */
void x1_tskUmnDataBaseInfo(UmnObjectTask *task, void *data) {
    UmnDataBaseInfoWork *work = data;
    int state;
    short slideTarget;

    if (dataBaseTaskSkip(task)) {
        return;
    }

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
        work->window.close_callback_arg = &work->info;
        work->info.x = 0;
        work->window.style = work->color;
        work->window.state = WINDOWDX_STATE_OPEN;
        work->info.y = 0;
        work->info.text = 0;
        x1_frame_anchor_set(ZR_ANCHOR_SPAN);
        x1_WindowDXMain(&work->window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        work->window.state = WINDOWDX_STATE_READY;
        break;
    case UMN_TASK_RUN:
        state = x1_UmnWork.tab_state;
        slideTarget = 386;
        /* Only UMN_STEP_OPEN and UMN_STEP_ACTIVE raise the line to 386; other steps lower it. */
        if (state >= UMN_STEP_ACTIVE + 1) {
            slideTarget = 480;
        } else if (state < UMN_STEP_OPEN) {
            slideTarget = 480;
        }
        if (!x1_StepDrawRun) {
            work->info.text = msg00_1_00A10700[x1_UmnWork.x1_cursor];
        }
        x1_MoveSlide(&work->window.y, &slideTarget, 3.0f);
        /* The help line crosses the picture and slides in from below. */
        x1_frame_anchor_set(ZR_ANCHOR_SPAN);
        x1_WindowDXMain(&work->window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        break;
    }
}

/*
 * The name list of the U.M.N. database: lays out the rows and slides them into
 * the list, to the detail view of the selected row, or back out. While the
 * list is open it also draws each visible row with its text and its list
 * number, and the cursor.
 */
void x1_tskUmnDataBaseName(UmnObjectTask *task, void *data) {
    UmnDataBaseNameWork *work = data;
    short xTarget;
    short yTarget;
    int selected;
    int done;
    int matched;
    int k;
    int i;
    int r;

    if (dataBaseTaskSkip(task)) {
        return;
    }

    switch (task->state) {
    case UMN_TASK_INIT: {

        work->color = 0xFFFF00;
        for (i = 0; i < UMN_DB_NAME_ROWS; i++) {
            int width;

            x1_WindowDXSet(&work->rows[i].window);
            width = 222;
            work->rows[i].window.width = width;
            work->rows[i].window.style = work->color;
            work->rows[i].window.y = 80 + (i / 2) * 48;
            work->rows[i].window.tag_id = x1_text(X1_TEXT_OV02_DATA_BASE_ROW_TAG_TEXT);
            work->rows[i].window.height = 30;
            work->rows[i].window.x = dataBaseNameHiddenX(i, width);
            work->rows[i].window.state = WINDOWDX_STATE_OPEN;
            x1_WindowDXMain(&work->rows[i].window);
            work->rows[i].window.state = WINDOWDX_STATE_READY;
            x1_eNumberSet(&work->rows[i].number, 0);
            work->rows[i].number.x1_digits = 3;
            work->rows[i].number.format = 1;
        }
        x1_eCursolSet(&work->x1_cursor, 0);
        work->count = x1_UmnWork.count;
        if (work->count >= UMN_DB_NAME_SHOWN + 1) {
            work->count = UMN_DB_NAME_SHOWN;
        }
        work->step = UMN_DB_NAME_WAIT;
        work->opened = 0;
        break;
    }
    case UMN_TASK_RUN: {
        if (x1_StepDrawRun) {
            /* The rows where the last pass's slides have reached. */
            for (i = 0; i < work->count; i++) {
                x1_StepShownAgain(&work->rows[i].window.x);
                x1_StepShownAgain(&work->rows[i].window.y);
            }
        }
        /* Slides the rows into the list, then to the detail view or back out. */
        switch (x1_StepDrawRun ? -1 : work->step) {
        case UMN_DB_NAME_WAIT:
        case 1:
            if (x1_UmnWork.tab_state == UMN_DB_STEP_LIST) {
                work->step = UMN_DB_NAME_PLACE;
                work->opened = 1;
                x1_eCursolModeChange(&work->x1_cursor, E_MODE_SHOW_START);
            }
            break;
        case UMN_DB_NAME_PLACE: {
            int selected;

            selected = x1_UmnWork.column + 2 * x1_UmnWork.row;
            for (i = 0; i < work->count; i++) {
                if (selected != i) {
                    work->rows[i].window.y = 80 + (i / 2) * 48;
                    work->rows[i].window.x = dataBaseNameHiddenX(i, work->rows[i].window.width);
                }
            }
            work->step = UMN_DB_NAME_SLIDE_LIST;
        }
            /* fallthrough */
        case UMN_DB_NAME_SLIDE_LIST: {
            int selected;
            int done;

            selected = x1_UmnWork.column + 2 * x1_UmnWork.row;
            done = 0;
            for (i = 0; i < work->count; i++) {
                if (selected == i) {
                    yTarget = 80 + (i / 2) * 48;
                    x1_MoveSlide(&work->rows[i].window.y, &yTarget, 3.0f);
                    if (dataBaseSlideLogical(&work->rows[i].window.y) != yTarget) {
                        continue;
                    }
                    selected = -1;
                }
                xTarget = (work->rows[0].window.width + 16) * (i % 2) + 32;
                x1_MoveSlide(&work->rows[i].window.x, &xTarget, 3.0f);
                if (dataBaseSlideLogical(&work->rows[i].window.x) == xTarget) {
                    done++;
                }
            }
            if (done == work->count) {
                work->step = UMN_DB_NAME_LIST_SHOWN;
                x1_UmnWork.moving = 0;
            }
            break;
        }
        case UMN_DB_NAME_LIST_SHOWN:
            if (x1_UmnWork.tab_state != UMN_STEP_ACTIVE) {
                if (x1_UmnWork.tab_state == UMN_DB_STEP_DETAIL) {
                    work->step = UMN_DB_NAME_SLIDE_DETAIL;
                }
            } else {
                work->step = UMN_DB_NAME_SLIDE_OUT;
            }
            break;
        case UMN_DB_NAME_SLIDE_DETAIL:
        case UMN_DB_NAME_SLIDE_OUT: {
            int selected;
            int matched;
            short xTarget;
            short yTarget;

            selected = x1_UmnWork.column + 2 * x1_UmnWork.row;
            matched = 0;
            for (i = 0; i < work->count; i++) {
                xTarget = dataBaseNameHiddenX(i, work->rows[i].window.width);
                if (work->step == UMN_DB_NAME_SLIDE_DETAIL && selected == i) {
                    xTarget = 272;
                }
                x1_MoveSlide(&work->rows[i].window.x, &xTarget, 3.0f);
                if (dataBaseSlideLogical(&work->rows[i].window.x) == xTarget) {
                    if (work->step == UMN_DB_NAME_SLIDE_DETAIL && selected == i) {
                        yTarget = 32;
                        x1_MoveSlide(&work->rows[i].window.y, &yTarget, 3.0f);
                        if (dataBaseSlideLogical(&work->rows[i].window.y) == yTarget) {
                            matched++;
                        }
                    } else {
                        matched++;
                    }
                }
            }
            if (matched == work->count) {
                if (work->step == UMN_DB_NAME_SLIDE_DETAIL) {
                    work->step = UMN_DB_NAME_DETAIL_SHOWN;
                } else {
                    work->step = UMN_DB_NAME_WAIT;
                }
                x1_UmnWork.moving = 0;
            }
            break;
        }
        case UMN_DB_NAME_DETAIL_SHOWN: {
            int selected;

            if (x1_UmnWork.tab_state == UMN_DB_STEP_LIST) {
                work->step = UMN_DB_NAME_PLACE;
            } else {
                selected = x1_UmnWork.column + 2 * x1_UmnWork.row;
                for (i = 0; i < work->count; i++) {
                    if (selected == i) {
                        work->rows[i].window.x = 272;
                    } else {
                        work->rows[i].window.x = 528 + x1_frame_picture_extend();
                    }
                    work->rows[i].window.y = 32;
                }
            }
            break;
        }
        }
    } break;
    }

    /* Orders the rows with the selected one last, then draws them and the cursor. */
    if (work->opened != 0) {
        int r;
        int *fill;
        int order[12];

        selected = x1_UmnWork.column + 2 * x1_UmnWork.row;
        for (i = 0; i < work->count; i++) {
            r = x1_UmnWork.list_cursor - 2 * x1_UmnWork.row - x1_UmnWork.column + i;
            work->rows[i].id = x1_monster_folder[r];
        }
        fill = order;
        for (i = 0; i < work->count; i++) {
            if (selected != i) {
                *fill++ = i;
            }
        }
        *fill = selected;
        for (i = 0; i < work->count; i++) {
            r = order[i];
            if (work->rows[r].id != 0) {
                work->rows[r].window.style = work->color;
                if (selected == r) {
                    work->rows[r].window.style += 16;
                }
                x1_WindowDXMain(&work->rows[r].window);
                if (!x1_StepDrawRun) {
                    x1_eMessageSet(&work->rows[r].message, x1_UmnGunoDataBaseGet(work->rows[r].id)->unit_name);
                    work->rows[r].message.mode = E_MODE_SHOW_START;
                }
                work->rows[r].message.draw_parameter = work->rows[r].window.style + 2;
                work->rows[r].message.x = work->rows[r].window.x + 19;
                work->rows[r].message.y = work->rows[r].window.y + 3;
                x1_eMessageMain(&work->rows[r].message);
                work->rows[r].number.x = work->rows[r].window.x + 32;
                work->rows[r].number.work = work->rows[r].window.style + 2;
                work->rows[r].number.y = work->rows[r].window.y - 12;
                work->rows[r].number.value = x1_UmnWork.list_cursor - 2 * x1_UmnWork.row - x1_UmnWork.column + order[i] + 1;
                x1_eNumberMain(&work->rows[r].number);
            }
        }
        work->x1_cursor.x = work->rows[selected].window.x + 3;
        work->x1_cursor.work = work->rows[selected].window.style + 2;
        work->x1_cursor.y = work->rows[selected].window.y + 7;
        x1_eCursolMain(&work->x1_cursor);
    }

    x1_xglFontDebugPrintf(16, 96, "name_w %2d", work->step);
}

/*
 * The analysis window of the U.M.N. database: the player opens it with the
 * circle button on an analysed record and closes it again, and the window is
 * driven every frame for as long as it is open.
 */
void x1_tskUmnDataBaseAnalisis(UmnObjectTask *task, void *data) {
    BattleWinAnalysisParams param;
    UmnGunoDataBase *entry;

    if (dataBaseTaskSkip(task)) {
        return;
    }
    /* A draw run draws the analysis window as the last pass left it and changes nothing. */
    if (x1_StepDrawRun) {
        if (UMN_DB_ANALYSIS_OPENED(task) != 0) {
            x1_eBattleWinMain3();
        }
        return;
    }

    switch (UMN_DB_ANALYSIS_STEP(task)) {
    case UMN_DB_ANALYSIS_IDLE:
        UMN_DB_ANALYSIS_OPENED(task) = 0;
        UMN_DB_ANALYSIS_STEP(task) = UMN_DB_ANALYSIS_WAIT;
        /* fallthrough */
    case UMN_DB_ANALYSIS_WAIT:
        if (x1_PadData.half_2a & PAD_CIRCLE) {
            if (x1_UmnWork.tab_state == UMN_DB_STEP_DETAIL) {
                if (x1_UmnWork.database.analysed != 0) {
                    UMN_DB_ANALYSIS_STEP(task) = UMN_DB_ANALYSIS_OPEN;
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                } else {
                    x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                }
            }
        }
        break;
    case UMN_DB_ANALYSIS_OPEN:
        entry = x1_UmnGunoDataBaseGet(x1_UmnWork.entry);
        memset(&param, 0, sizeof(param));
        param.x = 0x70;
        param.y = 0x90;
        param.style = 0xFFFFF0;
        param.name = entry->unit_name;
        param.current_hp = entry->current_hp;
        param.max_hp = entry->max_hp;
        param.weakness_flags = entry->weakness_flags;
        param.tech_points = entry->tech_points;
        param.ether_points = entry->ether_points;
        param.skill_points = entry->skill_points;
        param.experience = entry->experience;
        param.money = entry->money;
        param.item_text = entry->item_name;
        param.rare_item_text = entry->rare_item_name;
        x1_BW3BattleOrDataBase = 1;
        x1_eBattleWinOpen3(&param);
        UMN_DB_ANALYSIS_OPENED(task) = 1;
        UMN_DB_ANALYSIS_STEP(task) = UMN_DB_ANALYSIS_SHOWN;
        /* fallthrough */
    case UMN_DB_ANALYSIS_SHOWN:
        if (x1_UmnWork.tab_state == UMN_DB_STEP_DETAIL && x1_UmnWork.database.model_flag == 0 &&
            !(x1_PadData.half_2a & PAD_MOVE)) {
            break;
        }
        UMN_DB_ANALYSIS_STEP(task) = UMN_DB_ANALYSIS_CLOSE;
        if (x1_PadData.half_2a & PAD_CIRCLE) {
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        }
        break;
    case UMN_DB_ANALYSIS_CLOSE:
        x1_eBattleWinClose3();
        UMN_DB_ANALYSIS_STEP(task) = UMN_DB_ANALYSIS_WAIT;
        break;
    }

    if (UMN_DB_ANALYSIS_OPENED(task) != 0) {
        x1_eBattleWinMain3();
    }
}

/*
 * The top menu of the U.M.N. database: the first frame builds its window and
 * the three entries, then the window slides in, the cursor follows the
 * terminal and the window slides out again when the menu closes.
 */
void x1_tskUmnDataBaseMenu(UmnObjectTask *task, void *data) {
    UmnDataBaseMenuWork *work = data;
    short slideTarget;
    short closeTarget;
    int i;
    int mode;

    mode = x1_UmnWork.mode;
    if (dataBaseTaskSkip(task)) {
        return;
    }
    switch (task->state) {
    case UMN_TASK_INIT:
        work->x = 528;
        work->y = 48;
        work->color = 0x00FFFFF0;
        work->pending = 0;
        x1_WindowDXSet(&work->window);
        work->window.style = work->color;
        work->window.width = 125;
        work->window.height = 78;
        work->info.rows = mode;
        work->window.tag_id = x1_text(X1_TEXT_OV02_DATA_BASE_MENU_TAG_TEXT);
        work->window.close_callback = x1_MenuSelectWindow;
        work->window.close_callback_arg = &work->info;
        work->info.commands = 0;
        work->state = UMN_DB_MENU_IDLE;
        work->opened = 0;
        break;
    case UMN_TASK_RUN:
        if (x1_StepDrawRun) {
            x1_StepShownAgain(&work->window.x);
        }
        switch (x1_StepDrawRun ? -1 : work->state) {
        case UMN_DB_MENU_IDLE:
            work->opened = 0;
            work->state = UMN_DB_MENU_WAIT_OPEN;
            /* fallthrough */
        case UMN_DB_MENU_WAIT_OPEN:
            if (x1_UmnWork.tab_state == UMN_STEP_ACTIVE) {
                work->state = UMN_DB_MENU_BUILD;
            }
            break;
        case UMN_DB_MENU_BUILD:
            for (i = 0; i < UMN_DB_MENU_ENTRIES; i++) {
                work->entries[i].name = text2_2[i];
                if (i == 0 && x1_UmnWork.count == 0) {
                    work->entries[i].locked = 1;
                } else {
                    work->entries[i].locked = 0;
                }
            }
            work->entries[i].name = 0;
            work->pending = 1;
            work->window.x = 528 + x1_frame_picture_extend();
            work->window.y = 176;
            work->info.x1_cursor = x1_UmnWork.x1_cursor;
            work->info.commands = &work->entries[0];
            work->window.state = WINDOWDX_STATE_OPEN;
            x1_WindowDXMain(&work->window);
            work->window.state = WINDOWDX_STATE_READY;
            work->opened = 1;
            work->state = UMN_DB_MENU_SLIDE_IN;
            /* fallthrough */
        case UMN_DB_MENU_SLIDE_IN:
            slideTarget = 192;
            x1_MoveSlide(&work->window.x, &slideTarget, 3.0f);
            if (dataBaseSlideLogical(&work->window.x) == slideTarget) {
                work->state = UMN_DB_MENU_SHOWN;
            }
            break;
        case UMN_DB_MENU_SHOWN:
            work->info.x1_cursor = x1_UmnWork.x1_cursor;
            if (x1_UmnWork.tab_state != UMN_STEP_ACTIVE) {
                work->state = UMN_DB_MENU_SLIDE_OUT;
            } else {
                x1_UmnWork.moving = 0;
            }
            break;
        case UMN_DB_MENU_SLIDE_OUT:
            closeTarget = -125 - x1_frame_picture_extend();
            if ((x1_UmnWork.tab_state >> 4) == (UMN_DB_STEP_KEYWORD_OPEN >> 4)) {
                work->opened = 0;
                work->window.x = -125 - x1_frame_picture_extend();
            } else {
                x1_MoveSlide(&work->window.x, &closeTarget, 3.0f);
                if (dataBaseSlideLogical(&work->window.x) == closeTarget) {
                    work->state = UMN_DB_MENU_IDLE;
                    work->pending = 0;
                }
            }
            break;
        }
        break;
    }
    if (work->opened != 0) {
        if (work->pending != 0) {
            x1_WindowDXMain(&work->window);
        }
    }
}

static const UmnDataBaseArrowSprites dataBaseArrowSpriteTable = {{0x0112, 0x0110}};
static const UmnDataBaseArrowSteps dataBaseArrowStepTable = {{1, -1}};
static const char *text_3_00A10720[5];

/*
 * The extra window of the U.M.N. database: five lines of help text with an
 * arrow sprite at each end. The lines slide in while the terminal shows a
 * record, the square button hides and shows the text and each arrow runs off
 * its own side once the player pages that way.
 */
void x1_tskUmnDataBaseExWin(UmnObjectTask *task, void *data) {
    UmnDataBaseExWinWork *work = data;
    UmnDataBaseArrowSprites arrowSprite;
    short lineTarget[UMN_DB_EXWIN_LINES];
    short arrowTarget[UMN_DB_EXWIN_ARROWS];
    UmnDataBaseArrowSteps arrowStep;
    int buttons;
    int pressed;
    int i;

    if (dataBaseTaskSkip(task)) {
        return;
    }

    switch (task->state) {
    case UMN_TASK_INIT:
        work->color = 0xFFFFF0;
        for (i = 0; i < UMN_DB_EXWIN_LINES; i++) {
            work->lines[i].y = i * 0x18 + 0x120;
            work->lines[i].x = -0xC4;
            x1_eMessageSet(&work->lines[i].message, text_3_00A10720[i]);
            x1_eMessageModeChange(&work->lines[i].message, E_MODE_SHOW_START);
        }
        arrowSprite = dataBaseArrowSpriteTable;
        for (i = 0; i < UMN_DB_EXWIN_ARROWS; i++) {
            x1_eSpriteSet(&work->sprites[i], arrowSprite.id[i]);
            work->sprites[i].x = i * 0x23D - 0x2D;
            work->sprites[i].work = work->color;
            work->drift[i] = 0;
            work->sprites[i].y = 0xD6;
        }
        work->opened = 0;
        work->textShown = 1;
        work->step = 0;
        break;
    case UMN_TASK_RUN: {
        for (i = 0; i < UMN_DB_EXWIN_LINES; i++) {
            lineTarget[i] = -0xC4;
        }
        arrowTarget[0] = -0x2D;
        arrowTarget[1] = 0x210;
        if (x1_UmnWork.tab_state == UMN_DB_STEP_DETAIL) {
            for (i = 0; i < UMN_DB_EXWIN_LINES; i++) {
                lineTarget[i] = 0x10;
            }
            arrowTarget[0] = 8;
            arrowTarget[1] = 0x1DB;
            if (!x1_StepDrawRun) {
                buttons = x1_PadData.half_2a;
                if (buttons & PAD_SQUARE) {
                    work->textShown ^= 1;
                    buttons = x1_PadData.half_2a;
                }
                pressed = buttons & 0xFFFF;
                if (pressed == PAD_L1) {
                    work->drift[0] = -6;
                }
                if (pressed == PAD_R1) {
                    work->drift[1] = 6;
                }
            }
        } else if (!x1_StepDrawRun) {
            work->textShown = 1;
        }
        /* The help lines slide in from the left edge. */
        x1_frame_anchor_set(ZR_ANCHOR_LEFT);
        for (i = 0; i < UMN_DB_EXWIN_LINES; i++) {
            x1_MoveSlide(&work->lines[i].x, &lineTarget[i], 3.0f);
            work->lines[i].message.x = work->lines[i].x;
            work->lines[i].message.y = work->lines[i].y;
            work->lines[i].message.draw_parameter = work->color;
            if (i == UMN_DB_EXWIN_LINES - 1) {
                if (x1_UmnWork.database.analysed != 0) {
                    work->lines[i].message.color_b = 0x80;
                    work->lines[i].message.color_g = 0x80;
                    work->lines[i].message.color_r = 0x80;
                } else {
                    work->lines[i].message.color_b = 0x40;
                    work->lines[i].message.color_g = 0x40;
                    work->lines[i].message.color_r = 0x40;
                }
            }
            if (work->textShown != 0) {
                x1_eMessageMain(&work->lines[i].message);
            }
        }
        for (i = 0; i < UMN_DB_EXWIN_ARROWS; i++) {
            /* The first arrow runs off the left edge and the second one off the right edge. */
            x1_frame_anchor_set(i == 0 ? ZR_ANCHOR_LEFT : ZR_ANCHOR_RIGHT);
            if (x1_StepDrawRun) {
                /* The arrow where the last pass's move and drift have reached. */
                x1_StepShownAgain(&work->sprites[i].x);
            } else {
                short before = x1_StepShownLogical(&work->sprites[i].x);

                if (work->drift[i] != 0) {
                    arrowStep = dataBaseArrowStepTable;
                    work->drift[i] += arrowStep.step[i];
                }
                x1_MoveSlide(&work->sprites[i].x, &arrowTarget[i], 3.0f);
                /* The drift is part of the same step: the picture shows both of the way. */
                x1_StepShownMove(&work->sprites[i].x, before,
                                 (short)(dataBaseSlideLogical(&work->sprites[i].x) + work->drift[i]));
            }
            x1_eSpriteMain(&work->sprites[i]);
        }
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
    } break;
    }
}

static char msg00_4[16];

/*
 * The keyword screen of the U.M.N. database: the frame the task starts on
 * builds the database page and the counter row, and from then on the screen
 * waits for the terminal to reach the keyword step, drives the page while it
 * is there and slides the counter row in and out again.
 */
void x1_tskUmnDataBaseKeyWord(UmnObjectTask *task, void *data) {
    UmnDataBaseKeyWordWork *work = data;
    short slideTarget;

    if (dataBaseTaskSkip(task)) {
        return;
    }

    switch (task->state) {
    case UMN_TASK_INIT:
        work->color = 0x00F00000;
        x1_tyaUmlDispParamReset(&work->disp.display, 0);
        work->disp.window = &work->window;
        work->disp.menu = &work->list;
        work->disp.cursorA = &work->selectCursor;
        work->disp.cursorB = &work->indexCursor;
        work->disp.display.render_x = 1808;
        work->disp.display.render_width = 480;
        work->disp.display.render_y = 1920;
        work->disp.display.color = work->color;
        work->disp.display.render_height = 314;
        work->x = UMN_KEYWORD_HIDDEN_X;
        work->y = 48;
        x1_eRibbonSet(&work->ribbon, 3);
        work->ribbon.width = 256;
        work->ribbon.height = 24;
        x1_eTagFontSet(&work->tag, x1_text(X1_TEXT_OV02_UMN_GUNO_DATA_BASE_GET_DATA_BASE_NUMBER_TAG_TEXT));
        x1_eNumberSet(&work->number, 0);
        x1_eMessageSet(&work->message, msg00_4);
        work->message.mode = E_MODE_SHOW_START;
        work->step = UMN_DB_KEYWORD_IDLE;
        work->active = 0;
        break;
    case UMN_TASK_RUN:
        switch (x1_StepDrawRun ? -1 : work->step) {
        case UMN_DB_KEYWORD_IDLE:
            work->active = 0;
            work->disp.state = 0;
            /* fallthrough */
        case UMN_DB_KEYWORD_WAIT:
            if (x1_UmnWork.tab_state == UMN_DB_STEP_KEYWORD) {
                work->step = UMN_DB_KEYWORD_OPEN;
            }
            break;
        case UMN_DB_KEYWORD_OPEN:
            work->active = 1;
            work->step = UMN_DB_KEYWORD_SHOWN;
            work->visible = 1;
            work->messageShown = 1;
            /* fallthrough */
        case UMN_DB_KEYWORD_SHOWN:
            if (x1_UmnWork.tab_state == UMN_STEP_ACTIVE && x1_UmnWork.database.data_base_result == 1) {
                work->step = UMN_DB_KEYWORD_IDLE;
            }
            break;
        }

        if (work->active != 0) {
            if (x1_StepDrawRun) {
                /* The page where the last pass left it, its scroll where the picture has reached. */
                (void)x1_tyaUmlDatabaseMain(&work->disp);
            } else {
                if (work->disp.fileIndex >= 0) {
                    if (x1_PadData.half_2a & PAD_CIRCLE) {
                        work->messageShown = 0;
                    }
                    if (x1_PadData.half_2a & PAD_CROSS) {
                        work->messageShown = 1;
                    }
                }
                x1_UmnWork.database.data_base_result = x1_tyaUmlDatabaseMain(&work->disp);
                work->indexNo = work->disp.fileIndex;
                work->selectNo = work->disp.foundCount;
            }
            if (work->messageShown != 0) {
                work->message.x = 48;
                work->message.y = 416;
                work->message.draw_parameter = work->color + 15;
                x1_eMessageMain(&work->message);
            }
        }

        if (work->visible != 0) {
            slideTarget = UMN_KEYWORD_HIDDEN_X;
            /* Only the terminal's keyword steps keep the row on screen. */
            if (x1_UmnWork.tab_state >> 4 == UMN_DB_STEP_KEYWORD_OPEN >> 4) {
                slideTarget = 0;
            }
            x1_MoveSlide(&work->x, &slideTarget, 3.0f);
            if (!x1_StepDrawRun && dataBaseSlideLogical(&work->x) == UMN_KEYWORD_HIDDEN_X) {
                work->visible = 0;
            }
            work->y = 48;
            /* The counter row slides in from the left edge. */
            x1_frame_anchor_set(ZR_ANCHOR_LEFT);
            work->ribbon.x = work->x;
            work->ribbon.y = work->y;
            work->ribbon.work = work->color;
            x1_eRibbonMain(&work->ribbon);
            work->tag.x = work->x + 166;
            work->tag.y = work->y + 4;
            work->tag.work = work->ribbon.work + 1;
            x1_eTagFontMain(&work->tag);
            work->number.x = work->tag.x + 41;
            work->number.y = work->tag.y;
            work->number.work = work->tag.work;
            work->number.value = (work->selectNo << 16) + (unsigned short)work->indexNo;
            work->number.format = 3;
            work->number.x1_digits = 3;
            x1_eNumberMain(&work->number);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        }
        break;
    }
}

/*
 * Model unit callback for the record model: sets its initial transform, opens
 * it while the detail step is shown and closes it when that step ends. Once it
 * is hidden, taskPhase is set to -1.
 */
void x1_UmnDataBaseModel(MenuModelUnit *work, void *context) {
    Actor *model = work->x1_actor;

    /* A draw run (main/step_loop.h) moves nothing of the model. */
    if (x1_StepDrawRun) {
        return;
    }

    if (model == 0) {
        if (x1_UmnWork.database.model_flag != 0) {
            x1_MenuModelUnitBreak(work);
            x1_UmnWork.database.model_flag = 0;
        }
    }

    if (work->active != 0) {
        ActorMenuControl *xform = &model->menu;

        if (x1_UmnWork.tab_state != UMN_DB_STEP_DETAIL) {
            if (work->extFuncFlag != UMN_DB_MODEL_DONE) {
                work->extFuncFlag = UMN_DB_MODEL_CLOSE;
            }
        }
        if (x1_UmnWork.database.model_flag != 0) {
            work->extFuncFlag = UMN_DB_MODEL_CLOSE;
            x1_UmnWork.database.model_flag = 0;
        }
        x1_MenuModelControl(work);
        switch (work->extFuncFlag) {
        case UMN_DB_MODEL_INIT: {
            /* The model is moved by its own position so that it turns about its origin, at half size. */
            xform->offset.x = -xform->position.x;
            xform->offset.y = -xform->position.y;
            xform->offset.z = -xform->position.z;
            xform->scale.z = 0.5f;
            xform->scale.y = 0.5f;
            xform->scale.x = 0.5f;
            work->extFuncFlag = UMN_DB_MODEL_OPEN;
        }
            /* fallthrough */
        case UMN_DB_MODEL_OPEN:
            x1_MenuModelUnitOpen(work, 2);
            work->extFuncFlag = UMN_DB_MODEL_SHOWN;
            break;
        case UMN_DB_MODEL_SHOWN: break;
        case UMN_DB_MODEL_CLOSE:
            x1_MenuModelUnitOpen(work, 1);
            work->extFuncFlag = UMN_DB_MODEL_CLOSING;
            /* fallthrough */
        case UMN_DB_MODEL_CLOSING:
            if (xform->transparency == 0.0f) {
                work->extFuncFlag = UMN_DB_MODEL_DONE;
            case UMN_DB_MODEL_DONE: work->taskPhase = -1;
            }
            break;
        }
    }
}

/*
 * The U.M.N. database terminal: it starts the seven screens of the database on
 * the first frame, keeps the folder of records the player may look up, and
 * drives the top menu, the name list and the record display from the pad.
 */
void x1_UmnDataBase(void) {
    int found;
    int id;
    unsigned char *work;
    signed char moved;
    int first;
    int repeats;
    int steps;
    int column;

    /* A draw run (main/step_loop.h) changes nothing: the tasks draw. */
    if (x1_StepDrawRun) {
        x1_xglFontDebugHex(0, 0x40, x1_UmnWork.tab_state, 2);
        x1_xglFontDebugPrintf(0x10, 0x18, x1_dataBaseEntryDebugFormat, x1_UmnWork.entry);
        x1_xglFontDebugPrintf(0x10, 0x20, x1_dataBaseListCursorDebugFormat, x1_UmnWork.list_cursor, x1_UmnWork.count);
        x1_xglFontDebugPrintf(0x10, 0x28, x1_dataBaseColumnRowDebugFormat, x1_UmnWork.column, x1_UmnWork.row,
                              x1_UmnWork.rows);
        x1_xglFontDebugPrintf(0x10, 0x30, x1_dataBaseMovingDebugFormat, x1_UmnWork.moving);
        return;
    }
    switch (x1_UmnWork.tab_state) {
    case UMN_STEP_INIT:
        found = 0;
        /* The original placed the blocks with its sizes (0x3C8, 0x350, 0x2220, 0x7CC, 0x1C8 bytes). */
        work = x1_UmnWorkAlign(x1_UmnWorkEnd);
        x1_UmnObjectTaskCreate(x1_tskUmnDataBasePas, work);
        work = x1_UmnWorkAlign(work + sizeof(UmnDataBasePasWork));
        x1_UmnObjectTaskCreate(x1_tskUmnDataBaseInfo, work);
        work = x1_UmnWorkAlign(work + sizeof(UmnDataBaseInfoWork));
        x1_UmnObjectTaskCreate(x1_tskUmnDataBaseName, work);
        work = x1_UmnWorkAlign(work + sizeof(UmnDataBaseNameWork));
        x1_UmnObjectTaskCreate(x1_tskUmnDataBaseMenu, work);
        work = x1_UmnWorkAlign(work + sizeof(UmnDataBaseMenuWork));
        x1_UmnObjectTaskCreate(x1_tskUmnDataBaseExWin, work);
        work = x1_UmnWorkAlign(work + sizeof(UmnDataBaseExWinWork));
        x1_UmnObjectTaskCreate(x1_tskUmnDataBaseKeyWord, work);
        x1_UmnObjectTaskCreate(x1_tskUmnDataBaseAnalisis, 0);
        memset(x1_monster_folder, 0, 0x80);
        for (id = UMN_DB_FIRST_ID; id < UMN_DB_FIRST_ID + UMN_DB_ENTRY_COUNT; id++) {
            if (x1_UmnDataBaseMonsterCheck(id) != 0) {
                x1_monster_folder[found] = id;
                found++;
            }
        }
        x1_UmnWork.count = found;
        x1_UmnWork.rows = (x1_UmnWork.count - 1) / 2 + 1;
        if (x1_UmnWork.rows >= UMN_DB_LIST_ROWS_MAX + 1) {
            x1_UmnWork.rows = UMN_DB_LIST_ROWS_MAX;
        }
        x1_UmnWork.tab_state = UMN_STEP_OPEN;
        break;
    case UMN_STEP_OPEN:
        x1_UmnWork.tab_state = UMN_STEP_ACTIVE;
        x1_UmnWork.wait = UMN_WAIT_OPEN;
        x1_UmnWork.x1_cursor = 0;
        /* fallthrough */
    case UMN_STEP_ACTIVE:
        if (x1_UmnWork.wait == 0) {
            x1_UmnWork.x1_cursor = x1_MenuSelectMove(x1_UmnWork.x1_cursor, UMN_DB_MENU_ENTRIES, 0);
            if (x1_PadData.half_2a & PAD_CIRCLE) {
                switch (x1_UmnWork.x1_cursor) {
                case UMN_DB_MENU_LIST:
                    if (x1_UmnWork.count == 0) {
                        x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                    } else {
                        x1_UmnWork.tab_state = UMN_DB_STEP_LIST_OPEN;
                        x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                    }
                    break;
                case UMN_DB_MENU_KEYWORD:
                    x1_UmnWork.tab_state = UMN_DB_STEP_KEYWORD_OPEN;
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                    break;
                case UMN_DB_MENU_EXIT:
                    x1_UmnWork.tab_state = UMN_STEP_LEAVE;
                    x1_UmnWork.wait = UMN_WAIT_LEAVE;
                    x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                    break;
                }
            }
            if (x1_PadData.half_2a & PAD_CROSS) {
                x1_UmnWork.tab_state = UMN_STEP_LEAVE;
                x1_UmnWork.wait = UMN_WAIT_LEAVE;
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            }
        }
        break;
    case UMN_DB_STEP_LIST_OPEN:
        x1_UmnWork.column = 0;
        x1_UmnWork.row = 0;
        x1_UmnWork.entry = x1_monster_folder[0];
        x1_UmnWork.scroll = 0;
        x1_UmnWork.list_cursor = 0;
        x1_UmnWork.database.analysed = x1_UmnDataBaseAnalisisCheck(x1_UmnWork.entry);
        x1_UmnWork.tab_state = UMN_DB_STEP_LIST;
        x1_UmnWork.wait = UMN_WAIT_OPEN;
        x1_UmnWork.moving = 1;
        /* fallthrough */
    /* List step: the pad moves the cursor over the records; circle opens the detail view. */
    case UMN_DB_STEP_LIST:
        if (x1_UmnWork.wait_or_moving == 0) {
            repeats = 1;
            moved = 0;
            switch (x1_PadData.mappedRepeat) {
            case PAD_UP:
                repeats = 2;
                moved = -1;
                break;
            case PAD_LEFT: moved = -1; break;
            case PAD_DOWN:
                repeats = 2;
                /* fallthrough */
            case PAD_RIGHT: moved = 1; break;
            }
            if (moved != 0) {
                first = 1;
                for (steps = 0; steps < repeats; steps++) {
                    x1_UmnWork.list_cursor += moved;
                    if (x1_UmnWork.list_cursor < 0) {
                        x1_UmnWork.list_cursor = 0;
                        moved = 0;
                    } else if (x1_UmnWork.list_cursor > x1_UmnWork.count - 1) {
                        x1_UmnWork.list_cursor = x1_UmnWork.count - 1;
                        moved = 0;
                    }
                    column = x1_UmnWork.list_cursor & 1;
                    x1_UmnWork.column = column;
                    if (moved < 0) {
                        if (x1_UmnWork.column != 0) {
                            if (x1_UmnWork.row == 0) {
                                x1_UmnWork.scroll--;
                            } else {
                                x1_UmnWork.row--;
                            }
                        }
                    } else if (moved > 0) {
                        if (x1_UmnWork.column == 0) {
                            if (x1_UmnWork.row == 5) {
                                x1_UmnWork.scroll++;
                            } else {
                                x1_UmnWork.row++;
                            }
                        }
                    } else {
                        continue;
                    }
                    if (first != 0) {
                        x1_xglSoundEffectNormalID(SE_CURSOR, 0);
                    }
                    first = 0;
                }
                x1_UmnWork.entry = x1_monster_folder[x1_UmnWork.list_cursor];
                x1_UmnWork.database.analysed = x1_UmnDataBaseAnalisisCheck(x1_UmnWork.entry);
            }
            if (x1_PadData.half_2a & PAD_CIRCLE) {
                x1_UmnWork.tab_state = UMN_DB_STEP_DETAIL_OPEN;
                x1_xglSoundEffectNormalID(SE_DECIDE, 0);
            }
            if (x1_PadData.half_2a & PAD_CROSS) {
                x1_UmnWork.tab_state = UMN_STEP_ACTIVE;
                x1_UmnWork.wait = UMN_WAIT_OPEN;
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            }
        }
        break;
    /* Detail step: L1 and R1 page through the records; cross returns to the list. */
    case UMN_DB_STEP_DETAIL_OPEN:
        if (x1_UmnModelUkn != 0) {
            break;
        }
        x1_MenuModelMemorySet(1);
        x1_UmnWork.database.model_flag = 0;
        x1_UmnWork.tab_state = UMN_DB_STEP_DETAIL;
        x1_UmnWork.wait = UMN_WAIT_OPEN;
        x1_UmnWork.moving = 1;
        /* fallthrough */
    case UMN_DB_STEP_DETAIL:
        if (x1_UmnWork.wait_or_moving == 0) {
            if (x1_UmnWork.count >= 2) {
                if (x1_PadData.half_2a == PAD_L1) {
                    if (x1_UmnWork.list_cursor == 0) {
                        x1_UmnWork.list_cursor = x1_UmnWork.count - 1;
                        x1_UmnWork.column = x1_UmnWork.list_cursor & 1;
                        x1_UmnWork.row = x1_UmnWork.rows - 1;
                    } else {
                        x1_UmnWork.list_cursor--;
                        if (x1_UmnWork.column == 1) {
                            x1_UmnWork.column--;
                        } else {
                            x1_UmnWork.column = 1;
                            if (x1_UmnWork.row > 0) {
                                x1_UmnWork.row--;
                            } else {
                                x1_UmnWork.scroll--;
                            }
                        }
                    }
                    x1_UmnWork.entry = x1_monster_folder[x1_UmnWork.list_cursor];
                    x1_UmnWork.database.analysed = x1_UmnDataBaseAnalisisCheck(x1_UmnWork.entry);
                    x1_UmnWork.database.model_flag = 1;
                    x1_xglSoundEffectNormalID(SE_CURSOR, 0);
                }
                if (x1_PadData.half_2a == PAD_R1) {
                    if (x1_UmnWork.list_cursor == x1_UmnWork.count - 1) {
                        x1_UmnWork.list_cursor = 0;
                        x1_UmnWork.column = 0;
                        x1_UmnWork.row = 0;
                    } else {
                        x1_UmnWork.list_cursor++;
                        if (x1_UmnWork.column == 0) {
                            x1_UmnWork.column++;
                        } else {
                            x1_UmnWork.column = 0;
                            if (x1_UmnWork.row < x1_UmnWork.rows - 1) {
                                x1_UmnWork.row++;
                            } else {
                                x1_UmnWork.scroll++;
                            }
                        }
                    }
                    x1_UmnWork.entry = x1_monster_folder[x1_UmnWork.list_cursor];
                    x1_UmnWork.database.analysed = x1_UmnDataBaseAnalisisCheck(x1_UmnWork.entry);
                    x1_UmnWork.database.model_flag = 1;
                    x1_xglSoundEffectNormalID(SE_CURSOR, 0);
                }
            }
            if (x1_PadData.half_2a == PAD_CROSS) {
                x1_UmnWork.tab_state = UMN_DB_STEP_LIST;
                x1_UmnWork.moving = 1;
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            }
        }
        if (x1_UmnModelSon == 0) {
            x1_MenuModelCreate(&x1_UmnModelSon, x1_UmnWork.entry);
            x1_MenuModelExtFuncSet(x1_UmnModelSon, x1_UmnDataBaseModel, 0);
        }
        break;
    case UMN_DB_STEP_KEYWORD_OPEN:
        x1_UmnWork.tab_state = UMN_DB_STEP_KEYWORD;
        x1_UmnWork.database.data_base_result = 0;
        /* fallthrough */
    case UMN_DB_STEP_KEYWORD:
        if (x1_UmnWork.database.data_base_result == 1) {
            x1_UmnWork.tab_state = UMN_STEP_ACTIVE;
            x1_UmnWork.wait = UMN_WAIT_OPEN;
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        }
        break;
    /* Leaving waits for the record model to finish before returning to the top level. */
    case UMN_STEP_LEAVE:
        if (x1_UmnModelSon != 0) {
            if (x1_UmnModelSon->taskPhase == 0xFF) {
                x1_UmnModelSon = 0;
            }
            break;
        }
        x1_UmnWork.tab_state = UMN_STEP_LEAVE_WAIT;
        /* fallthrough */
    case UMN_STEP_LEAVE_WAIT:
        if (x1_UmnWork.wait == 0) {
            x1_MenuModelMemorySet(0);
            x1_UmnChangeTopLevel(0);
        }
        break;
    }

    if (x1_UmnWork.wait != 0) {
        x1_UmnWork.wait--;
    }
    x1_xglFontDebugHex(0, 0x40, x1_UmnWork.tab_state, 2);
    x1_xglFontDebugPrintf(0x10, 0x18, x1_dataBaseEntryDebugFormat, x1_UmnWork.entry);
    x1_xglFontDebugPrintf(0x10, 0x20, x1_dataBaseListCursorDebugFormat, x1_UmnWork.list_cursor, x1_UmnWork.count);
    x1_xglFontDebugPrintf(0x10, 0x28, x1_dataBaseColumnRowDebugFormat, x1_UmnWork.column, x1_UmnWork.row, x1_UmnWork.rows);
    x1_xglFontDebugPrintf(0x10, 0x30, x1_dataBaseMovingDebugFormat, x1_UmnWork.moving);
}

int x1_UmnDataBaseDrawable(void);

/* 1 while the database screen can draw on a draw run (main/step_loop.h): every state of it can. */
int x1_UmnDataBaseDrawable(void) {
    return x1_UmnWork.mode == UMN_MODE_DATA_BASE && x1_UmnWork.tab_state != UMN_STEP_INIT;
}

static const char *msg00_1_00A10700[3] = {
    X1_TEXT_CELL(X1_TEXT_OV02_DATA_BASE_GNOSIS_HELP_TEXT),
    X1_TEXT_CELL(X1_TEXT_OV02_DATA_BASE_KEYWORD_HELP_TEXT),
    X1_TEXT_CELL(X1_TEXT_OV02_DATA_BASE_CANCEL_HELP_TEXT),
};
static const char *text_3_00A10720[5] = {
    X1_TEXT_CELL(X1_TEXT_OV02_DATA_BASE_ZOOM_OUT_HINT_TEXT),
    X1_TEXT_CELL(X1_TEXT_OV02_DATA_BASE_ZOOM_IN_HINT_TEXT),
    X1_TEXT_CELL(X1_TEXT_OV02_DATA_BASE_ROTATE_HINT_TEXT),
    X1_TEXT_CELL(X1_TEXT_OV02_DATA_BASE_TURN_MENU_OFF_HINT_TEXT),
    X1_TEXT_CELL(X1_TEXT_OV02_DATA_BASE_ANALYSIS_INFO_HINT_TEXT),
};
static char msg00_4[16] = X1_TEXT_ARRAY(X1_TEXT_OV02_UMN_GUNO_DATA_BASE_GET_MSG00_4);

static const char *msg00_0_00A106F8 = X1_TEXT_CELL(X1_TEXT_OV02_DATABASE_TITLE_TEXT);

static const char *text2_2[3] = {X1_TEXT_CELL(X1_TEXT_OV02_DATABASE_GNOSIS_LABEL),
                                 X1_TEXT_CELL(X1_TEXT_OV02_DATABASE_KEYWORDS_LABEL),
                                 X1_TEXT_CELL(X1_TEXT_OV02_DATABASE_CANCEL_LABEL)};

unsigned short x1_monster_folder[128] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

const char x1_dataBaseEntryDebugFormat[8] = "id %2d";

const char x1_dataBaseListCursorDebugFormat[8] = "%2d/%2d";

const char x1_dataBaseColumnRowDebugFormat[16] = "%2d/%2d/";

const char x1_dataBaseMovingDebugFormat[16] = "st=%2d";

/* TEXT: cells of the tables of this file that x1_text_mount fills. */
static const X1TextCell x1_text_cells[] = {
    X1_TEXT_POINTER_CELL(msg00_1_00A10700[0], X1_TEXT_OV02_DATA_BASE_GNOSIS_HELP_TEXT),
    X1_TEXT_POINTER_CELL(msg00_1_00A10700[1], X1_TEXT_OV02_DATA_BASE_KEYWORD_HELP_TEXT),
    X1_TEXT_POINTER_CELL(msg00_1_00A10700[2], X1_TEXT_OV02_DATA_BASE_CANCEL_HELP_TEXT),
    X1_TEXT_POINTER_CELL(text_3_00A10720[0], X1_TEXT_OV02_DATA_BASE_ZOOM_OUT_HINT_TEXT),
    X1_TEXT_POINTER_CELL(text_3_00A10720[1], X1_TEXT_OV02_DATA_BASE_ZOOM_IN_HINT_TEXT),
    X1_TEXT_POINTER_CELL(text_3_00A10720[2], X1_TEXT_OV02_DATA_BASE_ROTATE_HINT_TEXT),
    X1_TEXT_POINTER_CELL(text_3_00A10720[3], X1_TEXT_OV02_DATA_BASE_TURN_MENU_OFF_HINT_TEXT),
    X1_TEXT_POINTER_CELL(text_3_00A10720[4], X1_TEXT_OV02_DATA_BASE_ANALYSIS_INFO_HINT_TEXT),
    X1_TEXT_ARRAY_CELL(msg00_4, X1_TEXT_OV02_UMN_GUNO_DATA_BASE_GET_MSG00_4),
    X1_TEXT_POINTER_CELL(msg00_0_00A106F8, X1_TEXT_OV02_DATABASE_TITLE_TEXT),
    X1_TEXT_POINTER_CELL(text2_2[0], X1_TEXT_OV02_DATABASE_GNOSIS_LABEL),
    X1_TEXT_POINTER_CELL(text2_2[1], X1_TEXT_OV02_DATABASE_KEYWORDS_LABEL),
    X1_TEXT_POINTER_CELL(text2_2[2], X1_TEXT_OV02_DATABASE_CANCEL_LABEL),
};
X1_TEXT_CELLS(x1_text_cells)
