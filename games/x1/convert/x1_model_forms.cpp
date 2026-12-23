/* Episode I's models as glTF (x1_model_forms.h).
 *
 * Where the model of a path lies: a model file and a model member start with the model, a model
 * chunk of an effect file holds it behind the chunk's header of 64 bytes, as far as the chunk's data
 * size. The twin is the one the game draws for that path: the twin of the entry twin:<path>, or for
 * an effect chunk twin:effect:<lookup key of the file>#<offset of the chunk>.
 *
 * The skeleton is the file's matrix table (x1_lex.h): the arrays A ("part NN", one matrix per part)
 * and C ("joint NN"), in the order of the table, and an entry of the arrays B ("part NN (B)") or D
 * ("joint NN (D)") where a block's matrix list names one. A block's joint list is its matrix index
 * list; the first entry places a rigid block. */
#include "x1_model_forms.h"

#include "engine/zgc_container.h"
#include "engine/zgc_font_twin.h"
#include "x1_convert.h"
#include "x1_lex.h"
#include "x1_model_twin.h"
#include "x1_motion.h"
#include "x1_texture_twin.h"
#include "zohar/zgame.h"
#include "zohar/zr.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

namespace x1 {

namespace {

bool read_file(ZfsSystem *files, const std::string &path, std::vector<uint8_t> &data) {
    ZfsFile *file = files ? zfs_open(files, path.c_str()) : nullptr;
    if (!file)
        return false;
    data.resize(static_cast<size_t>(zfs_size(file)));
    const bool ok = zfs_read(file, 0, data.data(), static_cast<int64_t>(data.size())) == Z_OK;
    zfs_close(file);
    return ok;
}

bool read_key(ZfsSystem *files, const std::string &entry, uint8_t key[16]) {
    std::vector<uint8_t> data;
    if (!read_file(files, entry, data) || data.size() != 16)
        return false;
    std::memcpy(key, data.data(), 16);
    return true;
}

uint32_t get_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}

/* A path's model: where it lies in the bytes, its bytes, the entry the game finds its twin by. */
struct Located {
    uint32_t offset = 0;
    size_t length = 0;
    std::string twin_entry;  /* "twin:<path>" or "twin:effect:<key>#<offset>" */
    std::string effect_file; /* for an effect chunk: the effect file and the chunk's offset in it */
    int effect_member = -1;
    uint32_t chunk_offset = 0;
    uint64_t effect_key = 0;
};

bool split_member(const std::string &path, std::string &container, int &member) {
    const size_t hash = path.rfind('#');
    if (hash == std::string::npos || hash + 1 >= path.size())
        return false;
    for (size_t i = hash + 1; i < path.size(); i++)
        if (path[i] < '0' || path[i] > '9')
            return false;
    container = path.substr(0, hash);
    member = std::stoi(path.substr(hash + 1));
    return true;
}

bool lower_ends(const std::string &text, const char *suffix) {
    const size_t n = std::strlen(suffix);
    if (text.size() < n)
        return false;
    for (size_t i = 0; i < n; i++) {
        char c = text[text.size() - n + i];
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
        if (c != suffix[i])
            return false;
    }
    return true;
}

bool locate(ZfsSystem *files, const std::string &path, const uint8_t *data, size_t size, Located &at) {
    if (size >= 16 && std::memcmp(data, "lex", 4) == 0) {
        at.offset = 0;
        at.length = size;
        at.twin_entry = std::string(kTwinPathPrefix) + path;
        return true;
    }
    /* A model chunk of an effect file. */
    std::string container;
    int member = -1;
    if (!split_member(path, container, member) || !(lower_ends(container, ".esd") || lower_ends(container, ".esp")))
        return false;
    if (size < kEffectChunkHeader + 16 || (data[8] | data[9] << 8) != kEffectChunkModel ||
        std::memcmp(data + kEffectChunkHeader, "lex", 4) != 0)
        return false;
    const uint32_t stored = get_u32(data + 4);
    at.offset = static_cast<uint32_t>(kEffectChunkHeader);
    at.length = stored != 0 && stored <= size - kEffectChunkHeader ? stored : size - kEffectChunkHeader;
    std::vector<uint8_t> file;
    std::vector<size_t> offsets;
    std::string why;
    if (!read_file(files, container, file) || !zgc::chunk_list_offsets(file.data(), file.size(), offsets, why) ||
        static_cast<size_t>(member) >= offsets.size())
        return false;
    at.effect_file = container;
    at.effect_member = member;
    at.chunk_offset = static_cast<uint32_t>(offsets[static_cast<size_t>(member)]);
    at.effect_key = effect_lookup_key(file.data(), file.size());
    at.twin_entry = std::string(kTwinPathPrefix) + effect_chunk_path(at.effect_key, at.chunk_offset);
    return true;
}

/* The twin the game draws for the model, from the render pack, or built from the bytes. */
bool model_twin(ZfsSystem *files, const Located &at, const LexFile &file, const uint8_t *lex, zgc::ModelTwin &twin,
                std::string &error) {
    uint8_t key[16];
    std::vector<uint8_t> bytes;
    if (read_key(files, at.twin_entry, key) && read_file(files, twin_entry_name(key), bytes) &&
        zgc::parse_model_twin(bytes.data(), bytes.size(), twin, error))
        return true;
    return build_model_twin(file, lex, twin, error);
}

/* The game path whose pictures are those of a texture set twin key, for a model at path. */
std::string set_path(ZfsSystem *files, const std::string &path, const Located &at, const LexFile &file,
                     const zgc::ModelTwinBinding &binding) {
    uint8_t key[16];
    auto is = [&](const std::string &candidate) {
        return read_key(files, std::string(kTwinPathPrefix) + candidate, key) &&
               std::memcmp(key, binding.set_key, 16) == 0;
    };
    if (binding.pairing == kPairingEmbedded && is(path + kEmbeddedSetSuffix))
        return path + kEmbeddedSetSuffix;
    if (!at.effect_file.empty()) {
        std::vector<uint8_t> data;
        std::vector<EffectModelChunk> chunks;
        if (read_file(files, at.effect_file, data))
            effect_model_chunks(data.data(), data.size(), chunks);
        for (const EffectModelChunk &c : chunks)
            if (c.kind == kEffectChunkTextures && is(effect_chunk_path(at.effect_key, c.offset)))
                return at.effect_file + "@" + std::to_string(c.offset);
        return std::string();
    }
    std::string container;
    int member = -1;
    if (split_member(path, container, member)) {
        for (int k = 0; k < 4096; k++) {
            const std::string candidate = container + "#" + std::to_string(k);
            if (is(candidate))
                return candidate;
            if (!read_key(files, std::string(kTwinPathPrefix) + candidate, key) && k > member + 64)
                break;
        }
        return std::string();
    }
    /* A set file: by the pairing rules' names, then by the set's bytes. */
    const size_t dot = path.rfind('.');
    const std::string stem = dot == std::string::npos ? path : path.substr(0, dot);
    if (is(stem + ".xtx") || is(stem + ".XTX"))
        return read_key(files, std::string(kTwinPathPrefix) + stem + ".xtx", key) ? stem + ".xtx" : stem + ".XTX";
    const size_t face = stem.rfind("_face");
    if (face != std::string::npos && is(stem.substr(0, face) + ".xtx"))
        return stem.substr(0, face) + ".xtx";
    char found[512];
    if (zfs_path_of_content(files, binding.set_key, found, sizeof(found)) && is(found))
        return found;
    (void)file;
    return std::string();
}

std::string file_stem(const std::string &path) {
    const size_t slash = path.find_last_of("\\/");
    const size_t start = slash == std::string::npos ? 0 : slash + 1;
    const size_t dot = path.rfind('.');
    if (dot != std::string::npos && dot > start)
        return path.substr(start, dot - start);
    return path.substr(start);
}

std::string strip_x1_variant(const std::string &stem) {
    /* Strip trailing digits and optional "_h" / "_hN" high-res suffix (e.g. kosmos_h3 -> kosmos, shion4 -> shion). */
    std::string s = stem;
    while (!s.empty() && std::isdigit(static_cast<unsigned char>(s.back())))
        s.pop_back();
    if (s.size() > 2 && s[s.size() - 2] == '_' && (s.back() == 'h' || s.back() == 'H')) {
        s.resize(s.size() - 2);
        while (!s.empty() && std::isdigit(static_cast<unsigned char>(s.back())))
            s.pop_back();
    }
    return s;
}

/* The description of a model for its glTF: skeleton, placements, pictures and optional animations. */
zgc::ModelGltfDescription describe(ZfsSystem *files, const std::string &path, const Located &at, const LexFile &file,
                                   const zgc::ModelTwin &twin, bool include_animations) {
    zgc::ModelGltfDescription d;
    d.game = "x1";
    d.path = path;
    d.offset = at.offset;
    const uint32_t parts = twin.part_count, joints = twin.joint_count;
    const uint32_t table = static_cast<uint32_t>(twin.matrices.size() / 16);
    std::vector<bool> used(table, false);
    for (const zgc::ModelTwinBlock &b : twin.blocks)
        for (uint32_t k = 0; k < b.matrix_index_count && k < zgc::kModelTwinMaxMatrixIndices; k++)
            if (b.matrix_indices[k] >= 1 && b.matrix_indices[k] <= table)
                used[b.matrix_indices[k] - 1u] = true;
    std::vector<int32_t> node(table, -1);
    std::vector<int32_t> skin_joint_nodes(joints, -1);
    for (uint32_t i = 0; i < table; i++) {
        const bool a = i < parts, c = i >= 2 * parts && i < 2 * parts + joints;
        if (!a && !c && !used[i])
            continue;
        char name[48];
        if (a)
            std::snprintf(name, sizeof(name), "part %02u", i);
        else if (i < 2 * parts)
            std::snprintf(name, sizeof(name), "part %02u (B)", i - parts);
        else if (c)
            std::snprintf(name, sizeof(name), "joint %02u", i - 2 * parts);
        else
            std::snprintf(name, sizeof(name), "joint %02u (D)", i - 2 * parts - joints);
        zgc::GltfJoint j;
        j.name = name;
        if (c) {
            /* Array C holds the runtime skin slots (identity on disc); Array D holds the real
             * inverse bind matrices. Invert Array D to place each joint at its rest pose. */
            const uint32_t sj = i - 2 * parts;
            const uint32_t d_index = 2 * parts + joints + sj;
            if (d_index < table &&
                zgc::invert_affine_matrix(&twin.matrices[static_cast<size_t>(d_index) * 16], j.matrix)) {
                std::memcpy(j.inverse_bind, &twin.matrices[static_cast<size_t>(d_index) * 16], sizeof(j.inverse_bind));
                j.has_inverse_bind = true;
            } else {
                std::memcpy(j.matrix, &twin.matrices[static_cast<size_t>(i) * 16], sizeof(j.matrix));
            }
            skin_joint_nodes[sj] = static_cast<int32_t>(d.joints.size());
        } else {
            std::memcpy(j.matrix, &twin.matrices[static_cast<size_t>(i) * 16], sizeof(j.matrix));
        }
        node[i] = static_cast<int32_t>(d.joints.size());
        d.joints.push_back(j);
    }

    /* Reconstruct the skeleton hierarchy from the paired .jnt file when present, and optionally
     * bake animations from the character's paired .fpk motion packs. */
    const size_t dot = path.rfind('.');
    if (at.offset == 0 && joints > 0 && lower_ends(path, ".lex") && dot != std::string::npos) {
        std::vector<uint8_t> jnt_bytes;
        const std::string jnt_path = path.substr(0, dot) + (path[dot + 1] == 'L' ? ".JNT" : ".jnt");
        JntFile jnt;
        if ((read_file(files, jnt_path, jnt_bytes) ||
             read_file(files, path.substr(0, dot) + ".jnt", jnt_bytes)) &&
            parse_jnt(jnt_bytes.data(), jnt_bytes.size(), jnt)) {
            apply_jnt_parents(jnt, skin_joint_nodes, d.joints);
            if (include_animations) {
                const std::string stem = file_stem(path);
                const std::string base = strip_x1_variant(stem);
                std::set<std::string> seen;
                auto try_fpk = [&](const std::string &fpk_path, const std::string &label) -> bool {
                    std::string low = fpk_path;
                    for (char &c : low)
                        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    if (!seen.insert(low).second)
                        return false;
                    std::vector<uint8_t> fpk_bytes;
                    if (!read_file(files, fpk_path, fpk_bytes))
                        return false;
                    const size_t before = d.animations.size();
                    append_fpk_animations(jnt, fpk_bytes.data(), fpk_bytes.size(), label, skin_joint_nodes, d.joints,
                                          d.animations);
                    return d.animations.size() > before;
                };
                bool found = false;
                found |= try_fpk("data\\motion\\" + stem + "_cf.fpk", stem + "_cf");
                found |= try_fpk("data\\motion\\" + stem + ".fpk", stem);
                if (!found && !base.empty()) {
                    found |= try_fpk("data\\motion\\" + base + "_cf.fpk", base + "_cf");
                    found |= try_fpk("data\\motion\\" + base + ".fpk", base);
                }
                if (!found && !jnt.attribute_name.empty()) {
                    found |= try_fpk("data\\motion\\" + jnt.attribute_name + "_cf.fpk", jnt.attribute_name + "_cf");
                    found |= try_fpk("data\\motion\\" + jnt.attribute_name + ".fpk", jnt.attribute_name);
                }
                if (!found) {
                    try_fpk("data\\nisimori\\" + stem + "_all.fpk", stem + "_all");
                    if (!base.empty())
                        try_fpk("data\\nisimori\\" + base + "_all.fpk", base + "_all");
                }
            }
        }
    }

    for (const zgc::ModelTwinBlock &b : twin.blocks) {
        std::vector<int32_t> list;
        for (uint32_t k = 0; k < b.matrix_index_count && k < zgc::kModelTwinMaxMatrixIndices; k++)
            list.push_back(b.matrix_indices[k] >= 1 && b.matrix_indices[k] <= table ? node[b.matrix_indices[k] - 1u]
                                                                                    : -1);
        /* A rigid block's placement is its disc matrix (part array A); if a rigid block ever named
         * an Array C skin slot (which is identity on disc), keep placement identity (-1). */
        int32_t place = list.empty() ? -1 : list[0];
        if (b.joint_mode == 0 && b.matrix_index_count > 0 && b.matrix_indices[0] >= 1 &&
            b.matrix_indices[0] - 1u >= 2 * parts)
            place = -1;
        d.block_place.push_back(place);
        d.block_joints.push_back(std::move(list));
    }
    d.images.assign(twin.materials.size() * 2, std::string());
    if (!twin.bindings.empty()) {
        const zgc::ModelTwinBinding &binding = twin.bindings[0];
        const std::string set = set_path(files, path, at, file, binding);
        for (size_t i = 0; !set.empty() && i < d.images.size() && i < binding.images.size(); i++) {
            if (binding.images[i] == zgc::kModelTwinImageUnresolved)
                continue;
            char name[ZR_TWIN_IMAGE_NAME_CHARS];
            zr_twin_image_name(static_cast<int>(binding.images[i]), name);
            d.images[i] = zgc::form_picture_uri(path, set, name);
        }
    }
    return d;
}

void put_floats(std::vector<uint8_t> &bytes, size_t at, const float *values, size_t count) {
    if (at + count * 4 <= bytes.size())
        std::memcpy(bytes.data() + at, values, count * 4);
}

bool sphere_holds(const float sphere[4], const float *points, size_t count) {
    for (size_t i = 0; i < count; i++) {
        const double dx = points[i * 4] - sphere[0], dy = points[i * 4 + 1] - sphere[1],
                     dz = points[i * 4 + 2] - sphere[2];
        if (std::sqrt(dx * dx + dy * dy + dz * dz) > sphere[3] + 0.01)
            return false;
    }
    return true;
}

/* The positions of a block in the model's space at rest: a rigid block through its part's matrix. */
std::vector<float> rest_positions(const zgc::ModelTwin &twin, uint32_t b) {
    const zgc::ModelTwinBlock &block = twin.blocks[b];
    std::vector<float> out(twin.positions.begin() + static_cast<std::ptrdiff_t>(block.first_vertex) * 4,
                           twin.positions.begin() +
                               static_cast<std::ptrdiff_t>(block.first_vertex + block.vertex_count) * 4);
    const uint32_t index = block.matrix_index_count ? block.matrix_indices[0] : 0;
    if (block.joint_mode != 0 || index == 0 || index > twin.matrices.size() / 16)
        return out;
    const float *m = &twin.matrices[(index - 1u) * 16ull];
    for (size_t i = 0; i + 3 < out.size(); i += 4) {
        const float x = out[i], y = out[i + 1], z = out[i + 2];
        out[i] = ((x * m[0] + y * m[4]) + z * m[8]) + m[12];
        out[i + 1] = ((x * m[1] + y * m[5]) + z * m[9]) + m[13];
        out[i + 2] = ((x * m[2] + y * m[6]) + z * m[10]) + m[14];
    }
    return out;
}

} // namespace

int export_model_forms(ZfsSystem *files, const std::string &path, const uint8_t *data, size_t size,
                       std::vector<zgc::FormFile> &forms, std::string &error) {
    Located at;
    if (!data || !locate(files, path, data, size, at))
        return 0;
    LexFile file;
    if (!file.parse(data + at.offset, at.length)) {
        error = path + ": the model cannot be read: " + file.error();
        return Z_ERROR_FORMAT;
    }
    zgc::ModelTwin twin;
    if (!model_twin(files, at, file, data + at.offset, twin, error)) {
        error = path + ": " + error;
        return Z_ERROR_FORMAT;
    }
    const zgc::ModelGltfDescription d = describe(files, path, at, file, twin, true);
    zgc::FormFile gltf, bin;
    gltf.name = zgc::model_form_name(at.offset, ".gltf");
    bin.name = zgc::model_form_name(at.offset, ".bin");
    std::string json;
    if (!zgc::write_model_gltf(twin, d, bin.name, json, bin.data, error)) {
        error = path + ": " + error;
        return Z_ERROR_FORMAT;
    }
    gltf.data.assign(json.begin(), json.end());
    forms.push_back(std::move(gltf));
    forms.push_back(std::move(bin));
    return 2;
}

int import_model_forms(ZfsSystem *files, const std::string &path, const uint8_t *data, size_t size,
                       const std::vector<zgc::FormFile> &forms, ModelFormsImport &out, std::string &error,
                       bool rebuild_all, std::vector<ModelFormTwins> *twins) {
    out = ModelFormsImport();
    const zgc::FormFile *model = nullptr;
    uint32_t offset = 0;
    for (const zgc::FormFile &f : forms) {
        uint32_t o = 0;
        if (zgc::model_form_offset(f.name, o) && f.name.find('/') == std::string::npos) {
            if (model) {
                error = "the forms hold two model files, " + model->name + " and " + f.name;
                return Z_ERROR_INVALID_ARGUMENT;
            }
            model = &f;
            offset = o;
        }
    }
    if (!model)
        return Z_ERROR_UNSUPPORTED;
    Located at;
    if (!data || !locate(files, path, data, size, at)) {
        error = path + " holds no model, so " + model->name + " has nothing to replace";
        return Z_ERROR_INVALID_ARGUMENT;
    }
    if (offset != at.offset) {
        error = model->name + ": the model of " + path + " lies at " + std::to_string(at.offset) + ", so its file is " +
                zgc::model_form_name(at.offset, ".gltf");
        return Z_ERROR_INVALID_ARGUMENT;
    }
    LexFile file;
    if (!file.parse(data + at.offset, at.length)) {
        error = path + ": the model cannot be read: " + file.error();
        return Z_ERROR_FORMAT;
    }
    zgc::ModelTwin original;
    if (!model_twin(files, at, file, data + at.offset, original, error)) {
        error = path + ": " + error;
        return Z_ERROR_FORMAT;
    }
    const zgc::ModelGltfDescription d = describe(files, path, at, file, original, false);
    auto resource = [&](const std::string &uri, std::vector<uint8_t> &bytes) {
        for (const zgc::FormFile &f : forms)
            if (f.name == uri) {
                bytes = f.data;
                return true;
            }
        return false;
    };
    zgc::ModelGltfImport imported;
    if (!zgc::read_model_gltf(original, d, model->data.data(), model->data.size(), resource, imported, error,
                              rebuild_all)) {
        error = model->name + ": " + error;
        return Z_ERROR_FORMAT;
    }
    if (twins)
        twins->push_back({model->name, original, imported.twin, imported.rebuilt});
    for (const std::string &note : imported.notes)
        out.notes.push_back(model->name + ": " + note);
    zgc::ModelTwin &twin = imported.twin;
    if (imported.rebuilt.empty() && !imported.materials_changed)
        return Z_OK; /* the file is the export of the twin: nothing changes */

    /* The bounds the game reads from the file hold the new vertices where they held the old ones. */
    std::vector<uint8_t> bytes(data, data + size);
    const uint8_t *lex = data + at.offset;
    const LexHeader &h = file.header();
    bool changed = false;
    std::vector<float> old_rest, new_rest;
    for (uint32_t b = 0; b < original.blocks.size(); b++) {
        const std::vector<float> p = rest_positions(original, b);
        old_rest.insert(old_rest.end(), p.begin(), p.end());
    }
    for (uint32_t b : imported.rebuilt) {
        const LexBlock &block = file.blocks()[b];
        const zgc::ModelTwinBlock &record = twin.blocks[b];
        const size_t base = at.offset + block.file_offset;
        if (std::memcmp(record.box_max, block.box_max, 16) != 0 ||
            std::memcmp(record.box_min, block.box_min, 16) != 0 || std::memcmp(record.sphere, block.sphere, 16) != 0) {
            put_floats(bytes, base + 0x70, record.box_max, 4);
            put_floats(bytes, base + 0x80, record.box_min, 4);
            put_floats(bytes, base + 0x90, record.sphere, 4);
            changed = true;
        }
        const std::vector<float> &spheres = file.sphere_table();
        if (h.sphere_table_offset && spheres.size() >= (b + 1) * 4ull) {
            float sphere[4];
            std::memcpy(sphere, &spheres[b * 4ull], 16);
            const zgc::ModelTwinBlock &before = original.blocks[b];
            const float *old_points = &original.positions[before.first_vertex * 4ull];
            if (sphere_holds(sphere, old_points, before.vertex_count)) {
                float box_max[4] = {-1e30f, -1e30f, -1e30f, 0}, box_min[4] = {1e30f, 1e30f, 1e30f, 0};
                if (zgc::grow_bounds(box_max, box_min, sphere, &twin.positions[record.first_vertex * 4ull],
                                     record.vertex_count)) {
                    put_floats(bytes, at.offset + h.sphere_table_offset + b * 16ull, sphere, 4);
                    changed = true;
                }
            }
        }
        const std::vector<float> p = rest_positions(twin, b);
        new_rest.insert(new_rest.end(), p.begin(), p.end());
    }
    if (zgc::box_holds(h.box_max, h.box_min, old_rest.data(), old_rest.size() / 4) &&
        sphere_holds(h.sphere, old_rest.data(), old_rest.size() / 4) &&
        zgc::grow_bounds(twin.box_max, twin.box_min, twin.sphere, new_rest.data(), new_rest.size() / 4)) {
        put_floats(bytes, at.offset + 0x70, twin.box_max, 4);
        put_floats(bytes, at.offset + 0x80, twin.box_min, 4);
        put_floats(bytes, at.offset + 0x90, twin.sphere, 4);
        changed = true;
    }
    (void)lex;
    if (changed) {
        out.replaced = true;
        out.bytes = std::move(bytes);
        if (!at.effect_file.empty()) {
            /* The recomposed effect file gets a new lookup key from its updated bounds, so register
             * the edited twin under the entry that runtime x1_nml_twin_register_effect_chunk looks up. */
            std::vector<uint8_t> effect_bytes;
            std::vector<std::vector<uint8_t>> split_members;
            std::string why;
            if (read_file(files, at.effect_file, effect_bytes) &&
                zgc::chunk_list_split(effect_bytes.data(), effect_bytes.size(), split_members, why) &&
                at.effect_member >= 0 && static_cast<size_t>(at.effect_member) < split_members.size()) {
                std::vector<zgc::MemberBytes> joined_members;
                joined_members.reserve(split_members.size());
                for (size_t i = 0; i < split_members.size(); i++) {
                    const std::vector<uint8_t> &m =
                        i == static_cast<size_t>(at.effect_member) ? out.bytes : split_members[i];
                    joined_members.push_back({m.data(), m.size()});
                }
                std::vector<uint8_t> joined;
                std::vector<size_t> new_offsets;
                if (zgc::chunk_list_join(effect_bytes.data(), effect_bytes.size(), joined_members, joined, why) &&
                    zgc::chunk_list_offsets(joined.data(), joined.size(), new_offsets, why) &&
                    static_cast<size_t>(at.effect_member) < new_offsets.size()) {
                    const uint64_t new_key = effect_lookup_key(joined.data(), joined.size());
                    const uint32_t new_offset = static_cast<uint32_t>(new_offsets[static_cast<size_t>(at.effect_member)]);
                    at.twin_entry = std::string(kTwinPathPrefix) + effect_chunk_path(new_key, new_offset);
                }
            }
        }
    }

    /* The twin under a key of its own bytes, which the path's entry names. */
    std::vector<uint8_t> written;
    if (!zgc::write_model_twin(twin, written, error)) {
        error = path + ": the edited model makes no sound twin: " + error;
        return Z_ERROR_FORMAT;
    }
    uint8_t key[16];
    zgc::content_key(written.data(), written.size(), key);
    std::memcpy(twin.content_key, key, 16);
    if (!zgc::write_model_twin(twin, written, error))
        return Z_ERROR_FORMAT;
    out.entries.push_back({at.twin_entry, std::vector<uint8_t>(key, key + 16)});
    out.entries.push_back({twin_entry_name(key), std::move(written)});
    return Z_OK;
}

} // namespace x1
