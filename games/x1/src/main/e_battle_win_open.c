#include "common.h"
#include "main/step_loop.h"
#include "shared.h"
#include "main/e_battle_win_open.h"
#include "main/menu_1.h"
#include "e_battle_win_open.h"
#include "main/end_print.h"
#include "x1_text.h"

/* Parameter words at +0, +4, +8, +0xc and +0x10, read by eBattleWinOpen4. */
typedef struct BattleWinOpenParam4 {
    int x;
    int y;
    int style;
    const char *title;
    const char *text;
} BattleWinOpenParam4;

typedef struct BattleWinOpen2Params {
    int x;
    int y;
    int style;
    int width;
    const char *text;
    const char *title;
} BattleWinOpen2Params;

typedef struct BattleWinConditionLabelTable {
    const unsigned short *rows[10];
} BattleWinConditionLabelTable;

typedef struct BattleWinOpenParams {
    int x;
    int y;
    int style;
    int window_dx;
    int window_dy;
    BattleWinCommand *commands;
    const char *title;
} BattleWinOpenParams;

/*
 * The battle's windows between logic frames. The logic frame's code opens, moves and prints the
 * windows (the list, the message window, the analysis windows and the paged message), and the
 * font module keeps what it printed for the frames that start no logic frame. A window that
 * opens, closes or moves its cursor would then repeat its picture of the logic frame. When the
 * battle loop switches this on (x1_eBattleWinBetweenSet) and frames are shorter than a logic
 * frame, the logic frame's prints of these windows are held back (x1_xglFontQueueMute, which the
 * font module provides) and x1_eBattleWinDrawBetween draws every window the last logic frame
 * ran, on every frame, as a draw run: the opening and closing at the part of the logic frame
 * that the picture has reached, the cursor where it stands now. Without the font module's call
 * nothing of this is active and the windows print as before.
 */
extern void x1_xglFontQueueMute(int mute) __attribute__((weak));

enum { BATTLE_WIN_LIST, BATTLE_WIN_MESSAGE, BATTLE_WIN_ANALYSIS, BATTLE_WIN_PAGED, BATTLE_WIN_COUNT };

/* The battle loop draws the windows between logic frames. */
static int sBetweenOn;
/* The logic frame, plus one, in which each window's code last ran. */
static uint64_t sRanFrame[BATTLE_WIN_COUNT];

/* The battle's objects are being drawn: what prints then runs on every drawn frame by itself. */
static int sDrawing;

/* Around the draw of the battle's objects. The name of a unit's status is a window that the draw
 * opens and prints anew on every frame: held back, it would wait for x1_eBattleWinDrawBetween of the
 * next frame, and the first frame of every logic frame would be without it. */
void x1_eBattleWinDrawing(int on) {
    sDrawing = on;
}

void x1_eBattleWinBetweenSet(int on) {
    sBetweenOn = on;
}

/* Frames can be shorter than a logic frame and the windows are drawn between them. */
static int winBetween(void) {
    return sBetweenOn && !sDrawing && zstep_active() && x1_xglFontQueueMute != 0;
}

/* The code of a window runs in this logic frame: its prints are held back for the draw run. */
static int winLogicBegin(int which) {
    if (!winBetween()) {
        return 0;
    }
    sRanFrame[which] = x1_xglStepLogicFrame() + 1;
    x1_xglFontQueueMute(1);
    return 1;
}

static void winLogicEnd(int held) {
    if (held) {
        x1_xglFontQueueMute(0);
    }
}

extern BattleWinConditionLabelTable x1_conditionLabelTable;
extern MenuListEntry *x1_BW_item;

const char **x1_dataItmNameGet(int id);
const char **x1_dataAccNameGet(int id);
const char **x1_dataWepNameGet(int id);
const char **x1_dataBltNameGet(int id);
int x1_BW3BattleOrDataBase = 0;

BattleWindow *x1_BW = 0;

BattleWindow2 *x1_BW2 = 0;

BattleWindow3 *x1_BW3 = 0;

BattleWindow4 *x1_BW4 = 0;

static const char *msg00_1_0036D600[3];

static const char *msg01_2_0036D610[5];

static const char text_0;

static const char *msg00_1_0036D600[3] = {X1_TEXT_CELL(X1_TEXT_MAIN_WEAKNESS_PREFIX_TEXT),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_RARE_ITEM_PREFIX_TEXT),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_ITEM_PREFIX_TEXT)};

static const char *msg01_2_0036D610[5] = {X1_TEXT_CELL(X1_TEXT_MAIN_T_PTS_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_E_PTS_TEXT),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_S_PTS_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_EXP_TEXT),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_MONEY_TEXT)};

static const char text_0 = 0;

MenuListEntry *x1_BW_item = 0;

static unsigned short msg03_3[3];

/*
 * Copies the command list into the list menu and opens the command window and
 * its information window at the given position.
 */
void x1_eBattleWinOpen(BattleWinOpenParams *params) {
    BattleWindow *window = x1_BW;
    MenuListEntry *items = x1_BW_item;
    BattleWindow *information;
    BattleWinCommand *command;
    MenuListEntry *item;
    const char *text;
    const char *next_text;

    window->commands = params->commands;
    command = params->commands;
    item = items;
    text = command->text;
    if (text != 0) {
        do {
            unsigned char flags;

            item->name = text;
            item->amount = command->icon;
            flags = command->flags;
            command++;
            item->flag = flags;
            item++;
            next_text = command->text;
            text = next_text;
        } while (next_text != 0);
        window = x1_BW;
        items = x1_BW_item;
    }
    item[1].name = 0;
    item->name = &text_0;
    {
        unsigned short x = params->x;
        unsigned short y = params->y;
        int style = params->style;

        window->list.x = x;
        window->list.y = y;
        window->list.style = style;
        window->list.width = 468;
        window->list.height = 112;
        window->list.title = params->title;
        window->list.items = items;
        window->list.columns = 2;
    }
    x1_BW->list.rows = 4;
    x1_BW->list.draw_flags = WINDOWSP_DRAW_CURSORS | WINDOWSP_DRAW_MESSAGES | WINDOWSP_DRAW_NUMBERS;
    x1_WindowSPSet(&x1_BW->list);
    x1_BW->list.state = WINDOWSP_STATE_OPEN;
    x1_BW->list.window.alpha = 64;
    x1_WindowDXSet(&x1_BW->window);
    information = x1_BW;
    {
        information->window.x = (unsigned short)params->x + (unsigned short)params->window_dx;
        information->window.y = (unsigned short)params->y + (unsigned short)params->window_dy;
        information->window.style = params->style;
        information->window.width = 312;
        information->window.height = 64;
        information->window.tag_id = x1_text(X1_TEXT_MAIN_INFORMATION_TAG_TEXT);
        information->window.ribbon_initialized = 1;
    }
    x1_BW->window.state = WINDOWDX_STATE_OPEN;
    x1_eMessageSet(&x1_BW->message, 0);
    x1_BW->message.mode = E_MODE_SHOW_START;
    x1_BW->message.x = x1_BW->window.x + 3;
    x1_BW->message.y = x1_BW->window.y + 3;
    x1_BW->message.draw_parameter = x1_BW->window.style + 2;
}

void x1_eBattleWinClose(void *window) {
    x1_BW->list.state = WINDOWSP_STATE_CLOSE;
    x1_BW->window.state = WINDOWDX_STATE_CLOSE;
    x1_BW->message.mode = 0;
}

/*
 * The pressed directions that the list cursors test before they wrap round: the logic frame's
 * pad, or those of the drawn frame for a list that takes its buttons once per drawn frame
 * (eBattleWinFrameSelect sets them while it moves the cursor).
 */
static int sWrapPressed = -1;

static unsigned short WindowSPWrapPressed(void) {
    return sWrapPressed >= 0 ? (unsigned short)sWrapPressed : x1_PadData.half_32;
}

/* The command window's cursor: moves it with input when handle is set, and shows the description
 * of the selected command. Returns the selection, -1 for none. */
static int eBattleWinSelect(unsigned short input, int handle) {
    int selection = -1;
    int mode = x1_BW->mode;
    BattleWinCommand *command;
    WindowSPCursor *list = &x1_BW->list;

    if (mode >= -1 && mode < 2) {
        if (handle) {
            selection = x1_WindowSPSelect(list, input);
        } else if (list->items != 0 && list->item_count != 0 && list->state == 3) {
            /* What WindowSPSelect would return without moving the cursor. */
            selection = list->selected_index;
        }
        if (selection >= 0) {
            command = x1_BW->commands + selection;
            x1_BW->message.text = command->description;
        }
    }
    return selection;
}

static void eBattleWinMainWith(BattleWinTask *task, unsigned short input, unsigned short pressed, int handle);

/*
 * Runs one frame of the command window. While mode is not -1, it reads the
 * pad selection into the task and updates the windows; otherwise it passes
 * mode to the task as the selection.
 */
void x1_eBattleWinMain(BattleWinTask *task) {
    eBattleWinMainWith(task, x1_PadData.half_34, x1_PadData.half_2a, 1);
}

/*
 * The command window for a list that takes its buttons once per drawn frame: on the frame that
 * holds a logic frame's start, the frame's repeated directions (input), pressed directions
 * (wrap_pressed) and pressed buttons move the cursor (unless handle is 0: a choice made before
 * waits for the logic), then the window is printed as the frames before left it.
 */
void x1_eBattleWinMainFrame(BattleWinTask *task, int input, int wrap_pressed, int pressed, int handle) {
    sWrapPressed = wrap_pressed & 0xffff;
    eBattleWinMainWith(task, (unsigned short)input, (unsigned short)pressed, handle);
    sWrapPressed = -1;
}

/* The command window's cursor on a drawn frame that holds no logic frame's start: moved with the
 * frame's buttons, nothing printed. Returns the selection, -1 for none. */
int x1_eBattleWinFrameSelect(int input, int wrap_pressed) {
    int selection;

    if (x1_BW->mode == -1) {
        return -1;
    }
    sWrapPressed = wrap_pressed & 0xffff;
    selection = eBattleWinSelect((unsigned short)input, 1);
    sWrapPressed = -1;
    return selection;
}

static void eBattleWinMainWith(BattleWinTask *task, unsigned short input, unsigned short pressed, int handle) {
    int selection = -1;
    int mode = x1_BW->mode;

    if (mode != -1) {
        int held;

        selection = eBattleWinSelect(input, handle);
        task->selection = selection;
        task->buttons = pressed;
        held = winLogicBegin(BATTLE_WIN_LIST);
        x1_endPrintExtFunc(0, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
        x1_WindowSPMain(&x1_BW->list);
        x1_BW->list.window.ribbon_initialized = 1;
        x1_WindowDXMain(&x1_BW->window);
        x1_eMessageMain(&x1_BW->message);
        winLogicEnd(held);
        return;
    }
    task->selection = mode;
}

/*
 * Opens the message window with the text and title. A negative width
 * positions the text from the widest line of the text.
 */
void x1_eBattleWinOpen2(BattleWinOpen2Params *param) {
    BattleWindow2 *window;
    BattleWindow2 *height_window;
    BattleWindow2 *message_window;
    const char *text;
    int line_width;
    int max_width;
    int lines;

    x1_WindowDXSet(&x1_BW2->window);
    window = x1_BW2;
    window->window.x = param->x;
    window->window.y = param->y;
    window->window.style = param->style;
    window->window.width = param->width;
    if (param->width < 0) {
        line_width = 0;
        max_width = 0;
        text = param->text;
        while (*text != 0) {
            if (*text == '\n') {
                max_width = max_width < line_width ? line_width : max_width;
                text++;
                line_width = 0;
            } else {
                line_width++;
                text++;
            }
        }
        max_width = max_width < line_width ? line_width : max_width;
        window->text_offset = ((unsigned int)(param->width - 6) >> 1) - max_width * 9 / 2;
    } else {
        window->text_offset = 0;
    }
    lines = x1_eMessageNextGyouMaxGet(param->text);
    height_window = x1_BW2;
    height_window->window.ribbon_initialized = 1;
    height_window->window.height = lines * 24 + 6;
    x1_BW2->window.tag_id = param->title;
    x1_eMessageSet(&x1_BW2->message, param->text);
    message_window = x1_BW2;
    message_window->message.mode = E_MODE_SHOW_START;
    message_window->message.y = message_window->window.y + 3;
    message_window->message.draw_parameter = message_window->window.style + 2;
    message_window->message.x = message_window->window.x + message_window->text_offset + 3;
    x1_BW2->window.state = WINDOWDX_STATE_OPEN;
    {
        int held = winLogicBegin(BATTLE_WIN_MESSAGE);

        x1_WindowDXMain(&x1_BW2->window);
        winLogicEnd(held);
    }
    x1_BW2->window.state = WINDOWDX_STATE_READY;
    x1_BW2->active = 1;
}

/*
 * Advances the message window. Returns 0 when inactive or closed, 1 while it
 * animates, and 2 when it is ready.
 */
static int eBattleWinMain2Body(void) {
    x1_endPrintExtFunc(0xffffff, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
    x1_WindowDXMain(&x1_BW2->window);
    switch (x1_BW2->window.state) {
    case WINDOWDX_STATE_CLOSED: x1_BW2->active = 0; return 0;
    case WINDOWDX_STATE_READY: x1_eMessageMain(&x1_BW2->message); return 2;
    case WINDOWDX_STATE_OPEN:
    case WINDOWDX_STATE_OPENING:
    case WINDOWDX_STATE_CLOSE:
    case WINDOWDX_STATE_CLOSING: return 1;
    }
    return 0;
}

int x1_eBattleWinMain2(void) {
    int held;
    int result;

    if (x1_BW2->active == 0) {
        return 0;
    }
    held = winLogicBegin(BATTLE_WIN_MESSAGE);
    result = eBattleWinMain2Body();
    winLogicEnd(held);
    return result;
}

void x1_eBattleWinClose2(void) {
    x1_BW2->window.state = WINDOWDX_STATE_CLOSED;
}

/*
 * Opens the analysis windows for an analysis record: the name and labels,
 * the condition labels, the point numbers and the code rows.
 */
void x1_eBattleWinOpen3(const BattleWinAnalysisParams *param) {
    BattleWinConditionLabelTable condition_labels = x1_conditionLabelTable;
    unsigned char code_ids[2];
    unsigned char code_kinds[2];
    unsigned char rare_category;
    unsigned char item_category;
    int experience_value;
    const char *text;
    int display_index;
    int points_digit_count;
    int entry_index;
    BattleWindow3 **analysis_window_slot;
    const int *database_mode = &x1_BW3BattleOrDataBase;

    x1_WindowDXSet(&x1_BW3->window);
    analysis_window_slot = &x1_BW3;
    {
        BattleWindow3 *window = (*analysis_window_slot);
        unsigned int x = (unsigned short)param->x;
        const char *tag = x1_text(X1_TEXT_MAIN_ANALYSIS_TAG_TEXT);
        unsigned int y = (unsigned short)param->y;
        int depth = param->style;
        unsigned int mode = *database_mode;

        window->window.x = x;
        window->window.y = y;
        window->window.style = depth;
        window->window.width = 326;
        window->window.height = 54;
        window->window.tag_id = tag;
        switch (mode) {
        case 0:
            window->window.ribbon_initialized = 1;
            window = (*analysis_window_slot);
            break;
        default: break;
        }
        x1_eMessageSet(&window->messages[0], param->name);
    }
    {
        BattleWindow3 *message_window = (*analysis_window_slot);

        unsigned short x = message_window->window.x;
        unsigned short y = message_window->window.y;
        int depth = message_window->window.style;

        message_window->messages[0].mode = E_MODE_SHOW_START;
        message_window->messages[0].y = y + 3;
        message_window->messages[0].draw_parameter = depth + 2;
        message_window->messages[0].x = x + 3;
    }
    x1_eMessageSet(&(*analysis_window_slot)->messages[1], msg00_1_0036D600[0]);
    {
        BattleWindow3 *message_window = (*analysis_window_slot);

        unsigned short x = message_window->window.x;
        unsigned short y = message_window->window.y;
        int depth = message_window->window.style;

        x += 23;
        y += 27;
        message_window->messages[1].x = x;
        message_window->messages[1].y = y;
        message_window->messages[1].draw_parameter = depth + 2;
        message_window->messages[1].mode = E_MODE_SHOW_START;
        display_index = 0;
    }
    /* Clears the weakness text, then copies the labels of up to two set weakness bits into it. */
    {
        unsigned char *condition_text = (unsigned char *)msg03_3;
        int clear_index;

        for (clear_index = sizeof(msg03_3) - 1; clear_index >= 0; clear_index--) {
            condition_text[clear_index] = 0;
        }
    }
    {
        int condition_index;

        for (condition_index = 0; condition_index < 10; condition_index++) {
            if ((param->weakness_flags >> condition_index) & 1) {
                msg03_3[display_index] = condition_labels.rows[condition_index][0];
                if (display_index == 1) {
                    break;
                }
                display_index++;
            }
        }
    }
    x1_eMessageSet(&(*analysis_window_slot)->messages[2], (const char *)msg03_3);
    {
        BattleWindow3 *message_window = (*analysis_window_slot);
        unsigned short x = message_window->window.x;
        unsigned short y = message_window->window.y;
        int depth = message_window->window.style;

        message_window->messages[2].mode = E_MODE_SHOW_START;
        message_window->messages[2].y = y + 27;
        message_window->messages[2].draw_parameter = depth + 2;
        message_window->messages[2].x = x + 123;
    }
    x1_eTagFontSet(&(*analysis_window_slot)->tag_font, x1_text(X1_TEXT_MAIN_HP_TEXT));
    (*analysis_window_slot)->tag_font.x = (*analysis_window_slot)->window.x + 191;
    (*analysis_window_slot)->tag_font.y = (*analysis_window_slot)->window.y + 16;
    (*analysis_window_slot)->tag_font.work = (*analysis_window_slot)->window.style + 2;
    x1_eNumberSet(&(*analysis_window_slot)->number, 0);
    {
        BattleWindow3 *number_window = (*analysis_window_slot);
        int depth = number_window->window.style;
        unsigned short x = number_window->window.x;
        unsigned short y = number_window->window.y;

        number_window->number.format = 3;
        number_window->number.work = depth + 2;
        number_window->number.y = y + 16;
        number_window->number.x = x + 250;
    }
    (*analysis_window_slot)->number.x1_digits = 5;
    (*analysis_window_slot)->number.value = ((unsigned int)param->max_hp << 16) + param->current_hp;
    x1_WindowDXSet(&(*analysis_window_slot)->window2);
    {
        BattleWindow3 *window = (*analysis_window_slot);
        unsigned short y = param->y;
        unsigned short x = param->x;
        int depth = param->style;
        unsigned int mode = *database_mode;

        y += 54;
        window->window2.x = x;
        window->window2.y = y;
        window->window2.style = depth;
        window->window2.width = 326;
        window->window2.height = 126;
        if (mode == 0) {
            window->window2.ribbon_initialized = 1;
            window = (*analysis_window_slot);
        }
        entry_index = 0;
        do {
            x1_eTagFontSet(&window->tag_fonts[entry_index], msg01_2_0036D610[entry_index]);
            window = (*analysis_window_slot);
            window->tag_fonts[entry_index].x = window->window2.x + (entry_index / 3) * 120 + 54;
            window->tag_fonts[entry_index].y = window->window2.y + (entry_index % 3) * 24 + 7;
            window->tag_fonts[entry_index].work = window->window2.style + 2;
            entry_index++;
        } while (entry_index < 5);
        entry_index = 0;
    initialize_next_number:
        x1_eNumberSet(&window->numbers[entry_index], 0);
        points_digit_count = 4;
        x1_BW3->numbers[entry_index].x = x1_BW3->window2.x + (entry_index / 3) * 120 + 58;
        x1_BW3->numbers[entry_index].y = x1_BW3->window2.y + (entry_index % 3) * 24 + 7;
        x1_BW3->numbers[entry_index].work = x1_BW3->window2.style + 2;
        x1_BW3->numbers[entry_index].format = 0;
        if (entry_index < 3) {
            x1_BW3->numbers[entry_index].x1_digits = points_digit_count;
        } else {
            x1_BW3->numbers[entry_index].x1_digits = 10;
        }
        entry_index++;
        window = x1_BW3;
        if (entry_index < 5) {
            goto initialize_next_number;
        }
        {
            int tech_value = param->tech_points;

            rare_category = param->rare_item >> 8;
            (*analysis_window_slot)->numbers[0].value = tech_value;
        }
        item_category = param->item >> 8;
        (*analysis_window_slot)->numbers[1].value = param->ether_points;
        (*analysis_window_slot)->numbers[2].value = param->skill_points;
        experience_value = param->experience;
        (*analysis_window_slot)->numbers[4].value = param->money;
        (*analysis_window_slot)->numbers[3].value = experience_value;
        code_ids[0] = param->rare_item & 0xff;
        code_ids[1] = param->item;
        code_kinds[0] = rare_category;
        code_kinds[1] = item_category;
        entry_index = 0;
        do {
            BattleWindow3 *message_window;

            text = msg00_1_0036D600[entry_index + 1];
            x1_eMessageSet(&(*analysis_window_slot)->messages2[entry_index], text);
            message_window = (*analysis_window_slot);
            message_window->messages2[entry_index].x = message_window->window2.x + entry_index * 40 + 3;
            message_window->messages2[entry_index].y = message_window->window2.y + entry_index * 24 + 75;
            message_window->messages2[entry_index].draw_parameter = message_window->window2.style + 2;
            message_window->messages2[entry_index].mode = E_MODE_SHOW_START;
            entry_index++;
        } while (entry_index < 2);
    }
    /* Code rows: catalog text in database mode, otherwise the rare and item texts. */
    entry_index = 0;
    do {
        if (*database_mode == 0) {
            unsigned char *catalog_id = &code_ids[entry_index];

            if (*catalog_id != 0) {
                switch (code_kinds[entry_index]) {
                case 0: text = *X1_OVERLAY_CALL(1, x1_dataItmNameGet)(*catalog_id); break;
                case 1: text = *X1_OVERLAY_CALL(1, x1_dataWepNameGet)(*catalog_id); break;
                case 2: text = *X1_OVERLAY_CALL(1, x1_dataBltNameGet)(*catalog_id); break;
                case 3: text = *X1_OVERLAY_CALL(1, x1_dataAccNameGet)(*catalog_id); break;
                default: text = 0; break;
                }
            } else {
                text = 0;
            }
        } else if (entry_index == 0) {
            text = param->rare_item_text;
        } else {
            text = param->item_text;
        }
        x1_eMessageSet(&(*analysis_window_slot)->messages2[entry_index + 2], text);
        {
            BattleWindow3 *message_window = (*analysis_window_slot);

            message_window->messages2[entry_index + 2].x = message_window->window2.x + 143;
            message_window->messages2[entry_index + 2].y = message_window->window2.y + entry_index * 24 + 75;
            message_window->messages2[entry_index + 2].draw_parameter = message_window->window2.style + 2;
            message_window->messages2[entry_index + 2].mode = E_MODE_SHOW_START;
        }
        entry_index++;
    } while (entry_index < 2);
    (*analysis_window_slot)->window.state = WINDOWDX_STATE_OPEN;
    (*analysis_window_slot)->window2.state = WINDOWDX_STATE_OPEN;
    (*analysis_window_slot)->active = 1;
}

/*
 * Advances the analysis windows. Returns 0 when inactive, 1 while they
 * animate, and 2 when they are ready.
 */
static int eBattleWinMain3Body(void) {
    int i;

    x1_endPrintExtFunc(0xffffff, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
    x1_WindowDXMain(&x1_BW3->window);
    x1_WindowDXMain(&x1_BW3->window2);
    switch (x1_BW3->window.state) {
    case WINDOWDX_STATE_READY:
        for (i = 0; i < 3; i++) {
            x1_eMessageMain(&x1_BW3->messages[i]);
        }
        x1_eTagFontMain(&x1_BW3->tag_font);
        x1_eNumberMain(&x1_BW3->number);
        for (i = 0; i < 4; i++) {
            x1_eMessageMain(&x1_BW3->messages2[i]);
        }
        for (i = 0; i < 5; i++) {
            x1_eTagFontMain(&x1_BW3->tag_fonts[i]);
        }
        for (i = 0; i < 5; i++) {
            x1_eNumberMain(&x1_BW3->numbers[i]);
        }
        return 2;
    case WINDOWDX_STATE_OPEN:
    case WINDOWDX_STATE_OPENING:
    case WINDOWDX_STATE_CLOSE:
    case WINDOWDX_STATE_CLOSING: return 1;
    }
    return 0;
}

int x1_eBattleWinMain3(void) {
    int held;
    int result;

    if (x1_BW3->active == 0) {
        return 0;
    }
    held = winLogicBegin(BATTLE_WIN_ANALYSIS);
    result = eBattleWinMain3Body();
    winLogicEnd(held);
    return result;
}

void x1_eBattleWinClose3(void) {
    x1_BW3->window.state = WINDOWDX_STATE_CLOSE;
    x1_BW3->window2.state = WINDOWDX_STATE_CLOSE;
}

/* Opens the single message window with the title and text at the given position. */
void x1_eBattleWinOpen4(BattleWinOpenParam4 *param) {
    x1_WindowDXSet(&x1_BW4->window);
    x1_BW4->window.x = param->x;
    x1_BW4->window.y = param->y;
    x1_BW4->window.style = param->style;
    x1_BW4->window.width = 468;
    x1_BW4->window.height = 112;
    x1_BW4->window.tag_id = param->title;
    x1_BW4->window.ribbon_initialized = 1;
    x1_eMessageSet(&x1_BW4->message, param->text);
    x1_BW4->message.page_available = 1;
    x1_eMessageTextChange(&x1_BW4->message, param->text);
    x1_BW4->message.draw_parameter = x1_BW4->window.style + 2;
    x1_BW4->message.x = x1_BW4->window.x + 3;
    x1_BW4->message.y = x1_BW4->window.y + 3;
    x1_BW4->message.mode = 34;
    x1_BW4->window.state = WINDOWDX_STATE_OPEN;
    x1_BW4->active = 1;
    x1_BW4->page = 0;
}

/*
 * Advances the paged message window. Circle asks for the next page, and page
 * is set to 1 when eMessageNextPage returns 0 (no page left). Returns 0 when inactive, 1 while
 * the window animates, and 2 when it is ready.
 */
static int eBattleWinMain4Body(void) {
    x1_endPrintExtFunc(0xffffff, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
    x1_WindowDXMain(&x1_BW4->window);
    switch (x1_BW4->window.state) {
    case WINDOWDX_STATE_READY:
        if (x1_PadData.half_2a & PAD_CIRCLE) {
            if (x1_eMessageNextPage(&x1_BW4->message, 0) == 0) {
                x1_BW4->page = 1;
                x1_eMessageMain(&x1_BW4->message);
                return 2;
            }
        }
        x1_eMessageMain(&x1_BW4->message);
        return 2;
    case WINDOWDX_STATE_OPEN:
    case WINDOWDX_STATE_OPENING:
    case WINDOWDX_STATE_CLOSE:
    case WINDOWDX_STATE_CLOSING: return 1;
    }
    return 0;
}

int x1_eBattleWinMain4(void) {
    int held;
    int result;

    if (x1_BW4->active == 0) {
        return 0;
    }
    held = winLogicBegin(BATTLE_WIN_PAGED);
    result = eBattleWinMain4Body();
    winLogicEnd(held);
    return result;
}

void x1_eBattleWinClose4(void) {
    x1_BW4->window.state = WINDOWDX_STATE_CLOSE;
}

int x1_eBattleWinPageCheck4(void) {
    return x1_BW4->page;
}

/*
 * Draws the battle's windows that the last logic frame ran, as a draw run: nothing of their
 * state changes. reached is the part of the logic frame that the picture shows. Called once per
 * drawn frame, after the frame's cursor moves (x1_eBattleWinFrameSelect) and after the logic
 * frame's font prints were noted (x1_xglFontTickEnd), so that these draws are not kept for the
 * frames after.
 */
void x1_eBattleWinDrawBetween(float reached) {
    const uint64_t frame = x1_xglStepLogicFrame() + 1;
    const int run = x1_StepDrawRun;
    const float shown = x1_StepDrawReached;

    if (!winBetween()) {
        return;
    }
    x1_StepDrawRun = 1;
    x1_StepDrawReached = reached;
    if (sRanFrame[BATTLE_WIN_LIST] == frame && x1_BW->mode != -1) {
        x1_endPrintExtFunc(0, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
        x1_WindowSPMain(&x1_BW->list);
        x1_WindowDXMain(&x1_BW->window);
        x1_eMessageMain(&x1_BW->message);
    }
    if (sRanFrame[BATTLE_WIN_MESSAGE] == frame && x1_BW2->active != 0) {
        x1_endPrintExtFunc(0xffffff, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
        x1_WindowDXMain(&x1_BW2->window);
        if (x1_BW2->window.state == WINDOWDX_STATE_READY) {
            x1_eMessageMain(&x1_BW2->message);
        }
    }
    if (sRanFrame[BATTLE_WIN_ANALYSIS] == frame && x1_BW3->active != 0) {
        int i;

        x1_endPrintExtFunc(0xffffff, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
        x1_WindowDXMain(&x1_BW3->window);
        x1_WindowDXMain(&x1_BW3->window2);
        if (x1_BW3->window.state == WINDOWDX_STATE_READY) {
            for (i = 0; i < 3; i++) {
                x1_eMessageMain(&x1_BW3->messages[i]);
            }
            x1_eTagFontMain(&x1_BW3->tag_font);
            x1_eNumberMain(&x1_BW3->number);
            for (i = 0; i < 4; i++) {
                x1_eMessageMain(&x1_BW3->messages2[i]);
            }
            for (i = 0; i < 5; i++) {
                x1_eTagFontMain(&x1_BW3->tag_fonts[i]);
            }
            for (i = 0; i < 5; i++) {
                x1_eNumberMain(&x1_BW3->numbers[i]);
            }
        }
    }
    if (sRanFrame[BATTLE_WIN_PAGED] == frame && x1_BW4->active != 0) {
        x1_endPrintExtFunc(0xffffff, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
        x1_WindowDXMain(&x1_BW4->window);
        if (x1_BW4->window.state == WINDOWDX_STATE_READY) {
            x1_eMessageMain(&x1_BW4->message);
        }
    }
    x1_StepDrawRun = run;
    x1_StepDrawReached = shown;
}

/*
 * Places the battle window structs and their item list in the arena, one
 * after another, and returns the first address after them.
 */
void *x1_eBattleWinInit2(void *arena) {
    void *x1_cursor = arena;
    int *active_flag;
    int *third_flag;
    int *second_flag;
    BattleWindow2 **dialog_slot = &x1_BW2;

    x1_BW = x1_cursor;
    x1_cursor = x1_BW + 1;
    x1_BW->mode = 0;
    x1_BW_item = x1_cursor;
    x1_cursor = x1_BW_item + 256;
    {
        *dialog_slot = x1_cursor;
        active_flag = &(*dialog_slot)->active;
        x1_cursor = *dialog_slot + 1;
        *active_flag = 0;
    }
    {
        BattleWindow3 **analysis_slot = &x1_BW3;

        *analysis_slot = x1_cursor;
        second_flag = &(*analysis_slot)->active;
        x1_cursor = *analysis_slot + 1;
        *second_flag = 0;
    }
    {
        BattleWindow4 **paged_slot = &x1_BW4;

        *paged_slot = x1_cursor;
        third_flag = &(*paged_slot)->active;
        x1_cursor = *paged_slot + 1;
        x1_BW3BattleOrDataBase = 0;
        *third_flag = 0;
    }
    x1_endPrintInit();
    return x1_cursor;
}

void x1_eBattleWinInit(void) {
    x1_eBattleWinInit2(x1_MenuWorkEndGet());
}

/*
 * Applies a state flag to a window. An open request takes effect from the
 * closed, close or closing states, a close request only from ready, and other
 * flags are stored as given.
 */
void x1_WindowDXFlagChange(WindowDX *window, int flag) {
    unsigned char current_state;
    unsigned char next_state;

    switch (flag) {
    case WINDOWDX_STATE_OPEN:
        current_state = window->state;
        next_state = current_state + 1;
        if (next_state < 2 || (signed char)current_state == WINDOWDX_STATE_CLOSE ||
            (signed char)current_state == WINDOWDX_STATE_CLOSING) {
            window->state = WINDOWDX_STATE_OPEN;
        }
        return;

    case WINDOWDX_STATE_READY: window->state = flag; return;

    case WINDOWDX_STATE_CLOSE:
        if (window->state == WINDOWDX_STATE_READY) {
            window->state = flag;
        }
        return;

    default: window->state = flag; return;
    }
}

/* Resets a window to the closed state with its default alpha, colour and callback. */
void x1_WindowDXSet(WindowDX *window) {
    /*
     * These nine stores are independent of each other, so -O2 schedules them
     * out of source order: it fills the jr delay slot with the third-to-last
     * store below and moves the last store to right after the two immediate
     * loads. color_r is written last here so it lands in that early slot, as
     * the original's own first store to window does.
     */
    window->alpha = 0x60;
    window->tag_id = 0;
    window->close_callback = 0;
    window->close_callback_arg = 0;
    window->state = WINDOWDX_STATE_CLOSED;
    window->ribbon_initialized = 0;
    window->color_g = 0x80;
    window->color_b = 0x80;
    window->color_r = 0x80;
}

/* The ready window: its frame, ribbons, title and the content its callback draws. */
static void windowDXDrawReady(WindowDX *window) {
    window->rect.x = window->x;
    window->rect.y = window->y;
    window->rect.style = window->style;
    window->rect.width = window->width;
    window->rect.height = window->height;
    x1_endPrintExtFunc(window->style, END_PRINT_CMD_WINDOW, &window->rect);
    if (window->tag_id != 0) {
        window->ribbon_top.x = window->x;
        window->ribbon_top.y = window->y - 13;
        window->ribbon_top.work = window->style;
        window->ribbon_top.width = window->width - 2;
        window->ribbon_top.height = 14;
        x1_eRibbonMain(&window->ribbon_top);
        window->title_font.x = window->x + 8;
        window->title_font.y = window->y - 14;
        window->title_font.work = window->style + 2;
        window->title_font.color[3] = 0x80;
        window->title_font.color[1] = 0x80;
        window->title_font.color[2] = 0x80;
        window->title_font.color[0] = 0x80;
        x1_eTagFontMain(&window->title_font);
    }
    if (window->ribbon_initialized == 0) {
        window->ribbon_bottom.x = window->rect.x + 3;
        window->ribbon_bottom.y = window->rect.y + 3;
        window->ribbon_bottom.work = window->rect.style;
        window->ribbon_bottom.width = window->rect.width - 6;
        window->ribbon_bottom.height = window->rect.height - 6;
        x1_eRibbonMain(&window->ribbon_bottom);
    }
    if (window->close_callback != 0) {
        ((WindowDXCallback)window->close_callback)(window, window->close_callback_arg);
    }
}

/*
 * Runs one frame of a window. Open and close animate through the frame state;
 * the ready state draws the frame, its ribbons and its title. In a draw run (main/step_loop.h)
 * the window draws what it shows and changes no state: its callback is called in the draw run
 * too and must draw only.
 */
void x1_WindowDXMain(WindowDX *window) {
    char state;

    if (x1_StepDrawRun) {
        switch (window->state & 0xf) {
        case WINDOWDX_STATE_OPENING:
        case WINDOWDX_STATE_CLOSING: x1_OpenCloseMain(&window->frame); break;
        case WINDOWDX_STATE_READY: windowDXDrawReady(window); break;
        default: break;
        }
        return;
    }

    switch (window->state & 0xf) {
    case WINDOWDX_STATE_CLOSED: break;
    case WINDOWDX_STATE_OPEN:
    case 17:
        state = window->state;
        window->state = WINDOWDX_STATE_CLOSED;
        if (window->close_callback != 0) {
            ((WindowDXCallback)window->close_callback)(window, window->close_callback_arg);
        }
        window->frame.x = window->x;
        window->frame.y = window->y;
        window->frame.style = window->style;
        window->frame.width = window->width;
        window->frame.height = window->height;
        window->sprite.kind = 1545;
        window->state = state;
        window->frame.progress = 0;
        window->frame.mode = 0;
        x1_endSpriteSet(&window->sprite, 255);
        x1_eTagFontSet(&window->title_font, window->tag_id);
        x1_eRibbonSet(&window->ribbon_top, 1);
        x1_eRibbonSet(&window->ribbon_bottom, 1);
        /* Bottom ribbon: six points, each with its colour and alpha. */
        window->ribbon_bottom.points[3].red = 32;
        window->ribbon_bottom.points[2].red = 32;
        window->ribbon_bottom.points[1].red = 32;
        window->ribbon_bottom.points[0].red = 32;
        window->ribbon_bottom.points[5].red = 32;
        window->ribbon_bottom.points[4].red = 32;
        window->ribbon_bottom.points[3].green = 15;
        window->ribbon_bottom.points[2].green = 15;
        window->ribbon_bottom.points[1].green = 15;
        window->ribbon_bottom.points[0].green = 15;
        window->ribbon_bottom.points[5].green = 52;
        window->ribbon_bottom.points[4].green = 52;
        window->ribbon_bottom.points[3].blue = 10;
        window->ribbon_bottom.points[2].blue = 10;
        window->ribbon_bottom.points[1].blue = 10;
        window->ribbon_bottom.points[0].blue = 10;
        window->ribbon_bottom.points[5].blue = 64;
        window->ribbon_bottom.points[4].blue = 64;
        window->ribbon_bottom.points[2].alpha = 48;
        window->ribbon_bottom.points[3].alpha = 0;
        window->ribbon_bottom.points[1].alpha = 0;
        window->ribbon_bottom.points[0].alpha = 48;
        window->ribbon_bottom.points[5].alpha = 96;
        window->ribbon_bottom.points[4].alpha = 96;
        if (window->close_callback != 0) {
            ((WindowDXCallback)window->close_callback)(window, window->close_callback_arg);
        }
        window->state = WINDOWDX_STATE_OPENING;
    case WINDOWDX_STATE_OPENING:
        x1_OpenCloseMain(&window->frame);
        if (window->frame.progress >= 0) {
            break;
        }
        window->state = WINDOWDX_STATE_READY;
    case WINDOWDX_STATE_READY:
        windowDXDrawReady(window);
        break;
    case WINDOWDX_STATE_CLOSE:
        window->frame.mode = 16;
        window->frame.x = window->x;
        window->frame.y = window->y;
        window->frame.style = window->style;
        window->frame.width = window->width;
        window->frame.height = window->height;
        window->frame.progress = 0;
        if (window->close_callback != 0) {
            ((WindowDXCallback)window->close_callback)(window, window->close_callback_arg);
        }
        window->state = WINDOWDX_STATE_CLOSING;
    case WINDOWDX_STATE_CLOSING:
        x1_OpenCloseMain(&window->frame);
        if (window->frame.progress < 0) {
            window->state = WINDOWDX_STATE_FINISHED;
        }
        break;
    }
}

/*
 * Fills the visible list rows from the item table, colours them by item flag
 * and sets the scroll cursors. With no items it shows only the first row.
 */
void x1_subMWModeExSet(WindowSPCursor *list) {
    int i;
    int j;
    int first = list->current_row * list->visible_cols;
    MenuListEntry *item = list->items + first;
    int shown;
    unsigned char hidden_mode;

    if (list->item_count != 0) {
        shown = list->visible_rows * list->visible_cols;
        if (shown > WINDOWSP_ITEM_SLOTS) {
            shown = WINDOWSP_ITEM_SLOTS;
        }
        if (list->item_count - first < shown) {
            shown = list->item_count - first;
        }
        for (i = 0; i < shown; i++) {
            list->messages[i].text = item->name;
            list->messages[i].mode = E_MODE_SHOW_START;
            list->numbers[i].format = 0;
            list->numbers[i].x1_digits = list->mode;
            list->numbers[i].value = item->amount;
            list->numbers[i].mode = 3;
            if (item->flag == 0) {
                list->messages[i].color_b = 0x80;
                list->messages[i].color_g = 0x80;
                list->messages[i].color_r = 0x80;
                list->numbers[i].color_b = 0x80;
                list->numbers[i].color_g = 0x80;
                list->numbers[i].color_r = 0x80;
            } else {
                list->messages[i].color_b = 0x30;
                list->messages[i].color_g = 0x30;
                list->messages[i].color_r = 0x30;
                list->numbers[i].color_b = 0x40;
                list->numbers[i].color_g = 0x40;
                list->numbers[i].color_r = 0x40;
            }
            item++;
        }
        for (; i < WINDOWSP_ITEM_SLOTS; i++) {
            list->messages[i].mode = E_MODE_HIDE_START;
            list->numbers[i].mode = 0;
        }
        list->numbers[WINDOWSP_NUMBER_INDEX].x1_digits = 3;
        list->numbers[WINDOWSP_NUMBER_INDEX].value = list->selected_index + 1;
        list->numbers[WINDOWSP_NUMBER_COUNT].x1_digits = 3;
        list->numbers[WINDOWSP_NUMBER_COUNT].value = list->item_count;
        list->cursors[0].active = 1;
        x1_eCursolModeChange(&list->cursors[0], E_MODE_RUN_START);
        if (list->max_scroll != 0) {
            if (list->current_row != 0) {
                x1_eCursolModeChange(&list->cursors[1], E_MODE_RUN_START);
            } else {
                list->cursors[1].state = E_MODE_HIDE_START;
            }
            if (list->current_row == list->max_scroll) {
                list->cursors[2].state = E_MODE_HIDE_START;
            } else if (list->current_row < list->max_scroll) {
                x1_eCursolModeChange(&list->cursors[2], E_MODE_RUN_START);
            } else {
                list->cursors[2].state = E_MODE_HIDE_START;
            }
        } else {
            list->cursors[1].state = E_MODE_HIDE_START;
            list->cursors[2].state = E_MODE_HIDE_START;
        }
    } else {
        hidden_mode = E_MODE_HIDE_START;
        for (j = 2; j >= 0; j--) {
            list->cursors[j].state = hidden_mode;
        }
        list->messages[0].text = item->name;
        list->messages[0].mode = E_MODE_SHOW_START;
        for (j = 1; j < WINDOWSP_ITEM_SLOTS; j++) {
            list->messages[j].mode = E_MODE_HIDE_START;
            list->numbers[j].mode = 0;
        }
    }
}

/*
 * Positions the list window, its counters, cursors and rows from the list
 * geometry. With no items, the first message is centred in the window.
 */
void x1_subMWPosSet(WindowSPCursor *list) {
    int row;
    int col;
    int i;
    int width;
    int text_width;
    const char *p;

    list->rect.x = list->x + 3;
    list->rect.y = list->y + 3;
    list->rect.width = list->width - 6;
    list->rect.height = list->height - 6;
    list->numbers[WINDOWSP_NUMBER_INDEX].x = list->x + list->width - 142;
    list->numbers[WINDOWSP_NUMBER_COUNT].x = list->x + list->width - 78;
    list->window.x = list->x;
    list->window.y = list->y;
    list->window.style = list->style;
    list->window.width = list->width;
    list->window.height = list->height;
    list->rect.style = list->style;
    list->numbers[WINDOWSP_NUMBER_INDEX].y = list->y - 13;
    list->numbers[WINDOWSP_NUMBER_COUNT].y = list->y - 13;
    list->numbers[WINDOWSP_NUMBER_INDEX].work = list->style + 2;
    list->numbers[WINDOWSP_NUMBER_COUNT].work = list->style + 2;
    if (list->item_count != 0) {
        list->cursors[0].x = list->x + list->visible_top * (list->width / 2) + 3;
        list->cursors[1].y = list->y + 4;
        list->cursors[0].y = list->y + list->visible_bottom * 24 + 7;
        list->cursors[0].work = list->style + 2;
        list->cursors[1].x = list->x + list->width - 17;
        list->cursors[2].x = list->x + list->width - 17;
        list->cursors[2].y = list->y + list->height - 19;
        list->cursors[1].work = list->style + 2;
        list->cursors[2].work = list->style + 2;
        i = 0;
        for (row = 0; row < list->visible_rows; row++) {
            for (col = 0; col < list->visible_cols; col++) {
                list->messages[i].x = list->x + (list->width / 2) * col + 19;
                list->messages[i].y = list->y + row * WINDOWSP_ROW_HEIGHT + 3;
                list->messages[i].draw_parameter = list->style + 2;
                i++;
                if (i >= WINDOWSP_ITEM_SLOTS) {
                    break;
                }
            }
        }
        /* Numbers sit in a second column for two-column lists, otherwise at the right edge. */
        if (list->columns == 2) {
            i = 0;
            for (row = 0; row < list->visible_rows; row++) {
                for (col = 0; col < list->visible_cols; col++) {
                    list->numbers[i].x = list->x + col * (list->width / 2) + 195;
                    list->numbers[i].y = list->y + row * WINDOWSP_ROW_HEIGHT + 8;
                    list->numbers[i].work = list->style + 2;
                    i++;
                    if (i >= WINDOWSP_ITEM_SLOTS) {
                        break;
                    }
                }
            }
        } else {
            i = 0;
            for (row = 0; row < list->visible_rows; row++) {
                for (col = 0; col < list->visible_cols; col++) {
                    list->numbers[i].x = list->x + list->width - list->mode * 11 - 19;
                    list->numbers[i].y = list->y + row * WINDOWSP_ROW_HEIGHT + 8;
                    list->numbers[i].work = list->style + 2;
                    i++;
                    if (i >= WINDOWSP_ITEM_SLOTS) {
                        break;
                    }
                }
            }
        }
    } else {
        text_width = 0;
        for (p = list->messages[0].text; *p != 0 && *p != '\n'; p++) {
            text_width += 10;
        }
        for (i = 23; i >= 0; i--) {
            list->numbers[i].work = 0;
        }
        width = list->width;
        list->messages[0].x = list->x + (width - text_width) / 2;
        list->messages[0].y = list->y + (list->height - 24) / 2;
        list->messages[0].draw_parameter = list->style + 2;
        list->messages[0].color_b = 0x80;
        list->messages[0].color_g = 0x80;
        list->messages[0].color_r = 0x80;
    }
}

/* Draws one frame of the list: window, cursors, messages and numbers, inside its scissor rect. */
void x1_subMWDraw(WindowSPCursor *list) {
    int i;
    unsigned char flags = list->draw_flags;

    x1_WindowDXMain(&list->window);
    if (flags & WINDOWSP_DRAW_CURSORS) {
        for (i = 0; i < WINDOWSP_CURSOR_COUNT; i++) {
            x1_eCursolMain(&list->cursors[i]);
        }
    }
    x1_endPrintExtFunc(list->rect.style, END_PRINT_CMD_SCISSOR_SET, &list->rect);
    if (flags & WINDOWSP_DRAW_MESSAGES) {
        for (i = 0; i < WINDOWSP_ITEM_SLOTS; i++) {
            x1_eMessageMain(&list->messages[i]);
        }
    }
    if (list->item_count != 0) {
        if (flags & WINDOWSP_DRAW_NUMBERS) {
            for (i = 0; i < WINDOWSP_ITEM_SLOTS; i++) {
                x1_eNumberMain(&list->numbers[i]);
            }
        }
    }
    x1_endPrintExtFunc(list->rect.style, END_PRINT_CMD_SCISSOR_RESET, 0);
}

/* Moves the selection up or down a one-column list, wrapping at the ends and scrolling the rows. */
void x1_subMWControlType00(WindowSPCursor *list) {
    if (list->item_count < 2) {
        return;
    }
    if (list->buttons & PAD_UP) {
        list->selected_index--;
        if (list->selected_index < 0) {
            if (WindowSPWrapPressed() & PAD_UP) {
                list->selected_index = list->item_count - 1;
                list->visible_bottom = list->visible_rows - 1;
                list->current_row = list->max_scroll;
                x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            } else {
                list->selected_index++;
            }
        } else {
            if (list->visible_bottom == 0) {
                list->current_row--;
            } else {
                list->visible_bottom--;
            }
            x1_xglSoundEffectNormalID(SE_CURSOR, 0);
        }
    }
    if (list->buttons & PAD_DOWN) {
        list->selected_index++;
        if (list->item_count - 1 < list->selected_index) {
            if (WindowSPWrapPressed() & PAD_DOWN) {
                list->selected_index = 0;
                list->visible_bottom = 0;
                list->current_row = 0;
                x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            } else {
                list->selected_index--;
            }
        } else {
            if (list->visible_bottom == list->visible_rows - 1) {
                list->current_row++;
            } else {
                list->visible_bottom++;
            }
            x1_xglSoundEffectNormalID(SE_CURSOR, 0);
        }
    }
}

/* Moves the selection through a multi-column list with the pad directions, wrapping at the ends. */
void x1_subMWControlType01(WindowSPCursor *list) {
    if (list->item_count < 2) {
        return;
    }
    if (list->buttons & PAD_LEFT) {
        list->selected_index--;
        if (list->selected_index < 0) {
            if (WindowSPWrapPressed() & PAD_LEFT) {
                list->selected_index = list->item_count - 1;
                list->current_row = list->max_scroll;
                list->visible_bottom = list->visible_rows - 1;
                x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            } else {
                list->selected_index++;
            }
        } else {
            if (list->visible_bottom == 0) {
                if (list->visible_top == 0) {
                    list->current_row--;
                }
            } else {
                if (list->visible_top == 0) {
                    list->visible_bottom--;
                }
            }
            x1_xglSoundEffectNormalID(SE_CURSOR, 0);
        }
        list->visible_top = list->selected_index % list->visible_cols;
    }
    if (list->buttons & PAD_RIGHT) {
        list->selected_index++;
        if (list->item_count - 1 < list->selected_index) {
            if (WindowSPWrapPressed() & PAD_RIGHT) {
                list->selected_index = 0;
                list->current_row = 0;
                list->visible_bottom = 0;
                x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            } else {
                list->selected_index--;
            }
        } else {
            if (list->visible_bottom == list->visible_rows - 1) {
                if (list->visible_top == list->visible_cols - 1) {
                    list->current_row++;
                }
            } else {
                if (list->visible_top == list->visible_cols - 1) {
                    list->visible_bottom++;
                }
            }
            x1_xglSoundEffectNormalID(SE_CURSOR, 0);
        }
        list->visible_top = list->selected_index % list->visible_cols;
    }
    if (list->item_count == 2) {
        return;
    }
    if (list->buttons & PAD_UP) {
        list->selected_index -= list->visible_cols;
        if (list->selected_index < 0) {
            if (WindowSPWrapPressed() & PAD_UP) {
                if ((list->item_count - 1) % 2 != 0) {
                    list->selected_index = list->item_count + list->selected_index;
                } else {
                    list->selected_index = list->item_count - 1;
                }
                list->visible_bottom = list->visible_rows - 1;
                list->current_row = list->max_scroll;
                x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            } else {
                list->selected_index += list->visible_cols;
            }
        } else {
            if (list->visible_bottom == 0) {
                list->current_row--;
            } else {
                list->visible_bottom--;
            }
            x1_xglSoundEffectNormalID(SE_CURSOR, 0);
        }
        list->visible_top = list->selected_index % list->visible_cols;
    }
    if (list->buttons & PAD_DOWN) {
        list->selected_index += list->visible_cols;
        if (list->item_count - 1 < list->selected_index) {
            if ((list->item_count - 1) % 2 != 0) {
                if (WindowSPWrapPressed() & PAD_DOWN) {
                    list->visible_bottom = 0;
                    list->selected_index -= list->item_count;
                    list->current_row = 0;
                    x1_xglSoundEffectNormalID(SE_CURSOR, 0);
                } else {
                    list->selected_index -= list->visible_cols;
                }
            } else if (list->item_count != list->selected_index) {
                if (WindowSPWrapPressed() & PAD_DOWN) {
                    list->selected_index = 0;
                    list->visible_bottom = 0;
                    list->current_row = 0;
                    x1_xglSoundEffectNormalID(SE_CURSOR, 0);
                } else {
                    list->selected_index -= list->visible_cols;
                }
            } else {
                list->selected_index = list->item_count - 1;
                list->visible_bottom = list->visible_rows - 1;
                list->current_row = list->max_scroll;
                x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            }
        } else {
            if (list->visible_bottom == list->visible_rows - 1) {
                list->current_row++;
            } else {
                list->visible_bottom++;
            }
            x1_xglSoundEffectNormalID(SE_CURSOR, 0);
        }
        list->visible_top = list->selected_index % list->visible_cols;
    }
}

/*
 * Applies the pad buttons to an active list and returns the selected index.
 * Returns -1 when there is no list, no items, or the list is not active.
 */
int x1_WindowSPSelect(WindowSPCursor *x1_cursor, int button_flags) {
    int control_type;

    if (x1_cursor == 0) {
        return -1;
    }
    if (x1_cursor->items == 0) {
        return -1;
    }
    if (x1_cursor->item_count == 0) {
        return -1;
    }
    if (x1_cursor->state != 3) {
        return -1;
    }

    control_type = x1_cursor->columns;
    x1_cursor->buttons = button_flags;
    switch (control_type) {
    case 1: x1_subMWControlType00(x1_cursor); break;
    case 2: x1_subMWControlType01(x1_cursor); break;
    }

    return x1_cursor->selected_index;
}

/* Resets the list selection and computes its visible rows and columns from the item count. */
void x1_WindowSPSet(WindowSPCursor *list) {
    MenuListEntry *item = list->items;
    int count = 0;

    if (item == 0) {
        list->current_row = 0;
        list->buttons = 0;
        list->visible_top = 0;
        list->visible_bottom = 0;
        list->selected_index = 0;
        return;
    }
    list->state = 0;
    list->mode = 2;
    list->selected_index = -1;
    list->buttons = 0;
    while ((item++)->name != 0) {
        count++;
    }
    count--;
    if (count != 0) {
        list->item_count = count;
        list->selected_index = 0;
        list->current_row = 0;
        list->max_scroll = (list->item_count - list->columns * list->rows + list->columns - 1) / list->columns;
        if (list->max_scroll < 0) {
            list->max_scroll = 0;
        }
        list->visible_top = 0;
        list->visible_bottom = 0;
        if (list->item_count < list->columns) {
            list->visible_cols = list->item_count;
        } else {
            list->visible_cols = list->columns;
        }
        if ((list->item_count + list->columns - 1) / list->columns < list->rows) {
            list->visible_rows = (list->item_count + list->columns - 1) / list->columns;
        } else {
            list->visible_rows = list->rows;
        }
    } else {
        list->visible_rows = 0;
        list->visible_bottom = 0;
        list->visible_cols = 0;
        list->visible_top = 0;
        list->max_scroll = 0;
        list->current_row = 0;
        list->item_count = 0;
    }
}

/* Recomputes the item count, scroll range and visible rows and columns after the item table changes. */
void x1_WindowSPItemChange(WindowSPCursor *list) {
    MenuListEntry *item;
    int count = 0;

    if (list->items == 0) {
        return;
    }
    list->mode = 2;
    item = list->items;
    while ((item++)->name != 0) {
        count++;
    }
    count--;
    if (count != 0) {
        list->item_count = count;
        if (list->selected_index >= list->item_count) {
            list->selected_index = list->item_count - 1;
        }
        list->max_scroll = (list->item_count - list->columns * list->rows + list->columns - 1) / list->columns;
        if (list->max_scroll < 0) {
            list->max_scroll = 0;
        }
        if (list->current_row > list->max_scroll) {
            list->current_row = list->max_scroll;
        }
        if (list->item_count < list->columns) {
            list->visible_cols = list->item_count;
        } else {
            list->visible_cols = list->columns;
        }
        if ((list->item_count + list->columns - 1) / list->columns < list->rows) {
            list->visible_rows = (list->item_count + list->columns - 1) / list->columns;
        } else {
            list->visible_rows = list->rows;
        }
        if (list->visible_top >= list->visible_cols) {
            list->visible_top = list->visible_cols - 1;
        } else if (list->selected_index == list->item_count - 1) {
            if (list->selected_index % 2 == 0) {
                list->visible_top = 0;
            }
        }
        if (list->visible_bottom >= list->visible_rows) {
            list->visible_bottom = list->visible_rows - 1;
        }
    } else {
        list->visible_rows = 0;
        list->visible_bottom = 0;
        list->visible_cols = 0;
        list->visible_top = 0;
        list->max_scroll = 0;
        list->current_row = 0;
        list->item_count = 0;
        list->selected_index = 0;
    }
}

/* Moves the selection of a one-column list to index, scrolling the visible rows as needed. */
void x1_WindowSPSelectJump(WindowSPCursor *list, int index) {
    if (list->items == 0) {
        return;
    }
    if (list->selected_index == index) {
        return;
    }
    if (list->columns != 1) {
        return;
    }
    if (index == 0) {
        list->current_row = 0;
        list->visible_bottom = 0;
        list->selected_index = 0;
        return;
    }
    if (list->selected_index - index < list->rows && index - list->current_row >= list->rows) {
        list->selected_index = index;
        list->current_row = index - list->rows + 1;
        list->visible_bottom = list->visible_rows - 1;
        return;
    }
    if (list->selected_index - index >= list->rows || index < list->current_row) {
        list->visible_bottom = 0;
        list->current_row = index;
        list->selected_index = index;
        return;
    }
    list->selected_index = index;
    list->visible_bottom = index - list->current_row;
}

/*
 * Runs one frame of the list window: opens it, waits until the window is ready,
 * then updates and draws the rows while active, and closes it.
 */
void x1_WindowSPMain(WindowSPCursor *list) {
    int sub;
    int i;

    if (list->items == 0) {
        return;
    }
    /* A draw run (main/step_loop.h) draws the list as the last pass left it: its window while
     * it opens or closes, its rows, numbers and cursors while it is active. Nothing is set up,
     * opened, closed or scrolled. */
    if (x1_StepDrawRun) {
        switch (list->state & 0xf) {
        case WINDOWSP_STATE_OPEN_WAIT:
        case WINDOWSP_STATE_CLOSING: x1_WindowDXMain(&list->window); break;
        case WINDOWSP_STATE_ACTIVE:
            x1_subMWPosSet(list);
            x1_subMWDraw(list);
            break;
        default: break;
        }
        return;
    }
    switch (list->state & 0xf) {
    case WINDOWSP_STATE_OPEN:
        /* The high nibble of state selects a fresh open or one without animation. */
        sub = list->state >> 4;
        switch (sub) {
        case WINDOWSP_OPEN_FRESH:
            x1_WindowDXSet(&list->window);
            list->window.x = list->x;
            list->window.y = list->y;
            list->window.style = list->style;
            list->window.width = list->width;
            list->window.height = list->height;
            list->window.state = WINDOWDX_STATE_OPEN;
            list->window.tag_id = list->title;
            for (i = 0; i < WINDOWSP_CURSOR_COUNT; i++) {
                x1_eCursolSet(&list->cursors[i], i);
            }
            for (i = 0; i < WINDOWSP_ITEM_SLOTS; i++) {
                x1_eMessageSet(&list->messages[i], 0);
            }
            for (i = 0; i < WINDOWSP_NUMBER_SLOTS; i++) {
                x1_eNumberSet(&list->numbers[i], 0);
            }
            x1_subMWModeExSet(list);
            break;
        case WINDOWSP_OPEN_NO_ANIMATION:
            x1_WindowDXSet(&list->window);
            list->window.x = list->x;
            list->window.y = list->y;
            list->window.style = list->style;
            list->window.width = list->width;
            list->window.height = list->height;
            list->window.tag_id = list->title;
            list->window.state = sub;
            x1_WindowDXMain(&list->window);
            list->window.state = WINDOWDX_STATE_READY;
            for (i = 0; i < WINDOWSP_CURSOR_COUNT; i++) {
                x1_eCursolSet(&list->cursors[i], i);
            }
            for (i = 0; i < WINDOWSP_ITEM_SLOTS; i++) {
                x1_eMessageSet(&list->messages[i], 0);
            }
            for (i = 0; i < WINDOWSP_NUMBER_SLOTS; i++) {
                x1_eNumberSet(&list->numbers[i], 0);
            }
            x1_subMWModeExSet(list);
            break;
        }
        list->state = WINDOWSP_STATE_OPEN_WAIT;
    case WINDOWSP_STATE_OPEN_WAIT:
        x1_WindowDXMain(&list->window);
        if (list->window.state != WINDOWDX_STATE_READY) {
            break;
        }
        list->state = WINDOWSP_STATE_ACTIVE;
        list->cursors[0].state = E_MODE_SHOW_START;
        for (i = 0; i < WINDOWSP_ITEM_SLOTS; i++) {
            list->messages[i].mode = E_MODE_SHOW_START;
            list->numbers[i].mode = 3;
        }
        list->anim = 0;
    case WINDOWSP_STATE_ACTIVE:
        x1_subMWModeExSet(list);
        x1_subMWPosSet(list);
        x1_subMWDraw(list);
        break;
    case WINDOWSP_STATE_CLOSE:
        list->window.x = list->x;
        list->window.y = list->y;
        list->window.style = list->style;
        list->window.width = list->width;
        list->window.height = list->height;
        list->window.state = WINDOWDX_STATE_CLOSE;
        list->window.tag_id = list->title;
        list->state = WINDOWSP_STATE_CLOSING;
        list->window.close_callback_arg = 0;
        list->window.close_callback = 0;
    case WINDOWSP_STATE_CLOSING:
        x1_WindowDXMain(&list->window);
        if (list->window.state == WINDOWDX_STATE_CLOSED) {
            list->state = WINDOWSP_STATE_CLOSED;
        }
        break;
    }
}

/* Saves the list selection (item count, index, visible top and bottom, row) into keep when the list has items. */
void x1_WindowSPKeepSelect(WindowSPCursor *x1_cursor, WindowSPKeepBuffer keep) {
    if (x1_cursor->item_count != 0) {
        keep[0] = (unsigned char)x1_cursor->item_count;
        keep[1] = (unsigned char)x1_cursor->selected_index;
        keep[2] = x1_cursor->visible_top;
        keep[3] = x1_cursor->visible_bottom;
        keep[4] = x1_cursor->current_row;
    }
}

void x1_WindowSPKeepSelectCheck(WindowSPKeepBuffer keep) {
    if (x1_MenuCursorKeepCheck() == 0) {
        memset(keep, 0, 5);
    }
}

void x1_WindowSPSetSelect(WindowSPCursor *list, unsigned char *keep) {
    if (x1_WindowSPSelect(list, 0) < 0) {
        return;
    }
    if (list->item_count == 0) {
        memset(keep, 0, 5);
        return;
    }
    if (list->item_count - 1 < keep[1]) {
        keep[1] = list->item_count - 1;
        if (list->visible_rows - 1 < keep[3]) {
            keep[3] = list->visible_rows - 1;
        }
        if (list->visible_cols == 2) {
            keep[2] = keep[1] & 1;
        }
        if (keep[4] > list->max_scroll) {
            keep[4]--;
        }
    }
    list->selected_index = keep[1];
    list->visible_top = keep[2];
    list->visible_bottom = keep[3];
    list->current_row = keep[4];
}

BattleWinConditionLabelTable x1_conditionLabelTable = {
    {X1_TEXT_CELL(X1_TEXT_MAIN_CONDITION_B_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_CONDITION_SP_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_CONDITION_L_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_CONDITION_F_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_CONDITION_I_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_CONDITION_PR_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_CONDITION_SL_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_CONDITION_HT_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_CONDITION_AR_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_CONDITION_CU_TEXT)}};

/* TEXT: cells of the tables of this file that x1_text_mount fills. */
static const X1TextCell x1_text_cells[] = {
    X1_TEXT_POINTER_CELL(msg00_1_0036D600[0], X1_TEXT_MAIN_WEAKNESS_PREFIX_TEXT),
    X1_TEXT_POINTER_CELL(msg00_1_0036D600[1], X1_TEXT_MAIN_RARE_ITEM_PREFIX_TEXT),
    X1_TEXT_POINTER_CELL(msg00_1_0036D600[2], X1_TEXT_MAIN_ITEM_PREFIX_TEXT),
    X1_TEXT_POINTER_CELL(msg01_2_0036D610[0], X1_TEXT_MAIN_T_PTS_TEXT),
    X1_TEXT_POINTER_CELL(msg01_2_0036D610[1], X1_TEXT_MAIN_E_PTS_TEXT),
    X1_TEXT_POINTER_CELL(msg01_2_0036D610[2], X1_TEXT_MAIN_S_PTS_TEXT),
    X1_TEXT_POINTER_CELL(msg01_2_0036D610[3], X1_TEXT_MAIN_EXP_TEXT),
    X1_TEXT_POINTER_CELL(msg01_2_0036D610[4], X1_TEXT_MAIN_MONEY_TEXT),
    X1_TEXT_POINTER_CELL(x1_conditionLabelTable.rows[0], X1_TEXT_MAIN_CONDITION_B_TEXT),
    X1_TEXT_POINTER_CELL(x1_conditionLabelTable.rows[1], X1_TEXT_MAIN_CONDITION_SP_TEXT),
    X1_TEXT_POINTER_CELL(x1_conditionLabelTable.rows[2], X1_TEXT_MAIN_CONDITION_L_TEXT),
    X1_TEXT_POINTER_CELL(x1_conditionLabelTable.rows[3], X1_TEXT_MAIN_CONDITION_F_TEXT),
    X1_TEXT_POINTER_CELL(x1_conditionLabelTable.rows[4], X1_TEXT_MAIN_CONDITION_I_TEXT),
    X1_TEXT_POINTER_CELL(x1_conditionLabelTable.rows[5], X1_TEXT_MAIN_CONDITION_PR_TEXT),
    X1_TEXT_POINTER_CELL(x1_conditionLabelTable.rows[6], X1_TEXT_MAIN_CONDITION_SL_TEXT),
    X1_TEXT_POINTER_CELL(x1_conditionLabelTable.rows[7], X1_TEXT_MAIN_CONDITION_HT_TEXT),
    X1_TEXT_POINTER_CELL(x1_conditionLabelTable.rows[8], X1_TEXT_MAIN_CONDITION_AR_TEXT),
    X1_TEXT_POINTER_CELL(x1_conditionLabelTable.rows[9], X1_TEXT_MAIN_CONDITION_CU_TEXT),
};
X1_TEXT_CELLS(x1_text_cells)
