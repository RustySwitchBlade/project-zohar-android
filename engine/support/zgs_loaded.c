/* The game paths of the files the game read into its memory, see engine/zgs_loaded.h. */
#include "engine/zgs_loaded.h"

#include <stdio.h>
#include <string.h>

#define LOADED_SLOTS 1024

typedef struct Loaded {
    const unsigned char *start; /* null: a free slot */
    size_t size;
    unsigned long long serial; /* larger for a newer note */
    char path[ZGS_LOADED_PATH_BYTES];
} Loaded;

static Loaded loaded[LOADED_SLOTS];
static unsigned long long next_serial = 1;

void zgs_loaded_note(const void *data, size_t size, const char *game_path) {
    const unsigned char *start = data;
    Loaded *slot = 0;
    Loaded *same = 0;
    int i;

    if (!start || size == 0 || !game_path)
        return;
    for (i = 0; i < LOADED_SLOTS; i++) {
        Loaded *entry = &loaded[i];
        int overlaps, holds;

        if (!entry->start)
            continue;
        if (entry->start == start && entry->size == size && strcmp(entry->path, game_path) == 0) {
            same = entry;
            continue;
        }
        overlaps = entry->start < start + size && start < entry->start + entry->size;
        holds = entry->start <= start && start + size <= entry->start + entry->size;
        if (overlaps && !(holds && (entry->start != start || entry->size != size)))
            entry->start = 0;
    }
    if (same) {
        same->serial = next_serial++;
        return;
    }
    for (i = 0; i < LOADED_SLOTS; i++) {
        if (!loaded[i].start) {
            slot = &loaded[i];
            break;
        }
        if (!slot || loaded[i].serial < slot->serial)
            slot = &loaded[i];
    }
    slot->start = start;
    slot->size = size;
    slot->serial = next_serial++;
    snprintf(slot->path, sizeof(slot->path), "%s", game_path);
}

/* Whether the length bytes at at are those of the file path at offset, as the file system holds it:
 * true too when the file system holds no file of that path (a member). */
static int same_as_file(ZfsSystem *files, const char *path, size_t offset, const unsigned char *at, size_t length) {
    unsigned char piece[4096];
    ZfsFile *file = zfs_open(files, path);
    size_t done = 0;
    int same = 1;

    if (!file)
        return 1;
    if ((int64_t)(offset + length) > zfs_size(file))
        same = 0;
    while (same && done < length) {
        size_t n = length - done < sizeof(piece) ? length - done : sizeof(piece);

        same = zfs_read(file, (int64_t)(offset + done), piece, (int64_t)n) == Z_OK && memcmp(piece, at + done, n) == 0;
        done += n;
    }
    zfs_close(file);
    return same;
}

int zgs_loaded_path(ZfsSystem *files, const void *address, size_t length, char *out, size_t size) {
    const unsigned char *at = address;
    unsigned long long below = ~0ull;

    if (out && size)
        out[0] = 0;
    if (!at || !out || !size)
        return -1;
    /* The notes that hold the address, newest first, until one holds the file's bytes there. */
    for (;;) {
        const Loaded *best = 0;
        size_t offset;
        int i;

        for (i = 0; i < LOADED_SLOTS; i++) {
            const Loaded *entry = &loaded[i];

            if (entry->start && entry->start <= at && at < entry->start + entry->size && entry->serial < below &&
                (!best || entry->serial > best->serial))
                best = entry;
        }
        if (!best)
            return -1;
        below = best->serial;
        offset = (size_t)(at - best->start);
        if (files && length && !same_as_file(files, best->path, offset, at, length))
            continue;
        if (offset == 0)
            snprintf(out, size, "%s", best->path);
        else
            snprintf(out, size, "%s@%zu", best->path, offset);
        return 0;
    }
}

void zgs_loaded_note_copy(const void *from, const void *to) {
    char path[ZGS_LOADED_PATH_BYTES];
    size_t size = 0;
    int i;

    if (!from || !to || from == to)
        return;
    path[0] = 0;
    for (i = 0; i < LOADED_SLOTS; i++)
        if (loaded[i].start == from) {
            snprintf(path, sizeof(path), "%s", loaded[i].path);
            size = loaded[i].size;
        }
    if (path[0])
        zgs_loaded_note(to, size, path);
}

void zgs_loaded_clear(void) {
    memset(loaded, 0, sizeof(loaded));
}
