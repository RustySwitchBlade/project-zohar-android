/* The glyph sheets of the loaded font, see x1_font.h. */
#include "x1_font.h"

#include "x1_files.h"
#include "x1_frame.h"
#include "zohar/zlog.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The twin's layout, as engine/include/engine/zgc_font_twin.h documents it. */
#define TWIN_MAGIC 0x314E465Au /* "ZFN1" */
#define TWIN_VERSION 1u
#define TWIN_HEADER_SIZE 64u
#define TWIN_MAX_SHEETS 4
#define TWIN_PATH_PREFIX "twin:"
#define TWIN_KEY_SIZE 16

/* Keep both game fonts (font0 field/battle and font1 menu/shop/U.M.N.) resident so
 * switching between them is an instant slot switch with zero GPU destroy/re-upload. */
#define FONT_SLOTS 2

typedef struct FontTwinSlot {
    const unsigned char *data; /* from zfs_twin_open, null without a twin */
    size_t size;
    ZfsSystem *files; /* where data must be released */
    char path[64];    /* the font's game path, for the dump of the images */
    int sheet_count, sheet_width, sheet_height;
    const unsigned char *sheets;
    /* The images belong to one render context. uploaded says whether an image holds the
     * slot's sheet. */
    ZrContext *context;
    ZrImage *images[TWIN_MAX_SHEETS];
    int image_width, image_height;
    unsigned char uploaded[TWIN_MAX_SHEETS];
    uint64_t last_used;
} FontTwinSlot;

static FontTwinSlot slots[FONT_SLOTS];
static int active_slot = -1;
static uint64_t slot_tick;

static int log_channel(void) {
    static int channel = -1;
    if (channel < 0)
        channel = zlog_channel("x1.font");
    return channel;
}

static unsigned int get_u16(const unsigned char *p) {
    return p[0] | (unsigned int)p[1] << 8;
}
static unsigned int get_u32(const unsigned char *p) {
    return p[0] | (unsigned int)p[1] << 8 | (unsigned int)p[2] << 16 | (unsigned int)p[3] << 24;
}

static FontTwinSlot *current_slot(void) {
    if (active_slot < 0 || active_slot >= FONT_SLOTS || !slots[active_slot].data)
        return 0;
    return &slots[active_slot];
}

static void destroy_slot_images(FontTwinSlot *slot) {
    const ZGameRunArgs *session = x1_frame_session();
    int same_context = session != 0 && session->render != 0 && slot->context == session->render;
    int i;

    for (i = 0; i < TWIN_MAX_SHEETS; i++) {
        if (slot->images[i] && same_context)
            zr_image_destroy(slot->images[i]);
        slot->images[i] = 0;
    }
    slot->context = 0;
    slot->image_width = 0;
    slot->image_height = 0;
    memset(slot->uploaded, 0, sizeof(slot->uploaded));
}

static void drop_slot(FontTwinSlot *slot) {
    destroy_slot_images(slot);
    if (slot->data)
        zfs_twin_release(slot->files, slot->data);
    memset(slot, 0, sizeof(*slot));
}

void x1_font_twin_drop(void) {
    int i;

    for (i = 0; i < FONT_SLOTS; i++)
        drop_slot(&slots[i]);
    active_slot = -1;
    slot_tick = 0;
}

int x1_font_twin_select(const char *game_path) {
    ZfsSystem *files = x1_files_system();
    ZfsFile *file;
    char name[160];
    unsigned char key[TWIN_KEY_SIZE];
    const void *data = 0;
    size_t size = 0;
    const unsigned char *bytes;
    unsigned int sheet_offset, sheet_bytes;
    int sheet_count, sheet_width, sheet_height;
    int result, i, target = -1, oldest = -1;

    if (!files || !game_path) {
        active_slot = -1;
        return Z_ERROR_NOT_FOUND;
    }
    /* Drop any cached slot belonging to a previous file system, and check for a hit. */
    for (i = 0; i < FONT_SLOTS; i++) {
        if (slots[i].data && slots[i].files != files) {
            drop_slot(&slots[i]);
            if (active_slot == i)
                active_slot = -1;
        }
        if (slots[i].data && strcmp(slots[i].path, game_path) == 0) {
            active_slot = i;
            slots[i].last_used = ++slot_tick;
            return Z_OK;
        }
        if (!slots[i].data && target < 0)
            target = i;
        else if (slots[i].data && (oldest < 0 || slots[i].last_used < slots[oldest].last_used))
            oldest = i;
    }

    snprintf(name, sizeof(name), TWIN_PATH_PREFIX "%s", game_path);
    file = zfs_open(files, name);
    if (!file) {
        zlog_write(log_channel(), ZLOG_ERROR, "no entry '%s': the render pack is missing or older than the game", name);
        active_slot = -1;
        return Z_ERROR_NOT_FOUND;
    }
    result = zfs_size(file) == TWIN_KEY_SIZE ? zfs_read(file, 0, key, TWIN_KEY_SIZE) : Z_ERROR_FORMAT;
    zfs_close(file);
    if (result == Z_OK)
        result = zfs_twin_open(files, key, &data, &size);
    if (result != Z_OK) {
        zlog_write(log_channel(), ZLOG_ERROR, "the twin of '%s' cannot be read (%d)", game_path, result);
        active_slot = -1;
        return result;
    }
    bytes = data;
    if (size < TWIN_HEADER_SIZE || get_u32(bytes) != TWIN_MAGIC || get_u32(bytes + 4) != TWIN_VERSION ||
        get_u32(bytes + 24) != size) {
        zlog_write(log_channel(), ZLOG_ERROR, "the twin of '%s' is not a font twin of version %u", game_path,
                   TWIN_VERSION);
        zfs_twin_release(files, data);
        active_slot = -1;
        return Z_ERROR_FORMAT;
    }
    sheet_count = (int)get_u16(bytes + 28);
    sheet_width = (int)get_u16(bytes + 30);
    sheet_height = (int)get_u16(bytes + 32);
    sheet_offset = get_u32(bytes + 56);
    sheet_bytes = (unsigned int)sheet_width * (unsigned int)sheet_height;
    if (sheet_count < 1 || sheet_count > TWIN_MAX_SHEETS || sheet_bytes == 0 || sheet_offset > size ||
        (size - sheet_offset) / sheet_bytes < (size_t)sheet_count) {
        zlog_write(log_channel(), ZLOG_ERROR, "the twin of '%s' has sizes that do not fit its data", game_path);
        zfs_twin_release(files, data);
        active_slot = -1;
        return Z_ERROR_CORRUPT;
    }
    if (target < 0) {
        target = oldest >= 0 ? oldest : 0;
        drop_slot(&slots[target]);
    }
    slots[target].data = bytes;
    slots[target].size = size;
    slots[target].files = files;
    snprintf(slots[target].path, sizeof(slots[target].path), "%s", game_path);
    slots[target].sheet_count = sheet_count;
    slots[target].sheet_width = sheet_width;
    slots[target].sheet_height = sheet_height;
    slots[target].sheets = bytes + sheet_offset;
    slots[target].last_used = ++slot_tick;
    active_slot = target;
    return Z_OK;
}

int x1_font_twin_ready(void) {
    return current_slot() != 0;
}

const char *x1_font_twin_path(void) {
    FontTwinSlot *t = current_slot();

    return t ? t->path : 0;
}

int x1_font_twin_sheets(int *width, int *height) {
    FontTwinSlot *t = current_slot();

    if (width)
        *width = t ? t->sheet_width : 0;
    if (height)
        *height = t ? t->sheet_height : 0;
    return t ? t->sheet_count : 0;
}

const unsigned char *x1_font_twin_coverage(int sheet) {
    FontTwinSlot *t = current_slot();

    if (!t || sheet < 0 || sheet >= t->sheet_count)
        return 0;
    return t->sheets + (size_t)sheet * (size_t)t->sheet_width * (size_t)t->sheet_height;
}

ZrImage *x1_font_twin_image(int sheet) {
    const ZGameRunArgs *session = x1_frame_session();
    FontTwinSlot *t = current_slot();
    const unsigned char *coverage = x1_font_twin_coverage(sheet);
    unsigned char *rgba;
    size_t count, i;

    if (!t || !coverage || !session || !session->render)
        return 0;
    /* Images of another session or of a font of another size are of no use. */
    if (t->context != session->render || t->image_width != t->sheet_width || t->image_height != t->sheet_height) {
        destroy_slot_images(t);
        t->context = session->render;
        t->image_width = t->sheet_width;
        t->image_height = t->sheet_height;
    }
    if (t->images[sheet] && t->uploaded[sheet])
        return t->images[sheet];
    if (!t->images[sheet])
        t->images[sheet] = zr_image_create(t->context, t->sheet_width, t->sheet_height);
    if (!t->images[sheet])
        return 0;
    /* What the two palettes of the original gave: grey of the level, opaque unless the level is 0. */
    count = (size_t)t->sheet_width * (size_t)t->sheet_height;
    rgba = malloc(count * 4);
    if (!rgba)
        return 0;
    for (i = 0; i < count; i++) {
        unsigned char level = coverage[i];
        rgba[i * 4 + 0] = level;
        rgba[i * 4 + 1] = level;
        rgba[i * 4 + 2] = level;
        rgba[i * 4 + 3] = level ? X1_FONT_OPAQUE_ALPHA : 0;
    }
    {
        ZrTwinImage image;

        image.path = t->path;
        image.index = sheet;
        image.window = "font sheet";
        zr_image_update_twin(t->images[sheet], rgba, &image);
    }
    free(rgba);
    t->uploaded[sheet] = 1;
    return t->images[sheet];
}
