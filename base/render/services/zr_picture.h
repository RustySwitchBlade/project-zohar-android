/* The picture's improvements beyond the original (ZrPictureOptions of zr.h): the passes of the
 * ambient occlusion and of the light of the glowing parts, on the render side. Internal to the
 * render services: the frames call them while they execute. */
#ifndef ZOHAR_ZR_PICTURE_H
#define ZOHAR_ZR_PICTURE_H

#include "zohar/zr.h"
#include "zohar/zr_gpu.h"
#include "zohar/zr_scene.h"

#include <cstdint>
#include <string>

/* An image pass that is made ready and drawn later, into whatever target it is given then. */
struct ZrWaitingPass {
    ZrGpuImageProgram *program = nullptr; /* null: none waits */
    ZrGpuTexture *inputs[ZR_GPU_IMAGE_INPUTS] = {};
    float params[ZR_GPU_IMAGE_UNIFORM_BYTES / 4] = {};
};

namespace zr_picture {

/* The height of a standing character in the world's units, the unit of the occlusion's reach. Both
 * games measure their worlds in metres: Episode I gives a character a body radius of 0.35
 * (ACTOR_BODY_RADIUS_DEFAULT of act_1.c) and Episode II fades a character's drop shadow out between
 * 0.13 and 0.18 of height of its lowest joint above the ground (act_3.c), the size of a foot. */
const float kCharacterHeight = 1.7f;

/* What the occlusion of a frame reads: the game target, its depth, the base color output, the
 * frame's main scene view, the target's size and drawing space, the strengths and the reach in the
 * world. */
struct OcclusionInputs {
    ZrGpuTexture *target = nullptr, *depth = nullptr, *base = nullptr;
    ZrViewParams view = {};
    int width = 0, height = 0, space_width = ZR_GAME_WIDTH;
    float strength_map = 0, strength_object = 0, radius = 0;
    bool dither = false;
    int picture_rate = 30;
    /* Not null: the last pass, which darkens the target, is left here for the caller to draw. */
    ZrWaitingPass *later = nullptr;
};

/* What the glow of a frame reads: the game target, the page of the glowing parts, the base color
 * output (null: no light on the surfaces), and the strengths. */
struct GlowInputs {
    ZrGpuTexture *target = nullptr, *page = nullptr, *base = nullptr;
    float light = 0, bloom = 0;
    bool dither = false;
    bool hdr = false;
    /* Normalized window (x0, y0, x1, y1) of the picture that the glow reads and writes: outside it
     * (such as cutscene letterbox bars) the work page is ignored and no bloom or light is added. */
    float rect[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    /* Optional zero-copy target swap for RGBA16F safe-screen glow light compositing. */
    ZrGpuTexture **target_swap = nullptr;
};

/* The copies of zr_fx_add_copies: the page drawn into, the picture copied, and the parameters of
 * the program glow_copies (picture.wgsl): the texture coordinates at the rectangles' edges, the
 * vertex color and the fixed alpha, the count, and each copy's edges in pixels of the target. */
struct CopiesInputs {
    ZrGpuTexture *target = nullptr, *source = nullptr;
    float params[4 * (3 + ZR_FX_COPIES_MAX)] = {};
};

struct State;

State *create();
void destroy(ZrGpuDevice *gpu, State *state);
/* What prepare() precompiles ahead of the first frame, without allocating full-size targets. */
struct WarmOptions {
    int target_format = ZR_GPU_FORMAT_RGBA16F;
    bool occlusion = false;
    bool glow = false;
    int antialiasing = ZR_ANTIALIASING_OFF;
    int tone_mapping = ZR_TONE_MAPPING_CLASSIC;
    bool area = false;
    bool helpers = true; /* copy_format, glow_copies, downsample_rgba8 */
};
/* Precompiles the image/compute programs needed for opt without allocating full-size targets.
 * Calls between(user) after each newly built group when provided, stopping early if it returns
 * false. Returns the number of programs built. */
int prepare(ZrGpuDevice *gpu, State *state, const WarmOptions &opt, bool (*between)(void *user) = nullptr,
            void *user = nullptr);
/* Records the passes of the occlusion into the device's work, outside any pass. False when they
 * could not run (a program the device cannot build, or a view without a depth that is known). */
bool occlusion(ZrGpuDevice *gpu, State *state, const OcclusionInputs &in);
/* Records the passes of the glow: the bloom of the page added to the target, and its light on the
 * surfaces screened over it. False when they could not run. */
bool glow(ZrGpuDevice *gpu, State *state, const GlowInputs &in);
/* Records the pass of the copies: their sum in whole levels added to the target. False when it could
 * not run (the device cannot build the program). */
bool copies(ZrGpuDevice *gpu, State *state, const CopiesInputs &in);
/* Box-downsamples source into target (RGBA8) using a multi-tap bilinear grid over each destination
 * texel's footprint (glow_down in encoded RGB space). False when it could not run. */
bool downsample(ZrGpuDevice *gpu, State *state, ZrGpuTexture *source, ZrGpuTexture *target);
/* What the anti-aliasing at the frame's point reads: the game target (drawn into in place), its
 * depth, the motion output (null: none), the kind and its level (ZR_ANTIALIASING_, zr.h). */
struct AntialiasInputs {
    ZrGpuTexture *target = nullptr, *depth = nullptr, *motion = nullptr;
    int kind = ZR_ANTIALIASING_OFF;
    int level = ZR_ANTIALIASING_4X;
    /* TAA: the frame's main scene view (view_valid false: none, the history then follows the motion
     * output alone), the width of the drawing space, and the number of the frame: a frame that does
     * not follow the last one TAA ran in drops the history. */
    ZrViewParams view = {};
    bool view_valid = false;
    int space_width = ZR_GAME_WIDTH;
    uint64_t frame = 0;
    /* Optional pointer to the caller's target slot: when non-null (and equal to target), SMAA
     * blends directly from target into an internal target-compatible texture and swaps it into
     * *target_swap, avoiding a full-frame copy. */
    ZrGpuTexture **target_swap = nullptr;
    /* Optional dead transient textures of matching size and format (RG8 for edges, RGBA8 for
     * weights) that SMAA may reuse in place of allocating its own full-res scratch targets. */
    ZrGpuTexture *edges_scratch = nullptr;
    ZrGpuTexture *weights_scratch = nullptr;
    bool hdr = false;
};
/* Records the passes of the anti-aliasing of the scene drawn so far (SMAA or TAA) into the target.
 * False when they could not run. */
bool antialias(ZrGpuDevice *gpu, State *state, const AntialiasInputs &in);
/* Frees what the anti-aliasing keeps (its textures and history) once it is off. When keep_copy is
 * true, retains the full-res copy texture so tonemap can continue reusing it without reallocating. */
void release_antialias(ZrGpuDevice *gpu, State *state, bool keep_copy = false);
/* The offset of TAA's scene for a picture, in pixels of the target from -0.5 to 0.5: the points of
 * the Halton sequence of bases 2 and 3, one of positions in turn (2, 4 or 8). */
void taa_jitter(uint64_t picture, int positions, float out[2]);
/* Whether a picture's camera follows on from the one before, for the histories of the occlusion and
 * of TAA: the same camera and count of cuts, a turn of less than 60 degrees and a field of view
 * within a factor of 1.25. */
bool camera_continues(const ZrViewCamera &before, const ZrViewCamera &now);
/* The preset values of the SMAA reference for a quality (1 medium, 2 high, 3 ultra): the
 * threshold, the steps of the search, those of the diagonal search (0: none) and the rounding of the
 * corners in percent (below 0: none). */
void smaa_preset(int quality, float out[4]);

/* The picture of supersampling brought down to width x height by the area filter (area.wgsl): a
 * texture the state keeps, made again at another size, with the passes recorded into the device's
 * work. Null when the device cannot build the program or make the texture. */
ZrGpuTexture *area_resolve(ZrGpuDevice *gpu, State *state, ZrGpuTexture *source, int width, int height);
/* A part of a picture brought down to width x height by the same filter: the rectangle x0, y0, x1, y1
 * of source pixels (fractions allowed, at least one pixel for each of the result's along a side). A
 * texture of its own, kept beside the one of area_resolve. Null as area_resolve. */
ZrGpuTexture *area_reduce(ZrGpuDevice *gpu, State *state, ZrGpuTexture *source, const float rect[4], int width,
                          int height);
/* Frees what the passes keep (their textures and history) once their option is off. */
void release_occlusion(ZrGpuDevice *gpu, State *state);
/* Whether the occlusion is the light one, for the graphics chips of phones: about 360 lines instead of 720, half of its
 * texels searched each picture and the history filling in the rest, all in drawn passes. */
bool occlusion_light();
/* What the occlusion's last run multiplied the picture by, for a later pass of the same frame that
 * takes it into account (the contact shadows and post-occlusion translucent draws): the factor at
 * half size in red, green and blue, the half-size texture whose green holds the distance each
 * texel's factor was taken at, and optionally the depth mapping (k, c) and half-size cell step d as
 * occlusion_apply reads them. False (clearing outputs) when the occlusion keeps none. */
bool occlusion_result(State *state, ZrGpuTexture **factor, ZrGpuTexture **distance, float *k = nullptr,
                      float *c = nullptr, float *d = nullptr);
void release_glow(ZrGpuDevice *gpu, State *state);

/* Tone mapping of the HDR game target into display sRGB [0, 1] or extended sRGB for HDR displays
 * (ZR_TONE_MAPPING_AGX / _ACES). */
struct TonemapInputs {
    ZrGpuTexture *target = nullptr;
    int mode = ZR_TONE_MAPPING_CLASSIC;
    bool dither = false;
    /* When true and hdr_peak_ratio > 1.01, preserves HDR highlight headroom up to hdr_peak_ratio
     * (display max luminance / paper white) and encodes with extended sRGB instead of clamping to [0, 1]. */
    bool hdr_display = false;
    float hdr_peak_ratio = 1.0f;
    /* Optional pointer to the caller's target slot: when non-null (and equal to target), tonemap
     * writes directly into an internal target-compatible texture and swaps it into *target_swap,
     * avoiding a full-frame copy. */
    ZrGpuTexture **target_swap = nullptr;
};
bool tonemap(ZrGpuDevice *gpu, State *state, const TonemapInputs &in);
/* Ensures state's full-res RGBA16F copy texture matches width x height (with STORAGE usage) and
 * returns a pointer to its slot so zr_cinema can write directly into it and swap with the target
 * zero-copy without allocating a second 4K scratch texture. */
ZrGpuTexture **target_swap_scratch(ZrGpuDevice *gpu, State *state, int width, int height);

/* Copies from to to (optionally restricted to rect = {x, y, w, h}): uses zr_gpu_copy /
 * zr_gpu_copy_rect when formats match, and a format-converting image pass otherwise. */
bool copy_format(ZrGpuDevice *gpu, State *state, ZrGpuTexture *from, ZrGpuTexture *to, const int rect[4] = nullptr);

/* Reads RGBA8 pixels from a color texture of any supported format (RGBA8 directly, or RGBA16F via
 * a cached RGBA8 staging texture). */
int read_rgba8(ZrGpuDevice *gpu, State *state, ZrGpuTexture *from, int x, int y, int width, int height,
               void *rgba_out);

/* The source of a program of picture.wgsl by its name: the part every program shares and the
 * program's own section. Empty for a name the file does not have. */
std::string program_source(const char *name);

/* The sizes of the glow's textures for a picture of width x height: the first level of the original
 * glow's pyramid (gifStateDrawBlurFrame of Episode II), whose texel is two of the original's
 * 512 x 448 pixels at any size of the picture, the smaller levels its blurs spread (half of it,
 * and 85 of 256 of it as the original's 85 x 74 of 256 x 224), and the four halvings of the light. */
struct GlowGrid {
    int first[2] = {}, half[2] = {}, sixth[2] = {}, light[4][2] = {};
};
GlowGrid glow_grid(int width, int height);
/* The dead zone of the original glow's 8-bit steps on a color of 0 to 1, as glow_spread and
 * glow_apply take it: nothing under a quarter of a level of 255, smooth up to one and a quarter,
 * three quarters of a level less above it. */
float glow_dead_zone(float c);

} // namespace zr_picture

#endif
