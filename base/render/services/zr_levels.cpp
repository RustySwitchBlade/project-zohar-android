/* The smaller levels the renderer makes for video.mipmaps "all", see zr_texture_levels_generate in
 * zohar/zr_scene.h. Integer arithmetic after two tables, so that every machine makes the same levels. */
#include "zohar/zr_scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace {

/* The light of each stored level, sRGB decoded, on a scale of 0 to 65535. */
const std::array<uint32_t, 256> &linear_table() {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t = {};
        for (int i = 0; i < 256; i++) {
            const double c = i / 255.0;
            const double l = c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
            t[i] = static_cast<uint32_t>(std::lround(l * 65535.0));
        }
        return t;
    }();
    return table;
}

/* The stored level whose light is nearest to l, precomputed for all 0..65535. */
const std::array<uint8_t, 65536> &encode_table() {
    static const std::array<uint8_t, 65536> table = [] {
        const std::array<uint32_t, 256> &t = linear_table();
        std::array<uint8_t, 65536> out = {};
        size_t i = 0;
        for (uint32_t l = 0; l < 65536u; l++) {
            while (i < 256u && t[i] < l)
                i++;
            if (i == 0u)
                out[l] = 0;
            else if (i == 256u)
                out[l] = 255;
            else
                out[l] = static_cast<uint8_t>(l - t[i - 1] <= t[i] - l ? i - 1 : i);
        }
        return out;
    }();
    return table;
}

/* One general texel reduction over [y0, y1) x [x0, x1). Max 3 x 3 weighted sum is 9 * 65535 * 255 < 2^28. */
inline void reduce_box(const uint8_t *src, int sw, int x0, int x1, int y0, int y1,
                       const std::array<uint32_t, 256> &lin, const std::array<uint8_t, 65536> &enc, uint8_t *d) {
    uint32_t w0 = 0, w1 = 0, w2 = 0, p0 = 0, p1 = 0, p2 = 0, alpha = 0, count = 0;
    const int ye = std::max(y1, y0 + 1);
    const int xe = std::max(x1, x0 + 1);
    for (int sy = y0; sy < ye; sy++) {
        const uint8_t *row = src + static_cast<size_t>(sy) * sw * 4;
        for (int sx = x0; sx < xe; sx++) {
            const uint8_t *p = row + static_cast<size_t>(sx) * 4;
            const uint32_t a = p[3];
            const uint32_t l0 = lin[p[0]], l1 = lin[p[1]], l2 = lin[p[2]];
            w0 += l0 * a;
            w1 += l1 * a;
            w2 += l2 * a;
            p0 += l0;
            p1 += l1;
            p2 += l2;
            alpha += a;
            count++;
        }
    }
    if (alpha) {
        const uint32_t half = alpha >> 1;
        d[0] = enc[(w0 + half) / alpha];
        d[1] = enc[(w1 + half) / alpha];
        d[2] = enc[(w2 + half) / alpha];
    } else {
        const uint32_t half = count >> 1;
        d[0] = enc[(p0 + half) / count];
        d[1] = enc[(p1 + half) / count];
        d[2] = enc[(p2 + half) / count];
    }
    d[3] = static_cast<uint8_t>((alpha + (count >> 1)) / count);
}

/* One level from the level above: each texel the average of the 2 x 2 texels it covers (3 along a
 * side of odd length at the last texel), the light averaged in linear light, weighted by alpha so
 * that the color of clear texels does not bleed in, and the alpha averaged as it is. */
void reduce(const uint8_t *src, int sw, int sh, uint8_t *dst, int dw, int dh) {
    const std::array<uint32_t, 256> &lin = linear_table();
    const std::array<uint8_t, 65536> &enc = encode_table();
    const int fast_w = sw >= 2 ? (dw - (sw & 1)) : 0;
    const int fast_h = sh >= 2 ? (dh - (sh & 1)) : 0;
    const size_t src_stride = static_cast<size_t>(sw) * 4;
    const size_t dst_stride = static_cast<size_t>(dw) * 4;

    for (int y = 0; y < fast_h; y++) {
        const uint8_t *row0 = src + static_cast<size_t>(2 * y) * src_stride;
        const uint8_t *row1 = row0 + src_stride;
        uint8_t *dst_row = dst + static_cast<size_t>(y) * dst_stride;
        for (int x = 0; x < fast_w; x++) {
            const uint8_t *p00 = row0 + static_cast<size_t>(x) * 8;
            const uint8_t *p01 = p00 + 4;
            const uint8_t *p10 = row1 + static_cast<size_t>(x) * 8;
            const uint8_t *p11 = p10 + 4;
            const uint32_t a00 = p00[3], a01 = p01[3], a10 = p10[3], a11 = p11[3];
            const uint32_t alpha = a00 + a01 + a10 + a11;
            uint8_t *d = dst_row + static_cast<size_t>(x) * 4;
            if (alpha) {
                const uint32_t half = alpha >> 1;
                d[0] = enc[(lin[p00[0]] * a00 + lin[p01[0]] * a01 + lin[p10[0]] * a10 + lin[p11[0]] * a11 + half) /
                           alpha];
                d[1] = enc[(lin[p00[1]] * a00 + lin[p01[1]] * a01 + lin[p10[1]] * a10 + lin[p11[1]] * a11 + half) /
                           alpha];
                d[2] = enc[(lin[p00[2]] * a00 + lin[p01[2]] * a01 + lin[p10[2]] * a10 + lin[p11[2]] * a11 + half) /
                           alpha];
            } else {
                d[0] = enc[(lin[p00[0]] + lin[p01[0]] + lin[p10[0]] + lin[p11[0]] + 2u) >> 2];
                d[1] = enc[(lin[p00[1]] + lin[p01[1]] + lin[p10[1]] + lin[p11[1]] + 2u) >> 2];
                d[2] = enc[(lin[p00[2]] + lin[p01[2]] + lin[p10[2]] + lin[p11[2]] + 2u) >> 2];
            }
            d[3] = static_cast<uint8_t>((alpha + 2u) >> 2);
        }
        for (int x = fast_w; x < dw; x++) {
            const int x0 = std::min(2 * x, sw - 1), x1 = (x == dw - 1) ? sw : std::min(2 * x + 2, sw);
            reduce_box(src, sw, x0, x1, 2 * y, 2 * y + 2, lin, enc, dst_row + static_cast<size_t>(x) * 4);
        }
    }
    for (int y = fast_h; y < dh; y++) {
        const int y0 = std::min(2 * y, sh - 1), y1 = (y == dh - 1) ? sh : std::min(2 * y + 2, sh);
        uint8_t *dst_row = dst + static_cast<size_t>(y) * dst_stride;
        for (int x = 0; x < dw; x++) {
            const int x0 = std::min(2 * x, sw - 1), x1 = (x == dw - 1) ? sw : std::min(2 * x + 2, sw);
            reduce_box(src, sw, x0, x1, y0, y1, lin, enc, dst_row + static_cast<size_t>(x) * 4);
        }
    }
}

/* The share of texels whose alpha times scale / 256 passes reference, in texels, from a 256-bin histogram. */
size_t covered_hist(const size_t hist[256], uint32_t scale, uint32_t reference) {
    size_t n = 0;
    for (uint32_t a = 0; a < 256u; a++) {
        if (std::min<uint32_t>((a * scale + 128u) >> 8, 255u) >= reference)
            n += hist[a];
    }
    return n;
}

} // namespace

int zr_texture_levels_count(int width, int height) {
    int levels = 1;
    while ((width >> levels) > 0 || (height >> levels) > 0)
        levels++;
    return levels;
}

size_t zr_texture_levels_bytes(int width, int height, int levels) {
    size_t bytes = 0;
    for (int level = 0; level < levels; level++)
        bytes += static_cast<size_t>(std::max(width >> level, 1)) * static_cast<size_t>(std::max(height >> level, 1)) * 4;
    return bytes;
}

int zr_texture_levels_generate(const uint8_t *rgba, int width, int height, int alpha_reference, uint8_t *out) {
    if (!rgba || !out || width <= 0 || height <= 0)
        return 0;
    const int levels = zr_texture_levels_count(width, height);
    const size_t base = static_cast<size_t>(width) * height;
    std::memcpy(out, rgba, base * 4);
    /* A cut-out picture: nine texels in ten clear or opaque. Its levels keep the share of texels that
     * pass the alpha test at the reference, which an average would lower level by level, so that
     * leaves and grilles do not thin out with distance. */
    size_t clear = 0, opaque = 0, base_covered = 0;
    uint32_t highest = 0; /* no level gets an alpha above the picture's own */
    const uint32_t ref_u32 = alpha_reference > 0 ? static_cast<uint32_t>(alpha_reference) : 0u;
    for (size_t i = 0; i < base; i++) {
        const uint32_t a = rgba[i * 4 + 3];
        if (a > highest)
            highest = a;
        clear += a <= 8u;
        opaque += a >= 120u;
        base_covered += a >= ref_u32;
    }
    const bool cut_out = clear > 0 && (clear + opaque) * 10 >= base * 9 && alpha_reference > 0;
    const double coverage = cut_out ? static_cast<double>(base_covered) / base : 0.0;
    int aw = width, ah = height;
    uint8_t *at = out + base * 4;
    if (!cut_out) {
        const uint8_t *src = rgba;
        for (int level = 1; level < levels; level++) {
            const int w = std::max(width >> level, 1), h = std::max(height >> level, 1);
            reduce(src, aw, ah, at, w, h);
            src = at;
            at += static_cast<size_t>(w) * h * 4;
            aw = w;
            ah = h;
        }
        return levels;
    }
    /* Each level from the level above as it was reduced, before its alpha was scaled.
     * Level 1 reads directly from rgba without copying level 0 into above. */
    std::vector<uint8_t> above, below;
    for (int level = 1; level < levels; level++) {
        const int w = std::max(width >> level, 1), h = std::max(height >> level, 1);
        const size_t texels = static_cast<size_t>(w) * h;
        below.resize(texels * 4);
        const uint8_t *src = level == 1 ? rgba : above.data();
        reduce(src, aw, ah, below.data(), w, h);
        std::memcpy(at, below.data(), below.size());
        size_t hist[256] = {};
        for (size_t i = 0; i < texels; i++)
            hist[below[i * 4 + 3]]++;
        /* The alpha scale (in 256ths) whose coverage is nearest the base's, by bisection. */
        uint32_t low = 0, high = 256 * 16;
        for (int step = 0; step < 16 && low < high; step++) {
            const uint32_t mid = (low + high) / 2;
            if (static_cast<double>(covered_hist(hist, mid, ref_u32)) / texels < coverage)
                low = mid + 1;
            else
                high = mid;
        }
        for (size_t i = 0; i < texels; i++)
            at[i * 4 + 3] = static_cast<uint8_t>(std::min<uint32_t>((below[i * 4 + 3] * low + 128) / 256, highest));
        at += below.size();
        above.swap(below);
        aw = w;
        ah = h;
    }
    return levels;
}
