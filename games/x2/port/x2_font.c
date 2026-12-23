/* The glyph sheets of the loaded font, see x2_font.h. */
#include "x2_font.h"

#include "x2_files.h"
#include "x2_frame.h"
#include "x2_symbols.h"
#include "zohar/zlog.h"

#include <stdlib.h>
#include <string.h>

/* The twin's layout, as engine/include/engine/zgc_font_twin.h documents it. */
#define TWIN_MAGIC 0x314E465Au /* "ZFN1" */
#define TWIN_VERSION 1u
#define TWIN_HEADER_SIZE 64u
#define TWIN_MAX_SHEETS 4
#define TWIN_PATH_PREFIX "twin:"
#define TWIN_KEY_SIZE 16

static struct {
    const unsigned char *data; /* from zfs_twin_open, null without a twin */
    size_t size;
    ZfsSystem *files; /* where data must be released */
    char path[64];    /* the font's game path, for the dump of the images */
    int sheet_count, sheet_width, sheet_height;
    const unsigned char *sheets;
    /* The images belong to one render context. uploaded says whether an image holds the
     * current twin's sheet. */
    ZrContext *context;
    ZrImage *images[TWIN_MAX_SHEETS];
    int image_width, image_height;
    unsigned char uploaded[TWIN_MAX_SHEETS];
} twin;

static int log_channel(void) {
    static int channel = -1;
    if (channel < 0)
        channel = zlog_channel("x2.font");
    return channel;
}

static unsigned int get_u16(const unsigned char *p) {
    return p[0] | (unsigned int)p[1] << 8;
}
static unsigned int get_u32(const unsigned char *p) {
    return p[0] | (unsigned int)p[1] << 8 | (unsigned int)p[2] << 16 | (unsigned int)p[3] << 24;
}

static void destroy_images(void) {
    const ZGameRunArgs *session = x2_frame_session();
    ZrContext *current = session ? session->render : 0;
    int i;

    for (i = 0; i < TWIN_MAX_SHEETS; i++) {
        /* An image of a context that was destroyed went with it. */
        if (twin.images[i] && twin.context == current)
            zr_image_destroy(twin.images[i]);
        twin.images[i] = 0;
    }
    twin.context = 0;
}

void x2_font_twin_drop(void) {
    x2_symbols_forget_font();
    if (twin.data)
        zfs_twin_release(twin.files, twin.data);
    twin.data = 0;
    twin.sheets = 0;
    twin.sheet_count = 0;
    memset(twin.uploaded, 0, sizeof(twin.uploaded));
}

int x2_font_twin_select(const char *game_path) {
    ZfsSystem *files = x2_files_system();
    ZfsFile *file;
    char name[160];
    unsigned char key[TWIN_KEY_SIZE];
    const void *data = 0;
    size_t size = 0;
    const unsigned char *bytes;
    unsigned int sheet_offset, sheet_bytes;
    int result;

    if (twin.data && twin.files == files && game_path && strcmp(twin.path, game_path) == 0)
        return Z_OK;
    x2_font_twin_drop();
    if (!files)
        return Z_ERROR_NOT_FOUND;
    snprintf(name, sizeof(name), TWIN_PATH_PREFIX "%s", game_path);
    file = zfs_open(files, name);
    if (!file) {
        zlog_write(log_channel(), ZLOG_ERROR, "no entry '%s': the render pack is missing or older than the game", name);
        return Z_ERROR_NOT_FOUND;
    }
    result = zfs_size(file) == TWIN_KEY_SIZE ? zfs_read(file, 0, key, TWIN_KEY_SIZE) : Z_ERROR_FORMAT;
    zfs_close(file);
    if (result == Z_OK)
        result = zfs_twin_open(files, key, &data, &size);
    if (result != Z_OK) {
        zlog_write(log_channel(), ZLOG_ERROR, "the twin of '%s' cannot be read (%d)", game_path, result);
        return result;
    }
    bytes = data;
    if (size < TWIN_HEADER_SIZE || get_u32(bytes) != TWIN_MAGIC || get_u32(bytes + 4) != TWIN_VERSION ||
        get_u32(bytes + 24) != size) {
        zlog_write(log_channel(), ZLOG_ERROR, "the twin of '%s' is not a font twin of version %u", game_path,
                   TWIN_VERSION);
        zfs_twin_release(files, data);
        return Z_ERROR_FORMAT;
    }
    twin.sheet_count = (int)get_u16(bytes + 28);
    twin.sheet_width = (int)get_u16(bytes + 30);
    twin.sheet_height = (int)get_u16(bytes + 32);
    sheet_offset = get_u32(bytes + 56);
    sheet_bytes = (unsigned int)twin.sheet_width * (unsigned int)twin.sheet_height;
    if (twin.sheet_count < 1 || twin.sheet_count > TWIN_MAX_SHEETS || sheet_bytes == 0 || sheet_offset > size ||
        (size - sheet_offset) / sheet_bytes < (size_t)twin.sheet_count) {
        zlog_write(log_channel(), ZLOG_ERROR, "the twin of '%s' has sizes that do not fit its data", game_path);
        zfs_twin_release(files, data);
        twin.sheet_count = 0;
        return Z_ERROR_CORRUPT;
    }
    twin.data = bytes;
    twin.size = size;
    twin.files = files;
    snprintf(twin.path, sizeof(twin.path), "%s", game_path);
    twin.sheets = bytes + sheet_offset;
    return Z_OK;
}

int x2_font_twin_ready(void) {
    return twin.data != 0;
}

int x2_font_twin_sheets(int *width, int *height) {
    if (width)
        *width = twin.data ? twin.sheet_width : 0;
    if (height)
        *height = twin.data ? twin.sheet_height : 0;
    return twin.data ? twin.sheet_count : 0;
}

const char *x2_font_twin_path(void) {
    return twin.data ? twin.path : 0;
}

const unsigned char *x2_font_twin_coverage(int sheet) {
    if (!twin.data || sheet < 0 || sheet >= twin.sheet_count)
        return 0;
    return twin.sheets + (size_t)sheet * (size_t)twin.sheet_width * (size_t)twin.sheet_height;
}

ZrImage *x2_font_twin_image(int sheet) {
    const ZGameRunArgs *session = x2_frame_session();
    const unsigned char *coverage = x2_font_twin_coverage(sheet);
    unsigned char *rgba;
    size_t count, i;

    if (!coverage || !session || !session->render)
        return 0;
    /* Images of another session or of a font of another size are of no use. */
    if (twin.context != session->render || twin.image_width != twin.sheet_width ||
        twin.image_height != twin.sheet_height) {
        destroy_images();
        memset(twin.uploaded, 0, sizeof(twin.uploaded));
        twin.context = session->render;
        twin.image_width = twin.sheet_width;
        twin.image_height = twin.sheet_height;
    }
    if (twin.images[sheet] && twin.uploaded[sheet])
        return twin.images[sheet];
    if (!twin.images[sheet])
        twin.images[sheet] = zr_image_create(twin.context, twin.sheet_width, twin.sheet_height);
    if (!twin.images[sheet])
        return 0;
    /* What the two palettes of the original gave: grey of the level, opaque unless the level is 0. */
    count = (size_t)twin.sheet_width * (size_t)twin.sheet_height;
    rgba = malloc(count * 4);
    if (!rgba)
        return 0;
    for (i = 0; i < count; i++) {
        unsigned char level = coverage[i];
        rgba[i * 4 + 0] = level;
        rgba[i * 4 + 1] = level;
        rgba[i * 4 + 2] = level;
        rgba[i * 4 + 3] = level ? X2_FONT_OPAQUE_ALPHA : 0;
    }
    {
        ZrTwinImage image;

        image.path = twin.path;
        image.index = sheet;
        image.window = "font sheet";
        zr_image_update_twin(twin.images[sheet], rgba, &image);
    }
    free(rgba);
    twin.uploaded[sheet] = 1;
    return twin.images[sheet];
}
