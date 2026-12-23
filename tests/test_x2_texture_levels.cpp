/* The texture files of Episode II with mipmapped textures: the smaller levels of a base picture go
 * into the twin after its pixels, read through the base's palette, from the records that follow it
 * or from the windows the model's MIPTBP registers name, and come back whole from the twin. */
#include "engine/zgc_texture_twin.h"
#include "x2_convert.h"
#include "x2_texture_windows.h"
#include "x2_txy.h"
#include "zohar/zfs.h"
#include "zohar/zgame.h"
#include "ztest.h"

#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

void put_u32(std::vector<uint8_t> &b, size_t at, uint32_t v) {
    for (int i = 0; i < 4; i++)
        b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

struct Record {
    uint32_t block, width, height;
    int32_t level;
};

/* A texture file of one set: one upload of 64 x 32 32-bit pixels at block 0 of the area, every pixel
 * a value of its own, and the records given, each a 32-bit texture with the area's sheet width. */
std::vector<uint8_t> texture_file(const std::vector<Record> &records) {
    const size_t set_at = 0x90, upload_data = set_at + 0x120 + records.size() * 0x60;
    const uint32_t width = 64, height = 32;
    std::vector<uint8_t> b(upload_data + 0x20 + width * height * 4, 0);
    std::memcpy(b.data(), "txy", 4);
    put_u32(b, 4, 1);
    put_u32(b, 8, static_cast<uint32_t>(b.size()));
    put_u32(b, 0x10, static_cast<uint32_t>(set_at));
    put_u32(b, set_at + 0x14, 1);
    put_u32(b, set_at + 0x18, static_cast<uint32_t>(records.size()));
    put_u32(b, set_at + 0x20, static_cast<uint32_t>(upload_data));
    put_u32(b, set_at + 0x24, 0);
    put_u32(b, set_at + 0x28, width);
    put_u32(b, set_at + 0x2c, height);
    for (size_t i = 0; i < records.size(); i++) {
        const size_t r = set_at + 0x120 + i * 0x60;
        put_u32(b, r, records[i].block);
        put_u32(b, r + 4, zgc::kPixelFormatCt32);
        put_u32(b, r + 8, records[i].width);
        put_u32(b, r + 12, records[i].height);
        put_u32(b, r + 0x2c, 512);
        put_u32(b, r + 0x30, 0);
        put_u32(b, r + 0x34, static_cast<uint32_t>(records[i].level));
    }
    for (uint32_t p = 0; p < width * height; p++)
        put_u32(b, upload_data + 0x20 + p * 4, 0x40000000u | p * 2654435761u >> 8);
    return b;
}

zgc::TextureWindow window(uint32_t block, uint32_t width, uint32_t height) {
    return {block, 8, zgc::kPixelFormatCt32, zgc::kTextureTwinNoPalette, 0, 0, width, height};
}

/* The pixels of a window as the converter's model of the texture memory reads them. */
std::vector<uint8_t> decoded(const x2::TxySetSource &source, const zgc::TextureWindow &w) {
    std::vector<uint8_t> rgba(static_cast<size_t>(w.width) * w.height * 4);
    ZTEST_CHECK(source.decode(w, rgba.data()));
    return rgba;
}

void test_levels_round_trip() {
    /* A base picture of 8 x 8 at block 0 with its levels of 4 x 4 at block 1 and 2 x 2 at block 4,
     * and a plain picture at block 5. */
    std::vector<uint8_t> file =
        texture_file({{0, 8, 8, -1}, {1, 4, 4, 1}, {4, 2, 2, 2}, {5, 8, 8, 0}});
    x2::TxyFile txy;
    ZTEST_CHECK(txy.parse(file.data(), file.size()));
    x2::TxySetSource source;
    std::string error;
    ZTEST_CHECK(source.load(txy, file.data(), file.size(), 0, error));
    std::vector<zgc::TextureWindow> windows;
    std::vector<std::vector<zgc::TextureWindow>> levels;
    x2::txy_windows(txy, source, 0, windows, &levels);
    ZTEST_CHECK_EQ(windows.size(), 2u);
    ZTEST_CHECK_EQ(levels.size(), 2u);
    int64_t base = zgc::find_texture_window(windows, window(0, 8, 8));
    int64_t plain = zgc::find_texture_window(windows, window(5, 8, 8));
    ZTEST_CHECK(base >= 0 && plain >= 0);
    if (base < 0 || plain < 0)
        return;
    ZTEST_CHECK_EQ(levels[base].size(), 2u);
    ZTEST_CHECK(levels[plain].empty());

    std::vector<uint8_t> twin;
    ZTEST_CHECK(zgc::build_texture_twin_levels(source, windows.data(), nullptr, levels.data(), windows.size(), twin,
                                               error));
    zgc::TextureTwinView view;
    ZTEST_CHECK(zgc::parse_texture_twin(twin.data(), twin.size(), view, error));
    ZTEST_CHECK_EQ(view.version, zgc::kTextureTwinVersionLevels);
    ZTEST_CHECK_EQ(view.images.size(), 2u);
    const zgc::TextureTwinImage &image = view.images[base];
    ZTEST_CHECK_EQ(image.levels, 2u);
    ZTEST_CHECK_EQ(view.images[plain].levels, 0u);
    /* Level 0, then each level as the texture memory holds it. */
    const std::vector<uint8_t> want[3] = {decoded(source, window(0, 8, 8)), decoded(source, window(1, 4, 4)),
                                          decoded(source, window(4, 2, 2))};
    const uint8_t *at = image.rgba;
    for (const std::vector<uint8_t> &level : want) {
        ZTEST_CHECK(std::memcmp(at, level.data(), level.size()) == 0);
        at += level.size();
    }
    ZTEST_CHECK(std::memcmp(want[1].data(), want[0].data(), want[1].size()) != 0);

    /* A twin without levels stays in version 1. */
    ZTEST_CHECK(zgc::build_texture_twin(source, windows.data(), nullptr, windows.size(), twin, error));
    ZTEST_CHECK(zgc::parse_texture_twin(twin.data(), twin.size(), view, error));
    ZTEST_CHECK_EQ(view.version, zgc::kTextureTwinVersion);
    ZTEST_CHECK_EQ(view.images[base].levels, 0u);

    /* The levels the model asks through MIPTBP take the place of the records that follow: here
     * level 1 at block 16 and a level 2 of the wrong size, where the levels stop. */
    std::vector<x2::TxyLevelRequest> requests(1);
    requests[0].base = window(0, 8, 8);
    requests[0].levels = {window(16, 4, 4), window(20, 4, 4)};
    x2::txy_windows(txy, source, 0, windows, &levels, &requests);
    ZTEST_CHECK_EQ(levels[base].size(), 1u);
    ZTEST_CHECK(zgc::texture_window_equal(levels[base][0], window(16, 4, 4)));
    /* A request also gives levels to a picture the records do not mark as mipmapped. */
    requests[0].base = window(5, 8, 8);
    x2::txy_windows(txy, source, 0, windows, &levels, &requests);
    ZTEST_CHECK_EQ(levels[plain].size(), 1u);
    ZTEST_CHECK_EQ(levels[base].size(), 2u);

    /* The writer refuses a level of the wrong size, the reader a level count past six. */
    std::vector<std::vector<zgc::TextureWindow>> bad = levels;
    bad[base][0] = window(1, 2, 2);
    ZTEST_CHECK(!zgc::build_texture_twin_levels(source, windows.data(), nullptr, bad.data(), windows.size(), twin,
                                                error));
    ZTEST_CHECK(zgc::build_texture_twin_levels(source, windows.data(), nullptr, levels.data(), windows.size(), twin,
                                               error));
    put_u32(twin, zgc::kTextureTwinHeaderSize + base * zgc::kTextureTwinRecordSize + 8, 7);
    ZTEST_CHECK(!zgc::parse_texture_twin(twin.data(), twin.size(), view, error));
}

void put_u16(std::vector<uint8_t> &b, size_t at, uint16_t v) {
    b[at] = static_cast<uint8_t>(v);
    b[at + 1] = static_cast<uint8_t>(v >> 8);
}

/* Builds a minimal valid XTX texture set with one CT32 upload at block 0 and an optional CT32
 * palette upload at block 32 (as used by the citizen, item and door sheets). */
std::vector<uint8_t> make_xtx(uint16_t width, uint16_t height, uint16_t bw, uint32_t seed) {
    const size_t table_at = 16;
    const size_t data_at = 48; /* 16 header + 20 entry, rounded up to 16 */
    const size_t pixel_bytes = static_cast<size_t>(width) * height * 4;
    const size_t packet_bytes = ((32 + pixel_bytes + 15) & ~static_cast<size_t>(15));
    const size_t total = data_at + packet_bytes;
    std::vector<uint8_t> b(total, 0);
    std::memcpy(b.data(), "XTX", 4);
    put_u32(b, 4, static_cast<uint32_t>(total));
    put_u32(b, 8, 1);
    put_u32(b, 12, static_cast<uint32_t>(table_at));
    put_u16(b, table_at + 0, width);
    put_u16(b, table_at + 2, bw);
    put_u16(b, table_at + 4, height);
    put_u32(b, table_at + 8, 0);
    put_u32(b, table_at + 12, static_cast<uint32_t>(packet_bytes / 16));
    put_u32(b, table_at + 16, static_cast<uint32_t>(data_at));
    b[data_at + 15] = 0x50;               /* VIF DIRECT */
    put_u32(b, data_at + 0x14, 2u << 26); /* GIF IMAGE */
    for (uint32_t p = 0; p < static_cast<uint32_t>(width) * height; p++)
        put_u32(b, data_at + 32 + p * 4, 0x80000000u | ((p + seed) * 2654435761u >> 8));
    return b;
}

std::vector<uint8_t> make_door_archive(const std::vector<std::vector<uint8_t>> &members) {
    const size_t header_end = (4 + members.size() * 4 + 15) & ~static_cast<size_t>(15);
    std::vector<uint8_t> out(header_end, 0);
    put_u32(out, 0, static_cast<uint32_t>(members.size()));
    for (size_t k = 0; k < members.size(); k++) {
        put_u32(out, 4 + k * 4, static_cast<uint32_t>(out.size()));
        out.insert(out.end(), members[k].begin(), members[k].end());
        out.resize((out.size() + 15) & ~static_cast<size_t>(15), 0);
    }
    return out;
}

bool has_window(const std::vector<zgc::TextureWindow> &windows, uint32_t base_block, uint32_t bw, uint32_t fmt,
                uint32_t pal, uint32_t w, uint32_t h) {
    zgc::TextureWindow want = {base_block, bw, fmt, pal, 0, 0, w, h};
    for (const zgc::TextureWindow &got : windows) {
        if (zgc::texture_window_equal(got, want))
            return true;
    }
    return false;
}

void test_texture_windows_matching() {
    std::vector<zgc::TextureWindow> windows;

    /* All 50 citizen portraits c01.xtx .. c50.xtx receive {0, 16, kT8, 32, 128, 128}. */
    for (int i = 1; i <= 50; i++) {
        char path[64];
        std::snprintf(path, sizeof(path), "iwase\\img\\citizen\\c%02d.xtx", i);
        windows.clear();
        x2::texture_set_windows(path, windows);
        ZTEST_CHECK_EQ(windows.size(), 1u);
        ZTEST_CHECK(has_window(windows, 0, 16, zgc::kPixelFormatT8, 32, 128, 128));
    }
    /* ctz_alpha.xtx still receives exactly one window (not duplicated). */
    windows.clear();
    x2::texture_set_windows("iwase\\img\\citizen\\ctz_alpha.xtx", windows);
    ZTEST_CHECK_EQ(windows.size(), 1u);
    ZTEST_CHECK(has_window(windows, 0, 16, zgc::kPixelFormatT8, 32, 128, 128));

    /* All 18 item previews item00.xtx .. item17.xtx receive {0, 16, kT8, 32, 128, 144}. */
    for (int i = 0; i <= 17; i++) {
        char path[64];
        std::snprintf(path, sizeof(path), "iwase\\img\\item\\item%02d.xtx", i);
        windows.clear();
        x2::texture_set_windows(path, windows);
        ZTEST_CHECK_EQ(windows.size(), 1u);
        ZTEST_CHECK(has_window(windows, 0, 16, zgc::kPixelFormatT8, 32, 128, 144));
    }
    /* item_alpha.xtx still receives exactly one window. */
    windows.clear();
    x2::texture_set_windows("iwase\\img\\item\\item_alpha.xtx", windows);
    ZTEST_CHECK_EQ(windows.size(), 1u);
    ZTEST_CHECK(has_window(windows, 0, 16, zgc::kPixelFormatT8, 32, 128, 144));

    /* door_alpha.xtx and all 18 doorimg.dat#0..#17 members receive {0, 16, kT8, 32, 80, 66}. */
    windows.clear();
    x2::texture_set_windows("iwase\\img\\door\\door_alpha.xtx", windows);
    ZTEST_CHECK_EQ(windows.size(), 1u);
    ZTEST_CHECK(has_window(windows, 0, 16, zgc::kPixelFormatT8, 32, 80, 66));
    for (int i = 0; i < 18; i++) {
        windows.clear();
        x2::texture_set_windows("iwase\\img\\door\\doorimg.dat#" + std::to_string(i), windows);
        ZTEST_CHECK_EQ(windows.size(), 1u);
        ZTEST_CHECK(has_window(windows, 0, 16, zgc::kPixelFormatT8, 32, 80, 66));
    }

    /* Non-matching paths receive no windows. */
    const char *const kNonMatches[] = {
        "iwase\\img\\citizen\\c.xtx",
        "iwase\\img\\citizen\\c01a.xtx",
        "iwase\\img\\item\\item.xtx",
        "iwase\\img\\item\\item_other.xtx",
        "iwase\\img\\door\\doorimg.dat",
        "iwase\\img\\door\\doorimg.dat#",
        "iwase\\img\\door\\doorimg.dat#abc",
    };
    for (const char *bad : kNonMatches) {
        windows.clear();
        x2::texture_set_windows(bad, windows);
        ZTEST_CHECK(windows.empty());
    }
}

bool read_twin_view(ZpkPack *render, const char *game_path, zgc::TextureTwinView &view, std::vector<uint8_t> &twin) {
    const std::string path_key = std::string("twin:") + game_path;
    const int64_t path_idx = zpk_find(render, path_key.c_str(), 0);
    if (path_idx < 0)
        return false;
    uint8_t key[16];
    if (zpk_read(render, static_cast<uint64_t>(path_idx), 0, key, sizeof(key)) != Z_OK)
        return false;
    const std::string hash = x2::hash_text(key);
    const int64_t twin_idx = zpk_find(render, hash.c_str(), 0);
    if (twin_idx < 0)
        return false;
    ZpkEntryInfo info;
    if (zpk_entry_info(render, static_cast<uint64_t>(twin_idx), &info) != Z_OK)
        return false;
    twin.resize(static_cast<size_t>(info.size));
    if (zpk_read(render, static_cast<uint64_t>(twin_idx), 0, twin.data(), twin.size()) != Z_OK)
        return false;
    std::string error;
    return zgc::parse_texture_twin(twin.data(), twin.size(), view, error);
}

void test_packed_xtx_and_door_archive() {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "zohar_test_x2_packed_xtx";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::string main_path = (dir / "main.zpk").string();

    /* Build synthetic main.zpk containing citizen, item, and 3-member doorimg.dat. */
    const std::vector<uint8_t> c02 = make_xtx(128, 64, 8, 1);
    const std::vector<uint8_t> item05 = make_xtx(128, 72, 8, 2);
    const std::vector<std::vector<uint8_t>> door_members = {
        make_xtx(80, 33, 8, 10),
        make_xtx(80, 33, 8, 20),
        make_xtx(80, 33, 8, 30),
    };
    const std::vector<uint8_t> door_dat = make_door_archive(door_members);

    uint8_t main_id[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    ZpkWriter *writer = zpk_writer_create(main_path.c_str(), ZPK_KIND_MAIN, main_id, 1);
    ZTEST_CHECK(writer != nullptr);
    ZTEST_CHECK_EQ(zpk_writer_add(writer, "iwase\\img\\citizen\\c02.xtx", c02.data(), c02.size(), 0, 0), Z_OK);
    ZTEST_CHECK_EQ(zpk_writer_add(writer, "iwase\\img\\item\\item05.xtx", item05.data(), item05.size(), 0, 0), Z_OK);
    ZTEST_CHECK_EQ(zpk_writer_add(writer, "iwase\\img\\door\\doorimg.dat", door_dat.data(), door_dat.size(), 0, 0),
                   Z_OK);
    ZTEST_CHECK_EQ(zpk_writer_finish(writer), Z_OK);

    x2::ConvertOptions opts;
    opts.output_dir = dir.string();
    x2::RenderPackReport report;
    ZTEST_CHECK_EQ(x2::build_render_pack(main_path, opts, report), Z_OK);
    ZTEST_CHECK(report.notes.empty());
    ZTEST_CHECK_EQ(report.texture_sets, 5u);
    ZTEST_CHECK_EQ(report.paths_written, 5u);
    ZTEST_CHECK(x2_game_converter.render_pack_current(dir.string().c_str()));

    int err = 0;
    ZpkPack *render = zpk_open(report.pack_path.c_str(), &err);
    ZTEST_CHECK(render != nullptr);
    if (render) {
        /* Manifest records texture_windows_revision. */
        const int64_t mf_idx = zpk_find(render, ".manifest", 0);
        ZTEST_CHECK(mf_idx >= 0);
        if (mf_idx >= 0) {
            ZpkEntryInfo info;
            ZTEST_CHECK_EQ(zpk_entry_info(render, static_cast<uint64_t>(mf_idx), &info), Z_OK);
            std::string manifest(static_cast<size_t>(info.size), '\0');
            ZTEST_CHECK_EQ(zpk_read(render, static_cast<uint64_t>(mf_idx), 0, manifest.data(), manifest.size()), Z_OK);
            ZTEST_CHECK(manifest.find("texture_windows_revision = " + std::to_string(x2::kTextureWindowsRevision)) !=
                        std::string::npos);
        }

        auto check_sheet = [&](const char *path, uint32_t w, uint32_t h) {
            zgc::TextureTwinView view;
            std::vector<uint8_t> twin;
            ZTEST_CHECK(read_twin_view(render, path, view, twin));
            std::vector<zgc::TextureWindow> got;
            for (const auto &img : view.images)
                got.push_back(img.window);
            ZTEST_CHECK(has_window(got, 0, 16, zgc::kPixelFormatT8, 32, w, h));
        };
        check_sheet("iwase\\img\\citizen\\c02.xtx", 128, 128);
        check_sheet("iwase\\img\\item\\item05.xtx", 128, 144);
        for (size_t k = 0; k < door_members.size(); k++) {
            const std::string p = "iwase\\img\\door\\doorimg.dat#" + std::to_string(k);
            check_sheet(p.c_str(), 80, 66);
        }
        zpk_close(render);
    }

    /* Modding hooks: doorimg.dat is a container and feeds twins, and split/join round-trips byte-for-byte. */
    ZTEST_CHECK(x2_game_modding.is_container("iwase\\img\\door\\doorimg.dat"));
    ZTEST_CHECK(x2_game_modding.feeds_twins("iwase\\img\\door\\doorimg.dat"));
    std::vector<std::vector<uint8_t>> split_members;
    char mod_err[256] = "";
    const int count = x2_game_modding.split(
        "iwase\\img\\door\\doorimg.dat", door_dat.data(), door_dat.size(),
        [](void *user, int, const void *data, size_t size) {
            auto *list = static_cast<std::vector<std::vector<uint8_t>> *>(user);
            const uint8_t *p = static_cast<const uint8_t *>(data);
            list->emplace_back(p, p + size);
        },
        &split_members, mod_err, sizeof(mod_err));
    ZTEST_CHECK_EQ(count, static_cast<int>(door_members.size()));
    std::vector<ZGameBytes> join_in;
    for (const auto &m : split_members)
        join_in.push_back({m.data(), m.size()});
    std::vector<uint8_t> joined;
    ZTEST_CHECK_EQ(x2_game_modding.join(
                       "iwase\\img\\door\\doorimg.dat", door_dat.data(), door_dat.size(), join_in.data(),
                       static_cast<int>(join_in.size()),
                       [](void *user, const void *data, size_t size) {
                           auto *out = static_cast<std::vector<uint8_t> *>(user);
                           const uint8_t *p = static_cast<const uint8_t *>(data);
                           out->assign(p, p + size);
                       },
                       &joined, mod_err, sizeof(mod_err)),
                   Z_OK);
    ZTEST_CHECK(joined == door_dat);

    std::filesystem::remove_all(dir);
}

void test_real_x2_packed_sheets() {
    const std::string main_path = std::string(ZOHAR_X2_DATA_DIR) + "/main.zpk";
    int err = 0;
    ZpkPack *main_pack = zpk_open(main_path.c_str(), &err);
    if (!main_pack)
        return;

    /* Verify all 50 citizen portraits and all 18 item previews decode their T8 windows. */
    auto check_xtx_entry = [&](const std::string &path, uint32_t w, uint32_t h) {
        const int64_t idx = zpk_find(main_pack, path.c_str(), 0);
        ZTEST_CHECK(idx >= 0);
        if (idx < 0)
            return;
        ZpkEntryInfo info;
        ZTEST_CHECK_EQ(zpk_entry_info(main_pack, static_cast<uint64_t>(idx), &info), Z_OK);
        std::vector<uint8_t> bytes(static_cast<size_t>(info.size));
        ZTEST_CHECK_EQ(zpk_read(main_pack, static_cast<uint64_t>(idx), 0, bytes.data(), bytes.size()), Z_OK);
        zgc::TextureSetSource set;
        std::string why;
        ZTEST_CHECK(set.load_xtx(bytes.data(), bytes.size(), why));
        std::vector<zgc::TextureWindow> windows;
        std::vector<uint32_t> flags;
        set.default_windows(windows, flags);
        x2::texture_set_windows(path, windows);
        flags.resize(windows.size(), zgc::kTextureImageFromTable);
        ZTEST_CHECK(has_window(windows, 0, 16, zgc::kPixelFormatT8, 32, w, h));
        std::vector<uint8_t> twin;
        ZTEST_CHECK(zgc::build_texture_twin(set, windows.data(), flags.data(), windows.size(), twin, why));
    };
    for (int i = 1; i <= 50; i++) {
        char path[64];
        std::snprintf(path, sizeof(path), "iwase\\img\\citizen\\c%02d.xtx", i);
        check_xtx_entry(path, 128, 128);
    }
    for (int i = 0; i <= 17; i++) {
        char path[64];
        std::snprintf(path, sizeof(path), "iwase\\img\\item\\item%02d.xtx", i);
        check_xtx_entry(path, 128, 144);
    }

    /* Verify iwase\img\door\doorimg.dat builds 18 valid door twins via build_mod_twins. */
    ZfsSystem *fs = zfs_create(1);
    ZTEST_CHECK(fs != nullptr);
    ZTEST_CHECK_EQ(zfs_mount_pack(fs, main_path.c_str(), 0, nullptr), Z_OK);
    const std::filesystem::path mod_pack_path =
        std::filesystem::temp_directory_path() / "zohar_test_x2_door_mod_twins.zpk";
    std::filesystem::remove(mod_pack_path);
    uint8_t mod_id[16] = {};
    ZpkWriter *writer = zpk_writer_create(mod_pack_path.string().c_str(), ZPK_KIND_RENDER, mod_id, 1);
    ZTEST_CHECK(writer != nullptr);
    x2::ConvertOptions opts;
    x2::RenderPackReport report;
    ZTEST_CHECK_EQ(x2::build_mod_twins(fs, main_path, {"iwase\\img\\door\\doorimg.dat"}, writer, opts, report), Z_OK);
    ZTEST_CHECK(report.notes.empty());
    ZTEST_CHECK_EQ(report.paths_written, 18u);
    ZTEST_CHECK_EQ(zpk_writer_finish(writer), Z_OK);
    ZpkPack *twins = zpk_open(mod_pack_path.string().c_str(), &err);
    ZTEST_CHECK(twins != nullptr);
    if (twins) {
        for (int k = 0; k < 18; k++) {
            const std::string p = "iwase\\img\\door\\doorimg.dat#" + std::to_string(k);
            zgc::TextureTwinView view;
            std::vector<uint8_t> twin;
            ZTEST_CHECK(read_twin_view(twins, p.c_str(), view, twin));
            std::vector<zgc::TextureWindow> got;
            for (const auto &img : view.images)
                got.push_back(img.window);
            ZTEST_CHECK(has_window(got, 0, 16, zgc::kPixelFormatT8, 32, 80, 66));
        }
        zpk_close(twins);
    }
    std::filesystem::remove(mod_pack_path);
    zfs_destroy(fs);
    zpk_close(main_pack);
}

} // namespace

int main() {
    test_levels_round_trip();
    test_texture_windows_matching();
    test_packed_xtx_and_door_archive();
    test_real_x2_packed_sheets();
    ZTEST_END();
}
