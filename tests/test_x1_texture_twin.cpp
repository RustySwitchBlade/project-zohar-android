/* The texture set twin: a synthetic texture set is built into a twin with a 32-bit window
 * and an indexed window, and the images are compared with the pixels that went in. Then the
 * loaded set itself: which windows its uploads cover, the order of windows, the default
 * windows of a set without a model, and a set embedded in a model file. Last an effect
 * file: a synthetic chunk list with a script, images and palettes, whose twin must hold one
 * image per pair that the script, the names or the guess rule give, at the blocks the
 * game's image mapper computes. */
#include "x1_font_twin.h"
#include "x1_gsmem.h"
#include "x1_texture_twin.h"
#include "ztest.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

static void put16(std::vector<uint8_t> &d, size_t at, uint32_t v) {
    d[at] = static_cast<uint8_t>(v);
    d[at + 1] = static_cast<uint8_t>(v >> 8);
}
static void put32(std::vector<uint8_t> &d, size_t at, uint32_t v) {
    put16(d, at, v & 0xFFFF);
    put16(d, at + 2, v >> 16);
}

struct TestRect {
    uint32_t width, height, buffer_width, vram_offset;
    std::vector<uint32_t> pixels;
};

/* Builds a texture set the way the game's files are laid out. */
static std::vector<uint8_t> build_xtx(const std::vector<TestRect> &rects) {
    size_t table_end = (16 + rects.size() * 20 + 15) / 16 * 16;
    std::vector<uint8_t> d(table_end, 0);
    d[0] = 'X', d[1] = 'T', d[2] = 'X';
    put32(d, 8, static_cast<uint32_t>(rects.size()));
    put32(d, 12, 16);
    for (size_t i = 0; i < rects.size(); i++) {
        const TestRect &r = rects[i];
        uint32_t quadwords = r.width * r.height / 4 + 2;
        size_t at = d.size(), e = 16 + i * 20;
        d.resize(at + quadwords * 16, 0);
        put16(d, e, r.width);
        put16(d, e + 2, r.buffer_width);
        put16(d, e + 4, r.height);
        put32(d, e + 8, r.vram_offset);
        put32(d, e + 12, quadwords);
        put32(d, e + 16, static_cast<uint32_t>(at));
        put32(d, at + 12, 0x50000000u | (quadwords - 1));      /* three empty codes, then the direct one */
        put32(d, at + 16, 0x8000u | (r.width * r.height / 4)); /* count and the end flag */
        put32(d, at + 20, 2u << 26);                           /* image data */
        for (size_t p = 0; p < r.pixels.size(); p++)
            put32(d, at + 32 + p * 4, r.pixels[p]);
    }
    put32(d, 4, static_cast<uint32_t>(d.size()));
    return d;
}

/* ---- A synthetic effect file ---- */
struct TestChunk {
    uint32_t kind, id, width, height, bits, storage;
    const char *name;
    std::vector<uint8_t> data;
};

static std::vector<uint8_t> build_effect(const std::vector<TestChunk> &chunks) {
    std::vector<uint8_t> d(0x40, 0);
    put16(d, 8, 1); /* the file header */
    for (const TestChunk &c : chunks) {
        size_t at = d.size(), bytes = 0x40 + (c.data.size() + 63) / 64 * 64;
        d.resize(at + bytes, 0);
        put32(d, at, static_cast<uint32_t>(bytes));
        put32(d, at + 4, c.storage);
        put16(d, at + 8, c.kind);
        put16(d, at + 10, c.id);
        put16(d, at + 12, c.width);
        put16(d, at + 14, c.height);
        put16(d, at + 16, c.bits);
        std::memcpy(d.data() + at + 0x14, c.name, std::strlen(c.name));
        std::memcpy(d.data() + at + 0x40, c.data.data(), c.data.size());
    }
    d.resize(d.size() + 0x40, 0); /* the end chunk */
    put32(d, 0, static_cast<uint32_t>(d.size()));
    return d;
}

static std::vector<uint8_t> words_bytes(const std::vector<uint16_t> &words) {
    std::vector<uint8_t> d(words.size() * 2);
    for (size_t i = 0; i < words.size(); i++)
        put16(d, i * 2, words[i]);
    return d;
}

/* A script table whose program starts one scheduler with one emitter, whose image
 * animation records name the given pairs, and one missile block with one more pair. */
static std::vector<uint16_t> build_script(const std::vector<std::pair<uint16_t, uint16_t>> &records,
                                          std::pair<uint16_t, uint16_t> missile) {
    std::vector<uint16_t> t = {3, 6, 0xFFFF, 8, 0xFFFF, 1, 0xFFFF, 0};
    /* word 8: EFFECT 16, MISSILE 80, WAITMISSILE, WAITEFT -1, EXIT */
    t.insert(t.end(), {60, 16, 71, 80, 54, 52, 0xFFFF, 4});
    /* word 16: the scheduler record: no timelines, one descriptor with the command list at
     * word 26, the end */
    t.insert(t.end(), {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0, 26, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF});
    /* word 26: one command with the line header at word 38, the end record */
    t.insert(t.end(), {0, 30, 38, 0xFFFF, 1, 0, 0x400, 0x400, 0xFFFF, 0, 1, 0});
    /* word 38: the line header with the global track table at word 44 */
    t.insert(t.end(), {44, 0xFFFF, 0, 0, 0, 0});
    /* word 44: the global track table, entry 9 names the records at word 54 */
    t.insert(t.end(), {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 54});
    for (const auto &r : records)
        t.insert(t.end(), {10, r.first, r.second, 0x00FF});
    t.insert(t.end(), {0x400, 0, 0xFFFE});
    t.resize(80, 0);
    /* word 80: the missile block: its first pair, the rest empty */
    t.insert(t.end(), {0, missile.first, missile.second, 529, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0, 0});
    t.insert(t.end(), {1024, 0, 0, 0, 0, 0});
    return t;
}

static void test_effect_twin() {
    /* An 8-bit picture of 64 x 64 with every index, a 4-bit picture of 32 x 32, a wide
     * 4-bit picture that takes twice its size, a tall 8-bit picture, and one picture that
     * nothing names. Palettes: red is the index for 8 bits, sixteen times it for 4 bits. */
    std::vector<uint8_t> big(64 * 64), small4(32 * 32 / 2), wide4(64 * 16 / 2), tall(32 * 64), lone(32 * 32 / 2);
    for (size_t i = 0; i < big.size(); i++)
        big[i] = static_cast<uint8_t>(i * 7 + i / 64);
    auto index4 = [](size_t n) { return static_cast<uint8_t>((n * 5 + n / 32) & 15); };
    for (size_t i = 0; i < small4.size(); i++)
        small4[i] = static_cast<uint8_t>(index4(i * 2) | index4(i * 2 + 1) << 4);
    for (size_t i = 0; i < wide4.size(); i++)
        wide4[i] = static_cast<uint8_t>(index4(i * 2 + 3) | index4(i * 2 + 4) << 4);
    for (size_t i = 0; i < tall.size(); i++)
        tall[i] = static_cast<uint8_t>(i * 3);
    for (size_t i = 0; i < lone.size(); i++)
        lone[i] = static_cast<uint8_t>(i);
    /* A palette of 256 colors is stored in the order of the memory: the color of index i
     * at position i with bits 3 and 4 swapped. */
    auto palette8 = [](uint8_t green) {
        std::vector<uint8_t> d(1024);
        for (uint32_t i = 0; i < 256; i++) {
            size_t at = x1::csm1_position(i) * 4;
            d[at] = static_cast<uint8_t>(i), d[at + 1] = green, d[at + 2] = static_cast<uint8_t>(255 - i),
            d[at + 3] = 0x80;
        }
        return d;
    };
    auto palette4 = [](uint8_t green) {
        std::vector<uint8_t> d(64);
        for (uint32_t i = 0; i < 16; i++)
            d[i * 4] = static_cast<uint8_t>(i * 16), d[i * 4 + 1] = green, d[i * 4 + 2] = 1, d[i * 4 + 3] = 0x40;
        return d;
    };
    /* The script pairs: the 8-bit picture with palette 2 through the list of the file, the
     * 4-bit picture with palette 4 through the battle image, a pair of the common pack and a
     * model reference that both stay out, a pair of two depths that is refused. The missile
     * block pairs the tall picture with palette 12. */
    std::vector<uint16_t> table = build_script(
        {{0x0201, 0x0202}, {0x0003, 0x0004}, {0x0120, 0x013F}, {0x2205, 0x2206}, {0x0201, 0x0204}}, {0x0409, 0x040C});
    std::vector<TestChunk> chunks = {
        {5, 0, 0, 0, 0, static_cast<uint32_t>(table.size() * 2), "test.esd", words_bytes(table)},
        {4, 1, 64, 64, 8, 0x1000, "dir\\big.bmp", big},
        {4, 3, 32, 32, 4, 0x200, "dir\\small.bmp", small4},
        {4, 7, 64, 16, 4, 0x200, "wide.bmp", wide4},
        {4, 9, 32, 64, 8, 0xC00, "tall.bmp", tall},
        {4, 11, 32, 32, 4, 0x200, "lone.bmp", lone},
        {3, 2, 8, 8, 8, 0x400, "dir\\other.clt", palette8(10)},
        {3, 4, 8, 2, 4, 0x40, "dir\\four.clt", palette4(20)},
        {3, 8, 8, 2, 4, 0x40, "wide.clt", palette4(30)},
        {3, 12, 8, 8, 8, 0x400, "second.clt", palette8(40)},
    };
    std::vector<uint8_t> file = build_effect(chunks);
    ZTEST_CHECK(x1::is_effect_file(file.data(), file.size()));
    ZTEST_CHECK(!x1::is_effect_file(file.data(), file.size() - 0x40));
    ZTEST_CHECK(!x1::is_effect_file(file.data() + 0x40, file.size() - 0x40));

    ZTEST_CHECK_EQ(x1::effect_reference_list(0x0120), x1::kEffectListCommon);
    ZTEST_CHECK_EQ(x1::effect_reference_list(0x0201), x1::kEffectListOwn);
    ZTEST_CHECK_EQ(x1::effect_reference_list(0x0401), x1::kEffectListOwn);
    ZTEST_CHECK_EQ(x1::effect_reference_list(0x1001), x1::kEffectListOwn);
    ZTEST_CHECK_EQ(x1::effect_reference_list(0x0801), x1::kEffectListField);
    ZTEST_CHECK_EQ(x1::effect_reference_list(0x0C01), x1::kEffectListOwn);
    ZTEST_CHECK_EQ(x1::effect_reference_list(0x0001), x1::kEffectListBattle);

    std::vector<x1::EffectReference> references;
    x1::effect_script_references(file.data(), file.size(), references);
    /* The missile block first, then the records. The model reference is left out. */
    ZTEST_CHECK_EQ(references.size(), 5);
    if (references.size() == 5) {
        ZTEST_CHECK(references[0].image == 0x0409 && references[0].palette == 0x040C);
        ZTEST_CHECK(references[1].image == 0x0201 && references[1].palette == 0x0202);
        ZTEST_CHECK(references[2].image == 0x0003 && references[2].palette == 0x0004);
        ZTEST_CHECK(references[3].image == 0x0120 && references[3].palette == 0x013F);
        ZTEST_CHECK(references[4].image == 0x0201 && references[4].palette == 0x0204);
    }
    std::vector<x1::EffectPair> own;
    x1::effect_own_pairs(file.data(), file.size(), own);
    ZTEST_CHECK_EQ(own.size(), 4);
    /* With the model references: the model and its set in record order. */
    references.clear();
    x1::effect_script_references(file.data(), file.size(), references, true);
    ZTEST_CHECK_EQ(references.size(), 6);
    if (references.size() == 6)
        ZTEST_CHECK(references[4].image == 0x2205 && references[4].palette == 0x2206);
    /* Every chunk takes an entry of the list, and a reference finds the first chunk of its id. */
    std::vector<x1::EffectChunkEntry> registered;
    x1::effect_registered_chunks(file.data(), file.size(), registered);
    ZTEST_CHECK_EQ(registered.size(), chunks.size());
    const x1::EffectChunkEntry *found = x1::effect_find_entry(registered, 0x0409);
    ZTEST_CHECK(found && found->kind == x1::kEffectChunkImage && found->id == 9);
    ZTEST_CHECK(x1::effect_find_entry(registered, 0x2205) == nullptr);

    /* The blocks, by the mapper's arithmetic in words: the 8-bit picture takes 0x1000 / 4,
     * the 4-bit one 0x200 / 4, the wide one twice 0x200 / 4 because its height is less than
     * half its width, the tall one 0xC00 / 4 (its 2 x 4 blocks are spread over 12 blocks of
     * the page), the lone one 0x200 / 4, a palette of 256 colors 256 and one of 16 colors
     * 128. */
    const uint32_t big_block = 0, small_block = 16, wide_block = 18, tall_block = 22, lone_block = 34;
    const uint32_t other_block = 36, four_block = 40, wide_palette_block = 42, second_block = 44;
    x1::TextureSetSource source;
    std::string error;
    ZTEST_CHECK(source.load_effect(file.data(), file.size(), error));
    const std::vector<x1::EffectEntry> &entries = source.effect_entries();
    ZTEST_CHECK_EQ(entries.size(), 9);
    if (entries.size() == 9) {
        const uint32_t blocks[9] = {big_block,   small_block, wide_block,         tall_block,  lone_block,
                                    other_block, four_block,  wide_palette_block, second_block};
        const uint32_t widths[9] = {1, 0, 0, 1, 0, 0, 0, 0, 0}; /* buffer widths */
        for (size_t i = 0; i < 9; i++) {
            ZTEST_CHECK_EQ(entries[i].block, blocks[i]);
            ZTEST_CHECK_EQ(entries[i].buffer_width, widths[i]);
            ZTEST_CHECK(entries[i].problem.empty());
            ZTEST_CHECK_EQ(entries[i].kind, i < 5 ? x1::kEffectChunkImage : x1::kEffectChunkPalette);
        }
        ZTEST_CHECK(entries[0].name == "dir\\big.bmp" && entries[0].id == 1 && entries[0].bits == 8);
    }

    std::vector<uint8_t> twin;
    x1::EffectTwinReport report;
    ZTEST_CHECK(x1::build_effect_twin(file.data(), file.size(), {}, twin, report, error));
    ZTEST_CHECK_EQ(report.images, 5);
    ZTEST_CHECK_EQ(report.palettes, 4);
    ZTEST_CHECK_EQ(report.images_from_scripts, 3);
    ZTEST_CHECK_EQ(report.images_from_names, 1);
    ZTEST_CHECK_EQ(report.images_guessed, 1);
    ZTEST_CHECK_EQ(report.pairs_refused, 1);
    ZTEST_CHECK(report.failed.empty());
    x1::TextureTwinView view;
    ZTEST_CHECK(x1::parse_texture_twin(twin.data(), twin.size(), view, error));
    uint8_t key[16];
    x1::content_key(file.data(), file.size(), key);
    ZTEST_CHECK(std::memcmp(key, view.content_key, 16) == 0);
    /* Sorted by block: big, small, wide, tall, and the lone picture once per 4-bit palette. */
    ZTEST_CHECK_EQ(view.images.size(), 6);
    if (view.images.size() == 6) {
        struct Expected {
            uint32_t block, palette, width, height, format, flags;
            const std::vector<uint8_t> *indices;
            uint8_t green;
        } const expected[6] = {
            {big_block, other_block, 64, 64, x1::kPixelFormatT8, x1::kTextureImageEffectScript, &big, 10},
            {small_block, four_block, 32, 32, x1::kPixelFormatT4, x1::kTextureImageEffectScript, &small4, 20},
            {wide_block, wide_palette_block, 64, 16, x1::kPixelFormatT4, x1::kTextureImageEffectName, &wide4, 30},
            {tall_block, second_block, 32, 64, x1::kPixelFormatT8, x1::kTextureImageEffectScript, &tall, 40},
            {lone_block, four_block, 32, 32, x1::kPixelFormatT4, x1::kTextureImageIndexedGuess, &lone, 20},
            {lone_block, wide_palette_block, 32, 32, x1::kPixelFormatT4, x1::kTextureImageIndexedGuess, &lone, 30},
        };
        for (size_t i = 0; i < 6; i++) {
            const x1::TextureTwinImage &image = view.images[i];
            const Expected &e = expected[i];
            ZTEST_CHECK_EQ(image.window.base_block, e.block);
            ZTEST_CHECK_EQ(image.window.palette_block, e.palette);
            ZTEST_CHECK_EQ(image.width, e.width);
            ZTEST_CHECK_EQ(image.height, e.height);
            ZTEST_CHECK_EQ(image.window.pixel_format, e.format);
            ZTEST_CHECK_EQ(image.flags, e.flags);
            int wrong = 0;
            for (uint32_t n = 0; n < e.width * e.height && image.width == e.width && image.height == e.height; n++) {
                const uint8_t *p = image.rgba + n * 4;
                if (e.format == x1::kPixelFormatT8) {
                    uint8_t index = (*e.indices)[n];
                    wrong += p[0] != index || p[1] != e.green || p[2] != 255 - index || p[3] != 0x80;
                } else {
                    uint8_t index = ((*e.indices)[n / 2] >> ((n & 1) * 4)) & 15;
                    wrong += p[0] != index * 16 || p[1] != e.green || p[2] != 1 || p[3] != 0x40;
                }
            }
            ZTEST_CHECK_EQ(wrong, 0);
        }
    }

    /* Pairs that scripts of other files name: the lone picture gets its palette and is no
     * longer guessed. */
    ZTEST_CHECK(x1::build_effect_twin(file.data(), file.size(), {{11, 8}}, twin, report = {}, error));
    ZTEST_CHECK_EQ(report.images_from_scripts, 4);
    ZTEST_CHECK_EQ(report.images_guessed, 0);
    ZTEST_CHECK(x1::parse_texture_twin(twin.data(), twin.size(), view, error));
    ZTEST_CHECK_EQ(view.images.size(), 5);

    /* The lookup key covers the bytes up to the end chunk, and nothing behind it. */
    uint64_t lookup = x1::effect_lookup_key(file.data(), file.size());
    std::vector<uint8_t> padded = file;
    padded.resize(padded.size() + 0x800, 0xEE);
    ZTEST_CHECK(x1::effect_lookup_key(padded.data(), padded.size()) == lookup);
    uint64_t by_hand = 0xCBF29CE484222325ull;
    for (uint8_t byte : file)
        by_hand = (by_hand ^ byte) * 0x100000001B3ull;
    ZTEST_CHECK(lookup == by_hand);
    padded[0x50] ^= 1;
    ZTEST_CHECK(x1::effect_lookup_key(padded.data(), padded.size()) != lookup);
    ZTEST_CHECK(x1::effect_lookup_name(0x0123456789ABCDEFull) == "effect:0123456789abcdef");

    /* A file without images gives no twin. An image without a palette of its depth, and one
     * cut short, are reported. */
    std::vector<uint8_t> script_only = build_effect({chunks[0]});
    ZTEST_CHECK(x1::build_effect_twin(script_only.data(), script_only.size(), {}, twin, report = {}, error));
    ZTEST_CHECK(twin.empty());
    ZTEST_CHECK_EQ(report.images, 0);
    std::vector<TestChunk> broken = {chunks[1], chunks[2], chunks[7]};
    broken[1].data.resize(100);
    std::vector<uint8_t> broken_file = build_effect(broken);
    ZTEST_CHECK(x1::build_effect_twin(broken_file.data(), broken_file.size(), {}, twin, report = {}, error));
    ZTEST_CHECK(twin.empty());
    ZTEST_CHECK_EQ(report.failed.size(), 2);
    ZTEST_CHECK(!x1::build_effect_twin(file.data(), 0x30, {}, twin, report = {}, error));
}

int main() {
    /* A picture of 120 x 72 like the title's labels, at the start of the set, and a palette of
     * 256 colors behind the pages that the picture takes with its buffer width of 512 pixels.
     * Red is the low byte, alpha is on the 0..128 scale. */
    TestRect labels{120, 72, 8, 0, {}};
    for (uint32_t y = 0; y < 72; y++)
        for (uint32_t x = 0; x < 120; x++)
            labels.pixels.push_back(x | y << 8 | ((x + y) & 0xFF) << 16 | (x % 129) << 24);
    const uint32_t palette_block = 1024;
    TestRect colors{16, 16, 1, palette_block * 64, {}};
    for (uint32_t i = 0; i < 256; i++)
        colors.pixels.push_back(0);
    for (uint32_t i = 0; i < 256; i++)
        colors.pixels[x1::csm1_position(i)] = i | (255 - i) << 8 | 0x40u << 16 | 0x80u << 24;
    std::vector<uint8_t> file = build_xtx({labels, colors});

    const x1::TextureWindow windows[] = {
        {0, 8, x1::kPixelFormatCt32, x1::kTextureTwinNoPalette, 0, 0, 120, 72},
        {0, 8, x1::kPixelFormatCt32, x1::kTextureTwinNoPalette, 100, 54, 20, 18},
        {0, 8, x1::kPixelFormatT8, palette_block, 0, 0, 64, 32},
    };
    std::vector<uint8_t> twin;
    std::string error;
    ZTEST_CHECK(x1::build_texture_twin(file.data(), file.size(), windows, 3, twin, error));
    ZTEST_CHECK(error.empty());

    x1::TextureTwinView view;
    ZTEST_CHECK(x1::parse_texture_twin(twin.data(), twin.size(), view, error));
    ZTEST_CHECK_EQ(view.version, x1::kTextureTwinVersion);
    ZTEST_CHECK_EQ(view.images.size(), 3);
    uint8_t key[16];
    x1::content_key(file.data(), file.size(), key);
    ZTEST_CHECK(std::memcmp(key, view.content_key, 16) == 0);
    if (view.images.size() == 3) {
        const x1::TextureTwinImage &whole = view.images[0], &part = view.images[1], &indexed = view.images[2];
        ZTEST_CHECK_EQ(whole.width, 120);
        ZTEST_CHECK_EQ(whole.height, 72);
        ZTEST_CHECK_EQ(whole.window.base_block, 0);
        ZTEST_CHECK_EQ(whole.window.buffer_width, 8);
        ZTEST_CHECK_EQ(whole.window.pixel_format, x1::kPixelFormatCt32);
        ZTEST_CHECK_EQ(whole.window.palette_block, x1::kTextureTwinNoPalette);
        /* The 32-bit window gives back the upload: bytes R, G, B, A with alpha unchanged. */
        int wrong = 0;
        for (uint32_t y = 0; y < 72; y++) {
            for (uint32_t x = 0; x < 120; x++) {
                const uint8_t *p = whole.rgba + (static_cast<size_t>(y) * 120 + x) * 4;
                wrong += p[0] != x || p[1] != y || p[2] != ((x + y) & 0xFF) || p[3] != x % 129;
            }
        }
        ZTEST_CHECK_EQ(wrong, 0);
        /* A window inside the picture. */
        ZTEST_CHECK_EQ(part.window.x, 100);
        ZTEST_CHECK_EQ(part.window.y, 54);
        wrong = 0;
        for (uint32_t y = 0; y < 18; y++)
            for (uint32_t x = 0; x < 20; x++)
                wrong += std::memcmp(part.rgba + (static_cast<size_t>(y) * 20 + x) * 4,
                                     whole.rgba + (static_cast<size_t>(y + 54) * 120 + x + 100) * 4, 4) != 0;
        ZTEST_CHECK_EQ(wrong, 0);
        /* The indexed window is stored resolved: every pixel is a color of the palette. */
        ZTEST_CHECK_EQ(indexed.window.pixel_format, x1::kPixelFormatT8);
        ZTEST_CHECK_EQ(indexed.window.palette_block, palette_block);
        wrong = 0;
        for (size_t i = 0; i < 64 * 32; i++) {
            const uint8_t *p = indexed.rgba + i * 4;
            wrong += p[1] != 255 - p[0] || p[2] != 0x40 || p[3] != 0x80;
        }
        ZTEST_CHECK_EQ(wrong, 0);
    }

    /* The table of the game's sets names the title's labels. */
    const x1::TextureSetSpec *spec = x1::find_texture_set_spec("data\\yajima\\title_obj.xtx");
    ZTEST_CHECK(spec != nullptr && spec->window_count == 1);
    ZTEST_CHECK(x1::find_texture_set_spec("data\\absent.xtx") == nullptr);
    if (spec) {
        std::vector<uint8_t> title_twin;
        ZTEST_CHECK(
            x1::build_texture_twin(file.data(), file.size(), spec->windows, spec->window_count, title_twin, error));
        ZTEST_CHECK(x1::parse_texture_twin(title_twin.data(), title_twin.size(), view, error));
        ZTEST_CHECK(view.images.size() == 1 && view.images[0].width == 120 && view.images[0].height == 72);
    }

    /* Refusals: a file that is no texture set, a window outside the memory, an indexed window
     * without a palette, and damaged twins. */
    std::vector<uint8_t> bad = file;
    bad[0] = 'Y';
    ZTEST_CHECK(!x1::build_texture_twin(bad.data(), bad.size(), windows, 3, twin, error));
    ZTEST_CHECK(!error.empty());
    const x1::TextureWindow outside = {0x7FF, 8, x1::kPixelFormatCt32, x1::kTextureTwinNoPalette, 0, 0, 512, 512};
    ZTEST_CHECK(!x1::build_texture_twin(file.data(), file.size(), &outside, 1, twin, error));
    const x1::TextureWindow no_palette = {0, 8, x1::kPixelFormatT8, x1::kTextureTwinNoPalette, 0, 0, 16, 16};
    ZTEST_CHECK(!x1::build_texture_twin(file.data(), file.size(), &no_palette, 1, twin, error));
    ZTEST_CHECK(x1::build_texture_twin(file.data(), file.size(), windows, 3, twin, error));
    ZTEST_CHECK(!x1::parse_texture_twin(twin.data(), twin.size() - 1, view, error));
    bad = twin;
    bad[0] ^= 1;
    ZTEST_CHECK(!x1::parse_texture_twin(bad.data(), bad.size(), view, error));
    bad = twin;
    bad[4] = 9;
    ZTEST_CHECK(!x1::parse_texture_twin(bad.data(), bad.size(), view, error));
    bad = twin;
    put32(bad, 32 + 16, static_cast<uint32_t>(twin.size())); /* the first image's pixels start at the end */
    ZTEST_CHECK(!x1::parse_texture_twin(bad.data(), bad.size(), view, error));
    ZTEST_CHECK(view.images.empty());

    /* ---- A loaded set: which windows its uploads cover ---- */
    {
        x1::TextureSetSource source;
        ZTEST_CHECK(source.load_xtx(file.data(), file.size(), error));
        ZTEST_CHECK_EQ(source.uploads().size(), 2);
        ZTEST_CHECK(source.covers(windows[0]) && source.covers(windows[1]) && source.covers(windows[2]));
        x1::TextureWindow w = windows[0];
        w.base_block = 512; /* nothing was sent there */
        ZTEST_CHECK(!source.covers(w));
        w = windows[0];
        w.height = 200; /* below the picture */
        ZTEST_CHECK(!source.covers(w));
        w = windows[2];
        w.palette_block = 512; /* texels that are there, a palette that is not */
        ZTEST_CHECK(!source.covers(w));
        w = windows[0];
        w.width = 0;
        ZTEST_CHECK(!source.covers(w));
        /* A block with all texture registers at zero states one 32-bit texel at the base. */
        const x1::TextureWindow zero = {0, 0, x1::kPixelFormatCt32, x1::kTextureTwinNoPalette, 0, 0, 1, 1};
        uint8_t texel[4];
        ZTEST_CHECK(source.covers(zero) && source.decode(zero, texel));
        ZTEST_CHECK_EQ(texel[0] | texel[1] << 8 | texel[2] << 16, labels.pixels[0] & 0xFFFFFF);
    }

    /* ---- The order of the images of a set that models draw from ---- */
    {
        std::vector<x1::TextureWindow> list = {
            {0, 16, x1::kPixelFormatT8, 992, 768, 128, 128, 128},
            {0, 16, x1::kPixelFormatT8, 880, 0, 0, 256, 128},
            {0, 16, x1::kPixelFormatT8, 992, 768, 128, 128, 128}, /* a repeat */
            {0, 8, x1::kPixelFormatCt32, x1::kTextureTwinNoPalette, 256, 0, 128, 128},
            {0, 16, x1::kPixelFormatT8, 876, 0, 0, 256, 128}, /* the same texels, another palette */
        };
        x1::sort_texture_windows(list);
        ZTEST_CHECK_EQ(list.size(), 4);
        ZTEST_CHECK_EQ(list[0].pixel_format, x1::kPixelFormatCt32);
        ZTEST_CHECK(list[1].palette_block == 876 && list[2].palette_block == 880 && list[3].x == 768);
        ZTEST_CHECK_EQ(x1::find_texture_window(list, list[2]), 2);
        x1::TextureWindow absent = list[2];
        absent.palette_block = 881;
        ZTEST_CHECK_EQ(x1::find_texture_window(list, absent), -1);
    }

    /* ---- The default windows of a set without a model: an indexed sheet of one page with a
     * palette of 256 colors and one of 16 colors ---- */
    {
        x1::TextureMemory sheet_memory;
        for (uint32_t y = 0; y < 64; y++) {
            for (uint32_t x = 0; x < 128; x++) {
                x1::TexelPlace place = x1::place_t8(2, x, y);
                sheet_memory.words()[place.word] |= ((x * 3 + y * 5) & 0xFF) << place.shift;
            }
        }
        TestRect sheet{64, 32, 1, 0, std::vector<uint32_t>(64 * 32)};
        ZTEST_CHECK(sheet_memory.read_ct32(0, 1, 0, 0, 64, 32, sheet.pixels.data()));
        TestRect small{8, 2, 1, 1088 * 64, {}};
        for (uint32_t i = 0; i < 16; i++)
            small.pixels.push_back(0x80000000u | i * 0x101010u);
        colors.vram_offset = 1024 * 64;
        std::vector<uint8_t> sheet_file = build_xtx({sheet, colors, small});
        x1::TextureSetSource source;
        ZTEST_CHECK(source.load_xtx(sheet_file.data(), sheet_file.size(), error));
        std::vector<x1::TextureWindow> defaults;
        std::vector<uint32_t> flags;
        source.default_windows(defaults, flags);
        ZTEST_CHECK_EQ(defaults.size(), 5);
        ZTEST_CHECK_EQ(flags.size(), 5);
        if (defaults.size() == 5) {
            for (int i = 0; i < 3; i++) {
                ZTEST_CHECK_EQ(flags[i], x1::kTextureImageWholeUpload);
                ZTEST_CHECK_EQ(defaults[i].pixel_format, x1::kPixelFormatCt32);
            }
            ZTEST_CHECK(defaults[0].width == 64 && defaults[1].width == 16 && defaults[2].width == 8);
            ZTEST_CHECK_EQ(flags[3], x1::kTextureImageIndexedGuess);
            ZTEST_CHECK(defaults[3].pixel_format == x1::kPixelFormatT8 && defaults[3].buffer_width == 2 &&
                        defaults[3].width == 128 && defaults[3].height == 64 && defaults[3].palette_block == 1024);
            ZTEST_CHECK(defaults[4].pixel_format == x1::kPixelFormatT4 && defaults[4].width == 128 &&
                        defaults[4].height == 128 && defaults[4].palette_block == 1088);
            ZTEST_CHECK(x1::build_texture_twin(source, defaults.data(), flags.data(), defaults.size(), twin, error));
            ZTEST_CHECK(x1::parse_texture_twin(twin.data(), twin.size(), view, error));
            ZTEST_CHECK_EQ(view.images.size(), 5);
            if (view.images.size() == 5) {
                ZTEST_CHECK_EQ(view.images[3].flags, x1::kTextureImageIndexedGuess);
                ZTEST_CHECK_EQ(view.images[0].flags, x1::kTextureImageWholeUpload);
                const x1::TextureTwinImage &indexed = view.images[3];
                int wrong = 0;
                for (uint32_t y = 0; y < 64; y++) {
                    for (uint32_t x = 0; x < 128; x++) {
                        uint32_t i = (x * 3 + y * 5) & 0xFF;
                        const uint8_t *p = indexed.rgba + (static_cast<size_t>(y) * 128 + x) * 4;
                        wrong += p[0] != i || p[1] != 255 - i || p[2] != 0x40 || p[3] != 0x80;
                    }
                }
                ZTEST_CHECK_EQ(wrong, 0);
            }
        }
    }

    /* ---- An embedded set: an 8-bit image and its palette, each sent in its own format ---- */
    {
        std::vector<uint8_t> model(0x100, 0);
        std::memcpy(model.data(), "lex", 4);
        const size_t set_at = model.size();
        put32(model, 0x6C, static_cast<uint32_t>(set_at));
        std::vector<uint8_t> set(0x38, 0);
        put32(set, 0, 2);
        put32(set, 4, 0x30);
        std::memcpy(set.data() + 0x10, "props", 5);
        auto add_image = [&](int n, uint32_t width, uint32_t height, uint32_t format, uint32_t block,
                             const std::vector<uint8_t> &pixels) {
            size_t at = set.size();
            put32(set, 0x30 + n * 4, static_cast<uint32_t>(at));
            set.resize(at + 0x40 + 32, 0);
            put32(set, at, width);
            put32(set, at + 4, height);
            put32(set, at + 8, format);
            put32(set, at + 12, 2);
            put32(set, at + 16, block);
            put32(set, at + 20, static_cast<uint32_t>(32 + pixels.size()));
            std::memcpy(set.data() + at + 0x20, "image", 5);
            set.insert(set.end(), pixels.begin(), pixels.end());
        };
        std::vector<uint8_t> indices, palette_bytes(256 * 4);
        for (uint32_t y = 0; y < 16; y++)
            for (uint32_t x = 0; x < 32; x++)
                indices.push_back(static_cast<uint8_t>(x * 7 + y * 11));
        for (uint32_t i = 0; i < 256; i++) {
            size_t at = x1::csm1_position(i) * 4;
            palette_bytes[at] = static_cast<uint8_t>(i);
            palette_bytes[at + 1] = static_cast<uint8_t>(i ^ 0x55);
            palette_bytes[at + 2] = 0x20;
            palette_bytes[at + 3] = 0x80;
        }
        add_image(0, 32, 16, x1::kPixelFormatT8, 40, indices);
        add_image(1, 16, 16, x1::kPixelFormatCt32, 48, palette_bytes);
        model.insert(model.end(), set.begin(), set.end());
        model.resize(model.size() + 8, 0); /* padding behind the set is not part of it */

        size_t offset = 0, length = 0;
        ZTEST_CHECK(x1::embedded_set_span(model.data(), model.size(), offset, length));
        ZTEST_CHECK_EQ(offset, set_at);
        ZTEST_CHECK_EQ(length, set.size());
        x1::TextureSetSource source;
        ZTEST_CHECK(source.load_embedded(model.data() + offset, length, error));
        ZTEST_CHECK_EQ(source.uploads().size(), 2);
        uint8_t key[16];
        x1::content_key(set.data(), set.size(), key);
        ZTEST_CHECK(std::memcmp(key, source.content_key(), 16) == 0);
        const x1::TextureWindow image = {40, 2, x1::kPixelFormatT8, 48, 0, 0, 32, 16};
        ZTEST_CHECK(source.covers(image));
        x1::TextureWindow elsewhere = image;
        elsewhere.base_block = 0;
        ZTEST_CHECK(!source.covers(elsewhere));
        ZTEST_CHECK(x1::build_texture_twin(source, &image, nullptr, 1, twin, error));
        ZTEST_CHECK(x1::parse_texture_twin(twin.data(), twin.size(), view, error));
        ZTEST_CHECK(std::memcmp(view.content_key, key, 16) == 0);
        ZTEST_CHECK_EQ(view.images.size(), 1);
        if (view.images.size() == 1) {
            int wrong = 0;
            for (uint32_t n = 0; n < 32 * 16; n++) {
                const uint8_t *p = view.images[0].rgba + n * 4;
                wrong += p[0] != indices[n] || p[1] != (indices[n] ^ 0x55) || p[2] != 0x20 || p[3] != 0x80;
            }
            ZTEST_CHECK_EQ(wrong, 0);
        }
        /* A model without a set, and a set cut short. */
        put32(model, 0x6C, 0);
        ZTEST_CHECK(!x1::embedded_set_span(model.data(), model.size(), offset, length));
        put32(model, 0x6C, static_cast<uint32_t>(set_at));
        ZTEST_CHECK(!x1::embedded_set_span(model.data(), set_at + set.size() - 1, offset, length));
        ZTEST_CHECK(!source.load_embedded(set.data(), set.size() - 1, error));
    }

    test_effect_twin();

    /* ---- Cropped field monitor sheets (like fm8009.xtx, fm8020.xtx, fm8022.xtx) ---- */
    {
        /* A cropped sheet with only the top 256 x 66 CT32 upload (512 x 132 T8 texels) and
         * a 32 x 112 CT32 upload at block 512 carrying an empty palette at 0x380 and a
         * non-zero palette at 0x384 (matching fm8020.xtx / fm8022.xtx). */
        x1::TextureMemory mem;
        /* Write index 7 at T8 (10, 12) (inside the 256 x 66 CT32 upload). */
        x1::TexelPlace p = x1::place_t8(8, 10, 12);
        mem.words()[p.word] |= 7u << p.shift;
        /* Put a color at palette index 7 of palette block 0x384 (index 0 stays transparent black). */
        uint32_t pal[256] = {};
        pal[x1::csm1_position(7)] = 0x80332211u;
        ZTEST_CHECK(mem.write_rect_ct32(0x384 * 64, 1, 16, 16, pal));

        TestRect top{256, 66, 4, 0, std::vector<uint32_t>(256 * 66)};
        TestRect strip{32, 112, 4, 512 * 64, std::vector<uint32_t>(32 * 112)};
        ZTEST_CHECK(mem.read_ct32(0, 4, 0, 0, 256, 66, top.pixels.data()));
        ZTEST_CHECK(mem.read_ct32(512, 4, 0, 0, 32, 112, strip.pixels.data()));
        std::vector<uint8_t> cropped = build_xtx({top, strip});

        x1::TextureSetSource source;
        ZTEST_CHECK(source.load_xtx(cropped.data(), cropped.size(), error));
        std::vector<x1::TextureWindow> mon_windows;
        ZTEST_CHECK(x1::monitor_sheet_windows(source, "data\\texture\\fm8020.xtx", mon_windows));
        ZTEST_CHECK_EQ(mon_windows.size(), 1);
        if (mon_windows.size() == 1) {
            const x1::TextureWindow &w = mon_windows[0];
            ZTEST_CHECK_EQ(w.base_block, 0);
            ZTEST_CHECK_EQ(w.buffer_width, 8);
            ZTEST_CHECK_EQ(w.pixel_format, x1::kPixelFormatT8);
            ZTEST_CHECK_EQ(w.palette_block, 0x384);
            ZTEST_CHECK_EQ(w.width, 512);
            ZTEST_CHECK_EQ(w.height, 448);
            ZTEST_CHECK(!source.covers(w));
            ZTEST_CHECK(source.covers_partial(w));
            std::vector<uint8_t> mon_twin;
            ZTEST_CHECK(x1::build_texture_twin(source, mon_windows.data(), nullptr, mon_windows.size(), mon_twin, error));
            x1::TextureTwinView mon_view;
            ZTEST_CHECK(x1::parse_texture_twin(mon_twin.data(), mon_twin.size(), mon_view, error));
            ZTEST_CHECK_EQ(mon_view.images.size(), 1);
            if (mon_view.images.size() == 1) {
                const uint8_t *written_px = mon_view.images[0].rgba + (12 * 512 + 10) * 4;
                const uint8_t *unwritten_px = mon_view.images[0].rgba + (400 * 512 + 400) * 4;
                ZTEST_CHECK(written_px[0] == 0x11 && written_px[1] == 0x22 && written_px[2] == 0x33 &&
                            written_px[3] == 0x80);
                ZTEST_CHECK(unwritten_px[0] == 0 && unwritten_px[1] == 0 && unwritten_px[2] == 0 &&
                            unwritten_px[3] == 0);
            }
        }

        /* A palette-only file with no sheet texels written must not match monitor_sheet_windows. */
        TestRect pal_only{16, 16, 1, 0x380 * 64, std::vector<uint32_t>(pal, pal + 256)};
        std::vector<uint8_t> no_pixels = build_xtx({pal_only});
        ZTEST_CHECK(source.load_xtx(no_pixels.data(), no_pixels.size(), error));
        ZTEST_CHECK(!x1::monitor_sheet_windows(source, "data\\texture\\fm8099.xtx", mon_windows));
        ZTEST_CHECK(mon_windows.empty());
    }

    ZTEST_END();
}
