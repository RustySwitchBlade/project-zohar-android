/* Disc reading: ISO 9660 images, compressed images, images inside a 7z or zip file and folders of extracted files.
 *
 * A disc object may be used from several threads. Reads are serialized inside. */
#ifndef ZOHAR_ZD_H
#define ZOHAR_ZD_H

#include "zohar/zbase.h"

ZOHAR_EXTERN_C_BEGIN

#define ZD_SECTOR_SIZE 2048

typedef struct ZdDisc ZdDisc;

enum {
    ZD_KIND_ISO = 0,
    ZD_KIND_FOLDER = 1,
    ZD_KIND_CHD = 2,
    ZD_KIND_CSO = 3,
    ZD_KIND_ZSO = 4,
    ZD_KIND_PACKED = 5 /* an image inside a 7z or zip file */
};

typedef struct ZdDiscInfo {
    int kind;
    char volume_id[33];
    char boot_file[64];    /* name of the boot executable from SYSTEM.CNF, empty if absent */
    uint64_t sector_count; /* 0 for a folder */
    int layer_count;       /* 1 or 2, 1 for a folder */
    uint64_t layer_break;  /* first sector of the second layer, 0 with one layer */
    bool partial;          /* opened quickly (zd_open_watched), and the rest was not looked at */
} ZdDiscInfo;

typedef struct ZdExtent {
    uint64_t location; /* first sector, or an internal file index for a folder */
    uint64_t size;     /* bytes */
    bool is_directory;
} ZdExtent;

typedef void (*ZdListCallback)(void *user, const char *name, const ZdExtent *extent);

/* Opens an image file or a folder. Returns null and sets *error (a ZError) on failure.
 *
 * A 7z or zip file with one disc image in it is read as that image, which is unpacked while it is
 * read. That is made for reading from the start to the end. A jump forward has to unpack all that
 * lies between, and a jump back starts at the beginning again. The disc is only known whole when its
 * second layer was reached, so opening one can take minutes. Z_ERROR_UNSUPPORTED tells that the file
 * is packed in a way that is not read here, Z_ERROR_CORRUPT that it is damaged or not complete. */
ZdDisc *zd_open(const char *path, int *error);
/* Asked at each read of a packed image, for every megabyte of it, and about ten times a second
 * while a read has to wait: bytes_done of bytes_total are unpacked on the way to what is read.
 * Both are 0 during the first second of a wait, which is not worth showing. Returning false ends
 * the read, and the function that reads gives Z_ERROR_BUSY. Called on the reading thread. */
typedef bool (*ZdWatch)(void *user, uint64_t bytes_done, uint64_t bytes_total);
/* zd_open with a watch, which stays in use until the disc is closed. quick is for telling which disc
 * a file is: of an image that has to be unpacked only the beginning is read, which takes a moment and
 * not minutes. The disc then has no second layer, what lies further on gives Z_ERROR_RANGE, and
 * ZdDiscInfo.partial is set. */
ZdDisc *zd_open_watched(const char *path, bool quick, ZdWatch watch, void *user, int *error);
/* Gives back the memory that a packed image is unpacked in, for work that does not need the disc. A
 * later read starts at the beginning of the image again. */
void zd_rest(ZdDisc *disc);
/* Reads what was not read yet of a packed image, all of it if need be, and compares the checksum that the packed
 * file has for it. Z_ERROR_CORRUPT when they differ. Z_OK at once for any other disc. */
int zd_check(ZdDisc *disc);
/* Tells one packed file from another copy of it: whether one of them is damaged only zd_check shows, so what was taken
 * from the one is not to be mixed with what comes from the other. 0 for any other disc, which has nothing to check. */
uint64_t zd_image_mark(ZdDisc *disc);
/* Whether a file zd_open refused is packed, by its first bytes: 7z, zip, rar, gzip, xz, bzip2 or
 * zstd. The disc image can be inside, and has to be unpacked before it is read. */
bool zd_is_packed_file(const char *path);
void zd_close(ZdDisc *disc);
int zd_info(ZdDisc *disc, ZdDiscInfo *out);
/* Raw sector access. Z_ERROR_UNSUPPORTED for a folder. */
int zd_read_sectors(ZdDisc *disc, uint64_t lba, uint32_t count, void *out);
/* Finds a file or directory by path. Separators may be '/' or '\\', case is
 * ignored and the ";1" version suffix is optional. */
int zd_find_file(ZdDisc *disc, const char *iso_path, ZdExtent *out);
/* Reads bytes of a file found with zd_find_file. */
int zd_read(ZdDisc *disc, const ZdExtent *extent, uint64_t offset, void *out, size_t size);
/* Calls the callback for every entry of a directory ("" or "/" is the root). */
int zd_list(ZdDisc *disc, const char *iso_path, ZdListCallback callback, void *user);
/* XXH3-128 of a file's bytes, in canonical (big-endian) form. */
int zd_hash_file(ZdDisc *disc, const char *iso_path, uint8_t out[16]);

ZOHAR_EXTERN_C_END

#endif
