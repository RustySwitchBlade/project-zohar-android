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
