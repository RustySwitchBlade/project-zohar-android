/* The packed file coder, the resumable pack writer and a whole conversion of a synthetic disc. */
#include "../base/services/disc/zd_internal.h"
#include "packed_files.h"
#include "synthetic_iso.h"
#include "conversion.h"
#include "engine/zgc_arx.h"
#include "x1_convert.h"
#include "zohar/zfs.h"
#include "ztest.h"

#include <algorithm>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#if defined(__linux__)
#include <sys/resource.h>
#endif

static void write_file(const std::filesystem::path &path, const std::vector<uint8_t> &data) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
}

static void dir_record(std::vector<uint8_t> &d, int up, const char *name) {
    d.push_back(static_cast<uint8_t>(0x80 | (2 + std::strlen(name))));
    d.push_back(static_cast<uint8_t>(up));
    d.insert(d.end(), name, name + std::strlen(name));
}
static void file_record(std::vector<uint8_t> &d, const char *name, uint32_t sector, uint32_t stored, int unpacked) {
    d.push_back(static_cast<uint8_t>((unpacked >= 0 ? 0x40 : 0) | (1 + std::strlen(name))));
    d.insert(d.end(), name, name + std::strlen(name));
    for (int i = 0; i < 3; i++)
        d.push_back(static_cast<uint8_t>(sector >> (8 * i)));
    for (int i = 0; i < 4; i++)
        d.push_back(static_cast<uint8_t>(stored >> (8 * i)));
    if (unpacked >= 0)
        for (int i = 0; i < 3; i++)
            d.push_back(static_cast<uint8_t>(unpacked >> (8 * i)));
}

/* Model-like data: many repeated words, some unique ones. */
static std::vector<uint8_t> wordy(size_t words, uint32_t seed) {
    std::vector<uint8_t> data(words * 4);
    uint32_t x = seed;
    for (size_t i = 0; i < words; i++) {
        x = x * 1664525u + 1013904223u;
        uint32_t pick = (x >> 16) % 48; /* 40 frequent values of varying frequency, the rest unique */
        uint32_t value = pick < 40 ? 0x3F800000u + (pick * pick % 37) * 0x1000u : x;
        std::memcpy(&data[i * 4], &value, 4);
    }
    return data;
}

struct Group {
    std::vector<uint8_t> directory, data;
    uint32_t next_sector = 1;
    void add(const char *name, const std::vector<uint8_t> &stored, int unpacked) {
        file_record(directory, name, next_sector, static_cast<uint32_t>(stored.size()), unpacked);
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

int main(int argc, char **argv) {
    std::filesystem::path dir = std::filesystem::path(argc > 1 ? argv[1] : ".") / "test_x1_convert_work";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "disc");
    std::filesystem::create_directories(dir / "out");

    /* ---- The packed file coder ---- */
    for (size_t words : {1u, 2u, 31u, 1000u, 50000u}) {
        std::vector<uint8_t> plain = wordy(words, static_cast<uint32_t>(words)), expanded;
        std::vector<uint8_t> packed = zgc::arx_pack(plain.data(), plain.size());
        ZTEST_CHECK(zgc::arx_is_packed(packed.data(), packed.size()));
        ZTEST_CHECK_EQ(zgc::arx_expanded_size(packed.data()), plain.size());
        ZTEST_CHECK(zgc::arx_expand(packed.data(), packed.size(), expanded));
        ZTEST_CHECK(expanded == plain);
        /* A size that is not a multiple of four, as some volumes on the disc have. */
        plain.resize(plain.size() - 2);
        packed = zgc::arx_pack(plain.data(), plain.size());
        ZTEST_CHECK_EQ(zgc::arx_expanded_size(packed.data()), plain.size());
        ZTEST_CHECK(zgc::arx_expand(packed.data(), packed.size(), expanded));
        ZTEST_CHECK(expanded == plain);
        if (words == 50000)
            ZTEST_CHECK(packed.size() < plain.size() / 2); /* frequent words cost a few bits */
    }
    {
        /* A stream cut short, as on a disc rebuilt by other tools: refused, unless the caller lets
         * it read zero words past the end, which a trailing run of zero words then decodes to. */
        std::vector<uint8_t> plain = wordy(1000, 7), expanded;
        plain.resize(plain.size() + 64, 0);
        std::vector<uint8_t> packed = zgc::arx_pack(plain.data(), plain.size());
        std::vector<uint8_t> cut(packed.begin(), packed.end() - 4);
        size_t past_end = 99;
        ZTEST_CHECK(zgc::arx_expand(packed.data(), packed.size(), expanded, &past_end) && past_end == 0);
        ZTEST_CHECK(!zgc::arx_expand(cut.data(), cut.size(), expanded));
        ZTEST_CHECK(zgc::arx_expand(cut.data(), cut.size(), expanded, &past_end));
        ZTEST_CHECK(past_end >= 1 && expanded.size() == plain.size());
        /* More than a sector short. */
        std::vector<uint8_t> large = wordy(20000, 8);
        packed = zgc::arx_pack(large.data(), large.size());
        std::vector<uint8_t> far(packed.begin(), packed.begin() + 34 * 4 + 8);
        ZTEST_CHECK(packed.size() > far.size() + 4096);
        ZTEST_CHECK(!zgc::arx_expand(far.data(), far.size(), expanded, &past_end));
    }
    {
        /* A hand-built stream: table entry 0 (code 1 0 0), a literal, table entry 29 (code 1 1 1 1 0 1111). */
        std::vector<uint8_t> packed(34 * 4 + 8, 0);
        auto put = [&](size_t word, uint32_t v) { std::memcpy(&packed[word * 4], &v, 4); };
        put(0, 0x00585241);
        put(1, 12);
        put(2, static_cast<uint32_t>(packed.size()));
        for (uint32_t i = 0; i < 30; i++)
            put(4 + i, 0x1000 + i);
        /* bits: 100 0 111101111 -> 1000 1111 0111 1000 ... */
        put(34, 0x8F780000u);
        put(35, 0xCAFEF00Du);
        std::vector<uint8_t> expanded;
        ZTEST_CHECK(zgc::arx_expand(packed.data(), packed.size(), expanded));
        uint32_t words[3] = {};
        if (expanded.size() == 12)
            std::memcpy(words, expanded.data(), 12);
        ZTEST_CHECK_EQ(words[0], 0x1000);
        ZTEST_CHECK_EQ(words[1], 0xCAFEF00Du);
        ZTEST_CHECK_EQ(words[2], 0x1000 + 29);
        /* Damage: a stream that ends early, and a file that is not packed. */
        packed.resize(34 * 4 + 4);
        ZTEST_CHECK(!zgc::arx_expand(packed.data(), packed.size(), expanded));
        std::vector<uint8_t> plain = wordy(100, 1);
        ZTEST_CHECK(!zgc::arx_is_packed(plain.data(), plain.size()));
    }

    /* ---- The resumable pack writer ---- */
    {
        std::string path = (dir / "resume.zpk").string();
        std::vector<uint8_t> a = synthetic_iso::pattern(700000, 1), b = synthetic_iso::pattern(50000, 2),
                             c = synthetic_iso::pattern(300000, 3);
        ZpkWriter *w = zpk_writer_open_resumable(path.c_str(), ZPK_KIND_MAIN, nullptr, 3);
        ZTEST_CHECK(w != nullptr);
        ZTEST_CHECK_EQ(zpk_writer_add(w, "a", a.data(), a.size(), 0, 0), Z_OK);
        ZTEST_CHECK_EQ(zpk_writer_add(w, "b", b.data(), b.size(), 0, 0), Z_OK);
        /* The run stops inside the third entry: the writer is never finished. */
        zpk_writer_begin(w, "c", 0, 0);
        zpk_writer_append(w, c.data(), 280000);
        ZTEST_CHECK(!std::filesystem::exists(path));
        ZTEST_CHECK(std::filesystem::exists(path + ".part") && std::filesystem::exists(path + ".journal"));
        /* (The writer's files are closed and kept, as a process that was killed leaves them.) */
        zpk_writer_suspend(w);

        w = zpk_writer_open_resumable(path.c_str(), ZPK_KIND_MAIN, nullptr, 3);
        ZTEST_CHECK_EQ(zpk_writer_entry_count(w), 2);
        ZTEST_CHECK(zpk_writer_has(w, "a", 0) && zpk_writer_has(w, "b", 0) && !zpk_writer_has(w, "c", 0));
        ZTEST_CHECK_EQ(zpk_writer_add(w, "c", c.data(), c.size(), 0, 0), Z_OK);
        ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);
        ZTEST_CHECK(std::filesystem::exists(path) && !std::filesystem::exists(path + ".part") &&
                    !std::filesystem::exists(path + ".journal"));
        int error = 0;
        ZpkPack *pack = zpk_open(path.c_str(), &error);
        ZTEST_CHECK(pack != nullptr);
        if (pack) {
            ZTEST_CHECK_EQ(zpk_entry_count(pack), 3);
            for (uint64_t i = 0; i < 3; i++)
                ZTEST_CHECK_EQ(zpk_verify_entry(pack, i), Z_OK);
            std::vector<uint8_t> got(c.size());
            ZTEST_CHECK_EQ(zpk_read(pack, static_cast<uint64_t>(zpk_find(pack, "c", 0)), 0, got.data(), got.size()),
                           Z_OK);
            ZTEST_CHECK(got == c);
            zpk_close(pack);
        }
    }

    /* What was begun with one disc is not continued with another, whose files have the same names. */
    {
        const std::string path = (dir / "other.zpk").string();
        const std::vector<uint8_t> a = synthetic_iso::pattern(60000, 1), b = synthetic_iso::pattern(60000, 2);
        const uint8_t first[16] = {1}, second[16] = {2};
        for (const uint8_t *disc : {first, first, second}) {
            ZpkWriter *w = zpk_writer_open_resumable(path.c_str(), ZPK_KIND_MAIN, disc, 3);
            ZTEST_CHECK(w != nullptr);
            static int run = 0;
            ZTEST_CHECK_EQ(zpk_writer_has(w, "a", 0), run++ == 1);
            if (!zpk_writer_has(w, "a", 0))
                ZTEST_CHECK_EQ(zpk_writer_add(w, "a", disc == first ? a.data() : b.data(), a.size(), 0, 0), Z_OK);
            zpk_writer_suspend(w);
        }
        ZpkWriter *w = zpk_writer_open_resumable(path.c_str(), ZPK_KIND_MAIN, second, 3);
        ZTEST_CHECK(zpk_writer_has(w, "a", 0));
        ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);
        int error = 0;
        ZpkPack *pack = zpk_open(path.c_str(), &error);
        ZTEST_CHECK(pack != nullptr);
        if (pack) {
            std::vector<uint8_t> got(b.size());
            ZTEST_CHECK_EQ(zpk_read(pack, 0, 0, got.data(), got.size()), Z_OK);
            ZTEST_CHECK(got == b);
            zpk_close(pack);
        }
    }

    /* Nor with another copy of the same disc. What told them apart is not in the finished pack. */
    {
        const std::string path = (dir / "copies.zpk").string();
        const std::vector<uint8_t> a = synthetic_iso::pattern(60000, 1);
        const uint8_t disc[16] = {1};
        const uint64_t sources[] = {7, 7, 0, 0, 9};
        const bool continued[] = {false, true, false, true, false};
        for (int i = 0; i < 5; i++) {
            ZpkWriter *w = zpk_writer_open_resumable_from(path.c_str(), ZPK_KIND_MAIN, disc, sources[i], 3);
            ZTEST_CHECK(w != nullptr);
            ZTEST_CHECK_EQ(zpk_writer_has(w, "a", 0), continued[i]);
            if (!zpk_writer_has(w, "a", 0))
                ZTEST_CHECK_EQ(zpk_writer_add(w, "a", a.data(), a.size(), 0, 0), Z_OK);
            if (i < 4)
                zpk_writer_suspend(w);
            else
                ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);
        }
        std::ifstream pack(path, std::ios::binary);
        char header[64] = {};
        pack.read(header, sizeof(header));
        ZTEST_CHECK(std::all_of(header + 56, header + 64, [](char c) { return c == 0; }));
        pack.close();
        /* Finished, but without its name: it goes on. */
        ZpkWriter *w = zpk_writer_open_resumable_from((path + "2").c_str(), ZPK_KIND_MAIN, disc, 7, 3);
        ZTEST_CHECK_EQ(zpk_writer_add(w, "a", a.data(), a.size(), 0, 0), Z_OK);
        zpk_writer_suspend(w);
        std::filesystem::rename(path, path + "2.part");
        w = zpk_writer_open_resumable_from((path + "2").c_str(), ZPK_KIND_MAIN, disc, 7, 3);
        ZTEST_CHECK(zpk_writer_has(w, "a", 0));
        ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);
    }

#if defined(__linux__)
    /* A drive that is full: the end of the file written before is lost with the one that does not fit, so it does not
     * count as complete either. */
    {
        const std::string path = (dir / "full.zpk").string();
        const std::vector<uint8_t> a = synthetic_iso::pattern(60000, 1), b = synthetic_iso::pattern(60000, 2);
        std::signal(SIGXFSZ, SIG_IGN);
        rlimit before = {};
        getrlimit(RLIMIT_FSIZE, &before);
        rlimit small = before;
        small.rlim_cur = 58000;
        ZpkWriter *w = zpk_writer_open_resumable(path.c_str(), ZPK_KIND_MAIN, nullptr, 3);
        setrlimit(RLIMIT_FSIZE, &small);
        int result = zpk_writer_add(w, "a", a.data(), a.size(), 0, ZPK_ENTRY_RAW);
        if (result == Z_OK)
            result = zpk_writer_add(w, "b", b.data(), b.size(), 0, ZPK_ENTRY_RAW);
        ZTEST_CHECK_EQ(result, Z_ERROR_IO);
        zpk_writer_suspend(w);
        setrlimit(RLIMIT_FSIZE, &before);
        w = zpk_writer_open_resumable(path.c_str(), ZPK_KIND_MAIN, nullptr, 3);
        for (const char *key : {"a", "b"})
            if (!zpk_writer_has(w, key, 0))
                ZTEST_CHECK_EQ(zpk_writer_add(w, key, (*key == 'a' ? a : b).data(), 60000, 0, ZPK_ENTRY_RAW), Z_OK);
        ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);
        int error = 0;
        ZpkPack *pack = zpk_open(path.c_str(), &error);
        ZTEST_CHECK(pack != nullptr);
        if (pack) {
            ZTEST_CHECK_EQ(zpk_entry_count(pack), 2);
            for (uint64_t i = 0; i < zpk_entry_count(pack); i++)
                ZTEST_CHECK_EQ(zpk_verify_entry(pack, i), Z_OK);
            zpk_close(pack);
        }
    }
#endif

    /* ---- A whole conversion of a synthetic disc, interrupted and resumed ---- */
    std::string cnf = "BOOT2 = cdrom0:\\TEST_000.01;1\r\n";
    write_file(dir / "disc" / "SYSTEM.CNF", std::vector<uint8_t>(cnf.begin(), cnf.end()));
    write_file(dir / "disc" / "TEST_000.01", synthetic_iso::pattern(4000, 9));
    std::vector<uint8_t> font = synthetic_iso::pattern(10000, 1), model = wordy(6000, 5),
                         movie = synthetic_iso::pattern(600000, 7), script = synthetic_iso::pattern(3333, 8),
                         voice = wordy(2500, 6);
    std::vector<uint8_t> model_packed = zgc::arx_pack(model.data(), model.size());
    std::vector<uint8_t> voice_packed = zgc::arx_pack(voice.data(), voice.size());
    Group g0, g1, g2;
    g0.add("font1.tex", font, -1);
    dir_record(g0.directory, 0, "chr");
    g0.add("pc01.chr", model_packed, static_cast<int>(model.size()));
    g0.write(dir / "disc", 0);
    dir_record(g1.directory, 0, "mov");
    g1.add("op.pss", movie, -1);
    dir_record(g1.directory, 1, "sce");
    g1.add("ev01.evt", script, -1);
    g1.write(dir / "disc", 1);
    dir_record(g2.directory, 0, "snd");
    g2.add("v.vds", voice_packed, static_cast<int>(voice.size()));
    g2.write(dir / "disc", 2);

    int error = 0;
    ZdDisc *disc = zd_open((dir / "disc").string().c_str(), &error);
    ZTEST_CHECK(disc != nullptr);
    x1::DiscIdentity id;
    ZTEST_CHECK_EQ(x1::identify(disc, id), Z_OK);
    /* A boot program of no release of the game, whose data the catalog does not name. */
    ZTEST_CHECK(!id.release && !id.complete && !id.missing.empty());
    ZTEST_CHECK(id.variant.empty() && !id.difference.empty());
    ZTEST_CHECK_EQ(id.file_count[0] + id.file_count[1] + id.file_count[2], 5);

    x1::ConvertOptions options;
    options.output_dir = (dir / "out").string();
    x1::ConvertReport report;
    /* A disc that is not complete is refused unless the caller skips the checks. */
    ZTEST_CHECK_EQ(x1::convert_main_pack(disc, options, report), Z_ERROR_UNSUPPORTED);
    options.skip_checks = true;
    options.stop_after_files = 2;
    report = {};
    ZTEST_CHECK_EQ(x1::convert_main_pack(disc, options, report), Z_ERROR_BUSY);
    ZTEST_CHECK_EQ(report.files_written, 2);
    ZTEST_CHECK(!std::filesystem::exists(dir / "out" / "main.zpk"));
    options.stop_after_files = 0;
    int progress_calls = 0;
    options.progress = [&](const x1::ConvertProgress &) { progress_calls++; };
    report = {};
    ZTEST_CHECK_EQ(x1::convert_main_pack(disc, options, report), Z_OK);
    ZTEST_CHECK_EQ(report.files_resumed, 2);
    ZTEST_CHECK_EQ(report.files_written, 3);
    ZTEST_CHECK_EQ(progress_calls, 3);
    zd_close(disc);

    std::string verify_error;
    ZTEST_CHECK_EQ(verify_pack(report.pack_path, ConvertControl{}, verify_error), Z_OK);
    ZfsSystem *fs = zfs_create(1);
    ZTEST_CHECK_EQ(zfs_mount_pack(fs, report.pack_path.c_str(), 0, nullptr), Z_OK);
    auto read_all = [&](const char *key) {
        std::vector<uint8_t> data;
        ZfsFile *f = zfs_open(fs, key);
        if (f) {
            data.resize(static_cast<size_t>(zfs_size(f)));
            zfs_read(f, 0, data.data(), zfs_size(f));
            zfs_close(f);
        }
        return data;
    };
    ZTEST_CHECK(read_all("data\\font1.tex") == font);
    ZTEST_CHECK(read_all("data\\chr\\pc01.chr") == model); /* stored expanded */
    ZTEST_CHECK(read_all("data\\mov\\op.pss") == movie);
    ZTEST_CHECK(read_all("data\\sce\\ev01.evt") == script);
    ZTEST_CHECK(read_all("data\\snd\\v.vds") == voice);
    ZfsFile *movie_file = zfs_open(fs, "data\\mov\\op.pss");
    ZTEST_CHECK(movie_file && (zfs_flags(movie_file) & ZPK_ENTRY_RAW));
    zfs_close(movie_file);
    std::vector<uint8_t> manifest = read_all(".manifest");
    std::string manifest_text(manifest.begin(), manifest.end());
    ZTEST_CHECK(manifest_text.find("entry_count = 5") != std::string::npos);
    ZTEST_CHECK(manifest_text.find("boot_file = \"TEST_000.01\"") != std::string::npos);
    zfs_destroy(fs);

    /* A damaged pack fails verification. */
    {
        std::ifstream in(report.pack_path, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        for (size_t i = 300; i < 340; i++)
            bytes[i] ^= 0xFF;
        write_file(dir / "out" / "damaged.zpk", bytes);
        ZTEST_CHECK(verify_pack((dir / "out" / "damaged.zpk").string(), ConvertControl{}, verify_error) != Z_OK);
    }

    /* ---- The same disc as an image of two layers in a packed file ---- */
    {
        std::vector<uint8_t> image = packed_files::two_layer_image(dir / "disc", '2');

        /* As little memory as makes the reads wait in the middle of files. */
        zd::PackedSizes sizes;
        sizes.ahead = 24 << 10;
        sizes.back = 6 << 10;
        sizes.piece = 4 << 10;
        sizes.start = 17 * 2048;
        sizes.keep = 8 << 10; /* not the movie's piece of the archive, which is hundreds of megabytes on a real disc */
        zd::packed_sizes(sizes);
        const std::vector<std::string> expected = packed_files::pack_entries(report.pack_path);
        ZTEST_CHECK_EQ(expected.size(), 6);
        const std::vector<packed_files::Item> files = {{"Disc.iso", image}};
        const std::string path = (dir / "disc.packed").string();
        options.output_dir = (dir / "out packed").string();
        options.progress = nullptr;
        std::filesystem::create_directories(options.output_dir);
        const auto out_file = [&](const char *name) {
            return std::filesystem::exists(std::filesystem::path(options.output_dir) / name);
        };
        for (const std::vector<uint8_t> &good :
             {packed_files::make_7z(files, {0x21}, {0}, packed_files::plain_lzma2(files)),
              packed_files::make_zip(files, 8)}) {
            /* Damaged in the movie, which the checksum shows, or a part that cannot be unpacked: nothing is left. */
            std::vector<uint8_t> bad = good;
            bad[bad.size() / 2] ^= 1;
            write_file(path, bad);
            ZdDisc *packed = zd_open(path.c_str(), &error);
            if (packed) {
                report = {};
                ZTEST_CHECK(x1::convert_main_pack(packed, options, report) != Z_OK);
                zd_close(packed);
            }
            ZTEST_CHECK(!out_file("main.zpk") && !out_file("main.zpk.part") && !out_file("main.zpk.journal"));

            /* Stopped at one moment after another, in the middle of files too, and each time continued. */
            write_file(path, good);
            struct Patience {
                int left;
            };
            const ZdWatch wait = [](void *user, uint64_t, uint64_t) {
                return static_cast<Patience *>(user)->left-- > 0;
            };
            int result = Z_ERROR_BUSY, stops = 0;
            for (int run = 0; result == Z_ERROR_BUSY && run < 3000; run += 3) {
                Patience patience = {run};
                packed = zd_open_watched(path.c_str(), false, wait, &patience, &error);
                result = error;
                if (packed) {
                    report = {};
                    result = x1::convert_main_pack(packed, options, report);
                    zd_close(packed);
                }
                stops += result == Z_ERROR_BUSY;
                ZTEST_CHECK(result == Z_OK || (result == Z_ERROR_BUSY && !out_file("main.zpk")));
            }
            ZTEST_CHECK_EQ(result, Z_OK);
            ZTEST_CHECK(stops > 20);
            ZTEST_CHECK(packed_files::pack_entries(report.pack_path) == expected);
            std::filesystem::remove(report.pack_path);
        }
        zd::packed_sizes({});

        /* An image that was not copied whole is not complete, though its directory names every file. */
        image.resize(image.size() - 3 * 2048);
        write_file(dir / "cut.iso", image);
        ZdDisc *cut = zd_open((dir / "cut.iso").string().c_str(), &error);
        ZTEST_CHECK(cut != nullptr);
        if (cut) {
            ZTEST_CHECK_EQ(x1::identify(cut, id), Z_OK);
            ZTEST_CHECK(id.missing.find("archive group 20 cannot be read") != std::string::npos);
            zd_close(cut);
        }
    }
    std::filesystem::remove_all(dir);
    ZTEST_END();
}
