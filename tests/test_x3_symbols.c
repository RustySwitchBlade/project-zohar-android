/* The Xbox button symbols of Episode III (x3_symbols.h): the Xbox names of the buttons in the texts, the symbols of
 * the font that name a button and their glyphs, and the painted copy of the menu atlas. The names come from the text
 * table of the project pack, the font and the picture are synthetic. With a font file of the game as the second
 * argument it also prints the four glyphs made from it. */
#include "x3_font.h"
#include "x3_symbols.h"
#include "x3_text.h"
#include "zohar/zfs.h"
#include "zohar/zi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef printf

extern int x3_xglFontGetGlyphIndex(unsigned char eucRow, unsigned char eucColumn);

static int failures;

static void check(int condition, const char *what) {
    if (!condition) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static void check_words(const char *text, const char *expected) {
    char out[256];
    size_t length = x3_symbols_words(text, strlen(text), out, sizeof(out));

    if (length != strlen(expected) || strcmp(out, expected) != 0) {
        printf("FAIL: \"%s\" gave \"%s\", expected \"%s\"\n", text, out, expected);
        failures++;
    }
}

/* The part of the rewritten text that shows when shown bytes of the original show. */
static void check_shown(const char *text, size_t shown, const char *expected) {
    char out[256];
    size_t out_shown = 0;

    x3_symbols_words_shown(text, strlen(text), shown, out, sizeof(out), &out_shown);
    out[out_shown] = 0;
    if (strcmp(out, expected) != 0) {
        printf("FAIL: \"%s\" shown %zu gave \"%s\", expected \"%s\"\n", text, shown, out, expected);
        failures++;
    }
}

static void test_words(void) {
    /* Lines of the game's own texts. */
    check_words("Left analog stick: adjusts direction\\nRight analog stick: adjusts zoom",
                "Left stick: adjusts direction\\nRight stick: adjusts zoom");
    check_words("Pressing the L3 button will\\nreturn it to", "Pressing the LS button will\\nreturn it to");
    check_words("Hold R3 and use the right analog stick to zoom.", "Hold RS and use the right stick to zoom.");
    check_words("Press the SELECT button to show hints.", "Press the BACK button to show hints.");
    check_words("SELECT menu", "BACK menu");
    check_words("L1 button", "LB button");
    check_words("R2 button", "RT button");
    check_words("Set analog controller (DUALSHOCK\xa2\xe7"
                "2) vibration.",
                "Set controller vibration.");
    /* The tags of the talk windows are pictures and keep their names for the code that reads them. */
    check_words("R3 button + <L1><L2> -- Increase", "RS button + <L1><L2> -- Increase");
    check_words("L1 < L2 and R1 > R2", "LB < LT and RB > RT");
    check_words("by pressing <L1> or <R1>.", "by pressing <L1> or <R1>.");
    /* Only whole words change, and the symbols of the font are characters of two bytes that stay. */
    check_words("XL1 L10 sL1", "XL1 L10 sL1");
    check_words("<\xa1\xfb> -- Place chip  L1", "<\xa1\xfb> -- Place chip  LB");
    check_words("START button: cancel pause", "START button: cancel pause");
    check_words("", "");

    /* A name that a wrapped text split over two lines keeps a line break in its place, as the character and as the
     * escape of two characters of the talk texts. */
    check_words("Use the left analog\nstick to move.", "Use the left\nstick to move.");
    check_words("Use the left analog\\nstick to move.", "Use the left\\nstick to move.");
    check_words("Use the left\\nanalog stick, then", "Use the\\nleft stick, then");
    check_words("press the L1\\nbutton", "press the LB\\nbutton");
    check_words("turn\\nL1 on", "turn\\nLB on");

    /* A reveal: what shows of a word that shows in part. */
    check_shown("Press L1 now", 0, "");
    check_shown("Press L1 now", 7, "Press L");
    check_shown("Press L1 now", 8, "Press LB");
    check_shown("the left analog stick.", 9, "the left ");
    check_shown("the left analog stick.", 18, "the left st");
    check_shown("the left analog stick.", 22, "the left stick.");
    check_shown("SELECT button", 6, "BACK");
}

/* A symbol names a button between angle brackets, between parentheses or before the word "button". Alone it is a mark. */
static void test_font_buttons(void) {
    static const unsigned char tag[] = "<\xa1\xfb> button: cancel";
    static const unsigned char paren[] = "Gimmick (\xa1\xfb)";
    static const unsigned char paren_cross[] = "Gimmick (\xa1\xdf)";
    static const unsigned char paren_square[] = "Gimmick (\xa2\xa2)";
    static const unsigned char paren_tri[] = "Gimmick (\xa2\xa4)";
    static const unsigned char paren_open[] = "Gimmick (\xa1\xfb ";
    static const unsigned char word[] = "Press the \xa2\xa2 button when selecting";
    static const unsigned char mark[] = "\xa1\xfb Weak  \xa2\xa4 Strong  \xa1\xdf Nullify";
    static const unsigned char open[] = "<\xa2\xa4 and more";
    static const unsigned char other[] = "<\xa1\xa1>";

    check(x3_symbols_font_button(tag + 1, '<') == X3_SYMBOL_CIRCLE, "a circle between angle brackets is the B button");
    check(x3_symbols_font_button(paren + 9, '(') == X3_SYMBOL_CIRCLE, "a circle between parentheses is the B button");
    check(x3_symbols_font_button(paren_cross + 9, '(') == X3_SYMBOL_CROSS,
          "a cross between parentheses is the A button");
    check(x3_symbols_font_button(paren_square + 9, '(') == X3_SYMBOL_SQUARE,
          "a square between parentheses is the X button");
    check(x3_symbols_font_button(paren_tri + 9, '(') == X3_SYMBOL_TRIANGLE,
          "a triangle between parentheses is the Y button");
    check(x3_symbols_font_button(paren_open + 9, '(') < 0,
          "a parenthesized symbol without a closing parenthesis is no button");
    check(x3_symbols_font_button(paren + 9, '<') < 0, "mismatched brackets around a symbol are no button");
    check(x3_symbols_font_button(word + 10, ' ') == X3_SYMBOL_SQUARE,
          "a square before the word button is the X button");
    check(x3_symbols_font_button(mark, 0) < 0, "a circle that stands alone is a mark");
    check(x3_symbols_font_button(mark + 8, ' ') < 0, "a triangle that stands alone is a mark");
    check(x3_symbols_font_button(mark + 19, ' ') < 0, "a cross that stands alone is a mark");
    check(x3_symbols_font_button(open + 1, '<') < 0, "a tag that does not close after the symbol is no button");
    check(x3_symbols_font_button(open + 1, ' ') < 0, "a symbol with no bracket before it is no tag");
    check(x3_symbols_font_button(other + 1, '<') < 0, "another character between brackets is no button");
}

#define GLYPH_W X3_FONT_GLYPH_WIDTH
#define GLYPH_H X3_FONT_GLYPH_HEIGHT
#define GLYPH_BYTES (GLYPH_W * GLYPH_H)
#define FONT_GLYPHS 128

static int ring_at(int x, int y) {
    const int dx = 2 * x - 19, dy = 2 * y - 26, d = dx * dx + dy * dy;
    return d >= 11 * 11 && d <= 15 * 15;
}

/* A font whose circle is a ring and whose other three symbols are other shapes, the triangle one texel to the right.
 * Each of the four glyphs becomes the ring with a letter in it, under the middle of the symbol it replaces. The other
 * three planes of the font's texels do not reach the glyphs. */
static void test_font_plane(void) {
    static const unsigned char codes[4][2] = {{0xA1, 0xFB}, {0xA1, 0xDF}, {0xA2, 0xA2}, {0xA2, 0xA4}};
    static unsigned char font[FONT_GLYPHS * GLYPH_BYTES];
    unsigned char plane[4 * GLYPH_BYTES];
    int button, x, y, differ = 0;

    memset(font, 0xFC, sizeof(font));
    for (button = 0; button < 4; button++) {
        const int glyph = x3_xglFontGetGlyphIndex(codes[button][0], codes[button][1]) & (X3_FONT_GLYPH_COUNT - 1);
        unsigned char *texels = font + (size_t)glyph * GLYPH_BYTES;

        check(glyph < FONT_GLYPHS, "the symbol glyphs lie at the start of the font");
        if (glyph >= FONT_GLYPHS)
            return;
        for (y = 0; y < GLYPH_H; y++)
            for (x = 0; x < GLYPH_W; x++) {
                int level = 0;
                if (button == X3_SYMBOL_CIRCLE)
                    level = ring_at(x, y) ? 2 : 0;
                else if (button == X3_SYMBOL_TRIANGLE)
                    level = y == 18 && x >= 4 && x <= 17 ? 3 : 0;
                else
                    level = y >= 7 && y <= 18 && (x == 3 || x == 16) ? 3 : 0;
                texels[y * GLYPH_W + x] = (unsigned char)(0xFC | level);
            }
    }
    x3_symbols_font_plane(font, plane);
    for (button = 0; button < 4; button++) {
        const int shift = button == X3_SYMBOL_TRIANGLE ? 1 : 0;
        int ring = 1, letter = 0, high = 0;

        for (y = 0; y < GLYPH_H; y++)
            for (x = 0; x < GLYPH_W; x++) {
                const unsigned char level = plane[y * 4 * GLYPH_W + button * GLYPH_W + x];
                const int dx = 2 * (x - shift) - 19, dy = 2 * y - 26;

                if (x - shift >= 0 && ring_at(x - shift, y) && level != 2)
                    ring = 0;
                if (dx * dx + dy * dy < 10 * 10 && level == 3)
                    letter++;
                if (level > 3)
                    high = 1;
            }
        check(ring, "every glyph has the ring of the circle, under the middle of its symbol");
        check(letter >= 8, "every glyph has a letter inside the ring");
        check(!high, "the levels of the glyphs are those of the font");
    }
    for (y = 0; y < GLYPH_H; y++)
        for (x = 0; x < GLYPH_W; x++)
            differ += plane[y * 4 * GLYPH_W + X3_SYMBOL_CROSS * GLYPH_W + x] !=
                      plane[y * 4 * GLYPH_W + X3_SYMBOL_SQUARE * GLYPH_W + x];
    check(differ > 0, "the letters of the cross and the square differ");
}

#define ATLAS_W 200
#define ATLAS_H 180

static void put_rgba(unsigned char *rgba, int x, int y, int r, int g, int b) {
    unsigned char *p = rgba + ((size_t)y * ATLAS_W + x) * 4;
    p[0] = (unsigned char)r;
    p[1] = (unsigned char)g;
    p[2] = (unsigned char)b;
    p[3] = 0x80;
}

/* The button row of the menu atlas: four grey round buttons with a colored symbol each and four plates with engraved
 * letters. The painting changes the four buttons and the digits of the plates, and nothing else. */
static void test_atlas_paint(void) {
    static const int marks[4][3] = {{0xDE, 0x5E, 0x69}, {0x5E, 0x8E, 0xDE}, {0x4E, 0xD0, 0xA0}, {0xD8, 0x80, 0xA8}};
    static const int digits[4] = {84, 108, 130, 153};
    unsigned char *rgba = calloc(ATLAS_W * ATLAS_H, 4), *before = malloc(ATLAS_W * ATLAS_H * 4);
    int i, x, y, painted;

    if (!rgba || !before) {
        check(0, "memory for the picture");
        return;
    }
    for (i = 0; i < 4; i++)
        for (y = 0; y < 17; y++)
            for (x = 0; x < 17; x++) {
                const int dx = x - 8, dy = y - 8, d = dx * dx + dy * dy;
                /* Shift the Cross symbol right by 1 texel (as in window0.xtx) to verify disc centering. */
                const int sx = dx - (i == 1 ? 1 : 0);
                if (d > 8 * 8 + 4)
                    continue;
                if (abs(sx) <= 4 && abs(dy) <= 4 && (abs(sx) <= 1 || abs(dy) <= 1))
                    put_rgba(rgba, 1 + 18 * i + x, 151 + y, marks[i][0], marks[i][1], marks[i][2]);
                else
                    put_rgba(rgba, 1 + 18 * i + x, 151 + y, 0x44, 0x45, 0x45);
            }
    for (i = 0; i < 4; i++) {
        const int left = 73 + 23 * i;
        for (y = 152; y < 167; y++)
            for (x = left; x < left + 22; x++)
                put_rgba(rgba, x, y, 0x70 - (x - left) * 2, 0x70 - (x - left) * 2, 0x70 - (x - left) * 2);
        /* The first letter's stem with its light, and the digit. */
        for (y = 156; y < 164; y++) {
            put_rgba(rgba, left + 4, y, 0x14, 0x14, 0x14);
            put_rgba(rgba, left + 5, y, 0x66, 0x66, 0x66);
            put_rgba(rgba, digits[i] + 3, y, 0x14, 0x14, 0x14);
            put_rgba(rgba, digits[i] + 4, y, 0x14, 0x14, 0x14);
            put_rgba(rgba, digits[i] + 5, y, 0x6F, 0x6F, 0x6F);
        }
        for (x = digits[i] + 3; x < digits[i] + 6; x++)
            put_rgba(rgba, x, 164, 0x84, 0x84, 0x84);
    }
    for (x = 0; x < 160; x++)
        put_rgba(rgba, x, 175, 0x11, 0x22, 0x33);
    memcpy(before, rgba, ATLAS_W * ATLAS_H * 4);

    painted = x3_symbols_paint("mnu\\us\\window1.xtx", 0, 16, 0x13, 0xFFFFFFFFu, rgba, ATLAS_W, ATLAS_H, 0, 0);
    check(painted == 8, "the four buttons and the four plates of the atlas are painted");
    for (y = 0; y < ATLAS_H; y++)
        for (x = 0; x < ATLAS_W; x++) {
            int in_cell = y >= 151 && y < 168 && x >= 1 && x < 72 && (x - 1) % 18 < 17;
            for (i = 0; i < 4; i++)
                if (x >= digits[i] && x < digits[i] + 8 && y >= 155 && y < 165)
                    in_cell = 1;
            if (!in_cell)
                check(memcmp(rgba + ((size_t)y * ATLAS_W + x) * 4, before + ((size_t)y * ATLAS_W + x) * 4, 4) == 0,
                      "the picture outside the cells is kept");
        }
    for (i = 0; i < 4; i++) {
        int disc = 0, plate = 0, left = 17, right = -1, top = 17, bottom = -1;
        for (y = 0; y < 17; y++)
            for (x = 0; x < 17; x++) {
                const size_t at = ((size_t)(151 + y) * ATLAS_W + 1 + 18 * i + x) * 4;
                const unsigned char *p = rgba + at;
                disc += memcmp(p, before + at, 4) != 0;
                if (p[3] != 0 && (p[0] != 0x44 || p[1] != 0x45 || p[2] != 0x45)) {
                    if (x < left)
                        left = x;
                    if (x > right)
                        right = x;
                    if (y < top)
                        top = y;
                    if (y > bottom)
                        bottom = y;
                }
            }
        for (y = 155; y < 165; y++)
            for (x = digits[i]; x < digits[i] + 8; x++) {
                const size_t at = ((size_t)y * ATLAS_W + x) * 4;
                plate += memcmp(rgba + at, before + at, 4) != 0;
            }
        check(disc >= 8, "each round button gets its letter");
        check(left <= right && top <= bottom && left + right == 16 && top + bottom == 16,
              "each round button letter is centered on its disc");
        check(plate >= 8, "each plate gets its second letter");
    }
    check(x3_symbols_paint("mnu\\us\\other.xtx", 0, 16, 0x13, 0xFFFFFFFFu, rgba, ATLAS_W, ATLAS_H, 0, 0) == 0,
          "a picture with no buttons is not painted");
    free(rgba);
    free(before);
}

#define BLOCK_SIZE 64

static void fill_block_tile(unsigned char *rgba, const unsigned char bg[4], const unsigned char fg[4]) {
    static const unsigned char frame[4] = {0x0C, 0x0C, 0x10, 0x80};
    int x, y;

    for (y = 0; y < BLOCK_SIZE; y++)
        for (x = 0; x < BLOCK_SIZE; x++) {
            unsigned char *p = rgba + ((size_t)y * BLOCK_SIZE + x) * 4;
            const unsigned char *src = bg;

            if (y >= 55 && y <= 59 && x >= 22 + (y - 55) && x <= 41 - (y - 55))
                src = fg;
            else if ((x == 4 || x == 59) && y >= 4 && y <= 59)
                src = frame;
            else if ((y == 4 || y == 59) && x >= 4 && x <= 59)
                src = frame;
            else if (x >= 20 && x <= 43 && y >= 20 && y <= 43 && (x == 20 || x == 43 || y == 20 || y == 43))
                src = fg;
            memcpy(p, src, 4);
        }
}

/* The four HaKox gimmick block tiles: outer margin, 1-px inner frame at 4 and 59, and the bottom
 * orientation notch at y in 55..59 stay untouched, original tile colors are preserved, and each of
 * the four buttons paints a distinct Xbox letter. */
static void test_block_paint(void) {
    static const unsigned char bgs[4][4] = {
        {0x38, 0x10, 0x14, 0x80},
        {0x10, 0x18, 0x3C, 0x80},
        {0x34, 0x12, 0x2C, 0x80},
        {0x10, 0x34, 0x1C, 0x80},
    };
    static const unsigned char fgs[4][4] = {
        {0xF0, 0x60, 0x70, 0x80},
        {0x60, 0xA8, 0xF8, 0x80},
        {0xEC, 0x78, 0xC8, 0x80},
        {0x58, 0xEC, 0x88, 0x80},
    };
    static const unsigned char shared_bg[4] = {0x14, 0x18, 0x28, 0x80};
    static const unsigned char shared_fg[4] = {0x80, 0xE0, 0xFF, 0x80};
    unsigned char before[BLOCK_SIZE * BLOCK_SIZE * 4];
    unsigned char tile[BLOCK_SIZE * BLOCK_SIZE * 4];
    unsigned char shapes[4][BLOCK_SIZE * BLOCK_SIZE * 4];
    unsigned char flat[BLOCK_SIZE * BLOCK_SIZE * 4];
    int button, other, x, y;

    for (button = 0; button < 4; button++) {
        int untouched = 1, alpha_ok = 1, bounds_ok = 1, changed = 0, full_fg = 0, pure_bg = 0;

        fill_block_tile(tile, bgs[button], fgs[button]);
        memcpy(before, tile, sizeof(tile));
        check(x3_symbols_paint_block(button, tile, BLOCK_SIZE, BLOCK_SIZE) == 1,
              "painting a HaKox block tile succeeds");
        for (y = 0; y < BLOCK_SIZE; y++)
            for (x = 0; x < BLOCK_SIZE; x++) {
                const size_t at = ((size_t)y * BLOCK_SIZE + x) * 4;
                const int interior = x >= 5 && x <= BLOCK_SIZE - 6 && y >= 5 && y <= BLOCK_SIZE - 10;

                if (!interior) {
                    if (memcmp(tile + at, before + at, 4) != 0)
                        untouched = 0;
                } else {
                    int ch;
                    if (memcmp(tile + at, before + at, 4) != 0)
                        changed++;
                    if (tile[at + 3] != bgs[button][3])
                        alpha_ok = 0;
                    for (ch = 0; ch < 3; ch++) {
                        unsigned char lo = bgs[button][ch] < fgs[button][ch] ? bgs[button][ch] : fgs[button][ch];
                        unsigned char hi = bgs[button][ch] > fgs[button][ch] ? bgs[button][ch] : fgs[button][ch];
                        if (tile[at + ch] < lo || tile[at + ch] > hi)
                            bounds_ok = 0;
                    }
                    if (memcmp(tile + at, fgs[button], 4) == 0)
                        full_fg++;
                    if (memcmp(tile + at, bgs[button], 4) == 0)
                        pure_bg++;
                }
            }
        check(untouched, "outer pixels, inner frame and bottom orientation notch stay untouched");
        check(alpha_ok, "painted interior pixels keep the original background alpha");
        check(bounds_ok, "painted interior pixels blend linearly between original bg and fg");
        check(changed >= 50, "the interior changes cleanly to the Xbox letter");
        check(full_fg >= 50 && pure_bg >= 50, "original fg and bg tile colors are preserved in the interior");

        fill_block_tile(shapes[button], shared_bg, shared_fg);
        check(x3_symbols_paint_block(button, shapes[button], BLOCK_SIZE, BLOCK_SIZE) == 1,
              "painting a shared-color HaKox block tile succeeds");
    }
    for (button = 0; button < 4; button++)
        for (other = button + 1; other < 4; other++)
            check(memcmp(shapes[button], shapes[other], sizeof(shapes[0])) != 0,
                  "all four HaKox block letters produce distinct outputs");

    check(x3_symbols_paint_block(X3_SYMBOL_CROSS, 0, BLOCK_SIZE, BLOCK_SIZE) == 0, "null block buffer fails");
    check(x3_symbols_paint_block(X3_SYMBOL_CROSS, tile, 12, BLOCK_SIZE) == 0, "too-narrow block tile fails");
    check(x3_symbols_paint_block(X3_SYMBOL_CROSS, tile, BLOCK_SIZE, 12) == 0, "too-short block tile fails");
    for (x = 0; x < BLOCK_SIZE * BLOCK_SIZE; x++)
        memcpy(flat + (size_t)x * 4, shared_bg, 4);
    check(x3_symbols_paint_block(X3_SYMBOL_CROSS, flat, BLOCK_SIZE, BLOCK_SIZE) == 0,
          "a uniform block tile with no brighter foreground is not painted");
}

static void test_swap_confirm(void) {
    char out[256];

    /* All 4 combinations of button_symbols x swap_confirm. */
    zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
    zi_set_swap_confirm(false);
    check(x3_symbols_xbox() == 0, "original + normal is 0");
    zi_set_button_symbols(ZI_SYMBOLS_XBOX);
    check(x3_symbols_xbox() == 1, "xbox + normal is 1");
    zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
    zi_set_swap_confirm(true);
    check(x3_symbols_xbox() == 2, "original + swap is 2");
    zi_set_button_symbols(ZI_SYMBOLS_XBOX);
    check(x3_symbols_xbox() == 3, "xbox + swap is 3");

    /* Original + swap leaves text button words untouched. */
    zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
    zi_set_swap_confirm(true);
    x3_symbols_words("L1 button and SELECT menu", strlen("L1 button and SELECT menu"), out, sizeof(out));
    check(strcmp(out, "L1 button and SELECT menu") == 0, "original + swap keeps L1 and SELECT words unchanged");

    /* Xbox + swap still rewrites text button words. */
    zi_set_button_symbols(ZI_SYMBOLS_XBOX);
    zi_set_swap_confirm(true);
    x3_symbols_words("L1 button and SELECT menu", strlen("L1 button and SELECT menu"), out, sizeof(out));
    check(strcmp(out, "LB button and BACK menu") == 0, "xbox + swap still rewrites L1 and SELECT words");

    /* Font plane: original + swap swaps raw Circle & Cross glyphs; xbox + swap swaps A & B. */
    {
        static const unsigned char codes[4][2] = {{0xA1, 0xFB}, {0xA1, 0xDF}, {0xA2, 0xA2}, {0xA2, 0xA4}};
        static unsigned char font[FONT_GLYPHS * GLYPH_BYTES];
        unsigned char orig_swap[4 * GLYPH_BYTES], xbox_norm[4 * GLYPH_BYTES], xbox_swap[4 * GLYPH_BYTES];
        int button, x, y, ok_orig = 1, ok_xbox = 1;

        memset(font, 0xFC, sizeof(font));
        for (button = 0; button < 4; button++) {
            const int glyph = x3_xglFontGetGlyphIndex(codes[button][0], codes[button][1]) & (X3_FONT_GLYPH_COUNT - 1);
            unsigned char *texels = font + (size_t)glyph * GLYPH_BYTES;
            for (y = 0; y < GLYPH_H; y++)
                for (x = 0; x < GLYPH_W; x++) {
                    int level = 0;
                    if (button == X3_SYMBOL_CIRCLE)
                        level = ring_at(x, y) ? 2 : 0;
                    else if (button == X3_SYMBOL_CROSS)
                        level = y >= 5 && y <= 14 && (x == y || x + y == 19) ? 3 : 0;
                    else if (button == X3_SYMBOL_SQUARE)
                        level = y >= 7 && y <= 18 && (x == 3 || x == 16) ? 3 : 0;
                    else
                        level = y == 18 && x >= 4 && x <= 17 ? 3 : 0;
                    texels[y * GLYPH_W + x] = (unsigned char)(0xFC | level);
                }
        }
        zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
        zi_set_swap_confirm(true);
        x3_symbols_font_plane(font, orig_swap);
        for (y = 0; y < GLYPH_H; y++)
            for (x = 0; x < GLYPH_W; x++) {
                const int g_circle = x3_xglFontGetGlyphIndex(codes[X3_SYMBOL_CIRCLE][0], codes[X3_SYMBOL_CIRCLE][1]) &
                                     (X3_FONT_GLYPH_COUNT - 1);
                const int g_cross = x3_xglFontGetGlyphIndex(codes[X3_SYMBOL_CROSS][0], codes[X3_SYMBOL_CROSS][1]) &
                                    (X3_FONT_GLYPH_COUNT - 1);
                const int g_sq = x3_xglFontGetGlyphIndex(codes[X3_SYMBOL_SQUARE][0], codes[X3_SYMBOL_SQUARE][1]) &
                                 (X3_FONT_GLYPH_COUNT - 1);
                if (orig_swap[y * 4 * GLYPH_W + X3_SYMBOL_CIRCLE * GLYPH_W + x] !=
                        (font[(size_t)g_cross * GLYPH_BYTES + y * GLYPH_W + x] & 3) ||
                    orig_swap[y * 4 * GLYPH_W + X3_SYMBOL_CROSS * GLYPH_W + x] !=
                        (font[(size_t)g_circle * GLYPH_BYTES + y * GLYPH_W + x] & 3) ||
                    orig_swap[y * 4 * GLYPH_W + X3_SYMBOL_SQUARE * GLYPH_W + x] !=
                        (font[(size_t)g_sq * GLYPH_BYTES + y * GLYPH_W + x] & 3))
                    ok_orig = 0;
            }
        check(ok_orig, "original + swap font plane swaps circle and cross glyphs cleanly");

        zi_set_button_symbols(ZI_SYMBOLS_XBOX);
        zi_set_swap_confirm(false);
        x3_symbols_font_plane(font, xbox_norm);
        zi_set_swap_confirm(true);
        x3_symbols_font_plane(font, xbox_swap);
        for (y = 0; y < GLYPH_H; y++)
            for (x = 0; x < GLYPH_W; x++) {
                if (xbox_swap[y * 4 * GLYPH_W + X3_SYMBOL_CIRCLE * GLYPH_W + x] !=
                        xbox_norm[y * 4 * GLYPH_W + X3_SYMBOL_CROSS * GLYPH_W + x] ||
                    xbox_swap[y * 4 * GLYPH_W + X3_SYMBOL_CROSS * GLYPH_W + x] !=
                        xbox_norm[y * 4 * GLYPH_W + X3_SYMBOL_CIRCLE * GLYPH_W + x] ||
                    xbox_swap[y * 4 * GLYPH_W + X3_SYMBOL_SQUARE * GLYPH_W + x] !=
                        xbox_norm[y * 4 * GLYPH_W + X3_SYMBOL_SQUARE * GLYPH_W + x])
                    ok_xbox = 0;
            }
        check(ok_xbox, "xbox + swap font plane swaps A and B glyphs cleanly");
    }

    /* Menu atlas (window1.xtx): original + swap swaps Circle & Cross discs pixel-exact and leaves plates alone;
     * xbox + swap swaps A & B discs. */
    {
        static const int marks[4][3] = {{0xDE, 0x5E, 0x69}, {0x5E, 0x8E, 0xDE}, {0x4E, 0xD0, 0xA0}, {0xD8, 0x80, 0xA8}};
        static const int digits[4] = {84, 108, 130, 153};
        unsigned char *base = calloc(ATLAS_W * ATLAS_H, 4);
        unsigned char *orig_swap = malloc(ATLAS_W * ATLAS_H * 4);
        unsigned char *xbox_norm = malloc(ATLAS_W * ATLAS_H * 4);
        unsigned char *xbox_swap = malloc(ATLAS_W * ATLAS_H * 4);
        int i, x, y, painted, ok_orig = 1, ok_xbox = 1;

        for (i = 0; i < 4; i++)
            for (y = 0; y < 17; y++)
                for (x = 0; x < 17; x++) {
                    const int dx = x - 8, dy = y - 8, d = dx * dx + dy * dy;
                    if (d > 8 * 8 + 4)
                        continue;
                    if (abs(dx) <= 4 && abs(dy) <= 4 && (abs(dx) <= 1 || abs(dy) <= 1))
                        put_rgba(base, 1 + 18 * i + x, 151 + y, marks[i][0], marks[i][1], marks[i][2]);
                    else
                        put_rgba(base, 1 + 18 * i + x, 151 + y, 0x44, 0x45, 0x45);
                }
        for (i = 0; i < 4; i++) {
            const int left = 73 + 23 * i;
            for (y = 152; y < 167; y++)
                for (x = left; x < left + 22; x++)
                    put_rgba(base, x, y, 0x70 - (x - left) * 2, 0x70 - (x - left) * 2, 0x70 - (x - left) * 2);
            for (y = 156; y < 164; y++) {
                put_rgba(base, left + 4, y, 0x14, 0x14, 0x14);
                put_rgba(base, left + 5, y, 0x66, 0x66, 0x66);
                put_rgba(base, digits[i] + 3, y, 0x14, 0x14, 0x14);
                put_rgba(base, digits[i] + 4, y, 0x14, 0x14, 0x14);
                put_rgba(base, digits[i] + 5, y, 0x6F, 0x6F, 0x6F);
            }
            for (x = digits[i] + 3; x < digits[i] + 6; x++)
                put_rgba(base, x, 164, 0x84, 0x84, 0x84);
        }

        memcpy(orig_swap, base, ATLAS_W * ATLAS_H * 4);
        zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
        zi_set_swap_confirm(true);
        painted = x3_symbols_paint("mnu\\us\\window1.xtx", 0, 16, 0x13, 0xFFFFFFFFu, orig_swap, ATLAS_W, ATLAS_H, 0, 0);
        check(painted == 2, "original + swap paints only the 2 swapped buttons on window1.xtx");
        for (y = 0; y < 17; y++)
            for (x = 0; x < 17; x++) {
                const size_t c0 = ((size_t)(151 + y) * ATLAS_W + 1 + x) * 4;
                const size_t c1 = ((size_t)(151 + y) * ATLAS_W + 19 + x) * 4;
                const size_t c2 = ((size_t)(151 + y) * ATLAS_W + 37 + x) * 4;
                const size_t c3 = ((size_t)(151 + y) * ATLAS_W + 55 + x) * 4;
                if (memcmp(orig_swap + c0, base + c1, 4) != 0 || memcmp(orig_swap + c1, base + c0, 4) != 0 ||
                    memcmp(orig_swap + c2, base + c2, 4) != 0 || memcmp(orig_swap + c3, base + c3, 4) != 0)
                    ok_orig = 0;
            }
        for (i = 0; i < 4; i++)
            for (y = 155; y < 165; y++)
                for (x = digits[i]; x < digits[i] + 8; x++)
                    if (memcmp(orig_swap + ((size_t)y * ATLAS_W + x) * 4, base + ((size_t)y * ATLAS_W + x) * 4, 4) != 0)
                        ok_orig = 0;
        check(ok_orig, "original + swap swaps circle/cross pixel-exact and leaves triangle/square/plates untouched");

        memcpy(xbox_norm, base, ATLAS_W * ATLAS_H * 4);
        zi_set_button_symbols(ZI_SYMBOLS_XBOX);
        zi_set_swap_confirm(false);
        x3_symbols_paint("mnu\\us\\window1.xtx", 0, 16, 0x13, 0xFFFFFFFFu, xbox_norm, ATLAS_W, ATLAS_H, 0, 0);

        memcpy(xbox_swap, base, ATLAS_W * ATLAS_H * 4);
        zi_set_swap_confirm(true);
        painted = x3_symbols_paint("mnu\\us\\window1.xtx", 0, 16, 0x13, 0xFFFFFFFFu, xbox_swap, ATLAS_W, ATLAS_H, 0, 0);
        check(painted == 8, "xbox + swap paints all 8 cells on window1.xtx");
        for (y = 0; y < 17; y++)
            for (x = 0; x < 17; x++) {
                const size_t c0 = ((size_t)(151 + y) * ATLAS_W + 1 + x) * 4;
                const size_t c1 = ((size_t)(151 + y) * ATLAS_W + 19 + x) * 4;
                if (memcmp(xbox_swap + c0, xbox_norm + c1, 4) != 0 || memcmp(xbox_swap + c1, xbox_norm + c0, 4) != 0)
                    ok_xbox = 0;
            }
        check(ok_xbox, "xbox + swap swaps A and B buttons cleanly on window1.xtx");

        free(base);
        free(orig_swap);
        free(xbox_norm);
        free(xbox_swap);
    }

    /* HaKox gimmick blocks: original + swap swaps Circle/Cross and skips Square/Triangle; xbox + swap swaps A/B. */
    {
        static const unsigned char bg[4] = {0x14, 0x18, 0x28, 0x80};
        static const unsigned char fg[4] = {0x80, 0xE0, 0xFF, 0x80};
        unsigned char a[BLOCK_SIZE * BLOCK_SIZE * 4], b[BLOCK_SIZE * BLOCK_SIZE * 4];
        unsigned char c[BLOCK_SIZE * BLOCK_SIZE * 4], d[BLOCK_SIZE * BLOCK_SIZE * 4];

        zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
        zi_set_swap_confirm(true);
        fill_block_tile(a, bg, fg);
        fill_block_tile(b, bg, fg);
        check(x3_symbols_paint_block(X3_SYMBOL_CIRCLE, a, BLOCK_SIZE, BLOCK_SIZE) == 1,
              "original + swap paints HaKox circle tile as cross");
        check(x3_symbols_paint_block(X3_SYMBOL_CROSS, b, BLOCK_SIZE, BLOCK_SIZE) == 1,
              "original + swap paints HaKox cross tile as circle");
        check(memcmp(a, b, sizeof(a)) != 0, "original + swap produces distinct HaKox circle/cross shapes");
        check(x3_symbols_paint_block(X3_SYMBOL_SQUARE, a, BLOCK_SIZE, BLOCK_SIZE) == 0,
              "original + swap leaves HaKox square tile untouched");
        check(x3_symbols_paint_block(X3_SYMBOL_TRIANGLE, a, BLOCK_SIZE, BLOCK_SIZE) == 0,
              "original + swap leaves HaKox triangle tile untouched");

        zi_set_button_symbols(ZI_SYMBOLS_XBOX);
        zi_set_swap_confirm(false);
        fill_block_tile(a, bg, fg);
        fill_block_tile(b, bg, fg);
        x3_symbols_paint_block(X3_SYMBOL_CIRCLE, a, BLOCK_SIZE, BLOCK_SIZE);
        x3_symbols_paint_block(X3_SYMBOL_CROSS, b, BLOCK_SIZE, BLOCK_SIZE);

        zi_set_swap_confirm(true);
        fill_block_tile(c, bg, fg);
        fill_block_tile(d, bg, fg);
        x3_symbols_paint_block(X3_SYMBOL_CIRCLE, c, BLOCK_SIZE, BLOCK_SIZE);
        x3_symbols_paint_block(X3_SYMBOL_CROSS, d, BLOCK_SIZE, BLOCK_SIZE);
        check(memcmp(c, b, sizeof(c)) == 0 && memcmp(d, a, sizeof(d)) == 0,
              "xbox + swap swaps A and B HaKox block letters cleanly");
    }

    zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
    zi_set_swap_confirm(false);
}

int main(int argc, char **argv) {
    ZfsSystem *fs = zfs_create(1);

    if (argc < 2 || zfs_mount_pack(fs, argv[1], -1, 0) != Z_OK) {
        printf("FAIL: the project pack (x3.project.zpk) is needed as the first argument\n");
        return 1;
    }
    check(x3_text_mount(fs, X3_TEXT_LANGUAGE) >= 0, "the text tables mount");
    test_words();
    test_font_buttons();
    test_font_plane();
    test_atlas_paint();
    test_block_paint();
    test_swap_confirm();
    zfs_destroy(fs);
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("ok\n");
    return 0;
}
