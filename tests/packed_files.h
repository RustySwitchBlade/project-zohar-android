/* Builds 7z and zip files in memory for the tests of discs in packed files. */
#ifndef ZOHAR_PACKED_FILES_H
#define ZOHAR_PACKED_FILES_H

#include "synthetic_iso.h"
#include "zohar/zfs.h"

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES /* they would replace this project's Z_OK */
#include <miniz.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace packed_files {

using Bytes = std::vector<uint8_t>;

inline void put(Bytes &v, uint64_t x, int bytes) {
    for (int i = 0; i < bytes; i++)
        v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}
inline void add(Bytes &v, const Bytes &more) {
    v.insert(v.end(), more.begin(), more.end());
}
inline uint32_t crc(const Bytes &data) {
    return static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, data.data(), data.size()));
}

struct Item {
    std::string name;
    Bytes data;
};

/* A number of a 7z header. */
inline void number(Bytes &v, uint64_t x) {
    int more = 0;
    while (more < 8 && x >> (7 * more + 7))
        more++;
    const uint32_t ones = 0xFF00u >> more & 0xFF;
    v.push_back(static_cast<uint8_t>(ones | (more < 8 ? x >> (8 * more) : 0)));
    put(v, x, more);
}

/* A 7z with its files in one folder: the method's id and properties, and what it makes of the files in a row. */
inline Bytes make_7z(const std::vector<Item> &files, const Bytes &id, const Bytes &props, const Bytes &packed) {
    Bytes h = {1, 4, 6}, all;
    number(h, 0);
    add(h, {1, 9});
    number(h, packed.size());
    add(h, {0, 7, 11, 1, 0, 1, static_cast<uint8_t>(id.size() | (props.empty() ? 0 : 0x20))});
    add(h, id);
    if (!props.empty()) {
        number(h, props.size());
        add(h, props);
    }
    for (const Item &f : files)
        add(all, f.data);
    h.push_back(12);
    number(h, all.size());
    add(h, {0, 8, 13});
    number(h, files.size());
    h.push_back(9);
    for (size_t i = 0; i + 1 < files.size(); i++)
        number(h, files[i].data.size());
    add(h, {10, 1});
    for (const Item &f : files)
        put(h, crc(f.data), 4);
    add(h, {0, 0, 5});
    number(h, files.size());
    Bytes names = {0};
    for (const Item &f : files) {
        for (char c : f.name)
            put(names, static_cast<uint8_t>(c), 2);
        put(names, 0, 2);
    }
    h.push_back(17);
    number(h, names.size());
    add(h, names);
    add(h, {0, 0});
    Bytes start, out = {'7', 'z', 0xBC, 0xAF, 0x27, 0x1C, 0, 4};
    put(start, packed.size(), 8);
    put(start, h.size(), 8);
    put(start, crc(h), 4);
    put(out, crc(start), 4);
    add(out, start);
    add(out, packed);
    add(out, h);
    return out;
}

/* An LZMA2 stream that only has plain chunks. */
inline Bytes plain_lzma2(const std::vector<Item> &files) {
    Bytes all, out;
    for (const Item &f : files)
        add(all, f.data);
    for (size_t at = 0; at < all.size();) {
        const size_t n = std::min<size_t>(all.size() - at, 5000);
        add(out,
            {static_cast<uint8_t>(at == 0 ? 1 : 2), static_cast<uint8_t>((n - 1) >> 8), static_cast<uint8_t>(n - 1)});
        out.insert(out.end(), all.begin() + static_cast<std::ptrdiff_t>(at),
                   all.begin() + static_cast<std::ptrdiff_t>(at + n));
        at += n;
    }
    out.push_back(0);
    return out;
}

/* A zip. big: every number in the fields for more than 4 GiB. */
inline Bytes make_zip(const std::vector<Item> &files, uint16_t method, uint16_t flags = 0, bool big = false) {
    Bytes out, table;
    for (const Item &f : files) {
        Bytes packed = f.data;
        if (method == 8) {
            size_t n = 0;
            void *p = tdefl_compress_mem_to_heap(f.data.data(), f.data.size(), &n, TDEFL_DEFAULT_MAX_PROBES);
            packed.assign(static_cast<uint8_t *>(p), static_cast<uint8_t *>(p) + n);
            mz_free(p);
        }
        const uint64_t at = out.size();
        Bytes common; /* of both headers */
        put(common, 45, 2);
        put(common, flags, 2);
        put(common, method, 2);
        put(common, 0, 4);
        put(common, crc(f.data), 4);
        put(common, big ? 0xFFFFFFFF : packed.size(), 4);
        put(common, big ? 0xFFFFFFFF : f.data.size(), 4);
        put(common, f.name.size(), 2);
        put(out, 0x04034B50, 4);
        add(out, common);
        put(out, 5, 2); /* an extra field that the table has not */
        out.insert(out.end(), f.name.begin(), f.name.end());
        add(out, {0x55, 0x54, 1, 0, 9});
        add(out, packed);
        put(table, 0x02014B50, 4);
        put(table, 45, 2);
        add(table, common);
        put(table, big ? 28 : 0, 2);
        put(table, 3, 2);
        put(table, 0, 8);
        put(table, big ? 0xFFFFFFFF : at, 4);
        table.insert(table.end(), f.name.begin(), f.name.end());
        if (big) {
            put(table, 1, 2);
            put(table, 24, 2);
            put(table, f.data.size(), 8);
            put(table, packed.size(), 8);
            put(table, at, 8);
        }
        add(table, {'P', 'K', '!'});
    }
    const uint64_t at = out.size();
    add(out, table);
    if (big) {
        const uint64_t record = out.size();
        put(out, 0x06064B50, 4);
        put(out, 44, 8);
        put(out, 45 | 45 << 16, 4);
        put(out, 0, 8);
        put(out, files.size(), 8);
        put(out, files.size(), 8);
        put(out, table.size(), 8);
        put(out, at, 8);
        put(out, 0x07064B50, 4);
        put(out, 0, 4);
        put(out, record, 8);
        put(out, 1, 4);
    }
    put(out, 0x06054B50, 4);
    put(out, 0, 4);
    put(out, big ? 0xFFFF : files.size(), 2);
    put(out, big ? 0xFFFF : files.size(), 2);
    put(out, big ? 0xFFFFFFFF : table.size(), 4);
    put(out, big ? 0xFFFFFFFF : at, 4);
    put(out, 9, 2);
    add(out, {'a', ' ', 'c', 'o', 'm', 'm', 'e', 'n', 't'});
    return out;
}

/* The files of a folder disc as an image of two layers, with the pieces of the archive group far on the second. The
 * files lie in the order of their names. */
inline Bytes two_layer_image(const std::filesystem::path &folder, char far) {
    std::vector<std::string> names;
    for (const auto &item : std::filesystem::directory_iterator(folder))
        names.push_back(item.path().filename().string());
    std::sort(names.begin(), names.end());
    std::vector<synthetic_iso::FileSpec> first, second;
    for (const std::string &name : names) {
        std::ifstream in(folder / name, std::ios::binary);
        const size_t dot = name.find('.');
        const bool piece = name.compare(0, 7, "ARCHIVE") == 0;
        (piece && name[dot + 1] == far ? second : first)
            .push_back({name, Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>())});
    }
    Bytes image = synthetic_iso::build(first, {});
    const Bytes layer = synthetic_iso::build(second, {}, "LAYER1");
    synthetic_iso::put_u32_both(&image[16 * 2048 + 80], static_cast<uint32_t>(image.size() / 2048) + 16);
    image.insert(image.end(), layer.begin(), layer.end());
    return image;
}

/* Every entry of a pack in one text each: name, tag, size and the hash of its contents, which are read and checked. */
inline std::vector<std::string> pack_entries(const std::filesystem::path &path) {
    std::vector<std::string> list;
    int error = 0;
    ZpkPack *pack = zpk_open(path.string().c_str(), &error);
    for (uint64_t i = 0; pack && i < zpk_entry_count(pack); i++) {
        ZpkEntryInfo info;
        zpk_entry_info(pack, i, &info);
        std::string text = std::string(info.key) + " " + std::to_string(info.tag) + " " + std::to_string(info.size) +
                           (zpk_verify_entry(pack, i) == 0 ? " " : " damaged ");
        for (uint8_t byte : info.content_hash)
            text += std::to_string(byte) + ".";
        list.push_back(text);
    }
    if (pack)
        zpk_close(pack);
    return list;
}

} // namespace packed_files

#endif
