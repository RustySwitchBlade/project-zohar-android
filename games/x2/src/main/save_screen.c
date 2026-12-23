#include "common.h"
#include "main/xgl_render.h"
#include "main/font_obj.h"
#include "main/cursor_buffer.h"
#include "main/menu_scene.h"
#include "main/txd_table_entry.h"
#include "main/save_screen.h"
#include "main/pt_member.h"
#include "main/game_snap_shot.h"
#include "main/game_data.h"
#include "main/menu_draw.h"
#include "main/xgl_font.h"
#include "main/se_bank_load.h"
#include "main/xgl_thread.h"
#include "main/step_loop.h"
#include "main/xgl_cd.h"
#include "main/xenoActor.h"
#include "main/bg_layer.h"
#include "main/sound_driver.h"
#include "main/nml_model_set.h"
#include "main/xgl_pad.h"
#include "main/xgl_jpeg.h"
#include "main/fade_ctrl.h"
#include "main/xgl_cd_arena.h"
#include "main/save_party_init.h"
#include "x2_release.h"
#include "main/res_get_path.h"
#include "x2_autosave.h"
#include "x2_text.h"
#include "x2_draw.h"
#include "x2_frame.h"
#include "x2_picture.h"
#include "x2_save_picture.h"
#include "main/render_sprite.h"
#include "main/ytachi_test.h"
#include "zohar/zsv.h"

/* Text strings of the save and config screens, in address order (read by the draw helpers below). */
const char x2_saveProgressStyleText[56] = "$init;$bg0;$zoom13;$han1;$prop1;$xx0,21;$colc0c0c0;";
const char x2_saveOptionZoomText[16] = "$zoom12,13;";
const char x2_saveSlotDetailColorText[16] = "$colc0c0c0;";

/* xglMcRequest commands (its second argument), numbered as in src/main/xgl_mc_request.c. */
enum {
    MC_REQ_FREE_SPACE = 1,
    MC_REQ_LIST = 3,
    MC_REQ_LOAD = 4,
    MC_REQ_SAVE = 5,
    MC_REQ_CREATE = 6,
    MC_REQ_FORMAT = 7,
    MC_REQ_CHECK_OLD = 8,
};

/* seVoiceStartDefault ids of the save and config menus: cursor step, accept, deny and cancel. */
enum {
    SAVE_SE_CURSOR = 0x01000001,
    SAVE_SE_ACCEPT = 0x01000002,
    SAVE_SE_DENY = 0x01000003,
    SAVE_SE_CANCEL = 0x01000008,
};

/* Values of the config menu step configState (configScreenUpdate; configScreenDraw draws by it). */
enum {
    CONFIG_STATE_BROWSE = 0,
    CONFIG_STATE_CHECK_CARDS = 1,
    CONFIG_STATE_CARD_NOTICE = 2,
    CONFIG_STATE_CARD_A_WAIT = 3,
    CONFIG_STATE_CARD_B_WAIT = 4,
    CONFIG_STATE_CARD_B_START = 5,
    CONFIG_STATE_NOTICE_DONE = 8,
    CONFIG_STATE_RESOLVE = 10,
    CONFIG_STATE_CARD_ERROR = 13,
    CONFIG_STATE_OPEN_LIST = 20,
    CONFIG_STATE_LIST = 21,
    CONFIG_STATE_ITEM = 22,
    CONFIG_STATE_CLOSE_LIST = 25,
};

/* Bits of the notice byte configNoticePending (set by configOldDataCallback, moved to configNoticeShown by
 * configScreenUpdate). EP1 and EP1RE: an Episode I save (callback code 0) or an Episode I Reloaded save (code 1) was
 * found; EP_SAVES is both. */
enum {
    CONFIG_NOTICE_EP1 = 0x01,
    CONFIG_NOTICE_EP1RE = 0x02,
    CONFIG_NOTICE_EP_SAVES = 0x03,
    CONFIG_NOTICE_FLAG = 0x04,
    CONFIG_NOTICE_KIND_1 = 0x08,
    CONFIG_NOTICE_KIND_2 = 0x10,
    CONFIG_NOTICE_KINDS = 0x18,
};

extern int x2_saveProgressFrame;
extern int x2_saveProgressTotal;

/* The progress bar: depth test always passing, no alpha test, depth not written; a sprite without texture of colour
 * (0, 0, 0, 0x30) mixed normally ((Cs - Cd) * As + Cd) from (0x7AA0, 0x8510) to (0x8560, 0x8580) (the shade behind
 * the bar), then one without blending of colour (0xAA, 0xFF, 0xFF, 0xC0) from (0x7AB0, 0x8520) to (barRight,
 * 0x8570) (the bar); depth 0, coordinates in sixteenths of a pixel with the drawing origin. */
static void save_progress_emit_bar(int barRight) {
    ZrState state;
    X2DrawVertex corners[2];

    x2_draw_state(&state);
    x2_draw_test(&state, 0, 0, 0, 0, 0, 0, 1, 1);
    x2_draw_depth_write(&state, 0);
    x2_draw_blend(&state, 0, 1, 0, 1, 0);
    memset(corners, 0, sizeof(corners));
    corners[0].x = X2_DRAW_X(0x7AA0);
    corners[0].y = X2_DRAW_Y(0x8510);
    corners[1].x = X2_DRAW_X(0x8560);
    corners[1].y = X2_DRAW_Y(0x8580);
    corners[0].rgba = corners[1].rgba = 0x30000000u;
    x2_draw_primitives(&state, X2_DRAW_SPRITES, corners, 2, 0, 0);
    x2_draw_blend(&state, 0, 0, 0, 0, 0);
    corners[0].x = X2_DRAW_X(0x7AB0);
    corners[0].y = X2_DRAW_Y(0x8520);
    corners[1].x = X2_DRAW_X(barRight);
    corners[1].y = X2_DRAW_Y(0x8570);
    corners[0].rgba = corners[1].rgba = 0xC0FFFFAAu;
    x2_draw_primitives(&state, X2_DRAW_SPRITES, corners, 2, 0, 0);
}

void x2_saveProgressDraw(void) {
    int barValue;
    int progressLimit;

    if (x2_saveProgressTotal != 0) {
        x2_menuDrawCell(353, 165, 300, 1);
        x2_menuDrawCell(355, 331, 300, 1);
        x2_menuDrawCellSized(354, 181, 300, 150, 17, 1);
        barValue = x2_saveProgressFrame * 5;
        barValue += barValue * 16;
        barValue <<= 1;
        barValue >>= 9;
        barValue <<= 4;
        barValue += 31408;
        save_progress_emit_bar(barValue);
        x2_xglFontPrint(0, 0, 0xfffff0, x2_saveProgressStyleText);
        x2_xglFontPrint(234, 278, 0xfffff0, x2_text(X2_TEXT_MAIN_SAVE_PROGRESS_SAVING_TEXT));
        if (!x2_StepDrawRun) {
            progressLimit = x2_saveProgressTotal - 64;
            if (x2_saveProgressFrame < x2_saveProgressTotal) {
                x2_saveProgressFrame++;
            }
            if (x2_saveProgressFrame < progressLimit) {
                x2_saveProgressFrame++;
            }
        }
    }
}

#include "shared.h"

/* One record of saveSlotTable: the decoded thumbnail (88 x 77 RGBA pixels, rows rounded up to the decoder's
 * units), the slot state and the details shown in the slot list. */
#define SAVE_SLOT_THUMBNAIL_BYTES 0x7900
typedef struct SaveSlot {
    unsigned char thumbnail[SAVE_SLOT_THUMBNAIL_BYTES];
    int state;
    unsigned char member_id;
    unsigned char level;
    unsigned char row_value[7];
    unsigned char unmodeled_790D[0x7910 - 0x790D];
    int play_time;
    unsigned char flag;
    unsigned char unmodeled_7915[0x7918 - 0x7915];
    void *title_text;
    void *subtitle_text;
} SaveSlot;

/* Values of SaveSlot.state: 0 is an unscanned slot, PENDING (1) a slot saveSlotsActivateAll marked and
 * saveSlotsPendingToEmpty turns EMPTY, LOADED a slot read from the card, EMPTY a free slot a save can
 * create, BAD an unreadable image (states 4 and 5 are drawn alike). */
enum {
    SAVE_SLOT_NONE = 0,
    SAVE_SLOT_PENDING = 1,
    SAVE_SLOT_LOADED = 2,
    SAVE_SLOT_EMPTY = 3,
    SAVE_SLOT_BAD = 4,
};

/* The save slots on the card: the table saveSlotTable holds this many records. */
#define SAVE_SLOT_COUNT 20
/* The bytes allocated for saveSlotTable: the original allocated 0x280 bytes beyond the 20 records. */
#define SAVE_SLOT_TABLE_BYTES (SAVE_SLOT_COUNT * sizeof(SaveSlot) + 0x280)

/* Small statics of the save screen in .sbss, in layout order (the object's .sbss order is this file order). */
/* The eased position tracks of the 20 slot rows (SAVE_SLOT_TRACK). */
static struct FontTrack *saveSlotRows;
static short mcPortResult[4];
static unsigned char *saveScanBuffer;
static unsigned char *cardDataBuffer;
static SaveThumbnail *saveThumbnailBuffer;
static int *saveTextTable;
static SaveSlot *saveSlotTable;
static signed char configNoticeShown;
static unsigned char configNoticePending;
static signed char configState;
static signed char configCursor;
static short configCardNoticeTimer;
static signed char saveTextMaxima[6];
static unsigned char configOldDataKind;
static unsigned char configFadeStep;
static signed short configCardNoticeResults[2];

/*
 * PORT: the autosave row (port/x2_autosave.c). While the list shows it, it is the list's first row,
 * above slot 1, and the rows of the save slots follow it: row r shows slot r - 1. Its record and the
 * track of the list's last row lie outside the screen's allocations, which keep their sizes, so that the
 * screen without the row is the original's. The row is only loaded from.
 */
static int saveAutoShown;               /* 1 while the list shows the autosave row */
static int saveAutoChosen;              /* the load reads the autosave */
static int saveStartRow;                /* the row the cursor starts on when the list opens */
static SaveSlot saveAutoRecord;         /* the autosave row's record */
static struct FontTrack saveAutoTrack;  /* the track of the last row while the autosave row is shown */
static _Alignas(16) unsigned char saveAutoImage[0x5160];
static unsigned char saveAutoLabel[48];
static unsigned char saveAutoAge[32];
static unsigned char saveAutoEmpty[48];
static unsigned char saveAutoLocked[48];

/* The rows of the list, and the first row the band of three can start at for the last rows. */
#define SAVE_ROW_COUNT (SAVE_SLOT_COUNT + saveAutoShown)
#define SAVE_ROW_SCROLL_MAX (SAVE_ROW_COUNT - 3)

static int save_row_is_auto(int row) {
    return saveAutoShown && row == 0;
}

/* The slot a row shows, and the row of a slot. */
static int save_row_slot(int row) {
    return row - saveAutoShown;
}

static int save_slot_row(int slot) {
    return slot + saveAutoShown;
}

static SaveSlot *save_row_record(int row) {
    return save_row_is_auto(row) ? &saveAutoRecord : &saveSlotTable[save_row_slot(row)];
}

static struct FontTrack *save_row_track(int row) {
    return row < SAVE_SLOT_COUNT ? &saveSlotRows[row] : &saveAutoTrack;
}

/* Stores the status word of xglMcMain in mcPortResult: port 0's status halfword (the low one) in mcPortResult[0], port
 * 1's in mcPortResult[1]. */
static void save_mc_status_store(int status) {
    mcPortResult[0] = (short)status;
    mcPortResult[1] = (short)((unsigned int)status >> 16);
}

/* Writes SAVE_SLOT_NONE to the state of records 19 down to 0. */
void x2_saveSlotsDeactivateAll(void) {
    SaveSlot *record;
    int index;

    record = &saveSlotTable[SAVE_SLOT_COUNT - 1];
    for (index = 0; index < 20; index++) {
        record->state = SAVE_SLOT_NONE;
        record--;
    }
}

/* The same walk as saveSlotsDeactivateAll: it writes SAVE_SLOT_PENDING to the state of each record. */
void x2_saveSlotsActivateAll(void) {
    SaveSlot *record;
    int index;

    record = &saveSlotTable[SAVE_SLOT_COUNT - 1];
    for (index = 0; index < 20; index++) {
        record->state = SAVE_SLOT_PENDING;
        record--;
    }
}

void x2_saveSlotsPendingToEmpty(void) {
    SaveSlot *record;
    int index;

    record = saveSlotTable;
    for (index = 0; index < 20; index++) {
        if (record->state == SAVE_SLOT_PENDING) {
            record->state = SAVE_SLOT_EMPTY;
        }
        record++;
    }
}

typedef struct SaveTextEntry {
    unsigned short id;
    unsigned char firstIndex;
    unsigned char secondIndex;
} SaveTextEntry;

extern SaveTextEntry x2_saveTextIndexTable[];

/* PORT: the place texts of a record by the place id of its save, for the save slots and the autosave row alike. */
static void save_record_set_texts(SaveSlot *record, int value) {
    SaveTextEntry *entry;

    if (x2_saveTextIndexTable[0].id != 0) {
        entry = x2_saveTextIndexTable;
        do {
            if (value == entry->id) {
                if (entry->firstIndex != 0) {
                    record->title_text = x2_txdTableEntry(saveTextTable, entry->firstIndex - 1);
                } else {
                    record->title_text = 0;
                }
                if (entry->secondIndex != 0) {
                    record->subtitle_text = x2_txdTableEntry(saveTextTable, entry->secondIndex - 1);
                } else {
                    record->subtitle_text = 0;
                }
                return;
            }
            entry++;
        } while (entry->id != 0);
    }
    record->subtitle_text = 0;
    record->title_text = 0;
}

void x2_saveSlotSetTexts(int slot, int value) {
    save_record_set_texts(&saveSlotTable[slot], value);
}

extern unsigned char *x2_saveLabelSeparator;
static unsigned char saveLabelBuffer[0x40];

/* Label text buffer size: the bytes written to saveLabelBuffer are capped at this count (an EUC-JP lead byte copies its
 * trail byte too). */
#define SAVE_LABEL_MAX_BYTES 64

/* Builds the label text for `labelId` in saveLabelBuffer: its first table text, the separator and its second text,
 * at most SAVE_LABEL_MAX_BYTES bytes. */
unsigned char *x2_saveLabelBuild(int labelId) {
    unsigned char *firstText;
    unsigned char *secondText;
    unsigned char *out;
    int written;
    int i;

    firstText = 0;
    secondText = 0;
    for (i = 0; x2_saveTextIndexTable[i].id != 0; i++) {
        if (labelId == x2_saveTextIndexTable[i].id) {
            if (x2_saveTextIndexTable[i].firstIndex != 0) {
                firstText = x2_txdTableEntry(saveTextTable, x2_saveTextIndexTable[i].firstIndex - 1);
            } else {
                firstText = 0;
            }
            if (x2_saveTextIndexTable[i].secondIndex != 0) {
                secondText = x2_txdTableEntry(saveTextTable, x2_saveTextIndexTable[i].secondIndex - 1);
            } else {
                secondText = 0;
            }
        }
    }

    out = saveLabelBuffer;
    written = 0;
    if (firstText != 0) {
        i = 0;
        while (firstText[i] != 0 && written < SAVE_LABEL_MAX_BYTES) {
            *out = firstText[i];
            if ((signed char)*out < 0) {
                i++;
                out++;
                written++;
                *out = firstText[i];
            }
            i++;
            written++;
            out++;
        }
        if (secondText != 0) {
            i = 0;
            while (x2_saveLabelSeparator[i] != 0 && written < SAVE_LABEL_MAX_BYTES) {
                *out = x2_saveLabelSeparator[i];
                if ((signed char)*out < 0) {
                    i++;
                    out++;
                    written++;
                    *out = x2_saveLabelSeparator[i];
                }
                i++;
                written++;
                out++;
            }
        }
    }
    if (secondText != 0) {
        i = 0;
        while (secondText[i] != 0 && written < SAVE_LABEL_MAX_BYTES) {
            *out = secondText[i];
            if ((signed char)*out < 0) {
                i++;
                out++;
                written++;
                *out = secondText[i];
            }
            i++;
            written++;
            out++;
        }
    }
    *out = 0;
    return saveLabelBuffer;
}

/* Empties the EUC-JP string at text (its first byte becomes the terminator). Callers clear saveHeaderText before
   eucStrcat appends to it. */
void x2_eucStrClear(signed char *text) {
    *text = 0;
}

/* Appends the EUC-JP string src to dst and terminates the result. A lead byte (0x80 and up) takes the next byte
 * with it, so both the scan for the end of dst and the copy step over whole characters. */
void x2_eucStrcat(unsigned char *dst, unsigned char *src) {
    unsigned char ch;
    unsigned char lead;

    if (*dst != 0) {
        while (*dst != 0) {
            if ((signed char)*dst < 0) {
                dst++;
            }
            dst++;
        }
        ch = *src;
    } else {
        ch = *src;
    }
    lead = ch;
    while (lead != 0) {
        if ((signed char)lead < 0) {
            *dst = lead;
            dst++;
            src++;
            ch = *src;
        }
        *dst = ch;
        dst++;
        src++;
        lead = *src;
        ch = lead;
    }
    *dst = 0;
}

/* Counts the bytes of the EUC-JP string text before its terminator. A lead byte (sign bit set) takes its trail
 * byte with it, so each two-byte character counts two. */
int x2_eucStrLength(unsigned char *text) {
    int charCount;
    unsigned char ch;

    charCount = 0;
    ch = *text;
    while (ch != 0) {
        if ((signed char)ch < 0) {
            text++;
            charCount++;
        }
        text++;
        charCount++;
        ch = *text;
    }
    return charCount;
}

/* One item of the save and config menus. saveUiOptionItem is one of these too: the option item draws its text, the
 * toggle (sub.cursor) and its animation step, which saveOptionItemFadeOut sets in flag. */
typedef struct SaveItem {
    unsigned char *text;
    ListCursor sub; /* +0x04: initialised by cursorBufferInit and set by cursorBufferSetOffset; saveItemGetValue reads
                       its cursor */
    signed char flag;
} SaveItem;

void x2_saveItemInit(SaveItem *item, int value, unsigned char *text) {
    item->text = text;
    x2_cursorBufferInit(&item->sub, 2, 2, 0);
    x2_cursorBufferSetOffset(&item->sub, value);
    item->flag = 1;
}

int x2_saveItemGetValue(SaveItem *item) {
    return item->sub.cursor;
}

/* Draws one option item at (origin_x, origin_y): its label, then the image for the toggle (0x208 when the
 * toggle is clear, 0x209 when it is set), and advances the animation step while it is non-zero. */
void x2_saveOptionItemDraw(SaveItem *item, int origin_x, int origin_y) {
    int label_x;
    int value_x;
    int magnitude;
    signed char anim_step;
    unsigned char step;
    unsigned char *first_image;
    unsigned char *second_image;

    label_x = origin_x + 4;
    anim_step = item->flag;
    magnitude = anim_step;
    if (anim_step <= -1) {
        magnitude = -magnitude;
    }
    value_x = origin_x + 0x3C;
    if (anim_step != 0) {
        x2_fontObjSetOpacity(magnitude * 0x10);
        x2_panelDrawNineSlice(x2_menuPanelFrame, origin_x, origin_y, 0xB6, 0x68);
        x2_menuDrawTitledFrame(label_x, origin_y + 5, 0xAE, 0x26, x2_text(X2_TEXT_MAIN_SAVE_SELECT_TITLE_TEXT));
        x2_menuDrawShortOutlineFrame(label_x, origin_y + 0x2D, 0xAE, 0x36);
        x2_textDrawSegment(0, 0, x2_text(X2_TEXT_MAIN_SAVE_SCREEN_STYLE_TEXT), 0);
        x2_textDrawSegment(0, 0, x2_saveOptionZoomText, 0);
        x2_textDrawSegment(origin_x + 0x10, origin_y + 0x13, item->text, 4);
        first_image = x2_menuMainTxdEntry(0x208);
        x2_textDrawSegment(value_x, origin_y + 0x32, first_image, (1 - item->sub.cursor) | 4);
        second_image = x2_menuMainTxdEntry(0x209);
        x2_textDrawSegment(value_x, origin_y + 0x48, second_image, item->sub.cursor | 4);
        x2_fontObjResetOpacity();
        if (!x2_StepDrawRun) {
            step = item->flag;
            if (step & 7) {
                item->flag = (signed char)(step + 1);
            }
        }
    }
}

void x2_saveOptionItemFadeOut(SaveItem *item) {
    item->flag = -7;
}

/* Four 2-byte marks, each in an 8-byte slot: a full-width zero in Shift-JIS (82 4F) and in EUC-JP (A3 B0), two ASCII
 * '#' and the ASCII digits '1' and '2'. */
extern unsigned char x2_saveChoiceMarkSjisZero[8];
extern unsigned char x2_saveChoiceMarkEucZero[8];
extern unsigned char x2_saveChoiceMarkHashText[8];
extern unsigned char x2_saveChoiceDigitText[8];

/* Finds the first of the four marks in `text` (a 0x07-prefixed byte counts for the last one) and replaces it
 * with 0x07 and the byte of the last mark chosen by `side & 1`; double-byte characters are stepped over. */
void x2_saveMessageSetChoice(unsigned char *text, int choice) {
    int ch;
    int leadByte;
    unsigned char *mark;

    leadByte = text[0];
    mark = text;
    ch = leadByte;
    while (ch != 0) {
        ch = (unsigned char)ch;
        if ((ch == x2_saveChoiceMarkSjisZero[0] && mark[1] == x2_saveChoiceMarkSjisZero[1]) ||
            (ch == x2_saveChoiceMarkEucZero[0] && mark[1] == x2_saveChoiceMarkEucZero[1]) ||
            (ch == x2_saveChoiceMarkHashText[0] && mark[1] == x2_saveChoiceMarkHashText[1]) ||
            (ch == 7 && (mark[1] == x2_saveChoiceDigitText[0] || mark[1] == x2_saveChoiceDigitText[1]))) {
            mark[0] = 7;
            mark[1] = x2_saveChoiceDigitText[choice & 1];
            return;
        }
        if ((signed char)leadByte < 0) {
            mark += 1;
        }
        mark += 1;
        ch = mark[0];
        leadByte = ch;
    }
}

/* The eased position track of slot row `index`. Its target x is the row's draw value. */
#define SAVE_SLOT_TRACK(index) (*save_row_track(index))

extern unsigned char x2_saveListScroll;
/* The save screen's list cursor in its 0x18-byte slot (the word after the ListCursor is not accessed). */
static struct {
    ListCursor list;
    int unmodeled_14;
} saveCursor;

/* Lays out the 20 slot rows: the cursor row (saveCursor.list.cursor) gets 0xC, the three rows from `band` get 0x1E,
 * every other row 0x200. */
void x2_saveSlotRowsLayout(void) {
    struct FontTrack *row;
    unsigned char band;
    int index;

    row = &SAVE_SLOT_TRACK(0);
    band = x2_saveListScroll;
    index = 0;
    do {
        if (index == saveCursor.list.cursor) {
            row->target_pair.x = 0xC;
        } else if ((index >= (signed char)band) && (index < (signed char)band + 3)) {
            row->target_pair.x = 0x1E;
        } else {
            row->target_pair.x = 0x200;
        }
        index += 1;
        row = &SAVE_SLOT_TRACK(index);
    } while (index < SAVE_ROW_COUNT);
}

#include "main/gr_screen.h"

/* Statics of the save screen in .bss, in layout order (the original also named some fields of these, such as saveSlotListTrack.target_pair). */
static struct FontTrack saveSlotListTrack;
static MsgRange saveMessageRange[1];
static struct FontTrack saveMessagePanelTrack;
static int saveCardRequestResult[4];
static signed char saveHeaderText[32];
static SaveItem saveUiOptionItem[1];
extern unsigned char x2_saveIsLoad;
extern unsigned char x2_savePort;
extern signed char x2_saveSlotIndex;
extern unsigned char x2_saveUiMode;
extern unsigned char x2_saveUiState;

extern signed char x2_saveMessageState;
extern signed char x2_saveModePendingFlag;
/* PORT: set once the save folder was taken in place of the choice of a card slot (x2_savePortSelectUpdate). */
static int savePortAsked;
extern unsigned char x2_saveHeaderSeparatorText[];

/* Sets the save-screen mode (0, 2, 3 or 4; other values only reach the tail). Mode 2 keeps the three-row band
 * (saveListScroll) around the cursor; mode 3 resets the cursor row and the option item. The tail records the mode
 * in saveUiMode and clears the pending flag saveModePendingFlag, or saveMessageState when no flag was pending. */
void x2_saveUiSetMode(unsigned char mode) {
    switch (mode) {
    case 0:
        x2_cursorBufferInit(&saveCursor.list, 3, 3, 0);
        x2_cursorBufferSetOffset(&saveCursor.list, x2_savePort);
        if (x2_saveModePendingFlag != 0) {
            x2_saveMessageState = 2;
            x2_saveMessageSetChoice(x2_menuMainTxdEntry(0x21F), saveCursor.list.cursor);
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(0x21F));
        } else {
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(x2_saveIsLoad + 0x213));
        }
        x2_fontTrackSetTarget(&saveMessagePanelTrack, 0, 0x14);
        x2_eucStrClear(saveHeaderText);
        x2_eucStrcat(saveHeaderText, x2_menuMainTxdEntry(x2_saveIsLoad + 0x200));
        x2_saveUiState = 0;
        break;
    case 2:
        if (x2_saveUiMode < 2) {
            x2_cursorBufferInit(&saveCursor.list, SAVE_ROW_COUNT, SAVE_ROW_COUNT, 0);
            saveCursor.list.mode_flags &= ~0x100;
            x2_cursorBufferSetOffset(&saveCursor.list, saveStartRow);
            while ((signed char)saveStartRow < (signed char)x2_saveListScroll) {
                x2_saveListScroll = (signed char)x2_saveListScroll - 1;
            }
            while ((signed char)x2_saveListScroll + 2 < (signed char)saveStartRow) {
                x2_saveListScroll++;
            }
            x2_fontTrackSetBoth(&saveSlotListTrack, 0x200, -(signed char)x2_saveListScroll * 0x73);
            saveSlotListTrack.target_pair.x = 0;
            x2_saveSlotRowsLayout();
            /* PORT: the header keeps to "Save" or "Load": the original added the name of the card slot. */
            x2_saveUiState = 0x10;
            x2_saveSlotsDeactivateAll();
        } else {
            int cursorValue = 0xC;

            saveSlotListTrack.target_pair.x = 0;
            saveSlotListTrack.target_pair.y = -(signed char)x2_saveListScroll * 0x73;
            x2_saveUiState = 0x12;
            SAVE_SLOT_TRACK(saveCursor.list.cursor).target_pair.x = cursorValue;
        }
        x2_saveMessageSetChoice(x2_menuMainTxdEntry(0x220), x2_savePort);
        if (saveMessageRange[0].text != x2_menuMainTxdEntry(0x21C)) {
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(0x220));
        }
        x2_fontTrackSetTarget(&saveMessagePanelTrack, 0, 0x28);
        break;
    case 3:
        saveSlotListTrack.target_pair.x = 0x200;
        saveSlotListTrack.target_pair.y = -saveCursor.list.cursor * 0x73;
        saveSlotListTrack.step_count = 1;
        SAVE_SLOT_TRACK(saveCursor.list.cursor).target_pair.x = -0x1F4;
        x2_saveItemInit(saveUiOptionItem, 1 - x2_saveIsLoad, x2_menuMainTxdEntry(0x20A));
        if (save_row_record(saveCursor.list.cursor)->state == mode) {
            x2_saveMessageSetChoice(x2_menuMainTxdEntry(0x224), x2_savePort);
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(0x224));
        } else {
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(x2_saveIsLoad + 0x217));
        }
        x2_fontTrackSetTarget(&saveMessagePanelTrack, 0, 0x14);
        x2_saveUiState = 0;
        break;
    case 4:
        x2_saveUiState = 0;
        if (x2_saveIsLoad != 0) {
            x2_saveMessageSetChoice(x2_menuMainTxdEntry(0x22F), x2_savePort);
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(0x22F));
        } else {
            x2_saveMessageSetChoice(x2_menuMainTxdEntry(0x227), x2_savePort);
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(0x227));
        }
        break;
    }
    x2_saveUiMode = mode;
    if (x2_saveModePendingFlag != 0) {
        x2_saveModePendingFlag = 0;
    } else {
        x2_saveMessageState = 0;
    }
}

extern unsigned char x2_saveCardBusy;

/* Starts the save screen for option (saveIsLoad): resets the message range and the option item, lays out the
 * 20 slot rows (each a draw value stepped by 0x73 from 0x35), and clears the pads and the pending flags. */
void x2_saveUiInit(int isLoad) {
    int i;
    int trackTarget;

    x2_saveIsLoad = isLoad;
    x2_menuResetState(saveMessageRange);
    x2_fontTrackSetBoth(&saveMessagePanelTrack, 0, 0x14);
    x2_saveOptionItemFadeOut(saveUiOptionItem);
    saveUiOptionItem[0].flag = 0;
    /* PORT: the autosave row, first; the load screen opens on it when it is the newest save. Without it
     * the cursor and the band start at the last slot used, as in the original. */
    saveAutoShown = x2_autosave_entry_shown();
    saveAutoChosen = 0;
    saveAutoRecord.state = SAVE_SLOT_NONE;
    saveStartRow = save_slot_row(x2_saveSlotIndex);
    if (saveAutoShown && isLoad != 0 && x2_autosave_newer_than(x2_saveSlotIndex)) {
        saveStartRow = 0;
    }
    x2_saveListScroll = saveStartRow == 0 ? 0 : x2_saveSlotIndex;
    if ((signed char)x2_saveListScroll >= SAVE_ROW_SCROLL_MAX + 1) {
        x2_saveListScroll = SAVE_ROW_SCROLL_MAX;
    }
    trackTarget = 0x35;
    saveSlotRows = x2_xglCdSectorAlloc(SAVE_SLOT_COUNT * sizeof(struct FontTrack));
    x2_saveSlotRowsLayout();
    for (i = 0; i < SAVE_ROW_COUNT; i++) {
        struct FontTrack *track = &SAVE_SLOT_TRACK(i);

        x2_fontTrackSetBoth(track, track->target_pair.x, trackTarget);
        trackTarget += 0x73;
    }
    x2_fontTrackSetBoth(&saveSlotListTrack, 0x200, 0);
    x2_eucStrClear(saveHeaderText);
    x2_saveUiSetMode(0);
    mcPortResult[0] = mcPortResult[1] = 0;
    mcPortResult[2] = 0;
    x2_saveCardBusy = 0;
    x2_saveProgressFrame = 0;
    x2_saveProgressTotal = 0;
    x2_saveModePendingFlag = 0;
    savePortAsked = 0;
    x2_xglPadSetRepeat(0, 0xF00F, 8, 4);
}

/* Draws the option item of the first mode. PORT: the original also drew here the window with the two card slots
 * and Cancel. The saves are in one folder, so the window is gone (x2_savePortSelectUpdate). */
void x2_savePortSelectDraw(void) {
    x2_saveOptionItemDraw(saveUiOptionItem, 0xA5, 0x10A);
}

/* The decoded thumbnail: 88 x 77 pixels of 32 bits. */
#define SAVE_SPRITE_THUMBNAIL_WIDTH 88
#define SAVE_SPRITE_THUMBNAIL_HEIGHT 77

/*
 * The thumbnail decoded at pixels (88 x 77 pixels of 32 bits) as one sprite from (x0, y0) to (x1, y1) (sixteenths of a
 * pixel with the drawing origin), texels (0, 0) to (88, 77), bilinearly filtered and clamped, depth test always
 * passing, mixed with the picture by the picture's own alpha ((Cs - Cd) * Ad + Cd). The original first sent the pixels
 * to texture memory; here they go to an image of the render services named by the buffer (x2_picture_image), filled at
 * each draw since the buffer's picture changes with the slot. The mix by the destination's alpha is drawn as
 * x2_renderBlendBackByDestAlpha describes.
 */
static void save_thumbnail_emit_sprite(const void *pixels, int x0, int y0, int x1, int y1) {
    ZrFrame *frame = x2_frame_current();
    ZrImage *image;
    ZrState state;
    X2DrawVertex corners[2];
    int width = SAVE_SPRITE_THUMBNAIL_WIDTH;
    int height = SAVE_SPRITE_THUMBNAIL_HEIGHT;

    if (frame == 0 || pixels == 0) {
        return;
    }
    /* PORT: above the original resolution, the save's sharper picture where it has one, the same part of
     * the picture at about the size it is drawn at (x2_save_picture.h). */
    image = zgs_save_picture_image(x2_save_picture_game(), pixels, &width, &height);
    if (image == 0) {
        width = SAVE_SPRITE_THUMBNAIL_WIDTH;
        height = SAVE_SPRITE_THUMBNAIL_HEIGHT;
        image = x2_picture_image(pixels, SAVE_SPRITE_THUMBNAIL_WIDTH, SAVE_SPRITE_THUMBNAIL_HEIGHT);
        if (image == 0) {
            return;
        }
        zr_image_update(image, pixels);
    }
    zr_target_capture(frame, X2_FRAME_CAPTURE_WORK);
    x2_draw_state(&state);
    x2_draw_test(&state, 0, 0, 0, 0, 0, 0, 1, 1);
    x2_draw_depth_write(&state, 0);
    x2_draw_blend(&state, 0, 0, 0, 0, 0);
    x2_draw_filter(&state, 1);
    state.color_mask = ZR_WRITE_RGB;
    state.clamp_u = 1;
    state.clamp_v = 1;
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = image;
    state.texture_alpha = 1;
    state.texture_function = ZR_TFX_MODULATE;
    memset(corners, 0, sizeof(corners));
    corners[0].x = X2_DRAW_X(x0);
    corners[0].y = X2_DRAW_Y(y0);
    corners[1].x = X2_DRAW_X(x1);
    corners[1].y = X2_DRAW_Y(y1);
    corners[1].u = width << 4;
    corners[1].v = height << 4;
    corners[0].rgba = corners[1].rgba = 0x80808080u;
    x2_draw_primitives(&state, X2_DRAW_SPRITES, corners, 2, width, height);
    x2_renderBlendBackByDestAlpha(X2_DRAW_X(x0), X2_DRAW_Y(y0), X2_DRAW_X(x1), X2_DRAW_Y(y1));
}

/* Draws the thumbnail pixels as one textured sprite with its upper left corner at (spriteX, spriteY). */
void x2_saveThumbnailSprite(int spriteX, int spriteY, const void *environment) {
    int vertexX = spriteX << 4;
    int vertexY = spriteY << 4;

    vertexX += 0x7000;
    vertexY += 0x7200;
    save_thumbnail_emit_sprite(environment, vertexX, vertexY, (spriteX << 4) + 0x7580, (spriteY << 4) + 0x76D0);
}

/* Draws the frame of the slot detail window at (windowX, y): the shadow pieces first, then, when the slot at
 * index holds data (state 2), its detail, otherwise the empty-slot panel, and finally the lit pieces. */
void x2_saveSlotWindowDraw(int windowX, int y, int slot) {
    int frameX = windowX;
    int innerX = frameX + 16;
    int innerY = y + 16;
    int lowerY = y + 61;
    int footerY;

    x2_menuDrawCell(567, frameX, y, 0);
    x2_menuDrawCell(568, frameX + 72, y, 0);
    x2_menuDrawCell(564, frameX, lowerY, 0);
    x2_menuDrawCell(565, frameX + 72, lowerY, 0);
    x2_menuDrawCellSized(566, frameX, innerY, 88, 45, 256);
    x2_menuDrawCellSized(566, innerX, y, 56, 77, 256);
    if (save_row_record(slot)->state == SAVE_SLOT_LOADED) {
        x2_xglFontFlush();
        x2_saveThumbnailSprite(frameX, y, save_row_record(slot)->thumbnail);
        x2_fontObjResetAndBuild();
        x2_textDrawSegment(0, 0, x2_text(X2_TEXT_MAIN_SAVE_SCREEN_STYLE_TEXT), 0);
    } else {
        x2_menuDrawCellSized(592, frameX, y, 88, 77, 1);
    }
    footerY = y + 60;
    x2_menuDrawCell(574, frameX, y, 1);
    x2_menuDrawCell(576, frameX + 72, y, 1);
    x2_menuDrawCell(569, frameX, footerY, 1);
    x2_menuDrawCell(571, frameX + 72, footerY, 1);
    x2_menuDrawCellSized(575, innerX, y, 56, 16, 1);
    x2_menuDrawCellSized(570, innerX, footerY, 56, 17, 1);
    x2_menuDrawCellSized(572, frameX, innerY, 16, 44, 1);
    x2_menuDrawCellSized(573, frameX + 72, innerY, 16, 44, 1);
}

extern int x2_saveSlotPanelIdleTable[];
extern int x2_saveSlotPanelSelectedTable[];
extern unsigned char x2_saveSlotLevelLabelText[];
extern unsigned char x2_saveSlotTimeLabelText[];
extern unsigned char x2_saveSlotTimeColonText[];
extern unsigned char x2_saveSlotNoDataText[];

/* PORT: the head of the autosave row: its panel in amber, its name in gold where a slot shows its number, and how long
 * ago it was made at the right end of the line. */
static void save_auto_draw_head(const int *panel, int x, int y) {
    int width;

    x2_panelDrawNineSlice(panel, x, y, 0x1D0, 0x72);
    /* An amber frame over the panel's own, drawn twice for a full colour. */
    x2_menuDrawBorder(x - 2, y - 2, 0x1D4, 0x76, 0x3F80000080104C80ULL);
    x2_menuDrawBorder(x - 2, y - 2, 0x1D4, 0x76, 0x3F80000080104C80ULL);
    x2_textDrawSegment(0, 0, x2_text(X2_TEXT_MAIN_SAVE_SCREEN_STYLE_TEXT), 0);
    x2_fontObjSetColorRgba(0x80, 0x68, 0x18, 0x80);
    x2_textDrawShadow(x + 0x10, y, saveAutoLabel, 0xFE00ULL << 46);
    if (saveAutoAge[0] != 0) {
        width = x2_xglFontGetStringWidth((const char *)saveAutoAge);
        x2_textDrawShadow(x + 0x1C0 - width, y, saveAutoAge, 0xFE00ULL << 46);
    }
    x2_fontObjResetColor();
}

/* Draws the detail panel of save slot `slot` at (x, y): a slot with no data (status below 2) shows a note only;
 * otherwise its member name, its level and play time, and its item rows are drawn. */
void x2_saveSlotDrawDetail(int x, int y, int slot) {
    PartyMember *member;
    XglClock clock;
    int *panel;
    void *image;
    int title_x;
    int bar_x;
    int bar_x2;
    int bar_y;
    int text_y;
    int item_x;
    int row;

    SaveSlot *record = save_row_record(slot);

    if (slot == saveCursor.list.cursor) {
        panel = x2_saveSlotPanelSelectedTable;
    } else {
        panel = x2_saveSlotPanelIdleTable;
    }
    title_x = x + 0xC;
    if (save_row_is_auto(slot)) {
        /* PORT: the autosave row: an amber panel, its name in gold for the number, its age at the right. */
        save_auto_draw_head(panel, x, y);
    } else {
        x2_panelDrawNineSlice(panel, x, y, 0x1D0, 0x72);
        x2_menuDrawCell(0x26A, title_x, y - 1, 1);
        x2_textDrawDigitsWide(x + 0x36, y, save_row_slot(slot) + 1, 2);
    }
    x2_textDrawSegment(0, 0, x2_text(X2_TEXT_MAIN_SAVE_SCREEN_STYLE_TEXT), 0);
    if (record->state < SAVE_SLOT_LOADED) {
        image = x2_menuMainTxdEntry(0x20F);
        x2_textDrawSegment(x + 0xA0, y + 0x34, image, 4);
        return;
    }
    bar_y = y + 0x15;
    bar_x = x + 0x6A;
    bar_x2 = x + 0x72;
    text_y = y + 0x18;
    x2_menuDrawShortOutlineFrame(bar_x, bar_y, 0x15E, 0x53);
    x2_menuDrawCellSized(0x2A0, bar_x, bar_y, 0x15E, 0x16, 0x800);
    x2_menuDrawCell(0x29A, bar_x, bar_y, 1);
    x2_menuDrawCellSized(0x29B, bar_x2, bar_y, 0x14E, 0x16, 0x801);
    x2_menuDrawCell(0x29C, x + 0x1C0, bar_y, 1);
    x2_menuDrawCell(0x29D, bar_x, bar_y, 0);
    x2_menuDrawCellSized(0x29E, bar_x2, bar_y, 0x14E, 0x16, 0x800);
    x2_menuDrawCell(0x29F, x + 0x1C0, bar_y, 0);
    x2_saveSlotWindowDraw(title_x, text_y, slot);
    switch (record->state) {
    case SAVE_SLOT_LOADED:
        x2_menuDrawCell(0x252, x + 0x76, y + 0x2E, 0);
        x2_menuDrawCell(0x255, x + 0x76, y + 0x2E, 1);
        x2_menuDrawCell(0x252, x + 0x76, y + 0x49, 0);
        x2_menuDrawCell(0x255, x + 0x76, y + 0x49, 1);
        if (record->title_text != 0) {
            x2_textDrawSegment(x + 0x78, y + 0x31, record->title_text, 4);
        }
        if (record->subtitle_text != 0) {
            x2_textDrawSegment(x + 0x78, y + 0x4C, record->subtitle_text, 4);
        }
        x2_fontObjSetColor(0x3F80000080808080ULL);
        if (record->member_id != 0) {
            member = x2_ptMemberRecordFindById(record->member_id);
            if (member != 0) {
                x2_textDrawShadow(x + 0x78, text_y, member->status->text, 0xFE00ULL << 46);
            }
            x2_textDrawShadow(x + 0xD0, text_y, x2_saveSlotLevelLabelText, 0xFE00ULL << 46);
            x2_textDrawDecimalShadow(x + 0xF0, text_y, record->level, 2, 0xFE00ULL << 46);
        }
        x2_textDrawShadow(x + 0x138, text_y, x2_saveSlotTimeLabelText, 0xFE00ULL << 46);
        x2_xglClockUInt2DayTime(&clock, record->play_time);
        x2_PartyTimeDispChange(&clock);
        x2_textDrawDecimalShadow(x + 0x16E, text_y, clock.hour, 2, 0xFE00ULL << 46);
        x2_textDrawShadow(x + 0x180, text_y, x2_saveSlotTimeColonText, 0xFE00ULL << 46);
        x2_textDrawDecimalShadowZero(x + 0x18A, text_y, clock.minute, 2, 0xFE00ULL << 46);
        x2_textDrawShadow(x + 0x19C, text_y, x2_saveSlotTimeColonText, 0xFE00ULL << 46);
        x2_textDrawDecimalShadowZero(x + 0x1A6, text_y, clock.second, 2, 0xFE00ULL << 46);
        x2_fontObjResetColor();
        row = 0;
        item_x = x + 0x114;
        do {
            if (record->row_value[row] != 0) {
                x2_menuDrawLitIcon(item_x, y + 0x47, record->row_value[row] - 1);
            }
            item_x += 0x18;
            row++;
        } while (row < 7);
        if (record->flag != 0) {
            x2_textDrawSegment(x + 0x12C, y + 0x2E, x2_text(X2_TEXT_MAIN_SAVE_SLOT_DETAIL_DIM_COLOR_TEXT), 0);
            image = x2_menuMainTxdEntry(0x236);
            x2_textDrawSegment(x + 0x13E, y + 0x2E, image, 0);
            x2_textDrawSegment(x + 0x12C, y + 0x2E, x2_saveSlotDetailColorText, 0);
        }
        break;
    case SAVE_SLOT_EMPTY:
        if (save_row_is_auto(slot)) {
            x2_textDrawSegment(x + 0x78, y + 0x16, saveAutoEmpty, 4);
            break;
        }
        if (x2_saveIsLoad != 0) {
            image = x2_menuMainTxdEntry(0x211);
            x2_textDrawSegment(x + 0x78, y + 0x16, image, 4);
        } else {
            image = x2_menuMainTxdEntry(0x210);
            x2_textDrawSegment(x + 0x78, y + 0x16, image, 4);
        }
        x2_fontObjSetColor(0x3F80000080808080ULL);
        x2_textDrawShadow(x + 0x1A, y + 0x38, x2_saveSlotNoDataText, 0xFE00ULL << 46);
        x2_fontObjResetColor();
        break;
    case SAVE_SLOT_BAD:
    case 5:
        image = x2_menuMainTxdEntry(0x238);
        x2_textDrawSegment(x + 0x78, y + 0x16, image, 4);
        break;
    }
}


/* Draws the save slot list: two scroll arrows while the list track is near the left edge, then every row that is on
 * screen, each at the eased position of its track plus the list track. The cursor row keeps at least 0xC of x. A row
 * whose table entry is neither 1 nor 0xFF clears its slot state. */
void x2_saveSlotListDraw(void) {
    int x;
    int y;
    int index;
    short cardResult;
    int slide;
    /* PORT: the list leaves to the right and waits at the right edge of the picture: on a wider picture its way
     * reaches as far beyond the wider picture's edge, so that it leaves the picture before it is put away. */
    const int extend = x2_frame_picture_extend() > 0 ? x2_frame_picture_extend() : 0;

    if (saveSlotListTrack.current_pair.x < 0x101) {
        if ((signed char)x2_saveListScroll > 0) {
            x2_menuDrawCell(0x26C, 0x1DD, 0x26, 1);
        }
        if ((signed char)x2_saveListScroll < SAVE_ROW_SCROLL_MAX) {
            x2_menuDrawCell(0x26B, 0x1DD, 0x188, 1);
        }
    }
    x2_fontTrackEase(&saveSlotListTrack);
    for (index = 0; index < SAVE_ROW_COUNT; index++) {
        x2_fontTrackEase(&SAVE_SLOT_TRACK(index));
        x = saveSlotListTrack.current_pair.x +
            ((SAVE_SLOT_TRACK(index).current_pair.x < 0x1F) ? SAVE_SLOT_TRACK(index).current_pair.x : 0x1E);
        /* The way from a row's place in the list (0x1E) to the edge is stretched to the wider picture's edge. */
        slide = x - 0x1E;
        if (extend > 0 && slide > 0) {
            x = 0x1E + slide * (0x200 + extend - 0x1E) / (0x200 - 0x1E);
        }
        y = saveSlotListTrack.current_pair.y + SAVE_SLOT_TRACK(index).current_pair.y;
        if (index == saveCursor.list.cursor) {
            x = (x < 0xC) ? 0xC : x;
        }
        if (x >= 0x200 + extend || SAVE_SLOT_TRACK(index).current_pair.x >= 0x1F0) {
            continue;
        }
        if (SAVE_SLOT_TRACK(index).current_pair.x >= 0x1F) {
            x2_fontObjSetOpacity(~(SAVE_SLOT_TRACK(index).current_pair.x >> 2) & 0x7F);
        }
        cardResult = mcPortResult[x2_savePort];
        if (cardResult != 1 && cardResult != 0xFF) {
            save_row_record(index)->state = SAVE_SLOT_NONE;
        }
        x2_saveSlotDrawDetail(x, y, index);
        x2_fontObjResetOpacity();
    }
}

void x2_saveUiOptionDraw(void) {
    x2_saveOptionItemDraw(saveUiOptionItem, 0xA5, 0xCE);
}

extern unsigned char x2_saveScreenZoomText[];
extern void (*x2_saveUiDrawTable[])(void);

/* Draws the save screen: the header text and progress panel, the 64 fading background rows, the four option
 * labels chosen by saveIsLoad, the slot list, an optional page hook from saveUiDrawTable, the text panel sized from the
 * character count of saveHeaderText, and the lower status line. */
void x2_saveScreenDraw(void) {
    int row;
    u64 alpha;
    int pixel_x;
    int text_width;
    int chars;

    x2_fontObjResetAndBuild();
    x2_saveProgressDraw();
    x2_textDrawSegment(0, 0, x2_text(X2_TEXT_MAIN_SAVE_SCREEN_STYLE_TEXT), 0);
    x2_textDrawSegment(0, 0, x2_saveScreenZoomText, 0);
    x2_fontObjSetColor(0x3F80000080381A1AULL);
    /* PORT: the screen's name, with the line that fades in towards it and the line down from it, keeps its distance to
     * the right edge of a wider picture. */
    x2_frame_anchor_set(ZR_ANCHOR_RIGHT);
    row = 0;
    alpha = 0;
    do {
        x2_fontObjSetAlpha(alpha++);
        pixel_x = row << 3;
        row += 1;
        x2_menuDrawCellSized(0x29, pixel_x, 0x22, 8, 0x10, 5);
        x2_menuDrawCellSized(0x26, 0x1D2, 0x200 - pixel_x, 0x10, 8, 5);
    } while (row < 0x40);
    x2_menuDrawCell(x2_saveIsLoad ? 0x28B : 0x292, 0x14F, 0xD, 1);
    x2_menuDrawCell(x2_saveIsLoad ? 0x28E : 0x280, 0x172, 0xD, 1);
    x2_menuDrawCell(x2_saveIsLoad ? 0x280 : 0x295, 0x195, 0xD, 1);
    x2_menuDrawCell(x2_saveIsLoad ? 0x283 : 0x284, 0x1B8, 0xD, 1);
    x2_frame_anchor_set(ZR_ANCHOR_CENTRE);
    x2_saveSlotListDraw();
    x2_xglFontFlush();
    x2_fontObjResetAndBuild();
    x2_textDrawSegment(0, 0, x2_text(X2_TEXT_MAIN_SAVE_SCREEN_STYLE_TEXT), 0);
    x2_textDrawSegment(0, 0, x2_saveScreenZoomText, 0);
    if (x2_saveUiDrawTable[x2_saveUiMode] != 0) {
        x2_saveUiDrawTable[x2_saveUiMode]();
        x2_xglFontFlush();
        x2_fontObjResetAndBuild();
        x2_textDrawSegment(0, 0, x2_text(X2_TEXT_MAIN_SAVE_SCREEN_STYLE_TEXT), 0);
        x2_textDrawSegment(0, 0, x2_saveScreenZoomText, 0);
    }
    chars = x2_eucStrLength(saveHeaderText) >> 1;
    text_width = (chars << 4) - chars;
    /* PORT: the banner with the screen's title hugs the left edge, the button hints the right one, and the band of
     * the messages crosses the picture: on a wider picture they keep to its edges, the text of the band laid out from
     * its left end. */
    x2_frame_anchor_set(ZR_ANCHOR_LEFT);
    x2_panelDrawNineSlice(x2_menuPanelFrame, 4, 8, text_width + 0x22, 0x25);
    x2_menuDrawShortOutlineFrame(8, 0xD, text_width + 0x1A, 0x1B);
    x2_textDrawSegment(0, 0, x2_saveOptionZoomText, 0);
    x2_textDrawSegment(0x14, 0x10, saveHeaderText, 0);
    x2_fontTrackEase(&saveMessagePanelTrack);
    x2_frame_anchor_set(ZR_ANCHOR_RIGHT);
    if (x2_saveMessageState != 0) {
        x2_menuDrawKindIcon(0x1A0, 0x17E - saveMessagePanelTrack.current_pair.y, 3);
        x2_menuDrawKindIcon(0x1B0, 0x17E - saveMessagePanelTrack.current_pair.y, 0);
        x2_textDrawSegment(0x1C0, 0x17E - saveMessagePanelTrack.current_pair.y, x2_menuMainTxdEntry(0xE3), 0);
    }
    x2_frame_anchor_set(ZR_ANCHOR_SPAN);
    x2_fontObjSetColorRgba(0x10, 0x10, 0x10, 0x40);
    x2_menuDrawCellSized(0x33, 0, 0x198 - saveMessagePanelTrack.current_pair.y, 0x200,
                      saveMessagePanelTrack.current_pair.y + 0x1D, 0x104);
    x2_menuDrawBorder(-0x10, 0x198 - saveMessagePanelTrack.current_pair.y, 0x220,
                   saveMessagePanelTrack.current_pair.y + 0x1D, 0x3F80000040381A1AULL);
    x2_fontObjResetColor();
    x2_xglFontFlush();
    x2_frame_anchor_set(ZR_ANCHOR_LEFT);
    x2_grSetScissor(0, 0x199 - saveMessagePanelTrack.current_pair.y, 0x1FF, 0x1B2);
    x2_msgRangeDraw(saveMessageRange, 0x18, 0x19C - saveMessagePanelTrack.current_pair.y);
    x2_xglFontFlush();
    x2_grResetScissor();
    x2_frame_anchor_set(ZR_ANCHOR_CENTRE);
}

void x2_saveScreenDrawCallback(void) {
    x2_saveScreenDraw();
}

#include "main/pad.h"

extern signed char x2_saveOptionPromptFlag;

int x2_savePortSelectUpdate(void) {
    signed char optionFlag;
    int takePort = 0;
    int leave = 0;

    /* PORT: there is one save folder and no choice between two card slots. The first turn here takes the first
     * slot as Circle on its row did, and any return to this mode leaves the screen as Cross did. */
    if (x2_saveUiState == 0 && x2_saveMessageState == 0) {
        if (!savePortAsked) {
            savePortAsked = 1;
            takePort = 1;
            x2_cursorBufferSetOffset(&saveCursor.list, 0);
        } else {
            leave = 1;
        }
    }

    switch (x2_saveUiState) {
    case 0:
        if (x2_saveMessageState != 0) {
            if (x2_saveMessageState >= 2) {
                if (x2_padCirclePressedAlone() || x2_padCrossPressedAlone()) {
                    x2_saveMessageState = 1;
                    if (saveMessageRange[0].text != x2_menuMainTxdEntry(x2_saveIsLoad + 531)) {
                        x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(x2_saveIsLoad + 531));
                    }
                    x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
                } else if (saveCursor.list.cursor < 2) {
                    if (mcPortResult[saveCursor.list.cursor] == 1) {
                        x2_saveMessageState = 1;
                        if (saveMessageRange[0].text != x2_menuMainTxdEntry(x2_saveIsLoad + 531)) {
                            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(x2_saveIsLoad + 531));
                        }
                    }
                }
                break;
            }
            x2_saveMessageState = 0;
            break;
        }
        if (leave) {
            optionFlag = x2_saveOptionPromptFlag;
            if (optionFlag != 0) {
                x2_saveItemInit(saveUiOptionItem, 1, x2_menuMainTxdEntry(525));
                x2_saveUiState = 30;
                break;
            }
            return 1;
        }
        if (!takePort) {
            break;
        }
        if (mcPortResult[saveCursor.list.cursor] == 1 || mcPortResult[saveCursor.list.cursor] == 2) {
            if (mcPortResult[saveCursor.list.cursor] == 2) {
                if (x2_saveIsLoad != 0) {
                    x2_saveMessageSetChoice(x2_menuMainTxdEntry(553), saveCursor.list.cursor);
                    x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(553));
                    x2_saveMessageState = 2;
                    x2_seVoiceStartDefault(SAVE_SE_DENY);
                    break;
                }
                x2_saveMessageSetChoice(x2_menuMainTxdEntry(546), saveCursor.list.cursor);
                x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(546));
                x2_saveUiState = 17;
                x2_saveItemInit(saveUiOptionItem, 1, x2_menuMainTxdEntry(523));
            } else {
                x2_savePort = saveCursor.list.cursor;
                x2_saveUiSetMode(2);
            }
            x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
            break;
        }
        if (saveCursor.list.cursor < 2) {
            x2_saveMessageSetChoice(x2_menuMainTxdEntry(543), saveCursor.list.cursor);
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(543));
        } else {
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(565));
        }
        x2_seVoiceStartDefault(SAVE_SE_DENY);
        x2_saveMessageState = 2;
        break;
    case 0x11:
        if (x2_PadData[0].directionRepeated & PAD_UP) {
            x2_cursorBufferMoveBy(&saveUiOptionItem[0].sub, -1);
        }
        if (x2_PadData[0].directionRepeated & PAD_DOWN) {
            x2_cursorBufferMoveBy(&saveUiOptionItem[0].sub, 1);
        }
        if (mcPortResult[saveCursor.list.cursor] != 2) {
            x2_saveMessageState = 2;
            x2_saveMessageSetChoice(x2_menuMainTxdEntry(543), saveCursor.list.cursor);
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(543));
            x2_saveUiState = 0;
            x2_saveOptionItemFadeOut(saveUiOptionItem);
            break;
        }
        if (x2_padCrossPressedAlone()) {
            x2_seVoiceStartDefault(SAVE_SE_CANCEL);
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(x2_saveIsLoad + 531));
            x2_saveUiState = 0;
            x2_saveOptionItemFadeOut(saveUiOptionItem);
            break;
        }
        if (!x2_padCirclePressedAlone()) {
            break;
        }
        x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
        if (x2_saveItemGetValue(saveUiOptionItem) == 0) {
            x2_xglMcRequest(saveCursor.list.cursor, MC_REQ_FORMAT, 0, saveCardRequestResult);
            x2_saveMessageSetChoice(x2_menuMainTxdEntry(539), saveCursor.list.cursor);
            x2_fontTrackSetTarget(&saveMessagePanelTrack, 0, 40);
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(539));
            x2_saveUiState = 0x12;
            x2_saveCardBusy = 1;
        } else {
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(x2_saveIsLoad + 531));
            x2_saveUiState = 0;
        }
        x2_saveOptionItemFadeOut(saveUiOptionItem);
        break;
    case 0x12:
        if (mcPortResult[saveCursor.list.cursor] != 0xFF) {
            x2_saveUiState = 0;
            if (mcPortResult[saveCursor.list.cursor] == 2) {
                do {
                    save_mc_status_store(x2_xglMcMain());
                } while (mcPortResult[saveCursor.list.cursor] == 2);
            }
            if (mcPortResult[saveCursor.list.cursor] == 1) {
                x2_savePort = saveCursor.list.cursor;
                x2_saveUiSetMode(2);
                x2_saveCardBusy = 0;
            } else {
                x2_saveMessageSetChoice(x2_menuMainTxdEntry(541), saveCursor.list.cursor);
                x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(541));
                x2_saveMessageState = 2;
                x2_saveCardBusy = 0;
            }
        }
        break;
    case 0x1E:
        if (x2_PadData[0].directionRepeated & PAD_UP) {
            x2_cursorBufferMoveBy(&saveUiOptionItem[0].sub, -1);
        }
        if (x2_PadData[0].directionRepeated & PAD_DOWN) {
            x2_cursorBufferMoveBy(&saveUiOptionItem[0].sub, 1);
        }
        /* PORT: answering No to the exit question goes back to the list of saves (savePortAsked). */
        if (x2_padCrossPressedAlone()) {
            x2_seVoiceStartDefault(SAVE_SE_CANCEL);
            x2_saveUiState = 0;
            savePortAsked = 0;
            x2_saveOptionItemFadeOut(saveUiOptionItem);
            break;
        }
        if (!x2_padCirclePressedAlone()) {
            break;
        }
        x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
        if (x2_saveItemGetValue(saveUiOptionItem) == 0) {
            return 1;
        }
        x2_saveUiState = 0;
        savePortAsked = 0;
        x2_saveOptionItemFadeOut(saveUiOptionItem);
        break;
    default: break;
    }
    return 0;
}

/* PORT: the record of a slot filled from a save image, for the save slots and the autosave row alike. store_slot is
 * the slot of the save store the image is from (zsv.h), whose sharper picture is loaded beside the thumbnail. */
static void save_record_from_data(SaveSlot *record, unsigned char *data, int store_slot) {
    JpegDecodeControl decode;
    unsigned char *src;
    int i;

    memset(&decode, 0, sizeof(decode));
    decode.source = data + 372;
    decode.destination = record->thumbnail;
    x2_xglJpegDecode(&decode);
    zgs_save_picture_load(x2_save_picture_game(), record->thumbnail, store_slot, data + 372);
    i = 0;
    src = data + 20696;
    record->member_id = data[20694];
    record->level = data[20695];
    for (; i < 7; i++) {
        record->row_value[i] = *src;
        src += 2;
    }
    record->play_time = x2_xglClockDayTime2UInt((XglClock *)(data + 104));
    record->flag = data[20710];
}

void x2_saveSlotFromData(int slot, unsigned char *data) {
    /* The card's file of record slot is number slot + 1, the store's slot of that number. */
    save_record_from_data(&saveSlotTable[slot], data, slot + 1);
    x2_saveSlotSetTexts(slot, *(int *)(data + 11928));
}

enum {
    SAVE_IMAGE_MARKER = 0xC8,
    SAVE_IMAGE_SIZE = 0x5160,
};

/* PORT: fills the autosave row's record from the autosave slot as the scan fills a slot's: an image read and checked
 * by its checksum and version, a damaged one, or none yet. The image is kept for the load. */
static void save_auto_record_load(void) {
    unsigned long long computed_checksum;
    int state;

    if (!saveAutoShown) {
        return;
    }
    x2_autosave_entry_texts(saveAutoLabel, saveAutoEmpty, saveAutoLocked, sizeof(saveAutoLabel));
    saveAutoAge[0] = 0;
    saveAutoRecord.title_text = saveAutoRecord.subtitle_text = 0;
    state = x2_autosave_slot_state(0);
    if (state == ZSV_SLOT_ABSENT) {
        saveAutoRecord.state = SAVE_SLOT_EMPTY;
        return;
    }
    if (state != ZSV_SLOT_VALID || x2_autosave_read(saveAutoImage, SAVE_IMAGE_SIZE) != Z_OK) {
        saveAutoRecord.state = SAVE_SLOT_BAD;
        return;
    }
    x2_saveChecksum((struct x2_SaveData *)saveAutoImage, &computed_checksum);
    if (((struct x2_SaveData *)saveAutoImage)->checksum != computed_checksum ||
        ((struct x2_SaveData *)saveAutoImage)->version != SAVE_IMAGE_MARKER) {
        saveAutoRecord.state = SAVE_SLOT_BAD;
        return;
    }
    saveAutoRecord.state = SAVE_SLOT_LOADED;
    save_record_from_data(&saveAutoRecord, saveAutoImage, ZSV_SLOT_AUTOSAVE);
    save_record_set_texts(&saveAutoRecord, *(int *)(saveAutoImage + 11928));
    x2_autosave_age_text(saveAutoAge, sizeof(saveAutoAge));
}

/* Slot request handler: -2 sets saveUiState to 0x12, -1 returns saveCursor.list.cursor + 1, -3 writes state 0 to record
 * slot - 1 = -4, four records before the table (an original bug: no real record is cleared). For slots 1..20 the image
 * in data is checked: a matching checksum and marker load the record (state 2, then saveSlotFromData), anything else
 * sets state 4. Returns slot + 1, or -1 when nothing ran. */
int x2_saveSlotScanCallback(int slot, unsigned char *data) {
    unsigned long long computed_checksum;
    int result;

    result = -1;
    switch (slot) {
    case -1: result = saveCursor.list.cursor + 1; break;
    case -2: x2_saveUiState = 0x12; break;
    case -3: (saveSlotTable + (slot - 1))->state = SAVE_SLOT_NONE; break;
    default:
        if ((unsigned int)(slot - 1) < SAVE_SLOT_COUNT) {
            x2_saveChecksum((struct x2_SaveData *)data, &computed_checksum);
            if (((struct x2_SaveData *)data)->checksum == computed_checksum &&
                ((struct x2_SaveData *)data)->version == SAVE_IMAGE_MARKER) {
                (saveSlotTable + (slot - 1))->state = SAVE_SLOT_LOADED;
                x2_saveSlotFromData(slot - 1, data);
                memset(data, 0, SAVE_IMAGE_SIZE);
            } else {
                (saveSlotTable + (slot - 1))->state = SAVE_SLOT_BAD;
            }
            result = slot + 1;
        }
        break;
    }
    return result;
}

extern int x2_saveCardFreeSpace;
extern int x2_saveMessageTimer;

int x2_saveSlotListUpdate(void) {
    McRequestParam request;
    short cardResult;
    int slotState;

    cardResult = mcPortResult[x2_savePort];
    if (cardResult != 1 && cardResult != 0xFF) {
        saveSlotListTrack.target_pair.x = 0x200;
        x2_saveModePendingFlag = 1;
        x2_saveUiSetMode(0);
        if (x2_saveUiState == 0x11) {
            x2_xglMcReset();
        }
        x2_saveCardBusy = 0;
        x2_saveSlotsDeactivateAll();
    }
    if (x2_saveMessageState == 0) {
        if (x2_PadData[0].directionRepeated & PAD_UP) {
            x2_cursorBufferMoveBy(&saveCursor.list, -1);
        } else if (x2_PadData[0].directionRepeated & PAD_DOWN) {
            x2_cursorBufferMoveBy(&saveCursor.list, 1);
        } else if (x2_PadData[0].directionRepeated & PAD_L1) {
            x2_cursorBufferMoveBy(&saveCursor.list, -3);
            if ((signed char)((signed char)x2_saveListScroll - 3) < 0) {
                x2_saveListScroll = 0;
            } else {
                x2_saveListScroll = (signed char)x2_saveListScroll - 3;
            }
        } else if (x2_PadData[0].directionRepeated & PAD_R1) {
            x2_cursorBufferMoveBy(&saveCursor.list, 3);
            x2_saveListScroll = (signed char)x2_saveListScroll + 3;
            if ((signed char)x2_saveListScroll >= SAVE_ROW_SCROLL_MAX) {
                x2_saveListScroll = SAVE_ROW_SCROLL_MAX;
            }
        }
        if (saveCursor.list.cursor != saveCursor.list.previous_cursor) {
            x2_saveSlotRowsLayout();
            while (saveCursor.list.cursor < (signed char)x2_saveListScroll) {
                x2_saveListScroll = (signed char)x2_saveListScroll - 1;
            }
            while ((signed char)x2_saveListScroll + 2 < saveCursor.list.cursor) {
                x2_saveListScroll = (signed char)x2_saveListScroll + 1;
            }
            saveSlotListTrack.target_pair.y = -(signed char)x2_saveListScroll * 0x73;
        }
    }
    if (x2_saveMessageTimer != 0) {
        x2_saveMessageTimer = x2_saveMessageTimer - 1;
        if (x2_saveMessageTimer == 0) {
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(x2_saveIsLoad + 0x215));
            x2_fontTrackSetTarget(&saveMessagePanelTrack, 0, 0);
            x2_saveMessageTimer = 0;
        }
    }
    switch (x2_saveUiState) {
    case 10:
        if (x2_padCirclePressedAlone() != 0 || x2_padCrossPressedAlone() != 0) {
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(x2_saveIsLoad + 0x215));
            x2_saveUiState = 0;
            x2_fontTrackSetTarget(&saveMessagePanelTrack, 0, 0);
            x2_saveMessageState = 0;
        }
        break;
    case 0:
        if (x2_padCrossPressedAlone() != 0) {
            saveSlotListTrack.target_pair.x = 0x200;
            x2_seVoiceStartDefault(SAVE_SE_CANCEL);
            x2_saveUiSetMode(0);
        } else if (x2_padCirclePressedAlone() != 0) {
            if (save_row_is_auto(saveCursor.list.cursor) && x2_saveIsLoad == 0) {
                /* PORT: the autosave row is only loaded from: the band says so, as for a card that is full. */
                x2_msgRangeSetText(saveMessageRange, saveAutoLocked);
                x2_saveUiState = 0xA;
                x2_saveMessageState = 2;
                x2_seVoiceStartDefault(SAVE_SE_DENY);
                x2_fontTrackSetTarget(&saveMessagePanelTrack, 0, 0x28);
            } else if (x2_saveIsLoad != 0 && save_row_record(saveCursor.list.cursor)->state != SAVE_SLOT_LOADED) {
                x2_seVoiceStartDefault(SAVE_SE_DENY);
            } else {
                slotState = save_row_record(saveCursor.list.cursor)->state;
                if (slotState >= 4) {
                    x2_seVoiceStartDefault(SAVE_SE_DENY);
                } else if (x2_saveIsLoad != 0 || slotState != SAVE_SLOT_EMPTY || x2_saveCardFreeSpace >= 0x22) {
                    x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
                    x2_saveUiSetMode(3);
                } else {
                    x2_saveMessageSetChoice(x2_menuMainTxdEntry(0x223), x2_savePort);
                    x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(0x223));
                    x2_saveUiState = 0xA;
                    x2_saveMessageState = 2;
                    x2_seVoiceStartDefault(SAVE_SE_DENY);
                    x2_fontTrackSetTarget(&saveMessagePanelTrack, 0, 0x28);
                }
            }
        }
        break;
    case 16:
        request.file = -1;
        request.callback = x2_saveSlotScanCallback;
        request.data = saveScanBuffer;
        request.size = SAVE_IMAGE_SIZE;
        x2_xglMcRequest(x2_savePort, MC_REQ_LIST, &request, saveCardRequestResult);
        x2_saveUiState = 0x11;
        x2_saveSlotsActivateAll();
        save_auto_record_load();
        x2_saveMessageTimer = 0;
        x2_saveCardBusy = 1;
        break;
    case 18:
        x2_xglMcRequest(x2_savePort, MC_REQ_FREE_SPACE, 0, &x2_saveCardFreeSpace);
        x2_saveUiState = 0x13;
        x2_saveCardBusy = 1;
        x2_saveMessageSetChoice(x2_menuMainTxdEntry(0x220), x2_savePort);
        if (saveMessageRange[0].text != x2_menuMainTxdEntry(0x220)) {
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(0x220));
            x2_fontTrackSetTarget(&saveMessagePanelTrack, 0, 0x28);
        }
        x2_saveMessageTimer = 0;
        break;
    case 19:
        if (mcPortResult[x2_savePort] == 0xFF) {
            break;
        }
        x2_saveUiState = 0x14;
        break;
    case 20:
        x2_saveUiState = 0;
        x2_saveSlotsPendingToEmpty();
        x2_saveCardBusy = 0;
        x2_saveMessageTimer = 0x1E;
        break;
    }
    return 0;
}

static void save_image_keep_position(struct x2_SaveData *save);

int x2_saveSlotTransferUpdate(void) {
    McRequestParam entry_block; /* MC_REQ_CREATE: the file number and the save image (McCreateData) */
    XglClock clock;
    McRequestParam request;
    signed char scrollRow;
    signed char slotIndex;
    SaveItem *item;
    int cardResult;
    int cardState;
    int result;
    int slot;
    SaveThumbnail *source;
    SaveThumbnail *dest;

    result = 0;
    cardState = mcPortResult[x2_savePort];
    if (cardState != 1 && cardState != 0xFF) {
        scrollRow = (signed char)x2_saveListScroll;
        saveSlotListTrack.target_pair.y = -scrollRow * 115;
        saveSlotListTrack.target_pair.x = 0;
        SAVE_SLOT_TRACK(saveCursor.list.cursor).target_pair.x = 12;
        saveSlotListTrack.target_pair.x = 512;
        if (x2_saveCardBusy != 0) {
            x2_saveCardBusy = 0;
            x2_saveUiSetMode(4);
        } else {
            x2_saveModePendingFlag = 1;
            x2_saveUiSetMode(0);
        }
        if (saveUiOptionItem[0].flag != 0) {
            x2_saveOptionItemFadeOut(saveUiOptionItem);
            saveUiOptionItem[0].flag = 0;
        }
        x2_saveProgressFrame = 0;
        x2_saveProgressTotal = 0;
        x2_saveSlotsDeactivateAll();
    }

    switch (x2_saveUiState) {
    case 0:
        if (x2_PadData[0].directionRepeated & PAD_UP) {
            x2_cursorBufferMoveBy(&saveUiOptionItem[0].sub, -1);
        }
        if (x2_PadData[0].directionRepeated & PAD_DOWN) {
            x2_cursorBufferMoveBy(&saveUiOptionItem[0].sub, 1);
        }
        if (x2_padCrossPressedAlone()) {
            x2_seVoiceStartDefault(SAVE_SE_CANCEL);
            x2_saveUiSetMode(2);
            x2_saveOptionItemFadeOut(saveUiOptionItem);
            saveUiOptionItem[0].flag = 0;
            break;
        }
        if (x2_padCirclePressedAlone()) {
            x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
            item = saveUiOptionItem;
            x2_saveOptionItemFadeOut(item);
            if (x2_saveItemGetValue(item) == 0) {
                /* PORT: the slot the row shows; the autosave row leaves the slot to start at as it was. */
                saveAutoChosen = save_row_is_auto(saveCursor.list.cursor);
                if (!saveAutoChosen) {
                    x2_saveSlotIndex = save_row_slot(saveCursor.list.cursor);
                }
                saveStartRow = saveCursor.list.cursor;
                if (x2_saveIsLoad == 0) {
                    signed char cursorSlot = x2_saveSlotIndex;
                    entry_block.file = cursorSlot + 1;
                    entry_block.data = cardDataBuffer;
                    dest = &x2_SaveData.thumbnail;
                    source = saveThumbnailBuffer;
                    *dest = *source;
                    x2_saveWriteImage();
                    /* PORT: opened away from a save point (saves.save_anywhere): the save loads where the party stood. */
                    if (x2_saveKeepPosition) {
                        save_image_keep_position(&x2_SaveData);
                    }
                    clock = x2_SaveData.playTime;
                    x2_PartyTimeDispChange(&clock);
                    x2_xglMcSetEntryNumbers(entry_block.data, entry_block.file, &clock);
                    x2_xglMcRequest(x2_savePort, MC_REQ_CREATE, &entry_block, saveCardRequestResult);
                    x2_saveUiState = 16;
                    x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(549));
                    x2_saveCardBusy = 1;
                    x2_saveProgressFrame = 0;
                    x2_saveProgressTotal = 0;
                    break;
                }
                slotIndex = x2_saveSlotIndex;
                request.data = &x2_SaveData;
                request.file = slotIndex + 1;
                request.size = SAVE_IMAGE_SIZE;
                slot = x2_savePort;
                if (saveAutoChosen) {
                    /* PORT: the autosave is read from its slot at once; the card has no request to finish
                     * and the next frame goes on as after a card's read. */
                    memcpy(&x2_SaveData, saveAutoImage, SAVE_IMAGE_SIZE);
                } else {
                    x2_xglMcRequest(slot, MC_REQ_LOAD, &request, saveCardRequestResult);
                }
                x2_saveUiState = 20;
                x2_saveCardBusy = 1;
                x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(557));
                break;
            }
            x2_saveUiSetMode(2);
            item->flag = 0;
        }
        break;
    case 16:
        if (mcPortResult[x2_savePort] != 0xFF) {
            x2_saveUiState = 17;
        } else {
            x2_saveProgressTotal = 73 * (saveCardRequestResult[0] + 1);
            break;
        }
        /* fall through */
    case 17:
        slot = x2_savePort;
        cardResult = mcPortResult[slot];
        if (cardResult == 1) {
            request.file = x2_saveSlotIndex + 1;
            request.data = &x2_SaveData;
            request.size = SAVE_IMAGE_SIZE;
            x2_xglMcRequest(slot, MC_REQ_SAVE, &request, saveCardRequestResult);
            x2_saveUiState = 18;
            break;
        }
        scrollRow = x2_saveListScroll;
        saveSlotListTrack.target_pair.y = -scrollRow * 115;
        saveSlotListTrack.target_pair.x = 0;
        SAVE_SLOT_TRACK(saveCursor.list.cursor).target_pair.x = 12;
        x2_saveCardBusy = 0;
        saveSlotListTrack.target_pair.x = 512;
        x2_saveUiSetMode(4);
        if (saveUiOptionItem[0].flag != 0) {
            x2_saveOptionItemFadeOut(saveUiOptionItem);
            saveUiOptionItem[0].flag = 0;
        }
        x2_saveProgressFrame = 0;
        x2_saveProgressTotal = 0;
        x2_saveSlotsDeactivateAll();
        break;
    case 18:
        if (mcPortResult[x2_savePort] != 0xFF) {
            x2_saveUiState = 100;
        }
        break;
    case 20:
        if (mcPortResult[x2_savePort] != 0xFF) {
            saveUiOptionItem[0].flag = 0;
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(558));
            x2_saveCardBusy = 0;
            result = 2;
        }
        break;
    default:
        if (x2_saveUiState >= 130) {
            x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
            x2_saveSlotFromData(x2_saveSlotIndex, (unsigned char *)&x2_SaveData);
            saveSlotTable[x2_saveSlotIndex].state = SAVE_SLOT_LOADED;
            x2_saveUiSetMode(2);
            saveUiOptionItem[0].flag = 0;
            x2_saveCardBusy = 0;
            x2_saveProgressFrame = 0;
            x2_saveProgressTotal = 0;
        } else {
            x2_saveUiState = x2_saveUiState + 1;
        }
        break;
    }
    return result;
}

int x2_saveUiPollButtons(void) {
    x2_saveMessageState = 1;
    if ((x2_padCirclePressedAlone() != 0) || (x2_padCrossPressedAlone() != 0)) {
        x2_saveMessageState = 0;
        x2_saveUiSetMode(0);
    }
    return 0;
}

enum {
    SAVE_JPEG_FALLBACK_QUALITY = 10,
};

/* The picture area the thumbnail is drawn into and read from: base 0x3800, width 8 (512 pixels). */
#define SAVE_THUMBNAIL_AREA_BASE 0x3800
#define SAVE_THUMBNAIL_AREA_WIDTH 8
#define SAVE_THUMBNAIL_WIDTH 88
#define SAVE_THUMBNAIL_HEIGHT 77

/* The frame read back for the reduced copy, and the reduced copy, which stays registered as the area the encoder
 * reads. */
#define SAVE_FRAME_WIDTH 512
#define SAVE_FRAME_HEIGHT 448
static unsigned char saveThumbnailFrame[SAVE_FRAME_WIDTH * SAVE_FRAME_HEIGHT * 4];
static unsigned char saveThumbnailCopy[SAVE_THUMBNAIL_WIDTH * SAVE_THUMBNAIL_HEIGHT * 4];

/* The texel of the frame at (x, y), clamped to its edges. */
static const unsigned char *save_frame_texel(int x, int y) {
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
 * SAVE_THUMBNAIL_AREA_BASE that the encoder reads (x2_picture_area_set).
 *
 * The original drew the draw buffer (drawBufferBase) as one sprite with bilinear filtering from (-0.5, -0.5625) to
 * (87.5, 76.4375) with texels (0, 0) to (512, 448), so the width x height rectangle at the origin of that area held
 * the 512 x 448 frame reduced. The reduction is computed here from the last finished frame with the same filter: each
 * pixel is the bilinear mix of the four texels around the place the sprite's texture fell at its centre. An unreadable
 * frame gives a black thumbnail.
 */
static void save_thumbnail_emit_copy(unsigned int drawBufferBase, int width, int height) {
    int x;
    int y;
    int channel;

    memset(saveThumbnailCopy, 0, sizeof(saveThumbnailCopy));
    if (width == SAVE_THUMBNAIL_WIDTH && height == SAVE_THUMBNAIL_HEIGHT &&
        x2_picture_read((int)drawBufferBase << 5, 0, 0, SAVE_FRAME_WIDTH, SAVE_FRAME_HEIGHT, saveThumbnailFrame) == 0) {
        for (y = 0; y < SAVE_THUMBNAIL_HEIGHT; y++) {
            /* The texel position at the pixel's sample point, less half a texel to the texel centres. */
            float v = (y + 0.5625f) * SAVE_FRAME_HEIGHT / (float)SAVE_THUMBNAIL_HEIGHT - 0.5f;
            int v0 = (int)(v + 1.0f) - 1;
            float fv = v - (float)v0;

            for (x = 0; x < SAVE_THUMBNAIL_WIDTH; x++) {
                float u = (x + 0.5f) * SAVE_FRAME_WIDTH / (float)SAVE_THUMBNAIL_WIDTH - 0.5f;
                int u0 = (int)(u + 1.0f) - 1;
                float fu = u - (float)u0;
                const unsigned char *a = save_frame_texel(u0, v0);
                const unsigned char *b = save_frame_texel(u0 + 1, v0);
                const unsigned char *c = save_frame_texel(u0, v0 + 1);
                const unsigned char *d = save_frame_texel(u0 + 1, v0 + 1);

                for (channel = 0; channel < 4; channel++) {
                    float top = a[channel] + (b[channel] - a[channel]) * fu;
                    float bottom = c[channel] + (d[channel] - c[channel]) * fu;

                    saveThumbnailCopy[(y * SAVE_THUMBNAIL_WIDTH + x) * 4 + channel] =
                        (unsigned char)zgs_console_to_uint(top + (bottom - top) * fv + 0.5f);
                }
            }
        }
    }
    x2_picture_area_set(SAVE_THUMBNAIL_AREA_BASE, saveThumbnailCopy, SAVE_THUMBNAIL_WIDTH, SAVE_THUMBNAIL_HEIGHT);
}

/* Encodes the already-copied 88x77 thumbnail at SAVE_THUMBNAIL_AREA_BASE into output_buffer. */
static unsigned int save_thumbnail_encode_from_copy(int quality, void *output_buffer) {
    JpegEncodeRequest params;

    memset(&params, 0, sizeof(params));
    params.outputBuffer = output_buffer;
    params.bufferBase = SAVE_THUMBNAIL_AREA_BASE;
    params.bufferWidth = SAVE_THUMBNAIL_AREA_WIDTH;
    params.width = SAVE_THUMBNAIL_WIDTH;
    params.height = SAVE_THUMBNAIL_HEIGHT;
    params.x = 0;
    params.y = 0;
    if (quality <= 0) {
        params.luminanceQuality = SAVE_JPEG_FALLBACK_QUALITY;
        params.chrominanceQuality = SAVE_JPEG_FALLBACK_QUALITY;
    } else {
        params.luminanceQuality = quality;
        params.chrominanceQuality = quality;
    }
    params.samplingMode = JPEG_SAMPLING_444;
    x2_xglJpegEncode(&params);
    return params.outputSize;
}

/* Captures the framebuffer once and retries JPEG encoding at decreasing qualities until it fits. */
static void save_thumbnail_capture_and_encode(void *output_buffer) {
    int jpegQuality = 100;
    int encodedSize;

    save_thumbnail_emit_copy(x2_sRender.draw_buffer_base, SAVE_THUMBNAIL_WIDTH, SAVE_THUMBNAIL_HEIGHT);
    do {
        encodedSize = (int)save_thumbnail_encode_from_copy(jpegQuality, output_buffer);
        jpegQuality -= 25;
    } while (encodedSize >= 0x1001);
}

/* Encodes an 88x77 thumbnail of the frame into output_buffer with luma and chroma quality from quality (the
 * fallback when it is not positive) and 4:4:4 sampling. Returns the encoded size. */
unsigned int x2_saveThumbnailEncode(int quality, void *output_buffer) {
    save_thumbnail_emit_copy(x2_sRender.draw_buffer_base, SAVE_THUMBNAIL_WIDTH, SAVE_THUMBNAIL_HEIGHT);
    return save_thumbnail_encode_from_copy(quality, output_buffer);
}

/*
 * PORT: the automatic save (port/x2_autosave.c). Writes into image the save image that the save screen would write if
 * a save point opened it here: a thumbnail of the last picture, encoded as the screen encodes it, and saveWriteImage's
 * copy of the game's state. The live image (which holds the flags while the game runs) and the progress record's map
 * flag are put back as they were, so that the game goes on as if nothing had happened.
 *
 * Where the party stands is kept as the game's own way to enter a place at the party's stored position: the entry key
 * -2 (gameWork.entryKey) with the position in the party record. A load of the image (x2_saveReadImage,
 * x2_saveReadGameWork) then puts the party where it stood (game_data.c), where the game's own saves put it at the save
 * point of the place.
 */
/* PORT: a save made away from a save point (the automatic save, saves.save_anywhere): the image enters its place at
 * the party's stored position, the entry key -2 of gameWork.entryKey with the position in the party record, so that a
 * load of it puts the party where it stood (game_data.c). The checksum is made again. */
int x2_saveKeepPosition;

/* PORT: the load screen opened over a running field (the debug tools). The original opens it from the title only,
 * where no place is loaded, and gives it the game's resource area for its files. Over a field that area holds the
 * player models and the block table still names them, so the screen takes free memory as the save screen does. */
int x2_loadOverField;

static void save_image_keep_position(struct x2_SaveData *save) {
    const float *position = x2_uwamonoRecords[x2_uwamonoCurrentIndex].positionCoords;
    long long sum;

    ((GameWork *)(unsigned char *)&save->game)->entryKey = -2;
    save->party.position[0].coords[0] = position[0];
    save->party.position[0].coords[1] = position[1];
    save->party.position[1].coords[0] = position[2];
    x2_saveChecksum(save, &sum);
    save->checksum = sum;
}

void x2_saveAutosaveBuild(unsigned char *image) {
    static unsigned char live[SAVE_IMAGE_SIZE];
    static unsigned char thumbnail[SAVE_SLOT_THUMBNAIL_BYTES];
    const int mapFlag = x2_ptState.progress->mapFlag;

    memcpy(live, &x2_SaveData, SAVE_IMAGE_SIZE);
    memset(thumbnail, 0, sizeof(thumbnail));
    save_thumbnail_capture_and_encode(thumbnail);
    zgs_save_picture_take(x2_save_picture_game(), thumbnail);
    x2_SaveData.thumbnail = *(SaveThumbnail *)thumbnail;
    x2_saveWriteImage();
    memcpy(image, &x2_SaveData, SAVE_IMAGE_SIZE);
    memcpy(&x2_SaveData, live, SAVE_IMAGE_SIZE);
    x2_ptState.progress->mapFlag = mapFlag;
    save_image_keep_position((struct x2_SaveData *)image);
}

/* PORT: pre-captured field thumbnail and sharper picture taken at main-menu entry so opening the save screen
 * directly from the menu's Save card never flashes the field and still saves a clean field screenshot. */
static unsigned char preCaptureThumb[SAVE_SLOT_THUMBNAIL_BYTES];
static int preCaptureValid;
static int saveFromMenu;

void x2_savePreCaptureFieldThumbnail(void) {
    memset(preCaptureThumb, 0, sizeof(preCaptureThumb));
    save_thumbnail_capture_and_encode(preCaptureThumb);
    zgs_save_picture_take(x2_save_picture_game(), preCaptureThumb);
    preCaptureValid = 1;
}

void x2_saveDiscardPreCapture(void) {
    preCaptureValid = 0;
    zgs_save_picture_release(x2_save_picture_game());
}

void x2_saveSetFromMenu(int from_menu) {
    saveFromMenu = from_menu ? 1 : 0;
}

extern int (*x2_saveUiUpdateTable[])(void);
const char x2_cardDataFileName[16] = "carddata.bin";
const char x2_saveTextTxdPath[24] = "yosikawa\\Location.txd";

int x2_MenuFileMain(int entryMode) {
    unsigned char mode;
    int handlerResult;
    int (*handler)(void);
    int i;
    int fromMenu;

    mode = entryMode & 0xFF;
    handlerResult = 0;
    fromMenu = 0;
    if (mode == 0) {
        XglRenderState *frame = &x2_sRender;

        fromMenu = saveFromMenu;
        saveFromMenu = 0;
        if (frame->fade_update_callback != 0) {
            if (fromMenu) {
                x2_saveDiscardPreCapture();
            }
            return 1;
        }
        if (!fromMenu) {
            x2_XenoActorDoit();
            x2_XenoActorDisp();
            /* PORT: the picture that the screen takes shows the field's whole logic frame (x2_xglSleepFinish). */
            x2_pxyFrameSettingsKeep();
            x2_xglSleepFinish(x2_GameFieldDrawAgain);
            x2_grCopyFrame(frame->vram.work_buffer_base, frame->draw_buffer_base);
            x2_pxySkipOverlayDraw();
        }
    }

    x2_gameWork.control |= 0x04000000;
    x2_ClearEnv.value.color_r = 0;
    x2_ClearEnv.value.color_g = 0;
    x2_ClearEnv.value.color_b = 0;
    x2_ClearEnv.value.color_a = 0;
    x2_xglRenderClearFrame();
    if (mode != 0 && !x2_loadOverField) {
        x2_xglCdArenaOpen(x2_GameResourceArea(), 0x200000);
    } else {
        x2_xglCdArenaOpen(0, 0x200000);
    }
    x2_xglCdBufferAlloc(0x40800);
    saveScanBuffer = x2_xglCdSectorAlloc(0x7160);
    saveSlotTable = x2_xglCdSectorAlloc(SAVE_SLOT_TABLE_BYTES);
    memset(saveSlotTable, 0, SAVE_SLOT_TABLE_BYTES);
    cardDataBuffer = x2_xglCdSectorAlloc(0x42000);
    saveThumbnailBuffer = x2_xglCdSectorAlloc(SAVE_SLOT_THUMBNAIL_BYTES);
    saveTextTable = x2_xglCdSectorAlloc(0x800);
    if (mode >= 2) {
        mode = 1;
    }
    if (mode == 0 && x2_gameWork.mapId == 0x1B91) {
        x2_saveOptionPromptFlag = 1;
    } else {
        x2_saveOptionPromptFlag = 0;
    }
    x2_saveUiInit(mode);
    if (mode == 0) {
        x2_seVoiceStartDefault(0x2000001);
    }
    x2_fontObjLoadTexture(0);
    x2_fontObjLoadTexture(3);
    x2_bgLayerLoadAll();
    if (mode == 0) {
        if (fromMenu && preCaptureValid) {
            memcpy(saveThumbnailBuffer, preCaptureThumb, SAVE_SLOT_THUMBNAIL_BYTES);
            preCaptureValid = 0;
        } else {
            preCaptureValid = 0;
            memset(saveThumbnailBuffer, 0, SAVE_SLOT_THUMBNAIL_BYTES);
            save_thumbnail_capture_and_encode(saveThumbnailBuffer);
            /* PORT: the sharper picture of the same frame, written beside the image that holds this thumbnail
             * (engine/zgs_save_picture.h). */
            zgs_save_picture_take(x2_save_picture_game(), saveThumbnailBuffer);
        }
    }
    if (mode == 0) {
        if (fromMenu) {
            while (x2_xglCdGetServicePending() != 0) {
                x2_xglRenderClearFrame();
                x2_xglTickAdvance();
                x2_xglSleep();
            }
        } else {
            do {
                /* The original waited for the vertical blank here first; the frame is paced by xglSleep.
                 * PORT: the darkening steps are shown on their way between two logic frames. */
                x2_grDarkenFrameBegin();
                x2_grFillFrame();
                x2_grCopyFrame(x2_sRender.display_buffer_base, x2_sRender.vram.work_buffer_base);
                x2_xglTickAdvance();
                x2_StepLoopFrameEnd();
            } while (x2_xglCdGetServicePending() != 0);
            x2_grDarkenLoopFinish();
        }
    }

    x2_xglTickAdvance();
    x2_xglSleep();
    x2_xglTickAdvance();
    x2_xglSleep();
    if (x2_release_is_japanese()) {
        static const char *const jpCardDataFiles[11] = {
            "yajima\\mc\\clear.bin",  "yajima\\mc\\chaos.bin", "yajima\\mc\\kosmos.bin", "yajima\\mc\\shion.bin",
            "yajima\\mc\\jin.bin",    "yajima\\mc\\ziggy.bin", "yajima\\mc\\momo.bin",   "yajima\\mc\\jr.bin",
            "yajima\\mc\\r02.bin",    "yajima\\mc\\r05.bin",   "yajima\\mc\\r03.bin",
        };
        int iconIndex = 7;

        if (x2_gameWork.mapId == 0x1B91) {
            iconIndex = 0;
        } else if (x2_ptState.splitMode != 0) {
            PartyMember *leader = x2_ptState.slots[PARTY_FRONT_SLOTS + x2_ptState.backIndex];
            if (leader != 0) {
                iconIndex = leader->id - 3;
            }
        } else {
            PartyMember *leader = x2_ptState.slots[x2_ptState.frontIndex];
            if (leader != 0) {
                iconIndex = leader->id;
            }
        }
        if (iconIndex < 0 || iconIndex >= 11) {
            iconIndex = 7;
        }
        x2_xglCdReadFile(jpCardDataFiles[iconIndex], cardDataBuffer, 1, CD_NOTIFY_CURRENT);
    } else {
        x2_xglCdReadFile(x2_cardDataFileName, cardDataBuffer, 1, CD_NOTIFY_CURRENT);
    }
    x2_xglCdReadFile(x2_saveTextTxdPath, saveTextTable, 1, CD_NOTIFY_CURRENT);
    x2_xglCdWaitIdle();
    x2_fontObjLoadTexture(6);
    x2_bgLayerCameraSetup();
    x2_pxyTickScaleDoubleOverride(1);
    while (x2_xglCdServiceIfPending() != 0) {
        save_mc_status_store(x2_xglMcMain());
        x2_pxyRequestOverlayPass();
        x2_XenoActorSetFlagAll(2);
        x2_bgLayerClearFlags(0);
        x2_bgLayerClearFlags(1);
        x2_bgLayerClearFlags(2);
        x2_XenoActorDoit();
        x2_XenoActorDisp();
        x2_xglTickAdvance();
        x2_xglSleep();
    }
    for (;;) {
        /* PORT: a frame without the start of a logic frame draws the screen again (main/step_loop.h). */
        if (!x2_StepLoopFrameBegin()) {
            x2_StepLoopDrawRun(x2_saveScreenDrawCallback);
            continue;
        }
        save_mc_status_store(x2_xglMcMain());
        if (handlerResult != 0) {
            break;
        }
        handler = x2_saveUiUpdateTable[x2_saveUiMode];
        if (handler != 0) {
            handlerResult = handler();
        }
        x2_XenoActorSetFlagAll(2);
        x2_bgLayerClearAllFlags();
        x2_xglCallbackQueueAdd(x2_saveScreenDrawCallback);
        x2_XenoActorDoit();
        x2_XenoActorDisp();
        x2_xglTickAdvance();
        x2_StepLoopShownForPicture();
        x2_StepLoopFrameEnd();
    }
    x2_StepLoopLeave();
    /* PORT: the sharper pictures of the slots and the one taken for this screen's save,
     * and the decoded thumbnail images in x2_picture_image. */
    zgs_save_picture_release(x2_save_picture_game());
    if (saveSlotTable != 0) {
        for (i = 0; i < SAVE_SLOT_COUNT; i++) {
            x2_picture_release(saveSlotTable[i].thumbnail);
        }
    }
    x2_picture_release(saveAutoRecord.thumbnail);

    x2_bgLayerResetState();
    x2_bgLayerRelease();
    x2_xglCdBufferClear();
    x2_xglCdArenaClose();
    if ((x2_gameWork.control & 0x10000000) == 0) {
        x2_grCopyFrame(x2_sRender.vram.work_buffer_base, x2_sRender.draw_buffer_base);
        for (i = 0; i < 16; i++) {
            /* The original waited for the vertical blank here first; the frame is paced by xglSleep.
             * PORT: the darkening steps are shown on their way between two logic frames. */
            x2_grDarkenFrameBegin();
            x2_grFillFrame();
            x2_grCopyFrame(x2_sRender.display_buffer_base, x2_sRender.vram.work_buffer_base);
            x2_xglTickAdvance();
            x2_StepLoopFrameEnd();
        }
        x2_grDarkenLoopFinish();
        x2_xglTickAdvance();
        x2_xglSleep();
        x2_xglTickAdvance();
        x2_xglSleep();
        x2_xglSleep();
        x2_fadeReset();
        x2_fadeStartIn(0x1E);
    }
    x2_gameWork.control &= 0xFBFFFFFF;
    x2_xglPadSetRepeat(0, PAD_L1 | PAD_R1 | PAD_UP | PAD_DOWN | PAD_LEFT | PAD_RIGHT, 8, 1);
    x2_pxyTickScaleDoubleOverride(0);
    if (mode != 0) {
        if (handlerResult == 1) {
            return 0;
        }
    }
    return 1;
}

void x2_configScreenStateReset(void) {
    saveTextMaxima[0] =
        (mcPortResult[0] = 0, configNoticePending = 0, configCardNoticeResults[0] = 0, configNoticeShown = 0);
    configCardNoticeTimer = 0;
    do {
        mcPortResult[1] = 0;
        configState = CONFIG_STATE_BROWSE;
    } while (0);
    do {
        configCardNoticeResults[1] = 0;
        configCursor = 0;
    } while (0);
    do {
        saveTextMaxima[5] = 0;
        saveTextMaxima[4] = 0;
        saveTextMaxima[3] = 0;
        saveTextMaxima[2] = 0;
    } while (0);
    saveTextMaxima[1] = 0;
    configOldDataKind = 0;
    configFadeStep = 0;
}

const char x2_configZoomText[24] = "$zoom13;";

/* JP: メインメニュー / ロボメニュー / セーブ（Ｒ２でロード / てくすちゃ / バトルウィン / バトル選択 / アナライズ
 * EN: Main menu / Robot menu / Save (R2 to load / Texture / Battle win(dow) / Battle select / Analyze */
const char x2_testUiItemNameText[120] = "\xa5"
                                     "\xe1"
                                     "\xa5"
                                     "\xa4"
                                     "\xa5"
                                     "\xf3"
                                     "\xa5"
                                     "\xe1"
                                     "\xa5"
                                     "\xcb"
                                     "\xa5"
                                     "\xe5"
                                     "\xa1"
                                     "\xbc"
                                     "\x00"
                                     "\x00"
                                     "\xa5"
                                     "\xed"
                                     "\xa5"
                                     "\xdc"
                                     "\xa5"
                                     "\xe1"
                                     "\xa5"
                                     "\xcb"
                                     "\xa5"
                                     "\xe5"
                                     "\xa1"
                                     "\xbc"
                                     "\x00"
                                     "\x00"
                                     "\x00"
                                     "\x00"
                                     "\xa5"
                                     "\xbb"
                                     "\xa1"
                                     "\xbc"
                                     "\xa5"
                                     "\xd6"
                                     "\xa1"
                                     "\xca"
                                     "\xa3"
                                     "\xd2"
                                     "\xa3"
                                     "\xb2"
                                     "\xa4"
                                     "\xc7"
                                     "\xa5"
                                     "\xed"
                                     "\xa1"
                                     "\xbc"
                                     "\xa5"
                                     "\xc9"
                                     "\x00"
                                     "\x00"
                                     "\x00"
                                     "\x00"
                                     "\xa4"
                                     "\xc6"
                                     "\xa4"
                                     "\xaf"
                                     "\xa4"
                                     "\xb9"
                                     "\xa4"
                                     "\xc1"
                                     "\xa4"
                                     "\xe3"
                                     "\x00"
                                     "\x00"
                                     "\x00"
                                     "\x00"
                                     "\x00"
                                     "\x00"
                                     "\xa5"
                                     "\xd0"
                                     "\xa5"
                                     "\xc8"
                                     "\xa5"
                                     "\xeb"
                                     "\xa5"
                                     "\xa6"
                                     "\xa5"
                                     "\xa3"
                                     "\xa5"
                                     "\xf3"
                                     "\x00"
                                     "\x00"
                                     "\x00"
                                     "\x00"
                                     "\xa5"
                                     "\xd0"
                                     "\xa5"
                                     "\xc8"
                                     "\xa5"
                                     "\xeb"
                                     "\xc1"
                                     "\xaa"
                                     "\xc2"
                                     "\xf2"
                                     "\x00"
                                     "\x00"
                                     "\x00"
                                     "\x00"
                                     "\x00"
                                     "\x00"
                                     "\xa5"
                                     "\xa2"
                                     "\xa5"
                                     "\xca"
                                     "\xa5"
                                     "\xe9"
                                     "\xa5"
                                     "\xa4"
                                     "\xa5"
                                     "\xba"
                                     "";

void x2_configScreenDraw(void) {
    int y;

    x2_fontObjResetAndBuild();
    x2_fontObjSetOpacity(0x80 - configFadeStep);
    x2_panelDrawNineSlice(x2_menuPanelFrame, 0x20, 0x62, 0x1C0, 0xC4);
    x2_menuDrawShortOutlineFrame(0x24, 0x66, 0x1B8, 0xBC);
    x2_fontObjSetOpacity(configFadeStep);
    x2_panelDrawNineSlice(x2_menuPanelFrame, 0x51, 0x96, 0x15E, 0x4C);
    x2_menuDrawTitledFrame(0x55, 0x9B, 0x156, 0x42, x2_text(X2_TEXT_MAIN_CONFIG_SCREEN_TITLE_TEXT));
    /* PORT: the bar of the help text crosses the picture: from edge to edge of a wider picture. */
    x2_frame_anchor_set(ZR_ANCHOR_SPAN);
    x2_menuDrawScrollFrame(4);
    x2_frame_anchor_set(ZR_ANCHOR_CENTRE);
    x2_fontObjResetOpacity();
    x2_textDrawSegment(0, 0, x2_text(X2_TEXT_MAIN_CONFIG_STYLE_TEXT), 0);
    x2_textDrawSegment(0, 0, x2_configZoomText, 0);
    switch (configState) {
    case CONFIG_STATE_BROWSE:
        x2_textDrawLines(0x40, 0x76, x2_menuMainTxdEntry(0xCE), 0);
        y = x2_textDrawLines(0x40, -1, x2_menuMainTxdEntry(0xCF), 0) + 0x14;
        x2_textDrawSegment(0xA8, y, x2_menuMainTxdEntry(0x208), configCursor == 0);
        x2_textDrawSegment(0x128, y, x2_menuMainTxdEntry(0x209), configCursor == 1);
        return;
    case CONFIG_STATE_CARD_NOTICE:
        x2_textDrawLines(0x40, 0x76, x2_menuMainTxdEntry(configCardNoticeResults[0] == 2 ? 0xDD : 0xDC), 0);
        x2_textDrawLines(0x40, -1, x2_menuMainTxdEntry(configCardNoticeResults[1] == 2 ? 0xDF : 0xDE), 0);
        return;
    case CONFIG_STATE_CARD_A_WAIT:
    case CONFIG_STATE_CARD_B_WAIT:
        x2_textDrawLines(0x40, 0x76, x2_menuMainTxdEntry(0xDA), 0);
        x2_textDrawLines(0x40, -1, x2_menuMainTxdEntry(0xDB), 0);
        return;
    case CONFIG_STATE_NOTICE_DONE: x2_textDrawLines(0x40, 0x76, x2_menuMainTxdEntry(0x22F), 0); return;
    case 11: x2_textDrawLines(0x40, 0x76, x2_menuMainTxdEntry(0xD1), 0); return;
    case 18:
        x2_textDrawLines(0x40, 0x75, x2_menuMainTxdEntry(0xC9), 0);
        x2_textDrawLines(0x40, -1, x2_menuMainTxdEntry(0xE0), 0);
        x2_textDrawLines(0x40, -1, x2_menuMainTxdEntry(0xE1), 0);
        return;
    case 17:
        x2_textDrawLines(0x40, 0x76, x2_menuMainTxdEntry(0xCB), 0);
        x2_textDrawLines(0x40, -1, x2_menuMainTxdEntry(0xE0), 0);
        x2_textDrawLines(0x40, -1, x2_menuMainTxdEntry(0xE1), 0);
        return;
    case 15:
        x2_textDrawLines(0x40, 0x76, x2_menuMainTxdEntry(0xD7), 0);
        x2_textDrawLines(0x40, -1, x2_menuMainTxdEntry(0xD3), 0);
        x2_textDrawLines(0x40, -1, x2_menuMainTxdEntry(0xD4), 0);
        return;
    case 16:
        x2_textDrawLines(0x40, 0x76, x2_menuMainTxdEntry(0xD3), 0);
        x2_textDrawLines(0x40, -1, x2_menuMainTxdEntry(0xD5), 0);
        return;
    case CONFIG_STATE_CARD_ERROR:
        x2_saveMessageSetChoice(x2_menuMainTxdEntry(0x22F), x2_savePort);
        x2_textDrawLines(0x40, 0x76, x2_menuMainTxdEntry(0x22F), 0);
        return;
    case CONFIG_STATE_ITEM:
        x2_saveOptionItemDraw(saveUiOptionItem, 0xA5, 0x100);
        /* fall through */
    case CONFIG_STATE_LIST:
        x2_textDrawSegment(0, 0, x2_configZoomText, 0);
        x2_textDrawSegment(0x69, 0xAC, x2_menuMainTxdEntry(0x15A), configCursor == 0);
        x2_textDrawSegment(0x69, 0xC0, x2_menuMainTxdEntry(0x158), configCursor == 1);
        x2_textDrawSegment(0x10D, 0xAC, x2_menuMainTxdEntry(x2_SaveData.caption_all != 0 ? 0x16E : 0x16D), configCursor == 0);
        x2_textDrawSegment(0x10D, 0xC0, x2_menuMainTxdEntry(x2_SaveData.soundMode + 0x165), configCursor == 1);
        /* PORT: the help text is laid out from the left end of its bar. */
        x2_frame_anchor_set(ZR_ANCHOR_LEFT);
        x2_msgRangeDrawRevealed(saveMessageRange, 0x18, 0x188);
        if (configState == CONFIG_STATE_LIST) {
            /* PORT: the button hints keep their distance to the right edge of a wider picture. */
            x2_frame_anchor_set(ZR_ANCHOR_RIGHT);
            x2_menuDrawKindIcon(0x188, 0x156, 3);
            x2_textDrawSegment(0x198, 0x156, x2_menuMainTxdEntry(0xE2), 0);
            x2_menuDrawKindIcon(0x188, 0x16A, 0);
            x2_textDrawSegment(0x198, 0x16A, x2_menuMainTxdEntry(0xE3), 0);
        }
        x2_frame_anchor_set(ZR_ANCHOR_CENTRE);
        break;
    default: break;
    }
}

void x2_oldDataMaximaRaise(unsigned char *entry) {
    unsigned char value;

    value = entry[1];
    if (saveTextMaxima[0] < value) {
        saveTextMaxima[0] = value;
    }
    value = entry[2];
    if (saveTextMaxima[1] < value) {
        saveTextMaxima[1] = value;
    }
    value = entry[3];
    if (saveTextMaxima[2] < value) {
        saveTextMaxima[2] = value;
    }
    value = entry[5];
    if (saveTextMaxima[3] < value) {
        saveTextMaxima[3] = value;
    }
    value = entry[6];
    if (saveTextMaxima[4] < value) {
        saveTextMaxima[4] = value;
    }
    if (saveTextMaxima[5] < entry[7]) {
        saveTextMaxima[5] = entry[7];
    }
}

int x2_configOldDataCallback(int slot, unsigned char *data) {
    unsigned char entryResult;

    switch (slot) {
    case -2:
        if (configState == 3) {
            if (mcPortResult[0] == 1 || mcPortResult[0] == 0xFF) {
                configState = CONFIG_STATE_CARD_B_START;
                break;
            }
        } else {
            if (mcPortResult[1] == 1 || mcPortResult[1] == 0xFF) {
                configState = CONFIG_STATE_RESOLVE;
                break;
            }
        }
        configNoticePending = 0;
        configState = CONFIG_STATE_CARD_ERROR;
        break;
    case -3:
        configNoticePending = 0;
        configState = CONFIG_STATE_NOTICE_DONE;
        break;
    case 0:
        if (data[0] == 1) {
            configNoticePending |= CONFIG_NOTICE_EP1 | CONFIG_NOTICE_FLAG | CONFIG_NOTICE_KINDS;
            x2_oldDataMaximaRaise(data);
            configOldDataKind = 2;
        }
        break;
    case 1:
        entryResult = data[0];
        if (entryResult == 1) {
            configNoticePending |= CONFIG_NOTICE_EP1RE | CONFIG_NOTICE_FLAG | CONFIG_NOTICE_KINDS;
            x2_oldDataMaximaRaise(data);
            configOldDataKind = entryResult;
        }
        break;
    case 2:
        if (data[0] == 1) {
            configNoticePending |= CONFIG_NOTICE_KIND_1;
        }
        if (data[0] == 2) {
            configNoticePending |= CONFIG_NOTICE_KIND_2;
        }
        if (data[1] == 0x7F) {
            configNoticePending |= CONFIG_NOTICE_FLAG;
        }
        break;
    }
    return 0;
}

/* One step of the new game configuration screen (configScreenRun): the state byte configState selects the step and
 * returns 1 only after the cross/circle-with-zero path of the option item. */
int x2_configScreenUpdate(void) {
    int result;
    int cardResult;
    McRequestParam request;

    result = 0;
    switch ((signed char)configState) {
    case CONFIG_STATE_BROWSE:
        if (x2_padCirclePressedAlone() != 0) {
            if (configCursor != 0) {
                x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
                configState = CONFIG_STATE_OPEN_LIST;
                configCursor = 0;
                configNoticePending = 0;
            } else {
                configState = CONFIG_STATE_CHECK_CARDS;
                configNoticePending = 0;
                break;
            }
        } else if (x2_PadData[0].directionPressed & (PAD_LEFT | PAD_RIGHT)) {
            x2_seVoiceStartDefault(SAVE_SE_CURSOR);
            configCursor ^= 1;
        }
        break;
    case CONFIG_STATE_CHECK_CARDS:
        if (mcPortResult[0] == 1) {
            goto startCardCheck;
        }
        if (mcPortResult[1] != 1) {
            configCardNoticeResults[0] = mcPortResult[0];
            configCardNoticeResults[1] = mcPortResult[1];
            configState = CONFIG_STATE_CARD_NOTICE;
            configCardNoticeTimer = 0;
            x2_seVoiceStartDefault(SAVE_SE_DENY);
            break;
        }
        if (mcPortResult[0] == mcPortResult[1]) {
        startCardCheck: /* entered from the first test above and from the equal-results test; the original has the card
                           B start out of line after this block, and every goto-free form (nested if, merged condition,
                           early break) puts it inline before the block or drops the dead results-equal test */
        {
            x2_saveMessageSetChoice(x2_menuMainTxdEntry(559), 0);
            request.file = 0;
            request.data = saveScanBuffer;
            request.callback = x2_configOldDataCallback;
            x2_xglMcRequest(0, MC_REQ_CHECK_OLD, &request, saveCardRequestResult);
            x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
            x2_saveCardBusy = 1;
            configState = CONFIG_STATE_CARD_A_WAIT;
            x2_saveMessageSetChoice(x2_menuMainTxdEntry(218), 0);
            x2_saveMessageSetChoice(x2_menuMainTxdEntry(219), 0);
        }
        } else {
            configState = CONFIG_STATE_CARD_B_START;
            break;
        }
        break;
    case CONFIG_STATE_CARD_A_WAIT:
        cardResult = mcPortResult[0];
        if (cardResult != 1 && cardResult != 255) {
            configState = CONFIG_STATE_CARD_ERROR;
            configNoticePending = 0;
        }
        break;
    case CONFIG_STATE_CARD_B_WAIT:
        cardResult = mcPortResult[1];
        if (cardResult != 1 && cardResult != 255) {
            configState = CONFIG_STATE_CARD_ERROR;
            configNoticePending = 0;
        }
        break;
    case CONFIG_STATE_CARD_B_START:
        if (mcPortResult[1] == 255) {
            do {
                save_mc_status_store(x2_xglMcMain());
            } while (mcPortResult[1] == 255);
        }
        if ((signed char)configState != CONFIG_STATE_CARD_B_START) {
            break;
        }
        {
            int value;

            value = mcPortResult[1];
            if (value == 1) {
                McRequestParam request;

                x2_saveMessageSetChoice(x2_menuMainTxdEntry(559), 1);
                request.data = saveScanBuffer;
                request.callback = x2_configOldDataCallback;
                request.file = 0;
                x2_xglMcRequest(1, MC_REQ_CHECK_OLD, &request, saveCardRequestResult);
                x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
                x2_saveCardBusy = 1;
                configState = CONFIG_STATE_CARD_B_WAIT;
                x2_saveMessageSetChoice(x2_menuMainTxdEntry(218), 1);
                x2_saveMessageSetChoice(x2_menuMainTxdEntry(219), 1);
            } else {
                configState = CONFIG_STATE_RESOLVE;
            }
        }
        break;
    case CONFIG_STATE_NOTICE_DONE:
        x2_saveCardBusy = 0;
        if (x2_padCirclePressedAlone()) {
            x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
            configState = CONFIG_STATE_BROWSE;
        }
        break;
    case CONFIG_STATE_RESOLVE:
        x2_saveCardBusy = 0;
        configNoticeShown |= (signed char)configNoticePending & CONFIG_NOTICE_KINDS;
        configNoticePending = (signed char)configNoticePending & ~CONFIG_NOTICE_KINDS;
        if ((configNoticeShown & CONFIG_NOTICE_EP_SAVES) != 0 && (configNoticeShown & CONFIG_NOTICE_FLAG) != 0) {
            configState = CONFIG_STATE_OPEN_LIST;
            configCursor = 0;
            break;
        }
        if (((signed char)configNoticePending & CONFIG_NOTICE_EP_SAVES) != 0 &&
            (configNoticeShown & CONFIG_NOTICE_EP_SAVES) != 0 &&
            (((signed char)configNoticePending & CONFIG_NOTICE_FLAG) == 0 ||
             (configNoticeShown & CONFIG_NOTICE_FLAG) != 0)) {
            configState = 17;
            break;
        }
        if (((signed char)configNoticePending & CONFIG_NOTICE_FLAG) != 0 &&
            (configNoticeShown & CONFIG_NOTICE_FLAG) != 0 &&
            (((signed char)configNoticePending & CONFIG_NOTICE_EP_SAVES) == 0 ||
             (configNoticeShown & CONFIG_NOTICE_EP_SAVES) != 0)) {
            configState = 18;
            break;
        }
        /* fall through */
    case 19:
        configNoticePending = (signed char)configNoticePending & ~configNoticeShown;
        if (mcPortResult[1] == 255) {
            do {
                save_mc_status_store(x2_xglMcMain());
            } while (mcPortResult[1] == 255);
        }
        if ((signed char)configState == CONFIG_STATE_RESOLVE || (signed char)configState == 19) {
            if (((signed char)configNoticePending & CONFIG_NOTICE_EP_SAVES) != 0) {
                configNoticeShown |= (signed char)configNoticePending & CONFIG_NOTICE_EP_SAVES;
                configNoticePending = (signed char)configNoticePending & ~CONFIG_NOTICE_EP_SAVES;
                configState = 15;
            } else if (((signed char)configNoticePending & CONFIG_NOTICE_FLAG) != 0) {
                configNoticeShown |= (signed char)configNoticePending & CONFIG_NOTICE_FLAG;
                configNoticePending = (signed char)configNoticePending & ~CONFIG_NOTICE_FLAG;
                configState = 16;
            } else {
                if (mcPortResult[0] != 1 && mcPortResult[1] != 1) {
                    configState = CONFIG_STATE_NOTICE_DONE;
                } else {
                    configState = 11;
                }
            }
            x2_saveCardBusy = 0;
        }
        break;
    case 15:
    case 16:
        if (x2_padCirclePressedAlone() == 0) {
            break;
        }
        x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
        if ((signed char)(configNoticeShown & 7) >= 5) {
            configCursor = 0;
            configState = CONFIG_STATE_OPEN_LIST;
        } else {
            if (*(signed char *)&configNoticePending == 0) {
                configState = CONFIG_STATE_BROWSE;
            } else {
                configState = 19;
            }
        }
        break;
    case CONFIG_STATE_CARD_NOTICE:
    case 11:
    case CONFIG_STATE_CARD_ERROR:
    case 17:
    case 18:
        if (x2_padCirclePressedAlone()) {
            x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
            configState = CONFIG_STATE_BROWSE;
        }
        break;
    case CONFIG_STATE_OPEN_LIST: {
        int nextFade;

        nextFade = configFadeStep + 8;
        if ((signed char)nextFade < 0) {
            configFadeStep = -128;
            x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(382));
            configState = CONFIG_STATE_LIST;
            break;
        }
        configFadeStep = nextFade;
    } break;
    case CONFIG_STATE_CLOSE_LIST:
        configFadeStep = configFadeStep + 0xF8;
        if (configFadeStep == 0) {
            configCursor = 0;
            configState = CONFIG_STATE_BROWSE;
        }
        break;
    case CONFIG_STATE_LIST:
        if (x2_padCrossPressedAlone()) {
            x2_seVoiceStartDefault(SAVE_SE_DENY);
            configState = CONFIG_STATE_CLOSE_LIST;
            break;
        }
        if (x2_padCirclePressedAlone() != 0) {
            x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
            x2_saveItemInit(saveUiOptionItem, 0, x2_menuMainTxdEntry(214));
            configState = CONFIG_STATE_ITEM;
            break;
        }
        if (x2_PadData[0].directionPressed & (PAD_UP | PAD_DOWN)) {
            x2_seVoiceStartDefault(SAVE_SE_CURSOR);
            configCursor ^= 1;
            switch (configCursor) {
            case 0: x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(382)); break;
            case 1: x2_msgRangeSetText(saveMessageRange, x2_menuMainTxdEntry(380)); break;
            }
        } else if (x2_PadData[0].directionPressed & (PAD_LEFT | PAD_RIGHT)) {
            if (configCursor == 1) {
                x2_seVoiceStartDefault(SAVE_SE_CURSOR);
                /* PORT: omits Dolby Pro Logic II (PS2-only); switches between Mono (0) and Stereo (1). */
                x2_SaveData.soundMode = x2_SaveData.soundMode == 0 ? 1 : 0;
                x2_soundStereoSet(x2_SaveData.soundMode != 0);
            } else {
                {
                    signed char captionValues[2] = {0, x2_release_is_japanese() ? 1 : 2};
                    int i;

                    i = 0;
                    do {
                        if (captionValues[i] == x2_SaveData.caption_all) {
                            if (x2_PadData[0].directionPressed & PAD_LEFT) {
                                i--;
                            } else {
                                i++;
                            }
                            i += 2;
                            i %= 2;
                            x2_SaveData.caption_all = captionValues[i];
                            i = -1;
                            break;
                        }
                        i++;
                    } while (i < 2);
                    if (i == 2) {
                        x2_SaveData.caption_all = 0;
                    }
                }
                x2_seVoiceStartDefault(SAVE_SE_CURSOR);
            }
            /* PORT: the options are settings of the program (x2_options.h). */
            x2_saveDataStoreOptions();
        }
        break;
    case CONFIG_STATE_ITEM:
        if (x2_PadData[0].directionRepeated & PAD_UP) {
            x2_cursorBufferMoveBy(&saveUiOptionItem[0].sub, -1);
        }
        if (x2_PadData[0].directionRepeated & PAD_DOWN) {
            x2_cursorBufferMoveBy(&saveUiOptionItem[0].sub, 1);
        }
        if (x2_padCrossPressedAlone() != 0) {
            SaveItem *item;

            x2_seVoiceStartDefault(SAVE_SE_CANCEL);
            item = saveUiOptionItem;
            x2_saveOptionItemFadeOut(item);
            item->flag = 0;
            configState = CONFIG_STATE_LIST;
        } else if (x2_padCirclePressedAlone() != 0) {
            SaveItem *item;

            x2_seVoiceStartDefault(SAVE_SE_ACCEPT);
            item = saveUiOptionItem;
            if (x2_saveItemGetValue(item) == 0) {
                x2_saveOptionItemFadeOut(item);
                result = 1;
            } else {
                x2_saveOptionItemFadeOut(item);
                item->flag = 0;
                configState = CONFIG_STATE_LIST;
                break;
            }
            item->flag = 0;
        }
        break;
    default: break;
    }
funcEnd:
    return result;
}

/* Six bytes of saveTextMaxima copied to dst; returns the signed byte at configNoticeShown. */
signed char x2_oldDataMaximaCopy(SaveTextMaximaBytes *dst) {
    *dst = *(SaveTextMaximaBytes *)saveTextMaxima;
    return configNoticeShown;
}

static int configScreenOpen;

/* The achievement set reads the message of an earned swimsuit, which this screen prints in state 16. */
int x2_achSwimsuitShown(void) {
    return configScreenOpen && configState == 16;
}

void x2_configScreenRun(void) {
    int done;
    int countdown;
    done = 0;
    x2_gameWork.control |= 0x04000000;
    x2_ClearEnv.value.color_r = 0;
    x2_ClearEnv.value.color_g = 0;
    x2_ClearEnv.value.color_b = 0;
    x2_ClearEnv.value.color_a = 0;
    x2_xglRenderClearFrame();
    x2_xglCdArenaOpen(x2_GameResourceArea(), 0x200000);
    saveScanBuffer = x2_xglCdSectorAlloc(0x19000);
    configScreenOpen = 1;
    /* PORT: the options as the settings hold them now (x2_options.h), which the screen shows and changes. */
    x2_padApplySaveSettings();
    x2_configScreenStateReset();
    x2_fontObjLoadTexture(0);
    x2_fontObjLoadTexture(3);
    x2_bgLayerLoadAll();
    x2_xglCdWaitIdle();
    x2_fontObjLoadTexture(2);
    x2_bgLayerCameraSetup();
    x2_pxyTickScaleDoubleOverride(1);
    while (x2_xglCdServiceIfPending() != 0) {
        save_mc_status_store(x2_xglMcMain());
        x2_pxyRequestOverlayPass();
        x2_XenoActorSetFlagAll(2);
        x2_bgLayerClearFlags(0);
        x2_bgLayerClearFlags(1);
        x2_bgLayerClearFlags(2);
        x2_XenoActorDoit();
        x2_XenoActorDisp();
        x2_xglTickAdvance();
        x2_xglSleep();
    }
    x2_menuResetState(saveMessageRange);
    while (1) {
        /* PORT: a frame without the start of a logic frame draws the screen again (main/step_loop.h). */
        if (!x2_StepLoopFrameBegin()) {
            x2_StepLoopDrawRun(x2_configScreenDraw);
            continue;
        }
        save_mc_status_store(x2_xglMcMain());
        if ((x2_PadData[0].directionPressed & PAD_START) != 0 &&
            (x2_PadData[0].held & PAD_SOFT_RESET_HELD) == PAD_SOFT_RESET_HELD && x2_saveCardBusy == 0) {
            x2_gameWork.control |= 0x10000000;
            done = 1;
        }
        if (done != 0) {
            break;
        }
        done = x2_configScreenUpdate();
        x2_XenoActorSetFlagAll(2);
        x2_bgLayerClearAllFlags();
        x2_xglCallbackQueueAdd(x2_configScreenDraw);
        x2_XenoActorDoit();
        x2_XenoActorDisp();
        x2_xglTickAdvance();
        x2_StepLoopShownForPicture();
        x2_StepLoopFrameEnd();
    }
    x2_StepLoopLeave();
    x2_bgLayerResetState();
    x2_bgLayerRelease();
    x2_xglCdArenaClose();
    {
        if ((x2_gameWork.control & 0x10000000) == 0) {
            x2_grCopyFrame(x2_sRender.vram.work_buffer_base, x2_sRender.draw_buffer_base);
            countdown = 15;
            do {
                /* The original waited for the vertical blank here first; the frame is paced by xglSleep.
                 * PORT: the darkening steps are shown on their way between two logic frames. */
                x2_grDarkenFrameBegin();
                countdown = countdown - 1;
                x2_grFillFrame();
                x2_grCopyFrame(x2_sRender.display_buffer_base, x2_sRender.vram.work_buffer_base);
                x2_xglTickAdvance();
                x2_StepLoopFrameEnd();
            } while (countdown >= 0);
            x2_grDarkenLoopFinish();
            x2_xglTickAdvance();
            x2_xglSleep();
            x2_xglTickAdvance();
            x2_xglSleep();
            x2_xglSleep();
            x2_fadeReset();
            x2_fadeStartIn(30);
        }
    }
    x2_gameWork.control &= 0xFBFFFFFF;
    x2_xglPadSetRepeat(0, PAD_L1 | PAD_R1 | PAD_UP | PAD_DOWN | PAD_LEFT | PAD_RIGHT, 8, 1);
    x2_pxyTickScaleDoubleOverride(0);
    configScreenOpen = 0;
}

/* Save-screen flags and indexes (small data, read through $gp), in address order. */

/* Slot panel layouts of the save slot detail: the two panel texture-index tables. */
/* Save text index table: id, first and second text index of each entry (saveTextIndexTable, 0x3ECC30). */
SaveTextEntry x2_saveTextIndexTable[54] = {
    {1010, 1, 18},  {1070, 1, 19},  {1210, 2, 20},  {1250, 2, 21},  {1280, 2, 22},  {1520, 3, 23},  {2010, 4, 24},
    {2070, 5, 25},  {2110, 6, 26},  {2150, 6, 27},  {2170, 6, 28},  {2210, 79, 29}, {2250, 79, 30}, {2270, 79, 31},
    {2540, 7, 32},  {3030, 8, 33},  {3080, 8, 34},  {3130, 71, 35}, {3190, 71, 36}, {3410, 9, 37},  {3440, 9, 38},
    {3470, 9, 39},  {3480, 9, 40},  {3530, 9, 41},  {3540, 9, 42},  {4020, 10, 43}, {4310, 11, 44}, {4350, 11, 45},
    {4370, 11, 46}, {4610, 12, 47}, {4640, 12, 48}, {4650, 12, 49}, {4720, 12, 50}, {5040, 13, 51}, {5070, 13, 52},
    {5110, 13, 53}, {5170, 13, 54}, {5510, 14, 55}, {5540, 14, 56}, {5710, 15, 57}, {5730, 15, 58}, {5760, 15, 59},
    {5920, 16, 60}, {5950, 17, 61}, {7011, 62, 67}, {8070, 63, 68}, {7039, 64, 69}, {8060, 65, 70}, {7057, 66, 0},
    {1040, 1, 73},  {1910, 72, 74}, {1610, 78, 75}, {5310, 76, 77}, {0, 0, 0}};

int x2_saveSlotPanelIdleTable[10] = {606, 607, 608, 609, 538, 610, 611, 612, 613, 0};
int x2_saveSlotPanelSelectedTable[12] = {600, 601, 602, 537, 538, 539, 603, 604, 605, 0, 0, 0};

void (*x2_saveUiDrawTable[6])(void) = {x2_savePortSelectDraw, 0, 0, x2_saveUiOptionDraw, 0, 0};
unsigned char x2_saveScreenZoomText[16] = "$zoom12,13;";
int (*x2_saveUiUpdateTable[6])(void) = {x2_savePortSelectUpdate, 0, x2_saveSlotListUpdate, x2_saveSlotTransferUpdate,
                                     x2_saveUiPollButtons,    0};
/* Small data (.sdata) of the save screen, in address order. */
unsigned char x2_saveIsLoad = 0;
unsigned char x2_savePort = 0;
signed char x2_saveSlotIndex = 0;
unsigned char x2_saveUiMode = 0;
unsigned char x2_saveUiState = 0;
unsigned char x2_saveListScroll = 0;
unsigned char x2_saveCardBusy = 0;
int x2_saveCardFreeSpace = 0;
signed char x2_saveMessageState = 0;
signed char x2_saveOptionPromptFlag = 0;
signed char x2_saveModePendingFlag = 0;
int x2_saveProgressFrame = 0;
int x2_saveProgressTotal = 0;
unsigned char x2_saveLabelSeparatorText[4] = {0xa1, 0xa6, 0, 0};
unsigned char *x2_saveLabelSeparator = x2_saveLabelSeparatorText;
unsigned char x2_saveChoiceMarkSjisZero[8] = {0x82, 0x4f, 0, 0, 0, 0, 0, 0};
unsigned char x2_saveChoiceMarkEucZero[8] = {0xa3, 0xb0, 0, 0, 0, 0, 0, 0};
unsigned char x2_saveChoiceMarkHashText[8] = {0x23, 0x23, 0, 0, 0, 0, 0, 0};
unsigned char x2_saveChoiceDigitText[8] = {0x31, 0x32, 0, 0, 0, 0, 0, 0};
unsigned char x2_saveHeaderSeparatorText[8] = {0x20, 0x2f, 0x20, 0, 0, 0, 0, 0};
unsigned char x2_saveSlotLevelLabelText[8] = X2_TEXT_ARRAY(X2_TEXT_MAIN_SAVE_SLOT_LEVEL_LABEL_TEXT);
unsigned char x2_saveSlotTimeLabelText[8] = X2_TEXT_ARRAY(X2_TEXT_MAIN_SAVE_SLOT_TIME_LABEL_TEXT);
unsigned char x2_saveSlotTimeColonText[8] = {0x3a, 0, 0, 0, 0, 0, 0, 0};
unsigned char x2_saveSlotNoDataText[8] = X2_TEXT_ARRAY(X2_TEXT_MAIN_SAVE_SLOT_NO_DATA_TEXT);
int x2_saveMessageTimer = 0;

/* TEXT: cells of the tables of this file that x2_text_mount fills. */
static const X2TextCell x2_text_cells[] = {
    X2_TEXT_ARRAY_CELL(x2_saveSlotLevelLabelText, X2_TEXT_MAIN_SAVE_SLOT_LEVEL_LABEL_TEXT),
    X2_TEXT_ARRAY_CELL(x2_saveSlotTimeLabelText, X2_TEXT_MAIN_SAVE_SLOT_TIME_LABEL_TEXT),
    X2_TEXT_ARRAY_CELL(x2_saveSlotNoDataText, X2_TEXT_MAIN_SAVE_SLOT_NO_DATA_TEXT),
};
X2_TEXT_CELLS(x2_text_cells)
