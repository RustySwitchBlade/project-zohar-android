/* The one request of the launcher's update check (update.h): a HEAD request over HTTPS whose redirect
 * is read, not followed. It sends nothing of the user's: no cookie, no identifier, only the program's
 * name and version in the User-Agent.
 *
 * Windows sends it through WinHTTP. Linux, the Steam Deck and macOS load the system's libcurl; without it
 * the check says so and the launcher goes on. A request in flight ends at once when it is cancelled, so
 * that closing the launcher never waits for the network. */
#ifndef ZOHAR_APP_UPDATE_HTTP_H
#define ZOHAR_APP_UPDATE_HTTP_H

#include <string>

/* Ends the requests that use it, from any thread. */
struct UpdateHttpCancel;
UpdateHttpCancel *update_http_cancel_create();
/* Only once no request uses it any more. */
void update_http_cancel_destroy(UpdateHttpCancel *c);
void update_http_cancel(UpdateHttpCancel *c);
/* Before a new request: the cancel no longer applies. */
void update_http_cancel_reset(UpdateHttpCancel *c);

/* Loads and starts what the requests need: on Linux and macOS libcurl, whose start is not safe on a
 * thread of its own in older versions. Call it on the main thread before the first request. False, with
 * the reason in why, when no request can be sent; the next calls give the same answer. */
bool update_http_prepare(std::string *why);

/* Asks url (https:// only) with HEAD and gives the address its redirect leads to in location. Returns
 * the HTTP status (302 for a redirect), or 0 when no answer came or the request was cancelled, with the
 * reason in why. */
int update_http_redirect(const std::string &url, const std::string &user_agent, UpdateHttpCancel *cancel,
                         std::string *location, std::string *why);

#endif
