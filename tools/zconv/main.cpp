/* zconv: the command-line converter. */
#include "conversion.h"
#include "x1_archive.h"
#include "x1_convert.h"
#include "x2_convert.h"
#include "x2_pxy.h"
#include "x2_txy.h"
#include "x2_effect_twin.h"
#include "x3_convert.h"
#include "x3_font_twin.h"
#include "x3_xc.h"
#include "x1_font_twin.h"
#include "x1_gsmem.h"
#include "x1_model_twin.h"
#include "x1_texture_twin.h"
#include "glyphs.h"
#include "saves.h"
#include "x1_xtx.h"
#include "zohar/zd.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <vector>

static const char *const kKinds[] = {"ISO image", "folder",    "CHD image",
                                     "CSO image", "ZSO image", "ISO image in a packed file"};

static void print_entry(void *, const char *name, const ZdExtent *extent) {
    if (extent->is_directory)
        std::printf("  %-28s <dir>\n", name);
    else
        std::printf("  %-28s %12" PRIu64 "\n", name, extent->size);
}

/* ZdWatch: how far the unpacking of an image in a packed file is, on the way to what is read. */
static bool print_unpacking(void *, uint64_t done, uint64_t total) {
    static uint64_t last_percent = 101;
    const uint64_t percent = total ? done * 100 / total : last_percent;
    if (percent != last_percent) {
        last_percent = percent;
        std::fprintf(stderr, "\runpack %3llu%% (%llu of %llu MiB)%s", static_cast<unsigned long long>(percent),
                     static_cast<unsigned long long>(done >> 20), static_cast<unsigned long long>(total >> 20),
                     percent >= 99 ? "\n" : "");
    }
    return true;
}

static const char *open_error_text(int error) {
    return error == Z_ERROR_NOT_FOUND     ? "not found"
           : error == Z_ERROR_UNSUPPORTED ? "not a disc image this tool reads, or packed in a way it does not read"
           : error == Z_ERROR_CORRUPT     ? "damaged or not complete"
                                          : "not a disc image this tool reads";
}

static ZdDisc *open_disc(const char *path) {
    int error = 0;
    ZdDisc *disc = zd_open_watched(path, false, print_unpacking, nullptr, &error);
    if (!disc)
        std::fprintf(stderr, "zconv: cannot open '%s' (%s)\n", path, open_error_text(error));
    return disc;
}

static int cmd_info(const char *path) {
    ZdDisc *disc = open_disc(path);
    if (!disc)
        return 1;
    ZdDiscInfo info;
    zd_info(disc, &info);
    std::printf("source:     %s\n", kKinds[info.kind]);
    std::printf("volume id:  %s\n", info.volume_id);
    std::printf("boot file:  %s\n", info.boot_file[0] ? info.boot_file : "(none)");
    if (info.kind != ZD_KIND_FOLDER) {
        std::printf("sectors:    %" PRIu64 " (%.2f GiB)\n", info.sector_count,
                    static_cast<double>(info.sector_count) * ZD_SECTOR_SIZE / (1024.0 * 1024.0 * 1024.0));
        std::printf("layers:     %d", info.layer_count);
        if (info.layer_count == 2)
            std::printf(" (second layer starts at sector %" PRIu64 ")", info.layer_break);
        std::printf("\n");
    }
    if (info.boot_file[0]) {
        uint8_t hash[16];
        if (zd_hash_file(disc, info.boot_file, hash) == Z_OK) {
            std::printf("boot hash:  ");
            for (int i = 0; i < 16; i++)
                std::printf("%02x", hash[i]);
            std::printf("\n");
        }
    }
    zd_close(disc);
    return 0;
}

static int cmd_ls(const char *path, const char *dir) {
    ZdDisc *disc = open_disc(path);
    if (!disc)
        return 1;
    int result = zd_list(disc, dir, print_entry, nullptr);
    if (result != Z_OK)
        std::fprintf(stderr, "zconv: no directory '%s'\n", dir);
    zd_close(disc);
    return result == Z_OK ? 0 : 1;
}

static int cmd_hash(const char *path, const char *file) {
    ZdDisc *disc = open_disc(path);
    if (!disc)
        return 1;
    uint8_t hash[16];
    int result = zd_hash_file(disc, file, hash);
    if (result == Z_OK) {
        for (int i = 0; i < 16; i++)
            std::printf("%02x", hash[i]);
        std::printf("  %s\n", file);
    } else {
        std::fprintf(stderr, "zconv: cannot read '%s'\n", file);
    }
    zd_close(disc);
    return result == Z_OK ? 0 : 1;
}

/* The games whose discs the tool converts, by their converters (zgame.h). */
static const std::vector<const ZGameConverter *> &games() {
    static const std::vector<const ZGameConverter *> list = {&x1_game_converter, &x2_game_converter,
                                                             &x3_game_converter};
    return list;
}
static const char *const kGameIds[] = {"x1", "x2", "x3"};

/* The game a disc belongs to: "x1", "x2", "x3" or null. */
static const char *disc_game(ZdDisc *disc) {
    for (size_t i = 0; i < games().size(); i++) {
        ZGameDiscIdentity identity;
        if (games()[i]->identify(disc, &identity) == Z_OK && identity.disc >= 0)
            return kGameIds[i];
    }
    return nullptr;
}

static int cmd_list(const char *path, bool totals_only) {
    ZdDisc *disc = open_disc(path);
    if (!disc)
        return 1;
    int status = 0;
    const char *game = disc_game(disc);
    /* The later games name their files as changes of the name before, one story group per disc. */
    bool second = game && (!std::strcmp(game, "x2") || !std::strcmp(game, "x3"));
    for (int group = 0; group < 3; group++) {
        zgc::ArchiveGroup archive;
        int result = second ? (!std::strcmp(game, "x3") ? x3::open_group(disc, group, archive)
                                                         : x2::open_group(disc, group, archive))
                            : archive.open(disc, group, zgc::ArchiveNames::Whole, "data\\");
        if (second && result == Z_ERROR_NOT_FOUND)
            continue; /* each disc of the game holds one of the two story groups */
        if (result != Z_OK) {
            std::fprintf(stderr, "zconv: archive group %d0 cannot be read (%d)\n", group, result);
            status = 1;
            continue;
        }
        uint64_t stored = 0, unpacked = 0;
        size_t packed = 0;
        for (const zgc::ArchiveFile &f : archive.files()) {
            stored += f.stored_size;
            unpacked += f.unpacked_size;
            packed += f.packed;
            if (!totals_only)
                std::printf("%d0 %8u %10u %10u %c %s\n", group, f.sector, f.stored_size, f.unpacked_size,
                            f.packed ? 'P' : '-', f.path.c_str());
        }
        std::printf("group %d0: %zu files, %zu packed, %" PRIu64 " bytes stored, %" PRIu64
                    " bytes unpacked, %u directory sectors\n",
                    group, archive.files().size(), packed, stored, unpacked, archive.directory_sectors());
    }
    zd_close(disc);
    return status;
}

/* What a disc is: its release and program, whether it can be converted, and the catalog's name
 * of its data. The same lines for both games. */
template <typename Identity> static void print_release(const Identity &id, const std::string &played_programs) {
    if (id.release)
        std::printf("release:          %s (%s, disc %d)\n", id.release->code, id.release->region, id.release->disc + 1);
    else
        std::printf("release:          none of the game's\n");
    if (id.release)
        std::printf("program:          %s (%s)\n", id.release->program,
                    id.supported
                        ? "a program the game's code plays"
                        : ("converted, not started: the game's code plays " + played_programs).c_str());
    if (id.complete)
        std::printf("structure:        complete\n");
    else
        std::printf("structure:        not complete\n%s", id.missing.c_str());
    if (!id.variant.empty())
        std::printf("variant:          %s\n", id.variant.c_str());
    else
        std::printf("variant:          none of the catalog (untested)\n%s", id.difference.c_str());
}

static void print_identity(const x1::DiscIdentity &id) {
    std::printf("boot file:        %s\n", id.boot_file.c_str());
    std::printf("boot hash:        %s\n", x1::hash_text(id.boot_hash).c_str());
    for (int g = 0; g < 3; g++)
        std::printf("directory %d0:     %s (%zu files)\n", g, x1::hash_text(id.directory_hash[g]).c_str(),
                    id.file_count[g]);
    std::string played;
    for (size_t i = 0; i < x1::kPlayedProgramCount; i++)
        played += (i ? (i + 1 == x1::kPlayedProgramCount ? " and " : ", ") : "") + std::string(x1::kPlayedPrograms[i]);
    print_release(id, played);
}

static void print_progress(const ZGameConvertProgress &p) {
    static uint64_t last_percent = 101;
    uint64_t percent = p.bytes_total ? p.bytes_done * 100 / p.bytes_total : 0;
    if (percent != last_percent) {
        last_percent = percent;
        std::fprintf(stderr, "\r%s %3llu%% (%llu of %llu files)", p.stage, static_cast<unsigned long long>(percent),
                     static_cast<unsigned long long>(p.files_done), static_cast<unsigned long long>(p.files_total));
        if (percent == 100)
            std::fprintf(stderr, "\n");
    }
}

static int cmd_identify(const char *path) {
    ZdDisc *disc = open_disc(path);
    if (!disc)
        return 1;
    const char *game = disc_game(disc);
    if (!game) {
        std::fprintf(stderr, "zconv: this is not a disc of a game the converter knows\n");
        zd_close(disc);
        return 1;
    }
    std::printf("game:             %s\n", game);
    if (!std::strcmp(game, "x3")) {
        x3::DiscIdentity id;
        int result = x3::identify(disc, id);
        if (result == Z_OK) {
            std::printf("boot file:        %s\n", id.boot_file.c_str());
            std::printf("boot hash:        %s\n", x3::hash_text(id.boot_hash).c_str());
            std::printf("directory 00:     %s (%zu files)\n", x3::hash_text(id.directory_hash[0]).c_str(), id.file_count[0]);
            std::printf("directory %d0:     %s (%zu files)\n", id.story_group, x3::hash_text(id.directory_hash[1]).c_str(),
                        id.file_count[1]);
            std::string played;
            for (size_t i = 0; i < x3::kPlayedProgramCount; i++)
                played +=
                    (i ? (i + 1 == x3::kPlayedProgramCount ? " and " : ", ") : "") + std::string(x3::kPlayedPrograms[i]);
            print_release(id, played);
        } else {
            std::fprintf(stderr, "zconv: the disc could not be identified\n");
        }
        zd_close(disc);
        return result == Z_OK && id.complete ? 0 : 1;
    }
    if (!std::strcmp(game, "x2")) {
        x2::DiscIdentity id;
        int result = x2::identify(disc, id);
        if (result == Z_OK) {
            std::printf("boot file:        %s\n", id.boot_file.c_str());
            std::printf("boot hash:        %s\n", x2::hash_text(id.boot_hash).c_str());
            std::printf("directory 00:     %s (%zu files)\n", x2::hash_text(id.directory_hash[0]).c_str(), id.file_count[0]);
            std::printf("directory %d0:     %s (%zu files)\n", id.story_group, x2::hash_text(id.directory_hash[1]).c_str(),
                        id.file_count[1]);
            std::string played;
            for (size_t i = 0; i < x2::kPlayedProgramCount; i++)
                played +=
                    (i ? (i + 1 == x2::kPlayedProgramCount ? " and " : ", ") : "") + std::string(x2::kPlayedPrograms[i]);
            print_release(id, played);
        } else {
            std::fprintf(stderr, "zconv: the disc could not be identified\n");
        }
        zd_close(disc);
        return result == Z_OK && id.complete ? 0 : 1;
    }
    x1::DiscIdentity id;
    int result = x1::identify(disc, id);
    if (result == Z_OK)
        print_identity(id);
    else
        std::fprintf(stderr, "zconv: the disc could not be identified\n");
    zd_close(disc);
    return result == Z_OK && id.complete ? 0 : 1;
}

/* Reads every model file of a main pack of Episode II and prints what the reader found. */
static int cmd_pxycensus(const char *pack_path, const char *only) {
    int error = 0;
    ZpkPack *pack = zpk_open(pack_path, &error);
    if (!pack) {
        std::fprintf(stderr, "zconv: cannot open the pack '%s' (%d)\n", pack_path, error);
        return 1;
    }
    uint64_t files = 0, failed = 0, meshes = 0, vertices = 0, triangles = 0, mismatched = 0, materials = 0;
    std::map<uint32_t, uint64_t> kinds, types, flag_bits, header_bits, part_bits;
    std::map<uint32_t, std::string> header_first, part_first;
    std::vector<uint8_t> data;
    for (uint64_t index = 0; index < zpk_entry_count(pack); index++) {
        ZpkEntryInfo info;
        if (zpk_entry_info(pack, index, &info) != Z_OK || info.tag != 0)
            continue;
        std::string key = info.key;
        if (key.size() < 4 || key.compare(key.size() - 4, 4, ".pxy") != 0 || (only && key != only))
            continue;
        data.resize(static_cast<size_t>(info.size));
        if (zpk_read(pack, index, 0, data.data(), data.size()) != Z_OK)
            continue;
        files++;
        size_t offset = 0;
        while (offset < data.size()) {
            x2::PxyFile model;
            if (!model.parse(data.data() + offset, data.size() - offset)) {
                std::printf("%s: %s\n", key.c_str(), model.error().c_str());
                failed++;
                break;
            }
            uint64_t model_triangles = 0;
            for (const x2::PxyMesh &mesh : model.meshes) {
                meshes++;
                vertices += mesh.vertex_count;
                model_triangles += mesh.triangle_count;
                materials += mesh.materials.size();
                for (const x2::PxyMaterial &m : mesh.materials) {
                    kinds[m.kind]++;
                    for (uint32_t bit = 0; bit < 32; bit++)
                        if (m.flags & (1u << bit))
                            flag_bits[1u << bit]++;
                }
                for (const x2::PxyBatch &b : mesh.batches)
                    types[b.vertex_type]++;
            }
            for (uint32_t bit = 0; bit < 32; bit++) {
                if (model.flags & (1u << bit)) {
                    header_bits[1u << bit]++;
                    header_first.emplace(1u << bit, key);
                }
            }
            for (const x2::PxyPart &part : model.parts) {
                for (uint32_t bit = 0; bit < 32; bit++) {
                    if (part.flags & (1u << bit)) {
                        part_bits[1u << bit]++;
                        part_first.emplace(1u << bit, key);
                    }
                }
            }
            triangles += model_triangles;
            if (model_triangles != model.stated_triangles)
                mismatched++;
            if (only)
                std::printf("%s at %zu: '%s' flags %x, %zu meshes, %zu parts, %u joints, %llu triangles (stated %u)\n",
                            key.c_str(), offset, model.name.c_str(), model.flags, model.meshes.size(),
                            model.parts.size(), model.joint_count, static_cast<unsigned long long>(model_triangles),
                            model.stated_triangles);
            if (!model.second_model_offset)
                break;
            offset += model.second_model_offset;
        }
    }
    zpk_close(pack);
    auto n = [](uint64_t v) { return static_cast<unsigned long long>(v); };
    std::printf("model files: %llu (%llu not read), %llu meshes, %llu material batches, %llu vertices, %llu "
                "triangles, %llu models whose triangles differ from the header's count\n",
                n(files), n(failed), n(meshes), n(materials), n(vertices), n(triangles), n(mismatched));
    std::printf("material kinds:");
    for (const auto &k : kinds)
        std::printf(" %u: %llu,", k.first, n(k.second));
    std::printf("\nvertex types:");
    for (const auto &k : types)
        std::printf(" %u: %llu,", k.first, n(k.second));
    std::printf("\nmaterial flags:");
    for (const auto &k : flag_bits)
        std::printf(" %x: %llu,", k.first, n(k.second));
    std::printf("\nmodel header flags (models, the first file):");
    for (const auto &k : header_bits)
        std::printf(" %x: %llu %s,", k.first, n(k.second), header_first[k.first].c_str());
    std::printf("\npart flags (parts, the first file):");
    for (const auto &k : part_bits)
        std::printf(" %x: %llu %s,", k.first, n(k.second), part_first[k.first].c_str());
    std::printf("\n");
    return failed ? 1 : 0;
}

static int cmd_twins_x2(const char *main_pack_path, const char *output) {
    x2::ConvertOptions options;
    options.output_dir = output;
    x2::RenderPackReport report;
    int result = x2::build_render_pack(main_pack_path, options, report);
    for (const std::string &note : report.notes)
        std::fprintf(stderr, "zconv: no twin: %s\n", note.c_str());
    if (result != Z_OK) {
        std::fprintf(stderr, "zconv: %s\n", report.error.c_str());
        return 1;
    }
    std::printf("twins: %llu written (%llu texture sets), %llu paths, %llu files not in the pack\n",
                static_cast<unsigned long long>(report.twins_written),
                static_cast<unsigned long long>(report.texture_sets),
                static_cast<unsigned long long>(report.paths_written),
                static_cast<unsigned long long>(report.sources_missing));
    std::printf("models: %llu twins, %.1f MiB, %llu of them inside containers, with %llu texture files there\n",
                static_cast<unsigned long long>(report.models),
                static_cast<double>(report.model_bytes) / (1024.0 * 1024.0),
                static_cast<unsigned long long>(report.embedded_models),
                static_cast<unsigned long long>(report.embedded_texture_files));
    std::printf("effect files: %llu, %llu twins with %llu pictures, %.1f MiB (%llu images, %llu palettes; pictures of "
                "images by script pairs %llu, by names %llu, guessed %llu; %llu without a picture, %llu common pairs "
                "refused, %llu out of reach)\n",
                static_cast<unsigned long long>(report.effect_files),
                static_cast<unsigned long long>(report.effect_twins),
                static_cast<unsigned long long>(report.effect_pictures),
                static_cast<double>(report.effect_bytes) / (1024.0 * 1024.0),
                static_cast<unsigned long long>(report.effect_images),
                static_cast<unsigned long long>(report.effect_palettes),
                static_cast<unsigned long long>(report.effect_images_from_scripts),
                static_cast<unsigned long long>(report.effect_images_from_names),
                static_cast<unsigned long long>(report.effect_images_guessed),
                static_cast<unsigned long long>(report.effect_images_failed),
                static_cast<unsigned long long>(report.effect_pairs_refused),
                static_cast<unsigned long long>(report.effect_unreachable));
    std::printf("mipmapped materials that ask other levels of a texture than one before them: %llu\n",
                static_cast<unsigned long long>(report.mipmap_conflicts));
    std::printf("texture files: %llu with %llu sets and %llu images, %llu of them with %llu smaller levels\n",
                static_cast<unsigned long long>(report.texture_files),
                static_cast<unsigned long long>(report.texture_file_sets),
                static_cast<unsigned long long>(report.texture_file_images),
                static_cast<unsigned long long>(report.texture_file_mipmapped),
                static_cast<unsigned long long>(report.texture_file_levels));
    return 0;
}

static int cmd_twins(const char *main_pack_path, const char *output, bool verbose, unsigned threads = 0) {
    x1::ConvertOptions options;
    options.output_dir = output;
    options.threads = threads;
    options.progress = [](const x1::ConvertProgress &p) {
        print_progress({p.stage, p.current, p.files_done, p.files_total, p.bytes_done, p.bytes_total});
    };
    x1::RenderPackReport report;
    int result = x1::build_render_pack(main_pack_path, options, report);
    for (const std::string &note : report.notes)
        std::fprintf(stderr, "zconv: no twin: %s\n", note.c_str());
    if (result != Z_OK) {
        std::fprintf(stderr, "zconv: %s\n", report.error.c_str());
        return 1;
    }
    std::printf("twins: %llu written, %llu paths, %llu files not in the pack\n",
                static_cast<unsigned long long>(report.twins_written),
                static_cast<unsigned long long>(report.paths_written),
                static_cast<unsigned long long>(report.sources_missing + report.texture_sets_missing));
    auto n = [](uint64_t v) { return static_cast<unsigned long long>(v); };
    std::printf("texture sets: %llu, %llu twins with %llu images (%llu from models, %llu from the table, %llu by "
                "default windows), %.1f MiB\n",
                n(report.texture_sets), n(report.texture_set_twins), n(report.texture_images),
                n(report.texture_sets_from_models), n(report.texture_sets_from_table), n(report.texture_sets_default),
                static_cast<double>(report.texture_bytes) / (1024.0 * 1024.0));
    std::printf("models: %llu, %llu twins, %.1f MiB. Paired by name %llu, body %llu, embedded %llu, prefix %llu, "
                "effect script %llu, card picture %llu, without a set %llu (%llu of them untextured)\n",
                n(report.models), n(report.model_twins), static_cast<double>(report.model_bytes) / (1024.0 * 1024.0),
                n(report.models_by_pairing[1]), n(report.models_by_pairing[2]), n(report.models_by_pairing[3]),
                n(report.models_by_pairing[4]), n(report.models_by_pairing[5]), n(report.models_by_pairing[6]),
                n(report.models_by_pairing[0]), n(report.models_untextured));
    std::printf("scene archives: %llu with %llu members (%llu models), %llu member paths\n", n(report.scene_archives),
                n(report.archive_members), n(report.archive_models), n(report.archive_member_paths));
    std::printf("battle stages: %llu files, model and texture set as twin:<stage>#0 and #1\n",
                n(report.stage_files));
    std::printf("shooting game backgrounds: %llu containers with %llu models and %llu texture sets as "
                "twin:<container>#<entry>\n",
                n(report.link_files), n(report.link_models), n(report.link_sets));
    std::printf("effect models: %llu model chunks of effect files as twin:effect:<lookup>#<chunk offset>, %llu "
                "named by scripts, %llu pairs of a model and a set chunk, %llu model particles without a set chunk\n",
                n(report.effect_models), n(report.effect_models_by_record), n(report.effect_record_pairs),
                n(report.effect_record_refused));
    std::printf("materials: %llu with %llu texture windows: %llu resolved, %llu not covered by the paired set, %llu "
                "of models without a set\n",
                n(report.materials), n(report.windows), n(report.windows_resolved),
                n(report.windows - report.windows_resolved - report.windows_unbound), n(report.windows_unbound));
    std::printf("  of the resolved windows %llu by the buffer width of the set's upload; %llu costume sets left out "
                "of a face's bindings\n",
                n(report.windows_sheet_width), static_cast<unsigned long long>(report.face_sets_dropped.size()));
    std::printf("effect files: %llu with %llu images and %llu palettes, %llu twins with %llu images, %.1f MiB. "
                "Palette by script %llu, by name %llu, guessed %llu, failed %llu. Script pairs refused %llu\n",
                n(report.effect_files), n(report.effect_images), n(report.effect_palettes), n(report.effect_twins),
                n(report.effect_twin_images), static_cast<double>(report.effect_bytes) / (1024.0 * 1024.0),
                n(report.effect_images_from_scripts), n(report.effect_images_from_names),
                n(report.effect_images_guessed), n(report.effect_images_failed), n(report.effect_pairs_refused));
    for (const x1::UncoveredWindow &w : report.uncovered)
        std::printf("  not covered: %s material %u%s (block %s): %s is not in %s\n", w.model_path.c_str(), w.material,
                    w.reflection ? " reflection" : "", w.block.c_str(), w.window.c_str(), w.set_path.c_str());
    for (const std::string &dropped : report.face_sets_dropped)
        std::printf("  face set left out (it holds none of the face's windows): %s\n", dropped.c_str());
    if (verbose)
        for (const std::string &path : report.unpaired)
            std::printf("  no set: %s\n", path.c_str());
    std::string error;
    ConvertControl control;
    control.progress = print_progress;
    result = verify_pack(report.pack_path, control, error);
    if (result != Z_OK) {
        std::fprintf(stderr, "zconv: verification failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("verified: %s\n", report.pack_path.c_str());
    return 0;
}

static int cmd_convert(const char *path, const char *output, bool skip_checks, int level) {
    /* The output folder is made when it does not exist yet, with its parents. */
    std::error_code made;
    std::filesystem::create_directories(output, made);
    if (made || !std::filesystem::is_directory(output)) {
        std::fprintf(stderr, "zconv: cannot create the output folder '%s'%s%s\n", output, made ? ": " : "",
                     made ? made.message().c_str() : " (a file of that name exists)");
        return 1;
    }
    /* The steps of the launcher's conversion (app/conversion.h): the disc's packs, a check of
     * each pack written, and the render pack when the one in the folder is not current. */
    DiscMatch match;
    match_disc(path, games(), match, false,
               [](uint64_t done, uint64_t total) { return print_unpacking(nullptr, done, total); });
    if (!match.disc) {
        std::fprintf(stderr, "zconv: cannot open '%s' (%s)\n", path, open_error_text(match.open_error));
        return 1;
    }
    if (match.game < 0) {
        std::fprintf(stderr, "zconv: '%s' is not a disc of a game the converter knows\n", path);
        return 1;
    }
    const ZGameDiscIdentity &identity = match.identity;
    std::printf("game %s, disc %d, release %s, program %s, data %s\n", kGameIds[match.game], identity.disc + 1,
                identity.release, identity.program, identity.variant[0] ? identity.variant : "untested");
    if (identity.complete && !identity.variant[0])
        std::printf("notice: these data are not a variant of the catalog, so they are untested; what differs:\n%s",
                    identity.notes);
    if (!identity.supported)
        std::printf("notice: the game's code does not follow the program %s: the data are converted, and the game "
                    "does not start from them (zohar --start-unsupported starts them anyway)\n",
                    identity.program);
    if (!identity.complete && skip_checks)
        std::printf("notice: converted with --skip-checks, though the disc is not complete:\n%s", identity.notes);
    ConvertControl control;
    control.progress = print_progress;
    control.skip_checks = skip_checks;
    control.compression_level = level;
    ConvertResult result = convert_game_disc(match, games()[static_cast<size_t>(match.game)], output, control);
    switch (result.outcome) {
    case ConvertOutcome::Ready: break;
    case ConvertOutcome::Incomplete:
        std::fprintf(stderr, "zconv: the disc is not complete, so it was not converted:\n%s\n", result.detail.c_str());
        return 1;
    case ConvertOutcome::NotVerified:
        std::fprintf(stderr, "\nzconv: verification failed: %s\n", result.detail.c_str());
        return 1;
    case ConvertOutcome::NoSpace:
        std::fprintf(stderr, "zconv: not enough free space: %llu MiB needed, %llu MiB free\n",
                     static_cast<unsigned long long>(result.bytes_needed >> 20),
                     static_cast<unsigned long long>(result.bytes_free >> 20));
        return 1;
    case ConvertOutcome::Damaged:
        std::fprintf(stderr, "\nzconv: the disc image is damaged: %s\n", result.detail.c_str());
        return 1;
    default: std::fprintf(stderr, "\nzconv: %s\n", result.detail.c_str()); return 1;
    }
    std::printf("written: %llu files (%llu kept from an earlier run)\n",
                static_cast<unsigned long long>(result.files_written),
                static_cast<unsigned long long>(result.files_resumed));
    for (const std::string &pack : result.packs)
        std::printf("verified: %s\n", pack.c_str());
    std::printf(result.render_built ? "render pack built\n" : "the render pack was current\n");
    return 0;
}

static int cmd_verify(const char *pack_path) {
    ConvertControl control;
    control.progress = print_progress;
    std::string error;
    int result = verify_pack(pack_path, control, error);
    if (result != Z_OK) {
        std::fprintf(stderr, "\nzconv: verification failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("verified: %s\n", pack_path);
    return 0;
}

/* Reads a whole entry of a pack. */
static bool load_entry(const char *pack_path, const char *key, std::vector<uint8_t> &data) {
    int error = 0;
    ZpkPack *pack = zpk_open(pack_path, &error);
    if (!pack) {
        std::fprintf(stderr, "zconv: cannot open the pack '%s' (%d)\n", pack_path, error);
        return false;
    }
    bool ok = false;
    int64_t index = zpk_find(pack, key, 0);
    ZpkEntryInfo info;
    if (index < 0 || zpk_entry_info(pack, static_cast<uint64_t>(index), &info) != Z_OK) {
        std::fprintf(stderr, "zconv: the pack has no entry '%s'\n", key);
    } else if (info.size > (64u << 20)) {
        std::fprintf(stderr, "zconv: '%s' is too large\n", key);
    } else {
        data.resize(static_cast<size_t>(info.size));
        ok = zpk_read(pack, static_cast<uint64_t>(index), 0, data.data(), data.size()) == Z_OK;
        if (!ok)
            std::fprintf(stderr, "zconv: cannot read '%s'\n", key);
    }
    zpk_close(pack);
    return ok;
}

static int cmd_fonttwin(const char *pack_path, const char *key, const char *out_path) {
    std::vector<uint8_t> file, twin;
    if (!load_entry(pack_path, key, file))
        return 1;
    std::string error;
    if (!x1::build_font_twin(file.data(), file.size(), twin, error)) {
        std::fprintf(stderr, "zconv: '%s': %s\n", key, error.c_str());
        return 1;
    }
    std::FILE *out = std::fopen(out_path, "wb");
    if (!out || std::fwrite(twin.data(), 1, twin.size(), out) != twin.size()) {
        std::fprintf(stderr, "zconv: cannot write '%s'\n", out_path);
        if (out)
            std::fclose(out);
        return 1;
    }
    std::fclose(out);
    x1::FontTwinView view;
    x1::parse_font_twin(twin.data(), twin.size(), view, error);
    std::printf("%s: %u sheets of %u x %u, %u cells of %u x %u, content key %s, %zu bytes\n", key, view.sheet_count,
                view.sheet_width, view.sheet_height, view.cell_count(), view.cell_width, view.cell_height,
                x1::hash_text(view.content_key).c_str(), twin.size());
    return 0;
}

/* A contact sheet: every sheet of the twin, or one sheet, or a range of cells enlarged with
 * a line between the cells. Coverage is written as grey on black. */
static int cmd_fontpng(int argc, char **argv) {
    const char *pack_path = argv[2], *key = argv[3], *out_path = argv[4];
    long sheet = -1, first = -1, count = 256, zoom = 2;
    for (int i = 5; i < argc; i++) {
        struct {
            const char *name;
            long *value;
        } const options[] = {{"--sheet", &sheet}, {"--cell", &first}, {"--count", &count}, {"--zoom", &zoom}};
        bool known = false;
        for (const auto &o : options) {
            if (!std::strcmp(argv[i], o.name) && i + 1 < argc) {
                *o.value = std::strtol(argv[++i], nullptr, 0);
                known = true;
                break;
            }
        }
        if (!known) {
            std::fprintf(stderr, "zconv: unknown or incomplete option '%s'\n", argv[i]);
            return 2;
        }
    }
    std::vector<uint8_t> file, twin;
    if (!load_entry(pack_path, key, file))
        return 1;
    std::string error;
    x1::FontTwinView view;
    if (!x1::build_font_twin(file.data(), file.size(), twin, error) ||
        !x1::parse_font_twin(twin.data(), twin.size(), view, error)) {
        std::fprintf(stderr, "zconv: '%s': %s\n", key, error.c_str());
        return 1;
    }
    if (sheet >= static_cast<long>(view.sheet_count) || zoom < 1 || zoom > 8 || count < 1 ||
        first >= static_cast<long>(view.cell_count())) {
        std::fprintf(stderr, "zconv: fontpng needs --sheet, --cell, --count and --zoom within range\n");
        return 2;
    }
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> picture;
    if (first >= 0) {
        /* Cells in rows of 16, each with a one-pixel border to its right and below. */
        uint32_t z = static_cast<uint32_t>(zoom), per_row = 16;
        uint32_t cells = static_cast<uint32_t>(std::min<long>(count, view.cell_count() - first));
        uint32_t step_x = view.cell_width * z + 1, step_y = view.cell_height * z + 1;
        width = per_row * step_x;
        height = (cells + per_row - 1) / per_row * step_y;
        picture.assign(static_cast<size_t>(width) * height, 64);
        for (uint32_t n = 0; n < cells; n++) {
            uint32_t s = 0, cx = 0, cy = 0;
            view.cell_rect(static_cast<uint32_t>(first) + n, s, cx, cy);
            const uint8_t *pixels = view.sheet(s);
            for (uint32_t y = 0; y < view.cell_height * z; y++)
                for (uint32_t x = 0; x < view.cell_width * z; x++)
                    picture[static_cast<size_t>(n / per_row * step_y + y) * width + n % per_row * step_x + x] =
                        pixels[static_cast<size_t>(cy + y / z) * view.sheet_width + cx + x / z];
        }
    } else if (sheet >= 0) {
        width = view.sheet_width;
        height = view.sheet_height;
        picture.assign(view.sheet(static_cast<uint32_t>(sheet)),
                       view.sheet(static_cast<uint32_t>(sheet)) + static_cast<size_t>(width) * height);
    } else {
        /* All sheets, two in a row. */
        uint32_t columns = 2, rows = (view.sheet_count + 1) / 2;
        width = view.sheet_width * columns;
        height = view.sheet_height * rows;
        picture.assign(static_cast<size_t>(width) * height, 0);
        for (uint32_t s = 0; s < view.sheet_count; s++)
            for (uint32_t y = 0; y < view.sheet_height; y++)
                std::memcpy(&picture[static_cast<size_t>(s / columns * view.sheet_height + y) * width +
                                     s % columns * view.sheet_width],
                            view.sheet(s) + static_cast<size_t>(y) * view.sheet_width, view.sheet_width);
    }
    if (!stbi_write_png(out_path, static_cast<int>(width), static_cast<int>(height), 1, picture.data(),
                        static_cast<int>(width))) {
        std::fprintf(stderr, "zconv: cannot write '%s'\n", out_path);
        return 1;
    }
    return 0;
}

/* Reads a texture set from a pack. */
static bool load_xtx(const char *pack_path, const char *key, x1::XtxFile &xtx) {
    int error = 0;
    ZpkPack *pack = zpk_open(pack_path, &error);
    if (!pack) {
        std::fprintf(stderr, "zconv: cannot open the pack '%s' (%d)\n", pack_path, error);
        return false;
    }
    bool ok = false;
    int64_t index = zpk_find(pack, key, 0);
    ZpkEntryInfo info;
    if (index < 0 || zpk_entry_info(pack, static_cast<uint64_t>(index), &info) != Z_OK) {
        std::fprintf(stderr, "zconv: the pack has no entry '%s'\n", key);
    } else if (info.size > (64u << 20)) {
        std::fprintf(stderr, "zconv: '%s' is too large for a texture set\n", key);
    } else {
        std::vector<uint8_t> data(static_cast<size_t>(info.size));
        if (zpk_read(pack, static_cast<uint64_t>(index), 0, data.data(), data.size()) != Z_OK)
            std::fprintf(stderr, "zconv: cannot read '%s'\n", key);
        else if (!xtx.parse(data.data(), data.size()))
            std::fprintf(stderr, "zconv: '%s': %s\n", key, xtx.error().c_str());
        else
            ok = true;
    }
    zpk_close(pack);
    return ok;
}

static int cmd_xtxinfo(const char *pack_path, const char *key) {
    x1::XtxFile xtx;
    if (!load_xtx(pack_path, key, xtx))
        return 1;
    std::printf("%zu rectangles\n", xtx.rects().size());
    std::printf("  #  width height  bw   vram words  block   quadwords   data at\n");
    for (size_t i = 0; i < xtx.rects().size(); i++) {
        const x1::XtxRect &r = xtx.rects()[i];
        std::printf("%3zu  %5u %6u %3u%s %12u %6u %11u  0x%07x\n", i, r.width, r.height, r.buffer_width,
                    r.stored_buffer_width ? " " : "*", r.vram_offset, r.vram_offset / 64, r.data_quadwords,
                    r.data_offset);
    }
    return 0;
}

static int cmd_texture(int argc, char **argv) {
    const char *pack_path = argv[2], *key = argv[3], *out_path = argv[4];
    long psm = 8, tbp = 0, tbw = -1, w = 0, h = 0, x = 0, y = 0, cbp = -1;
    for (int i = 5; i < argc; i++) {
        struct {
            const char *name;
            long *value;
        } const options[] = {{"--psm", &psm}, {"--tbp", &tbp}, {"--tbw", &tbw}, {"--w", &w},
                             {"--h", &h},     {"--x", &x},     {"--y", &y},     {"--cbp", &cbp}};
        bool known = false;
        for (const auto &o : options) {
            if (!std::strcmp(argv[i], o.name) && i + 1 < argc) {
                *o.value = std::strtol(argv[++i], nullptr, 0);
                known = true;
                break;
            }
        }
        if (!known) {
            std::fprintf(stderr, "zconv: unknown or incomplete option '%s'\n", argv[i]);
            return 2;
        }
    }
    if ((psm != 8 && psm != 4 && psm != 32) || tbp < 0 || tbw < 1 || tbw > 64 || w < 1 || h < 1 || w > 4096 ||
        h > 4096 || x < 0 || y < 0 || x > 4096 || y > 4096) {
        std::fprintf(stderr, "zconv: texture needs --psm 8, 4 or 32, --tbw, --w and --h within range\n");
        return 2;
    }
    if (psm != 32 && cbp < 0)
        std::fprintf(stderr, "zconv: no --cbp given, the indices are written as grey levels\n");
    x1::XtxFile xtx;
    if (!load_xtx(pack_path, key, xtx))
        return 1;
    x1::TextureMemory memory;
    if (!xtx.load_into(memory))
        std::fprintf(stderr, "zconv: a rectangle reaches outside the texture area\n");

    size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
    std::vector<uint8_t> rgba(count * 4);
    uint32_t ux = static_cast<uint32_t>(x), uy = static_cast<uint32_t>(y);
    uint32_t uw = static_cast<uint32_t>(w), uh = static_cast<uint32_t>(h);
    uint32_t base = static_cast<uint32_t>(tbp), width = static_cast<uint32_t>(tbw);
    bool inside = true;
    if (psm == 32) {
        std::vector<uint32_t> pixels(count);
        inside = memory.read_ct32(base, width, ux, uy, uw, uh, pixels.data());
        x1::decode_ct32(pixels.data(), count, rgba.data());
    } else {
        std::vector<uint8_t> indices(count);
        inside = psm == 8 ? memory.read_t8(base, width, ux, uy, uw, uh, indices.data())
                          : memory.read_t4(base, width, ux, uy, uw, uh, indices.data());
        uint32_t palette[256];
        if (cbp >= 0) {
            inside &= memory.read_palette(static_cast<uint32_t>(cbp), psm == 4, palette);
        } else {
            for (uint32_t i = 0; i < 256; i++) {
                uint32_t level = psm == 4 ? (i & 15) * 17 : i;
                palette[i] = 0x80000000u | level * 0x010101u;
            }
        }
        x1::decode_indexed(indices.data(), count, palette, rgba.data());
    }
    if (!inside)
        std::fprintf(stderr, "zconv: part of the window is outside the texture area and reads as zero\n");
    x1::alpha_to_full_scale(rgba.data(), count);
    if (!stbi_write_png(out_path, static_cast<int>(w), static_cast<int>(h), 4, rgba.data(), static_cast<int>(w) * 4)) {
        std::fprintf(stderr, "zconv: cannot write '%s'\n", out_path);
        return 1;
    }
    return 0;
}

/* Opens the render pack that goes with a pack path: the pack itself when it is a render pack,
 * else the render.zpk in the same folder. Null when there is none. */
static ZpkPack *open_render_pack(const char *pack_path) {
    int error = 0;
    ZpkPack *pack = zpk_open(pack_path, &error);
    if (pack && zpk_kind(pack) == ZPK_KIND_RENDER)
        return pack;
    if (pack)
        zpk_close(pack);
    std::filesystem::path beside = std::filesystem::path(pack_path).parent_path() / "render.zpk";
    pack = zpk_open(beside.string().c_str(), &error);
    if (pack && zpk_kind(pack) != ZPK_KIND_RENDER) {
        zpk_close(pack);
        pack = nullptr;
    }
    return pack;
}

static bool read_pack_entry(const ZpkPack *pack, const std::string &name, std::vector<uint8_t> &data) {
    int64_t index = zpk_find(pack, name.c_str(), 0);
    ZpkEntryInfo info;
    if (index < 0 || zpk_entry_info(pack, static_cast<uint64_t>(index), &info) != Z_OK)
        return false;
    data.resize(static_cast<size_t>(info.size));
    return zpk_read(pack, static_cast<uint64_t>(index), 0, data.data(), data.size()) == Z_OK;
}

/* Reads the twin of a game path, or of a content key given as 32 hexadecimal digits, from a
 * render pack. */
static bool read_twin(const ZpkPack *render, const std::string &key, std::vector<uint8_t> &twin) {
    std::vector<uint8_t> content_key;
    if (read_pack_entry(render, x1::kTwinPathPrefix + key, content_key) && content_key.size() == 16)
        return read_pack_entry(render, x1::twin_entry_name(content_key.data()), twin);
    return key.size() == 32 && read_pack_entry(render, key, twin);
}

/* Gets the texture set twin of a set: from the render pack when there is one with the set,
 * else built from the main pack with the windows of the table, or with the default windows
 * for a set that the table does not have. The key is a game path, a model path followed by
 * "#set" for an embedded set, or a content key. */
static bool make_texture_twin(const char *pack_path, const char *key, std::vector<uint8_t> &twin) {
    if (ZpkPack *render = open_render_pack(pack_path)) {
        bool found = read_twin(render, key, twin);
        zpk_close(render);
        if (found)
            return true;
    }
    std::vector<uint8_t> file;
    if (!load_entry(pack_path, key, file))
        return false;
    std::string error;
    if (x1::is_effect_file(file.data(), file.size())) {
        std::fprintf(stderr,
                     "zconv: no render pack has '%s': built from the file alone, without the image pairs "
                     "that the scripts of other effect files name\n",
                     key);
        x1::EffectTwinReport report;
        if (!x1::build_effect_twin(file.data(), file.size(), {}, twin, report, error) || twin.empty()) {
            std::fprintf(stderr, "zconv: '%s': %s\n", key, twin.empty() && error.empty() ? "no images" : error.c_str());
            return false;
        }
        return true;
    }
    x1::TextureSetSource source;
    if (!source.load_xtx(file.data(), file.size(), error)) {
        std::fprintf(stderr, "zconv: '%s': %s\n", key, error.c_str());
        return false;
    }
    std::vector<x1::TextureWindow> windows;
    std::vector<uint32_t> flags;
    if (const x1::TextureSetSpec *spec = x1::find_texture_set_spec(key)) {
        windows.assign(spec->windows, spec->windows + spec->window_count);
        flags.assign(windows.size(), x1::kTextureImageFromTable);
    } else {
        std::fprintf(stderr,
                     "zconv: no render pack has '%s': built with the default windows, without those of "
                     "the models that use the set\n",
                     key);
        source.default_windows(windows, flags);
    }
    if (!x1::build_texture_twin(source, windows.data(), flags.data(), windows.size(), twin, error)) {
        std::fprintf(stderr, "zconv: '%s': %s\n", key, error.c_str());
        return false;
    }
    return true;
}

static bool write_png(const std::string &path, const uint8_t *pixels, uint32_t width, uint32_t height, bool opaque) {
    size_t count = static_cast<size_t>(width) * height;
    std::vector<uint8_t> rgba(pixels, pixels + count * 4);
    x1::alpha_to_full_scale(rgba.data(), count);
    if (opaque)
        for (size_t i = 0; i < count; i++)
            rgba[i * 4 + 3] = 255;
    if (!stbi_write_png(path.c_str(), static_cast<int>(width), static_cast<int>(height), 4, rgba.data(),
                        static_cast<int>(width) * 4)) {
        std::fprintf(stderr, "zconv: cannot write '%s'\n", path.c_str());
        return false;
    }
    return true;
}

/* Writes the image of every material of a model, as its twin in the render pack resolves it
 * against the twin of the texture set the model was paired with. */
static int cmd_modeltex(int argc, char **argv) {
    const char *pack_path = argv[2], *key = argv[3];
    const std::filesystem::path out = argv[4];
    bool opaque = argc >= 6 && !std::strcmp(argv[5], "--opaque");
    ZpkPack *render = open_render_pack(pack_path);
    if (!render) {
        std::fprintf(stderr, "zconv: there is no render pack at or beside '%s': run 'zconv twins' first\n", pack_path);
        return 1;
    }
    std::vector<uint8_t> model_bytes, set_bytes;
    x1::ModelTwin model;
    x1::TextureTwinView set;
    std::string error;
    int result = 1;
    if (!read_twin(render, key, model_bytes)) {
        std::fprintf(stderr, "zconv: the render pack has no model twin of '%s'\n", key);
    } else if (!x1::parse_model_twin(model_bytes.data(), model_bytes.size(), model, error)) {
        std::fprintf(stderr, "zconv: '%s': %s\n", key, error.c_str());
    } else if (model.bindings.empty()) {
        std::fprintf(stderr, "zconv: '%s' was not paired with a texture set\n", key);
    } else if (!read_pack_entry(render, x1::twin_entry_name(model.bindings[0].set_key), set_bytes) ||
               !x1::parse_texture_twin(set_bytes.data(), set_bytes.size(), set, error)) {
        std::fprintf(stderr, "zconv: the texture set twin %s of '%s' cannot be read\n",
                     x1::hash_text(model.bindings[0].set_key).c_str(), key);
    } else {
        static const char *const kRules[] = {"none",   "same name",     "body",        "embedded",
                                             "prefix", "effect script", "card picture"};
        std::error_code ignored;
        std::filesystem::create_directories(out, ignored);
        std::printf("%s: %zu materials, %zu bindings. Texture set %s (%s), %zu images\n", key, model.materials.size(),
                    model.bindings.size(), x1::hash_text(model.bindings[0].set_key).c_str(),
                    model.bindings[0].pairing < 7 ? kRules[model.bindings[0].pairing] : "?", set.images.size());
        result = 0;
        for (size_t mi = 0; mi < model.materials.size(); mi++) {
            const x1::ModelTwinTexture *textures[2] = {&model.materials[mi].texture, &model.materials[mi].reflection};
            std::string block;
            for (const x1::ModelTwinBlock &b : model.blocks) {
                for (uint32_t r = 0; r < b.run_count && block.empty(); r++)
                    if (model.runs[b.first_run + r].material == mi)
                        block.assign(b.name, strnlen(b.name, 32));
            }
            for (int k = 0; k < 2; k++) {
                const x1::ModelTwinTexture &t = *textures[k];
                if (t.mode != 1)
                    continue;
                char name[64];
                std::snprintf(name, sizeof(name), "material_%03zu%s.png", mi, k ? "_reflection" : "");
                std::printf("  material %3zu%s (%s): format 0x%02x, base block %u, %u x %u at (%u, %u), palette %d: ",
                            mi, k ? " reflection" : "", block.c_str(), t.pixel_format, t.base_block, t.width, t.height,
                            t.x, t.y, static_cast<int>(t.palette_block));
                if (t.status != x1::kModelTextureResolved || t.image >= set.images.size()) {
                    std::printf("not in the set\n");
                    continue;
                }
                const x1::TextureTwinImage &image = set.images[t.image];
                std::printf("image %u\n", t.image);
                if (!write_png((out / name).string(), image.rgba, image.width, image.height, opaque))
                    result = 1;
            }
        }
    }
    zpk_close(render);
    return result;
}

static int cmd_texturetwin(const char *pack_path, const char *key, const char *out_path) {
    std::vector<uint8_t> twin;
    if (!make_texture_twin(pack_path, key, twin))
        return 1;
    FILE *out = std::fopen(out_path, "wb");
    if (!out || std::fwrite(twin.data(), 1, twin.size(), out) != twin.size()) {
        std::fprintf(stderr, "zconv: cannot write '%s'\n", out_path);
        if (out)
            std::fclose(out);
        return 1;
    }
    std::fclose(out);
    x1::TextureTwinView view;
    std::string error;
    x1::parse_texture_twin(twin.data(), twin.size(), view, error);
    std::printf("texture set twin of %s: key %s, %zu bytes, %zu images\n", key, x1::hash_text(view.content_key).c_str(),
                twin.size(), view.images.size());
    for (size_t i = 0; i < view.images.size(); i++) {
        const x1::TextureTwinImage &image = view.images[i];
        std::printf("  image %zu: %u x %u, window base block %u, buffer width %u, format 0x%02x, at (%u, %u), "
                    "palette block %d, flags %u\n",
                    i, image.width, image.height, image.window.base_block, image.window.buffer_width,
                    image.window.pixel_format, image.window.x, image.window.y,
                    static_cast<int>(image.window.palette_block), image.flags);
    }
    return 0;
}

/* One image of a texture set twin as a picture. Alpha is spread to the full scale, or
 * dropped with --opaque so that pixels without alpha can be looked at too. */
static int cmd_texturepng(int argc, char **argv) {
    const char *pack_path = argv[2], *key = argv[3], *out_path = argv[4];
    long image_index = 0;
    bool opaque = false;
    for (int i = 5; i < argc; i++) {
        if (!std::strcmp(argv[i], "--image") && i + 1 < argc) {
            image_index = std::strtol(argv[++i], nullptr, 0);
        } else if (!std::strcmp(argv[i], "--opaque")) {
            opaque = true;
        } else {
            std::fprintf(stderr, "zconv: unknown or incomplete option '%s'\n", argv[i]);
            return 2;
        }
    }
    std::vector<uint8_t> twin;
    if (!make_texture_twin(pack_path, key, twin))
        return 1;
    x1::TextureTwinView view;
    std::string error;
    if (!x1::parse_texture_twin(twin.data(), twin.size(), view, error)) {
        std::fprintf(stderr, "zconv: %s\n", error.c_str());
        return 1;
    }
    if (image_index < 0 || static_cast<size_t>(image_index) >= view.images.size()) {
        std::fprintf(stderr, "zconv: the twin has %zu images\n", view.images.size());
        return 2;
    }
    const x1::TextureTwinImage &image = view.images[static_cast<size_t>(image_index)];
    return write_png(out_path, image.rgba, image.width, image.height, opaque) ? 0 : 1;
}

/* The render pack of a pack of Episode III: render.zpk from the common pack, render1.zpk or render2.zpk
 * from the pack of a disc (x3_convert.h). */
static int cmd_twins_x3(const char *pack_path, const char *output) {
    x3::ConvertOptions options;
    options.output_dir = output;
    x3::RenderPackReport report;
    const std::string name = std::string(pack_path).substr(std::string(pack_path).find_last_of("/\\") + 1);
    const bool disc = name == x3::pack_name(1) || name == x3::pack_name(2);
    int result = disc ? x3::build_disc_render_pack(pack_path, options, report)
                      : x3::build_render_pack(pack_path, options, report);
    for (const std::string &note : report.notes)
        std::fprintf(stderr, "zconv: no twin: %s\n", note.c_str());
    if (result != Z_OK) {
        std::fprintf(stderr, "zconv: %s\n", report.error.c_str());
        return 1;
    }
    auto n = [](uint64_t v) { return static_cast<unsigned long long>(v); };
    std::printf("%s: %llu twins written, %llu paths, %llu files not in the pack, %llu files, sets or models "
                "without a twin\n",
                report.pack_path.c_str(), n(report.twins_written), n(report.paths_written), n(report.sources_missing),
                n(report.failed));
    std::printf("fonts: %llu. Picture sheets: %llu files, %llu twins\n", n(report.fonts), n(report.sheet_files),
                n(report.sheet_twins));
    std::printf("texture sets: %llu loose files, %llu containers, %llu containers inside other files, %llu found "
                "at multiples of 16 bytes; %llu sets read, %llu set twins with %llu images, %llu of them with %llu "
                "smaller levels; %llu mipmapped materials asking other levels than one before them\n",
                n(report.texture_files), n(report.texture_containers), n(report.texture_embedded),
                n(report.scanned_texture_files), n(report.texture_sets_read), n(report.texture_sets),
                n(report.texture_images), n(report.texture_mipmapped), n(report.texture_levels),
                n(report.mipmap_conflicts));
    const x3::PxyForms &f = report.forms;
    std::printf("models: %llu loose files, %llu container sections, %llu event packs, %llu found at multiples of 16 "
                "bytes; %llu read, %llu twins (%.1f MiB), %llu without a twin (%llu for their vertex-format word)\n",
                n(report.model_files), n(report.model_containers), n(report.event_packs), n(report.scanned_models),
                n(report.models_read), n(report.model_twins), static_cast<double>(report.model_bytes) / 1048576.0,
                n(report.model_failed), n(report.model_unknown_format));
    std::printf("model forms: %llu models (%llu map models, %llu second models, %llu without water), %llu "
                "materials, %llu with a texture animation; %llu batches: %llu float with normals, %llu fixed point, "
                "%llu without normals (%llu in map models, %llu in lit models)\n",
                n(f.models), n(f.map_models), n(f.second_models), n(f.no_water), n(f.materials), n(f.frame_materials),
                n(f.batches), n(f.float_batches), n(f.fixed_point_batches), n(f.no_normal_batches),
                n(f.no_normal_map_batches), n(f.no_normal_lit_batches));
    for (const auto &v : f.vertex_format)
        std::printf("  vertex-format word 0x%x: %llu materials\n", v.first, n(v.second));
    std::printf("effect files: %llu files and %llu sections of motion containers (%llu empty), %llu twins with %llu "
                "pictures, %.1f MiB (%llu images, %llu palettes; pictures of images by script pairs %llu, by names "
                "%llu, guessed %llu; %llu without a picture, %llu common pairs refused, %llu out of reach)\n",
                n(report.effect_files), n(report.effect_sections), n(report.effect_empty), n(report.effect_twins),
                n(report.effect_pictures), static_cast<double>(report.effect_bytes) / 1048576.0,
                n(report.effect_images), n(report.effect_palettes), n(report.effect_images_from_scripts),
                n(report.effect_images_from_names), n(report.effect_images_guessed), n(report.effect_images_failed),
                n(report.effect_pairs_refused), n(report.effect_unreachable));
    return 0;
}

/* Every Xc container of the packs of Episode III unpacked and checked: the files that start with
 * one, and the containers inside other files at a multiple of 16 bytes. */
static int cmd_xc(int argc, char **argv) {
    struct Count {
        uint64_t files = 0, stored = 0, unpacked = 0;
    };
    std::map<std::string, Count> by_version, by_kind, embedded, types, inside_events, episode2_readers;
    uint64_t failed = 0, scanned = 0;
    std::vector<uint8_t> data, out;
    auto extension = [](const std::string &path) {
        size_t dot = path.rfind('.');
        std::string e = dot == std::string::npos ? std::string("(none)") : path.substr(dot);
        for (char &c : e)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return e;
    };
    auto version_name = [](uint16_t v) {
        char text[16];
        std::snprintf(text, sizeof(text), "0x%04x", v);
        return std::string(text);
    };
    for (int a = 2; a < argc; a++) {
        int error = 0;
        ZpkPack *pack = zpk_open(argv[a], &error);
        if (!pack) {
            std::fprintf(stderr, "zconv: cannot open the pack '%s' (%d)\n", argv[a], error);
            return 1;
        }
        for (uint64_t index = 0; index < zpk_entry_count(pack); index++) {
            ZpkEntryInfo info;
            if (zpk_entry_info(pack, index, &info) != Z_OK || info.key[0] == '.')
                continue;
            const std::string path = info.key, ext = extension(path);
            Count &type = types[ext];
            type.files++;
            type.stored += info.size;
            /* Which of Episode II's readers read the files of the same kind. */
            if (ext == ".esd" || ext == ".esp" || ext == ".pxy") {
                data.resize(static_cast<size_t>(info.size));
                if (zpk_read(pack, index, 0, data.data(), data.size()) == Z_OK) {
                    bool read = false;
                    if (ext == ".pxy") {
                        x2::PxyFile model;
                        read = model.parse(data.data(), data.size());
                    } else {
                        read = x2::is_effect_file(data.data(), data.size());
                    }
                    Count &c = episode2_readers[ext + (read ? " read" : " not read")];
                    c.files++;
                    c.stored += data.size();
                }
            }
            /* Streams hold no container. */
            if (ext == ".sfd" || ext == ".adx" || ext == ".jpg" || ext == ".png" || ext == ".bmp")
                continue;
            data.resize(static_cast<size_t>(info.size));
            if (zpk_read(pack, index, 0, data.data(), data.size()) != Z_OK) {
                std::fprintf(stderr, "zconv: cannot read '%s'\n", path.c_str());
                failed++;
                continue;
            }
            scanned++;
            std::string why;
            x3::XcHeader header;
            if (x3::is_xc(data.data(), data.size())) {
                bool ok = x3::xc_unpack(data.data(), data.size(), out, why, &header);
                if (ok && header.header_size + header.stored_size != data.size())
                    ok = false, why = "the header and the stored size are not the length of the file";
                std::vector<x3::XcSection> sections;
                if (ok && !x3::xc_sections(header, out.data(), out.size(), sections, why))
                    ok = false;
                if (!ok) {
                    std::printf("%s: %s\n", path.c_str(), why.c_str());
                    failed++;
                    continue;
                }
                /* The models and texture sets inside the unpacked event packs, at multiples of 16 bytes. */
                if (header.version == x3::kXcLz16) {
                    for (size_t at = 0; at + 0x90 <= out.size(); at += 16) {
                        size_t length = 0;
                        if (x2::is_txy(out.data() + at, out.size() - at, length)) {
                            inside_events["texture sets (txy)"].files++;
                            inside_events["texture sets (txy)"].stored += length;
                        } else if (!std::memcmp(out.data() + at, "pxy", 4)) {
                            inside_events["models (pxy)"].files++;
                        }
                    }
                }
                for (Count *c : {&by_version[version_name(header.version)],
                                 &by_kind[ext + " " + version_name(header.version)]}) {
                    c->files++;
                    c->stored += data.size();
                    c->unpacked += out.size();
                }
                continue;
            }
            for (size_t at = 16; at + x3::kXcShortHeaderSize <= data.size(); at += 16) {
                if (data[at] != 'X' || data[at + 1] != 'c')
                    continue;
                const size_t length = x3::xc_length(data.data() + at, data.size() - at);
                if (length == 0 || !x3::xc_unpack(data.data() + at, length, out, why, &header))
                    continue;
                Count &c = embedded[path + " " + version_name(header.version)];
                c.files++;
                c.stored += length;
                c.unpacked += out.size();
                at += ((length + 15) & ~static_cast<size_t>(15)) - 16;
            }
        }
        zpk_close(pack);
    }
    auto print = [](const char *title, const std::map<std::string, Count> &counts) {
        std::printf("%s\n", title);
        for (const auto &c : counts)
            std::printf("  %-28s %6llu files %13llu bytes stored %13llu unpacked\n", c.first.c_str(),
                        static_cast<unsigned long long>(c.second.files), static_cast<unsigned long long>(c.second.stored),
                        static_cast<unsigned long long>(c.second.unpacked));
    };
    print("by version:", by_version);
    print("by extension and version:", by_kind);
    print("inside other files:", embedded);
    print("inside the unpacked event packs (count, bytes):", inside_events);
    print("every entry by extension (count, bytes):", types);
    print("Episode II's readers on the files of the same kind (count, bytes):", episode2_readers);
    std::printf("%llu files read, %llu failed\n", static_cast<unsigned long long>(scanned),
                static_cast<unsigned long long>(failed));
    return failed ? 1 : 0;
}

/* The four sheets of a font twin of Episode III as one picture, two sheets in a row. */
static int cmd_x3font(const char *pack_path, const char *key, const char *out_path) {
    std::vector<uint8_t> file, twin;
    if (!load_entry(pack_path, key, file))
        return 1;
    std::string error;
    zgc::FontTwinView view;
    if (!x3::build_font_twin(file.data(), file.size(), twin, error) ||
        !zgc::parse_font_twin(twin.data(), twin.size(), view, error)) {
        std::fprintf(stderr, "zconv: '%s': %s\n", key, error.c_str());
        return 1;
    }
    const uint32_t columns = 2, rows = (view.sheet_count + 1) / 2;
    const uint32_t width = view.sheet_width * columns, height = view.sheet_height * rows;
    std::vector<uint8_t> picture(static_cast<size_t>(width) * height, 0);
    for (uint32_t s = 0; s < view.sheet_count; s++)
        for (uint32_t y = 0; y < view.sheet_height; y++)
            std::memcpy(&picture[static_cast<size_t>(s / columns * view.sheet_height + y) * width +
                                 s % columns * view.sheet_width],
                        view.sheet(s) + static_cast<size_t>(y) * view.sheet_width, view.sheet_width);
    if (!stbi_write_png(out_path, static_cast<int>(width), static_cast<int>(height), 1, picture.data(),
                        static_cast<int>(width))) {
        std::fprintf(stderr, "zconv: cannot write '%s'\n", out_path);
        return 1;
    }
    std::printf("%s: %u sheets, %u width pairs, proportional from cell %u, marks from cell %u, %zu bytes\n", key,
                view.sheet_count, view.width_entries, view.first_proportional_cell, view.first_small_cell,
                twin.size());
    return 0;
}

static int usage() {
    std::fprintf(stderr,
                 "usage:\n"
                 "  zconv info <disc>            identify a disc image or folder\n"
                 "  zconv ls <disc> [directory]  list a directory of the disc\n"
                 "  zconv list <disc> [--totals] list the files of the three archive groups\n"
        "  zconv identify <disc>        say which game, release, program and variant a disc is,\n"
        "                               and whether it is complete (status 1 when not, or of no game)\n"
        "  zconv convert <disc> <folder> [--skip-checks] [--level <1-22>]\n"
                 "                               write and verify the packs of the disc, then the render\n"
        "                               pack when the one in the folder is not current;\n"
        "                               --skip-checks converts a disc that is not complete as far\n"
        "                               as its archives can be read (for experts)\n"
                 "  zconv verify <pack>          re-read every entry of a pack\n"
                 "  zconv hash <disc> <file>     print the content hash of a file of the disc\n"
                 "  zconv xtxinfo <pack> <key>   print the upload rectangles of a texture set\n"
                 "  zconv texture <pack> <key> <out.png> --psm 8|4|32 --tbp <block> --tbw <units>\n"
                 "        --w <pixels> --h <pixels> [--x <px> --y <px>] [--cbp <block>]\n"
                 "                               read a window of a texture set into a picture\n"
                 "  zconv fonttwin <pack> <key> <out-file>  build the twin of a font file\n"
                 "  zconv fontpng <pack> <key> <out.png> [--sheet <n>] [--cell <first> --count <n> --zoom <n>]\n"
                 "                               write the decoded glyph sheets of a font as a picture\n"
                 "  zconv entry <pack> <key> <out-file>  write one entry of a pack to a file, for the study of a format\n"
                 "  zconv texturetwin <pack> <key> <out-file>  write the twin of a texture set and list its images\n"
                 "  zconv texturepng <pack> <key> <out.png> [--image <n>] [--opaque]\n"
                 "                               write one image of a texture set twin as a picture\n"
                 "        <pack> is a render pack, or a main pack with its render.zpk beside it. <key> is\n"
                 "        the game path of a set or of an effect file (.esd, .esp: one image per pair of\n"
                 "        an image and a palette), a model path with #set for an embedded set, or 32 digits\n"
                 "  zconv modeltex <pack> <model key> <out-folder> [--opaque]\n"
                 "                               write the image of every material of a model as a picture\n"
                 "  zconv twins <main.zpk> <folder> [--game x1|x2|x3] [--verbose] [--threads <n>]\n"
                 "                               rebuild the render pack from a main pack (for x3 also\n"
                 "                               from disc1.zpk or disc2.zpk: render1.zpk, render2.zpk)\n"
                 "  zconv xc <pack>...           unpack and check every Xc container of Episode III's packs\n"
                 "  zconv x3font <pack> <key> <out.png>  write the sheets of an Episode III font twin\n"
                 "%s%s",
                 zconv_glyphs_usage, zconv_saves_usage);
    return 2;
}

int main(int argc, char **argv) {
    zlog_add_console_sink();
    if (argc >= 3 && !std::strcmp(argv[1], "saves")) {
        int status = zconv_saves(argc, argv);
        return status >= 0 ? status : usage();
    }
    if (argc >= 3 && !std::strcmp(argv[1], "glyphcells")) {
        int status = zconv_glyphs(argc, argv);
        return status >= 0 ? status : usage();
    }
    if (argc >= 3 && !std::strcmp(argv[1], "info"))
        return cmd_info(argv[2]);
    if (argc >= 3 && !std::strcmp(argv[1], "ls"))
        return cmd_ls(argv[2], argc >= 4 ? argv[3] : "");
    if (argc >= 3 && !std::strcmp(argv[1], "list"))
        return cmd_list(argv[2], argc >= 4 && !std::strcmp(argv[3], "--totals"));
    if (argc >= 3 && !std::strcmp(argv[1], "identify"))
        return cmd_identify(argv[2]);
    if (argc >= 4 && !std::strcmp(argv[1], "convert")) {
        bool skip = false;
        int level = 0;
        for (int i = 4; i < argc; i++) {
            if (!std::strcmp(argv[i], "--skip-checks"))
                skip = true;
            else if (!std::strcmp(argv[i], "--level") && i + 1 < argc)
                level = std::atoi(argv[++i]);
        }
        if (level < 0 || level > 22) {
            std::fprintf(stderr, "zconv: --level takes 1 to 22\n");
            return 1;
        }
        return cmd_convert(argv[2], argv[3], skip, level);
    }
    if (argc >= 3 && !std::strcmp(argv[1], "verify"))
        return cmd_verify(argv[2]);
    if (argc >= 4 && !std::strcmp(argv[1], "hash"))
        return cmd_hash(argv[2], argv[3]);
    if (argc >= 4 && !std::strcmp(argv[1], "xtxinfo"))
        return cmd_xtxinfo(argv[2], argv[3]);
    if (argc >= 5 && !std::strcmp(argv[1], "texture"))
        return cmd_texture(argc, argv);
    if (argc >= 5 && !std::strcmp(argv[1], "fonttwin"))
        return cmd_fonttwin(argv[2], argv[3], argv[4]);
    if (argc >= 5 && !std::strcmp(argv[1], "fontpng"))
        return cmd_fontpng(argc, argv);
    if (argc >= 3 && !std::strcmp(argv[1], "xc"))
        return cmd_xc(argc, argv);
    if (argc >= 5 && !std::strcmp(argv[1], "x3font"))
        return cmd_x3font(argv[2], argv[3], argv[4]);
    if (argc >= 3 && !std::strcmp(argv[1], "pxycensus"))
        return cmd_pxycensus(argv[2], argc >= 4 ? argv[3] : nullptr);
    if (argc >= 5 && !std::strcmp(argv[1], "entry")) {
        std::vector<uint8_t> data;
        if (!load_entry(argv[2], argv[3], data))
            return 1;
        FILE *out = std::fopen(argv[4], "wb");
        if (!out || std::fwrite(data.data(), 1, data.size(), out) != data.size()) {
            std::fprintf(stderr, "zconv: cannot write '%s'\n", argv[4]);
            if (out)
                std::fclose(out);
            return 1;
        }
        std::fclose(out);
        return 0;
    }
    if (argc >= 5 && !std::strcmp(argv[1], "texturetwin"))
        return cmd_texturetwin(argv[2], argv[3], argv[4]);
    if (argc >= 5 && !std::strcmp(argv[1], "texturepng"))
        return cmd_texturepng(argc, argv);
    if (argc >= 5 && !std::strcmp(argv[1], "modeltex"))
        return cmd_modeltex(argc, argv);
    if (argc >= 4 && !std::strcmp(argv[1], "twins")) {
        bool verbose = false, second_game = false, third_game = false;
        unsigned threads = 0;
        for (int i = 4; i < argc; i++) {
            if (!std::strcmp(argv[i], "--verbose"))
                verbose = true;
            else if (!std::strcmp(argv[i], "--game") && i + 1 < argc && !std::strcmp(argv[i + 1], "x1"))
                i++;
            else if (!std::strcmp(argv[i], "--game") && i + 1 < argc && !std::strcmp(argv[i + 1], "x2"))
                second_game = true, i++;
            else if (!std::strcmp(argv[i], "--game") && i + 1 < argc && !std::strcmp(argv[i + 1], "x3"))
                third_game = true, i++;
            else if (!std::strcmp(argv[i], "--threads") && i + 1 < argc)
                threads = static_cast<unsigned>(std::strtoul(argv[++i], nullptr, 10));
            else
                return usage();
        }
        if (second_game)
            return cmd_twins_x2(argv[2], argv[3]);
        if (third_game)
            return cmd_twins_x3(argv[2], argv[3]);
        return cmd_twins(argv[2], argv[3], verbose, threads);
    }
    return usage();
}
