/* Persistent disk cache for compiled DXIL shader blobs (used by the Windows DXC proxy DLL).
 *
 * The store keys each compiled blob by a 128-bit XXH3 hash of the real dxcompiler.dll identity
 * (version, file size, and last-write timestamp), the HLSL source bytes and encoding, and the exact
 * UTF-16 argument list passed to IDxcCompiler3::Compile. Each cache entry carries a header and a
 * 64-bit XXH3 payload checksum and is written via a unique temporary file followed by an atomic
 * replace, so corrupt or truncated entries are never observed and stale entries from an older
 * dxcompiler.dll are never reused. */
#ifndef ZR_DXC_CACHE_STORE_H
#define ZR_DXC_CACHE_STORE_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace zr_dxc_cache {

struct CompilerIdentity {
    uint32_t major = 0;
    uint32_t minor = 0;
    uint64_t file_size = 0;
    uint64_t mtime = 0;
};

/* Maximum single DXIL blob size accepted for disk caching (32 MiB). */
inline constexpr size_t kMaxBlobBytes = 32u * 1024u * 1024u;

/* Returns true when the DXC argument list produces a normal shader object suitable for caching
 * (rejects preprocess-only, disassembly, AST dump, and direct file-output flags). */
bool args_cacheable(const uint16_t *const *args, const size_t *arg_lens, size_t arg_count);

/* Computes the 32-character lowercase hexadecimal cache key for one IDxcCompiler3::Compile call. */
std::string make_key(const CompilerIdentity &compiler, uint32_t encoding, const void *source, size_t source_size,
                     const uint16_t *const *args, const size_t *arg_lens, size_t arg_count);

/* Reads and validates a cached DXIL blob from <cache_dir>/<key>.dxil. Returns true and fills out on
 * a valid cache hit; returns false on miss or any integrity error without modifying out on error. */
bool read_blob(const std::string &cache_dir_utf8, const std::string &key, std::vector<uint8_t> &out);

/* Atomically writes a DXIL blob to <cache_dir>/<key>.dxil (creating cache_dir if needed). Returns
 * true on success. Empty or oversized blobs are rejected cleanly. */
bool write_blob(const std::string &cache_dir_utf8, const std::string &key, const void *data, size_t size);

} // namespace zr_dxc_cache

#endif
