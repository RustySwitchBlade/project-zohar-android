/* World effects: sprites, ribbons and lines that a game places in the world and the render
 * services project onto the picture.
 *
 * The caller hands each effect primitive with its points in the world (or in a placement of its
 * own) and the camera of a scene view (ZrViewParams: the clip matrix, the screen scale and
 * offset, the drawing origin and the camera record). The service computes the screen positions
 * itself, in the order of operations of the original's vector unit: every product rounded on its
 * own and the sums taken left to right, a division by zero giving the largest finite value with
 * the quotient's sign, the conversion to sixteenths of a pixel truncated toward zero and
 * saturated. The calling thread must be in the float mode of zrt_float_mode_enter, as for
 * zr_scene_draw, so that the results are those of the game's own arithmetic bit for bit.
 *
 * Matrices are 4 x 4 for row vectors as in zr_scene.h: a point p becomes p * m, element [row *
 * 4 + column].
 *
 * Two kinds of primitive, with the rules of the original:
 *
 *   Quads (zr_effect_quad): four corners in a space of their own and a placement that takes that
 *   space to the world. The projection is formed first, row i of the placement times the clip
 *   matrix, then each corner goes through it as a point. A corner is outside when x, y or z
 *   exceeds the magnitude of its w, and a quad with a corner outside is dropped whole. Each corner
 *   is divided by its own w and keeps q = 1 / w for its texture, or, with ZR_EFFECT_FACING, every
 *   corner is divided by the first corner's w and q is 1 (a sprite that faces the camera, mapped
 *   on the screen without perspective). The depth is clamped to 0 to 0xFFFFFF.
 *
 *   Strips (zr_effect_strip): points in the world, each through the clip matrix with its own w
 *   (not as a point), then divided by w. A point is outside when x, y or z of the divided point
 *   lies beyond -1 to 1. A triangle of the strip is drawn only when its three points are inside:
 *   a strip with no point outside is drawn as a strip, one with points outside as the triangles
 *   that remain. With ZR_EFFECT_LINES the points are a line strip instead, whose segments are
 *   drawn when both their points are inside. With ZR_EFFECT_DROP_ANY a strip with a point outside
 *   is dropped whole. q is 1, and the depth keeps its low 24 bits.
 *
 * A primitive that draws something sets its state first, as zr_2d_set_state (null keeps the
 * frame's 2D state), and one that draws nothing leaves the frame's state as it was. The draws
 * take the frame's layer, as 2D draws do.
 *
 * Each vertex drawn also gets its position in the frame before (ZrGpuMotion), with the camera of
 * the same id as the frame before had it in a scene view, when the caller did not count a cut in
 * between: the motion of the camera alone. Vertices without such a camera get none. The frame
 * keeps it with the vertex in the motion stream that the scene draws write to the motion output.
 * World effects write no depth, and only draws that write depth write that output, so the value
 * reaches no output today. */
#ifndef ZOHAR_ZR_EFFECTS_H
#define ZOHAR_ZR_EFFECTS_H

#include "zohar/zbase.h"
#include "zohar/zr.h"
#include "zohar/zr_gpu.h"
#include "zohar/zr_scene.h"

ZOHAR_EXTERN_C_BEGIN

/* A point of an effect primitive with its texture position (s and t as the vertex takes them, see
 * Zr2dVertex) and color (red in the low byte). */
typedef struct ZrEffectVertex {
    float position[4];
    float s, t;
    uint32_t rgba;
} ZrEffectVertex;

enum {
    ZR_EFFECT_FACING = 1u << 0,    /* quads: every corner divided by the first corner's w, q 1 */
    ZR_EFFECT_LINES = 1u << 1,     /* strips: a line strip */
    ZR_EFFECT_DROP_ANY = 1u << 2,  /* strips: dropped whole when a point is outside */
    ZR_EFFECT_WIDE_COVER = 1u << 3 /* facing quads: scale 4:3 full-screen overlays to cover a wider picture */
};

/* The vertices of a quad on the screen, in the drawing order of a strip, from its placement and
 * its corners (w unused). Returns 1 when every corner is inside, 0 when one is outside (the
 * vertices are written either way). */
int zr_effect_project_quad(const ZrViewParams *view, const float place[16], const ZrEffectVertex corners[4],
                           uint32_t flags, Zr2dVertex out[4]);
/* The vertices of a strip's points on the screen and, when outside is not null, 1 for each point
 * outside and 0 for the others. Returns the number of points outside. */
int zr_effect_project_strip(const ZrViewParams *view, const ZrEffectVertex *points, int count, Zr2dVertex *out,
                            uint8_t *outside);
/* The positions of the frame before of a quad's corners and of a strip's points through the
 * camera previous: x and y in pixels from the top left of the picture with their fraction, q by
 * the primitive's rule (1 / w per corner, or 1). With previous null, or a point behind that
 * camera, q is 0: no position. */
void zr_effect_previous_quad(const ZrViewParams *previous, const float place[16], const ZrEffectVertex corners[4],
                             uint32_t flags, ZrGpuMotion out[4]);
void zr_effect_previous_strip(const ZrViewParams *previous, const ZrEffectVertex *points, int count, ZrGpuMotion *out);

/* Draws a quad into the frame. Returns 1 when drawn, 0 when dropped. */
int zr_effect_quad(ZrFrame *f, const ZrViewParams *view, const float place[16], const ZrEffectVertex corners[4],
                   uint32_t flags, const ZrState *state);
/* Draws a strip of count points into the frame. Returns the number of points outside. */
int zr_effect_strip(ZrFrame *f, const ZrViewParams *view, const ZrEffectVertex *points, int count, uint32_t flags,
                    const ZrState *state);

/* The camera of the same id as the view's in the frame before, as a scene view of that frame
 * had it: 1 and the view in previous_out, or 0 when that frame had no view of the camera, frames
 * without one came between, or the caller counted a cut since. */
int zr_effect_previous_view(ZrFrame *f, const ZrViewParams *view, ZrViewParams *previous_out);

ZOHAR_EXTERN_C_END

#endif
