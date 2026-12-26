#include "synthetic_iso.h"
#include "x1_archive.h"
#include "ztest.h"

#include <filesystem>
#include <fstream>

/* Builds a directory piece and a data piece and reads them back through a folder source. */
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

int main(int argc, char **argv) {
    std::filesystem::path dir = std::filesystem::path(argc > 1 ? argv[1] : ".") / "test_x1_archive_work";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    std::vector<uint8_t> a = synthetic_iso::pattern(3000, 1), b = synthetic_iso::pattern(5000, 2),
                         c = synthetic_iso::pattern(100, 3);
    std::vector<uint8_t> directory;
    directory.push_back(1); /* one directory sector */
    file_record(directory, "root.bin", 1, 3000, -1);
    dir_record(directory, 0, "chr");
    dir_record(directory, 0, "pc");
    file_record(directory, "model.chr", 3, 5000, 9000);
    dir_record(directory, 2, "map"); /* leaves pc and chr */
    file_record(directory, "m.id", 6, 100, -1);
    directory.push_back(0);
    directory.resize(2048, 0);
    /* Sectors 1-2 hold a, sector 3 on is split: the data piece ends after sector 3, the next piece continues. */
    std::vector<uint8_t> data(6 * 2048, 0);
    std::memcpy(&data[0], a.data(), a.size());
    std::memcpy(&data[2 * 2048], b.data(), b.size());
    std::memcpy(&data[5 * 2048], c.data(), c.size());
    auto write = [&](const char *name, const uint8_t *p, size_t n) {
        std::ofstream out(dir / name, std::ios::binary);
        out.write(reinterpret_cast<const char *>(p), static_cast<std::streamsize>(n));
    };
    write("ARCHIVE.00", directory.data(), directory.size());
    write("ARCHIVE.01", data.data(), 3 * 2048);
    write("ARCHIVE.02", data.data() + 3 * 2048, 3 * 2048);

    int error = 0;
    ZdDisc *disc = zd_open(dir.string().c_str(), &error);
    ZTEST_CHECK(disc != nullptr);
    x1::ArchiveGroup group;
    ZTEST_CHECK_EQ(group.open(disc, 0), Z_OK);
    ZTEST_CHECK_EQ(group.files().size(), 3);
    if (group.files().size() == 3) {
        const auto &f = group.files();
        ZTEST_CHECK_STR(f[0].path.c_str(), "data\\root.bin");
        ZTEST_CHECK_STR(f[1].path.c_str(), "data\\chr\\pc\\model.chr");
        ZTEST_CHECK_STR(f[2].path.c_str(), "data\\map\\m.id");
        ZTEST_CHECK(f[1].packed && f[1].unpacked_size == 9000 && !f[0].packed);
        std::vector<uint8_t> got(5000);
        /* This file crosses from the first data piece into the second. */
        ZTEST_CHECK_EQ(group.read(f[1], 0, got.data(), 5000), Z_OK);
        ZTEST_CHECK(got == b);
        ZTEST_CHECK_EQ(group.read(f[2], 0, got.data(), 100), Z_OK);
        ZTEST_CHECK(std::memcmp(got.data(), c.data(), 100) == 0);
        ZTEST_CHECK_EQ(group.read(f[2], 50, got.data(), 51), Z_ERROR_RANGE);
        /* By their places on the disc: the same files, and never a step back. */
        const std::vector<const x1::ArchiveFile *> placed = group.files_by_position();
        ZTEST_CHECK_EQ(placed.size(), 3);
        for (size_t i = 1; i < placed.size(); i++)
            ZTEST_CHECK(placed[i - 1]->sector < placed[i]->sector);
    }
    x1::ArchiveGroup absent;
    ZTEST_CHECK_EQ(absent.open(disc, 1), Z_ERROR_NOT_FOUND);
    zd_close(disc);
    std::filesystem::remove_all(dir);
    ZTEST_END();
}
