/* Episode III's Xc container: the LZ forms on hand-made streams, the section table, the font twin
 * on a made font file, and, when Episode III's converted data are there, every container of the
 * packs unpacked to the size its header states and both font files made into twins. */
#include "engine/zgc_font_twin.h"
#include "engine/zgc_texture_twin.h"
#include "x3_font_twin.h"
#include "x3_texture_windows.h"
#include "x3_xc.h"
#include "zohar/zfs.h"
#include "ztest.h"

#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {

void put_u32(std::vector<uint8_t> &b, size_t at, uint32_t v) {
    for (int i = 0; i < 4; i++)
        b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

/* A container of a version around a stream, without names, or with the names given. */
std::vector<uint8_t> container(uint16_t version, const std::vector<uint8_t> &stream, uint32_t unpacked,
                               const std::vector<std::string> &names = {}) {
    const size_t header = names.empty() ? 0x10 : 0x40;
    std::vector<uint8_t> b(header, 0);
    b[0] = 'X';
    b[1] = 'c';
    b[2] = static_cast<uint8_t>(version);
    b[3] = static_cast<uint8_t>(version >> 8);
    put_u32(b, 4, unpacked);
    put_u32(b, 8, static_cast<uint32_t>(stream.size()));
    b[12] = static_cast<uint8_t>(names.empty() ? 1 : names.size());
    if (!names.empty()) {
        b[14] = 'X';
        b[15] = 'p';
        size_t at = 0x10;
        for (const std::string &name : names) {
            std::memcpy(&b[at], name.data(), name.size());
            at += name.size() + 1;
        }
    }
    b.insert(b.end(), stream.begin(), stream.end());
    return b;
}

std::string unpacked_text(const std::vector<uint8_t> &file, bool expect_ok = true) {
    std::vector<uint8_t> out;
    std::string why;
    bool ok = x3::xc_unpack(file.data(), file.size(), out, why);
    ZTEST_CHECK(ok == expect_ok);
    if (!ok)
        return "!" + why;
    return std::string(out.begin(), out.end());
}

void test_streams() {
    /* 16-bit distances: three literals, a copy of 6 from 3 back, a literal, the end. */
    ZTEST_CHECK(unpacked_text(container(x3::kXcLz16, {0xE8, 'a', 'b', 'c', 5, 2, 0, 'X', 0}, 10)) == "abcabcabcX");
    /* 12-bit distances, both versions: two literals, a copy of 4 from 2 back, the end. */
    for (uint16_t v : {x3::kXcLz12, x3::kXcLz12B})
        ZTEST_CHECK(unpacked_text(container(v, {0xC0, 'a', 'b', 0x10, 0x02, 0, 0}, 6)) == "ababab");
    /* Two forms: two literals, a short copy of 3 from 2 back, a long copy of 2 from 1 back, the end. */
    ZTEST_CHECK(unpacked_text(container(x3::kXcLzTwoForms, {0xD0, 'a', 'b', 0x00, 0x01, 1, 0, 0, 0}, 7)) ==
                "ababaaa");
    /* The end code on bit 0 of a flag byte is read as the game reads it. */
    ZTEST_CHECK(unpacked_text(container(x3::kXcLzTwoForms, {0xFE, 'a', 'b', 'c', 'd', 'e', 'f', 'g', 0}, 7)) ==
                "abcdefg");
    /* Any other copy there is refused. */
    unpacked_text(container(x3::kXcLzTwoForms, {0xFE, 'a', 'b', 'c', 'd', 'e', 'f', 'g', 1, 0, 0, 0x00, 0}, 9),
                  false);
    /* A copy from before the start, a stream without its end, an output longer than stated, a
     * stream that does not end on its last byte, a stored size past the file. */
    unpacked_text(container(x3::kXcLz16, {0x00, 2, 5, 0}, 3), false);
    unpacked_text(container(x3::kXcLz16, {0xE0, 'a', 'b', 'c'}, 3), false);
    unpacked_text(container(x3::kXcLz16, {0xE8, 'a', 'b', 'c', 5, 2, 0, 'X', 0}, 9), false);
    unpacked_text(container(x3::kXcLz16, {0xE8, 'a', 'b', 'c', 5, 2, 0, 'X', 0, 0}, 10), false);
    std::vector<uint8_t> cut = container(x3::kXcLz16, {0xE8, 'a', 'b', 'c', 5, 2, 0, 'X', 0}, 10);
    cut.pop_back();
    unpacked_text(cut, false);
    /* A stored payload with names: the section table and the sections. */
    std::vector<uint8_t> payload(0x80, 0);
    put_u32(payload, 0, 0x40);
    put_u32(payload, 4, 0x10);
    put_u32(payload, 8, 0x80);
    put_u32(payload, 12, 0);
    std::vector<uint8_t> file = container(x3::kXcStored, payload, 0x80, {"pxy", "txy"});
    std::vector<uint8_t> out;
    std::string why;
    x3::XcHeader header;
    ZTEST_CHECK(x3::xc_unpack(file.data(), file.size(), out, why, &header));
    ZTEST_CHECK(header.named && header.header_size == 0x40 && header.names.size() == 2);
    std::vector<x3::XcSection> sections;
    ZTEST_CHECK(x3::xc_sections(header, out.data(), out.size(), sections, why));
    ZTEST_CHECK(sections.size() == 2 && sections[0].name == "pxy" && sections[0].offset == 0x40 &&
                sections[0].size == 0x10 && sections[1].name == "txy" && sections[1].size == 0);
    ZTEST_CHECK_EQ(x3::xc_length(file.data(), file.size() + 100), file.size());
    /* A section past the payload. */
    put_u32(file, 0x40 + 12, 0x10);
    ZTEST_CHECK(x3::xc_unpack(file.data(), file.size(), out, why, &header));
    ZTEST_CHECK(!x3::xc_sections(header, out.data(), out.size(), sections, why));
}

/* A made font file: one level per plane in image 1, a width pair and a mark. */
void test_font() {
    std::vector<uint8_t> font(x3::kFontFileSize, 0);
    uint8_t *image = &font[x3::kFontImageSize]; /* image 1 */
    image[0] = 0x1B;                            /* planes 0 to 3: levels 3, 2, 1, 0 */
    font[x3::kFontSpanTableOffset + 2] = 2;
    font[x3::kFontSpanTableOffset + 3] = 6;
    font[x3::kFontMarkSheetOffset + 64 * 8 + 1] = 0x80; /* mark 0x41, top left pixel */
    std::vector<uint8_t> twin;
    std::string why;
    ZTEST_CHECK(x3::build_font_twin(font.data(), font.size(), twin, why));
    zgc::FontTwinView view;
    ZTEST_CHECK(zgc::parse_font_twin(twin.data(), twin.size(), view, why));
    ZTEST_CHECK_EQ(view.sheet_count, 4);
    ZTEST_CHECK_EQ(view.width_entries, 512);
    ZTEST_CHECK_EQ(view.first_proportional_cell, 576);
    ZTEST_CHECK_EQ(view.first_small_cell, 960);
    ZTEST_CHECK(view.widths[2] == 2 && view.widths[3] == 6);
    uint32_t sheet = 0, x = 0, y = 0;
    ZTEST_CHECK(view.cell_rect(1, sheet, x, y) && sheet == 0 && x == 20 && y == 0);
    const uint8_t levels[4] = {255, 170, 85, 0};
    for (uint32_t s = 0; s < 4; s++)
        ZTEST_CHECK_EQ(view.sheet(s)[20], levels[s]);
    /* Mark 0x41: column 1, row 1 of the marks, from pixel (8, 720 + 8). */
    ZTEST_CHECK_EQ(view.sheet(0)[static_cast<size_t>(728) * view.sheet_width + 8], 255);
    ZTEST_CHECK_EQ(view.sheet(0)[static_cast<size_t>(728) * view.sheet_width + 9], 0);
    /* Ink in the cells of the marks is refused. */
    font[960 * x3::kFontImageSize] = 1;
    ZTEST_CHECK(!x3::build_font_twin(font.data(), font.size(), twin, why));
}

/* The non-localized packed XTX sheets match regardless of case and emit every palette window. */
void test_texture_windows() {
    const struct {
        const char *path;
        const char *upper_path;
        uint32_t width, height;
        std::vector<uint32_t> palettes;
    } cases[] = {
        {"mnu\\ctrl.xtx", "MNU\\CTRL.XTX", 256, 256, {776}},
        {"mnu\\segcap.xtx",
         "MNU\\SEGCAP.XTX",
         492,
         256,
         {776, 780, 792, 796, 808, 812, 824, 828, 840, 844, 856, 860, 872, 876, 888}},
        {"mnu\\itemcap.xtx",
         "MNU\\ITEMCAP.XTX",
         640,
         512,
         {1800, 1804, 1816, 1820, 1832, 1836, 1864, 1868, 1880, 1884, 1896, 1900, 1928, 1932, 1944}},
    };
    for (const auto &entry : cases) {
        for (const char *path : {entry.path, entry.upper_path}) {
            std::vector<zgc::TextureWindow> windows;
            x3::texture_set_windows(path, windows);
            ZTEST_CHECK_EQ(windows.size(), entry.palettes.size());
            for (size_t i = 0; i < windows.size() && i < entry.palettes.size(); i++) {
                ZTEST_CHECK_EQ(windows[i].base_block, 0u);
                ZTEST_CHECK_EQ(windows[i].buffer_width, 16u);
                ZTEST_CHECK_EQ(windows[i].pixel_format, zgc::kPixelFormatT8);
                ZTEST_CHECK_EQ(windows[i].palette_block, entry.palettes[i]);
                ZTEST_CHECK_EQ(windows[i].width, entry.width);
                ZTEST_CHECK_EQ(windows[i].height, entry.height);
            }
        }
    }
    /* Localized paths do not match non-localized sheet entries. */
    std::vector<zgc::TextureWindow> none;
    x3::texture_set_windows("mnu\\us\\ctrl.xtx", none);
    x3::texture_set_windows("mnu\\jp\\segcap.xtx", none);
    x3::texture_set_windows("mnu\\us\\itemcap.xtx", none);
    ZTEST_CHECK_EQ(none.size(), 0u);
}

/* Every container of a pack, and the containers inside items.chp. Counts by version. */
bool test_pack(const std::string &path, std::map<uint16_t, uint64_t> &versions, uint64_t &embedded) {
    int error = 0;
    ZpkPack *pack = zpk_open(path.c_str(), &error);
    if (!pack)
        return false;
    std::vector<uint8_t> data, out;
    uint64_t failed = 0;
    for (uint64_t index = 0; index < zpk_entry_count(pack); index++) {
        ZpkEntryInfo info;
        if (zpk_entry_info(pack, index, &info) != Z_OK || info.size < 2)
            continue;
        uint8_t magic[2];
        if (zpk_read(pack, index, 0, magic, 2) != Z_OK)
            continue;
        const std::string key = info.key;
        const bool chp = key.size() > 4 && key.compare(key.size() - 4, 4, ".chp") == 0;
        if (!(magic[0] == 'X' && magic[1] == 'c') && !chp)
            continue;
        data.resize(static_cast<size_t>(info.size));
        ZTEST_CHECK(zpk_read(pack, index, 0, data.data(), data.size()) == Z_OK);
        std::string why;
        x3::XcHeader header;
        if (chp) {
            for (size_t at = 0; at + 0x40 <= data.size(); at += 16) {
                const size_t length = x3::xc_length(data.data() + at, data.size() - at);
                if (length == 0)
                    continue;
                ZTEST_CHECK(x3::xc_unpack(data.data() + at, length, out, why, &header));
                ZTEST_CHECK_EQ(out.size(), header.unpacked_size);
                embedded++;
                at += ((length + 15) & ~static_cast<size_t>(15)) - 16;
            }
            continue;
        }
        const bool ok = x3::xc_unpack(data.data(), data.size(), out, why, &header);
        if (!ok || out.size() != header.unpacked_size || header.header_size + header.stored_size != data.size()) {
            std::fprintf(stderr, "%s: %s\n", key.c_str(), ok ? "sizes differ" : why.c_str());
            failed++;
            continue;
        }
        std::vector<x3::XcSection> sections;
        ZTEST_CHECK(x3::xc_sections(header, out.data(), out.size(), sections, why));
        versions[header.version]++;
    }
    ZTEST_CHECK_EQ(failed, 0);
    zpk_close(pack);
    return true;
}

void test_data(bool &ran) {
    const std::string folder = ZOHAR_X3_DATA_DIR;
    std::map<uint16_t, uint64_t> versions;
    uint64_t embedded = 0;
    if (!test_pack(folder + "/main.zpk", versions, embedded))
        return;
    ran = true;
    /* The common group: 1,824 stored containers, 404 packed field maps and the 24 containers of the
     * item pack. */
    ZTEST_CHECK_EQ(versions[x3::kXcStored], 1824);
    ZTEST_CHECK_EQ(versions[x3::kXcLzTwoForms], 404);
    ZTEST_CHECK_EQ(embedded, 24);
    std::printf("main.zpk: %llu stored, %llu packed with two forms, %llu inside items.chp\n",
                static_cast<unsigned long long>(versions[x3::kXcStored]),
                static_cast<unsigned long long>(versions[x3::kXcLzTwoForms]),
                static_cast<unsigned long long>(embedded));
    /* The event packs: 43 on disc 1, 29 on disc 2. */
    const struct {
        const char *name;
        uint64_t packs;
    } discs[] = {{"disc1.zpk", 43}, {"disc2.zpk", 29}};
    for (const auto &disc : discs) {
        std::map<uint16_t, uint64_t> disc_versions;
        if (!test_pack(folder + "/" + disc.name, disc_versions, embedded))
            continue;
        ZTEST_CHECK_EQ(disc_versions[x3::kXcLz16], disc.packs);
        ZTEST_CHECK_EQ(disc_versions.size(), 1);
        std::printf("%s: %llu event packs\n", disc.name,
                    static_cast<unsigned long long>(disc_versions[x3::kXcLz16]));
    }
    /* Both font files make twins. */
    int error = 0;
    ZpkPack *pack = zpk_open((folder + "/main.zpk").c_str(), &error);
    ZTEST_CHECK(pack != nullptr);
    for (const char *path : {"mnu\\us\\font0.bin", "mnu\\us\\font1.bin"}) {
        int64_t index = pack ? zpk_find(pack, path, 0) : -1;
        ZTEST_CHECK(index >= 0);
        ZpkEntryInfo info;
        if (index < 0 || zpk_entry_info(pack, static_cast<uint64_t>(index), &info) != Z_OK)
            continue;
        std::vector<uint8_t> font(static_cast<size_t>(info.size)), twin;
        ZTEST_CHECK(zpk_read(pack, static_cast<uint64_t>(index), 0, font.data(), font.size()) == Z_OK);
        std::string why;
        ZTEST_CHECK(x3::build_font_twin(font.data(), font.size(), twin, why));
    }
    /* The non-localized packed XTX sheets decode every table window inside their uploads. */
    for (const char *path : {"mnu\\ctrl.xtx", "mnu\\segcap.xtx", "mnu\\itemcap.xtx"}) {
        int64_t index = pack ? zpk_find(pack, path, 0) : -1;
        ZTEST_CHECK(index >= 0);
        ZpkEntryInfo info;
        if (index < 0 || zpk_entry_info(pack, static_cast<uint64_t>(index), &info) != Z_OK)
            continue;
        std::vector<uint8_t> xtx(static_cast<size_t>(info.size)), twin;
        ZTEST_CHECK(zpk_read(pack, static_cast<uint64_t>(index), 0, xtx.data(), xtx.size()) == Z_OK);
        zgc::TextureSetSource set;
        std::string why;
        ZTEST_CHECK(set.load_xtx(xtx.data(), xtx.size(), why));
        std::vector<zgc::TextureWindow> windows;
        x3::texture_set_windows(path, windows);
        ZTEST_CHECK(!windows.empty());
        for (const zgc::TextureWindow &window : windows)
            ZTEST_CHECK(set.covers(window));
        std::vector<uint32_t> flags(windows.size(), zgc::kTextureImageFromTable);
        ZTEST_CHECK(zgc::build_texture_twin(set, windows.data(), flags.data(), windows.size(), twin, why));
    }
    if (pack)
        zpk_close(pack);
}

} // namespace

int main() {
    test_streams();
    test_font();
    test_texture_windows();
    bool ran = false;
    test_data(ran);
    if (!ran && ztest_failures == 0) {
        std::printf("%d checks on made data passed, no Episode III data: skipped\n", ztest_checks);
        return 77;
    }
    ZTEST_END();
}
