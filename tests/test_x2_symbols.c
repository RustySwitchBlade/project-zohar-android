/* The Xbox button symbols of Episode II (x2_symbols.h): the Xbox names of the buttons in the texts,
 * the symbol glyphs of the font and the painted copies of the pictures of buttons. The names come
 * from the text table of the project pack, the pictures are synthetic. */
#include "x2_symbols.h"
#include "x2_text.h"
#include "zohar/zfs.h"
#include "zohar/zi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef printf

extern unsigned short x2_xglFontGetGlyphIndex(unsigned char high, unsigned char low);

static int failures;

static void check(int condition, const char *what) {
    if (!condition) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static void check_words(const char *text, const char *expected) {
    char out[256];
    size_t length = x2_symbols_words(text, strlen(text), out, sizeof(out));

    if (length != strlen(expected) || strcmp(out, expected) != 0) {
        printf("FAIL: \"%s\" gave \"%s\", expected \"%s\"\n", text, out, expected);
        failures++;
    }
}

/* The part of the rewritten text that shows when shown bytes of the original show. */
static void check_shown(const char *text, size_t shown, const char *expected) {
    char out[256];
    size_t out_shown = 0;

    x2_symbols_words_shown(text, strlen(text), shown, out, sizeof(out), &out_shown);
    out[out_shown] = 0;
    if (strcmp(out, expected) != 0) {
        printf("FAIL: \"%s\" shown %zu gave \"%s\", expected \"%s\"\n", text, shown, out, expected);
        failures++;
    }
}

static void test_words(void) {
    check_words("Press the L1 button or R1 button to switch.", "Press the LB button or RB button to switch.");
    check_words("L2, R2, L3 and R3", "LT, RT, LS and RS");
    check_words("Use the left analog stick or the directional buttons.",
                "Use the left stick or the directional buttons.");
    check_words("Rotate the right analog stick clockwise.", "Rotate the right stick clockwise.");
    check_words("Left analog stick", "Left stick");
    check_words("Set analog controller (DUALSHOCK\xa1\xa9" "2) vibration.", "Set controller vibration.");
    check_words("SELECT button: Map", "BACK button: Map");
    /* Only whole words change, and the symbols of the font are characters of two bytes that stay. */
    check_words("XL1 L10 sL1", "XL1 L10 sL1");
    check_words("\xa1\xfb : End  L1", "\xa1\xfb : End  LB");
    check_words("START button: Cancel Pause", "START button: Cancel Pause");
    check_words("", "");
    /* A name that a wrapped text split over two lines keeps a line break in its place. */
    check_words("Use the left analog\nstick to move.", "Use the left\nstick to move.");
    check_words("Use the left\nanalog stick, then", "Use the\nleft stick, then");
    check_words("press the L1\nbutton", "press the LB\nbutton");
    check_words("Set analog\ncontroller (DUALSHOCK\xa1\xa9" "2) vibration.", "Set\ncontroller vibration.");

    /* A reveal: what shows of a word that shows in part. */
    check_shown("Press L1 now", 0, "");
    check_shown("Press L1 now", 7, "Press L");
    check_shown("Press L1 now", 8, "Press LB");
    check_shown("Press L1 now", 12, "Press LB now");
    check_shown("the left analog stick.", 9, "the left ");
    check_shown("the left analog stick.", 18, "the left st");
    check_shown("SELECT button", 3, "BA");
    check_shown("SELECT button", 6, "BACK");
    check_shown("SELECT button", 8, "BACK b");
    check_shown("the left analog stick.", 21, "the left stick");
    check_shown("the left analog stick.", 22, "the left stick.");

    /* Controller-only rewrites strip "analog controller's" while keeping PlayStation button names. */
    {
        const char *ring = "Press L1 and set the analog controller's vibration function to ON.";
        const char *expected = "Press L1 and set the controller's vibration function to ON.";
        char out[256];
        size_t out_shown = 0;

        x2_symbols_controller_words_shown(ring, strlen(ring), strlen(ring), out, sizeof(out), &out_shown);
        out[out_shown] = 0;
        check(strcmp(out, expected) == 0, "controller-only rewrite strips analog controller's and keeps L1");
    }
}

static void test_font_glyphs(void) {
    static const unsigned char codes[4][2] = {{0xA1, 0xFB}, {0xA1, 0xDF}, {0xA2, 0xA2}, {0xA2, 0xA4}};
    static const int buttons[4] = {X2_SYMBOL_CIRCLE, X2_SYMBOL_CROSS, X2_SYMBOL_SQUARE, X2_SYMBOL_TRIANGLE};
    int i;

    for (i = 0; i < 4; i++) {
        int glyph = x2_xglFontGetGlyphIndex(codes[i][0], codes[i][1]);
        int sheet = (glyph >> 10) & 1, u = (glyph & 31) * 20, v = ((glyph >> 5) & 31) * 24;

        check(x2_symbols_font_glyph(sheet, u + 3, v + 5) == buttons[i], "a symbol glyph is found by its texel");
        check(x2_symbols_font_glyph(sheet, u + 3, v + 5 + 18 * 24) == buttons[i],
              "a symbol glyph is found in the copy of the proportional text");
        check(x2_symbols_font_glyph(sheet ^ 1, u + 3, v + 5) != buttons[i], "the other sheet has no symbol there");
    }
    check(x2_symbols_font_glyph(0, 0, 0) < 0, "the first glyph is no symbol");

    {
        unsigned char blue[3] = {0x20, 0x20, 0x80}, green[3] = {0x20, 0x80, 0x20}, red[3] = {0x80, 0x20, 0x20};
        unsigned char white[3] = {0x80, 0x80, 0x80};

        x2_symbols_font_color(X2_SYMBOL_CROSS, blue);
        check(blue[0] == 0x20 && blue[1] == 0x80 && blue[2] == 0x20, "the blue cross becomes a green A");
        x2_symbols_font_color(X2_SYMBOL_TRIANGLE, green);
        check(green[0] == 0x80 && green[1] == 0x80 && green[2] == 0x20, "the green triangle becomes a yellow Y");
        x2_symbols_font_color(X2_SYMBOL_CIRCLE, red);
        check(red[0] == 0x80 && red[1] == 0x20 && red[2] == 0x20, "the red circle stays a red B");
        x2_symbols_font_color(X2_SYMBOL_CROSS, white);
        check(white[0] == 0x80 && white[1] == 0x80 && white[2] == 0x80, "a symbol of the text's own color keeps it");
        check(!x2_symbols_font_names_button(white), "a symbol in the grey of the text is a mark, not a button");
        check(x2_symbols_font_names_button(red), "a colored symbol names a button");
    }
}

#define SHEET_W 100
#define SHEET_H 30
#define CELL_W 19
#define CELL_H 24

/* Four symbol cells of a font sheet: the circle cell holds a ring, the others other shapes. Each
 * cell becomes the ring with a letter in it, and the rest of the sheet stays as it was. */
static void test_font_paint(void) {
    static unsigned char coverage[SHEET_W * SHEET_H], before[SHEET_W * SHEET_H];
    const int cells[4][2] = {{0, 0}, {20, 0}, {40, 0}, {60, 0}};
    int button, x, y, changed = 0;

    for (y = 0; y < SHEET_H; y++)
        for (x = 0; x < SHEET_W; x++) {
            int dx = x - 9, dy = y - 12, d = dx * dx + dy * dy;
            if (x < CELL_W && d >= 36 && d <= 64)
                coverage[y * SHEET_W + x] = 200;
            else if (x >= 20 && x < 80 && x % 20 == y % 20)
                coverage[y * SHEET_W + x] = 150;
            else if (x >= 85 && y < 10)
                coverage[y * SHEET_W + x] = 90;
        }
    memcpy(before, coverage, sizeof(coverage));
    x2_symbols_paint_font(coverage, SHEET_W, SHEET_H, cells, CELL_W, CELL_H);

    for (y = 0; y < SHEET_H; y++)
        for (x = 0; x < SHEET_W; x++) {
            int in_cell = x < 80 && x % 20 < CELL_W && y < CELL_H;
            if (!in_cell)
                check(coverage[y * SHEET_W + x] == before[y * SHEET_W + x], "the font outside the cells is kept");
        }
    for (button = 0; button < 4; button++) {
        int ring = 1, letter = 0;
        for (y = 0; y < CELL_H; y++)
            for (x = 0; x < CELL_W; x++) {
                int dx = x - 9, dy = y - 12, d = dx * dx + dy * dy;
                unsigned char level = coverage[y * SHEET_W + cells[button][0] + x];
                if (d >= 36 && d <= 64 && level != 200)
                    ring = 0;
                if (d < 25 && level == 255)
                    letter++;
            }
        check(ring, "every symbol cell has the ring of the circle");
        check(letter >= 8, "every symbol cell has a letter inside the ring");
    }
    for (x = 0; x < CELL_W; x++)
        for (y = 0; y < CELL_H; y++)
            changed += coverage[y * SHEET_W + cells[X2_SYMBOL_CROSS][0] + x] !=
                       coverage[y * SHEET_W + cells[X2_SYMBOL_SQUARE][0] + x];
    check(changed > 0, "the letters of the cross and the square differ");

    /* Even-width, even-height ring (14 x 16 at x=2..15, y=4..19) uses the 6 x 7 even-width font
     * letters so the letter sits symmetrically inside the ring: x0=(2+15+1-6)/2=6 (cols 6..11,
     * leaving equal 3px gaps inside x=3..14) and y0=(4+19+1-7)/2=8 (rows 8..14). */
    memset(coverage, 0, sizeof(coverage));
    for (y = 4; y <= 19; y++)
        for (x = 2; x <= 15; x++)
            if (x == 2 || x == 15 || y == 4 || y == 19)
                coverage[y * SHEET_W + x] = 200;
    x2_symbols_paint_font(coverage, SHEET_W, SHEET_H, cells, CELL_W, CELL_H);
    {
        int min_x = CELL_W, max_x = -1, min_y = CELL_H, max_y = -1;
        for (y = 0; y < CELL_H; y++)
            for (x = 0; x < CELL_W; x++)
                if (coverage[y * SHEET_W + cells[X2_SYMBOL_CROSS][0] + x] == 255) {
                    if (x < min_x)
                        min_x = x;
                    if (x > max_x)
                        max_x = x;
                    if (y < min_y)
                        min_y = y;
                    if (y > max_y)
                        max_y = y;
                }
        check(min_x == 6 && max_x == 11 && min_y == 8 && max_y == 14,
              "even-sized font ring centers even 6x7 letter symmetrically");
    }
}

#define BOTAN_W 64
#define BOTAN_H 40

static void put_rgba(unsigned char *rgba, int x, int y, int r, int g, int b) {
    unsigned char *p = rgba + ((size_t)y * BOTAN_W + x) * 4;
    p[0] = (unsigned char)r;
    p[1] = (unsigned char)g;
    p[2] = (unsigned char)b;
    p[3] = 0x80;
}

/* The round buttons of the talk windows (botan.xtx): grey discs with a colored symbol each. The
 * painting changes the four discs and the plate, and nothing else. */
static void test_disc_paint(void) {
    static const int discs[4][2] = {{0, 0}, {18, 0}, {0, 18}, {18, 18}};
    static const int marks[4][3] = {{0xF0, 0x30, 0x30}, {0xF0, 0x80, 0xC0}, {0x30, 0xE0, 0x40}, {0x40, 0x60, 0xF0}};
    unsigned char *rgba = calloc(BOTAN_W * BOTAN_H, 4), *before = malloc(BOTAN_W * BOTAN_H * 4);
    int i, x, y, painted;

    if (!rgba || !before) {
        check(0, "memory for the picture");
        return;
    }
    for (i = 0; i < 4; i++)
        for (y = 0; y < 18; y++)
            for (x = 0; x < 18; x++) {
                int dx = 2 * x - 17, dy = 2 * y - 17, d = dx * dx + dy * dy;
                /* Disc 1 (square -> X) holds an off-center symbol inside a symmetric disc to check
                 * that STYLE_DISC centers horizontally on the disc rather than the symbol. */
                int mdx = i == 1 ? dx - 4 : dx;
                int mlim = i == 1 ? 5 : 7;
                if (d > 16 * 16)
                    continue;
                if (abs(mdx) <= mlim && abs(dy) <= 7 && (abs(mdx) <= 2 || abs(dy) <= 2))
                    put_rgba(rgba, discs[i][0] + x, discs[i][1] + y, marks[i][0], marks[i][1], marks[i][2]);
                else
                    put_rgba(rgba, discs[i][0] + x, discs[i][1] + y, 0x70, 0x70, 0x78);
            }
    for (y = 2; y < 16; y++)
        for (x = 46; x < 62; x++)
            put_rgba(rgba, x, y, 0xD0, 0xD0, 0xD0);
    for (y = 4; y < 14; y++)
        for (x = 51; x < 56; x++)
            if (y == 4 || y == 8 || y == 13 || x == 55)
                put_rgba(rgba, x, y, 0x20, 0x20, 0x20);
    for (x = 0; x < 40; x++)
        put_rgba(rgba, x, 38, 0x11, 0x22, 0x33);
    memcpy(before, rgba, BOTAN_W * BOTAN_H * 4);

    painted = x2_symbols_paint("omiya\\botan.xtx", 0, 16, 0x13, 0xFFFFFFFFu, rgba, BOTAN_W, BOTAN_H, 0, 0);
    check(painted >= 4, "the four discs of botan.xtx are painted");
    for (y = 0; y < BOTAN_H; y++)
        for (x = 0; x < BOTAN_W; x++) {
            int in_cell = (x < 36 && y < 36) || (x >= 49 && x < 59 && y >= 3 && y < 15);
            if (!in_cell)
                check(memcmp(rgba + ((size_t)y * BOTAN_W + x) * 4, before + ((size_t)y * BOTAN_W + x) * 4, 4) == 0,
                      "the picture outside the cells is kept");
        }
    for (i = 0; i < 4; i++) {
        int changed = 0;
        for (y = 0; y < 18; y++)
            for (x = 0; x < 18; x++) {
                size_t at = ((size_t)(discs[i][1] + y) * BOTAN_W + discs[i][0] + x) * 4;
                changed += memcmp(rgba + at, before + at, 4) != 0;
            }
        check(changed >= 8, "each disc gets its letter");
    }
    /* Disc 1 opaque bounds are x=1..16 (width 16), and weight-1 'X' is 7 wide, so the painted
     * letter must land at x=5..11 despite the off-center source symbol. */
    {
        int min_x = 18, max_x = -1;
        for (y = 0; y < 18; y++)
            for (x = 0; x < 18; x++) {
                const unsigned char *p = rgba + ((size_t)(discs[1][1] + y) * BOTAN_W + discs[1][0] + x) * 4;
                if (p[3] != 0 && (p[0] != 0x70 || p[1] != 0x70 || p[2] != 0x78)) {
                    if (x < min_x)
                        min_x = x;
                    if (x > max_x)
                        max_x = x;
                }
            }
        check(min_x == 5 && max_x == 11, "STYLE_DISC centers letter horizontally on the disc");
    }
    check(x2_symbols_paint("omiya\\other.xtx", 0, 16, 0x13, 0xFFFFFFFFu, rgba, BOTAN_W, BOTAN_H, 0, 0) == 0,
          "a picture with no buttons is not painted");
    free(rgba);
    free(before);
}

static void test_swap_confirm(void) {
    static const int discs[4][2] = {{0, 0}, {18, 0}, {0, 18}, {18, 18}};
    static const int marks[4][3] = {{0xF0, 0x30, 0x30}, {0xF0, 0x80, 0xC0}, {0x30, 0xE0, 0x40}, {0x40, 0x60, 0xF0}};
    const int cells[4][2] = {{0, 0}, {20, 0}, {40, 0}, {60, 0}};
    char out[256];

    /* All 4 combinations of button_symbols x swap_confirm. */
    zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
    zi_set_swap_confirm(false);
    check(x2_symbols_xbox() == 0, "original + normal is 0");
    zi_set_button_symbols(ZI_SYMBOLS_XBOX);
    check(x2_symbols_xbox() == 1, "xbox + normal is 1");
    zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
    zi_set_swap_confirm(true);
    check(x2_symbols_xbox() == 2, "original + swap is 2");
    zi_set_button_symbols(ZI_SYMBOLS_XBOX);
    check(x2_symbols_xbox() == 3, "xbox + swap is 3");

    /* Original + swap: words keep PS2 names (L1, SELECT) while still rewriting analog controller's. */
    zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
    zi_set_swap_confirm(true);
    x2_symbols_words("Press L1 and SELECT on the analog controller's pad.",
                     strlen("Press L1 and SELECT on the analog controller's pad."), out, sizeof(out));
    check(strcmp(out, "Press L1 and SELECT on the controller's pad.") == 0,
          "original + swap keeps L1/SELECT and strips analog controller's");

    /* Original + swap: font color swaps Circle red <-> Cross blue, keeps Triangle green. */
    {
        unsigned char red[3] = {0x80, 0x20, 0x20}, blue[3] = {0x20, 0x20, 0x80}, green[3] = {0x20, 0x80, 0x20};
        x2_symbols_font_color(X2_SYMBOL_CIRCLE, red);
        check(red[0] == 0x20 && red[1] == 0x20 && red[2] == 0x80, "original + swap turns circle red into cross blue");
        x2_symbols_font_color(X2_SYMBOL_CROSS, blue);
        check(blue[0] == 0x80 && blue[1] == 0x20 && blue[2] == 0x20, "original + swap turns cross blue into circle red");
        x2_symbols_font_color(X2_SYMBOL_TRIANGLE, green);
        check(green[0] == 0x20 && green[1] == 0x80 && green[2] == 0x20, "original + swap keeps triangle green");
    }

    /* Xbox + swap: font color turns Circle red -> green A, Cross blue -> red B, Triangle green -> yellow Y. */
    zi_set_button_symbols(ZI_SYMBOLS_XBOX);
    zi_set_swap_confirm(true);
    {
        unsigned char red[3] = {0x80, 0x20, 0x20}, blue[3] = {0x20, 0x20, 0x80}, green[3] = {0x20, 0x80, 0x20};
        x2_symbols_font_color(X2_SYMBOL_CIRCLE, red);
        check(red[0] == 0x20 && red[1] == 0x80 && red[2] == 0x20, "xbox + swap turns circle red into green A");
        x2_symbols_font_color(X2_SYMBOL_CROSS, blue);
        check(blue[0] == 0x80 && blue[1] == 0x20 && blue[2] == 0x20, "xbox + swap turns cross blue into red B");
        x2_symbols_font_color(X2_SYMBOL_TRIANGLE, green);
        check(green[0] == 0x80 && green[1] == 0x80 && green[2] == 0x20, "xbox + swap turns triangle green into yellow Y");
    }

    /* Font sheet paint: original + swap exchanges Circle & Cross cells; xbox + swap exchanges A & B. */
    {
        static unsigned char base[SHEET_W * SHEET_H], orig_swap[SHEET_W * SHEET_H], xbox_norm[SHEET_W * SHEET_H],
            xbox_swap[SHEET_W * SHEET_H];
        int x, y, ok_orig = 1, ok_xbox = 1;

        memset(base, 0, sizeof(base));
        for (y = 0; y < CELL_H; y++)
            for (x = 0; x < CELL_W; x++) {
                int dx = x - 9, dy = y - 12, d = dx * dx + dy * dy;
                if (d >= 36 && d <= 64)
                    base[y * SHEET_W + cells[X2_SYMBOL_CIRCLE][0] + x] = 200;
                if (x == y)
                    base[y * SHEET_W + cells[X2_SYMBOL_CROSS][0] + x] = 180;
                if (x == 4 || x == 14)
                    base[y * SHEET_W + cells[X2_SYMBOL_SQUARE][0] + x] = 160;
                if (y == 6 || y == 16)
                    base[y * SHEET_W + cells[X2_SYMBOL_TRIANGLE][0] + x] = 140;
            }
        memcpy(orig_swap, base, sizeof(base));
        zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
        zi_set_swap_confirm(true);
        x2_symbols_paint_font(orig_swap, SHEET_W, SHEET_H, cells, CELL_W, CELL_H);
        for (y = 0; y < CELL_H; y++)
            for (x = 0; x < CELL_W; x++) {
                if (orig_swap[y * SHEET_W + cells[X2_SYMBOL_CIRCLE][0] + x] !=
                        base[y * SHEET_W + cells[X2_SYMBOL_CROSS][0] + x] ||
                    orig_swap[y * SHEET_W + cells[X2_SYMBOL_CROSS][0] + x] !=
                        base[y * SHEET_W + cells[X2_SYMBOL_CIRCLE][0] + x] ||
                    orig_swap[y * SHEET_W + cells[X2_SYMBOL_SQUARE][0] + x] !=
                        base[y * SHEET_W + cells[X2_SYMBOL_SQUARE][0] + x] ||
                    orig_swap[y * SHEET_W + cells[X2_SYMBOL_TRIANGLE][0] + x] !=
                        base[y * SHEET_W + cells[X2_SYMBOL_TRIANGLE][0] + x])
                    ok_orig = 0;
            }
        check(ok_orig, "original + swap font paint swaps circle and cross cells only");

        memcpy(xbox_norm, base, sizeof(base));
        zi_set_button_symbols(ZI_SYMBOLS_XBOX);
        zi_set_swap_confirm(false);
        x2_symbols_paint_font(xbox_norm, SHEET_W, SHEET_H, cells, CELL_W, CELL_H);

        memcpy(xbox_swap, base, sizeof(base));
        zi_set_swap_confirm(true);
        x2_symbols_paint_font(xbox_swap, SHEET_W, SHEET_H, cells, CELL_W, CELL_H);
        for (y = 0; y < CELL_H; y++)
            for (x = 0; x < CELL_W; x++) {
                if (xbox_swap[y * SHEET_W + cells[X2_SYMBOL_CIRCLE][0] + x] !=
                        xbox_norm[y * SHEET_W + cells[X2_SYMBOL_CROSS][0] + x] ||
                    xbox_swap[y * SHEET_W + cells[X2_SYMBOL_CROSS][0] + x] !=
                        xbox_norm[y * SHEET_W + cells[X2_SYMBOL_CIRCLE][0] + x] ||
                    xbox_swap[y * SHEET_W + cells[X2_SYMBOL_SQUARE][0] + x] !=
                        xbox_norm[y * SHEET_W + cells[X2_SYMBOL_SQUARE][0] + x] ||
                    xbox_swap[y * SHEET_W + cells[X2_SYMBOL_TRIANGLE][0] + x] !=
                        xbox_norm[y * SHEET_W + cells[X2_SYMBOL_TRIANGLE][0] + x])
                    ok_xbox = 0;
            }
        check(ok_xbox, "xbox + swap font paint swaps A and B letters cleanly");
    }

    /* Disc sheet paint (botan.xtx): original + swap swaps Circle & Cross discs pixel-exact and leaves plate alone;
     * xbox + swap swaps A & B discs. */
    {
        unsigned char *base = calloc(BOTAN_W * BOTAN_H, 4);
        unsigned char *orig_swap = malloc(BOTAN_W * BOTAN_H * 4);
        unsigned char *xbox_norm = malloc(BOTAN_W * BOTAN_H * 4);
        unsigned char *xbox_swap = malloc(BOTAN_W * BOTAN_H * 4);
        int i, x, y, painted, ok_orig = 1, ok_xbox = 1;

        for (i = 0; i < 4; i++)
            for (y = 0; y < 18; y++)
                for (x = 0; x < 18; x++) {
                    int dx = 2 * x - 17, dy = 2 * y - 17, d = dx * dx + dy * dy;
                    if (d > 16 * 16)
                        continue;
                    if (abs(dx) <= 7 && abs(dy) <= 7 && (abs(dx) <= 2 || abs(dy) <= 2))
                        put_rgba(base, discs[i][0] + x, discs[i][1] + y, marks[i][0], marks[i][1], marks[i][2]);
                    else
                        put_rgba(base, discs[i][0] + x, discs[i][1] + y, 0x70, 0x70, 0x78);
                }
        for (y = 2; y < 16; y++)
            for (x = 46; x < 62; x++)
                put_rgba(base, x, y, 0xD0, 0xD0, 0xD0);
        for (y = 4; y < 14; y++)
            for (x = 51; x < 56; x++)
                if (y == 4 || y == 8 || y == 13 || x == 55)
                    put_rgba(base, x, y, 0x20, 0x20, 0x20);

        memcpy(orig_swap, base, BOTAN_W * BOTAN_H * 4);
        zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
        zi_set_swap_confirm(true);
        painted = x2_symbols_paint("omiya\\botan.xtx", 0, 16, 0x13, 0xFFFFFFFFu, orig_swap, BOTAN_W, BOTAN_H, 0, 0);
        check(painted == 2, "original + swap paints only the 2 swapped discs of botan.xtx");
        for (y = 0; y < 18; y++)
            for (x = 0; x < 18; x++) {
                size_t c0 = ((size_t)(discs[0][1] + y) * BOTAN_W + discs[0][0] + x) * 4;
                size_t c1 = ((size_t)(discs[1][1] + y) * BOTAN_W + discs[1][0] + x) * 4;
                size_t c2 = ((size_t)(discs[2][1] + y) * BOTAN_W + discs[2][0] + x) * 4;
                size_t c3 = ((size_t)(discs[3][1] + y) * BOTAN_W + discs[3][0] + x) * 4;
                if (memcmp(orig_swap + c0, base + c3, 4) != 0 || memcmp(orig_swap + c3, base + c0, 4) != 0 ||
                    memcmp(orig_swap + c1, base + c1, 4) != 0 || memcmp(orig_swap + c2, base + c2, 4) != 0)
                    ok_orig = 0;
            }
        for (y = 3; y < 15; y++)
            for (x = 49; x < 59; x++)
                if (memcmp(orig_swap + ((size_t)y * BOTAN_W + x) * 4, base + ((size_t)y * BOTAN_W + x) * 4, 4) != 0)
                    ok_orig = 0;
        check(ok_orig, "original + swap swaps circle/cross discs pixel-exact and preserves square/triangle/plate");

        memcpy(xbox_norm, base, BOTAN_W * BOTAN_H * 4);
        zi_set_button_symbols(ZI_SYMBOLS_XBOX);
        zi_set_swap_confirm(false);
        x2_symbols_paint("omiya\\botan.xtx", 0, 16, 0x13, 0xFFFFFFFFu, xbox_norm, BOTAN_W, BOTAN_H, 0, 0);

        memcpy(xbox_swap, base, BOTAN_W * BOTAN_H * 4);
        zi_set_swap_confirm(true);
        x2_symbols_paint("omiya\\botan.xtx", 0, 16, 0x13, 0xFFFFFFFFu, xbox_swap, BOTAN_W, BOTAN_H, 0, 0);
        for (y = 0; y < 18; y++)
            for (x = 0; x < 18; x++) {
                size_t c0 = ((size_t)(discs[0][1] + y) * BOTAN_W + discs[0][0] + x) * 4;
                size_t c3 = ((size_t)(discs[3][1] + y) * BOTAN_W + discs[3][0] + x) * 4;
                if (memcmp(xbox_swap + c0, xbox_norm + c3, 4) != 0 || memcmp(xbox_swap + c3, xbox_norm + c0, 4) != 0)
                    ok_xbox = 0;
            }
        check(ok_xbox, "xbox + swap swaps A and B discs cleanly on botan.xtx");

        free(base);
        free(orig_swap);
        free(xbox_norm);
        free(xbox_swap);
    }

    zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
    zi_set_swap_confirm(false);
}

int main(int argc, char **argv) {
    ZfsSystem *fs = zfs_create(1);

    if (argc < 2 || zfs_mount_pack(fs, argv[1], -1, 0) != Z_OK) {
        printf("FAIL: the project pack (x2.project.zpk) is needed as the first argument\n");
        return 1;
    }
    check(x2_text_mount(fs, X2_TEXT_LANGUAGE) >= 0, "the text tables mount");
    test_words();
    test_font_glyphs();
    test_font_paint();
    test_disc_paint();
    test_swap_confirm();
    zfs_destroy(fs);
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("ok\n");
    return 0;
}
