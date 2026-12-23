/* DDS container parser, validator and CPU block decoder (BC1-BC5, BC7 and uncompressed UNORM
 * formats). See zr_dds.h. */
#include "zr_dds.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace zr_dds {

namespace {

constexpr uint32_t kDdsMagic = 0x20534444u; /* "DDS " */
constexpr uint32_t kDdsHeaderSize = 124u;
constexpr uint32_t kDdsPixelFormatSize = 32u;
constexpr uint32_t kDdsDxt10Size = 20u;

constexpr uint32_t kDdsdDepth = 0x00800000u;

constexpr uint32_t kDdpfAlphaPixels = 0x00000001u;
constexpr uint32_t kDdpfAlpha = 0x00000002u;
constexpr uint32_t kDdpfFourCC = 0x00000004u;
constexpr uint32_t kDdpfRgb = 0x00000040u;
constexpr uint32_t kDdpfLuminance = 0x00020000u;

constexpr uint32_t kDdsCaps2Cubemap = 0x00000200u;
constexpr uint32_t kDdsCaps2Volume = 0x00200000u;

constexpr uint32_t kD3d10DimensionTexture2D = 3u;
constexpr uint32_t kD3d10MiscTextureCube = 0x00000004u;
constexpr uint32_t kDdsAlphaModeMask = 0x00000007u;
constexpr uint32_t kDdsAlphaModePremultiplied = 2u;

constexpr uint32_t make_fourcc(char a, char b, char c, char d) {
    return static_cast<uint32_t>(static_cast<uint8_t>(a)) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
}

constexpr uint32_t kFourCcDxt1 = make_fourcc('D', 'X', 'T', '1');
constexpr uint32_t kFourCcDxt2 = make_fourcc('D', 'X', 'T', '2');
constexpr uint32_t kFourCcDxt3 = make_fourcc('D', 'X', 'T', '3');
constexpr uint32_t kFourCcDxt4 = make_fourcc('D', 'X', 'T', '4');
constexpr uint32_t kFourCcDxt5 = make_fourcc('D', 'X', 'T', '5');
constexpr uint32_t kFourCcAti1 = make_fourcc('A', 'T', 'I', '1');
constexpr uint32_t kFourCcBc4u = make_fourcc('B', 'C', '4', 'U');
constexpr uint32_t kFourCcAti2 = make_fourcc('A', 'T', 'I', '2');
constexpr uint32_t kFourCcBc5u = make_fourcc('B', 'C', '5', 'U');
constexpr uint32_t kFourCcDx10 = make_fourcc('D', 'X', '1', '0');

/* DXGI_FORMAT values supported by this loader. */
constexpr uint32_t kDxgiR8G8B8A8Unorm = 28u;
constexpr uint32_t kDxgiR8G8B8A8UnormSrgb = 29u;
constexpr uint32_t kDxgiR8G8Unorm = 49u;
constexpr uint32_t kDxgiR8Unorm = 61u;
constexpr uint32_t kDxgiBc1Unorm = 71u;
constexpr uint32_t kDxgiBc1UnormSrgb = 72u;
constexpr uint32_t kDxgiBc2Unorm = 74u;
constexpr uint32_t kDxgiBc2UnormSrgb = 75u;
constexpr uint32_t kDxgiBc3Unorm = 77u;
constexpr uint32_t kDxgiBc3UnormSrgb = 78u;
constexpr uint32_t kDxgiBc4Unorm = 80u;
constexpr uint32_t kDxgiBc5Unorm = 83u;
constexpr uint32_t kDxgiB8G8R8A8Unorm = 87u;
constexpr uint32_t kDxgiB8G8R8X8Unorm = 88u;
constexpr uint32_t kDxgiB8G8R8A8UnormSrgb = 91u;
constexpr uint32_t kDxgiB8G8R8X8UnormSrgb = 93u;
constexpr uint32_t kDxgiBc7Unorm = 98u;
constexpr uint32_t kDxgiBc7UnormSrgb = 99u;

uint32_t read_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t read_u64(const uint8_t *p) {
    return static_cast<uint64_t>(read_u32(p)) | (static_cast<uint64_t>(read_u32(p + 4)) << 32);
}

uint16_t read_u16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0]) | static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
}

void set_why(char *why, size_t why_size, const char *text) {
    if (why && why_size)
        std::snprintf(why, why_size, "%s", text);
}

int max_mip_levels(int width, int height) {
    int m = std::max(width, height);
    int levels = 1;
    while (m > 1 && levels < 16) {
        m >>= 1;
        levels++;
    }
    return levels;
}

uint32_t pixel_bytes(Format f) {
    switch (f) {
    case Format::RGBA8:
    case Format::BGRA8:
    case Format::RGBX8:
    case Format::BGRX8: return 4;
    case Format::RGB8:
    case Format::BGR8: return 3;
    case Format::RG8:
    case Format::L8A8: return 2;
    case Format::R8: return 1;
    default: return 0;
    }
}

uint8_t reconstruct_z_u8(uint8_t r, uint8_t g) {
    const float nx = static_cast<float>(r) * (2.0f / 255.0f) - 1.0f;
    const float ny = static_cast<float>(g) * (2.0f / 255.0f) - 1.0f;
    const float nz = std::sqrt(std::max(1.0f - nx * nx - ny * ny, 0.0f));
    const int z = static_cast<int>((nz * 0.5f + 0.5f) * 255.0f + 0.5f);
    return static_cast<uint8_t>(std::clamp(z, 0, 255));
}

/* ---- BC1 / BC2 / BC3 / BC4 / BC5 block decoders ---- */

void expand_rgb565(uint16_t c, uint8_t out[3]) {
    const uint32_t r = (c >> 11) & 31u;
    const uint32_t g = (c >> 5) & 63u;
    const uint32_t b = c & 31u;
    out[0] = static_cast<uint8_t>((r << 3) | (r >> 2));
    out[1] = static_cast<uint8_t>((g << 2) | (g >> 4));
    out[2] = static_cast<uint8_t>((b << 3) | (b >> 2));
}

void decode_bc1_block(const uint8_t block[8], bool allow_transparent, uint8_t out[64]) {
    const uint16_t c0 = read_u16(block);
    const uint16_t c1 = read_u16(block + 2);
    uint8_t pal[4][4] = {};
    expand_rgb565(c0, pal[0]);
    expand_rgb565(c1, pal[1]);
    pal[0][3] = 255;
    pal[1][3] = 255;
    if (!allow_transparent || c0 > c1) {
        for (int i = 0; i < 3; i++) {
            pal[2][i] = static_cast<uint8_t>((2 * pal[0][i] + pal[1][i] + 1) / 3);
            pal[3][i] = static_cast<uint8_t>((pal[0][i] + 2 * pal[1][i] + 1) / 3);
        }
        pal[2][3] = 255;
        pal[3][3] = 255;
    } else {
        for (int i = 0; i < 3; i++) {
            pal[2][i] = static_cast<uint8_t>((pal[0][i] + pal[1][i]) / 2);
            pal[3][i] = 0;
        }
        pal[2][3] = 255;
        pal[3][3] = 0;
    }
    const uint32_t indices = read_u32(block + 4);
    for (int i = 0; i < 16; i++) {
        const uint32_t idx = (indices >> (i * 2)) & 3u;
        std::memcpy(out + i * 4, pal[idx], 4);
    }
}

void decode_bc4_block(const uint8_t block[8], uint8_t out[16]) {
    const uint8_t a0 = block[0];
    const uint8_t a1 = block[1];
    uint8_t pal[8];
    pal[0] = a0;
    pal[1] = a1;
    if (a0 > a1) {
        for (int i = 1; i <= 6; i++)
            pal[i + 1] = static_cast<uint8_t>(((7 - i) * a0 + i * a1 + 3) / 7);
    } else {
        for (int i = 1; i <= 4; i++)
            pal[i + 1] = static_cast<uint8_t>(((5 - i) * a0 + i * a1 + 2) / 5);
        pal[6] = 0;
        pal[7] = 255;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++)
        bits |= static_cast<uint64_t>(block[2 + i]) << (i * 8);
    for (int i = 0; i < 16; i++)
        out[i] = pal[(bits >> (i * 3)) & 7u];
}

void decode_bc2_block(const uint8_t block[16], uint8_t out[64]) {
    decode_bc1_block(block + 8, false, out);
    for (int i = 0; i < 8; i++) {
        const uint8_t lo = block[i] & 0x0Fu;
        const uint8_t hi = (block[i] >> 4) & 0x0Fu;
        out[(i * 2) * 4 + 3] = static_cast<uint8_t>((lo << 4) | lo);
        out[(i * 2 + 1) * 4 + 3] = static_cast<uint8_t>((hi << 4) | hi);
    }
}

void decode_bc3_block(const uint8_t block[16], uint8_t out[64]) {
    uint8_t alphas[16];
    decode_bc4_block(block, alphas);
    decode_bc1_block(block + 8, false, out);
    for (int i = 0; i < 16; i++)
        out[i * 4 + 3] = alphas[i];
}

void decode_bc5_block(const uint8_t block[16], bool reconstruct_z, uint8_t out[64]) {
    uint8_t r[16], g[16];
    decode_bc4_block(block, r);
    decode_bc4_block(block + 8, g);
    for (int i = 0; i < 16; i++) {
        out[i * 4 + 0] = r[i];
        out[i * 4 + 1] = g[i];
        out[i * 4 + 2] = reconstruct_z ? reconstruct_z_u8(r[i], g[i]) : 0;
        out[i * 4 + 3] = 255;
    }
}

/* ---- BC7 block decoder (modes 0..7, Khronos BPTC specification) ---- */

/* 2-subset partition table: 64 partitions x 16 texels (1 bit per texel, bit i = subset of texel i). */
constexpr uint16_t kBc7Part2[64] = {
    0xCCCCu, 0x8888u, 0xEEEEu, 0xECC8u, 0xC880u, 0xFEECu, 0xFEC8u, 0xEC80u,
    0xC800u, 0xFFECu, 0xFE80u, 0xE800u, 0xFFE8u, 0xFF00u, 0xFFF0u, 0xF000u,
    0xF710u, 0x008Eu, 0x7100u, 0x08CEu, 0x008Cu, 0x7310u, 0x3100u, 0x8CCEu,
    0x088Cu, 0x3110u, 0x6666u, 0x366Cu, 0x17E8u, 0x0FF0u, 0x718Eu, 0x399Cu,
    0xAAAAu, 0xF0F0u, 0x5A5Au, 0x33CCu, 0x3C3Cu, 0x55AAu, 0x9696u, 0xA55Au,
    0x73CEu, 0x13C8u, 0x324Cu, 0x3BDCu, 0x6996u, 0xC33Cu, 0x9966u, 0x0660u,
    0x0272u, 0x04E4u, 0x4E40u, 0x2720u, 0xC936u, 0x936Cu, 0x39C6u, 0x639Cu,
    0x9336u, 0x9CC6u, 0x817Eu, 0xE718u, 0xCCF0u, 0x0FCCu, 0x7744u, 0xEE22u,
};

/* 3-subset partition table: 64 partitions x 16 texels (2 bits per texel, bits 2*i..2*i+1 = subset). */
constexpr uint32_t kBc7Part3[64] = {
    0xAA685050u, 0x6A5A5040u, 0x5A5A4200u, 0x5450A0A8u, 0xA5A50000u, 0xA0A05050u, 0x5555A0A0u, 0x5A5A5050u,
    0xAA550000u, 0xAA555500u, 0xAAAA5500u, 0x90909090u, 0x94949494u, 0xA4A4A4A4u, 0xA9A59450u, 0x2A0A4250u,
    0xA5945040u, 0x0A425054u, 0xA5A5A500u, 0x55A0A0A0u, 0xA8A85454u, 0x6A6A4040u, 0xA4A45000u, 0x1A1A0500u,
    0x0050A4A4u, 0xAAA59090u, 0x14696914u, 0x69691400u, 0xA08585A0u, 0xAA821414u, 0x50A4A450u, 0x6A5A0200u,
    0xA9A58000u, 0x5090A0A8u, 0xA8A09050u, 0x24242424u, 0x00AA5500u, 0x24924924u, 0x24499224u, 0x50A50A50u,
    0x500AA550u, 0xAAAA4444u, 0x66660000u, 0xA5A0A5A0u, 0x50A050A0u, 0x69286928u, 0x44AAAA44u, 0x66666600u,
    0xAA444444u, 0x54A854A8u, 0x95809580u, 0x96969600u, 0xA85454A8u, 0x80959580u, 0xAA141414u, 0x96960000u,
    0xAAAA1414u, 0xA05050A0u, 0xA0A5A5A0u, 0x96000000u, 0x40804080u, 0xA9A8A9A8u, 0xAAAAAA44u, 0x2A4A5254u,
};

constexpr uint8_t kBc7Anchor2[64] = {
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
    15,  2,  8,  2,  2,  8,  8, 15,  2,  8,  2,  2,  8,  8,  2,  2,
    15, 15,  6,  8,  2,  8, 15, 15,  2,  8,  2,  2,  2, 15, 15,  6,
     6,  2,  6,  8, 15, 15,  2,  2, 15, 15, 15, 15, 15,  2,  2, 15,
};

constexpr uint8_t kBc7Anchor3a[64] = {
     3,  3, 15, 15,  8,  3, 15, 15,  8,  8,  6,  6,  6,  5,  3,  3,
     3,  3,  8, 15,  3,  3,  6, 10,  5,  8,  8,  6,  8,  5, 15, 15,
     8, 15,  3,  5,  6, 10,  8, 15, 15,  3, 15,  5, 15, 15, 15, 15,
     3, 15,  5,  5,  5,  8,  5, 10,  5, 10,  8, 13, 15, 12,  3,  3,
};

constexpr uint8_t kBc7Anchor3b[64] = {
    15,  8,  8,  3, 15, 15,  3,  8, 15, 15, 15, 15, 15, 15, 15,  8,
    15,  8, 15,  3, 15,  8, 15,  8,  3, 15,  6, 10, 15, 15, 10,  8,
    15,  3, 15, 10, 10,  8,  9, 10,  6, 15,  8, 15,  3,  6,  6,  8,
    15,  3, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,  3, 15, 15,  8,
};

constexpr uint8_t kBc7Weights2[4] = {0, 21, 43, 64};
constexpr uint8_t kBc7Weights3[8] = {0, 9, 18, 27, 37, 46, 55, 64};
constexpr uint8_t kBc7Weights4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

struct Bc7Mode {
    uint8_t ns;     /* number of subsets (1..3) */
    uint8_t pb;     /* partition bits (0, 4, 6) */
    uint8_t rb;     /* rotation bits (0, 2) */
    uint8_t isb;    /* index selection bits (0, 1) */
    uint8_t cb;     /* color bits per channel */
    uint8_t ab;     /* alpha bits (0 if opaque) */
    uint8_t epb;    /* endpoint P-bits (0 or 1 per endpoint) */
    uint8_t spb;    /* shared P-bits (0 or 1 per subset) */
    uint8_t ib;     /* primary index bits */
    uint8_t ib2;    /* secondary index bits (0 if none) */
};

constexpr Bc7Mode kBc7Modes[8] = {
    {3, 4, 0, 0, 4, 0, 1, 0, 3, 0}, /* mode 0 */
    {2, 6, 0, 0, 6, 0, 0, 1, 3, 0}, /* mode 1 */
    {3, 6, 0, 0, 5, 0, 0, 0, 2, 0}, /* mode 2 */
    {2, 6, 0, 0, 7, 0, 1, 0, 2, 0}, /* mode 3 */
    {1, 0, 2, 1, 5, 6, 0, 0, 2, 3}, /* mode 4 */
    {1, 0, 2, 0, 7, 8, 0, 0, 2, 2}, /* mode 5 */
    {1, 0, 0, 0, 7, 7, 1, 0, 4, 0}, /* mode 6 */
    {2, 6, 0, 0, 5, 5, 1, 0, 2, 0}, /* mode 7 */
};

struct BitReader {
    uint64_t lo;
    uint64_t hi;
    int pos;

    BitReader(const uint8_t block[16], int start_pos)
        : lo(read_u64(block)), hi(read_u64(block + 8)), pos(start_pos) {}

    uint32_t read(int bits) {
        const int p = pos;
        pos = p + bits;
        const uint32_t mask = (1u << bits) - 1u;
        uint64_t v;
        if (p < 64) {
            v = lo >> p;
            if (p + bits > 64)
                v |= hi << (64 - p);
        } else {
            v = hi >> (p - 64);
        }
        return static_cast<uint32_t>(v) & mask;
    }
};

uint8_t bc7_unquant(uint32_t val, int bits) {
    if (bits >= 8)
        return static_cast<uint8_t>(val & 0xFFu);
    return static_cast<uint8_t>((val << (8 - bits)) | (val >> (2 * bits - 8)));
}

uint8_t bc7_interp(uint8_t e0, uint8_t e1, uint32_t idx, int ibits) {
    const uint32_t w = ibits == 2 ? kBc7Weights2[idx] : ibits == 3 ? kBc7Weights3[idx] : kBc7Weights4[idx];
    return static_cast<uint8_t>(((64u - w) * e0 + w * e1 + 32u) >> 6);
}

void decode_bc7_block(const uint8_t block[16], uint8_t out[64]) {
    int mode = 0;
    while (mode < 8 && ((block[0] >> mode) & 1u) == 0u)
        mode++;
    if (mode >= 8) {
        std::memset(out, 0, 64);
        return;
    }
    const Bc7Mode &m = kBc7Modes[mode];
    BitReader br{block, mode + 1};

    const uint32_t partition = m.pb ? br.read(m.pb) : 0u;
    const uint32_t rotation = m.rb ? br.read(m.rb) : 0u;
    const uint32_t idx_sel = m.isb ? br.read(m.isb) : 0u;

    const int n_ep = m.ns * 2;
    uint32_t ep[6][4] = {};
    for (int ch = 0; ch < 3; ch++)
        for (int e = 0; e < n_ep; e++)
            ep[e][ch] = br.read(m.cb);
    if (m.ab) {
        for (int e = 0; e < n_ep; e++)
            ep[e][3] = br.read(m.ab);
    }

    int c_bits = m.cb;
    int a_bits = m.ab;
    if (m.epb) {
        for (int e = 0; e < n_ep; e++) {
            const uint32_t p = br.read(1);
            for (int ch = 0; ch < 3; ch++)
                ep[e][ch] = (ep[e][ch] << 1) | p;
            if (m.ab)
                ep[e][3] = (ep[e][3] << 1) | p;
        }
        c_bits++;
        if (m.ab)
            a_bits++;
    } else if (m.spb) {
        for (int s = 0; s < m.ns; s++) {
            const uint32_t p = br.read(1);
            for (int k = 0; k < 2; k++) {
                const int e = s * 2 + k;
                for (int ch = 0; ch < 3; ch++)
                    ep[e][ch] = (ep[e][ch] << 1) | p;
            }
        }
        c_bits++;
    }

    uint8_t ep8[6][4] = {};
    for (int e = 0; e < n_ep; e++) {
        for (int ch = 0; ch < 3; ch++)
            ep8[e][ch] = bc7_unquant(ep[e][ch], c_bits);
        ep8[e][3] = m.ab ? bc7_unquant(ep[e][3], a_bits) : 255u;
    }

    auto subset_of = [&](int i) -> int {
        if (m.ns == 1)
            return 0;
        if (m.ns == 2)
            return static_cast<int>((kBc7Part2[partition] >> i) & 1u);
        return static_cast<int>((kBc7Part3[partition] >> (i * 2)) & 3u);
    };
    auto is_anchor = [&](int i) -> bool {
        if (i == 0)
            return true;
        if (m.ns == 2)
            return i == kBc7Anchor2[partition];
        if (m.ns == 3)
            return i == kBc7Anchor3a[partition] || i == kBc7Anchor3b[partition];
        return false;
    };

    uint32_t idx1[16] = {};
    uint32_t idx2[16] = {};
    for (int i = 0; i < 16; i++)
        idx1[i] = br.read(is_anchor(i) ? m.ib - 1 : m.ib);
    if (m.ib2) {
        for (int i = 0; i < 16; i++)
            idx2[i] = br.read(i == 0 ? m.ib2 - 1 : m.ib2);
    }

    for (int i = 0; i < 16; i++) {
        const int s = subset_of(i);
        const uint8_t *e0 = ep8[s * 2];
        const uint8_t *e1 = ep8[s * 2 + 1];
        uint32_t ci = idx1[i];
        int cb = m.ib;
        uint32_t ai = m.ib2 ? idx2[i] : idx1[i];
        int ab = m.ib2 ? m.ib2 : m.ib;
        if (idx_sel) {
            std::swap(ci, ai);
            std::swap(cb, ab);
        }
        uint8_t px[4] = {
            bc7_interp(e0[0], e1[0], ci, cb),
            bc7_interp(e0[1], e1[1], ci, cb),
            bc7_interp(e0[2], e1[2], ci, cb),
            m.ab ? bc7_interp(e0[3], e1[3], ai, ab) : static_cast<uint8_t>(255),
        };
        if (rotation == 1u)
            std::swap(px[0], px[3]);
        else if (rotation == 2u)
            std::swap(px[1], px[3]);
        else if (rotation == 3u)
            std::swap(px[2], px[3]);
        std::memcpy(out + i * 4, px, 4);
    }
}

bool decode_bc_surface(Format fmt, int width, int height, const uint8_t *blocks, bool reconstruct_normal_z,
                       uint8_t *rgba_out) {
    const uint32_t bsize = block_bytes(fmt);
    if (!bsize || width <= 0 || height <= 0 || !blocks || !rgba_out)
        return false;
    const int bx = (width + 3) / 4;
    const int by = (height + 3) / 4;
    uint8_t tmp[64];
    for (int ty = 0; ty < by; ty++) {
        for (int tx = 0; tx < bx; tx++) {
            const uint8_t *blk = blocks + (static_cast<size_t>(ty) * bx + tx) * bsize;
            switch (fmt) {
            case Format::BC1: decode_bc1_block(blk, true, tmp); break;
            case Format::BC2: decode_bc2_block(blk, tmp); break;
            case Format::BC3: decode_bc3_block(blk, tmp); break;
            case Format::BC4: {
                uint8_t r[16];
                decode_bc4_block(blk, r);
                for (int i = 0; i < 16; i++) {
                    tmp[i * 4 + 0] = r[i];
                    tmp[i * 4 + 1] = r[i];
                    tmp[i * 4 + 2] = r[i];
                    tmp[i * 4 + 3] = 255;
                }
                break;
            }
            case Format::BC5: decode_bc5_block(blk, reconstruct_normal_z, tmp); break;
            case Format::BC7: decode_bc7_block(blk, tmp); break;
            default: return false;
            }
            const int rows = std::min(4, height - ty * 4);
            const size_t row_bytes = static_cast<size_t>(std::min(4, width - tx * 4)) * 4;
            uint8_t *dst_row = rgba_out + (static_cast<size_t>(ty * 4) * width + tx * 4) * 4;
            const size_t stride = static_cast<size_t>(width) * 4;
            for (int py = 0; py < rows; py++)
                std::memcpy(dst_row + static_cast<size_t>(py) * stride, tmp + py * 16, row_bytes);
        }
    }
    return true;
}

} // namespace

bool is_dds(const void *data, size_t size) {
    return data && size >= 4 && read_u32(static_cast<const uint8_t *>(data)) == kDdsMagic;
}

bool is_compressed(Format f) {
    switch (f) {
    case Format::BC1:
    case Format::BC2:
    case Format::BC3:
    case Format::BC4:
    case Format::BC5:
    case Format::BC7: return true;
    default: return false;
    }
}

bool is_diffuse_format(Format f) {
    switch (f) {
    case Format::BC1:
    case Format::BC2:
    case Format::BC3:
    case Format::BC7:
    case Format::RGBA8:
    case Format::BGRA8:
    case Format::RGBX8:
    case Format::BGRX8:
    case Format::RGB8:
    case Format::BGR8: return true;
    default: return false;
    }
}

int gpu_format(Format f) {
    switch (f) {
    case Format::BC1: return ZR_GPU_FORMAT_BC1;
    case Format::BC2: return ZR_GPU_FORMAT_BC2;
    case Format::BC3: return ZR_GPU_FORMAT_BC3;
    case Format::BC4: return ZR_GPU_FORMAT_BC4;
    case Format::BC5: return ZR_GPU_FORMAT_BC5;
    case Format::BC7: return ZR_GPU_FORMAT_BC7;
    default: return ZR_GPU_FORMAT_RGBA8;
    }
}

uint32_t block_bytes(Format f) {
    switch (f) {
    case Format::BC1:
    case Format::BC4: return 8;
    case Format::BC2:
    case Format::BC3:
    case Format::BC5:
    case Format::BC7: return 16;
    default: return 0;
    }
}

uint32_t gpu_block_bytes(int gpu_fmt) {
    switch (gpu_fmt) {
    case ZR_GPU_FORMAT_BC1:
    case ZR_GPU_FORMAT_BC4: return 8;
    case ZR_GPU_FORMAT_BC2:
    case ZR_GPU_FORMAT_BC3:
    case ZR_GPU_FORMAT_BC5:
    case ZR_GPU_FORMAT_BC7: return 16;
    default: return 0;
    }
}

size_t mip_size(Format f, int width, int height, int level) {
    const uint64_t mw = static_cast<uint64_t>(std::max(width >> level, 1));
    const uint64_t mh = static_cast<uint64_t>(std::max(height >> level, 1));
    const uint32_t bsize = block_bytes(f);
    if (bsize)
        return static_cast<size_t>(((mw + 3u) / 4u) * ((mh + 3u) / 4u) * bsize);
    return static_cast<size_t>(mw * mh * pixel_bytes(f));
}

bool parse(const void *data, size_t size, int max_side, Info *out, char *why, size_t why_size) {
    if (!data || size < 4 + kDdsHeaderSize || read_u32(static_cast<const uint8_t *>(data)) != kDdsMagic) {
        set_why(why, why_size, "it is not a DDS picture");
        return false;
    }
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    const uint8_t *hdr = bytes + 4;
    const uint32_t hdr_size = read_u32(hdr + 0);
    const uint32_t flags = read_u32(hdr + 4);
    const uint32_t height = read_u32(hdr + 8);
    const uint32_t width = read_u32(hdr + 12);
    const uint32_t depth = read_u32(hdr + 20);
    const uint32_t raw_mips = read_u32(hdr + 24);
    const uint8_t *pf = hdr + 72;
    const uint32_t pf_size = read_u32(pf + 0);
    const uint32_t pf_flags = read_u32(pf + 4);
    const uint32_t fourcc = read_u32(pf + 8);
    const uint32_t rgb_bits = read_u32(pf + 12);
    const uint32_t r_mask = read_u32(pf + 16);
    const uint32_t g_mask = read_u32(pf + 20);
    const uint32_t b_mask = read_u32(pf + 24);
    const uint32_t a_mask = read_u32(pf + 28);
    const uint32_t caps2 = read_u32(hdr + 108);

    if (hdr_size != kDdsHeaderSize || pf_size != kDdsPixelFormatSize) {
        set_why(why, why_size, "its DDS header is invalid");
        return false;
    }
    if ((caps2 & kDdsCaps2Cubemap) != 0u) {
        set_why(why, why_size, "DDS cubemaps are not supported");
        return false;
    }
    if ((caps2 & kDdsCaps2Volume) != 0u || ((flags & kDdsdDepth) != 0u && depth > 1u)) {
        set_why(why, why_size, "3D volume DDS textures are not supported");
        return false;
    }
    if (width == 0u || height == 0u) {
        set_why(why, why_size, "its DDS dimensions are zero");
        return false;
    }
    if (width > static_cast<uint32_t>(max_side) || height > static_cast<uint32_t>(max_side)) {
        if (why && why_size)
            std::snprintf(why, why_size, "it is %u x %u, more than %d on a side", width, height, max_side);
        return false;
    }

    Format fmt = Format::Unknown;
    bool srgb = false;
    size_t offset = 4 + kDdsHeaderSize;

    if ((pf_flags & kDdpfFourCC) != 0u) {
        if (fourcc == kFourCcDx10) {
            if (size < offset + kDdsDxt10Size) {
                set_why(why, why_size, "its DX10 DDS header is truncated");
                return false;
            }
            const uint8_t *dx10 = bytes + offset;
            offset += kDdsDxt10Size;
            const uint32_t dxgi = read_u32(dx10 + 0);
            const uint32_t dim = read_u32(dx10 + 4);
            const uint32_t misc = read_u32(dx10 + 8);
            const uint32_t array_size = read_u32(dx10 + 12);
            const uint32_t misc2 = read_u32(dx10 + 16);
            if (dim != kD3d10DimensionTexture2D) {
                set_why(why, why_size, "only 2D DDS textures are supported");
                return false;
            }
            if ((misc & kD3d10MiscTextureCube) != 0u) {
                set_why(why, why_size, "DDS cubemaps are not supported");
                return false;
            }
            if (array_size != 1u) {
                set_why(why, why_size, "DDS texture arrays are not supported");
                return false;
            }
            if ((misc2 & kDdsAlphaModeMask) == kDdsAlphaModePremultiplied) {
                set_why(why, why_size, "premultiplied alpha DDS textures are not supported");
                return false;
            }
            switch (dxgi) {
            case kDxgiBc1Unorm: fmt = Format::BC1; break;
            case kDxgiBc1UnormSrgb: fmt = Format::BC1; srgb = true; break;
            case kDxgiBc2Unorm: fmt = Format::BC2; break;
            case kDxgiBc2UnormSrgb: fmt = Format::BC2; srgb = true; break;
            case kDxgiBc3Unorm: fmt = Format::BC3; break;
            case kDxgiBc3UnormSrgb: fmt = Format::BC3; srgb = true; break;
            case kDxgiBc4Unorm: fmt = Format::BC4; break;
            case kDxgiBc5Unorm: fmt = Format::BC5; break;
            case kDxgiBc7Unorm: fmt = Format::BC7; break;
            case kDxgiBc7UnormSrgb: fmt = Format::BC7; srgb = true; break;
            case kDxgiR8G8B8A8Unorm: fmt = Format::RGBA8; break;
            case kDxgiR8G8B8A8UnormSrgb: fmt = Format::RGBA8; srgb = true; break;
            case kDxgiB8G8R8A8Unorm: fmt = Format::BGRA8; break;
            case kDxgiB8G8R8A8UnormSrgb: fmt = Format::BGRA8; srgb = true; break;
            case kDxgiB8G8R8X8Unorm: fmt = Format::BGRX8; break;
            case kDxgiB8G8R8X8UnormSrgb: fmt = Format::BGRX8; srgb = true; break;
            case kDxgiR8G8Unorm: fmt = Format::RG8; break;
            case kDxgiR8Unorm: fmt = Format::R8; break;
            default:
                if (why && why_size)
                    std::snprintf(why, why_size, "its DXGI format (%u) is not supported", dxgi);
                return false;
            }
        } else {
            switch (fourcc) {
            case kFourCcDxt1: fmt = Format::BC1; break;
            case kFourCcDxt3: fmt = Format::BC2; break;
            case kFourCcDxt5: fmt = Format::BC3; break;
            case kFourCcAti1:
            case kFourCcBc4u: fmt = Format::BC4; break;
            case kFourCcAti2:
            case kFourCcBc5u: fmt = Format::BC5; break;
            case kFourCcDxt2:
            case kFourCcDxt4:
                set_why(why, why_size, "premultiplied DXT2/DXT4 DDS textures are not supported");
                return false;
            default:
                set_why(why, why_size, "its DDS compression format is not supported");
                return false;
            }
        }
    } else if ((pf_flags & kDdpfRgb) != 0u) {
        const bool has_alpha = (pf_flags & kDdpfAlphaPixels) != 0u && a_mask != 0u;
        if (rgb_bits == 32u) {
            if (r_mask == 0x000000FFu && g_mask == 0x0000FF00u && b_mask == 0x00FF0000u) {
                if (has_alpha && a_mask == 0xFF000000u)
                    fmt = Format::RGBA8;
                else if (!has_alpha)
                    fmt = Format::RGBX8;
            } else if (r_mask == 0x00FF0000u && g_mask == 0x0000FF00u && b_mask == 0x000000FFu) {
                if (has_alpha && a_mask == 0xFF000000u)
                    fmt = Format::BGRA8;
                else if (!has_alpha)
                    fmt = Format::BGRX8;
            }
        } else if (rgb_bits == 24u && !has_alpha) {
            if (r_mask == 0x00FF0000u && g_mask == 0x0000FF00u && b_mask == 0x000000FFu)
                fmt = Format::BGR8;
            else if (r_mask == 0x000000FFu && g_mask == 0x0000FF00u && b_mask == 0x00FF0000u)
                fmt = Format::RGB8;
        } else if (rgb_bits == 16u && !has_alpha && r_mask == 0x00FFu && g_mask == 0xFF00u && b_mask == 0u) {
            fmt = Format::RG8;
        } else if (rgb_bits == 8u && !has_alpha && r_mask == 0xFFu && g_mask == 0u && b_mask == 0u) {
            fmt = Format::R8;
        }
        if (fmt == Format::Unknown) {
            set_why(why, why_size, "its uncompressed DDS pixel format is not supported");
            return false;
        }
    } else if ((pf_flags & (kDdpfLuminance | kDdpfAlpha)) != 0u) {
        if (rgb_bits == 8u && (r_mask == 0xFFu || a_mask == 0xFFu))
            fmt = Format::R8;
        else if (rgb_bits == 16u && (pf_flags & kDdpfAlphaPixels) != 0u && r_mask == 0x00FFu && a_mask == 0xFF00u)
            fmt = Format::L8A8;
        else {
            set_why(why, why_size, "its luminance/alpha DDS pixel format is not supported");
            return false;
        }
    } else {
        set_why(why, why_size, "its DDS pixel format is not supported");
        return false;
    }

    const int w = static_cast<int>(width);
    const int h = static_cast<int>(height);
    const int max_mips = max_mip_levels(w, h);
    /* Per DirectXTex/MSDN guidance, do not rely on DDSD_MIPMAPCOUNT being set: read dwMipMapCount
     * whenever non-zero, treating 0 as 1. */
    const uint32_t mips_u32 = raw_mips > 0u ? raw_mips : 1u;
    if (mips_u32 > static_cast<uint32_t>(max_mips)) {
        if (why && why_size)
            std::snprintf(why, why_size, "its DDS mipmap count (%u) is invalid for %d x %d", mips_u32, w, h);
        return false;
    }
    const int mips = static_cast<int>(mips_u32);

    uint64_t total = 0;
    for (int level = 0; level < mips; level++)
        total += mip_size(fmt, w, h, level);
    if (offset > size || total > static_cast<uint64_t>(size - offset)) {
        set_why(why, why_size, "its DDS pixel data is truncated");
        return false;
    }

    if (out) {
        out->width = w;
        out->height = h;
        out->mip_count = mips;
        out->format = fmt;
        out->srgb = srgb;
        out->data_offset = offset;
        out->data_size = static_cast<size_t>(total);
    }
    return true;
}

bool decode_level_rgba(const Info &info, const uint8_t *payload, int level, bool reconstruct_normal_z,
                       uint8_t *rgba_out) {
    if (!payload || !rgba_out || level < 0 || level >= info.mip_count)
        return false;
    size_t off = 0;
    for (int l = 0; l < level; l++)
        off += mip_size(info.format, info.width, info.height, l);
    const int mw = std::max(info.width >> level, 1);
    const int mh = std::max(info.height >> level, 1);
    const uint8_t *src = payload + off;
    if (is_compressed(info.format))
        return decode_bc_surface(info.format, mw, mh, src, reconstruct_normal_z, rgba_out);

    const size_t count = static_cast<size_t>(mw) * static_cast<size_t>(mh);
    switch (info.format) {
    case Format::RGBA8:
        std::memcpy(rgba_out, src, count * 4);
        return true;
    case Format::BGRA8:
        for (size_t i = 0; i < count; i++) {
            rgba_out[i * 4 + 0] = src[i * 4 + 2];
            rgba_out[i * 4 + 1] = src[i * 4 + 1];
            rgba_out[i * 4 + 2] = src[i * 4 + 0];
            rgba_out[i * 4 + 3] = src[i * 4 + 3];
        }
        return true;
    case Format::RGBX8:
        for (size_t i = 0; i < count; i++) {
            rgba_out[i * 4 + 0] = src[i * 4 + 0];
            rgba_out[i * 4 + 1] = src[i * 4 + 1];
            rgba_out[i * 4 + 2] = src[i * 4 + 2];
            rgba_out[i * 4 + 3] = 255;
        }
        return true;
    case Format::BGRX8:
        for (size_t i = 0; i < count; i++) {
            rgba_out[i * 4 + 0] = src[i * 4 + 2];
            rgba_out[i * 4 + 1] = src[i * 4 + 1];
            rgba_out[i * 4 + 2] = src[i * 4 + 0];
            rgba_out[i * 4 + 3] = 255;
        }
        return true;
    case Format::RGB8:
        for (size_t i = 0; i < count; i++) {
            rgba_out[i * 4 + 0] = src[i * 3 + 0];
            rgba_out[i * 4 + 1] = src[i * 3 + 1];
            rgba_out[i * 4 + 2] = src[i * 3 + 2];
            rgba_out[i * 4 + 3] = 255;
        }
        return true;
    case Format::BGR8:
        for (size_t i = 0; i < count; i++) {
            rgba_out[i * 4 + 0] = src[i * 3 + 2];
            rgba_out[i * 4 + 1] = src[i * 3 + 1];
            rgba_out[i * 4 + 2] = src[i * 3 + 0];
            rgba_out[i * 4 + 3] = 255;
        }
        return true;
    case Format::RG8:
        for (size_t i = 0; i < count; i++) {
            rgba_out[i * 4 + 0] = src[i * 2 + 0];
            rgba_out[i * 4 + 1] = src[i * 2 + 1];
            rgba_out[i * 4 + 2] = reconstruct_normal_z ? reconstruct_z_u8(src[i * 2 + 0], src[i * 2 + 1]) : 0;
            rgba_out[i * 4 + 3] = 255;
        }
        return true;
    case Format::L8A8:
        for (size_t i = 0; i < count; i++) {
            rgba_out[i * 4 + 0] = src[i * 2 + 0];
            rgba_out[i * 4 + 1] = src[i * 2 + 0];
            rgba_out[i * 4 + 2] = src[i * 2 + 0];
            rgba_out[i * 4 + 3] = src[i * 2 + 1];
        }
        return true;
    case Format::R8:
        for (size_t i = 0; i < count; i++) {
            rgba_out[i * 4 + 0] = src[i];
            rgba_out[i * 4 + 1] = src[i];
            rgba_out[i * 4 + 2] = src[i];
            rgba_out[i * 4 + 3] = 255;
        }
        return true;
    default: return false;
    }
}

bool decode_level_r8(const Info &info, const uint8_t *payload, int level, uint8_t *r8_out) {
    if (!payload || !r8_out || level < 0 || level >= info.mip_count)
        return false;
    size_t off = 0;
    for (int l = 0; l < level; l++)
        off += mip_size(info.format, info.width, info.height, l);
    const int mw = std::max(info.width >> level, 1);
    const int mh = std::max(info.height >> level, 1);
    const uint8_t *src = payload + off;
    if (is_compressed(info.format)) {
        const uint32_t bsize = block_bytes(info.format);
        if (!bsize)
            return false;
        const int bx = (mw + 3) / 4;
        const int by = (mh + 3) / 4;
        if (info.format == Format::BC4) {
            uint8_t r[16];
            for (int ty = 0; ty < by; ty++) {
                const int rows = std::min(4, mh - ty * 4);
                for (int tx = 0; tx < bx; tx++) {
                    const uint8_t *blk = src + (static_cast<size_t>(ty) * bx + tx) * 8;
                    decode_bc4_block(blk, r);
                    const int cols = std::min(4, mw - tx * 4);
                    for (int py = 0; py < rows; py++)
                        std::memcpy(r8_out + static_cast<size_t>(ty * 4 + py) * mw + tx * 4, r + py * 4, cols);
                }
            }
            return true;
        }
        uint8_t tmp[64];
        for (int ty = 0; ty < by; ty++) {
            const int rows = std::min(4, mh - ty * 4);
            for (int tx = 0; tx < bx; tx++) {
                const uint8_t *blk = src + (static_cast<size_t>(ty) * bx + tx) * bsize;
                switch (info.format) {
                case Format::BC1: decode_bc1_block(blk, true, tmp); break;
                case Format::BC2: decode_bc2_block(blk, tmp); break;
                case Format::BC3: decode_bc3_block(blk, tmp); break;
                case Format::BC5: decode_bc5_block(blk, false, tmp); break;
                case Format::BC7: decode_bc7_block(blk, tmp); break;
                default: return false;
                }
                const int cols = std::min(4, mw - tx * 4);
                for (int py = 0; py < rows; py++) {
                    uint8_t *dst_row = r8_out + static_cast<size_t>(ty * 4 + py) * mw + tx * 4;
                    for (int px = 0; px < cols; px++)
                        dst_row[px] = tmp[(py * 4 + px) * 4];
                }
            }
        }
        return true;
    }

    const size_t count = static_cast<size_t>(mw) * static_cast<size_t>(mh);
    switch (info.format) {
    case Format::R8:
        std::memcpy(r8_out, src, count);
        return true;
    case Format::RGBA8:
    case Format::RGBX8:
        for (size_t i = 0; i < count; i++)
            r8_out[i] = src[i * 4 + 0];
        return true;
    case Format::BGRA8:
    case Format::BGRX8:
        for (size_t i = 0; i < count; i++)
            r8_out[i] = src[i * 4 + 2];
        return true;
    case Format::RGB8:
        for (size_t i = 0; i < count; i++)
            r8_out[i] = src[i * 3 + 0];
        return true;
    case Format::BGR8:
        for (size_t i = 0; i < count; i++)
            r8_out[i] = src[i * 3 + 2];
        return true;
    case Format::RG8:
    case Format::L8A8:
        for (size_t i = 0; i < count; i++)
            r8_out[i] = src[i * 2 + 0];
        return true;
    default: return false;
    }
}

bool decode_bc_to_rgba(int gpu_fmt, int width, int height, const uint8_t *blocks, bool reconstruct_normal_z,
                       uint8_t *rgba_out) {
    Format fmt = Format::Unknown;
    switch (gpu_fmt) {
    case ZR_GPU_FORMAT_BC1: fmt = Format::BC1; break;
    case ZR_GPU_FORMAT_BC2: fmt = Format::BC2; break;
    case ZR_GPU_FORMAT_BC3: fmt = Format::BC3; break;
    case ZR_GPU_FORMAT_BC4: fmt = Format::BC4; break;
    case ZR_GPU_FORMAT_BC5: fmt = Format::BC5; break;
    case ZR_GPU_FORMAT_BC7: fmt = Format::BC7; break;
    default: return false;
    }
    return decode_bc_surface(fmt, width, height, blocks, reconstruct_normal_z, rgba_out);
}

bool decode_bc4_to_r8(int width, int height, const uint8_t *blocks, uint8_t *r8_out) {
    if (width <= 0 || height <= 0 || !blocks || !r8_out)
        return false;
    const int bx = (width + 3) / 4;
    const int by = (height + 3) / 4;
    uint8_t r[16];
    for (int ty = 0; ty < by; ty++) {
        const int rows = std::min(4, height - ty * 4);
        for (int tx = 0; tx < bx; tx++) {
            const uint8_t *blk = blocks + (static_cast<size_t>(ty) * bx + tx) * 8;
            decode_bc4_block(blk, r);
            const int cols = std::min(4, width - tx * 4);
            for (int py = 0; py < rows; py++)
                std::memcpy(r8_out + static_cast<size_t>(ty * 4 + py) * width + tx * 4, r + py * 4, cols);
        }
    }
    return true;
}

bool decode_bc5_to_rg8(int width, int height, const uint8_t *blocks, uint8_t *rg8_out) {
    if (width <= 0 || height <= 0 || !blocks || !rg8_out)
        return false;
    const int bx = (width + 3) / 4;
    const int by = (height + 3) / 4;
    uint8_t r[16], g[16];
    for (int ty = 0; ty < by; ty++) {
        const int rows = std::min(4, height - ty * 4);
        for (int tx = 0; tx < bx; tx++) {
            const uint8_t *blk = blocks + (static_cast<size_t>(ty) * bx + tx) * 16;
            decode_bc4_block(blk, r);
            decode_bc4_block(blk + 8, g);
            const int cols = std::min(4, width - tx * 4);
            for (int py = 0; py < rows; py++) {
                uint8_t *dst = rg8_out + (static_cast<size_t>(ty * 4 + py) * width + tx * 4) * 2;
                for (int px = 0; px < cols; px++) {
                    dst[px * 2 + 0] = r[py * 4 + px];
                    dst[px * 2 + 1] = g[py * 4 + px];
                }
            }
        }
    }
    return true;
}

} // namespace zr_dds
