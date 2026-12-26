/* Disc images inside 7z and zip files (zd_packed.cpp): the methods that are read, the files that are refused, damaged
 * ones, and the reading itself with so little memory that a small image needs what a large one does. */
#include "../base/services/disc/zd_internal.h"
#include "packed_files.h"
#include "synthetic_iso.h"
#include "zohar/zd.h"
#include "ztest.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace packed_files;

/* The practice image below, packed by 7-Zip: with a dictionary of 4 KiB (-m0=lzma:d=4k and -m0=lzma2:d=4k), and as
 * a zip with the method that Windows uses for large files (-tzip -mm=deflate64). */
// clang-format off
static const char kLzma7z[] =
    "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"
    "AA==";
static const char kLzma27z[] =
    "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"
    "AQAggLSBAAA=";
static const char kDeflate64Zip[] =
    "UEsDBBUAAAAJAHOjmV0PEyChrAwAAAAQAwAJAAAAc3RlcHMuaXNv5NfrSlRRGIfxrWmNjmPpjGmWNWlZmkx7gqKSAg9TGThGM0iGlJiJdLCSiIiI"
    "iAiJiIiIiIiIiIguwGvyJmp0MBEkSXyweH5f/uvwsvf69q4V6Onp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp"
    "6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6enp6a23kp7e"
    "MEyXBCvJDWXzZzL5vp7k8hbqzizEGmgOauezEJG5iCxslBZj5VPr6enp6enp/cHP+f4f6Onp6enp6fms/MZesaKkNYgXh/HlK8p6u/JdQSpIFKeJ"
    "Y8Wcj0VVuaFcPtOf6sme6kwXquuKy3XT8flPTy+tjuUzufzlMAxTYboz3R40FJcbRmbnYnZkaXVFd9/pVHdftlN/09HT09PT01vU/Lt3r77/dwRH"
    "isMjM9G5iM4s/Ue0L5vNnE8VbgH6/qunp6enp/cP6R4YyB9KnkheGZu6dTM8PrzkWR2rHMycL2ymU2FYGPcP9GYKs2w+1xOrDPT09PT09PT+cyW0"
    "UtoGWhmtnLaRtokWoVXQKmlRWhUtRqumbaZtodXQamlxWoJWR9tKq6c10LbRGmnbaTtoTbSdtF20JG03rZnWQttD20trpe2j7ae10dppB5Y1uHYu"
    "0C7ShmmXaCO0UdoYbZw2sRqBnp6e3joopW2gldHKaRtpm2gRWgWtkhalVdFitGraZtoWWg2tlhanJWh1tK20eloDbRutkbadtoPWRNtJ20VL0nbT"
    "mmkttD20vbRW2j7aflobrZ12gNaxrAtr5yJtmHaJNkIbpY3RxmkTtGu0G7RJ2m3aFO0u7R7tPu0B7SHtEe0x7QntKe0ZbZr2nPaC9pL2ivaa9ob2"
    "lvaO9p72gfaR9on2mfaF9pX2jfad9uMvlK5GOS1Ci9KqaTW0BK2e1khroiVpLbRWWhutg3aQdoh2mHaU1kk7Seui9dJO087S+mnnaDnaIG2INky7"
    "TBulXaVN0K7TJml3aL/Iue8WEeAAAMNnr7P3HtlZISEhKyEhRaKIRBTJylZkZJURsjLP3nudvc7M3uPszeFs/lFStqfU7/kG7xd4u2u9tD5af23Q"
    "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";
// clang-format on

static Bytes decode(const char *text) {
    static const std::string letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    Bytes out;
    uint32_t bits = 0;
    int have = 0;
    for (; *text && *text != '='; text++) {
        bits = bits << 6 | static_cast<uint32_t>(letters.find(*text));
        if ((have += 6) >= 8)
            out.push_back(static_cast<uint8_t>(bits >> (have -= 8)));
    }
    return out;
}

static Bytes steps(size_t size, uint32_t seed) {
    Bytes data(size);
    for (size_t i = 0; i < size; i++)
        data[i] = static_cast<uint8_t>((i / 97 + seed) * (1 + (i / 4096) % 5));
    return data;
}

/* Two layers, as a large disc has. */
static Bytes practice_image() {
    const std::string cnf = "BOOT2 = cdrom0:\\TEST_000.01;1\r\nVER = 1.00\r\nVMODE = NTSC\r\n";
    Bytes image = synthetic_iso::build(
        {{"SYSTEM.CNF", Bytes(cnf.begin(), cnf.end())}, {"TEST_000.01", steps(5000, 1)}, {"BIG.BIN", steps(60000, 2)}},
        {{"INNER.DAT", steps(3000, 3)}});
    const Bytes second = synthetic_iso::build({{"FAR.BIN", steps(40000, 5)}}, {{"DEEP.BIN", steps(3000, 3)}}, "LAYER1");
    synthetic_iso::put_u32_both(&image[16 * 2048 + 80], static_cast<uint32_t>(image.size() / 2048) + 16);
    image.insert(image.end(), second.begin(), second.end());
    return image;
}

static std::string g_path;

static ZdDisc *open_bytes(const Bytes &data, int *error, ZdWatch watch = nullptr) {
    std::ofstream(g_path, std::ios::binary)
        .write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
    return zd_open_watched(g_path.c_str(), false, watch, nullptr, error);
}

/* Reads the image in every way: file by file, from start to end, backwards. */
static void check_image(const char *what, const Bytes &packed, const Bytes &image) {
    int error = 0;
    ZdDisc *disc = open_bytes(packed, &error);
    if (!disc) {
        std::printf("%s: not opened, error %d\n", what, error);
        ZTEST_CHECK(disc != nullptr);
        return;
    }
    ZdDiscInfo info;
    zd_info(disc, &info);
    ZTEST_CHECK_EQ(info.kind, ZD_KIND_PACKED);
    ZTEST_CHECK_EQ(info.layer_count, 2);
    ZTEST_CHECK_EQ(info.sector_count, image.size() / 2048);
    ZTEST_CHECK_STR(info.boot_file, "TEST_000.01");
    bool same = true;
    for (const char *name : {"FAR.BIN", "BIG.BIN", "DATA/INNER.DAT", "SYSTEM.CNF"}) {
        ZdExtent extent;
        ZTEST_CHECK_EQ(zd_find_file(disc, name, &extent), Z_OK);
        Bytes got(extent.size);
        same = same && zd_read(disc, &extent, 0, got.data(), got.size()) == Z_OK &&
               std::equal(got.begin(), got.end(), image.begin() + static_cast<std::ptrdiff_t>(extent.location * 2048));
    }
    const uint32_t sectors = static_cast<uint32_t>(image.size() / 2048);
    const auto matches = [&](uint32_t at, uint32_t count) {
        Bytes got(count * 2048u);
        return zd_read_sectors(disc, at, count, got.data()) == Z_OK &&
               std::equal(got.begin(), got.end(), image.begin() + at * 2048);
    };
    for (uint32_t at = 0, count = 1; at < sectors; at += count, count = count % 7 + 1)
        same = same && matches(at, std::min(count, sectors - at));
    ZTEST_CHECK_EQ(zd_check(disc), Z_OK);
    for (uint32_t at = sectors - 3; at > 40; at -= 23)
        same = same && matches(at, 3);
    uint8_t sector[2048];
    ZTEST_CHECK_EQ(zd_read_sectors(disc, sectors, 1, sector), Z_ERROR_RANGE);
    if (!same)
        std::printf("%s: the image differs\n", what);
    ZTEST_CHECK(same);
    zd_close(disc);
}

static void check_refused(const char *what, const Bytes &packed, int expected) {
    int error = 0;
    ZdDisc *disc = open_bytes(packed, &error);
    if (disc || error != expected)
        std::printf("%s: %s, error %d\n", what, disc ? "opened" : "refused", error);
    ZTEST_CHECK(disc == nullptr);
    ZTEST_CHECK_EQ(error, expected);
    ZTEST_CHECK(zd_is_packed_file(g_path.c_str()));
    if (disc)
        zd_close(disc);
}

/* Reads whatever a damaged file gives. Only that this ends without harm is checked. */
static void read_damaged(const Bytes &packed) {
    int error = 0;
    ZdDisc *disc = open_bytes(packed, &error);
    if (!disc)
        return;
    ZdDiscInfo info;
    zd_info(disc, &info);
    Bytes got(16 * 2048);
    for (uint64_t at = 0; at + 16 <= info.sector_count && at < 200; at += 16)
        if (zd_read_sectors(disc, at, 16, got.data()) != Z_OK)
            break;
    zd_close(disc);
}

int main(int argc, char **argv) {
    const std::filesystem::path dir = std::filesystem::path(argc > 1 ? argv[1] : ".") / "test_zd_packed_work";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    g_path = (dir / "packed.bin").string();

    const Bytes image = practice_image(), note = steps(30000, 9);
    const std::vector<Item> one = {{"Disc.ISO", image}};
    const std::vector<Item> behind = {{"read me.txt", note}, {"Game (USA)/Disc.iso", image}, {"._Disc.iso", note}};
    /* A folder is an entry without contents, whatever its name. */
    const std::vector<Item> in_folder = {{"Disc.iso", {}}, {"Disc.iso/Disc.iso", image}};
    const auto in_a_row = [](const std::vector<Item> &files) {
        Bytes all;
        for (const Item &f : files)
            add(all, f.data);
        return all;
    };
    const Bytes lzma2_props = {0}; /* a dictionary of 4 KiB */

    /* First as the program reads, where all of this small image is kept from its first piece on, then with so little
     * memory that the ring wraps, reads wait and the unpacking starts again. */
    for (int small = 0; small < 2; small++) {
        if (small) {
            zd::PackedSizes sizes;
            sizes.ahead = 24 << 10;
            sizes.back = 6 << 10;
            sizes.piece = 4 << 10;
            sizes.start = 17 * 2048;
            zd::packed_sizes(sizes);
        }
        check_image("LZMA of 7-Zip", decode(kLzma7z), image);
        check_image("LZMA2 of 7-Zip", decode(kLzma27z), image);
        check_image("7z, plain LZMA2", make_7z(one, {0x21}, lzma2_props, plain_lzma2(one)), image);
        check_image("7z, LZMA2 behind another file", make_7z(behind, {0x21}, lzma2_props, plain_lzma2(behind)), image);
        /* A dictionary of 1 GiB, of which so small an image can only use a little. */
        check_image("7z, a large dictionary", make_7z(one, {0x21}, {36}, plain_lzma2(one)), image);
        check_image("7z, stored", make_7z(one, {0}, {}, image), image);
        check_image("7z, stored behind another file", make_7z(behind, {0}, {}, in_a_row(behind)), image);
        check_image("zip, deflated", make_zip(one, 8), image);
        check_image("deflate64 of 7-Zip", decode(kDeflate64Zip), image);
        check_image("zip, stored", make_zip(behind, 0), image);
        check_image("zip, a folder of the same name", make_zip(in_folder, 8), image);
        check_image("zip, large numbers", make_zip(behind, 8, 0, true), image);
    }

    /* Told apart: a file that is packed in a way that is not read, and one that is damaged. */
    check_refused("two discs",
                  make_7z({{"1.iso", image}, {"2.iso", image}}, {0}, {}, in_a_row({{"", image}, {"", image}})),
                  Z_ERROR_UNSUPPORTED);
    check_refused("two discs in a zip", make_zip({{"1.iso", image}, {"2.iso", image}}, 8), Z_ERROR_UNSUPPORTED);
    check_refused("no disc", make_7z({{"read me.txt", note}}, {0}, {}, note), Z_ERROR_UNSUPPORTED);
    check_refused("bzip2", make_7z(one, {4, 2, 2}, {}, image), Z_ERROR_UNSUPPORTED);
    check_refused("a password", make_zip(one, 8, 1), Z_ERROR_UNSUPPORTED);
    check_refused("bzip2 in a zip", make_zip(one, 12), Z_ERROR_UNSUPPORTED);
    for (const Bytes &whole : {decode(kLzma7z), make_zip(one, 8)})
        check_refused("not copied whole",
                      Bytes(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(whole.size() / 2)),
                      Z_ERROR_CORRUPT);
    {
        Bytes bad = make_7z(one, {0x21}, lzma2_props, plain_lzma2(one));
        bad[bad.size() - 9] ^= 1;
        check_refused("a wrong byte in the table of contents", bad, Z_ERROR_CORRUPT);
    }
    /* The first part of a file that was split is not damaged, and has to be put together first. */
    {
        const std::string whole_path = g_path;
        const Bytes whole = decode(kLzma7z);
        g_path = (dir / "Disc.7z.001").string();
        check_refused("a part", Bytes(whole.begin(), whole.begin() + 900), Z_ERROR_UNSUPPORTED);
        g_path = whole_path;
    }
    /* Images that were made to do harm: a directory full of itself, and a second layer that is the first again. */
    {
        Bytes bad = image;
        uint8_t *root = &bad[18 * 2048];
        for (size_t at = 0; at + 34 <= 2048; at += 34)
            synthetic_iso::put_record(root + at, "A", 18, 2048, true);
        int error = 0;
        ZdDisc *disc = open_bytes(make_zip({{"bad.iso", bad}}, 8), &error);
        if (disc)
            zd_close(disc);
        bad = image;
        synthetic_iso::put_u32_both(&bad[16 * 2048 + 80], 17);
        std::copy_n(bad.begin() + 16 * 2048, 2048, bad.begin() + 17 * 2048);
        synthetic_iso::put_record(&bad[17 * 2048 + 156], std::string(1, '\0'), 17, 2048, true);
        disc = open_bytes(make_zip({{"bad.iso", bad}}, 8), &error);
        ZTEST_CHECK(disc != nullptr);
        if (disc)
            zd_close(disc);
    }
    /* An iso only by its name: refused as no disc, and still as a packed file. */
    check_refused("no image inside", make_7z({{"text.iso", steps(200000, 1)}}, {0}, {}, steps(200000, 1)),
                  Z_ERROR_FORMAT);

    /* A wrong byte in a file, which only the checksum of the whole image shows. */
    for (const Bytes &packed : {make_7z(one, {0x21}, lzma2_props, plain_lzma2(one)), decode(kLzma7z), make_zip(one, 8),
                                decode(kDeflate64Zip), make_zip(one, 0), make_7z(one, {0}, {}, image)}) {
        Bytes bad = packed;
        bad[bad.size() / 2] ^= 0x10;
        int error = 0;
        ZdDisc *disc = open_bytes(bad, &error);
        int result = error;
        if (disc) {
            Bytes got(image.size());
            result = zd_read_sectors(disc, 0, static_cast<uint32_t>(image.size() / 2048), got.data());
            if (result == Z_OK)
                result = zd_check(disc);
            zd_close(disc);
        }
        ZTEST_CHECK_EQ(result, Z_ERROR_CORRUPT);
    }

    /* The check of a stored image reads all of it, and can be stopped. */
    {
        static bool stop;
        stop = false;
        int error = 0;
        ZdDisc *disc = open_bytes(make_zip(one, 0), &error, [](void *, uint64_t, uint64_t) { return !stop; });
        ZTEST_CHECK(disc != nullptr);
        if (disc) {
            stop = true;
            ZTEST_CHECK_EQ(zd_check(disc), Z_ERROR_BUSY);
            stop = false;
            ZTEST_CHECK_EQ(zd_check(disc), Z_OK);
            zd_close(disc);
        }
    }

    /* The mark: the same for the same file, another for a copy of it, none for an image that is not packed. */
    for (const Bytes &packed : {make_zip(one, 0), make_zip(one, 8)}) {
        uint64_t marks[3] = {};
        int error = 0;
        for (int i = 0; i < 3; i++) {
            ZdDisc *disc = i == 1 ? zd_open(g_path.c_str(), &error) : open_bytes(packed, &error);
            ZTEST_CHECK(disc != nullptr);
            if (disc) {
                marks[i] = zd_image_mark(disc);
                zd_close(disc);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        ZTEST_CHECK(marks[0] != 0 && marks[1] == marks[0] && marks[2] != 0 && marks[2] != marks[0]);
#ifndef _WIN32
        /* A copy that kept the date of the file, as many programs make it. */
        const auto date = std::filesystem::last_write_time(g_path);
        ZdDisc *copy = open_bytes(packed, &error);
        zd_close(copy);
        std::filesystem::last_write_time(g_path, date);
        copy = zd_open(g_path.c_str(), &error);
        ZTEST_CHECK(copy != nullptr && zd_image_mark(copy) != marks[2]);
        zd_close(copy);
#endif
        ZdDisc *disc = open_bytes(image, &error);
        ZTEST_CHECK(disc != nullptr && zd_image_mark(disc) == 0);
        if (disc)
            zd_close(disc);
    }

    /* A zip whose size for the image is too small, as macOS cuts that of an image of more than 4 GiB. */
    for (const bool cut : {false, true}) {
        Bytes zip = make_zip(one, 8, 8);
        const uint8_t central[] = {'P', 'K', 1, 2};
        const auto entry = std::search(zip.begin(), zip.end(), std::begin(central), std::end(central));
        ZTEST_CHECK(entry != zip.end());
        if (cut && entry != zip.end()) {
            Bytes size;
            put(size, 17 * 2048, 4);
            std::copy(size.begin(), size.end(), entry + 24);
        }
        if (cut)
            check_refused("a cut size", zip, Z_ERROR_UNSUPPORTED);
        else
            check_image("a zip that was written in one go", zip, image);
    }

    /* A damaged file, then a good one in its place: nothing of the first is taken for the second. */
    {
        const Bytes good = make_7z(one, {0x21}, lzma2_props, plain_lzma2(one));
        Bytes bad = good;
        bad[32 + 3 + 18 * 2048 + 40 * 3] ^= 0xFF; /* in the root directory */
        int error = 0;
        ZdDisc *disc = open_bytes(bad, &error);
        if (disc) {
            Bytes got(image.size());
            zd_read_sectors(disc, 0, static_cast<uint32_t>(image.size() / 2048), got.data());
            ZTEST_CHECK_EQ(zd_check(disc), Z_ERROR_CORRUPT);
            zd_close(disc);
        }
        check_image("a good file after a damaged one", good, image);
    }

    /* A quick look at an image that has to be unpacked: which disc it is, and nothing of what lies further on. */
    {
        zd::PackedSizes sizes;
        sizes.start = 17 * 2048;
        sizes.quick = 60 * 2048;
        zd::packed_sizes(sizes);
        std::ofstream(g_path, std::ios::binary) << "";
        for (const bool stored : {false, true}) {
            const Bytes packed = make_zip({{"quick.iso", image}}, stored ? 0 : 8);
            std::ofstream(g_path, std::ios::binary)
                .write(reinterpret_cast<const char *>(packed.data()), static_cast<std::streamsize>(packed.size()));
            int error = 0;
            ZdDisc *disc = zd_open_watched(g_path.c_str(), true, nullptr, nullptr, &error);
            ZTEST_CHECK(disc != nullptr);
            if (!disc)
                continue;
            ZdDiscInfo info;
            zd_info(disc, &info);
            /* A stored image can be read anywhere, so nothing is left out of it. */
            ZTEST_CHECK_EQ(info.partial, !stored);
            ZTEST_CHECK_EQ(info.layer_count, stored ? 2 : 1);
            ZTEST_CHECK_STR(info.boot_file, "TEST_000.01");
            uint8_t hash[16];
            ZTEST_CHECK_EQ(zd_hash_file(disc, "TEST_000.01", hash), Z_OK);
            uint8_t sector[2048];
            ZTEST_CHECK_EQ(zd_read_sectors(disc, info.sector_count - 1, 1, sector), stored ? Z_OK : Z_ERROR_RANGE);
            /* The memory given back in between changes nothing of what is read. */
            zd_rest(disc);
            ZTEST_CHECK_EQ(zd_read_sectors(disc, 30, 1, sector), Z_OK);
            ZTEST_CHECK(std::equal(sector, sector + 2048, image.begin() + 30 * 2048));
            zd_close(disc);
        }
    }

    /* A watch that says stop. It is not asked when the same file is opened again, whose disc was recognised before:
     * what that takes was kept. */
    {
        zd::packed_sizes({});
        const ZdWatch stop = [](void *, uint64_t, uint64_t) { return false; };
        const Bytes fresh = make_zip({{"another name.iso", image}}, 8);
        int error = 0;
        ZTEST_CHECK(open_bytes(fresh, &error, stop) == nullptr);
        ZTEST_CHECK_EQ(error, Z_ERROR_BUSY);
        ZdDisc *disc = open_bytes(fresh, &error);
        ZTEST_CHECK(disc != nullptr);
        if (disc)
            zd_close(disc);
        disc = zd_open_watched(g_path.c_str(), false, stop, nullptr, &error);
        ZTEST_CHECK(disc != nullptr);
        if (disc)
            zd_close(disc);
    }

    /* Each byte of the headers changed, with the checksums made right again. */
    {
        const Bytes good = make_7z(behind, {0x21}, lzma2_props, plain_lzma2(behind));
        uint64_t size = 0;
        for (int i = 0; i < 8; i++)
            size |= static_cast<uint64_t>(good[20 + static_cast<size_t>(i)]) << (8 * i);
        const size_t header = good.size() - static_cast<size_t>(size);
        for (size_t at = header; at < good.size(); at++)
            for (uint8_t value : {0x00, 0x01, 0x7F, 0x80, 0xFF}) {
                Bytes bad = good, start;
                bad[at] = value;
                put(start, crc(Bytes(bad.begin() + static_cast<std::ptrdiff_t>(header), bad.end())), 4);
                std::copy(start.begin(), start.end(), bad.begin() + 28);
                start.clear();
                put(start, crc(Bytes(bad.begin() + 12, bad.begin() + 32)), 4);
                std::copy(start.begin(), start.end(), bad.begin() + 8);
                read_damaged(bad);
            }
        /* The packed bytes themselves have no checksum of their own: their decoders see all of it. */
        for (const Bytes &whole : {decode(kDeflate64Zip), decode(kLzma7z), decode(kLzma27z)})
            for (size_t at = 40; at < whole.size() - 200; at += 7) {
                Bytes bad = whole;
                bad[at] ^= static_cast<uint8_t>(1 + at % 255);
                read_damaged(bad);
            }
        const Bytes zip = make_zip(behind, 8, 0, true);
        for (size_t at = zip.size() - 420; at < zip.size(); at++)
            for (uint8_t value : {0x00, 0x7F, 0xFF}) {
                Bytes bad = zip;
                bad[at] = value;
                read_damaged(bad);
            }
    }

    std::filesystem::remove_all(dir);
    ZTEST_END();
}
