/* The screen-space reflections of the picture (ZrPictureOptions.reflections of zr.h): the scene as
 * the picture shows it, mirrored on the surfaces that the game draws with a reflection strip, on the
 * render side. Internal to the render services: the frames call it while they execute, at the point
 * of the occlusion (zr_frame.cpp), after the occlusion and before the anti-aliasing. */
#ifndef ZOHAR_ZR_REFLECT_H
#define ZOHAR_ZR_REFLECT_H

#include "zohar/zr.h"
#include "zohar/zr_gpu.h"
#include "zohar/zr_scene.h"
#include "zr_shadow.h"

#include <string>

namespace zr_reflect {

/* What the reflections of a frame read: the game target (drawn into in place), its depth, the reflect
 * and normal outputs, the frame's main scene view, the target's size, base height (without
 * supersampling) and drawing space, the frame's dynamic shadow (or null when off), the strength
 * and whether the dither is on. */
struct Inputs {
    ZrGpuTexture *target = nullptr, *depth = nullptr, *reflect = nullptr, *normal = nullptr;
    ZrViewParams view = {};
    int width = 0, height = 0, space_width = ZR_GAME_WIDTH;
    /* Target height without supersampling (defaults to height when <= 0), used to keep reflection
     * tracing and filtering at half the base resolution under SSAA. */
    int base_height = 0;
    const zr_shadow::Frame *shadow = nullptr;
    /* Optional ambient occlusion factor texture from zr_picture::occlusion_result (null when off):
     * attenuates reflections inside occluded crevices via Lagarde specular occlusion. When
     * occlusion_distance is also provided, samples AO with 2x2 depth-aware bilateral filtering. */
    ZrGpuTexture *occlusion = nullptr;
    ZrGpuTexture *occlusion_distance = nullptr;
    int occlusion_d = 1;
    float strength = 0.3f;
    bool dither = false;
    bool hdr = false;
    /* Optional zero-copy target swap for full-screen RGBA16F compositing. */
    ZrGpuTexture **target_swap = nullptr;
    ZrGpuTexture **swap_scratch = nullptr;
};

/* Dimensions of the dynamic equirectangular ambient fallback probe (cs_reflect_env). */
const int kEnvWidth = 64, kEnvHeight = 32;

/* How far a ray reaches in the world, in units of the games' worlds (metres in both): far enough for
 * the far wall of a great hall; a reflection fades out over the last 40 % of it. The screen bounds a
 * ray long before that in most views. */
const float kReach = 100.0f;
/* The steps of a ray across the screen, and the halvings that find its crossing between two. */
const int kSteps = 48;

struct State;

State *create();
void destroy(ZrGpuDevice *gpu, State *state);
/* Frees what the passes keep (the half-size reflections and the copy of the picture) once the
 * option is off. */
void release(ZrGpuDevice *gpu, State *state);
/* Builds the programs that the passes need on a target of the format (ZR_GPU_FORMAT_), with or
 * without the occlusion's 2x2 bilateral factor (Inputs.occlusion and occlusion_distance both
 * given), and with shadowed also the copy of the last pass that reads the shadow map
 * (Inputs.shadow given), unless they were built or tried before; it writes one line with their
 * number and time when it built any. The passes call it themselves; a caller that knows the
 * reflections are coming calls it ahead, so that the first picture with a reflective surface does
 * not wait while these programs are built. A program the device could not build is not tried
 * again. False when one the passes need cannot be built. Outside any pass. */
bool prepare(ZrGpuDevice *gpu, State *state, int target_format, bool occlusion_bilateral, bool shadowed);
/* Records the passes into the device's work, outside any pass. False when they could not run (a
 * program the device cannot build, or a view without a depth that is known). */
bool reflect(ZrGpuDevice *gpu, State *state, const Inputs &in);

/* The source of a program of reflect.wgsl by its name: the part every program shares and the
 * program's own section. Empty for a name the file does not have. */
std::string program_source(const char *name);

/* The projection of a view in pixels of a target of width x height: its centre, the size of a pixel
 * at distance 1 along each axis and the half sizes of its visible window, from that window in the
 * drawing space. False for a view without one. */
struct Projection {
    float centre[2] = {}, pixel[2] = {}, half[2] = {};
};
bool view_projection(const ZrViewParams &view, int width, int height, int space_width, Projection *out);

/* The mirror of the ray from the camera to a point of the camera's space about a normal there, as
 * reflect_trace computes it: the direction of the reflected ray, of length 1. The normal is turned
 * to face the camera first. */
void mirror_ray(const float point[3], const float normal[3], float out[3]);

} // namespace zr_reflect

#endif
