#include "achievement_account.h"

#include "achievement_lists.h"

#include "achievements_module.h"
#include "ui_strings.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"

#include <rc_error.h>

#include <filesystem>
#include <string>

namespace {

struct Account {
    const AchievementsModule *module = nullptr;
    rc_client_t *client = nullptr;
    rc_client_async_handle_t *handle = nullptr;
    ZcfgOption *user_option = nullptr;
    int log = 0;
    int state = ACCOUNT_IDLE;
    int result = 0;
    bool answered = false;
    bool checking = false; /* a check of the kept token, not a sign-in */
    std::string message;
};

Account g_account;

std::string data_folder() {
    char data[1024] = "";
    return zp_path(ZP_PATH_USER_DATA, data, sizeof(data)) == Z_OK ? std::string(data) : std::string();
}

/* The game lists belong to the account that fetched them: a sign-in or sign-out clears them, so that the
 * Achievements screen never shows another account's unlocks while the new one's list is on its way. */
void clear_lists() {
    const std::string folder = data_folder() + "achievements/";
    std::error_code none;
    std::filesystem::path dir(std::u8string(folder.begin(), folder.end()));
    for (std::filesystem::directory_iterator at(dir, none), end; !none && at != end; at.increment(none)) {
        if (at->path().extension() == ".list")
            std::filesystem::remove(at->path(), none);
    }
}

void log_line(int level, const char *text) {
    zlog_write(g_account.log, level == 2 ? ZLOG_ERROR : level == 1 ? ZLOG_WARN : ZLOG_INFO, "%s", text);
}

void RC_CCONV signed_in(int result, const char *, rc_client_t *, void *) {
    g_account.result = result;
    g_account.answered = true;
}

void close_client() {
    if (g_account.client)
        g_account.module->zach_client_destroy(g_account.client);
    g_account.client = nullptr;
    g_account.handle = nullptr;
}

} // namespace

void account_sign_in(ZcfgOption *user_option, const std::string &user, const std::string &password, int log) {
    account_cancel();
    clear_lists();
    g_account.log = log;
    g_account.user_option = user_option;
    g_account.message.clear();
    g_account.answered = false;
    g_account.checking = false;
    g_account.module = achievements_module(log);
    if (!g_account.module) {
        g_account.state = ACCOUNT_FAILED;
        g_account.message = ui_text("launcher.achievements.no_module");
        return;
    }
    const std::string folder = data_folder();
    ZachSetup setup = {};
    const std::string product = std::string("ProjectZohar/") + ZOHAR_VERSION;
    setup.product = product.c_str();
    setup.data_folder = folder.c_str();
    setup.log = &log_line;
    g_account.client = g_account.module->zach_client_create(&setup);
    if (!g_account.client) {
        g_account.state = ACCOUNT_FAILED;
        g_account.message = ui_text("launcher.achievements.no_network");
        return;
    }
    g_account.state = ACCOUNT_WORKING;
    g_account.handle = g_account.module->rc_client_begin_login_with_password(g_account.client, user.c_str(),
                                                                             password.c_str(), &signed_in, nullptr);
}

void account_check(ZcfgOption *user_option, int log) {
    account_cancel();
    g_account.log = log;
    g_account.user_option = user_option;
    g_account.message.clear();
    g_account.answered = false;
    g_account.checking = true;
    g_account.module = achievements_module(log);
    if (!g_account.module)
        return;
    const std::string folder = data_folder();
    char user[128] = "", token[256] = "";
    if (g_account.module->zach_token_load(folder.c_str(), user, sizeof(user), token, sizeof(token)) != 0) {
        /* Never signed in, or signed out: nothing to ask again. */
        zlog_write(log, ZLOG_INFO, "no sign-in is kept");
        return;
    }
    ZachSetup setup = {};
    const std::string product = std::string("ProjectZohar/") + ZOHAR_VERSION;
    setup.product = product.c_str();
    setup.data_folder = folder.c_str();
    setup.log = &log_line;
    g_account.client = g_account.module->zach_client_create(&setup);
    if (g_account.client) {
        g_account.state = ACCOUNT_WORKING;
        g_account.handle =
            g_account.module->rc_client_begin_login_with_token(g_account.client, user, token, &signed_in, nullptr);
    }
    wipe_secret(token, sizeof(token));
}

int account_turn(void) {
    if (g_account.state != ACCOUNT_WORKING)
        return g_account.state;
    g_account.module->zach_pump(g_account.client);
    if (!g_account.answered)
        return g_account.state;
    const rc_client_user_t *user = g_account.module->rc_client_get_user_info(g_account.client);
    if (g_account.checking) {
        if (g_account.result == RC_OK && user) {
            const char *name = user->display_name ? user->display_name : user->username;
            if (g_account.user_option && name)
                zcfg_set_string(g_account.user_option, name);
            g_account.state = ACCOUNT_SIGNED_IN;
        } else if (g_account.result == RC_INVALID_CREDENTIALS || g_account.result == RC_EXPIRED_TOKEN) {
            zlog_write(g_account.log, ZLOG_INFO, "the server no longer takes the sign-in");
            g_account.module->zach_token_erase(data_folder().c_str());
            g_account.state = ACCOUNT_EXPIRED;
        } else {
            zlog_write(g_account.log, ZLOG_INFO, "the sign-in could not be checked (%d)", g_account.result);
            g_account.state = ACCOUNT_IDLE;
        }
        close_client();
        return g_account.state;
    }
    if (g_account.result == RC_OK && user && user->username && user->token) {
        const std::string folder = data_folder();
        if (g_account.module->zach_token_store(folder.c_str(), user->username, user->token) == 0) {
            if (g_account.user_option)
                zcfg_set_string(g_account.user_option, user->display_name ? user->display_name : user->username);
            zlog_write(g_account.log, ZLOG_INFO, "signed in");
            g_account.state = ACCOUNT_SIGNED_IN;
        } else {
            g_account.state = ACCOUNT_FAILED;
            g_account.message = ui_text("launcher.achievements.no_vault");
        }
    } else {
        g_account.state = ACCOUNT_FAILED;
        g_account.message = ui_text(g_account.result == RC_INVALID_CREDENTIALS || g_account.result == RC_EXPIRED_TOKEN
                                        ? "launcher.achievements.wrong_password"
                                    : g_account.result == RC_NO_RESPONSE ? "launcher.achievements.offline"
                                                                         : "launcher.achievements.refused");
        zlog_write(g_account.log, ZLOG_WARN, "the sign-in failed (%d)", g_account.result);
    }
    close_client();
    return g_account.state;
}

std::string account_message(void) {
    return g_account.message;
}

void account_cancel(void) {
    achievement_lists_cancel();
    if (g_account.state == ACCOUNT_WORKING && g_account.handle)
        g_account.module->rc_client_abort_async(g_account.client, g_account.handle);
    close_client();
    g_account.state = ACCOUNT_IDLE;
}

void account_sign_out(ZcfgOption *user_option, int log) {
    account_cancel();
    clear_lists();
    if (const AchievementsModule *m = achievements_module(log)) {
        const std::string folder = data_folder();
        m->zach_token_erase(folder.c_str());
    }
    if (user_option)
        zcfg_set_string(user_option, "");
    zlog_write(log, ZLOG_INFO, "signed out");
}
