/* What the world effects (zohar/zr_effects.h) and the frame services give each other. Private to
 * base/render/services. */
#ifndef ZOHAR_ZR_EFFECTS_INTERNAL_H
#define ZOHAR_ZR_EFFECTS_INTERNAL_H

#include "zohar/zr.h"
#include "zohar/zr_gpu.h"
#include "zohar/zr_scene.h"

#include <cstddef>

/* The shapes a world effect's 2D draw takes, as zr_2d_triangles, zr_2d_strip and zr_2d_lines. */
enum class ZrEffectShape { Triangles, Strip, Lines };

/* zr_frame.cpp: a world effect's draw, with the frame's 2D state, exactly as the 2D draw of that
 * shape, and each vertex's position in the frame before (count entries, one per vertex given),
 * which the frame keeps with the device vertices made from that vertex in its surface stream. */
void zr_frame_effect_draw(ZrFrame *f, ZrEffectShape shape, const Zr2dVertex *vertices, const ZrGpuMotion *previous,
                          int count);

/* zr_frame.cpp: the frame's surface stream as built so far, one entry per device vertex up to the
 * last scene or world effect vertex. For tests. */
const ZrGpuSurface *zr_frame_surface(ZrFrame *f, size_t *count);

/* zr_frame.cpp: whether the frame has ZR_GPU_OUTPUT_MOTION requested. */
bool zr_frame_wants_motion(const ZrFrame *f);

/* zr_effects.cpp: notes the camera of a scene view begun in the frame, as the camera the next
 * frame's world effects find as the one before (zr_effect_previous_view). */
void zr_effects_note_view(ZrFrame *f, const ZrViewParams *view);

#endif
