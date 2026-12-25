/* The achievements module as the program sees it: loaded from the program's folder when the player
 * signs in or plays with achievements on, and its functions found by name. The program itself never
 * links it, so a program with achievements off holds none of RetroAchievements' code (zach.h). The
 * launcher's opt-in update check (update.h) has its own one request and never loads the module.
 *
 * Main thread only. */
#ifndef ZOHAR_APP_ACHIEVEMENTS_MODULE_H
#define ZOHAR_APP_ACHIEVEMENTS_MODULE_H

#include "zach.h"

#include <rc_client.h>

#include <string>

/* The functions the program uses, with the types their headers declare. */
#define ACHIEVEMENTS_MODULE_FUNCTIONS(X)                                                                               \
    X(zach_interface_version)                                                                                          \
    X(zach_client_create)                                                                                              \
    X(zach_client_destroy)                                                                                             \
    X(zach_pump)                                                                                                       \
    X(zach_busy)                                                                                                       \
    X(zach_calls_pending)                                                                                                       \
    X(zach_token_store)                                                                                                \
    X(zach_token_load)                                                                                                 \
    X(zach_token_erase)                                                                                                \
    X(zach_download)                                                                                                   \
    X(zach_fetch_list)                                                        \
    X(rc_client_begin_login_with_password)                                                                             \
    X(rc_client_begin_login_with_token)                                                                                \
    X(rc_client_get_user_info)                                                                                         \
    X(rc_client_logout)                                                                                                \
    X(rc_client_begin_load_game)                                                                                       \
    X(rc_client_is_game_loaded)                                                                                        \
    X(rc_client_unload_game)                                                                                           \
    X(rc_client_get_game_info)                                                                                         \
    X(rc_client_get_user_game_summary)                                                                                 \
    X(rc_client_create_achievement_list)                                                                               \
    X(rc_client_destroy_achievement_list)                                                                              \
    X(rc_client_get_rich_presence_message)                                                                             \
    X(rc_client_set_event_handler)                                                                                     \
    X(rc_client_do_frame)                                                                                              \
    X(rc_client_reset)                                                                                                  \
    X(rc_client_idle)                                                                                                  \
    X(rc_client_abort_async)

struct AchievementsModule {
#define ACHIEVEMENTS_MODULE_FIELD(name) decltype(&::name) name = nullptr;
    ACHIEVEMENTS_MODULE_FUNCTIONS(ACHIEVEMENTS_MODULE_FIELD)
#undef ACHIEVEMENTS_MODULE_FIELD
};

/* The module, loaded at the first call. Null when it is missing from the program's folder, is of
 * another version, or lacks a function; the reason goes to the log. It stays loaded until the
 * program ends. */
const AchievementsModule *achievements_module(int log);

/* The program's name and version for ZachSetup.product: "ProjectZohar/0.4.2". The Android version, which others
 * make, says its own ("Zohardroid/0.4.2-android7"). */
std::string achievements_product(void);

#endif
