/* World effects through the frame services (zohar/zr_effects.h): the draws a quad and a strip
 * leave in the frame with the rules of dropping (whole quad, triangles and segments whose points
 * are not all inside), their kind, layer and tag as 2D draws of the frame's state, the state left
 * as it was by a primitive that draws nothing, the positions of the frame before kept in the
 * frame's motion stream with the camera of the same id from the frame before, and none across a
 * cut or a frame without that camera. The backend comes from the second argument. */
#include "zohar/zlog.h"
#include "zohar/zr.h"
#include "zohar/zr_effects.h"
#include "zohar/zr_views.h"
#include "zohar/zrt.h"
#include "render/services/zr_effects_internal.h"
#include "ztest.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

/* A view looking down -z from (x, 0, 0): a frustum with near 1 and far 100, the screen of the
 * game's picture, and the camera id and cut given. */
ZrViewParams make_view(float x, uint32_t id, uint32_t cut) {
    ZrViewParams v = {};
    const float n = 1.0f, f = 100.0f;
    float m[16] = {};
    m[0] = 1.0f;
    m[5] = 1.0f;
    m[10] = -(f + n) / (f - n);
    m[11] = -1.0f;
    m[14] = -2.0f * f * n / (f - n);
    /* The translation of the view by -x comes first. */
    m[12] = -x * m[0];
    std::memcpy(v.clip_matrix, m, sizeof(m));
    v.screen_scale[0] = 256.0f;
    v.screen_scale[1] = -224.0f;
    v.screen_scale[2] = -8388607.5f;
    v.screen_offset[0] = 2048.0f;
    v.screen_offset[1] = 2048.0f;
    v.screen_offset[2] = 8388607.5f;
    v.draw_origin[0] = 1792.0f;
    v.draw_origin[1] = 1824.0f;
    v.camera.id = id;
    v.camera.cut = cut;
    return v;
}

const float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

/* A placement at (x, y, z). */
void place_at(float out[16], float x, float y, float z) {
    std::memcpy(out, kIdentity, sizeof(kIdentity));
    out[12] = x;
    out[13] = y;
    out[14] = z;
}

void corners(ZrEffectVertex out[4], float half) {
    for (int i = 0; i < 4; i++) {
        out[i] = ZrEffectVertex{};
        out[i].position[0] = (i & 1) ? half : -half;
        out[i].position[1] = (i & 2) ? -half : half;
        out[i].position[3] = 1.0f;
        out[i].s = static_cast<float>(i & 1);
        out[i].t = static_cast<float>(i >> 1);
        out[i].rgba = 0x80808080u;
    }
}

ZrEffectVertex point(float x, float y, float z) {
    ZrEffectVertex v = {};
    v.position[0] = x;
    v.position[1] = y;
    v.position[2] = z;
    v.position[3] = 1.0f;
    v.rgba = 0x80FFFFFFu;
    return v;
}

ZrState effect_state(int blend) {
    ZrState s;
    zr_state_default(&s);
    s.depth_test = ZR_DEPTH_GEQUAL;
    s.depth_write = 0;
    s.blend = static_cast<uint8_t>(blend);
    return s;
}

/* The motion entries of the frame from first on. */
std::vector<ZrGpuMotion> motion_from(ZrFrame *f, size_t first) {
    size_t count = 0;
    const ZrGpuSurface *m = zr_frame_surface(f, &count);
    std::vector<ZrGpuMotion> out;
    for (size_t i = first; i < count; i++)
        out.push_back(m[i].previous);
    return out;
}

size_t motion_size(ZrFrame *f) {
    size_t count = 0;
    zr_frame_surface(f, &count);
    return count;
}

} // namespace

int main(int argc, char **argv) {
    zlog_add_console_sink();
    zrt_float_mode_enter();
    std::string backend = argc > 2 ? argv[2] : "default";
    ZrContextDesc desc = {};
    desc.backend = backend == "vulkan" ? ZR_GPU_BACKEND_VULKAN : ZR_GPU_BACKEND_DEFAULT;
    ZrContext *c = zr_context_create(&desc);
    if (!c) {
        std::printf("no device for backend '%s', skipped\n", backend.c_str());
        return 77;
    }
    zr_views_keep_frames(c, 4);
    zr_context_outputs_ask(c, 1 << ZR_GPU_OUTPUT_MOTION);

    /* ---- Frame 1: the draws and their rules ---- */
    const ZrViewParams view1 = make_view(0.0f, 7, 0);
    ZrEffectVertex quad[4];
    corners(quad, 0.5f);
    float place[16];
    {
        ZrFrame *f = zr_frame_begin(c);
        zr_scene_begin_view(f, &view1);
        zr_scene_end_view(f);
        /* The frame's first previous positions: none, the camera has no frame before. */
        ZrViewParams before;
        ZTEST_CHECK_EQ(zr_effect_previous_view(f, &view1, &before), 0);

        zr_frame_layer_begin(f, ZR_LAYER_EFFECTS);
        zr_frame_set_tag(f, 0x51u);
        const ZrState add = effect_state(ZR_BLEND_ADD), normal = effect_state(ZR_BLEND_NORMAL);
        /* 0: a quad in view. */
        place_at(place, 0.0f, 0.0f, -10.0f);
        ZTEST_CHECK_EQ(zr_effect_quad(f, &view1, place, quad, ZR_EFFECT_FACING, &add), 1);
        /* A quad with a corner beside the view is dropped whole and leaves the state as it was. */
        place_at(place, 9.7f, 0.0f, -10.0f);
        ZTEST_CHECK_EQ(zr_effect_quad(f, &view1, place, quad, 0, &normal), 0);
        /* 1: a strip of six points whose fifth is behind the camera: the triangles 0-1-2 and
         * 1-2-3 remain. */
        const ZrEffectVertex strip[6] = {point(-1, 0, -5), point(-1, 1, -5), point(0, 0, -5),
                                         point(0, 1, -5),  point(1, 0, 5),   point(1, 1, -5)};
        ZTEST_CHECK_EQ(zr_effect_strip(f, &view1, strip, 6, 0, &normal), 1);
        /* The same with every point inside is one strip of four triangles. */
        ZrEffectVertex inside[6];
        std::memcpy(inside, strip, sizeof(strip));
        inside[4].position[2] = -5.0f;
        ZTEST_CHECK_EQ(zr_effect_strip(f, &view1, inside, 6, 0, &add), 0);
        /* With a point outside, a strip that must be whole is dropped. */
        ZTEST_CHECK_EQ(zr_effect_strip(f, &view1, strip, 6, ZR_EFFECT_DROP_ANY, &normal), 1);
        /* A line strip: the segments 0-1, 1-2, 2-3 and none that touches the point behind. */
        const size_t before_lines = motion_size(f);
        ZTEST_CHECK_EQ(zr_effect_strip(f, &view1, strip, 6, ZR_EFFECT_LINES, &add), 1);
        ZTEST_CHECK_EQ(motion_size(f) - before_lines, static_cast<size_t>(6));
        zr_frame_layer_end(f);
        zr_frame_submit(f);
        zr_context_finish(c);

        ZrViewStatus status;
        zr_views_status(c, &status);
        ZTEST_CHECK(status.frame_kept);
        ZTEST_CHECK_EQ(status.draws, 4);
        ZTEST_CHECK_EQ(status.draws_by_kind[ZR_DRAW_KIND_2D], 4);
        const uint32_t counts[4] = {6, 6, 12, 6};
        const int classes[4] = {ZR_VIEW_CLASS_ADD, ZR_VIEW_CLASS_BLEND, ZR_VIEW_CLASS_ADD, ZR_VIEW_CLASS_ADD};
        for (int i = 0; i < 4; i++) {
            ZrViewDrawInfo info;
            ZTEST_CHECK_EQ(zr_views_draw_info(c, i, &info), Z_OK);
            ZTEST_CHECK_EQ(info.kind, ZR_DRAW_KIND_2D);
            ZTEST_CHECK_EQ(info.layer, ZR_LAYER_EFFECTS);
            ZTEST_CHECK_EQ(info.tag, 0x51u);
            ZTEST_CHECK_EQ(info.count, counts[i]);
            ZTEST_CHECK_EQ(info.view_class, classes[i]);
            ZTEST_CHECK_EQ(info.depth_write, 0);
        }
    }

    /* ---- Frame 2: the camera moved, the positions of the frame before come from frame 1 ---- */
    {
        const ZrViewParams view2 = make_view(0.5f, 7, 0);
        ZrFrame *f = zr_frame_begin(c);
        zr_scene_begin_view(f, &view2);
        zr_scene_end_view(f);
        ZrViewParams before;
        ZTEST_CHECK_EQ(zr_effect_previous_view(f, &view2, &before), 1);
        ZTEST_CHECK(std::memcmp(before.clip_matrix, view1.clip_matrix, sizeof(view1.clip_matrix)) == 0);
        const ZrState add = effect_state(ZR_BLEND_ADD);
        place_at(place, 0.0f, 0.0f, -10.0f);
        const size_t first = motion_size(f);
        ZTEST_CHECK_EQ(zr_effect_quad(f, &view2, place, quad, 0, &add), 1);
        const std::vector<ZrGpuMotion> m = motion_from(f, first);
        ZTEST_CHECK_EQ(m.size(), static_cast<size_t>(6));
        /* The device vertices of the strip of four are 0 1 2, 1 2 3: each has its corner's
         * position through frame 1's camera, which sees the quad 0.5 to the right of frame 2's. */
        ZrGpuMotion expected[4];
        zr_effect_previous_quad(&view1, place, quad, 0, expected);
        const int from[6] = {0, 1, 2, 1, 2, 3};
        Zr2dVertex now[4];
        zr_effect_project_quad(&view2, place, quad, 0, now);
        for (size_t k = 0; k < m.size() && k < 6; k++) {
            const ZrGpuMotion &e = expected[from[k]];
            ZTEST_CHECK(m[k].x == e.x && m[k].y == e.y && m[k].q == e.q);
            ZTEST_CHECK(m[k].q > 0.0f);
            /* 0.5 units at a distance of 10 through a focal length of 1, at 256 pixels a unit. */
            ZTEST_CHECK(std::fabs((m[k].x - now[from[k]].x / 16.0f) - 12.8f) < 0.1f);
        }
        zr_frame_submit(f);
    }

    /* ---- Frame 3: a cut, frame 4: no view of the camera, frame 5: none before ---- */
    {
        const ZrViewParams view3 = make_view(0.5f, 7, 1);
        ZrFrame *f = zr_frame_begin(c);
        zr_scene_begin_view(f, &view3);
        zr_scene_end_view(f);
        ZrViewParams before;
        ZTEST_CHECK_EQ(zr_effect_previous_view(f, &view3, &before), 0);
        const ZrState add = effect_state(ZR_BLEND_ADD);
        const size_t first = motion_size(f);
        ZTEST_CHECK_EQ(zr_effect_quad(f, &view3, place, quad, 0, &add), 1);
        for (const ZrGpuMotion &e : motion_from(f, first))
            ZTEST_CHECK(e.q == 0.0f);
        zr_frame_submit(f);

        f = zr_frame_begin(c);
        zr_frame_submit(f);

        f = zr_frame_begin(c);
        zr_scene_begin_view(f, &view3);
        zr_scene_end_view(f);
        ZTEST_CHECK_EQ(zr_effect_previous_view(f, &view3, &before), 0);
        zr_frame_submit(f);

        /* And the frame after that has it again. */
        f = zr_frame_begin(c);
        ZTEST_CHECK_EQ(zr_effect_previous_view(f, &view3, &before), 1);
        zr_frame_submit(f);
    }
    /* ---- At a raised internal resolution a line is a band of six device vertices, each with the
     * position of its end ---- */
    {
        zr_context_set_resolution(c, ZR_GAME_WIDTH * 2, ZR_GAME_HEIGHT * 2);
        const ZrViewParams before = make_view(0.0f, 7, 1), now = make_view(0.25f, 7, 1);
        ZrFrame *f = zr_frame_begin(c);
        zr_scene_begin_view(f, &before);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        f = zr_frame_begin(c);
        zr_scene_begin_view(f, &now);
        zr_scene_end_view(f);
        const ZrEffectVertex line[3] = {point(-1, 0, -5), point(0, 1, -5), point(1, 0, -5)};
        const ZrState add = effect_state(ZR_BLEND_ADD);
        const size_t first = motion_size(f);
        ZTEST_CHECK_EQ(zr_effect_strip(f, &now, line, 3, ZR_EFFECT_LINES, &add), 0);
        const std::vector<ZrGpuMotion> m = motion_from(f, first);
        ZTEST_CHECK_EQ(m.size(), static_cast<size_t>(12));
        ZrGpuMotion expected[3];
        zr_effect_previous_strip(&before, line, 3, expected);
        const int from[12] = {0, 1, 0, 0, 1, 1, 1, 2, 1, 1, 2, 2};
        for (size_t k = 0; k < m.size() && k < 12; k++) {
            const ZrGpuMotion &e = expected[from[k]];
            ZTEST_CHECK(m[k].x == e.x && m[k].y == e.y && m[k].q == 1.0f);
        }
        zr_frame_submit(f);
        zr_context_set_resolution(c, 0, 0);
    }

    /* ---- Soft particles (depthReadOnly): smooth fade near an intersecting depth surface, full
     * intensity far from geometry and against cleared sky, clean return to writable depth, and
     * zero GPU validation errors ---- */
    {
        ZrViewParams view = make_view(0.0f, 9, 0);
        view.camera.flags = ZR_VIEW_CAMERA_VALID;
        view.camera.guard = 1.0f;
        view.camera.tan_half_fov = 1.0f;
        ZrViewDepthMapping mapping = {};
        ZTEST_CHECK(zr_views_depth_mapping(view.clip_matrix, view.screen_scale[2], view.screen_offset[2], &mapping));
        ZTEST_CHECK(mapping.linear);
        auto depth_at = [&](float dist) -> uint32_t {
            const float d = mapping.c + mapping.k / dist;
            return static_cast<uint32_t>(std::max(0.0f, std::min(16777215.0f, std::round(d))));
        };
        auto draw_rect = [](ZrFrame *f, int x0, int y0, int x1, int y1, uint32_t z, uint32_t rgba) {
            Zr2dVertex v[4] = {};
            const int xs[4] = {x0 * 16, x1 * 16, x0 * 16, x1 * 16};
            const int ys[4] = {y0 * 16, y0 * 16, y1 * 16, y1 * 16};
            for (int i = 0; i < 4; i++) {
                v[i].x = xs[i];
                v[i].y = ys[i];
                v[i].z = z;
                v[i].rgba = rgba;
                v[i].q = 1.0f;
                v[i].fog = 255;
            }
            zr_2d_strip(f, v, 4);
        };

        ZrFrame *f = zr_frame_begin(c);
        zr_clear(f, 1, 1, 0x00000000u);
        zr_scene_begin_view(f, &view);
        zr_scene_end_view(f);

        /* Opaque wall at world distance 10.0 covering x = [0, 384), leaving x = [384, 512) cleared sky. */
        ZrState wall;
        zr_state_default(&wall);
        wall.depth_test = ZR_DEPTH_ALWAYS;
        wall.depth_write = 1;
        wall.blend = ZR_BLEND_NONE;
        wall.anchor = ZR_ANCHOR_PICTURE;
        zr_frame_layer_begin(f, ZR_LAYER_SCENE);
        zr_2d_set_state(f, &wall);
        draw_rect(f, 0, 0, 384, ZR_GAME_HEIGHT, depth_at(10.0f), 0x80200000u);
        zr_frame_layer_end(f);

        /* Soft-particle effects in ZR_LAYER_EFFECTS (depthReadOnly pass). */
        zr_frame_layer_begin(f, ZR_LAYER_EFFECTS);
        ZrState add = effect_state(ZR_BLEND_ADD);
        add.anchor = ZR_ANCHOR_PICTURE;
        zr_2d_set_state(f, &add);
        /* Top row (y = 0..160): additive green glow particles must NOT be depth-faded at seams
         * (thruster glows, halos, and surface-hugging light effects sit flush against geometry). */
        draw_rect(f, 16, 16, 96, 144, depth_at(9.99f), 0x8000C800u);
        draw_rect(f, 208, 16, 288, 144, depth_at(8.0f), 0x8000C800u);
        draw_rect(f, 400, 16, 480, 144, depth_at(9.99f), 0x8000C800u);

        /* Middle row (y = 176..304): normal-blended red particles fade smoothly at seam (9.99),
         * half intensity at mid-fade (9.925 for fade_distance 0.15), and full far (8.0) & sky. */
        ZrState normal = effect_state(ZR_BLEND_NORMAL);
        normal.anchor = ZR_ANCHOR_PICTURE;
        zr_2d_set_state(f, &normal);
        draw_rect(f, 16, 176, 96, 304, depth_at(9.99f), 0x800000C8u);
        draw_rect(f, 112, 176, 192, 304, depth_at(9.925f), 0x800000C8u);
        draw_rect(f, 208, 176, 288, 304, depth_at(8.0f), 0x800000C8u);
        draw_rect(f, 400, 176, 480, 304, depth_at(9.99f), 0x800000C8u);
        zr_frame_layer_end(f);

        /* Subsequent depth-writing interface draw must cleanly exit the depthReadOnly pass. */
        zr_frame_layer_begin(f, ZR_LAYER_INTERFACE);
        ZrState ui;
        zr_state_default(&ui);
        ui.depth_test = ZR_DEPTH_ALWAYS;
        ui.depth_write = 1;
        ui.blend = ZR_BLEND_NONE;
        ui.anchor = ZR_ANCHOR_PICTURE;
        zr_2d_set_state(f, &ui);
        draw_rect(f, 16, 336, 96, 400, depth_at(2.0f), 0x80C8C8C8u);
        zr_frame_layer_end(f);

        zr_frame_submit(f);
        zr_context_finish(c);

        ZTEST_CHECK_EQ(zr_gpu_error_count(zr_context_gpu(c)), 0u);

        auto read_pixel = [&](int x, int y, uint8_t out[4]) {
            ZTEST_CHECK_EQ(zr_target_read(c, x, y, 1, 1, out), Z_OK);
        };
        uint8_t add_seam[4], add_far[4], add_sky[4];
        read_pixel(56, 80, add_seam);
        read_pixel(248, 80, add_far);
        read_pixel(440, 80, add_sky);
        /* Additive glows stay full (~200) even right next to geometry. */
        ZTEST_CHECK(add_seam[1] >= 195);
        ZTEST_CHECK(add_far[1] >= 195);
        ZTEST_CHECK(add_sky[1] >= 195);

        uint8_t norm_seam[4], norm_mid[4], norm_far[4], norm_sky[4], ui_px[4];
        read_pixel(56, 240, norm_seam);
        read_pixel(152, 240, norm_mid);
        read_pixel(248, 240, norm_far);
        read_pixel(440, 240, norm_sky);
        read_pixel(56, 368, ui_px);
        /* Normal-blended smoke/dust fades near 0 at seam, ~half at mid-fade, full far and sky. */
        ZTEST_CHECK(norm_seam[0] < 15);
        ZTEST_CHECK(norm_mid[0] > 60 && norm_mid[0] < 150);
        ZTEST_CHECK(norm_far[0] >= 195);
        ZTEST_CHECK(norm_sky[0] >= 195);
        ZTEST_CHECK(ui_px[0] >= 195 && ui_px[1] >= 195 && ui_px[2] >= 195);
    }

    /* ---- Alpha-test anti-aliasing (fwidth edge smoothing): smooths the hard alpha_ref cutout
     * cliff on normal-blended cutouts, keeps conservative depth writes inside the silhouette for
     * mode 2, validates cleanly on both unlit and per-pixel-lit shaders, and produces zero GPU
     * validation errors ---- */
    {
        ZrGpuDevice *gpu = zr_context_gpu(c);
        const int w = 64, h = 16;
        ZrGpuTexture *tex = zr_gpu_texture_create(gpu, 2, 1, ZR_GPU_FORMAT_RGBA8,
                                                  ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
        ZrGpuTexture *rt = zr_gpu_texture_create(gpu, w, h, ZR_GPU_FORMAT_RGBA8,
                                                 ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_COPY_SOURCE);
        ZrGpuTexture *dp = zr_gpu_texture_create(gpu, w, h, ZR_GPU_FORMAT_DEPTH24_STENCIL8, ZR_GPU_USAGE_TARGET);
        ZTEST_CHECK(tex && rt && dp);
        /* Two texels: left transparent (alpha 0), right opaque white (alpha 128 on PS2 scale). */
        const uint8_t texels[8] = {255, 255, 255, 0, 255, 255, 255, 128};
        zr_gpu_texture_write(gpu, tex, 0, 0, 2, 1, texels);

        auto render_cutout = [&](uint8_t aa_mode, uint8_t depth_write, std::vector<uint8_t> &row_r) {
            ZrGpuPipelineDesc pd = {};
            pd.blend_enable = 1;
            pd.blend_a = ZR_SEL_CS;
            pd.blend_b = ZR_SEL_CD;
            pd.blend_c = ZR_SEL_AS;
            pd.blend_d = ZR_SEL_CD;
            pd.depth_test = ZR_DEPTH_GEQUAL;
            pd.depth_write = depth_write;
            pd.color_mask = ZR_COLOR_MASK_RGB | ZR_COLOR_MASK_ALPHA;
            pd.has_depth = 1;
            ZrGpuPipeline *pipe = zr_gpu_pipeline_get(gpu, &pd);
            /* Quad across [0, w) with u running 0.25 -> 0.75 so bilinear alpha ramps smoothly 0..128. */
            const ZrGpuVertex verts[6] = {
                {0.0f, 0.0f, 1000.0f, 1.0f, 0.25f, 0.5f, 128, 128, 128, 128, 1.0f},
                {float(w), 0.0f, 1000.0f, 1.0f, 0.75f, 0.5f, 128, 128, 128, 128, 1.0f},
                {0.0f, float(h), 1000.0f, 1.0f, 0.25f, 0.5f, 128, 128, 128, 128, 1.0f},
                {0.0f, float(h), 1000.0f, 1.0f, 0.25f, 0.5f, 128, 128, 128, 128, 1.0f},
                {float(w), 0.0f, 1000.0f, 1.0f, 0.75f, 0.5f, 128, 128, 128, 128, 1.0f},
                {float(w), float(h), 1000.0f, 1.0f, 0.75f, 0.5f, 128, 128, 128, 128, 1.0f},
            };
            const uint32_t first = zr_gpu_vertices(gpu, verts, 6);
            ZrGpuDrawParams dp_params = {};
            dp_params.tfx = ZR_TFX_MODULATE;
            dp_params.tcc = 1;
            dp_params.alpha_test = ZR_ATEST_GEQUAL;
            dp_params.alpha_ref = 64;
            dp_params.fix = 128;
            dp_params.alpha_aa = aa_mode;
            ZrGpuClear clr = {};
            clr.clear_color = clr.clear_depth = clr.clear_mask = true;
            zr_gpu_pass_begin(gpu, rt, dp, &clr);
            zr_gpu_draw(gpu, pipe, tex, ZR_SAMPLER_LINEAR | ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V, first, 6,
                        &dp_params);
            zr_gpu_pass_end(gpu);
            std::vector<uint8_t> rgba(static_cast<size_t>(w * 4));
            ZTEST_CHECK_EQ(zr_gpu_read(gpu, rt, 0, h / 2, w, 1, rgba.data()), Z_OK);
            row_r.resize(static_cast<size_t>(w));
            for (int x = 0; x < w; x++)
                row_r[static_cast<size_t>(x)] = rgba[static_cast<size_t>(x * 4)];
        };

        std::vector<uint8_t> hard_r, smooth_r, conserv_r;
        render_cutout(0, 0, hard_r);
        render_cutout(1, 0, smooth_r);
        render_cutout(2, 1, conserv_r);

        auto max_step = [](const std::vector<uint8_t> &r) {
            int m = 0;
            for (size_t i = 1; i < r.size(); i++)
                m = std::max(m, std::abs(int(r[i]) - int(r[i - 1])));
            return m;
        };
        /* Baseline binary cutout has a ~128-level cliff at alpha_ref = 64; both AA modes cut it sharply. */
        const int hard_jump = max_step(hard_r);
        const int smooth_jump = max_step(smooth_r);
        const int conserv_jump = max_step(conserv_r);
        ZTEST_CHECK(hard_jump >= 100);
        ZTEST_CHECK(smooth_jump < hard_jump);
        ZTEST_CHECK(conserv_jump < hard_jump);
        /* Conservative mode (depth_write) never writes any pixel that failed the original cutout. */
        for (size_t i = 0; i < hard_r.size(); i++)
            if (hard_r[i] == 0)
                ZTEST_CHECK_EQ(conserv_r[i], 0);
        /* Interior far from the edge stays identical to baseline. */
        ZTEST_CHECK_EQ(smooth_r[w - 2], hard_r[w - 2]);
        ZTEST_CHECK_EQ(conserv_r[w - 2], hard_r[w - 2]);

        /* Also exercise per-pixel-lit pipeline with alpha_aa so WGSL derivative uniformity validates. */
        if (zr_gpu_lighting_supported(gpu)) {
            ZrGpuPipelineDesc lpd = {};
            lpd.blend_enable = 1;
            lpd.blend_a = ZR_SEL_CS;
            lpd.blend_b = ZR_SEL_CD;
            lpd.blend_c = ZR_SEL_AS;
            lpd.blend_d = ZR_SEL_CD;
            lpd.depth_test = ZR_DEPTH_GEQUAL;
            lpd.depth_write = 0;
            lpd.color_mask = ZR_COLOR_MASK_RGB | ZR_COLOR_MASK_ALPHA;
            lpd.has_depth = 1;
            lpd.lighting = 1;
            ZrGpuPipeline *lpipe = zr_gpu_pipeline_get(gpu, &lpd);
            ZrGpuLighting rec = {};
            rec.program = ZR_GPU_LIGHT_PROGRAM_SHADE;
            const uint32_t lid = zr_gpu_lighting(gpu, &rec, 1) + 1;
            const ZrGpuVertex lv[3] = {
                {0.0f, 0.0f, 1000.0f, 1.0f, 0.25f, 0.5f, 128, 128, 128, 128, 1.0f},
                {float(w), 0.0f, 1000.0f, 1.0f, 0.75f, 0.5f, 128, 128, 128, 128, 1.0f},
                {0.0f, float(h), 1000.0f, 1.0f, 0.25f, 0.5f, 128, 128, 128, 128, 1.0f},
            };
            const uint32_t first = zr_gpu_vertices(gpu, lv, 3);
            ZrGpuDrawParams lp = {};
            lp.tfx = ZR_TFX_MODULATE;
            lp.tcc = 1;
            lp.alpha_test = ZR_ATEST_GEQUAL;
            lp.alpha_ref = 64;
            lp.fix = 128;
            lp.lighting = lid;
            lp.alpha_aa = 1;
            ZrGpuClear clr = {};
            clr.clear_color = clr.clear_depth = clr.clear_mask = true;
            zr_gpu_pass_begin(gpu, rt, dp, &clr);
            zr_gpu_draw(gpu, lpipe, tex, ZR_SAMPLER_LINEAR | ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V, first, 3, &lp);
            zr_gpu_pass_end(gpu);
            zr_gpu_flush(gpu);
        }

        ZTEST_CHECK_EQ(zr_gpu_error_count(gpu), 0u);
        zr_gpu_texture_destroy(gpu, dp);
        zr_gpu_texture_destroy(gpu, rt);
        zr_gpu_texture_destroy(gpu, tex);
    }

    zr_context_destroy(c);
    ZTEST_END();
}
