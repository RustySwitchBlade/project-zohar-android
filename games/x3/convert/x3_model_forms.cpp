/* Episode III's models as glTF (x3_model_forms.h). The skeleton and the pictures are described as for
 * Episode II (games/x2/convert/x2_model_forms.cpp): a part node per geometry record, a joint node per
 * joint, and the pictures of the texture set of each part's layer, found by the path entry the render
 * pack's builder wrote for it: <model's name>.txy#<layer> for a loose model, <container>|txy#<layer>
 * for the models of a container. */
#include "x3_model_forms.h"

#include "engine/zgc_texture_twin.h"
#include "engine/zgc_xhr.h"
#include "x3_convert.h"
#include "x3_model_twin.h"
#include "x3_pxy.h"
#include "x3_xc.h"
#include "zohar/zr.h"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

namespace x3 {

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

/* The bytes that hold a path's models and the path of its texture sets without the set: a loose
 * model file itself, or the section "pxy" of a container. False when the path holds no model. */
struct ModelBytes {
    std::vector<uint8_t> payload; /* the unpacked container, empty for a model file */
    const uint8_t *data = nullptr;
    size_t size = 0;
    const uint8_t *xhr_data = nullptr;
    size_t xhr_size = 0;
    std::string textures; /* the path of the texture sets, before "#<set>" */
    std::vector<ModelPlace> places;
};

bool model_bytes(const std::string &path, const uint8_t *data, size_t size, ModelBytes &out) {
    if (!data)
        return false;
    if (lower_ends(path, ".pxy")) {
        out.data = data;
        out.size = size;
        out.textures = path.substr(0, path.size() - 4) + (path[path.size() - 3] == 'P' ? ".TXY" : ".txy");
        model_chain(data, size, out.places);
        return !out.places.empty();
    }
    if (!lower_ends(path, ".chr") && !lower_ends(path, ".wpn") && !lower_ends(path, ".map") &&
        !lower_ends(path, ".bin"))
        return false;
    if (!is_xc(data, size))
        return false;
    std::string why;
    XcHeader header;
    if (!xc_unpack(data, size, out.payload, why, &header))
        return false;
    std::vector<XcSection> sections;
    if (!xc_sections(header, out.payload.data(), out.payload.size(), sections, why))
        return false;
    for (const XcSection &s : sections) {
        if (s.name == "pxy" && s.size != 0) {
            out.data = out.payload.data() + s.offset;
            out.size = s.size;
            out.textures = path + "|txy";
            model_chain(out.data, out.size, out.places);
        } else if (s.name == "xhr" && s.size != 0) {
            out.xhr_data = out.payload.data() + s.offset;
            out.xhr_size = s.size;
        }
    }
    return !out.places.empty();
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

bool model_twin(ZfsSystem *files, const uint8_t *at, size_t size, zgc::PxyFile &file, zgc::ModelTwin &twin,
                std::string &error) {
    ModelTwinResult built;
    if (!build_model_twin(at, size, built, error))
        return false;
    file = built.model;
    std::vector<uint8_t> bytes;
    if (read_file(files, hash_text(built.key), bytes) && zgc::parse_model_twin(bytes.data(), bytes.size(), twin, error))
        return true;
    return zgc::parse_model_twin(built.twin.data(), built.twin.size(), twin, error);
}

zgc::ModelGltfDescription describe(ZfsSystem *files, const std::string &path, const ModelBytes &models,
                                   uint32_t offset, const zgc::PxyFile &file, const zgc::ModelTwin &twin,
                                   bool include_animations) {
    zgc::ModelGltfDescription d;
    d.game = "x3";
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

    /* Reconstruct the skeleton hierarchy from the container's "xhr" section (or a loose .xhr file)
     * and optionally bake animations from the character's paired .sme / .xap motion packs. */
    if (offset == 0 && file.joint_count > 0) {
        std::vector<uint8_t> loose_xhr;
        const uint8_t *xhr_data = models.xhr_data;
        size_t xhr_size = models.xhr_size;
        if (!xhr_data && lower_ends(path, ".pxy")) {
            const std::string xhr_path = path.substr(0, path.size() - 4) + ".xhr";
            if (read_file(files, xhr_path, loose_xhr)) {
                xhr_data = loose_xhr.data();
                xhr_size = loose_xhr.size();
            }
        }
        zgc::XhrFile xhr;
        if (xhr_data && zgc::parse_xhr(xhr_data, xhr_size, zgc::XhrLayout::X3, xhr)) {
            zgc::apply_xhr_parents(xhr, file.joint_count, static_cast<int32_t>(geometries), d.joints);
            if (include_animations) {
                const std::string stem = file_stem(path);
                const std::string base = strip_digits_and_grade(stem, false);
                const std::string base_plain = strip_digits_and_grade(stem, true);
                std::set<std::string> seen;
                auto try_sme = [&](const std::string &sme_path, const std::string &label) -> bool {
                    std::string low = sme_path;
                    for (char &c : low)
                        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    if (!seen.insert(low).second)
                        return false;
                    std::vector<uint8_t> raw, unpacked;
                    if (!read_file(files, sme_path, raw) || !is_xc(raw.data(), raw.size()))
                        return false;
                    std::string why;
                    XcHeader hdr;
                    std::vector<XcSection> secs;
                    if (!xc_unpack(raw.data(), raw.size(), unpacked, why, &hdr) ||
                        !xc_sections(hdr, unpacked.data(), unpacked.size(), secs, why))
                        return false;
                    const size_t before = d.animations.size();
                    for (const XcSection &s : secs) {
                        if (s.name == "xap" && s.size != 0)
                            zgc::append_xap_animations(xhr, unpacked.data() + s.offset, s.size, label, false,
                                                       file.joint_count, static_cast<int32_t>(geometries), d.joints,
                                                       d.animations);
                    }
                    return d.animations.size() > before;
                };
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

                bool found_cf = false;
                found_cf |= try_sme("pac\\cf\\" + stem + ".sme", "cf_" + stem);
                if (!found_cf && !base.empty())
                    found_cf |= try_sme("pac\\cf\\" + base + "00.sme", "cf_" + base + "00");
                if (!found_cf && !base_plain.empty()) {
                    found_cf |= try_sme("pac\\cf\\" + base_plain + "00.sme", "cf_" + base_plain + "00");
                    if (!found_cf)
                        found_cf |= try_sme("pac\\cf\\" + base_plain + "01.sme", "cf_" + base_plain + "01");
                    if (!found_cf)
                        found_cf |= try_sme("pac\\cf\\" + base_plain + ".sme", "cf_" + base_plain);
                }

                bool found_bat = false;
                found_bat |= try_sme("pac\\bat\\" + stem + ".sme", "bat_" + stem);
                if (!found_bat && !base.empty())
                    found_bat |= try_sme("pac\\bat\\" + base + "00.sme", "bat_" + base + "00");
                if (!found_bat && !base_plain.empty()) {
                    found_bat |= try_sme("pac\\bat\\" + base_plain + "00.sme", "bat_" + base_plain + "00");
                    if (!found_bat)
                        found_bat |= try_sme("pac\\bat\\" + base_plain + ".sme", "bat_" + base_plain);
                }

                if (!found_cf && !found_bat) {
                    try_xap("jpg\\mv_" + stem + ".xap", "mv_" + stem);
                    if (!base_plain.empty())
                        try_xap("jpg\\mv_" + base_plain + "00.xap", "mv_" + base_plain + "00");
                }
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
            /* A model of up to 64 joints gets its whole table, a larger one the joints of the part's
             * geometry record, as in Episode II's model library. */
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
    std::map<uint32_t, zgc::TextureTwinView> sets;
    std::map<uint32_t, std::vector<uint8_t>> set_bytes;
    for (size_t b = 0; b < twin.blocks.size(); b++) {
        const int32_t part = b < first_part.size() ? first_part[b] : -1;
        if (part < 0)
            continue;
        const uint32_t layer = file.parts[static_cast<size_t>(part)].layer;
        const std::string set_path = models.textures + "#" + std::to_string(layer);
        if (!sets.count(layer)) {
            std::vector<uint8_t> key;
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

} // namespace

int export_model_forms(ZfsSystem *files, const std::string &path, const uint8_t *data, size_t size,
                       std::vector<zgc::FormFile> &forms, std::string &error) {
    ModelBytes models;
    if (!model_bytes(path, data, size, models))
        return 0;
    int count = 0;
    for (const ModelPlace &place : models.places) {
        const uint8_t *at = models.data + place.offset;
        zgc::PxyFile file;
        zgc::ModelTwin twin;
        if (!model_twin(files, at, models.size - place.offset, file, twin, error)) {
            error = path + "@" + std::to_string(place.offset) + ": " + error;
            return Z_ERROR_FORMAT;
        }
        const uint32_t offset = static_cast<uint32_t>(place.offset);
        const zgc::ModelGltfDescription d = describe(files, path, models, offset, file, twin, true);
        zgc::FormFile gltf, bin;
        gltf.name = zgc::model_form_name(offset, ".gltf");
        bin.name = zgc::model_form_name(offset, ".bin");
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
                       const std::vector<zgc::FormFile> &forms, ModelFormsImport &out, std::string &error) {
    out = ModelFormsImport();
    std::map<uint32_t, const zgc::FormFile *> chosen;
    for (const zgc::FormFile &f : forms) {
        uint32_t o = 0;
        if (zgc::model_form_offset(f.name, o) && f.name.find('/') == std::string::npos) {
            if (chosen.count(o)) {
                error = "the forms hold two files of the model at " + std::to_string(o) + ", " + chosen[o]->name +
                        " and " + f.name;
                return Z_ERROR_INVALID_ARGUMENT;
            }
            chosen[o] = &f;
        }
    }
    if (chosen.empty())
        return Z_ERROR_UNSUPPORTED;
    ModelBytes models;
    model_bytes(path, data, size, models);
    auto resource = [&](const std::string &uri, std::vector<uint8_t> &out_bytes) {
        for (const zgc::FormFile &f : forms)
            if (f.name == uri) {
                out_bytes = f.data;
                return true;
            }
        return false;
    };
    for (const auto &entry : chosen) {
        const uint32_t offset = entry.first;
        const zgc::FormFile &form = *entry.second;
        const ModelPlace *place = nullptr;
        for (const ModelPlace &p : models.places)
            if (p.offset == offset)
                place = &p;
        if (!place) {
            error = form.name + ": " + path + " holds no model at " + std::to_string(offset);
            return Z_ERROR_INVALID_ARGUMENT;
        }
        zgc::PxyFile file;
        zgc::ModelTwin original;
        if (!model_twin(files, models.data + offset, models.size - offset, file, original, error)) {
            error = path + ": " + error;
            return Z_ERROR_FORMAT;
        }
        const zgc::ModelGltfDescription d = describe(files, path, models, offset, file, original, false);
        zgc::ModelGltfImport imported;
        if (!zgc::read_model_gltf(original, d, form.data.data(), form.data.size(), resource, imported, error)) {
            error = form.name + ": " + error;
            return Z_ERROR_FORMAT;
        }
        for (const std::string &note : imported.notes)
            out.notes.push_back(form.name + ": " + note);
        if (imported.rebuilt.empty() && !imported.materials_changed)
            continue;
        zgc::ModelTwin &twin = imported.twin;
        const std::vector<float> &points = twin.positions;
        if (!zgc::box_holds(file.box_max, file.box_min, points.data(), points.size() / 4))
            out.notes.push_back(form.name +
                                ": vertices lie outside the bounds of the model, which the game culls it by and the "
                                "import does not change");
        std::vector<uint8_t> written;
        if (!zgc::write_model_twin(twin, written, error)) {
            error = path + ": the edited model makes no sound twin: " + error;
            return Z_ERROR_FORMAT;
        }
        out.entries.push_back({hash_text(twin.content_key), std::move(written)});
    }
    return Z_OK;
}

} // namespace x3
