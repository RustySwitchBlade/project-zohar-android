#include "game_files.h"

#include <filesystem>
#include <system_error>

namespace fs = std::filesystem;

namespace {

/* The program's paths are UTF-8 on every system. */
fs::path to_path(const std::string &text) {
    return fs::path(std::u8string(text.begin(), text.end()));
}

uint64_t file_bytes(const fs::path &path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec))
        return 0;
    const uintmax_t size = fs::file_size(path, ec);
    return ec ? 0 : static_cast<uint64_t>(size);
}

const char *const kSuffixes[] = {"", ".part", ".journal"};

struct DiscSum {
    uint64_t bytes = 0;
    std::vector<std::string> folders;
};

void add_entry(void *user, const char *name, const ZdExtent *extent) {
    DiscSum *sum = static_cast<DiscSum *>(user);
    if (extent->is_directory)
        sum->folders.push_back(name);
    else
        sum->bytes += extent->size;
}

uint64_t sum_folder(ZdDisc *disc, const std::string &path, int depth) {
    DiscSum sum;
    if (depth > 8 || zd_list(disc, path.c_str(), add_entry, &sum) != Z_OK)
        return 0;
    for (const std::string &name : sum.folders)
        if (!name.empty() && name != "." && name != "..")
            sum.bytes += sum_folder(disc, path.empty() ? name : path + "/" + name, depth + 1);
    return sum.bytes;
}

} // namespace

std::vector<std::string> game_pack_names(const ZGameModule *game) {
    std::vector<std::string> names = {game->main_pack};
    for (int disc = 0; disc < game->disc_count; disc++)
        for (const char *name : {game->discs[disc].pack, game->discs[disc].render_pack})
            if (name)
                names.push_back(name);
    names.push_back("render.zpk");
    return names;
}

uint64_t game_files_bytes(const ZGameModule *game, const std::string &folder) {
    uint64_t bytes = 0;
    for (const std::string &name : game_pack_names(game))
        for (const char *suffix : kSuffixes)
            bytes += file_bytes(to_path(folder) / (name + suffix));
    return bytes;
}

uint64_t game_files_reused(const ZGameModule *game, const std::string &folder, int disc, bool same_program) {
    const auto bytes = [&folder](const std::string &name) { return file_bytes(to_path(folder) / name); };
    const std::string common = game->main_pack;
    if (game->disc_count == 1)
        return bytes(common + ".part");
    uint64_t reused = bytes(common + ".part") + (same_program ? bytes(common) : 0);
    if (disc >= 0 && disc < game->disc_count && game->discs[disc].pack) {
        const std::string own = game->discs[disc].pack;
        reused += bytes(own + ".part") + (same_program ? bytes(own) : 0);
    }
    return reused;
}

bool game_files_remove(const ZGameModule *game, const std::string &folder, std::string &failed) {
    for (const std::string &name : game_pack_names(game)) {
        for (const char *suffix : kSuffixes) {
            std::error_code ec;
            fs::remove(to_path(folder) / (name + suffix), ec);
            if (ec) {
                failed = name + suffix;
                return false;
            }
        }
    }
    return true;
}

uint64_t disc_bytes_needed(ZdDisc *disc) {
    const uint64_t bytes = sum_folder(disc, "", 0);
    return bytes + bytes / 20;
}

bool folder_bytes_free(const std::string &folder, uint64_t &bytes) {
    std::error_code ec;
    fs::path path = fs::absolute(to_path(folder), ec);
    if (ec)
        return false;
    while (!fs::exists(path, ec) && path.has_parent_path() && path.parent_path() != path)
        path = path.parent_path();
    const fs::space_info space = fs::space(path, ec);
    if (ec || space.available == static_cast<uintmax_t>(-1))
        return false;
    bytes = static_cast<uint64_t>(space.available);
    return true;
}
