#include "engine/zgc_effect_twin.h"

#include "engine/zgc_font_twin.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace zgc {

namespace {

const uint32_t kChunkEnd = 0, kChunkFile = 1, kChunkPalette = 3, kChunkImage = 4, kChunkScript = 5, kChunkModel = 6,
               kChunkPackImage = 7, kChunkTextures = 9, kChunkEmbedded = 10;
const size_t kChunkHeader = 0x40;
/* The entries of one type list. Chunks past them are not registered. */
const size_t kListEntries = 256;
/* The bytes of a script chunk before its tables: its header, and for an embedded file also the
 * file header and the header of its script (the game's script data starts at +0xC0). */
const size_t kScriptStart = 0x40, kEmbeddedScriptStart = 0xC0;
/* The words of a reference below this are image and palette references: the bit 0x2000 selects a
 * model. */
const uint32_t kReferenceLimit = 0x2000, kCommonListBit = 0x100;
/* The references of the common package's list are written as 0x100 plus the id for both words of a
 * pair (a bit 0x100 with other bits in the high byte only turns up in data that is not a
 * reference: the words of the other 1.8 million script words that look like one are mostly
 * coordinates and times). */
/* Room for the lists whose files reserve more than the 512 KiB of the texture area. */
const size_t kMemoryWords = 2 * zgc::TextureMemory::kTextureAreaWords;

uint32_t get_u16(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8;
}

uint32_t get_u32(const uint8_t *p) {
    return get_u16(p) | get_u16(p + 2) << 16;
}

struct Chunk {
    size_t offset = 0;
    uint32_t byte_size = 0, data_size = 0, kind = 0, id = 0;
    uint32_t width = 0, height = 0;
    int32_t bits = 0;
};

/* Walks the chunks the way the game does (x2_svAnalyzeChunk): headers of kinds 1 and 2 are
 * stepped over by their 64 bytes, the kinds the mapper knows by their size, and the walk stops on
 * the end chunk or on any other kind. Returns true when it stopped on an end chunk and every
 * chunk lies inside the file. extent is the end of the last header that was read. */
bool walk_chunks(const uint8_t *data, size_t size, std::vector<Chunk> *chunks, size_t &extent) {
    size_t at = 0;
    extent = 0;
    while (size >= kChunkHeader && at <= size - kChunkHeader) {
        const uint8_t *h = data + at;
        Chunk c;
        c.offset = at;
        c.byte_size = get_u32(h);
        c.data_size = get_u32(h + 4);
        c.kind = get_u16(h + 8);
        c.id = get_u16(h + 10) & 0xFFu;
        c.width = get_u16(h + 12);
        c.height = get_u16(h + 14);
        c.bits = static_cast<int16_t>(get_u16(h + 16));
        extent = at + kChunkHeader;
        if (c.kind == kChunkEnd)
            return true;
        if (c.kind == kChunkFile || c.kind == 2) {
            at += kChunkHeader;
            continue;
        }
        if (c.kind != kChunkPalette && c.kind != kChunkImage && c.kind != kChunkScript && c.kind != kChunkModel &&
            c.kind != kChunkPackImage && c.kind != kChunkTextures && c.kind != kChunkEmbedded)
            return false;
        if (c.byte_size < kChunkHeader || c.byte_size > size - at)
            return false;
        if (chunks)
            chunks->push_back(c);
        at += c.byte_size;
    }
    return false;
}

std::string chunk_name(const uint8_t *header) {
    const char *name = reinterpret_cast<const char *>(header + 0x14);
    return std::string(name, strnlen(name, kChunkHeader - 0x14));
}

/* A chunk as the image mapper registers it. */
struct Entry {
    uint32_t kind = 0; /* kChunkImage (also for kind 7), kChunkPalette, or another kind */
    uint32_t id = 0;
    std::string name;
    /* Images and palettes only. */
    uint32_t block = 0;        /* where the chunk is uploaded, in blocks from the start of the list's area */
    uint32_t buffer_width = 0; /* of the texture word, in units of 64 pixels */
    uint32_t width = 0, height = 0, bits = 0;
    std::string problem; /* why the chunk was not uploaded, empty when it was */
    bool picture() const { return kind == kChunkImage || kind == kChunkPalette; }
};

/* The size an image reserves and the buffer width in pixels of its texture word, as
 * x2_svAddImage computes them. The side ratios are integer divisions on unsigned values. */
void image_reserve(const Chunk &c, uint32_t &storage, uint32_t &buffer_width_pixels) {
    const uint32_t width = c.width, height = c.height;
    storage = c.data_size;
    if (c.bits == 4) {
        buffer_width_pixels = static_cast<uint16_t>(static_cast<int16_t>(width) >> 1);
        if (height != width) {
            const uint32_t ratio = height == 0 || width == 0 ? 0 : height < width ? width / height : height / width;
            storage *= ratio >> 1;
        } else if (height <= 16) {
            storage = 0x100;
        }
    } else {
        if (height != width) {
            const uint32_t ratio = height == 0 || width == 0 ? 0 : height < width ? width / height : height / width;
            storage *= ratio >> 1;
        }
        buffer_width_pixels = height > width
                                  ? static_cast<uint16_t>(static_cast<int16_t>(width) * static_cast<int32_t>(height) /
                                                          static_cast<int32_t>(width))
                                  : width;
    }
}

/* A texture set made of the uploads of an effect file's images and palettes. */
class EffectSource : public zgc::TextureSetSource {
  public:
    EffectSource() : zgc::TextureSetSource(kMemoryWords) {}
    bool load(const uint8_t *data, size_t size, std::string &error);
    const std::vector<Entry> &entries() const { return entries_; }

  private:
    std::vector<Entry> entries_;
};

bool EffectSource::load(const uint8_t *data, size_t size, std::string &error) {
    reset();
    entries_.clear();
    std::vector<Chunk> chunks;
    size_t extent = 0;
    if (!walk_chunks(data, size, &chunks, extent)) {
        error = "not an effect file: the chunk list does not end or a chunk lies outside the file";
        return false;
    }
    /* The bookkeeping of the image mapper: every chunk takes an entry of the list, images and
     * palettes take texture memory at the running size, counted in words. */
    uint32_t address = 0;
    for (const Chunk &c : chunks) {
        if (entries_.size() >= kListEntries)
            break;
        const bool image = c.kind == kChunkImage || c.kind == kChunkPackImage;
        Entry e;
        e.kind = image ? kChunkImage : c.kind;
        e.id = c.id;
        e.name = chunk_name(data + c.offset);
        if (!image && c.kind != kChunkPalette) {
            entries_.push_back(std::move(e));
            continue;
        }
        e.width = c.width;
        e.height = c.height;
        e.bits = static_cast<uint16_t>(c.bits);
        e.block = (address >> 6) & 0xFFFFu;
        uint32_t reserve, upload_buffer_width = 1;
        if (!image) {
            reserve = c.bits == 8 ? 256 : 128;
        } else {
            uint32_t storage, buffer_width_pixels;
            image_reserve(c, storage, buffer_width_pixels);
            reserve = storage >> 2;
            e.buffer_width = buffer_width_pixels >> 6;
            /* The upload used the buffer width plus one. */
            upload_buffer_width = e.buffer_width + 1;
        }
        address += reserve;

        /* The upload. */
        const uint8_t *pixels = data + c.offset + kChunkHeader;
        const size_t room = c.byte_size - kChunkHeader;
        const uint64_t base = static_cast<uint64_t>(e.block) * zgc::TextureMemory::kWordsPerBlock;
        if (!image) {
            const uint32_t width = e.bits == 8 ? 16 : 8, height = e.bits == 8 ? 16 : 2;
            if (room < static_cast<size_t>(width) * height * 4) {
                e.problem = "the chunk is shorter than its colors";
            } else {
                uint32_t colors[256];
                const size_t color_count = static_cast<size_t>(width) * height;
                for (size_t i = 0; i < color_count; i++)
                    colors[i] = get_u32(pixels + i * 4);
                if (!memory_.write_rect_ct32(static_cast<uint32_t>(base), 1, width, height, colors, written_.data(),
                                             &dirty_blocks_))
                    e.problem = "the upload reaches outside the texture memory";
                uploads_.push_back({e.block, 1, width, height, zgc::kPixelFormatCt32});
            }
        } else if ((e.bits != 4 && e.bits != 8) || e.width == 0 || e.height == 0 || e.width > 1024 || e.height > 1024) {
            e.problem = "a size or a depth the converter does not know";
        } else if (room < static_cast<uint64_t>(e.width) * e.height * e.bits / 8) {
            e.problem = "the chunk is shorter than its pixels";
        } else {
            const bool four_bit = e.bits == 4;
            const bool ok = four_bit
                                ? memory_.write_rect_t4(e.block, upload_buffer_width, e.width, e.height, pixels,
                                                        written_.data(), &dirty_blocks_)
                                : memory_.write_rect_t8(e.block, upload_buffer_width, e.width, e.height, pixels,
                                                        written_.data(), &dirty_blocks_);
            if (!ok)
                e.problem = "the upload reaches outside the texture memory";
            uploads_.push_back({e.block, upload_buffer_width, e.width, e.height,
                                four_bit ? zgc::kPixelFormatT4 : zgc::kPixelFormatT8});
        }
        entries_.push_back(std::move(e));
    }
    zgc::content_key(data, size, key_);
    return true;
}

} // namespace

bool is_effect_file(const uint8_t *data, size_t size) {
    size_t extent = 0;
    return size >= kChunkHeader && walk_chunks(data, size, nullptr, extent);
}

uint64_t effect_lookup_key(const uint8_t *data, size_t size) {
    std::vector<Chunk> chunks;
    size_t extent = 0;
    walk_chunks(data, size, &chunks, extent);
    uint64_t hash = 0xCBF29CE484222325ull;
    auto add = [&](size_t from, size_t to) {
        for (size_t i = from; i < to && i < size; i++)
            hash = (hash ^ data[i]) * 0x100000001B3ull;
    };
    /* The headers in file order, each followed by its data unless the chunk is a model or its
     * texture block: the model library writes into a loaded model. */
    size_t at = 0;
    for (const Chunk &c : chunks) {
        add(at, c.offset + kChunkHeader);
        at = c.offset + kChunkHeader;
        if (c.kind != kChunkModel && c.kind != kChunkTextures)
            add(at, c.offset + c.byte_size);
        at = c.offset + c.byte_size;
    }
    add(at, extent);
    return hash;
}

std::string effect_lookup_name(uint64_t lookup_key) {
    char text[40];
    std::snprintf(text, sizeof(text), "effect:%016llx", static_cast<unsigned long long>(lookup_key));
    return text;
}

void effect_script_pairs(const uint8_t *data, size_t size, std::vector<EffectPair> &own,
                         std::vector<EffectPair> &common) {
    std::vector<Chunk> chunks;
    size_t extent = 0;
    own.clear();
    common.clear();
    if (!walk_chunks(data, size, &chunks, extent))
        return;
    /* The first entry of the type list with an id answers a reference (x2_svGetImageListItemSub). */
    int bits_of_image[256], bits_of_palette[256];
    std::fill(bits_of_image, bits_of_image + 256, -1);
    std::fill(bits_of_palette, bits_of_palette + 256, -1);
    bool taken[256] = {};
    size_t entries = 0;
    for (const Chunk &c : chunks) {
        if (entries++ >= kListEntries)
            break;
        if (taken[c.id])
            continue;
        taken[c.id] = true;
        if (c.kind == kChunkImage || c.kind == kChunkPackImage)
            bits_of_image[c.id] = c.bits;
        else if (c.kind == kChunkPalette)
            bits_of_palette[c.id] = c.bits;
    }
    entries = 0;
    for (const Chunk &c : chunks) {
        if (entries++ >= kListEntries)
            break;
        if (c.kind != kChunkScript && c.kind != kChunkEmbedded)
            continue;
        const size_t start = c.kind == kChunkScript ? kScriptStart : kEmbeddedScriptStart;
        if (c.byte_size < start + 4)
            continue;
        const uint8_t *table = data + c.offset + start;
        const size_t words = (c.byte_size - start) / 2;
        for (size_t i = 0; i + 1 < words; i++) {
            const uint32_t image = get_u16(table + i * 2), palette = get_u16(table + i * 2 + 2);
            if (image == 0 || image >= kReferenceLimit || palette == 0 || palette >= kReferenceLimit)
                continue;
            if ((image >> 8) == 1 && (palette >> 8) == 1) {
                common.push_back({static_cast<uint8_t>(image), static_cast<uint8_t>(palette)});
            } else if (!(image & kCommonListBit) && !(palette & kCommonListBit) && bits_of_image[image & 0xFF] >= 0 &&
                       bits_of_image[image & 0xFF] == bits_of_palette[palette & 0xFF]) {
                own.push_back({static_cast<uint8_t>(image), static_cast<uint8_t>(palette)});
            }
        }
    }
    std::sort(own.begin(), own.end());
    own.erase(std::unique(own.begin(), own.end()), own.end());
    std::sort(common.begin(), common.end());
    common.erase(std::unique(common.begin(), common.end()), common.end());
}

namespace {

/* The windows of a loaded effect file by the three rules of the top of engine/zgc_effect_twin.h, sorted,
 * with the flags of each. */
void effect_windows(const EffectSource &source, const std::vector<EffectPair> &pairs, uint32_t area_block,
                    std::vector<zgc::TextureWindow> &windows, std::vector<uint32_t> &flags, EffectTwinReport &report) {
    const std::vector<Entry> &entries = source.entries();
    struct Found {
        zgc::TextureWindow window;
        uint32_t flags;
    };
    std::vector<Found> found;
    std::vector<uint32_t> rule(entries.size(), 0); /* per image: the flags of its windows */
    auto reachable = [&](const Entry &image, const Entry &palette) {
        return area_block + image.block <= 0x3FFF && area_block + palette.block <= 0x3FFF;
    };
    auto add = [&](size_t image, size_t palette, uint32_t flag) {
        const Entry &i = entries[image], &p = entries[palette];
        if (!reachable(i, p)) {
            report.unreachable++;
            return;
        }
        zgc::TextureWindow w = {
            i.block, i.buffer_width, i.bits == 4 ? zgc::kPixelFormatT4 : zgc::kPixelFormatT8, p.block, 0, 0,
            i.width, i.height};
        rule[image] |= flag;
        for (Found &f : found)
            if (zgc::texture_window_equal(f.window, w)) {
                f.flags |= flag;
                return;
            }
        found.push_back({w, flag});
    };
    auto usable = [&](size_t i, uint32_t kind) { return entries[i].kind == kind && entries[i].problem.empty(); };
    /* The game's lookup takes the first entry of the list with the id, of any kind. */
    auto by_id = [&](uint32_t id) -> size_t {
        for (size_t i = 0; i < entries.size(); i++)
            if (entries[i].id == id)
                return i;
        return entries.size();
    };
    for (const EffectPair &p : pairs) {
        size_t image = by_id(p.image), palette = by_id(p.palette);
        if (image == entries.size() || palette == entries.size() || !usable(image, kChunkImage) ||
            !usable(palette, kChunkPalette) || entries[image].bits != entries[palette].bits) {
            report.pairs_refused++;
            continue;
        }
        add(image, palette, kTextureImageEffectScript);
    }
    auto stem = [](const std::string &name, const char *extension) {
        size_t n = std::strlen(extension);
        return name.size() > n && name.compare(name.size() - n, n, extension) == 0 ? name.substr(0, name.size() - n)
                                                                                   : std::string();
    };
    for (size_t i = 0; i < entries.size(); i++) {
        std::string name = stem(entries[i].name, ".bmp");
        if (!usable(i, kChunkImage) || name.empty())
            continue;
        /* The lookup by name takes the first palette of the name. */
        for (size_t k = 0; k < entries.size(); k++)
            if (usable(k, kChunkPalette) && stem(entries[k].name, ".clt") == name) {
                if (entries[k].bits == entries[i].bits)
                    add(i, k, kTextureImageEffectName);
                break;
            }
    }
    for (size_t i = 0; i < entries.size(); i++) {
        if (entries[i].kind == kChunkPalette) {
            report.palettes++;
            continue;
        }
        if (entries[i].kind != kChunkImage)
            continue;
        report.images++;
        if (!entries[i].problem.empty()) {
            report.failed.push_back(entries[i].name + ": " + entries[i].problem);
            continue;
        }
        if (rule[i] == 0) {
            for (size_t k = 0; k < entries.size(); k++)
                if (usable(k, kChunkPalette) && entries[k].bits == entries[i].bits)
                    add(i, k, zgc::kTextureImageIndexedGuess);
            if (rule[i] == 0) {
                report.failed.push_back(entries[i].name + ": the file has no palette of " +
                                        std::to_string(entries[i].bits) + " bits");
                continue;
            }
        }
        if (rule[i] & kTextureImageEffectScript)
            report.images_from_scripts++;
        else if (rule[i] & kTextureImageEffectName)
            report.images_from_names++;
        else
            report.images_guessed++;
    }
    std::sort(found.begin(), found.end(),
              [](const Found &a, const Found &b) { return zgc::texture_window_less(a.window, b.window); });
    for (const Found &f : found) {
        windows.push_back(f.window);
        flags.push_back(f.flags);
    }
}

} // namespace

bool build_effect_twin(const uint8_t *data, size_t size, const std::vector<EffectPair> &common, uint32_t area_block,
                       std::vector<uint8_t> &twin, EffectTwinReport &report, std::string &error) {
    twin.clear();
    thread_local EffectSource source;
    if (!source.load(data, size, error))
        return false;
    report.chunks = source.entries().size();
    std::vector<EffectPair> pairs, own;
    std::vector<EffectPair> unused;
    effect_script_pairs(data, size, own, unused);
    pairs = own;
    pairs.insert(pairs.end(), common.begin(), common.end());
    std::sort(pairs.begin(), pairs.end());
    pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
    std::vector<zgc::TextureWindow> windows;
    std::vector<uint32_t> flags;
    effect_windows(source, pairs, area_block, windows, flags, report);
    report.pictures = windows.size();
    if (windows.empty())
        return true;
    return zgc::build_texture_twin(source, windows.data(), flags.data(), windows.size(), twin, error);
}

} // namespace zgc
