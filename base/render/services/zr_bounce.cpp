/* The light that the scenery throws on the surfaces lit by the scene's lights (zr_bounce.h). Each pass is
 * an image pass of the device layer (zr_gpu.h) with its program from bounce.wgsl. */
#include "zr_bounce.h"

#include "zohar/zlog.h"
#include "zohar/zr_views.h"
#include "zr_picture.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <vector>

extern const char zr_gpu_shader_picture[];
extern const char zr_gpu_shader_bounce[];

namespace zr_bounce {

namespace {

int log_channel() {
    static int channel = zlog_channel("render.picture");
    return channel;
}

} // namespace

std::string program_source(const char *name) {
    const std::string marker = "// ---- program ";
    const std::string shared = zr_gpu_shader_picture;
    const size_t shared_end = shared.find(marker);
    const std::string all = zr_gpu_shader_bounce;
    const size_t own_end = all.find(marker);
    const size_t at = all.find(marker + name + "\n");
    if (shared_end == std::string::npos || own_end == std::string::npos || at == std::string::npos)
        return std::string();
    size_t end = all.find(marker, at + marker.size());
    if (end == std::string::npos)
        end = all.size();
    return shared.substr(0, shared_end) + all.substr(0, own_end) + all.substr(at, end - at);
}

Levels levels(int width, int height) {
    Levels l;
    int w = std::max(width, 1), h = std::max(height, 1);
    for (int k = 0; k < 4; k++) {
        w = (w + 3) / 4;
        h = (h + 3) / 4;
        l.half[k] = w;
        l.height[k] = h;
    }
    return l;
}

float history_share(int picture_rate) {
    const int pictures = std::clamp(static_cast<int>(std::lround(picture_rate * 0.1)), 2, 24);
    return 1.0f / static_cast<float>(pictures);
}

struct State {
    /* The programs, made once and kept while the context lives. */
    bool tried = false;
    ZrGpuImageCompute *cs_light = nullptr, *cs_reduce = nullptr, *cs_gather = nullptr, *cs_resolve = nullptr;
    ZrGpuImageProgram *light = nullptr, *reduce = nullptr, *gather = nullptr, *resolve = nullptr;
    /* Indexed by format == RGBA16F (0 = RGBA8 hardware SCREEN, 1 = RGBA16F safe-screen REPLACE). */
    bool apply_tried[2] = {};
    ZrGpuImageProgram *apply[2] = {};
    /* Copy of the target for safe-screen compositing on RGBA16F targets. */
    ZrGpuTexture *apply_copy = nullptr;
    /* The three levels of the light, the light gathered and its history (two, in turn). */
    ZrGpuTexture *level[4] = {}, *gathered = nullptr, *history[2] = {};
    int history_now = 0;
    bool history_valid = false;
    /* The light on the scenery (Inputs.scenery): its levels, which hold every surface, and its
     * history; made only while it is on. Reuses s->gathered since character and scenery gathers
     * never overlap. */
    ZrGpuTexture *scenery_level[4] = {}, *scenery_history[2] = {};
    bool scenery_valid = false;
    /* The main view's camera of the picture before and its centre and pixel size in the target. */
    ZrViewCamera camera_before = {};
    float projection_before[4] = {};
};

namespace {

ZrGpuImageProgram *make_program(ZrGpuDevice *gpu, const char *name, int blend, std::initializer_list<int> inputs) {
    const std::string source = program_source(name);
    const std::vector<int> kinds(inputs);
    ZrGpuImageProgram *p =
        source.empty() ? nullptr
                       : zr_gpu_image_program_create(gpu, source.c_str(), name, ZR_GPU_FORMAT_RGBA16F, blend,
                                                     kinds.data(), static_cast<int>(kinds.size()), ZR_GPU_TIMED_BOUNCE);
    if (!p)
        zlog_write(log_channel(), ZLOG_WARN, "the pass %s of the picture cannot be made", name);
    return p;
}

ZrGpuImageCompute *make_compute(ZrGpuDevice *gpu, const char *name, std::initializer_list<int> textures) {
    const std::string source = program_source(name);
    const std::vector<int> kinds(textures);
    return source.empty() ? nullptr
                          : zr_gpu_image_compute_create(gpu, source.c_str(), name, kinds.data(),
                                                        static_cast<int>(kinds.size()), ZR_GPU_TIMED_BOUNCE);
}

/* A texture of the passes, made again when its size changes. */
ZrGpuTexture *sized(ZrGpuDevice *gpu, ZrGpuTexture *&t, int width, int height,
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
    t = zr_gpu_texture_try_create(gpu, width, height, ZR_GPU_FORMAT_RGBA16F, usage);
    return t;
}

void free_texture(ZrGpuDevice *gpu, ZrGpuTexture *&t) {
    zr_gpu_texture_destroy(gpu, t);
    t = nullptr;
}

/* The rows of the matrix from the camera now to the world (the inverse of its view matrix, whose element
 * of row i and column j is view[4 j + i]), three of four, and those of the view matrix of the camera
 * before. False when the camera now has no inverse. */
bool camera_rows(const ZrViewCamera &now, const ZrViewCamera &before, float to_world[12], float to_before[12]) {
    const float *v = now.view;
    double a[3][3];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            a[i][j] = v[j * 4 + i];
    const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
                       a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                       a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    if (!(std::fabs(det) > 1e-12))
        return false;
    for (int i = 0; i < 3; i++) {
        double t = 0.0;
        for (int j = 0; j < 3; j++) {
            const int i1 = (j + 1) % 3, i2 = (j + 2) % 3, j1 = (i + 1) % 3, j2 = (i + 2) % 3;
            const double inverse = (a[i1][j1] * a[i2][j2] - a[i1][j2] * a[i2][j1]) / det;
            to_world[i * 4 + j] = static_cast<float>(inverse);
            t += inverse * v[12 + j];
        }
        to_world[i * 4 + 3] = static_cast<float>(-t);
    }
    const float *b = before.view;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 4; j++)
            to_before[i * 4 + j] = b[j * 4 + i];
    return true;
}

void ensure_programs(ZrGpuDevice *gpu, State *s, int target_fmt) {
    if (!s->tried) {
        s->tried = true;
        const int U = ZR_GPU_IMAGE_UNFILTERED, F = ZR_GPU_IMAGE_FLOAT, D = ZR_GPU_IMAGE_DEPTH,
                  S = ZR_GPU_IMAGE_STORAGE_RGBA16F;
        s->cs_light = make_compute(gpu, "cs_bounce_level", {U, U, D, S});
        s->cs_reduce = make_compute(gpu, "cs_bounce_reduce", {F, S});
        s->cs_gather = make_compute(gpu, "cs_bounce_gather", {F, F, F, D, U, U, S});
        s->cs_resolve = make_compute(gpu, "cs_bounce_resolve", {U, U, S});
        if (!s->cs_light || !s->cs_reduce) {
            s->light = make_program(gpu, "bounce_level", ZR_GPU_IMAGE_REPLACE, {U, U, D});
            s->reduce = make_program(gpu, "bounce_reduce", ZR_GPU_IMAGE_REPLACE, {F});
        }
        if (!s->cs_gather || !s->cs_resolve) {
            s->gather = make_program(gpu, "bounce_gather", ZR_GPU_IMAGE_REPLACE, {F, F, F, D, U, U});
            s->resolve = make_program(gpu, "bounce_resolve", ZR_GPU_IMAGE_REPLACE, {U, U});
        }
    }
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    const bool use_safe_screen = fmt_idx == 1;
    if (!s->apply_tried[fmt_idx]) {
        s->apply_tried[fmt_idx] = true;
        const int U = ZR_GPU_IMAGE_UNFILTERED, D = ZR_GPU_IMAGE_DEPTH;
        const char *entry = use_safe_screen ? "bounce_apply_safe" : "bounce_apply";
        const std::string source = program_source(entry);
        const int kinds[6] = {U, D, U, U, U, U};
        const int count = use_safe_screen ? 6 : 5;
        const int blend = use_safe_screen ? ZR_GPU_IMAGE_REPLACE : ZR_GPU_IMAGE_SCREEN;
        s->apply[fmt_idx] =
            source.empty() ? nullptr
                           : zr_gpu_image_program_create(gpu, source.c_str(), entry, target_fmt, blend, kinds, count,
                                                         ZR_GPU_TIMED_BOUNCE);
        if (!s->apply[fmt_idx])
            zlog_write(log_channel(), ZLOG_WARN, "the pass %s of the picture cannot be made", entry);
    }
}

} // namespace

int prepare(ZrGpuDevice *gpu, State *s, int target_format) {
    if (!gpu || !s)
        return 0;
    const int before = zr_gpu_image_program_count(gpu);
    ensure_programs(gpu, s, target_format);
    return zr_gpu_image_program_count(gpu) - before;
}

void release_scenery(ZrGpuDevice *gpu, State *s) {
    if (!s)
        return;
    for (ZrGpuTexture *&t : s->scenery_level)
        free_texture(gpu, t);
    free_texture(gpu, s->scenery_history[0]);
    free_texture(gpu, s->scenery_history[1]);
    s->scenery_valid = false;
}

State *create() {
    return new State();
}

void release(ZrGpuDevice *gpu, State *s) {
    if (!s)
        return;
    for (ZrGpuTexture *&t : s->level)
        free_texture(gpu, t);
    free_texture(gpu, s->gathered);
    free_texture(gpu, s->history[0]);
    free_texture(gpu, s->history[1]);
    free_texture(gpu, s->apply_copy);
    s->history_valid = false;
    release_scenery(gpu, s);
}

void destroy(ZrGpuDevice *gpu, State *s) {
    if (!s)
        return;
    release(gpu, s);
    for (ZrGpuImageCompute *c : {s->cs_light, s->cs_reduce, s->cs_gather, s->cs_resolve})
        zr_gpu_image_compute_destroy(gpu, c);
    for (ZrGpuImageProgram *p : {s->light, s->reduce, s->gather, s->resolve})
        zr_gpu_image_program_destroy(gpu, p);
    for (int f = 0; f < 2; f++)
        zr_gpu_image_program_destroy(gpu, s->apply[f]);
    delete s;
}

bool run(ZrGpuDevice *gpu, State *s, const Inputs &in) {
    if (!gpu || !s || !in.target || !in.depth || !in.base || !in.normal || in.width <= 0 || in.height <= 0)
        return false;
    const ZrViewParams &view = in.view;
    const ZrViewCamera &camera = view.camera;
    ZrViewDepthMapping mapping;
    if (!(camera.flags & ZR_VIEW_CAMERA_VALID) || !(camera.guard > 0.0f) || !(camera.tan_half_fov > 0.0f) ||
        !zr_views_depth_mapping(view.clip_matrix, view.screen_scale[2], view.screen_offset[2], &mapping) ||
        !mapping.linear)
        return false;
    const int target_fmt = zr_gpu_texture_format(in.target);
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    const bool use_safe_screen = fmt_idx == 1;
    ensure_programs(gpu, s, target_fmt);
    ZrGpuImageProgram *apply_prog = s->apply[fmt_idx];
    const bool use_compute = s->cs_light && s->cs_reduce;
    const bool use_gather_compute = s->cs_gather && s->cs_resolve;
    if ((!use_compute && (!s->light || !s->reduce)) || (!use_gather_compute && (!s->gather || !s->resolve)) ||
        !apply_prog)
        return false;
    /* The passes work on a grid of about 1080 lines: each of its pixels stands for grid x grid of the
     * target, so that the light, which has nothing finer to show, costs the same at 4K and in a
     * supersampled picture. */
    const int grid = std::max(1, static_cast<int>(std::lround(in.height / 1080.0)));
    const float cell = static_cast<float>(grid);
    const Levels l = levels((in.width + grid - 1) / grid, (in.height + grid - 1) / grid);
    const int level_usage = use_compute ? (ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_STORAGE)
                                        : (ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED);
    const int gather_usage = use_gather_compute ? (ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_STORAGE)
                                                : (ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED);
    for (int k = 0; k < 4; k++)
        if (!sized(gpu, s->level[k], 2 * l.half[k], l.height[k], level_usage))
            return false;
    int hist_w = 0, hist_h = 0;
    if (s->history[0])
        zr_gpu_texture_size(s->history[0], &hist_w, &hist_h);
    const bool resized = hist_w != l.half[0] || hist_h != l.height[0];
    if (!sized(gpu, s->gathered, l.half[0], l.height[0], gather_usage) ||
        !sized(gpu, s->history[0], l.half[0], l.height[0], gather_usage) ||
        !sized(gpu, s->history[1], l.half[0], l.height[0], gather_usage))
        return false;
    bool scenery = in.scenery > 0.0f;
    if (!scenery)
        release_scenery(gpu, s);
    for (int k = 1; scenery && k < 4; k++)
        scenery = sized(gpu, s->scenery_level[k], 2 * l.half[k], l.height[k], level_usage) != nullptr;
    scenery = scenery &&
              sized(gpu, s->scenery_history[0], l.half[0], l.height[0], gather_usage) &&
              sized(gpu, s->scenery_history[1], l.half[0], l.height[0], gather_usage);

    /* The view's projection in pixels of the target: its centre, the size of a pixel at distance 1 along
     * each axis and the half sizes of its visible window, from that window in the drawing space. */
    const float to_x = static_cast<float>(in.width) / static_cast<float>(in.space_width);
    const float to_y = static_cast<float>(in.height) / static_cast<float>(ZR_GAME_HEIGHT);
    const float half_x = std::fabs(view.screen_scale[0]) / zr_view_guard(&camera, 0) * to_x;
    const float half_y = std::fabs(view.screen_scale[1]) / camera.guard * to_y;
    if (!(half_x > 0.0f && half_y > 0.0f))
        return false;
    const float centre_x = (view.screen_offset[0] - view.draw_origin[0]) * to_x;
    const float centre_y = (view.screen_offset[1] - view.draw_origin[1]) * to_y;
    const float pixel_x = camera.tan_half_fov * camera.aspect / half_x;
    const float pixel_y = camera.tan_half_fov / half_y;
    /* The region of the view in pixels: its visible window within the target and its scissor. */
    float region[4] = {centre_x - half_x, centre_y - half_y, centre_x + half_x, centre_y + half_y};
    if (view.scissor[2] > 0 && view.scissor[3] > 0) {
        region[0] = std::max(region[0], view.scissor[0] * to_x);
        region[1] = std::max(region[1], view.scissor[1] * to_y);
        region[2] = std::min(region[2], (view.scissor[0] + view.scissor[2]) * to_x);
        region[3] = std::min(region[3], (view.scissor[1] + view.scissor[3]) * to_y);
    }
    region[0] = std::max(region[0], 0.0f);
    region[1] = std::max(region[1], 0.0f);
    region[2] = std::min(region[2], static_cast<float>(in.width));
    region[3] = std::min(region[3], static_cast<float>(in.height));
    const bool cut = resized || !s->history_valid || !zr_picture::camera_continues(s->camera_before, camera);
    const ZrViewCamera before_camera = s->camera_before;
    s->camera_before = camera;

    /* The first level: the painted pixels' colour and distance, then their weight and direction. */
    float p[64] = {};
    p[0] = mapping.k;
    p[1] = mapping.c;
    p[2] = static_cast<float>(in.width);
    p[3] = static_cast<float>(in.height);
    p[4] = centre_x;
    p[5] = centre_y;
    p[6] = pixel_x;
    p[7] = pixel_y;
    p[8] = static_cast<float>(l.half[0]);
    /* The levels of one set: the first from the target, the smaller from it. With all, the surfaces lit by
     * the scene's lights are sources too (the set of the light on the scenery). */
    if (use_compute) {
        /* Batch all pyramid dispatches into a single compute pass, pairing independent dispatches
         * from the main and scenery sets to minimize pipeline switches and barrier depth. */
        auto dispatch_level = [&](ZrGpuTexture *out, int level_idx, bool all) {
            p[8] = static_cast<float>(l.half[level_idx]);
            p[9] = all ? 1.0f : 0.0f;
            p[10] = (all ? 4.0f : 1.0f) * cell;
            ZrGpuTexture *tex[4] = {in.target, in.base, in.depth, out};
            const uint32_t gx = static_cast<uint32_t>((l.half[level_idx] + 3) / 4);
            const uint32_t gy = static_cast<uint32_t>((l.height[level_idx] + 3) / 4);
            zr_gpu_image_compute_dispatch(gpu, s->cs_light, tex, p, sizeof(p), gx, gy, 1);
        };
        auto dispatch_reduce = [&](ZrGpuTexture *src, ZrGpuTexture *dst, int k) {
            float r[64] = {};
            r[0] = static_cast<float>(l.half[k]);
            r[1] = static_cast<float>(l.half[k - 1]);
            r[2] = static_cast<float>(l.height[k - 1]);
            ZrGpuTexture *tex[2] = {src, dst};
            const uint32_t gx = static_cast<uint32_t>((2 * l.half[k] + 7) / 8);
            const uint32_t gy = static_cast<uint32_t>((l.height[k] + 7) / 8);
            zr_gpu_image_compute_dispatch(gpu, s->cs_reduce, tex, r, sizeof(r), gx, gy, 1);
        };
        dispatch_level(s->level[0], 0, false);
        if (scenery)
            dispatch_level(s->scenery_level[1], 1, true);
        for (int k = 1; k < 4; k++) {
            dispatch_reduce(s->level[k - 1], s->level[k], k);
            if (scenery && k + 1 < 4)
                dispatch_reduce(s->scenery_level[k], s->scenery_level[k + 1], k + 1);
        }
    } else {
        auto build_levels = [&](ZrGpuTexture *const *set, bool all) {
            p[9] = all ? 1.0f : 0.0f;
            /* The set of every surface starts at the second level, whose texels are read from one pixel of
             * each 4 x 4 of the target: the gather reads only the levels from the second on, and the light
             * is the same within a level while the picture is read a sixteenth as densely. */
            const int first = all ? 1 : 0;
            p[8] = static_cast<float>(l.half[first]);
            p[10] = (all ? 4.0f : 1.0f) * cell;
            ZrGpuTexture *inputs[3] = {in.target, in.base, in.depth};
            zr_gpu_image_pass(gpu, s->light, set[first], inputs, p, sizeof(p));
            for (int k = first + 1; k < 4; k++) {
                float r[64] = {};
                r[0] = static_cast<float>(l.half[k]);
                r[1] = static_cast<float>(l.half[k - 1]);
                r[2] = static_cast<float>(l.height[k - 1]);
                zr_gpu_image_pass(gpu, s->reduce, set[k], &set[k - 1], r, sizeof(r));
            }
        };
        build_levels(s->level, false);
        if (scenery)
            build_levels(s->scenery_level, true);
    }
    /* The light on the lit surfaces at a quarter of the size. */
    float g[64] = {};
    g[0] = centre_x;
    g[1] = centre_y;
    g[2] = pixel_x;
    g[3] = pixel_y;
    g[4] = mapping.k;
    g[5] = mapping.c;
    g[6] = static_cast<float>(in.width);
    g[7] = static_cast<float>(in.height);
    for (int k = 0; k < 4; k++)
        g[8 + k] = region[k];
    g[12] = in.radius;
    g[13] = 1.0f * static_cast<float>(in.height);
    g[14] = 0.35f;
    g[15] = 0.04f * static_cast<float>(in.height);
    g[29] = cell;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            g[16 + i * 4 + j] = camera.view[j * 4 + i];
    const uint32_t gather_gx = static_cast<uint32_t>((l.half[0] + 7) / 8);
    const uint32_t gather_gy = static_cast<uint32_t>((l.height[0] + 7) / 8);
    const uint32_t resolve_gx = static_cast<uint32_t>((l.half[0] + 15) / 16);
    const uint32_t resolve_gy = static_cast<uint32_t>((l.height[0] + 15) / 16);
    if (use_gather_compute) {
        ZrGpuTexture *tex[7] = {s->level[1], s->level[2], s->level[3], in.depth, in.normal, in.base, s->gathered};
        zr_gpu_image_compute_dispatch(gpu, s->cs_gather, tex, g, sizeof(g), gather_gx, gather_gy, 1);
    } else {
        ZrGpuTexture *gather_inputs[6] = {s->level[1], s->level[2], s->level[3], in.depth, in.normal, in.base};
        zr_gpu_image_pass(gpu, s->gather, s->gathered, gather_inputs, g, sizeof(g));
    }
    /* The history: this picture's share as 100 ms of pictures give it, found through the cameras. */
    float h[64] = {};
    h[0] = cut ? 1.0f : history_share(in.picture_rate);
    h[2] = 4.0f * cell;
    const float projection[4] = {centre_x, centre_y, pixel_x, pixel_y};
    for (int k = 0; k < 4; k++) {
        h[4 + k] = projection[k];
        h[8 + k] = s->projection_before[k];
        s->projection_before[k] = projection[k];
    }
    if (!camera_rows(camera, before_camera, &h[12], &h[24]))
        h[0] = 1.0f;
    ZrGpuTexture *before = s->history[s->history_now];
    ZrGpuTexture *now = s->history[s->history_now ^ 1];
    if (use_gather_compute) {
        ZrGpuTexture *tex[3] = {s->gathered, before, now};
        zr_gpu_image_compute_dispatch(gpu, s->cs_resolve, tex, h, sizeof(h), resolve_gx, resolve_gy, 1);
    } else {
        ZrGpuTexture *resolve_inputs[2] = {s->gathered, before};
        zr_gpu_image_pass(gpu, s->resolve, now, resolve_inputs, h, sizeof(h));
    }
    /* The light on the scenery: the same passes on the painted pixels, from the set of every surface, with
     * a history of its own that also starts again when it was off. */
    ZrGpuTexture *scenery_now = now;
    if (scenery) {
        g[28] = 1.0f;
        if (use_gather_compute) {
            ZrGpuTexture *tex[7] = {s->scenery_level[1], s->scenery_level[2], s->scenery_level[3], in.depth,
                                    in.normal,           in.base,             s->gathered};
            zr_gpu_image_compute_dispatch(gpu, s->cs_gather, tex, g, sizeof(g), gather_gx, gather_gy, 1);
        } else {
            ZrGpuTexture *inputs[6] = {s->scenery_level[1], s->scenery_level[2], s->scenery_level[3], in.depth,
                                       in.normal,           in.base};
            zr_gpu_image_pass(gpu, s->gather, s->gathered, inputs, g, sizeof(g));
        }
        if (!s->scenery_valid)
            h[0] = 1.0f;
        scenery_now = s->scenery_history[s->history_now ^ 1];
        if (use_gather_compute) {
            ZrGpuTexture *tex[3] = {s->gathered, s->scenery_history[s->history_now], scenery_now};
            zr_gpu_image_compute_dispatch(gpu, s->cs_resolve, tex, h, sizeof(h), resolve_gx, resolve_gy, 1);
        } else {
            ZrGpuTexture *scenery_resolve[2] = {s->gathered, s->scenery_history[s->history_now]};
            zr_gpu_image_pass(gpu, s->resolve, scenery_now, scenery_resolve, h, sizeof(h));
        }
        s->scenery_valid = true;
    }
    s->history_now ^= 1;
    s->history_valid = true;
    /* The light on the picture. */
    float a[64] = {};
    a[0] = mapping.k;
    a[1] = mapping.c;
    a[2] = std::clamp(in.strength, 0.0f, 2.0f);
    a[3] = 0.6f; /* the share of the light added as it is */
    a[4] = in.dither ? 1.0f : 0.0f;
    {
        /* A debug view (ZOHAR_BOUNCE_VIEW): 1 the light alone, 2 the places' colour of the first level,
         * 3 its weight, 4 the surfaces it acts on in white. */
        static const char *view_env = std::getenv("ZOHAR_BOUNCE_VIEW");
        a[5] = view_env ? static_cast<float>(std::atoi(view_env)) : 0.0f;
    }
    a[6] = scenery ? std::clamp(in.scenery, 0.0f, 2.0f) : 0.0f;
    a[7] = 4.0f * cell;
    if (use_safe_screen) {
        const bool can_swap = in.target_swap && *in.target_swap == in.target && in.swap_scratch && *in.swap_scratch &&
                              zr_gpu_texture_format(*in.swap_scratch) == target_fmt;
        if (can_swap) {
            int sw = 0, sh = 0;
            zr_gpu_texture_size(*in.swap_scratch, &sw, &sh);
            if (sw == in.width && sh == in.height) {
                if (s->apply_copy)
                    free_texture(gpu, s->apply_copy);
                ZrGpuTexture *dst = *in.swap_scratch;
                int spw = 0, sph = 0;
                zr_gpu_texture_space(in.target, &spw, &sph);
                zr_gpu_texture_set_space(dst, spw, sph);
                ZrGpuTexture *apply_inputs[6] = {now, in.depth, in.base, s->level[0], scenery_now, in.target};
                if (!zr_gpu_image_pass(gpu, apply_prog, dst, apply_inputs, a, sizeof(a)))
                    return false;
                std::swap(*in.target_swap, *in.swap_scratch);
                return true;
            }
        }
        const int copy_usage =
            ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST | ZR_GPU_USAGE_COPY_SOURCE;
        ZrGpuTexture *copy = sized(gpu, s->apply_copy, in.width, in.height, copy_usage);
        if (!copy)
            return false;
        zr_gpu_copy(gpu, in.target, copy);
        ZrGpuTexture *apply_inputs[6] = {now, in.depth, in.base, s->level[0], scenery_now, copy};
        return zr_gpu_image_pass(gpu, apply_prog, in.target, apply_inputs, a, sizeof(a));
    }
    if (s->apply_copy)
        free_texture(gpu, s->apply_copy);
    ZrGpuTexture *apply_inputs[5] = {now, in.depth, in.base, s->level[0], scenery_now};
    return zr_gpu_image_pass(gpu, apply_prog, in.target, apply_inputs, a, sizeof(a));
}

} // namespace zr_bounce