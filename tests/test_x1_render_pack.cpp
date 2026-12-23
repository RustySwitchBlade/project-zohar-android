/* The render pack: a synthetic disc with two fonts is converted, and the twins are built from
 * its main pack and found by content key and by game path. Then a main pack with synthetic
 * texture sets and models: the pairing of models with sets, the windows a set gets from its
 * models, the image indices in the model twins, a window that its set does not cover, an
 * embedded set and a set without a model. Then an effect file whose script pairs a model chunk
 * with a set chunk of another name, and a normal whose words the host cannot read. */
#include "conversion.h"
#include "x1_convert.h"
#include "x1_font_twin.h"
#include "x1_gsmem.h"
#include "x1_lex.h"
#include "x1_model_twin.h"
#include "x1_texture_twin.h"
#include "zohar/zfs.h"
#include "ztest.h"

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

static void write_file(const std::filesystem::path &path, const std::vector<uint8_t> &data) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
}

static void file_record(std::vector<uint8_t> &d, const char *name, uint32_t sector, uint32_t stored) {
    d.push_back(static_cast<uint8_t>(1 + std::strlen(name)));
    d.insert(d.end(), name, name + std::strlen(name));
    for (int i = 0; i < 3; i++)
        d.push_back(static_cast<uint8_t>(sector >> (8 * i)));
    for (int i = 0; i < 4; i++)
        d.push_back(static_cast<uint8_t>(stored >> (8 * i)));
}

struct Group {
    std::vector<uint8_t> directory, data;
    uint32_t next_sector = 1;
    void add(const char *name, const std::vector<uint8_t> &stored) {
        file_record(directory, name, next_sector, static_cast<uint32_t>(stored.size()));
        size_t at = data.size();
        data.resize(at + (stored.size() + 2047) / 2048 * 2048, 0);
        std::memcpy(&data[at], stored.data(), stored.size());
        next_sector += static_cast<uint32_t>((stored.size() + 2047) / 2048);
    }
    void write(const std::filesystem::path &dir, int group) {
        directory.push_back(0);
        directory.resize(2048, 0);
        write_file(dir / ("ARCHIVE." + std::to_string(group) + "0"), directory);
        write_file(dir / ("ARCHIVE." + std::to_string(group) + "1"), data);
    }
    Group() { directory.push_back(1); }
};

/* A font whose cell n is filled with one level that depends on n and the seed. */
static std::vector<uint8_t> synthetic_font(uint32_t seed) {
    std::vector<uint8_t> sheets[x1::kFontSheetCount];
    for (auto &sheet : sheets)
        sheet.assign(static_cast<size_t>(x1::kFontSheetWidth) * x1::kFontSheetHeight, 0);
    for (uint32_t cell = 0; cell < 4096; cell++)
        for (uint32_t y = 0; y < 24; y++)
            for (uint32_t x = 0; x < 20; x++)
                sheets[cell >> 10][static_cast<size_t>(((cell >> 5) & 31) * 24 + y) * 640 + (cell & 31) * 20 + x] =
                    static_cast<uint8_t>((cell + seed + (x == y)) % 4 * 85);
    uint8_t widths[512];
    for (int i = 0; i < 512; i++)
        widths[i] = static_cast<uint8_t>(i + seed);
    return x1::encode_font_file(sheets, widths);
}

static void put16(std::vector<uint8_t> &d, size_t at, uint32_t v) {
    d[at] = static_cast<uint8_t>(v);
    d[at + 1] = static_cast<uint8_t>(v >> 8);
}
static void put32(std::vector<uint8_t> &d, size_t at, uint32_t v) {
    put16(d, at, v & 0xFFFF);
    put16(d, at + 2, v >> 16);
}
static void put64(std::vector<uint8_t> &d, size_t at, uint64_t v) {
    put32(d, at, static_cast<uint32_t>(v));
    put32(d, at + 4, static_cast<uint32_t>(v >> 32));
}
static void putf(std::vector<uint8_t> &d, size_t at, float f) {
    uint32_t bits;
    std::memcpy(&bits, &f, 4);
    put32(d, at, bits);
}

struct TestRect {
    uint32_t width, height, buffer_width, block;
    std::vector<uint32_t> pixels;
};

/* A texture set file. */
static std::vector<uint8_t> synthetic_set(const std::vector<TestRect> &rects) {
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
        put32(d, e + 8, r.block * 64);
        put32(d, e + 12, quadwords);
        put32(d, e + 16, static_cast<uint32_t>(at));
        put32(d, at + 12, 0x50000000u | (quadwords - 1));
        put32(d, at + 16, 0x8000u | (r.width * r.height / 4));
        put32(d, at + 20, 2u << 26);
        for (size_t p = 0; p < r.pixels.size(); p++)
            put32(d, at + 32 + p * 4, r.pixels[p]);
    }
    put32(d, 4, static_cast<uint32_t>(d.size()));
    return d;
}

/* The index that the test sheet has at a texel, and the color a test palette gives it. */
static uint32_t sheet_index(uint32_t x, uint32_t y) {
    return (x * 3 + y * 5) & 0xFF;
}
static uint32_t palette_color(uint32_t index, uint32_t seed) {
    return index | ((index + seed) & 0xFF) << 8 | 0x40u << 16 | 0x80u << 24;
}

/* One page of 8-bit indices, 128 x 64, as the 32-bit rectangle that uploads it, and a palette
 * of 256 colors at block 32. */
static std::vector<uint8_t> synthetic_sheet(uint32_t seed) {
    x1::TextureMemory memory;
    for (uint32_t y = 0; y < 64; y++) {
        for (uint32_t x = 0; x < 128; x++) {
            x1::TexelPlace place = x1::place_t8(2, x, y);
            memory.words()[place.word] |= sheet_index(x, y) << place.shift;
        }
    }
    TestRect sheet{64, 32, 1, 0, std::vector<uint32_t>(64 * 32)};
    memory.read_ct32(0, 1, 0, 0, 64, 32, sheet.pixels.data());
    TestRect colors{16, 16, 1, 32, std::vector<uint32_t>(256)};
    for (uint32_t i = 0; i < 256; i++)
        colors.pixels[x1::csm1_position(i)] = palette_color(i, seed);
    return synthetic_set({sheet, colors});
}

struct TestBlock {
    const char *name;
    x1::LexTex0 tex0;
    x1::LexClamp clamp;
};

/* A rigid model of one part whose blocks are one textured strip of three vertices each, with
 * an optional embedded texture set behind the blocks. With wide_normal the normal of the first
 * vertex has the words of eve107.esd, 0xFFC00000 in every lane. */
static std::vector<uint8_t> synthetic_model(const std::vector<TestBlock> &blocks,
                                            const std::vector<uint8_t> *embedded_set = nullptr,
                                            bool wide_normal = false) {
    size_t matrix_start = (0xB0 + blocks.size() * 4 + 15) & ~size_t{15};
    std::vector<uint8_t> f(matrix_start + 2 * 64, 0);
    std::memcpy(f.data(), "lex", 4);
    put32(f, 0x04, 0x59432B39);
    putf(f, 0x08, 0.16f);
    std::memcpy(f.data() + 0x10, "/model", 6);
    f[0x3F] = embedded_set ? 0 : 1;
    put32(f, 0x40, 1);
    put32(f, 0x44, static_cast<uint32_t>(blocks.size()));
    for (int i = 0; i < 4; i++)
        put32(f, 0x50 + i * 4, static_cast<uint32_t>(matrix_start + (i < 2 ? i : 2) * 64));
    put32(f, 0x60, static_cast<uint32_t>(matrix_start));
    for (uint32_t m = 0; m < 2; m++)
        for (int d = 0; d < 4; d++)
            putf(f, matrix_start + m * 64 + d * 20, 1.0f);
    for (size_t i = 0; i < blocks.size(); i++) {
        std::vector<uint8_t> stream;
        auto word = [&](uint32_t v) {
            stream.resize(stream.size() + 4);
            put32(stream, stream.size() - 4, v);
        };
        auto floats = [&](int count, float start) {
            for (int k = 0; k < count; k++) {
                float value = start + 0.25f * static_cast<float>(k);
                uint32_t bits;
                std::memcpy(&bits, &value, 4);
                word(bits);
            }
        };
        word(0x01000101);                       /* the write cycle */
        word(0x6C000000u | 7u << 16 | 0x8000u); /* header, positions and normals */
        for (uint32_t v : {0x8003u, 1u, 0u, 0u})
            word(v);
        floats(12, 1.0f);
        floats(12, 5.0f);
        if (wide_normal)
            for (size_t k = 0; k < 3; k++)
                put32(stream, stream.size() - 48 + k * 4, 0xFFC00000u);
        word(0x6C000000u | 3u << 16 | 0x8000u | 7u); /* colors */
        floats(12, 9.0f);
        word(0x17000000); /* run the program */
        while (stream.size() % 16)
            word(0);
        size_t start = f.size();
        put32(f, 0xB0 + i * 4, static_cast<uint32_t>(start));
        f.resize(start + 0x190, 0);
        std::memcpy(f.data() + start, blocks[i].name, std::strlen(blocks[i].name));
        put32(f, start + 0x24, 0x190);
        put32(f, start + 0x28, static_cast<uint32_t>(stream.size()));
        f[start + 0x30] = 1;
        put32(f, start + 0xA0, 0xFFFFFFFFu);
        put64(f, start + 0xB0, 0x3000400000008000ull | (uint64_t{0x1C} << 47));
        put64(f, start + 0xB8, 0x412);
        put32(f, start + 0xC0, 0x81); /* textured, float layout */
        putf(f, start + 0xC4, 1.0f);
        put64(f, start + 0x120, x1::lex_encode_tex0(blocks[i].tex0));
        put64(f, start + 0x128, 0x60);
        put64(f, start + 0x130, x1::lex_encode_clamp(blocks[i].clamp));
        std::memcpy(f.data() + start + 0x170, "phong1", 6);
        f.insert(f.end(), stream.begin(), stream.end());
    }
    if (embedded_set) {
        put32(f, 0x6C, static_cast<uint32_t>(f.size()));
        f.insert(f.end(), embedded_set->begin(), embedded_set->end());
        f.resize((f.size() + 15) & ~size_t{15}, 0);
    } else {
        const char trailer[16] = "MagicCarpetCome";
        f.insert(f.end(), trailer, trailer + 16);
    }
    return f;
}

/* An embedded set: an 8-bit image of 32 x 16 at block 40 and its palette at block 48. */
static std::vector<uint8_t> synthetic_embedded_set() {
    std::vector<uint8_t> set(0x38, 0);
    put32(set, 0, 2);
    put32(set, 4, 0x30);
    std::memcpy(set.data() + 0x10, "prop", 4);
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
        put32(set, at + 0x40 + 12, 0x50000000u);
        put32(set, at + 0x40 + 20, 2u << 26);
        set.insert(set.end(), pixels.begin(), pixels.end());
    };
    std::vector<uint8_t> indices, colors(256 * 4);
    for (uint32_t y = 0; y < 16; y++)
        for (uint32_t x = 0; x < 32; x++)
            indices.push_back(static_cast<uint8_t>(sheet_index(x, y)));
    for (uint32_t i = 0; i < 256; i++)
        put32(colors, x1::csm1_position(i) * 4, palette_color(i, 77));
    add_image(0, 32, 16, x1::kPixelFormatT8, 40, indices);
    add_image(1, 16, 16, x1::kPixelFormatCt32, 48, colors);
    return set;
}

static bool read_twin(ZpkPack *pack, const std::string &path, std::vector<uint8_t> &twin, uint8_t key[16]) {
    int64_t index = zpk_find(pack, (std::string(x1::kTwinPathPrefix) + path).c_str(), 0);
    ZpkEntryInfo info;
    if (index < 0 || zpk_entry_info(pack, static_cast<uint64_t>(index), &info) != Z_OK || info.size != 16 ||
        zpk_read(pack, static_cast<uint64_t>(index), 0, key, 16) != Z_OK)
        return false;
    index = zpk_find(pack, x1::twin_entry_name(key).c_str(), 0);
    if (index < 0 || zpk_entry_info(pack, static_cast<uint64_t>(index), &info) != Z_OK)
        return false;
    twin.resize(static_cast<size_t>(info.size));
    return zpk_read(pack, static_cast<uint64_t>(index), 0, twin.data(), twin.size()) == Z_OK;
}

static std::vector<uint8_t> read_file(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

/* A background container of the shooting game (NBGL, version 1): names, offsets, entries. */
static std::vector<uint8_t> synthetic_link(const std::vector<std::pair<std::string, std::vector<uint8_t>>> &entries) {
    const size_t count = entries.size();
    const size_t table = 0x20 + 0x20 * count;
    size_t at = (table + 4 * count + 15) & ~static_cast<size_t>(15);
    std::vector<uint8_t> link(at, 0);
    std::memcpy(link.data(), "NBGL", 4);
    put32(link, 0x04, 0x20);
    put32(link, 0x08, static_cast<uint32_t>(table));
    put32(link, 0x10, 1);
    put32(link, 0x14, static_cast<uint32_t>(count));
    for (size_t i = 0; i < count; i++) {
        std::memcpy(link.data() + 0x20 + 0x20 * i, entries[i].first.c_str(), entries[i].first.size());
        put32(link, table + 4 * i, static_cast<uint32_t>(link.size()));
        link.insert(link.end(), entries[i].second.begin(), entries[i].second.end());
        /* Every entry is padded with zeros to 0x800 bytes. */
        link.resize((link.size() + 0x7FF) & ~static_cast<size_t>(0x7FF), 0);
    }
    return link;
}

static void test_link_containers(const std::filesystem::path &dir) {
    ZTEST_CHECK(x1::is_link_model_file("data\\nisimori\\town.rbg"));
    ZTEST_CHECK(x1::is_link_model_file("DATA\\NISIMORI\\VS1.RBG"));
    ZTEST_CHECK(!x1::is_link_model_file("data\\nisimori\\select.bxx"));
    ZTEST_CHECK(!x1::is_link_model_file("data\\robo\\town.rbg"));

    const x1::LexTex0 sheet_tex0 = {0, 2, x1::kPixelFormatT8, 7, 6, 1, 0, 32, 0, 0, 0, 1};
    const x1::LexClamp body_clamp = {2, 2, 0, 63, 0, 31};
    const std::vector<uint8_t> set_a = synthetic_sheet(3), set_c = synthetic_sheet(9);
    const std::vector<uint8_t> model = synthetic_model({{"floor", sheet_tex0, body_clamp}});
    /* "b.lex" has no set of its name: the game draws it with the first .xtx entry, "a.xtx". */
    const std::vector<uint8_t> link =
        synthetic_link({{"a.lex", model}, {"b.lex", model}, {"a.xtx", set_a}, {"c.xtx", set_c}});

    std::vector<x1::LinkEntry> entries;
    ZTEST_CHECK(x1::link_entries(link.data(), link.size(), entries));
    ZTEST_CHECK_EQ(entries.size(), 4);
    if (entries.size() == 4) {
        ZTEST_CHECK(entries[0].name == "a.lex" && entries[3].name == "c.xtx");
        ZTEST_CHECK(std::memcmp(link.data() + entries[2].offset, set_a.data(), set_a.size()) == 0);
        ZTEST_CHECK(entries[2].length >= set_a.size() && entries[2].offset + entries[2].length == entries[3].offset);
        ZTEST_CHECK_EQ(entries[3].offset + entries[3].length, link.size());
    }
    std::vector<uint8_t> broken = link;
    put32(broken, 0x14, 1000); /* more names than the file holds */
    ZTEST_CHECK(!x1::link_entries(broken.data(), broken.size(), entries));
    broken = link;
    put32(broken, 0x20 + 0x20 * 4, static_cast<uint32_t>(link.size())); /* an entry at the end of the file */
    ZTEST_CHECK(!x1::link_entries(broken.data(), broken.size(), entries));

    std::string main_path = (dir / "links.zpk").string();
    ZpkWriter *w = zpk_writer_create(main_path.c_str(), ZPK_KIND_MAIN, nullptr, 3);
    zpk_writer_add(w, "data\\nisimori\\town.rbg", link.data(), link.size(), 0, 0);
    ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);
    std::filesystem::create_directories(dir / "links");
    x1::ConvertOptions options;
    options.output_dir = (dir / "links").string();
    x1::RenderPackReport r;
    ZTEST_CHECK_EQ(x1::build_render_pack(main_path, options, r), Z_OK);
    ZTEST_CHECK_EQ(r.link_files, 1);
    ZTEST_CHECK_EQ(r.link_models, 2);
    ZTEST_CHECK_EQ(r.link_sets, 2);
    ZTEST_CHECK_EQ(r.models, 2);
    ZTEST_CHECK_EQ(r.texture_set_twins, 2);
    ZTEST_CHECK(r.uncovered.empty());
    ZTEST_CHECK(r.notes.empty());

    int error = 0;
    ZpkPack *pack = zpk_open(r.pack_path.c_str(), &error);
    ZTEST_CHECK(pack != nullptr);
    if (!pack)
        return;
    std::vector<uint8_t> bytes;
    uint8_t key[16], set_key[16];
    /* The set entry is keyed by its bytes without the container's padding. */
    x1::content_key(set_a.data(), set_a.size(), set_key);
    ZTEST_CHECK(read_twin(pack, "data\\nisimori\\town.rbg#2", bytes, key));
    ZTEST_CHECK(std::memcmp(key, set_key, 16) == 0);
    ZTEST_CHECK(read_twin(pack, "data\\nisimori\\town.rbg#3", bytes, key));
    /* Both models are bound to a.xtx: one by its name, one as the first set. */
    const char *const models[] = {"data\\nisimori\\town.rbg#0", "data\\nisimori\\town.rbg#1"};
    for (const char *path : models) {
        ZTEST_CHECK(read_twin(pack, path, bytes, key));
        x1::ModelTwin twin;
        std::string why;
        ZTEST_CHECK(x1::parse_model_twin(bytes.data(), bytes.size(), twin, why));
        bool bound = false;
        for (const x1::ModelTwinBinding &b : twin.bindings)
            bound |= std::memcmp(b.set_key, set_key, 16) == 0;
        ZTEST_CHECK(bound);
    }
    zpk_close(pack);
}

/* Texture sets and models: pairing, windows, image indices. */
/* An effect file: a file header, the chunks and an end chunk (formats/effects.md). */
struct TestChunk {
    uint32_t kind, id;
    const char *name;
    const std::vector<uint8_t> *data;
};
static std::vector<uint8_t> synthetic_effect(const std::vector<TestChunk> &chunks) {
    std::vector<uint8_t> d(0x40, 0);
    put16(d, 8, 1);
    for (const TestChunk &c : chunks) {
        size_t at = d.size(), bytes = 0x40 + (c.data->size() + 63) / 64 * 64;
        d.resize(at + bytes, 0);
        put32(d, at, static_cast<uint32_t>(bytes));
        put32(d, at + 4, static_cast<uint32_t>(c.data->size()));
        put16(d, at + 8, c.kind);
        put16(d, at + 10, c.id);
        std::memcpy(d.data() + at + 0x14, c.name, std::strlen(c.name));
        std::memcpy(d.data() + at + 0x40, c.data->data(), c.data->size());
    }
    d.resize(d.size() + 0x40, 0);
    put32(d, 0, static_cast<uint32_t>(d.size()));
    return d;
}

/* A script table whose program starts one scheduler with one emitter whose image animation
 * records name the given pairs of references (laid out as in test_x1_texture_twin.cpp). */
static std::vector<uint8_t> synthetic_script(const std::vector<std::pair<uint16_t, uint16_t>> &records) {
    std::vector<uint16_t> t = {3, 6, 0xFFFF, 8, 0xFFFF, 1, 0xFFFF, 0};
    t.insert(t.end(), {60, 16, 54, 52, 0xFFFF, 4, 0, 0});
    t.insert(t.end(), {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0, 26, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF});
    t.insert(t.end(), {0, 30, 38, 0xFFFF, 1, 0, 0x400, 0x400, 0xFFFF, 0, 1, 0});
    t.insert(t.end(), {44, 0xFFFF, 0, 0, 0, 0});
    t.insert(t.end(), {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 54});
    for (const auto &r : records)
        t.insert(t.end(), {10, r.first, r.second, 0x00FF});
    t.insert(t.end(), {0x400, 0, 0xFFFE});
    std::vector<uint8_t> d(t.size() * 2);
    for (size_t i = 0; i < t.size(); i++)
        put16(d, i * 2, t[i]);
    return d;
}

/* The model chunks of an effect file: the game draws a model particle with the set chunk that
 * its image animation record names, whatever the names (etem45.esd draws swkake03.lex with
 * swkake01.xtx). A model no script names keeps the set of its own name. A normal word that
 * the host reads as a NaN becomes the console's number times 2^-32. */
static void test_effect_models(const std::filesystem::path &dir) {
    const x1::LexTex0 sheet_tex0 = {0, 2, x1::kPixelFormatT8, 7, 6, 1, 0, 32, 0, 0, 0, 1};
    const x1::LexClamp body_clamp = {2, 2, 0, 63, 0, 31};
    const std::vector<uint8_t> blade = synthetic_model({{"blade", sheet_tex0, body_clamp}}, nullptr, true);
    const std::vector<uint8_t> lone = synthetic_model({{"lone", sheet_tex0, body_clamp}});
    const std::vector<uint8_t> shared_set = synthetic_sheet(4), lone_set = synthetic_sheet(6);
    /* The set of the blade's own name holds one 32-bit picture far from the blade's window. */
    const std::vector<uint8_t> own_set = synthetic_set({TestRect{8, 8, 1, 200, std::vector<uint32_t>(64, 0x80FFFFFFu)}});
    const std::vector<uint8_t> script = synthetic_script({{0x2001, 0x2003}});
    const std::vector<uint8_t> file = synthetic_effect({{5, 0, "fx.esd", &script},
                                                        {6, 1, "fx\\blade.lex", &blade},
                                                        {6, 6, "fx\\lone.lex", &lone},
                                                        {9, 2, "fx\\blade.xtx", &own_set},
                                                        {9, 3, "fx\\shared.xtx", &shared_set},
                                                        {9, 7, "fx\\lone.xtx", &lone_set}});
    ZTEST_CHECK(x1::is_effect_file(file.data(), file.size()));

    /* The references with the model, and the entries they find. */
    std::vector<x1::EffectReference> references;
    x1::effect_script_references(file.data(), file.size(), references);
    ZTEST_CHECK(references.empty());
    x1::effect_script_references(file.data(), file.size(), references, true);
    ZTEST_CHECK(references.size() == 1 && references[0].image == 0x2001 && references[0].palette == 0x2003);
    std::vector<x1::EffectChunkEntry> entries;
    x1::effect_registered_chunks(file.data(), file.size(), entries);
    ZTEST_CHECK_EQ(entries.size(), 6);
    const x1::EffectChunkEntry *model = x1::effect_find_entry(entries, 0x2001);
    const x1::EffectChunkEntry *set = x1::effect_find_entry(entries, 0x2003);
    ZTEST_CHECK(model && model->kind == x1::kEffectChunkModel && set && set->kind == x1::kEffectChunkTextures);
    ZTEST_CHECK(x1::effect_find_entry(entries, 0x2009) == nullptr);

    std::string main_path = (dir / "effects.zpk").string();
    ZpkWriter *w = zpk_writer_create(main_path.c_str(), ZPK_KIND_MAIN, nullptr, 3);
    ZTEST_CHECK_EQ(zpk_writer_add(w, "data\\simajiri\\esd\\fx.esd", file.data(), file.size(), 0, 0), Z_OK);
    ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);
    std::filesystem::create_directories(dir / "effects");
    x1::ConvertOptions options;
    options.output_dir = (dir / "effects").string();
    x1::RenderPackReport r;
    ZTEST_CHECK_EQ(x1::build_render_pack(main_path, options, r), Z_OK);
    for (const std::string &note : r.notes)
        fprintf(stderr, "note: %s\n", note.c_str());
    ZTEST_CHECK(r.notes.empty());
    ZTEST_CHECK_EQ(r.effect_models, 2);
    ZTEST_CHECK_EQ(r.effect_models_by_record, 1);
    ZTEST_CHECK_EQ(r.effect_record_pairs, 1);
    ZTEST_CHECK_EQ(r.effect_record_refused, 0);
    ZTEST_CHECK_EQ(r.models_by_pairing[x1::kPairingEffectRecord], 1);
    ZTEST_CHECK_EQ(r.models_by_pairing[x1::kPairingSameName], 1);
    ZTEST_CHECK(r.unpaired.empty());
    ZTEST_CHECK(r.uncovered.empty());
    ZTEST_CHECK_EQ(r.windows, 2);
    ZTEST_CHECK_EQ(r.windows_resolved, 2);

    std::vector<x1::EffectModelChunk> chunks;
    x1::effect_model_chunks(file.data(), file.size(), chunks);
    const uint64_t lookup = x1::effect_lookup_key(file.data(), file.size());
    ZTEST_CHECK_EQ(chunks.size(), 5);
    if (chunks.size() != 5)
        return;
    int error = 0;
    ZpkPack *pack = zpk_open(r.pack_path.c_str(), &error);
    ZTEST_CHECK(pack != nullptr);
    if (!pack)
        return;
    std::vector<uint8_t> bytes;
    uint8_t key[16], shared_key[16], lone_key[16];
    x1::content_key(shared_set.data(), shared_set.size(), shared_key);
    x1::content_key(lone_set.data(), lone_set.size(), lone_key);
    std::string why;
    x1::ModelTwin twin;
    ZTEST_CHECK(read_twin(pack, x1::effect_chunk_path(lookup, chunks[0].offset), bytes, key));
    ZTEST_CHECK(x1::parse_model_twin(bytes.data(), bytes.size(), twin, why));
    ZTEST_CHECK_EQ(twin.bindings.size(), 1);
    if (twin.bindings.size() == 1 && twin.materials.size() == 1) {
        ZTEST_CHECK(std::memcmp(twin.bindings[0].set_key, shared_key, 16) == 0);
        ZTEST_CHECK_EQ(twin.bindings[0].pairing, x1::kPairingEffectRecord);
        ZTEST_CHECK_EQ(twin.materials[0].texture.status, x1::kModelTextureResolved);
    }
    /* The wide normal: -1.5 2^128 in every lane on the console, -1.5 2^96 here. The others are
     * as the file has them. */
    ZTEST_CHECK_EQ(twin.normals.size(), 9);
    if (twin.normals.size() == 9) {
        for (int k = 0; k < 3; k++)
            ZTEST_CHECK(twin.normals[k] == -0x1.8p96f);
        ZTEST_CHECK(twin.normals[3] == 6.0f && twin.normals[8] == 7.5f);
    }
    ZTEST_CHECK(read_twin(pack, x1::effect_chunk_path(lookup, chunks[1].offset), bytes, key));
    ZTEST_CHECK(x1::parse_model_twin(bytes.data(), bytes.size(), twin, why));
    ZTEST_CHECK(twin.bindings.size() == 1 && std::memcmp(twin.bindings[0].set_key, lone_key, 16) == 0 &&
                twin.bindings[0].pairing == x1::kPairingSameName);
    zpk_close(pack);
}

static void test_sets_and_models(const std::filesystem::path &dir) {
    /* The pairing rules by name. */
    {
        std::map<std::string, std::string> sets = {
            {"data\\m\\hero.xtx", "data\\m\\Hero.xtx"},
            {"data\\m\\her.xtx", "data\\m\\her.xtx"},
            {"data\\other\\hero_h.xtx", "data\\other\\hero_h.xtx"},
        };
        x1::ModelSetPairing p = x1::pair_model_with_set("data\\m\\HERO.lex", false, sets);
        ZTEST_CHECK(p.kind == x1::kPairingSameName && p.set_path == "data\\m\\Hero.xtx");
        p = x1::pair_model_with_set("data\\m\\hero_face.lex", false, sets);
        ZTEST_CHECK(p.kind == x1::kPairingBody && p.set_path == "data\\m\\Hero.xtx");
        p = x1::pair_model_with_set("data\\m\\hero_h_face.lex", false, sets);
        ZTEST_CHECK(p.kind == x1::kPairingPrefix && p.set_path == "data\\m\\Hero.xtx"); /* the longest prefix */
        p = x1::pair_model_with_set("data\\m\\herald.lex", false, sets);
        ZTEST_CHECK(p.kind == x1::kPairingPrefix && p.set_path == "data\\m\\her.xtx");
        p = x1::pair_model_with_set("data\\m\\he.lex", false, sets);
        ZTEST_CHECK(p.kind == x1::kPairingNone && p.set_path.empty());
        p = x1::pair_model_with_set("data\\n\\hero.lex", false, sets); /* another directory */
        ZTEST_CHECK_EQ(p.kind, x1::kPairingNone);
        p = x1::pair_model_with_set("data\\m\\hero.lex", true, sets);
        ZTEST_CHECK(p.kind == x1::kPairingEmbedded && p.set_path == "data\\m\\hero.lex#set");
    }
    /* The costume sets of a face, by the game's resource tables. */
    {
        std::map<std::string, std::string> sets = {
            {"data\\char\\ppl\\commi.xtx", "data\\char\\ppl\\COMMI.xtx"},
            {"data\\char\\ppl\\commi4.xtx", "data\\char\\ppl\\commi4.xtx"},
            {"data\\char\\ppl\\eng_off.xtx", "data\\char\\ppl\\Eng_Off.xtx"},
            {"data\\char\\ppl\\ass_m1.xtx", "data\\char\\ppl\\ass_m1.xtx"},
            {"data\\char\\pc\\shion1_h.xtx", "data\\char\\pc\\shion1_h.xtx"},
            {"data\\char\\pc\\shion4_h.xtx", "data\\char\\pc\\shion4_h.xtx"},
            {"data\\char\\npc\\albelt1.xtx", "data\\char\\npc\\albelt1.xtx"},
        };
        /* commi_face goes with the engineer's body, not with commi4, which has a face of its
         * own that also serves ass_m1. */
        std::vector<std::string> found = x1::face_body_sets("data\\char\\ppl\\Commi_face.lex", sets);
        ZTEST_CHECK(found == std::vector<std::string>({"data\\char\\ppl\\Eng_Off.xtx"}));
        found = x1::face_body_sets("data\\char\\ppl\\commi4_face.lex", sets);
        ZTEST_CHECK(found == std::vector<std::string>({"data\\char\\ppl\\ass_m1.xtx"}));
        /* Two of the six costumes exist here. */
        found = x1::face_body_sets("data\\char\\pc\\shion_h_face.lex", sets);
        ZTEST_CHECK(found ==
                    std::vector<std::string>({"data\\char\\pc\\shion1_h.xtx", "data\\char\\pc\\shion4_h.xtx"}));
        /* A face of another directory. */
        found = x1::face_body_sets("data\\char\\pc\\jr_face.lex", sets);
        ZTEST_CHECK(found == std::vector<std::string>({"data\\char\\npc\\albelt1.xtx"}));
        ZTEST_CHECK(x1::face_body_sets("data\\char\\ppl\\commi.lex", sets).empty());
        ZTEST_CHECK(x1::face_body_sets("data\\char\\ppl\\commi1_face.lex", sets).empty());
    }

    const x1::LexTex0 sheet_tex0 = {0, 2, x1::kPixelFormatT8, 7, 6, 1, 0, 32, 0, 0, 0, 1};
    x1::LexTex0 no_palette_tex0 = sheet_tex0;
    no_palette_tex0.cbp = 40; /* nothing is uploaded there */
    const x1::LexTex0 prop_tex0 = {40, 2, x1::kPixelFormatT8, 5, 4, 1, 0, 48, 0, 0, 0, 1};
    const x1::LexClamp body_clamp = {2, 2, 0, 63, 0, 31}, face_clamp = {2, 2, 64, 127, 32, 63}, whole = {};
    const std::vector<uint8_t> hero_set = synthetic_sheet(1), copy_set = synthetic_sheet(2);
    const std::vector<uint8_t> hero =
        synthetic_model({{"body", sheet_tex0, body_clamp}, {"gun", no_palette_tex0, face_clamp}});
    const std::vector<uint8_t> face = synthetic_model({{"face", sheet_tex0, face_clamp}});
    const std::vector<uint8_t> panel =
        synthetic_model({{"panel", sheet_tex0, body_clamp}, {"panel2", sheet_tex0, face_clamp}});
    const std::vector<uint8_t> embedded = synthetic_embedded_set();
    const std::vector<uint8_t> prop = synthetic_model({{"prop", prop_tex0, whole}}, &embedded);

    std::string main_path = (dir / "models.zpk").string();
    ZpkWriter *w = zpk_writer_create(main_path.c_str(), ZPK_KIND_MAIN, nullptr, 3);
    const std::pair<const char *, const std::vector<uint8_t> *> files[] = {
        {"data\\m\\hero.lex", &hero},    {"data\\m\\hero.xtx", &hero_set},   {"data\\m\\hero_face.lex", &face},
        {"data\\m\\copy.lex", &hero},    {"data\\m\\copy.xtx", &copy_set},   {"data\\m\\prop.lex", &prop},
        {"data\\ui\\panel.lex", &panel}, {"data\\ui\\sheet.xtx", &hero_set}, {"data\\ui\\other.xtx", &copy_set},
        {"data\\ui\\lone.xtx", nullptr},
    };
    const std::vector<uint8_t> lone_set = synthetic_sheet(3);
    for (const auto &[path, data] : files) {
        const std::vector<uint8_t> &bytes = data ? *data : lone_set;
        ZTEST_CHECK_EQ(zpk_writer_add(w, path, bytes.data(), bytes.size(), 0, 0), Z_OK);
    }
    ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);

    std::filesystem::create_directories(dir / "models");
    x1::ConvertOptions options;
    options.output_dir = (dir / "models").string();
    std::map<std::string, int> stages;
    options.progress = [&](const x1::ConvertProgress &p) { stages[p.stage]++; };
    x1::RenderPackReport r;
    ZTEST_CHECK_EQ(x1::build_render_pack(main_path, options, r), Z_OK);
    for (const std::string &note : r.notes)
        fprintf(stderr, "note: %s\n", note.c_str());
    ZTEST_CHECK(r.notes.empty());
    ZTEST_CHECK_EQ(stages["model scan"], 5);
    ZTEST_CHECK_EQ(stages["texture twins"], 4); /* three distinct set files and the embedded set */
    ZTEST_CHECK_EQ(stages["model twins"], 4);   /* hero and copy are one model */
    ZTEST_CHECK_EQ(r.texture_sets, 6);
    ZTEST_CHECK_EQ(r.texture_set_twins, 4);
    ZTEST_CHECK_EQ(r.texture_sets_from_models, 3);
    ZTEST_CHECK_EQ(r.texture_sets_default, 1);
    ZTEST_CHECK_EQ(r.texture_images, 2 + 1 + 1 + 3);
    ZTEST_CHECK_EQ(r.models, 5);
    ZTEST_CHECK_EQ(r.model_twins, 4);
    ZTEST_CHECK_EQ(r.models_by_pairing[x1::kPairingSameName], 2);
    ZTEST_CHECK_EQ(r.models_by_pairing[x1::kPairingBody], 1);
    ZTEST_CHECK_EQ(r.models_by_pairing[x1::kPairingEmbedded], 1);
    ZTEST_CHECK_EQ(r.models_by_pairing[x1::kPairingNone], 1);
    ZTEST_CHECK(r.unpaired.size() == 1 && r.unpaired[0] == "data\\ui\\panel.lex");
    ZTEST_CHECK_EQ(r.materials, 2 + 1 + 1 + 2);
    ZTEST_CHECK_EQ(r.windows, 6);
    ZTEST_CHECK_EQ(r.windows_resolved, 3);
    ZTEST_CHECK_EQ(r.windows_unbound, 2);
    /* The gun's palette is in neither set the model is drawn with. */
    ZTEST_CHECK_EQ(r.uncovered.size(), 2);
    if (r.uncovered.size() == 2) {
        ZTEST_CHECK(r.uncovered[0].model_path == "data\\m\\copy.lex" && r.uncovered[0].set_path == "data\\m\\copy.xtx");
        ZTEST_CHECK(r.uncovered[1].model_path == "data\\m\\hero.lex" && r.uncovered[1].set_path == "data\\m\\hero.xtx");
        ZTEST_CHECK(r.uncovered[0].block == "gun" && !r.uncovered[0].reflection);
        ZTEST_CHECK(r.uncovered[0].window.find("palette block 40") != std::string::npos);
    }
    ZTEST_CHECK_EQ(r.twins_written, 8);
    ZTEST_CHECK_EQ(r.paths_written, 6 + 5);
    options.progress = nullptr;
    std::string verify_error;
    ZTEST_CHECK_EQ(verify_pack(r.pack_path, ConvertControl{}, verify_error), Z_OK);

    int error = 0;
    ZpkPack *pack = zpk_open(r.pack_path.c_str(), &error);
    ZTEST_CHECK(pack != nullptr);
    if (!pack)
        return;
    std::string why;
    uint8_t hero_set_key[16], copy_set_key[16], key[16], other_key[16];
    x1::content_key(hero_set.data(), hero_set.size(), hero_set_key);
    x1::content_key(copy_set.data(), copy_set.size(), copy_set_key);
    std::vector<uint8_t> bytes, other_bytes;

    /* The set of the hero has the windows of the body and of the face, in window order. Its
     * second path names the same twin. */
    x1::TextureTwinView set;
    ZTEST_CHECK(read_twin(pack, "data\\m\\hero.xtx", bytes, key));
    ZTEST_CHECK(std::memcmp(key, hero_set_key, 16) == 0);
    ZTEST_CHECK(read_twin(pack, "data\\ui\\sheet.xtx", other_bytes, other_key));
    ZTEST_CHECK(std::memcmp(other_key, hero_set_key, 16) == 0);
    ZTEST_CHECK(x1::parse_texture_twin(bytes.data(), bytes.size(), set, why));
    ZTEST_CHECK_EQ(set.images.size(), 2);
    if (set.images.size() == 2) {
        ZTEST_CHECK(set.images[0].window.x == 0 && set.images[0].window.y == 0);
        ZTEST_CHECK(set.images[1].window.x == 64 && set.images[1].window.y == 32);
        ZTEST_CHECK(set.images[1].width == 64 && set.images[1].height == 32);
        ZTEST_CHECK(set.images[1].window.pixel_format == x1::kPixelFormatT8 &&
                    set.images[1].window.palette_block == 32);
        ZTEST_CHECK_EQ(set.images[1].flags, x1::kTextureImageFromModel);
        int wrong = 0;
        for (uint32_t y = 0; y < 32; y++) {
            for (uint32_t x = 0; x < 64; x++) {
                uint32_t color = palette_color(sheet_index(64 + x, 32 + y), 1);
                const uint8_t *p = set.images[1].rgba + (static_cast<size_t>(y) * 64 + x) * 4;
                wrong += (p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24) != color;
            }
        }
        ZTEST_CHECK_EQ(wrong, 0);
    }
    /* The set of the copy is drawn from by the body alone. */
    ZTEST_CHECK(read_twin(pack, "data\\m\\copy.xtx", bytes, key));
    ZTEST_CHECK(x1::parse_texture_twin(bytes.data(), bytes.size(), set, why));
    ZTEST_CHECK(set.images.size() == 1 && set.images[0].window.x == 0 && set.images[0].height == 32);
    /* A set without a model: both uploads whole, and the sheet through its palette. */
    ZTEST_CHECK(read_twin(pack, "data\\ui\\lone.xtx", bytes, key));
    ZTEST_CHECK(x1::parse_texture_twin(bytes.data(), bytes.size(), set, why));
    ZTEST_CHECK_EQ(set.images.size(), 3);
    if (set.images.size() == 3) {
        ZTEST_CHECK(set.images[0].flags == x1::kTextureImageWholeUpload && set.images[0].width == 64);
        ZTEST_CHECK(set.images[1].flags == x1::kTextureImageWholeUpload && set.images[1].width == 16);
        ZTEST_CHECK(set.images[2].flags == x1::kTextureImageIndexedGuess && set.images[2].width == 128 &&
                    set.images[2].height == 64);
    }

    /* The hero and its copy are one model twin, bound to both sets. The copy's path comes
     * first, so its set is binding 0 and gives the materials their indices. */
    x1::ModelTwin model;
    ZTEST_CHECK(read_twin(pack, "data\\m\\hero.lex", bytes, key));
    ZTEST_CHECK(read_twin(pack, "data\\m\\copy.lex", other_bytes, other_key));
    ZTEST_CHECK(std::memcmp(key, other_key, 16) == 0);
    ZTEST_CHECK(x1::parse_model_twin(bytes.data(), bytes.size(), model, why));
    ZTEST_CHECK_EQ(model.bindings.size(), 2);
    ZTEST_CHECK_EQ(model.materials.size(), 2);
    if (model.bindings.size() == 2 && model.materials.size() == 2) {
        ZTEST_CHECK(std::memcmp(model.bindings[0].set_key, copy_set_key, 16) == 0);
        ZTEST_CHECK(std::memcmp(model.bindings[1].set_key, hero_set_key, 16) == 0);
        ZTEST_CHECK_EQ(model.bindings[0].pairing, x1::kPairingSameName);
        const uint32_t body = model.runs[model.blocks[0].first_run].material;
        const uint32_t gun = model.runs[model.blocks[1].first_run].material;
        ZTEST_CHECK_EQ(model.materials[body].texture.image, 0);
        ZTEST_CHECK_EQ(model.materials[body].texture.status, x1::kModelTextureResolved);
        ZTEST_CHECK_EQ(model.materials[gun].texture.image, x1::kModelTwinImageUnresolved);
        ZTEST_CHECK_EQ(model.materials[gun].texture.status, x1::kModelTextureNotInSet);
        ZTEST_CHECK_EQ(model.bindings[1].images[body * 2], 0);
        ZTEST_CHECK_EQ(model.bindings[1].images[gun * 2], x1::kModelTwinImageUnresolved);
    }
    /* The face is drawn with the body's set, whose image 1 is its window. */
    ZTEST_CHECK(read_twin(pack, "data\\m\\hero_face.lex", bytes, key));
    ZTEST_CHECK(x1::parse_model_twin(bytes.data(), bytes.size(), model, why));
    ZTEST_CHECK(model.bindings.size() == 1 && model.bindings[0].pairing == x1::kPairingBody);
    ZTEST_CHECK(model.bindings.size() == 1 && std::memcmp(model.bindings[0].set_key, hero_set_key, 16) == 0);
    ZTEST_CHECK(model.materials.size() == 1 && model.materials[0].texture.image == 1);
    /* A model whose sheets its drawing code loads: no binding, the windows stay as they are. */
    ZTEST_CHECK(read_twin(pack, "data\\ui\\panel.lex", bytes, key));
    ZTEST_CHECK(x1::parse_model_twin(bytes.data(), bytes.size(), model, why));
    ZTEST_CHECK(model.bindings.empty() && model.materials.size() == 2);
    ZTEST_CHECK(model.materials.size() == 2 && model.materials[0].texture.status == x1::kModelTextureUnbound &&
                model.materials[0].texture.image == x1::kModelTwinImageUnresolved);

    /* The embedded set has its own twin under the model's path with a suffix. */
    ZTEST_CHECK(read_twin(pack, "data\\m\\prop.lex", bytes, key));
    ZTEST_CHECK(x1::parse_model_twin(bytes.data(), bytes.size(), model, why));
    ZTEST_CHECK(model.flags & x1::kModelTwinFlagEmbeddedTextures);
    ZTEST_CHECK(read_twin(pack, std::string("data\\m\\prop.lex") + x1::kEmbeddedSetSuffix, other_bytes, other_key));
    uint8_t embedded_key[16];
    x1::content_key(embedded.data(), embedded.size(), embedded_key);
    ZTEST_CHECK(std::memcmp(other_key, embedded_key, 16) == 0);
    ZTEST_CHECK(model.bindings.size() == 1 && model.bindings[0].pairing == x1::kPairingEmbedded &&
                std::memcmp(model.bindings[0].set_key, embedded_key, 16) == 0);
    ZTEST_CHECK(model.materials.size() == 1 && model.materials[0].texture.image == 0 &&
                model.materials[0].texture.base_block == 40);
    ZTEST_CHECK(x1::parse_texture_twin(other_bytes.data(), other_bytes.size(), set, why));
    ZTEST_CHECK_EQ(set.images.size(), 1);
    if (set.images.size() == 1) {
        ZTEST_CHECK(set.images[0].width == 32 && set.images[0].height == 16 && set.images[0].window.base_block == 40);
        int wrong = 0;
        for (uint32_t y = 0; y < 16; y++) {
            for (uint32_t x = 0; x < 32; x++) {
                uint32_t color = palette_color(sheet_index(x, y), 77);
                const uint8_t *p = set.images[0].rgba + (static_cast<size_t>(y) * 32 + x) * 4;
                wrong += (p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24) != color;
            }
        }
        ZTEST_CHECK_EQ(wrong, 0);
    }
    zpk_close(pack);

    /* The pack does not depend on the number of decoding threads. */
    std::filesystem::create_directories(dir / "models1");
    options.output_dir = (dir / "models1").string();
    options.threads = 1;
    x1::RenderPackReport single;
    ZTEST_CHECK_EQ(x1::build_render_pack(main_path, options, single), Z_OK);
    options.threads = 3;
    std::filesystem::create_directories(dir / "models3");
    options.output_dir = (dir / "models3").string();
    x1::RenderPackReport three;
    ZTEST_CHECK_EQ(x1::build_render_pack(main_path, options, three), Z_OK);
    std::vector<uint8_t> pack_a = read_file(single.pack_path), pack_b = read_file(three.pack_path);
    ZTEST_CHECK(!pack_a.empty() && pack_a == pack_b);
    ZTEST_CHECK(pack_a == read_file(r.pack_path));

    /* A damaged model and a damaged set are noted and the rest is built. */
    {
        std::string path = (dir / "damaged.zpk").string();
        ZpkWriter *damaged = zpk_writer_create(path.c_str(), ZPK_KIND_MAIN, nullptr, 3);
        std::vector<uint8_t> bad_model = hero, bad_set = hero_set;
        bad_model.resize(bad_model.size() / 2);
        bad_set[9] = 0x7F;
        zpk_writer_add(damaged, "data\\m\\hero.lex", bad_model.data(), bad_model.size(), 0, 0);
        zpk_writer_add(damaged, "data\\m\\hero.xtx", bad_set.data(), bad_set.size(), 0, 0);
        zpk_writer_add(damaged, "data\\m\\hero_face.lex", face.data(), face.size(), 0, 0);
        ZTEST_CHECK_EQ(zpk_writer_finish(damaged), Z_OK);
        std::filesystem::create_directories(dir / "damaged");
        options.output_dir = (dir / "damaged").string();
        x1::RenderPackReport d;
        ZTEST_CHECK_EQ(x1::build_render_pack(path, options, d), Z_OK);
        ZTEST_CHECK_EQ(d.notes.size(), 2);
        ZTEST_CHECK_EQ(d.texture_set_twins, 0);
        ZTEST_CHECK_EQ(d.model_twins, 1);
        ZTEST_CHECK_EQ(verify_pack(d.pack_path, ConvertControl{}, verify_error), Z_OK);
    }
}

/* A battle stage file: the header of offsets, the model, the set and a camera block. */
static std::vector<uint8_t> synthetic_stage(const std::vector<uint8_t> &model, const std::vector<uint8_t> &set) {
    const size_t model_at = 0x20;
    const size_t set_at = (model_at + model.size() + 15) & ~static_cast<size_t>(15);
    const size_t camera_at = (set_at + set.size() + 15) & ~static_cast<size_t>(15);
    std::vector<uint8_t> stage(camera_at + 64, 0);
    put32(stage, 0x00, 3);
    put32(stage, 0x04, static_cast<uint32_t>(stage.size()));
    put32(stage, 0x08, static_cast<uint32_t>(model_at));
    put32(stage, 0x0C, static_cast<uint32_t>(set_at));
    put32(stage, 0x10, static_cast<uint32_t>(camera_at));
    std::memcpy(stage.data() + model_at, model.data(), model.size());
    std::memcpy(stage.data() + set_at, set.data(), set.size());
    for (size_t i = camera_at; i < stage.size(); i++)
        stage[i] = static_cast<uint8_t>(i * 7);
    return stage;
}

static void test_stage_files(const std::filesystem::path &dir) {
    ZTEST_CHECK(x1::is_stage_file("data\\yamamoto\\map\\map001.bin"));
    ZTEST_CHECK(x1::is_stage_file("DATA\\Yamamoto\\MAP\\map056.BIN"));
    ZTEST_CHECK(!x1::is_stage_file("data\\yamamoto\\pc\\shion.bin"));
    ZTEST_CHECK(!x1::is_stage_file("data\\yamamoto\\map\\sub\\map001.bin"));
    ZTEST_CHECK(!x1::is_stage_file("data\\yamamoto\\map\\map001.lex"));
    ZTEST_CHECK(x1::stage_member_path("data\\yamamoto\\map\\map001.bin", x1::kStageTextures) ==
                "data\\yamamoto\\map\\map001.bin#1");

    const x1::LexTex0 sheet_tex0 = {0, 2, x1::kPixelFormatT8, 7, 6, 1, 0, 32, 0, 0, 0, 1};
    const x1::LexClamp body_clamp = {2, 2, 0, 63, 0, 31};
    const std::vector<uint8_t> set = synthetic_sheet(5);
    const std::vector<uint8_t> model = synthetic_model({{"yuka", sheet_tex0, body_clamp}});
    const std::vector<uint8_t> stage = synthetic_stage(model, set);

    /* The members by the header. */
    size_t offset = 0, length = 0;
    ZTEST_CHECK(x1::stage_member_span(stage.data(), stage.size(), x1::kStageModel, offset, length));
    ZTEST_CHECK(offset == 0x20 && length >= model.size() && std::memcmp(stage.data() + offset, model.data(),
                                                                        model.size()) == 0);
    ZTEST_CHECK(x1::stage_member_span(stage.data(), stage.size(), x1::kStageTextures, offset, length));
    ZTEST_CHECK(length >= set.size() && std::memcmp(stage.data() + offset, set.data(), set.size()) == 0);
    ZTEST_CHECK(x1::stage_member_span(stage.data(), stage.size(), x1::kStageCamera, offset, length));
    ZTEST_CHECK(offset + length == stage.size() && length == 64);
    ZTEST_CHECK(!x1::stage_member_span(stage.data(), stage.size(), 3, offset, length));
    ZTEST_CHECK(!x1::stage_member_span(stage.data(), 0x1F, x1::kStageModel, offset, length));
    std::vector<uint8_t> broken = stage;
    put32(broken, 0x0C, 0x30); /* the set would start inside the model */
    ZTEST_CHECK(!x1::stage_member_span(broken.data(), broken.size(), x1::kStageModel, offset, length));
    broken = stage;
    put32(broken, 0x10, static_cast<uint32_t>(stage.size() + 16)); /* the camera block outside the file */
    ZTEST_CHECK(!x1::stage_member_span(broken.data(), broken.size(), x1::kStageTextures, offset, length));

    /* The model of a stage is paired with the set of the same file. */
    {
        std::map<std::string, std::string> sets = {
            {"data\\yamamoto\\map\\map001.bin#1", "data\\yamamoto\\map\\map001.bin#1"},
        };
        x1::ModelSetPairing p = x1::pair_model_with_set("data\\yamamoto\\map\\map001.bin#0", false, sets);
        ZTEST_CHECK(p.kind == x1::kPairingSameName && p.set_path == "data\\yamamoto\\map\\map001.bin#1");
        p = x1::pair_model_with_set("data\\yamamoto\\map\\map002.bin#0", false, sets);
        ZTEST_CHECK_EQ(p.kind, x1::kPairingNone);
    }

    /* Two stages with the same model and set share their twins, a damaged one is noted. */
    std::vector<uint8_t> damaged = stage;
    put32(damaged, 0, 2);
    std::string main_path = (dir / "stages.zpk").string();
    ZpkWriter *w = zpk_writer_create(main_path.c_str(), ZPK_KIND_MAIN, nullptr, 3);
    zpk_writer_add(w, "data\\yamamoto\\map\\map001.bin", stage.data(), stage.size(), 0, 0);
    zpk_writer_add(w, "data\\yamamoto\\map\\map053.bin", stage.data(), stage.size(), 0, 0);
    zpk_writer_add(w, "data\\yamamoto\\map\\map009.bin", damaged.data(), damaged.size(), 0, 0);
    ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);
    std::filesystem::create_directories(dir / "stages");
    x1::ConvertOptions options;
    options.output_dir = (dir / "stages").string();
    x1::RenderPackReport r;
    ZTEST_CHECK_EQ(x1::build_render_pack(main_path, options, r), Z_OK);
    ZTEST_CHECK_EQ(r.stage_files, 3);
    ZTEST_CHECK_EQ(r.models, 2);
    ZTEST_CHECK_EQ(r.model_twins, 1);
    ZTEST_CHECK_EQ(r.texture_set_twins, 1);
    ZTEST_CHECK_EQ(r.texture_sets_from_models, 1);
    ZTEST_CHECK_EQ(r.windows_resolved, 1);
    ZTEST_CHECK(r.uncovered.empty());
    ZTEST_CHECK_EQ(r.notes.size(), 2); /* the model and the set of the damaged stage */
    std::string verify_error;
    ZTEST_CHECK_EQ(verify_pack(r.pack_path, ConvertControl{}, verify_error), Z_OK);

    int error = 0;
    ZpkPack *pack = zpk_open(r.pack_path.c_str(), &error);
    ZTEST_CHECK(pack != nullptr);
    if (!pack)
        return;
    std::vector<uint8_t> bytes, other;
    uint8_t key[16], other_key[16], set_key[16];
    ZTEST_CHECK(x1::stage_member_span(stage.data(), stage.size(), x1::kStageTextures, offset, length));
    x1::content_key(stage.data() + offset, length, set_key);
    ZTEST_CHECK(read_twin(pack, "data\\yamamoto\\map\\map001.bin#1", bytes, key));
    ZTEST_CHECK(std::memcmp(key, set_key, 16) == 0);
    ZTEST_CHECK(read_twin(pack, "data\\yamamoto\\map\\map053.bin#1", other, other_key));
    ZTEST_CHECK(std::memcmp(other_key, set_key, 16) == 0);
    x1::TextureTwinView view;
    std::string why;
    ZTEST_CHECK(x1::parse_texture_twin(bytes.data(), bytes.size(), view, why));
    ZTEST_CHECK(view.images.size() == 1 && view.images[0].width == 64 && view.images[0].height == 32);
    ZTEST_CHECK(read_twin(pack, "data\\yamamoto\\map\\map001.bin#0", bytes, key));
    ZTEST_CHECK(read_twin(pack, "data\\yamamoto\\map\\map053.bin#0", other, other_key));
    ZTEST_CHECK(std::memcmp(key, other_key, 16) == 0);
    x1::ModelTwin model_view;
    ZTEST_CHECK(x1::parse_model_twin(bytes.data(), bytes.size(), model_view, why));
    ZTEST_CHECK(model_view.bindings.size() == 1 && model_view.bindings[0].pairing == x1::kPairingSameName &&
                std::memcmp(model_view.bindings[0].set_key, set_key, 16) == 0);
    ZTEST_CHECK(model_view.materials.size() == 1 && model_view.materials[0].texture.image == 0);
    ZTEST_CHECK(!read_twin(pack, "data\\yamamoto\\map\\map009.bin#0", bytes, key));
    ZTEST_CHECK(!read_twin(pack, "data\\yamamoto\\map\\map001.bin#2", bytes, key));
    zpk_close(pack);
}

/* A scene archive: the table of end offsets, then the members as they are, each padded with
 * zeros to a 64-byte boundary. */
static std::vector<uint8_t> synthetic_archive(const std::vector<const std::vector<uint8_t> *> &members) {
    const size_t table = members.size() * 4;
    const size_t base = (table + 0x40) & ~static_cast<size_t>(0x3F);
    std::vector<uint8_t> archive(base, 0);
    put32(archive, 0, static_cast<uint32_t>(table));
    for (size_t n = 0; n < members.size(); n++) {
        archive.insert(archive.end(), members[n]->begin(), members[n]->end());
        archive.resize((archive.size() + 0x3F) & ~static_cast<size_t>(0x3F), 0);
        put32(archive, 4 + n * 4, static_cast<uint32_t>(archive.size() - base));
    }
    return archive;
}

static void test_scene_archives(const std::filesystem::path &dir) {
    const x1::LexTex0 tex0 = {0, 1, x1::kPixelFormatCt32, 3, 3, 1, 0, 0, 0, 0, 0, 1};
    const x1::LexClamp clamp = {2, 2, 0, 7, 0, 7};
    TestRect rect{8, 8, 1, 0, std::vector<uint32_t>(64, 0x80402010u)};
    /* 336 bytes: the archive pads it with 48 zero bytes. */
    const std::vector<uint8_t> set = synthetic_set({rect});
    ZTEST_CHECK_EQ(set.size() % 64, 16);
    const std::vector<uint8_t> model = synthetic_model({{"door", tex0, clamp}});
    /* A clean XTX set that matches no standalone disc file (e.g. a translated texture patched
     * inside a scene archive), and one followed by non-zero trailing bytes (refused). */
    rect.pixels.assign(64, 0x11223344u);
    const std::vector<uint8_t> stranger = synthetic_set({rect});
    std::vector<uint8_t> trailing = set;
    trailing.push_back(1);
    const std::vector<uint8_t> empty;
    /* A patched model with no standalone disc file paired with an adjacent patched XTX in the
     * archive, plus a patched model paired with an existing XTX in the archive. */
    const x1::LexTex0 tex1 = {16, 1, x1::kPixelFormatCt32, 3, 3, 1, 0, 0, 0, 0, 0, 1};
    TestRect rect1{8, 8, 1, 16, std::vector<uint32_t>(64, 0x55667788u)};
    const std::vector<uint8_t> patched_model = synthetic_model({{"room_fr", tex1, clamp}});
    const std::vector<uint8_t> patched_set = synthetic_set({rect1});
    const std::vector<uint8_t> patched_model_reuse = synthetic_model({{"door_fr", tex0, clamp}});
    const std::vector<uint8_t> archive = synthetic_archive(
        {&model, &set, &stranger, &trailing, &empty, &patched_model, &patched_set, &patched_model_reuse});

    std::string main_path = (dir / "scenes.zpk").string();
    ZpkWriter *w = zpk_writer_create(main_path.c_str(), ZPK_KIND_MAIN, nullptr, 3);
    zpk_writer_add(w, "data\\m\\door.lex", model.data(), model.size(), 0, 0);
    zpk_writer_add(w, "data\\m\\door.xtx", set.data(), set.size(), 0, 0);
    zpk_writer_add(w, "data\\scene\\cf0001.a", archive.data(), archive.size(), 0, 0);
    ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);
    std::filesystem::create_directories(dir / "scenes");
    x1::ConvertOptions options;
    options.output_dir = (dir / "scenes").string();
    x1::RenderPackReport r;
    ZTEST_CHECK_EQ(x1::build_render_pack(main_path, options, r), Z_OK);
    for (const std::string &note : r.notes)
        fprintf(stderr, "note: %s\n", note.c_str());
    ZTEST_CHECK(r.notes.empty());
    ZTEST_CHECK_EQ(r.scene_archives, 1);
    ZTEST_CHECK_EQ(r.archive_members, 8);
    ZTEST_CHECK_EQ(r.archive_models, 3);
    ZTEST_CHECK_EQ(r.archive_member_paths, 6); /* #0, #1, #2 (fallback XTX), #5, #6, #7 (fallback models & XTX) */

    int error = 0;
    ZpkPack *pack = zpk_open(r.pack_path.c_str(), &error);
    ZTEST_CHECK(pack != nullptr);
    if (!pack)
        return;
    std::vector<uint8_t> bytes, other;
    uint8_t key[16], other_key[16], set_key[16], stranger_key[16], patched_set_key[16];
    x1::content_key(set.data(), set.size(), set_key);
    x1::content_key(stranger.data(), stranger.size(), stranger_key);
    x1::content_key(patched_set.data(), patched_set.size(), patched_set_key);
    /* The padded copy of the set names the twin of the file. */
    ZTEST_CHECK(read_twin(pack, "data\\scene\\cf0001.a#1", bytes, key));
    ZTEST_CHECK(std::memcmp(key, set_key, 16) == 0);
    ZTEST_CHECK(read_twin(pack, "data\\scene\\cf0001.a#0", bytes, key));
    ZTEST_CHECK(read_twin(pack, "data\\m\\door.lex", other, other_key));
    ZTEST_CHECK(std::memcmp(key, other_key, 16) == 0);
    x1::ModelTwin model_view;
    std::string why;
    ZTEST_CHECK(x1::parse_model_twin(bytes.data(), bytes.size(), model_view, why));
    ZTEST_CHECK(model_view.bindings.size() == 1 && std::memcmp(model_view.bindings[0].set_key, set_key, 16) == 0);
    /* Clean unmatched XTX gets a fallback twin; non-zero trailing bytes and empty member do not. */
    ZTEST_CHECK(read_twin(pack, "data\\scene\\cf0001.a#2", bytes, key));
    ZTEST_CHECK(std::memcmp(key, stranger_key, 16) == 0);
    ZTEST_CHECK(!read_twin(pack, "data\\scene\\cf0001.a#3", bytes, key));
    ZTEST_CHECK(!read_twin(pack, "data\\scene\\cf0001.a#4", bytes, key));
    /* Patched model #5 and adjacent patched set #6 both get fallback twins and bind together. */
    ZTEST_CHECK(read_twin(pack, "data\\scene\\cf0001.a#6", bytes, key));
    ZTEST_CHECK(std::memcmp(key, patched_set_key, 16) == 0);
    ZTEST_CHECK(read_twin(pack, "data\\scene\\cf0001.a#5", bytes, key));
    ZTEST_CHECK(x1::parse_model_twin(bytes.data(), bytes.size(), model_view, why));
    ZTEST_CHECK(model_view.bindings.size() == 1 &&
                std::memcmp(model_view.bindings[0].set_key, patched_set_key, 16) == 0);
    /* Patched model #7 binds to an existing XTX in the archive that covers its texture window. */
    ZTEST_CHECK(read_twin(pack, "data\\scene\\cf0001.a#7", bytes, key));
    ZTEST_CHECK(x1::parse_model_twin(bytes.data(), bytes.size(), model_view, why));
    ZTEST_CHECK(model_view.bindings.size() == 1 &&
                (std::memcmp(model_view.bindings[0].set_key, set_key, 16) == 0 ||
                 std::memcmp(model_view.bindings[0].set_key, stranger_key, 16) == 0));
    zpk_close(pack);
}

int main(int argc, char **argv) {
    std::filesystem::path dir = std::filesystem::path(argc > 1 ? argv[1] : ".") / "test_x1_render_pack_work";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "disc");
    std::filesystem::create_directories(dir / "out");

    std::string cnf = "BOOT2 = cdrom0:\\TEST_000.01;1\r\n";
    write_file(dir / "disc" / "SYSTEM.CNF", std::vector<uint8_t>(cnf.begin(), cnf.end()));
    write_file(dir / "disc" / "TEST_000.01", std::vector<uint8_t>(4000, 7));
    std::vector<uint8_t> font0 = synthetic_font(1), font1 = synthetic_font(2), other(5000, 3);
    Group g0, g1, g2;
    g0.add("font1.tex", font1);
    g0.add("other.bin", other);
    g0.write(dir / "disc", 0);
    g1.add("font0.tex", font0);
    g1.write(dir / "disc", 1);
    g2.add("last.bin", other);
    g2.write(dir / "disc", 2);

    int error = 0;
    ZdDisc *disc = zd_open((dir / "disc").string().c_str(), &error);
    ZTEST_CHECK(disc != nullptr);
    x1::ConvertOptions options;
    options.output_dir = (dir / "out").string();
    options.skip_checks = true;
    x1::ConvertReport report;
    ZTEST_CHECK_EQ(x1::convert_main_pack(disc, options, report), Z_OK);
    zd_close(disc);

    /* ---- The render pack from the main pack ---- */
    int progress_calls = 0;
    options.progress = [&](const x1::ConvertProgress &p) { progress_calls += !std::strcmp(p.stage, "twins"); };
    x1::RenderPackReport render;
    ZTEST_CHECK_EQ(x1::build_render_pack(report.pack_path, options, render), Z_OK);
    ZTEST_CHECK_EQ(render.twins_written, 2);
    ZTEST_CHECK_EQ(render.paths_written, 2);
    ZTEST_CHECK_EQ(render.sources_missing, 0);
    ZTEST_CHECK(render.notes.empty());
    ZTEST_CHECK_EQ(progress_calls, 2);
    ZTEST_CHECK(std::filesystem::path(render.pack_path) == dir / "out" / "render.zpk");
    options.progress = nullptr;
    std::string verify_error;
    ZTEST_CHECK_EQ(verify_pack(render.pack_path, ConvertControl{}, verify_error), Z_OK);

    /* A build stopped from its progress (the launcher's Stop) leaves no file that opens, and the
     * next build starts again and finishes. */
    {
        std::filesystem::create_directories(dir / "stopped");
        x1::ConvertOptions stop_options = options;
        stop_options.output_dir = (dir / "stopped").string();
        std::atomic<bool> cancel{false};
        stop_options.stop_requested = [&cancel]() { return cancel.load(); };
        stop_options.progress = [&](const x1::ConvertProgress &) { cancel.store(true); };
        x1::RenderPackReport stopped;
        ZTEST_CHECK_EQ(x1::build_render_pack(report.pack_path, stop_options, stopped), Z_ERROR_BUSY);
        ZTEST_CHECK(!std::filesystem::exists(stopped.pack_path));
        ZTEST_CHECK(zpk_open(stopped.pack_path.c_str(), &error) == nullptr);
        cancel.store(false);
        stop_options.progress = nullptr;
        x1::RenderPackReport again;
        ZTEST_CHECK_EQ(x1::build_render_pack(report.pack_path, stop_options, again), Z_OK);
        ZTEST_CHECK_EQ(again.twins_written, 2);
        ZTEST_CHECK_EQ(verify_pack(again.pack_path, ConvertControl{}, verify_error), Z_OK);
    }

    ZpkPack *pack = zpk_open(render.pack_path.c_str(), &error);
    ZTEST_CHECK(pack != nullptr);
    if (pack) {
        ZTEST_CHECK_EQ(zpk_kind(pack), ZPK_KIND_RENDER);
        ZTEST_CHECK_EQ(zpk_entry_count(pack), 5); /* two twins, two paths, the manifest */
        int64_t index = zpk_find(pack, ".manifest", 0);
        ZTEST_CHECK(index >= 0);
        if (index >= 0) {
            ZpkEntryInfo info;
            zpk_entry_info(pack, static_cast<uint64_t>(index), &info);
            std::string text(static_cast<size_t>(info.size), '\0');
            zpk_read(pack, static_cast<uint64_t>(index), 0, text.data(), text.size());
            ZTEST_CHECK(text.find("format = \"zohar render pack\"") != std::string::npos);
            ZTEST_CHECK(text.find("twin_count = 2") != std::string::npos);
            ZTEST_CHECK(text.find("font_twin_version = 1") != std::string::npos);
        }
        zpk_close(pack);
    }

    /* ---- Found by the file system, by content key and by path ---- */
    ZfsSystem *fs = zfs_create(1);
    ZTEST_CHECK_EQ(zfs_mount_pack(fs, report.pack_path.c_str(), 0, nullptr), Z_OK);
    ZTEST_CHECK_EQ(zfs_mount_pack(fs, render.pack_path.c_str(), 0, nullptr), Z_OK);
    const std::vector<uint8_t> *fonts[2] = {&font0, &font1};
    const char *paths[2] = {"twin:data\\font0.tex", "twin:data\\font1.tex"};
    for (int i = 0; i < 2; i++) {
        uint8_t key[16], stored_key[16] = {};
        x1::content_key(fonts[i]->data(), fonts[i]->size(), key);
        ZfsFile *file = zfs_open(fs, paths[i]);
        ZTEST_CHECK(file != nullptr);
        if (file) {
            ZTEST_CHECK_EQ(zfs_size(file), 16);
            ZTEST_CHECK_EQ(zfs_read(file, 0, stored_key, 16), Z_OK);
            zfs_close(file);
        }
        ZTEST_CHECK(std::memcmp(key, stored_key, 16) == 0);
        ZTEST_CHECK_EQ(x1::twin_entry_name(key).size(), 32);
        const void *data = nullptr;
        size_t size = 0;
        ZTEST_CHECK_EQ(zfs_twin_open(fs, key, &data, &size), Z_OK);
        x1::FontTwinView view;
        std::string why;
        ZTEST_CHECK(data && x1::parse_font_twin(static_cast<const uint8_t *>(data), size, view, why));
        if (view.sheets) {
            std::vector<uint8_t> expected;
            ZTEST_CHECK(x1::build_font_twin(fonts[i]->data(), fonts[i]->size(), expected, why));
            ZTEST_CHECK(expected.size() == size && std::memcmp(expected.data(), data, size) == 0);
            uint32_t s = 0, x = 0, y = 0;
            view.cell_rect(1234, s, x, y);
            ZTEST_CHECK_EQ(view.sheet(s)[static_cast<size_t>(y + 3) * view.sheet_width + x + 9],
                           (1234 + i + 1) % 4 * 85);
        }
        if (data)
            zfs_twin_release(fs, data);
    }
    zfs_destroy(fs);

    /* ---- A main pack whose font is not a font: noted and skipped. One without fonts: an
     * empty render pack ---- */
    {
        std::string path = (dir / "plain.zpk").string();
        ZpkWriter *w = zpk_writer_create(path.c_str(), ZPK_KIND_MAIN, nullptr, 3);
        zpk_writer_add(w, "data\\font1.tex", other.data(), other.size(), 0, 0);
        std::vector<uint8_t> damaged = font0;
        damaged[12] ^= 0x40;
        zpk_writer_add(w, "data\\font0.tex", damaged.data(), damaged.size(), 0, 0);
        ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);
        std::filesystem::create_directories(dir / "out2");
        options.output_dir = (dir / "out2").string();
        x1::RenderPackReport r;
        ZTEST_CHECK_EQ(x1::build_render_pack(path, options, r), Z_OK);
        ZTEST_CHECK_EQ(r.twins_written, 0);
        ZTEST_CHECK_EQ(r.notes.size(), 2);
        ZTEST_CHECK_EQ(verify_pack(r.pack_path, ConvertControl{}, verify_error), Z_OK);
        /* A render pack is not a source of twins. */
        x1::RenderPackReport r2;
        ZTEST_CHECK_EQ(x1::build_render_pack(render.pack_path, options, r2), Z_ERROR_FORMAT);
        ZTEST_CHECK(x1::build_render_pack((dir / "none.zpk").string(), options, r2) != Z_OK);
    }
    test_sets_and_models(dir);
    test_effect_models(dir);
    test_stage_files(dir);
    test_link_containers(dir);
    test_scene_archives(dir);
    std::filesystem::remove_all(dir);
    ZTEST_END();
}
