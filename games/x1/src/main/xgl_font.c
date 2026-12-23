#include "main/xgl_thread.h"
#include "common.h"
#include "shared.h"
#include "main/xgl_cd.h"
#include "main/xgl_2.h"
#include "main/xgl_font.h"
#include "x1_files.h"
#include "x1_font.h"
#include "x1_frame.h"
#include "x1_window.h"
#include "zohar/zlog.h"
#include "zohar/zr.h"
#include "x1_buttons.h"
#include "x1_debug_text.h"
#include "x1_pick.h"
#include "x1_release.h"

/*
 * The font module: the print queue, the control codes and the drawing of glyphs.
 *
 * Game code prints during a frame. A print only copies its text, control codes included,
 * into a queue, behind a position. The render thread's step calls xglFontFlush once per
 * frame, which walks the queue bucket by bucket and draws every glyph.
 *
 * The original drew a glyph as a hardware sprite that sampled the font's upload blocks in
 * the console's texture memory through one of two palettes. The port draws the same sprite
 * through the render services, from the sheet images of the font's twin (x1_font.h), with
 * the draw state given in the original's terms. The game still reads the font file itself:
 * the proportional metrics come from its bytes.
 */

/* Number of buckets in the print queue. */
#define FONT_QUEUE_BUCKETS 16
/* The queue: the texts of one frame. The first bytes stay unused so that no record has
 * offset 0, which marks the end of a chain. The original kept its bucket table there. */
#define FONT_QUEUE_BYTES 0x2860
#define FONT_QUEUE_FIRST (FONT_QUEUE_BUCKETS * 4)
/* Bytes after the queue that are never written and so stay zero. A text that was cut off
 * because the queue was full ends inside them at the latest, whatever control code it was
 * cut in: the longest code is code 21 with a length byte of 255. */
#define FONT_QUEUE_GUARD 512
/* Room a record needs to be started: its link, the longest position command and an end. */
#define FONT_QUEUE_RECORD_MIN 12
/* Draw callbacks queued by xglFontPrintExtFunc in one frame. */
#define FONT_QUEUED_CALLS 512
/* Set in the callback number of control code 23 when it names a queued call, not a
 * registered function. */
#define FONT_EXT_QUEUED_CALL 0x800000u

/*
 * Control codes embedded in queued text. Bytes below 32 start a command whose number of
 * operand bytes xglFontGetSPcodeSize returns. The compact position codes 1..5 are the high
 * byte of an X (1..3) or Y (4..5) coordinate.
 */
typedef enum FontOpcode {
    FONT_OP_POS_X_0 = 1,
    FONT_OP_POS_X_1 = 2,
    FONT_OP_POS_X_2 = 3,
    FONT_OP_POS_Y_0 = 4,
    FONT_OP_POS_Y_1 = 5,
    FONT_OP_DEPTH = 6,
    FONT_OP_NOP = 7,
    FONT_OP_POSITION = 8,
    FONT_OP_TAB = 9,
    FONT_OP_NEWLINE = 10,
    FONT_OP_RESET = 11,
    FONT_OP_COLOR = 12,
    FONT_OP_EFFECT_MODE = 13,
    FONT_OP_EFFECT_PARAMS = 14,
    FONT_OP_BLEND = 15,
    FONT_OP_HEX_DIGITS = 16,
    FONT_OP_NUMBER = 17,
    FONT_OP_SCALE = 18,
    FONT_OP_EFFECT_PACKET = 19,
    FONT_OP_CONFIG = 21,
    FONT_OP_CALLBACK = 23,
    FONT_OP_COMPACT = 24,
    FONT_OP_STYLE = 25,
    FONT_OP_GLYPH = 27
} FontOpcode;

/* FONT_OP_CONFIG sub-commands. */
#define FONT_CONFIG_LINE_HEIGHT 1
#define FONT_CONFIG_DEFAULT_WIDTH 2
#define FONT_CONFIG_WRAP_WIDTH 3
#define FONT_CONFIG_PROPORTIONAL_MODE 4
#define FONT_CONFIG_HORIZONTAL_SHIFT 5

/* FONT_OP_EFFECT_MODE: how a glyph is drawn (cursor->effect). */
#define FONT_EFFECT_PLAIN 1
#define FONT_EFFECT_SHADOW 2  /* one copy at the effect offset in the effect colour */
#define FONT_EFFECT_OUTLINE 3 /* copies around the glyph up to the effect offset */
#define FONT_EFFECT_BOLD 4    /* copies one pixel to the right and below */

/* FONT_OP_STYLE argument bits, and the cursor flags they set. */
#define FONT_STYLE_PROPORTIONAL 1
#define FONT_STYLE_WIDE_ASCII 2
#define FONT_CURSOR_COMPACT 1 /* narrow 8-pixel kana and symbols */
#define FONT_CURSOR_PROPORTIONAL 2
#define FONT_CURSOR_WIDE_ASCII 4  /* ASCII drawn through the EUC glyphs */
#define FONT_CURSOR_RELOADED 0x40 /* set by xglFontReloadTexture */
#define FONT_CURSOR_STYLE_CLEAR (~(FONT_CURSOR_COMPACT | FONT_CURSOR_PROPORTIONAL | FONT_CURSOR_WIDE_ASCII) & 0xff)

/* FS.flags. */
#define FONT_STATE_ENABLED 1
#define FONT_STATE_DEBUG_PRINT 2
#define FONT_STATE_CLIP 8 /* skip glyphs that fall outside the drawing space of the original */

/* Coordinates above these use the extended position command. */
#define FONT_COMPACT_X_LIMIT 768
#define FONT_COMPACT_Y_LIMIT 512
/* The compact position codes store x + 0x100 and y + 0x400 as 16-bit values. */
#define FONT_POS_X_BIAS 0x100
#define FONT_POS_Y_BIAS 0x400
/* Where the 512 by 448 picture began in the drawing space of the original, which was 4096
 * units wide and high (2048 - 256, 2048 - 224). The clip test still works in that space. */
#define FONT_SCREEN_ORIGIN_X 0x700
#define FONT_SCREEN_ORIGIN_Y 0x720
#define FONT_CLIP_LIMIT 0xf000U
/* The original placed a glyph 8/16 of a pixel left of and 9/16 above its position, because
 * the hardware sampled a pixel at its whole coordinate. The render services sample a pixel
 * at its center, half a pixel further, so every coordinate handed to them gets this added. */
#define FONT_PIXEL_CENTER 8
/* Texture coordinate / size / draw-flag arguments of xglFontFlushSub. Coordinates are in
 * sixteenths of a pixel of the glyph sheet. */
#define FONT_ASCII_V_LOW 0x2f00
#define FONT_ASCII_V_HIGH 0x2f80
#define FONT_SYMBOL_V 0x2e80
#define FONT_GLYPH_8X8 0x808
#define FONT_DRAW_KANJI 3
#define FONT_DRAW_ASCII 0x13
#define FONT_DRAW_DOUBLE_SIZE 0x10
#define FONT_DRAW_ATTRIBUTE_MASK 15
/* The low two attribute bits are the glyph sheet. In the original bit 1 chose the upload
 * block and bit 0 the palette that showed the low or the high two bits of its pixels. */
#define FONT_DRAW_SHEET_MASK 3
/* PORT: a glyph of the Xbox button set (x1_buttons.h), drawn from its own image, which the
 * font module treats as one more sheet. */
#define FONT_DRAW_BUTTONS 0x100
/* PORT: proportional glyph drawn from a 20-texel cell (eligible for mod.toml font_margin). */
#define FONT_DRAW_PROPORTIONAL 0x200
#define FONT_BUTTON_SHEET 4
/* The longest text whose button names x1_buttons_text rewrites. A longer one is printed as it is. */
#define FONT_BUTTON_TEXT_BYTES 2048
/* Hex digit table: glyphs 0..15 are digits, then the minus sign and decimal point. 32 is blank. */
#define FONT_HEX_MINUS 16
#define FONT_HEX_POINT 17
#define FONT_HEX_BLANK 32
/* FontNumericCommand.radix value that selects a float. */
#define FONT_NUMERIC_FLOAT 0xff
/* Digits of a number command, with the end mark. */
#define FONT_NUMBER_DIGITS 32
/* Scale 16 is 1.0. */
#define FONT_SCALE_ONE 16
/* Neutral modulation colour, and the colour the cursor starts with. */
#define FONT_COLOR_NEUTRAL 0x80
#define FONT_COLOR_INITIAL 127
/* Alpha 0x80 is opaque. */
#define FONT_ALPHA_OPAQUE 0x80
/* The blend code of ordinary source-alpha blending, (Cs - Cd) * As + Cd. */
#define FONT_ALPHA_SOURCE_BLEND 0x44
/* The depth buffer has 24 bits. */
#define FONT_DEPTH_MASK 0xffffff
/* The picture of the debug mode. */
#define FONT_DEBUG_WIDTH 320
#define FONT_DEBUG_HEIGHT 224
/* IEEE single precision fields used by the %f printer. */
#define FONT_FLOAT_MANTISSA_MASK 0x7fffff
#define FONT_FLOAT_HIDDEN_BIT 0x800000
#define FONT_FLOAT_EXPONENT_SHIFT_BASE 150 /* bias 127 + 23 mantissa bits */
/* EUC-JP code points and rows. */
#define FONT_JIS_ROW_SIZE 94
#define EUC_FIRST 0xa1
#define EUC_ROW_SYMBOLS 0xa1
#define EUC_ROW_ALNUM 0xa3
#define EUC_ROW_HIRAGANA 0xa4
#define EUC_ROW_KATAKANA 0xa5
#define EUC_ROW_KANJI_LEVEL1 0xb0
#define EUC_ROW_KANJI_LEVEL2 0xd0
#define EUC_SPACE 0xa1a1
#define EUC_MIDDLE_DOT 0xa1a6
#define EUC_PROLONGED_SOUND 0xa1bc
#define EUC_MINUS 0xa1dd
/* The proportional glyphs of the Japanese font. */
#define JAPAN_PROPORTIONAL_SLOTS 96

/* The font file as the game loads it: two upload blocks of glyph pixels, each behind a
 * packet header, and the table of the proportional glyphs' inked columns. The port reads
 * only the table. The buffer is larger than the file, as in the original. */
#define FONT_IMAGE_BYTES 0x78800
#define FONT_IMAGE_WIDTHS 0x78040
#define FONT_WINDOW_IMAGE_BYTES 264192
/* Arguments a formatted debug print may have. */
#define FONT_PRINT_ARGUMENTS 31

struct FontState {
    unsigned char *font_image;
    void *window_image;
    unsigned short flags;
    unsigned char font_selection;
    unsigned char debug_mode;
    unsigned short line_height;
    unsigned short character_spacing; /* the wrap width, 0 for none */
    unsigned char default_width;
    /* The style bits (code 25) that xglFontGetStringWidth2 last read in a text it measured.
     * Cleared when the queue is reset. */
    unsigned char measure_style;
    unsigned char proportional_mode;
    unsigned char horizontal_shift;
    /* Offset in the queue where the next byte goes. */
    unsigned int queue_cursor;
    /* The queue ran full in this frame, and it was reported. */
    unsigned char queue_full;
};

typedef struct FontState FontState;

/*
 * One bucket of the print queue. first is the offset in the queue of the bucket's first
 * record, 0 while the bucket is empty. Each record starts with the 16-bit offset of the next
 * one, low byte first, 0 at the end. last_link is the offset of that field in the record
 * added last, which the next record fills in.
 */
typedef struct FontQueueSlot {
    unsigned short first;
    unsigned short last_link;
} FontQueueSlot;

/* A draw callback queued for this frame. */
typedef struct FontQueuedCall {
    FontExtFunc function;
    void *argument;
} FontQueuedCall;

struct FontExtCommand {
    unsigned char opcode;
    unsigned char function_high;
    unsigned char function_middle;
    unsigned char function_low;
    unsigned char argument_high;
    unsigned char argument_mid_high;
    unsigned char argument_mid_low;
    unsigned char argument_low;
    unsigned char terminator;
};

struct FontHexCommand {
    unsigned char opcode;
    unsigned char radix;
    unsigned char digits_minus_one;
    unsigned char value_high;
    unsigned char value_mid_high;
    unsigned char value_mid_low;
    unsigned char value_low;
    unsigned char terminator;
};

struct FontPositionCommand {
    unsigned char opcode;
    unsigned char flags;
    unsigned char x_high;
    unsigned char x_low;
    unsigned char y_high;
    unsigned char y_low;
    unsigned char color_high;
    unsigned char color_middle;
    unsigned char color_low;
};

struct FontCompactPositionCommand {
    unsigned char x_high;
    unsigned char x_low;
    unsigned char y_high;
    unsigned char y_low;
    unsigned char opcode;
    unsigned char color_high;
    unsigned char color_middle;
    unsigned char color_low;
};

struct FontNumericCommand {
    unsigned char opcode;
    unsigned char radix;
    unsigned char digits_minus_one;
    unsigned char value_high;
    unsigned char value_mid_high;
    unsigned char value_mid_low;
    unsigned char value_low;
};

struct FontLiteralHexCommand {
    unsigned char opcode;
    unsigned char digit_index;
    unsigned char value_high;
    unsigned char value_mid_high;
    unsigned char value_mid_low;
    unsigned char value_low;
};

struct FontRealDigits {
    signed char value[16];
};

extern unsigned char x1_spCodeParameterSizeTable[];
static signed char tbl_7[];
static signed char tbl_1_004DC2A8[4][2];
static const unsigned char kanaFontCodeTable[96];
static unsigned short ascii2eucJapan[96];
static unsigned int japanese_level2_glyph(unsigned int high, unsigned int low);
static int japanese_symbol_bounds(unsigned int high, unsigned int low, int *left, int *right);
static int japanese_check_proportional(unsigned char row, int column);
static unsigned int japanese_proportional_size(int code);

static void xglFontPrintSub(const FontPrintArgument *list);
static void xglFontPrintDirectCore(const char *text);
static void xglFontFlushSub(int u, int v, int size, int flags);
static void xglFontFlushCore(struct FontDrawCursor *x1_cursor, const unsigned char *text);

extern int x1_WindowTexLoad(unsigned char *buffer, unsigned int request);
unsigned char x1_xglFontLoad(int font_index, int load_flags);
unsigned char x1_xglFontLoadCallback(int font_index, CdCompletionCallback *notify);
int x1_xglFontGetKanjiClutUV(int code, int *clut);

static const char fontTexture0Path[16] = "data\\font0.tex";

static const char fontTexture1Path[16] = "data\\font1.tex";

/* The EUC-JP code of each ASCII character from 0x20 to 0x7F. */
static unsigned short ascii2euc[96] = {
    41377, 53685, 53698, 53733, 53929, 53734, 53928, 53696, 53707, 53708, 53684, 53758, 53690, 53757, 53689, 53716,
    41904, 41905, 41906, 41907, 41908, 41909, 41910, 41911, 41912, 41913, 53692, 53691, 53703, 53756, 53704, 53687,
    53677, 41921, 41922, 41923, 41924, 41925, 41926, 41927, 41928, 41929, 41930, 41931, 41932, 41933, 41934, 41935,
    41936, 41937, 41938, 41939, 41940, 41941, 41942, 41943, 41944, 41945, 41946, 53709, 53669, 53710, 53720, 53715,
    53722, 41953, 41954, 41955, 41956, 41957, 41958, 41959, 41960, 41961, 41962, 41963, 41964, 41965, 41966, 41967,
    41968, 41969, 41970, 41971, 41972, 41973, 41974, 41975, 41976, 41977, 41978, 53711, 53713, 53712, 53736, 41377};

/* Operand bytes of each control code. 255 marks a code whose length depends on its operands. */
static unsigned char spcode_0[32] = {0, 1, 1, 1, 1, 1,   3, 0, 255, 0, 0, 0, 3, 1, 5, 3,
                                     5, 6, 2, 2, 0, 255, 0, 7, 1,   1, 0, 1, 0, 0, 0, 0};

static signed char tbl_7[] = {-16, 10, 37};

static FontState FS;

static FontQueueSlot fontQueueSlots[FONT_QUEUE_BUCKETS];

static unsigned char fontPrintQueue[FONT_QUEUE_BYTES + FONT_QUEUE_GUARD];
/* The anchor that was current when the record at each offset was queued (x1_frame_anchor). */
static unsigned char fontRecordAnchor[FONT_QUEUE_BYTES + FONT_QUEUE_GUARD];

static FontQueuedCall fontQueuedCalls[FONT_QUEUED_CALLS];

static unsigned int fontQueuedCallCount;

/* The callbacks that control code 23 names by index, see xglFontRegisterExtFunc. */
static FontExtCodeFunc fontExtCodeFunctions[FONT_EXT_CODE_FUNCTIONS];

static int fontExtCodeFunctionCount;

/* Keep both font files resident in RAM so synchronous switches between font 0 and font 1
 * skip re-reading and decompressing ~492 KB on every menu/shop/U.M.N. close. */
static unsigned char FontImages[2][FONT_IMAGE_BYTES];
static ZfsSystem *FontImageFiles[2];

static unsigned char WindowImage[FONT_WINDOW_IMAGE_BYTES];

/* The draw cursor. The original built it at a fixed address of the fast memory area. */
static FontDrawCursor fontCursor;

/*
 * The draw state of the glyphs, in the terms of the render services. The original changed
 * it with small register packets as control codes came by. The port changes this copy and
 * hands it over before the next glyph: `changed` says that the frame does not have it yet,
 * `sheet` which glyph sheet is its texture.
 */
static struct {
    ZrState state;
    int changed;
    int sheet;
} fontDraw;

/*
 * The clip rectangle of the text, in pixels of the picture. The window toolkit and the end
 * credits set it from draw callbacks in the middle of the queue (x1_font_clip), where the
 * original wrote the hardware's clip register: the glyphs after the callback are cut by it
 * until the next one changes it. A flush starts without a clip.
 */
static struct {
    int enabled;
    int x, y, width, height;
} fontClip;

/*
 * The texture's region repeat that control code 19 sets (the CLAMP register of the original):
 * on each axis that has it, a texel position t of a glyph samples (t & mask) | fix of its
 * sheet. Control code 19 with zero operands, and every reset of the draw state, turn it off.
 */
static struct {
    int u_on, u_mask, u_fix;
    int v_on, v_mask, v_fix;
} fontRegion;

/* The random offsets that each control code 19 of a flush took, by its place in the flush. A
 * frame that starts no logic frame takes no random numbers and uses those of the last one. */
#define FONT_REGION_KEPT 512
static struct {
    int count;
    unsigned short u_fix[FONT_REGION_KEPT];
    unsigned short v_fix[FONT_REGION_KEPT];
} fontRegionKept;

static int font_log(void) {
    static int channel = -1;
    if (channel < 0)
        channel = zlog_channel("x1.font");
    return channel;
}

/* Sets the debug mode when `mode` is not negative. */
void x1_xglFontDebugMode(int mode) {
    if (mode >= 0) {
        FS.debug_mode = mode;
    }
}

/*
 * Returns the texture offset of the EUC-JP kanji `code` on its glyph sheet: the horizontal
 * offset in the low 16 bits and the vertical one above, both in sixteenths of a pixel. When
 * `clut` is not null, stores the number of the glyph sheet there. The original stored the
 * palette that selected the sheet. This function uses an older mapping of the codes than
 * the drawing does, and nothing calls it.
 */
int x1_xglFontGetKanjiClutUV(int code, int *clut) {
    unsigned short index = code;
    unsigned char column = index >> 8;
    unsigned char row = index;
    int first_range_or_texture_column;
    int second_range;

    first_range_or_texture_column = row < 0xad;
    second_range = row < EUC_ROW_KANJI_LEVEL1;
    index = (column + row * FONT_JIS_ROW_SIZE) - EUC_FIRST;
    if (first_range_or_texture_column) {
        index += 0xc4e2;
    } else if (second_range) {
        index += 0xc30c;
    } else {
        index += 0xc250;
    }
    column = index & 0x1f;
    row = index >> 5;
    first_range_or_texture_column = column;
    if (clut != 0) {
        *clut = row >> 5;
    }
    return ((row & 0x1f) * 0x01800000) + (first_range_or_texture_column * 0x140);
}

/* Appends one byte to the queue. A byte that does not fit is dropped: the text it belongs
 * to ends early. The original had no check and wrote past its queue. */
static void queue_put(unsigned char value) {
    if (FS.queue_cursor < FONT_QUEUE_BYTES - 1) {
        fontPrintQueue[FS.queue_cursor++] = value;
    } else if (!FS.queue_full) {
        FS.queue_full = 1;
        zlog_write(font_log(), ZLOG_WARN, "the print queue is full, text of this frame is cut off");
    }
}

/*
 * Starts a record in ordering-table bucket `ot` (bits 24 to 27 of the value): links it
 * behind the bucket's last record and reserves its own zeroed two-byte link. Returns 0 when
 * the queue has no room for another record.
 */
/* Prints are held back: code whose windows are drawn by a draw of their own on every frame runs
 * its logic frame with the queue shut (x1_xglFontQueueMute). */
static int fontQueueMuted;

void x1_xglFontQueueMute(int mute) {
    fontQueueMuted = mute;
}

int x1_xglFontQueueMuted(void) {
    return fontQueueMuted;
}

static int set_ot(int ot) {
    FontQueueSlot *slot = &fontQueueSlots[((ot >> 22) & 0x3c) / 4];
    unsigned short offset = FS.queue_cursor;

    if (fontQueueMuted) {
        return 0;
    }

    if (FS.queue_cursor + FONT_QUEUE_RECORD_MIN > FONT_QUEUE_BYTES - 1) {
        if (!FS.queue_full) {
            FS.queue_full = 1;
            zlog_write(font_log(), ZLOG_WARN, "the print queue is full, text of this frame is dropped");
        }
        return 0;
    }
    fontRecordAnchor[offset] = (unsigned char)x1_frame_anchor();
    if (slot->first == 0) {
        slot->first = offset;
    } else {
        fontPrintQueue[slot->last_link] = offset;
        fontPrintQueue[slot->last_link + 1] = offset >> 8;
    }
    slot->last_link = offset;
    queue_put(0);
    queue_put(0);
    return 1;
}

/*
 * Starts a record in the bucket for `color` (see set_ot), then queues the position of the
 * next text at (x, y), in full or compact form. The low 24 bits of `color` are the depth.
 */
static int set_xyz(int x, int y, int color) {
    if (!set_ot(color)) {
        return 0;
    }
    if ((unsigned int)x >= FONT_COMPACT_X_LIMIT || y < 0 || y >= FONT_COMPACT_Y_LIMIT) {
        struct FontPositionCommand command;

        command.opcode = FONT_OP_POSITION;
        command.flags = 7;
        command.x_high = x >> 8;
        command.x_low = x;
        command.y_high = y >> 8;
        command.y_low = y;
        command.color_high = color >> 16;
        command.color_middle = color >> 8;
        command.color_low = color;
        memcpy(&fontPrintQueue[FS.queue_cursor], &command, sizeof(command));
        FS.queue_cursor += sizeof(command);
    } else {
        struct FontCompactPositionCommand command;

        command.x_high = (x >> 8) + FONT_OP_POS_X_0;
        command.x_low = x;
        command.y_high = (y >> 8) + FONT_OP_POS_Y_0;
        command.y_low = y;
        command.opcode = FONT_OP_DEPTH;
        command.color_high = color >> 16;
        command.color_middle = color >> 8;
        command.color_low = color;
        memcpy(&fontPrintQueue[FS.queue_cursor], &command, sizeof(command));
        FS.queue_cursor += sizeof(command);
    }
    return 1;
}

/*
 * Returns the number of operand bytes of control code `code` at `text`. Some codes, such as
 * POSITION, take their length from the flag bytes that follow.
 */
int x1_xglFontGetSPcodeSize(int code, const unsigned char *text) {
    unsigned char size;

    code &= 0xff;
    /* Only bytes below 32 are control codes. The original read past its table for others. */
    if (code >= 32) {
        return 0;
    }
    size = spcode_0[code];

    if (size == 255) {
        switch (code) {
        case FONT_OP_POSITION: {
            unsigned char flags = text[1];
            int bit;

            size = 1;
            for (bit = 0; bit < 8; bit++) {
                if (flags & 1) {
                    size += x1_spCodeParameterSizeTable[bit];
                }
                flags >>= 1;
            }
            break;
        }
        case FONT_OP_CONFIG: size = text[1] + 1; break;
        }
    }

    return size;
}

/* Queues a number command: a value with its radix and its count of digits less one. */
static void queue_number(unsigned int radix, unsigned int digits_minus_one, unsigned int value) {
    queue_put(FONT_OP_NUMBER);
    queue_put(radix);
    queue_put(digits_minus_one);
    queue_put(value >> 24);
    queue_put(value >> 16);
    queue_put(value >> 8);
    queue_put(value);
}

/*
 * Queues the text described by `list`: list[0] holds the format string and the following
 * entries hold its arguments.
 */
static void xglFontPrintSub(const FontPrintArgument *list) {
    /* PORT: the texts as the button set shown now names the buttons (x1_buttons.h). */
    char button_text[FONT_BUTTON_TEXT_BYTES];
    char button_argument[FONT_BUTTON_TEXT_BYTES];
    const char *text = x1_buttons_text(x1_debug_text(list[0].text), button_text, sizeof(button_text));

    list++;
    for (;;) {
        unsigned int code;

        if (*text == 0)
            break;
        code = *text & 0xff;

        /* Control codes are copied with their parameter bytes. */
        if (code < 32) {
            int remaining = x1_xglFontGetSPcodeSize(code, (const unsigned char *)text);

            for (; remaining >= 0; remaining--)
                queue_put(*text++);
        } else if (code == '%') {
            int width = 0;
            unsigned int radix;

            text++;
            /* Read the conversion: digits set the field width, then the type letter. */
            for (;;) {
                code = (unsigned char)*text++;

                switch (code) {
                case '0':
                case '1':
                case '2':
                case '3':
                case '4':
                case '5':
                case '6':
                case '7':
                case '8':
                case '9': width = width * 10 + (code - '0'); continue;
                case 'b': radix = 2; goto numeric_tail;
                case 'd': radix = 10; goto numeric_tail;
                case 'x':
                    radix = 16;
                numeric_tail: {
                    unsigned int value = (unsigned int)list[0].integer;

                    list++;
                    if (width == 0)
                        width = 1;
                    queue_number(radix, (unsigned char)(width - 1), value);
                } break;
                case 'f': {
                    float value = dptofp(list[0].real);
                    unsigned int bits;

                    memcpy(&bits, &value, sizeof(bits));
                    list++;
                    queue_number(FONT_NUMERIC_FLOAT, 0xff, bits);
                } break;
                case 's': {
                    const unsigned char *string = (const unsigned char *)x1_buttons_text(
                        x1_debug_text(list[0].text), button_argument, sizeof(button_argument));

                    list++;
                    while (string != 0 && *string != 0) {
                        queue_put(*string++);
                    }
                    break;
                }
                case 'c':
                    code = (unsigned char)list[0].integer;
                    list++;
                    /* fall through */
                case '%': queue_put(code); break;
                case 0:
                    /* The format ends inside a conversion. The original read on behind it. */
                    text--;
                    break;
                default: break;
                }
                break;
            }
        } else {
            queue_put(*text++);
        }
    }
    queue_put(0);
}

/*
 * Copies `text` into the print queue, control code parameters included, and ends it with a
 * zero byte.
 */
static void xglFontPrintDirectCore(const char *text) {
    char button_text[FONT_BUTTON_TEXT_BYTES];

    if (text == 0) {
        return;
    }
    text = x1_buttons_text(x1_debug_text(text), button_text, sizeof(button_text));
    if (text == 0) {
        return;
    }
    while (*text != 0) {
        unsigned char code = *text;

        if (code < 32) {
            int remaining = x1_xglFontGetSPcodeSize(code, (const unsigned char *)text);

            while (remaining > 0) {
                queue_put(*text++);
                remaining--;
            }
        }
        queue_put(*text++);
    }
    queue_put(0);
}

/* Queues a formatted print at (x, y). `arg` points to an array of FontPrintArgument: the
 * format first, then its arguments. */
void x1_xglFontPrintf(int x, int y, unsigned int color, void *arg) {
    if (FS.flags & FONT_STATE_ENABLED & 0xFFFF) {
        if (set_xyz(x, y, color)) {
            xglFontPrintSub(arg);
        }
    }
}

void x1_xglFontPrint(int x, int y, int color, const char *text) {
    if (FS.flags & FONT_STATE_ENABLED & 0xFFFF) {
        if (set_xyz(x, y, color)) {
            xglFontPrintDirectCore(text);
        }
    }
}

void x1_xglFontPrintDirect(const char *text) {
    x1_xglFontPrintDirectOT(0, text);
}

/* Queues `text` in ordering-table slot `ot` without a position, when the font is enabled. */
void x1_xglFontPrintDirectOT(int ot, const char *text) {
    if (FS.flags & FONT_STATE_ENABLED & 0xFFFF) {
        if (set_ot(ot)) {
            xglFontPrintDirectCore(text);
        }
    }
}

int x1_xglFontRegisterExtFunc(FontExtCodeFunc function) {
    int index;

    if (function == 0) {
        return 0;
    }
    for (index = 0; index < fontExtCodeFunctionCount; index++) {
        if (fontExtCodeFunctions[index] == function) {
            return index + 1;
        }
    }
    if (fontExtCodeFunctionCount >= FONT_EXT_CODE_FUNCTIONS) {
        zlog_write(font_log(), ZLOG_ERROR, "the table of text callbacks is full");
        return 0;
    }
    fontExtCodeFunctions[fontExtCodeFunctionCount++] = function;
    return fontExtCodeFunctionCount;
}

/*
 * Queues a draw callback as a record of its own with control code 23. The original stored
 * the function's address and the argument in the command, high byte first. The port keeps
 * both beside the queue for the frame and stores the number of the call, marked as such, where
 * the address was.
 */
void x1_xglFontPrintExtFunc(int ot, FontExtFunc function, void *argument) {
    struct FontExtCommand command;
    unsigned int call;

    if (FS.flags & FONT_STATE_ENABLED & 0xffff) {
        if (fontQueuedCallCount >= FONT_QUEUED_CALLS) {
            zlog_write(font_log(), ZLOG_WARN, "too many draw callbacks in one frame, one is dropped");
            return;
        }
        if (!set_ot(ot)) {
            return;
        }
        call = fontQueuedCallCount++;
        fontQueuedCalls[call].function = function;
        fontQueuedCalls[call].argument = argument;
        call |= FONT_EXT_QUEUED_CALL;
        command.opcode = FONT_OP_CALLBACK;
        command.function_high = call >> 16;
        command.function_middle = call >> 8;
        command.function_low = call;
        command.argument_high = 0;
        command.argument_mid_high = 0;
        command.argument_mid_low = 0;
        command.argument_low = 0;
        command.terminator = 0;
        memcpy(&fontPrintQueue[FS.queue_cursor], &command, sizeof(command));
        FS.queue_cursor += sizeof(command);
    }
}

/*
 * Reads the arguments of a format from a variable argument list, in the order and by the
 * rules of xglFontPrintSub: %b, %d, %x and %c take an int, %f a double, %s a string.
 */
static void collect_arguments(const char *text, va_list arguments, FontPrintArgument *out, int limit) {
    int count = 0;

    while (*text != 0 && count < limit) {
        unsigned int code = *text & 0xff;

        if (code < 32) {
            int remaining = x1_xglFontGetSPcodeSize(code, (const unsigned char *)text);

            /* The operands may hold zero bytes, so the code is stepped over as a whole. */
            text += remaining + 1;
        } else if (code == '%') {
            text++;
            while (*text >= '0' && *text <= '9')
                text++;
            switch (*text) {
            case 'b':
            case 'd':
            case 'x':
            case 'c': out[count++].integer = (unsigned int)va_arg(arguments, int); break;
            case 'f': out[count++].real = va_arg(arguments, double); break;
            case 's': out[count++].text = va_arg(arguments, const char *); break;
            default: break;
            }
            if (*text != 0)
                text++;
        } else {
            text++;
        }
    }
}

/*
 * Queues a formatted debug print at (x, y), preceded by a reset command. The position is
 * doubled when debug mode is 0.
 */
void x1_xglFontDebugPrintf(int x, int y, const char *format, ...) {
    FontPrintArgument arguments[FONT_PRINT_ARGUMENTS + 1];

    if ((FS.flags & (FONT_STATE_ENABLED | FONT_STATE_DEBUG_PRINT)) == (FONT_STATE_ENABLED | FONT_STATE_DEBUG_PRINT)) {
        va_list list;

        memset(arguments, 0, sizeof(arguments));
        arguments[0].text = format;
        va_start(list, format);
        collect_arguments(format, list, arguments + 1, FONT_PRINT_ARGUMENTS);
        va_end(list);
        if (FS.debug_mode == 0) {
            x <<= 1;
            y <<= 1;
        }
        if (set_xyz(x, y, -1)) {
            queue_put(FONT_OP_RESET);
            xglFontPrintSub(arguments);
        }
    }
}

/* Queues `value` as `digits` hex digits at (x, y), for debug output. */
void x1_xglFontDebugHex(int x, int y, unsigned int value, int x1_digits) {
    if ((FS.flags & (FONT_STATE_ENABLED | FONT_STATE_DEBUG_PRINT)) == (FONT_STATE_ENABLED | FONT_STATE_DEBUG_PRINT) &&
        x1_digits != 0) {
        if (FS.debug_mode == 0) {
            x <<= 1;
            y <<= 1;
        }
        if (set_xyz(x, y, -1)) {
            queue_put(FONT_OP_RESET);
            queue_put(FONT_OP_HEX_DIGITS);
            queue_put(x1_digits - 1);
            queue_put(value >> 24);
            queue_put(value >> 16);
            queue_put(value >> 8);
            queue_put(value);
            queue_put(0);
        }
    }
}

/*
 * What the code of a logic frame printed, kept for the frames that start no logic frame. Such
 * code runs once per logic frame and its prints would show in one drawn frame only. A loop that
 * advances by the pieces of a frame calls x1_xglFontTickEnd when its logic frame's code is
 * done: the place each bucket has reached then is noted. The flush of that frame keeps what it
 * draws of each bucket up to that place (text, and what queued callbacks draw, such as the
 * frames of windows) with the render services, and a flush of a frame without a logic frame
 * draws the kept part of each bucket before that frame's own records, which is the order they
 * would have had.
 */
static FontQueueSlot keptSlots[FONT_QUEUE_BUCKETS];
static int keptValid;     /* the kept draws belong to the logic frame that runs */
static int keptThisFrame; /* x1_xglFontTickEnd was called since the last flush */

void x1_xglFontTickEnd(void) {
    memcpy(keptSlots, fontQueueSlots, sizeof(keptSlots));
    keptThisFrame = 1;
}

/* Empties the print queue: every bucket is cleared and the queue cursor starts over. */
static void buffer_reset(void) {
    memset(fontQueueSlots, 0, sizeof(fontQueueSlots));
    FS.queue_cursor = FONT_QUEUE_FIRST;
    FS.measure_style = 0;
    FS.queue_full = 0;
    fontQueuedCallCount = 0;
}

/*
 * The blend of the render services for a blend code of the original. The code selects four
 * terms of (A - B) * C + D: bits 0-1 A, 2-3 B, 4-5 C, 6-7 D, where 0 is the source color (for
 * C the source alpha), 1 the destination, 2 nothing (for C the constant). The game's texts
 * use 0x00, 0x44 and 0x11. A code without an equivalent is reported once and drawn with the
 * ordinary blend.
 */
static unsigned char blend_from_code(unsigned int code) {
    static unsigned char reported[256];
    unsigned int a = code & 3, b = (code >> 2) & 3, c = (code >> 4) & 3, d = (code >> 6) & 3;

    /* Selector 3 is reserved and behaved like 2 for the colors. */
    if (a == 3)
        a = 2;
    if (b == 3)
        b = 2;
    if (d == 3)
        d = 2;
    if (a == b) {
        static const unsigned char same[3] = {ZR_BLEND_NONE, ZR_BLEND_KEEP, ZR_BLEND_ZERO};
        return same[d];
    }
    if (a == 0 && b == 1 && d == 1 && c == 0)
        return ZR_BLEND_NORMAL;
    if (a == 0 && b == 1 && d == 1 && c == 2)
        return ZR_BLEND_FIXED;
    if (a == 0 && b == 2 && d == 1 && c == 0)
        return ZR_BLEND_ADD;
    if (a == 0 && b == 2 && d == 1 && c == 2)
        return ZR_BLEND_FIXED_ADD;
    if (a == 2 && b == 0 && d == 1 && c == 0)
        return ZR_BLEND_SUBTRACT;
    if (a == 2 && b == 0 && d == 1 && c == 2)
        return ZR_BLEND_FIXED_SUBTRACT;
    if (a == 1 && b == 2 && d == 2 && c == 0)
        return ZR_BLEND_DARKEN;
    if (a == 1 && b == 2 && d == 2 && c == 2)
        return ZR_BLEND_DARKEN_FIXED;
    if (a == 1 && b == 2 && d == 0 && c == 2)
        return ZR_BLEND_DARKEN_FIXED_ADD;
    if (a == 0 && b == 1 && d == 2 && c == 0)
        return ZR_BLEND_DIFFERENCE;
    if (a == 1 && b == 0 && d == 0 && c == 1)
        return ZR_BLEND_DEST_ALPHA;
    if (!reported[code & 0xff]) {
        reported[code & 0xff] = 1;
        zlog_write(font_log(), ZLOG_WARN, "blend code 0x%02x of a text has no equivalent, drawn with the usual blend",
                   code & 0xff);
    }
    return ZR_BLEND_NORMAL;
}

/*
 * The alpha test that goes with an effect mode. Modes 0, 2, 3 and 4 draw only the pixels of
 * a glyph that have alpha, so the glyph has no box. Mode 1 draws the whole cell. Both test
 * the depth for "nearer than what is there" and write it.
 */
static void state_set_effect(int effect) {
    const ZGameRunArgs *session = x1_frame_session();
    const int use_gequal =
        session != 0 && session->font_margin > 0 && effect != FONT_EFFECT_PLAIN && effect != FONT_EFFECT_BOLD;

    switch (effect) {
    case 0:
    case FONT_EFFECT_SHADOW:
    case FONT_EFFECT_OUTLINE:
    case FONT_EFFECT_BOLD:
        fontDraw.state.alpha_test = ZR_ATEST_GREATER;
        fontDraw.state.alpha_ref = 0;
        fontDraw.state.alpha_fail = ZR_AFAIL_KEEP;
        break;
    case FONT_EFFECT_PLAIN:
    default: fontDraw.state.alpha_test = ZR_ATEST_ALWAYS; break;
    }
    fontDraw.state.depth_test = use_gequal ? ZR_DEPTH_GEQUAL : ZR_DEPTH_GREATER;
    fontDraw.changed = 1;
}

/* The clip rectangle into the draw state. Coordinates beyond 16 bits are held at the
 * picture's limits, which the render services clip to anyway. */
static void state_set_clip(void) {
    int x0 = fontClip.x;
    int y0 = fontClip.y;
    int x1 = fontClip.x + fontClip.width;
    int y1 = fontClip.y + fontClip.height;

    fontDraw.state.scissor_enable = (unsigned char)fontClip.enabled;
    if (!fontClip.enabled) {
        return;
    }
    x0 = x0 < 0 ? 0 : x0 > ZR_GAME_WIDTH ? ZR_GAME_WIDTH : x0;
    y0 = y0 < 0 ? 0 : y0 > ZR_GAME_HEIGHT ? ZR_GAME_HEIGHT : y0;
    x1 = x1 < x0 ? x0 : x1 > ZR_GAME_WIDTH ? ZR_GAME_WIDTH : x1;
    /* A clip that reaches a side of the original picture is one that lets everything on that
     * side through: in a wider picture it reaches that side of the wide picture under every
     * anchor (zr_2d_set_state shifts the clip by up to +/- extend and clamps to the picture). */
    if (x1_frame_picture_extend() != 0) {
        const int open = 2 * x1_frame_picture_extend();
        if (x0 <= 0) {
            x0 = -open;
        }
        if (x1 >= ZR_GAME_WIDTH) {
            x1 = ZR_GAME_WIDTH + open;
        }
    }
    y1 = y1 < y0 ? y0 : y1 > ZR_GAME_HEIGHT ? ZR_GAME_HEIGHT : y1;
    fontDraw.state.scissor[0] = (short)x0;
    fontDraw.state.scissor[1] = (short)y0;
    fontDraw.state.scissor[2] = (short)(x1 - x0);
    fontDraw.state.scissor[3] = (short)(y1 - y0);
}

/*
 * The state a flush starts with, and that a draw callback gets back. In the original these
 * were the environment packets sent with every texture reload:
 *
 * - no blending (blend code 0), nearest sampling, texture coordinates clamped
 * - the texture's color times the cursor's color, where 128 is neutral, and the texture's
 *   alpha times the cursor's alpha
 * - depth test "nearer", depth written, and the alpha test of the cursor's effect mode
 * - the frame's alpha written as computed, see state_apply for what that means here
 *
 * The debug mode drew into a picture of its own of 320 by 224 with no depth test or write
 * and without the texture's alpha. The port has no such picture and draws that into the
 * frame, clipped to the same size. Nothing enters the debug mode.
 */
static void state_reset(struct FontDrawCursor *x1_cursor) {
    memset(&fontRegion, 0, sizeof(fontRegion));
    zr_state_default(&fontDraw.state);
    fontDraw.state.blend = ZR_BLEND_NONE;
    fontDraw.state.fixed_alpha = 0;
    fontDraw.state.filter_linear = 0;
    fontDraw.state.clamp_u = 1;
    fontDraw.state.clamp_v = 1;
    fontDraw.state.texture_function = ZR_TFX_MODULATE;
    fontDraw.state.color_mask = ZR_WRITE_ALL;
    fontDraw.state.mask_test = ZR_MASKTEST_NONE;
    if (FS.debug_mode) {
        fontDraw.state.texture_alpha = 0;
        fontDraw.state.depth_test = ZR_DEPTH_ALWAYS;
        fontDraw.state.depth_write = 0;
        fontDraw.state.alpha_test = ZR_ATEST_ALWAYS;
        fontDraw.state.scissor_enable = 1;
        fontDraw.state.scissor[0] = 0;
        fontDraw.state.scissor[1] = 0;
        fontDraw.state.scissor[2] = FONT_DEBUG_WIDTH;
        fontDraw.state.scissor[3] = FONT_DEBUG_HEIGHT;
    } else {
        fontDraw.state.texture_alpha = 1;
        fontDraw.state.depth_write = 1;
        state_set_effect(x1_cursor->effect);
        state_set_clip();
    }
    fontDraw.changed = 1;
}

/*
 * Limits the glyphs drawn from here on to a rectangle of the picture, in pixels. An empty
 * rectangle lets nothing through. The debug mode keeps its own clip.
 */
void x1_font_clip(struct FontDrawCursor *x1_cursor, int x, int y, int width, int height) {
    (void)x1_cursor;
    fontClip.enabled = 1;
    fontClip.x = x;
    fontClip.y = y;
    fontClip.width = width > 0 ? width : 0;
    fontClip.height = height > 0 ? height : 0;
    if (!FS.debug_mode) {
        state_set_clip();
        fontDraw.changed = 1;
    }
}

/* Makes the frame's state the font's, with the image of `sheet` as the texture. Returns 0
 * when the font has no such sheet: without a twin nothing is drawn. */
static int state_apply(struct FontDrawCursor *x1_cursor, int sheet) {
    ZrImage *image = sheet == FONT_BUTTON_SHEET ? x1_buttons_glyph_image(0, 0) : x1_font_twin_image(sheet);

    if (image == 0 || x1_cursor->frame == 0) {
        return 0;
    }
    if (fontDraw.changed || fontDraw.sheet != sheet || fontDraw.state.texture.image != image) {
        /*
         * The original wrote the frame's alpha as computed, and the top bit of that alpha is
         * the mask of the render services. With the alpha test on, only inked pixels are
         * drawn. Their texture alpha is opaque, so their alpha is the cursor's and the mask
         * is the same for all of them. Without the test the empty pixels of a cell are drawn
         * too, with alpha 0, and the mask follows each pixel's alpha.
         */
        if (fontDraw.state.alpha_test == ZR_ATEST_GREATER || !fontDraw.state.texture_alpha)
            fontDraw.state.mask_write = x1_cursor->alpha >= FONT_ALPHA_OPAQUE ? ZR_MASK_SET : ZR_MASK_CLEAR;
        else
            fontDraw.state.mask_write = ZR_MASK_FROM_ALPHA;
        fontDraw.state.texture.kind = ZR_TEXTURE_IMAGE;
        fontDraw.state.texture.image = image;
        fontDraw.sheet = sheet;
        fontDraw.changed = 0;
        zr_2d_set_state(x1_cursor->frame, &fontDraw.state);
    }
    return 1;
}

/* One corner of a glyph for the render services. The position is in sixteenths of a pixel
 * in the drawing space of the original, the texture position in sixteenths of a sheet pixel. */
static void glyph_corner(const struct FontDrawCursor *x1_cursor, Zr2dVertex *vertex, unsigned int x, unsigned int y,
                         int u, int v, unsigned int depth, unsigned int rgba, int sheet_width, int sheet_height) {
    vertex->x = (int)(x - x1_cursor->offset_x * 16u) + FONT_PIXEL_CENTER;
    vertex->y = (int)(y - x1_cursor->offset_y * 16u) + FONT_PIXEL_CENTER;
    vertex->z = depth & FONT_DEPTH_MASK;
    vertex->rgba = rgba;
    vertex->s = (float)u / (float)(sheet_width * 16);
    vertex->t = (float)v / (float)(sheet_height * 16);
    vertex->q = 1.0f;
    vertex->fog = 255;
}

/* What xglFontFlushSub draws again and again: one rectangle of a sheet. */
struct FontSprite {
    int u0, v0, u1, v1;
    unsigned int left, top, right, bottom;
    unsigned int depth;
    unsigned int rgba;
    int sheet_width, sheet_height;
};

/*
 * The runs of one axis of a glyph under the region repeat, from texel first on, count texels.
 * In a run the texel sampled either follows the texel drawn or stays the same (the mask
 * clears the low bits: neighbouring texels sample one texel). starts[i] is the first texel
 * of run i, sources[i] the texel it samples first and steps[i] 1 or 0, starts[runs] the end.
 */
static int region_runs(int first, int count, int on, int mask, int fix, int *starts, int *sources, int *steps) {
    int runs = 0;
    int texel;

    for (texel = first; texel < first + count; texel++) {
        const int source = on ? ((texel & mask) | fix) : texel;

        if (runs > 0) {
            const int last = runs - 1;
            const int expected = sources[last] + (texel - starts[last]) * steps[last];

            if (source == expected) {
                continue;
            }
            if (texel == starts[last] + 1 && (source == sources[last] || source == sources[last] + 1)) {
                steps[last] = source - sources[last];
                continue;
            }
        }
        starts[runs] = texel;
        sources[runs] = source;
        steps[runs] = 1;
        runs++;
    }
    starts[runs] = first + count;
    return runs;
}

#define FONT_REGION_RUNS 257

/*
 * A glyph rectangle under the region repeat: one piece for each run of texels that samples
 * a run of the sheet, placed where those texels lay. shift moves the top edge to the right
 * by that many sixteenths of a pixel, as a slanted glyph has it, and the pieces are then
 * drawn as strips.
 */
static void region_put(const struct FontDrawCursor *x1_cursor, const struct FontSprite *sprite, int shift) {
    static int u_starts[FONT_REGION_RUNS], u_sources[FONT_REGION_RUNS], u_steps[FONT_REGION_RUNS];
    static int v_starts[FONT_REGION_RUNS], v_sources[FONT_REGION_RUNS], v_steps[FONT_REGION_RUNS];
    const int u_first = sprite->u0 >> 4;
    const int v_first = sprite->v0 >> 4;
    const int u_count = ((sprite->u1 + 15) >> 4) - u_first;
    const int v_count = ((sprite->v1 + 15) >> 4) - v_first;
    const int width = (int)(sprite->right - sprite->left);
    const int height = (int)(sprite->bottom - sprite->top);
    const int u_span = sprite->u1 - sprite->u0;
    const int v_span = sprite->v1 - sprite->v0;
    int u_runs;
    int v_runs;
    int i;
    int j;

    if (u_count <= 0 || v_count <= 0 || u_count >= FONT_REGION_RUNS || v_count >= FONT_REGION_RUNS || u_span <= 0 ||
        v_span <= 0) {
        return;
    }
    u_runs = region_runs(u_first, u_count, fontRegion.u_on, fontRegion.u_mask, fontRegion.u_fix, u_starts, u_sources,
                         u_steps);
    v_runs = region_runs(v_first, v_count, fontRegion.v_on, fontRegion.v_mask, fontRegion.v_fix, v_starts, v_sources,
                         v_steps);
    for (j = 0; j < v_runs; j++) {
        const int va = v_starts[j] * 16 > sprite->v0 ? v_starts[j] * 16 : sprite->v0;
        const int vb = v_starts[j + 1] * 16 < sprite->v1 ? v_starts[j + 1] * 16 : sprite->v1;
        /* A run that samples one texel samples its middle from edge to edge. */
        const int ta = v_steps[j] ? va + (v_sources[j] - v_starts[j]) * 16 : v_sources[j] * 16 + 8;
        const int tb = v_steps[j] ? vb + (v_sources[j] - v_starts[j]) * 16 : ta;
        const int ya = (va - sprite->v0) * height / v_span;
        const int yb = (vb - sprite->v0) * height / v_span;

        for (i = 0; i < u_runs; i++) {
            const int ua = u_starts[i] * 16 > sprite->u0 ? u_starts[i] * 16 : sprite->u0;
            const int ub = u_starts[i + 1] * 16 < sprite->u1 ? u_starts[i + 1] * 16 : sprite->u1;
            const int sa = u_steps[i] ? ua + (u_sources[i] - u_starts[i]) * 16 : u_sources[i] * 16 + 8;
            const int sb = u_steps[i] ? ub + (u_sources[i] - u_starts[i]) * 16 : sa;
            const int xa = (ua - sprite->u0) * width / u_span;
            const int xb = (ub - sprite->u0) * width / u_span;

            if (shift == 0) {
                Zr2dVertex corners[2];

                glyph_corner(x1_cursor, &corners[0], sprite->left + xa, sprite->top + ya, sa, ta,
                             sprite->depth, sprite->rgba, sprite->sheet_width, sprite->sheet_height);
                glyph_corner(x1_cursor, &corners[1], sprite->left + xb, sprite->top + yb, sb, tb,
                             sprite->depth, sprite->rgba, sprite->sheet_width, sprite->sheet_height);
                zr_2d_sprite(x1_cursor->frame, corners);
            } else {
                /* The top edge is moved by shift, the bottom edge not: a row in between by its share. */
                const int shift_a = shift * (height - ya) / height;
                const int shift_b = shift * (height - yb) / height;
                Zr2dVertex strip[4];

                glyph_corner(x1_cursor, &strip[0], sprite->left + xa + shift_a, sprite->top + ya, sa,
                             ta, sprite->depth, sprite->rgba, sprite->sheet_width, sprite->sheet_height);
                glyph_corner(x1_cursor, &strip[1], sprite->left + xb + shift_a, sprite->top + ya, sb,
                             ta, sprite->depth, sprite->rgba, sprite->sheet_width, sprite->sheet_height);
                glyph_corner(x1_cursor, &strip[2], sprite->left + xa + shift_b, sprite->top + yb, sa,
                             tb, sprite->depth, sprite->rgba, sprite->sheet_width, sprite->sheet_height);
                glyph_corner(x1_cursor, &strip[3], sprite->left + xb + shift_b, sprite->top + yb, sb,
                             tb, sprite->depth, sprite->rgba, sprite->sheet_width, sprite->sheet_height);
                zr_2d_strip(x1_cursor->frame, strip, 4);
            }
        }
    }
}

/* 12 evenly spaced unit circle directions (k * 30 deg), scaled by 256 for smooth HD outlines. */
static const short fontHdOutlineRing[12][2] = {
    {256, 0},   {222, 128},   {128, 222},   {0, 256},    {-128, 222}, {-222, 128},
    {-256, 0},  {-222, -128}, {-128, -222}, {0, -256},   {128, -222}, {222, -128},
};

/* Emits a glyph quad as two triangles (bypassing zr_2d_sprite's unit_texels console-pixel snap)
 * so sub-console-pixel HD outline offsets stay smooth at high internal resolutions. */
static void sprite_put_triangles(const struct FontDrawCursor *x1_cursor, const struct FontSprite *sprite) {
    Zr2dVertex a;
    Zr2dVertex b;
    Zr2dVertex c;
    Zr2dVertex d;
    Zr2dVertex quad[6];

    glyph_corner(x1_cursor, &a, sprite->left, sprite->top, sprite->u0, sprite->v0, sprite->depth, sprite->rgba,
                 sprite->sheet_width, sprite->sheet_height);
    glyph_corner(x1_cursor, &d, sprite->right, sprite->bottom, sprite->u1, sprite->v1, sprite->depth, sprite->rgba,
                 sprite->sheet_width, sprite->sheet_height);
    b = d;
    b.y = a.y;
    b.t = a.t;
    c = d;
    c.x = a.x;
    c.s = a.s;
    quad[0] = a;
    quad[1] = b;
    quad[2] = c;
    quad[3] = c;
    quad[4] = b;
    quad[5] = d;
    zr_2d_triangles(x1_cursor->frame, quad, 6);
}

static void sprite_put(const struct FontDrawCursor *x1_cursor, const struct FontSprite *sprite) {
    Zr2dVertex corners[2];

    if (fontRegion.u_on || fontRegion.v_on) {
        region_put(x1_cursor, sprite, 0);
        return;
    }

    glyph_corner(x1_cursor, &corners[0], sprite->left, sprite->top, sprite->u0, sprite->v0, sprite->depth, sprite->rgba,
                 sprite->sheet_width, sprite->sheet_height);
    glyph_corner(x1_cursor, &corners[1], sprite->right, sprite->bottom, sprite->u1, sprite->v1, sprite->depth,
                 sprite->rgba, sprite->sheet_width, sprite->sheet_height);
    zr_2d_sprite(x1_cursor->frame, corners);
}

static unsigned int pack_color(unsigned int red, unsigned int green, unsigned int blue, unsigned int alpha) {
    return (red & 0xff) | (green & 0xff) << 8 | (blue & 0xff) << 16 | (alpha & 0xff) << 24;
}

/*
 * Draws one glyph from the font's sheets: texture_u and texture_v are sheet coordinates in
 * 1/16 units, size packs the glyph width (high byte) and height (low byte), and flags'
 * low nibble selects the draw attributes, of which the low two bits are the sheet. Bit 4
 * doubles the drawn size outside debug mode. FONT_DRAW_BUTTONS takes the glyph from the image of
 * the Xbox button glyphs in place of a sheet. Advances the cursor by the drawn width.
 */
static void xglFontFlushSub(int texture_u, int texture_v, int size, int flags) {
    struct FontDrawCursor *x1_cursor = &fontCursor;
    struct FontSprite sprite;
    int glyph_width = size >> 8;
    unsigned int glyph_height = size & 0xff;
    int texture_width;
    int texture_height;
    int draw_width;
    int draw_height;
    int effect_x;
    int effect_y;
    int cursor_x = (short)x1_cursor->x;
    int cursor_y = (short)x1_cursor->y;
    int offset_x = (short)x1_cursor->offset_x;
    int offset_y = (short)x1_cursor->offset_y;
    /* The Japanese program placed the glyph at its whole position. */
    const int japanese = x1_release_is_japanese();
    unsigned int left = ((offset_x + cursor_x) * 16) - (japanese ? 0 : 8);
    unsigned int top = ((offset_y + cursor_y) * 16) - (japanese ? 0 : 9);

    int attributes = flags & FONT_DRAW_ATTRIBUTE_MASK;
    const int sheet = (flags & FONT_DRAW_BUTTONS) ? FONT_BUTTON_SHEET : attributes & FONT_DRAW_SHEET_MASK;
    texture_width = glyph_width * 16;
    texture_height = glyph_height * 16;
    x1_cursor->attributes = attributes;
    if (!FS.debug_mode && (flags & FONT_DRAW_DOUBLE_SIZE)) {
        draw_width = texture_width * 2;
        draw_height = texture_height * 2;
    } else {
        draw_width = glyph_width * 16;
        draw_height = glyph_height * 16;
    }
    /* Apply the cursor scale to the drawn size. */
    draw_width = (draw_width * (short)x1_cursor->scale_x) >> 4;
    effect_x = x1_cursor->effect_x * 16;
    effect_y = x1_cursor->effect_y * 16;
    draw_height = (draw_height * (short)x1_cursor->scale_y) >> 4;
    x1_cursor->x += draw_width / 16;
    /* Skip glyphs outside the drawing area when clipping is on. */
    if ((FS.flags & FONT_STATE_CLIP) && (left > FONT_CLIP_LIMIT || top > FONT_CLIP_LIMIT)) {
        return;
    }
    /* Cull glyphs whose full draw rect (including effects/margins/slant) falls completely outside
     * the active scissor clip rectangle, while keeping cursor/state advancement identical. */
    if (fontClip.enabled && !FS.debug_mode) {
        const int clip_x0 = (int)fontDraw.state.scissor[0] * 16;
        const int clip_y0 = (int)fontDraw.state.scissor[1] * 16;
        const int clip_x1 = clip_x0 + (int)fontDraw.state.scissor[2] * 16;
        const int clip_y1 = clip_y0 + (int)fontDraw.state.scissor[3] * 16;
        int min_x = (int)(left - (unsigned int)x1_cursor->offset_x * 16u) + FONT_PIXEL_CENTER;
        int min_y = (int)(top - (unsigned int)x1_cursor->offset_y * 16u) + FONT_PIXEL_CENTER;
        int max_x = min_x + draw_width;
        int max_y = min_y + draw_height;
        const ZGameRunArgs *clip_session = x1_frame_session();

        if (max_x < min_x) {
            int tmp = min_x;
            min_x = max_x;
            max_x = tmp;
        }
        if (max_y < min_y) {
            int tmp = min_y;
            min_y = max_y;
            max_y = tmp;
        }
        if (clip_session != 0 && clip_session->font_margin > 0 && (flags & FONT_DRAW_PROPORTIONAL)) {
            int max_margin = clip_session->font_margin > 4 ? 4 : clip_session->font_margin;
            int pad = (max_margin * 16 * (short)x1_cursor->scale_x) >> 4;
            if (pad < 0)
                pad = -pad;
            min_x -= pad;
            max_x += pad;
        }
        if (FS.horizontal_shift) {
            int shift_px = FS.horizontal_shift * 16;
            if (shift_px > 0)
                max_x += shift_px;
            else
                min_x += shift_px;
        } else if (x1_cursor->effect == FONT_EFFECT_BOLD) {
            max_x += 16;
            max_y += 16;
        } else if (x1_cursor->effect == FONT_EFFECT_SHADOW) {
            if (effect_x < 0)
                min_x += effect_x;
            else
                max_x += effect_x;
            if (effect_y < 0)
                min_y += effect_y;
            else
                max_y += effect_y;
        } else if (x1_cursor->effect >= FONT_EFFECT_OUTLINE) {
            int ex = effect_x >= 0 ? effect_x : -effect_x;
            int ey = effect_y >= 0 ? effect_y : -effect_y;
            min_x -= ex;
            max_x += ex;
            min_y -= ey;
            max_y += ey;
        }
        if (clip_x1 <= clip_x0 || clip_y1 <= clip_y0 || max_y <= clip_y0 - 16 || min_y >= clip_y1 + 16 ||
            (x1_frame_anchor_applied() != ZR_ANCHOR_SPAN &&
             (max_x <= clip_x0 - 16 || min_x >= clip_x1 + 16))) {
            return;
        }
    }
    if (!state_apply(x1_cursor, sheet)) {
        return;
    }
    const ZGameRunArgs *session = x1_frame_session();
    int margin = (session != 0 && session->font_margin > 0) ? (session->font_margin > 4 ? 4 : session->font_margin) : 0;
    int pad_left = 0;
    int pad_right = 0;
    int draw_pad_left = 0;
    int draw_pad_right = 0;
    int hd_effect;

    if (sheet == FONT_BUTTON_SHEET)
        x1_buttons_glyph_image(&sprite.sheet_width, &sprite.sheet_height);
    else
        x1_font_twin_sheets(&sprite.sheet_width, &sprite.sheet_height);
    if (margin > 0 && (flags & FONT_DRAW_PROPORTIONAL) && !(flags & FONT_DRAW_BUTTONS) && !fontRegion.u_on &&
        x1_cursor->effect != FONT_EFFECT_PLAIN) {
        int cell_offset = (texture_u >> 4) % 20;
        int span_end = cell_offset + glyph_width;

        if (cell_offset > 0)
            pad_left = cell_offset < margin ? cell_offset : margin;
        if (span_end < 20) {
            int avail_right = 20 - span_end;
            pad_right = avail_right < margin ? avail_right : margin;
        }
        draw_pad_left = (pad_left * 16 * (short)x1_cursor->scale_x) >> 4;
        draw_pad_right = (pad_right * 16 * (short)x1_cursor->scale_x) >> 4;
    }
    sprite.rgba = pack_color(x1_cursor->red, x1_cursor->green, x1_cursor->blue, x1_cursor->alpha);
    sprite.depth = x1_cursor->depth;
    sprite.u0 = texture_u - pad_left * 16;
    sprite.v0 = texture_v;
    sprite.u1 = texture_u + texture_width + pad_right * 16;
    sprite.v1 = texture_v + texture_height;
    if (FS.horizontal_shift) {
        /* A slanted glyph: a strip of two triangles whose top edge is moved to the right. It
         * gets no effect copies. */
        unsigned int shifted_left = left + FS.horizontal_shift * 16;
        Zr2dVertex strip[4];

        if (fontRegion.u_on || fontRegion.v_on) {
            sprite.left = left;
            sprite.top = top;
            sprite.right = left + draw_width;
            sprite.bottom = top + draw_height;
            region_put(x1_cursor, &sprite, FS.horizontal_shift * 16);
            return;
        }

        glyph_corner(x1_cursor, &strip[0], shifted_left - draw_pad_left, top, sprite.u0, sprite.v0, sprite.depth,
                     sprite.rgba, sprite.sheet_width, sprite.sheet_height);
        glyph_corner(x1_cursor, &strip[1], shifted_left + draw_width + draw_pad_right, top, sprite.u1, sprite.v0,
                     sprite.depth, sprite.rgba, sprite.sheet_width, sprite.sheet_height);
        glyph_corner(x1_cursor, &strip[2], left - draw_pad_left, top + draw_height, sprite.u0, sprite.v1, sprite.depth,
                     sprite.rgba, sprite.sheet_width, sprite.sheet_height);
        glyph_corner(x1_cursor, &strip[3], left + draw_width + draw_pad_right, top + draw_height, sprite.u1, sprite.v1,
                     sprite.depth, sprite.rgba, sprite.sheet_width, sprite.sheet_height);
        zr_2d_strip(x1_cursor->frame, strip, 4);
        return;
    }
    sprite.left = left - draw_pad_left;
    sprite.top = top;
    sprite.right = left + draw_width + draw_pad_right;
    sprite.bottom = top + draw_height;
    hd_effect = zr_image_scale(fontDraw.state.texture.image) > 1 && !fontRegion.u_on && !fontRegion.v_on &&
                (x1_cursor->effect == FONT_EFFECT_SHADOW || x1_cursor->effect == FONT_EFFECT_OUTLINE) &&
                !(session != 0 && session->disable_font_shadow);
    if (hd_effect) {
        /* High-res replacement font with built-in shadow/outline: normally draw the effect copies
         * FIRST at depth - 1 using zr_2d_triangles (preserving sub-console-pixel offsets and
         * preventing AA edge halos), then draw the main glyph on top at depth.
         * Under ZR_BLEND_DEST_ALPHA ((Cd - Cs) * Ad + Cs, used by field dialogue windows), drawing
         * the effect first would overwrite framebuffer alpha Ad to 1.0 so the face drawn afterward
         * evaluates to Cd (the shadow) wherever they overlap. Draw the face first at depth and mask
         * alpha writes on the effect pass at depth - 1 so the depth test protects the face and
         * adjacent glyphs keep the window mask's Ad intact. */
        struct FontSprite effect_sprite = sprite;
        const unsigned char saved_depth_test = fontDraw.state.depth_test;
        const unsigned char saved_color_mask = fontDraw.state.color_mask;
        const unsigned char saved_mask_write = fontDraw.state.mask_write;
        const int dest_alpha = fontDraw.state.blend == ZR_BLEND_DEST_ALPHA;

        if (dest_alpha) {
            sprite_put_triangles(x1_cursor, &sprite);
        }
        effect_sprite.depth = sprite.depth - 1;
        effect_sprite.rgba =
            pack_color(x1_cursor->effect_red, x1_cursor->effect_green, x1_cursor->effect_blue, x1_cursor->alpha);
        if (dest_alpha) {
            fontDraw.state.color_mask = ZR_WRITE_RGB;
            fontDraw.state.mask_write = ZR_MASK_KEEP;
            zr_2d_set_state(x1_cursor->frame, &fontDraw.state);
        } else if (saved_depth_test == ZR_DEPTH_GREATER) {
            fontDraw.state.depth_test = ZR_DEPTH_GEQUAL;
            zr_2d_set_state(x1_cursor->frame, &fontDraw.state);
        }
        if (x1_cursor->effect == FONT_EFFECT_SHADOW) {
            effect_sprite.left = sprite.left + effect_x;
            effect_sprite.top = sprite.top + effect_y;
            effect_sprite.right = sprite.right + effect_x;
            effect_sprite.bottom = sprite.bottom + effect_y;
            sprite_put_triangles(x1_cursor, &effect_sprite);
        } else if (effect_x > 0 && effect_y > 0) {
            int max_r = effect_x > effect_y ? effect_x : effect_y;
            int rings = (max_r + 15) / 16;
            int r;
            int k;

            for (r = 1; r <= rings; r++) {
                int rx = effect_x * r / rings;
                int ry = effect_y * r / rings;

                for (k = 0; k < 12; k++) {
                    int sx = fontHdOutlineRing[k][0] * rx;
                    int sy = fontHdOutlineRing[k][1] * ry;
                    int offset_x = (sx + (sx >= 0 ? 128 : -128)) / 256;
                    int offset_y = (sy + (sy >= 0 ? 128 : -128)) / 256;

                    effect_sprite.left = sprite.left + offset_x;
                    effect_sprite.top = sprite.top + offset_y;
                    effect_sprite.right = sprite.right + offset_x;
                    effect_sprite.bottom = sprite.bottom + offset_y;
                    sprite_put_triangles(x1_cursor, &effect_sprite);
                }
            }
        }
        if (fontDraw.state.depth_test != saved_depth_test || fontDraw.state.color_mask != saved_color_mask ||
            fontDraw.state.mask_write != saved_mask_write) {
            fontDraw.state.depth_test = saved_depth_test;
            fontDraw.state.color_mask = saved_color_mask;
            fontDraw.state.mask_write = saved_mask_write;
            zr_2d_set_state(x1_cursor->frame, &fontDraw.state);
        }
        if (!dest_alpha) {
            sprite_put_triangles(x1_cursor, &sprite);
        }
        return;
    }
    sprite_put(x1_cursor, &sprite);
    /* The copies of an effect lie one step behind the glyph, so the depth test keeps them
     * off the glyph's own pixels. */
    sprite.depth--;
    if (x1_cursor->effect == FONT_EFFECT_BOLD) {
        unsigned int old_left = sprite.left;
        unsigned int old_right = sprite.right;
        unsigned int old_top = sprite.top;
        unsigned int old_bottom = sprite.bottom;

        sprite.left = old_left + 16;
        sprite.right = old_right + 16;
        sprite_put(x1_cursor, &sprite);
        sprite.left = old_left;
        sprite.top = old_top + 16;
        sprite.right = old_right;
        sprite.bottom = old_bottom + 16;
        sprite_put(x1_cursor, &sprite);
    } else if (x1_cursor->effect >= FONT_EFFECT_SHADOW) {
        /* Shadow and outline draw copies of the glyph in the effect colour, unless disabled by an
         * active mod's mod.toml (font_shadow = false). */
        if (session != 0 && session->disable_font_shadow) {
            return;
        }
        unsigned int old_left = sprite.left;
        unsigned int old_top = sprite.top;
        unsigned int old_right = sprite.right;
        unsigned int old_bottom = sprite.bottom;

        sprite.rgba =
            pack_color(x1_cursor->effect_red, x1_cursor->effect_green, x1_cursor->effect_blue, x1_cursor->alpha);
        if (x1_cursor->effect == FONT_EFFECT_SHADOW) {
            sprite.left = old_left + effect_x;
            sprite.top = old_top + effect_y;
            sprite.right = old_right + effect_x;
            sprite.bottom = old_bottom + effect_y;
            sprite_put(x1_cursor, &sprite);
        } else {
            int row;
            int column;
            int direction;

            for (row = 16; row <= effect_y; row += 16) {
                for (column = 16; column <= effect_x; column += 16) {
                    for (direction = 0; direction < 4; direction++) {
                        int offset_x = tbl_1_004DC2A8[direction][0] * column;
                        int offset_y = tbl_1_004DC2A8[direction][1] * row;

                        sprite.left = old_left + offset_x;
                        sprite.top = old_top + offset_y;
                        sprite.right = old_right + offset_x;
                        sprite.bottom = old_bottom + offset_y;
                        sprite_put(x1_cursor, &sprite);
                    }
                }
            }
        }
    }
}

/* Hex digit glyphs are 6x8 texels, 8 texels apart at v 0x2F00 (row 752). */
static void xglFontFlushSubHex(int digit) {
    xglFontFlushSub(digit << 7, FONT_ASCII_V_LOW, (6 << 8) | 8, FONT_DRAW_ASCII);
}

static void xglFontFlushSubCRLF(void) {
    struct FontDrawCursor *x1_cursor = &fontCursor;
    int next_y = x1_cursor->y + FS.line_height;
    int normal_y;

    x1_cursor->y = next_y;
    x1_cursor->x = x1_cursor->origin_x;
    normal_y = next_y + FS.line_height;
    if (FS.debug_mode == 0) {
        x1_cursor->y = normal_y;
    }
}

/*
 * Draws one queued text record from `text` through `cursor`. Control codes update the
 * cursor or the draw state, and glyph bytes draw glyph sprites into the frame.
 */
static void xglFontFlushCore(struct FontDrawCursor *x1_cursor, const unsigned char *text) {
    struct FontRealDigits real_digits;
    signed char integer_digits[FONT_NUMBER_DIGITS];

    while (*text != 0) {
        unsigned char opcode = *text;
        /* One case per control code. Glyph bytes take the default case. */
        switch (opcode) {
        case FONT_OP_POS_X_0:
        case FONT_OP_POS_X_1:
        case FONT_OP_POS_X_2: {
            unsigned int position_high = text[0];
            unsigned int position_low = text[1];
            int position;
            text += 2;
            position = position_low + (position_high << 8) - FONT_POS_X_BIAS;
            x1_cursor->x = position;
            x1_cursor->origin_x = position;
            break;
        }
        case FONT_OP_POS_Y_0:
        case FONT_OP_POS_Y_1: {
            unsigned int position_high = text[0];
            unsigned int position_low = text[1];
            int position;
            text += 2;
            position = position_low + (position_high << 8) - FONT_POS_Y_BIAS;
            x1_cursor->y = position;
            break;
        }
        case FONT_OP_DEPTH: {
            int depth = (text[1] << 16) + (text[2] << 8) + text[3];
            text += 4;
            x1_cursor->depth = depth;
            break;
        }
        case FONT_OP_NOP: text++; break;
        case FONT_OP_POSITION: {
            unsigned char flags = text[1];
            text += 2;
            if (flags & 1) {
                x1_cursor->x = text[1] + (text[0] << 8);
                if (!(flags & 0x80))
                    x1_cursor->origin_x = x1_cursor->x;
                text += 2;
            }
            if (flags & 2) {
                x1_cursor->y = text[1] + (text[0] << 8);
                text += 2;
            }
            if (flags & 4) {
                x1_cursor->depth = (text[0] << 16) + (text[1] << 8) + text[2];
                text += 3;
            }
            if (flags & 8) {
                x1_cursor->x += text[1] + (text[0] << 8);
                if (!(flags & 0x80))
                    x1_cursor->origin_x = x1_cursor->x;
                text += 2;
            }
            if (flags & 16) {
                x1_cursor->y += text[1] + (text[0] << 8);
                text += 2;
            }
            break;
        }
        case FONT_OP_TAB:
            x1_cursor->x = (x1_cursor->x + 64) & 0xffc0;
            text++;
            break;
        case FONT_OP_NEWLINE:
            xglFontFlushSubCRLF();
            text++;
            break;
        case FONT_OP_RESET:
            x1_cursor->effect = FONT_EFFECT_PLAIN;
            x1_cursor->red = x1_cursor->green = x1_cursor->blue = FONT_COLOR_NEUTRAL;
            x1_cursor->primitive_flags = 0;
            x1_cursor->scale_x = FONT_SCALE_ONE;
            x1_cursor->alpha = FONT_ALPHA_OPAQUE;
            x1_cursor->scale_y = FONT_SCALE_ONE;
            x1_cursor->flags &= FONT_CURSOR_STYLE_CLEAR;
            if (!FS.debug_mode) {
                /* Nearest sampling, no alpha test, no blending. */
                fontDraw.state.filter_linear = 0;
                fontDraw.state.alpha_test = ZR_ATEST_ALWAYS;
                fontDraw.state.depth_test = ZR_DEPTH_GREATER;
                fontDraw.state.blend = ZR_BLEND_NONE;
                fontDraw.state.fixed_alpha = 0;
                fontDraw.changed = 1;
            }
            FS.default_width = 4;
            FS.character_spacing = 0;
            text++;
            break;
        case FONT_OP_COLOR:
            x1_cursor->red = text[1];
            x1_cursor->green = text[2];
            x1_cursor->blue = text[3];
            text += 4;
            break;
        case FONT_OP_EFFECT_MODE: {
            x1_cursor->effect = text[1];
            state_set_effect(x1_cursor->effect);
            text += 2;
            break;
        }
        case FONT_OP_EFFECT_PARAMS:
            x1_cursor->effect_x = text[1];
            x1_cursor->effect_y = text[2];
            x1_cursor->effect_red = text[3];
            x1_cursor->effect_green = text[4];
            x1_cursor->effect_blue = text[5];
            text += 6;
            break;
        case FONT_OP_BLEND: {
            /* The blend code, the constant of the blends that use one, and the cursor's alpha. */
            x1_cursor->primitive_flags = text[1];
            x1_cursor->primitive_mode = text[2];
            x1_cursor->alpha = text[3];
            fontDraw.state.blend = blend_from_code(x1_cursor->primitive_flags);
            fontDraw.state.fixed_alpha = x1_cursor->primitive_mode;
            fontDraw.changed = 1;
            text += 4;
            break;
        }
        /* Literal hex value: each digit is drawn as a glyph. */
        case FONT_OP_HEX_DIGITS: {
            const struct FontLiteralHexCommand *command = (const struct FontLiteralHexCommand *)text;
            unsigned int value = ((unsigned int)command->value_high << 24) +
                                 ((unsigned int)command->value_mid_high << 16) +
                                 ((unsigned int)command->value_mid_low << 8) + command->value_low;
            int digit = command->digit_index;
            while (digit >= 0) {
                xglFontFlushSubHex(zgs_shr32(value, digit * 4) & 15);
                digit--;
            }
            text += sizeof(*command);
            break;
        }
        /* Number: a float when the radix is FONT_NUMERIC_FLOAT, otherwise an integer in that radix. */
        case FONT_OP_NUMBER: {
            const struct FontNumericCommand *command = (const struct FontNumericCommand *)text;
            if (command->radix == FONT_NUMERIC_FLOAT) {
                unsigned int mid_high = (unsigned int)command->value_mid_high << 16;
                unsigned int high = (unsigned int)command->value_high << 24;
                unsigned int mid = ((unsigned int)command->value_mid_low << 8) + mid_high;
                unsigned int bits = high + command->value_low + mid;
                unsigned int mantissa = (bits & FONT_FLOAT_MANTISSA_MASK) + FONT_FLOAT_HIDDEN_BIT;
                unsigned int shift = FONT_FLOAT_EXPONENT_SHIFT_BASE - ((bits >> 23) & 255);
                long long integer;
                unsigned long long mask;
                unsigned long long fraction;
                int digit;
                int printed;
                int remaining;

                if ((int)bits < 0)
                    xglFontFlushSubHex(FONT_HEX_MINUS);
                else
                    xglFontFlushSubHex(FONT_HEX_BLANK);
                if (shift >= 32) {
                    integer = 0;
                    mask = (0x100000000ULL << ((shift - 32) & 63)) - 1;
                } else {
                    integer = mantissa >> shift;
                    mask = (int)((1U << shift) - 1);
                }
                fraction = mantissa & mask;
                for (digit = 7; digit >= 0; digit--) {
                    real_digits.value[digit] = integer % 10;
                    integer /= 10;
                    fraction *= 10;
                    if (shift >= 32)
                        real_digits.value[digit + 8] = ((long long)fraction >> 32) >> ((shift - 32) & 63);
                    else
                        real_digits.value[digit + 8] = (long long)fraction >> shift;
                    fraction &= mask;
                }
                printed = 0;
                for (digit = 0; digit < 7; digit++) {
                    if (real_digits.value[digit] || printed) {
                        printed++;
                        xglFontFlushSubHex(real_digits.value[digit]);
                    }
                }
                xglFontFlushSubHex(real_digits.value[7]);
                xglFontFlushSubHex(FONT_HEX_POINT);
                printed += 2;
                remaining = 7;
                for (; remaining >= 0 && printed < 9; remaining--) {
                    printed++;
                    xglFontFlushSubHex(real_digits.value[remaining + 8]);
                }
            } else {
                int suppress_zero = 0;
                int radix = command->radix;
                int digit = command->digits_minus_one;
                /* The digit buffer holds 31 digits and its end mark, and a radix below 2 has
                 * no digits. The original did not check either. */
                if (digit > FONT_NUMBER_DIGITS - 2)
                    digit = FONT_NUMBER_DIGITS - 2;
                if (radix < 2) {
                    text += sizeof(*command);
                    break;
                }
                unsigned int value = ((unsigned int)command->value_high << 24) +
                                     ((unsigned int)command->value_mid_high << 16) +
                                     ((unsigned int)command->value_mid_low << 8) + command->value_low;
                if (radix == 10) {
                    suppress_zero = 1;
                    if ((int)value < 0) {
                        value = -value;
                        suppress_zero = 2;
                    }
                }
                integer_digits[digit + 1] = -1;
                while (digit >= 0) {
                    integer_digits[digit] = value % radix;
                    value /= radix;
                    digit--;
                }
                for (digit = 0; integer_digits[digit] >= 0; digit++) {
                    if (suppress_zero && !integer_digits[digit] && integer_digits[digit + 1] >= 0) {
                        if (suppress_zero == 2 && integer_digits[digit + 1] > 0)
                            xglFontFlushSubHex(FONT_HEX_MINUS);
                        else
                            xglFontFlushSubHex(FONT_HEX_BLANK);
                    } else {
                        xglFontFlushSubHex(integer_digits[digit]);
                        suppress_zero = 0;
                    }
                }
            }
            text += sizeof(*command);
            break;
        }
        case FONT_OP_SCALE:
            x1_cursor->scale_x = text[1];
            x1_cursor->scale_y = text[2];
            /* Glyphs at their own size are sampled as they are, scaled ones are filtered. */
            fontDraw.state.filter_linear =
                !(x1_cursor->scale_x == FONT_SCALE_ONE && x1_cursor->scale_y == FONT_SCALE_ONE);
            fontDraw.changed = 1;
            text += 3;
            break;
        case FONT_OP_EFFECT_PACKET: {
            /*
             * The glyph texture repeats inside a region (REGION_REPEAT of the CLAMP register):
             * an operand that is not zero turns it on for one direction, with the mask
             * operand ^ 0x3ff, and bit 0x80 of the operand adds a random offset, the first
             * operand and a random number, inside the bits the mask clears. The original
             * tested the second operand for the vertical direction and then took the first
             * one for its mask and its offset as well. The U.M.N. mail draws its hidden
             * characters this way. A frame that starts no logic frame prints the text again
             * and takes no random numbers: it takes the offsets of the last one, so that the
             * sequence advances once per logic frame as it did at the original rate.
             */
            const int kept = fontRegionKept.count < FONT_REGION_KEPT ? fontRegionKept.count++ : -1;
            unsigned int u_fix = 0;
            unsigned int v_fix = 0;

            if (x1_StepDrawTick) {
                if (text[1] && (text[1] & 0x80))
                    u_fix = text[1] & x1_xglSRand();
                if (text[2] && (text[2] & 0x80))
                    v_fix = text[1] & x1_xglSRand();
                if (kept >= 0) {
                    fontRegionKept.u_fix[kept] = (unsigned short)u_fix;
                    fontRegionKept.v_fix[kept] = (unsigned short)v_fix;
                }
            } else if (kept >= 0) {
                u_fix = fontRegionKept.u_fix[kept];
                v_fix = fontRegionKept.v_fix[kept];
            }
            fontRegion.u_on = text[1] != 0;
            fontRegion.u_mask = fontRegion.u_on ? (text[1] ^ 0x3ff) : 0;
            fontRegion.u_fix = (int)u_fix;
            fontRegion.v_on = text[2] != 0;
            fontRegion.v_mask = fontRegion.v_on ? (text[1] ^ 0x3ff) : 0;
            fontRegion.v_fix = (int)v_fix;
            text += 3;
            break;
        }
        case FONT_OP_CONFIG: {
            const unsigned char *payload = text + 2;
            int length = text[1];
            text += length + 2;
            switch (payload[0]) {
            case FONT_CONFIG_LINE_HEIGHT:
                if (length == 2)
                    FS.line_height = payload[1];
                break;
            case FONT_CONFIG_DEFAULT_WIDTH:
                if (length == 2)
                    FS.default_width = payload[1];
                break;
            case FONT_CONFIG_WRAP_WIDTH:
                if (length == 3)
                    FS.character_spacing = (payload[1] << 8) + payload[2];
                break;
            case FONT_CONFIG_PROPORTIONAL_MODE:
                if (length == 2)
                    FS.proportional_mode = payload[1];
                break;
            case FONT_CONFIG_HORIZONTAL_SHIFT:
                if (length == 2)
                    FS.horizontal_shift = payload[1];
                break;
            }
            break;
        }
        case FONT_OP_CALLBACK: {
            /*
             * Three bytes name the callback and four are its argument, high byte first. The
             * original called the address in the three bytes. Here they are the number of a
             * call queued by xglFontPrintExtFunc, or the index of a function registered with
             * xglFontRegisterExtFunc. A callback may draw into the frame with a state of its
             * own, so the font's state is handed over again before the next glyph.
             */
            const struct FontExtCommand *command = (const struct FontExtCommand *)text;
            unsigned int function = ((unsigned int)command->function_high << 16) +
                                    ((unsigned int)command->function_middle << 8) + command->function_low;
            unsigned int argument = ((unsigned int)command->argument_high << 24) +
                                    ((unsigned int)command->argument_mid_high << 16) +
                                    ((unsigned int)command->argument_mid_low << 8) + command->argument_low;
            text += 8;
            x1_cursor->flags &= ~FONT_CURSOR_RELOADED & 0xff;
            if (function & FONT_EXT_QUEUED_CALL) {
                unsigned int call = function & ~FONT_EXT_QUEUED_CALL;

                if (call < fontQueuedCallCount)
                    fontQueuedCalls[call].function(x1_cursor, fontQueuedCalls[call].argument);
            } else if (function >= 1 && function <= (unsigned int)fontExtCodeFunctionCount) {
                fontExtCodeFunctions[function - 1](x1_cursor, argument);
            } else {
                zlog_write(font_log(), ZLOG_ERROR, "a text names callback %u, which nothing registered", function);
            }
            fontDraw.changed = 1;
            break;
        }
        case FONT_OP_COMPACT: {
            unsigned char flags = x1_cursor->flags & (~FONT_CURSOR_COMPACT & 0xff);
            unsigned char enable = text[1];
            text += 2;
            if (enable)
                flags |= FONT_CURSOR_COMPACT;
            x1_cursor->flags = flags;
            break;
        }
        case FONT_OP_STYLE: {
            unsigned char bits = text[1];
            unsigned char flags = x1_cursor->flags & (~(FONT_CURSOR_PROPORTIONAL | FONT_CURSOR_WIDE_ASCII) & 0xff);
            text += 2;
            if (bits & FONT_STYLE_PROPORTIONAL)
                flags |= FONT_CURSOR_PROPORTIONAL;
            if (bits & FONT_STYLE_WIDE_ASCII)
                flags |= FONT_CURSOR_WIDE_ASCII;
            x1_cursor->flags = flags;
            break;
        }
        case FONT_OP_GLYPH: {
            signed char character = text[1];
            if (character < 64)
                xglFontFlushSub((character & 63) << 7, FONT_ASCII_V_LOW, FONT_GLYPH_8X8, FONT_DRAW_ASCII);
            else
                xglFontFlushSub((character & 63) << 7, FONT_ASCII_V_HIGH, FONT_GLYPH_8X8, FONT_DRAW_ASCII);
            text += 2;
            break;
        }
        /* Codes without a meaning. The original did not step over them, so a text with one
         * of them never finished drawing. The port skips the byte. */
        case 20:
        case 22:
        case 26:
        case 28:
        case 29:
        case 30:
        case 31: text++; break;
        /* Glyph bytes: a space that would pass the wrap width wraps the line. Other bytes draw glyphs. */
        default: {
            signed char sign;
            if ((short)FS.character_spacing > 0 && opcode == ' ' &&
                (short)x1_cursor->x - x1_cursor->origin_x + x1_xglFontGetStringWidth2((const char *)text, 1) >
                    (short)FS.character_spacing) {
                xglFontFlushSubCRLF();
            } else if ((sign = *text) >= 0 && !(x1_cursor->flags & FONT_CURSOR_WIDE_ASCII)) {
                if (sign < 64)
                    xglFontFlushSub((sign & 63) << 7, FONT_ASCII_V_LOW, FONT_GLYPH_8X8, FONT_DRAW_ASCII);
                else
                    xglFontFlushSub((sign & 63) << 7, FONT_ASCII_V_HIGH, FONT_GLYPH_8X8, FONT_DRAW_ASCII);
            } else {
                if ((unsigned char)(*text + 128) < 32) {
                    xglFontFlushSub(0x1f80, FONT_ASCII_V_HIGH, FONT_GLYPH_8X8, FONT_DRAW_ASCII);
                } else {
                    unsigned char high;
                    unsigned int low;
                    int character;
                    int from_ascii = 0;
                    if ((signed char)*text >= 0) {
                        unsigned int euc = x1_xglFontAscii2Euc((signed char)*text, (signed char **)&text);
                        from_ascii = 1;
                        character = euc;
                        high = (euc >> 8) & 255;
                        low = euc & 255;
                    } else {
                        high = *text++;
                        low = *text;
                        /* A text that ends inside a two-byte character ends here. The
                         * original stepped over the end of the text. */
                        if (low == 0)
                            return;
                        character = ((high << 8) + low) & 0xffff;
                    }
                    if (x1_buttons_glyph_cell(character) >= 0) {
                        /* PORT: a glyph of the Xbox button set, the size of a full-width glyph. */
                        xglFontFlushSub(x1_buttons_glyph_cell(character) * X1_BUTTONS_GLYPH_WIDTH * 16, 0, 0x1418,
                                        FONT_DRAW_KANJI | FONT_DRAW_BUTTONS);
                    } else if ((x1_cursor->flags & FONT_CURSOR_COMPACT) &&
                        ((unsigned char)(high + 0x5d) < 3 || character == EUC_MIDDLE_DOT ||
                         character == EUC_PROLONGED_SOUND || character == EUC_MINUS)) {
                        if (character == EUC_MIDDLE_DOT || character == EUC_PROLONGED_SOUND || character == EUC_MINUS) {
                            switch (character) {
                            case EUC_MIDDLE_DOT:
                                xglFontFlushSub(0x280, FONT_SYMBOL_V, FONT_GLYPH_8X8, FONT_DRAW_KANJI);
                                break;
                            case EUC_PROLONGED_SOUND:
                            case EUC_MINUS:
                                xglFontFlushSub(0x800, FONT_SYMBOL_V, FONT_GLYPH_8X8, FONT_DRAW_KANJI);
                                break;
                            }
                        } else {
                            switch ((int)high) {
                            case EUC_ROW_ALNUM:
                                if (low < 0xc0)
                                    xglFontFlushSub((low & 63) << 7, FONT_ASCII_V_LOW, FONT_GLYPH_8X8, FONT_DRAW_KANJI);
                                else
                                    xglFontFlushSub((low & 63) << 7, FONT_ASCII_V_HIGH, FONT_GLYPH_8X8,
                                                    FONT_DRAW_KANJI);
                                break;
                            case EUC_ROW_HIRAGANA:
                            case EUC_ROW_KATAKANA: {
                                low = low >= 0xa0 ? kanaFontCodeTable[low - 0xa0] : 0;
                                xglFontFlushSub((low & 63) << 7, (0x101 - high) << 7, FONT_GLYPH_8X8, FONT_DRAW_KANJI);
                                if (low & 64)
                                    xglFontFlushSub((low & 128) + 0x1f00, FONT_SYMBOL_V, FONT_GLYPH_8X8,
                                                    FONT_DRAW_KANJI);
                                break;
                            }
                            }
                        }
                    } else {
                        int proportional = x1_xglFontCheckProportional(high, low);
                        int ink_left;
                        int ink_right;
                        if ((x1_cursor->flags & FONT_CURSOR_PROPORTIONAL) && proportional < 0 && from_ascii &&
                            x1_release_is_japanese() && japanese_symbol_bounds(high, low, &ink_left, &ink_right)) {
                            /* A sign of an English text in the Japanese font: the full-width glyph,
                             * cut to its inked columns. */
                            unsigned int glyph = (low + high * FONT_JIS_ROW_SIZE - EUC_FIRST + 0xc4e2) & 0xffff;
                            unsigned int row = (glyph >> 5) & 255;
                            xglFontFlushSub(((glyph & 31) * 20 + ink_left) * 16, (row & 31) * 384,
                                            (ink_right - ink_left) * 256 + 0x118, (row >> 5) | FONT_DRAW_PROPORTIONAL);
                        } else if ((x1_cursor->flags & FONT_CURSOR_PROPORTIONAL) && proportional >= 0) {
                            unsigned int bounds = x1_xglFontGetProportionalSize(proportional);
                            int row = proportional >> 5;
                            unsigned int left = bounds & 255;
                            unsigned int right = (bounds >> 8) & 255;
                            if (row >= 2)
                                row = 1 - row;
                            xglFontFlushSub(((proportional & 31) * 20 + left) * 16, row * 384 + 0x2a00,
                                            (right - left) * 256 + 0x118, 3 | FONT_DRAW_PROPORTIONAL);
                        } else {
                            unsigned int glyph = (low + high * FONT_JIS_ROW_SIZE - EUC_FIRST) & 0xffff;
                            if (high < 0xa7)
                                glyph = (glyph + 0xc4e2) & 0xffff;
                            else if (high < 0xad)
                                glyph = (glyph + 0xc4be) & 0xffff;
                            else if (high < EUC_ROW_KANJI_LEVEL1)
                                glyph = (glyph + 0xc30c) & 0xffff;
                            else if (high < EUC_ROW_KANJI_LEVEL2)
                                glyph = (glyph + 0xc250) & 0xffff;
                            else if (x1_release_is_japanese())
                                glyph = japanese_level2_glyph(high, low);
                            else
                                glyph = (glyph + 0xc240) & 0xffff;
                            low = glyph & 31;
                            high = (glyph >> 5) & 255;
                            xglFontFlushSub(low * 320, (high & 31) * 384, 0x1418, high >> 5);
                        }
                    }
                }
            }
            text++;
            break;
        }
        }
    }
}

static const unsigned char kanaFontCodeTable[96] = {
    0x00, 0x07, 0x11, 0x08, 0x12, 0x09, 0x13, 0x0A, 0x14, 0x0B, 0x15, 0x16, 0x56, 0x17, 0x57, 0x18,
    0x58, 0x19, 0x59, 0x1A, 0x5A, 0x1B, 0x5B, 0x1C, 0x5C, 0x1D, 0x5D, 0x1E, 0x5E, 0x1F, 0x5F, 0x20,
    0x60, 0x21, 0x61, 0x0F, 0x22, 0x62, 0x23, 0x63, 0x24, 0x64, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A,
    0x6A, 0xEA, 0x2B, 0x6B, 0xEB, 0x2C, 0x6C, 0xEC, 0x2D, 0x6D, 0xED, 0x2E, 0x6E, 0xEE, 0x2F, 0x30,
    0x31, 0x32, 0x33, 0x0C, 0x34, 0x0D, 0x35, 0x0E, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x3B, 0x00, 0x3C,
    0x00, 0x00, 0x06, 0x3D, 0x53, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

/*
 * The Japanese font (data\font0.tex and data\font1.tex of SLPS-29002) holds the kanji of level 1
 * in the order of the JIS rows, as the North American font does, but of the kanji of level 2
 * only those the game's texts use, in the order of this table: the kanji at index i is glyph
 * 3744 + i. A kanji of level 2 that the table lacks draws glyph 3743. The proportional block
 * holds 96 glyphs: the digits, the full stop, the Latin letters (row 0xA3), a hyphen and two
 * accented letters (row 0xA7). The table is the one the Japanese program carries.
 */
static const unsigned short kanjiLevel2Japan[] = {
    0xD6E0, 0xD7C7, 0xD7D3, 0xEEB1, 0xE1C6, 0xE3FE, 0xEDE5, 0xEBD4, 0xEDD5, 0xD3CC, 0xD8F2, 0xDDB5, 0xE9AC, 0xE9AF,
    0xEBF0, 0xECCD, 0xF1BE, 0xF4A3, 0xD0B3, 0xD4B3, 0xD9A4, 0xDBA1, 0xDCCB, 0xDEA4, 0xE7A5, 0xE7A7, 0xEAA4, 0xEAA5,
    0xF2B3, 0xF3A5, 0xDBA3, 0xE0FA, 0xE5CC, 0xD9C7, 0xDABB, 0xE1DB, 0xE3A4, 0xECCA, 0xD7A4, 0xD8BC, 0xE4A1, 0xEDD4,
    0xF3A1, 0xD8A9, 0xE2A4, 0xE6B7, 0xE8AB, 0xF2B2, 0xD1DC, 0xD9A5, 0xDEE8, 0xE2A1, 0xEAA1, 0xEBA1, 0xEBA4, 0xD8F7,
    0xDCF7, 0xD3CF, 0xD5FB, 0xE4F4, 0xE8CD, 0xD3A4, 0xE4EC, 0xE4F2, 0xE5BA, 0xE8F4, 0xEBC3, 0xFBFA, 0xF0CB, 0xDFDD,
    0xD8B3, 0xE2C1, 0xD4D2, 0xF0F7, 0xE3AA, 0xE0B6, 0xE7DF, 0xE5C3, 0xD2EC, 0xD6A8, 0xDCFC, 0xDBB0, 0xE7D3, 0xE2CB,
    0xD3B9, 0xE1B4, 0xEAC1, 0xE2C8, 0xD7CA, 0xECAE, 0xECFB, 0xE2DB, 0xE2D7, 0xD7C3, 0xF0F4, 0xD8E1, 0xEDAD, 0xEDBC,
    0xD9B4, 0xD2F1, 0xE6CA, 0xDBAF, 0xDFD5, 0xEDBE, 0xD2F4, 0xD3CD, 0xEDB4, 0xEDB0, 0xD1EB, 0xEEB3, 0xD8D4, 0xEEF2,
    0xDABC, 0xD3C8, 0xE3AE, 0xD6B5, 0xD3F1, 0xDFEA, 0xEDE3, 0xD7D1, 0xD7CB, 0xEDC2, 0xEDF5, 0xE5C8, 0xD8DD, 0xEEC9,
    0xEEC4, 0xECDE, 0xE5D7, 0xDDD3, 0xE2D4, 0xD3CB, 0xDEC2, 0xE5BF, 0xE6E0, 0xE3E2, 0xF0F8, 0xDCC0, 0xDDA3, 0xE2F9,
    0xD3DE, 0xD2FC, 0xDEF9, 0xD8CB, 0xD3D0, 0xDFB8, 0xD2D8, 0xE2BF, 0xE2CE, 0xDAF8, 0xE3D6, 0xF0A8, 0xEAE3, 0xE2E4,
    0xDBA9, 0xDBC8, 0xE2D6, 0xDDEA, 0xE0E8, 0xE0E1, 0xD8E2, 0xDBE6, 0xDBE5, 0xE6F5, 0xD9D4, 0xEDD2, 0xD4FA,
};

#define JAPAN_LEVEL2_FIRST 3744
#define JAPAN_LEVEL2_MISSING 3743

static unsigned int japanese_level2_glyph(unsigned int high, unsigned int low) {
    unsigned int code = ((high & 0xff) << 8) + (low & 0xff);
    unsigned int index;

    for (index = 0; index < sizeof(kanjiLevel2Japan) / sizeof(kanjiLevel2Japan[0]); index++) {
        if (kanjiLevel2Japan[index] == code)
            return JAPAN_LEVEL2_FIRST + index;
    }
    return JAPAN_LEVEL2_MISSING;
}

/* The proportional slot of an EUC-JP code in the Japanese font, or -1. */
static int japanese_check_proportional(unsigned char row, int column) {
    column &= 0xff;
    if (row == 0xa7) {
        switch (column) {
        case 0xa1: return 0x40;
        case 0xa3: return 0x41;
        case 0xa6: return 0x42;
        default: return -1;
        }
    }
    if (row == EUC_ROW_SYMBOLS)
        return column == 0xa5 ? 0x0a : -1;
    if (row == EUC_ROW_ALNUM) {
        /* A second byte below the EUC range has no entry in the table. The original did not
         * check it. */
        if (column < 0xa0)
            return -1;
        return tbl_7[(column - 0xa0) >> 5] + (column & 0x1f);
    }
    return -1;
}

/*
 * The first and the last column of a proportional glyph of the Japanese font as the drawing
 * takes them: the inked columns of the table, one more to the left and two more to the right.
 * A slot whose first column is 0 has no glyph (the space of the English texts falls on one): it
 * takes the default width, as in the North American program.
 */
static unsigned int japanese_proportional_size(int code) {
    const unsigned char *entry = FS.font_image + FONT_IMAGE_WIDTHS + (code & 0xff) * 2;
    unsigned int width;

    if (code < 0 || code >= JAPAN_PROPORTIONAL_SLOTS || entry[0] == 0)
        return FS.default_width << 8;
    width = (unsigned short)((entry[0] | entry[1] << 8) + 0x1ff);
    return width;
}

/*
 * For the signs of the English texts that the Japanese font has only as full-width glyphs: the
 * columns of the glyph's cell to draw, its inked columns with the margins of a proportional
 * glyph, from the coverage of the font's twin. False for a code outside the symbol row or a
 * glyph without ink.
 */
static int japanese_symbol_bounds(unsigned int high, unsigned int low, int *left, int *right) {
    unsigned int glyph;
    unsigned int row;
    int width;
    int height;
    const unsigned char *coverage;
    int first = -1;
    int last = -1;
    int x;
    int y;

    if (high != EUC_ROW_SYMBOLS || low < EUC_FIRST)
        return 0;
    glyph = (low + high * FONT_JIS_ROW_SIZE - EUC_FIRST + 0xc4e2) & 0xffff;
    row = (glyph >> 5) & 255;
    if (x1_font_twin_sheets(&width, &height) <= (int)(row >> 5))
        return 0;
    coverage = x1_font_twin_coverage(row >> 5);
    if (!coverage || width < 32 * 20 || height < 32 * 24)
        return 0;
    for (x = 0; x < 20; x++) {
        for (y = 0; y < 24; y++) {
            if (coverage[((row & 31) * 24 + y) * width + (glyph & 31) * 20 + x]) {
                if (first < 0)
                    first = x;
                last = x;
                break;
            }
        }
    }
    if (first < 0)
        return 0;
    *left = first > 0 ? first - 1 : 0;
    *right = last + 2 < 20 ? last + 2 : 19;
    return 1;
}

/* The full-width code of each ASCII character from 0x20 to 0x7F for the Japanese font. The
 * letters and digits are those of row 0xA3, whose glyphs the font has in its proportional block,
 * the space the empty slot of that block, the hyphen the font's proportional hyphen (0xA7A1)
 * and the other signs those of row 0xA1. */
static unsigned short ascii2eucJapan[96] = {
    0xa3e0, 0xa1aa, 0xa1c9, 0xa1f4, 0xa1f0, 0xa1f3, 0xa1f5, 0xa1c7, 0xa1ca, 0xa1cb, 0xa1f6, 0xa1dc, 0xa1a4, 0xa7a1,
    0xa1a5, 0xa1bf, 0xa3b0, 0xa3b1, 0xa3b2, 0xa3b3, 0xa3b4, 0xa3b5, 0xa3b6, 0xa3b7, 0xa3b8, 0xa3b9, 0xa1a7, 0xa1a8,
    0xa1e3, 0xa1e1, 0xa1e4, 0xa1a9, 0xa1f7, 0xa3c1, 0xa3c2, 0xa3c3, 0xa3c4, 0xa3c5, 0xa3c6, 0xa3c7, 0xa3c8, 0xa3c9,
    0xa3ca, 0xa3cb, 0xa3cc, 0xa3cd, 0xa3ce, 0xa3cf, 0xa3d0, 0xa3d1, 0xa3d2, 0xa3d3, 0xa3d4, 0xa3d5, 0xa3d6, 0xa3d7,
    0xa3d8, 0xa3d9, 0xa3da, 0xa1ce, 0xa1c0, 0xa1cf, 0xa1b0, 0xa1b2, 0xa1ae, 0xa3e1, 0xa3e2, 0xa3e3, 0xa3e4, 0xa3e5,
    0xa3e6, 0xa3e7, 0xa3e8, 0xa3e9, 0xa3ea, 0xa3eb, 0xa3ec, 0xa3ed, 0xa3ee, 0xa3ef, 0xa3f0, 0xa3f1, 0xa3f2, 0xa3f3,
    0xa3f4, 0xa3f5, 0xa3f6, 0xa3f7, 0xa3f8, 0xa3f9, 0xa3fa, 0xa1d0, 0xa1c3, 0xa1d1, 0xa1c1, 0xa1a1};

/*
 * Maps the EUC-JP code (`row`, `column`) to its index in the proportional width table, or
 * returns -1 when the code is not mapped.
 */
int x1_xglFontCheckProportional(unsigned char row, int column) {
    if (x1_release_is_japanese())
        return japanese_check_proportional(row, column);
    column &= 0xff;

    if (row == 0xa7) {
        switch (column) {
        case 0xa3: return 0x41;
        case 0xa1: return 0x40;
        case 0xa6: return 0x42;
        default: break;
        }
        return -1;
    }
    if (row == EUC_ROW_SYMBOLS) {
        if (column == (unsigned char)EUC_SPACE) {
            return 0x25;
        }
        if (column == 0xa5) {
            return 0x0a;
        }
    }
    if (row == EUC_ROW_ALNUM) {
        /* A second byte below the EUC range has no entry in the table. */
        if (column < 0xa0) {
            return -1;
        }
        return tbl_7[(column - 0xa0) >> 5] + (column & 0x1f);
    }
    if (row >= EUC_ROW_KANJI_LEVEL2) {
        unsigned short glyph = column + row * FONT_JIS_ROW_SIZE - 0x4d21;

        row = ~(glyph >> 5) & 7;
        if (row < 2) {
            row ^= 1;
        }
        return (row << 5) + (glyph & 0x1f);
    }
    return -1;
}

/*
 * Returns the width of glyph `code` as its table entry's low and high bytes, or the default
 * width when the entry is unset. In proportional mode the result is recomputed from the average
 * of those two bytes. The table is the one of the loaded font file: two bytes per glyph, the
 * first and the last inked column.
 */
unsigned int x1_xglFontGetProportionalSize(int code) {
    if (x1_release_is_japanese())
        return japanese_proportional_size(code);
    struct FontState *state = &FS;
    const unsigned char *entry = state->font_image + FONT_IMAGE_WIDTHS + (code & 0xff) * 2;
    unsigned int width;
    signed char average_width;

    width = (unsigned short)((entry[0] | entry[1] << 8) + 0xff);
    if ((width & 0xff) == 0xff) {
        width = state->default_width << 8;
    }
    if (state->proportional_mode != 0) {
        average_width = ((int)((width & 0xff) + (width >> 8)) >> 1) - 5;
        if (average_width < 0) {
            average_width = 0;
        }
        if (average_width >= 0x0b) {
            average_width = 0x0a;
        }
        width = (((average_width + 9) << 8) + average_width) & 0xffff;
    }
    return width;
}

/* Returns the value of hex digit `digit`, or 0 for other characters. */
static unsigned int hex2val(signed char digit) {
    unsigned int digit_value;

    digit_value = (digit - '0') & 0xff;
    if (digit_value >= 10U) {
        if ((unsigned int)(digit - 'a') < 6U) {
            return (digit - 'W') & 0xff;
        }
        if ((unsigned int)(digit - 'A') < 6U) {
            return (digit - '7') & 0xff;
        }
        return 0U;
    }
    return digit_value;
}

/*
 * Converts ASCII `character` to its EUC-JP code. A '#' followed by two hex digits gives the
 * code of that byte, read from *text, which is advanced past them. A doubled '#' gives
 * the code of '#' itself. A '#' at the end of a text does the same and one with a single
 * character behind it takes only that one: the original read on behind the text.
 */
unsigned int x1_xglFontAscii2Euc(signed char character, signed char **text) {
    unsigned int code = EUC_SPACE;

    if (character >= 32) {
        if (character == '#' && text != 0) {
            signed char *x1_cursor = *text;
            signed char next = x1_cursor[1];

            if (next == 0) {
                code = ascii2euc[3];
            } else if (next == character) {
                x1_cursor++;
                code = ascii2euc[3];
            } else {
                unsigned int high = hex2val(next);
                unsigned int low = x1_cursor[2] != 0 ? hex2val(x1_cursor[2]) : 0;

                x1_cursor += x1_cursor[2] != 0 ? 2 : 1;
                code = (high * 16 + low + 32) & 0xffff;

                code = (((code / 94U & 255) << 8) + code % 94U - 0x2f5f) & 0xffff;
            }
            *text = x1_cursor;
        } else if (x1_release_is_japanese()) {
            code = ascii2eucJapan[character - 32];
        } else {
            code = ascii2euc[character - 32];
        }
    }
    return code;
}

/*
 * For a draw callback: marks the cursor as reloaded and gives the frame the font's draw
 * state back, as a flush starts with it. The original also sent the uploads that `flags`
 * selected, the glyph sheets (flags & 3 == 1) or the window texture (flags & 3 == 2), because
 * the callbacks and the font used the same part of the texture memory in turns. The port's
 * images do not replace each other, so there is nothing to upload.
 */
void x1_xglFontReloadTexture(struct FontDrawCursor *x1_cursor, int flags) {
    (void)flags;
    x1_cursor->flags |= FONT_CURSOR_RELOADED;
    state_reset(x1_cursor);
}

/*
 * Draws all queued text: resets the draw cursor and the draw state, draws each bucket's
 * record chain in order, then resets the queue.
 */
void x1_xglFontFlush(void) {
    struct FontDrawCursor *x1_cursor = &fontCursor;
    FontQueueSlot *slot;
    int remaining;

    fontPrintQueue[FS.queue_cursor] = 0;
    /* The Japanese program kept the line height in the draw cursor and set it to 8 at every
     * flush, so a line height that a text sets lasts until the end of that flush. */
    if (x1_release_is_japanese())
        FS.line_height = 8;
    /* Everything the font queue draws is interface: text, windows, menus, the print module. */
    x1_frame_layer_begin(ZR_LAYER_INTERFACE);
    x1_cursor->depth = -1;
    x1_cursor->blue = FONT_COLOR_INITIAL;
    x1_cursor->green = FONT_COLOR_INITIAL;
    x1_cursor->red = FONT_COLOR_INITIAL;
    if (FS.debug_mode) {
        x1_cursor->offset_x = 0;
        x1_cursor->offset_y = 0;
    } else {
        x1_cursor->offset_x = FONT_SCREEN_ORIGIN_X;
        x1_cursor->offset_y = FONT_SCREEN_ORIGIN_Y;
    }
    x1_cursor->flags = 0;
    x1_cursor->draw_state_high = 0;
    x1_cursor->attributes = 255;
    x1_cursor->effect_y = x1_cursor->effect_x = x1_cursor->effect = 1;
    x1_cursor->effect_red = 0;
    x1_cursor->scale_x = FONT_SCALE_ONE;
    x1_cursor->effect_green = 0;
    x1_cursor->primitive_flags = FONT_ALPHA_SOURCE_BLEND;
    x1_cursor->alpha = FONT_ALPHA_OPAQUE;
    x1_cursor->effect_blue = 0;
    x1_cursor->primitive_mode = 0;
    x1_cursor->scale_y = FONT_SCALE_ONE;
    remaining = FONT_QUEUE_BUCKETS - 1;
    /* Nothing is drawn without a session, for example in a program that only measures text. */
    x1_cursor->frame = x1_frame_session() != 0 ? x1_frame_current() : 0;
    fontClip.enabled = 0;
    fontRegionKept.count = 0;
    x1_xglFontReloadTexture(x1_cursor, 0x80000001);

    /* Draw each bucket's record chain in bucket order. A frame that starts a logic frame keeps
     * the draws of each bucket's records up to the place noted by x1_xglFontTickEnd. A frame
     * that starts none draws those kept draws first in each bucket. */
    {
        const int keeping = x1_StepDrawTick && keptThisFrame && x1_cursor->frame != 0;
        const int replaying = !x1_StepDrawTick && keptValid && x1_cursor->frame != 0;
        int bucket;

        if (x1_StepDrawTick) {
            /* A logic frame whose loop noted nothing has nothing for the frames after it. */
            keptValid = keeping;
        }
        keptThisFrame = 0;
        slot = fontQueueSlots;
        for (bucket = 0; bucket < FONT_QUEUE_BUCKETS; bucket++, slot++) {
            unsigned short offset = slot->first;
            int kept_open = 0;

            if (replaying) {
                zr_frame_keep_replay(x1_cursor->frame, bucket);
            }
            if (keeping) {
                if (keptSlots[bucket].first != 0 && offset != 0) {
                    zr_frame_keep_begin(x1_cursor->frame);
                    kept_open = 1;
                } else {
                    zr_context_keep_clear(zr_frame_context(x1_cursor->frame), bucket);
                }
            }
            while (offset) {
                const unsigned char *record = &fontPrintQueue[offset];
                const unsigned char *text = record + 2;
                const unsigned short own = offset;

                offset = record[0] + (record[1] << 8);
                if (fontRecordAnchor[own] != x1_frame_anchor_applied()) {
                    fontDraw.changed = 1;
                }
                x1_frame_anchor_apply(fontRecordAnchor[own]);
                xglFontFlushCore(x1_cursor, text);
                /* The last record that the logic frame's code printed in this bucket. */
                if (kept_open && own == keptSlots[bucket].last_link) {
                    zr_frame_keep_end(x1_cursor->frame, bucket);
                    kept_open = 0;
                }
            }
            if (kept_open) {
                zr_frame_keep_end(x1_cursor->frame, bucket);
            }
        }
        x1_frame_anchor_apply(x1_frame_anchor());
    }
    x1_frame_layer_end();
    buffer_reset();
}

/*
 * Returns the pixel width of `text`, stopping at a newline, and at a space when delimiter is
 * positive (or at '/' when it is 2), except before the first character. Control codes in
 * the text change the width state as they are read.
 */
int x1_xglFontGetStringWidth2(const char *text, int delimiter) {
    struct FontState *state;
    int width = 0;
    signed char compact = 0;
    int first = 1;
    unsigned char high;
    int from_ascii;

    if (text == 0) {
        return 0;
    }
    state = &FS;
    while (*text != 0 && (high = *text, !(!first && delimiter > 0 && high == ' ') &&
                                            !(!first && delimiter == 2 && high == '/') && high != '\n')) {
        unsigned char low;
        int proportional_code;

        /* Control codes: some set width state, then their parameter bytes are skipped. */
        if (high < 32) {
            int remaining;
            switch (high) {
            case 21:
                switch (text[2]) {
                case 2: state->default_width = text[3]; break;
                case 4: state->proportional_mode = text[3]; break;
                }
                break;
            case 24: compact = text[1]; break;
            case 25: state->measure_style = text[1]; break;
            }
            remaining = x1_xglFontGetSPcodeSize(high, (const unsigned char *)text);
            while (remaining >= 0) {
                remaining--;
                text++;
            }
        } else {
            if (high < 0xa0) {
                if ((signed char)high >= 0) {
                    if (!(state->measure_style & 2)) {
                        width += 16;
                        text++;
                        first = 0;
                        continue;
                    }
                }
            }
            from_ascii = (signed char)high >= 0;
            if ((signed char)high >= 0) {
                unsigned int encoded = x1_xglFontAscii2Euc(high, (signed char **)&text);
                low = encoded;
                high = (encoded >> 8) & 0xff;
                text++;
            } else {
                low = text[1];
                /* A text that ends inside a two-byte character ends here. */
                if (low == 0)
                    break;
                text += 2;
            }
            if (compact && (unsigned char)(high + 0x5d) < 3) { /* rows 0xa3-0xa5 */
                width += 8;
            } else {
                int ink_left;
                int ink_right;

                proportional_code = x1_xglFontCheckProportional(high, low);
                if ((state->measure_style & 1) && proportional_code < 0 && from_ascii && x1_release_is_japanese() &&
                    japanese_symbol_bounds(high, low, &ink_left, &ink_right)) {
                    width += ink_right - ink_left + 1;
                } else if ((state->measure_style & 1) && proportional_code >= 0) {
                    unsigned int bounds = x1_xglFontGetProportionalSize(proportional_code);
                    width += ((bounds >> 8) & 0xff) - (bounds & 0xff) + 1;
                } else {
                    width += 20;
                }
            }
        }
        first = 0;
    }
    return width;
}

int x1_xglFontGetStringWidth(const char *text) {
    char button_text[FONT_BUTTON_TEXT_BYTES];

    return x1_xglFontGetStringWidth2(x1_buttons_text(x1_debug_text(text), button_text, sizeof(button_text)), 0);
}

/* PORT: how much wider the line of a message window is shown than the game measured it, below 0
 * when narrower: the shown text against the text itself, both measured as the window measures
 * its characters (proportional, from English letters). 0 with the console's set, and when the
 * text names no button. The measures leave the font's width state as it was, so the game's own
 * measures are the same with either set. */
int x1_xglFontButtonsWidthChange(const char *text) {
    char button_text[FONT_BUTTON_TEXT_BYTES];
    const char *shown;
    unsigned char style, default_width, proportional_mode;
    int written, now;

    if (!text || !x1_buttons_xbox())
        return 0;
    text = x1_debug_text(text);
    shown = x1_buttons_text(text, button_text, sizeof(button_text));
    if (shown == text)
        return 0;
    style = FS.measure_style;
    default_width = FS.default_width;
    proportional_mode = FS.proportional_mode;
    FS.measure_style = 3;
    written = x1_xglFontGetStringWidth2(text, 0);
    FS.measure_style = 3;
    now = x1_xglFontGetStringWidth2(shown, 0);
    FS.measure_style = style;
    FS.default_width = default_width;
    FS.proportional_mode = proportional_mode;
    return now - written;
}

/* The buffer the font file is loaded into. */
void *x1_xglFontGetLoadAddress(void) {
    return FS.font_image;
}

unsigned short x1_xglFontGetFlags(void) {
    return FS.flags;
}

/* True when the program's debug option asks for the debug text (x1_xglFontDebugPrintEnable). */
static int debugPrintAllowed;

/* The retail build masks the debug print bit here, which silences every xglFontDebugPrintf
 * and xglFontDebugHex of the game. While the program's debug option allows the debug text,
 * the bit is kept and set, as in the developers' builds. */
void x1_xglFontSetFlags(int flags) {
    if (debugPrintAllowed)
        FS.flags = (flags & 0xFFFF) | FONT_STATE_DEBUG_PRINT;
    else
        FS.flags = flags & (0xFFFF & ~FONT_STATE_DEBUG_PRINT);
}

void x1_xglFontDebugPrintEnable(int enable) {
    debugPrintAllowed = enable != 0;
    if (debugPrintAllowed)
        FS.flags |= FONT_STATE_DEBUG_PRINT;
    else
        FS.flags &= ~FONT_STATE_DEBUG_PRINT;
}

/*
 * Loads font `font_index` into the font image and returns the previously selected font. When
 * `load_flags` is 0, the read uses mode 0 and flag 1, which waits for the file. Otherwise the
 * read is asynchronous. The glyphs are drawn from the font's twin, which is found through the
 * file's path and so does not wait for the read.
 */
unsigned char x1_xglFontLoad(int font_index, int load_flags) {
    unsigned char previous_font;
    int slot = font_index == 0 ? 0 : 1;
    int read_mode;
    const char *path;
    ZfsSystem *files = x1_files_system();

    previous_font = FS.font_selection;
    FS.font_selection = (unsigned char)font_index;
    FS.font_image = FontImages[slot];
    read_mode = 1;
    if (load_flags == 0) {
        read_mode = 0;
        load_flags = 1;
    }
    path = font_index == 0 ? fontTexture0Path : fontTexture1Path;
    if (read_mode == 0 && files != 0 && FontImageFiles[slot] == files) {
        x1_font_twin_select(path);
        return previous_font;
    }
    if (x1_xglCdReadFile(path, FS.font_image, read_mode, load_flags) >= 0 && read_mode == 0 && files != 0)
        FontImageFiles[slot] = files;
    x1_font_twin_select(path);
    return previous_font;
}

/*
 * The original's xglFontLoad with a function in load_flags: the font is read asynchronously
 * and the read reports to notify, as a caller that counts its reads passed it (MenuFontLoad's
 * menuCallback). A null notify is the original's load_flags 0, the read that waits.
 */
unsigned char x1_xglFontLoadCallback(int font_index, CdCompletionCallback *notify) {
    unsigned char previous_font;
    int slot = font_index == 0 ? 0 : 1;
    const char *path;

    if (notify == 0)
        return x1_xglFontLoad(font_index, 0);
    previous_font = FS.font_selection;
    FS.font_selection = (unsigned char)font_index;
    FS.font_image = FontImages[slot];
    path = font_index == 0 ? fontTexture0Path : fontTexture1Path;
    x1_xglCdReadFileCallback(path, FS.font_image, 1, notify);
    x1_font_twin_select(path);
    return previous_font;
}

/*
 * Initialises the font state: loads font 1 and the window texture, resets the print queue,
 * and sets the default layout and flags.
 */
void x1_xglFontInitial(void) {
    FS.font_selection = 0xFF;
    FontImageFiles[0] = 0;
    FontImageFiles[1] = 0;
    FS.font_image = FontImages[1];
    x1_xglFontLoad(1, 0);
    FS.window_image = WindowImage;
    x1_WindowTexLoad(WindowImage, 0);
    buffer_reset();
    FS.flags = FONT_STATE_ENABLED | FONT_STATE_CLIP;
    if (debugPrintAllowed)
        FS.flags |= FONT_STATE_DEBUG_PRINT;
    FS.line_height = 8;
    FS.default_width = 4;
    FS.debug_mode = 0;
    FS.proportional_mode = 0;
    FS.horizontal_shift = 0;
    FS.character_spacing = 0;
}

/* Operand bytes that each flag bit of control code 8 adds: X, Y, depth, X step, Y step. */
unsigned char x1_spCodeParameterSizeTable[8] = {2, 2, 3, 2, 2, 0, 0, 0};

/* The four directions of the outline effect. */
static signed char tbl_1_004DC2A8[4][2] = {{0, -1}, {-1, 0}, {1, 0}, {0, 1}};
