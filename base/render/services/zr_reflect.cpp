/* The screen-space reflections of the picture (zr_reflect.h). Three image passes of the device layer
 * (zr_gpu.h) with their programs from reflect.wgsl: the rays at half size, their filter, and the
 * reflections laid over the picture at the target's size. */
#include "zr_reflect.h"

#include "zohar/zlog.h"
#include "zohar/zr_views.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <vector>

extern const char zr_gpu_shader_reflect[];

namespace zr_reflect {

namespace {

int log_channel() {
    static int channel = zlog_channel("render.picture");
    return channel;
}

ZrGpuImageProgram *make_program(ZrGpuDevice *gpu, const char *name, int format, int blend,
                                std::initializer_list<int> inputs, bool shadowed = false) {
    const std::string source = program_source(name);
    const std::vector<int> kinds(inputs);
    ZrGpuImageProgram *p = nullptr;
    if (!source.empty())
        p = shadowed ? zr_gpu_image_program_create_shadowed(gpu, source.c_str(), name, format, blend, kinds.data(),
                                                            static_cast<int>(kinds.size()), ZR_GPU_TIMED_REFLECT)
                     : zr_gpu_image_program_create(gpu, source.c_str(), name, format, blend, kinds.data(),
                                                   static_cast<int>(kinds.size()), ZR_GPU_TIMED_REFLECT);
    if (!p)
        zlog_write(log_channel(), ZLOG_WARN, "the pass %s of the reflections cannot be made", name);
    return p;
}

ZrGpuImageCompute *make_compute(ZrGpuDevice *gpu, const char *name, std::initializer_list<int> textures) {
    const std::string source = program_source(name);
    const std::vector<int> kinds(textures);
    return source.empty() ? nullptr
                          : zr_gpu_image_compute_create(gpu, source.c_str(), name, kinds.data(),
                                                        static_cast<int>(kinds.size()), ZR_GPU_TIMED_REFLECT);
}

/* The rows of the matrix from a camera to the world: the inverse of its view matrix, whose element of
 * row i and column j is view[4 j + i], three rows of four. False when it has none. */
bool camera_to_world(const ZrViewCamera &camera, float rows[12]) {
    const float *v = camera.view;
    double a[3][3], inverse[3][3];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            a[i][j] = v[j * 4 + i];
    const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
                       a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                       a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    if (!(std::fabs(det) > 1e-12))
        return false;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            const int i1 = (j + 1) % 3, i2 = (j + 2) % 3, j1 = (i + 1) % 3, j2 = (i + 2) % 3;
            inverse[i][j] = (a[i1][j1] * a[i2][j2] - a[i1][j2] * a[i2][j1]) / det;
        }
    for (int i = 0; i < 3; i++) {
        double t = 0.0;
        for (int j = 0; j < 3; j++) {
            rows[i * 4 + j] = static_cast<float>(inverse[i][j]);
            t += inverse[i][j] * v[12 + j];
        }
        rows[i * 4 + 3] = static_cast<float>(-t);
    }
    return true;
}

/* A texture of the passes, made again when its size or format changes. */
ZrGpuTexture *sized(ZrGpuDevice *gpu, ZrGpuTexture *&t, int width, int height, int format, int usage) {
    width = std::max(width, 1);
    height = std::max(height, 1);
    if (t) {
        int w = 0, h = 0;
        zr_gpu_texture_size(t, &w, &h);
        if (w == width && h == height && zr_gpu_texture_format(t) == format)
            return t;
        zr_gpu_texture_destroy(gpu, t);
    }
    t = zr_gpu_texture_try_create(gpu, width, height, format, usage);
    return t;
}

void free_texture(ZrGpuDevice *gpu, ZrGpuTexture *&t) {
    zr_gpu_texture_destroy(gpu, t);
    t = nullptr;
}

/* A debug view of the last pass (ZOHAR_REFLECT_VIEW): 1 the share of each surface over the dimmed
 * picture, 2 the confidence, 3 the reflection alone; 0 for none. Read once. */
float debug_view_asked() {
    static const float view = [] {
        const char *env = std::getenv("ZOHAR_REFLECT_VIEW");
        return env ? static_cast<float>(std::atoi(env)) : 0.0f;
    }();
    return view;
}

} // namespace

struct State {
    /* The programs (made once, kept while the context lives), the half-size reflections and (for
     * RGBA16F safe-screen compositing or debug views) the copy of the picture that the replace apply
     * pass reads. */
    bool tried = false;
    /* Indexed by [format == RGBA16F][bilateral_ao (0 = single-tap, 1 = 2x2 bilateral)]. */
    bool replace_tried[2][2] = {};
    /* Indexed by [bilateral_ao] for RGBA8 zero-copy hardware ZR_GPU_IMAGE_SCREEN passes. */
    bool screen_tried[2] = {};
    /* The same for the copies of the last pass that read the shadow map, which are built only once
     * a caller asks for them. */
    bool replace_shadowed_tried[2][2] = {}, screen_shadowed_tried[2] = {};
    ZrGpuImageCompute *cs_env = nullptr;
    ZrGpuImageProgram *trace = nullptr, *filter = nullptr;
    ZrGpuImageProgram *apply[2][2] = {}, *apply_shadowed[2][2] = {};
    ZrGpuImageProgram *apply_screen[2] = {}, *apply_shadowed_screen[2] = {};
    ZrGpuTexture *traced = nullptr, *filtered = nullptr, *before = nullptr;
    ZrGpuTexture *env_probe = nullptr, *white = nullptr;
};

std::string program_source(const char *name) {
    const std::string all = zr_gpu_shader_reflect;
    const std::string marker = "// ---- program ";
    const std::string shared_marker = "// ---- shared ";
    auto next_section = [&](size_t from) {
        const size_t a = all.find(marker, from);
        const size_t b = all.find(shared_marker, from);
        return std::min(a, b);
    };
    const size_t first = next_section(0);
    const size_t at = all.find(marker + name + "\n");
    if (first == std::string::npos || at == std::string::npos)
        return std::string();
    size_t end = next_section(at + marker.size());
    if (end == std::string::npos)
        end = all.size();
    std::string out = all.substr(0, first);
    if (std::strstr(name, "shadowed") != nullptr) {
        const size_t shared = all.find(shared_marker + "reflect_shadow\n");
        if (shared != std::string::npos) {
            size_t shared_end = next_section(shared + shared_marker.size());
            if (shared_end == std::string::npos)
                shared_end = all.size();
            out += all.substr(shared, shared_end - shared);
        }
    }
    out += all.substr(at, end - at);
    return out;
}

State *create() {
    return new State();
}

void release(ZrGpuDevice *gpu, State *s) {
    if (!s)
        return;
    free_texture(gpu, s->traced);
    free_texture(gpu, s->filtered);
    free_texture(gpu, s->before);
    free_texture(gpu, s->env_probe);
    free_texture(gpu, s->white);
}

void destroy(ZrGpuDevice *gpu, State *s) {
    if (!s)
        return;
    release(gpu, s);
    zr_gpu_image_compute_destroy(gpu, s->cs_env);
    zr_gpu_image_program_destroy(gpu, s->trace);
    zr_gpu_image_program_destroy(gpu, s->filter);
    for (int f = 0; f < 2; f++) {
        for (int ao = 0; ao < 2; ao++) {
            zr_gpu_image_program_destroy(gpu, s->apply[f][ao]);
            zr_gpu_image_program_destroy(gpu, s->apply_shadowed[f][ao]);
        }
    }
    for (int ao = 0; ao < 2; ao++) {
        zr_gpu_image_program_destroy(gpu, s->apply_screen[ao]);
        zr_gpu_image_program_destroy(gpu, s->apply_shadowed_screen[ao]);
    }
    delete s;
}

bool view_projection(const ZrViewParams &view, int width, int height, int space_width, Projection *out) {
    const ZrViewCamera &camera = view.camera;
    if (!(camera.flags & ZR_VIEW_CAMERA_VALID) || !(camera.guard > 0.0f) || !(camera.tan_half_fov > 0.0f) ||
        space_width <= 0)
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

void mirror_ray(const float point[3], const float normal[3], float out[3]) {
    const float lp = std::sqrt(point[0] * point[0] + point[1] * point[1] + point[2] * point[2]);
    const float ln = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
    if (!(lp > 0.0f) || !(ln > 0.0f)) {
        out[0] = out[1] = out[2] = 0.0f;
        return;
    }
    float v[3], n[3];
    for (int k = 0; k < 3; k++) {
        v[k] = point[k] / lp;
        n[k] = normal[k] / ln;
    }
    float d = v[0] * n[0] + v[1] * n[1] + v[2] * n[2];
    if (d > 0.0f) {
        for (float &x : n)
            x = -x;
        d = -d;
    }
    for (int k = 0; k < 3; k++)
        out[k] = v[k] - 2.0f * d * n[k];
}

bool prepare(ZrGpuDevice *gpu, State *s, int target_fmt, bool occ_bilateral, bool shadowed) {
    if (!gpu || !s)
        return false;
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    const int ao_idx = occ_bilateral ? 1 : 0;
    /* RGBA16F targets (both HDR and Classic) use read-modify-write safe-screen via a target copy so
     * [0, 1] matches Classic SCREEN identically without HDR ADD over-brightening or dst > 1 subtraction. */
    const bool use_replace = debug_view_asked() > 0.5f || fmt_idx == 1;
    ZrGpuImageProgram *const *base_apply = use_replace ? &s->apply[fmt_idx][ao_idx] : &s->apply_screen[ao_idx];
    bool &shadowed_tried = use_replace ? s->replace_shadowed_tried[fmt_idx][ao_idx] : s->screen_shadowed_tried[ao_idx];
    /* Nothing left to try for this target, occlusion and shadows: the case of every call but the
     * first. */
    if (s->tried && (use_replace ? s->replace_tried[fmt_idx][ao_idx] : s->screen_tried[ao_idx]) &&
        (!shadowed || shadowed_tried))
        return s->trace && s->filter && *base_apply;
    const int made_before = zr_gpu_image_program_count(gpu);
    const auto start = std::chrono::steady_clock::now();
    /* The copy that reads the shadow map, only for a caller that has one: without it the copy is
     * never drawn, and the first question whether the device draws shadow maps builds the programs
     * of that test (a caller with dynamic shadows has had the answer from zr_scene_set_shadows). */
    const bool make_shadowed = shadowed && !shadowed_tried && zr_gpu_shadows_supported(gpu);
    if (shadowed)
        shadowed_tried = true;
    if (!s->tried) {
        s->tried = true;
        s->cs_env = make_compute(gpu, "cs_reflect_env",
                                 {ZR_GPU_IMAGE_FLOAT, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_STORAGE_RGBA16F});
        s->trace = make_program(gpu, "reflect_trace", ZR_GPU_FORMAT_RGBA16F, ZR_GPU_IMAGE_REPLACE,
                                {ZR_GPU_IMAGE_DEPTH, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_FLOAT,
                                 ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_FLOAT});
        s->filter = make_program(gpu, "reflect_filter_normal", ZR_GPU_FORMAT_RGBA16F, ZR_GPU_IMAGE_REPLACE,
                                 {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_DEPTH, ZR_GPU_IMAGE_UNFILTERED,
                                  ZR_GPU_IMAGE_UNFILTERED});
    }
    if (use_replace && !s->replace_tried[fmt_idx][ao_idx]) {
        s->replace_tried[fmt_idx][ao_idx] = true;
        if (occ_bilateral)
            s->apply[fmt_idx][1] =
                make_program(gpu, "reflect_apply_ao", target_fmt, ZR_GPU_IMAGE_REPLACE,
                             {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_DEPTH, ZR_GPU_IMAGE_UNFILTERED,
                              ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED});
        else
            s->apply[fmt_idx][0] =
                make_program(gpu, "reflect_apply", target_fmt, ZR_GPU_IMAGE_REPLACE,
                             {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_DEPTH, ZR_GPU_IMAGE_UNFILTERED,
                              ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_FLOAT});
    }
    if (use_replace && make_shadowed) {
        if (occ_bilateral)
            s->apply_shadowed[fmt_idx][1] = make_program(
                gpu, "reflect_apply_shadowed_ao", target_fmt, ZR_GPU_IMAGE_REPLACE,
                {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_DEPTH, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED,
                 ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED},
                true);
        else
            s->apply_shadowed[fmt_idx][0] =
                make_program(gpu, "reflect_apply_shadowed", target_fmt, ZR_GPU_IMAGE_REPLACE,
                             {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_DEPTH, ZR_GPU_IMAGE_UNFILTERED,
                              ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_FLOAT},
                             true);
    }
    if (!use_replace && !s->screen_tried[ao_idx]) {
        s->screen_tried[ao_idx] = true;
        if (occ_bilateral)
            s->apply_screen[1] =
                make_program(gpu, "reflect_apply_screen_ao", target_fmt, ZR_GPU_IMAGE_SCREEN,
                             {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_DEPTH, ZR_GPU_IMAGE_UNFILTERED,
                              ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED});
        else
            s->apply_screen[0] = make_program(
                gpu, "reflect_apply_screen", target_fmt, ZR_GPU_IMAGE_SCREEN,
                {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_DEPTH, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_FLOAT});
    }
    if (!use_replace && make_shadowed) {
        if (occ_bilateral)
            s->apply_shadowed_screen[1] =
                make_program(gpu, "reflect_apply_shadowed_screen_ao", target_fmt, ZR_GPU_IMAGE_SCREEN,
                             {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_DEPTH, ZR_GPU_IMAGE_UNFILTERED,
                              ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED},
                             true);
        else
            s->apply_shadowed_screen[0] =
                make_program(gpu, "reflect_apply_shadowed_screen", target_fmt, ZR_GPU_IMAGE_SCREEN,
                             {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_DEPTH, ZR_GPU_IMAGE_UNFILTERED,
                              ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_FLOAT},
                             true);
    }
    /* One line for a call that built something; the line's own frame number tells which frame
     * waited for it. A program that could not be built has its warnings already, from make_program
     * and the device layer. */
    const int built = zr_gpu_image_program_count(gpu) - made_before;
    if (built > 0)
        zlog_write(log_channel(), ZLOG_INFO, "the programs of the reflections built: %d in %.0f ms", built,
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    return s->trace && s->filter && *base_apply;
}

bool reflect(ZrGpuDevice *gpu, State *s, const Inputs &in) {
    if (!gpu || !s || !in.target || !in.depth || !in.reflect || !in.normal)
        return false;
    const ZrViewParams &view = in.view;
    ZrViewDepthMapping mapping;
    if (!zr_views_depth_mapping(view.clip_matrix, view.screen_scale[2], view.screen_offset[2], &mapping) ||
        !mapping.linear)
        return false;
    Projection projection;
    if (!view_projection(view, in.width, in.height, in.space_width, &projection))
        return false;
    const float debug_view = debug_view_asked();
    const bool debug = debug_view > 0.5f;
    const int target_fmt = zr_gpu_texture_format(in.target);
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    const bool occ_bilateral = in.occlusion != nullptr && in.occlusion_distance != nullptr;
    const int ao_idx = occ_bilateral ? 1 : 0;
    const bool use_replace = debug || fmt_idx == 1;
    if (!prepare(gpu, s, target_fmt, occ_bilateral, in.shadow != nullptr))
        return false;
    ZrGpuImageProgram *base_apply = use_replace ? s->apply[fmt_idx][ao_idx] : s->apply_screen[ao_idx];
    if (!s->white) {
        s->white = zr_gpu_texture_try_create(gpu, 1, 1, ZR_GPU_FORMAT_RGBA8,
                                             ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
        if (s->white) {
            const uint8_t px[4] = {255, 255, 255, 255};
            zr_gpu_texture_write(gpu, s->white, 0, 0, 1, 1, px);
        }
    }
    if (!s->white)
        return false;
    ZrGpuTexture *env_probe = nullptr;
    if (s->cs_env)
        env_probe = sized(gpu, s->env_probe, kEnvWidth, kEnvHeight, ZR_GPU_FORMAT_RGBA16F,
                          ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_STORAGE);
    const int base_h = in.base_height > 0 ? in.base_height : in.height;
    const int step = std::max(
        2, static_cast<int>(std::lround(2.0 * static_cast<double>(in.height) / static_cast<double>(base_h))));
    const int hw = (in.width + step - 1) / step, hh = (in.height + step - 1) / step;
    ZrGpuTexture *traced = sized(gpu, s->traced, hw, hh, ZR_GPU_FORMAT_RGBA16F,
                                 ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED);
    ZrGpuTexture *filtered = sized(gpu, s->filtered, hw, hh, ZR_GPU_FORMAT_RGBA16F,
                                   ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED);
    /* The region of the view in pixels of the target: its visible window within the target and its
     * scissor. */
    const float to_x = static_cast<float>(in.width) / static_cast<float>(in.space_width);
    const float to_y = static_cast<float>(in.height) / static_cast<float>(ZR_GAME_HEIGHT);
    float region[4] = {projection.centre[0] - projection.half[0], projection.centre[1] - projection.half[1],
                       projection.centre[0] + projection.half[0], projection.centre[1] + projection.half[1]};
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
    if (!(region[2] > region[0] && region[3] > region[1]))
        return false;
    const int rect[4] = {static_cast<int>(std::floor(region[0])), static_cast<int>(std::floor(region[1])),
                         static_cast<int>(std::ceil(region[2] - region[0])) + 1,
                         static_cast<int>(std::ceil(region[3] - region[1])) + 1};
    const bool full_screen = rect[0] <= 0 && rect[1] <= 0 && rect[0] + rect[2] >= in.width &&
                             rect[1] + rect[3] >= in.height;
    bool scratch_matches = false;
    if (in.swap_scratch && *in.swap_scratch && zr_gpu_texture_format(*in.swap_scratch) == target_fmt) {
        int sw = 0, sh = 0;
        zr_gpu_texture_size(*in.swap_scratch, &sw, &sh);
        scratch_matches = (sw == in.width && sh == in.height);
    }
    const bool swap_replace = use_replace && full_screen && scratch_matches && in.target_swap &&
                              *in.target_swap == in.target;
    ZrGpuTexture *before = nullptr;
    if (use_replace) {
        if (swap_replace) {
            if (s->before)
                free_texture(gpu, s->before);
            before = in.target;
        } else if (scratch_matches) {
            if (s->before)
                free_texture(gpu, s->before);
            before = *in.swap_scratch;
            zr_gpu_copy(gpu, in.target, before);
        } else {
            before = sized(gpu, s->before, in.width, in.height, target_fmt,
                           ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST |
                               ZR_GPU_USAGE_COPY_SOURCE);
            if (before)
                zr_gpu_copy(gpu, in.target, before);
        }
    } else if (s->before) {
        free_texture(gpu, s->before);
    }
    if (!traced || !filtered || (use_replace && !before))
        return false;

    float to_world[12] = {};
    const bool has_to_world = camera_to_world(view.camera, to_world);
    ZrGpuTexture *picture_src = use_replace ? before : in.target;
    bool env_active = false;
    if (s->cs_env && env_probe && has_to_world) {
        float e[32] = {};
        for (int k = 0; k < 4; k++)
            e[k] = region[k];
        e[4] = projection.centre[0];
        e[5] = projection.centre[1];
        e[6] = projection.pixel[0];
        e[7] = projection.pixel[1];
        e[8] = static_cast<float>(in.width);
        e[9] = static_cast<float>(in.height);
        std::memcpy(&e[12], to_world, sizeof(to_world));
        ZrGpuTexture *env_textures[3] = {picture_src, in.normal, env_probe};
        env_active = zr_gpu_image_compute_dispatch(gpu, s->cs_env, env_textures, e, sizeof(e),
                                                   static_cast<uint32_t>(kEnvWidth / 8),
                                                   static_cast<uint32_t>(kEnvHeight / 8), 1);
    }

    float t[32] = {};
    t[0] = mapping.k;
    t[1] = mapping.c;
    t[2] = static_cast<float>(in.width);
    t[3] = static_cast<float>(in.height);
    t[4] = projection.centre[0];
    t[5] = projection.centre[1];
    t[6] = projection.pixel[0];
    t[7] = projection.pixel[1];
    for (int k = 0; k < 4; k++)
        t[8 + k] = region[k];
    /* The 3 rows of the world-to-camera rotation (camera.view is column-major). */
    const float *v = view.camera.view;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            t[12 + i * 4 + j] = v[j * 4 + i];
    t[24] = kReach;
    t[25] = 0.15f;  /* the thickness of a surface at distance 0 */
    t[26] = 0.02f;  /* and its growth per unit of distance */
    t[27] = static_cast<float>(kSteps);
    t[28] = 0.012f; /* the spread of the colour per unit of the ray's length */
    t[29] = 0.08f;  /* the share of the view's size over which the edges fade */
    t[30] = static_cast<float>(step);
    t[31] = env_active ? 1.0f : 0.0f;
    const float inv_step = 1.0f / static_cast<float>(step);
    const int half_rect[4] = {static_cast<int>(std::floor(region[0] * inv_step)),
                              static_cast<int>(std::floor(region[1] * inv_step)),
                              static_cast<int>(std::ceil((region[2] - region[0]) * inv_step)) + 1,
                              static_cast<int>(std::ceil((region[3] - region[1]) * inv_step)) + 1};
    const int min_qx = std::clamp(half_rect[0], 0, hw - 1);
    const int min_qy = std::clamp(half_rect[1], 0, hh - 1);
    const int max_qx = std::clamp(half_rect[0] + half_rect[2] - 1, min_qx, hw - 1);
    const int max_qy = std::clamp(half_rect[1] + half_rect[3] - 1, min_qy, hh - 1);
    ZrGpuTexture *trace_inputs[5] = {in.depth, in.reflect, picture_src, in.normal, env_active ? env_probe : s->white};
    zr_gpu_image_pass_rect(gpu, s->trace, traced, trace_inputs, t, sizeof(t), half_rect);
    float f[8] = {mapping.k,
                  mapping.c,
                  static_cast<float>(step),
                  0.0f,
                  static_cast<float>(min_qx),
                  static_cast<float>(min_qy),
                  static_cast<float>(max_qx + 1),
                  static_cast<float>(max_qy + 1)};
    ZrGpuTexture *filter_inputs[4] = {traced, in.depth, in.reflect, in.normal};
    zr_gpu_image_pass_rect(gpu, s->filter, filtered, filter_inputs, f, sizeof(f), half_rect);

    ZrGpuImageProgram *shadowed_program =
        use_replace ? s->apply_shadowed[fmt_idx][ao_idx] : s->apply_shadowed_screen[ao_idx];
    const bool shadowed = shadowed_program && in.shadow && in.shadow->cascades > 0 &&
                          in.shadow->receive.darkness > 0.0f && has_to_world;
    float a[32] = {};
    a[0] = mapping.k;
    a[1] = mapping.c;
    a[2] = std::clamp(in.strength, 0.0f, 2.0f);
    a[3] = static_cast<float>(step);
    a[4] = debug ? debug_view : 0.0f;
    a[5] = in.dither ? 1.0f : 0.0f;
    a[6] = shadowed ? 1.0f : 0.0f;
    a[7] = shadowed ? in.shadow->receive.darkness : 0.0f;
    a[8] = projection.centre[0];
    a[9] = projection.centre[1];
    a[10] = projection.pixel[0];
    a[11] = projection.pixel[1];
    if (shadowed)
        std::memcpy(&a[12], to_world, sizeof(to_world));
    a[24] = static_cast<float>(min_qx);
    a[25] = static_cast<float>(min_qy);
    a[26] = static_cast<float>(max_qx + 1);
    a[27] = static_cast<float>(max_qy + 1);
    a[28] = in.hdr ? 1.0f : 0.0f;
    a[29] = occ_bilateral ? 1.0f : 0.0f;
    a[30] = in.occlusion_d > 1 ? static_cast<float>(in.occlusion_d) : 0.0f;
    ZrGpuTexture *occ_tex = in.occlusion ? in.occlusion : s->white;
    if (use_replace) {
        ZrGpuTexture *dst = swap_replace ? *in.swap_scratch : in.target;
        if (swap_replace) {
            int spw = 0, sph = 0;
            zr_gpu_texture_space(in.target, &spw, &sph);
            zr_gpu_texture_set_space(dst, spw, sph);
        }
        bool ok = false;
        if (shadowed) {
            if (occ_bilateral) {
                ZrGpuTexture *apply_inputs[7] = {filtered,  in.depth,     in.reflect,           before,
                                                 in.normal, in.occlusion, in.occlusion_distance};
                ok = zr_gpu_image_pass_rect(gpu, shadowed_program, dst, apply_inputs, a, sizeof(a), rect);
            } else {
                ZrGpuTexture *apply_inputs[6] = {filtered, in.depth, in.reflect, before, in.normal, occ_tex};
                ok = zr_gpu_image_pass_rect(gpu, shadowed_program, dst, apply_inputs, a, sizeof(a), rect);
            }
        } else if (occ_bilateral) {
            ZrGpuTexture *apply_inputs[6] = {filtered, in.depth, in.reflect, before, in.occlusion,
                                             in.occlusion_distance};
            ok = zr_gpu_image_pass_rect(gpu, base_apply, dst, apply_inputs, a, sizeof(a), rect);
        } else {
            ZrGpuTexture *apply_inputs[5] = {filtered, in.depth, in.reflect, before, occ_tex};
            ok = zr_gpu_image_pass_rect(gpu, base_apply, dst, apply_inputs, a, sizeof(a), rect);
        }
        if (ok && swap_replace)
            std::swap(*in.target_swap, *in.swap_scratch);
        return ok;
    }
    if (shadowed) {
        if (occ_bilateral) {
            ZrGpuTexture *apply_inputs[6] = {filtered, in.depth, in.reflect, in.normal, in.occlusion,
                                             in.occlusion_distance};
            return zr_gpu_image_pass_rect(gpu, shadowed_program, in.target, apply_inputs, a, sizeof(a), rect);
        }
        ZrGpuTexture *apply_inputs[5] = {filtered, in.depth, in.reflect, in.normal, occ_tex};
        return zr_gpu_image_pass_rect(gpu, shadowed_program, in.target, apply_inputs, a, sizeof(a), rect);
    }
    if (occ_bilateral) {
        ZrGpuTexture *apply_inputs[5] = {filtered, in.depth, in.reflect, in.occlusion, in.occlusion_distance};
        return zr_gpu_image_pass_rect(gpu, base_apply, in.target, apply_inputs, a, sizeof(a), rect);
    }
    ZrGpuTexture *apply_inputs[4] = {filtered, in.depth, in.reflect, occ_tex};
    return zr_gpu_image_pass_rect(gpu, base_apply, in.target, apply_inputs, a, sizeof(a), rect);
}

} // namespace zr_reflect
