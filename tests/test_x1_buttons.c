/* The Xbox button symbols of Episode I (games/x1/port/x1_buttons.c): the rewrite of the texts, the
 * glyphs of the font and the painting of the button pictures. Needs no game data.
 *
 *   test_x1_buttons */
#include "x1_buttons.h"
#include "zohar/zi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition);                              \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

/* The rewrite of text with the Xbox set, compared with expected. */
static void check_text(const char *text, const char *expected) {
    char buffer[256];
    const char *result = x1_buttons_text_xbox(text, buffer, sizeof(buffer));

    if (strcmp(result, expected) != 0) {
        fprintf(stderr, "rewrite of \"%s\": \"%s\", expected \"%s\"\n", text, result, expected);
        failures++;
    }
}

static void test_texts(void) {
    char small[4];
    const char *same = "Nothing to change here.";

    /* A shape behind a colour code: the Xbox glyph, the colour turned to the Xbox button's. */
    check_text("\x0c\x80\x20\x20\xa1\xfb\x0b Button: Yes", "\x0c\x80\x20\x20\xa2\xb1\x0b Button: Yes");
    check_text("\x0c\x20\x20\x80\xa1\xdf\x0b Button: No", "\x0c\x20\x80\x20\xa2\xb0\x0b Button: No");
    check_text("\x0c\x20\x80\x20\xa2\xa4\x0b", "\x0c\x80\x80\x20\xa2\xb3\x0b");
    /* A shape after "press" or before the word Button, and a run of shapes. */
    check_text("Press \xa2\xa2 to open.", "Press \xa2\xb2 to open.");
    check_text("\xa1\xfb Button", "\xa2\xb1 Button");
    check_text("\xa1\xfb\xa1\xdf\xa2\xa4", "\xa2\xb1\xa2\xb0\xa2\xb3");
    /* Shapes that do not name a button: a name left out of a line, a mark of a quantity. */
    check_text("I'm \xa1\xfb\xa1\xfb\xa1\xfb.", "I'm \xa1\xfb\xa1\xfb\xa1\xfb.");
    check_text("\xa1\xdf\xa1\xa1", "\xa1\xdf\xa1\xa1");
    /* The full-width X that one line writes for the cross. */
    check_text("\xa3\xd8 Button", "\xa2\xb0 Button");
    /* The shoulder buttons, START and SELECT, the sticks and the directional buttons. */
    check_text("L1 Button", "LB Button");
    check_text("R2/L2 Buttons", "RT/LT Buttons");
    check_text("L3 and R3 Buttons", "LS and RS Buttons");
    check_text("Press the L1 or R1 Button.", "Press the LB or RB Button.");
    check_text("SELECT Button", "BACK Button");
    check_text("Select Button", "Back Button");
    check_text("Select a character.", "Select a character.");
    check_text("START Button", "START Button");
    check_text("Left Analog Stick", "Left Stick");
    check_text("the analog sticks", "the sticks");
    check_text("Directional Buttons", "Directional Pad");
    check_text("Directional\nButton", "Directional\nPad");
    /* The message windows store English letters as two-byte codes (L1 Button, Select Button and
     * L1/R1 with the code of the slash), and the rewrite keeps them in that form. */
    check_text("\xa3\xcc\xa3\xb1\xa1\xa1\xa3\xc2\xa3\xf5\xa3\xf4\xa3\xf4\xa3\xef\xa3\xee",
               "\xa3\xcc\xa3\xc2\xa1\xa1\xa3\xc2\xa3\xf5\xa3\xf4\xa3\xf4\xa3\xef\xa3\xee");
    check_text("\xa3\xd3\xa3\xe5\xa3\xec\xa3\xe5\xa3\xe3\xa3\xf4\xa1\xa1\xa3\xc2\xa3\xf5\xa3\xf4\xa3\xf4\xa3\xef\xa3\xee",
               "\xa3\xc2\xa3\xe1\xa3\xe3\xa3\xeb\xa1\xa1\xa3\xc2\xa3\xf5\xa3\xf4\xa3\xf4\xa3\xef\xa3\xee");
    check_text("\xa3\xcc\xa3\xb1\xd1\xd4\xa3\xd2\xa3\xb1\xa1\xa1\xa3\xc2\xa3\xf5",
               "\xa3\xcc\xa3\xc2\xd1\xd4\xa3\xd2\xa3\xc2\xa1\xa1\xa3\xc2\xa3\xf5");
    /* A line while a message window types it: the names change before their word is whole. */
    check_text("Press the L1/R1 Bu", "Press the LB/RB Bu");
    check_text("use the L1 an", "use the LB an");
    check_text("Press the SELECT B", "Press the BACK B");
    check_text("the Left Analog", "the Left ");
    check_text("the Left Analog St", "the Left St");
    check_text("\xa1\xfb Butt", "\xa2\xb1 Butt");
    /* A shoulder name that is not a button. */
    check_text("Level L1 reached", "Level L1 reached");
    check_text(same, same);

    /* Unchanged text is the same pointer, and a buffer too small keeps the original. */
    {
        char buffer[64];
        CHECK(x1_buttons_text_xbox(same, buffer, sizeof(buffer)) == same);
        CHECK(x1_buttons_text_xbox("L1 Button", small, sizeof(small)) != small);
    }
    /* With the console's set (the input service's default) nothing is rewritten. */
    {
        char buffer[64];
        const char *text = "L1 Button";
        CHECK(x1_buttons_text(text, buffer, sizeof(buffer)) == text);
    }
}

static void test_glyphs(void) {
    int width = 0, height = 0, cell, x, y, i;
    const unsigned char *coverage = x1_buttons_glyph_coverage(&width, &height);
    int counts[X1_BUTTONS_GLYPH_COUNT] = {0};

    CHECK(width == X1_BUTTONS_GLYPH_WIDTH * X1_BUTTONS_GLYPH_COUNT);
    CHECK(height == X1_BUTTONS_GLYPH_HEIGHT);
    for (i = 0; i < X1_BUTTONS_GLYPH_COUNT; i++)
        CHECK(x1_buttons_glyph_cell(X1_BUTTONS_GLYPH_FIRST + (unsigned int)i) == i);
    CHECK(x1_buttons_glyph_cell(X1_BUTTONS_GLYPH_FIRST + X1_BUTTONS_GLYPH_COUNT) == -1);
    CHECK(x1_buttons_glyph_cell(0xA1FBu) == -1);
    for (y = 0; y < height; y++)
        for (x = 0; x < width; x++) {
            unsigned char level = coverage[y * width + x];

            /* The levels of the font's sheets only. */
            CHECK(level == 0 || level == 85 || level == 170 || level == 255);
            counts[x / X1_BUTTONS_GLYPH_WIDTH] += level != 0;
        }
    for (cell = 0; cell < X1_BUTTONS_GLYPH_COUNT; cell++)
        CHECK(counts[cell] > 40);
    /* Each letter is its own. */
    for (cell = 1; cell < X1_BUTTONS_GLYPH_COUNT; cell++) {
        int differ = 0;

        for (y = 0; y < height; y++)
            for (x = 0; x < X1_BUTTONS_GLYPH_WIDTH; x++)
                differ += coverage[y * width + x] != coverage[y * width + cell * X1_BUTTONS_GLYPH_WIDTH + x];
        CHECK(differ > 10);
    }
}

#define PICTURE_WIDTH 128
#define PICTURE_HEIGHT 256

static void put(unsigned char *rgba, int x, int y, unsigned char r, unsigned char g, unsigned char b) {
    unsigned char *p = rgba + ((size_t)y * PICTURE_WIDTH + (size_t)x) * 4;

    p[0] = r, p[1] = g, p[2] = b, p[3] = 0x80;
}

/* A picture with the four face buttons of the window texture: grey cells at (0, 208), each with
 * a shape of its own in a colour of its own. */
static unsigned char *face_picture(int coloured) {
    static const unsigned char colours[4][3] = {{0xfc, 0x6b, 0x6a}, {0xf0, 0x60, 0xd0}, {0x30, 0xe0, 0xc0},
                                                {0x70, 0x70, 0xf0}};
    unsigned char *rgba = calloc(PICTURE_WIDTH * PICTURE_HEIGHT, 4);
    int c, x, y;

    for (c = 0; c < 4; c++)
        for (y = 0; y < 24; y++)
            for (x = 0; x < 22; x++) {
                /* Strokes two texels wide, as the game's shapes are: two upright bars, two level
                 * bars, and the two diagonals. */
                const int inside = x > 4 && x < 17 && y > 5 && y < 18;
                int shape = c == 0 ? inside && (x < 7 || x > 14)
                          : c == 1 ? inside && (y < 8 || y > 15)
                          : c == 2 ? inside && (x - y + 2 == 0 || x - y + 2 == 1)
                                   : inside && (x + y - 22 == 0 || x + y - 22 == 1);
                if (shape && coloured)
                    put(rgba, c * 22 + x, 208 + y, colours[c][0], colours[c][1], colours[c][2]);
                else if (shape)
                    put(rgba, c * 22 + x, 208 + y, 0x60, 0x60, 0x60);
                else
                    put(rgba, c * 22 + x, 208 + y, 0x40, 0x40, 0x40);
            }
    return rgba;
}

static void test_pictures(void) {
    const char *window = "data\\endou\\cfwin.xtx";
    unsigned char *rgba = face_picture(1);
    unsigned char *before = malloc(PICTURE_WIDTH * PICTURE_HEIGHT * 4);
    const unsigned char *b_cell;
    int x, y, reddest = 0;

    /* Which sprites read a painted part. */
    CHECK(x1_buttons_picture_part(window, 0, 0x378, 0, 208, 22, 232));
    CHECK(x1_buttons_picture_part(window, 0, 0x378, 66, 208, 88, 232));
    CHECK(x1_buttons_picture_part("data/ENDOU/CFWIN.XTX", 0, 0x378, 22, 232, 44, 208));
    CHECK(!x1_buttons_picture_part(window, 0, 0x36C, 0, 208, 22, 232));
    CHECK(!x1_buttons_picture_part(window, 0x40, 0x378, 0, 208, 22, 232));
    CHECK(!x1_buttons_picture_part(window, 0, 0x378, 0, 0, 128, 128));
    CHECK(!x1_buttons_picture_part("data\\endou\\xcfwin.xtx", 0, 0x378, 0, 208, 22, 232));
    CHECK(!x1_buttons_picture_part(0, 0, 0x378, 0, 208, 22, 232));
    /* A part that names two files: the card game's button pictures of the help pages and the
     * tutorial, and neither name cut short. */
    CHECK(x1_buttons_picture_part("data\\carddata\\help\\help2.xtx", 0, 0x90, 342, 67, 379, 85));
    CHECK(x1_buttons_picture_part("data\\carddata\\tuto\\Tutorial.xtx", 0, 0x90, 342, 67, 379, 85));
    CHECK(!x1_buttons_picture_part("data\\carddata\\tuto\\Tutorial.xt", 0, 0x90, 342, 67, 379, 85));
    CHECK(!x1_buttons_picture_part("data\\carddata\\help\\help2.xtx|", 0, 0x90, 342, 67, 379, 85));

    /* The face buttons get letters in the colours of the Xbox buttons: the circle's cell, now
     * B, stays red, and only the cells change. */
    memcpy(before, rgba, PICTURE_WIDTH * PICTURE_HEIGHT * 4);
    CHECK(x1_buttons_paint(window, 0, 0x378, 0, 0, PICTURE_WIDTH, PICTURE_HEIGHT, rgba) == 1);
    CHECK(memcmp(before, rgba, (size_t)PICTURE_WIDTH * 208 * 4) == 0);
    CHECK(memcmp(before, rgba, PICTURE_WIDTH * PICTURE_HEIGHT * 4) != 0);
    for (y = 208; y < 232; y++)
        for (x = 0; x < 22; x++) {
            b_cell = rgba + ((size_t)y * PICTURE_WIDTH + (size_t)x) * 4;
            if (b_cell[0] > 0xc0 && b_cell[1] < 0x90 && b_cell[2] < 0x90)
                reddest++;
            CHECK(b_cell[3] == 0x80);
        }
    CHECK(reddest > 5);
    /* The cross's cell, now A, holds green. */
    {
        int green = 0;
        for (y = 208; y < 232; y++)
            for (x = 66; x < 88; x++) {
                const unsigned char *p = rgba + ((size_t)y * PICTURE_WIDTH + (size_t)x) * 4;
                green += p[1] > p[0] + 0x40 && p[1] > p[2] + 0x40;
            }
        CHECK(green > 5);
    }
    free(rgba);

    /* Cells of one colour keep it. */
    rgba = face_picture(0);
    CHECK(x1_buttons_paint(window, 0, 0x378, 0, 0, PICTURE_WIDTH, PICTURE_HEIGHT, rgba) == 1);
    for (y = 208; y < 232; y++)
        for (x = 0; x < 88; x++) {
            const unsigned char *p = rgba + ((size_t)y * PICTURE_WIDTH + (size_t)x) * 4;
            CHECK(p[0] == p[1] && p[1] == p[2]);
        }
    free(rgba);

    /* Cells that do not differ are not buttons, and another file is not painted. */
    rgba = calloc(PICTURE_WIDTH * PICTURE_HEIGHT, 4);
    memcpy(before, rgba, PICTURE_WIDTH * PICTURE_HEIGHT * 4);
    CHECK(x1_buttons_paint(window, 0, 0x378, 0, 0, PICTURE_WIDTH, PICTURE_HEIGHT, rgba) == 0);
    CHECK(memcmp(before, rgba, PICTURE_WIDTH * PICTURE_HEIGHT * 4) == 0);
    free(rgba);
    rgba = face_picture(1);
    memcpy(before, rgba, PICTURE_WIDTH * PICTURE_HEIGHT * 4);
    CHECK(x1_buttons_paint("data\\endou\\menu02.xtx", 0, 0x378, 0, 0, PICTURE_WIDTH, PICTURE_HEIGHT, rgba) == 0);
    CHECK(memcmp(before, rgba, PICTURE_WIDTH * PICTURE_HEIGHT * 4) == 0);
    free(rgba);
    free(before);
}

static void test_swap_confirm(void) {
    const char *window = "data\\endou\\cfwin.xtx";
    char buffer[256];
    unsigned char *rgba, *before;
    int x, y;

    /* Mode bitmask across all 4 combinations. */
    zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
    zi_set_swap_confirm(false);
    CHECK(x1_buttons_xbox() == 0);
    zi_set_button_symbols(ZI_SYMBOLS_XBOX);
    CHECK(x1_buttons_xbox() == 1);
    zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
    zi_set_swap_confirm(true);
    CHECK(x1_buttons_xbox() == 2);
    zi_set_button_symbols(ZI_SYMBOLS_XBOX);
    CHECK(x1_buttons_xbox() == 3);

    /* Original symbols + swap_confirm: swaps Cross/Circle glyphs and colors, leaves everything else. */
    zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
    zi_set_swap_confirm(true);
    CHECK(strcmp(x1_buttons_text("\x0c\x80\x20\x20\xa1\xfb\x0b Button: Yes", buffer, sizeof(buffer)),
                 "\x0c\x20\x20\x80\xa1\xdf\x0b Button: Yes") == 0);
    CHECK(strcmp(x1_buttons_text("\x0c\x20\x20\x80\xa1\xdf\x0b Button: No", buffer, sizeof(buffer)),
                 "\x0c\x80\x20\x20\xa1\xfb\x0b Button: No") == 0);
    {
        const char *tri = "\x0c\x20\x80\x20\xa2\xa4\x0b";
        const char *sq = "Press \xa2\xa2 to open.";
        const char *l1 = "L1 Button";
        const char *sel = "SELECT Button";
        const char *stick = "Left Analog Stick";
        const char *mark = "I'm \xa1\xfb\xa1\xfb\xa1\xfb.";
        CHECK(x1_buttons_text(tri, buffer, sizeof(buffer)) == tri);
        CHECK(x1_buttons_text(sq, buffer, sizeof(buffer)) == sq);
        CHECK(x1_buttons_text(l1, buffer, sizeof(buffer)) == l1);
        CHECK(x1_buttons_text(sel, buffer, sizeof(buffer)) == sel);
        CHECK(x1_buttons_text(stick, buffer, sizeof(buffer)) == stick);
        CHECK(x1_buttons_text(mark, buffer, sizeof(buffer)) == mark);
    }
    CHECK(strcmp(x1_buttons_text("\xa1\xfb\xa1\xdf\xa2\xa4", buffer, sizeof(buffer)), "\xa1\xdf\xa1\xfb\xa2\xa4") == 0);
    CHECK(strcmp(x1_buttons_text("\xa3\xd8 Button", buffer, sizeof(buffer)), "\xa1\xfb Button") == 0);

    /* Original + swap picture parts: only Circle/Cross cells match, not Square/Triangle or L1 plates. */
    CHECK(x1_buttons_picture_part(window, 0, 0x378, 0, 208, 22, 232));
    CHECK(x1_buttons_picture_part(window, 0, 0x378, 66, 208, 88, 232));
    CHECK(!x1_buttons_picture_part(window, 0, 0x378, 22, 208, 44, 232));
    CHECK(!x1_buttons_picture_part(window, 0, 0x378, 44, 208, 66, 232));
    CHECK(!x1_buttons_picture_part("data\\carddata\\help\\help2.xtx", 0, 0x90, 342, 67, 379, 85));

    /* Original + swap painting: Circle (cell 0) and Cross (cell 3) swap pixel-exact; Square/Triangle untouched. */
    rgba = face_picture(1);
    before = malloc(PICTURE_WIDTH * PICTURE_HEIGHT * 4);
    memcpy(before, rgba, PICTURE_WIDTH * PICTURE_HEIGHT * 4);
    CHECK(x1_buttons_paint(window, 0, 0x378, 0, 0, PICTURE_WIDTH, PICTURE_HEIGHT, rgba) == 1);
    for (y = 208; y < 232; y++)
        for (x = 0; x < 22; x++) {
            const size_t c0 = ((size_t)y * PICTURE_WIDTH + (size_t)x) * 4;
            const size_t c1 = ((size_t)y * PICTURE_WIDTH + (size_t)(22 + x)) * 4;
            const size_t c2 = ((size_t)y * PICTURE_WIDTH + (size_t)(44 + x)) * 4;
            const size_t c3 = ((size_t)y * PICTURE_WIDTH + (size_t)(66 + x)) * 4;
            CHECK(memcmp(rgba + c0, before + c3, 4) == 0);
            CHECK(memcmp(rgba + c3, before + c0, 4) == 0);
            CHECK(memcmp(rgba + c1, before + c1, 4) == 0);
            CHECK(memcmp(rgba + c2, before + c2, 4) == 0);
        }
    free(rgba);
    free(before);

    /* Xbox symbols + swap_confirm: Circle becomes green A, Cross becomes red B; other Xbox rewrites remain. */
    zi_set_button_symbols(ZI_SYMBOLS_XBOX);
    zi_set_swap_confirm(true);
    CHECK(strcmp(x1_buttons_text("\x0c\x80\x20\x20\xa1\xfb\x0b Button: Yes", buffer, sizeof(buffer)),
                 "\x0c\x20\x80\x20\xa2\xb0\x0b Button: Yes") == 0);
    CHECK(strcmp(x1_buttons_text("\x0c\x20\x20\x80\xa1\xdf\x0b Button: No", buffer, sizeof(buffer)),
                 "\x0c\x80\x20\x20\xa2\xb1\x0b Button: No") == 0);
    CHECK(strcmp(x1_buttons_text("\x0c\x20\x80\x20\xa2\xa4\x0b", buffer, sizeof(buffer)),
                 "\x0c\x80\x80\x20\xa2\xb3\x0b") == 0);
    CHECK(strcmp(x1_buttons_text("\xa3\xd8 Button", buffer, sizeof(buffer)), "\xa2\xb1 Button") == 0);
    CHECK(strcmp(x1_buttons_text("L1 Button", buffer, sizeof(buffer)), "LB Button") == 0);

    rgba = face_picture(1);
    CHECK(x1_buttons_paint(window, 0, 0x378, 0, 0, PICTURE_WIDTH, PICTURE_HEIGHT, rgba) == 1);
    {
        int green_in_circle = 0, red_in_cross = 0;
        for (y = 208; y < 232; y++) {
            for (x = 0; x < 22; x++) {
                const unsigned char *p = rgba + ((size_t)y * PICTURE_WIDTH + (size_t)x) * 4;
                green_in_circle += p[1] > p[0] + 0x40 && p[1] > p[2] + 0x40;
            }
            for (x = 66; x < 88; x++) {
                const unsigned char *p = rgba + ((size_t)y * PICTURE_WIDTH + (size_t)x) * 4;
                red_in_cross += p[0] > 0xc0 && p[1] < 0x90 && p[2] < 0x90;
            }
        }
        CHECK(green_in_circle > 5);
        CHECK(red_in_cross > 5);
    }
    free(rgba);

    zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
    zi_set_swap_confirm(false);
}

int main(void) {
    test_texts();
    test_glyphs();
    test_pictures();
    test_swap_confirm();
    if (failures) {
        fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    printf("test_x1_buttons: all checks passed\n");
    return 0;
}
