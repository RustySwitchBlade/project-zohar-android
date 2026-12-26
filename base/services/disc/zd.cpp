#include "zd_internal.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"

#include <xxhash.h>

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#define zd_fseek _fseeki64
#define zd_ftell _ftelli64
#else
#define zd_fseek fseeko
#define zd_ftell ftello
#endif

namespace zd {

std::FILE *open_image_file(const char *path) {
    return zp_is_document(path) ? zp_open_document(path) : std::fopen(path, "rb");
}

File::~File() {
    if (file_)
        std::fclose(file_);
}

bool File::open(const char *path) {
    file_ = open_image_file(path);
    /* A document of a cloud service can be a stream, which has no size and no way back. */
    if (!file_ || zd_fseek(file_, 0, SEEK_END) != 0)
        return false;
    const int64_t end = static_cast<int64_t>(zd_ftell(file_));
    if (end < 0)
        return false;
    size_ = static_cast<uint64_t>(end);
    return true;
}

/* The time of the last write, or that of the last change of any kind (on Windows of the creation). */
static int64_t file_time(std::FILE *file, bool written) {
#ifdef _WIN32
    struct _stat64 info;
    return _fstat64(_fileno(file), &info) == 0
               ? static_cast<int64_t>(written ? info.st_mtime : info.st_ctime) * 1000000000
               : 0;
#else
    struct stat info;
    if (fstat(fileno(file), &info) != 0)
        return 0;
#ifdef __APPLE__
    const struct timespec &time = written ? info.st_mtimespec : info.st_ctimespec;
#else
    const struct timespec &time = written ? info.st_mtim : info.st_ctim;
#endif
    return static_cast<int64_t>(time.tv_sec) * 1000000000 + time.tv_nsec;
#endif
}

int64_t File::modified() const {
    return file_time(file_, true);
}

int64_t File::placed() const {
    return file_time(file_, false);
}

bool File::read_at(uint64_t offset, void *out, size_t size) {
    if (offset + size > size_)
        return false;
    if (zd_fseek(file_, static_cast<int64_t>(offset), SEEK_SET) != 0)
        return false;
    return std::fread(out, 1, size, file_) == size;
}

namespace {

class RawIso final : public SectorSource {
  public:
    File file;
    int kind() const override { return ZD_KIND_ISO; }
    uint64_t sector_count() const override { return file.size() / ZD_SECTOR_SIZE; }
    int read(uint64_t lba, uint32_t count, void *out) override {
        return file.read_at(lba * ZD_SECTOR_SIZE, out, static_cast<size_t>(count) * ZD_SECTOR_SIZE) ? Z_OK : Z_ERROR_IO;
    }
};

} // namespace

std::unique_ptr<SectorSource> open_raw_iso(const char *path, int *error) {
    auto iso = std::make_unique<RawIso>();
    if (!iso->file.open(path)) {
        *error = Z_ERROR_NOT_FOUND;
        return nullptr;
    }
    return iso;
}

} // namespace zd

namespace {

uint32_t read_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

std::string upper(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

/* Splits a path into upper-case components without version suffixes. */
std::vector<std::string> split_path(const char *path) {
    std::vector<std::string> parts;
    std::string current;
    for (const char *p = path;; p++) {
        if (*p == '/' || *p == '\\' || *p == '\0') {
            if (!current.empty()) {
                size_t semi = current.find(';');
                if (semi != std::string::npos)
                    current.resize(semi);
                parts.push_back(upper(current));
                current.clear();
            }
            if (*p == '\0')
                break;
        } else {
            current += *p;
        }
    }
    return parts;
}

struct Entry {
    std::string name;       /* as stored, without the version suffix */
    std::string upper_name; /* upper-case name for case-insensitive ISO lookups */
    ZdExtent extent;
};

} // namespace

struct ZdDisc {
    std::mutex mutex;
    std::unique_ptr<zd::SectorSource> source; /* null for a folder */
    std::filesystem::path folder;
    std::vector<std::filesystem::path> folder_files; /* indexed by ZdExtent.location */
    std::unordered_map<uint64_t, std::vector<Entry>> dir_cache;
    struct FolderHandle {
        uint64_t location = UINT64_MAX;
        uint64_t lru = 0;
        std::unique_ptr<zd::File> file;
    };
    FolderHandle folder_handles[4];
    uint64_t folder_lru_clock = 0;
    ZdDiscInfo info = {};
    ZdExtent root = {};
    /* The second layer of a two-layer image has its own volume, with positions
     * counted from the layer's start. Its root is listed together with the first. */
    ZdExtent second_root = {};

    int read_dir_uncached(const ZdExtent &dir, std::vector<Entry> &out);
    int get_dir(const ZdExtent &dir, const std::vector<Entry> **out);
    int find(const char *path, ZdExtent *out);
    int read(const ZdExtent &extent, uint64_t offset, void *out, size_t size);
};

int ZdDisc::read_dir_uncached(const ZdExtent &dir, std::vector<Entry> &out) {
    if (!source) {
        std::error_code ec;
        const std::filesystem::path &base = dir.location == UINT64_MAX ? folder : folder_files[dir.location];
        for (const auto &item : std::filesystem::directory_iterator(base, ec)) {
            Entry e;
            e.name = item.path().filename().string();
            e.upper_name = upper(e.name);
            e.extent.is_directory = item.is_directory(ec);
            /* Symbolic links to directories are not followed: an extracted tree may link to itself. */
            if (item.is_symlink(ec) && e.extent.is_directory)
                continue;
            e.extent.size = e.extent.is_directory ? 0 : static_cast<uint64_t>(item.file_size(ec));
            e.extent.location = folder_files.size();
            folder_files.push_back(item.path());
            out.push_back(std::move(e));
        }
        return ec ? Z_ERROR_IO : Z_OK;
    }

    if (dir.size > (64u << 20))
        return Z_ERROR_CORRUPT;
    std::vector<uint8_t> data((dir.size + ZD_SECTOR_SIZE - 1) / ZD_SECTOR_SIZE * ZD_SECTOR_SIZE);
    int result = source->read(dir.location, static_cast<uint32_t>(data.size() / ZD_SECTOR_SIZE), data.data());
    if (result != Z_OK)
        return result;
    /* A directory of the second layer holds positions relative to that layer. */
    const uint64_t layer_base = (info.layer_break != 0 && dir.location >= info.layer_break) ? info.layer_break : 0;
    size_t pos = 0;
    while (pos < data.size()) {
        uint8_t length = data[pos];
        if (length == 0) {
            /* Records do not cross sectors. The rest of this sector is padding. */
            pos = (pos / ZD_SECTOR_SIZE + 1) * ZD_SECTOR_SIZE;
            continue;
        }
        if (length < 34 || pos + length > data.size())
            return Z_ERROR_CORRUPT;
        const uint8_t *record = &data[pos];
        uint8_t name_length = record[32];
        if (33u + name_length > length)
            return Z_ERROR_CORRUPT;
        pos += length;
        /* Names 0x00 and 0x01 are the directory itself and its parent. */
        if (name_length == 1 && record[33] <= 1)
            continue;
        Entry e;
        e.name.assign(reinterpret_cast<const char *>(record + 33), name_length);
        size_t semi = e.name.find(';');
        if (semi != std::string::npos)
            e.name.resize(semi);
        if (!e.name.empty() && e.name.back() == '.')
            e.name.pop_back();
        e.upper_name = upper(e.name);
        e.extent.location = read_u32(record + 2) + record[1] + layer_base;
        e.extent.size = read_u32(record + 10);
        e.extent.is_directory = (record[25] & 2) != 0;
        out.push_back(std::move(e));
    }
    if (second_root.is_directory && dir.location == root.location && second_root.location != root.location)
        return read_dir_uncached(second_root, out);
    return Z_OK;
}

int ZdDisc::get_dir(const ZdExtent &dir, const std::vector<Entry> **out) {
    auto it = dir_cache.find(dir.location);
    if (it != dir_cache.end()) {
        *out = &it->second;
        return Z_OK;
    }
    std::vector<Entry> entries;
    int result = read_dir_uncached(dir, entries);
    if (result != Z_OK)
        return result;
    auto inserted = dir_cache.emplace(dir.location, std::move(entries)).first;
    *out = &inserted->second;
    return Z_OK;
}

int ZdDisc::find(const char *path, ZdExtent *out) {
    ZdExtent current = root;
    for (const std::string &part : split_path(path)) {
        if (!current.is_directory)
            return Z_ERROR_NOT_FOUND;
        const std::vector<Entry> *entries = nullptr;
        int result = get_dir(current, &entries);
        if (result != Z_OK)
            return result;
        bool found = false;
        for (const Entry &e : *entries) {
            if (e.upper_name == part) {
                current = e.extent;
                found = true;
                break;
            }
        }
        if (!found)
            return Z_ERROR_NOT_FOUND;
    }
    *out = current;
    return Z_OK;
}

int ZdDisc::read(const ZdExtent &extent, uint64_t offset, void *out, size_t size) {
    if (offset > extent.size || size > extent.size - offset)
        return Z_ERROR_RANGE;
    if (size == 0)
        return Z_OK;
    if (!source) {
        if (extent.location >= folder_files.size())
            return Z_ERROR_INVALID_ARGUMENT;
        FolderHandle *slot = nullptr;
        for (FolderHandle &h : folder_handles) {
            if (h.file && h.location == extent.location) {
                slot = &h;
                break;
            }
        }
        if (!slot) {
            slot = &folder_handles[0];
            for (int i = 1; i < 4; i++) {
                if (!folder_handles[i].file) {
                    slot = &folder_handles[i];
                    break;
                }
                if (slot->file && folder_handles[i].lru < slot->lru)
                    slot = &folder_handles[i];
            }
            auto file = std::make_unique<zd::File>();
            if (!file->open(folder_files[extent.location].string().c_str()))
                return Z_ERROR_IO;
            slot->location = extent.location;
            slot->file = std::move(file);
        }
        slot->lru = ++folder_lru_clock;
        return slot->file->read_at(offset, out, size) ? Z_OK : Z_ERROR_IO;
    }
    uint8_t *dst = static_cast<uint8_t *>(out);
    uint64_t lba = extent.location + offset / ZD_SECTOR_SIZE;
    size_t in_sector = static_cast<size_t>(offset % ZD_SECTOR_SIZE);
    uint8_t sector[ZD_SECTOR_SIZE];
    /* Leading partial sector. */
    if (in_sector != 0) {
        int result = source->read(lba, 1, sector);
        if (result != Z_OK)
            return result;
        size_t n = std::min(size, static_cast<size_t>(ZD_SECTOR_SIZE) - in_sector);
        std::memcpy(dst, sector + in_sector, n);
        dst += n;
        size -= n;
        lba++;
    }
    /* Whole sectors, in runs that keep the count inside 32 bits. */
    while (size >= ZD_SECTOR_SIZE) {
        uint32_t count = static_cast<uint32_t>(std::min<uint64_t>(size / ZD_SECTOR_SIZE, 1u << 16));
        int result = source->read(lba, count, dst);
        if (result != Z_OK)
            return result;
        dst += static_cast<size_t>(count) * ZD_SECTOR_SIZE;
        size -= static_cast<size_t>(count) * ZD_SECTOR_SIZE;
        lba += count;
    }
    if (size > 0) {
        int result = source->read(lba, 1, sector);
        if (result != Z_OK)
            return result;
        std::memcpy(dst, sector, size);
    }
    return Z_OK;
}

namespace {

void trim_right(char *text) {
    size_t n = std::strlen(text);
    while (n > 0 && (text[n - 1] == ' ' || text[n - 1] == '\r' || text[n - 1] == '\n'))
        text[--n] = '\0';
}

/* Reads the boot executable's name from SYSTEM.CNF: "BOOT2 = cdrom0:\NAME;1". */
int read_boot_file(ZdDisc *disc) {
    ZdExtent cnf;
    int result = disc->find("SYSTEM.CNF", &cnf);
    if (result != Z_OK || cnf.is_directory || cnf.size == 0 || cnf.size > 4096)
        return result;
    std::string text(cnf.size, '\0');
    result = disc->read(cnf, 0, text.data(), text.size());
    if (result != Z_OK)
        return result;
    size_t at = text.find("BOOT2");
    if (at == std::string::npos)
        at = text.find("BOOT");
    if (at == std::string::npos)
        return Z_OK;
    size_t end = text.find_first_of("\r\n", at);
    std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
    size_t start = line.find_last_of(":\\/");
    if (start == std::string::npos)
        start = line.find('=');
    if (start == std::string::npos)
        return Z_OK;
    std::string name = line.substr(start + 1);
    size_t semi = name.find(';');
    if (semi != std::string::npos)
        name.resize(semi);
    while (!name.empty() && name.front() == ' ')
        name.erase(name.begin());
    std::snprintf(disc->info.boot_file, sizeof(disc->info.boot_file), "%s", name.c_str());
    trim_right(disc->info.boot_file);
    return Z_OK;
}

int open_image(ZdDisc *disc) {
    uint8_t sector[ZD_SECTOR_SIZE];
    /* An image that has to be unpacked first can be stopped, or be found to be damaged. */
    const bool packed = disc->source->kind() == ZD_KIND_PACKED;
    int result = disc->source->read(16, 1, sector);
    if (result != Z_OK)
        return packed ? result : Z_ERROR_FORMAT;
    if (sector[0] != 1 || std::memcmp(sector + 1, "CD001", 5) != 0)
        return Z_ERROR_FORMAT;
    std::memcpy(disc->info.volume_id, sector + 40, 32);
    disc->info.volume_id[32] = '\0';
    trim_right(disc->info.volume_id);
    disc->info.kind = disc->source->kind();
    disc->info.sector_count = disc->source->sector_count();
    disc->info.layer_count = 1;
    disc->root.location = read_u32(sector + 156 + 2) + sector[156 + 1];
    disc->root.size = read_u32(sector + 156 + 10);
    disc->root.is_directory = true;

    /* A two-layer image carries a second volume. The first volume's size counts
     * 16 sectors more than the first layer holds, so the second layer's own
     * descriptor (its sector 16) sits exactly at that size in the image. */
    uint64_t volume_sectors = read_u32(sector + 80);
    if (volume_sectors > 16 && volume_sectors + 1 <= disc->info.sector_count && !disc->info.partial) {
        uint8_t second[ZD_SECTOR_SIZE];
        result = disc->source->read(volume_sectors, 1, second);
        if (result != Z_OK && packed)
            return result;
        if (result == Z_OK && second[0] == 1 && std::memcmp(second + 1, "CD001", 5) == 0) {
            disc->info.layer_count = 2;
            disc->info.layer_break = volume_sectors - 16;
            disc->second_root.location = read_u32(second + 156 + 2) + second[156 + 1] + disc->info.layer_break;
            disc->second_root.size = read_u32(second + 156 + 10);
            disc->second_root.is_directory = true;
        }
    }
    return Z_OK;
}

} // namespace

ZdDisc *zd_open(const char *path, int *error) {
    return zd_open_watched(path, false, nullptr, nullptr, error);
}

ZdDisc *zd_open_watched(const char *path, bool quick, ZdWatch watch, void *user, int *error) {
    int local_error = Z_OK;
    if (!error)
        error = &local_error;
    *error = Z_OK;
    auto disc = std::make_unique<ZdDisc>();
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
        disc->folder = path;
        disc->info.kind = ZD_KIND_FOLDER;
        disc->info.layer_count = 1;
        disc->root.location = UINT64_MAX;
        disc->root.is_directory = true;
        read_boot_file(disc.get());
        return disc.release();
    }
    /* Try the compressed forms first: each recognizes its own magic value. */
    disc->source = zd::open_chd(path, error);
    if (!disc->source && *error == Z_ERROR_FORMAT)
        disc->source = zd::open_cso(path, error);
    if (!disc->source && *error == Z_ERROR_FORMAT)
        disc->source = zd::open_packed(path, quick, watch, user, error);
    if (!disc->source && *error == Z_ERROR_FORMAT)
        disc->source = zd::open_raw_iso(path, error);
    if (!disc->source)
        return nullptr;
    disc->info.partial = quick && disc->source->in_order();
    *error = open_image(disc.get());
    if (*error != Z_OK)
        return nullptr;
    /* A disc without the file is one all the same, but not one that is damaged there or that was stopped. */
    const int result = read_boot_file(disc.get());
    if (result == Z_ERROR_BUSY || (disc->source->in_order() && (result == Z_ERROR_CORRUPT || result == Z_ERROR_IO))) {
        *error = result;
        return nullptr;
    }
    return disc.release();
}

bool zd_is_packed_file(const char *path) {
    static const std::string_view kPacked[] = {
        {"7z\xBC\xAF\x27\x1C", 6},
        {"PK\3\4", 4},           /* zip */
        {"PK\7\10", 4},          /* zip in parts, its first */
        {"Rar!\x1A\7", 6},       /* of version 4 and of 5 */
        {"\x1F\x8B\10", 3},      /* gzip */
        {"\3757zXZ\0", 6},       /* xz */
        {"BZh", 3},              /* bzip2 */
        {"\x28\xB5\x2F\xFD", 4}, /* zstd */
    };
    zd::File file;
    char head[6];
    return file.open(path) && file.read_at(0, head, sizeof(head)) &&
           std::any_of(std::begin(kPacked), std::end(kPacked), [&](std::string_view magic) {
               return std::string_view(head, sizeof(head)).substr(0, magic.size()) == magic;
           });
}

void zd_close(ZdDisc *disc) {
    delete disc;
}

int zd_check(ZdDisc *disc) {
    std::lock_guard<std::mutex> lock(disc->mutex);
    return disc->source ? disc->source->check() : Z_OK;
}

uint64_t zd_image_mark(ZdDisc *disc) {
    std::lock_guard<std::mutex> lock(disc->mutex);
    return disc->source ? disc->source->mark() : 0;
}

void zd_rest(ZdDisc *disc) {
    std::lock_guard<std::mutex> lock(disc->mutex);
    if (disc->source)
        disc->source->rest();
}

int zd_info(ZdDisc *disc, ZdDiscInfo *out) {
    *out = disc->info;
    return Z_OK;
}

int zd_read_sectors(ZdDisc *disc, uint64_t lba, uint32_t count, void *out) {
    if (!disc->source)
        return Z_ERROR_UNSUPPORTED;
    std::lock_guard<std::mutex> lock(disc->mutex);
    if (lba + count > disc->source->sector_count())
        return Z_ERROR_RANGE;
    return disc->source->read(lba, count, out);
}

int zd_find_file(ZdDisc *disc, const char *iso_path, ZdExtent *out) {
    std::lock_guard<std::mutex> lock(disc->mutex);
    return disc->find(iso_path, out);
}

int zd_read(ZdDisc *disc, const ZdExtent *extent, uint64_t offset, void *out, size_t size) {
    std::lock_guard<std::mutex> lock(disc->mutex);
    return disc->read(*extent, offset, out, size);
}

int zd_list(ZdDisc *disc, const char *iso_path, ZdListCallback callback, void *user) {
    std::vector<Entry> entries;
    {
        std::lock_guard<std::mutex> lock(disc->mutex);
        ZdExtent dir;
        int result = disc->find(iso_path ? iso_path : "", &dir);
        if (result != Z_OK)
            return result;
        if (!dir.is_directory)
            return Z_ERROR_INVALID_ARGUMENT;
        const std::vector<Entry> *cached = nullptr;
        result = disc->get_dir(dir, &cached);
        if (result != Z_OK)
            return result;
        entries = *cached;
    }
    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) { return a.name < b.name; });
    for (const Entry &e : entries)
        callback(user, e.name.c_str(), &e.extent);
    return Z_OK;
}

int zd_hash_file(ZdDisc *disc, const char *iso_path, uint8_t out[16]) {
    ZdExtent extent;
    int result = zd_find_file(disc, iso_path, &extent);
    if (result != Z_OK)
        return result;
    if (extent.is_directory)
        return Z_ERROR_INVALID_ARGUMENT;
    XXH3_state_t *state = XXH3_createState();
    XXH3_128bits_reset(state);
    std::vector<uint8_t> buffer(1u << 20);
    for (uint64_t offset = 0; offset < extent.size;) {
        size_t n = static_cast<size_t>(std::min<uint64_t>(buffer.size(), extent.size - offset));
        result = zd_read(disc, &extent, offset, buffer.data(), n);
        if (result != Z_OK) {
            XXH3_freeState(state);
            return result;
        }
        XXH3_128bits_update(state, buffer.data(), n);
        offset += n;
    }
    XXH128_canonical_t canonical;
    XXH128_canonicalFromHash(&canonical, XXH3_128bits_digest(state));
    XXH3_freeState(state);
    std::memcpy(out, canonical.digest, 16);
    return Z_OK;
}
