/* Renders small scenes without a window and checks pixels against values computed here.
 * The backend comes from the first extra argument: default, vulkan or dx12. */
#include "zohar/zlog.h"
#include "zohar/zr.h"
#include "zohar/zr_gpu.h"
#include "zohar/zr_scene.h"
#include "ztest.h"

#include <algorithm>
#include <cfenv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static const int W = 64, H = 64;
static ZrGpuDevice *dev;
static ZrGpuTexture *color, *depth;
static std::vector<uint8_t> pixels(W * H * 4);

static void quad(std::vector<ZrGpuVertex> &out, float x0, float y0, float x1, float y1, uint32_t z, uint8_t r,
                 uint8_t g, uint8_t b, uint8_t a, float u0 = 0, float v0 = 0, float u1 = 1, float v1 = 1) {
    ZrGpuVertex v[4] = {{x0, y0, float(z), 1, u0, v0, r, g, b, a, 1},
                        {x1, y0, float(z), 1, u1, v0, r, g, b, a, 1},
                        {x0, y1, float(z), 1, u0, v1, r, g, b, a, 1},
                        {x1, y1, float(z), 1, u1, v1, r, g, b, a, 1}};
    for (int i : {0, 1, 2, 2, 1, 3})
        out.push_back(v[i]);
}

static ZrGpuPipelineDesc base_desc() {
    ZrGpuPipelineDesc d = {};
    d.color_mask = ZR_COLOR_MASK_RGB | ZR_COLOR_MASK_ALPHA;
    d.has_depth = 1;
    d.depth_test = ZR_DEPTH_ALWAYS;
    return d;
}

static void begin(float r, float g, float b, float a) {
    ZrGpuClear clear = {true, true, true, r, g, b, a, 0, 0, false};
    zr_gpu_pass_begin(dev, color, depth, &clear);
}

static void draw(const ZrGpuPipelineDesc &desc, const std::vector<ZrGpuVertex> &v, ZrGpuTexture *texture = nullptr,
                 const ZrGpuDrawParams *params = nullptr, int sampler = 0) {
    uint32_t first = zr_gpu_vertices(dev, v.data(), static_cast<uint32_t>(v.size()));
    zr_gpu_draw(dev, zr_gpu_pipeline_get(dev, &desc), texture, sampler, first, static_cast<uint32_t>(v.size()), params);
}

static void read() {
    ZTEST_CHECK_EQ(zr_gpu_read(dev, color, 0, 0, W, H, pixels.data()), Z_OK);
}

static bool near(int x, int y, int r, int g, int b, int tolerance = 1) {
    const uint8_t *p = &pixels[(y * W + x) * 4];
    bool ok = std::abs(p[0] - r) <= tolerance && std::abs(p[1] - g) <= tolerance && std::abs(p[2] - b) <= tolerance;
    if (!ok)
        std::fprintf(stderr, "  pixel (%d,%d) is %d %d %d, expected %d %d %d\n", x, y, p[0], p[1], p[2], r, g, b);
    return ok;
}

/* The console's blend of one channel: ((A - B) * C >> 7) + D, clamped to 0..255 at the end
 * (COLCLAMP), with sel the values of Cs, Cd and 0. */
static int console_blend(const int sel[3], int a, int b, int d, int factor) {
    const int product = (sel[a] - sel[b]) * factor;
    const int shifted = product >= 0 ? product / 128 : -((-product + 127) / 128);
    return std::min(255, std::max(0, shifted + sel[d]));
}

static bool near_values(int x, int y, const int expected[3], int tolerance) {
    return near(x, y, expected[0], expected[1], expected[2], tolerance);
}

static ZrGpuDrawParams default_params() {
    ZrGpuDrawParams p = {};
    p.tfx = ZR_TFX_MODULATE;
    p.tcc = 1;
    p.alpha_test = ZR_ATEST_ALWAYS;
    p.fix = 128;
    return p;
}

/* A frame of a session drawn on device d: surfaces that write the extra outputs of set from their
 * vertices, dithered as a scene's with the dither on, then draws in a pass without outputs, each
 * lit and not, with a second layer and without (where the device draws those), with every pixel
 * passing and with an alpha test that drops some, in fixed states other than those of
 * zr_gpu_warm_draw_programs. Also takes the pipelines of the translucent draws that read the
 * occlusion, of the soft particles and of a depth prepass. Returns the picture. */
static std::vector<uint8_t> session_frame(ZrGpuDevice *d, int set, bool lit, bool second) {
    ZrGpuTexture *target =
        zr_gpu_texture_create(d, W, H, ZR_GPU_FORMAT_RGBA8, ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_COPY_SOURCE);
    ZrGpuTexture *z = zr_gpu_texture_create(d, W, H, ZR_GPU_FORMAT_DEPTH24_STENCIL8, ZR_GPU_USAGE_TARGET);
    ZrGpuTexture *outs[ZR_GPU_OUTPUT_KINDS] = {};
    for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++)
        if (set & (1 << k))
            outs[k] = zr_gpu_texture_create(d, W, H, zr_gpu_output_format(k), ZR_GPU_USAGE_TARGET);
    ZrGpuLighting record = {};
    record.program = ZR_GPU_LIGHT_PROGRAM_SHADE;
    for (int c = 0; c < 3; c++)
        record.material[c] = 1.0f;
    const uint32_t lighting = lit ? zr_gpu_lighting(d, &record, 1) + 1 : 0;
    ZrGpuDrawParams all_pass = default_params();
    all_pass.second.alpha_test = ZR_ATEST_ALWAYS;
    all_pass.second.fix = 64;
    all_pass.second.blend = ZR_SECOND_BLEND_ADD;
    /* The quads' alpha is 128 at two corners and 96 at the others: the test drops a part of each. */
    ZrGpuDrawParams tested = all_pass;
    tested.alpha_test = ZR_ATEST_GEQUAL;
    tested.alpha_ref = 112;
    int at = 0;
    auto put = [&](const ZrGpuPipelineDesc &desc, const ZrGpuDrawParams &params) {
        std::vector<ZrGpuVertex> v, v2;
        const float x = static_cast<float>(at % 8) * 8.0f, y = static_cast<float>(at / 8) * 8.0f;
        quad(v, x, y, x + 12.0f, y + 12.0f, 1000000u + 100000u * static_cast<uint32_t>(at),
             static_cast<uint8_t>(40 + at * 7), 128, static_cast<uint8_t>(200 - at * 5), 128);
        quad(v2, x, y, x + 12.0f, y + 12.0f, 0, 30, 60, 90, 128);
        v[0].a = v[1].a = 96;
        std::vector<ZrGpuSurface> surface(v.size());
        for (ZrGpuSurface &s : surface) {
            s.normal[2] = 32767;
            s.base_color[0] = s.base_color[1] = s.base_color[2] = 128;
        }
        ZrGpuDrawParams p = params;
        p.lighting = desc.lighting ? lighting : 0;
        const uint32_t first = zr_gpu_vertices(d, v.data(), static_cast<uint32_t>(v.size()));
        zr_gpu_vertex_surface(d, first, surface.data(), static_cast<uint32_t>(surface.size()));
        if (desc.second)
            zr_gpu_second_vertices(d, first, v2.data(), static_cast<uint32_t>(v2.size()));
        zr_gpu_draw(d, zr_gpu_pipeline_get(d, &desc), nullptr, 0, first, static_cast<uint32_t>(v.size()), &p);
        at++;
    };
    ZrGpuClear clear = {true, true, true, 0.1f, 0.2f, 0.3f, 1.0f, 0, 0, true};
    zr_gpu_pass_begin_outputs(d, target, outs, z, &clear);
    for (int s = 0; s <= (second ? 1 : 0); s++)
        for (int l = 0; l <= (lit ? 1 : 0); l++) {
            ZrGpuPipelineDesc surface = base_desc();
            surface.depth_test = ZR_DEPTH_GREATER;
            surface.depth_write = 1;
            surface.mask_write = ZR_MASK_WRITE_SET;
            surface.outputs = surface.output_write = static_cast<uint8_t>(set);
            surface.output_source = ZR_GPU_OUTPUT_VERTEX;
            surface.lighting = static_cast<uint8_t>(l);
            surface.second = static_cast<uint8_t>(s);
            surface.dither = 1;
            put(surface, all_pass);
            put(surface, tested);
        }
    if (set) {
        /* Draws of the pass that write the depth and zero to the outputs: one of the scene,
         * dithered, and a 2D one. */
        ZrGpuPipelineDesc zero = base_desc();
        zero.depth_test = ZR_DEPTH_GREATER;
        zero.depth_write = 1;
        zero.outputs = zero.output_write = static_cast<uint8_t>(set);
        zero.output_source = ZR_GPU_OUTPUT_ZERO;
        put(zero, all_pass);
        zero.dither = 1;
        put(zero, all_pass);
    }
    zr_gpu_pass_end(d);
    ZrGpuClear keep = {};
    zr_gpu_pass_begin(d, target, z, &keep);
    for (int s = 0; s <= (second ? 1 : 0); s++)
        for (int l = 0; l <= (lit ? 1 : 0); l++) {
            ZrGpuPipelineDesc blended = base_desc();
            blended.depth_test = ZR_DEPTH_GEQUAL;
            blended.blend_enable = 1;
            blended.blend_a = ZR_SEL_CS;
            blended.blend_b = ZR_SEL_CD;
            blended.blend_c = ZR_SEL_FIX;
            blended.blend_d = ZR_SEL_CD;
            blended.lighting = static_cast<uint8_t>(l);
            blended.second = static_cast<uint8_t>(s);
            put(blended, all_pass);
            put(blended, tested);
        }
    zr_gpu_pass_end(d);
    for (int l = 0; l <= (lit ? 1 : 0); l++) {
        ZrGpuPipelineDesc occluded = base_desc();
        occluded.depth_test = ZR_DEPTH_GREATER;
        occluded.blend_enable = 1;
        occluded.blend_c = ZR_SEL_FIX;
        occluded.blend_b = ZR_SEL_CD;
        occluded.blend_d = ZR_SEL_CD;
        occluded.lighting = static_cast<uint8_t>(l);
        occluded.occlude = 1;
        zr_gpu_pipeline_get(d, &occluded);
    }
    ZrGpuPipelineDesc soft = base_desc();
    soft.depth_test = ZR_DEPTH_GREATER;
    soft.blend_enable = 1;
    soft.blend_b = ZR_SEL_CD;
    soft.blend_d = ZR_SEL_CD;
    soft.soft_particle = 1;
    zr_gpu_pipeline_get(d, &soft);
    ZrGpuPipelineDesc prepass = {};
    prepass.depth_only = 1;
    prepass.depth_test = ZR_DEPTH_GREATER;
    prepass.depth_write = 1;
    prepass.topology = ZR_TOPOLOGY_LINES;
    zr_gpu_pipeline_get(d, &prepass);
    std::vector<uint8_t> picture(W * H * 4);
    ZTEST_CHECK_EQ(zr_gpu_read(d, target, 0, 0, W, H, picture.data()), Z_OK);
    for (ZrGpuTexture *t : outs)
        if (t)
            zr_gpu_texture_destroy(d, t);
    zr_gpu_texture_destroy(d, z);
    zr_gpu_texture_destroy(d, target);
    return picture;
}

/* ---- The warm-up of the draw programs: after it, a session's frame in other fixed states builds
 * no program (the compile that makes a frame wait where the library keeps programs, Direct3D 12),
 * while the same frame on a device without it builds some, and both draw the same picture ---- */
static void warm_up_check(int preference) {
    ZrGpuDevice *cold = zr_gpu_create(nullptr, 0, 0, preference);
    ZrGpuDevice *warm = zr_gpu_create(nullptr, 0, 0, preference);
    ZTEST_CHECK(cold && warm);
    if (!cold || !warm) {
        zr_gpu_destroy(cold);
        zr_gpu_destroy(warm);
        return;
    }
    /* The sets of extra outputs of a session's scene passes: one for the frames none of whose
     * surfaces reflects, a larger one for the others. */
    const int set = (1 << ZR_GPU_OUTPUT_BASE_COLOR) | (1 << ZR_GPU_OUTPUT_MOTION);
    const int larger = set | (1 << ZR_GPU_OUTPUT_NORMAL) | (1 << ZR_GPU_OUTPUT_REFLECT);
    /* What a session's context finds out before its first frame. */
    bool lit = true, second = true, outputs = true;
    for (ZrGpuDevice *d : {cold, warm}) {
        lit = zr_gpu_lighting_supported(d) && lit;
        second = zr_gpu_second_layers_supported(d) && second;
        outputs = zr_gpu_outputs_supported(d, set) && zr_gpu_outputs_supported(d, larger) && outputs;
    }
    const int frame_set = outputs ? set : 0, frame_larger = outputs ? larger : 0;
    ZrGpuWarmDesc desc = {};
    desc.lighting = lit ? 1 : 0;
    desc.second = second ? 1 : 0;
    desc.dither = 1;
    desc.occlude = 1;
    desc.soft_particle = 1;
    desc.output_set_count = 2;
    desc.output_sets[0] = static_cast<uint8_t>(frame_set);
    desc.output_sets[1] = static_cast<uint8_t>(frame_larger);
    /* The callback comes on entry and after each program built. Stopped by it at once, then after
     * one program (between a state's pipeline and its copy without discards), then after two more,
     * then taken up again to the end; what was built stays. */
    struct Calls {
        int made = 0, allowed = 0;
    };
    auto between = [](void *user) {
        Calls *calls = static_cast<Calls *>(user);
        return calls->made++ < calls->allowed;
    };
    const int before_warm = zr_gpu_program_count(warm);
    Calls calls;
    ZTEST_CHECK_EQ(zr_gpu_warm_draw_programs(warm, &desc, between, &calls), 0);
    ZTEST_CHECK_EQ(calls.made, 1);
    calls = {0, 1};
    ZTEST_CHECK_EQ(zr_gpu_warm_draw_programs(warm, &desc, between, &calls), 1);
    ZTEST_CHECK_EQ(calls.made, 2);
    calls = {0, 2};
    ZTEST_CHECK_EQ(zr_gpu_warm_draw_programs(warm, &desc, between, &calls), 2);
    ZTEST_CHECK_EQ(calls.made, 3);
    calls = {0, 1000};
    const int built = 3 + zr_gpu_warm_draw_programs(warm, &desc, between, &calls);
    ZTEST_CHECK(built > 3);
    ZTEST_CHECK_EQ(calls.made, built - 3 + 1);
    ZTEST_CHECK_EQ(zr_gpu_program_count(warm) - before_warm, built);
    ZTEST_CHECK_EQ(zr_gpu_warm_draw_programs(warm, &desc, nullptr, nullptr), 0);

    const int cold_before = zr_gpu_program_count(cold), warm_before = zr_gpu_program_count(warm);
    const int warm_pipelines = zr_gpu_pipeline_count(warm);
    const std::vector<uint8_t> cold_picture = session_frame(cold, frame_set, lit, second);
    const std::vector<uint8_t> warm_picture = session_frame(warm, frame_set, lit, second);
    /* A frame with a surface that reflects, after one without: its passes have the larger set, and
     * so other programs. */
    const int cold_first = zr_gpu_program_count(cold) - cold_before;
    const std::vector<uint8_t> cold_larger = session_frame(cold, frame_larger, lit, second);
    const std::vector<uint8_t> warm_larger = session_frame(warm, frame_larger, lit, second);
    const int cold_built = zr_gpu_program_count(cold) - cold_before;
    const int warm_built = zr_gpu_program_count(warm) - warm_before;
    ZTEST_CHECK(cold_first > 0);
    if (outputs)
        ZTEST_CHECK(cold_built > cold_first);
    ZTEST_CHECK(cold_larger == warm_larger);
    std::printf("warm-up: %d programs built before the frames (lit %s, second layers %s, outputs %s); the two "
                "frames built %d programs without it, %d with it, in %d new pipelines\n",
                built, lit ? "yes" : "no", second ? "yes" : "no", outputs ? "yes" : "no", cold_built, warm_built,
                zr_gpu_pipeline_count(warm) - warm_pipelines);
    ZTEST_CHECK(cold_built > 0);
    ZTEST_CHECK_EQ(warm_built, 0);
    ZTEST_CHECK(zr_gpu_pipeline_count(warm) > warm_pipelines);
    ZTEST_CHECK(cold_picture == warm_picture);
    ZTEST_CHECK_EQ(zr_gpu_error_count(cold), 0);
    ZTEST_CHECK_EQ(zr_gpu_error_count(warm), 0);
    zr_gpu_destroy(cold);
    zr_gpu_destroy(warm);
}

/* ---- The warm-up as a session asks for it, through the render services: only where it pays
 * (Direct3D 12, or as ZOHAR_GPU_WARM says), once, with the lit programs once the lighting is per
 * pixel or the shadows are dynamic, with those of the reflections' outputs only for a game whose
 * frames ask for them, and with the output of the glow only for a game that gives glowing
 * parts ---- */
static void context_warm_up_check(int preference) {
    const char *set_before = std::getenv("ZOHAR_GPU_WARM");
    const std::string before_value = set_before ? set_before : "";
    ZrContextDesc context_desc = {};
    context_desc.backend = preference;
    ZrContext *c = zr_context_create(&context_desc);
    ZTEST_CHECK(c != nullptr);
    if (!c)
        return;
    ZrGpuDevice *d = zr_context_gpu(c);
    ZTEST_CHECK(!zr_gpu_warm_up_pays(nullptr));
    ztest_setenv("ZOHAR_GPU_WARM", "0");
    ZTEST_CHECK(!zr_gpu_warm_up_pays(d));
    const int before = zr_gpu_program_count(d);
    const int img_before = zr_gpu_image_program_count(d);
    ZTEST_CHECK_EQ(zr_context_warm_draw_programs(c, true, true, nullptr, nullptr), 0);
    ZTEST_CHECK_EQ(zr_gpu_program_count(d), before);
    ZTEST_CHECK_EQ(zr_gpu_image_program_count(d), img_before);
    /* Left to the device: every backend warms up by default. With the settings a session starts
     * from, that is the programs of the soft particles, depth prepass and helper picture passes. */
    ztest_unsetenv("ZOHAR_GPU_WARM");
    ZTEST_CHECK(zr_gpu_warm_up_pays(d));
    int plain = zr_context_warm_draw_programs(c, true, true, nullptr, nullptr);
    ZTEST_CHECK(plain > 0);
    ZTEST_CHECK_EQ(zr_gpu_program_count(d) - before, plain);
    ZTEST_CHECK(zr_gpu_image_program_count(d) > img_before);
    ztest_setenv("ZOHAR_GPU_WARM", "1");
    ZTEST_CHECK(zr_gpu_warm_up_pays(d));
    const int img_after_plain = zr_gpu_image_program_count(d);
    ZTEST_CHECK_EQ(zr_context_warm_draw_programs(c, true, true, nullptr, nullptr), 0);
    ZTEST_CHECK_EQ(zr_gpu_image_program_count(d), img_after_plain);
    /* The context warms colour pipelines in the game target's RGBA16F format, so matching RGBA16F
     * states reuse those pipelines directly without building new ones. */
    const int pipelines_after_plain = zr_gpu_pipeline_count(d);
    ZrGpuPipelineDesc match = {};
    match.color_format = 1;
    match.color_mask = ZR_COLOR_MASK_RGB | ZR_COLOR_MASK_ALPHA;
    match.has_depth = 1;
    match.depth_test = ZR_DEPTH_GEQUAL;
    match.depth_write = 1;
    ZTEST_CHECK(zr_gpu_pipeline_get(d, &match) != nullptr);
    ZrGpuPipelineDesc soft = match;
    soft.depth_write = 0;
    soft.blend_enable = 1;
    soft.blend_a = ZR_SEL_CS;
    soft.blend_b = ZR_SEL_CD;
    soft.blend_c = ZR_SEL_AS;
    soft.blend_d = ZR_SEL_CD;
    soft.soft_particle = 1;
    ZTEST_CHECK(zr_gpu_pipeline_get(d, &soft) != nullptr);
    ZTEST_CHECK_EQ(zr_gpu_pipeline_count(d), pipelines_after_plain);
    /* The context builds the programs in the float mode of game code, which only the pictures of
     * a stepped run show. Checked here: the callback runs, and the call ends, under the rounding
     * mode of the caller. */
    int lit = 0;
    if (zr_scene_set_lighting(c, ZR_LIGHTING_PIXEL) == ZR_LIGHTING_PIXEL) {
        struct Seen {
            int calls = 0, other = 0;
        } seen;
        const int rounding = std::fegetround();
        std::fesetround(FE_UPWARD);
        lit = zr_context_warm_draw_programs(
            c, true, true,
            [](void *user) {
                Seen *s = static_cast<Seen *>(user);
                s->calls++;
                s->other += std::fegetround() != FE_UPWARD;
                return true;
            },
            &seen);
        ZTEST_CHECK_EQ(std::fegetround(), FE_UPWARD);
        std::fesetround(rounding);
        ZTEST_CHECK(lit > 0);
        ZTEST_CHECK_EQ(seen.calls, lit + 1);
        ZTEST_CHECK_EQ(seen.other, 0);
    }
    int reflecting = 0;
    if (zr_gpu_outputs_supported(d, (1 << ZR_GPU_OUTPUT_REFLECT) | (1 << ZR_GPU_OUTPUT_NORMAL))) {
        ZrPictureOptions options = {};
        zr_context_picture_options(c, &options);
        options.reflections = 1;
        zr_context_set_picture_options(c, &options);
        ZTEST_CHECK_EQ(zr_context_warm_draw_programs(c, false, true, nullptr, nullptr), 0);
        reflecting = zr_context_warm_draw_programs(c, true, true, nullptr, nullptr);
        ZTEST_CHECK(reflecting > 0);
        /* With another option that reads an output, both sets of the scene's passes are built: the
         * one of the frames none of whose surfaces reflects is there when the reflections go. */
        if (zr_gpu_outputs_supported(d, 1 << ZR_GPU_OUTPUT_BASE_COLOR)) {
            options.glow = 1;
            zr_context_set_picture_options(c, &options);
            /* The glow reads the base color, which a pass draws for it only in a game that gives
             * glowing parts: for another game the sets are those built already. */
            ZTEST_CHECK_EQ(zr_context_warm_draw_programs(c, true, false, nullptr, nullptr), 0);
            ZTEST_CHECK(zr_context_warm_draw_programs(c, true, true, nullptr, nullptr) > 0);
            options.reflections = 0;
            zr_context_set_picture_options(c, &options);
            ZTEST_CHECK_EQ(zr_context_warm_draw_programs(c, true, true, nullptr, nullptr), 0);
        }
    }
    ZTEST_CHECK_EQ(zr_gpu_error_count(d), 0);
    zr_context_destroy(c);
    /* The dynamic shadows alone, under the lighting per vertex, bring the lit programs too. */
    int shadowed = 0;
    c = zr_context_create(&context_desc);
    ZTEST_CHECK(c != nullptr);
    if (c && zr_scene_set_shadows(c, ZR_SHADOWS_DYNAMIC) == ZR_SHADOWS_DYNAMIC) {
        shadowed = zr_context_warm_draw_programs(c, true, true, nullptr, nullptr);
        ZTEST_CHECK(shadowed > plain);
        ZTEST_CHECK_EQ(zr_gpu_error_count(zr_context_gpu(c)), 0);
    }
    zr_context_destroy(c);
    /* Full graphics options: warm-up builds draw programs and all active picture/effect/cinema/
     * bounce/contact/reflection passes up front, and repeating it builds nothing further. */
    int full_draws = 0, full_images = 0;
    c = zr_context_create(&context_desc);
    ZTEST_CHECK(c != nullptr);
    if (c) {
        ZrGpuDevice *fd = zr_context_gpu(c);
        zr_scene_set_lighting(c, ZR_LIGHTING_PIXEL);
        zr_scene_set_shadows(c, ZR_SHADOWS_DYNAMIC);
        ZrPictureOptions all = {};
        zr_context_picture_options(c, &all);
        all.dither = 1;
        all.occlusion = 1;
        all.glow = 1;
        all.reflections = 1;
        all.bounce = 1;
        all.antialiasing = ZR_ANTIALIASING_SMAA;
        all.tone_mapping = ZR_TONE_MAPPING_AGX;
        all.dof = ZR_DOF_ON;
        all.lens_flare = 1;
        zr_context_set_picture_options(c, &all);
        const int img0 = zr_gpu_image_program_count(fd);
        struct ProgressSeen {
            int calls = 0, last_done = -1, last_total = 0;
            bool monotonic = true, started_zero = false;
        } prog;
        full_draws = zr_context_warm_programs(
            c, true, true,
            [](int done, int total, void *user) -> bool {
                ProgressSeen *p = static_cast<ProgressSeen *>(user);
                if (p->calls == 0)
                    p->started_zero = (done == 0);
                if (done < p->last_done || done > total || total <= 0)
                    p->monotonic = false;
                p->last_done = done;
                p->last_total = total;
                p->calls++;
                return true;
            },
            &prog);
        full_images = zr_gpu_image_program_count(fd) - img0;
        ZTEST_CHECK(full_draws > plain);
        ZTEST_CHECK(full_images > 10);
        ZTEST_CHECK(prog.started_zero);
        ZTEST_CHECK(prog.monotonic);
        ZTEST_CHECK(prog.calls > 2);
        ZTEST_CHECK_EQ(prog.last_done, prog.last_total);
        const int img1 = zr_gpu_image_program_count(fd);
        ZTEST_CHECK_EQ(zr_context_warm_draw_programs(c, true, true, nullptr, nullptr), 0);
        ZTEST_CHECK_EQ(zr_gpu_image_program_count(fd), img1);
        ZTEST_CHECK_EQ(zr_gpu_error_count(fd), 0);
        zr_context_destroy(c);
    }
    std::printf("warm-up of a context: %d programs with the first settings, %d more lit per pixel, %d more with the "
                "reflections; %d with the dynamic shadows alone; %d draw + %d picture programs with all options\n",
                plain, lit, reflecting, shadowed, full_draws, full_images);
    if (set_before)
        ztest_setenv("ZOHAR_GPU_WARM", before_value.c_str());
    else
        ztest_unsetenv("ZOHAR_GPU_WARM");
}

int main(int argc, char **argv) {
    zlog_add_console_sink();
    std::string backend = argc > 2 ? argv[2] : "default";
    int preference = backend == "vulkan" ? ZR_GPU_BACKEND_VULKAN
                     : backend == "dx12" ? ZR_GPU_BACKEND_DX12
                                         : ZR_GPU_BACKEND_DEFAULT;
    dev = zr_gpu_create(nullptr, 0, 0, preference);
    if (!dev) {
        /* A machine without this backend skips the test instead of failing it. */
        std::printf("no device for backend '%s', skipped\n", backend.c_str());
        return 77;
    }
    ZrGpuInfo info;
    zr_gpu_get_info(dev, &info);
    std::printf("adapter: %s (%s)\n", info.adapter, info.backend);
    color = zr_gpu_texture_create(dev, W, H, ZR_GPU_FORMAT_RGBA8,
                                  ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE |
                                      ZR_GPU_USAGE_COPY_DEST);
    depth = zr_gpu_texture_create(dev, W, H, ZR_GPU_FORMAT_DEPTH24_STENCIL8, ZR_GPU_USAGE_TARGET);
    ZTEST_CHECK(color && depth);

    /* ---- Coverage: a quad covers the pixels whose centres it contains, right and bottom edges excluded ---- */
    {
        begin(0, 0, 0, 0);
        std::vector<ZrGpuVertex> v;
        quad(v, 8, 8, 24, 24, 0, 255, 255, 255, 128);
        draw(base_desc(), v);
        read();
        ZTEST_CHECK(near(8, 8, 255, 255, 255));
        ZTEST_CHECK(near(23, 23, 255, 255, 255));
        ZTEST_CHECK(near(7, 8, 0, 0, 0));
        ZTEST_CHECK(near(24, 23, 0, 0, 0));
        ZTEST_CHECK(near(23, 24, 0, 0, 0));
    }

    /* ---- Factors above 1.0: additive and subtractive with alpha 200 and FIX 255 ---- */
    {
        ZrGpuPipelineDesc add = base_desc();
        add.blend_enable = 1;
        add.blend_a = ZR_SEL_CS;
        add.blend_b = ZR_SEL_ZERO;
        add.blend_c = ZR_SEL_ONE;
        add.blend_d = ZR_SEL_CD;
        ZrGpuPipelineDesc sub = add;
        sub.blend_a = ZR_SEL_ZERO;
        sub.blend_b = ZR_SEL_CS;
        std::vector<ZrGpuVertex> v;
        quad(v, 0, 0, W, H, 0, 60, 100, 10, 200);
        ZrGpuDrawParams params = default_params();
        params.premultiply = ZR_PREMULTIPLY_ALPHA;
        begin(20 / 255.0f, 20 / 255.0f, 20 / 255.0f, 0);
        draw(add, v, nullptr, &params);
        read();
        ZTEST_CHECK(near(32, 32, 114, 176, 36, 2)); /* 20 + c * 200 / 128 */
        begin(200 / 255.0f, 200 / 255.0f, 200 / 255.0f, 0);
        params.premultiply = ZR_PREMULTIPLY_FIX;
        params.fix = 255;
        draw(sub, v, nullptr, &params);
        read();
        ZTEST_CHECK(near(32, 32, 80, 1, 180, 2)); /* 200 - c * 255 / 128 */
    }

    /* ---- Every blend equation with the source alpha and FIX below, at and above 128, against the
     * console's arithmetic: the target's share may be negative or above one, the source's term
     * above 255, and only the result is clamped. Each equation in a cell of 8 by 8 pixels over a
     * cell of the target's color. ---- */
    {
        const int colors[2][2][3] = {{{200, 100, 40}, {64, 128, 191}}, {{250, 30, 140}, {230, 240, 10}}};
        const int factors[5] = {64, 128, 129, 200, 255};
        int checked = 0;
        for (const auto &pair : colors) {
            for (int factor : factors) {
                begin(0, 0, 0, 0);
                struct Cell {
                    int a, b, c, d, x, y;
                };
                std::vector<Cell> cells;
                for (int a = 0; a < 3; a++)
                    for (int b = 0; b < 3; b++)
                        for (int dd = 0; dd < 3; dd++)
                            for (int c : {ZR_SEL_AS, ZR_SEL_FIX}) {
                                const int n = static_cast<int>(cells.size());
                                cells.push_back({a, b, c, dd, (n % 8) * 8, (n / 8) * 8});
                            }
                for (const Cell &cell : cells) {
                    std::vector<ZrGpuVertex> under, over;
                    quad(under, cell.x, cell.y, cell.x + 8, cell.y + 8, 0, static_cast<uint8_t>(pair[1][0]),
                         static_cast<uint8_t>(pair[1][1]), static_cast<uint8_t>(pair[1][2]), 128);
                    draw(base_desc(), under);
                    ZrGpuPipelineDesc desc = base_desc();
                    desc.blend_enable = 1;
                    desc.blend_a = static_cast<uint8_t>(cell.a);
                    desc.blend_b = static_cast<uint8_t>(cell.b);
                    desc.blend_c = static_cast<uint8_t>(cell.c);
                    desc.blend_d = static_cast<uint8_t>(cell.d);
                    const uint8_t alpha = static_cast<uint8_t>(cell.c == ZR_SEL_AS ? factor : 128);
                    quad(over, cell.x, cell.y, cell.x + 8, cell.y + 8, 0, static_cast<uint8_t>(pair[0][0]),
                         static_cast<uint8_t>(pair[0][1]), static_cast<uint8_t>(pair[0][2]), alpha);
                    ZrGpuDrawParams params = default_params();
                    params.fix = static_cast<uint8_t>(cell.c == ZR_SEL_FIX ? factor : 128);
                    draw(desc, over, nullptr, &params);
                }
                read();
                for (const Cell &cell : cells) {
                    const int src_c = (cell.a == ZR_SEL_CS) - (cell.b == ZR_SEL_CS);
                    const int dst_c = (cell.a == ZR_SEL_CD) - (cell.b == ZR_SEL_CD);
                    if (factor <= 128) {
                        /* A coefficient of 1 + C has no blend state. */
                        if ((src_c == 1 && cell.d == ZR_SEL_CS) || (dst_c == 1 && cell.d == ZR_SEL_CD))
                            continue;
                    } else if ((cell.a == ZR_SEL_CD && cell.b == ZR_SEL_CS && cell.d != ZR_SEL_ZERO) ||
                               (cell.a == ZR_SEL_CS && cell.b == ZR_SEL_CD && cell.d == ZR_SEL_CS)) {
                        continue; /* the three forms that no pair of draws gives */
                    }
                    int expected[3];
                    for (int i = 0; i < 3; i++) {
                        const int sel[3] = {pair[0][i], pair[1][i], 0};
                        expected[i] = console_blend(sel, cell.a, cell.b, cell.d, factor);
                    }
                    /* The card rounds where the console rounds down, and a pair of draws rounds
                     * between them. */
                    const bool ok = near_values(cell.x + 4, cell.y + 4, expected, factor > 128 ? 3 : 2);
                    if (!ok)
                        std::fprintf(stderr, "  blend (%d - %d) * %d + %d at %d\n", cell.a, cell.b, cell.c, cell.d,
                                     factor);
                    ZTEST_CHECK(ok);
                    checked++;
                }
            }
        }
        std::printf("%d blend equations with factors below, at and above 1.0 checked\n", checked);
    }

    /* ---- Overlapping primitives of one draw whose alphas lie on both sides of 128 take the
     * blend in their order, from the streams and from buffers of compute work ---- */
    {
        struct Layer {
            float x0, y0, x1, y1;
            int color[3];
            int alpha;
        };
        const Layer layers[3] = {{0, 0, 40, 40, {250, 30, 140}, 200},
                                 {20, 20, 60, 60, {20, 200, 100}, 64},
                                 {10, 30, 50, 50, {100, 100, 100}, 255}};
        const int ground[3] = {230, 240, 10};
        auto expected_at = [&](int x, int y, int sel_a, int sel_b, int sel_d, int out[3]) {
            for (int i = 0; i < 3; i++) {
                int value = ground[i];
                for (const Layer &layer : layers) {
                    if (x >= layer.x0 && x < layer.x1 && y >= layer.y0 && y < layer.y1) {
                        const int sel[3] = {layer.color[i], value, 0};
                        value = console_blend(sel, sel_a, sel_b, sel_d, layer.alpha);
                    }
                }
                out[i] = value;
            }
        };
        std::vector<ZrGpuVertex> v;
        for (const Layer &layer : layers)
            quad(v, layer.x0, layer.y0, layer.x1, layer.y1, 0, static_cast<uint8_t>(layer.color[0]),
                 static_cast<uint8_t>(layer.color[1]), static_cast<uint8_t>(layer.color[2]),
                 static_cast<uint8_t>(layer.alpha));
        const int points[8][2] = {{5, 5}, {30, 25}, {30, 35}, {15, 35}, {45, 45}, {55, 55}, {25, 45}, {35, 10}};
        /* The normal blend, and the darkening Cd * As. */
        const int forms[2][3] = {{ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_CD}, {ZR_SEL_CD, ZR_SEL_ZERO, ZR_SEL_ZERO}};
        ZrGpuBuffer *vertices = zr_gpu_buffer_create_for(dev, v.size() * sizeof(ZrGpuVertex), ZR_GPU_BUFFER_VERTEX);
        ZrGpuBuffer *indices = zr_gpu_buffer_create_for(dev, v.size() * sizeof(uint32_t), ZR_GPU_BUFFER_INDEX);
        std::vector<uint32_t> order(v.size());
        for (size_t i = 0; i < order.size(); i++)
            order[i] = static_cast<uint32_t>(i);
        const bool buffers = vertices && indices;
        if (buffers) {
            zr_gpu_buffer_write(dev, vertices, 0, v.data(), v.size() * sizeof(ZrGpuVertex));
            zr_gpu_buffer_write(dev, indices, 0, order.data(), order.size() * sizeof(uint32_t));
        }
        for (const auto &form : forms) {
            ZrGpuPipelineDesc desc = base_desc();
            desc.blend_enable = 1;
            desc.blend_a = static_cast<uint8_t>(form[0]);
            desc.blend_b = static_cast<uint8_t>(form[1]);
            desc.blend_c = ZR_SEL_AS;
            desc.blend_d = static_cast<uint8_t>(form[2]);
            for (int from_buffers = 0; from_buffers < (buffers ? 2 : 1); from_buffers++) {
                begin(ground[0] / 255.0f, ground[1] / 255.0f, ground[2] / 255.0f, 1.0f);
                ZrGpuDrawParams params = default_params();
                if (from_buffers)
                    zr_gpu_draw_indexed_from(dev, zr_gpu_pipeline_get(dev, &desc), nullptr, 0, vertices, indices, 0,
                                             static_cast<uint32_t>(v.size()), 0, &params);
                else
                    draw(desc, v, nullptr, &params);
                read();
                for (const auto &point : points) {
                    int expected[3];
                    expected_at(point[0], point[1], form[0], form[1], form[2], expected);
                    const bool ok = near_values(point[0], point[1], expected, 4);
                    if (!ok)
                        std::fprintf(stderr, "  form (%d - %d) * As + %d, %s\n", form[0], form[1], form[2],
                                     from_buffers ? "from buffers" : "from the streams");
                    ZTEST_CHECK(ok);
                }
            }
        }
        zr_gpu_buffer_destroy(dev, vertices);
        zr_gpu_buffer_destroy(dev, indices);
    }

    /* ---- A texture's alpha above 128 in part of a draw: the normal blend per pixel ---- */
    {
        ZrGpuTexture *tex =
            zr_gpu_texture_create(dev, 2, 1, ZR_GPU_FORMAT_RGBA8, ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
        const uint8_t texels[8] = {40, 40, 40, 64, 40, 40, 40, 225};
        zr_gpu_texture_write(dev, tex, 0, 0, 2, 1, texels);
        begin(43 / 255.0f, 43 / 255.0f, 45 / 255.0f, 1.0f);
        ZrGpuPipelineDesc desc = base_desc();
        desc.blend_enable = 1;
        desc.blend_a = ZR_SEL_CS;
        desc.blend_b = ZR_SEL_CD;
        desc.blend_c = ZR_SEL_AS;
        desc.blend_d = ZR_SEL_CD;
        std::vector<ZrGpuVertex> v;
        quad(v, 0, 0, 64, 64, 0, 128, 128, 128, 128);
        ZrGpuDrawParams params = default_params();
        draw(desc, v, tex, &params, ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V);
        read();
        /* 43 + (40 - 43) * 64 / 128 and 43 + (40 - 43) * 225 / 128, the second darker than the
         * smoke's own color. */
        ZTEST_CHECK(near(16, 32, 41, 41, 42, 1));
        ZTEST_CHECK(near(48, 32, 37, 37, 36, 1));
        zr_gpu_texture_destroy(dev, tex);
    }

    /* ---- Depth: greater-or-equal, larger is nearer, equal passes ---- */
    {
        begin(0, 0, 0, 0);
        ZrGpuPipelineDesc desc = base_desc();
        desc.depth_test = ZR_DEPTH_GEQUAL;
        desc.depth_write = 1;
        std::vector<ZrGpuVertex> near_quad, far_quad, equal_quad, greater;
        quad(near_quad, 0, 0, 32, 64, 1000000, 255, 0, 0, 128);
        quad(far_quad, 0, 0, 64, 32, 999999, 0, 255, 0, 128);
        quad(equal_quad, 0, 48, 16, 64, 1000000, 0, 0, 255, 128);
        draw(desc, near_quad);
        draw(desc, far_quad);
        draw(desc, equal_quad);
        /* A strict test rejects the equal value. */
        ZrGpuPipelineDesc strict = desc;
        strict.depth_test = ZR_DEPTH_GREATER;
        quad(greater, 16, 48, 32, 64, 1000000, 255, 255, 255, 128);
        draw(strict, greater);
        read();
        ZTEST_CHECK(near(8, 8, 255, 0, 0));   /* far quad hidden behind the near one */
        ZTEST_CHECK(near(48, 8, 0, 255, 0));  /* far quad visible where nothing is nearer */
        ZTEST_CHECK(near(8, 56, 0, 0, 255));  /* equal depth passes */
        ZTEST_CHECK(near(24, 56, 255, 0, 0)); /* strict test does not */
        /* The largest depth value survives the trip through the depth buffer. */
        begin(0, 0, 0, 0);
        std::vector<ZrGpuVertex> top, below;
        quad(top, 0, 0, 64, 64, 16777215, 10, 20, 30, 128);
        quad(below, 0, 0, 64, 64, 16777214, 200, 200, 200, 128);
        draw(desc, top);
        draw(desc, below);
        read();
        ZTEST_CHECK(near(32, 32, 10, 20, 30));
    }

    /* ---- Mask bit: write, test both ways, flip while testing, color-masked marking ---- */
    {
        begin(0, 0, 0, 0);
        ZrGpuPipelineDesc mark = base_desc();
        mark.mask_write = ZR_MASK_WRITE_SET;
        mark.color_mask = 0; /* marks without drawing color */
        std::vector<ZrGpuVertex> left, all;
        quad(left, 0, 0, 32, 64, 0, 255, 255, 255, 128);
        quad(all, 0, 0, 64, 64, 0, 0, 255, 0, 128);
        draw(mark, left);
        ZrGpuPipelineDesc where_set = base_desc();
        where_set.mask_test = ZR_MASK_TEST_SET;
        draw(where_set, all);
        read();
        ZTEST_CHECK(near(8, 8, 0, 255, 0));
        ZTEST_CHECK(near(48, 8, 0, 0, 0));

        /* Draw where the bit is clear and set it: a second identical draw then changes nothing. */
        zr_gpu_pass_begin(dev, color, depth, nullptr); /* the read ended the pass, continue without clearing */
        ZrGpuPipelineDesc once = base_desc();
        once.mask_test = ZR_MASK_TEST_CLEAR;
        once.mask_write = ZR_MASK_WRITE_SET;
        once.blend_enable = 1;
        once.blend_a = ZR_SEL_CS;
        once.blend_b = ZR_SEL_ZERO;
        once.blend_c = ZR_SEL_AS;
        once.blend_d = ZR_SEL_CD; /* additive */
        std::vector<ZrGpuVertex> add;
        quad(add, 0, 0, 64, 64, 0, 100, 0, 0, 128);
        draw(once, add);
        draw(once, add);
        read();
        ZTEST_CHECK(near(48, 8, 100, 0, 0)); /* added once, not twice */
        ZTEST_CHECK(near(8, 8, 0, 255, 0));  /* already marked: untouched */
    }

    /* ---- Alpha test, both senses ---- */
    {
        begin(0, 0, 0, 0);
        std::vector<ZrGpuVertex> low, high;
        quad(low, 0, 0, 32, 64, 0, 255, 0, 0, 0x3F);
        quad(high, 32, 0, 64, 64, 0, 0, 255, 0, 0x40);
        ZrGpuDrawParams params = default_params();
        params.alpha_test = ZR_ATEST_GEQUAL;
        params.alpha_ref = 0x40;
        draw(base_desc(), low, nullptr, &params);
        draw(base_desc(), high, nullptr, &params);
        read();
        ZTEST_CHECK(near(8, 8, 0, 0, 0));
        ZTEST_CHECK(near(48, 8, 0, 255, 0));
        begin(0, 0, 0, 0);
        params.alpha_test_invert = 1;
        draw(base_desc(), low, nullptr, &params);
        draw(base_desc(), high, nullptr, &params);
        read();
        ZTEST_CHECK(near(8, 8, 255, 0, 0));
        ZTEST_CHECK(near(48, 8, 0, 0, 0));
    }

    /* ---- Textures: nearest sampling, the four texture functions, fog ---- */
    {
        ZrGpuTexture *tex =
            zr_gpu_texture_create(dev, 2, 2, ZR_GPU_FORMAT_RGBA8, ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
        const uint8_t texels[16] = {200, 0, 0, 128, 0, 200, 0, 128, 0, 0, 200, 64, 100, 100, 100, 0};
        zr_gpu_texture_write(dev, tex, 0, 0, 2, 2, texels);
        begin(0, 0, 0, 0);
        std::vector<ZrGpuVertex> v;
        quad(v, 0, 0, 64, 64, 0, 64, 128, 255, 100);
        ZrGpuDrawParams params = default_params();
        draw(base_desc(), v, tex, &params, ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V);
        read();
        ZTEST_CHECK(near(16, 16, 100, 0, 0)); /* 200 * 64 / 128 */
        ZTEST_CHECK(near(48, 16, 0, 200, 0)); /* 200 * 128 / 128 */
        ZTEST_CHECK(near(16, 48, 0, 0, 255)); /* 200 * 255 / 128 clamps */
        ZTEST_CHECK(near(48, 48, 50, 100, 199));
        begin(0, 0, 0, 0);
        params.tfx = ZR_TFX_DECAL;
        draw(base_desc(), v, tex, &params, ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V);
        read();
        ZTEST_CHECK(near(16, 16, 200, 0, 0));
        ZTEST_CHECK(near(48, 48, 100, 100, 100));
        begin(0, 0, 0, 0);
        params.tfx = ZR_TFX_HIGHLIGHT;
        draw(base_desc(), v, tex, &params, ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V);
        read();
        ZTEST_CHECK(near(16, 16, 200, 100, 100)); /* 200 * 64 / 128 + 100 */
        /* Texture alpha takes part in the alpha test: texel 3 has alpha 0. */
        begin(0, 0, 0, 0);
        params.tfx = ZR_TFX_DECAL;
        params.alpha_test = ZR_ATEST_GREATER;
        params.alpha_ref = 0;
        draw(base_desc(), v, tex, &params, ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V);
        read();
        ZTEST_CHECK(near(48, 48, 0, 0, 0));
        ZTEST_CHECK(near(16, 48, 0, 0, 200));
        /* Fog: half way to the fog color. */
        begin(0, 0, 0, 0);
        std::vector<ZrGpuVertex> fogged;
        quad(fogged, 0, 0, 64, 64, 0, 200, 100, 0, 128);
        for (ZrGpuVertex &f : fogged)
            f.fog = 0.5f;
        params = default_params();
        params.fog_enable = 1;
        params.fog_r = 0;
        params.fog_g = 100;
        params.fog_b = 200;
        draw(base_desc(), fogged, nullptr, &params);
        read();
        ZTEST_CHECK(near(32, 32, 100, 100, 100));
        zr_gpu_texture_destroy(dev, tex);
    }

    /* ---- Perspective: texture coordinates follow q, colors do not ---- */
    {
        ZrGpuTexture *tex =
            zr_gpu_texture_create(dev, 64, 1, ZR_GPU_FORMAT_RGBA8, ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
        std::vector<uint8_t> ramp(64 * 4);
        for (int i = 0; i < 64; i++) {
            ramp[i * 4] = static_cast<uint8_t>(i * 4);
            ramp[i * 4 + 3] = 128;
        }
        zr_gpu_texture_write(dev, tex, 0, 0, 64, 1, ramp.data());
        begin(0, 0, 0, 0);
        /* Left edge at q = 1, right edge at q = 0.25: the right side is four times farther. */
        std::vector<ZrGpuVertex> v;
        ZrGpuVertex c[4] = {{0, 0, 0, 1.0f, 0, 0, 128, 0, 128, 128, 1},
                            {64, 0, 0, 0.25f, 1, 0, 128, 255, 128, 128, 1},
                            {0, 64, 0, 1.0f, 0, 1, 128, 0, 128, 128, 1},
                            {64, 64, 0, 0.25f, 1, 1, 128, 255, 128, 128, 1}};
        for (int i : {0, 1, 2, 2, 1, 3})
            v.push_back(c[i]);
        ZrGpuDrawParams params = default_params();
        params.tfx = ZR_TFX_DECAL;
        params.tcc = 0;
        draw(base_desc(), v, tex, &params, ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V);
        read();
        /* At the middle of the screen, u = (0.5 * 0.25) / (0.5 * 1 + 0.5 * 0.25) = 0.2: texel 12 or 13. */
        ZTEST_CHECK(near(32, 32, 50, 0, 0, 6));
        begin(0, 0, 0, 0);
        draw(base_desc(), v, nullptr, &params);
        read();
        /* The green of the vertex colors is linear on the screen: half way at the middle. */
        ZTEST_CHECK(near(32, 32, 128, 129, 128, 3));
        zr_gpu_texture_destroy(dev, tex);
    }

/* ---- The level of a texture with smaller levels, from q as the original's rasteriser chose it ---- */
    {
        /* On the processor, against values worked out by hand: level = k + log2(1 / (q q_scale)) scale. */
        ZrGpuTextureLevels l = {};
        ZTEST_CHECK(zr_gpu_texture_level(&l, 0.5f) == 0.0f); /* none: level 0 */
        l.mode = ZR_GPU_LEVELS_LINEAR;
        l.k = -3.5625f;
        l.scale = 1.0f;
        l.max_level = 4;
        ZTEST_CHECK(zr_gpu_texture_level(&l, 1.0f / 64.0f) == 2.4375f);
        ZTEST_CHECK(zr_gpu_texture_level(&l, 0.5f) == 0.0f);         /* below 0: level 0 */
        ZTEST_CHECK(zr_gpu_texture_level(&l, 1.0f / 1024.0f) == 4.0f); /* past MXL */
        l.q_scale = 2.0f;                                             /* a zoomed view: one level less */
        ZTEST_CHECK(zr_gpu_texture_level(&l, 1.0f / 64.0f) == 1.4375f);
        l.q_scale = 0.0f;
        l.mode = ZR_GPU_LEVELS_NEAREST;
        ZTEST_CHECK(zr_gpu_texture_level(&l, 1.0f / 64.0f) == 2.0f);  /* 2.4375 to the nearest */
        ZTEST_CHECK(zr_gpu_texture_level(&l, 1.0f / 128.0f) == 3.0f); /* 3.4375 */
        l.k = 0.5f;
        l.scale = 2.0f; /* L = 1 */
        l.max_level = 5;
        ZTEST_CHECK(zr_gpu_texture_level(&l, 0.25f) == 5.0f); /* 4.5, a half up */
        l.mode = ZR_GPU_LEVELS_LINEAR;
        ZTEST_CHECK(zr_gpu_texture_level(&l, 0.25f) == 4.5f);
        l.scale = 0.0f; /* LCM 1: K everywhere */
        l.k = 2.25f;
        ZTEST_CHECK(zr_gpu_texture_level(&l, 1.0f / 512.0f) == 2.25f && zr_gpu_texture_level(&l, 1.0f) == 2.25f);

        /* On the card: a 64 x 64 texture with its six smaller levels, each a flat color, red 36 times
         * its level. Eight bands of the target with q = 2^-j, j = 0 to 7. */
        ZrGpuTexture *tex = zr_gpu_texture_create_levels(dev, 64, 64, ZR_GPU_FORMAT_RGBA8,
                                                         ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST, 7);
        ZTEST_CHECK_EQ(zr_gpu_texture_levels(tex), 7);
        for (int level = 0; level < 7; level++) {
            const int side = 64 >> level;
            std::vector<uint8_t> flat(static_cast<size_t>(side) * side * 4);
            for (size_t i = 0; i < flat.size(); i += 4) {
                flat[i] = static_cast<uint8_t>(36 * level);
                flat[i + 1] = 0;
                flat[i + 2] = static_cast<uint8_t>(255 - 36 * level);
                flat[i + 3] = 128;
            }
            zr_gpu_texture_write_level(dev, tex, level, flat.data());
        }
        auto bands = [&](const ZrGpuTextureLevels &levels, int sampler) {
            begin(0, 0, 0, 0);
            std::vector<ZrGpuVertex> v;
            for (int j = 0; j < 8; j++) {
                const size_t at = v.size();
                quad(v, static_cast<float>(j * 8), 0, static_cast<float>(j * 8 + 8), 64, 0, 128, 128, 128, 128);
                for (size_t i = at; i < v.size(); i++)
                    v[i].q = std::ldexp(1.0f, -j);
            }
            ZrGpuDrawParams params = default_params();
            params.tfx = ZR_TFX_DECAL;
            params.tcc = 0;
            params.levels = levels;
            draw(base_desc(), v, tex, &params, sampler);
            read();
        };
        ZrGpuTextureLevels nearest = {};
        nearest.mode = ZR_GPU_LEVELS_NEAREST;
        nearest.k = -0.25f; /* level j - 0.25, to the nearest: j */
        nearest.scale = 1.0f;
        nearest.max_level = 6;
        nearest.min_linear = 1;
        bands(nearest, ZR_SAMPLER_LINEAR);
        for (int j = 0; j < 8; j++) {
            const int level = std::min(j, 6);
            ZTEST_CHECK(near(j * 8 + 4, 32, 36 * level, 0, 255 - 36 * level));
        }
        /* Between levels: halfway from level j - 1 to j. */
        ZrGpuTextureLevels linear = nearest;
        linear.mode = ZR_GPU_LEVELS_LINEAR;
        linear.k = -0.5f;
        bands(linear, ZR_SAMPLER_LINEAR);
        ZTEST_CHECK(near(4, 32, 0, 0, 255));
        for (int j = 1; j < 7; j++)
            ZTEST_CHECK(near(j * 8 + 4, 32, 36 * j - 18, 0, 255 - (36 * j - 18), 2));
        /* The factor on q of a zoomed view takes two levels less, and a highest level stops them. */
        ZrGpuTextureLevels zoomed = nearest;
        zoomed.q_scale = 4.0f;
        zoomed.max_level = 3;
        bands(zoomed, ZR_SAMPLER_LINEAR);
        for (int j = 0; j < 8; j++) {
            const int level = std::min(std::max(j - 2, 0), 3);
            ZTEST_CHECK(near(j * 8 + 4, 32, 36 * level, 0, 255 - 36 * level));
        }
        /* A draw that asks for no level samples level 0, however small the texture is drawn. */
        bands(ZrGpuTextureLevels{}, ZR_SAMPLER_LINEAR);
        for (int j = 0; j < 8; j++)
            ZTEST_CHECK(near(j * 8 + 4, 32, 0, 0, 255));
        zr_gpu_texture_destroy(dev, tex);
    }

/* ---- video.mipmaps "all": levels made from a known pattern ---- */
    {
        /* A 4 x 4 checker of black and white texels, opaque: level 1 is one grey in linear light (the
         * stored level nearest half the light, 188), level 2 the same. */
        std::vector<uint8_t> checker(4 * 4 * 4);
        for (int i = 0; i < 16; i++) {
            const uint8_t v = ((i % 4) + (i / 4)) % 2 ? 255 : 0;
            checker[i * 4] = checker[i * 4 + 1] = checker[i * 4 + 2] = v;
            checker[i * 4 + 3] = 128;
        }
        ZTEST_CHECK_EQ(zr_texture_levels_count(4, 4), 3);
        ZTEST_CHECK_EQ(zr_texture_levels_count(8, 2), 4);
        std::vector<uint8_t> chain(zr_texture_levels_bytes(4, 4, 3));
        ZTEST_CHECK_EQ(chain.size(), (16u + 4u + 1u) * 4u);
        ZTEST_CHECK_EQ(zr_texture_levels_generate(checker.data(), 4, 4, 0, chain.data()), 3);
        ZTEST_CHECK(std::memcmp(chain.data(), checker.data(), checker.size()) == 0);
        for (int t = 16; t < 21; t++) {
            ZTEST_CHECK_EQ(chain[t * 4], 188);
            ZTEST_CHECK_EQ(chain[t * 4 + 3], 128);
        }
        /* The color of a clear texel does not bleed in: a red opaque texel beside three clear green
         * ones gives red, at a quarter of the alpha. */
        uint8_t mixed[2 * 2 * 4] = {255, 0, 0, 128, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0};
        uint8_t mixed_chain[(4 + 1) * 4];
        ZTEST_CHECK_EQ(zr_texture_levels_generate(mixed, 2, 2, 0, mixed_chain), 2);
        ZTEST_CHECK(mixed_chain[16] == 255 && mixed_chain[17] == 0 && mixed_chain[19] == 32);
        /* A cut-out: an 8 x 8 grille of one opaque texel in four (columns 0 and 4 and rows 0 and 4 of a
         * pattern of 16, here every second texel of every second row). An average lowers the alpha to
         * a quarter at level 1 and fails an alpha test at 64 everywhere; the levels keep a quarter of
         * their texels at or above the reference. */
        std::vector<uint8_t> grille(8 * 8 * 4, 0);
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                if (x % 2 == 0 && y % 2 == 0) {
                    uint8_t *p = &grille[(y * 8 + x) * 4];
                    p[0] = p[1] = p[2] = 200;
                    p[3] = 128;
                }
        std::vector<uint8_t> grille_chain(zr_texture_levels_bytes(8, 8, 4));
        ZTEST_CHECK_EQ(zr_texture_levels_generate(grille.data(), 8, 8, 64, grille_chain.data()), 4);
        int passing = 0;
        for (int t = 0; t < 16; t++)
            passing += grille_chain[(64 + t) * 4 + 3] >= 64;
        ZTEST_CHECK_EQ(passing, 16); /* level 1: every texel a quarter opaque, scaled up to pass */
        std::vector<uint8_t> plain_chain(grille_chain.size());
        zr_texture_levels_generate(grille.data(), 8, 8, 0, plain_chain.data());
        ZTEST_CHECK_EQ(plain_chain[64 * 4 + 3], 32); /* without the reference: the plain average */
    }

    /* ---- The card's level and the anisotropy (ZR_GPU_LEVELS_CARD) ---- */
    {
        ZTEST_CHECK_EQ(zr_gpu_sampler_anisotropy(16, ZR_SAMPLER_LINEAR), 4);
        ZTEST_CHECK_EQ(zr_gpu_sampler_anisotropy(8, ZR_SAMPLER_LINEAR | ZR_SAMPLER_CLAMP_U), 3);
        ZTEST_CHECK_EQ(zr_gpu_sampler_anisotropy(4, ZR_SAMPLER_LINEAR), 2);
        ZTEST_CHECK_EQ(zr_gpu_sampler_anisotropy(2, ZR_SAMPLER_LINEAR), 1);
        ZTEST_CHECK_EQ(zr_gpu_sampler_anisotropy(1, ZR_SAMPLER_LINEAR), 0);
        ZTEST_CHECK_EQ(zr_gpu_sampler_anisotropy(16, 0), 0); /* nearest: none */
        /* A 64 x 64 texture with flat colored levels drawn at 8 x 8 pixels: the card takes level 3. */
        ZrGpuTexture *tex = zr_gpu_texture_create_levels(dev, 64, 64, ZR_GPU_FORMAT_RGBA8,
                                                         ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST, 7);
        for (int level = 0; level < 7; level++) {
            const int side = 64 >> level;
            std::vector<uint8_t> flat(static_cast<size_t>(side) * side * 4);
            for (size_t i = 0; i < flat.size(); i += 4) {
                flat[i] = static_cast<uint8_t>(36 * level);
                flat[i + 1] = 0;
                flat[i + 2] = static_cast<uint8_t>(255 - 36 * level);
                flat[i + 3] = 128;
            }
            zr_gpu_texture_write_level(dev, tex, level, flat.data());
        }
        const uint64_t errors = zr_gpu_error_count(dev);
        for (int anisotropy : {0, 16}) {
            begin(0, 0, 0, 0);
            std::vector<ZrGpuVertex> v;
            quad(v, 0, 0, 8, 8, 0, 128, 128, 128, 128);
            ZrGpuDrawParams params = default_params();
            params.tfx = ZR_TFX_DECAL;
            params.tcc = 0;
            params.levels.mode = ZR_GPU_LEVELS_CARD;
            params.levels.min_linear = 1;
            params.levels.anisotropy = static_cast<uint8_t>(anisotropy);
            draw(base_desc(), v, tex, &params, ZR_SAMPLER_LINEAR);
            read();
            ZTEST_CHECK(near(4, 4, 108, 0, 147, 3));
        }
        /* A long thin quad, 64 texels across 64 pixels and 64 texels down 4 pixels: without anisotropy
         * the card takes the level of the shorter side (4), with 16 samples the level of the longer (0).
         * Each count between takes a level between, so each draws differently from none (a mask once
         * dropped 2x, 4x and 8x to none). */
        int none_red = -1, last_red = 256;
        for (int anisotropy : {0, 2, 4, 8, 16}) {
            begin(0, 0, 0, 0);
            std::vector<ZrGpuVertex> v;
            quad(v, 0, 0, 64, 4, 0, 128, 128, 128, 128);
            ZrGpuDrawParams params = default_params();
            params.tfx = ZR_TFX_DECAL;
            params.tcc = 0;
            params.levels.mode = ZR_GPU_LEVELS_CARD;
            params.levels.min_linear = 1;
            params.levels.anisotropy = static_cast<uint8_t>(anisotropy);
            draw(base_desc(), v, tex, &params, ZR_SAMPLER_LINEAR);
            read();
            const uint8_t *p = &pixels[(2 * W + 32) * 4];
            if (anisotropy == 0) {
                ZTEST_CHECK(p[0] >= 36 * 3);
                none_red = p[0];
            } else {
                ZTEST_CHECK(p[0] < none_red);
                ZTEST_CHECK(p[0] <= last_red);
            }
            if (anisotropy == 16)
                ZTEST_CHECK(p[0] <= 36 * 2);
            last_red = p[0];
        }
        /* Where the texture is drawn at more than half its size the card's level takes level 0 exactly as a
         * draw without levels does, with anisotropy or without: a checker whose smaller levels are grey,
         * over 48 x 48 pixels (the card's level 0.4) and 128 x 128 (magnified), is the same byte for byte.
         * Over 24 x 24 pixels (the card's level 1.4, used as 0.8) the grey levels blend in. */
        ZrGpuTexture *checker = zr_gpu_texture_create_levels(dev, 64, 64, ZR_GPU_FORMAT_RGBA8,
                                                             ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST, 7);
        for (int level = 0; level < 7; level++) {
            const int side = 64 >> level;
            std::vector<uint8_t> texels(static_cast<size_t>(side) * side * 4);
            for (int y = 0; y < side; y++)
                for (int x = 0; x < side; x++) {
                    uint8_t *t = &texels[(static_cast<size_t>(y) * side + x) * 4];
                    const uint8_t value = level > 0 ? 128 : ((x / 3 + y / 5) % 2 ? 230 : 20);
                    t[0] = value;
                    t[1] = static_cast<uint8_t>(level > 0 ? 128 : x * 4);
                    t[2] = static_cast<uint8_t>(level > 0 ? 128 : 255 - y * 4);
                    t[3] = 128;
                }
            zr_gpu_texture_write_level(dev, checker, level, texels.data());
        }
        for (int side : {48, 128, 24}) {
            for (int anisotropy : {0, 16}) {
                std::vector<uint8_t> plain;
                for (int card = 0; card < 2; card++) {
                    begin(0, 0, 0, 0);
                    std::vector<ZrGpuVertex> v;
                    quad(v, 3, 5, 3 + side, 5 + side, 0, 128, 128, 128, 128);
                    ZrGpuDrawParams params = default_params();
                    params.tfx = ZR_TFX_DECAL;
                    params.tcc = 0;
                    if (card) {
                        params.levels.mode = ZR_GPU_LEVELS_CARD;
                        params.levels.min_linear = 1;
                        params.levels.anisotropy = static_cast<uint8_t>(anisotropy);
                    }
                    draw(base_desc(), v, checker, &params, ZR_SAMPLER_LINEAR);
                    read();
                    if (!card)
                        plain = pixels;
                }
                if (side == 24)
                    ZTEST_CHECK(pixels != plain);
                else
                    ZTEST_CHECK(pixels == plain);
            }
        }
        ZTEST_CHECK_EQ(zr_gpu_error_count(dev), errors);
        zr_gpu_texture_destroy(dev, checker);
        zr_gpu_texture_destroy(dev, tex);
    }

    /* ---- Capture in the middle of a frame and redraw of the capture ---- */
    {
        ZrGpuTexture *capture =
            zr_gpu_texture_create(dev, W, H, ZR_GPU_FORMAT_RGBA8, ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
        begin(0, 0, 0, 0);
        std::vector<ZrGpuVertex> first, second, redraw;
        quad(first, 0, 0, 32, 32, 0, 255, 0, 0, 128);
        draw(base_desc(), first);
        zr_gpu_copy(dev, color, capture);
        zr_gpu_pass_begin(dev, color, depth, nullptr); /* continue the frame without clearing */
        quad(second, 0, 0, 64, 64, 0, 0, 0, 255, 128);
        draw(base_desc(), second);
        /* The captured picture, drawn into the lower right quarter at half size. */
        quad(redraw, 32, 32, 64, 64, 0, 128, 128, 128, 128);
        ZrGpuDrawParams params = default_params();
        params.tcc = 0;
        draw(base_desc(), redraw, capture, &params, ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V);
        read();
        ZTEST_CHECK(near(8, 8, 0, 0, 255));
        ZTEST_CHECK(near(40, 40, 255, 0, 0)); /* the red quarter of the capture */
        ZTEST_CHECK(near(56, 56, 0, 0, 0));   /* the capture's empty part */
        zr_gpu_texture_destroy(dev, capture);
    }

    /* ---- One texel per pixel with point sampling: every pixel gets its own texel ---- */
    {
        ZrGpuTexture *tex =
            zr_gpu_texture_create(dev, W, H, ZR_GPU_FORMAT_RGBA8, ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
        std::vector<uint8_t> image(W * H * 4);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                uint8_t *p = &image[(y * W + x) * 4];
                p[0] = static_cast<uint8_t>(x * 4);
                p[1] = static_cast<uint8_t>(y * 4);
                p[2] = static_cast<uint8_t>((x ^ y) & 1 ? 255 : 0);
                p[3] = 128;
            }
        zr_gpu_texture_write(dev, tex, 0, 0, W, H, image.data());
        begin(0, 0, 0, 0);
        std::vector<ZrGpuVertex> v;
        /* A quarter of the picture, moved: texel (16 + i, 16 + j) lands on pixel (8 + i, 24 + j). */
        quad(v, 8, 24, 40, 56, 0, 128, 128, 128, 128, 0.25f, 0.25f, 0.75f, 0.75f);
        ZrGpuDrawParams params = default_params();
        params.tfx = ZR_TFX_DECAL;
        draw(base_desc(), v, tex, &params, ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V);
        read();
        int wrong = 0;
        for (int j = 0; j < 32; j++)
            for (int i = 0; i < 32; i++) {
                const uint8_t *got = &pixels[((24 + j) * W + 8 + i) * 4];
                const uint8_t *want = &image[((16 + j) * W + 16 + i) * 4];
                wrong += got[0] != want[0] || got[1] != want[1] || got[2] != want[2];
            }
        ZTEST_CHECK_EQ(wrong, 0);
        zr_gpu_texture_destroy(dev, tex);
    }

    /* ---- Scissor and lines ---- */
    {
        begin(0, 0, 0, 0);
        std::vector<ZrGpuVertex> v;
        quad(v, 0, 0, 64, 64, 0, 255, 255, 255, 128);
        ZrGpuDrawParams params = default_params();
        params.scissor_enable = 1;
        params.scissor_x = 16;
        params.scissor_y = 16;
        params.scissor_w = 8;
        params.scissor_h = 8;
        draw(base_desc(), v, nullptr, &params);
        ZrGpuPipelineDesc lines = base_desc();
        lines.topology = ZR_TOPOLOGY_LINES;
        std::vector<ZrGpuVertex> line = {{0, 40, 0, 1, 0, 0, 0, 255, 0, 128, 1},
                                         {64, 40, 0, 1, 0, 0, 0, 255, 0, 128, 1}};
        draw(lines, line);
        read();
        ZTEST_CHECK(near(16, 16, 255, 255, 255));
        ZTEST_CHECK(near(23, 23, 255, 255, 255));
        ZTEST_CHECK(near(24, 24, 0, 0, 0));
        ZTEST_CHECK(near(15, 16, 0, 0, 0));
        ZTEST_CHECK(near(30, 40, 0, 255, 0));
    }

    /* ---- Extra outputs: what each draw writes beside the picture, and a picture that does not change ---- */
    {
        const int all = (1 << ZR_GPU_OUTPUT_KINDS) - 1;
        if (!zr_gpu_outputs_supported(dev, all)) {
            std::printf("extra outputs: not on this device\n");
        } else {
            ZrGpuTexture *outputs[ZR_GPU_OUTPUT_KINDS];
            for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++)
                outputs[k] = zr_gpu_texture_create(dev, W, H, zr_gpu_output_format(k),
                                                   ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_COPY_SOURCE);
            ZrGpuTexture *plain =
                zr_gpu_texture_create(dev, W, H, ZR_GPU_FORMAT_RGBA8, ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_COPY_SOURCE);
            /* A depth that can be sampled draws like one that cannot. */
            ZrGpuTexture *sampled_depth = zr_gpu_texture_create(dev, W, H, ZR_GPU_FORMAT_DEPTH24_STENCIL8,
                                                                ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED);
            ZTEST_CHECK(plain && sampled_depth);
            for (ZrGpuTexture *t : outputs)
                ZTEST_CHECK(t != nullptr);
            ZrGpuPipelineDesc moving = base_desc();
            moving.depth_test = ZR_DEPTH_GEQUAL;
            moving.depth_write = 1;
            moving.outputs = static_cast<uint8_t>(all);
            moving.output_write = static_cast<uint8_t>(all);
            moving.output_source = ZR_GPU_OUTPUT_VERTEX;
            ZrGpuPipelineDesc zeroing = moving;
            zeroing.output_source = ZR_GPU_OUTPUT_ZERO;
            ZrGpuPipelineDesc keeping = moving;
            keeping.output_write = 0;
            keeping.blend_enable = 1;
            keeping.blend_a = ZR_SEL_CS;
            keeping.blend_b = ZR_SEL_CD;
            keeping.blend_c = ZR_SEL_AS;
            keeping.blend_d = ZR_SEL_CD;
            keeping.depth_write = 0;
            ZrGpuPipelineDesc moving_plain = moving;
            moving_plain.outputs = moving_plain.output_write = 0;
            ZrGpuPipelineDesc keeping_plain = keeping;
            keeping_plain.outputs = 0;

            /* A textured quad with a perspective term, a quad over part of it, then a blended one. */
            uint8_t texels[4 * 4 * 4];
            for (int i = 0; i < 16; i++) {
                texels[i * 4] = static_cast<uint8_t>(i * 16);
                texels[i * 4 + 1] = static_cast<uint8_t>(255 - i * 9);
                texels[i * 4 + 2] = static_cast<uint8_t>(i * 5);
                texels[i * 4 + 3] = 128;
            }
            ZrGpuTexture *image =
                zr_gpu_texture_create(dev, 4, 4, ZR_GPU_FORMAT_RGBA8, ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
            zr_gpu_texture_write(dev, image, 0, 0, 4, 4, texels);
            std::vector<ZrGpuVertex> a, b, c, none;
            quad(a, 4, 4, 44, 36, 4000000, 200, 128, 90, 128);
            a[1].q = a[4].q = 0.5f;
            a[5].q = 0.75f;
            quad(b, 30, 20, 60, 60, 9000000, 60, 70, 200, 128);
            quad(c, 0, 30, 20, 50, 12000000, 255, 255, 255, 64);
            quad(none, 48, 2, 62, 16, 3000000, 10, 20, 30, 128);
            /* The motion of a: the frame before had it 3 pixels to the right and 2 up. b moves
             * nowhere, and one vertex of none has no position of the frame before. */
            std::vector<ZrGpuSurface> ma(a.size()), mb(b.size()), mnone(none.size());
            for (size_t i = 0; i < a.size(); i++)
                ma[i].previous = {a[i].x + 3.0f, a[i].y - 2.0f, a[i].q};
            for (size_t i = 0; i < b.size(); i++)
                mb[i].previous = {b[i].x, b[i].y, b[i].q};
            for (size_t i = 0; i < none.size(); i++)
                mnone[i].previous = {none[i].x - 5.0f, none[i].y, i == 1 || i == 4 ? 0.0f : none[i].q};
            ZrGpuDrawParams textured = default_params();
            auto frame = [&](ZrGpuTexture *target, ZrGpuTexture *const *outs, bool with_outputs) {
                ZrGpuClear clear = {true, true, true, 0.1f, 0.2f, 0.3f, 1.0f, 0, 0, true};
                zr_gpu_pass_begin_outputs(dev, target, outs, sampled_depth, &clear);
                uint32_t fa = zr_gpu_vertices(dev, a.data(), static_cast<uint32_t>(a.size()));
                uint32_t fb = zr_gpu_vertices(dev, b.data(), static_cast<uint32_t>(b.size()));
                uint32_t fc = zr_gpu_vertices(dev, c.data(), static_cast<uint32_t>(c.size()));
                uint32_t fn = zr_gpu_vertices(dev, none.data(), static_cast<uint32_t>(none.size()));
                if (with_outputs) {
                    zr_gpu_vertex_surface(dev, fa, ma.data(), static_cast<uint32_t>(ma.size()));
                    zr_gpu_vertex_surface(dev, fb, mb.data(), static_cast<uint32_t>(mb.size()));
                    zr_gpu_vertex_surface(dev, fn, mnone.data(), static_cast<uint32_t>(mnone.size()));
                }
                const ZrGpuPipelineDesc &m = with_outputs ? moving : moving_plain;
                const ZrGpuPipelineDesc &z = with_outputs ? zeroing : moving_plain;
                const ZrGpuPipelineDesc &k = with_outputs ? keeping : keeping_plain;
                zr_gpu_draw(dev, zr_gpu_pipeline_get(dev, &m), image, 0, fa, static_cast<uint32_t>(a.size()),
                            &textured);
                zr_gpu_draw(dev, zr_gpu_pipeline_get(dev, &m), nullptr, 0, fb, static_cast<uint32_t>(b.size()),
                            nullptr);
                zr_gpu_draw(dev, zr_gpu_pipeline_get(dev, &k), nullptr, 0, fc, static_cast<uint32_t>(c.size()),
                            nullptr);
                zr_gpu_draw(dev, zr_gpu_pipeline_get(dev, &m), nullptr, 0, fn, static_cast<uint32_t>(none.size()),
                            nullptr);
                /* A draw that writes zeros: the corner of b. */
                std::vector<ZrGpuVertex> corner;
                quad(corner, 56, 56, 64, 64, 15000000, 0, 0, 0, 128);
                uint32_t fz = zr_gpu_vertices(dev, corner.data(), static_cast<uint32_t>(corner.size()));
                zr_gpu_draw(dev, zr_gpu_pipeline_get(dev, &z), nullptr, 0, fz, static_cast<uint32_t>(corner.size()),
                            nullptr);
                zr_gpu_pass_end(dev);
            };
            frame(color, outputs, true);
            frame(plain, nullptr, false);
            std::vector<uint8_t> with(W * H * 4), without(W * H * 4);
            ZTEST_CHECK_EQ(zr_gpu_read(dev, color, 0, 0, W, H, with.data()), Z_OK);
            ZTEST_CHECK_EQ(zr_gpu_read(dev, plain, 0, 0, W, H, without.data()), Z_OK);
            for (int i = 0; i < W * H && with != without; i++) {
                if (std::memcmp(&with[i * 4], &without[i * 4], 4) != 0)
                    std::fprintf(stderr, "  pixel (%d,%d) is %d %d %d %d with the outputs, %d %d %d %d without\n",
                                 i % W, i / W, with[i * 4], with[i * 4 + 1], with[i * 4 + 2], with[i * 4 + 3],
                                 without[i * 4], without[i * 4 + 1], without[i * 4 + 2], without[i * 4 + 3]);
            }
            ZTEST_CHECK(with == without);

            std::vector<uint16_t> motion(W * H * 2);
            ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, outputs[ZR_GPU_OUTPUT_MOTION], 0, 0, W, H, motion.data()), Z_OK);
            auto half = [](uint16_t h) {
                const int exponent = (h >> 10) & 31, mantissa = h & 1023;
                const float value = exponent == 0 ? std::ldexp(static_cast<float>(mantissa), -24)
                                                  : std::ldexp(static_cast<float>(mantissa | 1024), exponent - 25);
                return (h & 0x8000) ? -value : value;
            };
            auto motion_near = [&](int x, int y, float mx, float my) {
                const float vx = half(motion[(y * W + x) * 2]), vy = half(motion[(y * W + x) * 2 + 1]);
                const bool ok = std::fabs(vx - mx) < 0.02f && std::fabs(vy - my) < 0.02f;
                if (!ok)
                    std::fprintf(stderr, "  motion (%d,%d) is %g %g, expected %g %g\n", x, y, vx, vy, mx, my);
                return ok;
            };
            ZTEST_CHECK(motion_near(6, 6, 3.0f, -2.0f));   /* a */
            ZTEST_CHECK(motion_near(28, 30, 3.0f, -2.0f)); /* a, near its far corner */
            ZTEST_CHECK(motion_near(10, 34, 3.0f, -2.0f)); /* a under the blended c */
            ZTEST_CHECK(motion_near(40, 30, 0.0f, 0.0f));  /* b over a */
            ZTEST_CHECK(motion_near(58, 58, 0.0f, 0.0f));  /* zeros over b */
            ZTEST_CHECK(motion_near(55, 10, 0.0f, 0.0f));  /* a vertex without a position before */
            ZTEST_CHECK(motion_near(2, 60, 0.0f, 0.0f));   /* cleared */
            std::vector<uint32_t> ids(W * H * 2, 1);
            ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, outputs[ZR_GPU_OUTPUT_ID], 0, 0, W, H, ids.data()), Z_OK);
            ZTEST_CHECK(ids[(6 * W + 6) * 2] == 0 && ids[(6 * W + 6) * 2 + 1] == 0);
            std::vector<uint8_t> base(W * H * 4, 1);
            ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, outputs[ZR_GPU_OUTPUT_BASE_COLOR], 0, 0, W, H, base.data()), Z_OK);
            ZTEST_CHECK(base[(6 * W + 6) * 4] == 0);

            /* The depth of the pass, read through its sampled view. */
            ZrGpuTexture *gray =
                zr_gpu_texture_create(dev, W, H, ZR_GPU_FORMAT_RGBA8, ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_COPY_SOURCE);
            const float raw[8] = {2, 0, 0, 0, 0, 0, 0, 0};
            if (zr_gpu_resolve(dev, gray, sampled_depth, ZR_GPU_RESOLVE_DEPTH, raw)) {
                std::vector<uint8_t> d(W * H * 4);
                ZTEST_CHECK_EQ(zr_gpu_read(dev, gray, 0, 0, W, H, d.data()), Z_OK);
                const uint8_t *p = &d[(40 * W + 40) * 4];
                ZTEST_CHECK_EQ((p[0] << 16) | (p[1] << 8) | p[2], 9000000);
            }
            zr_gpu_texture_destroy(dev, gray);
            zr_gpu_texture_destroy(dev, image);
            for (ZrGpuTexture *t : outputs)
                zr_gpu_texture_destroy(dev, t);
            zr_gpu_texture_destroy(dev, plain);
            zr_gpu_texture_destroy(dev, sampled_depth);
        }
    }

    /* ---- A draw lit per pixel between draws of the plain program with the same parameters: each
     * pipeline layout gets its parameters, also when they repeat those of the draw before ---- */
    if (zr_gpu_lighting_supported(dev)) {
        begin(0, 0, 0, 1);
        ZrGpuLighting record = {};
        record.program = ZR_GPU_LIGHT_PROGRAM_SHADE;
        for (int c = 0; c < 3; c++)
            record.material[c] = 1.0f;
        const uint32_t first_record = zr_gpu_lighting(dev, &record, 1);
        ZrGpuDrawParams plain_params = default_params();
        ZrGpuDrawParams lit_params = plain_params;
        lit_params.lighting = first_record + 1;
        ZrGpuPipelineDesc lit_desc = base_desc();
        lit_desc.lighting = 1;
        std::vector<ZrGpuVertex> left, middle, right;
        quad(left, 0, 0, 20, H, 0, 255, 0, 0, 128);
        quad(middle, 20, 0, 40, H, 0, 0, 255, 0, 128);
        quad(right, 40, 0, W, H, 0, 0, 0, 255, 128);
        draw(base_desc(), left, nullptr, &plain_params);
        draw(lit_desc, middle, nullptr, &lit_params);
        draw(base_desc(), right, nullptr, &plain_params);
        zr_gpu_pass_end(dev);
        read();
        ZTEST_CHECK(near(10, 32, 255, 0, 0));
        ZTEST_CHECK(near(30, 32, 0, 255, 0));
        ZTEST_CHECK(near(50, 32, 0, 0, 255));
    }

    /* ---- A second layer in the draw of the first gives what a second draw adding over the same
     * triangles gives: opaque first draws with a depth test, then the additive second strip, against
     * one draw with ZrGpuPipelineDesc.second, for factors at, below and above 1.0, whole levels,
     * a texture of the second layer, its alpha test, fog toward a color of each layer, and
     * triangles of one draw that overlap at different depths ---- */
    {
        /* Two textures of uneven texels, for the first and the second layer. */
        auto make_texture = [](uint32_t seed) {
            ZrGpuTexture *t = zr_gpu_texture_create(dev, 8, 8, ZR_GPU_FORMAT_RGBA8,
                                                    ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
            std::vector<uint8_t> texels(8 * 8 * 4);
            for (uint8_t &b : texels) {
                seed = seed * 1103515245u + 12345u;
                b = static_cast<uint8_t>(seed >> 16);
            }
            zr_gpu_texture_write(dev, t, 0, 0, 8, 8, texels.data());
            return t;
        };
        ZrGpuTexture *first_texture = make_texture(7), *second_texture = make_texture(99);
        const bool layers = zr_gpu_second_layers_supported(dev);
        const bool exact = zr_gpu_second_layers_exact(dev);
        std::printf("second layers: %s\n", !layers ? "no" : exact ? "yes, exact" : "yes, by the nearest rule");
        /* A quad across the target with a color per corner, so that the pixels take many values. */
        auto corners = [](std::vector<ZrGpuVertex> &out, float x0, float y0, float x1, float y1, uint32_t z,
                          const uint8_t c[4][4]) {
            ZrGpuVertex v[4] = {{x0, y0, float(z), 1, 0, 0, c[0][0], c[0][1], c[0][2], c[0][3], 1.0f},
                                {x1, y0, float(z), 1, 1, 0, c[1][0], c[1][1], c[1][2], c[1][3], 0.6f},
                                {x0, y1, float(z), 1, 0, 1, c[2][0], c[2][1], c[2][2], c[2][3], 0.25f},
                                {x1, y1, float(z), 1, 1, 1, c[3][0], c[3][1], c[3][2], c[3][3], 0.0f}};
            for (int i : {0, 1, 2, 2, 1, 3})
                out.push_back(v[i]);
        };
        const uint8_t first_colors[4][4] = {{0, 40, 255, 128}, {255, 127, 63, 128}, {31, 255, 200, 128}, {180, 90, 5, 128}};
        const uint8_t second_colors[4][4] = {{255, 0, 30, 0}, {10, 200, 255, 160}, {128, 64, 0, 255}, {77, 255, 140, 96}};
        enum { kFixedAdd = 0, kAdd = 1, kNormal = 2, kFixed = 3 };
        struct Case {
            int blend;
            int fix, integer_color, textured, alpha_test, write_alpha, first_textured, fog;
        };
        const Case cases[] = {{kFixedAdd, 128, 0, 0, 0, 0, 0, 0}, {kFixedAdd, 64, 0, 0, 0, 0, 1, 0},
                              {kFixedAdd, 255, 0, 1, 0, 0, 1, 0}, {kFixedAdd, 17, 1, 1, 0, 1, 0, 0},
                              {kAdd, 128, 0, 1, 0, 1, 1, 0},      {kAdd, 128, 1, 0, 1, 0, 1, 0},
                              {kFixedAdd, 200, 0, 1, 1, 1, 1, 0}, {kFixedAdd, 96, 0, 1, 0, 0, 1, 1},
                              {kNormal, 128, 0, 0, 0, 0, 1, 0},   {kNormal, 128, 0, 1, 0, 1, 1, 0},
                              {kNormal, 128, 1, 1, 1, 0, 1, 1},   {kFixed, 64, 0, 1, 0, 0, 1, 0},
                              {kFixed, 128, 0, 0, 0, 1, 1, 0},    {kFixed, 192, 0, 1, 0, 0, 1, 0}};
        int differing = 0;
        for (const Case &k : cases) {
            if (!layers)
                break;
            ZrGpuPipelineDesc first_desc = base_desc();
            first_desc.depth_test = ZR_DEPTH_GEQUAL;
            first_desc.depth_write = 1;
            ZrGpuDrawParams first_params = default_params();
            ZrGpuPipelineDesc second_desc = first_desc;
            second_desc.depth_write = 0;
            second_desc.blend_enable = 1;
            if (k.blend == kNormal || k.blend == kFixed) {
                second_desc.blend_a = ZR_SEL_CS;
                second_desc.blend_b = ZR_SEL_CD;
                second_desc.blend_c = k.blend == kNormal ? ZR_SEL_AS : ZR_SEL_FIX;
                second_desc.blend_d = ZR_SEL_CD;
            } else {
                second_desc.blend_a = ZR_SEL_CS;
                second_desc.blend_b = ZR_SEL_ZERO;
                second_desc.blend_c = ZR_SEL_ONE;
                second_desc.blend_d = ZR_SEL_CD;
            }
            second_desc.color_mask = ZR_COLOR_MASK_RGB | (k.write_alpha ? ZR_COLOR_MASK_ALPHA : 0);
            ZrGpuDrawParams second_params = default_params();
            second_params.premultiply = k.blend == kAdd        ? ZR_PREMULTIPLY_ALPHA
                                        : k.blend == kFixedAdd ? ZR_PREMULTIPLY_FIX
                                                               : ZR_PREMULTIPLY_NONE;
            second_params.fix = static_cast<uint8_t>(k.fix);
            second_params.integer_color = static_cast<uint8_t>(k.integer_color);
            if (k.alpha_test) {
                second_params.alpha_test = ZR_ATEST_GEQUAL;
                second_params.alpha_ref = 100;
            }
            if (k.fog) {
                /* Fog toward a color of each layer's own. */
                first_params.fog_enable = second_params.fog_enable = 1;
                first_params.fog_r = 200;
                first_params.fog_g = 30;
                first_params.fog_b = 90;
                second_params.fog_r = 0;
                second_params.fog_g = 77;
                second_params.fog_b = 255;
            }
            /* The first draw: a quad at one depth, and over its middle a second quad of the same draw
             * nearer the viewer, which hides part of it. */
            std::vector<ZrGpuVertex> first, second;
            corners(first, 0, 0, W, H, 5000, first_colors);
            corners(first, 16, 8, 48, 56, 9000, second_colors);
            corners(second, 0, 0, W, H, 5000, second_colors);
            corners(second, 16, 8, 48, 56, 9000, first_colors);
            for (ZrGpuVertex &v : second) {
                v.u = v.u * 0.75f + 0.125f;
                v.v = 1.0f - v.v;
            }
            ZrGpuTexture *texture1 = k.first_textured ? first_texture : nullptr;
            ZrGpuTexture *texture2 = k.textured ? second_texture : nullptr;
            const int sampler2 = k.textured == 1 ? ZR_SAMPLER_LINEAR : 0;
            /* Two draws. */
            begin(0.25f, 0.5f, 0.75f, 1.0f);
            draw(first_desc, first, texture1, &first_params);
            draw(second_desc, second, texture2, &second_params, sampler2);
            zr_gpu_pass_end(dev);
            read();
            const std::vector<uint8_t> two = pixels;
            /* One draw with the second layer. */
            begin(0.25f, 0.5f, 0.75f, 1.0f);
            ZrGpuPipelineDesc layered_desc = first_desc;
            layered_desc.second = 1;
            ZrGpuDrawParams layered = first_params;
            layered.second.texture = texture2;
            layered.second.sampler = sampler2;
            layered.second.tfx = second_params.tfx;
            layered.second.tcc = second_params.tcc;
            layered.second.alpha_test = second_params.alpha_test;
            layered.second.alpha_ref = second_params.alpha_ref;
            layered.second.fix = second_params.fix;
            layered.second.fog_enable = second_params.fog_enable;
            layered.second.fog_r = second_params.fog_r;
            layered.second.fog_g = second_params.fog_g;
            layered.second.fog_b = second_params.fog_b;
            layered.second.premultiply = second_params.premultiply;
            layered.second.integer_color = second_params.integer_color;
            layered.second.write_alpha = static_cast<uint8_t>(k.write_alpha);
            layered.second.blend = k.blend == kNormal  ? ZR_SECOND_BLEND_NORMAL
                                   : k.blend == kFixed ? ZR_SECOND_BLEND_FIXED
                                                       : ZR_SECOND_BLEND_ADD;
            const uint32_t at = zr_gpu_vertices(dev, first.data(), static_cast<uint32_t>(first.size()));
            zr_gpu_second_vertices(dev, at, second.data(), static_cast<uint32_t>(second.size()));
            zr_gpu_draw(dev, zr_gpu_pipeline_get(dev, &layered_desc), texture1, 0, at,
                        static_cast<uint32_t>(first.size()), &layered);
            zr_gpu_pass_end(dev);
            read();
            int case_differing = 0, max_diff = 0;
            for (size_t i = 0; i < pixels.size(); i++) {
                const int d = std::abs(static_cast<int>(pixels[i]) - static_cast<int>(two[i]));
                if (d > 0)
                    case_differing++;
                if (d > max_diff)
                    max_diff = d;
            }
            /* An additive second layer gives every byte where the card's rule is exact, else it is one
             * level off in at most one byte of fifty. */
            const bool mixed = k.blend == kNormal || k.blend == kFixed;
            const int most = mixed || !exact ? 1 : 0;
            const bool wrong = max_diff > most || (!mixed && case_differing > static_cast<int>(pixels.size() / 50));
            if (wrong)
                std::fprintf(stderr, "  second layer: %d of %zu bytes differ (max_diff %d, blend %d, FIX %d, whole %d, "
                             "texture %d, alpha test %d)\n",
                             case_differing, pixels.size(), max_diff, k.blend, k.fix, k.integer_color, k.textured,
                             k.alpha_test);
            else if (case_differing)
                std::printf("  second layer (blend %d, FIX %d, tex %d): %d/%zu bytes differ by max %d (<=1)\n",
                            k.blend, k.fix, k.textured, case_differing, pixels.size(), max_diff);
            differing += wrong ? case_differing : 0;
        }
        ZTEST_CHECK_EQ(differing, 0);
        if (layers) {
            /* Additive first strip (no depth write) + additive second strip: associative over target. */
            ZrGpuPipelineDesc add_first = base_desc();
            add_first.depth_test = ZR_DEPTH_GEQUAL;
            add_first.depth_write = 0;
            add_first.blend_enable = 1;
            add_first.blend_a = ZR_SEL_CS;
            add_first.blend_b = ZR_SEL_ZERO;
            add_first.blend_c = ZR_SEL_ONE;
            add_first.blend_d = ZR_SEL_CD;
            ZrGpuDrawParams p1 = default_params(), p2 = default_params();
            p1.premultiply = ZR_PREMULTIPLY_ALPHA;
            p2.premultiply = ZR_PREMULTIPLY_FIX;
            p2.fix = 96;
            std::vector<ZrGpuVertex> first, second;
            corners(first, 0, 0, W, H, 5000, first_colors);
            corners(second, 0, 0, W, H, 5000, second_colors);
            begin(0.15f, 0.2f, 0.25f, 1.0f);
            draw(add_first, first, first_texture, &p1);
            draw(add_first, second, second_texture, &p2, ZR_SAMPLER_LINEAR);
            zr_gpu_pass_end(dev);
            read();
            const std::vector<uint8_t> two = pixels;
            begin(0.15f, 0.2f, 0.25f, 1.0f);
            ZrGpuPipelineDesc layered_add = add_first;
            layered_add.second = 1;
            ZrGpuDrawParams layered = p1;
            layered.second.texture = second_texture;
            layered.second.sampler = ZR_SAMPLER_LINEAR;
            layered.second.tfx = p2.tfx;
            layered.second.tcc = p2.tcc;
            layered.second.alpha_test = ZR_ATEST_ALWAYS;
            layered.second.fix = p2.fix;
            layered.second.premultiply = p2.premultiply;
            layered.second.write_alpha = 1;
            const uint32_t at = zr_gpu_vertices(dev, first.data(), static_cast<uint32_t>(first.size()));
            zr_gpu_second_vertices(dev, at, second.data(), static_cast<uint32_t>(second.size()));
            zr_gpu_draw(dev, zr_gpu_pipeline_get(dev, &layered_add), first_texture, 0, at,
                        static_cast<uint32_t>(first.size()), &layered);
            zr_gpu_pass_end(dev);
            read();
            /* Two blends over the target against one: every byte where the rule is exact, else two levels at
             * most, in at most one byte of fifty. */
            int add_diff = 0, add_most = 0;
            for (size_t i = 0; i < pixels.size(); i++) {
                const int by = std::abs(static_cast<int>(pixels[i]) - static_cast<int>(two[i]));
                add_diff += by != 0;
                add_most = std::max(add_most, by);
            }
            if (add_diff)
                std::printf("  additive over additive: %d/%zu bytes differ by max %d\n", add_diff, pixels.size(), add_most);
            ZTEST_CHECK(exact ? add_diff == 0 : add_most <= 2 && add_diff <= static_cast<int>(pixels.size() / 50));

            /* Alpha-tested first strip (cutout): discarded pixels must keep clear color, surviving
             * pixels must receive the second layer. */
            ZrGpuPipelineDesc cut_desc = base_desc();
            cut_desc.depth_test = ZR_DEPTH_GEQUAL;
            cut_desc.depth_write = 1;
            cut_desc.second = 1;
            ZrGpuDrawParams cut_params = default_params();
            cut_params.alpha_test = ZR_ATEST_GEQUAL;
            cut_params.alpha_ref = 128;
            cut_params.second.alpha_test = ZR_ATEST_ALWAYS;
            cut_params.second.tcc = 1;
            cut_params.second.blend = ZR_SECOND_BLEND_NORMAL;
            const uint8_t cut_first[4][4] = {{100, 100, 100, 0}, {100, 100, 100, 0}, {100, 100, 100, 0},
                                             {100, 100, 100, 0}};
            const uint8_t keep_first[4][4] = {{40, 80, 120, 128}, {40, 80, 120, 128}, {40, 80, 120, 128},
                                              {40, 80, 120, 128}};
            const uint8_t cut_second[4][4] = {{200, 160, 120, 64}, {200, 160, 120, 64}, {200, 160, 120, 64},
                                              {200, 160, 120, 64}};
            std::vector<ZrGpuVertex> cf, cs;
            corners(cf, 0, 0, W, H / 2, 7000, cut_first);
            corners(cf, 0, H / 2, W, H, 7000, keep_first);
            corners(cs, 0, 0, W, H / 2, 7000, cut_second);
            corners(cs, 0, H / 2, W, H, 7000, cut_second);
            begin(0.0f, 0.5f, 1.0f, 1.0f);
            const uint32_t cat = zr_gpu_vertices(dev, cf.data(), static_cast<uint32_t>(cf.size()));
            zr_gpu_second_vertices(dev, cat, cs.data(), static_cast<uint32_t>(cs.size()));
            zr_gpu_draw(dev, zr_gpu_pipeline_get(dev, &cut_desc), nullptr, 0, cat,
                        static_cast<uint32_t>(cf.size()), &cut_params);
            zr_gpu_pass_end(dev);
            read();
            /* Top half discarded -> clear color (0, 128, 255); bottom half -> mix((40,80,120), (200,160,120), 0.5) = (120, 120, 120). */
            const uint8_t *top = &pixels[((H / 4) * W + (W / 2)) * 4];
            const uint8_t *bot = &pixels[((H * 3 / 4) * W + (W / 2)) * 4];
            ZTEST_CHECK_EQ(top[0], 0);
            ZTEST_CHECK(std::abs(int(top[1]) - 128) <= 1);
            ZTEST_CHECK_EQ(top[2], 255);
            ZTEST_CHECK(std::abs(int(bot[0]) - 120) <= 1);
            ZTEST_CHECK(std::abs(int(bot[1]) - 120) <= 1);
            ZTEST_CHECK(std::abs(int(bot[2]) - 120) <= 1);
        }
        zr_gpu_texture_destroy(dev, first_texture);
        zr_gpu_texture_destroy(dev, second_texture);
    }

    /* ---- The upload rate measured at creation reaches the counters ---- */
    {
        zr_gpu_flush(dev);
        ZrGpuStats stats;
        zr_gpu_last_stats(&stats);
        ZTEST_CHECK(stats.upload_rate_mib_s > 0);
        std::printf("uploads at %u MiB/s\n", stats.upload_rate_mib_s);
    }

    ZTEST_CHECK_EQ(zr_gpu_error_count(dev), 0);
    std::printf("%d pipelines\n", zr_gpu_pipeline_count(dev));
    zr_gpu_texture_destroy(dev, color);
    zr_gpu_texture_destroy(dev, depth);
    zr_gpu_destroy(dev);

    warm_up_check(preference);
    context_warm_up_check(preference);
    ZTEST_END();
}
