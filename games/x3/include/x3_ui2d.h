/* The 2D drawing of the menus and windows on the render services: the port's form of the original's direct queue.
 *
 * The original's 2D drawers (the font queue primitives, the atlas pictures, the window frames, the skill board) wrote
 * lists of drawing registers into one shared queue: a blend, the tests, a texture place and its palette, the texture
 * clamp and filter, the scissor, the picture drawn into, a colour, and then the vertices of a primitive. What one
 * drawer set stayed for the drawers after it. The functions here keep those values as named fields of one 2D state
 * and draw each primitive at once on the render services with that state (x3_draw.h).
 *
 * Coordinates are those the original wrote: x and y in sixteenths of a pixel with the drawing origin added
 * (X3_DRAW_ORIGIN_X and X3_DRAW_ORIGIN_Y, so 0x7000 is the left edge), texture u and v in sixteenths of a texel, depth
 * with 24 bits. Colours have red in the low byte and alpha on the original's scale. */
#ifndef X3_UI2D_H
#define X3_UI2D_H

#include "x3_draw.h"

#include <stdint.h>

/* The blend: (A - B) * C + D with A, B, D one of 0 source, 1 destination, 2 zero, and C one of 0 source alpha,
 * 1 destination alpha, 2 the fixed value. */
void x3_ui2d_blend(int a, int b, int c, int d, int fix);
/* The tests (x3_draw_test): alpha test on, method, reference, what a failing pixel writes, the destination alpha
 * test on and its mode, the depth test on and its method. */
void x3_ui2d_test(int alpha_on, int alpha_method, int alpha_ref, int alpha_fail, int dest_on, int dest_mode,
                  int depth_on, int depth_method);
/* Whether depth is written. */
void x3_ui2d_depth_write(int on);
/* The scissor in pixels, corners inclusive. */
void x3_ui2d_scissor(int x0, int y0, int x1, int y1);
/* Returns 1 and writes the active half-open scissor [x0, x1) x [y0, y1) in pixels, or 0 when un-scissored. */
int x3_ui2d_get_scissor(int *x0, int *y0, int *x1, int *y1);
/* The texture at a place of texture memory: base and palette in blocks, buffer width in units of 64 texels, pixel
 * format, whether its alpha takes part and the texture function. The picture is looked up when a textured primitive
 * is drawn. */
void x3_ui2d_texture(unsigned int base_block, unsigned int buffer_width, unsigned int pixel_format,
                     unsigned int palette_block, int texture_alpha, int texture_function);
/* Another palette for the same texels (the original's palette register written alone). */
void x3_ui2d_palette(unsigned int palette_block);
/* Linear (1) or nearest (0) sampling. */
void x3_ui2d_filter(int linear);
/* The texture clamp: per axis 0 repeat, 1 clamp, 2 region clamp to min..max, 3 region repeat. The render services
 * clamp to the whole picture, see x3_ui2d.c. */
void x3_ui2d_clamp(int u_mode, int v_mode, int u_min, int u_max, int v_min, int v_max);
/* The picture drawn into, by its page of picture memory as the original named it: the page the frame is drawn into,
 * the work page or the texture page of the render state. Draws into another page are left out (logged once). */
void x3_ui2d_target(unsigned int page);
/* The colour of the primitives that do not give one per vertex. */
void x3_ui2d_color(uint32_t rgba);
uint32_t x3_ui2d_current_color(void);

/* One vertex of the original's register values (x, y with the drawing origin, z, u and v in sixteenths of a texel) in
 * the colour of the state, as a vertex register write took the colour register's value. */
static inline void x3_ui2d_vertex(X3DrawVertex *vertex, uint32_t x, uint32_t y, uint32_t z, int u, int v) {
    vertex->x = (int32_t)(x & 0xFFFF);
    vertex->y = (int32_t)(y & 0xFFFF);
    vertex->z = z;
    vertex->rgba = x3_ui2d_current_color();
    vertex->u = u;
    vertex->v = v;
}

/* Flags of a primitive, as the original's primitive register held them. */
enum {
    X3_UI2D_GOURAUD = 1, /* the colours of the vertices are mixed, else each primitive takes its last vertex's */
    X3_UI2D_TEXTURED = 2,
    X3_UI2D_BLEND = 4,      /* the blend takes part, else the source replaces the picture */
    X3_UI2D_AREA_SCALED = 8 /* full-picture -0.5 px biased coordinates (0x6FF8..0x8FF8) scaled as areas */
};

/* Draws vertices as primitives of a kind of x3_draw.h (X3_DRAW_SPRITES, X3_DRAW_TRIANGLE_STRIP...) with the state.
 * Each vertex carries its colour: a caller that drew with the colour of the state gives x3_ui2d_current_color. */
void x3_ui2d_draw(int kind, int flags, const X3DrawVertex *vertices, int count);

/* The same with a picture of the port as the texture in place of a place of texture memory (the font's glyph sheets):
 * its alpha takes part and it modulates the vertex colour. width and height are its size in texels. */
void x3_ui2d_draw_image(ZrImage *image, int width, int height, int kind, int flags, const X3DrawVertex *vertices,
                        int count);

#endif
