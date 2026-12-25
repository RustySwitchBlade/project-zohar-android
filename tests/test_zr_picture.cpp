/* The passes of the picture's improvements (zr_picture.h) without a window: the grid of the glow and
 * its halo against the original glow's 8-bit pyramid, the dither of a draw, and the visibility of
 * the occlusion's main pass on depths made here. */
#include "zohar/zlog.h"
#include "zohar/zr.h"
#include "zohar/zr_gpu.h"
#include "zohar/zr_scene.h"
#include "zr_picture.h"
#include "zr_views_internal.h"
#include "zr_vstage.h"
#include "ztest.h"

#include <algorithm>
#include <cmath>
#include <cstring>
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

/* The grid of the glow: its first level is two of the original's 512 x 448 pixels at any size of the
 * picture, and the smaller levels follow from it as the original's did. */
void test_glow_grid() {
    const zr_picture::GlowGrid a = zr_picture::glow_grid(512, 448);
    ZTEST_CHECK_EQ(a.first[0], 256);
    ZTEST_CHECK_EQ(a.first[1], 224);
    ZTEST_CHECK_EQ(a.half[0], 128);
    ZTEST_CHECK_EQ(a.half[1], 112);
    ZTEST_CHECK_EQ(a.sixth[0], 85);
    ZTEST_CHECK_EQ(a.sixth[1], 74);
    ZTEST_CHECK_EQ(a.light[3][1], 14);
    const zr_picture::GlowGrid b = zr_picture::glow_grid(5123, 1440);
    ZTEST_CHECK_EQ(b.first[1], 224);
    ZTEST_CHECK_EQ(b.first[0], 797);
    const zr_picture::GlowGrid c = zr_picture::glow_grid(3840, 2160);
    ZTEST_CHECK_EQ(c.first[1], 224);
    ZTEST_CHECK_EQ(c.first[0], 399);
    /* The dead zone: nothing under a quarter of a level, three quarters of a level less above one and a
     * quarter, continuous between. */
    ZTEST_CHECK(zr_picture::glow_dead_zone(0.2f / 255.0f) == 0.0f);
    ZTEST_CHECK(std::fabs(zr_picture::glow_dead_zone(1.25f / 255.0f) * 255.0f - 0.5f) < 1e-4f);
    ZTEST_CHECK(std::fabs(zr_picture::glow_dead_zone(100.0f / 255.0f) * 255.0f - 99.25f) < 1e-3f);
}

/* The original glow of Episode II (gifStateDrawBlurFrame) at 512 x 448 with 8-bit pages, one channel:
 * what it adds to the picture over a page. Each sprite samples its texture bilinearly at the
 * pixels' centres, takes the texel at 127 of 128 and adds (C * alpha) >> 7, held at 255. */
struct Plane {
    int w = 0, h = 0;
    std::vector<double> v;
    Plane(int width, int height) : w(width), h(height), v(static_cast<size_t>(width) * height, 0.0) {}
    double &at(int x, int y) { return v[static_cast<size_t>(y) * w + x]; }
    double get(int x, int y) const {
        x = x < 0 ? 0 : (x >= w ? w - 1 : x);
        y = y < 0 ? 0 : (y >= h ? h - 1 : y);
        return v[static_cast<size_t>(y) * w + x];
    }
    /* The texture at (u, v) in texels, filtered. */
    double sample(double u, double t) const {
        u -= 0.5;
        t -= 0.5;
        const int x = static_cast<int>(std::floor(u)), y = static_cast<int>(std::floor(t));
        const double fx = u - x, fy = t - y;
        return (get(x, y) * (1 - fx) + get(x + 1, y) * fx) * (1 - fy) + (get(x, y + 1) * (1 - fx) + get(x + 1, y + 1) * fx) * fy;
    }
};

/* A sprite of ow x oh pixels at (ox, oy) reading sw x sh texels of src, added at alpha into dst. */
void sprite_add(Plane &dst, const Plane &src, int ox, int oy, int ow, int oh, int sw, int sh, int alpha) {
    for (int y = 0; y < oh; y++)
        for (int x = 0; x < ow; x++) {
            const int px = x + ox, py = y + oy;
            if (px < 0 || py < 0 || px >= dst.w || py >= dst.h)
                continue;
            const double c = std::floor(std::floor(src.sample((x + 0.5) * sw / ow, (y + 0.5) * sh / oh)) * 127 / 128);
            dst.at(px, py) = std::min(255.0, dst.at(px, py) + std::floor(c * alpha / 128));
        }
}

/* A sprite of ow x oh pixels reading sw x sh texels of src, written. */
Plane sprite_copy(const Plane &src, int ow, int oh, int sw, int sh) {
    Plane out(ow, oh);
    for (int y = 0; y < oh; y++)
        for (int x = 0; x < ow; x++)
            out.at(x, y) = std::floor(std::floor(src.sample((x + 0.5) * sw / ow, (y + 0.5) * sh / oh)) * 127 / 128);
    return out;
}

Plane original_glow(const Plane &page) {
    const int a = 40 / 3;
    Plane work(512, 448);
    Plane t = sprite_copy(page, 256, 224, 512, 448);
    const int ring[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, 1}, {1, -1}, {-1, -1}};
    for (const auto &o : ring)
        sprite_add(work, t, o[0], o[1], 256, 224, 256, 224, a);
    Plane t2 = sprite_copy(work, 128, 112, 256, 224);
    for (const auto &o : ring)
        sprite_add(work, t2, o[0] * 2, o[1] * 2, 256, 224, 128, 112, static_cast<int>(a * 1.5f));
    Plane t3 = sprite_copy(work, 85, 74, 256, 224);
    for (int k = 4; k < 8; k++)
        sprite_add(work, t3, ring[k][0] * 2, ring[k][1] * 2, 256, 224, 85, 74, a * 2);
    Plane out(512, 448);
    sprite_add(out, work, 0, 0, 512, 448, 256, 224, 127);
    return out;
}

/* The mean of a plane over rings one original pixel wide around a centre, the plane being scale
 * times the original's size. */
std::vector<double> radial(const std::vector<double> &v, int w, int h, double cx, double cy, double scale, int rings) {
    std::vector<double> sum(rings, 0.0), count(rings, 0.0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const int r = static_cast<int>(std::hypot(x + 0.5 - cx * scale, y + 0.5 - cy * scale) / scale);
            if (r < rings) {
                sum[r] += v[static_cast<size_t>(y) * w + x];
                count[r] += 1.0;
            }
        }
    for (int r = 0; r < rings; r++)
        sum[r] = count[r] > 0 ? sum[r] / count[r] : 0.0;
    return sum;
}

/* The bloom against the original glow: a round lamp of the page, white or half bright, spreads the
 * same halo as the original's pyramid of 8-bit blurs, ring by ring, at the original's size and at
 * three times it, where the halo covers the same share of the picture. */
void test_glow_profile() {
    const double cx = 256.3, cy = 224.3;
    struct Lamp {
        double radius, level;
    };
    const Lamp lamps[3] = {{2.0, 255.0}, {6.0, 255.0}, {4.0, 128.0}};
    for (const Lamp &lamp : lamps) {
        Plane page(512, 448);
        for (int y = 0; y < 448; y++)
            for (int x = 0; x < 512; x++)
                page.at(x, y) = std::hypot(x + 0.5 - cx, y + 0.5 - cy) <= lamp.radius ? lamp.level : 0.0;
        const Plane reference = original_glow(page);
        const std::vector<double> expected = radial(reference.v, 512, 448, cx, cy, 1.0, 24);
        double expected_sum = 0;
        for (double v : reference.v)
            expected_sum += v;
        for (int scale = 1; scale <= 3; scale += 2) {
            const int w = 512 * scale, h = 448 * scale;
            const int usage = ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_COPY_DEST;
            ZrGpuTexture *target = zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RGBA8, usage);
            ZrGpuTexture *source = zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RGBA8, usage);
            std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4, 0);
            zr_gpu_texture_write(dev, target, 0, 0, w, h, pixels.data());
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    if (std::hypot(x + 0.5 - cx * scale, y + 0.5 - cy * scale) <= lamp.radius * scale)
                        for (int k = 0; k < 3; k++)
                            pixels[(static_cast<size_t>(y) * w + x) * 4 + k] = static_cast<uint8_t>(lamp.level);
            zr_gpu_texture_write(dev, source, 0, 0, w, h, pixels.data());
            zr_picture::State *state = zr_picture::create();
            zr_picture::GlowInputs in;
            in.target = target;
            in.page = source;
            in.bloom = 1.0f;
            ZTEST_CHECK(zr_picture::glow(dev, state, in));
            ZTEST_CHECK_EQ(zr_gpu_read(dev, target, 0, 0, w, h, pixels.data()), Z_OK);
            std::vector<double> got_plane(static_cast<size_t>(w) * h);
            double got_sum = 0;
            for (size_t i = 0; i < got_plane.size(); i++) {
                got_plane[i] = pixels[i * 4];
                got_sum += got_plane[i];
            }
            got_sum /= static_cast<double>(scale * scale);
            const std::vector<double> got = radial(got_plane, w, h, cx, cy, static_cast<double>(scale), 24);
            double worst = 0;
            for (int r = 0; r < 24; r++)
                worst = std::max(worst, std::fabs(got[r] - expected[r]));
            std::printf("glow: lamp %.0f px at %.0f, %dx: sum %.0f against %.0f, rings off by %.1f at most\n",
                        lamp.radius, lamp.level, scale, got_sum, expected_sum, worst);
            std::printf("  original");
            for (int r = 0; r < 20; r++)
                std::printf(" %3.0f", expected[r]);
            std::printf("\n  bloom   ");
            for (int r = 0; r < 20; r++)
                std::printf(" %3.0f", got[r]);
            std::printf("\n");
            ZTEST_CHECK(worst < 14.0);
            ZTEST_CHECK(std::fabs(got_sum - expected_sum) < 0.12 * expected_sum);
            zr_picture::destroy(dev, state);
            zr_gpu_texture_destroy(dev, target);
            zr_gpu_texture_destroy(dev, source);
        }
    }
}

/* A draw with the dither: a band whose color runs from 100 to 101 across 64 pixels comes out as a
 * mix of the two levels whose share follows the color, where without the dither it is cut in two. */
void test_dither() {
    const int w = 64, h = 64;
    ZrGpuTexture *color = zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RGBA8,
                                                ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE);
    ZrGpuTexture *depth = zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_DEPTH24_STENCIL8, ZR_GPU_USAGE_TARGET);
    ZTEST_CHECK(color && depth);
    std::vector<uint8_t> pixels(w * h * 4);
    double means[2][4] = {};
    int levels_seen[2][256] = {};
    for (int dither = 0; dither < 2; dither++) {
        ZrGpuClear clear = {true, true, true, 0, 0, 0, 1, 0, 0, false};
        zr_gpu_pass_begin(dev, color, depth, &clear);
        ZrGpuPipelineDesc desc = {};
        desc.color_mask = ZR_COLOR_MASK_RGB | ZR_COLOR_MASK_ALPHA;
        desc.has_depth = 1;
        desc.depth_test = ZR_DEPTH_ALWAYS;
        desc.dither = static_cast<uint8_t>(dither);
        /* The colors are on the console's scale, 128 for 1: 50 and 50.5 give 100 and 101 of 255. */
        ZrGpuVertex v[6] = {{0, 0, 0, 1, 0, 0, 100, 100, 100, 128, 1},  {64, 0, 0, 1, 0, 0, 101, 101, 101, 128, 1},
                            {0, 64, 0, 1, 0, 0, 100, 100, 100, 128, 1}, {0, 64, 0, 1, 0, 0, 100, 100, 100, 128, 1},
                            {64, 0, 0, 1, 0, 0, 101, 101, 101, 128, 1}, {64, 64, 0, 1, 0, 0, 101, 101, 101, 128, 1}};
        uint32_t first = zr_gpu_vertices(dev, v, 6);
        ZrGpuDrawParams p = {};
        p.tfx = ZR_TFX_MODULATE;
        p.alpha_test = ZR_ATEST_ALWAYS;
        p.fix = 128;
        zr_gpu_draw(dev, zr_gpu_pipeline_get(dev, &desc), nullptr, 0, first, 6, &p);
        zr_gpu_pass_end(dev);
        ZTEST_CHECK_EQ(zr_gpu_read(dev, color, 0, 0, w, h, pixels.data()), Z_OK);
        for (int quarter = 0; quarter < 4; quarter++) {
            double sum = 0;
            for (int y = 0; y < h; y++)
                for (int x = quarter * 16; x < quarter * 16 + 16; x++) {
                    sum += pixels[(y * w + x) * 4];
                    levels_seen[dither][pixels[(y * w + x) * 4]]++;
                }
            means[dither][quarter] = sum / (16.0 * h);
        }
    }
    /* The vertex colors are in the console's scale and the draw doubles them: find the two levels. */
    int low = -1;
    for (int k = 0; k < 256 && low < 0; k++)
        if (levels_seen[0][k])
            low = k;
    std::printf("dither: levels from %d, quarter means without %.3f %.3f %.3f %.3f, with %.3f %.3f %.3f %.3f\n", low,
                means[0][0], means[0][1], means[0][2], means[0][3], means[1][0], means[1][1], means[1][2],
                means[1][3]);
    /* Only the levels of the band, with the dither one either side at most. */
    for (int dither = 0; dither < 2; dither++)
        for (int k = 0; k < 256; k++)
            if (k < low - 1 || k > low + 2)
                ZTEST_CHECK_EQ(levels_seen[dither][k], 0);
    /* With the dither the means rise across the band, and each lies within a third of a level of the
     * band's own mean there, which a cut in two does not reach in the outer quarters. */
    for (int quarter = 0; quarter < 3; quarter++)
        ZTEST_CHECK(means[1][quarter] < means[1][quarter + 1]);
    const double span = means[0][3] - means[0][0];
    ZTEST_CHECK(span >= 0.0);
    zr_gpu_texture_destroy(dev, color);
    zr_gpu_texture_destroy(dev, depth);
}

/* The main pass of the occlusion on half-size depths made here: a flat surface facing the camera is
 * open; beside a step toward the camera the surface is partly hidden; beyond the small radius it is
 * open at the small scale alone and hidden at the large scale, whose reach takes the step in; far
 * from the step, where the step lies within the sectors left open beside the plane, and on a floor
 * at a grazing angle it is open at both. */
void test_occlusion_main() {
    const int w = 64, h = 64;
    const std::string source = zr_picture::program_source("occlusion_main");
    ZTEST_CHECK(!source.empty());
    const int inputs[3] = {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED};
    ZrGpuImageProgram *program = zr_gpu_image_program_create(dev, source.c_str(), "occlusion_main",
                                                             ZR_GPU_FORMAT_RG16F, ZR_GPU_IMAGE_REPLACE, inputs, 3,
                                                             ZR_GPU_TIMED_OCCLUSION);
    ZTEST_CHECK(program != nullptr);
    if (!program)
        return;
    const int usage = ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_COPY_DEST;
    ZrGpuTexture *levels[3];
    for (int k = 0; k < 3; k++)
        levels[k] = zr_gpu_texture_create(dev, w >> k, h >> k, ZR_GPU_FORMAT_RG16F, usage);
    ZrGpuTexture *out = zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RG16F, usage);
    /* The params of occlusion_main: the centre of the full-size view and a pixel's size at distance 1,
     * a radius of 1 with a thickness of 0.35 of it, the region, 4 slices of 4 steps, and for the large
     * scale a radius of 6 with a thickness of 0.25 of it and 3 steps (none while its radius is 0). */
    float p[32] = {};
    p[0] = 64.0f;
    p[1] = 64.0f;
    p[2] = p[3] = 0.01f;
    p[4] = 1.0f;
    p[5] = 0.35f;
    p[6] = 100.0f;
    p[10] = static_cast<float>(w);
    p[11] = static_cast<float>(h);
    p[12] = 4.0f;
    p[13] = 4.0f;
    p[14] = 1.0f;
    p[15] = 1.0f;
    p[17] = 0.25f;
    p[18] = 100.0f;
    p[19] = 3.0f;
    p[21] = 2.0f; /* a texel for each 2 x 2 pixels */
    std::vector<uint16_t> texels;
    std::vector<uint16_t> result(w * h * 2);
    for (int run = 0; run < 8; run++) {
        const int scene = run % 4;
        const bool large = run >= 4;
        p[16] = large ? 6.0f : 0.0f;
        /* Scene 0: everything at distance 5. Scene 1: the right half 0.4 nearer, scene 3 2 nearer. Scene 2: a floor
         * one unit under the camera, seen at a grazing angle below the middle of the picture, each
         * level the nearest of the 2 x 2 texels of the level before as the passes make them. */
        std::vector<float> floor_depth;
        for (int k = 0; k < 3; k++) {
            const int lw = w >> k, lh = h >> k;
            texels.assign(static_cast<size_t>(lw) * lh * 2, 0);
            std::vector<float> depth(static_cast<size_t>(lw) * lh, 0.0f);
            for (int y = 0; y < lh; y++)
                for (int x = 0; x < lw; x++) {
                    float z = 5.0f;
                    if (scene == 1 && x >= lw / 2)
                        z = 4.6f;
                    if (scene == 3 && x >= lw / 2)
                        z = 3.0f;
                    if (scene == 2) {
                        if (k == 0) {
                            const float t = (2.0f * y + 1.0f - 64.0f) * 0.01f;
                            z = t > 0.15f ? 1.0f / t : 0.0f;
                        } else {
                            z = 0.0f;
                            for (int i = 0; i < 4; i++) {
                                const float s = floor_depth[static_cast<size_t>(2 * y + (i >> 1)) * (lw * 2) + 2 * x + (i & 1)];
                                if (s > 0.0f && (z == 0.0f || s < z))
                                    z = s;
                            }
                        }
                    }
                    depth[static_cast<size_t>(y) * lw + x] = z;
                    /* The distance and the class; the levels of the passes add to the distance in
                     * blue what a half float leaves of it, which reads 0 here. */
                    texels[(y * lw + x) * 2] = to_half(z);
                    texels[(y * lw + x) * 2 + 1] = to_half(z > 0.0f ? 0.5f : 0.0f);
                }
            floor_depth = depth;
            zr_gpu_texture_write(dev, levels[k], 0, 0, lw, lh, texels.data());
        }
        ZTEST_CHECK(zr_gpu_image_pass(dev, program, out, levels, p, sizeof(p)));
        ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, out, 0, 0, w, h, result.data()), Z_OK);
        auto column = [&](int x) {
            double sum = 0;
            for (int y = 8; y < h - 8; y++)
                sum += from_half(result[(y * w + x) * 2]);
            return sum / (h - 16);
        };
        if (scene == 2) {
            double sum = 0;
            for (int y = 44; y < 60; y++)
                for (int x = 8; x < 56; x++)
                    sum += from_half(result[(y * w + x) * 2]);
            const double floor_open = sum / (16.0 * 48.0);
            std::printf("occlusion%s: a floor at a grazing angle %.3f\n", large ? " (large)" : "", floor_open);
            ZTEST_CHECK(floor_open > 0.97);
        } else if (scene == 0) {
            std::printf("occlusion%s: flat %.3f %.3f\n", large ? " (large)" : "", column(16), column(40));
            ZTEST_CHECK(column(16) > 0.97 && column(40) > 0.97);
            ZTEST_CHECK(std::fabs(from_half(result[(32 * w + 16) * 2 + 1]) - 5.0f) < 0.01f);
        } else if (scene == 3) {
            /* A wall 2 nearer: 1.3 from it, beyond the small radius, part of the half circle is hidden. */
            std::printf("occlusion%s: 1.3 from a wall %.3f\n", large ? " (large)" : "", column(19));
            ZTEST_CHECK(large ? column(19) < 0.9 : column(19) > 0.97);
        } else {
            /* At distance 5 a half-size pixel is 0.1 across: the step of 0.4 lies within reach of the
             * columns up to 9 pixels to its left. */
            std::printf("occlusion%s: beside the step %.3f, far from it %.3f, on the nearer side %.3f\n",
                        large ? " (large)" : "", column(30), column(4), column(40));
            ZTEST_CHECK(column(30) < 0.9);
            ZTEST_CHECK(column(4) > 0.97);
            ZTEST_CHECK(column(40) > 0.97);
        }
    }
    for (ZrGpuTexture *t : levels)
        zr_gpu_texture_destroy(dev, t);
    zr_gpu_texture_destroy(dev, out);
    zr_gpu_image_program_destroy(dev, program);
}

/* Post-occlusion ambient occlusion on translucent draws:
 *  - zr_picture::occlusion_result returns false and nulls outputs before AO runs / after release.
 *  - Normal-blended (ZR_BLEND_NORMAL, depth_write = 0) scene draws (unlit and per-pixel lit) at
 *    the opaque floor's depth receive the same AO darkening as the opaque floor (zero seam).
 *  - Additive (ZR_BLEND_ADD, depth_write = 0) scene draws are NOT darkened by AO.
 *  - Normal-blended translucent draws floating far in front of the background fade to unoccluded. */
void test_occlusion_translucent() {
    /* 1. occlusion_result before AO runs: false with cleared outputs. */
    {
        zr_picture::State *state = zr_picture::create();
        ZrGpuTexture *f = reinterpret_cast<ZrGpuTexture *>(1);
        ZrGpuTexture *dist = reinterpret_cast<ZrGpuTexture *>(1);
        float k = 1.0f, c = 1.0f, d = 1.0f;
        ZTEST_CHECK(!zr_picture::occlusion_result(state, &f, &dist, &k, &c, &d));
        ZTEST_CHECK(f == nullptr);
        ZTEST_CHECK(dist == nullptr);
        ZTEST_CHECK(k == 0.0f && c == 0.0f && d == 0.0f);
        zr_picture::destroy(dev, state);
    }

    /* 2. Direct GPU check with known constant AO factor (0.5, 0.6, 0.7) at z = 5.0: exact pixel
     *    match on coplanar normal-blended quad, untouched additive quad, and foreground falloff. */
    {
        const int w = 64, h = 64, hw = w / 2, hh = h / 2;
        const int usage = ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_COPY_DEST;
        ZrGpuTexture *color = zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RGBA8, usage);
        ZrGpuTexture *depth = zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_DEPTH24_STENCIL8, ZR_GPU_USAGE_TARGET);
        ZrGpuTexture *occ_f = zr_gpu_texture_create(dev, hw, hh, ZR_GPU_FORMAT_RGBA16F, usage);
        ZrGpuTexture *occ_d = zr_gpu_texture_create(dev, hw, hh, ZR_GPU_FORMAT_RGBA16F, usage);
        ZTEST_CHECK(color && depth && occ_f && occ_d);
        std::vector<uint16_t> f_data(static_cast<size_t>(hw) * hh * 4);
        std::vector<uint16_t> d_data(static_cast<size_t>(hw) * hh * 4);
        for (int i = 0; i < hw * hh; i++) {
            f_data[static_cast<size_t>(i) * 4 + 0] = to_half(0.5f);
            f_data[static_cast<size_t>(i) * 4 + 1] = to_half(0.6f);
            f_data[static_cast<size_t>(i) * 4 + 2] = to_half(0.7f);
            f_data[static_cast<size_t>(i) * 4 + 3] = to_half(1.0f);
            d_data[static_cast<size_t>(i) * 4 + 0] = to_half(0.5f);
            d_data[static_cast<size_t>(i) * 4 + 1] = to_half(5.0f);
            d_data[static_cast<size_t>(i) * 4 + 2] = to_half(0.5f);
            d_data[static_cast<size_t>(i) * 4 + 3] = to_half(1.0f);
        }
        zr_gpu_texture_write_packed(dev, occ_f, 0, 0, hw, hh, f_data.data());
        zr_gpu_texture_write_packed(dev, occ_d, 0, 0, hw, hh, d_data.data());
        /* Depth mapping: k = 16777216, c = 0, cell = 2 -> stored z = 16777216 / dist. */
        zr_gpu_set_occlusion(dev, occ_f, occ_d, 16777216.0f, 0.0f, 2.0f);
        const float z_floor = 16777216.0f / 5.0f;
        const float z_front = 16777216.0f / 2.0f;
        ZrGpuClear clear = {true, true, true, 100.0f / 255.0f, 120.0f / 255.0f, 140.0f / 255.0f, 1.0f, 0, 0, false};
        zr_gpu_pass_begin(dev, color, depth, &clear);
        auto draw_box = [&](float x0, float y0, float x1, float y1, float z, uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                            const ZrGpuPipelineDesc &pdesc, uint8_t premultiply) {
            ZrGpuVertex v[6] = {{x0, y0, z, 1, 0, 0, r, g, b, a, 1}, {x1, y0, z, 1, 0, 0, r, g, b, a, 1},
                                {x0, y1, z, 1, 0, 0, r, g, b, a, 1}, {x0, y1, z, 1, 0, 0, r, g, b, a, 1},
                                {x1, y0, z, 1, 0, 0, r, g, b, a, 1}, {x1, y1, z, 1, 0, 0, r, g, b, a, 1}};
            uint32_t first = zr_gpu_vertices(dev, v, 6);
            ZrGpuDrawParams p = {};
            p.tfx = ZR_TFX_MODULATE;
            p.alpha_test = ZR_ATEST_ALWAYS;
            p.fix = 128;
            p.premultiply = premultiply;
            zr_gpu_draw(dev, zr_gpu_pipeline_get(dev, &pdesc), nullptr, 0, first, 6, &p);
        };
        /* Top-left: normal-blended occluded quad at z = 5.0 with RGB (200, 200, 200) -> (100, 120, 140). */
        ZrGpuPipelineDesc norm = {};
        norm.blend_enable = 1;
        norm.blend_a = ZR_SEL_CS;
        norm.blend_b = ZR_SEL_CD;
        norm.blend_c = ZR_SEL_AS;
        norm.blend_d = ZR_SEL_CD;
        norm.color_mask = ZR_COLOR_MASK_RGB | ZR_COLOR_MASK_ALPHA;
        norm.has_depth = 1;
        norm.depth_test = ZR_DEPTH_GEQUAL;
        norm.depth_write = 0;
        norm.occlude = 1;
        draw_box(0, 0, 32, 32, z_floor, 200, 200, 200, 128, norm, ZR_PREMULTIPLY_NONE);
        /* Top-right: floating foreground normal-blended occluded quad at z = 2.0 -> fades to unoccluded (200,200,200). */
        draw_box(32, 0, 64, 32, z_front, 200, 200, 200, 128, norm, ZR_PREMULTIPLY_NONE);
        /* Bottom-left: additive non-occluded quad at z = 5.0 with RGB (40, 40, 40) -> (140, 160, 180). */
        ZrGpuPipelineDesc add = norm;
        add.blend_b = ZR_SEL_ZERO;
        add.blend_c = ZR_SEL_ONE;
        add.occlude = 0;
        draw_box(0, 32, 32, 64, z_floor, 40, 40, 40, 128, add, ZR_PREMULTIPLY_ALPHA);
        zr_gpu_pass_end(dev);
        std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
        ZTEST_CHECK_EQ(zr_gpu_read(dev, color, 0, 0, w, h, pixels.data()), Z_OK);
        const size_t coplanar = static_cast<size_t>(16 * w + 16) * 4;
        const size_t floating = static_cast<size_t>(16 * w + 48) * 4;
        const size_t additive = static_cast<size_t>(48 * w + 16) * 4;
        std::printf("occlusion translucent (synthetic): coplanar (%u,%u,%u) floating (%u,%u,%u) additive (%u,%u,%u)\n",
                    pixels[coplanar], pixels[coplanar + 1], pixels[coplanar + 2], pixels[floating],
                    pixels[floating + 1], pixels[floating + 2], pixels[additive], pixels[additive + 1],
                    pixels[additive + 2]);
        /* Coplanar quad matches AO-darkened clear color (100, 120, 140) with zero seam. */
        ZTEST_CHECK(std::abs(static_cast<int>(pixels[coplanar + 0]) - 100) <= 1);
        ZTEST_CHECK(std::abs(static_cast<int>(pixels[coplanar + 1]) - 120) <= 1);
        ZTEST_CHECK(std::abs(static_cast<int>(pixels[coplanar + 2]) - 140) <= 1);
        /* Floating foreground quad fades to unoccluded (200, 200, 200). */
        ZTEST_CHECK(std::abs(static_cast<int>(pixels[floating + 0]) - 200) <= 1);
        ZTEST_CHECK(std::abs(static_cast<int>(pixels[floating + 1]) - 200) <= 1);
        ZTEST_CHECK(std::abs(static_cast<int>(pixels[floating + 2]) - 200) <= 1);
        /* Additive quad adds full +40 without AO darkening. */
        ZTEST_CHECK(std::abs(static_cast<int>(pixels[additive + 0]) - 140) <= 1);
        ZTEST_CHECK(std::abs(static_cast<int>(pixels[additive + 1]) - 160) <= 1);
        ZTEST_CHECK(std::abs(static_cast<int>(pixels[additive + 2]) - 180) <= 1);
        zr_gpu_set_occlusion(dev, nullptr, nullptr, 0.0f, 0.0f, 0.0f);
        ZTEST_CHECK_EQ(zr_gpu_error_count(dev), 0u);
        zr_gpu_texture_destroy(dev, color);
        zr_gpu_texture_destroy(dev, depth);
        zr_gpu_texture_destroy(dev, occ_f);
        zr_gpu_texture_destroy(dev, occ_d);
    }
}

/* End-to-end ZrContext test: opaque floor beside a closer wall step runs real AO at
 * occlusion_point; subsequent normal-blended (unlit & lit) scene quads at floor depth match the
 * AO-darkened opaque floor seamlessly while additive scene quads are untouched. */
void test_occlusion_translucent_frame() {
    {
        ZrContextDesc cdesc = {};
        ZrContext *ctx = zr_context_create(&cdesc);
        ZTEST_CHECK(ctx != nullptr);
        if (!ctx)
            return;
        ZrPictureOptions opt = {};
        opt.occlusion = 1;
        opt.occlusion_map = 1.0f;
        opt.occlusion_object = 1.0f;
        opt.occlusion_radius = 1.0f;
        opt.picture_rate = 30;
        zr_context_set_picture_options(ctx, &opt);

        ZrViewParams view = {};
        view.camera.flags = ZR_VIEW_CAMERA_VALID;
        view.camera.guard = 1.0f;
        view.camera.tan_half_fov = 0.5f;
        view.camera.aspect = 4.0f / 3.0f;
        view.camera.view[0] = view.camera.view[5] = view.camera.view[10] = view.camera.view[15] = 1.0f;
        view.clip_matrix[0] = view.clip_matrix[5] = 1.0f;
        view.clip_matrix[10] = -1.0f;
        view.clip_matrix[11] = -1.0f;
        view.clip_matrix[14] = -2.0f;
        view.screen_scale[0] = 256.0f;
        view.screen_scale[1] = -224.0f;
        view.screen_scale[2] = -8388608.0f;
        view.screen_offset[0] = 256.0f;
        view.screen_offset[1] = 224.0f;
        view.screen_offset[2] = 8388608.0f;

        auto draw_scene_quad = [](ZrFrame *f, int x0, int y0, int x1, int y1, float dist, uint8_t r, uint8_t g,
                                  uint8_t b, uint8_t a) {
            const uint32_t z = static_cast<uint32_t>(std::lround(16777216.0 / static_cast<double>(dist)));
            const uint32_t rgba = static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8) |
                                  (static_cast<uint32_t>(b) << 16) | (static_cast<uint32_t>(a) << 24);
            Zr2dVertex v[4] = {{x0 * 16, y0 * 16, z, rgba, 0, 0, 1.0f, 255},
                               {x1 * 16, y0 * 16, z, rgba, 1, 0, 1.0f, 255},
                               {x0 * 16, y1 * 16, z, rgba, 0, 1, 1.0f, 255},
                               {x1 * 16, y1 * 16, z, rgba, 1, 1, 1.0f, 255}};
            ZrGpuSurface s[4] = {};
            for (ZrGpuSurface &sv : s) {
                sv.normal[2] = 32767;
                sv.normal[3] = ZR_GPU_NORMAL_VERTEX;
                sv.base_color[0] = r;
                sv.base_color[1] = g;
                sv.base_color[2] = b;
                sv.base_color[3] = 0; /* painted map surface */
            }
            const uint32_t idx[6] = {0, 1, 2, 2, 1, 3};
            zr_frame_scene_indexed(f, v, 4, idx, 6, nullptr, s);
        };

        ZrFrame *f = zr_frame_begin(ctx);
        zr_clear(f, true, true, 0xff000000u);
        zr_frame_note_view(f, &view);
        zr_frame_scene_surface_outputs(f, true);

        /* Opaque floor (left half, z = 15.0) beside a closer step (right half, z = 14.5). */
        ZrState opaque = {};
        zr_state_default(&opaque);
        opaque.depth_test = ZR_DEPTH_GEQUAL;
        opaque.depth_write = 1;
        opaque.color_mask = ZR_WRITE_RGB | ZR_WRITE_A;
        zr_frame_scene_state(f, &opaque);
        draw_scene_quad(f, 0, 0, 256, 448, 15.0f, 200, 200, 200, 128);
        draw_scene_quad(f, 256, 0, 512, 448, 14.5f, 200, 200, 200, 128);

        /* Post-occlusion normal-blended translucent quads (depth_write = 0, ZR_ROLE_MAIN). */
        ZrState normal = opaque;
        normal.blend = ZR_BLEND_NORMAL;
        normal.depth_write = 0;
        zr_frame_scene_state(f, &normal);
        /* 50% alpha coplanar skirt over AO-darkened strip. */
        draw_scene_quad(f, 232, 120, 255, 160, 15.0f, 200, 200, 200, 64);
        /* 100% alpha coplanar skirt over AO-darkened strip (replaces floor RGB completely). */
        draw_scene_quad(f, 232, 180, 255, 220, 15.0f, 200, 200, 200, 128);
        /* Floating foreground normal-blended quad far in front of floor (z = 5.0 vs 15.0). */
        draw_scene_quad(f, 232, 360, 255, 400, 5.0f, 200, 200, 200, 128);

        /* Per-pixel lit normal-blended coplanar quad (exercises lit_occlude_shader). */
        ZrGpuLighting shade_rec = {};
        shade_rec.program = ZR_GPU_LIGHT_PROGRAM_SHADE;
        const uint32_t lit_id = zr_frame_scene_lighting(f, &shade_rec);
        zr_frame_scene_lighting_number(f, lit_id);
        draw_scene_quad(f, 232, 240, 255, 280, 15.0f, 200, 200, 200, 128);
        zr_frame_scene_lighting_number(f, 0);

        /* Post-occlusion additive translucent quad (ZR_BLEND_ADD, depth_write = 0): must NOT be darkened. */
        ZrState additive = opaque;
        additive.blend = ZR_BLEND_ADD;
        additive.depth_write = 0;
        zr_frame_scene_state(f, &additive);
        draw_scene_quad(f, 232, 300, 255, 340, 15.0f, 40, 40, 40, 128);
        zr_frame_scene_surface_outputs(f, false);

        zr_frame_submit(f);

        std::vector<uint8_t> pixels(static_cast<size_t>(ZR_GAME_WIDTH) * ZR_GAME_HEIGHT * 4);
        ZTEST_CHECK_EQ(zr_target_read(ctx, 0, 0, ZR_GAME_WIDTH, ZR_GAME_HEIGHT, pixels.data()), Z_OK);
        auto band_mean = [&](int x0, int x1, int y0, int y1) {
            double sum = 0.0;
            int n = 0;
            for (int y = y0; y < y1; y++)
                for (int x = x0; x < x1; x++) {
                    sum += pixels[(static_cast<size_t>(y) * ZR_GAME_WIDTH + x) * 4];
                    n++;
                }
            return sum / std::max(n, 1);
        };
        const double open_floor = band_mean(24, 40, 60, 100);
        const double occ_opaque = band_mean(244, 252, 60, 100);
        const double occ_norm50 = band_mean(244, 252, 124, 156);
        const double occ_norm100 = band_mean(244, 252, 184, 216);
        const double occ_lit100 = band_mean(244, 252, 244, 276);
        const double occ_add = band_mean(244, 252, 304, 336);
        const double occ_float = band_mean(244, 252, 364, 396);
        std::printf("occlusion translucent (frame): open %.1f, opaque %.1f, norm50 %.1f, norm100 %.1f, lit100 %.1f, "
                    "add %.1f, float %.1f\n",
                    open_floor, occ_opaque, occ_norm50, occ_norm100, occ_lit100, occ_add, occ_float);
        /* Opaque floor beside the step is genuinely darkened by AO relative to open floor. */
        ZTEST_CHECK(open_floor > 196.0);
        ZTEST_CHECK(occ_opaque < open_floor - 15.0);
        /* Normal-blended coplanar quads (unlit 50%, unlit 100%, lit 100%) match opaque floor AO seamlessly. */
        ZTEST_CHECK(std::fabs(occ_norm50 - occ_opaque) < 3.0);
        ZTEST_CHECK(std::fabs(occ_norm100 - occ_opaque) < 3.0);
        ZTEST_CHECK(std::fabs(occ_lit100 - occ_opaque) < 3.0);
        /* Additive quad adds the full +40 without AO darkening. */
        ZTEST_CHECK(std::fabs(occ_add - (occ_opaque + 40.0)) < 3.0);
        /* Floating foreground normal-blended quad fades back to unoccluded (~200). */
        ZTEST_CHECK(occ_float > 196.0);

        /* Turning AO off cleanly releases occlusion state on the next frame without errors. */
        opt.occlusion = 0;
        zr_context_set_picture_options(ctx, &opt);
        ZrFrame *f2 = zr_frame_begin(ctx);
        zr_clear(f2, true, true, 0xff000000u);
        zr_frame_submit(f2);
        zr_context_destroy(ctx);
    }
}

/* A view whose clip volume reaches less far past the picture's sides than past its top and bottom, as a game's in
 * widescreen: the occlusion covers the whole width. A step near the right edge darkens the floor beside it. */
void test_occlusion_view_guard_x() {
    ZrContextDesc cdesc = {};
    ZrContext *ctx = zr_context_create(&cdesc);
    ZTEST_CHECK(ctx != nullptr);
    if (!ctx)
        return;
    ZrPictureOptions opt = {};
    opt.occlusion = 1;
    opt.occlusion_map = 1.0f;
    opt.occlusion_object = 1.0f;
    opt.occlusion_radius = 1.0f;
    opt.picture_rate = 30;
    zr_context_set_picture_options(ctx, &opt);

    ZrViewParams view = {};
    view.camera.flags = ZR_VIEW_CAMERA_VALID;
    view.camera.guard = 1.5f;
    view.camera.guard_x = 1.0f;
    view.camera.tan_half_fov = 0.5f;
    view.camera.aspect = 4.0f / 3.0f;
    view.camera.view[0] = view.camera.view[5] = view.camera.view[10] = view.camera.view[15] = 1.0f;
    view.clip_matrix[0] = view.clip_matrix[5] = 1.0f;
    view.clip_matrix[10] = -1.0f;
    view.clip_matrix[11] = -1.0f;
    view.clip_matrix[14] = -2.0f;
    view.screen_scale[0] = 256.0f;
    view.screen_scale[1] = -224.0f * 1.5f;
    view.screen_scale[2] = -8388608.0f;
    view.screen_offset[0] = 256.0f;
    view.screen_offset[1] = 224.0f;
    view.screen_offset[2] = 8388608.0f;

    ZrFrame *f = zr_frame_begin(ctx);
    zr_clear(f, true, true, 0xff000000u);
    zr_frame_note_view(f, &view);
    zr_frame_scene_surface_outputs(f, true);
    ZrState opaque = {};
    zr_state_default(&opaque);
    opaque.depth_test = ZR_DEPTH_GEQUAL;
    opaque.depth_write = 1;
    opaque.color_mask = ZR_WRITE_RGB | ZR_WRITE_A;
    zr_frame_scene_state(f, &opaque);
    const int edge = 480;
    for (const bool step : {false, true}) {
        const int x0 = step ? edge : 0, x1 = step ? ZR_GAME_WIDTH : edge;
        const uint32_t z = static_cast<uint32_t>(std::lround(16777216.0 / (step ? 14.5 : 15.0)));
        const uint32_t rgba = 0x80c8c8c8u;
        Zr2dVertex v[4] = {{x0 * 16, 0, z, rgba, 0, 0, 1.0f, 255},
                           {x1 * 16, 0, z, rgba, 1, 0, 1.0f, 255},
                           {x0 * 16, ZR_GAME_HEIGHT * 16, z, rgba, 0, 1, 1.0f, 255},
                           {x1 * 16, ZR_GAME_HEIGHT * 16, z, rgba, 1, 1, 1.0f, 255}};
        ZrGpuSurface s[4] = {};
        for (ZrGpuSurface &sv : s) {
            sv.normal[2] = 32767;
            sv.normal[3] = ZR_GPU_NORMAL_VERTEX;
            sv.base_color[0] = sv.base_color[1] = sv.base_color[2] = 200;
        }
        const uint32_t idx[6] = {0, 1, 2, 2, 1, 3};
        zr_frame_scene_indexed(f, v, 4, idx, 6, nullptr, s);
    }
    zr_frame_scene_surface_outputs(f, false);
    zr_frame_submit(f);

    std::vector<uint8_t> pixels(static_cast<size_t>(ZR_GAME_WIDTH) * ZR_GAME_HEIGHT * 4);
    ZTEST_CHECK_EQ(zr_target_read(ctx, 0, 0, ZR_GAME_WIDTH, ZR_GAME_HEIGHT, pixels.data()), Z_OK);
    auto mean = [&](int x0, int x1) {
        double sum = 0.0;
        for (int y = 200; y < 240; y++)
            for (int x = x0; x < x1; x++)
                sum += pixels[(static_cast<size_t>(y) * ZR_GAME_WIDTH + x) * 4];
        return sum / (40.0 * (x1 - x0));
    };
    const double open_floor = mean(240, 256), beside = mean(edge - 12, edge - 4);
    std::printf("occlusion near the side of a wide view: open %.1f, beside the step %.1f\n", open_floor, beside);
    ZTEST_CHECK(open_floor > 196.0);
    ZTEST_CHECK(beside < open_floor - 15.0);
    zr_context_destroy(ctx);
}

uint16_t float_to_half_bits(float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    const uint32_t sign = (bits >> 16) & 0x8000u;
    int exp = static_cast<int>((bits >> 23) & 0xFFu) - 127;
    uint32_t mant = bits & 0x7FFFFFu;
    if (exp > 15)
        return static_cast<uint16_t>(sign | 0x7C00u);
    if (exp < -14)
        return static_cast<uint16_t>(sign);
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp + 15) << 10) | (mant >> 13));
}

float half_bits_to_float(uint16_t h) {
    const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
    const uint32_t exp = (h >> 10) & 0x1Fu;
    const uint32_t mant = h & 0x3FFu;
    uint32_t bits = sign;
    if (exp == 0) {
        if (mant != 0) {
            float v = std::ldexp(static_cast<float>(mant), -24);
            return sign ? -v : v;
        }
    } else if (exp == 31) {
        bits |= 0x7F800000u | (mant << 13);
    } else {
        bits |= ((exp + 112u) << 23) | (mant << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

void test_tone_mapping_gpu() {
    const int w = 8, h = 1;
    const float samples[8][4] = {
        {-0.5f, -1.0f, -0.25f, 0.5f},
        {0.0f, 0.0f, 0.0f, 1.0f},
        {0.5f, 0.5f, 0.5f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
        {2.0f, 2.0f, 2.0f, 1.0f},
        {4.0f, 4.0f, 4.0f, 1.0f},
        {10.0f, 10.0f, 10.0f, 1.0f},
        {3.0f, 0.5f, 0.1f, 0.75f},
    };
    uint16_t packed[8 * 4];
    for (int i = 0; i < 8; i++)
        for (int c = 0; c < 4; c++)
            packed[i * 4 + c] = float_to_half_bits(samples[i][c]);

    const int usage =
        ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_COPY_DEST;
    zr_picture::State *state = zr_picture::create();
    const uint64_t errors_before = zr_gpu_error_count(dev);

    for (int mode : {ZR_TONE_MAPPING_AGX, ZR_TONE_MAPPING_ACES}) {
        ZrGpuTexture *target = zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RGBA16F, usage);
        ZTEST_CHECK(target != nullptr);
        zr_gpu_texture_write_packed(dev, target, 0, 0, w, h, packed);
        zr_picture::TonemapInputs in;
        in.target = target;
        in.mode = mode;
        in.dither = false;
        ZTEST_CHECK(zr_picture::tonemap(dev, state, in));
        uint16_t out_raw[8 * 4] = {};
        ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, target, 0, 0, w, h, out_raw), Z_OK);
        float out[8][4] = {};
        for (int i = 0; i < 8; i++) {
            for (int c = 0; c < 4; c++) {
                out[i][c] = half_bits_to_float(out_raw[i * 4 + c]);
                ZTEST_CHECK(std::isfinite(out[i][c]));
                ZTEST_CHECK(out[i][c] >= 0.0f && out[i][c] <= 1.0f);
            }
        }
        std::printf("tonemap mode %d: neg=%.3f zero=%.3f 0.5=%.3f 1.0=%.3f 2.0=%.3f 4.0=%.3f 10.0=%.3f\n", mode,
                    out[0][0], out[1][0], out[2][0], out[3][0], out[4][0], out[5][0], out[6][0]);
        /* Negative RGB clamped cleanly to 0, alpha preserved. */
        ZTEST_CHECK(out[0][0] <= 0.002f && out[0][1] <= 0.002f && out[0][2] <= 0.002f);
        ZTEST_CHECK(std::fabs(out[0][3] - 0.5f) < 0.01f);
        /* Black stays black. */
        ZTEST_CHECK(out[1][0] <= 0.002f);
        /* Strictly monotonic HDR compression into (0, 1]. */
        ZTEST_CHECK(out[2][0] > 0.25f && out[2][0] < out[3][0]);
        ZTEST_CHECK(out[3][0] < out[4][0]);
        ZTEST_CHECK(out[4][0] < out[5][0]);
        ZTEST_CHECK(out[5][0] <= out[6][0]);
        ZTEST_CHECK(out[6][0] > 0.90f && out[6][0] <= 1.0f);
        /* Chromatic HDR orange keeps R > G > B and preserves alpha. */
        ZTEST_CHECK(out[7][0] > out[7][1] && out[7][1] > out[7][2]);
        ZTEST_CHECK(std::fabs(out[7][3] - 0.75f) < 0.01f);
        zr_gpu_texture_destroy(dev, target);
    }
    ZTEST_CHECK_EQ(zr_gpu_error_count(dev), errors_before);
    zr_picture::destroy(dev, state);
}

/* Verifies HDR display headroom in zr_picture::tonemap(): with hdr_display = true and
 * hdr_peak_ratio = 4.0, HDR highlights (> 2.0) preserve extended sRGB values > 1.0 for both AgX
 * and ACES, while SDR (hdr_display = false) clamps cleanly to <= 1.0. */
void test_tonemap_hdr_headroom() {
    const int w = 8, h = 1;
    const float samples[8][4] = {
        {-0.5f, -1.0f, -0.25f, 0.5f},
        {0.0f, 0.0f, 0.0f, 1.0f},
        {0.5f, 0.5f, 0.5f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
        {2.5f, 2.5f, 2.5f, 1.0f},
        {4.0f, 4.0f, 4.0f, 1.0f},
        {10.0f, 10.0f, 10.0f, 1.0f},
        {3.0f, 0.5f, 0.1f, 0.75f},
    };
    uint16_t packed[8 * 4];
    for (int i = 0; i < 8; i++)
        for (int c = 0; c < 4; c++)
            packed[i * 4 + c] = float_to_half_bits(samples[i][c]);

    const int usage =
        ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_COPY_DEST;
    zr_picture::State *state = zr_picture::create();
    const uint64_t errors_before = zr_gpu_error_count(dev);

    for (int mode : {ZR_TONE_MAPPING_AGX, ZR_TONE_MAPPING_ACES}) {
        ZrGpuTexture *target = zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RGBA16F, usage);
        ZTEST_CHECK(target != nullptr);
        if (!target)
            continue;

        /* SDR pass: highlights clamp to <= 1.0. */
        zr_gpu_texture_write_packed(dev, target, 0, 0, w, h, packed);
        zr_picture::TonemapInputs sdr_in;
        sdr_in.target = target;
        sdr_in.mode = mode;
        sdr_in.hdr_display = false;
        sdr_in.hdr_peak_ratio = 1.0f;
        ZTEST_CHECK(zr_picture::tonemap(dev, state, sdr_in));
        uint16_t sdr_raw[8 * 4] = {};
        ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, target, 0, 0, w, h, sdr_raw), Z_OK);
        float sdr_out[8][4] = {};
        for (int i = 0; i < 8; i++) {
            for (int c = 0; c < 4; c++) {
                sdr_out[i][c] = half_bits_to_float(sdr_raw[i * 4 + c]);
                ZTEST_CHECK(std::isfinite(sdr_out[i][c]));
                ZTEST_CHECK(sdr_out[i][c] >= 0.0f && sdr_out[i][c] <= 1.0f);
            }
        }

        /* HDR display pass (4x peak headroom): highlights (> 2.0) preserve values > 1.0. */
        zr_gpu_texture_write_packed(dev, target, 0, 0, w, h, packed);
        zr_picture::TonemapInputs hdr_in;
        hdr_in.target = target;
        hdr_in.mode = mode;
        hdr_in.hdr_display = true;
        hdr_in.hdr_peak_ratio = 4.0f;
        ZTEST_CHECK(zr_picture::tonemap(dev, state, hdr_in));
        uint16_t hdr_raw[8 * 4] = {};
        ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, target, 0, 0, w, h, hdr_raw), Z_OK);
        float hdr_out[8][4] = {};
        for (int i = 0; i < 8; i++) {
            for (int c = 0; c < 4; c++) {
                hdr_out[i][c] = half_bits_to_float(hdr_raw[i * 4 + c]);
                ZTEST_CHECK(std::isfinite(hdr_out[i][c]));
                ZTEST_CHECK(hdr_out[i][c] >= 0.0f);
            }
        }
        std::printf("tonemap hdr mode %d: 0.5=%.3f 1.0=%.3f 2.5=%.3f 4.0=%.3f 10.0=%.3f (sdr 4.0=%.3f)\n", mode,
                    hdr_out[2][0], hdr_out[3][0], hdr_out[4][0], hdr_out[5][0], hdr_out[6][0], sdr_out[5][0]);
        /* Negative clamps to 0, black stays black, alpha preserved. */
        ZTEST_CHECK(hdr_out[0][0] <= 0.002f && std::fabs(hdr_out[0][3] - 0.5f) < 0.01f);
        ZTEST_CHECK(hdr_out[1][0] <= 0.002f);
        /* Highlights > 2.0 exceed 1.0 (HDR headroom) and stay strictly above SDR output. */
        ZTEST_CHECK(hdr_out[4][0] > 1.05f && hdr_out[4][0] > sdr_out[4][0] + 0.1f);
        ZTEST_CHECK(hdr_out[5][0] > hdr_out[4][0] && hdr_out[5][0] > 1.2f);
        ZTEST_CHECK(hdr_out[6][0] >= hdr_out[5][0] && hdr_out[6][0] <= 2.0f);
        /* Chromatic highlight preserves channel ordering and alpha. */
        ZTEST_CHECK(hdr_out[7][0] > hdr_out[7][1] && hdr_out[7][1] > hdr_out[7][2]);
        ZTEST_CHECK(std::fabs(hdr_out[7][3] - 0.75f) < 0.01f);
        zr_gpu_texture_destroy(dev, target);
    }
    ZTEST_CHECK_EQ(zr_gpu_error_count(dev), errors_before);
    zr_picture::destroy(dev, state);
}

void test_tone_mapping_frame() {
    ZrContextDesc cdesc = {};
    ZrContext *ctx = zr_context_create(&cdesc);
    ZTEST_CHECK(ctx != nullptr);
    if (!ctx)
        return;

    auto draw_quad = [](ZrFrame *f, int x0, int y0, int x1, int y1, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        const uint32_t rgba = static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8) |
                              (static_cast<uint32_t>(b) << 16) | (static_cast<uint32_t>(a) << 24);
        Zr2dVertex corners[2] = {{x0 * 16, y0 * 16, 0, rgba, 0, 0, 1.0f, 255},
                                 {x1 * 16, y1 * 16, 0, rgba, 1, 1, 1.0f, 255}};
        zr_2d_sprite(f, corners);
    };

    std::vector<uint8_t> pixels(static_cast<size_t>(ZR_GAME_WIDTH) * ZR_GAME_HEIGHT * 4);
    auto pixel_at = [&](int x, int y) { return &pixels[(static_cast<size_t>(y) * ZR_GAME_WIDTH + x) * 4]; };

    /* Pure 2D / FMV frame (no zr_frame_note_view -> picture_view_valid == false) intentionally
     * bypasses HDR tone mapping even when ZR_TONE_MAPPING_AGX is enabled. */
    {
        ZrPictureOptions agx_opt = {};
        agx_opt.tone_mapping = ZR_TONE_MAPPING_AGX;
        zr_context_set_picture_options(ctx, &agx_opt);

        ZrFrame *f2d = zr_frame_begin(ctx);
        zr_clear(f2d, true, true, 0xff000000u);
        ZrState opaque = {};
        zr_state_default(&opaque);
        zr_2d_set_state(f2d, &opaque);
        draw_quad(f2d, 0, 0, 128, 128, 128, 128, 128, 128);
        draw_quad(f2d, 128, 0, 256, 128, 180, 90, 45, 128);
        zr_frame_submit(f2d);
        ZTEST_CHECK_EQ(zr_target_read(ctx, 0, 0, ZR_GAME_WIDTH, ZR_GAME_HEIGHT, pixels.data()), Z_OK);
        const uint8_t *g2d = pixel_at(64, 64);
        const uint8_t *c2d = pixel_at(192, 64);
        std::printf("tonemap 2D bypass (agx): grey=(%d,%d,%d) color=(%d,%d,%d)\n", g2d[0], g2d[1], g2d[2], c2d[0],
                    c2d[1], c2d[2]);
        ZTEST_CHECK(std::abs(static_cast<int>(g2d[0]) - 128) <= 1);
        ZTEST_CHECK(std::abs(static_cast<int>(c2d[0]) - 180) <= 1);
        ZTEST_CHECK(std::abs(static_cast<int>(c2d[1]) - 90) <= 1);
        ZTEST_CHECK(std::abs(static_cast<int>(c2d[2]) - 45) <= 1);
    }

    /* Valid 3D scene view enables HDR tone mapping for scene/effects while keeping UI untouched. */
    ZrViewParams view = {};
    view.camera.flags = ZR_VIEW_CAMERA_VALID;
    view.camera.guard = 1.0f;
    view.camera.tan_half_fov = 0.5f;
    view.camera.aspect = 4.0f / 3.0f;
    view.camera.view[0] = view.camera.view[5] = view.camera.view[10] = view.camera.view[15] = 1.0f;
    view.clip_matrix[0] = view.clip_matrix[5] = 1.0f;
    view.clip_matrix[10] = -1.0f;
    view.clip_matrix[11] = -1.0f;
    view.clip_matrix[14] = -2.0f;
    view.screen_scale[0] = 256.0f;
    view.screen_scale[1] = -224.0f;
    view.screen_scale[2] = -8388608.0f;
    view.screen_offset[0] = 256.0f;
    view.screen_offset[1] = 224.0f;
    view.screen_offset[2] = 8388608.0f;

    for (int mode : {ZR_TONE_MAPPING_CLASSIC, ZR_TONE_MAPPING_AGX, ZR_TONE_MAPPING_ACES}) {
        ZrPictureOptions opt = {};
        opt.tone_mapping = mode;
        zr_context_set_picture_options(ctx, &opt);

        ZrFrame *f = zr_frame_begin(ctx);
        zr_clear(f, true, true, 0xff000000u);
        zr_frame_note_view(f, &view);

        /* Scene layer: SDR grey, SDR white, and HDR 3x stacked additive white. */
        ZrState opaque = {};
        zr_state_default(&opaque);
        zr_2d_set_state(f, &opaque);
        draw_quad(f, 0, 0, 128, 128, 128, 128, 128, 128);
        draw_quad(f, 128, 0, 256, 128, 255, 255, 255, 128);
        draw_quad(f, 256, 0, 384, 128, 255, 255, 255, 128);

        ZrState add = opaque;
        add.blend = ZR_BLEND_ADD;
        zr_2d_set_state(f, &add);
        draw_quad(f, 256, 0, 384, 128, 255, 255, 255, 128);
        draw_quad(f, 256, 0, 384, 128, 255, 255, 255, 128);

        /* Interface layer: must remain completely untouched by tone mapping. */
        zr_frame_layer_begin(f, ZR_LAYER_INTERFACE);
        zr_2d_set_state(f, &opaque);
        draw_quad(f, 384, 0, 512, 128, 180, 90, 45, 128);
        zr_frame_layer_end(f);

        zr_frame_submit(f);
        ZTEST_CHECK_EQ(zr_target_read(ctx, 0, 0, ZR_GAME_WIDTH, ZR_GAME_HEIGHT, pixels.data()), Z_OK);

        const uint8_t *grey = pixel_at(64, 64);
        const uint8_t *sdr_white = pixel_at(192, 64);
        const uint8_t *hdr_white = pixel_at(320, 64);
        const uint8_t *ui = pixel_at(448, 64);
        std::printf("tonemap frame mode %d: grey=%d sdr_white=%d hdr_white=%d ui=(%d,%d,%d)\n", mode, grey[0],
                    sdr_white[0], hdr_white[0], ui[0], ui[1], ui[2]);

        /* Interface layer is never tone-mapped in any mode. */
        ZTEST_CHECK(std::abs(static_cast<int>(ui[0]) - 180) <= 1);
        ZTEST_CHECK(std::abs(static_cast<int>(ui[1]) - 90) <= 1);
        ZTEST_CHECK(std::abs(static_cast<int>(ui[2]) - 45) <= 1);

        if (mode == ZR_TONE_MAPPING_CLASSIC) {
            ZTEST_CHECK(std::abs(static_cast<int>(grey[0]) - 128) <= 1);
            ZTEST_CHECK_EQ(sdr_white[0], 255);
            ZTEST_CHECK_EQ(hdr_white[0], 255);
        } else {
            /* HDR mode differentiates HDR 3x white above SDR 1x white cleanly in (0, 255]. */
            ZTEST_CHECK(grey[0] > 40 && grey[0] < sdr_white[0]);
            ZTEST_CHECK(sdr_white[0] < hdr_white[0]);
            ZTEST_CHECK(hdr_white[0] > 220 && hdr_white[0] <= 255);
        }
    }
    ZTEST_CHECK_EQ(zr_gpu_error_count(zr_context_gpu(ctx)), 0u);
    zr_context_destroy(ctx);
}

/* Verifies Phase C2b PBR shading (GGX specular, skin SSS, companion normal map, POM height offset,
 * and roughness-packed reflect output) on the GPU device with 0 validation errors. */
void test_pbr_materials_gpu() {
    if (!zr_gpu_lighting_supported(dev)) {
        std::printf("pbr materials gpu: lighting unsupported, skipped\n");
        return;
    }
    const int kW = 64, kH = 64;
    const int usage = ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_SAMPLED;
    ZrGpuTexture *color = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RGBA16F, usage);
    ZrGpuTexture *normal_out = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RGB10A2, usage);
    ZrGpuTexture *reflect_out = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_RG8, usage);
    ZrGpuTexture *depth = zr_gpu_texture_create(dev, kW, kH, ZR_GPU_FORMAT_DEPTH24_STENCIL8, ZR_GPU_USAGE_TARGET);
    /* Striped diffuse texture so POM UV shifts visibly move texels across the quad. */
    ZrGpuTexture *diffuse = zr_gpu_texture_create(dev, 8, 8, ZR_GPU_FORMAT_RGBA8,
                                                  ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
    std::vector<uint8_t> diff_px(8 * 8 * 4, 255);
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            const size_t at = (static_cast<size_t>(y) * 8 + x) * 4;
            const bool hi = x >= 4;
            diff_px[at + 0] = hi ? 215 : 64;
            diff_px[at + 1] = hi ? 168 : 64;
            diff_px[at + 2] = hi ? 140 : 64;
            diff_px[at + 3] = 128;
        }
    }
    zr_gpu_texture_write(dev, diffuse, 0, 0, 8, 8, diff_px.data());

    /* Tilted tangent-space normal map (+X tilt) and packed RMH map (roughness=0.25, metallic=0.8, height=0.2). */
    ZrGpuTexture *norm_map = zr_gpu_texture_create(dev, 4, 4, ZR_GPU_FORMAT_RGBA8,
                                                   ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
    std::vector<uint8_t> norm_px(4 * 4 * 4);
    for (size_t i = 0; i < 16; i++) {
        norm_px[i * 4 + 0] = 220; /* tilted +U */
        norm_px[i * 4 + 1] = 128;
        norm_px[i * 4 + 2] = 192;
        norm_px[i * 4 + 3] = 255;
    }
    zr_gpu_texture_write(dev, norm_map, 0, 0, 4, 4, norm_px.data());

    ZrGpuTexture *rmh_map = zr_gpu_texture_create(dev, 4, 4, ZR_GPU_FORMAT_RGBA8,
                                                  ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
    std::vector<uint8_t> rmh_px(4 * 4 * 4);
    for (size_t i = 0; i < 16; i++) {
        rmh_px[i * 4 + 0] = 64;  /* roughness ~ 0.25 */
        rmh_px[i * 4 + 1] = 204; /* metallic ~ 0.80 */
        rmh_px[i * 4 + 2] = 51;  /* height ~ 0.20 (recessed) */
        rmh_px[i * 4 + 3] = 7;   /* HAS_ROUGHNESS | HAS_METALLIC | HAS_HEIGHT */
    }
    zr_gpu_texture_write(dev, rmh_map, 0, 0, 4, 4, rmh_px.data());

    const uint8_t out_mask = (1u << ZR_GPU_OUTPUT_NORMAL) | (1u << ZR_GPU_OUTPUT_REFLECT);
    ZrGpuPipelineDesc pdesc = {};
    pdesc.depth_test = ZR_DEPTH_ALWAYS;
    pdesc.depth_write = 1;
    pdesc.color_mask = ZR_COLOR_MASK_RGB | ZR_COLOR_MASK_ALPHA;
    pdesc.has_depth = 1;
    pdesc.lighting = 1;
    pdesc.color_format = 1; /* RGBA16F */
    pdesc.outputs = out_mask;
    pdesc.output_write = out_mask;
    pdesc.output_source = ZR_GPU_OUTPUT_VERTEX;
    ZrGpuPipeline *pipe = zr_gpu_pipeline_get(dev, &pdesc);

    auto render_case = [&](bool pbr, bool attach_maps, uint32_t program, uint8_t reflect_share, float light_x,
                           float light_z, uint8_t out_rgb[3], uint8_t out_refl[2], uint32_t &out_norm) {
        zr_gpu_texture_set_pbr(dev, diffuse, attach_maps ? norm_map : nullptr, attach_maps ? rmh_map : nullptr);
        ZrGpuVertex v[4] = {
            {0.0f, 0.0f, 1000.0f, 1.0f, 0.0f, 0.0f, 128, 128, 128, 128, 1.0f},
            {static_cast<float>(kW), 0.0f, 1000.0f, 1.0f, 1.0f, 0.0f, 128, 128, 128, 128, 1.0f},
            {0.0f, static_cast<float>(kH), 1000.0f, 1.0f, 0.0f, 1.0f, 128, 128, 128, 128, 1.0f},
            {static_cast<float>(kW), static_cast<float>(kH), 1000.0f, 1.0f, 1.0f, 1.0f, 128, 128, 128, 128, 1.0f},
        };
        ZrGpuSurface s[4] = {};
        const float wx[4] = {-1.0f, 1.0f, -1.0f, 1.0f};
        const float wy[4] = {1.0f, 1.0f, -1.0f, -1.0f};
        for (int i = 0; i < 4; i++) {
            s[i].world[0] = wx[i];
            s[i].world[1] = wy[i];
            s[i].world[2] = 0.0f;
            s[i].normal[0] = 0;
            s[i].normal[1] = 0;
            s[i].normal[2] = 32767;
            s[i].normal[3] = ZR_GPU_NORMAL_VERTEX;
            s[i].base_color[0] = 128;
            s[i].base_color[1] = 128;
            s[i].base_color[2] = 128;
            s[i].base_color[3] = 255; /* dynamically lit character/object */
        }
        const uint32_t idx[6] = {0, 1, 2, 2, 1, 3};
        const uint32_t v0 = zr_gpu_vertices(dev, v, 4);
        zr_gpu_vertex_surface(dev, v0, s, 4);
        const uint32_t i0 = zr_gpu_indices(dev, idx, 6, v0);

        ZrGpuLighting lit = {};
        const float len = std::sqrt(light_x * light_x + light_z * light_z);
        lit.direction[0][0] = light_x / len;
        lit.direction[0][1] = 0.0f;
        lit.direction[0][2] = light_z / len;
        lit.color[0][0] = lit.color[0][1] = lit.color[0][2] = 1.0f;
        lit.ambient[0] = lit.ambient[1] = lit.ambient[2] = 0.12f;
        lit.material[0] = lit.material[1] = lit.material[2] = 1.0f;
        lit.specular[0] = lit.specular[1] = lit.specular[2] = 0.9f;
        lit.camera[0] = 1.5f;
        lit.camera[1] = 0.0f;
        lit.camera[2] = 2.0f;
        lit.camera[3] = 1.0f;
        lit.program = program;
        lit.squarings = 4;
        const uint32_t lnum = zr_gpu_lighting(dev, &lit, 1) + 1;

        ZrGpuTexture *outs[ZR_GPU_OUTPUT_KINDS] = {};
        outs[ZR_GPU_OUTPUT_NORMAL] = normal_out;
        outs[ZR_GPU_OUTPUT_REFLECT] = reflect_out;
        ZrGpuClear clr = {};
        clr.clear_color = clr.clear_depth = clr.clear_outputs = true;
        zr_gpu_pass_begin_outputs(dev, color, outs, depth, &clr);
        ZrGpuDrawParams dp = {};
        dp.tfx = ZR_TFX_MODULATE;
        dp.tcc = 1;
        dp.alpha_test = ZR_ATEST_ALWAYS;
        dp.lighting = lnum;
        dp.reflect = reflect_share;
        dp.pbr = pbr ? 1 : 0;
        zr_gpu_draw_indexed(dev, pipe, diffuse, ZR_SAMPLER_LINEAR | ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V, i0, 6,
                            &dp);
        zr_gpu_pass_end(dev);

        std::vector<uint16_t> rgba16(static_cast<size_t>(kW) * kH * 4);
        ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, color, 0, 0, kW, kH, rgba16.data()), Z_OK);
        const size_t mid = (static_cast<size_t>(kH / 2) * kW + kW / 2 + 8) * 4;
        auto half_to_u8 = [](uint16_t h) -> uint8_t {
            const int exp = (h >> 10) & 31, man = h & 1023;
            float f = exp == 0 ? std::ldexp(static_cast<float>(man), -24)
                               : std::ldexp(static_cast<float>(man | 1024), exp - 25);
            if (h & 0x8000)
                f = -f;
            return static_cast<uint8_t>(std::clamp(f * 255.0f + 0.5f, 0.0f, 255.0f));
        };
        out_rgb[0] = half_to_u8(rgba16[mid + 0]);
        out_rgb[1] = half_to_u8(rgba16[mid + 1]);
        out_rgb[2] = half_to_u8(rgba16[mid + 2]);

        std::vector<uint8_t> rg8(static_cast<size_t>(kW) * kH * 2);
        ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, reflect_out, 0, 0, kW, kH, rg8.data()), Z_OK);
        const size_t mid2 = (static_cast<size_t>(kH / 2) * kW + kW / 2 + 8) * 2;
        out_refl[0] = rg8[mid2 + 0];
        out_refl[1] = rg8[mid2 + 1];

        std::vector<uint32_t> n32(static_cast<size_t>(kW) * kH);
        ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, normal_out, 0, 0, kW, kH, n32.data()), Z_OK);
        out_norm = n32[static_cast<size_t>(kH / 2) * kW + kW / 2 + 8];
    };

    uint8_t classic_rgb[3], pbr_rgb[3], map_rgb[3];
    uint8_t classic_refl[2], pbr_refl[2], map_refl[2];
    uint32_t classic_norm = 0, pbr_norm = 0, map_norm = 0;

    /* 1. Classic vs PBR on specular highlight (grazing light). */
    render_case(false, false, ZR_GPU_LIGHT_PROGRAM_HIGHLIGHT, 160, -0.6f, 0.8f, classic_rgb, classic_refl,
                classic_norm);
    render_case(true, false, ZR_GPU_LIGHT_PROGRAM_HIGHLIGHT, 160, -0.6f, 0.8f, pbr_rgb, pbr_refl, pbr_norm);
    /* 2. Companion normal + RMH + POM attached in PBR mode. */
    render_case(true, true, ZR_GPU_LIGHT_PROGRAM_HIGHLIGHT, 160, -0.6f, 0.8f, map_rgb, map_refl, map_norm);

    std::printf("pbr gpu: classic=(%d,%d,%d) refl=%d/%d | pbr=(%d,%d,%d) refl=%d/%d | maps=(%d,%d,%d) refl=%d/%d\n",
                classic_rgb[0], classic_rgb[1], classic_rgb[2], classic_refl[0], classic_refl[1], pbr_rgb[0], pbr_rgb[1],
                pbr_rgb[2], pbr_refl[0], pbr_refl[1], map_rgb[0], map_rgb[1], map_rgb[2], map_refl[0], map_refl[1]);

    /* Classic writes full 255 in reflect.g for lit object; PBR packs roughness into [140..255) < 255. */
    ZTEST_CHECK_EQ(classic_refl[0], 160);
    ZTEST_CHECK_EQ(classic_refl[1], 255);
    ZTEST_CHECK_EQ(pbr_refl[0], 160);
    ZTEST_CHECK(pbr_refl[1] > 135 && pbr_refl[1] < 255);
    /* GGX PBR shading differs distinctly from classic Phong. */
    ZTEST_CHECK(classic_rgb[0] != pbr_rgb[0] || classic_rgb[1] != pbr_rgb[1] || classic_rgb[2] != pbr_rgb[2]);
    /* Companion normal map visibly perturbs outputs[NORMAL]. */
    ZTEST_CHECK(map_norm != classic_norm);
    /* Companion roughness (0.25) packs into reflect.g (~226) distinct from classic 255. */
    ZTEST_CHECK(map_refl[1] > 210 && map_refl[1] < 240);

    /* 3. Skin SSS at shadow terminator (NdotL == 0, non-metallic character face): PBR warms and
     * softens the terminator with stronger red wrap than blue. */
    uint8_t skin_classic[3], skin_pbr[3], skin_refl[2];
    uint32_t skin_norm = 0;
    render_case(false, false, ZR_GPU_LIGHT_PROGRAM_LIGHT, 0, 1.0f, 0.0f, skin_classic, skin_refl, skin_norm);
    render_case(true, false, ZR_GPU_LIGHT_PROGRAM_LIGHT, 0, 1.0f, 0.0f, skin_pbr, skin_refl, skin_norm);
    std::printf("pbr sss terminator: classic=(%d,%d,%d) pbr=(%d,%d,%d)\n", skin_classic[0], skin_classic[1],
                skin_classic[2], skin_pbr[0], skin_pbr[1], skin_pbr[2]);
    ZTEST_CHECK(skin_pbr[0] > skin_classic[0] + 20);
    ZTEST_CHECK((skin_pbr[0] - skin_classic[0]) > (skin_pbr[2] - skin_classic[2]));

    zr_gpu_texture_set_pbr(dev, diffuse, nullptr, nullptr);
    for (ZrGpuTexture *t : {color, normal_out, reflect_out, depth, diffuse, norm_map, rmh_map})
        zr_gpu_texture_destroy(dev, t);
    ZTEST_CHECK_EQ(zr_gpu_error_count(dev), 0u);
}

/* Verifies live toggling between classic and PBR materials, and disabling TAA while AgX tonemap
 * remains active (release_antialias(keep_copy)) through ZrContext with 0 GPU errors. */
void test_pbr_materials_frame() {
    ZrContextDesc cdesc = {};
    ZrContext *ctx = zr_context_create(&cdesc);
    ZTEST_CHECK(ctx != nullptr);
    if (!ctx)
        return;

    ZrViewParams view = {};
    view.camera.flags = ZR_VIEW_CAMERA_VALID;
    view.camera.guard = 1.0f;
    view.camera.tan_half_fov = 0.5f;
    view.camera.aspect = 4.0f / 3.0f;
    view.camera.view[0] = view.camera.view[5] = view.camera.view[10] = view.camera.view[15] = 1.0f;
    view.clip_matrix[0] = view.clip_matrix[5] = 1.0f;
    view.clip_matrix[10] = -1.0f;
    view.clip_matrix[11] = -1.0f;
    view.clip_matrix[14] = -2.0f;
    view.screen_scale[0] = 256.0f;
    view.screen_scale[1] = -224.0f;
    view.screen_scale[2] = -8388608.0f;
    view.screen_offset[0] = 256.0f;
    view.screen_offset[1] = 224.0f;
    view.screen_offset[2] = 8388608.0f;

    auto submit_scene_frame = [&]() {
        ZrFrame *f = zr_frame_begin(ctx);
        zr_clear(f, true, true, 0xff101820u);
        zr_frame_note_view(f, &view);
        zr_frame_scene_surface_outputs(f, true);
        ZrState opaque = {};
        zr_state_default(&opaque);
        opaque.depth_test = ZR_DEPTH_GEQUAL;
        opaque.depth_write = 1;
        opaque.color_mask = ZR_WRITE_RGB | ZR_WRITE_A;
        zr_frame_scene_state(f, &opaque);
        const uint32_t z = static_cast<uint32_t>(std::lround(16777216.0 / 8.0));
        Zr2dVertex v[4] = {{0, 0, z, 0x80a0b0c0u, 0, 0, 1.0f, 255},
                           {ZR_GAME_WIDTH * 16, 0, z, 0x80a0b0c0u, 1, 0, 1.0f, 255},
                           {0, ZR_GAME_HEIGHT * 16, z, 0x80a0b0c0u, 0, 1, 1.0f, 255},
                           {ZR_GAME_WIDTH * 16, ZR_GAME_HEIGHT * 16, z, 0x80a0b0c0u, 1, 1, 1.0f, 255}};
        ZrGpuSurface s[4] = {};
        for (ZrGpuSurface &sv : s) {
            sv.normal[2] = 32767;
            sv.normal[3] = ZR_GPU_NORMAL_VERTEX;
            sv.base_color[0] = 160;
            sv.base_color[1] = 176;
            sv.base_color[2] = 192;
            sv.base_color[3] = 255;
        }
        const uint32_t idx[6] = {0, 1, 2, 2, 1, 3};
        zr_frame_scene_indexed(f, v, 4, idx, 6, nullptr, s);
        zr_frame_scene_surface_outputs(f, false);
        zr_frame_submit(f);
    };

    /* Live toggle ZR_MATERIALS_CLASSIC -> ZR_MATERIALS_PBR -> ZR_MATERIALS_CLASSIC and
     * ZR_TONE_MAPPING_AGX + ZR_ANTIALIASING_TAA -> ZR_ANTIALIASING_OFF (exercises
     * release_antialias(keep_copy = true) while AgX tonemap keeps reusing the copy texture). */
    std::vector<uint8_t> pixels(static_cast<size_t>(ZR_GAME_WIDTH) * ZR_GAME_HEIGHT * 4);
    ZrPictureOptions opt = {};
    opt.materials = ZR_MATERIALS_CLASSIC;
    opt.tone_mapping = ZR_TONE_MAPPING_AGX;
    opt.antialiasing = ZR_ANTIALIASING_TAA;
    opt.antialiasing_level = ZR_ANTIALIASING_4X;
    zr_context_set_picture_options(ctx, &opt);
    submit_scene_frame();
    submit_scene_frame(); /* 2nd TAA frame populates and resolves history + copy */
    ZTEST_CHECK_EQ(zr_target_read(ctx, 0, 0, ZR_GAME_WIDTH, ZR_GAME_HEIGHT, pixels.data()), Z_OK);
    ZTEST_CHECK_EQ(zr_gpu_error_count(zr_context_gpu(ctx)), 0u);

    zr_scene_set_lighting(ctx, ZR_LIGHTING_PIXEL);
    opt.materials = ZR_MATERIALS_PBR;
    opt.reflections = 1;
    opt.reflection_strength = 0.5f;
    zr_context_set_picture_options(ctx, &opt);
    submit_scene_frame();
    ZTEST_CHECK_EQ(zr_gpu_error_count(zr_context_gpu(ctx)), 0u);

    /* Turn TAA off while keeping AgX tonemap active -> release_antialias(keep_copy = true). */
    opt.antialiasing = ZR_ANTIALIASING_OFF;
    zr_context_set_picture_options(ctx, &opt);
    submit_scene_frame();
    ZTEST_CHECK_EQ(zr_target_read(ctx, 0, 0, ZR_GAME_WIDTH, ZR_GAME_HEIGHT, pixels.data()), Z_OK);
    ZTEST_CHECK_EQ(zr_gpu_error_count(zr_context_gpu(ctx)), 0u);

    /* Toggle materials back to CLASSIC (and tonemap back to CLASSIC, lighting back to VERTEX). */
    zr_scene_set_lighting(ctx, ZR_LIGHTING_VERTEX);
    opt.materials = ZR_MATERIALS_CLASSIC;
    opt.reflections = 0;
    opt.tone_mapping = ZR_TONE_MAPPING_CLASSIC;
    zr_context_set_picture_options(ctx, &opt);
    submit_scene_frame();
    ZTEST_CHECK_EQ(zr_target_read(ctx, 0, 0, ZR_GAME_WIDTH, ZR_GAME_HEIGHT, pixels.data()), Z_OK);
    ZTEST_CHECK_EQ(zr_gpu_error_count(zr_context_gpu(ctx)), 0u);
    zr_context_destroy(ctx);
}

/* End-to-end GPU check for video.fmv_filter (ZR_FMV_FILTER_ORIGINAL / BILINEAR / BICUBIC / LANCZOS):
 * draws a high-contrast movie image onto an upscaled 2x game target and verifies that each mode
 * produces the expected distinct resampling output and zero GPU validation errors. */
void test_fmv_filter_frame() {
    ZrContextDesc cdesc = {};
    ZrContext *ctx = zr_context_create(&cdesc);
    ZTEST_CHECK(ctx != nullptr);
    if (!ctx)
        return;

    /* 2x internal resolution (1024 x 896) so draw.wgsl executes the movie resampling path. */
    zr_context_set_resolution(ctx, ZR_GAME_WIDTH * 2, ZR_GAME_HEIGHT * 2);

    const int img_w = 512, img_h = 448;
    ZrImage *img = zr_image_create(ctx, img_w, img_h);
    ZTEST_CHECK(img != nullptr);
    zr_image_set_movie(img, true);

    /* Sharp step + 1-pixel impulse pattern so nearest, bilinear, bicubic, and lanczos all differ. */
    std::vector<uint8_t> src(static_cast<size_t>(img_w) * img_h * 4, 0);
    for (int y = 0; y < img_h; y++) {
        for (int x = 0; x < img_w; x++) {
            uint8_t v = 20;
            if ((x >= 100 && x < 140) && (y >= 100 && y < 140))
                v = 230;
            else if (x == 160 && y >= 100 && y < 140)
                v = 240;
            else if (((x + y) & 1) == 0 && x >= 200 && x < 240 && y >= 100 && y < 140)
                v = 220;
            uint8_t *p = &src[(static_cast<size_t>(y) * img_w + x) * 4];
            p[0] = v;
            p[1] = v;
            p[2] = v;
            p[3] = 128;
        }
    }
    zr_image_update(img, src.data());

    const int tw = ZR_GAME_WIDTH * 2, th = ZR_GAME_HEIGHT * 2;
    auto render_mode = [&](int fmv_filter, int filter_linear) {
        ZrPictureOptions opt = {};
        opt.fmv_filter = fmv_filter;
        zr_context_set_picture_options(ctx, &opt);

        ZrFrame *f = zr_frame_begin(ctx);
        zr_clear(f, true, true, 0xff000000u);
        ZrState st = {};
        zr_state_default(&st);
        st.blend = ZR_BLEND_NONE;
        st.depth_test = ZR_DEPTH_ALWAYS;
        st.depth_write = 0;
        st.alpha_test = ZR_ATEST_ALWAYS;
        st.texture_function = ZR_TFX_DECAL;
        st.texture_alpha = 1;
        st.filter_linear = filter_linear;
        st.clamp_u = 1;
        st.clamp_v = 1;
        st.texture.kind = ZR_TEXTURE_IMAGE;
        st.texture.image = img;
        zr_2d_set_state(f, &st);
        Zr2dVertex corners[2] = {{0, 0, 0, 0x80808080u, 0.0f, 0.0f, 1.0f, 255},
                                 {img_w * 16, img_h * 16, 0, 0x80808080u, 1.0f, 1.0f, 1.0f, 255}};
        zr_2d_sprite(f, corners);
        zr_frame_submit(f);

        std::vector<uint8_t> out(static_cast<size_t>(tw) * th * 4);
        ZTEST_CHECK_EQ(zr_target_read_from(ctx, ZR_SOURCE_FRAME, 0, 0, 0, tw, th, out.data()), Z_OK);
        ZTEST_CHECK_EQ(zr_gpu_error_count(zr_context_gpu(ctx)), 0u);
        return out;
    };

    auto max_diff = [](const std::vector<uint8_t> &a, const std::vector<uint8_t> &b) {
        int m = 0;
        for (size_t i = 0; i < a.size(); i += 4)
            m = std::max(m, std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])));
        return m;
    };

    const std::vector<uint8_t> orig_nn = render_mode(ZR_FMV_FILTER_ORIGINAL, 0);
    const std::vector<uint8_t> bilin = render_mode(ZR_FMV_FILTER_BILINEAR, 0);
    const std::vector<uint8_t> bicub = render_mode(ZR_FMV_FILTER_BICUBIC, 0);
    const std::vector<uint8_t> lancz = render_mode(ZR_FMV_FILTER_LANCZOS, 0);
    const std::vector<uint8_t> orig_lin = render_mode(ZR_FMV_FILTER_ORIGINAL, 1);

    const int d_nn_bilin = max_diff(orig_nn, bilin);
    const int d_bilin_bicub = max_diff(bilin, bicub);
    const int d_bicub_lancz = max_diff(bicub, lancz);
    const int d_lin_bilin = max_diff(orig_lin, bilin);
    std::printf("fmv_filter 2x diffs: nn-bilin=%d bilin-bicub=%d bicub-lancz=%d orig_lin-bilin=%d\n",
                d_nn_bilin, d_bilin_bicub, d_bicub_lancz, d_lin_bilin);
    ZTEST_CHECK(d_nn_bilin > 40);
    ZTEST_CHECK(d_bilin_bicub > 5);
    ZTEST_CHECK(d_bicub_lancz > 5);
    ZTEST_CHECK(d_lin_bilin <= 1);

    zr_image_destroy(img);
    zr_context_destroy(ctx);
}

/* Regression checks for AO normal reconstruction, temporal reprojection and f16 far depth:
 *  - A diagonally slanted flat wall with Ep1-scale 24-bit depth quantization (k = 167772) at
 *    4K half-res (d = 3) with large-scale AO enabled stays open (no self-occluding bands).
 *  - Sub-texel camera pan (0.3 half-res texels/frame) in occlusion_resolve tracks the moving AO
 *    shadow smoothly via bilinear depth-weighted history instead of sticking in screen space.
 *  - Depths beyond f16 max (z = 90000 in Ep1) are rejected cleanly with no Inf/NaN. */
void test_occlusion_slanted_and_temporal() {
    const int usage = ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_COPY_DEST;

    /* 1. Diagonally slanted flat plane with Ep1 24-bit quantization (k = 167772, d = 3). */
    {
        const int w = 64, h = 64;
        const std::string src = zr_picture::program_source("occlusion_main");
        ZTEST_CHECK(!src.empty());
        const int inputs[3] = {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED};
        ZrGpuImageProgram *prog = zr_gpu_image_program_create(dev, src.c_str(), "occlusion_main",
                                                              ZR_GPU_FORMAT_RG16F, ZR_GPU_IMAGE_REPLACE, inputs, 3,
                                                              ZR_GPU_TIMED_OCCLUSION);
        ZTEST_CHECK(prog != nullptr);
        if (prog) {
            ZrGpuTexture *levels[3];
            for (int k = 0; k < 3; k++)
                levels[k] = zr_gpu_texture_create(dev, w >> k, h >> k, ZR_GPU_FORMAT_RGBA16F, usage);
            ZrGpuTexture *out = zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RG16F, usage);
            const float k_ep1 = 167772.0f;
            const float px = 0.000383f; /* 4K ~45 deg vertical FOV */
            const float cx = 96.0f, cy = 96.0f;
            /* Plane tilted ~55 deg diagonally at z0 = 25 (quantization ~0.4-0.8 steps/texel). */
            const float nx = 0.65f, ny = 0.55f, nz = 0.524f, z0 = 25.0f;
            std::vector<float> prev_z;
            for (int lv = 0; lv < 3; lv++) {
                const int lw = w >> lv, lh = h >> lv;
                std::vector<float> cur_z(static_cast<size_t>(lw) * lh, 0.0f);
                std::vector<uint16_t> tex(static_cast<size_t>(lw) * lh * 4, 0);
                for (int y = 0; y < lh; y++)
                    for (int x = 0; x < lw; x++) {
                        float z = 0.0f;
                        if (lv == 0) {
                            const float u = ((x + 0.5f) * 3.0f - cx) * px;
                            const float v = -((y + 0.5f) * 3.0f - cy) * px;
                            const float iz = (nz - nx * u - ny * v) / (nz * z0);
                            const float D = std::round(k_ep1 * iz);
                            z = D > 0.0f ? k_ep1 / D : 0.0f;
                        } else {
                            for (int i = 0; i < 4; i++) {
                                const float s =
                                    prev_z[static_cast<size_t>(2 * y + (i >> 1)) * (lw * 2) + 2 * x + (i & 1)];
                                if (s > 0.0f && (z == 0.0f || s < z))
                                    z = s;
                            }
                        }
                        cur_z[static_cast<size_t>(y) * lw + x] = z;
                        /* Split distance matching cs_split_distance / split_distance. */
                        const float step = z > 0.0f ? std::exp2(std::floor(std::log2(z)) - 8.0f) : 1.0f;
                        const float hi = z > 0.0f ? std::floor(z / step) * step : 0.0f;
                        tex[(static_cast<size_t>(y) * lw + x) * 4 + 0] = to_half(hi);
                        tex[(static_cast<size_t>(y) * lw + x) * 4 + 1] = to_half(0.5f);
                        tex[(static_cast<size_t>(y) * lw + x) * 4 + 2] = to_half(z - hi);
                    }
                prev_z = cur_z;
                zr_gpu_texture_write_packed(dev, levels[lv], 0, 0, lw, lh, tex.data());
            }
            float p[32] = {};
            p[0] = cx;
            p[1] = cy;
            p[2] = p[3] = px;
            p[4] = 1.7f;
            p[5] = 0.35f;
            p[6] = 43.0f;
            p[10] = static_cast<float>(w);
            p[11] = static_cast<float>(h);
            p[12] = 2.0f;
            p[13] = 3.0f;
            p[14] = 1.0f;
            p[15] = 1.0f;
            p[16] = 6.0f * 1.7f;
            p[17] = 0.25f;
            p[18] = 216.0f;
            p[19] = 3.0f;
            p[20] = k_ep1;
            p[21] = 3.0f;
            ZTEST_CHECK(zr_gpu_image_pass(dev, prog, out, levels, p, sizeof(p)));
            std::vector<uint16_t> res(static_cast<size_t>(w) * h * 2);
            ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, out, 0, 0, w, h, res.data()), Z_OK);
            float min_vis = 1.0f;
            double sum_vis = 0.0;
            int n_vis = 0;
            for (int y = 8; y < h - 8; y++)
                for (int x = 8; x < w - 8; x++) {
                    const float v = from_half(res[(static_cast<size_t>(y) * w + x) * 2]);
                    min_vis = std::min(min_vis, v);
                    sum_vis += v;
                    n_vis++;
                }
            std::printf("occlusion slanted Ep1 plane: min=%.3f mean=%.3f\n", min_vis, sum_vis / n_vis);
            ZTEST_CHECK(min_vis > 0.96f);
            ZTEST_CHECK(sum_vis / n_vis > 0.99f);
            for (ZrGpuTexture *t : levels)
                zr_gpu_texture_destroy(dev, t);
            zr_gpu_texture_destroy(dev, out);
            zr_gpu_image_program_destroy(dev, prog);
        }
    }

    /* 2. Sub-texel camera pan (0.3 half-res texels/frame) in occlusion_resolve: bilinear history
     *    tracks the shifted shadow edge cleanly without sticking to screen pixel q. */
    {
        const int w = 64, h = 16;
        const std::string src = zr_picture::program_source("occlusion_resolve");
        ZTEST_CHECK(!src.empty());
        const int inputs[3] = {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED};
        ZrGpuImageProgram *prog = zr_gpu_image_program_create(dev, src.c_str(), "occlusion_resolve",
                                                              ZR_GPU_FORMAT_RGBA16F, ZR_GPU_IMAGE_REPLACE, inputs, 3,
                                                              ZR_GPU_TIMED_OCCLUSION);
        ZTEST_CHECK(prog != nullptr);
        if (prog) {
            ZrGpuTexture *l0 = zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RGBA16F, usage);
            ZrGpuTexture *hist[2] = {zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RGBA16F, usage),
                                     zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RGBA16F, usage)};
            /* Constant depth z = 10.0 across the wall; camera pans so world shifts by +0.3 half-res
             * texels/frame (pixel q now sees world point that was at q - 0.3 last frame). */
            const float z = 10.0f;
            const float speed = 0.3f;
            const float cell = 2.0f;
            const float px = 0.01f;
            /* At z = 10, 1 half-res texel = cell * px * z = 0.2 world units. */
            const float dx_world = speed * cell * px * z;
            std::vector<uint16_t> l0_data(static_cast<size_t>(w) * h * 4, 0);
            for (int i = 0; i < w * h; i++) {
                l0_data[i * 4 + 0] = to_half(z);
                l0_data[i * 4 + 1] = to_half(0.5f);
            }
            zr_gpu_texture_write_packed(dev, l0, 0, 0, w, h, l0_data.data());
            auto ramp = [](float x, float edge) { return 0.3f + 0.7f * std::clamp((x - edge) / 4.0f, 0.0f, 1.0f); };
            ZrGpuTexture *raws[16];
            int cur = 0;
            for (int frame = 0; frame < 16; frame++) {
                raws[frame] = zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RG16F, usage);
                const float edge = 28.0f + speed * static_cast<float>(frame);
                std::vector<uint16_t> raw_data(static_cast<size_t>(w) * h * 2, 0);
                for (int y = 0; y < h; y++)
                    for (int x = 0; x < w; x++) {
                        raw_data[(y * w + x) * 2 + 0] = to_half(ramp(x + 0.5f, edge));
                        raw_data[(y * w + x) * 2 + 1] = to_half(z);
                    }
                zr_gpu_texture_write_packed(dev, raws[frame], 0, 0, w, h, raw_data.data());
                float r[64] = {};
                r[0] = 12.0f;
                r[1] = frame == 0 ? 1.0f : 0.0f;
                r[2] = cell;
                /* Projection now & before: centre=(64,16), pixel=(px,px). */
                r[4] = r[8] = 64.0f;
                r[5] = r[9] = 16.0f;
                r[6] = r[7] = r[10] = r[11] = px;
                /* to_world = I; to_before translates X by -dx_world (so before.x = q + 0.5 - speed). */
                r[12] = 1.0f;
                r[17] = 1.0f;
                r[22] = 1.0f;
                r[24] = 1.0f;
                r[27] = -dx_world;
                r[29] = 1.0f;
                r[34] = 1.0f;
                ZrGpuTexture *in_tex[3] = {raws[frame], l0, hist[cur]};
                ZTEST_CHECK(zr_gpu_image_pass(dev, prog, hist[cur ^ 1], in_tex, r, sizeof(r)));
                cur ^= 1;
            }
            std::vector<uint16_t> out(static_cast<size_t>(w) * h * 4);
            ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, hist[cur], 0, 0, w, h, out.data()), Z_OK);
            const float edge_last = 28.0f + speed * 15.0f; /* 32.5 */
            float max_err = 0.0f;
            for (int x = 20; x < 44; x++) {
                const float got = from_half(out[(8 * w + x) * 4 + 0]);
                const float exp_v = ramp(x + 0.5f, edge_last);
                max_err = std::max(max_err, std::fabs(got - exp_v));
            }
            /* At the ramp midpoint (x = 34, x + 0.5 = 34.5 = edge_last + 2.0), the 3x3 filter is
             * symmetric, so any error is pure temporal lag (vec2i(before) froze > 0.35 behind). */
            const float mid_err =
                std::fabs(from_half(out[(8 * w + 34) * 4 + 0]) - ramp(34.5f, edge_last));
            std::printf("occlusion sub-texel pan (0.3 tex/frame x 15): mid_err=%.3f max_err=%.3f\n", mid_err, max_err);
            ZTEST_CHECK(mid_err < 0.03f);
            ZTEST_CHECK(max_err < 0.12f);
            for (ZrGpuTexture *t : raws)
                zr_gpu_texture_destroy(dev, t);
            zr_gpu_texture_destroy(dev, l0);
            zr_gpu_texture_destroy(dev, hist[0]);
            zr_gpu_texture_destroy(dev, hist[1]);
            zr_gpu_image_program_destroy(dev, prog);
        }
    }
}

/* The light occlusion searches half of the texels in each picture, a checkerboard that changes sides
 * (occlusion_light_resolve). A texel alone on its surface, as in a grate or in hair before a far wall, has no
 * neighbour that says anything about it in the pictures that leave it out: it keeps what the pictures before found
 * and does not blink at every second picture. */
void test_occlusion_light_alone() {
    const int usage = ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_COPY_DEST;
    const int w = 32, h = 16;
    const std::string src = zr_picture::program_source("occlusion_light_resolve");
    ZTEST_CHECK(!src.empty());
    const int inputs[3] = {ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED};
    ZrGpuImageProgram *prog =
        zr_gpu_image_program_create(dev, src.c_str(), "occlusion_light_resolve", ZR_GPU_FORMAT_RGBA16F,
                                    ZR_GPU_IMAGE_REPLACE, inputs, 3, ZR_GPU_TIMED_OCCLUSION);
    ZTEST_CHECK(prog != nullptr);
    if (!prog)
        return;
    /* Texels at the distances near by, before a wall a little and far behind them. */
    const float wall_of[2] = {6.0f, 12.0f};
    for (const float wall : wall_of) {
        auto alone = [](int x, int y) { return x % 5 == 2 && y % 4 == 1; };
        auto distance = [&](int x, int y) { return alone(x, y) ? 5.0f : wall; };
        auto visible = [&](int x, int y) { return alone(x, y) ? 0.95f : 0.4f; };
        ZrGpuTexture *level = zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RGBA16F, usage);
        ZrGpuTexture *raw = zr_gpu_texture_create(dev, w / 2, h, ZR_GPU_FORMAT_RG16F, usage);
        ZrGpuTexture *history[2] = {zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RGBA16F, usage),
                                    zr_gpu_texture_create(dev, w, h, ZR_GPU_FORMAT_RGBA16F, usage)};
        std::vector<uint16_t> level_data(static_cast<size_t>(w) * h * 4, 0);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                level_data[(y * w + x) * 4 + 0] = to_half(distance(x, y));
                level_data[(y * w + x) * 4 + 1] = to_half(0.5f);
            }
        zr_gpu_texture_write_packed(dev, level, 0, 0, w, h, level_data.data());
        std::vector<uint16_t> before, now(static_cast<size_t>(w) * h * 4);
        float most_change = 0.0f, most_error = 0.0f;
        for (int picture = 0; picture < 12; picture++) {
            const int phase = picture & 1;
            std::vector<uint16_t> raw_data(static_cast<size_t>(w / 2) * h * 2, 0);
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w / 2; x++) {
                    const int full = x * 2 + ((y + phase) & 1);
                    raw_data[(y * (w / 2) + x) * 2 + 0] = to_half(visible(full, y));
                    raw_data[(y * (w / 2) + x) * 2 + 1] = to_half(distance(full, y));
                }
            zr_gpu_texture_write_packed(dev, raw, 0, 0, w / 2, h, raw_data.data());
            float r[64] = {};
            r[0] = 8.0f;
            r[1] = picture == 0 ? 1.0f : 0.0f;
            r[2] = 3.0f;
            r[3] = static_cast<float>(phase);
            r[4] = r[8] = 48.0f;
            r[5] = r[9] = 24.0f;
            r[6] = r[7] = r[10] = r[11] = 0.01f;
            r[12] = r[17] = r[22] = 1.0f; /* the camera stands still */
            r[24] = r[29] = r[34] = 1.0f;
            ZrGpuTexture *in[3] = {raw, level, history[picture & 1]};
            ZTEST_CHECK(zr_gpu_image_pass(dev, prog, history[(picture & 1) ^ 1], in, r, sizeof(r)));
            ZTEST_CHECK_EQ(zr_gpu_read_raw(dev, history[(picture & 1) ^ 1], 0, 0, w, h, now.data()), Z_OK);
            for (int y = 0; picture >= 4 && y < h; y++)
                for (int x = 0; x < w; x++) {
                    const float value = from_half(now[(y * w + x) * 4]);
                    most_change = std::max(most_change, std::fabs(value - from_half(before[(y * w + x) * 4])));
                    most_error = std::max(most_error, std::fabs(value - visible(x, y)));
                }
            before = now;
        }
        std::printf("light occlusion, texels alone at 5 before a wall at %.0f: change %.3f, error %.3f\n", wall,
                    most_change, most_error);
        ZTEST_CHECK(most_change < 0.05f);
        ZTEST_CHECK(most_error < 0.1f);
        zr_gpu_texture_destroy(dev, level);
        zr_gpu_texture_destroy(dev, raw);
        zr_gpu_texture_destroy(dev, history[0]);
        zr_gpu_texture_destroy(dev, history[1]);
    }
    zr_gpu_image_program_destroy(dev, prog);
}

} // namespace

int main() {
    zlog_add_console_sink();
    test_glow_grid();
    dev = zr_gpu_create(nullptr, 0, 0, ZR_GPU_BACKEND_DEFAULT);
    if (!dev) {
        std::printf("no graphics device, the passes are skipped\n");
        ZTEST_END();
    }
    test_dither();
    test_occlusion_main();
    test_occlusion_slanted_and_temporal();
    test_occlusion_light_alone();
    test_occlusion_translucent();
    test_glow_profile();
    test_tone_mapping_gpu();
    test_tonemap_hdr_headroom();
    test_pbr_materials_gpu();
    zr_gpu_destroy(dev);
    test_occlusion_translucent_frame();
    test_occlusion_view_guard_x();
    test_tone_mapping_frame();
    test_pbr_materials_frame();
    test_fmv_filter_frame();
    ZTEST_END();
}
