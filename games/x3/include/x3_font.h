/* The glyph and mark sheets of the loaded font, for the font module (main/xgl_font.c).
 *
 * The Episode III font keeps its glyphs as plain images: 1024 glyphs of 20 x 24 texels at 8 bits
 * (0x1E0 bytes each, row by row) from the start of the file, and the marks (the narrow font of
 * ASCII, digits and signs) as a 1-bit plane of 512 x 32 pixels (0x800 bytes, the high bit
 * first) at +0x78400. A glyph texel holds four 2-bit levels, one per palette: palette p gives
 * texel t the colour colors[(t >> 2p) & 3]. The marks are drawn in palette 0, a set pixel being
 * level 3 (all levels set). The sheets are built directly from the bytes the game read, again
 * after a new font or new colours, and uploaded under mnu\us\font1.bin (indices 0..3 for the four
 * palette glyph sheets via zr_image_update_twin_padded so replacements and dumps use the unpadded
 * 640 x 768 layout matching the ZFN1 font twin while the GPU atlas keeps a 1-texel clamp border per
 * cell at 704 x 832; index 4 for the 512 x 32 mark sheet via zr_image_update_twin). Colours are
 * words of the original (red in the low byte, alpha on the original scale in the high byte). */
#ifndef X3_FONT_H
#define X3_FONT_H

#include "zohar/zr.h"

/* Size of a glyph image and of its cell in the sheets (a texel of edge copied on each side, so
 * that a draw clamped to the glyph samples the same texels). */
#define X3_FONT_GLYPH_WIDTH 20
#define X3_FONT_GLYPH_HEIGHT 24
#define X3_FONT_GLYPH_COUNT 1024
#define X3_FONT_CELL_WIDTH (X3_FONT_GLYPH_WIDTH + 2)
#define X3_FONT_CELL_HEIGHT (X3_FONT_GLYPH_HEIGHT + 2)
#define X3_FONT_SHEET_COLUMNS 32

/* The font's bytes as read (glyph images from the start, the mark plane at +0x78400). The
 * pointer is kept: call it again when the bytes change (a font was read). */
void x3_font_bytes_set(const unsigned char *font_bytes);
/* The four colours of the levels. */
void x3_font_colors_set(const unsigned int colors[4]);
/* The bytes and the four colours set, and a count that changes when either does: for the pictures made from them
 * elsewhere (the Xbox symbols of x3_symbols.h). */
const unsigned char *x3_font_bytes(void);
const unsigned int *x3_font_colors(void);
unsigned int x3_font_generation(void);
/* The sheet of every glyph in one palette (0 to 3), its size through width and height. Null
 * without font bytes or a session. */
ZrImage *x3_font_glyph_sheet(int palette, int *width, int *height);
/* The top left texel of glyph index's image in the sheets (inside its cell's edge). */
void x3_font_glyph_origin(int index, int *u, int *v);
/* The 512 x 32 sheet of the marks in palette 0. */
ZrImage *x3_font_mark_sheet(int *width, int *height);

#endif
