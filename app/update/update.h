/* The launcher's update check: asks GitHub where the newest release of the program is, and tells the
 * user when it is newer than this one, with a button that opens its page. It downloads and installs
 * nothing, on every system the same.
 *
 * The launcher looks at its start when the setting launcher.check_updates is on (on by default), and
 * otherwise only when the user presses Check for updates on the Settings screen. The one
 * request is a HEAD of GitHub's address of the latest release (update_core.h), through update_http.h.
 * Without a network, or without libcurl on Linux and macOS, the check says so when asked by hand and
 * nothing otherwise. It runs on a thread of its own; the launcher reads its state each frame. */
#ifndef ZOHAR_APP_UPDATE_H
#define ZOHAR_APP_UPDATE_H

#include <string>

enum UpdateStage {
    UPDATE_IDLE = 0,
    UPDATE_CHECKING,
    UPDATE_CURRENT, /* this version is the newest */
    UPDATE_FOUND,   /* version is newer: page is its release page */
    UPDATE_FAILED   /* no answer, or one that names no release (why) */
};

struct UpdateSetup {
    std::string version;    /* this program's, ZOHAR_VERSION */
    std::string user_agent; /* "ProjectZohar/0.2.1" */
    /* For tests (--update-source): a file whose first line is the address that GitHub's redirect would
     * give, read in place of asking GitHub. */
    std::string source;
    int log = 0;
};

struct UpdateState {
    int stage = UPDATE_IDLE;
    std::string version, page; /* of the newest release, when found */
    std::string why;
};

struct Updater;
Updater *update_create(const UpdateSetup &setup);
/* Cancels a check that runs and waits for its thread, which ends at once. */
void update_destroy(Updater *u);
/* Starts a check, unless one runs. May be called again after one ended. */
void update_check(Updater *u);
UpdateState update_state(Updater *u);
bool update_busy(Updater *u);

#endif
