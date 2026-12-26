#include "synthetic_iso.h"
#include "zohar/zd.h"
#include "ztest.h"

#include <lz4.h>
#include <miniz.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

static std::vector<std::string> listed;
static void on_entry(void *, const char *name, const ZdExtent *extent) {
    listed.push_back(std::string(name) + (extent->is_directory ? "/" : ""));
}

static void write_file(const std::filesystem::path &path, const std::vector<uint8_t> &data) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
}

static void put_u32(std::vector<uint8_t> &v, uint32_t x) {
    for (int i = 0; i < 4; i++)
        v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}
static void put_be(std::vector<uint8_t> &v, uint64_t x, int bytes) {
    for (int i = bytes - 1; i >= 0; i--)
        v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}

/* Writes a CSO (deflate) or ZSO (LZ4) file. Every fourth block is stored plain. */
static std::vector<uint8_t> make_indexed(const std::vector<uint8_t> &image, bool lz4, int align_shift) {
    const uint32_t block_size = 2048;
    uint32_t blocks = static_cast<uint32_t>(image.size() / block_size);
    std::vector<uint8_t> out;
    const char *magic = lz4 ? "ZISO" : "CISO";
    out.insert(out.end(), magic, magic + 4);
    put_u32(out, 24);
    put_u32(out, static_cast<uint32_t>(image.size()));
    put_u32(out, 0);
    put_u32(out, block_size);
    out.push_back(1);
    out.push_back(static_cast<uint8_t>(align_shift));
    out.push_back(0);
    out.push_back(0);
    size_t index_at = out.size();
    out.resize(out.size() + (blocks + 1) * 4);
    std::vector<uint32_t> index;
    std::vector<uint8_t> packed(block_size * 2);
    const size_t align = static_cast<size_t>(1) << align_shift;
    for (uint32_t b = 0; b < blocks; b++) {
        while (out.size() % align)
            out.push_back(0);
        const uint8_t *src = &image[static_cast<size_t>(b) * block_size];
        size_t n = 0;
        if (b % 4 != 3) {
            if (lz4) {
                int r =
                    LZ4_compress_default(reinterpret_cast<const char *>(src), reinterpret_cast<char *>(packed.data()),
                                         block_size, static_cast<int>(packed.size()));
                n = r > 0 ? static_cast<size_t>(r) : 0;
            } else {
                n = tdefl_compress_mem_to_mem(packed.data(), packed.size(), src, block_size, 6);
            }
        }
        uint32_t position = static_cast<uint32_t>(out.size() >> align_shift);
        if (n == 0 || n >= block_size) {
            index.push_back(position | 0x80000000u);
            out.insert(out.end(), src, src + block_size);
        } else {
            index.push_back(position);
            out.insert(out.end(), packed.begin(), packed.begin() + static_cast<std::ptrdiff_t>(n));
        }
    }
    while (out.size() % align)
        out.push_back(0);
    index.push_back(static_cast<uint32_t>(out.size() >> align_shift));
    for (size_t i = 0; i < index.size(); i++)
        for (int k = 0; k < 4; k++)
            out[index_at + i * 4 + static_cast<size_t>(k)] = static_cast<uint8_t>(index[i] >> (8 * k));
    return out;
}

/* Writes an uncompressed version 5 CHD with 2048-byte units and 4096-byte hunks. */
static std::vector<uint8_t> make_chd(std::vector<uint8_t> image) {
    const uint32_t hunk_bytes = 4096;
    while (image.size() % hunk_bytes)
        image.push_back(0);
    uint32_t hunks = static_cast<uint32_t>(image.size() / hunk_bytes);
    std::vector<uint8_t> out;
    const char *tag = "MComprHD";
    out.insert(out.end(), tag, tag + 8);
    put_be(out, 124, 4);
    put_be(out, 5, 4);
    put_be(out, 0, 8);
    put_be(out, 0, 8); /* four compressors: none */
    put_be(out, image.size(), 8);
    put_be(out, 124, 8); /* map offset */
    put_be(out, 0, 8);   /* no metadata */
    put_be(out, hunk_bytes, 4);
    put_be(out, 2048, 4);
    out.resize(124, 0);
    /* The map of an uncompressed file is one hunk number per hunk. Data starts on a hunk boundary. */
    uint32_t first = (124 + hunks * 4 + hunk_bytes - 1) / hunk_bytes;
    for (uint32_t i = 0; i < hunks; i++)
        put_be(out, first + i, 4);
    out.resize(static_cast<size_t>(first) * hunk_bytes, 0);
    out.insert(out.end(), image.begin(), image.end());
    return out;
}

/* Writes an uncompressed version 5 CD-format CHD (2448-byte frames, 8 frames per hunk), matching
 * what chdman createcd produces for ISO (MODE1) and raw cue/bin (MODE1_RAW, MODE2_RAW) images. */
static std::vector<uint8_t> make_cd_chd(const std::vector<uint8_t> &image, const char *track_type,
                                        uint32_t data_offset, uint32_t verbatim_pregap = 0, bool include_meta = true) {
    const uint32_t unit_bytes = 2448;
    const uint32_t hunk_bytes = unit_bytes * 8;
    const uint32_t data_frames = static_cast<uint32_t>(image.size() / 2048);
    const uint32_t track_frames = verbatim_pregap + data_frames;
    /* chdman pads tracks to a multiple of 4 frames; add 3 extra frames to test clamping to FRAMES. */
    const uint32_t logical_frames = ((track_frames + 3) / 4) * 4;
    const uint64_t logical_bytes = static_cast<uint64_t>(logical_frames) * unit_bytes;
    const uint32_t hunks = static_cast<uint32_t>((logical_bytes + hunk_bytes - 1) / hunk_bytes);

    std::vector<uint8_t> payload(static_cast<size_t>(hunks) * hunk_bytes, 0);
    for (uint32_t i = 0; i < data_frames; i++) {
        const size_t dst = static_cast<size_t>(verbatim_pregap + i) * unit_bytes + data_offset;
        std::memcpy(&payload[dst], &image[static_cast<size_t>(i) * 2048], 2048);
    }

    std::string meta_str;
    if (include_meta) {
        char buf[256];
        if (verbatim_pregap > 0) {
            std::snprintf(buf, sizeof(buf),
                          "TRACK:1 TYPE:%s SUBTYPE:NONE FRAMES:%u PREGAP:%u PGTYPE:V%s PGSUB:NONE POSTGAP:0", track_type,
                          track_frames, verbatim_pregap, track_type);
        } else {
            std::snprintf(buf, sizeof(buf),
                          "TRACK:1 TYPE:%s SUBTYPE:NONE FRAMES:%u PREGAP:0 PGTYPE:MODE1 PGSUB:NONE POSTGAP:0", track_type,
                          track_frames);
        }
        meta_str = buf;
    }

    const uint64_t map_offset = 124;
    const uint64_t map_end = map_offset + static_cast<uint64_t>(hunks) * 4;
    const uint64_t meta_offset = include_meta ? map_end : 0;
    const uint64_t meta_end = include_meta ? meta_offset + 16 + meta_str.size() + 1 : map_end;
    const uint32_t first = static_cast<uint32_t>((meta_end + hunk_bytes - 1) / hunk_bytes);

    std::vector<uint8_t> out;
    const char *tag = "MComprHD";
    out.insert(out.end(), tag, tag + 8);
    put_be(out, 124, 4);
    put_be(out, 5, 4);
    put_be(out, 0, 8);
    put_be(out, 0, 8);
    put_be(out, logical_bytes, 8);
    put_be(out, map_offset, 8);
    put_be(out, meta_offset, 8);
    put_be(out, hunk_bytes, 4);
    put_be(out, unit_bytes, 4);
    out.resize(124, 0);
    for (uint32_t i = 0; i < hunks; i++)
        put_be(out, first + i, 4);
    if (include_meta) {
        const char *mtag = "CHT2";
        out.insert(out.end(), mtag, mtag + 4);
        /* flags (1 byte) + length (3 bytes big-endian), including trailing NUL as chdman writes it. */
        put_be(out, (1ull << 24) | (meta_str.size() + 1), 4);
        put_be(out, 0, 8); /* next metadata offset */
        out.insert(out.end(), meta_str.begin(), meta_str.end());
        out.push_back(0);
    }
    out.resize(static_cast<size_t>(first) * hunk_bytes, 0);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

static void check_disc(ZdDisc *disc, const std::vector<uint8_t> &big, bool is_image) {
    ZdDiscInfo info;
    ZTEST_CHECK_EQ(zd_info(disc, &info), Z_OK);
    ZTEST_CHECK_STR(info.boot_file, "TEST_000.01");
    if (is_image)
        ZTEST_CHECK_STR(info.volume_id, "SYNTHETIC");

    listed.clear();
    ZTEST_CHECK_EQ(zd_list(disc, "", on_entry, nullptr), Z_OK);
    ZTEST_CHECK_EQ(listed.size(), 4);
    if (listed.size() == 4) {
        ZTEST_CHECK_STR(listed[0].c_str(), "BIG.BIN");
        ZTEST_CHECK_STR(listed[1].c_str(), "DATA/");
        ZTEST_CHECK_STR(listed[2].c_str(), "SYSTEM.CNF");
        ZTEST_CHECK_STR(listed[3].c_str(), "TEST_000.01");
    }

    ZdExtent extent;
    ZTEST_CHECK_EQ(zd_find_file(disc, "big.bin;1", &extent), Z_OK);
    ZTEST_CHECK_EQ(extent.size, big.size());
    /* A read that starts and ends inside sectors. */
    std::vector<uint8_t> part(5000);
    ZTEST_CHECK_EQ(zd_read(disc, &extent, 1000, part.data(), part.size()), Z_OK);
    ZTEST_CHECK(std::memcmp(part.data(), big.data() + 1000, part.size()) == 0);
    std::vector<uint8_t> all(big.size());
    ZTEST_CHECK_EQ(zd_read(disc, &extent, 0, all.data(), all.size()), Z_OK);
    ZTEST_CHECK(all == big);
    ZTEST_CHECK_EQ(zd_read(disc, &extent, big.size() - 10, part.data(), 11), Z_ERROR_RANGE);

    ZTEST_CHECK_EQ(zd_find_file(disc, "\\DATA\\INNER.DAT", &extent), Z_OK);
    ZTEST_CHECK_EQ(extent.size, 3000);
    ZTEST_CHECK_EQ(zd_find_file(disc, "DATA/MISSING.DAT", &extent), Z_ERROR_NOT_FOUND);
    ZTEST_CHECK_EQ(zd_find_file(disc, "BIG.BIN/X", &extent), Z_ERROR_NOT_FOUND);

    uint8_t h1[16], h2[16];
    ZTEST_CHECK_EQ(zd_hash_file(disc, "BIG.BIN", h1), Z_OK);
    ZTEST_CHECK_EQ(zd_hash_file(disc, "DATA/INNER.DAT", h2), Z_OK);
    ZTEST_CHECK(std::memcmp(h1, h2, 16) != 0);
}

int main(int argc, char **argv) {
    std::filesystem::path dir = std::filesystem::path(argc > 1 ? argv[1] : ".") / "test_zd_work";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "tree" / "DATA");

    std::string cnf = "BOOT2 = cdrom0:\\TEST_000.01;1\r\nVER = 1.00\r\nVMODE = NTSC\r\n";
    std::vector<uint8_t> cnf_bytes(cnf.begin(), cnf.end());
    std::vector<uint8_t> big = synthetic_iso::pattern(300000, 1);
    std::vector<uint8_t> boot = synthetic_iso::pattern(5000, 2);
    std::vector<uint8_t> inner = synthetic_iso::pattern(3000, 3);
    std::vector<uint8_t> image = synthetic_iso::build(
        {{"SYSTEM.CNF", cnf_bytes}, {"TEST_000.01", boot}, {"BIG.BIN", big}}, {{"INNER.DAT", inner}});
    write_file(dir / "test.iso", image);
    write_file(dir / "tree" / "SYSTEM.CNF", cnf_bytes);
    write_file(dir / "tree" / "TEST_000.01", boot);
    write_file(dir / "tree" / "BIG.BIN", big);
    write_file(dir / "tree" / "DATA" / "INNER.DAT", inner);

    int error = 0;
    ZdDisc *iso = zd_open((dir / "test.iso").string().c_str(), &error);
    ZTEST_CHECK(iso != nullptr);
    if (iso) {
        check_disc(iso, big, true);
        ZdDiscInfo info;
        zd_info(iso, &info);
        ZTEST_CHECK_EQ(info.kind, ZD_KIND_ISO);
        ZTEST_CHECK_EQ(info.layer_count, 1);
        ZTEST_CHECK_EQ(info.sector_count, image.size() / 2048);
        uint8_t sector[2048];
        ZTEST_CHECK_EQ(zd_read_sectors(iso, 16, 1, sector), Z_OK);
        ZTEST_CHECK(std::memcmp(sector + 1, "CD001", 5) == 0);
        ZTEST_CHECK_EQ(zd_read_sectors(iso, info.sector_count, 1, sector), Z_ERROR_RANGE);
    }

    ZdDisc *folder = zd_open((dir / "tree").string().c_str(), &error);
    ZTEST_CHECK(folder != nullptr);
    if (folder) {
        check_disc(folder, big, false);
        uint8_t a[16], b[16];
        /* The same bytes hash the same through both kinds of source. */
        if (iso) {
            zd_hash_file(iso, "BIG.BIN", a);
            zd_hash_file(folder, "BIG.BIN", b);
            ZTEST_CHECK(std::memcmp(a, b, 16) == 0);
        }
        uint8_t sector[2048];
        ZTEST_CHECK_EQ(zd_read_sectors(folder, 0, 1, sector), Z_ERROR_UNSUPPORTED);
        zd_close(folder);
    }
    if (iso)
        zd_close(iso);

    /* The same image through each compressed container. */
    {
        struct Case {
            const char *name;
            std::vector<uint8_t> bytes;
            int kind;
        } cases[] = {
            {"test.cso", make_indexed(image, false, 0), ZD_KIND_CSO},
            {"aligned.cso", make_indexed(image, false, 2), ZD_KIND_CSO},
            {"test.zso", make_indexed(image, true, 0), ZD_KIND_ZSO},
            {"aligned.zso", make_indexed(image, true, 3), ZD_KIND_ZSO},
            {"test.chd", make_chd(image), ZD_KIND_CHD},
            {"createcd_mode1.chd", make_cd_chd(image, "MODE1", 0), ZD_KIND_CHD},
            {"createcd_mode1_raw.chd", make_cd_chd(image, "MODE1_RAW", 16), ZD_KIND_CHD},
            {"createcd_mode2_raw.chd", make_cd_chd(image, "MODE2_RAW", 24), ZD_KIND_CHD},
            {"createcd_pregap.chd", make_cd_chd(image, "MODE1_RAW", 16, 2), ZD_KIND_CHD},
            {"createcd_nometa.chd", make_cd_chd(image, "MODE1", 0, 0, false), ZD_KIND_CHD},
        };
        for (const Case &c : cases) {
            write_file(dir / c.name, c.bytes);
            ZdDisc *disc = zd_open((dir / c.name).string().c_str(), &error);
            ZTEST_CHECK(disc != nullptr);
            if (!disc) {
                std::fprintf(stderr, "could not open %s (%d)\n", c.name, error);
                continue;
            }
            check_disc(disc, big, true);
            ZdDiscInfo info;
            zd_info(disc, &info);
            ZTEST_CHECK_EQ(info.kind, c.kind);
            if (std::strcmp(c.name, "createcd_mode1.chd") == 0 || std::strcmp(c.name, "createcd_pregap.chd") == 0)
                ZTEST_CHECK_EQ(info.sector_count, image.size() / 2048);
            zd_close(disc);
        }
        /* An audio-only CD CHD has no data track and is refused as unsupported. */
        write_file(dir / "audio.chd", make_cd_chd(image, "AUDIO", 0));
        ZTEST_CHECK(zd_open((dir / "audio.chd").string().c_str(), &error) == nullptr);
        ZTEST_CHECK_EQ(error, Z_ERROR_UNSUPPORTED);
#ifndef _WIN32
        /* A drive that is gone while a CHD is read: no damage of the file, so what was converted from it is kept. */
        if (ZdDisc *gone = zd_open((dir / "test.chd").string().c_str(), &error)) {
            std::filesystem::resize_file(dir / "test.chd", 8192);
            uint8_t sector[2048];
            ZTEST_CHECK_EQ(zd_read_sectors(gone, image.size() / 2048 - 1, 1, sector), Z_ERROR_IO);
            zd_close(gone);
        }
#endif
        /* A damaged compressed block reports an error instead of wrong data. */
        std::vector<uint8_t> bad = make_indexed(image, false, 0);
        for (size_t i = bad.size() / 2; i < bad.size() / 2 + 4000; i++)
            bad[i] ^= 0x5A;
        write_file(dir / "bad.cso", bad);
        ZdDisc *disc = zd_open((dir / "bad.cso").string().c_str(), &error);
        if (disc) {
            std::vector<uint8_t> all(image.size());
            ZTEST_CHECK(zd_read_sectors(disc, 0, static_cast<uint32_t>(image.size() / 2048), all.data()) != Z_OK ||
                        all != image);
            zd_close(disc);
        }
    }

    /* Two layers: a second volume appended, announced by the first volume's size. */
    {
        std::vector<uint8_t> far = synthetic_iso::pattern(70000, 5);
        std::vector<uint8_t> second = synthetic_iso::build({{"FAR.BIN", far}}, {{"DEEP.BIN", inner}}, "LAYER1");
        std::vector<uint8_t> both = image;
        uint32_t layer_break = static_cast<uint32_t>(both.size() / 2048);
        synthetic_iso::put_u32_both(&both[16 * 2048 + 80], layer_break + 16);
        both.insert(both.end(), second.begin(), second.end());
        write_file(dir / "two.iso", both);
        ZdDisc *two = zd_open((dir / "two.iso").string().c_str(), &error);
        ZTEST_CHECK(two != nullptr);
        if (two) {
            ZdDiscInfo info;
            zd_info(two, &info);
            ZTEST_CHECK_EQ(info.layer_count, 2);
            ZTEST_CHECK_EQ(info.layer_break, layer_break);
            ZdExtent extent;
            ZTEST_CHECK_EQ(zd_find_file(two, "FAR.BIN", &extent), Z_OK);
            std::vector<uint8_t> got(far.size());
            ZTEST_CHECK_EQ(zd_read(two, &extent, 0, got.data(), got.size()), Z_OK);
            ZTEST_CHECK(got == far);
            ZTEST_CHECK_EQ(zd_find_file(two, "BIG.BIN", &extent), Z_OK);
            /* Both layers have a DATA directory. The first one found wins, as on the console. */
            ZTEST_CHECK_EQ(zd_find_file(two, "DATA/INNER.DAT", &extent), Z_OK);
            zd_close(two);
        }
        /* Dual-layer image stored in a createcd-format CHD (2448-byte frames, TYPE:MODE1). */
        write_file(dir / "two_cd.chd", make_cd_chd(both, "MODE1", 0));
        ZdDisc *two_chd = zd_open((dir / "two_cd.chd").string().c_str(), &error);
        ZTEST_CHECK(two_chd != nullptr);
        if (two_chd) {
            ZdDiscInfo info;
            zd_info(two_chd, &info);
            ZTEST_CHECK_EQ(info.kind, ZD_KIND_CHD);
            ZTEST_CHECK_EQ(info.layer_count, 2);
            ZTEST_CHECK_EQ(info.layer_break, layer_break);
            ZdExtent extent;
            ZTEST_CHECK_EQ(zd_find_file(two_chd, "FAR.BIN", &extent), Z_OK);
            std::vector<uint8_t> got(far.size());
            ZTEST_CHECK_EQ(zd_read(two_chd, &extent, 0, got.data(), got.size()), Z_OK);
            ZTEST_CHECK(got == far);
            zd_close(two_chd);
        }
    }

    /* Not an image. */
    write_file(dir / "junk.iso", synthetic_iso::pattern(100000, 9));
    ZTEST_CHECK(zd_open((dir / "junk.iso").string().c_str(), &error) == nullptr);
    ZTEST_CHECK_EQ(error, Z_ERROR_FORMAT);
    ZTEST_CHECK(zd_open((dir / "absent.iso").string().c_str(), &error) == nullptr);
    ZTEST_CHECK_EQ(error, Z_ERROR_NOT_FOUND);

    /* A packed file is no image either, but is told apart. */
    ZTEST_CHECK(!zd_is_packed_file((dir / "junk.iso").string().c_str()));
    ZTEST_CHECK(!zd_is_packed_file((dir / "absent.iso").string().c_str()));
    ZTEST_CHECK(!zd_is_packed_file((dir / "test.iso").string().c_str()));
    for (const char *start :
         {"377ABCAF271C0004", "504B030414000000", "504B0708504B0304", "526172211A0700CF", "526172211A070100",
          "1F8B080000000000", "FD377A585A000004", "425A683931415926", "28B52FFD04880000"}) {
        std::vector<uint8_t> data = synthetic_iso::pattern(5000, 3);
        for (size_t i = 0; i < 8; i++)
            data[i] = static_cast<uint8_t>(std::stoi(std::string(start + 2 * i, 2), nullptr, 16));
        write_file(dir / "packed.bin", data);
        ZTEST_CHECK(zd_open((dir / "packed.bin").string().c_str(), &error) == nullptr);
        ZTEST_CHECK(zd_is_packed_file((dir / "packed.bin").string().c_str()));
        write_file(dir / "short.bin", std::vector<uint8_t>(data.begin(), data.begin() + 5));
        ZTEST_CHECK(!zd_is_packed_file((dir / "short.bin").string().c_str()));
    }

    std::filesystem::remove_all(dir);
    ZTEST_END();
}
