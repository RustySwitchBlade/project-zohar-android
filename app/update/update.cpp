#include "update.h"

#include "update_core.h"
#include "update_http.h"

#include "zohar/zlog.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

struct Updater {
    UpdateSetup setup;
    std::thread thread;
    std::atomic<bool> running{false};
    std::mutex mutex;
    UpdateState state;
    UpdateHttpCancel *cancel = nullptr; /* ends the request in flight when the launcher closes */
    bool prepared = false;              /* update_http_prepare said yes */
    std::string unprepared;             /* or why not */
};

namespace {

/* The address the latest release redirects to: asked of GitHub, or read from the test's file. */
bool latest_location(Updater *u, std::string *location, std::string *why) {
    if (!u->setup.source.empty()) {
        const std::string &path = u->setup.source;
        std::ifstream in(std::filesystem::path(std::u8string(path.begin(), path.end())));
        if (!in || !std::getline(in, *location)) {
            *why = "the test source " + path + " cannot be read";
            return false;
        }
        while (!location->empty() && (location->back() == '\r' || location->back() == ' '))
            location->pop_back();
        return true;
    }
    if (!u->prepared) {
        *why = u->unprepared;
        return false;
    }
    const int status = update_http_redirect(UPDATE_LATEST_URL, u->setup.user_agent, u->cancel, location, why);
    if (status == 0)
        return false;
    if (status < 300 || status >= 400 || location->empty()) {
        *why = "GitHub answered " + std::to_string(status) + " without a redirect";
        return false;
    }
    return true;
}

void check(Updater *u) {
    std::string location, why, version, page;
    UpdateState result;
    if (!latest_location(u, &location, &why)) {
        result.stage = UPDATE_FAILED;
    } else if (!update_read_location(location, &version, &page)) {
        result.stage = UPDATE_FAILED;
        why = "the newest release is not named by a version (" + location + ")";
    } else {
        result.stage = update_compare_versions(version, u->setup.version) > 0 ? UPDATE_FOUND : UPDATE_CURRENT;
        result.version = version;
        result.page = page;
    }
    result.why = why;
    if (result.stage == UPDATE_FAILED)
        zlog_write(u->setup.log, ZLOG_INFO, "update check: %s", why.c_str());
    else if (result.stage == UPDATE_FOUND)
        zlog_write(u->setup.log, ZLOG_INFO, "update check: %s is out (%s)", version.c_str(), page.c_str());
    else
        zlog_write(u->setup.log, ZLOG_INFO, "update check: %s is the newest release", version.c_str());
    std::lock_guard<std::mutex> hold(u->mutex);
    u->state = result;
}

} // namespace

Updater *update_create(const UpdateSetup &setup) {
    Updater *u = new Updater;
    u->setup = setup;
    u->cancel = update_http_cancel_create();
    /* Here, on the main thread: older libcurl versions cannot be started on a thread of their own. */
    if (setup.source.empty())
        u->prepared = update_http_prepare(&u->unprepared);
    return u;
}

void update_destroy(Updater *u) {
    if (!u)
        return;
    update_http_cancel(u->cancel); /* a check in flight ends now, not at its time-out */
    if (u->thread.joinable())
        u->thread.join();
    update_http_cancel_destroy(u->cancel);
    delete u;
}

void update_check(Updater *u) {
    if (!u || u->running.load())
        return;
    if (u->thread.joinable())
        u->thread.join();
    update_http_cancel_reset(u->cancel);
    {
        std::lock_guard<std::mutex> hold(u->mutex);
        u->state = UpdateState();
        u->state.stage = UPDATE_CHECKING;
    }
    u->running.store(true);
    u->thread = std::thread([u]() {
        check(u);
        u->running.store(false);
    });
}

UpdateState update_state(Updater *u) {
    if (!u)
        return UpdateState();
    std::lock_guard<std::mutex> hold(u->mutex);
    return u->state;
}

bool update_busy(Updater *u) {
    return u && u->running.load();
}
