#include "x3_effect_twin.h"

#include "engine/zgc_font_twin.h"
#include "x3_xc.h"

#include <cctype>

namespace x3 {

namespace {

uint32_t get_u16(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8;
}

uint32_t get_u32(const uint8_t *p) {
    return get_u16(p) | get_u16(p + 2) << 16;
}

} // namespace

bool is_common_effect_package(const std::string &path) {
    std::string lower;
    lower.reserve(path.size());
    for (char ch : path)
        lower += ch == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    const size_t slash = lower.find_last_of('\\');
    if (slash == std::string::npos)
        return false;
    const std::string base = lower.substr(slash + 1);
    if (base != "default.esp" && base != "cfdef.esp")
        return false;
    /* Direct ("ef\esp\cfdef.esp") or under a language directory ("ef\esp\us\cfdef.esp", "ef\esp\jp\default.esp"). */
    const std::string dir = lower.substr(0, slash);
    auto ends_with = [](const std::string &s, const char *tail) {
        const std::string t(tail);
        return s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0;
    };
    if (dir == "esp" || ends_with(dir, "\\esp"))
        return true;
    const size_t parent = dir.find_last_of('\\');
    if (parent == std::string::npos)
        return false;
    const std::string grand = dir.substr(0, parent);
    return grand == "esp" || ends_with(grand, "\\esp");
}

bool is_nested_effect_package(const std::string &path) {
    size_t slash = path.find_last_of("\\/");
    std::string base = slash == std::string::npos ? path : path.substr(slash + 1);
    for (char &ch : base)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return base.size() >= 6 && base.compare(0, 2, "ef") == 0 && base.compare(base.size() - 4, 4, ".esp") == 0;
}

void nested_effect_parts(const uint8_t *data, size_t size, std::vector<std::pair<size_t, size_t>> &parts) {
    parts.clear();
    const size_t kChunkHeader = 0x40;
    size_t at = 0;
    while (size >= kChunkHeader && at <= size - kChunkHeader) {
        const uint32_t byte_size = get_u32(data + at);
        const uint32_t kind = get_u16(data + at + 8);
        if (kind == 0)
            break;
        if (kind == 1 || kind == 2) {
            at += kChunkHeader;
            continue;
        }
        if (kind == 5 || kind == 10) {
            const size_t inner = at + kChunkHeader;
            if (inner > size - kChunkHeader)
                break;
            const uint32_t inner_size = get_u32(data + inner);
            if (inner_size < kChunkHeader || inner_size > size - inner)
                break;
            parts.push_back({inner, inner_size});
            at = inner + inner_size;
            continue;
        }
        if (kind == 3 || kind == 4 || kind == 6 || kind == 7 || kind == 9) {
            if (byte_size < kChunkHeader || byte_size > size - at)
                break;
            at += byte_size;
            continue;
        }
        break;
    }
}

bool container_effect_sections(const uint8_t *data, size_t size, std::vector<uint8_t> &payload,
                               std::vector<std::pair<size_t, size_t>> &sections, std::string &error) {
    sections.clear();
    XcHeader header;
    if (!xc_unpack(data, size, payload, error, &header))
        return false;
    std::vector<XcSection> list;
    if (!xc_sections(header, payload.data(), payload.size(), list, error))
        return false;
    for (const XcSection &s : list)
        if (s.name == "esp" && s.size != 0)
            sections.push_back({s.offset, s.size});
    return true;
}

bool build_effect_twin(const uint8_t *data, size_t size, bool common_package,
                       const std::vector<zgc::EffectPair> &common_pairs, EffectTwin &out, std::string &error) {
    static const std::vector<zgc::EffectPair> no_pairs;
    out.twin.clear();
    out.report = zgc::EffectTwinReport();
    if (!zgc::is_effect_file(data, size)) {
        error = "not an effect file";
        return false;
    }
    if (!zgc::build_effect_twin(data, size, common_package ? common_pairs : no_pairs,
                               common_package ? zgc::kEffectCommonAreaBlock : zgc::kEffectListAreaBlock, out.twin,
                               out.report, error))
        return false;
    zgc::content_key(data, size, out.key);
    out.lookup = zgc::effect_lookup_name(zgc::effect_lookup_key(data, size));
    return true;
}

} // namespace x3
