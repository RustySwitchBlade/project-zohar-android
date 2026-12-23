/*
 * OV02 original TU 9: 0x00a05738..0x00a097d8 (10 functions)
 */
#include "common.h"
#include "main/step_loop.h"

#include "shared.h"
#include "main/e_battle_win_open.h"
#include "main/e_message.h"
#include "main/e_number_main.h"
#include "main/end_print.h"
#include "main/menu_1.h"
#include "main/menu_model.h"
#include "main/menu_para_pt_rate_get.h"
#include "main/menu_top_command_check.h"
#include "main/xgl_dma.h"
#include "main/xgl_font.h"
#include "main/xgl_sound.h"
#include "main/data.h"
#include "main/window_tex_load.h"
#include "ov02/ov02.h"
#include "ov02/tya_uml.h"
#include "ov02/title_hdd_install.h"
#include "ov02/tsk_umn_mail_pas.h"
#include "ov02/tsk_umn_object_task_main.h"
#include "ov02/umn_event_text_symbol_check.h"
#include "ov02/umn_procurator.h"
#include "x1_frame.h"
#include "x1_text.h"

/* Captions of the mail title bar (Mail, Folder, Read, Reply, History). */
#define UMN_MAIL_CAPTIONS 5
/* Bytes of the info line's text buffer. */
#define UMN_MAIL_INFO_TEXT_SIZE 0x100
/* Mails 0..80 are the roots the history tree is searched from. */
#define UMN_MAIL_HISTORY_ROOTS 81
/* Reply id that marks an unused reply slot in UmnWork.reply_ids. */
#define UMN_MAIL_REPLY_NONE 0xFF

/* Folder: records kept, records on screen (a fifth one scrolls in), record pitch and scroll speed in pixels. */
#define UMN_MAIL_FOLDER_RECORDS 6
#define UMN_MAIL_FOLDER_VISIBLE 4
#define UMN_MAIL_FOLDER_TOP 96
#define UMN_MAIL_FOLDER_PITCH 64
#define UMN_MAIL_FOLDER_SCROLL_SPEED 8
#define UMN_MAIL_FOLDER_HIDDEN_X (-448)
/* Entries of the mail menu (read, history, attachment, back) and of the reply confirmation. */
#define UMN_MAIL_MENU_ENTRIES 4
#define UMN_MAIL_CONFIRM_ENTRIES 2
/* Sprites of the folder rows (sprite sheet ids). */
#define UMN_MAIL_SPRITE_UNREAD 5128
#define UMN_MAIL_SPRITE_REPLY 5129
#define UMN_MAIL_SPRITE_READ 5130
#define UMN_MAIL_SPRITE_ATTACH 5126
#define UMN_MAIL_SPRITE_NO_ATTACH 5127
/* Brightness of the dimmed ex-window texts. */
#define UMN_MAIL_TEXT_DIM 64

/* UmnWork.tab_state steps of the mail screen beyond the common UMN_STEP_*. */
#define UMN_MAIL_STEP_SWITCH_OPEN 0x10
#define UMN_MAIL_STEP_SWITCH 0x11
#define UMN_MAIL_STEP_FOLDER_OPEN 0x20
#define UMN_MAIL_STEP_FOLDER 0x21
#define UMN_MAIL_STEP_MENU_OPEN 0x30
#define UMN_MAIL_STEP_MENU 0x31
#define UMN_MAIL_STEP_READ_WAIT 0x35
#define UMN_MAIL_STEP_READ_OPEN 0x40
#define UMN_MAIL_STEP_READ 0x41
#define UMN_MAIL_STEP_REPLY_OPEN 0x50
#define UMN_MAIL_STEP_REPLY_SELECT 0x51
#define UMN_MAIL_STEP_REPLY_CONFIRM_OPEN 0x52
#define UMN_MAIL_STEP_REPLY_CONFIRM 0x53
#define UMN_MAIL_STEP_REPLY_SEND 0x54
#define UMN_MAIL_STEP_REPLY_DONE 0x55
#define UMN_MAIL_STEP_ATTACH_OPEN 0x60
#define UMN_MAIL_STEP_ATTACH_DONE 0x61
#define UMN_MAIL_STEP_EVENT 0x80

/* UmnWork.cursor on the mail menu. */
enum { UMN_MAIL_MENU_READ, UMN_MAIL_MENU_HISTORY, UMN_MAIL_MENU_ATTACH, UMN_MAIL_MENU_BACK };

/* tskUmnMailFolder states (UmnMailFolderWork.state). */
enum {
    UMN_MAIL_FOLDER_IDLE = 0,
    UMN_MAIL_FOLDER_WAIT = 10,
    UMN_MAIL_FOLDER_SLIDE_IN = 20,
    UMN_MAIL_FOLDER_LIST = 30,
    UMN_MAIL_FOLDER_SCROLL_START = 32,
    UMN_MAIL_FOLDER_SCROLL = 34,
    UMN_MAIL_FOLDER_SLIDE_MENU = 40,
    UMN_MAIL_FOLDER_SLIDE_OUT = 42,
    UMN_MAIL_FOLDER_MENU = 45,
    UMN_MAIL_FOLDER_FOCUS = 50,
    UMN_MAIL_FOLDER_FOCUSED = 60,
    UMN_MAIL_FOLDER_HIDE_FOCUSED = 70,
    UMN_MAIL_FOLDER_HIDDEN = 80,
    UMN_MAIL_FOLDER_CLEAR = 90
};

/* tskUmnMailDisp steps (UmnMailDispWork.step). */
enum {
    UMN_MAIL_DISP_IDLE = 0,
    UMN_MAIL_DISP_WAIT = 10,
    UMN_MAIL_DISP_WAIT_MODEL = 20,
    UMN_MAIL_DISP_OPEN = 30,
    UMN_MAIL_DISP_SHOWN = 40,
    UMN_MAIL_DISP_CLOSE = 50,
    UMN_MAIL_DISP_NAME_PREPARE = 60,
    UMN_MAIL_DISP_NAME_OPEN = 70,
    UMN_MAIL_DISP_NAME_SHOWN = 80
};

/* UmnMailDispWork.scrol_type: how the text window is being scrolled. */
enum {
    UMN_MAIL_SCROLL_NONE,
    UMN_MAIL_SCROLL_LINE_UP,
    UMN_MAIL_SCROLL_LINE_DOWN,
    UMN_MAIL_SCROLL_PAGE_UP,
    UMN_MAIL_SCROLL_PAGE_DOWN,
    UMN_MAIL_SCROLL_TOP,
    UMN_MAIL_SCROLL_BOTTOM,
    UMN_MAIL_SCROLL_NEXT_COLUMN
};

/* tskUmnMailHensin steps (UmnMailHensinWork.step). */
enum {
    UMN_MAIL_HENSIN_IDLE = 0,
    UMN_MAIL_HENSIN_WAIT = 10,
    UMN_MAIL_HENSIN_SLIDE_IN = 20,
    UMN_MAIL_HENSIN_SHOWN = 30,
    UMN_MAIL_HENSIN_SLIDE_OUT = 40
};

/* tskUmnMailMenu states (UmnMailMenuWork.state). */
enum {
    UMN_MAIL_MENU_IDLE = 0,
    UMN_MAIL_MENU_WAIT = 10,
    UMN_MAIL_MENU_SLIDE_IN = 20,
    UMN_MAIL_MENU_SHOWN = 30,
    UMN_MAIL_MENU_SLIDE_OUT = 40,
    UMN_MAIL_CONFIRM_SLIDE_IN = 50,
    UMN_MAIL_CONFIRM_SHOWN = 60,
    UMN_MAIL_CONFIRM_SLIDE_OUT = 70
};

typedef struct UmnMailPasWork {
    unsigned char unmodeled_00;
    unsigned char state;
    unsigned char unmodeled_02[2];
    int color;
    WindowDX window;
    EMessageParam messages[UMN_MAIL_CAPTIONS];
    unsigned char unmodeled_2f0[0x3bc - 0x2f0];
    WindowDXRect box;
} UmnMailPasWork;
struct UmnMailInfoWork {
    unsigned char mode;
    unsigned char saved_mail_mode;
    unsigned char unmodeled_02[6];
    int color;
    WindowDX window;
    MenuTopInfoPanel info; /* the record MenuInfoWindow draws the window from (close_callback_arg) */
    char text_buffer[UMN_MAIL_INFO_TEXT_SIZE];
};
struct UmnMailCaptionA {
    const char *text[6];
};
struct UmnMailCaptionB {
    const char *text[4];
};
struct UmnMailCaptionC {
    const char *text[7];
};
/* The first two bytes of a mail's save record (status and texture flags);
 * each folder row keeps a copy of them. */
typedef struct UmnMailFolderHead {
    signed char flags;
    unsigned char tex_flags;
} UmnMailFolderHead;
typedef struct UmnMailFolderRecord {
    UmnMailFolderHead head;
    unsigned char unmodeled_02[2];
    int folder_id;
    short x;
    short y;
    WindowDX window;
    ESprite sprites[4];
    EMessageParam messages[2];
} UmnMailFolderRecord;
typedef struct UmnMailFolderWork {
    unsigned char state;
    unsigned char flag;
    unsigned char unmodeled_02;
    unsigned char count;
    short x;
    short y;
    int color;
    UmnMailFolderRecord records[UMN_MAIL_FOLDER_RECORDS];
    ECursolMainData x1_cursor;
    int cursor_visible;
    ECursolMainData cursor2;
    ECursolMainData cursor3;
    int box_visible;
    WindowDXRect box;
    unsigned char *tex; /* the U.M.N. texture set, for END_PRINT_CMD_FONT_TEX_CHANGE */
} UmnMailFolderWork;
typedef struct UmnMailDispWork {
    unsigned char step;
    unsigned char state;
    signed char shown_entry;
    signed char now_page;
    signed char column_index;
    signed char scrol_type;
    signed char flag_06;
    signed char flag_07;
    unsigned short pos_x;
    unsigned short pos_y;
    int pos_kind;
    short slide_x;
    short slide_y;
    WindowDX window;
    /*
     * The page view of the mail text. The original's code named its members by their use
     * here: the render width and height are the text area inside the window (cursor_x and
     * cursor_pitch), clip_x the slide offset, clip_y the scroll position (scroll_x),
     * clip_height the height of the text the last draw measured (scroll_end), and the
     * "@*" marks of the page are the columns the Square button steps through
     * (column_x[1..], one-based, so column_x[k] is marks[k - 1]).
     */
    TyaUmlDispParam display;
    short scroll_target;
    unsigned char unmodeled_1ea[2];
    ECursolMainData cursor_slots[2];
    EMessageParam message;
    unsigned char *tex_addr; /* the U.M.N. texture set, for END_PRINT_CMD_FONT_TEX_CHANGE */
    ESprite sprites[4];
    signed char item_anim[4];
} UmnMailDispWork;
typedef struct UmnMailHensinWork {
    unsigned char step;
    unsigned char state;
    unsigned char unmodeled_02[2];
    short anchor_x;
    short anchor_y;
    int anchor_color;
    WindowDX window;
    EMessageParam message;
    EMessageParam messages[UMN_MAIL_REPLY_COUNT];
    ECursolMainData x1_cursor;
} UmnMailHensinWork;
typedef struct UmnMailMenuWork {
    unsigned char state;
    unsigned char flag;
    unsigned char unmodeled_02[2];
    short origin_x;
    short origin_y;
    int color;
    int window1_visible;
    WindowDX window1;
    MenuTopMenuPanel select1;
    int window2_visible;
    WindowDX window2;
    MenuTopMenuPanel select2;
    MenuTopCommandEntry entries[UMN_MAIL_MENU_ENTRIES];
} UmnMailMenuWork;
typedef struct UmnMailExSlot {
    short slide_x;
    short slide_y;
    EMessageParam message;
} UmnMailExSlot;
typedef struct UmnMailExRow {
    short slide_x;
    short slide_y;
    ETagFontMainData tag;
    ERibbonMainData ribbon;
    ENumberMainData number;
} UmnMailExRow;
typedef struct UmnMailExWork {
    unsigned char unmodeled_00;
    unsigned char state;
    unsigned char unmodeled_02[2];
    short window_x;
    short window_y;
    int window_color;
    UmnMailExSlot slots[3];
    UmnMailExRow rows[2];
} UmnMailExWork;
struct UmnMailEdgePair {
    signed char edge[2];
};

extern const char x1_mailTabStateDebugFormat[];
extern const char x1_mailListCursorDebugFormat[];
extern const char x1_mailDirectionDebugFormat[];
extern unsigned char x1_mail_folder[0x80];
/* main/e_number_main.c takes the sprite as an ESprite (Set) and an ESpriteMainData (Main),
 * two views of the same record: the screens keep the record as an ESprite. */
extern void x1_eSpriteSet(void *sprite, short sprite_id);
extern void x1_eSpriteMain(void *sprite);
extern const char x1_mailEmptyText[];
extern char *x1_MenuNumberTextGet(long long value, int width, int flags);
extern struct UmnMailCaptionA x1_mailInfoCaptionTexts;
extern struct UmnMailCaptionB x1_mailMenuHelpTexts;
extern struct UmnMailCaptionC x1_mailReplyCaptionTexts;
static char sikaku_1[16];
extern const short x1_mailSpriteIdTable[4];
extern const char x1_mailScrollTypeDebugFormat[];
extern const char x1_mailNowPageDebugFormat[];
static char text_2[9];
extern const char x1_mailYesNoDebugFormat[];
static const char *text2_4[4];
static const char *text_3_00A10650[2];
static unsigned char *text_5[3];
extern unsigned char x1_mailHistoryCaption[16];
extern unsigned char x1_mailSetCancelCaption[32];
extern unsigned char x1_mailReplyBackCaption[32];

void x1_UmnMailFolderSet(void);
extern void x1_tyaUmlDispPreload(TyaUmlDispParam *parameter);
extern void x1_tyaUmlDispCacheClear(void);

/*
 * The value a slide field has after the move of this pass. In a loop that draws between passes
 * (main/step_loop.h) the move leaves the field at the value shown, and the conditions of the
 * logic read the value the move reached. The field keeps the value shown. At the original rate
 * this is the field itself.
 */
static short mailSlideLogical(short *field) {
    short logical = x1_StepShownLogical(field);

    x1_StepShownAgain(field);
    return logical;
}

/* The common head of the tasks: a draw run draws a running task and starts and ends none.
 * Returns 1 when the task has nothing to do. */
static int mailTaskSkip(UmnObjectTask *task) {
    if (x1_StepDrawRun) {
        return task->state != UMN_TASK_RUN;
    }
    if (x1_UmnWork.mode != UMN_MODE_MAIL) {
        task->state = UMN_TASK_END;
        return 1;
    }
    return 0;
}

static const char *msg00_0_00A10618[UMN_MAIL_CAPTIONS] = {
    X1_TEXT_CELL(X1_TEXT_OV02_MAIL_PATH_ROOT_TEXT),    X1_TEXT_CELL(X1_TEXT_OV02_MAIL_PATH_FOLDER_TEXT),
    X1_TEXT_CELL(X1_TEXT_OV02_MAIL_PATH_READ_TEXT),    X1_TEXT_CELL(X1_TEXT_OV02_MAIL_PATH_REPLY_TEXT),
    X1_TEXT_CELL(X1_TEXT_OV02_MAIL_PATH_HISTORY_TEXT),
};

/*
 * Mail title bar task: INIT builds the caption window and its messages. RUN slides the
 * window and the captions in for the mail steps that show them, and out otherwise.
 */
void x1_tskUmnMailPas(UmnObjectTask *task, void *data) {
    UmnMailPasWork *work = data;
    int caption_widths[UMN_MAIL_CAPTIONS];
    int i;
    unsigned char mail_mode;

    for (i = 0; i < UMN_MAIL_CAPTIONS; i++) {
        caption_widths[i] = x1_MenuPasLengthGet(msg00_0_00A10618[i]);
    }

    mail_mode = x1_UmnWork.mode;
    if (x1_StepDrawRun && task->state != UMN_TASK_RUN) {
        return;
    }
    if (!x1_StepDrawRun && mail_mode != UMN_MODE_MAIL) {
        task->state = UMN_TASK_END;
    } else {
        switch (task->state) {
        case UMN_TASK_INIT:
            work->color = 0x00fffff0;
            x1_WindowDXSet(&work->window);
            work->window.x = -0x110;
            work->window.y = 8;
            work->window.style = work->color;
            work->window.width = 0x110;
            work->window.height = 32;
            work->window.state = mail_mode;
            x1_frame_anchor_set(ZR_ANCHOR_LEFT);
            x1_WindowDXMain(&work->window);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
            work->window.state = WINDOWDX_STATE_READY;

            for (i = 0; i < UMN_MAIL_CAPTIONS; i++) {
                x1_eMessageSet(&work->messages[i], msg00_0_00A10618[i]);
                work->messages[i].mode = E_MODE_SHOW_START;
                work->messages[i].x = 0x120;
                work->messages[i].y = 0x0b;
                work->messages[i].draw_parameter = work->color + 2;
            }
            work->state = 1;
            break;

        case UMN_TASK_RUN: {
            short slide_targets[8];
            short window_target;

            window_target = -16;
            for (i = 0; i < UMN_MAIL_CAPTIONS; i++) {
                slide_targets[i] = 288;
            }

            /* The cases are steps relative to UMN_STEP_OPEN. */
            switch (x1_UmnWork.tab_state - UMN_STEP_OPEN) {
            case UMN_MAIL_STEP_SWITCH_OPEN - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_SWITCH - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_FOLDER_OPEN - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_FOLDER - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_MENU_OPEN - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_MENU - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_READ_WAIT - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_ATTACH_OPEN - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_ATTACH_DONE - UMN_STEP_OPEN:
                slide_targets[0] = 16;
                slide_targets[x1_UmnWork.mail_selection_state * 3 + 1] = (short)(caption_widths[0] + 16);
                break;
            case UMN_MAIL_STEP_READ_OPEN - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_READ - UMN_STEP_OPEN:
                slide_targets[0] = 16;
                slide_targets[2] = (short)(caption_widths[0] + 16);
                break;
            case UMN_MAIL_STEP_REPLY_OPEN - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_REPLY_SELECT - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_REPLY_CONFIRM_OPEN - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_REPLY_CONFIRM - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_REPLY_SEND - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_REPLY_DONE - UMN_STEP_OPEN:
                slide_targets[0] = 16;
                slide_targets[3] = (short)(caption_widths[0] + 16);
                break;
            default: window_target = -272; break;
            }

            if (work->state != 0) {
                /* The caption bar slides in from the left edge, with its text and clip. */
                x1_frame_anchor_set(ZR_ANCHOR_LEFT);
                x1_MoveSlide(&work->window.x, &window_target, 3.0f);
                x1_WindowDXMain(&work->window);
                work->box.x = work->window.x + 3;
                work->box.y = work->window.y + 3;
                work->box.style = work->color;
                work->box.width = work->window.width - 6;
                work->box.height = work->window.height - 6;
                x1_endPrintExtFunc(work->color, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_SET, &work->box);

                for (i = 0; i < UMN_MAIL_CAPTIONS; i++) {
                    x1_MoveSlide(&work->messages[i].x, &slide_targets[i], 3.0f);
                    if (work->messages[i].x < 256) {
                        x1_eMessageMain(&work->messages[i]);
                    }
                }
                x1_endPrintExtFunc(work->color, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_RESET, 0);
                x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
            }
            break;
        }
        }
    }
}

/*
 * Prints the text of the info line. The bar spans the picture, and its text is laid out from the
 * bar's left end, so the text keeps that edge: a text that crossed the middle would be torn
 * apart by the span.
 */
/*
 * Info line task: fills the text buffer for the current mail step (mail summary, menu
 * help or reply price) and slides the line into view, or out for the other steps.
 */
void x1_tskUmnMailInfo(UmnObjectTask *task, void *argument) {
    struct UmnMailInfoWork *work = argument;
    struct UmnMailCaptionA caption_a = x1_mailInfoCaptionTexts;
    struct UmnMailCaptionB caption_b = x1_mailMenuHelpTexts;
    struct UmnMailCaptionC caption_c = x1_mailReplyCaptionTexts;
    short slide_target;
    unsigned char *box_data;
    UmnHistoryNode *history;
    UmnMailHeader *header;
    UmnMailHeader *box_header;
    int i;
    int k;
    int price_delta;
    int state;
    unsigned char mail_mode;
    unsigned char info_mode;

    mail_mode = x1_UmnWork.mode;
    if (mailTaskSkip(task)) {
        return;
    }
    state = task->state;
    switch (state) {
    case UMN_TASK_INIT:
        work->saved_mail_mode = 0;
        work->mode = 0;
        work->color = 0x00FF0000;
        memset(work->text_buffer, 0, UMN_MAIL_INFO_TEXT_SIZE);
        x1_WindowDXSet(&work->window);
        work->window.x = -16;
        work->window.style = work->color;
        work->window.close_callback = x1_MenuInfoWindow;
        work->window.state = 0;
        work->window.y = 480;
        work->window.width = 544;
        work->window.height = 54;
        work->window.close_callback_arg = &work->info;
        work->info.x = 0;
        work->window.state = mail_mode;
        work->info.y = 0;
        work->info.text = 0;
        x1_frame_anchor_set(ZR_ANCHOR_SPAN);
        x1_WindowDXMain(&work->window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        work->window.state = WINDOWDX_STATE_READY;
        break;
    case UMN_TASK_RUN:
        slide_target = 386;
        info_mode = work->mode;
        /* A draw run keeps the text of the last pass. */
        switch (x1_StepDrawRun ? -1 : info_mode) {
        case 0:
            work->saved_mail_mode = mail_mode;
            work->mode = state;
            /* fall through */
        case 2:
            /* The cases are steps relative to UMN_STEP_OPEN. */
            switch (x1_UmnWork.tab_state - UMN_STEP_OPEN) {
            case UMN_MAIL_STEP_SWITCH_OPEN - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_SWITCH - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_FOLDER_OPEN - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_FOLDER - UMN_STEP_OPEN:
                box_data = x1_UmnMailDataGet(x1_UmnWork.entry);
                if ((box_data[0] & UMN_MAIL_FLAG_REPLY) != 0) {
                    for (i = 0; i < UMN_MAIL_HISTORY_ROOTS; i++) {
                        history = x1_UmnHistoryTreeGet(i);
                        for (k = 0; k < UMN_MAIL_HISTORY_CHILDREN; k++) {
                            if (history->children[k] == x1_UmnWork.entry) {
                                break;
                            }
                        }
                        if (k != UMN_MAIL_HISTORY_CHILDREN) {
                            break;
                        }
                    }
                    box_header = x1_UmnMailHeaderGet(i);
                    if (box_header != 0) {
                        x1_eMessageCpy(work->text_buffer, caption_a.text[4]);
                        x1_eMessageCat(box_header->sender);
                        x1_eMessageCat(x1_text(X1_TEXT_OV02_MAIL_SENTENCE_END_TEXT));
                        x1_eMessageCat(caption_a.text[5]);
                        x1_eMessageCat(box_header->subject);
                        x1_eMessageCat(x1_text(X1_TEXT_OV02_MAIL_SENTENCE_END_TEXT));
                    } else {
                        x1_eMessageCpy(work->text_buffer, x1_mailEmptyText);
                    }
                } else {
                    if ((box_data[0] & UMN_MAIL_FLAG_READ) != 0) {
                        x1_eMessageCpy(work->text_buffer, caption_a.text[0]);
                    } else {
                        x1_eMessageCpy(work->text_buffer, caption_a.text[1]);
                    }
                    if (x1_UmnWork.mail_has_data != 0) {
                        x1_eMessageCat(caption_a.text[2]);
                    } else {
                        x1_eMessageCat(caption_a.text[3]);
                    }
                }
                break;
            case UMN_MAIL_STEP_MENU_OPEN - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_MENU - UMN_STEP_OPEN:
                x1_eMessageCpy(work->text_buffer, caption_b.text[x1_UmnWork.x1_cursor]);
                break;
            case UMN_MAIL_STEP_REPLY_OPEN - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_REPLY_SELECT - UMN_STEP_OPEN:
                price_delta = x1_UmnWork.price_balance;
                if (price_delta >= 0) {
                    header = x1_UmnMailHeaderGet(x1_UmnWork.entry);
                    x1_eMessageCpy(work->text_buffer, caption_c.text[0]);
                    x1_eMessageCat(header->subject);
                } else {
                    int cost;
                    int magnitude;

                    header = x1_UmnMailHeaderGet(x1_UmnWork.entry);
                    magnitude = -x1_UmnWork.price_balance;
                    cost = header->cost;
                    x1_eMessageCpy(work->text_buffer, caption_c.text[4]);
                    x1_eMessageCat(x1_MenuNumberTextGet(cost, 8, 1));
                    x1_eMessageCat(caption_c.text[6]);
                    x1_eMessageCat(x1_text(X1_TEXT_OV02_MAIL_NEWLINE_TEXT));
                    x1_eMessageCat(caption_c.text[5]);
                    x1_eMessageCat(x1_MenuNumberTextGet(magnitude, 8, 1));
                    x1_eMessageCat(caption_c.text[6]);
                }
                break;
            case UMN_MAIL_STEP_REPLY_CONFIRM_OPEN - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_REPLY_CONFIRM - UMN_STEP_OPEN: x1_eMessageCpy(work->text_buffer, caption_c.text[1]); break;
            case UMN_MAIL_STEP_REPLY_SEND - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_REPLY_DONE - UMN_STEP_OPEN: x1_eMessageCpy(work->text_buffer, caption_c.text[2]); break;
            case UMN_MAIL_STEP_ATTACH_OPEN - UMN_STEP_OPEN:
            case UMN_MAIL_STEP_ATTACH_DONE - UMN_STEP_OPEN: x1_eMessageCpy(work->text_buffer, caption_c.text[3]); break;
            default:
                x1_eMessageCpy(work->text_buffer, x1_mailEmptyText);
                slide_target = 512;
                break;
            }
            break;
        }
        work->info.text = work->text_buffer;
        x1_MoveSlide(&work->window.y, &slide_target, 3.0f);
        /* The info bar crosses the picture and slides in from below. */
        x1_frame_anchor_set(ZR_ANCHOR_SPAN);
        x1_WindowDXMain(&work->window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        break;
    }
}

/*
 * Mail folder task: slides the record rows in and out for the tab step, scrolls the list
 * by one row when the cursor moves past the visible rows, and focuses the selected row
 * for reading.
 */
void x1_tskUmnMailFolder(UmnObjectTask *task, void *data) {
    UmnMailFolderWork *work = data;
    short tx;
    short ty;
    int i;
    int j;
    int k;
    unsigned int cnt;
    unsigned int n;
    int sel;
    int id;
    int target;
    int tab;
    UmnMailHeader *hdr;
    int more;
    UmnMailFolderHead *head;

    if (mailTaskSkip(task)) {
        return;
    }
    switch (task->state) {
    case UMN_TASK_INIT:
        work->x = 528;
        work->y = UMN_MAIL_FOLDER_TOP;
        work->color = 0x00ff0000;
        for (i = 0; i < UMN_MAIL_FOLDER_RECORDS; i++) {
            work->records[i].x = 0;
            work->records[i].y = 0;
            x1_WindowDXSet(&work->records[i].window);
            work->records[i].window.x = 528;
            work->records[i].window.y = 0;
            work->records[i].window.width = 440;
            work->records[i].window.height = 54;
            work->records[i].window.state = WINDOWDX_STATE_OPEN;
            /* The rows are placed off the right edge here and wait off the left edge later, so
             * the set-up draw takes the right anchor to stay out of the picture. */
            x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
            x1_WindowDXMain(&work->records[i].window);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
            work->records[i].window.state = WINDOWDX_STATE_READY;
        }
        x1_eCursolSet(&work->x1_cursor, 0);
        work->x1_cursor.work = work->color + 2;
        x1_eCursolSet(&work->cursor2, 1);
        x1_eCursolModeChange(&work->cursor2, E_MODE_SHOW_START);
        work->cursor2.work = work->color + 8;
        x1_eCursolSet(&work->cursor3, 2);
        x1_eCursolModeChange(&work->cursor3, E_MODE_SHOW_START);
        work->cursor3.work = work->color + 8;
        work->box_visible = 0;
        work->state = UMN_MAIL_FOLDER_IDLE;
        work->flag = 0;
        break;

    case UMN_TASK_RUN:
        if (x1_StepDrawRun) {
            /* The rows where the last pass's moves have reached. */
            for (i = 0; i <= UMN_MAIL_FOLDER_VISIBLE; i++) {
                x1_StepShownAgain(&work->records[i].x);
                x1_StepShownAgain(&work->records[i].y);
            }
        } else {
            work->count = x1_UmnWork.count;
            if (work->count >= UMN_MAIL_FOLDER_VISIBLE + 1) {
                work->count = UMN_MAIL_FOLDER_VISIBLE;
            }
        }
        switch (x1_StepDrawRun ? -1 : work->state) {
        case UMN_MAIL_FOLDER_IDLE:
            work->flag = 0;
            work->state = UMN_MAIL_FOLDER_WAIT;
            /* fall through */
        case UMN_MAIL_FOLDER_WAIT:
            if (x1_UmnWork.tab_state == UMN_MAIL_STEP_FOLDER) {
                work->flag = 1;
                work->state = UMN_MAIL_FOLDER_SLIDE_IN;
                for (i = 0; i < work->count; i++) {
                    work->records[i].x = UMN_MAIL_FOLDER_HIDDEN_X;
                    work->records[i].y = UMN_MAIL_FOLDER_TOP + UMN_MAIL_FOLDER_PITCH * i;
                }
                x1_eCursolModeChange(&work->x1_cursor, E_MODE_SHOW_START);
            } else if (x1_UmnWork.tab_state == UMN_MAIL_STEP_READ) {
                work->flag = 1;
                work->state = UMN_MAIL_FOLDER_FOCUS;
                work->records[0].x = UMN_MAIL_FOLDER_HIDDEN_X;
                work->records[0].y = 48;
                for (i = 1; i < work->count; i++) {
                    work->records[i].x = UMN_MAIL_FOLDER_HIDDEN_X;
                    work->records[i].y = UMN_MAIL_FOLDER_TOP + UMN_MAIL_FOLDER_PITCH * i;
                }
                x1_eCursolModeChange(&work->x1_cursor, E_MODE_SHOW_START);
            }
            break;

        case UMN_MAIL_FOLDER_SLIDE_IN: {
            int moved;
            short ty_arg;
            moved = 0;
            for (i = 0; i < work->count; i++) {
                tx = 32;
                x1_MoveSlide(&work->records[i].x, &tx, 3.0f);
                if (mailSlideLogical(&work->records[i].x) == tx) {
                    if (i == x1_UmnWork.row) {
                        ty_arg = UMN_MAIL_FOLDER_TOP + UMN_MAIL_FOLDER_PITCH * i;
                        x1_MoveSlide(&work->records[i].y, &ty_arg, 3.0f);
                        if (mailSlideLogical(&work->records[i].y) == ty_arg) {
                            moved++;
                        }
                    } else {
                        moved++;
                    }
                }
            }
            if (moved != work->count) {
                break;
            }
            work->state = UMN_MAIL_FOLDER_LIST;
            work->box_visible = 1;
            x1_UmnWork.moving = 0;
            work->cursor_visible = 1;
        } break;

        case UMN_MAIL_FOLDER_LIST:
            tab = x1_UmnWork.tab_state;
            {
                int waiting = 1;

                if (tab == UMN_MAIL_STEP_MENU) {
                    work->box_visible = 0;
                    work->state = UMN_MAIL_FOLDER_SLIDE_MENU;
                    work->cursor_visible = 0;
                } else if (tab == UMN_STEP_LEAVE_WAIT) {
                    work->box_visible = 0;
                    work->state = UMN_MAIL_FOLDER_CLEAR;
                    work->cursor_visible = 0;
                } else if (tab == UMN_MAIL_STEP_SWITCH) {
                    work->box_visible = 0;
                    work->state = UMN_MAIL_FOLDER_SLIDE_OUT;
                    work->cursor_visible = 0;
                } else if (x1_UmnWork.direction != 0) {
                    work->state = UMN_MAIL_FOLDER_SCROLL_START;
                    x1_UmnWork.moving = 1;
                    waiting = 0;
                }
                if (waiting) {
                    break;
                }
            }
            /* fall through */

        case UMN_MAIL_FOLDER_SCROLL_START:
            if (x1_UmnWork.direction == 1) {
                work->records[UMN_MAIL_FOLDER_VISIBLE].x = work->records[0].x;
                work->records[UMN_MAIL_FOLDER_VISIBLE].y = work->records[0].y;
            } else {
                work->records[UMN_MAIL_FOLDER_VISIBLE].x = work->records[UMN_MAIL_FOLDER_VISIBLE - 1].x;
                work->records[UMN_MAIL_FOLDER_VISIBLE].y = work->records[UMN_MAIL_FOLDER_VISIBLE - 1].y;
            }
            for (i = 0; i < work->count; i++) {
                work->records[i].y += x1_UmnWork.direction * UMN_MAIL_FOLDER_PITCH;
            }
            work->state = UMN_MAIL_FOLDER_SCROLL;
            /* fall through */

        case UMN_MAIL_FOLDER_SCROLL: {
            short ty;
            short rowFrom[UMN_MAIL_FOLDER_VISIBLE + 1];
            short extraFrom;
            UmnWorkData *state;
            for (i = 0; i < work->count; i++) {
                rowFrom[i] = x1_StepShownLogical(&work->records[i].y);
                work->records[i].y -= x1_UmnWork.direction * UMN_MAIL_FOLDER_SCROLL_SPEED;
            }
            state = &x1_UmnWork;
            if (state->direction == 1) {
                ty = work->records[UMN_MAIL_FOLDER_VISIBLE].y = work->records[0].y - UMN_MAIL_FOLDER_PITCH;
                extraFrom = rowFrom[0] - UMN_MAIL_FOLDER_PITCH;
                if (ty == 32) {
                    work->state = UMN_MAIL_FOLDER_LIST;
                    state->direction = 0;
                    state->moving = 0;
                }
            } else {
                ty = work->records[UMN_MAIL_FOLDER_VISIBLE].y =
                    work->records[UMN_MAIL_FOLDER_VISIBLE - 1].y + UMN_MAIL_FOLDER_PITCH;
                extraFrom = rowFrom[UMN_MAIL_FOLDER_VISIBLE - 1] + UMN_MAIL_FOLDER_PITCH;
                if (ty == 352) {
                    work->state = UMN_MAIL_FOLDER_LIST;
                    state->direction = 0;
                    state->moving = 0;
                }
            }
            /* The picture shows the rows' step reached of the way. */
            for (i = 0; i < work->count; i++) {
                x1_StepShownMove(&work->records[i].y, rowFrom[i], work->records[i].y);
            }
            x1_StepShownMove(&work->records[UMN_MAIL_FOLDER_VISIBLE].y, extraFrom,
                             work->records[UMN_MAIL_FOLDER_VISIBLE].y);
        } break;

        case UMN_MAIL_FOLDER_SLIDE_MENU:
        case UMN_MAIL_FOLDER_SLIDE_OUT: {
            short tx;
            switch (work->state) {
            case UMN_MAIL_FOLDER_SLIDE_MENU: tx = 144; break;
            /* PORT: folder rows draw under ZR_ANCHOR_LEFT, so the right edge of the wider picture sits at
             * 512 + x1_frame_anchor_shift(ZR_ANCHOR_RIGHT) in local coordinates. */
            case UMN_MAIL_FOLDER_SLIDE_OUT: tx = (short)(528 + x1_frame_anchor_shift(ZR_ANCHOR_RIGHT)); break;
            }
            for (i = 0; i < work->count; i++) {
                x1_MoveSlide(&work->records[i].x, &tx, 3.0f);
            }
            if (mailSlideLogical(&work->records[x1_UmnWork.row].x) == tx) {
                switch (work->state) {
                case UMN_MAIL_FOLDER_SLIDE_MENU: work->state = UMN_MAIL_FOLDER_MENU; break;
                case UMN_MAIL_FOLDER_SLIDE_OUT:
                    work->state = UMN_MAIL_FOLDER_WAIT;
                    x1_UmnWork.moving = 0;
                    break;
                }
            }
        } break;

        case UMN_MAIL_FOLDER_MENU:
            switch (x1_UmnWork.tab_state) {
            case UMN_MAIL_STEP_SWITCH: work->state = UMN_MAIL_FOLDER_SLIDE_OUT; break;
            case UMN_MAIL_STEP_READ: work->state = UMN_MAIL_FOLDER_FOCUS; break;
            case UMN_MAIL_STEP_ATTACH_DONE:
            case UMN_MAIL_STEP_FOLDER: work->state = UMN_MAIL_FOLDER_SLIDE_IN; break;
            default: x1_UmnWork.moving = 0; break;
            }
            break;

        /* The selected row moves to the top-left; the other rows slide off to the side. */
        case UMN_MAIL_FOLDER_FOCUS: {
            cnt = 0;
            for (i = 0; i < work->count; i++) {
                if (i == x1_UmnWork.row) {
                    short ty;
                    ty = 48;
                    x1_MoveSlide(&work->records[i].y, &ty, 3.0f);
                    if (mailSlideLogical(&work->records[i].y) == ty) {
                        short tx_top;
                        tx_top = 16;
                        x1_MoveSlide(&work->records[i].x, &tx_top, 3.0f);
                        if (mailSlideLogical(&work->records[i].x) == tx_top) {
                            cnt++;
                        }
                    }
                } else {
                    short tx_side;
                    tx_side = UMN_MAIL_FOLDER_HIDDEN_X;
                    x1_MoveSlide(&work->records[i].x, &tx_side, 3.0f);
                    if (mailSlideLogical(&work->records[i].x) == tx_side) {
                        cnt++;
                    }
                }
            }
            if (cnt == work->count) {
                work->state = UMN_MAIL_FOLDER_FOCUSED;
            }
        } break;

        case UMN_MAIL_FOLDER_FOCUSED:
            switch (x1_UmnWork.tab_state) {
            case UMN_MAIL_STEP_FOLDER: work->state = UMN_MAIL_FOLDER_SLIDE_IN; break;
            case UMN_MAIL_STEP_REPLY_SELECT:
            case UMN_MAIL_STEP_EVENT: work->state = UMN_MAIL_FOLDER_HIDE_FOCUSED; break;
            default: x1_UmnWork.moving = 0; break;
            }
            break;

        case UMN_MAIL_FOLDER_HIDE_FOCUSED: {
            short tx;
            tx = UMN_MAIL_FOLDER_HIDDEN_X;
            x1_MoveSlide(&work->records[x1_UmnWork.row].x, &tx, 3.0f);
            if (mailSlideLogical(&work->records[x1_UmnWork.row].x) == tx) {
                work->state = UMN_MAIL_FOLDER_HIDDEN;
            }
        } break;

        case UMN_MAIL_FOLDER_HIDDEN:
            switch (x1_UmnWork.tab_state) {
            case UMN_MAIL_STEP_READ: work->state = UMN_MAIL_FOLDER_FOCUS; break;
            case UMN_MAIL_STEP_FOLDER:
                work->state = UMN_MAIL_FOLDER_SLIDE_IN;
                for (i = 0; i < UMN_MAIL_FOLDER_VISIBLE; i++) {
                    work->records[i].x = UMN_MAIL_FOLDER_HIDDEN_X;
                    work->records[i].y = UMN_MAIL_FOLDER_TOP + UMN_MAIL_FOLDER_PITCH * i;
                }
                break;
            default: break;
            }
            break;

        case UMN_MAIL_FOLDER_CLEAR: {
            short tx;
            unsigned int moved2;
            moved2 = 0;
            for (i = 0; i < work->count; i++) {
                tx = UMN_MAIL_FOLDER_HIDDEN_X;
                x1_MoveSlide(&work->records[i].x, &tx, 3.0f);
                if (mailSlideLogical(&work->records[i].x) == tx) {
                    moved2++;
                }
            }
            if (moved2 == work->count) {
                work->state = UMN_MAIL_FOLDER_IDLE;
                x1_UmnWork.moving = 0;
            }
        } break;

        default: break;
        }

        /* Copies the header of each row's mail, starting at the list cursor. */
        if (work->flag != 0) {
            /* The rows slide in from the left edge, with their cursors, arrows and clip. */
            x1_frame_anchor_set(ZR_ANCHOR_LEFT);
            more = 0;
            if (x1_UmnWork.direction != 0) {
                more = 1;
            }
            for (i = 0; i < work->count + more; i++) {
                if (x1_StepDrawRun) {
                    /* The headers of the last pass stay. */
                    continue;
                }
                k = x1_UmnWork.list_cursor - x1_UmnWork.row + i;
                if (i == UMN_MAIL_FOLDER_VISIBLE && x1_UmnWork.direction == 1) {
                    k = x1_UmnWork.list_cursor - x1_UmnWork.row - 1;
                }
                if (k < 0) {
                    k += x1_UmnWork.count;
                } else {
                    k = k % x1_UmnWork.count;
                }
                id = x1_mail_folder[k];
                head = (UmnMailFolderHead *)x1_UmnMailDataGet(id);
                work->records[i].head = *head;
                work->records[i].folder_id = id;
            }

            if (work->box_visible) {
                work->box.x = 32;
                work->box.y = 96;
                work->box.width = work->records[0].window.width + 16;
                work->box.height = work->records[0].window.height + 192;
                work->box.style = 96;
                x1_endPrintExtFunc(work->color, END_PRINT_CMD_SCISSOR_SET, &work->box);
            }

            /* Draws each row's window. */
            for (i = 0; i < work->count + more; i++) {
                work->records[i].window.x = work->records[i].x;
                if (work->records[i].head.flags & UMN_MAIL_FLAG_REPLY) {
                    work->records[i].window.x += 16;
                }
                work->records[i].window.y = work->records[i].y;
                if (i == x1_UmnWork.list_cursor) {
                    work->records[i].window.style = work->color;
                } else {
                    work->records[i].window.style = work->color - 16;
                }
                x1_WindowDXMain(&work->records[i].window);
                x1_xglFontDebugPrintf(work->records[i].x / 2, work->records[i].y / 2, "MailId = %2d",
                                   work->records[i].folder_id);
            }

            sel = x1_UmnWork.row;
            work->x1_cursor.work = work->records[sel].window.style;
            work->x1_cursor.x = work->records[sel].window.x + 3;
            work->x1_cursor.y = work->records[sel].window.y + 19;
            x1_eCursolMain(&work->x1_cursor);

            if (x1_UmnWork.count >= UMN_MAIL_FOLDER_VISIBLE + 1 && work->cursor_visible) {
                work->cursor2.x = 474;
                work->cursor2.y = 96;
                work->cursor2.work = work->color;
                x1_eCursolMain(&work->cursor2);
                work->cursor3.x = 474;
                work->cursor3.y = 326;
                work->cursor3.work = work->color;
                x1_eCursolMain(&work->cursor3);
            }

            if (work->box_visible) {
                x1_endPrintExtFunc(work->color, END_PRINT_CMD_SCISSOR_RESET, 0);
            }
            work->tex = x1_UmnTexAddr;
            x1_endPrintExtFunc(0, END_PRINT_CMD_FONT_TEX_CHANGE, &work->tex);

            if (work->box_visible) {
                x1_endPrintExtFunc(work->color, END_PRINT_CMD_SCISSOR_SET, &work->box);
                x1_endPrintExtFunc(work->color, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_SET, &work->box);
            }

            /* Draws each row's icons, subject and sender, and attachment mark. */
            for (i = 0; i < work->count + more; i++) {
                int pick;

                hdr = x1_UmnMailHeaderGet(work->records[i].folder_id);
                pick = UMN_MAIL_SPRITE_UNREAD;
                if (work->records[i].head.flags & UMN_MAIL_FLAG_REPLY) {
                    pick = UMN_MAIL_SPRITE_REPLY;
                } else if (work->records[i].head.flags & UMN_MAIL_FLAG_READ) {
                    pick = UMN_MAIL_SPRITE_READ;
                }
                x1_eSpriteSet(&work->records[i].sprites[0], pick);
                work->records[i].sprites[0].x = work->records[i].window.x + 19;
                work->records[i].sprites[0].y = work->records[i].window.y + 3;
                work->records[i].sprites[0].work = work->records[i].window.style + 1;
                x1_eSpriteMain(&work->records[i].sprites[0]);

                {
                    short sprite_ids[2] = {5125, 5124};
                    int sj;

                    for (sj = 0; sj < 2; sj++) {
                        x1_eSpriteSet(&work->records[i].sprites[sj + 1], sprite_ids[sj]);
                        work->records[i].sprites[sj + 1].x = work->records[i].sprites[0].x + 38;
                        work->records[i].sprites[sj + 1].y = work->records[i].sprites[0].y + 24 * sj;
                        work->records[i].sprites[sj + 1].work = work->records[i].sprites[0].work;
                        x1_eSpriteMain(&work->records[i].sprites[sj + 1]);
                    }
                }

                if (!x1_StepDrawRun) {
                    x1_eMessageSet(&work->records[i].messages[0], hdr->subject);
                    x1_eMessageSet(&work->records[i].messages[1], hdr->sender);
                }
                for (j = 0; j < 2; j++) {
                    if (!x1_StepDrawRun) {
                        x1_eMessageModeChange(&work->records[i].messages[j], E_MODE_SHOW_START);
                    }
                    work->records[i].messages[j].x = work->records[i].sprites[j + 1].x + 20;
                    work->records[i].messages[j].y = work->records[i].sprites[j + 1].y;
                    work->records[i].messages[j].draw_parameter = work->records[i].sprites[j + 1].work + 2;
                    x1_eMessageMain(&work->records[i].messages[j]);
                }

                if (hdr->attach != 0) {
                    x1_eSpriteSet(&work->records[i].sprites[3], UMN_MAIL_SPRITE_ATTACH);
                    if (work->records[i].head.tex_flags & UMN_MAIL_ATTACH_TAKEN) {
                        work->records[i].sprites[3].color[0] = work->records[i].sprites[3].color[1] =
                            work->records[i].sprites[3].color[2] = UMN_MAIL_TEXT_DIM;
                    }
                } else {
                    x1_eSpriteSet(&work->records[i].sprites[3], UMN_MAIL_SPRITE_NO_ATTACH);
                }
                work->records[i].sprites[3].x = work->records[i].messages[0].x + 326;
                work->records[i].sprites[3].y = work->records[i].messages[0].y + 14;
                work->records[i].sprites[3].work = work->records[i].messages[0].draw_parameter;
                x1_eSpriteMain(&work->records[i].sprites[3]);
            }

            if (work->box_visible) {
                x1_endPrintExtFunc(work->color, END_PRINT_CMD_SCISSOR_RESET, 0);
                x1_endPrintExtFunc(work->color, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_RESET, 0);
            }
            x1_endPrintExtFunc(0, END_PRINT_CMD_FONT_TEX_RELOAD, 0);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        }
        break;

    default: break;
    }

    x1_xglFontDebugPrintf(0, 16, "Folder : %2d", work->state);
}

/* The animation of the four arrows before the last pass: the picture shows it between this
 * and the value after the pass (main/step_loop.h). */
static signed char mailDispItemFrom[4];

/*
 * The size and place of the text window from the slide that opens or closes it, as the step
 * of the window computes them. In a loop that draws between passes (main/step_loop.h) the
 * window is sized again from the slide where the picture has reached.
 */
static void mailDispGeometry(UmnMailDispWork *work) {
    int goal_x = 240;
    int goal_y;
    int offset_y;

    switch (work->step) {
    case UMN_MAIL_DISP_OPEN:
    case UMN_MAIL_DISP_SHOWN:
        goal_y = 147;
        offset_y = 112;
        break;
    case UMN_MAIL_DISP_NAME_OPEN:
    case UMN_MAIL_DISP_NAME_SHOWN:
        goal_y = 123;
        offset_y = 128;
        break;
    case UMN_MAIL_DISP_CLOSE:
        work->pos_x = 256 - (unsigned short)work->slide_x;
        work->pos_y = 259 - (unsigned short)work->slide_y;
        work->window.width = work->slide_x * 2;
        work->window.height = work->slide_y * 2;
        work->display.render_width = work->window.width - 6;
        work->display.render_height = work->window.height - 6;
        return;
    default: return;
    }
    work->pos_x = (unsigned short)goal_x - work->slide_x + 16;
    work->pos_y = (unsigned short)goal_y - work->slide_y + offset_y;
    work->window.width = work->slide_x * 2;
    work->window.height = work->slide_y * 2;
    work->display.clip_x = (unsigned short)goal_x - work->slide_x;
    work->display.render_width = work->window.width - 6;
    work->display.render_height = work->window.height - 6;
}

/*
 * Mail text window task: opens the window for the selected mail, scrolls its text with the
 * pad (line, page, top, bottom and column steps) while it is read, and closes it again.
 * The name-lookup step reuses the same window with a shorter target height.
 */
void x1_tskUmnMailDisp(UmnObjectTask *task, void *data) {
    UmnMailDispWork *work = data;
    short goal30_x;
    short goal30_y;
    short goal50_x;
    short goal50_y;
    short goal70_x;
    short goal70_y;
    short cur;
    short target;
    short goal_b;
    int quotient;
    int remainder;
    int pages;
    signed char selected_id;
    int i;
    int c;
    signed char kind;
    unsigned char mail_mode;

    mail_mode = x1_UmnWork.mode;
    if (mailTaskSkip(task)) {
        if (!x1_StepDrawRun) {
            x1_tyaUmlDispCacheClear();
        }
        return;
    }

    switch (task->state) {
    case UMN_TASK_INIT:
        work->pos_y = 112;
        work->pos_kind = 0x00f00000;
        work->pos_x = 528;
        x1_WindowDXSet(&work->window);
        work->window.x = 528 + x1_frame_picture_extend();
        work->window.width = 480;
        work->window.height = 300;
        work->window.state = mail_mode;
        work->window.y = 0;
        x1_WindowDXMain(&work->window);
        work->window.state = WINDOWDX_STATE_READY;
        for (c = 0; c < 2; c++) {
            x1_eCursolSet(&work->cursor_slots[c], c + 1);
            work->cursor_slots[c].state = E_MODE_SHOW_START;
            work->cursor_slots[c].work = 0x00f00010;
        }
        x1_tyaUmlDispParamReset(&work->display, 0);
        work->display.render_x = work->pos_x + 1798;
        work->display.render_y = work->pos_y + 1830;
        work->display.clip_y = 48;
        work->display.render_width = 474;
        work->display.render_height = 288;
        work->display.color = (unsigned int)(work->pos_kind + 2);
        for (i = 0; i < 4; i++) {
            x1_eSpriteSet(&work->sprites[i], x1_mailSpriteIdTable[i]);
            work->sprites[i].work = 0x00f00000;
            work->item_anim[i] = 0;
        }
        x1_eMessageSet(&work->message, sikaku_1);
        work->message.mode = E_MODE_SHOW_START;
        work->message.draw_parameter = 0x00f00000;
        work->state = 0;
        work->step = UMN_MAIL_DISP_IDLE;
        break;
    case UMN_TASK_RUN:
        if (x1_StepDrawRun) {
            /* The scroll and the slide where the last pass's step has reached. */
            x1_StepShownAgain(&work->display.clip_y);
            x1_StepShownAgain(&work->slide_x);
            x1_StepShownAgain(&work->slide_y);
        } else {
            for (i = 0; i < 4; i++) {
                mailDispItemFrom[i] = work->item_anim[i];
            }
        }
        switch (x1_StepDrawRun ? -1 : work->step) {
        case UMN_MAIL_DISP_IDLE:
            work->state = 0;
            work->step = UMN_MAIL_DISP_WAIT;
            /* fallthrough */
        case UMN_MAIL_DISP_WAIT:
            if (x1_UmnWork.tab_state == UMN_MAIL_STEP_READ_WAIT) {
                work->step = UMN_MAIL_DISP_WAIT_MODEL;
            }
            break;
        case UMN_MAIL_DISP_WAIT_MODEL:
            if (x1_UmnModelUkn != 0 && x1_UmnModelUkn->active != 0) {
                work->pos_x = 256;
                work->pos_y = 259;
                work->slide_x = 6;
                work->slide_y = 6;
                work->window.width = 6;
                work->window.height = 6;
                x1_tyaUmlDispParamReset(&work->display, 0);
                selected_id = x1_UmnWork.entry;
                work->display.resource_id = selected_id;
                work->display.clip_y = 48;
                work->step = UMN_MAIL_DISP_OPEN;
                work->display.render_width = 6;
                work->display.render_height = 6;
                work->now_page = 0;
                work->column_index = 0;
                work->scrol_type = 0;
                work->flag_06 = 0;
                work->scroll_target = 0;
                work->flag_07 = 0;
                if (work->display.resource_id >= 0) {
                    x1_tyaUmlDispPreload(&work->display);
                }
            }
            break;
        case UMN_MAIL_DISP_OPEN:
            work->state = 1;
            goal30_x = 240;
            goal30_y = 147;
            x1_MoveSlide(&work->slide_x, &goal30_x, 3.0f);
            x1_MoveSlide(&work->slide_y, &goal30_y, 3.0f);
            work->pos_x = (unsigned short)goal30_x - work->slide_x + 16;
            work->pos_y = (unsigned short)goal30_y - work->slide_y + 112;
            work->window.width = work->slide_x * 2;
            work->window.height = work->slide_y * 2;
            work->display.clip_x = (unsigned short)goal30_x - work->slide_x;
            work->display.render_width = work->window.width - 6;
            work->display.render_height = work->window.height - 6;
            if (mailSlideLogical(&work->slide_x) == goal30_x && mailSlideLogical(&work->slide_y) == goal30_y) {
                work->flag_06 = 1;
                work->step = UMN_MAIL_DISP_SHOWN;
                work->flag_07 = 1;
            }
            break;
        case UMN_MAIL_DISP_SHOWN:
            switch (x1_UmnWork.tab_state) {
            case UMN_MAIL_STEP_READ:
                if (work->scrol_type == UMN_MAIL_SCROLL_NONE) {
                    quotient = ((short)work->display.clip_height - 48) / (short)work->display.render_height;
                    if (quotient != 0) {
                        if (x1_PadData.half_30 & PAD_UP) {
                            work->scrol_type = UMN_MAIL_SCROLL_LINE_UP;
                        }
                        if (x1_PadData.half_30 & PAD_DOWN) {
                            work->scrol_type = UMN_MAIL_SCROLL_LINE_DOWN;
                        }
                        if (x1_PadData.half_30 & PAD_L1) {
                            if (work->now_page > 0) {
                                work->scrol_type = UMN_MAIL_SCROLL_PAGE_UP;
                                work->now_page = work->now_page - 1;
                                work->item_anim[1] = -6;
                            }
                        }
                        if (x1_PadData.half_30 & PAD_R1) {
                            remainder = ((short)work->display.clip_height - 48) % (short)work->display.render_height;
                            pages = quotient;
                            if (remainder != 0) {
                                pages = quotient + 1;
                            }
                            if (work->now_page < pages - 1) {
                                work->scrol_type = UMN_MAIL_SCROLL_PAGE_DOWN;
                                work->now_page = work->now_page + 1;
                                work->item_anim[2] = 6;
                            }
                        }
                        if (x1_PadData.half_30 & PAD_L2) {
                            if (work->display.clip_y != 48) {
                                work->scrol_type = UMN_MAIL_SCROLL_TOP;
                                work->item_anim[0] = -6;
                            }
                        }
                        if (x1_PadData.half_30 & PAD_R2) {
                            if (work->display.clip_y != (short)work->display.clip_height - (short)work->display.render_height) {
                                work->scrol_type = UMN_MAIL_SCROLL_BOTTOM;
                                work->item_anim[3] = 6;
                            }
                        }
                        if (x1_PadData.half_30 & PAD_SQUARE) {
                            if (work->display.mark_count != 0) {
                                work->column_index = work->column_index + 1;
                                if ((int)work->display.mark_count - 1 < (signed char)work->column_index - 1) {
                                    work->column_index = 1;
                                }
                                work->scrol_type = UMN_MAIL_SCROLL_NEXT_COLUMN;
                            }
                        }
                    }
                }
                /* Applies the scroll requested above. */
                kind = work->scrol_type;
                switch (kind) {
                case UMN_MAIL_SCROLL_LINE_UP:
                    cur = x1_StepShownLogical(&work->display.clip_y);
                    work->display.clip_y = work->display.clip_y - 8;
                    if ((short)work->display.clip_y < 48) {
                        work->display.clip_y = 48;
                    }
                    quotient = ((short)work->display.clip_y - 48) / (short)work->display.render_height;
                    x1_StepShownMove(&work->display.clip_y, cur, work->display.clip_y);
                    work->scrol_type = UMN_MAIL_SCROLL_NONE;
                    work->now_page = quotient;
                    break;
                case UMN_MAIL_SCROLL_LINE_DOWN:
                    cur = x1_StepShownLogical(&work->display.clip_y);
                    work->display.clip_y = work->display.clip_y + 8;
                    if ((short)work->display.clip_y > (short)work->display.clip_height - (short)work->display.render_height) {
                        work->display.clip_y = work->display.clip_height - work->display.render_height;
                    }
                    quotient = ((short)work->display.clip_y - 48) / (short)work->display.render_height;
                    x1_StepShownMove(&work->display.clip_y, cur, work->display.clip_y);
                    work->scrol_type = UMN_MAIL_SCROLL_NONE;
                    work->now_page = quotient;
                    break;
                case UMN_MAIL_SCROLL_PAGE_UP:
                case UMN_MAIL_SCROLL_PAGE_DOWN:
                case UMN_MAIL_SCROLL_TOP:
                case UMN_MAIL_SCROLL_BOTTOM:
                case UMN_MAIL_SCROLL_NEXT_COLUMN:
                    cur = work->display.clip_y;
                    switch (work->scrol_type) {
                    case UMN_MAIL_SCROLL_PAGE_UP:
                    case UMN_MAIL_SCROLL_PAGE_DOWN:
                        target = work->now_page * work->display.render_height + 48;
                        if ((short)work->display.clip_height - (short)work->display.render_height < target) {
                            target = work->display.clip_height - work->display.render_height;
                        }
                        break;
                    case UMN_MAIL_SCROLL_TOP: target = 48; break;
                    case UMN_MAIL_SCROLL_BOTTOM: target = work->display.clip_height - work->display.render_height; break;
                    case UMN_MAIL_SCROLL_NEXT_COLUMN:
                        if (work->column_index != 0) {
                            target = work->display.marks[(signed char)work->column_index - 1];
                        }
                        break;
                    default: break;
                    }
                    x1_MoveSlide(&work->display.clip_y, &target, 3.0f);
                    cur = mailSlideLogical(&work->display.clip_y);
                    if (cur == target) {
                        if (work->scrol_type != UMN_MAIL_SCROLL_PAGE_DOWN) {
                            quotient = ((int)cur - 48) / (short)work->display.render_height;
                            work->now_page = quotient;
                        }
                        work->scrol_type = UMN_MAIL_SCROLL_NONE;
                    }
                    break;
                default: break;
                }
                break;
            case UMN_MAIL_STEP_FOLDER: work->step = UMN_MAIL_DISP_CLOSE; break;
            case UMN_MAIL_STEP_REPLY_SELECT:
                work->state = 0;
                work->step = UMN_MAIL_DISP_NAME_PREPARE;
                break;
            case UMN_MAIL_STEP_EVENT: work->step = UMN_MAIL_DISP_CLOSE; break;
            default: x1_UmnWork.moving = 0; break;
            }
            break;
        case UMN_MAIL_DISP_CLOSE:
            work->flag_06 = 0;
            work->flag_07 = 0;
            goal50_x = 3;
            goal50_y = 3;
            x1_MoveSlide(&work->slide_x, &goal50_x, 3.0f);
            x1_MoveSlide(&work->slide_y, &goal50_y, 3.0f);
            work->pos_x = 256 - (unsigned short)work->slide_x;
            work->pos_y = 259 - (unsigned short)work->slide_y;
            work->window.width = work->slide_x * 2;
            work->window.height = work->slide_y * 2;
            work->display.render_width = work->window.width - 6;
            work->display.render_height = work->window.height - 6;
            if (mailSlideLogical(&work->slide_x) == goal50_x && mailSlideLogical(&work->slide_y) == goal50_y) {
                work->step = UMN_MAIL_DISP_IDLE;
                work->state = 0;
            }
            break;
        case UMN_MAIL_DISP_NAME_PREPARE:
            work->slide_x = 6;
            work->slide_y = 6;
            work->window.width = 6;
            work->window.height = 6;
            x1_tyaUmlDispParamReset(&work->display, 0);
            work->display.resource_id = x1_UmnWork.selected_reply;
            work->display.clip_y = 48;
            work->display.render_width = 6;
            work->display.render_height = 6;
            work->shown_entry = x1_UmnWork.selected_reply;
            work->step = UMN_MAIL_DISP_NAME_OPEN;
            work->flag_06 = 0;
            work->flag_07 = 0;
            if (work->display.resource_id >= 0) {
                x1_tyaUmlDispPreload(&work->display);
            }
            break;
        case UMN_MAIL_DISP_NAME_OPEN:
            work->state = 1;
            goal70_x = 240;
            goal70_y = 123;
            x1_MoveSlide(&work->slide_x, &goal70_x, 3.0f);
            x1_MoveSlide(&work->slide_y, &goal70_y, 3.0f);
            work->pos_x = (unsigned short)goal70_x - work->slide_x + 16;
            work->pos_y = (unsigned short)goal70_y - work->slide_y + 128;
            work->window.width = work->slide_x * 2;
            work->window.height = work->slide_y * 2;
            work->display.clip_x = (unsigned short)goal70_x - work->slide_x;
            work->display.render_width = work->window.width - 6;
            work->display.render_height = work->window.height - 6;
            if (mailSlideLogical(&work->slide_x) == goal70_x && mailSlideLogical(&work->slide_y) == goal70_y) {
                work->step = UMN_MAIL_DISP_NAME_SHOWN;
            }
            if (work->shown_entry != x1_UmnWork.selected_reply) {
                work->state = 0;
                work->step = UMN_MAIL_DISP_NAME_PREPARE;
            }
            break;
        case UMN_MAIL_DISP_NAME_SHOWN:
            switch (x1_UmnWork.tab_state) {
            case UMN_MAIL_STEP_FOLDER: work->step = UMN_MAIL_DISP_CLOSE; break;
            case UMN_MAIL_STEP_READ:
                work->state = 0;
                work->step = UMN_MAIL_DISP_WAIT_MODEL;
                break;
            default:
                if (work->shown_entry != x1_UmnWork.selected_reply) {
                    work->state = 0;
                    work->step = UMN_MAIL_DISP_NAME_PREPARE;
                }
                break;
            }
            break;
        default: break;
        }

        if (work->state != 0) {
            if (x1_StepDrawRun || x1_StepDrawReached < 1.0f) {
                mailDispGeometry(work);
            }
            work->window.x = work->pos_x;
            work->window.y = work->pos_y;
            work->window.style = work->pos_kind;
            x1_WindowDXMain(&work->window);
            work->display.render_x = work->pos_x + 1795;
            work->display.render_y = work->pos_y + 1827;
            work->display.color = (unsigned int)(work->pos_kind + 2);
            x1_tyaUmlDispMain(&work->display);
            if (work->flag_06 != 0) {
                quotient = ((short)work->display.clip_height - 48) / (short)work->display.render_height;
                if (quotient != 0) {
                    if (work->display.clip_y != 48) {
                        work->cursor_slots[0].x = work->pos_x + work->window.width - 17;
                        work->cursor_slots[0].y = work->pos_y + 4;
                        x1_eCursolMain(&work->cursor_slots[0]);
                    }
                    if (work->display.clip_y < (short)work->display.clip_height - (short)work->display.render_height) {
                        work->cursor_slots[1].x = work->pos_x + work->window.width - 17;
                        work->cursor_slots[1].y = work->pos_y + work->window.height - 19;
                        x1_eCursolMain(&work->cursor_slots[1]);
                    }
                }
            }
            goal_b = 0;
            if (work->flag_07 != 0) {
                goal_b = 70;
            }
            x1_MoveSlide(&work->scroll_target, &goal_b, 3.0f);
            work->message.x = 64;
            work->message.y = 480 - work->scroll_target;
            x1_eMessageMain(&work->message);
            work->tex_addr = x1_UmnTexAddr;
            x1_endPrintExtFunc(0, END_PRINT_CMD_FONT_TEX_CHANGE, &work->tex_addr);
            for (i = 0; i < 4; i++) {
                if (!x1_StepDrawRun && work->item_anim[i] != 0) {
                    if (i < 2) {
                        work->item_anim[i] = work->item_anim[i] + 1;
                    } else {
                        work->item_anim[i] = work->item_anim[i] - 1;
                    }
                }
                work->sprites[i].x = 256 + 32 * i;
                /* The arrow's animation where the picture has reached. */
                work->sprites[i].y = x1_StepBetween(mailDispItemFrom[i], work->item_anim[i], x1_StepDrawReached) -
                                     work->scroll_target + 480;
                x1_eSpriteMain(&work->sprites[i]);
            }
            x1_endPrintExtFunc(0, END_PRINT_CMD_FONT_TEX_RELOAD, 0);
        }
        break;
    default: break;
    }

    x1_xglFontDebugPrintf(16, 128, x1_mailScrollTypeDebugFormat, work->scrol_type);
    x1_xglFontDebugPrintf(16, 136, x1_mailNowPageDebugFormat, work->now_page);
}

/*
 * Reply name window task: slides the window in when the reply selection starts and out
 * when it ends, and draws one line per UmnWork.reply_ids entry, showing the subject of that mail.
 */
void x1_tskUmnMailHensin(UmnObjectTask *task, void *data) {
    UmnMailHensinWork *work = data;
    short goal[2];
    unsigned char mail_mode;
    int i;
    UmnMailHeader *header;

    mail_mode = x1_UmnWork.mode;
    if (mailTaskSkip(task)) {
        return;
    }
    switch (task->state) {
    case UMN_TASK_INIT:
        work->anchor_x = 528 + x1_frame_picture_extend();
        work->anchor_y = 48;
        work->anchor_color = 0x00ff0000;
        x1_WindowDXSet(&work->window);
        work->window.x = work->anchor_x;
        work->window.y = work->anchor_y;
        work->window.width = 302;
        work->window.height = 78;
        work->window.state = mail_mode;
        x1_WindowDXMain(&work->window);
        work->window.state = WINDOWDX_STATE_READY;
        x1_eCursolSet(&work->x1_cursor, 0);
        work->state = 0;
        work->step = UMN_MAIL_HENSIN_IDLE;
        break;
    case UMN_TASK_RUN:
        if (x1_StepDrawRun) {
            x1_StepShownAgain(&work->anchor_x);
        }
        switch (x1_StepDrawRun ? -1 : work->step) {
        case UMN_MAIL_HENSIN_IDLE:
            work->state = 0;
            work->step = UMN_MAIL_HENSIN_WAIT;
            x1_eCursolModeChange(&work->x1_cursor, E_MODE_HIDE_START);
        case UMN_MAIL_HENSIN_WAIT:
            if (x1_UmnWork.tab_state == UMN_MAIL_STEP_REPLY_SELECT) {
                work->step = UMN_MAIL_HENSIN_SLIDE_IN;
                work->state = 1;
                x1_eCursolModeChange(&work->x1_cursor, E_MODE_SHOW_START);
            }
            break;
        case UMN_MAIL_HENSIN_SLIDE_IN:
            goal[0] = 16;
            x1_MoveSlide(&work->anchor_x, &goal[0], 3.0f);
            if (mailSlideLogical(&work->anchor_x) == goal[0]) {
                work->step = UMN_MAIL_HENSIN_SHOWN;
            }
            break;
        case UMN_MAIL_HENSIN_SHOWN:
            if ((x1_UmnWork.tab_state >> 4) != (UMN_MAIL_STEP_REPLY_OPEN >> 4)) {
                work->step = UMN_MAIL_HENSIN_SLIDE_OUT;
            } else {
                x1_UmnWork.moving = 0;
            }
            break;
        case UMN_MAIL_HENSIN_SLIDE_OUT:
            goal[1] = 528 + x1_frame_picture_extend();
            x1_MoveSlide(&work->anchor_x, &goal[1], 3.0f);
            if (mailSlideLogical(&work->anchor_x) == goal[1]) {
                work->step = UMN_MAIL_HENSIN_IDLE;
            }
            break;
        default: break;
        }
        break;
    default: break;
    }
    if (work->state == 0) {
        return;
    }
    work->window.x = work->anchor_x;
    work->window.y = work->anchor_y;
    work->window.style = work->anchor_color;
    x1_WindowDXMain(&work->window);
    if (!x1_StepDrawRun) {
        x1_eMessageSet(&work->message, text_2);
    }
    work->message.x = work->window.x + 19;
    work->message.y = work->window.y + 3;
    work->message.draw_parameter = work->window.style + 2;
    if (!x1_StepDrawRun) {
        x1_eMessageModeChange(&work->message, E_MODE_SHOW_START);
    }
    x1_eMessageMain(&work->message);
    for (i = 0; i < x1_UmnWork.reply_count; i++) {
        if (!x1_StepDrawRun) {
            header = x1_UmnMailHeaderGet(x1_UmnWork.reply_ids[i]);
            x1_eMessageSet(&work->messages[i], header->subject);
        }
        work->messages[i].x = work->window.x + 59;
        work->messages[i].draw_parameter = work->window.style + 2;
        work->messages[i].y = work->window.y + i * 24 + 3;
        if (!x1_StepDrawRun) {
            x1_eMessageModeChange(&work->messages[i], E_MODE_SHOW_START);
        }
        x1_eMessageMain(&work->messages[i]);
    }
    work->x1_cursor.x = work->window.x + 3;
    work->x1_cursor.y = work->messages[x1_UmnWork.mail_cursor].y + 4;
    work->x1_cursor.work = work->window.style + 2;
    x1_eCursolMain(&work->x1_cursor);
}

/*
 * Mail menu task: opens the Read, History, Attach and Back menu for the mail step (with the
 * entries that cannot be used locked) and the reply confirmation window, and slides them
 * in and out.
 */
void x1_tskUmnMailMenu(UmnObjectTask *task, void *data) {
    UmnMailMenuWork *work = data;
    int i;

    if (mailTaskSkip(task)) {
        return;
    }

    switch (task->state) {
    case UMN_TASK_INIT:
        work->origin_x = 528;
        work->origin_y = 48;
        work->color = 0x00fffff0;
        work->window1_visible = 0;
        x1_WindowDXSet(&work->window1);
        work->window1.style = work->color;
        work->window1.tag_id = x1_text(X1_TEXT_OV02_MAIL_SELECT_TAG_TEXT);
        work->window1.width = 169;
        work->window1.height = 86;
        work->select1.text = text_3_00A10650[1];
        work->window1.close_callback_arg = &work->select1;
        work->select1.rows = 3;
        work->select1.heading = text_3_00A10650[0];
        work->window1.close_callback = x1_MenuSelectWindow;
        work->window2_visible = 0;
        x1_WindowDXSet(&work->window2);
        work->window2.style = work->color;
        work->window2.width = 125;
        work->window2.height = 102;
        work->select2.rows = 2;
        work->window2.tag_id = x1_text(X1_TEXT_OV02_MAIL_MENU_TAG_TEXT);
        work->window2.close_callback = x1_MenuSelectWindow;
        work->window2.close_callback_arg = &work->select2;
        work->state = UMN_MAIL_MENU_IDLE;
        work->flag = 0;
        break;

    case UMN_TASK_RUN:
        if (x1_StepDrawRun) {
            x1_StepShownAgain(&work->window1.x);
            x1_StepShownAgain(&work->window2.x);
        }
        switch (x1_StepDrawRun ? -1 : work->state) {
        case UMN_MAIL_MENU_IDLE:
            work->flag = 1;
            work->state = UMN_MAIL_MENU_WAIT;
            /* fall through */
        case UMN_MAIL_MENU_WAIT:
            switch (x1_UmnWork.tab_state) {
            case UMN_MAIL_STEP_MENU:
                for (i = 0; i < UMN_MAIL_MENU_ENTRIES; i++) {
                    work->entries[i].name = text2_4[i];
                    work->entries[i].locked = 0;
                }
                if (x1_UmnWork.mail_selection_state != 0) {
                    work->entries[UMN_MAIL_MENU_HISTORY].locked = 1;
                }
                if (x1_UmnWork.mail_has_data != 0 && x1_UmnWork.mail_text_ready != 0) {
                    work->entries[UMN_MAIL_MENU_ATTACH].locked = 0;
                } else {
                    work->entries[UMN_MAIL_MENU_ATTACH].locked = 1;
                }
                /* The menu lies over the centred text window and waits outside the wide picture. */
                work->window2.x = -125 - x1_frame_picture_extend();
                work->window2.y = 176;
                work->select2.commands = work->entries;
                work->window2_visible = 1;
                work->window2.state = WINDOWDX_STATE_OPEN;
                work->select2.x1_cursor = 0;
                x1_WindowDXMain(&work->window2);
                work->window2.state = WINDOWDX_STATE_READY;
                work->state = UMN_MAIL_MENU_SLIDE_IN;
                break;
            case UMN_MAIL_STEP_REPLY_CONFIRM:
                work->window1.x = 528 + x1_frame_picture_extend();
                work->window1.y = 40;
                work->window1_visible = 1;
                work->window1.state = WINDOWDX_STATE_OPEN;
                work->select1.x1_cursor = 0;
                x1_WindowDXMain(&work->window1);
                work->window1.state = WINDOWDX_STATE_READY;
                work->state = UMN_MAIL_CONFIRM_SLIDE_IN;
            }
            break;
        case UMN_MAIL_MENU_SLIDE_IN: {
            short target = 16;
            x1_MoveSlide(&work->window2.x, &target, 3.0f);
            if (mailSlideLogical(&work->window2.x) == target) {
                work->state = UMN_MAIL_MENU_SHOWN;
            }
            break;
        }
        case UMN_MAIL_MENU_SHOWN:
            work->select2.x1_cursor = x1_UmnWork.x1_cursor;
            if (x1_UmnWork.tab_state != UMN_MAIL_STEP_MENU) {
                work->state = UMN_MAIL_MENU_SLIDE_OUT;
            } else {
                x1_UmnWork.moving = 0;
            }
            break;
        case UMN_MAIL_MENU_SLIDE_OUT: {
            short target = -125 - x1_frame_picture_extend();
            x1_MoveSlide(&work->window2.x, &target, 3.0f);
            if (mailSlideLogical(&work->window2.x) == target) {
                work->state = UMN_MAIL_MENU_IDLE;
                work->window2_visible = 0;
            }
            break;
        }
        case UMN_MAIL_CONFIRM_SLIDE_IN: {
            short target = 496 - work->window1.width;
            x1_MoveSlide(&work->window1.x, &target, 3.0f);
            if (mailSlideLogical(&work->window1.x) == target) {
                work->state = UMN_MAIL_CONFIRM_SHOWN;
            }
            break;
        }
        case UMN_MAIL_CONFIRM_SHOWN:
            work->select1.x1_cursor = x1_UmnWork.confirm_cursor;
            if (x1_UmnWork.tab_state != UMN_MAIL_STEP_REPLY_CONFIRM) {
                work->state = UMN_MAIL_CONFIRM_SLIDE_OUT;
            } else {
                x1_UmnWork.moving = 0;
            }
            break;
        case UMN_MAIL_CONFIRM_SLIDE_OUT: {
            short target = 528 + x1_frame_picture_extend();
            x1_MoveSlide(&work->window1.x, &target, 3.0f);
            if (mailSlideLogical(&work->window1.x) == target) {
                work->state = UMN_MAIL_MENU_IDLE;
                work->window1_visible = 0;
            }
            break;
        }
        }
        break;
    }

    if (work->flag) {
        if (work->window1_visible) {
            x1_WindowDXMain(&work->window1);
        }
        if (work->window2_visible) {
            x1_WindowDXMain(&work->window2);
        }
    }
    x1_xglFontDebugPrintf(0, 40, x1_mailYesNoDebugFormat, work->state);
}

/*
 * Extra window task: slides three message slots and two numbered ribbon rows in and out for
 * the mail step, and shades the text_5 bars for the read and reply steps.
 */
void x1_tskUmnMailExWin(UmnObjectTask *task, void *data) {
    UmnMailExWork *work = data;
    int i;

    if (mailTaskSkip(task)) {
        return;
    }
    switch (task->state) {
    case UMN_TASK_INIT:
        work->window_x = 528;
        work->window_y = 32;
        work->window_color = 0x00fffff0;
        for (i = 0; i < 3; i++) {
            work->slots[i].slide_x = 528;
            work->slots[i].slide_y = 16;
            x1_eMessageSet(&work->slots[i].message, text_5[i]);
            x1_eMessageModeChange(&work->slots[i].message, E_MODE_SHOW_START);
        }
        for (i = 0; i < 2; i++) {
            work->rows[i].slide_x = -272;
            work->rows[i].slide_y = 48;
            x1_eRibbonSet(&work->rows[i].ribbon, 3);
            work->rows[i].ribbon.width = 256;
            work->rows[i].ribbon.height = 24;
            x1_eTagFontSet(&work->rows[i].tag, x1_text(X1_TEXT_OV02_MAIL_NUMBER_TAG_TEXT));
            x1_eNumberSet(&work->rows[i].number, 0);
        }
        work->unmodeled_00 = 0;
        work->state = 0;
        break;

    case UMN_TASK_RUN: {
        short slots[3];
        short targets[3];

        for (i = 0; i < 3; i++) {
            slots[i] = 528;
            targets[i] = -272;
        }
        /* A draw run keeps the colours of the last pass: the slides only draw. */
        switch (x1_StepDrawRun ? -1 : x1_UmnWork.tab_state) {
        case UMN_MAIL_STEP_FOLDER_OPEN:
        case UMN_MAIL_STEP_FOLDER:
        case UMN_MAIL_STEP_MENU_OPEN:
        case UMN_MAIL_STEP_MENU:
        case UMN_MAIL_STEP_ATTACH_OPEN:
        case UMN_MAIL_STEP_ATTACH_DONE: targets[0] = 0; break;
        case UMN_MAIL_STEP_READ_OPEN:
        case UMN_MAIL_STEP_READ: {
            unsigned char *text = text_5[1];
            unsigned char *shade_bars = text + 1;
            unsigned char *cell = text + 15;

            if (x1_UmnWork.header_gate_flag) {
                shade_bars[2] = -128;
                shade_bars[1] = -128;
                shade_bars[0] = -128;
            } else {
                shade_bars[2] = UMN_MAIL_TEXT_DIM;
                shade_bars[1] = UMN_MAIL_TEXT_DIM;
                shade_bars[0] = UMN_MAIL_TEXT_DIM;
            }
            if (x1_UmnWork.entry == UMN_MAIL_ID_REPLY_REQUIRED &&
                !(x1_UmnMailDataGet(UMN_MAIL_ID_REPLY_REQUIRED)[0] & UMN_MAIL_REPLY_MASK)) {
                cell[2] = UMN_MAIL_TEXT_DIM;
                cell[1] = UMN_MAIL_TEXT_DIM;
                cell[0] = UMN_MAIL_TEXT_DIM;
            } else {
                cell[2] = -128;
                cell[1] = -128;
                cell[0] = -128;
            }
            slots[1] = 272;
            break;
        }
        case UMN_MAIL_STEP_REPLY_OPEN:
        case UMN_MAIL_STEP_REPLY_SELECT: {
            unsigned char *cell = text_5[2] + 1;

            if (x1_UmnWork.price_balance >= 0) {
                cell[2] = -128;
                cell[1] = -128;
                cell[0] = -128;
            } else {
                cell[2] = UMN_MAIL_TEXT_DIM;
                cell[1] = UMN_MAIL_TEXT_DIM;
                cell[0] = UMN_MAIL_TEXT_DIM;
            }
            slots[2] = 272;
            break;
        }
        default: break;
        }

        /* The hint slots slide in from the right edge. */
        x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
        for (i = 0; i < 3; i++) {
            x1_MoveSlide(&work->slots[i].slide_x, &slots[i], 3.0f);
            work->slots[i].message.x = work->slots[i].slide_x;
            work->slots[i].message.y = work->slots[i].slide_y;
            work->slots[i].message.draw_parameter = work->window_color;
            x1_eMessageMain(&work->slots[i].message);
        }
        /* The position rows slide in from the left edge. */
        x1_frame_anchor_set(ZR_ANCHOR_LEFT);
        for (i = 0; i < 2; i++) {
            x1_MoveSlide(&work->rows[i].slide_x, &targets[i], 3.0f);
            work->rows[i].ribbon.x = work->rows[i].slide_x;
            work->rows[i].ribbon.y = work->rows[i].slide_y;
            work->rows[i].ribbon.work = work->window_color;
            x1_eRibbonMain(&work->rows[i].ribbon);
            work->rows[i].tag.x = work->rows[i].slide_x + 188;
            work->rows[i].tag.work = work->rows[i].ribbon.work + 1;
            work->rows[i].tag.y = work->rows[i].slide_y + 4;
            x1_eTagFontMain(&work->rows[i].tag);
            work->rows[i].number.x = work->rows[i].tag.x + 30;
            work->rows[i].number.y = work->rows[i].tag.y;
            work->rows[i].number.work = work->rows[i].tag.work;
            work->rows[i].number.format = 3;
            work->rows[i].number.value = x1_UmnWork.count * 65536 + x1_UmnWork.list_cursor + 1;
            work->rows[i].number.x1_digits = 2;
            x1_eNumberMain(&work->rows[i].number);
        }
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        break;
    }
    }
}

/*
 * Rebuilds mail_folder. With a selection active it holds the history path from the root to
 * the selected mail; otherwise it holds the saved mail list, oldest first. Sets the list
 * cursor, row and scroll to match.
 */
/*
 * Returns 1 when the history below mail_id contains the selected mail (UmnWork.entry). The
 * original wrote it as a nested function of UmnMailFolderSet. It uses nothing of that
 * function's frame.
 */
static int SisoSiso(int mail_id) {
    int child_index = 0;
    UmnHistoryNode *children = x1_UmnHistoryTreeGet(mail_id);

    if (children == 0) {
        return 0;
    }
    do {
        int child_id = children->children[child_index];

        child_index++;
        if (child_id < 0) {
            return 0;
        }
        if (child_id == x1_UmnWork.entry || SisoSiso(child_id)) {
            return 1;
        }
    } while (child_index < UMN_MAIL_HISTORY_CHILDREN);
    return 0;
}

void x1_UmnMailFolderSet(void) {
    int i;
    unsigned char *folder;
    UmnHistoryNode *history;
    signed char *ids;

    if (x1_UmnWork.mail_selection_state != 0) {
        int selected;

        x1_UmnWork.saved_list_cursor = x1_UmnWork.list_cursor;
        x1_UmnWork.saved_scroll = x1_UmnWork.scroll;
        selected = x1_UmnWork.entry;
        x1_UmnWork.saved_row = x1_UmnWork.row;
        folder = x1_mail_folder;

        /* The root folder is the first mail whose history holds the selection. */
        for (i = 0; i < UMN_MAIL_HISTORY_ROOTS; i++) {
            if (SisoSiso(i)) {
                selected = i;
                break;
            }
        }
        *folder++ = selected;
        x1_UmnWork.count = 1;

        /* Follow the first readable child of every level down the tree. */
        history = x1_UmnHistoryTreeGet(selected);
        while (history != 0) {
            for (i = 0; i < UMN_MAIL_HISTORY_CHILDREN; i++) {
                if (history->children[i] < 0) {
                    continue;
                }
                if ((x1_UmnMailDataGet(history->children[i])[0] & UMN_MAIL_FLAG_RECEIVED) == 0) {
                    continue;
                }
                x1_UmnWork.count++;
                *folder++ = history->children[i];
                history = x1_UmnHistoryTreeGet(history->children[i]);
                break;
            }
            if (i == UMN_MAIL_HISTORY_CHILDREN) {
                break;
            }
        }

        for (i = 0; i < x1_UmnWork.count; i++) {
            if (x1_mail_folder[i] == x1_UmnWork.entry) {
                break;
            }
        }
        x1_UmnWork.list_cursor = i;
        if (i >= UMN_MAIL_FOLDER_VISIBLE) {
            x1_UmnWork.row = UMN_MAIL_FOLDER_VISIBLE - 1;
            x1_UmnWork.scroll = i - (UMN_MAIL_FOLDER_VISIBLE - 1);
        } else {
            x1_UmnWork.row = i;
        }
    } else {
        int entry;

        x1_UmnWork.count = 0;
        for (ids = x1_UmnMailSaveData()->mail_ids; *ids != -1; ids++) {
            x1_UmnWork.count++;
        }
        /* The list is stored newest first; the folder shows it oldest first. */
        for (entry = 0; entry < x1_UmnWork.count; entry++) {
            x1_mail_folder[entry] = *--ids;
        }
        x1_UmnWork.scroll = x1_UmnWork.saved_scroll;
        x1_UmnWork.row = x1_UmnWork.saved_row;
        x1_UmnWork.list_cursor = x1_UmnWork.saved_list_cursor;
        x1_UmnWork.entry = x1_mail_folder[(signed char)x1_UmnWork.saved_list_cursor];
    }
}

/*
 * Mail screen state machine. INIT creates the mail tasks and the folder list; later steps
 * move the tab state through the folder, menu, read, reply and attachment steps.
 */
void x1_UmnMail(int menu_id) {
    int i;

    /* A draw run (main/step_loop.h) changes nothing: the tasks draw. */
    if (x1_StepDrawRun) {
        x1_xglFontDebugPrintf(0, 80, x1_mailTabStateDebugFormat, (unsigned char)x1_UmnWork.tab_state);
        x1_xglFontDebugPrintf(0, 88, x1_mailListCursorDebugFormat, x1_UmnWork.list_cursor, x1_UmnWork.count);
        x1_xglFontDebugPrintf(0, 96, x1_mailDirectionDebugFormat, x1_UmnWork.direction);
        return;
    }
    switch (x1_UmnWork.tab_state) {
    case UMN_STEP_INIT: {
        unsigned char *task_base;

        /* The work blocks of the seven tasks follow each other from UmnWorkEnd, each on a
         * 16-byte boundary, and the event text buffer follows the last one. */
        task_base = x1_UmnWorkAlign(x1_UmnWorkEnd);
        x1_UmnObjectTaskCreate(x1_tskUmnMailPas, task_base);
        task_base = x1_UmnWorkAlign(task_base + sizeof(UmnMailPasWork));
        x1_UmnObjectTaskCreate(x1_tskUmnMailInfo, task_base);
        task_base = x1_UmnWorkAlign(task_base + sizeof(struct UmnMailInfoWork));
        x1_UmnObjectTaskCreate(x1_tskUmnMailFolder, task_base);
        task_base = x1_UmnWorkAlign(task_base + sizeof(UmnMailFolderWork));
        x1_UmnObjectTaskCreate(x1_tskUmnMailHensin, task_base);
        task_base = x1_UmnWorkAlign(task_base + sizeof(UmnMailHensinWork));
        x1_UmnObjectTaskCreate(x1_tskUmnMailMenu, task_base);
        task_base = x1_UmnWorkAlign(task_base + sizeof(UmnMailMenuWork));
        x1_UmnObjectTaskCreate(x1_tskUmnMailExWin, task_base);
        task_base = x1_UmnWorkAlign(task_base + sizeof(UmnMailExWork));
        x1_UmnObjectTaskCreate(x1_tskUmnMailDisp, task_base);
        x1_UmnEventTextInit(task_base + sizeof(UmnMailDispWork));
        if (menu_id == 1) {
            x1_UmnWork.tab_state = UMN_MAIL_STEP_READ_WAIT;
            x1_UmnWork.wait = 2;
        } else {
            x1_UmnWork.tab_state = UMN_MAIL_STEP_FOLDER_OPEN;
        }
        x1_UmnMailFolderSet();
        if (x1_UmnWork.count == 0) {
            x1_UmnChangeTopLevel(0);
            return;
        }
        break;
    }
    case UMN_MAIL_STEP_SWITCH_OPEN:
        x1_UmnWork.moving = 1;
        x1_UmnWork.tab_state = UMN_MAIL_STEP_SWITCH;
        /* fall through */
    case UMN_MAIL_STEP_SWITCH:
        if (x1_UmnWork.moving == 0) {
            x1_UmnWork.tab_state = UMN_MAIL_STEP_FOLDER_OPEN;
            x1_UmnWork.mail_selection_state ^= 1;
        }
        break;
    case UMN_MAIL_STEP_FOLDER_OPEN:
        x1_UmnWork.tab_state = UMN_MAIL_STEP_FOLDER;
        x1_UmnWork.moving = 1;
        do {
            x1_UmnWork.direction = 0;
        } while (0);
        x1_UmnWork.wait = 0;
        x1_UmnMailFolderSet();
        /* fall through */
    /* Folder list: the pad moves the cursor and scrolls the list at its edges. */
    case UMN_MAIL_STEP_FOLDER: {
        if (x1_UmnWork.moving == 0) {
            if (x1_UmnWork.wait == 0) {
                signed char scroll_dir = 0;

                if ((x1_PadData.half_30 & PAD_UP) != 0) {
                    if (x1_UmnWork.list_cursor == 0) {
                        if ((x1_PadData.mappedPressed & PAD_UP) != 0) {
                            scroll_dir = -1;
                        }
                    } else if (x1_UmnWork.row == 0) {
                        scroll_dir = -1;
                    } else if ((x1_PadData.mappedRepeat & PAD_UP) != 0) {
                        scroll_dir = -1;
                    }
                } else if ((x1_PadData.half_30 & PAD_DOWN) != 0) {
                    if (x1_UmnWork.list_cursor == x1_UmnWork.count - 1) {
                        if ((x1_PadData.mappedPressed & PAD_DOWN) != 0) {
                            scroll_dir = 1;
                        }
                    } else if (x1_UmnWork.row == UMN_MAIL_FOLDER_VISIBLE - 1) {
                        scroll_dir = 1;
                    } else {
                        {
                            int right_bits = x1_PadData.mappedRepeat & PAD_DOWN;

                            scroll_dir = right_bits != 0;
                        }
                    }
                }

                if (scroll_dir != 0) {
                    int last_index = (unsigned char)x1_UmnWork.count - 1;
                    struct UmnMailEdgePair sel_edges;
                    struct UmnMailEdgePair sel_init = {{0, last_index}};
                    struct UmnMailEdgePair vis_edges;
                    struct UmnMailEdgePair vis_init;
                    int idx;

                    sel_edges = sel_init;
                    vis_init.edge[1] = last_index;
                    vis_init.edge[0] = 0;
                    vis_edges = vis_init;
                    idx = ((-scroll_dir) >> 1) & 1;
                    if (vis_edges.edge[1] >= UMN_MAIL_FOLDER_VISIBLE) {
                        vis_edges.edge[1] = UMN_MAIL_FOLDER_VISIBLE - 1;
                    }
                    x1_UmnWork.wait = 4;
                    if (x1_UmnWork.list_cursor == sel_edges.edge[idx]) {
                        x1_UmnWork.list_cursor = sel_edges.edge[idx ^ 1];
                    } else {
                        x1_UmnWork.list_cursor += scroll_dir;
                    }
                    if (x1_UmnWork.row == vis_edges.edge[idx]) {
                        if (x1_UmnWork.count >= UMN_MAIL_FOLDER_VISIBLE + 1) {
                            x1_UmnWork.direction = scroll_dir;
                            x1_UmnWork.scroll += scroll_dir;
                        } else {
                            x1_UmnWork.row = sel_edges.edge[idx ^ 1];
                        }
                    } else {
                        x1_UmnWork.row += scroll_dir;
                    }
                    x1_xglSoundEffectNormalID(SE_CURSOR, 0);
                } else {
                    if (x1_PadData.half_2a == PAD_CIRCLE) {
                        x1_UmnWork.tab_state = UMN_MAIL_STEP_MENU_OPEN;
                        x1_UmnWork.x1_cursor = 0;
                        x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                    }
                    if (x1_PadData.half_2a == PAD_CROSS) {
                        if (x1_UmnWork.mail_selection_state != 0) {
                            x1_UmnWork.tab_state = UMN_MAIL_STEP_SWITCH_OPEN;
                            x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                        } else {
                            x1_UmnWork.tab_state = UMN_STEP_LEAVE;
                            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                        }
                    }
                }
            }
        }

        /* Selects the mail under the cursor and flags its attachment state. */
        x1_UmnWork.mail_text_ready = 0;
        x1_UmnWork.mail_has_data = 0;
        x1_UmnWork.entry = (signed char)x1_mail_folder[x1_UmnWork.list_cursor];
        {
            UmnMailHeader *header;
            unsigned char *data;

            header = x1_UmnMailHeaderGet(x1_UmnWork.entry);
            if (header->attach != 0) {
                data = x1_UmnMailDataGet(x1_UmnWork.entry);
                x1_UmnWork.mail_has_data = 1;
                if ((data[1] & UMN_MAIL_ATTACH_TAKEN) == 0) {
                    x1_UmnWork.mail_text_ready = 1;
                }
            }
        }
        break;
    }
    case UMN_MAIL_STEP_MENU_OPEN:
        x1_UmnWork.tab_state = UMN_MAIL_STEP_MENU;
        x1_UmnWork.moving = 1;
        /* fall through */
    case UMN_MAIL_STEP_MENU:
        if (x1_UmnWork.moving == 0) {
            int new_cursor;

            new_cursor = x1_MenuSelectMove(x1_UmnWork.x1_cursor, UMN_MAIL_MENU_ENTRIES, 0);
            x1_UmnWork.x1_cursor = new_cursor;
            if (x1_PadData.mappedRepeat == PAD_CIRCLE) {
                switch ((signed char)new_cursor) {
                case UMN_MAIL_MENU_READ:
                    x1_UmnWork.tab_state = UMN_MAIL_STEP_READ_WAIT;
                    x1_UmnWork.wait = 2;
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                    break;
                case UMN_MAIL_MENU_HISTORY: {
                    int sound_id;

                    if (x1_UmnWork.mail_selection_state != 0) {
                        sound_id = SE_BUZZER;
                    } else {
                        x1_UmnWork.tab_state = UMN_MAIL_STEP_SWITCH_OPEN;
                        sound_id = SE_DECIDE;
                    }
                    x1_xglSoundEffectNormalID(sound_id, 0);
                    break;
                }
                case UMN_MAIL_MENU_BACK:
                    x1_UmnWork.tab_state = UMN_MAIL_STEP_FOLDER;
                    x1_UmnWork.wait = 8;
                    x1_UmnWork.moving = 1;
                    x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                    break;
                case UMN_MAIL_MENU_ATTACH:
                    if (x1_UmnWork.mail_has_data != 0 && x1_UmnWork.mail_text_ready != 0) {
                        x1_UmnWork.tab_state = UMN_MAIL_STEP_ATTACH_OPEN;
                        x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                    } else {
                        x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                    }
                    break;
                default: break;
                }
            }
            if (x1_PadData.mappedRepeat == PAD_CROSS) {
                x1_UmnWork.tab_state = UMN_MAIL_STEP_FOLDER;
                x1_UmnWork.wait = 8;
                x1_UmnWork.moving = 1;
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            }
        }
        break;
    case UMN_MAIL_STEP_READ_WAIT:
        if (x1_UmnWork.wait == 0) {
            x1_UmnWork.tab_state = UMN_MAIL_STEP_READ_OPEN;
            if (menu_id == 1) {
                x1_UmnWork.wait = 8;
            }
        }
        break;
    /* Opens the mail: copies its name slots, adds its items on first read, marks it read. */
    case UMN_MAIL_STEP_READ_OPEN: {
        unsigned char *data;
        UmnMailHeader *header;
        UmnMailSaveData *kosmos;
        unsigned char *src;
        unsigned char *dst;
        unsigned char reply_id;
        int reply_index;
        x1_UmnWork.tab_state = UMN_MAIL_STEP_READ;
        x1_UmnWork.moving = 1;
        header = x1_UmnMailHeaderGet(x1_UmnWork.entry);
        x1_UmnWork.reply_count = 0;
        src = header->reply_ids;
        for (reply_index = 0; reply_index < UMN_MAIL_REPLY_COUNT; reply_index++) {
            reply_id = *src++;
            if (reply_id != 0) {
                x1_UmnWork.reply_ids[reply_index] = reply_id;
                x1_UmnWork.reply_count++;
            } else {
                x1_UmnWork.reply_ids[reply_index] = UMN_MAIL_REPLY_NONE;
            }
        }
        x1_UmnWork.mail_cursor = 0;
        x1_UmnWork.selected_reply = x1_UmnWork.reply_ids[0];
        if (x1_UmnMailEventCheck(x1_UmnWork.entry) != 0) {
            x1_UmnWork.reply_count = 0;
        }
        data = x1_UmnMailDataGet(x1_UmnWork.entry);
        if ((data[0] & UMN_MAIL_FLAG_READ) == 0) {
            header = x1_UmnMailHeaderGet(x1_UmnWork.entry);
            kosmos = x1_UmnMailSaveData();
            for (i = 0; i < UMN_MAIL_KOSMOS_ITEMS; i++) {
                int item = header->kosmos_items[i];

                if (item != 0) {
                    kosmos->kosmos_items[i] += item;
                }
            }
            x1_UmnKosmosSpecialGetCheck(x1_UmnWork.entry);
        }
        {
            unsigned char *data;
            UmnMailHeader *header;

            data = x1_UmnMailDataGet(x1_UmnWork.entry);
            header = x1_UmnMailHeaderGet(x1_UmnWork.entry);
            data[0] |= UMN_MAIL_FLAG_READ;
            x1_UmnWork.header_gate_flag = 0;
            if ((data[0] & UMN_MAIL_FLAG_REPLY) == 0 && x1_UmnWork.reply_count != 0 &&
                (data[0] & UMN_MAIL_REPLY_MASK) == 0) {
                unsigned short limit = header->scenario_limit;

                if (x1_MenuScenarioNoGet() < limit) {
                    x1_UmnWork.header_gate_flag = 1;
                }
            }
        }
        {
            UmnMailHeader *header;
            unsigned char *data;

            header = x1_UmnMailHeaderGet(x1_UmnWork.entry);
            data = x1_UmnMailDataGet(x1_UmnWork.entry);
            data[1] |= header->attach;
            if (x1_UmnMailCompulsionDownLoadCheck(x1_UmnWork.entry) == 1) {
                data[1] |= UMN_MAIL_ATTACH_TAKEN;
                x1_UmnMailAttachSet(header->attach);
            }
        }
        /* fall through */
    }
    case UMN_MAIL_STEP_READ: {
        unsigned char *data;
        if (x1_UmnWork.moving == 0 && x1_UmnWork.wait == 0) {
            if (x1_PadData.half_2a == PAD_CROSS) {
                int ev;

                ev = x1_UmnMailEventCheck(x1_UmnWork.entry);
                if (ev != 0) {
                    data = x1_UmnMailDataGet(x1_UmnWork.entry);
                    data[0] |= UMN_MAIL_FLAG_EVENT_SEEN;
                    if (x1_UmnManzaiInit(ev) < 0) {
                        x1_UmnManzaiInit(0);
                    }
                    x1_UmnWork.tab_state = UMN_MAIL_STEP_EVENT;
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                } else if (x1_UmnWork.entry == UMN_MAIL_ID_REPLY_REQUIRED) {
                    data = x1_UmnMailDataGet(UMN_MAIL_ID_REPLY_REQUIRED);
                    if ((data[0] & UMN_MAIL_REPLY_MASK) != 0) {
                        x1_UmnWork.tab_state = UMN_MAIL_STEP_FOLDER;
                        x1_UmnWork.moving = 1;
                        x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                    } else {
                        x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                    }
                } else {
                    x1_UmnWork.tab_state = UMN_MAIL_STEP_FOLDER;
                    x1_UmnWork.moving = 1;
                    x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                }
            }
            if (x1_PadData.half_2a == PAD_CIRCLE) {
                if (x1_UmnWork.header_gate_flag != 0) {
                    x1_UmnWork.tab_state = UMN_MAIL_STEP_REPLY_OPEN;
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                } else {
                    x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                }
            }
        }
        break;
    }
    case UMN_MAIL_STEP_REPLY_OPEN: {
        UmnMailHeader *header;
        header = x1_UmnMailHeaderGet(x1_UmnWork.entry);
        x1_UmnWork.price_balance = header->cost;
        if (x1_dataMoneyBoxChk() < header->cost) {
            x1_UmnWork.price_balance = x1_dataMoneyBoxChk() - header->cost;
        }
        x1_UmnWork.moving = 1;
        x1_UmnWork.mail_cursor = 0;
        x1_UmnWork.wait = 16;
        x1_UmnWork.tab_state = UMN_MAIL_STEP_REPLY_SELECT;
        /* fall through */
    }
    case UMN_MAIL_STEP_REPLY_SELECT:
        if (x1_UmnWork.moving == 0 && x1_UmnWork.wait == 0) {
            int new_cursor;

            new_cursor = x1_MenuSelectMove(x1_UmnWork.mail_cursor, x1_UmnWork.reply_count, 0);
            if (new_cursor != x1_UmnWork.mail_cursor) {
                x1_UmnWork.mail_cursor = new_cursor;
                x1_UmnWork.wait = 8;
            } else if ((x1_PadData.half_2a & PAD_CIRCLE) != 0) {
                if (x1_UmnWork.price_balance >= 0) {
                    x1_UmnWork.tab_state = UMN_MAIL_STEP_REPLY_CONFIRM_OPEN;
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                } else {
                    x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                }
            } else if ((x1_PadData.half_2a & PAD_CROSS) != 0) {
                x1_UmnWork.tab_state = UMN_MAIL_STEP_READ;
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            }
        }
        x1_UmnWork.selected_reply = x1_UmnWork.reply_ids[x1_UmnWork.mail_cursor];
        break;
    case UMN_MAIL_STEP_REPLY_CONFIRM_OPEN:
        if (x1_UmnWork.mail_selection_state == 0) {
            x1_UmnWork.saved_row = 0;
            x1_UmnWork.saved_scroll = 0;
            x1_UmnWork.saved_list_cursor = 0;
        }
        x1_UmnWork.confirm_cursor = 0;
        x1_UmnWork.tab_state = UMN_MAIL_STEP_REPLY_CONFIRM;
        x1_UmnWork.moving = 1;
        /* fall through */
    case UMN_MAIL_STEP_REPLY_CONFIRM:
        if (x1_UmnWork.moving == 0) {
            int new_cursor;

            new_cursor = x1_MenuSelectMove(x1_UmnWork.confirm_cursor, UMN_MAIL_CONFIRM_ENTRIES, 0);
            x1_UmnWork.confirm_cursor = new_cursor;
            if (x1_PadData.half_2a == PAD_CIRCLE) {
                if ((signed char)new_cursor != 0) {
                    x1_UmnWork.tab_state = UMN_MAIL_STEP_REPLY_SELECT;
                    x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                } else {
                    x1_UmnWork.tab_state = UMN_MAIL_STEP_REPLY_SEND;
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                }
            }
            if (x1_PadData.half_2a == PAD_CROSS) {
                x1_UmnWork.tab_state = UMN_MAIL_STEP_REPLY_SELECT;
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            }
        }
        break;
    case UMN_MAIL_STEP_REPLY_SEND: {
        unsigned char *data;
        data = x1_UmnMailDataGet(x1_UmnWork.entry);
        data[0] |= (unsigned char)((x1_UmnWork.mail_cursor + 1) << UMN_MAIL_REPLY_SHIFT);
        {
            unsigned char *reply_data;

            reply_data = x1_UmnMailDataGet(x1_UmnWork.selected_reply);
            reply_data[0] |= UMN_MAIL_FLAG_RECEIVED | UMN_MAIL_FLAG_REPLY;
        }
        x1_UmnMailBoxSet(x1_UmnWork.selected_reply);
        if (x1_UmnWork.price_balance > 0) {
            x1_dataMoneyBoxDec(x1_UmnWork.price_balance);
        }
        x1_UmnWork.tab_state = UMN_MAIL_STEP_REPLY_DONE;
        x1_UmnWork.wait = 2;
        /* fall through */
    }
    case UMN_MAIL_STEP_REPLY_DONE:
        if (x1_UmnWork.wait == 0 && x1_PadData.half_2a == PAD_CIRCLE) {
            x1_UmnWork.tab_state = UMN_MAIL_STEP_FOLDER_OPEN;
            x1_xglSoundEffectNormalID(SE_DECIDE, 0);
        }
        break;
    case UMN_MAIL_STEP_ATTACH_OPEN: {
        unsigned char *data;
        UmnMailHeader *header;
        header = x1_UmnMailHeaderGet(x1_UmnWork.entry);
        data = x1_UmnMailDataGet(x1_UmnWork.entry);
        data[1] |= UMN_MAIL_ATTACH_TAKEN;
        data[1] |= header->attach;
        x1_UmnMailAttachSet(header->attach);
        x1_UmnWork.wait = 2;
        x1_UmnWork.tab_state = UMN_MAIL_STEP_ATTACH_DONE;
        /* fall through */
    }
    case UMN_MAIL_STEP_ATTACH_DONE:
        if (x1_UmnWork.wait == 0 && x1_PadData.half_2a == PAD_CIRCLE) {
            x1_UmnWork.tab_state = UMN_MAIL_STEP_FOLDER;
            x1_xglSoundEffectNormalID(SE_DECIDE, 0);
        }
        break;
    case UMN_MAIL_STEP_EVENT:
        if (x1_UmnManzaiControl() == 0) {
            x1_UmnWork.tab_state = UMN_MAIL_STEP_READ_WAIT;
            if (x1_UmnEventEndMailCheck(x1_UmnWork.entry) != 0) {
                x1_UmnMailFolderSet();
            }
        }
        break;
    case UMN_STEP_LEAVE:
        x1_UmnWork.tab_state = UMN_STEP_LEAVE_WAIT;
        x1_UmnWork.moving = 1;
        /* fall through */
    case UMN_STEP_LEAVE_WAIT:
        if (x1_UmnWork.moving == 0) {
            x1_tyaUmlDispCacheClear();
            x1_UmnChangeTopLevel(0);
        }
        break;
    }

    if (x1_UmnWork.wait != 0) {
        x1_UmnWork.wait--;
    }
    x1_xglFontDebugPrintf(0, 80, x1_mailTabStateDebugFormat, (unsigned char)x1_UmnWork.tab_state);
    x1_xglFontDebugPrintf(0, 88, x1_mailListCursorDebugFormat, x1_UmnWork.list_cursor, x1_UmnWork.count);
    x1_xglFontDebugPrintf(0, 96, x1_mailDirectionDebugFormat, x1_UmnWork.direction);
}

int x1_UmnMailDrawable(void);

/* 1 while the mail screen's tasks run: a draw run (main/step_loop.h) can draw every state of it. */
int x1_UmnMailDrawable(void) {
    return x1_UmnWork.mode == UMN_MODE_MAIL && x1_UmnWork.tab_state != UMN_STEP_INIT;
}

static char sikaku_1[16] = X1_TEXT_ARRAY(X1_TEXT_OV02_TSK_UMN_MAIL_PAS_SIKAKU_1);

static char text_2[9] = X1_TEXT_ARRAY(X1_TEXT_OV02_TSK_UMN_MAIL_PAS_TEXT_2);

static const char *text_3_00A10650[2] = {X1_TEXT_CELL(X1_TEXT_OV02_MAIL_CONFIRM_PROMPT),
                                         X1_TEXT_CELL(X1_TEXT_OV02_MAIL_YES_NO_CHOICES)};

static const char *text2_4[4] = {
    X1_TEXT_CELL(X1_TEXT_OV02_MAIL_READ_LABEL), X1_TEXT_CELL(X1_TEXT_OV02_MAIL_HISTORY_LABEL),
    X1_TEXT_CELL(X1_TEXT_OV02_MAIL_DOWNLOAD_LABEL), X1_TEXT_CELL(X1_TEXT_OV02_MAIL_CANCEL_LABEL)};

static unsigned char *text_5[3] = {x1_mailHistoryCaption, x1_mailReplyBackCaption, x1_mailSetCancelCaption};

unsigned char x1_mail_folder[128] = "";

struct UmnMailCaptionA x1_mailInfoCaptionTexts = {
    .text = {X1_TEXT_CELL(X1_TEXT_OV02_MAIL_OLD_PREFIX_TEXT), X1_TEXT_CELL(X1_TEXT_OV02_MAIL_NEW_PREFIX_TEXT),
             X1_TEXT_CELL(X1_TEXT_OV02_MAIL_FILE_ATTACHED_TEXT), X1_TEXT_CELL(X1_TEXT_OV02_MAIL_NO_ATTACHMENTS_TEXT),
             X1_TEXT_CELL(X1_TEXT_OV02_MAIL_FROM_TEXT), X1_TEXT_CELL(X1_TEXT_OV02_MAIL_REPLY_TO_TEXT)}};

struct UmnMailCaptionB x1_mailMenuHelpTexts = {.text = {X1_TEXT_CELL(X1_TEXT_OV02_MAIL_VIEW_MAIL_HELP_TEXT),
                                                        X1_TEXT_CELL(X1_TEXT_OV02_MAIL_VIEW_HISTORY_HELP_TEXT),
                                                        X1_TEXT_CELL(X1_TEXT_OV02_MAIL_DOWNLOAD_ATTACHMENT_HELP_TEXT),
                                                        X1_TEXT_CELL(X1_TEXT_OV02_MAIL_CANCEL_HELP_TEXT)}};

struct UmnMailCaptionC x1_mailReplyCaptionTexts = {
    {X1_TEXT_CELL(X1_TEXT_OV02_MAIL_SELECT_REPLY_PROMPT_TEXT), X1_TEXT_CELL(X1_TEXT_OV02_MAIL_REPLY_CONFIRM_TEXT),
     X1_TEXT_CELL(X1_TEXT_OV02_MAIL_REPLY_SENT_TEXT), X1_TEXT_CELL(X1_TEXT_OV02_MAIL_ATTACHMENT_SAVED_TEXT),
     X1_TEXT_CELL(X1_TEXT_OV02_MAIL_INVESTMENT_AMOUNT_TEXT), X1_TEXT_CELL(X1_TEXT_OV02_MAIL_AMOUNT_NEEDED_TEXT),
     X1_TEXT_CELL(X1_TEXT_OV02_MAIL_MONEY_UNIT_TEXT)}};

const char x1_mailEmptyText[8] = "";

const short x1_mailSpriteIdTable[4] = {6401, 6400, 6402, 6403};

const char x1_mailScrollTypeDebugFormat[24] = "scrol_type : %2d";

const char x1_mailNowPageDebugFormat[16] = "now_page : %2d";

const char x1_mailYesNoDebugFormat[24] = "yn : %2d";

/* The ex-window task rewrites the colour bytes of the next two captions: they are writable. */
unsigned char x1_mailSetCancelCaption[32] = X1_TEXT_ARRAY(X1_TEXT_OV02_MAIL_SET_CANCEL_CAPTION);

unsigned char x1_mailReplyBackCaption[32] = X1_TEXT_ARRAY(X1_TEXT_OV02_MAIL_REPLY_BACK_CAPTION);

unsigned char x1_mailHistoryCaption[16] = X1_TEXT_ARRAY(X1_TEXT_OV02_MAIL_HISTORY_CAPTION);

const char x1_mailTabStateDebugFormat[8] = "%2x";

const char x1_mailListCursorDebugFormat[8] = "%2d/%2d";

const char x1_mailDirectionDebugFormat[8] = "%2d";

/* TEXT: cells of the tables of this file that x1_text_mount fills. */
static const X1TextCell x1_text_cells[] = {
    X1_TEXT_POINTER_CELL(msg00_0_00A10618[0], X1_TEXT_OV02_MAIL_PATH_ROOT_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_00A10618[1], X1_TEXT_OV02_MAIL_PATH_FOLDER_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_00A10618[2], X1_TEXT_OV02_MAIL_PATH_READ_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_00A10618[3], X1_TEXT_OV02_MAIL_PATH_REPLY_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_00A10618[4], X1_TEXT_OV02_MAIL_PATH_HISTORY_TEXT),
    X1_TEXT_ARRAY_CELL(sikaku_1, X1_TEXT_OV02_TSK_UMN_MAIL_PAS_SIKAKU_1),
    X1_TEXT_ARRAY_CELL(text_2, X1_TEXT_OV02_TSK_UMN_MAIL_PAS_TEXT_2),
    X1_TEXT_POINTER_CELL(text_3_00A10650[0], X1_TEXT_OV02_MAIL_CONFIRM_PROMPT),
    X1_TEXT_POINTER_CELL(text_3_00A10650[1], X1_TEXT_OV02_MAIL_YES_NO_CHOICES),
    X1_TEXT_POINTER_CELL(text2_4[0], X1_TEXT_OV02_MAIL_READ_LABEL),
    X1_TEXT_POINTER_CELL(text2_4[1], X1_TEXT_OV02_MAIL_HISTORY_LABEL),
    X1_TEXT_POINTER_CELL(text2_4[2], X1_TEXT_OV02_MAIL_DOWNLOAD_LABEL),
    X1_TEXT_POINTER_CELL(text2_4[3], X1_TEXT_OV02_MAIL_CANCEL_LABEL),
    X1_TEXT_POINTER_CELL(x1_mailInfoCaptionTexts.text[0], X1_TEXT_OV02_MAIL_OLD_PREFIX_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailInfoCaptionTexts.text[1], X1_TEXT_OV02_MAIL_NEW_PREFIX_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailInfoCaptionTexts.text[2], X1_TEXT_OV02_MAIL_FILE_ATTACHED_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailInfoCaptionTexts.text[3], X1_TEXT_OV02_MAIL_NO_ATTACHMENTS_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailInfoCaptionTexts.text[4], X1_TEXT_OV02_MAIL_FROM_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailInfoCaptionTexts.text[5], X1_TEXT_OV02_MAIL_REPLY_TO_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailMenuHelpTexts.text[0], X1_TEXT_OV02_MAIL_VIEW_MAIL_HELP_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailMenuHelpTexts.text[1], X1_TEXT_OV02_MAIL_VIEW_HISTORY_HELP_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailMenuHelpTexts.text[2], X1_TEXT_OV02_MAIL_DOWNLOAD_ATTACHMENT_HELP_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailMenuHelpTexts.text[3], X1_TEXT_OV02_MAIL_CANCEL_HELP_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailReplyCaptionTexts.text[0], X1_TEXT_OV02_MAIL_SELECT_REPLY_PROMPT_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailReplyCaptionTexts.text[1], X1_TEXT_OV02_MAIL_REPLY_CONFIRM_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailReplyCaptionTexts.text[2], X1_TEXT_OV02_MAIL_REPLY_SENT_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailReplyCaptionTexts.text[3], X1_TEXT_OV02_MAIL_ATTACHMENT_SAVED_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailReplyCaptionTexts.text[4], X1_TEXT_OV02_MAIL_INVESTMENT_AMOUNT_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailReplyCaptionTexts.text[5], X1_TEXT_OV02_MAIL_AMOUNT_NEEDED_TEXT),
    X1_TEXT_POINTER_CELL(x1_mailReplyCaptionTexts.text[6], X1_TEXT_OV02_MAIL_MONEY_UNIT_TEXT),
    X1_TEXT_ARRAY_CELL(x1_mailSetCancelCaption, X1_TEXT_OV02_MAIL_SET_CANCEL_CAPTION),
    X1_TEXT_ARRAY_CELL(x1_mailReplyBackCaption, X1_TEXT_OV02_MAIL_REPLY_BACK_CAPTION),
    X1_TEXT_ARRAY_CELL(x1_mailHistoryCaption, X1_TEXT_OV02_MAIL_HISTORY_CAPTION),
};
X1_TEXT_CELLS(x1_text_cells)
