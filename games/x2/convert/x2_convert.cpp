#include "x2_convert.h"

#include "engine/zgc_arx.h"
#include "engine/zgc_parallel.h"
#include "engine/zgc_texture_twin.h"
#include "engine/zgc_twin_source.h"
#include "x2_effect_twin.h"
#include "x2_model_twin.h"
#include "x2_texture_windows.h"
#include "x2_txy.h"
#include "zohar/zfs.h"
#include "zohar/zgame.h"
#include "zohar/zlog.h"

#include <xxhash.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace x2 {

namespace {

/* The releases of the game, two discs each, both with the program of the first disc's code.
 * Sources:
 *   SLUS-20892, SLUS-21133  the North American discs, whose program the module's code follows; the
 *                           program's card folder is BASLUS-20892Xeno2.
 *   SLPS-25368, SLPS-25369  the Japanese release, SLPS-25366 and SLPS-25367 its premium box, and
 *                           SLPS-73224 and SLPS-73225 its budget reissue ("PlayStation 2 the
 *                           Best"): from the public disc and serial databases.
 *   SLES-82034, SLES-82035  the European release, from the public serial databases. One listing
 *                           gives the prefix SCES for the same numbers: uncertain, so both are
 *                           listed. */
const zgc::Release kReleases[] = {
    {"SLUS_208.92", "SLUS-20892", "SLUS-20892", "North America", 0},
    {"SLUS_211.33", "SLUS-21133", "SLUS-20892", "North America", 1},
    {"SLPS_253.68", "SLPS-25368", "SLPS-25368", "Japan", 0},
    {"SLPS_253.69", "SLPS-25369", "SLPS-25368", "Japan", 1},
    {"SLPS_253.66", "SLPS-25366", "SLPS-25366", "Japan (premium box)", 0},
    {"SLPS_253.67", "SLPS-25367", "SLPS-25366", "Japan (premium box)", 1},
    {"SLPS_732.24", "SLPS-73224", "SLPS-73224", "Japan (reissue)", 0},
    {"SLPS_732.25", "SLPS-73225", "SLPS-73224", "Japan (reissue)", 1},
    {"SLES_820.34", "SLES-82034", "SLES-82034", "Europe", 0},
    {"SLES_820.35", "SLES-82035", "SLES-82034", "Europe", 1},
    {"SCES_820.34", "SCES-82034", "SCES-82034", "Europe", 0},
    {"SCES_820.35", "SCES-82035", "SCES-82034", "Europe", 1},
};

/* The catalog of known variants (Variant in x2_convert.h). */
const Variant kVariants[] = {
    {"SLUS-20892",
     "SLUS_208.92",
     "ad89bff3dff415281c9d2dbe9683ad66",
     1,
     {"8bbe5bfdbb3b70bc5840b0b63f795322", "7d0ddfafe40a1a14738a8cdb620bb93f"},
     {8605, 233}},
    {"SLUS-21133",
     "SLUS_211.33",
     "ad89bff3dff415281c9d2dbe9683ad66",
     2,
     {"8bbe5bfdbb3b70bc5840b0b63f795322", "cf66bd2999b6988eaa98f35d37513d7d"},
     {8605, 192}},
    {"SLPS-25368",
     "SLPS_253.68",
     "c5b3aa2db8825ed3d0e1f013eb2d3e18",
     1,
     {"5737a9e1cf952f6c34a61e2ce7bb65ee", "76a3c380c6829e3fdbd53f1600095fe0"},
     {8233, 233}},
    {"SLPS-25369",
     "SLPS_253.69",
     "c5b3aa2db8825ed3d0e1f013eb2d3e18",
     2,
     {"5737a9e1cf952f6c34a61e2ce7bb65ee", "f25997992deca3540f4032e48a771327"},
     {8233, 192}},
};

/* The files of the common group that the module's code reads on its way to the title screen,
 * which it cannot start without: the font (font1.us for North America, font1.tex for Japan), the
 * system sounds, the credits and the title. Checked for the programs the code plays; another
 * program reads files of its own. */
const char *const kNeededFiles[] = {
    "sound\\vsf\\SYS_SE.vsf", "sound\\vsf\\SYS_SE.prj", "credit.bin", "yajima\\titleobj.xtx",
    "yajima\\title.bin",      "yajima\\titlebg2.bin",   "yajima\\M-01.adx",
};

const char *needed_font_file(const char *program) {
    return program && std::strcmp(program, "SLPS-25368") == 0 ? "font1.tex" : "font1.us";
}

bool same_path(const std::string &a, const char *b) {
    if (a.size() != std::strlen(b))
        return false;
    for (size_t i = 0; i < a.size(); i++)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

const zgc::Release *find_release(const char *boot_file) {
    return zgc::find_release(kReleases, sizeof(kReleases) / sizeof(kReleases[0]), boot_file);
}

/* The program a pack of the folder was converted from, from its manifest: its own line, or for a
 * pack written before its manifest named the program, the release of its boot program. Empty
 * when the manifest says neither. */
std::string pack_program(const std::string &manifest) {
    std::string program = zgc::manifest_value(manifest, "program");
    if (program.empty()) {
        const zgc::Release *release = find_release(zgc::manifest_value(manifest, "boot_file").c_str());
        program = release ? release->program : "";
    }
    return program;
}

bool ends_with(const std::string &text, const char *suffix) {
    size_t n = std::strlen(suffix);
    if (text.size() < n)
        return false;
    for (size_t i = 0; i < n; i++) {
        char a = text[text.size() - n + i], b = suffix[i];
        if (a >= 'A' && a <= 'Z')
            a = static_cast<char>(a - 'A' + 'a');
        if (a != b)
            return false;
    }
    return true;
}

std::string manifest_text(const DiscIdentity &id, int group, uint64_t entry_count) {
    int slot = group == 0 ? 0 : 1;
    std::string text;
    text += "format = \"zohar main pack\"\n";
    text += "game = \"x2\"\n";
    text += "group = " + std::to_string(group) + "\n";
    text += "converter_version = " + std::to_string(kConverterVersion) + "\n";
    text += "container_version = " + std::to_string(ZPK_CONTAINER_VERSION) + "\n";
    /* The common group is the same on both discs, so its pack names the program, not the disc it
     * came from. */
    text += "program = \"" + std::string(id.release ? id.release->program : "") + "\"\n";
    if (group != 0) {
        text += "data_set = \"" + (id.variant.empty() ? std::string("unknown") : id.variant) + "\"\n";
        text += "boot_file = \"" + id.boot_file + "\"\n";
    }
    text += "boot_hash = \"" + hash_text(id.boot_hash) + "\"\n";
    text += "directory_hash = \"" + hash_text(id.directory_hash[slot]) + "\"\n";
    text += "file_count = " + std::to_string(id.file_count[slot]) + "\n";
    text += "entry_count = " + std::to_string(entry_count) + "\n";
    return text;
}

/* True when the folder holds a finished pack of the group with this identity. */
bool pack_complete(const std::string &path, const uint8_t identity[16]) {
    int error = 0;
    ZpkPack *pack = zpk_open(path.c_str(), &error);
    if (!pack)
        return false;
    uint8_t have[16];
    zpk_identity(pack, have);
    bool same = std::memcmp(have, identity, 16) == 0 && zpk_find(pack, ".manifest", 0) >= 0;
    zpk_close(pack);
    return same;
}

XXH128_canonical_t pack_identity(const DiscIdentity &id, int group) {
    const std::string text = manifest_text(id, group, 0);
    XXH128_canonical_t identity;
    XXH128_canonicalFromHash(&identity, XXH3_128bits(text.data(), text.size()));
    return identity;
}

int write_group(ZdDisc *disc, const zgc::ArchiveGroup &archive, const DiscIdentity &id, int group,
                const std::string &pack_path, const ConvertOptions &options, ConvertReport &report,
                uint64_t &files_done, uint64_t &bytes_done, uint64_t total_files, uint64_t total_bytes,
                ZpkWriter **written) {
    const XXH128_canonical_t identity = pack_identity(id, group);
    if (pack_complete(pack_path, identity.digest)) {
        (group == 0 ? report.common_kept : report.story_kept) = true;
        /* Left by a disc of another program that did not come to its end. */
        for (const char *suffix : {".part", ".journal"})
            std::remove((pack_path + suffix).c_str());
        return Z_OK;
    }
    ZpkWriter *writer = zpk_writer_open_resumable_from(pack_path.c_str(), ZPK_KIND_MAIN, identity.digest,
                                                       zd_image_mark(disc), options.compression_level);
    if (!writer) {
        report.error = "cannot write " + pack_path;
        return Z_ERROR_IO;
    }
    uint32_t tag = static_cast<uint32_t>(group);
    std::vector<uint8_t> stored, expanded;
    int result = Z_OK;
    for (const zgc::ArchiveFile *file : archive.files_by_position()) {
        const zgc::ArchiveFile &f = *file;
        files_done++;
        bytes_done += f.stored_size;
        if (zpk_writer_has(writer, f.path.c_str(), tag)) {
            report.files_resumed++;
            continue;
        }
        if ((options.stop_requested && options.stop_requested()) ||
            (options.stop_after_files && report.files_written >= options.stop_after_files)) {
            /* Leave the part file and its journal for the next run. */
            zpk_writer_suspend(writer);
            report.error = "interrupted";
            return Z_ERROR_BUSY;
        }
        if (options.progress)
            options.progress({"convert", f.path.c_str(), files_done, total_files, bytes_done, total_bytes});

        /* Movies and sound streams are stored as they are: their coding leaves nothing to gain.
         * Everything else is offered to the compressor. */
        bool stream = ends_with(f.path, ".sfd") || ends_with(f.path, ".adx") || ends_with(f.path, ".afs");
        uint32_t flags = stream ? ZPK_ENTRY_RAW : 0;
        bool expand = false;
        if (f.packed) {
            /* The packed bit of a record says that the data may be packed. The data says whether it is. */
            stored.resize(f.stored_size);
            result = archive.read(f, 0, stored.data(), stored.size());
            expand = result == Z_OK && zgc::arx_is_packed(stored.data(), stored.size());
            size_t past_end = 0;
            if (expand && (!zgc::arx_expand(stored.data(), stored.size(), expanded, &past_end) ||
                           expanded.size() != f.unpacked_size)) {
                report.error = "packed file does not expand to its directory size: " + f.path;
                result = Z_ERROR_CORRUPT;
            }
            if (result == Z_OK && expand && past_end)
                report.notes.push_back(f.path + ": the packed data end " + std::to_string(past_end * 4) +
                                       " bytes early, expanded with zeros past the end");
            if (result == Z_OK && expand) {
                result = zpk_writer_add(writer, f.path.c_str(), expanded.data(), expanded.size(), tag, flags);
                report.files_expanded++;
                report.bytes_out += expanded.size();
            } else if (result == Z_OK) {
                result = zpk_writer_add(writer, f.path.c_str(), stored.data(), stored.size(), tag, flags);
                report.bytes_out += stored.size();
            }
        } else {
            /* Large files go through in pieces. */
            result = zpk_writer_begin(writer, f.path.c_str(), tag, flags);
            stored.resize(std::min<size_t>(f.stored_size, 4u << 20));
            for (uint64_t at = 0; result == Z_OK && at < f.stored_size;) {
                size_t n = static_cast<size_t>(std::min<uint64_t>(stored.size(), f.stored_size - at));
                result = archive.read(f, at, stored.data(), n);
                if (result == Z_OK)
                    result = zpk_writer_append(writer, stored.data(), n);
                at += n;
            }
            /* A file that was not read whole is not ended: it would count as complete. */
            if (result == Z_OK)
                result = zpk_writer_end(writer);
            report.bytes_out += f.stored_size;
        }
        if (result != Z_OK) {
            if (report.error.empty())
                report.error = "cannot convert " + f.path;
            zgc::leave_disc_pack(writer, result);
            return result;
        }
        report.files_written++;
        report.bytes_in += f.stored_size;
    }
    /* The directory piece of the group, as the mark of the disc it came from: ".disc0" in the
     * common pack, ".disc1" and ".disc2" in the packs of the discs. The game looked for the
     * directory pieces to learn which disc it had, and the port's file layer looks for these. */
    std::string piece_name = std::string(".disc") + static_cast<char>('0' + group);
    if (!zpk_writer_has(writer, piece_name.c_str(), tag)) {
        std::vector<uint8_t> directory;
        result = archive.read_directory(directory);
        if (result == Z_OK)
            result = zpk_writer_add(writer, piece_name.c_str(), directory.data(), directory.size(), tag, 0);
        if (result != Z_OK) {
            report.error = "cannot convert " + piece_name;
            zpk_writer_suspend(writer);
            return result;
        }
    }
    std::string manifest = manifest_text(id, group, archive.files().size() + 1);
    if (!zpk_writer_has(writer, ".manifest", 0)) {
        result = zpk_writer_add(writer, ".manifest", manifest.data(), manifest.size(), 0, 0);
        if (result != Z_OK) {
            zpk_writer_suspend(writer);
            return result;
        }
    }
    *written = writer;
    return Z_OK;
}

} // namespace

std::string hash_text(const uint8_t hash[16]) {
    char text[33];
    for (int i = 0; i < 16; i++)
        std::snprintf(text + i * 2, 3, "%02x", hash[i]);
    return text;
}

int open_group(ZdDisc *disc, int group, zgc::ArchiveGroup &out) {
    return out.open(disc, group, zgc::ArchiveNames::Changes, "");
}

const char *pack_name(int group) {
    return group == 0 ? "main.zpk" : group == 1 ? "disc1.zpk" : "disc2.zpk";
}

const char kProgram[] = "SLUS-20892";
const char *const kPlayedPrograms[] = {kProgram, "SLPS-25368"};
const size_t kPlayedProgramCount = sizeof(kPlayedPrograms) / sizeof(kPlayedPrograms[0]);

bool program_played(const std::string &program) {
    for (size_t i = 0; i < kPlayedProgramCount; i++)
        if (program == kPlayedPrograms[i])
            return true;
    return false;
}

int identify(ZdDisc *disc, DiscIdentity &out) {
    return identify(disc, out, kVariants, sizeof(kVariants) / sizeof(kVariants[0]));
}

int identify(ZdDisc *disc, DiscIdentity &out, const Variant *catalog, size_t count) {
    out = DiscIdentity{};
    ZdDiscInfo info;
    zd_info(disc, &info);
    out.boot_file = info.boot_file;
    if (out.boot_file.empty())
        return Z_ERROR_FORMAT;
    int result = zd_hash_file(disc, info.boot_file, out.boot_hash);
    if (result != Z_OK)
        return result;
    out.release = find_release(info.boot_file);
    out.supported = out.release && program_played(out.release->program);
    if (!out.release)
        out.missing += "the boot program " + out.boot_file + " is not one of the game's releases\n";
    /* The structure: the common group and one story group open and parse, the story group is that
     * of the disc the boot program names, and the files the code needs are in the common group. */
    zgc::ArchiveGroup common, story;
    result = open_group(disc, 0, common);
    if (result == Z_ERROR_BUSY) /* stopped (ZdWatch) */
        return result;
    if (result != Z_OK)
        out.missing += "archive group 00 cannot be read (" +
                       (result == Z_ERROR_NOT_FOUND ? std::string("not on the disc")
                                                    : "damaged, error " + std::to_string(result)) +
                       ")\n";
    for (int group = 1; group <= 2 && out.story_group == 0; group++) {
        const int opened = open_group(disc, group, story);
        if (opened == Z_ERROR_BUSY)
            return opened;
        if (opened == Z_OK)
            out.story_group = group;
    }
    if (out.story_group == 0)
        out.missing += "neither story group (archive group 10 or 20) can be read\n";
    else if (out.release && out.story_group != out.release->disc + 1)
        out.missing += "the boot program is that of disc " + std::to_string(out.release->disc + 1) +
                       ", but the disc holds the story of disc " + std::to_string(out.story_group) +
                       " (archive group " + std::to_string(out.story_group) + "0)\n";
    if (result == Z_OK) {
        common.directory_hash(out.directory_hash[0]);
        out.file_count[0] = common.files().size();
        if (out.supported) {
            auto check_needed = [&](const char *needed) {
                bool found = false;
                for (const zgc::ArchiveFile &f : common.files())
                    if ((found = same_path(f.path, needed)))
                        break;
                if (!found)
                    out.missing += std::string("the file ") + needed + " is missing\n";
            };
            check_needed(needed_font_file(out.release->program));
            for (const char *needed : kNeededFiles)
                check_needed(needed);
        }
    }
    if (out.story_group != 0) {
        story.directory_hash(out.directory_hash[1]);
        out.file_count[1] = story.files().size();
    }
    out.complete = out.missing.empty();
    /* The catalog names the data; data it does not name stay convertible. */
    for (size_t i = 0; i < count; i++) {
        const Variant &known = catalog[i];
        if (out.boot_file != known.boot_file)
            continue;
        std::string difference;
        if (hash_text(out.boot_hash) != known.boot_hash)
            difference += "boot program hash " + hash_text(out.boot_hash) + " (" + known.boot_hash + ")\n";
        if (out.story_group != known.story_group)
            difference += "the disc holds archive group " + std::to_string(out.story_group) + "0 (" +
                          std::to_string(known.story_group) + "0)\n";
        for (int slot = 0; slot < 2; slot++) {
            if (hash_text(out.directory_hash[slot]) != known.directory_hash[slot])
                difference += std::string("archive directory of the ") + (slot == 0 ? "common" : "story") +
                              " group has hash " + hash_text(out.directory_hash[slot]) + " (" +
                              known.directory_hash[slot] + ")\n";
        }
        if (difference.empty()) {
            out.variant = known.name;
            out.difference.clear();
            return Z_OK;
        }
        out.difference += "against " + std::string(known.name) + ":\n" + difference;
    }
    if (out.difference.empty())
        out.difference = "the catalog holds no variant of " + out.boot_file + "\n";
    return Z_OK;
}

int convert_disc(ZdDisc *disc, const ConvertOptions &options, ConvertReport &report) {
    DiscIdentity id;
    int result = identify(disc, id);
    if (result != Z_OK) {
        report.error = "the disc could not be identified";
        return result;
    }
    if (!id.complete && !options.skip_checks) {
        report.error = "the disc is not complete:\n" + id.missing;
        return Z_ERROR_UNSUPPORTED;
    }
    zgc::ArchiveGroup common, story;
    if (id.story_group == 0)
        return Z_ERROR_FORMAT;
    if ((result = open_group(disc, 0, common)) != Z_OK || (result = open_group(disc, id.story_group, story)) != Z_OK)
        return result;
    uint64_t total_files = common.files().size() + story.files().size(), total_bytes = 0;
    for (const zgc::ArchiveFile &f : common.files())
        total_bytes += f.stored_size;
    for (const zgc::ArchiveFile &f : story.files())
        total_bytes += f.stored_size;
    report.common_pack_path = options.output_dir + "/" + pack_name(0);
    report.story_pack_path = options.output_dir + "/" + pack_name(id.story_group);
    uint64_t files_done = 0, bytes_done = 0;
    /* Both packs get their names at the end, when the disc was read whole: a damaged packed image is only known then,
     * and nothing of it may stay. */
    ZpkWriter *common_writer = nullptr, *story_writer = nullptr;
    result = write_group(disc, common, id, 0, report.common_pack_path, options, report, files_done, bytes_done,
                         total_files, total_bytes, &common_writer);
    if (result != Z_OK)
        return result;
    if (report.common_kept) {
        files_done = common.files().size();
        bytes_done = 0;
        for (const zgc::ArchiveFile &f : common.files())
            bytes_done += f.stored_size;
    }
    result = write_group(disc, story, id, id.story_group, report.story_pack_path, options, report, files_done,
                         bytes_done, total_files, total_bytes, &story_writer);
    if (result != Z_OK) {
        if (common_writer)
            zgc::leave_disc_pack(common_writer, result);
        return result;
    }
    if (!common_writer && !story_writer)
        return Z_OK;
    result = zgc::check_whole_disc(disc, report.error);
    if (result == Z_OK && common_writer) {
        result = zgc::finish_disc_pack(common_writer, report.common_pack_path, report.error);
        common_writer = nullptr;
    }
    if (result != Z_OK) {
        if (common_writer)
            zgc::leave_disc_pack(common_writer, result);
        if (story_writer)
            zgc::leave_disc_pack(story_writer, result);
        return result;
    }
    /* The folder holds the data of one program. The packs of the discs of another program cannot be
     * played with the common pack of this one, which has taken the place of theirs, so they are removed. */
    const std::string program = id.release ? id.release->program : "";
    for (int group = 1; group <= 2; group++) {
        const std::string path = options.output_dir + "/" + pack_name(group);
        const std::string manifest = zgc::pack_manifest(path);
        if (!manifest.empty() && pack_program(manifest) != program) {
            std::remove(path.c_str());
            zlog_write(zlog_channel("convert"), ZLOG_INFO, "removed %s, converted from the program %s", path.c_str(),
                       pack_program(manifest).c_str());
        }
    }
    return story_writer ? zgc::finish_disc_pack(story_writer, report.story_pack_path, report.error) : Z_OK;
}

namespace {

/* The files that get a font twin: font0.us and font1.us on North American packs, font0.tex and
 * font1.tex on Japanese ones. */
const char *const kFontSets[2][2] = {
    {"font0.us", "font1.us"},
    {"font0.tex", "font1.tex"},
};
const char kTwinPathPrefix[] = "twin:";

bool has_suffix(const char *text, const char *suffix) {
    size_t length = std::strlen(text), tail = std::strlen(suffix);
    if (length < tail)
        return false;
    for (size_t i = 0; i < tail; i++)
        if (std::tolower(static_cast<unsigned char>(text[length - tail + i])) != suffix[i])
            return false;
    return true;
}

std::string lower_text(const std::string &text) {
    std::string lower;
    for (char ch : text)
        lower += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return lower;
}

std::string render_manifest_text(const uint8_t main_identity[16], uint64_t twin_count, uint64_t entry_count) {
    std::string text;
    text += "format = \"zohar render pack\"\n";
    text += "game = \"x2\"\n";
    text += "converter_version = " + std::to_string(kConverterVersion) + "\n";
    text += "container_version = " + std::to_string(ZPK_CONTAINER_VERSION) + "\n";
    text += "font_twin_version = " + std::to_string(zgc::kFontTwinVersion) + "\n";
    text += "texture_twin_version = " + std::to_string(zgc::kTextureTwinVersionLevels) + "\n";
    text += "model_twin_version = " + std::to_string(zgc::kModelTwinVersionEmboss) + "\n";
    text += "pxy_twin_revision = " + std::to_string(zgc::kPxyTwinRevision) + "\n";
    text += "texture_windows_revision = " + std::to_string(kTextureWindowsRevision) + "\n";
    text += "main_pack_identity = \"" + hash_text(main_identity) + "\"\n";
    text += "twin_count = " + std::to_string(twin_count) + "\n";
    text += "entry_count = " + std::to_string(entry_count) + "\n";
    return text;
}

} // namespace

void render_pack_identity(const uint8_t main_identity[16], uint8_t out[16]) {
    /* The identity names what the pack was built from and by which formats, not what it holds. */
    std::string text = render_manifest_text(main_identity, 0, 0);
    XXH128_canonical_t identity;
    XXH128_canonicalFromHash(&identity, XXH3_128bits(text.data(), text.size()));
    std::memcpy(out, identity.digest, 16);
}

namespace {

/* Every kind of twin, in the order of the render pack: of every file, or of those a changed file
 * feeds (a texture file takes levels from the model file of its name, the common packages of the
 * effects take pairs from the scripts of every effect file). */
int build_twins(const zgc::TwinSource &source, const zgc::TwinScope &scope, ZpkWriter *writer,
                const ConvertOptions &options, RenderPackReport &report) {
    const unsigned threads = zgc::worker_threads(options.threads);
    int result = Z_OK;
    std::vector<uint8_t> bytes, twin;
    std::unordered_set<std::string> written;
    auto read = [&](uint64_t index, uint64_t size, const std::string &path) {
        bytes.resize(static_cast<size_t>(size));
        int r = source.read(index, bytes.data(), bytes.size());
        if (r != Z_OK)
            report.error = "cannot read " + path;
        return r;
    };
    auto stopped = [&]() {
        if (!options.stop_requested || !options.stop_requested())
            return false;
        report.error = "interrupted";
        result = Z_ERROR_BUSY;
        return true;
    };
    const char *const *font_paths = kFontSets[0];
    if (source.find(kFontSets[0][0]) < 0 && source.find(kFontSets[0][1]) < 0 &&
        (source.find(kFontSets[1][0]) >= 0 || source.find(kFontSets[1][1]) >= 0))
        font_paths = kFontSets[1];
    for (int fi = 0; fi < 2; fi++) {
        const char *path = font_paths[fi];
        if (result != Z_OK || stopped())
            break;
        int64_t index = source.find(path);
        std::string found;
        uint64_t size = 0;
        if (index < 0 || !source.info(static_cast<uint64_t>(index), found, size)) {
            report.sources_missing++;
            continue;
        }
        if (!scope.has(path))
            continue;
        const zgc::FontFileLayout *layout = font_layout(static_cast<size_t>(size));
        if (!layout) {
            report.notes.push_back(std::string(path) + ": the size is not that of a font file");
            continue;
        }
        result = read(static_cast<uint64_t>(index), size, path);
        if (result != Z_OK)
            break;
        std::string why;
        if (!zgc::build_font_twin(*layout, bytes.data(), bytes.size(), twin, why)) {
            report.notes.push_back(std::string(path) + ": " + why);
            continue;
        }
        uint8_t key[16];
        zgc::content_key(bytes.data(), bytes.size(), key);
        std::string name = hash_text(key);
        if (written.insert(name).second) {
            result = zpk_writer_add(writer, name.c_str(), twin.data(), twin.size(), 0, 0);
            report.twins_written++;
        }
        if (result == Z_OK) {
            result = zpk_writer_add(writer, (std::string(kTwinPathPrefix) + path).c_str(), key, sizeof(key), 0, 0);
            report.paths_written++;
        }
        if (result != Z_OK)
            report.error = std::string("cannot write the twin of ") + path;
    }
    uint64_t entry_count = source.count();
    /* The progress: four passes, over the texture set files, the texture files, the effect files
     * and the models, each a quarter of the whole. */
    auto progress = [&](uint64_t pass, uint64_t done, uint64_t count, const char *path) {
        if (!options.progress || count == 0)
            return;
        uint64_t total = 4 * entry_count, at = pass * entry_count + done * entry_count / count;
        options.progress({"twins", path, at, total, at, total});
    };
    /* Pass 1: The texture set files (.xtx and packed door thumbnail archive doorimg.dat). */
    const char kDoorImagePath[] = "iwase\\img\\door\\doorimg.dat";
    if (result == Z_OK) {
        struct XtxJob {
            uint64_t index = 0, size = 0;
            std::string path;
            bool is_door = false;
        };
        struct XtxItem {
            bool ok = false;
            std::string note;
            std::string twin_path;
            uint8_t key[16] = {};
            std::vector<uint8_t> twin;
        };
        struct XtxResult {
            int read_result = Z_OK;
            std::vector<XtxItem> items;
        };
        std::vector<XtxJob> xtx_jobs;
        for (uint64_t index = 0; index < entry_count; index++) {
            std::string path;
            uint64_t size = 0;
            if (!source.info(index, path, size) || !scope.has(path))
                continue;
            const bool is_xtx = has_suffix(path.c_str(), ".xtx");
            const bool is_door_archive = same_path(path, kDoorImagePath);
            if (!is_xtx && !is_door_archive)
                continue;
            xtx_jobs.push_back({index, size, std::move(path), is_door_archive});
        }
        std::vector<XtxResult> xtx_results(xtx_jobs.size());
        auto build_one_xtx = [](zgc::TextureSetSource &set, const uint8_t *data, size_t data_size,
                                const std::string &twin_path, XtxItem &item) {
            std::string why;
            std::vector<zgc::TextureWindow> windows;
            std::vector<uint32_t> flags;
            if (!set.load_xtx(data, data_size, why)) {
                item.ok = false;
                item.note = twin_path + ": " + why;
                return;
            }
            set.default_windows(windows, flags);
            texture_set_windows(twin_path, windows);
            flags.resize(windows.size(), zgc::kTextureImageFromTable);
            if (!zgc::build_texture_twin(set, windows.data(), flags.data(), windows.size(), item.twin, why)) {
                item.ok = false;
                item.note = twin_path + ": " + why;
                return;
            }
            item.ok = true;
            item.twin_path = twin_path;
            std::memcpy(item.key, set.content_key(), 16);
        };
        result = zgc::run_ordered(
            xtx_jobs.size(), threads, options.stop_requested,
            [&](size_t i) {
                const XtxJob &job = xtx_jobs[i];
                XtxResult &res = xtx_results[i];
                thread_local std::vector<uint8_t> buf;
                thread_local zgc::TextureSetSource set;
                buf.resize(static_cast<size_t>(job.size));
                res.read_result = source.read(job.index, buf.data(), buf.size());
                if (res.read_result != Z_OK)
                    return;
                if (!job.is_door) {
                    res.items.emplace_back();
                    build_one_xtx(set, buf.data(), buf.size(), job.path, res.items.back());
                    return;
                }
                auto get_u32 = [](const uint8_t *p) -> uint32_t {
                    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
                           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
                };
                if (buf.size() < 4) {
                    XtxItem item;
                    item.note = job.path + ": the file is too short for a count";
                    res.items.push_back(std::move(item));
                    return;
                }
                const uint32_t count = get_u32(buf.data());
                const uint64_t table_end = 4 + static_cast<uint64_t>(count) * 4;
                if (count == 0 || table_end > buf.size()) {
                    XtxItem item;
                    item.note = job.path + ": the offset table does not lie in the file";
                    res.items.push_back(std::move(item));
                    return;
                }
                res.items.reserve(count);
                for (uint32_t k = 0; k < count; k++) {
                    const size_t start = get_u32(buf.data() + 4 + static_cast<size_t>(k) * 4);
                    const size_t end =
                        k + 1 < count ? get_u32(buf.data() + 4 + static_cast<size_t>(k + 1) * 4) : buf.size();
                    const std::string member_path = job.path + "#" + std::to_string(k);
                    res.items.emplace_back();
                    if (start < table_end || end <= start || end > buf.size()) {
                        res.items.back().ok = false;
                        res.items.back().note = member_path + ": member offset does not lie in the file";
                        continue;
                    }
                    build_one_xtx(set, buf.data() + start, end - start, member_path, res.items.back());
                }
            },
            [&](size_t i) -> int {
                const XtxJob &job = xtx_jobs[i];
                XtxResult &res = xtx_results[i];
                progress(0, job.index, entry_count, job.path.c_str());
                if (res.read_result != Z_OK) {
                    report.error = "cannot read " + job.path;
                    return res.read_result;
                }
                int r = Z_OK;
                for (const XtxItem &item : res.items) {
                    if (r != Z_OK)
                        break;
                    if (!item.ok) {
                        report.notes.push_back(item.note);
                        continue;
                    }
                    std::string name = hash_text(item.key);
                    if (written.insert(name).second) {
                        r = zpk_writer_add(writer, name.c_str(), item.twin.data(), item.twin.size(), 0, 0);
                        report.twins_written++;
                        report.texture_sets++;
                    }
                    if (r == Z_OK) {
                        r = zpk_writer_add(writer, (kTwinPathPrefix + item.twin_path).c_str(), item.key, 16, 0, 0);
                        report.paths_written++;
                    }
                    if (r != Z_OK)
                        report.error = "cannot write the twin of " + item.twin_path;
                }
                res = XtxResult{};
                return r;
            });
        if (result == Z_ERROR_BUSY && report.error.empty())
            report.error = "interrupted";
    }
    /* The texture files whose twins are built: a texture file that changed, or whose model file
     * (the .pxy of its name) changed. */
    auto texture_file_of = [](const std::string &model_path) {
        std::string texture_path = lower_text(model_path);
        texture_path.replace(texture_path.size() - 4, 4, ".txy");
        return texture_path;
    };
    std::set<std::string> texture_files;
    for (uint64_t index = 0; index < entry_count && !scope.all(); index++) {
        std::string path;
        uint64_t size = 0;
        if (!source.info(index, path, size) || !scope.has(path))
            continue;
        if (has_suffix(path.c_str(), ".txy"))
            texture_files.insert(lower_text(path));
        else if (has_suffix(path.c_str(), ".pxy"))
            texture_files.insert(texture_file_of(path));
    }
    auto texture_file_affected = [&](const std::string &path) {
        return scope.all() || texture_files.count(lower_text(path)) != 0;
    };
    /* Pass 2a: Read affected .pxy files in parallel once, collecting mipmap level requests AND
     * pre-building their model twins for Pass 4 so each .pxy file is read and parsed only once. */
    struct CachedModelItem {
        bool ok = false;
        std::string note;
        std::string model_path;
        uint8_t key[16] = {};
        std::vector<uint8_t> twin;
    };
    struct CachedPxyEntry {
        int read_result = Z_OK;
        std::vector<CachedModelItem> items;
    };
    std::unordered_map<uint64_t, CachedPxyEntry> pxy_cache;
    std::map<std::string, std::vector<TxyLevelRequest>> level_requests;
    if (result == Z_OK) {
        struct PxyJob {
            uint64_t index = 0, size = 0;
            std::string path;
            std::string texture_path;
            bool in_scope = false;
        };
        struct PxyWorkResult {
            int read_result = Z_OK;
            std::vector<TxyLevelRequest> raw_requests;
            bool cached = false;
            CachedPxyEntry model_entry;
        };
        std::vector<PxyJob> pxy_jobs;
        for (uint64_t index = 0; index < entry_count; index++) {
            std::string path;
            uint64_t size = 0;
            if (!source.info(index, path, size) || !has_suffix(path.c_str(), ".pxy"))
                continue;
            const std::string texture_path = texture_file_of(path);
            if (!texture_file_affected(texture_path))
                continue;
            const bool in_scope = scope.has(path);
            pxy_jobs.push_back({index, size, std::move(path), texture_path, in_scope});
        }
        std::vector<PxyWorkResult> pxy_results(pxy_jobs.size());
        std::atomic<size_t> pxy_cache_bytes{0};
        const size_t kPxyCacheLimit = 256u << 20;
        result = zgc::run_ordered(
            pxy_jobs.size(), threads, options.stop_requested,
            [&](size_t i) {
                const PxyJob &job = pxy_jobs[i];
                PxyWorkResult &res = pxy_results[i];
                thread_local std::vector<uint8_t> buf;
                buf.resize(static_cast<size_t>(job.size));
                res.read_result = source.read(job.index, buf.data(), buf.size());
                if (res.read_result != Z_OK) {
                    if (job.in_scope) {
                        res.cached = true;
                        res.model_entry.read_result = res.read_result;
                    }
                    return;
                }
                PxyFile first_model;
                const bool first_parsed = first_model.parse(buf.data(), buf.size());
                if (first_parsed)
                    zgc::extract_model_level_requests(first_model, res.raw_requests);
                if (!job.in_scope || pxy_cache_bytes.load(std::memory_order_relaxed) >= kPxyCacheLimit)
                    return;
                res.cached = true;
                res.model_entry.read_result = Z_OK;
                size_t added_bytes = 0;
                uint32_t ordinal = 0;
                for (size_t offset = 0; offset + 16 <= buf.size();) {
                    size_t length = 0;
                    const uint8_t *at = buf.data() + offset;
                    if (!is_pxy(at, buf.size() - offset, length))
                        break;
                    PxyFile next_model;
                    const PxyFile *model_ptr = nullptr;
                    bool parsed = false;
                    if (offset == 0) {
                        model_ptr = &first_model;
                        parsed = first_parsed;
                    } else {
                        parsed = next_model.parse(at, buf.size() - offset);
                        model_ptr = &next_model;
                    }
                    zgc::ModelTwin model_twin;
                    std::string why;
                    const std::string model_path = ordinal ? job.path + "#" + std::to_string(ordinal) : job.path;
                    CachedModelItem item;
                    item.model_path = model_path;
                    if (!parsed || !build_model_twin(*model_ptr, at, model_twin, why) ||
                        !zgc::write_model_twin(model_twin, item.twin, why)) {
                        item.ok = false;
                        item.note = model_path + ": " + (why.empty() ? model_ptr->error() : why);
                        res.model_entry.items.push_back(std::move(item));
                        break;
                    }
                    item.ok = true;
                    std::memcpy(item.key, model_twin.content_key, 16);
                    added_bytes += item.twin.size();
                    res.model_entry.items.push_back(std::move(item));
                    ordinal++;
                    if (model_ptr->second_model_offset)
                        offset += model_ptr->second_model_offset;
                    else
                        break;
                }
                pxy_cache_bytes.fetch_add(added_bytes, std::memory_order_relaxed);
            },
            [&](size_t i) -> int {
                const PxyJob &job = pxy_jobs[i];
                PxyWorkResult &res = pxy_results[i];
                if (res.read_result == Z_OK && !res.raw_requests.empty()) {
                    report.mipmap_conflicts +=
                        zgc::merge_level_requests(res.raw_requests, level_requests[job.texture_path]);
                }
                if (res.cached)
                    pxy_cache[job.index] = std::move(res.model_entry);
                res = PxyWorkResult{};
                return Z_OK;
            });
        if (result == Z_ERROR_BUSY && report.error.empty())
            report.error = "interrupted";
    }
    /* Pass 2b: The texture files of the models (.txy): one twin per set, with a window for every
     * texture the file's records name in it, and the levels of mipmapped textures. */
    if (result == Z_OK) {
        struct TxyJob {
            uint64_t index = 0, size = 0;
            std::string path;
            std::string lower_path;
        };
        struct TxySetItem {
            bool ok = false;
            std::string note;
            std::string set_path;
            uint8_t key[16] = {};
            std::vector<uint8_t> twin;
            uint64_t images = 0, mipmapped = 0, levels = 0;
        };
        struct TxyResult {
            int read_result = Z_OK;
            bool parsed = false;
            std::string parse_note;
            std::vector<TxySetItem> sets;
        };
        std::vector<TxyJob> txy_jobs;
        for (uint64_t index = 0; index < entry_count; index++) {
            std::string path;
            uint64_t size = 0;
            if (!source.info(index, path, size) || !has_suffix(path.c_str(), ".txy") || !texture_file_affected(path))
                continue;
            std::string lower = lower_text(path);
            txy_jobs.push_back({index, size, std::move(path), std::move(lower)});
        }
        std::vector<TxyResult> txy_results(txy_jobs.size());
        result = zgc::run_ordered(
            txy_jobs.size(), threads, options.stop_requested,
            [&](size_t i) {
                const TxyJob &job = txy_jobs[i];
                TxyResult &res = txy_results[i];
                thread_local std::vector<uint8_t> buf;
                thread_local TxySetSource set;
                buf.resize(static_cast<size_t>(job.size));
                res.read_result = source.read(job.index, buf.data(), buf.size());
                if (res.read_result != Z_OK)
                    return;
                TxyFile file;
                if (!file.parse(buf.data(), buf.size())) {
                    res.parsed = false;
                    res.parse_note = job.path + ": " + file.error();
                    return;
                }
                res.parsed = true;
                uint8_t file_key[16];
                zgc::content_key(buf.data(), buf.size(), file_key);
                auto req_it = level_requests.find(job.lower_path);
                const std::vector<TxyLevelRequest> *req_ptr =
                    req_it != level_requests.end() ? &req_it->second : nullptr;
                res.sets.reserve(file.sets().size());
                for (uint32_t set_index = 0; set_index < file.sets().size(); set_index++) {
                    std::string why;
                    std::string set_path = job.path + "#" + std::to_string(set_index);
                    TxySetItem item;
                    item.set_path = set_path;
                    std::vector<zgc::TextureWindow> windows;
                    std::vector<std::vector<zgc::TextureWindow>> levels;
                    if (!set.load(file, buf.data(), buf.size(), set_index, why, file_key)) {
                        item.ok = false;
                        item.note = set_path + ": " + why;
                        res.sets.push_back(std::move(item));
                        continue;
                    }
                    txy_windows(file, set, set_index, windows, &levels, req_ptr);
                    if (!zgc::build_texture_twin_levels(set, windows.data(), nullptr, levels.data(), windows.size(),
                                                        item.twin, why)) {
                        item.ok = false;
                        item.note = set_path + ": " + why;
                        res.sets.push_back(std::move(item));
                        continue;
                    }
                    item.ok = true;
                    std::memcpy(item.key, set.content_key(), 16);
                    item.images = windows.size();
                    for (const std::vector<zgc::TextureWindow> &image_levels : levels) {
                        item.mipmapped += image_levels.empty() ? 0 : 1;
                        item.levels += image_levels.size();
                    }
                    res.sets.push_back(std::move(item));
                }
            },
            [&](size_t i) -> int {
                const TxyJob &job = txy_jobs[i];
                TxyResult &res = txy_results[i];
                progress(1, job.index, entry_count, job.path.c_str());
                if (res.read_result != Z_OK) {
                    report.error = "cannot read " + job.path;
                    return res.read_result;
                }
                if (!res.parsed) {
                    report.notes.push_back(res.parse_note);
                    res = TxyResult{};
                    return Z_OK;
                }
                report.texture_files++;
                int r = Z_OK;
                for (const TxySetItem &item : res.sets) {
                    if (r != Z_OK)
                        break;
                    if (!item.ok) {
                        report.notes.push_back(item.note);
                        continue;
                    }
                    std::string name = hash_text(item.key);
                    if (written.insert(name).second) {
                        r = zpk_writer_add(writer, name.c_str(), item.twin.data(), item.twin.size(), 0, 0);
                        report.twins_written++;
                        report.texture_file_sets++;
                        report.texture_file_images += item.images;
                        report.texture_file_mipmapped += item.mipmapped;
                        report.texture_file_levels += item.levels;
                    }
                    if (r == Z_OK) {
                        r = zpk_writer_add(writer, (kTwinPathPrefix + item.set_path).c_str(), item.key, 16, 0, 0);
                        report.paths_written++;
                    }
                    if (r != Z_OK)
                        report.error = "cannot write the twin of " + item.set_path;
                }
                res = TxyResult{};
                return r;
            });
        if (result == Z_ERROR_BUSY && report.error.empty())
            report.error = "interrupted";
    }
    /* Pass 3: The effect files (.esd, .esp). Read once in parallel to collect common_pairs, record
     * whether each file contains embedded models/textures for Pass 4, and pre-build non-common
     * effect twins (and cache common package raw bytes) to avoid re-reading in Pass 3b and Pass 4. */
    std::unordered_map<uint64_t, bool> effect_has_embedded;
    if (result == Z_OK) {
        struct EffectFile {
            std::string path;
            uint64_t index = 0, size = 0;
            bool affected = false;
            bool common_package = false;
        };
        struct EffectWork {
            int read_result = Z_OK;
            bool has_embedded = false;
            std::vector<x2::EffectPair> common;
            std::vector<uint8_t> raw_bytes; /* kept only for the 2 common packages */
            bool built = false;
            bool valid_effect = false;
            bool twin_ok = false;
            std::string note;
            EffectTwinReport twin_report;
            std::vector<uint8_t> twin;
            uint8_t key[16] = {};
            std::string lookup;
        };
        std::vector<EffectFile> effect_files;
        std::vector<x2::EffectPair> common_pairs;
        bool any_changed = false;
        auto is_common = [](const std::string &path) {
            const std::string lower = lower_text(path);
            return ends_with(lower, "\\esp\\default.esp") || ends_with(lower, "\\esp\\cfdef.esp");
        };
        for (uint64_t index = 0; index < entry_count; index++) {
            std::string path;
            uint64_t size = 0;
            if (!source.info(index, path, size) ||
                (!has_suffix(path.c_str(), ".esd") && !has_suffix(path.c_str(), ".esp")))
                continue;
            const bool common_pkg = is_common(path);
            const bool changed = scope.has(path);
            effect_files.push_back({std::move(path), index, size, changed, common_pkg});
            any_changed = any_changed || changed;
        }
        for (EffectFile &f : effect_files)
            f.affected = f.affected || (any_changed && f.common_package);
        std::sort(effect_files.begin(), effect_files.end(),
                  [](const EffectFile &a, const EffectFile &b) { return a.path < b.path; });

        static const std::vector<x2::EffectPair> no_pairs;
        auto build_effect_work = [](const uint8_t *data, size_t data_size, const EffectFile &f,
                                    const std::vector<x2::EffectPair> &pairs, EffectWork &w) {
            w.built = true;
            if (!is_effect_file(data, data_size)) {
                w.valid_effect = false;
                w.note = f.path + ": not an effect file";
                return;
            }
            w.valid_effect = true;
            std::string why;
            w.twin_report = EffectTwinReport{};
            w.twin.clear();
            if (!build_effect_twin(data, data_size, pairs,
                                   f.common_package ? kEffectCommonAreaBlock : kEffectListAreaBlock, w.twin,
                                   w.twin_report, why)) {
                w.twin_ok = false;
                w.note = f.path + ": " + why;
                return;
            }
            w.twin_ok = true;
            if (!w.twin.empty()) {
                zgc::content_key(data, data_size, w.key);
                w.lookup = kTwinPathPrefix + effect_lookup_name(effect_lookup_key(data, data_size));
            }
        };

        std::vector<EffectWork> works(effect_files.size());
        if (any_changed) {
            std::atomic<size_t> effect_cache_bytes{0};
            const size_t kEffectCacheLimit = 128u << 20;
            result = zgc::run_ordered(
                effect_files.size(), threads, options.stop_requested,
                [&](size_t n) {
                    const EffectFile &f = effect_files[n];
                    EffectWork &w = works[n];
                    thread_local std::vector<uint8_t> buf;
                    buf.resize(static_cast<size_t>(f.size));
                    w.read_result = source.read(f.index, buf.data(), buf.size());
                    if (w.read_result != Z_OK)
                        return;
                    std::vector<x2::EffectPair> own;
                    effect_script_pairs(buf.data(), buf.size(), own, w.common);
                    for (size_t off = 0; off + 16 <= buf.size(); off += 16) {
                        size_t len = 0;
                        if (is_pxy(buf.data() + off, buf.size() - off, len) ||
                            is_txy(buf.data() + off, buf.size() - off, len)) {
                            w.has_embedded = true;
                            break;
                        }
                    }
                    if (!f.affected)
                        return;
                    if (f.common_package) {
                        w.raw_bytes = buf;
                    } else if (effect_cache_bytes.load(std::memory_order_relaxed) < kEffectCacheLimit) {
                        build_effect_work(buf.data(), buf.size(), f, no_pairs, w);
                        effect_cache_bytes.fetch_add(w.twin.size(), std::memory_order_relaxed);
                    }
                },
                [&](size_t n) -> int {
                    const EffectFile &f = effect_files[n];
                    EffectWork &w = works[n];
                    if (w.read_result != Z_OK) {
                        report.error = "cannot read " + f.path;
                        return w.read_result;
                    }
                    common_pairs.insert(common_pairs.end(), w.common.begin(), w.common.end());
                    std::vector<x2::EffectPair>().swap(w.common);
                    effect_has_embedded[f.index] = w.has_embedded;
                    return Z_OK;
                });
            if (result == Z_ERROR_BUSY && report.error.empty())
                report.error = "interrupted";
        }
        std::sort(common_pairs.begin(), common_pairs.end());
        common_pairs.erase(std::unique(common_pairs.begin(), common_pairs.end()), common_pairs.end());
        if (result == Z_OK) {
            std::vector<size_t> affected_indices;
            for (size_t n = 0; n < effect_files.size(); n++)
                if (effect_files[n].affected)
                    affected_indices.push_back(n);
            result = zgc::run_ordered(
                affected_indices.size(), threads, options.stop_requested,
                [&](size_t k) {
                    const size_t n = affected_indices[k];
                    const EffectFile &f = effect_files[n];
                    EffectWork &w = works[n];
                    if (w.built)
                        return;
                    if (!w.raw_bytes.empty()) {
                        build_effect_work(w.raw_bytes.data(), w.raw_bytes.size(), f,
                                          f.common_package ? common_pairs : no_pairs, w);
                        std::vector<uint8_t>().swap(w.raw_bytes);
                        return;
                    }
                    thread_local std::vector<uint8_t> buf;
                    buf.resize(static_cast<size_t>(f.size));
                    w.read_result = source.read(f.index, buf.data(), buf.size());
                    if (w.read_result != Z_OK)
                        return;
                    build_effect_work(buf.data(), buf.size(), f, f.common_package ? common_pairs : no_pairs, w);
                },
                [&](size_t k) -> int {
                    const size_t n = affected_indices[k];
                    const EffectFile &f = effect_files[n];
                    EffectWork &w = works[n];
                    progress(2, n, effect_files.size(), f.path.c_str());
                    if (w.read_result != Z_OK) {
                        report.error = "cannot read " + f.path;
                        return w.read_result;
                    }
                    report.effect_files++;
                    if (!w.valid_effect || !w.twin_ok) {
                        report.notes.push_back(w.note);
                        w = EffectWork{};
                        return Z_OK;
                    }
                    report.effect_images += w.twin_report.images;
                    report.effect_palettes += w.twin_report.palettes;
                    report.effect_images_from_scripts += w.twin_report.images_from_scripts;
                    report.effect_images_from_names += w.twin_report.images_from_names;
                    report.effect_images_guessed += w.twin_report.images_guessed;
                    report.effect_pairs_refused += w.twin_report.pairs_refused;
                    report.effect_unreachable += w.twin_report.unreachable;
                    for (const std::string &failure : w.twin_report.failed) {
                        report.effect_images_failed++;
                        report.notes.push_back(f.path + ": image " + failure);
                    }
                    int r = Z_OK;
                    if (!w.twin.empty()) {
                        std::string name = hash_text(w.key);
                        if (written.insert(name).second) {
                            r = zpk_writer_add(writer, name.c_str(), w.twin.data(), w.twin.size(), 0, 0);
                            report.twins_written++;
                            report.effect_twins++;
                            report.effect_pictures += w.twin_report.pictures;
                            report.effect_bytes += w.twin.size();
                        }
                        if (r == Z_OK) {
                            r = zpk_writer_add(writer, (kTwinPathPrefix + f.path).c_str(), w.key, sizeof(w.key), 0, 0);
                            report.paths_written++;
                        }
                        if (r == Z_OK && written.insert(w.lookup).second) {
                            r = zpk_writer_add(writer, w.lookup.c_str(), w.key, sizeof(w.key), 0, 0);
                            report.paths_written++;
                        }
                        if (r != Z_OK)
                            report.error = "cannot write the twin of " + f.path;
                    }
                    w = EffectWork{};
                    return r;
                });
            if (result == Z_ERROR_BUSY && report.error.empty())
                report.error = "interrupted";
        }
    }
    /* Pass 4: The models: every model file, the second model a file can hold, and the models inside
     * the container files (.bin, and the effect files .esd and .esp), which the game reaches by
     * address and not by path. */
    if (result == Z_OK) {
        struct Pass4Job {
            uint64_t index = 0, size = 0;
            std::string path;
            bool model_file = false;
            bool container = false;
            bool from_pxy_cache = false;
            bool skip_empty_effect = false;
        };
        struct Pass4Event {
            enum Kind { kTxySet, kTxyFileDone, kModelTwin, kModelNote };
            Kind kind = kModelTwin;
            std::string text; /* note or model_path */
            uint8_t key[16] = {};
            std::vector<uint8_t> twin;
            uint64_t images = 0, mipmapped = 0, levels = 0;
        };
        struct Pass4Result {
            int read_result = Z_OK;
            std::vector<Pass4Event> events;
        };
        std::vector<Pass4Job> pass4_jobs;
        for (uint64_t index = 0; index < entry_count; index++) {
            std::string path;
            uint64_t size = 0;
            if (!source.info(index, path, size) || !scope.has(path))
                continue;
            const bool model_file = has_suffix(path.c_str(), ".pxy");
            const bool container =
                has_suffix(path.c_str(), ".bin") || has_suffix(path.c_str(), ".esd") || has_suffix(path.c_str(), ".esp");
            if (!model_file && !container)
                continue;
            const bool from_cache = model_file && pxy_cache.find(index) != pxy_cache.end();
            bool skip_effect = false;
            if (container) {
                auto it = effect_has_embedded.find(index);
                if (it != effect_has_embedded.end() && !it->second)
                    skip_effect = true;
            }
            pass4_jobs.push_back({index, size, std::move(path), model_file, container, from_cache, skip_effect});
        }
        std::vector<Pass4Result> pass4_results(pass4_jobs.size());
        result = zgc::run_ordered(
            pass4_jobs.size(), threads, options.stop_requested,
            [&](size_t i) {
                const Pass4Job &job = pass4_jobs[i];
                if (job.from_pxy_cache || job.skip_empty_effect)
                    return;
                Pass4Result &res = pass4_results[i];
                thread_local std::vector<uint8_t> buf;
                thread_local TxySetSource txy_set;
                buf.resize(static_cast<size_t>(job.size));
                res.read_result = source.read(job.index, buf.data(), buf.size());
                if (res.read_result != Z_OK)
                    return;
                uint32_t ordinal = 0;
                for (size_t offset = 0; offset + 16 <= buf.size();) {
                    size_t length = 0;
                    const uint8_t *at = buf.data() + offset;
                    if (!is_pxy(at, buf.size() - offset, length)) {
                        if (job.model_file)
                            break;
                        TxyFile textures;
                        if (is_txy(at, buf.size() - offset, length) && textures.parse(at, length)) {
                            uint8_t file_key[16];
                            zgc::content_key(at, length, file_key);
                            for (uint32_t set_index = 0; set_index < textures.sets().size(); set_index++) {
                                std::string why;
                                std::vector<zgc::TextureWindow> windows;
                                std::vector<std::vector<zgc::TextureWindow>> levels;
                                if (!txy_set.load(textures, at, length, set_index, why, file_key))
                                    continue;
                                txy_windows(textures, txy_set, set_index, windows, &levels);
                                Pass4Event ev;
                                ev.kind = Pass4Event::kTxySet;
                                if (!zgc::build_texture_twin_levels(txy_set, windows.data(), nullptr, levels.data(),
                                                                    windows.size(), ev.twin, why))
                                    continue;
                                std::memcpy(ev.key, txy_set.content_key(), 16);
                                ev.images = windows.size();
                                for (const std::vector<zgc::TextureWindow> &image_levels : levels) {
                                    ev.mipmapped += image_levels.empty() ? 0 : 1;
                                    ev.levels += image_levels.size();
                                }
                                res.events.push_back(std::move(ev));
                            }
                            Pass4Event done_ev;
                            done_ev.kind = Pass4Event::kTxyFileDone;
                            res.events.push_back(std::move(done_ev));
                            offset += (length + 15) & ~static_cast<size_t>(15);
                            continue;
                        }
                        offset += 16;
                        continue;
                    }
                    PxyFile model;
                    zgc::ModelTwin model_twin;
                    std::string why;
                    std::string model_path = ordinal ? job.path + "#" + std::to_string(ordinal) : job.path;
                    if (job.container)
                        model_path = job.path + "@" + std::to_string(offset);
                    Pass4Event ev;
                    if (!model.parse(at, buf.size() - offset) || !build_model_twin(model, at, model_twin, why) ||
                        !zgc::write_model_twin(model_twin, ev.twin, why)) {
                        ev.kind = Pass4Event::kModelNote;
                        ev.text = model_path + ": " + (why.empty() ? model.error() : why);
                        res.events.push_back(std::move(ev));
                        if (job.model_file)
                            break;
                        offset += 16;
                        continue;
                    }
                    ev.kind = Pass4Event::kModelTwin;
                    ev.text = std::move(model_path);
                    std::memcpy(ev.key, model_twin.content_key, 16);
                    res.events.push_back(std::move(ev));
                    ordinal++;
                    if (model.second_model_offset) {
                        offset += model.second_model_offset;
                    } else if (job.model_file) {
                        break;
                    } else {
                        offset += (static_cast<size_t>(model.file_size) + 15) & ~static_cast<size_t>(15);
                    }
                }
            },
            [&](size_t i) -> int {
                const Pass4Job &job = pass4_jobs[i];
                progress(3, job.index, entry_count, job.path.c_str());
                if (job.skip_empty_effect)
                    return Z_OK;
                if (job.from_pxy_cache) {
                    auto it = pxy_cache.find(job.index);
                    CachedPxyEntry entry = std::move(it->second);
                    pxy_cache.erase(it);
                    if (entry.read_result != Z_OK) {
                        report.error = "cannot read " + job.path;
                        return entry.read_result;
                    }
                    int r = Z_OK;
                    for (const CachedModelItem &item : entry.items) {
                        if (r != Z_OK)
                            break;
                        if (!item.ok) {
                            report.notes.push_back(item.note);
                            continue;
                        }
                        std::string name = hash_text(item.key);
                        if (written.insert(name).second) {
                            r = zpk_writer_add(writer, name.c_str(), item.twin.data(), item.twin.size(), 0, 0);
                            report.twins_written++;
                            report.models++;
                            report.model_bytes += item.twin.size();
                        }
                        if (r == Z_OK) {
                            r = zpk_writer_add(writer, (kTwinPathPrefix + item.model_path).c_str(), item.key, 16, 0, 0);
                            report.paths_written++;
                        }
                        if (r != Z_OK)
                            report.error = "cannot write the twin of " + item.model_path;
                    }
                    return r;
                }
                Pass4Result &res = pass4_results[i];
                if (res.read_result != Z_OK) {
                    report.error = "cannot read " + job.path;
                    return res.read_result;
                }
                int r = Z_OK;
                for (const Pass4Event &ev : res.events) {
                    if (r != Z_OK)
                        break;
                    if (ev.kind == Pass4Event::kTxySet) {
                        std::string name = hash_text(ev.key);
                        if (written.insert(name).second) {
                            r = zpk_writer_add(writer, name.c_str(), ev.twin.data(), ev.twin.size(), 0, 0);
                            report.twins_written++;
                            report.texture_file_sets++;
                            report.texture_file_images += ev.images;
                            report.texture_file_mipmapped += ev.mipmapped;
                            report.texture_file_levels += ev.levels;
                        }
                    } else if (ev.kind == Pass4Event::kTxyFileDone) {
                        report.embedded_texture_files++;
                    } else if (ev.kind == Pass4Event::kModelNote) {
                        report.notes.push_back(ev.text);
                    } else {
                        std::string name = hash_text(ev.key);
                        if (written.insert(name).second) {
                            r = zpk_writer_add(writer, name.c_str(), ev.twin.data(), ev.twin.size(), 0, 0);
                            report.twins_written++;
                            report.models++;
                            report.model_bytes += ev.twin.size();
                        }
                        if (r == Z_OK && job.model_file) {
                            r = zpk_writer_add(writer, (kTwinPathPrefix + ev.text).c_str(), ev.key, 16, 0, 0);
                            report.paths_written++;
                        }
                        if (r != Z_OK)
                            report.error = "cannot write the twin of " + ev.text;
                        if (job.container)
                            report.embedded_models++;
                    }
                }
                res = Pass4Result{};
                return r;
            });
        if (result == Z_ERROR_BUSY && report.error.empty())
            report.error = "interrupted";
    }
    return result;
}

} // namespace

int build_render_pack(const std::string &main_pack_path, const ConvertOptions &options, RenderPackReport &report) {
    int open_error = 0;
    ZpkPack *main_pack = zpk_open(main_pack_path.c_str(), &open_error);
    if (!main_pack) {
        report.error = "cannot open " + main_pack_path;
        return open_error ? open_error : Z_ERROR_IO;
    }
    if (zpk_kind(main_pack) != ZPK_KIND_MAIN) {
        zpk_close(main_pack);
        report.error = main_pack_path + " is not a main pack";
        return Z_ERROR_FORMAT;
    }
    uint8_t main_identity[16];
    zpk_identity(main_pack, main_identity);

    uint8_t identity[16];
    render_pack_identity(main_identity, identity);
    report.pack_path = options.output_dir + "/render.zpk";
    ZpkWriter *writer =
        zpk_writer_create(report.pack_path.c_str(), ZPK_KIND_RENDER, identity, options.compression_level);
    if (!writer) {
        zpk_close(main_pack);
        report.error = "cannot write " + report.pack_path;
        return Z_ERROR_IO;
    }

    int result = build_twins(zgc::PackTwinSource(main_pack), zgc::TwinScope(), writer, options, report);
    zpk_close(main_pack);
    if (result != Z_OK) {
        zpk_writer_abort(writer);
        return result;
    }
    std::string manifest =
        render_manifest_text(main_identity, report.twins_written, report.twins_written + report.paths_written);
    result = zpk_writer_add(writer, ".manifest", manifest.data(), manifest.size(), 0, 0);
    if (result != Z_OK) {
        zpk_writer_abort(writer);
        report.error = "cannot write the manifest of " + report.pack_path;
        return result;
    }
    result = zpk_writer_finish(writer);
    if (result != Z_OK)
        report.error = "cannot finish " + report.pack_path;
    return result;
}

int build_mod_twins(ZfsSystem *files, const std::string &main_pack_path, const std::vector<std::string> &changed,
                    ZpkWriter *writer, const ConvertOptions &options, RenderPackReport &report) {
    int open_error = 0;
    ZpkPack *main_pack = zpk_open(main_pack_path.c_str(), &open_error);
    if (!main_pack) {
        report.error = "cannot open " + main_pack_path;
        return open_error ? open_error : Z_ERROR_IO;
    }
    const std::set<std::string> changed_set(changed.begin(), changed.end());
    zgc::TwinScope scope;
    scope.changed = &changed_set;
    int result = build_twins(zgc::ViewTwinSource(files, main_pack, changed_set), scope, writer, options, report);
    zpk_close(main_pack);
    return result;
}

/* ---- The game's converter for the program (zgame.h) ---- */

namespace {

void copy_text(char *out, size_t size, const std::string &text) {
    std::snprintf(out, size, "%s", text.c_str());
}

void job_options(ZGameConvertJob *job, ConvertOptions &options, const char *stage) {
    options.output_dir = job->folder;
    options.skip_checks = job->skip_checks;
    if (job->compression_level > 0)
        options.compression_level = job->compression_level;
    if (job->stop_requested)
        options.stop_requested = [job]() { return job->stop_requested(job->user); };
    if (job->progress) {
        options.progress = [job, stage](const ConvertProgress &p) {
            ZGameConvertProgress out = {
                stage, p.current ? p.current : "", p.files_done, p.files_total, p.bytes_done, p.bytes_total};
            job->progress(job->user, &out);
        };
    }
}

int game_identify(ZdDisc *disc, ZGameDiscIdentity *out) {
    *out = ZGameDiscIdentity{};
    out->disc = -1;
    ZdDiscInfo info;
    int result = zd_info(disc, &info);
    if (result != Z_OK)
        return result;
    /* The boot program's name tells the two discs apart, and from the discs of other games: both
     * discs hold the same program under the names of their product codes. */
    const zgc::Release *release = find_release(info.boot_file);
    if (!release)
        return Z_OK;
    out->disc = release->disc;
    copy_text(out->release, sizeof(out->release), release->code);
    copy_text(out->program, sizeof(out->program), release->program);
    out->supported = program_played(release->program);
    DiscIdentity id;
    result = identify(disc, id);
    if (result != Z_OK) {
        copy_text(out->notes, sizeof(out->notes), "the boot program of the disc cannot be read\n");
        return Z_OK;
    }
    out->complete = id.complete;
    copy_text(out->variant, sizeof(out->variant), id.variant);
    copy_text(out->notes, sizeof(out->notes), id.complete ? (id.variant.empty() ? id.difference : "") : id.missing);
    return Z_OK;
}

int game_convert_disc(ZdDisc *disc, ZGameConvertJob *job) {
    ZGameDiscIdentity identity;
    int result = game_identify(disc, &identity);
    if (result == Z_OK && identity.disc < 0) {
        copy_text(job->error, sizeof(job->error), "not a disc of this game");
        return Z_ERROR_NOT_FOUND;
    }
    ConvertOptions options;
    job_options(job, options, "convert");
    ConvertReport report;
    result = convert_disc(disc, options, report);
    for (const std::string &note : report.notes)
        zlog_write(zlog_channel("convert"), ZLOG_WARN, "%s", note.c_str());
    job->files_written = report.files_written;
    job->files_resumed = report.files_resumed;
    job->pack_count = 0;
    if (result != Z_OK) {
        copy_text(job->error, sizeof(job->error), report.error);
        return result;
    }
    /* A disc that is converted again, because its check was stopped, is checked whole. */
    if (!report.common_kept || report.story_kept)
        copy_text(job->packs[job->pack_count++], sizeof(job->packs[0]), report.common_pack_path);
    copy_text(job->packs[job->pack_count++], sizeof(job->packs[0]), report.story_pack_path);
    return result;
}

uint64_t game_bytes_done(ZdDisc *disc, const char *folder) {
    DiscIdentity id;
    if (identify(disc, id) != Z_OK || id.story_group == 0)
        return 0;
    const std::string common = std::string(folder) + "/" + pack_name(0);
    const bool kept = pack_complete(common, pack_identity(id, 0).digest);
    const std::string story = std::string(folder) + "/" + pack_name(id.story_group);
    const bool story_kept = pack_complete(story, pack_identity(id, id.story_group).digest);
    return zgc::pack_file_bytes(kept ? common : common + ".part") +
           zgc::pack_file_bytes(story_kept ? story : story + ".part");
}

int game_build_render_pack(ZGameConvertJob *job) {
    ConvertOptions options;
    job_options(job, options, "render");
    RenderPackReport report;
    /* The twins come from the common pack alone: the packs of the discs hold no file that has one. */
    int result = build_render_pack(std::string(job->folder) + "/" + pack_name(0), options, report);
    for (const std::string &note : report.notes)
        zlog_write(zlog_channel("convert"), ZLOG_DEBUG, "no twin: %s", note.c_str());
    job->pack_count = 0;
    if (result == Z_OK)
        copy_text(job->packs[job->pack_count++], sizeof(job->packs[0]), report.pack_path);
    else
        copy_text(job->error, sizeof(job->error), report.error);
    return result;
}

bool game_render_pack_current(const char *folder) {
    int error = 0;
    ZpkPack *main_pack = zpk_open((std::string(folder) + "/" + pack_name(0)).c_str(), &error);
    if (!main_pack)
        return false;
    uint8_t main_identity[16], expected[16], have[16];
    zpk_identity(main_pack, main_identity);
    zpk_close(main_pack);
    render_pack_identity(main_identity, expected);
    ZpkPack *render_pack = zpk_open((std::string(folder) + "/render.zpk").c_str(), &error);
    if (!render_pack)
        return false;
    zpk_identity(render_pack, have);
    bool current = zpk_kind(render_pack) == ZPK_KIND_RENDER && std::memcmp(have, expected, 16) == 0;
    zpk_close(render_pack);
    return current;
}

int game_data_identity(const char *folder, ZGameDataIdentity *out) {
    *out = ZGameDataIdentity{};
    const std::string common = zgc::pack_manifest(std::string(folder) + "/" + pack_name(0));
    if (common.empty())
        return Z_ERROR_NOT_FOUND;
    /* The common pack names its program. One written before it did names none: the packs of the
     * discs beside it name their boot programs. The variants are those of the discs. */
    std::string program = zgc::manifest_value(common, "program"), variants;
    for (int group = 1; group <= 2; group++) {
        const std::string manifest = zgc::pack_manifest(std::string(folder) + "/" + pack_name(group));
        if (manifest.empty())
            continue;
        if (program.empty())
            program = pack_program(manifest);
        std::string variant = zgc::manifest_value(manifest, "data_set");
        if (!variant.empty() && variant != "unknown")
            variants += (variants.empty() ? "" : ", ") + variant;
    }
    copy_text(out->program, sizeof(out->program), program);
    copy_text(out->variant, sizeof(out->variant), variants);
    out->supported = program_played(program);
    return Z_OK;
}

} // namespace

} // namespace x2

extern "C" const ZGameConverter x2_game_converter = {
    x2::game_identify,      x2::game_convert_disc, x2::game_build_render_pack, x2::game_render_pack_current,
    x2::game_data_identity, x2::game_bytes_done,
};
