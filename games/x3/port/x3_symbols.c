/* The Xbox set of the button symbols, see x3_symbols.h. */
#include "x3_symbols.h"

#include "x3_font.h"
#include "x3_frame.h"
#include "x3_release.h"
#include "x3_text.h"
#include "zohar/zi.h"
#include "zohar/zlog.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "main/xgl_font.h"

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

int x3_symbols_xbox(void) {
    return (symbols_xbox_set() ? 1 : 0) | (symbols_swap() ? 2 : 0);
}

static int swap_face(int button) {
    if (!symbols_swap())
        return button;
    if (button == X3_SYMBOL_CIRCLE)
        return X3_SYMBOL_CROSS;
    if (button == X3_SYMBOL_CROSS)
        return X3_SYMBOL_CIRCLE;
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
    {'A',
     2,
     {"....##....", "...####...", "..##..##..", "..##..##..", ".##....##.", ".##....##.", ".########.", "##......##",
      "##......##", "##......##", "##......##"}},
    {'B',
     2,
     {"#######..", "########.", "##....##.", "##....##.", "#######..", "########.", "##.....##", "##.....##",
      "##.....##", "#########", "########."}},
    {'X',
     2,
     {"##......##", "##......##", ".##....##.", "..##..##..", "...####...", "....##....", "...####...", "..##..##..",
      ".##....##.", "##......##", "##......##"}},
    {'Y',
     2,
     {"##......##", "##......##", ".##....##.", "..##..##..", "...####...", "....##....", "....##....", "....##....",
      "....##....", "....##....", "....##...."}},
    {'A', 1, {"...#...", "..#.#..", "..#.#..", ".#...#.", ".#...#.", ".#####.", "#.....#", "#.....#", "#.....#"}},
    {'B', 1, {"#####.", "#....#", "#....#", "#....#", "#####.", "#....#", "#....#", "#....#", "#####."}},
    {'X', 1, {"#.....#", "#.....#", ".#...#.", "..#.#..", "...#...", "..#.#..", ".#...#.", "#.....#", "#.....#"}},
    {'Y', 1, {"#.....#", "#.....#", ".#...#.", "..#.#..", "...#...", "...#...", "...#...", "...#...", "...#..."}},
    {'A', 0, {"..#..", ".#.#.", "#...#", "#...#", "#####", "#...#", "#...#"}},
    {'B', 0, {"####.", "#...#", "#...#", "####.", "#...#", "#...#", "####."}},
    {'X', 0, {"#...#", "#...#", ".#.#.", "..#..", ".#.#.", "#...#", "#...#"}},
    {'Y', 0, {"#...#", "#...#", ".#.#.", "..#..", "..#..", "..#..", "..#.."}},
    /* The letters of the menu atlas's round buttons, whose symbols have strokes of two texels on a small face. */
    {'A', 5, {"..###..", ".#####.", "##...##", "##...##", "##...##", "#######", "##...##", "##...##", "##...##"}},
    {'B', 5, {"######.", "##...##", "##...##", "##...##", "######.", "##...##", "##...##", "##...##", "######."}},
    {'X', 5, {"##...##", "##...##", ".##.##.", "..###..", "..###..", "..###..", ".##.##.", "##...##", "##...##"}},
    {'Y', 5, {"##...##", "##...##", ".##.##.", ".##.##.", "..###..", "..###..", "..###..", "..###..", "..###.."}},
    /* The second letters of the plates: LB, RB, LT, RT, LS, RS. */
    {'s', 2, {".#####.", "##...##", "##.....", "##.....", ".#####.", ".....##", ".....##", "##...##", ".#####."}},
    /* The engraved letters of the menu atlas's plates, as tall as their L and R. */
    {'b', 4, {"#####.", "##..##", "##..##", "#####.", "##..##", "##..##", "##..##", "#####."}},
    {'t', 4, {"######", "######", "..##..", "..##..", "..##..", "..##..", "..##..", "..##.."}},
    /* The narrow letters of the controller screen's plates, as wide as their digits. */
    {'b', 3, {"#####.", "##..##", "##..##", "##..##", "#####.", "##..##", "##..##", "##..##", "#####."}},
    {'t', 3, {"######", "######", "..##..", "..##..", "..##..", "..##..", "..##..", "..##..", "..##.."}},
};

static const Letter *letter_find(char name, int weight) {
    size_t i;
    for (i = 0; i < sizeof(letters) / sizeof(letters[0]); i++)
        if (letters[i].name == name && letters[i].weight == weight)
            return &letters[i];
    return 0;
}

static int letter_width_of(const Letter *letter) {
    return (int)strlen(letter->rows[0]);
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
    case X3_SYMBOL_CIRCLE: return 'B';
    case X3_SYMBOL_CROSS: return 'A';
    case X3_SYMBOL_SQUARE: return 'X';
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
    /* The digit of a plate whose letters are engraved: dark, two texels wide, with a light edge on their right and
     * under them. The plate shades from left to right, so the digit's place is filled from the columns on both
     * sides of it. aux names a texel of the light beside a stem. */
    STYLE_ENGRAVED,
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
    char mark;            /* a face button (X3_SYMBOL_...) or the second letter of a plate */
    unsigned char weight; /* of the letter */
    signed char family;   /* of the sheet, OWN for the cell's own colors */
    short aux_x, aux_y;   /* STYLE_PLATE: the column of the rows' color */
    unsigned int palette; /* the palette the cell is drawn with, or SAME for any */
} Cell;

/* A change of a picture of text: a rectangle cleared, copied from another place of the picture
 * as it was, or given the capital K the picture lacks. The words of the controller screen are
 * rewritten this way from the letters the picture has. */
typedef struct Patch {
    short x, y, w, h;     /* the rectangle written */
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

/* The round buttons and the plates of the menu atlas (window0.xtx to window2.xtx, the three looks of the windows,
 * palette 0x334): the key guide, the help line, the gauges, the controller screen and the talk windows draw them. A
 * round button is 17 x 17 texels, a plate 22 x 17 with its letters engraved. */
static const Family windowFamilies[] = {
    {{1, 151, SAME}, {37, 151, SAME}, {19, 151, SAME}},
};
static const Cell windowCells[] = {
    {1, 151, 17, 17, STYLE_DISC, X3_SYMBOL_CIRCLE, 5, 0, 0, 0, 0x334},
    {19, 151, 17, 17, STYLE_DISC, X3_SYMBOL_CROSS, 5, 0, 0, 0, 0x334},
    {37, 151, 17, 17, STYLE_DISC, X3_SYMBOL_TRIANGLE, 5, 0, 0, 0, 0x334},
    {55, 151, 17, 17, STYLE_DISC, X3_SYMBOL_SQUARE, 5, 0, 0, 0, 0x334},
    /* L1, L2, R1, R2: the digit's place, and the light beside the stem of the plate's first letter. */
    {84, 155, 8, 10, STYLE_ENGRAVED, 'b', 4, OWN, 78, 158, 0x334},
    {108, 155, 8, 10, STYLE_ENGRAVED, 't', 4, OWN, 101, 158, 0x334},
    {130, 155, 8, 10, STYLE_ENGRAVED, 'b', 4, OWN, 124, 158, 0x334},
    {153, 155, 8, 10, STYLE_ENGRAVED, 't', 4, OWN, 147, 158, 0x334},
};

#define COUNT(table) ((int)(sizeof(table) / sizeof((table)[0])))

static const Sheet sheets[] = {
    {"mnu\\us\\window0.xtx", 0x0, 16, 0x13, windowCells, COUNT(windowCells), windowFamilies, 0, 0},
    {"mnu\\us\\window1.xtx", 0x0, 16, 0x13, windowCells, COUNT(windowCells), windowFamilies, 0, 0},
    {"mnu\\us\\window2.xtx", 0x0, 16, 0x13, windowCells, COUNT(windowCells), windowFamilies, 0, 0},
    {"mnu\\jp\\window0.xtx", 0x0, 16, 0x13, windowCells, COUNT(windowCells), windowFamilies, 0, 0},
    {"mnu\\jp\\window1.xtx", 0x0, 16, 0x13, windowCells, COUNT(windowCells), windowFamilies, 0, 0},
    {"mnu\\jp\\window2.xtx", 0x0, 16, 0x13, windowCells, COUNT(windowCells), windowFamilies, 0, 0},
};

static const Sheet *sheet_find(const char *path, unsigned int base_block, unsigned int buffer_width,
                               unsigned int pixel_format) {
    int i;
    if (!path)
        return 0;
    for (i = 0; i < COUNT(sheets); i++)
        if (sheets[i].base_block == base_block && sheets[i].buffer_width == buffer_width &&
            sheets[i].pixel_format == pixel_format && strcmp(sheets[i].path, path) == 0)
            return &sheets[i];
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
                        X3SymbolsSource source_pixels, void *source_context, int rows, Ramp *ramp) {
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

/* Paints the letter of an engraved plate over its digit: the place is filled from the columns on both sides of it,
 * row by row, and the letter is drawn in the darkest color of the digit with the light of the plate's letters on
 * its right and the light under the digit below it. */
static int paint_engraved(Image *image, const Image *original, const Cell *cell, const Letter *letter) {
    const int rows = letter_height(letter), width = letter_width_of(letter);
    const int x0 = cell->x + 1, y0 = cell->y + 1;
    Color core = pixel(original, cell->x, cell->y), under = core;
    const Color side = pixel(original, cell->aux_x, cell->aux_y);
    int row, column;

    for (row = 0; row < cell->h; row++)
        for (column = 0; column < cell->w; column++) {
            const Color c = pixel(original, cell->x + column, cell->y + row);
            if (luma(c) < luma(core))
                core = c;
            if (row == cell->h - 1 && luma(c) > luma(under))
                under = c;
        }
    if (cell->h - 1 == 0)
        return 0;
    for (row = 0; row < cell->h; row++) {
        const Color left = pixel(original, cell->x - 1, cell->y + row);
        const Color right = pixel(original, cell->x + cell->w, cell->y + row);
        for (column = 0; column < cell->w; column++) {
            Color c;
            c.r = left.r + (right.r - left.r) * (column + 1) / (cell->w + 1);
            c.g = left.g + (right.g - left.g) * (column + 1) / (cell->w + 1);
            c.b = left.b + (right.b - left.b) * (column + 1) / (cell->w + 1);
            c.a = left.a;
            put(image, cell->x + column, cell->y + row, c);
        }
    }
#define ENGRAVED_AT(r, c) ((r) >= 0 && (r) < rows && (c) >= 0 && (c) < width && letter->rows[r][c] == '#')
    for (row = 0; row <= rows; row++)
        for (column = 0; column <= width; column++) {
            if (ENGRAVED_AT(row, column))
                put(image, x0 + column, y0 + row, core);
            else if (ENGRAVED_AT(row - 1, column) || ENGRAVED_AT(row - 1, column - 1))
                put(image, x0 + column, y0 + row, under);
            else if (ENGRAVED_AT(row, column - 1))
                put(image, x0 + column, y0 + row, side);
        }
#undef ENGRAVED_AT
    return 1;
}

/* Paints one cell of image. The symbols and the colors are read from original, the picture as it
 * was before any cell was painted. */
static int paint_cell(Image *image, const Image *original, const Sheet *sheet, const Cell *cell,
                      unsigned int palette_block, X3SymbolsSource source_pixels, void *source_context) {
    Found *found = malloc(sizeof(*found));
    const int is_plate = cell->style == STYLE_PLATE || cell->style == STYLE_ENGRAVED;
    const int effective = is_plate ? cell->mark : swap_face(cell->mark);
    char name = is_plate ? cell->mark : face_letter(effective);
    const Letter *letter = letter_find(name, cell->weight);
    int rows, row, column, x0, y0;
    Ramp ramp;

    if (!found || !letter) {
        free(found);
        return 0;
    }
    if (cell->style == STYLE_ENGRAVED) {
        free(found);
        return paint_engraved(image, original, cell, letter);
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
        case X3_SYMBOL_CIRCLE:
            source_ramp(original, cell, &family->circle, palette_block, source_pixels, source_context, rows, &ramp);
            break;
        case X3_SYMBOL_CROSS:
            source_ramp(original, cell, &family->triangle, palette_block, source_pixels, source_context, rows, &ramp);
            break;
        case X3_SYMBOL_SQUARE:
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

/* Swaps a Circle or Cross cell with its peer in Original PS2 mode, preserving original artwork. */
static int paint_swap_original_cell(Image *image, const Image *original, const Sheet *sheet, const Cell *cell,
                                    unsigned int palette_block, X3SymbolsSource source_pixels, void *source_context) {
    const Cell *peer = 0;
    const int wanted = cell->mark == X3_SYMBOL_CIRCLE ? X3_SYMBOL_CROSS : X3_SYMBOL_CIRCLE;
    Image other = {0, 0, 0};
    const Image *from = original;
    int i, row, column;

    if (cell->style == STYLE_PLATE || cell->style == STYLE_ENGRAVED ||
        (cell->mark != X3_SYMBOL_CIRCLE && cell->mark != X3_SYMBOL_CROSS))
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

int x3_symbols_paint(const char *path, unsigned int base_block, unsigned int buffer_width, unsigned int pixel_format,
                     unsigned int palette_block, unsigned char *rgba, int width, int height,
                     X3SymbolsSource source_pixels, void *source_context) {
    const Sheet *sheet = sheet_find(path, base_block, buffer_width, pixel_format);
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
    if (!swap_only) {
        for (i = 0; i < sheet->patch_count; i++) {
            const Patch *patch = &sheet->patches[i];
            Color clear = {0, 0, 0, 0};
            int row, column;
            for (row = 0; row < patch->h; row++)
                for (column = 0; column < patch->w; column++)
                    if (patch->from_x == PATCH_CAPITAL_K) {
                        if (row < 12 && column < 8) {
                            Color white = {255, 255, 255, 255};
                            white.a = (capitalK[row][column] * 128 + 127) / 255;
                            if (white.a)
                                put(&image, patch->x + column, patch->y + row, white);
                        }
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
void x3_symbols_paint_font(unsigned char *coverage, int width, int height, const int cells[4][2], int cell_width,
                           int cell_height) {
    unsigned char ring[CELL_MAX * CELL_MAX];
    int button, row, column, left = cell_width, right = -1, top = cell_height, bottom = -1;
    const int cx = cells[X3_SYMBOL_CIRCLE][0], cy = cells[X3_SYMBOL_CIRCLE][1];

    if (!coverage || cell_width > CELL_MAX || cell_height > CELL_MAX)
        return;
    for (button = 0; button < 4; button++)
        if (cells[button][0] < 0 || cells[button][1] < 0 || cells[button][0] + cell_width > width ||
            cells[button][1] + cell_height > height)
            return;
    if (symbols_original_swap_only()) {
        unsigned char *circle = coverage + (size_t)cy * width + cx;
        unsigned char *cross = coverage + (size_t)cells[X3_SYMBOL_CROSS][1] * width + cells[X3_SYMBOL_CROSS][0];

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
    for (button = 0; button < 4; button++) {
        const Letter *letter = letter_find(face_letter(swap_face(button)), 0);
        int rows = letter_height(letter), x0, y0;
        unsigned char *cell = coverage + (size_t)cells[button][1] * width + cells[button][0];

        for (row = 0; row < cell_height; row++)
            memcpy(cell + (size_t)row * width, ring + row * cell_width, (size_t)cell_width);
        x0 = (left + right + 1) / 2 - letter_width(letter) / 2;
        y0 = (top + bottom + 1) / 2 - rows / 2;
        for (row = 0; row < rows; row++)
            for (column = 0; letter->rows[row][column]; column++)
                if (letter->rows[row][column] == '#')
                    cell[(size_t)(y0 + row) * width + x0 + column] = 255;
    }
}

/* The EUC codes of the circle, the cross, the square and the triangle. */
static const unsigned char symbolCodes[4][2] = {{0xA1, 0xFB}, {0xA1, 0xDF}, {0xA2, 0xA2}, {0xA2, 0xA4}};

int x3_symbols_font_button(const unsigned char *text, unsigned char before) {
    int button;

    for (button = 0; button < 4; button++)
        if (text[0] == symbolCodes[button][0] && text[1] == symbolCodes[button][1])
            break;
    if (button == 4)
        return -1;
    if ((before == '<' && text[2] == '>') || (before == '(' && text[2] == ')'))
        return button;
    return strncmp((const char *)text + 2, " button", 7) == 0 ? button : -1;
}

/* The sheet of the four glyphs: a row of cells as the font module makes them, a glyph with a texel of edge on each
 * side. */
#define FONT_SHEET_WIDTH (4 * X3_FONT_CELL_WIDTH)
#define FONT_SHEET_HEIGHT X3_FONT_CELL_HEIGHT
#define FONT_PLANE_WIDTH (4 * X3_FONT_GLYPH_WIDTH)

static struct {
    unsigned int generation[SYMBOL_MODES]; /* of the font's bytes and colors each image was made from */
    ZrContext *context;
    ZrImage *image[SYMBOL_MODES];
} fontCopy;

static ZrContext *render_context(void) {
    const ZGameRunArgs *session = x3_frame_session();
    return session ? session->render : 0;
}

static void font_forget(void) {
    int s;
    for (s = 0; s < SYMBOL_MODES; s++) {
        if (fontCopy.image[s] && fontCopy.context == render_context())
            zr_image_destroy(fontCopy.image[s]);
        fontCopy.image[s] = 0;
        fontCopy.generation[s] = 0;
    }
    fontCopy.context = 0;
}

/* The columns of a glyph of the plane that hold a texel. */
static void plane_columns(const unsigned char *plane, int cell, int *left, int *right) {
    int row, column;

    *left = X3_FONT_GLYPH_WIDTH;
    *right = -1;
    for (row = 0; row < X3_FONT_GLYPH_HEIGHT; row++)
        for (column = 0; column < X3_FONT_GLYPH_WIDTH; column++)
            if (plane[row * FONT_PLANE_WIDTH + cell * X3_FONT_GLYPH_WIDTH + column]) {
                *left = column < *left ? column : *left;
                *right = column > *right ? column : *right;
            }
}

void x3_symbols_font_plane(const unsigned char *font_bytes, unsigned char *plane) {
    const int swap_only = symbols_original_swap_only();
    int cells[4][2], left[4], right[4], button, row, column;

    /* The levels of the four glyphs, which lie in the first of the four planes of the font's texels. */
    for (button = 0; button < 4; button++) {
        const int src = swap_only ? swap_face(button) : button;
        const int glyph =
            x3_xglFontGetGlyphIndex(symbolCodes[src][0], symbolCodes[src][1]) & (X3_FONT_GLYPH_COUNT - 1);
        const unsigned char *texels = font_bytes + (size_t)glyph * X3_FONT_GLYPH_WIDTH * X3_FONT_GLYPH_HEIGHT;

        for (row = 0; row < X3_FONT_GLYPH_HEIGHT; row++)
            for (column = 0; column < X3_FONT_GLYPH_WIDTH; column++)
                plane[row * FONT_PLANE_WIDTH + button * X3_FONT_GLYPH_WIDTH + column] =
                    texels[row * X3_FONT_GLYPH_WIDTH + column] & 3;
        cells[button][0] = button * X3_FONT_GLYPH_WIDTH;
        cells[button][1] = 0;
        plane_columns(plane, button, &left[button], &right[button]);
    }
    if (swap_only)
        return;
    x3_symbols_paint_font(plane, FONT_PLANE_WIDTH, X3_FONT_GLYPH_HEIGHT, (const int (*)[2])cells, X3_FONT_GLYPH_WIDTH,
                          X3_FONT_GLYPH_HEIGHT);
    /* The ring stands where the circle does. A symbol that stands further left or right in its cell, as the
     * triangle, has the ring moved under its own middle. */
    for (button = 0; button < 4; button++) {
        const int shift = right[button] < 0 ? 0 : (left[button] + right[button] - left[0] - right[0]) / 2;
        unsigned char *cell = plane + button * X3_FONT_GLYPH_WIDTH;

        for (row = 0; shift != 0 && row < X3_FONT_GLYPH_HEIGHT; row++) {
            unsigned char line[X3_FONT_GLYPH_WIDTH];

            memcpy(line, cell + row * FONT_PLANE_WIDTH, sizeof(line));
            for (column = 0; column < X3_FONT_GLYPH_WIDTH; column++) {
                const int from = column - shift;
                cell[row * FONT_PLANE_WIDTH + column] = from >= 0 && from < X3_FONT_GLYPH_WIDTH ? line[from] : 0;
            }
        }
    }
    /* The letter was drawn at full coverage: the highest of the font's four levels. */
    for (row = 0; row < FONT_PLANE_WIDTH * X3_FONT_GLYPH_HEIGHT; row++)
        if (plane[row] > 3)
            plane[row] = 3;
}

void x3_symbols_font_origin(int button, int *u, int *v) {
    *u = button * X3_FONT_CELL_WIDTH + 1;
    *v = 1;
}

ZrImage *x3_symbols_font_sheet(int *width, int *height) {
    ZrContext *context = render_context();
    const unsigned char *font_bytes = x3_font_bytes();
    const unsigned int *colors = x3_font_colors();
    const int mode = x3_symbols_xbox();
    const int slot = mode > 0 ? mode - 1 : 0;
    unsigned char plane[FONT_PLANE_WIDTH * X3_FONT_GLYPH_HEIGHT];
    unsigned char *rgba;
    int x, y;

    if (!context || !font_bytes)
        return 0;
    *width = FONT_SHEET_WIDTH;
    *height = FONT_SHEET_HEIGHT;
    if (fontCopy.context != context)
        font_forget();
    if (fontCopy.image[slot] && fontCopy.generation[slot] == x3_font_generation())
        return fontCopy.image[slot];
    rgba = malloc((size_t)FONT_SHEET_WIDTH * FONT_SHEET_HEIGHT * 4);
    if (!rgba)
        return 0;
    x3_symbols_font_plane(font_bytes, plane);
    for (y = 0; y < FONT_SHEET_HEIGHT; y++) {
        const int source_y = y - 1 < 0 ? 0 : (y - 1 >= X3_FONT_GLYPH_HEIGHT ? X3_FONT_GLYPH_HEIGHT - 1 : y - 1);

        for (x = 0; x < FONT_SHEET_WIDTH; x++) {
            const int cell = x / X3_FONT_CELL_WIDTH, inside = x % X3_FONT_CELL_WIDTH;
            const int source_x =
                inside - 1 < 0 ? 0 : (inside - 1 >= X3_FONT_GLYPH_WIDTH ? X3_FONT_GLYPH_WIDTH - 1 : inside - 1);
            const unsigned int color =
                colors[plane[source_y * FONT_PLANE_WIDTH + cell * X3_FONT_GLYPH_WIDTH + source_x]];
            unsigned char *out = rgba + ((size_t)y * FONT_SHEET_WIDTH + x) * 4;

            out[0] = (unsigned char)color;
            out[1] = (unsigned char)(color >> 8);
            out[2] = (unsigned char)(color >> 16);
            out[3] = (unsigned char)(color >> 24);
        }
    }
    if (!fontCopy.image[slot])
        fontCopy.image[slot] = zr_image_create(context, FONT_SHEET_WIDTH, FONT_SHEET_HEIGHT);
    fontCopy.context = context;
    fontCopy.generation[slot] = x3_font_generation();
    if (fontCopy.image[slot]) {
        char path[64];
        ZrTwinImage img;
        snprintf(path, sizeof(path), "%s%s", x3_release_is_japanese() ? "mnu\\jp\\font1.bin" : "mnu\\us\\font1.bin",
                 mode_suffix[slot]);
        img.path = path;
        img.index = 0;
        img.window = "font symbols";
        zr_image_update_twin(fontCopy.image[slot], rgba, &img);
    }
    free(rgba);
    return fontCopy.image[slot];
}

/* ---- The pictures of the texture sets ---- */

#define NOTED_MAX 48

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

static Noted noted[NOTED_MAX];
static int notedCount;

void x3_symbols_note(const ZrImage *image, ZgsTextureSet *set, unsigned int base_block, unsigned int buffer_width,
                     unsigned int pixel_format, int match_palette, unsigned int palette_block) {
    const Sheet *sheet;
    int i;

    if (!image || !set)
        return;
    for (i = 0; i < notedCount; i++)
        if (noted[i].image == image)
            return;
    sheet = sheet_find(zgs_texture_set_path(set), base_block, buffer_width, pixel_format);
    if (!sheet || notedCount == NOTED_MAX)
        return;
    if (!match_palette)
        palette_block = SAME;
    for (i = 0; i < sheet->count; i++)
        if (palette_block == SAME || cell_drawn_with(&sheet->cells[i], palette_block))
            break;
    if (i == sheet->count && sheet->patch_count == 0)
        return;
    memset(&noted[notedCount], 0, sizeof(noted[0]));
    noted[notedCount].image = image;
    noted[notedCount].set = set;
    noted[notedCount].sheet = sheet;
    noted[notedCount].match_palette = match_palette;
    noted[notedCount].palette_block = palette_block;
    noted[notedCount].context = render_context();
    notedCount++;
}

void x3_symbols_forget(void) {
    int i, s;
    for (i = 0; i < notedCount; i++)
        for (s = 0; s < SYMBOL_MODES; s++)
            if (noted[i].copy[s] && noted[i].context == render_context())
                zr_image_destroy(noted[i].copy[s]);
    notedCount = 0;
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
    x3_symbols_paint(sheet->path, sheet->base_block, sheet->buffer_width, sheet->pixel_format, entry->palette_block,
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
    case X3_SYMBOL_CROSS: return 120;
    case X3_SYMBOL_CIRCLE: return 0;
    case X3_SYMBOL_SQUARE: return 215;
    default: return 50;
    }
}

ZrImage *x3_symbols_sprite_image(const ZrImage *image, int u0, int v0, int u1, int v1, uint32_t *rgba) {
    const int mode = x3_symbols_xbox();
    const int swap_only = symbols_original_swap_only();
    int slot, i, c;

    if (!image || !mode)
        return 0;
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
    for (i = 0; i < notedCount; i++) {
        Noted *entry = &noted[i];
        if (entry->image != image)
            continue;
        if (entry->context != render_context())
            return 0;
        for (c = 0; c < entry->sheet->count; c++) {
            const Cell *cell = &entry->sheet->cells[c];
            /* The sprite shows the cell when the two overlap by more than the texel at the edge
             * that a sprite's last coordinate reaches. */
            if (swap_only && (cell->style == STYLE_PLATE || cell->style == STYLE_ENGRAVED ||
                              (cell->mark != X3_SYMBOL_CIRCLE && cell->mark != X3_SYMBOL_CROSS)))
                continue;
            if ((entry->palette_block != SAME && !cell_drawn_with(cell, entry->palette_block)) || u1 <= cell->x ||
                u0 >= cell->x + cell->w || v1 <= cell->y || v0 >= cell->y + cell->h)
                continue;
            if (!entry->copy[slot] && !entry->failed[slot] && !make_copy(entry, slot))
                entry->failed[slot] = 1;
            if (entry->copy[slot] && rgba && cell->style == STYLE_CUT) {
                const int hue = swap_only ? (cell->mark == X3_SYMBOL_CIRCLE ? 220 : 0)
                                          : face_hue(swap_face(cell->mark));
                *rgba = tint_to_hue(*rgba, hue);
            }
            return entry->copy[slot];
        }
        if (!swap_only) {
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
    return 0;
}

/* ---- HaKox puzzle blocks ----
 *
 * The four gimmick blocks of overlay 4 (mg1\com\ModelExt\gimic01.txy to gimic04.txy) are 64 x 64
 * RGBA tiles with a dark outer margin, a 1-px dark inner frame at 4 and 59, a bright trapezoid
 * orientation notch at the bottom (y in 55..59), and a bold colored button symbol in the middle.
 * Each block keeps its original tile colors and receives the crisp Xbox letter for its button. */

static float fmin2(float a, float b) {
    return a < b ? a : b;
}

static float fmax2(float a, float b) {
    return a > b ? a : b;
}

static float sd_box(float x, float y, float x0, float x1, float y0, float y1) {
    float cx = 0.5f * (x0 + x1), cy = 0.5f * (y0 + y1);
    float hx = 0.5f * (x1 - x0), hy = 0.5f * (y1 - y0);
    float dx = fabsf(x - cx) - hx, dy = fabsf(y - cy) - hy;
    float ox = dx > 0.0f ? dx : 0.0f, oy = dy > 0.0f ? dy : 0.0f;
    float inner = fmax2(dx, dy);
    return sqrtf(ox * ox + oy * oy) + (inner < 0.0f ? inner : 0.0f);
}

/* A flat-capped slanted bar around the line from (x0, y0) to (x1, y1), clipped to [clip_y0, clip_y1]. */
static float sd_bar(float x, float y, float x0, float y0, float x1, float y1, float half_w, float clip_y0,
                    float clip_y1) {
    float dx = x1 - x0, dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    float d_strip = fabsf((x - x0) * (-dy) + (y - y0) * dx) / len - half_w;
    float d_y = fmax2(clip_y0 - y, y - clip_y1);
    return fmax2(d_strip, d_y);
}

/* A D-shaped bowl spanning [x0, x1] x [y0, y1] with a semicircle on the right. */
static float sd_dshape(float x, float y, float x0, float x1, float y0, float y1) {
    float radius = 0.5f * (y1 - y0);
    float cx = x1 - radius, cy = 0.5f * (y0 + y1);
    float dx = x - cx, dy = y - cy;
    return fmin2(sd_box(x, y, x0, cx, y0, y1), sqrtf(dx * dx + dy * dy) - radius);
}

static float block_letter_sdf(int button, float x, float y) {
    switch (button) {
    case X3_SYMBOL_CROSS: { /* A */
        float left = fmax2(sd_bar(x, y, 30.5f, 12.5f, 19.5f, 50.5f, 2.85f, 12.5f, 50.5f), x - 31.5f);
        float right = fmax2(sd_bar(x, y, 32.5f, 12.5f, 43.5f, 50.5f, 2.85f, 12.5f, 50.5f), 31.5f - x);
        float bar = sd_box(x, y, 23.8f, 39.2f, 35.5f, 40.5f);
        return fmin2(fmin2(left, right), bar);
    }
    case X3_SYMBOL_CIRCLE: { /* B */
        float outer =
            fmin2(sd_dshape(x, y, 17.5f, 44.0f, 12.5f, 33.5f), sd_dshape(x, y, 17.5f, 45.5f, 28.5f, 50.5f));
        float inner =
            fmin2(sd_dshape(x, y, 23.5f, 38.3f, 17.5f, 28.5f), sd_dshape(x, y, 23.5f, 39.8f, 33.5f, 45.5f));
        return fmax2(outer, -inner);
    }
    case X3_SYMBOL_SQUARE: { /* X */
        float d1 = sd_bar(x, y, 19.5f, 12.5f, 43.5f, 50.5f, 2.85f, 12.5f, 50.5f);
        float d2 = sd_bar(x, y, 43.5f, 12.5f, 19.5f, 50.5f, 2.85f, 12.5f, 50.5f);
        return fmin2(d1, d2);
    }
    case X3_SYMBOL_TRIANGLE: { /* Y */
        float left = fmax2(sd_bar(x, y, 19.5f, 12.5f, 31.5f, 33.5f, 2.85f, 12.5f, 34.0f), x - 31.5f);
        float right = fmax2(sd_bar(x, y, 43.5f, 12.5f, 31.5f, 33.5f, 2.85f, 12.5f, 34.0f), 31.5f - x);
        float stem = sd_box(x, y, 28.5f, 34.5f, 32.5f, 50.5f);
        return fmin2(fmin2(left, right), stem);
    }
    default: return 1.0f;
    }
}

static float block_original_sdf(int draw_circle, float x, float y) {
    if (draw_circle) {
        float dx = x - 31.5f, dy = y - 31.5f;
        return fabsf(sqrtf(dx * dx + dy * dy) - 15.5f) - 3.2f;
    }
    {
        float d1 = sd_bar(x, y, 18.5f, 16.5f, 44.5f, 46.5f, 3.2f, 15.5f, 47.5f);
        float d2 = sd_bar(x, y, 44.5f, 16.5f, 18.5f, 46.5f, 3.2f, 15.5f, 47.5f);
        return fmin2(d1, d2);
    }
}

int x3_symbols_paint_block(int button, unsigned char *rgba, int width, int height) {
    const int swap_only = symbols_original_swap_only();
    const int effective = swap_face(button);
    Image image;
    Color bg, fg;
    int x0 = 5, x1 = width - 6, y0 = 5, y1 = height - 10;
    int best_luma, x, y;

    if (!rgba || width < 16 || height < 16 || button < X3_SYMBOL_CIRCLE || button > X3_SYMBOL_TRIANGLE)
        return 0;
    if (swap_only && button != X3_SYMBOL_CIRCLE && button != X3_SYMBOL_CROSS)
        return 0;
    image.rgba = rgba;
    image.width = width;
    image.height = height;
    bg = pixel(&image, 0, 0);
    fg = bg;
    best_luma = luma(bg);
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++) {
            Color c = pixel(&image, x, y);
            int lv = luma(c);
            if (lv > best_luma) {
                best_luma = lv;
                fg = c;
            }
        }
    if (best_luma <= luma(bg))
        return 0;
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++) {
            int hits = 0, iy, ix;
            float cov;
            Color c;

            for (iy = 0; iy < 4; iy++) {
                float py = ((float)y + ((float)iy + 0.5f) * 0.25f) * 64.0f / (float)height - 0.5f;
                for (ix = 0; ix < 4; ix++) {
                    float px = ((float)x + ((float)ix + 0.5f) * 0.25f) * 64.0f / (float)width - 0.5f;
                    const float d = swap_only ? block_original_sdf(button == X3_SYMBOL_CROSS, px, py)
                                              : block_letter_sdf(effective, px, py);
                    if (d <= 0.0f)
                        hits++;
                }
            }
            cov = (float)hits / 16.0f;
            c.r = (int)((float)bg.r + (float)(fg.r - bg.r) * cov + 0.5f);
            c.g = (int)((float)bg.g + (float)(fg.g - bg.g) * cov + 0.5f);
            c.b = (int)((float)bg.b + (float)(fg.b - bg.b) * cov + 0.5f);
            c.a = bg.a;
            put(&image, x, y, c);
        }
    return 1;
}

typedef struct BlockEntry {
    const char *twin_path;
    const char *xbox_path;
    int button;
    uint8_t key[16];
    int valid;
} BlockEntry;

static BlockEntry blockEntries[4] = {
    {"twin:mg1\\com\\ModelExt\\gimic01.txy#0", "mg1\\com\\ModelExt\\gimic01.txy#0#xbox", X3_SYMBOL_TRIANGLE, {0}, 0},
    {"twin:mg1\\com\\ModelExt\\gimic02.txy#0", "mg1\\com\\ModelExt\\gimic02.txy#0#xbox", X3_SYMBOL_CIRCLE, {0}, 0},
    {"twin:mg1\\com\\ModelExt\\gimic03.txy#0", "mg1\\com\\ModelExt\\gimic03.txy#0#xbox", X3_SYMBOL_CROSS, {0}, 0},
    {"twin:mg1\\com\\ModelExt\\gimic04.txy#0", "mg1\\com\\ModelExt\\gimic04.txy#0#xbox", X3_SYMBOL_SQUARE, {0}, 0},
};
static ZfsSystem *blockFiles;

static uint32_t read_u16(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static uint32_t read_u32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t read_u64(const unsigned char *p) {
    return (uint64_t)read_u32(p) | (uint64_t)read_u32(p + 4) << 32;
}

static void downsample_levels(unsigned char *pixels, uint32_t width, uint32_t height, uint32_t levels) {
    unsigned char *src = pixels;
    uint32_t sw = width, sh = height, level;

    for (level = 1; level <= levels; level++) {
        uint32_t dw = sw > 1 ? sw >> 1 : 1, dh = sh > 1 ? sh >> 1 : 1;
        unsigned char *dst = src + (size_t)sw * (size_t)sh * 4;
        uint32_t y, x;

        for (y = 0; y < dh; y++) {
            uint32_t sy0 = y * 2, sy1 = sy0 + 1 < sh ? sy0 + 1 : sy0;
            for (x = 0; x < dw; x++) {
                uint32_t sx0 = x * 2, sx1 = sx0 + 1 < sw ? sx0 + 1 : sx0;
                const unsigned char *p00 = src + ((size_t)sy0 * sw + sx0) * 4;
                const unsigned char *p10 = src + ((size_t)sy0 * sw + sx1) * 4;
                const unsigned char *p01 = src + ((size_t)sy1 * sw + sx0) * 4;
                const unsigned char *p11 = src + ((size_t)sy1 * sw + sx1) * 4;
                unsigned char *out = dst + ((size_t)y * dw + x) * 4;
                int ch;
                for (ch = 0; ch < 4; ch++)
                    out[ch] = (unsigned char)((p00[ch] + p10[ch] + p01[ch] + p11[ch] + 2) / 4);
            }
        }
        src = dst;
        sw = dw;
        sh = dh;
    }
}

static void block_resolve_keys(ZfsSystem *files) {
    int i;
    if (blockFiles == files)
        return;
    blockFiles = files;
    for (i = 0; i < COUNT(blockEntries); i++) {
        ZfsFile *file = zfs_open(files, blockEntries[i].twin_path);
        blockEntries[i].valid = 0;
        if (file) {
            if (zfs_size(file) == 16 && zfs_read(file, 0, blockEntries[i].key, 16) == Z_OK)
                blockEntries[i].valid = 1;
            zfs_close(file);
        }
    }
}

ZrTextureSet *x3_symbols_model_set(ZrContext *context, ZfsSystem *files, const uint8_t key[16]) {
    const int swap_only = symbols_original_swap_only();
    const BlockEntry *entry = 0;
    const void *data = 0;
    size_t size = 0;
    unsigned char *copy;
    ZrTextureSet *set = 0;
    uint32_t version, count, width, height, format, levels;
    uint64_t offset, total_bytes;
    int i;

    if (!context || !files || !key)
        return 0;
    block_resolve_keys(files);
    for (i = 0; i < COUNT(blockEntries); i++)
        if (blockEntries[i].valid && memcmp(blockEntries[i].key, key, 16) == 0) {
            entry = &blockEntries[i];
            break;
        }
    if (!entry)
        return 0;
    if (swap_only) {
        const int wanted = entry->button == X3_SYMBOL_CIRCLE  ? X3_SYMBOL_CROSS
                           : entry->button == X3_SYMBOL_CROSS ? X3_SYMBOL_CIRCLE
                                                              : -1;
        const BlockEntry *peer = 0;
        if (wanted < 0)
            return 0;
        for (i = 0; i < COUNT(blockEntries); i++)
            if (blockEntries[i].valid && blockEntries[i].button == wanted) {
                peer = &blockEntries[i];
                break;
            }
        if (!peer || zfs_twin_open(files, peer->key, &data, &size) != Z_OK || !data) {
            if (data)
                zfs_twin_release(files, data);
            return 0;
        }
        set = zr_texture_set_open_memory(context, data, size);
        if (set) {
            char path[96];
            snprintf(path, sizeof(path), "%s#swap", entry->twin_path + 5);
            zr_texture_set_set_path(set, path);
        }
        zfs_twin_release(files, data);
        return set;
    }
    if (zfs_twin_open(files, key, &data, &size) != Z_OK || !data || size < 32 + 48) {
        if (data)
            zfs_twin_release(files, data);
        return 0;
    }
    copy = malloc(size);
    if (!copy) {
        zfs_twin_release(files, data);
        return 0;
    }
    memcpy(copy, data, size);
    version = read_u32(copy + 4);
    count = read_u32(copy + 28);
    if (read_u32(copy) == 0x3158545Au && (version == 1 || version == 2) && count >= 1 &&
        (uint64_t)count * 48 <= size - 32) {
        const unsigned char *rec = copy + 32;
        width = read_u16(rec);
        height = read_u16(rec + 2);
        format = read_u32(rec + 4);
        levels = version == 2 ? read_u32(rec + 8) : 0;
        offset = read_u64(rec + 16);
        total_bytes = 0;
        if (levels <= 6) {
            uint32_t level;
            for (level = 0; level <= levels; level++) {
                uint32_t lw = width >> level ? width >> level : 1;
                uint32_t lh = height >> level ? height >> level : 1;
                total_bytes += (uint64_t)lw * (uint64_t)lh * 4;
            }
        }
        if (format == 3 && width > 0 && height > 0 && levels <= 6 && offset <= size && total_bytes <= size - offset &&
            x3_symbols_paint_block(entry->button, copy + (size_t)offset, (int)width, (int)height)) {
            if (levels > 0)
                downsample_levels(copy + (size_t)offset, width, height, levels);
            set = zr_texture_set_open_memory(context, copy, size);
            if (set) {
                char path[96];
                snprintf(path, sizeof(path), "%s%s", entry->twin_path + 5,
                         symbols_swap() ? "#xbox-swap" : "#xbox");
                zr_texture_set_set_path(set, path);
            }
        }
    }
    free(copy);
    zfs_twin_release(files, data);
    return set;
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
 * next), as the character or as the escape of two characters that the talk texts write, and the
 * "to" then keeps a line break of the same form in its place, so the text keeps its lines. A "to" is
 * never longer than its "from", so a text never grows. A tag between angle brackets is kept as it
 * is: the talk texts name the pictures of the buttons that way (<L1>), and the code that draws
 * them reads the names. */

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
    const char *source = x3_text(X3_TEXT_MAIN_BUTTON_SYMBOLS_XBOX_WORDS);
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

/* The line break at text + at: 1 for the character, 2 for the escape of two characters that the talk texts write
 * (a backslash and an n), 0 for none. */
static int break_at(const unsigned char *text, size_t length, size_t at) {
    if (at < length && text[at] == '\n')
        return 1;
    return at + 1 < length && text[at] == '\\' && text[at + 1] == 'n' ? 2 : 0;
}

/* Writes the to of a pair whose match of from crossed a line break at out + o and returns its
 * length: the break goes before as many of the last words of to as followed it in the text, or
 * before the whole of to when to has fewer words. Then the space before to, when there is one,
 * becomes the break, so that the line before does not end with a space. The break is written as
 * the text wrote it. */
static int words_write_broken(const WordPair *pair, const unsigned char *match, size_t matched, unsigned char *out,
                              size_t o, size_t size, size_t *written) {
    size_t i, words_after = 1;
    int form = 0;

    for (i = 0; i < matched; i++) {
        if (!form) {
            form = break_at(match, matched, i);
            i += form == 2 ? 1 : 0;
        } else if (match[i] == ' ') {
            words_after++;
        }
    }
    /* The space of to that has words_after words after it. */
    for (i = (size_t)pair->to_length; i-- > 0;) {
        if (pair->to[i] == ' ' && --words_after == 0) {
            size_t needed = (size_t)pair->to_length - 1 + (size_t)form;
            if (needed >= size - o)
                return 0;
            memcpy(out + o, pair->to, i);
            if (form == 2) {
                out[o + i] = '\\';
                out[o + i + 1] = 'n';
            } else {
                out[o + i] = '\n';
            }
            memcpy(out + o + i + (size_t)form, pair->to + i + 1, (size_t)pair->to_length - i - 1);
            *written = needed;
            return 1;
        }
    }
    if (o > 0 && out[o - 1] == ' ') {
        if (form == 2) {
            size_t needed = (size_t)pair->to_length + 1;
            if (needed >= size - o)
                return 0;
            out[o - 1] = '\\';
            out[o] = 'n';
            memcpy(out + o + 1, pair->to, (size_t)pair->to_length);
            *written = needed;
            return 1;
        }
        if ((size_t)pair->to_length >= size - o)
            return 0;
        out[o - 1] = '\n';
        memcpy(out + o, pair->to, (size_t)pair->to_length);
        *written = (size_t)pair->to_length;
        return 1;
    }
    if ((size_t)pair->to_length >= size - o)
        return 0;
    memcpy(out + o, pair->to, (size_t)pair->to_length);
    *written = (size_t)pair->to_length;
    return 1;
}

/* The number of bytes of text from at that the pair matches, or 0. */
static size_t pair_match(const WordPair *pair, const unsigned char *text, size_t length, size_t at) {
    size_t i = at;
    int p;

    /* The n of a line break written as an escape ends the line before, it is no letter of a word. */
    if (at > 0 && word_character(pair->from[0]) && word_character(text[at - 1]) &&
        !(at > 1 && break_at(text, length, at - 2) == 2))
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
        if (pair->from[p] == ' ' && break_at(text, length, i)) {
            i += (size_t)break_at(text, length, i);
            continue;
        }
        if (text[i] != (unsigned char)pair->from[p])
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
                          size_t *out_shown) {
    size_t i = 0, o = 0;
    int mapped = 0;

    words_read();
    while (i < length && o + 1 < size) {
        size_t matched = 0;
        int k;

        if (!mapped && shown <= i) {
            *out_shown = o;
            mapped = 1;
        }
        if (text[i] == '<') {
            /* A tag of the talk texts, which the code that draws them reads by its name (<L1> is a picture): kept
             * as it is. A tag is short and has no space in it. */
            size_t close = i + 1;
            while (close < length && close - i <= 12 && text[close] != '>' && text[close] > ' ')
                close++;
            if (close < length && text[close] == '>') {
                while (i <= close && o + 1 < size)
                    out[o++] = text[i++];
                continue;
            }
        }
        if (text[i] >= 0x80) {
            /* A character of two bytes. */
            out[o++] = text[i++];
            if (i < length && o + 1 < size)
                out[o++] = text[i++];
            continue;
        }
        for (k = 0; k < words.count && !matched; k++) {
            matched = pair_match(&words.pairs[k], text, length, i);
            if (matched) {
                const WordPair *pair = &words.pairs[k];
                size_t broken = 0, b;
                for (b = 0; b < matched && !broken; b++)
                    broken = (size_t)break_at(text + i, matched, b);
                if (broken) {
                    size_t written = 0;
                    if (!words_write_broken(pair, text + i, matched, out, o, size, &written)) {
                        i = length;
                        break;
                    }
                    if (!mapped && shown < i + matched) {
                        *out_shown =
                            o + words_shown_part(text + i, matched, pair->to, (size_t)pair->to_length, shown - i);
                        mapped = 1;
                    }
                    o += written;
                    i += matched;
                } else {
                    if ((size_t)pair->to_length >= size - o) {
                        i = length;
                        break;
                    }
                    if (!mapped && shown < i + matched) {
                        *out_shown =
                            o + words_shown_part(text + i, matched, pair->to, (size_t)pair->to_length, shown - i);
                        mapped = 1;
                    }
                    memcpy(out + o, pair->to, (size_t)pair->to_length);
                    o += (size_t)pair->to_length;
                    i += matched;
                }
            }
        }
        if (!matched)
            out[o++] = text[i++];
    }
    out[o] = 0;
    if (!mapped)
        *out_shown = o;
    return o;
}

static size_t words_passthrough(const char *text, size_t length, size_t shown, char *out, size_t size,
                                size_t *out_shown) {
    size_t copy = length < size - 1 ? length : size - 1;
    memcpy(out, text, copy);
    out[copy] = 0;
    if (out_shown)
        *out_shown = shown < copy ? shown : copy;
    return copy;
}

size_t x3_symbols_words(const char *text, size_t length, char *out, size_t size) {
    size_t shown;
    if (!text || !out || size == 0)
        return 0;
    if (symbols_original_swap_only())
        return words_passthrough(text, length, length, out, size, &shown);
    return words_apply((const unsigned char *)text, length, length, (unsigned char *)out, size, &shown);
}

size_t x3_symbols_words_shown(const char *text, size_t length, size_t shown, char *out, size_t size,
                              size_t *out_shown) {
    if (!text || !out || size == 0 || !out_shown)
        return 0;
    if (symbols_original_swap_only())
        return words_passthrough(text, length, shown, out, size, out_shown);
    return words_apply((const unsigned char *)text, length, shown, (unsigned char *)out, size, out_shown);
}
