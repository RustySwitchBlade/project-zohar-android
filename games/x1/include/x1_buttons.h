/* The button symbols that Episode I shows: the console's, as the original drew them, or the Xbox
 * ones in the same places by position (zi_button_symbols in zohar/zi.h).
 *
 * The game names a pad button in two ways. Its texts write the face buttons as the font's
 * shape characters (circle, cross, triangle, square), mostly behind a colour code, and the
 * other buttons as words (L1, R2, START, SELECT, Left Analog Stick, Directional Buttons). Its
 * window texture, the battle's status sheet and the help pages and button pictures of the
 * minigames hold pictures of the buttons, which are drawn as sprites or by models.
 *
 * With the Xbox set chosen, each kind is changed where it is drawn, so that the choice can change
 * from one frame to the next and nothing the game keeps or decides depends on it:
 *
 * - x1_buttons_text rewrites a text as the font module prints or measures it: a shape that names a
 *   button becomes a glyph of the Xbox letters in a ring, its colour code the Xbox colour, and
 *   the words the Xbox names. The bytes the game keeps, wraps and types out stay the original's.
 * - x1_buttons_glyph_image is the picture of those glyphs, drawn by code in the style of the
 *   font's own shapes.
 * - x1_buttons_paint draws the Xbox buttons into a copy of a picture, from the picture's own
 *   pixels, and x1_buttons_picture_part says which sprites are to be drawn from that copy
 *   (x1_battle_ui_buttons and x1_texture_set_buttons in x1_battle_ui.h, the picture archives in
 *   x1_bxx_pictures.c, the texture sets of models in x1_nml.c).
 *
 * With the console's set chosen every function here leaves what it is given as it is. */
#ifndef X1_BUTTONS_H
#define X1_BUTTONS_H

#include <stddef.h>

#include "zohar/zr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Non-zero while button symbols differ from the unswapped console set (Xbox symbols, confirm/cancel
 * swap, or both). Encodes (xbox ? 1 : 0) | (swap ? 2 : 0) so callers can detect any change.
 * Atomic reads: ask it each time something is drawn. */
int x1_buttons_xbox(void);

/* The two-byte codes x1_buttons_text writes for the Xbox face buttons, in the row of the font's
 * shapes where the character set leaves codes unassigned: A, B, X, Y. */
#define X1_BUTTONS_GLYPH_FIRST 0xA2B0u
#define X1_BUTTONS_GLYPH_COUNT 4
/* The size of one glyph cell, that of the font's full-width glyphs. */
#define X1_BUTTONS_GLYPH_WIDTH 20
#define X1_BUTTONS_GLYPH_HEIGHT 24

/* The text to print or measure for `text`: `text` itself with the console's set or when nothing
 * in it names a button, otherwise the rewritten text in `buffer`. The rewrite never makes a text
 * longer, and a text longer than the buffer is left as it is. Reads the font's control codes with
 * their operands, so a text may hold zero bytes as operands. */
const char *x1_buttons_text(const char *text, char *buffer, size_t size);
/* The rewrite itself, whatever the set: what x1_buttons_text gives with the Xbox set. */
const char *x1_buttons_text_xbox(const char *text, char *buffer, size_t size);

/* The cell of an Xbox glyph code in the glyph image, or -1 for any other two-byte code. */
int x1_buttons_glyph_cell(unsigned int code);
/* The coverage of the glyph cells, X1_BUTTONS_GLYPH_COUNT cells side by side, one byte per pixel
 * with the levels of the font's sheets (0, 85, 170, 255). */
const unsigned char *x1_buttons_glyph_coverage(int *width, int *height);
/* The image of those cells for the current session, made at its first use as the font's sheets
 * are: grey of the coverage, opaque on the original scale where it is not zero. Null without a
 * session. */
ZrImage *x1_buttons_glyph_image(int *width, int *height);

/* Whether any button rule applies to a picture of the set at game_path with base_block and
 * palette_block in the current button mode. Fast coarse check before per-sprite UV testing. */
int x1_buttons_picture_has_rules(const char *game_path, unsigned int base_block, unsigned int palette_block);
/* Whether the sprite that reads the window texels u0, v0 to u1, v1 (either corner first, the
 * end beyond the last texel) of a picture of the set at game_path, whose texels start at
 * base_block of the set and which is read through palette_block, shows a part that
 * x1_buttons_paint changes. */
int x1_buttons_picture_part(const char *game_path, unsigned int base_block, unsigned int palette_block, int u0, int v0,
                            int u1, int v1);
/* Draws the Xbox buttons over the console's in rgba, the width by height pixels of that picture
 * of the set at game_path, whose top left pixel is texel (left, top) of its window. Each part is
 * checked before it is painted (the shapes must differ between the cells, the digit or the word
 * must be where it is expected, the gaps around a word to take out must be clear) and left as it
 * is otherwise. The number of parts painted, 0 when the picture holds none. */
int x1_buttons_paint(const char *game_path, unsigned int base_block, unsigned int palette_block, int left, int top,
                     int width, int height, unsigned char *rgba);

#ifdef __cplusplus
}
#endif

#endif
