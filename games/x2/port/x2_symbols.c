/* The Xbox set of the button symbols, see x2_symbols.h. */
#include "x2_symbols.h"

#include "x2_font.h"
#include "x2_frame.h"
#include "x2_release.h"
#include "x2_text.h"
#include "zohar/zi.h"
#include "zohar/zlog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SYMBOL_MODES 3

static const char *const mode_suffix[SYMBOL_MODES] = {"#xbox", "#swap", "#xbox-swap"};

static int symbols_xbox_set(void) {
    return zi_button_symbols() == ZI_SYMBOLS_XBOX;
}

static int symbols_swap(void) {
    return zi_swap_confirm() ? 1 : 0;
}

static int symbols_original_swap_only(void) {
    return !symbols_xbox_set() && symbols_swap();
}

int x2_symbols_xbox(void) {
    return (symbols_xbox_set() ? 1 : 0) | (symbols_swap() ? 2 : 0);
}

static int swap_face(int button) {
    if (!symbols_swap())
        return button;
    if (button == X2_SYMBOL_CIRCLE)
        return X2_SYMBOL_CROSS;
    if (button == X2_SYMBOL_CROSS)
        return X2_SYMBOL_CIRCLE;
    return button;
}

/* ---- Letters ----
 *
 * The letters are drawn as masks in three weights that match the strokes of the symbols they
 * take the place of: two pixels for the command icons, the plates and the large round buttons,
 * one pixel for the small round buttons, and a small one for the font and the controller screen. */

typedef struct Letter {
    char name;
    int weight;
    const char *rows[11];
} Letter;

static const Letter letters[] = {
    {'A', 2, {"....##....", "...####...", "..##..##..", "..##..##..", ".##....##.", ".##....##.", ".########.",
              "##......##", "##......##", "##......##", "##......##"}},
    {'B', 2, {"#######..", "########.", "##....##.", "##....##.", "#######..", "########.", "##.....##",
              "##.....##", "##.....##", "#########", "########."}},
    {'X', 2, {"##......##", "##......##", ".##....##.", "..##..##..", "...####...", "....##....", "...####...",
              "..##..##..", ".##....##.", "##......##", "##......##"}},
    {'Y', 2, {"##......##", "##......##", ".##....##.", "..##..##..", "...####...", "....##....", "....##....",
              "....##....", "....##....", "....##....", "....##...."}},
    {'A', 1, {"...#...", "..#.#..", "..#.#..", ".#...#.", ".#...#.", ".#####.", "#.....#", "#.....#", "#.....#"}},
    {'B', 1, {"#####.", "#....#", "#....#", "#....#", "#####.", "#....#", "#....#", "#....#", "#####."}},
    {'X', 1, {"#.....#", "#.....#", ".#...#.", "..#.#..", "...#...", "..#.#..", ".#...#.", "#.....#", "#.....#"}},
    {'Y', 1, {"#.....#", "#.....#", ".#...#.", "..#.#..", "...#...", "...#...", "...#...", "...#...", "...#..."}},
    {'A', 0, {"..#..", ".#.#.", "#...#", "#...#", "#####", "#...#", "#...#"}},
    {'B', 0, {"####.", "#...#", "#...#", "####.", "#...#", "#...#", "####."}},
    {'X', 0, {"#...#", "#...#", ".#.#.", "..#..", ".#.#.", "#...#", "#...#"}},
    {'Y', 0, {"#...#", "#...#", ".#.#.", "..#..", "..#..", "..#..", "..#.."}},
    /* The second letters of the plates: LB, RB, LT, RT, LS, RS. */
    {'s', 2, {".#####.", "##...##", "##.....", "##.....", ".#####.", ".....##", ".....##", "##...##", ".#####."}},
    /* The narrow letters of the controller screen's plates, as wide as their digits. */
    {'b', 3, {"#####.", "##..##", "##..##", "##..##", "#####.", "##..##", "##..##", "##..##", "#####."}},
    {'t', 3, {"######", "######", "..##..", "..##..", "..##..", "..##..", "..##..", "..##..", "..##.."}},
};

static const Letter even_letters[] = {
    {'A', 0, {"..##..", ".#..#.", "#....#", "######", "#....#", "#....#", "#....#"}},
    {'B', 0, {"#####.", "#....#", "#....#", "#####.", "#....#", "#....#", "#####."}},
    {'X', 0, {"#....#", ".#..#.", "..##..", "..##..", ".#..#.", "#....#", "#....#"}},
    {'Y', 0, {"#....#", "#....#", ".#..#.", "..##..", "..##..", "..##..", "..##.."}},
};

static const Letter *letter_find(char name, int weight) {
    size_t i;
    for (i = 0; i < sizeof(letters) / sizeof(letters[0]); i++)
        if (letters[i].name == name && letters[i].weight == weight)
            return &letters[i];
    return 0;
}

static const Letter *even_letter_find(char name) {
    size_t i;
    for (i = 0; i < sizeof(even_letters) / sizeof(even_letters[0]); i++)
        if (even_letters[i].name == name)
            return &even_letters[i];
    return 0;
}

static int letter_height(const Letter *letter) {
    int rows = 0;
    while (rows < 11 && letter->rows[rows])
        rows++;
    return rows;
}

/* The letter of the Xbox set that takes the place of a face button. */
static char face_letter(int button) {
    switch (button) {
    case X2_SYMBOL_CIRCLE: return 'B';
    case X2_SYMBOL_CROSS: return 'A';
    case X2_SYMBOL_SQUARE: return 'X';
    default: return 'Y';
    }
}

/* ---- The cells of the pictures ---- */

enum {
    /* A symbol on a striped tile: each row of the tile has one color, read beside the frame. */
    STYLE_TILE,
    /* A colored symbol on a grey round button: the button is filled in again from the pixels on
     * both sides of the symbol in each row. */
    STYLE_DISC,
    /* A symbol cut out of a white round button: the cell is copied from the blank button. */
    STYLE_CUT,
    /* The digit of a plate (L1, R3): each row has the color of the given column. */
    STYLE_PLATE,
};

/* Where the colors of a face letter come from: the console's symbol in the same place of the
 * controller gives them. B takes those of the circle, A the green of the triangle, X the blue of
 * the cross and Y a yellow mixed from the circle and the triangle. Each source is a cell of the
 * same size and style as the painted one, drawn with its own palette. */
typedef struct Source {
    short x, y;
    unsigned int palette; /* SAME: the palette of the picture painted */
} Source;

typedef struct Family {
    Source circle, triangle, cross;
} Family;

#define SAME 0xFFFFFFFFu
#define OWN (-1)

typedef struct Cell {
    short x, y, w, h;
    unsigned char style;
    char mark;            /* a face button (X2_SYMBOL_...) or the second letter of a plate */
    unsigned char weight; /* of the letter */
    signed char family;   /* of the sheet, OWN for the cell's own colors */
    short aux_x, aux_y;   /* STYLE_PLATE: the column of the rows' color */
    unsigned int palette; /* the palette the cell is drawn with, or SAME for any */
} Cell;

/* A change of a picture of text: a rectangle cleared, copied from another place of the picture
 * as it was, or given the capital K the picture lacks. The words of the controller screen are
 * rewritten this way from the letters the picture has. */
typedef struct Patch {
    short x, y, w, h;   /* the rectangle written */
    short from_x, from_y; /* the place it is copied from, PATCH_CLEAR or PATCH_CAPITAL_K */
} Patch;

#define PATCH_CLEAR (-1)
#define PATCH_CAPITAL_K (-2)

/* The capital K in the style of the controller screen's letters: white, with the coverage of
 * their strokes, two texels wide, and their faint first and last rows. 8 x 12 texels, the
 * coverage on the ordinary scale of 255 (the picture's alpha is half of it). */
static const unsigned char capitalK[12][8] = {
    {66, 118, 0, 0, 0, 0, 102, 46},     {118, 255, 0, 0, 0, 102, 255, 118}, {118, 255, 0, 0, 102, 255, 118, 0},
    {118, 255, 0, 102, 255, 118, 0, 0}, {118, 255, 102, 255, 118, 0, 0, 0}, {118, 255, 255, 255, 46, 0, 0, 0},
    {118, 255, 185, 255, 153, 0, 0, 0}, {118, 255, 0, 153, 255, 66, 0, 0},  {118, 255, 0, 46, 255, 167, 0, 0},
    {118, 255, 0, 0, 153, 255, 66, 0},  {118, 255, 0, 0, 46, 255, 167, 0},  {66, 118, 0, 0, 0, 102, 118, 30},
};

typedef struct Sheet {
    const char *path;
    unsigned int base_block, buffer_width, pixel_format;
    const Cell *cells;
    int count;
    const Family *families;
    const Patch *patches;
    int patch_count;
} Sheet;

/* The command icons of the battle (stat.xtx, palette 0x328): the colored row for the commands
 * that can be given, the grey row for the others. 18 x 18 tiles. */
static const Family statFamilies[] = {
    {{72, 84, SAME}, {108, 84, SAME}, {126, 84, SAME}},
    {{72, 102, SAME}, {108, 102, SAME}, {126, 102, SAME}},
};
static const Cell statCells[] = {
    {72, 84, 18, 18, STYLE_TILE, X2_SYMBOL_CIRCLE, 2, 0, 0, 0, 0x328},
    {90, 84, 18, 18, STYLE_TILE, X2_SYMBOL_SQUARE, 2, 0, 0, 0, 0x328},
    {108, 84, 18, 18, STYLE_TILE, X2_SYMBOL_TRIANGLE, 2, 0, 0, 0, 0x328},
    {126, 84, 18, 18, STYLE_TILE, X2_SYMBOL_CROSS, 2, 0, 0, 0, 0x328},
    {72, 102, 18, 18, STYLE_TILE, X2_SYMBOL_CIRCLE, 2, 1, 0, 0, 0x328},
    {90, 102, 18, 18, STYLE_TILE, X2_SYMBOL_SQUARE, 2, 1, 0, 0, 0x328},
    {108, 102, 18, 18, STYLE_TILE, X2_SYMBOL_TRIANGLE, 2, 1, 0, 0, 0x328},
    {126, 102, 18, 18, STYLE_TILE, X2_SYMBOL_CROSS, 2, 1, 0, 0, 0x328},
};

/* The round buttons of the talk windows and the lists (botan.xtx), and the R3 plate. */
static const Family botanFamilies[] = {
    {{0, 0, SAME}, {0, 18, SAME}, {18, 18, SAME}},
};
static const Cell botanCells[] = {
    {0, 0, 18, 18, STYLE_DISC, X2_SYMBOL_CIRCLE, 1, 0, 0, 0, SAME},
    {18, 0, 18, 18, STYLE_DISC, X2_SYMBOL_SQUARE, 1, 0, 0, 0, SAME},
    {0, 18, 18, 18, STYLE_DISC, X2_SYMBOL_TRIANGLE, 1, 0, 0, 0, SAME},
    {18, 18, 18, 18, STYLE_DISC, X2_SYMBOL_CROSS, 1, 0, 0, 0, SAME},
    {49, 3, 10, 12, STYLE_PLATE, 's', 2, OWN, 60, 0, SAME},
};

/* The round buttons of the menus (font.xtx), large and small, each drawn with the palette of
 * its color. */
static const Family menuFamilies[] = {
    {{112, 355, 0x344}, {76, 355, 0x340}, {58, 355, 0x348}},
    {{162, 373, 0x344}, {162, 355, 0x340}, {146, 355, 0x348}},
};
static const Cell menuCells[] = {
    {58, 355, 18, 21, STYLE_DISC, X2_SYMBOL_CROSS, 2, 0, 0, 0, 0x348},
    {76, 355, 18, 21, STYLE_DISC, X2_SYMBOL_TRIANGLE, 2, 0, 0, 0, 0x340},
    {94, 355, 18, 21, STYLE_DISC, X2_SYMBOL_SQUARE, 2, 0, 0, 0, 0x34C},
    {112, 355, 18, 21, STYLE_DISC, X2_SYMBOL_CIRCLE, 2, 0, 0, 0, 0x344},
    {146, 355, 16, 18, STYLE_DISC, X2_SYMBOL_CROSS, 1, 1, 0, 0, 0x348},
    {162, 355, 16, 18, STYLE_DISC, X2_SYMBOL_TRIANGLE, 1, 1, 0, 0, 0x340},
    {146, 373, 16, 18, STYLE_DISC, X2_SYMBOL_SQUARE, 1, 1, 0, 0, 0x34C},
    {162, 373, 16, 18, STYLE_DISC, X2_SYMBOL_CIRCLE, 1, 1, 0, 0, 0x344},
};

/* The labels of the controller screen (ctrl01.xtx, the first of its two pictures of text):
 * "L2 / R2 button" becomes "LT / RT button" with the T of "SELECT", "L1 / R1 button" "LB / RB
 * button" with the B of "Back", "SELECT button" "BACK button", in capitals as SELECT is, with the A of "START", the C of "SELECT" and a K drawn in their style,, and the two analog sticks "Left
 * stick" and "Right stick", centered where the old words were. */
static const Patch controlPatches[] = {
    {49, 25, 6, 12, -1, -1},     {49, 25, 6, 12, 76, 159},    {75, 25, 6, 12, -1, -1},     {75, 25, 6, 12, 76, 159},
    {50, 67, 3, 12, -1, -1},     {49, 67, 7, 12, 445, 412},   {76, 67, 3, 12, -1, -1},     {75, 67, 7, 12, 445, 412},
    {39, 159, 83, 12, -1, -1},   {44, 159, 7, 12, 445, 412},  {52, 159, 8, 12, 232, 225},  {60, 159, 8, 12, 68, 159},
    {68, 159, 8, 12, PATCH_CAPITAL_K, 0}, {81, 159, 35, 12, 87, 159}, {36, 205, 94, 13, -1, -1},
    {55, 205, 22, 13, 36, 205},  {83, 205, 26, 13, 104, 205}, {375, 205, 101, 13, -1, -1}, {395, 205, 29, 13, 375, 205},
    {430, 205, 26, 13, 450, 205},
};

/* The controller of the controller screen (ctrl_pic.xtx), whose face buttons are round buttons
 * with colored symbols. */
static const Family padFamilies[] = {
    {{333, 219, SAME}, {314, 199, SAME}, {314, 238, SAME}},
};
static const Cell padCells[] = {
    {314, 199, 16, 20, STYLE_DISC, X2_SYMBOL_TRIANGLE, 1, 0, 0, 0, 0x28C},
    {298, 219, 16, 19, STYLE_DISC, X2_SYMBOL_SQUARE, 1, 0, 0, 0, 0x28C},
    {333, 219, 14, 19, STYLE_DISC, X2_SYMBOL_CIRCLE, 1, 0, 0, 0, 0x28C},
    {314, 238, 17, 18, STYLE_DISC, X2_SYMBOL_CROSS, 1, 0, 0, 0, 0x28C},
};

/* The white buttons and plates of the controller screen (ctrl01.xtx): the symbols and digits are
 * cut out of them. */
static const Cell controlCells[] = {
    {190, 992, 20, 18, STYLE_CUT, X2_SYMBOL_TRIANGLE, 0, OWN, 0, 0, SAME},
    {210, 992, 20, 18, STYLE_CUT, X2_SYMBOL_CIRCLE, 0, OWN, 0, 0, SAME},
    {230, 992, 20, 18, STYLE_CUT, X2_SYMBOL_CROSS, 0, OWN, 0, 0, SAME},
    {250, 992, 20, 18, STYLE_CUT, X2_SYMBOL_SQUARE, 0, OWN, 0, 0, SAME},
    {19, 998, 8, 11, STYLE_PLATE, 'b', 3, OWN, 27, 0, SAME},
    {56, 998, 10, 11, STYLE_PLATE, 't', 3, OWN, 66, 0, SAME},
    {96, 998, 9, 11, STYLE_PLATE, 'b', 3, OWN, 105, 0, SAME},
    {134, 998, 9, 11, STYLE_PLATE, 't', 3, OWN, 143, 0, SAME},
};

#define COUNT(table) ((int)(sizeof(table) / sizeof((table)[0])))

static const Sheet sheets[] = {
    {"yamamoto\\stat\\stat.xtx", 0x0, 16, 0x13, statCells, COUNT(statCells), statFamilies, 0, 0},
    {"omiya\\botan.xtx", 0x0, 16, 0x13, botanCells, COUNT(botanCells), botanFamilies, 0, 0},
    {"yosikawa\\font.xtx", 0x0, 8, 0x13, menuCells, COUNT(menuCells), menuFamilies, 0, 0},
    {"yosikawa\\ctrl01.xtx", 0x0, 8, 0x14, controlCells, COUNT(controlCells), 0, controlPatches,
     COUNT(controlPatches)},
    {"yosikawa\\ctrl_pic.xtx", 0x0, 8, 0x13, padCells, COUNT(padCells), padFamilies, 0, 0},
};

static const Sheet *sheet_find(const char *path, unsigned int base_block, unsigned int buffer_width,
                               unsigned int pixel_format, int *path_matched) {
    int i;
    int matched = 0;
    if (path_matched)
        *path_matched = 0;
    if (!path)
        return 0;
    for (i = 0; i < COUNT(sheets); i++) {
        if (strcmp(sheets[i].path, path) == 0) {
            matched = 1;
            if (sheets[i].base_block == base_block && sheets[i].buffer_width == buffer_width &&
                sheets[i].pixel_format == pixel_format) {
                if (path_matched)
                    *path_matched = 1;
                return &sheets[i];
            }
        }
    }
    if (path_matched)
        *path_matched = matched;
    return 0;
}

static int cell_drawn_with(const Cell *cell, unsigned int palette_block) {
    return cell->palette == SAME || cell->palette == palette_block;
}

/* ---- Painting ---- */

typedef struct Image {
    unsigned char *rgba;
    int width, height;
} Image;

typedef struct Color {
    int r, g, b, a;
} Color;

static Color pixel(const Image *image, int x, int y) {
    Color c = {0, 0, 0, 0};
    if (x >= 0 && y >= 0 && x < image->width && y < image->height) {
        const unsigned char *p = image->rgba + ((size_t)y * image->width + x) * 4;
        c.r = p[0];
        c.g = p[1];
        c.b = p[2];
        c.a = p[3];
    }
    return c;
}

static void put(Image *image, int x, int y, Color c) {
    if (x >= 0 && y >= 0 && x < image->width && y < image->height) {
        unsigned char *p = image->rgba + ((size_t)y * image->width + x) * 4;
        p[0] = (unsigned char)c.r;
        p[1] = (unsigned char)c.g;
        p[2] = (unsigned char)c.b;
        p[3] = (unsigned char)c.a;
    }
}

static int iabs(int v) {
    return v < 0 ? -v : v;
}

static int distance(Color a, Color b) {
    return iabs(a.r - b.r) + iabs(a.g - b.g) + iabs(a.b - b.b) + iabs(a.a - b.a);
}

/* Luminance on the scale of the channels, times ten. */
static int luma(Color c) {
    return c.r * 3 + c.g * 6 + c.b;
}

/* How far the hue of c lies from that of the background: the distance of the two colors with
 * their grey taken away. */
static int hue_distance(Color c, Color background) {
    int grey = (c.r + c.g + c.b) / 3, grey_background = (background.r + background.g + background.b) / 3;
    return iabs((c.r - grey) - (background.r - grey_background)) +
           iabs((c.g - grey) - (background.g - grey_background)) +
           iabs((c.b - grey) - (background.b - grey_background));
}

#define CELL_MAX 32

/* The pixels of a symbol in a cell: mark[row][column] is set for each, and background[row][column]
 * holds what the cell shows without the symbol. */
typedef struct Found {
    int x, y, w, h;
    unsigned char mark[CELL_MAX][CELL_MAX];
    Color background[CELL_MAX][CELL_MAX];
    int left, top, right, bottom; /* the box of the marked pixels, inclusive */
    int count;
} Found;

/* The color of the rows of a tile or a plate: tiles are read beside the frame, plates at a column. */
static Color row_color(const Image *image, const Cell *cell, int y) {
    return pixel(image, cell->style == STYLE_PLATE ? cell->aux_x : cell->x + 1, y);
}

/* Leaves marked only the symbol of a round button: the light and the shade on the rim of the
 * button differ in hue from its face as the symbol does, in small groups of pixels apart from
 * it. A group stays when it has at least a quarter of the pixels of the largest. */
static void keep_symbol(Found *found) {
    static const int around[8][2] = {{-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}};
    unsigned char group[CELL_MAX][CELL_MAX];
    int sizes[CELL_MAX * CELL_MAX + 1];
    int stack[CELL_MAX * CELL_MAX];
    int groups = 0, largest = 0, row, column;

    memset(group, 0, sizeof(group));
    for (row = 0; row < found->h; row++)
        for (column = 0; column < found->w; column++) {
            int top = 0;
            if (!found->mark[row][column] || group[row][column] || groups == 255)
                continue;
            groups++;
            sizes[groups] = 0;
            group[row][column] = (unsigned char)groups;
            stack[top++] = row * CELL_MAX + column;
            while (top > 0) {
                const int at = stack[--top];
                int i;
                sizes[groups]++;
                for (i = 0; i < 8; i++) {
                    const int r = at / CELL_MAX + around[i][1], c = at % CELL_MAX + around[i][0];
                    if (r < 0 || c < 0 || r >= found->h || c >= found->w || !found->mark[r][c] || group[r][c])
                        continue;
                    group[r][c] = (unsigned char)groups;
                    stack[top++] = r * CELL_MAX + c;
                }
            }
            largest = sizes[groups] > largest ? sizes[groups] : largest;
        }
    for (row = 0; row < found->h; row++)
        for (column = 0; column < found->w; column++)
            if (found->mark[row][column] && sizes[group[row][column]] * 4 < largest)
                found->mark[row][column] = 0;
}

/* The color of a round button: the mean of the opaque pixels on the edge of its cell. */
static Color disc_color(const Found *found) {
    Color sum = {0, 0, 0, 0};
    int row, column, count = 0;

    for (row = 0; row < found->h; row++)
        for (column = 0; column < found->w; column++) {
            Color c = found->background[row][column];
            if ((row == 0 || column == 0 || row == found->h - 1 || column == found->w - 1) && c.a != 0) {
                sum.r += c.r;
                sum.g += c.g;
                sum.b += c.b;
                sum.a += c.a;
                count++;
            }
        }
    if (count) {
        sum.r /= count;
        sum.g /= count;
        sum.b /= count;
        sum.a /= count;
    }
    return sum;
}

static void find_symbol(const Image *image, const Cell *cell, Found *found) {
    int row, column;

    memset(found, 0, sizeof(*found));
    found->x = cell->x;
    found->y = cell->y;
    found->w = cell->w < CELL_MAX ? cell->w : CELL_MAX;
    found->h = cell->h < CELL_MAX ? cell->h : CELL_MAX;
    for (row = 0; row < found->h; row++)
        for (column = 0; column < found->w; column++)
            found->background[row][column] = pixel(image, cell->x + column, cell->y + row);
    switch (cell->style) {
    case STYLE_TILE:
    case STYLE_PLATE: {
        /* A tile keeps its frame: two rows at the top, three at the bottom and a column on
         * each side. */
        int first = cell->style == STYLE_TILE ? 2 : 0, last = cell->style == STYLE_TILE ? found->h - 4 : found->h - 1;
        int left = cell->style == STYLE_TILE ? 1 : 0, right = cell->style == STYLE_TILE ? found->w - 2 : found->w - 1;
        for (row = first; row <= last; row++) {
            Color background = row_color(image, cell, cell->y + row);
            for (column = left; column <= right; column++) {
                if (distance(found->background[row][column], background) > 30) {
                    found->mark[row][column] = 1;
                    found->background[row][column] = background;
                }
            }
        }
        break;
    }
    case STYLE_DISC: {
        /* The symbol is what differs in hue from the button, and the pixels beside it that its
         * color tints. */
        Color button = disc_color(found);
        for (row = 0; row < found->h; row++)
            for (column = 0; column < found->w; column++) {
                Color c = found->background[row][column];
                if (c.a != 0 && hue_distance(c, button) > 24)
                    found->mark[row][column] = 1;
            }
        keep_symbol(found);
        for (row = 0; row < found->h; row++)
            for (column = 0; column < found->w; column++) {
                Color c = found->background[row][column];
                if (!found->mark[row][column] && c.a != 0 && hue_distance(c, button) > 10 &&
                    ((column > 0 && found->mark[row][column - 1] == 1) ||
                     (column + 1 < found->w && found->mark[row][column + 1] == 1) ||
                     (row > 0 && found->mark[row - 1][column] == 1) ||
                     (row + 1 < found->h && found->mark[row + 1][column] == 1)))
                    found->mark[row][column] = 2;
            }
        /* The button again: each marked pixel mixes the nearest unmarked pixels on its left and
         * right in the row. */
        for (row = 0; row < found->h; row++)
            for (column = 0; column < found->w; column++) {
                int left = column, right = column;
                Color a, b, mixed;
                if (!found->mark[row][column])
                    continue;
                while (left >= 0 && found->mark[row][left])
                    left--;
                while (right < found->w && found->mark[row][right])
                    right++;
                a = left >= 0 ? pixel(image, cell->x + left, cell->y + row)
                              : pixel(image, cell->x + right, cell->y + row);
                b = right < found->w ? pixel(image, cell->x + right, cell->y + row) : a;
                if (left < 0)
                    left = column - 1;
                if (right >= found->w)
                    right = column + 1;
                mixed.r = a.r + (b.r - a.r) * (column - left) / (right - left);
                mixed.g = a.g + (b.g - a.g) * (column - left) / (right - left);
                mixed.b = a.b + (b.b - a.b) * (column - left) / (right - left);
                mixed.a = a.a + (b.a - a.a) * (column - left) / (right - left);
                found->background[row][column] = mixed;
            }
        break;
    }
    case STYLE_CUT:
        /* The holes inside the button: the transparent pixels of a row between its first and
         * its last opaque pixel. */
        for (row = 0; row < found->h; row++) {
            int first = -1, last = -1;
            for (column = 0; column < found->w; column++)
                if (found->background[row][column].a != 0) {
                    if (first < 0)
                        first = column;
                    last = column;
                }
            for (column = first + 1; first >= 0 && column < last; column++)
                if (found->background[row][column].a == 0) {
                    found->mark[row][column] = 1;
                    found->background[row][column] = pixel(image, cell->x + first, cell->y + row);
                }
        }
        break;
    }
    found->left = found->w;
    found->top = found->h;
    found->right = found->bottom = -1;
    for (row = 0; row < found->h; row++)
        for (column = 0; column < found->w; column++)
            if (found->mark[row][column]) {
                found->count++;
                /* The box of a round button's symbol leaves out the pixels it only tints. */
                if (cell->style == STYLE_DISC && found->mark[row][column] != 1)
                    continue;
                if (column < found->left)
                    found->left = column;
                if (column > found->right)
                    found->right = column;
                if (row < found->top)
                    found->top = row;
                if (row > found->bottom)
                    found->bottom = row;
            }
}

#define RAMP_MAX 11

/* The colors of a symbol: its stroke row by row from top to bottom, spread over rows rows, and
 * its outline, the darkest of its pixels. */
typedef struct Ramp {
    Color row[RAMP_MAX];
    Color outline;
    int valid;
} Ramp;

static void ramp_of(const Image *image, const Found *found, int rows, Ramp *ramp) {
    int lumas[CELL_MAX * CELL_MAX];
    int count = 0, cut, row, column, i;
    Color best[CELL_MAX];
    int has[CELL_MAX];
    int first = -1, last = -1;
    Color raw[RAMP_MAX];

    memset(ramp, 0, sizeof(*ramp));
    if (found->count == 0 || rows <= 0 || rows > RAMP_MAX)
        return;
    for (row = 0; row < found->h; row++)
        for (column = 0; column < found->w; column++)
            if (found->mark[row][column] == 1)
                lumas[count++] = luma(pixel(image, found->x + column, found->y + row));
    if (count == 0)
        return;
    /* The outline and the darker edge pixels are the darker two fifths. */
    for (i = 1; i < count; i++) {
        int value = lumas[i], j = i;
        while (j > 0 && lumas[j - 1] > value) {
            lumas[j] = lumas[j - 1];
            j--;
        }
        lumas[j] = value;
    }
    cut = lumas[count * 2 / 5];
    ramp->outline.r = ramp->outline.g = ramp->outline.b = 255;
    ramp->outline.a = 0;
    for (row = 0; row < found->h; row++) {
        int score = -1;
        has[row] = 0;
        for (column = 0; column < found->w; column++) {
            Color c;
            if (found->mark[row][column] != 1)
                continue;
            c = pixel(image, found->x + column, found->y + row);
            if (luma(c) < luma(ramp->outline) || ramp->outline.a == 0)
                ramp->outline = c;
            /* The stroke: the most colored of the lighter pixels against the background. */
            if (luma(c) >= cut && hue_distance(c, found->background[row][column]) * 40 + luma(c) > score) {
                score = hue_distance(c, found->background[row][column]) * 40 + luma(c);
                best[row] = c;
                has[row] = 1;
            }
        }
        if (has[row]) {
            if (first < 0)
                first = row;
            last = row;
        }
    }
    if (first < 0)
        return;
    for (i = 0; i < rows; i++) {
        int wanted = rows > 1 ? first * 100 + (last - first) * 100 * i / (rows - 1) : first * 100;
        int nearest = first;
        for (row = first; row <= last; row++)
            if (has[row] && iabs(row * 100 - wanted) < iabs(nearest * 100 - wanted))
                nearest = row;
        raw[i] = best[nearest];
    }
    /* Smoothed over three rows. */
    for (i = 0; i < rows; i++) {
        int from = i > 0 ? i - 1 : i, to = i + 1 < rows ? i + 1 : i, k;
        Color sum = {0, 0, 0, 0};
        for (k = from; k <= to; k++) {
            sum.r += raw[k].r;
            sum.g += raw[k].g;
            sum.b += raw[k].b;
            sum.a += raw[k].a;
        }
        ramp->row[i].r = sum.r / (to - from + 1);
        ramp->row[i].g = sum.g / (to - from + 1);
        ramp->row[i].b = sum.b / (to - from + 1);
        ramp->row[i].a = sum.a / (to - from + 1);
    }
    ramp->valid = 1;
}

/* The ramp of a source cell, in the picture painted or in another palette of its window. */
static void source_ramp(const Image *original, const Cell *cell, const Source *source, unsigned int palette_block,
                        X2SymbolsSource source_pixels, void *source_context, int rows, Ramp *ramp) {
    Cell at = *cell;
    Image other = {0, 0, 0};
    const Image *from = original;
    Found *found = malloc(sizeof(*found));

    memset(ramp, 0, sizeof(*ramp));
    if (!found)
        return;
    at.x = source->x;
    at.y = source->y;
    if (source->palette != SAME && source->palette != palette_block) {
        if (!source_pixels ||
            !(other.rgba = source_pixels(source_context, source->palette, &other.width, &other.height))) {
            free(found);
            return;
        }
        from = &other;
    }
    find_symbol(from, &at, found);
    ramp_of(from, found, rows, ramp);
    free(other.rgba);
    free(found);
}

static void letter_draw(Image *image, int x0, int y0, const Letter *letter, const Ramp *ramp, int outline) {
    int rows = letter_height(letter), row, column;

    if (outline) {
        for (row = -1; row <= rows; row++)
            for (column = -1; column <= (int)strlen(letter->rows[0]); column++) {
                int dy, dx, near = 0;
                if (row >= 0 && row < rows && column >= 0 && letter->rows[row][column] == '#')
                    continue;
                for (dy = -1; dy <= 1; dy++)
                    for (dx = -1; dx <= 1; dx++) {
                        int r = row + dy, c = column + dx;
                        if (r >= 0 && r < rows && c >= 0 && c < (int)strlen(letter->rows[r]) &&
                            letter->rows[r][c] == '#')
                            near = 1;
                    }
                if (near) {
                    Color c = ramp->outline;
                    c.a = pixel(image, x0 + column, y0 + row).a;
                    put(image, x0 + column, y0 + row, c);
                }
            }
    }
    for (row = 0; row < rows; row++)
        for (column = 0; letter->rows[row][column]; column++)
            if (letter->rows[row][column] == '#')
                put(image, x0 + column, y0 + row, ramp->row[row]);
}

static int letter_width(const Letter *letter) {
    return (int)strlen(letter->rows[0]);
}

/* Y: the circle's red and the triangle's green together. */
static void ramp_yellow(const Ramp *red, const Ramp *green, int rows, Ramp *yellow) {
    int i;
    *yellow = *red;
    for (i = 0; i < rows; i++) {
        yellow->row[i].r = red->row[i].r > green->row[i].r ? red->row[i].r : green->row[i].r;
        yellow->row[i].g = red->row[i].g > green->row[i].g ? red->row[i].g : green->row[i].g;
        yellow->row[i].b = red->row[i].b < green->row[i].b ? red->row[i].b : green->row[i].b;
    }
    yellow->valid = red->valid && green->valid;
}

/* Paints one cell of image. The symbols and the colors are read from original, the picture as it
 * was before any cell was painted. */
static int paint_cell(Image *image, const Image *original, const Sheet *sheet, const Cell *cell,
                      unsigned int palette_block, X2SymbolsSource source_pixels, void *source_context) {
    Found *found = malloc(sizeof(*found));
    const int effective = cell->style == STYLE_PLATE ? cell->mark : swap_face(cell->mark);
    char name = cell->style == STYLE_PLATE ? cell->mark : face_letter(effective);
    const Letter *letter = letter_find(name, cell->weight);
    int rows, row, column, x0, y0;
    Ramp ramp;

    if (!found || !letter) {
        free(found);
        return 0;
    }
    rows = letter_height(letter);
    find_symbol(original, cell, found);
    if (found->count == 0) {
        free(found);
        return 0;
    }
    if (cell->family == OWN || !sheet->families) {
        ramp_of(original, found, rows, &ramp);
    } else {
        const Family *family = &sheet->families[(int)cell->family];
        Ramp red, green;
        switch (effective) {
        case X2_SYMBOL_CIRCLE:
            source_ramp(original, cell, &family->circle, palette_block, source_pixels, source_context, rows, &ramp);
            break;
        case X2_SYMBOL_CROSS:
            source_ramp(original, cell, &family->triangle, palette_block, source_pixels, source_context, rows, &ramp);
            break;
        case X2_SYMBOL_SQUARE:
            source_ramp(original, cell, &family->cross, palette_block, source_pixels, source_context, rows, &ramp);
            break;
        default:
            source_ramp(original, cell, &family->circle, palette_block, source_pixels, source_context, rows, &red);
            source_ramp(original, cell, &family->triangle, palette_block, source_pixels, source_context, rows, &green);
            ramp_yellow(&red, &green, rows, &ramp);
            break;
        }
    }
    if (!ramp.valid) {
        free(found);
        return 0;
    }
    for (row = 0; row < found->h; row++)
        for (column = 0; column < found->w; column++)
            if (found->mark[row][column])
                put(image, cell->x + column, cell->y + row, found->background[row][column]);
    if (cell->style == STYLE_PLATE) {
        /* The letter takes the digit's place from its left edge; a letter with an outline keeps
         * the outline where the digit's was. */
        int outline = ramp.outline.a != 0 && luma(ramp.outline) < luma(ramp.row[rows / 2]);
        x0 = cell->x + found->left + (outline ? 1 : 0);
        y0 = cell->y + found->top + (outline ? 1 : 0);
        letter_draw(image, x0, y0, letter, &ramp, outline);
    } else {
        int left = found->left, right = found->right, top = found->top, bottom = found->bottom;
        if (cell->style == STYLE_DISC) {
            /* On a round button the letter stands in the middle of the button itself: the symbols
             * differ in height and horizontal balance, and a letter set by the symbol it replaces
             * would sit off-center on the disc. */
            left = found->w;
            right = -1;
            top = found->h;
            bottom = -1;
            for (row = 0; row < found->h; row++)
                for (column = 0; column < found->w; column++)
                    if (found->background[row][column].a != 0) {
                        left = column < left ? column : left;
                        right = column > right ? column : right;
                        top = row < top ? row : top;
                        bottom = row > bottom ? row : bottom;
                    }
        }
        x0 = cell->x + (left + right + 1 - letter_width(letter)) / 2;
        y0 = cell->y + (top + bottom + 1 - rows) / 2;
        if (cell->style == STYLE_CUT) {
            /* Cut out like the symbol was. */
            Ramp hole = ramp;
            Color clear = {0, 0, 0, 0};
            int i;
            for (i = 0; i < rows; i++)
                hole.row[i] = clear;
            letter_draw(image, x0, y0, letter, &hole, 0);
        } else {
            letter_draw(image, x0, y0, letter, &ramp, cell->style == STYLE_TILE);
        }
    }
    free(found);
    return 1;
}

/* Swaps a Circle or Cross cell with its peer in Original PS2 mode, preserving original artwork.
 * When both cells have matching dimensions, copies the peer cell's pixels directly (fetching the
 * peer's palette if different); when dimensions differ (as on ctrl_pic.xtx), composites the peer's
 * extracted symbol centered on this cell's disc. */
static int paint_swap_original_cell(Image *image, const Image *original, const Sheet *sheet, const Cell *cell,
                                    unsigned int palette_block, X2SymbolsSource source_pixels, void *source_context) {
    const Cell *peer = 0;
    const int wanted = cell->mark == X2_SYMBOL_CIRCLE ? X2_SYMBOL_CROSS : X2_SYMBOL_CIRCLE;
    Image other = {0, 0, 0};
    const Image *from = original;
    int i, row, column;

    if (cell->style == STYLE_PLATE || (cell->mark != X2_SYMBOL_CIRCLE && cell->mark != X2_SYMBOL_CROSS))
        return 0;
    for (i = 0; i < sheet->count; i++) {
        if (sheet->cells[i].style == cell->style && sheet->cells[i].family == cell->family &&
            sheet->cells[i].mark == wanted) {
            peer = &sheet->cells[i];
            break;
        }
    }
    if (!peer)
        return 0;
    if (peer->palette != SAME && palette_block != SAME && peer->palette != palette_block) {
        if (!source_pixels ||
            !(other.rgba = source_pixels(source_context, peer->palette, &other.width, &other.height)))
            return 0;
        from = &other;
    }
    if (cell->w == peer->w && cell->h == peer->h) {
        for (row = 0; row < cell->h; row++)
            for (column = 0; column < cell->w; column++)
                put(image, cell->x + column, cell->y + row, pixel(from, peer->x + column, peer->y + row));
        free(other.rgba);
        return 1;
    }
    {
        Found *dst_found = malloc(sizeof(*dst_found));
        Found *src_found = malloc(sizeof(*src_found));
        int dleft, dright, dtop, dbottom, dx, dy;

        if (!dst_found || !src_found) {
            free(dst_found);
            free(src_found);
            free(other.rgba);
            return 0;
        }
        find_symbol(original, cell, dst_found);
        find_symbol(from, peer, src_found);
        if (dst_found->count == 0 || src_found->count == 0) {
            free(dst_found);
            free(src_found);
            free(other.rgba);
            return 0;
        }
        dleft = dst_found->w;
        dright = -1;
        dtop = dst_found->h;
        dbottom = -1;
        for (row = 0; row < dst_found->h; row++)
            for (column = 0; column < dst_found->w; column++) {
                if (dst_found->mark[row][column])
                    put(image, cell->x + column, cell->y + row, dst_found->background[row][column]);
                if (dst_found->background[row][column].a != 0) {
                    if (column < dleft)
                        dleft = column;
                    if (column > dright)
                        dright = column;
                    if (row < dtop)
                        dtop = row;
                    if (row > dbottom)
                        dbottom = row;
                }
            }
        dx = (dleft + dright - src_found->left - src_found->right) / 2;
        dy = (dtop + dbottom - src_found->top - src_found->bottom) / 2;
        for (row = 0; row < src_found->h; row++)
            for (column = 0; column < src_found->w; column++) {
                if (src_found->mark[row][column] == 1) {
                    const int dr = row + dy, dc = column + dx;
                    if (dr >= 0 && dc >= 0 && dr < dst_found->h && dc < dst_found->w &&
                        dst_found->background[dr][dc].a != 0)
                        put(image, cell->x + dc, cell->y + dr, pixel(from, peer->x + column, peer->y + row));
                }
            }
        free(dst_found);
        free(src_found);
        free(other.rgba);
        return 1;
    }
}

int x2_symbols_paint(const char *path, unsigned int base_block, unsigned int buffer_width, unsigned int pixel_format,
                     unsigned int palette_block, unsigned char *rgba, int width, int height,
                     X2SymbolsSource source_pixels, void *source_context) {
    const Sheet *sheet = sheet_find(path, base_block, buffer_width, pixel_format, 0);
    const int swap_only = symbols_original_swap_only();
    size_t bytes = (size_t)width * (size_t)height * 4;
    Image image, original;
    int i, painted = 0;

    if (!sheet || !rgba || width <= 0 || height <= 0)
        return 0;
    image.rgba = rgba;
    image.width = original.width = width;
    image.height = original.height = height;
    original.rgba = malloc(bytes);
    if (!original.rgba)
        return 0;
    memcpy(original.rgba, rgba, bytes);
    for (i = 0; i < sheet->count; i++)
        if (palette_block == SAME || cell_drawn_with(&sheet->cells[i], palette_block))
            painted += swap_only
                           ? paint_swap_original_cell(&image, &original, sheet, &sheet->cells[i], palette_block,
                                                      source_pixels, source_context)
                           : paint_cell(&image, &original, sheet, &sheet->cells[i], palette_block, source_pixels,
                                        source_context);
    if (!swap_only && !x2_release_is_japanese()) {
        for (i = 0; i < sheet->patch_count; i++) {
            const Patch *patch = &sheet->patches[i];
            Color clear = {0, 0, 0, 0};
            int row, column;
            for (row = 0; row < patch->h; row++)
                for (column = 0; column < patch->w; column++)
                    if (patch->from_x == PATCH_CAPITAL_K) {
                        Color white = {255, 255, 255, 255};
                        white.a = (capitalK[row][column] * 128 + 127) / 255;
                        if (row < 12 && column < 8 && white.a)
                            put(&image, patch->x + column, patch->y + row, white);
                    } else {
                        put(&image, patch->x + column, patch->y + row,
                            patch->from_x == PATCH_CLEAR
                                ? clear
                                : pixel(&original, patch->from_x + column, patch->from_y + row));
                    }
            painted++;
        }
    }
    free(original.rgba);
    return painted;
}

/* ---- The font ---- */

/* The circle glyph's ring with the letter in it, for each of the four glyphs. The letter is drawn
 * at full coverage. */
void x2_symbols_paint_font(unsigned char *coverage, int width, int height, const int cells[4][2], int cell_width,
                           int cell_height) {
    unsigned char ring[CELL_MAX * CELL_MAX];
    int button, row, column, left = cell_width, right = -1, top = cell_height, bottom = -1;
    const int cx = cells[X2_SYMBOL_CIRCLE][0], cy = cells[X2_SYMBOL_CIRCLE][1];

    if (!coverage || cell_width > CELL_MAX || cell_height > CELL_MAX)
        return;
    for (button = 0; button < 4; button++)
        if (cells[button][0] < 0 || cells[button][1] < 0 || cells[button][0] + cell_width > width ||
            cells[button][1] + cell_height > height)
            return;
    if (symbols_original_swap_only()) {
        unsigned char *circle = coverage + (size_t)cy * width + cx;
        unsigned char *cross = coverage + (size_t)cells[X2_SYMBOL_CROSS][1] * width + cells[X2_SYMBOL_CROSS][0];

        for (row = 0; row < cell_height; row++) {
            unsigned char tmp[CELL_MAX];
            memcpy(tmp, circle + (size_t)row * width, (size_t)cell_width);
            memcpy(circle + (size_t)row * width, cross + (size_t)row * width, (size_t)cell_width);
            memcpy(cross + (size_t)row * width, tmp, (size_t)cell_width);
        }
        return;
    }
    for (row = 0; row < cell_height; row++)
        for (column = 0; column < cell_width; column++) {
            unsigned char level = coverage[(size_t)(cy + row) * width + cx + column];
            ring[row * cell_width + column] = level;
            if (level) {
                if (column < left)
                    left = column;
                if (column > right)
                    right = column;
                if (row < top)
                    top = row;
                if (row > bottom)
                    bottom = row;
            }
        }
    if (right < 0)
        return;
    {
        const int ring_width = right - left + 1;
        const int use_even = (ring_width % 2) == 0 && ring_width >= 10;

        for (button = 0; button < 4; button++) {
            const char name = face_letter(swap_face(button));
            const Letter *letter = use_even ? even_letter_find(name) : letter_find(name, 0);
            int rows, x0, y0;
            unsigned char *cell = coverage + (size_t)cells[button][1] * width + cells[button][0];

            if (!letter)
                letter = letter_find(name, 0);
            rows = letter_height(letter);
            for (row = 0; row < cell_height; row++)
                memcpy(cell + (size_t)row * width, ring + row * cell_width, (size_t)cell_width);
            x0 = (left + right + 1 - letter_width(letter)) / 2;
            y0 = (top + bottom + 1 - rows) / 2;
            for (row = 0; row < rows; row++)
                for (column = 0; letter->rows[row][column]; column++)
                    if (letter->rows[row][column] == '#')
                        cell[(size_t)(y0 + row) * width + x0 + column] = 255;
        }
    }
}

/* The glyph cells of the four symbols: the font module's layout puts glyph g of the font at
 * column g % 32 and row (g / 32) % 32 of sheet g / 1024, in cells of 20 x 24 texels. The glyphs
 * below 0x180 have a second copy 18 rows lower that the proportional text draws from. */
#define FONT_CELL_WIDTH 20
#define FONT_CELL_HEIGHT 24
#define FONT_PROPORTIONAL_ROWS 18

extern unsigned short x2_xglFontGetGlyphIndex(unsigned char high, unsigned char low);

static void font_cell(int button, int *sheet, int *x, int *y) {
    /* The EUC codes of the circle, the cross, the square and the triangle. */
    static const unsigned char codes[4][2] = {{0xA1, 0xFB}, {0xA1, 0xDF}, {0xA2, 0xA2}, {0xA2, 0xA4}};
    int glyph = x2_xglFontGetGlyphIndex(codes[button][0], codes[button][1]);

    *sheet = (glyph >> 10) & 1;
    *x = (glyph & 31) * FONT_CELL_WIDTH;
    *y = ((glyph >> 5) & 31) * FONT_CELL_HEIGHT;
}

int x2_symbols_font_glyph(int sheet, int u, int v) {
    int button, column = u / FONT_CELL_WIDTH, row = v / FONT_CELL_HEIGHT;

    if (row >= FONT_PROPORTIONAL_ROWS)
        row -= FONT_PROPORTIONAL_ROWS;
    for (button = 0; button < 4; button++) {
        int s, x, y;
        font_cell(button, &s, &x, &y);
        if (s == sheet && x == column * FONT_CELL_WIDTH && y == row * FONT_CELL_HEIGHT)
            return button;
    }
    return -1;
}

void x2_symbols_font_color(int button, unsigned char rgb[3]) {
    /* The colors the texts give the symbols: the circle red, the cross blue, the triangle green. */
    if (symbols_original_swap_only()) {
        if (button == X2_SYMBOL_CIRCLE && rgb[0] == 0x80 && rgb[1] == 0x20 && rgb[2] == 0x20) {
            rgb[0] = 0x20;
            rgb[2] = 0x80;
        } else if (button == X2_SYMBOL_CROSS && rgb[0] == 0x20 && rgb[1] == 0x20 && rgb[2] == 0x80) {
            rgb[0] = 0x80;
            rgb[2] = 0x20;
        }
        return;
    }
    if (symbols_swap()) {
        if (button == X2_SYMBOL_CIRCLE && rgb[0] == 0x80 && rgb[1] == 0x20 && rgb[2] == 0x20) {
            rgb[0] = 0x20;
            rgb[1] = 0x80;
        } else if (button == X2_SYMBOL_CROSS && rgb[0] == 0x20 && rgb[1] == 0x20 && rgb[2] == 0x80) {
            rgb[0] = 0x80;
            rgb[2] = 0x20;
        } else if (button == X2_SYMBOL_TRIANGLE && rgb[0] == 0x20 && rgb[1] == 0x80 && rgb[2] == 0x20) {
            rgb[0] = 0x80;
        }
        return;
    }
    if (button == X2_SYMBOL_CROSS && rgb[0] == 0x20 && rgb[1] == 0x20 && rgb[2] == 0x80) {
        rgb[1] = 0x80;
        rgb[2] = 0x20;
    } else if (button == X2_SYMBOL_TRIANGLE && rgb[0] == 0x20 && rgb[1] == 0x80 && rgb[2] == 0x20) {
        rgb[0] = 0x80;
    }
}

int x2_symbols_font_names_button(const unsigned char rgb[3]) {
    return rgb[0] != rgb[1] || rgb[1] != rgb[2];
}

#define FONT_SHEETS 2

static struct {
    const unsigned char *coverage[FONT_SHEETS]; /* the sheet the image was made from */
    ZrContext *context;
    ZrImage *image[SYMBOL_MODES][FONT_SHEETS];
} fontCopy;

static ZrContext *render_context(void) {
    const ZGameRunArgs *session = x2_frame_session();
    return session ? session->render : 0;
}

static void font_forget(void) {
    int s, i;
    for (s = 0; s < SYMBOL_MODES; s++)
        for (i = 0; i < FONT_SHEETS; i++) {
            if (fontCopy.image[s][i] && fontCopy.context == render_context())
                zr_image_destroy(fontCopy.image[s][i]);
            fontCopy.image[s][i] = 0;
        }
    for (i = 0; i < FONT_SHEETS; i++)
        fontCopy.coverage[i] = 0;
    fontCopy.context = 0;
}

static void font_cell_columns(const unsigned char *coverage, int width, int height, int x, int y, int cell_width,
                              int cell_height, int *left, int *right) {
    int row, column;

    *left = cell_width;
    *right = -1;
    if (x < 0 || y < 0 || x + cell_width > width || y + cell_height > height)
        return;
    for (row = 0; row < cell_height; row++)
        for (column = 0; column < cell_width; column++)
            if (coverage[(size_t)(y + row) * width + x + column]) {
                *left = column < *left ? column : *left;
                *right = column > *right ? column : *right;
            }
}

static void font_cell_shift(unsigned char *coverage, int width, int height, int x, int y, int cell_width,
                            int cell_height, int shift) {
    int row, column;

    if (shift == 0 || x < 0 || y < 0 || x + cell_width > width || y + cell_height > height || cell_width > CELL_MAX)
        return;
    for (row = 0; row < cell_height; row++) {
        unsigned char line[CELL_MAX];
        unsigned char *dst = coverage + (size_t)(y + row) * width + x;

        memcpy(line, dst, (size_t)cell_width);
        for (column = 0; column < cell_width; column++) {
            const int from = column - shift;
            dst[column] = from >= 0 && from < cell_width ? line[from] : 0;
        }
    }
}

ZrImage *x2_symbols_font_image(int sheet) {
    ZrContext *context = render_context();
    const unsigned char *coverage = x2_font_twin_coverage(sheet);
    const int mode = x2_symbols_xbox();
    const int slot = mode > 0 ? mode - 1 : 0;
    const int swap_only = symbols_original_swap_only();
    int width, height, cells[4][2], button, s;
    unsigned char *copy, *rgba;
    size_t count, i;

    if (!context || !coverage || sheet < 0 || sheet >= FONT_SHEETS)
        return 0;
    if (fontCopy.context != context)
        font_forget();
    if (fontCopy.coverage[sheet] != coverage) {
        for (s = 0; s < SYMBOL_MODES; s++) {
            if (fontCopy.image[s][sheet] && fontCopy.context == context)
                zr_image_destroy(fontCopy.image[s][sheet]);
            fontCopy.image[s][sheet] = 0;
        }
        fontCopy.coverage[sheet] = coverage;
    }
    if (fontCopy.image[slot][sheet])
        return fontCopy.image[slot][sheet];
    x2_font_twin_sheets(&width, &height);
    count = (size_t)width * (size_t)height;
    copy = malloc(count);
    rgba = malloc(count * 4);
    if (!copy || !rgba) {
        free(copy);
        free(rgba);
        return 0;
    }
    memcpy(copy, coverage, count);
    for (button = 0; button < 4; button++) {
        int glyph_sheet;
        font_cell(button, &glyph_sheet, &cells[button][0], &cells[button][1]);
        if (glyph_sheet != sheet)
            cells[button][0] = -1;
    }
    if (cells[0][0] >= 0 && cells[1][0] >= 0 && cells[2][0] >= 0 && cells[3][0] >= 0) {
        int prop_left[4], prop_right[4];
        x2_symbols_paint_font(copy, width, height, (const int(*)[2])cells, FONT_CELL_WIDTH - 1, FONT_CELL_HEIGHT);
        for (button = 0; button < 4; button++) {
            cells[button][1] += FONT_PROPORTIONAL_ROWS * FONT_CELL_HEIGHT;
            font_cell_columns(copy, width, height, cells[button][0], cells[button][1], FONT_CELL_WIDTH - 1,
                              FONT_CELL_HEIGHT, &prop_left[button], &prop_right[button]);
        }
        x2_symbols_paint_font(copy, width, height, (const int(*)[2])cells, FONT_CELL_WIDTH - 1, FONT_CELL_HEIGHT);
        if (swap_only) {
            /* Keep swapped Circle and Cross centered within each cell's original proportional span. */
            if (prop_right[X2_SYMBOL_CIRCLE] >= 0 && prop_right[X2_SYMBOL_CROSS] >= 0) {
                const int shift = (prop_left[X2_SYMBOL_CIRCLE] + prop_right[X2_SYMBOL_CIRCLE] -
                                   prop_left[X2_SYMBOL_CROSS] - prop_right[X2_SYMBOL_CROSS]) /
                                  2;
                font_cell_shift(copy, width, height, cells[X2_SYMBOL_CIRCLE][0], cells[X2_SYMBOL_CIRCLE][1],
                                FONT_CELL_WIDTH - 1, FONT_CELL_HEIGHT, shift);
                font_cell_shift(copy, width, height, cells[X2_SYMBOL_CROSS][0], cells[X2_SYMBOL_CROSS][1],
                                FONT_CELL_WIDTH - 1, FONT_CELL_HEIGHT, -shift);
            }
        } else if (prop_right[X2_SYMBOL_CIRCLE] >= 0) {
            /* In the proportional copy, the ring stands where the circle does; a symbol that sits
             * further left or right in its cell has its ring moved under its own middle. */
            for (button = 0; button < 4; button++) {
                const int shift = prop_right[button] < 0
                                      ? 0
                                      : (prop_left[button] + prop_right[button] - prop_left[X2_SYMBOL_CIRCLE] -
                                         prop_right[X2_SYMBOL_CIRCLE]) /
                                            2;
                font_cell_shift(copy, width, height, cells[button][0], cells[button][1], FONT_CELL_WIDTH - 1,
                                FONT_CELL_HEIGHT, shift);
            }
        }
    }
    /* As the font module makes its sheets: grey of the level, opaque unless the level is 0. */
    for (i = 0; i < count; i++) {
        rgba[i * 4 + 0] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = copy[i];
        rgba[i * 4 + 3] = copy[i] ? X2_FONT_OPAQUE_ALPHA : 0;
    }
    fontCopy.image[slot][sheet] = zr_image_create(context, width, height);
    fontCopy.context = context;
    if (fontCopy.image[slot][sheet]) {
        char path[96];
        ZrTwinImage twin;
        snprintf(path, sizeof(path), "%s%s", x2_font_twin_path() ? x2_font_twin_path() : "", mode_suffix[slot]);
        twin.path = path;
        twin.index = sheet;
        twin.window = "font sheet";
        zr_image_update_twin(fontCopy.image[slot][sheet], rgba, &twin);
    }
    free(copy);
    free(rgba);
    return fontCopy.image[slot][sheet];
}

/* ---- The pictures of the texture sets ---- */

#define NOTED_MAX 48
#define IMAGE_CACHE_SLOTS 256
#define IMAGE_CACHE_MASK (IMAGE_CACHE_SLOTS - 1)
#define IMAGE_CACHE_MAX_LOAD 192

typedef struct Noted {
    const ZrImage *image; /* the original picture */
    ZgsTextureSet *set;
    const Sheet *sheet;
    int match_palette;
    unsigned int palette_block;
    ZrContext *context;
    ZrImage *copy[SYMBOL_MODES]; /* made at the first sprite that needs each mode */
    int failed[SYMBOL_MODES];
} Noted;

typedef struct ImageCacheSlot {
    const ZrImage *image; /* null: empty */
    int noted_index;      /* >= 0: index into noted[]; -1: known non-symbol image */
} ImageCacheSlot;

static Noted noted[NOTED_MAX];
static int notedCount;
static ImageCacheSlot imageCache[IMAGE_CACHE_SLOTS];
static int imageCacheCount;
static const ZgsTextureSet *lastNonSymbolSet;

static size_t image_hash(const ZrImage *image) {
    uint64_t x = (uint64_t)(uintptr_t)image;
    x >>= 4;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (size_t)x & IMAGE_CACHE_MASK;
}

static void image_cache_insert_raw(const ZrImage *image, int noted_index) {
    size_t pos = image_hash(image);
    for (;;) {
        if (!imageCache[pos].image) {
            imageCache[pos].image = image;
            imageCache[pos].noted_index = noted_index;
            imageCacheCount++;
            return;
        }
        if (imageCache[pos].image == image) {
            imageCache[pos].noted_index = noted_index;
            return;
        }
        pos = (pos + 1) & IMAGE_CACHE_MASK;
    }
}

static void image_cache_rebuild(void) {
    int i;
    memset(imageCache, 0, sizeof(imageCache));
    imageCacheCount = 0;
    lastNonSymbolSet = 0;
    for (i = 0; i < notedCount; i++)
        image_cache_insert_raw(noted[i].image, i);
}

static void image_cache_insert(const ZrImage *image, int noted_index) {
    if (imageCacheCount >= IMAGE_CACHE_MAX_LOAD)
        image_cache_rebuild();
    image_cache_insert_raw(image, noted_index);
}

static ZrContext *picturesContext;

static const ImageCacheSlot *image_cache_find(const ZrImage *image) {
    size_t pos = image_hash(image);
    for (;;) {
        if (!imageCache[pos].image)
            return 0;
        if (imageCache[pos].image == image)
            return &imageCache[pos];
        pos = (pos + 1) & IMAGE_CACHE_MASK;
    }
}

void x2_symbols_note(const ZrImage *image, ZgsTextureSet *set, unsigned int base_block, unsigned int buffer_width,
                     unsigned int pixel_format, int match_palette, unsigned int palette_block) {
    const Sheet *sheet;
    int path_matched = 0;
    int i;

    if (!image || !set)
        return;
    if (render_context() != picturesContext)
        x2_symbols_forget_pictures();
    if (image_cache_find(image))
        return;
    if (set == lastNonSymbolSet) {
        image_cache_insert(image, -1);
        return;
    }
    sheet = sheet_find(zgs_texture_set_path(set), base_block, buffer_width, pixel_format, &path_matched);
    if (!sheet) {
        if (!path_matched)
            lastNonSymbolSet = set;
        image_cache_insert(image, -1);
        return;
    }
    if (notedCount == NOTED_MAX)
        return;
    if (!match_palette)
        palette_block = SAME;
    for (i = 0; i < sheet->count; i++)
        if (palette_block == SAME || cell_drawn_with(&sheet->cells[i], palette_block))
            break;
    if (i == sheet->count && (sheet->patch_count == 0 || x2_release_is_japanese())) {
        image_cache_insert(image, -1);
        return;
    }
    memset(&noted[notedCount], 0, sizeof(noted[0]));
    noted[notedCount].image = image;
    noted[notedCount].set = set;
    noted[notedCount].sheet = sheet;
    noted[notedCount].match_palette = match_palette;
    noted[notedCount].palette_block = palette_block;
    noted[notedCount].context = render_context();
    image_cache_insert(image, notedCount);
    notedCount++;
}

void x2_symbols_forget_set(const ZgsTextureSet *set) {
    ZrContext *current = render_context();
    int i, s, out = 0;

    if (!set)
        return;
    for (i = 0; i < notedCount; i++) {
        if (noted[i].set == set) {
            for (s = 0; s < SYMBOL_MODES; s++)
                if (noted[i].copy[s] && noted[i].context == current)
                    zr_image_destroy(noted[i].copy[s]);
        } else {
            if (out != i)
                noted[out] = noted[i];
            out++;
        }
    }
    notedCount = out;
    /* Rebuild the pointer cache so freed ZrImage addresses from set can never hit stale negatives. */
    image_cache_rebuild();
}

void x2_symbols_forget_pictures(void) {
    ZrContext *current = render_context();
    int i, s;
    for (i = 0; i < notedCount; i++)
        for (s = 0; s < SYMBOL_MODES; s++)
            if (noted[i].copy[s] && noted[i].context == current)
                zr_image_destroy(noted[i].copy[s]);
    notedCount = 0;
    picturesContext = current;
    image_cache_rebuild();
}

void x2_symbols_forget_font(void) {
    font_forget();
}

void x2_symbols_forget(void) {
    x2_symbols_forget_pictures();
    font_forget();
}

static unsigned char *other_palette(void *context, unsigned int palette_block, int *width, int *height) {
    const Noted *entry = context;
    const Sheet *sheet = entry->sheet;
    return zgs_texture_set_pixels(entry->set, sheet->base_block, sheet->buffer_width, sheet->pixel_format, 1,
                                  palette_block, 0, width, height);
}

static ZrImage *make_copy(Noted *entry, int slot) {
    const Sheet *sheet = entry->sheet;
    int index = 0, width = 0, height = 0;
    unsigned char *rgba =
        zgs_texture_set_pixels(entry->set, sheet->base_block, sheet->buffer_width, sheet->pixel_format,
                               entry->match_palette, entry->palette_block, &index, &width, &height);
    char path[96], window[96];
    ZrTwinImage twin;

    if (!rgba)
        return 0;
    x2_symbols_paint(sheet->path, sheet->base_block, sheet->buffer_width, sheet->pixel_format, entry->palette_block,
                     rgba, width, height, other_palette, entry);
    entry->copy[slot] = zr_image_create(entry->context, width, height);
    if (entry->copy[slot]) {
        snprintf(path, sizeof(path), "%s%s", sheet->path, mode_suffix[slot]);
        snprintf(window, sizeof(window), "base 0x%X width %u format 0x%02X palette 0x%X", sheet->base_block,
                 sheet->buffer_width, sheet->pixel_format, entry->palette_block);
        twin.path = path;
        twin.index = index;
        twin.window = window;
        zr_image_update_twin(entry->copy[slot], rgba, &twin);
    }
    free(rgba);
    return entry->copy[slot];
}

/* The hue of a color moved to that of an Xbox button, with its saturation and value kept: the
 * controller screen tints its white buttons with the console's colors. hue in degrees. */
static uint32_t tint_to_hue(uint32_t rgba, int hue) {
    float r = (float)(rgba & 0xFF), g = (float)((rgba >> 8) & 0xFF), b = (float)((rgba >> 16) & 0xFF);
    float high = r > g ? (r > b ? r : b) : (g > b ? g : b);
    float low = r < g ? (r < b ? r : b) : (g < b ? g : b);
    float chroma_value = high - low, sector = (float)hue / 60.0f, x;
    float out[3];

    if (chroma_value <= 0.0f)
        return rgba;
    x = chroma_value * (1.0f - (sector - 2.0f * (float)(int)(sector / 2.0f) - 1.0f < 0.0f
                                    ? -(sector - 2.0f * (float)(int)(sector / 2.0f) - 1.0f)
                                    : sector - 2.0f * (float)(int)(sector / 2.0f) - 1.0f));
    switch ((int)sector % 6) {
    case 0: out[0] = chroma_value, out[1] = x, out[2] = 0; break;
    case 1: out[0] = x, out[1] = chroma_value, out[2] = 0; break;
    case 2: out[0] = 0, out[1] = chroma_value, out[2] = x; break;
    case 3: out[0] = 0, out[1] = x, out[2] = chroma_value; break;
    case 4: out[0] = x, out[1] = 0, out[2] = chroma_value; break;
    default: out[0] = chroma_value, out[1] = 0, out[2] = x; break;
    }
    return (rgba & 0xFF000000u) | (uint32_t)(out[0] + low + 0.5f) | (uint32_t)(out[1] + low + 0.5f) << 8 |
           (uint32_t)(out[2] + low + 0.5f) << 16;
}

/* The hues of the Xbox buttons: A green, B red, X blue, Y yellow. */
static int face_hue(int button) {
    switch (button) {
    case X2_SYMBOL_CROSS: return 120;
    case X2_SYMBOL_CIRCLE: return 0;
    case X2_SYMBOL_SQUARE: return 215;
    default: return 50;
    }
}

ZrImage *x2_symbols_sprite_image(const ZrImage *image, int u0, int v0, int u1, int v1, uint32_t *rgba) {
    const int mode = x2_symbols_xbox();
    const ImageCacheSlot *cached;
    Noted *entry;
    int swap_only;
    int slot, c;

    if (!image || !mode || notedCount == 0)
        return 0;
    if (render_context() != picturesContext) {
        x2_symbols_forget_pictures();
        return 0;
    }
    cached = image_cache_find(image);
    if (!cached || cached->noted_index < 0)
        return 0;
    entry = &noted[cached->noted_index];
    if (entry->context != render_context())
        return 0;
    swap_only = symbols_original_swap_only();
    slot = mode - 1;
    if (u1 < u0) {
        int t = u0;
        u0 = u1;
        u1 = t;
    }
    if (v1 < v0) {
        int t = v0;
        v0 = v1;
        v1 = t;
    }
    for (c = 0; c < entry->sheet->count; c++) {
        const Cell *cell = &entry->sheet->cells[c];
        /* The sprite shows the cell when the two overlap by more than the texel at the edge
         * that a sprite's last coordinate reaches. */
        if (swap_only &&
            (cell->style == STYLE_PLATE || (cell->mark != X2_SYMBOL_CIRCLE && cell->mark != X2_SYMBOL_CROSS)))
            continue;
        if ((entry->palette_block != SAME && !cell_drawn_with(cell, entry->palette_block)) || u1 <= cell->x ||
            u0 >= cell->x + cell->w || v1 <= cell->y || v0 >= cell->y + cell->h)
            continue;
        if (!entry->copy[slot] && !entry->failed[slot] && !make_copy(entry, slot))
            entry->failed[slot] = 1;
        if (entry->copy[slot] && rgba && cell->style == STYLE_CUT) {
            const int hue = swap_only ? (cell->mark == X2_SYMBOL_CIRCLE ? 220 : 0)
                                      : face_hue(swap_face(cell->mark));
            *rgba = tint_to_hue(*rgba, hue);
        }
        return entry->copy[slot];
    }
    if (!swap_only && !x2_release_is_japanese()) {
        for (c = 0; c < entry->sheet->patch_count; c++) {
            const Patch *patch = &entry->sheet->patches[c];
            if (u1 <= patch->x || u0 >= patch->x + patch->w || v1 <= patch->y || v0 >= patch->y + patch->h)
                continue;
            if (!entry->copy[slot] && !entry->failed[slot] && !make_copy(entry, slot))
                entry->failed[slot] = 1;
            return entry->copy[slot];
        }
    }
    return 0;
}

/* ---- Words ----
 *
 * The texts name the buttons in words as well: "Press the R1 button", "the left analog stick".
 * The Xbox names replace them as the text is drawn, never where it is measured, wrapped or
 * revealed, so that the lines, the pages and the timing of every text stay those of the console's
 * names. The pairs come from the game text entry button_symbols_xbox_words, a list of "from=to"
 * separated by "|", so that a translation replaces them with its own. A pair matches whole words
 * only, with the case as written, and "*" in a "from" stands for any characters up to the one
 * that follows it. A space of a "from" also matches the line break that a wrapped text put
 * between two of its words ("left analog" at the end of a line, "stick" at the start of the
 * next), and the "to" then keeps a line break in its place, so the text keeps its lines. A "to" is
 * never longer than its "from", so a text never grows. */

#define WORD_PAIRS 32
#define WORD_BYTES 512

typedef struct WordPair {
    const char *from, *to;
    int from_length, to_length;
} WordPair;

static struct {
    const char *source; /* the table string the pairs were read from */
    char bytes[WORD_BYTES];
    WordPair pairs[WORD_PAIRS];
    int count;
} words;

static void words_read(void) {
    const char *source = x2_text(X2_TEXT_MAIN_BUTTON_SYMBOLS_XBOX_WORDS);
    char *at = words.bytes;
    size_t length;

    if (source == words.source)
        return;
    words.source = source;
    words.count = 0;
    length = strlen(source);
    if (length >= WORD_BYTES)
        length = WORD_BYTES - 1;
    memcpy(words.bytes, source, length);
    words.bytes[length] = 0;
    while (*at && words.count < WORD_PAIRS) {
        char *end = strchr(at, '|'), *equal;
        WordPair *pair = &words.pairs[words.count];
        if (end)
            *end = 0;
        equal = strchr(at, '=');
        if (equal && equal != at) {
            *equal = 0;
            pair->from = at;
            pair->to = equal + 1;
            pair->from_length = (int)strlen(pair->from);
            pair->to_length = (int)strlen(pair->to);
            /* "*" stands for at least nothing, so the "from" is at least its other characters. */
            if (pair->to_length <= pair->from_length - (strchr(pair->from, '*') ? 1 : 0))
                words.count++;
        }
        if (!end)
            break;
        at = end + 1;
    }
}

static int word_character(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

/* Writes the to of a pair whose match of from crossed a line break at out + o and returns its
 * length: the break goes before as many of the last words of to as followed it in the text, or
 * before the whole of to when to has fewer words. Then the space before to, when there is one,
 * becomes the break, so that the line before does not end with a space. */
static size_t words_write_broken(const WordPair *pair, const unsigned char *match, size_t matched, unsigned char *out,
                                 size_t o) {
    size_t i, words_after = 1;
    int seen = 0;

    for (i = 0; i < matched; i++) {
        if (match[i] == '\n')
            seen = 1;
        else if (seen && match[i] == ' ')
            words_after++;
    }
    memcpy(out + o, pair->to, (size_t)pair->to_length);
    /* The space of to that has words_after words after it. */
    for (i = (size_t)pair->to_length; i-- > 0;) {
        if (pair->to[i] == ' ' && --words_after == 0) {
            out[o + i] = '\n';
            return (size_t)pair->to_length;
        }
    }
    if (o > 0 && out[o - 1] == ' ')
        out[o - 1] = '\n';
    return (size_t)pair->to_length;
}

/* The number of bytes of text from at that the pair matches, or 0. */
static size_t pair_match(const WordPair *pair, const unsigned char *text, size_t length, size_t at) {
    size_t i = at;
    int p;

    if (at > 0 && word_character(pair->from[0]) && word_character(text[at - 1]))
        return 0;
    for (p = 0; p < pair->from_length; p++) {
        if (pair->from[p] == '*') {
            /* Any characters up to the next one of the pair. */
            unsigned char next = (unsigned char)pair->from[p + 1];
            while (i < length && text[i] != next && text[i] >= 32)
                i++;
            if (i >= length || next == 0)
                return 0;
            continue;
        }
        if (i >= length)
            return 0;
        if (text[i] != (unsigned char)pair->from[p] && !(pair->from[p] == ' ' && text[i] == '\n'))
            return 0;
        i++;
    }
    if (i < length && word_character(pair->from[pair->from_length - 1]) && word_character(text[i]))
        return 0;
    return i - at;
}

/* How much of to shows when shown bytes of the from it replaces show: the characters the two
 * begin with and end with show as they do in from, and the part between them in proportion. */
static size_t words_shown_part(const unsigned char *from, size_t from_length, const char *to, size_t to_length,
                               size_t shown) {
    size_t prefix = 0, suffix = 0;

    while (prefix < to_length && prefix < from_length && from[prefix] == (unsigned char)to[prefix])
        prefix++;
    while (suffix < to_length - prefix && suffix < from_length - prefix &&
           from[from_length - 1 - suffix] == (unsigned char)to[to_length - 1 - suffix])
        suffix++;
    if (shown <= prefix)
        return shown;
    if (shown >= from_length - suffix)
        return to_length - (from_length - shown);
    return prefix + (shown - prefix) * (to_length - prefix - suffix) / (from_length - prefix - suffix);
}

/* Writes text with the Xbox words into out and returns its length. shown is a count of bytes of
 * text, and *out_shown receives the count of bytes of out that shows as much: a word that is
 * shown in part is shown in the same part. */
static size_t words_apply(const unsigned char *text, size_t length, size_t shown, unsigned char *out, size_t size,
                          size_t *out_shown, int controller_only) {
    size_t i = 0, o = 0;
    int mapped = 0;

    words_read();
    while (i < length && o + 1 < size) {
        size_t matched = 0;
        int full = 0;
        int k;

        if (!mapped && shown <= i) {
            *out_shown = o;
            mapped = 1;
        }
        if (text[i] >= 0x80) {
            /* A character of two bytes. */
            out[o++] = text[i++];
            if (i < length && o + 1 < size)
                out[o++] = text[i++];
            continue;
        }
        for (k = 0; k < words.count && !matched; k++) {
            if (controller_only && strncmp(words.pairs[k].from, "analog controller", 17) != 0)
                continue;
            matched = pair_match(&words.pairs[k], text, length, i);
            if (matched) {
                const WordPair *pair = &words.pairs[k];
                size_t needed = (size_t)pair->to_length;

                if (needed >= size - o) {
                    full = 1;
                    break;
                }
                if (!mapped && shown < i + matched) {
                    *out_shown = o + words_shown_part(text + i, matched, pair->to, needed, shown - i);
                    mapped = 1;
                }
                if (memchr(text + i, '\n', matched)) {
                    o += words_write_broken(pair, text + i, matched, out, o);
                    i += matched;
                } else {
                    memcpy(out + o, pair->to, needed);
                    o += needed;
                    i += matched;
                }
            }
        }
        if (full)
            break;
        if (!matched)
            out[o++] = text[i++];
    }
    out[o] = 0;
    if (!mapped)
        *out_shown = o;
    return o;
}

size_t x2_symbols_words(const char *text, size_t length, char *out, size_t size) {
    size_t shown;
    if (!text || !out || size == 0)
        return 0;
    return words_apply((const unsigned char *)text, length, length, (unsigned char *)out, size, &shown,
                       symbols_original_swap_only());
}

size_t x2_symbols_words_shown(const char *text, size_t length, size_t shown, char *out, size_t size,
                              size_t *out_shown) {
    if (!text || !out || size == 0 || !out_shown)
        return 0;
    return words_apply((const unsigned char *)text, length, shown, (unsigned char *)out, size, out_shown,
                       symbols_original_swap_only());
}

size_t x2_symbols_controller_words_shown(const char *text, size_t length, size_t shown, char *out, size_t size,
                                         size_t *out_shown) {
    if (!text || !out || size == 0 || !out_shown)
        return 0;
    return words_apply((const unsigned char *)text, length, shown, (unsigned char *)out, size, out_shown, 1);
}
