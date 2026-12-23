#include "achievements.h"

#include "achievement_account.h"
#include "achievements_module.h"
#include "ui_strings.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <rc_error.h>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>

struct AchievementsRun {
    const AchievementsModule *m = nullptr;
    const AchievementOptions *options = nullptr;
    const ZGameAchievements *game = nullptr;
    rc_client_t *client = nullptr;
    std::string hash, data_folder, dump_path, list_path, badges_folder;
    bool badges_dir_ready = false;
    uintptr_t generation = 0;
    std::unordered_set<std::string> known_badges; /* badge file names already on disk */
    std::mutex save_mutex;
    std::condition_variable save_cv;
    std::string pending_list_data;
    bool pending_list_dirty = false;
    bool save_stop = false;
    std::thread save_thread;
    int log = 0;
    uint64_t frames = 0;
    bool loaded = false;
    std::vector<AchievementPopup> popups;
    std::vector<std::pair<uint32_t, std::string>> challenges; /* the running ones: id and icon file */
    AchievementIndicators progress;                           /* only its progress fields */
    bool offline = false;                                     /* the server cannot be reached right now */
    bool at_title = false;
    /* Unlock popups held until the server has answered: none is shown for one it did not take. */
    struct Held {
        uint32_t id = 0;
        std::string title, text, icon;
    };
    std::vector<Held> held;
};

namespace {

AchievementsRun *g_run = nullptr;
uintptr_t g_next_generation = 1;

/* The server's note about a program it does not know, sent as an achievement that unlocks at once.
 * It says that hardcore unlocks cannot be earned, and this program offers casual mode only. */
constexpr uint32_t kUnknownProgramNote = 101000001;

uint32_t read_memory(uint32_t address, uint8_t *buffer, uint32_t size) {
    return g_run && g_run->game->read ? g_run->game->read(address, buffer, size) : 0;
}

void log_line(int level, const char *text) {
    if (g_run)
        zlog_write(g_run->log, level == 2 ? ZLOG_ERROR : level == 1 ? ZLOG_WARN : ZLOG_INFO, "%s", text);
}

void show(const std::string &title, const std::string &text, int sound, const std::string &icon = "") {
    if (g_run)
        g_run->popups.push_back({title, text, sound, icon});
}

/* A word about the achievements themselves. */
void tell(const std::string &text) {
    show(ui_text("settings.group.achievements"), text, ACHIEVEMENT_SILENT);
}

bool on(const ZcfgOption *o) {
    return o && zcfg_get_bool(o);
}

/* The file of an achievement's badge, fetched into the badges folder if it is not there yet; "" for
 * a run without one. */
/* A badge name from the server becomes a file name, so only plain letters, digits, '_' and '-' pass. */
bool safe_badge_name(const std::string &name) {
    if (name.empty() || name.size() > 64)
        return false;
    for (const char c : name)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-')
            return false;
    return true;
}

void ensure_badges_indexed(AchievementsRun *a) {
    if (a->badges_dir_ready || a->list_path.empty())
        return;
    a->badges_folder = a->list_path.substr(0, a->list_path.find_last_of("/\\") + 1) + "badges/";
    SDL_CreateDirectory(a->badges_folder.c_str());
    std::error_code ec;
    for (std::filesystem::directory_iterator it(a->badges_folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entry_ec;
        if (it->is_regular_file(entry_ec))
            a->known_badges.insert(it->path().filename().string());
    }
    a->badges_dir_ready = true;
}

void badge_downloaded(int result, const char *path, void *user) {
    if (result != 0 || !path || !*path || !g_run || reinterpret_cast<uintptr_t>(user) != g_run->generation)
        return;
    const char *slash = std::strrchr(path, '/');
    const char *bslash = std::strrchr(path, '\\');
    const char *sep = slash && bslash ? std::max(slash, bslash) : (slash ? slash : bslash);
    const char *name = sep ? sep + 1 : path;
    if (*name)
        g_run->known_badges.insert(name);
}

std::string badge_file(const std::string &name, bool unlocked, const char *url) {
    if (!g_run || g_run->list_path.empty() || name.empty() || !safe_badge_name(name))
        return "";
    ensure_badges_indexed(g_run);
    const std::string filename = name + (unlocked ? ".png" : "_lock.png");
    const std::string file = g_run->badges_folder + filename;
    if (url && *url && g_run->known_badges.find(filename) == g_run->known_badges.end()) {
        g_run->m->zach_download(g_run->client, url, file.c_str(), &badge_downloaded,
                                reinterpret_cast<void *>(g_run->generation));
    }
    return file;
}

void save_list_worker(AchievementsRun *a) {
    for (;;) {
        std::string data;
        {
            std::unique_lock<std::mutex> lock(a->save_mutex);
            a->save_cv.wait(lock, [a] { return a->save_stop || a->pending_list_dirty; });
            if (!a->pending_list_dirty)
                return;
            data.swap(a->pending_list_data);
            a->pending_list_dirty = false;
        }
        SDL_SaveFile(a->list_path.c_str(), data.data(), data.size());
    }
}

/* The list of the launcher's and the menu's Achievements screen, which shows without the network, in
 * the launcher's format (zach.h). The unlocked ones carry when they were, which only a run knows. */
void write_list(void) {
    if (!g_run || !g_run->loaded || g_run->list_path.empty())
        return;
    rc_client_achievement_list_t *list = g_run->m->rc_client_create_achievement_list(
        g_run->client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);
    if (!list)
        return;
    const auto field = [](const char *text) {
        std::string s = text ? text : "";
        for (char &c : s)
            if (c == '\t' || c == '\n' || c == '\r')
                c = ' ';
        return s;
    };
    std::string out;
    for (const bool unlocked : {false, true})
        for (uint32_t b = 0; b < list->num_buckets; b++)
            for (uint32_t i = 0; i < list->buckets[b].num_achievements; i++) {
                const rc_client_achievement_t *a = list->buckets[b].achievements[i];
                if (a->id == kUnknownProgramNote || (a->unlocked != 0) != unlocked)
                    continue;
                out += std::to_string(a->id) + '\t' + (unlocked ? "1" : "0") + '\t' + std::to_string(a->points) +
                       '\t' + std::to_string(a->rarity) + '\t' +
                       std::to_string(static_cast<long long>(unlocked ? a->unlock_time : 0)) + '\t' +
                       field(a->badge_name) + '\t' + field(a->title) + '\t' + field(a->description) + '\n';
                badge_file(field(a->badge_name), unlocked, unlocked ? a->badge_url : a->badge_locked_url);
            }
    g_run->m->rc_client_destroy_achievement_list(list);
    {
        std::lock_guard<std::mutex> lock(g_run->save_mutex);
        g_run->pending_list_data = std::move(out);
        g_run->pending_list_dirty = true;
        if (!g_run->save_thread.joinable())
            g_run->save_thread = std::thread(save_list_worker, g_run);
    }
    g_run->save_cv.notify_one();
}

void RC_CCONV event(const rc_client_event_t *e, rc_client_t *) {
    if (!g_run)
        return;
    const AchievementOptions &o = *g_run->options;
    switch (e->type) {
    case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
        if (e->achievement && e->achievement->id == kUnknownProgramNote)
            break;
        if (on(o.popups) && e->achievement && !g_run->offline) /* no popup while the server cannot be reached */
            g_run->held.push_back({e->achievement->id,
                                   ui_format("achievements.unlocked", {e->achievement->title ? e->achievement->title : "",
                                                                       std::to_string(e->achievement->points)}),
                                   e->achievement->description ? e->achievement->description : "",
                                   badge_file(e->achievement->badge_name, true, e->achievement->badge_url)});
        zlog_write(g_run->log, ZLOG_INFO, "unlocked %u", e->achievement ? e->achievement->id : 0u);
        write_list();
        break;
    case RC_CLIENT_EVENT_GAME_COMPLETED:
        if (on(o.popups) && !g_run->offline)
            g_run->held.push_back({0, ui_text("settings.group.achievements"), ui_text("achievements.mastered"), ""});
        break;
    case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_SHOW:
        if (e->achievement)
            g_run->challenges.emplace_back(e->achievement->id,
                                           badge_file(e->achievement->badge_name, true, e->achievement->badge_url));
        break;
    case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_HIDE:
        if (e->achievement)
            for (size_t i = g_run->challenges.size(); i-- > 0;)
                if (g_run->challenges[i].first == e->achievement->id)
                    g_run->challenges.erase(g_run->challenges.begin() + static_cast<ptrdiff_t>(i));
        break;
    case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW:
    case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_UPDATE:
        if (e->achievement)
            g_run->progress = {{},
                               true,
                               e->achievement->title ? e->achievement->title : "",
                               e->achievement->measured_progress,
                               badge_file(e->achievement->badge_name, true, e->achievement->badge_url)};
        break;
    case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_HIDE: g_run->progress = {}; break;
    case RC_CLIENT_EVENT_DISCONNECTED:
        /* Shown once at the start instead: nothing is shown in play while the server cannot be reached. */
        g_run->offline = true;
        break;
    case RC_CLIENT_EVENT_RECONNECTED:
        g_run->offline = false;
        break;
    case RC_CLIENT_EVENT_SERVER_ERROR:
        zlog_write(g_run->log, ZLOG_WARN, "the server refused %s: %s",
                   e->server_error && e->server_error->api ? e->server_error->api : "a request",
                   e->server_error && e->server_error->error_message ? e->server_error->error_message : "");
        if (!e->server_error || e->server_error->related_id == 0) {
            g_run->held.clear();
        } else if (!e->server_error->api || std::strcmp(e->server_error->api, "submit_lboard_entry") != 0) {
            const uint32_t refused = e->server_error->related_id;
            g_run->held.erase(std::remove_if(g_run->held.begin(), g_run->held.end(),
                                             [refused](const AchievementsRun::Held &h) { return h.id == refused; }),
                              g_run->held.end());
        }
        break;
    default: break;
    }
}

void RC_CCONV game_loaded(int result, const char *, rc_client_t *client, void *) {
    if (!g_run)
        return;
    if (result != RC_OK) {
        zlog_write(g_run->log, ZLOG_WARN, "the set could not be loaded (%d)", result);
        tell(ui_text(result == RC_NO_GAME_LOADED || result == RC_NOT_FOUND ? "achievements.unknown_disc"
                     : result == RC_NO_RESPONSE                            ? "achievements.offline"
                                                                           : "achievements.failed"));
        return;
    }
    g_run->loaded = true;
    write_list();
    rc_client_user_game_summary_t summary = {};
    g_run->m->rc_client_get_user_game_summary(client, &summary);
    zlog_write(g_run->log, ZLOG_INFO, "%u of %u unlocked, %u the port cannot check",
               summary.num_unlocked_achievements, summary.num_core_achievements, summary.num_unsupported_achievements);
    tell(ui_format("achievements.loaded", {std::to_string(summary.num_unlocked_achievements),
                                           std::to_string(summary.num_core_achievements)}));
}

void RC_CCONV signed_in(int result, const char *, rc_client_t *client, void *) {
    if (!g_run)
        return;
    if (result != RC_OK) {
        zlog_write(g_run->log, ZLOG_WARN, "the sign-in failed (%d)", result);
        tell(ui_text(result == RC_NO_RESPONSE                                          ? "achievements.offline"
                     : result == RC_INVALID_CREDENTIALS || result == RC_EXPIRED_TOKEN ? "achievements.sign_in_again"
                                                                                      : "achievements.failed"));
        return;
    }
    g_run->m->rc_client_begin_load_game(client, g_run->hash.c_str(), &game_loaded, nullptr);
}

} // namespace

std::string achievements_disc_hash(const ZGameAchievements *game, const std::string &variant,
                                   const std::string &program, int disc) {
    if (!game || !game->discs)
        return "";
    if (!variant.empty())
        for (int i = 0; i < game->disc_count; i++)
            if (variant == game->discs[i].variant && disc == game->discs[i].disc)
                return game->discs[i].hash;
    if (!program.empty())
        for (int i = 0; i < game->disc_count; i++)
            if (program == game->discs[i].variant && disc == game->discs[i].disc)
                return game->discs[i].hash;
    return "";
}

AchievementsRun *achievements_start(const AchievementsStart &start) {
    if (!start.options || !on(start.options->enabled) || !start.game || !start.game->achievements || g_run)
        return nullptr;
    AchievementsRun *a = new AchievementsRun;
    a->generation = g_next_generation++;
    if (a->generation == 0)
        a->generation = g_next_generation++;
    a->options = start.options;
    a->game = start.game->achievements;
    a->log = start.log;
    a->dump_path = start.dump_path;
    char data[1024] = "";
    if (zp_path(ZP_PATH_USER_DATA, data, sizeof(data)) == Z_OK)
        a->data_folder = data;
    /* The list of the achievements for the launcher is written from the run (write_list). The set as
     * the server sent it is written only when a developer asks for it (--achievements-dump). */
    if (!a->data_folder.empty())
        a->list_path = a->data_folder + "achievements/" + start.game->id + ".list";
    g_run = a;
    a->hash = achievements_disc_hash(a->game, start.variant, start.program, start.disc);
    if (a->hash.empty()) {
        const std::string label = !start.variant.empty() ? start.variant : start.program;
        zlog_write(a->log, ZLOG_INFO, "the data \"%s\" are of a disc without a set", label.c_str());
        tell(ui_text("achievements.unknown_disc"));
        return a;
    }
    a->m = achievements_module(a->log);
    if (!a->m) {
        tell(ui_text("achievements.failed"));
        return a;
    }
    char user[128] = "", token[256] = "";
    if (a->m->zach_token_load(a->data_folder.c_str(), user, sizeof(user), token, sizeof(token)) != 0) {
        tell(ui_text("achievements.signed_out"));
        return a;
    }
    const std::string product = std::string("ProjectZohar/") + ZOHAR_VERSION;
    ZachSetup setup = {};
    setup.product = product.c_str();
    setup.data_folder = a->data_folder.c_str();
    setup.read_memory = &read_memory;
    setup.log = &log_line;
    setup.dump_path = a->dump_path.empty() ? nullptr : a->dump_path.c_str();
    a->client = a->m->zach_client_create(&setup);
    if (!a->client) {
        tell(ui_text("achievements.offline"));
        wipe_secret(token, sizeof(token));
        return a;
    }
    a->m->rc_client_set_event_handler(a->client, &event);
    a->m->rc_client_begin_login_with_token(a->client, user, token, &signed_in, nullptr);
    wipe_secret(token, sizeof(token));
    return a;
}

void achievements_stop(AchievementsRun *a) {
    if (!a)
        return;
    a->generation = 0;
    if (a->client) {
        if (a->loaded)
            a->m->rc_client_unload_game(a->client);
        a->m->zach_client_destroy(a->client);
    }
    if (a->save_thread.joinable()) {
        {
            std::lock_guard<std::mutex> lock(a->save_mutex);
            a->save_stop = true;
        }
        a->save_cv.notify_one();
        a->save_thread.join();
    }
    if (g_run == a)
        g_run = nullptr;
    delete a;
}

void achievements_turn(AchievementsRun *a, uint64_t logic_frames) {
    if (!a || !a->client)
        return;
    a->m->zach_pump(a->client);
    if (a->game->screen_frames)
        logic_frames += a->game->screen_frames();
    /* The set counts logic frames as the original counted its frames: one check for each turn that
     * ran some, whatever the picture rate. */
    if (logic_frames != a->frames && a->loaded) {
        const bool at_title = a->game->at_title && a->game->at_title();
        if (at_title && !a->at_title)
            a->m->rc_client_reset(a->client);
        a->at_title = at_title;
        if (a->game->new_frame)
            a->game->new_frame();
        a->m->rc_client_do_frame(a->client);
    } else
        a->m->rc_client_idle(a->client);
    a->frames = logic_frames;
    /* The events above have told whether the last unlock reached the server. */
    if (!a->held.empty() && !a->m->zach_calls_pending(a->client)) {
        if (!a->offline)
            for (const auto &popup : a->held)
                show(popup.title, popup.text, ACHIEVEMENT_SOUND_UNLOCK, popup.icon);
        a->held.clear();
    }
}

AchievementIndicators achievements_indicators(const AchievementsRun *a) {
    AchievementIndicators out;
    if (!a)
        return out;
    if (on(a->options->progress))
        out = a->progress;
    if (on(a->options->indicators))
        for (const auto &challenge : a->challenges)
            out.challenges.push_back(challenge.second);
    return out;
}

std::vector<AchievementPopup> achievements_take_popups(AchievementsRun *a) {
    std::vector<AchievementPopup> out;
    if (a)
        out.swap(a->popups);
    return out;
}
