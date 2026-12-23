#include "engine/zgc_model_gltf.h"

#include "engine/zgc_json.h"
#include "zohar/zmod.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <utility>

namespace zgc {

namespace {

const int kFloat = 5126, kUnsignedByte = 5121, kUnsignedShort = 5123, kUnsignedInt = 5125, kByte = 5120, kShort = 5122;
const int kArrayBuffer = 34962, kElementArrayBuffer = 34963;
const int kRepeat = 10497, kClampToEdge = 33071, kNearest = 9728, kLinear = 9729;
const int kTriangles = 4;
/* The glTF binary container. */
const uint32_t kGlbMagic = 0x46546C67u, kGlbJson = 0x4E4F534Au, kGlbBin = 0x004E4942u;

/* The triangles, vertices and attributes of one material of a block, as the file holds them. */
struct Prim {
    uint32_t material = 0;
    std::vector<uint32_t> indices;
    std::vector<float> position;     /* 3 per vertex */
    std::vector<float> uv;           /* 2 per vertex */
    std::vector<float> normal;       /* 3 per vertex, or none */
    std::vector<float> color;        /* 4 per vertex, or none */
    bool color_bytes = false;        /* written as normalized bytes */
    std::vector<float> joints;       /* 4 per vertex: joints of the skeleton, or none */
    std::vector<float> weights;      /* 4 per vertex, or none */
    std::vector<float> face;         /* 3 per vertex, or none */
    std::vector<float> normal_index; /* 1 per vertex, or none */
    size_t vertex_count() const { return position.size() / 3; }
    /* Bit for bit: a value that is not a number equals itself. */
    static bool same(const std::vector<float> &a, const std::vector<float> &b) {
        return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
    }
    bool operator==(const Prim &o) const {
        return material == o.material && indices == o.indices && same(position, o.position) && same(uv, o.uv) &&
               same(normal, o.normal) && same(color, o.color) && same(joints, o.joints) && same(weights, o.weights) &&
               same(face, o.face) && same(normal_index, o.normal_index);
    }
};

/* The mapping of a window's texture coordinates, which count in whole textures, to its picture:
 * u = s * map[0] + map[1], v = t * map[2] + map[3], as the scene renderer samples the image of a
 * window. The identity for a material without a texture. */
void window_map(const ModelTwinTexture &w, float map[4]) {
    map[0] = map[2] = 1.0f;
    map[1] = map[3] = 0.0f;
    if (w.mode == 0 || w.width == 0 || w.height == 0)
        return;
    const float texture_width = static_cast<float>(1u << (w.log2_width & 15));
    const float texture_height = static_cast<float>(1u << (w.log2_height & 15));
    map[0] = texture_width / static_cast<float>(w.width);
    map[2] = texture_height / static_cast<float>(w.height);
    map[1] = w.wrap_s != 3 ? -static_cast<float>(w.x) / static_cast<float>(w.width) : 0.0f;
    map[3] = w.wrap_t != 3 ? -static_cast<float>(w.y) / static_cast<float>(w.height) : 0.0f;
}

void unit_vector(const float *in, float *out) {
    const double x = in[0], y = in[1], z = in[2];
    const double length = std::sqrt(x * x + y * y + z * z);
    if (!(length > 0.0) || !std::isfinite(length)) {
        /* A wide normal (zgc_model_twin.h) keeps its direction through a double. */
        double big = std::max(std::fabs(x), std::max(std::fabs(y), std::fabs(z)));
        if (big > 0.0 && std::isfinite(big)) {
            const double sx = x / big, sy = y / big, sz = z / big;
            const double l = std::sqrt(sx * sx + sy * sy + sz * sz);
            out[0] = static_cast<float>(sx / l);
            out[1] = static_cast<float>(sy / l);
            out[2] = static_cast<float>(sz / l);
            return;
        }
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = 1.0f;
        return;
    }
    out[0] = static_cast<float>(x / length);
    out[1] = static_cast<float>(y / length);
    out[2] = static_cast<float>(z / length);
}

/* A rest matrix as glTF takes it: the values the game keeps in lane w of the rows are left out. */
void node_matrix(const float in[16], double out[16]) {
    for (int i = 0; i < 16; i++)
        out[i] = static_cast<double>(in[i]);
    out[3] = out[7] = out[11] = 0.0;
    out[15] = 1.0;
}

/* 4 x 4 matrices in glTF's column order. */
void multiply(const double a[16], const double b[16], double out[16]) {
    double r[16];
    for (int c = 0; c < 4; c++)
        for (int row = 0; row < 4; row++) {
            double s = 0.0;
            for (int k = 0; k < 4; k++)
                s += a[k * 4 + row] * b[c * 4 + k];
            r[c * 4 + row] = s;
        }
    std::memcpy(out, r, sizeof(r));
}

/* The inverse of an affine matrix; the identity when it has none. */
bool invert_affine_checked(const double m[16], double out[16]) {
    const double a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9], g = m[2], h = m[6], i = m[10];
    const double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    double r[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    bool ok = false;
    if (std::fabs(det) > 1e-30 && std::isfinite(det)) {
        const double inv[9] = {(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det,
                               (f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det,
                               (d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det};
        /* inv is row-major for the column vectors: element (row, column). */
        for (int row = 0; row < 3; row++)
            for (int col = 0; col < 3; col++)
                r[col * 4 + row] = inv[row * 3 + col];
        for (int row = 0; row < 3; row++)
            r[12 + row] = -(r[row] * m[12] + r[4 + row] * m[13] + r[8 + row] * m[14]);
        ok = true;
    }
    std::memcpy(out, r, sizeof(r));
    return ok;
}

void invert_affine(const double m[16], double out[16]) {
    invert_affine_checked(m, out);
}

void identity(double m[16]) {
    for (int i = 0; i < 16; i++)
        m[i] = (i % 5 == 0) ? 1.0 : 0.0;
}

/* Decomposes a column-major affine 4x4 matrix into translation, unit quaternion (x, y, z, w) and
 * scale. Returns true when composing the result matches m within 1e-4 (no significant shear). */
bool decompose_trs(const double m[16], double t[3], double q[4], double s[3]) {
    t[0] = m[12];
    t[1] = m[13];
    t[2] = m[14];
    double c0[3] = {m[0], m[1], m[2]};
    double c1[3] = {m[4], m[5], m[6]};
    double c2[3] = {m[8], m[9], m[10]};
    s[0] = std::sqrt(c0[0] * c0[0] + c0[1] * c0[1] + c0[2] * c0[2]);
    s[1] = std::sqrt(c1[0] * c1[0] + c1[1] * c1[1] + c1[2] * c1[2]);
    s[2] = std::sqrt(c2[0] * c2[0] + c2[1] * c2[1] + c2[2] * c2[2]);
    const double det = c0[0] * (c1[1] * c2[2] - c1[2] * c2[1]) - c1[0] * (c0[1] * c2[2] - c0[2] * c2[1]) +
                       c2[0] * (c0[1] * c1[2] - c0[2] * c1[1]);
    if (det < 0.0)
        s[0] = -s[0];
    if (std::fabs(s[0]) < 1e-12 || std::fabs(s[1]) < 1e-12 || std::fabs(s[2]) < 1e-12) {
        q[0] = q[1] = q[2] = 0.0;
        q[3] = 1.0;
        return false;
    }
    const double m00 = c0[0] / s[0], m10 = c0[1] / s[0], m20 = c0[2] / s[0];
    const double m01 = c1[0] / s[1], m11 = c1[1] / s[1], m21 = c1[2] / s[1];
    const double m02 = c2[0] / s[2], m12 = c2[1] / s[2], m22 = c2[2] / s[2];
    const double tr = m00 + m11 + m22;
    double x = 0.0, y = 0.0, z = 0.0, w = 1.0;
    if (tr > 0.0) {
        const double k = 2.0 * std::sqrt(std::max(0.0, 1.0 + tr));
        w = 0.25 * k;
        x = (m21 - m12) / k;
        y = (m02 - m20) / k;
        z = (m10 - m01) / k;
    } else if (m00 > m11 && m00 > m22) {
        const double k = 2.0 * std::sqrt(std::max(0.0, 1.0 + m00 - m11 - m22));
        w = (m21 - m12) / k;
        x = 0.25 * k;
        y = (m01 + m10) / k;
        z = (m02 + m20) / k;
    } else if (m11 > m22) {
        const double k = 2.0 * std::sqrt(std::max(0.0, 1.0 + m11 - m00 - m22));
        w = (m02 - m20) / k;
        x = (m01 + m10) / k;
        y = 0.25 * k;
        z = (m12 + m21) / k;
    } else {
        const double k = 2.0 * std::sqrt(std::max(0.0, 1.0 + m22 - m00 - m11));
        w = (m10 - m01) / k;
        x = (m02 + m20) / k;
        y = (m12 + m21) / k;
        z = 0.25 * k;
    }
    const double len = std::sqrt(x * x + y * y + z * z + w * w);
    if (len > 0.0 && std::isfinite(len)) {
        x /= len;
        y /= len;
        z /= len;
        w /= len;
    } else {
        x = y = z = 0.0;
        w = 1.0;
    }
    if (w < 0.0) {
        x = -x;
        y = -y;
        z = -z;
        w = -w;
    }
    q[0] = x;
    q[1] = y;
    q[2] = z;
    q[3] = w;
    /* Check whether the upper 3x3 is orthogonal (no shear). */
    const double r[9] = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w),     2 * (x * z - y * w),
                         2 * (x * y - z * w),     1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
                         2 * (x * z + y * w),     2 * (y * z - x * w),     1 - 2 * (x * x + y * y)};
    for (int c = 0; c < 3; c++)
        for (int row = 0; row < 3; row++) {
            const double got = r[c * 3 + row] * s[c];
            const double want = m[c * 4 + row];
            if (std::fabs(got - want) > 1e-3 * std::max(1.0, std::fabs(want)))
                return false;
        }
    return true;
}

/* Validated parent index per joint: out-of-range, self-parent or cyclic links become -1. */
std::vector<int32_t> sanitize_parents(const std::vector<GltfJoint> &joints) {
    const size_t n = joints.size();
    std::vector<int32_t> parent(n, -1);
    for (size_t j = 0; j < n; j++) {
        const int32_t p = joints[j].parent;
        if (p >= 0 && static_cast<size_t>(p) < n && static_cast<size_t>(p) != j)
            parent[j] = p;
    }
    for (size_t j = 0; j < n; j++) {
        int32_t cur = parent[j];
        for (size_t step = 0; cur >= 0 && step < n; step++) {
            if (static_cast<size_t>(cur) == j) {
                parent[j] = -1;
                break;
            }
            cur = parent[static_cast<size_t>(cur)];
        }
        if (cur >= 0)
            parent[j] = -1;
    }
    return parent;
}

/* The placement of a rigid block, the identity for a skinned one or one without a joint. */
void block_placement(const ModelTwin &twin, const ModelGltfDescription &d, uint32_t b, double out[16]) {
    identity(out);
    if (twin.blocks[b].joint_mode != 0 || b >= d.block_place.size())
        return;
    const int32_t j = d.block_place[b];
    if (j >= 0 && static_cast<size_t>(j) < d.joints.size())
        node_matrix(d.joints[static_cast<size_t>(j)].matrix, out);
}

int32_t block_joint(const ModelGltfDescription &d, uint32_t b, uint32_t index) {
    if (b >= d.block_joints.size() || index >= d.block_joints[b].size())
        return -1;
    return d.block_joints[b][index];
}

/* The primitives the export writes for a block. */
std::vector<Prim> block_prims(const ModelTwin &twin, const ModelGltfDescription &d, uint32_t b) {
    const ModelTwinBlock &block = twin.blocks[b];
    std::vector<Prim> prims;
    std::map<uint32_t, size_t> by_material;
    for (uint32_t r = 0; r < block.run_count; r++) {
        const ModelTwinRun &run = twin.runs[block.first_run + r];
        auto found = by_material.find(run.material);
        if (found == by_material.end()) {
            found = by_material.emplace(run.material, prims.size()).first;
            prims.emplace_back();
            Prim &p = prims.back();
            p.material = run.material;
            p.color_bytes = (block.arrays & kModelTwinFloatColors) == 0;
        }
        Prim &p = prims[found->second];
        float map[4];
        window_map(twin.materials[run.material].texture, map);
        const uint32_t base = static_cast<uint32_t>(p.vertex_count());
        for (uint32_t i = 2; i < run.vertex_count; i++) {
            uint32_t a = base + i - 2, c = base + i - 1;
            if (i & 1)
                std::swap(a, c);
            p.indices.push_back(a);
            p.indices.push_back(c);
            p.indices.push_back(base + i);
        }
        for (uint32_t i = 0; i < run.vertex_count; i++) {
            const uint32_t g = run.first_vertex + i;
            const uint32_t l = g - block.first_vertex;
            const float *pos = &twin.positions[static_cast<size_t>(g) * 4];
            p.position.insert(p.position.end(), pos, pos + 3);
            p.uv.push_back(pos[3] * map[0] + map[1]);
            p.uv.push_back(twin.tex_t[g] * map[2] + map[3]);
            if (block.arrays & kModelTwinNormals) {
                float n[3];
                unit_vector(&twin.normals[(static_cast<size_t>(block.first[0]) + l) * 3], n);
                p.normal.insert(p.normal.end(), n, n + 3);
            }
            if (block.arrays & kModelTwinFloatColors) {
                const float *c = &twin.colors_float[(static_cast<size_t>(block.first[1]) + l) * 4];
                for (int k = 0; k < 4; k++)
                    p.color.push_back(std::min(1.0f, std::max(0.0f, c[k] / 255.0f)));
            } else if (block.arrays & kModelTwinByteColors) {
                const uint8_t *c = &twin.colors_byte[(static_cast<size_t>(block.first[2]) + l) * 4];
                for (int k = 0; k < 4; k++)
                    p.color.push_back(static_cast<float>(c[k]) / 255.0f);
            }
            if (block.arrays & kModelTwinNormalIndices)
                p.normal_index.push_back(static_cast<float>(twin.normal_indices[block.first[3] + l]));
            if (block.arrays & kModelTwinFaceNormals) {
                const float *f = &twin.face_normals[(static_cast<size_t>(block.first[4]) + l) * 3];
                p.face.insert(p.face.end(), f, f + 3);
            }
            if (block.arrays & kModelTwinSkin) {
                const uint8_t *index = &twin.joint_indices[(static_cast<size_t>(block.first[5]) + l) * 4];
                const float *weight = &twin.joint_weights[(static_cast<size_t>(block.first[6]) + l) * 4];
                const uint32_t limit = block.joint_mode == 1 ? 1 : block.joint_mode == 2 ? 2 : 4;
                float joints[4] = {0, 0, 0, 0}, weights[4] = {0, 0, 0, 0};
                int used = 0;
                float sum = 0.0f;
                for (uint32_t k = 0; k < limit; k++) {
                    if (index[k] == 0xFF) {
                        if (block.joint_mode == 4)
                            break;
                        continue;
                    }
                    const int32_t j = block_joint(d, b, index[k]);
                    const float w = block.joint_mode == 1 ? 1.0f : weight[k];
                    if (j < 0 || !(w > 0.0f))
                        continue;
                    joints[used] = static_cast<float>(j);
                    weights[used] = w;
                    sum += w;
                    used++;
                }
                if (!(sum > 0.0f)) {
                    const int32_t part = block_joint(d, b, 0);
                    joints[0] = static_cast<float>(part < 0 ? 0 : part);
                    weights[0] = 1.0f;
                }
                p.joints.insert(p.joints.end(), joints, joints + 4);
                p.weights.insert(p.weights.end(), weights, weights + 4);
            }
        }
    }
    return prims;
}

/* ---- Writing ---- */

class BinWriter {
  public:
    std::vector<uint8_t> bytes;
    std::string views, accessors;
    int view_count = 0, accessor_count = 0;

    int floats(const std::vector<float> &values, int components, const char *type, bool bounds,
               int target = kArrayBuffer) {
        const size_t count = values.size() / static_cast<size_t>(components);
        const size_t offset = align();
        bytes.resize(offset + values.size() * 4);
        if (!values.empty())
            std::memcpy(bytes.data() + offset, values.data(), values.size() * 4);
        const int view = add_view(offset, values.size() * 4, target);
        std::string extra;
        if (bounds && count) {
            std::string lo = "[", hi = "[";
            for (int c = 0; c < components; c++) {
                float a = values[static_cast<size_t>(c)], z = a;
                for (size_t i = 0; i < count; i++) {
                    a = std::min(a, values[i * static_cast<size_t>(components) + static_cast<size_t>(c)]);
                    z = std::max(z, values[i * static_cast<size_t>(components) + static_cast<size_t>(c)]);
                }
                lo += (c ? "," : "") + json_float(a);
                hi += (c ? "," : "") + json_float(z);
            }
            extra = ",\"min\":" + lo + "],\"max\":" + hi + "]";
        }
        return add_accessor(view, kFloat, count, type, false, extra);
    }
    int shorts(const std::vector<float> &values, int components, const char *type) {
        const size_t count = values.size() / static_cast<size_t>(components);
        const size_t offset = align();
        bytes.resize(offset + values.size() * 2);
        for (size_t i = 0; i < values.size(); i++) {
            const long v = std::lround(std::min(65535.0f, std::max(0.0f, values[i])));
            bytes[offset + i * 2] = static_cast<uint8_t>(v);
            bytes[offset + i * 2 + 1] = static_cast<uint8_t>(v >> 8);
        }
        const int view = add_view(offset, values.size() * 2, kArrayBuffer);
        return add_accessor(view, kUnsignedShort, count, type, false, "");
    }
    int bytes_of(const std::vector<float> &values, int components, const char *type, bool normalized) {
        const size_t count = values.size() / static_cast<size_t>(components);
        const size_t offset = align();
        bytes.resize(offset + values.size());
        for (size_t i = 0; i < values.size(); i++)
            bytes[offset + i] =
                static_cast<uint8_t>(normalized ? std::lround(std::min(1.0f, std::max(0.0f, values[i])) * 255.0f)
                                                : std::lround(std::min(255.0f, std::max(0.0f, values[i]))));
        const int view = add_view(offset, values.size(), kArrayBuffer);
        return add_accessor(view, kUnsignedByte, count, type, normalized, "");
    }
    int indices(const std::vector<uint32_t> &values) {
        const size_t offset = align();
        bytes.resize(offset + values.size() * 4);
        if (!values.empty())
            std::memcpy(bytes.data() + offset, values.data(), values.size() * 4);
        const int view = add_view(offset, values.size() * 4, kElementArrayBuffer);
        return add_accessor(view, kUnsignedInt, values.size(), "SCALAR", false, "");
    }
    int matrices(const std::vector<double> &values) {
        std::vector<float> f(values.begin(), values.end());
        const size_t offset = align();
        bytes.resize(offset + f.size() * 4);
        if (!f.empty())
            std::memcpy(bytes.data() + offset, f.data(), f.size() * 4);
        const int view = add_view(offset, f.size() * 4, 0);
        return add_accessor(view, kFloat, f.size() / 16, "MAT4", false, "");
    }

  private:
    size_t align() {
        bytes.resize((bytes.size() + 3) / 4 * 4, 0);
        return bytes.size();
    }
    int add_view(size_t offset, size_t length, int target) {
        if (view_count)
            views += ",";
        views += "{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) +
                 ",\"byteLength\":" + std::to_string(length) +
                 (target ? ",\"target\":" + std::to_string(target) : std::string()) + "}";
        return view_count++;
    }
    int add_accessor(int view, int component, size_t count, const char *type, bool normalized,
                     const std::string &extra) {
        if (accessor_count)
            accessors += ",";
        accessors += "{\"bufferView\":" + std::to_string(view) + ",\"componentType\":" + std::to_string(component) +
                     ",\"count\":" + std::to_string(count) + ",\"type\":\"" + type + "\"" +
                     (normalized ? ",\"normalized\":true" : "") + extra + "}";
        return accessor_count++;
    }
};

std::string float_list(const float *values, int count) {
    std::string out = "[";
    for (int i = 0; i < count; i++)
        out += (i ? "," : "") + json_float(values[i]);
    return out + "]";
}

std::string texture_extras(const ModelTwinTexture &t) {
    char text[1024];
    std::snprintf(text, sizeof(text),
                  "{\"mode\":%u,\"image\":%u,\"base_block\":%u,\"buffer_width\":%u,\"pixel_format\":%u,"
                  "\"palette_block\":%u,\"log2_width\":%u,\"log2_height\":%u,\"wrap_s\":%u,\"wrap_t\":%u,"
                  "\"min_u\":%u,\"max_u\":%u,\"min_v\":%u,\"max_v\":%u,\"x\":%u,\"y\":%u,\"width\":%u,"
                  "\"height\":%u,\"filter\":%u,\"alpha_from_texture\":%u,\"function\":%u,\"palette_format\":%u,"
                  "\"palette_storage\":%u,\"palette_offset\":%u,\"palette_load\":%u,\"status\":%u}",
                  t.mode, t.image, t.base_block, t.buffer_width, t.pixel_format, t.palette_block, t.log2_width,
                  t.log2_height, t.wrap_s, t.wrap_t, t.min_u, t.max_u, t.min_v, t.max_v, t.x, t.y, t.width, t.height,
                  t.filter, t.alpha_from_texture, t.function, t.palette_format, t.palette_storage, t.palette_offset,
                  t.palette_load, t.status);
    return text;
}

std::string material_extras(const ModelTwinMaterial &m, uint32_t index) {
    std::string out = "{\"index\":" + std::to_string(index) + ",\"texture\":" + texture_extras(m.texture) +
                      ",\"reflection\":" + texture_extras(m.reflection);
    char text[512];
    std::snprintf(text, sizeof(text),
                  ",\"flags\":%u,\"source\":%u,\"kind\":%u,\"blend\":%u,\"blend_second\":%u,\"frame_first\":%u,"
                  "\"frame_count\":%u,\"word1\":%u,\"word2\":%u,\"scroll_slots\":[%u,%u,%u,%u],"
                  "\"filter_upper\":[%u,%u],\"opacity_slot\":%u",
                  m.flags, m.source, m.kind, m.blend, m.blend_second, m.frame_first, m.frame_count, m.word1, m.word2,
                  m.scroll_slots[0], m.scroll_slots[1], m.scroll_slots[2], m.scroll_slots[3], m.filter_upper[0],
                  m.filter_upper[1], m.opacity_slot);
    out += text;
    out += ",\"color\":" + float_list(m.color, 4) + ",\"specular\":" + float_list(m.specular, 4) +
           ",\"specular_exponent\":" + json_float(m.specular_exponent) +
           ",\"alpha_scale\":" + json_float(m.alpha_scale) + ",\"blend_second_fix\":" + json_float(m.blend_second_fix) +
           ",\"window\":" + float_list(m.window, 4) + ",\"value1\":" + json_float(m.value1) +
           ",\"u_scale\":" + json_float(m.u_scale) + ",\"v_scale\":" + json_float(m.v_scale) +
           ",\"second_u_scale\":" + json_float(m.second_u_scale) +
           ",\"second_v_scale\":" + json_float(m.second_v_scale) + ",\"fade_start\":" + json_float(m.fade_start) +
           ",\"fade_range\":" + json_float(m.fade_range) + "}";
    return out;
}

std::string block_name(const ModelTwin &twin, uint32_t b) {
    char text[64];
    std::snprintf(text, sizeof(text), "%03u %.32s", b, twin.blocks[b].name);
    std::string name = text;
    while (!name.empty() && name.back() == ' ')
        name.pop_back();
    return name;
}

std::string material_name(uint32_t m) {
    char text[32];
    std::snprintf(text, sizeof(text), "material %02u", m);
    return text;
}

} // namespace

std::string gltf_uri(const std::string &path) {
    std::string out;
    for (unsigned char c : path) {
        if (c == '%' || c == '#' || c == '?' || c == ' ' || c == '|' || c == '"' || c == '<' || c == '>' ||
            c == '\\' || c == '^' || c == '`' || c == '{' || c == '}' || c < 0x20 || c >= 0x7F) {
            char text[4];
            std::snprintf(text, sizeof(text), "%%%02X", c);
            out += text;
        } else {
            out += static_cast<char>(c);
        }
    }
    return out;
}

bool invert_affine_matrix(const float in[16], float out[16]) {
    double m[16], inv[16];
    node_matrix(in, m);
    const bool ok = invert_affine_checked(m, inv);
    for (int i = 0; i < 16; i++)
        out[i] = static_cast<float>(inv[i]);
    return ok;
}

bool build_gltf_animation(const std::string &name, const std::vector<GltfJoint> &joints,
                          const std::vector<int32_t> &joint_indices, const std::vector<float> &times,
                          const std::vector<float> &global_poses, GltfAnimation &out) {
    out = GltfAnimation();
    const size_t frames = times.size();
    const size_t count = joint_indices.size();
    if (frames == 0 || count == 0 || global_poses.size() < frames * count * 16)
        return false;
    const size_t joint_count = joints.size();
    const std::vector<int32_t> parents = sanitize_parents(joints);
    /* Map joint index -> slot inside joint_indices (-1 when not driven by this pose array). */
    std::vector<int32_t> slot_of(joint_count, -1);
    for (size_t s = 0; s < count; s++) {
        const int32_t j = joint_indices[s];
        if (j >= 0 && static_cast<size_t>(j) < joint_count)
            slot_of[static_cast<size_t>(j)] = static_cast<int32_t>(s);
    }
    /* Rest global and local TRS per joint. */
    std::vector<double> rest_global(joint_count * 16);
    for (size_t j = 0; j < joint_count; j++)
        node_matrix(joints[j].matrix, &rest_global[j * 16]);
    std::vector<double> rest_t(joint_count * 3), rest_q(joint_count * 4), rest_s(joint_count * 3);
    for (size_t j = 0; j < joint_count; j++) {
        double local[16];
        if (parents[j] >= 0) {
            double inv_p[16];
            invert_affine(&rest_global[static_cast<size_t>(parents[j]) * 16], inv_p);
            multiply(inv_p, &rest_global[j * 16], local);
        } else {
            std::memcpy(local, &rest_global[j * 16], sizeof(local));
        }
        decompose_trs(local, &rest_t[j * 3], &rest_q[j * 4], &rest_s[j * 3]);
    }
    out.name = name;
    out.times = times;
    for (size_t s = 0; s < count; s++) {
        const int32_t j = joint_indices[s];
        if (j < 0 || static_cast<size_t>(j) >= joint_count)
            continue;
        const size_t ju = static_cast<size_t>(j);
        const int32_t p = parents[ju];
        const int32_t p_slot = p >= 0 ? slot_of[static_cast<size_t>(p)] : -1;
        std::vector<float> tr(frames * 3), rot(frames * 4), sc(frames * 3);
        double prev_q[4] = {rest_q[ju * 4], rest_q[ju * 4 + 1], rest_q[ju * 4 + 2], rest_q[ju * 4 + 3]};
        bool t_diff_rest = false, r_diff_rest = false, s_diff_rest = false;
        bool t_varies = false, r_varies = false, s_varies = false;
        for (size_t f = 0; f < frames; f++) {
            double g[16], local[16];
            node_matrix(&global_poses[(f * count + s) * 16], g);
            if (p >= 0) {
                double pg[16], inv_p[16];
                if (p_slot >= 0)
                    node_matrix(&global_poses[(f * count + static_cast<size_t>(p_slot)) * 16], pg);
                else
                    std::memcpy(pg, &rest_global[static_cast<size_t>(p) * 16], sizeof(pg));
                invert_affine(pg, inv_p);
                multiply(inv_p, g, local);
            } else {
                std::memcpy(local, g, sizeof(local));
            }
            double t[3], q[4], scv[3];
            decompose_trs(local, t, q, scv);
            /* Keep shortest quaternion path across consecutive frames (and from rest on frame 0). */
            const double dot = prev_q[0] * q[0] + prev_q[1] * q[1] + prev_q[2] * q[2] + prev_q[3] * q[3];
            if (dot < 0.0) {
                for (int k = 0; k < 4; k++)
                    q[k] = -q[k];
            }
            for (int k = 0; k < 4; k++)
                prev_q[k] = q[k];
            for (int k = 0; k < 3; k++) {
                tr[f * 3 + static_cast<size_t>(k)] = static_cast<float>(t[k]);
                sc[f * 3 + static_cast<size_t>(k)] = static_cast<float>(scv[k]);
                if (std::fabs(t[k] - rest_t[ju * 3 + static_cast<size_t>(k)]) > 1e-4)
                    t_diff_rest = true;
                if (std::fabs(scv[k] - rest_s[ju * 3 + static_cast<size_t>(k)]) > 1e-4)
                    s_diff_rest = true;
                if (f > 0) {
                    if (std::fabs(tr[f * 3 + static_cast<size_t>(k)] - tr[static_cast<size_t>(k)]) > 1e-4f)
                        t_varies = true;
                    if (std::fabs(sc[f * 3 + static_cast<size_t>(k)] - sc[static_cast<size_t>(k)]) > 1e-4f)
                        s_varies = true;
                }
            }
            for (int k = 0; k < 4; k++)
                rot[f * 4 + static_cast<size_t>(k)] = static_cast<float>(q[k]);
            const double rdot = std::fabs(q[0] * rest_q[ju * 4] + q[1] * rest_q[ju * 4 + 1] +
                                          q[2] * rest_q[ju * 4 + 2] + q[3] * rest_q[ju * 4 + 3]);
            if (1.0 - rdot > 1e-6)
                r_diff_rest = true;
            if (f > 0) {
                const double fdot = std::fabs(rot[f * 4] * rot[0] + rot[f * 4 + 1] * rot[1] + rot[f * 4 + 2] * rot[2] +
                                              rot[f * 4 + 3] * rot[3]);
                if (1.0 - fdot > 1e-6)
                    r_varies = true;
            }
        }
        if (!t_diff_rest && !r_diff_rest && !s_diff_rest)
            continue;
        GltfAnimationChannel ch;
        ch.joint = j;
        if (t_diff_rest) {
            if (!t_varies)
                tr.resize(3);
            ch.translation = std::move(tr);
        }
        if (r_diff_rest) {
            if (!r_varies)
                rot.resize(4);
            ch.rotation = std::move(rot);
        }
        if (s_diff_rest) {
            if (!s_varies)
                sc.resize(3);
            ch.scale = std::move(sc);
        }
        out.channels.push_back(std::move(ch));
    }
    return !out.channels.empty();
}

bool write_model_gltf(const ModelTwin &twin, const ModelGltfDescription &d, const std::string &bin_uri,
                      std::string &json, std::vector<uint8_t> &bin, std::string &error) {
    const uint32_t joint_count = static_cast<uint32_t>(d.joints.size());
    bool skinned = false;
    for (const ModelTwinBlock &block : twin.blocks)
        skinned |= block.joint_mode != 0 && (block.arrays & kModelTwinSkin) != 0;
    if (skinned && joint_count == 0) {
        error = "the model has skinned blocks and no joints";
        return false;
    }
    if (joint_count > 65536) {
        error = "the model has more than 65536 joints";
        return false;
    }
    const std::vector<int32_t> parents = sanitize_parents(d.joints);
    std::vector<std::vector<uint32_t>> joint_children(joint_count);
    for (uint32_t j = 0; j < joint_count; j++)
        if (parents[j] >= 0)
            joint_children[static_cast<size_t>(parents[j])].push_back(j);
    std::vector<bool> animated_joint(joint_count, false);
    for (const GltfAnimation &anim : d.animations)
        for (const GltfAnimationChannel &ch : anim.channels)
            if (ch.joint >= 0 && static_cast<uint32_t>(ch.joint) < joint_count)
                animated_joint[static_cast<size_t>(ch.joint)] = true;
    std::vector<double> global_rest(static_cast<size_t>(joint_count) * 16);
    for (uint32_t j = 0; j < joint_count; j++)
        node_matrix(d.joints[j].matrix, &global_rest[static_cast<size_t>(j) * 16]);

    BinWriter w;
    std::string nodes, meshes;
    int node_count = 1, mesh_count = 0;
    std::string children;
    for (uint32_t j = 0; j < joint_count; j++) {
        double local[16];
        if (parents[j] >= 0) {
            double inv_p[16];
            invert_affine(&global_rest[static_cast<size_t>(parents[j]) * 16], inv_p);
            multiply(inv_p, &global_rest[static_cast<size_t>(j) * 16], local);
        } else {
            std::memcpy(local, &global_rest[static_cast<size_t>(j) * 16], sizeof(local));
        }
        std::string node = ",{\"name\":" + json_quote(d.joints[j].name);
        double t[3], q[4], s[3];
        const bool clean_trs = decompose_trs(local, t, q, s);
        if (animated_joint[j] || clean_trs) {
            if (std::fabs(t[0]) > 1e-7 || std::fabs(t[1]) > 1e-7 || std::fabs(t[2]) > 1e-7) {
                float tf[3] = {static_cast<float>(t[0]), static_cast<float>(t[1]), static_cast<float>(t[2])};
                node += ",\"translation\":" + float_list(tf, 3);
            }
            if (1.0 - std::fabs(q[3]) > 1e-7 || std::fabs(q[0]) > 1e-7 || std::fabs(q[1]) > 1e-7 ||
                std::fabs(q[2]) > 1e-7) {
                float qf[4] = {static_cast<float>(q[0]), static_cast<float>(q[1]), static_cast<float>(q[2]),
                               static_cast<float>(q[3])};
                node += ",\"rotation\":" + float_list(qf, 4);
            }
            if (std::fabs(s[0] - 1.0) > 1e-6 || std::fabs(s[1] - 1.0) > 1e-6 || std::fabs(s[2] - 1.0) > 1e-6) {
                float sf[3] = {static_cast<float>(s[0]), static_cast<float>(s[1]), static_cast<float>(s[2])};
                node += ",\"scale\":" + float_list(sf, 3);
            }
        } else {
            float f[16];
            for (int k = 0; k < 16; k++)
                f[k] = static_cast<float>(local[k]);
            node += ",\"matrix\":" + float_list(f, 16);
        }
        if (!joint_children[j].empty()) {
            node += ",\"children\":[";
            for (size_t c = 0; c < joint_children[j].size(); c++)
                node += (c ? "," : "") + std::to_string(joint_children[j][c] + 1);
            node += "]";
        }
        node += "}";
        nodes += node;
        if (parents[j] < 0)
            children += (children.empty() ? "" : ",") + std::to_string(node_count);
        node_count++;
    }
    /* The materials that blocks drawing both sides use. */
    std::vector<bool> both_sides(twin.materials.size(), false);
    for (uint32_t b = 0; b < twin.blocks.size(); b++) {
        const ModelTwinBlock &block = twin.blocks[b];
        for (uint32_t r = 0; r < block.run_count; r++)
            if (block.sides != kSidesFront)
                both_sides[twin.runs[block.first_run + r].material] = true;
        const std::vector<Prim> prims = block_prims(twin, d, b);
        if (prims.empty())
            continue;
        std::string primitives;
        for (const Prim &p : prims) {
            std::string attributes = "\"POSITION\":" + std::to_string(w.floats(p.position, 3, "VEC3", true));
            attributes += ",\"TEXCOORD_0\":" + std::to_string(w.floats(p.uv, 2, "VEC2", false));
            if (!p.normal.empty())
                attributes += ",\"NORMAL\":" + std::to_string(w.floats(p.normal, 3, "VEC3", false));
            if (!p.color.empty())
                attributes += ",\"COLOR_0\":" + std::to_string(p.color_bytes ? w.bytes_of(p.color, 4, "VEC4", true)
                                                                             : w.floats(p.color, 4, "VEC4", false));
            if (!p.joints.empty()) {
                attributes +=
                    ",\"JOINTS_0\":" + std::to_string(joint_count <= 256 ? w.bytes_of(p.joints, 4, "VEC4", false)
                                                                         : w.shorts(p.joints, 4, "VEC4"));
                attributes += ",\"WEIGHTS_0\":" + std::to_string(w.floats(p.weights, 4, "VEC4", false));
            }
            if (!p.face.empty())
                attributes += ",\"_FACE_NORMAL\":" + std::to_string(w.floats(p.face, 3, "VEC3", false));
            if (!p.normal_index.empty())
                attributes += ",\"_NORMAL_INDEX\":" + std::to_string(w.bytes_of(p.normal_index, 1, "SCALAR", false));
            primitives += (primitives.empty() ? "" : ",") + std::string("{\"attributes\":{") + attributes +
                          "},\"indices\":" + std::to_string(w.indices(p.indices)) +
                          ",\"material\":" + std::to_string(p.material) + ",\"mode\":" + std::to_string(kTriangles) +
                          "}";
        }
        const std::string name = block_name(twin, b);
        meshes += (mesh_count ? "," : "") + std::string("{\"name\":") + json_quote(name) + ",\"primitives\":[" +
                  primitives + "],\"extras\":{\"zohar_block\":" + std::to_string(b) + "}}";
        const ModelTwinBlock &block_record = twin.blocks[b];
        std::string node = ",{\"name\":" + json_quote(name) + ",\"mesh\":" + std::to_string(mesh_count);
        if (block_record.joint_mode != 0 && (block_record.arrays & kModelTwinSkin)) {
            node += ",\"skin\":0";
        } else {
            double m[16];
            block_placement(twin, d, b, m);
            bool plain = true;
            for (int k = 0; k < 16; k++)
                plain &= m[k] == ((k % 5 == 0) ? 1.0 : 0.0);
            if (!plain) {
                float f[16];
                for (int k = 0; k < 16; k++)
                    f[k] = static_cast<float>(m[k]);
                node += ",\"matrix\":" + float_list(f, 16);
            }
        }
        char extras[160];
        std::snprintf(extras, sizeof(extras),
                      ",\"extras\":{\"zohar_block\":%u,\"part_id\":%d,\"flags\":%u,\"material_flags\":%u}}", b,
                      block_record.part_id, block_record.flags, block_record.material_flags);
        nodes += node + extras;
        children += (children.empty() ? "" : ",") + std::to_string(node_count++);
        mesh_count++;
    }
    std::string skins;
    if (skinned) {
        std::vector<double> inverse;
        std::string joints;
        for (uint32_t j = 0; j < joint_count; j++) {
            double inv[16];
            if (d.joints[j].has_inverse_bind) {
                node_matrix(d.joints[j].inverse_bind, inv);
            } else {
                invert_affine(&global_rest[static_cast<size_t>(j) * 16], inv);
            }
            inverse.insert(inverse.end(), inv, inv + 16);
            joints += (j ? "," : "") + std::to_string(j + 1);
        }
        skins = ",\"skins\":[{\"name\":\"skeleton\",\"inverseBindMatrices\":" + std::to_string(w.matrices(inverse)) +
                ",\"joints\":[" + joints + "]}]";
    }
    std::string animations;
    for (const GltfAnimation &anim : d.animations) {
        if (anim.times.empty() || anim.channels.empty())
            continue;
        int full_time_acc = -1;
        int single_time_acc = -1;
        auto time_accessor = [&](size_t count) -> int {
            if (count == 1 && anim.times.size() > 1) {
                if (single_time_acc < 0)
                    single_time_acc = w.floats({anim.times[0]}, 1, "SCALAR", true, 0);
                return single_time_acc;
            }
            if (full_time_acc < 0)
                full_time_acc = w.floats(anim.times, 1, "SCALAR", true, 0);
            return full_time_acc;
        };
        std::string channels, samplers;
        int sampler_count = 0;
        auto add_track = [&](uint32_t node_index, const char *path, const std::vector<float> &values, int components,
                             const char *type) {
            if (values.empty())
                return;
            const size_t count = values.size() / static_cast<size_t>(components);
            if (count != 1 && count != anim.times.size())
                return;
            const int in_acc = time_accessor(count);
            const int out_acc = w.floats(values, components, type, false, 0);
            samplers += (sampler_count ? "," : "") + std::string("{\"input\":") + std::to_string(in_acc) +
                        ",\"interpolation\":\"LINEAR\",\"output\":" + std::to_string(out_acc) + "}";
            channels += (sampler_count ? "," : "") + std::string("{\"sampler\":") + std::to_string(sampler_count) +
                        ",\"target\":{\"node\":" + std::to_string(node_index) + ",\"path\":\"" + path + "\"}}";
            sampler_count++;
        };
        for (const GltfAnimationChannel &ch : anim.channels) {
            if (ch.joint < 0 || static_cast<uint32_t>(ch.joint) >= joint_count)
                continue;
            const uint32_t node_index = static_cast<uint32_t>(ch.joint) + 1;
            add_track(node_index, "translation", ch.translation, 3, "VEC3");
            add_track(node_index, "rotation", ch.rotation, 4, "VEC4");
            add_track(node_index, "scale", ch.scale, 3, "VEC3");
        }
        if (sampler_count > 0) {
            animations += (animations.empty() ? "" : ",") + std::string("{\"name\":") + json_quote(anim.name) +
                          ",\"channels\":[" + channels + "],\"samplers\":[" + samplers + "]}";
        }
    }

    /* Materials, their pictures and the samplers of their windows. */
    std::string materials, images, textures, samplers;
    std::map<std::string, int> image_index;
    std::map<std::pair<int, std::pair<int, int>>, int> sampler_index;
    std::map<std::pair<int, int>, int> texture_index;
    for (uint32_t m = 0; m < twin.materials.size(); m++) {
        const ModelTwinMaterial &material = twin.materials[m];
        float color[4];
        for (int k = 0; k < 3; k++)
            color[k] = std::min(1.0f, std::max(0.0f, material.color[k]));
        color[3] = 1.0f;
        std::string pbr = "\"baseColorFactor\":" + float_list(color, 4) + ",\"metallicFactor\":0,\"roughnessFactor\":1";
        const std::string uri = m * 2 < d.images.size() ? d.images[m * 2] : std::string();
        if (!uri.empty()) {
            auto found = image_index.find(uri);
            if (found == image_index.end()) {
                found = image_index.emplace(uri, static_cast<int>(image_index.size())).first;
                images += (found->second ? "," : "") + std::string("{\"uri\":") + json_quote(uri) + "}";
            }
            const ModelTwinTexture &t = material.texture;
            const int filter = ((t.filter >> 5) & 1) ? kLinear : kNearest;
            const int wrap_s = (t.wrap_s == 1 || t.wrap_s == 2) ? kClampToEdge : kRepeat;
            const int wrap_t = (t.wrap_t == 1 || t.wrap_t == 2) ? kClampToEdge : kRepeat;
            const auto sampler_key = std::make_pair(filter, std::make_pair(wrap_s, wrap_t));
            auto sampler = sampler_index.find(sampler_key);
            if (sampler == sampler_index.end()) {
                sampler = sampler_index.emplace(sampler_key, static_cast<int>(sampler_index.size())).first;
                samplers += (sampler->second ? "," : "") + std::string("{\"magFilter\":") + std::to_string(filter) +
                            ",\"minFilter\":" + std::to_string(filter) + ",\"wrapS\":" + std::to_string(wrap_s) +
                            ",\"wrapT\":" + std::to_string(wrap_t) + "}";
            }
            const auto texture_key = std::make_pair(found->second, sampler->second);
            auto texture = texture_index.find(texture_key);
            if (texture == texture_index.end()) {
                texture = texture_index.emplace(texture_key, static_cast<int>(texture_index.size())).first;
                textures += (texture->second ? "," : "") + std::string("{\"source\":") + std::to_string(found->second) +
                            ",\"sampler\":" + std::to_string(sampler->second) + "}";
            }
            pbr += ",\"baseColorTexture\":{\"index\":" + std::to_string(texture->second) + "}";
        }
        std::string reflection = m * 2 + 1 < d.images.size() ? d.images[m * 2 + 1] : std::string();
        std::string alpha = material.texture.mode != 0 && material.texture.alpha_from_texture
                                ? ",\"alphaMode\":\"MASK\",\"alphaCutoff\":0.25"
                                : "";
        materials += (m ? "," : "") + std::string("{\"name\":\"") + material_name(m) + "\",\"pbrMetallicRoughness\":{" +
                     pbr + "}" + alpha + (both_sides[m] ? ",\"doubleSided\":true" : "") +
                     ",\"extras\":{\"zohar_material\":" + material_extras(material, m) +
                     (reflection.empty() ? std::string() : ",\"zohar_reflection_image\":" + json_quote(reflection)) +
                     "}}";
    }

    char asset[600];
    std::snprintf(asset, sizeof(asset),
                  "\"asset\":{\"version\":\"2.0\",\"generator\":\"Project Zohar model forms\",\"extras\":{\"zohar\":{"
                  "\"format\":%u,\"game\":%s,\"path\":%s,\"offset\":%u,\"name\":%s,\"blocks\":%zu,\"materials\":%zu,"
                  "\"joints\":%u}}}",
                  kModelGltfFormat, json_quote(d.game).c_str(), json_quote(d.path).c_str(), d.offset,
                  json_quote(std::string(twin.name, strnlen(twin.name, 32))).c_str(), twin.blocks.size(),
                  twin.materials.size(), joint_count);
    std::string model_name = std::string(twin.name, strnlen(twin.name, 32));
    json = "{" + std::string(asset) + ",\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"name\":" +
           json_quote(model_name.empty() ? std::string("model") : model_name) + ",\"children\":[" + children + "]}" +
           nodes + "]";
    if (mesh_count)
        json += ",\"meshes\":[" + meshes + "]";
    json += skins;
    if (!animations.empty())
        json += ",\"animations\":[" + animations + "]";
    if (!twin.materials.empty())
        json += ",\"materials\":[" + materials + "]";
    if (!images.empty())
        json += ",\"images\":[" + images + "],\"samplers\":[" + samplers + "],\"textures\":[" + textures + "]";
    if (w.accessor_count)
        json += ",\"accessors\":[" + w.accessors + "],\"bufferViews\":[" + w.views + "]";
    bin = std::move(w.bytes);
    bin.resize((bin.size() + 3) / 4 * 4, 0);
    if (!bin.empty())
        json += ",\"buffers\":[{\"uri\":" + json_quote(gltf_uri(bin_uri)) +
                ",\"byteLength\":" + std::to_string(bin.size()) + "}]";
    json += "}\n";
    return true;
}

/* ---- Reading ---- */

namespace {

struct Document {
    JsonValue root;
    std::vector<std::vector<uint8_t>> buffers;
};

uint32_t get_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}

std::string unescape_uri(const std::string &uri) {
    std::string out;
    for (size_t i = 0; i < uri.size(); i++) {
        if (uri[i] == '%' && i + 2 < uri.size() && std::isxdigit(static_cast<unsigned char>(uri[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(uri[i + 2]))) {
            out += static_cast<char>(std::stoi(uri.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            out += uri[i];
        }
    }
    return out;
}

bool base64(const std::string &text, std::vector<uint8_t> &out) {
    out.clear();
    uint32_t value = 0;
    int bits = 0;
    for (char c : text) {
        int v;
        if (c >= 'A' && c <= 'Z')
            v = c - 'A';
        else if (c >= 'a' && c <= 'z')
            v = c - 'a' + 26;
        else if (c >= '0' && c <= '9')
            v = c - '0' + 52;
        else if (c == '+')
            v = 62;
        else if (c == '/')
            v = 63;
        else if (c == '=' || c == '\n' || c == '\r')
            continue;
        else
            return false;
        value = value << 6 | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>(value >> bits));
        }
    }
    return true;
}

bool load(const uint8_t *data, size_t size, const GltfResource &resource, Document &doc, std::string &error) {
    const uint8_t *json = data;
    size_t json_size = size;
    std::vector<uint8_t> glb_bin;
    bool glb = size >= 12 && get_u32(data) == kGlbMagic;
    if (glb) {
        if (get_u32(data + 4) != 2 || get_u32(data + 8) > size) {
            error = "the .glb file is damaged";
            return false;
        }
        json = nullptr;
        for (size_t at = 12; at + 8 <= size;) {
            const uint32_t length = get_u32(data + at), type = get_u32(data + at + 4);
            if (length > size - at - 8) {
                error = "a chunk of the .glb file lies outside it";
                return false;
            }
            if (type == kGlbJson && !json) {
                json = data + at + 8;
                json_size = length;
            } else if (type == kGlbBin && glb_bin.empty()) {
                glb_bin.assign(data + at + 8, data + at + 8 + length);
            }
            at += 8 + (length + 3) / 4 * 4;
        }
        if (!json) {
            error = "the .glb file has no JSON chunk";
            return false;
        }
    }
    if (!json_parse(reinterpret_cast<const char *>(json), json_size, doc.root, error))
        return false;
    if (!doc.root.is_object()) {
        error = "the file is no glTF: its JSON is no object";
        return false;
    }
    const JsonValue *version = doc.root.get("asset") ? doc.root.get("asset")->get("version") : nullptr;
    if (!version || !version->is_string() || version->text.compare(0, 1, "2") != 0) {
        error = "the file is no glTF 2.0: asset.version is not 2.x";
        return false;
    }
    if (const JsonValue *buffers = doc.root.get("buffers")) {
        for (size_t i = 0; i < buffers->size(); i++) {
            const JsonValue &b = buffers->items[i];
            std::vector<uint8_t> bytes;
            const std::string uri = b.string_of("uri");
            if (uri.empty()) {
                if (!glb || i != 0) {
                    error = "buffer " + std::to_string(i) + " has no data";
                    return false;
                }
                bytes = glb_bin;
            } else if (uri.compare(0, 5, "data:") == 0) {
                const size_t comma = uri.find(',');
                if (comma == std::string::npos || uri.find(";base64") > comma ||
                    !base64(uri.substr(comma + 1), bytes)) {
                    error = "buffer " + std::to_string(i) + " has a data URI that is not base64";
                    return false;
                }
            } else if (!resource || !resource(unescape_uri(uri), bytes)) {
                error = "the buffer file " + unescape_uri(uri) + " is missing";
                return false;
            }
            const double length = b.number_of("byteLength", 0);
            if (length > static_cast<double>(bytes.size())) {
                error = "buffer " + std::to_string(i) + " is shorter than its byteLength";
                return false;
            }
            doc.buffers.push_back(std::move(bytes));
        }
    }
    return true;
}

int component_size(int type) {
    switch (type) {
    case kByte:
    case kUnsignedByte: return 1;
    case kShort:
    case kUnsignedShort: return 2;
    case kUnsignedInt:
    case kFloat: return 4;
    default: return 0;
    }
}

int type_components(const std::string &type) {
    return type == "SCALAR" ? 1
           : type == "VEC2" ? 2
           : type == "VEC3" ? 3
           : type == "VEC4" ? 4
           : type == "MAT4" ? 16
                            : 0;
}

/* The values of an accessor as floats (normalized integers scaled to 0..1 or -1..1), components
 * per element. */
bool read_accessor(const Document &doc, double index, std::vector<float> &out, int &components, std::string &error) {
    out.clear();
    const JsonValue *list = doc.root.get("accessors");
    const JsonValue *a = list ? list->at(static_cast<size_t>(index)) : nullptr;
    if (!a || index < 0) {
        error = "an attribute names no accessor";
        return false;
    }
    if (a->get("sparse")) {
        error = "sparse accessors are not read";
        return false;
    }
    const int type = static_cast<int>(a->number_of("componentType", 0));
    components = type_components(a->string_of("type"));
    const int bytes = component_size(type);
    const size_t count = static_cast<size_t>(a->number_of("count", 0));
    const bool normalized = a->get("normalized") && a->get("normalized")->boolean;
    if (!components || !bytes) {
        error = "an accessor has an unknown type";
        return false;
    }
    out.assign(count * static_cast<size_t>(components), 0.0f);
    const JsonValue *view_index = a->get("bufferView");
    if (!view_index)
        return true; /* all zeros */
    const JsonValue *views = doc.root.get("bufferViews");
    const JsonValue *view = views ? views->at(static_cast<size_t>(view_index->number_or(-1))) : nullptr;
    if (!view) {
        error = "an accessor names no buffer view";
        return false;
    }
    const size_t buffer = static_cast<size_t>(view->number_of("buffer", -1));
    if (buffer >= doc.buffers.size()) {
        error = "a buffer view names no buffer";
        return false;
    }
    const std::vector<uint8_t> &data = doc.buffers[buffer];
    const size_t element = static_cast<size_t>(bytes * components);
    const size_t stride =
        view->number_of("byteStride", 0) > 0 ? static_cast<size_t>(view->number_of("byteStride", 0)) : element;
    const size_t start = static_cast<size_t>(view->number_of("byteOffset", 0) + a->number_of("byteOffset", 0));
    const size_t view_end = static_cast<size_t>(view->number_of("byteOffset", 0) + view->number_of("byteLength", 0));
    if (count && (start + (count - 1) * stride + element > view_end || view_end > data.size())) {
        error = "an accessor reaches past its buffer";
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        const uint8_t *p = data.data() + start + i * stride;
        for (int c = 0; c < components; c++) {
            const uint8_t *q = p + c * bytes;
            float v = 0.0f;
            switch (type) {
            case kFloat: std::memcpy(&v, q, 4); break;
            case kUnsignedByte: v = normalized ? q[0] / 255.0f : static_cast<float>(q[0]); break;
            case kByte: {
                const float s = static_cast<float>(static_cast<int8_t>(q[0]));
                v = normalized ? std::max(s / 127.0f, -1.0f) : s;
                break;
            }
            case kUnsignedShort: {
                const uint16_t u = static_cast<uint16_t>(q[0] | q[1] << 8);
                v = normalized ? u / 65535.0f : static_cast<float>(u);
                break;
            }
            case kShort: {
                const float s = static_cast<float>(static_cast<int16_t>(q[0] | q[1] << 8));
                v = normalized ? std::max(s / 32767.0f, -1.0f) : s;
                break;
            }
            case kUnsignedInt: v = static_cast<float>(get_u32(q)); break;
            default: break;
            }
            out[i * static_cast<size_t>(components) + static_cast<size_t>(c)] = v;
        }
    }
    return true;
}

bool read_indices(const Document &doc, double index, std::vector<uint32_t> &out, std::string &error) {
    out.clear();
    const JsonValue *list = doc.root.get("accessors");
    const JsonValue *a = list ? list->at(static_cast<size_t>(index)) : nullptr;
    if (!a) {
        error = "a primitive names no index accessor";
        return false;
    }
    const int type = static_cast<int>(a->number_of("componentType", 0));
    if (type == kUnsignedInt) {
        /* Read whole: a float cannot hold every 32-bit index. */
        const JsonValue *views = doc.root.get("bufferViews");
        const JsonValue *view = views ? views->at(static_cast<size_t>(a->number_of("bufferView", -1))) : nullptr;
        const size_t count = static_cast<size_t>(a->number_of("count", 0));
        if (!view || static_cast<size_t>(view->number_of("buffer", -1)) >= doc.buffers.size()) {
            error = "an index accessor names no buffer";
            return false;
        }
        const std::vector<uint8_t> &data = doc.buffers[static_cast<size_t>(view->number_of("buffer", 0))];
        const size_t stride =
            view->number_of("byteStride", 0) > 0 ? static_cast<size_t>(view->number_of("byteStride", 0)) : 4;
        const size_t start = static_cast<size_t>(view->number_of("byteOffset", 0) + a->number_of("byteOffset", 0));
        if (count && start + (count - 1) * stride + 4 > data.size()) {
            error = "an index accessor reaches past its buffer";
            return false;
        }
        for (size_t i = 0; i < count; i++)
            out.push_back(get_u32(data.data() + start + i * stride));
        return true;
    }
    std::vector<float> values;
    int components = 0;
    if (!read_accessor(doc, index, values, components, error))
        return false;
    for (float v : values)
        out.push_back(static_cast<uint32_t>(v));
    return true;
}

/* A node's own matrix: its matrix, or its translation, rotation and scale. */
void local_matrix(const JsonValue &node, double out[16]) {
    identity(out);
    if (const JsonValue *m = node.get("matrix")) {
        if (m->size() == 16)
            for (size_t i = 0; i < 16; i++)
                out[i] = static_cast<double>(static_cast<float>(m->items[i].number_or(0)));
        return;
    }
    double t[3] = {0, 0, 0}, q[4] = {0, 0, 0, 1}, s[3] = {1, 1, 1};
    if (const JsonValue *v = node.get("translation"))
        for (size_t i = 0; i < 3 && i < v->size(); i++)
            t[i] = v->items[i].number_or(0);
    if (const JsonValue *v = node.get("rotation"))
        for (size_t i = 0; i < 4 && i < v->size(); i++)
            q[i] = v->items[i].number_or(0);
    if (const JsonValue *v = node.get("scale"))
        for (size_t i = 0; i < 3 && i < v->size(); i++)
            s[i] = v->items[i].number_or(1);
    const double x = q[0], y = q[1], z = q[2], w = q[3];
    const double r[9] = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w),     2 * (x * z - y * w),
                         2 * (x * y - z * w),     1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
                         2 * (x * z + y * w),     2 * (y * z - x * w),     1 - 2 * (x * x + y * y)};
    for (int c = 0; c < 3; c++)
        for (int row = 0; row < 3; row++)
            out[c * 4 + row] = r[c * 3 + row] * s[c];
    out[12] = t[0];
    out[13] = t[1];
    out[14] = t[2];
}

/* The number at the start of a name ("012 body"), -1 for none. */
long leading_number(const std::string &name) {
    size_t n = 0;
    while (n < name.size() && std::isdigit(static_cast<unsigned char>(name[n])))
        n++;
    if (n == 0 || n > 6)
        return -1;
    return std::stol(name.substr(0, n));
}

/* A name without the ".001" a tool adds to tell copies apart. */
std::string base_name(const std::string &name) {
    size_t dot = name.rfind('.');
    if (dot != std::string::npos && dot + 4 == name.size() && std::isdigit(static_cast<unsigned char>(name[dot + 1])) &&
        std::isdigit(static_cast<unsigned char>(name[dot + 2])) &&
        std::isdigit(static_cast<unsigned char>(name[dot + 3])))
        return name.substr(0, dot);
    return name;
}

/* The arrays of one block, run first vertices counted from the block's first vertex. */
struct BlockData {
    std::vector<ModelTwinRun> runs;
    uint32_t vertices = 0;
    std::vector<float> positions, tex_t, normals, colors_float, face_normals, joint_weights, morph;
    std::vector<uint8_t> colors_byte, normal_indices, joint_indices;
};

BlockData extract_block(const ModelTwin &t, uint32_t b) {
    const ModelTwinBlock &block = t.blocks[b];
    BlockData d;
    d.vertices = block.vertex_count;
    for (uint32_t r = 0; r < block.run_count; r++) {
        ModelTwinRun run = t.runs[block.first_run + r];
        run.first_vertex -= block.first_vertex;
        d.runs.push_back(run);
    }
    const uint64_t n = block.vertex_count;
    d.positions.assign(t.positions.begin() + static_cast<std::ptrdiff_t>(block.first_vertex) * 4,
                       t.positions.begin() + static_cast<std::ptrdiff_t>(block.first_vertex + n) * 4);
    d.tex_t.assign(t.tex_t.begin() + static_cast<std::ptrdiff_t>(block.first_vertex),
                   t.tex_t.begin() + static_cast<std::ptrdiff_t>(block.first_vertex + n));
    auto slice = [&](auto &to, const auto &from, int k, uint64_t per) {
        if (!(block.arrays & kModelTwinFirstBit[k]) || block.first[k] == kModelTwinNone)
            return;
        const uint64_t at = static_cast<uint64_t>(block.first[k]) * per;
        to.assign(from.begin() + static_cast<std::ptrdiff_t>(at),
                  from.begin() + static_cast<std::ptrdiff_t>(at + n * per));
    };
    slice(d.normals, t.normals, 0, 3);
    slice(d.colors_float, t.colors_float, 1, 4);
    slice(d.colors_byte, t.colors_byte, 2, 4);
    slice(d.normal_indices, t.normal_indices, 3, 1);
    slice(d.face_normals, t.face_normals, 4, 3);
    slice(d.joint_indices, t.joint_indices, 5, 4);
    slice(d.joint_weights, t.joint_weights, 6, 4);
    slice(d.morph, t.morph, 7, static_cast<uint64_t>(block.morph_quadwords) * 4);
    return d;
}

/* The twin with the blocks' arrays of data in place of the original's, everything else kept. */
ModelTwin compose(const ModelTwin &original, const std::vector<BlockData> &data) {
    ModelTwin t = original;
    t.runs.clear();
    t.positions.clear();
    t.tex_t.clear();
    t.normals.clear();
    t.colors_float.clear();
    t.colors_byte.clear();
    t.normal_indices.clear();
    t.face_normals.clear();
    t.joint_indices.clear();
    t.joint_weights.clear();
    t.morph.clear();
    for (size_t b = 0; b < t.blocks.size(); b++) {
        ModelTwinBlock &block = t.blocks[b];
        const BlockData &d = data[b];
        block.first_run = static_cast<uint32_t>(t.runs.size());
        block.run_count = static_cast<uint32_t>(d.runs.size());
        block.first_vertex = t.vertex_count();
        block.vertex_count = d.vertices;
        for (ModelTwinRun run : d.runs) {
            run.first_vertex += block.first_vertex;
            t.runs.push_back(run);
        }
        const uint32_t sizes[8] = {
            static_cast<uint32_t>(t.normals.size() / 3),       static_cast<uint32_t>(t.colors_float.size() / 4),
            static_cast<uint32_t>(t.colors_byte.size() / 4),   static_cast<uint32_t>(t.normal_indices.size()),
            static_cast<uint32_t>(t.face_normals.size() / 3),  static_cast<uint32_t>(t.joint_indices.size() / 4),
            static_cast<uint32_t>(t.joint_weights.size() / 4), static_cast<uint32_t>(t.morph.size() / 4),
        };
        for (int k = 0; k < 8; k++)
            block.first[k] = (block.arrays & kModelTwinFirstBit[k]) && original.blocks[b].first[k] != kModelTwinNone
                                 ? sizes[k]
                                 : kModelTwinNone;
        t.positions.insert(t.positions.end(), d.positions.begin(), d.positions.end());
        t.tex_t.insert(t.tex_t.end(), d.tex_t.begin(), d.tex_t.end());
        t.normals.insert(t.normals.end(), d.normals.begin(), d.normals.end());
        t.colors_float.insert(t.colors_float.end(), d.colors_float.begin(), d.colors_float.end());
        t.colors_byte.insert(t.colors_byte.end(), d.colors_byte.begin(), d.colors_byte.end());
        t.normal_indices.insert(t.normal_indices.end(), d.normal_indices.begin(), d.normal_indices.end());
        t.face_normals.insert(t.face_normals.end(), d.face_normals.begin(), d.face_normals.end());
        t.joint_indices.insert(t.joint_indices.end(), d.joint_indices.begin(), d.joint_indices.end());
        t.joint_weights.insert(t.joint_weights.end(), d.joint_weights.begin(), d.joint_weights.end());
        t.morph.insert(t.morph.end(), d.morph.begin(), d.morph.end());
    }
    return t;
}

/* Greedy triangle strips: a triangle continues the strip when its first two corners, in some
 * rotation, are the strip's last two in the order the strip's winding asks for. */
std::vector<std::vector<uint32_t>> make_strips(const std::vector<uint32_t> &indices) {
    std::vector<std::vector<uint32_t>> strips;
    for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        const uint32_t t[3] = {indices[i], indices[i + 1], indices[i + 2]};
        if (t[0] == t[1] || t[1] == t[2] || t[0] == t[2])
            continue;
        bool joined = false;
        if (!strips.empty() && strips.back().size() < kModelGltfMaxStrip) {
            std::vector<uint32_t> &s = strips.back();
            const size_t l = s.size();
            const uint32_t first = (l & 1) ? s[l - 1] : s[l - 2], second = (l & 1) ? s[l - 2] : s[l - 1];
            for (int r = 0; r < 3 && !joined; r++) {
                if (t[r] == first && t[(r + 1) % 3] == second) {
                    s.push_back(t[(r + 2) % 3]);
                    joined = true;
                }
            }
        }
        if (!joined)
            strips.push_back({t[0], t[1], t[2]});
    }
    return strips;
}

void transform_point(const double m[16], const float *in, float *out) {
    for (int r = 0; r < 3; r++)
        out[r] = static_cast<float>(m[r] * in[0] + m[4 + r] * in[1] + m[8 + r] * in[2] + m[12 + r]);
}

void transform_normal(const double m[16], const float *in, float *out) {
    /* By the inverse transpose of the upper 3 x 3. */
    double inv[16];
    invert_affine(m, inv);
    float n[3];
    for (int r = 0; r < 3; r++)
        n[r] = static_cast<float>(inv[r * 4] * in[0] + inv[r * 4 + 1] * in[1] + inv[r * 4 + 2] * in[2]);
    unit_vector(n, out);
}

bool same_matrix(const double a[16], const double b[16]) {
    for (int i = 0; i < 16; i++)
        if (static_cast<float>(a[i]) != static_cast<float>(b[i]))
            return false;
    return true;
}

bool near_matrix(const double a[16], const double b[16]) {
    for (int i = 0; i < 16; i++)
        if (std::fabs(a[i] - b[i]) > 1e-4 * std::max(1.0, std::fabs(b[i])))
            return false;
    return true;
}

/* The face normal convention of a block: the sign of the stored face normals against the cross
 * product of the strips' edges with their winding (-1 in the retail files of both games). */
float face_sign(const ModelTwin &t, uint32_t b) {
    const ModelTwinBlock &block = t.blocks[b];
    double sum = 0.0;
    if (block.arrays & kModelTwinFaceNormals) {
        for (uint32_t r = 0; r < block.run_count; r++) {
            const ModelTwinRun &run = t.runs[block.first_run + r];
            for (uint32_t i = 2; i < run.vertex_count; i++) {
                uint32_t a = run.first_vertex + i - 2, c = run.first_vertex + i - 1;
                const uint32_t e = run.first_vertex + i;
                if (i & 1)
                    std::swap(a, c);
                const float *p = t.positions.data();
                double u[3], v[3];
                for (int k = 0; k < 3; k++) {
                    u[k] = p[c * 4 + k] - p[a * 4 + k];
                    v[k] = p[e * 4 + k] - p[a * 4 + k];
                }
                const double n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
                const float *f = &t.face_normals[(static_cast<size_t>(block.first[4]) + e - block.first_vertex) * 3];
                sum += (n[0] * f[0] + n[1] * f[1]) + n[2] * f[2] > 0 ? 1 : -1;
            }
        }
    }
    return sum > 0 ? 1.0f : -1.0f;
}

const char *field_names[] = {"mode",
                             "image",
                             "base_block",
                             "buffer_width",
                             "pixel_format",
                             "palette_block",
                             "log2_width",
                             "log2_height",
                             "wrap_s",
                             "wrap_t",
                             "min_u",
                             "max_u",
                             "min_v",
                             "max_v",
                             "x",
                             "y",
                             "width",
                             "height",
                             "filter",
                             "alpha_from_texture",
                             "function",
                             "palette_format",
                             "palette_storage",
                             "palette_offset",
                             "palette_load",
                             "status"};

void texture_fields(ModelTwinTexture &t, uint32_t *out[26]) {
    uint32_t *f[26] = {&t.mode,
                       &t.image,
                       &t.base_block,
                       &t.buffer_width,
                       &t.pixel_format,
                       &t.palette_block,
                       &t.log2_width,
                       &t.log2_height,
                       &t.wrap_s,
                       &t.wrap_t,
                       &t.min_u,
                       &t.max_u,
                       &t.min_v,
                       &t.max_v,
                       &t.x,
                       &t.y,
                       &t.width,
                       &t.height,
                       &t.filter,
                       &t.alpha_from_texture,
                       &t.function,
                       &t.palette_format,
                       &t.palette_storage,
                       &t.palette_offset,
                       &t.palette_load,
                       &t.status};
    std::memcpy(out, f, sizeof(f));
}

void read_texture(const JsonValue *v, ModelTwinTexture &t) {
    if (!v || !v->is_object())
        return;
    uint32_t *fields[26];
    texture_fields(t, fields);
    for (int i = 0; i < 26; i++)
        *fields[i] = static_cast<uint32_t>(v->number_of(field_names[i], *fields[i]));
}

void read_floats(const JsonValue *v, float *out, size_t count) {
    if (!v || !v->is_array())
        return;
    for (size_t i = 0; i < count && i < v->size(); i++) {
        const float value = static_cast<float>(v->items[i].number_or(out[i]));
        if (std::isfinite(out[i]) || value != 0.0f)
            out[i] = value;
    }
}

/* A material from its extras, starting from the original's values. */
ModelTwinMaterial read_material(const JsonValue &e, const ModelTwinMaterial &original) {
    ModelTwinMaterial m = original;
    read_texture(e.get("texture"), m.texture);
    read_texture(e.get("reflection"), m.reflection);
    auto u32 = [&](const char *name, uint32_t &field) { field = static_cast<uint32_t>(e.number_of(name, field)); };
    /* JSON holds no value that is not finite: the export writes 0 for one, which keeps the original's. */
    auto f32 = [&](const char *name, float &field) {
        const float v = static_cast<float>(e.number_of(name, field));
        if (std::isfinite(field) || v != 0.0f)
            field = v;
    };
    u32("flags", m.flags);
    u32("source", m.source);
    u32("kind", m.kind);
    u32("blend", m.blend);
    u32("blend_second", m.blend_second);
    u32("frame_first", m.frame_first);
    u32("frame_count", m.frame_count);
    u32("word1", m.word1);
    u32("word2", m.word2);
    if (const JsonValue *v = e.get("scroll_slots"))
        for (size_t i = 0; i < 4 && i < v->size(); i++)
            m.scroll_slots[i] = static_cast<uint8_t>(v->items[i].number_or(m.scroll_slots[i]));
    if (const JsonValue *v = e.get("filter_upper"))
        for (size_t i = 0; i < 2 && i < v->size(); i++)
            m.filter_upper[i] = static_cast<uint32_t>(v->items[i].number_or(m.filter_upper[i]));
    m.opacity_slot = static_cast<uint8_t>(e.number_of("opacity_slot", m.opacity_slot));
    read_floats(e.get("color"), m.color, 4);
    read_floats(e.get("specular"), m.specular, 4);
    f32("specular_exponent", m.specular_exponent);
    f32("alpha_scale", m.alpha_scale);
    f32("blend_second_fix", m.blend_second_fix);
    read_floats(e.get("window"), m.window, 4);
    f32("value1", m.value1);
    f32("u_scale", m.u_scale);
    f32("v_scale", m.v_scale);
    f32("second_u_scale", m.second_u_scale);
    f32("second_v_scale", m.second_v_scale);
    f32("fade_start", m.fade_start);
    f32("fade_range", m.fade_range);
    return m;
}

} // namespace

bool read_model_gltf(const ModelTwin &original, const ModelGltfDescription &d, const uint8_t *bytes, size_t size,
                     const GltfResource &resource, ModelGltfImport &out, std::string &error, bool rebuild_all) {
    out = ModelGltfImport();
    Document doc;
    if (!load(bytes, size, resource, doc, error))
        return false;
    const JsonValue &root = doc.root;
    static const JsonValue none;
    const JsonValue &nodes = root.get("nodes") ? *root.get("nodes") : none;
    const JsonValue &meshes = root.get("meshes") ? *root.get("meshes") : none;
    const JsonValue &materials = root.get("materials") ? *root.get("materials") : none;

    /* The world matrix of every node. */
    const size_t node_count = nodes.size();
    std::vector<int64_t> parent(node_count, -1);
    for (size_t i = 0; i < node_count; i++)
        if (const JsonValue *children = nodes.items[i].get("children"))
            for (const JsonValue &c : children->items) {
                const double k = c.number_or(-1);
                if (k >= 0 && static_cast<size_t>(k) < node_count)
                    parent[static_cast<size_t>(k)] = static_cast<int64_t>(i);
            }
    std::vector<std::vector<double>> world(node_count);
    std::function<const double *(size_t, int)> world_of = [&](size_t i, int depth) -> const double * {
        if (world[i].empty()) {
            double local[16], m[16];
            local_matrix(nodes.items[i], local);
            if (parent[i] >= 0 && depth < 256)
                multiply(world_of(static_cast<size_t>(parent[i]), depth + 1), local, m);
            else
                std::memcpy(m, local, sizeof(m));
            world[i].assign(m, m + 16);
        }
        return world[i].data();
    };

    /* The joints: each joint of a skin is a joint of the model by its name. */
    std::map<std::string, int32_t> joint_by_name;
    for (size_t j = 0; j < d.joints.size(); j++)
        joint_by_name[d.joints[j].name] = static_cast<int32_t>(j);
    std::vector<std::vector<int32_t>> skin_joints;
    if (const JsonValue *skins = root.get("skins")) {
        for (const JsonValue &skin : skins->items) {
            std::vector<int32_t> map;
            if (const JsonValue *joints = skin.get("joints"))
                for (const JsonValue &j : joints->items) {
                    const double n = j.number_or(-1);
                    const std::string name = n >= 0 && static_cast<size_t>(n) < node_count
                                                 ? base_name(nodes.items[static_cast<size_t>(n)].string_of("name"))
                                                 : std::string();
                    auto found = joint_by_name.find(name);
                    if (found == joint_by_name.end()) {
                        error = "the skeleton has a joint '" + name +
                                "' that the model does not have: the game's animations drive the joints of the file, "
                                "in their order, so joints cannot be added or renamed";
                        return false;
                    }
                    map.push_back(found->second);
                }
            skin_joints.push_back(std::move(map));
        }
    }

    /* The materials: a material of the file is a material of the twin by its extras or its name. */
    std::vector<int64_t> material_of(materials.size(), -1);
    out.twin = original;
    for (size_t i = 0; i < materials.size(); i++) {
        const JsonValue &m = materials.items[i];
        const JsonValue *extras = m.get("extras") ? m.get("extras")->get("zohar_material") : nullptr;
        double index = extras ? extras->number_of("index", -1) : -1;
        if (index < 0) {
            const std::string name = base_name(m.string_of("name"));
            if (name.compare(0, 9, "material ") == 0)
                index = static_cast<double>(leading_number(name.substr(9)));
        }
        if (index < 0 || static_cast<size_t>(index) >= original.materials.size())
            continue;
        material_of[i] = static_cast<int64_t>(index);
        if (!extras)
            continue;
        const size_t k = static_cast<size_t>(index);
        ModelTwinMaterial edited = read_material(*extras, original.materials[k]);
        /* Only the colour values are the modder's: the windows name texture memory of the paired set, and
         * the rest selects the vertex programs. */
        ModelTwinMaterial fixed = edited;
        std::memcpy(fixed.color, original.materials[k].color, sizeof(fixed.color));
        std::memcpy(fixed.specular, original.materials[k].specular, sizeof(fixed.specular));
        fixed.specular_exponent = original.materials[k].specular_exponent;
        fixed.alpha_scale = original.materials[k].alpha_scale;
        if (model_twin_material_key(fixed, original.version) !=
            model_twin_material_key(original.materials[k], original.version)) {
            error = material_name(static_cast<uint32_t>(k)) +
                    ": a value other than color, specular, specular_exponent and alpha_scale changed in its extras; "
                    "the texture windows and the program values are the game's (change a picture by its PNG)";
            return false;
        }
        if (model_twin_material_key(edited, original.version) !=
            model_twin_material_key(original.materials[k], original.version)) {
            out.twin.materials[k] = edited;
            out.materials_changed = true;
        }
    }

    /* The primitives of each block. */
    struct Piece {
        Prim prim;
        std::vector<double> world;
        bool skinned = false;
    };
    std::vector<std::vector<Piece>> pieces(original.blocks.size());
    std::vector<bool> named(original.blocks.size(), false);
    for (size_t i = 0; i < node_count; i++) {
        const JsonValue &node = nodes.items[i];
        const JsonValue *mesh_index = node.get("mesh");
        if (!mesh_index)
            continue;
        const JsonValue *mesh = meshes.at(static_cast<size_t>(mesh_index->number_or(-1)));
        if (!mesh) {
            error = "node '" + node.string_of("name") + "' names no mesh";
            return false;
        }
        double block = -1;
        if (const JsonValue *e = mesh->get("extras"))
            block = e->number_of("zohar_block", -1);
        if (block < 0)
            if (const JsonValue *e = node.get("extras"))
                block = e->number_of("zohar_block", -1);
        if (block < 0)
            block = static_cast<double>(leading_number(node.string_of("name")));
        if (block < 0)
            block = static_cast<double>(leading_number(mesh->string_of("name")));
        if (block < 0 || static_cast<size_t>(block) >= original.blocks.size()) {
            error = "the mesh of node '" + node.string_of("name") +
                    "' names no block of the model: a mesh is a block by the number its name starts with (\"003 "
                    "body\"), and blocks cannot be added because the game addresses them by their index";
            return false;
        }
        const uint32_t b = static_cast<uint32_t>(block);
        named[b] = true;
        const JsonValue *skin_index = node.get("skin");
        const std::vector<int32_t> *skin =
            skin_index && static_cast<size_t>(skin_index->number_or(-1)) < skin_joints.size()
                ? &skin_joints[static_cast<size_t>(skin_index->number_or(0))]
                : nullptr;
        const double *w = world_of(i, 0);
        const JsonValue *primitives = mesh->get("primitives");
        for (size_t p = 0; primitives && p < primitives->size(); p++) {
            const JsonValue &prim = primitives->items[p];
            const int mode = static_cast<int>(prim.number_of("mode", kTriangles));
            if (mode != kTriangles) {
                out.notes.push_back("block " + std::to_string(b) + ": a primitive of points or lines is left out");
                continue;
            }
            const JsonValue *attributes = prim.get("attributes");
            Piece piece;
            piece.world.assign(w, w + 16);
            piece.skinned = skin != nullptr;
            Prim &q = piece.prim;
            const double material = prim.number_of("material", -1);
            if (material < 0 || static_cast<size_t>(material) >= material_of.size() ||
                material_of[static_cast<size_t>(material)] < 0) {
                error = "block " + std::to_string(b) +
                        ": a primitive uses a material that is none of the model's (\"material NN\"); a block can "
                        "only draw with the materials the model has";
                return false;
            }
            q.material = static_cast<uint32_t>(material_of[static_cast<size_t>(material)]);
            auto attribute = [&](const char *name, std::vector<float> &values, int want) {
                values.clear();
                const JsonValue *a = attributes ? attributes->get(name) : nullptr;
                if (!a)
                    return true;
                int components = 0;
                if (!read_accessor(doc, a->number_or(-1), values, components, error))
                    return false;
                if (components == want)
                    return true;
                if (std::string(name) == "COLOR_0" && components == 3) {
                    std::vector<float> rgba;
                    for (size_t k = 0; k + 2 < values.size(); k += 3) {
                        rgba.insert(rgba.end(), values.begin() + static_cast<std::ptrdiff_t>(k),
                                    values.begin() + static_cast<std::ptrdiff_t>(k) + 3);
                        rgba.push_back(128.0f / 255.0f);
                    }
                    values = std::move(rgba);
                    return true;
                }
                error = "block " + std::to_string(b) + ": the attribute " + name + " has " +
                        std::to_string(components) + " components, not " + std::to_string(want);
                return false;
            };
            if (!attribute("POSITION", q.position, 3) || !attribute("TEXCOORD_0", q.uv, 2) ||
                !attribute("NORMAL", q.normal, 3) || !attribute("COLOR_0", q.color, 4) ||
                !attribute("JOINTS_0", q.joints, 4) || !attribute("WEIGHTS_0", q.weights, 4) ||
                !attribute("_FACE_NORMAL", q.face, 3) || !attribute("_NORMAL_INDEX", q.normal_index, 1))
                return false;
            const size_t n = q.vertex_count();
            if (q.position.empty() || (!q.uv.empty() && q.uv.size() / 2 != n) ||
                (!q.normal.empty() && q.normal.size() / 3 != n) || (!q.color.empty() && q.color.size() / 4 != n) ||
                (!q.joints.empty() && q.joints.size() / 4 != n) || q.weights.size() != q.joints.size() ||
                (!q.face.empty() && q.face.size() / 3 != n) ||
                (!q.normal_index.empty() && q.normal_index.size() != n)) {
                error = "block " + std::to_string(b) + ": the attributes of a primitive have different vertex counts";
                return false;
            }
            if (q.uv.empty())
                q.uv.assign(n * 2, 0.0f);
            if (const JsonValue *indices = prim.get("indices")) {
                if (!read_indices(doc, indices->number_or(-1), q.indices, error))
                    return false;
            } else {
                for (uint32_t k = 0; k < n; k++)
                    q.indices.push_back(k);
            }
            for (uint32_t index : q.indices)
                if (index >= n) {
                    error = "block " + std::to_string(b) + ": an index names no vertex";
                    return false;
                }
            /* The joints of the skin as the model's. */
            for (float &j : q.joints) {
                const size_t slot = static_cast<size_t>(j);
                j = skin && slot < skin->size() ? static_cast<float>((*skin)[slot]) : -1.0f;
            }
            pieces[b].push_back(std::move(piece));
        }
    }

    std::vector<BlockData> data;
    for (uint32_t b = 0; b < original.blocks.size(); b++) {
        const ModelTwinBlock &block = original.blocks[b];
        BlockData kept = extract_block(original, b);
        /* A block the export wrote as it is stays the original's. */
        const std::vector<Prim> expected = block_prims(original, d, b);
        double place[16];
        block_placement(original, d, b, place);
        const bool skinned_block = block.joint_mode != 0 && (block.arrays & kModelTwinSkin);
        bool same = !rebuild_all && pieces[b].size() == expected.size();
        for (size_t k = 0; same && k < expected.size(); k++) {
            const Piece &p = pieces[b][k];
            same = p.prim == expected[k] && (skinned_block ? p.skinned : same_matrix(p.world.data(), place));
        }
        if (same) {
            data.push_back(std::move(kept));
            continue;
        }
        const std::string name = "block " + block_name(original, b);
        if ((block.arrays & kModelTwinMorph) && rebuild_all && named[b]) {
            data.push_back(std::move(kept));
            continue;
        }
        if (block.arrays & kModelTwinMorph) {
            error = name + " has shape targets (a morph of its vertices), and its geometry cannot be changed";
            return false;
        }
        if (!named[b] && block.vertex_count)
            out.notes.push_back(name + " is not in the file: it is left without triangles");
        BlockData nd;
        const float sign = face_sign(original, b);
        double inverse_place[16];
        invert_affine(place, inverse_place);
        for (const Piece &piece : pieces[b]) {
            const Prim &q = piece.prim;
            const size_t n = q.vertex_count();
            /* A rigid block moved by its node: its vertices into the block's space. */
            std::vector<float> position = q.position, normal = q.normal;
            if (!skinned_block && !near_matrix(piece.world.data(), place)) {
                double m[16];
                multiply(inverse_place, piece.world.data(), m);
                for (size_t v = 0; v < n; v++) {
                    transform_point(m, &q.position[v * 3], &position[v * 3]);
                    if (!normal.empty())
                        transform_normal(m, &q.normal[v * 3], &normal[v * 3]);
                }
            }
            float map[4];
            window_map(out.twin.materials[q.material].texture, map);
            for (const std::vector<uint32_t> &strip : make_strips(q.indices)) {
                ModelTwinRun run;
                run.material = q.material;
                run.first_vertex = nd.vertices;
                run.vertex_count = static_cast<uint32_t>(strip.size());
                nd.runs.push_back(run);
                for (size_t i = 0; i < strip.size(); i++) {
                    const uint32_t v = strip[i];
                    /* The triangle the vertex closes, the first one for the first two vertices. */
                    const size_t c = i < 2 ? 2 : i;
                    uint32_t ta = strip[c - 2], tb = strip[c - 1];
                    if (c & 1)
                        std::swap(ta, tb);
                    const float *pa = &position[ta * 3ull], *pb = &position[tb * 3ull],
                                *pc = &position[strip[c] * 3ull];
                    float face[3], cross[3];
                    {
                        const float u[3] = {pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
                        const float w[3] = {pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2]};
                        cross[0] = u[1] * w[2] - u[2] * w[1];
                        cross[1] = u[2] * w[0] - u[0] * w[2];
                        cross[2] = u[0] * w[1] - u[1] * w[0];
                        unit_vector(cross, face);
                    }
                    nd.positions.insert(nd.positions.end(), &position[v * 3ull], &position[v * 3ull] + 3);
                    const float u = q.uv[v * 2ull], t = q.uv[v * 2ull + 1];
                    nd.positions.push_back(map[0] != 0.0f ? (u - map[1]) / map[0] : u);
                    nd.tex_t.push_back(map[2] != 0.0f ? (t - map[3]) / map[2] : t);
                    if (block.arrays & kModelTwinNormals) {
                        if (!normal.empty())
                            nd.normals.insert(nd.normals.end(), &normal[v * 3ull], &normal[v * 3ull] + 3);
                        else
                            nd.normals.insert(nd.normals.end(), face, face + 3);
                    }
                    const float gray[4] = {128.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f};
                    const float *color = q.color.empty() ? gray : &q.color[v * 4ull];
                    if (block.arrays & kModelTwinFloatColors)
                        for (int k = 0; k < 4; k++)
                            nd.colors_float.push_back(color[k] * 255.0f);
                    if (block.arrays & kModelTwinByteColors)
                        for (int k = 0; k < 4; k++)
                            nd.colors_byte.push_back(
                                static_cast<uint8_t>(std::lround(std::min(1.0f, std::max(0.0f, color[k])) * 255.0f)));
                    if (block.arrays & kModelTwinNormalIndices)
                        nd.normal_indices.push_back(
                            q.normal_index.empty() ? 0xFF : static_cast<uint8_t>(std::lround(q.normal_index[v])));
                    if (block.arrays & kModelTwinFaceNormals)
                        for (int k = 0; k < 3; k++)
                            nd.face_normals.push_back(sign * face[k]);
                    if (block.arrays & kModelTwinSkin) {
                        /* The joints by weight, each one an entry of the block's list. */
                        std::vector<std::pair<float, uint8_t>> list;
                        for (int k = 0; k < 4 && !q.joints.empty(); k++) {
                            const float weight = q.weights[v * 4ull + static_cast<size_t>(k)];
                            const int32_t joint = static_cast<int32_t>(q.joints[v * 4ull + static_cast<size_t>(k)]);
                            if (!(weight > 0.0f))
                                continue;
                            int entry = -1;
                            for (size_t e = 0; b < d.block_joints.size() && e < d.block_joints[b].size(); e++)
                                if (d.block_joints[b][e] == joint && joint >= 0) {
                                    entry = static_cast<int>(e);
                                    break;
                                }
                            if (entry < 0) {
                                std::string joints;
                                for (size_t e = 0; b < d.block_joints.size() && e < d.block_joints[b].size(); e++)
                                    if (d.block_joints[b][e] >= 0)
                                        joints += (joints.empty() ? "" : ", ") +
                                                  d.joints[static_cast<size_t>(d.block_joints[b][e])].name;
                                error = name + ": a vertex is weighted to the joint '" +
                                        (joint >= 0 ? d.joints[static_cast<size_t>(joint)].name : std::string("?")) +
                                        "', which the block cannot use: the game gives a block the matrices of its own "
                                        "joint list (" +
                                        joints + ")";
                                return false;
                            }
                            list.push_back({weight, static_cast<uint8_t>(entry)});
                        }
                        std::stable_sort(list.begin(), list.end(),
                                         [](const auto &x, const auto &y) { return x.first > y.first; });
                        const size_t limit = block.joint_mode == 1 ? 1 : block.joint_mode == 2 ? 2 : 4;
                        if (list.size() > limit)
                            list.resize(limit);
                        if (list.empty())
                            list.push_back({1.0f, 0});
                        float total = 0.0f;
                        for (const auto &e : list)
                            total += e.first;
                        for (size_t k = 0; k < 4; k++) {
                            nd.joint_indices.push_back(k < list.size() ? list[k].second : 0xFF);
                            nd.joint_weights.push_back(
                                k < list.size() ? (block.joint_mode == 1 ? 1.0f : list[k].first / total) : 0.0f);
                        }
                    }
                    nd.vertices++;
                }
            }
        }
        /* The block's bounds hold its new vertices where they held its old ones. */
        ModelTwinBlock &record = out.twin.blocks[b];
        if (box_holds(block.box_max, block.box_min, kept.positions.data(), kept.vertices))
            grow_bounds(record.box_max, record.box_min, record.sphere, nd.positions.data(), nd.vertices);
        data.push_back(std::move(nd));
        out.rebuilt.push_back(b);
    }
    if (out.rebuilt.empty()) {
        if (!out.materials_changed)
            out.twin = original;
        return true;
    }
    ModelTwin rebuilt = compose(out.twin, data);
    out.twin = std::move(rebuilt);
    return true;
}

std::string model_form_name(uint32_t offset, const char *extension) {
    return offset ? "model@" + std::to_string(offset) + extension : std::string("model") + extension;
}

bool model_form_offset(const std::string &name, uint32_t &offset) {
    std::string lower = name;
    for (char &c : lower)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    std::string stem;
    if (lower.size() > 5 && lower.compare(lower.size() - 5, 5, ".gltf") == 0)
        stem = lower.substr(0, lower.size() - 5);
    else if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".glb") == 0)
        stem = lower.substr(0, lower.size() - 4);
    else
        return false;
    if (stem == "model") {
        offset = 0;
        return true;
    }
    if (stem.compare(0, 6, "model@") != 0 || stem.size() == 6 || stem.size() > 16)
        return false;
    for (size_t i = 6; i < stem.size(); i++)
        if (!std::isdigit(static_cast<unsigned char>(stem[i])))
            return false;
    offset = static_cast<uint32_t>(std::stoul(stem.substr(6)));
    return true;
}

std::string form_picture_uri(const std::string &from, const std::string &to, const std::string &picture) {
    /* Both places in the layout of a mod folder: models/<from>/ and textures/<to>/<picture>. */
    auto place = [](const std::string &key, int kind) {
        char text[2048];
        zmod_path_of_key(key.c_str(), kind, text, sizeof(text));
        std::vector<std::string> list;
        std::string part;
        for (const char *c = text;; c++) {
            if (*c == '/' || *c == 0) {
                list.push_back(part);
                part.clear();
                if (*c == 0)
                    break;
            } else {
                part += *c;
            }
        }
        return list;
    };
    std::vector<std::string> a = place(from + ZMOD_FORMS_SUFFIX "\\model.gltf", ZMOD_KIND_MODELS);
    const std::vector<std::string> b = place(to + ZMOD_FORMS_SUFFIX "\\" + picture, ZMOD_KIND_TEXTURES);
    a.pop_back(); /* the folder of the model's forms */
    size_t common = 0;
    while (common < a.size() && common + 1 < b.size() && a[common] == b[common])
        common++;
    std::string uri;
    for (size_t i = common; i < a.size(); i++)
        uri += "../";
    for (size_t i = common; i < b.size(); i++)
        uri += b[i] + (i + 1 < b.size() ? "/" : "");
    return gltf_uri(uri);
}

bool box_holds(const float box_max[4], const float box_min[4], const float *points, size_t count) {
    for (size_t i = 0; i < count; i++)
        for (int c = 0; c < 3; c++) {
            const float v = points[i * 4 + static_cast<size_t>(c)];
            if (!(v <= box_max[c] + 0.01f) || !(v >= box_min[c] - 0.01f))
                return false;
        }
    return true;
}

bool grow_bounds(float box_max[4], float box_min[4], float sphere[4], const float *points, size_t count) {
    bool grew = false;
    for (size_t i = 0; i < count; i++) {
        const float *p = points + i * 4;
        for (int c = 0; c < 3; c++) {
            if (p[c] > box_max[c]) {
                box_max[c] = p[c];
                grew = true;
            }
            if (p[c] < box_min[c]) {
                box_min[c] = p[c];
                grew = true;
            }
        }
        if (sphere) {
            const double dx = p[0] - sphere[0], dy = p[1] - sphere[1], dz = p[2] - sphere[2];
            const float distance = static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz));
            if (distance > sphere[3]) {
                sphere[3] = distance;
                grew = true;
            }
        }
    }
    return grew;
}

} // namespace zgc
