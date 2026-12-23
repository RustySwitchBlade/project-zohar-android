/* Mods: discovery, manifests, the active list, mounting, conflicts and the generated layer. See
 * zmod.h and docs/base/mods.md. */
#include "zohar/zmod.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zv.h"

#include <tomlc17.h>
#include <xxhash.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

struct ZmodList {
    std::vector<ZmodInfo> mods;
    mutable std::vector<bool> verified; /* mods already hash-verified by zmod_mount() */
};

namespace {

namespace fs = std::filesystem;

const char kManifestName[] = "mod.toml";
const int kDefaultKeep = 4;
const uint32_t kLayerFormat = 2; /* bumped when the generated layer holds other things for the same mods */

int log_channel() {
    static int channel = zlog_channel("mods");
    return channel;
}

void copy_text(char *out, size_t size, const std::string &text) {
    if (out && size)
        std::snprintf(out, size, "%s", text.c_str());
}

std::string lower_text(std::string text) {
    for (char &c : text)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return text;
}

std::string hex_text(const uint8_t *bytes, size_t size) {
    static const char kDigits[] = "0123456789abcdef";
    std::string text;
    for (size_t i = 0; i < size; i++) {
        text += kDigits[bytes[i] >> 4];
        text += kDigits[bytes[i] & 15];
    }
    return text;
}

void hash128(const void *data, size_t size, uint8_t out[16]) {
    XXH128_canonical_t canonical;
    XXH128_canonicalFromHash(&canonical, XXH3_128bits(data, size));
    std::memcpy(out, canonical.digest, 16);
}

bool read_file(const fs::path &path, std::vector<uint8_t> &data) {
    FILE *f = std::fopen(path.string().c_str(), "rb");
    if (!f)
        return false;
    data.clear();
    uint8_t buffer[1 << 16];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0)
        data.insert(data.end(), buffer, buffer + n);
    bool ok = !std::ferror(f);
    std::fclose(f);
    return ok;
}

/* A file of a mod: its key, its place in the layout of a mod folder, where it is read from (the
 * path below the folder, the key of a pack's entry), its size and, for a pack, the hash of its bytes. */
struct ModFile {
    std::string path; /* the key, empty for a file of a folder that is no file of the layout */
    std::string place;
    std::string source;
    int kind = ZMOD_KIND_NONE;
    uint64_t size = 0;
    uint8_t hash[16] = {};
    bool hashed = false;
};

bool is_pack_path(const std::string &path) {
    return lower_text(fs::path(path).extension().string()) == ".zpk";
}

/* The key of a file below a mod folder, empty when it is no file of the layout. */
std::string key_of(const std::string &relative, int &kind) {
    char key[2048];
    kind = zmod_key_of_path(relative.c_str(), key, sizeof(key));
    return kind == ZMOD_KIND_NONE ? std::string() : std::string(key);
}

/* The place of each key of a pack: an index.txt takes the kind of a form beside it. */
void place_keys(std::vector<ModFile> &files) {
    std::map<std::string, int> folder_kinds; /* "<path>.edit\\" to the kind of a form in it */
    const std::string mark = ZMOD_FORMS_SUFFIX "\\";
    for (const ModFile &f : files) {
        const size_t at = f.path.find(mark);
        const int kind = at == std::string::npos ? ZMOD_KIND_NONE : zmod_form_kind(f.path.c_str() + at + mark.size());
        if (kind != ZMOD_KIND_NONE && kind != ZMOD_KIND_FILES)
            folder_kinds.emplace(f.path.substr(0, at + mark.size()), kind);
    }
    for (ModFile &f : files) {
        const size_t at = f.path.find(mark);
        auto found =
            at == std::string::npos ? folder_kinds.end() : folder_kinds.find(f.path.substr(0, at + mark.size()));
        char place[2048];
        f.kind =
            zmod_path_of_key(f.path.c_str(), found == folder_kinds.end() ? 0 : found->second, place, sizeof(place));
        f.place = place;
    }
}

struct PackCloser {
    void operator()(ZpkPack *p) const { zpk_close(p); }
};
using PackHandle = std::unique_ptr<ZpkPack, PackCloser>;

int list_files(const ZmodInfo &mod, std::vector<ModFile> &files, const ZpkPack *open_pack = nullptr) {
    files.clear();
    if (mod.pack) {
        PackHandle owned;
        const ZpkPack *pack = open_pack;
        if (!pack) {
            int error = 0;
            owned.reset(zpk_open(mod.path, &error));
            if (!owned)
                return error ? error : Z_ERROR_IO;
            pack = owned.get();
        }
        for (uint64_t i = 0, n = zpk_entry_count(pack); i < n; i++) {
            ZpkEntryInfo entry;
            if (zpk_entry_info(pack, i, &entry) != Z_OK || std::strcmp(entry.key, kManifestName) == 0)
                continue;
            ModFile f;
            f.path = entry.key;
            f.source = entry.key;
            f.size = entry.size;
            std::memcpy(f.hash, entry.content_hash, 16);
            f.hashed = true;
            files.push_back(std::move(f));
        }
        place_keys(files);
    } else {
        std::error_code ec;
        const fs::path root(mod.path);
        for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec))
                continue;
            const fs::path relative = it->path().lexically_relative(root);
            if (relative == kManifestName)
                continue;
            ModFile f;
            f.place = relative.generic_string();
            f.source = f.place;
            f.path = key_of(f.place, f.kind);
            f.size = static_cast<uint64_t>(it->file_size(ec));
            files.push_back(std::move(f));
        }
        if (ec)
            return Z_ERROR_IO;
    }
    std::sort(files.begin(), files.end(), [](const ModFile &a, const ModFile &b) {
        return a.path != b.path ? a.path < b.path : a.place < b.place;
    });
    return Z_OK;
}

/* The bytes of a file of a mod, by where it is read from (ModFile.source). */
bool read_mod_file(const ZmodInfo &mod, const std::string &source, std::vector<uint8_t> &data,
                   const ZpkPack *open_pack = nullptr) {
    if (mod.pack) {
        PackHandle owned;
        const ZpkPack *pack = open_pack;
        if (!pack) {
            int error = 0;
            owned.reset(zpk_open(mod.path, &error));
            if (!owned)
                return false;
            pack = owned.get();
        }
        int64_t index = zpk_find(pack, source.c_str(), 0);
        ZpkEntryInfo entry;
        bool ok = index >= 0 && zpk_entry_info(pack, static_cast<uint64_t>(index), &entry) == Z_OK;
        if (ok) {
            data.resize(static_cast<size_t>(entry.size));
            ok = zpk_read(pack, static_cast<uint64_t>(index), 0, data.data(), data.size()) == Z_OK;
        }
        return ok;
    }
    return read_file(fs::path(mod.path) / source, data);
}

/* A member path "<container>#<n>": the container and n, when the game reads the container so. */
bool member_of(const std::string &path, const ZGameModding *modding, std::string &container, int &member) {
    const size_t mark = path.rfind('#');
    if (!modding || !modding->is_container || mark == std::string::npos || mark + 1 >= path.size() ||
        path.size() - mark > 10)
        return false;
    for (size_t i = mark + 1; i < path.size(); i++)
        if (path[i] < '0' || path[i] > '9')
            return false;
    container = path.substr(0, mark);
    if (!modding->is_container(container.c_str()))
        return false;
    member = std::atoi(path.c_str() + mark + 1);
    return true;
}

/* Whether the folder key ends with the mark of a forms folder, ".edit". */
bool forms_folder(const std::string &folder) {
    const size_t mark = std::strlen(ZMOD_FORMS_SUFFIX);
    return folder.size() > mark && folder.compare(folder.size() - mark, mark, ZMOD_FORMS_SUFFIX) == 0;
}

/* Canonical stem of a twin picture or companion PBR map ("<path>.edit\\NN.png",
 * "<path>.edit\\NN.dds", "<path>.edit\\NN_(n|r|m|orm|h).(png|dds)"), without its .png/.dds
 * extension, or empty when path is not a twin image. */
std::string image_stem(const std::string &path) {
    const size_t slash = path.rfind('\\');
    if (slash == std::string::npos || slash == 0 || path.size() - slash < 6 || !forms_folder(path.substr(0, slash)))
        return std::string();
    const std::string name = lower_text(path.substr(slash + 1));
    if (name.size() <= 4)
        return std::string();
    const std::string ext = name.substr(name.size() - 4);
    if (ext != ".png" && ext != ".dds")
        return std::string();
    std::string stem = name.substr(0, name.size() - 4);
    static const char *const kCompanions[] = {"_orm", "_n", "_r", "_m", "_h"};
    for (const char *sfx : kCompanions) {
        const size_t n = std::strlen(sfx);
        if (stem.size() > n && stem.compare(stem.size() - n, n, sfx) == 0) {
            stem.resize(stem.size() - n);
            break;
        }
    }
    if (stem.empty())
        return std::string();
    for (char c : stem)
        if (c < '0' || c > '9')
            return std::string();
    return lower_text(path.substr(0, path.size() - 4));
}

/* A picture of the twin of a game path (or its companion PBR map): "<path>.edit\\NN.(png|dds)". */
bool is_image(const std::string &path) {
    return !image_stem(path).empty();
}

std::string datum_text(const toml_datum_t &table, const char *key, bool &wrong_type) {
    toml_datum_t d = toml_seek(table, key);
    if (d.type == TOML_UNKNOWN)
        return "";
    if (d.type != TOML_STRING) {
        wrong_type = true;
        return "";
    }
    return d.u.s;
}

} // namespace

/* ---- The layout of a mod folder ---- */

namespace {

const char *const kKindFolders[ZMOD_KIND_COUNT] = {nullptr, "textures", "models", "sounds",
                                                   "text",  "movies",   "files",  "tables"};
const char kTwinFolder[] = "twin";

bool ends_with_lower(const std::string &text, const char *suffix) {
    const size_t n = std::strlen(suffix);
    return text.size() >= n && lower_text(text.substr(text.size() - n)) == suffix;
}

/* The parts of a path with '/' or '\\' between them; false for an empty part, "." or "..". */
bool split_parts(const char *path, std::vector<std::string> &parts) {
    parts.clear();
    std::string part;
    for (const char *p = path;; p++) {
        if (*p == '/' || *p == '\\' || *p == 0) {
            if (part.empty() || part == "." || part == "..")
                return false;
            parts.push_back(part);
            part.clear();
            if (*p == 0)
                return true;
        } else {
            part += *p;
        }
    }
}

std::string joined(const std::vector<std::string> &parts, size_t from, size_t to, char separator) {
    std::string text;
    for (size_t i = from; i < to; i++) {
        if (i > from)
            text += separator;
        text += parts[i];
    }
    return text;
}

bool is_form_kind(int kind) {
    return kind == ZMOD_KIND_TEXTURES || kind == ZMOD_KIND_MODELS || kind == ZMOD_KIND_SOUNDS ||
           kind == ZMOD_KIND_MOVIES;
}

/* The place of a key, the kind of an index.txt given: see zmod_path_of_key. */
int place_of_key(const std::string &key, int kind, std::string &path) {
    path.clear();
    if (key.empty())
        return ZMOD_KIND_NONE;
    /* On disk, '\' becomes '/' and '|' becomes '~' so container-section keys (such as Episode III's
     * "<path>|txy#0") remain valid file names on Windows as well as POSIX. */
    auto to_disk = [](std::string text) {
        for (char &c : text) {
            if (c == '\\')
                c = '/';
            else if (c == '|')
                c = '~';
        }
        return text;
    };
    auto slashed = [](std::string text) {
        std::replace(text.begin(), text.end(), '\\', '/');
        return text;
    };
    if (key.rfind("twin:", 0) == 0) {
        path = std::string(kKindFolders[ZMOD_KIND_FILES]) + "/" + kTwinFolder + "/" + to_disk(key.substr(5));
        return ZMOD_KIND_FILES;
    }
    const std::string text_prefix = ZMOD_TEXT_PREFIX;
    if (key.size() > text_prefix.size() && key.compare(0, text_prefix.size(), text_prefix) == 0) {
        path = std::string(kKindFolders[ZMOD_KIND_TEXT]) + "/" + slashed(key.substr(text_prefix.size()));
        return ZMOD_KIND_TEXT;
    }
    const std::string tables_prefix = ZMOD_TABLES_PREFIX;
    if (key.size() > tables_prefix.size() && key.compare(0, tables_prefix.size(), tables_prefix) == 0) {
        path = std::string(kKindFolders[ZMOD_KIND_TABLES]) + "/" + slashed(key.substr(tables_prefix.size()));
        return ZMOD_KIND_TABLES;
    }
    const std::string mark = ZMOD_FORMS_SUFFIX "\\";
    const size_t at = key.find(mark);
    if (at != std::string::npos && at > 0 && at + mark.size() < key.size()) {
        const std::string owner = key.substr(0, at), name = key.substr(at + mark.size());
        int form = zmod_form_kind(name.c_str());
        if (form == ZMOD_KIND_NONE)
            form = is_form_kind(kind) ? kind : ZMOD_KIND_TEXTURES;
        if (form != ZMOD_KIND_FILES) {
            /* The owner's folders hold no '.' and its last part does: else the place would read back
             * as another key, and the form lies below files/. */
            std::vector<std::string> parts;
            bool fits = split_parts(owner.c_str(), parts);
            for (size_t i = 0; fits && i < parts.size(); i++)
                fits = (parts[i].find('.') != std::string::npos) == (i + 1 == parts.size());
            if (fits) {
                path = std::string(kKindFolders[form]) + "/" + to_disk(owner) + "/" + to_disk(name);
                return form;
            }
        }
    }
    path = std::string(kKindFolders[ZMOD_KIND_FILES]) + "/" + to_disk(key);
    return ZMOD_KIND_FILES;
}

} // namespace

const char *zmod_kind_folder(int kind) {
    return kind > ZMOD_KIND_NONE && kind < ZMOD_KIND_COUNT ? kKindFolders[kind] : nullptr;
}

int zmod_form_kind(const char *name) {
    if (!name)
        return ZMOD_KIND_FILES;
    const std::string text = name;
    const size_t slash = text.find_last_of("/\\");
    const std::string last = lower_text(slash == std::string::npos ? text : text.substr(slash + 1));
    if (last == "index.txt")
        return ZMOD_KIND_NONE;
    if (ends_with_lower(last, ".png") || ends_with_lower(last, ".dds"))
        return ZMOD_KIND_TEXTURES;
    if (ends_with_lower(last, ".gltf") || ends_with_lower(last, ".bin") || ends_with_lower(last, ".glb"))
        return ZMOD_KIND_MODELS;
    if (ends_with_lower(last, ".wav"))
        return ZMOD_KIND_SOUNDS;
    if (ends_with_lower(last, ".mkv"))
        return ZMOD_KIND_MOVIES;
    return ZMOD_KIND_FILES;
}

int zmod_key_of_path(const char *path, char *key, size_t size) {
    if (key && size)
        key[0] = 0;
    std::vector<std::string> parts;
    if (!path || !split_parts(path, parts) || parts.size() < 2)
        return ZMOD_KIND_NONE;
    int kind = ZMOD_KIND_NONE;
    for (int k = ZMOD_KIND_NONE + 1; k < ZMOD_KIND_COUNT; k++)
        if (parts[0] == kKindFolders[k])
            kind = k;
    auto from_disk = [](std::string text) {
        std::replace(text.begin(), text.end(), '~', '|');
        return text;
    };
    std::string found;
    if (kind == ZMOD_KIND_FILES) {
        if (parts[1] == kTwinFolder && parts.size() > 2)
            found = "twin:" + from_disk(joined(parts, 2, parts.size(), '\\'));
        else
            found = from_disk(joined(parts, 1, parts.size(), '\\'));
    } else if (kind == ZMOD_KIND_TEXT) {
        found = ZMOD_TEXT_PREFIX + joined(parts, 1, parts.size(), '\\');
    } else if (kind == ZMOD_KIND_TABLES) {
        found = ZMOD_TABLES_PREFIX + joined(parts, 1, parts.size(), '\\');
    } else if (kind != ZMOD_KIND_NONE) {
        /* The game path ends at the first part with a '.', a name follows it. */
        size_t end = 1;
        while (end < parts.size() && parts[end].find('.') == std::string::npos)
            end++;
        if (end + 1 >= parts.size())
            return ZMOD_KIND_NONE;
        found = from_disk(joined(parts, 1, end + 1, '\\')) + ZMOD_FORMS_SUFFIX "\\" +
                from_disk(joined(parts, end + 1, parts.size(), '\\'));
    } else {
        return ZMOD_KIND_NONE;
    }
    /* Only the place the key has: one key, one place. */
    std::string back;
    if (place_of_key(found, kind, back) != kind || back != joined(parts, 0, parts.size(), '/'))
        return ZMOD_KIND_NONE;
    if (!key || found.size() >= size)
        return ZMOD_KIND_NONE;
    std::memcpy(key, found.c_str(), found.size() + 1);
    return kind;
}

int zmod_path_of_key(const char *key, int kind, char *path, size_t size) {
    if (path && size)
        path[0] = 0;
    std::string place;
    const int found = key ? place_of_key(key, kind, place) : ZMOD_KIND_NONE;
    if (found == ZMOD_KIND_NONE || !path || place.size() >= size)
        return ZMOD_KIND_NONE;
    std::memcpy(path, place.c_str(), place.size() + 1);
    return found;
}

int zmod_parse_manifest(const char *text, size_t size, ZmodManifest *out, char *error, size_t error_size) {
    if (!text || !out)
        return Z_ERROR_INVALID_ARGUMENT;
    *out = ZmodManifest();
    out->font_margin = -1;
    out->caption_background = -1;
    const std::string source(text, size);
    toml_result_t result = toml_parse(source.c_str(), static_cast<int>(source.size()));
    if (!result.ok) {
        copy_text(error, error_size, std::string("mod.toml is not TOML: ") + result.errmsg);
        toml_free(result);
        return Z_ERROR_FORMAT;
    }
    struct Field {
        const char *key;
        char *to;
        size_t room;
        bool required;
    };
    const Field fields[] = {
        {"id", out->id, sizeof(out->id), true},
        {"name", out->name, sizeof(out->name), true},
        {"version", out->version, sizeof(out->version), true},
        {"game", out->game, sizeof(out->game), true},
        {"author", out->author, sizeof(out->author), false},
        {"description", out->description, sizeof(out->description), false},
    };
    std::string problem;
    for (const Field &f : fields) {
        bool wrong_type = false;
        const std::string value = datum_text(result.toptab, f.key, wrong_type);
        if (wrong_type)
            problem = std::string(f.key) + " in mod.toml is not a string";
        else if (value.empty() && f.required)
            problem = std::string("mod.toml has no ") + f.key;
        else if (value.size() >= f.room)
            problem = std::string(f.key) + " in mod.toml is longer than " + std::to_string(f.room - 1) + " bytes";
        if (!problem.empty())
            break;
        copy_text(f.to, f.room, value);
    }
    if (problem.empty()) {
        toml_datum_t font_shadow = toml_seek(result.toptab, "font_shadow");
        if (font_shadow.type != TOML_UNKNOWN) {
            if (font_shadow.type != TOML_BOOLEAN)
                problem = "font_shadow in mod.toml is not a boolean";
            else
                out->font_shadow = font_shadow.u.boolean ? 1 : -1;
        }
    }
    if (problem.empty()) {
        toml_datum_t font_margin = toml_seek(result.toptab, "font_margin");
        if (font_margin.type != TOML_UNKNOWN) {
            if (font_margin.type != TOML_INT64)
                problem = "font_margin in mod.toml is not an integer";
            else if (font_margin.u.int64 < 0 || font_margin.u.int64 > 4)
                problem = "font_margin in mod.toml must be between 0 and 4";
            else
                out->font_margin = static_cast<int>(font_margin.u.int64);
        }
    }
    if (problem.empty()) {
        toml_datum_t caption_bg = toml_seek(result.toptab, "caption_background");
        if (caption_bg.type != TOML_UNKNOWN) {
            if (caption_bg.type == TOML_BOOLEAN)
                out->caption_background = caption_bg.u.boolean ? 85 : 0;
            else if (caption_bg.type == TOML_INT64) {
                if (caption_bg.u.int64 < 0 || caption_bg.u.int64 > 100)
                    problem = "caption_background in mod.toml must be a boolean or an integer between 0 and 100";
                else
                    out->caption_background = static_cast<int>(caption_bg.u.int64);
            } else {
                problem = "caption_background in mod.toml must be a boolean or an integer between 0 and 100";
            }
        }
    }
    toml_free(result);
    for (const char *c = out->id; problem.empty() && *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '_' || *c == '.'))
            problem = std::string("the id '") + out->id + "' holds a character other than a-z, 0-9, - _ and .";
    if (!problem.empty()) {
        copy_text(error, error_size, problem);
        return Z_ERROR_FORMAT;
    }
    return Z_OK;
}

int zmod_read(const char *path, const char *game_id, ZmodInfo *info) {
    if (!path || !info)
        return Z_ERROR_INVALID_ARGUMENT;
    *info = ZmodInfo();
    info->manifest.font_margin = -1;
    info->manifest.caption_background = -1;
    copy_text(info->path, sizeof(info->path), path);
    std::error_code ec;
    const fs::path where(path);
    std::vector<uint8_t> text;
    if (fs::is_directory(where, ec)) {
        if (!read_file(where / kManifestName, text)) {
            copy_text(info->error, sizeof(info->error), "the folder has no mod.toml");
            return Z_OK;
        }
    } else if (fs::is_regular_file(where, ec)) {
        info->pack = true;
        int error = 0;
        ZpkPack *pack = zpk_open(path, &error);
        if (!pack) {
            copy_text(info->error, sizeof(info->error),
                      error == Z_ERROR_CORRUPT ? "the pack is damaged" : "the file is not a pack");
            return error ? error : Z_ERROR_FORMAT;
        }
        int64_t index = zpk_find(pack, kManifestName, 0);
        ZpkEntryInfo entry;
        if (index >= 0 && zpk_entry_info(pack, static_cast<uint64_t>(index), &entry) == Z_OK &&
            entry.size < (1u << 20)) {
            text.resize(static_cast<size_t>(entry.size));
            if (zpk_read(pack, static_cast<uint64_t>(index), 0, text.data(), text.size()) != Z_OK)
                text.clear();
        }
        zpk_close(pack);
        if (text.empty()) {
            copy_text(info->error, sizeof(info->error), "the pack has no entry mod.toml");
            return Z_OK;
        }
    } else {
        copy_text(info->error, sizeof(info->error), "it does not exist");
        return Z_ERROR_NOT_FOUND;
    }
    char why[512] = "";
    if (zmod_parse_manifest(reinterpret_cast<const char *>(text.data()), text.size(), &info->manifest, why,
                            sizeof(why)) != Z_OK) {
        copy_text(info->error, sizeof(info->error), why);
        return Z_OK;
    }
    if (game_id && std::strcmp(info->manifest.game, game_id) != 0) {
        copy_text(info->error, sizeof(info->error),
                  std::string("it is a mod of the game '") + info->manifest.game + "', not of '" + game_id + "'");
        return Z_OK;
    }
    info->valid = true;
    return Z_OK;
}

int zmod_files(const ZmodInfo *mod, void (*file)(void *user, const char *key, const char *path, uint64_t size),
               void *user) {
    if (!mod || !file)
        return Z_ERROR_INVALID_ARGUMENT;
    std::vector<ModFile> files;
    int result = list_files(*mod, files);
    if (result != Z_OK)
        return result;
    for (const ModFile &f : files)
        file(user, f.path.c_str(), f.place.c_str(), f.size);
    return static_cast<int>(files.size());
}

int zmod_pack_folder(const char *folder, const char *out, void (*entry)(void *user, const char *path, const char *key),
                     void *user, char *error, size_t error_size) {
    if (!folder || !out)
        return Z_ERROR_INVALID_ARGUMENT;
    std::error_code ec;
    const fs::path root = fs::absolute(folder, ec);
    if (!fs::is_directory(root, ec)) {
        copy_text(error, error_size, std::string("'") + folder + "' is not a folder");
        return Z_ERROR_NOT_FOUND;
    }
    std::vector<fs::path> files;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec))
            files.push_back(it->path());
    std::sort(files.begin(), files.end());
    const std::string part = std::string(out) + ".part";
    ZpkWriter *w = zpk_writer_create(part.c_str(), ZPK_KIND_OVERRIDE, nullptr, 3);
    if (!w) {
        copy_text(error, error_size, "cannot write '" + part + "'");
        return Z_ERROR_IO;
    }
    int packed = 0;
    for (const fs::path &file : files) {
        const std::string relative = file.lexically_relative(root).generic_string();
        int kind = ZMOD_KIND_NONE;
        const std::string key = relative == kManifestName ? std::string(kManifestName) : key_of(relative, kind);
        if (key.empty()) {
            if (entry)
                entry(user, relative.c_str(), nullptr);
            continue;
        }
        std::vector<uint8_t> data;
        if (!read_file(file, data)) {
            zpk_writer_abort(w);
            copy_text(error, error_size, "cannot read '" + file.string() + "'");
            return Z_ERROR_IO;
        }
        if (zpk_writer_add(w, key.c_str(), data.data(), data.size(), 0, 0) != Z_OK) {
            zpk_writer_abort(w);
            copy_text(error, error_size, "cannot add '" + key + "'");
            return Z_ERROR_IO;
        }
        if (entry)
            entry(user, relative.c_str(), key.c_str());
        packed++;
    }
    if (zpk_writer_finish(w) != Z_OK) {
        copy_text(error, error_size, "cannot finish '" + part + "'");
        return Z_ERROR_IO;
    }
    fs::rename(part, out, ec);
    if (ec) {
        copy_text(error, error_size, "cannot rename '" + part + "' to '" + out + "'");
        return Z_ERROR_IO;
    }
    return packed;
}

namespace {

/* Mounts one mod: a folder by the keys of its files, a pack as it is. When verify_pack is false
 * (the pack was already verified by zmod_mount), skips redundant full-archive hashing. */
int mount_mod(ZfsSystem *files, const ZmodInfo &mod, int priority, ZfsOverrideInfo *info, bool verify_pack = true) {
    if (mod.pack) {
        if (!verify_pack) {
            ZpkPack *mounted_pack = nullptr;
            int result = zfs_mount_pack(files, mod.path, priority, &mounted_pack);
            if (result == Z_OK && info) {
                info->folder = false;
                info->entry_count = zpk_entry_count(mounted_pack);
            }
            return result;
        }
        return zfs_mount_override(files, mod.path, priority, info);
    }
    std::error_code ec;
    if (!fs::is_directory(mod.path, ec))
        return Z_ERROR_NOT_FOUND;
    std::vector<ModFile> list;
    int result = list_files(mod, list);
    if (result != Z_OK)
        return result;
    std::vector<std::string> paths;
    std::vector<const char *> keys, places;
    for (const ModFile &f : list)
        if (!f.path.empty())
            paths.push_back((fs::path(mod.path) / f.source).string());
    for (const ModFile &f : list)
        if (!f.path.empty())
            keys.push_back(f.path.c_str());
    for (const std::string &p : paths)
        places.push_back(p.c_str());
    result = zfs_mount_files(files, keys.data(), places.data(), keys.size(), priority);
    if (result == Z_OK && info) {
        info->folder = true;
        info->entry_count = keys.size();
    }
    return result;
}

} // namespace

ZmodList *zmod_list_create(void) {
    return new ZmodList();
}

void zmod_list_destroy(ZmodList *list) {
    delete list;
}

int zmod_list_count(const ZmodList *list) {
    return list ? static_cast<int>(list->mods.size()) : 0;
}

const ZmodInfo *zmod_list_at(const ZmodList *list, int index) {
    if (!list || index < 0 || index >= static_cast<int>(list->mods.size()))
        return nullptr;
    return &list->mods[static_cast<size_t>(index)];
}

bool zmod_list_font_shadow(const ZmodList *list) {
    bool enabled = true;
    if (!list)
        return enabled;
    for (const ZmodInfo &m : list->mods) {
        if (!m.valid || m.manifest.font_shadow == 0)
            continue;
        enabled = m.manifest.font_shadow > 0;
    }
    return enabled;
}

int zmod_list_font_margin(const ZmodList *list) {
    int margin = 0;
    if (!list)
        return margin;
    for (const ZmodInfo &m : list->mods) {
        if (!m.valid || m.manifest.font_margin < 0)
            continue;
        margin = m.manifest.font_margin;
    }
    return margin;
}

int zmod_list_caption_background(const ZmodList *list) {
    int opacity = 0;
    if (!list)
        return opacity;
    for (const ZmodInfo &m : list->mods) {
        if (!m.valid || m.manifest.caption_background < 0)
            continue;
        opacity = m.manifest.caption_background;
    }
    return opacity;
}

int zmod_list_add(ZmodList *list, const char *path, const char *game_id) {
    if (!list || !path)
        return Z_ERROR_INVALID_ARGUMENT;
    ZmodInfo info;
    int result = zmod_read(path, game_id, &info);
    list->mods.push_back(info);
    return result;
}

int zmod_discover(ZmodList *list, const char *folder, const char *game_id) {
    if (!list || !folder)
        return 0;
    std::error_code ec;
    std::vector<fs::path> paths;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path &p = it->path();
        if (it->is_directory(ec) || (it->is_regular_file(ec) && is_pack_path(p.string())))
            paths.push_back(p);
    }
    std::sort(paths.begin(), paths.end());
    for (const fs::path &p : paths)
        zmod_list_add(list, p.string().c_str(), game_id);
    return static_cast<int>(paths.size());
}

int zmod_activate(const ZmodList *found, const char *active, ZmodList *out,
                  void (*problem)(void *user, const char *text), void *user) {
    if (!found || !out)
        return 0;
    auto say = [&](const std::string &text) {
        if (problem)
            problem(user, text.c_str());
    };
    std::set<std::string> taken;
    int added = 0;
    std::string id;
    for (const char *p = active ? active : "";; p++) {
        if (*p != ',' && *p != 0) {
            if (*p != ' ' && *p != '\t')
                id += *p;
            continue;
        }
        if (!id.empty()) {
            const ZmodInfo *mod = nullptr;
            for (const ZmodInfo &m : found->mods)
                if (!mod && std::strcmp(m.manifest.id, id.c_str()) == 0)
                    mod = &m;
            if (taken.count(id))
                say("the mod '" + id + "' is named twice in the active list: its first place counts");
            else if (!mod)
                say("the mod '" + id + "' of the active list is not in the mods folder");
            else if (!mod->valid)
                say("the mod '" + id + "' (" + mod->path + ") is left out: " + mod->error);
            else {
                out->mods.push_back(*mod);
                added++;
            }
            taken.insert(id);
        }
        id.clear();
        if (*p == 0)
            break;
    }
    return added;
}

int zmod_mount(ZfsSystem *files, const ZmodList *list, int log_channel) {
    if (!files || !list)
        return 0;
    if (list->verified.size() < list->mods.size())
        list->verified.resize(list->mods.size(), false);
    int mounted = 0;
    for (size_t i = 0; i < list->mods.size(); i++) {
        const ZmodInfo &mod = list->mods[i];
        if (!mod.valid) {
            zlog_write(log_channel, ZLOG_ERROR, "mod %s is left out: %s. The game runs without it", mod.path,
                       mod.error);
            continue;
        }
        ZfsOverrideInfo info = {};
        int result = mount_mod(files, mod, ZFS_OVERRIDE_PRIORITY + static_cast<int>(i), &info, true);
        if (result == Z_OK) {
            list->verified[i] = true;
            zlog_write(log_channel, ZLOG_INFO, "mod %s %s mounted from %s: %s with %llu files", mod.manifest.id,
                       mod.manifest.version, mod.path, info.folder ? "a folder" : "a pack",
                       static_cast<unsigned long long>(info.entry_count));
            mounted++;
            continue;
        }
        const char *why = result == Z_ERROR_NOT_FOUND ? "it does not exist"
                          : result == Z_ERROR_CORRUPT ? "it is damaged"
                          : result == Z_ERROR_FORMAT  ? "it is not a folder or a pack"
                                                      : "it cannot be read";
        zlog_write(log_channel, ZLOG_ERROR, "mod %s is left out: %s (%d). The game runs without it", mod.path, why,
                   result);
    }
    return mounted;
}

namespace {

/* ---- Data tables: the cells of the mods against the game's ---- */

/* The game's tables by name: for each id, the value of each column. */
struct GameTables {
    std::map<std::string, std::map<std::string, std::map<std::string, std::string>>> tables;
    bool known = false; /* the game's values were read */
};

void read_game_tables(ZfsSystem *files, const ZGameModding *modding, GameTables &out, std::string &error) {
    out = GameTables();
    if (!files || !modding || !modding->table_export)
        return;
    char why[512] = "";
    const int r = modding->table_export(
        files,
        [](void *user, const ZGameTable *t) {
            auto &table = static_cast<GameTables *>(user)->tables[t->name];
            for (int row = 0; row < t->row_count; row++) {
                const char *const *cells = t->cells + static_cast<size_t>(row) * static_cast<size_t>(t->column_count);
                auto &record = table[cells[0]];
                for (int c = 1; c < t->column_count; c++)
                    record[t->columns[c]] = cells[c];
            }
        },
        &out, why, sizeof(why));
    if (r < 0) {
        error = why;
        out.tables.clear();
        return;
    }
    out.known = true;
}

/* A cell of a mod's table. */
struct TableCell {
    std::string id, column, value;
    int line = 0;
};

/* The name of a table by its key: "tables\\battle\\items.csv" is "battle/items.csv". */
std::string table_name(const std::string &key) {
    std::string name = key.substr(std::strlen(ZMOD_TABLES_PREFIX));
    std::replace(name.begin(), name.end(), '\\', '/');
    return name;
}

/* The cells of a mod's table that change a value of the game: every cell when the game's values
 * are not known, and a cell of a record, a column or a table the game does not have (the import
 * refuses it with its reason). */
bool changed_cells(const GameTables &game, const std::string &name, const std::vector<uint8_t> &data,
                   std::vector<TableCell> &cells, std::string &error) {
    struct Reading {
        const GameTables *game;
        const std::map<std::string, std::map<std::string, std::string>> *table;
        std::vector<std::string> columns;
        std::vector<TableCell> *cells;
    } reading = {&game, nullptr, {}, &cells};
    auto found = game.tables.find(name);
    if (found != game.tables.end())
        reading.table = &found->second;
    cells.clear();
    char why[512] = "";
    const int r = zmod_table_parse(
        data.data(), data.size(),
        [](void *user, const char *const *names, int count) {
            Reading &reading = *static_cast<Reading *>(user);
            reading.columns.assign(names, names + count);
        },
        [](void *user, const char *const *values, int count, int line) {
            Reading &reading = *static_cast<Reading *>(user);
            const std::map<std::string, std::string> *record = nullptr;
            if (reading.table) {
                auto r = reading.table->find(values[0]);
                if (r != reading.table->end())
                    record = &r->second;
            }
            for (int c = 1; c < count; c++) {
                if (zmod_table_column_is_info(reading.columns[static_cast<size_t>(c)].c_str()))
                    continue; /* information, which no mod changes */
                if (reading.game->known && record) {
                    auto v = record->find(reading.columns[static_cast<size_t>(c)]);
                    if (v != record->end() && zmod_table_cells_equal(values[c], v->second.c_str()))
                        continue;
                }
                reading.cells->push_back({values[0], reading.columns[static_cast<size_t>(c)], values[c], line});
            }
        },
        &reading, why, sizeof(why));
    if (r < 0) {
        error = why;
        return false;
    }
    return true;
}

} // namespace

int zmod_conflicts(const ZmodList *list, const ZGameModding *modding, ZfsSystem *files,
                   void (*conflict)(void *user, const ZmodConflict *c), void *user) {
    if (!list)
        return 0;
    /* Every key, with the mods that hold it, lowest first, and its place in the layout.
     * Twin images are grouped by canonical stem (without .png/.dds) so a .png and a .dds for the
     * same picture in two mods report a conflict. */
    struct ImageHolder {
        int mod;
        std::string key;
        std::string place;
    };
    std::map<std::string, std::vector<int>> holders;
    std::map<std::string, std::string> places;
    std::map<std::string, std::vector<ImageHolder>> image_holders;
    std::map<std::string, std::map<int, std::string>> sources; /* of the text tables, by mod */
    std::vector<PackHandle> open_packs(list->mods.size());
    for (size_t i = 0; i < list->mods.size(); i++) {
        if (!list->mods[i].valid)
            continue;
        if (list->mods[i].pack) {
            int error = 0;
            open_packs[i].reset(zpk_open(list->mods[i].path, &error));
            if (!open_packs[i])
                continue;
        }
        std::vector<ModFile> files;
        if (list_files(list->mods[i], files, open_packs[i].get()) != Z_OK)
            continue;
        for (const ModFile &f : files) {
            const std::string name = lower_text(f.path.substr(f.path.find_last_of('\\') + 1));
            if (f.path.empty() || (name == "index.txt" && f.path.find(ZMOD_FORMS_SUFFIX "\\") != std::string::npos))
                continue;
            const std::string stem = image_stem(f.path);
            if (!stem.empty()) {
                auto &list_h = image_holders[stem];
                if (!list_h.empty() && list_h.back().mod == static_cast<int>(i)) {
                    /* Within the same mod, .dds takes precedence over .png. */
                    if (ends_with_lower(f.path, ".dds")) {
                        list_h.back().key = f.path;
                        list_h.back().place = f.place;
                    }
                } else {
                    list_h.push_back({static_cast<int>(i), f.path, f.place});
                }
                continue;
            }
            std::vector<int> &mods = holders[f.path];
            if (mods.empty() || mods.back() != static_cast<int>(i))
                mods.push_back(static_cast<int>(i));
            places.emplace(f.path, f.place);
            if (zmod_is_text_table(f.path.c_str()) || zmod_is_data_table(f.path.c_str()))
                sources[f.path][static_cast<int>(i)] = f.source;
        }
    }
    int count = 0;
    GameTables game;
    bool game_read = false;
    auto report = [&](int kind, const std::string &path, int winner, int loser, const char *id = nullptr,
                      const char *column = nullptr) {
        const std::string &place = places[path];
        ZmodConflict c = {kind, place.c_str(), path.c_str(), id, column, winner, loser};
        if (conflict)
            conflict(user, &c);
        count++;
    };
    for (const auto &entry : image_holders) {
        const auto &mods = entry.second;
        for (size_t k = 0; k + 1 < mods.size(); k++) {
            const ImageHolder &win = mods.back();
            ZmodConflict c = {ZMOD_CONFLICT_IMAGE, win.place.c_str(), win.key.c_str(), nullptr, nullptr, win.mod,
                              mods[k].mod};
            if (conflict)
                conflict(user, &c);
            count++;
        }
    }
    for (const auto &entry : holders) {
        const std::string &path = entry.first;
        const std::vector<int> &mods = entry.second;
        if (zmod_is_data_table(path.c_str())) {
            /* A data table conflicts by its cells: each id and column that two mods change. */
            if (mods.size() < 2)
                continue;
            if (!game_read) {
                std::string error;
                read_game_tables(files, modding, game, error);
                game_read = true;
            }
            const std::string name = table_name(path);
            std::map<std::pair<std::string, std::string>, std::vector<std::pair<int, std::string>>> changers;
            for (int m : mods) {
                std::vector<uint8_t> data;
                std::vector<TableCell> cells;
                std::string error;
                if (!read_mod_file(list->mods[static_cast<size_t>(m)], sources[path][m], data,
                                   open_packs[static_cast<size_t>(m)].get()) ||
                    !changed_cells(game, name, data, cells, error))
                    continue;
                for (const TableCell &cell : cells)
                    changers[{cell.id, cell.column}].push_back({m, cell.value});
            }
            for (const auto &cell : changers) {
                const auto &by = cell.second;
                for (size_t k = 0; k + 1 < by.size(); k++) {
                    /* Without the game's values, two mods that give a cell the same value agree. */
                    if (!game.known && (zmod_table_cells_equal(by[k].second.c_str(), by.back().second.c_str()) ||
                                        zmod_table_cells_equal(by.back().second.c_str(), by[k].second.c_str())))
                        continue;
                    report(ZMOD_CONFLICT_TABLE, path, by.back().first, by[k].first, cell.first.first.c_str(),
                           cell.first.second.c_str());
                }
            }
            continue;
        }
        if (zmod_is_text_table(path.c_str())) {
            /* A table conflicts by its rows: each id that two mods change. */
            if (mods.size() < 2)
                continue;
            std::map<std::string, std::vector<int>> changers;
            for (int m : mods) {
                std::vector<uint8_t> data;
                if (!read_mod_file(list->mods[static_cast<size_t>(m)], sources[path][m], data,
                                   open_packs[static_cast<size_t>(m)].get()))
                    continue;
                struct Rows {
                    std::map<std::string, std::vector<int>> *changers;
                    int mod;
                } rows = {&changers, m};
                zmod_text_parse(
                    data.data(), data.size(),
                    [](void *user, const ZmodTextRow *r) {
                        Rows &rows = *static_cast<Rows *>(user);
                        if (std::strcmp(r->text, r->original) != 0)
                            (*rows.changers)[r->id].push_back(rows.mod);
                    },
                    &rows, nullptr, 0);
            }
            for (const auto &row : changers)
                for (size_t k = 0; k + 1 < row.second.size(); k++)
                    report(ZMOD_CONFLICT_TEXT, path, row.second.back(), row.second[k], row.first.c_str());
            continue;
        }
        std::string container;
        int member = 0;
        const bool is_member = member_of(path, modding, container, member);
        const int kind = is_member ? ZMOD_CONFLICT_MEMBER : is_image(path) ? ZMOD_CONFLICT_IMAGE : ZMOD_CONFLICT_FILE;
        for (size_t k = 0; k + 1 < mods.size(); k++)
            report(kind, path, mods.back(), mods[k]);
        if (!is_member)
            continue;
        auto whole = holders.find(container);
        if (whole == holders.end())
            continue;
        for (int m : mods)
            for (int w : whole->second)
                if (w != m)
                    report(ZMOD_CONFLICT_FILE_AND_MEMBER, path, w > m ? w : m, w > m ? m : w);
    }
    return count;
}

namespace {

std::string pack_folder(const std::string &main_pack) {
    const size_t slash = main_pack.find_last_of("/\\");
    return slash == std::string::npos ? std::string() : main_pack.substr(0, slash + 1);
}

/* The game's packs that the layer is built over: the main pack, the pack of each disc and the
 * render pack, those that are there. */
std::vector<std::pair<std::string, std::string>> game_packs(const ZmodLayerJob &job) {
    std::vector<std::pair<std::string, std::string>> packs;
    const std::string folder = pack_folder(job.main_pack);
    packs.push_back({"main", job.main_pack});
    for (int d = 0; d < job.game->disc_count; d++)
        if (job.game->discs[d].pack)
            packs.push_back({std::string("disc") + std::to_string(d + 1), folder + job.game->discs[d].pack});
    packs.push_back({"render", folder + "render.zpk"});
    return packs;
}

/* The game's files with the mods mounted, every disc visible: what the layer is built from. */
ZfsSystem *open_view(const ZmodLayerJob &job) {
    ZfsSystem *view = zfs_create(1);
    for (const auto &pack : game_packs(job))
        zfs_mount_pack(view, pack.second.c_str(), 0, nullptr);
    zfs_set_disc(view, ZFS_DISC_ALL);
    if (job.project_pack)
        zfs_mount_pack(view, job.project_pack, -1, nullptr);
    for (size_t i = 0; i < job.mods->mods.size(); i++)
        if (job.mods->mods[i].valid) {
            const bool already_verified = i < job.mods->verified.size() && job.mods->verified[i];
            mount_mod(view, job.mods->mods[i], ZFS_OVERRIDE_PRIORITY + static_cast<int>(i), nullptr, !already_verified);
        }
    return view;
}

/* Lightweight read-only existence check over already-opened packs and mod file listings, used by
 * plan_layer() so open_view() is deferred until a cache miss actually requires building the layer. */
struct PlanLookup {
    const std::vector<PackHandle> *base_packs = nullptr;
    const std::unordered_set<std::string> *mod_keys = nullptr;

    bool has(const std::string &path) const {
        if (mod_keys && mod_keys->find(path) != mod_keys->end())
            return true;
        if (base_packs) {
            for (const PackHandle &bp : *base_packs)
                if (zpk_find(bp.get(), path.c_str(), ZFS_DISC_ALL) >= 0)
                    return true;
        }
        return false;
    }
};

/* What a file of a mod is to the layer. */
/* A picture of a twin (<path>.edit\NN.png) and a movie's form (<path>.edit\movie.mkv) are read by the
 * game while it runs, by their paths: the layer holds nothing for them. */
enum class Role { Whole, Member, Form, Image, Movie, Text, Glyphs, Table };

struct Classified {
    Role role = Role::Whole;
    std::string target; /* the container of a member, the path of a form or a picture */
    int member = 0;
    std::string name; /* of a form, below "<path>.edit/" with '/' */
};

/* A path that may own a form folder: a game file, a member of a container, a section or set inside
 * one ("<file>|<section>", "<file>#<n>", "<file>#set"), or a place in a file the game read whole
 * ("<file>@<offset>", the pictures of a twin of bytes inside a file). */
bool form_owner(const PlanLookup &lookup, const ZGameModding *modding, const std::string &path) {
    std::string container;
    int member = 0;
    const size_t hash = path.rfind('#');
    if (hash != std::string::npos && hash + 1 < path.size()) {
        const std::string tail = path.substr(hash + 1);
        if (tail == "set" || tail.find_first_not_of("0123456789") == std::string::npos)
            return form_owner(lookup, modding, path.substr(0, hash));
    }
    const size_t pipe = path.rfind('|');
    if (pipe != std::string::npos && pipe + 1 < path.size())
        return form_owner(lookup, modding, path.substr(0, pipe));
    const size_t at = path.rfind('@');
    if (at != std::string::npos && at + 1 < path.size() &&
        path.find_first_not_of("0123456789", at + 1) == std::string::npos)
        return form_owner(lookup, modding, path.substr(0, at));
    if (member_of(path, modding, container, member))
        return lookup.has(container);
    return path.find('#') == std::string::npos && lookup.has(path);
}

Classified classify(const PlanLookup &lookup, const ZGameModding *modding, const std::string &path) {
    Classified c;
    if (member_of(path, modding, c.target, c.member)) {
        c.role = Role::Member;
        return c;
    }
    for (size_t at = path.find('\\'); at != std::string::npos; at = path.find('\\', at + 1)) {
        const std::string folder = path.substr(0, at);
        if (!forms_folder(folder))
            continue;
        const std::string owner = folder.substr(0, folder.size() - std::strlen(ZMOD_FORMS_SUFFIX));
        if (!form_owner(lookup, modding, owner))
            continue;
        c.target = owner;
        c.name = path.substr(at + 1);
        std::replace(c.name.begin(), c.name.end(), '\\', '/');
        c.role = is_image(path) && c.name.find('/') == std::string::npos ? Role::Image
                 : lower_text(c.name) == ZV_MOVIE_FORM                   ? Role::Movie
                                                                         : Role::Form;
        return c;
    }
    return c;
}

/* What a generated layer is built from, as text: its hash names the layer. */
struct LayerPlan {
    std::string identity_text;
    /* The files of the mods that the layer depends on, per mod of the list, with their roles. */
    std::vector<std::vector<std::pair<ModFile, Classified>>> files;
    bool needed = false;
};

int plan_layer(const ZmodLayerJob &job, LayerPlan &plan, std::vector<PackHandle> &mod_packs) {
    const ZGameModding *modding = job.game->modding;
    char text[256];
    std::snprintf(text, sizeof(text),
                  "format = \"zohar mod layer\"\nlayer_version = %u\ngame = \"%s\"\nmodding_version = %u\n",
                  kLayerFormat, job.game->id, modding->version);
    plan.identity_text = text;
    std::vector<std::pair<std::string, std::string>> packs = game_packs(job);
    if (job.project_pack)
        packs.push_back({"project", job.project_pack});
    std::vector<PackHandle> base_packs;
    base_packs.reserve(packs.size());
    for (const auto &pack : packs) {
        int error = 0;
        PackHandle p(zpk_open(pack.second.c_str(), &error));
        if (!p)
            continue;
        uint8_t identity[16];
        zpk_identity(p.get(), identity);
        plan.identity_text += pack.first + "_pack = \"" + hex_text(identity, 16) + "\"\n";
        base_packs.push_back(std::move(p));
    }
    const size_t mod_count = job.mods->mods.size();
    mod_packs.clear();
    mod_packs.resize(mod_count);
    std::vector<std::vector<ModFile>> all_mod_files(mod_count);
    std::vector<bool> mod_listed(mod_count, false);
    std::unordered_set<std::string> mod_keys;
    for (size_t i = 0; i < mod_count; i++) {
        const ZmodInfo &mod = job.mods->mods[i];
        if (!mod.valid)
            continue;
        if (mod.pack) {
            int error = 0;
            mod_packs[i].reset(zpk_open(mod.path, &error));
            if (!mod_packs[i])
                continue;
        }
        if (list_files(mod, all_mod_files[i], mod_packs[i].get()) != Z_OK)
            continue;
        mod_listed[i] = true;
        for (const ModFile &f : all_mod_files[i])
            if (!f.path.empty())
                mod_keys.insert(f.path);
    }
    const PlanLookup lookup = {&base_packs, &mod_keys};
    plan.files.assign(mod_count, {});
    for (size_t i = 0; i < mod_count; i++) {
        if (!mod_listed[i])
            continue;
        const ZmodInfo &mod = job.mods->mods[i];
        plan.identity_text +=
            std::string("[[mod]]\nid = \"") + mod.manifest.id + "\"\nversion = \"" + mod.manifest.version + "\"\n";
        for (ModFile &f : all_mod_files[i]) {
            if (f.path.empty())
                continue;
            Classified c;
            if (zmod_is_text_table(f.path.c_str()))
                c.role = Role::Text;
            else if (zmod_is_data_table(f.path.c_str()))
                c.role = Role::Table;
            else if (f.path.rfind(ZMOD_GLYPHS_PREFIX, 0) == 0)
                c.role = Role::Glyphs;
            else
                c = classify(lookup, modding, f.path);
            const bool relevant = c.role == Role::Member || (c.role == Role::Form && modding->import_forms) ||
                                  (c.role == Role::Text && modding->text_import) ||
                                  (c.role == Role::Table && modding->table_import) ||
                                  (c.role == Role::Glyphs && modding->glyph_patch) ||
                                  (c.role == Role::Whole &&
                                   (modding->is_container(f.path.c_str()) || modding->feeds_twins(f.path.c_str())));
            if (!relevant)
                continue;
            if (!f.hashed) {
                std::vector<uint8_t> data;
                if (!read_mod_file(mod, f.source, data, mod_packs[i].get()))
                    continue;
                hash128(data.data(), data.size(), f.hash);
                f.hashed = true;
            }
            plan.identity_text += "file = [\"" + f.path + "\", \"" + hex_text(f.hash, 16) + "\"]\n";
            plan.files[i].push_back({f, c});
            plan.needed = true;
        }
    }
    return Z_OK;
}

void remove_quietly(const std::string &path) {
    std::error_code ec;
    fs::remove(path, ec);
}

/* Keeps the newest layers of the folder, the one in use among them. */
void keep_newest(const std::string &folder, const std::string &current, int keep) {
    std::error_code ec;
    std::vector<std::pair<fs::file_time_type, fs::path>> layers;
    const auto now = fs::file_time_type::clock::now();
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path &p = it->path();
        const auto time = it->last_write_time(ec);
        if (p.extension() == ".zpk")
            layers.push_back({time, p});
        else if (p.extension() == ".part" && now - time > std::chrono::hours(1))
            remove_quietly(p.string()); /* left by a build that did not end */
    }
    std::sort(layers.begin(), layers.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    int kept = 0;
    for (const auto &layer : layers) {
        if (layer.second.string() == current || kept < keep - 1) {
            kept += layer.second.string() == current ? 0 : 1;
            continue;
        }
        remove_quietly(layer.second.string());
    }
}

void append_bytes(void *user, const void *data, size_t size) {
    std::vector<uint8_t> &out = *static_cast<std::vector<uint8_t> *>(user);
    const uint8_t *p = static_cast<const uint8_t *>(data);
    out.insert(out.end(), p, p + size);
}

struct Split {
    std::vector<std::vector<uint8_t>> members;
};

void take_member(void *user, int index, const void *data, size_t size) {
    Split &split = *static_cast<Split *>(user);
    if (index < 0)
        return;
    if (static_cast<size_t>(index) >= split.members.size())
        split.members.resize(static_cast<size_t>(index) + 1);
    const uint8_t *p = static_cast<const uint8_t *>(data);
    split.members[static_cast<size_t>(index)].assign(p, p + size);
}

bool read_view(ZfsSystem *view, const std::string &path, std::vector<uint8_t> &data) {
    ZfsFile *file = zfs_open(view, path.c_str());
    if (!file)
        return false;
    data.resize(static_cast<size_t>(zfs_size(file)));
    bool ok = zfs_read(file, 0, data.data(), static_cast<int64_t>(data.size())) == Z_OK;
    zfs_close(file);
    return ok;
}

/* What an import of forms gave. */
struct Imported {
    bool replaced = false;
    std::vector<uint8_t> bytes;
    std::vector<std::pair<std::string, std::vector<uint8_t>>> entries;
};

void import_replace(void *user, const void *data, size_t size) {
    Imported &i = *static_cast<Imported *>(user);
    i.replaced = true;
    const uint8_t *p = static_cast<const uint8_t *>(data);
    i.bytes.assign(p, p + size);
}

void import_entry(void *user, const char *key, const void *data, size_t size) {
    Imported &i = *static_cast<Imported *>(user);
    const uint8_t *p = static_cast<const uint8_t *>(data);
    i.entries.push_back({key, std::vector<uint8_t>(p, p + size)});
}

/* A replacement of a whole file or a member: from a mod (read when needed) or from an import. */
struct Replacement {
    int mod = -1;
    std::string path; /* in the mod */
    bool imported = false;
    std::vector<uint8_t> bytes; /* of an import */
};

int write_pack(const std::string &path, const uint8_t identity[16],
               const std::vector<std::pair<std::string, std::vector<uint8_t>>> &entries) {
    ZpkWriter *writer = zpk_writer_create(path.c_str(), ZPK_KIND_OVERRIDE, identity, 1);
    if (!writer)
        return Z_ERROR_IO;
    int result = Z_OK;
    for (const auto &e : entries)
        if (result == Z_OK)
            result = zpk_writer_add(writer, e.first.c_str(), e.second.data(), e.second.size(), 0, 0);
    if (result != Z_OK) {
        zpk_writer_abort(writer);
        return result;
    }
    return zpk_writer_finish(writer);
}

int build_layer(ZmodLayerJob &job, ZfsSystem *view, const LayerPlan &plan, const std::vector<PackHandle> &mod_packs,
                const std::string &path) {
    const ZGameModding *modding = job.game->modding;
    auto note = [&](const std::string &text) {
        zlog_write(log_channel(), ZLOG_WARN, "%s", text.c_str());
        if (job.note)
            job.note(job.user, text.c_str());
    };
    auto stopped = [&]() { return job.stop_requested && job.stop_requested(job.user); };
    auto abort_stopped = [&]() {
        zfs_destroy(view);
        copy_text(job.error, sizeof(job.error), "stopped");
        return Z_ERROR_BUSY;
    };
    auto progress = [&](const char *stage, const std::string &current, uint64_t done, uint64_t total) {
        if (!job.progress)
            return;
        ZGameConvertProgress p = {stage, current.c_str(), done, total, done, total};
        job.progress(job.user, &p);
    };

    /* What the mods replace: whole files with the highest mod that holds each, members with the
     * highest mod per member, and the forms of each path, for each name the highest mod's. */
    std::map<std::string, int> whole;
    std::map<std::string, std::map<int, Replacement>> members;
    std::map<std::string, std::map<std::string, std::pair<int, std::string>>> forms; /* path: name to mod, file */
    std::vector<std::pair<int, const ModFile *>> texts;                              /* text tables, lowest mod first */
    std::vector<std::pair<int, const ModFile *>> tables;                             /* data tables, lowest mod first */
    std::map<std::string, std::pair<int, std::string>> glyph_files; /* name below text\glyphs\: mod, file */
    std::set<std::string> changed;
    for (size_t i = 0; i < plan.files.size(); i++) {
        for (const auto &entry : plan.files[i]) {
            const ModFile &f = entry.first;
            const Classified &c = entry.second;
            if (c.role == Role::Member) {
                Replacement r;
                r.mod = static_cast<int>(i);
                r.path = f.source;
                members[c.target][c.member] = r;
            } else if (c.role == Role::Form) {
                forms[c.target][c.name] = {static_cast<int>(i), f.source};
            } else if (c.role == Role::Text) {
                texts.push_back({static_cast<int>(i), &f});
            } else if (c.role == Role::Table) {
                tables.push_back({static_cast<int>(i), &f});
            } else if (c.role == Role::Glyphs) {
                glyph_files[f.path.substr(std::strlen(ZMOD_GLYPHS_PREFIX))] = {static_cast<int>(i), f.source};
            } else if (c.role == Role::Whole) {
                whole[f.path] = static_cast<int>(i);
                if (modding->feeds_twins(f.path.c_str()))
                    changed.insert(f.path);
            }
        }
    }

    /* The forms first: what they give replaces the file or the member at the place of the highest
     * mod that has forms of it. */
    std::vector<std::pair<std::string, std::vector<uint8_t>>> written; /* entries of the layer, in order */
    std::vector<std::pair<std::string, std::vector<uint8_t>>> imported_whole;
    std::set<std::string> imported_keys;
    uint64_t done = 0;
    for (const auto &owner : forms) {
        if (stopped())
            return abort_stopped();
        progress("forms", owner.first, ++done, forms.size());
        int top = -1;
        std::vector<std::vector<uint8_t>> bytes;
        std::vector<std::string> names;
        for (const auto &form : owner.second) {
            std::vector<uint8_t> data;
            if (!read_mod_file(job.mods->mods[static_cast<size_t>(form.second.first)], form.second.second, data,
                               mod_packs[static_cast<size_t>(form.second.first)].get())) {
                note(form.second.second + " is left out: it cannot be read");
                continue;
            }
            top = std::max(top, form.second.first);
            names.push_back(form.first);
            bytes.push_back(std::move(data));
        }
        std::vector<ZGameFormFile> list;
        for (size_t k = 0; k < names.size(); k++)
            list.push_back({names[k].c_str(), bytes[k].data(), bytes[k].size()});
        /* The bytes of the path below the layer: a member is split out of its container. */
        std::vector<uint8_t> original;
        std::string container;
        int member = -1;
        if (member_of(owner.first, modding, container, member)) {
            std::vector<uint8_t> file;
            Split split;
            char error[256] = "";
            if (read_view(view, container, file) &&
                modding->split(container.c_str(), file.data(), file.size(), take_member, &split, error,
                               sizeof(error)) >= 0 &&
                static_cast<size_t>(member) < split.members.size())
                original = std::move(split.members[static_cast<size_t>(member)]);
        } else {
            read_view(view, owner.first, original);
        }
        Imported result;
        char error[512] = "";
        const int r = list.empty() ? Z_ERROR_NOT_FOUND
                                   : modding->import_forms(view, owner.first.c_str(), original.data(), original.size(),
                                                           list.data(), static_cast<int>(list.size()), import_replace,
                                                           import_entry, &result, error, sizeof(error));
        if (r != Z_OK) {
            note("the forms of " + owner.first + " are left out: " +
                 (r == Z_ERROR_UNSUPPORTED ? std::string("the game knows none of them") : std::string(error)));
            continue;
        }
        for (auto &e : result.entries) {
            if (imported_keys.insert(e.first).second)
                written.push_back(std::move(e));
        }
        if (!result.replaced)
            continue;
        if (member >= 0) {
            auto &slot = members[container][member];
            if (slot.mod <= top) {
                slot = Replacement();
                slot.mod = top;
                slot.imported = true;
                slot.bytes = std::move(result.bytes);
            }
        } else {
            auto above = whole.find(owner.first);
            if (above == whole.end() || above->second <= top) {
                whole[owner.first] = top;
                imported_whole.push_back({owner.first, std::move(result.bytes)});
                if (modding->feeds_twins(owner.first.c_str()) || modding->is_container(owner.first.c_str()))
                    changed.insert(owner.first);
            }
        }
    }
    job.forms = forms.size();

    /* The text tables: the rows of every mod that change a text, the highest mod's for each id,
     * rewrite the game's files through the game's hook. */
    if (!texts.empty() && modding->text_import) {
        struct Origin {
            int mod;
            std::string place;
            int line;
        };
        struct Merged {
            std::string text;
            Origin origin;
        };
        std::map<std::string, std::map<std::string, Merged>> rows; /* table, id */
        for (const auto &t : texts) {
            if (stopped())
                return abort_stopped();
            const ModFile &f = *t.second;
            std::vector<uint8_t> data;
            const std::string place = job.mods->mods[static_cast<size_t>(t.first)].manifest.id + std::string(": ") +
                                      (f.place.empty() ? f.path : f.place);
            if (!read_mod_file(job.mods->mods[static_cast<size_t>(t.first)], f.source, data,
                               mod_packs[static_cast<size_t>(t.first)].get())) {
                note(place + " is left out: it cannot be read");
                continue;
            }
            std::string table = f.path.substr(std::strlen(ZMOD_TEXT_PREFIX));
            std::replace(table.begin(), table.end(), '\\', '/');
            struct Reading {
                std::map<std::string, Merged> *rows;
                Origin origin;
            } reading = {&rows[table], {t.first, place, 0}};
            char error[512] = "";
            if (zmod_text_parse(
                    data.data(), data.size(),
                    [](void *user, const ZmodTextRow *r) {
                        Reading &reading = *static_cast<Reading *>(user);
                        if (std::strcmp(r->text, r->original) == 0)
                            return;
                        Merged m = {r->text, reading.origin};
                        m.origin.line = r->line;
                        (*reading.rows)[r->id] = m;
                    },
                    &reading, error, sizeof(error)) < 0)
                note(place + " is left out: " + error);
        }
        std::vector<ZGameTextRow> list;
        std::vector<const Origin *> origins;
        for (const auto &table : rows)
            for (const auto &row : table.second) {
                list.push_back({table.first.c_str(), row.first.c_str(), nullptr, row.second.text.c_str(), nullptr});
                origins.push_back(&row.second.origin);
            }
        job.texts = list.size();
        struct Results {
            std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
            std::vector<std::string> problems;
            const std::vector<const Origin *> *origins;
        } results;
        results.origins = &origins;
        char error[1024] = "";
        progress("text", "", 0, list.size());
        const int r =
            list.empty()
                ? Z_OK
                : modding->text_import(
                      view, list.data(), static_cast<int>(list.size()),
                      [](void *user, const char *key, const void *data, size_t size) {
                          const uint8_t *p = static_cast<const uint8_t *>(data);
                          static_cast<Results *>(user)->files.push_back({key, std::vector<uint8_t>(p, p + size)});
                      },
                      [](void *user, int row, const char *text) {
                          Results &results = *static_cast<Results *>(user);
                          if (row < 0 || static_cast<size_t>(row) >= results.origins->size())
                              return;
                          const Origin &o = *(*results.origins)[static_cast<size_t>(row)];
                          results.problems.push_back(o.place + " line " + std::to_string(o.line) +
                                                     " is left out: " + text);
                      },
                      &results, error, sizeof(error));
        for (const std::string &p : results.problems)
            note(p);
        if (r != Z_OK) {
            note(std::string("the text tables of the mods are left out: ") + error);
        } else {
            job.text_files = results.files.size();
            for (auto &f : results.files) {
                if (modding->feeds_twins(f.first.c_str()) || modding->is_container(f.first.c_str()))
                    changed.insert(f.first);
                auto same = std::find_if(imported_whole.begin(), imported_whole.end(),
                                         [&](const auto &e) { return e.first == f.first; });
                if (same != imported_whole.end()) {
                    note(f.first + " is written by the text tables over what the forms of the mods made of it");
                    same->second = std::move(f.second);
                    continue;
                }
                imported_whole.push_back(std::move(f));
            }
        }
    }

    /* The data tables: the cells of every mod that change a value of the game, the highest mod's
     * for each table, id and column, rewrite the game's files through the game's hook. The game's
     * values are those of the files below the layer, the mods' whole files included. */
    if (!tables.empty() && modding->table_import) {
        GameTables game;
        std::string game_error;
        read_game_tables(view, modding, game, game_error);
        if (!game.known)
            note("the game's data tables cannot be read" + (game_error.empty() ? std::string() : ": " + game_error) +
                 "; every cell of the mods' tables is taken as a change");
        struct Origin {
            std::string place;
            int line;
        };
        struct Merged {
            std::string value;
            Origin origin;
        };
        std::map<std::string, std::map<std::pair<std::string, std::string>, Merged>> cells; /* table, (id, column) */
        for (const auto &t : tables) {
            if (stopped())
                return abort_stopped();
            const ModFile &f = *t.second;
            std::vector<uint8_t> data;
            const std::string place = job.mods->mods[static_cast<size_t>(t.first)].manifest.id + std::string(": ") +
                                      (f.place.empty() ? f.path : f.place);
            if (!read_mod_file(job.mods->mods[static_cast<size_t>(t.first)], f.source, data,
                               mod_packs[static_cast<size_t>(t.first)].get())) {
                note(place + " is left out: it cannot be read");
                continue;
            }
            const std::string name = table_name(f.path);
            std::vector<TableCell> changed;
            std::string error;
            if (!changed_cells(game, name, data, changed, error)) {
                note(place + " is left out: " + error);
                continue;
            }
            for (const TableCell &c : changed)
                cells[name][{c.id, c.column}] = {c.value, {place, c.line}};
        }
        std::vector<ZGameTableCell> list;
        std::vector<const Origin *> origins;
        for (const auto &table : cells)
            for (const auto &cell : table.second) {
                list.push_back({table.first.c_str(), cell.first.first.c_str(), cell.first.second.c_str(),
                                cell.second.value.c_str()});
                origins.push_back(&cell.second.origin);
            }
        job.cells = list.size();
        struct Results {
            std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
            std::vector<std::string> problems;
            const std::vector<const Origin *> *origins;
            const std::vector<ZGameTableCell> *list;
        } results;
        results.origins = &origins;
        results.list = &list;
        char error[1024] = "";
        progress("tables", "", 0, list.size());
        const int r =
            list.empty()
                ? Z_OK
                : modding->table_import(
                      view, list.data(), static_cast<int>(list.size()),
                      [](void *user, const char *key, const void *data, size_t size) {
                          const uint8_t *p = static_cast<const uint8_t *>(data);
                          static_cast<Results *>(user)->files.push_back({key, std::vector<uint8_t>(p, p + size)});
                      },
                      [](void *user, int cell, const char *text) {
                          Results &results = *static_cast<Results *>(user);
                          if (cell < 0 || static_cast<size_t>(cell) >= results.origins->size())
                              return;
                          const Origin &o = *(*results.origins)[static_cast<size_t>(cell)];
                          const ZGameTableCell &c = (*results.list)[static_cast<size_t>(cell)];
                          results.problems.push_back(o.place + " line " + std::to_string(o.line) + ", id " + c.id +
                                                     ", column " + c.column + " is left out: " + text);
                      },
                      &results, error, sizeof(error));
        for (const std::string &p : results.problems)
            note(p);
        if (r != Z_OK) {
            note(std::string("the data tables of the mods are left out: ") + error);
        } else {
            job.table_files = results.files.size();
            for (auto &f : results.files) {
                std::string container;
                int member = -1;
                if (member_of(f.first, modding, container, member)) {
                    auto &slot = members[container][member];
                    slot = Replacement();
                    slot.mod = static_cast<int>(job.mods->mods.size());
                    slot.imported = true;
                    slot.bytes = std::move(f.second);
                    continue;
                }
                if (modding->feeds_twins(f.first.c_str()) || modding->is_container(f.first.c_str()))
                    changed.insert(f.first);
                auto same = std::find_if(imported_whole.begin(), imported_whole.end(),
                                         [&](const auto &e) { return e.first == f.first; });
                if (same != imported_whole.end()) {
                    note(f.first + " is written by the data tables over what the forms or the text tables of the "
                                   "mods made of it");
                    same->second = std::move(f.second);
                    continue;
                }
                imported_whole.push_back(std::move(f));
            }
        }
    }

    /* The glyph patches: each patch of text\glyphs\ (the highest mod's of each name), in the order of
     * their names, with the pictures beside it, drawn into the font as the patches before it left it. */
    std::vector<std::string> glyph_folders;
    if (!glyph_files.empty() && modding->glyph_patch) {
        const std::string folder = path + ".glyphs";
        std::error_code ec;
        fs::remove_all(folder, ec);
        fs::create_directories(folder, ec);
        glyph_folders.push_back(folder);
        bool ok = !ec;
        for (const auto &g : glyph_files) {
            std::vector<uint8_t> data;
            fs::path target = fs::path(folder);
            std::string name = g.first;
            std::replace(name.begin(), name.end(), '\\', '/');
            target /= fs::path(name);
            fs::create_directories(target.parent_path(), ec);
            if (!read_mod_file(job.mods->mods[static_cast<size_t>(g.second.first)], g.second.second, data,
                               mod_packs[static_cast<size_t>(g.second.first)].get())) {
                note(g.second.second + " is left out: it cannot be read");
                continue;
            }
            FILE *out = ok ? std::fopen(target.string().c_str(), "wb") : nullptr;
            ok = out && (data.empty() || std::fwrite(data.data(), 1, data.size(), out) == data.size());
            if (out)
                std::fclose(out);
        }
        if (!ok)
            note("the glyph patches of the mods are left out: cannot write " + folder);
        std::map<std::string, std::vector<uint8_t>> fonts;
        int patch_number = 0;
        for (const auto &g : glyph_files) {
            if (!ok)
                break;
            std::string name = g.first;
            if (lower_text(name).size() < 4 || lower_text(name).compare(name.size() - 4, 4, ".txt") != 0 ||
                name.find('\\') != std::string::npos)
                continue;
            struct Drawn {
                std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
            } drawn;
            char error[1024] = "";
            const std::string patch = (fs::path(folder) / name).string();
            const int r = modding->glyph_patch(
                view, patch.c_str(),
                [](void *user, const char *key, const void *data, size_t size) {
                    const uint8_t *p = static_cast<const uint8_t *>(data);
                    static_cast<Drawn *>(user)->files.push_back({key, std::vector<uint8_t>(p, p + size)});
                },
                nullptr, &drawn, error, sizeof(error));
            if (r != Z_OK) {
                note(std::string(ZMOD_GLYPHS_PREFIX) + name + " is left out: " + error);
                continue;
            }
            job.glyph_patches++;
            std::vector<std::pair<std::string, std::vector<uint8_t>>> font_files;
            for (auto &e : drawn.files) {
                if (e.first.rfind("twin:", 0) == 0 ||
                    (e.first.size() == 32 && e.first.find_first_not_of("0123456789abcdef") == std::string::npos)) {
                    /* The twin and its path entry: the patch's own, the last patch of a font wins. */
                    bool replaced = false;
                    for (auto &w : written)
                        if (w.first == e.first) {
                            w.second = e.second;
                            replaced = true;
                        }
                    if (!replaced)
                        written.push_back(e);
                    imported_keys.insert(e.first);
                } else {
                    fonts[e.first] = e.second;
                    font_files.push_back(e);
                }
            }
            /* The font goes above for the next patch. */
            const std::string pack = folder + "." + std::to_string(patch_number++) + ".zpk";
            glyph_folders.push_back(pack);
            if (write_pack(pack, job.identity, font_files) == Z_OK)
                zfs_mount_pack(view, pack.c_str(), ZMOD_LAYER_PRIORITY + 500 + patch_number, nullptr);
        }
        for (auto &font : fonts) {
            auto same = std::find_if(imported_whole.begin(), imported_whole.end(),
                                     [&](const auto &e) { return e.first == font.first; });
            if (same != imported_whole.end()) {
                note(font.first + " is written by the glyph patches over what earlier imports of the mods made of it");
                same->second = std::move(font.second);
                continue;
            }
            imported_whole.push_back({font.first, std::move(font.second)});
        }
    }

    /* The imported whole files go above the mods for what follows. */
    const std::string above_path = path + ".above.part";
    int above_mounts = 0;
    auto mount_above = [&](const std::vector<std::pair<std::string, std::vector<uint8_t>>> &entries,
                           const std::string &pack) -> int {
        if (entries.empty())
            return Z_OK;
        int result = write_pack(pack, job.identity, entries);
        if (result == Z_OK)
            result = zfs_mount_pack(view, pack.c_str(), ZMOD_LAYER_PRIORITY + above_mounts++, nullptr);
        if (result != Z_OK)
            copy_text(job.error, sizeof(job.error), "cannot write " + pack);
        return result;
    };
    int result = mount_above(imported_whole, above_path);

    /* The containers with members of mods: the members of the highest mod above the one that holds
     * the whole file, each over the members of the file the view gives. */
    std::vector<std::pair<std::string, std::vector<uint8_t>>> recomposed;
    done = 0;
    for (const auto &container : members) {
        if (result != Z_OK)
            break;
        if (stopped()) {
            result = Z_ERROR_BUSY;
            break;
        }
        progress("mods", container.first, ++done, members.size());
        auto top = whole.find(container.first);
        const int above = top == whole.end() ? -1 : top->second;
        std::vector<uint8_t> original;
        if (!read_view(view, container.first, original) || original.empty()) {
            note("the members of " + container.first + " are left out: the game has no such file");
            continue;
        }
        Split split;
        char error[512] = "";
        if (modding->split(container.first.c_str(), original.data(), original.size(), take_member, &split, error,
                           sizeof(error)) < 0) {
            note("the members of " + container.first + " are left out: " + error);
            continue;
        }
        std::vector<std::vector<uint8_t>> replacements(split.members.size());
        std::vector<bool> replaced(split.members.size(), false);
        bool any = false;
        for (const auto &m : container.second) {
            const int member = m.first;
            const Replacement &r = m.second;
            if (r.mod < above)
                continue; /* the whole file of a higher mod hides it */
            const std::string name = container.first + "#" + std::to_string(member);
            if (member < 0 || static_cast<size_t>(member) >= split.members.size()) {
                note(name + " is left out: " + container.first + " has " + std::to_string(split.members.size()) +
                     " members");
                continue;
            }
            if (r.imported)
                replacements[static_cast<size_t>(member)] = r.bytes;
            else if (!read_mod_file(job.mods->mods[static_cast<size_t>(r.mod)], r.path,
                                    replacements[static_cast<size_t>(member)],
                                    mod_packs[static_cast<size_t>(r.mod)].get())) {
                note(r.path + " is left out: it cannot be read");
                continue;
            }
            replaced[static_cast<size_t>(member)] = true;
            any = true;
        }
        if (!any)
            continue;
        std::vector<ZGameBytes> list;
        for (size_t n = 0; n < split.members.size(); n++) {
            const std::vector<uint8_t> &bytes = replaced[n] ? replacements[n] : split.members[n];
            list.push_back({bytes.data(), bytes.size()});
        }
        std::vector<uint8_t> joined;
        if (modding->join(container.first.c_str(), original.data(), original.size(), list.data(),
                          static_cast<int>(list.size()), append_bytes, &joined, error, sizeof(error)) != Z_OK) {
            note("the members of " + container.first + " are left out: " + error);
            continue;
        }
        changed.insert(container.first);
        recomposed.push_back({container.first, std::move(joined)});
    }
    job.containers = recomposed.size();
    const std::string containers_path = path + ".containers.part";
    if (result == Z_OK)
        result = mount_above(recomposed, containers_path);

    /* The twins of what changed, written apart first: an entry that an import gave takes the place
     * of the builder's of the same key. */
    const std::string twins_path = path + ".twins.part";
    bool twins_written = false;
    if (result == Z_OK && !changed.empty()) {
        ZpkWriter *writer = zpk_writer_create(twins_path.c_str(), ZPK_KIND_OVERRIDE, job.identity, 1);
        if (!writer) {
            result = Z_ERROR_IO;
            copy_text(job.error, sizeof(job.error), "cannot write " + twins_path);
        } else {
            std::vector<std::string> paths(changed.begin(), changed.end());
            std::vector<const char *> list;
            for (const std::string &p : paths)
                list.push_back(p.c_str());
            ZGameTwinJob twins = {};
            twins.files = view;
            twins.main_pack = job.main_pack;
            twins.changed = list.data();
            twins.changed_count = static_cast<int>(list.size());
            twins.writer = writer;
            twins.progress = job.progress;
            twins.stop_requested = job.stop_requested;
            twins.note = job.note;
            twins.user = job.user;
            result = modding->build_twins(&twins);
            job.twins = twins.twins_written;
            job.paths = twins.paths_written;
            if (result == Z_OK) {
                result = zpk_writer_finish(writer);
                twins_written = result == Z_OK;
            } else {
                zpk_writer_abort(writer);
                copy_text(job.error, sizeof(job.error), twins.error[0] ? twins.error : "the twins cannot be built");
            }
        }
    }

    /* The layer: the recomposed containers, the imported files, the imports' entries, the twins. */
    const std::string part = path + ".part";
    ZpkWriter *writer = result == Z_OK ? zpk_writer_create(part.c_str(), ZPK_KIND_OVERRIDE, job.identity, 3) : nullptr;
    if (result == Z_OK && !writer) {
        result = Z_ERROR_IO;
        copy_text(job.error, sizeof(job.error), "cannot write " + part);
    }
    std::set<std::string> keys;
    auto add = [&](const std::string &key, const void *data, size_t size) {
        if (result == Z_OK && keys.insert(key).second)
            result = zpk_writer_add(writer, key.c_str(), data, size, 0, 0);
    };
    for (const auto &e : recomposed)
        add(e.first, e.second.data(), e.second.size());
    for (const auto &e : imported_whole)
        add(e.first, e.second.data(), e.second.size());
    for (const auto &e : written)
        add(e.first, e.second.data(), e.second.size());
    if (result == Z_OK && twins_written) {
        int error = 0;
        ZpkPack *twins = zpk_open(twins_path.c_str(), &error);
        std::vector<uint8_t> data;
        for (uint64_t i = 0, n = twins ? zpk_entry_count(twins) : 0; i < n && result == Z_OK; i++) {
            ZpkEntryInfo entry;
            if (zpk_entry_info(twins, i, &entry) != Z_OK)
                continue;
            data.resize(static_cast<size_t>(entry.size));
            if (zpk_read(twins, i, 0, data.data(), data.size()) == Z_OK)
                add(entry.key, data.data(), data.size());
        }
        if (!twins)
            result = error ? error : Z_ERROR_IO;
        zpk_close(twins);
    }
    if (writer) {
        add(".manifest", plan.identity_text.data(), plan.identity_text.size());
        if (result == Z_OK) {
            result = zpk_writer_finish(writer);
            if (result != Z_OK)
                copy_text(job.error, sizeof(job.error), "cannot finish " + part);
        } else {
            zpk_writer_abort(writer);
        }
    }
    zfs_destroy(view);
    for (const std::string &g : glyph_folders) {
        std::error_code ec;
        fs::remove_all(g, ec);
    }
    remove_quietly(above_path);
    remove_quietly(containers_path);
    remove_quietly(twins_path);
    if (result != Z_OK) {
        if (result == Z_ERROR_BUSY)
            copy_text(job.error, sizeof(job.error), "stopped");
        remove_quietly(part);
        return result;
    }
    std::error_code ec;
    fs::rename(part, path, ec);
    if (ec) {
        remove_quietly(part);
        copy_text(job.error, sizeof(job.error), "cannot write " + path);
        return Z_ERROR_IO;
    }
    return Z_OK;
}

} // namespace

int zmod_layer_prepare(ZmodLayerJob *job) {
    if (!job || !job->game || !job->mods || !job->main_pack || !job->cache_folder)
        return Z_ERROR_INVALID_ARGUMENT;
    job->needed = job->built = false;
    job->path[0] = job->error[0] = 0;
    std::memset(job->identity, 0, sizeof(job->identity));
    job->containers = job->forms = job->texts = job->text_files = job->glyph_patches = 0;
    job->cells = job->table_files = job->twins = job->paths = 0;
    job->seconds = 0.0;
    const ZGameModding *modding = job->game->modding;
    if (!modding || zmod_list_count(job->mods) == 0)
        return Z_OK;
    LayerPlan plan;
    std::vector<PackHandle> mod_packs;
    plan_layer(*job, plan, mod_packs);
    hash128(plan.identity_text.data(), plan.identity_text.size(), job->identity);
    if (!plan.needed)
        return Z_OK;
    job->needed = true;
    std::string folder = job->cache_folder;
    if (!folder.empty() && folder.back() != '/' && folder.back() != '\\')
        folder += '/';
    const std::string path = folder + hex_text(job->identity, 16) + ".zpk";
    copy_text(job->path, sizeof(job->path), path);
    std::error_code ec;
    fs::create_directories(folder, ec);
    const int keep = job->keep > 0 ? job->keep : kDefaultKeep;
    int error = 0;
    if (ZpkPack *existing = zpk_open(path.c_str(), &error)) {
        zpk_close(existing);
        /* In use now: the newest of the folder. */
        fs::last_write_time(path, fs::file_time_type::clock::now(), ec);
        keep_newest(folder, path, keep);
        return Z_OK;
    }
    remove_quietly(path);
    ZfsSystem *view = open_view(*job);
    const uint64_t start = zp_time_ns();
    int result = build_layer(*job, view, plan, mod_packs, path); /* destroys the view */
    job->seconds = static_cast<double>(zp_time_ns() - start) / 1e9;
    if (result != Z_OK)
        return result;
    job->built = true;
    zlog_write(log_channel(), ZLOG_INFO,
               "the generated layer %s was built in %.2f s: %llu containers recomposed, %llu twins and %llu twin "
               "paths, %llu rows of text tables rewriting %llu files, %llu glyph patches, %llu cells of data tables "
               "rewriting %llu files",
               path.c_str(), job->seconds, static_cast<unsigned long long>(job->containers),
               static_cast<unsigned long long>(job->twins), static_cast<unsigned long long>(job->paths),
               static_cast<unsigned long long>(job->texts), static_cast<unsigned long long>(job->text_files),
               static_cast<unsigned long long>(job->glyph_patches), static_cast<unsigned long long>(job->cells),
               static_cast<unsigned long long>(job->table_files));
    keep_newest(folder, path, keep);
    return Z_OK;
}
