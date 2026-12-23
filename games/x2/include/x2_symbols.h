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
 * L2 LT, R2 RT, L3 LS, R3 RS. See docs/x2/button-symbols.md. */
#ifndef X2_SYMBOLS_H
#define X2_SYMBOLS_H

#include "engine/zgs_texture_set.h"
#include "zohar/zr.h"

#include <stddef.h>
#include <stdint.h>

/* Non-zero while button symbols differ from the unswapped console set (Xbox symbols, confirm/cancel
 * swap, or both). Encodes (xbox ? 1 : 0) | (swap ? 2 : 0) so callers can detect any change.
 * Asked at each draw. */
int x2_symbols_xbox(void);

/* Notes that image is the picture of set at the given window, as the drawing code looked it up
 * (match_palette as zgs_texture_set_image takes it).
 * Only the windows that hold button cells are kept, and only while the Xbox set is shown. */
void x2_symbols_note(const ZrImage *image, ZgsTextureSet *set, unsigned int base_block, unsigned int buffer_width,
                     unsigned int pixel_format, int match_palette, unsigned int palette_block);
/* The picture to draw a sprite of image with, whose texels span u0 to u1 and v0 to v1 (whole
 * texels, in any order): the Xbox copy when the Xbox set is shown and the sprite shows a button
 * cell of a noted image, otherwise null and the sprite keeps its picture. A white button that the
 * game tints with the console's color of the button gets the Xbox color in rgba (the sprite's
 * color, R in the low byte). */
ZrImage *x2_symbols_sprite_image(const ZrImage *image, int u0, int v0, int u1, int v1, uint32_t *rgba);
/* Forgets the noted pictures and destroys the copies: the sets they came from are closed or
 * replaced. */
void x2_symbols_forget(void);
/* Forgets only the noted pictures belonging to set without touching font copies. */
void x2_symbols_forget_set(const ZgsTextureSet *set);
/* Forgets all noted pictures without touching font copies. */
void x2_symbols_forget_pictures(void);
/* Forgets only the painted font sheet copies without touching picture copies. */
void x2_symbols_forget_font(void);

/* The button whose symbol glyph of the font lies at the sheet and texel corner, or -1. The font
 * module asks it with the corner of each glyph it draws. */
int x2_symbols_font_glyph(int sheet, int u, int v);
/* The sheet of the current font with its four symbol glyphs painted as the Xbox buttons, or null. */
ZrImage *x2_symbols_font_image(int sheet);
/* The color of a symbol glyph of the Xbox set for the color the text gives it: the console's
 * colors of the cross and the triangle become the green of A and the yellow of Y. rgb holds the
 * three channels on the original scale and is changed in place. */
void x2_symbols_font_color(int button, unsigned char rgb[3]);
/* Whether a symbol glyph drawn in the color rgb names a button. The texts color the symbols that
 * name buttons. A symbol in the plain grey of the text is a mark, as the cross of a quantity
 * ("Stock x"), and stays as it is. */
int x2_symbols_font_names_button(const unsigned char rgb[3]);

/* The text with the Xbox names of the buttons in place of the console's (see x2_symbols.c,
 * Words): text holds length bytes without control codes, out receives the result and a
 * terminating zero. Returns the length of the result, never more than length. */
size_t x2_symbols_words(const char *text, size_t length, char *out, size_t size);
/* The same for a text of which the first shown bytes are revealed: *out_shown receives how many
 * bytes of out show as much of it. */
size_t x2_symbols_words_shown(const char *text, size_t length, size_t shown, char *out, size_t size,
                              size_t *out_shown);
/* Rewrites only console controller phrases ("analog controller's" -> "controller's", etc.),
 * leaving button names as they are when PlayStation symbols are active. */
size_t x2_symbols_controller_words_shown(const char *text, size_t length, size_t shown, char *out, size_t size,
                                         size_t *out_shown);

/* The buttons, in the order of the console's face buttons. */
enum { X2_SYMBOL_CIRCLE, X2_SYMBOL_CROSS, X2_SYMBOL_SQUARE, X2_SYMBOL_TRIANGLE };

/* ---- The painters, for the tests ---- */

/* Paints the cells of the button symbols of one picture: path and window name it, rgba holds its
 * width x height pixels and source_pixels gives the pixels of another palette of the same window
 * (for the colors of the buttons drawn with other palettes), or null. Returns the number of cells
 * painted. */
typedef unsigned char *(*X2SymbolsSource)(void *context, unsigned int palette_block, int *width, int *height);
int x2_symbols_paint(const char *path, unsigned int base_block, unsigned int buffer_width, unsigned int pixel_format,
                     unsigned int palette_block, unsigned char *rgba, int width, int height,
                     X2SymbolsSource source_pixels, void *source_context);
/* Paints the four symbol glyphs of a font sheet of coverage (one byte a pixel, width x height):
 * cells holds the texel corners of the circle, cross, square and triangle glyphs (x, y pairs) and
 * cell_width and cell_height their size. */
void x2_symbols_paint_font(unsigned char *coverage, int width, int height, const int cells[4][2], int cell_width,
                           int cell_height);

#endif
