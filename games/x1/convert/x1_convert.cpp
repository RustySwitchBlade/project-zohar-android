#include "x1_convert.h"

#include "x1_archive.h"
#include "engine/zgc_arx.h"
#include "engine/zgc_parallel.h"
#include "engine/zgc_twin_source.h"
#include "x1_font_twin.h"
#include "x1_lex.h"
#include "x1_model_twin.h"
#include "x1_texture_twin.h"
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
#include <thread>
#include <utility>
#include <vector>

namespace x1 {

namespace {

/* The releases of the game. Sources:
 *   SLUS-20469  the North American disc, whose program the module's code follows.
 *   SLPS-29002  the Japanese release: the North American program still names it in its hard disk
 *               install (the partition hdd0:PP.SLPS-29002.XENOSAGA1.DISC1 and the copy of the
 *               boot description in its icon file, BOOT2 = cdrom0:\SLPS_290.02;1).
 *   SLPS-29005  Episode I Reloaded, the later Japanese release: Episode II's program looks for its
 *               saves in the card folder BISLPS-29005Xeno.
 *   SLPS-29001  the Japanese limited edition, and SLPS-73901, the Japanese budget reissue
 *               ("PlayStation 2 the Best"): from the public disc and serial databases only. Whether
 *               the limited edition's disc boots a program of its own code is not established.
 *   SCPS-55901  an Asian release listed by one public database alone: uncertain. */
const zgc::Release kReleases[] = {
    {"SLUS_204.69", "SLUS-20469", "SLUS-20469", "North America", 0},
    {"SLPS_290.02", "SLPS-29002", "SLPS-29002", "Japan", 0},
    {"SLPS_290.05", "SLPS-29005", "SLPS-29005", "Japan (Reloaded)", 0},
    {"SLPS_290.01", "SLPS-29001", "SLPS-29001", "Japan (limited edition)", 0},
    {"SLPS_739.01", "SLPS-73901", "SLPS-73901", "Japan (reissue)", 0},
    {"SCPS_559.01", "SCPS-55901", "SCPS-55901", "Asia", 0},
};

/* The catalog of known variants (Variant in x1_convert.h). */
const Variant kVariants[] = {
    {"SLUS-20469",
     "SLUS_204.69",
     "4cf904daa5b64946deb1cd13345ea0b6",
     {"8e4010aeac8a8367809f074963556b8f", "d98fa71defef55fb096cc5976d2206a7", "bb83649616dc7437140a2d116b6b5862"},
     {8573, 349, 266}},
    /* The North American disc with the Japanese voices, a fan release: the same program and paths,
     * other voice, sound and movie files. */
    {"Undub v1.0b",
     "SLUS_204.69",
     "4cf904daa5b64946deb1cd13345ea0b6",
     {"1a15a838df1832374b693b09cab21415", "bf386219461ebb0a78ca0923789e88e8", "e6a6da9c6ac408f0c0dec9e191f0ccc4"},
     {8573, 349, 266}},
    /* The Japanese disc. */
    {"SLPS-29002",
     "SLPS_290.02",
     "f17412b84faa64b8b6c8b230fe2858a4",
     {"f4a81d0f7450ea2de09c2b070d9db5d9", "758f9e0e1bb00c7f4e2876106e53e657", "1b71807babc7c2bf30d37c2a9ab6d279"},
     {8573, 349, 266}},
};

/* The files the module's code reads on its way to the title screen, which it cannot start
 * without: the font, the field's window set, the sound driver's system sounds, the second logo
 * movie and the title. Checked for the program the code follows; another program reads files of
 * its own. The first logo movie is left out because its name may not appear in a program
 * (ov02/logo.c spells it at run time). */
const char *const kNeededFiles[] = {
    "data\\font1.tex",
    "data\\endou\\cfwin.xtx",
    "data\\sound\\sed\\REGIST.SWD",
    "data\\sound\\sed\\REGIST.SED",
    "data\\sound\\sed\\REGIST2.SWD",
    "data\\logo_msi.ipu",
    "data\\yajima\\title_obj.xtx",
    "data\\title.jpg",
};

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

std::string manifest_text(const DiscIdentity &id, uint64_t entry_count) {
    std::string text;
    text += "format = \"zohar main pack\"\n";
    text += "game = \"x1\"\n";
    text += "converter_version = " + std::to_string(kConverterVersion) + "\n";
    text += "container_version = " + std::to_string(ZPK_CONTAINER_VERSION) + "\n";
    text += "data_set = \"" + (id.variant.empty() ? std::string("unknown") : id.variant) + "\"\n";
    text += "program = \"" + std::string(id.release ? id.release->program : "") + "\"\n";
    text += "boot_file = \"" + id.boot_file + "\"\n";
    text += "boot_hash = \"" + hash_text(id.boot_hash) + "\"\n";
    for (int g = 0; g < 3; g++) {
        text += "directory_hash_" + std::to_string(g) + " = \"" + hash_text(id.directory_hash[g]) + "\"\n";
        text += "file_count_" + std::to_string(g) + " = " + std::to_string(id.file_count[g]) + "\n";
    }
    text += "entry_count = " + std::to_string(entry_count) + "\n";
    return text;
}

bool same_path(const std::string &a, const char *b) {
    if (a.size() != std::strlen(b))
        return false;
    for (size_t i = 0; i < a.size(); i++)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

/* Battle weapon packs whose packed model differs from every standalone file in data\weapon\pc
 * and therefore need twins of their own members (#0 model, #1 texture set). */
bool is_packed_weapon_twin_file(const std::string &path) {
    return same_path(path, "data\\yamamoto\\wpn\\mmo_rd15.bin");
}

} // namespace

const char kProgram[] = "SLUS-20469";
const char *const kPlayedPrograms[] = {kProgram, "SLPS-29002"};
const size_t kPlayedProgramCount = sizeof(kPlayedPrograms) / sizeof(kPlayedPrograms[0]);

bool program_played(const std::string &program) {
    for (size_t i = 0; i < kPlayedProgramCount; i++)
        if (program == kPlayedPrograms[i])
            return true;
    return false;
}

std::string hash_text(const uint8_t hash[16]) {
    char text[33];
    for (int i = 0; i < 16; i++)
        std::snprintf(text + i * 2, 3, "%02x", hash[i]);
    return text;
}

static const zgc::Release *find_release(const char *boot_file) {
    return zgc::find_release(kReleases, sizeof(kReleases) / sizeof(kReleases[0]), boot_file);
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
    /* The structure: the three archive groups open and parse, and the files the code needs are in
     * them. */
    bool groups_read = true;
    std::vector<bool> found(sizeof(kNeededFiles) / sizeof(kNeededFiles[0]), false);
    for (int g = 0; g < 3; g++) {
        ArchiveGroup group;
        result = group.open(disc, g);
        if (result == Z_ERROR_BUSY) /* stopped (ZdWatch) */
            return result;
        if (result != Z_OK) {
            out.missing += "archive group " + std::to_string(g) + "0 cannot be read (" +
                           (result == Z_ERROR_NOT_FOUND ? std::string("not on the disc")
                                                        : "damaged, error " + std::to_string(result)) +
                           ")\n";
            groups_read = false;
            continue;
        }
        group.directory_hash(out.directory_hash[g]);
        out.file_count[g] = group.files().size();
        for (const ArchiveFile &f : group.files())
            for (size_t n = 0; n < found.size(); n++)
                if (!found[n] && same_path(f.path, kNeededFiles[n]))
                    found[n] = true;
    }
    if (groups_read && out.supported) {
        for (size_t n = 0; n < found.size(); n++)
            if (!found[n])
                out.missing += std::string("the file ") + kNeededFiles[n] + " is missing\n";
    }
    out.complete = out.missing.empty();
    /* The catalog names the data; data it does not name stay convertible. */
    for (size_t i = 0; i < count; i++) {
        const Variant &variant = catalog[i];
        if (out.boot_file != variant.boot_file)
            continue;
        std::string difference;
        if (hash_text(out.boot_hash) != variant.boot_hash)
            difference += "boot program hash " + hash_text(out.boot_hash) + " (" + variant.boot_hash + ")\n";
        for (int g = 0; g < 3; g++) {
            if (hash_text(out.directory_hash[g]) != variant.directory_hash[g])
                difference += "archive directory " + std::to_string(g) + " hash " + hash_text(out.directory_hash[g]) +
                              " (" + variant.directory_hash[g] + ")\n";
        }
        if (difference.empty()) {
            out.variant = variant.name;
            out.difference.clear();
            return Z_OK;
        }
        out.difference += "against " + std::string(variant.name) + ":\n" + difference;
    }
    if (out.difference.empty())
        out.difference = "the catalog holds no variant of " + out.boot_file + "\n";
    return Z_OK;
}

int convert_main_pack(ZdDisc *disc, const ConvertOptions &options, ConvertReport &report) {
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
    ArchiveGroup groups[3];
    uint64_t total_files = 0, total_bytes = 0;
    for (int g = 0; g < 3; g++) {
        result = groups[g].open(disc, g);
        if (result != Z_OK)
            return result;
        total_files += groups[g].files().size();
        for (const ArchiveFile &f : groups[g].files())
            total_bytes += f.stored_size;
    }

    std::string identity_text = manifest_text(id, 0);
    XXH128_canonical_t identity;
    XXH128_canonicalFromHash(&identity, XXH3_128bits(identity_text.data(), identity_text.size()));
    report.pack_path = options.output_dir + "/main.zpk";
    ZpkWriter *writer = zpk_writer_open_resumable_from(report.pack_path.c_str(), ZPK_KIND_MAIN, identity.digest,
                                                       zd_image_mark(disc), options.compression_level);
    if (!writer) {
        report.error = "cannot write " + report.pack_path;
        return Z_ERROR_IO;
    }

    std::vector<uint8_t> stored, expanded;
    uint64_t files_done = 0, bytes_done = 0;
    for (int g = 0; g < 3; g++) {
        for (const ArchiveFile *file : groups[g].files_by_position()) {
            const ArchiveFile &f = *file;
            files_done++;
            bytes_done += f.stored_size;
            if (zpk_writer_has(writer, f.path.c_str(), 0)) {
                report.files_resumed++;
                continue;
            }
            if ((options.stop_requested && options.stop_requested()) ||
                (options.stop_after_files && report.files_written >= options.stop_after_files)) {
                /* Leave the part file and its journal for the next run. The writer is closed without
                 * finishing, as an interrupted process would leave it. */
                zpk_writer_suspend(writer);
                report.error = "interrupted";
                return Z_ERROR_BUSY;
            }
            if (options.progress)
                options.progress({"convert", f.path.c_str(), files_done, total_files, bytes_done, total_bytes});

            /* Movies are stored as they are. Everything else is offered to the compressor. */
            bool movie = ends_with(f.path, ".pss") || ends_with(f.path, ".ipu");
            uint32_t flags = movie ? ZPK_ENTRY_RAW : 0;
            if (f.packed) {
                stored.resize(f.stored_size);
                result = groups[g].read(f, 0, stored.data(), stored.size());
                size_t past_end = 0;
                if (result == Z_OK && (!zgc::arx_expand(stored.data(), stored.size(), expanded, &past_end) ||
                                       expanded.size() != f.unpacked_size)) {
                    report.error = "packed file does not expand to its directory size: " + f.path;
                    result = Z_ERROR_CORRUPT;
                }
                if (result == Z_OK && past_end)
                    report.notes.push_back(f.path + ": the packed data end " + std::to_string(past_end * 4) +
                                           " bytes early, expanded with zeros past the end");
                if (result == Z_OK)
                    result = zpk_writer_add(writer, f.path.c_str(), expanded.data(), expanded.size(), 0, flags);
                report.files_expanded++;
                report.bytes_out += expanded.size();
            } else {
                /* Large files go through in pieces. */
                result = zpk_writer_begin(writer, f.path.c_str(), 0, flags);
                stored.resize(std::min<size_t>(f.stored_size, 4u << 20));
                for (uint64_t at = 0; result == Z_OK && at < f.stored_size;) {
                    size_t n = static_cast<size_t>(std::min<uint64_t>(stored.size(), f.stored_size - at));
                    result = groups[g].read(f, at, stored.data(), n);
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
    }
    std::string manifest = manifest_text(id, total_files);
    if (!zpk_writer_has(writer, ".manifest", 0)) {
        result = zpk_writer_add(writer, ".manifest", manifest.data(), manifest.size(), 0, 0);
        if (result != Z_OK) {
            if (report.error.empty())
                report.error = "cannot write manifest to " + report.pack_path;
            zpk_writer_suspend(writer);
            return result;
        }
    }
    result = zgc::check_whole_disc(disc, report.error);
    if (result != Z_OK) {
        zgc::leave_disc_pack(writer, result);
        return result;
    }
    return zgc::finish_disc_pack(writer, report.pack_path, report.error);
}

std::string twin_entry_name(const uint8_t key[16]) {
    return hash_text(key);
}

namespace {

/* The files that get a font twin. */
const char *const kFontPaths[] = {"data\\font0.tex", "data\\font1.tex"};

/* No texture set of the game comes near this size. */
const uint64_t kTextureSetSizeLimit = 64u << 20;

std::string render_manifest_text(const uint8_t main_identity[16], uint64_t twin_count, uint64_t entry_count) {
    std::string text;
    text += "format = \"zohar render pack\"\n";
    text += "game = \"x1\"\n";
    text += "converter_version = " + std::to_string(kConverterVersion) + "\n";
    text += "container_version = " + std::to_string(ZPK_CONTAINER_VERSION) + "\n";
    text += "font_twin_version = " + std::to_string(kFontTwinVersion) + "\n";
    text += "texture_twin_version = " + std::to_string(kTextureTwinVersion) + "\n";
    text += "model_twin_version = " + std::to_string(kModelTwinVersion) + "\n";
    text += "render_pack_version = " + std::to_string(kRenderPackVersion) + "\n";
    text += "main_pack_identity = \"" + hash_text(main_identity) + "\"\n";
    text += "twin_count = " + std::to_string(twin_count) + "\n";
    text += "entry_count = " + std::to_string(entry_count) + "\n";
    return text;
}

/* No model file of the game comes near this size. */
const uint64_t kModelSizeLimit = 64u << 20;

std::string lower_text(std::string text) {
    for (char &c : text)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return text;
}

using Source = zgc::TwinSource;
using PackSource = zgc::PackTwinSource;
using ViewSource = zgc::ViewTwinSource;
using Scope = zgc::TwinScope;

bool read_entry(const Source &source, uint64_t index, uint64_t limit, std::vector<uint8_t> &data, std::string &error) {
    std::string path;
    uint64_t size = 0;
    if (!source.info(index, path, size) || size > limit) {
        error = "too large";
        return false;
    }
    data.resize(static_cast<size_t>(size));
    if (source.read(index, data.data(), data.size()) != Z_OK) {
        error = "cannot be read from the main pack";
        return false;
    }
    return true;
}

/* No battle stage file comes near this size. */
const uint64_t kStageSizeLimit = 64u << 20;

/* No effect file comes near this size. */
const uint64_t kEffectSizeLimit = 16u << 20;

/* CARDGRAP.BIN, the largest card set chain, is 7 MB. */
const uint64_t kCardChainSizeLimit = 16u << 20;

/* souko.rbg, the largest background container of the shooting game, is 1.9 MB. */
const uint64_t kLinkSizeLimit = 16u << 20;

/* A member at or above this value is the chunk of an effect file whose header starts at
 * that offset. The file header takes the first 64 bytes, so no chunk starts below. */
const int kEffectChunkMemberFirst = static_cast<int>(kEffectChunkHeader);

/* Reads an entry, with member 0 to 2 that member of a battle stage file, with a larger
 * member the data of the effect file chunk whose header is at that offset. */
bool read_part(const Source &source, uint64_t index, int member, uint64_t limit, std::vector<uint8_t> &data,
               std::string &error) {
    if (member >= kCardChainMemberFirst) {
        size_t offset = 0, length = 0;
        if (!read_entry(source, index, kCardChainSizeLimit, data, error))
            return false;
        if (!card_chain_member_span(data.data(), data.size(), member - kCardChainMemberFirst, offset, length) ||
            length > limit) {
            error = "the set lies outside the chain of the card file";
            return false;
        }
        data.erase(data.begin() + static_cast<std::ptrdiff_t>(offset + length), data.end());
        data.erase(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(offset));
        return true;
    }
    if (member >= kLinkMemberFirst) {
        std::vector<LinkEntry> entries;
        if (!read_entry(source, index, kLinkSizeLimit, data, error))
            return false;
        const size_t k = static_cast<size_t>(member - kLinkMemberFirst);
        if (!link_entries(data.data(), data.size(), entries) || k >= entries.size() || entries[k].length > limit) {
            error = "the entry lies outside the background container";
            return false;
        }
        size_t offset = entries[k].offset, length = entries[k].length;
        /* A texture set is cut back to the size its header states: the container pads every
         * entry with zeros to 0x800 bytes. */
        if (length >= 16 && std::memcmp(data.data() + offset, "XTX", 4) == 0) {
            uint32_t stated = 0;
            std::memcpy(&stated, data.data() + offset + 4, 4);
            if (stated >= 16 && stated <= length)
                length = stated;
        }
        data.erase(data.begin() + static_cast<std::ptrdiff_t>(offset + length), data.end());
        data.erase(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(offset));
        return true;
    }
    const bool chunk = member >= kEffectChunkMemberFirst;
    if (!read_entry(source, index, member < 0 ? limit : chunk ? kEffectSizeLimit : kStageSizeLimit, data, error))
        return false;
    if (member < 0)
        return true;
    if (chunk) {
        const size_t at = static_cast<size_t>(member);
        uint32_t byte_size = 0;
        if (at > data.size() || data.size() - at < kEffectChunkHeader) {
            error = "the chunk lies outside the effect file";
            return false;
        }
        std::memcpy(&byte_size, data.data() + at, 4);
        if (byte_size < kEffectChunkHeader || byte_size > data.size() - at || byte_size - kEffectChunkHeader > limit) {
            error = "the chunk lies outside the effect file";
            return false;
        }
        /* The data size of the header when it lies inside the chunk: the rest pads the
         * chunk to 64 bytes. */
        uint32_t storage_size = 0;
        std::memcpy(&storage_size, data.data() + at + 4, 4);
        size_t end = at + byte_size;
        if (storage_size != 0 && storage_size <= byte_size - kEffectChunkHeader)
            end = at + kEffectChunkHeader + storage_size;
        data.erase(data.begin() + static_cast<std::ptrdiff_t>(end), data.end());
        data.erase(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(at + kEffectChunkHeader));
        return true;
    }
    size_t offset = 0, length = 0;
    if (!stage_member_span(data.data(), data.size(), member, offset, length) || length > limit) {
        error = "the header of the stage file does not describe its members";
        return false;
    }
    data.erase(data.begin() + static_cast<std::ptrdiff_t>(offset + length), data.end());
    data.erase(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(offset));
    return true;
}

/* Adds an entry in pieces, so that the writer compresses and writes while it goes. */
int add_entry(ZpkWriter *writer, const std::string &name, const uint8_t *data, size_t size) {
    const size_t kPiece = 4u << 20;
    int result = zpk_writer_begin(writer, name.c_str(), 0, 0);
    for (size_t at = 0; at < size && result == Z_OK; at += kPiece)
        result = zpk_writer_append(writer, data + at, std::min(kPiece, size - at));
    if (result == Z_OK)
        result = zpk_writer_end(writer);
    return result;
}

using zgc::run_ordered;

std::string key_text(const uint8_t key[16]) {
    return std::string(reinterpret_cast<const char *>(key), 16);
}

/* A model file of the main pack, as the first pass saw it. */
struct ModelFile {
    std::string path;
    uint64_t index = 0, size = 0;
    int member = -1; /* the member of a stage file, or -1 for a model file */
    bool ok = false;
    std::string error;
    uint8_t key[16] = {};
    std::vector<TextureWindow> windows; /* of all materials */
    bool has_embedded = false;          /* the header names an embedded set */
    bool embedded_images = false;       /* and the set has images */
    uint8_t embedded_key[16] = {};
    ModelSetPairing pairing;
    int set_unit = -1;
    std::string source;    /* the file it is read from: the container of a member */
    bool affected = false; /* read from a changed file, or paired by a changed effect script */
};

/* A texture set twin to build: one per content key. */
struct SetUnit {
    uint8_t key[16] = {};
    uint64_t index = 0; /* the entry of the set file, or of the model file that embeds it */
    uint64_t size = 0;
    int member = -1; /* of a stage file, as ModelFile::member */
    bool embedded = false;
    std::vector<std::string> names;   /* the paths that get a twin: entry */
    std::vector<std::string> sources; /* the files they are read from */
    std::vector<TextureWindow> candidates;
    /* For a build of changed files: the twin is built (affected), or only its images are needed
     * for the model twins that are built. */
    bool affected = false, needed = false;
    /* The result of the second pass. */
    bool ok = false;
    std::string error;
    uint32_t rule = 0; /* kTextureImage flag of its windows */
    std::vector<TextureWindow> images;
    /* The 32-bit windows the set covers only with the buffer width of its upload: the window as
     * a model states it, and the window of its image (x1_convert.h). */
    std::vector<std::pair<TextureWindow, TextureWindow>> sheet_width;
    std::vector<uint8_t> twin;
};

/* A model twin to build: one per content key. */
struct ModelUnit {
    std::vector<size_t> files; /* into the model file list, in path order */
    struct Binding {
        int set_unit;
        uint32_t pairing;
        size_t file; /* the first file with this pairing */
    };
    std::vector<Binding> bindings;
    /* The result of the third pass. */
    bool ok = false;
    std::string error;
    std::vector<uint8_t> twin;
    bool affected = false; /* built in a build of changed files */
    uint64_t materials = 0, windows = 0, resolved = 0, sheet_width = 0;
    std::vector<UncoveredWindow> uncovered;
    std::vector<std::string> face_sets_dropped;
};

std::string window_text(const TextureWindow &w) {
    const char *format = w.pixel_format == kPixelFormatT8   ? "8-bit"
                         : w.pixel_format == kPixelFormatT4 ? "4-bit"
                                                            : "32-bit";
    char text[160];
    std::snprintf(text, sizeof(text), "%s, base block %u, buffer width %u, %u x %u at (%u, %u)", format, w.base_block,
                  w.buffer_width, w.width, w.height, w.x, w.y);
    std::string out = text;
    if (w.palette_block != kTextureTwinNoPalette)
        out += ", palette block " + std::to_string(w.palette_block);
    return out;
}

/* The texture set twins of every set and the model twins of every model of the pack, or of
 * those that a changed file feeds. A set twin is built when one of its files changed or a model
 * paired with it is affected (its windows are the set's candidates), a model twin when one of
 * its files changed or a set it is bound to is built. */
int add_texture_and_model_twins(const Source &source, const Scope &scope, ZpkWriter *writer,
                                const ConvertOptions &options, RenderPackReport &report,
                                std::map<std::string, bool> &written,
                                std::map<std::string, std::vector<TextureWindow>> &built_images) {
    unsigned threads = zgc::worker_threads(options.threads);

    /* The files, in the order of their paths. */
    std::vector<ModelFile> models;
    struct SetFile {
        std::string path;
        uint64_t index = 0, size = 0;
        bool ok = false;
        uint8_t key[16] = {};
        int member = -1;
        std::string source;
    };
    std::vector<SetFile> set_files;
    struct EffectFile {
        std::string path;
        uint64_t index = 0, size = 0;
    };
    std::vector<EffectFile> effect_files;
    std::map<std::string, std::string> link_pairs; /* background model member to its set member */
    uint64_t model_bytes = 0;
    for (uint64_t index = 0, count = source.count(); index < count; index++) {
        std::string path;
        uint64_t size = 0;
        if (!source.info(index, path, size))
            continue;
        if (ends_with(path, ".lex")) {
            ModelFile file;
            file.path = path;
            file.index = index;
            file.size = size;
            file.source = path;
            model_bytes += size;
            models.push_back(std::move(file));
        } else if (ends_with(path, ".xtx")) {
            set_files.push_back({path, index, size, false, {}, -1, path});
        } else if (is_stage_file(path)) {
            /* The model and the texture set of a battle stage, by their places in the file. */
            ModelFile file;
            file.path = stage_member_path(path, kStageModel);
            file.index = index;
            file.size = size;
            file.member = kStageModel;
            file.source = path;
            model_bytes += size;
            models.push_back(std::move(file));
            set_files.push_back(
                {stage_member_path(path, kStageTextures), index, size, false, {}, kStageTextures, path});
            report.stage_files++;
        } else if (is_packed_weapon_twin_file(path)) {
            /* A battle weapon pack whose packed model has no matching standalone .lex in
             * data\weapon\pc\; uses the same 3-part yamamoto pack header as a battle stage. */
            ModelFile file;
            file.path = stage_member_path(path, kStageModel);
            file.index = index;
            file.size = size;
            file.member = kStageModel;
            file.source = path;
            model_bytes += size;
            models.push_back(std::move(file));
            set_files.push_back(
                {stage_member_path(path, kStageTextures), index, size, false, {}, kStageTextures, path});
        } else if (ends_with(path, ".esd") || ends_with(path, ".esp")) {
            effect_files.push_back({path, index, size});
        } else if (is_card_chain_file(path)) {
            /* The sets of a card set chain, by their places in the file. */
            std::vector<uint8_t> data;
            std::string error;
            if (!read_entry(source, index, kCardChainSizeLimit, data, error))
                continue;
            const int count = card_chain_member_count(data.data(), data.size());
            for (int k = 0; k < count; k++) {
                size_t offset = 0, length = 0;
                card_chain_member_span(data.data(), data.size(), k, offset, length);
                set_files.push_back(
                    {path + "#" + std::to_string(k), index, length, false, {}, kCardChainMemberFirst + k, path});
            }
            report.card_chain_files += count > 0;
            report.card_chain_sets += static_cast<uint64_t>(count);
        } else if (is_link_model_file(path)) {
            /* The models and sets of a background container, by their places in it. A model
             * "NAME.lex" is drawn with "NAME.xtx", or with the first .xtx entry when the
             * container has none of that name (xrg_dispmodel_impl.c). */
            std::vector<uint8_t> data;
            std::vector<LinkEntry> entries;
            std::string error;
            if (!read_entry(source, index, kLinkSizeLimit, data, error) ||
                !link_entries(data.data(), data.size(), entries)) {
                report.notes.push_back(path + ": not a background container");
                continue;
            }
            std::string first_set;
            std::map<std::string, std::string> set_by_name;
            for (size_t k = 0; k < entries.size(); k++) {
                const std::string name = entries[k].name;
                if (!ends_with(lower_text(name), ".xtx"))
                    continue;
                const std::string member_path = path + "#" + std::to_string(k);
                set_files.push_back(
                    {member_path, index, entries[k].length, false, {}, kLinkMemberFirst + static_cast<int>(k), path});
                if (first_set.empty())
                    first_set = member_path;
                set_by_name.emplace(name.substr(0, name.size() - 4), member_path);
                report.link_sets++;
            }
            for (size_t k = 0; k < entries.size(); k++) {
                const std::string name = entries[k].name;
                if (!ends_with(lower_text(name), ".lex"))
                    continue;
                ModelFile file;
                file.path = path + "#" + std::to_string(k);
                file.index = index;
                file.size = entries[k].length;
                file.member = kLinkMemberFirst + static_cast<int>(k);
                file.source = path;
                model_bytes += file.size;
                /* The game compares the names as they are spelled (strcmp). */
                auto found = set_by_name.find(name.substr(0, name.size() - 4));
                if (found != set_by_name.end())
                    link_pairs[file.path] = found->second;
                else if (!first_set.empty())
                    link_pairs[file.path] = first_set;
                models.push_back(std::move(file));
                report.link_models++;
            }
            report.link_files++;
        }
    }

    /* The model and texture set chunks of the effect files. Files with the same bytes have
     * the same lookup key, and the first in path order stands for them.
     *
     * The game draws a model particle with the set chunk that the particle's image animation
     * record (or the missile block) names beside the model: the record holds two references,
     * resolved through the image mapper like every other (sef.c sefAnalyzeAnim, then
     * x1_svDrawModel binds the second as the texture set). A model is paired with every set
     * chunk the scripts of all files pair it with, the first found being binding 0. A model
     * that no script names is paired with the set chunk of its own name ("de_wak01.lex" and
     * "de_wak01.xtx"): the game never draws it, the pairing only gives its twin images. */
    std::map<std::string, std::string> effect_pairs;                    /* model chunk path to set chunk path */
    std::map<std::string, std::vector<std::string>> effect_record_sets; /* model chunk path to set chunk paths */
    std::map<std::string, std::string> effect_names;                    /* chunk path to file and chunk name */
    std::map<std::string, std::vector<std::string>>
        effect_record_files; /* model chunk path to the files of its scripts */
    {
        std::sort(effect_files.begin(), effect_files.end(),
                  [](const EffectFile &a, const EffectFile &b) { return a.path < b.path; });
        const size_t count = effect_files.size();
        std::vector<std::vector<EffectModelChunk>> chunks(count);
        std::vector<std::vector<EffectChunkEntry>> entries(count);
        std::vector<std::vector<EffectReference>> references(count);
        std::vector<uint64_t> lookups(count, 0);
        int scan = run_ordered(
            count, threads, options.stop_requested,
            [&](size_t i) {
                std::vector<uint8_t> data;
                std::string error;
                if (!read_entry(source, effect_files[i].index, kEffectSizeLimit, data, error) ||
                    !is_effect_file(data.data(), data.size()))
                    return;
                effect_model_chunks(data.data(), data.size(), chunks[i]);
                effect_registered_chunks(data.data(), data.size(), entries[i]);
                effect_script_references(data.data(), data.size(), references[i], true);
                lookups[i] = effect_lookup_key(data.data(), data.size());
            },
            [&](size_t) { return static_cast<int>(Z_OK); });
        if (scan != Z_OK) {
            report.error = "interrupted";
            return Z_ERROR_BUSY;
        }
        /* The files of the type lists 0 and 15, which the references with the bits 0x100 and
         * 0x800 search whatever file their script is in. */
        size_t common = count, field = count;
        for (size_t i = 0; i < count; i++) {
            const std::string lower = lower_text(effect_files[i].path);
            if (ends_with(lower, "\\esp\\default.esp"))
                common = i;
            else if (ends_with(lower, "\\esp\\cf_def.esp"))
                field = i;
        }
        std::map<uint64_t, bool> seen;
        for (size_t i = 0; i < count; i++) {
            if (lookups[i] == 0 || seen[lookups[i]])
                continue;
            seen[lookups[i]] = true;
            for (const EffectModelChunk &c : chunks[i])
                effect_names[effect_chunk_path(lookups[i], c.offset)] = effect_files[i].path + " " + c.name;
        }
        /* The file a reference searches. A reference without list bits searches the battle
         * image, which is the effect's own file (as for the image pairs, x1_texture_twin.h). */
        auto list_file = [&](size_t own, uint32_t reference) {
            const EffectList list = effect_reference_list(reference);
            return list == kEffectListCommon ? common : list == kEffectListField ? field : own;
        };
        seen.clear();
        for (size_t i = 0; i < count; i++) {
            if (lookups[i] == 0 || seen[lookups[i]])
                continue;
            seen[lookups[i]] = true;
            for (const EffectReference &r : references[i]) {
                const size_t model_file = list_file(i, r.image), set_file = list_file(i, r.palette);
                if (model_file >= count || set_file >= count)
                    continue;
                const EffectChunkEntry *model = effect_find_entry(entries[model_file], r.image);
                if (!model || model->kind != kEffectChunkModel)
                    continue;
                const std::string model_path = effect_chunk_path(lookups[model_file], model->offset);
                const EffectChunkEntry *set = effect_find_entry(entries[set_file], r.palette);
                if (!set || set->kind != kEffectChunkTextures) {
                    char text[64];
                    std::snprintf(text, sizeof(text), "references 0x%04x 0x%04x", r.image, r.palette);
                    report.effect_record_refused++;
                    report.notes.push_back(effect_files[i].path + ": a model particle (" + text +
                                           ") whose second reference is no texture set chunk");
                    continue;
                }
                const std::string set_path = effect_chunk_path(lookups[set_file], set->offset);
                effect_record_files[model_path].push_back(effect_files[i].path);
                std::vector<std::string> &sets = effect_record_sets[model_path];
                if (std::find(sets.begin(), sets.end(), set_path) == sets.end()) {
                    sets.push_back(set_path);
                    report.effect_record_pairs++;
                }
            }
        }
        seen.clear();
        for (size_t i = 0; i < count; i++) {
            if (chunks[i].empty() || seen[lookups[i]])
                continue;
            seen[lookups[i]] = true;
            std::map<std::string, std::string> set_by_stem;
            for (const EffectModelChunk &c : chunks[i]) {
                const std::string name = lower_text(c.name);
                if (c.kind == kEffectChunkTextures && ends_with(name, ".xtx"))
                    set_by_stem[name.substr(0, name.size() - 4)] = effect_chunk_path(lookups[i], c.offset);
            }
            for (const EffectModelChunk &c : chunks[i]) {
                const std::string path = effect_chunk_path(lookups[i], c.offset);
                const int member = static_cast<int>(c.offset);
                if (c.kind == kEffectChunkTextures) {
                    set_files.push_back(
                        {path, effect_files[i].index, c.data_bytes, false, {}, member, effect_files[i].path});
                    continue;
                }
                ModelFile file;
                file.path = path;
                file.index = effect_files[i].index;
                file.size = c.data_bytes;
                file.member = member;
                file.source = effect_files[i].path;
                model_bytes += c.data_bytes;
                models.push_back(std::move(file));
                const std::string name = lower_text(c.name);
                if (ends_with(name, ".lex")) {
                    auto found = set_by_stem.find(name.substr(0, name.size() - 4));
                    if (found != set_by_stem.end())
                        effect_pairs[path] = found->second;
                }
                report.effect_models++;
                report.effect_models_by_record += effect_record_sets.count(path) != 0;
            }
        }
    }
    /* An effect chunk's path with its file and the chunk's name, for the report. */
    auto shown_path = [&](const std::string &path) {
        auto found = effect_names.find(path);
        return found == effect_names.end() ? path : path + " (" + found->second + ")";
    };
    if (models.empty() && set_files.empty()) {
        size_t spec_count = 0;
        texture_set_specs(spec_count);
        report.texture_sets_missing += spec_count;
        return Z_OK;
    }
    std::sort(models.begin(), models.end(), [](const ModelFile &a, const ModelFile &b) { return a.path < b.path; });
    std::sort(set_files.begin(), set_files.end(), [](const SetFile &a, const SetFile &b) { return a.path < b.path; });
    auto cancelled = [&]() {
        report.error = "interrupted";
        return Z_ERROR_BUSY;
    };

    /* First pass: the content keys of the set files, and of every model its key, its texture
     * windows and its embedded set. */
    int result = run_ordered(
        set_files.size(), threads, options.stop_requested,
        [&](size_t i) {
            std::vector<uint8_t> data;
            std::string error;
            if (!read_part(source, set_files[i].index, set_files[i].member, kTextureSetSizeLimit, data, error))
                return;
            content_key(data.data(), data.size(), set_files[i].key);
            set_files[i].ok = true;
        },
        [&](size_t) { return static_cast<int>(Z_OK); });
    if (result != Z_OK)
        return cancelled();
    uint64_t done_bytes = 0;
    result = run_ordered(
        models.size(), threads, options.stop_requested,
        [&](size_t i) {
            ModelFile &m = models[i];
            std::vector<uint8_t> data;
            if (!read_part(source, m.index, m.member, kModelSizeLimit, data, m.error))
                return;
            LexFile file;
            if (!file.parse(data.data(), data.size())) {
                m.error = file.error();
                return;
            }
            ModelTwin twin;
            if (!build_model_twin(file, data.data(), twin, m.error))
                return;
            std::memcpy(m.key, twin.content_key, 16);
            model_twin_windows(twin, m.windows);
            sort_texture_windows(m.windows);
            m.has_embedded = file.has_embedded_textures();
            size_t offset = 0, length = 0;
            if (m.has_embedded && !file.embedded_images().empty() &&
                embedded_set_span(data.data(), data.size(), offset, length)) {
                m.embedded_images = true;
                content_key(data.data() + offset, length, m.embedded_key);
            }
            m.ok = true;
        },
        [&](size_t i) {
            done_bytes += models[i].size;
            if (options.progress)
                options.progress({"model scan", models[i].path.c_str(), i + 1, models.size(), done_bytes, model_bytes});
            return static_cast<int>(Z_OK);
        });
    if (result != Z_OK)
        return cancelled();

    /* The set twins to build: the set files first, then the embedded sets. */
    std::vector<SetUnit> sets;
    std::map<std::string, int> set_by_key;
    std::map<std::string, std::string> set_paths; /* lowercase to pack spelling */
    std::map<std::string, int> set_by_path;
    auto set_unit = [&](const uint8_t key[16], uint64_t index, int member, uint64_t size, bool embedded,
                        const std::string &name, const std::string &from) {
        auto found = set_by_key.find(key_text(key));
        int unit = found == set_by_key.end() ? static_cast<int>(sets.size()) : found->second;
        if (found == set_by_key.end()) {
            SetUnit u;
            std::memcpy(u.key, key, 16);
            u.index = index;
            u.member = member;
            u.size = size;
            u.embedded = embedded;
            sets.push_back(std::move(u));
            set_by_key[key_text(key)] = unit;
        }
        sets[static_cast<size_t>(unit)].names.push_back(name);
        sets[static_cast<size_t>(unit)].sources.push_back(from);
        return unit;
    };
    for (const SetFile &f : set_files) {
        if (!f.ok) {
            report.notes.push_back(f.path + ": cannot be read from the main pack");
            continue;
        }
        set_paths[lower_text(f.path)] = f.path;
        set_by_path[f.path] = set_unit(f.key, f.index, f.member, f.size, false, f.path, f.source);
    }
    report.texture_sets += set_by_path.size();

    /* Pair every model with its set and hand the set its windows. */
    std::vector<ModelUnit> model_units;
    std::map<std::string, size_t> model_by_key;
    for (size_t i = 0; i < models.size(); i++) {
        ModelFile &m = models[i];
        if (!m.ok) {
            report.notes.push_back(m.path + ": " + m.error);
            continue;
        }
        report.models++;
        m.affected = scope.has(m.source);
        auto scripts = effect_record_files.find(m.path);
        if (scripts != effect_record_files.end() && scope.any(scripts->second))
            m.affected = true;
        /* The model's windows are candidates of a set it is drawn with. */
        auto give = [&](int set_unit) {
            SetUnit &to = sets[static_cast<size_t>(set_unit)];
            to.candidates.insert(to.candidates.end(), m.windows.begin(), m.windows.end());
            to.affected = to.affected || m.affected;
        };
        m.pairing = pair_model_with_set(m.path, m.has_embedded, set_paths);
        /* The models of a card face are drawn with the picture of the card (rule 0). */
        const std::vector<std::string> pictures = card_picture_sets(m.path, set_paths);
        if (!pictures.empty() && m.pairing.kind != kPairingEmbedded) {
            m.pairing.kind = kPairingCardPicture;
            m.pairing.set_path = pictures.front();
        }
        auto record = effect_record_sets.find(m.path);
        if (m.pairing.kind == kPairingNone) {
            auto effect = effect_pairs.find(m.path);
            if (record != effect_record_sets.end()) {
                for (const std::string &path : record->second)
                    if (m.pairing.kind == kPairingNone && set_paths.count(lower_text(path)) != 0) {
                        m.pairing.kind = kPairingEffectRecord;
                        m.pairing.set_path = path;
                    }
            } else if (effect != effect_pairs.end() && set_paths.count(lower_text(effect->second)) != 0) {
                m.pairing.kind = kPairingSameName;
                m.pairing.set_path = effect->second;
            }
            auto link = link_pairs.find(m.path);
            if (link != link_pairs.end() && set_paths.count(lower_text(link->second)) != 0) {
                m.pairing.kind = kPairingSameName;
                m.pairing.set_path = link->second;
            }
        }
        if (m.pairing.kind == kPairingEmbedded) {
            if (m.embedded_images) {
                m.set_unit = set_unit(m.embedded_key, m.index, m.member, m.size, true, m.pairing.set_path, m.source);
                report.texture_sets++;
            } else {
                m.pairing = ModelSetPairing();
            }
        } else if (m.pairing.kind != kPairingNone) {
            m.set_unit = set_by_path[m.pairing.set_path];
        }
        report.models_by_pairing[m.pairing.kind]++;
        if (m.set_unit < 0) {
            if (m.windows.empty())
                report.models_untextured++;
            else
                report.unpaired.push_back(shown_path(m.path));
        } else {
            give(m.set_unit);
        }
        auto found = model_by_key.find(key_text(m.key));
        size_t unit = found == model_by_key.end() ? model_units.size() : found->second;
        if (found == model_by_key.end()) {
            model_units.emplace_back();
            model_by_key[key_text(m.key)] = unit;
        }
        ModelUnit &u = model_units[unit];
        u.files.push_back(i);
        auto bind = [&](int set_unit, uint32_t pairing) {
            bool known = set_unit < 0;
            for (const ModelUnit::Binding &b : u.bindings)
                known |= b.set_unit == set_unit;
            if (!known)
                u.bindings.push_back({set_unit, pairing, i});
            return !known;
        };
        bind(m.set_unit, m.pairing.kind);
        /* A model chunk is also drawn with the other set chunks the scripts pair it with,
         * unless it embeds a set: the model library then uploads that one and ignores the set
         * of the particle (nml_model_set.c entry_bind_twins). */
        if (record != effect_record_sets.end() && m.pairing.kind == kPairingEffectRecord) {
            for (const std::string &path : record->second) {
                if (set_paths.count(lower_text(path)) == 0)
                    continue;
                const int set_unit = set_by_path[path];
                if (bind(set_unit, kPairingEffectRecord))
                    give(set_unit);
            }
        }
        /* A face is also drawn with the sets of the other costumes of its body. */
        if (m.pairing.kind != kPairingEmbedded) {
            for (const std::string &path : face_body_sets(m.path, set_paths)) {
                const int set_unit = set_by_path[path];
                if (bind(set_unit, kPairingBody))
                    give(set_unit);
            }
        }
        /* A model of a card face is drawn with the picture set of every card. */
        if (m.pairing.kind == kPairingCardPicture) {
            for (const std::string &path : pictures) {
                const int set_unit = set_by_path[path];
                if (bind(set_unit, kPairingCardPicture))
                    give(set_unit);
            }
        }
    }

    /* The card game draws most of its models with sets it picks at run time (the card face
     * and the name plate with the picture of the card, the icons with the icon sheets, the
     * frames with the frame sheet), whatever the rules above paired them with. Every set of
     * the card game gets the windows of the card game's models that it covers as candidates. */
    {
        std::vector<TextureWindow> card_windows;
        bool card_affected = false;
        for (const ModelFile &m : models) {
            if (m.ok && is_card_path(m.path)) {
                card_windows.insert(card_windows.end(), m.windows.begin(), m.windows.end());
                card_affected = card_affected || m.affected;
            }
        }
        sort_texture_windows(card_windows);
        for (SetUnit &u : sets) {
            bool card = false;
            for (const std::string &name : u.names)
                card |= is_card_path(name);
            if (card) {
                u.candidates.insert(u.candidates.end(), card_windows.begin(), card_windows.end());
                u.affected = u.affected || card_affected;
            }
        }
    }

    /* What this build makes: a set twin whose files changed or whose candidates an affected model
     * gave, a model twin whose files are affected or that is bound to a set twin that is built,
     * and the images of every set such a model twin is bound to. */
    for (SetUnit &u : sets)
        u.affected = u.affected || scope.any(u.sources);
    for (ModelUnit &u : model_units) {
        for (size_t f : u.files)
            u.affected = u.affected || models[f].affected;
        for (const ModelUnit::Binding &b : u.bindings)
            u.affected = u.affected || sets[static_cast<size_t>(b.set_unit)].affected;
    }
    for (SetUnit &u : sets)
        u.needed = u.affected;
    for (const ModelUnit &u : model_units)
        if (u.affected)
            for (const ModelUnit::Binding &b : u.bindings)
                sets[static_cast<size_t>(b.set_unit)].needed = true;
    std::vector<size_t> set_list, model_list;
    for (size_t i = 0; i < sets.size(); i++)
        if (sets[i].needed)
            set_list.push_back(i);
        else
            std::vector<TextureWindow>().swap(sets[i].candidates);
    for (size_t i = 0; i < model_units.size(); i++)
        if (model_units[i].affected)
            model_list.push_back(i);

    /* Second pass: the texture set twins. */
    size_t spec_count = 0;
    const TextureSetSpec *specs = texture_set_specs(spec_count);
    for (size_t s = 0; s < spec_count; s++)
        report.texture_sets_missing += set_paths.count(lower_text(specs[s].path)) == 0;
    uint64_t unit_bytes = 0;
    for (size_t i : set_list)
        unit_bytes += sets[i].size;
    done_bytes = 0;
    result = run_ordered(
        set_list.size(), threads, options.stop_requested,
        [&](size_t n) {
            SetUnit &u = sets[set_list[n]];
            std::vector<uint8_t> data;
            if (!read_part(source, u.index, u.member, u.embedded ? kModelSizeLimit : kTextureSetSizeLimit, data,
                           u.error))
                return;
            thread_local TextureSetSource source;
            if (u.embedded) {
                size_t offset = 0, length = 0;
                if (!embedded_set_span(data.data(), data.size(), offset, length)) {
                    u.error = "the embedded texture set is outside the file";
                    return;
                }
                if (!source.load_embedded(data.data() + offset, length, u.error))
                    return;
            } else if (!source.load_xtx(data.data(), data.size(), u.error)) {
                return;
            }
            const TextureSetSpec *spec = nullptr;
            for (const std::string &name : u.names)
                if (!spec)
                    spec = find_texture_set_spec(name.c_str());
            for (const std::string &name : u.names)
                if (!spec)
                    spec = casino_sketch_spec(name.c_str());
            std::vector<uint32_t> flags;
            bool monitor_sheet = false;
            for (const std::string &name : u.names)
                if (!spec && !monitor_sheet)
                    monitor_sheet = monitor_sheet_windows(source, name.c_str(), u.images);
            if (spec) {
                u.rule = kTextureImageFromTable;
                u.images.assign(spec->windows, spec->windows + spec->window_count);
            } else if (monitor_sheet) {
                u.rule = kTextureImageFromTable;
            } else {
                u.rule = kTextureImageFromModel;
                sort_texture_windows(u.candidates);
                for (const TextureWindow &w : u.candidates) {
                    if (source.covers(w)) {
                        u.images.push_back(w);
                        continue;
                    }
                    /* A 32-bit window of a set file read with the buffer width of an upload. */
                    if (u.embedded || w.pixel_format != kPixelFormatCt32)
                        continue;
                    for (const TextureSetSource::Upload &upload : source.uploads()) {
                        TextureWindow sheet = w;
                        sheet.buffer_width = upload.buffer_width;
                        if (sheet.buffer_width != w.buffer_width && source.covers(sheet)) {
                            u.sheet_width.push_back({w, sheet});
                            break;
                        }
                    }
                }
                if (u.images.empty() && u.sheet_width.empty()) {
                    u.rule = kTextureImageWholeUpload;
                    source.default_windows(u.images, flags);
                } else if (!u.sheet_width.empty()) {
                    for (const auto &pair : u.sheet_width)
                        u.images.push_back(pair.second);
                    sort_texture_windows(u.images);
                    for (const TextureWindow &w : u.images) {
                        bool sheet = false;
                        for (const auto &pair : u.sheet_width)
                            sheet |= texture_window_equal(pair.second, w);
                        flags.push_back(sheet && find_texture_window(u.candidates, w) < 0
                                            ? kTextureImageFromModel | kTextureImageSheetWidth
                                            : kTextureImageFromModel);
                    }
                }
            }
            if (flags.empty())
                flags.assign(u.images.size(), u.rule);
            /* A set whose twin is not built here gives its images to the model twins bound to it. */
            u.ok = !u.affected ||
                   build_texture_twin(source, u.images.data(), flags.data(), u.images.size(), u.twin, u.error);
            std::vector<TextureWindow>().swap(u.candidates);
        },
        [&](size_t n) {
            SetUnit &u = sets[set_list[n]];
            done_bytes += u.size;
            if (options.progress)
                options.progress({"texture twins", u.names[0].c_str(), n + 1, set_list.size(), done_bytes, unit_bytes});
            if (!u.ok) {
                report.notes.push_back(u.names[0] + ": " + u.error);
                u.images.clear();
                return static_cast<int>(Z_OK);
            }
            if (!u.affected)
                return static_cast<int>(Z_OK);
            int r = Z_OK;
            std::string name = twin_entry_name(u.key);
            built_images[name] = u.images;
            if (!written[name]) {
                r = add_entry(writer, name, u.twin.data(), u.twin.size());
                written[name] = true;
                report.twins_written++;
            }
            for (size_t n = 0; n < u.names.size() && r == Z_OK; n++) {
                r = zpk_writer_add(writer, (kTwinPathPrefix + u.names[n]).c_str(), u.key, 16, 0, 0);
                report.paths_written++;
            }
            if (r != Z_OK)
                report.error = "cannot write the twin of " + u.names[0];
            report.texture_set_twins++;
            report.texture_images += u.images.size();
            report.texture_bytes += u.twin.size();
            report.texture_sets_from_table += u.rule == kTextureImageFromTable;
            report.texture_sets_from_models += u.rule == kTextureImageFromModel;
            report.texture_sets_default += u.rule == kTextureImageWholeUpload;
            std::vector<uint8_t>().swap(u.twin);
            return r;
        });
    if (result != Z_OK)
        return result == Z_ERROR_BUSY ? cancelled() : result;

    /* Third pass: the model twins, bound to the sets they were paired with. */
    done_bytes = 0;
    uint64_t first_bytes = 0;
    for (size_t i : model_list)
        first_bytes += models[model_units[i].files[0]].size;
    result = run_ordered(
        model_list.size(), threads, options.stop_requested,
        [&](size_t n) {
            ModelUnit &u = model_units[model_list[n]];
            const ModelFile &first = models[u.files[0]];
            std::vector<uint8_t> data;
            if (!read_part(source, first.index, first.member, kModelSizeLimit, data, u.error))
                return;
            LexFile file;
            if (!file.parse(data.data(), data.size())) {
                u.error = file.error();
                return;
            }
            ModelTwin twin;
            if (!build_model_twin(file, data.data(), twin, u.error))
                return;
            u.materials = twin.materials.size();
            std::vector<TextureWindow> windows;
            model_twin_windows(twin, windows);
            u.windows = windows.size();
            for (const ModelUnit::Binding &b : u.bindings) {
                const SetUnit &set = sets[static_cast<size_t>(b.set_unit)];
                if (!set.ok)
                    continue;
                std::vector<uint32_t> missing;
                const bool primary = twin.bindings.empty();
                uint32_t unresolved =
                    model_twin_bind(twin, set.key, b.pairing, set.images.data(), set.images.size(), &missing);
                /* A costume set that holds none of a face's windows is no set the face is drawn with. */
                if (!primary && b.pairing == kPairingBody && u.windows != 0 && unresolved == u.windows) {
                    twin.bindings.pop_back();
                    u.face_sets_dropped.push_back(models[b.file].path + " with " + set.names[0]);
                    continue;
                }
                ModelTwinBinding &bound = twin.bindings.back();
                /* The 32-bit windows the set covers with the buffer width of its upload. */
                for (uint32_t mi : missing) {
                    ModelTwinTexture *textures[2] = {&twin.materials[mi].texture, &twin.materials[mi].reflection};
                    for (int k = 0; k < 2; k++) {
                        TextureWindow w;
                        if (!model_texture_window(*textures[k], w) ||
                            bound.images[mi * 2 + k] != kModelTwinImageUnresolved)
                            continue;
                        for (const auto &pair : set.sheet_width) {
                            if (!texture_window_equal(pair.first, w))
                                continue;
                            const int64_t image = find_texture_window(set.images, pair.second);
                            if (image < 0)
                                break;
                            bound.images[mi * 2 + k] = static_cast<uint32_t>(image);
                            if (primary) {
                                textures[k]->image = static_cast<uint32_t>(image);
                                textures[k]->status = kModelTextureResolved;
                                u.sheet_width++;
                            }
                            unresolved--;
                            break;
                        }
                    }
                }
                if (primary)
                    u.resolved = u.windows - unresolved;
                for (uint32_t mi : missing) {
                    const ModelTwinTexture *textures[2] = {&twin.materials[mi].texture, &twin.materials[mi].reflection};
                    for (int k = 0; k < 2; k++) {
                        TextureWindow w;
                        if (!model_texture_window(*textures[k], w) ||
                            bound.images[mi * 2 + k] != kModelTwinImageUnresolved)
                            continue;
                        UncoveredWindow report_window;
                        report_window.model_path = shown_path(models[b.file].path);
                        report_window.set_path = set.names[0];
                        report_window.material = mi;
                        report_window.reflection = k == 1;
                        report_window.window = window_text(w);
                        for (const ModelTwinBlock &block : twin.blocks) {
                            bool uses = false;
                            for (uint32_t r = 0; r < block.run_count; r++)
                                uses |= twin.runs[block.first_run + r].material == mi;
                            if (uses) {
                                report_window.block = std::string(block.name, strnlen(block.name, 32));
                                break;
                            }
                        }
                        u.uncovered.push_back(std::move(report_window));
                    }
                }
            }
            u.ok = write_model_twin(twin, u.twin, u.error);
        },
        [&](size_t n) {
            ModelUnit &u = model_units[model_list[n]];
            const ModelFile &first = models[u.files[0]];
            done_bytes += first.size;
            if (options.progress)
                options.progress(
                    {"model twins", first.path.c_str(), n + 1, model_list.size(), done_bytes, first_bytes});
            if (!u.ok) {
                report.notes.push_back(first.path + ": " + u.error);
                return static_cast<int>(Z_OK);
            }
            int r = Z_OK;
            std::string name = twin_entry_name(first.key);
            if (!written[name]) {
                r = add_entry(writer, name, u.twin.data(), u.twin.size());
                written[name] = true;
                report.twins_written++;
            }
            for (size_t n = 0; n < u.files.size() && r == Z_OK; n++) {
                r = zpk_writer_add(writer, (kTwinPathPrefix + models[u.files[n]].path).c_str(), first.key, 16, 0, 0);
                report.paths_written++;
            }
            if (r != Z_OK)
                report.error = "cannot write the twin of " + first.path;
            report.model_twins++;
            report.model_bytes += u.twin.size();
            report.materials += u.materials;
            report.windows += u.windows;
            if (u.bindings.empty())
                report.windows_unbound += u.windows;
            else
                report.windows_resolved += u.resolved;
            report.windows_sheet_width += u.sheet_width;
            for (UncoveredWindow &w : u.uncovered)
                report.uncovered.push_back(std::move(w));
            for (std::string &dropped : u.face_sets_dropped)
                report.face_sets_dropped.push_back(std::move(dropped));
            std::vector<uint8_t>().swap(u.twin);
            return r;
        });
    if (result != Z_OK)
        return result == Z_ERROR_BUSY ? cancelled() : result;
    return Z_OK;
}

/* The members of a scene archive (data\scene\*.a): a table of end offsets and the files of a
 * scene back to back, each stored as it is or packed. Splits one archive the way the game's
 * resource loader takes it (res_get_path.c, arc_entry). False when the table does not lie in
 * the file. */
bool scene_archive_members(const std::vector<uint8_t> &archive, std::vector<std::vector<uint8_t>> &members) {
    auto word = [&](size_t index) {
        uint32_t value;
        std::memcpy(&value, archive.data() + index * 4, 4);
        return value;
    };
    if (archive.size() < 8)
        return false;
    const uint32_t table_bytes = word(0);
    const uint64_t data = (static_cast<uint64_t>(table_bytes) + 0x40) & ~uint64_t(0x3f);
    const uint32_t count = table_bytes >> 2;
    if (table_bytes > archive.size() - 4 || data > archive.size() || count == 0)
        return false;
    for (uint32_t n = 0; n < count; n++) {
        const uint32_t begin = n == 0 ? 0 : word(n);
        const uint32_t end = word(n + 1);
        if (end < begin || data + end > archive.size())
            return false;
        const uint8_t *source = archive.data() + data + begin;
        const size_t stored = end - begin;
        std::vector<uint8_t> member;
        if (zgc::arx_is_packed(source, stored)) {
            if (!zgc::arx_expand(source, stored, member))
                member.clear();
        } else {
            member.assign(source, source + stored);
        }
        members.push_back(std::move(member));
    }
    return true;
}

/* The length of the disc file that a member of a scene archive copies. An archive stores a
 * raw file followed by 0 to 63 zero bytes up to the next 64-byte boundary, and the loader
 * takes the padded length (next_arc_size). A texture set file states its own length at +4,
 * so a texture set member is cut back to it when only zeros follow. Any other member is
 * taken whole: a model's content key covers only what the model describes, and a packed
 * member expands to the exact file. */
size_t scene_member_file_size(const std::vector<uint8_t> &member) {
    if (member.size() < 16 || std::memcmp(member.data(), "XTX\0", 4) != 0)
        return member.size();
    uint32_t stated;
    std::memcpy(&stated, member.data() + 4, 4);
    if (stated < 16 || stated >= member.size() || member.size() - stated > 63)
        return member.size();
    for (size_t at = stated; at < member.size(); at++)
        if (member[at] != 0)
            return member.size();
    return stated;
}

/* Path entries for the files inside the scene archives. The resource loader takes a scene's
 * files from its archive by their place in it, so the run time knows a member by the path of
 * the archive and the member's index. A model member gets "twin:<archive>#<index>" with the
 * key of its model twin and "twin:<archive>#<index>#set" for its embedded set, any other
 * member "twin:<archive>#<index>" when the bytes of the file it copies have a twin (a texture
 * set file, keyed without the archive's padding, see scene_member_file_size). On retail discs
 * members are copies of standalone files that already have twins; when a patched disc modifies
 * a model or XTX texture set inside an archive so its key matches no standalone file, a twin
 * is built here as a fallback from the archive's own members.
 *
 * A member that a mod replaced copies no file of the game. Its twin is built here, after the
 * twin of the member it replaced (twin:<archive>#<index> below the build): a texture set gets
 * the windows of that twin's images, a model is bound to the sets that twin was bound to, or to
 * their replacements in the same archive. */
int add_archive_member_paths(const Source &source, const Scope &scope, ZpkWriter *writer, const ConvertOptions &options,
                             RenderPackReport &report, std::map<std::string, bool> &written,
                             std::map<std::string, std::vector<TextureWindow>> &built_images) {
    unsigned threads = zgc::worker_threads(options.threads);
    /* Snapshot of twin keys already present before the parallel archive scan, read-only in workers. */
    std::set<std::string> known_before;
    for (const auto &entry : written)
        if (entry.second)
            known_before.insert(entry.first);
    auto is_clean_xtx = [](const std::vector<uint8_t> &m) {
        if (m.size() < 16 || std::memcmp(m.data(), "XTX\0", 4) != 0)
            return false;
        uint32_t stated = 0;
        std::memcpy(&stated, m.data() + 4, 4);
        if (stated < 16 || stated > m.size())
            return false;
        if (stated == m.size())
            return true;
        if (m.size() - stated > 63)
            return false;
        for (size_t at = stated; at < m.size(); at++)
            if (m[at] != 0)
                return false;
        return true;
    };
    struct Archive {
        std::string path;
        uint64_t index = 0, size = 0;
        bool ok = false;
        std::string error;
        /* Per member: the key of the twin it gets and that of its embedded set. */
        std::vector<std::string> keys, set_keys;
        std::vector<bool> models, xtxs;
        /* Retained only when a mod or an unmatched patched member needs twins built here. */
        std::vector<std::vector<uint8_t>> members;
    };
    std::vector<Archive> archives;
    for (uint64_t index = 0, count = source.count(); index < count; index++) {
        std::string path;
        uint64_t size = 0;
        if (!source.info(index, path, size))
            continue;
        if (ends_with(path, ".a") && lower_text(path).rfind("data\\scene\\", 0) == 0 && scope.has(path)) {
            Archive a;
            a.path = path;
            a.index = index;
            a.size = size;
            archives.push_back(std::move(a));
        }
    }
    std::sort(archives.begin(), archives.end(), [](const Archive &a, const Archive &b) { return a.path < b.path; });
    uint64_t total_bytes = 0, done_bytes = 0;
    for (const Archive &a : archives)
        total_bytes += a.size;
    int result = run_ordered(
        archives.size(), threads, options.stop_requested,
        [&](size_t i) {
            Archive &a = archives[i];
            std::vector<uint8_t> data;
            if (!read_entry(source, a.index, 256u << 20, data, a.error))
                return;
            std::vector<std::vector<uint8_t>> members;
            if (!scene_archive_members(data, members)) {
                a.error = "the table of the scene archive does not lie in the file";
                return;
            }
            bool needs_members = !scope.all();
            for (const std::vector<uint8_t> &m : members) {
                std::string key, set_key;
                LexFile file;
                bool model = !m.empty() && file.parse(m.data(), m.size());
                bool xtx = !model && is_clean_xtx(m);
                uint8_t k[16];
                if (model) {
                    model_content_key(file, m.data(), k);
                    key = twin_entry_name(k);
                    size_t offset = 0, length = 0;
                    if (file.has_embedded_textures() && !file.embedded_images().empty() &&
                        embedded_set_span(m.data(), m.size(), offset, length)) {
                        content_key(m.data() + offset, length, k);
                        set_key = twin_entry_name(k);
                    }
                    if (!known_before.count(key) || (!set_key.empty() && !known_before.count(set_key)))
                        needs_members = true;
                } else if (!m.empty()) {
                    content_key(m.data(), scene_member_file_size(m), k);
                    key = twin_entry_name(k);
                    if (xtx && !known_before.count(key))
                        needs_members = true;
                }
                a.keys.push_back(key);
                a.set_keys.push_back(set_key);
                a.models.push_back(model);
                a.xtxs.push_back(xtx);
            }
            if (needs_members)
                a.members = std::move(members);
            a.ok = true;
        },
        [&](size_t i) {
            Archive &a = archives[i];
            done_bytes += a.size;
            if (options.progress)
                options.progress({"archive members", a.path.c_str(), i + 1, archives.size(), done_bytes, total_bytes});
            if (!a.ok) {
                report.notes.push_back(a.path + ": " + a.error);
                return static_cast<int>(Z_OK);
            }
            report.scene_archives++;
            int r = Z_OK;
            auto has_twin = [&](const std::string &key) {
                auto found = written.find(key);
                return (found != written.end() && found->second) || source.has_below(key);
            };
            auto key_bytes = [](const std::string &key, uint8_t bytes[16]) {
                for (int b = 0; b < 16; b++)
                    bytes[b] = static_cast<uint8_t>(std::stoi(key.substr(static_cast<size_t>(b) * 2, 2), nullptr, 16));
            };
            auto add_path = [&](const std::string &name, const std::string &key) {
                uint8_t bytes[16];
                key_bytes(key, bytes);
                r = zpk_writer_add(writer, (kTwinPathPrefix + name).c_str(), bytes, 16, 0, 0);
                report.paths_written++;
                report.archive_member_paths++;
            };
            /* The key of the twin below the build that a path entry names, empty for none. */
            auto key_below = [&](const std::string &name) {
                std::vector<uint8_t> bytes;
                if (!source.read_below(kTwinPathPrefix + name, bytes) || bytes.size() != 16)
                    return std::string();
                return twin_entry_name(bytes.data());
            };
            /* The images of a set twin: built in this run, or below it. */
            auto set_images = [&](const std::string &key, std::vector<TextureWindow> &images,
                                  std::vector<uint32_t> *flags) {
                auto built = built_images.find(key);
                if (built != built_images.end() && !flags) {
                    images = built->second;
                    return true;
                }
                std::vector<uint8_t> twin;
                TextureTwinView view;
                std::string error;
                if (!source.read_below(key, twin) || !parse_texture_twin(twin.data(), twin.size(), view, error))
                    return false;
                for (const TextureTwinImage &image : view.images) {
                    images.push_back(image.window);
                    if (flags)
                        flags->push_back(image.flags);
                }
                return true;
            };
            /* The twin of a texture set that replaced the member named by from, with the windows of
             * the images of the twin of the member it replaced. */
            std::map<std::string, std::string> replaced; /* key below to the key of its replacement */
            auto inherit_set = [&](const std::string &from, const uint8_t *bytes, size_t size, bool embedded,
                                   const std::string &key) {
                const std::string old_key = key_below(from);
                std::vector<TextureWindow> windows;
                std::vector<uint32_t> flags;
                if (old_key.empty() || !set_images(old_key, windows, &flags))
                    return false;
                thread_local TextureSetSource set;
                std::vector<uint8_t> twin;
                std::string error;
                if ((embedded ? !set.load_embedded(bytes, size, error) : !set.load_xtx(bytes, size, error)) ||
                    !build_texture_twin(set, windows.data(), flags.data(), windows.size(), twin, error)) {
                    report.notes.push_back(from + ": " + error);
                    return false;
                }
                r = add_entry(writer, key, twin.data(), twin.size());
                written[key] = true;
                built_images[key] = windows;
                replaced[old_key] = key;
                report.twins_written++;
                report.texture_set_twins++;
                return r == Z_OK;
            };
            /* The twin of a model that replaced a member, bound as the model it replaced was. */
            auto inherit_model = [&](const std::string &from, const std::vector<uint8_t> &bytes,
                                     const std::string &key) {
                LexFile file;
                ModelTwin twin, old;
                std::string error;
                std::vector<uint8_t> old_bytes;
                const std::string old_key = key_below(from);
                if (!file.parse(bytes.data(), bytes.size()) || !build_model_twin(file, bytes.data(), twin, error)) {
                    report.notes.push_back(from + ": " + (error.empty() ? file.error() : error));
                    return false;
                }
                if (!old_key.empty() && source.read_below(old_key, old_bytes) &&
                    parse_model_twin(old_bytes.data(), old_bytes.size(), old, error)) {
                    for (const ModelTwinBinding &b : old.bindings) {
                        std::string set_key = twin_entry_name(b.set_key);
                        auto to = replaced.find(set_key);
                        if (to != replaced.end())
                            set_key = to->second;
                        std::vector<TextureWindow> images;
                        if (!set_images(set_key, images, nullptr))
                            continue;
                        uint8_t bound[16];
                        key_bytes(set_key, bound);
                        model_twin_bind(twin, bound, b.pairing, images.data(), images.size());
                    }
                }
                std::vector<uint8_t> out;
                if (!write_model_twin(twin, out, error)) {
                    report.notes.push_back(from + ": " + error);
                    return false;
                }
                r = add_entry(writer, key, out.data(), out.size());
                written[key] = true;
                report.twins_written++;
                report.model_twins++;
                return r == Z_OK;
            };
            /* Fallback for patched discs (full build, no base render pack below): build twins for
             * any model or clean XTX texture set in this scene archive whose content key matched
             * no standalone disc file. */
            if (scope.all() && !a.members.empty() && r == Z_OK) {
                std::map<std::string, std::vector<std::pair<TextureWindow, TextureWindow>>> archive_sheet_width;
                auto build_fallback_set = [&](const std::string &from, const uint8_t *bytes, size_t size, bool embedded,
                                              const std::string &key, const std::vector<TextureWindow> &candidates) {
                    thread_local TextureSetSource set;
                    std::string error;
                    if (embedded ? !set.load_embedded(bytes, size, error) : !set.load_xtx(bytes, size, error)) {
                        report.notes.push_back(from + ": " + error);
                        return false;
                    }
                    std::vector<TextureWindow> sorted = candidates;
                    sort_texture_windows(sorted);
                    std::vector<TextureWindow> images;
                    std::vector<uint32_t> flags;
                    std::vector<std::pair<TextureWindow, TextureWindow>> sheet_width;
                    uint32_t rule = kTextureImageFromModel;
                    for (const TextureWindow &w : sorted) {
                        if (set.covers(w)) {
                            images.push_back(w);
                            continue;
                        }
                        if (embedded || w.pixel_format != kPixelFormatCt32)
                            continue;
                        for (const TextureSetSource::Upload &upload : set.uploads()) {
                            TextureWindow sheet = w;
                            sheet.buffer_width = upload.buffer_width;
                            if (sheet.buffer_width != w.buffer_width && set.covers(sheet)) {
                                sheet_width.push_back({w, sheet});
                                break;
                            }
                        }
                    }
                    if (images.empty() && sheet_width.empty()) {
                        rule = kTextureImageWholeUpload;
                        set.default_windows(images, flags);
                    } else if (!sheet_width.empty()) {
                        for (const auto &pair : sheet_width)
                            images.push_back(pair.second);
                        sort_texture_windows(images);
                        for (const TextureWindow &w : images) {
                            bool sheet = false;
                            for (const auto &pair : sheet_width)
                                sheet |= texture_window_equal(pair.second, w);
                            flags.push_back(sheet && find_texture_window(sorted, w) < 0
                                                ? kTextureImageFromModel | kTextureImageSheetWidth
                                                : kTextureImageFromModel);
                        }
                    }
                    if (flags.empty())
                        flags.assign(images.size(), rule);
                    std::vector<uint8_t> twin;
                    if (!build_texture_twin(set, images.data(), flags.data(), images.size(), twin, error)) {
                        report.notes.push_back(from + ": " + error);
                        return false;
                    }
                    r = add_entry(writer, key, twin.data(), twin.size());
                    if (r != Z_OK)
                        return false;
                    written[key] = true;
                    built_images[key] = images;
                    if (!sheet_width.empty())
                        archive_sheet_width[key] = std::move(sheet_width);
                    report.twins_written++;
                    report.texture_set_twins++;
                    report.texture_images += images.size();
                    report.texture_bytes += twin.size();
                    report.texture_sets_from_models += rule == kTextureImageFromModel;
                    report.texture_sets_default += rule == kTextureImageWholeUpload;
                    return true;
                };

                /* Collect texture windows from every model in this archive when any embedded set
                 * or XTX member needs a fallback twin. */
                bool need_windows = false;
                for (size_t n = 0; n < a.keys.size() && !need_windows; n++) {
                    if (a.models[n] && !a.set_keys[n].empty() && !has_twin(a.set_keys[n]))
                        need_windows = true;
                    else if (a.xtxs[n] && !a.keys[n].empty() && !has_twin(a.keys[n]))
                        need_windows = true;
                }
                std::vector<std::vector<TextureWindow>> model_windows(a.keys.size());
                std::vector<TextureWindow> external_windows;
                if (need_windows) {
                    for (size_t n = 0; n < a.keys.size(); n++) {
                        if (!a.models[n])
                            continue;
                        LexFile file;
                        ModelTwin twin;
                        std::string error;
                        if (!file.parse(a.members[n].data(), a.members[n].size()) ||
                            !build_model_twin(file, a.members[n].data(), twin, error))
                            continue;
                        model_twin_windows(twin, model_windows[n]);
                        if (a.set_keys[n].empty())
                            external_windows.insert(external_windows.end(), model_windows[n].begin(),
                                                    model_windows[n].end());
                    }
                }
                /* Build fallback texture sets first so fallback models can bind to them. */
                for (size_t n = 0; n < a.keys.size() && r == Z_OK; n++) {
                    const std::string member = a.path + "#" + std::to_string(n);
                    const std::vector<uint8_t> &m = a.members[n];
                    if (a.models[n]) {
                        size_t offset = 0, length = 0;
                        if (!a.set_keys[n].empty() && !has_twin(a.set_keys[n]) &&
                            embedded_set_span(m.data(), m.size(), offset, length)) {
                            build_fallback_set(member + kEmbeddedSetSuffix, m.data() + offset, length, true,
                                               a.set_keys[n], model_windows[n]);
                        }
                    } else if (a.xtxs[n] && !a.keys[n].empty() && !has_twin(a.keys[n])) {
                        build_fallback_set(member, m.data(), scene_member_file_size(m), false, a.keys[n],
                                           external_windows);
                    }
                }
                /* Build fallback model twins and bind each to its embedded set or best matching XTX in a. */
                for (size_t n = 0; n < a.keys.size() && r == Z_OK; n++) {
                    if (!a.models[n] || has_twin(a.keys[n]))
                        continue;
                    const std::string member = a.path + "#" + std::to_string(n);
                    const std::vector<uint8_t> &m = a.members[n];
                    LexFile file;
                    ModelTwin twin;
                    std::string error;
                    if (!file.parse(m.data(), m.size()) || !build_model_twin(file, m.data(), twin, error)) {
                        report.notes.push_back(member + ": " + (error.empty() ? file.error() : error));
                        continue;
                    }
                    std::vector<TextureWindow> windows;
                    model_twin_windows(twin, windows);
                    std::string chosen_set;
                    uint32_t chosen_pairing = kPairingNone;
                    if (!a.set_keys[n].empty() && has_twin(a.set_keys[n])) {
                        chosen_set = a.set_keys[n];
                        chosen_pairing = kPairingEmbedded;
                    } else if (!windows.empty()) {
                        size_t best_matches = 0;
                        size_t best_dist = a.keys.size() + 1;
                        bool best_next = false;
                        for (size_t x = 0; x < a.keys.size(); x++) {
                            if (!a.xtxs[x] || a.keys[x].empty() || !has_twin(a.keys[x]))
                                continue;
                            auto img_it = built_images.find(a.keys[x]);
                            if (img_it == built_images.end())
                                continue;
                            const auto sw_it = archive_sheet_width.find(a.keys[x]);
                            size_t matches = 0;
                            for (const TextureWindow &w : windows) {
                                if (find_texture_window(img_it->second, w) >= 0) {
                                    matches++;
                                } else if (sw_it != archive_sheet_width.end()) {
                                    for (const auto &pair : sw_it->second) {
                                        if (texture_window_equal(pair.first, w) &&
                                            find_texture_window(img_it->second, pair.second) >= 0) {
                                            matches++;
                                            break;
                                        }
                                    }
                                }
                            }
                            const bool is_next = x == n + 1;
                            const size_t dist = x > n ? x - n : n - x;
                            if (matches > 0 &&
                                (matches > best_matches ||
                                 (matches == best_matches &&
                                  ((is_next && !best_next) || (is_next == best_next && dist < best_dist))))) {
                                best_matches = matches;
                                best_next = is_next;
                                best_dist = dist;
                                chosen_set = a.keys[x];
                                chosen_pairing = kPairingSameName;
                            }
                        }
                    }
                    if (!chosen_set.empty()) {
                        auto img_it = built_images.find(chosen_set);
                        if (img_it != built_images.end()) {
                            uint8_t bound_key[16];
                            key_bytes(chosen_set, bound_key);
                            std::vector<uint32_t> missing;
                            model_twin_bind(twin, bound_key, chosen_pairing, img_it->second.data(),
                                            img_it->second.size(), &missing);
                            auto sw_it = archive_sheet_width.find(chosen_set);
                            if (sw_it != archive_sheet_width.end() && !twin.bindings.empty()) {
                                ModelTwinBinding &bound = twin.bindings.back();
                                for (uint32_t mi : missing) {
                                    ModelTwinTexture *textures[2] = {&twin.materials[mi].texture,
                                                                     &twin.materials[mi].reflection};
                                    for (int k = 0; k < 2; k++) {
                                        TextureWindow w;
                                        if (!model_texture_window(*textures[k], w) ||
                                            bound.images[mi * 2 + k] != kModelTwinImageUnresolved)
                                            continue;
                                        for (const auto &pair : sw_it->second) {
                                            if (!texture_window_equal(pair.first, w))
                                                continue;
                                            const int64_t image = find_texture_window(img_it->second, pair.second);
                                            if (image < 0)
                                                break;
                                            bound.images[mi * 2 + k] = static_cast<uint32_t>(image);
                                            textures[k]->image = static_cast<uint32_t>(image);
                                            textures[k]->status = kModelTextureResolved;
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    std::vector<uint8_t> out;
                    if (!write_model_twin(twin, out, error)) {
                        report.notes.push_back(member + ": " + error);
                        continue;
                    }
                    r = add_entry(writer, a.keys[n], out.data(), out.size());
                    if (r != Z_OK)
                        break;
                    written[a.keys[n]] = true;
                    report.twins_written++;
                    report.model_twins++;
                    report.model_bytes += out.size();
                    report.materials += twin.materials.size();
                    report.windows += windows.size();
                }
            }
            /* The sets first, so that a model replaced beside its set is bound to the new one. */
            for (size_t n = 0; n < a.keys.size() && r == Z_OK && !scope.all(); n++) {
                const std::string member = a.path + "#" + std::to_string(n);
                const std::vector<uint8_t> &m = a.members[n];
                if (a.models[n]) {
                    size_t offset = 0, length = 0;
                    if (!a.set_keys[n].empty() && !has_twin(a.set_keys[n]) &&
                        embedded_set_span(m.data(), m.size(), offset, length))
                        inherit_set(member + kEmbeddedSetSuffix, m.data() + offset, length, true, a.set_keys[n]);
                } else if (!a.keys[n].empty() && !has_twin(a.keys[n]) && m.size() >= 16 &&
                           std::memcmp(m.data(), "XTX", 4) == 0) {
                    inherit_set(member, m.data(), scene_member_file_size(m), false, a.keys[n]);
                }
            }
            for (size_t n = 0; n < a.keys.size() && r == Z_OK && !scope.all(); n++)
                if (a.models[n] && !has_twin(a.keys[n]))
                    inherit_model(a.path + "#" + std::to_string(n), a.members[n], a.keys[n]);
            for (size_t n = 0; n < a.keys.size() && r == Z_OK; n++) {
                const std::string member = a.path + "#" + std::to_string(n);
                report.archive_members++;
                if (a.models[n]) {
                    report.archive_models++;
                    if (!has_twin(a.keys[n])) {
                        report.notes.push_back(member + ": a model whose twin is not in the pack");
                        continue;
                    }
                    add_path(member, a.keys[n]);
                    if (r == Z_OK && !a.set_keys[n].empty() && has_twin(a.set_keys[n]))
                        add_path(member + kEmbeddedSetSuffix, a.set_keys[n]);
                } else if (!a.keys[n].empty() && has_twin(a.keys[n])) {
                    add_path(member, a.keys[n]);
                }
            }
            std::vector<std::vector<uint8_t>>().swap(a.members);
            if (r != Z_OK)
                report.error = "cannot write the member paths of " + a.path;
            return r;
        });
    if (result == Z_ERROR_BUSY)
        report.error = "interrupted";
    return result;
}

/* The twins of the effect files (.esd and .esp): one per content key, with a path entry per
 * file and an entry by the lookup key of the file's bytes, which is how the run time finds
 * the twin of a file it has in memory. The first pass reads the scripts of every file for
 * the image pairs they name in the two shared packs, the second builds the twins. */
int add_effect_twins(const Source &source, const Scope &scope, ZpkWriter *writer, const ConvertOptions &options,
                     RenderPackReport &report, std::map<std::string, bool> &written) {
    unsigned threads = zgc::worker_threads(options.threads);
    struct EffectFile {
        std::string path;
        uint64_t index = 0, size = 0;
        bool effect = false;
        std::vector<EffectReference> references;
        /* The result of the second pass. */
        bool ok = false;
        std::string error;
        uint8_t key[16] = {};
        uint64_t lookup = 0;
        std::vector<uint8_t> twin;
        EffectTwinReport twin_report;
        uint32_t twin_images = 0;
        bool affected = false; /* its twin is built */
    };
    std::vector<EffectFile> files;
    uint64_t total_bytes = 0;
    bool any_changed = false;
    for (uint64_t index = 0, count = source.count(); index < count; index++) {
        std::string path;
        uint64_t size = 0;
        if (!source.info(index, path, size))
            continue;
        if (!ends_with(path, ".esd") && !ends_with(path, ".esp"))
            continue;
        EffectFile file;
        file.path = path;
        file.index = index;
        file.size = size;
        file.affected = scope.has(path);
        any_changed = any_changed || file.affected;
        total_bytes += size;
        files.push_back(std::move(file));
    }
    if (files.empty() || !any_changed)
        return Z_OK;
    /* The two shared packs take the pairs that the scripts of every file name in them. */
    for (EffectFile &f : files) {
        const std::string lower = lower_text(f.path);
        if (ends_with(lower, "\\esp\\default.esp") || ends_with(lower, "\\esp\\cf_def.esp"))
            f.affected = true;
    }
    std::sort(files.begin(), files.end(), [](const EffectFile &a, const EffectFile &b) { return a.path < b.path; });

    /* The pairs that the scripts of all files name in the common pack and in the field pack. */
    std::vector<EffectPair> common_pairs, field_pairs;
    int result = run_ordered(
        files.size(), threads, options.stop_requested,
        [&](size_t i) {
            EffectFile &f = files[i];
            std::vector<uint8_t> data;
            std::string error;
            if (!read_entry(source, f.index, kEffectSizeLimit, data, error) ||
                !is_effect_file(data.data(), data.size()))
                return;
            f.effect = true;
            effect_script_references(data.data(), data.size(), f.references);
        },
        [&](size_t i) {
            for (const EffectReference &r : files[i].references) {
                EffectList list = effect_reference_list(r.image);
                if (list != effect_reference_list(r.palette)) {
                    report.effect_pairs_refused++;
                    continue;
                }
                if (list == kEffectListCommon)
                    common_pairs.push_back({static_cast<uint8_t>(r.image), static_cast<uint8_t>(r.palette)});
                else if (list == kEffectListField)
                    field_pairs.push_back({static_cast<uint8_t>(r.image), static_cast<uint8_t>(r.palette)});
            }
            std::vector<EffectReference>().swap(files[i].references);
            return static_cast<int>(Z_OK);
        });
    if (result != Z_OK) {
        report.error = "interrupted";
        return Z_ERROR_BUSY;
    }

    uint64_t done_bytes = 0;
    result = run_ordered(
        files.size(), threads, options.stop_requested,
        [&](size_t i) {
            EffectFile &f = files[i];
            if (!f.effect || !f.affected)
                return;
            std::vector<uint8_t> data;
            if (!read_entry(source, f.index, kEffectSizeLimit, data, f.error))
                return;
            const std::string lower = lower_text(f.path);
            static const std::vector<EffectPair> none;
            const std::vector<EffectPair> &shared = ends_with(lower, "\\esp\\default.esp")  ? common_pairs
                                                    : ends_with(lower, "\\esp\\cf_def.esp") ? field_pairs
                                                                                            : none;
            content_key(data.data(), data.size(), f.key);
            f.lookup = effect_lookup_key(data.data(), data.size());
            f.ok = build_effect_twin(data.data(), data.size(), shared, f.twin, f.twin_report, f.error);
            if (f.ok && !f.twin.empty()) {
                const uint8_t *count = f.twin.data() + 28; /* the image count of the twin's header */
                f.twin_images = count[0] | count[1] << 8 | count[2] << 16 | static_cast<uint32_t>(count[3]) << 24;
            }
        },
        [&](size_t i) {
            EffectFile &f = files[i];
            done_bytes += f.size;
            if (options.progress)
                options.progress({"effect twins", f.path.c_str(), i + 1, files.size(), done_bytes, total_bytes});
            if (!f.effect || !f.affected)
                return static_cast<int>(Z_OK); /* the name table of the effects has the same extension */
            if (!f.ok) {
                report.notes.push_back(f.path + ": " + f.error);
                return static_cast<int>(Z_OK);
            }
            report.effect_files++;
            report.effect_images += f.twin_report.images;
            report.effect_palettes += f.twin_report.palettes;
            report.effect_images_from_scripts += f.twin_report.images_from_scripts;
            report.effect_images_from_names += f.twin_report.images_from_names;
            report.effect_images_guessed += f.twin_report.images_guessed;
            report.effect_images_failed += f.twin_report.failed.size();
            report.effect_pairs_refused += f.twin_report.pairs_refused;
            for (const std::string &why : f.twin_report.failed)
                report.notes.push_back(f.path + ": image " + why);
            if (f.twin.empty())
                return static_cast<int>(Z_OK);
            int r = Z_OK;
            std::string name = twin_entry_name(f.key);
            if (!written[name]) {
                r = add_entry(writer, name, f.twin.data(), f.twin.size());
                written[name] = true;
                report.twins_written++;
                report.effect_twins++;
                report.effect_twin_images += f.twin_images;
                report.effect_bytes += f.twin.size();
            }
            if (r == Z_OK) {
                r = zpk_writer_add(writer, (kTwinPathPrefix + f.path).c_str(), f.key, 16, 0, 0);
                report.paths_written++;
            }
            std::string lookup = kTwinPathPrefix + effect_lookup_name(f.lookup);
            if (r == Z_OK && !written[lookup]) {
                r = zpk_writer_add(writer, lookup.c_str(), f.key, 16, 0, 0);
                written[lookup] = true;
                report.paths_written++;
            }
            if (r != Z_OK)
                report.error = "cannot write the twin of " + f.path;
            std::vector<uint8_t>().swap(f.twin);
            return r;
        });
    if (result == Z_ERROR_BUSY)
        report.error = "interrupted";
    return result;
}

/* ---- The picture archives of the shooting game ----
 *
 * A .bxx file (NBXX) is a link container of two entries: the table of its pictures and one
 * texture set (an XTX file) whose uploads hold the pictures, 4-bit or 8-bit indices with the
 * palettes parked in the same texture. A .npr file (NLNK, version 2) is a container of such
 * archives. The picture table starts with a header of 0x30 bytes (the number of pictures at
 * +4 and the texture's width in units of 64 pixels for the 4, 8, 16 and 24-bit formats at
 * +0x10 to +0x1C) and has a record of 0x60 bytes for each picture: the bits per pixel at
 * +0x24, the rectangle at +0x2C (x, y, width, height) and the palette's block at +0x3C.
 * The texture is uploaded at the block 0x3800 of the original's texture memory, which is
 * the set's own block 0, so a picture's window has base block 0 and the palette block of
 * its record.
 *
 * The run time knows a set by its bytes, with a hash (x1_bxx_pictures.h) that this file
 * repeats. An entry "twin:bxx:<16 hexadecimal digits>" of the render pack names the twin
 * of the set. A set that several archives hold has the pictures of all of them. */

const uint32_t kBxxHeaderSize = 0x30, kBxxPictureSize = 0x60, kBxxMaxPictures = 256;
const uint64_t kBxxSizeLimit = 64u << 20;

uint32_t bxx_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}

/* The hash of the bytes of a texture set that names its twin: the file's size, then its
 * 64-bit words with a rotation after each, then the bytes of the rest. Zero when the bytes
 * are not a texture set. */
uint64_t bxx_set_hash(const uint8_t *xtx, size_t available) {
    if (available < 16 || xtx[0] != 'X' || xtx[1] != 'T' || xtx[2] != 'X' || xtx[3] != 0)
        return 0;
    const uint32_t size = bxx_u32(xtx + 4);
    if (size < 16 || size > available || size > (16u << 20))
        return 0;
    uint64_t hash = 0xCBF29CE484222325ull;
    hash = (hash ^ size) * 0x100000001B3ull;
    uint32_t i = 0;
    for (; i + 8 <= size; i += 8) {
        const uint64_t word = static_cast<uint64_t>(bxx_u32(xtx + i)) | static_cast<uint64_t>(bxx_u32(xtx + i + 4))
                                                                            << 32;
        hash = (hash ^ word) * 0x100000001B3ull;
        hash = (hash << 29) | (hash >> 35);
    }
    for (; i < size; i++)
        hash = (hash ^ xtx[i]) * 0x100000001B3ull;
    return hash;
}

/* The texture sets of the archives read so far, by hash. */
struct BxxSet {
    std::vector<uint8_t> xtx;
    std::vector<TextureWindow> windows;
    std::vector<std::string> names;
    std::vector<std::string> files; /* the files of the archives that hold it */
};

/* Adds the pictures of an NBXX container to the sets. */
bool bxx_add_archive(const uint8_t *data, size_t size, const std::string &name, const std::string &file,
                     std::map<uint64_t, BxxSet> &sets, std::string &error) {
    if (size < 0x28 || std::memcmp(data, "NBXX", 4) != 0) {
        error = "not a picture archive";
        return false;
    }
    const uint32_t offset_table = bxx_u32(data + 8), count = bxx_u32(data + 0x14);
    if (count != 2 || offset_table > size || size - offset_table < 8) {
        error = "a picture archive has two entries";
        return false;
    }
    const uint32_t info_at = bxx_u32(data + offset_table), set_at = bxx_u32(data + offset_table + 4);
    if (info_at > size || set_at > size || set_at < info_at || set_at - info_at < kBxxHeaderSize) {
        error = "the entries of the archive are outside it";
        return false;
    }
    const uint8_t *info = data + info_at;
    const uint32_t pictures = bxx_u32(info + 4);
    if (pictures > kBxxMaxPictures ||
        kBxxHeaderSize + static_cast<uint64_t>(pictures) * kBxxPictureSize > set_at - info_at) {
        error = "the picture table does not fit its entry";
        return false;
    }
    const uint64_t hash = bxx_set_hash(data + set_at, size - set_at);
    if (hash == 0) {
        error = "the second entry is not a texture set";
        return false;
    }
    BxxSet &set = sets[hash];
    if (set.xtx.empty())
        set.xtx.assign(data + set_at, data + set_at + bxx_u32(data + set_at + 4));
    set.names.push_back(name);
    set.files.push_back(file);
    const uint32_t widths[4] = {bxx_u32(info + 0x10), bxx_u32(info + 0x14), bxx_u32(info + 0x18), bxx_u32(info + 0x1C)};
    for (uint32_t i = 0; i < pictures; i++) {
        const uint8_t *record = info + kBxxHeaderSize + static_cast<size_t>(i) * kBxxPictureSize;
        const uint32_t bits = bxx_u32(record + 0x24);
        TextureWindow w;
        w.base_block = 0;
        w.x = bxx_u32(record + 0x2C);
        w.y = bxx_u32(record + 0x30);
        w.width = bxx_u32(record + 0x34);
        w.height = bxx_u32(record + 0x38);
        if (bits == 4) {
            w.pixel_format = kPixelFormatT4;
            w.buffer_width = widths[0];
            w.palette_block = bxx_u32(record + 0x3C);
        } else if (bits == 8) {
            w.pixel_format = kPixelFormatT8;
            w.buffer_width = widths[1];
            w.palette_block = bxx_u32(record + 0x3C);
        } else if (bits == 32) {
            w.pixel_format = kPixelFormatCt32;
            w.buffer_width = widths[3];
            w.palette_block = kTextureTwinNoPalette;
        } else {
            continue; /* no picture of the game has another depth */
        }
        set.windows.push_back(w);
    }
    return true;
}

/* The twins of the picture archives: one per texture set, with the entry that names it. */
int add_bxx_twins(const Source &source, const Scope &scope, ZpkWriter *writer, const ConvertOptions &options,
                  RenderPackReport &report, std::map<std::string, bool> &written) {
    std::map<uint64_t, BxxSet> sets;
    std::vector<std::pair<uint64_t, std::string>> files;
    bool any_changed = false;
    for (uint64_t index = 0, count = source.count(); index < count; index++) {
        std::string path;
        uint64_t size = 0;
        if (!source.info(index, path, size))
            continue;
        if (ends_with(path, ".bxx") || ends_with(path, ".npr")) {
            files.push_back({index, path});
            any_changed = any_changed || scope.has(path);
        }
    }
    if (!any_changed)
        return Z_OK;
    for (const auto &file : files) {
        if (options.stop_requested && options.stop_requested()) {
            report.error = "interrupted";
            return Z_ERROR_BUSY;
        }
        std::vector<uint8_t> data;
        std::string error;
        if (!read_entry(source, file.first, kBxxSizeLimit, data, error)) {
            report.notes.push_back(file.second + ": " + error);
            continue;
        }
        if (ends_with(file.second, ".bxx")) {
            report.bxx_archives++;
            if (!bxx_add_archive(data.data(), data.size(), file.second, file.second, sets, error))
                report.notes.push_back(file.second + ": " + error);
            continue;
        }
        /* A prepared archive: version 2, an offset for each entry and one more for the end. */
        if (data.size() < 0x20 || std::memcmp(data.data(), "NLNK", 4) != 0 || bxx_u32(data.data() + 0x10) != 2) {
            report.notes.push_back(file.second + ": not a prepared archive of version 2");
            continue;
        }
        const uint32_t names_at = bxx_u32(data.data() + 4), table_at = bxx_u32(data.data() + 8);
        const uint32_t entries = bxx_u32(data.data() + 0x14);
        if (table_at > data.size() || static_cast<uint64_t>(entries + 1) * 4 > data.size() - table_at ||
            static_cast<uint64_t>(names_at) + static_cast<uint64_t>(entries) * 0x20 > data.size()) {
            report.notes.push_back(file.second + ": the entry table is outside the file");
            continue;
        }
        for (uint32_t e = 0; e < entries; e++) {
            const uint32_t from = bxx_u32(data.data() + table_at + e * 4),
                           to = bxx_u32(data.data() + table_at + e * 4 + 4);
            const char *entry_name =
                reinterpret_cast<const char *>(data.data() + names_at + static_cast<size_t>(e) * 0x20);
            const std::string name = file.second + "#" + std::string(entry_name, strnlen(entry_name, 0x20));
            if (from > to || to > data.size()) {
                report.notes.push_back(name + ": the entry lies outside the file");
                continue;
            }
            report.bxx_archives++;
            if (!bxx_add_archive(data.data() + from, to - from, name, file.second, sets, error))
                report.notes.push_back(name + ": " + error);
        }
    }
    int result = Z_OK;
    for (auto &entry : sets) {
        if (result != Z_OK)
            break;
        BxxSet &set = entry.second;
        if (!scope.any(set.files))
            continue;
        sort_texture_windows(set.windows);
        std::vector<uint8_t> twin;
        std::string error;
        if (!build_texture_twin(set.xtx.data(), set.xtx.size(), set.windows.data(), set.windows.size(), twin, error)) {
            report.notes.push_back(set.names[0] + ": " + error);
            continue;
        }
        uint8_t key[16];
        content_key(set.xtx.data(), set.xtx.size(), key);
        const std::string name = twin_entry_name(key);
        if (!written[name]) {
            result = add_entry(writer, name, twin.data(), twin.size());
            written[name] = true;
            report.twins_written++;
        }
        if (result == Z_OK) {
            char lookup[40];
            std::snprintf(lookup, sizeof(lookup), "bxx:%016llx", static_cast<unsigned long long>(entry.first));
            result = zpk_writer_add(writer, (kTwinPathPrefix + std::string(lookup)).c_str(), key, 16, 0, 0);
            report.paths_written++;
        }
        report.bxx_set_twins++;
        report.bxx_images += set.windows.size();
        report.texture_bytes += twin.size();
        if (result != Z_OK)
            report.error = "cannot write the twin of " + set.names[0];
    }
    return result;
}

int add_font_twins(const Source &source, const Scope &scope, ZpkWriter *writer, const ConvertOptions &options,
                   RenderPackReport &report, std::map<std::string, bool> &written) {
    int result = Z_OK;
    uint64_t done = 0;
    const uint64_t total = sizeof(kFontPaths) / sizeof(kFontPaths[0]);
    std::vector<uint8_t> bytes, twin;
    for (const char *path : kFontPaths) {
        if (result != Z_OK)
            break;
        done++;
        if (options.stop_requested && options.stop_requested()) {
            report.error = "interrupted";
            result = Z_ERROR_BUSY;
            break;
        }
        int64_t index = source.find(path);
        std::string found;
        uint64_t size = 0;
        if (index < 0 || !source.info(static_cast<uint64_t>(index), found, size)) {
            report.sources_missing++;
            continue;
        }
        if (!scope.has(path))
            continue;
        if (options.progress)
            options.progress({"twins", path, done, total, done, total});
        if (!font_layout(static_cast<size_t>(size))) {
            report.notes.push_back(std::string(path) + ": the size is not that of a font file");
            continue;
        }
        bytes.resize(static_cast<size_t>(size));
        result = source.read(static_cast<uint64_t>(index), bytes.data(), bytes.size());
        if (result != Z_OK) {
            report.error = std::string("cannot read ") + path;
            break;
        }
        std::string why;
        if (!build_font_twin(bytes.data(), bytes.size(), twin, why)) {
            report.notes.push_back(std::string(path) + ": " + why);
            continue;
        }
        uint8_t key[16];
        content_key(bytes.data(), bytes.size(), key);
        std::string name = twin_entry_name(key);
        if (!written[name]) {
            result = zpk_writer_add(writer, name.c_str(), twin.data(), twin.size(), 0, 0);
            written[name] = true;
            report.twins_written++;
        }
        if (result == Z_OK) {
            result = zpk_writer_add(writer, (std::string(kTwinPathPrefix) + path).c_str(), key, sizeof(key), 0, 0);
            report.paths_written++;
        }
        if (result != Z_OK)
            report.error = std::string("cannot write the twin of ") + path;
    }
    return result;
}

/* Every kind of twin, in the order of the render pack. */
int build_twins(const Source &source, const Scope &scope, ZpkWriter *writer, const ConvertOptions &options,
                RenderPackReport &report, std::map<std::string, bool> &written) {
    std::map<std::string, std::vector<TextureWindow>> built_images;
    int result = add_font_twins(source, scope, writer, options, report, written);
    if (result == Z_OK)
        result = add_texture_and_model_twins(source, scope, writer, options, report, written, built_images);
    if (result == Z_OK)
        result = add_effect_twins(source, scope, writer, options, report, written);
    if (result == Z_OK)
        result = add_bxx_twins(source, scope, writer, options, report, written);
    if (result == Z_OK)
        result = add_archive_member_paths(source, scope, writer, options, report, written, built_images);
    return result;
}

} // namespace

void render_pack_identity(const uint8_t main_identity[16], uint8_t out[16]) {
    /* The identity names what the pack was built from and by which formats, not what it holds. */
    std::string text = render_manifest_text(main_identity, 0, 0);
    XXH128_canonical_t identity;
    XXH128_canonicalFromHash(&identity, XXH3_128bits(text.data(), text.size()));
    std::memcpy(out, identity.digest, 16);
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

    std::map<std::string, bool> written; /* twin names in the pack */
    int result = build_twins(PackSource(main_pack), Scope(), writer, options, report, written);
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
        report.error = "cannot write " + report.pack_path;
        return result;
    }
    result = zpk_writer_finish(writer);
    if (result != Z_OK)
        report.error = "cannot finish " + report.pack_path;
    return result;
}

namespace {

/* The faces that the game draws with the set of another body, as the resource tables of
 * src/main/res_get_path.c give them. A character's body model and its face model are named
 * by one selector: the body by the name the alias tables list for it (after the comma of a
 * "+face,body" entry), the face by the face table x1_faceTbl, which maps the selector to the
 * one whose name gives the face, "<name>_face.lex". The face is drawn with the texture set
 * of the body. The pairs where the face is "<body>_face.lex" itself are left out: the
 * pairing by name already gives them. Lowercase, face first. */
const char *const kFaceCostumes[][2] = {
    {"data\\char\\npc\\albelt_h_face.lex", "data\\char\\npc\\albelt2_h.xtx"},
    {"data\\char\\npc\\allen_face.lex", "data\\char\\npc\\allen1.xtx"},
    {"data\\char\\npc\\andrew_face.lex", "data\\char\\npc\\andrew1.xtx"},
    {"data\\char\\npc\\andrew_face.lex", "data\\char\\npc\\andrew2.xtx"},
    {"data\\char\\npc\\andrew_face.lex", "data\\char\\npc\\andrew3.xtx"},
    {"data\\char\\npc\\andrew_face.lex", "data\\char\\npc\\andrew4.xtx"},
    {"data\\char\\npc\\andrew_face.lex", "data\\char\\npc\\andrew5.xtx"},
    {"data\\char\\npc\\andrew_face.lex", "data\\char\\npc\\andrew6.xtx"},
    {"data\\char\\npc\\andrew_face.lex", "data\\char\\npc\\andrew7.xtx"},
    {"data\\char\\npc\\andrew_face.lex", "data\\char\\npc\\andrew8.xtx"},
    {"data\\char\\npc\\andrew_h_face.lex", "data\\char\\npc\\andrew.xtx"},
    {"data\\char\\npc\\andrew_h_face.lex", "data\\char\\npc\\andrew1.xtx"},
    {"data\\char\\npc\\andrew_h_face.lex", "data\\char\\npc\\andrew2.xtx"},
    {"data\\char\\npc\\andrew_h_face.lex", "data\\char\\npc\\andrew3.xtx"},
    {"data\\char\\npc\\andrew_h_face.lex", "data\\char\\npc\\andrew4.xtx"},
    {"data\\char\\npc\\andrew_h_face.lex", "data\\char\\npc\\andrew5.xtx"},
    {"data\\char\\npc\\andrew_h_face.lex", "data\\char\\npc\\andrew6.xtx"},
    {"data\\char\\npc\\andrew_h_face.lex", "data\\char\\npc\\andrew9.xtx"},
    {"data\\char\\npc\\cecilia1_face.lex", "data\\char\\npc\\cath1.xtx"},
    {"data\\char\\npc\\hammer_h_face.lex", "data\\char\\npc\\hammer.xtx"},
    {"data\\char\\npc\\joachim_face.lex", "data\\char\\npc\\joachim1.xtx"},
    {"data\\char\\npc\\kebin1_face.lex", "data\\char\\npc\\kebin.xtx"},
    {"data\\char\\npc\\kebin1_face.lex", "data\\char\\npc\\kebin2.xtx"},
    {"data\\char\\npc\\matehws_face.lex", "data\\char\\npc\\matehws1.xtx"},
    {"data\\char\\npc\\matehws_h_face.lex", "data\\char\\npc\\matehws.xtx"},
    {"data\\char\\npc\\tonny_h_face.lex", "data\\char\\npc\\tonny.xtx"},
    {"data\\char\\npc\\van_face.lex", "data\\char\\ppl\\kancho.xtx"},
    {"data\\char\\npc\\virgil1_face.lex", "data\\char\\npc\\virgil.xtx"},
    {"data\\char\\npc\\virgil1_face.lex", "data\\char\\npc\\virgil2.xtx"},
    {"data\\char\\npc\\virgil1_face.lex", "data\\char\\npc\\virgil3.xtx"},
    {"data\\char\\npc\\virgil1_face.lex", "data\\char\\npc\\virgil4.xtx"},
    {"data\\char\\npc\\virgil4_h_face.lex", "data\\char\\npc\\virgil1_h.xtx"},
    {"data\\char\\npc\\virgil4_h_face.lex", "data\\char\\npc\\virgil3_h.xtx"},
    {"data\\char\\npc\\virgil4_h_face.lex", "data\\char\\npc\\virgil_h.xtx"},
    {"data\\char\\pc\\chaos_face.lex", "data\\char\\pc\\chaos1.xtx"},
    {"data\\char\\pc\\chaos_face.lex", "data\\char\\pc\\chaos2.xtx"},
    {"data\\char\\pc\\jr_face.lex", "data\\char\\npc\\albelt1.xtx"},
    {"data\\char\\pc\\jr_face.lex", "data\\char\\npc\\gaignun1.xtx"},
    {"data\\char\\pc\\jr_face.lex", "data\\char\\pc\\jr1.xtx"},
    {"data\\char\\pc\\jr_face.lex", "data\\char\\pc\\jr2.xtx"},
    {"data\\char\\pc\\jr_face.lex", "data\\char\\pc\\jr3.xtx"},
    {"data\\char\\pc\\jr_face.lex", "data\\char\\pc\\jr4.xtx"},
    {"data\\char\\pc\\jr_h_face.lex", "data\\char\\pc\\jr1_h.xtx"},
    {"data\\char\\pc\\kosmos_face.lex", "data\\char\\pc\\kosmos1.xtx"},
    {"data\\char\\pc\\kosmos_face.lex", "data\\char\\pc\\kosmos2.xtx"},
    {"data\\char\\pc\\kosmos_face.lex", "data\\char\\pc\\kosmos3.xtx"},
    {"data\\char\\pc\\kosmos_face.lex", "data\\char\\pc\\kosmos5.xtx"},
    {"data\\char\\pc\\kosmos_h1_face.lex", "data\\char\\pc\\kosmos_h5.xtx"},
    {"data\\char\\pc\\kosmos_h_face.lex", "data\\char\\pc\\kosmos_h1.xtx"},
    {"data\\char\\pc\\kosmos_h_face.lex", "data\\char\\pc\\kosmos_h2.xtx"},
    {"data\\char\\pc\\kosmos_h_face.lex", "data\\char\\pc\\kosmos_h3.xtx"},
    {"data\\char\\pc\\kosmos_h_face.lex", "data\\char\\pc\\kosmos_h4.xtx"},
    {"data\\char\\pc\\kosmos_h_face.lex", "data\\char\\pc\\kosmos_h6.xtx"},
    {"data\\char\\pc\\momo_face.lex", "data\\char\\pc\\momo1.xtx"},
    {"data\\char\\pc\\momo_face.lex", "data\\char\\pc\\momo2.xtx"},
    {"data\\char\\pc\\momo_face.lex", "data\\char\\pc\\momo3.xtx"},
    {"data\\char\\pc\\momo_face.lex", "data\\char\\pc\\momo4.xtx"},
    {"data\\char\\pc\\momo_face.lex", "data\\char\\pc\\momo5.xtx"},
    {"data\\char\\pc\\momo_face.lex", "data\\char\\pc\\momo6.xtx"},
    {"data\\char\\pc\\momo_h_face.lex", "data\\char\\pc\\momo5_h.xtx"},
    {"data\\char\\pc\\shion_face.lex", "data\\char\\pc\\shion1.xtx"},
    {"data\\char\\pc\\shion_face.lex", "data\\char\\pc\\shion2.xtx"},
    {"data\\char\\pc\\shion_face.lex", "data\\char\\pc\\shion3.xtx"},
    {"data\\char\\pc\\shion_face.lex", "data\\char\\pc\\shion4.xtx"},
    {"data\\char\\pc\\shion_face.lex", "data\\char\\pc\\shion5.xtx"},
    {"data\\char\\pc\\shion_h_face.lex", "data\\char\\pc\\shion1_h.xtx"},
    {"data\\char\\pc\\shion_h_face.lex", "data\\char\\pc\\shion2_h.xtx"},
    {"data\\char\\pc\\shion_h_face.lex", "data\\char\\pc\\shion3_h.xtx"},
    {"data\\char\\pc\\shion_h_face.lex", "data\\char\\pc\\shion4_h.xtx"},
    {"data\\char\\pc\\shion_h_face.lex", "data\\char\\pc\\shion5_h.xtx"},
    {"data\\char\\pc\\shion_h_face.lex", "data\\char\\pc\\shion6_h.xtx"},
    {"data\\char\\pc\\ziggy_face.lex", "data\\char\\pc\\ziggy1.xtx"},
    {"data\\char\\ppl\\ass_m2_face.lex", "data\\char\\ppl\\ass_m3.xtx"},
    {"data\\char\\ppl\\breal_m_face.lex", "data\\char\\ppl\\breal_m1.xtx"},
    {"data\\char\\ppl\\breal_m_face.lex", "data\\char\\ppl\\breal_m2.xtx"},
    {"data\\char\\ppl\\breal_m_face.lex", "data\\char\\ppl\\breal_m3.xtx"},
    {"data\\char\\ppl\\breal_m_face.lex", "data\\char\\ppl\\breal_m4.xtx"},
    {"data\\char\\ppl\\breal_w_face.lex", "data\\char\\ppl\\breal_w1.xtx"},
    {"data\\char\\ppl\\commi3_face.lex", "data\\char\\ppl\\ass_m.xtx"},
    {"data\\char\\ppl\\commi3_face.lex", "data\\char\\ppl\\ass_m4.xtx"},
    {"data\\char\\ppl\\commi4_face.lex", "data\\char\\ppl\\ass_m1.xtx"},
    {"data\\char\\ppl\\commi_face.lex", "data\\char\\ppl\\eng_off.xtx"},
    {"data\\char\\ppl\\gove_m_face.lex", "data\\char\\ppl\\gove_m1.xtx"},
    {"data\\char\\ppl\\gove_m_face.lex", "data\\char\\ppl\\gove_m2.xtx"},
    {"data\\char\\ppl\\real_m_face.lex", "data\\char\\ppl\\real_m1.xtx"},
    {"data\\char\\ppl\\real_m_face.lex", "data\\char\\ppl\\real_m2.xtx"},
    {"data\\char\\ppl\\real_w_face.lex", "data\\char\\ppl\\gove_w.xtx"},
    {"data\\char\\ppl\\real_w_face.lex", "data\\char\\ppl\\gove_w1.xtx"},
    {"data\\char\\ppl\\real_w_face.lex", "data\\char\\ppl\\gove_w2.xtx"},
    {"data\\char\\ppl\\real_w_face.lex", "data\\char\\ppl\\real_w1.xtx"},
    {"data\\char\\ppl\\real_w_face.lex", "data\\char\\ppl\\real_w2.xtx"},
    {"data\\char\\ppl\\vec_m_face.lex", "data\\char\\ppl\\du2.xtx"},
    {"data\\char\\ppl\\vec_w_face.lex", "data\\char\\ppl\\vec_w1.xtx"},
};

} // namespace

std::vector<std::string> face_body_sets(const std::string &model_path, const std::map<std::string, std::string> &sets) {
    std::vector<std::string> found;
    const std::string lower = lower_text(model_path);
    for (const auto &pair : kFaceCostumes) {
        if (lower != pair[0])
            continue;
        auto set = sets.find(pair[1]);
        if (set != sets.end())
            found.push_back(set->second);
    }
    std::sort(found.begin(), found.end());
    return found;
}

namespace {

/* The models of a card face and the chain of card pictures they are drawn with (ov10
 * card_fread.h: CARD_MODEL_FACE, CARD_MODEL_FRAME and CARD_TEXTURE, set k of the chain for
 * card k). Lowercase. */
const char *const kCardPictureChain = "data\\carddata\\cardgrap.bin";
const char *const kCardPictureModels[] = {"data\\carddata\\name.lex", "data\\carddata\\cardgrap.lex"};

} // namespace

std::vector<std::string> card_picture_sets(const std::string &model_path,
                                           const std::map<std::string, std::string> &sets) {
    std::vector<std::string> found;
    const std::string lower = lower_text(model_path);
    bool picture_model = false;
    for (const char *name : kCardPictureModels)
        picture_model |= lower == name;
    if (!picture_model)
        return found;
    for (int k = 0;; k++) {
        auto set = sets.find(std::string(kCardPictureChain) + "#" + std::to_string(k));
        if (set == sets.end())
            break;
        found.push_back(set->second);
    }
    return found;
}

bool is_stage_file(const std::string &path) {
    const std::string lower = lower_text(path);
    const std::string directory = kStageDirectory;
    return lower.size() > directory.size() + 4 && lower.compare(0, directory.size(), directory) == 0 &&
           lower.find('\\', directory.size()) == std::string::npos && ends_with(lower, ".bin");
}

bool stage_member_span(const uint8_t *data, size_t size, int member, size_t &offset, size_t &length) {
    const size_t kHeader = 0x20;
    if (!data || size < kHeader || member < kStageModel || member > kStageCamera)
        return false;
    auto word = [&](size_t at) {
        return static_cast<uint64_t>(data[at]) | static_cast<uint64_t>(data[at + 1]) << 8 |
               static_cast<uint64_t>(data[at + 2]) << 16 | static_cast<uint64_t>(data[at + 3]) << 24;
    };
    const uint64_t bounds[4] = {word(0x08), word(0x0C), word(0x10), size};
    if (word(0) != 3 || bounds[0] < kHeader)
        return false;
    /* Each member at least as long as a header word of its own. */
    for (int i = 0; i < 3; i++)
        if (bounds[i] + 16 > bounds[i + 1])
            return false;
    if (std::memcmp(data + bounds[0], "lex", 4) != 0 || std::memcmp(data + bounds[1], "XTX", 4) != 0)
        return false;
    offset = static_cast<size_t>(bounds[member]);
    length = static_cast<size_t>(bounds[member + 1] - bounds[member]);
    return true;
}

std::string stage_member_path(const std::string &stage_path, int member) {
    return stage_path + "#" + std::to_string(member);
}

bool is_card_path(const std::string &path) {
    const std::string lower = lower_text(path);
    const std::string directory = kCardDirectory;
    return lower.compare(0, directory.size(), directory) == 0;
}

bool is_card_chain_file(const std::string &path) {
    return is_card_path(path) && ends_with(lower_text(path), ".bin");
}

bool card_chain_member_span(const uint8_t *data, size_t size, int member, size_t &offset, size_t &length) {
    size_t at = 0;
    for (int k = 0; data && member >= 0; k++) {
        if (size - at < 16 || std::memcmp(data + at, "XTX", 4) != 0)
            return false;
        const uint64_t set_size = static_cast<uint64_t>(data[at + 4]) | static_cast<uint64_t>(data[at + 5]) << 8 |
                                  static_cast<uint64_t>(data[at + 6]) << 16 | static_cast<uint64_t>(data[at + 7]) << 24;
        if (set_size < 16 || set_size > size - at)
            return false;
        if (k == member) {
            offset = at;
            length = static_cast<size_t>(set_size);
            return true;
        }
        at += static_cast<size_t>(set_size);
    }
    return false;
}

bool is_link_model_file(const std::string &path) {
    const std::string lower = lower_text(path);
    const std::string directory = "data\\nisimori\\";
    return lower.compare(0, directory.size(), directory) == 0 && ends_with(lower, ".rbg");
}

bool link_entries(const uint8_t *data, size_t size, std::vector<LinkEntry> &entries) {
    const size_t kHeader = 0x20, kName = 0x20;
    entries.clear();
    if (!data || size < kHeader)
        return false;
    auto word = [&](size_t at) {
        return static_cast<uint64_t>(data[at]) | static_cast<uint64_t>(data[at + 1]) << 8 |
               static_cast<uint64_t>(data[at + 2]) << 16 | static_cast<uint64_t>(data[at + 3]) << 24;
    };
    const uint64_t names = word(4), table = word(8), version = word(0x10), count = word(0x14);
    const uint64_t offsets = version >= 2 ? count + 1 : count;
    if (count == 0 || count > 4096 || names < kHeader || names + count * kName > size || table < kHeader ||
        table + offsets * 4 > size)
        return false;
    std::vector<uint64_t> starts;
    for (uint64_t i = 0; i < count; i++) {
        const uint64_t at = word(static_cast<size_t>(table + i * 4));
        if (at < table + offsets * 4 || at >= size)
            return false;
        starts.push_back(at);
    }
    std::vector<uint64_t> sorted = starts;
    sorted.push_back(size);
    std::sort(sorted.begin(), sorted.end());
    for (uint64_t i = 0; i < count; i++) {
        LinkEntry e;
        const char *name = reinterpret_cast<const char *>(data + names + i * kName);
        e.name.assign(name, strnlen(name, kName));
        e.offset = static_cast<size_t>(starts[i]);
        /* The entry ends where the next entry of the file begins. */
        const uint64_t end = *std::upper_bound(sorted.begin(), sorted.end(), starts[i]);
        e.length = static_cast<size_t>(end - starts[i]);
        entries.push_back(std::move(e));
    }
    return true;
}

int card_chain_member_count(const uint8_t *data, size_t size) {
    size_t offset = 0, length = 0;
    int count = 0;
    while (card_chain_member_span(data, size, count, offset, length))
        count++;
    return count;
}

ModelSetPairing pair_model_with_set(const std::string &model_path, bool has_embedded_set,
                                    const std::map<std::string, std::string> &sets) {
    ModelSetPairing pairing;
    if (has_embedded_set) {
        pairing.kind = kPairingEmbedded;
        pairing.set_path = model_path + kEmbeddedSetSuffix;
        return pairing;
    }
    const std::string stage_model = "#" + std::to_string(kStageModel);
    if (ends_with(model_path, stage_model.c_str())) {
        const std::string pack = model_path.substr(0, model_path.size() - stage_model.size());
        if (is_stage_file(pack) || is_packed_weapon_twin_file(pack)) {
            auto found = sets.find(lower_text(stage_member_path(pack, kStageTextures)));
            if (found != sets.end()) {
                pairing.kind = kPairingSameName;
                pairing.set_path = found->second;
            }
            return pairing;
        }
    }
    if (!ends_with(model_path, ".lex"))
        return pairing;
    const std::string stem = lower_text(model_path.substr(0, model_path.size() - 4));
    const size_t separator = stem.find_last_of('\\');
    const size_t name_start = separator == std::string::npos ? 0 : separator + 1;
    auto find = [&](const std::string &set_stem, uint32_t kind) {
        auto found = sets.find(set_stem + ".xtx");
        if (found == sets.end())
            return false;
        pairing.kind = kind;
        pairing.set_path = found->second;
        return true;
    };
    if (find(stem, kPairingSameName))
        return pairing;
    const std::string face = "_face";
    if (stem.size() - name_start > face.size() && stem.compare(stem.size() - face.size(), face.size(), face) == 0 &&
        find(stem.substr(0, stem.size() - face.size()), kPairingBody))
        return pairing;
    for (size_t length = stem.size() - 1; length > name_start; length--)
        if (find(stem.substr(0, length), kPairingPrefix))
            return pairing;
    return pairing;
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
    std::map<std::string, bool> written;
    Scope scope;
    scope.changed = &changed_set;
    int result = build_twins(ViewSource(files, main_pack, changed_set), scope, writer, options, report, written);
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
    /* The game has one disc. The boot program's name tells it from the discs of other games. */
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
    result = convert_main_pack(disc, options, report);
    for (const std::string &note : report.notes)
        zlog_write(zlog_channel("convert"), ZLOG_WARN, "%s", note.c_str());
    job->files_written = report.files_written;
    job->files_resumed = report.files_resumed;
    job->pack_count = 0;
    if (result == Z_OK)
        copy_text(job->packs[job->pack_count++], sizeof(job->packs[0]), report.pack_path);
    else
        copy_text(job->error, sizeof(job->error), report.error);
    return result;
}

uint64_t game_bytes_done(ZdDisc *, const char *folder) {
    return zgc::pack_file_bytes(std::string(folder) + "/main.zpk.part");
}

int game_build_render_pack(ZGameConvertJob *job) {
    ConvertOptions options;
    job_options(job, options, "render");
    RenderPackReport report;
    int result = build_render_pack(std::string(job->folder) + "/main.zpk", options, report);
    for (const std::string &note : report.notes)
        zlog_write(zlog_channel("convert"), ZLOG_DEBUG, "no twin: %s", note.c_str());
    job->pack_count = 0;
    if (result == Z_OK)
        copy_text(job->packs[job->pack_count++], sizeof(job->packs[0]), report.pack_path);
    else
        copy_text(job->error, sizeof(job->error), report.error);
    return result;
}

int game_data_identity(const char *folder, ZGameDataIdentity *out) {
    *out = ZGameDataIdentity{};
    const std::string manifest = zgc::pack_manifest(std::string(folder) + "/main.zpk");
    if (manifest.empty())
        return Z_ERROR_NOT_FOUND;
    /* A pack written before its manifest named the program names the boot program. */
    std::string program = zgc::manifest_value(manifest, "program");
    if (program.empty()) {
        const zgc::Release *release = find_release(zgc::manifest_value(manifest, "boot_file").c_str());
        program = release ? release->program : "";
    }
    std::string variant = zgc::manifest_value(manifest, "data_set");
    copy_text(out->program, sizeof(out->program), program);
    copy_text(out->variant, sizeof(out->variant), variant == "unknown" ? "" : variant);
    out->supported = program_played(program);
    return Z_OK;
}

bool game_render_pack_current(const char *folder) {
    int error = 0;
    ZpkPack *main_pack = zpk_open((std::string(folder) + "/main.zpk").c_str(), &error);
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

} // namespace

} // namespace x1

extern "C" const ZGameConverter x1_game_converter = {
    x1::game_identify,      x1::game_convert_disc, x1::game_build_render_pack, x1::game_render_pack_current,
    x1::game_data_identity, x1::game_bytes_done,
};
