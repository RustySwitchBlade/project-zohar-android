/* The light that the scenery throws on the surfaces lit by the scene's lights (ZrPictureOptions.bounce of
 * zr.h, video.bounce_light): the passes on the render side. Internal to the render services: the frames
 * call them while they execute, at the point of the occlusion, before it. */
#ifndef ZOHAR_ZR_BOUNCE_H
#define ZOHAR_ZR_BOUNCE_H

#include "zohar/zr.h"
#include "zohar/zr_gpu.h"
#include "zohar/zr_scene.h"

#include <string>

namespace zr_bounce {

/* What the light of a frame reads: the game target, its depth, the base color output (the class of each
 * surface and its colour before light) and the normal output, the frame's main scene view, the target's
 * size and drawing space, the strength, the radius in the world, the dither and the pictures a second. */
struct Inputs {
    ZrGpuTexture *target = nullptr, *depth = nullptr, *base = nullptr, *normal = nullptr;
    ZrViewParams view = {};
    int width = 0, height = 0, space_width = ZR_GAME_WIDTH;
    float strength = 0, radius = 0;
    /* The strength of the light on the painted scenery (0: none, the characters and objects alone). */
    float scenery = 0;
    bool dither = false;
    bool hdr = false;
    int picture_rate = 30;
    /* Optional zero-copy target swap for RGBA16F safe-screen compositing. */
    ZrGpuTexture **target_swap = nullptr;
    ZrGpuTexture **swap_scratch = nullptr;
};

/* The sizes of the levels of the light for a target of width x height: each a texture of two halves
 * side by side, a half of the first level a texel for each 4 x 4 pixels, of the next for 16 x 16, then
 * 64 x 64 and 256 x 256. half[k] is the width of a half of level k and height[k] its height. */
struct Levels {
    int half[4] = {}, height[4] = {};
};
Levels levels(int width, int height);

/* The share of this picture's light in its history at a rate of pictures a second: the history holds
 * about 100 ms, from 2 to 24 pictures. */
float history_share(int picture_rate);

struct State;

State *create();
void destroy(ZrGpuDevice *gpu, State *state);
/* Frees the textures and the history once the option is off. */
void release(ZrGpuDevice *gpu, State *state);
/* Frees those of the light on the scenery alone, once it is off. */
void release_scenery(ZrGpuDevice *gpu, State *state);
/* Precompiles the bounce-light programs for a target of target_format (ZR_GPU_FORMAT_) without
 * allocating render targets. Returns the number of programs built. */
int prepare(ZrGpuDevice *gpu, State *state, int target_format);
/* Records the passes into the device's work, outside any pass. False when they could not run (a program
 * the device cannot build, an output missing, a view without a depth that is known). */
bool run(ZrGpuDevice *gpu, State *state, const Inputs &in);

/* The source of a program of bounce.wgsl by its name, after the part of picture.wgsl that every picture
 * program shares and the part of bounce.wgsl before its first program. Empty for a name the file does
 * not have. */
std::string program_source(const char *name);

} // namespace zr_bounce

#endif
