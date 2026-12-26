#include "x3_convert.h"

#include "engine/zgc_font_twin.h"
#include "engine/zgc_parallel.h"
#include "engine/zgc_texture_twin.h"
#include "engine/zgc_twin_source.h"
#include "engine/zgc_txy.h"
#include "x3_effect_twin.h"
#include "x3_font_twin.h"
#include "x3_model_twin.h"
#include "x3_texture_windows.h"
#include "x3_xc.h"
#include "zohar/zfs.h"
#include "zohar/zgame.h"
#include "zohar/zlog.h"

#include <xxhash.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace x3 {

namespace {

/* The releases of the game, two discs each, both with the program of the first disc's code.
 * Sources:
 *   SLUS-21389, SLUS-21417  the North American discs, whose program the module's code follows.
 *                           The two boot programs are the same file.
 *   SLPS-25640, SLPS-25641  the Japanese release, from the public disc and serial databases.
 *   SCAJ-20179, SCAJ-20180  the Asian release of the Japanese program, from the same databases.
 * The game had no European release. */
const zgc::Release kReleases[] = {
    {"SLUS_213.89", "SLUS-21389", "SLUS-21389", "North America", 0},
    {"SLUS_214.17", "SLUS-21417", "SLUS-21389", "North America", 1},
    {"SLPS_256.40", "SLPS-25640", "SLPS-25640", "Japan", 0},
    {"SLPS_256.41", "SLPS-25641", "SLPS-25640", "Japan", 1},
    {"SCAJ_201.79", "SCAJ-20179", "SCAJ-20179", "Asia", 0},
    {"SCAJ_201.80", "SCAJ-20180", "SCAJ-20179", "Asia", 1},
};

/* The catalog of known variants (Variant in x3_convert.h). */
const Variant kVariants[] = {
    {"SLUS-21389",
     "SLUS_213.89",
     "ef0908dd554e43f29c895ea49b15d22a",
     1,
     {"510139d830c904627ccfb4959d8be5b5", "6ea3443f23b3828f7bf9deb18ce76c37"},
     {9867, 3649}},
    {"SLUS-21417",
     "SLUS_214.17",
     "ef0908dd554e43f29c895ea49b15d22a",
     2,
     {"510139d830c904627ccfb4959d8be5b5", "efce968939f9e4ac30189412ed335af1"},
     {9867, 1709}},
    {"SLPS-25640",
     "SLPS_256.40",
     "b11cc3cf3490b4f54b520f1b4dfb5b2f",
     1,
     {"41dbf9f605c2b4e3862b7a204aeedbf8", "a59803e24d73c939d19efbe0a204c019"},
     {10455, 3683}},
    {"SLPS-25641",
     "SLPS_256.41",
     "b11cc3cf3490b4f54b520f1b4dfb5b2f",
     2,
     {"41dbf9f605c2b4e3862b7a204aeedbf8", "cf2dbbc92213064b28e6d9565c826f10"},
     {10455, 1728}},
};

/* The files of the common group that the module's code reads on its way to the title screen,
 * which it cannot start without: the font, the system texts, the sound bank list, the credits and
 * the title. Checked for the programs the code plays; another program reads files of its own. */
const char *const kNeededFilesNorthAmerica[] = {
    "mnu\\us\\font1.bin",    "mnu\\us\\menutext.txd", "mnu\\us\\devchk.txd", "snd\\dat\\Master.dap",
    "mnu\\credit.bin",       "mnu\\us\\titleobj.xtx", "mnu\\us\\title1.png",  "mov\\titlebg1.sfd",
};
const char *const kNeededFilesJapan[] = {
    "mnu\\jp\\font1.bin",    "mnu\\jp\\menutext.txd", "mnu\\jp\\devchk.txd", "snd\\dat\\Master.dap",
    "mnu\\credit.bin",       "mnu\\jp\\titleobj.xtx", "mnu\\jp\\title1.png",  "mov\\titlebg1.sfd",
};

const char *const *needed_files(const char *program, size_t &count) {
    if (program && std::strcmp(program, "SLPS-25640") == 0) {
        count = sizeof(kNeededFilesJapan) / sizeof(kNeededFilesJapan[0]);
        return kNeededFilesJapan;
    }
    count = sizeof(kNeededFilesNorthAmerica) / sizeof(kNeededFilesNorthAmerica[0]);
    return kNeededFilesNorthAmerica;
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

/* The program a pack of the folder was converted from, from its manifest. */
std::string pack_program(const std::string &manifest) {
    std::string program = zgc::manifest_value(manifest, "program");
    if (program.empty()) {
        const zgc::Release *release = find_release(zgc::manifest_value(manifest, "boot_file").c_str());
        program = release ? release->program : "";
    }
    return program;
}

bool has_suffix(const std::string &text, const char *suffix) {
    size_t n = std::strlen(suffix);
    if (text.size() < n)
        return false;
    for (size_t i = 0; i < n; i++)
        if (std::tolower(static_cast<unsigned char>(text[text.size() - n + i])) != suffix[i])
            return false;
    return true;
}

std::string manifest_text(const DiscIdentity &id, int group, uint64_t entry_count) {
    int slot = group == 0 ? 0 : 1;
    std::string text;
    text += "format = \"zohar main pack\"\n";
    text += "game = \"x3\"\n";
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
    std::vector<uint8_t> stored;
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
        /* The packed bit of the earlier games' archives: no record of the game's discs has it, and
         * the game has no decoder for whole packed files, so the bytes are kept as they are. */
        if (f.packed)
            report.notes.push_back(f.path + ": the directory record has the packed bit, kept as stored");
        /* Movies, sound streams, the event packs (already packed) and the pictures are stored as
         * they are: their coding leaves nothing to gain. Everything else is offered to the
         * compressor. */
        bool stream = has_suffix(f.path, ".sfd") || has_suffix(f.path, ".adx") || has_suffix(f.path, ".xep") ||
                      has_suffix(f.path, ".jpg") || has_suffix(f.path, ".png");
        uint32_t flags = stream ? ZPK_ENTRY_RAW : 0;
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
        if (result != Z_OK) {
            zgc::leave_disc_pack(writer, result);
            report.error = "cannot convert " + f.path;
            return result;
        }
        report.bytes_out += f.stored_size;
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
            zpk_writer_suspend(writer);
            report.error = "cannot convert " + piece_name;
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

const char kProgram[] = "SLUS-21389";
const char *const kPlayedPrograms[] = {"SLUS-21389", "SLPS-25640"};
const size_t kPlayedProgramCount = sizeof(kPlayedPrograms) / sizeof(kPlayedPrograms[0]);

bool program_played(const char *program) {
    if (!program)
        return false;
    for (size_t i = 0; i < kPlayedProgramCount; i++)
        if (std::strcmp(program, kPlayedPrograms[i]) == 0)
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
            size_t needed_count = 0;
            const char *const *needed_list = needed_files(out.release->program, needed_count);
            for (size_t i = 0; i < needed_count; i++) {
                const char *needed = needed_list[i];
                bool found = false;
                for (const zgc::ArchiveFile &f : common.files())
                    if ((found = same_path(f.path, needed)))
                        break;
                if (!found)
                    out.missing += std::string("the file ") + needed + " is missing\n";
            }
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

/* The files that get a font twin: North America (mnu\us) and Japan (mnu\jp). */
const char *const kFontPaths[] = {
    "mnu\\us\\font0.bin", "mnu\\us\\font1.bin",
    "mnu\\jp\\font0.bin", "mnu\\jp\\font1.bin",
};
const char kTwinPathPrefix[] = "twin:";

std::string formats_text() {
    std::string text;
    text += "format = \"zohar render pack\"\n";
    text += "game = \"x3\"\n";
    text += "converter_version = " + std::to_string(kConverterVersion) + "\n";
    text += "container_version = " + std::to_string(ZPK_CONTAINER_VERSION) + "\n";
    text += "font_twin_version = " + std::to_string(zgc::kFontTwinVersion) + "\n";
    text += "texture_twin_version = " + std::to_string(zgc::kTextureTwinVersionLevels) + "\n";
    text += "model_twin_version = " + std::to_string(zgc::kModelTwinVersionEmboss) + "\n";
    text += "pxy_twin_revision = " + std::to_string(zgc::kPxyTwinRevision) + "\n";
    text += "texture_windows_revision = " + std::to_string(kTextureWindowsRevision) + "\n";
    return text;
}

std::string render_manifest_text(const uint8_t main_identity[16], uint64_t twin_count, uint64_t entry_count) {
    std::string text = formats_text();
    text += "effect_twin_revision = " + std::to_string(kEffectTwinRevision) + "\n";
    text += "main_pack_identity = \"" + hash_text(main_identity) + "\"\n";
    text += "twin_count = " + std::to_string(twin_count) + "\n";
    text += "entry_count = " + std::to_string(entry_count) + "\n";
    return text;
}

std::string disc_render_manifest_text(int group, const uint8_t disc_identity[16], uint64_t twin_count,
                                      uint64_t entry_count) {
    std::string text = formats_text();
    text += "disc = " + std::to_string(group) + "\n";
    text += "disc_pack_identity = \"" + hash_text(disc_identity) + "\"\n";
    text += "twin_count = " + std::to_string(twin_count) + "\n";
    text += "entry_count = " + std::to_string(entry_count) + "\n";
    return text;
}

void identity_of(const std::string &text, uint8_t out[16]) {
    XXH128_canonical_t identity;
    XXH128_canonicalFromHash(&identity, XXH3_128bits(text.data(), text.size()));
    std::memcpy(out, identity.digest, 16);
}

/* The entries of a pack with one tag: 0 for the common pack, the disc's number for a disc pack. */
class TaggedPackSource : public zgc::TwinSource {
  public:
    TaggedPackSource(const ZpkPack *pack, uint32_t tag) : pack_(pack), tag_(tag) {}
    uint64_t count() const override { return zpk_entry_count(pack_); }
    bool info(uint64_t index, std::string &path, uint64_t &size) const override {
        ZpkEntryInfo entry;
        if (zpk_entry_info(pack_, index, &entry) != Z_OK || entry.tag != tag_ || entry.key[0] == '.')
            return false;
        path = entry.key;
        size = entry.size;
        return true;
    }
    int read(uint64_t index, void *out, size_t size) const override { return zpk_read(pack_, index, 0, out, size); }
    int64_t find(const std::string &path) const override { return zpk_find(pack_, path.c_str(), tag_); }

  private:
    const ZpkPack *pack_;
    uint32_t tag_;
};

/* A render pack's writer and what it has written. */
struct TwinWriter {
    ZpkWriter *writer;
    RenderPackReport &report;
    std::unordered_set<std::string> written;
    /* The tag of the path entries: 0 in the main render pack, the disc's number in a disc's, since
     * the two discs name different files with the same paths. The twins themselves are keyed by
     * their content and carry tag 0. */
    uint32_t path_tag = 0;
    int result = Z_OK;

    /* A twin under its key, once. True when it was new. */
    bool twin(const uint8_t key[16], const std::vector<uint8_t> &bytes) {
        const std::string name = hash_text(key);
        if (result != Z_OK || !written.insert(name).second)
            return false;
        result = zpk_writer_add(writer, name.c_str(), bytes.data(), bytes.size(), 0, 0);
        if (result != Z_OK)
            report.error = "cannot write the twin " + name;
        report.twins_written++;
        return true;
    }
    void path(const std::string &game_path, const uint8_t key[16]) {
        const std::string name = kTwinPathPrefix + game_path;
        if (result != Z_OK || !written.insert(name).second)
            return;
        result = zpk_writer_add(writer, name.c_str(), key, 16, path_tag, 0);
        if (result != Z_OK)
            report.error = "cannot write " + name;
        report.paths_written++;
    }
    void failure(const std::string &where, const std::string &why) {
        report.notes.push_back(where + ": " + why);
        report.failed++;
    }
};

std::string lower_text(const std::string &text) {
    std::string lower;
    for (char ch : text)
        lower += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return lower;
}

/* Buffered output produced by a worker thread for one pack entry, replayed in exact deterministic
 * order on the main thread. */
struct WorkEvent {
    enum Kind { kSheetTwin, kTxySet, kModelTwin, kFailure };
    Kind kind = kFailure;
    uint8_t key[16] = {};
    std::vector<uint8_t> twin;
    std::string label; /* path label (or empty) for twins; "where" for kFailure */
    std::string why;   /* for kFailure */
    uint64_t images = 0, mipmapped = 0, levels = 0;
};

struct WorkOutput {
    int read_result = Z_OK;
    uint64_t sheet_files = 0;
    uint64_t texture_files = 0, texture_containers = 0, texture_embedded = 0;
    uint64_t texture_sets_read = 0;
    uint64_t mipmap_conflicts = 0;
    uint64_t model_files = 0, model_containers = 0;
    uint64_t event_packs = 0, scanned_models = 0, scanned_texture_files = 0;
    uint64_t models_read = 0, model_failed = 0, model_unknown_format = 0;
    PxyForms forms;
    std::vector<zgc::TextureLevelRequest> raw_level_requests;
    std::vector<WorkEvent> events;

    void failure(const std::string &where, const std::string &why) {
        WorkEvent ev;
        ev.kind = WorkEvent::kFailure;
        ev.label = where;
        ev.why = why;
        events.push_back(std::move(ev));
    }
};

void replay_work_output(TwinWriter &out, const WorkOutput &wo) {
    RenderPackReport &report = out.report;
    report.sheet_files += wo.sheet_files;
    report.texture_files += wo.texture_files;
    report.texture_containers += wo.texture_containers;
    report.texture_embedded += wo.texture_embedded;
    report.texture_sets_read += wo.texture_sets_read;
    report.mipmap_conflicts += wo.mipmap_conflicts;
    report.model_files += wo.model_files;
    report.model_containers += wo.model_containers;
    report.event_packs += wo.event_packs;
    report.scanned_models += wo.scanned_models;
    report.scanned_texture_files += wo.scanned_texture_files;
    report.models_read += wo.models_read;
    report.model_failed += wo.model_failed;
    report.model_unknown_format += wo.model_unknown_format;
    report.forms.merge(wo.forms);
    for (const WorkEvent &ev : wo.events) {
        if (out.result != Z_OK)
            break;
        if (ev.kind == WorkEvent::kFailure) {
            out.failure(ev.label, ev.why);
        } else if (ev.kind == WorkEvent::kSheetTwin) {
            if (out.twin(ev.key, ev.twin))
                report.sheet_twins++;
            out.path(ev.label, ev.key);
        } else if (ev.kind == WorkEvent::kTxySet) {
            if (out.twin(ev.key, ev.twin)) {
                report.texture_sets++;
                report.texture_images += ev.images;
                report.texture_mipmapped += ev.mipmapped;
                report.texture_levels += ev.levels;
            }
            if (!ev.label.empty())
                out.path(ev.label, ev.key);
        } else {
            if (out.twin(ev.key, ev.twin)) {
                report.model_twins++;
                report.model_bytes += ev.twin.size();
            }
            if (!ev.label.empty())
                out.path(ev.label, ev.key);
        }
    }
}

/* The twins of every set of a texture set at data. label names it in the path entries, or is
 * empty for a texture set that gets none. requests are the levels the models drawn with it ask of
 * its mipmapped textures (null: the levels come from the records alone). */
void collect_texture_set_twins(WorkOutput &wo, zgc::TxySetSource &set, const uint8_t *data, size_t size,
                               const std::string &label, const std::string &where,
                               const std::vector<zgc::TextureLevelRequest> *requests = nullptr) {
    zgc::TxyFile file;
    if (!file.parse(data, size)) {
        wo.failure(where, file.error());
        return;
    }
    uint8_t file_key[16];
    zgc::content_key(data, size, file_key);
    for (uint32_t set_index = 0; set_index < file.sets().size(); set_index++) {
        std::string why, set_name = where + "#" + std::to_string(set_index);
        std::vector<zgc::TextureWindow> windows;
        std::vector<std::vector<zgc::TextureWindow>> levels;
        if (!set.load(file, data, size, set_index, why, file_key)) {
            wo.failure(set_name, why);
            continue;
        }
        zgc::txy_windows(file, set, set_index, windows, &levels, requests);
        WorkEvent ev;
        ev.kind = WorkEvent::kTxySet;
        if (!zgc::build_texture_twin_levels(set, windows.data(), nullptr, levels.data(), windows.size(), ev.twin, why)) {
            wo.failure(set_name, why);
            continue;
        }
        wo.texture_sets_read++;
        std::memcpy(ev.key, set.content_key(), 16);
        ev.images = windows.size();
        for (const std::vector<zgc::TextureWindow> &image_levels : levels) {
            ev.mipmapped += image_levels.empty() ? 0 : 1;
            ev.levels += image_levels.size();
        }
        if (!label.empty())
            ev.label = label + "#" + std::to_string(set_index);
        wo.events.push_back(std::move(ev));
    }
}

/* The twins of the models of a chain at data (x3_pxy.h): the model there and the second model it
 * names. label names them in the path entries (label, then label#1 for the second), or is empty. */
void collect_model_twins(WorkOutput &wo, const uint8_t *data, size_t size, const std::string &label,
                         const std::string &where, std::vector<zgc::TextureLevelRequest> *requests = nullptr,
                         std::vector<zgc::TextureLevelRequest> *raw_requests = nullptr) {
    std::vector<ModelPlace> places;
    model_chain(data, size, places);
    if (places.empty()) {
        wo.failure(where, "not a model file");
        return;
    }
    for (const ModelPlace &place : places) {
        const std::string name = place.ordinal ? where + "#" + std::to_string(place.ordinal) : where;
        wo.models_read++;
        ModelTwinResult model;
        std::string why;
        if (!build_model_twin(data + place.offset, size - place.offset, model, why)) {
            wo.model_failed++;
            wo.model_unknown_format += model.unknown_format ? 1 : 0;
            wo.failure(name, why);
            continue;
        }
        wo.forms.add(model.model, data + place.offset, place.ordinal);
        if (requests)
            wo.mipmap_conflicts += zgc::model_level_requests(model.model, *requests);
        if (raw_requests)
            zgc::extract_model_level_requests(model.model, *raw_requests);
        WorkEvent ev;
        ev.kind = WorkEvent::kModelTwin;
        std::memcpy(ev.key, model.key, 16);
        ev.twin = std::move(model.twin);
        if (!label.empty())
            ev.label = place.ordinal ? label + "#" + std::to_string(place.ordinal) : label;
        wo.events.push_back(std::move(ev));
    }
}

/* Bytes that hold models and texture sets one after the other, each at a multiple of 16 bytes:
 * the unpacked event packs and the effect files. */
void collect_scanned_twins(WorkOutput &wo, zgc::TxySetSource &txy_set, const uint8_t *data, size_t size,
                           const std::string &where) {
    for (size_t at = 0; at + 16 <= size;) {
        size_t length = 0;
        if (zgc::is_pxy(data + at, size - at, length)) {
            std::vector<ModelPlace> places;
            model_chain(data + at, size - at, places);
            size_t end = at + length;
            for (const ModelPlace &p : places)
                end = std::max(end, at + p.offset + p.length);
            collect_model_twins(wo, data + at, size - at, std::string(), where + "@" + std::to_string(at));
            wo.scanned_models += places.size();
            at = (end + 15) & ~static_cast<size_t>(15);
            continue;
        }
        if (zgc::is_txy(data + at, size - at, length)) {
            collect_texture_set_twins(wo, txy_set, data + at, length, std::string(), where + "@" + std::to_string(at));
            wo.scanned_texture_files++;
            at += (length + 15) & ~static_cast<size_t>(15);
            continue;
        }
        at += 16;
    }
}

/* A container (x3_xc.h): its models (the section "pxy") and its texture sets (the section "txy"),
 * which take the levels the container's models ask of them. */
bool collect_container_twins(WorkOutput &wo, zgc::TxySetSource &txy_set, const uint8_t *data, size_t size,
                             const std::string &label, const std::string &where) {
    std::vector<uint8_t> payload;
    std::string why;
    XcHeader header;
    if (!xc_unpack(data, size, payload, why, &header)) {
        wo.failure(where, why);
        return false;
    }
    std::vector<XcSection> sections;
    if (!xc_sections(header, payload.data(), payload.size(), sections, why)) {
        wo.failure(where, why);
        return false;
    }
    std::vector<zgc::TextureLevelRequest> requests;
    bool found = false;
    for (const XcSection &s : sections) {
        if (s.name != "pxy" || s.size == 0)
            continue;
        found = true;
        wo.model_containers++;
        collect_model_twins(wo, payload.data() + s.offset, s.size, label.empty() ? label : label + "|pxy",
                            where + "|pxy", &requests);
    }
    for (const XcSection &s : sections) {
        if (s.name != "txy" || s.size == 0)
            continue;
        found = true;
        wo.texture_containers++;
        collect_texture_set_twins(wo, txy_set, payload.data() + s.offset, s.size,
                                  label.empty() ? label : label + "|txy", where + "|txy", &requests);
    }
    return found;
}

/* Every twin of the files of one pack: the fonts, the picture sheets, the texture sets, the models
 * and the effect files, wherever they are (x3_convert.h lists the places). */
void pack_twins(const zgc::TwinSource &source, TwinWriter &out, const ConvertOptions &options) {
    const unsigned threads = zgc::worker_threads(options.threads);
    RenderPackReport &report = out.report;
    std::vector<uint8_t> bytes, twin;
    auto read = [&](uint64_t index, uint64_t size, const std::string &path) {
        bytes.resize(static_cast<size_t>(size));
        int r = source.read(index, bytes.data(), bytes.size());
        if (r != Z_OK) {
            report.error = "cannot read " + path;
            out.result = r;
        }
        return r == Z_OK;
    };
    const uint64_t entry_count = source.count();
    /* The progress: three passes over the entries (the models of the loose files, every file, the
     * effect files), each a third of the whole. */
    auto progress = [&](uint64_t pass, uint64_t index, const std::string &path) {
        if (!options.progress || entry_count == 0)
            return;
        const uint64_t total = 3 * entry_count, at = pass * entry_count + index;
        options.progress({"twins", path.c_str(), at, total, at, total});
    };
    /* The fonts, which only the common pack has. */
    for (const char *path : kFontPaths) {
        int64_t index = source.find(path);
        std::string found;
        uint64_t size = 0;
        if (index < 0 || !source.info(static_cast<uint64_t>(index), found, size))
            continue;
        if (!read(static_cast<uint64_t>(index), size, path))
            return;
        std::string why;
        if (!build_font_twin(bytes.data(), bytes.size(), twin, why)) {
            out.failure(path, why);
            continue;
        }
        uint8_t key[16];
        zgc::content_key(bytes.data(), bytes.size(), key);
        if (out.twin(key, twin))
            report.fonts++;
        out.path(path, key);
    }
    if (out.result != Z_OK)
        return;

    /* Pass 1: The loose models first (.pxy): a loose texture file takes the levels that the models
     * of its name ask of it (the model file with the extension .pxy, as in Episode II). */
    std::map<std::string, std::vector<zgc::TextureLevelRequest>> level_requests;
    {
        struct PxyJob {
            uint64_t index = 0, size = 0;
            std::string path;
            std::string textures;
        };
        std::vector<PxyJob> pxy_jobs;
        for (uint64_t index = 0; index < entry_count; index++) {
            std::string path;
            uint64_t size = 0;
            if (!source.info(index, path, size) || !has_suffix(path, ".pxy"))
                continue;
            std::string textures = lower_text(path);
            textures.replace(textures.size() - 4, 4, ".txy");
            pxy_jobs.push_back({index, size, std::move(path), std::move(textures)});
        }
        std::vector<WorkOutput> pxy_results(pxy_jobs.size());
        int run_res = zgc::run_ordered(
            pxy_jobs.size(), threads, options.stop_requested,
            [&](size_t i) {
                const PxyJob &job = pxy_jobs[i];
                WorkOutput &wo = pxy_results[i];
                thread_local std::vector<uint8_t> buf;
                buf.resize(static_cast<size_t>(job.size));
                wo.read_result = source.read(job.index, buf.data(), buf.size());
                if (wo.read_result != Z_OK)
                    return;
                wo.model_files = 1;
                collect_model_twins(wo, buf.data(), buf.size(), job.path, job.path, nullptr, &wo.raw_level_requests);
            },
            [&](size_t i) -> int {
                const PxyJob &job = pxy_jobs[i];
                WorkOutput &wo = pxy_results[i];
                progress(0, job.index, job.path);
                if (wo.read_result != Z_OK) {
                    report.error = "cannot read " + job.path;
                    out.result = wo.read_result;
                    return wo.read_result;
                }
                if (!wo.raw_level_requests.empty()) {
                    report.mipmap_conflicts +=
                        zgc::merge_level_requests(wo.raw_level_requests, level_requests[job.textures]);
                }
                replay_work_output(out, wo);
                wo = WorkOutput{};
                return out.result;
            });
        if (run_res == Z_ERROR_BUSY && out.result == Z_OK) {
            report.error = "interrupted";
            out.result = Z_ERROR_BUSY;
        }
        if (out.result != Z_OK)
            return;
    }

    /* Prepare Pass 2 jobs and the sorted effect file table so .esd/.esp files read in Pass 2 also
     * extract their effect script pairs and pre-build non-common effect twins in the same read. */
    struct EffectFile {
        std::string path;
        uint64_t index = 0, size = 0;
        bool container = false;
    };
    struct EffectPart {
        std::string where;
        bool common_package = false;
        bool empty = false;
        bool built = false;
        bool ok = false;
        std::string why;
        EffectTwin twin;
        std::vector<uint8_t> raw_bytes; /* kept for common packages (default.esp, cfdef.esp) */
    };
    struct EffectEntryWork {
        bool scanned = false;
        int read_result = Z_OK;
        bool container_failed = false;
        std::string container_why;
        std::vector<zgc::EffectPair> common;
        std::vector<EffectPart> parts;
    };
    struct Pass2Job {
        enum Kind { kSheet, kTextures, kContainer, kPack, kEvents, kEffect };
        uint64_t index = 0, size = 0;
        std::string path;
        std::string lower_path;
        Kind kind = kEffect;
        size_t effect_idx = SIZE_MAX;
    };

    std::vector<EffectFile> effect_files;
    std::vector<Pass2Job> pass2_jobs;
    for (uint64_t index = 0; index < entry_count; index++) {
        std::string path;
        uint64_t size = 0;
        if (!source.info(index, path, size))
            continue;
        const bool sheet = has_suffix(path, ".xtx"), textures = has_suffix(path, ".txy");
        const bool container = has_suffix(path, ".chr") || has_suffix(path, ".wpn") || has_suffix(path, ".map") ||
                               has_suffix(path, ".bin");
        const bool pack = has_suffix(path, ".chp"), events = has_suffix(path, ".xep");
        const bool effect = has_suffix(path, ".esd") || has_suffix(path, ".esp"), motions = has_suffix(path, ".sme");
        if (effect || motions)
            effect_files.push_back({path, index, size, motions});
        if (!sheet && !textures && !container && !pack && !events && !effect)
            continue;
        Pass2Job::Kind kind = sheet       ? Pass2Job::kSheet
                              : textures  ? Pass2Job::kTextures
                              : container ? Pass2Job::kContainer
                              : pack      ? Pass2Job::kPack
                              : events    ? Pass2Job::kEvents
                                          : Pass2Job::kEffect;
        std::string lower = textures ? lower_text(path) : std::string();
        pass2_jobs.push_back({index, size, std::move(path), std::move(lower), kind, SIZE_MAX});
    }
    std::sort(effect_files.begin(), effect_files.end(),
              [](const EffectFile &a, const EffectFile &b) { return a.path < b.path; });
    std::unordered_map<uint64_t, size_t> effect_index_by_entry;
    effect_index_by_entry.reserve(effect_files.size());
    for (size_t n = 0; n < effect_files.size(); n++)
        effect_index_by_entry[effect_files[n].index] = n;
    for (Pass2Job &job : pass2_jobs) {
        if (job.kind == Pass2Job::kEffect)
            job.effect_idx = effect_index_by_entry[job.index];
    }

    std::vector<EffectEntryWork> effect_works(effect_files.size());
    std::atomic<size_t> effect_cache_bytes{0};
    const size_t kEffectCacheLimit = 128u << 20;
    static const std::vector<zgc::EffectPair> kNoEffectPairs;

    auto process_effect_part = [&](const uint8_t *data, size_t size, const std::string &where, EffectEntryWork &ew) {
        std::vector<zgc::EffectPair> own, common;
        zgc::effect_script_pairs(data, size, own, common);
        ew.common.insert(ew.common.end(), common.begin(), common.end());
        EffectPart part;
        part.where = where;
        part.common_package = is_common_effect_package(where);
        part.empty = (size == 0);
        if (part.empty) {
            part.built = true;
            part.ok = true;
        } else if (part.common_package) {
            part.raw_bytes.assign(data, data + size);
        } else if (effect_cache_bytes.load(std::memory_order_relaxed) < kEffectCacheLimit) {
            part.built = true;
            part.ok = build_effect_twin(data, size, false, kNoEffectPairs, part.twin, part.why);
            effect_cache_bytes.fetch_add(part.twin.twin.size(), std::memory_order_relaxed);
        }
        ew.parts.push_back(std::move(part));
    };

    /* Pass 2: Every file in turn, computed in parallel and emitted in exact entry order. */
    {
        std::vector<WorkOutput> pass2_results(pass2_jobs.size());
        int run_res = zgc::run_ordered(
            pass2_jobs.size(), threads, options.stop_requested,
            [&](size_t i) {
                const Pass2Job &job = pass2_jobs[i];
                WorkOutput &wo = pass2_results[i];
                thread_local std::vector<uint8_t> buf;
                thread_local zgc::TextureSetSource xtx_set;
                thread_local zgc::TxySetSource txy_set;
                buf.resize(static_cast<size_t>(job.size));
                wo.read_result = source.read(job.index, buf.data(), buf.size());
                if (wo.read_result != Z_OK)
                    return;
                if (job.kind == Pass2Job::kSheet) {
                    wo.sheet_files = 1;
                    std::string why;
                    std::vector<zgc::TextureWindow> windows;
                    std::vector<uint32_t> flags;
                    if (!xtx_set.load_xtx(buf.data(), buf.size(), why)) {
                        wo.failure(job.path, why);
                        return;
                    }
                    xtx_set.default_windows(windows, flags);
                    texture_set_windows(job.path, windows);
                    flags.resize(windows.size(), zgc::kTextureImageFromTable);
                    WorkEvent ev;
                    ev.kind = WorkEvent::kSheetTwin;
                    if (!zgc::build_texture_twin(xtx_set, windows.data(), flags.data(), windows.size(), ev.twin, why)) {
                        wo.failure(job.path, why);
                        return;
                    }
                    std::memcpy(ev.key, xtx_set.content_key(), 16);
                    ev.label = job.path;
                    wo.events.push_back(std::move(ev));
                } else if (job.kind == Pass2Job::kTextures) {
                    wo.texture_files = 1;
                    auto req_it = level_requests.find(job.lower_path);
                    collect_texture_set_twins(wo, txy_set, buf.data(), buf.size(), job.path, job.path,
                                              req_it != level_requests.end() ? &req_it->second : nullptr);
                } else if (job.kind == Pass2Job::kContainer) {
                    if (is_xc(buf.data(), buf.size()))
                        collect_container_twins(wo, txy_set, buf.data(), buf.size(), job.path, job.path);
                } else if (job.kind == Pass2Job::kPack) {
                    for (size_t at = 0; at + kXcNamedHeaderSize <= buf.size();) {
                        const size_t length = xc_length(buf.data() + at, buf.size() - at);
                        if (length == 0) {
                            at += 16;
                            continue;
                        }
                        if (collect_container_twins(wo, txy_set, buf.data() + at, length, std::string(),
                                                    job.path + "@" + std::to_string(at)))
                            wo.texture_embedded++;
                        at += (length + 15) & ~static_cast<size_t>(15);
                    }
                } else if (job.kind == Pass2Job::kEvents) {
                    std::vector<uint8_t> payload;
                    std::string why;
                    if (!xc_unpack(buf.data(), buf.size(), payload, why)) {
                        wo.failure(job.path, why);
                        return;
                    }
                    wo.event_packs = 1;
                    collect_scanned_twins(wo, txy_set, payload.data(), payload.size(), job.path);
                } else {
                    /* Effect file (.esd, .esp): scan for embedded models/textures AND extract its
                     * effect script pairs and pre-build non-common effect twins in the same read. */
                    collect_scanned_twins(wo, txy_set, buf.data(), buf.size(), job.path);
                    if (job.effect_idx != SIZE_MAX) {
                        EffectEntryWork &ew = effect_works[job.effect_idx];
                        ew.scanned = true;
                        if (is_nested_effect_package(job.path)) {
                            std::vector<std::pair<size_t, size_t>> sections;
                            nested_effect_parts(buf.data(), buf.size(), sections);
                            for (size_t n = 0; n < sections.size(); n++) {
                                process_effect_part(buf.data() + sections[n].first, sections[n].second,
                                                    job.path + "#" + std::to_string(n), ew);
                            }
                        } else {
                            process_effect_part(buf.data(), buf.size(), job.path, ew);
                        }
                    }
                }
            },
            [&](size_t i) -> int {
                const Pass2Job &job = pass2_jobs[i];
                WorkOutput &wo = pass2_results[i];
                progress(1, job.index, job.path);
                if (wo.read_result != Z_OK) {
                    report.error = "cannot read " + job.path;
                    out.result = wo.read_result;
                    return wo.read_result;
                }
                replay_work_output(out, wo);
                wo = WorkOutput{};
                return out.result;
            });
        if (run_res == Z_ERROR_BUSY && out.result == Z_OK) {
            report.error = "interrupted";
            out.result = Z_ERROR_BUSY;
        }
        if (out.result != Z_OK)
            return;
    }

    /* Pass 3a: Unpack motion containers (.sme) in parallel ONCE, extracting common script pairs
     * AND pre-building their effect twins from the unpacked "esp" sections without a second read
     * or second XC-LZ decompression. */
    std::vector<size_t> unscanned_effects;
    for (size_t n = 0; n < effect_files.size(); n++)
        if (!effect_works[n].scanned)
            unscanned_effects.push_back(n);
    {
        int run_res = zgc::run_ordered(
            unscanned_effects.size(), threads, options.stop_requested,
            [&](size_t k) {
                const size_t n = unscanned_effects[k];
                const EffectFile &f = effect_files[n];
                EffectEntryWork &ew = effect_works[n];
                thread_local std::vector<uint8_t> buf;
                thread_local std::vector<uint8_t> payload;
                buf.resize(static_cast<size_t>(f.size));
                ew.read_result = source.read(f.index, buf.data(), buf.size());
                if (ew.read_result != Z_OK)
                    return;
                ew.scanned = true;
                std::vector<std::pair<size_t, size_t>> sections;
                if (!f.container) {
                    if (is_nested_effect_package(f.path)) {
                        nested_effect_parts(buf.data(), buf.size(), sections);
                        for (size_t s = 0; s < sections.size(); s++) {
                            process_effect_part(buf.data() + sections[s].first, sections[s].second,
                                                f.path + "#" + std::to_string(s), ew);
                        }
                    } else {
                        process_effect_part(buf.data(), buf.size(), f.path, ew);
                    }
                    return;
                }
                std::string why;
                if (!container_effect_sections(buf.data(), buf.size(), payload, sections, why)) {
                    ew.container_failed = true;
                    ew.container_why = why;
                    return;
                }
                for (size_t s = 0; s < sections.size(); s++) {
                    process_effect_part(payload.data() + sections[s].first, sections[s].second,
                                        f.path + "|esp" + (s ? "#" + std::to_string(s) : std::string()), ew);
                }
            },
            [&](size_t k) -> int {
                const size_t n = unscanned_effects[k];
                const EffectFile &f = effect_files[n];
                const EffectEntryWork &ew = effect_works[n];
                if (ew.read_result != Z_OK) {
                    report.error = "cannot read " + f.path;
                    out.result = ew.read_result;
                    return ew.read_result;
                }
                return Z_OK;
            });
        if (run_res == Z_ERROR_BUSY && out.result == Z_OK) {
            report.error = "interrupted";
            out.result = Z_ERROR_BUSY;
        }
        if (out.result != Z_OK)
            return;
    }

    /* Merge common_pairs in exact sorted effect_files order. */
    std::vector<zgc::EffectPair> common_pairs;
    for (size_t n = 0; n < effect_files.size(); n++) {
        EffectEntryWork &ew = effect_works[n];
        if (ew.container_failed)
            out.failure(effect_files[n].path, ew.container_why);
        common_pairs.insert(common_pairs.end(), ew.common.begin(), ew.common.end());
        std::vector<zgc::EffectPair>().swap(ew.common);
    }
    std::sort(common_pairs.begin(), common_pairs.end());
    common_pairs.erase(std::unique(common_pairs.begin(), common_pairs.end()), common_pairs.end());

    /* Pass 3b: Build any remaining effect twins (the common packages using their cached raw bytes,
     * plus any entries that exceeded the cache budget) in parallel, and emit all effect twins in
     * exact sorted path order. */
    {
        int run_res = zgc::run_ordered(
            effect_files.size(), threads, options.stop_requested,
            [&](size_t n) {
                const EffectFile &f = effect_files[n];
                EffectEntryWork &ew = effect_works[n];
                if (ew.container_failed)
                    return;
                bool any_unbuilt_without_raw = false;
                for (EffectPart &part : ew.parts) {
                    if (part.built)
                        continue;
                    if (!part.raw_bytes.empty()) {
                        part.built = true;
                        part.ok = build_effect_twin(part.raw_bytes.data(), part.raw_bytes.size(), part.common_package,
                                                    common_pairs, part.twin, part.why);
                        std::vector<uint8_t>().swap(part.raw_bytes);
                    } else {
                        any_unbuilt_without_raw = true;
                    }
                }
                if (!any_unbuilt_without_raw)
                    return;
                /* Fallback when the pre-build cache cap was reached. */
                thread_local std::vector<uint8_t> buf;
                thread_local std::vector<uint8_t> payload;
                buf.resize(static_cast<size_t>(f.size));
                ew.read_result = source.read(f.index, buf.data(), buf.size());
                if (ew.read_result != Z_OK)
                    return;
                std::vector<std::pair<size_t, size_t>> sections;
                const uint8_t *base = buf.data();
                if (!f.container) {
                    if (is_nested_effect_package(f.path))
                        nested_effect_parts(buf.data(), buf.size(), sections);
                    else
                        sections.push_back({0, buf.size()});
                } else {
                    std::string why;
                    if (!container_effect_sections(buf.data(), buf.size(), payload, sections, why)) {
                        ew.container_failed = true;
                        ew.container_why = why;
                        return;
                    }
                    base = payload.data();
                }
                for (size_t s = 0; s < sections.size() && s < ew.parts.size(); s++) {
                    EffectPart &part = ew.parts[s];
                    if (part.built)
                        continue;
                    part.built = true;
                    part.ok = build_effect_twin(base + sections[s].first, sections[s].second, part.common_package,
                                                common_pairs, part.twin, part.why);
                }
            },
            [&](size_t n) -> int {
                const EffectFile &f = effect_files[n];
                EffectEntryWork &ew = effect_works[n];
                progress(2, n * entry_count / std::max<size_t>(effect_files.size(), 1), f.path);
                if (ew.read_result != Z_OK) {
                    report.error = "cannot read " + f.path;
                    out.result = ew.read_result;
                    return ew.read_result;
                }
                if (ew.container_failed) {
                    out.failure(f.path, ew.container_why);
                    ew = EffectEntryWork{};
                    return out.result;
                }
                for (const EffectPart &part : ew.parts) {
                    if (out.result != Z_OK)
                        break;
                    if (f.container)
                        report.effect_sections++;
                    else
                        report.effect_files++;
                    if (part.empty) {
                        report.effect_empty++;
                        continue;
                    }
                    if (!part.ok) {
                        out.failure(part.where, part.why);
                        continue;
                    }
                    const zgc::EffectTwinReport &r = part.twin.report;
                    report.effect_images += r.images;
                    report.effect_palettes += r.palettes;
                    report.effect_images_from_scripts += r.images_from_scripts;
                    report.effect_images_from_names += r.images_from_names;
                    report.effect_images_guessed += r.images_guessed;
                    report.effect_pairs_refused += r.pairs_refused;
                    report.effect_unreachable += r.unreachable;
                    for (const std::string &failure : r.failed) {
                        report.effect_images_failed++;
                        report.notes.push_back(part.where + ": image " + failure);
                    }
                    if (part.twin.twin.empty())
                        continue;
                    if (out.twin(part.twin.key, part.twin.twin)) {
                        report.effect_twins++;
                        report.effect_pictures += r.pictures;
                        report.effect_bytes += part.twin.twin.size();
                    }
                    /* By path, for the study tools, and by lookup key, for the run time. */
                    out.path(part.where, part.twin.key);
                    out.path(part.twin.lookup, part.twin.key);
                }
                ew = EffectEntryWork{};
                return out.result;
            });
        if (run_res == Z_ERROR_BUSY && out.result == Z_OK) {
            report.error = "interrupted";
            out.result = Z_ERROR_BUSY;
        }
    }
}

/* Writes a render pack of the given kind of identity at pack_path from source. */
int write_render_pack(const zgc::TwinSource &source, const std::string &pack_path, const uint8_t identity[16],
                      uint32_t path_tag, const std::function<std::string(uint64_t, uint64_t)> &manifest,
                      const ConvertOptions &options, RenderPackReport &report) {
    report.pack_path = pack_path;
    ZpkWriter *writer = zpk_writer_create(pack_path.c_str(), ZPK_KIND_RENDER, identity, options.compression_level);
    if (!writer) {
        report.error = "cannot write " + pack_path;
        return Z_ERROR_IO;
    }
    TwinWriter out{writer, report, {}, path_tag};
    pack_twins(source, out, options);
    int result = out.result;
    if (result != Z_OK) {
        zpk_writer_abort(writer);
        return result;
    }
    const uint64_t mark_count = path_tag != 0 ? 1 : 0;
    const std::string text = manifest(report.twins_written, report.twins_written + report.paths_written + mark_count);
    result = zpk_writer_add(writer, ".manifest", text.data(), text.size(), 0, 0);
    if (result != Z_OK) {
        zpk_writer_abort(writer);
        report.error = "cannot write the manifest of " + pack_path;
        return result;
    }
    /* The mark of a disc's render pack (".twins1" or ".twins2", with the disc's tag): the game
     * counts a disc as converted when its pack and this pack are both mounted (x3_files.c). */
    if (path_tag != 0) {
        const std::string mark = std::string(".twins") + static_cast<char>('0' + path_tag);
        result = zpk_writer_add(writer, mark.c_str(), "", 0, path_tag, 0);
        if (result != Z_OK) {
            zpk_writer_abort(writer);
            report.error = "cannot write the mark of " + pack_path;
            return result;
        }
    }
    result = zpk_writer_finish(writer);
    if (result != Z_OK)
        report.error = "cannot finish " + pack_path;
    return result;
}

/* The group of a disc pack: the number of its mark ".disc1" or ".disc2", 0 when it has none. */
int disc_pack_group(const ZpkPack *pack) {
    for (int group = 1; group <= 2; group++) {
        const std::string mark = std::string(".disc") + static_cast<char>('0' + group);
        if (zpk_find(pack, mark.c_str(), static_cast<uint32_t>(group)) >= 0 || zpk_find(pack, mark.c_str(), 0) >= 0)
            return group;
    }
    return 0;
}

/* True when the pack at path is a render pack of this identity. */
bool render_pack_is(const std::string &path, const uint8_t expected[16]) {
    int error = 0;
    ZpkPack *pack = zpk_open(path.c_str(), &error);
    if (!pack)
        return false;
    uint8_t have[16];
    zpk_identity(pack, have);
    const bool current = zpk_kind(pack) == ZPK_KIND_RENDER && std::memcmp(have, expected, 16) == 0;
    zpk_close(pack);
    return current;
}

} // namespace

void render_pack_identity(const uint8_t main_identity[16], uint8_t out[16]) {
    /* The identity names what the pack was built from and by which formats, not what it holds. */
    identity_of(render_manifest_text(main_identity, 0, 0), out);
}

void disc_render_pack_identity(int group, const uint8_t disc_identity[16], uint8_t out[16]) {
    identity_of(disc_render_manifest_text(group, disc_identity, 0, 0), out);
}

const char *disc_render_pack_name(int group) {
    return group == 1 ? "render1.zpk" : "render2.zpk";
}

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
    uint8_t main_identity[16], identity[16];
    zpk_identity(main_pack, main_identity);
    render_pack_identity(main_identity, identity);
    const TaggedPackSource source(main_pack, 0);
    const char *const font_lang =
        source.find("mnu\\us\\font0.bin") < 0 && source.find("mnu\\us\\font1.bin") < 0 &&
                (source.find("mnu\\jp\\font0.bin") >= 0 || source.find("mnu\\jp\\font1.bin") >= 0)
            ? "jp"
            : "us";
    for (int f = 0; f < 2; f++) {
        const std::string path = std::string("mnu\\") + font_lang + "\\font" + std::to_string(f) + ".bin";
        if (source.find(path) < 0)
            report.sources_missing++;
    }
    int result = write_render_pack(
        source, options.output_dir + "/render.zpk", identity, 0,
        [&](uint64_t twins, uint64_t entries) { return render_manifest_text(main_identity, twins, entries); }, options,
        report);
    zpk_close(main_pack);
    return result;
}

int build_disc_render_pack(const std::string &disc_pack_path, const ConvertOptions &options,
                           RenderPackReport &report) {
    int open_error = 0;
    ZpkPack *disc_pack = zpk_open(disc_pack_path.c_str(), &open_error);
    if (!disc_pack) {
        report.error = "cannot open " + disc_pack_path;
        return open_error ? open_error : Z_ERROR_IO;
    }
    const int group = disc_pack_group(disc_pack);
    if (zpk_kind(disc_pack) != ZPK_KIND_MAIN || group == 0) {
        zpk_close(disc_pack);
        report.error = disc_pack_path + " is not the pack of a disc";
        return Z_ERROR_FORMAT;
    }
    uint8_t disc_identity[16], identity[16];
    zpk_identity(disc_pack, disc_identity);
    disc_render_pack_identity(group, disc_identity, identity);
    int result = write_render_pack(
        TaggedPackSource(disc_pack, static_cast<uint32_t>(group)),
        options.output_dir + "/" + disc_render_pack_name(group), identity, static_cast<uint32_t>(group),
        [&](uint64_t twins, uint64_t entries) { return disc_render_manifest_text(group, disc_identity, twins, entries); },
        options, report);
    zpk_close(disc_pack);
    return result;
}

namespace {

bool is_effect_entry(const std::string &path) {
    return has_suffix(path, ".esd") || has_suffix(path, ".esp") || has_suffix(path, ".sme");
}

/* The texture file that the loose model file of the same name asks levels of, and back. */
std::string partner_of(const std::string &path) {
    if (has_suffix(path, ".pxy") || has_suffix(path, ".txy")) {
        std::string other = path;
        const bool model = has_suffix(path, ".pxy");
        const bool upper = path[path.size() - 3] >= 'A' && path[path.size() - 3] <= 'Z';
        other.replace(other.size() - 4, 4, model ? (upper ? ".TXY" : ".txy") : (upper ? ".PXY" : ".pxy"));
        return other;
    }
    return std::string();
}

/* The files of a mod's twin build: those of view (the game's files with the mods) whose twins
 * depend on a changed path. */
class ChangedTwinSource : public zgc::TwinSource {
  public:
    ChangedTwinSource(const zgc::TwinSource &view, const std::set<std::string> &changed) : view_(view) {
        bool effects = false;
        std::set<std::string> wanted;
        for (const std::string &path : changed) {
            if (!feeds_twins(path))
                continue;
            wanted.insert(path);
            const std::string partner = partner_of(path);
            if (!partner.empty())
                wanted.insert(partner);
            effects = effects || is_effect_entry(path);
        }
        for (uint64_t i = 0, n = view.count(); i < n; i++) {
            std::string path;
            uint64_t size = 0;
            if (!view.info(i, path, size))
                continue;
            if (wanted.count(path) || (effects && is_effect_entry(path))) {
                index_[path] = entries_.size();
                entries_.push_back(i);
            }
        }
    }
    uint64_t count() const override { return entries_.size(); }
    bool info(uint64_t index, std::string &path, uint64_t &size) const override {
        return index < entries_.size() && view_.info(entries_[index], path, size);
    }
    int read(uint64_t index, void *out, size_t size) const override {
        return index < entries_.size() ? view_.read(entries_[index], out, size) : Z_ERROR_NOT_FOUND;
    }
    int64_t find(const std::string &path) const override {
        auto found = index_.find(path);
        return found == index_.end() ? -1 : static_cast<int64_t>(found->second);
    }
    bool read_below(const std::string &key, std::vector<uint8_t> &data) const override {
        return view_.read_below(key, data);
    }
    bool has_below(const std::string &key) const override { return view_.has_below(key); }

  private:
    const zgc::TwinSource &view_;
    std::vector<uint64_t> entries_;
    std::map<std::string, uint64_t> index_;
};

} // namespace

bool feeds_twins(const std::string &path) {
    for (const char *font : kFontPaths)
        if (lower_text(path) == font)
            return true;
    for (const char *suffix : {".xtx", ".txy", ".pxy", ".chr", ".wpn", ".map", ".bin", ".chp", ".xep", ".esd", ".esp",
                               ".sme"})
        if (has_suffix(path, suffix))
            return true;
    return false;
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
    const zgc::ViewTwinSource view(files, main_pack, changed_set);
    TwinWriter out{writer, report, {}, 0};
    pack_twins(ChangedTwinSource(view, changed_set), out, options);
    zpk_close(main_pack);
    return out.result;
}

bool render_packs_current(const std::string &folder, std::vector<int> *stale) {
    bool current = true;
    for (int group = 0; group <= 2; group++) {
        int error = 0;
        ZpkPack *pack = zpk_open((folder + "/" + pack_name(group)).c_str(), &error);
        if (!pack) {
            /* No common pack: nothing is current. A disc that is not converted needs no twins. */
            if (group == 0)
                return false;
            continue;
        }
        uint8_t identity[16], expected[16];
        zpk_identity(pack, identity);
        zpk_close(pack);
        if (group == 0)
            render_pack_identity(identity, expected);
        else
            disc_render_pack_identity(group, identity, expected);
        const std::string render = folder + "/" + (group == 0 ? std::string("render.zpk") : disc_render_pack_name(group));
        if (!render_pack_is(render, expected)) {
            current = false;
            if (stale)
                stale->push_back(group);
        }
    }
    return current;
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
    job->pack_count = 0;
    /* One render pack per pack of the game: render.zpk from the common pack, render1.zpk and
     * render2.zpk from the packs of the discs that are converted (the twins of their event packs).
     * Only the render packs that are not current are built, so a disc converted alone needs only
     * its own. */
    std::vector<int> stale;
    render_packs_current(job->folder, &stale);
    if (stale.empty())
        stale.push_back(0);
    int result = Z_OK;
    for (int group : stale) {
        RenderPackReport report;
        const std::string pack = std::string(job->folder) + "/" + pack_name(group);
        result = group == 0 ? build_render_pack(pack, options, report) : build_disc_render_pack(pack, options, report);
        for (const std::string &note : report.notes)
            zlog_write(zlog_channel("convert"), ZLOG_DEBUG, "no twin: %s", note.c_str());
        if (result != Z_OK) {
            copy_text(job->error, sizeof(job->error), report.error);
            return result;
        }
        copy_text(job->packs[job->pack_count++], sizeof(job->packs[0]), report.pack_path);
    }
    return result;
}

bool game_render_pack_current(const char *folder) {
    return render_packs_current(folder, nullptr);
}

int game_data_identity(const char *folder, ZGameDataIdentity *out) {
    *out = ZGameDataIdentity{};
    const std::string common = zgc::pack_manifest(std::string(folder) + "/" + pack_name(0));
    if (common.empty())
        return Z_ERROR_NOT_FOUND;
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
    out->supported = program_played(program.c_str());
    return Z_OK;
}

} // namespace

} // namespace x3

extern "C" const ZGameConverter x3_game_converter = {
    x3::game_identify,      x3::game_convert_disc, x3::game_build_render_pack, x3::game_render_pack_current,
    x3::game_data_identity, x3::game_bytes_done,
};
