/* Shared by the disc reader and its image sources. Not a public header. */
#ifndef ZOHAR_ZD_INTERNAL_H
#define ZOHAR_ZD_INTERNAL_H

#include "zohar/zd.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

namespace zd {

/* A source of 2048-byte sectors. Calls are serialized by the disc object. */
class SectorSource {
  public:
    virtual ~SectorSource() = default;
    virtual int kind() const = 0;
    virtual uint64_t sector_count() const = 0;
    virtual int read(uint64_t lba, uint32_t count, void *out) = 0;
    /* Whether it can only be read from its beginning on: an image that is unpacked. */
    virtual bool in_order() const { return false; }
    /* zd_image_mark, zd_check and zd_rest. */
    virtual uint64_t mark() const { return 0; }
    virtual int check() { return Z_OK; }
    virtual void rest() {}
};

/* Opens a disc image for reading. On Android the path can be the address of a document the player chose in the
 * system's file chooser (zp_open_document). Null when it cannot be opened. */
std::FILE *open_image_file(const char *path);

/* 64-bit file access over the C library. */
class File {
  public:
    ~File();
    bool open(const char *path);
    uint64_t size() const { return size_; }
    int64_t modified() const; /* when its contents last changed, in nanoseconds, 0 when not known */
    /* When the file came to be here, as far as the system says. Copying can keep the time above, but not this one. */
    int64_t placed() const;
    bool read_at(uint64_t offset, void *out, size_t size);

  private:
    std::FILE *file_ = nullptr;
    uint64_t size_ = 0;
};

std::unique_ptr<SectorSource> open_raw_iso(const char *path, int *error);
/* Compressed sources return null with *error = Z_ERROR_FORMAT when the file is not theirs. */
std::unique_ptr<SectorSource> open_cso(const char *path, int *error);
std::unique_ptr<SectorSource> open_chd(const char *path, int *error);
/* An image inside a 7z or zip file. Of these, one that cannot be read here gives Z_ERROR_UNSUPPORTED, and one that is
 * damaged or not complete Z_ERROR_CORRUPT. */
std::unique_ptr<SectorSource> open_packed(const char *path, bool quick, ZdWatch watch, void *watch_user, int *error);

/* The memory a packed image is read with. The tests make it small, so that small files use it as large ones do. */
struct PackedSizes {
    size_t ahead = 64u << 20; /* the ring's room beyond the dictionary, at least back + 2 * piece */
    size_t back = 32u << 20;  /* how far behind the last read the ring still holds everything */
    size_t piece = 1u << 20;  /* unpacked at a time */
    size_t start = 1u << 20;  /* the beginning of the image that is kept, at least 17 sectors */
    size_t keep = 16u << 20;  /* the largest directory, or file of the root, that is kept */
    size_t quick = 64u << 20; /* what is unpacked at most of an image that is opened quickly */
};
void packed_sizes(const PackedSizes &sizes);

} // namespace zd

#endif
