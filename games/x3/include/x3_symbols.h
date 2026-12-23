/* The Xbox set of the button symbols that the game draws (zi_button_symbols).
 *
 * The game draws the console controller's buttons from its own pictures: the command icons of the
 * battle, the round buttons of the menus and the talk windows, the plates and the controller
 * screen of the options, and the four symbol glyphs of the font. When the Xbox set is asked for,
 * the sprites that show such a button take their texels from a copy of the picture whose button
 * cells are painted again by the code below, at the same size and in the same places, so that
 * every texture coordinate stays as it was. The copy is made from the original pixels the first
 * time a sprite needs it. It is a twin of its own for the texture replacement, named by the path of
 * the original with "#xbox" after it, so a mod can replace it apart from the original. With the
 * console's set nothing of this runs and the pictures are the original ones.
 *
 * The Xbox set is chosen by position: cross is A, circle B, square X, triangle Y, L1 LB, R1 RB,
 * L2 LT, R2 RT, L3 LS, R3 RS. See docs/x3/button-symbols.md. */
#ifndef X3_SYMBOLS_H
#define X3_SYMBOLS_H

#include "engine/zgs_texture_set.h"
#include "zohar/zr_scene.h"

#include <stddef.h>
#include <stdint.h>

/* Non-zero while button symbols differ from the unswapped console set (Xbox symbols, confirm/cancel
 * swap, or both). Encodes (xbox ? 1 : 0) | (swap ? 2 : 0) so callers can detect any change.
 * Asked at each draw. */
int x3_symbols_xbox(void);

/* Notes that image is the picture of set at the given window, as the drawing code looked it up
 * (match_palette as zgs_texture_set_image takes it).
 * Only the windows that hold button cells are kept, and only while the Xbox set is shown. */
void x3_symbols_note(const ZrImage *image, ZgsTextureSet *set, unsigned int base_block, unsigned int buffer_width,
                     unsigned int pixel_format, int match_palette, unsigned int palette_block);
/* The picture to draw a sprite of image with, whose texels span u0 to u1 and v0 to v1 (whole
 * texels, in any order): the Xbox copy when the Xbox set is shown and the sprite shows a button
 * cell of a noted image, otherwise null and the sprite keeps its picture. A white button that the
 * game tints with the console's color of the button gets the Xbox color in rgba (the sprite's
 * color, R in the low byte). */
ZrImage *x3_symbols_sprite_image(const ZrImage *image, int u0, int v0, int u1, int v1, uint32_t *rgba);
/* Forgets the noted pictures and destroys the copies: the sets they came from are closed or
 * replaced. */
void x3_symbols_forget(void);

/* The button that a symbol glyph of a text names, or -1: text points at the two bytes of a character and before is
 * the character drawn before it, or 0. The texts write a button between angle brackets, between parentheses, or before
 * the word "button". A symbol that stands alone is a mark, as the circle and the triangle of the attribute tables, and
 * stays as it is. */
int x3_symbols_font_button(const unsigned char *text, unsigned char before);
/* The picture that holds the four glyphs of the Xbox buttons in the current font and colors, and the texel corner of
 * a button's glyph in it. The glyphs lie in their cells as the symbols they replace do in the font's. */
ZrImage *x3_symbols_font_sheet(int *width, int *height);
void x3_symbols_font_origin(int button, int *u, int *v);

/* The text with the Xbox names of the buttons in place of the console's (see x3_symbols.c,
 * Words): text holds length bytes without control codes, out receives the result and a
 * terminating zero. Returns the length of the result, never more than length. */
size_t x3_symbols_words(const char *text, size_t length, char *out, size_t size);
/* The same for a text of which the first shown bytes are revealed: *out_shown receives how many
 * bytes of out show as much of it. */
size_t x3_symbols_words_shown(const char *text, size_t length, size_t shown, char *out, size_t size, size_t *out_shown);

/* The Xbox copy of a model texture set whose textures carry button symbols (the HaKox gimmick
 * blocks), or null for any other set. The returned set is named with "#xbox" for texture
 * replacement and belongs to the caller (zr_texture_set_close). */
ZrTextureSet *x3_symbols_model_set(ZrContext *context, ZfsSystem *files, const uint8_t key[16]);

/* The buttons, in the order of the console's face buttons. */
enum { X3_SYMBOL_CIRCLE, X3_SYMBOL_CROSS, X3_SYMBOL_SQUARE, X3_SYMBOL_TRIANGLE };

/* ---- The painters, for the tests ---- */

/* Paints the cells of the button symbols of one picture: path and window name it, rgba holds its
 * width x height pixels and source_pixels gives the pixels of another palette of the same window
 * (for the colors of the buttons drawn with other palettes), or null. Returns the number of cells
 * painted. */
typedef unsigned char *(*X3SymbolsSource)(void *context, unsigned int palette_block, int *width, int *height);
int x3_symbols_paint(const char *path, unsigned int base_block, unsigned int buffer_width, unsigned int pixel_format,
                     unsigned int palette_block, unsigned char *rgba, int width, int height,
                     X3SymbolsSource source_pixels, void *source_context);
/* Paints the Xbox letter for button (X3_SYMBOL_*) onto a HaKox block tile in its original tile
 * colors, keeping the outer margin, the inner frame and the bottom orientation notch untouched.
 * Returns 1 when painted, 0 otherwise. */
int x3_symbols_paint_block(int button, unsigned char *rgba, int width, int height);
/* The levels (0 to 3) of the four glyphs of the Xbox buttons made from the font's bytes: a plane of four glyphs side
 * by side, 4 * X3_FONT_GLYPH_WIDTH wide and X3_FONT_GLYPH_HEIGHT high. */
void x3_symbols_font_plane(const unsigned char *font_bytes, unsigned char *plane);
/* Paints the four symbol glyphs of a font sheet of coverage (one byte a pixel, width x height):
 * cells holds the texel corners of the circle, cross, square and triangle glyphs (x, y pairs) and
 * cell_width and cell_height their size. */
void x3_symbols_paint_font(unsigned char *coverage, int width, int height, const int cells[4][2], int cell_width,
                           int cell_height);

#endif
