/* The launcher's update check without the network (update_core.h): the versions, and the newest release
 * as the redirect of GitHub's latest release names it. */
#include "update_core.h"

#include "ztest.h"

#include <string>

int main() {
    /* Versions. */
    int v[3];
    ZTEST_CHECK(update_parse_version("0.2.1", v) && v[0] == 0 && v[1] == 2 && v[2] == 1);
    ZTEST_CHECK(update_parse_version("v1.10.3", v) && v[1] == 10);
    ZTEST_CHECK(!update_parse_version("0.2", v));
    ZTEST_CHECK(!update_parse_version("0.2.1-beta", v));
    ZTEST_CHECK(!update_parse_version("0.2.1 ", v));
    ZTEST_CHECK(!update_parse_version("", v));
    ZTEST_CHECK(!update_parse_version("99999999.0.0", v));
    ZTEST_CHECK(update_compare_versions("0.2.1", "0.2.0") > 0);
    ZTEST_CHECK(update_compare_versions("0.10.0", "0.9.9") > 0);
    ZTEST_CHECK(update_compare_versions("v0.2.1", "0.2.1") == 0);
    ZTEST_CHECK(update_compare_versions("1.0.0", "1.0.1") < 0);
    ZTEST_CHECK(update_compare_versions("test", "0.0.1") < 0);
    ZTEST_CHECK(update_compare_versions("0.0.1", "test") > 0);

    /* Where GitHub's latest release redirects to. */
    std::string version, page;
    ZTEST_CHECK(update_read_location(UPDATE_TAG_PREFIX "0.2.1", &version, &page));
    ZTEST_CHECK_STR(version.c_str(), "0.2.1");
    ZTEST_CHECK_STR(page.c_str(), "https://github.com/" UPDATE_REPOSITORY "/releases/tag/0.2.1");
    ZTEST_CHECK(update_read_location(UPDATE_TAG_PREFIX "v0.3.0?x=1", &version, &page));
    ZTEST_CHECK_STR(version.c_str(), "0.3.0");
    ZTEST_CHECK_STR(page.c_str(), UPDATE_TAG_PREFIX "v0.3.0");
    ZTEST_CHECK(update_read_location(UPDATE_TAG_PREFIX "1.2.3/", &version, &page) && version == "1.2.3");
    /* No release at all: GitHub shows the list of releases. */
    ZTEST_CHECK(!update_read_location("https://github.com/" UPDATE_REPOSITORY "/releases", &version, &page));
    /* A tag that is no version, another repository, another host, or plain HTTP. */
    ZTEST_CHECK(!update_read_location(UPDATE_TAG_PREFIX "nightly", &version, &page));
    ZTEST_CHECK(!update_read_location(UPDATE_TAG_PREFIX, &version, &page));
    ZTEST_CHECK(!update_read_location("https://github.com/someone/project-zohar/releases/tag/9.9.9", &version, &page));
    ZTEST_CHECK(
        !update_read_location("https://example.com/OpokXeno/project-zohar/releases/tag/9.9.9", &version, &page));
    ZTEST_CHECK(!update_read_location("http://github.com/" UPDATE_REPOSITORY "/releases/tag/9.9.9", &version, &page));
    ZTEST_CHECK(!update_read_location("", &version, &page));

    /* The Android version's own releases. */
    int a[4];
    ZTEST_CHECK(update_parse_android_version("0.4.2-android7", a) && a[0] == 0 && a[1] == 4 && a[2] == 2 && a[3] == 7);
    ZTEST_CHECK(!update_parse_android_version("0.4.2", a));
    ZTEST_CHECK(!update_parse_android_version("0.4.2-android", a));
    ZTEST_CHECK(!update_parse_android_version("0.4.2-android7b", a));
    ZTEST_CHECK(!update_parse_android_version("0.4.2-android7777777", a));
    ZTEST_CHECK(update_compare_android_versions("0.4.2-android10", "0.4.2-android9") > 0);
    ZTEST_CHECK(update_compare_android_versions("0.5.0-android1", "0.4.2-android9") > 0);
    ZTEST_CHECK(update_compare_android_versions("0.4.2-android7", "0.4.2-android7") == 0);
    ZTEST_CHECK(update_compare_android_versions("0.4.2-android7", "") > 0);
    /* The API's answer: the newest version wins whatever the order, other tags do not count, and the notes of a
     * release cannot pass for a field. */
    ZTEST_CHECK(update_read_android_releases(
        "[{\"id\":1,\"tag_name\":\"0.4.2-android7\",\"body\":\"\\\"tag_name\\\":\\\"9.9.9-android9\\\"\"},"
        "{\"tag_name\" : \"0.4.2-android10\"},{\"tag_name\":\"nightly\"},{\"tag_name\":null}]",
        &version, &page));
    ZTEST_CHECK_STR(version.c_str(), "0.4.2-android10");
    ZTEST_CHECK_STR(page.c_str(), "https://github.com/" UPDATE_ANDROID_REPOSITORY "/releases/tag/0.4.2-android10");
    ZTEST_CHECK(!update_read_android_releases("[]", &version, &page));
    ZTEST_CHECK(!update_read_android_releases("{\"message\":\"rate limit\"}", &version, &page));
    ZTEST_CHECK(!update_read_android_releases("[{\"tag_name\":\"0.4.2-andr", &version, &page));

    ZTEST_END();
}
