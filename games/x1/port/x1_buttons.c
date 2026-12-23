/* The button symbols that Episode I shows, see x1_buttons.h. */
#include "x1_buttons.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "x1_debug_text.h"
#include "x1_font.h"
#include "x1_frame.h"
#include "zohar/zi.h"

static int buttons_xbox_set(void) {
    return zi_button_symbols() == ZI_SYMBOLS_XBOX;
}

static int buttons_swap(void) {
    return zi_swap_confirm() ? 1 : 0;
}

static int buttons_original_swap_only(void) {
    return !buttons_xbox_set() && buttons_swap();
}

int x1_buttons_xbox(void) {
    return (buttons_xbox_set() ? 1 : 0) | (buttons_swap() ? 2 : 0);
}

/* The Xbox buttons, in the order of their glyph cells. */
enum { BUTTON_A, BUTTON_B, BUTTON_X, BUTTON_Y };

static int swap_button(int button, int swap) {
    if (!swap)
        return button;
    if (button == BUTTON_A)
        return BUTTON_B;
    if (button == BUTTON_B)
        return BUTTON_A;
    return button;
}

/* Two-byte codes of the font: the shapes of the face buttons and the full-width space. */
#define CODE_CROSS 0xA1DFu
#define CODE_CIRCLE 0xA1FBu
#define CODE_SQUARE 0xA2A2u
#define CODE_TRIANGLE 0xA2A4u
#define CODE_WIDE_SPACE 0xA1A1u
#define FONT_CODE_COLOR 12

/* ---- Texts ---------------------------------------------------------------------------------- */

static int lower(int c) {
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

static int is_alnum(int c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

/* The two-byte code at p, or 0. */
static unsigned int code_at(const unsigned char *p) {
    return p[0] >= 0xA1 && p[1] >= 0xA1 ? (unsigned int)p[0] << 8 | p[1] : 0;
}

/* The Xbox button of the face button shape at p, by position, or -1. */
static int shape_button(const unsigned char *p) {
    switch (code_at(p)) {
    case CODE_CROSS: return BUTTON_A;
    case CODE_CIRCLE: return BUTTON_B;
    case CODE_SQUARE: return BUTTON_X;
    case CODE_TRIANGLE: return BUTTON_Y;
    default: return -1;
    }
}

/* The two-byte codes that the font's tables of English characters (main/xgl_font.c ascii2euc and
 * ascii2eucJapan) give the signs the rules read. The message windows store a text's characters
 * as these codes. */
static const struct {
    unsigned int code;
    char ascii;
} wide_signs[] = {
    {0xD1D4u, '/'}, {0xD1BAu, ','}, {0xD2A8u, '&'}, {0xA1BFu, '/'}, {0xA1A4u, ','}, {0xA1F5u, '&'},
};

/* The character at p as ASCII: a byte of ASCII, or the two-byte code of a letter, digit, space or
 * sign, as the message windows store a text. *size receives its bytes (0 at the end of the text).
 * 0 for anything else, control codes included. */
static int char_at(const unsigned char *p, size_t *size) {
    const unsigned int code = code_at(p);
    size_t i;

    if (code == 0) {
        *size = *p != 0;
        return *p >= 32 && *p < 0x80 ? *p : 0;
    }
    *size = 2;
    if (code >= 0xA3B0u && code <= 0xA3B9u)
        return '0' + (int)(code - 0xA3B0u);
    if (code >= 0xA3C1u && code <= 0xA3DAu)
        return 'A' + (int)(code - 0xA3C1u);
    if (code >= 0xA3E1u && code <= 0xA3FAu)
        return 'a' + (int)(code - 0xA3E1u);
    if (code == CODE_WIDE_SPACE)
        return ' ';
    for (i = 0; i < sizeof(wide_signs) / sizeof(wide_signs[0]); i++)
        if (wide_signs[i].code == code)
            return wide_signs[i].ascii;
    return 0;
}

/* The bytes of the word (letters and digits) at p, and its characters in *count. */
static size_t word_bytes(const unsigned char *p, size_t *count) {
    size_t bytes = 0, size, n = 0;

    while (is_alnum(char_at(p + bytes, &size))) {
        bytes += size;
        n++;
    }
    if (count)
        *count = n;
    return bytes;
}

/* True when the word at p is the given word (in small letters), in any case and either encoding. */
static int word_is(const unsigned char *p, const char *word) {
    size_t size, i;

    for (i = 0; word[i] != 0; i++) {
        if (lower(char_at(p, &size)) != word[i])
            return 0;
        p += size;
    }
    return !is_alnum(char_at(p, &size));
}

/* True when the text from p to its end is a part of the given word (in small letters) that a
 * message window has typed so far: its first letters, at least one. */
static int word_begun(const unsigned char *p, const char *word) {
    size_t size, i;

    for (i = 0; *p != 0; i++) {
        if (word[i] == 0 || lower(char_at(p, &size)) != word[i])
            return 0;
        p += size;
    }
    return i > 0;
}

/* The shoulder and stick buttons the texts name as words, with their Xbox names. */
static const char *const shoulder_words[][2] = {
    {"l1", "LB"}, {"r1", "RB"}, {"l2", "LT"}, {"r2", "RT"}, {"l3", "LS"}, {"r3", "RS"},
};
#define SHOULDER_WORDS (sizeof(shoulder_words) / sizeof(shoulder_words[0]))

/* The shoulder button the word at p names, written with a capital as the texts write it, or -1. */
static int shoulder_word(const unsigned char *p) {
    size_t i, size;
    const int first = char_at(p, &size);

    if (first != 'L' && first != 'R')
        return -1;
    for (i = 0; i < SHOULDER_WORDS; i++)
        if (word_is(p, shoulder_words[i][0]))
            return (int)i;
    return -1;
}

/* "Button" or "Buttons" in any case, or the Japanese word for button. */
static int button_word(const unsigned char *p) {
    static const unsigned char japanese[] = {0xA5, 0xDC, 0xA5, 0xBF, 0xA5, 0xF3};

    if (word_is(p, "button") || word_is(p, "buttons"))
        return 1;
    return memcmp(p, japanese, sizeof(japanese)) == 0;
}

/* Steps over spaces, line breaks and control codes. */
static const unsigned char *skip_gap(const unsigned char *p) {
    size_t size;

    for (;;) {
        if (*p == '\n')
            p++;
        else if (char_at(p, &size) == ' ')
            p += size;
        else if (*p != 0 && *p < 32)
            p += 1 + x1_debug_text_operands(p);
        else
            return p;
    }
}

/* What follows a button's name. FOLLOWS_BUTTON: the word Button ends a list of button names ("the
 * L1 and R1 Buttons", "the R1/L1 Buttons", "the {colour}○ Button"). FOLLOWS_BUTTON_BEGUN: the
 * text ends inside such a word, as a message window shows a line while it types it. FOLLOWS_END:
 * the text ends first, or inside a word of the list (a message window prints each line alone, and
 * a line may end between a name and its word). FOLLOWS_NOTHING otherwise. */
enum { FOLLOWS_NOTHING, FOLLOWS_BUTTON, FOLLOWS_END, FOLLOWS_BUTTON_BEGUN };

static int button_list_follows(const unsigned char *p) {
    int step;

    for (step = 0; step < 16; step++) {
        size_t size;
        int c;

        p = skip_gap(p);
        if (*p == 0)
            return FOLLOWS_END;
        if (button_word(p))
            return FOLLOWS_BUTTON;
        if (word_begun(p, "buttons"))
            return FOLLOWS_BUTTON_BEGUN;
        c = char_at(p, &size);
        if (c == '/' || c == ',' || c == '&') {
            p += size;
            continue;
        }
        if (shape_button(p) >= 0) {
            p += 2;
            continue;
        }
        if (word_is(p, "and") || word_is(p, "or") || shoulder_word(p) >= 0) {
            p += word_bytes(p, 0);
            continue;
        }
        if (word_begun(p, "and") || word_begun(p, "or") || word_begun(p, "l1") || word_begun(p, "r1"))
            return FOLLOWS_END;
        return FOLLOWS_NOTHING;
    }
    return FOLLOWS_NOTHING;
}

/* True when the word Button follows or is being typed. */
static int button_follows(const unsigned char *p) {
    const int follows = button_list_follows(p);

    return follows == FOLLOWS_BUTTON || follows == FOLLOWS_BUTTON_BEGUN;
}

/* The colour of an Xbox button made from the colour the original gave the shape at its place:
 * the strongest and the weakest of its three values, arranged as green, red, blue or yellow. The
 * brightness and the saturation of each place's palette stay as they were. */
static void button_colour(int button, unsigned char *rgb) {
    unsigned char high = rgb[0], low = rgb[0];
    int i;

    for (i = 1; i < 3; i++) {
        if (rgb[i] > high)
            high = rgb[i];
        if (rgb[i] < low)
            low = rgb[i];
    }
    rgb[0] = button == BUTTON_B || button == BUTTON_Y ? high : low;
    rgb[1] = button == BUTTON_A || button == BUTTON_Y ? high : low;
    rgb[2] = button == BUTTON_X ? high : low;
}

/* The colour of an original PS2 face button after swapping Cross and Circle: Circle red, Cross
 * blue, keeping the brightness and saturation of the original colour code. */
static void original_button_colour(unsigned int code, unsigned char *rgb) {
    unsigned char high = rgb[0], low = rgb[0];
    int i;

    for (i = 1; i < 3; i++) {
        if (rgb[i] > high)
            high = rgb[i];
        if (rgb[i] < low)
            low = rgb[i];
    }
    if (code == CODE_CIRCLE) {
        rgb[0] = high;
        rgb[1] = low;
        rgb[2] = low;
    } else if (code == CODE_CROSS) {
        rgb[0] = low;
        rgb[1] = low;
        rgb[2] = high;
    }
}

/* Writes the given word in the case pattern of the word of count characters at model: all
 * capitals, a capital first, or all small letters. A model stored as two-byte codes gives the word
 * in them. */
static unsigned char *put_cased(unsigned char *out, const char *word, const unsigned char *model, size_t count) {
    size_t size, i;
    const int wide = code_at(model) != 0;
    const int first = char_at(model, &size);
    int all_capitals = 1;
    const unsigned char *p = model;

    for (i = 0; i < count; i++) {
        const int c = char_at(p, &size);

        if (c >= 'a' && c <= 'z')
            all_capitals = 0;
        p += size;
    }
    for (i = 0; word[i] != 0; i++) {
        int c = (unsigned char)word[i];

        if (all_capitals || (i == 0 && first >= 'A' && first <= 'Z'))
            c = c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c;
        else
            c = lower(c);
        if (wide) {
            const unsigned int code = c >= '0' && c <= '9'   ? 0xA3B0u + (unsigned int)(c - '0')
                                      : c >= 'A' && c <= 'Z' ? 0xA3C1u + (unsigned int)(c - 'A')
                                                             : 0xA3E1u + (unsigned int)(c - 'a');
            *out++ = (unsigned char)(code >> 8);
            *out++ = (unsigned char)code;
        } else {
            *out++ = (unsigned char)c;
        }
    }
    return out;
}

/* The bytes put_cased writes for the given word after the model at p. */
static size_t cased_bytes(const char *word, const unsigned char *model) {
    return strlen(word) * (code_at(model) != 0 ? 2 : 1);
}

static const char *rewrite_text(const char *text, char *buffer, size_t size, int xbox, int swap) {
    const unsigned char *p = (const unsigned char *)text;
    unsigned char *out = (unsigned char *)buffer;
    unsigned char *end;
    /* The operands of a colour code written just before, which a shape behind it takes. */
    unsigned char *colour = 0;
    /* The word before, when only spaces and control codes lie between it and here. */
    const unsigned char *last_word = 0;
    /* Shapes still to come of a run of different shapes: a button sequence such as a tech
     * attack's. A run of one shape is a placeholder of a hidden word ("○○○○G"). */
    int run = 0;
    int changed = 0;

    if (!text || !buffer || size < 2 || (!xbox && !swap))
        return text;
    end = out + size - 1;
    while (*p != 0) {
        size_t char_size;
        int c;

        if (*p < 32) {
            size_t length = 1 + x1_debug_text_operands(p);

            if ((size_t)(end - out) < length)
                return text;
            memcpy(out, p, length);
            colour = *p == FONT_CODE_COLOR && length == 4 ? out + 1 : 0;
            out += length;
            p += length;
            continue;
        }
        c = char_at(p, &char_size);
        if (code_at(p) != 0 && c == 0) {
            int button = shape_button(p);

            if ((size_t)(end - out) < 2)
                return text;
            if (button >= 0 && run == 0) {
                const unsigned char *q = p;
                unsigned int shapes = 0;
                int count = 0;

                while (shape_button(q) >= 0) {
                    shapes |= 1u << shape_button(q);
                    count++;
                    q += 2;
                }
                if (count >= 2 && (shapes & (shapes - 1)) != 0)
                    run = count;
            }
            if (button >= 0 && run == 0 && !colour &&
                !(last_word && (word_is(last_word, "press") || word_is(last_word, "the"))) && !button_follows(p + 2))
                button = -1;
            if (run > 0)
                run--;
            if (button >= 0 && xbox) {
                const int target = swap_button(button, swap);
                const unsigned int code = X1_BUTTONS_GLYPH_FIRST + (unsigned int)target;

                out[0] = (unsigned char)(code >> 8);
                out[1] = (unsigned char)code;
                if (colour)
                    button_colour(target, colour);
                changed = 1;
            } else if (button >= 0 && swap && (button == BUTTON_A || button == BUTTON_B)) {
                const unsigned int code = button == BUTTON_A ? CODE_CIRCLE : CODE_CROSS;

                out[0] = (unsigned char)(code >> 8);
                out[1] = (unsigned char)code;
                if (colour)
                    original_button_colour(code, colour);
                changed = 1;
            } else {
                out[0] = p[0];
                out[1] = p[1];
            }
            last_word = 0;
            out += 2;
            p += 2;
            colour = 0;
            continue;
        }
        colour = 0;
        run = 0;
        if (is_alnum(c)) {
            const unsigned char *word = p;
            size_t count;
            const size_t length = word_bytes(p, &count);
            const unsigned char *next = p + length;
            const int shoulder = xbox ? shoulder_word(word) : -1;
            size_t space = 0;
            const int spaced = *next == '\n' || char_at(next, &space) == ' ';
            const unsigned char *second = spaced ? next + (*next == '\n' ? 1 : space) : next;

            if ((size_t)(end - out) < length)
                return text;
            if (xbox && shoulder >= 0 && button_list_follows(next) != FOLLOWS_NOTHING) {
                out = put_cased(out, shoulder_words[shoulder][1], word, count);
                changed = 1;
            } else if (word_is(word, "x") && button_follows(next)) {
                /* The cross, which one line writes as the full-width letter X. */
                const unsigned int code =
                    xbox ? X1_BUTTONS_GLYPH_FIRST + (unsigned int)swap_button(BUTTON_A, swap) : CODE_CIRCLE;

                if ((size_t)(end - out) < 2)
                    return text;
                out[0] = (unsigned char)(code >> 8);
                out[1] = (unsigned char)code;
                out += 2;
                changed = 1;
            } else if (xbox && word_is(word, "select") && button_follows(next)) {
                out = put_cased(out, "back", word, count);
                changed = 1;
            } else if (xbox && word_is(word, "analog") &&
                       (*next == 0 || (spaced && (*second == 0 || word_is(second, "stick") ||
                                                  word_is(second, "sticks") || word_begun(second, "sticks"))))) {
                /* "Left Analog Stick": the Xbox controller's sticks are just sticks. While a
                 * message window types the words, the stick is taken as coming. */
                next = second;
                changed = 1;
            } else if (xbox && word_is(word, "directional") && spaced &&
                       (word_is(second, "button") || word_is(second, "buttons") || word_begun(second, "buttons"))) {
                /* "Directional Buttons", which the help pages may break between the two words. */
                size_t second_count;
                const size_t second_length = word_bytes(second, &second_count);

                if ((size_t)(end - out) < (size_t)(second - word) + cased_bytes("pad", second))
                    return text;
                memcpy(out, word, (size_t)(second - word));
                out += second - word;
                out = put_cased(out, "pad", second, second_count);
                next = second + second_length;
                changed = 1;
            } else {
                memcpy(out, word, length);
                out += length;
            }
            last_word = word;
            p = next;
            continue;
        }
        if ((size_t)(end - out) < char_size)
            return text;
        if (c != ' ')
            last_word = 0;
        memcpy(out, p, char_size);
        out += char_size;
        p += char_size;
    }
    *out = 0;
    return changed ? buffer : text;
}

const char *x1_buttons_text_xbox(const char *text, char *buffer, size_t size) {
    return rewrite_text(text, buffer, size, 1, buttons_swap());
}

const char *x1_buttons_text(const char *text, char *buffer, size_t size) {
    if (!text || !x1_buttons_xbox())
        return text;
    return rewrite_text(text, buffer, size, buttons_xbox_set(), buttons_swap());
}

/* ---- The glyphs of the font ----------------------------------------------------------------- */

/*
 * A glyph is a ring with the button's letter inside, drawn in thin lines as the font draws its
 * own shapes: a one-pixel line with a lighter edge where it crosses pixels at a slant. The ring
 * stands on the rows of the font's circle (rows 5 to 19 of the cell) and is a little wider than
 * that circle, to leave the letter room. Lines are given in pixels of the cell, the letters as segments.
 */
#define RING_CENTER_X 9.5f
#define RING_CENTER_Y 12.0f
#define RING_RADIUS_X 6.0f
#define RING_RADIUS_Y 7.5f
/* Half the width of a line, and the share of a pixel's samples inside a line that makes it a
 * full or a light pixel. */
#define LINE_HALF_WIDTH 0.5f
#define FULL_SHARE 0.55f
#define LIGHT_SHARE 0.2f
#define SAMPLES 4

typedef struct Segment {
    float x0, y0, x1, y1;
} Segment;

/* The letters in a box of 0 to 1 each way, as segments. A is as wide as its box, the others a
 * little narrower, as letters of one height are. */
static const Segment letter_a[] = {{0.5f, 0.0f, 0.0f, 1.0f}, {0.5f, 0.0f, 1.0f, 1.0f}, {0.22f, 0.64f, 0.78f, 0.64f}};
static const Segment letter_b[] = {
    {0.17f, 0.0f, 0.17f, 1.0f},   {0.17f, 0.0f, 0.67f, 0.0f},   {0.67f, 0.0f, 0.83f, 0.14f},
    {0.83f, 0.14f, 0.83f, 0.29f}, {0.83f, 0.29f, 0.67f, 0.43f}, {0.17f, 0.43f, 0.67f, 0.43f},
    {0.67f, 0.43f, 0.88f, 0.61f}, {0.88f, 0.61f, 0.88f, 0.83f}, {0.88f, 0.83f, 0.67f, 1.0f},
    {0.17f, 1.0f, 0.67f, 1.0f},
};
static const Segment letter_x[] = {{0.08f, 0.0f, 0.92f, 1.0f}, {0.92f, 0.0f, 0.08f, 1.0f}};
static const Segment letter_y[] = {{0.08f, 0.0f, 0.5f, 0.5f}, {0.92f, 0.0f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f, 1.0f}};

static const struct {
    const Segment *segments;
    int count;
} letters[X1_BUTTONS_GLYPH_COUNT] = {
    {letter_a, sizeof(letter_a) / sizeof(letter_a[0])},
    {letter_b, sizeof(letter_b) / sizeof(letter_b[0])},
    {letter_x, sizeof(letter_x) / sizeof(letter_x[0])},
    {letter_y, sizeof(letter_y) / sizeof(letter_y[0])},
};

/* A box in pixels: left, top, right, bottom. */
typedef struct Box {
    float left, top, right, bottom;
} Box;

/* The box of the letters in a glyph cell of the font. */
static const Box glyph_letter_box = {6.5f, 8.5f, 12.5f, 15.5f};

static float segment_distance(const Segment *s, float x, float y) {
    const float dx = s->x1 - s->x0;
    const float dy = s->y1 - s->y0;
    const float length = dx * dx + dy * dy;
    float t = length > 0.0f ? ((x - s->x0) * dx + (y - s->y0) * dy) / length : 0.0f;

    if (t < 0.0f)
        t = 0.0f;
    if (t > 1.0f)
        t = 1.0f;
    return hypotf(x - (s->x0 + t * dx), y - (s->y0 + t * dy));
}

/* Distance from the nearest line of a button's letter drawn in `box`. */
static float letter_distance(int button, const Box *box, float x, float y) {
    const float width = box->right - box->left;
    const float height = box->bottom - box->top;
    float distance = 1e9f;
    int i;

    for (i = 0; i < letters[button].count; i++) {
        const Segment *unit = &letters[button].segments[i];
        const Segment s = {box->left + unit->x0 * width, box->top + unit->y0 * height, box->left + unit->x1 * width,
                           box->top + unit->y1 * height};
        const float d = segment_distance(&s, x, y);

        if (d < distance)
            distance = d;
    }
    return distance;
}

/* Distance from the nearest line of a PS2 Circle (draw_circle != 0) or PS2 Cross (draw_circle == 0)
 * inscribed in a square centered inside `box`. */
static float original_shape_distance(int draw_circle, const Box *box, float x, float y) {
    const float cx = 0.5f * (box->left + box->right);
    const float cy = 0.5f * (box->top + box->bottom);
    const float bw = box->right - box->left;
    const float bh = box->bottom - box->top;
    const float half = 0.5f * (bw < bh ? bw : bh);

    if (draw_circle)
        return fabsf(hypotf(x - cx, y - cy) - half);
    {
        const float r = half * 0.88f;
        const Segment s0 = {cx - r, cy - r, cx + r, cy + r};
        const Segment s1 = {cx + r, cy - r, cx - r, cy + r};
        const float d0 = segment_distance(&s0, x, y);
        const float d1 = segment_distance(&s1, x, y);

        return d0 < d1 ? d0 : d1;
    }
}

/* Distance from the ring's line: how far the point lies from the ellipse in its scaled radius,
 * divided by how fast that changes there, near enough for a ring this round. */
static float ring_distance(float x, float y) {
    const float dx = x - RING_CENTER_X;
    const float dy = y - RING_CENTER_Y;
    const float r = hypotf(dx / RING_RADIUS_X, dy / RING_RADIUS_Y);
    float slope;

    if (r <= 0.0f)
        return RING_RADIUS_X;
    slope = hypotf(dx / (RING_RADIUS_X * RING_RADIUS_X), dy / (RING_RADIUS_Y * RING_RADIUS_Y)) / r;
    return fabsf(r - 1.0f) / slope;
}

static unsigned char glyph_coverage[X1_BUTTONS_GLYPH_HEIGHT][X1_BUTTONS_GLYPH_WIDTH * X1_BUTTONS_GLYPH_COUNT];
static int glyphs_drawn;

static void draw_glyphs(void) {
    int cell, x, y, sx, sy;

    for (cell = 0; cell < X1_BUTTONS_GLYPH_COUNT; cell++) {
        for (y = 0; y < X1_BUTTONS_GLYPH_HEIGHT; y++) {
            for (x = 0; x < X1_BUTTONS_GLYPH_WIDTH; x++) {
                int inside = 0;
                float share;

                for (sy = 0; sy < SAMPLES; sy++) {
                    for (sx = 0; sx < SAMPLES; sx++) {
                        const float px = (float)x + ((float)sx + 0.5f) / SAMPLES;
                        const float py = (float)y + ((float)sy + 0.5f) / SAMPLES;
                        const float ring = ring_distance(px, py);
                        const float letter = letter_distance(cell, &glyph_letter_box, px, py);

                        inside += (ring < letter ? ring : letter) <= LINE_HALF_WIDTH;
                    }
                }
                share = (float)inside / (SAMPLES * SAMPLES);
                glyph_coverage[y][cell * X1_BUTTONS_GLYPH_WIDTH + x] = share >= FULL_SHARE    ? 255
                                                                       : share >= LIGHT_SHARE ? 85
                                                                                              : 0;
            }
        }
    }
    glyphs_drawn = 1;
}

int x1_buttons_glyph_cell(unsigned int code) {
    return code >= X1_BUTTONS_GLYPH_FIRST && code < X1_BUTTONS_GLYPH_FIRST + X1_BUTTONS_GLYPH_COUNT
               ? (int)(code - X1_BUTTONS_GLYPH_FIRST)
               : -1;
}

const unsigned char *x1_buttons_glyph_coverage(int *width, int *height) {
    if (!glyphs_drawn)
        draw_glyphs();
    if (width)
        *width = X1_BUTTONS_GLYPH_WIDTH * X1_BUTTONS_GLYPH_COUNT;
    if (height)
        *height = X1_BUTTONS_GLYPH_HEIGHT;
    return &glyph_coverage[0][0];
}

static struct {
    ZrContext *context;
    ZrImage *image;
    char path[72]; /* the twin's name it was made with */
} glyph_image;

ZrImage *x1_buttons_glyph_image(int *width, int *height) {
    const ZGameRunArgs *session = x1_frame_session();
    char name[sizeof(glyph_image.path)];
    int w, h;
    const unsigned char *coverage = x1_buttons_glyph_coverage(&w, &h);

    if (width)
        *width = w;
    if (height)
        *height = h;
    if (!session || !session->render)
        return 0;
    /* A twin of its own, the font's path with #xbox after it, so that a mod can replace the
     * glyphs. A font of another path, or a session's new context, makes the image again. */
    snprintf(name, sizeof(name), "%s#xbox", x1_font_twin_path() ? x1_font_twin_path() : "");
    if (glyph_image.context != session->render || strcmp(glyph_image.path, name) != 0) {
        if (glyph_image.image && glyph_image.context == session->render)
            zr_image_destroy(glyph_image.image);
        glyph_image.image = 0;
    }
    if (!glyph_image.image) {
        unsigned char *rgba = malloc((size_t)w * (size_t)h * 4);
        ZrTwinImage twin;
        int i;

        if (!rgba)
            return 0;
        glyph_image.image = zr_image_create(session->render, w, h);
        if (!glyph_image.image) {
            free(rgba);
            return 0;
        }
        glyph_image.context = session->render;
        for (i = 0; i < w * h; i++) {
            rgba[i * 4 + 0] = coverage[i];
            rgba[i * 4 + 1] = coverage[i];
            rgba[i * 4 + 2] = coverage[i];
            rgba[i * 4 + 3] = coverage[i] ? X1_FONT_OPAQUE_ALPHA : 0;
        }
        memcpy(glyph_image.path, name, sizeof(name));
        twin.path = glyph_image.path;
        twin.index = 0;
        twin.window = "button glyphs";
        zr_image_update_twin(glyph_image.image, rgba, &twin);
        free(rgba);
    }
    return glyph_image.image;
}

/* ---- The pictures --------------------------------------------------------------------------- */

/* The parts of the pictures that show buttons, by the file of the texture set, the block of the
 * picture's texels in the set and the palette it is read through (ANY_PALETTE: any). Windows are
 * texels of the window the picture lies in. All the pictures named here start at block 0. */
#define ANY_PALETTE 0
/* The picture archive of the A.G.W.S. battle's help pages, by the member the pictures are read
 * from: the layer of the names of the controller page, and the controller. */
#define AGWS_HELP_NAMES "nisimori\\help.npr@6368064"
#define AGWS_HELP_CONTROLLER "nisimori\\help.npr@9550656"
/* The card game's pictures of its buttons, read by the models of its help pages and screens
 * through palette block 0x90, at window texel (256, 64). */
/* The card game's button pictures, the same in the help pages and the tutorial. */
#define CARD_BUTTONS "carddata\\help\\help2.xtx|carddata\\tuto\\Tutorial.xtx"
#define CARD_DECK "carddata\\deckmake\\deck_gra.bin#0"
#define ONE_PALETTE 1
#define FACE_CELLS 4
#define FACE_CELLS_MAX 16
#define CELL_MAX 24

/* A row of the four face buttons, cells side by side in the order circle, square, triangle,
 * cross. The letter is drawn in letter_box of each cell. */
typedef struct IconCell {
    int left, top, button;
} IconCell;

typedef struct FacePart {
    const char *file;
    int palette_rule;
    unsigned int palette_block;
    int left, top, cell_width, cell_height;
    Box letter_box;
    /* Cells placed one by one instead (cell_count of them, of any of the buttons, at least two
     * buttons), as the help pages show the buttons. Null for the row of four. */
    const IconCell *cells;
    int cell_count;
    /* For round buttons on backgrounds that differ from cell to cell: only the texels within this
     * distance of a cell's centre are compared and painted. Less than 0 for square buttons: the
     * texels within the square of that half side. 0 for the whole cell. */
    float radius;
    /* 1 for dark shapes on one kind of button, where the shapes that overlap cannot be told apart
     * by comparing the cells: the bare button is the brightest of the cells at each texel. -1 for
     * light shapes on buttons shaded each its own way: a shape is what is brighter than the rest
     * of its cell, and the button under it is filled from the cell's own texels around it. 0 to
     * compare the cells. */
    int dark;
    /* The least saturation of shapes with colours of their own, for pale shapes. 0 for
     * FACE_HUE_SATURATION. */
    float saturation;
    /* Half the width of the letter's lines in texels, for shapes drawn in broad lines. 0 for
     * FACE_LINE_HALF_WIDTH. */
    float line;
    /* 1 for a row of glowing shapes: every letter takes the strongest colour of the row, its
     * highest and its lowest channel value, so that none comes out duller than the shapes were, and
     * a letter whose hue is near that of the button under it is made paler to stand out. */
    int vivid;
} FacePart;

/* The Xbox buttons of the cells, by position: circle B, square X, triangle Y, cross A. */
static const int face_buttons[FACE_CELLS] = {BUTTON_B, BUTTON_X, BUTTON_Y, BUTTON_A};

static const IconCell casino_help_cells[] = {
    {130, 68, BUTTON_B},  {130, 131, BUTTON_B}, {434, 158, BUTTON_B}, {251, 231, BUTTON_B}, {23, 299, BUTTON_B},
    {123, 334, BUTTON_B}, {404, 286, BUTTON_B}, {378, 324, BUTTON_B}, {135, 438, BUTTON_B}, {130, 167, BUTTON_A},
};

static const IconCell agws_controller_cells[] = {
    {315, 65, BUTTON_Y}, {296, 86, BUTTON_X}, {334, 86, BUTTON_B}, {315, 106, BUTTON_A},
};

static const IconCell card_button_cells[] = {
    {257, 65, BUTTON_X}, {277, 65, BUTTON_B}, {297, 65, BUTTON_A}, {257, 84, BUTTON_Y},
};

static const IconCell card_deck_cells[] = {
    {40, 73, BUTTON_B}, {40, 96, BUTTON_A}, {6, 121, BUTTON_Y}, {6, 144, BUTTON_X},
};

static const IconCell data_viewer_cells[] = {
    {230, 392, BUTTON_Y}, {381, 392, BUTTON_A}, {292, 459, BUTTON_A},
};

static const IconCell agws_confirm_cell[] = {{96, 307, BUTTON_B}};
static const IconCell agws_cancel_cell[] = {{112, 307, BUTTON_A}};

static const FacePart face_parts[] = {
    /* The pad buttons of the window textures (end_print.c pad_uv 0 to 3, palette block 0x378). */
    {"endou\\cfwin.xtx", ONE_PALETTE, 0x378, 0, 208, 22, 24, {6.0f, 5.5f, 15.0f, 17.0f}, 0, 0, 0.0f, 0, 0.0f, 0.0f, 0},
    {"endou\\menu01.xtx", ONE_PALETTE, 0x378, 0, 208, 22, 24, {6.0f, 5.5f, 15.0f, 17.0f}, 0, 0, 0.0f, 0, 0.0f, 0.0f, 0},
    /* Their dim row under them, which a text's icon shows when its colour code is not white
     * (e_message.c sets the sprite's row). */
    {"endou\\cfwin.xtx", ONE_PALETTE, 0x378, 0, 232, 22, 24, {6.0f, 5.5f, 15.0f, 17.0f}, 0, 0, 0.0f, 1, 0.0f, 0.0f, 0},
    {"endou\\menu01.xtx", ONE_PALETTE, 0x378, 0, 232, 22, 24, {6.0f, 5.5f, 15.0f, 17.0f}, 0, 0, 0.0f, 1, 0.0f, 0.0f, 0},
    /* The key guide of the battle menus (menu.c uvTbl), bright and dim, in every palette. */
    {"yamamoto\\stat\\stat.xtx", ANY_PALETTE, 0, 0, 192, 24, 24, {5.5f, 5.5f, 16.5f, 19.0f}, 0, 0, 0.0f, 0, 0.0f, 0.95f, 1},
    {"yamamoto\\stat\\stat.xtx", ANY_PALETTE, 0, 0, 216, 24, 24, {5.5f, 5.5f, 16.5f, 19.0f}, 0, 0, 0.0f, 0, 0.0f, 0.95f, 0},
    /* The face buttons of the window texture's icons (end_print.c btl_msg_uv2 0 to 3, palette
     * block 0x35C), shown in texts by the icon codes 27 to 30. */
    {"endou\\cfwin.xtx", ONE_PALETTE, 0x35C, 353, 143, 22, 24, {6.5f, 6.0f, 15.5f, 17.5f}, 0, 0, 0.0f, 0, 0.0f, 0.0f, 0},
    /* The round buttons of the casino's help pages (mini_g.c SlHelpMode and NgHelpMode): circle
     * buttons on the slot machines' page and the nine reels' page, and the cross button. */
    {"tanaka\\help_all.xtx", ONE_PALETTE, 0x1FC, 0, 0, 18, 18, {6.0f, 5.0f, 12.0f, 13.0f}, casino_help_cells,
     sizeof(casino_help_cells) / sizeof(casino_help_cells[0]), 7.5f, 0, 0.0f, 0.0f, 0},
    /* The face buttons of the controller of the A.G.W.S. battle's controller page. */
    {AGWS_HELP_CONTROLLER, ONE_PALETTE, 0x558, 0, 0, 17, 17, {5.5f, 5.0f, 11.5f, 12.5f}, agws_controller_cells, 4, 6.5f, 0, 0.0f, 0.0f, 0},
    /* The face buttons of the card game's button pictures. */
    {CARD_BUTTONS, ONE_PALETTE, 0x90, 0, 0, 17, 17, {5.5f, 4.5f, 11.5f, 12.5f}, card_button_cells, 4, 7.0f, 0, 0.0f, 0.0f, 0},
    /* The buttons of Confirm and Cancel and of OK in the A.G.W.S. weapon screens, a picture each. */
    {"nisimori\\select.bxx@6256", ONE_PALETTE, 0x718, 0, 0, 16, 20, {4.5f, 5.0f, 11.5f, 15.5f}, agws_confirm_cell, 1,
     9.5f, -1, 0.0f, 0.0f, 0},
    {"nisimori\\select.bxx@6256", ONE_PALETTE, 0x718, 0, 0, 16, 20, {4.5f, 5.0f, 11.5f, 15.5f}, agws_cancel_cell, 1,
     9.5f, -1, 0.0f, 0.0f, 0},
    /* The buttons of the casino's data viewer: triangle of ZOOM and cross of EXIT. */
    {"tanaka\\dataviewer.xtx", ONE_PALETTE, 0x3F4, 0, 0, 24, 24, {6.5f, 5.5f, 17.5f, 18.5f}, data_viewer_cells, 3,
     10.8f, -1, 0.0f, 0.0f, 0},
    /* The square buttons of the card game's deck screen: circle and cross between the arrows of
     * the deck, triangle of DETAIL and square of SAVE. */
    {CARD_DECK, ONE_PALETTE, 0x260, 0, 0, 20, 20, {6.0f, 5.0f, 14.0f, 15.5f}, card_deck_cells, 4, -7.5f, -1,
     0.1f, 0.0f, 0},
};

/* A shoulder button's name, L1 for instance, whose digit becomes the letter of the Xbox name
 * (B for 1, T for 2). The digit is the bright core inside digit_box (left, top, right, bottom,
 * inclusive) with its outline. The letter is drawn at letter_x, letter_y, letter_width by
 * letter_height, its upright strokes stroke texels wide and its level ones one texel high, as
 * the letters beside it are drawn. core_level is the least brightness (0 to 255) of a texel of
 * a letter's core. part is the sprite's window, what is drawn from the changed picture. */
typedef struct LabelPart {
    const char *file;
    int palette_rule;
    unsigned int palette_block;
    int part[4];
    int digit_box[4];
    char letter;
    int letter_x, letter_y, letter_width, letter_height, stroke;
    int core_level;
    /* The height of the letter's level lines (0 for 1), and 1 for letters without an outline
     * on a clear ground, where only the digit's own texels are cleared. */
    int level;
    int plain;
    /* The letter drawn with soft edges in the style of the letters beside it instead: one string
     * per row, letter_width digits each, the share of the letter at each texel from 0 to 9. Null
     * for the letter drawn of strokes. With plain 2, the letters drop a shadow one texel down and
     * left on a flat plate, and the whole digit box is cleared. */
    const char *const *glyph;
} LabelPart;

/* Letters with soft edges, made from the R of the same pictures. On the A.G.W.S. controller
 * page, 12 rows high, its strokes two texels wide with a faint edge. */
static const char *const agws_b[] = {"15555500", "39999970", "39856992", "39700793", "39834992", "39999970",
                                     "39856992", "39700793", "39700793", "39834992", "39999970", "13333310"};
static const char *const agws_t[] = {"1555551", "7999997", "0139710", "0039700", "0039700", "0039700",
                                     "0039700", "0039700", "0039700", "0039700", "0039700", "0013200"};
static const char *const agws_s[] = {"0157730", "1899981", "5985795", "3970151", "1897300", "0489971",
                                     "0015895", "1410397", "5940497", "2985895", "0799981", "0155510"};
/* On the side labels of the card game's deck screen, 9 rows high, in the square lettering of their
 * L and R (9 a full texel, 5 the light texel of a corner), which drop a shadow down and left. */
static const char *const deck_b[] = {"999950", "999995", "990099", "999950", "999995",
                                     "990099", "990099", "999995", "999950"};
static const char *const deck_t[] = {"999999", "999999", "009900", "009900", "009900",
                                     "009900", "009900", "009900", "009900"};
/* On the card game's L1 and R1 plates, 13 rows high. */
static const char *const card_b[] = {"9999600", "9999980", "9900691", "9900195", "9900193", "9900690", "9999950",
                                     "9999981", "9900396", "9900099", "9900396", "9999991", "9999950"};

static const LabelPart label_parts[] = {
    /* The tabs of the menu pages (end_print.c others_uv 16, 18, 20 and 22). */
    {"endou\\menu01.xtx", ONE_PALETTE, 0x378, {160, 20, 29, 20}, {171, 24, 176, 36}, 'B', 171, 25, 6, 11, 2, 200, 0, 0, 0},
    {"endou\\menu01.xtx", ONE_PALETTE, 0x378, {160, 60, 29, 20}, {180, 64, 186, 76}, 'B', 181, 65, 6, 11, 2, 200, 0, 0, 0},
    {"endou\\menu01.xtx", ONE_PALETTE, 0x378, {189, 20, 29, 20}, {199, 24, 205, 36}, 'T', 200, 25, 6, 11, 2, 200, 0, 0, 0},
    {"endou\\menu01.xtx", ONE_PALETTE, 0x378, {189, 60, 29, 20}, {208, 64, 215, 76}, 'T', 209, 65, 6, 11, 2, 200, 0, 0, 0},
    /* The shoulder buttons of the text icons (end_print.c pad2_uv 12, 13, 18 and 19). */
    {"endou\\menu01.xtx", ONE_PALETTE, 0x37C, {256, 115, 22, 24}, {268, 127, 275, 137}, 'B', 269, 128, 6, 9, 2, 180, 0, 0, 0},
    {"endou\\menu01.xtx", ONE_PALETTE, 0x37C, {278, 115, 22, 24}, {289, 127, 297, 137}, 'B', 290, 128, 6, 9, 2, 180, 0, 0, 0},
    {"endou\\menu01.xtx", ONE_PALETTE, 0x37C, {256, 139, 22, 24}, {268, 151, 275, 161}, 'T', 269, 152, 6, 9, 2, 180, 0, 0, 0},
    {"endou\\menu01.xtx", ONE_PALETTE, 0x37C, {278, 139, 22, 24}, {289, 151, 297, 161}, 'T', 290, 152, 6, 9, 2, 180, 0, 0, 0},
    /* The dim shoulder buttons of the text icons (pad2_uv 14, 15, 20 and 21), whose names are
     * embossed in the plate with thin light strokes. */
    {"endou\\menu01.xtx", ONE_PALETTE, 0x37C, {300, 115, 22, 24}, {312, 127, 315, 134}, 'B', 312, 127, 5, 8, 1, 130, 0, 0, 0},
    {"endou\\menu01.xtx", ONE_PALETTE, 0x37C, {322, 115, 22, 24}, {334, 127, 337, 134}, 'B', 334, 127, 5, 8, 1, 130, 0, 0, 0},
    {"endou\\menu01.xtx", ONE_PALETTE, 0x37C, {300, 139, 22, 24}, {312, 151, 317, 158}, 'T', 312, 151, 5, 8, 1, 130, 0, 0, 0},
    {"endou\\menu01.xtx", ONE_PALETTE, 0x37C, {322, 139, 22, 24}, {334, 151, 339, 158}, 'T', 334, 151, 5, 8, 1, 130, 0, 0, 0},
    /* L1 and R1 of the boost line under the battle menu (menu.c, "L1 CHANGE BOOST R1"). */
    {"yamamoto\\stat\\stat.xtx", ANY_PALETTE, 0, {76, 175, 179, 12}, {88, 175, 95, 185}, 'B', 89, 176, 6, 9, 1, 150, 0, 0, 0},
    {"yamamoto\\stat\\stat.xtx", ANY_PALETTE, 0, {76, 175, 179, 12}, {245, 175, 252, 185}, 'B', 245, 176, 6, 9, 1, 150, 0, 0, 0},
    /* The names of the controller page of the A.G.W.S. battle (rg_help.c): bold letters on a
     * clear layer over their plates. L1, L2, R2, R1, then L3 and R3. */
    {AGWS_HELP_NAMES, ONE_PALETTE, 0x83, {56, 356, 48, 24}, {78, 362, 82, 373}, 'B', 79, 362, 8, 12, 3, 200, 2, 1, agws_b},
    {AGWS_HELP_NAMES, ONE_PALETTE, 0x83, {114, 356, 48, 24}, {136, 362, 141, 373}, 'T', 136, 362, 7, 12, 3, 200, 3, 1, agws_t},
    {AGWS_HELP_NAMES, ONE_PALETTE, 0x83, {354, 356, 48, 24}, {377, 362, 382, 373}, 'T', 377, 362, 7, 12, 3, 200, 3, 1, agws_t},
    {AGWS_HELP_NAMES, ONE_PALETTE, 0x83, {412, 356, 48, 24}, {435, 362, 439, 373}, 'B', 435, 362, 8, 12, 3, 200, 2, 1, agws_b},
    {AGWS_HELP_NAMES, ONE_PALETTE, 0x83, {172, 389, 48, 24}, {194, 395, 199, 406}, 'S', 194, 395, 7, 12, 3, 200, 2, 1, agws_s},
    {AGWS_HELP_NAMES, ONE_PALETTE, 0x83, {296, 389, 48, 24}, {319, 395, 324, 406}, 'S', 319, 395, 7, 12, 3, 200, 2, 1, agws_s},
    /* L1 and R1 of the card game's button pictures. */
    {CARD_BUTTONS, ONE_PALETTE, 0x90, {342, 67, 37, 18}, {364, 70, 368, 82}, 'B', 363, 70, 7, 13, 2, 180, 2, 0, card_b},
    /* The side labels L1, R1, L2 and R2 of the card game's deck screen, written top to bottom. */
    {CARD_DECK, ONE_PALETTE, 0x260, {2, 21, 10, 24}, {4, 33, 10, 42}, 'B', 5, 33, 6, 9, 2, 200, 0, 2, deck_b},
    {CARD_DECK, ONE_PALETTE, 0x260, {86, 21, 11, 24}, {88, 33, 95, 42}, 'B', 89, 33, 6, 9, 2, 200, 0, 2, deck_b},
    {CARD_DECK, ONE_PALETTE, 0x260, {2, 46, 10, 24}, {4, 58, 10, 67}, 'T', 5, 58, 6, 9, 2, 200, 0, 2, deck_t},
    {CARD_DECK, ONE_PALETTE, 0x260, {86, 46, 11, 24}, {88, 58, 95, 67}, 'T', 89, 58, 6, 9, 2, 200, 0, 2, deck_t},
    {CARD_BUTTONS, ONE_PALETTE, 0x90, {342, 89, 37, 18}, {364, 92, 368, 104}, 'B', 363, 92, 7, 13, 2, 180, 2, 0, card_b},
};

/* A button's name written in full under its picture, SLCT for instance, replaced by the Xbox
 * name in letters of the same size. The old letters are the texels of at least core_level inside
 * box (left, top, right, bottom, inclusive). The new letters are drawn from word_letters at
 * letter_x, top, height texels high. */
#define WORD_LETTERS 4

typedef struct WordPart {
    const char *file;
    int palette_rule;
    unsigned int palette_block;
    int part[4];
    int box[4];
    const char *word;
    int letter_x[WORD_LETTERS];
    int top, height;
    int core_level;
    /* 1: the letters have outlines, which are cleared and drawn with them. 0: thin strokes in the
     * plate, where only the strokes are cleared, each from the plate beside it on its row. 2:
     * letters on a clear layer, where the whole box is cleared. 3: letters with a soft edge under
     * them on a shaded plate, the box filled from the plate on either side, the row under the
     * box's last row the letters' edge. */
    int outline;
    /* 1: the letters' upright strokes are two texels wide. 2: the same, five rows high. With
     * outline 3, the letters lie on a shaded plate with a soft edge under them: the box is filled
     * row by row from the plate beside it. */
    int bold;
} WordPart;

static const WordPart word_parts[] = {
    /* SLCT of the text icons (end_print.c pad2_uv 0) becomes BACK. STRT is the Xbox name too. */
    {"endou\\menu01.xtx", ONE_PALETTE, 0x37C, {256, 67, 22, 24}, {258, 82, 275, 87}, "BACK", {258, 263, 268, 272}, 82, 6, 200, 1, 0},
    /* Its dim icon (pad2_uv 6), the name embossed in the plate with thin light strokes. */
    {"endou\\menu01.xtx", ONE_PALETTE, 0x37C, {256, 91, 22, 24}, {258, 106, 275, 111}, "BACK", {258, 263, 268, 272}, 106, 6, 135, 0, 0},
    /* SELECT of the card game's button pictures (help pages and screens). */
    {CARD_BUTTONS, ONE_PALETTE, 0x90, {277, 117, 41, 9}, {279, 119, 317, 125}, "BACK", {285, 292, 299, 306}, 119, 6, 200, 2,
     1},
    /* SELECT of HELP on the card game's deck screen, five rows high on a shaded plate. */
    {CARD_DECK, ONE_PALETTE, 0x260, {104, 20, 50, 26}, {114, 35, 148, 39}, "BACK", {120, 126, 132, 138}, 35, 5, 200, 3, 2},
};

/* A name with a word to take out, "Left Analog Stick" for instance, written alone on its layer:
 * the columns cut[0] to cut[1] (the word and the space after it) are taken out of the text in box
 * (left, top, right, bottom, inclusive), and the two sides close up around the text's centre.
 * The columns just before each end of the cut must be clear, as spaces between words are. */
typedef struct SplicePart {
    const char *file;
    int palette_rule;
    unsigned int palette_block;
    int box[4];
    int cut[2];
} SplicePart;

static const SplicePart splice_parts[] = {
    /* "Left Analog Stick" and "Right Analog Stick" of the A.G.W.S. controller page. */
    {AGWS_HELP_NAMES, ONE_PALETTE, 0x83, {64, 395, 150, 408}, {87, 125}},
    {AGWS_HELP_NAMES, ONE_PALETTE, 0x83, {358, 395, 451, 408}, {388, 426}},
};

#define FACE_PARTS (sizeof(face_parts) / sizeof(face_parts[0]))
#define SPLICE_PARTS (sizeof(splice_parts) / sizeof(splice_parts[0]))
#define WORD_PARTS (sizeof(word_parts) / sizeof(word_parts[0]))
#define LABEL_PARTS (sizeof(label_parts) / sizeof(label_parts[0]))

/* Whether game_path names file: the end of the path, without regard to case or to the kind of
 * slash. file may name several files, separated by '|'. */
static int path_is(const char *game_path, const char *file) {
    const size_t path_length = strlen(game_path);

    while (*file) {
        const char *bar = strchr(file, '|');
        const size_t file_length = bar ? (size_t)(bar - file) : strlen(file);
        const char *end = game_path + path_length - file_length;
        size_t i;

        if (path_length >= file_length && (path_length == file_length || end[-1] == '\\' || end[-1] == '/')) {
            for (i = 0; i < file_length; i++) {
                char a = end[i] == '/' ? '\\' : end[i];

                if (lower((unsigned char)a) != lower((unsigned char)file[i]))
                    break;
            }
            if (i == file_length)
                return 1;
        }
        file += file_length + (bar != 0);
    }
    return 0;
}

static int part_applies(const char *game_path, unsigned int base_block, unsigned int palette_block, const char *file,
                        int palette_rule, unsigned int part_palette) {
    return base_block == 0 && path_is(game_path, file) &&
           (palette_rule == ANY_PALETTE || palette_block == part_palette);
}

/* Whether the rectangle u0, v0 to u1, v1 (the end beyond the last texel, or on it) lies in
 * the window left, top, width by height. */
static int rectangle_inside(int u0, int v0, int u1, int v1, int left, int top, int width, int height) {
    int low_u = u0 < u1 ? u0 : u1, high_u = u0 < u1 ? u1 : u0;
    int low_v = v0 < v1 ? v0 : v1, high_v = v0 < v1 ? v1 : v0;

    return low_u >= left && low_v >= top && high_u <= left + width + 1 && high_v <= top + height + 1;
}

/* Whether the rectangle u0, v0 to u1, v1 and the window left, top, width by height share texels. */
static int rectangles_meet(int u0, int v0, int u1, int v1, int left, int top, int width, int height) {
    int low_u = u0 < u1 ? u0 : u1, high_u = u0 < u1 ? u1 : u0;
    int low_v = v0 < v1 ? v0 : v1, high_v = v0 < v1 ? v1 : v0;

    return low_u < left + width && high_u > left && low_v < top + height && high_v > top;
}

int x1_buttons_picture_has_rules(const char *game_path, unsigned int base_block, unsigned int palette_block) {
    const int swap_only = buttons_original_swap_only();
    size_t i;

    if (!game_path || base_block != 0)
        return 0;
    for (i = 0; i < FACE_PARTS; i++) {
        const FacePart *p = &face_parts[i];

        if (!part_applies(game_path, base_block, palette_block, p->file, p->palette_rule, p->palette_block))
            continue;
        if (!swap_only || !p->cells)
            return 1;
        {
            int c;

            for (c = 0; c < p->cell_count; c++)
                if (p->cells[c].button == BUTTON_A || p->cells[c].button == BUTTON_B)
                    return 1;
        }
    }
    if (swap_only)
        return 0;
    for (i = 0; i < LABEL_PARTS; i++)
        if (part_applies(game_path, base_block, palette_block, label_parts[i].file, label_parts[i].palette_rule,
                         label_parts[i].palette_block))
            return 1;
    for (i = 0; i < SPLICE_PARTS; i++)
        if (part_applies(game_path, base_block, palette_block, splice_parts[i].file, splice_parts[i].palette_rule,
                         splice_parts[i].palette_block))
            return 1;
    for (i = 0; i < WORD_PARTS; i++)
        if (part_applies(game_path, base_block, palette_block, word_parts[i].file, word_parts[i].palette_rule,
                         word_parts[i].palette_block))
            return 1;
    return 0;
}

int x1_buttons_picture_part(const char *game_path, unsigned int base_block, unsigned int palette_block, int u0, int v0,
                            int u1, int v1) {
    const int swap_only = buttons_original_swap_only();
    size_t i;

    if (!game_path || base_block != 0)
        return 0;
    for (i = 0; i < FACE_PARTS; i++) {
        const FacePart *p = &face_parts[i];

        if (!part_applies(game_path, base_block, palette_block, p->file, p->palette_rule, p->palette_block))
            continue;
        if (p->cells) {
            /* A page drawn whole or in parts: any part that shows one of the cells. */
            int c;

            for (c = 0; c < p->cell_count; c++) {
                if (swap_only && p->cells[c].button != BUTTON_A && p->cells[c].button != BUTTON_B)
                    continue;
                if (rectangles_meet(u0, v0, u1, v1, p->cells[c].left, p->cells[c].top, p->cell_width, p->cell_height))
                    return 1;
            }
        } else if (swap_only) {
            if (rectangles_meet(u0, v0, u1, v1, p->left, p->top, p->cell_width, p->cell_height) ||
                rectangles_meet(u0, v0, u1, v1, p->left + 3 * p->cell_width, p->top, p->cell_width, p->cell_height))
                return 1;
        } else if (rectangle_inside(u0, v0, u1, v1, p->left, p->top, p->cell_width * FACE_CELLS, p->cell_height)) {
            return 1;
        }
    }
    if (swap_only)
        return 0;
    for (i = 0; i < LABEL_PARTS; i++) {
        const LabelPart *p = &label_parts[i];

        if (part_applies(game_path, base_block, palette_block, p->file, p->palette_rule, p->palette_block) &&
            rectangles_meet(u0, v0, u1, v1, p->part[0], p->part[1], p->part[2], p->part[3]))
            return 1;
    }
    for (i = 0; i < SPLICE_PARTS; i++) {
        const SplicePart *p = &splice_parts[i];

        if (part_applies(game_path, base_block, palette_block, p->file, p->palette_rule, p->palette_block) &&
            rectangles_meet(u0, v0, u1, v1, p->box[0], p->box[1], p->box[2] - p->box[0] + 1, p->box[3] - p->box[1] + 1))
            return 1;
    }
    for (i = 0; i < WORD_PARTS; i++) {
        const WordPart *p = &word_parts[i];

        if (part_applies(game_path, base_block, palette_block, p->file, p->palette_rule, p->palette_block) &&
            rectangles_meet(u0, v0, u1, v1, p->part[0], p->part[1], p->part[2], p->part[3]))
            return 1;
    }
    return 0;
}

/* The pixels of a picture being painted: rgba of width by height, its top left texel at
 * (left, top) of the window. */
typedef struct Picture {
    unsigned char *rgba;
    int left, top, width, height;
} Picture;

/* The pixel of window texel (u, v), or null outside the picture. */
static unsigned char *texel(const Picture *picture, int u, int v) {
    int x = u - picture->left, y = v - picture->top;

    if (x < 0 || y < 0 || x >= picture->width || y >= picture->height)
        return 0;
    return picture->rgba + ((size_t)y * (size_t)picture->width + (size_t)x) * 4;
}

static int brightness(const unsigned char *p) {
    return (p[0] * 3 + p[1] * 6 + p[2]) / 10;
}

/* The middle value of count values (count at most CELL_MAX * CELL_MAX). */
static float middle_value(float *values, int count) {
    int i, j;

    for (i = 1; i < count; i++) {
        float v = values[i];

        for (j = i; j > 0 && values[j - 1] > v; j--)
            values[j] = values[j - 1];
        values[j] = v;
    }
    return values[count / 2];
}

/* The colour of hue (degrees) at the saturation and value of rgb (0 to 1). */
static void set_hue(float *rgb, float hue) {
    float high = rgb[0], low = rgb[0], chroma, sector, x;
    int i;

    for (i = 1; i < 3; i++) {
        high = rgb[i] > high ? rgb[i] : high;
        low = rgb[i] < low ? rgb[i] : low;
    }
    chroma = high - low;
    sector = hue / 60.0f;
    x = chroma * (1.0f - fabsf(fmodf(sector, 2.0f) - 1.0f));
    switch ((int)sector % 6) {
    case 0: rgb[0] = chroma, rgb[1] = x, rgb[2] = 0.0f; break;
    case 1: rgb[0] = x, rgb[1] = chroma, rgb[2] = 0.0f; break;
    case 2: rgb[0] = 0.0f, rgb[1] = chroma, rgb[2] = x; break;
    case 3: rgb[0] = 0.0f, rgb[1] = x, rgb[2] = chroma; break;
    case 4: rgb[0] = x, rgb[1] = 0.0f, rgb[2] = chroma; break;
    default: rgb[0] = chroma, rgb[1] = 0.0f, rgb[2] = x; break;
    }
    for (i = 0; i < 3; i++)
        rgb[i] += low;
}

/* Two texels differ when their channels differ by more than this in sum. */
#define FACE_DIFFERENCE 24
/* In a row of dark shapes, a texel near the shapes belongs to one when it differs from the bare
 * button by more than this, so that no faint edge of a shape stays around the letter. */
#define FACE_EDGE_DIFFERENCE 8
/* A texel whose channels differ by at most this is grey. */
#define FACE_GREY 10
/* A shape is the texels of a cell that differ from the same texel of every other cell: a cell
 * with fewer than this many is not a button. */
#define FACE_SHAPE_LEAST 12
/* The shapes of a row have colours of their own when each is at least this saturated and their
 * hues are at least FACE_HUES_APART degrees apart. */
#define FACE_HUE_SATURATION 0.25f
#define FACE_HUES_APART 30.0f
/* Half the width of the letter's lines, in texels. */
#define FACE_LINE_HALF_WIDTH 0.85f

/* The hue of rgb (0 to 1) in degrees, or -1 when it is less saturated than least. */
static float hue_of(const float *rgb, float least) {
    const float high = fmaxf(rgb[0], fmaxf(rgb[1], rgb[2]));
    const float low = fminf(rgb[0], fminf(rgb[1], rgb[2]));
    const float chroma = high - low;
    float hue;

    if (high <= 0.0f || chroma / high < least)
        return -1.0f;
    if (high == rgb[0])
        hue = fmodf((rgb[1] - rgb[2]) / chroma + 6.0f, 6.0f);
    else if (high == rgb[1])
        hue = (rgb[2] - rgb[0]) / chroma + 2.0f;
    else
        hue = (rgb[0] - rgb[1]) / chroma + 4.0f;
    return hue * 60.0f;
}

/* The hues of the Xbox buttons, in degrees: green A, red B, blue X, yellow Y. */
static const float button_hues[X1_BUTTONS_GLYPH_COUNT] = {120.0f, 0.0f, 215.0f, 52.0f};

/* Reads the cells of a row into cells. 0 when one is outside the picture. */
static int load_cells(const Picture *picture, int count, const int *lefts, const int *tops, int w, int h,
                      float cells[][CELL_MAX * CELL_MAX][4]) {
    int c, k, x, y;

    for (c = 0; c < count; c++)
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                const unsigned char *p = texel(picture, lefts[c] + x, tops[c] + y);

                if (!p)
                    return 0;
                for (k = 0; k < 4; k++)
                    cells[c][y * w + x][k] = p[k];
            }
    return 1;
}

/* Paints the letters of the Xbox buttons over the shapes of a row of face buttons. The cells
 * show one button with four shapes, so the bare button is what the four agree on: a texel of a
 * cell's shape takes the texel of a cell whose shape does not cover it, or the mean of its
 * neighbours where all four shapes do. The letter is drawn over the bare button in the colour of
 * the shape, turned to the hue of the Xbox button. 1 when painted, 0 when the cells are not
 * buttons. */
static int paint_faces(const Picture *picture, const FacePart *part, int swap_only, int swap) {
    const int w = part->cell_width, h = part->cell_height;
    static float cells[FACE_CELLS_MAX][CELL_MAX * CELL_MAX][4];
    static float bare[FACE_CELLS_MAX][CELL_MAX * CELL_MAX][4];
    static unsigned char shape[FACE_CELLS_MAX][CELL_MAX * CELL_MAX];
    static unsigned char known[CELL_MAX * CELL_MAX];
    static unsigned char within[CELL_MAX * CELL_MAX];
    static float distances[CELL_MAX * CELL_MAX];
    static float channel[CELL_MAX * CELL_MAX];
    float inks[FACE_CELLS_MAX][3];
    int shapes[FACE_CELLS_MAX];
    int lefts[FACE_CELLS_MAX], tops[FACE_CELLS_MAX], buttons[FACE_CELLS_MAX];
    const int count = part->cells ? part->cell_count : FACE_CELLS;
    const float least = part->saturation > 0.0f ? part->saturation : FACE_HUE_SATURATION;
    const float line = part->line > 0.0f ? part->line : FACE_LINE_HALF_WIDTH;
    int coloured, c, i, k, x, y, box_left, box_top, box_right, box_bottom;

    if (w > CELL_MAX || h > CELL_MAX || count > FACE_CELLS_MAX)
        return 0;
    for (c = 0; c < count; c++) {
        lefts[c] = part->cells ? part->cells[c].left : part->left + c * w;
        tops[c] = part->cells ? part->cells[c].top : part->top;
        buttons[c] = part->cells ? part->cells[c].button : face_buttons[c];
    }
    if (!load_cells(picture, count, lefts, tops, w, h, cells))
        return 0;
    for (i = 0; i < w * h; i++) {
        const float dx = (float)(i % w) + 0.5f - (float)w / 2.0f, dy = (float)(i / w) + 0.5f - (float)h / 2.0f;

        within[i] = part->radius == 0.0f ||
                    (part->radius > 0.0f ? dx * dx + dy * dy <= part->radius * part->radius
                                         : fabsf(dx) <= -part->radius && fabsf(dy) <= -part->radius);
    }
    if (part->dark) {
        if (part->dark > 0) {
            /* Dark shapes on one kind of button: the button is the brightest cell at each texel, and
             * a shape is where its cell is darker than that. Light shapes the other way round. */
            for (i = 0; i < w * h; i++) {
                int brightest = 0;

                for (c = 1; c < count; c++)
                    if ((float)part->dark * (cells[c][i][0] + cells[c][i][1] + cells[c][i][2]) >
                        (float)part->dark * (cells[brightest][i][0] + cells[brightest][i][1] + cells[brightest][i][2]))
                        brightest = c;
                for (c = 0; c < count; c++) {
                    float d = 0.0f;

                    for (k = 0; k < 4; k++)
                        d += fabsf(cells[c][i][k] - cells[brightest][i][k]);
                    memcpy(bare[c][i], cells[brightest][i], sizeof(bare[c][i]));
                    shape[c][i] = within[i] && d > FACE_DIFFERENCE;
                }
            }
            /* Where every shape covers the texel (their corners meet), it takes the mean of the brighter
             * opaque texels around it, read from the button as it was before this pass. */
            memcpy(cells[FACE_CELLS_MAX - 1], bare[0], sizeof(bare[0]));
            box_left = w, box_top = h, box_right = -1, box_bottom = -1;
            for (c = 0; c < count; c++)
                for (i = 0; i < w * h; i++)
                    if (shape[c][i]) {
                        box_left = i % w < box_left ? i % w : box_left;
                        box_right = i % w > box_right ? i % w : box_right;
                        box_top = i / w < box_top ? i / w : box_top;
                        box_bottom = i / w > box_bottom ? i / w : box_bottom;
                    }
            box_left--, box_top--, box_right++, box_bottom++;
            for (c = 0; c < count; c++)
                for (i = 0; i < w * h; i++) {
                    const int inside = i % w >= box_left && i % w <= box_right && i / w >= box_top && i / w <= box_bottom;
                    float d = 0.0f;

                    for (k = 0; k < 4; k++)
                        d += fabsf(cells[c][i][k] - bare[c][i][k]);
                    if (!inside) {
                        memcpy(bare[c][i], cells[c][i], sizeof(bare[c][i]));
                        shape[c][i] = 0;
                    } else {
                        shape[c][i] = within[i] && d > FACE_EDGE_DIFFERENCE;
                    }
                }
            memcpy(cells[FACE_CELLS_MAX - 1], bare[0], sizeof(bare[0]));
            for (i = 0; i < w * h; i++) {
                const float *before = cells[FACE_CELLS_MAX - 1][0];
                const float own = before[i * 4] + before[i * 4 + 1] + before[i * 4 + 2];
                float sum[4] = {0.0f, 0.0f, 0.0f, 0.0f}, top = own;
                int n = 0, dx, dy;

                for (dy = -1; dy <= 1; dy++)
                    for (dx = -1; dx <= 1; dx++) {
                        const int ax = i % w + dx, ay = i / w + dy;

                        const float *p = before + (ay * w + ax) * 4;

                        if (ax >= 0 && ay >= 0 && ax < w && ay < h && p[3] >= 128.0f)
                            top = fmaxf(top, p[0] + p[1] + p[2]);
                    }
                if (!within[i] || before[i * 4 + 3] < 128.0f || top - own <= (float)FACE_DIFFERENCE)
                    continue;
                if (part->radius <= 0.0f &&
                    ((float)(i % w) < part->letter_box.left - 1.0f || (float)(i % w) > part->letter_box.right + 1.0f ||
                     (float)(i / w) < part->letter_box.top - 1.0f || (float)(i / w) > part->letter_box.bottom + 1.0f))
                    continue;
                for (dy = -1; dy <= 1; dy++)
                    for (dx = -1; dx <= 1; dx++) {
                        const int ax = i % w + dx, ay = i / w + dy;
                        const float *p = ax >= 0 && ay >= 0 && ax < w && ay < h ? before + (ay * w + ax) * 4 : 0;

                        if (p && p[3] >= 128.0f && top - (p[0] + p[1] + p[2]) <= (float)FACE_DIFFERENCE) {
                            for (k = 0; k < 4; k++)
                                sum[k] += p[k];
                            n++;
                        }
                    }
                for (c = 0; c < count; c++)
                    for (k = 0; k < 4; k++)
                        bare[c][i][k] = sum[k] / (float)n;
            }
        } else {
            /* Light shapes: a texel of a cell is a shape when it has some colour and is brighter
             * than the middle brightness of the cell by more than FACE_DIFFERENCE, or more coloured
             * than that, as the grey rim of the button is neither. */
            for (c = 0; c < count; c++) {
                int n = 0;
                float middle;

                for (i = 0; i < w * h; i++)
                    if (within[i])
                        channel[n++] = cells[c][i][0] * 0.3f + cells[c][i][1] * 0.6f + cells[c][i][2] * 0.1f;
                middle = middle_value(channel, n);
                for (i = 0; i < w * h; i++) {
                    const float *q = cells[c][i];
                    const float chroma = fmaxf(q[0], fmaxf(q[1], q[2])) - fminf(q[0], fminf(q[1], q[2]));

                    shape[c][i] = within[i] && q[3] >= 128.0f && chroma > (float)FACE_GREY &&
                                  (q[0] * 0.3f + q[1] * 0.6f + q[2] * 0.1f - middle > (float)FACE_DIFFERENCE ||
                                   chroma > (float)FACE_DIFFERENCE);
                }
            }
        }
        for (c = 0; c < count; c++) {
            shapes[c] = 0;
            for (i = 0; i < w * h; i++)
                shapes[c] += shape[c][i];
            if (shapes[c] < FACE_SHAPE_LEAST)
                return 0;
        }
        if (part->dark < 0) {
            /* Light shapes on buttons whose shading differs from cell to cell: each shape, grown by
             * one texel for its soft edge, is filled from the cell's own opaque texels around it, the
             * mean of the fill along its row and along its column. */
            static unsigned char grown[CELL_MAX * CELL_MAX];

            for (c = 0; c < count; c++) {
                for (i = 0; i < w * h; i++) {
                    int dx, dy;

                    grown[i] = 0;
                    if (cells[c][i][3] < 128.0f)
                        continue;
                    for (dy = -1; dy <= 1; dy++)
                        for (dx = -1; dx <= 1; dx++) {
                            const int ax = i % w + dx, ay = i / w + dy;

                            if (ax >= 0 && ay >= 0 && ax < w && ay < h && shape[c][ay * w + ax])
                                grown[i] = 1;
                        }
                }
                for (i = 0; i < w * h; i++) {
                    const int x0 = i % w, y0 = i / w;
                    int a = x0, b = x0, t = y0, d = y0;

                    memcpy(bare[c][i], cells[c][i], sizeof(bare[c][i]));
                    if (!grown[i])
                        continue;
                    while (a > 0 && grown[y0 * w + a])
                        a--;
                    while (b < w - 1 && grown[y0 * w + b])
                        b++;
                    while (t > 0 && grown[t * w + x0])
                        t--;
                    while (d < h - 1 && grown[d * w + x0])
                        d++;
                    {
                        /* The ends of the run along the row and along the column, each weighed by
                         * its nearness, an end that is a clear texel left out. */
                        const int ends[4] = {y0 * w + a, y0 * w + b, t * w + x0, d * w + x0};
                        const float weights[4] = {(float)(b - x0), (float)(x0 - a), (float)(d - y0), (float)(y0 - t)};
                        float sum[4] = {0.0f, 0.0f, 0.0f, 0.0f}, total[2] = {0.0f, 0.0f};
                        int e, line = 0;

                        for (e = 0; e < 4; e++)
                            if (!grown[ends[e]] && cells[c][ends[e]][3] >= 128.0f)
                                total[e / 2] += weights[e] > 0.0f ? weights[e] : 1.0f;
                        for (e = 0; e < 4; e++)
                            if (!grown[ends[e]] && cells[c][ends[e]][3] >= 128.0f)
                                for (k = 0; k < 4; k++)
                                    sum[k] += cells[c][ends[e]][k] * (weights[e] > 0.0f ? weights[e] : 1.0f) / total[e / 2];
                        line = (total[0] > 0.0f) + (total[1] > 0.0f);
                        if (line > 0)
                            for (k = 0; k < 4; k++)
                                bare[c][i][k] = sum[k] / (float)line;
                    }
                }
                /* Then smoothed, each filled texel the mean of the four around it, so that the fill
                 * shows no row or column of its own. */
                for (k = 0; k < 24; k++) {
                    int j;

                    for (i = 0; i < w * h; i++) {
                        const int x0 = i % w, y0 = i / w;
                        float sum[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                        int n = 0, m;

                        if (!grown[i])
                            continue;
                        if (x0 > 0 && bare[c][i - 1][3] >= 128.0f)
                            for (m = 0, n++; m < 4; m++)
                                sum[m] += bare[c][i - 1][m];
                        if (x0 < w - 1 && bare[c][i + 1][3] >= 128.0f)
                            for (m = 0, n++; m < 4; m++)
                                sum[m] += bare[c][i + 1][m];
                        if (y0 > 0 && bare[c][i - w][3] >= 128.0f)
                            for (m = 0, n++; m < 4; m++)
                                sum[m] += bare[c][i - w][m];
                        if (y0 < h - 1 && bare[c][i + w][3] >= 128.0f)
                            for (m = 0, n++; m < 4; m++)
                                sum[m] += bare[c][i + w][m];
                        for (j = 0; n > 0 && j < 4; j++)
                            bare[c][i][j] = sum[j] / (float)n;
                    }
                }
            }
        }
    } else {
        for (c = 0; c < count; c++) {
            int covered = 0;

            for (i = 0; i < w * h; i++) {
                float least = 1e9f;
                int other;

                if (!within[i]) {
                    shape[c][i] = 0;
                    continue;
                }
                /* Compared with the cells of the other buttons only: cells of one button agree. */
                for (other = 0; other < count; other++) {
                    float d = 0.0f;

                    if (buttons[other] == buttons[c])
                        continue;
                    for (k = 0; k < 4; k++)
                        d += fabsf(cells[c][i][k] - cells[other][i][k]);
                    least = d < least ? d : least;
                }
                shape[c][i] = least > FACE_DIFFERENCE && least < 1e9f;
                covered += shape[c][i];
            }
            if (covered < FACE_SHAPE_LEAST)
                return 0;
            shapes[c] = covered;
        }
        for (c = 0; c < count; c++) {
            int pass;

            for (i = 0; i < w * h; i++) {
                int other;

                /* The cell's own texel first, so that the bare button is the cell where its shape is not. */
                known[i] = !shape[c][i];
                if (known[i])
                    memcpy(bare[c][i], cells[c][i], sizeof(bare[c][i]));
                for (other = 0; other < count && !known[i]; other++)
                    if (buttons[other] != buttons[c] && !shape[other][i]) {
                        memcpy(bare[c][i], cells[other][i], sizeof(bare[c][i]));
                        known[i] = 1;
                    }
            }
            for (pass = 0; pass < CELL_MAX; pass++) {
                int unknown = 0;

                for (y = 0; y < h; y++)
                    for (x = 0; x < w; x++) {
                        float sum[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                        int n = 0, j;
                        const int around[4][2] = {{x - 1, y}, {x + 1, y}, {x, y - 1}, {x, y + 1}};

                        if (known[y * w + x])
                            continue;
                        for (j = 0; j < 4; j++) {
                            const int ax = around[j][0], ay = around[j][1];

                            if (ax < 0 || ay < 0 || ax >= w || ay >= h || known[ay * w + ax] != 1)
                                continue;
                            for (k = 0; k < 4; k++)
                                sum[k] += bare[c][ay * w + ax][k];
                            n++;
                        }
                        if (n == 0) {
                            unknown = 1;
                            continue;
                        }
                        for (k = 0; k < 4; k++)
                            bare[c][y * w + x][k] = sum[k] / (float)n;
                        known[y * w + x] = 2;
                    }
                /* Filled texels count as known from the next pass on. */
                for (i = 0; i < w * h; i++)
                    known[i] = known[i] ? 1 : 0;
                if (!unknown)
                    break;
            }
        }
    }
    if (swap_only && !part->cells) {
        /* Standard 4-button row (circle, square, triangle, cross): swap the original Circle and
         * Cross cells directly so the pixel-exact PS2 artwork is preserved. */
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                unsigned char *a = texel(picture, lefts[0] + x, tops[0] + y);
                unsigned char *b = texel(picture, lefts[3] + x, tops[3] + y);
                unsigned char tmp[4];

                memcpy(tmp, a, 4);
                memcpy(a, b, 4);
                memcpy(b, tmp, 4);
            }
        return 1;
    }
    for (c = 0; c < count; c++) {
        /* The colour of the shape: the middle colour of the half of its texels farthest from the
         * bare button, its core without the edges blended into the button. */
        const int ink_count = shapes[c] / 2 > 0 ? shapes[c] / 2 : 1;
        float threshold;

        for (i = 0; i < w * h; i++) {
            distances[i] = 0.0f;
            for (k = 0; k < 3; k++)
                distances[i] += fabsf(cells[c][i][k] - bare[c][i][k]);
            channel[i] = distances[i];
        }
        /* The ink_count farthest texels: middle_value leaves the distances sorted. */
        middle_value(channel, w * h);
        threshold = channel[w * h - ink_count];
        for (k = 0; k < 3; k++) {
            int n = 0;

            for (i = 0; i < w * h; i++)
                if (distances[i] >= threshold)
                    channel[n++] = cells[c][i][k] / 255.0f;
            inks[c][k] = middle_value(channel, n);
        }
    }
    /* A row whose shapes have colours of their own (the bright row) gets the Xbox colours. A row
     * of one colour (the dim row of the key guide) keeps it. A lone button with a colour of its own
     * gets its Xbox colour. */
    coloured = 0;
    for (c = 0; c < count; c++)
        if (hue_of(inks[c], least) < 0.0f)
            break;
    if (c == count && count == 1)
        coloured = 1;
    for (i = 0; c == count && i < count; i++)
        for (k = i + 1; k < count; k++) {
            float apart = fabsf(hue_of(inks[i], least) - hue_of(inks[k], least));

            apart = apart > 180.0f ? 360.0f - apart : apart;
            if (buttons[i] != buttons[k] && apart >= FACE_HUES_APART)
                coloured = 1;
        }
    for (c = 0; c < count; c++) {
        const int orig_button = buttons[c];
        const int button = swap_button(orig_button, swap);
        const int draw_circle = orig_button == BUTTON_A;
        const float hue = swap_only ? (draw_circle ? 0.0f : 220.0f) : button_hues[button];
        float ink[3] = {inks[c][0], inks[c][1], inks[c][2]};

        if (swap_only && orig_button != BUTTON_A && orig_button != BUTTON_B)
            continue;
        if (coloured && part->vivid) {
            float high = 0.0f, low = 1.0f, under[3] = {0.0f, 0.0f, 0.0f}, apart;
            int n = 0;

            for (i = 0; i < count; i++)
                for (k = 0; k < 3; k++) {
                    high = inks[i][k] > high ? inks[i][k] : high;
                    low = inks[i][k] < low ? inks[i][k] : low;
                }
            for (i = 0; i < w * h; i++)
                if (within[i]) {
                    for (k = 0; k < 3; k++)
                        under[k] += bare[c][i][k] / 255.0f;
                    n++;
                }
            for (k = 0; k < 3; k++)
                under[k] /= (float)(n > 0 ? n : 1);
            apart = fabsf(hue_of(under, 0.0f) - hue);
            apart = apart > 180.0f ? 360.0f - apart : apart;
            if (apart < FACE_HUES_APART)
                low = (high + low) / 2.0f;
            ink[0] = high, ink[1] = low, ink[2] = low;
        }
        if (coloured)
            set_hue(ink, hue);
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                unsigned char *p = texel(picture, lefts[c] + x, tops[c] + y);
                const float *b = bare[c][y * w + x];
                int inside = 0, sx, sy;
                float share;

                if (!within[y * w + x])
                    continue;
                for (sy = 0; sy < SAMPLES; sy++)
                    for (sx = 0; sx < SAMPLES; sx++) {
                        const float px = (float)x + ((float)sx + 0.5f) / SAMPLES;
                        const float py = (float)y + ((float)sy + 0.5f) / SAMPLES;
                        const float d = swap_only ? original_shape_distance(draw_circle, &part->letter_box, px, py)
                                                  : letter_distance(button, &part->letter_box, px, py);

                        inside += d <= line;
                    }
                share = (float)inside / (SAMPLES * SAMPLES);
                for (k = 0; k < 3; k++)
                    p[k] = (unsigned char)lroundf(b[k] * (1.0f - share) + ink[k] * 255.0f * share);
                p[3] = (unsigned char)lroundf(b[3]);
            }
    }
    return 1;
}

/* Whether texel (x, y) of letter (B, T or S) of width by height is part of its core: upright
 * strokes stroke texels wide, level lines level texels high (0 for 1). */
static int letter_texel(char letter, int width, int height, int stroke, int level, int x, int y) {
    const int rows = level > 0 ? level : 1;
    const int middle = (height - rows) / 2;
    const int top = y < rows, centre = y >= middle && y < middle + rows, bottom = y >= height - rows;

    if (letter == 'T')
        return top || (x >= (width - stroke) / 2 && x < (width - stroke) / 2 + stroke);
    if (letter == 'S')
        return top || centre || bottom || (y < middle && x < stroke) || (y >= middle + rows && x >= width - stroke);
    /* B: three level lines that stop one texel short of the right, joined by upright strokes. */
    if (top || centre || bottom)
        return x < width - 1;
    return x < stroke || x >= width - stroke;
}

#define LABEL_SPAN 32

/* The share (0 to 9) of a soft letter at texel x, y of its cell, 0 outside it. */
static int glyph_share(const LabelPart *part, int x, int y) {
    if (x < 0 || y < 0 || x >= part->letter_width || y >= part->letter_height)
        return 0;
    return part->glyph[y][x] - '0';
}

/* Paints the letter of a name whose letters drop a shadow down and left on a flat plate
 * (LabelPart plain 2). The digit box is filled row by row from the plate beside it, then the
 * letter is drawn in the colour of the digit's brightest texel with its shadow in the colour of
 * the digit's darkest. 1 when painted, 0 when the digit is not found. */
static int paint_shadow_label(const Picture *picture, const LabelPart *part) {
    const int left = part->digit_box[0], top = part->digit_box[1];
    const int right = part->digit_box[2], bottom = part->digit_box[3];
    unsigned char light[4], dark[4];
    int lightest = -1, darkest = 256, cores = 0, u, v, k;

    for (v = top; v <= bottom; v++)
        for (u = left; u <= right; u++) {
            const unsigned char *p = texel(picture, u, v);
            const int b = p ? brightness(p) : 0;

            if (!p)
                return 0;
            cores += b >= part->core_level;
            if (b > lightest)
                lightest = b, memcpy(light, p, 4);
            if (b < darkest)
                darkest = b, memcpy(dark, p, 4);
        }
    if (cores < part->letter_height || !texel(picture, left - 1, top) || !texel(picture, right + 1, bottom))
        return 0;
    for (v = top; v <= bottom; v++) {
        const unsigned char *a = texel(picture, left - 1, v), *b = texel(picture, right + 1, v);

        for (u = left; u <= right; u++) {
            unsigned char *p = texel(picture, u, v);
            const int from_a = right + 1 - u, from_b = u - (left - 1);

            for (k = 0; k < 4; k++)
                p[k] = (unsigned char)((a[k] * from_a + b[k] * from_b + (from_a + from_b) / 2) / (from_a + from_b));
        }
    }
    for (v = top; v <= bottom; v++)
        for (u = left; u <= right; u++) {
            unsigned char *p = texel(picture, u, v);
            const int x = u - part->letter_x, y = v - part->letter_y, share = glyph_share(part, x, y);

            if (share > 0) {
                for (k = 0; k < 4; k++)
                    p[k] = (unsigned char)lroundf((float)p[k] * (1.0f - (float)share / 9.0f) +
                                                  (float)light[k] * (float)share / 9.0f);
            } else if (glyph_share(part, x + 1, y - 1) == 9) {
                memcpy(p, dark, 4);
            }
        }
    return 1;
}

/* Paints the letter of the Xbox name over the digit of a shoulder button's name. The digit's
 * core and outline become the plate around them, each row filled between the nearest texels of
 * the plate on either side. The letter is then drawn in the colour of the digit's core with an
 * outline in the colour of the digit's outline. 1 when painted, 0 when the digit is not found. */
static int paint_label(const Picture *picture, const LabelPart *part) {
    const int left = part->digit_box[0] - 1, top = part->digit_box[1] - 1;
    const int width = part->digit_box[2] - part->digit_box[0] + 3;
    const int height = part->digit_box[3] - part->digit_box[1] + 3;
    unsigned char core[LABEL_SPAN][LABEL_SPAN], clear[LABEL_SPAN][LABEL_SPAN], near_core[LABEL_SPAN][LABEL_SPAN];
    unsigned char before[LABEL_SPAN][LABEL_SPAN][4];
    float core_values[4][LABEL_SPAN * LABEL_SPAN], edge_values[4][LABEL_SPAN * LABEL_SPAN];
    float core_colour[4], edge_colour[4];
    int core_count = 0, edge_count = 0, x, y, k, dx, dy;

    if (part->plain == 2)
        return part->glyph ? paint_shadow_label(picture, part) : 0;
    if (width > LABEL_SPAN || height > LABEL_SPAN)
        return 0;
    /* The texels around the digit box, one more each side, before painting. */
    for (y = 0; y < height; y++)
        for (x = 0; x < width; x++) {
            const unsigned char *p = texel(picture, left + x, top + y);

            if (!p)
                return 0;
            memcpy(before[y][x], p, 4);
            core[y][x] = brightness(p) >= part->core_level && p[3] != 0;
        }
    /* What is cleared: the digit's core inside the box and its neighbours. */
    memset(clear, 0, sizeof(clear));
    for (y = 1; y < height - 1; y++)
        for (x = 1; x < width - 1; x++)
            if (core[y][x])
                for (dy = part->plain ? 0 : -1; dy <= (part->plain ? 0 : 1); dy++)
                    for (dx = part->plain ? 0 : -1; dx <= (part->plain ? 0 : 1); dx++)
                        clear[y + dy][x + dx] = 1;
    for (y = 0; y < height; y++)
        for (x = 0; x < width; x++) {
            near_core[y][x] = 0;
            for (dy = -1; dy <= 1; dy++)
                for (dx = -1; dx <= 1; dx++) {
                    const unsigned char *p = texel(picture, left + x + dx, top + y + dy);

                    if (p && brightness(p) >= part->core_level && p[3] != 0)
                        near_core[y][x] = 1;
                }
            if (!clear[y][x])
                continue;
            for (k = 0; k < 4; k++) {
                if (core[y][x] && y > 0 && y < height - 1 && x > 0 && x < width - 1)
                    core_values[k][core_count] = before[y][x][k];
                else if (!core[y][x])
                    edge_values[k][edge_count] = before[y][x][k];
            }
            if (core[y][x] && y > 0 && y < height - 1 && x > 0 && x < width - 1)
                core_count++;
            else if (!core[y][x])
                edge_count++;
        }
    if (core_count < part->letter_height || (edge_count == 0 && !part->plain))
        return 0;
    for (k = 0; k < 4; k++) {
        core_colour[k] = middle_value(core_values[k], core_count);
        edge_colour[k] = edge_count > 0 ? middle_value(edge_values[k], edge_count) : 0.0f;
    }
    if (part->plain) {
        /* Letters on a clear layer soften their edges with coverage: the letter takes the colour
         * of the digit's most covered texel. */
        int best = -1;

        for (y = 1; y < height - 1; y++)
            for (x = 1; x < width - 1; x++)
                if (core[y][x] && (best < 0 || before[y][x][3] > before[best / LABEL_SPAN][best % LABEL_SPAN][3]))
                    best = y * LABEL_SPAN + x;
        for (k = 0; k < 4 && best >= 0; k++)
            core_colour[k] = before[best / LABEL_SPAN][best % LABEL_SPAN][k];
    }
    /* The plate under the digit, row by row from the nearest plate texels on either side. */
    for (y = 0; y < height; y++)
        for (x = 0; x < width; x++) {
            const unsigned char *from[2] = {0, 0};
            int distance[2] = {0, 0}, side;
            unsigned char *p;

            if (!clear[y][x])
                continue;
            for (side = 0; side < 2; side++) {
                int step = side == 0 ? -1 : 1, u;

                for (u = x + step; u >= -LABEL_SPAN && u < width + LABEL_SPAN; u += step) {
                    const unsigned char *q = texel(picture, left + u, top + y);
                    int plate;

                    if (!q)
                        break;
                    if (u >= 0 && u < width)
                        plate = !clear[y][u] && !near_core[y][u];
                    else {
                        plate = 1;
                        for (dy = -1; dy <= 1 && plate; dy++)
                            for (dx = -1; dx <= 1 && plate; dx++) {
                                const unsigned char *n = texel(picture, left + u + dx, top + y + dy);

                                if (n && brightness(n) >= part->core_level && n[3] != 0)
                                    plate = 0;
                            }
                    }
                    if (plate) {
                        from[side] = u >= 0 && u < width ? before[y][u] : q;
                        distance[side] = u > x ? u - x : x - u;
                        break;
                    }
                }
            }
            p = texel(picture, left + x, top + y);
            for (k = 0; k < 4; k++) {
                if (from[0] && from[1])
                    p[k] = (unsigned char)((from[0][k] * distance[1] + from[1][k] * distance[0] +
                                            (distance[0] + distance[1]) / 2) /
                                           (distance[0] + distance[1]));
                else if (from[0] || from[1])
                    p[k] = (from[0] ? from[0] : from[1])[k];
            }
        }
    /* A letter with soft edges: each texel takes the letter's colour by its share, the colour of
     * the digit's row on a plate whose letters shade from row to row, the core colour on a clear
     * layer, where the texel's cover is the larger of the two. */
    if (part->glyph) {
        for (y = 0; y < part->letter_height; y++)
            for (x = 0; x < part->letter_width; x++) {
                unsigned char *p = texel(picture, part->letter_x + x, part->letter_y + y);
                const float share = (float)(part->glyph[y][x] - '0') / 9.0f;
                const int row = part->letter_y + y - top;
                float colour[4];
                int best = -1;

                if (!p || share <= 0.0f)
                    continue;
                memcpy(colour, core_colour, sizeof(colour));
                for (dx = 1; !part->plain && row > 0 && row < height - 1 && dx < width - 1; dx++)
                    if (core[row][dx] && (best < 0 || brightness(before[row][dx]) > brightness(before[row][best])))
                        best = dx;
                for (k = 0; k < 4 && best >= 0; k++)
                    colour[k] = before[row][best][k];
                if (part->plain) {
                    const float cover = share * colour[3];

                    if (cover > (float)p[3]) {
                        for (k = 0; k < 3; k++)
                            p[k] = (unsigned char)lroundf(colour[k]);
                        p[3] = (unsigned char)lroundf(cover);
                    }
                } else {
                    for (k = 0; k < 4; k++)
                        p[k] = (unsigned char)lroundf((float)p[k] * (1.0f - share) + colour[k] * share);
                }
            }
        return 1;
    }
    /* The letter, then its outline where nothing else of the name is. */
    for (y = -1; y <= part->letter_height; y++)
        for (x = -1; x <= part->letter_width; x++) {
            unsigned char *p = texel(picture, part->letter_x + x, part->letter_y + y);
            int is_core = x >= 0 && y >= 0 && x < part->letter_width && y < part->letter_height &&
                          letter_texel(part->letter, part->letter_width, part->letter_height, part->stroke, part->level, x, y);
            int is_edge = 0;

            if (!p)
                continue;
            for (dy = -1; dy <= 1 && !is_core && !is_edge; dy++)
                for (dx = -1; dx <= 1 && !is_edge; dx++) {
                    const int lx = x + dx, ly = y + dy;

                    is_edge = lx >= 0 && ly >= 0 && lx < part->letter_width && ly < part->letter_height &&
                              letter_texel(part->letter, part->letter_width, part->letter_height, part->stroke, part->level, lx, ly);
                }
            if (is_core)
                for (k = 0; k < 4; k++)
                    p[k] = (unsigned char)lroundf(core_colour[k]);
            else if (is_edge && !part->plain && brightness(p) < part->core_level)
                for (k = 0; k < 4; k++)
                    p[k] = (unsigned char)lroundf(edge_colour[k]);
        }
    return 1;
}

/* The letters of the Xbox names written in full, six texels high, in the square shapes of the
 * letters they replace. */
static const struct {
    char letter;
    int bold;
    const char *rows[6];
} word_glyphs[] = {
    {'B', 0, {"###.", "#..#", "###.", "#..#", "#..#", "###."}},
    {'A', 0, {"####", "#..#", "#..#", "####", "#..#", "#..#"}},
    {'C', 0, {"###", "#..", "#..", "#..", "#..", "###"}},
    {'K', 0, {"#..#", "#.#.", "##..", "#.#.", "#..#", "#..#"}},
    {'B', 1, {"#####.", "##..##", "#####.", "##..##", "##..##", "#####."}},
    {'A', 1, {".####.", "##..##", "##..##", "######", "##..##", "##..##"}},
    {'C', 1, {".#####", "##....", "##....", "##....", "##....", ".#####"}},
    {'K', 1, {"##..##", "##.##.", "####..", "####..", "##.##.", "##..##"}},
    /* Five rows high with strokes two texels wide. */
    {'B', 2, {"####.", "##.##", "####.", "##.##", "####."}},
    {'A', 2, {".###.", "##.##", "#####", "##.##", "##.##"}},
    {'C', 2, {".####", "##...", "##...", "##...", ".####"}},
    {'K', 2, {"##.##", "####.", "###..", "####.", "##.##"}},
};

/* Whether texel x, y of the letters of a word part is a letter's core. */
static int word_texel(const WordPart *part, int u, int v) {
    size_t i, g;

    if (v < part->top || v >= part->top + part->height || part->height > 6 ||
        part->height != (part->bold == 2 ? 5 : 6))
        return 0;
    for (i = 0; i < WORD_LETTERS && part->word[i] != 0; i++)
        for (g = 0; g < sizeof(word_glyphs) / sizeof(word_glyphs[0]); g++)
            if (word_glyphs[g].letter == part->word[i] && word_glyphs[g].bold == part->bold) {
                const char *row = word_glyphs[g].rows[v - part->top];
                const int x = u - part->letter_x[i];

                if (x >= 0 && x < (int)strlen(row) && row[x] == '#')
                    return 1;
            }
    return 0;
}

/* Paints the Xbox name over a name written in full. The old letters and their outlines become the
 * plate's colour, the middle of the box's other texels, and the new letters are drawn in the
 * colour of the old letters' cores with an outline in the colour of their outlines. 1 when
 * painted, 0 when the old letters are not found. */
#define WORD_SPAN 48

static int paint_word(const Picture *picture, const WordPart *part) {
    const int left = part->box[0] - 1, top = part->box[1] - 1;
    const int width = part->box[2] - part->box[0] + 3, height = part->box[3] - part->box[1] + 3;
    static unsigned char core[WORD_SPAN][WORD_SPAN], near_core[WORD_SPAN][WORD_SPAN];
    static float values[3][4][WORD_SPAN * WORD_SPAN];
    float colour[3][4];
    int count[3] = {0, 0, 0}, x, y, k, dx, dy;

    if (width > WORD_SPAN || height > WORD_SPAN)
        return 0;
    for (y = 0; y < height; y++)
        for (x = 0; x < width; x++) {
            const unsigned char *p = texel(picture, left + x, top + y);

            if (!p)
                return 0;
            core[y][x] = y > 0 && x > 0 && y < height - 1 && x < width - 1 && brightness(p) >= part->core_level &&
                         p[3] != 0;
        }
    /* The texels of the box by kind: 0 a letter's core, 1 its outline, 2 the plate. */
    for (y = 0; y < height; y++)
        for (x = 0; x < width; x++) {
            const unsigned char *p = texel(picture, left + x, top + y);
            int kind;

            near_core[y][x] = 0;
            for (dy = -1; dy <= 1; dy++)
                for (dx = -1; dx <= 1; dx++)
                    if (y + dy >= 0 && y + dy < height && x + dx >= 0 && x + dx < width && core[y + dy][x + dx])
                        near_core[y][x] = 1;
            kind = core[y][x] ? 0 : near_core[y][x] ? 1 : 2;
            for (k = 0; k < 4; k++)
                values[kind][k][count[kind]] = p[k];
            count[kind]++;
        }
    if (count[0] < part->height * 2 || count[1] == 0 || count[2] == 0)
        return 0;
    for (k = 0; k < 4; k++) {
        colour[0][k] = middle_value(values[0][k], count[0]);
        colour[1][k] = middle_value(values[1][k], count[1]);
        colour[2][k] = middle_value(values[2][k], count[2]);
    }
    if (part->outline == 3) {
        /* The edge under the old letters: the middle colour of the texels below their cores. */
        float edge[4][WORD_SPAN];
        int edges = 0;

        for (x = 1; x < width - 1; x++)
            if (core[height - 2][x] || core[height - 3][x])
                for (k = 0; k < 4; k++)
                    edge[k][edges] = texel(picture, left + x, top + height - 1)[k], edges += k == 3;
        for (k = 0; k < 4 && edges > 0; k++)
            colour[1][k] = middle_value(edge[k], edges);
        for (y = 1; y < height; y++) {
            const unsigned char *a = texel(picture, left, top + y), *b = texel(picture, left + width - 1, top + y);
            unsigned char from[2][4];

            memcpy(from[0], a, 4);
            memcpy(from[1], b, 4);
            for (x = 1; x < width - 1; x++) {
                unsigned char *p = texel(picture, left + x, top + y);

                for (k = 0; k < 4; k++)
                    p[k] = (unsigned char)((from[0][k] * (width - 1 - x) + from[1][k] * x + (width - 1) / 2) /
                                           (width - 1));
            }
        }
        for (y = 1; y < height; y++)
            for (x = 1; x < width - 1; x++) {
                unsigned char *p = texel(picture, left + x, top + y);

                if (word_texel(part, left + x, top + y))
                    for (k = 0; k < 4; k++)
                        p[k] = (unsigned char)lroundf(colour[0][k]);
                else if (word_texel(part, left + x, top + y - 1))
                    for (k = 0; k < 4; k++)
                        p[k] = (unsigned char)lroundf(colour[1][k]);
            }
        return 1;
    }
    if (part->outline == 2) {
        /* A clear layer: the box is cleared and the letters take the colour of the old letters'
         * most covered texel. */
        int best = -1;

        for (y = 1; y < height - 1; y++)
            for (x = 1; x < width - 1; x++) {
                unsigned char *p = texel(picture, left + x, top + y);

                if (core[y][x] && (best < 0 || p[3] > colour[2][3]))
                    for (k = 0, best = 1; k < 4; k++)
                        colour[2][k] = p[k];
            }
        for (y = 1; y < height - 1; y++)
            for (x = 1; x < width - 1; x++) {
                unsigned char *p = texel(picture, left + x, top + y);
                const int letter = word_texel(part, left + x, top + y);

                for (k = 0; k < 4; k++)
                    p[k] = letter ? (unsigned char)lroundf(colour[2][k]) : 0;
            }
        return 1;
    }
    if (!part->outline) {
        /* Each stroke texel from the nearest texels of the plate on either side of it. */
        static unsigned char before[WORD_SPAN][WORD_SPAN][4];

        for (y = 0; y < height; y++)
            for (x = 0; x < width; x++)
                memcpy(before[y][x], texel(picture, left + x, top + y), 4);
        for (y = 1; y < height - 1; y++)
            for (x = 1; x < width - 1; x++) {
                unsigned char *p = texel(picture, left + x, top + y);
                int a = x - 1, b = x + 1;

                if (!core[y][x])
                    continue;
                while (a > 0 && core[y][a])
                    a--;
                while (b < width - 1 && core[y][b])
                    b++;
                for (k = 0; k < 4; k++)
                    p[k] = (unsigned char)((before[y][a][k] * (b - x) + before[y][b][k] * (x - a) + (b - a) / 2) /
                                           (b - a));
            }
        for (y = 0; y < height; y++)
            for (x = 0; x < width; x++)
                if (word_texel(part, left + x, top + y)) {
                    unsigned char *p = texel(picture, left + x, top + y);

                    for (k = 0; k < 4; k++)
                        p[k] = (unsigned char)lroundf(colour[0][k]);
                }
        return 1;
    }
    for (y = 0; y < height; y++)
        for (x = 0; x < width; x++) {
            unsigned char *p = texel(picture, left + x, top + y);
            const int u = left + x, v = top + y;
            int kind = 2, is_core = word_texel(part, u, v), is_edge = 0;

            for (dy = -1; dy <= 1 && !is_core && !is_edge; dy++)
                for (dx = -1; dx <= 1 && !is_edge; dx++)
                    is_edge = word_texel(part, u + dx, v + dy);
            if (is_core)
                kind = 0;
            else if (is_edge)
                kind = 1;
            else if (!near_core[y][x])
                continue;
            for (k = 0; k < 4; k++)
                p[k] = (unsigned char)lroundf(colour[kind][k]);
        }
    return 1;
}

/* Whether column u of the rows top to bottom holds nothing but the ground: clear texels. */
static int column_clear(const Picture *picture, int u, int top, int bottom) {
    int v;

    for (v = top; v <= bottom; v++) {
        const unsigned char *p = texel(picture, u, v);

        if (!p || p[3] != 0)
            return 0;
    }
    return 1;
}

/* Takes a word out of a name written on a clear layer (SplicePart). 1 when painted, 0 when the
 * columns around the cut are not clear. */
static int paint_splice(const Picture *picture, const SplicePart *part) {
    const int left = part->box[0], right = part->box[2], top = part->box[1], bottom = part->box[3];
    const int cut = part->cut[1] - part->cut[0], to_right = cut / 2, to_left = cut - to_right;
    unsigned char row[LABEL_SPAN * 8][4];
    int u, v, k;

    if (right - left + 1 > LABEL_SPAN * 8 || cut <= 0 || !column_clear(picture, part->cut[0] - 1, top, bottom) ||
        !column_clear(picture, part->cut[1] - 1, top, bottom) || column_clear(picture, part->cut[0], top, bottom))
        return 0;
    for (v = top; v <= bottom; v++) {
        for (u = left; u <= right; u++)
            memcpy(row[u - left], texel(picture, u, v), 4);
        for (u = left; u <= right; u++) {
            unsigned char *p = texel(picture, u, v);
            int from;

            if (u >= left + to_right && u < part->cut[0] + to_right)
                from = u - to_right;
            else if (u >= part->cut[1] - to_left && u <= right - to_left)
                from = u + to_left;
            else
                from = -1;
            for (k = 0; k < 4; k++)
                p[k] = from >= 0 ? row[from - left][k] : 0;
        }
    }
    return 1;
}

int x1_buttons_paint(const char *game_path, unsigned int base_block, unsigned int palette_block, int left, int top,
                     int width, int height, unsigned char *rgba) {
    const Picture picture = {rgba, left, top, width, height};
    const int swap_only = buttons_original_swap_only();
    const int swap = buttons_swap();
    int painted = 0;
    size_t i;

    if (!game_path)
        return 0;
    for (i = 0; i < FACE_PARTS; i++)
        if (part_applies(game_path, base_block, palette_block, face_parts[i].file, face_parts[i].palette_rule,
                         face_parts[i].palette_block))
            painted += paint_faces(&picture, &face_parts[i], swap_only, swap);
    if (swap_only)
        return painted;
    for (i = 0; i < LABEL_PARTS; i++)
        if (part_applies(game_path, base_block, palette_block, label_parts[i].file, label_parts[i].palette_rule,
                         label_parts[i].palette_block))
            painted += paint_label(&picture, &label_parts[i]);
    for (i = 0; i < WORD_PARTS; i++)
        if (part_applies(game_path, base_block, palette_block, word_parts[i].file, word_parts[i].palette_rule,
                         word_parts[i].palette_block))
            painted += paint_word(&picture, &word_parts[i]);
    for (i = 0; i < SPLICE_PARTS; i++)
        if (part_applies(game_path, base_block, palette_block, splice_parts[i].file, splice_parts[i].palette_rule,
                         splice_parts[i].palette_block))
            painted += paint_splice(&picture, &splice_parts[i]);
    return painted;
}
