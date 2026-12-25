/* Optional cinematic HDR post-processing passes (zr.h): physical HDR depth-of-field bokeh and
 * compact anamorphic lens flare. All passes operate on the RGBA16F game target before tone mapping
 * and before ZR_LAYER_INTERFACE UI/subtitles, and allocate nothing while both options are off.
 * Internal to the render services. */
#ifndef ZOHAR_ZR_CINEMA_H
#define ZOHAR_ZR_CINEMA_H

#include "zohar/zr.h"
#include "zohar/zr_gpu.h"
#include "zohar/zr_scene.h"

#include <cstdint>
#include <string>

namespace zr_cinema {

struct Inputs {
    ZrGpuTexture *target = nullptr; /* RGBA16F game target */
    ZrGpuTexture *depth = nullptr;  /* DEPTH24_STENCIL8 */
    ZrGpuTexture *base = nullptr;   /* ZR_GPU_OUTPUT_BASE_COLOR (RGBA8), optional */
    ZrViewParams view = {};
    bool view_valid = false;
    int width = 0, height = 0, space_width = ZR_GAME_WIDTH;
    int dof = ZR_DOF_OFF;
    bool lens_flare = false;
    bool dither = false;
    bool hdr = false;
    int tone_mapping = ZR_TONE_MAPPING_CLASSIC;
    bool hdr_display = false;
    float hdr_peak_ratio = 1.0f;
    /* Optional zero-copy target swap: when both target_swap (*target_swap == target) and
     * swap_scratch (*swap_scratch is a matching RGBA16F TARGET texture, STORAGE too unless
     * composite_draws) are provided,
     * the fused composite writes directly into *swap_scratch and swaps the two pointers. */
    ZrGpuTexture **target_swap = nullptr;
    ZrGpuTexture **swap_scratch = nullptr;
    int picture_rate = 30;
    uint64_t frame = 0;
};

struct State;

State *create();
void destroy(ZrGpuDevice *gpu, State *state);
/* Frees all allocated textures and resets temporal histories once both options are off. */
void release(ZrGpuDevice *gpu, State *state);
/* Precompiles the compute programs needed for dof and/or lens_flare (and the composite pass when
 * either is enabled) without allocating render targets. Calls between(user) after each newly built
 * group when provided, stopping early if it returns false. Returns the number of programs built. */
int prepare(ZrGpuDevice *gpu, State *state, bool dof, bool lens_flare, bool (*between)(void *user) = nullptr,
            void *user = nullptr);
/* Runs all enabled cinematic effects on in.target (RGBA16F), outside any render pass. */
bool apply(ZrGpuDevice *gpu, State *state, const Inputs &in);
/* True while state holds any allocated GPU textures (for tests verifying clean release). */
bool has_textures(const State *state);
/* Whether the composite is drawn as an image pass instead of written by a compute pass. The game target and the
 * textures it is swapped with are then made without ZR_GPU_USAGE_STORAGE: a phone's card keeps a picture compressed
 * in memory only when no compute pass can write to it, and moving pictures is much of its work. */
bool composite_draws();
/* The source of a program of cinema.wgsl by its name: the shared header and the named section.
 * Empty for a name the file does not have. */
std::string program_source(const char *name);

} // namespace zr_cinema

#endif
