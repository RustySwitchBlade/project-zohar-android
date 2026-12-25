#include "update_core.h"

#include <cctype>
#include <cstring>

bool update_parse_version(const std::string &text, int out[3]) {
    size_t at = (!text.empty() && (text[0] == 'v' || text[0] == 'V')) ? 1 : 0;
    for (int part = 0; part < 3; part++) {
        if (at >= text.size() || !std::isdigit(static_cast<unsigned char>(text[at])))
            return false;
        long value = 0;
        while (at < text.size() && std::isdigit(static_cast<unsigned char>(text[at]))) {
            value = value * 10 + (text[at] - '0');
            if (value > 1000000)
                return false;
            at++;
        }
        out[part] = static_cast<int>(value);
        if (part < 2) {
            if (at >= text.size() || text[at] != '.')
                return false;
            at++;
        }
    }
    return at == text.size();
}

int update_compare_versions(const std::string &a, const std::string &b) {
    int va[3], vb[3];
    const bool ga = update_parse_version(a, va), gb = update_parse_version(b, vb);
    if (!ga || !gb)
        return ga ? 1 : gb ? -1 : 0;
    for (int i = 0; i < 3; i++)
        if (va[i] != vb[i])
            return va[i] < vb[i] ? -1 : 1;
    return 0;
}

bool update_read_location(const std::string &location, std::string *version, std::string *page) {
    static const char kPrefix[] = UPDATE_TAG_PREFIX;
    const size_t prefix = std::strlen(kPrefix);
    if (location.compare(0, prefix, kPrefix) != 0)
        return false;
    std::string tag = location.substr(prefix);
    const size_t end = tag.find_first_of("/?#");
    if (end != std::string::npos)
        tag.resize(end);
    int parts[3];
    if (!update_parse_version(tag, parts))
        return false;
    *version = std::to_string(parts[0]) + "." + std::to_string(parts[1]) + "." + std::to_string(parts[2]);
    *page = std::string(kPrefix) + tag;
    return true;
}

bool update_parse_android_version(const std::string &text, int out[4]) {
    static const char kMark[] = "-android";
    const size_t mark = text.find(kMark);
    if (mark == std::string::npos || !update_parse_version(text.substr(0, mark), out))
        return false;
    const std::string number = text.substr(mark + std::strlen(kMark));
    if (number.empty() || number.size() > 6)
        return false;
    out[3] = 0;
    for (char c : number) {
        if (!std::isdigit(static_cast<unsigned char>(c)))
            return false;
        out[3] = out[3] * 10 + (c - '0');
    }
    return true;
}

int update_compare_android_versions(const std::string &a, const std::string &b) {
    int va[4], vb[4];
    const bool ga = update_parse_android_version(a, va), gb = update_parse_android_version(b, vb);
    if (!ga || !gb)
        return ga ? 1 : gb ? -1 : 0;
    for (int i = 0; i < 4; i++)
        if (va[i] != vb[i])
            return va[i] < vb[i] ? -1 : 1;
    return 0;
}

bool update_read_android_releases(const std::string &json, std::string *version, std::string *page) {
    /* A quote inside a text of the answer has a backslash before it, so this finds the names of the fields only. */
    static const char kField[] = "\"tag_name\"";
    std::string newest;
    for (size_t at = json.find(kField); at != std::string::npos; at = json.find(kField, at)) {
        at = json.find_first_not_of(" \t\r\n:", at + std::strlen(kField));
        if (at == std::string::npos || json[at] != '"')
            continue;
        const size_t end = json.find('"', at + 1);
        if (end == std::string::npos)
            break;
        const std::string tag = json.substr(at + 1, end - at - 1);
        if (update_compare_android_versions(tag, newest) > 0)
            newest = tag;
        at = end;
    }
    if (newest.empty())
        return false;
    *version = newest;
    *page = UPDATE_ANDROID_TAG_PREFIX + newest;
    return true;
}
