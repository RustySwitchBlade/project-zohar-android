#include "common.h"
#include "main/gr_screen.h"
#include "x2_files.h"
#include "x2_font.h"
#include "x2_frame.h"
#include "x2_release.h"
#include "x2_symbols.h"
#include "zohar/zlog.h"
#include "engine/zgs_vec.h"
#include "shared.h"
#include "main/xgl_font.h"
#include "main/xgl_cd.h"
#include "gs.h"
#include "main/xgl_2.h"
#include "main/xgl_camera.h"
#include "main/xgl_packet.h"
#include "main/xgl_render.h"
#include "main/xgl_thread.h"

#define FONT_STATE_FLAGS (fontStateFromWindow.flags)

/*
 * Control codes embedded in queued text. Bytes below 32 start a command whose length
 * xglFontGetSPcodeSize returns; the compact position codes 1..5 are the high byte of an
 * X (1..3) or Y (4..5) coordinate.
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
    FONT_OP_INCLUDE = 22,
    FONT_OP_CALLBACK = 23,
    FONT_OP_COMPACT = 24,
    FONT_OP_STYLE = 25,
    FONT_OP_GLYPH = 27
} FontOpcode;

/* fontStateFromWindow.flags. */
#define FONT_STATE_ENABLED 1
#define FONT_STATE_DEBUG_PRINT 2
#define FONT_STATE_CLIP 8 /* skip glyphs that fall outside the GS drawing area */
/* Size of the print queue buckets. */
#define FONT_QUEUE_BUCKETS 16
/* Coordinates above these use the extended position command. */
#define FONT_COMPACT_X_LIMIT 768
#define FONT_COMPACT_Y_LIMIT 512
/* FontNumericCommand.radix value that selects a float. */
#define FONT_NUMERIC_FLOAT 0xff
/* FontState.text_mode bits, set by the $prop and $han inline commands. */
#define FONT_MODE_PROP 1
#define FONT_MODE_HAN 2
/* Glyph indices below this have proportional bounds; others advance a fixed FONT_GLYPH_ADVANCE. */
#define FONT_PROPORTIONAL_GLYPHS 0x180
#define FONT_PROPORTIONAL_GLYPHS_JP 0xC0
#define FONT_GLYPH_ADVANCE 19
/* FontPositionCommand.flags: which coordinates follow, and whether the line origin stays. */
#define FONT_POS_SET_X 0x01
#define FONT_POS_SET_Y 0x02
#define FONT_POS_SET_DEPTH 0x04
#define FONT_POS_ADD_X 0x08
#define FONT_POS_ADD_Y 0x10
#define FONT_POS_KEEP_ORIGIN 0x80
#define FONT_TAB_WIDTH 64
/* EUC-JP code points and rows. */
#define FONT_JIS_ROW_SIZE 94
#define EUC_FIRST 0xa1
#define EUC_ROW_SYMBOLS 0xa1
#define EUC_ROW_ALNUM 0xa3
#define EUC_ROW_HIRAGANA 0xa4
#define EUC_ROW_KATAKANA 0xa5
#define EUC_ROW_GREEK 0xa6
#define EUC_ROW_NEC_SPECIAL 0xad
#define EUC_ROW_SYMBOLS_2 0xa2
#define EUC_ROW_KANJI_LEVEL1 0xb0
#define EUC_ROW_KANJI_LEVEL2 0xd0
#define EUC_SPACE 0xa1a1

struct FontImage {
    unsigned char kanji_texture_0[0x3c020];
    unsigned char kanji_texture_1[0x3c020];
    unsigned short proportional_widths[256];
};

struct FontState {
    struct FontImage *font_image;
    void *texture_buffer;
    unsigned short flags;
    unsigned char font_selection;
    unsigned char debug_mode;
    unsigned short line_height;
    unsigned short wrap_width;
    unsigned char default_width;
    unsigned char text_mode;
    unsigned char proportional_mode;
    unsigned char horizontal_shift;
    const char *debug_prefix;
    /* XS1 keeps the queue write cursor at +0x1c; XS2 moved it to the end of
     * the block (FontStateFromWindow.queue_cursor, FS + 0x128). */
    unsigned char unmodeled_18[8];
};

/* The partial state view shares the complete 0x20-byte retail allocation. */
typedef union FontStateStorage {
    struct FontState state;
    unsigned char bytes[0x20];
} FontStateStorage;

/*
 * Each 4-byte slot of the font print-queue buffer at fontPrintQueueBuffer (16 slots,
 * scaffold-owned splat name): link is the byte offset, from this array's
 * base, of the next queued record for this bucket (0 marks the bucket
 * empty -- xglFontFlush follows it as a chain), and selfOffset is the
 * slot's own byte offset within the array.
 */
typedef struct FontQueueSlot {
    unsigned short link;
    unsigned short selfOffset;
} FontQueueSlot;

typedef union FontPrintQueueStorage {
    unsigned long long alignment;
    FontQueueSlot slots[FONT_QUEUE_BUCKETS];
    unsigned char bytes[0x2458];
} FontPrintQueueStorage;

typedef union FontImageStorage {
    struct FontImage image;
    unsigned char bytes[0x78800];
} FontImageStorage;

typedef struct FontState FontState;

struct FontPositionCommand {
    unsigned char opcode;
    unsigned char flags;
    unsigned char x_high;
    unsigned char x_low;
    unsigned char y_high;
    unsigned char y_low;
    unsigned char ot_high;
    unsigned char ot_middle;
    unsigned char ot_low;
};

struct FontCompactPositionCommand {
    unsigned char x_high;
    unsigned char x_low;
    unsigned char y_high;
    unsigned char y_low;
    unsigned char opcode;
    unsigned char ot_high;
    unsigned char ot_middle;
    unsigned char ot_low;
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

extern unsigned char x2_spCodeParameterSizeTable[];
void x2_set_xyz(int x, int y, int ot);
void x2_xglFontPrintSub(const FontPrintArgument *list);
void x2_xglFontPrintDirectCore(const char *text);
void x2_set_ot(int ot);
extern unsigned short ascii2euc[96];
extern unsigned char x2_spcode_0[32];
extern signed char tbl_7[];
/* xglFontLoad reads the font texture files into this buffer (through fontStateFromWindow.texture_buffer). */
int xglFontCheckProportional(unsigned char row, int column);
unsigned int hex2val(signed char digit);
int x2_xglFontGetStringWidth2(const char *text, int delimiter);
/* Defined here, not with the data above: moving it before the functions that use it changes the original code or data
 * order. */
extern unsigned char x2_spCodeParameterSizeTable[8];

/*
 * The font state. The queue functions write their command bytes through queue_cursor, which
 * buffer_reset points at the end of the slot array, where the first record goes.
 */
struct FontStateFromWindow {
    void *texture_buffer;
    unsigned short flags;
    unsigned char font_selection;
    unsigned char debug_mode;
    unsigned short line_height;
    unsigned short wrap_width;
    unsigned char default_width;
    unsigned char text_mode;
    unsigned char proportional_mode;
    unsigned char horizontal_shift;
    const char *debug_prefix;
    /* "$rubyb;" marks where the base text of a ruby annotation starts. */
    const unsigned char *ruby_base;
    /* From the end of the annotation back to the end of its base text; set by "$rubys;". */
    unsigned short ruby_advance;
    /* How far the annotation is raised above the line, besides half its glyph height ("$rubyy"). */
    unsigned short ruby_offset_y;
    /* The default glyph scale in 1/16 units (FONT_SCALE_ONE each); xglFontSetTextureFilter tests both bytes at once. */
    union {
        unsigned short default_scale;
        struct {
            signed char compact_width;
            signed char compact_height;
        };
    };
    unsigned char unmodeled_1e[6];
    /* Scratch copy of one word while xglFontFitWords measures a line. */
    char word_buffer[0x100];
    unsigned char *queue_cursor;
};

static struct FontStateFromWindow fontStateFromWindow;
static FontPrintQueueStorage fontPrintQueueBuffer;
/* PORT: the anchor that was current when the record at each offset of the queue was queued
 * (x2_frame_anchor), so that the flush places each text where the element that printed it lies. */
static unsigned char fontRecordAnchor[sizeof(FontPrintQueueStorage)];
static _Alignas(16) unsigned char fontTextureBuffer[0x78800];

/* The font state. The original reached it by its place in memory, just below the queue. */
#define FONT_STATE_BLOCK() (&fontStateFromWindow)

struct FontExtCommand {
    unsigned char opcode;
    unsigned char function_high;
    unsigned char function_middle;
    unsigned char function_low;
    unsigned char argument_high;
    unsigned char argument_mid_high;
    unsigned char argument_mid_low;
    unsigned char argument_low;
};

/* xglFontPrintExtFunc's queue record: the callback command, then the byte
 * that ends the record. */
struct FontExtRecord {
    struct FontExtCommand command;
    unsigned char terminator;
};

/* xglFontDebugHex's record: FONT_OP_RESET, then FONT_OP_HEX_DIGITS as the
 * second opcode byte and the digit count and value. */
struct FontHexCommand {
    unsigned char opcode;
    unsigned char hex_opcode;
    unsigned char digits_minus_one;
    unsigned char value_high;
    unsigned char value_mid_high;
    unsigned char value_mid_low;
    unsigned char value_low;
    unsigned char terminator;
};

/* Queues the text at the given address to be printed in place (xglFontFlushCore recurses into it). */
struct FontIncludeCommand {
    unsigned char opcode;
    unsigned char text_high;
    unsigned char text_mid_high;
    unsigned char text_mid_low;
    unsigned char text_low;
};

/* The arguments a formatted print can take. */
#define FONT_PRINT_ARGUMENTS 31

/* The draw callbacks and the included texts that the queue of one frame refers to. The
 * original wrote their addresses into the queued text as bytes. The port keeps them here and
 * writes their index. */
#define FONT_QUEUED_CALLS 512
#define FONT_QUEUED_TEXTS 64
typedef struct FontQueuedCall {
    FontExtFunc function;
    void *argument;
} FontQueuedCall;
static FontQueuedCall fontQueuedCalls[FONT_QUEUED_CALLS];
static unsigned int fontQueuedCallCount;
static const unsigned char *fontQueuedTexts[FONT_QUEUED_TEXTS];
static unsigned int fontQueuedTextCount;

/* "font0.us" and "font1.us". */
extern const char x2_fontTexture0Path[];
extern const char x2_fontTexture1Path[];

void x2_xglFontDebugMode(int mode) {
    /* The original also pointed the two debug mode packets at the frame of that mode. */
    if (mode >= 0)
        fontStateFromWindow.debug_mode = mode;
}

/* Nonzero for the EUC-JP codes drawn from the font texture's own glyph rows: the whole hiragana,
 * Greek and NEC special rows, and a few symbols of rows 1 and 2. */
static int xglFontIsTextureGlyphCode(unsigned char high, unsigned char low) {
    if (low == 0) {
        return 0;
    }
    if (high == EUC_ROW_HIRAGANA || high == EUC_ROW_GREEK || high == EUC_ROW_NEC_SPECIAL) {
        return 1;
    }
    if (high == EUC_ROW_SYMBOLS &&
        (low == 0xfb || low == 0xbd || low == 0xda || low == 0xdb || low == 0xdf || low == 0xf9 || low == 0xfa)) {
        return 1;
    }
    if (high == EUC_ROW_SYMBOLS_2 && ((unsigned char)(low + 0x5e) < 3 || low == 0xf6)) {
        return 1;
    }
    return 0;
}

/* FONT_OP_EFFECT_MODE: how a glyph is drawn (cursor->effect). */
#define FONT_EFFECT_PLAIN 1
#define FONT_EFFECT_SHADOW 2
#define FONT_EFFECT_OUTLINE 3
#define FONT_EFFECT_BOLD 4

/* Alpha 0x80 is opaque on the console's scale. */
#define GS_ALPHA_OPAQUE 0x80

int x2_xglFontGetProportionalSize(int code);

/* The draw cursor of the flush. The original built it at a fixed work address. */
static FontDrawCursor fontCursor;

/* The draw state of the glyphs, as the render services take it, and the sheet it shows. */
static struct {
    ZrState state;
    int sheet;
    int changed;
} fontDraw;

/* Two-pass batch for HD font outline/shadow runs: accumulates effect quads and face quads
 * sharing one ZrState and depth so an entire run renders in 2 draw calls instead of 2N. */
#define HD_EFFECT_VERTS_MAX (2048 * 6)
#define HD_FACE_VERTS_MAX (512 * 6)

static struct {
    ZrFrame *frame;
    ZrState state;
    unsigned int depth;
    Zr2dVertex effectVerts[HD_EFFECT_VERTS_MAX];
    Zr2dVertex faceVerts[HD_FACE_VERTS_MAX];
    int effectCount;
    int faceCount;
} fontHdBatch;

static void hd_batch_flush(void) {
    if (fontHdBatch.effectCount == 0 && fontHdBatch.faceCount == 0)
        return;
    if (fontHdBatch.frame != 0) {
        if (fontHdBatch.effectCount > 0) {
            ZrState effect_state = fontHdBatch.state;
            if (effect_state.depth_test == ZR_DEPTH_GREATER)
                effect_state.depth_test = ZR_DEPTH_GEQUAL;
            zr_2d_set_state(fontHdBatch.frame, &effect_state);
            zr_2d_triangles(fontHdBatch.frame, fontHdBatch.effectVerts, fontHdBatch.effectCount);
        }
        if (fontHdBatch.faceCount > 0) {
            zr_2d_set_state(fontHdBatch.frame, &fontHdBatch.state);
            zr_2d_triangles(fontHdBatch.frame, fontHdBatch.faceVerts, fontHdBatch.faceCount);
        }
    }
    fontHdBatch.effectCount = 0;
    fontHdBatch.faceCount = 0;
    fontDraw.changed = 1;
}

#define FONT_PIXEL_CENTER 8
#define FONT_DEPTH_MASK 0xFFFFFF

static unsigned int pack_color(unsigned int red, unsigned int green, unsigned int blue, unsigned int alpha) {
    return (red & 0xff) | (green & 0xff) << 8 | (blue & 0xff) << 16 | (alpha & 0xff) << 24;
}

/* The blend of a text's blend code: the four selectors of the console's blend equation. */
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
    if (!reported[code & 0xff]) {
        reported[code & 0xff] = 1;
        zlog_write(zlog_channel("x2.font"), ZLOG_WARN,
                   "blend code 0x%02x of a text has no equivalent, drawn with the usual blend", code & 0xff);
    }
    return ZR_BLEND_NORMAL;
}

/* The alpha test of a text effect: the effects that draw copies behind the glyph only draw
 * inked pixels. */
static void state_set_effect(int effect) {
    const ZGameRunArgs *session = x2_frame_session();
    const int use_gequal =
        session != 0 && session->font_margin > 0 && effect != FONT_EFFECT_PLAIN && effect != FONT_EFFECT_BOLD;

    hd_batch_flush();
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

static void state_set_blend(const FontDrawCursor *cursor) {
    hd_batch_flush();
    fontDraw.state.blend = blend_from_code(cursor->alpha_abcd);
    fontDraw.state.fixed_alpha = cursor->alpha_fix;
    fontDraw.changed = 1;
}

/* The state every flush starts with. */
static void state_reset(FontDrawCursor *cursor) {
    hd_batch_flush();
    zr_state_default(&fontDraw.state);
    fontDraw.state.fixed_alpha = 0;
    fontDraw.state.filter_linear = 0;
    fontDraw.state.clamp_u = 1;
    fontDraw.state.clamp_v = 1;
    fontDraw.state.texture_function = ZR_TFX_MODULATE;
    fontDraw.state.color_mask = ZR_WRITE_ALL;
    fontDraw.state.mask_test = ZR_MASKTEST_NONE;
    state_set_blend(cursor);
    if (fontStateFromWindow.debug_mode) {
        fontDraw.state.texture_alpha = 0;
        fontDraw.state.depth_test = ZR_DEPTH_ALWAYS;
        fontDraw.state.depth_write = 0;
        fontDraw.state.alpha_test = ZR_ATEST_ALWAYS;
    } else {
        fontDraw.state.texture_alpha = 1;
        fontDraw.state.depth_write = 1;
        state_set_effect(cursor->effect);
    }
    fontDraw.changed = 1;
}

/* Makes the state current for a glyph of the given sheet. A button symbol of the Xbox set
 * (symbol not -1) is drawn from the sheet's copy with the Xbox buttons. False when nothing can be
 * drawn. */
static int state_apply(FontDrawCursor *cursor, int sheet, int symbol) {
    ZrImage *image = symbol >= 0 ? x2_symbols_font_image(sheet) : 0;

    if (image == 0)
        image = x2_font_twin_image(sheet);

    if (image == 0 || cursor->frame == 0)
        return 0;
    {
        /* The rectangle the text is limited to (gr_screen.c): the callbacks of a print set it between glyphs. */
        ZrState limited = fontDraw.state;

        x2_grScissorApply(&limited);
        if (limited.scissor_enable != fontDraw.state.scissor_enable ||
            memcmp(limited.scissor, fontDraw.state.scissor, sizeof(limited.scissor)) != 0) {
            hd_batch_flush();
            fontDraw.state.scissor_enable = limited.scissor_enable;
            memcpy(fontDraw.state.scissor, limited.scissor, sizeof(limited.scissor));
            fontDraw.changed = 1;
        }
    }
    if (fontDraw.changed || fontDraw.sheet != sheet || fontDraw.state.texture.image != image) {
        hd_batch_flush();
        /* The original wrote the frame's alpha as computed, and the top bit of that alpha is
         * the mask of the render services. With the alpha test on, only inked pixels are
         * drawn: their alpha is the cursor's. Without it the mask follows each pixel's alpha. */
        if (fontDraw.state.alpha_test == ZR_ATEST_GREATER || !fontDraw.state.texture_alpha)
            fontDraw.state.mask_write = cursor->alpha >= GS_ALPHA_OPAQUE ? ZR_MASK_SET : ZR_MASK_CLEAR;
        else
            fontDraw.state.mask_write = ZR_MASK_FROM_ALPHA;
        fontDraw.state.texture.kind = ZR_TEXTURE_IMAGE;
        fontDraw.state.texture.image = image;
        fontDraw.sheet = sheet;
        fontDraw.changed = 0;
        zr_2d_set_state(cursor->frame, &fontDraw.state);
    }
    return 1;
}

/* One corner of a glyph: screen coordinates with four fraction bits, without the offset of the
 * console's drawing space, and sheet coordinates in sixteenths of a texel. */
static void glyph_corner(const FontDrawCursor *cursor, Zr2dVertex *vertex, unsigned int x, unsigned int y, int u,
                         int v, unsigned int depth, unsigned int rgba, int sheet_width, int sheet_height) {
    vertex->x = (int)(x - cursor->offset_x * 16u) + FONT_PIXEL_CENTER;
    vertex->y = (int)(y - cursor->offset_y * 16u) + FONT_PIXEL_CENTER;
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

/* 12 evenly spaced unit circle directions (k * 30 deg), scaled by 256 for smooth HD outlines. */
static const short fontHdOutlineRing[12][2] = {
    {256, 0},   {222, 128},   {128, 222},   {0, 256},    {-128, 222}, {-222, 128},
    {-256, 0},  {-222, -128}, {-128, -222}, {0, -256},   {128, -222}, {222, -128},
};

/* Appends a glyph quad as two triangles (bypassing zr_2d_sprite's unit_texels console-pixel snap)
 * so sub-console-pixel HD outline offsets stay smooth at high internal resolutions. */
static void sprite_write_triangles(const FontDrawCursor *cursor, const struct FontSprite *sprite, Zr2dVertex quad[6]) {
    Zr2dVertex a;
    Zr2dVertex b;
    Zr2dVertex c;
    Zr2dVertex d;

    glyph_corner(cursor, &a, sprite->left, sprite->top, sprite->u0, sprite->v0, sprite->depth, sprite->rgba,
                 sprite->sheet_width, sprite->sheet_height);
    glyph_corner(cursor, &d, sprite->right, sprite->bottom, sprite->u1, sprite->v1, sprite->depth, sprite->rgba,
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
}

static void sprite_put(const FontDrawCursor *cursor, const struct FontSprite *sprite) {
    Zr2dVertex corners[2];

    glyph_corner(cursor, &corners[0], sprite->left, sprite->top, sprite->u0, sprite->v0, sprite->depth, sprite->rgba,
                 sprite->sheet_width, sprite->sheet_height);
    glyph_corner(cursor, &corners[1], sprite->right, sprite->bottom, sprite->u1, sprite->v1, sprite->depth,
                 sprite->rgba, sprite->sheet_width, sprite->sheet_height);
    zr_2d_sprite(cursor->frame, corners);
}

int x2_xglFontGetKanjiClutUV(int code, int *clut) {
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
        *clut = ((row >> 5) << 12) + 0x1004;
    }
    return ((row & 0x1f) * 0x01800000) + (first_range_or_texture_column * 0x140);
}

/* FONT_OP_STYLE argument bits, and the cursor flags they set. */
#define FONT_STYLE_PROPORTIONAL 1
#define FONT_STYLE_WIDE_ASCII 2
#define FONT_CURSOR_COMPACT 1
#define FONT_CURSOR_PROPORTIONAL 2
#define FONT_CURSOR_WIDE_ASCII 4
/* $han "n2" mode: 8x8 glyphs keep their native size and are not doubled by xglFontFlushSub. */
#define FONT_CURSOR_NATIVE_8X8 8
/* Set between "$rubyb;" and "$rubye;": the base text of a ruby annotation was marked. */
#define FONT_CURSOR_RUBY 0x10
#define FONT_CURSOR_STYLE_CLEAR (~(FONT_CURSOR_COMPACT | FONT_CURSOR_PROPORTIONAL | FONT_CURSOR_WIDE_ASCII) & 0xff)


/* GS TEST_1 values: depth test GREATER, plus alpha test GREATER than 0 for the drawn effects. */

#define FONT_COLOR_NEUTRAL 0x80
#define FONT_ALPHA_NEUTRAL 0x80

#define FONT_SCALE_ONE 16
#define FONT_SCALE_PAIR_ONE ((FONT_SCALE_ONE << 16) | FONT_SCALE_ONE)
#define FONT_DEFAULT_SCALE_ONE ((FONT_SCALE_ONE << 8) | FONT_SCALE_ONE)
/* The two texture-filter packets: 1:1 glyphs and scaled glyphs. */

/* Selects the texture filter for the cursor's own scale (mode != 0) or the font state's default scale. */
void x2_xglFontSetTextureFilter(FontDrawCursor *cursor, int mode) {
    int scaled;

    if (mode == 0) {
        scaled = fontStateFromWindow.default_scale != FONT_DEFAULT_SCALE_ONE;
    } else {
        scaled = cursor->scale_x != FONT_SCALE_ONE || cursor->scale_y != FONT_SCALE_ONE;
    }
    /* Glyphs at their own size are drawn texel for pixel, scaled ones with bilinear filtering. */
    hd_batch_flush();
    fontDraw.state.filter_linear = scaled ? 1 : 0;
    fontDraw.changed = 1;
}

void x2_set_ot(int ot) {
    struct FontStateFromWindow *state = FONT_STATE_BLOCK();
    FontQueueSlot *slot = &fontPrintQueueBuffer.slots[((ot >> 22) & 0x3c) / 4];
    unsigned char *queue_bytes = (unsigned char *)&fontPrintQueueBuffer;
    unsigned short offset = state->queue_cursor - queue_bytes;
    unsigned char *previous = queue_bytes + slot->selfOffset;

    previous[0] = offset;
    previous[1] = offset >> 8;
    slot->selfOffset = offset;
    fontRecordAnchor[offset] = (unsigned char)x2_frame_anchor();
    state->queue_cursor[0] = 0;
    state->queue_cursor[1] = 0;
    state->queue_cursor += 2;
}

void x2_set_xyz(int x, int y, int ot) {
    x2_set_ot(ot);
    if ((unsigned int)x >= FONT_COMPACT_X_LIMIT || y < 0 || y >= FONT_COMPACT_Y_LIMIT) {
        struct FontPositionCommand *command = (struct FontPositionCommand *)fontStateFromWindow.queue_cursor;

        command->opcode = FONT_OP_POSITION;
        command->flags = 7;
        command->x_high = x >> 8;
        command->x_low = x;
        command->y_high = y >> 8;
        command->y_low = y;
        command->ot_high = ot >> 16;
        command->ot_middle = ot >> 8;
        command->ot_low = ot;
        fontStateFromWindow.queue_cursor += sizeof(*command);
    } else {
        struct FontCompactPositionCommand *command =
            (struct FontCompactPositionCommand *)fontStateFromWindow.queue_cursor;

        command->x_high = (x >> 8) + FONT_OP_POS_X_0;
        command->x_low = x;
        command->y_high = (y >> 8) + FONT_OP_POS_Y_0;
        command->y_low = y;
        command->opcode = FONT_OP_DEPTH;
        command->ot_high = ot >> 16;
        command->ot_middle = ot >> 8;
        command->ot_low = ot;
        fontStateFromWindow.queue_cursor += sizeof(*command);
    }
}

int x2_xglFontGetSPcodeSize(int code, const unsigned char *text) {
    unsigned char size;

    code &= 0xff;
    size = x2_spcode_0[code];

    if (size == 255) {
        switch (code) {
        case FONT_OP_POSITION: {
            unsigned char parameter_sizes[8];
            unsigned char flags = text[1];
            int bit;

            __builtin_memcpy(parameter_sizes, x2_spCodeParameterSizeTable, sizeof(parameter_sizes));
            size = 1;
            for (bit = 0; bit < 8; bit++) {
                if (flags & 1) {
                    size += parameter_sizes[bit];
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

/*
 * Expands a printf-style argument list (format string first) into the print queue: control codes are
 * copied with their parameters, "%b", "%d", "%x" and "%f" become FONT_OP_NUMBER commands, "%s" and "%c"
 * are copied in place, "%$" and "%%" queue the character itself. X1's function plus the "%$" case; the
 * shared numeric tail keeps X1's goto: the original sets only the radix
 * in each of the three cases (li in the branch delay slots) and runs one shared body. Three inlined copies, a
 * helper call or a radix expression in one case all change the size or the switch layout.
 */
/*
 * The Xbox names of the buttons in the text just queued from start, which ends with its zero at
 * the queue cursor (x2_symbols.h). Only the characters between the commands change (a line break
 * is one of the characters, so that a name split over two lines is found), and the text
 * never grows; the cursor moves back by what it lost. The text was measured before it was queued,
 * so this changes the picture alone.
 */
#define FONT_WORDS_BYTES 1024

static void queue_button_words(unsigned char *start) {
    unsigned char *read = start, *write = start;
    unsigned char *end = fontStateFromWindow.queue_cursor - 1;

    while (read < end) {
        if (*read < 32 && *read != '\n') {
            int size = x2_xglFontGetSPcodeSize(*read, read) + 1;

            memmove(write, read, (size_t)size);
            write += size;
            read += size;
        } else {
            unsigned char *run = read;
            char words[FONT_WORDS_BYTES];
            size_t length;

            while (read < end && (*read >= 32 || *read == '\n'))
                read++;
            length = (size_t)(read - run);
            if (length < sizeof(words)) {
                length = x2_symbols_words((const char *)run, length, words, sizeof(words));
                memcpy(write, words, length);
            } else {
                memmove(write, run, length);
            }
            write += length;
        }
    }
    *write++ = 0;
    fontStateFromWindow.queue_cursor = write;
}

void x2_xglFontPrintSub(const FontPrintArgument *list) {
    const char *text = list[0].text;
    unsigned char ahead = *text;
    unsigned char *queued = fontStateFromWindow.queue_cursor;

    list++;
    for (;;) {
        unsigned int code;

        if (*text == 0) {
            break;
        }
        code = *text & 0xff;

        if (code < 32) {
            int remaining = x2_xglFontGetSPcodeSize(code, (const unsigned char *)text);

            for (; remaining >= 0; remaining--) {
                *fontStateFromWindow.queue_cursor++ = *text++;
            }
        } else if (code == '%') {
            int width = 0;
            unsigned int radix;

            text++;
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
                    unsigned long long value = (unsigned int)list[0].integer;
                    struct FontNumericCommand *command = (struct FontNumericCommand *)fontStateFromWindow.queue_cursor;

                    list++;
                    if (width == 0) {
                        width = 1;
                    }
                    command->opcode = FONT_OP_NUMBER;
                    command->radix = radix;
                    command->digits_minus_one = (unsigned char)(width - 1);
                    command->value_high = value >> 24;
                    command->value_mid_high = value >> 16;
                    command->value_mid_low = value >> 8;
                    command->value_low = value;
                    fontStateFromWindow.queue_cursor += sizeof(*command);
                } break;
                case 'f': {
                    float value = dptofp(list[0].real);
                    unsigned int bits = zgs_vec_float_bits(value);
                    struct FontNumericCommand *command = (struct FontNumericCommand *)fontStateFromWindow.queue_cursor;

                    list++;
                    command->opcode = FONT_OP_NUMBER;
                    command->radix = FONT_NUMERIC_FLOAT;
                    command->digits_minus_one = 0xff;
                    command->value_high = bits >> 24;
                    command->value_mid_high = bits >> 16;
                    command->value_mid_low = bits >> 8;
                    command->value_low = bits;
                    fontStateFromWindow.queue_cursor += sizeof(*command);
                } break;
                case 's': {
                    const unsigned char *string = (const unsigned char *)list[0].text;

                    list++;
                    while (string != 0 && *string != 0) {
                        *fontStateFromWindow.queue_cursor++ = *string++;
                    }
                    break;
                }
                case 'c':
                    code = (unsigned char)list[0].integer;
                    list++;
                    /* fall through */
                case '$':
                case '%': *fontStateFromWindow.queue_cursor++ = code; break;
                default: break;
                }
                break;
            }
        } else {
            text++;
            *fontStateFromWindow.queue_cursor++ = ahead;
        }
        ahead = *text;
    }
    *fontStateFromWindow.queue_cursor++ = 0;
    if (x2_symbols_xbox())
        queue_button_words(queued);
}

void x2_xglFontPrintDirectCore(const char *text) {
    unsigned char *queued = fontStateFromWindow.queue_cursor;

    if (text == 0) {
        return;
    }
    while (*text != 0) {
        unsigned char code = *text;

        if (code < 32) {
            int remaining = x2_xglFontGetSPcodeSize(code, (const unsigned char *)text);

            while (remaining > 0) {
                *fontStateFromWindow.queue_cursor++ = *text++;
                remaining--;
            }
        }
        *fontStateFromWindow.queue_cursor++ = *text++;
    }
    *fontStateFromWindow.queue_cursor++ = 0;
    if (x2_symbols_xbox())
        queue_button_words(queued);
}

void x2_xglFontPrintf(int x, int y, unsigned int ot, const FontPrintArgument *arg) {
    if (FONT_STATE_FLAGS & FONT_STATE_ENABLED & 0xFFFF) {
        x2_set_xyz(x, y, ot);
        x2_xglFontPrintSub(arg);
    }
}

void x2_xglFontPrint(int x, int y, unsigned int ot, const char *text) {
    if (FONT_STATE_FLAGS & FONT_STATE_ENABLED & 0xFFFF) {
        x2_set_xyz(x, y, ot);
        x2_xglFontPrintDirectCore(text);
    }
}

void x2_xglFontPrintDirect(const char *text) {
    x2_xglFontPrintDirectOT(0, text);
}

void x2_xglFontPrintDirectOT(int ot, const char *text) {
    if (FONT_STATE_FLAGS & FONT_STATE_ENABLED & 0xFFFF) {
        x2_set_ot(ot);
        x2_xglFontPrintDirectCore(text);
    }
}

void x2_xglFontPrintExtFunc(int ot, FontExtFunc function, void *argument) {
    struct FontStateFromWindow *state = &fontStateFromWindow;
    struct FontExtRecord *record;
    unsigned int call;

    if (state->flags & FONT_STATE_ENABLED & 0xffff) {
        if (fontQueuedCallCount >= FONT_QUEUED_CALLS) {
            zlog_write(zlog_channel("x2.font"), ZLOG_WARN, "too many draw callbacks in one frame, one is dropped");
            return;
        }
        call = fontQueuedCallCount++;
        fontQueuedCalls[call].function = function;
        fontQueuedCalls[call].argument = argument;
        x2_set_ot(ot);
        record = (struct FontExtRecord *)fontStateFromWindow.queue_cursor;
        record->command.opcode = FONT_OP_CALLBACK;
        record->command.function_high = call >> 16;
        record->command.function_middle = call >> 8;
        record->command.function_low = call;
        record->command.argument_high = 0;
        record->command.argument_mid_high = 0;
        record->command.argument_mid_low = 0;
        record->command.argument_low = 0;
        record->terminator = 0;
        fontStateFromWindow.queue_cursor += sizeof(*record);
    }
}

/* Sets the text that is put before every debug line, or none for null. */
void x2_xglFontDebugPrefixSet(const char *debug_prefix) {
    fontStateFromWindow.debug_prefix = debug_prefix;
}

/* Reads the arguments of a formatted print from a variable argument list into typed records:
 * the conversions of the format say what each argument is. */
static void collect_arguments(const char *text, va_list arguments, FontPrintArgument *out, int limit) {
    int count = 0;

    while (*text != 0 && count < limit) {
        unsigned int code = *text & 0xff;

        if (code < 32) {
            /* The operands may hold zero bytes, so the code is stepped over as a whole. */
            text += x2_xglFontGetSPcodeSize(code, (const unsigned char *)text) + 1;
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

void x2_xglFontDebugPrintf(int x, int y, const char *format, ...) {
    FontPrintArgument arguments[FONT_PRINT_ARGUMENTS + 1];

    if ((fontStateFromWindow.flags & (FONT_STATE_ENABLED | FONT_STATE_DEBUG_PRINT)) ==
        (FONT_STATE_ENABLED | FONT_STATE_DEBUG_PRINT)) {
        va_list list;

        memset(arguments, 0, sizeof(arguments));
        arguments[0].text = format;
        va_start(list, format);
        collect_arguments(format, list, arguments + 1, FONT_PRINT_ARGUMENTS);
        va_end(list);
        if (fontStateFromWindow.debug_mode == 0) {
            x <<= 1;
            y <<= 1;
        }
        x2_set_xyz(x, y, -1);
        /* A text set with xglFontDebugPrefixSet is queued as an include in place of the reset,
         * so it prefixes every debug line. */
        if (fontStateFromWindow.debug_prefix != 0 && fontQueuedTextCount < FONT_QUEUED_TEXTS) {
            struct FontIncludeCommand *command = (struct FontIncludeCommand *)fontStateFromWindow.queue_cursor;
            unsigned int text = fontQueuedTextCount++;

            fontQueuedTexts[text] = (const unsigned char *)fontStateFromWindow.debug_prefix;
            command->opcode = FONT_OP_INCLUDE;
            command->text_high = text >> 24;
            command->text_mid_high = text >> 16;
            command->text_mid_low = text >> 8;
            command->text_low = text;
            fontStateFromWindow.queue_cursor += sizeof(*command);
        } else {
            *fontStateFromWindow.queue_cursor++ = FONT_OP_RESET;
        }
        x2_xglFontPrintSub(arguments);
    }
}

void x2_xglFontDebugHex(int x, int y, unsigned int value, int digits) {
    struct FontStateFromWindow *state = &fontStateFromWindow;
    struct FontHexCommand *command;

    if ((state->flags & (FONT_STATE_ENABLED | FONT_STATE_DEBUG_PRINT)) ==
            (FONT_STATE_ENABLED | FONT_STATE_DEBUG_PRINT) &&
        digits != 0) {
        if (state->debug_mode == 0) {
            x <<= 1;
            y <<= 1;
        }
        x2_set_xyz(x, y, -1);
        command = (struct FontHexCommand *)fontStateFromWindow.queue_cursor;
        command->opcode = FONT_OP_RESET;
        command->hex_opcode = FONT_OP_HEX_DIGITS;
        command->digits_minus_one = digits - 1;
        command->value_high = value >> 24;
        command->value_mid_high = value >> 16;
        command->value_mid_low = value >> 8;
        command->value_low = value;
        command->terminator = 0;
        fontStateFromWindow.queue_cursor += sizeof(*command);
    }
}

/* Advance of each printable ASCII character (32..127) in the debug font. */
extern int x2_fontAsciiWidthTable[];

int x2_xglFontParseNumber(const char **cursor, int *value);
unsigned short x2_xglFontAscii2Euc(signed char character, unsigned char **text);
unsigned int x2_xglFontGetDebugCell(unsigned char high, unsigned char low);
unsigned short x2_xglFontGetGlyphIndex(unsigned char high, unsigned char low);

int x2_xglFontGetStringWidth2(const char *text, int delimiter) {
    int width = 0;
    int compact = 0;
    int first = 1;
    unsigned char high;

    if (text == 0) {
        return 0;
    }
    while (*text != 0 && (high = *text, !(!first && delimiter != 0 && high == ' '))) {
        unsigned char low;

        if (high == '$') {
            if (text[1] == 'p' && text[2] == 'r' && text[3] == 'o' && text[4] == 'p') {
                fontStateFromWindow.text_mode &= ~FONT_MODE_PROP;
                fontStateFromWindow.text_mode |= text[5] & FONT_MODE_PROP;
            } else if (text[1] == 'h' && text[2] == 'a' && text[3] == 'n') {
                fontStateFromWindow.text_mode &= ~FONT_MODE_HAN;
                fontStateFromWindow.text_mode |= (text[4] & 1) << 1;
            } else if (text[1] == 'x' && text[2] == 'x') {
                if (text[3] == '1' && text[4] == ',') {
                    const char *number = text + 5;
                    int value;

                    x2_xglFontParseNumber(&number, &value);
                    fontStateFromWindow.default_width = value;
                }
                if (text[3] == '3' && text[4] == ',') {
                    const char *number = text + 5;
                    int value;

                    x2_xglFontParseNumber(&number, &value);
                    fontStateFromWindow.proportional_mode = value;
                }
            } else if (text[1] == 'r' && text[2] == 'u' && text[3] == 'b' && text[4] == 'y' && text[5] == 's' &&
                       text[6] == ';') {
                const unsigned char *scan = (const unsigned char *)text + 7;

                while (*scan != 0) {
                    if (scan[0] == '$' && scan[1] == 'r' && scan[2] == 'u' && scan[3] == 'b' && scan[4] == 'y' &&
                        scan[5] == 'e' && scan[6] == ';') {
                        text = (const char *)scan;
                        break;
                    }
                    if (*scan < 0x20) {
                        scan += x2_xglFontGetSPcodeSize(*scan, scan + 1);
                    }
                    scan++;
                }
            }
            do {
                high = *text++;
            } while (high != ';');
        } else if (high < 0x20) {
            switch (high) {
            case FONT_OP_CONFIG:
                switch (text[2]) {
                case 2: fontStateFromWindow.default_width = text[3]; break;
                case 4: fontStateFromWindow.proportional_mode = text[3]; break;
                }
                break;
            case FONT_OP_COMPACT: compact = text[1]; break;
            case FONT_OP_STYLE: fontStateFromWindow.text_mode = text[1]; break;
            }
            text += x2_xglFontGetSPcodeSize(high, (const unsigned char *)text) + 1;
        } else {
            if (high < 0xa0) {
                if ((signed char)high >= 0) {
                    if (!(fontStateFromWindow.text_mode & FONT_MODE_HAN)) {
                        width += x2_release_is_japanese() ? 16 : x2_fontAsciiWidthTable[high - 32];
                        text++;
                        first = 0;
                        continue;
                    }
                }
            }
            if ((signed char)high >= 0) {
                unsigned short code = x2_xglFontAscii2Euc(high, (unsigned char **)&text);
                low = code;
                high = code >> 8;
                text++;
            } else {
                low = text[1];
                if (x2_release_is_japanese() || xglFontIsTextureGlyphCode(high, low)) {
                    text += 2;
                } else {
                    text++;
                    low = high + 0x80;
                    high = 0xa9;
                }
            }
            if (compact) {
                if (x2_xglFontGetDebugCell(high, low) & 0x20000000) {
                    width += (fontStateFromWindow.compact_width * 5) >> 4;
                }
                width += (fontStateFromWindow.compact_width * 8) >> 4;
            } else {
                int index = x2_xglFontGetGlyphIndex(high, low);
                int prop_limit = x2_release_is_japanese() ? FONT_PROPORTIONAL_GLYPHS_JP : FONT_PROPORTIONAL_GLYPHS;
                if ((fontStateFromWindow.text_mode & FONT_MODE_PROP) && index < prop_limit) {
                    unsigned int bounds = x2_xglFontGetProportionalSize(index);
                    width += ((bounds >> 8) & 0xff) - (bounds & 0xff) + 1;
                } else {
                    width += FONT_GLYPH_ADVANCE;
                }
            }
        }
        first = 0;
    }
    return width;
}

int x2_xglFontGetStringWidth(const char *text) {
    return x2_xglFontGetStringWidth2(text, 0);
}

/*
 * Copies the next unit of `text` into `word` (the font state's word buffer when null): any control
 * codes with their parameters and "$...;" commands (a "$rubys;" block up to its "$rubye"), then one
 * character of one or two bytes. Stores the bytes taken in *length (if given) and returns the text
 * after them.
 */
const char *x2_xglFontCopyTextUnit(char *word, const char *text, int *length) {
    const unsigned char *cursor = (const unsigned char *)text;
    unsigned char high;

    if (word == 0) {
        word = fontStateFromWindow.word_buffer;
    }
    while (*cursor != 0) {
        if (*cursor == '$') {
            if (cursor[1] == 'r' && cursor[2] == 'u' && cursor[3] == 'b' && cursor[4] == 'y' && cursor[5] == 's' &&
                cursor[6] == ';') {
                const unsigned char *scan = cursor + 7;

                while (*scan != 0) {
                    if (scan[0] == '$' && scan[1] == 'r' && scan[2] == 'u' && scan[3] == 'b' && scan[4] == 'y' &&
                        scan[5] == 'e' && scan[6] == ';') {
                        cursor = scan;
                        break;
                    }
                    if (*scan < 0x20) {
                        scan += x2_xglFontGetSPcodeSize(*scan, scan + 1);
                    }
                    scan++;
                }
            }
            while (*cursor != ';') {
                *word++ = *cursor++;
            }
        } else if (*cursor < 0x20) {
            int remaining = x2_xglFontGetSPcodeSize(*cursor, cursor);

            while (remaining >= 0) {
                *word++ = *cursor++;
                remaining--;
            }
        } else {
            int wide;

            high = *cursor;
            wide = x2_release_is_japanese() ? (high >= 0xA0) : xglFontIsTextureGlyphCode(high, cursor[1]);
            *word = high;
            if (wide) {
                word[1] = cursor[1];
                cursor += 2;
            } else {
                cursor++;
            }
            break;
        }
    }
    if (length != 0) {
        *length = (const char *)cursor - text;
    }
    return (const char *)cursor;
}

/*
 * Measures `text` word by word until the next word would pass *width; stores the width reached
 * and returns the number of bytes that fit.
 */
int x2_xglFontFitWords(const char *text, int *width) {
    const char *cursor = text;
    int total = 0;

    while (*cursor != 0) {
        int length;
        const char *next = x2_xglFontCopyTextUnit(fontStateFromWindow.word_buffer, cursor, &length);

        fontStateFromWindow.word_buffer[length] = 0;
        total += x2_xglFontGetStringWidth2(fontStateFromWindow.word_buffer, 0);
        if (*width < total) {
            break;
        }
        cursor = next;
    }
    *width = total;
    return cursor - text;
}

/*
 * Reads a hex number up to ';' or ',' and moves the text cursor past the delimiter; returns 0 on any
 * other character. Upper-case digits come out wrong in the original: they take 'a' - 'A' off
 * instead of adding it before the lower-case step.
 */
int x2_xglFontParseHex(const char **cursor, int *value) {
    const unsigned char *text = (const unsigned char *)*cursor;
    unsigned int result = 0;
    unsigned char ch = *text++;

    while (ch != ';' && ch != ',') {
        result = (result << 4) + ch;
        switch (ch) {
        case '0':
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7':
        case '8':
        case '9': result -= '0'; break;
        case 'A':
        case 'B':
        case 'C':
        case 'D':
        case 'E':
        case 'F':
            result -= 'a' - 'A';
            /* fall through */
        case 'a':
        case 'b':
        case 'c':
        case 'd':
        case 'e':
        case 'f': result -= 'a' - 10; break;
        default: return 0;
        }
        ch = *text++;
    }
    *value = result;
    *cursor = (const char *)text;
    return 1;
}

/*
 * Reads a number up to ';' or ',' and moves the text cursor past the delimiter: an optional sign, then
 * decimal digits or "0x" and a hex number (xglFontParseHex). Returns 0 on any other character.
 */
int x2_xglFontParseNumber(const char **cursor, int *value) {
    const unsigned char *text = (const unsigned char *)*cursor;
    int sign = 1;
    int result = 0;
    unsigned char ch;

    switch (text[0]) {
    case '-':
        sign = -1;
        /* fall through */
    case '+': text++; break;
    case '0':
    case '1':
    case '2':
    case '3':
    case '4':
    case '5':
    case '6':
    case '7':
    case '8':
    case '9': break;
    default: return 0;
    }
    if (text[0] == '0' && text[1] == 'x') {
        *cursor = (const char *)(text + 2);
        if (!x2_xglFontParseHex(cursor, &result)) {
            return 0;
        }
        *value = sign * result;
        return 1;
    }
    ch = *text++;
    while (ch != ';' && ch != ',') {
        if ((unsigned char)(ch - '0') >= 10) {
            return 0;
        }
        result = result * 10 + ch - '0';
        ch = *text++;
    }
    *cursor = (const char *)text;
    *value = sign * result;
    return 1;
}

/* Inline position command: the letter before the number picks x (also the line origin), y or depth. */
int x2_xglFontCmdAx(FontDrawCursor *cursor, const char **text) {
    const char *next = *text;
    unsigned char axis = next[-1];
    int value;

    if (!x2_xglFontParseNumber(&next, &value)) {
        return 0;
    }
    switch (axis) {
    case 'x':
        cursor->x = value;
        cursor->origin_x = value;
        break;
    case 'y': cursor->y = value; break;
    case 'z': cursor->depth = value; break;
    default: return 0;
    }
    *text = next;
    return 1;
}

/* Inline move command: adds the number to x or y, picked by the letter before it. */
int x2_xglFontCmdRx(FontDrawCursor *cursor, const char **text) {
    const char *next = *text;
    unsigned char axis = next[-1];
    int value;

    if (!x2_xglFontParseNumber(&next, &value)) {
        return 0;
    }
    switch (axis) {
    case 'x': cursor->x += value; break;
    case 'y': cursor->y += value; break;
    default: return 0;
    }
    *text = next;
    return 1;
}

/* GS state packet of the inline reset (4 quadwords). */

/*
 * Inline "init" / "save" / "load" command: resets the draw cursor (colour, effect, blend, scale,
 * style) and the font state defaults of xglFontInitial, then skips the ';'.
 */
int x2_xglFontCmdInit(FontDrawCursor *cursor, const char **text) {
    cursor->red = cursor->green = cursor->blue = FONT_COLOR_NEUTRAL;
    cursor->effect = FONT_EFFECT_PLAIN;
    cursor->flags &= FONT_CURSOR_STYLE_CLEAR;
    cursor->effect_x = 1;
    cursor->alpha = FONT_ALPHA_NEUTRAL;
    cursor->effect_y = 1;
    cursor->effect_red = 0;
    cursor->effect_green = 0;
    cursor->effect_blue = 0;
    cursor->alpha_abcd = 0;
    cursor->alpha_fix = 0;
    cursor->scale_x = FONT_SCALE_ONE;
    cursor->scale_y = FONT_SCALE_ONE;
    if (!fontStateFromWindow.debug_mode) {
        /* Nearest filtering, no alpha test and the usual blend. */
        fontDraw.state.filter_linear = 0;
        state_set_effect(FONT_EFFECT_PLAIN);
        state_set_blend(cursor);
    }
    fontStateFromWindow.line_height = 24;
    fontStateFromWindow.default_width = 4;
    fontStateFromWindow.proportional_mode = 0;
    fontStateFromWindow.horizontal_shift = 0;
    fontStateFromWindow.wrap_width = 0;
    fontStateFromWindow.compact_width = 16;
    fontStateFromWindow.compact_height = 16;
    fontStateFromWindow.ruby_offset_y = 2;
    (*text)++;
    return 1;
}

/* Inline colour command "col": reads a 0xBBGGRR value after the text cursor into the draw colour. */
int x2_xglFontCmdCol(FontDrawCursor *cursor, const char **text) {
    const char *next = *text;
    const char *end;
    int value;

    if (!x2_xglFontParseHex(&next, &value)) {
        return 0;
    }
    end = next;
    cursor->blue = (unsigned int)value >> 16;
    cursor->green = (unsigned int)value >> 8;
    cursor->red = value;
    *text = end;
    return 1;
}

/* Inline effect command: "N;" with N = 0..3 selects the glyph effect and its TEST_1 setting. */
int x2_xglFontCmdBg(FontDrawCursor *cursor, const char **text) {
    const unsigned char *next = (const unsigned char *)*text;
    int digit;

    if (next[1] == ';') {
        digit = next[0];
        if (digit < '4') {
            if (digit >= '0') {
                *text = (const char *)(next + 2);
                cursor->effect = next[0] - '0';
                state_set_effect(cursor->effect);
                return 1;
            }
        }
    }
    return 0;
}

/* Inline shadow command: "x,y,0xBBGGRR;" sets the effect offset and colour. Same local record as zoom. */
int x2_xglFontCmdShadow(FontDrawCursor *cursor, const char **text) {
    struct {
        const char *next;
        int x;
        int y;
        int color;
    } work;

    work.next = *text;
    if (!x2_xglFontParseNumber(&work.next, &work.x)) {
        return 0;
    }
    if (!x2_xglFontParseNumber(&work.next, &work.y)) {
        return 0;
    }
    if (!x2_xglFontParseHex(&work.next, &work.color)) {
        return 0;
    }
    cursor->effect_x = work.x;
    cursor->effect_y = work.y;
    cursor->effect_red = work.color;
    cursor->effect_green = (unsigned int)work.color >> 8;
    cursor->effect_blue = (unsigned int)work.color >> 16;
    *text = work.next;
    return 1;
}

/*
 * Inline blend command: six numbers A, B, C, D (2 bits each of ALPHA_1), the mode byte and the
 * alpha value; writes ALPHA_1 at once.
 */
int x2_xglFontCmdAlpha(FontDrawCursor *cursor, const char **text) {
    int values[6];
    const char *next = *text;
    int index;

    for (index = 0; index < 6; index++) {
        if (!x2_xglFontParseNumber(&next, &values[index])) {
            return 0;
        }
    }
    *text = next;
    cursor->alpha_abcd = values[0] + (values[1] << 2) + (values[2] << 4) + (values[3] << 6);
    cursor->alpha_fix = values[4];
    cursor->alpha = values[5];
    state_set_blend(cursor);
    return 1;
}

/*
 * Inline zoom command: "x;" or "x,y;" sets the glyph scale (1/16 units) and picks the texture filter.
 * The parse cursor and the parsed values are one local record: the parsers take their addresses, and
 * only as members of one object do the reloads after the calls match the original.
 */
int x2_xglFontCmdZoom(FontDrawCursor *cursor, const char **text) {
    struct {
        const char *next;
        int scale_x;
        int scale_y;
    } work;

    work.next = *text;
    if (!x2_xglFontParseNumber(&work.next, &work.scale_x)) {
        return 0;
    }
    if (((const unsigned char *)work.next)[-1] == ';') {
        work.scale_y = work.scale_x;
    } else if (!x2_xglFontParseNumber(&work.next, &work.scale_y)) {
        return 0;
    }
    *text = work.next;
    cursor->scale_x = work.scale_x;
    cursor->scale_y = work.scale_y;
    x2_xglFontSetTextureFilter(cursor, 1);
    return 1;
}

/*
 * Inline "xx" command: "N,value;" sets a font state default (0 line height, 1 default width,
 * 2 character spacing, 3 proportional mode, 4 horizontal shift); "5,u;" or "5,u,v;" writes
 * CLAMP_1 with a repeat mask per axis (bit 7: masked with a random value), like FONT_OP_EFFECT_PACKET.
 */
int x2_xglFontCmdXx(FontDrawCursor *cursor, const char **text) {
    const char *next = *text;
    int value;

    if (!x2_xglFontParseNumber(&next, &value)) {
        return 0;
    }
    switch (value) {
    case 0:
        if (!x2_xglFontParseNumber(&next, &value)) {
            return 0;
        }
        fontStateFromWindow.line_height = value;
        break;
    case 1:
        if (!x2_xglFontParseNumber(&next, &value)) {
            return 0;
        }
        fontStateFromWindow.default_width = value;
        break;
    case 2:
        if (!x2_xglFontParseNumber(&next, &value)) {
            return 0;
        }
        fontStateFromWindow.wrap_width = value;
        break;
    case 3:
        if (!x2_xglFontParseNumber(&next, &value)) {
            return 0;
        }
        fontStateFromWindow.proportional_mode = value;
        break;
    case 4:
        if (!x2_xglFontParseNumber(&next, &value)) {
            return 0;
        }
        fontStateFromWindow.horizontal_shift = value;
        break;
    case 5: {
        int horizontal_repeat;
        int vertical_repeat;

        if (!x2_xglFontParseNumber(&next, &horizontal_repeat)) {
            return 0;
        }
        if ((unsigned char)next[-1] == ';') {
            vertical_repeat = horizontal_repeat;
        } else if (!x2_xglFontParseNumber(&next, &vertical_repeat)) {
            return 0;
        }
        /*
         * The original made the glyph texture repeat inside a small region: a repeat value that
         * is not zero gave the mask of its direction, and bit 0x80 added a random offset to the
         * region, which made the text jitter. The render services have no repeating region, so
         * the glyphs are drawn as they are. The random numbers are still taken, in the same
         * order, to keep the sequence that other code draws from.
         */
        if (!x2_StepDrawRun) {
            if (horizontal_repeat != 0 && (horizontal_repeat & 0x80))
                x2_xglSRand();
            if (vertical_repeat != 0 && (vertical_repeat & 0x80))
                x2_xglSRand();
        }
        break;
    }
    default: return 0;
    }
    *text = next;
    return 1;
}

/*
 * Inline xglFontCmdRuby (furigana) commands; the letter after "ruby" stands two bytes in front of the cursor.
 * "$rubyb;" marks the start of the base text, "$rubys;" ends it and starts the annotation, which is
 * drawn in the compact size centred above the base text, "$rubye;" ends the annotation and returns to
 * the end of the base text. "$rubyzW,H;" sets the compact glyph size, "$rubyyN;" the raise.
 */
int x2_xglFontCmdRuby(FontDrawCursor *cursor, const char **text) {
    const unsigned char *next;
    /* The cursor's address is taken before its first assignment and used for the first parser call:
     * every access to `next` is then a memory access of one kind, and the stores and the reloads
     * after the calls share a register as in the original. The cursor is read as bytes like in bg and
     * han; xglFontParseNumber takes the const char ** of the inline command interface, hence the casts
     * at its three calls. */
    const char **parse = (const char **)&next;
    unsigned char flags;
    int width;
    int height;
    int offset;

    next = (const unsigned char *)*text;
    flags = cursor->flags;
    next += 2;
    switch (next[-2]) {
    case 's':
        if (next[-1] != ';') {
            return 0;
        }
        if (flags & FONT_CURSOR_RUBY) {
            const unsigned char *base;
            unsigned char *word;
            const unsigned char *source;
            unsigned char *out;
            unsigned char c;
            int rise;
            int mode;
            int base_width;
            int ruby_width;

            rise = fontStateFromWindow.ruby_offset_y + ((fontStateFromWindow.compact_height * 8) >> 4);
            cursor->y -= rise;
            mode = 0;
            if (cursor->flags & FONT_CURSOR_PROPORTIONAL) {
                mode = FONT_MODE_PROP;
            }
            if (cursor->flags & FONT_CURSOR_WIDE_ASCII) {
                mode |= FONT_MODE_HAN;
            }
            fontStateFromWindow.text_mode = mode;
            base = fontStateFromWindow.ruby_base;
            word = (unsigned char *)fontStateFromWindow.word_buffer;
            while (base < next - 7) {
                *word++ = *base++;
            }
            *word = 0;
            base_width = x2_xglFontGetStringWidth2(fontStateFromWindow.word_buffer, 0);
            out = (unsigned char *)fontStateFromWindow.word_buffer;
            out[0] = FONT_OP_COMPACT;
            out[1] = 1;
            out += 2;
            source = next;
            while (*source != 0) {
                if (*source == '$') {
                    if (source[1] == 'r' && source[2] == 'u' && source[3] == 'b' && source[4] == 'y' &&
                        source[5] == 'e' && source[6] == ';') {
                        break;
                    }
                    while (*source != ';') {
                        *out++ = *source++;
                    }
                } else if (*source < 0x20) {
                    int remaining = x2_xglFontGetSPcodeSize(*source, source);

                    for (; remaining >= 0; remaining--) {
                        *out++ = *source++;
                    }
                } else {
                    if (*source < 0xA0) {
                        *out++ = *source++;
                    } else {
                        out[0] = source[0];
                        out[1] = source[1];
                        out += 2;
                        source += 2;
                    }
                }
            }
            *out = 0;
            ruby_width = x2_xglFontGetStringWidth2(fontStateFromWindow.word_buffer, 0);
            fontStateFromWindow.ruby_advance = base_width / 2 - ruby_width / 2;
            cursor->x += -(base_width / 2) - ruby_width / 2;
        }
        x2_xglFontSetTextureFilter(cursor, 0);
        flags |= FONT_CURSOR_COMPACT;
        break;
    case 'e':
        if (next[-1] != ';') {
            return 0;
        }
        if (flags & FONT_CURSOR_RUBY) {
            int rise = fontStateFromWindow.ruby_offset_y + ((fontStateFromWindow.compact_height * 8) >> 4);

            cursor->y += rise;
            cursor->x += fontStateFromWindow.ruby_advance;
        }
        x2_xglFontSetTextureFilter(cursor, 1);
        flags &= ~(FONT_CURSOR_RUBY | FONT_CURSOR_COMPACT);
        break;
    case 'b':
        if (next[-1] != ';') {
            return 0;
        }
        flags |= FONT_CURSOR_RUBY;
        fontStateFromWindow.ruby_base = next;
        break;
    case 'z':
        next--;
        if (x2_xglFontParseNumber(parse, &width)) {
            if (next[-1] == ';') {
                height = width;
            } else if (!x2_xglFontParseNumber((const char **)&next, &height)) {
                break;
            }
            fontStateFromWindow.compact_width = width;
            fontStateFromWindow.compact_height = height;
        }
        break;
    case 'y':
        next--;
        if (x2_xglFontParseNumber((const char **)&next, &offset)) {
            fontStateFromWindow.ruby_offset_y = offset;
        }
        break;
    default: return 0;
    }
    cursor->flags = flags;
    *text = (const char *)next;
    return 1;
}

/*
 * Inline width command: "n0;" / "n1;" / "n2;" pick the half-width mode, "p0;" / "p1;" proportional
 * spacing; the letter stands in front of the text cursor.
 */
int x2_xglFontCmdHan(FontDrawCursor *cursor, const char **text) {
    const unsigned char *next = (const unsigned char *)*text;
    unsigned char flags = cursor->flags;

    if (next[1] != ';') {
        return 0;
    }
    switch (next[-1]) {
    case 'p':
        flags &= ~FONT_CURSOR_PROPORTIONAL;
        switch (next[0]) {
        case '0': break;
        case '1': flags |= FONT_CURSOR_PROPORTIONAL; break;
        default: return 0;
        }
        break;
    case 'n':
        flags &= ~(FONT_CURSOR_WIDE_ASCII | FONT_CURSOR_NATIVE_8X8);
        switch (next[0]) {
        case '0': break;
        case '1': flags |= FONT_CURSOR_WIDE_ASCII; break;
        case '2': flags |= FONT_CURSOR_NATIVE_8X8; break;
        default: return 0;
        }
        break;
    default: return 0;
    }
    cursor->flags = flags;
    *text = (const char *)(next + 2);
    return 1;
}

void x2_xglFontFlushSub(int texture_u, int texture_v, int size, int flags);

/* Texture coordinate / size / draw-flag arguments of xglFontFlushSub. */
#define FONT_ASCII_V_LOW 0x2f00
#define FONT_ASCII_V_HIGH 0x2f80
#define FONT_SYMBOL_V 0x2e80
#define FONT_GLYPH_8X8 0x808
#define FONT_DRAW_DOUBLE_SIZE 0x10
#define FONT_DRAW_COMPACT 0x20
/* PORT: proportional glyph drawn from a 20-texel cell (eligible for mod.toml font_margin). */
#define FONT_DRAW_PROPORTIONAL 0x40

/* Inline mark command: draws symbol glyph `index` (0..63 from the low row, 64.. from the high row). */
int x2_xglFontCmdMark(FontDrawCursor *cursor, const char **text) {
    const char *next = *text;
    int index;

    if (!x2_xglFontParseHex(&next, &index)) {
        return 0;
    }
    if ((unsigned int)index < 0x40) {
        x2_xglFontFlushSub((index & 0x3F) << 7, FONT_ASCII_V_LOW, FONT_GLYPH_8X8, FONT_DRAW_DOUBLE_SIZE);
    } else {
        x2_xglFontFlushSub((index & 0x3F) << 7, FONT_ASCII_V_HIGH, FONT_GLYPH_8X8, FONT_DRAW_DOUBLE_SIZE);
    }
    *text = next;
    return 1;
}

typedef int (*FontInlineHandler)(FontDrawCursor *cursor, const char **text);

/* One entry of the inline "$name" command table; the table ends with a null name. */
struct FontInlineCommand {
    const char *name;
    FontInlineHandler handler;
};

/* ax ay az rx ry init save load col bg shadow alpha zoom xx ruby prop han mark */
extern struct FontInlineCommand x2_fontInlineCommands[];
/* "[*error*:%c%c%c%c]\n" */
const char x2_fontInlineErrorFormat[24] = "[*error*:%c%c%c%c]\n";

/*
 * Runs the inline command after the '$' at *text: the first table name that is a prefix of the text
 * wins, its handler parses the arguments. Unknown names are reported with their first four characters.
 */
int x2_xglFontInlineCommand(FontDrawCursor *cursor, unsigned char **text) {
    const char *next = (const char *)*text + 1;
    struct FontInlineCommand *command = x2_fontInlineCommands;
    FontInlineHandler handler = 0;
    while (command->name != 0) {
        const char *name = command->name;
        const char *scan = next;

        while (*name == *scan) {
            name++;
            scan++;
        }
        if (*name == 0) {
            next = scan;
            handler = command->handler;
            break;
        }
        command++;
    }
    if (handler != 0) {
        if (handler(cursor, &next)) {
            *text = (unsigned char *)next;
            return 1;
        }
    } else {
        printf(x2_fontInlineErrorFormat, (unsigned char)next[0], (unsigned char)next[1], (unsigned char)next[2],
               (unsigned char)next[3]);
    }
    return 0;
}

extern FontPrintQueueStorage fontPrintQueueBuffer;

void x2_buffer_reset(void) {
    struct FontStateFromWindow *block;
    FontQueueSlot *slot;
    int index;

    slot = fontPrintQueueBuffer.slots;
    for (index = 0; index < FONT_QUEUE_BUCKETS; index++) {
        slot->selfOffset = (unsigned short)((unsigned char *)slot - (unsigned char *)fontPrintQueueBuffer.slots);
        slot->link = 0;
        slot++;
    }
    block = &fontStateFromWindow;
    block->debug_prefix = 0;
    fontQueuedCallCount = 0;
    fontQueuedTextCount = 0;
    block->text_mode = 0;
    block->queue_cursor = (unsigned char *)slot;
}

/* Glyphs whose top-left corner lies beyond this (12.4 fixed point) are skipped when clipping. */
#define FONT_CLIP_LIMIT 0xf000U
/* xglFontFlushSub flags: the low bits pick the texture (bit 0: second CLUT, bit 1: second
 * texture block), FONT_DRAW_DOUBLE_SIZE doubles. */
#define FONT_DRAW_ATTRIBUTE_MASK 15
#define FONT_DRAW_SHEET_MASK 3
/* Widest texture span a glyph is drawn from. */
#define FONT_TEXTURE_SPAN_MAX 320

/* Unit offsets of the outline effect: up, left, right, down (signed x, y pairs). */
extern signed char x2_fontOutlineDirections[4][2];

void x2_xglFontFlushSub(int texture_u, int texture_v, int size, int flags) {
    struct FontDrawCursor *cursor = &fontCursor;
    struct FontSprite sprite;
    int glyph_width = size >> 8;
    unsigned int glyph_height = size & 0xff;
    int texture_width;
    int texture_height;
    int draw_width;
    int draw_height;
    int effect_x;
    int effect_y;
    unsigned int left = (((short)cursor->offset_x + (short)cursor->x) * 16) - 8;
    unsigned int top = (((short)cursor->offset_y + (short)cursor->y) * 16) - 9;
    int attributes = flags & FONT_DRAW_ATTRIBUTE_MASK;
    int sheet = attributes & FONT_DRAW_SHEET_MASK;
    int symbol = x2_symbols_xbox() ? x2_symbols_font_glyph(sheet, texture_u >> 4, texture_v >> 4) : -1;

    if (symbol >= 0) {
        const unsigned char rgb[3] = {cursor->red, cursor->green, cursor->blue};

        if (!x2_symbols_font_names_button(rgb))
            symbol = -1;
    }

    texture_width = glyph_width * 16;
    texture_height = glyph_height * 16;
    if (!fontStateFromWindow.debug_mode && (flags & FONT_DRAW_DOUBLE_SIZE) &&
        !(cursor->flags & FONT_CURSOR_NATIVE_8X8)) {
        draw_width = texture_width * 2;
        draw_height = texture_height * 2;
    } else {
        draw_width = glyph_width * 16;
        draw_height = glyph_height * 16;
    }
    effect_x = cursor->effect_x * 16;
    effect_y = cursor->effect_y * 16;
    if (texture_width > FONT_TEXTURE_SPAN_MAX) {
        texture_width = FONT_TEXTURE_SPAN_MAX;
    }
    if (flags & FONT_DRAW_COMPACT) {
        draw_width = (draw_width * fontStateFromWindow.compact_width) >> 4;
        draw_height = (draw_height * fontStateFromWindow.compact_height) >> 4;
    } else {
        draw_width = (draw_width * (short)cursor->scale_x) >> 4;
        draw_height = (draw_height * (short)cursor->scale_y) >> 4;
    }
    cursor->x += draw_width / 16;
    if ((fontStateFromWindow.flags & FONT_STATE_CLIP) && (left > FONT_CLIP_LIMIT || top > FONT_CLIP_LIMIT)) {
        return;
    }
    const ZGameRunArgs *session = x2_frame_session();
    int margin = (session != 0 && session->font_margin > 0) ? (session->font_margin > 4 ? 4 : session->font_margin) : 0;
    int pad_left = 0;
    int pad_right = 0;
    int draw_pad_left = 0;
    int draw_pad_right = 0;
    int hd_effect;

    if (margin > 0 && (flags & FONT_DRAW_PROPORTIONAL) && symbol < 0 && cursor->effect != FONT_EFFECT_PLAIN) {
        int cell_offset = (texture_u >> 4) % 20;
        int span_end = cell_offset + (texture_width >> 4);
        int scale_x = (flags & FONT_DRAW_COMPACT) ? fontStateFromWindow.compact_width : (short)cursor->scale_x;

        if (cell_offset > 0)
            pad_left = cell_offset < margin ? cell_offset : margin;
        if (span_end < 20) {
            int avail_right = 20 - span_end;
            pad_right = avail_right < margin ? avail_right : margin;
        }
        draw_pad_left = (pad_left * 16 * scale_x) >> 4;
        draw_pad_right = (pad_right * 16 * scale_x) >> 4;
    }
    /* Scissor & viewport culling: reject glyphs whose expanded bounds lie outside the active
     * scissor rectangle or viewport before emitting any state or quads. */
    {
        ZrState clip_state;
        int sx0 = (int)((left - draw_pad_left) - cursor->offset_x * 16u) + FONT_PIXEL_CENTER;
        int sy0 = (int)(top - cursor->offset_y * 16u) + FONT_PIXEL_CENTER;
        int sx1 = (int)((left + draw_width + draw_pad_right) - cursor->offset_x * 16u) + FONT_PIXEL_CENTER;
        int sy1 = (int)((top + draw_height) - cursor->offset_y * 16u) + FONT_PIXEL_CENTER;
        int extend;
        int vp_x0;
        int vp_x1;

        if (sx0 > sx1) {
            int tmp = sx0;
            sx0 = sx1;
            sx1 = tmp;
        }
        if (sy0 > sy1) {
            int tmp = sy0;
            sy0 = sy1;
            sy1 = tmp;
        }
        if (fontStateFromWindow.horizontal_shift) {
            int shift = fontStateFromWindow.horizontal_shift * 16;
            if (shift > 0)
                sx1 += shift;
            else
                sx0 += shift;
        } else if (cursor->effect == FONT_EFFECT_BOLD) {
            sx1 += 16;
            sy1 += 16;
        } else if (cursor->effect == FONT_EFFECT_SHADOW) {
            if (effect_x > 0)
                sx1 += effect_x;
            else
                sx0 += effect_x;
            if (effect_y > 0)
                sy1 += effect_y;
            else
                sy0 += effect_y;
        } else if (cursor->effect >= FONT_EFFECT_OUTLINE) {
            int ex = effect_x > 0 ? effect_x : -effect_x;
            int ey = effect_y > 0 ? effect_y : -effect_y;
            sx0 -= ex;
            sx1 += ex;
            sy0 -= ey;
            sy1 += ey;
        }
        clip_state.scissor_enable = 0;
        x2_grScissorApply(&clip_state);
        if (clip_state.scissor_enable) {
            int sc_x0 = (int)clip_state.scissor[0] * 16;
            int sc_y0 = (int)clip_state.scissor[1] * 16;
            int sc_x1 = sc_x0 + (int)clip_state.scissor[2] * 16;
            int sc_y1 = sc_y0 + (int)clip_state.scissor[3] * 16;

            if (clip_state.scissor[2] <= 0 || clip_state.scissor[3] <= 0 || sx1 < sc_x0 - 16 || sx0 > sc_x1 + 16 ||
                sy1 < sc_y0 - 16 || sy0 > sc_y1 + 16) {
                return;
            }
        }
        extend = x2_frame_picture_extend();
        if (extend < 0)
            extend = 0;
        vp_x0 = (-2 * extend) * 16;
        vp_x1 = (ZR_GAME_WIDTH + 2 * extend) * 16;
        if (sx1 < vp_x0 - 16 || sx0 > vp_x1 + 16 || sy1 < -16 || sy0 > ZR_GAME_HEIGHT * 16 + 16) {
            return;
        }
    }
    /* The sheet of the glyph: bit 0 picks the palette, bit 1 the texture block (the Japanese
     * font uses all four sheets). */
    if (!state_apply(cursor, sheet, symbol)) {
        return;
    }
    x2_font_twin_sheets(&sprite.sheet_width, &sprite.sheet_height);
    if (symbol >= 0) {
        unsigned char rgb[3] = {cursor->red, cursor->green, cursor->blue};

        x2_symbols_font_color(symbol, rgb);
        sprite.rgba = pack_color(rgb[0], rgb[1], rgb[2], cursor->alpha);
    } else {
        sprite.rgba = pack_color(cursor->red, cursor->green, cursor->blue, cursor->alpha);
    }
    sprite.depth = cursor->depth;
    sprite.u0 = texture_u - pad_left * 16;
    sprite.v0 = texture_v;
    sprite.u1 = texture_u + texture_width + pad_right * 16;
    sprite.v1 = texture_v + texture_height;
    if (fontStateFromWindow.horizontal_shift) {
        /* A slanted glyph: a strip of two triangles whose top edge is moved to the right. It
         * gets no effect copies. */
        unsigned int shifted_left = left + fontStateFromWindow.horizontal_shift * 16;
        Zr2dVertex strip[4];

        hd_batch_flush();
        if (fontDraw.changed) {
            fontDraw.changed = 0;
            zr_2d_set_state(cursor->frame, &fontDraw.state);
        }
        glyph_corner(cursor, &strip[0], shifted_left - draw_pad_left, top, sprite.u0, sprite.v0, sprite.depth,
                     sprite.rgba, sprite.sheet_width, sprite.sheet_height);
        glyph_corner(cursor, &strip[1], shifted_left + draw_width + draw_pad_right, top, sprite.u1, sprite.v0,
                     sprite.depth, sprite.rgba, sprite.sheet_width, sprite.sheet_height);
        glyph_corner(cursor, &strip[2], left - draw_pad_left, top + draw_height, sprite.u0, sprite.v1, sprite.depth,
                     sprite.rgba, sprite.sheet_width, sprite.sheet_height);
        glyph_corner(cursor, &strip[3], left + draw_width + draw_pad_right, top + draw_height, sprite.u1, sprite.v1,
                     sprite.depth, sprite.rgba, sprite.sheet_width, sprite.sheet_height);
        zr_2d_strip(cursor->frame, strip, 4);
        return;
    }
    sprite.left = left - draw_pad_left;
    sprite.top = top;
    sprite.right = left + draw_width + draw_pad_right;
    sprite.bottom = top + draw_height;
    hd_effect = zr_image_scale(fontDraw.state.texture.image) > 1 &&
                (cursor->effect == FONT_EFFECT_SHADOW || cursor->effect == FONT_EFFECT_OUTLINE) &&
                !(session != 0 && session->disable_font_shadow);
    if (hd_effect) {
        /* High-res replacement font with built-in shadow/outline: batch effect quads at depth - 1
         * (emitted in pass 1 under ZR_DEPTH_GEQUAL) and face quads at depth (emitted in pass 2
         * under ZR_DEPTH_GREATER) so a string renders in 2 draw calls instead of 2N. */
        struct FontSprite effect_sprite = sprite;
        int rings = 0;
        int needed_effect_verts = 0;

        if (cursor->effect == FONT_EFFECT_SHADOW) {
            needed_effect_verts = 6;
        } else if (effect_x > 0 && effect_y > 0) {
            int max_r = effect_x > effect_y ? effect_x : effect_y;
            rings = (max_r + 15) / 16;
            needed_effect_verts = rings * 12 * 6;
        }
        if ((fontHdBatch.effectCount > 0 || fontHdBatch.faceCount > 0) &&
            (fontHdBatch.frame != cursor->frame || fontHdBatch.depth != sprite.depth ||
             memcmp(&fontHdBatch.state, &fontDraw.state, sizeof(ZrState)) != 0 ||
             fontHdBatch.effectCount + needed_effect_verts > HD_EFFECT_VERTS_MAX ||
             fontHdBatch.faceCount + 6 > HD_FACE_VERTS_MAX)) {
            hd_batch_flush();
        }
        if (fontHdBatch.effectCount == 0 && fontHdBatch.faceCount == 0) {
            fontHdBatch.frame = cursor->frame;
            fontHdBatch.state = fontDraw.state;
            fontHdBatch.depth = sprite.depth;
            fontDraw.changed = 0;
        }
        effect_sprite.depth = sprite.depth - 1;
        effect_sprite.rgba = pack_color(cursor->effect_red, cursor->effect_green, cursor->effect_blue, cursor->alpha);
        if (cursor->effect == FONT_EFFECT_SHADOW) {
            effect_sprite.left = sprite.left + effect_x;
            effect_sprite.top = sprite.top + effect_y;
            effect_sprite.right = sprite.right + effect_x;
            effect_sprite.bottom = sprite.bottom + effect_y;
            sprite_write_triangles(cursor, &effect_sprite, &fontHdBatch.effectVerts[fontHdBatch.effectCount]);
            fontHdBatch.effectCount += 6;
        } else if (rings > 0) {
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
                    sprite_write_triangles(cursor, &effect_sprite, &fontHdBatch.effectVerts[fontHdBatch.effectCount]);
                    fontHdBatch.effectCount += 6;
                }
            }
        }
        sprite_write_triangles(cursor, &sprite, &fontHdBatch.faceVerts[fontHdBatch.faceCount]);
        fontHdBatch.faceCount += 6;
        return;
    }
    hd_batch_flush();
    if (fontDraw.changed) {
        fontDraw.changed = 0;
        zr_2d_set_state(cursor->frame, &fontDraw.state);
    }
    sprite_put(cursor, &sprite);
    /* The copies of an effect lie one step behind the glyph, so the depth test keeps them off
     * the glyph's own pixels. */
    sprite.depth--;
    if (cursor->effect == FONT_EFFECT_BOLD) {
        unsigned int old_left = sprite.left;
        unsigned int old_right = sprite.right;
        unsigned int old_top = sprite.top;
        unsigned int old_bottom = sprite.bottom;

        sprite.left = old_left + 16;
        sprite.right = old_right + 16;
        sprite_put(cursor, &sprite);
        sprite.left = old_left;
        sprite.top = old_top + 16;
        sprite.right = old_right;
        sprite.bottom = old_bottom + 16;
        sprite_put(cursor, &sprite);
    } else if (cursor->effect >= FONT_EFFECT_SHADOW) {
        /* Shadow and outline draw copies of the glyph in the effect colour, unless disabled by an
         * active mod's mod.toml (font_shadow = false). */
        if (session != 0 && session->disable_font_shadow) {
            return;
        }
        unsigned int old_left = sprite.left;
        unsigned int old_top = sprite.top;
        unsigned int old_right = sprite.right;
        unsigned int old_bottom = sprite.bottom;

        sprite.rgba = pack_color(cursor->effect_red, cursor->effect_green, cursor->effect_blue, cursor->alpha);
        if (cursor->effect == FONT_EFFECT_SHADOW) {
            sprite.left = old_left + effect_x;
            sprite.top = old_top + effect_y;
            sprite.right = old_right + effect_x;
            sprite.bottom = old_bottom + effect_y;
            sprite_put(cursor, &sprite);
        } else {
            int row;
            int column;
            int direction;

            for (row = 16; row <= effect_y; row += 16) {
                for (column = 16; column <= effect_x; column += 16) {
                    for (direction = 0; direction < 4; direction++) {
                        int offset_x = x2_fontOutlineDirections[direction][0] * column;
                        int offset_y = x2_fontOutlineDirections[direction][1] * row;

                        sprite.left = old_left + offset_x;
                        sprite.top = old_top + offset_y;
                        sprite.right = old_right + offset_x;
                        sprite.bottom = old_bottom + offset_y;
                        sprite_put(cursor, &sprite);
                    }
                }
            }
        }
    }
}

/* Draws one hex digit (0..15): hex digit glyphs are 6x8 texels, 8 texels apart at FONT_ASCII_V_LOW. */
void x2_xglFontFlushSubHex(int digit) {
    x2_xglFontFlushSub(digit << 7, FONT_ASCII_V_LOW, (6 << 8) | 8, FONT_DRAW_DOUBLE_SIZE);
}

/* A new line: the cursor goes back to the start of the line and down by one line height. */
void x2_xglFontFlushSubCRLF(void) {
    struct FontDrawCursor *cursor = &fontCursor;

    cursor->x = cursor->origin_x;
    cursor->y += fontStateFromWindow.line_height;
}

/* Two-byte code pairs, terminated by a 0 first byte. The North American program has none;
 * the Japanese program (SLPS-25368) holds 87 JIS level-2 kanji pairs. */
extern unsigned char x2_fontPairGlyphCodes[];
static const unsigned char jpFontPairGlyphCodes[] = {
    0xD0, 0xBC, 0xD7, 0xFC, 0xE3, 0xAA, 0xD5, 0xD4, 0xD4, 0xD2, 0xF0, 0xF7, 0xE0, 0xFA, 0xDF, 0xDA,
    0xEC, 0xDE, 0xD0, 0xCA, 0xE0, 0xC9, 0xEC, 0xCD, 0xF4, 0xA3, 0xD9, 0xB9, 0xD2, 0xF4, 0xD3, 0xCD,
    0xE5, 0xBA, 0xEB, 0xC3, 0xD9, 0xA4, 0xE2, 0xB2, 0xD9, 0xE6, 0xE2, 0xDB, 0xE2, 0xD4, 0xE3, 0xDB,
    0xDB, 0xDA, 0xD2, 0xEB, 0xD3, 0xDE, 0xE4, 0xA1, 0xD8, 0xB3, 0xD2, 0xD8, 0xE8, 0xB8, 0xF1, 0xD9,
    0xE6, 0xAB, 0xE2, 0xCB, 0xDC, 0xFC, 0xDE, 0xF9, 0xD2, 0xF6, 0xD3, 0xAC, 0xD3, 0xF1, 0xED, 0xC2,
    0xD1, 0xA7, 0xDD, 0xA3, 0xDD, 0xD3, 0xE2, 0xC1, 0xDA, 0xF4, 0xD2, 0xF1, 0xEC, 0xD3, 0xED, 0xB4,
    0xED, 0xB0, 0xE3, 0xC7, 0xEF, 0xE8, 0xE6, 0xE8, 0xE2, 0xF9, 0xE7, 0xA5, 0xE6, 0xCA, 0xD2, 0xEC,
    0xD0, 0xED, 0xD2, 0xE3, 0xF0, 0xF8, 0xD6, 0xB5, 0xE1, 0xD6, 0xDE, 0xFD, 0xE3, 0xF0, 0xEC, 0xFB,
    0xD1, 0xE0, 0xD2, 0xB5, 0xD2, 0xB6, 0xD2, 0xD5, 0xE1, 0xC5, 0xDF, 0xE1, 0xDB, 0xCC, 0xEE, 0xD1,
    0xE2, 0xD3, 0xD7, 0xEB, 0xF0, 0xA8, 0xDD, 0xB5, 0xD3, 0xCC, 0xE7, 0xD3, 0xD4, 0xBC, 0xD1, 0xEB,
    0xE2, 0xD6, 0xE1, 0xB4, 0xE1, 0xC6, 0xDF, 0xE0, 0xE3, 0xFE, 0xD9, 0xD4, 0xDE, 0xAF, 0x00, 0x00,
};

/* Glyph index of a code pair from the fontPairGlyphCodes list (0xF95 + position), or 0x7F if absent. */
int x2_xglFontFindPairGlyph(unsigned char high, unsigned char low) {
    const unsigned char *pair = x2_release_is_japanese() ? jpFontPairGlyphCodes : x2_fontPairGlyphCodes;
    int index = 0;

    while (pair[0] != 0) {
        if (high == pair[0] && low == pair[1]) {
            return index + 0xF95;
        }
        pair += 2;
        index++;
    }
    return 0x7F;
}

/* Glyph index of codes the font does not have (also xglFontFindPairGlyph's miss). */
#define FONT_GLYPH_NONE 0x7F
/* The level-1 kanji glyphs follow the 0x400 symbol and kana glyphs. */
#define FONT_GLYPH_KANJI_BASE 0x400

/* EUC code (row high, column low) to glyph index of the font texture: symbol, alphanumeric, kana, Greek
 * and Cyrillic rows map onto the first 0x400 glyphs, level-1 kanji follow; FONT_GLYPH_NONE otherwise. */
unsigned short x2_xglFontGetGlyphIndex(unsigned char high, unsigned char low) {
    int glyph;

    if (high < EUC_ROW_KANJI_LEVEL1) {
        glyph = FONT_GLYPH_NONE;
        switch (high) {
        case EUC_ROW_SYMBOLS: glyph = (unsigned short)(low - EUC_FIRST); break;
        case EUC_ROW_SYMBOLS_2:
            switch (low & 0xF0) {
            case 0xA0: glyph = (low & 0xF) + 93; break;
            case 0xE0: glyph = (low & 0xF) + 108; break;
            case 0xF0: glyph = (low & 0xF) + 117; break;
            }
            break;
        case EUC_ROW_ALNUM:
            switch (low & 0xE0) {
            case 0xA0: glyph = (low & 0xF) + 128; break;
            case 0xC0: glyph = (low & 0x1F) + 137; break;
            case 0xE0: glyph = (low & 0x1F) + 163; break;
            }
            break;
        case EUC_ROW_HIRAGANA: glyph = low + 31; break;
        case 0xA5: glyph = low + 127; break;
        case EUC_ROW_GREEK:
            if (low < 0xC0) {
                glyph = (low & 0x1F) + 383;
            } else {
                glyph = (low & 0x1F) + 407;
            }
            break;
        case 0xA7: glyph = (unsigned short)(low < 0xD0 ? low + 271 : low + 256); break;
        case 0xA8: glyph = low + 351; break;
        case 0xA9: glyph = x2_release_is_japanese() ? FONT_GLYPH_NONE : low + 256; break;
        case EUC_ROW_NEC_SPECIAL: glyph = low + 383; break;
        }
    } else if (high < EUC_ROW_KANJI_LEVEL2) {
        glyph = (unsigned short)((high - EUC_ROW_KANJI_LEVEL1) * FONT_JIS_ROW_SIZE + (low - EUC_FIRST) +
                                 FONT_GLYPH_KANJI_BASE);
    } else {
        glyph = (unsigned short)x2_xglFontFindPairGlyph(high, low);
    }
    return glyph;
}

/* FONT_OP_CONFIG sub-commands. */
#define FONT_CONFIG_LINE_HEIGHT 1
#define FONT_CONFIG_DEFAULT_WIDTH 2
#define FONT_CONFIG_WRAP_WIDTH 3
#define FONT_CONFIG_PROPORTIONAL_MODE 4
#define FONT_CONFIG_HORIZONTAL_SHIFT 5
/* The compact position codes store x + 0x100 and y + 0x400 as 16-bit values. */
#define FONT_POS_X_BIAS 0x100
#define FONT_POS_Y_BIAS 0x400
/* Hex digit glyphs 0..15, then the minus sign and decimal point; 32 is blank. */
#define FONT_HEX_MINUS 16
#define FONT_HEX_POINT 17
#define FONT_HEX_BLANK 32
/* IEEE single precision fields used by the %f printer. */
#define FONT_FLOAT_MANTISSA_MASK 0x7fffff
#define FONT_FLOAT_HIDDEN_BIT 0x800000
#define FONT_FLOAT_EXPONENT_SHIFT_BASE 150 /* bias 127 + 23 mantissa bits */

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

/* GS state packets: the full reset, the two effect modes. */

int x2_xglFontInlineCommand(FontDrawCursor *cursor, unsigned char **text);
void x2_xglFontSetTextureFilter(FontDrawCursor *cursor, int mode);

void x2_xglFontFlushSubHex(int digit);
void x2_xglFontFlushSubCRLF(void);

void x2_xglFontFlushCore(FontDrawCursor *cursor, unsigned char *text) {
    struct FontRealDigits real_digits;
    signed char integer_digits[32];

    while (*text != 0) {
        unsigned char opcode;

        if (*text == '$' && x2_xglFontInlineCommand(cursor, &text) != 0) {
            continue;
        }
        opcode = *text;
        switch (opcode) {
        case FONT_OP_POS_X_0:
        case FONT_OP_POS_X_1:
        case FONT_OP_POS_X_2: {
            unsigned int position_high = text[0];
            unsigned int position_low = text[1];
            int position;
            text += 2;
            position = position_low + (position_high << 8) - FONT_POS_X_BIAS;
            cursor->x = position;
            cursor->origin_x = position;
            break;
        }
        case FONT_OP_POS_Y_0:
        case FONT_OP_POS_Y_1: {
            unsigned int position_high = text[0];
            unsigned int position_low = text[1];
            int position;
            text += 2;
            position = position_low + (position_high << 8) - FONT_POS_Y_BIAS;
            cursor->y = position;
            break;
        }
        case FONT_OP_DEPTH: {
            int depth = (text[1] << 16) + (text[2] << 8) + text[3];
            text += 4;
            cursor->depth = depth;
            break;
        }
        case FONT_OP_NOP: text++; break;
        case FONT_OP_POSITION: {
            unsigned char flags = text[1];
            text += 2;
            if (flags & FONT_POS_SET_X) {
                cursor->x = text[1] + (text[0] << 8);
                if (!(flags & FONT_POS_KEEP_ORIGIN))
                    cursor->origin_x = cursor->x;
                text += 2;
            }
            if (flags & FONT_POS_SET_Y) {
                cursor->y = text[1] + (text[0] << 8);
                text += 2;
            }
            if (flags & FONT_POS_SET_DEPTH) {
                cursor->depth = (text[0] << 16) + (text[1] << 8) + text[2];
                text += 3;
            }
            if (flags & FONT_POS_ADD_X) {
                cursor->x += text[1] + (text[0] << 8);
                if (!(flags & FONT_POS_KEEP_ORIGIN))
                    cursor->origin_x = cursor->x;
                text += 2;
            }
            if (flags & FONT_POS_ADD_Y) {
                cursor->y += text[1] + (text[0] << 8);
                text += 2;
            }
            break;
        }
        case FONT_OP_TAB:
            cursor->x = (cursor->x + FONT_TAB_WIDTH) & ~(FONT_TAB_WIDTH - 1) & 0xffff;
            text++;
            break;
        case FONT_OP_NEWLINE:
            x2_xglFontFlushSubCRLF();
            text++;
            break;
        case FONT_OP_RESET:
            cursor->effect = FONT_EFFECT_PLAIN;
            cursor->red = cursor->green = cursor->blue = FONT_COLOR_NEUTRAL;
            cursor->alpha_abcd = 0;
            cursor->scale_x = FONT_SCALE_ONE;
            cursor->alpha = FONT_ALPHA_NEUTRAL;
            cursor->scale_y = FONT_SCALE_ONE;
            cursor->flags &= FONT_CURSOR_STYLE_CLEAR;
            if (!fontStateFromWindow.debug_mode) {
                /* Nearest filtering, no alpha test and the usual blend. */
                fontDraw.state.filter_linear = 0;
                state_set_effect(FONT_EFFECT_PLAIN);
                state_set_blend(cursor);
            }
            text++;
            break;
        case FONT_OP_COLOR:
            cursor->red = text[1];
            cursor->green = text[2];
            cursor->blue = text[3];
            text += 4;
            break;
        case FONT_OP_EFFECT_MODE: {
            cursor->effect = text[1];
            state_set_effect(cursor->effect);
            text += 2;
            break;
        }
        case FONT_OP_EFFECT_PARAMS:
            cursor->effect_x = text[1];
            cursor->effect_y = text[2];
            cursor->effect_red = text[3];
            cursor->effect_green = text[4];
            cursor->effect_blue = text[5];
            text += 6;
            break;
        case FONT_OP_BLEND: {
            cursor->alpha_abcd = text[1];
            cursor->alpha_fix = text[2];
            cursor->alpha = text[3];
            state_set_blend(cursor);
            text += 4;
            break;
        }
        case FONT_OP_HEX_DIGITS: {
            const struct FontLiteralHexCommand *command = (const struct FontLiteralHexCommand *)text;
            unsigned int value = ((unsigned int)command->value_high << 24) +
                                 ((unsigned int)command->value_mid_high << 16) +
                                 ((unsigned int)command->value_mid_low << 8) + command->value_low;
            int digit = command->digit_index;
            while (digit >= 0) {
                x2_xglFontFlushSubHex((value >> (digit * 4)) & 15);
                digit--;
            }
            text += sizeof(*command);
            break;
        }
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
                    x2_xglFontFlushSubHex(FONT_HEX_MINUS);
                else
                    x2_xglFontFlushSubHex(FONT_HEX_BLANK);
                if (shift >= 32) {
                    integer = 0;
                    mask = (0x100000000ULL << (shift - 32)) - 1;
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
                        real_digits.value[digit + 8] = ((long long)fraction >> 32) >> (shift - 32);
                    else
                        real_digits.value[digit + 8] = (long long)fraction >> shift;
                    fraction &= mask;
                }
                printed = 0;
                for (digit = 0; digit < 7; digit++) {
                    if (real_digits.value[digit] || printed) {
                        printed++;
                        x2_xglFontFlushSubHex(real_digits.value[digit]);
                    }
                }
                x2_xglFontFlushSubHex(real_digits.value[7]);
                x2_xglFontFlushSubHex(FONT_HEX_POINT);
                printed += 2;
                remaining = 7;
                for (; remaining >= 0 && printed < 9; remaining--) {
                    printed++;
                    x2_xglFontFlushSubHex(real_digits.value[remaining + 8]);
                }
            } else {
                int suppress_zero = 0;
                int radix = command->radix;
                int digit = command->digits_minus_one;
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
                            x2_xglFontFlushSubHex(FONT_HEX_MINUS);
                        else
                            x2_xglFontFlushSubHex(FONT_HEX_BLANK);
                    } else {
                        x2_xglFontFlushSubHex(integer_digits[digit]);
                        suppress_zero = 0;
                    }
                }
            }
            text += sizeof(*command);
            break;
        }
        case FONT_OP_SCALE:
            cursor->scale_x = text[1];
            cursor->scale_y = text[2];
            x2_xglFontSetTextureFilter(cursor, 1);
            text += 3;
            break;
        case FONT_OP_EFFECT_PACKET:
            /* The repeating texture region, see the inline command: not drawn, and the random
             * numbers are taken as the original took them. It tested the second operand and
             * then used the first one for the vertical direction as well. */
            if (!x2_StepDrawRun) {
                if (text[1] && (text[1] & 0x80))
                    x2_xglSRand();
                if (text[2] && (text[2] & 0x80))
                    x2_xglSRand();
            }
            text += 3;
            break;
        case FONT_OP_CONFIG: {
            const unsigned char *payload = text + 2;
            int length = text[1];
            text += length + 2;
            switch (payload[0]) {
            case FONT_CONFIG_LINE_HEIGHT:
                if (length == 2)
                    fontStateFromWindow.line_height = payload[1];
                break;
            case FONT_CONFIG_DEFAULT_WIDTH:
                if (length == 2)
                    fontStateFromWindow.default_width = payload[1];
                break;
            case FONT_CONFIG_WRAP_WIDTH:
                if (length == 3)
                    fontStateFromWindow.wrap_width = (payload[1] << 8) + payload[2];
                break;
            case FONT_CONFIG_PROPORTIONAL_MODE:
                if (length == 2)
                    fontStateFromWindow.proportional_mode = payload[1];
                break;
            case FONT_CONFIG_HORIZONTAL_SHIFT:
                if (length == 2)
                    fontStateFromWindow.horizontal_shift = payload[1];
                break;
            }
            break;
        }
        case FONT_OP_INCLUDE: {
            const struct FontIncludeCommand *command = (const struct FontIncludeCommand *)text;
            unsigned int included = ((unsigned int)command->text_high << 24) +
                                    ((unsigned int)command->text_mid_high << 16) +
                                    ((unsigned int)command->text_mid_low << 8) + command->text_low;
            text += sizeof(*command);
            if (included < fontQueuedTextCount)
                x2_xglFontFlushCore(cursor, (unsigned char *)fontQueuedTexts[included]);
            break;
        }
        case FONT_OP_CALLBACK: {
            const struct FontExtCommand *command = (const struct FontExtCommand *)text;
            unsigned int call = ((unsigned int)command->function_high << 16) +
                                ((unsigned int)command->function_middle << 8) + command->function_low;
            text += sizeof(*command);
            if (call < fontQueuedCallCount) {
                hd_batch_flush();
                fontQueuedCalls[call].function(cursor, fontQueuedCalls[call].argument);
            }
            break;
        }
        case FONT_OP_COMPACT:
            if (text[1]) {
                x2_xglFontSetTextureFilter(cursor, 0);
                cursor->flags |= FONT_CURSOR_COMPACT;
            } else {
                x2_xglFontSetTextureFilter(cursor, 1);
                cursor->flags &= ~FONT_CURSOR_COMPACT;
            }
            text += 2;
            break;
        case FONT_OP_STYLE: {
            unsigned char bits = text[1];
            unsigned char flags = cursor->flags & (~(FONT_CURSOR_PROPORTIONAL | FONT_CURSOR_WIDE_ASCII) & 0xff);
            text += 2;
            if (bits & FONT_STYLE_PROPORTIONAL)
                flags |= FONT_CURSOR_PROPORTIONAL;
            if (bits & FONT_STYLE_WIDE_ASCII)
                flags |= FONT_CURSOR_WIDE_ASCII;
            cursor->flags = flags;
            break;
        }
        case FONT_OP_GLYPH: {
            signed char character = text[1];
            if (character < 64) {
                x2_xglFontFlushSub((character & 63) << 7, FONT_ASCII_V_LOW, FONT_GLYPH_8X8, FONT_DRAW_DOUBLE_SIZE);
            } else {
                x2_xglFontFlushSub((character & 63) << 7, FONT_ASCII_V_HIGH, FONT_GLYPH_8X8, FONT_DRAW_DOUBLE_SIZE);
            }
            text += 2;
            break;
        }
        case 20:
        case 26:
        case 28:
        case 29:
        case 30:
        case 31: break;
        default: {
            struct FontStateFromWindow *state;
            unsigned char high = opcode;
            unsigned char low;
            unsigned int code;

            if (x2_release_is_japanese() ? (high < 0xA0) : ((signed char)high >= 0)) {
                if (cursor->flags & FONT_CURSOR_WIDE_ASCII) {
                    code = x2_xglFontAscii2Euc(high, &text);
                    high = code >> 8;
                    low = code;
                } else {
                    code = high;
                    low = 0;
                }
                text++;
            } else {
                low = text[1];
                if (x2_release_is_japanese() || xglFontIsTextureGlyphCode(high, low)) {
                    text += 2;
                    code = ((high << 8) + low) & 0xffff;
                } else {
                    low = high + 0x80;
                    high = 0xa9;
                    text++;
                    code = ((high << 8) + low) & 0xffff;
                }
            }
            state = &fontStateFromWindow;
            if ((short)state->wrap_width > 0 && opcode == ' ' &&
                (short)cursor->x - cursor->origin_x + x2_xglFontGetStringWidth2((const char *)text, 1) >
                    (short)state->wrap_width) {
                x2_xglFontFlushSubCRLF();
                text++;
            } else if (code < 0x40) {
                x2_xglFontFlushSub((opcode & 63) << 7, FONT_ASCII_V_LOW, FONT_GLYPH_8X8, FONT_DRAW_DOUBLE_SIZE);
            } else if (code < 0x80) {
                x2_xglFontFlushSub((opcode & 63) << 7, FONT_ASCII_V_HIGH, FONT_GLYPH_8X8, FONT_DRAW_DOUBLE_SIZE);
            } else if (code < 0xa0) {
                x2_xglFontFlushSub(0x1f80, FONT_ASCII_V_HIGH, FONT_GLYPH_8X8, FONT_DRAW_DOUBLE_SIZE);
            } else if (cursor->flags & FONT_CURSOR_COMPACT) {
                unsigned int glyph = x2_xglFontGetDebugCell(high, low);
                x2_xglFontFlushSub((glyph >> 16) & 0x1f80, glyph & 0xffff, FONT_GLYPH_8X8, FONT_DRAW_COMPACT);
                if (glyph & 0x20000000) {
                    x2_xglFontFlushSub((((int)glyph >> 30) + 0x3e) << 7, FONT_SYMBOL_V, 0x508, FONT_DRAW_COMPACT);
                }
            } else {
                int prop_limit = x2_release_is_japanese() ? FONT_PROPORTIONAL_GLYPHS_JP : FONT_PROPORTIONAL_GLYPHS;
                code = x2_xglFontGetGlyphIndex(high, low);
                if ((cursor->flags & FONT_CURSOR_PROPORTIONAL) && (int)code < prop_limit) {
                    unsigned int bounds = x2_xglFontGetProportionalSize(code);
                    unsigned short row = code >> 5;
                    unsigned int left = bounds & 255;
                    unsigned int right = (bounds >> 8) & 255;
                    x2_xglFontFlushSub(((code & 31) * 20 + left) * 16, row * 384 + 0x1b00, (right - left) * 256 + 0x118,
                                       FONT_DRAW_PROPORTIONAL);
                } else {
                    low = code & 31;
                    high = code >> 5;
                    x2_xglFontFlushSub(low * 320, (high & 31) * 384, 0x1318, high >> 5);
                }
            }
            break;
        }
        }
    }
}

/* The kana cell codes of the debug font, one per EUC column (copied to the stack before use). */
extern const unsigned char x2_kanaFontCodeTable[104];

/* The glyph columns of the debug font texture: the U of a glyph cell is its column << 23 (the high half of the cell
 * word). */
#define FONT_GLYPH_COLUMN(row) ((unsigned int)(row) << 23)
/* The blank cell: last column of the high ASCII block. */
#define FONT_GLYPH_BLANK (FONT_GLYPH_COLUMN(0x3F) + FONT_ASCII_V_HIGH)

/*
 * Texture cell (column << 23 | V) of an EUC code in the debug font, used by the compact text mode: the alphanumeric row
 * 0xA3, a few symbols of row 0xA1, and the kana rows 0xA4 / 0xA5 through a per-column cell table. Anything else gives
 * the blank cell.
 */
unsigned int x2_xglFontGetDebugCell(unsigned char high, unsigned char low) {
    unsigned int cell = FONT_GLYPH_BLANK;

    switch (high) {
    case EUC_ROW_SYMBOLS:
        switch (low) {
        case 0xA1: cell = 0; break;
        case 0xA2: cell = FONT_GLYPH_COLUMN(4) + FONT_SYMBOL_V; break;
        case 0xA3: cell = FONT_GLYPH_COLUMN(1) + FONT_SYMBOL_V; break;
        case 0xA6: cell = FONT_GLYPH_COLUMN(5) + FONT_SYMBOL_V; break;
        case 0xBC:
        case 0xDD: cell = FONT_GLYPH_COLUMN(16) + FONT_SYMBOL_V; break;
        }
        break;
    case EUC_ROW_ALNUM:
        if (low < 0xC0) {
            cell = FONT_GLYPH_COLUMN(low & 0x3F) + FONT_ASCII_V_LOW;
        } else {
            cell = FONT_GLYPH_COLUMN(low & 0x3F) + FONT_ASCII_V_HIGH;
        }
        break;
    case EUC_ROW_HIRAGANA:
    case EUC_ROW_KATAKANA: {
        unsigned char kana[96];

        __builtin_memcpy(kana, x2_kanaFontCodeTable, sizeof(kana));
        low = kana[low - 0xA0];
        cell = FONT_GLYPH_COLUMN(low) + ((0x101 - high) << 7);
        break;
    }
    }
    return cell;
}

const unsigned char x2_kanaFontCodeTable[104] = {
    0,   7,  17,  8,   18, 9,   19,  10, 20,  11,  21, 22, 86, 23, 87, 24,  88, 25, 89, 26, 90, 27, 91,  28,  92, 29,
    93,  30, 94,  31,  95, 32,  96,  33, 97,  15,  34, 98, 35, 99, 36, 100, 37, 38, 39, 40, 41, 42, 106, 234, 43, 107,
    235, 44, 108, 236, 45, 109, 237, 46, 110, 238, 47, 48, 49, 50, 51, 12,  52, 13, 53, 14, 54, 55, 56,  57,  58, 59,
    0,   60, 0,   0,   6,  61,  83,  0,  0,   0,   0,  0,  0,  0,  0,  0,   0,  0,  0,  0,  0,  0,  0,   0,   0,  0};

/* Glyph base per 32-code block of the EUC row 0xA3. */
extern signed char x2_fontAlnumGlyphBase[];

/* Glyph index of a few EUC symbols and of row 0xA3 (alphanumerics), or -1. */
int x2_xglFontGetAlnumGlyph(unsigned char high, unsigned char low) {
    if (high == EUC_ROW_SYMBOLS) {
        if (low == 0xA1) {
            return 0x25;
        }
        if (low == 0xA5) {
            return 0xA;
        }
    }
    if (high == EUC_ROW_ALNUM) {
        return x2_fontAlnumGlyphBase[(low - 0xA0) >> 5] + (low & 0x1F);
    }
    return -1;
}

/* xglFontGetProportionalSize's packed result: the glyph's left texel bound in
 * the low byte, its right bound in the high byte (the caller draws right - left
 * texels from left on). */
#define FONT_BOUNDS(left, right) (((right) << 8) | (left))
/* The fixed bounds while proportional_mode is set (XS1 computes a pair here). */
#define FONT_FIXED_BOUNDS FONT_BOUNDS(6, 15)

/*
 * Bounds of glyph `code`, packed as FONT_BOUNDS. The widths table of the font
 * image stores left + 1 and right - 1, so adding 0xFF restores both; a stored
 * left of 0 (now 0xFF) means no entry and gives bounds 0 to default_width.
 */
int x2_xglFontGetProportionalSize(int code) {
    struct FontStateFromWindow *state;
    struct FontImage *image;
    int bounds;

    state = &fontStateFromWindow;
    bounds = FONT_FIXED_BOUNDS;
    if (state->proportional_mode == 0) {
        bounds = 0xFFFF;
        image = (struct FontImage *)state->texture_buffer;
        bounds = (image->proportional_widths[code] + (x2_release_is_japanese() ? 0x1FF : 0xFF)) & bounds;
        if ((bounds & 0xFF) == 0xFF) {
            bounds = FONT_BOUNDS(0, state->default_width);
        }
    }
    return bounds;
}

/* ASCII character to EUC-JP code, indexed by the raw character; a control character becomes a full-width space. */
extern unsigned short x2_asciiEucTable[];

static unsigned int jp_hex_digit(signed char digit) {
    if (digit >= '0' && digit <= '9')
        return (unsigned int)(digit - '0');
    if (digit >= 'a' && digit <= 'f')
        return (unsigned int)(digit - 'a' + 10);
    if (digit >= 'A' && digit <= 'F')
        return (unsigned int)(digit - 'A' + 10);
    return 0;
}

unsigned short x2_xglFontAscii2Euc(signed char character, unsigned char **text) {
    if (character < 0x20) {
        return EUC_SPACE;
    }
    if (x2_release_is_japanese() && character == '#' && text != 0) {
        unsigned char *p = *text;
        if (p[1] == '#') {
            *text = p + 1;
            return x2_asciiEucTable['#'];
        } else {
            unsigned int val = ((jp_hex_digit((signed char)p[1]) << 4) + jp_hex_digit((signed char)p[2]) + 0x20u) & 0xFFFFu;
            *text = p + 2;
            return (unsigned short)((((val / FONT_JIS_ROW_SIZE) & 0xFFu) << 8) + (val % FONT_JIS_ROW_SIZE) + 0xD0A1u);
        }
    }
    return x2_asciiEucTable[character];
}

/* The kanji texture upload chain: transfer setup, texture, CLUT, then the draw environment. */
/* Half the font texture, in quadwords. */

/*
 * Closes an open DIRECTHL block and queues the kanji texture upload. XS1 picked the kanji or window
 * texture from `request`; XS2 only has the kanji path left and no longer reads it.
 */
/* Starts the font's drawing again: the original sent the font texture, its colour tables and
 * the draw settings to the hardware. The sheets are images of the font's twin, so what is left
 * is the draw state. */
void x2_xglFontReloadTexture(FontDrawCursor *cursor, unsigned int request) {
    (void)request;
    state_reset(cursor);
}

/* xglFontFlush's cursor defaults: screen origin, colour and alpha. */
#define FONT_SCREEN_ORIGIN_X 0x700
#define FONT_SCREEN_ORIGIN_Y 0x720
#define FONT_COLOR_INITIAL 127
#define FONT_ALPHA_SOURCE_BLEND 0x44

/* A queued record: the byte offset of the next record of its bucket, then
 * the text. */
struct FontQueueRecord {
    unsigned char next_low;
    unsigned char next_high;
};

void x2_buffer_reset(void);

void x2_xglFontFlush(void) {
    struct FontDrawCursor *cursor = &fontCursor;
    FontQueueSlot *slot;
    int remaining;

    *fontStateFromWindow.queue_cursor = 0;
    /* Everything the font queue draws is interface: text, windows and menus. */
    x2_frame_layer_begin(ZR_LAYER_INTERFACE);
    cursor->depth = -1;
    cursor->blue = FONT_COLOR_INITIAL;
    cursor->green = FONT_COLOR_INITIAL;
    cursor->red = FONT_COLOR_INITIAL;
    if (fontStateFromWindow.debug_mode) {
        cursor->offset_x = 0;
        cursor->offset_y = 0;
    } else {
        cursor->offset_x = FONT_SCREEN_ORIGIN_X;
        cursor->offset_y = FONT_SCREEN_ORIGIN_Y;
    }
    cursor->flags = 0;
    cursor->effect_y = cursor->effect_x = cursor->effect = 1;
    cursor->effect_red = 0;
    cursor->scale_x = FONT_SCALE_ONE;
    cursor->effect_green = 0;
    cursor->alpha_abcd = FONT_ALPHA_SOURCE_BLEND;
    cursor->alpha = GS_ALPHA_OPAQUE;
    cursor->effect_blue = 0;
    cursor->alpha_fix = 0;
    cursor->scale_y = FONT_SCALE_ONE;
    remaining = FONT_QUEUE_BUCKETS - 1;
    cursor->packet = 0;
    /* Nothing is drawn without a session, for example in a program that only measures text. */
    cursor->frame = x2_frame_session() != 0 ? x2_frame_current() : 0;
    x2_xglFontReloadTexture(cursor, 0x80000001);

    {
        int active_anchor = -1;

        slot = fontPrintQueueBuffer.slots;
        do {
            unsigned short offset = slot->link;
            if (offset) {
                do {
                    struct FontQueueRecord *record = (struct FontQueueRecord *)&fontPrintQueueBuffer.bytes[offset];
                    unsigned char *text = (unsigned char *)(record + 1);
                    const unsigned short own = offset;

                    offset = record->next_low + (record->next_high << 8);
                    if (fontRecordAnchor[own] != active_anchor) {
                        hd_batch_flush();
                        active_anchor = fontRecordAnchor[own];
                        x2_frame_anchor_apply(active_anchor);
                        fontDraw.changed = 1;
                    }
                    x2_xglFontFlushCore(cursor, text);
                } while (offset);
            }
            remaining--;
            slot++;
        } while (remaining >= 0);
    }
    hd_batch_flush();
    x2_frame_anchor_apply(x2_frame_anchor());
    fontDraw.changed = 1;
    x2_frame_layer_end();
    x2_buffer_reset();
}

void *x2_xglFontGetLoadAddress(void) {
    return fontStateFromWindow.texture_buffer;
}

unsigned short x2_xglFontGetFlags(void) {
    return FONT_STATE_FLAGS;
}

/* True when the program's debug option asks for the debug text (x2_xglFontDebugPrintEnable). */
static int debugPrintAllowed;

/* The retail build masks the debug print bit here, which silences the debug print of the game.
 * While the program's debug option allows the debug text, the bit is kept and set, as in the
 * developers' builds. */
void x2_xglFontSetFlags(int flags) {
    if (debugPrintAllowed)
        FONT_STATE_FLAGS = (flags & 0xFFFF) | FONT_STATE_DEBUG_PRINT;
    else
        FONT_STATE_FLAGS = flags & (0xFFFF & ~FONT_STATE_DEBUG_PRINT);
}

void x2_xglFontDebugPrintEnable(int enable) {
    debugPrintAllowed = enable != 0;
    if (debugPrintAllowed)
        fontStateFromWindow.flags |= FONT_STATE_DEBUG_PRINT;
    else
        fontStateFromWindow.flags &= ~FONT_STATE_DEBUG_PRINT;
}

static void *fontLoadedBuffer;
static ZfsSystem *fontLoadedFiles;

unsigned char x2_xglFontLoad(int font_index, CdCompletionCallback *notify) {
    unsigned char previous_font;
    int read_mode;
    const char *path;
    ZfsSystem *files = x2_files_system();

    previous_font = fontStateFromWindow.font_selection;
    fontStateFromWindow.font_selection = (unsigned char)font_index;
    if (font_index == 0)
        path = x2_release_is_japanese() ? "font0.tex" : x2_fontTexture0Path;
    else
        path = x2_release_is_japanese() ? "font1.tex" : x2_fontTexture1Path;
    if (previous_font == (unsigned char)font_index && fontLoadedBuffer == fontStateFromWindow.texture_buffer &&
        fontLoadedFiles == files && x2_font_twin_ready() && x2_font_twin_path() != 0 &&
        strcmp(x2_font_twin_path(), path) == 0 && (notify == CD_NOTIFY_CURRENT || notify == CD_NOTIFY_DUMMY)) {
        return previous_font;
    }
    read_mode = 1;
    if (notify == CD_NOTIFY_CURRENT) {
        read_mode = 0;
        notify = CD_NOTIFY_DUMMY;
    }
    if (x2_xglCdReadFile(path, fontStateFromWindow.texture_buffer, read_mode, notify) >= 0 && read_mode == 0) {
        fontLoadedBuffer = fontStateFromWindow.texture_buffer;
        fontLoadedFiles = files;
    } else {
        fontLoadedBuffer = 0;
        fontLoadedFiles = 0;
    }
    x2_font_twin_select(path);
    return previous_font;
}

void x2_xglFontInitial(void) {
    fontStateFromWindow.font_selection = 0xFF;
    fontStateFromWindow.texture_buffer = fontTextureBuffer;
    fontLoadedBuffer = 0;
    fontLoadedFiles = 0;
    x2_xglFontLoad(1, CD_NOTIFY_CURRENT);
    x2_buffer_reset();
    fontStateFromWindow.flags = FONT_STATE_ENABLED | FONT_STATE_CLIP | (debugPrintAllowed ? FONT_STATE_DEBUG_PRINT : 0);
    fontStateFromWindow.line_height = 24;
    fontStateFromWindow.default_width = 4;
    fontStateFromWindow.debug_mode = 0;
    fontStateFromWindow.proportional_mode = 0;
    fontStateFromWindow.horizontal_shift = 0;
    fontStateFromWindow.wrap_width = 0;
    fontStateFromWindow.compact_width = 16;
    fontStateFromWindow.compact_height = 16;
    fontStateFromWindow.ruby_offset_y = 2;
}

unsigned short x2_asciiEucTable[128] = {
    0,     0,     21845, 32853, 43690, 32938, 65535, 33023, 0,     0,     21845, 32853, 43690, 32938, 65535, 33023,
    43690, 32938, 43690, 32938, 43690, 32938, 43690, 32938, 65535, 33023, 65535, 33023, 65535, 33023, 65535, 33023,
    41377, 41386, 41417, 41460, 41456, 41459, 41461, 41415, 41418, 41419, 41462, 41436, 41380, 41437, 41381, 41407,
    41904, 41905, 41906, 41907, 41908, 41909, 41910, 41911, 41912, 41913, 41383, 41384, 41443, 41441, 41444, 41385,
    41463, 41921, 41922, 41923, 41924, 41925, 41926, 41927, 41928, 41929, 41930, 41931, 41932, 41933, 41934, 41935,
    41936, 41937, 41938, 41939, 41940, 41941, 41942, 41943, 41944, 41945, 41946, 41422, 41455, 41423, 41392, 41394,
    41414, 41953, 41954, 41955, 41956, 41957, 41958, 41959, 41960, 41961, 41962, 41963, 41964, 41965, 41966, 41967,
    41968, 41969, 41970, 41971, 41972, 41973, 41974, 41975, 41976, 41977, 41978, 41424, 41411, 41425, 41409, 41377};
unsigned char x2_fontPairGlyphCodes[] = {0, 0, 0, 0, 0, 0, 0, 0};
int x2_fontAsciiWidthTable[98] = {5,  4,  7,  13, 12, 15, 14, 6,  6,  6,  10, 12, 5,  6,  4,  8,  11, 6,  12, 10,
                               12, 11, 11, 11, 11, 12, 5,  4,  13, 12, 12, 9,  19, 14, 10, 13, 14, 10, 9,  14,
                               13, 5,  7,  12, 10, 16, 13, 15, 11, 15, 12, 10, 12, 12, 13, 18, 14, 14, 12, 6,
                               8,  6,  10, 5,  8,  11, 11, 10, 11, 10, 9,  11, 10, 5,  6,  10, 4,  15, 11, 11,
                               11, 11, 7,  8,  8,  10, 10, 14, 10, 10, 10, 9,  5,  9,  15, 5,  0,  0};
unsigned char x2_spcode_0[32] = {0, 1, 1, 1, 1, 1,   3, 0, 255, 0, 0, 0, 3, 1, 5, 3,
                              5, 6, 2, 2, 0, 255, 4, 7, 1,   1, 0, 1, 0, 0, 0, 0};

const char x2_fontTexture0Path[16] = "font0.us";
const char x2_fontTexture1Path[16] = "font1.us";

extern char x2_fontCommandNameMark[];
extern char x2_fontCommandNameHan[];
extern char x2_fontCommandNameProp[];
extern char x2_fontCommandNameRuby[];
extern char x2_fontCommandNameXx[];
extern char x2_fontCommandNameZoom[];
extern char x2_fontCommandNameAlpha[];
extern char x2_fontCommandNameShadow[];
extern char x2_fontCommandNameBg[];
extern char x2_fontCommandNameCol[];
extern char x2_fontCommandNameLoad[];
extern char x2_fontCommandNameSave[];
extern char x2_fontCommandNameInit[];
extern char x2_fontCommandNameRy[];
extern char x2_fontCommandNameRx[];
extern char x2_fontCommandNameAz[];
extern char x2_fontCommandNameAy[];
extern char x2_fontCommandNameAx[];
struct FontInlineCommand x2_fontInlineCommands[20] = {{x2_fontCommandNameAx, x2_xglFontCmdAx},
                                                   {x2_fontCommandNameAy, x2_xglFontCmdAx},
                                                   {x2_fontCommandNameAz, x2_xglFontCmdAx},
                                                   {x2_fontCommandNameRx, x2_xglFontCmdRx},
                                                   {x2_fontCommandNameRy, x2_xglFontCmdRx},
                                                   {x2_fontCommandNameInit, x2_xglFontCmdInit},
                                                   {x2_fontCommandNameSave, x2_xglFontCmdInit},
                                                   {x2_fontCommandNameLoad, x2_xglFontCmdInit},
                                                   {x2_fontCommandNameCol, x2_xglFontCmdCol},
                                                   {x2_fontCommandNameBg, x2_xglFontCmdBg},
                                                   {x2_fontCommandNameShadow, x2_xglFontCmdShadow},
                                                   {x2_fontCommandNameAlpha, x2_xglFontCmdAlpha},
                                                   {x2_fontCommandNameZoom, x2_xglFontCmdZoom},
                                                   {x2_fontCommandNameXx, x2_xglFontCmdXx},
                                                   {x2_fontCommandNameRuby, x2_xglFontCmdRuby},
                                                   {x2_fontCommandNameProp, x2_xglFontCmdHan},
                                                   {x2_fontCommandNameHan, x2_xglFontCmdHan},
                                                   {x2_fontCommandNameMark, x2_xglFontCmdMark},
                                                   {0, 0},
                                                   {0, 0}};
signed char x2_fontAlnumGlyphBase[16] = {-16, 10, 37, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
unsigned char x2_spCodeParameterSizeTable[8] = {2, 2, 3, 2, 2, 0, 0, 0};
char x2_fontCommandNameMark[8] = "mark";
char x2_fontCommandNameHan[8] = "han";
char x2_fontCommandNameProp[8] = "prop";
char x2_fontCommandNameRuby[8] = "ruby";
char x2_fontCommandNameXx[8] = "xx";
char x2_fontCommandNameZoom[8] = "zoom";
char x2_fontCommandNameAlpha[8] = "alpha";
char x2_fontCommandNameShadow[8] = "shadow";
char x2_fontCommandNameBg[8] = "bg";
char x2_fontCommandNameCol[8] = "col";
char x2_fontCommandNameLoad[8] = "load";
char x2_fontCommandNameSave[8] = "save";
char x2_fontCommandNameInit[8] = "init";
char x2_fontCommandNameRy[8] = "ry";
char x2_fontCommandNameRx[8] = "rx";
char x2_fontCommandNameAz[8] = "az";
char x2_fontCommandNameAy[8] = "ay";
char x2_fontCommandNameAx[8] = "ax";
signed char x2_fontOutlineDirections[4][2] = {{0, -1}, {-1, 0}, {1, 0}, {0, 1}};
