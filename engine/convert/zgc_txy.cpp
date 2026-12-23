#include "engine/zgc_txy.h"

#include "engine/zgc_font_twin.h"

#include <algorithm>
#include <cstring>

namespace zgc {

namespace {

const size_t kHeaderSize = 0x90, kSetHeaderSize = 0x20, kUploadSize = 0x20, kUploadSlots = 8, kTextureSize = 0x60;
const size_t kSetSlots = 32, kTransferHeader = 0x20;
const uint32_t kMaxTextures = 65536;

uint32_t u16_at(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
}
uint32_t u32_at(const uint8_t *p) {
    return u16_at(p) | (u16_at(p + 2) << 16);
}

} // namespace

bool is_txy(const uint8_t *data, size_t size, size_t &length) {
    if (size < kHeaderSize || data[0] != 't' || data[1] != 'x' || data[2] != 'y' || data[3] != 0)
        return false;
    length = u32_at(data + 8);
    return length >= kHeaderSize && length <= size && u32_at(data + 4) <= kSetSlots;
}

bool TxyFile::fail(const std::string &text) {
    error_ = text;
    sets_.clear();
    return false;
}

bool TxyFile::parse(const uint8_t *data, size_t size) {
    sets_.clear();
    error_.clear();
    size_t length = 0;
    if (!is_txy(data, size, length))
        return fail("not a texture file");
    uint32_t set_count = u32_at(data + 4);
    sets_.resize(set_count);
    for (uint32_t s = 0; s < set_count; s++) {
        std::string name = "set " + std::to_string(s);
        uint64_t at = u32_at(data + 0x10 + static_cast<size_t>(s) * 4);
        if (at < kHeaderSize || at + kSetHeaderSize + kUploadSlots * kUploadSize > length)
            return fail(name + " is outside the file");
        const uint8_t *set = data + at;
        uint32_t uploads = u32_at(set + 0x14), textures = u32_at(set + 0x18);
        if (uploads > kUploadSlots || textures > kMaxTextures ||
            at + 0x120 + static_cast<uint64_t>(textures) * kTextureSize > length)
            return fail(name + " has tables outside the file");
        sets_[s].uploads.resize(uploads);
        for (uint32_t i = 0; i < uploads; i++) {
            const uint8_t *r = set + kSetHeaderSize + static_cast<size_t>(i) * kUploadSize;
            TxyUpload &u = sets_[s].uploads[i];
            u.data_offset = u32_at(r);
            u.block = u16_at(r + 4);
            u.width = u16_at(r + 8);
            u.height = u16_at(r + 12);
            uint64_t bytes = kTransferHeader + static_cast<uint64_t>(u.width) * u.height * 4;
            if (u.width == 0 || u.height == 0 || u.data_offset > length || bytes > length - u.data_offset)
                return fail(name + " has an upload outside the file");
        }
        sets_[s].textures.resize(textures);
        for (uint32_t i = 0; i < textures; i++) {
            const uint8_t *r = set + 0x120 + static_cast<size_t>(i) * kTextureSize;
            TxyTexture &t = sets_[s].textures[i];
            t.base_block = u32_at(r);
            t.pixel_format = u32_at(r + 4);
            t.width = u32_at(r + 8);
            t.height = u32_at(r + 12);
            t.palette_block = u32_at(r + 0x18);
            t.sheet_width = u32_at(r + 0x2c);
            t.set = u32_at(r + 0x30);
            t.mip_level = static_cast<int32_t>(u32_at(r + 0x34));
            const char *text = reinterpret_cast<const char *>(r + 0x40);
            t.name.assign(text, strnlen(text, 0x20));
        }
    }
    return true;
}

void txy_set_key_from_file_key(const uint8_t file_key[16], uint32_t set, uint8_t key[16]) {
    uint8_t seed[20];
    std::memcpy(seed, file_key, 16);
    for (int i = 0; i < 4; i++)
        seed[16 + i] = static_cast<uint8_t>(set >> (8 * i));
    zgc::content_key(seed, sizeof(seed), key);
}

void txy_set_key(const uint8_t *data, size_t size, uint32_t set, uint8_t key[16]) {
    uint8_t file_key[16];
    zgc::content_key(data, size, file_key);
    txy_set_key_from_file_key(file_key, set, key);
}

bool TxySetSource::load(const TxyFile &file, const uint8_t *data, size_t size, uint32_t set, std::string &error,
                        const uint8_t *file_key) {
    if (set >= file.sets().size()) {
        error = "the file has no set " + std::to_string(set);
        return false;
    }
    reset();
    bool inside = true;
    for (const TxyUpload &u : file.sets()[set].uploads) {
        const uint8_t *source = data + u.data_offset + kTransferHeader;
        const size_t pixel_count = static_cast<size_t>(u.width) * u.height;
        scratch_pixels_.resize(pixel_count);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        for (size_t p = 0; p < pixel_count; p++)
            scratch_pixels_[p] = u32_at(source + p * 4);
#else
        std::memcpy(scratch_pixels_.data(), source, pixel_count * 4);
#endif
        /* Every upload has the buffer width of the area, 512 pixels. */
        const uint32_t buffer_width = 8;
        uint32_t word = u.block * zgc::TextureMemory::kWordsPerBlock;
        inside = memory_.write_rect_ct32(word, buffer_width, u.width, u.height, scratch_pixels_.data(), written_.data(),
                                         &dirty_blocks_) &&
                 inside;
        uploads_.push_back({u.block, buffer_width, u.width, u.height, zgc::kPixelFormatCt32});
    }
    if (!inside) {
        error = "an upload of set " + std::to_string(set) + " reaches outside the texture memory";
        return false;
    }
    if (file_key)
        txy_set_key_from_file_key(file_key, set, key_);
    else
        txy_set_key(data, size, set, key_);
    return true;
}

void txy_windows(const TxyFile &file, const TxySetSource &source, uint32_t set,
                 std::vector<zgc::TextureWindow> &windows, std::vector<std::vector<zgc::TextureWindow>> *levels,
                 const std::vector<TxyLevelRequest> *requests) {
    windows.clear();
    if (levels)
        levels->clear();
    if (set >= file.sets().size())
        return;
    const std::vector<TxyTexture> &textures = file.sets()[set].textures;
    std::vector<std::vector<zgc::TextureWindow>> found;
    for (size_t i = 0; i < textures.size(); i++) {
        const TxyTexture &t = textures[i];
        if (t.set != set || t.mip_level > 0 || t.width == 0 || t.height == 0)
            continue;
        bool indexed = t.pixel_format == zgc::kPixelFormatT8 || t.pixel_format == zgc::kPixelFormatT4;
        if (!indexed && t.pixel_format != zgc::kPixelFormatCt32)
            continue;
        zgc::TextureWindow w = {t.base_block, t.sheet_width / 64, t.pixel_format,
                                indexed ? t.palette_block : zgc::kTextureTwinNoPalette, 0, 0, t.width, t.height};
        if (!source.covers(w))
            continue;
        windows.push_back(w);
        found.emplace_back();
        const TxyLevelRequest *request = nullptr;
        for (size_t r = 0; requests && !request && r < requests->size(); r++)
            if (zgc::texture_window_equal((*requests)[r].base, w))
                request = &(*requests)[r];
        if (request) {
            for (const zgc::TextureWindow &lw : request->levels) {
                uint32_t width, height;
                zgc::texture_twin_level_size(w.width, w.height, static_cast<uint32_t>(found.back().size()) + 1,
                                             width, height);
                if (found.back().size() >= zgc::kTextureTwinMaxLevels || lw.width != width || lw.height != height ||
                    !source.covers(lw))
                    break;
                found.back().push_back(lw);
            }
            continue;
        }
        if (t.mip_level != -1)
            continue;
        for (size_t j = i + 1; j < textures.size() && found.back().size() < zgc::kTextureTwinMaxLevels; j++) {
            const TxyTexture &l = textures[j];
            const uint32_t level = static_cast<uint32_t>(found.back().size()) + 1;
            uint32_t width, height;
            zgc::texture_twin_level_size(t.width, t.height, level, width, height);
            if (l.mip_level != static_cast<int32_t>(level) || l.set != set || l.pixel_format != t.pixel_format ||
                l.width != width || l.height != height)
                break;
            zgc::TextureWindow lw = {l.base_block, l.sheet_width / 64, l.pixel_format, w.palette_block, 0, 0,
                                     width, height};
            if (!source.covers(lw))
                break;
            found.back().push_back(lw);
        }
    }
    /* The order of zgc::sort_texture_windows, a window's levels with it. A window that comes
     * again keeps the levels of its first record that has some. */
    std::vector<size_t> order(windows.size());
    for (size_t i = 0; i < order.size(); i++)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&](size_t a, size_t b) { return zgc::texture_window_less(windows[a], windows[b]); });
    std::vector<zgc::TextureWindow> sorted;
    std::vector<std::vector<zgc::TextureWindow>> sorted_levels;
    for (size_t i : order) {
        if (!sorted.empty() && zgc::texture_window_equal(sorted.back(), windows[i])) {
            if (sorted_levels.back().empty())
                sorted_levels.back() = found[i];
            continue;
        }
        sorted.push_back(windows[i]);
        sorted_levels.push_back(found[i]);
    }
    windows.swap(sorted);
    if (levels)
        levels->swap(sorted_levels);
}

} // namespace zgc
