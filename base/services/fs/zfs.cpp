/* The virtual file system: a stack of packs and folders, with worker threads for asynchronous reads. */
#include "zohar/zfs.h"

#include <xxhash.h>

#include "zohar/zlog.h"
#include "zohar/zp.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <io.h>
#include <sys/stat.h>
#define zfs_fseek _fseeki64
#define zfs_ftell _ftelli64
#else
#include <sys/stat.h>
#include <unistd.h>
#define zfs_fseek fseeko
#define zfs_ftell ftello
#endif

namespace {

struct StringHash {
    using is_transparent = void;
    size_t operator()(std::string_view sv) const noexcept { return std::hash<std::string_view>{}(sv); }
    size_t operator()(const std::string &s) const noexcept { return std::hash<std::string_view>{}(s); }
    size_t operator()(const char *s) const noexcept { return std::hash<std::string_view>{}(s); }
};

struct StringEqual {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
};

using LooseMap = std::unordered_map<std::string, std::string, StringHash, StringEqual>;

struct Mount {
    int priority = 0;
    uint64_t order = 0; /* later mounts win among equal priorities */
    ZpkPack *pack = nullptr;
    std::string folder;
    uint32_t flags = 0;
    /* A mount of loose files by a table (zfs_mount_files): key to the file on disk. */
    std::shared_ptr<const LooseMap> table;
    /* Pre-indexed files of a folder mount: normalized relative key (with '/') to disk path. */
    std::shared_ptr<const LooseMap> folder_index;

    /* Returns the disk path pointer if this pre-indexed table/override mount holds game_path, or
     * computes a dynamic disk path into dynamic_out for unindexed zfs_mount_folder mounts. */
    const std::string *find_loose(const char *game_path, std::string &dynamic_out) const {
        if (table) {
            auto at = table->find(std::string_view(game_path));
            return at == table->end() ? nullptr : &at->second;
        }
        /* A key may not climb out of the folder. */
        if (std::strstr(game_path, ".."))
            return nullptr;
        const size_t len = std::strlen(game_path);
        const bool slashes = (flags & ZFS_FOLDER_SLASHES) != 0;
        const bool colons = (flags & ZFS_FOLDER_COLON_FOLDERS) != 0;
        if (folder_index) {
            if (folder_index->empty())
                return nullptr;
#if !defined(_WIN32) && !defined(__APPLE__)
            if (!slashes && !colons) {
                auto at = folder_index->find(std::string_view(game_path, len));
                return at == folder_index->end() ? nullptr : &at->second;
            }
#endif
            char stack_buf[1024];
            std::string heap_buf;
            char *dst = stack_buf;
            if (len > sizeof(stack_buf)) {
                heap_buf.resize(len);
                dst = heap_buf.data();
            }
            for (size_t i = 0; i < len; i++) {
                char c = game_path[i];
                if ((c == '\\' && slashes) || (c == ':' && colons))
                    c = '/';
#if defined(_WIN32) || defined(__APPLE__)
                else
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
#endif
                dst[i] = c;
            }
            auto at = folder_index->find(std::string_view(dst, len));
            return at == folder_index->end() ? nullptr : &at->second;
        }
        if (folder.empty())
            return nullptr;
        dynamic_out.clear();
        dynamic_out.reserve(folder.size() + len);
        dynamic_out.append(folder);
        for (size_t i = 0; i < len; i++) {
            const char c = game_path[i];
            dynamic_out.push_back(((c == '\\' && slashes) || (c == ':' && colons)) ? '/' : c);
        }
        return &dynamic_out;
    }
};

std::shared_ptr<LooseMap> index_folder(const std::string &folder) {
    namespace stdfs = std::filesystem;
    auto index = std::make_shared<LooseMap>();
    std::error_code ec;
    const stdfs::path root(folder);
    if (!stdfs::is_directory(root, ec))
        return index;
    for (stdfs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entry_ec;
        if (!it->is_regular_file(entry_ec))
            continue;
        const stdfs::path full = it->path();
        const stdfs::path rel = full.lexically_relative(root);
        std::string key = rel.generic_string();
        if (!key.empty()) {
#if defined(_WIN32) || defined(__APPLE__)
            for (char &c : key)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
#endif
            (*index)[std::move(key)] = full.string();
        }
    }
    return index;
}

bool open_regular_loose(const std::string &disk_path, std::FILE **out_file, int64_t *out_size) {
    std::FILE *f = std::fopen(disk_path.c_str(), "rb");
    if (!f)
        return false;
    bool regular = false;
    int64_t size = 0;
#ifdef _WIN32
    struct __stat64 st;
    if (_fstat64(_fileno(f), &st) == 0 && (st.st_mode & _S_IFMT) == _S_IFREG) {
        regular = true;
        size = st.st_size;
    }
#else
    struct stat st;
    if (fstat(fileno(f), &st) == 0 && S_ISREG(st.st_mode)) {
        regular = true;
        size = static_cast<int64_t>(st.st_size);
    }
#endif
    if (!regular) {
        std::fclose(f);
        return false;
    }
    *out_file = f;
    *out_size = size;
    return true;
}

} // namespace

struct ZfsFile {
    ZfsSystem *fs = nullptr;
    const ZpkPack *pack = nullptr;
    uint64_t index = 0;
    std::FILE *loose = nullptr;
    std::mutex loose_mutex;
    int64_t size = 0;
    uint32_t flags = 0;
};

struct ZfsJob {
    ZfsFile *file = nullptr;
    int64_t offset = 0, size = 0;
    void *out = nullptr;
    std::atomic<int64_t> done{0};
    std::atomic<int> state{0}; /* 0 running, 1 done, negative error */
    std::atomic<bool> cancel{false};
    std::mutex mutex;
    std::condition_variable finished;
};

struct ZfsSystem {
    std::mutex mounts_mutex;   /* a mount may come while the game runs and opens files */
    std::vector<Mount> mounts; /* sorted, first match wins */
    uint64_t next_order = 0;
    std::atomic<uint32_t> disc_tag{0};
    std::atomic<bool> complete_at_poll{false};

    std::vector<std::thread> workers;
    std::mutex queue_mutex;
    std::condition_variable queue_signal;
    std::deque<ZfsJob *> queue;
    bool stopping = false;

    std::mutex twin_mutex;
    struct Twin {
        std::vector<uint8_t> data;
        int users = 0;
    };
    std::unordered_map<std::string, Twin> twins;
    /* The game path of each content hash of the packs (zfs_path_of_content), made at its first use. */
    std::mutex content_mutex;
    bool content_ready = false;
    std::unordered_map<std::string, std::string> content_paths;
    std::unordered_map<const void *, std::string> twin_by_pointer;

    void sort_mounts() {
        std::stable_sort(mounts.begin(), mounts.end(), [](const Mount &a, const Mount &b) {
            if (a.priority != b.priority)
                return a.priority > b.priority;
            return a.order > b.order;
        });
    }

    void run_job(ZfsJob *job) {
        /* Read in pieces so progress is visible and a cancel takes effect soon. */
        const int64_t piece = ZPK_CHUNK_SIZE;
        int result = Z_OK;
        int64_t done = 0;
        while (done < job->size && result == Z_OK && !job->cancel.load()) {
            int64_t n = std::min(piece, job->size - done);
            result = zfs_read(job->file, job->offset + done, static_cast<uint8_t *>(job->out) + done, n);
            if (result == Z_OK) {
                done += n;
                job->done.store(done);
            }
        }
        if (result == Z_OK && job->cancel.load() && done < job->size)
            result = Z_ERROR_BUSY;
        {
            std::lock_guard<std::mutex> lock(job->mutex);
            job->state.store(result == Z_OK ? 1 : result);
        }
        job->finished.notify_all();
    }

    void worker() {
        for (;;) {
            ZfsJob *job;
            {
                std::unique_lock<std::mutex> lock(queue_mutex);
                queue_signal.wait(lock, [&] { return stopping || !queue.empty(); });
                if (queue.empty())
                    return;
                job = queue.front();
                queue.pop_front();
            }
            run_job(job);
        }
    }
};

ZfsSystem *zfs_create(int worker_threads) {
    ZfsSystem *fs = new ZfsSystem();
    if (worker_threads < 1)
        worker_threads = 1;
    for (int i = 0; i < worker_threads; i++)
        fs->workers.emplace_back([fs, i] {
            char name[16];
            std::snprintf(name, sizeof(name), "files-%d", i);
            zp_thread_set_name(name);
            fs->worker();
        });
    return fs;
}

void zfs_destroy(ZfsSystem *fs) {
    if (!fs)
        return;
    {
        std::lock_guard<std::mutex> lock(fs->queue_mutex);
        fs->stopping = true;
    }
    fs->queue_signal.notify_all();
    for (std::thread &t : fs->workers)
        t.join();
    for (Mount &m : fs->mounts)
        zpk_close(m.pack);
    delete fs;
}

int zfs_mount_pack(ZfsSystem *fs, const char *pack_path, int priority, ZpkPack **out) {
    int error = Z_OK;
    ZpkPack *pack = zpk_open(pack_path, &error);
    if (!pack)
        return error;
    Mount m;
    m.priority = priority;
    m.pack = pack;
    std::lock_guard<std::mutex> lock(fs->mounts_mutex);
    m.order = fs->next_order++;
    fs->mounts.push_back(m);
    fs->sort_mounts();
    if (out)
        *out = pack;
    return Z_OK;
}

int zfs_mount_folder(ZfsSystem *fs, const char *folder, int priority, uint32_t flags) {
    Mount m;
    m.priority = priority;
    m.folder = folder;
    if (!m.folder.empty() && m.folder.back() != '/' && m.folder.back() != '\\')
        m.folder += '/';
    m.flags = flags;
    /* Leave zfs_mount_folder unindexed so files added to the folder after mount remain visible;
     * static mod folders mounted via zfs_mount_override are pre-indexed. */
    std::lock_guard<std::mutex> lock(fs->mounts_mutex);
    m.order = fs->next_order++;
    fs->mounts.push_back(std::move(m));
    fs->sort_mounts();
    return Z_OK;
}

int zfs_mount_override(ZfsSystem *fs, const char *path, int priority, ZfsOverrideInfo *info) {
    namespace stdfs = std::filesystem;
    std::error_code ec;
    const stdfs::path where(path);
    stdfs::file_status status = stdfs::status(where, ec);
    if (ec || !stdfs::exists(status))
        return Z_ERROR_NOT_FOUND;
    ZfsOverrideInfo found = {};
    if (stdfs::is_directory(status)) {
        found.folder = true;
        Mount m;
        m.priority = priority;
        m.folder = path;
        if (!m.folder.empty() && m.folder.back() != '/' && m.folder.back() != '\\')
            m.folder += '/';
        m.flags = ZFS_FOLDER_SLASHES | ZFS_FOLDER_COLON_FOLDERS;
        m.folder_index = index_folder(m.folder);
        found.entry_count = m.folder_index->size();
        {
            std::lock_guard<std::mutex> lock(fs->mounts_mutex);
            m.order = fs->next_order++;
            fs->mounts.push_back(std::move(m));
            fs->sort_mounts();
        }
        if (info)
            *info = found;
        return Z_OK;
    }
    /* Every entry is checked against its content hash before the pack is mounted, so a damaged
     * override is refused whole instead of failing a read of the game later. */
    int result = Z_OK;
    ZpkPack *pack = zpk_open(path, &result);
    if (!pack)
        return result;
    found.entry_count = zpk_entry_count(pack);
    if (found.entry_count > 1) {
        const unsigned hw = std::thread::hardware_concurrency();
        const size_t thread_count =
            std::min<size_t>(std::min<size_t>(hw ? hw : 4u, 16u), static_cast<size_t>(found.entry_count));
        std::atomic<uint64_t> next_index{0};
        std::atomic<int> first_error{Z_OK};
        auto worker = [&]() {
            for (;;) {
                if (first_error.load(std::memory_order_relaxed) != Z_OK)
                    return;
                const uint64_t i = next_index.fetch_add(1, std::memory_order_relaxed);
                if (i >= found.entry_count)
                    return;
                const int r = zpk_verify_entry(pack, i);
                if (r != Z_OK) {
                    int expected = Z_OK;
                    first_error.compare_exchange_strong(expected, r, std::memory_order_relaxed);
                    return;
                }
            }
        };
        std::vector<std::thread> threads;
        threads.reserve(thread_count - 1);
        for (size_t t = 1; t < thread_count; t++)
            threads.emplace_back(worker);
        worker();
        for (std::thread &t : threads)
            t.join();
        result = first_error.load(std::memory_order_relaxed);
    } else if (found.entry_count == 1) {
        result = zpk_verify_entry(pack, 0);
    }
    if (result != Z_OK) {
        zpk_close(pack);
        return result;
    }
    Mount m;
    m.priority = priority;
    m.pack = pack;
    std::lock_guard<std::mutex> lock(fs->mounts_mutex);
    m.order = fs->next_order++;
    fs->mounts.push_back(std::move(m));
    fs->sort_mounts();
    if (info)
        *info = found;
    return Z_OK;
}

int zfs_mount_files(ZfsSystem *fs, const char *const *keys, const char *const *paths, size_t count, int priority) {
    if (!fs || (count && (!keys || !paths)))
        return Z_ERROR_INVALID_ARGUMENT;
    auto table = std::make_shared<LooseMap>();
    table->reserve(count);
    for (size_t i = 0; i < count; i++)
        (*table)[keys[i]] = paths[i];
    Mount m;
    m.priority = priority;
    m.table = std::move(table);
    std::lock_guard<std::mutex> lock(fs->mounts_mutex);
    m.order = fs->next_order++;
    fs->mounts.push_back(std::move(m));
    fs->sort_mounts();
    return Z_OK;
}

void zfs_set_disc(ZfsSystem *fs, uint32_t disc_tag) {
    fs->disc_tag.store(disc_tag);
}

ZfsFile *zfs_open(ZfsSystem *fs, const char *game_path) {
    return zfs_open_layer(fs, game_path, 0);
}

ZfsFile *zfs_open_layer(ZfsSystem *fs, const char *game_path, int depth) {
    uint32_t tag = fs->disc_tag.load();
    std::lock_guard<std::mutex> lock(fs->mounts_mutex);
    for (const Mount &m : fs->mounts) {
        if (m.pack) {
            int64_t index = zpk_find(m.pack, game_path, tag);
            if (index < 0)
                continue;
            if (depth-- > 0)
                continue;
            ZpkEntryInfo info;
            zpk_entry_info(m.pack, static_cast<uint64_t>(index), &info);
            ZfsFile *file = new ZfsFile();
            file->fs = fs;
            file->pack = m.pack;
            file->index = static_cast<uint64_t>(index);
            file->size = static_cast<int64_t>(info.size);
            file->flags = info.flags;
            return file;
        }
        /* A loose file. Pre-indexed table/override mounts avoid stat syscalls on misses;
         * dynamic folder mounts probe directly and validate regular file + size via fstat/_fstat64. */
        std::string dynamic_path;
        const std::string *path = m.find_loose(game_path, dynamic_path);
        if (!path)
            continue;
        std::FILE *f = nullptr;
        int64_t file_size = 0;
        if (!open_regular_loose(*path, &f, &file_size))
            continue;
        if (depth-- > 0) {
            std::fclose(f);
            continue;
        }
        ZfsFile *file = new ZfsFile();
        file->fs = fs;
        file->loose = f;
        file->size = file_size;
        return file;
    }
    return nullptr;
}

bool zfs_mount_priority(ZfsSystem *fs, const char *game_path, int *priority) {
    if (!fs || !game_path)
        return false;
    uint32_t tag = fs->disc_tag.load();
    std::lock_guard<std::mutex> lock(fs->mounts_mutex);
    for (const Mount &m : fs->mounts) {
        bool found = false;
        if (m.pack) {
            found = zpk_find(m.pack, game_path, tag) >= 0;
        } else {
            std::string dynamic_path;
            const std::string *path = m.find_loose(game_path, dynamic_path);
            if (path) {
                std::error_code ec;
                found = std::filesystem::is_regular_file(*path, ec);
            }
        }
        if (found) {
            if (priority)
                *priority = m.priority;
            return true;
        }
    }
    return false;
}

bool zfs_has_extension(ZfsSystem *fs, const char *extension, int min_priority) {
    if (!fs || !extension || !*extension)
        return false;
    const size_t tail = std::strlen(extension);
    auto ends_with = [&](const char *name, size_t length) {
        if (length < tail)
            return false;
        for (size_t i = 0; i < tail; i++)
            if (std::tolower(static_cast<unsigned char>(name[length - tail + i])) !=
                std::tolower(static_cast<unsigned char>(extension[i])))
                return false;
        return true;
    };
    std::lock_guard<std::mutex> lock(fs->mounts_mutex);
    for (const Mount &m : fs->mounts) {
        if (m.priority < min_priority)
            continue;
        if (m.pack) {
            const uint64_t count = zpk_entry_count(m.pack);
            for (uint64_t i = 0; i < count; i++) {
                ZpkEntryInfo info;
                if (zpk_entry_info(m.pack, i, &info) == Z_OK && ends_with(info.key, std::strlen(info.key)))
                    return true;
            }
            continue;
        }
        if (m.table) {
            for (const auto &entry : *m.table)
                if (ends_with(entry.first.c_str(), entry.first.size()))
                    return true;
            continue;
        }
        if (m.folder_index) {
            for (const auto &entry : *m.folder_index)
                if (ends_with(entry.first.c_str(), entry.first.size()))
                    return true;
            continue;
        }
        if (!m.folder.empty()) {
            namespace stdfs = std::filesystem;
            std::error_code ec;
            for (stdfs::recursive_directory_iterator it(m.folder, ec), end; !ec && it != end; it.increment(ec)) {
                std::error_code entry_ec;
                if (!it->is_regular_file(entry_ec))
                    continue;
                const std::string name = it->path().filename().string();
                if (ends_with(name.c_str(), name.size()))
                    return true;
            }
        }
    }
    return false;
}

bool zfs_content_hash(ZfsSystem *fs, const char *game_path, uint8_t hash[16]) {
    ZfsFile *file = fs && game_path ? zfs_open(fs, game_path) : nullptr;
    if (!file)
        return false;
    bool found = false;
    if (file->pack) {
        ZpkEntryInfo info;
        found = zpk_entry_info(file->pack, file->index, &info) == Z_OK;
        if (found)
            std::memcpy(hash, info.content_hash, 16);
    }
    zfs_close(file);
    return found;
}

bool zfs_path_of_content(ZfsSystem *fs, const uint8_t key[16], char *out, size_t size) {
    if (out && size)
        out[0] = 0;
    if (!fs || !key || !out || !size)
        return false;
    std::lock_guard<std::mutex> lock(fs->content_mutex);
    if (!fs->content_ready) {
        std::lock_guard<std::mutex> mounts(fs->mounts_mutex);
        /* The mounts in order, highest first: the first path of a hash is the one zfs_open gives. */
        for (const Mount &m : fs->mounts) {
            if (!m.pack)
                continue;
            const uint64_t count = zpk_entry_count(m.pack);
            for (uint64_t i = 0; i < count; i++) {
                ZpkEntryInfo info;
                if (zpk_entry_info(m.pack, i, &info) == Z_OK)
                    fs->content_paths.emplace(std::string(reinterpret_cast<const char *>(info.content_hash), 16),
                                              info.key);
            }
        }
        fs->content_ready = true;
    }
    auto at = fs->content_paths.find(std::string(reinterpret_cast<const char *>(key), 16));
    if (at == fs->content_paths.end() || at->second.size() >= size)
        return false;
    std::memcpy(out, at->second.c_str(), at->second.size() + 1);
    return true;
}

int64_t zfs_size(ZfsFile *file) {
    return file->size;
}

uint32_t zfs_flags(ZfsFile *file) {
    return file->flags;
}

int zfs_read(ZfsFile *file, int64_t offset, void *out, int64_t size) {
    if (offset < 0 || size < 0 || offset > file->size || size > file->size - offset)
        return Z_ERROR_RANGE;
    if (file->pack)
        return zpk_read(file->pack, file->index, static_cast<uint64_t>(offset), out, static_cast<size_t>(size));
    std::lock_guard<std::mutex> lock(file->loose_mutex);
    if (zfs_fseek(file->loose, offset, SEEK_SET) != 0)
        return Z_ERROR_IO;
    return std::fread(out, 1, static_cast<size_t>(size), file->loose) == static_cast<size_t>(size) ? Z_OK : Z_ERROR_IO;
}

void zfs_close(ZfsFile *file) {
    if (!file)
        return;
    if (file->loose)
        std::fclose(file->loose);
    delete file;
}

ZfsJob *zfs_read_async(ZfsFile *file, int64_t offset, void *out, int64_t size) {
    ZfsJob *job = new ZfsJob();
    job->file = file;
    job->offset = offset;
    job->size = size;
    job->out = out;
    ZfsSystem *fs = file->fs;
    {
        std::lock_guard<std::mutex> lock(fs->queue_mutex);
        fs->queue.push_back(job);
    }
    fs->queue_signal.notify_one();
    return job;
}

void zfs_set_reads_complete_at_poll(ZfsSystem *fs, bool enabled) {
    fs->complete_at_poll.store(enabled);
}

int zfs_job_poll(ZfsJob *job, int64_t *bytes_done) {
    if (job->file->fs->complete_at_poll.load())
        zfs_job_wait(job);
    if (bytes_done)
        *bytes_done = job->done.load();
    return job->state.load();
}

int zfs_job_wait(ZfsJob *job) {
    std::unique_lock<std::mutex> lock(job->mutex);
    job->finished.wait(lock, [&] { return job->state.load() != 0; });
    int state = job->state.load();
    return state == 1 ? Z_OK : state;
}

void zfs_job_cancel(ZfsJob *job) {
    /* A deterministic run lets the read finish: how much of it a cancel would leave written
     * depends on how far the worker got, and those bytes stay in the game's memory. */
    if (job->file->fs->complete_at_poll.load())
        return;
    job->cancel.store(true);
}

void zfs_job_release(ZfsJob *job) {
    if (!job)
        return;
    zfs_job_wait(job);
    delete job;
}

ZfsFile *zfs_twin_open_file(ZfsSystem *fs, const uint8_t key[16]) {
    char hex[33];
    for (int i = 0; i < 16; i++)
        std::snprintf(hex + i * 2, 3, "%02x", key[i]);
    return zfs_open(fs, hex);
}

int zfs_twin_open(ZfsSystem *fs, const uint8_t key[16], const void **data, size_t *size) {
    char hex[33];
    for (int i = 0; i < 16; i++)
        std::snprintf(hex + i * 2, 3, "%02x", key[i]);
    std::lock_guard<std::mutex> lock(fs->twin_mutex);
    auto it = fs->twins.find(hex);
    if (it == fs->twins.end()) {
        ZfsFile *file = zfs_open(fs, hex);
        if (!file)
            return Z_ERROR_NOT_FOUND;
        ZfsSystem::Twin twin;
        twin.data.resize(static_cast<size_t>(file->size));
        int result = zfs_read(file, 0, twin.data.data(), file->size);
        zfs_close(file);
        if (result != Z_OK)
            return result;
        it = fs->twins.emplace(hex, std::move(twin)).first;
        fs->twin_by_pointer[it->second.data.data()] = hex;
    }
    it->second.users++;
    *data = it->second.data.data();
    *size = it->second.data.size();
    return Z_OK;
}

void zfs_twin_release(ZfsSystem *fs, const void *data) {
    std::lock_guard<std::mutex> lock(fs->twin_mutex);
    auto by_pointer = fs->twin_by_pointer.find(data);
    if (by_pointer == fs->twin_by_pointer.end())
        return;
    auto it = fs->twins.find(by_pointer->second);
    if (it != fs->twins.end() && --it->second.users <= 0) {
        fs->twins.erase(it);
        fs->twin_by_pointer.erase(by_pointer);
    }
}

void zfs_content_key(const void *data, size_t size, uint8_t key[16]) {
    XXH128_canonical_t canonical;
    XXH128_canonicalFromHash(&canonical, XXH3_128bits(data, size));
    std::memcpy(key, canonical.digest, 16);
}
