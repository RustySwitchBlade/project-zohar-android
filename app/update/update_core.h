/* The parts of the launcher's update check (update.h) that need no network: the versions, and the
 * newest release as GitHub's address of the latest release names it. Plain functions, for the tests.
 *
 * The check only tells of a new release and opens its page. It downloads and changes nothing. */
#ifndef ZOHAR_APP_UPDATE_CORE_H
#define ZOHAR_APP_UPDATE_CORE_H

#include <string>

/* The repository whose releases the check follows. */
#define UPDATE_REPOSITORY "OpokXeno/project-zohar"
/* The address that GitHub redirects to the page of the newest release, drafts and pre-releases left
 * out. Asking it needs no API, so the API's limit of requests per address does not apply. */
#define UPDATE_LATEST_URL "https://github.com/" UPDATE_REPOSITORY "/releases/latest"
/* Where that redirect leads: the page of a release, by its tag. */
#define UPDATE_TAG_PREFIX "https://github.com/" UPDATE_REPOSITORY "/releases/tag/"

/* A version "X.Y.Z", with an optional "v" before it. False for anything else. */
bool update_parse_version(const std::string &text, int out[3]);
/* Less than 0, 0 or more than 0 as a is older than, the same as or newer than b. A text that is no
 * version counts as older than every version. */
int update_compare_versions(const std::string &a, const std::string &b);

/* Reads the address that UPDATE_LATEST_URL redirects to: the page of a release of the repository whose
 * tag is a version. Gives the version ("0.2.2" for the tag "v0.2.2") and the page's address. False for
 * any other address, such as the list of releases that GitHub shows when there is no release. */
bool update_read_location(const std::string &location, std::string *version, std::string *page);

/* The same for the Android version, which has releases of its own. Some of them are marked as pre-releases, which the
 * address of the latest release leaves out: so the check reads the list of the newest ones from GitHub's API. */
#define UPDATE_ANDROID_REPOSITORY "RustySwitchBlade/zohardroid"
#define UPDATE_ANDROID_URL "https://api.github.com/repos/" UPDATE_ANDROID_REPOSITORY "/releases?per_page=10"
#define UPDATE_ANDROID_TAG_PREFIX "https://github.com/" UPDATE_ANDROID_REPOSITORY "/releases/tag/"

/* A version "X.Y.Z-androidN". False for anything else. */
bool update_parse_android_version(const std::string &text, int out[4]);
int update_compare_android_versions(const std::string &a, const std::string &b);
/* Finds the newest version among the releases of the API's answer. False when it names none. */
bool update_read_android_releases(const std::string &json, std::string *version, std::string *page);

#endif
