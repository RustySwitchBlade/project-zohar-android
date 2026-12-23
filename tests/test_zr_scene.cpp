/* The scene renderer without a window: a model twin and a texture set twin are built here
 * from their documented layouts, read by the renderer and drawn with known matrices. The
 * checks read pixels back: positions, the snap to sixteenths of a pixel, depth order, the
 * rejection of whole triangles at the clip volume, perspective-correct texturing, texture
 * windows, the UV scroll, vertex colors, the lit variant, fog and the counters.
 * A second model carries the arrays of the skinned and blended programs. Its checks compare
 * the picture with arithmetic that is written out here: the matrix palette of the joints,
 * the sums of point lights and highlights, the reflection coordinates, the face test on
 * stored and on computed normals, and the blend of shape targets.
 * A third model carries random strips through every program the card's vertex stage takes: its
 * frame must give the same picture with the stage on the processor and on the card, and the
 * comparison must find no difference.
 * The backend comes from the second argument: default or vulkan. */
#include "zohar/zlog.h"
#include "zohar/zr.h"
#include "zohar/zr_scene.h"
#include "zohar/zrt.h"
#include "render/services/zr_effects_internal.h"
#include "render/services/zr_vstage.h"
#include "ztest.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

ZrContext *ctx;
std::vector<uint8_t> pixels(ZR_GAME_WIDTH * ZR_GAME_HEIGHT * 4);

/* A triangle counter of the processor's stage. Where the card ran a strip's stage
 * (ZOHAR_VERTEX_STAGE=fast or very_fast), the card decided which of its triangles are kept and
 * the counters leave them out: the check is then that each triangle went to one of the two. */
#define CHECK_DECIDED(s, field, value)                                                                     \
    do {                                                                                                   \
        if ((s).triangles_card == 0 || zr_scene_vertex_stage(ctx) == ZR_VERTEX_STAGE_COMPARE)              \
            ZTEST_CHECK_EQ((s).field, value);                                                              \
        else                                                                                               \
            ZTEST_CHECK_EQ((s).triangles_out + (s).triangles_rejected + (s).triangles_culled +             \
                               (s).triangles_card,                                                         \
                           (s).triangles_in);                                                              \
    } while (0)

const uint32_t kNone = 0xFFFFFFFFu;
const int kBackground[3] = {10, 20, 30};

/* ---- Writers of the twin layouts ---- */

void put_u16(std::vector<uint8_t> &out, size_t at, uint32_t v) {
    out[at] = static_cast<uint8_t>(v);
    out[at + 1] = static_cast<uint8_t>(v >> 8);
}
void put_u32(std::vector<uint8_t> &out, size_t at, uint32_t v) {
    for (int i = 0; i < 4; i++)
        out[at + i] = static_cast<uint8_t>(v >> (i * 8));
}
void put_u64(std::vector<uint8_t> &out, size_t at, uint64_t v) {
    put_u32(out, at, static_cast<uint32_t>(v));
    put_u32(out, at + 4, static_cast<uint32_t>(v >> 32));
}
void put_f32(std::vector<uint8_t> &out, size_t at, float v) {
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    put_u32(out, at, bits);
}

struct TestImage {
    uint32_t width, height;
    /* The window the image was read from. */
    uint32_t base_block, buffer_width, pixel_format, x, y, palette_block;
    std::vector<uint8_t> rgba;
};

/* A texture set twin, version 1: a header of 32 bytes, records of 48 bytes, the pixels. */
std::vector<uint8_t> build_texture_twin(const uint8_t key[16], const std::vector<TestImage> &images) {
    size_t size = 32 + images.size() * 48;
    std::vector<size_t> offsets;
    for (const TestImage &image : images) {
        offsets.push_back(size);
        size += image.rgba.size();
    }
    std::vector<uint8_t> out(size);
    put_u32(out, 0, 0x3158545Au); /* "ZTX1" */
    put_u32(out, 4, 1);
    std::memcpy(&out[8], key, 16);
    put_u32(out, 24, static_cast<uint32_t>(size));
    put_u32(out, 28, static_cast<uint32_t>(images.size()));
    for (size_t i = 0; i < images.size(); i++) {
        const TestImage &image = images[i];
        size_t r = 32 + i * 48;
        put_u16(out, r + 0, image.width);
        put_u16(out, r + 2, image.height);
        put_u32(out, r + 4, 3); /* RGBA */
        put_u32(out, r + 8, 0);
        put_u32(out, r + 12, 2);
        put_u64(out, r + 16, offsets[i]);
        put_u64(out, r + 24, 0);
        put_u32(out, r + 32, image.base_block);
        put_u16(out, r + 36, image.buffer_width);
        put_u16(out, r + 38, image.pixel_format);
        put_u16(out, r + 40, image.x);
        put_u16(out, r + 42, image.y);
        put_u32(out, r + 44, image.palette_block);
        std::memcpy(&out[offsets[i]], image.rgba.data(), image.rgba.size());
    }
    return out;
}

struct TestVertex {
    float x, y, z, s, t;
    float normal[3];
    float color[4]; /* written as floats or as bytes, by the block's layout */
};

struct TestMaterial {
    bool textured = false;
    uint32_t base_block = 0, buffer_width = 1, log2_width = 0, log2_height = 0;
    uint32_t wrap = 1; /* both directions: 0 repeat, 1 clamp, 2 clamp to a region, 3 repeat a region */
    uint32_t x = 0, y = 0, width = 0, height = 0;
    uint32_t filter = 0;
    float color[4] = {1, 1, 1, 0};
    float alpha_scale = 1;
    uint32_t vertex_format = 0;   /* the console's vertex-format word, in a twin of version 7 */
    uint32_t bound_image = kNone; /* the image of the test set, for the binding */
    /* A second register set (the reflection window) with the same window as the first, of the
     * image second_image of the test set. */
    bool second = false;
    uint32_t second_image = kNone;
    /* A texture animation, in a twin of version 3 or later: the materials of its frames. */
    uint32_t frame_first = 0, frame_count = 0;
};

struct TestBlock {
    const char *name;
    bool float_layout; /* normals and float colors, else byte colors */
    bool signed_bytes;
    uint32_t family, variant;
    std::vector<std::pair<uint32_t, std::vector<TestVertex>>> runs; /* material and strip */
    float uv_scroll[4] = {0, 0, 0, 0};
    float multiply_color[4] = {1, 1, 1, 1};
};

/* A model twin, version 2: a header of 0x108 bytes with a table of 16 sections. Of version 3 the
 * material record has 0x140 bytes, with the frames of a texture animation. With emboss vectors
 * (9 per vertex) a twin of version 7: a header of 0x110 bytes, 17 sections, the longer material
 * record of 0x160 bytes. */
std::vector<uint8_t> build_model_twin(const uint8_t key[16], const std::vector<TestBlock> &blocks,
                                      const std::vector<TestMaterial> &materials, const uint8_t set_key[16],
                                      uint32_t version = 2, const std::vector<float> *emboss = nullptr) {
    if (emboss)
        version = 7;
    const int sections = emboss ? 17 : 16;
    const size_t material_size = emboss ? 0x160 : version == 3 ? 0x140 : 0x100;
    std::vector<uint8_t> section[17];
    uint32_t count[17] = {};
    uint32_t vertex_total = 0, run_total = 0;
    auto grow = [&](int s, size_t bytes) {
        size_t at = section[s].size();
        section[s].resize(at + bytes);
        return at;
    };
    for (const TestBlock &block : blocks) {
        uint32_t block_vertices = 0;
        for (const auto &run : block.runs)
            block_vertices += static_cast<uint32_t>(run.second.size());
        size_t b = grow(0, 0x148);
        std::vector<uint8_t> &out = section[0];
        std::snprintf(reinterpret_cast<char *>(&out[b]), 32, "%s", block.name);
        put_u32(out, b + 0x40, run_total);
        put_u32(out, b + 0x44, static_cast<uint32_t>(block.runs.size()));
        put_u32(out, b + 0x50, vertex_total);
        put_u32(out, b + 0x54, block_vertices);
        /* Array bits: normals 0x1, float colors 0x2, byte colors 0x4, signed 0x8. */
        put_u32(out, b + 0x58, block.float_layout ? 0x3u : block.signed_bytes ? 0xCu : 0x4u);
        for (int k = 0; k < 8; k++)
            put_u32(out, b + 0x5C + k * 4, kNone);
        if (block.float_layout) {
            put_u32(out, b + 0x5C, count[6]);
            put_u32(out, b + 0x60, count[7]);
        } else {
            put_u32(out, b + 0x64, count[8]);
        }
        put_u32(out, b + 0x80, block.family);
        put_u32(out, b + 0x84, 5);
        put_u32(out, b + 0x88, block.variant);
        put_u32(out, b + 0x9C, block.float_layout ? 0x81u : 0x11u);
        put_u32(out, b + 0xA0, 1);
        put_u16(out, b + 0xA4, 1);
        for (int k = 0; k < 4; k++) {
            put_f32(out, b + 0x124 + k * 4, block.uv_scroll[k]);
            put_f32(out, b + 0x134 + k * 4, block.multiply_color[k]);
        }
        count[0]++;
        for (const auto &run : block.runs) {
            size_t r = grow(1, 12);
            put_u32(section[1], r, run.first);
            put_u32(section[1], r + 4, vertex_total);
            put_u32(section[1], r + 8, static_cast<uint32_t>(run.second.size()));
            count[1]++;
            run_total++;
            for (const TestVertex &v : run.second) {
                size_t p = grow(4, 16);
                put_f32(section[4], p, v.x);
                put_f32(section[4], p + 4, v.y);
                put_f32(section[4], p + 8, v.z);
                put_f32(section[4], p + 12, v.s);
                put_f32(section[5], grow(5, 4), v.t);
                count[4]++;
                count[5]++;
                vertex_total++;
                if (block.float_layout) {
                    size_t n = grow(6, 12);
                    for (int k = 0; k < 3; k++)
                        put_f32(section[6], n + k * 4, v.normal[k]);
                    size_t c = grow(7, 16);
                    for (int k = 0; k < 4; k++)
                        put_f32(section[7], c + k * 4, v.color[k]);
                    count[6]++;
                    count[7]++;
                } else {
                    size_t c = grow(8, 4);
                    for (int k = 0; k < 4; k++)
                        section[8][c + k] = static_cast<uint8_t>(v.color[k]);
                    count[8]++;
                }
            }
        }
    }
    for (const TestMaterial &m : materials) {
        size_t at = grow(2, material_size);
        std::vector<uint8_t> &out = section[2];
        put_u32(out, at + 4, kNone);
        put_u32(out, at + 20, kNone);
        put_u32(out, at + 0x68 + 4, kNone);
        put_u32(out, at + 0x68 + 20, kNone);
        auto window = [&](size_t w, uint32_t image) {
            put_u32(out, w + 0, 1);
            put_u32(out, w + 4, image);
            put_u32(out, w + 8, m.base_block);
            put_u32(out, w + 12, m.buffer_width);
            put_u32(out, w + 16, 0); /* 32-bit pixels */
            put_u32(out, w + 24, m.log2_width);
            put_u32(out, w + 28, m.log2_height);
            put_u32(out, w + 32, m.wrap);
            put_u32(out, w + 36, m.wrap);
            put_u32(out, w + 56, m.x);
            put_u32(out, w + 60, m.y);
            put_u32(out, w + 64, m.width);
            put_u32(out, w + 68, m.height);
            put_u32(out, w + 72, m.filter);
            put_u32(out, w + 76, 1); /* the texture's alpha takes part */
            put_u32(out, w + 80, 0); /* modulate */
            put_u32(out, w + 100, 1);
        };
        if (m.textured)
            window(at, m.bound_image);
        if (m.second)
            window(at + 0x68, m.second_image);
        put_u32(out, at + 0xD0, m.textured ? 1 : 0);
        for (int k = 0; k < 4; k++)
            put_f32(out, at + 0xD8 + k * 4, m.color[k]);
        put_f32(out, at + 0xFC, m.alpha_scale);
        if (material_size >= 0x140) {
            put_u32(out, at + 0x120, m.frame_first);
            put_u32(out, at + 0x124, m.frame_count);
        }
        if (material_size >= 0x160)
            put_u32(out, at + 0x15C, m.vertex_format);
        count[2]++;
    }
    /* One part: the matrices A and B, both the identity. */
    for (int i = 0; i < 2; i++) {
        size_t at = grow(3, 64);
        for (int k = 0; k < 4; k++)
            put_f32(section[3], at + k * 20, 1.0f);
        count[3]++;
    }
    /* One binding with a pair of images per material. */
    if (set_key) {
        size_t at = grow(14, 24);
        std::memcpy(&section[14][at], set_key, 16);
        put_u32(section[14], at + 16, 1);
        put_u32(section[14], at + 20, 0);
        count[14]++;
        for (const TestMaterial &m : materials) {
            size_t pair = grow(15, 8);
            put_u32(section[15], pair, m.textured ? m.bound_image : kNone);
            put_u32(section[15], pair + 4, m.second ? m.second_image : kNone);
            count[15]++;
        }
    }

    if (emboss) {
        for (float value : *emboss)
            put_f32(section[16], grow(16, 4), value);
        count[16] = static_cast<uint32_t>(emboss->size() / 9);
    }
    std::vector<uint8_t> out(emboss ? 0x110 : 0x108);
    put_u32(out, 0, 0x31444D5Au); /* "ZMD1" */
    put_u32(out, 4, version);
    std::memcpy(&out[8], key, 16);
    put_u32(out, 0x1C, count[0]);
    put_u32(out, 0x20, count[1]);
    put_u32(out, 0x24, count[2]);
    put_u32(out, 0x28, vertex_total);
    put_u32(out, 0x2C, 1);
    put_u32(out, 0x30, 0);
    put_f32(out, 0x58 + 12, 1.0f);
    std::snprintf(reinterpret_cast<char *>(&out[0x68]), 32, "/test");
    for (int s = 0; s < sections; s++) {
        while (out.size() % 4)
            out.push_back(0);
        put_u32(out, 0x88 + s * 8, static_cast<uint32_t>(out.size()));
        put_u32(out, 0x88 + s * 8 + 4, count[s]);
        out.insert(out.end(), section[s].begin(), section[s].end());
    }
    while (out.size() % 4)
        out.push_back(0);
    put_u32(out, 0x18, static_cast<uint32_t>(out.size()));
    return out;
}

/* ---- Views and pixels ---- */

/* A view in which a position is a pixel position: clip space spans the 512 pixels of the
 * picture's width in both directions, so a vertex beyond the left or right edge is outside
 * the clip volume. z runs from -1, the nearest, to 1. */
ZrViewParams pixel_view() {
    ZrViewParams view = {};
    view.clip_matrix[0] = 1.0f / 256;
    view.clip_matrix[5] = 1.0f / 256;
    view.clip_matrix[10] = 1;
    view.clip_matrix[12] = -1;
    view.clip_matrix[13] = -224.0f / 256;
    view.clip_matrix[15] = 1;
    for (int i = 0; i < 4; i++)
        view.camera.view[i * 5] = 1;
    view.screen_scale[0] = 256;
    view.screen_scale[1] = 256;
    view.screen_scale[2] = -8000000;
    view.screen_offset[0] = 2048;
    view.screen_offset[1] = 2048;
    view.screen_offset[2] = 8000000;
    view.draw_origin[0] = 1792;
    view.draw_origin[1] = 1824;
    view.fog_params[1] = 255;
    view.fog_params[2] = 255;
    return view;
}

void read() {
    ZTEST_CHECK_EQ(zr_target_read(ctx, 0, 0, ZR_GAME_WIDTH, ZR_GAME_HEIGHT, pixels.data()), Z_OK);
}

bool near(int x, int y, double r, double g, double b, int tolerance = 2) {
    const uint8_t *p = &pixels[(y * ZR_GAME_WIDTH + x) * 4];
    bool ok = std::fabs(p[0] - r) <= tolerance && std::fabs(p[1] - g) <= tolerance && std::fabs(p[2] - b) <= tolerance;
    if (!ok)
        std::fprintf(stderr, "  pixel (%d,%d) is %d %d %d, expected %.1f %.1f %.1f\n", x, y, p[0], p[1], p[2], r, g, b);
    return ok;
}

bool background(int x, int y) {
    return near(x, y, kBackground[0], kBackground[1], kBackground[2], 0);
}

ZrFrame *begin_frame() {
    ZrFrame *f = zr_frame_begin(ctx);
    zr_clear(f, 1, 1, 10u | 20u << 8 | 30u << 16);
    return f;
}

TestVertex vertex(float x, float y, float z, float r, float g, float b, float a = 128, float s = 0, float t = 0) {
    return TestVertex{x, y, z, s, t, {0, 0, 1}, {r, g, b, a}};
}

/* Blocks of the test model, by index. */
enum {
    kBlockTriangle, /* one flat triangle with byte colors */
    kBlockSnap,     /* a triangle whose left edge lies a fraction of a sixteenth right of a pixel */
    kBlockNear,     /* two overlapping triangles at different depths */
    kBlockFar,
    kBlockStrip,        /* a strip with one vertex outside the clip volume */
    kBlockPerspective,  /* a textured quad for a view with a varying w */
    kBlockWindow,       /* a quad textured from a clamped region */
    kBlockScroll,       /* a quad with a repeated texture */
    kBlockSigned,       /* byte colors that the original widens with their sign */
    kBlockLit,          /* float layout with normals */
    kBlockTwoMaterials, /* two runs with different materials */
    kBlockCount
};

void quad(std::vector<TestVertex> &out, float x0, float y0, float x1, float y1, float s0, float s1) {
    out.push_back(vertex(x0, y0, 0, 128, 128, 128, 128, s0, 0));
    out.push_back(vertex(x0, y1, 0, 128, 128, 128, 128, s0, 1));
    out.push_back(vertex(x1, y0, 0, 128, 128, 128, 128, s1, 0));
    out.push_back(vertex(x1, y1, 0, 128, 128, 128, 128, s1, 1));
}

/* ---- A second model for the skinned, lit and blended programs ---- */

/* One strip with every array a block can have. Empty arrays are left out of the twin. */
struct FeatureBlock {
    const char *name = "";
    bool map_layout = false; /* byte colors, else normals and float colors */
    uint32_t family = ZR_FAMILY_PLAIN, variant = ZR_VARIANT_LIGHT, joint_mode = 0, material = 0;
    std::vector<TestVertex> vertices;
    std::vector<float> face_normals;     /* 3 per vertex */
    std::vector<uint8_t> joint_indices;  /* 4 per vertex */
    std::vector<float> joint_weights;    /* 4 per vertex */
    std::vector<float> morph;            /* 4 per quadword */
    std::vector<uint8_t> normal_indices; /* 1 per vertex */
    uint32_t morph_quadwords = 0;
    bool morph_enabled = false;
    uint8_t shape_kind = 0;
};

struct FeatureMaterial {
    float color[4] = {1, 1, 1, 0};
    float specular[4] = {0, 0, 0, 0};
    float exponent = 0;
    bool reflection = false; /* a reflection window: image 0 of the set, 4 x 1 texels */
};

std::vector<uint8_t> build_feature_twin(const uint8_t key[16], const std::vector<FeatureBlock> &blocks,
                                        const std::vector<FeatureMaterial> &materials, const uint8_t set_key[16]) {
    std::vector<uint8_t> section[16];
    uint32_t count[16] = {};
    uint32_t vertex_total = 0;
    auto grow = [&](int s, size_t bytes) {
        size_t at = section[s].size();
        section[s].resize(at + bytes);
        return at;
    };
    auto floats = [&](int s, const std::vector<float> &values) {
        for (float v : values)
            put_f32(section[s], grow(s, 4), v);
    };
    for (const FeatureBlock &block : blocks) {
        uint32_t n = static_cast<uint32_t>(block.vertices.size());
        size_t b = grow(0, 0x148);
        std::vector<uint8_t> &out = section[0];
        std::snprintf(reinterpret_cast<char *>(&out[b]), 32, "%s", block.name);
        put_u32(out, b + 0x40, count[1]);
        put_u32(out, b + 0x44, 1);
        put_u32(out, b + 0x48, block.morph_enabled ? 0x400u : 0u);
        put_u32(out, b + 0x4C, block.joint_mode);
        put_u32(out, b + 0x50, vertex_total);
        put_u32(out, b + 0x54, n);
        uint32_t arrays = block.map_layout ? 0x4u : 0x3u;
        arrays |= block.normal_indices.empty() ? 0 : 0x10u;
        arrays |= block.face_normals.empty() ? 0 : 0x20u;
        arrays |= block.joint_indices.empty() ? 0 : 0x40u;
        arrays |= block.morph.empty() ? 0 : 0x80u;
        put_u32(out, b + 0x58, arrays);
        /* Where the block starts in the sections 6 to 13. */
        const uint32_t starts[8] = {count[6], count[7], count[8], count[9], count[10], count[11], count[12], count[13]};
        const uint32_t bits[8] = {0x1, 0x2, 0x4, 0x10, 0x20, 0x40, 0x40, 0x80};
        for (int k = 0; k < 8; k++)
            put_u32(out, b + 0x5C + k * 4, (arrays & bits[k]) ? starts[k] : kNone);
        put_u32(out, b + 0x7C, block.morph_quadwords);
        put_u32(out, b + 0x80, block.family);
        put_u32(out, b + 0x84, block.joint_mode ? 4 : 5);
        put_u32(out, b + 0x88, block.variant);
        put_u32(out, b + 0x9C, block.map_layout ? 0x10u : 0x80u);
        put_u32(out, b + 0xA0, 3);
        put_u16(out, b + 0xA4, 1);
        put_u16(out, b + 0xA6, 3);
        put_u16(out, b + 0xA8, 4);
        for (int k = 0; k < 4; k++)
            put_f32(out, b + 0x134 + k * 4, 1.0f);
        out[b + 0x147] = block.shape_kind;
        count[0]++;
        size_t r = grow(1, 12);
        put_u32(section[1], r, block.material);
        put_u32(section[1], r + 4, vertex_total);
        put_u32(section[1], r + 8, n);
        count[1]++;
        for (const TestVertex &v : block.vertices) {
            floats(4, {v.x, v.y, v.z, v.s});
            floats(5, {v.t});
            count[4]++;
            count[5]++;
            vertex_total++;
            if (block.map_layout) {
                size_t c = grow(8, 4);
                for (int k = 0; k < 4; k++)
                    section[8][c + k] = static_cast<uint8_t>(v.color[k]);
                count[8]++;
            } else {
                floats(6, {v.normal[0], v.normal[1], v.normal[2]});
                floats(7, {v.color[0], v.color[1], v.color[2], v.color[3]});
                count[6]++;
                count[7]++;
            }
        }
        section[9].insert(section[9].end(), block.normal_indices.begin(), block.normal_indices.end());
        count[9] += static_cast<uint32_t>(block.normal_indices.size());
        floats(10, block.face_normals);
        count[10] += static_cast<uint32_t>(block.face_normals.size() / 3);
        section[11].insert(section[11].end(), block.joint_indices.begin(), block.joint_indices.end());
        count[11] += static_cast<uint32_t>(block.joint_indices.size() / 4);
        floats(12, block.joint_weights);
        count[12] += static_cast<uint32_t>(block.joint_weights.size() / 4);
        floats(13, block.morph);
        count[13] += static_cast<uint32_t>(block.morph.size() / 4);
    }
    for (const FeatureMaterial &m : materials) {
        size_t at = grow(2, 0x100);
        std::vector<uint8_t> &out = section[2];
        put_u32(out, at + 4, kNone);
        put_u32(out, at + 20, kNone);
        put_u32(out, at + 0x68 + 4, kNone);
        put_u32(out, at + 0x68 + 20, kNone);
        if (m.reflection) {
            size_t w = at + 0x68;
            put_u32(out, w + 0, 1);
            put_u32(out, w + 4, 0);
            put_u32(out, w + 12, 1);
            put_u32(out, w + 24, 2); /* 4 texels wide */
            put_u32(out, w + 28, 0); /* 1 high */
            put_u32(out, w + 32, 1);
            put_u32(out, w + 36, 1);
            put_u32(out, w + 64, 4);
            put_u32(out, w + 68, 1);
            put_u32(out, w + 76, 1);
        }
        for (int k = 0; k < 4; k++) {
            put_f32(out, at + 0xD8 + k * 4, m.color[k]);
            put_f32(out, at + 0xE8 + k * 4, m.specular[k]);
        }
        put_f32(out, at + 0xF8, m.exponent);
        put_f32(out, at + 0xFC, 1.0f);
        count[2]++;
    }
    /* One part and two joints: the arrays A and B, then C and D, all the identity. */
    for (int i = 0; i < 6; i++) {
        size_t at = grow(3, 64);
        for (int k = 0; k < 4; k++)
            put_f32(section[3], at + k * 20, 1.0f);
        count[3]++;
    }
    size_t binding = grow(14, 24);
    std::memcpy(&section[14][binding], set_key, 16);
    put_u32(section[14], binding + 16, 1);
    count[14]++;
    for (const FeatureMaterial &m : materials) {
        size_t pair = grow(15, 8);
        put_u32(section[15], pair, kNone);
        put_u32(section[15], pair + 4, m.reflection ? 0 : kNone);
        count[15]++;
    }

    std::vector<uint8_t> out(0x108);
    put_u32(out, 0, 0x31444D5Au);
    put_u32(out, 4, 2);
    std::memcpy(&out[8], key, 16);
    put_u32(out, 0x1C, count[0]);
    put_u32(out, 0x20, count[1]);
    put_u32(out, 0x24, count[2]);
    put_u32(out, 0x28, vertex_total);
    put_u32(out, 0x2C, 1);
    put_u32(out, 0x30, 2);
    std::snprintf(reinterpret_cast<char *>(&out[0x68]), 32, "/features");
    for (int s = 0; s < 16; s++) {
        while (out.size() % 4)
            out.push_back(0);
        put_u32(out, 0x88 + s * 8, static_cast<uint32_t>(out.size()));
        put_u32(out, 0x88 + s * 8 + 4, count[s]);
        out.insert(out.end(), section[s].begin(), section[s].end());
    }
    while (out.size() % 4)
        out.push_back(0);
    put_u32(out, 0x18, static_cast<uint32_t>(out.size()));
    return out;
}

/* ---- Reference arithmetic, written apart from the renderer ---- */

struct V3 {
    double x, y, z;
};
V3 operator+(V3 a, V3 b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
V3 operator-(V3 a, V3 b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
V3 operator*(V3 a, double k) {
    return {a.x * k, a.y * k, a.z * k};
}
double dot(V3 a, V3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
V3 cross(V3 a, V3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
V3 unit(V3 a) {
    return a * (1.0 / std::sqrt(dot(a, a)));
}

/* A point, or with w = 0 a direction, as a row vector through a matrix. */
V3 through(V3 p, const float *m, double w) {
    return {p.x * m[0] + p.y * m[4] + p.z * m[8] + w * m[12], p.x * m[1] + p.y * m[5] + p.z * m[9] + w * m[13],
            p.x * m[2] + p.y * m[6] + p.z * m[10] + w * m[14]};
}

/* The matrix palette: the sum over the joints of weight times the vector through the
 * joint's matrix. */
V3 palette(V3 p, const float *matrices, const int *joints, const double *weights, int count, double w) {
    V3 sum = {0, 0, 0};
    for (int k = 0; k < count; k++)
        sum = sum + through(p, matrices + joints[k] * 16, w) * weights[k];
    return sum;
}

/* What the color conversion leaves of a lane: cut to a whole number, at most the limit. */
double lane(double value, double limit = 255) {
    return std::floor(value > limit ? limit : value);
}

void identity(float *m) {
    std::memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1;
}

std::vector<TestVertex> square(float x0, float y0, float x1, float y1, float grey = 128) {
    std::vector<TestVertex> out;
    out.push_back(vertex(x0, y0, 0, grey, grey, grey));
    out.push_back(vertex(x0, y1, 0, grey, grey, grey));
    out.push_back(vertex(x1, y0, 0, grey, grey, grey));
    out.push_back(vertex(x1, y1, 0, grey, grey, grey));
    return out;
}

std::vector<TestVertex> corner(float grey) {
    std::vector<TestVertex> out;
    out.push_back(vertex(100, 100, 0, grey, grey, grey));
    out.push_back(vertex(100, 200, 0, grey, grey, grey));
    out.push_back(vertex(200, 100, 0, grey, grey, grey));
    return out;
}

/* Blocks of the second model. */
enum {
    kSkinTwo,     /* two joints per vertex with different weights on the two columns */
    kSkinOne,     /* one joint, with a weight that the program does not read */
    kSkinFour,    /* up to four joints, with an entry after the end of the list */
    kSkinLit,     /* two joints of which one turns the normal */
    kPoint,       /* float layout under a point light */
    kPointMap,    /* map layout with normal indices under a point light */
    kSpecular,    /* a highlight */
    kReflection,  /* a reflection map */
    kFace,        /* stored face normals, one triangle each way */
    kFaceSkin,    /* a skinned strip for the face test on its own positions */
    kShape,       /* shape targets for positions and normals */
    kShapeColor,  /* shape targets for colors */
    kOutside,     /* a triangle with a vertex outside the clip volume */
    kSpecularDim, /* a highlight on vertex colors of 64 */
    kWide,        /* a highlight block whose normals the converter wrote wide */
    kSkinSlant,   /* two joints, normals that lean toward x */
    kSlant,       /* float layout, normals that lean toward x */
    kMapPlain,    /* map layout without normal indices */
    kFlatLit,     /* a lit quad with one normal and vertex colors that differ */
    kCurveLit,    /* a lit quad whose normals turn 60 degrees from its left edge to its right */
    kFeatureCount
};

} // namespace

/* Counts the failed assertions of the check that the stage runs in the console's float mode. */
/* The camera history of the views: a camera follows on from the same camera id in the frame
 * before unless the caller's cut count changed, it turned, moved or zoomed too far, or frames
 * without it came between. */
void camera_history() {
    auto camera_view = [](uint32_t id, uint32_t cut, float yaw, float x, float tan_half_fov) {
        ZrViewParams v = pixel_view();
        v.camera.id = id;
        v.camera.cut = cut;
        v.camera.flags = ZR_VIEW_CAMERA_VALID;
        v.camera.tan_half_fov = tan_half_fov;
        v.camera.jump_distance = 1.0f;
        v.camera.position[0] = x;
        /* A turn about y: the third column is the direction the camera looks along, negated. */
        const float c = std::cos(yaw), s = std::sin(yaw);
        float m[16] = {c, 0, s, 0, 0, 1, 0, 0, -s, 0, c, 0, 0, 0, 0, 1};
        std::memcpy(v.camera.view, m, sizeof(m));
        return v;
    };
    /* One frame with these views; the result of zr_scene_view_continues for each. */
    auto frame = [](const std::vector<ZrViewParams> &views) {
        std::vector<int> out;
        ZrFrame *f = zr_frame_begin(ctx);
        for (const ZrViewParams &v : views) {
            zr_scene_begin_view(f, &v);
            out.push_back(zr_scene_view_continues(f));
            zr_scene_end_view(f);
        }
        ZrSceneStats stats;
        zr_scene_stats(f, &stats);
        out.push_back(static_cast<int>(stats.camera_cuts));
        out.push_back(static_cast<int>(stats.camera_cuts_detected));
        zr_frame_submit(f);
        return out;
    };
    using V = std::vector<int>;
    ZTEST_CHECK(frame({camera_view(1, 0, 0, 0, 0.36f), camera_view(9, 0, 0, 0, 0.36f)}) == V({0, 0, 2, 0}));
    /* Small moves follow on. Camera 9 cut by the caller. */
    ZTEST_CHECK(frame({camera_view(1, 0, 0.1f, 0.5f, 0.37f), camera_view(9, 1, 0, 0, 0.36f)}) == V({1, 0, 1, 0}));
    /* A turn of 90 degrees, a move of 2, a zoom by half: found by the check. */
    ZTEST_CHECK(frame({camera_view(1, 0, 1.67f, 0.5f, 0.37f)}) == V({0, 1, 1}));
    ZTEST_CHECK(frame({camera_view(1, 0, 1.67f, 2.5f, 0.37f)}) == V({0, 1, 1}));
    ZTEST_CHECK(frame({camera_view(1, 0, 1.67f, 2.5f, 0.18f)}) == V({0, 1, 1}));
    ZTEST_CHECK(frame({camera_view(1, 0, 1.67f, 2.5f, 0.18f)}) == V({1, 0, 0}));
    /* A frame without views between: no history. A view without a camera never follows on. */
    frame({});
    ZTEST_CHECK(frame({camera_view(1, 0, 1.67f, 2.5f, 0.18f), camera_view(0, 0, 0, 0, 0.36f)}) == V({0, 0, 1, 0}));
}

/* Which blocks a view draws: for the camera the caller culled for exactly those it kept, for any
 * other camera those whose sphere reaches into its visible frustum, with every block for a debug
 * view and for a camera without a known projection. The statistics count the decisions and,
 * for the caller's camera, where the scene's own test disagrees with the caller. */
void view_culling() {
    /* A camera at (0, 0, 10) looking along -z, 90 degrees up and down and twice as wide. */
    ZrViewCamera cam = {};
    cam.flags = ZR_VIEW_CAMERA_VALID;
    identity(cam.view);
    cam.view[14] = -10.0f;
    cam.tan_half_fov = 1.0f;
    cam.aspect = 2.0f;
    cam.guard = 8.0f;
    cam.near_z = 1.0f;
    cam.far_z = 100.0f;
    auto in = [&](float x, float y, float z, float r) {
        const float s[4] = {x, y, z, r};
        return zr_scene_sphere_in_view(&cam, s);
    };
    ZTEST_CHECK(in(0, 0, 0, 0.5f) == 1);
    ZTEST_CHECK(in(0, 0, 20, 0.5f) == 0);   /* behind the camera */
    ZTEST_CHECK(in(0, 0, 9.5f, 0.4f) == 0); /* in front of the near plane */
    ZTEST_CHECK(in(0, 0, 9.5f, 0.6f) == 1); /* reaching through it */
    ZTEST_CHECK(in(0, 0, -95, 1.0f) == 0);  /* beyond the far plane */
    /* 10 in front: the visible window is 20 across each way and 10 up and down. */
    ZTEST_CHECK(in(19, 0, 0, 0.5f) == 1);
    ZTEST_CHECK(in(22, 0, 0, 0.5f) == 0);
    ZTEST_CHECK(in(-21, 0, 0, 1.0f) == 1); /* the distance to the side plane is 1 / sqrt(5) */
    ZTEST_CHECK(in(0, 11, 0, 0.5f) == 0);
    ZTEST_CHECK(in(0, -11, 0, 1.0f) == 1);
    /* The guard band is not part of the visible frustum. */
    ZTEST_CHECK(in(0, 30, 0, 0.5f) == 0);
    /* A camera turned half round about y looks along +z. */
    ZrViewCamera turned = cam;
    identity(turned.view);
    turned.view[0] = -1.0f;
    turned.view[10] = -1.0f;
    const float behind[4] = {0, 0, 5, 0.5f}, ahead[4] = {0, 0, -5, 0.5f};
    ZTEST_CHECK(zr_scene_sphere_in_view(&turned, behind) == 1);
    ZTEST_CHECK(zr_scene_sphere_in_view(&turned, ahead) == 0);
    ZrViewCamera unknown = cam;
    unknown.flags = 0;
    ZTEST_CHECK(zr_scene_sphere_in_view(&unknown, ahead) == 1);

    ZrFrame *f = zr_frame_begin(ctx);
    ZrCullBlock inside = {{0, 0, 0, 0.5f}, ZR_CULL_TESTED};
    ZrCullBlock outside = {{0, 0, 20, 0.5f}, ZR_CULL_TESTED | ZR_CULL_BOUNDS};
    ZrCullBlock occluded = {{0, 0, 0, 0.5f}, ZR_CULL_TESTED | ZR_CULL_OCCLUDED};
    ZrCullBlock untested = {{0, 0, 20, 0.5f}, 0};
    ZrViewCamera own = cam, other = cam, all = cam;
    own.flags |= ZR_VIEW_CAMERA_CALLER_CULLS;
    all.flags |= ZR_VIEW_CAMERA_DRAW_ALL;
    /* The caller's camera: its own decision, whatever the test says. */
    ZTEST_CHECK(zr_scene_cull_block(f, &own, &inside) == 1);
    ZTEST_CHECK(zr_scene_cull_block(f, &own, &outside) == 0);
    ZTEST_CHECK(zr_scene_cull_block(f, &own, &occluded) == 0);
    ZTEST_CHECK(zr_scene_cull_block(f, &own, &untested) == 1);
    /* Another camera: the test alone, the occlusion volumes of the caller do not count. */
    ZTEST_CHECK(zr_scene_cull_block(f, &other, &inside) == 1);
    ZTEST_CHECK(zr_scene_cull_block(f, &other, &outside) == 0);
    ZTEST_CHECK(zr_scene_cull_block(f, &other, &occluded) == 1);
    ZTEST_CHECK(zr_scene_cull_block(f, &other, &untested) == 0);
    ZTEST_CHECK(zr_scene_cull_block(f, &all, &outside) == 1);
    ZrSceneStats stats;
    zr_scene_stats(f, &stats);
    ZTEST_CHECK(stats.blocks_given == 9);
    ZTEST_CHECK(stats.blocks_hidden == 4);
    ZTEST_CHECK(stats.cull_kept_by_test[3] == 1); /* the occluded block, which the test keeps */
    ZTEST_CHECK(stats.cull_kept_by_test[1] == 0);
    ZTEST_CHECK(stats.cull_left_by_test_untested == 1);
    ZTEST_CHECK(stats.cull_left_by_test_tested == 0);
    zr_frame_submit(f);
}

/* The notes of the frame before: an item finds its own by its key, its camera, its pass and its
 * place among the items with the same three, whatever entered or left before it. An item that
 * is new is seen from where its camera was, an item whose camera cut has none. */
void history_matches(ZrModel *model, ZrTextureSet *set, uint32_t rigid_block, uint32_t skinned_block) {
    ZrViewParams view = pixel_view();
    view.camera.id = 4242;
    float bones[3 * 16], moved[3 * 16];
    for (int k = 0; k < 3; k++) {
        identity(bones + k * 16);
        identity(moved + k * 16);
    }
    moved[16 + 12] = 5;
    float parts[2][16];
    identity(parts[0]);
    identity(parts[1]);
    parts[1][12] = 30;
    struct Entry {
        uint64_t key;
        int part;
        bool skinned, bones_moved;
    };
    /* One frame with these items; matched, camera only, without, still. */
    auto frame = [&](const ZrViewParams &v, const std::vector<Entry> &entries) {
        std::vector<ZrDrawItem> items(entries.size());
        for (size_t i = 0; i < entries.size(); i++) {
            ZrDrawItem &it = items[i];
            zr_draw_item_default(&it, model, set, entries[i].skinned ? skinned_block : rigid_block);
            it.key = entries[i].key;
            it.part_matrix = parts[entries[i].part];
            if (entries[i].skinned) {
                it.bone_matrices = entries[i].bones_moved ? moved : bones;
                it.bone_count = 3;
            }
        }
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &v);
        zr_scene_draw(f, items.data(), static_cast<int>(items.size()));
        zr_scene_end_view(f);
        ZrSceneStats st;
        zr_scene_stats(f, &st);
        zr_frame_submit(f);
        return std::vector<uint32_t>{st.items_matched, st.items_camera_only, st.items_without_previous, st.items_still};
    };
    using V = std::vector<uint32_t>;
    ZTEST_CHECK(frame(view, {{1, 0, true, false}, {2, 0, false, false}, {3, 1, false, false}}) == V({0, 0, 3, 0}));
    /* 2 left, 3 and 1 came in the other order, 4 is new: seen from where the camera was. */
    ZTEST_CHECK(frame(view, {{3, 1, false, false}, {1, 0, true, false}, {4, 1, false, false}}) == V({2, 1, 0, 3}));
    /* A joint of 1 moved. */
    ZTEST_CHECK(frame(view, {{3, 1, false, false}, {1, 0, true, true}, {4, 1, false, false}}) == V({3, 0, 0, 2}));
    /* 3 moved: its part is another. The camera moved: the new item 5 moves with it. */
    ZrViewParams turned = view;
    turned.clip_matrix[12] += 0.01f;
    ZTEST_CHECK(frame(turned, {{3, 0, false, false}, {1, 0, true, true}, {4, 1, false, false}, {5, 0, false, false}}) ==
                V({3, 1, 0, 0}));
    /* Two items with one key and pass pair by their order. */
    ZTEST_CHECK(frame(turned, {{6, 0, false, false}, {6, 1, false, false}}) == V({0, 2, 0, 2}));
    ZTEST_CHECK(frame(turned, {{6, 0, false, false}, {6, 1, false, false}}) == V({2, 0, 0, 2}));
    /* A cut, and a view without a camera: no positions of the frame before. */
    ZrViewParams cut = turned;
    cut.camera.cut++;
    ZTEST_CHECK(frame(cut, {{6, 0, false, false}, {6, 1, false, false}}) == V({0, 0, 2, 0}));
    ZrViewParams none = cut;
    none.camera.id = 0;
    ZTEST_CHECK(frame(none, {{6, 0, false, false}}) == V({0, 0, 1, 0}));
    ZTEST_CHECK(frame(none, {{6, 0, false, false}}) == V({0, 0, 1, 0}));
}

/* ---- The motion output against the finite difference of screen positions ---- */

float half_float(uint16_t h) {
    const int exponent = (h >> 10) & 31, mantissa = h & 1023;
    const float value = exponent == 0 ? std::ldexp(static_cast<float>(mantissa), -24)
                                      : std::ldexp(static_cast<float>(mantissa | 1024), exponent - 25);
    return (h & 0x8000) ? -value : value;
}

/* The motion output read back: x and y per pixel, in pixels of the target. */
struct MotionPicture {
    int width = 0, height = 0;
    std::vector<uint16_t> lanes;
    bool at(int x, int y, double *mx, double *my) const {
        if (x < 0 || y < 0 || x >= width || y >= height)
            return false;
        const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 2;
        *mx = half_float(lanes[i]);
        *my = half_float(lanes[i + 1]);
        return true;
    }
};

MotionPicture read_motion() {
    MotionPicture m;
    ZTEST_CHECK_EQ(zr_target_read_output(ctx, ZR_GPU_OUTPUT_MOTION, &m.width, &m.height, nullptr), Z_OK);
    m.lanes.assign(static_cast<size_t>(m.width) * static_cast<size_t>(m.height) * 2, 0x7C00);
    ZTEST_CHECK_EQ(zr_target_read_output(ctx, ZR_GPU_OUTPUT_MOTION, nullptr, nullptr, m.lanes.data()), Z_OK);
    return m;
}

/* Where a point of the block's space lands on the drawing space (x and y with their fraction,
 * from the target's top left corner), through the part's matrix and the view. */
V3 screen_of(V3 p, const float *part, const ZrViewParams &v) {
    const V3 world = through(p, part, 1);
    const float *m = v.clip_matrix;
    const double x = world.x * m[0] + world.y * m[4] + world.z * m[8] + m[12];
    const double y = world.x * m[1] + world.y * m[5] + world.z * m[9] + m[13];
    const double w = world.x * m[3] + world.y * m[7] + world.z * m[11] + m[15];
    return {x / w * v.screen_scale[0] + v.screen_offset[0] - v.draw_origin[0],
            y / w * v.screen_scale[1] + v.screen_offset[1] - v.draw_origin[1], 0};
}

/* Compares the motion output inside each triangle of a strip with the finite difference of the
 * strip's screen positions between the frame before and this one, interpolated at the pixel:
 * the pixels near each vertex and at each triangle's middle. scale: target pixels per unit of
 * the drawing space. Returns the number of pixels compared. */
int check_strip(const MotionPicture &m, const std::vector<V3> &before, const std::vector<V3> &now, double scale,
                const char *what) {
    static const double kWeights[4][3] = {
        {1.0 / 3, 1.0 / 3, 1.0 / 3}, {0.8, 0.1, 0.1}, {0.1, 0.8, 0.1}, {0.1, 0.1, 0.8}};
    int compared = 0;
    for (size_t t = 2; t < now.size(); t++) {
        const V3 a = now[t - 2], b = now[t - 1], c = now[t];
        const double area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
        if (std::fabs(area) < 1)
            continue;
        for (const auto &w : kWeights) {
            /* The pixel near the point and the point it samples. */
            const int px = static_cast<int>(std::floor((w[0] * a.x + w[1] * b.x + w[2] * c.x) * scale + 0.5));
            const int py = static_cast<int>(std::floor((w[0] * a.y + w[1] * b.y + w[2] * c.y) * scale + 0.5));
            const double sx = px / scale, sy = py / scale;
            const double la = ((b.x - sx) * (c.y - sy) - (c.x - sx) * (b.y - sy)) / area;
            const double lb = ((c.x - sx) * (a.y - sy) - (a.x - sx) * (c.y - sy)) / area;
            const double lc = 1 - la - lb;
            if (la < 0.02 || lb < 0.02 || lc < 0.02)
                continue;
            const double ex =
                (la * (before[t - 2].x - a.x) + lb * (before[t - 1].x - b.x) + lc * (before[t].x - c.x)) * scale;
            const double ey =
                (la * (before[t - 2].y - a.y) + lb * (before[t - 1].y - b.y) + lc * (before[t].y - c.y)) * scale;
            double mx = 0, my = 0;
            const bool read = m.at(px, py, &mx, &my);
            const bool ok = read && std::fabs(mx - ex) < 0.05 && std::fabs(my - ey) < 0.05;
            if (!ok)
                std::fprintf(stderr, "  %s: motion (%d,%d) is %g %g, the finite difference %g %g\n", what, px, py, mx,
                             my, ex, ey);
            ZTEST_CHECK(ok);
            compared++;
        }
    }
    return compared;
}

/* A model moved, a joint moved, the shape weight changed and a mirrored skinned block moved, then
 * the camera moved, then a new block appeared while the camera moved, then the camera cut: the
 * motion output against the finite difference of the vertices' screen positions. */
void motion_vectors(ZrModel *model, ZrTextureSet *set) {
    if (!zr_gpu_outputs_supported(zr_context_gpu(ctx), 1 << ZR_GPU_OUTPUT_MOTION)) {
        std::printf("no extra outputs on this device: the motion checks are left out\n");
        return;
    }
    /* What the frames change. */
    struct Pose {
        float rigid[16], skin_part[16], skin[3 * 16], shape_part[16], mirror_part[16], mirror[3 * 16], late[16];
        float weight;
    };
    auto translate = [](float *m, float x, float y) {
        identity(m);
        m[12] = x;
        m[13] = y;
    };
    Pose a;
    translate(a.rigid, -80, -60);
    translate(a.skin_part, 150, -60);
    for (int k = 0; k < 3; k++) {
        identity(a.skin + k * 16);
        identity(a.mirror + k * 16);
    }
    translate(a.shape_part, -100, 150);
    /* The mirror turns y over after the joints, the part turns it back. */
    translate(a.mirror_part, 200, 380);
    a.mirror_part[5] = -1;
    a.mirror_part[13] = 50;
    translate(a.late, 280, 150);
    a.weight = 0.25f;
    Pose b = a;
    /* The model turns by 0.05 radians and moves, a joint moves, the shape weight grows, the
     * mirrored block's joint moves. */
    const float turn = 0.05f, cosine = std::cos(turn), sine = std::sin(turn);
    b.rigid[0] = cosine;
    b.rigid[1] = sine;
    b.rigid[4] = -sine;
    b.rigid[5] = cosine;
    b.rigid[12] = -77;
    b.rigid[13] = -66;
    b.skin[32 + 12] = 8;
    b.skin[32 + 13] = 4;
    b.weight = 0.5f;
    b.mirror[12] = 3;
    b.mirror[13] = 2;

    ZrViewParams view = pixel_view();
    view.camera.id = 31337;
    enum { kMoveRigid, kMoveSkin, kMoveShape, kMoveMirror, kMoveLate, kMoveItems };
    auto items_of = [&](const Pose &p, bool late) {
        std::vector<ZrDrawItem> items(late ? kMoveItems : kMoveLate);
        for (size_t i = 0; i < items.size(); i++) {
            static const uint32_t blocks[kMoveItems] = {kFace, kSkinTwo, kShape, kFaceSkin, kFace};
            ZrDrawItem &it = items[i];
            zr_draw_item_default(&it, model, set, blocks[i]);
            it.key = 0x1000 + i;
            it.sides = ZR_SIDES_BOTH;
            it.state.depth_write = 1;
        }
        items[kMoveRigid].part_matrix = p.rigid;
        items[kMoveSkin].part_matrix = p.skin_part;
        items[kMoveSkin].bone_matrices = p.skin;
        items[kMoveSkin].bone_count = 3;
        items[kMoveShape].part_matrix = p.shape_part;
        items[kMoveShape].shape_weight = p.weight;
        items[kMoveMirror].part_matrix = p.mirror_part;
        items[kMoveMirror].bone_matrices = p.mirror;
        items[kMoveMirror].bone_count = 3;
        items[kMoveMirror].flags |= ZR_ITEM_MIRROR_Y;
        items[kMoveMirror].sides = ZR_SIDES_BACK;
        if (late)
            items[kMoveLate].part_matrix = p.late;
        return items;
    };
    auto draw = [&](const ZrViewParams &v, const std::vector<ZrDrawItem> &items) {
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &v);
        zr_scene_draw(f, items.data(), static_cast<int>(items.size()));
        zr_scene_end_view(f);
        zr_frame_submit(f);
        return read_motion();
    };
    /* The screen positions of each block's strip, by the arithmetic of this file. */
    auto strips = [&](const Pose &p, const ZrViewParams &v) {
        std::vector<std::vector<V3>> out(kMoveItems);
        const std::vector<TestVertex> squares = square(100, 100, 200, 200);
        const int joints[2] = {1, 2};
        const double left[2] = {1, 0}, right[2] = {0.25, 0.75};
        for (size_t i = 0; i < squares.size(); i++) {
            const V3 s = {squares[i].x, squares[i].y, 0};
            out[kMoveRigid].push_back(screen_of(s, p.rigid, v));
            out[kMoveSkin].push_back(screen_of(palette(s, p.skin, joints, i < 2 ? left : right, 2, 1), p.skin_part, v));
            /* The second target of each pair lies 100 further right: the weight moves the square. */
            out[kMoveShape].push_back(screen_of({s.x + 100 * p.weight, s.y, 0}, p.shape_part, v));
            V3 m = through(s, p.mirror, 1);
            m.y = -m.y;
            out[kMoveMirror].push_back(screen_of(m, p.mirror_part, v));
            out[kMoveLate].push_back(screen_of(s, p.late, v));
        }
        return out;
    };
    auto compare = [&](const MotionPicture &m, const std::vector<std::vector<V3>> &before,
                       const std::vector<std::vector<V3>> &now, int count, double scale) {
        static const char *const names[kMoveItems] = {"model", "joint", "shape", "mirror", "new block"};
        for (int i = 0; i < count; i++)
            ZTEST_CHECK(check_strip(m, before[i], now[i], scale, names[i]) >= 6);
    };

    /* The first frame of the camera: no motion. */
    draw(view, items_of(a, false));
    /* The model, the joint, the shape weight and the mirrored joint move. */
    MotionPicture m = draw(view, items_of(b, false));
    compare(m, strips(a, view), strips(b, view), kMoveLate, 1);
    /* The camera moves 2 pixels right and 1 down: everything moves with it. */
    ZrViewParams moved = view;
    moved.clip_matrix[12] += 2.0f / 256;
    moved.clip_matrix[13] += 1.0f / 256;
    m = draw(moved, items_of(b, false));
    compare(m, strips(b, view), strips(b, moved), kMoveLate, 1);
    /* A block the frame before did not have, while the camera moves on: seen from where the
     * camera was. */
    ZrViewParams further = moved;
    further.clip_matrix[12] += 3.0f / 256;
    m = draw(further, items_of(b, true));
    compare(m, strips(b, moved), strips(b, further), kMoveItems, 1);
    /* A cut: no motion. */
    ZrViewParams cut = further;
    cut.camera.cut++;
    cut.clip_matrix[12] += 10.0f / 256;
    m = draw(cut, items_of(b, true));
    compare(m, strips(b, cut), strips(b, cut), kMoveItems, 1);
    /* At twice the resolution the motion is in the target's pixels. */
    zr_context_set_resolution(ctx, ZR_GAME_WIDTH * 2, ZR_GAME_HEIGHT * 2);
    draw(cut, items_of(a, true));
    m = draw(cut, items_of(b, true));
    ZTEST_CHECK_EQ(m.width, ZR_GAME_WIDTH * 2);
    compare(m, strips(a, cut), strips(b, cut), kMoveItems, 2);
    zr_context_set_resolution(ctx, 0, 0);

    /* ---- The frame's offset of the scene's vertices ---- */
    /* The same two frames with a 2D sprite, without an offset and with one of 3 pixels right and 2
     * down: the scene moves by it, the sprite does not, and the motion leaves it out. */
    auto with_sprite = [&](const Pose &p, std::vector<uint8_t> &picture, float offset_x, float offset_y) {
        ZrFrame *f = begin_frame();
        float offset[2] = {-1, -1};
        zr_frame_jitter(f, offset);
        ZTEST_CHECK(offset[0] == offset_x && offset[1] == offset_y);
        zr_scene_begin_view(f, &cut);
        const std::vector<ZrDrawItem> items = items_of(p, false);
        zr_scene_draw(f, items.data(), static_cast<int>(items.size()));
        zr_scene_end_view(f);
        ZrState state;
        zr_state_default(&state);
        zr_2d_set_state(f, &state);
        const Zr2dVertex corners[2] = {{440 * 16, 20 * 16, 0, 0x80204080u, 0, 0, 1, 255},
                                       {500 * 16, 80 * 16, 0, 0x80204080u, 1, 1, 1, 255}};
        zr_2d_sprite(f, corners);
        zr_frame_submit(f);
        read();
        picture = pixels;
        return read_motion();
    };
    std::vector<uint8_t> plain, offset;
    with_sprite(a, plain, 0, 0);
    const MotionPicture still = with_sprite(b, plain, 0, 0);
    zr_context_set_jitter(ctx, 3, 2);
    with_sprite(a, offset, 3, 2);
    const MotionPicture shifted = with_sprite(b, offset, 3, 2);
    zr_context_set_jitter(ctx, 0, 0);
    auto moved_by = [](std::vector<std::vector<V3>> strips_of, double dx, double dy) {
        for (std::vector<V3> &strip : strips_of)
            for (V3 &v : strip) {
                v.x += dx;
                v.y += dy;
            }
        return strips_of;
    };
    compare(still, strips(a, cut), strips(b, cut), kMoveLate, 1);
    compare(shifted, moved_by(strips(a, cut), 3, 2), moved_by(strips(b, cut), 3, 2), kMoveLate, 1);
    /* Around the turned model: where its edge makes the pixel 3 right and 2 down another, the
     * picture with the offset has there what the picture without has here. */
    int edges = 0, moved_pixels = 0, same = 0;
    for (int y = 20; y < 160; y++)
        for (int x = 4; x < 140; x++) {
            const size_t from = (static_cast<size_t>(y) * ZR_GAME_WIDTH + x) * 4,
                         to = (static_cast<size_t>(y + 2) * ZR_GAME_WIDTH + x + 3) * 4;
            if (std::memcmp(&plain[from], &plain[to], 4) == 0)
                continue;
            edges++;
            moved_pixels += std::memcmp(&plain[from], &offset[to], 4) == 0 ? 1 : 0;
        }
    ZTEST_CHECK(edges > 200);
    ZTEST_CHECK(moved_pixels > edges * 9 / 10);
    for (int y = 20; y < 80; y++)
        for (int x = 440; x < 500; x++) {
            const size_t at = (static_cast<size_t>(y) * ZR_GAME_WIDTH + x) * 4;
            same += std::memcmp(&plain[at], &offset[at], 4) == 0 ? 1 : 0;
        }
    ZTEST_CHECK_EQ(same, 60 * 60);
}

/* ---- Where the vertices lie in the world and which way they face ---- */

/* The ZrGpuSurface of the vertices of one item drawn alone in a frame, as the stage in use gives
 * them: from the frame's stream on the processor (the vertices of its drawn strips, in order),
 * from the card's output on the card (every vertex of its runs, in order). */
std::vector<ZrGpuSurface> surface_of(const ZrDrawItem &item, const ZrViewParams &view) {
    std::vector<ZrGpuSurface> out;
    ZrFrame *f = begin_frame();
    zr_scene_begin_view(f, &view);
    zr_scene_draw(f, &item, 1);
    zr_scene_end_view(f);
    const int stage = zr_scene_vertex_stage(ctx);
    if (stage == ZR_VERTEX_STAGE_PRECISE || stage == ZR_VERTEX_STAGE_COMPARE) {
        size_t count = 0;
        const ZrGpuSurface *s = zr_frame_surface(f, &count);
        out.assign(s, s + count);
    }
    const uint32_t card_vertices = stage == ZR_VERTEX_STAGE_PRECISE ? 0 : zr_frame_vstage(f)->vertices;
    zr_frame_submit(f);
    zr_scene_settle(ctx);
    if (card_vertices && stage != ZR_VERTEX_STAGE_COMPARE) {
        out.resize(card_vertices);
        ZrGpuBuffer *buffer = zr_vstage::surface_buffer(zr_frame_vstage_context(ctx));
        ZTEST_CHECK_EQ(
            zr_gpu_buffer_read(zr_context_gpu(ctx), buffer, 0, card_vertices * sizeof(ZrGpuSurface), out.data()), Z_OK);
    }
    return out;
}

/* The world stream of a lit block under a part with a scale, of a skinned block with a joint
 * that turns its normals, of a map block with normal indices (one of them past the table) under
 * a world matrix apart from its part matrix, of a map block without normals, and of a mirrored
 * skinned block: against arithmetic written out here, on every stage. */
void surface_streams(ZrModel *model, ZrTextureSet *set, const std::vector<FeatureBlock> &blocks) {
    const ZrViewParams view = pixel_view();
    float scaled[16], moved[16], lifted[16], flip[16], bones[3 * 16];
    identity(scaled);
    scaled[0] = 2;
    scaled[12] = 10;
    scaled[13] = 20;
    identity(moved);
    moved[12] = 2;
    moved[13] = 3;
    identity(lifted);
    lifted[14] = 7;
    /* The mirror turns y over after the joints, the part turns it back. */
    identity(flip);
    flip[5] = -1;
    flip[13] = 50;
    for (int k = 0; k < 3; k++)
        identity(bones + k * 16);
    /* Joint 1 turns a quarter about z and moves 300 right: x becomes 300 - y, y becomes x. */
    float *turn = bones + 16;
    turn[0] = 0;
    turn[1] = 1;
    turn[4] = -1;
    turn[5] = 0;
    turn[12] = 300;
    struct Case {
        const char *name;
        uint32_t block;
        const float *part, *world;
        bool skinned, mirror;
    };
    const Case cases[] = {{"lit under a scale", kSlant, scaled, nullptr, false, false},
                          {"skinned", kSkinSlant, moved, nullptr, true, false},
                          {"map with normal indices", kPointMap, nullptr, lifted, false, false},
                          {"map without normals", kMapPlain, moved, nullptr, false, false},
                          {"mirrored", kSkinSlant, flip, nullptr, true, true}};
    const float *table = zr_scene_normal_table();
    const int stage_before = zr_scene_vertex_stage(ctx);
    for (int stage : {ZR_VERTEX_STAGE_PRECISE, ZR_VERTEX_STAGE_FAST, ZR_VERTEX_STAGE_VERY_FAST}) {
        if (zr_scene_set_vertex_stage(ctx, stage, 0) != stage)
            continue;
        for (const Case &c : cases) {
            const FeatureBlock &b = blocks[c.block];
            /* The expected position after the joints and the mirror, and the normal. */
            std::vector<V3> positions, normals;
            std::vector<int> kinds;
            for (size_t i = 0; i < b.vertices.size(); i++) {
                const TestVertex &v = b.vertices[i];
                V3 p = {v.x, v.y, v.z}, n = {v.normal[0], v.normal[1], v.normal[2]};
                int kind = ZR_GPU_NORMAL_VERTEX;
                if (c.skinned) {
                    const int joints[2] = {1, 2};
                    const double w[2] = {b.joint_weights[i * 4], b.joint_weights[i * 4 + 1]};
                    p = palette(p, bones, joints, w, 2, 1);
                    n = palette(n, bones, joints, w, 2, 0);
                }
                if (b.map_layout) {
                    const uint8_t index = i < b.normal_indices.size() ? b.normal_indices[i] : 255;
                    kind = index < 114 ? ZR_GPU_NORMAL_TABLE : ZR_GPU_NORMAL_NONE;
                    if (index < 114)
                        n = {table[index * 3], table[index * 3 + 1], table[index * 3 + 2]};
                }
                if (c.mirror) {
                    p.y = -p.y;
                    n.y = -n.y;
                }
                const float *m = c.world ? c.world : c.part;
                float id[16];
                identity(id);
                if (!m)
                    m = id;
                positions.push_back(through(p, m, 1));
                /* The transpose of the inverse of the matrices here: x scaled by 2 becomes x by a
                 * half, y turned over stays turned over. */
                V3 t = n;
                if (m == scaled)
                    t.x *= 0.5;
                if (m == flip)
                    t.y = -t.y;
                normals.push_back(kind == ZR_GPU_NORMAL_NONE ? V3{0, 0, 0} : unit(t));
                kinds.push_back(kind);
            }
            ZrDrawItem it;
            zr_draw_item_default(&it, model, set, c.block);
            it.part_matrix = c.part;
            it.world_matrix = c.world;
            it.key = 0x5000 + c.block;
            if (c.skinned) {
                it.bone_matrices = bones;
                it.bone_count = 3;
            }
            if (c.mirror) {
                it.flags |= ZR_ITEM_MIRROR_Y;
                it.sides = ZR_SIDES_BACK;
            }
            std::vector<ZrGpuSurface> got = surface_of(it, view);
            if (c.mirror && got.empty()) {
                it.sides = ZR_SIDES_FRONT;
                got = surface_of(it, view);
            }
            ZTEST_CHECK_EQ(got.size(), b.vertices.size());
            if (got.size() != b.vertices.size()) {
                std::fprintf(stderr, "  %s, stage %d: %zu vertices\n", c.name, stage, got.size());
                continue;
            }
            for (size_t i = 0; i < got.size(); i++) {
                const ZrGpuSurface &g = got[i];
                const V3 e = positions[i], en = normals[i];
                const bool at = std::fabs(g.world[0] - e.x) < 0.01 && std::fabs(g.world[1] - e.y) < 0.01 &&
                                std::fabs(g.world[2] - e.z) < 0.01;
                const double nx = g.normal[0] / 32767.0, ny = g.normal[1] / 32767.0, nz = g.normal[2] / 32767.0;
                const bool facing = std::fabs(nx - en.x) < 1e-4 && std::fabs(ny - en.y) < 1e-4 &&
                                    std::fabs(nz - en.z) < 1e-4 && g.normal[3] == kinds[i];
                if (!at || !facing)
                    std::fprintf(stderr,
                                 "  %s, stage %d, vertex %zu: world %g %g %g normal %g %g %g (%d), expected %g %g %g "
                                 "and %g %g %g (%d)\n",
                                 c.name, stage, i, g.world[0], g.world[1], g.world[2], nx, ny, nz, g.normal[3], e.x,
                                 e.y, e.z, en.x, en.y, en.z, kinds[i]);
                ZTEST_CHECK(at && facing);
            }
        }
    }
    zr_scene_set_vertex_stage(ctx, stage_before, 0);
}

/* ---- The depth of the views ---- */

/* A camera as the game builds one: a frustum with a guard band of 8 for row vectors, the screen
 * scale and offset of the full 512 x 448 window, depth 0 to 16000000 with near largest. The
 * stored depth of a point at a distance in front of it, by the stage's arithmetic, turns back
 * into the distance through its record. A camera whose window is moved right shows a smaller
 * region, a view without a camera has no record, and an equal view is kept once. */
void view_depths() {
    const float n = 0.5f, far_plane = 900.0f, t = 0.4f, aspect = 1.2f, guard = 8.0f, range = 16000000.0f;
    auto camera_view = [&](uint32_t id, float offset_x) {
        ZrViewParams v = pixel_view();
        std::memset(v.clip_matrix, 0, sizeof(v.clip_matrix));
        v.clip_matrix[0] = 1.0f / (t * guard * aspect);
        v.clip_matrix[5] = 1.0f / (t * guard);
        v.clip_matrix[10] = -(far_plane + n) / (far_plane - n);
        v.clip_matrix[11] = -1.0f;
        v.clip_matrix[14] = -2.0f * far_plane * n / (far_plane - n);
        v.screen_scale[0] = 256.0f * guard;
        v.screen_scale[1] = -224.0f * guard;
        v.screen_scale[2] = -range / 2;
        v.screen_offset[0] = 2048.0f + offset_x;
        v.screen_offset[1] = 2048.0f;
        v.screen_offset[2] = range / 2;
        v.camera.id = id;
        v.camera.flags = ZR_VIEW_CAMERA_VALID;
        v.camera.tan_half_fov = t;
        v.camera.aspect = aspect;
        v.camera.guard = guard;
        v.camera.near_z = n;
        v.camera.far_z = far_plane;
        return v;
    };
    const ZrViewParams full = camera_view(7, 0.0f), moved = camera_view(8, 100.0f);
    ZrViewParams none = pixel_view();
    none.camera.id = 9;
    ZrFrame *f = begin_frame();
    const ZrViewParams *const views[4] = {&full, &moved, &full, &none};
    for (const ZrViewParams *v : views) {
        zr_scene_begin_view(f, v);
        zr_scene_end_view(f);
    }
    zr_frame_submit(f);
    zr_scene_settle(ctx);
    ZrSceneViewDepth records[4];
    ZTEST_CHECK_EQ(zr_scene_last_views(records, 4), 2);
    const ZrSceneViewDepth &a = records[0], &b = records[1];
    ZTEST_CHECK(a.camera.id == 7 && b.camera.id == 8);
    ZTEST_CHECK(a.region[0] == 0 && a.region[1] == 0 && a.region[2] == 512 && a.region[3] == 448);
    ZTEST_CHECK(b.region[0] == 100 && b.region[1] == 0 && b.region[2] == 412 && b.region[3] == 448);
    ZTEST_CHECK(a.perspective == 1 && a.camera.near_z == n && a.camera.far_z == far_plane);
    ZTEST_CHECK(std::fabs(a.raw_near - range) < 2 && std::fabs(a.raw_far) < 2);
    for (double distance : {0.6, 2.0, 15.0, 120.0, 800.0}) {
        /* stage_positions: z / w through the scale and the offset, cut to a whole number. */
        const float z = static_cast<float>(-distance);
        const float clip_z = z * full.clip_matrix[10] + full.clip_matrix[14], w = -z;
        const float stored = std::floor((clip_z * (1.0f / w)) * full.screen_scale[2] + full.screen_offset[2]);
        const double back = a.k / (stored - a.c);
        const double standard = (stored - a.raw_far) / (a.raw_near - a.raw_far);
        /* One unit of stored depth is about distance^2 / (n range) away, here 1e-4 at 800. */
        const bool ok = std::fabs(back - distance) < 1e-3 * distance && standard > 0 && standard <= 1;
        if (!ok)
            std::fprintf(stderr, "  depth %g of distance %g reads back as %g\n", stored, distance, back);
        ZTEST_CHECK(ok);
    }
}

/* ---- The outputs that describe the surfaces ---- */

/* An extra output read back, raw: bytes per pixel by its format. */
struct OutputPicture {
    int width = 0, height = 0, bytes = 0;
    std::vector<uint8_t> data;
    const uint8_t *at(int x, int y) const {
        return &data[(static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * bytes];
    }
    /* The normal output's four lanes. */
    void normal(int x, int y, double out[4]) const {
        uint32_t w;
        std::memcpy(&w, at(x, y), sizeof(w));
        const uint32_t a = (w >> 30) & 3u;
        if (a == 0) {
            out[0] = out[1] = out[2] = out[3] = 0.0;
            return;
        }
        out[0] = static_cast<double>(w & 1023u) / 1023.0 * 2.0 - 1.0;
        out[1] = static_cast<double>((w >> 10) & 1023u) / 1023.0 * 2.0 - 1.0;
        out[2] = static_cast<double>((w >> 20) & 1023u) / 1023.0 * 2.0 - 1.0;
        static const double kKind[4] = {0.0, 0.25, 0.5, 1.0};
        out[3] = kKind[a];
    }
    uint64_t id(int x, int y) const {
        uint32_t w[2];
        std::memcpy(w, at(x, y), sizeof(w));
        return static_cast<uint64_t>(w[1]) << 32 | w[0];
    }
};

OutputPicture read_output(int kind) {
    OutputPicture o;
    o.bytes = zr_gpu_format_bytes(zr_gpu_output_format(kind));
    ZTEST_CHECK_EQ(zr_target_read_output(ctx, kind, &o.width, &o.height, nullptr), Z_OK);
    o.data.assign(static_cast<size_t>(o.width) * static_cast<size_t>(o.height) * static_cast<size_t>(o.bytes), 0xEE);
    ZTEST_CHECK_EQ(zr_target_read_output(ctx, kind, nullptr, nullptr, o.data.data()), Z_OK);
    return o;
}

/* The normal, the base color and the identity outputs of: a lit block under a light and a part
 * with a scale (its normals through the transpose of the inverse, its color before light without
 * the light), a map block without normals (the plane of its triangle, facing the camera), a map
 * block with normal indices (the table's directions), a textured map quad (the texel times the
 * multiply color), a shadow made of geometry over the map block (motion alone: the map block's
 * surface stays), and a 2D draw that writes depth (no surface). On every stage. */
void surface_outputs(ZrModel *model, ZrTextureSet *set, ZrModel *fmodel, ZrTextureSet *fset) {
    if (!zr_gpu_outputs_supported(zr_context_gpu(ctx), (1 << ZR_GPU_OUTPUT_KINDS) - 1)) {
        std::printf("no surface outputs on this device: their checks are left out\n");
        return;
    }
    ZrViewParams view = pixel_view();
    float scaled[16], moved[16], below[16], textured_at[16];
    identity(scaled);
    scaled[0] = 2;
    scaled[12] = 10;
    scaled[13] = 20;
    identity(moved);
    moved[12] = 2;
    moved[13] = 3;
    identity(below);
    below[13] = 230;
    identity(textured_at);
    textured_at[12] = 150;
    textured_at[13] = 120;
    ZrLightParams lights = {};
    lights.direction[0][2] = 1;
    lights.color[0][0] = lights.color[0][1] = lights.color[0][2] = 0.5f;
    lights.ambient[0] = lights.ambient[1] = lights.ambient[2] = 0.25f;
    const int stage_before = zr_scene_vertex_stage(ctx);
    for (int stage : {ZR_VERTEX_STAGE_PRECISE, ZR_VERTEX_STAGE_FAST, ZR_VERTEX_STAGE_VERY_FAST}) {
        if (zr_scene_set_vertex_stage(ctx, stage, 0) != stage)
            continue;
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        auto item = [&](ZrModel *m, ZrTextureSet *t, uint32_t block, const float *part, uint64_t key) {
            ZrDrawItem it;
            zr_draw_item_default(&it, m, t, block);
            it.part_matrix = part;
            it.key = key;
            it.state.depth_write = 1;
            return it;
        };
        ZrDrawItem lit = item(fmodel, fset, kSlant, scaled, 0x1111222233334444ull);
        lit.lights = &lights;
        const ZrDrawItem plain = item(fmodel, fset, kMapPlain, moved, 0x55);
        const ZrDrawItem indexed = item(fmodel, fset, kPointMap, below, 0x66);
        ZrDrawItem textured = item(model, set, kBlockScroll, textured_at, 0x77);
        textured.multiply_color[0] = textured.multiply_color[1] = textured.multiply_color[2] = 0.5f;
        ZrDrawItem shadow = item(fmodel, fset, kMapPlain, moved, 0x88);
        shadow.role = ZR_ROLE_FAKE_SHADOW;
        shadow.state.depth_test = ZR_DEPTH_GEQUAL;
        for (const ZrDrawItem *it :
             {static_cast<const ZrDrawItem *>(&lit), &plain, &indexed, static_cast<const ZrDrawItem *>(&textured),
              static_cast<const ZrDrawItem *>(&shadow)})
            zr_scene_draw(f, it, 1);
        zr_scene_end_view(f);
        /* A 2D draw that writes depth over the right end of the lit block. */
        ZrState state;
        zr_state_default(&state);
        state.depth_write = 1;
        zr_2d_set_state(f, &state);
        const Zr2dVertex corners[2] = {{380 * 16, 110 * 16, 0, 0x80808080u, 0, 0, 1, 255},
                                       {420 * 16, 140 * 16, 0, 0x80808080u, 1, 1, 1, 255}};
        zr_2d_sprite(f, corners);
        zr_frame_submit(f);
        read();
        const OutputPicture normal = read_output(ZR_GPU_OUTPUT_NORMAL), base = read_output(ZR_GPU_OUTPUT_BASE_COLOR),
                            id = read_output(ZR_GPU_OUTPUT_ID);
        auto normal_is = [&](int x, int y, V3 e, double w, const char *what) {
            double n[4];
            normal.normal(x, y, n);
            const bool ok = std::fabs(n[0] - e.x) < 2e-3 && std::fabs(n[1] - e.y) < 2e-3 &&
                            std::fabs(n[2] - e.z) < 2e-3 && n[3] == w;
            if (!ok)
                std::fprintf(stderr, "  stage %d, %s: normal (%d,%d) is %g %g %g %g, expected %g %g %g %g\n", stage,
                             what, x, y, n[0], n[1], n[2], n[3], e.x, e.y, e.z, w);
            ZTEST_CHECK(ok);
        };
        auto base_is = [&](int x, int y, int r, int g, int b, int a, int tolerance, const char *what) {
            const uint8_t *p = base.at(x, y);
            const bool ok = std::abs(p[0] - r) <= tolerance && std::abs(p[1] - g) <= tolerance &&
                            std::abs(p[2] - b) <= tolerance && std::abs(p[3] - a) <= 1;
            if (!ok)
                std::fprintf(stderr, "  stage %d, %s: base color (%d,%d) is %d %d %d %d, expected %d %d %d %d\n", stage,
                             what, x, y, p[0], p[1], p[2], p[3], r, g, b, a);
            ZTEST_CHECK(ok);
        };
        /* The lit block lies at x 210 to 410, y 120 to 220. Its normal (0.6, 0, 0.8) through a
         * part that doubles x leans half as far. Lit, it is brighter than its color before light,
         * 128 from a vertex color of 128 and a white material. */
        normal_is(240, 140, unit({0.3, 0, 0.8}), 1.0, "lit");
        base_is(240, 140, 128, 128, 128, 255, 1, "lit");
        ZTEST_CHECK(pixels[(140 * ZR_GAME_WIDTH + 240) * 4] != 128);
        ZTEST_CHECK(id.id(240, 140) == 0x1111222233334444ull);
        /* Under the 2D draw that wrote depth: no surface. */
        normal_is(390, 125, {0, 0, 0}, 0.0, "2D");
        base_is(390, 125, 0, 0, 0, 0, 0, "2D");
        ZTEST_CHECK(id.id(390, 125) == 0);
        /* The map block without normals at x 102 to 202, y 103 to 203: the plane of its triangle,
         * facing the camera of this view, which looks along z. Its shadow left it as it was. */
        normal_is(120, 130, {0, 0, -1}, 0.25, "map without normals");
        /* Its light is painted: the class in alpha is 0.5. */
        base_is(120, 130, 128, 128, 128, 128, 0, "map without normals");
        ZTEST_CHECK(id.id(120, 130) == 0x55);
        /* The map block with normal indices at x 100 to 200, y 330 to 430. */
        double n[4];
        normal.normal(110, 360, n);
        ZTEST_CHECK(n[3] == 0.5 && std::fabs(n[0] * n[0] + n[1] * n[1] + n[2] * n[2] - 1) < 4e-3);
        ZTEST_CHECK(id.id(110, 360) == 0x66);
        /* The textured quad at x 250 to 506, y 220 to 320, the red ramp of texel c at 250 + 4 c:
         * the texel times the multiply color, as the picture with a vertex color of 128. */
        for (int x : {266, 330, 394}) {
            const int red = pixels[(270 * ZR_GAME_WIDTH + x) * 4];
            if (red <= 4)
                std::fprintf(stderr, "  stage %d: picture at (%d, 270) is %d %d %d\n", stage, x, red,
                             pixels[(270 * ZR_GAME_WIDTH + x) * 4 + 1], pixels[(270 * ZR_GAME_WIDTH + x) * 4 + 2]);
            ZTEST_CHECK(red > 4);
            base_is(x, 270, red, 0, 0, 128, 1, "textured");
        }
        normal_is(330, 270, {0, 0, -1}, 0.25, "textured");
        /* Nothing drew here. */
        normal_is(30, 30, {0, 0, 0}, 0.0, "background");
        base_is(30, 30, 0, 0, 0, 0, 0, "background");
        ZTEST_CHECK(id.id(30, 30) == 0);
    }
    zr_scene_set_vertex_stage(ctx, stage_before, 0);
}

/* ---- Lighting per pixel ---- */

/* The same lit quads in both lighting modes, under one directional light of 0.9 along z and an
 * ambient of 0.1, on every stage. A flat quad with one normal: the vertex stage's light is the same
 * at every vertex, so the two pictures differ by the cut of the vertices' colors to whole numbers
 * alone, at most one level. A quad whose normals turn by 60 degrees across it: per vertex every
 * vertex has the light of a normal 30 degrees off the light, cos 30 of it, and the picture keeps
 * that across the quad. Per pixel the normal between the edges is brought back to length 1, so the
 * directional part grows toward the middle, where the normal faces the light, by 1 / cos 30 - 1
 * (15.5 percent), and is never darker. Then the other lit programs per pixel (the highlight, both
 * strips of the two-strip program, the reflection program and the point lights of the rigid ADD
 * family's front faces), which differ from the vertex stage's by nature: the processor's and the
 * card's stages draw the same picture of each, within one level. */
void pixel_lighting(ZrModel *fmodel, ZrTextureSet *fset) {
    const int stage_before = zr_scene_vertex_stage(ctx);
    if (zr_scene_set_lighting(ctx, ZR_LIGHTING_PIXEL) != ZR_LIGHTING_PIXEL) {
        std::printf("no per-pixel lighting on this device: its checks are left out\n");
        return;
    }
    ZTEST_CHECK_EQ(zr_scene_set_lighting(ctx, ZR_LIGHTING_VERTEX), ZR_LIGHTING_VERTEX);
    const ZrViewParams view = pixel_view();
    ZrLightParams lights = {};
    ZrSceneLightSet set = {};
    lights.direction[0][2] = set.direction[0][2] = 1;
    for (int k = 0; k < 3; k++) {
        lights.color[0][k] = set.color[0][k] = 0.9f;
        lights.ambient[k] = set.ambient[k] = 0.1f;
    }
    set.key_light = 0;
    auto picture = [&](int mode, uint32_t block, uint32_t family = 0, uint32_t variant = 0, uint16_t sides = 0) {
        ZTEST_CHECK_EQ(zr_scene_set_lighting(ctx, mode), mode);
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        ZrDrawItem it;
        zr_draw_item_default(&it, fmodel, fset, block);
        it.key = 0x9000 + block;
        it.lights = &lights;
        it.light_set = zr_scene_add_light_set(f, &set);
        if (family)
            it.family = static_cast<uint16_t>(family);
        if (variant)
            it.variant = static_cast<uint16_t>(variant);
        it.sides = sides;
        zr_scene_draw(f, &it, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        return pixels;
    };
    ZrLightParams six = {};
    six.program = ZR_LIGHT_PROGRAM_SIX_SPLIT;
    six.direction[0][2] = six.direction_more[0][2] = six.split_axis[2] = 1;
    for (int k = 0; k < 3; k++) {
        six.color[0][k] = 0.3f;
        six.color_more[0][k] = 0.6f;
        six.ambient[k] = 0.2f;
    }
    auto picture_six = [&](int mode, uint32_t block) {
        ZTEST_CHECK_EQ(zr_scene_set_lighting(ctx, mode), mode);
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        ZrDrawItem it;
        zr_draw_item_default(&it, fmodel, fset, block);
        it.key = 0x9100 + block;
        it.lights = &six;
        zr_scene_draw(f, &it, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        return pixels;
    };
    auto grey = [](const std::vector<uint8_t> &p, int x, int y) {
        return static_cast<int>(p[(static_cast<size_t>(y) * ZR_GAME_WIDTH + x) * 4]);
    };
    /* The six lights with one routine for every material of the block, and planes that drop
     * vertices (or null). */
    auto picture_programs = [&](int mode, uint32_t block, const ZrMaterialProgram &program, const float *planes) {
        ZTEST_CHECK_EQ(zr_scene_set_lighting(ctx, mode), mode);
        ZrModelInfo info;
        zr_model_info(fmodel, &info);
        std::vector<ZrMaterialProgram> programs(info.material_count, program);
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        ZrDrawItem it;
        zr_draw_item_default(&it, fmodel, fset, block);
        it.key = 0x9200 + block;
        it.lights = &six;
        it.material_programs = programs.data();
        it.material_count = info.material_count;
        it.plane_drop = planes;
        zr_scene_draw(f, &it, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        return pixels;
    };
    const int background = [&]() {
        ZrFrame *f = begin_frame();
        zr_frame_submit(f);
        read();
        return static_cast<int>(pixels[(150 * ZR_GAME_WIDTH + 150) * 4]);
    }();
    for (int stage : {ZR_VERTEX_STAGE_PRECISE, ZR_VERTEX_STAGE_FAST, ZR_VERTEX_STAGE_VERY_FAST}) {
        if (zr_scene_set_vertex_stage(ctx, stage, 0) != stage)
            continue;
        /* The flat quad at x 100 to 300, y 100 to 200. */
        const std::vector<uint8_t> flat_vertex = picture(ZR_LIGHTING_VERTEX, kFlatLit);
        const std::vector<uint8_t> flat_pixel = picture(ZR_LIGHTING_PIXEL, kFlatLit);
        int most = 0;
        for (int y = 102; y < 198; y++)
            for (int x = 102; x < 298; x++)
                for (int k = 0; k < 3; k++) {
                    const size_t at = (static_cast<size_t>(y) * ZR_GAME_WIDTH + x) * 4 + k;
                    most = std::max(most, std::abs(flat_vertex[at] - flat_pixel[at]));
                }
        if (most > 1)
            std::fprintf(stderr, "  stage %d: the flat quad differs by %d levels between the modes\n", stage, most);
        ZTEST_CHECK(most <= 1);
        /* Lit at all: the corner's grey of 100 under 0.9 0.8 + 0.1 is 82. */
        ZTEST_CHECK(std::abs(grey(flat_pixel, 102, 102) - 82) <= 1);
        /* The curved quad at x 100 to 400, y 240 to 340: a row through its middle. */
        const std::vector<uint8_t> curve_vertex = picture(ZR_LIGHTING_VERTEX, kCurveLit);
        const std::vector<uint8_t> curve_pixel = picture(ZR_LIGHTING_PIXEL, kCurveLit);
        const double ambient = 0.1 * 128, half = 30.0 * 3.14159265358979 / 180.0;
        const int at_vertex = static_cast<int>(std::floor(128 * (0.9 * std::cos(half) + 0.1)));
        bool never_darker = true;
        for (int x = 102; x < 398; x++)
            never_darker = never_darker && grey(curve_pixel, x, 290) + 1 >= grey(curve_vertex, x, 290);
        ZTEST_CHECK(never_darker);
        const int vertex_middle = grey(curve_vertex, 250, 290), pixel_middle = grey(curve_pixel, 250, 290);
        const double gain = (pixel_middle - ambient) / (vertex_middle + 0.5 - ambient);
        const bool expected = std::abs(vertex_middle - at_vertex) <= 1 && std::abs(pixel_middle - 128) <= 1 &&
                              std::fabs(gain - 1.0 / std::cos(half)) < 0.01;
        if (!expected)
            std::fprintf(stderr, "  stage %d: the curved quad's middle is %d per vertex, %d per pixel (gain %g)\n",
                         stage, vertex_middle, pixel_middle, gain);
        ZTEST_CHECK(expected);
        /* At the edges, beside the vertices, the two agree. */
        ZTEST_CHECK(std::abs(grey(curve_pixel, 102, 290) - grey(curve_vertex, 102, 290)) <= 2);
        ZTEST_CHECK(std::abs(grey(curve_pixel, 397, 290) - grey(curve_vertex, 397, 290)) <= 2);

        /* The six lights and the split ambient, from the item's own lights without a light set: light
         * 0 of 0.3 and light 3 of 0.6 along z, an upper ambient of 0.2 and a lower one of 0 split
         * along z. The flat quad (n . z = 0.8, h = 0.9) is lit 0.3 0.8 + 0.6 0.8 + 0.2 0.9 = 0.9: its
         * grey of 100 becomes 90 in both modes. The curved quad is never darker per pixel, brighter in
         * its middle, and agrees beside its vertices. */
        const std::vector<uint8_t> six_flat_vertex = picture_six(ZR_LIGHTING_VERTEX, kFlatLit);
        const std::vector<uint8_t> six_flat_pixel = picture_six(ZR_LIGHTING_PIXEL, kFlatLit);
        int six_most = 0;
        for (int y = 102; y < 198; y++)
            for (int x = 102; x < 298; x++)
                for (int k = 0; k < 3; k++) {
                    const size_t at = (static_cast<size_t>(y) * ZR_GAME_WIDTH + x) * 4 + k;
                    six_most = std::max(six_most, std::abs(six_flat_vertex[at] - six_flat_pixel[at]));
                }
        if (six_most > 1 || std::abs(grey(six_flat_pixel, 102, 102) - 90) > 1)
            std::fprintf(stderr, "  stage %d: six lights, the flat quad differs by %d levels, grey %d per pixel\n",
                         stage, six_most, grey(six_flat_pixel, 102, 102));
        ZTEST_CHECK(six_most <= 1);
        ZTEST_CHECK(std::abs(grey(six_flat_pixel, 102, 102) - 90) <= 1);
        const std::vector<uint8_t> six_curve_vertex = picture_six(ZR_LIGHTING_VERTEX, kCurveLit);
        const std::vector<uint8_t> six_curve_pixel = picture_six(ZR_LIGHTING_PIXEL, kCurveLit);
        bool six_never_darker = true;
        for (int x = 102; x < 398; x++)
            six_never_darker = six_never_darker && grey(six_curve_pixel, x, 290) + 1 >= grey(six_curve_vertex, x, 290);
        ZTEST_CHECK(six_never_darker);
        ZTEST_CHECK(grey(six_curve_pixel, 250, 290) > grey(six_curve_vertex, 250, 290));
        ZTEST_CHECK(std::abs(grey(six_curve_pixel, 102, 290) - grey(six_curve_vertex, 102, 290)) <= 2);
        ZTEST_CHECK(std::abs(grey(six_curve_pixel, 397, 290) - grey(six_curve_vertex, 397, 290)) <= 2);

        /* The routines of the six-light program by material on the flat quad, in both modes. Without
         * a specular factor the highlight routine and the first strip of the strip routines are the
         * lit routine. The highlight routine and the highlight strip add H (c S); the environment
         * strip adds the vertex color (128) times the fixed value of its blend, 64 for one half: 64
         * more. NONE draws nothing, and two planes the quad lies beyond drop every triangle. */
        for (int mode : {ZR_LIGHTING_VERTEX, ZR_LIGHTING_PIXEL}) {
            const int lit = grey(picture_six(mode, kFlatLit), 150, 150);
            for (uint32_t program : {static_cast<uint32_t>(ZR_MATERIAL_PROGRAM_HIGHLIGHT),
                                     static_cast<uint32_t>(ZR_MATERIAL_PROGRAM_HIGHLIGHT_STRIP),
                                     static_cast<uint32_t>(ZR_MATERIAL_PROGRAM_ENVIRONMENT),
                                     static_cast<uint32_t>(ZR_MATERIAL_PROGRAM_NONE)}) {
                for (int shine = 0; shine < 2; shine++) {
                    ZrMaterialProgram mp = {};
                    mp.program = program;
                    mp.second_scale[0] = mp.second_scale[1] = 1.0f;
                    for (int k = 0; k < 3; k++)
                        mp.specular[k] = shine ? 4.0f : 0.0f;
                    ZrDrawItem plain;
                    zr_draw_item_default(&plain, fmodel, fset, kFlatLit);
                    mp.second_state = plain.state;
                    mp.second_state.depth_write = 0;
                    mp.second_state.blend = ZR_BLEND_FIXED_ADD;
                    mp.second_state.fixed_alpha = program == ZR_MATERIAL_PROGRAM_ENVIRONMENT ? 64 : 128;
                    six.camera[0] = 150;
                    six.camera[1] = 150;
                    six.camera[2] = 400;
                    const int g = grey(picture_programs(mode, kFlatLit, mp, nullptr), 150, 150);
                    six.camera[0] = six.camera[1] = six.camera[2] = 0;
                    const int expected = program == ZR_MATERIAL_PROGRAM_NONE          ? background
                                         : program == ZR_MATERIAL_PROGRAM_ENVIRONMENT ? lit + 64
                                                                                      : lit;
                    const bool ok = shine && program != ZR_MATERIAL_PROGRAM_NONE ? g > expected + 2
                                                                                 : std::abs(g - expected) <= 1;
                    if (!ok)
                        std::fprintf(stderr, "  stage %d, mode %d: routine %u (shine %d) gives %d, lit %d\n", stage,
                                     mode, program, shine, g, lit);
                    ZTEST_CHECK(ok);
                }
            }
            /* The vertex colour program's routines on the same quad: the environment routine draws the
             * vertex color c g of the plain routine and a second strip of the same color times its
             * fixed value of 64, half as much again; NONE draws nothing; any other routine is the plain
             * one. */
            int plain_grey = -1;
            for (uint32_t program : {static_cast<uint32_t>(ZR_MATERIAL_PROGRAM_LIGHT),
                                     static_cast<uint32_t>(ZR_MATERIAL_PROGRAM_ENVIRONMENT),
                                     static_cast<uint32_t>(ZR_MATERIAL_PROGRAM_HIGHLIGHT_STRIP),
                                     static_cast<uint32_t>(ZR_MATERIAL_PROGRAM_NONE)}) {
                ZTEST_CHECK_EQ(zr_scene_set_lighting(ctx, mode), mode);
                ZrModelInfo info;
                zr_model_info(fmodel, &info);
                ZrMaterialProgram mp = {};
                mp.program = program;
                mp.second_scale[0] = mp.second_scale[1] = 1.0f;
                ZrDrawItem it;
                zr_draw_item_default(&it, fmodel, fset, kFlatLit);
                mp.second_state = it.state;
                mp.second_state.depth_write = 0;
                mp.second_state.blend = ZR_BLEND_FIXED_ADD;
                mp.second_state.fixed_alpha = 64;
                std::vector<ZrMaterialProgram> programs(info.material_count, mp);
                ZrLightParams camera = {};
                camera.camera[0] = 150;
                camera.camera[1] = 150;
                camera.camera[2] = 400;
                ZrFrame *f = begin_frame();
                zr_scene_begin_view(f, &view);
                it.key = 0x9300;
                it.variant = ZR_VARIANT_VERTEX_COLOR;
                it.lights = &camera;
                it.material_programs = programs.data();
                it.material_count = info.material_count;
                zr_scene_draw(f, &it, 1);
                zr_scene_end_view(f);
                zr_frame_submit(f);
                read();
                const int g = grey(pixels, 150, 150);
                if (plain_grey < 0)
                    plain_grey = g;
                const int expected = program == ZR_MATERIAL_PROGRAM_NONE          ? background
                                     : program == ZR_MATERIAL_PROGRAM_ENVIRONMENT ? plain_grey + plain_grey * 64 / 128
                                                                                  : plain_grey;
                if (std::abs(g - expected) > 1)
                    std::fprintf(stderr, "  stage %d, mode %d: vertex colour routine %u gives %d\n", stage, mode,
                                 program, g);
                ZTEST_CHECK(std::abs(g - expected) <= 1);
            }
            /* The point highlight of the vertex colour program on the flat quad (corners (100, 100),
             * (100, 200), (300, 100), (300, 200), greys 100, 128, 160 and 200, alpha 128, normal
             * (0.6, 0, 0.8)): with the camera c = (150, 150, 400) and the point o = (500, 150, 200),
             * each corner p takes m = 2 n (n . t) / |t| - t / |t| with t = c - p, l = (o - p) / |o - p|,
             * q = max(0, m . l) squared once (exponent 0) and the color (grey S) q held to 255, S =
             * (1.5, 1, 0.5). The pixel (150, 150) lies in the triangle of the first three corners. */
            if (mode == ZR_LIGHTING_VERTEX) {
                ZrModelInfo info;
                zr_model_info(fmodel, &info);
                ZrMaterialProgram mp = {};
                mp.program = ZR_MATERIAL_PROGRAM_POINT_HIGHLIGHT;
                const double S[3] = {1.5, 1.0, 0.5}, o[3] = {500, 150, 200}, cam[3] = {150, 150, 400};
                for (int k = 0; k < 3; k++) {
                    mp.specular[k] = static_cast<float>(S[k]);
                    mp.point[k] = static_cast<float>(o[k]);
                }
                std::vector<ZrMaterialProgram> programs(info.material_count, mp);
                ZrLightParams camera = {};
                for (int k = 0; k < 3; k++)
                    camera.camera[k] = static_cast<float>(cam[k]);
                ZrDrawItem it;
                zr_draw_item_default(&it, fmodel, fset, kFlatLit);
                it.key = 0x9310;
                it.variant = ZR_VARIANT_VERTEX_COLOR;
                it.lights = &camera;
                it.material_programs = programs.data();
                it.material_count = info.material_count;
                ZrFrame *f = begin_frame();
                zr_scene_begin_view(f, &view);
                zr_scene_draw(f, &it, 1);
                zr_scene_end_view(f);
                zr_frame_submit(f);
                read();
                const double corner_x[3] = {100, 100, 300}, corner_y[3] = {100, 200, 100}, greys[3] = {100, 128, 160};
                const double nrm[3] = {0.6, 0.0, 0.8};
                double lane[3][3];
                for (int v = 0; v < 3; v++) {
                    const double p[3] = {corner_x[v], corner_y[v], 0};
                    double t[3], l[3], along = 0, tl = 0, ol = 0;
                    for (int k = 0; k < 3; k++) {
                        t[k] = cam[k] - p[k];
                        l[k] = o[k] - p[k];
                        along += nrm[k] * t[k];
                        tl += t[k] * t[k];
                        ol += l[k] * l[k];
                    }
                    double q = 0;
                    for (int k = 0; k < 3; k++)
                        q += (2 * nrm[k] * along / std::sqrt(tl) - t[k] / std::sqrt(tl)) * l[k] / std::sqrt(ol);
                    q = q > 0 ? q * q : 0;
                    for (int k = 0; k < 3; k++)
                        lane[v][k] = std::min(255.0, std::floor(greys[v] * S[k] * q));
                }
                /* (150.5, 150.5) in the triangle: weights by the area. */
                const double wx = (150.5 - 100) / 200, wy = (150.5 - 100) / 100;
                const double w0 = 1 - wx - wy, w1 = wy, w2 = wx;
                for (int k = 0; k < 3; k++) {
                    const double want = w0 * lane[0][k] + w1 * lane[1][k] + w2 * lane[2][k];
                    const int got = pixels[(static_cast<size_t>(150) * ZR_GAME_WIDTH + 150) * 4 + k];
                    if (std::abs(got - want) > 2)
                        std::fprintf(stderr, "  stage %d: point highlight lane %d is %d, %.1f by hand\n", stage, k, got,
                                     want);
                    ZTEST_CHECK(std::abs(got - want) <= 2);
                }
                ZTEST_CHECK(lane[0][0] > 20 && lane[2][2] < lane[2][0]);
            }
            ZrMaterialProgram light = {};
            const float beyond[8] = {0, 0, -1, -1000, 0, 0, 1, 0};
            const float below[8] = {0, 0, 0, -1, 0, 0, 0, -1};
            ZTEST_CHECK_EQ(grey(picture_programs(mode, kFlatLit, light, beyond), 150, 150), background);
            ZTEST_CHECK(std::abs(grey(picture_programs(mode, kFlatLit, light, below), 150, 150) - lit) <= 1);
        }
    }
    /* The other programs, with a camera in front of the blocks for their highlights and a point
     * light before the corner of the point light block. */
    lights.camera[0] = 150;
    lights.camera[1] = 150;
    lights.camera[2] = 400;
    lights.point_count = set.point_count = 1;
    const float point[3] = {120, 130, 20};
    for (int k = 0; k < 3; k++) {
        lights.point_position[0][k] = set.point_position[0][k] = point[k];
        lights.point_color[0][k] = set.point_color[0][k] = 2000.0f;
    }
    /* differs: the program's picture per pixel differs from the vertex stage's here. The
     * reflection program's first strip on a flat block is held at 128 in both. */
    struct Program {
        const char *name;
        uint32_t block, family, variant;
        uint16_t sides;
        bool differs;
    };
    const Program programs[] = {
        {"highlight", kSpecular, 0, 0, ZR_SIDES_BOTH, true},
        {"two strips", kSpecular, 0, ZR_VARIANT_SPECULAR_TWO_STRIPS, ZR_SIDES_BOTH, true},
        {"reflection", kReflection, 0, 0, ZR_SIDES_BOTH, false},
        {"point lights", kPoint, ZR_FAMILY_ADD, ZR_VARIANT_LIGHT, ZR_SIDES_BOTH, true},
        {"front face highlight", kFace, ZR_FAMILY_ADD, ZR_VARIANT_SPECULAR, ZR_SIDES_FRONT, true}};
    std::vector<std::vector<uint8_t>> reference(sizeof(programs) / sizeof(programs[0]));
    for (int stage : {ZR_VERTEX_STAGE_PRECISE, ZR_VERTEX_STAGE_FAST, ZR_VERTEX_STAGE_VERY_FAST}) {
        if (zr_scene_set_vertex_stage(ctx, stage, 0) != stage)
            continue;
        for (size_t p = 0; p < reference.size(); p++) {
            const Program &g = programs[p];
            const std::vector<uint8_t> lit = picture(ZR_LIGHTING_PIXEL, g.block, g.family, g.variant, g.sides);
            const std::vector<uint8_t> by_vertex = picture(ZR_LIGHTING_VERTEX, g.block, g.family, g.variant, g.sides);
            int drawn = 0, changed = 0, most = 0;
            for (int y = 101; y < 199; y++)
                for (int x = 101; x < 199; x++) {
                    const size_t at = (static_cast<size_t>(y) * ZR_GAME_WIDTH + x) * 4;
                    drawn += lit[at] != kBackground[0] || lit[at + 1] != kBackground[1] || lit[at + 2] != kBackground[2]
                                 ? 1
                                 : 0;
                    changed += std::memcmp(&lit[at], &by_vertex[at], 3) != 0 ? 1 : 0;
                    for (int k = 0; k < 3 && !reference[p].empty(); k++)
                        most = std::max(most, std::abs(lit[at + k] - reference[p][at + k]));
                }
            if (reference[p].empty())
                reference[p] = lit;
            const bool ok = drawn >= 4000 && (changed > 0 || !g.differs) && most <= 1;
            if (!ok)
                std::fprintf(stderr,
                             "  stage %d, %s per pixel: %d pixels drawn, %d differ per vertex, %d levels from "
                             "the processor's\n",
                             stage, g.name, drawn, changed, most);
            ZTEST_CHECK(ok);
        }
    }
    zr_scene_set_lighting(ctx, ZR_LIGHTING_VERTEX);
    zr_scene_set_vertex_stage(ctx, stage_before, 0);
}

/* ---- Shadows ---- */

/* The shadow of a caster over a lit quad, on every stage: the corner triangle (x 100 to 200, y 100 to
 * 200) lifted 10 toward a light along z over the flat quad (x 100 to 300, y 100 to 200, normal
 * (0.6, 0, 0.8)) under that light of 0.9 and an ambient of 0.1. Where the triangle stands between
 * the quad and the light, the map's block (the corner triangle with its painted grey of 64 under the
 * caster) is multiplied by 1 - 45 / 128 times the strength, the darkness of every shadow. The lit
 * quad loses that darkness times the key light's share of its light, in both lighting modes. A caster of the receiver's own object casts nothing on
 * it, and neither does a block of the map layout. Another caster drawn first beside the quad casts
 * nothing on it. Outside the triangle's shadow the picture is the one without shadows. The softness widens the shadow's edge. */
void shadows(ZrModel *fmodel, ZrTextureSet *fset) {
    const int stage_before = zr_scene_vertex_stage(ctx);
    if (zr_scene_set_shadows(ctx, ZR_SHADOWS_DYNAMIC) != ZR_SHADOWS_DYNAMIC) {
        std::printf("no shadow maps on this device: the shadows' checks are left out\n");
        return;
    }
    ZTEST_CHECK_EQ(zr_scene_shadows(ctx), ZR_SHADOWS_DYNAMIC);
    zr_scene_set_shadow_size(ctx, 512);
    const ZrViewParams view = pixel_view();
    /* A camera above the quads looking along -z, wide enough for the cascades to hold them, and
     * near enough for the shadows not to fade with the distance. */
    ZrViewCamera camera = view.camera;
    camera.id = 77;
    camera.flags = ZR_VIEW_CAMERA_VALID;
    camera.position[0] = 250;
    camera.position[1] = 250;
    camera.position[2] = 15;
    camera.view[12] = -250;
    camera.view[13] = -250;
    camera.view[14] = -15;
    camera.tan_half_fov = 20;
    camera.aspect = 1;
    camera.guard = 1;
    camera.near_z = 1;
    camera.far_z = 60;
    ZrLightParams lights = {};
    ZrSceneLightSet set = {};
    for (int k = 0; k < 3; k++) {
        lights.color[0][k] = set.color[0][k] = 0.9f;
        lights.ambient[k] = set.ambient[k] = 0.1f;
    }
    set.key_light = 0;
    float lift[16];
    identity(lift);
    float sphere[4] = {150, 150, 10, 80};
    struct Case {
        int lighting;
        uint32_t caster, caster_owner, receiver;
        float strength, softness;
        double ratio; /* of the shadowed grey to the lit one */
    };
    /* The light and the caster on the side of z the receiver faces: the map's block has no normals,
     * and its plane faces the camera of the view, toward -z here. The light leans less than 60
     * degrees from vertical (z), so that it is the shadow's direction as it is. */
    auto picture = [&](int mode, const Case &c) {
        const float side = c.receiver == kMapPlain ? -1.0f : 1.0f;
        lights.direction[0][2] = set.direction[0][2] = side;
        lift[14] = sphere[2] = 10 * side;
        zr_scene_set_shadow_strength(ctx, c.strength);
        zr_scene_set_shadow_softness(ctx, c.softness);
        ZTEST_CHECK_EQ(zr_scene_set_shadows(ctx, mode), mode);
        ZTEST_CHECK_EQ(zr_scene_set_lighting(ctx, c.lighting), c.lighting);
        ZrFrame *f = begin_frame();
        const uint32_t light_set = zr_scene_add_light_set(f, &set);
        const int begun = zr_scene_shadow_begin(f, &camera, light_set, nullptr);
        ZTEST_CHECK_EQ(begun, mode == ZR_SHADOWS_DYNAMIC ? 1 : 0);
        if (begun) {
            ZrCullBlock far_away = {{5000, 5000, 0, 10}, 0};
            ZrCullBlock near = {{sphere[0], sphere[1], sphere[2], sphere[3]}, 0};
            ZTEST_CHECK_EQ(zr_scene_shadow_cull(f, &far_away), 0);
            ZTEST_CHECK(zr_scene_shadow_cull(f, &near) != 0);
            /* A first caster beside the quad, of an object of its own, so that the one over it is not
             * the first record of the pass. */
            float aside[16];
            std::memcpy(aside, lift, sizeof(aside));
            aside[13] = -150;
            ZrDrawItem other;
            zr_draw_item_default(&other, fmodel, fset, kSlant);
            other.key = 0x91ff;
            other.part_matrix = aside;
            other.lights = &lights;
            other.owner = 9;
            zr_scene_shadow_draw(f, &other, sphere);
            ZrDrawItem caster;
            zr_draw_item_default(&caster, fmodel, fset, c.caster);
            caster.key = 0x9200;
            caster.part_matrix = lift;
            caster.lights = &lights;
            caster.owner = c.caster_owner;
            zr_scene_shadow_draw(f, &caster, sphere);
            zr_scene_shadow_end(f);
        }
        zr_scene_begin_view(f, &view);
        ZrDrawItem it;
        zr_draw_item_default(&it, fmodel, fset, c.receiver);
        it.key = 0x9201;
        it.lights = &lights;
        it.light_set = light_set;
        it.owner = c.receiver == kFlatLit ? 7 : 0;
        zr_scene_draw(f, &it, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        return pixels;
    };
    auto grey = [](const std::vector<uint8_t> &p, int x, int y) {
        return static_cast<double>(p[(static_cast<size_t>(y) * ZR_GAME_WIDTH + x) * 4]);
    };
    const double d = 45.0 / 128.0;
    /* The key light's share of the lit quad's light: its term 0.8 times its color 0.9, over that
     * plus the ambient. */
    const double share = 0.72 / 0.82;
    const Case cases[] = {{ZR_LIGHTING_PIXEL, kSlant, 0, kFlatLit, 1.0f, 1.0f, 1.0 - d * share},
                          {ZR_LIGHTING_VERTEX, kSlant, 0, kFlatLit, 1.0f, 1.0f, 1.0 - d * share},
                          {ZR_LIGHTING_PIXEL, kSlant, 0, kFlatLit, 0.5f, 1.0f, 1.0 - 0.5 * d * share},
                          {ZR_LIGHTING_VERTEX, kSlant, 0, kFlatLit, 2.0f, 1.0f, 1.0 - 2.0 * d * share},
                          {ZR_LIGHTING_PIXEL, kSlant, 7, kFlatLit, 1.0f, 1.0f, 1.0},
                          {ZR_LIGHTING_VERTEX, kSlant, 7, kFlatLit, 1.0f, 1.0f, 1.0},
                          {ZR_LIGHTING_VERTEX, kMapPlain, 0, kFlatLit, 1.0f, 1.0f, 1.0},
                          {ZR_LIGHTING_VERTEX, kSlant, 7, kMapPlain, 1.0f, 1.0f, 1.0 - d}};
    for (int stage : {ZR_VERTEX_STAGE_PRECISE, ZR_VERTEX_STAGE_FAST, ZR_VERTEX_STAGE_VERY_FAST}) {
        if (zr_scene_set_vertex_stage(ctx, stage, 0) != stage)
            continue;
        for (const Case &c : cases) {
            /* The picture without shadows is lit as the one with them, so that only the shadow differs. */
            const std::vector<uint8_t> lit = picture(ZR_SHADOWS_ORIGINAL, c);
            const std::vector<uint8_t> shaded = picture(ZR_SHADOWS_DYNAMIC, c);
            /* Inside the triangle's shadow, and on the quad beyond it. */
            const double in_lit = grey(lit, 120, 130), in_shaded = grey(shaded, 120, 130);
            const double ratio = in_shaded / std::max(in_lit, 1.0);
            const double out_lit = grey(lit, 260, 150), out_shaded = grey(shaded, 260, 150);
            const bool ok = std::fabs(ratio - c.ratio) < 0.03 && std::fabs(out_lit - out_shaded) <= 1.0;
            if (!ok)
                std::fprintf(stderr,
                             "  stage %d, lighting %d, caster %u of %u on %u, strength %g: %g in the shadow and "
                             "%g without (ratio %g, %g expected), %g beside it and %g without\n",
                             stage, c.lighting, c.caster, c.caster_owner, c.receiver, c.strength, in_shaded,
                             in_lit, ratio, c.ratio, out_shaded, out_lit);
            ZTEST_CHECK(ok);
        }
    }
    /* The edge: the pixels of a row across the triangle's slanted side (x + y = 300 at y 150) that
     * are neither lit nor fully in the shadow (at a strength of 2), sharp and twice as soft. */
    auto edge = [&](float softness) {
        const Case c = {ZR_LIGHTING_PIXEL, kSlant, 0, kFlatLit, 2.0f, softness, 1.0 - 2.0 * d * share};
        const std::vector<uint8_t> lit = picture(ZR_SHADOWS_ORIGINAL, c);
        const std::vector<uint8_t> shaded = picture(ZR_SHADOWS_DYNAMIC, c);
        int between = 0;
        for (int x = 110; x < 250; x++) {
            const double ratio = grey(shaded, x, 150) / std::max(grey(lit, x, 150), 1.0);
            if (ratio > c.ratio + 0.03 && ratio < 0.97)
                between++;
        }
        return between;
    };
    const int sharp = edge(0.0f), soft = edge(2.0f);
    if (!(sharp <= 2 && soft >= sharp + 2))
        std::fprintf(stderr, "  the shadow's edge: %d pixels sharp, %d soft\n", sharp, soft);
    ZTEST_CHECK(sharp <= 2 && soft >= sharp + 2);
    zr_scene_set_shadows(ctx, ZR_SHADOWS_ORIGINAL);
    ZTEST_CHECK_EQ(zr_scene_shadows(ctx), ZR_SHADOWS_ORIGINAL);
    zr_scene_set_shadow_strength(ctx, 1.0f);
    zr_scene_set_shadow_softness(ctx, 1.0f);
    zr_scene_set_lighting(ctx, ZR_LIGHTING_VERTEX);
    zr_scene_set_vertex_stage(ctx, stage_before, 0);
}

static int g_float_mode_asserts = 0;
static bool count_assert(void *, int kind, const char *, int, const char *text) {
    if (kind == ZDBG_KIND_INVARIANT && std::strstr(text, "zrt_float_mode_active"))
        g_float_mode_asserts++;
    return true;
}

/* ---- The emboss routine ----
 * A quad from (100, 100) to (300, 200) with s from 0 to 1 and the vertex color 128, its material
 * untextured with a second register set of the red ramp (red = 4 times the column of 64). Every
 * vertex has the emboss vectors V0 = (0.25, 0, 0), V1 = V2 = 0, and light 0 points along x with an
 * emboss scale of 0.5: the shift is 0.125 in s, 8 columns. The first strip draws 128, the second
 * takes away the ramp 8 columns on (its color 128 leaves the texture as it is, FIX 128), and the
 * third adds the ramp under the first strip's color. At the pixel (150, 150) s is 0.2525: column 16 (64)
 * and 24 (96), red 128 - 96 + 64 = 96. At (250, 150), columns 48 (192) and 56 (224): the difference
 * is held at 0 before the third strip adds 192. Green and blue stay 128. Both programs give that:
 * the vertex colour routine (c alone) and the lit one with a split ambient of 1 above and below and
 * no specular factor (U c + L c = 128). A twin without the vectors draws the plain routine: 128. */
void emboss_routines(ZrTextureSet *set, const uint8_t set_key[16]) {
    const int stage_before = zr_scene_vertex_stage(ctx);
    std::vector<TestMaterial> materials(1);
    materials[0].log2_width = 6;
    materials[0].log2_height = 4;
    materials[0].width = 64;
    materials[0].height = 16;
    materials[0].second = true;
    materials[0].second_image = 0;
    std::vector<TestBlock> blocks(1);
    {
        std::vector<TestVertex> v;
        quad(v, 100, 100, 300, 200, 0, 1);
        blocks[0] = {"emboss", true, false, ZR_FAMILY_PLAIN, ZR_VARIANT_LIGHT, {{0, v}}};
    }
    std::vector<float> vectors(4 * 9, 0.0f);
    for (int v = 0; v < 4; v++)
        vectors[v * 9] = 0.25f;
    uint8_t key[16];
    for (int i = 0; i < 16; i++)
        key[i] = static_cast<uint8_t>(0xE0 + i);
    const std::vector<uint8_t> twin = build_model_twin(key, blocks, materials, set_key, 2, &vectors);
    key[0] ^= 1;
    const std::vector<uint8_t> plain_twin = build_model_twin(key, blocks, materials, set_key);
    ZrModel *model = zr_model_open_memory(ctx, twin.data(), twin.size());
    ZrModel *plain = zr_model_open_memory(ctx, plain_twin.data(), plain_twin.size());
    ZTEST_CHECK(model && plain);
    if (!model || !plain)
        return;
    ZrViewParams view = pixel_view();
    ZrLightParams lights = {};
    lights.direction[0][0] = 1.0f;
    lights.camera[0] = 150;
    lights.camera[1] = 150;
    lights.camera[2] = 400;
    ZrLightParams six = lights;
    six.program = ZR_LIGHT_PROGRAM_SIX_SPLIT;
    for (int k = 0; k < 3; k++)
        six.ambient[k] = six.ambient_lower[k] = 1.0f;
    auto draw = [&](ZrModel *m, bool lit) {
        ZrDrawItem it;
        zr_draw_item_default(&it, m, set, 0);
        it.key = 0x9400;
        it.variant = lit ? ZR_VARIANT_LIGHT : ZR_VARIANT_VERTEX_COLOR;
        it.lights = lit ? &six : &lights;
        ZrMaterialProgram mp = {};
        mp.program = ZR_MATERIAL_PROGRAM_EMBOSS;
        mp.emboss_scale = 0.5f;
        mp.second_scale[0] = mp.second_scale[1] = 1.0f;
        mp.second_textured = 1;
        mp.second_state = it.state;
        mp.second_state.depth_write = 0;
        mp.second_state.blend = ZR_BLEND_FIXED_SUBTRACT;
        mp.second_state.fixed_alpha = 128;
        mp.third_state = mp.second_state;
        mp.third_state.blend = ZR_BLEND_FIXED_ADD;
        it.material_programs = &mp;
        it.material_count = 1;
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        zr_scene_draw(f, &it, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
    };
    for (int stage : {ZR_VERTEX_STAGE_PRECISE, ZR_VERTEX_STAGE_FAST, ZR_VERTEX_STAGE_VERY_FAST}) {
        if (zr_scene_set_vertex_stage(ctx, stage, 0) != stage)
            continue;
        for (int mode : {ZR_LIGHTING_VERTEX, ZR_LIGHTING_PIXEL}) {
            ZTEST_CHECK_EQ(zr_scene_set_lighting(ctx, mode), mode);
            for (int lit = 0; lit < 2; lit++) {
                draw(model, lit != 0);
                const bool ok = near(150, 150, 96, 128, 128) && near(250, 150, 192, 128, 128);
                if (!ok) {
                    const uint8_t *a = &pixels[(150 * ZR_GAME_WIDTH + 150) * 4];
                    const uint8_t *b = &pixels[(150 * ZR_GAME_WIDTH + 250) * 4];
                    std::fprintf(stderr, "  stage %d, mode %d, lit %d: emboss gives %d %d %d and %d %d %d\n", stage,
                                 mode, lit, a[0], a[1], a[2], b[0], b[1], b[2]);
                }
                ZTEST_CHECK(ok);
                draw(plain, lit != 0);
                ZTEST_CHECK(near(150, 150, 128, 128, 128) && near(250, 150, 128, 128, 128));
            }
        }
    }
    zr_scene_set_lighting(ctx, ZR_LIGHTING_VERTEX);
    zr_scene_set_vertex_stage(ctx, stage_before, 0);
    zr_model_close(model);
    zr_model_close(plain);
}

/* The field program (ZR_LIGHT_PROGRAM_FIELD) on a quad at x 100 to 300, y 100 to 200 and depth 0.5,
 * grey 128 with the normal along z, under light 0 of 0.5 along z and an ambient of 0.25: the LIGHT
 * routine gives 128 0.5 + 128 0.25 = 96, and the material's colour takes no part. Added to the
 * background (10, 20, 30) by its alpha (ZR_BLEND_ADD, 128 the whole), the alpha shows:
 *  - held to 255, not 128: a vertex alpha of 200 adds 96 200 / 128 = 150,
 *  - the fade by the plane z c - s over the length l = 4, with c = 2: the console's LIGHT loop reads
 *    l for c, so z l = 2 of 4 keeps half the alpha (48 added), the corrected fade and the highlight
 *    routine z c = 1 of 4, a quarter (24 added).
 * The environment routine draws D c without a highlight whatever the specular factor, and a second
 * strip of the vertex color 128 added by the fixed value 64: 64 more. The highlight routine adds its
 * highlight. Then the point lights of the map weighed by distance alone: a point at (200, 150) 100
 * above the quad, as far from each corner (150^2), of a color of 32 150^2 adds 32 to the vertex
 * color of every corner, where the weight by the normal (100 times more) would hold it at 255. */
void field_light(ZrTextureSet *set, const uint8_t set_key[16]) {
    const int stage_before = zr_scene_vertex_stage(ctx);
    std::vector<TestMaterial> materials(1);
    materials[0].log2_width = 6;
    materials[0].log2_height = 4;
    materials[0].width = 64;
    materials[0].height = 16;
    materials[0].color[0] = materials[0].color[1] = materials[0].color[2] = 0.5f;
    materials[0].color[3] = 1.0f;
    std::vector<TestBlock> blocks(2);
    for (int b = 0; b < 2; b++) {
        std::vector<TestVertex> v;
        quad(v, 100, 100, 300, 200, 0, 1);
        for (TestVertex &corner : v) {
            corner.z = 0.5f;
            if (b == 1)
                corner.color[3] = 200;
        }
        blocks[b] = {b ? "field alpha" : "field", true, false, ZR_FAMILY_PLAIN, ZR_VARIANT_LIGHT, {{0, v}}};
    }
    uint8_t key[16];
    for (int i = 0; i < 16; i++)
        key[i] = static_cast<uint8_t>(0xD0 + i);
    const std::vector<uint8_t> twin = build_model_twin(key, blocks, materials, set_key);
    ZrModel *model = zr_model_open_memory(ctx, twin.data(), twin.size());
    ZTEST_CHECK(model != nullptr);
    if (!model)
        return;
    const ZrViewParams view = pixel_view();
    ZrLightParams field = {};
    field.program = ZR_LIGHT_PROGRAM_FIELD;
    field.direction[0][2] = 1.0f;
    for (int k = 0; k < 3; k++) {
        field.color[0][k] = 0.5f;
        field.ambient[k] = 0.25f;
    }
    field.camera[0] = 150;
    field.camera[1] = 150;
    field.camera[2] = 400;
    const float fade[7] = {0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 4.0f, 0.25f};
    auto draw = [&](uint32_t block, const ZrLightParams &lights, uint32_t program, float shine, uint8_t blend,
                    const float *alpha_fade) {
        ZrDrawItem it;
        zr_draw_item_default(&it, model, set, block);
        it.key = 0x9500 + block;
        it.lights = &lights;
        it.state.blend = blend;
        it.alpha_fade = alpha_fade;
        ZrMaterialProgram mp = {};
        mp.program = program;
        mp.second_scale[0] = mp.second_scale[1] = 1.0f;
        for (int k = 0; k < 3; k++)
            mp.specular[k] = shine;
        mp.second_state = it.state;
        mp.second_state.depth_write = 0;
        mp.second_state.blend = ZR_BLEND_FIXED_ADD;
        mp.second_state.fixed_alpha = 64;
        it.material_programs = &mp;
        it.material_count = 1;
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        zr_scene_draw(f, &it, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
    };
    auto grey_at = [](int x, int y) {
        const uint8_t *p = &pixels[(static_cast<size_t>(y) * ZR_GAME_WIDTH + x) * 4];
        return std::array<int, 3>{p[0], p[1], p[2]};
    };
    auto check = [&](const char *what, int stage, int mode, int expected_added) {
        const bool ok = near(150, 150, kBackground[0] + expected_added, kBackground[1] + expected_added,
                             kBackground[2] + expected_added);
        if (!ok) {
            const std::array<int, 3> g = grey_at(150, 150);
            std::fprintf(stderr, "  stage %d, mode %d: field %s gives %d %d %d, expected the background + %d\n", stage,
                         mode, what, g[0], g[1], g[2], expected_added);
        }
        ZTEST_CHECK(ok);
    };
    ZrLightParams fixed = field;
    fixed.flags = ZR_LIGHT_FIX_FADE_PLANE;
    for (int stage : {ZR_VERTEX_STAGE_PRECISE, ZR_VERTEX_STAGE_FAST, ZR_VERTEX_STAGE_VERY_FAST}) {
        if (zr_scene_set_vertex_stage(ctx, stage, 0) != stage)
            continue;
        for (int mode : {ZR_LIGHTING_VERTEX, ZR_LIGHTING_PIXEL}) {
            if (zr_scene_set_lighting(ctx, mode) != mode)
                continue;
            const uint32_t light = ZR_MATERIAL_PROGRAM_LIGHT, highlight = ZR_MATERIAL_PROGRAM_HIGHLIGHT,
                           environment = ZR_MATERIAL_PROGRAM_ENVIRONMENT;
            draw(0, field, light, 0.0f, ZR_BLEND_NONE, nullptr);
            ZTEST_CHECK(near(150, 150, 96, 96, 96));
            draw(1, field, light, 0.0f, ZR_BLEND_ADD, nullptr);
            check("alpha above 128", stage, mode, 150);
            draw(0, field, light, 0.0f, ZR_BLEND_ADD, fade);
            check("fade of the LIGHT routine", stage, mode, 48);
            draw(0, fixed, light, 0.0f, ZR_BLEND_ADD, fade);
            check("corrected fade", stage, mode, 24);
            draw(0, field, highlight, 0.0f, ZR_BLEND_ADD, fade);
            check("fade of the highlight routine", stage, mode, 24);
            draw(0, field, environment, 4.0f, ZR_BLEND_NONE, nullptr);
            ZTEST_CHECK(near(150, 150, 160, 160, 160));
            draw(0, field, highlight, 4.0f, ZR_BLEND_NONE, nullptr);
            const std::array<int, 3> shined = grey_at(150, 150);
            ZTEST_CHECK(shined[0] > 98);
        }
        /* The point lights by distance on the vertex colour program of the map's family. */
        ZTEST_CHECK_EQ(zr_scene_set_lighting(ctx, ZR_LIGHTING_VERTEX), ZR_LIGHTING_VERTEX);
        ZrLightParams map = {};
        map.flags = ZR_LIGHT_POINTS_BY_DISTANCE;
        map.point_count = 1;
        map.point_position[0][0] = 200;
        map.point_position[0][1] = 150;
        map.point_position[0][2] = 100.5f;
        for (int k = 0; k < 3; k++)
            map.point_color[0][k] = 32.0f * 22500.0f;
        for (int by_distance = 0; by_distance < 2; by_distance++) {
            map.flags = by_distance ? ZR_LIGHT_POINTS_BY_DISTANCE : 0u;
            ZrDrawItem it;
            zr_draw_item_default(&it, model, set, 0);
            it.key = 0x9600;
            it.family = ZR_FAMILY_ADD;
            it.variant = ZR_VARIANT_VERTEX_COLOR;
            it.lights = &map;
            ZrFrame *f = begin_frame();
            zr_scene_begin_view(f, &view);
            zr_scene_draw(f, &it, 1);
            zr_scene_end_view(f);
            zr_frame_submit(f);
            read();
            const int expected = by_distance ? 160 : 255;
            if (!near(150, 150, expected, expected, expected)) {
                const std::array<int, 3> g = grey_at(150, 150);
                std::fprintf(stderr, "  stage %d: map point lights (by distance %d) give %d %d %d\n", stage,
                             by_distance, g[0], g[1], g[2]);
            }
            ZTEST_CHECK(near(150, 150, expected, expected, expected));
        }
    }
    zr_scene_set_lighting(ctx, ZR_LIGHTING_VERTEX);
    zr_scene_set_vertex_stage(ctx, stage_before, 0);
    zr_model_close(model);
}

/* The map program's move of the depth (bit 0x1 of a material's vertex-format word): a quad of the
 * vertex colour program (grey 128) drawn after a lit quad (96) that lies 2 units of the screen depth
 * nearer is in front with the bit, which moves it 4 units nearer, and behind without it. */
void map_depth_offset(ZrTextureSet *set, const uint8_t set_key[16]) {
    const int stage_before = zr_scene_vertex_stage(ctx);
    std::vector<TestMaterial> materials(1);
    materials[0].color[3] = 1.0f;
    std::vector<TestBlock> blocks(2);
    for (int b = 0; b < 2; b++) {
        std::vector<TestVertex> v;
        quad(v, 100, 100, 300, 200, 0, 1);
        for (TestVertex &corner : v)
            corner.z = b ? 0.5f - 2.0f / 8000000.0f : 0.5f;
        blocks[b] = {b ? "nearer" : "map", true, false, ZR_FAMILY_PLAIN, ZR_VARIANT_LIGHT, {{0, v}}};
    }
    const std::vector<float> vectors(8 * 9, 0.0f);
    ZrLightParams lights = {};
    lights.direction[0][2] = 1.0f;
    for (int k = 0; k < 3; k++) {
        lights.color[0][k] = 0.5f;
        lights.ambient[k] = 0.25f;
    }
    const ZrViewParams view = pixel_view();
    for (uint32_t format : {0u, 1u}) {
        materials[0].vertex_format = format;
        uint8_t key[16];
        for (int i = 0; i < 16; i++)
            key[i] = static_cast<uint8_t>(0xC0 + i + format);
        const std::vector<uint8_t> twin = build_model_twin(key, blocks, materials, set_key, 7, &vectors);
        ZrModel *model = zr_model_open_memory(ctx, twin.data(), twin.size());
        ZTEST_CHECK(model != nullptr);
        if (!model)
            return;
        for (int stage : {ZR_VERTEX_STAGE_PRECISE, ZR_VERTEX_STAGE_FAST, ZR_VERTEX_STAGE_VERY_FAST}) {
            if (zr_scene_set_vertex_stage(ctx, stage, 0) != stage)
                continue;
            ZrDrawItem items[2];
            zr_draw_item_default(&items[0], model, set, 1);
            items[0].key = 0x9700;
            items[0].lights = &lights;
            zr_draw_item_default(&items[1], model, set, 0);
            items[1].key = 0x9701;
            items[1].variant = ZR_VARIANT_VERTEX_COLOR;
            items[1].lights = &lights;
            for (ZrDrawItem &it : items) {
                it.state.depth_test = ZR_DEPTH_GEQUAL;
                it.state.depth_write = 1;
            }
            ZrFrame *f = begin_frame();
            zr_scene_begin_view(f, &view);
            zr_scene_draw(f, items, 2);
            zr_scene_end_view(f);
            zr_frame_submit(f);
            read();
            const int expected = format ? 128 : 96;
            const bool ok = near(150, 150, expected, expected, expected);
            if (!ok)
                std::fprintf(stderr, "  stage %d, vertex format %u: the map quad's pixel is %d, expected %d\n", stage,
                             format, pixels[(150 * ZR_GAME_WIDTH + 150) * 4], expected);
            ZTEST_CHECK(ok);
        }
        zr_model_close(model);
    }
    zr_scene_set_vertex_stage(ctx, stage_before, 0);
}

/* ZrMaterialProgram.keep_beyond and the near-plane gap (0 < w < near, where z < -w): two vertical
 * triangles of a block without normals (one with a vertex beyond [-w, +w] in x, one with a vertex
 * in front of the near plane) are dropped by stage_ground_guard when keep_beyond is 0 and drawn
 * when keep_beyond is 1, identically on the processor and the card. */
void material_keep_beyond(ZrTextureSet *set, const uint8_t set_key[16]) {
    const int stage_before = zr_scene_vertex_stage(ctx);
    std::vector<TestMaterial> materials(1);
    std::vector<TestBlock> blocks(2);
    blocks[0] = {"beyond_xy",
                 false,
                 false,
                 ZR_FAMILY_PLAIN,
                 ZR_VARIANT_VERTEX_COLOR,
                 {{0, {vertex(-300, 100, 0, 180, 120, 60), vertex(300, 100, 0, 180, 120, 60),
                       vertex(300, 300, 0, 180, 120, 60)}}}};
    blocks[1] = {"front_near",
                 false,
                 false,
                 ZR_FAMILY_PLAIN,
                 ZR_VARIANT_VERTEX_COLOR,
                 {{0, {vertex(50, 50, -1.5f, 60, 180, 120), vertex(350, 50, 0, 60, 180, 120),
                       vertex(350, 350, 0, 60, 180, 120)}}}};
    uint8_t key[16];
    for (int i = 0; i < 16; i++)
        key[i] = static_cast<uint8_t>(0xD0 + i);
    const std::vector<uint8_t> twin = build_model_twin(key, blocks, materials, set_key);
    ZrModel *model = zr_model_open_memory(ctx, twin.data(), twin.size());
    ZTEST_CHECK(model != nullptr);
    if (!model)
        return;
    const ZrViewParams view = pixel_view();
    for (uint32_t keep : {0u, 1u}) {
        ZrMaterialProgram program = {};
        program.program = ZR_MATERIAL_PROGRAM_LIGHT;
        program.second_scale[0] = program.second_scale[1] = 1.0f;
        program.keep_beyond = keep;
        for (int stage :
             {ZR_VERTEX_STAGE_PRECISE, ZR_VERTEX_STAGE_FAST, ZR_VERTEX_STAGE_VERY_FAST, ZR_VERTEX_STAGE_COMPARE}) {
            if (zr_scene_set_vertex_stage(ctx, stage, 0) != stage)
                continue;
            ZrVertexStageCompare before = {}, after = {};
            if (stage == ZR_VERTEX_STAGE_COMPARE)
                zr_scene_vertex_stage_compare(&before);
            for (uint32_t b = 0; b < 2; b++) {
                ZrDrawItem it;
                zr_draw_item_default(&it, model, set, b);
                it.key = 0x9800u + b;
                it.material_programs = &program;
                it.material_count = 1;
                ZrFrame *f = begin_frame();
                zr_scene_begin_view(f, &view);
                zr_scene_draw(f, &it, 1);
                zr_scene_end_view(f);
                zr_frame_submit(f);
                zr_scene_settle(ctx);
                read();
                const int px = b == 0 ? 200 : 280;
                const int py = b == 0 ? 160 : 140;
                if (keep) {
                    const double r = b == 0 ? 180 : 60;
                    const double g = b == 0 ? 120 : 180;
                    const double bl = b == 0 ? 60 : 120;
                    ZTEST_CHECK(near(px, py, r, g, bl));
                } else {
                    ZTEST_CHECK(background(px, py));
                }
            }
            if (stage == ZR_VERTEX_STAGE_COMPARE) {
                zr_scene_vertex_stage_compare(&after);
                const ZrVertexStageDiff &d0 = before.integer[ZR_FAMILY_PLAIN][ZR_VARIANT_VERTEX_COLOR];
                const ZrVertexStageDiff &d1 = after.integer[ZR_FAMILY_PLAIN][ZR_VARIANT_VERTEX_COLOR];
                ZTEST_CHECK_EQ(d1.differ - d0.differ, 0u);
                ZTEST_CHECK_EQ(d1.triangles_differ - d0.triangles_differ, 0u);
            }
        }
    }
    zr_model_close(model);
    zr_scene_set_vertex_stage(ctx, stage_before, 0);
}

/* A texture animation: a material with three frames shows the frame of the logic frame (the count of
 * logic frames modulo the number of frames), and an item's set-up is kept by the frame it shows, so
 * that the set-up of a frame is taken again when the animation comes back to it. */
void texture_animation() {
    uint8_t set_key[16], key[16];
    for (int i = 0; i < 16; i++) {
        set_key[i] = static_cast<uint8_t>(0x30 + i);
        key[i] = static_cast<uint8_t>(0xE0 + i);
    }
    /* Three images of 16 x 16: red, green and blue. */
    const uint8_t colors[3][3] = {{200, 0, 0}, {0, 200, 0}, {0, 0, 200}};
    std::vector<TestImage> images(3);
    for (uint32_t i = 0; i < 3; i++) {
        images[i] = TestImage{16, 16, i * 8, 1, 0, 0, 0, kNone, std::vector<uint8_t>(16 * 16 * 4)};
        for (int p = 0; p < 16 * 16; p++) {
            std::memcpy(&images[i].rgba[p * 4], colors[i], 3);
            images[i].rgba[p * 4 + 3] = 128;
        }
    }
    const std::vector<uint8_t> set_twin = build_texture_twin(set_key, images);
    /* Material 0 is the animation, 1 to 3 its frames, each with one of the images. */
    std::vector<TestMaterial> materials(4);
    for (uint32_t i = 0; i < 4; i++) {
        TestMaterial &m = materials[i];
        m.textured = true;
        m.log2_width = m.log2_height = 4;
        m.width = m.height = 16;
        m.bound_image = i == 0 ? 0 : i - 1;
        m.base_block = m.bound_image * 8;
    }
    materials[0].frame_first = 1;
    materials[0].frame_count = 3;
    std::vector<TestVertex> v;
    quad(v, 100, 100, 164, 164, 0, 1);
    std::vector<TestBlock> blocks(1);
    blocks[0] = {"animated", false, false, ZR_FAMILY_PLAIN, ZR_VARIANT_VERTEX_COLOR, {{0, v}}};
    const std::vector<uint8_t> twin = build_model_twin(key, blocks, materials, set_key, 3);
    ZrModel *model = zr_model_open_memory(ctx, twin.data(), twin.size());
    ZrTextureSet *set = zr_texture_set_open_memory(ctx, set_twin.data(), set_twin.size());
    ZTEST_CHECK(model != nullptr);
    ZTEST_CHECK(set != nullptr);
    if (model && set) {
        const ZrViewParams view = pixel_view();
        const ZrtClockMode mode = zrt_clock_mode();
        zrt_clock_set_mode(ZRT_CLOCK_STEP);
        /* Two turns of the animation, each logic frame drawn twice. */
        for (int n = 0; n < 6; n++) {
            const uint64_t before = zrt_clock_frame_count();
            zrt_clock_mark_span(2, true);
            const uint64_t logic = zrt_clock_frame_count();
            ZTEST_CHECK_EQ(logic, before + 1);
            const uint8_t *expected = colors[logic % 3];
            for (int draw = 0; draw < 2; draw++) {
                ZrDrawItem it;
                zr_draw_item_default(&it, model, set, 0);
                it.key = 0xA100u;
                ZrFrame *f = begin_frame();
                zr_scene_begin_view(f, &view);
                zr_scene_draw(f, &it, 1);
                zr_scene_end_view(f);
                ZrSceneStats stats;
                zr_scene_stats(f, &stats);
                zr_frame_submit(f);
                read();
                ZTEST_CHECK(near(132, 132, expected[0], expected[1], expected[2], 5));
                /* A frame drawn again, or a frame of the second turn, takes the kept set-up. */
                ZTEST_CHECK_EQ(stats.items_prepared, (draw == 0 && n < 3) ? 1u : 0u);
            }
        }
        zrt_clock_set_mode(mode);
    }
    if (model)
        zr_model_close(model);
    if (set)
        zr_texture_set_close(set);
}

/* stage_ground_guard / ground_skip: a flat horizontal triangle with a vertex beyond the original's
 * clip volume is kept when upward-facing below the camera (ground) or when all vertices have w > 0,
 * and dropped when it has w <= 0 and either lies wholly above the camera's world Y (overhead prop)
 * or faces downward in the world (ceiling viewed from above, even when below the camera's Y, across
 * both even and odd strip parity), identically on the processor and the card. */
void ground_guard_overhead(ZrTextureSet *set, const uint8_t set_key[16]) {
    const int stage_before = zr_scene_vertex_stage(ctx);
    const float n = 0.5f, far_plane = 100.0f, t = 0.4f, aspect = 512.0f / 448.0f, guard = 8.0f, range = 16000000.0f;
    ZrViewParams persp = pixel_view();
    std::memset(persp.clip_matrix, 0, sizeof(persp.clip_matrix));
    persp.clip_matrix[0] = 1.0f / (t * guard * aspect);
    persp.clip_matrix[5] = 1.0f / (t * guard);
    persp.clip_matrix[10] = -(far_plane + n) / (far_plane - n);
    persp.clip_matrix[11] = -1.0f;
    persp.clip_matrix[14] = -2.0f * far_plane * n / (far_plane - n);
    persp.screen_scale[0] = 256.0f * guard;
    persp.screen_scale[1] = -224.0f * guard;
    persp.screen_scale[2] = -range / 2;
    persp.screen_offset[0] = 2048.0f;
    persp.screen_offset[1] = 2048.0f;
    persp.screen_offset[2] = range / 2;
    persp.camera.id = 92;
    persp.camera.flags = ZR_VIEW_CAMERA_VALID;
    identity(persp.camera.view);
    persp.camera.position[0] = 0.0f;
    persp.camera.position[1] = 0.0f;
    persp.camera.position[2] = 0.0f;
    persp.camera.position[3] = 1.0f;
    persp.camera.tan_half_fov = t;
    persp.camera.aspect = aspect;
    persp.camera.guard = guard;
    persp.camera.near_z = n;
    persp.camera.far_z = far_plane;

    std::vector<TestMaterial> materials(1);
    std::vector<TestBlock> blocks(10);
    blocks[0] = {"overhead_w_neg",
                 false,
                 false,
                 ZR_FAMILY_PLAIN,
                 ZR_VARIANT_VERTEX_COLOR,
                 {{0, {vertex(0.0f, 0.1f, -2.0f, 180, 120, 60), vertex(-5.0f, 0.1f, 0.2f, 180, 120, 60),
                       vertex(5.0f, 0.1f, 0.2f, 180, 120, 60)}}}};
    blocks[1] = {"overhead_w_pos",
                 false,
                 false,
                 ZR_FAMILY_PLAIN,
                 ZR_VARIANT_VERTEX_COLOR,
                 {{0, {vertex(0.0f, 0.1f, -2.0f, 120, 60, 180), vertex(-10.0f, 0.1f, -0.55f, 120, 60, 180),
                       vertex(10.0f, 0.1f, -0.55f, 120, 60, 180)}}}};
    blocks[2] = {"ground_w_neg",
                 false,
                 false,
                 ZR_FAMILY_PLAIN,
                 ZR_VARIANT_VERTEX_COLOR,
                 {{0, {vertex(0.0f, -0.1f, -2.0f, 60, 180, 120), vertex(-5.0f, -0.1f, 0.2f, 60, 180, 120),
                       vertex(5.0f, -0.1f, 0.2f, 60, 180, 120)}}}};
    blocks[3] = {"ceiling_below_w_neg_even",
                 false,
                 false,
                 ZR_FAMILY_PLAIN,
                 ZR_VARIANT_VERTEX_COLOR,
                 {{0, {vertex(0.0f, -0.1f, -2.0f, 180, 120, 60), vertex(5.0f, -0.1f, 0.2f, 180, 120, 60),
                       vertex(-5.0f, -0.1f, 0.2f, 180, 120, 60)}}}};
    blocks[4] = {"ceiling_below_w_neg_odd",
                 false,
                 false,
                 ZR_FAMILY_PLAIN,
                 ZR_VARIANT_VERTEX_COLOR,
                 {{0, {vertex(0.0f, -0.1f, -2.0f, 180, 120, 60), vertex(0.0f, -0.1f, -2.0f, 180, 120, 60),
                       vertex(-5.0f, -0.1f, 0.2f, 180, 120, 60), vertex(5.0f, -0.1f, 0.2f, 180, 120, 60)}}}};
    blocks[5] = {"ground_w_neg_odd",
                 false,
                 false,
                 ZR_FAMILY_PLAIN,
                 ZR_VARIANT_VERTEX_COLOR,
                 {{0, {vertex(0.0f, -0.1f, -2.0f, 60, 180, 120), vertex(0.0f, -0.1f, -2.0f, 60, 180, 120),
                       vertex(5.0f, -0.1f, 0.2f, 60, 180, 120), vertex(-5.0f, -0.1f, 0.2f, 60, 180, 120)}}}};
    blocks[6] = {"ceiling_below_w_pos",
                 false,
                 false,
                 ZR_FAMILY_PLAIN,
                 ZR_VARIANT_VERTEX_COLOR,
                 {{0, {vertex(0.0f, -0.1f, -2.0f, 180, 120, 60), vertex(10.0f, -0.1f, -0.55f, 180, 120, 60),
                       vertex(-10.0f, -0.1f, -0.55f, 180, 120, 60)}}}};
    /* Sloped upward-facing surface rising above camera Y within 0.25 units of the camera (e.g. ev2380 console): dropped. */
    blocks[7] = {"sloped_close_console_w_neg",
                 false,
                 false,
                 ZR_FAMILY_PLAIN,
                 ZR_VARIANT_VERTEX_COLOR,
                 {{0, {vertex(0.0f, 0.22f, -2.0f, 180, 120, 60), vertex(-5.0f, -0.044f, 0.2f, 180, 120, 60),
                       vertex(5.0f, -0.044f, 0.2f, 180, 120, 60)}}}};
    /* Uphill ramp rising above camera Y with >= 0.25 clearance above its plane: kept. */
    blocks[8] = {"uphill_ramp_w_neg",
                 false,
                 false,
                 ZR_FAMILY_PLAIN,
                 ZR_VARIANT_VERTEX_COLOR,
                 {{0, {vertex(0.0f, 0.5f, -2.0f, 60, 180, 120), vertex(-5.0f, -0.6f, 0.2f, 60, 180, 120),
                       vertex(5.0f, -0.6f, 0.2f, 60, 180, 120)}}}};
    /* Downward-facing sloped ceiling straddling camera Y with w <= 0: dropped. */
    blocks[9] = {"sloped_ceiling_straddle_w_neg",
                 false,
                 false,
                 ZR_FAMILY_PLAIN,
                 ZR_VARIANT_VERTEX_COLOR,
                 {{0, {vertex(0.0f, 0.5f, -2.0f, 180, 120, 60), vertex(5.0f, -0.6f, 0.2f, 180, 120, 60),
                       vertex(-5.0f, -0.6f, 0.2f, 180, 120, 60)}}}};
    uint8_t key[16];
    for (int i = 0; i < 16; i++)
        key[i] = static_cast<uint8_t>(0xD2 + i);
    const std::vector<uint8_t> twin = build_model_twin(key, blocks, materials, set_key);
    ZrModel *model = zr_model_open_memory(ctx, twin.data(), twin.size());
    ZTEST_CHECK(model != nullptr);
    if (!model)
        return;
    for (int stage :
         {ZR_VERTEX_STAGE_PRECISE, ZR_VERTEX_STAGE_FAST, ZR_VERTEX_STAGE_VERY_FAST, ZR_VERTEX_STAGE_COMPARE}) {
        if (zr_scene_set_vertex_stage(ctx, stage, 0) != stage)
            continue;
        ZrVertexStageCompare before = {}, after = {};
        if (stage == ZR_VERTEX_STAGE_COMPARE)
            zr_scene_vertex_stage_compare(&before);
        for (uint32_t b = 0; b < 10; b++) {
            ZrDrawItem it;
            zr_draw_item_default(&it, model, set, b);
            it.key = 0x9900u + b;
            ZrFrame *f = begin_frame();
            zr_scene_begin_view(f, &persp);
            zr_scene_draw(f, &it, 1);
            zr_scene_end_view(f);
            zr_frame_submit(f);
            zr_scene_settle(ctx);
            read();
            if (b == 0 || b == 7) {
                ZTEST_CHECK(background(256, 168));
            } else if (b == 1) {
                ZTEST_CHECK(near(256, 168, 120, 60, 180));
            } else if (b == 2 || b == 5) {
                ZTEST_CHECK(near(256, 280, 60, 180, 120));
            } else if (b == 3 || b == 4) {
                ZTEST_CHECK(background(256, 280));
            } else if (b == 6) {
                ZTEST_CHECK(near(256, 280, 180, 120, 60));
            } else if (b == 8) {
                ZTEST_CHECK(near(256, 224, 60, 180, 120));
            } else {
                ZTEST_CHECK(background(256, 224));
            }
        }
        if (stage == ZR_VERTEX_STAGE_COMPARE) {
            zr_scene_vertex_stage_compare(&after);
            const ZrVertexStageDiff &d0 = before.integer[ZR_FAMILY_PLAIN][ZR_VARIANT_VERTEX_COLOR];
            const ZrVertexStageDiff &d1 = after.integer[ZR_FAMILY_PLAIN][ZR_VARIANT_VERTEX_COLOR];
            ZTEST_CHECK_EQ(d1.differ - d0.differ, 0u);
            ZTEST_CHECK_EQ(d1.triangles_differ - d0.triangles_differ, 0u);
        }
    }
    zr_model_close(model);
    zr_scene_set_vertex_stage(ctx, stage_before, 0);
}

/* ZR_ITEM_KEEP_SLOPED: a sloped canopy triangle (|n.y| ~= 0.59, steeper than the 45-degree ground
 * rule) crossing w <= 0 is dropped without ZR_ITEM_KEEP_SLOPED and kept with it, whereas a vertical
 * wall/hologram triangle (n.y == 0) crossing w <= 0 stays dropped in both cases, identically across
 * every vertex stage. */
void ground_guard_keep_sloped(ZrTextureSet *set, const uint8_t set_key[16]) {
    const int stage_before = zr_scene_vertex_stage(ctx);
    const float n = 0.5f, far_plane = 100.0f, t = 0.4f, aspect = 512.0f / 448.0f, guard = 8.0f, range = 16000000.0f;
    ZrViewParams persp = pixel_view();
    std::memset(persp.clip_matrix, 0, sizeof(persp.clip_matrix));
    persp.clip_matrix[0] = 1.0f / (t * guard * aspect);
    persp.clip_matrix[5] = 1.0f / (t * guard);
    persp.clip_matrix[10] = -(far_plane + n) / (far_plane - n);
    persp.clip_matrix[11] = -1.0f;
    persp.clip_matrix[14] = -2.0f * far_plane * n / (far_plane - n);
    persp.screen_scale[0] = 256.0f * guard;
    persp.screen_scale[1] = -224.0f * guard;
    persp.screen_scale[2] = -range / 2;
    persp.screen_offset[0] = 2048.0f;
    persp.screen_offset[1] = 2048.0f;
    persp.screen_offset[2] = range / 2;
    persp.camera.id = 93;
    persp.camera.flags = ZR_VIEW_CAMERA_VALID;
    identity(persp.camera.view);
    persp.camera.position[3] = 1.0f;
    persp.camera.tan_half_fov = t;
    persp.camera.aspect = aspect;
    persp.camera.guard = guard;
    persp.camera.near_z = n;
    persp.camera.far_z = far_plane;

    std::vector<TestMaterial> materials(1);
    std::vector<TestBlock> blocks(2);
    blocks[0] = {"sloped_canopy_w_neg",
                 false,
                 false,
                 ZR_FAMILY_PLAIN,
                 ZR_VARIANT_VERTEX_COLOR,
                 {{0, {vertex(-3.0f, -1.2f, -2.0f, 60, 180, 120), vertex(3.0f, -1.2f, -2.0f, 60, 180, 120),
                       vertex(0.0f, 1.8f, 0.2f, 60, 180, 120)}}}};
    blocks[1] = {"vertical_wall_w_neg",
                 false,
                 false,
                 ZR_FAMILY_PLAIN,
                 ZR_VARIANT_VERTEX_COLOR,
                 {{0, {vertex(-3.0f, -1.5f, -1.0f, 180, 60, 120), vertex(-3.0f, 1.5f, -1.0f, 180, 60, 120),
                       vertex(3.0f, 0.0f, 0.2f, 180, 60, 120)}}}};
    uint8_t key[16];
    for (int i = 0; i < 16; i++)
        key[i] = static_cast<uint8_t>(0xD4 + i);
    const std::vector<uint8_t> twin = build_model_twin(key, blocks, materials, set_key);
    ZrModel *model = zr_model_open_memory(ctx, twin.data(), twin.size());
    ZTEST_CHECK(model != nullptr);
    if (!model)
        return;
    for (uint32_t sloped : {0u, 1u}) {
        for (int stage :
             {ZR_VERTEX_STAGE_PRECISE, ZR_VERTEX_STAGE_FAST, ZR_VERTEX_STAGE_VERY_FAST, ZR_VERTEX_STAGE_COMPARE}) {
            if (zr_scene_set_vertex_stage(ctx, stage, 0) != stage)
                continue;
            ZrVertexStageCompare before = {}, after = {};
            if (stage == ZR_VERTEX_STAGE_COMPARE)
                zr_scene_vertex_stage_compare(&before);
            for (uint32_t b = 0; b < 2; b++) {
                ZrDrawItem it;
                zr_draw_item_default(&it, model, set, b);
                it.key = 0x9980u + b + sloped * 4u;
                if (sloped)
                    it.flags |= ZR_ITEM_KEEP_SLOPED;
                ZrFrame *f = begin_frame();
                zr_scene_begin_view(f, &persp);
                zr_scene_draw(f, &it, 1);
                zr_scene_end_view(f);
                zr_frame_submit(f);
                zr_scene_settle(ctx);
                read();
                if (b == 0 && sloped) {
                    ZTEST_CHECK(near(256, 224, 60, 180, 120));
                } else {
                    ZTEST_CHECK(background(256, 224));
                }
            }
            if (stage == ZR_VERTEX_STAGE_COMPARE) {
                zr_scene_vertex_stage_compare(&after);
                const ZrVertexStageDiff &d0 = before.integer[ZR_FAMILY_PLAIN][ZR_VARIANT_VERTEX_COLOR];
                const ZrVertexStageDiff &d1 = after.integer[ZR_FAMILY_PLAIN][ZR_VARIANT_VERTEX_COLOR];
                ZTEST_CHECK_EQ(d1.differ - d0.differ, 0u);
                ZTEST_CHECK_EQ(d1.triangles_differ - d0.triangles_differ, 0u);
            }
        }
    }
    zr_model_close(model);
    zr_scene_set_vertex_stage(ctx, stage_before, 0);
}

/* Conservative per-item frustum culling inside zr_scene_draw: rigid blocks, 2-bone skinned blocks
 * (including ZR_ITEM_MIRROR_Y), straddling near/edge blocks, and never-cull guards (draw-all,
 * non-camera views, break-up, auxiliary role, and position shape-blending). */
void frustum_cull_items(ZrTextureSet *set, const uint8_t set_key[16]) {
    const float n = 0.5f, far_plane = 100.0f, t = 0.4f, aspect = 512.0f / 448.0f, guard = 8.0f, range = 16000000.0f;
    ZrViewParams persp = pixel_view();
    std::memset(persp.clip_matrix, 0, sizeof(persp.clip_matrix));
    persp.clip_matrix[0] = 1.0f / (t * guard * aspect);
    persp.clip_matrix[5] = 1.0f / (t * guard);
    persp.clip_matrix[10] = -(far_plane + n) / (far_plane - n);
    persp.clip_matrix[11] = -1.0f;
    persp.clip_matrix[14] = -2.0f * far_plane * n / (far_plane - n);
    persp.screen_scale[0] = 256.0f * guard;
    persp.screen_scale[1] = -224.0f * guard;
    persp.screen_scale[2] = -range / 2;
    persp.screen_offset[0] = 2048.0f;
    persp.screen_offset[1] = 2048.0f;
    persp.screen_offset[2] = range / 2;
    persp.camera.id = 91;
    persp.camera.flags = ZR_VIEW_CAMERA_VALID;
    identity(persp.camera.view);
    persp.camera.tan_half_fov = t;
    persp.camera.aspect = aspect;
    persp.camera.guard = guard;
    persp.camera.near_z = n;
    persp.camera.far_z = far_plane;

    auto quad_xy = [](float x0, float y0, float x1, float y1, float z, float r, float g, float b) {
        return std::vector<TestVertex>{
            vertex(x0, y0, z, r, g, b),
            vertex(x1, y0, z, r, g, b),
            vertex(x0, y1, z, r, g, b),
            vertex(x1, y1, z, r, g, b),
        };
    };

    std::vector<FeatureMaterial> mats(1);
    std::vector<FeatureBlock> blocks(4);
    /* 0: rigid unit quad in XY at z = 0 */
    blocks[0].name = "rigid";
    blocks[0].family = ZR_FAMILY_PLAIN;
    blocks[0].variant = ZR_VARIANT_VERTEX_COLOR;
    blocks[0].vertices = quad_xy(-1.0f, -1.0f, 1.0f, 1.0f, 0.0f, 128, 64, 32);
    /* 1: rigid upward-facing sloped quad straddling camera near plane (z from -4 to +2) */
    blocks[1].name = "straddle";
    blocks[1].family = ZR_FAMILY_PLAIN;
    blocks[1].variant = ZR_VARIANT_VERTEX_COLOR;
    blocks[1].vertices = {
        vertex(2.0f, 2.0f, -4.0f, 32, 128, 64),
        vertex(-2.0f, 2.0f, -4.0f, 32, 128, 64),
        vertex(2.0f, -2.0f, 2.0f, 32, 128, 64),
        vertex(-2.0f, -2.0f, 2.0f, 32, 128, 64),
    };
    /* 2: 2-bone skinned quad whose bind-pose vertices live far off-screen at x = 100 */
    blocks[2].name = "skinned";
    blocks[2].family = ZR_FAMILY_ENV;
    blocks[2].variant = ZR_VARIANT_VERTEX_COLOR;
    blocks[2].joint_mode = 2;
    blocks[2].vertices = quad_xy(99.0f, -1.0f, 101.0f, 1.0f, 0.0f, 64, 32, 128);
    blocks[2].joint_indices = {0, 1, 255, 255, 0, 1, 255, 255, 0, 1, 255, 255, 0, 1, 255, 255};
    blocks[2].joint_weights = {0.5f, 0.5f, 0, 0, 0.5f, 0.5f, 0, 0, 0.5f, 0.5f, 0, 0, 0.5f, 0.5f, 0, 0};
    /* 3: position shape-blended quad (must never be culled) */
    blocks[3].name = "morph";
    blocks[3].family = ZR_FAMILY_PLAIN;
    blocks[3].variant = ZR_VARIANT_VERTEX_COLOR;
    blocks[3].vertices = quad_xy(-1.0f, -1.0f, 1.0f, 1.0f, 0.0f, 100, 100, 100);
    blocks[3].morph_enabled = true;
    blocks[3].shape_kind = 0;
    blocks[3].morph_quadwords = 4;
    blocks[3].morph.assign(4 * 4 * 4, 0.0f);

    uint8_t key[16];
    for (int i = 0; i < 16; i++)
        key[i] = static_cast<uint8_t>(0xE0 + i);
    const std::vector<uint8_t> twin = build_feature_twin(key, blocks, mats, set_key);
    ZrModel *model = zr_model_open_memory(ctx, twin.data(), twin.size());
    ZTEST_CHECK(model != nullptr);
    if (!model)
        return;

    auto run_item = [&](const ZrViewParams &v, const ZrDrawItem &it, ZrSceneStats &st) {
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &v);
        zr_scene_draw(f, &it, 1);
        zr_scene_end_view(f);
        zr_scene_stats(f, &st);
        zr_frame_submit(f);
        zr_scene_settle(ctx);
    };
    auto translate = [](float m[16], float tx, float ty, float tz) {
        identity(m);
        m[12] = tx;
        m[13] = ty;
        m[14] = tz;
    };

    /* 1. Rigid block on-screen at z = -10: drawn, 0 culled. */
    {
        float part[16];
        translate(part, 0.0f, 0.0f, -10.0f);
        ZrDrawItem it;
        zr_draw_item_default(&it, model, set, 0);
        it.part_matrix = part;
        ZrSceneStats st;
        run_item(persp, it, st);
        read();
        ZTEST_CHECK_EQ(st.items_culled, 0u);
        ZTEST_CHECK_EQ(st.items_skipped, 0u);
        ZTEST_CHECK(st.vertices_in > 0u);
        ZTEST_CHECK(near(256, 224, 128, 64, 32));
    }

    /* 2. Rigid block strictly outside each of the 6 frustum half-spaces (left, right, top, bottom,
     * behind camera, beyond far plane): culled cleanly before vertex stage. */
    const float offscreen[6][3] = {
        {-20.0f, 0.0f, -10.0f},  /* left */
        {20.0f, 0.0f, -10.0f},   /* right */
        {0.0f, 20.0f, -10.0f},   /* above */
        {0.0f, -20.0f, -10.0f},  /* below */
        {0.0f, 0.0f, 5.0f},      /* behind camera */
        {0.0f, 0.0f, -150.0f},   /* beyond far plane */
    };
    for (int k = 0; k < 6; k++) {
        float part[16];
        translate(part, offscreen[k][0], offscreen[k][1], offscreen[k][2]);
        ZrDrawItem it;
        zr_draw_item_default(&it, model, set, 0);
        it.part_matrix = part;
        ZrSceneStats st;
        run_item(persp, it, st);
        ZTEST_CHECK_EQ(st.items_culled, 1u);
        ZTEST_CHECK_EQ(st.items_skipped, 1u);
        ZTEST_CHECK_EQ(st.vertices_in, 0u);
        ZTEST_CHECK_EQ(st.draws, 0u);
    }

    /* 3. Rigid block straddling the left edge at z = -10 (half-width at z = -10 is ~4.57): NOT culled. */
    {
        float part[16];
        translate(part, -5.0f, 0.0f, -10.0f);
        ZrDrawItem it;
        zr_draw_item_default(&it, model, set, 0);
        it.part_matrix = part;
        ZrSceneStats st;
        run_item(persp, it, st);
        ZTEST_CHECK_EQ(st.items_culled, 0u);
        ZTEST_CHECK(st.vertices_in > 0u);
    }

    /* 4. Rigid block straddling the near plane (z from -4 to +2): NOT culled, draws pixels. */
    {
        ZrDrawItem it;
        zr_draw_item_default(&it, model, set, 1);
        ZrSceneStats st;
        run_item(persp, it, st);
        read();
        ZTEST_CHECK_EQ(st.items_culled, 0u);
        ZTEST_CHECK(st.vertices_in > 0u);
        ZTEST_CHECK(near(256, 224, 32, 128, 64));
    }

    /* 5. Skinned block: bind pose is at x = 100, bones move it to (0, 0, -10) -> NOT culled, drawn. */
    {
        float bones[2 * 16];
        translate(bones, -100.0f, 0.0f, -10.0f);
        translate(bones + 16, -100.0f, 0.0f, -10.0f);
        ZrDrawItem it;
        zr_draw_item_default(&it, model, set, 2);
        it.bone_matrices = bones;
        it.bone_count = 2;
        ZrSceneStats st;
        run_item(persp, it, st);
        read();
        ZTEST_CHECK_EQ(st.items_culled, 0u);
        ZTEST_CHECK(st.vertices_in > 0u);
        ZTEST_CHECK(near(256, 224, 64, 32, 128));
    }

    /* 6. Skinned block: bones move it far right (x = 50, z = -10) -> CULLED. */
    {
        float bones[2 * 16];
        translate(bones, -50.0f, 0.0f, -10.0f);
        translate(bones + 16, -50.0f, 0.0f, -10.0f);
        ZrDrawItem it;
        zr_draw_item_default(&it, model, set, 2);
        it.bone_matrices = bones;
        it.bone_count = 2;
        ZrSceneStats st;
        run_item(persp, it, st);
        ZTEST_CHECK_EQ(st.items_culled, 1u);
        ZTEST_CHECK_EQ(st.vertices_in, 0u);
    }

    /* 7. Skinned block with ZR_ITEM_MIRROR_Y (both single-sided and two-sided): bone places vertices
     * at y = +6 (above view without mirror), mirror flips to y = -6, part_matrix shifts y by +6 ->
     * y = 0 (on-screen!). */
    {
        float bones[2 * 16], part[16];
        translate(bones, -100.0f, 6.0f, 0.0f);
        translate(bones + 16, -100.0f, 6.0f, 0.0f);
        translate(part, 0.0f, 6.0f, -10.0f);
        ZrDrawItem it;
        zr_draw_item_default(&it, model, set, 2);
        it.sides = ZR_SIDES_FRONT;
        it.flags |= ZR_ITEM_MIRROR_Y;
        it.part_matrix = part;
        it.bone_matrices = bones;
        it.bone_count = 2;
        ZrSceneStats st;
        run_item(persp, it, st);
        ZTEST_CHECK_EQ(st.items_culled, 0u);
        ZTEST_CHECK(st.vertices_in > 0u);
        /* Two-sided (ZR_SIDES_BOTH) also mirrors Y cleanly (e.g. floor-reflection clones). */
        it.sides = ZR_SIDES_BOTH;
        run_item(persp, it, st);
        read();
        ZTEST_CHECK_EQ(st.items_culled, 0u);
        ZTEST_CHECK(st.vertices_in > 0u);
        ZTEST_CHECK(near(256, 224, 64, 32, 128));
        /* Without mirror (y = +12 at z = -10, far above view), it is culled. */
        it.flags &= ~static_cast<uint16_t>(ZR_ITEM_MIRROR_Y);
        run_item(persp, it, st);
        ZTEST_CHECK_EQ(st.items_culled, 1u);
        ZTEST_CHECK_EQ(st.vertices_in, 0u);
    }

    /* 8. Never-cull guards on an off-screen block: DRAW_ALL, non-camera view, break_up, AUX, morph. */
    {
        float far_left[16];
        translate(far_left, -40.0f, 0.0f, -10.0f);
        ZrSceneStats st;

        /* ZR_VIEW_CAMERA_DRAW_ALL */
        ZrViewParams draw_all = persp;
        draw_all.camera.flags |= ZR_VIEW_CAMERA_DRAW_ALL;
        ZrDrawItem it;
        zr_draw_item_default(&it, model, set, 0);
        it.part_matrix = far_left;
        run_item(draw_all, it, st);
        ZTEST_CHECK_EQ(st.items_culled, 0u);
        ZTEST_CHECK(st.vertices_in > 0u);

        /* Without ZR_VIEW_CAMERA_VALID */
        ZrViewParams no_cam = persp;
        no_cam.camera.flags = 0;
        run_item(no_cam, it, st);
        ZTEST_CHECK_EQ(st.items_culled, 0u);
        ZTEST_CHECK(st.vertices_in > 0u);

        /* ZR_ROLE_AUX */
        it.role = ZR_ROLE_AUX;
        run_item(persp, it, st);
        ZTEST_CHECK_EQ(st.items_culled, 0u);
        ZTEST_CHECK(st.vertices_in > 0u);

        /* ZrBreakUp */
        ZrBreakUp bu = {};
        bu.mode = ZR_BREAK_UP_DRIFT;
        it.role = ZR_ROLE_MAIN;
        it.break_up = &bu;
        run_item(persp, it, st);
        ZTEST_CHECK_EQ(st.items_culled, 0u);
        ZTEST_CHECK(st.vertices_in > 0u);

        /* Position morph (shape blend) */
        ZrDrawItem morph_it;
        zr_draw_item_default(&morph_it, model, set, 3);
        morph_it.part_matrix = far_left;
        run_item(persp, morph_it, st);
        ZTEST_CHECK_EQ(st.items_culled, 0u);
        ZTEST_CHECK(st.vertices_in > 0u);
    }

    zr_model_close(model);
}

int main(int argc, char **argv) {
    zlog_add_console_sink();
    /* The stage is defined in the console's float mode, as on the game thread. */
    zrt_float_mode_enter();
    std::string backend = argc > 2 ? argv[2] : "default";
    ZrContextDesc desc = {};
    desc.backend = backend == "vulkan" ? ZR_GPU_BACKEND_VULKAN : ZR_GPU_BACKEND_DEFAULT;
    desc.window_width = 1920;
    desc.window_height = 1080;
    ctx = zr_context_create(&desc);
    if (!ctx) {
        std::printf("no device for backend '%s', skipped\n", backend.c_str());
        return 77;
    }
    /* The tests of the motion and the other outputs read them. */
    zr_context_outputs_ask(ctx, (1 << ZR_GPU_OUTPUT_KINDS) - 1);

    camera_history();
    view_depths();
    view_culling();
    texture_animation();

    /* ---- The texture set: a red ramp, and a sheet with a green ramp in a region ---- */
    uint8_t set_key[16], other_key[16], model_key[16];
    for (int i = 0; i < 16; i++) {
        set_key[i] = static_cast<uint8_t>(0xA0 + i);
        other_key[i] = static_cast<uint8_t>(0x50 + i);
        model_key[i] = static_cast<uint8_t>(i + 1);
    }
    std::vector<TestImage> images(2);
    /* Image 0: a whole texture of 64 x 16, red = 4 * column. */
    images[0] = TestImage{64, 16, 0, 1, 0, 0, 0, kNone, std::vector<uint8_t>(64 * 16 * 4)};
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 64; x++) {
            uint8_t *p = &images[0].rgba[(y * 64 + x) * 4];
            p[0] = static_cast<uint8_t>(x * 4);
            p[3] = 128;
        }
    /* Image 1: the region at (32, 0) of 16 x 16 inside a texture of 64 x 16 at block 8,
     * green = 16 * column. */
    images[1] = TestImage{16, 16, 8, 1, 0, 32, 0, kNone, std::vector<uint8_t>(16 * 16 * 4)};
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            uint8_t *p = &images[1].rgba[(y * 16 + x) * 4];
            p[1] = static_cast<uint8_t>(x * 16);
            p[3] = 128;
        }
    std::vector<uint8_t> set_twin = build_texture_twin(set_key, images);

    /* ---- The model ---- */
    std::vector<TestMaterial> materials(5);
    /* 0: no texture. */
    /* 1: the red ramp, clamped. */
    materials[1].textured = true;
    materials[1].log2_width = 6;
    materials[1].log2_height = 4;
    materials[1].width = 64;
    materials[1].height = 16;
    materials[1].bound_image = 0;
    /* 2: the green region, clamped to the region. */
    materials[2] = materials[1];
    materials[2].base_block = 8;
    materials[2].wrap = 2;
    materials[2].x = 32;
    materials[2].width = 16;
    materials[2].bound_image = 1;
    /* 3: the red ramp, repeated. */
    materials[3] = materials[1];
    materials[3].wrap = 0;
    /* 4: no texture, with a material color for the lit block. */
    materials[4].color[0] = 1.0f;
    materials[4].color[1] = 0.8f;
    materials[4].color[2] = 0.5f;

    std::vector<TestBlock> blocks(kBlockCount);
    blocks[kBlockTriangle] = {
        "triangle",
        false,
        false,
        ZR_FAMILY_PLAIN,
        ZR_VARIANT_VERTEX_COLOR,
        {{0,
          {vertex(100, 100, 0, 64, 128, 200), vertex(200, 100, 0, 64, 128, 200), vertex(100, 200, 0, 64, 128, 200)}}}};
    /* The left edge at 300.03: cut to sixteenths it lies on the centre of pixel column 300. */
    blocks[kBlockSnap] = {"snap",
                          false,
                          false,
                          ZR_FAMILY_PLAIN,
                          ZR_VARIANT_VERTEX_COLOR,
                          {{0,
                            {vertex(300.03f, 100, 0, 128, 128, 128), vertex(340, 100, 0, 128, 128, 128),
                             vertex(300.03f, 140, 0, 128, 128, 128), vertex(340, 140, 0, 128, 128, 128)}}}};
    blocks[kBlockNear] = {"near",
                          false,
                          false,
                          ZR_FAMILY_PLAIN,
                          ZR_VARIANT_VERTEX_COLOR,
                          {{0,
                            {vertex(100, 250, -0.5f, 200, 0, 0), vertex(180, 250, -0.5f, 200, 0, 0),
                             vertex(100, 330, -0.5f, 200, 0, 0), vertex(180, 330, -0.5f, 200, 0, 0)}}}};
    blocks[kBlockFar] = {"far",
                         false,
                         false,
                         ZR_FAMILY_PLAIN,
                         ZR_VARIANT_VERTEX_COLOR,
                         {{0,
                           {vertex(140, 290, 0.5f, 0, 200, 0), vertex(220, 290, 0.5f, 0, 200, 0),
                            vertex(140, 370, 0.5f, 0, 200, 0), vertex(220, 370, 0.5f, 0, 200, 0)}}}};
    /* Nine vertices in a zigzag, seven triangles. Vertex 4 lies beyond the far plane of this view's
     * clip volume, so the triangles 2, 3 and 4 must be missing. */
    blocks[kBlockStrip] = {
        "strip",
        false,
        false,
        ZR_FAMILY_PLAIN,
        ZR_VARIANT_VERTEX_COLOR,
        {{0,
          {vertex(50, 300, 0, 128, 128, 0), vertex(50, 400, 0, 128, 128, 0), vertex(150, 300, 0, 128, 128, 0),
           vertex(150, 400, 0, 128, 128, 0), vertex(70000, 300, 2, 128, 128, 0), vertex(250, 400, 0, 128, 128, 0),
           vertex(350, 300, 0, 128, 128, 0), vertex(350, 400, 0, 128, 128, 0), vertex(450, 300, 0, 128, 128, 0)}}}};
    /* For the perspective view below: x is also w, y is the pixel row times w. */
    {
        std::vector<TestVertex> v;
        v.push_back(vertex(1, (100 - 224) / 256.0f * 1, 0, 128, 128, 128, 128, 0, 0));
        v.push_back(vertex(1, (200 - 224) / 256.0f * 1, 0, 128, 128, 128, 128, 0, 1));
        v.push_back(vertex(4, (100 - 224) / 256.0f * 4, 0, 128, 128, 128, 128, 1, 0));
        v.push_back(vertex(4, (200 - 224) / 256.0f * 4, 0, 128, 128, 128, 128, 1, 1));
        blocks[kBlockPerspective] = {"perspective", false, false, ZR_FAMILY_PLAIN, ZR_VARIANT_VERTEX_COLOR, {{1, v}}};
    }
    {
        /* s from 0.5 to 0.75 of the texture is the region from its left to its right edge. */
        std::vector<TestVertex> v;
        quad(v, 100, 100, 260, 200, 0.5f, 0.75f);
        blocks[kBlockWindow] = {"window", false, false, ZR_FAMILY_PLAIN, ZR_VARIANT_VERTEX_COLOR, {{2, v}}};
    }
    {
        std::vector<TestVertex> v;
        quad(v, 100, 100, 356, 200, 0, 1);
        blocks[kBlockScroll] = {"scroll", false, false, ZR_FAMILY_PLAIN, ZR_VARIANT_VERTEX_COLOR, {{3, v}}};
    }
    blocks[kBlockSigned] = {
        "signed",
        false,
        true,
        ZR_FAMILY_PLAIN,
        ZR_VARIANT_VERTEX_COLOR,
        {{0,
          {vertex(100, 100, 0, 200, 128, 64), vertex(200, 100, 0, 200, 128, 64), vertex(100, 200, 0, 200, 128, 64)}}}};
    {
        /* Two triangles: the second has a red vertex color that drives the result past 255. */
        std::vector<TestVertex> a = {vertex(100, 100, 0, 128, 100, 64), vertex(200, 100, 0, 128, 100, 64),
                                     vertex(100, 200, 0, 128, 100, 64)};
        std::vector<TestVertex> b = {vertex(300, 100, 0, 400, 100, 64), vertex(400, 100, 0, 400, 100, 64),
                                     vertex(300, 200, 0, 400, 100, 64)};
        blocks[kBlockLit] = {"lit", true, false, ZR_FAMILY_PLAIN, ZR_VARIANT_LIGHT, {{4, a}, {4, b}}};
    }
    {
        std::vector<TestVertex> a, b;
        quad(a, 100, 300, 164, 364, 0, 1);
        quad(b, 200, 300, 264, 364, 0.5f, 0.75f);
        blocks[kBlockTwoMaterials] = {"two", false, false, ZR_FAMILY_PLAIN, ZR_VARIANT_VERTEX_COLOR, {{1, a}, {2, b}}};
    }
    std::vector<uint8_t> model_twin = build_model_twin(model_key, blocks, materials, set_key);

    /* ---- The readers ---- */
    ZrModel *model = zr_model_open_memory(ctx, model_twin.data(), model_twin.size());
    ZrTextureSet *set = zr_texture_set_open_memory(ctx, set_twin.data(), set_twin.size());
    ZTEST_CHECK(model != nullptr);
    ZTEST_CHECK(set != nullptr);
    if (!model || !set)
        ZTEST_END();
    {
        ZrModelInfo info;
        zr_model_info(model, &info);
        ZTEST_CHECK_EQ(info.block_count, kBlockCount);
        ZTEST_CHECK_EQ(info.material_count, 5);
        ZTEST_CHECK_EQ(info.part_count, 1);
        ZTEST_CHECK_EQ(info.binding_count, 1);
        ZTEST_CHECK_STR(info.name, "/test");
        ZTEST_CHECK(std::memcmp(info.key, model_key, 16) == 0);
        ZrModelBlockInfo block;
        ZTEST_CHECK_EQ(zr_model_block(model, kBlockLit, &block), Z_OK);
        ZTEST_CHECK_STR(block.name, "lit");
        ZTEST_CHECK_EQ(block.run_count, 2);
        ZTEST_CHECK_EQ(block.vertex_count, 6);
        ZTEST_CHECK_EQ(block.variant, ZR_VARIANT_LIGHT);
        ZTEST_CHECK_EQ(block.arrays, ZR_ARRAY_NORMALS | ZR_ARRAY_FLOAT_COLORS);
        ZTEST_CHECK_EQ(block.first_material, 4);
        ZTEST_CHECK_EQ(zr_model_block(model, kBlockCount, &block), Z_ERROR_RANGE);
        ZrModelMaterialInfo material;
        ZTEST_CHECK_EQ(zr_model_material(model, 4, &material), Z_OK);
        ZTEST_CHECK(material.color[1] == 0.8f && material.alpha_scale == 1.0f && !material.textured);
        const float *matrix = zr_model_matrix(model, 1);
        ZTEST_CHECK(matrix && matrix[0] == 1.0f && matrix[5] == 1.0f && matrix[1] == 0.0f);
        ZTEST_CHECK(zr_model_matrix(model, 2) == nullptr);
        uint8_t key[16];
        uint32_t pairing = 0;
        ZTEST_CHECK_EQ(zr_model_binding(model, 0, key, &pairing), Z_OK);
        ZTEST_CHECK(std::memcmp(key, set_key, 16) == 0 && pairing == 1);
        ZTEST_CHECK_EQ(zr_texture_set_image_count(set), 2);
        zr_texture_set_key(set, key);
        ZTEST_CHECK(std::memcmp(key, set_key, 16) == 0);
        int width = 0, height = 0;
        ZrImage *image = zr_texture_set_image(set, 1);
        ZTEST_CHECK(image != nullptr);
        if (image)
            zr_image_size(image, &width, &height);
        ZTEST_CHECK(width == 16 && height == 16);
        ZTEST_CHECK(zr_texture_set_image(set, 2) == nullptr);
        /* The set of the twin's binding resolves every window. */
        ZTEST_CHECK_EQ(zr_model_bind(model, set), 0);

        /* Twins that must be refused: a wrong magic, another version, a cut file. */
        std::vector<uint8_t> bad = model_twin;
        bad[0] ^= 1;
        ZTEST_CHECK(zr_model_open_memory(ctx, bad.data(), bad.size()) == nullptr);
        bad = build_model_twin(model_key, blocks, materials, set_key, 1);
        ZTEST_CHECK(zr_model_open_memory(ctx, bad.data(), bad.size()) == nullptr);
        ZTEST_CHECK(zr_model_open_memory(ctx, model_twin.data(), model_twin.size() - 8) == nullptr);
        bad = model_twin;
        put_u32(bad, 0x88 + 4 * 8, static_cast<uint32_t>(bad.size())); /* positions past the end */
        ZTEST_CHECK(zr_model_open_memory(ctx, bad.data(), bad.size()) == nullptr);
        bad = set_twin;
        bad[4] = 9;
        ZTEST_CHECK(zr_texture_set_open_memory(ctx, bad.data(), bad.size()) == nullptr);
        ZTEST_CHECK(zr_texture_set_open_memory(ctx, set_twin.data(), set_twin.size() - 1) == nullptr);
    }

    ZrViewParams view = pixel_view();
    ZrDrawItem item;
    ZrSceneStats stats;

    /* ---- A transformed triangle, the part matrix and the vertex colors ---- */
    {
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        zr_draw_item_default(&item, model, set, kBlockTriangle);
        ZTEST_CHECK_EQ(item.family, ZR_FAMILY_PLAIN);
        ZTEST_CHECK_EQ(item.variant, ZR_VARIANT_VERTEX_COLOR);
        zr_scene_draw(f, &item, 1);
        /* The same block again, moved by 200 pixels to the right and 30 down, and with a
         * multiply color: 64 * 1, 128 * 0.5 and 200 * 2, which is clamped to 255. */
        float moved[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 200, 30, 0, 1};
        item.part_matrix = moved;
        item.multiply_color[1] = 0.5f;
        item.multiply_color[2] = 2.0f;
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_scene_stats(f, &stats);
        zr_frame_submit(f);
        read();
        /* The triangle (100,100) (200,100) (100,200) in the vertex color. */
        ZTEST_CHECK(near(100, 100, 64, 128, 200));
        ZTEST_CHECK(near(110, 110, 64, 128, 200));
        ZTEST_CHECK(near(190, 105, 64, 128, 200));
        ZTEST_CHECK(near(105, 190, 64, 128, 200));
        ZTEST_CHECK(background(99, 150));
        ZTEST_CHECK(background(150, 99));
        ZTEST_CHECK(background(160, 160)); /* beyond the slanted edge */
        ZTEST_CHECK(background(205, 100));
        /* The moved copy. */
        ZTEST_CHECK(near(300, 130, 64, 64, 255));
        ZTEST_CHECK(near(310, 140, 64, 64, 255));
        ZTEST_CHECK(background(299, 180));
        ZTEST_CHECK(background(350, 129));
        ZTEST_CHECK(background(360, 190));
        ZTEST_CHECK_EQ(stats.views, 1);
        ZTEST_CHECK_EQ(stats.items, 2);
        ZTEST_CHECK_EQ(stats.items_skipped, 0);
        ZTEST_CHECK_EQ(stats.runs, 2);
        ZTEST_CHECK_EQ(stats.vertices_in, 6);
        ZTEST_CHECK_EQ(stats.triangles_in, 2);
        CHECK_DECIDED(stats, triangles_out, 2);
        ZTEST_CHECK_EQ(stats.triangles_rejected, 0);
        ZTEST_CHECK_EQ(stats.items_by_family[ZR_FAMILY_PLAIN], 2);
    }

    /* ---- The snap: positions are cut to sixteenths of a pixel ---- */
    {
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        zr_draw_item_default(&item, model, set, kBlockSnap);
        zr_scene_draw(f, &item, 1);
        /* The same quad a hair to the left of column 300: 299.97 is cut to 299 + 15/16. */
        float moved[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -0.06f, 100, 0, 1};
        item.part_matrix = moved;
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        /* An edge at 300.03 would leave the pixel centre at 300 outside. Cut to 300.0 the
         * edge passes through the centre, and a left edge owns the pixels it passes through. */
        ZTEST_CHECK(near(300, 120, 128, 128, 128));
        ZTEST_CHECK(background(299, 120));
        ZTEST_CHECK(near(339, 120, 128, 128, 128));
        ZTEST_CHECK(background(340, 120));
        ZTEST_CHECK(near(300, 220, 128, 128, 128));
        ZTEST_CHECK(background(299, 220));
    }

    /* ---- Depth: larger values are nearer, in either drawing order ---- */
    for (int order = 0; order < 2; order++) {
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        ZrDrawItem pair[2];
        zr_draw_item_default(&pair[0], model, set, order == 0 ? kBlockNear : kBlockFar);
        zr_draw_item_default(&pair[1], model, set, order == 0 ? kBlockFar : kBlockNear);
        for (ZrDrawItem &p : pair) {
            p.state.depth_test = ZR_DEPTH_GEQUAL;
            p.state.depth_write = 1;
        }
        zr_scene_draw(f, pair, 2);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        ZTEST_CHECK(near(120, 270, 200, 0, 0));
        ZTEST_CHECK(near(160, 310, 200, 0, 0)); /* the overlap shows the near quad */
        ZTEST_CHECK(near(200, 350, 0, 200, 0));
    }

    /* ---- The rejection of whole triangles ---- */
    {
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        zr_draw_item_default(&item, model, set, kBlockStrip);
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_scene_stats(f, &stats);
        zr_frame_submit(f);
        read();
        ZTEST_CHECK(near(70, 320, 128, 128, 0));  /* triangle 0 */
        ZTEST_CHECK(near(130, 380, 128, 128, 0)); /* triangle 1 */
        ZTEST_CHECK(background(200, 320));        /* triangle 2 has the outside vertex */
        ZTEST_CHECK(background(200, 392));        /* triangle 3 too */
        ZTEST_CHECK(background(300, 340));        /* and triangle 4 */
        ZTEST_CHECK(background(450, 310));        /* nothing is cut at the edge and drawn */
        ZTEST_CHECK(near(330, 380, 128, 128, 0)); /* triangle 5 */
        ZTEST_CHECK(near(370, 320, 128, 128, 0)); /* triangle 6 */
        ZTEST_CHECK_EQ(stats.vertices_in, 9);
        ZTEST_CHECK_EQ(stats.triangles_in, 7);
        CHECK_DECIDED(stats, triangles_out, 4);
        CHECK_DECIDED(stats, triangles_rejected, 3);
    }

    /* ---- Perspective-correct texturing ---- */
    {
        /* Clip x = a * x + b and w = x, chosen so that x = 1 lands on pixel column 100 and
         * x = 4 on column 300. The quad's s runs from 0 at w = 1 to 1 at w = 4. */
        ZrViewParams perspective = view;
        std::memset(perspective.clip_matrix, 0, sizeof(perspective.clip_matrix));
        float left = (100 - 256) / 256.0f, right = (300 - 256) / 256.0f * 4;
        float a = (right - left) / 3, b = left - a;
        perspective.clip_matrix[0] = a;
        perspective.clip_matrix[12] = b;
        perspective.clip_matrix[3] = 1;
        perspective.clip_matrix[5] = 1;
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &perspective);
        zr_draw_item_default(&item, model, set, kBlockPerspective);
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        /* At the fraction p of the way across the screen, s = (p / 4) / (1 - p + p / 4).
         * Red is 4 * column of a 64 texel ramp, drawn at full intensity. */
        for (int x : {120, 200, 240, 260}) {
            double p = (x - 100) / 200.0;
            double s = (p / 4) / (1 - p + p / 4);
            double red = std::floor(s * 64) * 4;
            ZTEST_CHECK(near(x, 150, red, 0, 0, 5));
        }
        /* Without the perspective term the middle of the quad would show s = 0.5: red 128. */
        ZTEST_CHECK(near(200, 150, 48, 0, 0, 5));
        ZTEST_CHECK(background(98, 150));
        ZTEST_CHECK(background(302, 150));

        /* The same quad with the coordinates of a copy of the picture (ZrScreenSampleParams),
         * without normals and without lights, so the camera is the origin: each corner p gives
         * e = p + p / |p|, and u is e's column on the screen through the window. The quad keeps
         * its place, the coordinates are interpolated with the corners' own w. */
        ZrScreenSampleParams sample = {};
        sample.uv_window[0] = -(1792.0f + 90.0f) / 240.0f;
        sample.uv_window[1] = 1.0f / 240.0f;
        sample.uv_window[2] = 0.5f;
        sample.uv_window[3] = 0.0f;
        f = begin_frame();
        zr_scene_begin_view(f, &perspective);
        zr_draw_item_default(&item, model, set, kBlockPerspective);
        item.screen_sample = &sample;
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        struct Corner {
            double x, y, q, u;
        } corner[4];
        const double cx[4] = {1, 1, 4, 4}, cy[4] = {(100 - 224) / 256.0, (200 - 224) / 256.0,
                                                    (100 - 224) / 256.0 * 4, (200 - 224) / 256.0 * 4};
        for (int k = 0; k < 4; k++) {
            const double length = std::sqrt(cx[k] * cx[k] + cy[k] * cy[k]);
            const double ex = cx[k] + cx[k] / length;
            const double column = (a * ex + b) / ex * 256 + 2048;
            corner[k].x = (a * cx[k] + b) / cx[k] * 256 + 2048 - 1792;
            corner[k].y = cy[k] / cx[k] * 256 + 2048 - 1824;
            corner[k].q = 1 / cx[k];
            corner[k].u = column / 240.0 + sample.uv_window[0];
        }
        /* The corner A at w = 1 samples column 226 of the screen, not 100. */
        ZTEST_CHECK(std::fabs(corner[0].u * 240 + 90 - 226.3) < 0.2);
        /* u at a pixel's centre: the strip's triangles ABC and BCD, u * q and q affine on the
         * screen. */
        auto sampled_u = [&](double x, double y) {
            const int tri[2][3] = {{0, 1, 2}, {1, 2, 3}};
            for (const auto &t : tri) {
                const Corner &p0 = corner[t[0]], &p1 = corner[t[1]], &p2 = corner[t[2]];
                const double area = (p1.x - p0.x) * (p2.y - p0.y) - (p2.x - p0.x) * (p1.y - p0.y);
                const double l1 = ((x - p0.x) * (p2.y - p0.y) - (p2.x - p0.x) * (y - p0.y)) / area;
                const double l2 = ((p1.x - p0.x) * (y - p0.y) - (x - p0.x) * (p1.y - p0.y)) / area;
                const double l0 = 1 - l1 - l2;
                if (l0 < 0 || l1 < 0 || l2 < 0)
                    continue;
                return (l0 * p0.u * p0.q + l1 * p1.u * p1.q + l2 * p2.u * p2.q) / (l0 * p0.q + l1 * p1.q + l2 * p2.q);
            }
            return -1.0;
        };
        int sampled_checks = 0;
        for (int x : {110, 150, 200, 250, 290})
            for (int y : {110, 150, 190}) {
                const double u = sampled_u(x + 0.5, y + 0.5);
                if (u < 0)
                    continue;
                ZTEST_CHECK(near(x, y, std::floor(u * 64) * 4, 0, 0, 5));
                sampled_checks++;
            }
        ZTEST_CHECK_EQ(sampled_checks, 15);
    }

    /* ---- A texture window, the UV scroll and a material change inside a block ---- */
    {
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        zr_draw_item_default(&item, model, set, kBlockWindow);
        zr_scene_draw(f, &item, 1);
        zr_draw_item_default(&item, model, set, kBlockTwoMaterials);
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_scene_stats(f, &stats);
        zr_frame_submit(f);
        read();
        /* 160 pixels across the 16 texels of the region: green = 16 * texel. */
        ZTEST_CHECK(near(105, 150, 0, 0, 0, 3));
        ZTEST_CHECK(near(185, 150, 0, 128, 0, 3));
        ZTEST_CHECK(near(255, 150, 0, 240, 0, 3));
        /* The first run shows the red ramp over 64 pixels, the second the green region. */
        ZTEST_CHECK(near(132, 330, 128, 0, 0, 5));
        ZTEST_CHECK(near(232, 330, 0, 128, 0, 5));
        ZTEST_CHECK_EQ(stats.runs, 3);
        ZTEST_CHECK_EQ(stats.draws, 3);
        ZTEST_CHECK_EQ(stats.untextured_runs, 0);

        f = begin_frame();
        zr_scene_begin_view(f, &view);
        zr_draw_item_default(&item, model, set, kBlockScroll);
        zr_scene_draw(f, &item, 1);
        float lower[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 150, 0, 1};
        item.part_matrix = lower;
        item.uv_scroll[0] = 0.75f;
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        /* 256 pixels for 64 texels. Unscrolled, pixel 100 + 4 * c shows texel c. */
        ZTEST_CHECK(near(166, 150, 64, 0, 0, 5));
        ZTEST_CHECK(near(230, 150, 128, 0, 0, 5));
        /* Scrolled by 0.75 the ramp starts at texel 48 and wraps after 64 pixels. */
        ZTEST_CHECK(near(134, 300, 224, 0, 0, 5));
        ZTEST_CHECK(near(230, 300, 64, 0, 0, 5));
        ZTEST_CHECK(near(294, 300, 128, 0, 0, 5));

        /* The scroll of each material takes the place of the item's. */
        ZrModelInfo model_info;
        zr_model_info(model, &model_info);
        std::vector<float> scroll(model_info.material_count * 4ull, 0.0f);
        for (uint32_t i = 0; i < model_info.material_count; i++)
            scroll[i * 4ull] = 0.75f;
        f = begin_frame();
        zr_scene_begin_view(f, &view);
        zr_draw_item_default(&item, model, set, kBlockScroll);
        item.part_matrix = lower;
        item.uv_scroll[0] = 0.25f;
        item.material_scroll = scroll.data();
        item.material_count = model_info.material_count;
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        ZTEST_CHECK(near(134, 300, 224, 0, 0, 5));
        ZTEST_CHECK(near(230, 300, 64, 0, 0, 5));
        ZTEST_CHECK(near(294, 300, 128, 0, 0, 5));
    }

    /* ---- Byte colors widened with their sign keep their low 8 bits ---- */
    {
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        zr_draw_item_default(&item, model, set, kBlockSigned);
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        ZTEST_CHECK(near(110, 110, 200, 128, 64));
    }

    /* ---- The lit variant ---- */
    {
        ZrLightParams lights = {};
        const float directions[3][3] = {{0, 0, 1}, {0, 0.6f, 0.8f}, {0, 0, -1}};
        const float colors[3][3] = {{0.5f, 0.25f, 1.0f}, {0.25f, 0.25f, 0.25f}, {1, 1, 1}};
        const float ambient[3] = {0.1f, 0.2f, 0.3f};
        for (int i = 0; i < 3; i++)
            for (int k = 0; k < 3; k++) {
                lights.direction[i][k] = directions[i][k];
                lights.color[i][k] = colors[i][k];
                lights.ambient[k] = ambient[k];
            }
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        zr_draw_item_default(&item, model, set, kBlockLit);
        ZTEST_CHECK_EQ(item.variant, ZR_VARIANT_LIGHT);
        item.lights = &lights;
        item.multiply_color[2] = 0.5f;
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        /* By hand, for the normal (0, 0, 1): the weights of the lights are 1, 0.8 and 0 (the
         * third faces away). The material color is (1, 0.8, 0.5) times the multiply color
         * (1, 1, 0.5). Per lane: (weighted light colors * material + ambient) * vertex color.
         *   red   (1 * 0.5  + 0.8 * 0.25) * 1.0  + 0.1 = 0.80, times 128 = 102.4
         *   green (1 * 0.25 + 0.8 * 0.25) * 0.8  + 0.2 = 0.56, times 100 = 56.0
         *   blue  (1 * 1.0  + 0.8 * 0.25) * 0.25 + 0.3 = 0.60, times 64  = 38.4
         * The fractions are cut off. */
        ZTEST_CHECK(near(110, 110, 102, 56, 38, 1));
        /* The second triangle's red vertex color of 400 gives 320, clamped to 255. */
        ZTEST_CHECK(near(310, 110, 255, 56, 38, 1));

        /* Alpha is the material alpha, here the transparency of 0.5, times the vertex
         * alpha of 128: 64, which blends the triangle half over the background. */
        f = begin_frame();
        zr_scene_begin_view(f, &view);
        item.transparency = 0.5f;
        item.state.blend = ZR_BLEND_NORMAL;
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        ZTEST_CHECK(
            near(110, 110, (102 + kBackground[0]) / 2.0, (56 + kBackground[1]) / 2.0, (38 + kBackground[2]) / 2.0, 2));

        /* Without light parameters the variant shows the vertex color under an ambient of 1. */
        f = begin_frame();
        zr_scene_begin_view(f, &view);
        zr_draw_item_default(&item, model, set, kBlockLit);
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        ZTEST_CHECK(near(110, 110, 128, 100, 64, 1));
    }

    /* ---- Fog ---- */
    {
        /* Fog value = clamp(z + w * Q, x, y). Q is 1 in this view. The fog color is blue. */
        ZrViewParams foggy = view;
        foggy.fog_color[2] = 255;
        foggy.fog_params[0] = 0;
        foggy.fog_params[1] = 255;
        foggy.fog_params[2] = 55;
        foggy.fog_params[3] = 100;
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &foggy);
        zr_draw_item_default(&item, model, set, kBlockSnap);
        item.state.fog = 1;
        zr_scene_draw(f, &item, 1);
        /* Below it the same block with fog parameters of its own, whose upper limit of 100
         * holds the value of 155 back. */
        ZrFogParams own = {{0, 255, 0, 0}, {0, 100, 55, 100}};
        float lower[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 100, 0, 1};
        item.part_matrix = lower;
        item.fog = &own;
        zr_scene_draw(f, &item, 1);
        /* And once with the fog switch off. */
        float lowest[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 200, 0, 1};
        item.part_matrix = lowest;
        item.state.fog = 0;
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        read();
        /* A value of 155 keeps 155/255 of the grey 128 and adds 100/255 of the fog color. */
        ZTEST_CHECK(near(320, 120, 128 * 155 / 255.0, 128 * 155 / 255.0, 128 * 155 / 255.0 + 100, 2));
        ZTEST_CHECK(near(320, 220, 128 * 100 / 255.0, 128 * 100 / 255.0 + 155, 128 * 100 / 255.0, 2));
        ZTEST_CHECK(near(320, 320, 128, 128, 128, 1));
    }

    /* ---- Texture sets the twin does not know, and families that are not drawn ---- */
    {
        /* The same images under another key: found by their window values. */
        std::vector<uint8_t> other_twin = build_texture_twin(other_key, images);
        ZrTextureSet *other = zr_texture_set_open_memory(ctx, other_twin.data(), other_twin.size());
        ZTEST_CHECK(other != nullptr);
        ZTEST_CHECK_EQ(zr_model_bind(model, other), 0);
        /* A set whose only image is another window: the three textured materials stay bare. */
        std::vector<TestImage> strange(1, images[1]);
        strange[0].base_block = 99;
        other_key[0] ^= 0xFF;
        std::vector<uint8_t> strange_twin = build_texture_twin(other_key, strange);
        ZrTextureSet *bare = zr_texture_set_open_memory(ctx, strange_twin.data(), strange_twin.size());
        ZTEST_CHECK(bare != nullptr);
        ZTEST_CHECK_EQ(zr_model_bind(model, bare), 3);

        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        zr_draw_item_default(&item, model, other, kBlockWindow);
        zr_scene_draw(f, &item, 1);
        float lower[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 150, 0, 1};
        zr_draw_item_default(&item, model, bare, kBlockWindow);
        item.part_matrix = lower;
        zr_scene_draw(f, &item, 1);
        /* A family this renderer does not draw, and a block the model does not have. */
        zr_draw_item_default(&item, model, set, kBlockTriangle);
        item.family = ZR_FAMILY_PROREAL;
        zr_scene_draw(f, &item, 1);
        zr_draw_item_default(&item, model, set, kBlockTriangle);
        item.block = kBlockCount;
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_scene_stats(f, &stats);
        /* Outside a view nothing is drawn or counted. */
        zr_scene_draw(f, &item, 1);
        ZrSceneStats after;
        zr_scene_stats(f, &after);
        ZTEST_CHECK_EQ(after.items, stats.items);
        zr_frame_submit(f);
        read();
        ZTEST_CHECK(near(185, 150, 0, 128, 0, 3));     /* textured through the window values */
        ZTEST_CHECK(near(185, 300, 128, 128, 128, 1)); /* untextured: the vertex color */
        ZTEST_CHECK(background(400, 50));              /* the skipped items left nothing */
        ZTEST_CHECK_EQ(stats.items, 4);
        ZTEST_CHECK_EQ(stats.items_skipped, 2);
        ZTEST_CHECK_EQ(stats.untextured_runs, 1);
        ZTEST_CHECK_EQ(stats.items_by_family[ZR_FAMILY_PROREAL], 1);
        CHECK_DECIDED(stats, triangles_out, 4);
        zr_texture_set_close(other);
        zr_texture_set_close(bare);
    }

    /* ---- The projected texture family ---- */
    {
        /* The scroll quad (100 to 356 by 100 to 200, vertex color 128) moved 50 to the right,
         * with the red ramp (red = 4 * column of 64) projected along z: u = (x - 100) / 256
         * of the world, so the ramp follows the world and not the block. The state clamps it
         * at its right edge. */
        float moved[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 50, 0, 0, 1};
        ZrProjectionParams projection = {};
        projection.kind = ZR_PROJECTION_SHADE;
        identity(projection.matrix);
        projection.uv_window[0] = -100.0f / 256;
        projection.uv_window[1] = 1.0f / 256;
        projection.uv_window[2] = 0.5f;
        projection.uv_window[3] = 0;
        auto ramp = [](int x) {
            int column = static_cast<int>(std::floor((x + 0.5 - 100) / 256.0 * 64));
            return 4.0 * (column > 63 ? 63 : column);
        };
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        zr_draw_item_default(&item, model, set, kBlockScroll);
        item.family = ZR_FAMILY_PROREAL;
        item.variant = ZR_VARIANT_VERTEX_COLOR;
        item.part_matrix = moved;
        item.projection = &projection;
        item.state.texture.kind = ZR_TEXTURE_IMAGE;
        item.state.texture.image = zr_texture_set_image(set, 0);
        item.state.clamp_u = item.state.clamp_v = 1;
        item.state.texture_alpha = 1;
        item.state.fog = 1; /* the family has no fog */
        zr_scene_draw(f, &item, 1);
        /* Without its projection the item is not drawn. */
        float lower[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 150, 0, 1};
        item.part_matrix = lower;
        item.projection = nullptr;
        zr_scene_draw(f, &item, 1);
        zr_scene_end_view(f);
        zr_scene_stats(f, &stats);
        zr_frame_submit(f);
        read();
        ZTEST_CHECK_EQ(ramp(161), 60.0);
        ZTEST_CHECK_EQ(ramp(390), 252.0);
        ZTEST_CHECK(background(149, 150));
        ZTEST_CHECK(near(161, 150, ramp(161), 0, 0, 2));
        ZTEST_CHECK(near(250, 150, ramp(250), 0, 0, 2));
        ZTEST_CHECK(near(330, 120, ramp(330), 0, 0, 2));
        ZTEST_CHECK(near(390, 190, 252, 0, 0, 2)); /* clamped */
        ZTEST_CHECK(background(200, 300));         /* the item without projection */
        ZTEST_CHECK_EQ(stats.items, 2);
        ZTEST_CHECK_EQ(stats.items_skipped, 1);
        ZTEST_CHECK_EQ(stats.items_by_family[ZR_FAMILY_PROREAL], 2);
        CHECK_DECIDED(stats, triangles_out, 2);
    }

    /* ---- The second model: joints, point lights, highlights, reflections, the face test and
     * the shape blend ---- */
    {
        uint8_t feature_key[16], feature_set_key[16];
        for (int i = 0; i < 16; i++) {
            feature_key[i] = static_cast<uint8_t>(0x30 + i);
            feature_set_key[i] = static_cast<uint8_t>(0x70 + i);
        }
        /* The reflection map: four texels in a row, red, green, blue and yellow. */
        std::vector<TestImage> maps(1);
        maps[0] =
            TestImage{4, 1, 0, 1, 0, 0, 0, kNone, {255, 0, 0, 128, 0, 255, 0, 128, 0, 0, 255, 128, 255, 255, 0, 128}};
        std::vector<uint8_t> map_twin = build_texture_twin(feature_set_key, maps);
        ZrTextureSet *map_set = zr_texture_set_open_memory(ctx, map_twin.data(), map_twin.size());
        ZTEST_CHECK(map_set != nullptr);

        std::vector<FeatureMaterial> fm(3);
        /* 0: white. 1: a specular color with exponent 1. 2: a reflection window, alpha 0.5. */
        fm[1].specular[0] = 1.0f;
        fm[1].specular[1] = 0.5f;
        fm[1].specular[2] = 0.25f;
        fm[1].exponent = 1;
        fm[2].specular[3] = 0.5f;
        fm[2].reflection = true;

        std::vector<FeatureBlock> fb(kFeatureCount);
        auto skin = [](FeatureBlock &b, uint32_t mode, std::vector<uint8_t> indices, std::vector<float> weights) {
            b.family = ZR_FAMILY_ENV;
            b.joint_mode = mode;
            b.joint_indices = std::move(indices);
            b.joint_weights = std::move(weights);
        };
        const uint8_t X = 0xFF;
        fb[kSkinTwo].name = "skin2";
        fb[kSkinTwo].vertices = square(100, 100, 200, 200);
        skin(fb[kSkinTwo], 2, {1, 2, X, X, 1, 2, X, X, 1, 2, X, X, 1, 2, X, X},
             {1, 0, 0, 0, 1, 0, 0, 0, 0.25f, 0.75f, 0, 0, 0.25f, 0.75f, 0, 0});
        fb[kSkinOne].name = "skin1";
        fb[kSkinOne].vertices = square(100, 100, 200, 200);
        skin(fb[kSkinOne], 1, {2, X, X, X, 2, X, X, X, 2, X, X, X, 2, X, X, X},
             {0.3f, 0, 0, 0, 0.3f, 0, 0, 0, 0.3f, 0, 0, 0, 0.3f, 0, 0, 0});
        fb[kSkinFour].name = "skin4";
        fb[kSkinFour].vertices = square(100, 100, 200, 200);
        skin(fb[kSkinFour], 4, {1, X, 2, X, 1, X, 2, X, 1, X, 2, X, 1, X, 2, X},
             {1, 0, 0.5f, 0, 1, 0, 0.5f, 0, 1, 0, 0.5f, 0, 1, 0, 0.5f, 0});
        fb[kSkinLit].name = "skinlit";
        fb[kSkinLit].vertices = square(100, 100, 200, 200);
        skin(fb[kSkinLit], 2, {1, 2, X, X, 1, 2, X, X, 1, 2, X, X, 1, 2, X, X},
             {0.5f, 0.5f, 0, 0, 0.5f, 0.5f, 0, 0, 0.5f, 0.5f, 0, 0, 0.5f, 0.5f, 0, 0});
        fb[kPoint].name = "point";
        fb[kPoint].vertices = corner(64);
        fb[kPointMap].name = "pointmap";
        fb[kPointMap].map_layout = true;
        fb[kPointMap].variant = ZR_VARIANT_VERTEX_COLOR;
        fb[kPointMap].vertices = corner(64);
        fb[kPointMap].normal_indices = {113, 5, 255};
        fb[kSpecular].name = "specular";
        fb[kSpecular].variant = ZR_VARIANT_SPECULAR;
        fb[kSpecular].material = 1;
        fb[kSpecular].vertices = corner(128);
        fb[kReflection].name = "reflection";
        fb[kReflection].variant = ZR_VARIANT_REFLECTION;
        fb[kReflection].material = 2;
        fb[kReflection].vertices = corner(128);
        fb[kFace].name = "face";
        fb[kFace].vertices = square(100, 100, 200, 200);
        fb[kFace].face_normals = {0, 0, -1, 0, 0, -1, 0, 0, -1, 0, 0, 1};
        fb[kFaceSkin].name = "faceskin";
        fb[kFaceSkin].vertices = square(100, 100, 200, 200);
        skin(fb[kFaceSkin], 1, {0, X, X, X, 0, X, X, X, 0, X, X, X, 0, X, X, X}, std::vector<float>(16, 1.0f));
        /* The base of the shape block lies where nothing may be drawn. The first target of
         * each pair is the square at 100, the second the same square 100 further right. */
        fb[kShape].name = "shape";
        fb[kShape].vertices = square(300, 300, 350, 350);
        fb[kShape].morph_quadwords = 4;
        fb[kShape].morph_enabled = true;
        fb[kShape].shape_kind = 1;
        for (const TestVertex &v : square(100, 100, 200, 200))
            for (float shift : {0.0f, 100.0f})
                for (float value : {v.x + shift, v.y, 0.0f, 0.0f})
                    fb[kShape].morph.push_back(value);
        for (int i = 0; i < 4; i++)
            for (float value : {0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f})
                fb[kShape].morph.push_back(value);
        fb[kShapeColor].name = "shapecolor";
        fb[kShapeColor].map_layout = true;
        fb[kShapeColor].variant = ZR_VARIANT_VERTEX_COLOR;
        fb[kShapeColor].vertices = corner(10);
        fb[kShapeColor].morph_quadwords = 2;
        fb[kShapeColor].morph_enabled = true;
        fb[kShapeColor].shape_kind = 2;
        for (int i = 0; i < 3; i++)
            for (float value : {200.0f, 0.0f, 0.0f, 128.0f, 0.0f, 200.0f, 0.0f, 128.0f})
                fb[kShapeColor].morph.push_back(value);
        fb[kOutside].name = "outside";
        fb[kOutside].vertices = corner(128);
        fb[kOutside].vertices[2].z = 2;
        fb[kSpecularDim].name = "speculardim";
        fb[kSpecularDim].variant = ZR_VARIANT_SPECULAR;
        fb[kSpecularDim].material = 1;
        fb[kSpecularDim].vertices = corner(64);
        /* The stand-in of the converter for a normal whose lanes are all 0xFFC00000, the
         * console's -1.5 2^128: that value times 2^-32. */
        const float kStandIn = -1.5f * 0x1p96f;
        fb[kWide].name = "wide";
        fb[kWide].variant = ZR_VARIANT_SPECULAR;
        fb[kWide].material = 1;
        fb[kWide].vertices = corner(128);
        for (TestVertex &v : fb[kWide].vertices)
            v.normal[0] = v.normal[1] = v.normal[2] = kStandIn;
        fb[kSkinSlant].name = "skinslant";
        fb[kSkinSlant].vertices = square(100, 100, 200, 200);
        skin(fb[kSkinSlant], 2, {1, 2, X, X, 1, 2, X, X, 1, 2, X, X, 1, 2, X, X},
             {0.5f, 0.5f, 0, 0, 0.5f, 0.5f, 0, 0, 0.75f, 0.25f, 0, 0, 0.75f, 0.25f, 0, 0});
        fb[kSlant].name = "slant";
        fb[kSlant].vertices = corner(128);
        for (FeatureBlock *b : {&fb[kSkinSlant], &fb[kSlant]})
            for (TestVertex &v : b->vertices) {
                v.normal[0] = 0.6f;
                v.normal[1] = 0.0f;
                v.normal[2] = 0.8f;
            }
        fb[kMapPlain].name = "mapplain";
        fb[kMapPlain].map_layout = true;
        fb[kMapPlain].variant = ZR_VARIANT_VERTEX_COLOR;
        fb[kMapPlain].vertices = corner(64);
        fb[kFlatLit].name = "flatlit";
        fb[kFlatLit].vertices = square(100, 100, 300, 200);
        const float kFlatGreys[4] = {100, 128, 160, 200};
        for (size_t i = 0; i < 4; i++) {
            TestVertex &v = fb[kFlatLit].vertices[i];
            v.color[0] = v.color[1] = v.color[2] = kFlatGreys[i];
            v.normal[0] = 0.6f;
            v.normal[1] = 0.0f;
            v.normal[2] = 0.8f;
        }
        fb[kCurveLit].name = "curvelit";
        fb[kCurveLit].vertices = square(100, 240, 400, 340);
        for (size_t i = 0; i < 4; i++) {
            TestVertex &v = fb[kCurveLit].vertices[i];
            v.normal[0] = i < 2 ? -0.5f : 0.5f;
            v.normal[1] = 0.0f;
            v.normal[2] = std::sqrt(0.75f);
        }

        std::vector<uint8_t> feature_twin = build_feature_twin(feature_key, fb, fm, feature_set_key);
        ZrModel *fmodel = zr_model_open_memory(ctx, feature_twin.data(), feature_twin.size());
        ZTEST_CHECK(fmodel != nullptr);
        if (!fmodel)
            return 1;
        ZTEST_CHECK_EQ(zr_model_bind(fmodel, map_set), 0);
        const uint8_t *skin_indices = nullptr;
        const float *skin_weights = nullptr;
        ZTEST_CHECK_EQ(zr_model_block_skin(fmodel, kSkinTwo, &skin_indices, &skin_weights), Z_OK);
        ZTEST_CHECK(skin_indices && skin_indices[1] == 2 && skin_indices[2] == 0xFF);
        ZTEST_CHECK(skin_weights && skin_weights[8] == 0.25f && skin_weights[9] == 0.75f);
        ZTEST_CHECK_EQ(zr_model_block_skin(fmodel, kPoint, nullptr, nullptr), Z_ERROR_NOT_FOUND);
        ZTEST_CHECK_EQ(zr_model_block_skin(fmodel, kFeatureCount, nullptr, nullptr), Z_ERROR_RANGE);
        history_matches(fmodel, map_set, kFace, kSkinTwo);
        motion_vectors(fmodel, map_set);
        surface_streams(fmodel, map_set, fb);
        surface_outputs(model, set, fmodel, map_set);
        pixel_lighting(fmodel, map_set);
        shadows(fmodel, map_set);

        /* A view like the first, but with a depth that no position leaves. */
        ZrViewParams flat = pixel_view();
        flat.clip_matrix[10] = 0;
        ZrDrawItem it;
        ZrSceneStats st;
        auto draw_one = [&](const ZrViewParams &v) {
            ZrFrame *f = begin_frame();
            zr_scene_begin_view(f, &v);
            zr_scene_draw(f, &it, 1);
            zr_scene_end_view(f);
            zr_scene_stats(f, &st);
            zr_frame_submit(f);
            read();
        };

        /* ---- Joints ---- */
        /* Entry 0 is the part, entry 1 moves 100 to the right, entry 2 halves x and moves 50
         * down. */
        float bones[3 * 16];
        for (int k = 0; k < 3; k++)
            identity(bones + k * 16);
        bones[16 + 12] = 100;
        bones[32 + 0] = 0.5f;
        bones[32 + 13] = 50;
        {
            /* Two joints. The left column follows entry 1 alone, the right column entry 1 by
             * a quarter and entry 2 by three quarters. */
            const int joints[2] = {1, 2};
            const double left[2] = {1, 0}, right[2] = {0.25, 0.75};
            V3 a = palette({100, 100, 0}, bones, joints, left, 2, 1),
               b = palette({100, 200, 0}, bones, joints, left, 2, 1);
            V3 c = palette({200, 100, 0}, bones, joints, right, 2, 1),
               d = palette({200, 200, 0}, bones, joints, right, 2, 1);
            /* By hand: (200, 100), (200, 200), then 0.25 * 300 + 0.75 * 100 = 150 and
             * 0.25 * y + 0.75 * (y + 50) = y + 37.5. */
            ZTEST_CHECK(a.x == 200 && a.y == 100 && b.x == 200 && b.y == 200);
            ZTEST_CHECK(c.x == 150 && c.y == 137.5 && d.x == 150 && d.y == 237.5);
            zr_draw_item_default(&it, fmodel, map_set, kSkinTwo);
            ZTEST_CHECK_EQ(it.family, ZR_FAMILY_ENV);
            it.bone_matrices = bones;
            it.bone_count = 3;
            draw_one(flat);
            int mid_x = static_cast<int>((a.x + c.x) / 2);
            double top = (a.y + c.y) / 2, bottom = (b.y + d.y) / 2;
            ZTEST_CHECK(near(mid_x, static_cast<int>((top + bottom) / 2), 128, 128, 128, 1));
            ZTEST_CHECK(near(mid_x, static_cast<int>(top) + 5, 128, 128, 128, 1));
            ZTEST_CHECK(background(mid_x, static_cast<int>(top) - 5));
            ZTEST_CHECK(near(mid_x, static_cast<int>(bottom) - 5, 128, 128, 128, 1));
            ZTEST_CHECK(background(mid_x, static_cast<int>(bottom) + 5));
            ZTEST_CHECK(near(static_cast<int>(c.x) + 4, 180, 128, 128, 128, 1));
            ZTEST_CHECK(background(static_cast<int>(c.x) - 4, 180));
            ZTEST_CHECK(near(static_cast<int>(a.x) - 4, 150, 128, 128, 128, 1));
            ZTEST_CHECK(background(static_cast<int>(a.x) + 4, 150));
            ZTEST_CHECK(background(120, 150)); /* where the square lies in the file */
            ZTEST_CHECK_EQ(st.vertices_skinned, 4);
            CHECK_DECIDED(st, triangles_out, 2);

            /* One joint: entry 2 with its whole weight, whatever the weight array says. */
            zr_draw_item_default(&it, fmodel, map_set, kSkinOne);
            it.bone_matrices = bones;
            it.bone_count = 3;
            draw_one(flat);
            V3 e = through({100, 100, 0}, bones + 32, 1), g = through({200, 200, 0}, bones + 32, 1);
            ZTEST_CHECK(e.x == 50 && e.y == 150 && g.x == 100 && g.y == 250);
            ZTEST_CHECK(near(75, 200, 128, 128, 128, 1));
            ZTEST_CHECK(near(52, 152, 128, 128, 128, 1) && near(97, 247, 128, 128, 128, 1));
            ZTEST_CHECK(background(46, 200) && background(104, 200) && background(75, 145) && background(75, 255));

            /* Up to four joints: the list of a vertex ends at its first unused entry, so the
             * entry behind it does not count. */
            zr_draw_item_default(&it, fmodel, map_set, kSkinFour);
            it.bone_matrices = bones;
            it.bone_count = 3;
            draw_one(flat);
            ZTEST_CHECK(near(250, 150, 128, 128, 128, 1) && near(203, 103, 128, 128, 128, 1) &&
                        near(297, 197, 128, 128, 128, 1));
            ZTEST_CHECK(background(195, 150) && background(305, 150) && background(250, 205) && background(150, 150));

            /* Without bone matrices a skinned block is drawn with its part matrix alone. */
            it.bone_matrices = nullptr;
            it.bone_count = 0;
            draw_one(flat);
            ZTEST_CHECK(near(150, 150, 128, 128, 128, 1) && background(250, 150));
            ZTEST_CHECK_EQ(st.vertices_skinned, 0);
        }
        {
            /* Normals go through the joints without the translation. Entry 2 turns x into z
             * and z into -x. Half of each: a position (x, y, 0) becomes (x / 2, y, x / 2) and
             * the normal (0, 0, 1) becomes (-0.5, 0, 0.5). */
            float turn[3 * 16];
            for (int k = 0; k < 3; k++)
                identity(turn + k * 16);
            float *m = turn + 32;
            m[0] = 0;
            m[2] = 1;
            m[8] = -1;
            m[10] = 0;
            m[12] = 7; /* a translation must not reach the normal */
            const int joints[2] = {1, 2};
            const double half[2] = {0.5, 0.5};
            V3 n = palette({0, 0, 1}, turn, joints, half, 2, 0);
            ZTEST_CHECK(n.x == -0.5 && n.y == 0 && n.z == 0.5);
            V3 p0 = palette({100, 100, 0}, turn, joints, half, 2, 1),
               p3 = palette({200, 200, 0}, turn, joints, half, 2, 1);
            ZTEST_CHECK(p0.x == 53.5 && p0.y == 100 && p3.x == 103.5 && p3.y == 200);
            ZrLightParams lights = {};
            lights.direction[0][0] = -1;
            lights.color[0][0] = lights.color[0][1] = lights.color[0][2] = 1;
            lights.direction[1][2] = 1;
            lights.color[1][1] = 0.5f;
            zr_draw_item_default(&it, fmodel, map_set, kSkinLit);
            it.bone_matrices = turn;
            it.bone_count = 3;
            it.lights = &lights;
            draw_one(flat);
            /* The two lights weigh max(0, n . direction) each. */
            double w0 = dot(n, {-1, 0, 0}), w1 = dot(n, {0, 0, 1});
            ZTEST_CHECK(near(78, 150, lane(w0 * 128), lane((w0 + w1 * 0.5) * 128), lane(w0 * 128), 1));
            ZTEST_CHECK(near(78, 150, 64, 96, 64, 1));
            ZTEST_CHECK(background(110, 150) && background(48, 150));
            /* With the switch the normal is brought back to length 1 first. */
            it.flags |= ZR_ITEM_NORMALIZE;
            draw_one(flat);
            V3 nn = unit(n);
            w0 = dot(nn, {-1, 0, 0});
            w1 = dot(nn, {0, 0, 1});
            ZTEST_CHECK(near(78, 150, lane(w0 * 128), lane((w0 + w1 * 0.5) * 128), lane(w0 * 128), 1));
            ZTEST_CHECK(near(78, 150, 90, 135, 90, 1));
        }

        /* ---- Point lights ---- */
        {
            /* The pixel at the middle of the triangle shows the mean of its three vertex
             * colors. Each vertex: the lit program multiplies the vertex color of 64 by the
             * ambient 0.5, and the light adds color * max(0, n . offset) / |offset|^2 to the
             * result. */
            ZrLightParams lights = {};
            lights.ambient[0] = lights.ambient[1] = lights.ambient[2] = 0.5f;
            lights.point_count = 1;
            lights.point_position[0][0] = 130;
            lights.point_position[0][1] = 130;
            lights.point_position[0][2] = 50;
            lights.point_color[0][0] = 8000;
            lights.point_color[0][1] = 4000;
            const V3 corners[3] = {{100, 100, 0}, {100, 200, 0}, {200, 100, 0}};
            const V3 light = {130, 130, 50};
            double mean[3] = {0, 0, 0};
            for (const V3 &p : corners) {
                V3 offset = light - p;
                double d = std::fmax(0.0, dot({0, 0, 1}, offset)) / dot(offset, offset);
                mean[0] += lane(64 * 0.5 + d * 8000) / 3;
                mean[1] += lane(64 * 0.5 + d * 4000) / 3;
                mean[2] += lane(64 * 0.5) / 3;
            }
            /* By hand for the first corner: offset (30, 30, 50), 50 / 4300 = 0.011628, so red
             * is 32 + 93.02 = 125. The other two: 50 / 8300 = 0.006024, 32 + 48.19 = 80. */
            ZTEST_CHECK(std::fabs(mean[0] - (125 + 80 + 80) / 3.0) < 0.01);
            zr_draw_item_default(&it, fmodel, map_set, kPoint);
            it.family = ZR_FAMILY_ADD;
            it.lights = &lights;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, mean[0], mean[1], mean[2], 2));
            /* The plain family takes no point lights. */
            it.family = ZR_FAMILY_PLAIN;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 32, 32, 32, 1));
            /* A light behind the surface adds nothing. */
            it.family = ZR_FAMILY_ADD;
            lights.point_position[0][2] = -50;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 32, 32, 32, 1));

            /* A map block takes its normals from the table of 114 directions: index 113
             * points up the y axis, index 5 is the first ring's fifth entry (0.5, -0.866, 0),
             * and 255 is no normal. The program multiplies the vertex color by the multiply
             * color (1 here) and adds the light. */
            lights.point_position[0][0] = 180;
            lights.point_position[0][1] = 160;
            lights.point_position[0][2] = 0;
            const V3 above = {180, 160, 0};
            const V3 normals[2] = {{0, 1, 0}, {0.5, -0.866, 0}};
            double sum[3] = {0, 0, 64.0 * 3};
            for (int i = 0; i < 2; i++) {
                V3 offset = above - corners[i];
                double d = std::fmax(0.0, dot(normals[i], offset)) / dot(offset, offset);
                sum[0] += lane(64 + d * 8000);
                sum[1] += lane(64 + d * 4000);
            }
            sum[0] += 64;
            sum[1] += 64;
            zr_draw_item_default(&it, fmodel, map_set, kPointMap);
            it.family = ZR_FAMILY_ADD;
            it.lights = &lights;
            draw_one(flat);
            ZTEST_CHECK(sum[0] / 3 > 64 + 20);
            ZTEST_CHECK(near(133, 133, sum[0] / 3, sum[1] / 3, sum[2] / 3, 2));
        }

        /* ---- Highlights ---- */
        {
            ZrLightParams lights = {};
            lights.direction[0][2] = 1;
            lights.color[0][0] = lights.color[0][1] = lights.color[0][2] = 0.5f;
            lights.ambient[0] = lights.ambient[1] = lights.ambient[2] = 0.1f;
            lights.camera[0] = 150;
            lights.camera[1] = 150;
            lights.camera[2] = 200;
            ZrHighlightParams extra = {};
            extra.scale = 0.8f;
            /* Per vertex: the direction to the camera mirrored about the normal, its dot
             * product with the light direction squared twice for the exponent 1, times the
             * light color, the specular color (1, 0.5, 0.25), the scale and the vertex color. */
            const V3 corners[3] = {{100, 100, 0}, {100, 200, 0}, {200, 100, 0}};
            const V3 normal = {0, 0, 1}, camera = {150, 150, 200};
            const double specular[3] = {1, 0.5, 0.25};
            const double diffuse = (1.0 * 0.5 * 1.0 + 0.1) * 128;
            double one[3] = {0, 0, 0}, alone[3] = {0, 0, 0}, two[3] = {0, 0, 0};
            for (const V3 &p : corners) {
                V3 to_camera = unit(camera - p);
                V3 mirrored = normal * (2 * dot(normal, to_camera)) - to_camera;
                double s = std::fmax(0.0, dot(mirrored, {0, 0, 1}));
                s = s * s;
                s = s * s;
                for (int k = 0; k < 3; k++) {
                    double shine = s * 0.5 * specular[k] * 0.8 * 128;
                    one[k] += lane(diffuse + shine) / 3;
                    alone[k] += lane(shine) / 3;
                    two[k] += std::fmin(255.0, lane(diffuse) + lane(shine)) / 3;
                }
            }
            ZTEST_CHECK(alone[0] > 30 && alone[0] > alone[1] * 1.9 && alone[1] > alone[2] * 1.8);
            zr_draw_item_default(&it, fmodel, map_set, kSpecular);
            ZTEST_CHECK_EQ(it.variant, ZR_VARIANT_SPECULAR);
            it.lights = &lights;
            it.highlight = &extra;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, one[0], one[1], one[2], 2));
            ZTEST_CHECK_EQ(st.highlight_strips, 0);
            ZTEST_CHECK_EQ(st.draws, 1);
            /* The lit variant of the same block has no highlight. */
            it.variant = ZR_VARIANT_LIGHT;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, lane(diffuse), lane(diffuse), lane(diffuse), 1));
            /* Two strips: the highlight alone is added over the lit strip. */
            it.variant = ZR_VARIANT_SPECULAR_TWO_STRIPS;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, two[0], two[1], two[2], 2));
            ZTEST_CHECK_EQ(st.highlight_strips, 1);
            ZTEST_CHECK_EQ(st.draws, 2);
            CHECK_DECIDED(st, triangles_out, 1);
            /* With a state of its own that replaces the picture, the second strip shows. */
            ZrState replace;
            zr_state_default(&replace);
            extra.highlight_state = &replace;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, alone[0], alone[1], alone[2], 2));
            extra.highlight_state = nullptr;

            /* The programs differ where the vertex color is not 128 and where the light is
             * above 1. Vertex colors of 64, a light color of 2: the light is
             * D = 2 * 1 + 0.1 = 2.1 per channel. Per vertex, with h the highlight of the
             * light color 2 (H S of the programs):
             *   highlight (PLAIN):   min(D 64, 255) + h 64
             *   reflection (PLAIN):  min(D 64, 255) + h 128, the highlight on 128
             *   highlight (ADD):     min(D, 1) 64 + h 64, the light clamped to 1 first
             *   reflection (ADD):    min(D 64, 128) + min(h, 1) 128
             * The material has no reflection window, so the reflection programs draw their
             * first strip alone. */
            lights.color[0][0] = lights.color[0][1] = lights.color[0][2] = 2.0f;
            const double dim_diffuse = (1.0 * 2.0 * 1.0 + 0.1) * 64;
            double spec_plain[3] = {0, 0, 0}, refl_plain[3] = {0, 0, 0}, spec_add[3] = {0, 0, 0},
                   refl_add[3] = {0, 0, 0};
            for (const V3 &p : corners) {
                V3 to_camera = unit(camera - p);
                V3 mirrored = normal * (2 * dot(normal, to_camera)) - to_camera;
                double s = std::fmax(0.0, dot(mirrored, {0, 0, 1}));
                s = s * s;
                s = s * s;
                for (int k = 0; k < 3; k++) {
                    double h = s * 2.0 * specular[k] * 0.8;
                    spec_plain[k] += lane(std::fmin(dim_diffuse, 255.0) + h * 64) / 3;
                    refl_plain[k] += lane(std::fmin(dim_diffuse, 255.0) + h * 128) / 3;
                    spec_add[k] += lane(64 + h * 64) / 3;
                    refl_add[k] += lane(std::fmin(dim_diffuse, 128.0) + std::fmin(h, 1.0) * 128) / 3;
                }
            }
            /* By hand for the red channel of the first corner: the mirror image is
             * (-50, -50, 200) / 212.13, its z 0.9428 to the fourth power is 0.7901, so
             * h = 0.7901 * 2 * 1 * 0.8 = 1.264. PLAIN: 134.4 + 80.9 = 215, and 134.4 + 161.8
             * clamps to 255. ADD: 64 + 80.9 = 144, and 128 + 128 = 256 clamps to 255. */
            ZTEST_CHECK(std::fabs(lane(std::fmin(dim_diffuse, 255.0) + 1.2641 * 64) - 215) < 0.5);
            zr_draw_item_default(&it, fmodel, map_set, kSpecularDim);
            it.lights = &lights;
            it.highlight = &extra;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, spec_plain[0], spec_plain[1], spec_plain[2], 2));
            it.variant = ZR_VARIANT_REFLECTION;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, refl_plain[0], refl_plain[1], refl_plain[2], 2));
            ZTEST_CHECK_EQ(st.reflection_strips, 0);
            it.family = ZR_FAMILY_ADD;
            it.variant = ZR_VARIANT_SPECULAR;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, spec_add[0], spec_add[1], spec_add[2], 2));
            it.variant = ZR_VARIANT_REFLECTION;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, refl_add[0], refl_add[1], refl_add[2], 2));
            lights.color[0][0] = lights.color[0][1] = lights.color[0][2] = 0.5f;
        }

        /* ---- Wide normals ---- */
        {
            /* The console's normal is (-a, -a, -a) with a = 1.5 2^128. Its dot product with a
             * direction has the sign of minus the sum of the direction's lanes and a magnitude
             * near 2^128 that the unit clamps to its largest number, so every positive light
             * term saturates and every product with 0 stays 0.
             *
             * Light 0 points to (0, 0, -1): n . L0 > 0, red color 0.5. Light 1 points to
             * (0, 0, 1): n . L1 < 0, blue color 0.5. Ambient 0.1, vertex color 128.
             *
             * The light program: red saturates, green and blue keep the ambient, 0.1 * 128. */
            ZrLightParams lights = {};
            lights.direction[0][2] = -1;
            lights.color[0][0] = 0.5f;
            lights.direction[1][2] = 1;
            lights.color[1][2] = 0.5f;
            lights.ambient[0] = lights.ambient[1] = lights.ambient[2] = 0.1f;
            lights.camera[0] = 150;
            lights.camera[1] = 150;
            lights.camera[2] = 200;
            ZrHighlightParams extra = {};
            extra.scale = 0.8f;
            zr_draw_item_default(&it, fmodel, map_set, kWide);
            it.lights = &lights;
            it.highlight = &extra;
            it.variant = ZR_VARIANT_LIGHT;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 255, 12, 12, 1));

            /* The highlight program on the raw normal. With t = camera - p (positive lanes
             * here), n . t is near -2^128 |t|, a = n (n . t) clamps to the largest number in
             * every lane, and m = (a r + a r) - t r stays huge and positive in every lane. So
             * m . L1 > 0 and m . L0 < 0: H = max(0, m . L1)^4 C1 saturates blue and is 0 in red
             * and green (a product of the largest number with 0). The host's floats would make
             * that product a NaN. Expected: red from the light, green the ambient, blue from
             * the highlight. */
            it.variant = ZR_VARIANT_SPECULAR;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 255, 12, 255, 1));
            /* With the normalisation: the squares clamp, ERLENG gives about 2^-64.5 and the
             * normal stays about 2^63.5 long, with the same signs. The same colors. Taking the
             * host's arithmetic, the square overflows and the normal becomes 0 (ambient only). */
            it.flags |= ZR_ITEM_NORMALIZE;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 255, 12, 255, 1));
            /* Two strips with a state of its own for the second: H (c S) alone, the alpha of
             * the vertex. */
            it.variant = ZR_VARIANT_SPECULAR_TWO_STRIPS;
            ZrState replace;
            zr_state_default(&replace);
            extra.highlight_state = &replace;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 0, 0, 255, 1));
            extra.highlight_state = nullptr;
            it.flags &= ~ZR_ITEM_NORMALIZE;

            /* The rigid ADD family with a point light of green color 1. Its offsets o from
             * the vertices have lanes far above 1, so each product o_k n_k clamps to the
             * largest number with its sign, and so does every partial sum of
             * (o0 n0 + o1 n1) + o2 n2. With the light at (-300, -300, -500) all three products
             * are positive: the weight is the largest number times 1 / (o . o) and saturates
             * green, added after the vertex color. */
            lights.point_count = 1;
            lights.point_position[0][0] = -300;
            lights.point_position[0][1] = -300;
            lights.point_position[0][2] = -500;
            lights.point_color[0][1] = 1.0f;
            it.family = ZR_FAMILY_ADD;
            it.variant = ZR_VARIANT_LIGHT;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 255, 255, 12, 1));
            /* At (300, 300, -500) the first two products are the negative largest number, the
             * third the positive one: the sum is 0 and the light adds nothing, although the
             * exact dot product, -a (o0 + o1 + o2), is positive for every vertex. */
            lights.point_position[0][0] = 300;
            lights.point_position[0][1] = 300;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 255, 12, 12, 1));
            lights.point_position[0][0] = -300;
            lights.point_position[0][1] = -300;
            /* The ADD highlight program: D clamped to 1 times c, P, and H S c. */
            it.variant = ZR_VARIANT_SPECULAR;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 128, 255, 255, 1));
        }

        /* ---- Reflections ---- */
        {
            /* From far above, the direction to the camera and its mirror image are both
             * (0, 0, 1). The program takes the mirror image in the light directions: with the
             * third light along z (and no light color) that is d = (0, 0, 1). x and y of the
             * turned d go from -1..1 to 0..1: 0.5. The window starts at u = 0.125 and is 0.5
             * wide, so u = 0.375, the green texel. */
            ZrLightParams lights = {};
            lights.ambient[0] = lights.ambient[1] = lights.ambient[2] = 0.25f;
            lights.direction[2][2] = 1;
            lights.camera[0] = 133;
            lights.camera[1] = 133;
            lights.camera[2] = 1.0e6f;
            ZrHighlightParams extra = {};
            extra.scale = 1;
            extra.reflection_alpha = 0.5f;
            extra.reflection_window[0] = 0.125f;
            extra.reflection_window[1] = 0.5f;
            extra.reflection_window[3] = 1;
            extra.reflection_rotation[0] = extra.reflection_rotation[5] = extra.reflection_rotation[10] = 1;
            ZrState replace;
            zr_state_default(&replace);
            extra.reflection_state = &replace;
            zr_draw_item_default(&it, fmodel, map_set, kReflection);
            ZTEST_CHECK_EQ(it.variant, ZR_VARIANT_REFLECTION);
            it.lights = &lights;
            it.highlight = &extra;
            draw_one(flat);
            /* The strip's color is the alpha times 128 in every lane: 64, which halves the texel. */
            ZTEST_CHECK(near(133, 133, 0, 127, 0, 2));
            ZTEST_CHECK_EQ(st.reflection_strips, 1);
            ZTEST_CHECK_EQ(st.draws, 2);
            /* A rotation that turns z into x moves the coordinate to the window's end:
             * u = 0.125 + 1 * 0.5 = 0.625, the blue texel. */
            extra.reflection_rotation[8] = 1;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 0, 0, 127, 2));
            /* Without the rotation, the first light along z gives d = (1, 0, 0) and the blue
             * texel too: the mirror image itself, (0, 0, 1), would give the green one. */
            extra.reflection_rotation[8] = 0;
            lights.direction[2][2] = 0;
            lights.direction[0][2] = 1;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 0, 0, 127, 2));
            /* The front face programs of the rigid ADD family turn the mirror image itself.
             * Seen from far below, the triangle shows its front: the direction to the camera
             * is (0, 0, -1), its mirror image about the normal (0, 0, 1) is (0, 0, -1), whose
             * x of 0 gives the green texel, while d = (-1, 0, 0) of the other programs gives
             * u = 0.125, the red texel. */
            lights.camera[2] = -1.0e6f;
            it.family = ZR_FAMILY_ADD;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 127, 0, 0, 2));
            it.sides = ZR_SIDES_FRONT;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 0, 127, 0, 2));
            ZTEST_CHECK_EQ(st.reflection_strips, 1);
            it.sides = ZR_SIDES_BOTH;
            it.family = ZR_FAMILY_PLAIN;
            lights.camera[2] = 1.0e6f;
            lights.direction[0][2] = 0;
            lights.direction[2][2] = 1;
            extra.reflection_rotation[8] = 1;
            /* The state of the second strip by default blends it by its alpha of 64 over the
             * lit strip, whose color is 128 * 0.25 = 32. */
            extra.reflection_state = nullptr;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 16, 16, 32 + (127 - 32) / 2.0, 2));
            /* The lit variant draws the first strip alone. */
            it.variant = ZR_VARIANT_LIGHT;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 32, 32, 32, 1));
            ZTEST_CHECK_EQ(st.reflection_strips, 0);
        }

        /* ---- The face test ---- */
        {
            ZrLightParams lights = {};
            lights.ambient[0] = lights.ambient[1] = lights.ambient[2] = 1;
            lights.camera[2] = 1000;
            /* Stored face normals point into the surface. The first triangle's points away
             * from the camera, so the triangle faces it. The second triangle's is reversed. */
            zr_draw_item_default(&it, fmodel, map_set, kFace);
            it.lights = &lights;
            it.sides = ZR_SIDES_FRONT;
            draw_one(flat);
            ZTEST_CHECK(near(120, 120, 128, 128, 128, 1) && background(180, 180));
            CHECK_DECIDED(st, triangles_culled, 1);
            CHECK_DECIDED(st, triangles_out, 1);
            it.sides = ZR_SIDES_BACK;
            draw_one(flat);
            ZTEST_CHECK(background(120, 120) && near(180, 180, 128, 128, 128, 1));
            it.sides = ZR_SIDES_BOTH;
            draw_one(flat);
            ZTEST_CHECK(near(120, 120, 128, 128, 128, 1) && near(180, 180, 128, 128, 128, 1));
            ZTEST_CHECK_EQ(st.triangles_culled, 0);
            /* A rigid block without face normals takes its normals from its positions by
             * the rule of the skinned strips below. Its one triangle is (100, 100), (100, 200),
             * (200, 100) at z = 0, an even vertex: the normal (0, 0, 10000) points at the
             * camera, so the triangle shows its back. */
            zr_draw_item_default(&it, fmodel, map_set, kPoint);
            it.lights = &lights;
            it.sides = ZR_SIDES_BACK;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 64, 64, 64, 1));
            ZTEST_CHECK_EQ(st.triangles_culled, 0);
            it.sides = ZR_SIDES_FRONT;
            draw_one(flat);
            ZTEST_CHECK(background(133, 133));
            CHECK_DECIDED(st, triangles_culled, 1);

            /* A skinned strip has no stored normals. The normal of the triangle that vertex i
             * closes is taken from its own positions, the way the stored ones of rigid
             * blocks relate to theirs: against (p1 - p0) x (p2 - p0) for an even i, along it
             * for an odd i. Both triangles of this flat strip get (0, 0, 10000), which
             * points at the camera: as normals that point into the surface they say that
             * the strip shows its back. */
            const V3 q[4] = {{100, 100, 0}, {100, 200, 0}, {200, 100, 0}, {200, 200, 0}};
            V3 even = cross(q[1] - q[0], q[2] - q[0]) * -1.0, odd = cross(q[2] - q[1], q[3] - q[1]);
            ZTEST_CHECK(even.z == 10000 && odd.z == 10000);
            ZTEST_CHECK(dot(even, V3{0, 0, 1000} - q[2]) > 0);
            float part_bone[16];
            identity(part_bone);
            zr_draw_item_default(&it, fmodel, map_set, kFaceSkin);
            it.lights = &lights;
            it.bone_matrices = part_bone;
            it.bone_count = 1;
            it.sides = ZR_SIDES_BACK;
            draw_one(flat);
            ZTEST_CHECK(near(120, 120, 128, 128, 128, 1) && near(180, 180, 128, 128, 128, 1));
            it.sides = ZR_SIDES_FRONT;
            draw_one(flat);
            ZTEST_CHECK(background(120, 120) && background(180, 180));
            CHECK_DECIDED(st, triangles_culled, 2);
            /* The mirror turns y into -y before the test, which turns the strip over. The
             * part matrix brings the mirrored strip back into the picture: y becomes 448 - y. */
            float down[16];
            identity(down);
            down[13] = 448;
            it.part_matrix = down;
            it.flags |= ZR_ITEM_MIRROR_Y;
            draw_one(flat);
            ZTEST_CHECK(near(150, 300, 128, 128, 128, 1) && background(150, 150));
            ZTEST_CHECK(near(150, 250, 128, 128, 128, 1) && background(150, 240) && background(150, 355));
            it.sides = ZR_SIDES_BACK;
            draw_one(flat);
            ZTEST_CHECK(background(150, 300));
            /* Two-sided skinned blocks mirror Y cleanly as well (matching PS2 VU1 behavior
             * where floor-reflection clones use two-sided blocks). */
            it.sides = ZR_SIDES_BOTH;
            draw_one(flat);
            ZTEST_CHECK(near(150, 300, 128, 128, 128, 1) && background(150, 150));
            ZTEST_CHECK(near(150, 250, 128, 128, 128, 1) && background(150, 240) && background(150, 355));
        }

        /* ---- The shape blend ---- */
        {
            /* Each value is first + (second - first) * weight. Half way between the square
             * at 100 and the one at 200 lies the square from 150 to 250. */
            zr_draw_item_default(&it, fmodel, map_set, kShape);
            it.shape_weight = 0.5f;
            draw_one(flat);
            ZTEST_CHECK(near(153, 150, 128, 128, 128, 1) && near(247, 150, 128, 128, 128, 1));
            ZTEST_CHECK(background(145, 150) && background(255, 150));
            ZTEST_CHECK(background(325, 325)); /* the positions of the file are replaced */
            ZTEST_CHECK_EQ(st.vertices_blended, 4);
            /* A weight above 1 counts as 1. */
            it.shape_weight = 3;
            draw_one(flat);
            ZTEST_CHECK(near(203, 150, 128, 128, 128, 1) && near(297, 150, 128, 128, 128, 1));
            ZTEST_CHECK(background(195, 150) && background(305, 150));
            /* A weight of 0 gives the first target, not the positions of the file. */
            it.shape_weight = 0;
            draw_one(flat);
            ZTEST_CHECK(near(103, 150, 128, 128, 128, 1) && background(205, 150) && background(325, 325));

            /* Target kind 2 blends the colors: a quarter of the way from (200, 0, 0) to
             * (0, 200, 0) is (150, 50, 0). */
            zr_draw_item_default(&it, fmodel, map_set, kShapeColor);
            it.shape_weight = 0.25f;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 200 + (0 - 200) * 0.25, 0 + (200 - 0) * 0.25, 0, 1));
            ZTEST_CHECK_EQ(st.vertices_blended, 3);
        }

        /* ---- The silhouette and drop shadow families ---- */
        {
            ZrViewParams deep = pixel_view();
            /* The third vertex lies outside the clip volume: the plain family drops the triangle. */
            zr_draw_item_default(&it, fmodel, map_set, kOutside);
            draw_one(deep);
            ZTEST_CHECK(background(120, 120));
            CHECK_DECIDED(st, triangles_rejected, 1);
            /* The silhouette family has no clip test, and its alpha stops at 110. */
            it.family = ZR_FAMILY_TEX_ENV;
            it.state.blend = ZR_BLEND_NORMAL;
            draw_one(deep);
            ZTEST_CHECK_EQ(st.triangles_rejected, 0);
            ZTEST_CHECK(near(120, 120, kBackground[0] + (128 - kBackground[0]) * 110 / 128.0,
                             kBackground[1] + (128 - kBackground[1]) * 110 / 128.0,
                             kBackground[2] + (128 - kBackground[2]) * 110 / 128.0, 2));
            /* The drop shadow family draws lane w of the ambient color in every lane. */
            ZrLightParams lights = {};
            lights.ambient[3] = 64;
            zr_draw_item_default(&it, fmodel, map_set, kPoint);
            it.family = ZR_FAMILY_DROP;
            it.lights = &lights;
            draw_one(flat);
            ZTEST_CHECK(near(133, 133, 64, 64, 64, 1));
            /* Neither has a program for the map layout. */
            zr_draw_item_default(&it, fmodel, map_set, kPointMap);
            it.family = ZR_FAMILY_TEX_ENV;
            draw_one(flat);
            ZTEST_CHECK(background(133, 133));
            ZTEST_CHECK_EQ(st.items_skipped, 1);
        }

        /* ---- The step of the projected texture on the map layout ---- */
        {
            /* The map block's normals by index: up (113) at (100, 100), (0.5, -0.866, 0) (5)
             * at (100, 200), none (255) at (200, 100). Its color is grey 64. A vertex whose
             * normal turns away from the first light direction loses its color, a vertex
             * without a normal keeps it. Near (100, 200) the picture follows that vertex. */
            ZrProjectionParams projection = {};
            projection.kind = ZR_PROJECTION_HARD_STEP;
            identity(projection.matrix);
            ZrLightParams lights = {};
            lights.ambient[0] = lights.ambient[1] = lights.ambient[2] = 1;
            const double w0 = 1 - 0.905 - 0.015, w1 = 0.905, w2 = 0.015; /* at (101.5, 190.5) */
            for (int down = 0; down < 2; down++) {
                lights.direction[0][1] = down ? -1.0f : 1.0f;
                const V3 direction = {0, down ? -1.0 : 1.0, 0};
                const V3 up = {0, 1, 0}, slanted = {0.5, -0.866, 0};
                bool lit0 = dot(up, direction) > 0;
                bool lit1 = dot(slanted, direction) > 0;
                ZTEST_CHECK(lit0 == !down && lit1 == (down != 0));
                double grey = 64 * ((lit0 ? w0 : 0) + (lit1 ? w1 : 0) + w2);
                zr_draw_item_default(&it, fmodel, map_set, kPointMap);
                it.family = ZR_FAMILY_PROREAL;
                it.variant = ZR_VARIANT_VERTEX_COLOR;
                it.projection = &projection;
                it.lights = &lights;
                draw_one(flat);
                ZTEST_CHECK(near(101, 190, grey, grey, grey, 2));
                ZTEST_CHECK_EQ(st.items_skipped, 0);
            }
        }

        /* ---- The records of the last frame ---- */
        {
            ZrFrame *f = begin_frame();
            zr_scene_begin_view(f, &flat);
            /* Light sets: an equal set keeps its number. */
            ZrSceneLightSet sun = {}, lamp = {};
            sun.direction[0][1] = 1;
            sun.color[0][0] = 0.5f;
            sun.key_light = 0;
            lamp = sun;
            lamp.point_count = 1;
            lamp.point_position[0][1] = 20;
            const uint32_t sun_number = zr_scene_add_light_set(f, &sun);
            const uint32_t lamp_number = zr_scene_add_light_set(f, &lamp);
            ZTEST_CHECK(sun_number == 1 && lamp_number == 2 && zr_scene_add_light_set(f, &sun) == 1);
            zr_draw_item_default(&it, fmodel, map_set, kReflection);
            it.pass = 7;
            it.key = 0x1234;
            it.state.blend = ZR_BLEND_ADD;
            it.light_set = lamp_number;
            zr_scene_draw(f, &it, 1);
            zr_draw_item_default(&it, fmodel, map_set, kSkinTwo);
            it.family = ZR_FAMILY_PROREAL;
            it.role = ZR_ROLE_REDRAW;
            zr_scene_draw(f, &it, 1);
            zr_scene_end_view(f);
            zr_frame_submit(f);
            /* With the stage on the card the records are complete once the card's counts came. */
            zr_scene_settle(ctx);
            ZrSceneItemRecord records[4];
            ZTEST_CHECK_EQ(zr_scene_last_items(records, 4), 2);
            ZTEST_CHECK_EQ(zr_scene_last_items(nullptr, 0), 2);
            ZTEST_CHECK_STR(records[0].model_name, "/features");
            ZTEST_CHECK_STR(records[0].block_name, "reflection");
            ZTEST_CHECK(records[0].key == 0x1234 && records[0].pass == 7 && records[0].block == kReflection);
            ZTEST_CHECK(records[0].family == ZR_FAMILY_PLAIN && records[0].variant == ZR_VARIANT_REFLECTION);
            ZTEST_CHECK(records[0].blend == ZR_BLEND_ADD && records[0].drawn == 1 && records[0].joint_mode == 0);
            /* A strip on the card has its kept triangles counted by the card. */
            const int stage = zr_scene_vertex_stage(ctx);
            const bool card = stage != ZR_VERTEX_STAGE_PRECISE;
            ZTEST_CHECK(records[0].vertices == 3 && records[0].triangles_in == 1 && records[0].triangles_out == 1);
            ZTEST_CHECK_EQ(records[0].stage, card ? ZR_ITEM_STAGE_CARD : ZR_ITEM_STAGE_PROCESSOR);
            ZTEST_CHECK(records[0].image == ZR_IMAGE_NONE);
            ZTEST_CHECK_STR(records[1].block_name, "skin2");
            ZTEST_CHECK(records[1].drawn == 0 && records[1].joint_mode == 2 && records[1].family == ZR_FAMILY_PROREAL);
            ZTEST_CHECK(records[0].role == ZR_ROLE_MAIN && records[1].role == ZR_ROLE_REDRAW);
            ZTEST_CHECK(records[0].light_set == 2 && records[1].light_set == 0);
            ZrSceneLightSet sets[4];
            ZTEST_CHECK_EQ(zr_scene_last_light_sets(sets, 4), 2);
            ZTEST_CHECK(std::memcmp(&sets[0], &sun, sizeof(sun)) == 0 &&
                        std::memcmp(&sets[1], &lamp, sizeof(lamp)) == 0);
            ZrSceneStats last;
            zr_scene_last_stats(&last);
            ZTEST_CHECK_EQ(last.items, 2);
            ZTEST_CHECK_EQ(last.items_skipped, 1);
            ZTEST_CHECK_EQ(last.triangles_out, 1);
            ZTEST_CHECK_EQ(last.items_by_stage[card ? ZR_ITEM_STAGE_CARD : ZR_ITEM_STAGE_PROCESSOR], 1);
        }

        zr_model_close(fmodel);
        zr_texture_set_close(map_set);
    }

    /* ---- Every program the card's stage takes, in every stage ----
     * Random strips of every family with every color program: the joints for one, two and four
     * entries, the mirror, the normalisation, the point lights on the vertex normals, on the
     * normals before the normalisation (the rigid ADD highlights) and on the normal table, the
     * front face programs of ADD, the projector with and without the hard step, the silhouette
     * without the clip test and with its flat alpha, the drop shadow, one fog value per model,
     * both kinds of shape blend, the stored and the computed face test and vertices outside the
     * clip volume. The same frame is drawn with the stage on the processor, then on
     * the card with the processor's arithmetic (the picture must be the same to the bit), with the
     * card's own floats (the picture may differ), and in the comparison, which must find no
     * vertex and no triangle decision that differs. A card that cannot run the stage leaves all of
     * them on the processor, and the pictures are then equal as well. */
    {
        const int asked = zr_scene_vertex_stage(ctx);
        uint8_t key[16], map_key[16];
        for (int i = 0; i < 16; i++) {
            key[i] = static_cast<uint8_t>(0x90 + i);
            map_key[i] = static_cast<uint8_t>(0xC0 + i);
        }
        std::vector<TestImage> maps(1);
        maps[0] =
            TestImage{4, 1, 0, 1, 0, 0, 0, kNone, {255, 0, 0, 128, 0, 255, 0, 128, 0, 0, 255, 128, 255, 255, 0, 128}};
        std::vector<uint8_t> map_twin = build_texture_twin(map_key, maps);
        ZrTextureSet *map_set = zr_texture_set_open_memory(ctx, map_twin.data(), map_twin.size());
        ZTEST_CHECK(map_set != nullptr);
        std::vector<FeatureMaterial> fm(3);
        fm[1].specular[0] = 0.9f;
        fm[1].specular[1] = 0.6f;
        fm[1].specular[2] = 0.3f;
        fm[1].exponent = 4;
        fm[1].color[0] = 0.8f;
        fm[1].color[1] = 0.7f;
        fm[1].color[2] = 0.9f;
        fm[1].color[3] = 0.75f;
        fm[2].specular[3] = 0.4f;
        fm[2].exponent = 2.5f;
        fm[2].reflection = true;

        uint32_t seed = 0x1234567u;
        auto random = [&seed](float low, float high) {
            seed = seed * 1664525u + 1013904223u;
            return low + (high - low) * static_cast<float>(seed >> 8) / 16777216.0f;
        };
        struct Program {
            const char *name;
            uint32_t family, variant, joint_mode, material;
            bool map_layout, faces;
            uint8_t shape_kind; /* 0 none, 1 positions and normals, 2 colors */
            uint32_t sides;
            bool mirror, normalize;
            bool table;     /* normal indices */
            int projection; /* 0 none, 1 the shade, 2 the hard step */
            int six = 0;    /* the six-light program: 1 the item's lights, 2 the lights of the material */
        };
        const Program programs[] = {
            {"plainspec", ZR_FAMILY_PLAIN, ZR_VARIANT_SPECULAR, 0, 1, false, true, 0, ZR_SIDES_FRONT, false, true, false, 0},
            {"plaintwo", ZR_FAMILY_PLAIN, ZR_VARIANT_SPECULAR_TWO_STRIPS, 0, 1, false, false, 0, ZR_SIDES_BACK, false,
             false, false, 0},
            {"plainrefl", ZR_FAMILY_PLAIN, ZR_VARIANT_REFLECTION, 0, 2, false, false, 0, ZR_SIDES_BOTH, false, true, false, 0},
            {"plainshape", ZR_FAMILY_PLAIN, ZR_VARIANT_LIGHT, 0, 1, false, false, 1, ZR_SIDES_BOTH, false, false, false, 0},
            {"mapshape", ZR_FAMILY_PLAIN, ZR_VARIANT_VERTEX_COLOR, 0, 0, true, false, 2, ZR_SIDES_BOTH, false, false, false, 0},
            {"envspec", ZR_FAMILY_ENV, ZR_VARIANT_SPECULAR, 2, 1, false, false, 1, ZR_SIDES_FRONT, true, true, false, 0},
            {"envtwo", ZR_FAMILY_ENV, ZR_VARIANT_SPECULAR_TWO_STRIPS, 1, 1, false, false, 0, ZR_SIDES_BACK, false,
             true, false, 0},
            {"envcolor", ZR_FAMILY_ENV, ZR_VARIANT_VERTEX_COLOR, 0, 0, false, false, 2, ZR_SIDES_BOTH, false, false, false, 0},
            {"envlight", ZR_FAMILY_ENV, ZR_VARIANT_LIGHT, 4, 1, false, false, 0, ZR_SIDES_FRONT, false, false, false, 0},
            {"addrefl", ZR_FAMILY_ADD_ENV, ZR_VARIANT_REFLECTION, 4, 2, false, false, 2, ZR_SIDES_BOTH, false, true, false, 0},
            {"addlight", ZR_FAMILY_ADD_ENV, ZR_VARIANT_LIGHT, 2, 1, false, false, 1, ZR_SIDES_BACK, true, false, false, 0},
            {"addspec", ZR_FAMILY_ADD_ENV, ZR_VARIANT_SPECULAR, 1, 1, false, false, 0, ZR_SIDES_BOTH, false, true, false, 0},
            {"addtwo", ZR_FAMILY_ADD_ENV, ZR_VARIANT_SPECULAR_TWO_STRIPS, 2, 1, false, false, 0, ZR_SIDES_FRONT,
             false, false, false, 0},
            {"addcolor", ZR_FAMILY_ADD_ENV, ZR_VARIANT_VERTEX_COLOR, 4, 0, false, false, 0, ZR_SIDES_BOTH, false,
             false, false, 0},
            {"addenvmap", ZR_FAMILY_ADD_ENV, ZR_VARIANT_LIGHT, 2, 0, true, false, 0, ZR_SIDES_BOTH, false, false,
             true, 0},
            {"rigidfrontspec", ZR_FAMILY_ADD, ZR_VARIANT_SPECULAR, 0, 1, false, true, 0, ZR_SIDES_FRONT, false,
             true, false, 0},
            {"rigidfronttwo", ZR_FAMILY_ADD, ZR_VARIANT_SPECULAR_TWO_STRIPS, 0, 1, false, false, 0, ZR_SIDES_FRONT,
             false, false, false, 0},
            {"rigidfrontrefl", ZR_FAMILY_ADD, ZR_VARIANT_REFLECTION, 0, 2, false, false, 0, ZR_SIDES_FRONT, false,
             false, false, 0},
            {"rigidspec", ZR_FAMILY_ADD, ZR_VARIANT_SPECULAR, 0, 1, false, false, 1, ZR_SIDES_BOTH, false, true, false, 0},
            {"rigidtwo", ZR_FAMILY_ADD, ZR_VARIANT_SPECULAR_TWO_STRIPS, 0, 1, false, true, 0, ZR_SIDES_BACK, false,
             false, false, 0},
            {"rigidrefl", ZR_FAMILY_ADD, ZR_VARIANT_REFLECTION, 0, 2, false, false, 0, ZR_SIDES_BOTH, false, true, false, 0},
            {"rigidlight", ZR_FAMILY_ADD, ZR_VARIANT_LIGHT, 0, 1, false, false, 0, ZR_SIDES_FRONT, false, false, false, 0},
            {"rigidmap", ZR_FAMILY_ADD, ZR_VARIANT_VERTEX_COLOR, 0, 0, true, false, 2, ZR_SIDES_BOTH, false, false,
             true, 0},
            {"proreal", ZR_FAMILY_PROREAL, ZR_VARIANT_LIGHT, 4, 1, false, false, 0, ZR_SIDES_BOTH, false, true, false,
             2},
            {"prorealmap", ZR_FAMILY_PROREAL, ZR_VARIANT_VERTEX_COLOR, 0, 0, true, false, 0, ZR_SIDES_BOTH, false,
             false, true, 2},
            {"prorealshade", ZR_FAMILY_PROREAL, ZR_VARIANT_LIGHT, 0, 1, false, false, 0, ZR_SIDES_BOTH, false, false,
             false, 1},
            {"silhouette", ZR_FAMILY_TEX_ENV, ZR_VARIANT_LIGHT, 2, 1, false, false, 0, ZR_SIDES_BOTH, false, true, false, 0},
            {"silhouette4", ZR_FAMILY_TEX_ENV, ZR_VARIANT_LIGHT, 4, 1, false, false, 0, ZR_SIDES_BOTH, false,
             false, false, 0},
            {"drop", ZR_FAMILY_DROP, ZR_VARIANT_LIGHT, 1, 1, false, false, 0, ZR_SIDES_BOTH, false, false, false, 0},
            {"sixenv", ZR_FAMILY_ENV, ZR_VARIANT_LIGHT, 2, 1, false, false, 0, ZR_SIDES_BOTH, false, false, false, 0, 1},
            {"sixplain", ZR_FAMILY_PLAIN, ZR_VARIANT_LIGHT, 0, 1, false, false, 1, ZR_SIDES_FRONT, false, false, false, 0,
             2},
        };
        const int kPrograms = static_cast<int>(sizeof(programs) / sizeof(programs[0]));
        const uint32_t kStrip = 60;
        std::vector<FeatureBlock> fb(kPrograms);
        for (int b = 0; b < kPrograms; b++) {
            const Program &pr = programs[b];
            FeatureBlock &block = fb[b];
            block.name = pr.name;
            block.family = pr.family;
            block.variant = pr.variant;
            block.joint_mode = pr.joint_mode;
            block.material = pr.material;
            block.map_layout = pr.map_layout;
            for (uint32_t i = 0; i < kStrip; i++) {
                /* Most of the picture's area, some vertices beyond its edges or its depth. */
                const float x = random(-40.0f, 552.0f), y = random(-40.0f, 488.0f);
                const float z = (i % 11) == 5 ? 1.5f : random(-0.9f, 0.9f);
                TestVertex v = vertex(x, y, z, random(0, 255), random(0, 255), random(0, 255), random(0, 160),
                                      random(-1, 2), random(-1, 2));
                for (float &lane : v.normal)
                    lane = random(-1.5f, 1.5f);
                block.vertices.push_back(v);
                if (pr.faces)
                    for (int k = 0; k < 3; k++)
                        block.face_normals.push_back(random(-1, 1));
                if (pr.table)
                    block.normal_indices.push_back(static_cast<uint8_t>(random(0, 120)));
                if (pr.joint_mode) {
                    for (int k = 0; k < 4; k++) {
                        const float pick = random(0, 4);
                        block.joint_indices.push_back(pick >= 3.5f ? 0xFF : static_cast<uint8_t>(pick));
                        block.joint_weights.push_back(random(0.1f, 0.6f));
                    }
                }
            }
            if (pr.shape_kind) {
                block.morph_enabled = true;
                block.shape_kind = pr.shape_kind;
                block.morph_quadwords = pr.shape_kind == 2 ? 2 : 4;
                for (uint32_t i = 0; i < kStrip; i++)
                    for (int q = 0; q < 2; q++) {
                        if (pr.shape_kind == 2) {
                            for (int k = 0; k < 4; k++)
                                block.morph.push_back(random(0, 255));
                        } else {
                            const TestVertex &v = block.vertices[i];
                            for (float lane : {v.x + random(-30, 30), v.y + random(-30, 30), v.z, v.s})
                                block.morph.push_back(lane);
                        }
                    }
                if (pr.shape_kind == 1)
                    for (uint32_t i = 0; i < kStrip * 2; i++)
                        for (int k = 0; k < 4; k++)
                            block.morph.push_back(random(-1, 1));
            }
        }
        std::vector<uint8_t> twin = build_feature_twin(key, fb, fm, map_key);
        ZrModel *model = zr_model_open_memory(ctx, twin.data(), twin.size());
        ZTEST_CHECK(model != nullptr);

        /* Four joints that turn about z by a little and move, the third one with a scale. */
        float joints[4 * 16];
        for (int k = 0; k < 4; k++) {
            float *m = joints + k * 16;
            identity(m);
            const float a = random(-0.2f, 0.2f);
            m[0] = std::cos(a);
            m[1] = std::sin(a);
            m[4] = -std::sin(a);
            m[5] = std::cos(a);
            m[12] = random(-20, 20);
            m[13] = random(-20, 20);
        }
        joints[32] = 1.125f;
        /* The mirror turns y into -y: the part matrix brings it back, y becomes 448 - y. */
        float back[16];
        identity(back);
        back[5] = -1;
        back[13] = 448;
        ZrLightParams lights = {};
        for (int k = 0; k < 3; k++) {
            for (int j = 0; j < 3; j++) {
                lights.direction[k][j] = random(-1, 1);
                lights.color[k][j] = random(0.2f, 1.0f);
                lights.point_color[k][j] = random(0, 4000);
            }
            lights.point_position[k][0] = random(0, 512);
            lights.point_position[k][1] = random(0, 448);
            lights.point_position[k][2] = random(-1, 1);
        }
        lights.point_count = 2;
        /* The projected texture: x and y of the picture to 0 to 1, fitted into a window. */
        ZrProjectionParams shade = {}, step = {};
        identity(shade.matrix);
        shade.matrix[0] = 1.0f / 512.0f;
        shade.matrix[5] = 1.0f / 448.0f;
        shade.matrix[12] = random(-0.1f, 0.1f);
        shade.uv_window[0] = 0.125f;
        shade.uv_window[1] = 0.75f;
        shade.uv_window[2] = 0.0625f;
        shade.uv_window[3] = 0.875f;
        step = shade;
        shade.kind = ZR_PROJECTION_SHADE;
        step.kind = ZR_PROJECTION_HARD_STEP;
        lights.ambient[0] = 0.25f;
        lights.ambient[1] = 0.2f;
        lights.ambient[2] = 0.3f;
        lights.ambient[3] = 0.5f;
        lights.camera[0] = 256;
        lights.camera[1] = 224;
        lights.camera[2] = -400;
        ZrHighlightParams highlight = {};
        highlight.scale = 0.8f;
        highlight.reflection_alpha = 0.6f;
        highlight.reflection_window[1] = 1;
        highlight.reflection_window[3] = 1;
        for (int k = 0; k < 12; k++)
            highlight.reflection_rotation[k] = random(-1, 1);
        /* The six lights and the split ambient, for the item and for a material. */
        ZrLightParams six = lights, six_material = lights;
        for (ZrLightParams *l : {&six, &six_material}) {
            l->program = ZR_LIGHT_PROGRAM_SIX_SPLIT;
            for (int k = 0; k < 3; k++) {
                for (int j = 0; j < 3; j++) {
                    l->direction_more[k][j] = random(-1, 1);
                    l->color_more[k][j] = random(0.1f, 0.8f);
                }
                l->ambient_lower[k] = random(0.0f, 0.4f);
                l->split_axis[k] = random(-0.6f, 0.6f);
            }
        }
        six_material.point_count = 3;
        const ZrLightParams *material_lights[3] = {nullptr, &six_material, nullptr};
        /* The fade of the alpha by a plane across the picture, and multiply colors per material. */
        const float fade[7] = {0.8f, 0.6f, 0.0f, -150.0f, 0.0f, 200.0f, 1.0f / 200.0f};
        const float material_multiply[3 * 4] = {0.5f, 1.0f, 0.25f, 0.75f, 1.0f, 0.0f, 1.0f, 1.0f,
                                                0.0f, 0.0f, 0.0f, 0.5f};
        ZrViewParams fogged = pixel_view();
        fogged.fog_params[0] = 30;
        fogged.fog_params[1] = 220;
        fogged.fog_params[2] = 400;
        fogged.fog_params[3] = -200;
        fogged.fog_color[3] = 140.5f;

        ZrMaterialProgram color_programs[3] = {};
        float material_scroll[12];
        for (int m = 0; m < 3; m++) {
            ZrDrawItem plain;
            zr_draw_item_default(&plain, model, map_set, 0);
            color_programs[m].program = ZR_MATERIAL_PROGRAM_ENVIRONMENT;
            color_programs[m].second_scale[0] = random(0.5f, 2.0f);
            color_programs[m].second_scale[1] = random(0.5f, 2.0f);
            color_programs[m].second_state = plain.state;
            color_programs[m].second_state.depth_write = 0;
            color_programs[m].second_state.blend = ZR_BLEND_FIXED_ADD;
            color_programs[m].second_state.fixed_alpha = 64;
            for (int k = 0; k < 4; k++)
                material_scroll[m * 4 + k] = random(-2.0f, 2.0f);
        }
        std::vector<ZrDrawItem> items(static_cast<size_t>(kPrograms));
        for (int b = 0; b < kPrograms; b++) {
            ZrDrawItem &it = items[static_cast<size_t>(b)];
            const Program &pr = programs[b];
            zr_draw_item_default(&it, model, map_set, static_cast<uint32_t>(b));
            it.lights = &lights;
            it.highlight = &highlight;
            it.sides = static_cast<uint16_t>(pr.sides);
            it.state.fog = 1;
            it.shape_weight = random(0, 1);
            if (pr.joint_mode) {
                it.bone_matrices = joints;
                it.bone_count = 4;
            }
            if (pr.normalize)
                it.flags |= ZR_ITEM_NORMALIZE;
            if (pr.mirror) {
                it.flags |= ZR_ITEM_MIRROR_Y;
                it.part_matrix = back;
            }
            if (pr.projection)
                it.projection = pr.projection == 2 ? &step : &shade;
            if (pr.six) {
                it.lights = &six;
                if (pr.six == 2) {
                    it.material_lights = material_lights;
                    it.material_count = 3;
                    it.alpha_fade = fade;
                }
            }
            if (pr.family == ZR_FAMILY_ENV && pr.variant == ZR_VARIANT_VERTEX_COLOR) {
                it.material_multiply = material_multiply;
                it.material_count = 3;
                it.alpha_fade = fade;
                /* The environment routine of the vertex colour program on every material. */
                it.material_programs = color_programs;
            }
            /* A scroll of each material for both layers. */
            if (it.material_count == 3)
                it.material_scroll = material_scroll;
        }
        auto draw_all = [&](int stage, std::vector<uint8_t> &picture, ZrSceneStats &stats) {
            zr_scene_set_vertex_stage(ctx, stage, 0);
            ZrFrame *f = begin_frame();
            zr_scene_begin_view(f, &fogged);
            zr_scene_draw(f, items.data(), static_cast<int>(items.size()));
            zr_scene_end_view(f);
            zr_scene_stats(f, &stats);
            zr_frame_submit(f);
            zr_scene_settle(ctx);
            read();
            picture = pixels;
        };
        auto differing = [](const std::vector<uint8_t> &a, const std::vector<uint8_t> &b) {
            size_t count = 0;
            for (size_t i = 0; i + 3 < a.size(); i += 4)
                if (std::memcmp(&a[i], &b[i], 3) != 0)
                    count++;
            return count;
        };
        std::vector<uint8_t> precise, fast, very_fast, compared;
        ZrSceneStats stats_precise, stats_fast, stats_very_fast, stats_compare;
        ZrVertexStageCompare before = {}, after = {};
        ZrSceneStats last_precise, last_fast;
        draw_all(ZR_VERTEX_STAGE_PRECISE, precise, stats_precise);
        zr_scene_last_stats(&last_precise);
        draw_all(ZR_VERTEX_STAGE_FAST, fast, stats_fast);
        zr_scene_last_stats(&last_fast);
        const bool card = zr_scene_vertex_stage(ctx) == ZR_VERTEX_STAGE_FAST;
        draw_all(ZR_VERTEX_STAGE_VERY_FAST, very_fast, stats_very_fast);
        zr_scene_vertex_stage_compare(&before);
        draw_all(ZR_VERTEX_STAGE_COMPARE, compared, stats_compare);
        zr_scene_vertex_stage_compare(&after);
        size_t drawn = 0;
        for (size_t i = 0; i + 3 < precise.size(); i += 4)
            if (precise[i] != kBackground[0] || precise[i + 1] != kBackground[1] || precise[i + 2] != kBackground[2])
                drawn++;
        std::printf("every program: %zu pixels drawn; the card %s, %u of %u vertices on it; very fast differs in "
                    "%zu pixels\n",
                    drawn, card ? "runs the stage" : "cannot run the stage", stats_fast.vertices_card,
                    stats_fast.vertices_in, differing(precise, very_fast));
        ZTEST_CHECK(drawn > 20000);
        /* The second strips of the two-strip, six-light and vertex colour environment items. */
        ZTEST_CHECK_EQ(stats_precise.highlight_strips, 6u);
        ZTEST_CHECK_EQ(differing(precise, fast), 0u);
        ZTEST_CHECK_EQ(differing(precise, compared), 0u);
        if (card) {
            ZTEST_CHECK_EQ(stats_fast.vertices_card, stats_fast.vertices_in);
            ZTEST_CHECK_EQ(stats_fast.highlight_strips, 6u);
            ZTEST_CHECK_EQ(stats_fast.reflection_strips, 4u);
            /* The card's counts make the counters of the frame whole. */
            ZTEST_CHECK_EQ(last_fast.triangles_out, last_precise.triangles_out);
            ZTEST_CHECK_EQ(last_fast.triangles_rejected, last_precise.triangles_rejected);
            ZTEST_CHECK_EQ(last_fast.triangles_culled, last_precise.triangles_culled);
            ZTEST_CHECK(last_precise.triangles_culled > 0 && last_precise.triangles_rejected > 0);
            ZTEST_CHECK_EQ(last_fast.items_by_stage[ZR_ITEM_STAGE_CARD], static_cast<uint32_t>(kPrograms));
            /* The comparison: every program had vertices compared, none differ. */
            for (int b = 0; b < kPrograms; b++) {
                const Program &pr = programs[b];
                const ZrVertexStageDiff &d0 = before.integer[pr.family][pr.variant];
                const ZrVertexStageDiff &d1 = after.integer[pr.family][pr.variant];
                ZTEST_CHECK(d1.vertices > d0.vertices);
                ZTEST_CHECK_EQ(d1.differ - d0.differ, 0u);
                ZTEST_CHECK(d1.triangles > d0.triangles);
                ZTEST_CHECK_EQ(d1.triangles_differ - d0.triangles_differ, 0u);
            }
        }
        zr_scene_set_vertex_stage(ctx, asked, 0);
        zr_model_close(model);
        zr_texture_set_close(map_set);
    }

    emboss_routines(set, set_key);
    field_light(set, set_key);
    map_depth_offset(set, set_key);
    material_keep_beyond(set, set_key);
    ground_guard_overhead(set, set_key);
    ground_guard_keep_sloped(set, set_key);
    frustum_cull_items(set, set_key);

    /* ---- A caller outside the console's float mode is caught ---- */
    {
        zdbg_set_assert_handler(count_assert, nullptr);
        ZrFrame *f = begin_frame();
        zr_scene_begin_view(f, &view);
        zr_draw_item_default(&item, model, set, kBlockTriangle);
        zr_scene_draw(f, &item, 1);
        ZTEST_CHECK_EQ(g_float_mode_asserts, 0);
        const uint32_t token = zrt_float_mode_suspend();
        ZTEST_CHECK(!zrt_float_mode_active());
        zr_scene_draw(f, &item, 1);
        zrt_float_mode_resume(token);
        ZTEST_CHECK(zrt_float_mode_active());
        ZTEST_CHECK_EQ(g_float_mode_asserts, 1);
        zr_scene_end_view(f);
        zr_frame_submit(f);
        zdbg_set_assert_handler(nullptr, nullptr);
    }

    zr_model_close(model);
    zr_texture_set_close(set);
    /* A frame after the close destroys the images. */
    zr_frame_submit(begin_frame());
    zr_context_destroy(ctx);
    ZTEST_END();
}
