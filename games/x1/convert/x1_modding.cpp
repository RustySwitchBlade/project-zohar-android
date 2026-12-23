/* Episode I's hooks for mods (zgame.h, ZGameModding): the containers whose members a mod may
 * replace one by one, and the twins of the files that mods change.
 *
 * The containers, each a list of members that the game reads by their places:
 *
 *   data\scene\*.a            scene archives: an offset archive (engine/zgc_container.h) whose
 *                              members may be packed. The loader (res_get_path.c, next_arc_size)
 *                              expands a member that starts with the packed header and copies
 *                              any other, so a new member is stored as it is
 *   data\yamamoto\map\*.bin   battle stage files: the stage model, its texture set and the
 *                              camera block (stage_member_span), at the offsets of the header
 *   data\carddata\*.bin        card set chains: texture sets back to back (card_chain_member_span)
 *   data\nisimori\*.rbg        background containers of the shooting game (link_entries), each
 *                              entry at a multiple of 0x800 bytes after the first
 *   *.esd, *.esp               effect files: chunk lists (engine/zgc_container.h)
 *
 * Member n is the n-th of the file in that order, from 0, which is also the n of the twin entries
 * twin:<path>#<n> of the scene archives, the stage files, the card set chains and the background
 * containers. */
#include "x1_convert.h"
#include "x1_sound_forms.h"
#include "x1_model_forms.h"
#include "x1_table_forms.h"
#include "x1_text_forms.h"

#include "x1_font_twin.h"

#include "engine/zgc_container.h"
#include "engine/zgc_glyph_patch.h"
#include "zohar/zgame.h"

#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace x1 {

namespace {

std::string lower_text(std::string text) {
    for (char &c : text)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return text;
}

bool ends_with(const std::string &text, const char *suffix) {
    const size_t n = std::strlen(suffix);
    return text.size() >= n && text.compare(text.size() - n, n, suffix) == 0;
}

uint32_t get_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}

void put_u32(uint8_t *p, uint64_t value) {
    for (int i = 0; i < 4; i++)
        p[i] = static_cast<uint8_t>(value >> (8 * i));
}

enum class Kind { None, SceneArchive, Stage, CardChain, Link, Effect };

Kind container_kind(const std::string &path) {
    const std::string lower = lower_text(path);
    if (lower.rfind("data\\scene\\", 0) == 0 && ends_with(lower, ".a"))
        return Kind::SceneArchive;
    if (is_stage_file(path))
        return Kind::Stage;
    if (is_card_chain_file(path))
        return Kind::CardChain;
    if (is_link_model_file(path))
        return Kind::Link;
    if (ends_with(lower, ".esd") || ends_with(lower, ".esp"))
        return Kind::Effect;
    return Kind::None;
}

const zgc::ArchiveLayout kSceneArchive = {zgc::ArchiveDataStart::After64, true, 64};

/* A container's members as they are stored: their places in the file. The bytes before the first
 * member and after the last are kept as they are by a join. */
struct Spans {
    std::vector<size_t> offset, length;
};

bool stage_spans(const uint8_t *data, size_t size, Spans &spans) {
    for (int member = kStageModel; member <= kStageCamera; member++) {
        size_t offset = 0, length = 0;
        if (!stage_member_span(data, size, member, offset, length))
            return false;
        spans.offset.push_back(offset);
        spans.length.push_back(length);
    }
    return true;
}

bool card_spans(const uint8_t *data, size_t size, Spans &spans) {
    size_t offset = 0, length = 0;
    for (int k = 0; card_chain_member_span(data, size, k, offset, length); k++) {
        spans.offset.push_back(offset);
        spans.length.push_back(length);
    }
    return !spans.offset.empty();
}

/* The entries of a background container in the order of its table, which is the order of the
 * file in every container of the game. */
bool link_spans(const uint8_t *data, size_t size, Spans &spans) {
    std::vector<LinkEntry> entries;
    if (!link_entries(data, size, entries))
        return false;
    for (size_t k = 0; k < entries.size(); k++) {
        if (k > 0 && entries[k].offset != spans.offset[k - 1] + spans.length[k - 1])
            return false;
        spans.offset.push_back(entries[k].offset);
        spans.length.push_back(entries[k].length);
    }
    return true;
}

bool spans_of(Kind kind, const uint8_t *data, size_t size, Spans &spans) {
    switch (kind) {
    case Kind::Stage: return stage_spans(data, size, spans);
    case Kind::CardChain: return card_spans(data, size, spans);
    case Kind::Link: return link_spans(data, size, spans);
    default: return false;
    }
}

bool split(Kind kind, const uint8_t *data, size_t size, std::vector<std::vector<uint8_t>> &members,
           std::string &error) {
    if (kind == Kind::SceneArchive)
        return zgc::archive_split(data, size, kSceneArchive, members, error);
    if (kind == Kind::Effect)
        return zgc::chunk_list_split(data, size, members, error);
    Spans spans;
    if (!spans_of(kind, data, size, spans)) {
        error = kind == Kind::Stage       ? "the header of the stage file does not describe its members"
                : kind == Kind::CardChain ? "the file is not a chain of texture sets"
                                          : "the tables of the background container do not describe its entries";
        return false;
    }
    members.clear();
    for (size_t k = 0; k < spans.offset.size(); k++)
        members.emplace_back(data + spans.offset[k], data + spans.offset[k] + spans.length[k]);
    return true;
}

/* Joins the members of a stage file, a card set chain or a background container: the members
 * one after the other from where the first was, a new one padded with zeros to the container's
 * step, then the header's offsets and sizes written again. */
bool join_spans(Kind kind, const uint8_t *original, size_t size, const std::vector<zgc::MemberBytes> &members,
                std::vector<uint8_t> &out, std::string &error) {
    Spans spans;
    if (!spans_of(kind, original, size, spans)) {
        error = "the file does not describe its members";
        return false;
    }
    if (members.size() != spans.offset.size()) {
        error =
            "the file has " + std::to_string(spans.offset.size()) + " members, not " + std::to_string(members.size());
        return false;
    }
    const size_t step = kind == Kind::Link ? 0x800 : 16;
    const size_t first = spans.offset[0];
    const size_t last_end = spans.offset.back() + spans.length.back();
    out.assign(original, original + first);
    std::vector<size_t> starts;
    for (size_t k = 0; k < members.size(); k++) {
        const zgc::MemberBytes &m = members[k];
        starts.push_back(out.size());
        if (m.size == spans.length[k] && std::memcmp(m.data, original + spans.offset[k], m.size) == 0) {
            out.insert(out.end(), m.data, m.data + m.size);
            continue;
        }
        const char *magic = kind == Kind::CardChain                      ? "XTX"
                            : kind == Kind::Stage && k == kStageModel    ? "lex"
                            : kind == Kind::Stage && k == kStageTextures ? "XTX"
                                                                         : nullptr;
        if (magic && (m.size < 16 || std::memcmp(m.data, magic, 4) != 0)) {
            error = "member " + std::to_string(k) + " is not a " +
                    (std::strcmp(magic, "lex") == 0 ? "model" : "texture set");
            return false;
        }
        out.insert(out.end(), m.data, m.data + m.size);
        out.resize(first + (out.size() - first + step - 1) / step * step, 0);
        /* A texture set of a chain states its own size, which is where the next one starts. */
        if (kind == Kind::CardChain)
            put_u32(out.data() + starts.back() + 4, out.size() - starts.back());
    }
    out.insert(out.end(), original + last_end, original + size);
    if (out.size() > 0xFFFFFFFFu) {
        error = "the file grows past 4 GiB";
        return false;
    }
    if (kind == Kind::Stage) {
        put_u32(out.data() + 4, out.size());
        for (int k = 0; k < 3; k++)
            put_u32(out.data() + 8 + static_cast<size_t>(k) * 4, starts[static_cast<size_t>(k)]);
    } else if (kind == Kind::Link) {
        const size_t table = get_u32(original + 8);
        for (size_t k = 0; k < starts.size(); k++)
            put_u32(out.data() + table + k * 4, starts[k]);
        if (get_u32(original + 0x10) >= 2)
            put_u32(out.data() + table + starts.size() * 4, out.size() - (size - last_end));
    }
    return true;
}

bool join(Kind kind, const uint8_t *original, size_t size, const std::vector<zgc::MemberBytes> &members,
          std::vector<uint8_t> &out, std::string &error) {
    if (kind == Kind::SceneArchive)
        return zgc::archive_join(original, size, kSceneArchive, members, out, error);
    if (kind == Kind::Effect)
        return zgc::chunk_list_join(original, size, members, out, error);
    return join_spans(kind, original, size, members, out, error);
}

void copy_error(char *out, size_t size, const std::string &text) {
    if (out && size)
        std::snprintf(out, size, "%s", text.c_str());
}

bool hook_is_container(const char *path) {
    return path && container_kind(path) != Kind::None;
}

int hook_split(const char *path, const void *data, size_t size,
               void (*member)(void *user, int index, const void *data, size_t size), void *user, char *error,
               size_t error_size) {
    const Kind kind = path ? container_kind(path) : Kind::None;
    if (kind == Kind::None || !data) {
        copy_error(error, error_size, "not a container");
        return Z_ERROR_INVALID_ARGUMENT;
    }
    std::vector<std::vector<uint8_t>> members;
    std::string why;
    if (!split(kind, static_cast<const uint8_t *>(data), size, members, why)) {
        copy_error(error, error_size, why);
        return Z_ERROR_FORMAT;
    }
    for (size_t k = 0; k < members.size(); k++)
        member(user, static_cast<int>(k), members[k].data(), members[k].size());
    return static_cast<int>(members.size());
}

int hook_join(const char *path, const void *original, size_t size, const ZGameBytes *members, int count,
              void (*out)(void *user, const void *data, size_t size), void *user, char *error, size_t error_size) {
    const Kind kind = path ? container_kind(path) : Kind::None;
    if (kind == Kind::None || !original || count < 0 || (count > 0 && !members)) {
        copy_error(error, error_size, "not a container");
        return Z_ERROR_INVALID_ARGUMENT;
    }
    std::vector<zgc::MemberBytes> list;
    for (int k = 0; k < count; k++)
        list.push_back({static_cast<const uint8_t *>(members[k].data), members[k].size});
    std::vector<uint8_t> bytes;
    std::string why;
    if (!join(kind, static_cast<const uint8_t *>(original), size, list, bytes, why)) {
        copy_error(error, error_size, why);
        return Z_ERROR_FORMAT;
    }
    out(user, bytes.data(), bytes.size());
    return Z_OK;
}

bool hook_feeds_twins(const char *path) {
    if (!path)
        return false;
    const std::string lower = lower_text(path);
    return container_kind(path) != Kind::None || ends_with(lower, ".lex") || ends_with(lower, ".xtx") ||
           ends_with(lower, ".bxx") || ends_with(lower, ".npr") || lower == "data\\font0.tex" ||
           lower == "data\\font1.tex";
}

int hook_build_twins(ZGameTwinJob *job) {
    if (!job || !job->files || !job->main_pack || !job->writer)
        return Z_ERROR_INVALID_ARGUMENT;
    ConvertOptions options;
    if (job->progress)
        options.progress = [job](const ConvertProgress &p) {
            ZGameConvertProgress out = {p.stage, p.current, p.files_done, p.files_total, p.bytes_done, p.bytes_total};
            job->progress(job->user, &out);
        };
    if (job->stop_requested)
        options.stop_requested = [job]() { return job->stop_requested(job->user); };
    std::vector<std::string> changed;
    for (int i = 0; i < job->changed_count; i++)
        changed.push_back(job->changed[i]);
    RenderPackReport report;
    int result = build_mod_twins(job->files, job->main_pack, changed, job->writer, options, report);
    job->twins_written = report.twins_written;
    job->paths_written = report.paths_written;
    if (job->note)
        for (const std::string &note : report.notes)
            job->note(job->user, note.c_str());
    copy_error(job->error, sizeof(job->error), report.error);
    return result;
}

/* ---- Text ---- */

/* The width slot of an escape #xx: the slot row is the escape row turned over, with the rows 0 and
 * 1 swapped (xglFontCheckProportional). */
uint32_t escape_slot(uint32_t xx) {
    uint32_t row = ~(xx >> 5) & 7u;
    if (row < 2)
        row ^= 1;
    return row * 32 + (xx & 31);
}

const zgc::GlyphPatchRules kGlyphRules = {kFontLayout, "escape", 256, escape_slot};

/* A glyph patch of data\font0.tex or data\font1.tex: the font file, its twin under its content key
 * and the path entry twin:<font> that leads the game from the file to the twin. */
int hook_glyph_patch(ZfsSystem *files, const char *patch_path,
                     void (*file)(void *user, const char *key, const void *data, size_t size),
                     void (*note)(void *user, const char *text), void *user, char *error, size_t error_size) {
    if (!files || !patch_path || !file)
        return Z_ERROR_INVALID_ARGUMENT;
    std::string font, why;
    if (!zgc::parse_glyph_patch_font(patch_path, font, why)) {
        copy_error(error, error_size, why);
        return Z_ERROR_FORMAT;
    }
    std::vector<uint8_t> bytes;
    ZfsFile *f = zfs_open(files, font.c_str());
    if (f) {
        bytes.resize(static_cast<size_t>(zfs_size(f)));
        if (zfs_read(f, 0, bytes.data(), static_cast<int64_t>(bytes.size())) != Z_OK)
            bytes.clear();
        zfs_close(f);
    }
    if (bytes.empty()) {
        copy_error(error, error_size, "the game has no font file " + font);
        return Z_ERROR_NOT_FOUND;
    }
    zgc::GlyphPatchResult result;
    if (!zgc::apply_glyph_patch(kGlyphRules, patch_path, bytes, result, why)) {
        copy_error(error, error_size, why);
        return Z_ERROR_FORMAT;
    }
    if (note)
        for (const std::string &line : result.lines)
            note(user, line.c_str());
    file(user, result.font.c_str(), result.file.data(), result.file.size());
    file(user, ("twin:" + result.font).c_str(), result.content_key, sizeof(result.content_key));
    file(user, hash_text(result.content_key).c_str(), result.twin.data(), result.twin.size());
    return Z_OK;
}

/* The editable forms: sound (x1_sound_forms.h), the models as glTF (x1_model_forms.h) and the movies as Matroska
 * (x1_movie_form.cpp), which the game plays itself and so are never imported. A container's models are the forms of
 * its members. The text of the scripts is no form of a file: it is a text table (x1_text_forms.h). */
int hook_export_forms(ZfsSystem *files, const char *path, const void *data, size_t size,
                      void (*form)(void *user, const char *name, const void *data, size_t size), void *user,
                      char *error, size_t error_size) {
    if (!path || !form)
        return Z_ERROR_INVALID_ARGUMENT;
    std::string why;
    const int movie = export_movie_form(files, path, data, size, form, user, why);
    if (movie != 0) {
        if (movie < 0)
            copy_error(error, error_size, why);
        return movie;
    }
    const int count = sound_export_forms(
        path, static_cast<const uint8_t *>(data), size,
        [&](const std::string &name, const std::vector<uint8_t> &bytes) {
            form(user, name.c_str(), bytes.data(), bytes.size());
        },
        why);
    if (count < 0) {
        copy_error(error, error_size, why);
        return count;
    }
    if (hook_is_container(path))
        return count;
    std::vector<zgc::FormFile> models;
    const int result = export_model_forms(files, path, static_cast<const uint8_t *>(data), size, models, why);
    if (result < 0) {
        copy_error(error, error_size, why);
        return result;
    }
    for (const zgc::FormFile &f : models)
        form(user, f.name.c_str(), f.data.data(), f.data.size());
    return count + static_cast<int>(models.size());
}

int hook_import_forms(ZfsSystem *files, const char *path, const void *data, size_t size, const ZGameFormFile *forms,
                      int count, void (*replace)(void *user, const void *data, size_t size),
                      void (*entry)(void *user, const char *key, const void *data, size_t size), void *user,
                      char *error, size_t error_size) {
    if (!path || count < 0 || (count > 0 && !forms) || !replace)
        return Z_ERROR_INVALID_ARGUMENT;
    /* A movie's form is played by the game itself: the import only checks that it plays. */
    {
        std::string why;
        const int movie = import_movie_form(path, data, size, forms, count, why);
        if (movie != Z_ERROR_UNSUPPORTED) {
            if (movie != Z_OK)
                copy_error(error, error_size, why);
            return movie;
        }
    }
    /* The models first: a path whose forms hold no model file goes on to sound. */
    std::vector<zgc::FormFile> list;
    for (int i = 0; i < count; i++) {
        zgc::FormFile f;
        f.name = forms[i].name ? forms[i].name : "";
        const uint8_t *p = static_cast<const uint8_t *>(forms[i].data);
        f.data.assign(p, p + forms[i].size);
        list.push_back(std::move(f));
    }
    ModelFormsImport imported;
    std::string why;
    int result = import_model_forms(files, path, static_cast<const uint8_t *>(data), size, list, imported, why);
    if (result == Z_OK) {
        if (imported.replaced)
            replace(user, imported.bytes.data(), imported.bytes.size());
        for (const auto &e : imported.entries)
            if (entry)
                entry(user, e.first.c_str(), e.second.data(), e.second.size());
        return Z_OK;
    }
    if (result != Z_ERROR_UNSUPPORTED) {
        copy_error(error, error_size, why);
        return result;
    }
    std::vector<uint8_t> bytes;
    result = sound_import_forms(path, static_cast<const uint8_t *>(data), size, forms, count, bytes, why);
    if (result == Z_OK)
        replace(user, bytes.data(), bytes.size());
    else
        copy_error(error, error_size, why);
    return result;
}

/* ---- Cutscene captions (.cap) ---- */

bool is_caption_path(const std::string &path, std::string *name_out = nullptr) {
    static const char kPrefix[] = "data\\movie\\mpeg2\\";
    static const char kSuffix[] = ".cap";
    const size_t prefix_len = sizeof(kPrefix) - 1;
    const size_t suffix_len = sizeof(kSuffix) - 1;
    const std::string lower = lower_text(path);
    if (lower.size() <= prefix_len + suffix_len || lower.rfind(kPrefix, 0) != 0 || !ends_with(lower, kSuffix))
        return false;
    const std::string name = path.substr(prefix_len, path.size() - prefix_len - suffix_len);
    if (name.empty() || name.find('\\') != std::string::npos || name.find('/') != std::string::npos)
        return false;
    if (name_out)
        *name_out = name;
    return true;
}

/* Width measurement matching x1_xglFontGetStringWidth2 (games/x1/src/main/xgl_font.c) after
 * x1_movieCaptionControl sets measure_style = 3 and default_width = 8. */
struct CaptionFontMetrics {
    bool loaded = false;
    bool japanese = false;
    uint8_t widths[kFontWidthEntries * 2] = {};
    uint8_t measure_style = 3;
    uint8_t default_width = 8;
    uint8_t proportional_mode = 0;

    void load(ZfsSystem *files) {
        if (!files)
            return;
        static const char *const kPaths[] = {"data\\font0.tex", "data\\font1.tex"};
        static const int64_t kWidthsOffset = 0x78040;
        for (const char *font_path : kPaths) {
            ZfsFile *f = zfs_open(files, font_path);
            if (!f)
                continue;
            const int64_t sz = zfs_size(f);
            const bool is_na = sz == static_cast<int64_t>(kFontFileSize);
            const bool is_jp = sz == static_cast<int64_t>(kFontFileSizeJapan);
            if (is_na || is_jp) {
                const int64_t table_bytes =
                    static_cast<int64_t>(is_jp ? kFontWidthEntriesJapan : kFontWidthEntries) * 2;
                if (zfs_read(f, kWidthsOffset, widths, table_bytes) == Z_OK) {
                    loaded = true;
                    japanese = is_jp;
                    zfs_close(f);
                    return;
                }
            }
            zfs_close(f);
        }
    }

    static uint32_t hex_val(uint8_t ch) {
        if (ch >= '0' && ch <= '9')
            return static_cast<uint32_t>(ch - '0');
        if (ch >= 'a' && ch <= 'f')
            return static_cast<uint32_t>(ch - 'a' + 10);
        if (ch >= 'A' && ch <= 'F')
            return static_cast<uint32_t>(ch - 'A' + 10);
        return 0u;
    }

    int check_proportional(uint8_t row, uint8_t col) const {
        static const int kAlnumOffset[3] = {-16, 10, 37};
        if (japanese) {
            if (row == 0xa7) {
                if (col == 0xa1)
                    return 0x40;
                if (col == 0xa3)
                    return 0x41;
                if (col == 0xa6)
                    return 0x42;
                return -1;
            }
            if (row == 0xa1)
                return col == 0xa5 ? 0x0a : -1;
            if (row == 0xa3)
                return col < 0xa0 ? -1 : kAlnumOffset[(col - 0xa0) >> 5] + (col & 0x1f);
            return -1;
        }
        if (row == 0xa7) {
            if (col == 0xa3)
                return 0x41;
            if (col == 0xa1)
                return 0x40;
            if (col == 0xa6)
                return 0x42;
            return -1;
        }
        if (row == 0xa1) {
            if (col == 0xa1)
                return 0x25;
            if (col == 0xa5)
                return 0x0a;
        }
        if (row == 0xa3)
            return col < 0xa0 ? -1 : kAlnumOffset[(col - 0xa0) >> 5] + (col & 0x1f);
        if (row >= 0xd0) {
            const uint16_t glyph = static_cast<uint16_t>(col + row * 94 - 0x4d21);
            uint8_t r = static_cast<uint8_t>(~(glyph >> 5) & 7u);
            if (r < 2)
                r ^= 1;
            return (r << 5) + (glyph & 0x1f);
        }
        return -1;
    }

    uint32_t proportional_size(int code) const {
        if (japanese) {
            if (code < 0 || code >= static_cast<int>(kFontWidthEntriesJapan))
                return static_cast<uint32_t>(default_width) << 8;
            const uint8_t *entry = widths + (code & 0xff) * 2;
            if (entry[0] == 0)
                return static_cast<uint32_t>(default_width) << 8;
            return static_cast<uint16_t>((entry[0] | (entry[1] << 8)) + 0x1ff);
        }
        const uint8_t *entry = widths + (code & 0xff) * 2;
        uint32_t w = static_cast<uint16_t>((entry[0] | (entry[1] << 8)) + 0xff);
        if ((w & 0xffu) == 0xffu)
            w = static_cast<uint32_t>(default_width) << 8;
        if (proportional_mode != 0) {
            int avg = (static_cast<int>((w & 0xffu) + (w >> 8)) >> 1) - 5;
            if (avg < 0)
                avg = 0;
            if (avg >= 0x0b)
                avg = 0x0a;
            w = static_cast<uint32_t>(((avg + 9) << 8) + avg) & 0xffffu;
        }
        return w;
    }

    int measure(const uint8_t *text, size_t len) {
        static const uint16_t kAscii2Euc[96] = {
            41377, 53685, 53698, 53733, 53929, 53734, 53928, 53696, 53707, 53708, 53684, 53758, 53690, 53757, 53689,
            53716, 41904, 41905, 41906, 41907, 41908, 41909, 41910, 41911, 41912, 41913, 53692, 53691, 53703, 53756,
            53704, 53687, 53677, 41921, 41922, 41923, 41924, 41925, 41926, 41927, 41928, 41929, 41930, 41931, 41932,
            41933, 41934, 41935, 41936, 41937, 41938, 41939, 41940, 41941, 41942, 41943, 41944, 41945, 41946, 53709,
            53669, 53710, 53720, 53715, 53722, 41953, 41954, 41955, 41956, 41957, 41958, 41959, 41960, 41961, 41962,
            41963, 41964, 41965, 41966, 41967, 41968, 41969, 41970, 41971, 41972, 41973, 41974, 41975, 41976, 41977,
            41978, 53711, 53713, 53712, 53736, 41377};
        static const uint16_t kAscii2EucJapan[96] = {
            0xa3e0, 0xa1aa, 0xa1c9, 0xa1f4, 0xa1f0, 0xa1f3, 0xa1f5, 0xa1c7, 0xa1ca, 0xa1cb, 0xa1f6, 0xa1dc, 0xa1a4,
            0xa7a1, 0xa1a5, 0xa1bf, 0xa3b0, 0xa3b1, 0xa3b2, 0xa3b3, 0xa3b4, 0xa3b5, 0xa3b6, 0xa3b7, 0xa3b8, 0xa3b9,
            0xa1a7, 0xa1a8, 0xa1e3, 0xa1e1, 0xa1e4, 0xa1a9, 0xa1f7, 0xa3c1, 0xa3c2, 0xa3c3, 0xa3c4, 0xa3c5, 0xa3c6,
            0xa3c7, 0xa3c8, 0xa3c9, 0xa3ca, 0xa3cb, 0xa3cc, 0xa3cd, 0xa3ce, 0xa3cf, 0xa3d0, 0xa3d1, 0xa3d2, 0xa3d3,
            0xa3d4, 0xa3d5, 0xa3d6, 0xa3d7, 0xa3d8, 0xa3d9, 0xa3da, 0xa1ce, 0xa1c0, 0xa1cf, 0xa1b0, 0xa1b2, 0xa1ae,
            0xa3e1, 0xa3e2, 0xa3e3, 0xa3e4, 0xa3e5, 0xa3e6, 0xa3e7, 0xa3e8, 0xa3e9, 0xa3ea, 0xa3eb, 0xa3ec, 0xa3ed,
            0xa3ee, 0xa3ef, 0xa3f0, 0xa3f1, 0xa3f2, 0xa3f3, 0xa3f4, 0xa3f5, 0xa3f6, 0xa3f7, 0xa3f8, 0xa3f9, 0xa3fa,
            0xa1d0, 0xa1c3, 0xa1d1, 0xa1c1, 0xa1a1};
        static const uint8_t kSpCodeSizes[32] = {0, 1, 1, 1, 1, 1,   3, 0, 255, 0, 0, 0, 3, 1, 5, 3,
                                                 5, 6, 2, 2, 0, 255, 0, 7, 1,   1, 0, 1, 0, 0, 0, 0};
        static const uint8_t kPosParamSizes[8] = {2, 2, 3, 2, 2, 0, 0, 0};

        int width = 0;
        bool compact = false;
        size_t i = 0;
        while (i < len) {
            uint8_t high = text[i];
            if (high == '\n')
                break;
            if (high < 32) {
                if (high == 21 && i + 3 < len) {
                    if (text[i + 2] == 2)
                        default_width = text[i + 3];
                    else if (text[i + 2] == 4)
                        proportional_mode = text[i + 3];
                } else if (high == 24 && i + 1 < len) {
                    compact = text[i + 1] != 0;
                } else if (high == 25 && i + 1 < len) {
                    measure_style = text[i + 1];
                }
                size_t sz = kSpCodeSizes[high];
                if (sz == 255) {
                    if (high == 8) {
                        sz = 1;
                        if (i + 1 < len) {
                            uint8_t fl = text[i + 1];
                            for (int b = 0; b < 8; b++, fl >>= 1)
                                if (fl & 1)
                                    sz += kPosParamSizes[b];
                        }
                    } else if (high == 21) {
                        sz = i + 1 < len ? static_cast<size_t>(text[i + 1]) + 1 : 0;
                    } else {
                        sz = 0;
                    }
                }
                i += sz + 1;
                continue;
            }
            if (high < 0x80 && !(measure_style & 2)) {
                width += 16;
                i++;
                continue;
            }
            uint8_t low = 0;
            if (high < 0x80) {
                uint32_t encoded = 0xa1a1u;
                if (high == '#') {
                    if (i + 1 >= len) {
                        encoded = kAscii2Euc[3];
                        i++;
                    } else if (text[i + 1] == '#') {
                        encoded = kAscii2Euc[3];
                        i += 2;
                    } else {
                        const uint32_t hi = hex_val(text[i + 1]);
                        const uint32_t lo = i + 2 < len ? hex_val(text[i + 2]) : 0u;
                        i += i + 2 < len ? 3 : 2;
                        const uint32_t code = (hi * 16u + lo + 32u) & 0xffffu;
                        encoded = (((code / 94u & 255u) << 8) + code % 94u - 0x2f5fu) & 0xffffu;
                    }
                } else {
                    encoded = (japanese ? kAscii2EucJapan : kAscii2Euc)[high - 32];
                    i++;
                }
                low = static_cast<uint8_t>(encoded & 0xffu);
                high = static_cast<uint8_t>((encoded >> 8) & 0xffu);
            } else {
                if (i + 1 >= len)
                    break;
                low = text[i + 1];
                i += 2;
            }
            if (compact && static_cast<uint8_t>(high + 0x5d) < 3) {
                width += 8;
            } else {
                const int prop = check_proportional(high, low);
                if ((measure_style & 1) && prop >= 0) {
                    const uint32_t bounds = proportional_size(prop);
                    width += static_cast<int>((bounds >> 8) & 0xffu) - static_cast<int>(bounds & 0xffu) + 1;
                } else {
                    width += 20;
                }
            }
        }
        return width;
    }
};

bool hook_accept_file(ZfsSystem *files, const char *path) {
    if (!files || !path)
        return false;
    std::string name;
    if (!is_caption_path(path, &name))
        return false;
    const std::string pss = "data\\movie\\mpeg2\\" + name + ".pss";
    ZfsFile *f = zfs_open(files, pss.c_str());
    if (!f)
        return false;
    zfs_close(f);
    return true;
}

bool decode_utf8_strict(const uint8_t *bytes, size_t size, size_t &pos, uint32_t &cp) {
    if (pos >= size)
        return false;
    const uint8_t b0 = bytes[pos];
    if (b0 < 0x80) {
        cp = b0;
        pos += 1;
        return true;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        if (pos + 1 >= size || (bytes[pos + 1] & 0xC0) != 0x80)
            return false;
        cp = (static_cast<uint32_t>(b0 & 0x1F) << 6) | static_cast<uint32_t>(bytes[pos + 1] & 0x3F);
        pos += 2;
        return true;
    }
    if (b0 >= 0xE0 && b0 <= 0xEF) {
        if (pos + 2 >= size || (bytes[pos + 1] & 0xC0) != 0x80 || (bytes[pos + 2] & 0xC0) != 0x80)
            return false;
        if ((b0 == 0xE0 && bytes[pos + 1] < 0xA0) || (b0 == 0xED && bytes[pos + 1] >= 0xA0))
            return false;
        cp = (static_cast<uint32_t>(b0 & 0x0F) << 12) | (static_cast<uint32_t>(bytes[pos + 1] & 0x3F) << 6) |
             static_cast<uint32_t>(bytes[pos + 2] & 0x3F);
        pos += 3;
        return true;
    }
    if (b0 >= 0xF0 && b0 <= 0xF4) {
        if (pos + 3 >= size || (bytes[pos + 1] & 0xC0) != 0x80 || (bytes[pos + 2] & 0xC0) != 0x80 ||
            (bytes[pos + 3] & 0xC0) != 0x80)
            return false;
        if ((b0 == 0xF0 && bytes[pos + 1] < 0x90) || (b0 == 0xF4 && bytes[pos + 1] >= 0x90))
            return false;
        cp = (static_cast<uint32_t>(b0 & 0x07) << 18) | (static_cast<uint32_t>(bytes[pos + 1] & 0x3F) << 12) |
             (static_cast<uint32_t>(bytes[pos + 2] & 0x3F) << 6) | static_cast<uint32_t>(bytes[pos + 3] & 0x3F);
        pos += 4;
        return true;
    }
    return false;
}

bool is_valid_utf8_buffer(const uint8_t *bytes, size_t size, bool &has_non_ascii) {
    has_non_ascii = false;
    size_t pos = 0;
    while (pos < size) {
        uint32_t cp = 0;
        if (!decode_utf8_strict(bytes, size, pos, cp))
            return false;
        if (cp >= 0x80)
            has_non_ascii = true;
    }
    return true;
}

/* Converts raw UTF-8 characters (and strips any leading UTF-8 BOM) in an Episode I .cap script
 * into the native font encoding (#xx escapes for accented Latin letters / em-dash, and two-byte
 * EUC-JP for JIS X 0208 rows 0xA1..0xCF). Already-native EUC-JP files (which are not valid UTF-8)
 * and pure-ASCII files without a BOM are left untouched. */
bool convert_caption_utf8(const uint8_t *bytes, size_t size, std::vector<uint8_t> &out, bool &changed,
                          std::string &note, std::string &error) {
    changed = false;
    note.clear();
    const bool has_bom = size >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF;
    const size_t start = has_bom ? 3 : 0;
    bool has_non_ascii = false;
    if (!is_valid_utf8_buffer(bytes + start, size - start, has_non_ascii)) {
        if (has_bom) {
            error = "starts with a UTF-8 BOM but contains invalid UTF-8 bytes";
            return false;
        }
        return true;
    }
    if (!has_bom && !has_non_ascii)
        return true;

    const zgc::GameTextFont &font = game_text_font();
    out.clear();
    out.reserve(size + 32);
    size_t converted_chars = 0;
    size_t pos = start;
    int line_no = 0;
    while (pos < size) {
        line_no++;
        const size_t line_start = pos;
        while (pos < size && bytes[pos] != '\r' && bytes[pos] != '\n')
            pos++;
        const size_t line_end = pos;
        size_t eol_end = pos;
        if (eol_end < size) {
            if (bytes[eol_end] == '\r' && eol_end + 1 < size && bytes[eol_end + 1] == '\n')
                eol_end += 2;
            else
                eol_end += 1;
        }
        if (line_start == line_end || bytes[line_start] == ';') {
            out.insert(out.end(), bytes + line_start, bytes + eol_end);
            pos = eol_end;
            continue;
        }
        size_t p = line_start;
        while (p < line_end) {
            if (bytes[p] < 0x80) {
                out.push_back(bytes[p++]);
                continue;
            }
            const size_t char_start = p;
            uint32_t cp = 0;
            decode_utf8_strict(bytes, line_end, p, cp);
            int esc = -1;
            if (font.escape_chars) {
                for (int xx = 0; xx < 256; xx++) {
                    if (font.escape_chars[xx] == cp) {
                        esc = xx;
                        break;
                    }
                }
            }
            if (esc >= 0) {
                char buf[4];
                std::snprintf(buf, sizeof(buf), "#%02x", esc);
                out.insert(out.end(), buf, buf + 3);
                converted_chars++;
                continue;
            }
            std::string utf8_char(reinterpret_cast<const char *>(bytes + char_start), p - char_start);
            std::string encoded, enc_err;
            if (zgc::encode_game_text(font, utf8_char, encoded, enc_err)) {
                out.insert(out.end(), encoded.begin(), encoded.end());
                converted_chars++;
                continue;
            }
            char code_hex[16];
            std::snprintf(code_hex, sizeof(code_hex), "U+%04X", cp);
            error = "line " + std::to_string(line_no) + ": raw UTF-8 character " + std::string(code_hex) +
                    " is not in the game's font (add a glyph patch and write #xx)";
            return false;
        }
        out.insert(out.end(), bytes + line_end, bytes + eol_end);
        pos = eol_end;
    }
    if (has_bom || converted_chars > 0) {
        changed = true;
        if (converted_chars > 0 && has_bom) {
            note = "converted " + std::to_string(converted_chars) +
                   " raw UTF-8 character(s) to Episode I font encoding (#xx / EUC-JP) and stripped UTF-8 BOM";
        } else if (converted_chars > 0) {
            note = "converted " + std::to_string(converted_chars) +
                   " raw UTF-8 character(s) to Episode I font encoding (#xx / EUC-JP)";
        } else {
            note = "stripped UTF-8 BOM";
        }
    }
    return true;
}

int hook_check_file(ZfsSystem *files, const char *path, const void *data, size_t size,
                    void (*replace)(void *user, const void *data, size_t size), void *user, char *note,
                    size_t note_size, char *error, size_t error_size) {
    if (!path || !ends_with(lower_text(path), ".cap"))
        return Z_OK;
    if (size > 0 && !data) {
        copy_error(error, error_size, "missing file data");
        return Z_ERROR_INVALID_ARGUMENT;
    }
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    for (size_t i = 0; i < size; i++) {
        if (bytes[i] == 0) {
            copy_error(error, error_size, "contains a NUL byte at offset " + std::to_string(i));
            return Z_ERROR_FORMAT;
        }
    }
    std::vector<uint8_t> converted;
    bool utf8_converted = false;
    std::string conv_note, conv_err;
    if (!convert_caption_utf8(bytes, size, converted, utf8_converted, conv_note, conv_err)) {
        copy_error(error, error_size, conv_err);
        return Z_ERROR_FORMAT;
    }
    if (utf8_converted) {
        bytes = converted.data();
        size = converted.size();
    }
    CaptionFontMetrics metrics;
    metrics.load(files);
    bool has_prev = false;
    int64_t prev_time = 0;
    size_t pos = 0;
    int line_no = 0;
    while (pos < size) {
        line_no++;
        const size_t line_start = pos;
        while (pos < size && bytes[pos] != '\r' && bytes[pos] != '\n')
            pos++;
        const size_t line_end = pos;
        if (pos < size) {
            if (bytes[pos] == '\r' && pos + 1 < size && bytes[pos + 1] == '\n')
                pos += 2;
            else
                pos++;
        }
        if (line_start == line_end || bytes[line_start] == ';')
            continue;
        size_t p = line_start;
        if (bytes[p] < '0' || bytes[p] > '9') {
            copy_error(error, error_size,
                       "line " + std::to_string(line_no) +
                           ": missing timestamp (a non-comment line without a timestamp ends the caption list)");
            return Z_ERROR_FORMAT;
        }
        int colons = 0;
        int64_t frames = 0;
        for (;;) {
            if (p >= line_end || bytes[p] < '0' || bytes[p] > '9') {
                copy_error(error, error_size, "line " + std::to_string(line_no) + ": invalid timestamp");
                return Z_ERROR_FORMAT;
            }
            int64_t value = 0;
            while (p < line_end && bytes[p] >= '0' && bytes[p] <= '9') {
                if (value < 1000000)
                    value = value * 10 + (bytes[p] - '0');
                p++;
            }
            frames += value;
            if (p < line_end && bytes[p] == ':') {
                colons++;
                if (colons > 2) {
                    copy_error(error, error_size,
                               "line " + std::to_string(line_no) + ": invalid timestamp (too many colons)");
                    return Z_ERROR_FORMAT;
                }
                const int64_t scaled = frames * 15;
                frames = colons == 1 ? scaled * 4 : scaled * 2;
                p++;
                continue;
            }
            break;
        }
        if (p < line_end && bytes[p] != ' ' && bytes[p] != '\t') {
            copy_error(error, error_size, "line " + std::to_string(line_no) + ": invalid timestamp");
            return Z_ERROR_FORMAT;
        }
        if (frames >= 65535) {
            copy_error(error, error_size,
                       "line " + std::to_string(line_no) + ": timestamp " + std::to_string(frames) +
                           " frames reaches or exceeds the 16-bit limit (65534)");
            return Z_ERROR_FORMAT;
        }
        if (has_prev && frames < prev_time) {
            copy_error(error, error_size,
                       "line " + std::to_string(line_no) + ": timestamp (" + std::to_string(frames) +
                           " frames) goes backwards from previous entry (" + std::to_string(prev_time) + " frames)");
            return Z_ERROR_FORMAT;
        }
        prev_time = frames;
        has_prev = true;
        while (p < line_end && (bytes[p] == ' ' || bytes[p] == '\t'))
            p++;
        size_t seg_start = p;
        for (;;) {
            size_t seg_end = seg_start;
            while (seg_end < line_end && bytes[seg_end] != '\\')
                seg_end++;
            if (metrics.loaded) {
                const int width = metrics.measure(bytes + seg_start, seg_end - seg_start);
                if (width >= 510) {
                    copy_error(error, error_size,
                               "line " + std::to_string(line_no) + ": caption line width " + std::to_string(width) +
                                   " px reaches or exceeds 510 px");
                    return Z_ERROR_FORMAT;
                }
            }
            if (seg_end == line_end)
                break;
            if (seg_end + 1 >= line_end) {
                copy_error(error, error_size,
                           "line " + std::to_string(line_no) +
                               ": trailing '\\' at end of line (use '\\n' for a line break)");
                return Z_ERROR_FORMAT;
            }
            seg_start = seg_end + 2;
        }
    }
    if (utf8_converted) {
        if (replace)
            replace(user, converted.data(), converted.size());
        copy_error(note, note_size, conv_note);
    }
    return Z_OK;
}

} // namespace

} // namespace x1

extern "C" const ZGameModding x1_game_modding = {
    5,
    x1::hook_is_container,
    x1::hook_split,
    x1::hook_join,
    x1::hook_feeds_twins,
    x1::hook_build_twins,
    x1::hook_export_forms,
    x1::hook_import_forms,
    x1::text_export,
    x1::text_import,
    x1::hook_glyph_patch,
    x1::table_export,
    x1::table_import,
    x1::hook_accept_file,
    x1::hook_check_file,
};
