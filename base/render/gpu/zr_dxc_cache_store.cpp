#include "zr_dxc_cache_store.h"

#include "xxhash.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace zr_dxc_cache {

namespace {

constexpr uint8_t kMagic[4] = {'Z', 'D', 'X', '1'};
constexpr uint32_t kFormatVersion = 1;
constexpr size_t kHeaderBytes = 20;

std::atomic<uint64_t> g_tmp_seq{1};

void put_u32_le(uint8_t *dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void put_u64_le(uint8_t *dst, uint64_t v) {
    put_u32_le(dst, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    put_u32_le(dst + 4, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFu));
}

uint32_t get_u32_le(const uint8_t *src) {
    return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) | (static_cast<uint32_t>(src[3]) << 24);
}

uint64_t get_u64_le(const uint8_t *src) {
    return static_cast<uint64_t>(get_u32_le(src)) | (static_cast<uint64_t>(get_u32_le(src + 4)) << 32);
}

void hash_u32(XXH3_state_t *st, uint32_t v) {
    uint8_t b[4];
    put_u32_le(b, v);
    XXH3_128bits_update(st, b, sizeof(b));
}

void hash_u64(XXH3_state_t *st, uint64_t v) {
    uint8_t b[8];
    put_u64_le(b, v);
    XXH3_128bits_update(st, b, sizeof(b));
}

bool valid_key(const std::string &key) {
    if (key.size() != 32)
        return false;
    for (char c : key) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    return true;
}

bool arg_eq_ascii(const uint16_t *arg, size_t len, const char *lit) {
    size_t i = 0;
    for (; i < len && lit[i] != '\0'; i++) {
        if (arg[i] != static_cast<uint16_t>(static_cast<unsigned char>(lit[i])))
            return false;
    }
    return i == len && lit[i] == '\0';
}

bool arg_starts_ascii(const uint16_t *arg, size_t len, const char *prefix) {
    size_t i = 0;
    for (; prefix[i] != '\0'; i++) {
        if (i >= len || arg[i] != static_cast<uint16_t>(static_cast<unsigned char>(prefix[i])))
            return false;
    }
    return true;
}

uint64_t current_pid() {
#ifdef _WIN32
    return static_cast<uint64_t>(GetCurrentProcessId());
#else
    return static_cast<uint64_t>(getpid());
#endif
}

std::filesystem::path utf8_path(const std::string &s) {
    const std::u8string u8(reinterpret_cast<const char8_t *>(s.data()), s.size());
    return std::filesystem::path(u8);
}

FILE *open_path(const std::filesystem::path &path, bool write_mode) {
#ifdef _WIN32
    return _wfopen(path.c_str(), write_mode ? L"wb" : L"rb");
#else
    return std::fopen(path.c_str(), write_mode ? "wb" : "rb");
#endif
}

bool atomic_replace(const std::filesystem::path &tmp, const std::filesystem::path &dst) {
#ifdef _WIN32
    return MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
    std::error_code ec;
    std::filesystem::rename(tmp, dst, ec);
    return !ec;
#endif
}

} // namespace

bool args_cacheable(const uint16_t *const *args, const size_t *arg_lens, size_t arg_count) {
    if (arg_count > 0 && (!args || !arg_lens))
        return false;
    for (size_t i = 0; i < arg_count; i++) {
        const uint16_t *a = args[i];
        const size_t n = arg_lens[i];
        if (!a || n == 0)
            continue;
        /* Only inspect flags starting with '-' or '/'. */
        if (a[0] != static_cast<uint16_t>('-') && a[0] != static_cast<uint16_t>('/'))
            continue;
        const uint16_t *flag = a + 1;
        const size_t flen = n - 1;
        if (arg_eq_ascii(flag, flen, "P") || arg_eq_ascii(flag, flen, "dumpbin") ||
            arg_eq_ascii(flag, flen, "ast-dump") || arg_eq_ascii(flag, flen, "ast-dump-implicit") ||
            arg_eq_ascii(flag, flen, "Odump") || arg_eq_ascii(flag, flen, "help") ||
            arg_eq_ascii(flag, flen, "version") || arg_starts_ascii(flag, flen, "Fc") ||
            arg_starts_ascii(flag, flen, "Fd") || arg_starts_ascii(flag, flen, "Fh") ||
            arg_starts_ascii(flag, flen, "Fo") || arg_starts_ascii(flag, flen, "Fre") ||
            arg_starts_ascii(flag, flen, "Frs") || arg_starts_ascii(flag, flen, "Fi") ||
            arg_starts_ascii(flag, flen, "Fe")) {
            return false;
        }
    }
    return true;
}

std::string make_key(const CompilerIdentity &compiler, uint32_t encoding, const void *source, size_t source_size,
                     const uint16_t *const *args, const size_t *arg_lens, size_t arg_count) {
    XXH3_state_t *st = XXH3_createState();
    if (!st)
        return {};
    XXH3_128bits_reset(st);

    static constexpr char kDomain[] = "zohar-dxil-cache-v1";
    XXH3_128bits_update(st, kDomain, sizeof(kDomain));

    hash_u32(st, compiler.major);
    hash_u32(st, compiler.minor);
    hash_u64(st, compiler.file_size);
    hash_u64(st, compiler.mtime);

    hash_u32(st, encoding);
    hash_u64(st, static_cast<uint64_t>(source_size));
    if (source && source_size > 0)
        XXH3_128bits_update(st, source, source_size);

    hash_u32(st, static_cast<uint32_t>(arg_count));
    for (size_t i = 0; i < arg_count; i++) {
        const size_t len = (args && arg_lens && args[i]) ? arg_lens[i] : 0;
        hash_u32(st, static_cast<uint32_t>(len));
        for (size_t j = 0; j < len; j++) {
            const uint16_t ch = args[i][j];
            const uint8_t le[2] = {static_cast<uint8_t>(ch & 0xFFu), static_cast<uint8_t>((ch >> 8) & 0xFFu)};
            XXH3_128bits_update(st, le, sizeof(le));
        }
    }

    const XXH128_hash_t digest = XXH3_128bits_digest(st);
    XXH3_freeState(st);

    char hex[33];
    std::snprintf(hex, sizeof(hex), "%016llx%016llx", static_cast<unsigned long long>(digest.high64),
                  static_cast<unsigned long long>(digest.low64));
    return std::string(hex, 32);
}

bool read_blob(const std::string &cache_dir_utf8, const std::string &key, std::vector<uint8_t> &out) {
    if (cache_dir_utf8.empty() || !valid_key(key))
        return false;
    const std::filesystem::path file_path = utf8_path(cache_dir_utf8) / (key + ".dxil");
    FILE *f = open_path(file_path, false);
    if (!f)
        return false;

    uint8_t hdr[kHeaderBytes];
    if (std::fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        std::fclose(f);
        return false;
    }
    if (std::memcmp(hdr, kMagic, sizeof(kMagic)) != 0) {
        std::fclose(f);
        return false;
    }
    const uint32_t version = get_u32_le(hdr + 4);
    const uint32_t blob_size = get_u32_le(hdr + 8);
    const uint64_t expected_hash = get_u64_le(hdr + 12);
    if (version != kFormatVersion || blob_size == 0 || blob_size > kMaxBlobBytes) {
        std::fclose(f);
        return false;
    }

    std::vector<uint8_t> buf(blob_size);
    if (std::fread(buf.data(), 1, blob_size, f) != blob_size) {
        std::fclose(f);
        return false;
    }
    /* Reject files with unexpected trailing bytes. */
    uint8_t extra = 0;
    const bool has_extra = std::fread(&extra, 1, 1, f) != 0;
    std::fclose(f);
    if (has_extra)
        return false;

    if (XXH3_64bits(buf.data(), buf.size()) != expected_hash)
        return false;

    out = std::move(buf);
    return true;
}

bool write_blob(const std::string &cache_dir_utf8, const std::string &key, const void *data, size_t size) {
    if (cache_dir_utf8.empty() || !valid_key(key) || !data || size == 0 || size > kMaxBlobBytes)
        return false;

    const std::filesystem::path dir = utf8_path(cache_dir_utf8);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec)
        return false;

    const uint64_t seq = g_tmp_seq.fetch_add(1, std::memory_order_relaxed);
    char suffix[64];
    std::snprintf(suffix, sizeof(suffix), ".%llu.%llu.tmp", static_cast<unsigned long long>(current_pid()),
                  static_cast<unsigned long long>(seq));
    const std::filesystem::path tmp_path = dir / (key + suffix);
    const std::filesystem::path dst_path = dir / (key + ".dxil");

    FILE *f = open_path(tmp_path, true);
    if (!f)
        return false;

    uint8_t hdr[kHeaderBytes];
    std::memcpy(hdr, kMagic, sizeof(kMagic));
    put_u32_le(hdr + 4, kFormatVersion);
    put_u32_le(hdr + 8, static_cast<uint32_t>(size));
    put_u64_le(hdr + 12, XXH3_64bits(data, size));

    const bool wrote_hdr = std::fwrite(hdr, 1, sizeof(hdr), f) == sizeof(hdr);
    const bool wrote_body = wrote_hdr && (std::fwrite(data, 1, size, f) == size);
    const bool no_err = std::ferror(f) == 0;
    const bool closed = std::fclose(f) == 0;
    const bool io_ok = wrote_body && no_err && closed;

    if (!io_ok) {
        std::filesystem::remove(tmp_path, ec);
        return false;
    }
    if (!atomic_replace(tmp_path, dst_path)) {
        std::filesystem::remove(tmp_path, ec);
        return false;
    }
    return true;
}

} // namespace zr_dxc_cache
