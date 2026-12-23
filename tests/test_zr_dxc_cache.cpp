#include "zr_dxc_cache_store.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const char *what, int line) {
    g_checks++;
    if (!ok) {
        g_failures++;
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, line, what);
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

struct Utf16Args {
    std::vector<std::vector<uint16_t>> storage;
    std::vector<const uint16_t *> ptrs;
    std::vector<size_t> lens;

    explicit Utf16Args(std::initializer_list<const char *> list) {
        storage.reserve(list.size());
        for (const char *s : list) {
            std::vector<uint16_t> w;
            for (; *s; s++)
                w.push_back(static_cast<uint16_t>(static_cast<unsigned char>(*s)));
            storage.push_back(std::move(w));
        }
        ptrs.reserve(storage.size());
        lens.reserve(storage.size());
        for (const auto &w : storage) {
            ptrs.push_back(w.empty() ? nullptr : w.data());
            lens.push_back(w.size());
        }
    }
};

void test_args_cacheable() {
    {
        Utf16Args ok{"-E", "main", "-T", "ps_6_0", "-HV", "2018", "-no-warnings", "-Ges", "-Zi", "-Od",
                     "-enable-16bit-types"};
        CHECK(zr_dxc_cache::args_cacheable(ok.ptrs.data(), ok.lens.data(), ok.ptrs.size()));
    }
    CHECK(zr_dxc_cache::args_cacheable(nullptr, nullptr, 0));
    CHECK(!zr_dxc_cache::args_cacheable(nullptr, nullptr, 1));

    const char *bad_flags[] = {"-P",  "/P",  "-dumpbin", "/dumpbin", "-ast-dump", "-Fo", "-Foout.dxil",
                               "/Fc", "-Fd", "-Fh",      "-Fre",     "-Frs",      "-Odump", "-help"};
    for (const char *flag : bad_flags) {
        Utf16Args args{"-E", "main", "-T", "vs_6_0", flag};
        CHECK(!zr_dxc_cache::args_cacheable(args.ptrs.data(), args.lens.data(), args.ptrs.size()));
    }
}

void test_make_key() {
    zr_dxc_cache::CompilerIdentity id{1, 9, 25000000, 133700000000000000LL};
    const char src[] = "float4 main() : SV_Target { return float4(1, 0, 0, 1); }";
    Utf16Args a1{"-E", "main", "-T", "ps_6_0"};
    Utf16Args a2{"-E", "main", "-T", "ps_6_0"};

    const std::string k1 =
        zr_dxc_cache::make_key(id, 65001, src, sizeof(src) - 1, a1.ptrs.data(), a1.lens.data(), a1.ptrs.size());
    const std::string k2 =
        zr_dxc_cache::make_key(id, 65001, src, sizeof(src) - 1, a2.ptrs.data(), a2.lens.data(), a2.ptrs.size());
    CHECK(k1.size() == 32);
    CHECK(k1 == k2);

    /* Changing encoding, source, arg split, arg order, or any compiler identity field changes key. */
    const std::string k_enc =
        zr_dxc_cache::make_key(id, 0, src, sizeof(src) - 1, a1.ptrs.data(), a1.lens.data(), a1.ptrs.size());
    CHECK(k_enc != k1);

    const char src2[] = "float4 main() : SV_Target { return float4(0, 1, 0, 1); }";
    const std::string k_src =
        zr_dxc_cache::make_key(id, 65001, src2, sizeof(src2) - 1, a1.ptrs.data(), a1.lens.data(), a1.ptrs.size());
    CHECK(k_src != k1);

    Utf16Args a_split{"-Em", "ain", "-T", "ps_6_0"};
    const std::string k_split = zr_dxc_cache::make_key(id, 65001, src, sizeof(src) - 1, a_split.ptrs.data(),
                                                       a_split.lens.data(), a_split.ptrs.size());
    CHECK(k_split != k1);

    Utf16Args a_order{"-T", "ps_6_0", "-E", "main"};
    const std::string k_order = zr_dxc_cache::make_key(id, 65001, src, sizeof(src) - 1, a_order.ptrs.data(),
                                                       a_order.lens.data(), a_order.ptrs.size());
    CHECK(k_order != k1);

    zr_dxc_cache::CompilerIdentity id_ver = id;
    id_ver.minor = 10;
    CHECK(zr_dxc_cache::make_key(id_ver, 65001, src, sizeof(src) - 1, a1.ptrs.data(), a1.lens.data(), a1.ptrs.size()) !=
          k1);

    zr_dxc_cache::CompilerIdentity id_size = id;
    id_size.file_size += 1;
    CHECK(zr_dxc_cache::make_key(id_size, 65001, src, sizeof(src) - 1, a1.ptrs.data(), a1.lens.data(),
                                 a1.ptrs.size()) != k1);

    zr_dxc_cache::CompilerIdentity id_mtime = id;
    id_mtime.mtime += 100;
    CHECK(zr_dxc_cache::make_key(id_mtime, 65001, src, sizeof(src) - 1, a1.ptrs.data(), a1.lens.data(),
                                 a1.ptrs.size()) != k1);
}

void test_read_write_and_corruption(const std::filesystem::path &base_dir) {
    const std::filesystem::path dir = base_dir / "zr_dxc_cache_test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const std::string dir_s = dir.string();

    zr_dxc_cache::CompilerIdentity id{1, 9, 12345, 67890};
    const char src[] = "void main() {}";
    Utf16Args args{"-E", "main", "-T", "cs_6_0"};
    const std::string key =
        zr_dxc_cache::make_key(id, 65001, src, sizeof(src) - 1, args.ptrs.data(), args.lens.data(), args.ptrs.size());

    /* Cache miss initially. */
    std::vector<uint8_t> out{0xAA, 0xBB};
    CHECK(!zr_dxc_cache::read_blob(dir_s, key, out));
    CHECK(out.size() == 2 && out[0] == 0xAA);

    /* Reject empty and invalid key writes. */
    CHECK(!zr_dxc_cache::write_blob(dir_s, key, src, 0));
    CHECK(!zr_dxc_cache::write_blob(dir_s, "../escape", src, 4));
    CHECK(!zr_dxc_cache::write_blob(dir_s, "short", src, 4));

    /* Write a binary DXIL-like payload and read it back. */
    std::vector<uint8_t> payload(4096);
    for (size_t i = 0; i < payload.size(); i++)
        payload[i] = static_cast<uint8_t>((i * 73u + 19u) & 0xFFu);
    CHECK(zr_dxc_cache::write_blob(dir_s, key, payload.data(), payload.size()));

    CHECK(zr_dxc_cache::read_blob(dir_s, key, out));
    CHECK(out == payload);

    /* No leftover .tmp files in cache directory. */
    size_t file_count = 0;
    for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
        CHECK(entry.path().extension() == ".dxil");
        file_count++;
    }
    CHECK(file_count == 1);

    const std::filesystem::path file = dir / (key + ".dxil");

    /* Flip a single bit in the payload -> checksum mismatch rejected. */
    {
        std::fstream f(file, std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(30);
        char b = 0;
        f.read(&b, 1);
        b ^= 0x01;
        f.seekp(30);
        f.write(&b, 1);
    }
    CHECK(!zr_dxc_cache::read_blob(dir_s, key, out));

    /* Overwriting atomically heals the corrupted entry. */
    std::vector<uint8_t> payload2{0x44, 0x58, 0x42, 0x43, 0x00, 0xFF, 0x10, 0x20};
    CHECK(zr_dxc_cache::write_blob(dir_s, key, payload2.data(), payload2.size()));
    CHECK(zr_dxc_cache::read_blob(dir_s, key, out));
    CHECK(out == payload2);

    /* Trailing byte rejected. */
    {
        std::ofstream f(file, std::ios::binary | std::ios::app);
        f.put('\0');
    }
    CHECK(!zr_dxc_cache::read_blob(dir_s, key, out));

    /* Truncated file rejected. */
    std::filesystem::resize_file(file, 10, ec);
    CHECK(!zr_dxc_cache::read_blob(dir_s, key, out));

    /* Bad magic rejected. */
    {
        std::ofstream f(file, std::ios::binary | std::ios::trunc);
        const uint8_t bad[24] = {'B', 'A', 'D', '!', 1, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4};
        f.write(reinterpret_cast<const char *>(bad), sizeof(bad));
    }
    CHECK(!zr_dxc_cache::read_blob(dir_s, key, out));

    std::filesystem::remove_all(dir, ec);
}

} // namespace

int main(int argc, char **argv) {
    const std::filesystem::path base_dir = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::temp_directory_path();
    test_args_cacheable();
    test_make_key();
    test_read_write_and_corruption(base_dir);
    std::printf("test_zr_dxc_cache: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
