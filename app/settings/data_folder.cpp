/* Per-game converted data folder, see data_folder.h. */
#include "data_folder.h"

#include "conversion.h"

#include "zohar/zp.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <system_error>

namespace {

std::string trim_spaces(const std::string &text) {
    const size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return std::string();
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

bool is_sep(char c) {
    return c == '/' || c == '\\';
}

/* Whether path is a filesystem root such as "/" or "D:\" whose trailing separator must stay. */
bool is_root_path(const std::string &path) {
    if (path.size() == 1 && is_sep(path[0]))
        return true;
    if (path.size() == 3 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':' && is_sep(path[2]))
        return true;
    return false;
}

/* Trims whitespace and trailing separators unless the path is a drive/filesystem root. */
std::string clean_folder(std::string path) {
    path = trim_spaces(path);
    while (path.size() > 1 && is_sep(path.back()) && !is_root_path(path))
        path.pop_back();
    return path;
}

/* Separator style of an existing path: backslash for Windows-style paths, forward slash otherwise. */
char preferred_sep(const std::string &path) {
    if (path.find('\\') != std::string::npos)
        return '\\';
    if (path.size() >= 2 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':')
        return '\\';
    return '/';
}

std::string join_child(const std::string &folder, const std::string &child) {
    if (folder.empty())
        return child;
    if (is_sep(folder.back()))
        return folder + child;
    return folder + preferred_sep(folder) + child;
}

/* Canonical comparison form so "D:\Games\x1\" and "D:/Games/x1" compare equal. */
std::string compare_key(const std::string &folder) {
    std::string key = clean_folder(folder);
    for (char &c : key) {
        if (c == '\\')
            c = '/';
    }
#ifdef _WIN32
    for (char &c : key)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
#endif
    return key;
}

bool iequals_ascii(const std::string &a, const char *b) {
    size_t i = 0;
    for (; i < a.size() && b[i]; i++) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return i == a.size() && b[i] == '\0';
}

/* Whether folder's final path component matches game->id (case-insensitive). */
bool ends_with_game_id(const std::string &folder, const char *game_id) {
    if (!game_id || !game_id[0] || is_root_path(folder))
        return false;
    const size_t slash = folder.find_last_of("/\\");
    const std::string leaf = slash == std::string::npos ? folder : folder.substr(slash + 1);
    return iequals_ascii(leaf, game_id);
}

/* Whether folder already contains converted data belonging to this game. */
bool has_own_data(const ZGameModule *game, const std::string &folder) {
    if (!game || !game->main_pack)
        return false;
    const GameDataState state = game_data_state(game, folder);
    if (!state.main)
        return false;
    if (game->converter && game->converter->data_identity) {
        if (!state.identified)
            return false;
        if (state.identity.supported)
            return true;
        for (int i = 0; i < game->disc_count; i++) {
            const char *us = game->discs[i].product_code;
            const char *jp = game->discs[i].jp_product_code;
            if ((us && us[0] && iequals_ascii(state.identity.program, us)) ||
                (jp && jp[0] && iequals_ascii(state.identity.program, jp)))
                return true;
        }
        return false;
    }
    return true;
}

std::vector<size_t> utf8_starts(const std::string &text) {
    std::vector<size_t> starts;
    for (size_t i = 0; i < text.size(); i++) {
        if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80)
            starts.push_back(i);
    }
    return starts;
}

} // namespace

std::vector<ZcfgOption *> data_folder_register_options(ZcfgRegistry *settings, const std::vector<std::string> &game_ids) {
    std::vector<ZcfgOption *> options;
    for (const std::string &id : game_ids) {
        const std::string key = "files.data." + id;
        ZcfgMeta meta = {nullptr, ZCFG_APPLY_RESTART};
        options.push_back(zcfg_register_string(settings, key.c_str(), "", &meta));
    }
    return options;
}

ZcfgOption *data_folder_option(const ZcfgRegistry *settings, const char *game_id) {
    if (!settings || !game_id)
        return nullptr;
    return zcfg_find(const_cast<ZcfgRegistry *>(settings), (std::string("files.data.") + game_id).c_str());
}

std::string data_folder_default(const char *game_id) {
    char folder[1024];
    if (zp_path(ZP_PATH_USER_DATA, folder, sizeof(folder)) != Z_OK)
        return game_id ? std::string(game_id) : std::string();
    return clean_folder(std::string(folder) + (game_id ? game_id : ""));
}

static std::string executable_folder() {
    char folder[1024];
    if (zp_path(ZP_PATH_EXECUTABLE, folder, sizeof(folder)) != Z_OK)
        return std::string();
    return clean_folder(folder);
}

static std::filesystem::path u8_path(const std::string &text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

std::string data_folder_program(const char *game_id) {
    const std::string base = executable_folder();
    if (base.empty())
        return data_folder_default(game_id);
    const std::string data_dir = join_child(base, "data");
    return (game_id && game_id[0]) ? join_child(data_dir, game_id) : data_dir;
}

bool data_folder_same(const std::string &a, const std::string &b) {
    return compare_key(a) == compare_key(b);
}

bool data_folder_program_writable() {
    const std::string base = executable_folder();
    if (base.empty())
        return false;
    const std::filesystem::path probe = u8_path(join_child(base, ".zohar_write_probe.tmp"));
    std::error_code ec;
    if (std::filesystem::exists(probe, ec))
        return true;
    std::FILE *f = nullptr;
#ifdef _WIN32
    f = _wfopen(probe.c_str(), L"wb");
#else
    f = std::fopen(probe.c_str(), "wb");
#endif
    if (!f)
        return false;
    std::fclose(f);
    std::filesystem::remove(probe, ec);
    return true;
}

bool portable_mode_marker_exists() {
    const std::string base = executable_folder();
    if (base.empty())
        return false;
    std::error_code ec;
    return std::filesystem::exists(u8_path(join_child(base, "portable.txt")), ec);
}

bool portable_mode_set(bool enabled) {
    const std::string base = executable_folder();
    if (base.empty())
        return false;
    const std::filesystem::path marker = u8_path(join_child(base, "portable.txt"));
    std::error_code ec;
    if (!enabled) {
        std::filesystem::remove(marker, ec);
        return !std::filesystem::exists(marker, ec);
    }
    if (std::filesystem::exists(marker, ec))
        return true;
    std::FILE *f = nullptr;
#ifdef _WIN32
    f = _wfopen(marker.c_str(), L"wb");
#else
    f = std::fopen(marker.c_str(), "wb");
#endif
    if (!f)
        return false;
    std::fclose(f);
    return true;
}

std::string data_folder_resolve(const ZGameModule *game, const ZcfgRegistry *settings) {
    if (!game)
        return std::string();
    if (const ZcfgOption *opt = data_folder_option(settings, game->id)) {
        const std::string custom = clean_folder(zcfg_get_string(opt));
        if (!custom.empty())
            return custom;
    }
    return data_folder_default(game->id);
}

std::string data_folder_pack_path(const ZGameModule *game, const ZcfgRegistry *settings) {
    if (!game)
        return std::string();
    const std::string folder = data_folder_resolve(game, settings);
    if (folder.empty())
        return game->main_pack;
    return join_child(folder, game->main_pack);
}

std::string data_folder_choose_path(const ZGameModule *game, const std::string &picked,
                                    const std::vector<std::string> &other_folders) {
    const std::string cleaned = clean_folder(picked);
    if (cleaned.empty() || !game)
        return std::string();
    const std::string def_key = compare_key(data_folder_default(game->id));
    if (compare_key(cleaned) == def_key)
        return std::string();

    const std::string picked_key = compare_key(cleaned);
    bool collides = false;
    for (const std::string &other : other_folders) {
        if (!other.empty() && compare_key(other) == picked_key) {
            collides = true;
            break;
        }
    }

    std::string chosen;
    if (!collides && (ends_with_game_id(cleaned, game->id) || has_own_data(game, cleaned)))
        chosen = cleaned;
    else
        chosen = join_child(cleaned, game->id);

    if (compare_key(chosen) == def_key)
        return std::string();
    return chosen;
}

std::string data_folder_display(const std::string &folder, size_t max_chars) {
    const std::vector<size_t> starts = utf8_starts(folder);
    if (starts.size() <= max_chars || max_chars < 5)
        return folder;
    /* Keep the drive/root prefix and the end of the path so both the volume and folder stay visible. */
    const size_t head = std::min<size_t>(16, max_chars / 3);
    const size_t tail = max_chars - head - 1;
    return folder.substr(0, starts[head]) + "\xE2\x80\xA6" + folder.substr(starts[starts.size() - tail]);
}
