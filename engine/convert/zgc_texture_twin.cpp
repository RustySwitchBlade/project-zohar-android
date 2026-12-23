#include "engine/zgc_texture_twin.h"

#include "engine/zgc_font_twin.h"
#include "engine/zgc_xtx.h"
#include "zohar/zr.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>

namespace zgc {

namespace {

uint32_t get_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}
uint32_t get_u16(const uint8_t *p) {
    return static_cast<uint32_t>(p[0] | p[1] << 8);
}
uint64_t get_u64(const uint8_t *p) {
    return get_u32(p) | static_cast<uint64_t>(get_u32(p + 4)) << 32;
}
void put_u32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++)
        p[i] = static_cast<uint8_t>(v >> (8 * i));
}
void put_u16(uint8_t *p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}

bool valid_format(uint32_t format) {
    return format == kPixelFormatCt32 || format == kPixelFormatT8 || format == kPixelFormatT4;
}

} // namespace

bool texture_window_less(const TextureWindow &a, const TextureWindow &b) {
    const uint32_t ka[8] = {a.base_block, a.pixel_format, a.buffer_width, a.y, a.x, a.width, a.height, a.palette_block};
    const uint32_t kb[8] = {b.base_block, b.pixel_format, b.buffer_width, b.y, b.x, b.width, b.height, b.palette_block};
    return std::lexicographical_compare(ka, ka + 8, kb, kb + 8);
}

bool texture_window_equal(const TextureWindow &a, const TextureWindow &b) {
    return !texture_window_less(a, b) && !texture_window_less(b, a);
}

void sort_texture_windows(std::vector<TextureWindow> &windows) {
    std::sort(windows.begin(), windows.end(), texture_window_less);
    windows.erase(std::unique(windows.begin(), windows.end(), texture_window_equal), windows.end());
}

int64_t find_texture_window(const std::vector<TextureWindow> &sorted, const TextureWindow &window) {
    auto at = std::lower_bound(sorted.begin(), sorted.end(), window, texture_window_less);
    if (at == sorted.end() || !texture_window_equal(*at, window))
        return -1;
    return at - sorted.begin();
}

TextureSetSource::TextureSetSource(size_t word_count)
    : memory_(word_count), written_(word_count / TextureMemory::kWordsPerBlock, 0) {}

void TextureSetSource::reset(size_t word_count) {
    if (word_count != 0 && word_count != memory_.word_count()) {
        memory_ = TextureMemory(word_count);
        written_.assign(word_count / TextureMemory::kWordsPerBlock, 0);
        dirty_blocks_.clear();
    } else {
        const size_t block_count = memory_.word_count() / TextureMemory::kWordsPerBlock;
        if (written_.size() != block_count) {
            memory_.clear();
            written_.assign(block_count, 0);
            dirty_blocks_.clear();
        } else if (!dirty_blocks_.empty()) {
            memory_.clear_blocks(dirty_blocks_.data(), dirty_blocks_.size());
            for (uint32_t b : dirty_blocks_)
                written_[b] = 0;
            dirty_blocks_.clear();
        }
    }
    uploads_.clear();
}

void TextureSetSource::mark(uint32_t word) {
    size_t block = word / TextureMemory::kWordsPerBlock;
    if (block < written_.size() && !written_[block]) {
        written_[block] = 1;
        dirty_blocks_.push_back(static_cast<uint32_t>(block));
    }
}

bool TextureSetSource::load_xtx(const uint8_t *data, size_t size, std::string &error) {
    XtxFile file;
    if (!file.parse(data, size)) {
        error = file.error();
        return false;
    }
    reset();
    bool all = true;
    for (const XtxRect &r : file.rects()) {
        all &= memory_.write_rect_ct32(r.vram_offset, r.buffer_width, r.width, r.height, r.pixels.data(),
                                       written_.data(), &dirty_blocks_);
    }
    if (!all) {
        error = "a rectangle of the set reaches outside the texture memory";
        return false;
    }
    uploads_.reserve(file.rects().size());
    for (const XtxRect &r : file.rects()) {
        uploads_.push_back(
            {r.vram_offset / TextureMemory::kWordsPerBlock, r.buffer_width, r.width, r.height, kPixelFormatCt32});
    }
    zgc::content_key(data, size, key_);
    return true;
}

namespace {

bool window_in_range(const TextureWindow &w) {
    if (!valid_format(w.pixel_format) || w.width == 0 || w.height == 0 || w.width > 0xFFFF || w.height > 0xFFFF ||
        w.x > 0xFFFF || w.y > 0xFFFF || w.buffer_width > 0xFFFF ||
        (w.pixel_format != kPixelFormatCt32 && w.palette_block == kTextureTwinNoPalette))
        return false;
    /* A buffer width of zero is what a block with all its texture registers at zero states:
     * a 32-bit texture of 1 x 1 at the base of the set. It has a meaning as long as the
     * window stays inside the first page, where the buffer width does not count. */
    if (w.buffer_width == 0) {
        /* The effect images narrower than 64 pixels state it too, in their indexed format. */
        if (w.pixel_format == kPixelFormatT8)
            return w.x + w.width <= 128 && w.y + w.height <= 64;
        if (w.pixel_format == kPixelFormatT4)
            return w.x + w.width <= 128 && w.y + w.height <= 128;
        return w.x + w.width <= 64 && w.y + w.height <= 32;
    }
    return true;
}

TexelPlace place_of(uint32_t format, uint32_t buffer_width, uint32_t x, uint32_t y) {
    if (format == kPixelFormatT8)
        return place_t8(buffer_width, x, y);
    if (format == kPixelFormatT4)
        return place_t4(buffer_width, x, y);
    return place_ct32(buffer_width, x, y);
}

} // namespace

bool TextureSetSource::covers(const TextureWindow &w) const {
    if (!window_in_range(w))
        return false;
    /* Every format keeps the 8 x 8 cells of its coordinates inside one block, so one texel
     * of each cell that the rectangle touches finds every block it reads. */
    auto rect_written = [&](uint32_t format, uint32_t base, uint32_t bw, uint32_t x0, uint32_t y0, uint32_t width,
                            uint32_t height) {
        for (uint32_t row = 0;; row += 8) {
            uint32_t y = y0 + std::min(row, height - 1);
            for (uint32_t column = 0;; column += 8) {
                uint32_t x = x0 + std::min(column, width - 1);
                uint64_t block =
                    static_cast<uint64_t>(base) + place_of(format, bw, x, y).word / TextureMemory::kWordsPerBlock;
                if (block >= written_.size() || !written_[block])
                    return false;
                if (column >= width - 1)
                    break;
            }
            if (row >= height - 1)
                break;
        }
        return true;
    };
    if (!rect_written(w.pixel_format, w.base_block, w.buffer_width, w.x, w.y, w.width, w.height))
        return false;
    if (w.pixel_format == kPixelFormatCt32)
        return true;
    bool four_bit = w.pixel_format == kPixelFormatT4;
    return rect_written(kPixelFormatCt32, w.palette_block, 1, 0, 0, four_bit ? 8 : 16, four_bit ? 2 : 16);
}

bool TextureSetSource::decode(const TextureWindow &w, uint8_t *rgba) const {
    if (!window_in_range(w))
        return false;
    if (w.pixel_format == kPixelFormatCt32)
        return memory_.read_ct32_rgba(w.base_block, w.buffer_width, w.x, w.y, w.width, w.height, rgba);
    bool four_bit = w.pixel_format == kPixelFormatT4;
    uint32_t palette[256];
    bool pal_inside = memory_.read_palette(w.palette_block, four_bit, palette);
    bool pix_inside = four_bit
                          ? memory_.read_t4_rgba(w.base_block, w.buffer_width, w.x, w.y, w.width, w.height, palette, rgba)
                          : memory_.read_t8_rgba(w.base_block, w.buffer_width, w.x, w.y, w.width, w.height, palette, rgba);
    return pal_inside && pix_inside;
}

void TextureSetSource::default_windows(std::vector<TextureWindow> &windows, std::vector<uint32_t> &flags) const {
    windows.clear();
    flags.clear();
    auto is_palette = [](const Upload &u, bool four_bit) {
        return u.pixel_format == kPixelFormatCt32 &&
               (four_bit ? u.width == 8 && u.height == 2 : u.width == 16 && u.height == 16);
    };
    for (const Upload &u : uploads_) {
        if (u.pixel_format != kPixelFormatCt32)
            continue;
        windows.push_back({u.block, u.buffer_width, kPixelFormatCt32, kTextureTwinNoPalette, 0, 0, u.width, u.height});
        flags.push_back(kTextureImageWholeUpload);
    }
    for (const Upload &sheet : uploads_) {
        if (sheet.pixel_format != kPixelFormatCt32 || is_palette(sheet, false) || is_palette(sheet, true))
            continue;
        for (const Upload &palette : uploads_) {
            TextureWindow w = {sheet.block, sheet.buffer_width * 2, 0, palette.block, 0, 0, sheet.width * 2, 0};
            if (is_palette(palette, false)) {
                w.pixel_format = kPixelFormatT8;
                w.height = sheet.height * 2;
            } else if (is_palette(palette, true)) {
                w.pixel_format = kPixelFormatT4;
                w.height = sheet.height * 4;
            } else {
                continue;
            }
            /* An upload that does not fill whole pages has no indexed reading. */
            if (!covers(w))
                continue;
            windows.push_back(w);
            flags.push_back(kTextureImageIndexedGuess);
        }
    }
}

void texture_twin_level_size(uint32_t width, uint32_t height, uint32_t level, uint32_t &level_width,
                             uint32_t &level_height) {
    level_width = level < 32 ? std::max(width >> level, 1u) : 1u;
    level_height = level < 32 ? std::max(height >> level, 1u) : 1u;
}

uint64_t texture_twin_image_bytes(uint32_t width, uint32_t height, uint32_t levels) {
    uint64_t bytes = 0;
    for (uint32_t level = 0; level <= levels; level++) {
        uint32_t w, h;
        texture_twin_level_size(width, height, level, w, h);
        bytes += static_cast<uint64_t>(w) * h * 4;
    }
    return bytes;
}

bool build_texture_twin(const TextureSetSource &source, const TextureWindow *windows, const uint32_t *flags,
                        size_t window_count, std::vector<uint8_t> &twin, std::string &error) {
    return build_texture_twin_levels(source, windows, flags, nullptr, window_count, twin, error);
}

bool build_texture_twin_levels(const TextureSetSource &source, const TextureWindow *windows, const uint32_t *flags,
                               const std::vector<TextureWindow> *levels, size_t window_count,
                               std::vector<uint8_t> &twin, std::string &error) {
    uint64_t pixel_bytes = 0;
    bool any_level = false;
    for (size_t i = 0; i < window_count; i++) {
        if (!window_in_range(windows[i])) {
            error = "window " + std::to_string(i) + " has values out of range";
            return false;
        }
        const uint32_t level_count = levels ? static_cast<uint32_t>(levels[i].size()) : 0;
        if (level_count > kTextureTwinMaxLevels) {
            error = "window " + std::to_string(i) + " has more levels than a texture can have";
            return false;
        }
        for (uint32_t n = 0; n < level_count; n++) {
            const TextureWindow &l = levels[i][n];
            uint32_t w, h;
            texture_twin_level_size(windows[i].width, windows[i].height, n + 1, w, h);
            if (!window_in_range(l) || l.width != w || l.height != h) {
                error = "level " + std::to_string(n + 1) + " of window " + std::to_string(i) +
                        " is not half the size of the level above it";
                return false;
            }
        }
        any_level = any_level || level_count > 0;
        pixel_bytes += texture_twin_image_bytes(windows[i].width, windows[i].height, level_count);
    }
    size_t records = kTextureTwinHeaderSize;
    uint64_t pixels_at = records + static_cast<uint64_t>(window_count) * kTextureTwinRecordSize;
    if (pixels_at + pixel_bytes > 0xFFFFFFFFu) {
        error = "the twin is too large";
        return false;
    }
    twin.assign(static_cast<size_t>(pixels_at + pixel_bytes), 0);
    uint8_t *h = twin.data();
    put_u32(h, kTextureTwinMagic);
    put_u32(h + 4, any_level ? kTextureTwinVersionLevels : kTextureTwinVersion);
    std::memcpy(h + 8, source.content_key(), 16);
    put_u32(h + 24, static_cast<uint32_t>(twin.size()));
    put_u32(h + 28, static_cast<uint32_t>(window_count));

    size_t at = static_cast<size_t>(pixels_at);
    for (size_t i = 0; i < window_count; i++) {
        const TextureWindow &w = windows[i];
        size_t count = static_cast<size_t>(w.width) * w.height;
        if (!source.decode(w, twin.data() + at)) {
            error = "window " + std::to_string(i) + " reaches outside the texture memory";
            twin.clear();
            return false;
        }
        uint8_t *r = twin.data() + records + i * kTextureTwinRecordSize;
        put_u16(r, w.width);
        put_u16(r + 2, w.height);
        put_u32(r + 4, kTextureTwinFormatRgba);
        const uint32_t level_count = levels ? static_cast<uint32_t>(levels[i].size()) : 0;
        put_u32(r + 8, level_count);
        put_u32(r + 12, flags ? flags[i] : 0);
        put_u32(r + 16, static_cast<uint32_t>(at));
        put_u32(r + 20, 0);
        put_u32(r + 32, w.base_block);
        put_u16(r + 36, w.buffer_width);
        put_u16(r + 38, w.pixel_format);
        put_u16(r + 40, w.x);
        put_u16(r + 42, w.y);
        put_u32(r + 44, w.palette_block);
        at += count * 4;
        for (uint32_t n = 0; n < level_count; n++) {
            const TextureWindow &l = levels[i][n];
            if (!source.decode(l, twin.data() + at)) {
                error = "level " + std::to_string(n + 1) + " of window " + std::to_string(i) +
                        " reaches outside the texture memory";
                twin.clear();
                return false;
            }
            at += static_cast<size_t>(l.width) * l.height * 4;
        }
    }
    return true;
}

bool build_texture_twin(const uint8_t *data, size_t size, const TextureWindow *windows, size_t window_count,
                        std::vector<uint8_t> &twin, std::string &error) {
    thread_local TextureSetSource source;
    if (!source.load_xtx(data, size, error))
        return false;
    return build_texture_twin(source, windows, nullptr, window_count, twin, error);
}

bool parse_texture_twin(const uint8_t *twin, size_t size, TextureTwinView &view, std::string &error) {
    view = TextureTwinView();
    if (size < kTextureTwinHeaderSize || get_u32(twin) != kTextureTwinMagic) {
        error = "not a texture set twin";
        return false;
    }
    view.version = get_u32(twin + 4);
    if (view.version != kTextureTwinVersion && view.version != kTextureTwinVersionLevels) {
        error = "a texture set twin of version " + std::to_string(view.version);
        return false;
    }
    if (get_u32(twin + 24) != size) {
        error = "the twin's size does not match its header";
        return false;
    }
    std::memcpy(view.content_key, twin + 8, 16);
    uint32_t count = get_u32(twin + 28);
    if (count > (size - kTextureTwinHeaderSize) / kTextureTwinRecordSize) {
        error = "the image table does not fit the twin";
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *r = twin + kTextureTwinHeaderSize + static_cast<size_t>(i) * kTextureTwinRecordSize;
        TextureTwinImage image;
        image.width = get_u16(r);
        image.height = get_u16(r + 2);
        uint64_t offset = get_u64(r + 16);
        image.levels = view.version == kTextureTwinVersionLevels ? get_u32(r + 8) : 0;
        uint64_t bytes = image.levels <= kTextureTwinMaxLevels
                             ? texture_twin_image_bytes(image.width, image.height, image.levels)
                             : 0;
        if (get_u32(r + 4) != kTextureTwinFormatRgba || image.width == 0 || image.height == 0 || bytes == 0 ||
            offset > size || size - offset < bytes) {
            error = "image " + std::to_string(i) + " does not fit the twin";
            view.images.clear();
            return false;
        }
        image.flags = get_u32(r + 12);
        image.window.base_block = get_u32(r + 32);
        image.window.buffer_width = get_u16(r + 36);
        image.window.pixel_format = get_u16(r + 38);
        image.window.x = get_u16(r + 40);
        image.window.y = get_u16(r + 42);
        image.window.palette_block = get_u32(r + 44);
        image.window.width = image.width;
        image.window.height = image.height;
        image.rgba = twin + offset;
        view.images.push_back(image);
    }
    return true;
}

bool export_texture_twin_images(const uint8_t *twin, size_t size, const std::string &folder,
                                std::vector<ExportedTextureImage> &images, std::string &error) {
    TextureTwinView view;
    if (!parse_texture_twin(twin, size, view, error))
        return false;
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    std::string index;
    for (size_t i = 0; i < view.images.size(); i++) {
        const TextureTwinImage &image = view.images[i];
        ExportedTextureImage out;
        char name[ZR_TWIN_IMAGE_NAME_CHARS];
        zr_twin_image_name(static_cast<int>(i), name);
        out.name = name;
        out.index = static_cast<uint32_t>(i);
        out.width = image.width;
        out.height = image.height;
        out.levels = image.levels;
        out.flags = image.flags;
        out.window = image.window;
        const std::string path = (std::filesystem::path(folder) / out.name).string();
        if (zr_image_write_png(path.c_str(), static_cast<int>(image.width), static_cast<int>(image.height),
                               image.rgba) != Z_OK) {
            error = path + " cannot be written";
            return false;
        }
        /* The line the run's dump writes for an image of a texture set (zr_texture_set_image). */
        char line[192];
        std::snprintf(line, sizeof(line), "%s %u x %u base 0x%X width %u format 0x%02X x %u y %u palette 0x%X\n", name,
                      image.width, image.height, image.window.base_block, image.window.buffer_width,
                      image.window.pixel_format, image.window.x, image.window.y, image.window.palette_block);
        index += line;
        if (zr_image_png_keeps_alpha(image.rgba, static_cast<int>(image.width), static_cast<int>(image.height)))
            index.insert(index.size() - 1, " alpha 0-255 as the console's, 128 opaque");
        images.push_back(out);
    }
    const std::string index_path = (std::filesystem::path(folder) / "index.txt").string();
    std::FILE *file = std::fopen(index_path.c_str(), "wb");
    if (!file || std::fwrite(index.data(), 1, index.size(), file) != index.size()) {
        if (file)
            std::fclose(file);
        error = index_path + " cannot be written";
        return false;
    }
    std::fclose(file);
    return true;
}

} // namespace zgc
