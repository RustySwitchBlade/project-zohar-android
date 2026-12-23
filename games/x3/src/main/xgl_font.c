#include "common.h"
#include "x3_original_defect.h"
#include "shared.h"
#include "main/xgl_font.h"
#include "main/xgl_cd.h"
#include "main/xglDebugFile.h"
#include "main/xgl_font_codes.h"
#include "x3_font.h"
#include "x3_frame.h"
#include "x3_release.h"
#include "x3_symbols.h"
#include "x3_ui2d.h"
#include "zohar/zlog.h"

#include "main/xgl_2.h"
#include <stdarg.h>
#include <stdio.h>

/* The font of Episode III: the text queue, its control codes and inline commands, and the drawing of the queued texts
 * at the end of the frame. The original sent each glyph's image to texture memory and drew it with register writes in
 * the packet; the port draws from sheets of the font's own bytes (x3_font.h) through the 2D state (x3_ui2d.h), which
 * the font shares with the other 2D drawers as the original shared the drawing context. */

int x3_xglFontGetStringWidth(const char *text);
int x3_xglFontGetSPcodeSize(int opcode, const unsigned char *text);
const char *x3_xglFontCopyTextUnit(char *textUnitBuffer, const char *text, int *length);

static int fontLog(void) {
    static int channel = -1;

    if (channel < 0) {
        channel = zlog_channel("x3.font");
    }
    return channel;
}

/* FontState.text_mode bits, set by the $prop and $han inline commands. */
#define FONT_MODE_PROP 1
#define FONT_MODE_HAN 2
/* Glyph indices below this have proportional bounds; others advance a fixed FONT_GLYPH_ADVANCE. */
#define FONT_PROPORTIONAL_GLYPHS 0x180
#define FONT_PROPORTIONAL_GLYPHS_JP 0xC0
#define FONT_GLYPH_ADVANCE 19
/* EUC-JP code points and rows. */
#define FONT_JIS_ROW_SIZE 94
#define EUC_FIRST 0xa1
#define EUC_ROW_SYMBOLS 0xa1
#define EUC_ROW_ALNUM 0xa3
#define EUC_ROW_HIRAGANA 0xa4
#define EUC_ROW_KATAKANA 0xa5
#define EUC_ROW_GREEK 0xa6
#define EUC_ROW_CYRILLIC 0xa7
#define EUC_ROW_BOX_DRAWING 0xa8
#define EUC_ROW_HALF_WIDTH 0xa9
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

extern unsigned char x3_spcode_0[32];
int x3_xglFontGetStringWidth2(const char *text, int delimiter);
int x3_xglFontGetGlyphWidth(int glyph, int *leftBound);
/* Defined here, not with the data above: moving it before the functions that use it changes the original code or data
 * order. */

int x3_xglFontIsTextureGlyphCode(unsigned char eucRow, unsigned char eucColumn);

#define FONT_CURSOR_PROPORTIONAL 2
#define FONT_CURSOR_WIDE_ASCII 4
/* Second half-width mode of the $han inline command ("n2"). Set and cleared by xglFontCmdHan, never read. */
#define FONT_CURSOR_WIDE_ALL 8
/* Set by "$rubys;" while the annotation is drawn in the compact size. */
#define FONT_CURSOR_COMPACT 1
/* Set between "$rubyb;" and "$rubye;": the base text of a ruby annotation was marked. */
#define FONT_CURSOR_RUBY 0x10
/* The annotation is raised by ruby_offset_y plus this many sixteenths of its compact glyph height (XS2: 8). */
#define FONT_RUBY_RAISE_SIXTEENTHS 12

#define FONT_SCALE_ONE 16
#define FONT_SCALE_PAIR_ONE ((FONT_SCALE_ONE << 16) | FONT_SCALE_ONE)
#define FONT_DEFAULT_SCALE_ONE ((FONT_SCALE_ONE << 8) | FONT_SCALE_ONE)

void x3_xglFontSetTextureFilter(FontDrawCursor *cursor, int useCursorScale);
/* Advance of each printable ASCII character (32..127) in the debug font. */
extern int fontAsciiWidthTable[];
int x3_xglFontParseNumber(const char **cursor, int *parsedNumber);
unsigned int xglFontGetDebugCell(unsigned char eucRow, unsigned char eucColumn);
int x3_xglFontGetGlyphIndex(unsigned char eucRow, unsigned char eucColumn);
/* Reads a hex number up to ';' or ',' and moves the text cursor past the delimiter; returns 0 on any other character.
 */
int x3_xglFontParseHex(const char **cursor, int *parsedNumber);

/* Texture coordinate / size / draw-flag arguments of xglFontFlushSub. */
#define FONT_ASCII_V_LOW 0x2f00
#define FONT_ASCII_V_HIGH 0x2f80
#define FONT_SYMBOL_V 0x2e80

typedef int (*FontInlineHandler)(FontDrawCursor *cursor, const char **text);

/* One entry of the inline "$name" command table; the table ends with a null name. */
struct FontInlineCommand {
    const char *name;
    FontInlineHandler parseArguments;
};

/* ax ay az rx ry init save load col bg shadow alpha zoom xx ruby prop han mark */
extern struct FontInlineCommand x3_fontInlineCommands[];
/* "[*error*:%c%c%c%c]\n" */
/* Two-byte code pairs, terminated by a 0 first byte. */
extern unsigned char fontPairGlyphCodes[];
int x3_xglFontFindPairGlyph(unsigned char eucRow, unsigned char eucColumn);

/* Glyph index of codes the font does not have (also xglFontFindPairGlyph's miss). */
#define FONT_GLYPH_NONE 0x7F
/* The level-1 kanji glyphs follow the 0x400 symbol and kana glyphs. */
#define FONT_GLYPH_KANJI_BASE 0x400
/* Set above the 12-bit glyph index on some symbol glyphs; xglFontGetProportionalSize masks it off. */
#define FONT_GLYPH_SYMBOL_FLAG 0x1000
/* The symbol-row columns whose glyphs carry FONT_GLYPH_SYMBOL_FLAG: 0xB9, 0xBC and all from 0xF9 on. */
#define EUC_SYMBOL_FLAGGED_A 0xb9
#define EUC_SYMBOL_FLAGGED_B 0xbc
#define EUC_SYMBOL_FLAGGED_FROM 0xf9

int x3_xglFontInlineCommand(FontDrawCursor *cursor, const char **text);
/* The kana cell codes of the debug font, one per EUC column (copied to the stack before use). */
extern const unsigned char kanaFontCodeTable[104];

/* The glyph rows of the debug font texture: V of a glyph cell is its row << 23. */
#define FONT_GLYPH_ROW(row) ((unsigned int)(row) << 23)
/* The blank cell: last row of the high ASCII block. */
#define FONT_GLYPH_BLANK (FONT_GLYPH_ROW(0x3F) + FONT_ASCII_V_HIGH)
/* xglFontGetProportionalSize's packed result: the glyph's left texel bound in
 * the low byte, its right bound in the high byte (the caller draws right - left
 * texels from left on). */
#define FONT_BOUNDS(left, right) (((right) << 8) | (left))
/* The fixed bounds while proportional_mode is set (XS1 computes a pair here). */
#define FONT_FIXED_BOUNDS FONT_BOUNDS(6, 15)

int x3_xglFontGetProportionalSize(int glyphCode);
/* ASCII character to EUC-JP code, indexed by the raw character; a control character becomes a full-width space. */
extern unsigned short x3_asciiEucTable[];
extern unsigned short x3_asciiEucTable[128];
extern int fontAsciiWidthTable[98];
extern struct FontInlineCommand x3_fontInlineCommands[20];

/* Converts an ASCII character to its EUC-JP code through asciiEucTable; control characters become EUC_SPACE. */
unsigned short x3_xglFontCharToEuc(signed char character) {
    if (character < 0x20) {
        return EUC_SPACE;
    }
    return x3_asciiEucTable[character];
}

/* Two byte-pair tables of (high, low) codes, zero-terminated; the font selection (xglFontState.font_selection) picks
 * the first one when it is not zero. */
extern unsigned char x3_xglFontPairTableFlagged[];
extern unsigned char x3_xglFontPairTablePlain[];
static unsigned char fontSelection(void);

/* Index of the first pair equal to (high, low) plus this base; FONT_GLYPH_NONE when no pair matches. */
#define FONT_PAIR_GLYPH_BASE 3989

/* Looks up the (eucRow, eucColumn) pair in the selected pair table; returns its glyph index or FONT_GLYPH_NONE. */
int x3_xglFontFindPairGlyph(unsigned char eucRow, unsigned char eucColumn) {
    const unsigned char *pairCursor;
    int pairMatchIndex;

    if (fontSelection() == 0) {
        pairCursor = x3_xglFontPairTablePlain;
    } else {
        pairCursor = x3_xglFontPairTableFlagged;
    }
    for (pairMatchIndex = 0; pairCursor[0] != 0; pairMatchIndex++, pairCursor += 2) {
        if (eucRow == pairCursor[0] && eucColumn == pairCursor[1]) {
            return pairMatchIndex + FONT_PAIR_GLYPH_BASE;
        }
    }
    return FONT_GLYPH_NONE;
}

/* Maps a glyph code to its proportional glyph index, following the cases of its switch. */
int x3_xglFontGetProportionalSize(int glyphCode) {
    if (glyphCode >= 192 && glyphCode < 384) {
        return glyphCode;
    }
    switch (glyphCode & 0xfff) {
    case 0: return 0;
    case 5: return 382;
    case 27:
    case 60: return 381;
    case 128:
    case 129:
    case 130:
    case 131:
    case 132:
    case 133:
    case 134:
    case 135:
    case 136:
    case 137:
    case 138:
    case 139:
    case 140: return glyphCode + 147;
    default: return 383;
    }
}

/* True when the EUC-JP pair is drawn from the texture font (the rows and symbols its tests list); a zero column never
 * is. */
int x3_xglFontIsTextureGlyphCode(unsigned char eucRow, unsigned char eucColumn) {
    if (x3_release_is_japanese()) {
        return eucRow >= 0xA0;
    }
    if (eucColumn == 0) {
        return 0;
    }
    if (eucRow == 164 || eucRow == 166) {
        return 1;
    }
    if (eucRow == 161 &&
        (eucColumn == 189 || eucColumn == 218 || eucColumn == 219 || eucColumn == 223 || eucColumn == 238 ||
         eucColumn == 249 || eucColumn == 250 || eucColumn == 251 || eucColumn == 252)) {
        return 1;
    }
    if (eucRow == 162 && ((unsigned char)(eucColumn + 94) < 5 || eucColumn == 170 || eucColumn == 171 ||
                          eucColumn == 172 || eucColumn == 173 || eucColumn == 246)) {
        return 1;
    }
    if (eucRow == 163 && eucColumn >= 176 && eucColumn < 186) {
        return 1;
    }
    if (eucRow == 173 && (unsigned char)(eucColumn + 75) < 3) {
        return 1;
    }
    return 0;
}

struct FontStateQueue {
    unsigned char *texture_buffer;
    unsigned short fontFlags;
    unsigned char font_selection;
    unsigned char unmodeled_07;
    /* Glyph images uploaded since the font packet was built (the glyph draw counts them). */
    unsigned short glyph_upload_count;
    unsigned char unmodeled_0a[2];
    unsigned char default_width;
    /* Added to each glyph advance; "$xx7,N;". */
    signed char character_spacing;
    /* FONT_CONFIG_WRAP_WIDTH: a space starts a new line when the next word would end past it (0: no wrap). */
    unsigned short wrap_width;
    /* FONT_CONFIG_DEFAULT_WIDTH, "$xx1,N;". */
    unsigned char glyph_default_width;
    /* FONT_MODE_* bits, set by $prop/$han and the ruby annotation. */
    unsigned char text_mode;
    /* FONT_CONFIG_PROPORTIONAL_MODE, "$xx3,N;". */
    unsigned char proportional_mode;
    /* Slant of the glyphs in pixels: the glyph draw shifts the top corners right by it (X2 horizontal_shift). */
    unsigned char horizontal_shift;
    /* Set: the glyphs are depth tested (TEST_1 GEQUAL) and do not write Z. */
    unsigned char depth_test;
    unsigned char unmodeled_15[7];
    /* The text an include command puts in front of each debug line; null when none is set. */
    const char *debug_prefix;
    /* "$rubyb;" marks where the base text of a ruby annotation starts. */
    const unsigned char *ruby_base;
    /* From the end of the annotation back to the end of its base text; set by "$rubys;". */
    unsigned short ruby_advance;
    unsigned short ruby_offset_y;
    union {
        unsigned short default_scale;
        struct {
            signed char compact_width;
            signed char compact_height;
        };
    };
    unsigned char unmodeled_2a[6];
    unsigned char word_buffer[256];
    unsigned char *queue_cursor;
    /* The queued text the inline commands are parsed from; queue_cursor runs through it. */
    unsigned char queue[0x244C];
};

static struct FontStateQueue xglFontState;

static unsigned char fontSelection(void) {
    return xglFontState.font_selection;
}

/* The 1-bit glyph plane behind the font texture: 0x800 bytes at texture_buffer + 0x78400, eight pixels per byte, the
 * marks of the narrow font. The original expanded it to bytes and sent it to texture memory when a font was read and
 * before a frame whose debug print was on. The port's mark sheet is built from the plane itself (x3_font.h): this hands
 * the font's bytes over again. */
void x3_xglFontUploadPlane(void) {
    x3_font_bytes_set(xglFontState.texture_buffer);
}

/* The font's Z test when xglFontState.depth_test is set, else always. */
#define FONT_ZTST_GEQUAL 2
#define FONT_ZTST_ALWAYS 1
/* The alpha test of the plain effects: method 6, pass where alpha is greater than the reference 0. */
#define FONT_ATST_NOTEQUAL 6

/* The drawing state the font set last, as its register writes left it: handed to the 2D state again after a callback
 * of a text, which may draw with a state of its own. */
static struct {
    unsigned char alpha_abcd;
    unsigned char alpha_fix;
    unsigned char alpha_test;
    unsigned char ztst;
    unsigned char depth_write;
    unsigned char linear;
} fontGs;

static void fontBatchFlush(void);

static void fontGsBlend(unsigned char abcd, unsigned char fix) {
    fontBatchFlush();
    fontGs.alpha_abcd = abcd;
    fontGs.alpha_fix = fix;
    x3_ui2d_blend(abcd & 3, (abcd >> 2) & 3, (abcd >> 4) & 3, (abcd >> 6) & 3, fix);
}

static void fontGsTest(int alphaTest, int ztst) {
    fontBatchFlush();
    fontGs.alpha_test = (unsigned char)alphaTest;
    fontGs.ztst = (unsigned char)ztst;
    x3_ui2d_test(alphaTest, alphaTest ? FONT_ATST_NOTEQUAL : 0, 0, 0, 0, 0, 1, ztst);
}

static void fontGsDepthWrite(int on) {
    fontBatchFlush();
    fontGs.depth_write = (unsigned char)on;
    x3_ui2d_depth_write(on);
}

static void fontGsFilter(int linear) {
    fontBatchFlush();
    fontGs.linear = (unsigned char)linear;
    x3_ui2d_filter(linear);
}

/* Hands the font's state to the 2D state again. */
static void fontGsApply(void) {
    fontGsBlend(fontGs.alpha_abcd, fontGs.alpha_fix);
    fontGsTest(fontGs.alpha_test, fontGs.ztst);
    fontGsDepthWrite(fontGs.depth_write);
    fontGsFilter(fontGs.linear);
}

/* The reset of the original's packet: nearest sampling, the Z test GEQUAL without the alpha test, no blending
 * (ALPHA 0 gives the source colour). */
static void fontGsReset(void) {
    fontGsFilter(0);
    fontGsTest(0, FONT_ZTST_GEQUAL);
    fontGsBlend(0, 0);
}

/* Sets the font's depth state: Z written only with the depth test flag set (the original's ZBUF mask is the flag's
 * inverse), the Z test GEQUAL with that flag, else always, and the alpha test for effects 0 and 2..4. */
void x3_xglFontQueueEffectTest(FontDrawCursor *cursor) {
    int ztst;

    ztst = xglFontState.depth_test != 0 ? FONT_ZTST_GEQUAL : FONT_ZTST_ALWAYS;
    fontGsDepthWrite(xglFontState.depth_test != 0);
    switch (cursor->effect) {
    case 0:
    case 2:
    case 3:
    case 4: fontGsTest(1, ztst); break;
    /* case 1 is its own test in the original's decision tree, with the default's code */
    case 1:
    default: fontGsTest(0, ztst); break;
    }
}

/*
 * Sets the 1:1 (nearest) or the scaled (linear) texture filter. The scale is the default scale when useCursorScale is
 * 0, else the cursor scale; with the filter bit 0x10 of fontFlags clear the 1:1 packet is always used.
 */
void x3_xglFontSetTextureFilter(FontDrawCursor *cursor, int useCursorScale) {
    int scaled;

    if (useCursorScale == 0) {
        scaled = xglFontState.default_scale != FONT_DEFAULT_SCALE_ONE;
    } else {
        scaled = cursor->scale_x != FONT_SCALE_ONE || cursor->scale_y != FONT_SCALE_ONE;
    }
    if (!(xglFontState.fontFlags & 0x10)) {
        scaled = 0;
    }
    fontGsFilter(scaled);
}

/* Flags of a position command: which of x, y and depth follow. */
#define FONT_POS_SET_X 0x01
#define FONT_POS_SET_Y 0x02
#define FONT_POS_SET_DEPTH 0x04

struct FontPositionCommand {
    unsigned char opcode;
    unsigned char presentFlags;
    unsigned char x_high;
    unsigned char x_low;
    unsigned char y_high;
    unsigned char y_low;
    unsigned char depth_high;
    unsigned char depth_middle;
    unsigned char depth_low;
};

/* Whether the queue has room for a unit of size bytes and the zero that ends the queued text. The queue holds one
 * frame of text. B41: the original wrote on past the end of the queue (into the font texture behind it)
 * when a frame queued more text. The port leaves out the whole units that do not fit, so a text keeps every control
 * code whole. */
static int fontQueueRoom(int size) {
    static int reported;

    if (xglFontState.queue_cursor + size + 1 <= xglFontState.queue + sizeof(xglFontState.queue)) {
        return 1;
    }
    if (!reported) {
        reported = 1;
        X3_ORIGINAL_DEFECT(B41, "the text queue of a frame is full, the text after it is left out");
    }
    return 0;
}

/* PORT: the anchor of the interface element that queued each text (x3_frame_anchor), kept by the place of the text's
 * first byte in the queue, so that the flush draws each text where the element that printed it lies in a wider
 * picture. Every function that appends to the queue notes it, and the flush reads the one at a text's start. */
static unsigned char fontQueueAnchor[sizeof(xglFontState.queue)];

static void fontQueueAnchorNote(void) {
    fontQueueAnchor[xglFontState.queue_cursor - xglFontState.queue] = (unsigned char)x3_frame_anchor();
}

/* Appends a 9-byte FONT_OP_POSITION command (x, y and depth) to the queue. */
void x3_xglFontAppendPosition(int x, int y, int depth) {
    struct FontPositionCommand *command = (struct FontPositionCommand *)xglFontState.queue_cursor;

    if (!fontQueueRoom(sizeof(*command))) {
        return;
    }
    fontQueueAnchorNote();

    command->opcode = FONT_OP_POSITION;
    command->presentFlags = FONT_POS_SET_X | FONT_POS_SET_Y | FONT_POS_SET_DEPTH;
    command->x_high = x >> 8;
    command->x_low = x;
    command->y_high = y >> 8;
    command->y_low = y;
    command->depth_high = depth >> 16;
    command->depth_middle = depth >> 8;
    command->depth_low = depth;
    xglFontState.queue_cursor += sizeof(*command);
}

/*
 * Size in bytes of the control code opcode whose text follows: from spcode_0, with the POSITION code sized by
 * its parameter mask and the CONFIG code by its length byte.
 */
int x3_xglFontGetSPcodeSize(int opcode, const unsigned char *text) {
    unsigned char commandSize;

    opcode &= 0xff;
    commandSize = x3_spcode_0[opcode];

    if (commandSize == 255) {
        switch (opcode) {
        case FONT_OP_POSITION: {
            unsigned char parameter_sizes[8] = {2, 2, 3, 2, 2, 0, 0, 0};
            unsigned char parameterMask = text[1];
            int bit;

            commandSize = 1;
            for (bit = 0; bit < 8; bit++) {
                if (parameterMask & 1) {
                    commandSize += parameter_sizes[bit];
                }
                parameterMask >>= 1;
            }
            break;
        }
        case FONT_OP_CONFIG: commandSize = text[1] + 1; break;
        }
    }

    return commandSize;
}

#define FONT_NUMERIC_FLOAT 0xff

struct FontNumericCommand {
    unsigned char opcode;
    unsigned char radix;
    unsigned char digits_minus_one;
    unsigned char numberTopByte;
    unsigned char numberSecondByte;
    unsigned char numberThirdByte;
    unsigned char numberLowByte;
};

/*
 * Expands the printf-style queue record: %b/%d/%x numbers, %f floats, %s strings and %c characters become
 * FONT_OP_NUMBER or raw queue bytes; %$ and %% are literal. Other control codes copy their parameter bytes. The
 * arguments are arguments[0].text, the format, then one element per conversion.
 */
/* PORT: the Xbox names of the buttons in the text just queued from start, which ends with its zero at the queue cursor
 * (x3_symbols.h). Only the characters between the commands change (a line break is one of the characters, so that a
 * name split over two lines is found), and the text never grows: the cursor moves back by what it lost. The text was
 * measured before it was queued, so this changes the picture alone. */
#define FONT_WORDS_BYTES 1024

static void fontQueueButtonWords(unsigned char *start) {
    unsigned char *read = start;
    unsigned char *write = start;
    unsigned char *end = xglFontState.queue_cursor - 1;

    while (read < end) {
        if (*read < 32 && *read != '\n') {
            int size = x3_xglFontGetSPcodeSize(*read, read) + 1;

            memmove(write, read, (size_t)size);
            write += size;
            read += size;
        } else {
            unsigned char *run = read;
            char words[FONT_WORDS_BYTES];
            size_t length;

            while (read < end && (*read >= 32 || *read == '\n')) {
                read++;
            }
            length = (size_t)(read - run);
            if (length < sizeof(words)) {
                length = x3_symbols_words((const char *)run, length, words, sizeof(words));
                memcpy(write, words, length);
            } else {
                memmove(write, run, length);
            }
            write += length;
        }
    }
    *write++ = 0;
    xglFontState.queue_cursor = write;
}

void x3_xglFontPrintSub(const FontPrintArgument *arguments) {
    const FontPrintArgument *argumentWords = arguments;
    const char *text = argumentWords[0].text;
    unsigned char currentByte = *text;
    unsigned char *queued = xglFontState.queue_cursor;

    fontQueueAnchorNote();
    argumentWords++;
    for (;;) {
        unsigned int character;

        if (*text == 0) {
            break;
        }
        character = *text & 0xff;

        if (character < 32) {
            int copyRemaining = x3_xglFontGetSPcodeSize(character, (const unsigned char *)text);

            if (!fontQueueRoom(copyRemaining + 1)) {
                break;
            }
            for (; copyRemaining >= 0; copyRemaining--) {
                *xglFontState.queue_cursor++ = *text++;
            }
        } else if (character == '%') {
            int fieldWidth = 0;
            unsigned int radix;

            text++;
            for (;;) {
                character = (unsigned char)*text++;

                switch (character) {
                case '0':
                case '1':
                case '2':
                case '3':
                case '4':
                case '5':
                case '6':
                case '7':
                case '8':
                case '9': fieldWidth = fieldWidth * 10 + (character - '0'); continue;
                case 'b': radix = 2; goto numeric_tail;
                case 'd': radix = 10; goto numeric_tail;
                case 'x':
                    radix = 16;
                numeric_tail: {
                    unsigned long long numberValue = (unsigned int)argumentWords[0].integer;
                    struct FontNumericCommand *command = (struct FontNumericCommand *)xglFontState.queue_cursor;

                    argumentWords++;
                    if (fieldWidth == 0) {
                        fieldWidth = 1;
                    }
                    if (!fontQueueRoom(sizeof(*command))) {
                        break;
                    }
                    command->opcode = FONT_OP_NUMBER;
                    command->radix = radix;
                    command->digits_minus_one = fieldWidth - 1;
                    command->numberTopByte = numberValue >> 24;
                    command->numberSecondByte = numberValue >> 16;
                    command->numberThirdByte = numberValue >> 8;
                    command->numberLowByte = numberValue;
                    xglFontState.queue_cursor += sizeof(*command);
                } break;
                case 'f': {
                    float realValue = ZGS_DOUBLE_TO_FLOAT(argumentWords[0].real);
                    unsigned int bits;
                    struct FontNumericCommand *command = (struct FontNumericCommand *)xglFontState.queue_cursor;

                    memcpy(&bits, &realValue, sizeof(bits));
                    argumentWords++;
                    if (!fontQueueRoom(sizeof(*command))) {
                        break;
                    }
                    command->opcode = FONT_OP_NUMBER;
                    command->radix = FONT_NUMERIC_FLOAT;
                    command->digits_minus_one = 0xff;
                    command->numberTopByte = bits >> 24;
                    command->numberSecondByte = bits >> 16;
                    command->numberThirdByte = bits >> 8;
                    command->numberLowByte = bits;
                    xglFontState.queue_cursor += sizeof(*command);
                } break;
                case 's': {
                    const unsigned char *stringArg = (const unsigned char *)argumentWords[0].text;

                    argumentWords++;
                    /* The string is copied as it is, its control codes whole. */
                    while (stringArg != 0 && *stringArg != 0) {
                        int unitSize = *stringArg < 32 ? x3_xglFontGetSPcodeSize(*stringArg, stringArg) + 1 : 1;

                        if (!fontQueueRoom(unitSize)) {
                            break;
                        }
                        while (unitSize-- > 0) {
                            *xglFontState.queue_cursor++ = *stringArg++;
                        }
                    }
                    break;
                }
                case 'c':
                    character = (unsigned char)argumentWords[0].integer;
                    argumentWords++;
                    /* fall through */
                case '$':
                case '%':
                    if (fontQueueRoom(1)) {
                        *xglFontState.queue_cursor++ = character;
                    }
                    break;
                default: break;
                }
                break;
            }
        } else {
            text++;
            if (fontQueueRoom(1)) {
                *xglFontState.queue_cursor++ = currentByte;
            }
        }
        currentByte = *text;
    }
    *xglFontState.queue_cursor++ = 0;
    if (x3_symbols_xbox()) {
        fontQueueButtonWords(queued);
    }
}

/* Queues a plain string, copying each control code with its parameter bytes; the queue ends with a 0 byte. */
void x3_xglFontPrintDirectCore(const char *text) {
    unsigned char *queued = xglFontState.queue_cursor;

    if (text == 0) {
        return;
    }
    fontQueueAnchorNote();
    while (*text != 0) {
        unsigned char character = *text;

        int commandBytes = 0;

        if (character < 32) {
            commandBytes = x3_xglFontGetSPcodeSize(character, (const unsigned char *)text);
        }
        if (!fontQueueRoom(commandBytes + 1)) {
            break;
        }
        while (commandBytes > 0) {
            *xglFontState.queue_cursor++ = *text++;
            commandBytes--;
        }
        *xglFontState.queue_cursor++ = *text++;
    }
    *xglFontState.queue_cursor++ = 0;
    if (x3_symbols_xbox()) {
        fontQueueButtonWords(queued);
    }
}

/* Positions the text at (x, y) at the given depth (Z), then queues its printf-style arguments. */
void x3_xglFontPrintf(int x, int y, unsigned int depth, const FontPrintArgument *arguments) {
    x3_xglFontAppendPosition(x, y, depth);
    x3_xglFontPrintSub(arguments);
}

void x3_xglFontPrintDirectCore(const char *text);

/* Positions the plain text at (x, y) at the given depth (Z) and queues it. The third parameter is a depth, not a
 * colour. */
void x3_xglFontPrint(int x, int y, unsigned int depth, const char *text) {
    x3_xglFontAppendPosition(x, y, depth);
    x3_xglFontPrintDirectCore(text);
}

/* Queues a plain text string at the current position. */
void x3_xglFontPrintDirect(const char *text) {
    x3_xglFontPrintDirectCore(text);
}

/* A FONT_OP_CALLBACK command: three bytes that name the call and a 32-bit argument, big-endian, then the terminator
 * byte that closes the queue (X2 FontExtRecord). The original wrote the function's 24-bit address. */
struct FontCallbackRecord {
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

/* The callbacks a text names by number (control code 23): the functions registered with xglFontRegisterExtFunc, number
 * 1 and up, and the calls queued for this frame by xglFontPrintExtFunc, their index with FONT_EXT_QUEUED_CALL. */
#define FONT_EXT_QUEUED_CALL 0x800000u
#define FONT_QUEUED_CALLS 512

typedef struct FontQueuedCall {
    FontExtFunc function;
    void *argument;
} FontQueuedCall;

static FontExtCodeFunc fontExtCodeFunctions[FONT_EXT_CODE_FUNCTIONS];
static int fontExtCodeFunctionCount;
static FontQueuedCall fontQueuedCalls[FONT_QUEUED_CALLS];
static unsigned int fontQueuedCallCount;

/* The texts an include command (control code 22) names, by their index: the original wrote the text's address. */
#define FONT_INCLUDES 64
static const char *fontIncludes[FONT_INCLUDES];
static unsigned int fontIncludeCount;

int x3_xglFontRegisterExtFunc(FontExtCodeFunc function) {
    int i;

    for (i = 0; i < fontExtCodeFunctionCount; i++) {
        if (fontExtCodeFunctions[i] == function) {
            return i + 1;
        }
    }
    if (fontExtCodeFunctionCount >= FONT_EXT_CODE_FUNCTIONS) {
        zlog_write(fontLog(), ZLOG_ERROR, "the table of text callbacks is full");
        return 0;
    }
    fontExtCodeFunctions[fontExtCodeFunctionCount++] = function;
    return fontExtCodeFunctionCount;
}

/* Queues a call of function(argument) (X2 xglFontPrintExtFunc; this build ignores the OT argument). */
void x3_xglFontPrintExtFunc(int ot, FontExtFunc function, void *argument) {
    struct FontCallbackRecord *record;
    unsigned int call;

    (void)ot;
    if (fontQueuedCallCount >= FONT_QUEUED_CALLS) {
        static int reported;

        if (!reported) {
            reported = 1;
            zlog_write(fontLog(), ZLOG_WARN, "more than %d text callbacks queued in a frame", FONT_QUEUED_CALLS);
        }
        return;
    }
    if (!fontQueueRoom(sizeof(*record) - 1)) {
        return;
    }
    fontQueueAnchorNote();
    call = fontQueuedCallCount++;
    fontQueuedCalls[call].function = function;
    fontQueuedCalls[call].argument = argument;
    call |= FONT_EXT_QUEUED_CALL;
    record = (struct FontCallbackRecord *)xglFontState.queue_cursor;
    record->opcode = FONT_OP_CALLBACK;
    record->function_high = call >> 16;
    record->function_middle = call >> 8;
    record->function_low = call;
    record->argument_high = 0;
    record->argument_mid_high = 0;
    record->argument_mid_low = 0;
    record->argument_low = 0;
    record->terminator = 0;
    xglFontState.queue_cursor += sizeof(*record);
}

/* Sets the text an include command puts in front of every debug line (null for none). */
void x3_xglFontDebugPrefixSet(const char *prefix) {
    xglFontState.debug_prefix = prefix;
}

/* The arguments of a formatted print in the order of the format's conversions (the original copied 30 words of its
 * variable arguments, whatever their kinds). Returns the number of elements written after the format. */
static int fontCollectArguments(FontPrintArgument *arguments, int capacity, const char *format, va_list list) {
    const char *scan = format;
    int count = 0;

    arguments[0].text = format;
    while (*scan != 0 && count + 1 < capacity) {
        if ((unsigned char)*scan < 32) {
            scan += x3_xglFontGetSPcodeSize((unsigned char)*scan, (const unsigned char *)scan) + 1;
            continue;
        }
        if (*scan++ != '%') {
            continue;
        }
        while (*scan >= '0' && *scan <= '9') {
            scan++;
        }
        switch (*scan) {
        case 'b':
        case 'd':
        case 'x':
        case 'c': arguments[++count].integer = (unsigned int)va_arg(list, int); break;
        case 'f': arguments[++count].real = va_arg(list, double); break;
        case 's': arguments[++count].text = va_arg(list, const char *); break;
        default: break;
        }
        if (*scan != 0) {
            scan++;
        }
    }
    return count;
}

/*
 * Debug print: does nothing unless fontFlags bit 0x2 is set. Collects the format and its arguments, queues them at
 * (x, y) with an INCLUDE of the debug prefix (or a RESET) and prints them through xglFontPrintSub.
 */
void x3_xglFontDebugPrintf(int x, int y, const char *format, ...) {
    FontPrintArgument arguments[32];
    va_list vaList;

    if (!(xglFontState.fontFlags & 0x2)) {
        return;
    }
    xglFontState.fontFlags |= 0x80;
    va_start(vaList, format);
    fontCollectArguments(arguments, 32, format, vaList);
    va_end(vaList);
    x3_xglFontAppendPosition(x << 1, y << 1, -1);
    if (xglFontState.debug_prefix != 0 && fontIncludeCount < FONT_INCLUDES) {
        if (fontQueueRoom(5)) {
            unsigned int prefix = fontIncludeCount++;
            unsigned char *command = xglFontState.queue_cursor;

            fontIncludes[prefix] = xglFontState.debug_prefix;
            command[0] = FONT_OP_INCLUDE;
            command[1] = prefix >> 24;
            command[2] = prefix >> 16;
            command[3] = prefix >> 8;
            command[4] = prefix;
            xglFontState.queue_cursor += 5;
        }
    } else if (fontQueueRoom(1)) {
        *xglFontState.queue_cursor++ = FONT_OP_RESET;
    }
    x3_xglFontPrintSub(arguments);
}

/* Advance of an ASCII glyph drawn with the narrow font, before the glyph scale. */
#define FONT_ASCII_ADVANCE 16

/*
 * Width of `text` in pixels up to its end or, when `delimiter` is set, up to the next space after the
 * first character. Inline "$...;" commands and control codes update the text mode, the glyph scale and
 * the character spacing on the way, as the drawing code would.
 */
int x3_xglFontGetStringWidth2(const char *text, int delimiter) {
    int compact = 0;
    int width = 0;
    int scale = FONT_SCALE_ONE;
    int first = 1;
    unsigned char high;

    if (text == 0) {
        return 0;
    }
    while (*text != 0 && (high = *text, !(!first && delimiter != 0 && high == ' '))) {
        if (high == '$') {
            if (text[1] == 'p' && text[2] == 'r' && text[3] == 'o' && text[4] == 'p') {
                xglFontState.text_mode &= ~FONT_MODE_PROP;
                xglFontState.text_mode |= text[5] & FONT_MODE_PROP;
            } else if (text[1] == 'h' && text[2] == 'a' && text[3] == 'n') {
                xglFontState.text_mode &= ~FONT_MODE_HAN;
                xglFontState.text_mode |= (text[4] & 1) << 1;
            } else if (text[1] == 'x' && text[2] == 'x') {
                if (text[3] == '1' && text[4] == ',') {
                    const char *number = text + 5;
                    int value;

                    x3_xglFontParseNumber(&number, &value);
                    xglFontState.glyph_default_width = value;
                }
                if (text[3] == '3' && text[4] == ',') {
                    const char *number = text + 5;
                    int value;

                    x3_xglFontParseNumber(&number, &value);
                    xglFontState.proportional_mode = value;
                }
                if (text[3] == '7' && text[4] == ',') {
                    const char *number = text + 5;
                    int value;

                    x3_xglFontParseNumber(&number, &value);
                    xglFontState.character_spacing = value;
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
                        scan += x3_xglFontGetSPcodeSize(*scan, scan + 1);
                    }
                    scan++;
                }
            } else if (text[1] == 'z' && text[2] == 'o' && text[3] == 'o' && text[4] == 'm') {
                const char *number = text + 5;
                int value;

                x3_xglFontParseNumber(&number, &value);
                scale = value;
            }
            do {
                high = *text++;
            } while (high != ';');
        } else if (high < 0x20) {
            switch (high) {
            case FONT_OP_SCALE: scale = text[1]; break;
            case FONT_OP_CONFIG:
                switch (text[2]) {
                case FONT_CONFIG_DEFAULT_WIDTH: xglFontState.glyph_default_width = text[3]; break;
                case FONT_CONFIG_PROPORTIONAL_MODE: xglFontState.proportional_mode = text[3]; break;
                }
                break;
            case FONT_OP_COMPACT: compact = text[1]; break;
            case FONT_OP_STYLE: xglFontState.text_mode = text[1]; break;
            }
            text += x3_xglFontGetSPcodeSize(high, (const unsigned char *)text) + 1;
        } else {
            unsigned char low;
            /* The glyph index, then its advance. */
            int glyph;

            if (high < 0xa0) {
                if ((signed char)high >= 0) {
                    if (!(xglFontState.text_mode & FONT_MODE_HAN)) {
                        text++;
                        width += (FONT_ASCII_ADVANCE * scale) >> 4;
                        first = 0;
                        continue;
                    }
                }
            }
            if ((signed char)high >= 0) {
                unsigned short code = x3_xglFontCharToEuc(high);

                text++;
                low = code;
                high = code >> 8;
            } else {
                low = text[1];
                if (x3_xglFontIsTextureGlyphCode(high, low)) {
                    text += 2;
                } else {
                    text++;
                    low = high + 0x80;
                    high = EUC_ROW_HALF_WIDTH;
                }
            }
            glyph = x3_xglFontGetGlyphIndex(high, low);
            if (compact) {
                glyph = x3_xglFontGetGlyphWidth(x3_xglFontGetProportionalSize(glyph), 0);
            } else if ((xglFontState.text_mode & FONT_MODE_PROP) &&
                       glyph < (x3_release_is_japanese() ? FONT_PROPORTIONAL_GLYPHS_JP : FONT_PROPORTIONAL_GLYPHS)) {
                glyph = x3_xglFontGetGlyphWidth(glyph, 0);
            } else {
                glyph = FONT_GLYPH_ADVANCE;
            }
            width += ((glyph + xglFontState.character_spacing) * scale) >> 4;
        }
        first = 0;
    }
    return width;
}

/* Width in pixels of the whole string (xglFontGetStringWidth2 with no delimiter). */
int x3_xglFontGetStringWidth(const char *text) {
    return x3_xglFontGetStringWidth2(text, 0);
}

/*
 * Copies the next unit of `text` into `word` (the font state's word buffer when null): any control
 * codes with their parameters and "$...;" commands (a "$rubys;" block up to its "$rubye"), then one
 * character of one or two bytes. Stores the bytes taken in *length (if given) and returns the text
 * after them.
 */
const char *x3_xglFontCopyTextUnit(char *textUnitBuffer, const char *text, int *length) {
    const unsigned char *cursor = (const unsigned char *)text;
    unsigned char eucRow;

    if (textUnitBuffer == 0) {
        textUnitBuffer = (char *)xglFontState.word_buffer;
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
                        scan += x3_xglFontGetSPcodeSize(*scan, scan + 1);
                    }
                    scan++;
                }
            }
            while (*cursor != ';') {
                *textUnitBuffer++ = *cursor++;
            }
        } else if (*cursor < 0x20) {
            int remaining = x3_xglFontGetSPcodeSize(*cursor, cursor);

            while (remaining >= 0) {
                *textUnitBuffer++ = *cursor++;
                remaining--;
            }
        } else {
            int wide;

            eucRow = *cursor;
            wide = x3_xglFontIsTextureGlyphCode(eucRow, cursor[1]);
            *textUnitBuffer = eucRow;
            if (wide) {
                textUnitBuffer[1] = cursor[1];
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
 * Adds whole text units (xglFontCopyTextUnit) from text while their total width stays within *width;
 * stores the width used in *width and returns the number of bytes taken. No code of the game calls it.
 */
int x3_xglFontFitWords(const char *text, int *width) {
    const char *cursor = text;
    int totalWidth = 0;

    while (*cursor != 0) {
        int length;
        const char *nextCursor = x3_xglFontCopyTextUnit((char *)xglFontState.word_buffer, cursor, &length);

        xglFontState.word_buffer[length] = 0;
        totalWidth += x3_xglFontGetStringWidth2((const char *)xglFontState.word_buffer, 0);
        if (*width < totalWidth) {
            break;
        }
        cursor = nextCursor;
    }
    *width = totalWidth;
    return cursor - text;
}

/*
 * Reads a hex number up to ';' or ',' and moves the text cursor past the delimiter; returns 0 on any
 * other character.
 */
int x3_xglFontParseHex(const char **cursor, int *parsedNumber) {
    const char *text = *cursor;
    unsigned int hexValue = 0;
    unsigned char ch = *text++;

    while (ch != ';' && ch != ',') {
        hexValue = (hexValue << 4) + ch;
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
        case '9': hexValue -= '0'; break;
        case 'A':
        case 'B':
        case 'C':
        case 'D':
        case 'E':
        case 'F':
            hexValue += 'a' - 'A';
            /* fall through */
        case 'a':
        case 'b':
        case 'c':
        case 'd':
        case 'e':
        case 'f': hexValue -= 'a' - 10; break;
        default: return 0;
        }
        ch = *text++;
    }
    *parsedNumber = hexValue;
    *cursor = text;
    return 1;
}

/*
 * Reads a number up to ';' or ',' and moves the text cursor past the delimiter: an optional sign, then
 * decimal digits or "0x" and a hex number (xglFontParseHex). Returns 0 on any other character.
 */
int x3_xglFontParseNumber(const char **cursor, int *parsedNumber) {
    const unsigned char *text = (const unsigned char *)*cursor;
    int sign = 1;
    int magnitude = 0;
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
        *cursor = text + 2;
        if (!x3_xglFontParseHex(cursor, &magnitude)) {
            return 0;
        }
        *parsedNumber = sign * magnitude;
        return 1;
    }
    ch = *text++;
    while (ch != ';' && ch != ',') {
        if ((unsigned char)(ch - '0') >= 10) {
            return 0;
        }
        magnitude = magnitude * 10 + ch - '0';
        ch = *text++;
    }
    *cursor = text;
    *parsedNumber = sign * magnitude;
    return 1;
}

/* Inline position command: the letter before the number picks x (also the line origin), y or depth. */
int x3_xglFontCmdAx(FontDrawCursor *cursor, const char **text) {
    const char *parseCursor = *text;
    unsigned char axis = parseCursor[-1];
    int axisPosition;

    if (!x3_xglFontParseNumber(&parseCursor, &axisPosition)) {
        return 0;
    }
    switch (axis) {
    case 'x':
        cursor->x = axisPosition;
        cursor->origin_x = axisPosition;
        break;
    case 'y': cursor->y = axisPosition; break;
    case 'z': cursor->depth = axisPosition; break;
    default: return 0;
    }
    *text = parseCursor;
    return 1;
}

/* Inline move command: adds the number to x or y, picked by the letter before it. */
int x3_xglFontCmdRx(FontDrawCursor *cursor, const char **text) {
    const char *parseCursor = *text;
    unsigned char axis = parseCursor[-1];
    int axisDelta;

    if (!x3_xglFontParseNumber(&parseCursor, &axisDelta)) {
        return 0;
    }
    switch (axis) {
    case 'x': cursor->x += axisDelta; break;
    case 'y': cursor->y += axisDelta; break;
    default: return 0;
    }
    *text = parseCursor;
    return 1;
}

#define FONT_COLOR_NEUTRAL 0x80
#define FONT_ALPHA_NEUTRAL 0x80
#define FONT_EFFECT_PLAIN 1

/*
 * Inline reset command ($init;, $save; and $load;): restores the default colour, effect, alpha, scale and
 * text state, resets the drawing state (the original's reset packet) and skips the command letter.
 */
int x3_xglFontCmdInit(FontDrawCursor *cursor, const char **text) {
    cursor->blue = FONT_COLOR_NEUTRAL;
    cursor->drawFlags &= 0xF8;
    cursor->green = FONT_COLOR_NEUTRAL;
    cursor->red = FONT_COLOR_NEUTRAL;
    cursor->alpha = FONT_ALPHA_NEUTRAL;
    cursor->effect = FONT_EFFECT_PLAIN;
    cursor->effect_x = 1;
    cursor->effect_y = 1;
    cursor->scale_x = FONT_SCALE_ONE;
    cursor->scale_y = FONT_SCALE_ONE;
    cursor->effect_red = 0;
    cursor->effect_green = 0;
    cursor->effect_blue = 0;
    cursor->effect_alpha = 0;
    cursor->alpha_abcd = 0;
    cursor->alpha_fix = 0;
    fontGsReset();
    xglFontState.default_width = 24;
    xglFontState.depth_test = 1;
    xglFontState.compact_width = FONT_SCALE_ONE;
    xglFontState.compact_height = FONT_SCALE_ONE;
    xglFontState.glyph_default_width = 4;
    xglFontState.character_spacing = 0;
    xglFontState.proportional_mode = 0;
    xglFontState.horizontal_shift = 0;
    (*text)++;
    xglFontState.ruby_offset_y = 2;
    xglFontState.wrap_width = 0;
    return 1;
}

/* Inline colour command "col": reads a 0xBBGGRR value after the text cursor into the draw colour. */
int x3_xglFontCmdCol(FontDrawCursor *cursor, const char **text) {
    const char *parseCursor = *text;
    const char *textAfterColor;
    int packedColor;

    if (!x3_xglFontParseHex(&parseCursor, &packedColor)) {
        return 0;
    }
    textAfterColor = parseCursor;
    cursor->blue = (unsigned int)packedColor >> 16;
    cursor->green = (unsigned int)packedColor >> 8;
    cursor->red = packedColor;
    *text = textAfterColor;
    return 1;
}

/* Inline background command: "N;" with N = 0..3 selects the glyph effect; xglFontQueueEffectTest sends its
 * TEST_1 setting. */
int x3_xglFontCmdBg(FontDrawCursor *cursor, const char **text) {
    const unsigned char *next = (const unsigned char *)*text;
    int digit;

    if (next[1] == ';') {
        digit = next[0];
        if (digit < '4') {
            if (digit >= '0') {
                *text = (const char *)(next + 2);
                cursor->effect = next[0] - '0';
                x3_xglFontQueueEffectTest(cursor);
                return 1;
            }
        }
    }
    return 0;
}

/* Inline shadow command: reads an x offset, a y offset and a hex colour, then sets the effect offsets and colour bytes.
 */
int x3_xglFontCmdShadow(FontDrawCursor *cursor, const char **text) {
    struct {
        const char *parseCursor;
        int x;
        int y;
        int color;
    } shadowParse;

    shadowParse.parseCursor = *text;
    if (!x3_xglFontParseNumber(&shadowParse.parseCursor, &shadowParse.x)) {
        return 0;
    }
    if (!x3_xglFontParseNumber(&shadowParse.parseCursor, &shadowParse.y)) {
        return 0;
    }
    if (!x3_xglFontParseHex(&shadowParse.parseCursor, &shadowParse.color)) {
        return 0;
    }
    cursor->effect_x = shadowParse.x;
    cursor->effect_y = shadowParse.y;
    cursor->effect_red = shadowParse.color;
    cursor->effect_green = (unsigned int)shadowParse.color >> 8;
    cursor->effect_blue = (unsigned int)shadowParse.color >> 16;
    cursor->effect_alpha = (unsigned int)shadowParse.color >> 24;
    *text = shadowParse.parseCursor;
    return 1;
}

/*
 * Inline blend command: six numbers A, B, C, D (2 bits each of ALPHA_1), the mode byte and the
 * alpha value; writes ALPHA_1 at once.
 */
int x3_xglFontCmdAlpha(FontDrawCursor *cursor, const char **text) {
    int alphaParameters[6];
    const char *parseCursor = *text;
    int alphaIndex;

    for (alphaIndex = 0; alphaIndex < 6; alphaIndex++) {
        if (!x3_xglFontParseNumber(&parseCursor, &alphaParameters[alphaIndex])) {
            return 0;
        }
    }
    *text = parseCursor;
    cursor->alpha_abcd =
        alphaParameters[0] + (alphaParameters[1] << 2) + (alphaParameters[2] << 4) + (alphaParameters[3] << 6);
    cursor->alpha_fix = alphaParameters[4];
    cursor->alpha = alphaParameters[5];
    fontGsBlend(cursor->alpha_abcd, cursor->alpha_fix);
    return 1;
}

/*
 * Inline zoom command: "x;" or "x,y;" sets the glyph scale (1/16 units) and picks the texture filter.
 * The parse cursor and the parsed values are one local record: the parsers take their addresses, and
 * only as members of one object do the reloads after the calls match the original.
 */
int x3_xglFontCmdZoom(FontDrawCursor *cursor, const char **text) {
    struct {
        const char *parseCursor;
        int scale_x;
        int scale_y;
    } zoomParse;

    zoomParse.parseCursor = *text;
    if (!x3_xglFontParseNumber(&zoomParse.parseCursor, &zoomParse.scale_x)) {
        return 0;
    }
    if (((const unsigned char *)zoomParse.parseCursor)[-1] == ';') {
        zoomParse.scale_y = zoomParse.scale_x;
    } else if (!x3_xglFontParseNumber(&zoomParse.parseCursor, &zoomParse.scale_y)) {
        return 0;
    }
    *text = zoomParse.parseCursor;
    cursor->scale_x = zoomParse.scale_x;
    cursor->scale_y = zoomParse.scale_y;
    x3_xglFontSetTextureFilter(cursor, 1);
    return 1;
}

/* The region repeat of the texture clamp (code 19 and "$xx5"): the masks and the random offset the original wrote,
 * which the port's draws do not take (a glyph is drawn whole). Reported once. */
static void fontRegionRepeat(int horizontal, int vertical) {
    static int reported;

    if ((horizontal != 0 || vertical != 0) && !reported) {
        reported = 1;
        zlog_write(fontLog(), ZLOG_WARN, "a text asks for the region repeat of the glyph texture (%d, %d), not drawn",
                   horizontal, vertical);
    }
}

/*
 * Inline $xx; command: the first number selects the target (0 the line height, 1 the default glyph width, 2 the wrap
 * width, 3 the proportional mode, 4 the horizontal shift, 5 the region repeat of the texture clamp, 6 the depth test
 * flag, 7 the character spacing). Returns 0 on a parse failure.
 */
int x3_xglFontCmdXx(FontDrawCursor *cursor, const char **text) {
    const char *parseCursor = *text;
    int xxValue;

    if (!x3_xglFontParseNumber(&parseCursor, &xxValue)) {
        return 0;
    }
    switch (xxValue) {
    case 0:
        if (!x3_xglFontParseNumber(&parseCursor, &xxValue)) {
            return 0;
        }
        xglFontState.default_width = xxValue;
        break;
    case 1:
        if (!x3_xglFontParseNumber(&parseCursor, &xxValue)) {
            return 0;
        }
        xglFontState.glyph_default_width = xxValue;
        break;
    case 2:
        if (!x3_xglFontParseNumber(&parseCursor, &xxValue)) {
            return 0;
        }
        xglFontState.wrap_width = xxValue;
        break;
    case 3:
        if (!x3_xglFontParseNumber(&parseCursor, &xxValue)) {
            return 0;
        }
        xglFontState.proportional_mode = xxValue;
        break;
    case 4:
        if (!x3_xglFontParseNumber(&parseCursor, &xxValue)) {
            return 0;
        }
        xglFontState.horizontal_shift = xxValue;
        break;
    case 5: {
        int horizontal_repeat;
        int vertical_repeat;

        if (!x3_xglFontParseNumber(&parseCursor, &horizontal_repeat)) {
            return 0;
        }
        if ((unsigned char)parseCursor[-1] == ';') {
            vertical_repeat = horizontal_repeat;
        } else if (!x3_xglFontParseNumber(&parseCursor, &vertical_repeat)) {
            return 0;
        }
        /* The random offsets of a mask with bit 0x80 still take their numbers, as the original drew them. */
        if (horizontal_repeat & 0x80) {
            x3_xglSRand();
        }
        if (vertical_repeat & 0x80) {
            x3_xglSRand();
        }
        fontRegionRepeat(horizontal_repeat, vertical_repeat);
        break;
    }
    case 6:
        if (!x3_xglFontParseNumber(&parseCursor, &xxValue)) {
            return 0;
        }
        xglFontState.depth_test = xxValue;
        break;
    case 7:
        if (!x3_xglFontParseNumber(&parseCursor, &xxValue)) {
            return 0;
        }
        xglFontState.character_spacing = xxValue;
        break;
    default: return 0;
    }
    *text = parseCursor;
    return 1;
}

/*
 * Inline ruby commands: $rubyb; marks the base text, $rubys; lays the annotation out above it (compact text,
 * advance and width from both widths), $rubye; restores the cursor, $rubyz and $rubyy set the compact size and
 * the raise. Returns 0 on a bad command.
 */
int x3_xglFontCmdRuby(FontDrawCursor *cursor, const char **text) {
    const unsigned char *next;
    /* kept: the address of next is taken for the first parser call; it fixes the memory accesses and reloads. */
    const char **parse = (const char **)&next;
    unsigned char flags;
    int width;
    int height;
    int offset;

    next = (const unsigned char *)*text;
    flags = cursor->drawFlags;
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

            rise = xglFontState.ruby_offset_y + ((xglFontState.compact_height * FONT_RUBY_RAISE_SIXTEENTHS) >> 4);
            cursor->y -= rise;
            mode = 0;
            if (cursor->drawFlags & FONT_CURSOR_PROPORTIONAL) {
                mode = FONT_MODE_PROP;
            }
            if (cursor->drawFlags & FONT_CURSOR_WIDE_ASCII) {
                mode |= FONT_MODE_HAN;
            }
            xglFontState.text_mode = mode;
            base = xglFontState.ruby_base;
            word = xglFontState.word_buffer;
            while (base < next - 7) {
                *word++ = *base++;
            }
            *word = 0;
            base_width = x3_xglFontGetStringWidth2((const char *)xglFontState.word_buffer, 0);
            out = xglFontState.word_buffer;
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
                    int commandBytes = x3_xglFontGetSPcodeSize(*source, source);

                    for (; commandBytes >= 0; commandBytes--) {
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
            ruby_width = x3_xglFontGetStringWidth2((const char *)xglFontState.word_buffer, 0);
            xglFontState.ruby_advance = base_width / 2 - ruby_width / 2;
            cursor->x += -(base_width / 2) - ruby_width / 2;
        }
        x3_xglFontSetTextureFilter(cursor, 0);
        flags |= FONT_CURSOR_COMPACT;
        break;
    case 'e':
        if (next[-1] != ';') {
            return 0;
        }
        if (flags & FONT_CURSOR_RUBY) {
            int rise = xglFontState.ruby_offset_y + ((xglFontState.compact_height * FONT_RUBY_RAISE_SIXTEENTHS) >> 4);

            cursor->y += rise;
            cursor->x += xglFontState.ruby_advance;
        }
        x3_xglFontSetTextureFilter(cursor, 1);
        flags &= ~(FONT_CURSOR_RUBY | FONT_CURSOR_COMPACT);
        break;
    case 'b':
        if (next[-1] != ';') {
            return 0;
        }
        flags |= FONT_CURSOR_RUBY;
        xglFontState.ruby_base = next;
        break;
    case 'z':
        next--;
        if (x3_xglFontParseNumber(parse, &width)) {
            if (next[-1] == ';') {
                height = width;
            } else if (!x3_xglFontParseNumber((const char **)&next, &height)) {
                break;
            }
            xglFontState.compact_width = width;
            xglFontState.compact_height = height;
        }
        break;
    case 'y':
        next--;
        if (x3_xglFontParseNumber((const char **)&next, &offset)) {
            xglFontState.ruby_offset_y = offset;
        }
        break;
    default: return 0;
    }
    cursor->drawFlags = flags;
    *text = (const char *)next;
    return 1;
}

/*
 * Inline width command: "n0;" / "n1;" / "n2;" pick the half-width mode, "p0;" / "p1;" proportional
 * spacing; the letter stands in front of the text cursor.
 */
int x3_xglFontCmdHan(FontDrawCursor *cursor, const char **text) {
    const unsigned char *parseCursor = (const unsigned char *)*text;
    unsigned char drawFlags = cursor->drawFlags;

    if (parseCursor[1] != ';') {
        return 0;
    }
    switch (parseCursor[-1]) {
    case 'p':
        drawFlags &= ~FONT_CURSOR_PROPORTIONAL;
        switch (parseCursor[0]) {
        case '0': break;
        case '1': drawFlags |= FONT_CURSOR_PROPORTIONAL; break;
        default: return 0;
        }
        break;
    case 'n':
        drawFlags &= ~(FONT_CURSOR_WIDE_ASCII | FONT_CURSOR_WIDE_ALL);
        switch (parseCursor[0]) {
        case '0': break;
        case '1': drawFlags |= FONT_CURSOR_WIDE_ASCII; break;
        case '2': drawFlags |= FONT_CURSOR_WIDE_ALL; break;
        default: return 0;
        }
        break;
    default: return 0;
    }
    cursor->drawFlags = drawFlags;
    *text = parseCursor + 2;
    return 1;
}

void x3_xglFontFlushSubMark(int markIndex);

/* Inline "$mark;" command: a hex index is parsed from the text and drawn through xglFontFlushSubMark. */
int x3_xglFontCmdMark(FontDrawCursor *cursor, const char **text) {
    const char *position = *text;
    int markIndex;

    if (!x3_xglFontParseHex(&position, &markIndex)) {
        return 0;
    }
    x3_xglFontFlushSubMark(markIndex);
    *text = position;
    return 1;
}

/*
 * Runs the inline command after the '$' at *text: the first table name that is a prefix of the text
 * wins, its handler parses the arguments. Unknown names are reported with their first four characters.
 */
int x3_xglFontInlineCommand(FontDrawCursor *cursor, const char **text) {
    const char *parseCursor = *text + 1;
    struct FontInlineCommand *command = x3_fontInlineCommands;
    FontInlineHandler commandParser = 0;
    while (command->name != 0) {
        const char *name = command->name;
        const char *scan = parseCursor;

        while (*name == *scan) {
            name++;
            scan++;
        }
        if (*name == 0) {
            parseCursor = scan;
            commandParser = command->parseArguments;
            break;
        }
        command++;
    }
    if (commandParser != 0) {
        if (commandParser(cursor, &parseCursor)) {
            *text = parseCursor;
            return 1;
        }
    } else {
        printf("[*error*:%c%c%c%c]\n", (unsigned char)parseCursor[0], (unsigned char)parseCursor[1],
               (unsigned char)parseCursor[2], (unsigned char)parseCursor[3]);
    }
    return 0;
}

/* Empties the queue: text mode 0, queue cursor back at the start of the queue, no debug prefix. */
void x3_xglFontBufferReset(void) {
    xglFontState.text_mode = 0;
    xglFontState.queue_cursor = xglFontState.queue;
    xglFontState.debug_prefix = 0;
    fontQueuedCallCount = 0;
    fontIncludeCount = 0;
}

/* The glyph's palette is picked by the code's palette bits (0xC00): four palettes, one per 2-bit level. */
#define FONT_GLYPH_CLUT_MASK 0xC00
#define FONT_GLYPH_CLUT_SHIFT 10
#define FONT_GLYPH_INDEX_MASK 0x3FF
/* The widest glyph texture span (texels) and the clip limit of the 12.4 corner positions. */
#define FONT_GLYPH_TEXTURE_SPAN_MAX 0x140
#define FONT_GLYPH_CLIP_LIMIT 0xF000
/* The corners sit half a pixel up and left of the cursor (12.4 fixed point). */
#define FONT_GLYPH_LEFT_BIAS 8
#define FONT_GLYPH_TOP_BIAS 9
/* The console sampled a texel at its corner, the port at its centre: the corners move by half a pixel. */
#define FONT_PIXEL_CENTER 8
#define FONT_EFFECT_SHADOW 2
#define FONT_EFFECT_OUTLINE 3
#define FONT_EFFECT_BOLD 4

/* The effect offsets (x, y pairs in effect units, ended by 0, 0): shadow, outline, bold. */
extern signed char x3_fontEffectShadowOffsets[];
extern signed char x3_fontEffectOutlineOffsets[];
extern signed char x3_fontEffectBoldOffsets[];

/* The draw cursor of the flush (the original kept it at the base of the scratchpad). */
static FontDrawCursor fontCursor;

/* PORT: the button whose Xbox glyph the next glyph is drawn as, or -1 (x3_symbols.h). Set by x3_xglFontFlushCore
 * around the draw of a symbol that names a button. */
static int fontSymbolButton = -1;
/* PORT: nonzero when the next x3_xglFontFlushSub call draws a proportional glyph (eligible for mod.toml font_margin). */
static int fontGlyphProportional = 0;

/* 12 evenly spaced unit circle directions (k * 30 deg), scaled by 256 for smooth HD outlines. */
static const short fontHdOutlineRing[12][2] = {
    {256, 0},   {222, 128},   {128, 222},   {0, 256},    {-128, 222}, {-222, 128},
    {-256, 0},  {-222, -128}, {-128, -222}, {0, -256},   {128, -222}, {222, -128},
};

/* Batched glyph vertex buffers keyed by (pass, sheet, kind, blend).
 * Pass 0 is flushed before Pass 1:
 *   HD mode (fontBatchHdMode == 1): pass 0 = outline/shadow (depth - 1), pass 1 = glyph faces (depth)
 *   SD mode (fontBatchHdMode == 0): pass 0 = glyph faces (depth), pass 1 = shadow/outline/bold (depth - 1) */
#define FONT_BATCH_PASSES 2
#define FONT_BATCH_BUCKETS 8
#define FONT_BATCH_VERTS 3072

typedef struct FontBatchBucket {
    ZrImage *sheet;
    int width;
    int height;
    int kind;
    int blend;
    int count;
    X3DrawVertex verts[FONT_BATCH_VERTS];
} FontBatchBucket;

static FontBatchBucket fontBatch[FONT_BATCH_PASSES][FONT_BATCH_BUCKETS];
static int fontBatchCount[FONT_BATCH_PASSES];
static int fontBatchHdMode = -1;
static unsigned int fontBatchDepth = 0;

static uint32_t fontPackRgba(unsigned char red, unsigned char green, unsigned char blue, unsigned char alpha) {
    return (uint32_t)red | ((uint32_t)green << 8) | ((uint32_t)blue << 16) | ((uint32_t)alpha << 24);
}

static void fontSetCorner(X3DrawVertex *vertex, unsigned int x, unsigned int y, unsigned int depth, int u, int v,
                          uint32_t rgba) {
    vertex->x = (int32_t)((x + FONT_PIXEL_CENTER) & 0xFFFF);
    vertex->y = (int32_t)((y + FONT_PIXEL_CENTER) & 0xFFFF);
    vertex->z = depth;
    vertex->rgba = rgba;
    vertex->u = u;
    vertex->v = v;
}

static void fontBatchFlush(void) {
    int pass;
    int i;

    if (fontBatchHdMode < 0) {
        return;
    }
    for (pass = 0; pass < FONT_BATCH_PASSES; pass++) {
        for (i = 0; i < fontBatchCount[pass]; i++) {
            FontBatchBucket *b = &fontBatch[pass][i];

            if (b->count > 0) {
                int flags = b->blend;

                if (b->kind == X3_DRAW_TRIANGLES) {
                    flags |= X3_UI2D_GOURAUD;
                }
                x3_ui2d_draw_image(b->sheet, b->width, b->height, b->kind, flags, b->verts, b->count);
                b->count = 0;
            }
        }
        fontBatchCount[pass] = 0;
    }
    fontBatchHdMode = -1;
}

static FontBatchBucket *fontBatchAcquire(int hdMode, int pass, unsigned int depth, ZrImage *sheet, int sheetWidth,
                                         int sheetHeight, int kind, int blend, int neededVerts) {
    int i;
    FontBatchBucket *b;

    if (fontBatchHdMode >= 0 && (fontBatchHdMode != hdMode || fontBatchDepth != depth)) {
        fontBatchFlush();
    }
    /* When depth test is disabled (FONT_ZTST_ALWAYS), painter's order matters: do not reorder
     * across different sheets/kinds/blends within a pass, and flush whenever the single active
     * bucket does not match. */
    if (xglFontState.depth_test == 0 && fontBatchCount[pass] > 0) {
        b = &fontBatch[pass][fontBatchCount[pass] - 1];
        if (b->sheet != sheet || b->kind != kind || b->blend != blend || b->count + neededVerts > FONT_BATCH_VERTS) {
            fontBatchFlush();
        } else {
            fontBatchHdMode = hdMode;
            fontBatchDepth = depth;
            return b;
        }
    }
    for (i = 0; i < fontBatchCount[pass]; i++) {
        b = &fontBatch[pass][i];
        if (b->sheet == sheet && b->kind == kind && b->blend == blend) {
            if (b->count + neededVerts > FONT_BATCH_VERTS) {
                fontBatchFlush();
                break;
            }
            fontBatchHdMode = hdMode;
            fontBatchDepth = depth;
            return b;
        }
    }
    if (fontBatchCount[pass] >= FONT_BATCH_BUCKETS) {
        fontBatchFlush();
    }
    b = &fontBatch[pass][fontBatchCount[pass]++];
    b->sheet = sheet;
    b->width = sheetWidth;
    b->height = sheetHeight;
    b->kind = kind;
    b->blend = blend;
    b->count = 0;
    fontBatchHdMode = hdMode;
    fontBatchDepth = depth;
    return b;
}

static void fontEmitQuadTriangles(FontBatchBucket *b, unsigned int left, unsigned int top, unsigned int right,
                                  unsigned int bottom, unsigned int depth, int u0, int v0, int u1, int v1,
                                  uint32_t rgba) {
    X3DrawVertex *v = &b->verts[b->count];

    fontSetCorner(&v[0], left, top, depth, u0, v0, rgba);
    fontSetCorner(&v[1], right, top, depth, u1, v0, rgba);
    fontSetCorner(&v[2], left, bottom, depth, u0, v1, rgba);
    v[3] = v[2];
    v[4] = v[1];
    fontSetCorner(&v[5], right, bottom, depth, u1, v1, rgba);
    b->count += 6;
}

static void fontEmitSprite(FontBatchBucket *b, unsigned int left, unsigned int top, unsigned int right,
                           unsigned int bottom, unsigned int depth, int u0, int v0, int u1, int v1, uint32_t rgba) {
    X3DrawVertex *v = &b->verts[b->count];

    fontSetCorner(&v[0], left, top, depth, u0, v0, rgba);
    fontSetCorner(&v[1], right, bottom, depth, u1, v1, rgba);
    b->count += 2;
}

/* Draws one glyph at the draw cursor: uploads its image (index and CLUT from code) and sends a textured sprite
 * (a slanted strip with the horizontal shift) of size texels from (textureU, 0) to (textureU + size, height),
 * then the shadow, outline or bold copies of the cursor's effect. The cursor advances by the drawn width. */
void x3_xglFontFlushSub(int code, int textureU, int size, int height) {
    FontDrawCursor *cursor = &fontCursor;
    ZrImage *sheet;
    signed char *offset;
    int sheetWidth;
    int sheetHeight;
    int glyphU;
    int glyphV;
    int drawWidth;
    int drawHeight;
    int effectX;
    int effectY;
    unsigned int left;
    unsigned int top;
    int shiftedLeft;
    int depth;
    int blend;
    const ZGameRunArgs *session;
    int margin;
    int padLeft = 0;
    int padRight = 0;
    int padULeft;
    int padURight;
    int drawPadLeft;
    int drawPadRight;
    int u0;
    int u1;
    unsigned int quadLeft;
    unsigned int quadShiftedLeft;
    unsigned int quadRight;
    unsigned int quadShiftedRight;
    uint32_t faceRgba;
    uint32_t effectRgba;
    int hdEffect;

    /* kept: the original clamps size itself to the texture span and keeps the unclamped copy in drawWidth. */
    drawWidth = size;
    size = size > FONT_GLYPH_TEXTURE_SPAN_MAX ? FONT_GLYPH_TEXTURE_SPAN_MAX : size;
    drawWidth = (drawWidth * (short)cursor->scale_x) >> 4;
    left = (((short)cursor->offset_x + (short)cursor->x) << 4) - FONT_GLYPH_LEFT_BIAS;
    top = (((short)cursor->offset_y + (short)cursor->y) << 4) - FONT_GLYPH_TOP_BIAS;
    effectX = cursor->effect_x * (short)cursor->scale_x;
    effectY = cursor->effect_y * (short)cursor->scale_y;
    drawHeight = (height * (short)cursor->scale_y) >> 4;
    cursor->x += (drawWidth + xglFontState.character_spacing * (short)cursor->scale_x) >> 4;
    if (left > FONT_GLYPH_CLIP_LIMIT || top > FONT_GLYPH_CLIP_LIMIT) {
        return;
    }
    session = x3_frame_session();
    margin = (session != 0 && session->font_margin > 0) ? (session->font_margin > 4 ? 4 : session->font_margin) : 0;
    if (margin > 0 && fontGlyphProportional && fontSymbolButton < 0 && cursor->effect != FONT_EFFECT_PLAIN) {
        int spanStart = textureU >> 4;
        int spanEnd = (textureU + size) >> 4;

        if (spanStart > 0) {
            padLeft = spanStart < margin ? spanStart : margin;
        }
        if (spanEnd < X3_FONT_GLYPH_WIDTH) {
            int availRight = X3_FONT_GLYPH_WIDTH - spanEnd;
            padRight = availRight < margin ? availRight : margin;
        }
    }
    padULeft = padLeft << 4;
    padURight = padRight << 4;
    drawPadLeft = (padULeft * (short)cursor->scale_x) >> 4;
    drawPadRight = (padURight * (short)cursor->scale_x) >> 4;
    shiftedLeft = (int)left + (xglFontState.horizontal_shift << 4);
    quadLeft = left - drawPadLeft;
    quadShiftedLeft = (unsigned int)shiftedLeft - drawPadLeft;
    quadRight = left + drawWidth + drawPadRight;
    quadShiftedRight = (unsigned int)shiftedLeft + drawWidth + drawPadRight;

    /* Scissor and viewport culling before looking up sheets or emitting outline/shadow/face quads. */
    {
        int absEffX = effectX < 0 ? -effectX : effectX;
        int absEffY = effectY < 0 ? -effectY : effectY;
        int maxEffX = cursor->effect >= FONT_EFFECT_SHADOW ? absEffX + 16 : 0;
        int maxEffY = cursor->effect >= FONT_EFFECT_SHADOW ? absEffY + 16 : 0;
        int minRawX = (int)(quadLeft < quadShiftedLeft ? quadLeft : quadShiftedLeft) - maxEffX;
        int maxRawX = (int)(quadRight > quadShiftedRight ? quadRight : quadShiftedRight) + maxEffX;
        int minRawY = (int)top - maxEffY;
        int maxRawY = (int)(top + drawHeight) + maxEffY;

        if (minRawX >= 0 && maxRawX < 0x10000 && minRawY >= 0 && maxRawY < 0x10000) {
            int gx0 = (minRawX + FONT_PIXEL_CENTER) - (X3_DRAW_ORIGIN_X << 4);
            int gx1 = (maxRawX + FONT_PIXEL_CENTER) - (X3_DRAW_ORIGIN_X << 4);
            int gy0 = (minRawY + FONT_PIXEL_CENTER) - (X3_DRAW_ORIGIN_Y << 4);
            int gy1 = (maxRawY + FONT_PIXEL_CENTER) - (X3_DRAW_ORIGIN_Y << 4);
            int sx0, sy0, sx1, sy1;

            if (x3_ui2d_get_scissor(&sx0, &sy0, &sx1, &sy1)) {
                if (sx0 >= sx1 || sy0 >= sy1 || gx1 <= (sx0 << 4) || gx0 >= (sx1 << 4) || gy1 <= (sy0 << 4) ||
                    gy0 >= (sy1 << 4)) {
                    return;
                }
            } else if (gy1 <= 0 || gy0 >= (ZR_GAME_HEIGHT << 4) || gx1 <= (-512 * 16) || gx0 >= (1024 * 16)) {
                return;
            }
        }
    }

    xglFontState.glyph_upload_count++;
    sheet = x3_font_glyph_sheet((code & FONT_GLYPH_CLUT_MASK) >> FONT_GLYPH_CLUT_SHIFT, &sheetWidth, &sheetHeight);
    if (sheet == 0) {
        return;
    }
    x3_font_glyph_origin(code & FONT_GLYPH_INDEX_MASK, &glyphU, &glyphV);
    if (fontSymbolButton >= 0) {
        /* PORT: the glyph of the Xbox button in the place of the symbol that names it (x3_symbols.h). */
        int symbolsWidth;
        int symbolsHeight;
        ZrImage *symbols = x3_symbols_font_sheet(&symbolsWidth, &symbolsHeight);

        if (symbols != 0) {
            sheet = symbols;
            sheetWidth = symbolsWidth;
            sheetHeight = symbolsHeight;
            x3_symbols_font_origin(fontSymbolButton, &glyphU, &glyphV);
        }
    }
    glyphU = (glyphU << 4) + textureU;
    glyphV <<= 4;
    u0 = glyphU - padULeft;
    u1 = glyphU + size + padURight;
    depth = cursor->depth;
    faceRgba = fontPackRgba(cursor->red, cursor->green, cursor->blue, cursor->alpha);
    if (xglFontState.horizontal_shift != 0) {
        /* The slanted glyph: two triangles whose top corners are moved right by the shift. */
        FontBatchBucket *b =
            fontBatchAcquire(0, 0, depth, sheet, sheetWidth, sheetHeight, X3_DRAW_TRIANGLES, X3_UI2D_BLEND, 6);
        X3DrawVertex *v = &b->verts[b->count];

        fontSetCorner(&v[0], quadShiftedLeft, top, depth, u0, glyphV, faceRgba);
        fontSetCorner(&v[1], quadShiftedRight, top, depth, u1, glyphV, faceRgba);
        fontSetCorner(&v[2], quadLeft, top + drawHeight, depth, u0, glyphV + height, faceRgba);
        v[3] = v[2];
        v[4] = v[1];
        fontSetCorner(&v[5], quadRight, top + drawHeight, depth, u1, glyphV + height, faceRgba);
        b->count += 6;
        return;
    }
    hdEffect = zr_image_scale(sheet) > 1 &&
               (cursor->effect == FONT_EFFECT_SHADOW || cursor->effect == FONT_EFFECT_OUTLINE) &&
               !(session != 0 && session->disable_font_shadow);
    if (hdEffect) {
        /* High-res replacement font with built-in shadow/outline: emit effect copies into pass 0
         * at depth - 1 using X3_DRAW_TRIANGLES (preserving sub-console-pixel offsets and preventing
         * AA edge halos; X3 already uses FONT_ZTST_GEQUAL), then emit the main glyph into pass 1 at depth. */
        FontBatchBucket *effBucket;
        FontBatchBucket *faceBucket;

        blend = cursor->effect_alpha == 1 ? 0 : X3_UI2D_BLEND;
        effectRgba = fontPackRgba(cursor->effect_red, cursor->effect_green, cursor->effect_blue, cursor->alpha);
        if (cursor->effect == FONT_EFFECT_SHADOW) {
            int shadowCount = 0;

            for (offset = x3_fontEffectShadowOffsets; offset[0] != 0 || offset[1] != 0; offset += 2) {
                shadowCount++;
            }
            if (shadowCount > 0) {
                effBucket = fontBatchAcquire(1, 0, depth, sheet, sheetWidth, sheetHeight, X3_DRAW_TRIANGLES, blend,
                                             shadowCount * 6);
                for (offset = x3_fontEffectShadowOffsets; offset[0] != 0 || offset[1] != 0; offset += 2) {
                    int offsetX = offset[0] * effectX;
                    int offsetY = offset[1] * effectY;

                    fontEmitQuadTriangles(effBucket, quadShiftedLeft + offsetX, top + offsetY, quadRight + offsetX,
                                          top + drawHeight + offsetY, depth - 1, u0, glyphV, u1, glyphV + height,
                                          effectRgba);
                }
            }
        } else {
            int absX = effectX < 0 ? -effectX : effectX;
            int absY = effectY < 0 ? -effectY : effectY;
            int maxR = absX > absY ? absX : absY;
            int rings = maxR > 0 ? (maxR + 15) / 16 : 0;
            int r;
            int k;

            if (rings > 0) {
                effBucket =
                    fontBatchAcquire(1, 0, depth, sheet, sheetWidth, sheetHeight, X3_DRAW_TRIANGLES, blend, rings * 12 * 6);
                for (r = 1; r <= rings; r++) {
                    int rx = effectX * r / rings;
                    int ry = effectY * r / rings;

                    for (k = 0; k < 12; k++) {
                        int sx = fontHdOutlineRing[k][0] * rx;
                        int sy = fontHdOutlineRing[k][1] * ry;
                        int offsetX = (sx + (sx >= 0 ? 128 : -128)) / 256;
                        int offsetY = (sy + (sy >= 0 ? 128 : -128)) / 256;

                        if (effBucket->count + 6 > FONT_BATCH_VERTS) {
                            effBucket =
                                fontBatchAcquire(1, 0, depth, sheet, sheetWidth, sheetHeight, X3_DRAW_TRIANGLES, blend, 6);
                        }
                        fontEmitQuadTriangles(effBucket, quadShiftedLeft + offsetX, top + offsetY, quadRight + offsetX,
                                              top + drawHeight + offsetY, depth - 1, u0, glyphV, u1, glyphV + height,
                                              effectRgba);
                    }
                }
            }
        }
        faceBucket = fontBatchAcquire(1, 1, depth, sheet, sheetWidth, sheetHeight, X3_DRAW_TRIANGLES, X3_UI2D_BLEND, 6);
        fontEmitQuadTriangles(faceBucket, quadShiftedLeft, top, quadRight, top + drawHeight, depth, u0, glyphV, u1,
                              glyphV + height, faceRgba);
        if (xglFontState.depth_test == 0) {
            fontBatchFlush();
        }
        return;
    }
    {
        FontBatchBucket *faceBucket =
            fontBatchAcquire(0, 0, depth, sheet, sheetWidth, sheetHeight, X3_DRAW_SPRITES, X3_UI2D_BLEND, 2);

        fontEmitSprite(faceBucket, quadShiftedLeft, top, quadRight, top + drawHeight, depth, u0, glyphV, u1,
                       glyphV + height, faceRgba);
    }
    if (cursor->effect < FONT_EFFECT_SHADOW) {
        return;
    }
    blend = X3_UI2D_BLEND;
    if (cursor->effect == FONT_EFFECT_BOLD) {
        offset = x3_fontEffectBoldOffsets;
        effectRgba = faceRgba;
    } else {
        if (session != 0 && session->disable_font_shadow) {
            return;
        }
        effectRgba = fontPackRgba(cursor->effect_red, cursor->effect_green, cursor->effect_blue, cursor->alpha);
        if (cursor->effect == FONT_EFFECT_SHADOW) {
            offset = x3_fontEffectShadowOffsets;
        } else {
            offset = x3_fontEffectOutlineOffsets;
        }
        if (cursor->effect_alpha == 1) {
            /* The sprite without alpha blending. */
            blend = 0;
        }
    }
    /* The copies lie one depth step behind the glyph. */
    {
        int effCount = 0;
        signed char *scan;

        for (scan = offset; scan[0] != 0 || scan[1] != 0; scan += 2) {
            effCount++;
        }
        if (effCount > 0) {
            FontBatchBucket *effBucket =
                fontBatchAcquire(0, 1, depth, sheet, sheetWidth, sheetHeight, X3_DRAW_SPRITES, blend, effCount * 2);

            for (; offset[0] != 0 || offset[1] != 0; offset += 2) {
                int offsetX = offset[0] * effectX;
                int offsetY = offset[1] * effectY;

                fontEmitSprite(effBucket, quadShiftedLeft + offsetX, top + offsetY, quadRight + offsetX,
                               top + drawHeight + offsetY, depth - 1, u0, glyphV, u1, glyphV + height, effectRgba);
            }
            if (xglFontState.depth_test == 0) {
                fontBatchFlush();
            }
        }
    }
}

/* The mark sprite: one textured sprite without blending from the mark sheet (512 x 32 texels, palette 0). Marks are 64
 * to a row of 8 texels: column (code & 0x3F) * 8 texels, row (code >> 6) * 8 texels (sixteenths below). */
#define FONT_MARK_COLUMN_MASK 0x3F
#define FONT_MARK_ROW_MASK 0xC0
#define FONT_MARK_HEIGHT 0x80

/* Draws mark `code` (width texels wide, 128 high) at the scratchpad draw cursor, scaled by its
 * scale, and moves the cursor on by the drawn width. */
void x3_xglFontDrawMark(int code, int width) {
    FontDrawCursor *cursor = &fontCursor;
    ZrImage *sheet;
    int sheetWidth;
    int sheetHeight;
    unsigned int left = (((short)cursor->offset_x + (short)cursor->x) * 16) - 8;
    unsigned int top = (((short)cursor->offset_y + (short)cursor->y) * 16) - 9;
    int texture_u = (code & FONT_MARK_COLUMN_MASK) << 7;
    int texture_v = (code & FONT_MARK_ROW_MASK) << 1;
    int draw_width = (width * (short)cursor->scale_x) >> 3;
    int advance = draw_width / 16;
    FontBatchBucket *bucket;

    cursor->x += advance;
    sheet = x3_font_mark_sheet(&sheetWidth, &sheetHeight);
    if (sheet == 0) {
        return;
    }
    bucket = fontBatchAcquire(0, 0, cursor->depth, sheet, sheetWidth, sheetHeight, X3_DRAW_SPRITES, 0, 2);
    fontEmitSprite(bucket, left, top, left + draw_width, top + (short)cursor->scale_y * 16, cursor->depth, texture_u,
                   texture_v, texture_u + width, texture_v + FONT_MARK_HEIGHT,
                   fontPackRgba(cursor->red, cursor->green, cursor->blue, 0x80));
}

/* Draws the mark markIndex as a 128-texel mark. */
void x3_xglFontFlushSubMark(int markIndex) {
    x3_xglFontDrawMark(markIndex, 128);
}

/* Draws the hex value as a 96-texel mark. */
void x3_xglFontFlushSubHex(int hexValue) {
    x3_xglFontDrawMark(hexValue, 96);
}

/* Line break: moves the draw cursor back to its origin and down by the default width. */
void x3_xglFontFlushSubCRLF(void) {
    FontDrawCursor *cursor = &fontCursor;

    cursor->x = cursor->origin_x;
    cursor->y += (signed char)xglFontState.default_width;
}

/* Glyph index of an EUC-JP code. Returns int, unlike XS2's unsigned short: the shared return is not
 * truncated, only the kanji and pair results are (an unsigned short return adds the masks). */
int x3_xglFontGetGlyphIndex(unsigned char eucRow, unsigned char eucColumn) {
    int glyph;

    if (eucRow < EUC_ROW_KANJI_LEVEL1) {
        glyph = FONT_GLYPH_NONE;
        switch (eucRow) {
        case EUC_ROW_SYMBOLS:
            glyph = (unsigned short)(eucColumn - EUC_FIRST);
            if (eucColumn == EUC_SYMBOL_FLAGGED_A || eucColumn == EUC_SYMBOL_FLAGGED_B ||
                eucColumn >= EUC_SYMBOL_FLAGGED_FROM) {
                glyph |= FONT_GLYPH_SYMBOL_FLAG;
            }
            break;
        case EUC_ROW_SYMBOLS_2:
            switch (eucColumn & 0xF0) {
            case 0xA0: glyph = (eucColumn & 0xF) + FONT_GLYPH_SYMBOL_FLAG + 93; break;
            case 0xE0: glyph = (eucColumn & 0xF) + 108; break;
            case 0xF0: glyph = (eucColumn & 0xF) + 117; break;
            }
            break;
        case EUC_ROW_ALNUM:
            switch (eucColumn & 0xE0) {
            case 0xA0: glyph = (eucColumn & 0xF) + 128; break;
            case 0xC0: glyph = (eucColumn & 0x1F) + 137; break;
            case 0xE0: glyph = (eucColumn & 0x1F) + 163; break;
            }
            break;
        case EUC_ROW_HIRAGANA: glyph = eucColumn + 31; break;
        case EUC_ROW_KATAKANA: glyph = eucColumn + 127; break;
        case EUC_ROW_GREEK:
            if (eucColumn < 0xC0) {
                glyph = (eucColumn & 0x1F) + 383;
            } else {
                glyph = (eucColumn & 0x1F) + 407;
            }
            break;
        case EUC_ROW_CYRILLIC: glyph = (unsigned short)(eucColumn < 0xD0 ? eucColumn + 271 : eucColumn + 256); break;
        case EUC_ROW_BOX_DRAWING: glyph = eucColumn + 351; break;
        case EUC_ROW_HALF_WIDTH: glyph = x3_release_is_japanese() ? FONT_GLYPH_NONE : eucColumn + 256; break;
        case EUC_ROW_NEC_SPECIAL: glyph = eucColumn + 383; break;
        }
    } else if (eucRow < EUC_ROW_KANJI_LEVEL2) {
        glyph = (unsigned short)((eucRow - EUC_ROW_KANJI_LEVEL1) * FONT_JIS_ROW_SIZE + (eucColumn - EUC_FIRST) +
                                 FONT_GLYPH_KANJI_BASE);
    } else {
        glyph = (unsigned short)x3_xglFontFindPairGlyph(eucRow, eucColumn);
    }
    return glyph;
}

/* Position commands: the coordinate bias of the compact x/y codes, the add and keep-origin bits of
 * FONT_OP_POSITION and the tab stop width. */
#define FONT_POS_ADD_X 0x08
#define FONT_POS_ADD_Y 0x10
#define FONT_POS_KEEP_ORIGIN 0x80
#define FONT_POS_X_BIAS 0x100
#define FONT_POS_Y_BIAS 0x400
#define FONT_TAB_WIDTH 64
/* The cursor style bits FONT_OP_RESET clears. */
#define FONT_CURSOR_STYLE_BITS (FONT_CURSOR_COMPACT | FONT_CURSOR_PROPORTIONAL | FONT_CURSOR_WIDE_ASCII)
/* An effect mode of FONT_OP_NEWLINE's value starts a new line instead. */
#define FONT_EFFECT_NEWLINE 10
/* Hex glyphs that are not digits. */
#define FONT_HEX_MINUS 0x10
#define FONT_HEX_POINT 0x11
#define FONT_HEX_BLANK 0x20
/* A real number: digits 0..7 of the integer part, then eight fraction digits. */
#define FONT_REAL_INTEGER_DIGITS 8
#define FONT_REAL_PRINTED_DIGITS 9
#define FONT_FLOAT_MANTISSA_MASK 0x7FFFFF
#define FONT_FLOAT_HIDDEN_BIT 0x800000
#define FONT_FLOAT_EXPONENT_SHIFT_BASE 150
/* The mark glyph drawn for the codes 0x80..0x9F. */
#define FONT_MARK_UNKNOWN 0x7F
/* Glyph images: the proportional and compact glyphs from index FONT_GLYPH_SPAN_BASE on, fixed glyphs
 * FONT_GLYPH_FIXED_SPAN texels wide; heights in 12.4 texels. */
#define FONT_GLYPH_SPAN_BASE 0x240
#define FONT_GLYPH_FIXED_SPAN 0x130
#define FONT_GLYPH_HEIGHT 0x180
#define FONT_GLYPH_COMPACT_HEIGHT 0xC0
#define FONT_PROPORTIONAL_GLYPHS 0x180

/* FONT_OP_HEX_DIGITS: digit_index + 1 hex digits of a 32-bit value. */
struct FontLiteralHexCommand {
    unsigned char opcode;
    unsigned char digit_index;
    unsigned char value_high;
    unsigned char value_mid_high;
    unsigned char value_mid_low;
    unsigned char value_low;
};

/* FONT_OP_INCLUDE: the address of a text that is drawn in place. */
struct FontIncludeCommand {
    unsigned char opcode;
    unsigned char text_high;
    unsigned char text_mid_high;
    unsigned char text_mid_low;
    unsigned char text_low;
};

/* FONT_OP_CALLBACK: the number of a callback (three bytes) and its argument. */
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

/* XS2 xglFontFlushCore: draws the queued text at the cursor, running the control codes below 32 and the inline
 * "$" commands; returns the text position it stopped at (the terminator). */
unsigned char *x3_xglFontFlushCore(FontDrawCursor *cursor, unsigned char *text) {
    signed char real_digits[16];
    signed char integer_digits[32];
    /* PORT: the character drawn before the current one, for the symbols that name a button (x3_symbols.h). */
    unsigned char shownBefore = 0;

    while (*text != 0) {
        unsigned char opcode;

        if (*text == '$' && x3_xglFontInlineCommand(cursor, (const char **)&text) != 0) {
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
                if (!(flags & FONT_POS_KEEP_ORIGIN)) {
                    cursor->origin_x = cursor->x;
                }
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
                if (!(flags & FONT_POS_KEEP_ORIGIN)) {
                    cursor->origin_x = cursor->x;
                }
                text += 2;
            }
            if (flags & FONT_POS_ADD_Y) {
                cursor->y += text[1] + (text[0] << 8);
                text += 2;
            }
            break;
        }
        case FONT_OP_TAB:
            text++;
            cursor->x = (cursor->x + FONT_TAB_WIDTH) & ~(FONT_TAB_WIDTH - 1);
            break;
        case FONT_OP_NEWLINE:
            x3_xglFontFlushSubCRLF();
            text++;
            break;
        case FONT_OP_RESET:
            cursor->effect = FONT_EFFECT_PLAIN;
            cursor->red = cursor->green = cursor->blue = FONT_COLOR_NEUTRAL;
            cursor->alpha_abcd = 0;
            cursor->scale_x = FONT_SCALE_ONE;
            cursor->alpha = FONT_ALPHA_NEUTRAL;
            cursor->scale_y = FONT_SCALE_ONE;
            cursor->drawFlags &= ~FONT_CURSOR_STYLE_BITS;
            fontGsReset();
            text++;
            break;
        case FONT_OP_COLOR:
            cursor->red = text[1];
            cursor->green = text[2];
            cursor->blue = text[3];
            text += 4;
            break;
        case FONT_OP_EFFECT_MODE:
            if (text[1] == FONT_EFFECT_NEWLINE) {
                x3_xglFontFlushSubCRLF();
            } else {
                cursor->effect = text[1];
                x3_xglFontQueueEffectTest(cursor);
            }
            text += 2;
            break;
        case FONT_OP_EFFECT_PARAMS:
            cursor->effect_x = text[1];
            cursor->effect_y = text[2];
            cursor->effect_red = text[3];
            cursor->effect_green = text[4];
            cursor->effect_blue = text[5];
            text += 6;
            break;
        case FONT_OP_BLEND:
            cursor->alpha_abcd = text[1];
            cursor->alpha_fix = text[2];
            cursor->alpha = text[3];
            fontGsBlend(cursor->alpha_abcd, cursor->alpha_fix);
            text += 4;
            break;
        case FONT_OP_HEX_DIGITS: {
            const struct FontLiteralHexCommand *command = (const struct FontLiteralHexCommand *)text;
            unsigned int value = ((unsigned int)command->value_high << 24) +
                                 ((unsigned int)command->value_mid_high << 16) +
                                 ((unsigned int)command->value_mid_low << 8) + command->value_low;
            int digit = command->digit_index;

            while (digit >= 0) {
                x3_xglFontFlushSubHex((value >> (digit * 4)) & 15);
                digit--;
            }
            text += sizeof(*command);
            break;
        }
        case FONT_OP_NUMBER: {
            const struct FontNumericCommand *command = (const struct FontNumericCommand *)text;

            if (command->radix == FONT_NUMERIC_FLOAT) {
                unsigned int mid_high = (unsigned int)command->numberSecondByte << 16;
                unsigned int high = (unsigned int)command->numberTopByte << 24;
                unsigned int mid = ((unsigned int)command->numberThirdByte << 8) + mid_high;
                unsigned int bits = high + command->numberLowByte + mid;
                unsigned int mantissa = (bits & FONT_FLOAT_MANTISSA_MASK) + FONT_FLOAT_HIDDEN_BIT;
                unsigned int shift = FONT_FLOAT_EXPONENT_SHIFT_BASE - ((bits >> 23) & 255);
                long long integer;
                unsigned long long mask;
                unsigned long long fraction;
                int digit;
                int printed;
                int remaining;

                if ((int)bits < 0) {
                    x3_xglFontFlushSubHex(FONT_HEX_MINUS);
                } else {
                    x3_xglFontFlushSubHex(FONT_HEX_BLANK);
                }
                if (shift >= 32) {
                    integer = 0;
                    mask = (0x100000000ULL << (shift - 32)) - 1;
                } else {
                    integer = mantissa >> shift;
                    mask = (int)((1U << shift) - 1);
                }
                fraction = mantissa & mask;
                for (digit = FONT_REAL_INTEGER_DIGITS - 1; digit >= 0; digit--) {
                    real_digits[digit] = integer % 10;
                    integer /= 10;
                    fraction *= 10;
                    if (shift >= 32) {
                        real_digits[digit + FONT_REAL_INTEGER_DIGITS] = ((long long)fraction >> 32) >> (shift - 32);
                    } else {
                        real_digits[digit + FONT_REAL_INTEGER_DIGITS] = (long long)fraction >> shift;
                    }
                    fraction &= mask;
                }
                printed = 0;
                for (digit = 0; digit < FONT_REAL_INTEGER_DIGITS - 1; digit++) {
                    if (real_digits[digit] || printed) {
                        printed++;
                        x3_xglFontFlushSubHex(real_digits[digit]);
                    }
                }
                x3_xglFontFlushSubHex(real_digits[FONT_REAL_INTEGER_DIGITS - 1]);
                x3_xglFontFlushSubHex(FONT_HEX_POINT);
                printed += 2;
                remaining = FONT_REAL_INTEGER_DIGITS - 1;
                for (; remaining >= 0 && printed < FONT_REAL_PRINTED_DIGITS; remaining--) {
                    printed++;
                    x3_xglFontFlushSubHex(real_digits[remaining + FONT_REAL_INTEGER_DIGITS]);
                }
            } else {
                int suppress_zero = 0;
                int radix = command->radix;
                int digit = command->digits_minus_one;
                unsigned int value = ((unsigned int)command->numberTopByte << 24) +
                                     ((unsigned int)command->numberSecondByte << 16) +
                                     ((unsigned int)command->numberThirdByte << 8) + command->numberLowByte;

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
                        if (suppress_zero == 2 && integer_digits[digit + 1] > 0) {
                            x3_xglFontFlushSubHex(FONT_HEX_MINUS);
                        } else {
                            x3_xglFontFlushSubHex(FONT_HEX_BLANK);
                        }
                    } else {
                        x3_xglFontFlushSubHex(integer_digits[digit]);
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
            x3_xglFontSetTextureFilter(cursor, 1);
            text += 3;
            break;
        /* Code 19: the region repeat of the texture clamp, horizontal and vertical masks from text[1] and text[2]. As
         * in the original, the random offsets take their numbers (the vertical one is tested on text[2]). */
        case FONT_OP_EFFECT_PACKET:
            if (text[1] & 0x80) {
                x3_xglSRand();
            }
            if (text[2] != 0 && (text[2] & 0x80)) {
                x3_xglSRand();
            }
            fontRegionRepeat(text[1], text[2]);
            text += 3;
            break;
        case FONT_OP_CONFIG: {
            const unsigned char *payload = text + 2;
            int length = text[1];

            text += length + 2;
            switch (payload[0]) {
            case FONT_CONFIG_LINE_HEIGHT:
                if (length == 2) {
                    xglFontState.default_width = payload[1];
                }
                break;
            case FONT_CONFIG_DEFAULT_WIDTH:
                if (length == 2) {
                    xglFontState.glyph_default_width = payload[1];
                }
                break;
            case FONT_CONFIG_WRAP_WIDTH:
                if (length == 3) {
                    xglFontState.wrap_width = (payload[1] << 8) + payload[2];
                }
                break;
            case FONT_CONFIG_PROPORTIONAL_MODE:
                if (length == 2) {
                    xglFontState.proportional_mode = payload[1];
                }
                break;
            case FONT_CONFIG_HORIZONTAL_SHIFT:
                if (length == 2) {
                    xglFontState.horizontal_shift = payload[1];
                }
                break;
            }
            break;
        }
        case FONT_OP_INCLUDE: {
            /* The four bytes are the index of a text the queue named (xglFontDebugPrintf), not its address. */
            const struct FontIncludeCommand *command = (const struct FontIncludeCommand *)text;
            unsigned int include = ((unsigned int)command->text_high << 24) +
                                   ((unsigned int)command->text_mid_high << 16) +
                                   ((unsigned int)command->text_mid_low << 8) + command->text_low;

            text += sizeof(*command);
            if (include < fontIncludeCount) {
                x3_xglFontFlushCore(cursor, (unsigned char *)fontIncludes[include]);
            }
            break;
        }
        case FONT_OP_CALLBACK: {
            /* Three bytes name the callback and four are its argument, high byte first. The original called the
             * address in the three bytes. Here they are the number of a call queued by xglFontPrintExtFunc, or of a
             * function registered with xglFontRegisterExtFunc. A callback may draw with a state of its own, so the
             * font's state is handed over again after it. */
            const struct FontExtCommand *command = (const struct FontExtCommand *)text;
            unsigned int function = ((unsigned int)command->function_high << 16) +
                                    ((unsigned int)command->function_middle << 8) + command->function_low;
            unsigned int argument = ((unsigned int)command->argument_high << 24) +
                                    ((unsigned int)command->argument_mid_high << 16) +
                                    ((unsigned int)command->argument_mid_low << 8) + command->argument_low;

            text += sizeof(*command);
            fontBatchFlush();
            if (function & FONT_EXT_QUEUED_CALL) {
                unsigned int call = function & ~FONT_EXT_QUEUED_CALL;

                if (call < fontQueuedCallCount) {
                    fontQueuedCalls[call].function(cursor, fontQueuedCalls[call].argument);
                }
            } else if (function >= 1 && function <= (unsigned int)fontExtCodeFunctionCount) {
                fontExtCodeFunctions[function - 1](cursor, argument);
            } else {
                zlog_write(fontLog(), ZLOG_ERROR, "a text names callback %u, which nothing registered", function);
            }
            fontGsApply();
            break;
        }
        case FONT_OP_COMPACT:
            if (text[1]) {
                x3_xglFontSetTextureFilter(cursor, 0);
                cursor->drawFlags |= FONT_CURSOR_COMPACT;
            } else {
                x3_xglFontSetTextureFilter(cursor, 1);
                cursor->drawFlags &= ~FONT_CURSOR_COMPACT;
            }
            text += 2;
            break;
        case FONT_OP_STYLE: {
            unsigned char bits = text[1];
            unsigned char flags = cursor->drawFlags & (~(FONT_CURSOR_PROPORTIONAL | FONT_CURSOR_WIDE_ASCII) & 0xFF);

            text += 2;
            if (bits & FONT_STYLE_PROPORTIONAL) {
                flags |= FONT_CURSOR_PROPORTIONAL;
            }
            if (bits & FONT_STYLE_WIDE_ASCII) {
                flags |= FONT_CURSOR_WIDE_ASCII;
            }
            cursor->drawFlags = flags;
            break;
        }
        case FONT_OP_GLYPH:
            x3_xglFontFlushSubMark(text[1]);
            text += 2;
            break;
        case 20:
        case 26:
        case 28:
        case 29:
        case 30:
        case 31: break;
        default: {
            struct FontStateQueue *state;
            unsigned char high = opcode;
            unsigned char low;
            unsigned int code;
            int symbolButton = -1;

            if (x3_release_is_japanese() ? (high < 0xA0) : ((signed char)high >= 0)) {
                if (cursor->drawFlags & FONT_CURSOR_WIDE_ASCII) {
                    code = x3_xglFontCharToEuc(high);
                    high = code >> 8;
                    low = code;
                } else {
                    code = high;
                    low = 0;
                }
                text++;
            } else {
                /* kept: the original reads the two-byte code through this copy and does not load text again after
                 * the call below; written with text itself it does. */
                unsigned char *glyph = text;

                low = glyph[1];
                if (x3_xglFontIsTextureGlyphCode(high, low)) {
                    if (x3_symbols_xbox()) {
                        symbolButton = x3_symbols_font_button(glyph, shownBefore);
                    }
                    text = glyph + 2;
                    code = ((high << 8) + low) & 0xFFFF;
                } else {
                    low = high + 0x80;
                    high = 0xA9;
                    text = glyph + 1;
                    code = ((high << 8) + low) & 0xFFFF;
                }
            }
            state = &xglFontState;
            if ((short)state->wrap_width > 0 && opcode == ' ' &&
                (short)cursor->x - cursor->origin_x + x3_xglFontGetStringWidth2((const char *)text, 1) >
                    (short)state->wrap_width) {
                x3_xglFontFlushSubCRLF();
            } else if (code < 0x80) {
                x3_xglFontFlushSubMark(opcode);
            } else if (code < 0xA0) {
                x3_xglFontFlushSubMark(FONT_MARK_UNKNOWN);
            } else {
                code = x3_xglFontGetGlyphIndex(high, low);
                if (cursor->drawFlags & FONT_CURSOR_COMPACT) {
                    int left;
                    int width;

                    code = (unsigned short)x3_xglFontGetProportionalSize(code);
                    width = x3_xglFontGetGlyphWidth(code, &left);
                    fontGlyphProportional = 1;
                    x3_xglFontFlushSub(code + FONT_GLYPH_SPAN_BASE, left, width << 4, FONT_GLYPH_COMPACT_HEIGHT);
                    fontGlyphProportional = 0;
                } else if ((cursor->drawFlags & FONT_CURSOR_PROPORTIONAL) &&
                           code < (unsigned int)(x3_release_is_japanese() ? FONT_PROPORTIONAL_GLYPHS_JP
                                                                          : FONT_PROPORTIONAL_GLYPHS)) {
                    int left;
                    int width = x3_xglFontGetGlyphWidth(code, &left);

                    fontSymbolButton = symbolButton;
                    fontGlyphProportional = 1;
                    x3_xglFontFlushSub(code + FONT_GLYPH_SPAN_BASE, left, width << 4, FONT_GLYPH_HEIGHT);
                    fontGlyphProportional = 0;
                    fontSymbolButton = -1;
                } else {
                    fontSymbolButton = symbolButton;
                    x3_xglFontFlushSub(code, 0, FONT_GLYPH_FIXED_SPAN, FONT_GLYPH_HEIGHT);
                    fontSymbolButton = -1;
                }
            }
            shownBefore = (signed char)opcode >= 0 ? opcode : 0;
            break;
        }
        }
    }
    return text;
}

/* The glyph span table behind the glyph pixels of the font texture: per glyph a halfword with the
 * first column in the low byte and the column after the last in the high byte, both stored minus one
 * (the read adds 0x100). */
#define FONT_GLYPH_SPAN_OFFSET 0x78000
#define FONT_GLYPH_SPAN_BIAS 0x100
/* The fixed cell (proportional_mode set): half = mode / 2, FONT_FIXED_DEFAULT_HALF when that is 0;
 * the glyph spans columns FONT_FIXED_CENTER + 1 - half up to FONT_FIXED_CENTER + half. */
#define FONT_FIXED_CENTER 10
#define FONT_FIXED_DEFAULT_HALF 5

/* The drawn width of a glyph: the fixed cell when proportional_mode is set, the default width for
 * glyph 0, else the glyph's span from the table. A non-null leftBound receives the first column in
 * 1/16 pixel units. */
int x3_xglFontGetGlyphWidth(int glyph, int *leftBound) {
    unsigned char left;
    int right;
    unsigned char mode;

    if (xglFontState.proportional_mode != 0) {
        mode = xglFontState.proportional_mode;
        left = mode >> 1;
        if (left == 0) {
            left = FONT_FIXED_DEFAULT_HALF;
        }
        right = left + FONT_FIXED_CENTER;
        left = FONT_FIXED_CENTER + 1 - left;
    } else if (glyph == 0) {
        right = xglFontState.glyph_default_width;
        left = 0;
    } else {
        unsigned short span;

        span = ((unsigned short *)(xglFontState.texture_buffer + FONT_GLYPH_SPAN_OFFSET))[glyph] + FONT_GLYPH_SPAN_BIAS;
        left = span;
        right = span >> 8;
        if (left != 0) {
            left = left - 1;
        }
    }
    if (leftBound != 0) {
        *leftBound = left << 4;
    }
    return right - left + 1;
}

void x3_xglFontSetColorPatterns(const unsigned int *colors);

/* Starts the font's drawing: the four palettes (the colour patterns sent before every flush), the cursor's blend
 * (FONT_ALPHA_SOURCE_BLEND by default), nearest sampling, both texture axes clamped, then the depth state. The original
 * also sent the glyph span table and, with the debug print on, the mark plane again: the port reads both from the font's
 * bytes. reloadMode: the flush passes 0; this build does not read it. */
void x3_xglFontBuildPacket(FontDrawCursor *cursor, int reloadMode) {
    (void)reloadMode;
    if ((xglFontState.fontFlags & 0x80) && x3_font_bytes() != xglFontState.texture_buffer) {
        x3_xglFontUploadPlane();
    }
    fontGsBlend(cursor->alpha_abcd, cursor->alpha_fix);
    fontGsFilter(0);
    x3_ui2d_clamp(1, 1, 0, 0, 0, 0);
    x3_xglFontQueueEffectTest(cursor);
}

#define FONT_SCREEN_ORIGIN_X 0x700
#define FONT_SCREEN_ORIGIN_Y 0x720
#define FONT_COLOR_INITIAL 127
#define FONT_ALPHA_SOURCE_BLEND 0x44
#define GS_ALPHA_OPAQUE 0x80

/* Sets up the drawing cursor, starts the font's drawing, draws every text queued behind xglFontState (zero-separated,
 * ended by an empty one) and empties the queue. */
void x3_xglFontFlush(void) {
    FontDrawCursor *cursor = &fontCursor;
    unsigned char *text;

    *xglFontState.queue_cursor = 0;
    /* Everything the font queue draws is interface: text, windows and menus. */
    x3_frame_layer_begin(ZR_LAYER_INTERFACE);
    memset(cursor, 0, sizeof(*cursor));
    cursor->depth = -1;
    cursor->blue = FONT_COLOR_INITIAL;
    cursor->green = FONT_COLOR_INITIAL;
    cursor->red = FONT_COLOR_INITIAL;
    cursor->offset_x = FONT_SCREEN_ORIGIN_X;
    cursor->offset_y = FONT_SCREEN_ORIGIN_Y;
    cursor->drawFlags = 0;
    cursor->effect_y = cursor->effect_x = cursor->effect = 1;
    cursor->effect_red = 0;
    cursor->scale_x = FONT_SCALE_ONE;
    cursor->effect_green = 0;
    cursor->alpha_abcd = FONT_ALPHA_SOURCE_BLEND;
    cursor->alpha = GS_ALPHA_OPAQUE;
    cursor->effect_blue = 0;
    cursor->effect_alpha = 0;
    cursor->alpha_fix = 0;
    cursor->scale_y = FONT_SCALE_ONE;
    cursor->packet = 0;
    x3_xglFontBuildPacket(cursor, 0);
    xglFontState.glyph_upload_count = 0;
    text = xglFontState.queue;
    {
        int prevAnchor = -1;

        while (*text != 0) {
            int anchor = fontQueueAnchor[text - xglFontState.queue];

            if (anchor != prevAnchor) {
                fontBatchFlush();
                x3_frame_anchor_apply(anchor);
                prevAnchor = anchor;
            }
            text = x3_xglFontFlushCore(cursor, text) + 1;
        }
    }
    fontBatchFlush();
    x3_frame_anchor_apply(x3_frame_anchor());
    x3_ui2d_blend(0, 1, 0, 1, 0);
    x3_frame_layer_end();
    x3_xglFontBufferReset();
}

/* Flushes the queued font text (same as xglFontFlush). */
void x3_xglFontUpdateState(void) {
    x3_xglFontFlush();
}

/* Returns the FontState flags halfword. */
unsigned short x3_xglFontGetFlags(void) {
    return xglFontState.fontFlags;
}

/* PORT: true while the program's debug option asks for the game's debug text (x3_xglFontDebugPrintEnable). */
static int debugPrintAllowed;

/* Stores the FontState flags halfword. The retail build masks the debug-print bit (FONT_STATE_DEBUG_PRINT) here, which
 * silences the game's debug print. PORT: while the debug option allows the debug text, the bit is kept set, as in the
 * developers' builds. */
void x3_xglFontSetFlags(int fontFlags) {
    if (debugPrintAllowed)
        xglFontState.fontFlags = (fontFlags & 0xFFFF) | FONT_STATE_DEBUG_PRINT;
    else
        xglFontState.fontFlags = fontFlags & (0xFFFF & ~FONT_STATE_DEBUG_PRINT);
}

/* PORT: the switch of the debug option (x3_debug_tools.h): sets or clears the debug-print bit now and in every later
 * xglFontSetFlags and xglFontInitial. */
void x3_xglFontDebugPrintEnable(int enable) {
    debugPrintAllowed = enable != 0;
    if (debugPrintAllowed)
        xglFontState.fontFlags |= FONT_STATE_DEBUG_PRINT;
    else
        xglFontState.fontFlags &= ~FONT_STATE_DEBUG_PRINT;
}

/* Sets the four colours of the glyph levels. The original filled four 16 x 16 colour patterns from them (the palettes
 * of the glyphs, sent before every flush: palette 0 by x & 3, palette 1 in 4 x 2 cells, palette 2 in 8 x 2-row cells,
 * palette 3 down the rows, which make palette p give texel t the colour colors[(t >> 2p) & 3]). The port builds the
 * glyph sheets from the colours themselves (x3_font.h). */
void x3_xglFontSetColorPatterns(const unsigned int *colors) {
    x3_font_colors_set(colors);
}

/* The font texture file name; the language code goes in at +4 and the font digit at +0xB. */
char x3_xglFontTexturePath[] = "mnu\\xx\\font0.bin";
static char fontLoadedPath[sizeof(x3_xglFontTexturePath)];
#define FONT_PATH_LANGUAGE_OFFSET 4
#define FONT_PATH_DIGIT_OFFSET 0xB

/* XS2 xglFontLoad: selects font fontIndex and reads its texture (waiting for the read when notify is
 * CD_NOTIFY_CURRENT, with the dummy callback); a negative index only reports the current font. Returns
 * the previous selection. */
unsigned char x3_xglFontLoad(int fontIndex, CdCompletionCallback *notify) {
    unsigned char previousFont;
    int readMode;

    previousFont = xglFontState.font_selection;
    if (fontIndex < 0) {
        return previousFont;
    }
    x3_xglGetLanguageCode(x3_xglFontTexturePath + FONT_PATH_LANGUAGE_OFFSET);
    x3_xglFontTexturePath[FONT_PATH_DIGIT_OFFSET] = fontIndex + '0';
    if (notify == CD_NOTIFY_CURRENT && fontIndex == (int)previousFont && xglFontState.texture_buffer != 0 &&
        x3_font_bytes() == xglFontState.texture_buffer && strcmp(fontLoadedPath, x3_xglFontTexturePath) == 0) {
        return previousFont;
    }
    xglFontState.font_selection = fontIndex;
    if (notify != CD_NOTIFY_CURRENT) {
        readMode = CD_READ_ASYNC;
    } else {
        readMode = 0;
        notify = CD_NOTIFY_DUMMY;
    }
    x3_xglCdReadFile(x3_xglFontTexturePath, xglFontState.texture_buffer, readMode, notify);
    strcpy(fontLoadedPath, x3_xglFontTexturePath);
    /* Every caller waits for the read (CD_NOTIFY_CURRENT): the bytes are there now. */
    x3_xglFontUploadPlane();
    return previousFont;
}

/* The font texture the loader reads into (X2 fontTextureBuffer): 1024 glyph images, the glyph span table at +0x78000
 * and the mark plane at +0x78400. The original declared 25728 bytes at the head of a larger area of its data; the port
 * gives it the whole size the code reaches. */
#define FONT_TEXTURE_BYTES 0x78C00
/* The read of the file clears up to the end of its last sector of 2048 bytes, as the original's read of whole sectors
 * wrote it, so the buffer ends at a sector boundary. */
#define FONT_TEXTURE_SECTOR 0x800
static unsigned char fontTextureBuffer[(FONT_TEXTURE_BYTES + FONT_TEXTURE_SECTOR - 1) & ~(FONT_TEXTURE_SECTOR - 1)];

/* fontFlags bit: scaled glyphs are allowed (the glyph draw checks it). */
#define FONT_STATE_SCALE 0x10
#define FONT_SELECTION_NONE 0xFF
#define FONT_DEFAULT_FONT 1

/* Resets the font state, loads the default font and sets the default layout (X2 xglFontInitial). */
void x3_xglFontInitial(void) {
    xglFontState.font_selection = FONT_SELECTION_NONE;
    fontLoadedPath[0] = '\0';
    xglFontState.texture_buffer = fontTextureBuffer;
    x3_xglFontLoad(FONT_DEFAULT_FONT, CD_NOTIFY_CURRENT);
    x3_xglFontBufferReset();
    /* PORT: the debug-print bit of the debug option survives the reset. */
    xglFontState.fontFlags = FONT_STATE_SCALE | (debugPrintAllowed ? FONT_STATE_DEBUG_PRINT : 0);
    xglFontState.default_width = 24;
    xglFontState.glyph_default_width = 4;
    xglFontState.depth_test = 1;
    xglFontState.character_spacing = 0;
    xglFontState.proportional_mode = 0;
    xglFontState.horizontal_shift = 0;
    xglFontState.wrap_width = 0;
    xglFontState.compact_width = FONT_SCALE_ONE;
    xglFontState.compact_height = FONT_SCALE_ONE;
    xglFontState.ruby_offset_y = 2;
}

/* .data, autolit and the inline table: the tables of the font, in address order. */
unsigned short x3_asciiEucTable[128] = {
    0xffff, 0x80ff, 0xffff, 0x80ff, 0xffff, 0x80ff, 0xffff, 0x80ff, 0xffff, 0x80ff, 0xffff, 0x80ff, 0xffff,
    0x80ff, 0xffff, 0x80ff, 0xffff, 0x80ff, 0xffff, 0x80ff, 0xffff, 0x80ff, 0xffff, 0x80ff, 0xffff, 0x80ff,
    0xffff, 0x80ff, 0xffff, 0x80ff, 0xffff, 0x80ff, 0xa1a1, 0xa1aa, 0xa1c9, 0xa1f4, 0xa1f0, 0xa1f3, 0xa1f5,
    0xa1c7, 0xa1ca, 0xa1cb, 0xa1f6, 0xa1dc, 0xa1a4, 0xa1dd, 0xa1a5, 0xa1bf, 0xa3b0, 0xa3b1, 0xa3b2, 0xa3b3,
    0xa3b4, 0xa3b5, 0xa3b6, 0xa3b7, 0xa3b8, 0xa3b9, 0xa1a7, 0xa1a8, 0xa1e3, 0xa1e1, 0xa1e4, 0xa1a9, 0xa1f7,
    0xa3c1, 0xa3c2, 0xa3c3, 0xa3c4, 0xa3c5, 0xa3c6, 0xa3c7, 0xa3c8, 0xa3c9, 0xa3ca, 0xa3cb, 0xa3cc, 0xa3cd,
    0xa3ce, 0xa3cf, 0xa3d0, 0xa3d1, 0xa3d2, 0xa3d3, 0xa3d4, 0xa3d5, 0xa3d6, 0xa3d7, 0xa3d8, 0xa3d9, 0xa3da,
    0xa1ce, 0xa1ef, 0xa1cf, 0xa1b0, 0xa1b2, 0xa1c6, 0xa3e1, 0xa3e2, 0xa3e3, 0xa3e4, 0xa3e5, 0xa3e6, 0xa3e7,
    0xa3e8, 0xa3e9, 0xa3ea, 0xa3eb, 0xa3ec, 0xa3ed, 0xa3ee, 0xa3ef, 0xa3f0, 0xa3f1, 0xa3f2, 0xa3f3, 0xa3f4,
    0xa3f5, 0xa3f6, 0xa3f7, 0xa3f8, 0xa3f9, 0xa3fa, 0xa1d0, 0xa1c3, 0xa1d1, 0xa1c1, 0xa1a1,
};
unsigned char x3_xglFontPairTableFlagged[208] = {
    0xe6, 0xab, 0xf3, 0xd3, 0xe3, 0xfe, 0xe0, 0xfa, 0xec, 0xde, 0xe0, 0xc9, 0xf4, 0xa3, 0xe5, 0xba, 0xd2, 0xeb, 0xf1,
    0xd9, 0xdd, 0xa3, 0xed, 0xb4, 0xed, 0xb0, 0xe2, 0xf9, 0xe1, 0xd6, 0xd2, 0xd5, 0xe2, 0xd6, 0xe1, 0xb4, 0xe1, 0xc6,
    0xd9, 0xd4, 0xd4, 0xbf, 0xd3, 0xc8, 0xd6, 0xe0, 0xd8, 0xe1, 0xe9, 0xe1, 0xd1, 0xb3, 0xd1, 0xaf, 0xdb, 0xc8, 0xe9,
    0xae, 0xdd, 0xd3, 0xe1, 0xef, 0xe6, 0xc7, 0xe0, 0xfb, 0xd9, 0xa3, 0xe6, 0xc6, 0xe3, 0xe2, 0xd8, 0xeb, 0xe2, 0xc7,
    0xdb, 0xb0, 0xd6, 0xd6, 0xd2, 0xf0, 0xef, 0xe5, 0xd9, 0xcf, 0xe3, 0xd2, 0xf1, 0xa4, 0xe4, 0xb5, 0xd3, 0xde, 0xd9,
    0xb9, 0xd0, 0xca, 0xdb, 0xa9, 0xdf, 0xd6, 0xde, 0xe8, 0xed, 0xf7, 0xdd, 0xa5, 0xe5, 0xab, 0xda, 0xf8, 0xe2, 0xf9,
    0xf3, 0xd5, 0xd3, 0xf9, 0xdf, 0xf5, 0xe2, 0xc1, 0xda, 0xf4, 0xd6, 0xb5, 0xe3, 0xaa, 0xee, 0xb0, 0xed, 0xf0, 0xd4,
    0xfa, 0xd9, 0xc7, 0xd8, 0xb3, 0xd9, 0xe6, 0xee, 0xb1, 0xea, 0xe3, 0xd9, 0xc9, 0xda, 0xf2, 0xdb, 0xe6, 0xdd, 0xe0,
    0xe7, 0xdf, 0xd7, 0xc7, 0xd7, 0xca, 0xd8, 0xde, 0xd8, 0xac, 0xd3, 0xcf, 0xd3, 0xb7, 0xd2, 0xea, 0xdb, 0xfe, 0xdb,
    0xe5, 0xd1, 0xf7, 0xdb, 0xa3, 0xd7, 0xfc, 0xda, 0xb3, 0xdc, 0xd8, 0xe9, 0xca, 0xd9, 0xb1, 0xd1, 0xeb, 0xd0, 0xfa,
    0xd1, 0xb4, 0xdd, 0xb5, 0xe6, 0xf5, 0xd3, 0xa3, 0xdd, 0xea, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
unsigned char x3_xglFontPairTablePlain[56] = {
    0xe2, 0xc1, 0xe3, 0xfe, 0xed, 0xbf, 0xd7, 0xc7, 0xd7, 0xd3, 0xd1, 0xb3, 0xe0, 0xc9, 0xdf, 0xea, 0xe5, 0xba, 0xdf,
    0xe1, 0xed, 0xb4, 0xed, 0xb0, 0xe2, 0xc7, 0xd6, 0xe0, 0xf1, 0xd9, 0xdb, 0xa3, 0xd3, 0xe4, 0xde, 0xe8, 0xd6, 0xb5,
    0xd8, 0xb3, 0xd9, 0xb9, 0xe6, 0xab, 0xd9, 0xc7, 0xd0, 0xca, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
unsigned char x3_spcode_0[32] = {
    0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x03, 0x00, 0xff, 0x00, 0x00, 0x00, 0x03, 0x01, 0x05, 0x03,
    0x05, 0x06, 0x02, 0x02, 0x00, 0xff, 0x04, 0x07, 0x01, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
};
signed char x3_fontEffectShadowOffsets[8] = {
    1, 1, 0, 0, 0, 0, 0, 0,
};
signed char x3_fontEffectOutlineOffsets[16] = {
    0, -1, -1, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,
};
signed char x3_fontEffectBoldOffsets[8] = {
    1, 0, 1, 0, 0, 0, 0, 0,
};

/* Inline "$name;" command table: name, then the parser; the last two entries are the terminator. */
struct FontInlineCommand x3_fontInlineCommands[20] = {
    {"ax", x3_xglFontCmdAx},
    {"ay", x3_xglFontCmdAx},
    {"az", x3_xglFontCmdAx},
    {"rx", x3_xglFontCmdRx},
    {"ry", x3_xglFontCmdRx},
    {"init", x3_xglFontCmdInit},
    {"save", x3_xglFontCmdInit},
    {"load", x3_xglFontCmdInit},
    {"col", x3_xglFontCmdCol},
    {"bg", x3_xglFontCmdBg},
    {"shadow", x3_xglFontCmdShadow},
    {"alpha", x3_xglFontCmdAlpha},
    {"zoom", x3_xglFontCmdZoom},
    {"xx", x3_xglFontCmdXx},
    {"ruby", x3_xglFontCmdRuby},
    {"prop", x3_xglFontCmdHan},
    {"han", x3_xglFontCmdHan},
    {"mark", x3_xglFontCmdMark},
    {0, 0},
    {0, 0},
};
