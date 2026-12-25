/* Optional cinematic HDR post-processing passes (zr_cinema.h): physical HDR depth-of-field bokeh
 * and compact anamorphic lens flare. Compute-first pipeline running on the RGBA16F game target
 * before tone mapping and before ZR_LAYER_INTERFACE. */
#include "zr_cinema.h"

#include "zr_picture.h"

#include "zohar/zlog.h"
#include "zohar/zr_phone.h"
#include "zohar/zr_views.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <vector>

extern const char zr_gpu_shader_cinema[];

namespace zr_cinema {

namespace {

int log_channel() {
    static int channel = zlog_channel("render.cinema");
    return channel;
}

const int kStorageUsage = ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_STORAGE;
const int kScratchUsage =
    ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_STORAGE | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_COPY_DEST;

struct ViewProjection {
    float centre[2] = {}, pixel[2] = {}, half[2] = {};
};

bool compute_view_projection(const ZrViewParams &view, int width, int height, int space_width, ViewProjection *out) {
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

void free_texture(ZrGpuDevice *gpu, ZrGpuTexture *&t) {
    zr_gpu_texture_destroy(gpu, t);
    t = nullptr;
}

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

ZrGpuImageCompute *make_compute(ZrGpuDevice *gpu, const char *name, std::initializer_list<int> textures) {
    const std::string source = program_source(name);
    const std::vector<int> kinds(textures);
    ZrGpuImageCompute *c =
        source.empty() ? nullptr
                       : zr_gpu_image_compute_create(gpu, source.c_str(), name, kinds.data(),
                                                     static_cast<int>(kinds.size()), ZR_GPU_TIMED_GLOW);
    if (!c)
        zlog_write(log_channel(), ZLOG_WARN, "the cinema compute pass %s cannot be made", name);
    return c;
}

uint32_t groups_of(int dim, int size) {
    return static_cast<uint32_t>((std::max(dim, 1) + size - 1) / size);
}

/* The size of the depth of field's blur: a half, a third or a quarter of the picture's. Only the far background is
 * blurred, so a phone takes a third from 600 lines up. ZOHAR_DOF_DIV=2 to 4 overrides it. */
int dof_divisor(int height) {
    static const int asked = [] {
        const char *value = std::getenv("ZOHAR_DOF_DIV");
        return value ? std::atoi(value) : 0;
    }();
    if (asked >= 2 && asked <= 4)
        return asked;
    const int own = height > 1620 ? 4 : (height > 1080 ? 3 : 2);
    static const bool phone = zr_phone_ways();
    return phone && height >= 600 ? std::max(own, 3) : own;
}

} // namespace

bool composite_draws() {
    static const bool draws = zr_phone_way("ZOHAR_COMPOSITE_DRAWS");
    return draws;
}

std::string program_source(const char *name) {
    if (!name || !name[0])
        return std::string();
    const std::string all = zr_gpu_shader_cinema;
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
    return all.substr(0, first) + all.substr(at, end - at);
}

struct State {
    /* Depth-of-field bokeh pipelines and adaptive-res + 1x1 focus textures. */
    bool dof_tried = false;
    ZrGpuImageCompute *cs_dof_autofocus = nullptr;
    ZrGpuImageCompute *cs_dof_coc = nullptr;
    ZrGpuImageCompute *cs_dof_bokeh = nullptr;
    ZrGpuTexture *dof_coc = nullptr;
    ZrGpuTexture *dof_bokeh = nullptr;
    ZrGpuTexture *dof_focus[2] = {};
    ZrGpuTexture *dummy_base = nullptr;
    int dof_focus_idx = 0;
    bool dof_focus_valid = false;

    /* Anamorphic lens flare pipelines and quarter-res textures. */
    bool flare_tried = false;
    ZrGpuImageCompute *cs_flare_extract = nullptr;
    ZrGpuImageCompute *cs_flare_streak = nullptr;
    ZrGpuTexture *flare_a = nullptr;
    ZrGpuTexture *flare_b = nullptr;

    /* Fused full-res composite + optional tone mapping pipeline and fallback scratch target. */
    bool comp_tried = false;
    ZrGpuImageCompute *cs_cinema_composite = nullptr;
    ZrGpuImageProgram *cinema_composite = nullptr; /* in its place where composite_draws */
    ZrGpuTexture *dummy_16f = nullptr;
    ZrGpuTexture *scratch = nullptr;
    uint32_t scratch_idle = 0;

    /* Temporal camera history for smooth focus pull and cut detection. */
    bool camera_valid = false;
    ZrViewCamera camera_before = {};
    uint64_t last_frame = 0;
};

namespace {

void release_dof(ZrGpuDevice *gpu, State *s) {
    free_texture(gpu, s->dof_coc);
    free_texture(gpu, s->dof_bokeh);
    free_texture(gpu, s->dof_focus[0]);
    free_texture(gpu, s->dof_focus[1]);
    free_texture(gpu, s->dummy_base);
    s->dof_focus_idx = 0;
    s->dof_focus_valid = false;
}

void release_flare(ZrGpuDevice *gpu, State *s) {
    free_texture(gpu, s->flare_a);
    free_texture(gpu, s->flare_b);
}

void ensure_dof_programs(ZrGpuDevice *gpu, State *s) {
    if (s->dof_tried)
        return;
    s->dof_tried = true;
    const int F = ZR_GPU_IMAGE_FLOAT;
    const int U = ZR_GPU_IMAGE_UNFILTERED;
    const int D = ZR_GPU_IMAGE_DEPTH;
    const int S16 = ZR_GPU_IMAGE_STORAGE_RGBA16F;
    s->cs_dof_autofocus = make_compute(gpu, "cs_dof_autofocus", {D, U, U, S16});
    s->cs_dof_coc = make_compute(gpu, "cs_dof_coc", {U, D, U, S16});
    s->cs_dof_bokeh = make_compute(gpu, "cs_dof_bokeh", {F, U, S16});
}

void ensure_flare_programs(ZrGpuDevice *gpu, State *s) {
    if (s->flare_tried)
        return;
    s->flare_tried = true;
    const int F = ZR_GPU_IMAGE_FLOAT;
    const int S16 = ZR_GPU_IMAGE_STORAGE_RGBA16F;
    s->cs_flare_extract = make_compute(gpu, "cs_flare_extract", {F, S16});
    s->cs_flare_streak = make_compute(gpu, "cs_flare_streak", {F, S16});
}

void ensure_composite_programs(ZrGpuDevice *gpu, State *s) {
    if (s->comp_tried)
        return;
    s->comp_tried = true;
    const int F = ZR_GPU_IMAGE_FLOAT;
    const int U = ZR_GPU_IMAGE_UNFILTERED;
    const int D = ZR_GPU_IMAGE_DEPTH;
    const int S16 = ZR_GPU_IMAGE_STORAGE_RGBA16F;
    if (composite_draws()) {
        const std::string source = program_source("cs_cinema_composite");
        const int kinds[5] = {U, D, F, U, F};
        s->cinema_composite = source.empty() ? nullptr
                                             : zr_gpu_image_program_create(gpu, source.c_str(), "cinema_composite",
                                                                           ZR_GPU_FORMAT_RGBA16F, ZR_GPU_IMAGE_REPLACE,
                                                                           kinds, 5, ZR_GPU_TIMED_GLOW);
        if (!s->cinema_composite)
            zlog_write(log_channel(), ZLOG_WARN, "the cinema composite pass cannot be made");
        return;
    }
    s->cs_cinema_composite = make_compute(gpu, "cs_cinema_composite", {U, D, F, U, F, S16});
}

} // namespace

int prepare(ZrGpuDevice *gpu, State *s, bool dof, bool lens_flare, bool (*between)(void *user), void *user) {
    if (!gpu || !s || (!dof && !lens_flare))
        return 0;
    const int start = zr_gpu_image_program_count(gpu);
    auto step = [&](auto fn) {
        const int before = zr_gpu_image_program_count(gpu);
        fn();
        if (zr_gpu_image_program_count(gpu) != before && between && !between(user))
            return false;
        return true;
    };
    if (dof && !step([&] { ensure_dof_programs(gpu, s); }))
        return zr_gpu_image_program_count(gpu) - start;
    if (lens_flare && !step([&] { ensure_flare_programs(gpu, s); }))
        return zr_gpu_image_program_count(gpu) - start;
    step([&] { ensure_composite_programs(gpu, s); });
    return zr_gpu_image_program_count(gpu) - start;
}

State *create() {
    return new State();
}

void release(ZrGpuDevice *gpu, State *s) {
    if (!s)
        return;
    release_dof(gpu, s);
    release_flare(gpu, s);
    free_texture(gpu, s->dummy_16f);
    free_texture(gpu, s->scratch);
    s->scratch_idle = 0;
    s->camera_valid = false;
    s->last_frame = 0;
}

void destroy(ZrGpuDevice *gpu, State *s) {
    if (!s)
        return;
    release(gpu, s);
    for (ZrGpuImageCompute *c : {s->cs_dof_autofocus, s->cs_dof_coc, s->cs_dof_bokeh, s->cs_flare_extract,
                                 s->cs_flare_streak, s->cs_cinema_composite})
        zr_gpu_image_compute_destroy(gpu, c);
    zr_gpu_image_program_destroy(gpu, s->cinema_composite);
    delete s;
}

bool has_textures(const State *s) {
    if (!s)
        return false;
    const ZrGpuTexture *all[] = {s->dof_coc, s->dof_bokeh, s->dof_focus[0], s->dof_focus[1], s->dummy_base,
                                 s->flare_a, s->flare_b,   s->dummy_16f,    s->scratch};
    for (const ZrGpuTexture *t : all) {
        if (t)
            return true;
    }
    return false;
}

bool apply(ZrGpuDevice *gpu, State *s, const Inputs &in) {
    if (!gpu || !s || !in.target)
        return false;
    const bool dof_on = in.dof != ZR_DOF_OFF;
    const bool flare_on = in.lens_flare;
    if (!dof_on && !flare_on) {
        release(gpu, s);
        return false;
    }
    if (zr_gpu_texture_format(in.target) != ZR_GPU_FORMAT_RGBA16F)
        return false;

    int w = in.width, h = in.height;
    if (w <= 0 || h <= 0)
        zr_gpu_texture_size(in.target, &w, &h);
    if (w <= 0 || h <= 0)
        return false;
    const int space_w = in.space_width > 0 ? in.space_width : ZR_GAME_WIDTH;

    /* Release textures of any sub-effect that was turned off. */
    if (!dof_on)
        release_dof(gpu, s);
    if (!flare_on)
        release_flare(gpu, s);

    /* Extract 3D view depth mapping, projection, active region and camera continuity when available. */
    ZrViewDepthMapping mapping = {};
    ViewProjection proj = {};
    bool view_ok = false;
    float region[4] = {0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)};
    bool letterbox = false;
    if (in.view_valid && in.depth) {
        if (compute_view_projection(in.view, w, h, space_w, &proj) &&
            zr_views_depth_mapping(in.view.clip_matrix, in.view.screen_scale[2], in.view.screen_offset[2], &mapping) &&
            mapping.linear) {
            view_ok = true;
            const float to_x = static_cast<float>(w) / static_cast<float>(space_w);
            const float to_y = static_cast<float>(h) / static_cast<float>(ZR_GAME_HEIGHT);
            region[0] = std::clamp(proj.centre[0] - proj.half[0], 0.0f, static_cast<float>(w));
            region[1] = std::clamp(proj.centre[1] - proj.half[1], 0.0f, static_cast<float>(h));
            region[2] = std::clamp(proj.centre[0] + proj.half[0], 0.0f, static_cast<float>(w));
            region[3] = std::clamp(proj.centre[1] + proj.half[1], 0.0f, static_cast<float>(h));
            if (in.view.scissor[2] > 0 && in.view.scissor[3] > 0) {
                region[0] = std::max(region[0], in.view.scissor[0] * to_x);
                region[1] = std::max(region[1], in.view.scissor[1] * to_y);
                region[2] = std::min(region[2], (in.view.scissor[0] + in.view.scissor[2]) * to_x);
                region[3] = std::min(region[3], (in.view.scissor[1] + in.view.scissor[3]) * to_y);
            }
            const float reg_h = std::max(region[3] - region[1], 0.0f);
            letterbox = reg_h > 1.0f && reg_h < static_cast<float>(h) * 0.88f;
        }
    }

    const bool frame_skipped = in.frame != 0 && s->last_frame != 0 && in.frame != s->last_frame + 1;
    const bool cut_from_prev =
        view_ok && s->camera_valid && (frame_skipped || !zr_picture::camera_continues(s->camera_before, in.view.camera));
    const bool history_cut = !view_ok || !s->camera_valid || cut_from_prev;
    const float dt = 1.0f / static_cast<float>(std::clamp(in.picture_rate > 0 ? in.picture_rate : 30, 15, 240));

    bool dof_ran = false;
    int dof_hw = 0, dof_hh = 0;
    const int dof_div = dof_divisor(h);
    float dof_max_coc = 0.0f, dof_aperture = 0.0f;
    float dof_uv_bounds[4] = {};

    /* ---- 1. Depth of Field Bokeh HDR (#8) ---- */
    if (dof_on && view_ok && in.depth) {
        ensure_dof_programs(gpu, s);
        if (s->cs_dof_autofocus && s->cs_dof_coc && s->cs_dof_bokeh) {
            const int hw = std::max(1, (w + dof_div - 1) / dof_div);
            const int hh = std::max(1, (h + dof_div - 1) / dof_div);
            ZrGpuTexture *coc = sized(gpu, s->dof_coc, hw, hh, ZR_GPU_FORMAT_RGBA16F, kStorageUsage);
            ZrGpuTexture *bokeh = sized(gpu, s->dof_bokeh, hw, hh, ZR_GPU_FORMAT_RGBA16F, kStorageUsage);
            ZrGpuTexture *f0 = sized(gpu, s->dof_focus[0], 1, 1, ZR_GPU_FORMAT_RGBA16F, kStorageUsage);
            ZrGpuTexture *f1 = sized(gpu, s->dof_focus[1], 1, 1, ZR_GPU_FORMAT_RGBA16F, kStorageUsage);
            ZrGpuTexture *base_tex = in.base;
            if (!base_tex) {
                if (!s->dummy_base) {
                    s->dummy_base = zr_gpu_texture_try_create(gpu, 1, 1, ZR_GPU_FORMAT_RGBA8,
                                                              ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
                    if (s->dummy_base) {
                        const uint8_t zero[4] = {0, 0, 0, 0};
                        zr_gpu_texture_write(gpu, s->dummy_base, 0, 0, 1, 1, zero);
                    }
                }
                base_tex = s->dummy_base;
            }
            if (coc && bokeh && f0 && f1 && base_tex) {
                const int prev_f = s->dof_focus_idx;
                const int curr_f = prev_f ^ 1;
                const bool narrow_fov = in.view.camera.tan_half_fov > 0.0f && in.view.camera.tan_half_fov < 0.34f;
                const float cutscene_hint = (letterbox || narrow_fov) ? 1.0f : 0.0f;
                const bool dof_cut = history_cut || !s->dof_focus_valid;

                /* Smart auto-focus (single 8x8 workgroup). */
                float af[64] = {};
                af[0] = mapping.k;
                af[1] = mapping.c;
                af[2] = static_cast<float>(w);
                af[3] = static_cast<float>(h);
                af[4] = region[0];
                af[5] = region[1];
                af[6] = region[2];
                af[7] = region[3];
                af[8] = dof_cut ? 1.0f : 0.0f;
                af[9] = dt;
                af[10] = static_cast<float>(in.dof);
                af[11] = cutscene_hint;
                ZrGpuTexture *af_tex[4] = {in.depth, base_tex, s->dof_focus[prev_f], s->dof_focus[curr_f]};
                zr_gpu_image_compute_dispatch(gpu, s->cs_dof_autofocus, af_tex, af, sizeof(af), 1, 1, 1);
                s->dof_focus_idx = curr_f;
                s->dof_focus_valid = true;

                /* Scale bokeh gently with resolution (480p through 4K) for subtle, far-background depth. */
                const float res_scale = std::clamp(static_cast<float>(h) / 720.0f, 0.75f, 3.0f);
                const float max_coc = 2.6f * res_scale;
                const float aperture = 3.2f * res_scale;

                /* Adaptive-res CoC + foreground-safe HDR color preparation (~480-540p cap at 1440p/4K). */
                float cp[64] = {};
                cp[0] = mapping.k;
                cp[1] = mapping.c;
                cp[2] = static_cast<float>(w);
                cp[3] = static_cast<float>(h);
                cp[4] = region[0];
                cp[5] = region[1];
                cp[6] = region[2];
                cp[7] = region[3];
                cp[8] = max_coc;
                cp[9] = aperture;
                cp[10] = static_cast<float>(dof_div);
                ZrGpuTexture *c_tex[4] = {in.target, in.depth, s->dof_focus[curr_f], coc};
                zr_gpu_image_compute_dispatch(gpu, s->cs_dof_coc, c_tex, cp, sizeof(cp), groups_of(hw, 16),
                                              groups_of(hh, 16), 1);

                /* Physical circular bokeh gather (UV bounds inset to valid coc_tex centers). */
                const float inv_ddiv = 1.0f / static_cast<float>(dof_div);
                const float half_cell = 0.5f * static_cast<float>(dof_div);
                const int q_min_x =
                    std::clamp(static_cast<int>(std::ceil((region[0] - half_cell) * inv_ddiv)), 0, hw - 1);
                const int q_min_y =
                    std::clamp(static_cast<int>(std::ceil((region[1] - half_cell) * inv_ddiv)), 0, hh - 1);
                const int q_max_x =
                    std::clamp(static_cast<int>(std::floor((region[2] - half_cell) * inv_ddiv)), q_min_x, hw - 1);
                const int q_max_y =
                    std::clamp(static_cast<int>(std::floor((region[3] - half_cell) * inv_ddiv)), q_min_y, hh - 1);
                const float inv_hw = 1.0f / static_cast<float>(hw);
                const float inv_hh = 1.0f / static_cast<float>(hh);
                dof_uv_bounds[0] = (static_cast<float>(q_min_x) + 0.5f) * inv_hw;
                dof_uv_bounds[1] = (static_cast<float>(q_min_y) + 0.5f) * inv_hh;
                dof_uv_bounds[2] = (static_cast<float>(q_max_x) + 0.5f) * inv_hw;
                dof_uv_bounds[3] = (static_cast<float>(q_max_y) + 0.5f) * inv_hh;
                float bp[64] = {};
                bp[0] = static_cast<float>(hw);
                bp[1] = static_cast<float>(hh);
                bp[2] = max_coc;
                bp[3] = 2.0f * inv_ddiv;
                bp[4] = dof_uv_bounds[0];
                bp[5] = dof_uv_bounds[1];
                bp[6] = dof_uv_bounds[2];
                bp[7] = dof_uv_bounds[3];
                ZrGpuTexture *b_tex[3] = {coc, s->dof_focus[curr_f], bokeh};
                zr_gpu_image_compute_dispatch(gpu, s->cs_dof_bokeh, b_tex, bp, sizeof(bp), groups_of(hw, 16),
                                              groups_of(hh, 16), 1);

                dof_ran = true;
                dof_hw = hw;
                dof_hh = hh;
                dof_max_coc = max_coc;
                dof_aperture = aperture;
            }
        }
    }

    bool flare_ran = false;
    int flare_qh = 0;

    /* ---- 2. Anamorphic Lens Flare (#9) ---- */
    if (flare_on && view_ok) {
        ensure_flare_programs(gpu, s);
        if (s->cs_flare_extract && s->cs_flare_streak) {
            const int qw = std::max(1, (w + 3) / 4);
            const int qh = std::max(1, (h + 3) / 4);
            ZrGpuTexture *fa = sized(gpu, s->flare_a, qw, qh, ZR_GPU_FORMAT_RGBA16F, kStorageUsage);
            ZrGpuTexture *fb = sized(gpu, s->flare_b, qw, qh, ZR_GPU_FORMAT_RGBA16F, kStorageUsage);
            if (fa && fb) {
                const float reg_u0 = std::clamp(region[0] / static_cast<float>(w), 0.0f, 1.0f);
                const float reg_v0 = std::clamp(region[1] / static_cast<float>(h), 0.0f, 1.0f);
                const float reg_u1 = std::clamp(region[2] / static_cast<float>(w), reg_u0, 1.0f);
                const float reg_v1 = std::clamp(region[3] / static_cast<float>(h), reg_v0, 1.0f);

                /* Extract only intense HDR highlight hotspots (luma_lin > 1.40) so normal bright signs,
                 * walls and floors never flare while blazing energy beams, thrusters and explosions glint subtly. */
                const float thresh = 1.40f;
                const float srgb_thresh = 1.055f * std::pow(thresh, 1.0f / 2.4f) - 0.055f - 0.005f;
                float ep[64] = {};
                ep[0] = static_cast<float>(qw);
                ep[1] = static_cast<float>(qh);
                ep[2] = thresh;
                ep[3] = 3.0f;
                ep[4] = reg_u0;
                ep[5] = reg_v0;
                ep[6] = reg_u1;
                ep[7] = reg_v1;
                ep[8] = srgb_thresh;
                ZrGpuTexture *e_tex[2] = {in.target, fa};
                zr_gpu_image_compute_dispatch(gpu, s->cs_flare_extract, e_tex, ep, sizeof(ep), groups_of(qw, 8),
                                              groups_of(qh, 8), 1);

                /* Pass 1: compact localized horizontal streak (13 taps). */
                const float f_scale = std::clamp(static_cast<float>(qw) / 480.0f, 0.75f, 2.0f);
                float sp1[64] = {};
                sp1[0] = static_cast<float>(qw);
                sp1[1] = static_cast<float>(qh);
                sp1[2] = 0.65f * f_scale;
                sp1[3] = 0.0f;
                sp1[4] = reg_u0;
                sp1[5] = reg_v0;
                sp1[6] = reg_u1;
                sp1[7] = reg_v1;
                ZrGpuTexture *s1_tex[2] = {fa, fb};
                zr_gpu_image_compute_dispatch(gpu, s->cs_flare_streak, s1_tex, sp1, sizeof(sp1), groups_of(qw, 32),
                                              groups_of(qh, 2), 1);

                /* Pass 2: localized soft horizontal extension (17 taps, no wide screen-spanning ghosts). */
                float sp2[64] = {};
                sp2[0] = static_cast<float>(qw);
                sp2[1] = static_cast<float>(qh);
                sp2[2] = 1.15f * f_scale;
                sp2[3] = 1.0f;
                sp2[4] = reg_u0;
                sp2[5] = reg_v0;
                sp2[6] = reg_u1;
                sp2[7] = reg_v1;
                ZrGpuTexture *s2_tex[2] = {fb, fa};
                zr_gpu_image_compute_dispatch(gpu, s->cs_flare_streak, s2_tex, sp2, sizeof(sp2), groups_of(qw, 32),
                                              groups_of(qh, 2), 1);

                flare_ran = true;
                flare_qh = qh;
            }
        }
    }

    /* ---- 3. Single fused full-res composite (+ optional tone mapping) ---- */
    bool wrote = false;
    bool used_scratch = false;
    if ((dof_ran || flare_ran) && in.depth) {
        ensure_composite_programs(gpu, s);
        ZrGpuTexture *dummy = nullptr;
        if (!dof_ran || !flare_ran) {
            if (!s->dummy_16f) {
                s->dummy_16f = zr_gpu_texture_try_create(gpu, 1, 1, ZR_GPU_FORMAT_RGBA16F,
                                                         ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
                if (s->dummy_16f) {
                    const uint16_t zero[4] = {0, 0, 0, 0};
                    zr_gpu_texture_write_packed(gpu, s->dummy_16f, 0, 0, 1, 1, zero);
                }
            }
            dummy = s->dummy_16f;
        }
        const bool have_inputs = (!dof_ran || (s->dof_bokeh && s->dof_focus[s->dof_focus_idx])) &&
                                 (!flare_ran || s->flare_a) && ((dof_ran && flare_ran) || dummy != nullptr);
        if ((s->cs_cinema_composite || s->cinema_composite) && have_inputs) {
            const bool can_swap = in.target_swap && *in.target_swap == in.target && in.swap_scratch && *in.swap_scratch;
            ZrGpuTexture *dst =
                can_swap ? *in.swap_scratch
                         : sized(gpu, s->scratch, w, h, ZR_GPU_FORMAT_RGBA16F,
                                 s->cinema_composite ? (kScratchUsage & ~ZR_GPU_USAGE_STORAGE) | ZR_GPU_USAGE_TARGET
                                                     : kScratchUsage);
            if (dst) {
                const float inv_w = 1.0f / static_cast<float>(w);
                const float inv_h = 1.0f / static_cast<float>(h);
                const float reg_v0 = region[1] * inv_h;
                const float reg_v1 = std::max(reg_v0, region[3] * inv_h);
                const uint32_t flags = (dof_ran ? 1u : 0u) | (flare_ran ? 2u : 0u);
                const int tm_mode = (in.tone_mapping == ZR_TONE_MAPPING_AGX || in.tone_mapping == ZR_TONE_MAPPING_ACES)
                                        ? in.tone_mapping
                                        : ZR_TONE_MAPPING_CLASSIC;
                float fp[64] = {};
                fp[0] = mapping.k;
                fp[1] = mapping.c;
                fp[2] = static_cast<float>(w);
                fp[3] = static_cast<float>(h);
                fp[4] = region[0];
                fp[5] = region[1];
                fp[6] = region[2];
                fp[7] = region[3];
                fp[8] = dof_max_coc;
                fp[9] = dof_aperture;
                fp[10] = 0.08f;
                fp[11] = static_cast<float>(flags);
                fp[12] = static_cast<float>(tm_mode);
                fp[13] = in.hdr_display ? std::clamp(in.hdr_peak_ratio, 1.0f, 8.0f) : 1.0f;
                static const bool shortcut = zr_phone_way("ZOHAR_TONE_SHORTCUT");
                fp[14] = shortcut && tm_mode == ZR_TONE_MAPPING_AGX ? 1.0f : 0.0f;
                fp[16] = dof_uv_bounds[0];
                fp[17] = dof_uv_bounds[1];
                fp[18] = dof_uv_bounds[2];
                fp[19] = dof_uv_bounds[3];
                fp[20] = inv_w;
                fp[21] = inv_h;
                fp[22] = flare_ran ? (0.5f / static_cast<float>(flare_qh)) : 0.0f;
                fp[24] = reg_v0;
                fp[25] = reg_v1;
                fp[28] = dof_ran ? (1.0f / static_cast<float>(dof_div * dof_hw)) : 0.0f;
                fp[29] = dof_ran ? (1.0f / static_cast<float>(dof_div * dof_hh)) : 0.0f;

                ZrGpuTexture *c_tex[6] = {in.target,
                                          in.depth,
                                          dof_ran ? s->dof_bokeh : dummy,
                                          dof_ran ? s->dof_focus[s->dof_focus_idx] : dummy,
                                          flare_ran ? s->flare_a : dummy,
                                          dst};
                bool made = true;
                if (s->cinema_composite) {
                    int space[2] = {};
                    zr_gpu_texture_space(in.target, &space[0], &space[1]);
                    zr_gpu_texture_set_space(dst, space[0], space[1]);
                    made = zr_gpu_image_pass(gpu, s->cinema_composite, dst, c_tex, fp, sizeof(fp));
                } else {
                    zr_gpu_image_compute_dispatch(gpu, s->cs_cinema_composite, c_tex, fp, sizeof(fp), groups_of(w, 16),
                                                  groups_of(h, 16), 1);
                }
                if (made && can_swap) {
                    std::swap(*in.target_swap, *in.swap_scratch);
                } else if (made) {
                    zr_gpu_copy(gpu, dst, in.target);
                    used_scratch = true;
                }
                wrote = made;
            }
        }
    }

    /* Hysteresis-gated release of fallback scratch when zero-copy swap is active or frame skipped. */
    constexpr uint32_t kScratchIdleFrames = 90;
    if (used_scratch) {
        s->scratch_idle = 0;
    } else if (s->scratch) {
        if (++s->scratch_idle >= kScratchIdleFrames) {
            free_texture(gpu, s->scratch);
            s->scratch_idle = 0;
        }
    } else {
        s->scratch_idle = 0;
    }

    if (view_ok) {
        s->camera_before = in.view.camera;
        s->camera_valid = true;
    } else {
        s->camera_valid = false;
    }
    s->last_frame = in.frame;
    return wrote;
}

} // namespace zr_cinema
