/* The achievements module: the one part of the program that talks to RetroAchievements.
 *
 * It is a shared library of its own (zohar_achievements), loaded by the program only while the
 * player has achievements on (achievements.h). It holds RetroAchievements' rcheevos library, whose
 * rc_client functions it exports unchanged, and adds what rcheevos leaves to its host: the HTTPS
 * requests, done on a thread of the module, and the store of the sign-in token.
 *
 * Every function here is called on the program's main thread, as are the callbacks of rc_client:
 * the answers of the server wait in the module until zach_pump hands them over. */
#ifndef ZOHAR_APP_ACHIEVEMENTS_ZACH_H
#define ZOHAR_APP_ACHIEVEMENTS_ZACH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(ZACH_BUILD) && defined(_WIN32)
#define ZACH_API __declspec(dllexport)
#elif defined(ZACH_BUILD)
#define ZACH_API __attribute__((visibility("default")))
#else
#define ZACH_API
#endif

/* The version of this interface. The program refuses a module of another version. */
#define ZACH_INTERFACE_VERSION 3

typedef struct rc_client_t rc_client_t;

/* Reads size bytes at an address of the original console's memory, returns how many it read: 0 for
 * an address the game does not map, which disables what reads it. */
typedef uint32_t (*ZachReadMemory)(uint32_t address, uint8_t *buffer, uint32_t size);
/* A line for the program's log. level: 0 information, 1 warning, 2 error. Never holds a password or
 * a token. */
typedef void (*ZachLog)(int level, const char *text);

typedef struct ZachSetup {
    /* "ProjectZohar/0.1.3": the first part of the User-Agent, which RetroAchievements asks to be clear
     * and unique. The module adds the system and rcheevos' version. */
    const char *product;
    /* The program's data folder, with a separator at its end: where the token is kept on a system
     * without a vault of its own. */
    const char *data_folder;
    ZachReadMemory read_memory;
    ZachLog log;
    /* For developers: the answers of the server that hold a game's achievement set are also written
     * to this file, for working out the addresses its conditions read. Null for none. */
    const char *dump_path;
} ZachSetup;

ZACH_API int zach_interface_version(void);
/* The client, set up to send its requests through the module. Null when the module cannot reach
 * the network library of the system. One at a time. */
ZACH_API rc_client_t *zach_client_create(const ZachSetup *setup);
/* Destroys the client. Answers still on their way are dropped. */
ZACH_API void zach_client_destroy(rc_client_t *client);
/* Hands the answers that came in since the last call to rc_client. Main thread, every turn. */
ZACH_API void zach_pump(rc_client_t *client);
/* Whether requests are on their way. */
ZACH_API int zach_busy(rc_client_t *client);
/* Whether calls to the server still wait for their answer, pictures aside. */
ZACH_API int zach_calls_pending(rc_client_t *client);

/* The sign-in token, in the system's vault (Windows' Credential Manager) or, where there is none,
 * in a file only the user can read. store returns 0 on success. load fills user and token and
 * returns 0, or returns -1 when none is kept. */
ZACH_API int zach_token_store(const char *data_folder, const char *user, const char *token);
ZACH_API int zach_token_load(const char *data_folder, char *user, size_t user_size, char *token, size_t token_size);
ZACH_API void zach_token_erase(const char *data_folder);

/* Downloads a file (an achievement's picture) to a path, in the background. done is called from
 * zach_pump with 0 on success. */
typedef void (*ZachDownloadDone)(int result, const char *path, void *user);
ZACH_API void zach_download(rc_client_t *client, const char *url, const char *path, ZachDownloadDone done, void *user);

/* Fetches the achievements of the game a disc hash names, and which of them the user has unlocked,
 * without starting a play session, and writes them to a path, one line each: "id, unlocked, points,
 * rarity, unlock time, badge, title, description" between tabs. The server tells no unlock times
 * without a session, so those a run of the game left in the file are kept. The badges missing from
 * the folder "badges" beside it are then fetched: <badge>.png, and <badge>_lock.png for a locked one.
 * done is called from zach_pump with 1 when the list is written and pictures follow, and last with 0
 * on success or -1. */
ZACH_API void zach_fetch_list(rc_client_t *client, const char *user, const char *token, const char *hash,
                              const char *path, ZachDownloadDone done, void *done_user);

#ifdef __cplusplus
}
#endif

#endif
