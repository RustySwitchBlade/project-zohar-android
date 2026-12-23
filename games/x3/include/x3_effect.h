/* Effect pictures and the effect program's view on the render services.
 *
 * The effect system of the game (sv_get_image_item.c, sdv.c, sef.c) drew its sprites, polygons,
 * ribbons and particles with a program of its own on the original's second vector unit. That
 * program took the camera's clip matrix and the screen's scale and offset once, then turned the
 * records of the effects into screen primitives and handed them to the graphics chip with the
 * texture, test and blend words the records carried. The game code here does the program's work
 * in C and draws through this module:
 *
 * - The view: the clip matrix of the effect camera and the scale and offset that take a divided
 *   point to the original's drawing coordinates, as the effect code last set them.
 * - The pictures: an effect file's image and palette chunks were sent to the texture area of the
 *   image mapper (type list) the file was registered in, every chunk at the block the list's
 *   running address had reached, and a record named its picture by the two blocks in its
 *   texture word. The converter performs those uploads offline and stores every pair of an image
 *   and a palette that the game draws as one picture of the file's twin, as for Episode I
 *   (x1_effect_image.h): the entry "twin:effect:<16 hexadecimal digits>" of the render pack, named
 *   by FNV-1a of 64 bits over the bytes from the start of the file to the end of the last chunk
 *   header of the chunk walk, holds the content key of a texture set twin whose image records
 *   carry the image block at +32 and the palette block at +44, counted from the start of the
 *   list's area. A file without such a twin draws its textured primitives as nothing.
 * - The draw: a state from the original's register words and primitives in drawing coordinates.
 */
#ifndef X3_EFFECT_H
#define X3_EFFECT_H

#include <stdint.h>

#include "zohar/zr.h"

/* ---- The view of the effect program ---- */

/* The clip matrix (world to clip space, row vectors as the game's matrices) and the screen's
 * scale and offset: a point divided by its w becomes x * scale + offset in the drawing
 * coordinates, z the same in sixteenths of a depth unit (the effect code keeps z of both scaled
 * by 1/16, as the original's program took them). origin is the drawing coordinate of the
 * picture's top left pixel and anchor the anchor of the draws (ZR_ANCHOR_ of zohar/zr.h): the
 * camera's screen spans the picture's own width, the 2D screen of the effects the original's. */
void x3_effect_view_set_clip(const float clip[16]);
void x3_effect_view_set_screen(const float scale[4], const float offset[4], float origin_x, float origin_y,
                               int anchor);
/* The scissor rectangle of the active camera's window (in picture pixels, x, y, width, height) when
 * enabled is non-zero; 0 disables scissoring. */
void x3_effect_view_set_scissor(int enable, int x, int y, int width, int height);
/* Disables effect_cover widening when non-zero, for draws already widened by their projection
 * matrix (such as widescreen camera-locked lineKind == 7 effects) so they are not scaled twice.
 * Reset to 0 by x3_effect_view_set_screen. */
void x3_effect_view_set_cover_bypass(int bypass);
const float *x3_effect_view_clip(void);
const float *x3_effect_view_scale(void);
const float *x3_effect_view_offset(void);

/* The texture clamp of the fixed state the effect program sent before its particles (the view setup
 * of the effects, or the environment of the alters sent after it), as the original's clamp register
 * value (0 repeat, 5 clamped in u and v, 4 u repeated and v clamped). */
void x3_effect_view_set_clamp(unsigned int clamp);
unsigned int x3_effect_view_clamp(void);

/* A point after the divide by w as a vertex of the 2D interface: x and y through the screen's scale
 * and offset in sixteenths of a pixel (truncated toward zero and saturated, as the original
 * converted them), the depth clamped to 24 bits, s and t the texture position (divided by q
 * already) and q. */
void x3_effect_vertex(Zr2dVertex *out, const float point[3], float s, float t, float q, uint32_t rgba);

/* The colour of four integers (red, green, blue, alpha, 0x80 = 1.0) as a vertex colour. */
uint32_t x3_effect_rgba(const int color[4]);

/* ---- Effect pictures ---- */

/* The lookup key of an effect file in memory. */
uint64_t x3_effect_file_key(const void *file);

/* The file an image mapper (type list) holds and the block at which its texture area starts;
 * null clears the mapper. Its pictures are opened on first use and closed when it is cleared. */
void x3_effect_mapper_set(int mapper, const void *file, unsigned int area_block);
/* Like x3_effect_mapper_set for a part (0-based) nested inside container (kind-3 effect
 * packages): its pictures are replaced by <container>#<part> rather than <container>@<offset>. */
void x3_effect_mapper_set_part(int mapper, const void *container, int part, const void *file, unsigned int area_block);
/* The mapper whose images the original sent to the texture area last, next to mapper 0, whose
 * area lies apart. */
void x3_effect_mapper_uploaded(int mapper);

/* The picture an effect texture word names among the pictures in the texture area (mapper 0 and
 * the mapper uploaded last): its base and palette blocks (absolute, as the word has them). Sets
 * the state's texture, its texture function and whether its alpha takes part, and st_scale to
 * the factors that take s and t over the texture's power of two sizes of the word to the
 * picture's own size. Returns 1, or 0 when no picture lies there: the state is then without
 * texture. */
int x3_effect_texture(ZrState *state, uint64_t tex0, float st_scale[2]);

/* ---- The draw ---- */

/* A state from the original's register words: the texture word (0 for none), the test word, the
 * blend word (its four selectors and constant) and the clamp register value. Depth is not
 * written (the effect pass masked depth writes) and the filter is linear. Returns 0 when the
 * word names a texture that no picture stands for. */
int x3_effect_state(ZrState *state, uint64_t tex0, uint64_t test, uint64_t alpha, unsigned int clamp,
                    float st_scale[2]);

enum { X3_EFFECT_STRIP = 0, X3_EFFECT_FAN = 1, X3_EFFECT_LINE_STRIP = 2, X3_EFFECT_TRIANGLES = 3 };
/* Draws primitives into the frame being built, in the effects layer. */
void x3_effect_draw(const ZrState *state, int kind, const Zr2dVertex *vertices, int count);

#endif
