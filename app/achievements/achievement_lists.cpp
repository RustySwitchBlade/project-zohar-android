#include "achievement_lists.h"

#include "achievement_account.h"
#include "achievements_module.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"

#include <SDL3/SDL.h>

#include <string>

namespace {

/* The disc hash each episode's set is asked by (its first disc's), the same for
 * the player whichever disc they play from. */
const struct {
    const char *game, *hash;
} kSets[] = {
    {"x1", "ec63a5dd23ee76bc5e270d5af5840a2b"},
    {"x2", "1ed66275ae625a901408161803875a19"},
    {"x3", "717edfb946efc9b078216d0aa8fdf04d"},
};

const AchievementsModule *g_module = nullptr;
rc_client_t *g_client = nullptr;
int g_left = 0, g_log = 0;
bool g_written = false;

void log_line(int level, const char *text) {
    zlog_write(g_log, level == 2 ? ZLOG_ERROR : level == 1 ? ZLOG_WARN : ZLOG_INFO, "%s", text);
}

void fetched(int result, const char *, void *) {
    if (result != 1) /* 1: the list is there and its pictures follow */
        g_left--;
    if (result >= 0)
        g_written = true;
}

} // namespace

bool achievement_lists_fetch(int log) {
    if (g_client)
        return true;
    g_log = log;
    g_module = achievements_module(log);
    char data[1024] = "", user[128] = "", token[256] = "";
    if (!g_module || zp_path(ZP_PATH_USER_DATA, data, sizeof(data)) != Z_OK ||
        g_module->zach_token_load(data, user, sizeof(user), token, sizeof(token)) != 0)
        return false;
    const std::string product = std::string("ProjectZohar/") + ZOHAR_VERSION;
    ZachSetup setup = {};
    setup.product = product.c_str();
    setup.data_folder = data;
    setup.log = &log_line;
    g_client = g_module->zach_client_create(&setup);
    if (g_client) {
        const std::string folder = std::string(data) + "achievements/";
        SDL_CreateDirectory((folder + "badges/").c_str());
        for (const auto &set : kSets) {
            g_left++;
            g_module->zach_fetch_list(g_client, user, token, set.hash, (folder + set.game + ".list").c_str(), &fetched,
                                      nullptr);
        }
    }
    wipe_secret(token, sizeof(token));
    return g_client != nullptr;
}

bool achievement_lists_busy(void) {
    return g_client != nullptr;
}

bool achievement_lists_turn(void) {
    if (!g_client)
        return false;
    g_module->zach_pump(g_client);
    const bool written = g_written;
    g_written = false;
    if (g_left <= 0)
        achievement_lists_cancel();
    return written;
}

void achievement_lists_cancel(void) {
    if (g_client)
        g_module->zach_client_destroy(g_client);
    g_client = nullptr;
    g_left = 0;
}
