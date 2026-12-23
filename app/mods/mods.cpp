/* The mods of a session, see mods.h.
 *
 * The stack, highest first: the generated layer of the mods, the mods (the last of the active list
 * and then the command line on top), the render pack, the main pack and the packs of the discs, the
 * project data pack. A file of a mod replaces the file of the same game path in every pack below
 * it, the project's text tables included (their entries merge layer by layer). */
#include "mods.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace fs = std::filesystem;

std::vector<ZcfgOption *> mods_register_options(ZcfgRegistry *settings, const std::vector<std::string> &game_ids) {
    std::vector<ZcfgOption *> options;
    for (const std::string &id : game_ids) {
        const std::string key = "files.mods." + id;
        ZcfgMeta meta = {nullptr, ZCFG_APPLY_RESTART};
        options.push_back(zcfg_register_string(settings, key.c_str(), "", &meta));
    }
    return options;
}

ZcfgOption *mods_active_option(ZcfgRegistry *settings, const char *game_id) {
    return zcfg_find(settings, (std::string("files.mods.") + game_id).c_str());
}

std::string mods_folder(const ZGameModule *game) {
    char folder[1024];
    if (zp_path(ZP_PATH_MODS, folder, sizeof(folder)) != Z_OK)
        return std::string("mods/") + game->id + "/";
    return std::string(folder) + game->id + "/";
}

std::string mods_cache_folder(const ZGameModule *game) {
    char folder[1024];
    if (zp_path(ZP_PATH_USER_DATA, folder, sizeof(folder)) != Z_OK)
        return std::string(game->id) + "/modcache/";
    return std::string(folder) + game->id + "/modcache/";
}

namespace {

std::string trimmed(const std::string &text) {
    const size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return std::string();
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

} // namespace

std::vector<std::string> mods_split_ids(const std::string &setting) {
    std::vector<std::string> ids;
    size_t at = 0;
    while (at <= setting.size()) {
        const size_t end = std::min(setting.find(',', at), setting.size());
        const std::string id = trimmed(setting.substr(at, end - at));
        at = end + 1;
        if (!id.empty() && std::find(ids.begin(), ids.end(), id) == ids.end())
            ids.push_back(id);
    }
    return ids;
}

std::string mods_join_ids(const std::vector<std::string> &ids) {
    std::string text;
    for (const std::string &id : ids)
        text += (text.empty() ? "" : ",") + id;
    return text;
}

bool mods_set_enabled(std::vector<std::string> &ids, const std::string &id, bool enabled) {
    const auto at = std::find(ids.begin(), ids.end(), id);
    if (enabled == (at != ids.end()))
        return false;
    if (enabled)
        ids.push_back(id);
    else
        ids.erase(at);
    return true;
}

bool mods_move(std::vector<std::string> &ids, size_t index, int delta) {
    const long target = static_cast<long>(index) + delta;
    if (index >= ids.size() || target < 0 || target >= static_cast<long>(ids.size()) || delta == 0)
        return false;
    std::swap(ids[index], ids[static_cast<size_t>(target)]);
    return true;
}

ModsFound::~ModsFound() {
    zmod_list_destroy(list);
}

void ModsFound::scan(const ZGameModule *game) {
    scan_folder(mods_folder(game), game->id);
}

void ModsFound::scan_folder(const std::string &folder, const char *game_id) {
    zmod_list_destroy(list);
    list = zmod_list_create();
    other_game.clear();
    zmod_discover(list, folder.c_str(), game_id);
    for (int i = 0; i < zmod_list_count(list); i++) {
        const ZmodInfo *info = zmod_list_at(list, i);
        ZmodInfo other;
        /* Sound when read without the game's name: the only fault is the game it names. */
        other_game.push_back(!info->valid && zmod_read(info->path, nullptr, &other) == Z_OK && other.valid);
    }
}

const ZmodInfo *ModsFound::find(const std::string &id) const {
    const ZmodInfo *first = nullptr;
    for (int i = 0; i < zmod_list_count(list); i++) {
        const ZmodInfo *info = zmod_list_at(list, i);
        if (id != info->manifest.id)
            continue;
        if (info->valid)
            return info;
        if (!first)
            first = info;
    }
    return first;
}

namespace {

struct ConflictRows {
    const ZmodList *mods;
    std::vector<ModsConflictRow> *rows;
};

std::string mod_name(const ZmodInfo *mod) {
    return mod->manifest.name[0] ? mod->manifest.name : mod->manifest.id;
}

void collect_conflict(void *user, const ZmodConflict *c) {
    const ConflictRows &out = *static_cast<ConflictRows *>(user);
    ModsConflictRow row;
    row.kind = c->kind;
    row.path = c->path;
    row.id = c->id ? c->id : "";
    row.column = c->column ? c->column : "";
    row.winner = mod_name(zmod_list_at(out.mods, c->winner));
    row.loser = mod_name(zmod_list_at(out.mods, c->loser));
    out.rows->push_back(row);
}

} // namespace

std::vector<ModsConflictRow> mods_conflict_rows(const ZGameModule *game, const std::string &main_pack,
                                                const ModsFound &found, const std::vector<std::string> &ids) {
    std::vector<ModsConflictRow> rows;
    ZmodList *active = zmod_list_create();
    zmod_activate(found.list, mods_join_ids(ids).c_str(), active, nullptr, nullptr);
    /* The game's packs, for the values of its data tables. */
    ZfsSystem *files = nullptr;
    if (!main_pack.empty() && zmod_list_count(active) > 1) {
        files = zfs_create(1);
        zfs_mount_pack(files, main_pack.c_str(), 0, nullptr);
        const size_t slash = main_pack.find_last_of("/\\");
        const std::string folder = slash == std::string::npos ? std::string() : main_pack.substr(0, slash + 1);
        for (int d = 0; d < game->disc_count; d++)
            if (game->discs[d].pack)
                zfs_mount_pack(files, (folder + game->discs[d].pack).c_str(), 0, nullptr);
        zfs_set_disc(files, ZFS_DISC_ALL);
    }
    ConflictRows out = {active, &rows};
    zmod_conflicts(active, game->modding, files, collect_conflict, &out);
    if (files)
        zfs_destroy(files);
    zmod_list_destroy(active);
    return rows;
}

namespace {

void log_problem(void *user, const char *text) {
    zlog_write(*static_cast<int *>(user), ZLOG_WARN, "%s", text);
}

struct ConflictLog {
    const ZmodList *mods;
    int channel;
};

void log_conflict(void *user, const ZmodConflict *c) {
    const ConflictLog &log = *static_cast<ConflictLog *>(user);
    const char *winner = zmod_list_at(log.mods, c->winner)->manifest.id;
    const char *loser = zmod_list_at(log.mods, c->loser)->manifest.id;
    switch (c->kind) {
    case ZMOD_CONFLICT_MEMBER:
        zlog_write(log.channel, ZLOG_WARN, "mods %s and %s both replace member %s: the one of %s is used", winner,
                   loser, c->path, winner);
        break;
    case ZMOD_CONFLICT_IMAGE:
        zlog_write(log.channel, ZLOG_WARN, "mods %s and %s both replace the picture %s: the one of %s is used", winner,
                   loser, c->path, winner);
        break;
    case ZMOD_CONFLICT_TEXT:
        zlog_write(log.channel, ZLOG_WARN, "mods %s and %s both change the row %s of %s: the one of %s is used", winner,
                   loser, c->id, c->path, winner);
        break;
    case ZMOD_CONFLICT_TABLE:
        zlog_write(log.channel, ZLOG_WARN,
                   "mods %s and %s both change the column %s of the row %s of %s: the one of %s is used", winner, loser,
                   c->column, c->id, c->path, winner);
        break;
    case ZMOD_CONFLICT_FILE_AND_MEMBER:
        zlog_write(log.channel, ZLOG_WARN,
                   "mods %s and %s change %s, one the whole file and the other a member: "
                   "%s is above",
                   winner, loser, c->path, winner);
        break;
    default:
        zlog_write(log.channel, ZLOG_WARN, "mods %s and %s both hold %s: the one of %s is used", winner, loser, c->path,
                   winner);
        break;
    }
}

} // namespace

ZmodList *mods_active(const ZGameModule *game, const char *active, const std::vector<std::string> &command_line,
                      int log_channel) {
    ZmodList *found = zmod_list_create();
    ZmodList *mods = zmod_list_create();
    if (active && active[0]) {
        zmod_discover(found, mods_folder(game).c_str(), game->id);
        zmod_activate(found, active, mods, log_problem, &log_channel);
    }
    zmod_list_destroy(found);
    for (const std::string &path : command_line) {
        zmod_list_add(mods, path.c_str(), game->id);
        const ZmodInfo *mod = zmod_list_at(mods, zmod_list_count(mods) - 1);
        if (!mod->valid)
            zlog_write(log_channel, ZLOG_ERROR, "mod %s is left out: %s. The game runs without it", path.c_str(),
                       mod->error);
    }
    return mods;
}

void mods_log_conflicts(const ZGameModule *game, const ZmodList *mods, ZfsSystem *files, int log_channel) {
    ConflictLog log = {mods, log_channel};
    zmod_conflicts(mods, game->modding, files, log_conflict, &log);
}

namespace {

struct LayerCallbacks {
    const std::function<void(const ZGameConvertProgress &)> *progress;
    const std::function<bool()> *stop;
};

void layer_progress(void *user, const ZGameConvertProgress *p) {
    const LayerCallbacks &c = *static_cast<LayerCallbacks *>(user);
    if (*c.progress)
        (*c.progress)(*p);
}

bool layer_stop(void *user) {
    const LayerCallbacks &c = *static_cast<LayerCallbacks *>(user);
    return *c.stop && (*c.stop)();
}

} // namespace

int mods_prepare_layer(const ZGameModule *game, const ZmodList *mods, const std::string &main_pack, ZmodLayerJob &job,
                       const std::function<void(const ZGameConvertProgress &)> &progress,
                       const std::function<bool()> &stop) {
    const std::string cache = mods_cache_folder(game);
    LayerCallbacks callbacks = {&progress, &stop};
    job = ZmodLayerJob();
    job.game = game;
    job.mods = mods;
    job.main_pack = main_pack.c_str();
    char program_folder[1024] = "";
    zp_path(ZP_PATH_EXECUTABLE, program_folder, sizeof(program_folder));
    const std::string project_pack = std::string(program_folder) + game->id + ".project.zpk";
    job.project_pack = project_pack.c_str();
    job.cache_folder = cache.c_str();
    job.progress = layer_progress;
    job.stop_requested = layer_stop;
    job.user = &callbacks;
    int result = zmod_layer_prepare(&job);
    job.main_pack = job.cache_folder = job.project_pack = nullptr;
    job.progress = nullptr;
    job.stop_requested = nullptr;
    job.user = nullptr;
    return result;
}

int mods_mount_session(ZfsSystem *files, const ZGameModule *game, const char *active,
                       const std::vector<std::string> &command_line, const std::string &main_pack, int log_channel,
                       bool *font_shadow_out, int *font_margin_out, int *caption_background_out) {
    ZmodList *mods = mods_active(game, active, command_line, log_channel);
    const int mounted = zmod_mount(files, mods, log_channel);
    const bool font_shadow = zmod_list_font_shadow(mods);
    if (font_shadow_out)
        *font_shadow_out = font_shadow;
    if (!font_shadow)
        zlog_write(log_channel, ZLOG_INFO, "mods: built-in font shadow/outline pass disabled by mod.toml (font_shadow = false)");
    const int font_margin = zmod_list_font_margin(mods);
    if (font_margin_out)
        *font_margin_out = font_margin;
    if (font_margin > 0)
        zlog_write(log_channel, ZLOG_INFO,
                   "mods: proportional glyph margin set to %d px by mod.toml (font_margin = %d)", font_margin,
                   font_margin);
    const int caption_background = zmod_list_caption_background(mods);
    if (caption_background_out)
        *caption_background_out = caption_background;
    if (caption_background > 0)
        zlog_write(log_channel, ZLOG_INFO,
                   "mods: cutscene caption background band enabled at %d%% opacity by mod.toml (caption_background = %d)",
                   caption_background, caption_background);
    if (mounted > 0) {
        mods_log_conflicts(game, mods, files, log_channel);
        /* The layer's progress on the log, at each stage and every tenth of it. */
        std::string stage;
        uint64_t tenth = 0;
        auto progress = [&](const ZGameConvertProgress &p) {
            const uint64_t now = p.files_total ? p.files_done * 10 / p.files_total : 0;
            if (stage == p.stage && now == tenth)
                return;
            if (stage != p.stage)
                zlog_write(log_channel, ZLOG_INFO, "mods: building the generated layer: %s", p.stage);
            stage = p.stage;
            tenth = now;
            zlog_write(log_channel, ZLOG_INFO, "mods: %s %llu of %llu (%s)", p.stage,
                       static_cast<unsigned long long>(p.files_done), static_cast<unsigned long long>(p.files_total),
                       p.current ? p.current : "");
        };
        ZmodLayerJob job;
        int result = mods_prepare_layer(game, mods, main_pack, job, progress, std::function<bool()>());
        if (result != Z_OK)
            zlog_write(log_channel, ZLOG_ERROR,
                       "the generated layer of the mods cannot be built (%d): %s. The mods "
                       "run without the twins of the files they change",
                       result, job.error);
        else if (job.needed && zfs_mount_pack(files, job.path, ZMOD_LAYER_PRIORITY, nullptr) != Z_OK)
            zlog_write(log_channel, ZLOG_ERROR, "the generated layer %s cannot be mounted", job.path);
        else if (job.needed)
            zlog_write(log_channel, ZLOG_INFO, "mods: generated layer %s mounted%s", job.path,
                       job.built ? ", built for this set of mods" : "");
    }
    zmod_list_destroy(mods);
    return mounted;
}

/* ---- Adding and removing mods ---- */

namespace {

std::string without_trailing_separators(std::string path) {
    while (path.size() > 1 && (path.back() == '/' || path.back() == '\\'))
        path.pop_back();
    return path;
}

/* Whether child is parent or lies below it. */
bool is_inside(const fs::path &child, const fs::path &parent) {
    std::error_code ec;
    const fs::path c = fs::weakly_canonical(child, ec);
    const fs::path p = fs::weakly_canonical(parent, ec);
    auto at = c.begin();
    for (auto part = p.begin(); part != p.end(); ++part, ++at) {
        if (at == c.end() || *at != *part)
            return false;
    }
    return true;
}

bool same_place(const fs::path &a, const fs::path &b) {
    std::error_code ec;
    return fs::exists(a, ec) && fs::exists(b, ec) && fs::equivalent(a, b, ec);
}

/* Beside the mods folder, where a mod is copied to before it is renamed into the folder: no mod
 * list reads that place. */
fs::path side_place(const std::string &folder, const std::string &id, const char *what) {
    const fs::path root(without_trailing_separators(folder));
    return root.parent_path() / (std::string(".") + what + "-" + root.filename().string() + "-" + id);
}

} // namespace

ModsAddPlan mods_add_check(const std::string &folder, const char *game_id, const ModsFound &found,
                           const std::string &source) {
    ModsAddPlan plan;
    plan.source = without_trailing_separators(source);
    std::error_code ec;
    const fs::path from(plan.source);
    if (plan.source.empty() || !fs::exists(from, ec)) {
        plan.status = MODS_ADD_NOT_FOUND;
        return plan;
    }
    plan.pack = !fs::is_directory(from, ec);
    ZmodInfo info;
    zmod_read(plan.source.c_str(), game_id, &info);
    if (!info.valid) {
        /* Sound when read without the game's name: the only fault is the game it names. */
        ZmodInfo other;
        if (zmod_read(plan.source.c_str(), nullptr, &other) == Z_OK && other.valid) {
            plan.status = MODS_ADD_OTHER_GAME;
            plan.manifest = other.manifest;
        } else {
            plan.status = MODS_ADD_NOT_A_MOD;
            plan.detail = info.error[0] ? info.error : "it is neither a mod folder nor a pack";
        }
        return plan;
    }
    plan.manifest = info.manifest;
    const std::string id = info.manifest.id;
    const fs::path target = fs::path(without_trailing_separators(folder)) / (id + (plan.pack ? ".zpk" : ""));
    plan.target = target.string();
    const ZmodInfo *installed = found.find(id);
    if (installed && !installed->valid)
        installed = nullptr;
    if (same_place(from, target) || (installed && same_place(from, installed->path))) {
        plan.status = MODS_ADD_ALREADY_HERE;
        return plan;
    }
    if (!plan.pack && is_inside(folder, from)) {
        plan.status = MODS_ADD_INSIDE;
        return plan;
    }
    if (installed)
        plan.installed = *installed;
    if (fs::exists(fs::symlink_status(target, ec)) && !(installed && same_place(installed->path, target))) {
        plan.status = MODS_ADD_NAME_TAKEN;
        return plan;
    }
    plan.status = installed ? MODS_ADD_REPLACE : MODS_ADD_OK;
    return plan;
}

int mods_compare_versions(const char *a, const char *b) {
    while (*a && *b) {
        if (std::isdigit(static_cast<unsigned char>(*a)) && std::isdigit(static_cast<unsigned char>(*b))) {
            while (*a == '0' && std::isdigit(static_cast<unsigned char>(a[1])))
                a++;
            while (*b == '0' && std::isdigit(static_cast<unsigned char>(b[1])))
                b++;
            size_t na = 0, nb = 0;
            while (std::isdigit(static_cast<unsigned char>(a[na])))
                na++;
            while (std::isdigit(static_cast<unsigned char>(b[nb])))
                nb++;
            if (na != nb)
                return na < nb ? -1 : 1;
            const int c = std::strncmp(a, b, na);
            if (c != 0)
                return c < 0 ? -1 : 1;
            a += na;
            b += nb;
        } else if (*a != *b) {
            return static_cast<unsigned char>(*a) < static_cast<unsigned char>(*b) ? -1 : 1;
        } else {
            a++;
            b++;
        }
    }
    return *a ? 1 : *b ? -1 : 0;
}

namespace {

/* One file copied in pieces, so that the progress moves and a cancel is seen within a megabyte. */
int copy_one_file(const fs::path &from, const fs::path &to, ModsCopyState &state, std::string &error) {
    std::ifstream in(from, std::ios::binary);
    if (!in) {
        error = "cannot read " + from.string();
        return MODS_COPY_FAILED;
    }
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot write " + to.string();
        return MODS_COPY_FAILED;
    }
    std::vector<char> buffer(1u << 20);
    while (in) {
        if (state.cancel.load())
            return MODS_COPY_CANCELLED;
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = in.gcount();
        if (count > 0) {
            out.write(buffer.data(), count);
            if (!out) {
                error = "cannot write " + to.string() + " (is the disk full?)";
                return MODS_COPY_FAILED;
            }
            state.done += static_cast<uint64_t>(count);
        }
    }
    if (!in.eof()) {
        error = "cannot read " + from.string();
        return MODS_COPY_FAILED;
    }
    out.close();
    if (out.fail()) {
        error = "cannot write " + to.string() + " (is the disk full?)";
        return MODS_COPY_FAILED;
    }
    return MODS_COPY_OK;
}

uint64_t tree_size(const fs::path &from) {
    uint64_t total = 0;
    std::error_code ec;
    fs::recursive_directory_iterator it(from, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        std::error_code size_ec;
        if (it->is_regular_file(size_ec))
            total += static_cast<uint64_t>(it->file_size(size_ec));
    }
    return total;
}

int copy_tree(const fs::path &from, const fs::path &to, ModsCopyState &state, std::string &error) {
    std::error_code ec;
    fs::create_directories(to, ec);
    if (ec) {
        error = "cannot create " + to.string() + ": " + ec.message();
        return MODS_COPY_FAILED;
    }
    fs::recursive_directory_iterator it(from, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        std::error_code entry_ec;
        const fs::path rel = fs::relative(it->path(), from, entry_ec);
        if (entry_ec) {
            error = "cannot read " + it->path().string() + ": " + entry_ec.message();
            return MODS_COPY_FAILED;
        }
        const fs::path destination = to / rel;
        if (it->is_directory(entry_ec)) {
            fs::create_directories(destination, entry_ec);
            if (entry_ec) {
                error = "cannot create " + destination.string() + ": " + entry_ec.message();
                return MODS_COPY_FAILED;
            }
        } else if (it->is_regular_file(entry_ec)) {
            const int result = copy_one_file(it->path(), destination, state, error);
            if (result != MODS_COPY_OK)
                return result;
        }
    }
    if (ec) {
        error = "cannot read " + from.string() + ": " + ec.message();
        return MODS_COPY_FAILED;
    }
    return MODS_COPY_OK;
}

} // namespace

int mods_add_copy(const ModsAddPlan &plan, const std::string &folder, ModsCopyState &state, std::string &error) {
    error.clear();
    state.done = 0;
    state.total = 0;
    if (plan.status != MODS_ADD_OK && plan.status != MODS_ADD_REPLACE) {
        error = "the mod cannot be added";
        return MODS_COPY_FAILED;
    }
    std::error_code ec;
    fs::create_directories(without_trailing_separators(folder), ec);
    if (ec) {
        error = "cannot create the mods folder: " + ec.message();
        return MODS_COPY_FAILED;
    }
    const fs::path from(plan.source), target(plan.target);
    const std::string id = plan.manifest.id;
    const fs::path temporary = side_place(folder, id, "adding");
    const fs::path backup = side_place(folder, id, "replaced");
    fs::remove_all(temporary, ec);
    fs::remove_all(backup, ec);
    state.total = plan.pack ? static_cast<uint64_t>(fs::file_size(from, ec)) : tree_size(from);
    const int result = plan.pack ? copy_one_file(from, temporary, state, error) : copy_tree(from, temporary, state, error);
    if (result != MODS_COPY_OK) {
        fs::remove_all(temporary, ec);
        return result;
    }
    /* The mod that is replaced is set aside, not deleted, until the new one is in its place. */
    const bool replacing = plan.status == MODS_ADD_REPLACE;
    if (replacing) {
        fs::rename(plan.installed.path, backup, ec);
        if (ec) {
            error = std::string("cannot replace ") + plan.installed.path + ": " + ec.message();
            fs::remove_all(temporary, ec);
            return MODS_COPY_FAILED;
        }
    }
    fs::rename(temporary, target, ec);
    if (ec) {
        error = "cannot move the mod into " + target.string() + ": " + ec.message();
        std::error_code ignored;
        if (replacing)
            fs::rename(backup, plan.installed.path, ignored);
        fs::remove_all(temporary, ignored);
        return MODS_COPY_FAILED;
    }
    if (replacing)
        fs::remove_all(backup, ec);
    return MODS_COPY_OK;
}

ModsAddJob::ModsAddJob(const ModsAddPlan &plan_, const std::string &folder)
    : plan(plan_), folder_(folder) {
    thread_ = std::thread([this]() {
        result = mods_add_copy(plan, folder_, state, error);
        finished_.store(true);
    });
}

ModsAddJob::~ModsAddJob() {
    state.cancel.store(true);
    wait();
}

void ModsAddJob::wait() {
    if (thread_.joinable())
        thread_.join();
}

bool mods_remove(const std::string &folder, const std::string &mod_path, std::string &error) {
    error.clear();
    const fs::path mod(without_trailing_separators(mod_path));
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(mod, ec)) || !same_place(mod.parent_path(), without_trailing_separators(folder))) {
        error = "it is not in the mods folder";
        return false;
    }
    fs::remove_all(mod, ec);
    if (ec) {
        error = ec.message();
        return false;
    }
    return true;
}
