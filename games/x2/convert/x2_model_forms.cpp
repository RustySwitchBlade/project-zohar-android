/* Episode II's models as glTF (x2_model_forms.h).
 *
 * Where the models of a path lie: a model file holds its model at the start and a second one where
 * the first says; any other file or member holds models at multiples of 16 bytes, as the render
 * pack's builder finds them (x2_convert.cpp). The game finds a model's twin by the content key of the
 * model's bytes (pxy_content_key), so the twin of an edited model takes that key, and replaces the
 * twin of every model with the same bytes.
 *
 * The skeleton: a part node per geometry record ("part <name>", with its default part matrix) and a
 * joint node per joint ("joint NN", with its default joint matrix). A block is drawn by the geometry
 * record of the first part that draws its mesh: entry 0 of its joint list is that part, entry n + 1
 * joint n of a model of up to 64 joints, or the n-th joint of the record's joint list of a larger one. The pictures are
 * those of the texture file of the model's name, the set of the part's layer (<name>.txy#<layer>). */
#include "x2_model_forms.h"

#include "engine/zgc_font_twin.h"
#include "engine/zgc_texture_twin.h"
#include "engine/zgc_xhr.h"
#include "x2_convert.h"
#include "x2_model_twin.h"
#include "x2_pxy.h"
#include "x2_txy.h"
#include "zohar/zgame.h"
#include "zohar/zr.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

namespace x2 {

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

/* The places of the models of a path's bytes, as the render pack's builder scans them. */
std::vector<size_t> model_offsets(const std::string &path, const uint8_t *data, size_t size) {
    std::vector<size_t> offsets;
    const bool model_file = lower_ends(path, ".pxy");
    /* The files the builder looks into: models and the containers of models (a member of one too). */
    const std::string file = path.substr(0, path.find('#'));
    if (!model_file && !lower_ends(file, ".bin") && !lower_ends(file, ".esd") && !lower_ends(file, ".esp"))
        return offsets;
    for (size_t offset = 0; offset + 16 <= size;) {
        size_t length = 0;
        const uint8_t *at = data + offset;
        if (!is_pxy(at, size - offset, length)) {
            if (model_file)
                break;
            TxyFile textures;
            if (is_txy(at, size - offset, length) && textures.parse(at, length)) {
                offset += (length + 15) & ~static_cast<size_t>(15);
                continue;
            }
            offset += 16;
            continue;
        }
        PxyFile model;
        if (!model.parse(at, size - offset)) {
            if (model_file)
                break;
            offset += 16;
            continue;
        }
        offsets.push_back(offset);
        if (model.second_model_offset)
            offset += model.second_model_offset;
        else if (model_file)
            break;
        else
            offset += (static_cast<size_t>(model.file_size) + 15) & ~static_cast<size_t>(15);
    }
    return offsets;
}

bool model_twin(ZfsSystem *files, const PxyFile &file, const uint8_t *at, zgc::ModelTwin &twin, std::string &error) {
    uint8_t key[16];
    pxy_content_key(at, file.file_size, key);
    std::vector<uint8_t> bytes;
    if (read_file(files, hash_text(key), bytes) && zgc::parse_model_twin(bytes.data(), bytes.size(), twin, error))
        return true;
    return build_model_twin(file, at, twin, error);
}

std::string file_stem(const std::string &path) {
    const size_t slash = path.find_last_of("\\/");
    const size_t start = slash == std::string::npos ? 0 : slash + 1;
    const size_t dot = path.rfind('.');
    if (dot != std::string::npos && dot > start)
        return path.substr(start, dot - start);
    return path.substr(start);
}

std::string strip_digits_and_grade(const std::string &stem, bool strip_grade) {
    size_t end = stem.size();
    while (end > 0 && std::isdigit(static_cast<unsigned char>(stem[end - 1])))
        end--;
    if (strip_grade && end > 1 && (stem[end - 1] == 'H' || stem[end - 1] == 'h' || stem[end - 1] == 'L' ||
                                   stem[end - 1] == 'l'))
        end--;
    return stem.substr(0, end);
}

bool lower_starts(const std::string &text, const char *prefix) {
    const size_t n = std::strlen(prefix);
    if (text.size() < n)
        return false;
    for (size_t i = 0; i < n; i++)
        if (std::tolower(static_cast<unsigned char>(text[i])) != prefix[i])
            return false;
    return true;
}

zgc::ModelGltfDescription describe(ZfsSystem *files, const std::string &path, uint32_t offset, const PxyFile &file,
                                   const zgc::ModelTwin &twin, bool include_animations) {
    zgc::ModelGltfDescription d;
    d.game = "x2";
    d.path = path;
    d.offset = offset;
    const size_t geometries = file.geometry.size();
    for (size_t g = 0; g < geometries; g++) {
        zgc::GltfJoint j;
        char name[64];
        std::snprintf(name, sizeof(name), "part %02zu %s", g, file.geometry[g].name.c_str());
        j.name = name;
        if ((g + 1) * 16 <= file.part_default.size())
            std::memcpy(j.matrix, &file.part_default[g * 16], sizeof(j.matrix));
        d.joints.push_back(j);
    }
    for (uint32_t k = 0; k < file.joint_count; k++) {
        zgc::GltfJoint j;
        char name[32];
        std::snprintf(name, sizeof(name), "joint %02u", k);
        j.name = name;
        if ((k + 1) * 16ull <= file.joint_base.size() &&
            zgc::invert_affine_matrix(&file.joint_base[k * 16ull], j.matrix)) {
            std::memcpy(j.inverse_bind, &file.joint_base[k * 16ull], sizeof(j.inverse_bind));
            j.has_inverse_bind = true;
        } else if ((k + 1) * 16ull <= file.joint_default.size()) {
            std::memcpy(j.matrix, &file.joint_default[k * 16ull], sizeof(j.matrix));
        }
        d.joints.push_back(j);
    }

    /* Reconstruct the skeleton hierarchy from the paired .xhr file when present, and optionally
     * bake animations from the character's paired .xap motion packs. */
    const size_t dot = path.rfind('.');
    if (offset == 0 && file.joint_count > 0 && lower_ends(path, ".pxy") && dot != std::string::npos) {
        std::vector<uint8_t> xhr_bytes;
        const std::string xhr_path = path.substr(0, dot) + (path[dot + 1] == 'P' ? ".XHR" : ".xhr");
        zgc::XhrFile xhr;
        if ((read_file(files, xhr_path, xhr_bytes) ||
             read_file(files, path.substr(0, dot) + ".xhr", xhr_bytes)) &&
            zgc::parse_xhr(xhr_bytes.data(), xhr_bytes.size(), zgc::XhrLayout::X2, xhr)) {
            zgc::apply_xhr_parents(xhr, file.joint_count, static_cast<int32_t>(geometries), d.joints);
            if (include_animations) {
                const std::string stem = file_stem(path);
                const std::string base = strip_digits_and_grade(stem, false);
                const std::string base_plain = strip_digits_and_grade(stem, true);
                std::set<std::string> seen;
                auto try_xap = [&](const std::string &xap_path, const std::string &label) -> bool {
                    std::string low = xap_path;
                    for (char &c : low)
                        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    if (!seen.insert(low).second)
                        return false;
                    std::vector<uint8_t> xap_bytes;
                    if (!read_file(files, xap_path, xap_bytes))
                        return false;
                    const size_t before = d.animations.size();
                    zgc::append_xap_animations(xhr, xap_bytes.data(), xap_bytes.size(), label, false,
                                               file.joint_count, static_cast<int32_t>(geometries), d.joints,
                                               d.animations);
                    return d.animations.size() > before;
                };
                bool found_field = false;
                found_field |= try_xap("motion\\" + stem + ".xap", stem);
                if (!found_field && !base.empty())
                    found_field |= try_xap("motion\\" + base + "00.xap", base + "00");
                if (!found_field && !base_plain.empty()) {
                    found_field |= try_xap("motion\\" + base_plain + "00.xap", base_plain + "00");
                    if (!found_field)
                        found_field |= try_xap("motion\\" + base_plain + ".xap", base_plain);
                }
                bool found_battle = false;
                found_battle |= try_xap("yamamoto\\mot\\" + stem + ".xap", "bat_" + stem);
                if (!found_battle && !base_plain.empty()) {
                    found_battle |= try_xap("yamamoto\\mot\\" + base_plain + "00.xap", "bat_" + base_plain + "00");
                    if (!found_battle && base_plain == "kosmos")
                        found_battle |= try_xap("yamamoto\\mot\\kosm00.xap", "bat_kosm00");
                }
                if (!found_field && !found_battle && lower_starts(path, "model\\char\\"))
                    try_xap("motion\\man.xap", "man");
            }
        }
    }
    std::vector<int32_t> first_part(file.meshes.size(), -1);
    for (size_t p = 0; p < file.parts.size(); p++)
        if (file.parts[p].mesh < first_part.size() && first_part[file.parts[p].mesh] < 0)
            first_part[file.parts[p].mesh] = static_cast<int32_t>(p);
    for (size_t b = 0; b < twin.blocks.size(); b++) {
        std::vector<int32_t> list;
        const int32_t part = b < first_part.size() ? first_part[b] : -1;
        if (part >= 0 && file.parts[static_cast<size_t>(part)].geometry < geometries) {
            const uint32_t g = file.parts[static_cast<size_t>(part)].geometry;
            list.push_back(static_cast<int32_t>(g));
            /* The model library gives a model of up to 64 joints its whole table, a larger one the joints
             * of the part's geometry record (pxy_packet_state.c, x2_pxyUploadBoneMatrices). */
            if (file.joint_count <= 0x40)
                for (uint32_t joint = 0; joint < file.joint_count; joint++)
                    list.push_back(static_cast<int32_t>(geometries + joint));
            else
                for (uint8_t joint : file.geometry[g].joints)
                    list.push_back(joint < file.joint_count ? static_cast<int32_t>(geometries + joint) : -1);
        }
        d.block_place.push_back(list.empty() ? -1 : list[0]);
        d.block_joints.push_back(std::move(list));
    }

    /* The pictures: each material's window among the images of the set of the first block that draws it. */
    d.images.assign(twin.materials.size() * 2, std::string());
    if (!lower_ends(path, ".pxy") || dot == std::string::npos)
        return d;
    const std::string textures = path.substr(0, dot) + (path[dot + 1] == 'P' ? ".TXY" : ".txy");
    std::map<uint32_t, zgc::TextureTwinView> sets;
    std::map<uint32_t, std::vector<uint8_t>> set_bytes;
    for (size_t b = 0; b < twin.blocks.size(); b++) {
        const int32_t part = b < first_part.size() ? first_part[b] : -1;
        if (part < 0)
            continue;
        const uint32_t layer = file.parts[static_cast<size_t>(part)].layer;
        const std::string set_path = textures + "#" + std::to_string(layer);
        if (!sets.count(layer)) {
            std::vector<uint8_t> key, bytes;
            zgc::TextureTwinView view;
            std::string why;
            if (read_file(files, std::string("twin:") + set_path, key) && key.size() == 16 &&
                read_file(files, hash_text(key.data()), set_bytes[layer]) &&
                zgc::parse_texture_twin(set_bytes[layer].data(), set_bytes[layer].size(), view, why))
                sets[layer] = view;
            else
                sets[layer] = zgc::TextureTwinView();
        }
        const zgc::TextureTwinView &view = sets[layer];
        const zgc::ModelTwinBlock &block = twin.blocks[b];
        for (uint32_t r = 0; r < block.run_count; r++) {
            const uint32_t m = twin.runs[block.first_run + r].material;
            for (int which = 0; which < 2; which++) {
                std::string &uri = d.images[m * 2ull + static_cast<size_t>(which)];
                zgc::TextureWindow window;
                const zgc::ModelTwinTexture &t = which ? twin.materials[m].reflection : twin.materials[m].texture;
                if (!uri.empty() || !zgc::model_texture_window(t, window))
                    continue;
                for (size_t i = 0; i < view.images.size(); i++)
                    if (zgc::texture_window_equal(view.images[i].window, window)) {
                        char name[ZR_TWIN_IMAGE_NAME_CHARS];
                        zr_twin_image_name(static_cast<int>(i), name);
                        uri = zgc::form_picture_uri(path, set_path, name);
                        break;
                    }
            }
        }
    }
    return d;
}

void put_floats(std::vector<uint8_t> &bytes, size_t at, const float *values, size_t count) {
    if (at + count * 4 <= bytes.size())
        std::memcpy(bytes.data() + at, values, count * 4);
}

uint32_t get_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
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

} // namespace

int export_model_forms(ZfsSystem *files, const std::string &path, const uint8_t *data, size_t size,
                       std::vector<zgc::FormFile> &forms, std::string &error) {
    if (!data)
        return 0;
    int count = 0;
    for (size_t offset : model_offsets(path, data, size)) {
        PxyFile file;
        const uint8_t *at = data + offset;
        if (!file.parse(at, size - offset))
            continue;
        zgc::ModelTwin twin;
        if (!model_twin(files, file, at, twin, error)) {
            error = path + "@" + std::to_string(offset) + ": " + error;
            return Z_ERROR_FORMAT;
        }
        const zgc::ModelGltfDescription d = describe(files, path, static_cast<uint32_t>(offset), file, twin, true);
        zgc::FormFile gltf, bin;
        gltf.name = zgc::model_form_name(static_cast<uint32_t>(offset), ".gltf");
        bin.name = zgc::model_form_name(static_cast<uint32_t>(offset), ".bin");
        std::string json;
        if (!zgc::write_model_gltf(twin, d, bin.name, json, bin.data, error)) {
            error = path + "@" + std::to_string(offset) + ": " + error;
            return Z_ERROR_FORMAT;
        }
        gltf.data.assign(json.begin(), json.end());
        forms.push_back(std::move(gltf));
        forms.push_back(std::move(bin));
        count += 2;
    }
    return count;
}

int import_model_forms(ZfsSystem *files, const std::string &path, const uint8_t *data, size_t size,
                       const std::vector<zgc::FormFile> &forms, ModelFormsImport &out, std::string &error,
                       bool rebuild_all, std::vector<ModelFormTwins> *twins) {
    out = ModelFormsImport();
    std::map<uint32_t, const zgc::FormFile *> models;
    for (const zgc::FormFile &f : forms) {
        uint32_t o = 0;
        if (zgc::model_form_offset(f.name, o) && f.name.find('/') == std::string::npos) {
            if (models.count(o)) {
                error = "the forms hold two files of the model at " + std::to_string(o) + ", " + models[o]->name +
                        " and " + f.name;
                return Z_ERROR_INVALID_ARGUMENT;
            }
            models[o] = &f;
        }
    }
    if (models.empty())
        return Z_ERROR_UNSUPPORTED;
    const std::vector<size_t> offsets = data ? model_offsets(path, data, size) : std::vector<size_t>();
    std::vector<uint8_t> bytes(data, data + size);
    bool changed = false;
    auto resource = [&](const std::string &uri, std::vector<uint8_t> &out_bytes) {
        for (const zgc::FormFile &f : forms)
            if (f.name == uri) {
                out_bytes = f.data;
                return true;
            }
        return false;
    };
    for (const auto &entry : models) {
        const uint32_t offset = entry.first;
        const zgc::FormFile &form = *entry.second;
        if (std::find(offsets.begin(), offsets.end(), static_cast<size_t>(offset)) == offsets.end()) {
            error = form.name + ": " + path + " holds no model at " + std::to_string(offset);
            return Z_ERROR_INVALID_ARGUMENT;
        }
        PxyFile file;
        const uint8_t *at = data + offset;
        if (!file.parse(at, size - offset)) {
            error = path + ": the model cannot be read: " + file.error();
            return Z_ERROR_FORMAT;
        }
        zgc::ModelTwin original;
        if (!model_twin(files, file, at, original, error)) {
            error = path + ": " + error;
            return Z_ERROR_FORMAT;
        }
        const zgc::ModelGltfDescription d = describe(files, path, offset, file, original, false);
        zgc::ModelGltfImport imported;
        if (!zgc::read_model_gltf(original, d, form.data.data(), form.data.size(), resource, imported, error,
                                  rebuild_all)) {
            error = form.name + ": " + error;
            return Z_ERROR_FORMAT;
        }
        if (twins)
            twins->push_back({form.name, original, imported.twin, imported.rebuilt});
        for (const std::string &note : imported.notes)
            out.notes.push_back(form.name + ": " + note);
        if (imported.rebuilt.empty() && !imported.materials_changed)
            continue;
        zgc::ModelTwin &twin = imported.twin;

        /* The bounds the game reads: of each part that draws a rebuilt mesh, of the mesh entry and of the header. */
        const uint32_t part_offset = get_u32(at + 0x40), mesh_offset = get_u32(at + 0x3c);
        std::vector<float> old_all(original.positions), new_all(twin.positions);
        for (uint32_t b : imported.rebuilt) {
            const zgc::ModelTwinBlock &before = original.blocks[b], &after = twin.blocks[b];
            const float *old_points = &original.positions[before.first_vertex * 4ull];
            const float *new_points = &twin.positions[after.first_vertex * 4ull];
            for (size_t p = 0; p < file.parts.size(); p++) {
                PxyPart part = file.parts[p];
                if (part.mesh != b ||
                    !zgc::box_holds(part.bounds_max, part.bounds_min, old_points, before.vertex_count))
                    continue;
                float *sphere = sphere_holds(part.sphere, old_points, before.vertex_count) ? part.sphere : nullptr;
                if (zgc::grow_bounds(part.bounds_max, part.bounds_min, sphere, new_points, after.vertex_count)) {
                    const size_t r = offset + part_offset + p * 0x60;
                    put_floats(bytes, r + 0x20, part.bounds_min, 4);
                    put_floats(bytes, r + 0x30, part.bounds_max, 4);
                    put_floats(bytes, r + 0x40, part.sphere, 4);
                    changed = true;
                }
            }
            if (b < file.meshes.size()) {
                float sphere[4];
                std::memcpy(sphere, file.meshes[b].sphere, 16);
                float box_max[4] = {-1e30f, -1e30f, -1e30f, 0}, box_min[4] = {1e30f, 1e30f, 1e30f, 0};
                if (sphere_holds(sphere, old_points, before.vertex_count) &&
                    zgc::grow_bounds(box_max, box_min, sphere, new_points, after.vertex_count)) {
                    put_floats(bytes, offset + mesh_offset + b * 0x20ull + 0x10, sphere, 4);
                    std::memcpy(twin.blocks[b].sphere, sphere, 16);
                    changed = true;
                }
            }
        }
        if (zgc::box_holds(file.box_max, file.box_min, old_all.data(), old_all.size() / 4)) {
            float *sphere = sphere_holds(file.sphere, old_all.data(), old_all.size() / 4) ? twin.sphere : nullptr;
            if (zgc::grow_bounds(twin.box_max, twin.box_min, sphere, new_all.data(), new_all.size() / 4)) {
                put_floats(bytes, offset + 0x80, twin.sphere, 4);
                put_floats(bytes, offset + 0x90, twin.box_min, 4);
                put_floats(bytes, offset + 0xa0, twin.box_max, 4);
                changed = true;
            }
        }
        std::vector<uint8_t> written;
        if (!zgc::write_model_twin(twin, written, error)) {
            error = path + ": the edited model makes no sound twin: " + error;
            return Z_ERROR_FORMAT;
        }
        out.entries.push_back({hash_text(twin.content_key), std::move(written)});
    }
    if (changed) {
        out.replaced = true;
        out.bytes = std::move(bytes);
    }
    return Z_OK;
}

} // namespace x2
