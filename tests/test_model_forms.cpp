/* The models of all three games as glTF, their editable form (engine/zgc_model_gltf.h,
 * games/x1/convert/x1_model_forms.h, games/x2/convert/x2_model_forms.h,
 * games/x3/convert/x3_model_forms.h), on the user's converted data:
 *
 *   - every model of the packs (model files, the second models of Episode II's and Episode III's
 *     files, the models inside containers and their members, the model chunks of effect files) is
 *     exported through the game's export_forms; the unedited export imports back to the twin the
 *     game draws, byte for byte, and gives no entries;
 *   - the same export with every block built from the file (rebuild_all) draws the same: in each
 *     block the same triangles with the same material, positions, texture coordinates, unit
 *     normals, colours, normal indices and joints with their weights (face normals are computed
 *     from the triangles and only counted);
 *   - an edited model (the vertices of its largest block moved and a triangle added) imports to a
 *     twin with that block's triangles and one more, and a mod with its forms gets the twin into the
 *     generated layer, found by the lookup the game makes. The mod is left in the output folder.
 *
 *   test_model_forms <output folder>
 *
 * A game whose packs are absent is skipped; with none, the test exits with 77. */
#include "x1_convert.h"
#include "x1_model_forms.h"
#include "x2_convert.h"
#include "x2_model_forms.h"
#include "x3_convert.h"
#include "x3_model_forms.h"
#include "x3_model_twin.h"
#include "x3_pxy.h"
#include "x3_xc.h"

#include "engine/zgc_json.h"
#include "engine/zgc_model_gltf.h"
#include "engine/zgc_model_twin.h"
#include "ztest.h"
#include "zohar/zfs.h"
#include "zohar/zgame.h"
#include "zohar/zlog.h"
#include "zohar/zmod.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

#ifndef ZOHAR_X1_DATA_DIR
#define ZOHAR_X1_DATA_DIR "out/x1"
#endif
#ifndef ZOHAR_X2_DATA_DIR
#define ZOHAR_X2_DATA_DIR "out/x2"
#endif
#ifndef ZOHAR_X3_DATA_DIR
#define ZOHAR_X3_DATA_DIR "out/x3"
#endif

extern "C" const ZGameModding x3_game_modding;

namespace fs = std::filesystem;

namespace {

struct TwinPair {
    zgc::ModelTwin first, second;
    std::vector<uint32_t> block_joint_limit;
};

using ImportFn = std::function<int(ZfsSystem *, const std::string &, const uint8_t *, size_t,
                                   const std::vector<zgc::FormFile> &, bool, std::vector<TwinPair> &,
                                   std::vector<std::pair<std::string, std::vector<uint8_t>>> &, bool &,
                                   std::vector<uint8_t> &, std::string &)>;

struct Game {
    const char *id;
    std::string folder;
    std::vector<std::string> packs; /* the game's packs, render last */
    const ZGameModding *modding;
    ImportFn import;
};

int x1_import(ZfsSystem *files, const std::string &path, const uint8_t *data, size_t size,
              const std::vector<zgc::FormFile> &forms, bool rebuild, std::vector<TwinPair> &twins,
              std::vector<std::pair<std::string, std::vector<uint8_t>>> &entries, bool &replaced,
              std::vector<uint8_t> &bytes, std::string &error) {
    x1::ModelFormsImport out;
    std::vector<x1::ModelFormTwins> list;
    const int r = x1::import_model_forms(files, path, data, size, forms, out, error, rebuild, &list);
    for (auto &t : list)
        twins.push_back({std::move(t.original), std::move(t.imported), {}});
    entries = std::move(out.entries);
    replaced = out.replaced;
    bytes = std::move(out.bytes);
    return r;
}

int x2_import(ZfsSystem *files, const std::string &path, const uint8_t *data, size_t size,
              const std::vector<zgc::FormFile> &forms, bool rebuild, std::vector<TwinPair> &twins,
              std::vector<std::pair<std::string, std::vector<uint8_t>>> &entries, bool &replaced,
              std::vector<uint8_t> &bytes, std::string &error) {
    x2::ModelFormsImport out;
    std::vector<x2::ModelFormTwins> list;
    const int r = x2::import_model_forms(files, path, data, size, forms, out, error, rebuild, &list);
    for (auto &t : list)
        twins.push_back({std::move(t.original), std::move(t.imported), {}});
    entries = std::move(out.entries);
    replaced = out.replaced;
    bytes = std::move(out.bytes);
    return r;
}

void take_form(void *user, const char *name, const void *data, size_t size) {
    zgc::FormFile f;
    f.name = name;
    f.data.assign(static_cast<const uint8_t *>(data), static_cast<const uint8_t *>(data) + size);
    static_cast<std::vector<zgc::FormFile> *>(user)->push_back(std::move(f));
}

struct Members {
    std::vector<std::vector<uint8_t>> list;
};

void take_member(void *user, int index, const void *data, size_t size) {
    Members &m = *static_cast<Members *>(user);
    if (static_cast<size_t>(index) >= m.list.size())
        m.list.resize(static_cast<size_t>(index) + 1);
    m.list[static_cast<size_t>(index)].assign(static_cast<const uint8_t *>(data),
                                              static_cast<const uint8_t *>(data) + size);
}

bool lower_ends(const std::string &text, const char *suffix) {
    const size_t n = std::strlen(suffix);
    if (text.size() < n)
        return false;
    for (size_t i = 0; i < n; i++)
        if (std::tolower(static_cast<unsigned char>(text[text.size() - n + i])) != suffix[i])
            return false;
    return true;
}

bool read_file(ZfsSystem *files, const std::string &key, std::vector<uint8_t> &data) {
    ZfsFile *f = zfs_open(files, key.c_str());
    if (!f)
        return false;
    data.resize(static_cast<size_t>(zfs_size(f)));
    const bool ok = zfs_read(f, 0, data.data(), static_cast<int64_t>(data.size())) == Z_OK;
    zfs_close(f);
    return ok;
}

bool x3_model_bytes(const std::string &path, const uint8_t *data, size_t size, std::vector<uint8_t> &payload,
                    const uint8_t *&out_data, size_t &out_size, std::vector<x3::ModelPlace> &places) {
    out_data = nullptr;
    out_size = 0;
    places.clear();
    if (!data)
        return false;
    if (lower_ends(path, ".pxy")) {
        out_data = data;
        out_size = size;
        x3::model_chain(data, size, places);
        return !places.empty();
    }
    if (!lower_ends(path, ".chr") && !lower_ends(path, ".wpn") && !lower_ends(path, ".map") &&
        !lower_ends(path, ".bin"))
        return false;
    if (!x3::is_xc(data, size))
        return false;
    std::string why;
    x3::XcHeader header;
    if (!x3::xc_unpack(data, size, payload, why, &header))
        return false;
    std::vector<x3::XcSection> sections;
    if (!x3::xc_sections(header, payload.data(), payload.size(), sections, why))
        return false;
    for (const x3::XcSection &s : sections)
        if (s.name == "pxy" && s.size != 0) {
            out_data = payload.data() + s.offset;
            out_size = s.size;
            x3::model_chain(out_data, out_size, places);
            return !places.empty();
        }
    return false;
}

zgc::ModelGltfDescription x3_describe(const std::string &path, uint32_t offset, const zgc::PxyFile &file,
                                      const zgc::ModelTwin &twin) {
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
        if ((k + 1) * 16ull <= file.joint_default.size())
            std::memcpy(j.matrix, &file.joint_default[k * 16ull], sizeof(j.matrix));
        d.joints.push_back(j);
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
    return d;
}

int x3_import(ZfsSystem *files, const std::string &path, const uint8_t *data, size_t size,
              const std::vector<zgc::FormFile> &forms, bool rebuild, std::vector<TwinPair> &twins,
              std::vector<std::pair<std::string, std::vector<uint8_t>>> &entries, bool &replaced,
              std::vector<uint8_t> &bytes, std::string &error) {
    replaced = false;
    bytes.clear();
    entries.clear();
    if (!rebuild) {
        x3::ModelFormsImport out;
        const int r = x3::import_model_forms(files, path, data, size, forms, out, error);
        if (r != Z_OK)
            return r;
        entries = std::move(out.entries);
    }
    std::map<uint32_t, const zgc::FormFile *> chosen;
    for (const zgc::FormFile &f : forms) {
        uint32_t o = 0;
        if (zgc::model_form_offset(f.name, o) && f.name.find('/') == std::string::npos)
            chosen[o] = &f;
    }
    if (chosen.empty())
        return Z_ERROR_UNSUPPORTED;
    std::vector<uint8_t> payload;
    const uint8_t *model_data = nullptr;
    size_t model_size = 0;
    std::vector<x3::ModelPlace> places;
    if (!x3_model_bytes(path, data, size, payload, model_data, model_size, places)) {
        error = path + ": holds no model";
        return Z_ERROR_FORMAT;
    }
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
        x3::ModelTwinResult built;
        if (!x3::build_model_twin(model_data + offset, model_size - offset, built, error))
            return Z_ERROR_FORMAT;
        zgc::ModelTwin original;
        std::vector<uint8_t> twin_bytes;
        if (!(read_file(files, x3::hash_text(built.key), twin_bytes) &&
              zgc::parse_model_twin(twin_bytes.data(), twin_bytes.size(), original, error)) &&
            !zgc::parse_model_twin(built.twin.data(), built.twin.size(), original, error))
            return Z_ERROR_FORMAT;
        const zgc::ModelGltfDescription d = x3_describe(path, offset, built.model, original);
        zgc::ModelGltfImport imported;
        if (!zgc::read_model_gltf(original, d, form.data.data(), form.data.size(), resource, imported, error, rebuild))
            return Z_ERROR_FORMAT;
        std::vector<uint32_t> joint_limit;
        joint_limit.reserve(d.block_joints.size());
        for (const auto &list : d.block_joints)
            joint_limit.push_back(static_cast<uint32_t>(list.size()));
        twins.push_back({std::move(original), std::move(imported.twin), std::move(joint_limit)});
    }
    return Z_OK;
}

void write_file(const fs::path &path, const void *data, size_t size) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary).write(static_cast<const char *>(data), static_cast<std::streamsize>(size));
}

std::string mod_file(const std::string &key) {
    /* The place of a key in the layout of a mod folder (zmod.h). */
    char place[1024];
    zmod_path_of_key(key.c_str(), 0, place, sizeof(place));
    return place;
}

ZfsSystem *open_game(const Game &g) {
    ZfsSystem *files = zfs_create(1);
    for (const std::string &pack : g.packs)
        if (fs::exists(g.folder + "/" + pack))
            zfs_mount_pack(files, (g.folder + "/" + pack).c_str(), 0, nullptr);
    zfs_set_disc(files, ZFS_DISC_ALL);
    return files;
}

/* ---- What the renderer draws of a block ---- */

struct Corner {
    float p[3], s, t, n[3], c[4];
    int normal_index = -1;
    std::vector<std::pair<int, float>> joints;
};
struct Triangle {
    uint32_t material = 0;
    Corner corner[3];
};

void unit(const float *in, float *out) {
    double x = in[0], y = in[1], z = in[2];
    double big = std::max(std::fabs(x), std::max(std::fabs(y), std::fabs(z)));
    if (!(big > 0.0) || !std::isfinite(big)) {
        out[0] = out[1] = 0.0f;
        out[2] = 1.0f;
        return;
    }
    x /= big;
    y /= big;
    z /= big;
    const double l = std::sqrt(x * x + y * y + z * z);
    out[0] = static_cast<float>(x / l);
    out[1] = static_cast<float>(y / l);
    out[2] = static_cast<float>(z / l);
}

Corner corner_of(const zgc::ModelTwin &t, const zgc::ModelTwinBlock &b, uint32_t g, uint32_t joint_limit = 0) {
    Corner c{};
    const uint32_t l = g - b.first_vertex;
    std::memcpy(c.p, &t.positions[g * 4ull], 12);
    c.s = t.positions[g * 4ull + 3];
    c.t = t.tex_t[g];
    if (b.arrays & zgc::kModelTwinNormals)
        unit(&t.normals[(b.first[0] + l) * 3ull], c.n);
    if (b.arrays & zgc::kModelTwinFloatColors)
        for (int k = 0; k < 4; k++)
            c.c[k] = std::min(255.0f, std::max(0.0f, t.colors_float[(b.first[1] + l) * 4ull + k]));
    else if (b.arrays & zgc::kModelTwinByteColors)
        for (int k = 0; k < 4; k++)
            c.c[k] = t.colors_byte[(b.first[2] + l) * 4ull + k];
    if (b.arrays & zgc::kModelTwinNormalIndices)
        c.normal_index = t.normal_indices[b.first[3] + l];
    if (b.arrays & zgc::kModelTwinSkin) {
        const uint32_t limit = b.joint_mode == 1 ? 1 : b.joint_mode == 2 ? 2 : 4;
        for (uint32_t k = 0; k < limit; k++) {
            const uint8_t index = t.joint_indices[(b.first[5] + l) * 4ull + k];
            if (index == 0xFF) {
                if (b.joint_mode == 4)
                    break;
                continue;
            }
            if (joint_limit != 0 && index >= joint_limit)
                continue;
            const float w = b.joint_mode == 1 ? 1.0f : t.joint_weights[(b.first[6] + l) * 4ull + k];
            if (w > 0.0f)
                c.joints.push_back({index, w});
        }
        float sum = 0.0f;
        for (auto &j : c.joints)
            sum += j.second;
        for (auto &j : c.joints)
            j.second /= sum > 0.0f ? sum : 1.0f;
        if (c.joints.empty())
            c.joints.push_back({0, 1.0f});
        std::sort(c.joints.begin(), c.joints.end());
    }
    return c;
}

std::vector<Triangle> triangles(const zgc::ModelTwin &t, uint32_t block, uint32_t joint_limit = 0) {
    const zgc::ModelTwinBlock &b = t.blocks[block];
    std::vector<Triangle> list;
    for (uint32_t r = 0; r < b.run_count; r++) {
        const zgc::ModelTwinRun &run = t.runs[b.first_run + r];
        for (uint32_t i = 2; i < run.vertex_count; i++) {
            uint32_t a = run.first_vertex + i - 2, c = run.first_vertex + i - 1;
            if (i & 1)
                std::swap(a, c);
            Triangle tri;
            tri.material = run.material;
            tri.corner[0] = corner_of(t, b, a, joint_limit);
            tri.corner[1] = corner_of(t, b, c, joint_limit);
            tri.corner[2] = corner_of(t, b, run.first_vertex + i, joint_limit);
            /* The corner with the smallest position first, the winding kept. */
            int first = 0;
            for (int k = 1; k < 3; k++)
                if (std::lexicographical_compare(tri.corner[k].p, tri.corner[k].p + 3, tri.corner[first].p,
                                                 tri.corner[first].p + 3))
                    first = k;
            std::rotate(tri.corner, tri.corner + first, tri.corner + 3);
            list.push_back(tri);
        }
    }
    std::sort(list.begin(), list.end(), [](const Triangle &x, const Triangle &y) {
        for (int k = 0; k < 3; k++)
            for (int a = 0; a < 3; a++)
                if (x.corner[k].p[a] != y.corner[k].p[a])
                    return x.corner[k].p[a] < y.corner[k].p[a];
        return x.material < y.material;
    });
    return list;
}

bool near(float a, float b, float tolerance) {
    return std::fabs(a - b) <= tolerance * std::max(1.0f, std::fabs(a)) || (a != a && b != b);
}

bool same_corner(const Corner &a, const Corner &b) {
    for (int k = 0; k < 3; k++)
        if (std::memcmp(&a.p[k], &b.p[k], 4) != 0 || !near(a.n[k], b.n[k], 1e-4f))
            return false;
    if (!near(a.s, b.s, 1e-4f) || !near(a.t, b.t, 1e-4f) || a.normal_index != b.normal_index)
        return false;
    for (int k = 0; k < 4; k++)
        if (!(std::fabs(a.c[k] - b.c[k]) <= 0.01f))
            return false;
    if (a.joints.size() != b.joints.size())
        return false;
    for (size_t k = 0; k < a.joints.size(); k++)
        if (a.joints[k].first != b.joints[k].first || !near(a.joints[k].second, b.joints[k].second, 1e-3f))
            return false;
    return true;
}

bool same_triangle(const Triangle &a, const Triangle &b) {
    return a.material == b.material && same_corner(a.corner[0], b.corner[0]) && same_corner(a.corner[1], b.corner[1]) &&
           same_corner(a.corner[2], b.corner[2]);
}

/* Whether two lists of triangles are the same, each triangle of one matched once in the other. */
bool same_triangles(const std::vector<Triangle> &a, const std::vector<Triangle> &b) {
    if (a.size() != b.size())
        return false;
    std::vector<bool> used(b.size(), false);
    size_t start = 0;
    for (const Triangle &x : a) {
        bool found = false;
        while (start < b.size() && used[start])
            start++;
        for (size_t k = start; k < b.size(); k++) {
            if (used[k])
                continue;
            if (std::memcmp(b[k].corner[0].p, x.corner[0].p, 12) != 0 && k > start + 64)
                break;
            if (same_triangle(x, b[k])) {
                used[k] = true;
                found = true;
                break;
            }
        }
        if (!found) {
            if (std::getenv("MODEL_FORMS_DEBUG")) {
                auto show = [](const char *what, const Triangle &t) {
                    std::printf("   %s m%u", what, t.material);
                    for (const Corner &c : t.corner)
                        std::printf(" [p %g %g %g st %g %g n %g %g %g c %g %g %g %g ni %d j%zu]", c.p[0], c.p[1],
                                    c.p[2], c.s, c.t, c.n[0], c.n[1], c.n[2], c.c[0], c.c[1], c.c[2], c.c[3],
                                    c.normal_index, c.joints.size());
                    std::printf("\n");
                };
                show("missing", x);
                for (size_t k = 0; k < b.size(); k++)
                    if (std::memcmp(b[k].corner[0].p, x.corner[0].p, 12) == 0)
                        show("beside ", b[k]);
            }
            return false;
        }
    }
    return true;
}

/* ---- Every model of a game ---- */

void round_trips(const Game &g) {
    ZfsSystem *files = open_game(g);
    uint64_t paths = 0, models = 0, blocks = 0, kept = 0, rebuilt_same = 0, triangles_total = 0, gltf_bytes = 0;
    std::vector<std::string> failed;
    auto check = [&](const std::string &path, const std::vector<uint8_t> &data) {
        std::vector<zgc::FormFile> forms;
        char error[512] = "";
        const int n = g.modding->export_forms(files, path.c_str(), data.data(), data.size(), take_form, &forms, error,
                                              sizeof(error));
        if (n < 0) {
            failed.push_back(path + ": export: " + error);
            return;
        }
        /* Only the paths that hold models: the other forms are checked by their own tests. */
        uint32_t offset = 0;
        if (n == 0 || std::none_of(forms.begin(), forms.end(),
                                   [&](const zgc::FormFile &f) { return zgc::model_form_offset(f.name, offset); }))
            return;
        paths++;
        for (const zgc::FormFile &f : forms)
            if (f.name.rfind("model", 0) == 0)
                gltf_bytes += f.data.size();
        std::vector<TwinPair> twins;
        std::vector<std::pair<std::string, std::vector<uint8_t>>> entries;
        bool replaced = false;
        std::vector<uint8_t> bytes;
        std::string why;
        /* Unedited: the twin back byte for byte, nothing written. */
        if (g.import(files, path, data.data(), data.size(), forms, false, twins, entries, replaced, bytes, why) !=
            Z_OK) {
            failed.push_back(path + ": import: " + why);
            return;
        }
        if (!entries.empty() || replaced)
            failed.push_back(path + ": the unedited forms give entries");
        for (auto &pair : twins) {
            models++;
            std::vector<uint8_t> a, b;
            if (!zgc::write_model_twin(pair.first, a, why) || !zgc::write_model_twin(pair.second, b, why) || a != b)
                failed.push_back(path + ": the unedited import differs from the twin");
            else
                kept++;
        }
        /* Every block built from the file: the same triangles. */
        twins.clear();
        if (g.import(files, path, data.data(), data.size(), forms, true, twins, entries, replaced, bytes, why) !=
            Z_OK) {
            failed.push_back(path + ": building: " + why);
            return;
        }
        for (auto &pair : twins) {
            const zgc::ModelTwin &original = pair.first, &built = pair.second;
            if (original.blocks.size() != built.blocks.size()) {
                failed.push_back(path + ": the built twin has other blocks");
                continue;
            }
            bool same = true;
            for (uint32_t b = 0; b < original.blocks.size(); b++) {
                blocks++;
                if (original.blocks[b].arrays & zgc::kModelTwinMorph)
                    continue; /* kept: shape targets are not built */
                const uint32_t jl = b < pair.block_joint_limit.size() ? pair.block_joint_limit[b] : 0;
                const std::vector<Triangle> x = triangles(original, b, jl), y = triangles(built, b, jl);
                triangles_total += x.size();
                if (!same_triangles(x, y)) {
                    same = false;
                    failed.push_back(path + ": block " + std::to_string(b) + " (" + original.blocks[b].name +
                                     ") draws other triangles when built (" + std::to_string(x.size()) + " and " +
                                     std::to_string(y.size()) + ")");
                    break;
                }
            }
            rebuilt_same += same ? 1 : 0;
        }
    };
    for (const std::string &pack_name : g.packs) {
        if (pack_name.rfind("render", 0) == 0)
            continue;
        int error = 0;
        ZpkPack *pack = zpk_open((g.folder + "/" + pack_name).c_str(), &error);
        if (!pack)
            continue;
        for (uint64_t i = 0, n = zpk_entry_count(pack); i < n; i++) {
            ZpkEntryInfo info;
            if (zpk_entry_info(pack, i, &info) != Z_OK)
                continue;
            const std::string path = info.key;
            const bool x1 = std::strcmp(g.id, "x1") == 0, x3 = std::strcmp(g.id, "x3") == 0;
            const bool container = !x3 && g.modding->is_container(path.c_str());
            const bool wanted =
                container || (x1 ? lower_ends(path, ".lex")
                                 : x3 ? lower_ends(path, ".pxy") || lower_ends(path, ".chr") ||
                                            lower_ends(path, ".wpn") || lower_ends(path, ".map") ||
                                            lower_ends(path, ".bin")
                                      : lower_ends(path, ".pxy") || lower_ends(path, ".bin"));
            if (!wanted)
                continue;
            std::vector<uint8_t> data(static_cast<size_t>(info.size));
            if (zpk_read(pack, i, 0, data.data(), data.size()) != Z_OK)
                continue;
            if (!container) {
                check(path, data);
                continue;
            }
            Members m;
            char why[256] = "";
            if (g.modding->split(path.c_str(), data.data(), data.size(), take_member, &m, why, sizeof(why)) < 0)
                continue;
            for (size_t k = 0; k < m.list.size(); k++)
                check(path + "#" + std::to_string(k), m.list[k]);
        }
        zpk_close(pack);
    }
    std::printf("%s: %llu paths with models, %llu models (%.1f MB of glTF): %llu imported back byte for byte; with "
                "every block built from the file, %llu draw the same (%llu blocks, %llu triangles)\n",
                g.id, static_cast<unsigned long long>(paths), static_cast<unsigned long long>(models),
                static_cast<double>(gltf_bytes) / 1e6, static_cast<unsigned long long>(kept),
                static_cast<unsigned long long>(rebuilt_same), static_cast<unsigned long long>(blocks),
                static_cast<unsigned long long>(triangles_total));
    for (size_t k = 0; k < failed.size() && k < 20; k++)
        std::printf("  failed: %s\n", failed[k].c_str());
    ZTEST_CHECK(models > 0);
    ZTEST_CHECK_EQ(failed.size(), 0);
    ZTEST_CHECK_EQ(kept, models);
    ZTEST_CHECK_EQ(rebuilt_same, models);
    zfs_destroy(files);
}

/* ---- An edited model ---- */

/* Moves the vertices of the largest primitive of a block (of the file with -1) away from their centre
 * by half again, shears them (the second coordinate grows by half the first's distance from the
 * centre) and adds a triangle between three of its vertices far apart. Returns the block it changed,
 * -1 for none. */
int edit_gltf(std::vector<zgc::FormFile> &forms, const std::string &gltf_name, const std::string &bin_name,
              int only_block) {
    zgc::FormFile *gltf = nullptr, *bin = nullptr;
    for (zgc::FormFile &f : forms) {
        if (f.name == gltf_name)
            gltf = &f;
        if (f.name == bin_name)
            bin = &f;
    }
    zgc::JsonValue root;
    std::string why;
    if (!gltf || !bin ||
        !zgc::json_parse(reinterpret_cast<const char *>(gltf->data.data()), gltf->data.size(), root, why))
        return -1;
    zgc::JsonValue *meshes = nullptr, *accessors = nullptr, *views = nullptr, *buffers = nullptr;
    for (size_t i = 0; i < root.names.size(); i++) {
        if (root.names[i] == "meshes")
            meshes = &root.values[i];
        if (root.names[i] == "accessors")
            accessors = &root.values[i];
        if (root.names[i] == "bufferViews")
            views = &root.values[i];
        if (root.names[i] == "buffers")
            buffers = &root.values[i];
    }
    if (!meshes || !accessors || !views || !buffers)
        return -1;
    /* The primitive with the most vertices. */
    zgc::JsonValue *best = nullptr;
    double best_count = 0;
    int block = -1;
    for (zgc::JsonValue &mesh : meshes->items) {
        for (size_t i = 0; i < mesh.names.size(); i++) {
            if (mesh.names[i] != "primitives")
                continue;
            const int mesh_block = static_cast<int>(mesh.get("extras")->number_of("zohar_block", -1));
            if (only_block >= 0 && mesh_block != only_block)
                continue;
            for (zgc::JsonValue &prim : mesh.values[i].items) {
                const double position = prim.get("attributes")->number_of("POSITION", -1);
                const double count = accessors->items[static_cast<size_t>(position)].number_of("count", 0);
                if (count > best_count) {
                    best_count = count;
                    best = &prim;
                    block = static_cast<int>(mesh.get("extras")->number_of("zohar_block", -1));
                }
            }
        }
    }
    if (!best)
        return -1;
    const zgc::JsonValue &position =
        accessors->items[static_cast<size_t>(best->get("attributes")->number_of("POSITION", 0))];
    const zgc::JsonValue &view = views->items[static_cast<size_t>(position.number_of("bufferView", 0))];
    const size_t count = static_cast<size_t>(position.number_of("count", 0));
    float *p = reinterpret_cast<float *>(bin->data.data() + static_cast<size_t>(view.number_of("byteOffset", 0)));
    double centre[3] = {0, 0, 0};
    for (size_t v = 0; v < count; v++)
        for (int k = 0; k < 3; k++)
            centre[k] += p[v * 3 + k] / static_cast<double>(count);
    size_t far[3] = {0, 0, 0};
    for (size_t v = 0; v < count; v++)
        for (int k = 0; k < 3; k++)
            if (std::fabs(p[v * 3 + k] - centre[k]) > std::fabs(p[far[k] * 3 + k] - centre[k]))
                far[k] = v;
    for (size_t v = 0; v < count; v++)
        for (int k = 0; k < 3; k++)
            p[v * 3 + k] = static_cast<float>(centre[k] + (p[v * 3 + k] - centre[k]) * 1.5);
    for (size_t v = 0; v < count; v++)
        p[v * 3 + 1] = static_cast<float>(p[v * 3 + 1] + (p[v * 3] - centre[0]) * 0.5);
    /* The indices again with one more triangle, at the end of the buffer. */
    const size_t index_accessor = static_cast<size_t>(best->number_of("indices", 0));
    const zgc::JsonValue &indices = accessors->items[index_accessor];
    const zgc::JsonValue &index_view = views->items[static_cast<size_t>(indices.number_of("bufferView", 0))];
    const size_t index_count = static_cast<size_t>(indices.number_of("count", 0));
    std::vector<uint32_t> list(index_count);
    std::memcpy(list.data(), bin->data.data() + static_cast<size_t>(index_view.number_of("byteOffset", 0)),
                index_count * 4);
    list.push_back(static_cast<uint32_t>(far[0]));
    list.push_back(static_cast<uint32_t>(far[1]));
    list.push_back(static_cast<uint32_t>(far[2]));
    const size_t offset = bin->data.size();
    bin->data.resize(offset + list.size() * 4);
    std::memcpy(bin->data.data() + offset, list.data(), list.size() * 4);
    zgc::JsonValue new_view, new_accessor, number;
    number.kind = zgc::JsonValue::Kind::Number;
    auto add = [&](zgc::JsonValue &object, const char *name, double value) {
        object.kind = zgc::JsonValue::Kind::Object;
        number.number = value;
        object.names.push_back(name);
        object.values.push_back(number);
    };
    add(new_view, "buffer", 0);
    add(new_view, "byteOffset", static_cast<double>(offset));
    add(new_view, "byteLength", static_cast<double>(list.size() * 4));
    add(new_accessor, "bufferView", static_cast<double>(views->items.size()));
    add(new_accessor, "componentType", 5125);
    add(new_accessor, "count", static_cast<double>(list.size()));
    zgc::JsonValue type;
    type.kind = zgc::JsonValue::Kind::String;
    type.text = "SCALAR";
    new_accessor.names.push_back("type");
    new_accessor.values.push_back(type);
    views->items.push_back(new_view);
    accessors->items.push_back(new_accessor);
    for (size_t i = 0; i < best->names.size(); i++)
        if (best->names[i] == "indices")
            best->values[i].number = static_cast<double>(accessors->items.size() - 1);
    for (size_t i = 0; i < buffers->items[0].names.size(); i++)
        if (buffers->items[0].names[i] == "byteLength")
            buffers->items[0].values[i].number = static_cast<double>(bin->data.size());
    const std::string text = zgc::json_write(root);
    gltf->data.assign(text.begin(), text.end());
    return block;
}

uint64_t drawn_triangles(const zgc::ModelTwin &t, uint32_t block) {
    uint64_t n = 0;
    const zgc::ModelTwinBlock &b = t.blocks[block];
    for (uint32_t r = 0; r < b.run_count; r++)
        n += t.runs[b.first_run + r].vertex_count >= 3 ? t.runs[b.first_run + r].vertex_count - 2 : 0;
    return n;
}

void edited_model(const Game &g, const std::string &path, int only_block, const fs::path &out) {
    ZfsSystem *files = open_game(g);
    std::vector<uint8_t> data;
    ZTEST_CHECK(read_file(files, path, data));
    std::vector<zgc::FormFile> forms;
    char error[512] = "";
    ZTEST_CHECK_EQ(
        g.modding->export_forms(files, path.c_str(), data.data(), data.size(), take_form, &forms, error, sizeof(error)),
        2);
    const int block = edit_gltf(forms, "model.gltf", "model.bin", only_block);
    ZTEST_CHECK(block >= 0);
    std::vector<TwinPair> twins;
    std::vector<std::pair<std::string, std::vector<uint8_t>>> entries;
    bool replaced = false;
    std::vector<uint8_t> bytes;
    std::string why;
    const int r = g.import(files, path, data.data(), data.size(), forms, false, twins, entries, replaced, bytes, why);
    ZTEST_CHECK_EQ(r, Z_OK);
    if (r != Z_OK || block < 0 || twins.size() != 1) {
        std::printf("  %s: %s\n", path.c_str(), why.c_str());
        zfs_destroy(files);
        return;
    }
    const zgc::ModelTwin &original = twins[0].first, &edited = twins[0].second;
    const uint64_t before = drawn_triangles(original, static_cast<uint32_t>(block));
    const std::vector<Triangle> after = triangles(edited, static_cast<uint32_t>(block));
    uint64_t real = 0;
    for (const Triangle &t : after)
        real += std::memcmp(t.corner[0].p, t.corner[1].p, 12) != 0 &&
                std::memcmp(t.corner[1].p, t.corner[2].p, 12) != 0 &&
                std::memcmp(t.corner[0].p, t.corner[2].p, 12) != 0;
    uint64_t real_before = 0;
    for (const Triangle &t : triangles(original, static_cast<uint32_t>(block)))
        real_before += std::memcmp(t.corner[0].p, t.corner[1].p, 12) != 0 &&
                       std::memcmp(t.corner[1].p, t.corner[2].p, 12) != 0 &&
                       std::memcmp(t.corner[0].p, t.corner[2].p, 12) != 0;
    std::printf("%s: %s block %d (%s): %llu triangles of strips before, %llu after; %llu with three corners apart "
                "before, %llu after; %zu entries, the file %s\n",
                g.id, path.c_str(), block, original.blocks[static_cast<size_t>(block)].name,
                static_cast<unsigned long long>(before), static_cast<unsigned long long>(after.size()),
                static_cast<unsigned long long>(real_before), static_cast<unsigned long long>(real), entries.size(),
                replaced ? "rewritten with grown bounds" : "kept");
    ZTEST_CHECK_EQ(real, real_before + 1);
    ZTEST_CHECK(!entries.empty());

    /* A mod of the forms: the layer holds the edited twin where the game looks for it. */
    const fs::path mod = out / (std::string(g.id) + "-model-mod");
    fs::remove_all(mod);
    const std::string manifest =
        std::string("id = \"model-test\"\nname = \"An edited model\"\nversion = \"1\"\ngame = \"") + g.id + "\"\n";
    write_file(mod / "mod.toml", manifest.data(), manifest.size());
    for (const zgc::FormFile &f : forms)
        write_file(mod / mod_file(path + ZMOD_FORMS_SUFFIX "\\" + f.name), f.data.data(), f.data.size());
    ZGameModule module = {};
    const ZGameDiscSpec x1_discs[] = {{"disc 1", "SLUS_204.69", "SLUS-20469", 59940, nullptr, nullptr, nullptr}};
    const ZGameDiscSpec x2_discs[] = {{"disc 1", "SLUS_208.92", "SLUS-20892", 59940, "disc1.zpk", nullptr, nullptr},
                                      {"disc 2", "SLUS_211.33", "SLUS-21133", 59940, "disc2.zpk", nullptr, nullptr}};
    const ZGameDiscSpec x3_discs[] = {
        {"disc 1", "SLUS_213.89", "SLUS-21389", 59940, "disc1.zpk", "render1.zpk", nullptr},
        {"disc 2", "SLUS_214.17", "SLUS-21417", 59940, "disc2.zpk", "render2.zpk", nullptr}};
    const bool x1 = std::strcmp(g.id, "x1") == 0, x3 = std::strcmp(g.id, "x3") == 0;
    module.id = g.id;
    module.discs = x1 ? x1_discs : x3 ? x3_discs : x2_discs;
    module.disc_count = x1 ? 1 : 2;
    module.main_pack = "main.zpk";
    module.modding = g.modding;
    ZmodList *mods = zmod_list_create();
    zmod_list_add(mods, mod.string().c_str(), module.id);
    const std::string main_pack = g.folder + "/main.zpk", cache = (out / (std::string(g.id) + "-model-cache")).string();
    ZmodLayerJob job = {};
    job.game = &module;
    job.mods = mods;
    job.main_pack = main_pack.c_str();
    job.cache_folder = cache.c_str();
    ZTEST_CHECK_EQ(zmod_layer_prepare(&job), Z_OK);
    std::printf("%s: the layer of the edited model took %.2f s: %llu forms, %llu twins, %llu paths%s%s\n", g.id,
                job.seconds, static_cast<unsigned long long>(job.forms), static_cast<unsigned long long>(job.twins),
                static_cast<unsigned long long>(job.paths), job.error[0] ? ": " : "", job.error);
    ZTEST_CHECK(job.needed && job.forms == 1);
    ZfsSystem *layered = open_game(g);
    zmod_mount(layered, mods, zlog_channel("test"));
    if (job.needed)
        ZTEST_CHECK_EQ(zfs_mount_pack(layered, job.path, ZMOD_LAYER_PRIORITY, nullptr), Z_OK);
    for (const auto &entry : entries) {
        std::vector<uint8_t> got;
        ZTEST_CHECK(read_file(layered, entry.first, got) && got == entry.second);
    }
    if (replaced) {
        std::vector<uint8_t> got;
        ZTEST_CHECK(read_file(layered, path, got) && got == bytes);
    }
    zmod_list_destroy(mods);
    zfs_destroy(layered);
    zfs_destroy(files);
}

void check_skeleton_and_animations(const Game &g, const std::string &path) {
    ZfsSystem *files = open_game(g);
    std::vector<uint8_t> data;
    ZTEST_CHECK(read_file(files, path, data));
    std::vector<zgc::FormFile> forms;
    char error[512] = "";
    ZTEST_CHECK_EQ(
        g.modding->export_forms(files, path.c_str(), data.data(), data.size(), take_form, &forms, error, sizeof(error)),
        2);
    const zgc::FormFile *gltf_f = nullptr, *bin_f = nullptr;
    for (const zgc::FormFile &f : forms) {
        if (f.name == "model.gltf")
            gltf_f = &f;
        if (f.name == "model.bin")
            bin_f = &f;
    }
    ZTEST_CHECK(gltf_f != nullptr && bin_f != nullptr);
    zgc::JsonValue root;
    std::string why;
    ZTEST_CHECK(gltf_f &&
                zgc::json_parse(reinterpret_cast<const char *>(gltf_f->data.data()), gltf_f->data.size(), root, why));
    const zgc::JsonValue *nodes = root.get("nodes");
    const zgc::JsonValue *skins = root.get("skins");
    const zgc::JsonValue *anims = root.get("animations");
    const zgc::JsonValue *accessors = root.get("accessors");
    const zgc::JsonValue *views = root.get("bufferViews");
    ZTEST_CHECK(nodes && !nodes->items.empty());
    ZTEST_CHECK(skins && !skins->items.empty());
    ZTEST_CHECK(anims && !anims->items.empty());
    ZTEST_CHECK(accessors && views);
    if (!nodes || !skins || skins->items.empty() || !anims || !accessors || !views || !bin_f) {
        zfs_destroy(files);
        return;
    }

    const size_t n = nodes->items.size();
    std::vector<int32_t> parent(n, -1);
    for (size_t i = 0; i < n; i++) {
        if (const zgc::JsonValue *ch = nodes->items[i].get("children"))
            for (const zgc::JsonValue &c : ch->items) {
                const int32_t ci = static_cast<int32_t>(c.number);
                if (ci >= 0 && static_cast<size_t>(ci) < n)
                    parent[static_cast<size_t>(ci)] = static_cast<int32_t>(i);
            }
    }

    auto trs_to_mat = [](const zgc::JsonValue &node, double m[16]) {
        if (const zgc::JsonValue *mat = node.get("matrix"); mat && mat->items.size() == 16) {
            for (size_t k = 0; k < 16; k++)
                m[k] = mat->items[k].number;
            return;
        }
        double t[3] = {0, 0, 0}, q[4] = {0, 0, 0, 1}, s[3] = {1, 1, 1};
        if (const zgc::JsonValue *tv = node.get("translation"); tv && tv->items.size() == 3)
            for (int k = 0; k < 3; k++)
                t[k] = tv->items[static_cast<size_t>(k)].number;
        if (const zgc::JsonValue *qv = node.get("rotation"); qv && qv->items.size() == 4)
            for (int k = 0; k < 4; k++)
                q[k] = qv->items[static_cast<size_t>(k)].number;
        if (const zgc::JsonValue *sv = node.get("scale"); sv && sv->items.size() == 3)
            for (int k = 0; k < 3; k++)
                s[k] = sv->items[static_cast<size_t>(k)].number;
        const double x = q[0], y = q[1], z = q[2], w = q[3];
        const double xx = x * x, yy = y * y, zz = z * z, xy = x * y, xz = x * z, yz = y * z, wx = w * x, wy = w * y,
                     wz = w * z;
        m[0] = (1 - 2 * (yy + zz)) * s[0];
        m[1] = 2 * (xy + wz) * s[0];
        m[2] = 2 * (xz - wy) * s[0];
        m[3] = 0;
        m[4] = 2 * (xy - wz) * s[1];
        m[5] = (1 - 2 * (xx + zz)) * s[1];
        m[6] = 2 * (yz + wx) * s[1];
        m[7] = 0;
        m[8] = 2 * (xz + wy) * s[2];
        m[9] = 2 * (yz - wx) * s[2];
        m[10] = (1 - 2 * (xx + yy)) * s[2];
        m[11] = 0;
        m[12] = t[0];
        m[13] = t[1];
        m[14] = t[2];
        m[15] = 1;
    };
    auto mul4 = [](const double a[16], const double b[16], double o[16]) {
        double r[16];
        for (int c = 0; c < 4; c++)
            for (int row = 0; row < 4; row++) {
                double sum = 0;
                for (int k = 0; k < 4; k++)
                    sum += a[k * 4 + row] * b[c * 4 + k];
                r[c * 4 + row] = sum;
            }
        std::memcpy(o, r, sizeof(r));
    };

    std::vector<double> world(n * 16, 0.0);
    std::vector<uint8_t> done(n, 0);
    std::function<void(size_t)> compute_world = [&](size_t i) {
        if (done[i])
            return;
        double loc[16];
        trs_to_mat(nodes->items[i], loc);
        if (parent[i] >= 0) {
            const size_t p = static_cast<size_t>(parent[i]);
            compute_world(p);
            mul4(&world[p * 16], loc, &world[i * 16]);
        } else {
            std::memcpy(&world[i * 16], loc, sizeof(loc));
        }
        done[i] = 1;
    };
    for (size_t i = 0; i < n; i++)
        compute_world(i);

    const zgc::JsonValue &skin = skins->items[0];
    const zgc::JsonValue *sjoints = skin.get("joints");
    const int ibm_acc_idx = static_cast<int>(skin.number_of("inverseBindMatrices", -1));
    ZTEST_CHECK(sjoints && !sjoints->items.empty());
    ZTEST_CHECK(ibm_acc_idx >= 0 && static_cast<size_t>(ibm_acc_idx) < accessors->items.size());
    if (sjoints && ibm_acc_idx >= 0 && static_cast<size_t>(ibm_acc_idx) < accessors->items.size()) {
        const zgc::JsonValue &ibm_acc = accessors->items[static_cast<size_t>(ibm_acc_idx)];
        const size_t ibm_bv_idx = static_cast<size_t>(ibm_acc.number_of("bufferView", 0));
        ZTEST_CHECK(ibm_bv_idx < views->items.size());
        ZTEST_CHECK(views->items[ibm_bv_idx].get("target") == nullptr);
        const size_t ibm_off = static_cast<size_t>(views->items[ibm_bv_idx].number_of("byteOffset", 0)) +
                               static_cast<size_t>(ibm_acc.number_of("byteOffset", 0));
        std::vector<uint8_t> in_skin(n, 0);
        for (const zgc::JsonValue &j : sjoints->items)
            if (j.number >= 0 && static_cast<size_t>(j.number) < n)
                in_skin[static_cast<size_t>(j.number)] = 1;
        size_t nonzero_pos = 0, hierarchical = 0;
        double max_ibm_err = 0.0;
        for (size_t ji = 0; ji < sjoints->items.size(); ji++) {
            const size_t nid = static_cast<size_t>(sjoints->items[ji].number);
            const double *w = &world[nid * 16];
            if (std::sqrt(w[12] * w[12] + w[13] * w[13] + w[14] * w[14]) > 1e-3)
                nonzero_pos++;
            if (parent[nid] >= 0 && in_skin[static_cast<size_t>(parent[nid])])
                hierarchical++;
            float ibm_f[16];
            std::memcpy(ibm_f, bin_f->data.data() + ibm_off + ji * 64, 64);
            double ibm[16], prod[16];
            for (int k = 0; k < 16; k++)
                ibm[k] = ibm_f[k];
            mul4(w, ibm, prod);
            for (int k = 0; k < 16; k++) {
                const double expect = (k % 5 == 0) ? 1.0 : 0.0;
                max_ibm_err = std::max(max_ibm_err, std::fabs(prod[k] - expect));
            }
        }
        std::printf("%s: %s skeleton: %zu joints, %zu non-origin, %zu parented, max FK*IBM err=%.2e, %zu animations\n",
                    g.id, path.c_str(), sjoints->items.size(), nonzero_pos, hierarchical, max_ibm_err,
                    anims->items.size());
        ZTEST_CHECK(nonzero_pos >= 10);
        ZTEST_CHECK(hierarchical >= 10);
        ZTEST_CHECK(max_ibm_err < 1e-4);
    }

    /* glTF 2.0 animation compliance: TRS-only target nodes, min/max on time input, no target on bufferViews. */
    for (const zgc::JsonValue &anim : anims->items) {
        const zgc::JsonValue *channels = anim.get("channels");
        const zgc::JsonValue *samplers = anim.get("samplers");
        ZTEST_CHECK(channels && !channels->items.empty());
        ZTEST_CHECK(samplers && !samplers->items.empty());
        if (!channels || !samplers)
            continue;
        for (const zgc::JsonValue &ch : channels->items) {
            const zgc::JsonValue *tgt = ch.get("target");
            ZTEST_CHECK(tgt != nullptr);
            if (!tgt)
                continue;
            const size_t nid = static_cast<size_t>(tgt->number_of("node", -1));
            ZTEST_CHECK(nid < n && nodes->items[nid].get("matrix") == nullptr);
        }
        for (const zgc::JsonValue &sp : samplers->items) {
            const size_t in_idx = static_cast<size_t>(sp.number_of("input", 0));
            const size_t out_idx = static_cast<size_t>(sp.number_of("output", 0));
            ZTEST_CHECK(in_idx < accessors->items.size() && out_idx < accessors->items.size());
            if (in_idx < accessors->items.size()) {
                const zgc::JsonValue &ia = accessors->items[in_idx];
                ZTEST_CHECK(ia.get("min") != nullptr && ia.get("max") != nullptr);
                const size_t bv = static_cast<size_t>(ia.number_of("bufferView", 0));
                ZTEST_CHECK(bv < views->items.size() && views->items[bv].get("target") == nullptr);
            }
            if (out_idx < accessors->items.size()) {
                const zgc::JsonValue &oa = accessors->items[out_idx];
                const size_t bv = static_cast<size_t>(oa.number_of("bufferView", 0));
                ZTEST_CHECK(bv < views->items.size() && views->items[bv].get("target") == nullptr);
            }
        }
    }
    zfs_destroy(files);
}

bool packs_present(const std::string &folder) {
    std::error_code ec;
    return fs::exists(folder + "/main.zpk", ec) && fs::exists(folder + "/render.zpk", ec);
}

} // namespace

int main(int argc, char **argv) {
    const fs::path out = fs::path(argc > 1 ? argv[1] : ".") / "model_forms_work";
    std::error_code ec;
    fs::remove_all(out, ec);
    fs::create_directories(out, ec);
    const bool x1 = packs_present(ZOHAR_X1_DATA_DIR), x2 = packs_present(ZOHAR_X2_DATA_DIR),
               x3 = packs_present(ZOHAR_X3_DATA_DIR);
    if (!x1 && !x2 && !x3) {
        std::printf("no converted data of any game: skipped\n");
        return 77;
    }
    const char *only = argc > 2 ? argv[2] : nullptr; /* "x1", "x2" or "x3" */
    if (x1 && (!only || std::strcmp(only, "x1") == 0)) {
        const Game g = {"x1", ZOHAR_X1_DATA_DIR, {"main.zpk", "render.zpk"}, &x1_game_modding, x1_import};
        check_skeleton_and_animations(g, "data\\char\\pc\\kosmos.lex");
        edited_model(g, "data\\map\\MC_KUK13.lex", 3, out); /* the ground of the town of cf2130 */
        round_trips(g);
    }
    if (x2 && (!only || std::strcmp(only, "x2") == 0)) {
        const Game g = {
            "x2", ZOHAR_X2_DATA_DIR, {"main.zpk", "disc1.zpk", "disc2.zpk", "render.zpk"}, &x2_game_modding, x2_import};
        check_skeleton_and_animations(g, "model\\char\\pc\\chaos01.pxy");
        edited_model(g, "model\\char\\pc\\chaos01.pxy", -1, out); /* the face of the first place's cut scene */
        round_trips(g);
    }
    if (x3 && (!only || std::strcmp(only, "x3") == 0)) {
        const Game g = {"x3",
                        ZOHAR_X3_DATA_DIR,
                        {"main.zpk", "disc1.zpk", "disc2.zpk", "render.zpk", "render1.zpk", "render2.zpk"},
                        &x3_game_modding,
                        x3_import};
        check_skeleton_and_animations(g, "mdl\\chr\\pc\\C3kosmos01.chr");
        edited_model(g, "mdl\\chr\\cfn\\C3brealm00.chr", -1, out);
        round_trips(g);
    }
    ZTEST_END();
}
