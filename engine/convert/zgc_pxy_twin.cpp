#include "engine/zgc_pxy_twin.h"

#include "engine/zgc_font_twin.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

namespace zgc {

void pxy_content_key(const uint8_t *data, size_t length, uint8_t key[16]) {
    /* The header's name, counts and offsets (+0x10 to +0x80) and the mesh data, from its start
     * (+0x4c) to the mesh entries (+0x3c): the game changes neither. */
    auto u32_at = [&](size_t at) {
        return static_cast<uint32_t>(data[at]) | static_cast<uint32_t>(data[at + 1]) << 8 |
               static_cast<uint32_t>(data[at + 2]) << 16 | static_cast<uint32_t>(data[at + 3]) << 24;
    };
    uint8_t parts[32] = {};
    size_t begin = u32_at(0x4c), end = u32_at(0x3c);
    zgc::content_key(data + 0x10, 0x70, parts);
    if (begin <= end && end <= length)
        zgc::content_key(data + begin, end - begin, parts + 16);
    zgc::content_key(parts, sizeof(parts), key);
}

namespace {

void put_name(char out[32], const std::string &text) {
    std::memset(out, 0, 32);
    std::memcpy(out, text.data(), text.size() < 31 ? text.size() : 31);
}

bool fill_material(const PxyMaterial &m, ModelTwinMaterial &out, std::string &error) {
    out = ModelTwinMaterial();
    if ((m.flags & kPxyMaterialTextured) && m.tex0 != 0) {
        if (!model_twin_texture(out.texture, m.tex0, m.tex1, m.clamp, kPxyTextureAreaBlock, error))
            return false;
        /* The upper word of TEX1, the second word of its register row: K. */
        out.filter_upper[0] = m.tex1_upper[0];
    }
    if ((m.flags & kPxyMaterialSecondTexture) && m.tex0_second != 0) {
        if (!model_twin_texture(out.reflection, m.tex0_second, m.tex1_second, m.clamp_second, kPxyTextureAreaBlock,
                                error))
            return false;
        out.filter_upper[1] = m.tex1_second_upper[0];
    }
    out.flags = m.flags;
    std::memcpy(out.color, m.color, sizeof(out.color));
    std::memcpy(out.specular, m.highlight, sizeof(m.highlight));
    out.specular_exponent = static_cast<float>(m.highlight_count);
    out.alpha_scale = m.opacity;
    out.kind = m.kind;
    out.blend = static_cast<uint32_t>(m.alpha);
    out.blend_second = static_cast<uint32_t>(m.alpha_second);
    out.blend_second_fix = m.alpha_second_fix;
    std::memcpy(out.window, m.window, sizeof(out.window));
    out.value1 = m.value1;
    out.word1 = m.word1;
    out.word2 = m.word2;
    out.u_scale = m.u_scale;
    out.v_scale = m.v_scale;
    std::memcpy(out.scroll_slots, m.scroll_slot, sizeof(out.scroll_slots));
    out.second_u_scale = m.second_u_scale;
    out.second_v_scale = m.second_v_scale;
    out.fade_start = m.fade_start;
    out.fade_range = m.fade_range;
    out.opacity_slot = (m.flags & 0x2000) ? m.opacity_slot : kPxyScrollNone;
    out.vertex_format = m.vertex_format;
    return true;
}

inline bool is_non_finite_bits(uint32_t bits) {
    return (bits & 0x7F800000u) == 0x7F800000u;
}

inline bool vec3_has_non_finite(const float *v) {
    uint32_t bits[3];
    std::memcpy(bits, v, sizeof(bits));
    return is_non_finite_bits(bits[0]) || is_non_finite_bits(bits[1]) || is_non_finite_bits(bits[2]);
}

inline double console_bits_value(uint32_t bits) {
    const uint32_t exponent = bits & 0x7F800000u;
    double magnitude;
    if (exponent == 0x7F800000u) {
        magnitude = std::ldexp(1.0 + static_cast<double>(bits & 0x007FFFFFu) * 0x1p-23, 128);
    } else if (exponent == 0) {
        magnitude = 0.0;
    } else {
        float value;
        std::memcpy(&value, &bits, 4);
        return static_cast<double>(value);
    }
    return (bits & 0x80000000u) ? -magnitude : magnitude;
}

/* Replaces any vertex normal with an all-ones exponent field (e.g. 0xffc00000 in retail
 * Xenosaga II/III PXY models) by its finite stand-in (console value times 2^-32, matching
 * x1_model_twin.cpp wide_normals). */
void repair_wide_normals(std::vector<float> &normals) {
    for (size_t i = 0; i + 3 <= normals.size(); i += 3) {
        float *n = &normals[i];
        if (!vec3_has_non_finite(n))
            continue;
        for (int k = 0; k < 3; k++) {
            uint32_t bits;
            std::memcpy(&bits, &n[k], 4);
            n[k] = static_cast<float>(std::ldexp(console_bits_value(bits), -32));
        }
    }
}

/* Repairs non-finite stored face normals (such as 0xffc00000 from retail Xenosaga II/III PXY
 * exporters) using geometric strip normals oriented by each block's majority finite face-normal
 * sign (+1.0f against strip_sign * cross(p1 - p0, p2 - p0) by default). */
void repair_face_normals(ModelTwin &twin) {
    bool any_bad = false;
    for (float lane : twin.face_normals) {
        uint32_t bits;
        std::memcpy(&bits, &lane, 4);
        if (is_non_finite_bits(bits)) {
            any_bad = true;
            break;
        }
    }
    if (!any_bad)
        return;

    for (const ModelTwinBlock &b : twin.blocks) {
        if (!(b.arrays & kModelTwinFaceNormals) || b.first[4] == kModelTwinNone)
            continue;
        double sign_sum = 0.0;
        bool has_bad = false;
        for (uint32_t r = 0; r < b.run_count; r++) {
            const ModelTwinRun &run = twin.runs[b.first_run + r];
            for (uint32_t i = 0; i < run.vertex_count; i++) {
                const uint32_t v = run.first_vertex + i;
                if (v < b.first_vertex || v - b.first_vertex >= b.vertex_count)
                    continue;
                const size_t fn_at = (static_cast<size_t>(b.first[4]) + (v - b.first_vertex)) * 3;
                if (fn_at + 3 > twin.face_normals.size())
                    continue;
                const float *fn = &twin.face_normals[fn_at];
                if (vec3_has_non_finite(fn)) {
                    has_bad = true;
                    continue;
                }
                if (i < 2 || static_cast<size_t>(v) * 4 + 3 > twin.positions.size())
                    continue;
                const float *p0 = &twin.positions[static_cast<size_t>(v - 2) * 4];
                const float *p1 = &twin.positions[static_cast<size_t>(v - 1) * 4];
                const float *p2 = &twin.positions[static_cast<size_t>(v) * 4];
                const double a[3] = {static_cast<double>(p1[0]) - p0[0], static_cast<double>(p1[1]) - p0[1],
                                     static_cast<double>(p1[2]) - p0[2]};
                const double e[3] = {static_cast<double>(p2[0]) - p0[0], static_cast<double>(p2[1]) - p0[1],
                                     static_cast<double>(p2[2]) - p0[2]};
                const double strip_sign = (i & 1u) ? 1.0 : -1.0;
                const double g[3] = {strip_sign * (a[1] * e[2] - a[2] * e[1]),
                                     strip_sign * (a[2] * e[0] - a[0] * e[2]),
                                     strip_sign * (a[0] * e[1] - a[1] * e[0])};
                const double fn_len = std::sqrt(static_cast<double>(fn[0]) * fn[0] +
                                                static_cast<double>(fn[1]) * fn[1] +
                                                static_cast<double>(fn[2]) * fn[2]);
                if (fn_len > 0.0) {
                    const double d = (g[0] * fn[0] + g[1] * fn[1] + g[2] * fn[2]) / fn_len;
                    if (std::isfinite(d))
                        sign_sum += d;
                }
            }
        }
        if (!has_bad)
            continue;
        const double block_sign = sign_sum < 0.0 ? -1.0 : 1.0;
        for (uint32_t r = 0; r < b.run_count; r++) {
            const ModelTwinRun &run = twin.runs[b.first_run + r];
            for (uint32_t i = 0; i < run.vertex_count; i++) {
                const uint32_t v = run.first_vertex + i;
                if (v < b.first_vertex || v - b.first_vertex >= b.vertex_count)
                    continue;
                const size_t fn_at = (static_cast<size_t>(b.first[4]) + (v - b.first_vertex)) * 3;
                if (fn_at + 3 > twin.face_normals.size())
                    continue;
                float *fn = &twin.face_normals[fn_at];
                if (!vec3_has_non_finite(fn))
                    continue;
                if (i < 2 || static_cast<size_t>(v) * 4 + 3 > twin.positions.size()) {
                    fn[0] = fn[1] = fn[2] = 0.0f;
                    continue;
                }
                const float *p0 = &twin.positions[static_cast<size_t>(v - 2) * 4];
                const float *p1 = &twin.positions[static_cast<size_t>(v - 1) * 4];
                const float *p2 = &twin.positions[static_cast<size_t>(v) * 4];
                const double a[3] = {static_cast<double>(p1[0]) - p0[0], static_cast<double>(p1[1]) - p0[1],
                                     static_cast<double>(p1[2]) - p0[2]};
                const double e[3] = {static_cast<double>(p2[0]) - p0[0], static_cast<double>(p2[1]) - p0[1],
                                     static_cast<double>(p2[2]) - p0[2]};
                const double s = block_sign * ((i & 1u) ? 1.0 : -1.0);
                const double g[3] = {s * (a[1] * e[2] - a[2] * e[1]), s * (a[2] * e[0] - a[0] * e[2]),
                                     s * (a[0] * e[1] - a[1] * e[0])};
                const double len = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
                if (len > 0.0 && std::isfinite(len)) {
                    fn[0] = static_cast<float>(g[0] / len);
                    fn[1] = static_cast<float>(g[1] / len);
                    fn[2] = static_cast<float>(g[2] / len);
                } else {
                    fn[0] = fn[1] = fn[2] = 0.0f;
                }
            }
        }
    }
    for (float &lane : twin.face_normals) {
        uint32_t bits;
        std::memcpy(&bits, &lane, 4);
        if (is_non_finite_bits(bits))
            lane = 0.0f;
    }
}

} // namespace

bool build_model_twin(const PxyFile &file, const uint8_t *data, ModelTwin &twin, std::string &error) {
    twin = ModelTwin();
    twin.version = kModelTwinVersionEmboss;
    pxy_content_key(data, file.file_size, twin.content_key);
    twin.part_count = static_cast<uint32_t>(file.geometry.size());
    twin.joint_count = file.joint_count;
    std::memcpy(twin.box_max, file.box_max, sizeof(twin.box_max));
    std::memcpy(twin.box_min, file.box_min, sizeof(twin.box_min));
    std::memcpy(twin.sphere, file.sphere, sizeof(twin.sphere));
    put_name(twin.name, file.name);
    twin.matrices = file.part_default;
    twin.matrices.insert(twin.matrices.end(), file.part_default.begin(), file.part_default.end());
    twin.matrices.insert(twin.matrices.end(), file.joint_base.begin(), file.joint_base.end());
    twin.matrices.insert(twin.matrices.end(), file.joint_default.begin(), file.joint_default.end());

    /* The geometry record of the first part that draws each mesh names the block. */
    std::vector<int32_t> mesh_geometry(file.meshes.size(), -1);
    for (const PxyPart &part : file.parts)
        if (mesh_geometry[part.mesh] < 0)
            mesh_geometry[part.mesh] = static_cast<int32_t>(part.geometry);

    std::map<std::string, uint32_t> material_index;
    /* The emboss vectors of every vertex, kept when a mesh has some. */
    std::vector<float> emboss;
    bool any_emboss = false;
    for (size_t mi = 0; mi < file.meshes.size(); mi++) {
        const PxyMesh &mesh = file.meshes[mi];
        const std::string where = "mesh " + std::to_string(mi);
        ModelTwinBlock block;
        char number[32];
        std::snprintf(number, sizeof(number), "mesh%03zu", mi);
        put_name(block.name, mesh_geometry[mi] >= 0 ? file.geometry[mesh_geometry[mi]].name : std::string(number));
        if (mesh.material_index < file.table_materials.size())
            put_name(block.material_name, file.table_materials[mesh.material_index].name);
        block.first_run = static_cast<uint32_t>(twin.runs.size());
        block.first_vertex = twin.vertex_count();
        block.vertex_count = mesh.vertex_count;
        const bool has_normals = mesh.vertex_count > 0 && mesh.no_normal_batches < mesh.batches.size();
        block.vertex_layout = kModelTwinLayoutFloat | (mesh.skinned ? kModelTwinLayoutSkin : 0);
        block.arrays = (has_normals ? kModelTwinNormals : 0) | kModelTwinByteColors |
                       (mesh.has_face_vectors ? kModelTwinFaceNormals : 0) | (mesh.skinned ? kModelTwinSkin : 0);
        if (has_normals)
            block.first[0] = static_cast<uint32_t>(twin.normals.size() / 3);
        block.first[2] = static_cast<uint32_t>(twin.colors_byte.size() / 4);
        if (mesh.has_face_vectors)
            block.first[4] = static_cast<uint32_t>(twin.face_normals.size() / 3);
        if (mesh.skinned) {
            block.first[5] = static_cast<uint32_t>(twin.joint_indices.size() / 4);
            block.first[6] = static_cast<uint32_t>(twin.joint_weights.size() / 4);
        }
        block.family = mesh.skinned ? kFamilyEnv : kFamilyPlain;
        block.point_light_family = mesh.skinned ? kFamilyAddEnv : kFamilyAdd;
        block.variant = kVariantLight;
        block.part_id = -1;
        std::memcpy(block.sphere, mesh.sphere, sizeof(block.sphere));
        for (float &lane : block.multiply_color)
            lane = 1.0f;

        /* The twin's index of each material of the mesh. */
        std::vector<uint32_t> materials(mesh.materials.size());
        for (size_t i = 0; i < mesh.materials.size(); i++) {
            const PxyMaterial &source = mesh.materials[i];
            ModelTwinMaterial material;
            if (!fill_material(source, material, error)) {
                error = where + ": " + error;
                return false;
            }
            if (!source.frames.empty()) {
                /* A material with frames is stored with them, one after the other. */
                material.frame_first = static_cast<uint32_t>(twin.materials.size()) + 1;
                material.frame_count = static_cast<uint32_t>(source.frames.size());
                materials[i] = static_cast<uint32_t>(twin.materials.size());
                twin.materials.push_back(material);
                for (uint64_t tex0 : source.frames) {
                    ModelTwinMaterial frame = material;
                    frame.frame_first = frame.frame_count = 0;
                    if (!model_twin_texture(frame.texture, tex0, source.tex1, source.clamp, kPxyTextureAreaBlock,
                                            error)) {
                        error = where + ": " + error;
                        return false;
                    }
                    twin.materials.push_back(frame);
                }
                continue;
            }
            std::string key = model_twin_material_key(material, twin.version);
            auto found = material_index.find(key);
            if (found == material_index.end()) {
                found = material_index.emplace(key, static_cast<uint32_t>(twin.materials.size())).first;
                twin.materials.push_back(material);
            }
            materials[i] = found->second;
        }
        if (!mesh.materials.empty())
            block.material_flags = mesh.materials[0].flags;

        uint32_t joint_mode = 0;
        for (const PxyBatch &batch : mesh.batches) {
            uint32_t skin = batch.vertex_type >> 1;
            if (skin > joint_mode)
                joint_mode = skin;
            /* One run per strip. */
            uint32_t start = 0;
            for (uint32_t v = 1; v <= batch.vertex_count; v++) {
                if (v < batch.vertex_count && !mesh.restart[batch.first_vertex + v])
                    continue;
                twin.runs.push_back({materials[batch.material], block.first_vertex + batch.first_vertex + start,
                                     v - start});
                start = v;
            }
        }
        block.joint_mode = joint_mode;
        block.run_count = static_cast<uint32_t>(twin.runs.size()) - block.first_run;

        std::vector<uint8_t> vertex_no_normals;
        if (has_normals && mesh.no_normal_batches > 0) {
            vertex_no_normals.assign(mesh.vertex_count, 0);
            for (const PxyBatch &batch : mesh.batches) {
                if (batch.no_normals) {
                    const uint32_t end = std::min(batch.first_vertex + batch.vertex_count, mesh.vertex_count);
                    for (uint32_t v = batch.first_vertex; v < end; v++)
                        vertex_no_normals[v] = 1;
                }
            }
        }

        for (uint32_t v = 0; v < mesh.vertex_count; v++) {
            const float *position = &mesh.positions[static_cast<size_t>(v) * 4];
            const float *normal = &mesh.normals[static_cast<size_t>(v) * 4];
            twin.positions.insert(twin.positions.end(), position, position + 4);
            twin.tex_t.push_back(normal[3]);
            if (has_normals) {
                if (!vertex_no_normals.empty() && vertex_no_normals[v]) {
                    static const float kZeroNormal[3] = {0.0f, 0.0f, 0.0f};
                    twin.normals.insert(twin.normals.end(), kZeroNormal, kZeroNormal + 3);
                } else {
                    twin.normals.insert(twin.normals.end(), normal, normal + 3);
                }
            }
            const uint8_t *color = &mesh.colors[static_cast<size_t>(v) * 4];
            twin.colors_byte.insert(twin.colors_byte.end(), color, color + 4);
            const float *vectors = &mesh.emboss_vectors[static_cast<size_t>(v) * 9];
            emboss.insert(emboss.end(), vectors, vectors + 9);
            if (mesh.has_face_vectors) {
                const float *face = &mesh.face_vectors[static_cast<size_t>(v) * 4];
                twin.face_normals.insert(twin.face_normals.end(), face, face + 3);
            }
            if (mesh.skinned) {
                const uint8_t *joints = &mesh.joints[static_cast<size_t>(v) * 4];
                const float *weights = &mesh.weights[static_cast<size_t>(v) * 4];
                bool rigid = joints[0] == 0xff;
                for (int l = 0; l < 4; l++) {
                    uint8_t index = joints[l] == 0xff ? 0xff : static_cast<uint8_t>(joints[l] / 4 + 1);
                    if (rigid)
                        index = l == 0 ? 0 : 0xff;
                    twin.joint_indices.push_back(index);
                    twin.joint_weights.push_back(rigid ? (l == 0 ? 1.0f : 0.0f) : weights[l]);
                }
            }
        }
        any_emboss = any_emboss || mesh.has_emboss_vectors;
        twin.blocks.push_back(block);
    }
    if (any_emboss)
        twin.emboss_vectors = std::move(emboss);
    repair_wide_normals(twin.normals);
    repair_face_normals(twin);
    return true;
}


void extract_model_level_requests(const PxyFile &model, std::vector<TextureLevelRequest> &raw) {
    for (const PxyMesh &mesh : model.meshes) {
        for (const PxyMaterial &m : mesh.materials) {
            if (!(m.flags & kPxyMaterialMipmaps) || !(m.flags & kPxyMaterialTextured) || m.tex0 == 0)
                continue;
            ModelTwinTexture texture;
            TextureWindow base;
            std::string why;
            if (!model_twin_texture(texture, m.tex0, m.tex1, m.clamp, kPxyTextureAreaBlock, why) ||
                !model_texture_window(texture, base))
                continue;
            TextureLevelRequest request;
            request.base = base;
            const uint32_t levels = std::min<uint32_t>((m.tex1 >> 2) & 7u, kTextureTwinMaxLevels);
            for (uint32_t level = 1; level <= levels; level++) {
                const uint64_t registers = level <= 3 ? m.miptbp1 : m.miptbp2;
                const uint32_t shift = ((level - 1) % 3) * 20;
                const uint32_t block = static_cast<uint32_t>((registers >> shift) & 0x3FFF);
                if (block < kPxyTextureAreaBlock)
                    break;
                TextureWindow w = base;
                w.base_block = block - kPxyTextureAreaBlock;
                w.buffer_width = static_cast<uint32_t>((registers >> (shift + 14)) & 0x3F);
                w.x = w.y = 0;
                texture_twin_level_size(base.width, base.height, level, w.width, w.height);
                request.levels.push_back(w);
            }
            if (!request.levels.empty())
                raw.push_back(std::move(request));
        }
    }
}

uint64_t merge_level_requests(const std::vector<TextureLevelRequest> &raw, std::vector<TextureLevelRequest> &requests) {
    uint64_t conflicts = 0;
    for (const TextureLevelRequest &request : raw) {
        bool known = false;
        for (const TextureLevelRequest &before : requests) {
            if (!texture_window_equal(before.base, request.base))
                continue;
            known = true;
            bool same = before.levels.size() == request.levels.size();
            for (size_t n = 0; same && n < request.levels.size(); n++)
                same = texture_window_equal(before.levels[n], request.levels[n]);
            conflicts += same ? 0 : 1;
            break;
        }
        if (!known)
            requests.push_back(request);
    }
    return conflicts;
}

uint64_t model_level_requests(const PxyFile &model, std::vector<TextureLevelRequest> &requests) {
    std::vector<TextureLevelRequest> raw;
    extract_model_level_requests(model, raw);
    return merge_level_requests(raw, requests);
}

} // namespace zgc
