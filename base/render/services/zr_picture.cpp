/* The picture's improvements beyond the original: the ambient occlusion and the light of the glowing
 * parts with their bloom (zr_picture.h). Each pass is an image pass of the device layer (zr_gpu.h)
 * with its program from picture.wgsl. */
#include "zr_picture.h"

#include "zr_cinema.h"

#include "zohar/zlog.h"
#include "zohar/zr_phone.h"
#include "zohar/zr_views.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

/* The lookup textures of SMAA's reference (areaTexBytes, 160 x 560 of two bytes; searchTexBytes,
 * 64 x 16 of one byte), from its pinned source (licenses/smaa). */
#include "AreaTex.h"
#include "SearchTex.h"

extern const char zr_gpu_shader_picture[];
extern const char zr_gpu_shader_area[];

namespace zr_picture {

namespace {

int log_channel() {
    static int channel = zlog_channel("render.picture");
    return channel;
}

} // namespace

std::string program_source(const char *name) {
    const std::string all = zr_gpu_shader_picture;
    const std::string marker = "// ---- program ";
    const size_t first = all.find(marker);
    const size_t at = all.find(marker + name + "\n");
    if (first == std::string::npos || at == std::string::npos)
        return std::string();
    size_t end = all.find(marker, at + marker.size());
    if (end == std::string::npos)
        end = all.size();
    return zr_gpu_shader_area + all.substr(0, first) + all.substr(at, end - at);
}

namespace {

ZrGpuImageProgram *make_program(ZrGpuDevice *gpu, const char *name, int format, int blend,
                                std::initializer_list<int> inputs, int timed) {
    const std::string source = program_source(name);
    const std::vector<int> kinds(inputs);
    ZrGpuImageProgram *p = source.empty() ? nullptr
                                          : zr_gpu_image_program_create(gpu, source.c_str(), name, format, blend,
                                                                        kinds.data(), static_cast<int>(kinds.size()),
                                                                        timed);
    if (!p)
        zlog_write(log_channel(), ZLOG_WARN, "the pass %s of the picture cannot be made", name);
    return p;
}

ZrGpuImageCompute *make_compute(ZrGpuDevice *gpu, const char *name, std::initializer_list<int> textures, int timed) {
    const std::string source = program_source(name);
    const std::vector<int> kinds(textures);
    return source.empty() ? nullptr
                          : zr_gpu_image_compute_create(gpu, source.c_str(), name, kinds.data(),
                                                        static_cast<int>(kinds.size()), timed);
}

/* A texture of the passes, made again when its size changes. */
ZrGpuTexture *sized(ZrGpuDevice *gpu, ZrGpuTexture *&t, int width, int height, int format,
                    int usage = ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED) {
    width = std::max(width, 1);
    height = std::max(height, 1);
    if (t) {
        int w = 0, h = 0;
        zr_gpu_texture_size(t, &w, &h);
        if (w == width && h == height)
            return t;
        zr_gpu_texture_destroy(gpu, t);
    }
    t = zr_gpu_texture_try_create(gpu, width, height, format, usage);
    return t;
}

/* sized for a texture that copies of a target are also made into (matches format). */
ZrGpuTexture *sized_copy(ZrGpuDevice *gpu, ZrGpuTexture *&t, int width, int height, int format) {
    width = std::max(width, 1);
    height = std::max(height, 1);
    if (t) {
        int w = 0, h = 0;
        zr_gpu_texture_size(t, &w, &h);
        if (w == width && h == height && zr_gpu_texture_format(t) == format)
            return t;
        zr_gpu_texture_destroy(gpu, t);
    }
    const int usage = ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST |
                      ZR_GPU_USAGE_COPY_SOURCE |
                      (format == ZR_GPU_FORMAT_RGBA16F && !zr_cinema::composite_draws() ? ZR_GPU_USAGE_STORAGE : 0);
    t = zr_gpu_texture_try_create(gpu, width, height, format, usage);
    return t;
}

void free_texture(ZrGpuDevice *gpu, ZrGpuTexture *&t) {
    zr_gpu_texture_destroy(gpu, t);
    t = nullptr;
}

/* The glow's textures: the page at the size of the original's first level, two ping-pong slots for
 * its pyramid of blurs (kGlowFirst is reused for the third blur level once kGlowSecond is built),
 * the two smaller levels they spread, and the two wide levels of the light. */
enum { kGlowPage, kGlowFirst, kGlowSecond, kGlowHalf, kGlowSixth, kGlowLightNear, kGlowLightFar, kGlowTextures };

} // namespace

struct State {
    /* The occlusion: its programs (made once, kept while the context lives), the half-size depth
     * and its two smaller levels, the raw occlusion, the history (two, in turn) and the factor. */
    bool occlusion_tried = false;
    bool occ_apply_tried[2] = {};
    ZrGpuImageCompute *cs_occ_depth_pyramid = nullptr, *cs_occ_main = nullptr, *cs_occ_resolve = nullptr,
                      *cs_occ_factor = nullptr;
    ZrGpuImageProgram *occ_depth = nullptr, *occ_reduce = nullptr, *occ_main = nullptr, *occ_resolve = nullptr,
                      *occ_factor = nullptr, *occ_apply[2] = {};
    ZrGpuTexture *levels[3] = {}, *raw = nullptr, *history[2] = {}, *factor = nullptr;
    int history_now = 0;
    bool history_valid = false;
    /* Depth mapping (k, c) and half-size cell step d of the last occlusion run. */
    float occ_k = 0.0f, occ_c = 0.0f, occ_d = 0.0f;
    /* The light occlusion's programs; the textures above serve either (occlusion_light never changes). */
    bool light_tried = false, light_apply_tried[2] = {};
    ZrGpuImageProgram *light_depth = nullptr, *light_reduce = nullptr, *light_main = nullptr, *light_resolve = nullptr,
                      *light_factor = nullptr, *light_apply[2] = {};
    /* The main view of the frame before: its camera, to drop the history at a cut, and its centre
     * and pixel size in the target, to find the history of a point. */
    ZrViewCamera camera_before = {};
    float projection_before[4] = {};
    uint32_t frame = 0;
    /* The glow: its programs and its textures. */
    bool glow_tried = false;
    bool glow_apply_tried[2] = {}, glow_light_tried[2] = {};
    ZrGpuImageCompute *cs_glow_down = nullptr, *cs_glow_down_1t = nullptr, *cs_glow_spread = nullptr,
                      *cs_glow_bloom_upsample = nullptr, *cs_glow_light_combine = nullptr;
    ZrGpuImageProgram *glow_down = nullptr, *glow_spread = nullptr, *glow_apply[2] = {},
                      *glow_bloom_upsample = nullptr, *glow_apply_fast[2] = {}, *glow_light_combine = nullptr,
                      *glow_light[2] = {};
    ZrGpuTexture *glow[kGlowTextures] = {};
    ZrGpuTexture *glow_bloom_up = nullptr;
    ZrGpuTexture *glow_copy = nullptr;
    /* The copies of zr_fx_add_copies: their program. */
    bool copies_tried[2] = {};
    ZrGpuImageProgram *copies[2] = {};
    /* Box-downsample into an RGBA8 target (zr_target_downsample). */
    bool downsample_tried = false;
    ZrGpuImageProgram *downsample_rgba8 = nullptr;
    /* Format-converting copy. */
    bool copy_format_tried[2] = {};
    ZrGpuImageProgram *copy_format_prog[2] = {};
    /* Tone mapping program (AgX / ACES). */
    bool tonemap_tried[2] = {};
    ZrGpuImageProgram *tonemap_prog[2] = {};
    /* The area filter of supersampling's reads: its program and the picture brought down. */
    bool area_tried = false;
    ZrGpuImageProgram *area = nullptr;
    ZrGpuTexture *area_picture = nullptr;
    /* The part of a picture brought down by the same filter (area_reduce). */
    ZrGpuTexture *area_part = nullptr;
    /* The anti-aliasing: SMAA's programs, its lookup textures (made once), the copy of the picture
     * its blend reads, its edges and its weights. */
    bool smaa_tried = false;
    bool smaa_blend_tried[2] = {};
    ZrGpuImageProgram *smaa_edges = nullptr, *smaa_weights = nullptr, *smaa_blend[2] = {};
    ZrGpuTexture *smaa_area = nullptr, *smaa_search = nullptr;
    ZrGpuTexture *aa_copy = nullptr, *aa_edges = nullptr, *aa_weights = nullptr;
    /* TAA: its programs, the history (two, in turn), whether it holds a picture, the frame it was
     * made in, and the main view's camera and projection then. */
    bool taa_tried = false;
    bool taa_apply_tried[2] = {};
    ZrGpuImageProgram *taa_resolve = nullptr, *taa_apply[2] = {};
    ZrGpuTexture *taa_history[2] = {};
    int taa_now = 0;
    bool taa_valid = false;
    uint64_t taa_frame = 0;
    ZrViewCamera taa_camera = {};
    float taa_projection[4] = {};
};

State *create() {
    return new State();
}

void release_occlusion(ZrGpuDevice *gpu, State *s) {
    if (!s)
        return;
    for (ZrGpuTexture *&t : s->levels)
        free_texture(gpu, t);
    free_texture(gpu, s->raw);
    free_texture(gpu, s->history[0]);
    free_texture(gpu, s->history[1]);
    free_texture(gpu, s->factor);
    s->history_valid = false;
    s->occ_k = s->occ_c = s->occ_d = 0.0f;
}

bool occlusion_result(State *s, ZrGpuTexture **factor, ZrGpuTexture **distance, float *k, float *c, float *d) {
    if (!s || !s->history_valid || !s->factor || !s->history[s->history_now]) {
        if (factor)
            *factor = nullptr;
        if (distance)
            *distance = nullptr;
        if (k)
            *k = 0.0f;
        if (c)
            *c = 0.0f;
        if (d)
            *d = 0.0f;
        return false;
    }
    if (factor)
        *factor = s->factor;
    if (distance)
        *distance = s->history[s->history_now];
    if (k)
        *k = s->occ_k;
    if (c)
        *c = s->occ_c;
    if (d)
        *d = s->occ_d;
    return true;
}

void release_glow(ZrGpuDevice *gpu, State *s) {
    if (!s)
        return;
    for (ZrGpuTexture *&t : s->glow)
        free_texture(gpu, t);
    free_texture(gpu, s->glow_bloom_up);
    free_texture(gpu, s->glow_copy);
}

void release_antialias(ZrGpuDevice *gpu, State *s, bool keep_copy) {
    if (!s)
        return;
    if (!keep_copy)
        free_texture(gpu, s->aa_copy);
    free_texture(gpu, s->aa_edges);
    free_texture(gpu, s->aa_weights);
    free_texture(gpu, s->taa_history[0]);
    free_texture(gpu, s->taa_history[1]);
    s->taa_valid = false;
}

void destroy(ZrGpuDevice *gpu, State *s) {
    if (!s)
        return;
    release_occlusion(gpu, s);
    release_glow(gpu, s);
    release_antialias(gpu, s);
    free_texture(gpu, s->area_picture);
    free_texture(gpu, s->area_part);
    free_texture(gpu, s->smaa_area);
    free_texture(gpu, s->smaa_search);
    for (ZrGpuImageCompute *c :
         {s->cs_occ_depth_pyramid, s->cs_occ_main, s->cs_occ_resolve, s->cs_occ_factor, s->cs_glow_down,
          s->cs_glow_down_1t, s->cs_glow_spread, s->cs_glow_bloom_upsample, s->cs_glow_light_combine})
        zr_gpu_image_compute_destroy(gpu, c);
    for (ZrGpuImageProgram *p : {s->occ_depth, s->occ_reduce, s->occ_main, s->occ_resolve, s->occ_factor,
                                 s->light_depth, s->light_reduce, s->light_main, s->light_resolve, s->light_factor,
                                 s->glow_down, s->glow_spread, s->glow_bloom_upsample, s->glow_light_combine,
                                 s->downsample_rgba8, s->area, s->smaa_edges, s->smaa_weights, s->taa_resolve})
        zr_gpu_image_program_destroy(gpu, p);
    for (int f = 0; f < 2; f++) {
        for (ZrGpuImageProgram *p : {s->occ_apply[f], s->light_apply[f], s->glow_apply[f], s->glow_apply_fast[f], s->glow_light[f],
                                     s->copies[f], s->copy_format_prog[f], s->tonemap_prog[f], s->smaa_blend[f],
                                     s->taa_apply[f]})
            zr_gpu_image_program_destroy(gpu, p);
    }
    delete s;
}

bool camera_continues(const ZrViewCamera &before, const ZrViewCamera &now) {
    if (before.id != now.id || before.cut != now.cut || !(before.flags & ZR_VIEW_CAMERA_VALID))
        return false;
    /* The direction the camera looks along: the third row of the view matrix, negated. */
    const float a[3] = {before.view[2], before.view[6], before.view[10]};
    const float b[3] = {now.view[2], now.view[6], now.view[10]};
    const float la = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    const float lb = std::sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
    if (!(la > 0.0f && lb > 0.0f) || (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (la * lb) < 0.5f)
        return false;
    const float ratio = before.tan_half_fov > 0.0f ? now.tan_half_fov / before.tan_half_fov : 0.0f;
    return ratio > 0.8f && ratio < 1.25f;
}

namespace {

/* The projection of a view in pixels of a target of width x height: its centre, the size of a pixel
 * at distance 1 along each axis, and the half sizes of its visible window, from that window in the
 * drawing space. False for a view without one. */
struct ViewProjection {
    float centre[2] = {}, pixel[2] = {}, half[2] = {};
};

bool view_projection(const ZrViewParams &view, int width, int height, int space_width, ViewProjection *out) {
    const ZrViewCamera &camera = view.camera;
    if (!(camera.flags & ZR_VIEW_CAMERA_VALID) || !(camera.guard > 0.0f) || !(camera.tan_half_fov > 0.0f))
        return false;
    const float to_x = static_cast<float>(width) / static_cast<float>(space_width);
    const float to_y = static_cast<float>(height) / static_cast<float>(ZR_GAME_HEIGHT);
    out->half[0] = std::fabs(view.screen_scale[0]) / zr_view_guard(&camera, 0) * to_x;
    out->half[1] = std::fabs(view.screen_scale[1]) / camera.guard * to_y;
    out->centre[0] = (view.screen_offset[0] - view.draw_origin[0]) * to_x;
    out->centre[1] = (view.screen_offset[1] - view.draw_origin[1]) * to_y;
    if (!(out->half[0] > 0.0f && out->half[1] > 0.0f))
        return false;
    out->pixel[0] = camera.tan_half_fov * camera.aspect / out->half[0];
    out->pixel[1] = camera.tan_half_fov / out->half[1];
    return true;
}

/* The rows of the matrix from the camera now to the world (the inverse of its view matrix, whose
 * element of row i and column j is view[4 j + i]), three of four, and those of the view matrix of the
 * camera before. False when the camera now has no inverse (to_world is then left as it was). */
bool camera_rows(const ZrViewCamera &now, const ZrViewCamera &before, float to_world[12], float to_before[12]) {
    bool valid = true;
    const float *v = now.view;
    double a[3][3], inverse[3][3];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            a[i][j] = v[j * 4 + i];
    const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
                       a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                       a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    if (!(std::fabs(det) > 1e-12))
        valid = false;
    else {
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) {
                const int i1 = (j + 1) % 3, i2 = (j + 2) % 3, j1 = (i + 1) % 3, j2 = (i + 2) % 3;
                inverse[i][j] = (a[i1][j1] * a[i2][j2] - a[i1][j2] * a[i2][j1]) / det;
            }
        for (int i = 0; i < 3; i++) {
            double t = 0.0;
            for (int j = 0; j < 3; j++) {
                to_world[i * 4 + j] = static_cast<float>(inverse[i][j]);
                t += inverse[i][j] * v[12 + j];
            }
            to_world[i * 4 + 3] = static_cast<float>(-t);
        }
    }
    const float *b = before.view;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 4; j++)
            to_before[i * 4 + j] = b[j * 4 + i];
    return valid;
}

void ensure_occlusion_programs(ZrGpuDevice *gpu, State *s, int target_fmt) {
    if (!s->occlusion_tried) {
        s->occlusion_tried = true;
        const int T = ZR_GPU_TIMED_OCCLUSION;
        const int U = ZR_GPU_IMAGE_UNFILTERED, F = ZR_GPU_IMAGE_FLOAT, D = ZR_GPU_IMAGE_DEPTH,
                  S16 = ZR_GPU_IMAGE_STORAGE_RGBA16F;
        s->cs_occ_depth_pyramid = make_compute(gpu, "cs_occ_depth_pyramid", {D, U, S16, S16, S16}, T);
        s->cs_occ_main = make_compute(gpu, "cs_occ_main", {U, U, U, S16}, T);
        s->cs_occ_resolve = make_compute(gpu, "cs_occ_resolve", {U, U, U, S16}, T);
        s->cs_occ_factor = make_compute(gpu, "cs_occ_factor", {U, F, S16}, T);
        if (!s->cs_occ_depth_pyramid || !s->cs_occ_main || !s->cs_occ_resolve || !s->cs_occ_factor) {
            s->occ_depth = make_program(gpu, "occlusion_depth", ZR_GPU_FORMAT_RGBA16F, ZR_GPU_IMAGE_REPLACE, {D, U}, T);
            s->occ_reduce =
                make_program(gpu, "occlusion_reduce", ZR_GPU_FORMAT_RGBA16F, ZR_GPU_IMAGE_REPLACE, {U}, T);
            s->occ_main = make_program(gpu, "occlusion_main", ZR_GPU_FORMAT_RG16F, ZR_GPU_IMAGE_REPLACE, {U, U, U}, T);
            s->occ_resolve =
                make_program(gpu, "occlusion_resolve", ZR_GPU_FORMAT_RGBA16F, ZR_GPU_IMAGE_REPLACE, {U, U, U}, T);
            s->occ_factor =
                make_program(gpu, "occlusion_factor", ZR_GPU_FORMAT_RGBA16F, ZR_GPU_IMAGE_REPLACE, {U, F}, T);
        }
    }
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    if (!s->occ_apply_tried[fmt_idx]) {
        s->occ_apply_tried[fmt_idx] = true;
        const int T = ZR_GPU_TIMED_OCCLUSION;
        const int U = ZR_GPU_IMAGE_UNFILTERED, D = ZR_GPU_IMAGE_DEPTH;
        s->occ_apply[fmt_idx] =
            make_program(gpu, "occlusion_apply", target_fmt, ZR_GPU_IMAGE_MULTIPLY, {U, U, D, U}, T);
    }
}

void ensure_light_programs(ZrGpuDevice *gpu, State *s, int target_fmt) {
    const int T = ZR_GPU_TIMED_OCCLUSION, U = ZR_GPU_IMAGE_UNFILTERED, F = ZR_GPU_IMAGE_FLOAT, D = ZR_GPU_IMAGE_DEPTH;
    const int H = ZR_GPU_FORMAT_RGBA16F, R = ZR_GPU_IMAGE_REPLACE;
    if (!s->light_tried) {
        s->light_tried = true;
        s->light_depth = make_program(gpu, "occlusion_depth", H, R, {D, U}, T);
        s->light_reduce = make_program(gpu, "occlusion_reduce", H, R, {U}, T);
        s->light_main = make_program(gpu, "occlusion_light_main", ZR_GPU_FORMAT_RG16F, R, {U, U}, T);
        s->light_resolve = make_program(gpu, "occlusion_light_resolve", H, R, {U, U, U}, T);
        s->light_factor = make_program(gpu, "occlusion_factor", H, R, {U, F}, T);
    }
    const int f = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    if (!s->light_apply_tried[f]) {
        s->light_apply_tried[f] = true;
        s->light_apply[f] = make_program(gpu, "occlusion_light_apply", target_fmt, ZR_GPU_IMAGE_MULTIPLY, {F, F, D, U}, T);
    }
}

void ensure_glow_programs(ZrGpuDevice *gpu, State *s, int target_fmt) {
    if (!s->glow_tried) {
        s->glow_tried = true;
        const int T = ZR_GPU_TIMED_GLOW;
        const int F = ZR_GPU_IMAGE_FLOAT, U = ZR_GPU_IMAGE_UNFILTERED, S = ZR_GPU_IMAGE_STORAGE_RGBA16F;
        s->cs_glow_down = make_compute(gpu, "cs_glow_down", {F, S}, T);
        s->cs_glow_down_1t = make_compute(gpu, "cs_glow_down_1t", {F, S}, T);
        s->cs_glow_spread = make_compute(gpu, "cs_glow_spread", {U, F, S}, T);
        s->cs_glow_bloom_upsample = make_compute(gpu, "cs_glow_bloom_upsample", {F, S}, T);
        s->cs_glow_light_combine = make_compute(gpu, "cs_glow_light_combine", {F, F, S}, T);
        if (!s->cs_glow_down || !s->cs_glow_down_1t || !s->cs_glow_spread || !s->cs_glow_bloom_upsample ||
            !s->cs_glow_light_combine) {
            s->glow_down = make_program(gpu, "glow_down", ZR_GPU_FORMAT_RGBA16F, ZR_GPU_IMAGE_REPLACE, {F}, T);
            s->glow_spread = make_program(gpu, "glow_spread", ZR_GPU_FORMAT_RGBA16F, ZR_GPU_IMAGE_REPLACE, {U, F}, T);
            s->glow_bloom_upsample =
                make_program(gpu, "glow_bloom_upsample", ZR_GPU_FORMAT_RGBA16F, ZR_GPU_IMAGE_REPLACE, {F}, T);
            s->glow_light_combine =
                make_program(gpu, "glow_light_combine", ZR_GPU_FORMAT_RGBA16F, ZR_GPU_IMAGE_REPLACE, {F, F}, T);
        }
    }
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    const bool use_safe_screen = fmt_idx == 1;
    if (!s->glow_apply_tried[fmt_idx]) {
        s->glow_apply_tried[fmt_idx] = true;
        const int T = ZR_GPU_TIMED_GLOW, F = ZR_GPU_IMAGE_FLOAT;
        s->glow_apply[fmt_idx] = make_program(gpu, "glow_apply", target_fmt, ZR_GPU_IMAGE_ADD, {F}, T);
        s->glow_apply_fast[fmt_idx] = make_program(gpu, "glow_apply_fast", target_fmt, ZR_GPU_IMAGE_ADD, {F}, T);
    }
    if (!s->glow_light_tried[fmt_idx]) {
        s->glow_light_tried[fmt_idx] = true;
        const int T = ZR_GPU_TIMED_GLOW, F = ZR_GPU_IMAGE_FLOAT, U = ZR_GPU_IMAGE_UNFILTERED;
        if (use_safe_screen)
            s->glow_light[fmt_idx] =
                make_program(gpu, "glow_light_safe", target_fmt, ZR_GPU_IMAGE_REPLACE, {F, U, U}, T);
        else
            s->glow_light[fmt_idx] = make_program(gpu, "glow_light", target_fmt, ZR_GPU_IMAGE_SCREEN, {F, U}, T);
    }
}

void ensure_smaa_textures(ZrGpuDevice *gpu, State *s) {
    if (s->smaa_area && s->smaa_search)
        return;
    /* The lookup textures as RGBA: the area's two channels in red and green, the search's one
     * in red. */
    std::vector<uint8_t> rgba(static_cast<size_t>(AREATEX_WIDTH) * AREATEX_HEIGHT * 4, 0);
    for (int i = 0; i < AREATEX_WIDTH * AREATEX_HEIGHT; i++) {
        rgba[static_cast<size_t>(i) * 4] = areaTexBytes[i * 2];
        rgba[static_cast<size_t>(i) * 4 + 1] = areaTexBytes[i * 2 + 1];
    }
    if (!s->smaa_area) {
        s->smaa_area = zr_gpu_texture_try_create(gpu, AREATEX_WIDTH, AREATEX_HEIGHT, ZR_GPU_FORMAT_RGBA8,
                                                 ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
        if (s->smaa_area)
            zr_gpu_texture_write(gpu, s->smaa_area, 0, 0, AREATEX_WIDTH, AREATEX_HEIGHT, rgba.data());
    }
    if (!s->smaa_search) {
        rgba.assign(static_cast<size_t>(SEARCHTEX_WIDTH) * SEARCHTEX_HEIGHT * 4, 0);
        for (int i = 0; i < SEARCHTEX_WIDTH * SEARCHTEX_HEIGHT; i++)
            rgba[static_cast<size_t>(i) * 4] = searchTexBytes[i];
        s->smaa_search = zr_gpu_texture_try_create(gpu, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, ZR_GPU_FORMAT_RGBA8,
                                                   ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
        if (s->smaa_search)
            zr_gpu_texture_write(gpu, s->smaa_search, 0, 0, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, rgba.data());
    }
}

void ensure_smaa_programs(ZrGpuDevice *gpu, State *s, int target_fmt) {
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    if (!s->smaa_tried) {
        s->smaa_tried = true;
        const int T = ZR_GPU_TIMED_ANTIALIAS;
        s->smaa_edges =
            make_program(gpu, "smaa_edges", ZR_GPU_FORMAT_RG8, ZR_GPU_IMAGE_REPLACE, {ZR_GPU_IMAGE_UNFILTERED}, T);
        s->smaa_weights = make_program(gpu, "smaa_weights", ZR_GPU_FORMAT_RGBA8, ZR_GPU_IMAGE_REPLACE,
                                       {ZR_GPU_IMAGE_FLOAT, ZR_GPU_IMAGE_FLOAT, ZR_GPU_IMAGE_FLOAT}, T);
    }
    if (!s->smaa_blend_tried[fmt_idx]) {
        s->smaa_blend_tried[fmt_idx] = true;
        s->smaa_blend[fmt_idx] = make_program(gpu, "smaa_blend", target_fmt, ZR_GPU_IMAGE_REPLACE,
                                              {ZR_GPU_IMAGE_FLOAT, ZR_GPU_IMAGE_UNFILTERED}, ZR_GPU_TIMED_ANTIALIAS);
    }
}

void ensure_taa_programs(ZrGpuDevice *gpu, State *s, int target_fmt) {
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    if (!s->taa_tried) {
        s->taa_tried = true;
        const int T = ZR_GPU_TIMED_ANTIALIAS;
        s->taa_resolve =
            make_program(gpu, "taa_resolve", ZR_GPU_FORMAT_RGBA16F, ZR_GPU_IMAGE_REPLACE,
                         {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_FLOAT, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_DEPTH}, T);
    }
    if (!s->taa_apply_tried[fmt_idx]) {
        s->taa_apply_tried[fmt_idx] = true;
        s->taa_apply[fmt_idx] = make_program(gpu, "taa_apply", target_fmt, ZR_GPU_IMAGE_REPLACE,
                                             {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED}, ZR_GPU_TIMED_ANTIALIAS);
    }
}

void ensure_area_program(ZrGpuDevice *gpu, State *s) {
    if (!s->area_tried) {
        s->area_tried = true;
        s->area = make_program(gpu, "area_resolve", ZR_GPU_FORMAT_RGBA8, ZR_GPU_IMAGE_REPLACE, {ZR_GPU_IMAGE_SRGB},
                               ZR_GPU_TIMED_PRESENT);
    }
}

void ensure_copies_program(ZrGpuDevice *gpu, State *s, int target_fmt) {
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    if (!s->copies_tried[fmt_idx]) {
        s->copies_tried[fmt_idx] = true;
        s->copies[fmt_idx] =
            make_program(gpu, "glow_copies", target_fmt, ZR_GPU_IMAGE_ADD, {ZR_GPU_IMAGE_FLOAT}, ZR_GPU_TIMED_FLAT);
    }
}

void ensure_tonemap_program(ZrGpuDevice *gpu, State *s, int target_fmt) {
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    if (!s->tonemap_tried[fmt_idx]) {
        s->tonemap_tried[fmt_idx] = true;
        s->tonemap_prog[fmt_idx] = make_program(gpu, "tonemap", target_fmt, ZR_GPU_IMAGE_REPLACE,
                                                {ZR_GPU_IMAGE_UNFILTERED}, ZR_GPU_TIMED_PRESENT);
    }
}

void ensure_copy_format_program(ZrGpuDevice *gpu, State *s, int to_fmt) {
    const int fmt_idx = to_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    if (!s->copy_format_tried[fmt_idx]) {
        s->copy_format_tried[fmt_idx] = true;
        s->copy_format_prog[fmt_idx] = make_program(gpu, "copy_format", to_fmt, ZR_GPU_IMAGE_REPLACE,
                                                    {ZR_GPU_IMAGE_UNFILTERED}, ZR_GPU_TIMED_FLAT);
    }
}

void ensure_downsample_program(ZrGpuDevice *gpu, State *s) {
    if (!s->downsample_tried) {
        s->downsample_tried = true;
        s->downsample_rgba8 = make_program(gpu, "glow_down", ZR_GPU_FORMAT_RGBA8, ZR_GPU_IMAGE_REPLACE,
                                           {ZR_GPU_IMAGE_FLOAT}, ZR_GPU_TIMED_FLAT);
    }
}

} // namespace

int prepare(ZrGpuDevice *gpu, State *s, const WarmOptions &opt, bool (*between)(void *user), void *user) {
    if (!gpu || !s)
        return 0;
    const int start = zr_gpu_image_program_count(gpu);
    auto step = [&](auto fn) {
        const int before = zr_gpu_image_program_count(gpu);
        fn();
        if (zr_gpu_image_program_count(gpu) != before && between && !between(user))
            return false;
        return true;
    };
    if (opt.occlusion && !step([&] {
            if (occlusion_light())
                ensure_light_programs(gpu, s, opt.target_format);
            else
                ensure_occlusion_programs(gpu, s, opt.target_format);
        }))
        return zr_gpu_image_program_count(gpu) - start;
    if (opt.glow && !step([&] { ensure_glow_programs(gpu, s, opt.target_format); }))
        return zr_gpu_image_program_count(gpu) - start;
    if (opt.antialiasing == ZR_ANTIALIASING_SMAA && !step([&] { ensure_smaa_programs(gpu, s, opt.target_format); }))
        return zr_gpu_image_program_count(gpu) - start;
    if (opt.antialiasing == ZR_ANTIALIASING_TAA && !step([&] { ensure_taa_programs(gpu, s, opt.target_format); }))
        return zr_gpu_image_program_count(gpu) - start;
    if (opt.tone_mapping != ZR_TONE_MAPPING_CLASSIC &&
        !step([&] { ensure_tonemap_program(gpu, s, opt.target_format); }))
        return zr_gpu_image_program_count(gpu) - start;
    if (opt.area && !step([&] { ensure_area_program(gpu, s); }))
        return zr_gpu_image_program_count(gpu) - start;
    if (opt.helpers) {
        if (!step([&] {
                ensure_copy_format_program(gpu, s, ZR_GPU_FORMAT_RGBA8);
                ensure_copy_format_program(gpu, s, ZR_GPU_FORMAT_RGBA16F);
                ensure_copies_program(gpu, s, opt.target_format);
                if (opt.target_format != ZR_GPU_FORMAT_RGBA8)
                    ensure_copies_program(gpu, s, ZR_GPU_FORMAT_RGBA8);
                ensure_downsample_program(gpu, s);
            }))
            return zr_gpu_image_program_count(gpu) - start;
    }
    return zr_gpu_image_program_count(gpu) - start;
}

bool occlusion_light() {
    static const bool light = zr_phone_way("ZOHAR_OCC_LIGHT");
    return light;
}

/* The occlusion for phones: d x d pixels a texel with about 360 lines, the search in half of the texels each picture (a
 * checkerboard that changes sides), the history filling in the rest, all in fragment passes. */
static bool light_occlusion(ZrGpuDevice *gpu, State *s, const OcclusionInputs &in) {
    const ZrViewParams &view = in.view;
    const ZrViewCamera &camera = view.camera;
    ZrViewDepthMapping mapping;
    ViewProjection now_view;
    if (!view_projection(view, in.width, in.height, in.space_width, &now_view) ||
        !zr_views_depth_mapping(view.clip_matrix, view.screen_scale[2], view.screen_offset[2], &mapping) || !mapping.linear)
        return false;
    const int target_fmt = zr_gpu_texture_format(in.target);
    const int fmt = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    ensure_light_programs(gpu, s, target_fmt);
    if (!s->light_depth || !s->light_reduce || !s->light_main || !s->light_resolve || !s->light_factor || !s->light_apply[fmt])
        return false;
    static const int asked_cell = [] {
        const char *env = std::getenv("ZOHAR_OCC_CELL");
        return env ? std::clamp(std::atoi(env), 0, 8) : 0;
    }();
    /* Never fewer pixels a texel at 720 lines than at 900: the steps down are there to save work. */
    const int d = asked_cell >= 2    ? asked_cell
                  : in.height >= 700 ? std::max(3, static_cast<int>(std::lround(in.height / 360.0)))
                                     : 2;
    const float cell = static_cast<float>(d);
    const int hw = (in.width + d - 1) / d, hh = (in.height + d - 1) / d;
    ZrGpuTexture *l0 = sized(gpu, s->levels[0], hw, hh, ZR_GPU_FORMAT_RGBA16F);
    ZrGpuTexture *l1 = sized(gpu, s->levels[1], (hw + 1) / 2, (hh + 1) / 2, ZR_GPU_FORMAT_RGBA16F);
    ZrGpuTexture *raw = sized(gpu, s->raw, (hw + 1) / 2, hh, ZR_GPU_FORMAT_RG16F);
    int old_w = 0, old_h = 0;
    if (s->history[0])
        zr_gpu_texture_size(s->history[0], &old_w, &old_h);
    const bool resized = old_w != hw || old_h != hh;
    ZrGpuTexture *h0 = sized(gpu, s->history[0], hw, hh, ZR_GPU_FORMAT_RGBA16F);
    ZrGpuTexture *h1 = sized(gpu, s->history[1], hw, hh, ZR_GPU_FORMAT_RGBA16F);
    ZrGpuTexture *factor = sized(gpu, s->factor, hw, hh, ZR_GPU_FORMAT_RGBA16F);
    if (!l0 || !l1 || !raw || !h0 || !h1 || !factor)
        return false;
    const bool cut = resized || !s->history_valid || !camera_continues(s->camera_before, camera);
    const ZrViewCamera before_camera = s->camera_before;
    s->camera_before = camera;
    s->frame++;
    const float phase = static_cast<float>(s->frame & 1u);

    float p[32] = {};
    p[0] = mapping.k;
    p[1] = mapping.c;
    p[2] = static_cast<float>(in.width);
    p[3] = static_cast<float>(in.height);
    p[4] = cell;
    ZrGpuTexture *depth_inputs[2] = {in.depth, in.base};
    zr_gpu_image_pass(gpu, s->light_depth, l0, depth_inputs, p, sizeof(p));
    zr_gpu_image_pass(gpu, s->light_reduce, l1, &l0, p, sizeof(p));

    const float to_x = static_cast<float>(in.width) / static_cast<float>(in.space_width);
    const float to_y = static_cast<float>(in.height) / static_cast<float>(ZR_GAME_HEIGHT);
    const float *centre = now_view.centre, *half = now_view.half;
    float region[4] = {(centre[0] - half[0]) / cell, (centre[1] - half[1]) / cell, (centre[0] + half[0]) / cell,
                       (centre[1] + half[1]) / cell};
    if (view.scissor[2] > 0 && view.scissor[3] > 0) {
        region[0] = std::max(region[0], view.scissor[0] * to_x / cell);
        region[1] = std::max(region[1], view.scissor[1] * to_y / cell);
        region[2] = std::min(region[2], (view.scissor[0] + view.scissor[2]) * to_x / cell);
        region[3] = std::min(region[3], (view.scissor[1] + view.scissor[3]) * to_y / cell);
    }
    float m[32] = {};
    m[0] = centre[0];
    m[1] = centre[1];
    m[2] = now_view.pixel[0];
    m[3] = now_view.pixel[1];
    m[4] = in.radius;
    m[5] = 0.35f;
    m[6] = 0.06f * static_cast<float>(in.height) / cell;
    /* A texel is searched at every second picture: the noise moves on once for both halves. */
    m[7] = static_cast<float>((s->frame >> 1) % 1024u);
    for (int k = 0; k < 4; k++)
        m[8 + k] = region[k];
    m[16] = 6.0f * in.radius;
    m[17] = 0.25f;
    m[18] = 0.3f * static_cast<float>(in.height) / cell;
    m[20] = std::fabs(mapping.k);
    m[21] = cell;
    m[22] = phase;
    ZrGpuTexture *main_inputs[2] = {l0, l1};
    zr_gpu_image_pass(gpu, s->light_main, raw, main_inputs, m, sizeof(m));

    float r[64] = {};
    r[0] = static_cast<float>(std::clamp(static_cast<int>(std::lround(in.picture_rate * 0.13)), 6, 16)); /* 8 at 60 */
    r[1] = cut ? 1.0f : 0.0f;
    r[2] = cell;
    r[3] = phase;
    const float projection[4] = {centre[0], centre[1], now_view.pixel[0], now_view.pixel[1]};
    for (int k = 0; k < 4; k++) {
        r[4 + k] = projection[k];
        r[8 + k] = s->projection_before[k];
        s->projection_before[k] = projection[k];
    }
    if (!camera_rows(camera, before_camera, &r[12], &r[24]))
        r[1] = 1.0f;
    ZrGpuTexture *before = s->history[s->history_now], *now = s->history[s->history_now ^ 1];
    ZrGpuTexture *resolve_inputs[3] = {raw, l0, before};
    zr_gpu_image_pass(gpu, s->light_resolve, now, resolve_inputs, r, sizeof(r));

    static const char *view_env = std::getenv("ZOHAR_PICTURE_VIEW");
    float f[32] = {};
    f[0] = std::clamp(in.strength_map, 0.0f, 1.0f);
    f[1] = std::clamp(in.strength_object, 0.0f, 1.0f);
    f[2] = f[3] = 2.0f;
    f[4] = view_env ? static_cast<float>(std::atoi(view_env)) : 0.0f;
    ZrGpuTexture *factor_inputs[2] = {now, in.target};
    zr_gpu_image_pass(gpu, s->light_factor, factor, factor_inputs, f, sizeof(f));
    s->history_now ^= 1;
    s->history_valid = true;
    s->occ_k = mapping.k;
    s->occ_c = mapping.c;
    s->occ_d = cell;
    float a[32] = {};
    a[0] = mapping.k;
    a[1] = mapping.c;
    a[2] = in.dither && fmt == 0 ? 1.0f : 0.0f; /* a target of half floats is dithered by the tone mapping */
    a[3] = cell;
    ZrGpuTexture *apply_inputs[4] = {factor, now, in.depth, in.base};
    if (in.later) {
        in.later->program = s->light_apply[fmt];
        std::copy(apply_inputs, apply_inputs + 4, in.later->inputs);
        std::memcpy(in.later->params, a, sizeof(a));
        return true;
    }
    zr_gpu_image_pass(gpu, s->light_apply[fmt], in.target, apply_inputs, a, sizeof(a));
    return true;
}

bool occlusion(ZrGpuDevice *gpu, State *s, const OcclusionInputs &in) {
    if (!gpu || !s || !in.target || !in.depth || !in.base || in.width <= 0 || in.height <= 0)
        return false;
    if (occlusion_light())
        return light_occlusion(gpu, s, in);
    const ZrViewParams &view = in.view;
    const ZrViewCamera &camera = view.camera;
    ZrViewDepthMapping mapping;
    if (!(camera.flags & ZR_VIEW_CAMERA_VALID) || !(camera.guard > 0.0f) || !(camera.tan_half_fov > 0.0f) ||
        !zr_views_depth_mapping(view.clip_matrix, view.screen_scale[2], view.screen_offset[2], &mapping) ||
        !mapping.linear)
        return false;
    const int target_fmt = zr_gpu_texture_format(in.target);
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    ensure_occlusion_programs(gpu, s, target_fmt);
    const bool use_compute = s->cs_occ_depth_pyramid && s->cs_occ_main && s->cs_occ_resolve && s->cs_occ_factor;
    if ((!use_compute && (!s->occ_depth || !s->occ_reduce || !s->occ_main || !s->occ_resolve || !s->occ_factor)) ||
        !s->occ_apply[fmt_idx])
        return false;
    /* A texel for each d x d pixels: about 720 lines whatever the picture's size, and never more than
     * half of it. The occlusion has nothing finer to show, its cost would grow with the pixels, and a
     * supersampled picture would pay for samples that its own reduction averages away. */
    const int d = std::max(2, static_cast<int>(std::lround(in.height / 720.0)));
    const float cell = static_cast<float>(d);
    const int hw = (in.width + d - 1) / d, hh = (in.height + d - 1) / d;
    const int occ_usage = use_compute ? (ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_STORAGE)
                                      : (ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED);
    ZrGpuTexture *l0 = sized(gpu, s->levels[0], hw, hh, ZR_GPU_FORMAT_RGBA16F, occ_usage);
    ZrGpuTexture *l1 = sized(gpu, s->levels[1], (hw + 1) / 2, (hh + 1) / 2, ZR_GPU_FORMAT_RGBA16F, occ_usage);
    ZrGpuTexture *l2 = sized(gpu, s->levels[2], (hw + 3) / 4, (hh + 3) / 4, ZR_GPU_FORMAT_RGBA16F, occ_usage);
    ZrGpuTexture *raw = use_compute
                            ? sized(gpu, s->raw, hw, hh, ZR_GPU_FORMAT_RGBA16F, occ_usage)
                            : sized(gpu, s->raw, hw, hh, ZR_GPU_FORMAT_RG16F);
    int hist_w = 0, hist_h = 0;
    if (s->history[0])
        zr_gpu_texture_size(s->history[0], &hist_w, &hist_h);
    const bool resized = hist_w != hw || hist_h != hh;
    ZrGpuTexture *h0 = sized(gpu, s->history[0], hw, hh, ZR_GPU_FORMAT_RGBA16F, occ_usage);
    ZrGpuTexture *h1 = sized(gpu, s->history[1], hw, hh, ZR_GPU_FORMAT_RGBA16F, occ_usage);
    ZrGpuTexture *factor = sized(gpu, s->factor, hw, hh, ZR_GPU_FORMAT_RGBA16F, occ_usage);
    if (!l0 || !l1 || !l2 || !raw || !h0 || !h1 || !factor)
        return false;
    const bool cut = resized || !s->history_valid || !camera_continues(s->camera_before, camera);
    const ZrViewCamera before_camera = s->camera_before;
    s->camera_before = camera;
    s->frame++;

    /* The view's projection in pixels of the target: its centre and the size of a pixel at distance 1
     * along each axis, from the visible window in the drawing space. */
    const float to_x = static_cast<float>(in.width) / static_cast<float>(in.space_width);
    const float to_y = static_cast<float>(in.height) / static_cast<float>(ZR_GAME_HEIGHT);
    ViewProjection projection_now;
    if (!view_projection(view, in.width, in.height, in.space_width, &projection_now))
        return false;
    const float half_x = projection_now.half[0], half_y = projection_now.half[1];
    const float centre_x = projection_now.centre[0], centre_y = projection_now.centre[1];
    const float pixel_x = projection_now.pixel[0], pixel_y = projection_now.pixel[1];
    /* The region of the view in half-size pixels: its visible window within the target and its
     * scissor. */
    float region[4] = {(centre_x - half_x) / cell, (centre_y - half_y) / cell, (centre_x + half_x) / cell,
                       (centre_y + half_y) / cell};
    if (view.scissor[2] > 0 && view.scissor[3] > 0) {
        region[0] = std::max(region[0], view.scissor[0] * to_x / cell);
        region[1] = std::max(region[1], view.scissor[1] * to_y / cell);
        region[2] = std::min(region[2], (view.scissor[0] + view.scissor[2]) * to_x / cell);
        region[3] = std::min(region[3], (view.scissor[1] + view.scissor[3]) * to_y / cell);
    }
    float p[32] = {};
    /* The half-size depth and its levels. */
    p[0] = mapping.k;
    p[1] = mapping.c;
    p[2] = static_cast<float>(in.width);
    p[3] = static_cast<float>(in.height);
    p[4] = cell;
    const uint32_t occ_gx = static_cast<uint32_t>((hw + 15) / 16);
    const uint32_t occ_gy = static_cast<uint32_t>((hh + 15) / 16);
    if (use_compute) {
        ZrGpuTexture *pyr_tex[5] = {in.depth, in.base, l0, l1, l2};
        zr_gpu_image_compute_dispatch(gpu, s->cs_occ_depth_pyramid, pyr_tex, p, sizeof(p), occ_gx, occ_gy, 1);
    } else {
        ZrGpuTexture *depth_inputs[2] = {in.depth, in.base};
        zr_gpu_image_pass(gpu, s->occ_depth, l0, depth_inputs, p, sizeof(p));
        zr_gpu_image_pass(gpu, s->occ_reduce, l1, &l0, p, sizeof(p));
        zr_gpu_image_pass(gpu, s->occ_reduce, l2, &l1, p, sizeof(p));
    }
    /* The occlusion at two scales: the small radius, whose reach on the screen is held to 6 % of the
     * picture's height, and the large one, six times it, held to 30 %. */
    float m[32] = {};
    m[0] = centre_x;
    m[1] = centre_y;
    m[2] = pixel_x;
    m[3] = pixel_y;
    m[4] = in.radius;
    m[5] = 0.35f;
    m[6] = 0.06f * static_cast<float>(in.height) / cell;
    m[7] = static_cast<float>(s->frame % 1024u);
    for (int k = 0; k < 4; k++)
        m[8 + k] = region[k];
    /* Always use two orthogonal slices so high frame rates do not flip direction frame to frame. */
    m[12] = 2.0f;
    m[13] = 3.0f; /* steps on each side */
    m[14] = 1.0f; /* the share of the small radius within which a character darkens the place under it */
    m[15] = 1.0f; /* the weight of the large scale */
    m[16] = 6.0f * in.radius;
    m[17] = 0.25f;
    m[18] = 0.3f * static_cast<float>(in.height) / cell;
    m[19] = 3.0f; /* large steps on each side */
    m[20] = std::fabs(mapping.k);
    m[21] = cell;
    if (use_compute) {
        ZrGpuTexture *main_tex[4] = {l0, l1, l2, raw};
        zr_gpu_image_compute_dispatch(gpu, s->cs_occ_main, main_tex, m, sizeof(m), occ_gx, occ_gy, 1);
    } else {
        ZrGpuTexture *main_inputs[3] = {l0, l1, l2};
        zr_gpu_image_pass(gpu, s->occ_main, raw, main_inputs, m, sizeof(m));
    }
    /* The history: as many pictures as 80 ms hold, from 6 to 16, found through the cameras: the
     * matrix from the camera now to the world (the inverse of its view matrix, whose element of row i
     * and column j is view[4 j + i]) and the view matrix of the camera before. */
    float r[64] = {};
    r[0] = static_cast<float>(std::clamp(static_cast<int>(std::lround(in.picture_rate * 0.08)), 6, 16));
    r[1] = cut ? 1.0f : 0.0f;
    r[2] = cell;
    const float projection[4] = {centre_x, centre_y, pixel_x, pixel_y};
    for (int k = 0; k < 4; k++) {
        r[4 + k] = projection[k];
        r[8 + k] = s->projection_before[k];
        s->projection_before[k] = projection[k];
    }
    if (!camera_rows(camera, before_camera, &r[12], &r[24]))
        r[1] = 1.0f;
    ZrGpuTexture *before = s->history[s->history_now];
    ZrGpuTexture *now = s->history[s->history_now ^ 1];
    static const char *view_env = std::getenv("ZOHAR_PICTURE_VIEW");
    const float debug_view = view_env ? static_cast<float>(std::atoi(view_env)) : 0.0f;
    float f[32] = {};
    f[0] = std::clamp(in.strength_map, 0.0f, 1.0f);
    f[1] = std::clamp(in.strength_object, 0.0f, 1.0f);
    f[2] = 2.0f;
    f[3] = 2.0f;
    f[4] = debug_view;
    if (use_compute) {
        ZrGpuTexture *res_tex[4] = {raw, l0, before, now};
        zr_gpu_image_compute_dispatch(gpu, s->cs_occ_resolve, res_tex, r, sizeof(r), occ_gx, occ_gy, 1);
        ZrGpuTexture *fac_tex[3] = {now, in.target, factor};
        zr_gpu_image_compute_dispatch(gpu, s->cs_occ_factor, fac_tex, f, sizeof(f), occ_gx, occ_gy, 1);
    } else {
        ZrGpuTexture *resolve_inputs[3] = {raw, l0, before};
        zr_gpu_image_pass(gpu, s->occ_resolve, now, resolve_inputs, r, sizeof(r));
        ZrGpuTexture *factor_inputs[2] = {now, in.target};
        zr_gpu_image_pass(gpu, s->occ_factor, factor, factor_inputs, f, sizeof(f));
    }
    s->history_now ^= 1;
    s->history_valid = true;
    s->occ_k = mapping.k;
    s->occ_c = mapping.c;
    s->occ_d = cell;
    float a[32] = {};
    a[0] = mapping.k;
    a[1] = mapping.c;
    a[2] = in.dither ? 1.0f : 0.0f;
    a[3] = cell;
    ZrGpuTexture *apply_inputs[4] = {factor, now, in.depth, in.base};
    if (in.later) {
        in.later->program = s->occ_apply[fmt_idx];
        std::copy(apply_inputs, apply_inputs + 4, in.later->inputs);
        std::memcpy(in.later->params, a, sizeof(a));
        return true;
    }
    zr_gpu_image_pass(gpu, s->occ_apply[fmt_idx], in.target, apply_inputs, a, sizeof(a));
    return true;
}

GlowGrid glow_grid(int width, int height) {
    GlowGrid g;
    const double scale = static_cast<double>(std::max(height, 1)) / static_cast<double>(ZR_GAME_HEIGHT);
    g.first[0] = std::max(1, static_cast<int>(std::ceil(width / (2.0 * scale) - 1e-6)));
    g.first[1] = std::max(1, static_cast<int>(std::ceil(height / (2.0 * scale) - 1e-6)));
    g.half[0] = (g.first[0] + 1) / 2;
    g.half[1] = (g.first[1] + 1) / 2;
    /* The original shrank its 256 x 224 level to 85 x 74. */
    g.sixth[0] = std::max(1, static_cast<int>(std::ceil(g.first[0] * 85.0 / 256.0 - 1e-6)));
    g.sixth[1] = std::max(1, static_cast<int>(std::ceil(g.first[1] * 74.0 / 224.0 - 1e-6)));
    int w = g.first[0], h = g.first[1];
    for (int k = 0; k < 4; k++) {
        w = (w + 1) / 2;
        h = (h + 1) / 2;
        g.light[k][0] = w;
        g.light[k][1] = h;
    }
    return g;
}

float glow_dead_zone(float c) {
    const float y = c * 255.0f;
    if (y < 0.25f)
        return 0.0f;
    if (y < 1.25f)
        return (y - 0.25f) * (y - 0.25f) * 0.5f / 255.0f;
    return (y - 0.75f) / 255.0f;
}

bool glow(ZrGpuDevice *gpu, State *s, const GlowInputs &in) {
    if (!gpu || !s || !in.target || !in.page)
        return false;
    const int target_fmt = zr_gpu_texture_format(in.target);
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    const bool use_safe_screen = fmt_idx == 1;
    ensure_glow_programs(gpu, s, target_fmt);
    const bool use_compute = s->cs_glow_down && s->cs_glow_down_1t && s->cs_glow_spread && s->cs_glow_bloom_upsample &&
                             s->cs_glow_light_combine;
    if ((!use_compute && (!s->glow_down || !s->glow_spread || !s->glow_light_combine)) || !s->glow_apply[fmt_idx] ||
        !s->glow_light[fmt_idx])
        return false;
    int width = 0, height = 0;
    zr_gpu_texture_size(in.target, &width, &height);
    const GlowGrid grid = glow_grid(width, height);
    const int sizes[kGlowTextures][2] = {
        {grid.first[0], grid.first[1]},       {grid.first[0], grid.first[1]},       {grid.first[0], grid.first[1]},
        {grid.half[0], grid.half[1]},         {grid.sixth[0], grid.sixth[1]},
        {grid.light[2][0], grid.light[2][1]}, {grid.light[3][0], grid.light[3][1]}};
    const int glow_usage = use_compute ? (ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_STORAGE)
                                       : (ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_STORAGE);
    for (int k = 0; k < kGlowTextures; k++) {
        if (!sized(gpu, s->glow[k], sizes[k][0], sizes[k][1], ZR_GPU_FORMAT_RGBA16F, glow_usage))
            return false;
    }
    ZrGpuTexture **t = s->glow;
    /* gifStateDrawBlurFrame of Episode II, at the same share of the picture at every size: its
     * levels are a fixed number of the original's 512 x 448 pixels a texel, two for the first.
     * Every copy of the original took the texel at 127 of 128 (the color of its sprites) and its
     * fixed alpha of 128; the divisor of 3 makes the alphas 13, 19 and 26. */
    const float texel = 127.0f / 128.0f;
    const float full_rect[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    float p[32] = {};
    auto down = [&](ZrGpuTexture *from, ZrGpuTexture *to, float factor, const float rect[4]) {
        int sw = 0, sh = 0, dw = 0, dh = 0;
        zr_gpu_texture_size(from, &sw, &sh);
        zr_gpu_texture_size(to, &dw, &dh);
        std::memset(p, 0, sizeof(p));
        p[0] = static_cast<float>(sw);
        p[1] = static_cast<float>(sh);
        p[2] = static_cast<float>(dw);
        p[3] = static_cast<float>(dh);
        p[4] = factor;
        p[8] = rect[0];
        p[9] = rect[1];
        p[10] = rect[2];
        p[11] = rect[3];
        if (use_compute) {
            const int tx = std::max(1, static_cast<int>(std::ceil(static_cast<double>(sw) / (2.0 * dw))));
            const int ty = std::max(1, static_cast<int>(std::ceil(static_cast<double>(sh) / (2.0 * dh))));
            ZrGpuTexture *tex[2] = {from, to};
            if (tx * ty <= 36) {
                zr_gpu_image_compute_dispatch(gpu, s->cs_glow_down_1t, tex, p, sizeof(p),
                                              static_cast<uint32_t>((dw + 7) / 8), static_cast<uint32_t>((dh + 7) / 8),
                                              1);
            } else {
                zr_gpu_image_compute_dispatch(gpu, s->cs_glow_down, tex, p, sizeof(p), static_cast<uint32_t>(dw),
                                              static_cast<uint32_t>(dh), 1);
            }
            return;
        }
        if (to == t[kGlowPage] && s->cs_glow_down && (sw > dw * 4 || sh > dh * 4)) {
            ZrGpuTexture *tex[2] = {from, to};
            zr_gpu_image_compute_dispatch(gpu, s->cs_glow_down, tex, p, sizeof(p), static_cast<uint32_t>(dw),
                                          static_cast<uint32_t>(dh), 1);
            return;
        }
        zr_gpu_image_pass(gpu, s->glow_down, to, &from, p, sizeof(p));
    };
    auto spread = [&](ZrGpuTexture *before, ZrGpuTexture *copies, ZrGpuTexture *to, int alpha, float offset,
                      int count) {
        int cw = 0, ch = 0;
        zr_gpu_texture_size(copies, &cw, &ch);
        std::memset(p, 0, sizeof(p));
        p[0] = before ? 1.0f : 0.0f;
        p[1] = texel * static_cast<float>(alpha) / 128.0f;
        p[2] = offset;
        p[3] = static_cast<float>(count);
        p[4] = static_cast<float>(cw) / static_cast<float>(grid.first[0]);
        p[5] = static_cast<float>(ch) / static_cast<float>(grid.first[1]);
        if (use_compute) {
            ZrGpuTexture *tex[3] = {before ? before : copies, copies, to};
            zr_gpu_image_compute_dispatch(gpu, s->cs_glow_spread, tex, p, sizeof(p),
                                          static_cast<uint32_t>((grid.first[0] + 7) / 8),
                                          static_cast<uint32_t>((grid.first[1] + 7) / 8), 1);
            return;
        }
        ZrGpuTexture *inputs[2] = {before ? before : copies, copies};
        zr_gpu_image_pass(gpu, s->glow_spread, to, inputs, p, sizeof(p));
    };
    /* Build all pyramid, bloom-upsample and light-combine levels consecutively so that under compute
     * all ten small dispatches share one compute pass before the full-resolution apply passes. */
    /* The page halved, and added back 8 times one texel around its place. */
    down(in.page, t[kGlowPage], texel, in.rect);
    spread(nullptr, t[kGlowPage], t[kGlowFirst], 13, 1.0f, 8);
    /* Halved again, and added 8 times two texels of the first level around. */
    down(t[kGlowFirst], t[kGlowHalf], texel, full_rect);
    spread(t[kGlowFirst], t[kGlowHalf], t[kGlowSecond], 19, 2.0f, 8);
    /* Shrunk to 85 of 256, and added 4 times on the diagonals two texels away; kGlowFirst is dead
     * after kGlowSecond is built and is reused as the third level output. */
    down(t[kGlowSecond], t[kGlowSixth], texel, full_rect);
    spread(t[kGlowSecond], t[kGlowSixth], t[kGlowFirst], 26, 2.0f, 4);
    const float bloom = std::clamp(in.bloom, 0.0f, 2.0f);
    const float light = std::clamp(in.light, 0.0f, 2.0f);
    bool ok = true;
    ZrGpuTexture *bloom_up = nullptr;
    if (bloom > 0.0f) {
        const int up_w = grid.first[0] * 2, up_h = grid.first[1] * 2;
        if (width > up_w && (use_compute || s->glow_bloom_upsample) && s->glow_apply_fast[fmt_idx])
            bloom_up = sized(gpu, s->glow_bloom_up, up_w, up_h, ZR_GPU_FORMAT_RGBA16F, glow_usage);
        if (bloom_up) {
            std::memset(p, 0, sizeof(p));
            p[0] = static_cast<float>(up_w);
            p[1] = static_cast<float>(up_h);
            if (use_compute) {
                ZrGpuTexture *tex[2] = {t[kGlowFirst], bloom_up};
                ok = zr_gpu_image_compute_dispatch(gpu, s->cs_glow_bloom_upsample, tex, p, sizeof(p),
                                                   static_cast<uint32_t>((up_w + 7) / 8),
                                                   static_cast<uint32_t>((up_h + 7) / 8), 1) &&
                     ok;
            } else {
                ok = zr_gpu_image_pass(gpu, s->glow_bloom_upsample, bloom_up, &t[kGlowFirst], p, sizeof(p)) && ok;
            }
        }
    }
    if (light > 0.0f && in.base) {
        /* The light: the page's mean at 16 and 32 of the original's pixels, pre-combined into the
         * now-idle half-resolution slot so glow_light needs only a single bilinear sample. */
        down(t[kGlowPage], t[kGlowLightNear], 1.0f, full_rect);
        down(t[kGlowLightNear], t[kGlowLightFar], 1.0f, full_rect);
        std::memset(p, 0, sizeof(p));
        p[0] = static_cast<float>(grid.half[0]);
        p[1] = static_cast<float>(grid.half[1]);
        if (use_compute) {
            ZrGpuTexture *tex[3] = {t[kGlowLightNear], t[kGlowLightFar], t[kGlowHalf]};
            ok = zr_gpu_image_compute_dispatch(gpu, s->cs_glow_light_combine, tex, p, sizeof(p),
                                               static_cast<uint32_t>((grid.half[0] + 7) / 8),
                                               static_cast<uint32_t>((grid.half[1] + 7) / 8), 1) &&
                 ok;
        } else {
            ZrGpuTexture *combine_inputs[2] = {t[kGlowLightNear], t[kGlowLightFar]};
            ok = zr_gpu_image_pass(gpu, s->glow_light_combine, t[kGlowHalf], combine_inputs, p, sizeof(p)) && ok;
        }
    }
    /* The pyramid added to the picture. */
    if (bloom > 0.0f) {
        std::memset(p, 0, sizeof(p));
        p[0] = bloom;
        p[1] = in.dither ? 1.0f : 0.0f;
        p[4] = static_cast<float>(width);
        p[5] = static_cast<float>(height);
        p[8] = in.rect[0];
        p[9] = in.rect[1];
        p[10] = in.rect[2];
        p[11] = in.rect[3];
        if (bloom_up)
            ok = zr_gpu_image_pass(gpu, s->glow_apply_fast[fmt_idx], in.target, &bloom_up, p, sizeof(p)) && ok;
        else
            ok = zr_gpu_image_pass(gpu, s->glow_apply[fmt_idx], in.target, &t[kGlowFirst], p, sizeof(p)) && ok;
    }
    /* The light cast on the surfaces. */
    if (light > 0.0f && in.base) {
        std::memset(p, 0, sizeof(p));
        p[0] = light;
        p[1] = in.dither ? 1.0f : 0.0f;
        p[4] = static_cast<float>(width);
        p[5] = static_cast<float>(height);
        p[8] = in.rect[0];
        p[9] = in.rect[1];
        p[10] = in.rect[2];
        p[11] = in.rect[3];
        if (use_safe_screen) {
            if (in.target_swap && *in.target_swap == in.target) {
                free_texture(gpu, s->glow_copy);
                ZrGpuTexture *dst = sized_copy(gpu, s->aa_copy, width, height, target_fmt);
                if (!dst)
                    return false;
                int spw = 0, sph = 0;
                zr_gpu_texture_space(in.target, &spw, &sph);
                zr_gpu_texture_set_space(dst, spw, sph);
                ZrGpuTexture *inputs[3] = {t[kGlowHalf], in.base, in.target};
                const bool light_ok = zr_gpu_image_pass(gpu, s->glow_light[fmt_idx], dst, inputs, p, sizeof(p));
                if (light_ok)
                    std::swap(*in.target_swap, s->aa_copy);
                ok = light_ok && ok;
            } else {
                ZrGpuTexture *copy = nullptr;
                if (s->aa_copy) {
                    int cw = 0, ch = 0;
                    zr_gpu_texture_size(s->aa_copy, &cw, &ch);
                    if (cw == width && ch == height && zr_gpu_texture_format(s->aa_copy) == target_fmt) {
                        free_texture(gpu, s->glow_copy);
                        copy = s->aa_copy;
                    }
                }
                if (!copy)
                    copy = sized_copy(gpu, s->glow_copy, width, height, target_fmt);
                if (!copy)
                    return false;
                zr_gpu_copy(gpu, in.target, copy);
                ZrGpuTexture *inputs[3] = {t[kGlowHalf], in.base, copy};
                ok = zr_gpu_image_pass(gpu, s->glow_light[fmt_idx], in.target, inputs, p, sizeof(p)) && ok;
            }
        } else {
            if (s->glow_copy)
                free_texture(gpu, s->glow_copy);
            ZrGpuTexture *inputs[2] = {t[kGlowHalf], in.base};
            ok = zr_gpu_image_pass(gpu, s->glow_light[fmt_idx], in.target, inputs, p, sizeof(p)) && ok;
        }
    }
    return ok;
}

void smaa_preset(int quality, float out[4]) {
    /* SMAA_PRESET_MEDIUM, HIGH and ULTRA of the reference. */
    static const float kPresets[3][4] = {
        {0.1f, 8.0f, 0.0f, -1.0f}, {0.1f, 16.0f, 8.0f, 25.0f}, {0.05f, 32.0f, 16.0f, 25.0f}};
    const int k = std::clamp(quality, 1, 3) - 1;
    for (int i = 0; i < 4; i++)
        out[i] = kPresets[k][i];
}

namespace {

/* SMAA 1x over the target: the edges of a copy of the picture, their blending weights, and the
 * picture blended from the copy back into the target. */
bool smaa(ZrGpuDevice *gpu, State *s, const AntialiasInputs &in, int width, int height) {
    const int target_fmt = zr_gpu_texture_format(in.target);
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    ensure_smaa_programs(gpu, s, target_fmt);
    ensure_smaa_textures(gpu, s);
    if (!s->smaa_edges || !s->smaa_weights || !s->smaa_blend[fmt_idx] || !s->smaa_area || !s->smaa_search)
        return false;
    ZrGpuTexture *copy = sized_copy(gpu, s->aa_copy, width, height, target_fmt);
    ZrGpuTexture *edges = nullptr;
    if (in.edges_scratch) {
        free_texture(gpu, s->aa_edges);
        edges = in.edges_scratch;
    } else {
        edges = sized(gpu, s->aa_edges, width, height, ZR_GPU_FORMAT_RG8);
    }
    ZrGpuTexture *weights = nullptr;
    if (in.weights_scratch) {
        free_texture(gpu, s->aa_weights);
        weights = in.weights_scratch;
    } else {
        weights = sized(gpu, s->aa_weights, width, height, ZR_GPU_FORMAT_RGBA8);
    }
    if (!copy || !edges || !weights)
        return false;
    ZrAntialiasingLevel level;
    zr_antialiasing_level(in.level, &level);
    float p[64] = {};
    p[0] = 1.0f / static_cast<float>(width);
    p[1] = 1.0f / static_cast<float>(height);
    p[2] = static_cast<float>(width);
    p[3] = static_cast<float>(height);
    smaa_preset(level.smaa_quality, &p[4]);
    p[8] = in.hdr ? 1.0f : 0.0f;
    if (in.target_swap && *in.target_swap == in.target) {
        int sw = 0, sh = 0;
        zr_gpu_texture_space(in.target, &sw, &sh);
        zr_gpu_texture_set_space(copy, sw, sh);
        zr_gpu_image_pass(gpu, s->smaa_edges, edges, &in.target, p, sizeof(p));
        ZrGpuTexture *weight_inputs[3] = {edges, s->smaa_area, s->smaa_search};
        zr_gpu_image_pass(gpu, s->smaa_weights, weights, weight_inputs, p, sizeof(p));
        ZrGpuTexture *blend_inputs[2] = {in.target, weights};
        if (!zr_gpu_image_pass(gpu, s->smaa_blend[fmt_idx], copy, blend_inputs, p, sizeof(p)))
            return false;
        std::swap(*in.target_swap, s->aa_copy);
        return true;
    }
    zr_gpu_copy(gpu, in.target, copy);
    zr_gpu_image_pass(gpu, s->smaa_edges, edges, &copy, p, sizeof(p));
    ZrGpuTexture *weight_inputs[3] = {edges, s->smaa_area, s->smaa_search};
    zr_gpu_image_pass(gpu, s->smaa_weights, weights, weight_inputs, p, sizeof(p));
    ZrGpuTexture *blend_inputs[2] = {copy, weights};
    return zr_gpu_image_pass(gpu, s->smaa_blend[fmt_idx], in.target, blend_inputs, p, sizeof(p));
}

/* TAA over the target: the history resolved from a copy of the picture and the history before, then
 * written back into the target, sharpened. */
bool taa(ZrGpuDevice *gpu, State *s, const AntialiasInputs &in, int width, int height) {
    const int target_fmt = zr_gpu_texture_format(in.target);
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    ensure_taa_programs(gpu, s, target_fmt);
    if (!s->taa_resolve || !s->taa_apply[fmt_idx] || !in.motion || !in.depth)
        return false;
    int history_width = 0, history_height = 0;
    if (s->taa_history[0])
        zr_gpu_texture_size(s->taa_history[0], &history_width, &history_height);
    const bool resized = history_width != width || history_height != height;
    ZrGpuTexture *copy = sized_copy(gpu, s->aa_copy, width, height, target_fmt);
    ZrGpuTexture *h0 = sized(gpu, s->taa_history[0], width, height, ZR_GPU_FORMAT_RGBA16F);
    ZrGpuTexture *h1 = sized(gpu, s->taa_history[1], width, height, ZR_GPU_FORMAT_RGBA16F);
    if (!copy || !h0 || !h1)
        return false;
    ZrAntialiasingLevel level;
    zr_antialiasing_level(in.level, &level);
    /* The history goes on through pictures that follow one another under a camera that follows on. */
    ViewProjection projection;
    const bool known = in.view_valid && view_projection(in.view, width, height, in.space_width, &projection);
    bool cut = resized || !s->taa_valid || in.frame != s->taa_frame + 1;
    if (known && !camera_continues(s->taa_camera, in.view.camera))
        cut = true;
    float p[64] = {};
    p[0] = static_cast<float>(width);
    p[1] = static_cast<float>(height);
    p[2] = static_cast<float>(level.taa_positions);
    ZrViewDepthMapping mapping;
    if (known &&
        zr_views_depth_mapping(in.view.clip_matrix, in.view.screen_scale[2], in.view.screen_offset[2], &mapping) &&
        mapping.linear && camera_rows(in.view.camera, s->taa_camera, &p[16], &p[28])) {
        p[4] = 1.0f;
        p[5] = mapping.k;
        p[6] = mapping.c;
        const float now[4] = {projection.centre[0], projection.centre[1], projection.pixel[0], projection.pixel[1]};
        for (int k = 0; k < 4; k++) {
            p[8 + k] = now[k];
            p[12 + k] = s->taa_projection[k];
            s->taa_projection[k] = now[k];
        }
    }
    p[3] = cut ? 1.0f : 0.0f;
    if (known)
        s->taa_camera = in.view.camera;
    s->taa_frame = in.frame;
    s->taa_valid = true;
    zr_gpu_copy(gpu, in.target, copy);
    ZrGpuTexture *before = s->taa_history[s->taa_now];
    ZrGpuTexture *now = s->taa_history[s->taa_now ^ 1];
    ZrGpuTexture *resolve_inputs[4] = {copy, before, in.motion, in.depth};
    zr_gpu_image_pass(gpu, s->taa_resolve, now, resolve_inputs, p, sizeof(p));
    s->taa_now ^= 1;
    /* The sharpening by level: none at 2 positions, more as more pictures are mixed. */
    float a[64] = {};
    a[0] = level.taa_positions <= 2 ? 0.0f : level.taa_positions <= 4 ? 0.15f : 0.25f;
    a[1] = in.hdr ? 1.0f : 0.0f;
    ZrGpuTexture *apply_inputs[2] = {now, copy};
    return zr_gpu_image_pass(gpu, s->taa_apply[fmt_idx], in.target, apply_inputs, a, sizeof(a));
}

} // namespace

void taa_jitter(uint64_t picture, int positions, float out[2]) {
    /* The radical inverse of the index in a base: the Halton sequence, from its first point. */
    auto halton = [](uint64_t index, uint64_t base) {
        double f = 1.0, r = 0.0;
        while (index > 0) {
            f /= static_cast<double>(base);
            r += f * static_cast<double>(index % base);
            index /= base;
        }
        return r;
    };
    const uint64_t index = picture % static_cast<uint64_t>(std::max(positions, 1)) + 1;
    out[0] = static_cast<float>(halton(index, 2) - 0.5);
    out[1] = static_cast<float>(halton(index, 3) - 0.5);
}

bool antialias(ZrGpuDevice *gpu, State *s, const AntialiasInputs &in) {
    if (!gpu || !s || !in.target)
        return false;
    int width = 0, height = 0;
    zr_gpu_texture_size(in.target, &width, &height);
    if (in.kind == ZR_ANTIALIASING_SMAA)
        return smaa(gpu, s, in, width, height);
    if (in.kind == ZR_ANTIALIASING_TAA)
        return taa(gpu, s, in, width, height);
    return false;
}

namespace {

/* The pass of the area filter from the rectangle of source into a texture of width x height kept in
 * *kept, made again at another size. */
ZrGpuTexture *area_pass(ZrGpuDevice *gpu, State *s, ZrGpuTexture **kept, ZrGpuTexture *source, const float rect[4],
                        int width, int height) {
    if (!gpu || !s || !source || width <= 0 || height <= 0)
        return nullptr;
    ensure_area_program(gpu, s);
    if (!s->area)
        return nullptr;
    if (*kept) {
        int w = 0, h = 0;
        zr_gpu_texture_size(*kept, &w, &h);
        if (w != width || h != height)
            free_texture(gpu, *kept);
    }
    if (!*kept)
        *kept = zr_gpu_texture_try_create(gpu, width, height, ZR_GPU_FORMAT_RGBA8,
                                          ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE);
    if (!*kept)
        return nullptr;
    float p[4] = {(rect[2] - rect[0]) / static_cast<float>(width), (rect[3] - rect[1]) / static_cast<float>(height),
                  rect[0], rect[1]};
    float block[64] = {};
    std::memcpy(block, p, sizeof(p));
    /* Hardware RGBA8UnormSrgb view is available only for RGBA8 sources; RGBA16F uses software sRGB. */
    block[4] = zr_gpu_texture_format(source) == ZR_GPU_FORMAT_RGBA8 ? 1.0f : 0.0f;
    if (!zr_gpu_image_pass(gpu, s->area, *kept, &source, block, sizeof(block)))
        return nullptr;
    return *kept;
}

} // namespace

ZrGpuTexture *area_resolve(ZrGpuDevice *gpu, State *s, ZrGpuTexture *source, int width, int height) {
    if (!s || !source)
        return nullptr;
    int sw = 0, sh = 0;
    zr_gpu_texture_size(source, &sw, &sh);
    const float rect[4] = {0.0f, 0.0f, static_cast<float>(sw), static_cast<float>(sh)};
    return area_pass(gpu, s, &s->area_picture, source, rect, width, height);
}

ZrGpuTexture *area_reduce(ZrGpuDevice *gpu, State *s, ZrGpuTexture *source, const float rect[4], int width,
                          int height) {
    if (!s || !rect)
        return nullptr;
    return area_pass(gpu, s, &s->area_part, source, rect, width, height);
}

bool copies(ZrGpuDevice *gpu, State *s, const CopiesInputs &in) {
    if (!gpu || !s || !in.target || !in.source)
        return false;
    const int target_fmt = zr_gpu_texture_format(in.target);
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    ensure_copies_program(gpu, s, target_fmt);
    if (!s->copies[fmt_idx])
        return false;
    /* The pixels the copies can reach: the union of their rectangles. */
    const int count = std::clamp(static_cast<int>(in.params[8]), 0, static_cast<int>(ZR_FX_COPIES_MAX));
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    for (int i = 0; i < count; i++) {
        const float *r = &in.params[4 * (3 + i)];
        x0 = i ? std::min(x0, r[0]) : r[0];
        x1 = i ? std::max(x1, r[1]) : r[1];
        y0 = i ? std::min(y0, r[2]) : r[2];
        y1 = i ? std::max(y1, r[3]) : r[3];
    }
    const int rect[4] = {static_cast<int>(std::floor(x0)), static_cast<int>(std::floor(y0)),
                         static_cast<int>(std::ceil(x1)) - static_cast<int>(std::floor(x0)),
                         static_cast<int>(std::ceil(y1)) - static_cast<int>(std::floor(y0))};
    ZrGpuTexture *inputs[1] = {in.source};
    return zr_gpu_image_pass_rect(gpu, s->copies[fmt_idx], in.target, inputs, in.params, sizeof(in.params), rect);
}

bool tonemap(ZrGpuDevice *gpu, State *s, const TonemapInputs &in) {
    if (!gpu || !s || !in.target)
        return false;
    if (in.mode == ZR_TONE_MAPPING_CLASSIC)
        return true;
    const int target_fmt = zr_gpu_texture_format(in.target);
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    ensure_tonemap_program(gpu, s, target_fmt);
    if (!s->tonemap_prog[fmt_idx])
        return false;
    int width = 0, height = 0;
    zr_gpu_texture_size(in.target, &width, &height);
    ZrGpuTexture *copy = sized_copy(gpu, s->aa_copy, width, height, target_fmt);
    if (!copy)
        return false;
    float p[64] = {};
    p[0] = static_cast<float>(in.mode);
    static const bool shortcut = zr_phone_way("ZOHAR_TONE_SHORTCUT");
    p[1] = shortcut && in.mode == ZR_TONE_MAPPING_AGX ? 1.0f : 0.0f;
    p[2] = (in.hdr_display && in.hdr_peak_ratio > 1.01f) ? std::clamp(in.hdr_peak_ratio, 1.0f, 32.0f) : 1.0f;
    if (in.target_swap && *in.target_swap == in.target) {
        int sw = 0, sh = 0;
        zr_gpu_texture_space(in.target, &sw, &sh);
        zr_gpu_texture_set_space(copy, sw, sh);
        if (!zr_gpu_image_pass(gpu, s->tonemap_prog[fmt_idx], copy, &in.target, p, sizeof(p)))
            return false;
        std::swap(*in.target_swap, s->aa_copy);
        return true;
    }
    zr_gpu_copy(gpu, in.target, copy);
    return zr_gpu_image_pass(gpu, s->tonemap_prog[fmt_idx], in.target, &copy, p, sizeof(p));
}

ZrGpuTexture **target_swap_scratch(ZrGpuDevice *gpu, State *s, int width, int height) {
    if (!gpu || !s || width <= 0 || height <= 0)
        return nullptr;
    if (!sized_copy(gpu, s->aa_copy, width, height, ZR_GPU_FORMAT_RGBA16F))
        return nullptr;
    return &s->aa_copy;
}

bool copy_format(ZrGpuDevice *gpu, State *s, ZrGpuTexture *from, ZrGpuTexture *to, const int rect[4]) {
    if (!gpu || !from || !to)
        return false;
    if (from == to)
        return true;
    const int from_fmt = zr_gpu_texture_format(from);
    const int to_fmt = zr_gpu_texture_format(to);
    if (from_fmt == to_fmt) {
        if (rect)
            zr_gpu_copy_rect(gpu, from, to, rect[0], rect[1], rect[2], rect[3]);
        else
            zr_gpu_copy(gpu, from, to);
        return true;
    }
    if (!s)
        return false;
    const int fmt_idx = to_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    ensure_copy_format_program(gpu, s, to_fmt);
    if (!s->copy_format_prog[fmt_idx])
        return false;
    return zr_gpu_image_pass_rect(gpu, s->copy_format_prog[fmt_idx], to, &from, nullptr, 0, rect);
}

int read_rgba8(ZrGpuDevice *gpu, State *s, ZrGpuTexture *from, int x, int y, int width, int height, void *rgba_out) {
    (void)s;
    if (!gpu || !from || !rgba_out)
        return Z_ERROR_RANGE;
    const int fmt = zr_gpu_texture_format(from);
    if (fmt == ZR_GPU_FORMAT_RGBA8)
        return zr_gpu_read(gpu, from, x, y, width, height, rgba_out);
    if (fmt != ZR_GPU_FORMAT_RGBA16F)
        return Z_ERROR_RANGE;
    int fw = 0, fh = 0;
    zr_gpu_texture_size(from, &fw, &fh);
    if (x < 0 || y < 0 || width <= 0 || height <= 0 || x + width > fw || y + height > fh)
        return Z_ERROR_RANGE;
    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    std::vector<uint16_t> raw(count);
    const int r = zr_gpu_read_raw(gpu, from, x, y, width, height, raw.data());
    if (r != Z_OK)
        return r;
    uint8_t *dst = static_cast<uint8_t *>(rgba_out);
    for (size_t i = 0; i < count; i++) {
        const uint16_t h = raw[i];
        if (h & 0x8000u) {
            dst[i] = 0;
            continue;
        }
        const uint32_t exp = (h >> 10) & 0x1Fu;
        const uint32_t mant = h & 0x3FFu;
        if (exp == 31) {
            dst[i] = mant == 0 ? 255 : 0;
            continue;
        }
        float v = 0.0f;
        if (exp == 0) {
            if (mant != 0)
                v = std::ldexp(static_cast<float>(mant), -24);
        } else {
            const uint32_t bits = ((exp + 112u) << 23) | (mant << 13);
            std::memcpy(&v, &bits, sizeof(v));
        }
        if (v >= 1.0f) {
            dst[i] = 255;
        } else {
            dst[i] = static_cast<uint8_t>(std::floor(v * 255.0f + 0.5f));
        }
    }
    return Z_OK;
}

bool downsample(ZrGpuDevice *gpu, State *s, ZrGpuTexture *source, ZrGpuTexture *target) {
    if (!gpu || !s || !source || !target)
        return false;
    ensure_downsample_program(gpu, s);
    if (!s->downsample_rgba8)
        return false;
    int sw = 0, sh = 0, dw = 0, dh = 0;
    zr_gpu_texture_size(source, &sw, &sh);
    zr_gpu_texture_size(target, &dw, &dh);
    float p[32] = {};
    p[0] = static_cast<float>(sw);
    p[1] = static_cast<float>(sh);
    p[2] = static_cast<float>(dw);
    p[3] = static_cast<float>(dh);
    p[4] = 1.0f;
    p[8] = 0.0f;
    p[9] = 0.0f;
    p[10] = 1.0f;
    p[11] = 1.0f;
    return zr_gpu_image_pass(gpu, s->downsample_rgba8, target, &source, p, sizeof(p));
}

} // namespace zr_picture
