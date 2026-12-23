/* zmod: extract the game's files with their editable forms and its text as tables, make, check,
 * compare and pack mods. See zmod_tool.h and docs/modding/.
 *
 * Inside the tool every file is a key, as the packs and the mounted mods hold it: a game path with
 * '\' between its parts, a member "<container>#<n>", a form "<path>.edit\<name>" (the pictures of a
 * twin as NN.png with an index.txt, and the forms the game's export_forms hook writes), a twin path
 * entry "twin:<path>". On disk, below an extracted tree or a mod folder, each key has its place in
 * the layout of zmod.h: one folder per kind (textures, models, sounds, text, movies, files) with
 * the game path inside it. */
#include "zmod_tool.h"

#include "engine/zgc_font_twin.h"
#include "engine/zgc_texture_twin.h"
#include "zohar/zcfg.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zmod.h"
#include "zohar/zp.h"
#include "zohar/zr.h"

#include <xxhash.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;

const char kStateName[] = ".zmod-extract"; /* what an extraction has written, for the next run */
const char kManifestName[] = "mod.toml";

/* ---- Text and bytes ---- */

std::string lower_text(std::string text) {
    for (char &c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

bool ends_with(const std::string &text, const std::string &suffix) {
    return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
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

bool is_hex_key(const std::string &text) {
    return text.size() == 32 && text.find_first_not_of("0123456789abcdef") == std::string::npos;
}

void hash128(const void *data, size_t size, uint8_t out[16]) {
    zfs_content_key(data, size, out);
}

std::string size_text(uint64_t bytes) {
    char text[64];
    if (bytes >= (uint64_t(1) << 30))
        std::snprintf(text, sizeof(text), "%.2f GiB", static_cast<double>(bytes) / (1 << 30));
    else if (bytes >= (uint64_t(1) << 20))
        std::snprintf(text, sizeof(text), "%.1f MiB", static_cast<double>(bytes) / (1 << 20));
    else
        std::snprintf(text, sizeof(text), "%llu bytes", static_cast<unsigned long long>(bytes));
    return text;
}

/* A game path from a path the user typed: '/' as '\', no leading or doubled separators. */
std::string game_path(const std::string &typed) {
    std::string path;
    for (char c : typed) {
        if (c == '/')
            c = '\\';
        if (c == '\\' && (path.empty() || path.back() == '\\'))
            continue;
        path += c;
    }
    while (!path.empty() && path.back() == '\\')
        path.pop_back();
    return path;
}

/* The place of a key in the layout of a mod folder ("textures/data/x.xtx/03.png"); kind is the kind
 * of an index.txt (zmod_path_of_key). */
std::string place_of(const std::string &key, int kind = 0) {
    char place[2048];
    zmod_path_of_key(key.c_str(), kind, place, sizeof(place));
    return place;
}

int kind_of(const std::string &key, int kind = 0) {
    char place[2048];
    return zmod_path_of_key(key.c_str(), kind, place, sizeof(place));
}

/* The file below a tree of a key. */
fs::path disk_path(const fs::path &root, const std::string &key, int kind = 0) {
    return root / fs::path(place_of(key, kind));
}

/* The key of a file below a tree by its path below it, empty when it is no file of the layout. */
std::string key_of(const fs::path &relative, int *kind = nullptr) {
    char key[2048];
    const int found = zmod_key_of_path(relative.generic_string().c_str(), key, sizeof(key));
    if (kind)
        *kind = found;
    return found == ZMOD_KIND_NONE ? std::string() : std::string(key);
}

bool read_disk(const fs::path &path, std::vector<uint8_t> &data) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !in.bad();
}

bool write_disk(const fs::path &path, const void *data, size_t size) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    const fs::path part = path.string() + ".part";
    {
        std::ofstream out(part, std::ios::binary);
        out.write(static_cast<const char *>(data), static_cast<std::streamsize>(size));
        out.flush();
        if (!out) {
            out.close();
            fs::remove(part, ec);
            return false;
        }
    }
    fs::rename(part, path, ec);
    if (ec) {
        std::error_code rm_ec;
        fs::remove(part, rm_ec);
        return false;
    }
    return true;
}

fs::path trim_trailing_slash(const fs::path &path) {
    fs::path n = path.lexically_normal();
    while (n.has_relative_path() && (n.filename().empty() || n.filename() == "."))
        n = n.parent_path();
    return n;
}

/* The XXH3-128 hash of a file on disk, as the packs store their entries' hashes. */
bool hash_disk(const fs::path &path, uint8_t out[16]) {
    std::FILE *f = std::fopen(path.string().c_str(), "rb");
    if (!f)
        return false;
    XXH3_state_t *state = XXH3_createState();
    XXH3_128bits_reset(state);
    std::vector<uint8_t> buffer(1 << 20);
    size_t n;
    while ((n = std::fread(buffer.data(), 1, buffer.size(), f)) > 0)
        XXH3_128bits_update(state, buffer.data(), n);
    const bool ok = !std::ferror(f);
    std::fclose(f);
    XXH128_canonical_t canonical;
    XXH128_canonicalFromHash(&canonical, XXH3_128bits_digest(state));
    XXH3_freeState(state);
    std::memcpy(out, canonical.digest, 16);
    return ok;
}

/* Whether the file on disk holds bytes of this size and hash. */
bool disk_has(const fs::path &path, uint64_t size, const uint8_t hash[16]) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || fs::file_size(path, ec) != size)
        return false;
    uint8_t got[16];
    return hash_disk(path, got) && std::memcmp(got, hash, 16) == 0;
}

/* ---- Patterns ----
 *
 * A pattern is a game path with '/' or '\' between its parts, '*' for any characters inside one
 * part, '**' for any characters across parts and '?' for one character, compared without case. A
 * path is chosen when the pattern matches it or one of the folders it lies in. */

bool glob(const char *p, const char *t) {
    for (; *p; p++, t++) {
        if (*p == '*') {
            const bool across = p[1] == '*';
            const char *rest = p + (across ? 2 : 1);
            for (const char *at = t;; at++) {
                if (glob(rest, at))
                    return true;
                if (!*at || (!across && *at == '\\'))
                    return false;
            }
        }
        if (!*t ||
            (*p != '?' && std::tolower(static_cast<unsigned char>(*p)) != std::tolower(static_cast<unsigned char>(*t))))
            return false;
        if (*p == '?' && *t == '\\')
            return false;
    }
    return *t == 0;
}

bool chosen(const std::vector<std::string> &patterns, const std::string &path) {
    if (patterns.empty())
        return true;
    for (const std::string &pattern : patterns) {
        if (glob(pattern.c_str(), path.c_str()))
            return true;
        for (size_t at = path.find('\\'); at != std::string::npos; at = path.find('\\', at + 1))
            if (glob(pattern.c_str(), path.substr(0, at).c_str()))
                return true;
    }
    return false;
}

/* ---- The command line ---- */

struct Options {
    std::vector<std::string> words; /* the command and its operands */
    std::string game, data_dir, pack, mods_folder;
    std::vector<std::string> mods; /* --mod */
    std::string id, name, version, author, description;
    std::string project_pack;
    bool raw = false, with_mods = false, quiet = false, verify = false;
};

/* ---- A game and its files ---- */

struct Context {
    const ZGameModule *game = nullptr;
    const ZGameModding *modding = nullptr;
    Options options;
    std::string main_pack; /* the game's main pack: the packs of the discs and render.zpk beside it */
    /* The program's data pack of the game, <id>.project.zpk: its text tables. Empty when it is not found. */
    std::string project_pack;
};

std::string folder_of(const std::string &file) {
    return fs::path(file).parent_path().string();
}

std::string user_folder(int which, const std::string &id, const char *below) {
    char folder[1024];
    if (zp_path(which, folder, sizeof(folder)) != Z_OK)
        return std::string();
    return std::string(folder) + id + below;
}

std::string mods_folder(const Context &c) {
    if (!c.options.mods_folder.empty())
        return c.options.mods_folder;
    return user_folder(ZP_PATH_MODS, c.game->id, "/");
}

struct GamePack {
    std::string path;
    bool render;
};

/* The game's packs: the main pack, the pack of each disc that has one, and the render packs. */
std::vector<GamePack> game_packs(const Context &c, bool with_render) {
    std::vector<GamePack> packs = {{c.main_pack, false}};
    const fs::path folder = folder_of(c.main_pack);
    for (int d = 0; d < c.game->disc_count; d++)
        if (c.game->discs[d].pack)
            packs.push_back({(folder / c.game->discs[d].pack).string(), false});
    if (with_render) {
        packs.push_back({(folder / "render.zpk").string(), true});
        for (int d = 0; d < c.game->disc_count; d++)
            if (c.game->discs[d].render_pack && std::strcmp(c.game->discs[d].render_pack, "render.zpk") != 0)
                packs.push_back({(folder / c.game->discs[d].render_pack).string(), true});
    }
    return packs;
}

/* The setting files.mods.<id> of the user's settings file: the ids of the active mods. */
std::string active_setting(const Context &c) {
    char folder[1024];
    if (zp_path(ZP_PATH_CONFIG, folder, sizeof(folder)) != Z_OK)
        return std::string();
    ZcfgRegistry *settings = zcfg_registry_create();
    const std::string key = std::string("files.mods.") + c.game->id;
    ZcfgMeta meta = {nullptr, ZCFG_APPLY_RESTART};
    ZcfgOption *option = zcfg_register_string(settings, key.c_str(), "", &meta);
    zcfg_load(settings, (std::string(folder) + "settings.toml").c_str());
    std::string value = option ? zcfg_get_string(option) : "";
    zcfg_registry_destroy(settings);
    return value;
}

void print_problem(void *user, const char *text) {
    (void)user;
    std::fprintf(stderr, "zmod: %s\n", text);
}

/* The active mods, as a session mounts them: those of the setting found in the mods folder, then
 * those of --mod. The caller destroys the list. */
ZmodList *active_mods(const Context &c, bool quiet) {
    ZmodList *found = zmod_list_create();
    zmod_discover(found, mods_folder(c).c_str(), c.game->id);
    ZmodList *active = zmod_list_create();
    zmod_activate(found, active_setting(c).c_str(), active, quiet ? nullptr : print_problem, nullptr);
    zmod_list_destroy(found);
    for (const std::string &path : c.options.mods)
        zmod_list_add(active, path.c_str(), c.game->id);
    return active;
}

/* The game's files as a session reads them: the packs, every disc visible, and with mods the active
 * mods and their generated layer above them. */
struct View {
    ZfsSystem *files = nullptr;
    ZmodList *mods = nullptr;
    std::string layer;              /* the generated layer mounted, empty for none */
    std::vector<std::string> paths; /* the game's files: the main and disc packs' paths, and the mods' new files */
    std::map<std::string, uint64_t> sizes;
    /* The twins that have path entries, by the game path they belong to: "kosmos.xtx", "x.a#2", "x.lex#set". */
    std::map<std::string, std::vector<std::string>> twins;
    std::set<std::string> twin_names;
    std::vector<std::string> notes;
    View() = default;
    View(const View &) = delete;
    View &operator=(const View &) = delete;
    ~View() {
        if (files)
            zfs_destroy(files);
        if (mods)
            zmod_list_destroy(mods);
    }
};

/* The game path a twin's path entry belongs to: the name without "#set", "#<n>" and "@<n>" at its end. */
std::string twin_owner(std::string name) {
    for (;;) {
        if (ends_with(name, "#set")) {
            name.resize(name.size() - 4);
            continue;
        }
        const size_t mark = name.find_last_of("#@");
        if (mark != std::string::npos && mark + 1 < name.size() &&
            name.find_first_not_of("0123456789", mark + 1) == std::string::npos) {
            name.resize(mark);
            continue;
        }
        const size_t bar = name.rfind('|');
        if (bar != std::string::npos && bar > 0 && name.find_first_of("\\/", bar + 1) == std::string::npos) {
            name.resize(bar);
            continue;
        }
        return name;
    }
}

void add_twin_names(View &view, const ZpkPack *pack) {
    for (uint64_t i = 0, n = zpk_entry_count(pack); i < n; i++) {
        ZpkEntryInfo entry;
        if (zpk_entry_info(pack, i, &entry) != Z_OK || std::strncmp(entry.key, "twin:", 5) != 0 || entry.size != 16)
            continue;
        const std::string name = entry.key + 5;
        /* Entries found by a key computed from the bytes, not by a path. */
        if (name.rfind("effect:", 0) == 0 || name.rfind("bxx:", 0) == 0)
            continue;
        if (view.twin_names.insert(name).second)
            view.twins[twin_owner(name)].push_back(name);
    }
}

void layer_progress(void *user, const ZGameConvertProgress *p) {
    (void)user;
    std::fprintf(stderr, "\rzmod: the mods' layer: %s %llu/%llu   ", p->stage,
                 static_cast<unsigned long long>(p->files_done), static_cast<unsigned long long>(p->files_total));
}

bool open_view(const Context &c, bool with_mods, View &view) {
    view.files = zfs_create(1);
    std::map<std::string, std::string> seen; /* path -> content hash */
    const std::vector<GamePack> packs = game_packs(c, true);
    for (size_t k = 0; k < packs.size(); k++) {
        ZpkPack *pack = nullptr;
        const int result = zfs_mount_pack(view.files, packs[k].path.c_str(), 0, &pack);
        if (result != Z_OK) {
            if (k == 0) {
                std::fprintf(stderr, "zmod: cannot open the main pack %s (%d), give --pack or --data-dir\n",
                             packs[k].path.c_str(), result);
                return false;
            }
            continue;
        }
        if (packs[k].render) {
            add_twin_names(view, pack);
            continue;
        }
        for (uint64_t i = 0, n = zpk_entry_count(pack); i < n; i++) {
            ZpkEntryInfo entry;
            /* ".manifest" describes the pack, it is no file of the game. */
            if (zpk_entry_info(pack, i, &entry) != Z_OK || std::strcmp(entry.key, ".manifest") == 0)
                continue;
            const std::string hash = hex_text(entry.content_hash, 16);
            auto known = seen.find(entry.key);
            if (known == seen.end()) {
                seen[entry.key] = hash;
                view.paths.push_back(entry.key);
                view.sizes[entry.key] = entry.size;
            } else if (known->second != hash) {
                view.notes.push_back(std::string(entry.key) + ": " + fs::path(packs[k].path).filename().string() +
                                     " holds another file of this path than the pack before it, whose file is "
                                     "taken");
            }
        }
    }
    zfs_set_disc(view.files, ZFS_DISC_ALL);
    if (!c.project_pack.empty())
        zfs_mount_pack(view.files, c.project_pack.c_str(), -1, nullptr);
    if (with_mods) {
        view.mods = active_mods(c, c.options.quiet);
        const int mounted = zmod_mount(view.files, view.mods, zlog_channel("zmod"));
        for (int i = 0; i < zmod_list_count(view.mods); i++) {
            const ZmodInfo *mod = zmod_list_at(view.mods, i);
            if (!mod->valid)
                continue;
            zmod_files(
                mod,
                [](void *user, const char *path, const char *, uint64_t size) {
                    View &v = *static_cast<View *>(user);
                    const std::string p = path;
                    if (p.empty() || p.find(ZMOD_FORMS_SUFFIX "\\") != std::string::npos || p.rfind("twin:", 0) == 0 ||
                        p.rfind(ZMOD_TEXT_PREFIX, 0) == 0 || is_hex_key(p) || v.sizes.count(p))
                        return;
                    v.paths.push_back(p);
                    v.sizes[p] = size;
                },
                &view);
        }
        if (mounted > 0) {
            const std::string cache = user_folder(ZP_PATH_USER_DATA, c.game->id, "/modcache/");
            ZmodLayerJob job = {};
            job.game = c.game;
            job.mods = view.mods;
            job.main_pack = c.main_pack.c_str();
            job.project_pack = c.project_pack.empty() ? nullptr : c.project_pack.c_str();
            job.cache_folder = cache.c_str();
            job.progress = c.options.quiet ? nullptr : layer_progress;
            const int result = zmod_layer_prepare(&job);
            if (!c.options.quiet && job.built)
                std::fprintf(stderr, "\n");
            if (result != Z_OK) {
                std::fprintf(stderr, "zmod: the mods' layer cannot be built: %s\n", job.error);
                return false;
            }
            if (job.needed) {
                ZpkPack *layer = nullptr;
                if (zfs_mount_pack(view.files, job.path, ZMOD_LAYER_PRIORITY, &layer) == Z_OK) {
                    view.layer = job.path;
                    add_twin_names(view, layer);
                }
            }
        }
        std::sort(view.paths.begin(), view.paths.end());
    }
    return true;
}

bool view_has(const View &view, const std::string &path) {
    ZfsFile *f = zfs_open(view.files, path.c_str());
    zfs_close(f);
    return f != nullptr;
}

bool view_read(const View &view, const std::string &path, std::vector<uint8_t> &data) {
    ZfsFile *f = zfs_open(view.files, path.c_str());
    if (!f)
        return false;
    data.resize(static_cast<size_t>(zfs_size(f)));
    const bool ok = data.empty() || zfs_read(f, 0, data.data(), static_cast<int64_t>(data.size())) == Z_OK;
    zfs_close(f);
    return ok;
}

/* The content hash of a file of the view: the one its pack stores, or the hash of its bytes. */
bool view_hash(const View &view, const std::string &path, uint8_t hash[16]) {
    if (zfs_content_hash(view.files, path.c_str(), hash))
        return true;
    std::vector<uint8_t> data;
    if (!view_read(view, path, data))
        return false;
    hash128(data.data(), data.size(), hash);
    return true;
}

/* ---- Containers ---- */

/* A member path "<container>#<n>" of a container of the game: the container and n. */
bool member_of(const Context &c, const std::string &path, std::string &container, int &member) {
    const size_t mark = path.rfind('#');
    if (!c.modding || !c.modding->is_container || mark == std::string::npos || mark + 1 >= path.size() ||
        path.size() - mark > 10 || path.find_first_not_of("0123456789", mark + 1) != std::string::npos)
        return false;
    container = path.substr(0, mark);
    if (!c.modding->is_container(container.c_str()))
        return false;
    member = std::atoi(path.c_str() + mark + 1);
    return true;
}

bool split_members(const Context &c, const std::string &path, const std::vector<uint8_t> &data,
                   std::vector<std::vector<uint8_t>> &members, std::string &error) {
    members.clear();
    char why[512] = "";
    const int count = c.modding->split(
        path.c_str(), data.data(), data.size(),
        [](void *user, int index, const void *bytes, size_t size) {
            auto &list = *static_cast<std::vector<std::vector<uint8_t>> *>(user);
            if (index < 0)
                return;
            if (static_cast<size_t>(index) >= list.size())
                list.resize(static_cast<size_t>(index) + 1);
            const uint8_t *p = static_cast<const uint8_t *>(bytes);
            list[static_cast<size_t>(index)].assign(p, p + size);
        },
        &members, why, sizeof(why));
    if (count < 0) {
        error = why;
        return false;
    }
    return true;
}

/* ---- The pictures of a twin ---- */

struct Picture {
    std::string name; /* NN.png */
    int width = 0, height = 0;
    std::vector<uint8_t> rgba; /* alpha on the original's scale */
    std::string line;          /* its line of index.txt */
};

/* The key of the twin of a game path, a member or a set: the one its path entry "twin:<name>" holds,
 * or else the content key of its bytes (bytes, or the hash the pack stores for a file), by which the
 * games find the twins of files whose path their code does not know (the members of Episode I's
 * scene archives, Episode II's texture files). */
bool twin_key(const View &view, const std::string &name, const std::vector<uint8_t> *bytes, uint8_t key[16]) {
    std::vector<uint8_t> entry;
    if (view_read(view, "twin:" + name, entry) && entry.size() == 16) {
        std::memcpy(key, entry.data(), 16);
        return true;
    }
    if (bytes)
        hash128(bytes->data(), bytes->size(), key);
    else if (!zfs_content_hash(view.files, name.c_str(), key))
        return false;
    const void *data = nullptr;
    size_t size = 0;
    if (zfs_twin_open(view.files, key, &data, &size) != Z_OK)
        return false;
    zfs_twin_release(view.files, data);
    return true;
}

/* The bytes of the twin of a key. */
bool twin_bytes(const View &view, const uint8_t key_bytes[16], std::vector<uint8_t> &twin) {
    std::vector<uint8_t> key(key_bytes, key_bytes + 16);
    const void *data = nullptr;
    size_t size = 0;
    if (zfs_twin_open(view.files, key.data(), &data, &size) != Z_OK)
        return false;
    const uint8_t *p = static_cast<const uint8_t *>(data);
    twin.assign(p, p + size);
    zfs_twin_release(view.files, data);
    return true;
}

uint32_t get_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}

/* The pictures of a twin as the games make images of them: the images of a texture set twin, the
 * sheets of a font twin (the coverage as the grey, the original's opaque alpha where it is not 0).
 * False for a twin of another kind (a model), which has no pictures. */
bool twin_pictures(const std::vector<uint8_t> &twin, std::vector<Picture> &pictures) {
    pictures.clear();
    if (twin.size() < 8)
        return false;
    std::string error;
    char name[ZR_TWIN_IMAGE_NAME_CHARS];
    if (get_u32(twin.data()) == zgc::kTextureTwinMagic) {
        zgc::TextureTwinView view;
        if (!zgc::parse_texture_twin(twin.data(), twin.size(), view, error))
            return false;
        for (size_t i = 0; i < view.images.size(); i++) {
            const zgc::TextureTwinImage &image = view.images[i];
            Picture p;
            zr_twin_image_name(static_cast<int>(i), name);
            p.name = name;
            p.width = static_cast<int>(image.width);
            p.height = static_cast<int>(image.height);
            p.rgba.assign(image.rgba, image.rgba + static_cast<size_t>(image.width) * image.height * 4);
            char line[192];
            std::snprintf(line, sizeof(line), "%s %u x %u base 0x%X width %u format 0x%02X x %u y %u palette 0x%X",
                          name, image.width, image.height, image.window.base_block, image.window.buffer_width,
                          image.window.pixel_format, image.window.x, image.window.y, image.window.palette_block);
            p.line = line;
            pictures.push_back(std::move(p));
        }
        return true;
    }
    if (get_u32(twin.data()) == zgc::kFontTwinMagic) {
        zgc::FontTwinView view;
        if (!zgc::parse_font_twin(twin.data(), twin.size(), view, error))
            return false;
        /* The opaque alpha of the font's palettes, on the original's scale (port/x1_font.c, x2_font.c). */
        const uint8_t kOpaque = 0x80;
        for (uint32_t s = 0; s < view.sheet_count; s++) {
            Picture p;
            zr_twin_image_name(static_cast<int>(s), name);
            p.name = name;
            p.width = static_cast<int>(view.sheet_width);
            p.height = static_cast<int>(view.sheet_height);
            const uint8_t *coverage = view.sheet(s);
            const size_t count = static_cast<size_t>(view.sheet_width) * view.sheet_height;
            p.rgba.resize(count * 4);
            for (size_t i = 0; i < count; i++) {
                const uint8_t level = coverage[i];
                p.rgba[i * 4 + 0] = level;
                p.rgba[i * 4 + 1] = level;
                p.rgba[i * 4 + 2] = level;
                p.rgba[i * 4 + 3] = level ? kOpaque : 0;
            }
            p.line =
                std::string(name) + " " + std::to_string(p.width) + " x " + std::to_string(p.height) + " font sheet";
            pictures.push_back(std::move(p));
        }
        return true;
    }
    return false;
}

/* Whether a PNG shows the picture: the same size and the same pixels once its alpha is on the
 * original's scale, as the program would load it. */
bool png_shows(const std::vector<uint8_t> &png, const Picture &picture) {
    int w = 0, h = 0;
    uint8_t *rgba = nullptr;
    if (png.empty() || zr_image_read_png(png.data(), png.size(), &w, &h, nullptr, nullptr, &rgba) != Z_OK)
        return false;
    bool same = w == picture.width && h == picture.height;
    const bool keeps = zr_image_png_keeps_alpha(picture.rgba.data(), picture.width, picture.height);
    for (size_t i = 0; same && i < picture.rgba.size(); i++) {
        const bool alpha = i % 4 == 3;
        const uint8_t got = alpha ? zr_image_alpha_from_png(rgba[i], keeps) : rgba[i];
        const uint8_t want = alpha ? picture.rgba[i] : picture.rgba[i];
        same = got == want;
    }
    zr_image_free_png(rgba);
    return same;
}

/* The editable forms a game's hook writes for a path. */
bool export_forms(const Context &c, const View &view, const std::string &path, const std::vector<uint8_t> &data,
                  std::map<std::string, std::vector<uint8_t>> &forms, std::string &error) {
    forms.clear();
    if (!c.modding || !c.modding->export_forms)
        return true;
    char why[512] = "";
    const int result = c.modding->export_forms(
        view.files, path.c_str(), data.data(), data.size(),
        [](void *user, const char *name, const void *bytes, size_t size) {
            auto &out = *static_cast<std::map<std::string, std::vector<uint8_t>> *>(user);
            const uint8_t *p = static_cast<const uint8_t *>(bytes);
            out[name].assign(p, p + size);
        },
        &forms, why, sizeof(why));
    if (result < 0) {
        error = why;
        return false;
    }
    return true;
}

/* ---- Text tables ---- */

struct TextRowCopy {
    std::string id, context, text, source;
};

void append_text(void *user, const char *data, size_t size) {
    static_cast<std::string *>(user)->append(data, size);
}

/* The rows of the game's text by their tables, from the game's text hook. */
bool export_text(const Context &c, const View &view, std::map<std::string, std::vector<TextRowCopy>> &tables,
                 std::string &error) {
    if (!c.modding || !c.modding->text_export)
        return true;
    std::vector<const char *> paths;
    for (const std::string &p : view.paths)
        paths.push_back(p.c_str());
    char why[1024] = "";
    const int count = c.modding->text_export(
        view.files, paths.data(), static_cast<int>(paths.size()),
        [](void *user, const ZGameTextRow *r) {
            auto &tables = *static_cast<std::map<std::string, std::vector<TextRowCopy>> *>(user);
            tables[r->file].push_back({r->id, r->context ? r->context : "", r->text, r->source ? r->source : ""});
        },
        &tables, why, sizeof(why));
    if (count < 0) {
        error = why;
        return false;
    }
    return true;
}

/* The rows of a text table, by id: its original and its text. */
struct TableRows {
    std::vector<std::string> order;
    std::map<std::string, std::pair<std::string, std::string>> rows;
    std::map<std::string, int> lines;
    std::map<std::string, std::string> contexts;
};

bool parse_table(const std::vector<uint8_t> &data, TableRows &table, std::string &error) {
    char why[512] = "";
    const int r = zmod_text_parse(
        data.data(), data.size(),
        [](void *user, const ZmodTextRow *row) {
            TableRows &t = *static_cast<TableRows *>(user);
            t.order.push_back(row->id);
            t.rows[row->id] = {row->original, row->text};
            t.lines[row->id] = row->line;
            t.contexts[row->id] = row->context;
        },
        &table, why, sizeof(why));
    if (r < 0) {
        error = why;
        return false;
    }
    return true;
}

/* ---- Data tables ---- */

/* A table of the game's data, as the game's hook gives it. */
struct GameTableCopy {
    std::vector<std::string> sources;
    std::vector<std::string> columns;
    std::vector<std::vector<std::string>> rows;
    std::map<std::string, size_t> index; /* row by id */
};

/* The game's data tables by name. */
bool export_data_tables(const Context &c, const View &view, std::map<std::string, GameTableCopy> &tables,
                        std::string &error) {
    if (!c.modding || !c.modding->table_export)
        return true;
    char why[1024] = "";
    const int count = c.modding->table_export(
        view.files,
        [](void *user, const ZGameTable *t) {
            GameTableCopy &copy = (*static_cast<std::map<std::string, GameTableCopy> *>(user))[t->name];
            std::string sources = t->source ? t->source : "";
            for (size_t at = 0; at <= sources.size();) {
                const size_t semi = std::min(sources.find(';', at), sources.size());
                if (semi > at)
                    copy.sources.push_back(sources.substr(at, semi - at));
                at = semi + 1;
            }
            copy.columns.assign(t->columns, t->columns + t->column_count);
            for (int r = 0; r < t->row_count; r++) {
                const char *const *cells = t->cells + static_cast<size_t>(r) * static_cast<size_t>(t->column_count);
                copy.index[cells[0]] = copy.rows.size();
                copy.rows.emplace_back(cells, cells + t->column_count);
            }
        },
        &tables, why, sizeof(why));
    if (count < 0) {
        error = why;
        return false;
    }
    return true;
}

/* A mod's data table: its columns and its rows with their lines. */
struct ModTable {
    std::vector<std::string> columns;
    std::vector<std::pair<int, std::vector<std::string>>> rows;
};

bool parse_data_table(const std::vector<uint8_t> &data, ModTable &table, std::string &error) {
    char why[512] = "";
    const int r = zmod_table_parse(
        data.data(), data.size(),
        [](void *user, const char *const *names, int count) {
            static_cast<ModTable *>(user)->columns.assign(names, names + count);
        },
        [](void *user, const char *const *cells, int count, int line) {
            static_cast<ModTable *>(user)->rows.push_back({line, std::vector<std::string>(cells, cells + count)});
        },
        &table, why, sizeof(why));
    if (r < 0) {
        error = why;
        return false;
    }
    return true;
}

std::string format_data_record(const std::vector<std::string> &cells, bool header) {
    std::vector<const char *> list;
    for (const std::string &s : cells)
        list.push_back(s.c_str());
    std::string csv;
    zmod_table_format(list.data(), static_cast<int>(list.size()), header, append_text, &csv);
    return csv;
}

/* The name of a data table by its key, "tables\\battle\\items.csv" -> "battle/items.csv". */
std::string data_table_name(const std::string &key) {
    std::string name = key.substr(std::strlen(ZMOD_TABLES_PREFIX));
    std::replace(name.begin(), name.end(), '\\', '/');
    return name;
}

/* A cell of a mod's table that differs from the game's (or names a row or column the game does not
 * have). */
struct ChangedCell {
    std::string id, column, value;
    int line;
};

std::vector<ChangedCell> changed_data_cells(const GameTableCopy *game, const ModTable &mine) {
    std::vector<ChangedCell> cells;
    for (const auto &row : mine.rows) {
        const std::vector<std::string> *original = nullptr;
        if (game) {
            auto at = game->index.find(row.second[0]);
            if (at != game->index.end())
                original = &game->rows[at->second];
        }
        for (size_t col = 1; col < mine.columns.size(); col++) {
            if (zmod_table_column_is_info(mine.columns[col].c_str()))
                continue; /* information, which no mod changes */
            if (original) {
                auto c = std::find(game->columns.begin(), game->columns.end(), mine.columns[col]);
                if (c != game->columns.end() &&
                    zmod_table_cells_equal(row.second[col].c_str(),
                                           (*original)[static_cast<size_t>(c - game->columns.begin())].c_str()))
                    continue;
            }
            cells.push_back({row.second[0], mine.columns[col], row.second[col], row.first});
        }
    }
    return cells;
}

/* ---- extract ---- */

/* What an extraction wrote that the files themselves do not show: the containers split and the
 * forms written, each with the hash of what they were made from. */
struct ExtractState {
    fs::path file;
    std::map<std::string, std::string> done; /* "members <path>", "forms <name>", "export <path>" -> hash */
    /* --verify: every picture already there is read back by the program's rule and compared with the
     * twin's picture, instead of being trusted from this record. */
    bool verify = false;
    void load() {
        std::ifstream in(file);
        std::string line;
        while (std::getline(in, line)) {
            const size_t tab = line.rfind('\t');
            if (tab != std::string::npos)
                done[line.substr(0, tab)] = line.substr(tab + 1);
        }
    }
    bool has(const std::string &what, const std::string &hash) const {
        auto at = done.find(what);
        return at != done.end() && at->second == hash;
    }
    void add(const std::string &what, const std::string &hash) {
        done[what] = hash;
        std::ofstream out(file, std::ios::app);
        out << what << '\t' << hash << '\n';
    }
};

struct ExtractCounts {
    uint64_t bytes = 0;                                                 /* written */
    uint64_t written[ZMOD_KIND_COUNT] = {}, kept[ZMOD_KIND_COUNT] = {}; /* files by kind */
    uint64_t picture_folders_kept = 0;                                  /* folders of pictures kept whole */
    uint64_t pictures_verified = 0, pictures_wrong = 0;                 /* --verify */
    std::vector<std::string> notes;
};

struct Progress {
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now(), shown;
    bool quiet = false;
    void show(size_t done, size_t total, uint64_t bytes, const std::string &path, bool last = false) {
        const auto now = std::chrono::steady_clock::now();
        if (quiet || (!last && now - shown < std::chrono::milliseconds(500)))
            return;
        shown = now;
        std::string where = path.size() > 50 ? "..." + path.substr(path.size() - 47) : path;
        std::fprintf(stderr, "\rzmod: %zu/%zu files, %s, %s%-50s", done, total, size_text(bytes).c_str(),
                     where.empty() ? "" : "", where.c_str());
        if (last)
            std::fprintf(stderr, "\n");
    }
    double seconds() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); }
};

/* Copies a file of the view to disk in pieces, unless the disk holds it already. */
bool extract_file(const View &view, const std::string &path, const fs::path &target, int kind, ExtractCounts &counts) {
    uint8_t hash[16];
    const bool hashed = zfs_content_hash(view.files, path.c_str(), hash);
    ZfsFile *f = zfs_open(view.files, path.c_str());
    if (!f)
        return false;
    const int64_t size = zfs_size(f);
    if (hashed && disk_has(target, static_cast<uint64_t>(size), hash)) {
        zfs_close(f);
        counts.kept[kind]++;
        return true;
    }
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    const fs::path part = target.string() + ".part";
    std::ofstream out(part, std::ios::binary);
    std::vector<uint8_t> buffer(4 << 20);
    bool ok = static_cast<bool>(out);
    for (int64_t at = 0; ok && at < size;) {
        const int64_t n = std::min<int64_t>(static_cast<int64_t>(buffer.size()), size - at);
        ok = zfs_read(f, at, buffer.data(), n) == Z_OK;
        if (ok)
            out.write(reinterpret_cast<const char *>(buffer.data()), n);
        ok = ok && static_cast<bool>(out);
        at += n;
    }
    zfs_close(f);
    out.close();
    if (ok) {
        fs::rename(part, target, ec);
        ok = !ec;
    }
    if (!ok) {
        fs::remove(part, ec);
        return false;
    }
    counts.written[kind]++;
    counts.bytes += static_cast<uint64_t>(size);
    return true;
}

/* Writes the pictures of the twin of a twin path entry into its folder of textures/. A picture that a
 * mounted mod replaces is written as the mod has it. */
bool extract_pictures(const View &view, const std::string &name, const std::vector<uint8_t> *bytes,
                      const fs::path &root, ExtractState &state, ExtractCounts &counts) {
    std::vector<uint8_t> key(16);
    if (!twin_key(view, name, bytes, key.data()))
        return true;
    const std::string what = "forms " + name;
    const fs::path folder = disk_path(root, name + ZMOD_FORMS_SUFFIX "\\00.png", ZMOD_KIND_TEXTURES).parent_path();
    std::error_code ec;
    if (!state.verify && state.has(what, hex_text(key.data(), 16)) && fs::is_directory(folder, ec)) {
        counts.picture_folders_kept++;
        return true;
    }
    std::vector<uint8_t> twin;
    std::vector<Picture> pictures;
    if (!twin_bytes(view, key.data(), twin)) {
        counts.notes.push_back(name + ": its twin is not in the render pack");
        return true;
    }
    if (!twin_pictures(twin, pictures) || pictures.empty())
        return true;
    fs::create_directories(folder, ec);
    std::string index;
    for (const Picture &p : pictures) {
        const fs::path file = folder / p.name;
        std::vector<uint8_t> replaced;
        const std::string stem = p.name.size() >= 4 ? p.name.substr(0, p.name.size() - 4) : p.name;
        const std::string repl_png = name + ZMOD_FORMS_SUFFIX "\\" + stem + ".png";
        const std::string repl_dds = name + ZMOD_FORMS_SUFFIX "\\" + stem + ".dds";
        bool ok;
        if (state.verify && !view.mods && fs::is_regular_file(file, ec)) {
            std::ifstream in(file, std::ios::binary);
            const std::vector<uint8_t> png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (png_shows(png, p)) {
                counts.pictures_verified++;
                counts.kept[ZMOD_KIND_TEXTURES]++;
                index += p.line;
                if (zr_image_png_keeps_alpha(p.rgba.data(), p.width, p.height))
                    index += " alpha 0-255 as the console's, 128 opaque";
                index += "\n";
                continue;
            }
            counts.pictures_wrong++;
            if (counts.pictures_wrong <= 20)
                counts.notes.push_back(file.string() + " did not give the twin's picture and is written again");
        }
        fs::path out_file = file;
        bool wrote_mod = false;
        if (view.mods) {
            int png_prio = 0, dds_prio = 0;
            const bool has_png = zfs_mount_priority(view.files, repl_png.c_str(), &png_prio);
            const bool has_dds = zfs_mount_priority(view.files, repl_dds.c_str(), &dds_prio);
            if (has_dds && (!has_png || dds_prio >= png_prio) && view_read(view, repl_dds, replaced)) {
                out_file = folder / (stem + ".dds");
                ok = write_disk(out_file, replaced.data(), replaced.size());
                wrote_mod = true;
            } else if (has_png && view_read(view, repl_png, replaced)) {
                ok = write_disk(file, replaced.data(), replaced.size());
                wrote_mod = true;
            }
        }
        if (!wrote_mod)
            ok = zr_image_write_png(file.string().c_str(), p.width, p.height, p.rgba.data()) == Z_OK;
        if (!ok) {
            std::fprintf(stderr, "\nzmod: cannot write %s\n", out_file.string().c_str());
            return false;
        }
        index += p.line;
        if (zr_image_png_keeps_alpha(p.rgba.data(), p.width, p.height))
            index += " alpha 0-255 as the console's, 128 opaque";
        index += "\n";
        counts.written[ZMOD_KIND_TEXTURES]++;
    }
    if (!write_disk(folder / "index.txt", index.data(), index.size()))
        return false;
    state.add(what, hex_text(key.data(), 16));
    return true;
}

/* The kind of the forms of one export: the kind of the first that has one, for its index.txt. */
int forms_kind(const std::map<std::string, std::vector<uint8_t>> &forms) {
    for (const auto &form : forms) {
        const int kind = zmod_form_kind(form.first.c_str());
        if (kind != ZMOD_KIND_NONE && kind != ZMOD_KIND_FILES)
            return kind;
    }
    return ZMOD_KIND_NONE;
}

/* Writes the forms the game's hook gives for a path (a file or a member) into their kind folders;
 * a form whose name says no kind only with --raw, below files/. */
bool extract_forms(const Context &c, const View &view, const std::string &path, const std::vector<uint8_t> &data,
                   const fs::path &root, ExtractState &state, ExtractCounts &counts) {
    /* The hooks are asked every time, without a record of earlier runs: a newer program can give a
     * path forms it did not have before (another kind of form, a changed layout). A form already on
     * disk with the same bytes is kept. */
    (void)state;
    std::map<std::string, std::vector<uint8_t>> forms;
    std::string error;
    if (!export_forms(c, view, path, data, forms, error)) {
        counts.notes.push_back(path + ": its forms cannot be written: " + error);
        return true;
    }
    /* An index.txt goes with the forms beside it; alone it describes nothing to edit (a bank of
     * placeholders only) and is not written. */
    const int folder_kind = forms_kind(forms);
    for (const auto &form : forms) {
        if (folder_kind == ZMOD_KIND_NONE && zmod_form_kind(form.first.c_str()) == ZMOD_KIND_NONE)
            continue;
        const std::string key = path + ZMOD_FORMS_SUFFIX "\\" + game_path(form.first);
        const int kind = kind_of(key, folder_kind);
        if (kind == ZMOD_KIND_FILES && !c.options.raw)
            continue;
        const fs::path target = disk_path(root, key, folder_kind);
        uint8_t want[16], have[16];
        hash128(form.second.data(), form.second.size(), want);
        std::error_code ec;
        if (fs::is_regular_file(target, ec) && fs::file_size(target, ec) == form.second.size() &&
            hash_disk(target, have) && std::memcmp(want, have, 16) == 0) {
            counts.kept[kind]++;
            continue;
        }
        if (!write_disk(target, form.second.data(), form.second.size()))
            return false;
        counts.written[kind]++;
        counts.bytes += form.second.size();
    }
    return true;
}

int command_extract(const Context &c) {
    if (c.options.words.size() < 2) {
        std::fprintf(stderr, "zmod: extract needs an output folder\n");
        return 2;
    }
    const fs::path root = c.options.words[1];
    std::vector<std::string> patterns;
    for (size_t i = 2; i < c.options.words.size(); i++)
        patterns.push_back(game_path(c.options.words[i]));
    View view;
    if (!open_view(c, c.options.with_mods, view))
        return 1;
    const bool raw = c.options.raw;
    std::error_code ec;
    fs::create_directories(root, ec);
    ExtractState state;
    state.file = root / kStateName;
    state.load();
    state.verify = c.options.verify;
    ExtractCounts counts;
    counts.notes = view.notes;
    Progress progress;
    progress.quiet = c.options.quiet;
    std::vector<std::string> chosen_paths;
    for (const std::string &path : view.paths)
        if (chosen(patterns, path))
            chosen_paths.push_back(path);
    const bool hook_forms = c.modding && c.modding->export_forms;
    for (size_t k = 0; k < chosen_paths.size(); k++) {
        const std::string &path = chosen_paths[k];
        progress.show(k, chosen_paths.size(), counts.bytes, path);
        /* A whole file: in its kind folder when it has one other than files/, else only with --raw. */
        const int file_kind = kind_of(path);
        if ((raw || file_kind != ZMOD_KIND_FILES) &&
            !extract_file(view, path, disk_path(root, path), file_kind, counts)) {
            std::fprintf(stderr, "\nzmod: cannot extract %s into %s\n", path.c_str(), root.string().c_str());
            return 1;
        }
        const bool container = c.modding && c.modding->is_container && c.modding->is_container(path.c_str());
        std::vector<uint8_t> data;
        if ((container || hook_forms) && !view_read(view, path, data)) {
            std::fprintf(stderr, "\nzmod: cannot read %s\n", path.c_str());
            return 1;
        }
        if (hook_forms && !extract_forms(c, view, path, data, root, state, counts))
            return 1;
        if (container) {
            uint8_t hash[16];
            hash128(data.data(), data.size(), hash);
            std::vector<std::vector<uint8_t>> members;
            std::string error;
            if (!split_members(c, path, data, members, error)) {
                counts.notes.push_back(path + ": its members cannot be read: " + error);
                members.clear();
            }
            const std::string what = "members " + path;
            const bool members_there = state.has(what, hex_text(hash, 16));
            for (size_t m = 0; raw && m < members.size(); m++) {
                const std::string member = path + "#" + std::to_string(m);
                uint8_t member_hash[16];
                hash128(members[m].data(), members[m].size(), member_hash);
                const fs::path target = disk_path(root, member);
                if ((members_there && fs::is_regular_file(target, ec)) ||
                    disk_has(target, members[m].size(), member_hash)) {
                    counts.kept[ZMOD_KIND_FILES]++;
                    continue;
                }
                if (!write_disk(target, members[m].data(), members[m].size())) {
                    std::fprintf(stderr, "\nzmod: cannot write %s\n", target.string().c_str());
                    return 1;
                }
                counts.written[ZMOD_KIND_FILES]++;
                counts.bytes += members[m].size();
            }
            if (raw && !members.empty() && !members_there)
                state.add(what, hex_text(hash, 16));
            for (size_t m = 0; m < members.size(); m++) {
                const std::string member = path + "#" + std::to_string(m);
                if (hook_forms && !extract_forms(c, view, member, members[m], root, state, counts))
                    return 1;
                if (!view.twin_names.count(member) && !extract_pictures(view, member, &members[m], root, state, counts))
                    return 1;
            }
        }
        auto twins = view.twins.find(path);
        if (twins != view.twins.end())
            for (const std::string &name : twins->second)
                if (!extract_pictures(view, name, nullptr, root, state, counts))
                    return 1;
        if (!view.twin_names.count(path) && c.modding && c.modding->feeds_twins &&
            c.modding->feeds_twins(path.c_str()) && !extract_pictures(view, path, nullptr, root, state, counts))
            return 1;
    }
    /* The text: a table for each scene and group, of the rows whose source was chosen. A row of a
     * table already in the folder that was edited there keeps its text while its original is the
     * game's. */
    std::map<std::string, std::vector<TextRowCopy>> tables;
    std::string text_error;
    if (!export_text(c, view, tables, text_error))
        counts.notes.push_back(std::string("the text cannot be written: ") + text_error);
    for (const auto &table : tables) {
        std::vector<const TextRowCopy *> rows;
        for (const TextRowCopy &r : table.second)
            if (patterns.empty() || chosen(patterns, r.source))
                rows.push_back(&r);
        if (rows.empty())
            continue;
        const fs::path target = root / zmod_kind_folder(ZMOD_KIND_TEXT) / fs::path(table.first);
        TableRows before;
        std::vector<uint8_t> old;
        std::string why;
        const bool had = read_disk(target, old) && parse_table(old, before, why);
        std::string csv;
        zmod_text_format(nullptr, append_text, &csv);
        for (const TextRowCopy *r : rows) {
            std::string text = r->text;
            auto edited = before.rows.find(r->id);
            if (had && edited != before.rows.end() && edited->second.first == r->text)
                text = edited->second.second;
            ZmodTextRow row = {r->id.c_str(), r->context.c_str(), r->text.c_str(), text.c_str(), 0};
            zmod_text_format(&row, append_text, &csv);
        }
        if (old.size() == csv.size() && std::memcmp(old.data(), csv.data(), csv.size()) == 0) {
            counts.kept[ZMOD_KIND_TEXT]++;
            continue;
        }
        if (!write_disk(target, csv.data(), csv.size())) {
            std::fprintf(stderr, "\nzmod: cannot write %s\n", target.string().c_str());
            return 1;
        }
        counts.written[ZMOD_KIND_TEXT]++;
        counts.bytes += csv.size();
    }
    /* The data tables: a table for each of the game's, of the files that were chosen. A table already
     * in the folder is kept as it is, since it may hold edits. */
    std::map<std::string, GameTableCopy> data_tables;
    std::string tables_error;
    if (!export_data_tables(c, view, data_tables, tables_error))
        counts.notes.push_back(std::string("the data tables cannot be written: ") + tables_error);
    for (const auto &table : data_tables) {
        bool wanted = patterns.empty();
        for (const std::string &source : table.second.sources)
            wanted = wanted || chosen(patterns, source);
        if (!wanted)
            continue;
        const fs::path target = root / zmod_kind_folder(ZMOD_KIND_TABLES) / fs::path(table.first);
        if (fs::is_regular_file(target, ec)) {
            counts.kept[ZMOD_KIND_TABLES]++;
            continue;
        }
        std::string csv = format_data_record(table.second.columns, true);
        for (const auto &row : table.second.rows)
            csv += format_data_record(row, false);
        if (!write_disk(target, csv.data(), csv.size())) {
            std::fprintf(stderr, "\nzmod: cannot write %s\n", target.string().c_str());
            return 1;
        }
        counts.written[ZMOD_KIND_TABLES]++;
        counts.bytes += csv.size();
    }
    progress.show(chosen_paths.size(), chosen_paths.size(), counts.bytes, "", true);
    for (const std::string &note : counts.notes)
        std::printf("note: %s\n", note.c_str());
    std::printf("extracted %zu game files into %s in %.1f s, %s written:\n", chosen_paths.size(), root.string().c_str(),
                progress.seconds(), size_text(counts.bytes).c_str());
    for (int kind = ZMOD_KIND_NONE + 1; kind < ZMOD_KIND_COUNT; kind++) {
        const fs::path folder = root / zmod_kind_folder(kind);
        if (!fs::is_directory(folder, ec))
            continue;
        uint64_t files = 0, bytes = 0;
        for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec)) {
                files++;
                bytes += it->file_size(ec);
            }
        std::printf("  %-9s %llu files written, %llu already there; the folder holds %llu files, %s\n",
                    zmod_kind_folder(kind), static_cast<unsigned long long>(counts.written[kind]),
                    static_cast<unsigned long long>(counts.kept[kind]), static_cast<unsigned long long>(files),
                    size_text(bytes).c_str());
    }
    if (counts.picture_folders_kept)
        std::printf("  %llu folders of pictures already there were kept as they are\n",
                    static_cast<unsigned long long>(counts.picture_folders_kept));
    if (c.options.verify)
        std::printf("verified: %llu pictures give the twin's picture exactly; %llu did not and were written again\n",
                    static_cast<unsigned long long>(counts.pictures_verified),
                    static_cast<unsigned long long>(counts.pictures_wrong));
    return 0;
}

/* ---- What a file of a tree or a mod is ---- */

enum class Kind { Whole, Member, Picture, Form, Index, TwinEntry, TwinData, Text, Table, Unknown };

struct Item {
    Kind kind = Kind::Unknown;
    std::string key;
    std::string owner;     /* of a picture or a form: the path whose forms folder holds it */
    std::string name;      /* below the forms folder, '\' between folders */
    std::string container; /* of a member */
    int member = 0;
};

/* Whether a path may own a forms folder: a game file, a member of a container, a twin's path entry
 * (an embedded set, a set of a file) or a place in a file ("<file>@<offset>"). */
bool form_owner(const Context &c, const View &view, const std::string &owner) {
    if (view.twin_names.count(owner))
        return true;
    std::string container;
    int member = 0;
    if (member_of(c, owner, container, member))
        return view_has(view, container);
    const std::string base = twin_owner(owner);
    return view_has(view, base);
}

bool picture_name(const std::string &name) {
    const std::string lower = lower_text(name);
    return lower.size() > 4 && (ends_with(lower, ".png") || ends_with(lower, ".dds")) &&
           lower.find_first_not_of("0123456789") == lower.size() - 4;
}

/* Recognizes companion PBR data maps (<digits>_(n|r|m|orm|h).(png|dds)) and returns the base
 * picture name (<digits>.png) in base_out when matched. */
bool companion_picture_base(const std::string &name, std::string *base_out = nullptr) {
    const std::string lower = lower_text(name);
    static const char *const kSuffixes[] = {"_n.png", "_r.png", "_m.png", "_orm.png", "_h.png",
                                            "_n.dds", "_r.dds", "_m.dds", "_orm.dds", "_h.dds"};
    for (const char *sfx : kSuffixes) {
        const size_t sfx_len = std::strlen(sfx);
        if (lower.size() > sfx_len && ends_with(lower, sfx)) {
            const std::string stem = lower.substr(0, lower.size() - sfx_len);
            if (!stem.empty() && stem.find_first_not_of("0123456789") == std::string::npos) {
                if (base_out)
                    *base_out = stem + ".png";
                return true;
            }
        }
    }
    return false;
}

Item classify(const Context &c, const View &view, const std::string &key) {
    Item it;
    it.key = key;
    if (key.rfind("twin:", 0) == 0) {
        it.kind = Kind::TwinEntry;
        return it;
    }
    if (is_hex_key(key)) {
        it.kind = Kind::TwinData;
        return it;
    }
    const std::string mark = ZMOD_FORMS_SUFFIX "\\";
    for (size_t at = key.find(mark); at != std::string::npos; at = key.find(mark, at + 1)) {
        const std::string owner = key.substr(0, at);
        if (!form_owner(c, view, owner))
            continue;
        it.owner = owner;
        it.name = key.substr(at + mark.size());
        const bool is_pic =
            it.name.find('\\') == std::string::npos && (picture_name(it.name) || companion_picture_base(it.name));
        it.kind = it.name == "index.txt" ? Kind::Index : is_pic ? Kind::Picture : Kind::Form;
        return it;
    }
    if (member_of(c, key, it.container, it.member)) {
        it.kind = Kind::Member;
        return it;
    }
    if (view_has(view, key) || (c.modding && c.modding->accept_file && c.modding->accept_file(view.files, key.c_str())))
        it.kind = Kind::Whole;
    else if (lower_text(key).rfind("text\\", 0) == 0)
        it.kind = Kind::Text;
    else if (zmod_is_data_table(key.c_str()))
        it.kind = Kind::Table;
    return it;
}

/* What the view gives for the owner of forms: the bytes of a file or a member. */
struct Owners {
    const Context &c;
    const View &view;
    std::map<std::string, std::vector<std::vector<uint8_t>>> members;
    std::map<std::string, std::vector<Picture>> pictures;
    std::map<std::string, bool> has_pictures;
    Owners(const Context &context, const View &v) : c(context), view(v) {}

    const std::vector<std::vector<uint8_t>> *members_of(const std::string &container) {
        auto at = members.find(container);
        if (at != members.end())
            return &at->second;
        std::vector<uint8_t> data;
        std::vector<std::vector<uint8_t>> list;
        std::string error;
        if (!view_read(view, container, data) || !split_members(c, container, data, list, error))
            list.clear();
        return &(members[container] = std::move(list));
    }
    bool bytes(const std::string &path, std::vector<uint8_t> &data) {
        std::string container;
        int member = 0;
        if (member_of(c, path, container, member)) {
            const auto *list = members_of(container);
            if (static_cast<size_t>(member) >= list->size())
                return false;
            data = (*list)[static_cast<size_t>(member)];
            return true;
        }
        return view_read(view, path, data);
    }
    const Picture *picture(const std::string &owner, const std::string &name, size_t *count) {
        if (!has_pictures.count(owner)) {
            std::vector<uint8_t> twin, data;
            uint8_t key[16];
            std::string container;
            int member = 0;
            const bool by_bytes =
                !view.twin_names.count(owner) && member_of(c, owner, container, member) && bytes(owner, data);
            has_pictures[owner] = twin_key(view, owner, by_bytes ? &data : nullptr, key) &&
                                  twin_bytes(view, key, twin) && twin_pictures(twin, pictures[owner]);
        }
        const std::vector<Picture> &list = pictures[owner];
        if (count)
            *count = list.size();
        for (const Picture &p : list)
            if (lower_text(p.name) == lower_text(name))
                return &p;
        return nullptr;
    }
};

/* ---- diff ---- */

bool write_manifest(const Context &c, const fs::path &folder, const std::string &default_id) {
    std::string id = c.options.id;
    if (id.empty()) {
        for (char ch : lower_text(default_id))
            if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.')
                id += ch;
        if (id.empty())
            id = "mod";
    }
    auto quoted = [](const std::string &text) {
        std::string out = "\"";
        for (char ch : text) {
            if (ch == '"' || ch == '\\')
                out += '\\';
            out += ch;
        }
        return out + "\"";
    };
    std::string text = "id = " + quoted(id) + "\n";
    text += "name = " + quoted(c.options.name.empty() ? id : c.options.name) + "\n";
    text += "version = " + quoted(c.options.version.empty() ? "1" : c.options.version) + "\n";
    text += "game = " + quoted(c.game->id) + "\n";
    if (!c.options.author.empty())
        text += "author = " + quoted(c.options.author) + "\n";
    if (!c.options.description.empty())
        text += "description = " + quoted(c.options.description) + "\n";
    return write_disk(folder / kManifestName, text.data(), text.size());
}

/* A file below a tree: its path below it and on disk. */
struct TreeFile {
    std::string place;
    fs::path disk;
};

/* The files below a tree by their keys, the manifest, the extraction's state and unfinished files
 * left out; the paths that are no file of the layout go to stray. An index.txt, which goes with its
 * folder's kind, is listed under its place. */
std::map<std::string, TreeFile> tree_files(const fs::path &root, std::vector<std::string> &stray) {
    std::map<std::string, TreeFile> files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec))
            continue;
        const fs::path relative = it->path().lexically_relative(root);
        const std::string text = relative.generic_string();
        if (text == kManifestName || text == kStateName || ends_with(text, ".part"))
            continue;
        const std::string key = key_of(relative);
        if (key.empty())
            stray.push_back(text);
        else if (lower_text(relative.filename().string()) == "index.txt")
            files["index " + text] = {text, it->path()};
        else
            files[key] = {text, it->path()};
    }
    return files;
}

int command_diff(const Context &c) {
    if (c.options.words.size() < 3) {
        std::fprintf(stderr, "zmod: diff needs the edited tree and the mod folder\n");
        return 2;
    }
    const fs::path tree = c.options.words[1], mod = c.options.words[2];
    std::error_code ec;
    if (!fs::is_directory(tree, ec)) {
        std::fprintf(stderr, "zmod: %s is not a folder\n", tree.string().c_str());
        return 1;
    }
    View view;
    if (!open_view(c, c.options.with_mods, view))
        return 1;
    Owners owners(c, view);
    std::map<std::string, std::map<std::string, std::vector<uint8_t>>> exported;
    std::vector<std::string> left_out;
    const std::map<std::string, TreeFile> files = tree_files(tree, left_out);
    uint64_t compared = 0, changed = 0, unchanged_removed = 0;
    std::map<Kind, uint64_t> by_kind;
    std::map<std::string, GameTableCopy> data_tables;
    bool data_tables_read = false;
    Progress progress;
    progress.quiet = c.options.quiet;
    size_t k = 0;
    for (const auto &entry : files) {
        const std::string &key = entry.first;
        const std::string &place = entry.second.place;
        progress.show(k++, files.size(), 0, place);
        if (key.rfind("index ", 0) == 0)
            continue; /* the program does not read index.txt */
        const Item it = classify(c, view, key);
        bool differs = false;
        std::vector<uint8_t> mine, theirs;
        switch (it.kind) {
        case Kind::Whole: {
            uint8_t a[16], b[16];
            differs = !hash_disk(entry.second.disk, a) || !view_hash(view, key, b) || std::memcmp(a, b, 16) != 0;
            break;
        }
        case Kind::Member: {
            const auto *list = owners.members_of(it.container);
            differs = static_cast<size_t>(it.member) >= list->size() || !read_disk(entry.second.disk, mine) ||
                      mine != (*list)[static_cast<size_t>(it.member)];
            break;
        }
        case Kind::Picture: {
            if (companion_picture_base(it.name) || ends_with(lower_text(it.name), ".dds")) {
                differs = true;
                break;
            }
            const Picture *p = owners.picture(it.owner, it.name, nullptr);
            differs = !p || !read_disk(entry.second.disk, mine) || !png_shows(mine, *p);
            break;
        }
        case Kind::Form: {
            if (!exported.count(it.owner)) {
                std::string error;
                if (!owners.bytes(it.owner, theirs) ||
                    !export_forms(c, view, it.owner, theirs, exported[it.owner], error))
                    exported[it.owner].clear();
            }
            const auto &forms = exported[it.owner];
            std::string name = it.name;
            std::replace(name.begin(), name.end(), '\\', '/');
            auto at = forms.find(name);
            differs = at == forms.end() || !read_disk(entry.second.disk, mine) || mine != at->second;
            break;
        }
        case Kind::Index: continue;
        case Kind::Text:
            if (zmod_is_text_table(key.c_str())) {
                /* A text table: only its rows whose text is not their original, so that mods stay small
                 * and combine row by row. */
                TableRows table;
                std::string why;
                if (!read_disk(entry.second.disk, mine) || !parse_table(mine, table, why)) {
                    std::printf("note: %s is left out: %s\n", place.c_str(), why.c_str());
                    continue;
                }
                std::string csv;
                zmod_text_format(nullptr, append_text, &csv);
                size_t rows = 0;
                for (const std::string &id : table.order) {
                    const auto &r = table.rows[id];
                    if (r.first == r.second)
                        continue;
                    ZmodTextRow row = {id.c_str(), table.contexts[id].c_str(), r.first.c_str(), r.second.c_str(), 0};
                    zmod_text_format(&row, append_text, &csv);
                    rows++;
                }
                compared++;
                const fs::path target = mod / fs::path(place);
                if (rows == 0) {
                    if (fs::is_regular_file(target, ec)) {
                        fs::remove(target, ec);
                        unchanged_removed++;
                    }
                    continue;
                }
                if (!write_disk(target, csv.data(), csv.size()))
                    return 1;
                if (!c.options.quiet)
                    std::printf("%s: %zu rows\n", place.c_str(), rows);
                changed++;
                by_kind[it.kind]++;
                continue;
            }
            differs = true;
            break;
        case Kind::Table: {
            /* A data table: only its rows with a cell that is not the game's, so that mods stay small
             * and combine cell by cell. */
            if (!data_tables_read) {
                std::string why;
                if (!export_data_tables(c, view, data_tables, why))
                    std::printf("note: the game's data tables cannot be read: %s\n", why.c_str());
                data_tables_read = true;
            }
            ModTable table;
            std::string why;
            if (!read_disk(entry.second.disk, mine) || !parse_data_table(mine, table, why)) {
                std::printf("note: %s is left out: %s\n", place.c_str(), why.c_str());
                continue;
            }
            auto game = data_tables.find(data_table_name(key));
            const std::vector<ChangedCell> cells =
                changed_data_cells(game == data_tables.end() ? nullptr : &game->second, table);
            std::set<std::string> ids;
            for (const ChangedCell &cell : cells)
                ids.insert(cell.id);
            std::string csv = format_data_record(table.columns, true);
            for (const auto &row : table.rows)
                if (ids.count(row.second[0]))
                    csv += format_data_record(row.second, false);
            compared++;
            const fs::path target = mod / fs::path(place);
            if (ids.empty()) {
                if (fs::is_regular_file(target, ec)) {
                    fs::remove(target, ec);
                    unchanged_removed++;
                }
                continue;
            }
            if (!write_disk(target, csv.data(), csv.size()))
                return 1;
            if (!c.options.quiet)
                std::printf("%s: %zu rows, %zu cells\n", place.c_str(), ids.size(), cells.size());
            changed++;
            by_kind[it.kind]++;
            continue;
        }
        case Kind::TwinEntry:
        case Kind::TwinData: differs = true; break;
        case Kind::Unknown: left_out.push_back(place); continue;
        }
        compared++;
        const fs::path target = mod / fs::path(place);
        if (!differs) {
            if (fs::is_regular_file(target, ec)) {
                fs::remove(target, ec);
                unchanged_removed++;
            }
            continue;
        }
        fs::create_directories(target.parent_path(), ec);
        fs::copy_file(entry.second.disk, target, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            std::fprintf(stderr, "\nzmod: cannot copy %s to %s\n", entry.second.disk.string().c_str(),
                         target.string().c_str());
            return 1;
        }
        if (!c.options.quiet)
            std::printf("%s\n", place.c_str());
        changed++;
        by_kind[it.kind]++;
    }
    progress.show(files.size(), files.size(), 0, "", true);
    if (!fs::exists(mod / kManifestName, ec)) {
        if (!write_manifest(c, mod, trim_trailing_slash(fs::absolute(mod)).filename().string())) {
            std::fprintf(stderr, "zmod: cannot write %s\n", (mod / kManifestName).string().c_str());
            return 1;
        }
    }
    for (const std::string &place : left_out)
        std::printf("note: %s is not a file of the game, a member or a form of one in its kind folder: left out\n",
                    place.c_str());
    std::printf(
        "compared %llu files of %s with the game's: %llu changed (%llu whole files, %llu members, %llu "
        "pictures, %llu other forms, %llu entries and text tables, %llu data tables) copied into %s",
        static_cast<unsigned long long>(compared), tree.string().c_str(), static_cast<unsigned long long>(changed),
        static_cast<unsigned long long>(by_kind[Kind::Whole]), static_cast<unsigned long long>(by_kind[Kind::Member]),
        static_cast<unsigned long long>(by_kind[Kind::Picture]), static_cast<unsigned long long>(by_kind[Kind::Form]),
        static_cast<unsigned long long>(by_kind[Kind::TwinEntry] + by_kind[Kind::TwinData] + by_kind[Kind::Text]),
        static_cast<unsigned long long>(by_kind[Kind::Table]), mod.string().c_str());
    if (unchanged_removed)
        std::printf("; %llu files of the mod that are the game's again removed",
                    static_cast<unsigned long long>(unchanged_removed));
    std::printf("; %.1f s\n", progress.seconds());
    return 0;
}

/* ---- check ---- */

/* The bytes of a file of a mod: by its place below a folder, by its key in a pack. */
bool read_mod_entry(const ZmodInfo &mod, const std::string &key, const std::string &place, std::vector<uint8_t> &data) {
    if (!mod.pack)
        return read_disk(fs::path(mod.path) / fs::path(place), data);
    int error = 0;
    ZpkPack *pack = zpk_open(mod.path, &error);
    if (!pack)
        return false;
    const int64_t index = zpk_find(pack, key.c_str(), 0);
    ZpkEntryInfo info;
    bool ok = index >= 0 && zpk_entry_info(pack, static_cast<uint64_t>(index), &info) == Z_OK;
    if (ok) {
        data.resize(static_cast<size_t>(info.size));
        ok = data.empty() || zpk_read(pack, static_cast<uint64_t>(index), 0, data.data(), data.size()) == Z_OK;
    }
    zpk_close(pack);
    return ok;
}

const char *conflict_kind(int kind) {
    switch (kind) {
    case ZMOD_CONFLICT_FILE: return "the same file";
    case ZMOD_CONFLICT_MEMBER: return "the same member";
    case ZMOD_CONFLICT_IMAGE: return "the same picture";
    case ZMOD_CONFLICT_TEXT: return "the same row";
    case ZMOD_CONFLICT_TABLE: return "the same cell";
    default: return "a whole container and a member of it";
    }
}

int command_check(const Context &c) {
    if (c.options.words.size() < 2) {
        std::fprintf(stderr, "zmod: check needs a mod folder or pack\n");
        return 2;
    }
    const std::string path = c.options.words[1];
    ZmodInfo info;
    if (zmod_read(path.c_str(), c.game->id, &info) != Z_OK || !info.valid) {
        std::printf("error: %s: %s\n", path.c_str(), info.error[0] ? info.error : "it cannot be read");
        return 1;
    }
    std::printf("mod %s %s (%s) for %s\n", info.manifest.id, info.manifest.version, info.manifest.name,
                info.manifest.game);
    View view;
    if (!open_view(c, false, view))
        return 1;
    Owners owners(c, view);
    struct ModEntry {
        std::string key, place;
        uint64_t size;
    };
    std::vector<ModEntry> files;
    zmod_files(
        &info,
        [](void *user, const char *key, const char *place, uint64_t size) {
            static_cast<std::vector<ModEntry> *>(user)->push_back({key, place, size});
        },
        &files);
    std::vector<std::string> errors, notes;
    std::map<std::string, std::map<std::string, std::vector<uint8_t>>> forms;
    std::map<std::string, std::string> form_places; /* the folder of the forms of a path, by the path */
    struct CheckedRow {
        std::string table, id, text, place;
        int line;
    };
    std::vector<CheckedRow> text_rows;
    struct CheckedCell {
        std::string table, id, column, value, place;
        int line;
    };
    std::vector<CheckedCell> table_cells;
    std::map<std::string, GameTableCopy> data_tables;
    bool data_tables_read = false;
    std::vector<ModEntry> glyph_patches;
    std::map<std::string, std::string> picture_stems;
    std::map<Kind, uint64_t> by_kind;
    for (const auto &f : files) {
        if (f.key.empty()) {
            by_kind[Kind::Unknown]++;
            errors.push_back(f.place + ": not in a kind folder of the layout of a mod (textures, models, sounds, "
                                       "text, movies, files), or not at the place its kind has");
            continue;
        }
        const Item it = classify(c, view, f.key);
        by_kind[it.kind]++;
        std::vector<uint8_t> data;
        switch (it.kind) {
        case Kind::Whole: {
            if (c.modding && c.modding->check_file) {
                if (!read_mod_entry(info, f.key, f.place, data)) {
                    errors.push_back(f.place + ": it cannot be read");
                    break;
                }
                std::vector<uint8_t> converted;
                bool has_converted = false;
                auto on_replace = [](void *user, const void *bytes, size_t size) {
                    auto *pair = static_cast<std::pair<std::vector<uint8_t> *, bool *> *>(user);
                    const auto *p = static_cast<const uint8_t *>(bytes);
                    pair->first->assign(p, p + size);
                    *pair->second = true;
                };
                std::pair<std::vector<uint8_t> *, bool *> ctx(&converted, &has_converted);
                char note[512] = "";
                char why[512] = "";
                if (c.modding->check_file(view.files, f.key.c_str(), data.data(), data.size(), on_replace, &ctx, note,
                                          sizeof(note), why, sizeof(why)) != Z_OK) {
                    errors.push_back(f.place + ": " +
                                     (why[0] ? std::string(why) : std::string("the file is not valid")));
                } else if (has_converted) {
                    const std::string msg = note[0] ? std::string(note) : std::string("file content was normalized");
                    if (!info.pack) {
                        const fs::path target = fs::path(info.path) / fs::path(f.place);
                        if (!write_disk(target, converted.data(), converted.size())) {
                            errors.push_back(f.place + ": " + msg + ", but the file could not be written");
                        } else {
                            notes.push_back(f.place + ": " + msg + " (file updated)");
                        }
                    } else {
                        notes.push_back(f.place + ": " + msg +
                                        " (packed mod was not modified; run zmod check on the mod folder before "
                                        "packing)");
                    }
                } else if (note[0]) {
                    notes.push_back(f.place + ": " + std::string(note));
                }
            }
            break;
        }
        case Kind::TwinData: break;
        case Kind::Member: {
            if (!view_has(view, it.container)) {
                errors.push_back(f.place + ": the game has no container " + it.container);
                break;
            }
            const size_t count = owners.members_of(it.container)->size();
            if (static_cast<size_t>(it.member) >= count)
                errors.push_back(f.place + ": " + it.container + " has " + std::to_string(count) + " members");
            break;
        }
        case Kind::Picture: {
            const std::string lower_name = lower_text(it.name);
            if (it.name != lower_name) {
                errors.push_back(f.place + ": picture file names must be lowercase (" + lower_name + ")");
                break;
            }
            std::string lookup_name = it.name;
            const bool is_companion = companion_picture_base(it.name, &lookup_name);
            const bool is_dds_ext = ends_with(lower_name, ".dds");
            if (!is_companion && is_dds_ext)
                lookup_name = lookup_name.substr(0, lookup_name.size() - 4) + ".png";
            const std::string stem_key =
                it.owner + "\\" + (lower_name.size() >= 4 ? lower_name.substr(0, lower_name.size() - 4) : lower_name);
            auto dup = picture_stems.emplace(stem_key, f.place);
            if (!dup.second)
                notes.push_back(f.place + ": duplicates " + dup.first->second +
                                " (the .dds takes precedence over the .png)");
            size_t count = 0;
            const Picture *p = owners.picture(it.owner, lookup_name, &count);
            if (!p) {
                errors.push_back(f.place + ": the twin of " + it.owner + " has " + std::to_string(count) +
                                 " pictures, 00.png to the last");
                break;
            }
            char why[256] = "";
            int scale = 1;
            int check = Z_ERROR_IO;
            if (read_mod_entry(info, f.key, f.place, data)) {
                const bool has_dds_magic = data.size() >= 4 && std::memcmp(data.data(), "DDS ", 4) == 0;
                if (is_dds_ext != has_dds_magic) {
                    std::snprintf(why, sizeof(why), "%s",
                                  is_dds_ext ? "it is not a DDS picture" : "it is not a PNG picture");
                    check = Z_ERROR_FORMAT;
                } else {
                    check = is_companion
                                ? zr_image_check_companion(data.data(), data.size(), p->width, p->height, &scale, why,
                                                           sizeof(why))
                                : zr_image_check_replacement(data.data(), data.size(), p->width, p->height, &scale, why,
                                                             sizeof(why));
                }
            }
            if (check != Z_OK)
                errors.push_back(f.place + ": the program would refuse it: " + why);
            else if (is_companion)
                notes.push_back(f.place + ": companion PBR map" +
                                (scale > 1 ? ", " + std::to_string(scale) + " times the picture's size" : ""));
            else if (scale > 1)
                notes.push_back(f.place + ": " + std::to_string(scale) + " times the picture's size");
            break;
        }
        case Kind::Form: {
            std::string name = it.name;
            std::replace(name.begin(), name.end(), '\\', '/');
            if (read_mod_entry(info, f.key, f.place, data))
                forms[it.owner][name] = data;
            form_places.emplace(it.owner, fs::path(f.place).parent_path().generic_string());
            break;
        }
        case Kind::Index: notes.push_back(f.place + ": the program does not read index.txt; it may be left out"); break;
        case Kind::TwinEntry:
            if (f.size != 16)
                errors.push_back(f.place + ": a twin path entry holds the 16 bytes of a twin's key");
            break;
        case Kind::Text: {
            if (zmod_is_text_table(f.key.c_str())) {
                TableRows table;
                std::string why;
                if (!read_mod_entry(info, f.key, f.place, data) || !parse_table(data, table, why)) {
                    errors.push_back(f.place + ": " + (why.empty() ? std::string("it cannot be read") : why));
                    break;
                }
                std::string name = f.key.substr(std::strlen(ZMOD_TEXT_PREFIX));
                std::replace(name.begin(), name.end(), '\\', '/');
                size_t changing = 0;
                for (const std::string &id : table.order) {
                    const auto &r = table.rows[id];
                    if (r.first == r.second)
                        continue;
                    text_rows.push_back({name, id, r.second, f.place, table.lines[id]});
                    changing++;
                }
                notes.push_back(f.place + ": a text table, " + std::to_string(changing) + " of its " +
                                std::to_string(table.order.size()) + " rows change a text");
            } else if (f.key.rfind(ZMOD_GLYPHS_PREFIX, 0) == 0) {
                if (zmod_is_glyph_patch(f.key.c_str()))
                    glyph_patches.push_back(f);
            } else {
                notes.push_back(f.place + ": a text table of the program's form (<unit>.en.txt)");
            }
            break;
        }
        case Kind::Table: {
            if (!data_tables_read) {
                std::string why;
                if (!export_data_tables(c, view, data_tables, why))
                    errors.push_back("the game's data tables cannot be read: " + why);
                data_tables_read = true;
            }
            ModTable table;
            std::string why;
            if (!read_mod_entry(info, f.key, f.place, data) || !parse_data_table(data, table, why)) {
                errors.push_back(f.place + ": " + (why.empty() ? std::string("it cannot be read") : why));
                break;
            }
            const std::string name = data_table_name(f.key);
            auto game = data_tables.find(name);
            if (game == data_tables.end() && data_tables_read) {
                errors.push_back(f.place + ": the game has no data table " + name);
                break;
            }
            const std::vector<ChangedCell> changed = changed_data_cells(&game->second, table);
            for (const ChangedCell &cell : changed)
                table_cells.push_back({name, cell.id, cell.column, cell.value, f.place, cell.line});
            notes.push_back(f.place + ": a data table, " + std::to_string(changed.size()) + " cells of its " +
                            std::to_string(table.rows.size()) + " rows change a value");
            break;
        }
        case Kind::Unknown:
            errors.push_back(f.place + ": not a file of the game, a member of a container or a form of either");
            break;
        }
    }
    for (const auto &owner : forms) {
        if (!c.modding || !c.modding->import_forms) {
            for (const auto &form : owner.second)
                errors.push_back(form_places[owner.first] + "/" + form.first +
                                 ": the game takes no editable forms of its files other than pictures");
            continue;
        }
        std::vector<uint8_t> bytes;
        owners.bytes(owner.first, bytes);
        std::vector<ZGameFormFile> list;
        for (const auto &form : owner.second)
            list.push_back({form.first.c_str(), form.second.data(), form.second.size()});
        char why[1024] = "";
        const int result = c.modding->import_forms(
            view.files, owner.first.c_str(), bytes.data(), bytes.size(), list.data(), static_cast<int>(list.size()),
            [](void *, const void *, size_t) {}, [](void *, const char *, const void *, size_t) {}, nullptr, why,
            sizeof(why));
        if (result == Z_ERROR_UNSUPPORTED)
            errors.push_back(form_places[owner.first] + ": the game knows none of these forms");
        else if (result != Z_OK)
            errors.push_back(form_places[owner.first] + ": " + why);
    }
    /* The rows that change a text, through the game's own import: a row it refuses is an error with
     * its table and line. */
    if (!text_rows.empty()) {
        if (!c.modding || !c.modding->text_import) {
            errors.push_back("the game takes no text tables");
        } else {
            std::vector<ZGameTextRow> list;
            for (const CheckedRow &r : text_rows)
                list.push_back({r.table.c_str(), r.id.c_str(), nullptr, r.text.c_str(), nullptr});
            struct Found {
                const std::vector<CheckedRow> *rows;
                std::vector<std::string> *errors;
            } found = {&text_rows, &errors};
            char why[1024] = "";
            const int result = c.modding->text_import(
                view.files, list.data(), static_cast<int>(list.size()),
                [](void *, const char *, const void *, size_t) {},
                [](void *user, int row, const char *text) {
                    Found &f = *static_cast<Found *>(user);
                    const CheckedRow &r = (*f.rows)[static_cast<size_t>(row)];
                    f.errors->push_back(r.place + " line " + std::to_string(r.line) + " (" + r.id + "): " + text);
                },
                &found, why, sizeof(why));
            if (result != Z_OK)
                errors.push_back(std::string("the text tables cannot be checked: ") + why);
        }
    }
    /* The cells that change a value, through the game's own import: a cell it refuses is an error
     * with its table, line, id and column. */
    if (!table_cells.empty()) {
        if (!c.modding || !c.modding->table_import) {
            errors.push_back("the game takes no data tables");
        } else {
            std::vector<ZGameTableCell> list;
            for (const CheckedCell &cell : table_cells)
                list.push_back({cell.table.c_str(), cell.id.c_str(), cell.column.c_str(), cell.value.c_str()});
            struct Found {
                const std::vector<CheckedCell> *cells;
                std::vector<std::string> *errors;
            } found = {&table_cells, &errors};
            char why[1024] = "";
            const int result = c.modding->table_import(
                view.files, list.data(), static_cast<int>(list.size()),
                [](void *, const char *, const void *, size_t) {},
                [](void *user, int cell, const char *text) {
                    Found &f = *static_cast<Found *>(user);
                    const CheckedCell &k = (*f.cells)[static_cast<size_t>(cell)];
                    f.errors->push_back(k.place + " line " + std::to_string(k.line) + " (" + k.id + ", " + k.column +
                                        "): " + text);
                },
                &found, why, sizeof(why));
            if (result != Z_OK)
                errors.push_back(std::string("the data tables cannot be checked: ") + why);
        }
    }
    for (const ModEntry &g : glyph_patches) {
        if (!c.modding || !c.modding->glyph_patch) {
            errors.push_back(g.place + ": the game takes no glyph patches");
            continue;
        }
        if (info.pack) {
            notes.push_back(g.place + ": a glyph patch, drawn when the mods' layer is built");
            continue;
        }
        char why[1024] = "";
        const std::string patch = (fs::path(info.path) / fs::path(g.place)).string();
        if (c.modding->glyph_patch(
                view.files, patch.c_str(), [](void *, const char *, const void *, size_t) {}, nullptr, nullptr, why,
                sizeof(why)) != Z_OK)
            errors.push_back(g.place + ": " + why);
        else
            notes.push_back(g.place + ": a glyph patch");
    }
    std::printf(
        "%zu files: %llu not in the layout, %llu whole files, %llu members, %llu pictures, %llu other forms, %llu twin "
        "entries, "
        "%llu text files, %llu data tables\n",
        files.size(), static_cast<unsigned long long>(by_kind[Kind::Unknown]),
        static_cast<unsigned long long>(by_kind[Kind::Whole]), static_cast<unsigned long long>(by_kind[Kind::Member]),
        static_cast<unsigned long long>(by_kind[Kind::Picture]), static_cast<unsigned long long>(by_kind[Kind::Form]),
        static_cast<unsigned long long>(by_kind[Kind::TwinEntry] + by_kind[Kind::TwinData]),
        static_cast<unsigned long long>(by_kind[Kind::Text]), static_cast<unsigned long long>(by_kind[Kind::Table]));
    for (const std::string &n : notes)
        std::printf("note: %s\n", n.c_str());
    for (const std::string &e : errors)
        std::printf("error: %s\n", e.c_str());
    /* The conflicts with the active mods: the mod takes the place it has among them, or the top. */
    ZmodList *active = active_mods(c, true);
    ZmodList *list = zmod_list_create();
    int mine = -1;
    for (int i = 0; i < zmod_list_count(active); i++) {
        const ZmodInfo *m = zmod_list_at(active, i);
        if (std::strcmp(m->manifest.id, info.manifest.id) == 0) {
            if (mine < 0)
                mine = zmod_list_count(list);
            else
                continue;
            zmod_list_add(list, path.c_str(), c.game->id);
        } else {
            zmod_list_add(list, m->path, c.game->id);
        }
    }
    if (mine < 0) {
        mine = zmod_list_count(list);
        zmod_list_add(list, path.c_str(), c.game->id);
    }
    struct Found {
        const ZmodList *list;
        int mine;
        int count;
    } found = {list, mine, 0};
    zmod_conflicts(
        list, c.modding, view.files,
        [](void *user, const ZmodConflict *conflict) {
            Found &f = *static_cast<Found *>(user);
            if (conflict->winner != f.mine && conflict->loser != f.mine)
                return;
            const ZmodInfo *other =
                zmod_list_at(f.list, conflict->winner == f.mine ? conflict->loser : conflict->winner);
            std::printf("conflict: %s%s%s%s%s: %s as the mod %s; %s\n", conflict->path, conflict->id ? " row " : "",
                        conflict->id ? conflict->id : "", conflict->column ? " column " : "",
                        conflict->column ? conflict->column : "", conflict_kind(conflict->kind), other->manifest.id,
                        conflict->winner == f.mine ? "this mod's is used" : "the other mod's is used");
            f.count++;
        },
        &found);
    std::printf("%zu errors, %d conflicts with the %d active mods\n", errors.size(), found.count,
                zmod_list_count(active));
    zmod_list_destroy(list);
    zmod_list_destroy(active);
    return errors.empty() ? 0 : 1;
}

/* ---- new, pack, list, info ---- */

bool valid_id(const std::string &id) {
    return !id.empty() && id.size() < 64 &&
           id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_.") == std::string::npos;
}

int command_new(const Context &c) {
    if (c.options.words.size() < 2) {
        std::fprintf(stderr, "zmod: new needs the mod's id\n");
        return 2;
    }
    Context with_id = c;
    with_id.options.id = c.options.words[1];
    if (!valid_id(with_id.options.id)) {
        std::fprintf(stderr, "zmod: an id holds lowercase letters, digits and - _ . only, at most 63\n");
        return 2;
    }
    const fs::path folder =
        c.options.words.size() > 2 ? fs::path(c.options.words[2]) : fs::path(mods_folder(c)) / with_id.options.id;
    std::error_code ec;
    if (fs::exists(folder / kManifestName, ec)) {
        std::fprintf(stderr, "zmod: %s holds a mod.toml already\n", folder.string().c_str());
        return 1;
    }
    fs::create_directories(folder, ec);
    if (!write_manifest(with_id, folder, with_id.options.id)) {
        std::fprintf(stderr, "zmod: cannot write %s\n", (folder / kManifestName).string().c_str());
        return 1;
    }
    ZmodInfo info;
    zmod_read(folder.string().c_str(), c.game->id, &info);
    if (!info.valid) {
        std::fprintf(stderr, "zmod: the manifest written is not sound: %s\n", info.error);
        return 1;
    }
    std::printf("mod %s created in %s\n", info.manifest.id, folder.string().c_str());
    return 0;
}

int command_pack(const Context &c) {
    if (c.options.words.size() < 2) {
        std::fprintf(stderr, "zmod: pack needs a mod folder\n");
        return 2;
    }
    const fs::path folder = trim_trailing_slash(fs::absolute(c.options.words[1]));
    ZmodInfo info;
    zmod_read(folder.string().c_str(), c.game->id, &info);
    if (!info.valid) {
        std::fprintf(stderr, "zmod: %s is not a sound mod: %s\n", folder.string().c_str(), info.error);
        return 1;
    }
    const std::string out = c.options.words.size() > 2
                                ? c.options.words[2]
                                : (folder.parent_path() / (std::string(info.manifest.id) + ".zpk")).string();
    char error[1024] = "";
    const int files = zmod_pack_folder(
        folder.string().c_str(), out.c_str(),
        [](void *, const char *place, const char *key) {
            if (!key)
                std::printf("note: %s is not in a kind folder of the layout of a mod: left out\n", place);
        },
        nullptr, error, sizeof(error));
    if (files < 0) {
        std::fprintf(stderr, "zmod: %s\n", error);
        return 1;
    }
    std::error_code ec;
    std::printf("%s: %d files, mod.toml included, %s\n", out.c_str(), files, size_text(fs::file_size(out, ec)).c_str());
    return 0;
}

int command_list(const Context &c) {
    const std::string folder = mods_folder(c);
    ZmodList *found = zmod_list_create();
    zmod_discover(found, folder.c_str(), c.game->id);
    const std::string setting = active_setting(c);
    ZmodList *active = zmod_list_create();
    zmod_activate(found, setting.c_str(), active, print_problem, nullptr);
    std::printf("mods of %s in %s: %d\n", c.game->id, folder.c_str(), zmod_list_count(found));
    for (int i = 0; i < zmod_list_count(found); i++) {
        const ZmodInfo *m = zmod_list_at(found, i);
        int place = -1;
        for (int k = 0; k < zmod_list_count(active); k++)
            if (std::strcmp(zmod_list_at(active, k)->path, m->path) == 0)
                place = k;
        if (m->valid)
            std::printf("  %-24s %-8s %s%s  (%s)\n", m->manifest.id, m->manifest.version, m->manifest.name,
                        place >= 0 ? ("  [active " + std::to_string(place + 1) + "]").c_str() : "", m->path);
        else
            std::printf("  %s: not valid: %s\n", m->path, m->error);
    }
    std::printf("active, the first lowest (files.mods.%s): %s\n", c.game->id,
                setting.empty() ? "none" : setting.c_str());
    zmod_list_destroy(active);
    zmod_list_destroy(found);
    return 0;
}

int command_info(const Context &c) {
    if (c.options.words.size() < 2) {
        std::fprintf(stderr, "zmod: info needs a game path\n");
        return 2;
    }
    const std::string path = game_path(c.options.words[1]);
    View view;
    if (!open_view(c, false, view))
        return 1;
    Owners owners(c, view);
    std::string container;
    int member = 0;
    const bool is_member = member_of(c, path, container, member);
    std::vector<uint8_t> data;
    if (!owners.bytes(path, data)) {
        std::printf("%s is not a file of the game%s\n", path.c_str(), is_member ? " nor a member of one" : "");
        return 1;
    }
    std::printf("%s: %s of %s, at %s with --raw\n", path.c_str(), is_member ? "a member" : "a file",
                size_text(data.size()).c_str(), place_of(path).c_str());
    for (const GamePack &pack : game_packs(c, false)) {
        int error = 0;
        ZpkPack *p = zpk_open(pack.path.c_str(), &error);
        if (!p)
            continue;
        const int64_t index = zpk_find(p, (is_member ? container : path).c_str(), ZFS_DISC_ALL);
        if (index >= 0)
            std::printf("  in %s\n", fs::path(pack.path).filename().string().c_str());
        zpk_close(p);
    }
    if (!is_member && c.modding && c.modding->is_container && c.modding->is_container(path.c_str())) {
        const auto *list = owners.members_of(path);
        std::printf("  a container of %zu members, each a file %s#<n>:\n", list->size(), place_of(path).c_str());
        for (size_t k = 0; k < list->size() && k < 64; k++)
            std::printf("    #%zu  %s\n", k, size_text((*list)[k].size()).c_str());
        if (list->size() > 64)
            std::printf("    ...\n");
    }
    std::vector<std::string> names;
    auto twins = view.twins.find(is_member ? container : path);
    if (twins != view.twins.end())
        for (const std::string &name : twins->second)
            if (name == path || name.rfind(path + "#", 0) == 0 || name.rfind(path + "@", 0) == 0 ||
                name.rfind(path + "|", 0) == 0)
                names.push_back(name);
    for (const std::string &name : names) {
        size_t count = 0;
        owners.picture(name, "", &count);
        const std::string folder =
            fs::path(place_of(name + ZMOD_FORMS_SUFFIX "\\00.png")).parent_path().generic_string();
        if (count)
            std::printf("  pictures: %zu in %s/ (00.png to %02zu.png)\n", count, folder.c_str(), count - 1);
        else
            std::printf("  a twin without pictures: %s\n", name.c_str());
    }
    std::map<std::string, std::vector<uint8_t>> forms;
    std::string error;
    if (export_forms(c, view, path, data, forms, error)) {
        const int folder_kind = forms_kind(forms);
        for (const auto &form : forms) {
            const std::string key = path + ZMOD_FORMS_SUFFIX "\\" + game_path(form.first);
            std::printf("  form: %s%s\n", place_of(key, folder_kind).c_str(),
                        kind_of(key, folder_kind) == ZMOD_KIND_FILES ? " (with --raw)" : "");
        }
    }
    /* The mods that change it, of the mods folder and --mod. */
    ZmodList *found = zmod_list_create();
    zmod_discover(found, mods_folder(c).c_str(), c.game->id);
    for (const std::string &m : c.options.mods)
        zmod_list_add(found, m.c_str(), c.game->id);
    for (int i = 0; i < zmod_list_count(found); i++) {
        const ZmodInfo *m = zmod_list_at(found, i);
        if (!m->valid)
            continue;
        struct Match {
            const std::string &path;
            std::vector<std::string> keys;
        } match = {path, {}};
        zmod_files(
            m,
            [](void *user, const char *key, const char *place, uint64_t) {
                Match &mt = *static_cast<Match *>(user);
                const std::string k = key;
                if (k == mt.path || k.rfind(mt.path + "#", 0) == 0 || k.rfind(mt.path + "@", 0) == 0 ||
                    k.rfind(mt.path + ZMOD_FORMS_SUFFIX "\\", 0) == 0)
                    mt.keys.push_back(place);
            },
            &match);
        for (const std::string &k : match.keys)
            std::printf("  changed by the mod %s: %s\n", m->manifest.id, k.c_str());
    }
    zmod_list_destroy(found);
    return 0;
}

/* ---- The command line ---- */

const char kUsage[] =
    "usage: zmod <command> --game <id> [options]\n"
    "\n"
    "commands:\n"
    "  extract <folder> [pattern...]  write what can be edited of the game's files, one folder per kind with\n"
    "                                 the game path inside: textures/<path>/NN.png (with index.txt),\n"
    "                                 models/<path>/model.gltf, sounds/<path>/NN.wav, movies/<path>/movie.mkv,\n"
    "                                 the game's text as tables: text/scenes/<scene>.csv, text/<group>.csv,\n"
    "                                 and the records of its data files as tables: tables/<table>.csv.\n"
    "                                 A pattern chooses game paths: data/chara/*, **.xtx; * stays inside one\n"
    "                                 folder, ** does not. Files already there with the same bytes are kept,\n"
    "                                 so a stopped run goes on; a data table already there is kept.\n"
    "  diff <edited folder> <mod>     copy what differs from the game into the mod folder at the same places:\n"
    "                                 single pictures, forms, whole files, members, the rows of text tables\n"
    "                                 whose text is not their original and the rows of data tables with a\n"
    "                                 cell that is not the game's; mod.toml is written when the folder has none\n"
    "  check <mod>                    validate a mod folder or pack and print its conflicts with the active mods\n"
    "  new <id> [folder]              a mod folder with its mod.toml, in the game's mods folder by default\n"
    "  pack <mod folder> [out.zpk]    the mod as one pack, mod.toml included (<id>.zpk beside the folder)\n"
    "  list                           the mods of the game's mods folder and the active order\n"
    "  info <game path>               what a path is: file or member, members, its pictures and forms with\n"
    "                                 their places in a mod folder, the mods that change it\n"

    "\n"
    "options:\n"
    "  --game <id>                    the game: %s\n"
    "  --data-dir <folder>            the root of the user folders (settings, data, mods), as the program's\n"
    "  --pack <main.zpk>              the game's main pack (by default <data>/<id>/main.zpk); the disc packs\n"
    "                                 and render.zpk are beside it\n"
    "  --mods-folder <folder>         the game's mods folder (by default <user folder>/mods/<id>/)\n"
    "  --mod <path>                   a mod above the active ones, as the program's --mod (repeatable)\n"
    "  --with-mods                    extract, diff: the files as the active mods make them\n"
    "  --raw                          extract: also write the game's files as they are, and the members of its\n"
    "                                 containers as <container>#<n>, into files/<path>\n"
    "  --verify                       extract: read every picture already there back as the program loads it,\n"
    "                                 compare it with the twin's picture and write again those that differ\n"
    "  --id, --name, --version, --author, --description <text>\n"
    "                                 the manifest that new and diff write\n"
    "  --project-pack <file>          the program's data pack of the game (<id>.project.zpk, its text tables),\n"
    "                                 by default the one beside zmod or beside the program of its build\n"
    "  --quiet                        no progress and no list of files\n";

int usage(const ZGameModule *const *games, int count) {
    std::string ids;
    for (int i = 0; i < count; i++)
        ids += (i ? ", " : "") + std::string(games[i]->id);
    std::fprintf(stderr, kUsage, ids.c_str());
    return 2;
}

} // namespace

int zmod_tool_run(int argc, char **argv, const ZGameModule *const *games, int count) {
    Context c;
    Options &o = c.options;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        auto value = [&](std::string &to) -> bool {
            if (i + 1 >= argc)
                return false;
            to = argv[++i];
            return true;
        };
        bool ok = true;
        if (a == "--game")
            ok = value(o.game);
        else if (a == "--data-dir")
            ok = value(o.data_dir);
        else if (a == "--pack")
            ok = value(o.pack);
        else if (a == "--mods-folder")
            ok = value(o.mods_folder);
        else if (a == "--mod") {
            std::string m;
            ok = value(m);
            o.mods.push_back(m);
        } else if (a == "--id")
            ok = value(o.id);
        else if (a == "--name")
            ok = value(o.name);
        else if (a == "--version")
            ok = value(o.version);
        else if (a == "--author")
            ok = value(o.author);
        else if (a == "--description")
            ok = value(o.description);
        else if (a == "--project-pack")
            ok = value(o.project_pack);
        else if (a == "--raw")
            o.raw = true;
        else if (a == "--with-mods")
            o.with_mods = true;
        else if (a == "--verify")
            o.verify = true;
        else if (a == "--quiet")
            o.quiet = true;
        else if (a == "--help" || a == "-h")
            return usage(games, count);
        else if (a.rfind("--", 0) == 0) {
            std::fprintf(stderr, "zmod: unknown option %s\n", a.c_str());
            return usage(games, count);
        } else
            o.words.push_back(a);
        if (!ok) {
            std::fprintf(stderr, "zmod: %s needs a value\n", a.c_str());
            return 2;
        }
    }
    if (o.words.empty())
        return usage(games, count);
    if (o.game.empty() && count == 1)
        o.game = games[0]->id;
    for (int i = 0; i < count; i++)
        if (o.game == games[i]->id)
            c.game = games[i];
    if (!c.game) {
        std::fprintf(stderr, o.game.empty() ? "zmod: give the game with --game\n" : "zmod: no game '%s'\n",
                     o.game.c_str());
        return usage(games, count);
    }
    c.modding = c.game->modding;
    if (!o.data_dir.empty())
        zp_set_data_root(o.data_dir.c_str());
    else
        zp_init("zohar");
    c.main_pack = !o.pack.empty() ? o.pack : user_folder(ZP_PATH_USER_DATA, c.game->id, "/") + c.game->main_pack;
    /* The program's data pack: given, beside zmod (a release), or beside the program of the build
     * zmod belongs to (build/<preset>/app/). */
    std::error_code ec;
    if (!o.project_pack.empty()) {
        if (!fs::is_regular_file(fs::path(o.project_pack), ec)) {
            std::fprintf(stderr, "zmod: no file %s\n", o.project_pack.c_str());
            return 1;
        }
        c.project_pack = o.project_pack;
    } else {
        char program_folder[1024] = "";
        zp_path(ZP_PATH_EXECUTABLE, program_folder, sizeof(program_folder));
        const std::string project_name = std::string(c.game->id) + ".project.zpk";
        for (const fs::path &candidate :
             {fs::path(program_folder) / project_name, fs::path(program_folder) / ".." / "app" / project_name})
            if (c.project_pack.empty() && fs::is_regular_file(candidate, ec))
                c.project_pack = candidate.string();
    }
    const std::string &command = o.words[0];
    if (command == "extract")
        return command_extract(c);
    if (command == "diff")
        return command_diff(c);
    if (command == "check")
        return command_check(c);
    if (command == "new")
        return command_new(c);
    if (command == "pack")
        return command_pack(c);
    if (command == "list")
        return command_list(c);
    if (command == "info")
        return command_info(c);
    std::fprintf(stderr, "zmod: no command '%s'\n", command.c_str());
    return usage(games, count);
}
