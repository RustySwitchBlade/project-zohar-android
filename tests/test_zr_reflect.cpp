/* The screen-space reflections (zr_reflect.h) without a window: the mirror of a view ray and the
 * projection of a view on the processor, and on a graphics device the rays of
 * reflect_trace and the last pass reflect_apply over a scene made here: a polished floor in front of
 * a red wall. */
#include "zohar/zlog.h"
#include "zohar/zr.h"
#include "zohar/zr_gpu.h"
#include "zohar/zr_scene.h"
#include "zr_reflect.h"
#include "zr_views_internal.h"
#include "zr_vstage.h"
#include "ztest.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

ZrGpuDevice *dev;

/* A half float as a float. */
float from_half(uint16_t h) {
    const int sign = h >> 15, exponent = (h >> 10) & 31, mantissa = h & 1023;
    float v = exponent == 0 ? std::ldexp(static_cast<float>(mantissa), -24)
                            : std::ldexp(static_cast<float>(mantissa | 1024), exponent - 25);
    return sign ? -v : v;
}

/* A float as a half float, for values the tests use (normal, in range). */
uint16_t to_half(float f) {
    uint32_t bits;
    std::memcpy(&bits, &f, 4);
    const uint32_t sign = (bits >> 16) & 0x8000u;
    const int exponent = static_cast<int>((bits >> 23) & 255) - 127 + 15;
    const uint32_t mantissa = (bits >> 13) & 1023u;
    if (exponent <= 0)
        return static_cast<uint16_t>(sign);
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exponent) << 10) | mantissa);
}

/* Packs a world unit normal and its 2-bit source marker into RGB10A2Unorm (ZR_GPU_OUTPUT_NORMAL). */
uint32_t pack_normal(float x, float y, float z, uint32_t kind) {
    auto enc = [](float v) -> uint32_t {
        const float u = std::clamp(v * 0.5f + 0.5f, 0.0f, 1.0f);
        return static_cast<uint32_t>(std::lround(u * 1023.0f)) & 1023u;
    };
    return enc(x) | (enc(y) << 10) | (enc(z) << 20) | ((kind & 3u) << 30);
}

/* The mirror of a view ray: a ray down onto a floor goes up as far, and a normal that faces away
 * from the camera is turned first. */
void test_mirror_ray() {
    const float point[3] = {0.0f, -1.0f, -2.0f};
    const float up[3] = {0.0f, 1.0f, 0.0f};
    float r[3];
    zr_reflect::mirror_ray(point, up, r);
    const float s = 1.0f / std::sqrt(5.0f);
    ZTEST_CHECK(std::fabs(r[0]) < 1e-6f);
    ZTEST_CHECK(std::fabs(r[1] - s) < 1e-6f);
    ZTEST_CHECK(std::fabs(r[2] + 2.0f * s) < 1e-6f);
    const float down[3] = {0.0f, -3.0f, 0.0f};
    float r2[3];
    zr_reflect::mirror_ray(point, down, r2);
    for (int k = 0; k < 3; k++)
        ZTEST_CHECK(std::fabs(r2[k] - r[k]) < 1e-6f);
    /* A wall facing the camera sends the ray straight back. */
    const float ahead[3] = {0.0f, 0.0f, -4.0f};
    const float wall[3] = {0.0f, 0.0f, 1.0f};
    zr_reflect::mirror_ray(ahead, wall, r);
    ZTEST_CHECK(std::fabs(r[2] - 1.0f) < 1e-6f);
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    zr_reflect::mirror_ray(zero, up, r);
    ZTEST_CHECK(r[0] == 0.0f && r[1] == 0.0f && r[2] == 0.0f);
}

/* The projection of a view: its centre and a pixel's size at distance 1 in pixels of a target twice
 * the drawing space, from the camera's field of view and its visible window. */
void test_view_projection() {
    ZrViewParams view = {};
    view.camera.flags = ZR_VIEW_CAMERA_VALID;
    view.camera.guard = 1.0f;
    view.camera.tan_half_fov = 0.5f;
    view.camera.aspect = 4.0f / 3.0f;
    view.screen_scale[0] = 256.0f;
    view.screen_scale[1] = -224.0f;
    view.screen_offset[0] = 2048.0f + 256.0f;
    view.screen_offset[1] = 2048.0f + 224.0f;
    view.draw_origin[0] = view.draw_origin[1] = 2048.0f;
    zr_reflect::Projection p;
    ZTEST_CHECK(zr_reflect::view_projection(view, 1024, 896, ZR_GAME_WIDTH, &p));
    ZTEST_CHECK(std::fabs(p.centre[0] - 512.0f) < 1e-3f);
    ZTEST_CHECK(std::fabs(p.centre[1] - 448.0f) < 1e-3f);
    ZTEST_CHECK(std::fabs(p.half[0] - 512.0f) < 1e-3f);
    ZTEST_CHECK(std::fabs(p.pixel[1] - 0.5f / 448.0f) < 1e-7f);
    ZTEST_CHECK(std::fabs(p.pixel[0] - 0.5f * (4.0f / 3.0f) / 512.0f) < 1e-7f);
    view.camera.flags = 0;
    ZTEST_CHECK(!zr_reflect::view_projection(view, 1024, 896, ZR_GAME_WIDTH, &p));
}

/* The scene of the passes: a camera at the origin looking along -z with a pixel of 0.02 at distance
 * 1 and its centre in the middle of a 128 x 96 target; a floor one unit under it, which mirrors
 * (share 1, painted), and a red wall facing it 10 units away from y -1 to 5, which does not; above
 * the wall nothing. */
const int kW = 128, kH = 96;
const float kPixel = 0.02f, kWallZ = 10.0f, kWallTop = 5.0f;

/* The depth as two half floats (the stored depth in red), the reflect output and the picture as
 * bytes. The passes take the surfaces' planes from the depth. */
struct Scene {
    std::vector<uint16_t> depth;
    std::vector<uint8_t> reflect, picture;
};

Scene make_scene() {
    Scene s;
    s.depth.assign(kW * kH * 2, 0);
    s.reflect.assign(kW * kH * 2, 0);
    s.picture.assign(kW * kH * 4, 0);
    for (int y = 0; y < kH; y++)
        for (int x = 0; x < kW; x++) {
            const size_t px = static_cast<size_t>(y * kW + x);
            const size_t i = px * 4;
            const float dy = -(y + 0.5f - kH / 2) * kPixel;
            float z = 0.0f;
            bool floor = false;
            if (dy < 0.0f && -1.0f / dy < kWallZ) {
                z = -1.0f / dy;
                floor = true;
            } else if (dy * kWallZ <= kWallTop) {
                z = kWallZ;
            }
            s.picture[i + 3] = 255;
            if (z <= 0.0f)
                continue;
            /* The stored depth is 1 / z: the mapping of the passes is then k = 2^24, c = 0. */
            s.depth[px * 2] = to_half(1.0f / z);
            s.reflect[px * 2] = floor ? 255 : 0;
            s.reflect[px * 2 + 1] = 128;
            s.picture[i] = floor ? 64 : 255;
            s.picture[i + 1] = floor ? 64 : 0;
            s.picture[i + 2] = floor ? 64 : 0;
        }
    return s;
}

ZrGpuImageProgram *program(const char *name, int format, const std::vector<int> &inputs) {
    const std::string source = zr_reflect::program_source(name);
    ZTEST_CHECK(!source.empty());
    return zr_gpu_image_program_create(dev, source.c_str(), name, format, ZR_GPU_IMAGE_REPLACE, inputs.data(),
                                       static_cast<int>(inputs.size()), ZR_GPU_TIMED_REFLECT);
}

/* The rays of the floor find the wall: the floor in front of it mirrors it red with a confidence
 * near 1 until the mirrored ray passes over the wall's top (both with a zero normal texture using
 * the depth fallback and with smooth world normals), the wall itself sends no ray, the filter and
 * shadowed apply programs build cleanly, and the last pass screens the reflection over the floor
 * and leaves the wall's bytes as they were. */
void test_trace_and_apply() {
    const int usage = ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_COPY_DEST;
    const uint64_t errors_before = zr_gpu_error_count(dev);
    ZrGpuImageProgram *trace =
        program("reflect_trace", ZR_GPU_FORMAT_RGBA16F,
                {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_FLOAT, ZR_GPU_IMAGE_UNFILTERED,
                 ZR_GPU_IMAGE_FLOAT});
    ZrGpuImageProgram *filter =
        program("reflect_filter", ZR_GPU_FORMAT_RGBA16F,
                {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED});
    ZrGpuImageProgram *apply = program("reflect_apply", ZR_GPU_FORMAT_RGBA8,
                                       {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED,
                                        ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_FLOAT});
    ZTEST_CHECK(trace != nullptr && filter != nullptr && apply != nullptr);
    if (!trace || !filter || !apply)
        return;
    if (zr_gpu_shadows_supported(dev)) {
        const std::string shadowed_src = zr_reflect::program_source("reflect_apply_shadowed");
        ZTEST_CHECK(!shadowed_src.empty());
        const int shadowed_inputs[6] = {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED,
                                        ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_FLOAT};
        ZrGpuImageProgram *apply_shadowed = zr_gpu_image_program_create_shadowed(
            dev, shadowed_src.c_str(), "reflect_apply_shadowed", ZR_GPU_FORMAT_RGBA8, ZR_GPU_IMAGE_REPLACE,
            shadowed_inputs, 6, ZR_GPU_TIMED_REFLECT);
        ZTEST_CHECK(apply_shadowed != nullptr);
        zr_gpu_image_program_destroy(dev, apply_shadowed);
    }
    const Scene scene = make_scene();
    ZrGpuTexture *depth = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RG16F, usage);
    ZrGpuTexture *reflect = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RG8, usage);
    ZrGpuTexture *normal = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RGB10A2, usage);
    ZrGpuTexture *picture = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RGBA8, usage);
    ZrGpuTexture *target = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RGBA8, usage);
    ZrGpuTexture *traced = zr_gpu_texture_create(dev, kW / 2, kH / 2, ZR_GPU_FORMAT_RGBA16F, usage);
    ZrGpuTexture *filtered = zr_gpu_texture_create(dev, kW / 2, kH / 2, ZR_GPU_FORMAT_RGBA16F, usage);
    ZrGpuTexture *white = zr_gpu_texture_create(dev, 1, 1, ZR_GPU_FORMAT_RGBA8,
                                                ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
    const uint8_t white_px[4] = {255, 255, 255, 255};
    zr_gpu_texture_write(dev, white, 0, 0, 1, 1, white_px);
    std::vector<uint32_t> zero_normal(static_cast<size_t>(kW) * kH, 0);
    zr_gpu_texture_write(dev, depth, 0, 0, kW, kH, scene.depth.data());
    zr_gpu_texture_write_packed(dev, reflect, 0, 0, kW, kH, scene.reflect.data());
    zr_gpu_texture_write_packed(dev, normal, 0, 0, kW, kH, zero_normal.data());
    zr_gpu_texture_write(dev, picture, 0, 0, kW, kH, scene.picture.data());
    zr_gpu_texture_write(dev, target, 0, 0, kW, kH, scene.picture.data());
    float t[32] = {};
    t[0] = 16777216.0f;
    t[1] = 0.0f;
    t[2] = static_cast<float>(kW);
    t[3] = static_cast<float>(kH);
    t[4] = kW / 2;
    t[5] = kH / 2;
    t[6] = t[7] = kPixel;
    t[10] = static_cast<float>(kW);
    t[11] = static_cast<float>(kH);
    /* Identity world-to-camera rotation. */
    t[12] = 1.0f;
    t[17] = 1.0f;
    t[22] = 1.0f;
    t[24] = zr_reflect::kReach;
    t[25] = 0.15f;
    t[26] = 0.02f;
    t[27] = static_cast<float>(zr_reflect::kSteps);
    t[28] = 0.0f; /* no spread of the colour */
    t[29] = 0.0f; /* no fade at the edges */
    ZrGpuTexture *trace_inputs[5] = {depth, reflect, picture, normal, white};
    ZTEST_CHECK(zr_gpu_image_pass(dev, trace, traced, trace_inputs, t, sizeof(t)));
    std::vector<uint16_t> out(static_cast<size_t>(kW / 2) * (kH / 2) * 4);
    ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, traced, 0, 0, kW / 2, kH / 2, out.data()), Z_OK);
    auto at = [&](int x, int y, int lane) { return from_half(out[(static_cast<size_t>(y) * (kW / 2) + x) * 4 + lane]); };
    /* A floor row of half-size pixels at full-size row 2 y: its distance and where its mirrored ray
     * meets the plane of the wall. */
    int red = 0, rows = 0;
    for (int y = 30; y < 40; y++) {
        const float z = 1.0f / ((2 * y + 0.5f - kH / 2) * kPixel);
        const float height = -1.0f + (kWallZ - z) / z;
        if (height > kWallTop - 0.5f)
            continue;
        rows++;
        const int x = kW / 4;
        if (at(x, y, 3) > 0.5f && at(x, y, 0) > 0.8f && at(x, y, 1) < 0.2f)
            red++;
        else
            std::printf("reflect: row %d (distance %.2f, mirrored height %.2f): %.2f %.2f %.2f, confidence %.2f\n",
                        y, z, height, at(x, y, 0), at(x, y, 1), at(x, y, 2), at(x, y, 3));
    }
    std::printf("reflect: %d of %d floor rows mirror the wall (depth fallback)\n", red, rows);
    ZTEST_CHECK(rows >= 8);
    ZTEST_CHECK_EQ(red, rows);
    /* The wall mirrors nothing: no ray. */
    ZTEST_CHECK(at(kW / 4, 10, 3) < 0.0f);
    /* Now populate world normals (with slight alternating tilt across adjacent floor columns to
     * exercise normal-buffer lookup and 3x3 seam smoothing) and trace again. */
    std::vector<uint32_t> smooth_normal(static_cast<size_t>(kW) * kH, 0);
    for (int y = 0; y < kH; y++)
        for (int x = 0; x < kW; x++) {
            const size_t px = static_cast<size_t>(y * kW + x);
            if (scene.depth[px * 2] == 0)
                continue;
            if (scene.reflect[px * 2] != 0) {
                const float tilt = (x & 1) ? 0.05f : -0.05f;
                smooth_normal[px] = pack_normal(tilt, 0.9987f, 0.0f, 3u);
            } else {
                smooth_normal[px] = pack_normal(0.0f, 0.0f, 1.0f, 3u);
            }
        }
    zr_gpu_texture_write_packed(dev, normal, 0, 0, kW, kH, smooth_normal.data());
    ZTEST_CHECK(zr_gpu_image_pass(dev, trace, traced, trace_inputs, t, sizeof(t)));
    ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, traced, 0, 0, kW / 2, kH / 2, out.data()), Z_OK);
    int smooth_red = 0;
    for (int y = 30; y < 40; y++) {
        const float z = 1.0f / ((2 * y + 0.5f - kH / 2) * kPixel);
        const float height = -1.0f + (kWallZ - z) / z;
        if (height > kWallTop - 0.5f)
            continue;
        const int x = kW / 4;
        if (at(x, y, 3) > 0.5f && at(x, y, 0) > 0.8f && at(x, y, 1) < 0.2f)
            smooth_red++;
    }
    std::printf("reflect: %d of %d floor rows mirror the wall (world normals)\n", smooth_red, rows);
    ZTEST_CHECK_EQ(smooth_red, rows);
    /* Filter pass. */
    float f[8] = {16777216.0f, 0.0f};
    ZrGpuTexture *filter_inputs[3] = {traced, depth, reflect};
    ZTEST_CHECK(zr_gpu_image_pass(dev, filter, filtered, filter_inputs, f, sizeof(f)));
    /* The last pass: the floor lightened toward red, the wall's bytes kept. */
    float a[32] = {};
    a[0] = 16777216.0f;
    a[2] = 1.0f;
    a[8] = kW / 2;
    a[9] = kH / 2;
    a[10] = a[11] = kPixel;
    ZrGpuTexture *apply_inputs[5] = {filtered, depth, reflect, picture, white};
    ZTEST_CHECK(zr_gpu_image_pass(dev, apply, target, apply_inputs, a, sizeof(a)));
    std::vector<uint8_t> result(static_cast<size_t>(kW) * kH * 4);
    ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, target, 0, 0, kW, kH, result.data()), Z_OK);
    int kept = 0, walls = 0;
    for (int y = 0; y < kH; y++)
        for (int x = 0; x < kW; x++) {
            const size_t px = static_cast<size_t>(y * kW + x);
            const size_t i = px * 4;
            if (scene.reflect[px * 2] != 0)
                continue;
            walls++;
            kept += std::memcmp(&result[i], &scene.picture[i], 4) == 0 ? 1 : 0;
        }
    ZTEST_CHECK_EQ(kept, walls);
    const size_t floor = static_cast<size_t>(70 * kW + kW / 2) * 4;
    std::printf("reflect: a floor pixel %d %d %d over %d\n", result[floor], result[floor + 1], result[floor + 2],
                scene.picture[floor]);
    ZTEST_CHECK(result[floor] > scene.picture[floor] + 64);
    ZTEST_CHECK(result[floor + 1] < scene.picture[floor + 1] + 8);
    ZTEST_CHECK_EQ(result[floor + 3], 255);
    ZTEST_CHECK_EQ(zr_gpu_error_count(dev), errors_before);
    for (ZrGpuTexture *x : {depth, reflect, normal, picture, target, traced, filtered, white})
        zr_gpu_texture_destroy(dev, x);
    zr_gpu_image_program_destroy(dev, trace);
    zr_gpu_image_program_destroy(dev, filter);
    zr_gpu_image_program_destroy(dev, apply);
}

/* Dynamic 64x32 ambient fallback probe (cs_reflect_env) and Lagarde specular occlusion:
 * 1. cs_reflect_env builds a non-zero world-space equirectangular probe from the frame's picture
 *    and normals with reddish energy along the forward (-Z) red wall direction.
 * 2. Missed SSR rays (floor pixels whose reflected ray passes above the wall) seamlessly pick up
 *    the fallback probe at ~0.55 confidence while clean SSR hits stay dominated by the red wall.
 * 3. Low ambient occlusion (crevices) strongly attenuates SSR reflections in reflect_apply and
 *    reflect_apply_screen via Lagarde specular occlusion, with 0 GPU validation errors. */
void test_env_fallback_and_spec_occ() {
    const uint64_t errors_before = zr_gpu_error_count(dev);
    const int usage = ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_COPY_DEST;
    const std::string env_src = zr_reflect::program_source("cs_reflect_env");
    ZTEST_CHECK(!env_src.empty());
    const int env_kinds[3] = {ZR_GPU_IMAGE_FLOAT, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_STORAGE_RGBA16F};
    ZrGpuImageCompute *cs_env =
        zr_gpu_image_compute_create(dev, env_src.c_str(), "cs_reflect_env", env_kinds, 3, ZR_GPU_TIMED_REFLECT);
    ZrGpuImageProgram *trace =
        program("reflect_trace", ZR_GPU_FORMAT_RGBA16F,
                {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_FLOAT, ZR_GPU_IMAGE_UNFILTERED,
                 ZR_GPU_IMAGE_FLOAT});
    ZrGpuImageProgram *apply = program("reflect_apply", ZR_GPU_FORMAT_RGBA8,
                                       {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED,
                                        ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_FLOAT});
    const std::string screen_src = zr_reflect::program_source("reflect_apply_screen");
    ZTEST_CHECK(!screen_src.empty());
    const int screen_kinds[4] = {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED,
                                 ZR_GPU_IMAGE_FLOAT};
    ZrGpuImageProgram *apply_screen = zr_gpu_image_program_create(
        dev, screen_src.c_str(), "reflect_apply_screen", ZR_GPU_FORMAT_RGBA8, ZR_GPU_IMAGE_SCREEN, screen_kinds, 4,
        ZR_GPU_TIMED_REFLECT);
    ZTEST_CHECK(cs_env != nullptr && trace != nullptr && apply != nullptr && apply_screen != nullptr);
    if (!cs_env || !trace || !apply || !apply_screen)
        return;

    const Scene scene = make_scene();
    ZrGpuTexture *depth = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RG16F, usage);
    ZrGpuTexture *reflect = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RG8, usage);
    ZrGpuTexture *normal = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RGB10A2, usage);
    ZrGpuTexture *picture = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RGBA8, usage);
    ZrGpuTexture *target_unocc = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RGBA8, usage);
    ZrGpuTexture *target_occ = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RGBA8, usage);
    ZrGpuTexture *target_screen = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RGBA8, usage);
    ZrGpuTexture *traced_no_env = zr_gpu_texture_create(dev, kW / 2, kH / 2, ZR_GPU_FORMAT_RGBA16F, usage);
    ZrGpuTexture *traced_with_env = zr_gpu_texture_create(dev, kW / 2, kH / 2, ZR_GPU_FORMAT_RGBA16F, usage);
    ZrGpuTexture *env_probe = zr_gpu_texture_create(
        dev, zr_reflect::kEnvWidth, zr_reflect::kEnvHeight, ZR_GPU_FORMAT_RGBA16F,
        ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_STORAGE | ZR_GPU_USAGE_COPY_SOURCE);
    ZrGpuTexture *ao_white = zr_gpu_texture_create(dev, 1, 1, ZR_GPU_FORMAT_RGBA8,
                                                   ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
    ZrGpuTexture *ao_dark = zr_gpu_texture_create(dev, 1, 1, ZR_GPU_FORMAT_RGBA8,
                                                  ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
    const uint8_t white_px[4] = {255, 255, 255, 255};
    const uint8_t dark_px[4] = {51, 51, 51, 255}; /* ao ~= 0.2 */
    zr_gpu_texture_write(dev, ao_white, 0, 0, 1, 1, white_px);
    zr_gpu_texture_write(dev, ao_dark, 0, 0, 1, 1, dark_px);

    std::vector<uint32_t> normals(static_cast<size_t>(kW) * kH, 0);
    for (int y = 0; y < kH; y++)
        for (int x = 0; x < kW; x++) {
            const size_t px = static_cast<size_t>(y * kW + x);
            if (scene.depth[px * 2] == 0)
                continue;
            normals[px] =
                scene.reflect[px * 2] != 0 ? pack_normal(0.0f, 1.0f, 0.0f, 3u) : pack_normal(0.0f, 0.0f, 1.0f, 3u);
        }
    zr_gpu_texture_write(dev, depth, 0, 0, kW, kH, scene.depth.data());
    zr_gpu_texture_write_packed(dev, reflect, 0, 0, kW, kH, scene.reflect.data());
    zr_gpu_texture_write_packed(dev, normal, 0, 0, kW, kH, normals.data());
    zr_gpu_texture_write(dev, picture, 0, 0, kW, kH, scene.picture.data());
    zr_gpu_texture_write(dev, target_screen, 0, 0, kW, kH, scene.picture.data());

    /* 1. Build the 64x32 ambient fallback probe via cs_reflect_env. */
    float e[32] = {};
    e[2] = static_cast<float>(kW);
    e[3] = static_cast<float>(kH);
    e[4] = kW / 2;
    e[5] = kH / 2;
    e[6] = e[7] = kPixel;
    e[8] = static_cast<float>(kW);
    e[9] = static_cast<float>(kH);
    e[12] = 1.0f;
    e[17] = 1.0f;
    e[22] = 1.0f;
    ZrGpuTexture *env_textures[3] = {picture, normal, env_probe};
    ZTEST_CHECK(zr_gpu_image_compute_dispatch(dev, cs_env, env_textures, e, sizeof(e),
                                              static_cast<uint32_t>(zr_reflect::kEnvWidth / 8),
                                              static_cast<uint32_t>(zr_reflect::kEnvHeight / 8), 1));
    std::vector<uint16_t> probe(static_cast<size_t>(zr_reflect::kEnvWidth) * zr_reflect::kEnvHeight * 4);
    ZTEST_CHECK_EQ(
        zr_gpu_read_raw(dev, env_probe, 0, 0, zr_reflect::kEnvWidth, zr_reflect::kEnvHeight, probe.data()), Z_OK);
    /* Forward direction (0, 0, -1): phi = -pi/2 => u = 0.25 (col 16), theta = pi/2 => v = 0.5 (row 16). */
    const size_t fwd_idx = (static_cast<size_t>(zr_reflect::kEnvHeight / 2) * zr_reflect::kEnvWidth +
                            static_cast<size_t>(zr_reflect::kEnvWidth / 4)) *
                           4;
    const float fwd_r = from_half(probe[fwd_idx + 0]);
    const float fwd_g = from_half(probe[fwd_idx + 1]);
    const float fwd_b = from_half(probe[fwd_idx + 2]);
    std::printf("reflect env probe (-Z forward): %.3f %.3f %.3f\n", fwd_r, fwd_g, fwd_b);
    ZTEST_CHECK(fwd_r > 0.25f && fwd_r > fwd_g * 2.0f && fwd_r > fwd_b * 2.0f);

    /* 2. Trace with fallback disabled vs enabled: near-camera floor rows (e.g. y = 45, distance ~1.2m)
     * reflect steeply upward, passing above kWallTop = 5.0 (an SSR miss). */
    float t[32] = {};
    t[0] = 16777216.0f;
    t[2] = static_cast<float>(kW);
    t[3] = static_cast<float>(kH);
    t[4] = kW / 2;
    t[5] = kH / 2;
    t[6] = t[7] = kPixel;
    t[10] = static_cast<float>(kW);
    t[11] = static_cast<float>(kH);
    t[12] = 1.0f;
    t[17] = 1.0f;
    t[22] = 1.0f;
    t[24] = zr_reflect::kReach;
    t[25] = 0.15f;
    t[26] = 0.02f;
    t[27] = static_cast<float>(zr_reflect::kSteps);
    t[28] = 0.0f;
    t[29] = 0.0f;
    t[31] = 0.0f;
    ZrGpuTexture *trace_inputs[5] = {depth, reflect, picture, normal, env_probe};
    ZTEST_CHECK(zr_gpu_image_pass(dev, trace, traced_no_env, trace_inputs, t, sizeof(t)));
    t[31] = 1.0f;
    ZTEST_CHECK(zr_gpu_image_pass(dev, trace, traced_with_env, trace_inputs, t, sizeof(t)));

    std::vector<uint16_t> out_no(static_cast<size_t>(kW / 2) * (kH / 2) * 4);
    std::vector<uint16_t> out_fb(static_cast<size_t>(kW / 2) * (kH / 2) * 4);
    ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, traced_no_env, 0, 0, kW / 2, kH / 2, out_no.data()), Z_OK);
    ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, traced_with_env, 0, 0, kW / 2, kH / 2, out_fb.data()), Z_OK);
    auto lane = [](const std::vector<uint16_t> &buf, int x, int y, int c) {
        return from_half(buf[(static_cast<size_t>(y) * (kW / 2) + x) * 4 + c]);
    };
    const int miss_y = 44, hit_y = 33, mid_x = kW / 4;
    const float miss_no_a = lane(out_no, mid_x, miss_y, 3);
    const float miss_fb_a = lane(out_fb, mid_x, miss_y, 3);
    const float miss_fb_r = lane(out_fb, mid_x, miss_y, 0);
    const float hit_fb_a = lane(out_fb, mid_x, hit_y, 3);
    const float hit_fb_r = lane(out_fb, mid_x, hit_y, 0);
    std::printf("reflect fallback miss row %d: conf %.2f -> %.2f, r %.3f; hit row %d: conf %.2f, r %.3f\n", miss_y,
                miss_no_a, miss_fb_a, miss_fb_r, hit_y, hit_fb_a, hit_fb_r);
    ZTEST_CHECK(miss_no_a <= 0.01f);
    ZTEST_CHECK(miss_fb_a > 0.45f && miss_fb_a < 0.65f);
    ZTEST_CHECK(miss_fb_r > 0.05f);
    ZTEST_CHECK(hit_fb_a > 0.9f && hit_fb_r > 0.8f);

    /* 3. Specular occlusion attenuation: dark AO strongly reduces the floor reflection compared to
     * white AO, in both reflect_apply and hardware-blended reflect_apply_screen. */
    float a[32] = {};
    a[0] = 16777216.0f;
    a[2] = 1.0f;
    a[8] = kW / 2;
    a[9] = kH / 2;
    a[10] = a[11] = kPixel;
    ZrGpuTexture *apply_unocc[5] = {traced_with_env, depth, reflect, picture, ao_white};
    ZrGpuTexture *apply_occ[5] = {traced_with_env, depth, reflect, picture, ao_dark};
    ZTEST_CHECK(zr_gpu_image_pass(dev, apply, target_unocc, apply_unocc, a, sizeof(a)));
    ZTEST_CHECK(zr_gpu_image_pass(dev, apply, target_occ, apply_occ, a, sizeof(a)));
    ZrGpuTexture *screen_occ[4] = {traced_with_env, depth, reflect, ao_dark};
    ZTEST_CHECK(zr_gpu_image_pass(dev, apply_screen, target_screen, screen_occ, a, sizeof(a)));

    std::vector<uint8_t> img_unocc(static_cast<size_t>(kW) * kH * 4);
    std::vector<uint8_t> img_occ(static_cast<size_t>(kW) * kH * 4);
    std::vector<uint8_t> img_screen(static_cast<size_t>(kW) * kH * 4);
    ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, target_unocc, 0, 0, kW, kH, img_unocc.data()), Z_OK);
    ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, target_occ, 0, 0, kW, kH, img_occ.data()), Z_OK);
    ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, target_screen, 0, 0, kW, kH, img_screen.data()), Z_OK);
    const size_t floor_px = static_cast<size_t>(hit_y * 2 * kW + kW / 2) * 4;
    const int base_r = scene.picture[floor_px];
    const int lift_unocc = static_cast<int>(img_unocc[floor_px]) - base_r;
    const int lift_occ = static_cast<int>(img_occ[floor_px]) - base_r;
    const int lift_screen = static_cast<int>(img_screen[floor_px]) - base_r;
    std::printf("reflect spec_occ lift: unocc +%d, dark AO +%d (screen +%d)\n", lift_unocc, lift_occ, lift_screen);
    ZTEST_CHECK(lift_unocc > 64);
    ZTEST_CHECK(lift_occ > 0 && lift_occ < lift_unocc / 2);
    ZTEST_CHECK(std::abs(lift_screen - lift_occ) <= 2);
    ZTEST_CHECK_EQ(zr_gpu_error_count(dev), errors_before);

    for (ZrGpuTexture *x : {depth, reflect, normal, picture, target_unocc, target_occ, target_screen, traced_no_env,
                            traced_with_env, env_probe, ao_white, ao_dark})
        zr_gpu_texture_destroy(dev, x);
    zr_gpu_image_compute_destroy(dev, cs_env);
    zr_gpu_image_program_destroy(dev, trace);
    zr_gpu_image_program_destroy(dev, apply);
    zr_gpu_image_program_destroy(dev, apply_screen);
}

/* Only a frame whose game asks for the reflections draws the reflect and normal outputs: with the
 * option on, a frame without zr_frame_reflections (Episode I's) has neither, and one with it has
 * both; with the option off the call does nothing. */
void test_frame_asks() {
    ZrContextDesc desc = {};
    ZrContext *c = zr_context_create(&desc);
    ZTEST_CHECK(c != nullptr);
    if (!c)
        return;
    ZrPictureOptions options = {};
    options.reflections = 1;
    options.reflection_strength = 0.3f;
    zr_context_set_picture_options(c, &options);
    struct AskResult {
        bool asked = false;
        int reflect_rc = Z_ERROR_UNSUPPORTED;
        int normal_rc = Z_ERROR_UNSUPPORTED;
    };
    auto frame = [&](bool ask) {
        ZrFrame *f = zr_frame_begin(c);
        AskResult r;
        r.asked = ask && zr_frame_reflections(f);
        zr_clear(f, true, true, 0xff000000u);
        zr_frame_submit(f);
        int w = 0, h = 0;
        r.reflect_rc = zr_target_read_output(c, ZR_GPU_OUTPUT_REFLECT, &w, &h, nullptr);
        r.normal_rc = zr_target_read_output(c, ZR_GPU_OUTPUT_NORMAL, &w, &h, nullptr);
        return r;
    };
    const auto without = frame(false);
    ZTEST_CHECK(!without.asked);
    ZTEST_CHECK(without.reflect_rc != Z_OK);
    ZTEST_CHECK(without.normal_rc != Z_OK);
    const auto with = frame(true);
    ZTEST_CHECK(with.asked);
    ZTEST_CHECK_EQ(with.reflect_rc, Z_OK);
    ZTEST_CHECK_EQ(with.normal_rc, Z_OK);
    options.reflections = 0;
    zr_context_set_picture_options(c, &options);
    const auto off = frame(true);
    ZTEST_CHECK(!off.asked);
    ZTEST_CHECK(off.reflect_rc != Z_OK);
    ZTEST_CHECK(off.normal_rc != Z_OK);
    zr_context_destroy(c);
}

/* A view the passes take: the camera of test_view_projection with a perspective whose stored depth
 * gives a distance (near 1, far 100, the near plane at the largest depth). */
ZrViewParams pass_view() {
    ZrViewParams view = {};
    view.camera.flags = ZR_VIEW_CAMERA_VALID;
    view.camera.guard = 1.0f;
    view.camera.tan_half_fov = 0.5f;
    view.camera.aspect = 4.0f / 3.0f;
    view.screen_scale[0] = 256.0f;
    view.screen_scale[1] = -224.0f;
    view.screen_scale[2] = -8388607.5f;
    view.screen_offset[0] = 2048.0f + 256.0f;
    view.screen_offset[1] = 2048.0f + 224.0f;
    view.screen_offset[2] = 8388607.5f;
    view.draw_origin[0] = view.draw_origin[1] = 2048.0f;
    view.clip_matrix[0] = view.clip_matrix[5] = 1.0f;
    view.clip_matrix[10] = -101.0f / 99.0f;
    view.clip_matrix[11] = -1.0f;
    view.clip_matrix[14] = -200.0f / 99.0f;
    return view;
}

/* zr_reflect::prepare builds the programs the passes need, once: the rays, their filter and the last
 * pass for the target's format, and the pass over the sky where the device builds it. The passes
 * recorded after it on such a target build nothing more, and neither does a second call. The copy
 * of the last pass that reads the shadow map is built only when it is asked for, and only where the
 * device draws shadow maps. Another target format or the occlusion's factor each add only their own
 * last pass, with its copy when that is asked for. */
void test_prepare() {
    const uint64_t errors_before = zr_gpu_error_count(dev);
    zr_reflect::State *state = zr_reflect::create();
    auto prepared = [&](int format, bool occlusion, bool shadowed) {
        const int before = zr_gpu_image_program_count(dev);
        ZTEST_CHECK(zr_reflect::prepare(dev, state, format, occlusion, shadowed));
        return zr_gpu_image_program_count(dev) - before;
    };
    const int first = prepared(ZR_GPU_FORMAT_RGBA16F, false, false);
    std::printf("reflect: prepare built %d programs\n", first);
    ZTEST_CHECK(first == 3 || first == 4);
    ZTEST_CHECK_EQ(prepared(ZR_GPU_FORMAT_RGBA16F, false, false), 0);
    const int usage = ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_COPY_DEST;
    zr_reflect::Inputs in;
    in.target = zr_gpu_texture_create(dev, 256, 224, ZR_GPU_FORMAT_RGBA16F, usage);
    in.depth = zr_gpu_texture_create(dev, 256, 224, ZR_GPU_FORMAT_DEPTH24_STENCIL8,
                                     ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED);
    in.reflect = zr_gpu_texture_create(dev, 256, 224, zr_gpu_output_format(ZR_GPU_OUTPUT_REFLECT), usage);
    in.normal = zr_gpu_texture_create(dev, 256, 224, zr_gpu_output_format(ZR_GPU_OUTPUT_NORMAL), usage);
    in.view = pass_view();
    in.width = 256;
    in.height = 224;
    ZTEST_CHECK(in.target && in.depth && in.reflect && in.normal);
    if (in.target && in.depth && in.reflect && in.normal) {
        const int before = zr_gpu_image_program_count(dev);
        ZTEST_CHECK(zr_reflect::reflect(dev, state, in));
        zr_gpu_flush(dev);
        ZTEST_CHECK_EQ(zr_gpu_image_program_count(dev) - before, 0);
    }
    /* Asked only now: the calls above must not need the answer. */
    const int copy_count = zr_gpu_shadows_supported(dev) ? 1 : 0;
    ZTEST_CHECK_EQ(prepared(ZR_GPU_FORMAT_RGBA16F, false, true), copy_count);
    ZTEST_CHECK_EQ(prepared(ZR_GPU_FORMAT_RGBA16F, false, true), 0);
    ZTEST_CHECK_EQ(prepared(ZR_GPU_FORMAT_RGBA16F, true, false), 1);
    ZTEST_CHECK_EQ(prepared(ZR_GPU_FORMAT_RGBA16F, true, true), copy_count);
    ZTEST_CHECK_EQ(prepared(ZR_GPU_FORMAT_RGBA8, false, true), 1 + copy_count);
    ZTEST_CHECK_EQ(prepared(ZR_GPU_FORMAT_RGBA8, false, true), 0);
    ZTEST_CHECK_EQ(prepared(ZR_GPU_FORMAT_RGBA8, false, false), 0);
    ZTEST_CHECK_EQ(prepared(ZR_GPU_FORMAT_RGBA8, true, false), 1);
    ZTEST_CHECK_EQ(prepared(ZR_GPU_FORMAT_RGBA8, true, true), copy_count);
    ZTEST_CHECK_EQ(prepared(ZR_GPU_FORMAT_RGBA8, true, true), 0);
    ZTEST_CHECK_EQ(prepared(ZR_GPU_FORMAT_RGBA16F, true, true), 0);
    ZTEST_CHECK_EQ(zr_gpu_error_count(dev), errors_before);
    for (ZrGpuTexture *x : {in.target, in.depth, in.reflect, in.normal})
        zr_gpu_texture_destroy(dev, x);
    zr_reflect::destroy(dev, state);
}

/* The image programs that a frame which draws nothing that reflects makes its context build, with
 * or without the game's asking for the reflections. */
int frame_builds(ZrContext *c, bool ask = true) {
    const int before = zr_gpu_image_program_count(zr_context_gpu(c));
    ZrFrame *f = zr_frame_begin(c);
    if (ask)
        zr_frame_reflections(f);
    zr_clear(f, true, true, 0xff000000u);
    zr_frame_submit(f);
    zr_context_finish(c);
    return zr_gpu_image_program_count(zr_context_gpu(c)) - before;
}

/* How many image programs a frame that draws one surface over the whole picture makes its context
 * build. The same surface with and without its reflection strip tells the programs of the
 * reflections from whatever else a first scene builds: with the strip (reflective) the frame asks
 * for the reflections and their passes run; without it the frame does not ask, so that it gives
 * the context no occasion to build them ahead. */
int scene_frame_builds(ZrContext *c, bool reflective) {
    const int before = zr_gpu_image_program_count(zr_context_gpu(c));
    ZrFrame *f = zr_frame_begin(c);
    if (reflective)
        zr_frame_reflections(f);
    zr_clear(f, true, true, 0xff000000u);
    const ZrViewParams view = pass_view();
    zr_frame_note_view(f, &view);
    ZrState state;
    zr_state_default(&state);
    state.depth_test = ZR_DEPTH_GEQUAL;
    state.depth_write = 1;
    state.color_mask = ZR_WRITE_RGB | ZR_WRITE_A;
    zr_frame_scene_state(f, &state);
    zr_frame_scene_surface_outputs(f, true);
    zr_frame_scene_reflect(f, reflective ? 255 : 0);
    /* 10 units in front of the camera, as the view stores that depth. */
    const float distance = 10.0f;
    const float ndc = (view.clip_matrix[14] - view.clip_matrix[10] * distance) / distance;
    const uint32_t z = static_cast<uint32_t>(std::lround(view.screen_scale[2] * ndc + view.screen_offset[2]));
    const int w = ZR_GAME_WIDTH * 16, h = ZR_GAME_HEIGHT * 16;
    const Zr2dVertex v[4] = {{0, 0, z, 0x80c0c0c0u, 0, 0, 1.0f, 255},
                             {w, 0, z, 0x80c0c0c0u, 1, 0, 1.0f, 255},
                             {0, h, z, 0x80c0c0c0u, 0, 1, 1.0f, 255},
                             {w, h, z, 0x80c0c0c0u, 1, 1, 1.0f, 255}};
    ZrGpuSurface surface[4] = {};
    for (ZrGpuSurface &sv : surface) {
        sv.normal[2] = 32767;
        sv.normal[3] = ZR_GPU_NORMAL_VERTEX;
        sv.base_color[0] = sv.base_color[1] = sv.base_color[2] = 192;
        sv.base_color[3] = 128;
    }
    const uint32_t indices[6] = {0, 1, 2, 2, 1, 3};
    zr_frame_scene_indexed(f, v, 4, indices, 6, nullptr, surface);
    zr_frame_scene_reflect(f, 0);
    zr_frame_scene_surface_outputs(f, false);
    zr_frame_submit(f);
    zr_context_finish(c);
    return zr_gpu_image_program_count(zr_context_gpu(c)) - before;
}

/* A context that builds the programs of the reflections ahead (Direct3D 12, ZOHAR_GPU_WARM=1, or
 * ZOHAR_REFLECT_WARM=1) builds them in the first frame that asks for the reflections, before any
 * reflective surface is drawn, and nothing in the frames after it; with the option off, or in a
 * frame that does not ask, it builds nothing. It builds the form of the last pass for the occlusion
 * as it is, and the copy of that form that reads the shadow map only with dynamic shadows. The
 * first frame that draws a reflective surface then builds nothing: what was built ahead is what
 * its passes ask for. When the occlusion or the shadows change after that, the next frame builds
 * what is missing for them and only that, and a change back builds nothing. A context that does
 * not build ahead (the other backends, ZOHAR_GPU_WARM=0, or ZOHAR_REFLECT_WARM=0, with
 * ZOHAR_REFLECT_WARM taking precedence over ZOHAR_GPU_WARM) builds nothing until a surface
 * reflects, and builds the programs in that frame. */
void test_frame_builds_ahead() {
    const char *set_reflect = std::getenv("ZOHAR_REFLECT_WARM");
    const bool reflect_was_set = set_reflect != nullptr;
    const std::string reflect_was = set_reflect ? set_reflect : "";
    const char *set_gpu = std::getenv("ZOHAR_GPU_WARM");
    const bool gpu_was_set = set_gpu != nullptr;
    const std::string gpu_was = set_gpu ? set_gpu : "";
    /* Both unset (the backend decides), ZOHAR_GPU_WARM=1/0, ZOHAR_REFLECT_WARM overriding
     * ZOHAR_GPU_WARM in both directions, and reflection warm-up with occlusion on and with dynamic
     * shadows. */
    const struct {
        const char *gpu_warm;
        const char *reflect_warm;
        int occlusion, shadows;
    } cases[7] = {{nullptr, nullptr, 0, 0}, {"1", nullptr, 0, 0}, {"0", nullptr, 0, 0},
                  {"0", "1", 0, 0},         {"1", "0", 0, 0},     {nullptr, "1", 1, 0},
                  {nullptr, "1", 0, 1}};
    /* What a context that builds ahead built without the copy, once one did: a context that does
     * not must build as many in its first reflective frame. */
    int without_copy = 0;
    for (const auto &k : cases) {
        if (k.gpu_warm)
            ztest_setenv("ZOHAR_GPU_WARM", k.gpu_warm);
        else
            ztest_unsetenv("ZOHAR_GPU_WARM");
        if (k.reflect_warm)
            ztest_setenv("ZOHAR_REFLECT_WARM", k.reflect_warm);
        else
            ztest_unsetenv("ZOHAR_REFLECT_WARM");
        ZrContextDesc desc = {};
        ZrContext *c = zr_context_create(&desc);
        ZTEST_CHECK(c != nullptr);
        if (!c)
            continue;
        ZrGpuDevice *gpu = zr_context_gpu(c);
        ZrGpuInfo info = {};
        zr_gpu_get_info(gpu, &info);
        const bool ahead = k.reflect_warm ? k.reflect_warm[0] == '1'
                                          : k.gpu_warm ? k.gpu_warm[0] == '1'
                                                       : true;
        const uint64_t errors_before = zr_gpu_error_count(gpu);
        const bool occlusion_possible = (zr_context_outputs_ask(c, 0) & (1 << ZR_GPU_OUTPUT_BASE_COLOR)) != 0;
        ZrPictureOptions options = {};
        options.reflection_strength = 0.3f;
        options.occlusion = k.occlusion && occlusion_possible;
        zr_context_set_picture_options(c, &options);
        /* The forms of the last pass that the context should build in the next asking frame: the
         * one for the occlusion as it is, and with dynamic shadows its copy, each once. */
        bool dynamic = false, form_built[2] = {}, copy_built[2] = {};
        auto missing = [&] {
            const int o = options.occlusion ? 1 : 0;
            const int n = (form_built[o] ? 0 : 1) + (dynamic && !copy_built[o] ? 1 : 0);
            form_built[o] = true;
            copy_built[o] = copy_built[o] || dynamic;
            return ahead ? n : 0;
        };
        auto toggle_occlusion = [&] {
            options.occlusion = !options.occlusion;
            zr_context_set_picture_options(c, &options);
        };
        ZTEST_CHECK_EQ(frame_builds(c), 0);
        options.reflections = 1;
        zr_context_set_picture_options(c, &options);
        ZTEST_CHECK_EQ(frame_builds(c, false), 0);
        if (k.shadows)
            dynamic = zr_scene_set_shadows(c, ZR_SHADOWS_DYNAMIC) == ZR_SHADOWS_DYNAMIC;
        /* The rays and their filter, the pass over the sky where the device builds it, and the
         * last pass: without dynamic shadows one program, with them two. */
        const int first = frame_builds(c);
        const int last = missing();
        std::printf("reflect: on %s with ZOHAR_GPU_WARM %s, ZOHAR_REFLECT_WARM %s and %s shadows the first asking "
                    "frame built %d programs\n",
                    info.backend, k.gpu_warm ? k.gpu_warm : "unset", k.reflect_warm ? k.reflect_warm : "unset",
                    dynamic ? "dynamic" : "the original's", first);
        if (ahead)
            ZTEST_CHECK(first == 2 + last || first == 3 + last);
        else
            ZTEST_CHECK_EQ(first, 0);
        if (ahead && !dynamic)
            without_copy = first;
        ZTEST_CHECK_EQ(frame_builds(c), 0);
        /* The first reflective surface. A frame with the same surface without its strip comes
         * first and builds whatever else a first scene needs (the occlusion's programs). The
         * reflective one then builds nothing where the programs were built ahead, so they are the
         * forms its passes ask for (the target's format, the occlusion's factor), and builds them
         * itself anywhere else: the rays, their filter, the pass over the sky where the device
         * builds it and the last pass, without the copy that reads the shadow map, because these
         * frames have none. */
        scene_frame_builds(c, false);
        const int reflective = scene_frame_builds(c, true);
        std::printf("reflect: the first reflective frame built %d programs\n", reflective);
        if (ahead)
            ZTEST_CHECK_EQ(reflective, 0);
        else if (without_copy)
            ZTEST_CHECK_EQ(reflective, without_copy);
        else
            ZTEST_CHECK(reflective == 3 || reflective == 4);
        ZTEST_CHECK_EQ(scene_frame_builds(c, true), 0);
        /* The occlusion (which reads the base color output) builds its own programs with its first
         * pass, in a frame with a scene: the frames below have none, so all that is built is the
         * reflections' last pass with or without the occlusion's factor. */
        if (occlusion_possible) {
            toggle_occlusion();
            ZTEST_CHECK_EQ(frame_builds(c), missing());
            ZTEST_CHECK_EQ(frame_builds(c), 0);
            toggle_occlusion();
            ZTEST_CHECK_EQ(frame_builds(c), 0);
        }
        /* Dynamic shadows, where the device draws shadow maps: the copies that read the map, each
         * in the first frame that has its occlusion. */
        dynamic = zr_scene_set_shadows(c, ZR_SHADOWS_DYNAMIC) == ZR_SHADOWS_DYNAMIC;
        ZTEST_CHECK_EQ(frame_builds(c), missing());
        ZTEST_CHECK_EQ(frame_builds(c), 0);
        if (occlusion_possible) {
            toggle_occlusion();
            ZTEST_CHECK_EQ(frame_builds(c), missing());
        }
        zr_scene_set_shadows(c, ZR_SHADOWS_ORIGINAL);
        ZTEST_CHECK_EQ(frame_builds(c), 0);
        zr_scene_set_shadows(c, ZR_SHADOWS_DYNAMIC);
        ZTEST_CHECK_EQ(frame_builds(c), 0);
        ZTEST_CHECK_EQ(zr_gpu_error_count(gpu), errors_before);
        zr_context_destroy(c);
    }
    if (reflect_was_set)
        ztest_setenv("ZOHAR_REFLECT_WARM", reflect_was.c_str());
    else
        ztest_unsetenv("ZOHAR_REFLECT_WARM");
    if (gpu_was_set)
        ztest_setenv("ZOHAR_GPU_WARM", gpu_was.c_str());
    else
        ztest_unsetenv("ZOHAR_GPU_WARM");
}

} // namespace

int main() {
    zlog_add_console_sink();
    test_mirror_ray();
    test_view_projection();
    dev = zr_gpu_create(nullptr, 0, 0, ZR_GPU_BACKEND_DEFAULT);
    if (!dev) {
        std::printf("no graphics device, the passes are skipped\n");
        ZTEST_END();
    }
    test_trace_and_apply();
    test_env_fallback_and_spec_occ();
    test_prepare();
    zr_gpu_destroy(dev);
    test_frame_asks();
    test_frame_builds_ahead();
    ZTEST_END();
}
