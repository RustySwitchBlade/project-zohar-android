/* Pictures of the battle interface and of the print module, see x1_battle_ui.h. */
#include "x1_battle_ui.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "x1_buttons.h"
#include "x1_files.h"
#include "x1_frame.h"
#include "x1_picture.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "engine/zgs_texture_set.h"

/* The twin's layout, as games/x1/convert/x1_texture_twin.h documents it. */
#define TWIN_MAGIC 0x3158545Au /* "ZTX1" */
#define TWIN_VERSION 1u
#define TWIN_HEADER_SIZE 32u
#define TWIN_RECORD_SIZE 48u
#define TWIN_FORMAT_RGBA 3u
#define TWIN_PATH_PREFIX "twin:"
#define TWIN_KEY_SIZE 16

/* Twins open at the same time: the window texture, menu textures, battle status sheets and
 * screen pictures, evicted by LRU when full. */
#define SET_SLOTS 64
#define SET_PATH_BYTES 64
/* Windows reported missing, so that each is logged once. */
#define MISSING_SLOTS 32

typedef struct UiImage {
    int width, height;
    unsigned int base_block, buffer_width, pixel_format, palette_block;
    int left, top; /* the image's place in the window */
    const unsigned char *rgba;
    ZrImage *image;
    ZrContext *context;
    /* The picture with the Xbox buttons (x1_battle_ui_buttons): made at its first use, in the
     * context buttons_context. buttons_checked caches whether any rule applies in buttons_mode;
     * buttons_none is set when the picture holds no button to paint. */
    ZrImage *buttons;
    ZrContext *buttons_context;
    int buttons_mode;
    int buttons_checked;
    int buttons_none;
} UiImage;

typedef struct UiSet {
    char path[SET_PATH_BYTES];
    const unsigned char *data;
    ZfsSystem *files;
    unsigned int count;
    UiImage *images;
    uint64_t last_used;
} UiSet;

typedef struct Missing {
    char path[SET_PATH_BYTES];
    unsigned int base_block, buffer_width, pixel_format, palette_block;
} Missing;

static UiSet sets[SET_SLOTS];
static uint64_t set_tick;
static Missing missing[MISSING_SLOTS];
static int missing_count;

/* 1-entry MRU cache for x1_battle_ui_buttons: avoids scanning all SET_SLOTS * count images on
 * consecutive sprites drawn from the same UI texture, plus a 1-entry negative cache for non-UI
 * images (invalidated whenever any UiImage is created or closed). */
static ZrImage *mru_drawn;
static UiSet *mru_set;
static UiImage *mru_image;
static unsigned int mru_index;
static ZrImage *mru_miss_drawn;

static int log_channel(void) {
    static int channel = -1;
    if (channel < 0)
        channel = zlog_channel("x1.battle_ui");
    return channel;
}

static unsigned int get_u16(const unsigned char *p) {
    return p[0] | (unsigned int)p[1] << 8;
}
static unsigned int get_u32(const unsigned char *p) {
    return p[0] | (unsigned int)p[1] << 8 | (unsigned int)p[2] << 16 | (unsigned int)p[3] << 24;
}

static void set_close(UiSet *set) {
    const ZGameRunArgs *session = x1_frame_session();
    unsigned int i;

    if (mru_set == set) {
        mru_drawn = 0;
        mru_set = 0;
        mru_image = 0;
        mru_index = 0;
    }
    mru_miss_drawn = 0;
    for (i = 0; i < set->count; i++) {
        if (set->images[i].image && session && set->images[i].context == session->render)
            zr_image_destroy(set->images[i].image);
        if (set->images[i].buttons && session && set->images[i].buttons_context == session->render)
            zr_image_destroy(set->images[i].buttons);
    }
    if (set->data)
        zfs_twin_release(set->files, set->data);
    free(set->images);
    memset(set, 0, sizeof(*set));
}

static int set_open(UiSet *set, const char *game_path) {
    ZfsSystem *files = x1_files_system();
    ZfsFile *file;
    char name[SET_PATH_BYTES + 8];
    unsigned char key[TWIN_KEY_SIZE];
    const void *data = 0;
    const unsigned char *bytes;
    size_t size = 0;
    unsigned int count, i;
    int result;

    if (!files)
        return -1;
    snprintf(name, sizeof(name), TWIN_PATH_PREFIX "%s", game_path);
    file = zfs_open(files, name);
    if (!file)
        return -1;
    result = zfs_size(file) == TWIN_KEY_SIZE ? zfs_read(file, 0, key, TWIN_KEY_SIZE) : Z_ERROR_FORMAT;
    zfs_close(file);
    if (result == Z_OK)
        result = zfs_twin_open(files, key, &data, &size);
    if (result != Z_OK)
        return -1;
    bytes = data;
    count = size >= TWIN_HEADER_SIZE ? get_u32(bytes + 28) : 0;
    if (size < TWIN_HEADER_SIZE || get_u32(bytes) != TWIN_MAGIC || get_u32(bytes + 4) != TWIN_VERSION ||
        get_u32(bytes + 24) != size || count > (size - TWIN_HEADER_SIZE) / TWIN_RECORD_SIZE) {
        zfs_twin_release(files, data);
        return -1;
    }
    set->images = calloc(count ? count : 1, sizeof(set->images[0]));
    if (!set->images) {
        zfs_twin_release(files, data);
        return -1;
    }
    for (i = 0; i < count; i++) {
        const unsigned char *record = bytes + TWIN_HEADER_SIZE + (size_t)i * TWIN_RECORD_SIZE;
        UiImage *image = &set->images[i];
        size_t offset = get_u32(record + 16);
        size_t pixel_bytes;

        image->width = (int)get_u16(record);
        image->height = (int)get_u16(record + 2);
        image->base_block = get_u32(record + 32);
        image->buffer_width = get_u16(record + 36);
        image->pixel_format = get_u16(record + 38);
        image->palette_block = get_u32(record + 44);
        image->left = (int)get_u16(record + 40);
        image->top = (int)get_u16(record + 42);
        pixel_bytes = (size_t)image->width * (size_t)image->height * 4;
        if (get_u32(record + 4) != TWIN_FORMAT_RGBA || pixel_bytes == 0 || offset > size ||
            size - offset < pixel_bytes) {
            free(set->images);
            set->images = 0;
            zfs_twin_release(files, data);
            return -1;
        }
        image->rgba = bytes + offset;
    }
    snprintf(set->path, sizeof(set->path), "%s", game_path);
    set->data = bytes;
    set->files = files;
    set->count = count;
    return 0;
}

static UiSet *set_find(const char *game_path) {
    int i, free_slot = -1, oldest_slot = -1;

    for (i = 0; i < SET_SLOTS; i++) {
        if (sets[i].data) {
            if (strcmp(sets[i].path, game_path) == 0) {
                sets[i].last_used = ++set_tick;
                return &sets[i];
            }
            if (oldest_slot < 0 || sets[i].last_used < sets[oldest_slot].last_used)
                oldest_slot = i;
        } else if (free_slot < 0) {
            free_slot = i;
        }
    }
    if (free_slot < 0) {
        /* Evict the least recently used set. */
        set_close(&sets[oldest_slot]);
        free_slot = oldest_slot;
    }
    if (set_open(&sets[free_slot], game_path) != 0) {
        zlog_write(log_channel(), ZLOG_ERROR, "the twin of '%s' cannot be read", game_path);
        return 0;
    }
    sets[free_slot].last_used = ++set_tick;
    return &sets[free_slot];
}

static void note_missing(const char *path, unsigned int base_block, unsigned int buffer_width,
                         unsigned int pixel_format, unsigned int palette_block) {
    int i;

    for (i = 0; i < missing_count; i++)
        if (missing[i].base_block == base_block && missing[i].buffer_width == buffer_width &&
            missing[i].pixel_format == pixel_format && missing[i].palette_block == palette_block &&
            strcmp(missing[i].path, path) == 0)
            return;
    if (missing_count < MISSING_SLOTS) {
        Missing *entry = &missing[missing_count++];
        snprintf(entry->path, sizeof(entry->path), "%s", path);
        entry->base_block = base_block;
        entry->buffer_width = buffer_width;
        entry->pixel_format = pixel_format;
        entry->palette_block = palette_block;
    }
    zlog_write(log_channel(), ZLOG_WARN,
               "not drawn: the twin of '%s' has no window at block 0x%X, buffer width %u, format 0x%02X, "
               "palette block 0x%X",
               path, base_block, buffer_width, pixel_format, palette_block);
}

/* The twin's name of image i of set, for zr_image_update_twin. */
static void twin_of(const UiSet *set, unsigned int i, char *window, size_t size, ZrTwinImage *twin) {
    const UiImage *image = &set->images[i];

    snprintf(window, size, "base 0x%X width %u format 0x%02X palette 0x%X", image->base_block, image->buffer_width,
             image->pixel_format, image->palette_block);
    twin->path = set->path;
    twin->index = (int)i;
    twin->window = window;
}

ZrImage *x1_battle_ui_texture(const void *buffer, unsigned int base_block, unsigned int buffer_width,
                              unsigned int pixel_format, unsigned int palette_block, int *width, int *height) {
    return x1_battle_ui_texture_at(buffer, base_block, buffer_width, pixel_format, palette_block, 0, 0, width, height);
}

ZrImage *x1_battle_ui_texture_at(const void *buffer, unsigned int base_block, unsigned int buffer_width,
                                 unsigned int pixel_format, unsigned int palette_block, int *left, int *top,
                                 int *width, int *height) {
    return x1_battle_ui_texture_of_path(buffer ? x1_picture_set_path(buffer) : 0, base_block, buffer_width,
                                        pixel_format, palette_block, left, top, width, height);
}

ZrImage *x1_battle_ui_texture_of_path(const char *path, unsigned int base_block, unsigned int buffer_width,
                                      unsigned int pixel_format, unsigned int palette_block, int *left, int *top,
                                      int *width, int *height) {
    const ZGameRunArgs *session = x1_frame_session();
    UiSet *set;
    unsigned int i;

    if (!path || !session || !session->render)
        return 0;
    set = set_find(path);
    if (!set)
        return 0;
    for (i = 0; i < set->count; i++) {
        UiImage *image = &set->images[i];
        if (image->base_block != base_block || image->buffer_width != buffer_width ||
            image->pixel_format != pixel_format || image->palette_block != palette_block)
            continue;
        if (image->image && image->context != session->render)
            image->image = 0;
        if (!image->image) {
            image->image = zr_image_create(session->render, image->width, image->height);
            if (!image->image)
                return 0;
            char window[96];
            ZrTwinImage twin;

            image->context = session->render;
            twin_of(set, i, window, sizeof(window), &twin);
            zr_image_update_twin(image->image, image->rgba, &twin);
            mru_miss_drawn = 0;
        }
        mru_drawn = image->image;
        mru_set = set;
        mru_image = image;
        mru_index = i;
        if (left)
            *left = image->left;
        if (top)
            *top = image->top;
        if (width)
            *width = image->width;
        if (height)
            *height = image->height;
        return image->image;
    }
    note_missing(path, base_block, buffer_width, pixel_format, palette_block);
    return 0;
}

static ZrImage *buttons_for_ui_image(const ZGameRunArgs *session, UiSet *set, UiImage *image, unsigned int index,
                                     ZrImage *drawn, int mode, int u0, int v0, int u1, int v1) {
    unsigned char *rgba;
    size_t bytes;
    char window[96];
    char path[SET_PATH_BYTES + 16];
    ZrTwinImage twin;

    if (image->buttons_mode != mode) {
        if (image->buttons && image->buttons_context == session->render)
            zr_image_destroy(image->buttons);
        image->buttons = 0;
        image->buttons_context = 0;
        image->buttons_checked = 0;
        image->buttons_none = 0;
        image->buttons_mode = mode;
    }
    if (!image->buttons_checked) {
        image->buttons_checked = 1;
        if (!x1_buttons_picture_has_rules(set->path, image->base_block, image->palette_block))
            image->buttons_none = 1;
    }
    if (image->buttons_none ||
        !x1_buttons_picture_part(set->path, image->base_block, image->palette_block, u0, v0, u1, v1))
        return drawn;
    if (image->buttons && image->buttons_context != session->render)
        image->buttons = 0;
    if (image->buttons)
        return image->buttons;
    bytes = (size_t)image->width * (size_t)image->height * 4;
    rgba = malloc(bytes);
    if (!rgba)
        return drawn;
    memcpy(rgba, image->rgba, bytes);
    if (x1_buttons_paint(set->path, image->base_block, image->palette_block, image->left, image->top, image->width,
                         image->height, rgba) == 0) {
        image->buttons_none = 1;
        free(rgba);
        return drawn;
    }
    image->buttons = zr_image_create(session->render, image->width, image->height);
    if (image->buttons) {
        /* A twin of its own per button mode so a mod of the console's picture leaves the
         * rewritten variant as it is painted. */
        static const char *const kSuffixes[4] = {"", "#xbox", "#swap", "#xbox-swap"};
        image->buttons_context = session->render;
        twin_of(set, index, window, sizeof(window), &twin);
        snprintf(path, sizeof(path), "%s%s", set->path, kSuffixes[mode & 3]);
        twin.path = path;
        zr_image_update_twin(image->buttons, rgba, &twin);
    }
    free(rgba);
    return image->buttons ? image->buttons : drawn;
}

ZrImage *x1_battle_ui_buttons(ZrImage *drawn, int u0, int v0, int u1, int v1) {
    const ZGameRunArgs *session = x1_frame_session();
    const int mode = x1_buttons_xbox();
    int s;

    if (!drawn || !session || !session->render || !mode)
        return drawn;
    if (drawn == mru_drawn && mru_set && mru_set->data && mru_image && mru_image->image == drawn)
        return buttons_for_ui_image(session, mru_set, mru_image, mru_index, drawn, mode, u0, v0, u1, v1);
    if (drawn == mru_miss_drawn)
        return drawn;
    for (s = 0; s < SET_SLOTS; s++) {
        UiSet *set = &sets[s];
        unsigned int i;

        for (i = 0; set->data && i < set->count; i++) {
            UiImage *image = &set->images[i];

            if (image->image != drawn)
                continue;
            mru_drawn = drawn;
            mru_set = set;
            mru_image = image;
            mru_index = i;
            return buttons_for_ui_image(session, set, image, i, drawn, mode, u0, v0, u1, v1);
        }
    }
    mru_miss_drawn = drawn;
    return drawn;
}

/* The painted copies of the pictures of engine texture sets (x1_texture_set_buttons), by the
 * image the set gave. none: the picture has nothing to paint. */
#define ENGINE_COPIES 8

typedef struct EngineCopy {
    const ZgsTextureSet *set;
    const ZrImage *drawn;
    ZrContext *context;
    char path[SET_PATH_BYTES];
    unsigned int base_block, buffer_width, pixel_format, palette_block;
    ZrImage *buttons;
    int mode;
    int none;
} EngineCopy;

static EngineCopy engine_copies[ENGINE_COPIES];
static int engine_copy_next;

static void engine_copy_clear(EngineCopy *copy) {
    const ZGameRunArgs *session = x1_frame_session();

    if (copy->buttons && session && copy->context == session->render)
        zr_image_destroy(copy->buttons);
    memset(copy, 0, sizeof(*copy));
}

ZrImage *x1_texture_set_buttons(ZgsTextureSet *set, ZrImage *drawn, unsigned int base_block, unsigned int buffer_width,
                                unsigned int pixel_format, unsigned int palette_block, int u0, int v0, int u1, int v1) {
    const ZGameRunArgs *session = x1_frame_session();
    const char *path = set ? zgs_texture_set_path(set) : 0;
    const int mode = x1_buttons_xbox();
    EngineCopy *copy = 0;
    unsigned char *rgba;
    int i, index = 0, width = 0, height = 0;

    if (!drawn || !path || !session || !session->render || !mode ||
        !x1_buttons_picture_part(path, base_block, palette_block, u0, v0, u1, v1))
        return drawn;
    for (i = 0; i < ENGINE_COPIES; i++) {
        if (engine_copies[i].set == set && engine_copies[i].context == session->render &&
            strcmp(engine_copies[i].path, path) != 0) {
            /* The set pointer was reused after its previous owner closed: drop stale entries. */
            engine_copy_clear(&engine_copies[i]);
            if (!copy)
                copy = &engine_copies[i];
            continue;
        }
        if (engine_copies[i].set == set && engine_copies[i].drawn == drawn &&
            engine_copies[i].context == session->render && engine_copies[i].base_block == base_block &&
            engine_copies[i].buffer_width == buffer_width && engine_copies[i].pixel_format == pixel_format &&
            engine_copies[i].palette_block == palette_block && engine_copies[i].mode == mode &&
            strcmp(engine_copies[i].path, path) == 0)
            return engine_copies[i].none || !engine_copies[i].buttons ? drawn : engine_copies[i].buttons;
    }
    if (!copy) {
        copy = &engine_copies[engine_copy_next];
        engine_copy_next = (engine_copy_next + 1) % ENGINE_COPIES;
        engine_copy_clear(copy);
    }
    copy->set = set;
    copy->drawn = drawn;
    copy->context = session->render;
    snprintf(copy->path, sizeof(copy->path), "%s", path);
    copy->base_block = base_block;
    copy->buffer_width = buffer_width;
    copy->pixel_format = pixel_format;
    copy->palette_block = palette_block;
    copy->mode = mode;
    rgba = zgs_texture_set_pixels(set, base_block, buffer_width, pixel_format, 1, palette_block, &index, &width,
                                  &height);
    /* The pictures painted this way lie at the start of their window. */
    if (!rgba || x1_buttons_paint(path, base_block, palette_block, 0, 0, width, height, rgba) == 0) {
        copy->none = 1;
        free(rgba);
        return drawn;
    }
    copy->buttons = zr_image_create(session->render, width, height);
    if (copy->buttons) {
        static const char *const kSuffixes[4] = {"", "#xbox", "#swap", "#xbox-swap"};
        char window[96];
        char twin_path[SET_PATH_BYTES + 16];
        ZrTwinImage twin;

        snprintf(window, sizeof(window), "base 0x%X width %u format 0x%02X palette 0x%X", base_block, buffer_width,
                 pixel_format, palette_block);
        snprintf(twin_path, sizeof(twin_path), "%s%s", path, kSuffixes[mode & 3]);
        twin.path = twin_path;
        twin.index = index;
        twin.window = window;
        zr_image_update_twin(copy->buttons, rgba, &twin);
    }
    free(rgba);
    return copy->buttons ? copy->buttons : drawn;
}

void x1_texture_set_buttons_release(const ZgsTextureSet *set) {
    int i;

    if (!set)
        return;
    for (i = 0; i < ENGINE_COPIES; i++)
        if (engine_copies[i].set == set)
            engine_copy_clear(&engine_copies[i]);
}

void x1_battle_ui_release(void) {
    int i;

    for (i = 0; i < SET_SLOTS; i++)
        if (sets[i].data)
            set_close(&sets[i]);
    for (i = 0; i < ENGINE_COPIES; i++)
        engine_copy_clear(&engine_copies[i]);
    engine_copy_next = 0;
    missing_count = 0;
    set_tick = 0;
    mru_drawn = 0;
    mru_set = 0;
    mru_image = 0;
    mru_index = 0;
    mru_miss_drawn = 0;
}
