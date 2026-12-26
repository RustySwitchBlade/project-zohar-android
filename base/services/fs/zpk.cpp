/* The pack container: writer and reader. */
#include "zohar/zfs.h"

#include "zohar/zlog.h"

#include <xxhash.h>
#include <zstd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

const uint32_t kMagic = 0x314B505Au; /* "ZPK1" */
const size_t kHeaderSize = 64;
const size_t kIdentityAt = 40; /* in the header */
const size_t kRecordSize = 64;
const size_t kChunkRecordSize = 12;
const uint32_t kChunkRawBit = 0x80000000u;

void put_u32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++)
        p[i] = static_cast<uint8_t>(v >> (8 * i));
}
void put_u64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++)
        p[i] = static_cast<uint8_t>(v >> (8 * i));
}
uint32_t get_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}
uint64_t get_u64(const uint8_t *p) {
    return get_u32(p) | (static_cast<uint64_t>(get_u32(p + 4)) << 32);
}

struct ChunkRecord {
    uint64_t offset;
    uint32_t stored; /* size in the file, with kChunkRawBit when not compressed */
};

struct WriterEntry {
    std::string key;
    uint64_t key_hash = 0;
    uint64_t size = 0;
    uint32_t tag = 0, flags = 0;
    uint8_t content_hash[16] = {};
    std::vector<ChunkRecord> chunks;
};

} // namespace

/* Index blob layout (after decompression):
 *   entry records, 64 bytes each, sorted by key hash then key then tag
 *     +0  u64 key hash        +8  u32 key offset     +12 u32 key length
 *     +16 u64 original size   +24 u64 chunk table offset (in the blob)
 *     +32 u32 chunk count     +36 u32 tag            +40 u32 flags   +44 u32 zero
 *     +48 u8[16] content hash
 *   string table (keys, each followed by a zero byte)
 *   chunk tables, 12 bytes per chunk: u64 file offset, u32 stored size (top bit: raw) */

struct ZpkWriter {
    std::FILE *file = nullptr;
    std::string path;
    uint32_t kind = 0;
    uint8_t identity[16] = {};
    int level = 3;
    uint64_t position = kHeaderSize;
    std::vector<WriterEntry> entries;
    bool open_entry = false;
    std::vector<uint8_t> pending, packed;
    XXH3_state_t *hash_state = nullptr;
    ZSTD_CCtx *cctx = nullptr;
    bool failed = false;
    std::string final_path;       /* set for a resumable writer: the name the finished pack gets */
    std::FILE *journal = nullptr; /* one record per complete entry */
    std::vector<uint8_t> journal_pending;
    uint64_t journal_flushed_pos = kHeaderSize;
    std::set<std::pair<std::string, uint32_t>> known;

    bool write(const void *data, size_t size) {
        if (std::fwrite(data, 1, size, file) != size) {
            failed = true;
            return false;
        }
        position += size;
        return true;
    }

    bool flush_chunk() {
        if (pending.empty())
            return true;
        WriterEntry &e = entries.back();
        ChunkRecord chunk;
        chunk.offset = position;
        size_t packed_size = 0;
        if (!(e.flags & ZPK_ENTRY_RAW)) {
            packed.resize(ZSTD_compressBound(pending.size()));
            packed_size = ZSTD_compressCCtx(cctx, packed.data(), packed.size(), pending.data(), pending.size(), level);
            if (ZSTD_isError(packed_size))
                packed_size = 0;
        }
        bool ok;
        /* A chunk that does not shrink is stored as it is. */
        if (packed_size == 0 || packed_size >= pending.size()) {
            chunk.stored = static_cast<uint32_t>(pending.size()) | kChunkRawBit;
            ok = write(pending.data(), pending.size());
        } else {
            chunk.stored = static_cast<uint32_t>(packed_size);
            ok = write(packed.data(), packed_size);
        }
        e.chunks.push_back(chunk);
        pending.clear();
        return ok;
    }
};

/* Journal record: u32 mark, u32 key length, key bytes, u64 size, u32 tag, u32 flags, hash[16],
 * u32 chunk count, chunks (u64 offset, u32 stored), u64 XXH3-64 of everything before it. */
static const uint32_t kJournalMark = 0x4A4B505Au; /* "ZPKJ" */
static const uint64_t kJournalFlushBytes = 4u * 1024u * 1024u;

static bool journal_flush(ZpkWriter *w) {
    if (!w->journal || w->journal_pending.empty())
        return true;
    /* The entry's data reaches the disk before the journal says that it is complete. */
    if (std::fflush(w->file) != 0)
        return false;
    const bool ok = std::fwrite(w->journal_pending.data(), 1, w->journal_pending.size(), w->journal) ==
                        w->journal_pending.size() &&
                    std::fflush(w->journal) == 0;
    if (ok) {
        w->journal_pending.clear();
        w->journal_flushed_pos = w->position;
    }
    return ok;
}

static bool journal_append(ZpkWriter *w, const WriterEntry &e) {
    const size_t start = w->journal_pending.size();
    auto push = [&](const void *data, size_t size) {
        const uint8_t *bytes = static_cast<const uint8_t *>(data);
        w->journal_pending.insert(w->journal_pending.end(), bytes, bytes + size);
    };
    uint8_t number[8];
    put_u32(number, kJournalMark);
    push(number, 4);
    put_u32(number, static_cast<uint32_t>(e.key.size()));
    push(number, 4);
    push(e.key.data(), e.key.size());
    put_u64(number, e.size);
    push(number, 8);
    put_u32(number, e.tag);
    push(number, 4);
    put_u32(number, e.flags);
    push(number, 4);
    push(e.content_hash, 16);
    put_u32(number, static_cast<uint32_t>(e.chunks.size()));
    push(number, 4);
    for (const ChunkRecord &c : e.chunks) {
        put_u64(number, c.offset);
        push(number, 8);
        put_u32(number, c.stored);
        push(number, 4);
    }
    put_u64(number, XXH3_64bits(w->journal_pending.data() + start, w->journal_pending.size() - start));
    push(number, 8);
    if (w->position >= w->journal_flushed_pos + kJournalFlushBytes || w->journal_pending.size() >= (256u << 10))
        return journal_flush(w);
    return true;
}

/* Reads the complete records of a journal. Returns the file position after the last entry's data. */
static uint64_t journal_load(const std::string &journal_path, std::vector<WriterEntry> &entries) {
    std::FILE *f = std::fopen(journal_path.c_str(), "rb");
    if (!f)
        return 0;
    std::vector<uint8_t> data;
    uint8_t buffer[65536];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0)
        data.insert(data.end(), buffer, buffer + n);
    std::fclose(f);
    uint64_t end_of_data = kHeaderSize;
    size_t pos = 0;
    while (pos + 8 <= data.size() && get_u32(&data[pos]) == kJournalMark) {
        size_t start = pos;
        size_t key_length = get_u32(&data[pos + 4]);
        pos += 8;
        if (pos + key_length + 8 + 4 + 4 + 16 + 4 > data.size())
            break;
        WriterEntry e;
        e.key.assign(reinterpret_cast<const char *>(&data[pos]), key_length);
        pos += key_length;
        e.size = get_u64(&data[pos]);
        e.tag = get_u32(&data[pos + 8]);
        e.flags = get_u32(&data[pos + 12]);
        std::memcpy(e.content_hash, &data[pos + 16], 16);
        size_t chunk_count = get_u32(&data[pos + 32]);
        pos += 36;
        if (chunk_count > (1u << 24) || pos + chunk_count * 12 + 8 > data.size())
            break;
        for (size_t i = 0; i < chunk_count; i++) {
            e.chunks.push_back({get_u64(&data[pos]), get_u32(&data[pos + 8])});
            pos += 12;
        }
        if (get_u64(&data[pos]) != XXH3_64bits(&data[start], pos - start))
            break; /* the run stopped inside this record */
        pos += 8;
        e.key_hash = XXH3_64bits(e.key.data(), e.key.size());
        for (const ChunkRecord &c : e.chunks)
            end_of_data = std::max<uint64_t>(end_of_data, c.offset + (c.stored & ~kChunkRawBit));
        entries.push_back(std::move(e));
    }
    return end_of_data;
}

/* Where a part file says what its entries were taken from. In a finished pack it is zero. */
static const size_t kSourceAt = kIdentityAt + 16;
static_assert(kSourceAt + 8 == kHeaderSize);

static ZpkWriter *writer_create(const char *path, uint32_t kind, const uint8_t identity[16], uint64_t source,
                                int compression_level);

ZpkWriter *zpk_writer_open_resumable(const char *path, uint32_t kind, const uint8_t identity[16],
                                     int compression_level) {
    return zpk_writer_open_resumable_from(path, kind, identity, 0, compression_level);
}

ZpkWriter *zpk_writer_open_resumable_from(const char *path, uint32_t kind, const uint8_t identity[16], uint64_t source,
                                          int compression_level) {
    std::string part = std::string(path) + ".part", journal_path = std::string(path) + ".journal";
    std::vector<WriterEntry> entries;
    uint64_t resume_at = journal_load(journal_path, entries);
    std::FILE *existing = entries.empty() ? nullptr : std::fopen(part.c_str(), "rb+");
    /* What another disc left is not continued: its files have the same names, with other contents. Nor what another
     * copy of this one left, which can have been damaged. A part that has the header of a finished pack came from a
     * whole image: only its name is missing. */
    uint8_t left[kHeaderSize] = {};
    if (existing && identity &&
        (std::fread(left, 1, kHeaderSize, existing) != kHeaderSize ||
         std::memcmp(left + kIdentityAt, identity, 16) != 0 ||
         (get_u32(left) != kMagic && get_u64(left + kSourceAt) != source))) {
        std::fclose(existing);
        existing = nullptr;
        entries.clear();
    }
    ZpkWriter *w;
    if (existing) {
        /* Continue: keep the entries the journal vouches for and write after them. */
        w = new ZpkWriter();
        w->file = existing;
        w->path = part;
        w->kind = kind;
        if (identity)
            std::memcpy(w->identity, identity, 16);
        w->level = compression_level > 0 ? compression_level : 3;
        w->hash_state = XXH3_createState();
        w->cctx = ZSTD_createCCtx();
        w->pending.reserve(ZPK_CHUNK_SIZE);
        for (const WriterEntry &e : entries)
            w->known.insert({e.key, e.tag});
        w->entries = std::move(entries);
        w->position = resume_at;
#ifdef _WIN32
        if (_fseeki64(existing, static_cast<long long>(resume_at), SEEK_SET) != 0)
            w->failed = true;
#else
        if (fseeko(existing, static_cast<off_t>(resume_at), SEEK_SET) != 0)
            w->failed = true;
#endif
        /* The journal is rewritten with the records that were complete, dropping a torn tail. */
        w->journal = std::fopen(journal_path.c_str(), "wb");
        if (!w->journal) {
            w->failed = true;
        } else {
            std::vector<WriterEntry> kept = w->entries;
            w->journal_flushed_pos = w->position;
            for (const WriterEntry &e : kept) {
                if (!journal_append(w, e))
                    w->failed = true;
            }
            if (!journal_flush(w))
                w->failed = true;
        }
    } else {
        w = writer_create(part.c_str(), kind, identity, source, compression_level);
        if (!w)
            return nullptr;
        w->journal = std::fopen(journal_path.c_str(), "wb");
        if (!w->journal)
            w->failed = true;
    }
    w->final_path = path;
    return w;
}

bool zpk_writer_has(const ZpkWriter *w, const char *key, uint32_t tag) {
    return w->known.count({key, tag}) != 0;
}

uint64_t zpk_writer_entry_count(const ZpkWriter *w) {
    return w->entries.size();
}

ZpkWriter *zpk_writer_create(const char *path, uint32_t kind, const uint8_t identity[16], int compression_level) {
    return writer_create(path, kind, identity, 0, compression_level);
}

static ZpkWriter *writer_create(const char *path, uint32_t kind, const uint8_t identity[16], uint64_t source,
                                int compression_level) {
    std::FILE *file = std::fopen(path, "wb");
    /* A pack that another user put there can be replaced, although not written to: on Android the packs copied from a
     * computer belong to the shell. */
    if (!file && errno == EACCES && std::remove(path) == 0)
        file = std::fopen(path, "wb");
    if (!file)
        return nullptr;
    ZpkWriter *w = new ZpkWriter();
    w->file = file;
    w->path = path;
    w->kind = kind;
    if (identity)
        std::memcpy(w->identity, identity, 16);
    w->level = compression_level > 0 ? compression_level : 3;
    w->hash_state = XXH3_createState();
    w->cctx = ZSTD_createCCtx();
    w->pending.reserve(ZPK_CHUNK_SIZE);
    /* No header yet, so that nothing takes this for a pack, but whose it is. */
    uint8_t header[kHeaderSize] = {};
    std::memcpy(header + kIdentityAt, w->identity, 16);
    put_u64(header + kSourceAt, source);
    if (std::fwrite(header, 1, kHeaderSize, file) != kHeaderSize)
        w->failed = true;
    return w;
}

int zpk_writer_begin(ZpkWriter *w, const char *key, uint32_t tag, uint32_t flags) {
    if (w->open_entry)
        return Z_ERROR_BUSY;
    WriterEntry e;
    e.key = key;
    e.key_hash = XXH3_64bits(key, e.key.size());
    e.tag = tag;
    e.flags = flags;
    w->entries.push_back(std::move(e));
    w->open_entry = true;
    XXH3_128bits_reset(w->hash_state);
    return Z_OK;
}

int zpk_writer_append(ZpkWriter *w, const void *data, size_t size) {
    if (!w->open_entry)
        return Z_ERROR_INVALID_ARGUMENT;
    const uint8_t *src = static_cast<const uint8_t *>(data);
    XXH3_128bits_update(w->hash_state, data, size);
    w->entries.back().size += size;
    while (size > 0) {
        size_t n = std::min(size, static_cast<size_t>(ZPK_CHUNK_SIZE) - w->pending.size());
        w->pending.insert(w->pending.end(), src, src + n);
        src += n;
        size -= n;
        if (w->pending.size() == ZPK_CHUNK_SIZE && !w->flush_chunk())
            return Z_ERROR_IO;
    }
    return Z_OK;
}

int zpk_writer_end(ZpkWriter *w) {
    if (!w->open_entry)
        return Z_ERROR_INVALID_ARGUMENT;
    bool ok = w->flush_chunk();
    XXH128_canonical_t canonical;
    XXH128_canonicalFromHash(&canonical, XXH3_128bits_digest(w->hash_state));
    std::memcpy(w->entries.back().content_hash, canonical.digest, 16);
    w->open_entry = false;
    w->known.insert({w->entries.back().key, w->entries.back().tag});
    if (ok && w->journal)
        ok = journal_append(w, w->entries.back());
    return ok ? Z_OK : Z_ERROR_IO;
}

int zpk_writer_add(ZpkWriter *w, const char *key, const void *data, size_t size, uint32_t tag, uint32_t flags) {
    int result = zpk_writer_begin(w, key, tag, flags);
    if (result == Z_OK)
        result = zpk_writer_append(w, data, size);
    return result == Z_OK ? zpk_writer_end(w) : result; /* an entry that was not written whole is not ended */
}

static void writer_free(ZpkWriter *w) {
    if (w->file)
        std::fclose(w->file);
    if (w->journal)
        std::fclose(w->journal);
    XXH3_freeState(w->hash_state);
    ZSTD_freeCCtx(w->cctx);
    delete w;
}

void zpk_writer_abort(ZpkWriter *w) {
    std::string path = w->path;
    std::string journal_path = w->final_path.empty() ? "" : w->final_path + ".journal";
    writer_free(w);
    std::remove(path.c_str());
    if (!journal_path.empty())
        std::remove(journal_path.c_str());
}

void zpk_writer_suspend(ZpkWriter *w) {
    /* After a write that failed (the drive is full) the end of the entries before it can be lost too. Those that the
     * journal does not hold yet are written again by the next run. */
    if (!std::ferror(w->file))
        journal_flush(w);
    writer_free(w);
}

int zpk_writer_finish(ZpkWriter *w) {
    if (w->open_entry)
        zpk_writer_end(w);
    if (w->journal && !journal_flush(w))
        w->failed = true;
    std::vector<size_t> order(w->entries.size());
    for (size_t i = 0; i < order.size(); i++)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        const WriterEntry &x = w->entries[a], &y = w->entries[b];
        if (x.key_hash != y.key_hash)
            return x.key_hash < y.key_hash;
        if (x.key != y.key)
            return x.key < y.key;
        return x.tag < y.tag;
    });
    /* Two entries with the same key and tag would make lookups ambiguous. */
    for (size_t i = 1; i < order.size(); i++) {
        const WriterEntry &x = w->entries[order[i - 1]], &y = w->entries[order[i]];
        if (x.key == y.key && x.tag == y.tag) {
            zlog_write(zlog_channel("pack"), ZLOG_ERROR, "duplicate entry '%s' (tag %u)", x.key.c_str(), x.tag);
            zpk_writer_abort(w);
            return Z_ERROR_INVALID_ARGUMENT;
        }
    }

    size_t strings_size = 0, chunk_count = 0;
    for (const WriterEntry &e : w->entries) {
        strings_size += e.key.size() + 1;
        chunk_count += e.chunks.size();
    }
    size_t strings_at = w->entries.size() * kRecordSize;
    size_t chunks_at = strings_at + strings_size;
    std::vector<uint8_t> blob(chunks_at + chunk_count * kChunkRecordSize);
    size_t string_pos = strings_at, chunk_pos = chunks_at;
    for (size_t i = 0; i < order.size(); i++) {
        const WriterEntry &e = w->entries[order[i]];
        uint8_t *r = &blob[i * kRecordSize];
        put_u64(r + 0, e.key_hash);
        put_u32(r + 8, static_cast<uint32_t>(string_pos));
        put_u32(r + 12, static_cast<uint32_t>(e.key.size()));
        put_u64(r + 16, e.size);
        put_u64(r + 24, chunk_pos);
        put_u32(r + 32, static_cast<uint32_t>(e.chunks.size()));
        put_u32(r + 36, e.tag);
        put_u32(r + 40, e.flags);
        std::memcpy(r + 48, e.content_hash, 16);
        std::memcpy(&blob[string_pos], e.key.c_str(), e.key.size() + 1);
        string_pos += e.key.size() + 1;
        for (const ChunkRecord &c : e.chunks) {
            put_u64(&blob[chunk_pos], c.offset);
            put_u32(&blob[chunk_pos + 8], c.stored);
            chunk_pos += kChunkRecordSize;
        }
    }
    std::vector<uint8_t> packed(ZSTD_compressBound(blob.size()));
    size_t packed_size = ZSTD_compressCCtx(w->cctx, packed.data(), packed.size(), blob.data(), blob.size(), 9);
    uint64_t index_offset = w->position;
    bool ok = !ZSTD_isError(packed_size) && !w->failed && w->write(packed.data(), packed_size);

    uint8_t header[kHeaderSize] = {};
    put_u32(header + 0, kMagic);
    put_u32(header + 4, ZPK_CONTAINER_VERSION);
    put_u32(header + 8, w->kind);
    put_u32(header + 12, 0);
    put_u64(header + 16, index_offset);
    put_u64(header + 24, packed_size);
    put_u64(header + 32, w->entries.size());
    std::memcpy(header + kIdentityAt, w->identity, 16);
    ok = ok && std::fseek(w->file, 0, SEEK_SET) == 0 && std::fwrite(header, 1, kHeaderSize, w->file) == kHeaderSize;
    ok = ok && std::fflush(w->file) == 0;
    /* A resumed run may have left bytes of the interrupted entry after the index. */
    if (ok && !w->final_path.empty()) {
#ifdef _WIN32
        ok = _chsize_s(_fileno(w->file), static_cast<long long>(index_offset + packed_size)) == 0;
#else
        ok = ftruncate(fileno(w->file), static_cast<off_t>(index_offset + packed_size)) == 0;
#endif
    }
    if (!ok) {
        zpk_writer_abort(w);
        return Z_ERROR_IO;
    }
    std::string part = w->path, final_path = w->final_path;
    writer_free(w);
    if (!final_path.empty()) {
#ifdef _WIN32
        std::remove(final_path.c_str()); /* the others replace it in one step */
#endif
        if (std::rename(part.c_str(), final_path.c_str()) != 0)
            return Z_ERROR_IO;
        std::remove((final_path + ".journal").c_str());
    }
    return Z_OK;
}

/* ---- Reader ---- */

/* The reader takes the pack's bytes with positioned reads into its own buffers. A memory map of
 * the pack would make every page read, the movies' gigabytes included, count as the process's
 * resident memory for as long as the system leaves them mapped. Positioned reads leave those
 * pages in the system's file cache only, and several threads read one pack at the same time
 * because no read moves a shared file position. */
struct ZpkPack {
    uint64_t size = 0;
    uint64_t generation = 0; /* a number no other pack of this process has had */
#ifdef _WIN32
    HANDLE file = INVALID_HANDLE_VALUE;
#else
    int fd = -1;
#endif
    uint32_t kind = 0;
    uint8_t identity[16] = {};
    uint64_t entry_count = 0;
    std::vector<uint8_t> index;

    const uint8_t *record(uint64_t i) const { return &index[i * kRecordSize]; }
};

static bool open_file(ZpkPack *pack, const char *path) {
#ifdef _WIN32
    int wide_length = MultiByteToWideChar(CP_UTF8, 0, path, -1, nullptr, 0);
    if (wide_length <= 0)
        return false;
    std::vector<wchar_t> wide(static_cast<size_t>(wide_length));
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wide.data(), wide_length);
    pack->file =
        CreateFileW(wide.data(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (pack->file == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(pack->file, &size) || size.QuadPart <= 0)
        return false;
    pack->size = static_cast<uint64_t>(size.QuadPart);
    return true;
#else
    pack->fd = open(path, O_RDONLY | O_CLOEXEC);
    if (pack->fd < 0)
        return false;
    struct stat st;
    if (fstat(pack->fd, &st) != 0 || st.st_size <= 0)
        return false;
    pack->size = static_cast<uint64_t>(st.st_size);
    return true;
#endif
}

/* Reads size bytes at the given position of the pack file. Safe from several threads at once. */
static bool read_at(const ZpkPack *pack, uint64_t position, void *out, size_t size) {
    if (position > pack->size || size > pack->size - position)
        return false;
    uint8_t *dst = static_cast<uint8_t *>(out);
    while (size > 0) {
#ifdef _WIN32
        /* On a handle opened without FILE_FLAG_OVERLAPPED, ReadFile with an OVERLAPPED record
         * reads at the record's offset and returns when the read is complete. */
        DWORD want = static_cast<DWORD>(std::min<size_t>(size, 1u << 30));
        OVERLAPPED at = {};
        at.Offset = static_cast<DWORD>(position & 0xFFFFFFFFu);
        at.OffsetHigh = static_cast<DWORD>(position >> 32);
        DWORD got = 0;
        if (!ReadFile(pack->file, dst, want, &got, &at) || got == 0)
            return false;
#else
        ssize_t got = pread(pack->fd, dst, std::min<size_t>(size, 1u << 30), static_cast<off_t>(position));
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            return false;
#endif
        dst += got;
        position += static_cast<uint64_t>(got);
        size -= static_cast<size_t>(got);
    }
    return true;
}

void zpk_close(ZpkPack *pack) {
    if (!pack)
        return;
#ifdef _WIN32
    if (pack->file != INVALID_HANDLE_VALUE)
        CloseHandle(pack->file);
#else
    if (pack->fd >= 0)
        close(pack->fd);
#endif
    delete pack;
}

ZpkPack *zpk_open(const char *path, int *error) {
    int local = 0;
    if (!error)
        error = &local;
    ZpkPack *pack = new ZpkPack();
    static std::atomic<uint64_t> generations{0};
    pack->generation = ++generations;
    auto fail = [&](int code) -> ZpkPack * {
        *error = code;
        zpk_close(pack);
        return nullptr;
    };
    if (!open_file(pack, path))
        return fail(Z_ERROR_NOT_FOUND);
    uint8_t header[kHeaderSize];
    if (pack->size < kHeaderSize || !read_at(pack, 0, header, kHeaderSize) || get_u32(header) != kMagic)
        return fail(Z_ERROR_FORMAT);
    if (get_u32(header + 4) != ZPK_CONTAINER_VERSION)
        return fail(Z_ERROR_UNSUPPORTED);
    pack->kind = get_u32(header + 8);
    uint64_t index_offset = get_u64(header + 16);
    uint64_t index_size = get_u64(header + 24);
    pack->entry_count = get_u64(header + 32);
    std::memcpy(pack->identity, header + kIdentityAt, 16);
    if (index_offset > pack->size || index_size > pack->size - index_offset || index_size > (1ull << 31))
        return fail(Z_ERROR_CORRUPT);
    std::vector<uint8_t> packed_index(static_cast<size_t>(index_size));
    if (!read_at(pack, index_offset, packed_index.data(), packed_index.size()))
        return fail(Z_ERROR_IO);
    unsigned long long blob_size = ZSTD_getFrameContentSize(packed_index.data(), packed_index.size());
    if (blob_size == ZSTD_CONTENTSIZE_ERROR || blob_size == ZSTD_CONTENTSIZE_UNKNOWN || blob_size > (1ull << 31) ||
        pack->entry_count > blob_size / kRecordSize)
        return fail(Z_ERROR_CORRUPT);
    pack->index.resize(blob_size);
    size_t got = ZSTD_decompress(pack->index.data(), pack->index.size(), packed_index.data(), packed_index.size());
    if (ZSTD_isError(got) || got != blob_size)
        return fail(Z_ERROR_CORRUPT);
    /* Check every record once so that later reads can trust the tables. */
    for (uint64_t i = 0; i < pack->entry_count; i++) {
        const uint8_t *r = pack->record(i);
        uint64_t key_offset = get_u32(r + 8), key_length = get_u32(r + 12);
        uint64_t chunk_offset = get_u64(r + 24), chunk_count = get_u32(r + 32);
        uint64_t size = get_u64(r + 16);
        uint64_t expected_chunks = size == 0 ? 0 : (size - 1) / ZPK_CHUNK_SIZE + 1;
        if (key_offset + key_length + 1 > blob_size || pack->index[key_offset + key_length] != 0 ||
            chunk_offset > blob_size || chunk_count * kChunkRecordSize > blob_size - chunk_offset ||
            chunk_count != expected_chunks)
            return fail(Z_ERROR_CORRUPT);
    }
    *error = Z_OK;
    return pack;
}

uint32_t zpk_kind(const ZpkPack *pack) {
    return pack->kind;
}

void zpk_identity(const ZpkPack *pack, uint8_t out[16]) {
    std::memcpy(out, pack->identity, 16);
}

uint64_t zpk_entry_count(const ZpkPack *pack) {
    return pack->entry_count;
}

int zpk_entry_info(const ZpkPack *pack, uint64_t index, ZpkEntryInfo *out) {
    if (index >= pack->entry_count)
        return Z_ERROR_RANGE;
    const uint8_t *r = pack->record(index);
    out->key = reinterpret_cast<const char *>(&pack->index[get_u32(r + 8)]);
    out->size = get_u64(r + 16);
    out->tag = get_u32(r + 36);
    out->flags = get_u32(r + 40);
    std::memcpy(out->content_hash, r + 48, 16);
    return Z_OK;
}

int64_t zpk_find(const ZpkPack *pack, const char *key, uint32_t tag) {
    size_t key_length = std::strlen(key);
    uint64_t hash = XXH3_64bits(key, key_length);
    uint64_t low = 0, high = pack->entry_count;
    while (low < high) {
        uint64_t mid = low + (high - low) / 2;
        if (get_u64(pack->record(mid)) < hash)
            low = mid + 1;
        else
            high = mid;
    }
    int64_t common = -1;
    for (uint64_t i = low; i < pack->entry_count; i++) {
        const uint8_t *r = pack->record(i);
        if (get_u64(r) != hash)
            break;
        if (get_u32(r + 12) != key_length || std::memcmp(&pack->index[get_u32(r + 8)], key, key_length) != 0)
            continue;
        uint32_t entry_tag = get_u32(r + 36);
        /* The entry of the selected disc wins over the common one. With every disc selected the
         * first entry of the key is the one. */
        if (entry_tag == tag || tag == ZFS_DISC_ALL)
            return static_cast<int64_t>(i);
        if (entry_tag == 0)
            common = static_cast<int64_t>(i);
    }
    return common;
}

namespace {

/* zpk_counters */
std::atomic<uint64_t> g_reads{0}, g_read_bytes{0}, g_chunks_expanded{0}, g_bytes_expanded{0}, g_expand_ns{0},
    g_read_ns{0};
std::atomic<bool> g_timing_enabled{false};

uint64_t steady_ns() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

/* Counts one expanded chunk of the given size that began at the given time. */
void count_expanded(bool timed, uint64_t started_ns, size_t bytes) {
    g_chunks_expanded.fetch_add(1, std::memory_order_relaxed);
    g_bytes_expanded.fetch_add(bytes, std::memory_order_relaxed);
    if (timed)
        g_expand_ns.fetch_add(steady_ns() - started_ns, std::memory_order_relaxed);
}

struct ThreadDCtx {
    ZSTD_DCtx *ctx = nullptr;
    ZSTD_DCtx *get() {
        if (!ctx)
            ctx = ZSTD_createDCtx();
        return ctx;
    }
    ~ThreadDCtx() {
        if (ctx)
            ZSTD_freeDCtx(ctx);
    }
};

struct ThreadHashState {
    XXH3_state_t *state = nullptr;
    XXH3_state_t *get() {
        if (!state)
            state = XXH3_createState();
        return state;
    }
    ~ThreadHashState() {
        if (state)
            XXH3_freeState(state);
    }
};

/* Per-thread 4-entry LRU chunk cache so interleaved small reads (such as video + audio or
 * neighboring archive files) expand each chunk once. */
struct ChunkCache {
    static constexpr int kSlots = 4;
    struct Slot {
        uint64_t generation = 0;
        uint64_t file_offset = 0;
        uint64_t lru = 0;
        std::vector<uint8_t> data;
    };
    Slot slots[kSlots];
    uint64_t clock = 0;

    Slot *find(uint64_t gen, uint64_t off, size_t size) {
        for (int i = 0; i < kSlots; i++) {
            if (slots[i].generation == gen && slots[i].file_offset == off && slots[i].data.size() == size) {
                slots[i].lru = ++clock;
                return &slots[i];
            }
        }
        return nullptr;
    }

    Slot *victim() {
        int best = 0;
        for (int i = 1; i < kSlots; i++) {
            if (slots[i].generation == 0) {
                best = i;
                break;
            }
            if (slots[i].lru < slots[best].lru)
                best = i;
        }
        slots[best].generation = 0;
        slots[best].lru = ++clock;
        return &slots[best];
    }
};

} // namespace

void zpk_set_timing_enabled(bool enabled) {
    g_timing_enabled.store(enabled, std::memory_order_relaxed);
}

void zpk_counters(ZpkCounters *out) {
    g_timing_enabled.store(true, std::memory_order_relaxed);
    out->reads = g_reads.load(std::memory_order_relaxed);
    out->bytes = g_read_bytes.load(std::memory_order_relaxed);
    out->chunks_expanded = g_chunks_expanded.load(std::memory_order_relaxed);
    out->bytes_expanded = g_bytes_expanded.load(std::memory_order_relaxed);
    out->expand_ns = g_expand_ns.load(std::memory_order_relaxed);
    out->read_ns = g_read_ns.load(std::memory_order_relaxed);
}

int zpk_read(const ZpkPack *pack, uint64_t index, uint64_t offset, void *out, size_t size) {
    if (index >= pack->entry_count)
        return Z_ERROR_RANGE;
    g_reads.fetch_add(1, std::memory_order_relaxed);
    g_read_bytes.fetch_add(size, std::memory_order_relaxed);
    const bool timed = g_timing_enabled.load(std::memory_order_relaxed);
    /* Counts the time of the read on every way out when timing is enabled. */
    struct Timer {
        bool active;
        uint64_t started;
        explicit Timer(bool on) : active(on), started(on ? steady_ns() : 0) {}
        ~Timer() {
            if (active)
                g_read_ns.fetch_add(steady_ns() - started, std::memory_order_relaxed);
        }
    } timer(timed);
    const uint8_t *r = pack->record(index);
    uint64_t entry_size = get_u64(r + 16);
    if (offset > entry_size || size > entry_size - offset)
        return Z_ERROR_RANGE;
    const uint8_t *chunks = &pack->index[get_u64(r + 24)];
    uint8_t *dst = static_cast<uint8_t *>(out);
    thread_local ChunkCache cache;
    /* The stored bytes of a compressed chunk, read from the file before they are expanded. */
    thread_local std::vector<uint8_t> stored_bytes;
    thread_local ThreadDCtx dctx_holder;
    while (size > 0) {
        uint64_t number = offset / ZPK_CHUNK_SIZE;
        size_t in_chunk = static_cast<size_t>(offset % ZPK_CHUNK_SIZE);
        size_t chunk_size =
            static_cast<size_t>(std::min<uint64_t>(ZPK_CHUNK_SIZE, entry_size - number * ZPK_CHUNK_SIZE));
        size_t n = std::min(size, chunk_size - in_chunk);
        const uint8_t *c = chunks + number * kChunkRecordSize;
        uint64_t file_offset = get_u64(c);
        uint32_t stored = get_u32(c + 8);
        bool raw = (stored & kChunkRawBit) != 0;
        stored &= ~kChunkRawBit;
        if (file_offset > pack->size || stored > pack->size - file_offset)
            return Z_ERROR_CORRUPT;
        if (raw && stored != chunk_size)
            return Z_ERROR_CORRUPT;
        const bool whole = in_chunk == 0 && n == chunk_size;
        if (whole && raw) {
            /* A whole stored chunk goes straight from the file to the caller. */
            if (!read_at(pack, file_offset, dst, n))
                return Z_ERROR_IO;
        } else {
            ChunkCache::Slot *slot = whole ? nullptr : cache.find(pack->generation, file_offset, chunk_size);
            if (!slot) {
                uint8_t *target = dst;
                if (!whole) {
                    slot = cache.victim();
                    slot->data.resize(chunk_size);
                    target = slot->data.data();
                }
                if (raw) {
                    /* Part of a stored chunk: the whole chunk is read once for the pieces that
                     * follow, as a movie is read, instead of one file read per piece. */
                    if (!read_at(pack, file_offset, target, chunk_size))
                        return Z_ERROR_IO;
                } else {
                    stored_bytes.resize(stored);
                    if (!read_at(pack, file_offset, stored_bytes.data(), stored))
                        return Z_ERROR_IO;
                    const uint64_t started = timed ? steady_ns() : 0;
                    ZSTD_DCtx *dctx = dctx_holder.get();
                    const size_t got = dctx ? ZSTD_decompressDCtx(dctx, target, chunk_size, stored_bytes.data(), stored)
                                            : ZSTD_decompress(target, chunk_size, stored_bytes.data(), stored);
                    count_expanded(timed, started, chunk_size);
                    if (ZSTD_isError(got) || got != chunk_size)
                        return Z_ERROR_CORRUPT;
                }
                if (!whole) {
                    slot->generation = pack->generation;
                    slot->file_offset = file_offset;
                }
            }
            if (!whole)
                std::memcpy(dst, slot->data.data() + in_chunk, n);
        }
        dst += n;
        offset += n;
        size -= n;
    }
    return Z_OK;
}

int zpk_verify_entry(const ZpkPack *pack, uint64_t index) {
    ZpkEntryInfo info;
    int result = zpk_entry_info(pack, index, &info);
    if (result != Z_OK)
        return result;
    thread_local ThreadHashState hash_holder;
    thread_local std::vector<uint8_t> buffer;
    XXH3_state_t *state = hash_holder.get();
    if (!state)
        return Z_ERROR_OUT_OF_MEMORY;
    if (buffer.size() < ZPK_CHUNK_SIZE)
        buffer.resize(ZPK_CHUNK_SIZE);
    XXH3_128bits_reset(state);
    for (uint64_t offset = 0; offset < info.size && result == Z_OK;) {
        size_t n = static_cast<size_t>(std::min<uint64_t>(buffer.size(), info.size - offset));
        result = zpk_read(pack, index, offset, buffer.data(), n);
        XXH3_128bits_update(state, buffer.data(), n);
        offset += n;
    }
    XXH128_canonical_t canonical;
    XXH128_canonicalFromHash(&canonical, XXH3_128bits_digest(state));
    if (result == Z_OK && std::memcmp(canonical.digest, info.content_hash, 16) != 0)
        result = Z_ERROR_CORRUPT;
    return result;
}
