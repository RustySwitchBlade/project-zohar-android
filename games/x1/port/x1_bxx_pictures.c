/* The pictures of the picture archives of the shooting game, see x1_bxx_pictures.h. */
#include "x1_bxx_pictures.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "x1_buttons.h"
#include "x1_files.h"
#include "x1_frame.h"
#include "engine/zgs_loaded.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zr_scene.h"

/* The twin's layout, as games/x1/convert/x1_texture_twin.h documents it. */
#define TWIN_MAGIC 0x3158545Au /* "ZTX1" */
#define TWIN_VERSION 1u
#define TWIN_HEADER_BYTES 32
#define TWIN_RECORD_BYTES 48
#define TWIN_KEY_BYTES 16

/* The texture set file: "XTX" and a zero, then the size of the file. */
#define SET_HEADER_BYTES 16
#define SET_SIZE_LIMIT (16u * 1024u * 1024u)

/* Sets that are open at the same time: the archives of one screen of the game and the
 * ones of the next, with room for the effect and the interface pictures of a battle. */
#define SET_SLOTS 40
#define MISSING_SLOTS 64

typedef struct Window {
    unsigned int pixel_format, buffer_width, x, y, width, height, palette_block;
} Window;

typedef struct BxxSet {
    uint64_t hash;
    ZrContext *context;
    ZrTextureSet *set;
    unsigned int count;
    Window *windows;
    uint64_t last_used;
    /* For the Xbox buttons (x1_buttons.h): the twin's key, the game path of the pictures (asked
     * once, path_asked) and per window the copy with the buttons painted, or that it has none. */
    unsigned char key[TWIN_KEY_BYTES];
    char path[ZGS_LOADED_PATH_BYTES];
    int path_asked;
    int buttons_mode;
    ZrImage **buttons;
    unsigned char *buttons_none;
} BxxSet;

/* Persistent pointer-keyed hash cache (64 slots, 32 buckets x 2 ways) validated by address,
 * header size, and head/mid/tail content samples so repeated draws across frames avoid
 * re-hashing megabytes of XTX data while still catching in-place buffer reuse. */
#define HASH_CACHE_BUCKETS 32
#define HASH_CACHE_WAYS 2

typedef struct HashCacheEntry {
    const void *xtx;
    unsigned int size;
    uint64_t head1;
    uint64_t mid;
    uint64_t tail;
    uint64_t hash;
    uint64_t last_used;
} HashCacheEntry;

static BxxSet sets[SET_SLOTS];
static uint64_t set_tick;
static HashCacheEntry hash_cache[HASH_CACHE_BUCKETS][HASH_CACHE_WAYS];
static uint64_t hash_cache_tick;
static uint64_t missing[MISSING_SLOTS];
static int missing_count;

static int log_channel(void) {
    static int channel = -1;
    if (channel < 0)
        channel = zlog_channel("x1.bxx");
    return channel;
}

static unsigned int get16(const unsigned char *p) {
    return (unsigned int)p[0] | (unsigned int)p[1] << 8;
}

static unsigned int get32(const unsigned char *p) {
    return get16(p) | get16(p + 2) << 16;
}

uint64_t x1_bxx_set_hash(const void *xtx) {
    const unsigned char *bytes = xtx;
    uint64_t hash = 0xCBF29CE484222325ull;
    unsigned int size;
    unsigned int i;

    if (!bytes || bytes[0] != 'X' || bytes[1] != 'T' || bytes[2] != 'X' || bytes[3] != 0)
        return 0;
    size = get32(bytes + 4);
    if (size < SET_HEADER_BYTES || size > SET_SIZE_LIMIT)
        return 0;
    hash = (hash ^ size) * 0x100000001B3ull;
    for (i = 0; i + 8 <= size; i += 8) {
        uint64_t word = (uint64_t)get32(bytes + i) | (uint64_t)get32(bytes + i + 4) << 32;

        hash = (hash ^ word) * 0x100000001B3ull;
        hash = (hash << 29) | (hash >> 35);
    }
    for (; i < size; i++)
        hash = (hash ^ bytes[i]) * 0x100000001B3ull;
    return hash;
}

static uint64_t get64(const unsigned char *p) {
    return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32;
}

static uint64_t memo_hash(const void *xtx) {
    const unsigned char *bytes = xtx;
    unsigned int size;
    unsigned int bucket;
    uint64_t head1, mid, tail, hash;
    int way, victim = 0;

    if (!bytes || bytes[0] != 'X' || bytes[1] != 'T' || bytes[2] != 'X' || bytes[3] != 0)
        return 0;
    size = get32(bytes + 4);
    if (size < SET_HEADER_BYTES || size > SET_SIZE_LIMIT)
        return 0;
    head1 = get64(bytes + 8);
    mid = get64(bytes + ((size / 2u) & ~7u));
    tail = get64(bytes + (size - 8u));
    bucket = (unsigned int)((((uintptr_t)xtx >> 4) * (uintptr_t)0x9E3779B97F4A7C15ull) >> 20) &
             (HASH_CACHE_BUCKETS - 1);

    for (way = 0; way < HASH_CACHE_WAYS; way++) {
        HashCacheEntry *e = &hash_cache[bucket][way];

        if (e->xtx == xtx && e->size == size && e->head1 == head1 && e->mid == mid && e->tail == tail) {
            e->last_used = ++hash_cache_tick;
            return e->hash;
        }
    }
    if (hash_cache[bucket][0].xtx == 0)
        victim = 0;
    else if (hash_cache[bucket][1].xtx == 0)
        victim = 1;
    else
        victim = hash_cache[bucket][0].last_used <= hash_cache[bucket][1].last_used ? 0 : 1;

    hash = x1_bxx_set_hash(xtx);
    hash_cache[bucket][victim].xtx = xtx;
    hash_cache[bucket][victim].size = size;
    hash_cache[bucket][victim].head1 = head1;
    hash_cache[bucket][victim].mid = mid;
    hash_cache[bucket][victim].tail = tail;
    hash_cache[bucket][victim].hash = hash;
    hash_cache[bucket][victim].last_used = ++hash_cache_tick;
    return hash;
}

static void set_close(BxxSet *set) {
    const ZGameRunArgs *session = x1_frame_session();
    unsigned int i;

    /* A set of a context that went away went with it. */
    if (set->set && session && set->context == session->render) {
        zr_texture_set_close(set->set);
        for (i = 0; set->buttons && i < set->count; i++)
            if (set->buttons[i])
                zr_image_destroy(set->buttons[i]);
    }
    free(set->buttons);
    free(set->buttons_none);
    free(set->windows);
    memset(set, 0, sizeof(*set));
}

static int set_open(BxxSet *set, uint64_t hash, const void *xtx) {
    const ZGameRunArgs *session = x1_frame_session();
    char name[40];
    unsigned char key[TWIN_KEY_BYTES];
    ZfsFile *entry;
    const void *twin = 0;
    const unsigned char *bytes;
    size_t twin_size = 0;
    unsigned int count, i;
    int ok;

    if (!session || !session->render || !session->files)
        return -1;
    snprintf(name, sizeof(name), "twin:bxx:%016llx", (unsigned long long)hash);
    entry = zfs_open(session->files, name);
    if (!entry)
        return -1;
    ok = zfs_size(entry) == TWIN_KEY_BYTES && zfs_read(entry, 0, key, TWIN_KEY_BYTES) == 0;
    zfs_close(entry);
    if (!ok || zfs_twin_open(session->files, key, &twin, &twin_size) != 0)
        return -1;
    bytes = twin;
    ok = twin_size >= TWIN_HEADER_BYTES && get32(bytes) == TWIN_MAGIC && get32(bytes + 4) == TWIN_VERSION;
    count = ok ? get32(bytes + 28) : 0;
    ok = ok && count <= (twin_size - TWIN_HEADER_BYTES) / TWIN_RECORD_BYTES;
    if (ok) {
        set->windows = calloc(count ? count : 1, sizeof(Window));
        ok = set->windows != 0;
    }
    if (ok) {
        for (i = 0; i < count; i++) {
            const unsigned char *record = bytes + TWIN_HEADER_BYTES + (size_t)i * TWIN_RECORD_BYTES;
            Window *window = &set->windows[i];

            window->width = get16(record);
            window->height = get16(record + 2);
            window->buffer_width = get16(record + 36);
            window->pixel_format = get16(record + 38);
            window->x = get16(record + 40);
            window->y = get16(record + 42);
            window->palette_block = get32(record + 44);
        }
    }
    zfs_twin_release(session->files, twin);
    if (!ok) {
        free(set->windows);
        set->windows = 0;
        return -1;
    }
    set->set = zr_texture_set_open(session->render, session->files, key);
    if (!set->set || zr_texture_set_image_count(set->set) != count) {
        if (set->set)
            zr_texture_set_close(set->set);
        free(set->windows);
        memset(set, 0, sizeof(*set));
        return -1;
    }
    /* The images are replaced by the game path of the file the game read the pictures from. */
    if (zr_context_images_named(session->render)) {
        char path[ZGS_LOADED_PATH_BYTES];

        if (zgs_loaded_path(session->files, xtx, get32((const unsigned char *)xtx + 4), path, sizeof(path)) == 0)
            zr_texture_set_set_path(set->set, path);
    }
    set->context = session->render;
    set->count = count;
    set->hash = hash;
    memcpy(set->key, key, TWIN_KEY_BYTES);
    return 0;
}

/* PORT: the picture of window i with the buttons of the Xbox set painted in (x1_buttons_paint),
 * made at its first use, or drawn when it has no button. The copy is the twin "<path>#xbox" with
 * the window's index, which a mod replaces apart from the picture. */
static ZrImage *buttons_image(BxxSet *set, unsigned int i, const void *xtx, ZrImage *drawn) {
    const ZGameRunArgs *session = x1_frame_session();
    const int mode = x1_buttons_xbox();
    const Window *window = &set->windows[i];
    const void *twin = 0;
    const unsigned char *record;
    unsigned char *rgba;
    size_t twin_size = 0, offset, bytes;
    int painted;

    if (!session || session->render != set->context || !mode)
        return drawn;
    if (set->buttons && set->buttons_mode != mode) {
        unsigned int k;
        for (k = 0; k < set->count; k++) {
            if (set->buttons[k]) {
                zr_image_destroy(set->buttons[k]);
                set->buttons[k] = 0;
            }
            set->buttons_none[k] = 0;
        }
        set->buttons_mode = mode;
    }
    if (!set->buttons) {
        set->buttons = calloc(set->count ? set->count : 1, sizeof(set->buttons[0]));
        set->buttons_none = calloc(set->count ? set->count : 1, 1);
        if (!set->buttons || !set->buttons_none) {
            free(set->buttons);
            free(set->buttons_none);
            set->buttons = 0;
            set->buttons_none = 0;
            return drawn;
        }
        set->buttons_mode = mode;
    }
    if (set->buttons[i])
        return set->buttons[i];
    if (set->buttons_none[i])
        return drawn;
    set->buttons_none[i] = 1;
    if (!set->path_asked) {
        set->path_asked = 1;
        if (zgs_loaded_path(session->files, xtx, get32((const unsigned char *)xtx + 4), set->path, sizeof(set->path)) !=
            0)
            set->path[0] = 0;
    }
    if (!set->path[0] || !x1_buttons_picture_part(set->path, 0, window->palette_block, (int)window->x, (int)window->y,
                                                  (int)(window->x + window->width), (int)(window->y + window->height)))
        return drawn;
    if (zfs_twin_open(session->files, set->key, &twin, &twin_size) != 0)
        return drawn;
    record = (const unsigned char *)twin + TWIN_HEADER_BYTES + (size_t)i * TWIN_RECORD_BYTES;
    offset = get32(record + 16);
    bytes = (size_t)window->width * window->height * 4;
    rgba = twin_size >= TWIN_HEADER_BYTES + (size_t)(i + 1) * TWIN_RECORD_BYTES && offset <= twin_size &&
                   twin_size - offset >= bytes
               ? malloc(bytes)
               : 0;
    if (rgba)
        memcpy(rgba, (const unsigned char *)twin + offset, bytes);
    zfs_twin_release(session->files, twin);
    if (!rgba)
        return drawn;
    painted = x1_buttons_paint(set->path, 0, window->palette_block, (int)window->x, (int)window->y, (int)window->width,
                               (int)window->height, rgba);
    if (painted > 0)
        set->buttons[i] = zr_image_create(session->render, (int)window->width, (int)window->height);
    if (set->buttons[i]) {
        static const char *const kSuffixes[4] = {"", "#xbox", "#swap", "#xbox-swap"};
        char name[ZGS_LOADED_PATH_BYTES + 16];
        char description[96];
        ZrTwinImage image;

        snprintf(name, sizeof(name), "%s%s", set->path, kSuffixes[mode & 3]);
        snprintf(description, sizeof(description), "width %u format 0x%02X x %u y %u palette 0x%X",
                 window->buffer_width, window->pixel_format, window->x, window->y, window->palette_block);
        image.path = name;
        image.index = (int)i;
        image.window = description;
        zr_image_update_twin(set->buttons[i], rgba, &image);
        set->buttons_none[i] = 0;
    }
    free(rgba);
    return set->buttons[i] ? set->buttons[i] : drawn;
}

static BxxSet *set_find(uint64_t hash, const void *xtx) {
    const ZGameRunArgs *session = x1_frame_session();
    int i, free_slot = -1, oldest_slot = -1;

    for (i = 0; i < SET_SLOTS; i++) {
        if (sets[i].set && sets[i].hash == hash) {
            if (session && sets[i].context == session->render) {
                sets[i].last_used = ++set_tick;
                return &sets[i];
            }
            set_close(&sets[i]);
        }
        if (!sets[i].set) {
            if (free_slot < 0)
                free_slot = i;
        } else if (oldest_slot < 0 || sets[i].last_used < sets[oldest_slot].last_used) {
            oldest_slot = i;
        }
    }
    if (free_slot < 0) {
        /* Evict the least recently used set. */
        set_close(&sets[oldest_slot]);
        free_slot = oldest_slot;
    }
    if (set_open(&sets[free_slot], hash, xtx) != 0)
        return 0;
    sets[free_slot].last_used = ++set_tick;
    return &sets[free_slot];
}

static void note_missing(uint64_t hash, const char *what) {
    int i;

    for (i = 0; i < missing_count; i++)
        if (missing[i] == hash)
            return;
    if (missing_count < MISSING_SLOTS)
        missing[missing_count++] = hash;
    zlog_write(log_channel(), ZLOG_WARN, "not drawn: the render pack has no twin %s for the picture set %016llx", what,
               (unsigned long long)hash);
}

ZrImage *x1_bxx_picture_image(const void *xtx, unsigned int pixel_format, unsigned int buffer_width, unsigned int x,
                              unsigned int y, unsigned int width, unsigned int height, unsigned int palette_block) {
    uint64_t hash = memo_hash(xtx);
    BxxSet *set;
    unsigned int i;

    if (hash == 0)
        return 0;
    set = set_find(hash, xtx);
    if (!set) {
        note_missing(hash, "entry");
        return 0;
    }
    for (i = 0; i < set->count; i++) {
        const Window *window = &set->windows[i];

        if (window->pixel_format == pixel_format && window->buffer_width == buffer_width && window->x == x &&
            window->y == y && window->width == width && window->height == height &&
            window->palette_block == palette_block) {
            ZrImage *image = zr_texture_set_image(set->set, i);

            /* PORT: with the Xbox set, a picture that shows buttons comes from a painted copy. */
            return image && x1_buttons_xbox() ? buttons_image(set, i, xtx, image) : image;
        }
    }
    note_missing(hash, "window");
    return 0;
}

void x1_bxx_pictures_release(void) {
    int i;

    for (i = 0; i < SET_SLOTS; i++)
        if (sets[i].set)
            set_close(&sets[i]);
    missing_count = 0;
    set_tick = 0;
    hash_cache_tick = 0;
    memset(hash_cache, 0, sizeof(hash_cache));
}

int x1_bxx_pictures_open_count(void) {
    int i, count = 0;

    for (i = 0; i < SET_SLOTS; i++)
        if (sets[i].set)
            count++;
    return count;
}
