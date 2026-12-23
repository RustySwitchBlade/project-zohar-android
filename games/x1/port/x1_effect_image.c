/* The images of effect files on the render services, see x1_effect_image.h. */
#include "x1_effect_image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "x1_frame.h"
#include "engine/zgs_loaded.h"
#include "zohar/zfs.h"
#include "zohar/zr_scene.h"

/* The chunk header of an effect file and the twin layout, as the converter documents them
 * in x1_texture_twin.h. */
#define CHUNK_HEADER_BYTES 0x40
#define TWIN_MAGIC 0x3158545Au /* "ZTX1" */
#define TWIN_VERSION 1u
#define TWIN_HEADER_BYTES 32
#define TWIN_RECORD_BYTES 48

#define EFFECT_FIND_CACHE_SIZE 32
#define EFFECT_FIND_CACHE_MASK (EFFECT_FIND_CACHE_SIZE - 1)

typedef struct Picture {
    unsigned int image_block;
    unsigned int palette_block;
    unsigned short width, height;
} Picture;

typedef struct PictureCacheSlot {
    unsigned int image_block;
    unsigned int palette_block;
    int index; /* -1 = empty */
} PictureCacheSlot;

struct X1EffectImages {
    ZrContext *context;
    ZrTextureSet *set;
    int count;
    PictureCacheSlot cache[EFFECT_FIND_CACHE_SIZE];
    Picture pictures[];
};

static int open_sets;

static unsigned int get16(const unsigned char *p) {
    return (unsigned int)p[0] | (unsigned int)p[1] << 8;
}

static unsigned int get32(const unsigned char *p) {
    return get16(p) | get16(p + 2) << 16;
}

/* The bytes of the file that the chunk walk reads headers from: the file header and kind 2
 * are stepped over by their 64 bytes, the kinds the game knows by their size, and the walk
 * ends behind the header of the end chunk or of a chunk it cannot step over. */
static size_t file_extent(const unsigned char *file) {
    size_t at = 0;

    for (;;) {
        unsigned int size = get32(file + at);
        unsigned int kind = get16(file + at + 8);

        if (kind == 1 || kind == 2) {
            at += CHUNK_HEADER_BYTES;
            continue;
        }
        if (kind != 3 && kind != 4 && kind != 5 && kind != 6 && kind != 7 && kind != 9 && kind != 10)
            break;
        if (size < CHUNK_HEADER_BYTES)
            break;
        at += size;
    }
    return at + CHUNK_HEADER_BYTES;
}

uint64_t x1_effect_file_key(const void *file) {
    const unsigned char *bytes = file;
    size_t extent = file_extent(bytes);
    uint64_t hash = 0xCBF29CE484222325ull;
    size_t i;

    for (i = 0; i < extent; i++)
        hash = (hash ^ bytes[i]) * 0x100000001B3ull;
    return hash;
}

X1EffectImages *x1_effect_images_open_keyed(const void *file, uint64_t file_key) {
    const ZGameRunArgs *session = x1_frame_session();
    X1EffectImages *images = 0;
    char name[48];
    uint8_t key[16];
    ZfsFile *entry;
    const void *twin = 0;
    size_t twin_size = 0;
    int ok;

    if (!file || !session || !session->render || !session->files)
        return 0;
    snprintf(name, sizeof(name), "twin:effect:%016llx", (unsigned long long)file_key);
    entry = zfs_open(session->files, name);
    if (!entry)
        return 0;
    ok = zfs_size(entry) == sizeof(key) && zfs_read(entry, 0, key, sizeof(key)) == 0;
    zfs_close(entry);
    if (!ok || zfs_twin_open(session->files, key, &twin, &twin_size) != 0)
        return 0;

    /* The window of every picture, from the twin's image records. */
    {
        const unsigned char *bytes = twin;
        unsigned int count = 0;

        ok = twin_size >= TWIN_HEADER_BYTES && get32(bytes) == TWIN_MAGIC && get32(bytes + 4) == TWIN_VERSION;
        if (ok) {
            count = get32(bytes + 28);
            ok = count <= (twin_size - TWIN_HEADER_BYTES) / TWIN_RECORD_BYTES;
        }
        if (ok)
            images = calloc(1, sizeof(*images) + (size_t)count * sizeof(Picture));
        if (images) {
            unsigned int i;

            images->count = (int)count;
            for (i = 0; i < EFFECT_FIND_CACHE_SIZE; i++)
                images->cache[i].index = -1;
            for (i = 0; i < count; i++) {
                const unsigned char *record = bytes + TWIN_HEADER_BYTES + (size_t)i * TWIN_RECORD_BYTES;

                images->pictures[i].width = (unsigned short)get16(record);
                images->pictures[i].height = (unsigned short)get16(record + 2);
                images->pictures[i].image_block = get32(record + 32);
                images->pictures[i].palette_block = get32(record + 44);
            }
        }
    }
    zfs_twin_release(session->files, twin);
    if (!images)
        return 0;

    images->context = session->render;
    images->set = zr_texture_set_open(session->render, session->files, key);
    /* The images are replaced by the game path of the file the game read the bytes from. */
    if (images->set && zr_context_images_named(session->render)) {
        char path[ZGS_LOADED_PATH_BYTES];

        if (zgs_loaded_path(session->files, file, CHUNK_HEADER_BYTES, path, sizeof(path)) == 0)
            zr_texture_set_set_path(images->set, path);
    }
    if (!images->set || zr_texture_set_image_count(images->set) != (uint32_t)images->count) {
        if (images->set)
            zr_texture_set_close(images->set);
        free(images);
        return 0;
    }
    open_sets++;
    return images;
}

X1EffectImages *x1_effect_images_open(const void *file) {
    if (!file)
        return 0;
    return x1_effect_images_open_keyed(file, x1_effect_file_key(file));
}

void x1_effect_images_close(X1EffectImages *images) {
    const ZGameRunArgs *session = x1_frame_session();

    if (!images)
        return;
    /* A set of a session that ended went with the session's render services. */
    if (session && session->render == images->context)
        zr_texture_set_close(images->set);
    free(images);
    open_sets--;
}

ZrImage *x1_effect_images_find(X1EffectImages *images, unsigned int image_block, unsigned int palette_block,
                               int *width, int *height) {
    unsigned int slot;
    int i;

    if (!images)
        return 0;
    slot = ((image_block * 2654435761u) ^ (palette_block * 40503u)) & EFFECT_FIND_CACHE_MASK;
    i = images->cache[slot].index;
    if (i >= 0 && images->cache[slot].image_block == image_block &&
        images->cache[slot].palette_block == palette_block) {
        const Picture *picture = &images->pictures[i];

        if (width)
            *width = picture->width;
        if (height)
            *height = picture->height;
        return zr_texture_set_image(images->set, (uint32_t)i);
    }
    for (i = 0; i < images->count; i++) {
        const Picture *picture = &images->pictures[i];

        if (picture->image_block == image_block && picture->palette_block == palette_block) {
            images->cache[slot].image_block = image_block;
            images->cache[slot].palette_block = palette_block;
            images->cache[slot].index = i;
            if (width)
                *width = picture->width;
            if (height)
                *height = picture->height;
            return zr_texture_set_image(images->set, (uint32_t)i);
        }
    }
    return 0;
}

int x1_effect_images_count(const X1EffectImages *images) {
    return images ? images->count : 0;
}

int x1_effect_images_info(const X1EffectImages *images, int index, unsigned int *image_block,
                          unsigned int *palette_block, int *width, int *height) {
    if (!images || index < 0 || index >= images->count)
        return -1;
    if (image_block)
        *image_block = images->pictures[index].image_block;
    if (palette_block)
        *palette_block = images->pictures[index].palette_block;
    if (width)
        *width = images->pictures[index].width;
    if (height)
        *height = images->pictures[index].height;
    return 0;
}

int x1_effect_images_open_count(void) {
    return open_sets;
}
