/* Packs and the virtual file system.
 *
 * A pack (.zpk) holds entries addressed by key: a game path in the game's own
 * form, or a content key in hexadecimal for twins. The file system looks a
 * path up through a stack of mounted packs and folders, highest priority
 * first, with exact-case comparison.
 *
 * Mounting and unmounting are for the main thread while no read is running, except that a pack
 * may be mounted while the game runs (a disc's pack that appears later): opening is guarded
 * against it, and files already open keep reading from the pack they were found in. Opening,
 * reading and closing may happen on any thread. */
#ifndef ZOHAR_ZFS_H
#define ZOHAR_ZFS_H

#include "zohar/zbase.h"

ZOHAR_EXTERN_C_BEGIN

#define ZPK_CONTAINER_VERSION 1u
#define ZPK_CHUNK_SIZE (256u * 1024u)

enum { ZPK_KIND_MAIN = 1, ZPK_KIND_RENDER = 2, ZPK_KIND_PROJECT = 3, ZPK_KIND_OVERRIDE = 4 };
enum {
    ZPK_ENTRY_RAW = 1u << 0,     /* never compressed (movies) */
    ZPK_ENTRY_MANIFEST = 1u << 1 /* a scene archive manifest */
};

/* ---- Pack writer ---- */
typedef struct ZpkWriter ZpkWriter;
ZpkWriter *zpk_writer_create(const char *path, uint32_t kind, const uint8_t identity[16], int compression_level);
/* Like zpk_writer_create, but the work survives an interruption. The pack is written as
 * path + ".part" with a journal beside it, and the last call renames it. When both files of an
 * earlier run exist, the writer continues after the last complete entry of that run. */
ZpkWriter *zpk_writer_open_resumable(const char *path, uint32_t kind, const uint8_t identity[16],
                                     int compression_level);
/* The same for a pack whose identity can come from several places: source tells them apart (zd_image_mark), and what an
 * earlier run took from another one is not continued. It is not part of the finished pack. */
ZpkWriter *zpk_writer_open_resumable_from(const char *path, uint32_t kind, const uint8_t identity[16], uint64_t source,
                                          int compression_level);
/* True when the writer already holds an entry with this key and tag (from an earlier run). */
bool zpk_writer_has(const ZpkWriter *w, const char *key, uint32_t tag);
uint64_t zpk_writer_entry_count(const ZpkWriter *w);
/* Adds a whole entry from memory. */
int zpk_writer_add(ZpkWriter *w, const char *key, const void *data, size_t size, uint32_t tag, uint32_t flags);
/* Adds an entry in pieces, for data that does not fit in memory. */
int zpk_writer_begin(ZpkWriter *w, const char *key, uint32_t tag, uint32_t flags);
int zpk_writer_append(ZpkWriter *w, const void *data, size_t size);
int zpk_writer_end(ZpkWriter *w);
/* Writes the index and the header and closes the file. The writer is freed either way. */
int zpk_writer_finish(ZpkWriter *w);
void zpk_writer_abort(ZpkWriter *w); /* closes and deletes the unfinished file */
/* Closes the files and frees the writer, keeping the part file and the journal for zpk_writer_open_resumable:
 * the end of a run that is interrupted. (A writer that is only dropped keeps both files open, and on Windows
 * the next run cannot rename the part file over the pack while they are.) */
void zpk_writer_suspend(ZpkWriter *w);

/* ---- Pack reader ---- */
typedef struct ZpkPack ZpkPack;
typedef struct ZpkEntryInfo {
    const char *key;
    uint64_t size;
    uint32_t tag, flags;
    uint8_t content_hash[16];
} ZpkEntryInfo;

ZpkPack *zpk_open(const char *path, int *error);
/* What the pack reads of the process have done so far, over every pack: reads, bytes delivered,
 * compressed chunks expanded and the bytes they gave, the time spent expanding and the whole time
 * spent inside zpk_read (file reads and expansion, summed over threads). Safe from any thread. */
typedef struct ZpkCounters {
    uint64_t reads, bytes;
    uint64_t chunks_expanded, bytes_expanded;
    uint64_t expand_ns;
    uint64_t read_ns;
} ZpkCounters;
void zpk_counters(ZpkCounters *out);
void zpk_set_timing_enabled(bool enabled);
void zpk_close(ZpkPack *pack);
uint32_t zpk_kind(const ZpkPack *pack);
void zpk_identity(const ZpkPack *pack, uint8_t out[16]);
uint64_t zpk_entry_count(const ZpkPack *pack);
int zpk_entry_info(const ZpkPack *pack, uint64_t index, ZpkEntryInfo *out);
/* Index of the entry with this key whose tag is 0 or equals tag (any tag for ZFS_DISC_ALL), or -1. */
int64_t zpk_find(const ZpkPack *pack, const char *key, uint32_t tag);
int zpk_read(const ZpkPack *pack, uint64_t index, uint64_t offset, void *out, size_t size);
/* Reads the whole entry and checks its content hash. */
int zpk_verify_entry(const ZpkPack *pack, uint64_t index);

/* ---- Virtual file system ---- */
typedef struct ZfsSystem ZfsSystem;
typedef struct ZfsFile ZfsFile;
typedef struct ZfsJob ZfsJob;

enum {
    ZFS_FOLDER_SLASHES = 1u << 0, /* keys use '\\', files on disk use the system separator */
    /* A ':' of a key is a separator on disk too, so that a key such as twin:data\font1.tex is
     * the file twin/data/font1.tex, a name every file system accepts. */
    ZFS_FOLDER_COLON_FOLDERS = 1u << 1
};

ZfsSystem *zfs_create(int worker_threads);
void zfs_destroy(ZfsSystem *fs);
int zfs_mount_pack(ZfsSystem *fs, const char *pack_path, int priority, ZpkPack **out);
int zfs_mount_folder(ZfsSystem *fs, const char *folder, int priority, uint32_t flags);
/* Selects which disc's entries are visible besides the common ones (tag 0). ZFS_DISC_ALL makes
 * the entries of every disc visible, for a game whose discs hold different files and that can
 * run with all of them present at once. */
#define ZFS_DISC_ALL 0xFFFFFFFFu
void zfs_set_disc(ZfsSystem *fs, uint32_t disc_tag);
/* For deterministic runs: an asynchronous read is complete when it is polled the first time
 * (the poll waits for it), so the number of polls a read takes does not depend on the disk, and
 * a cancelled read is read whole, so the bytes it leaves in its buffer do not depend on how far
 * it had come. */
void zfs_set_reads_complete_at_poll(ZfsSystem *fs, bool enabled);

/* Override mounts (mods and translations).
 *
 * An override is a folder or a pack that is mounted above the game's packs: a file it holds
 * replaces the file of the same game path, and every other path resolves as before. A folder
 * holds the game paths as files below it, with '\' and ':' of a key as folder separators
 * (ZFS_FOLDER_SLASHES | ZFS_FOLDER_COLON_FOLDERS), so the key data\scene\ST0210.evt is the
 * file data/scene/ST0210.evt of the folder. A pack may be of any kind. The file system only
 * reads an override, it never writes into it. */
enum { ZFS_OVERRIDE_PRIORITY = 100 }; /* the first override; each later one is one higher */
typedef struct ZfsOverrideInfo {
    bool folder;          /* a folder, else a pack */
    uint64_t entry_count; /* the entries of a pack, the files below a folder */
} ZfsOverrideInfo;
/* Mounts a folder or a pack at priority. Returns Z_OK, Z_ERROR_NOT_FOUND when the path does not
 * exist, or the pack's error (Z_ERROR_FORMAT, Z_ERROR_CORRUPT ...) for a pack that cannot be
 * opened, in which case nothing is mounted. info may be null. */
int zfs_mount_override(ZfsSystem *fs, const char *path, int priority, ZfsOverrideInfo *info);
/* Mounts loose files by a table: key i is the file paths[i] on disk. For files whose places on disk
 * are not their keys, such as the files of a mod folder (zmod.h). The table is copied; a key named
 * twice takes its last file. A file removed after the mount is not found. */
int zfs_mount_files(ZfsSystem *fs, const char *const *keys, const char *const *paths, size_t count, int priority);

ZfsFile *zfs_open(ZfsSystem *fs, const char *game_path); /* null if absent */
/* The priority of the mount that zfs_open takes game_path from: false when no mount holds it. For
 * a choice between two files by the place of their mounts, such as a file's editable form against
 * a whole file that replaces it. */
bool zfs_mount_priority(ZfsSystem *fs, const char *game_path, int *priority);
/* Whether a mount of priority min_priority or above holds a key that ends with extension (".png"),
 * compared without case: a file of that name anywhere below a folder mount. Each call looks through
 * those mounts, the entries of a pack and the files of a folder until the first one found: for a
 * question asked once, such as whether any mod holds image replacements. */
bool zfs_has_extension(ZfsSystem *fs, const char *extension, int min_priority);
/* The content hash (zfs_content_key of its bytes) of the file game_path as the highest mount that
 * has it stores it: false when no pack holds it there (a loose file, or none). */
bool zfs_content_hash(ZfsSystem *fs, const char *game_path, uint8_t hash[16]);
/* Writes into out the game path of a file of the packs whose bytes have the content key key
 * (zfs_content_key), the first by the mounts' order. False, with out empty, when no pack holds
 * such a file. The first call reads the index of every pack mounted then into a table, which later
 * calls use: for code that holds a file's bytes and must name the file, when it has a reason to. */
bool zfs_path_of_content(ZfsSystem *fs, const uint8_t key[16], char *out, size_t size);
/* Like zfs_open, but the match depth mounts down: 0 is the file zfs_open gives, 1 the file that
 * one replaces, and so on. Null when fewer mounts hold the path. For readers that merge the
 * layers of a file, such as the game's text tables. */
ZfsFile *zfs_open_layer(ZfsSystem *fs, const char *game_path, int depth);
int64_t zfs_size(ZfsFile *file);
uint32_t zfs_flags(ZfsFile *file); /* ZPK_ENTRY_ flags, 0 for a loose file */
int zfs_read(ZfsFile *file, int64_t offset, void *out, int64_t size);
void zfs_close(ZfsFile *file);

/* Asynchronous read. The buffer and the file must stay valid until the job is released. */
ZfsJob *zfs_read_async(ZfsFile *file, int64_t offset, void *out, int64_t size);
int zfs_job_poll(ZfsJob *job, int64_t *bytes_done); /* 0 running, 1 done, negative ZError */
int zfs_job_wait(ZfsJob *job);                      /* blocks, returns Z_OK or the error */
void zfs_job_cancel(ZfsJob *job);                   /* asks the job to stop early (see above) */
void zfs_job_release(ZfsJob *job);                  /* waits for the worker to let go, then frees */

/* Twin lookup by content key. The data stays valid until zfs_twin_release. */
int zfs_twin_open(ZfsSystem *fs, const uint8_t key[16], const void **data, size_t *size);
void zfs_twin_release(ZfsSystem *fs, const void *data);
/* The twin of a content key as a file, for code that reads only parts of it (the pictures of a
 * texture set as they are needed) and keeps no copy of the whole. Null when no mount has it. */
ZfsFile *zfs_twin_open_file(ZfsSystem *fs, const uint8_t key[16]);
/* The content key of an asset whose span is all the given bytes: XXH3-128 in its canonical
 * form, as the converters compute it. For code that holds an asset in memory and looks for
 * its twin. */
void zfs_content_key(const void *data, size_t size, uint8_t key[16]);

ZOHAR_EXTERN_C_END

#endif
