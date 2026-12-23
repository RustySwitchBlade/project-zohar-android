/* Decoded pictures on the render services, see x3_picture.h. */
#include "x3_picture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "x3_files.h"
#include "x3_frame.h"
#include "x3_symbols.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"

/* Pictures alive at the same time: the title picture, a logo, the thumbnails of a save
 * screen and their sharper pictures (x3_save_picture.h). */
#define PICTURE_SLOTS 64
#define AREA_SLOTS 4

typedef struct Picture {
    const void *owner;
    ZrContext *context;
    ZrImage *image;
    uint64_t generation;
    int width, height;
} Picture;

typedef struct Area {
    int used;
    int base;
    const unsigned char *rgba;
    int width, height;
} Area;

static Picture pictures[PICTURE_SLOTS];
static Area areas[AREA_SLOTS];
static uint64_t next_picture_generation = 0;

static ZrContext *render_context(void) {
    const ZGameRunArgs *session = x3_frame_session();
    return session ? session->render : 0;
}

ZrImage *x3_picture_image(const void *owner_key, int width, int height) {
    ZrContext *context = render_context();
    Picture *slot = 0;
    int i;

    if (!context || !owner_key || width <= 0 || height <= 0)
        return 0;
    for (i = 0; i < PICTURE_SLOTS; i++) {
        if (pictures[i].image && pictures[i].owner == owner_key) {
            slot = &pictures[i];
            break;
        }
        if (!pictures[i].image && !slot)
            slot = &pictures[i];
    }
    if (!slot)
        return 0;
    if (slot->image && slot->owner == owner_key) {
        if (slot->context == context && slot->width == width && slot->height == height)
            return slot->image;
        /* Another size, or an image of a session that ended. An image of a context that was
         * destroyed went with it. */
        if (slot->context == context)
            zr_image_destroy(slot->image);
        slot->image = 0;
    }
    slot->image = zr_image_create(context, width, height);
    if (!slot->image) {
        slot->generation = 0;
        return 0;
    }
    slot->owner = owner_key;
    slot->context = context;
    slot->generation = ++next_picture_generation;
    slot->width = width;
    slot->height = height;
    return slot->image;
}

uint64_t x3_picture_image_generation(const void *owner_key) {
    int i;

    if (!owner_key)
        return 0;
    for (i = 0; i < PICTURE_SLOTS; i++) {
        if (pictures[i].image && pictures[i].owner == owner_key)
            return pictures[i].generation;
    }
    return 0;
}

void x3_picture_release(const void *owner_key) {
    int i;

    for (i = 0; i < PICTURE_SLOTS; i++) {
        if (pictures[i].image && pictures[i].owner == owner_key) {
            if (pictures[i].context == render_context())
                zr_image_destroy(pictures[i].image);
            memset(&pictures[i], 0, sizeof(pictures[i]));
        }
    }
}

void x3_picture_transfer_state(ZrState *state) {
    zr_state_default(state);
    state->blend = ZR_BLEND_NONE;
    state->depth_test = ZR_DEPTH_ALWAYS;
    state->depth_write = 0;
    state->alpha_test = ZR_ATEST_ALWAYS;
    state->color_mask = ZR_WRITE_ALL;
    state->mask_write = ZR_MASK_FROM_ALPHA;
    state->mask_test = ZR_MASKTEST_NONE;
    state->texture_function = ZR_TFX_DECAL;
    state->texture_alpha = 1;
    state->filter_linear = 0;
    state->clamp_u = 1;
    state->clamp_v = 1;
    state->fog = 0;
    state->scissor_enable = 0;
}

void x3_picture_draw(ZrImage *image, int x, int y, int width, int height, uint32_t depth, const ZrState *state) {
    ZrFrame *frame = x3_frame_current();
    ZrState drawn;
    Zr2dVertex corners[2];

    if (!image || !frame || !render_context())
        return;
    if (state)
        drawn = *state;
    else
        x3_picture_transfer_state(&drawn);
    drawn.texture.kind = ZR_TEXTURE_IMAGE;
    drawn.texture.slot = 0;
    drawn.texture.image = image;

    /* Positions have 4 fraction bits. The color is the neutral one of the original's
     * modulation, where 128 leaves a texel as it is. */
    memset(corners, 0, sizeof(corners));
    corners[0].x = x * 16;
    corners[0].y = y * 16;
    corners[0].s = 0.0f;
    corners[0].t = 0.0f;
    corners[1].x = (x + width) * 16;
    corners[1].y = (y + height) * 16;
    corners[1].s = 1.0f;
    corners[1].t = 1.0f;
    corners[0].z = corners[1].z = depth & 0xFFFFFFu;
    corners[0].rgba = corners[1].rgba = 0x80808080u;
    corners[0].q = corners[1].q = 1.0f;
    corners[0].fog = corners[1].fog = 255;

    zr_2d_set_state(frame, &drawn);
    zr_2d_sprite(frame, corners);
}

void x3_picture_black(int x0, int y0, int x1, int y1) {
    ZrFrame *frame = x3_frame_current();
    ZrState state;
    Zr2dVertex corners[2];

    if (!frame || !render_context() || x1 <= x0 || y1 <= y0)
        return;
    /* Opaque black as the transfer's texels would leave it, written without tests. */
    zr_state_default(&state);
    state.blend = ZR_BLEND_NONE;
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.depth_write = 0;
    state.alpha_test = ZR_ATEST_ALWAYS;
    state.mask_write = ZR_MASK_FROM_ALPHA;
    state.mask_test = ZR_MASKTEST_NONE;
    state.scissor_enable = 0;
    zr_2d_set_state(frame, &state);
    memset(corners, 0, sizeof(corners));
    corners[0].x = x0 * 16;
    corners[1].x = x1 * 16;
    corners[0].y = y0 * 16;
    corners[1].y = y1 * 16;
    corners[0].rgba = corners[1].rgba = 0x80000000u;
    corners[0].q = corners[1].q = 1.0f;
    corners[0].fog = corners[1].fog = 255;
    zr_2d_sprite(frame, corners);
}

void x3_picture_black_sides(void) {
    const int extend = x3_frame_picture_extend();

    if (extend <= 0)
        return;
    x3_picture_black(-extend, 0, 0, ZR_GAME_HEIGHT);
    x3_picture_black(ZR_GAME_WIDTH, 0, ZR_GAME_WIDTH + extend, ZR_GAME_HEIGHT);
}

void x3_picture_area_set(int base, const void *rgba, int width, int height) {
    Area *slot = 0;
    int i;

    for (i = 0; i < AREA_SLOTS; i++) {
        if (areas[i].used && areas[i].base == base) {
            slot = &areas[i];
            break;
        }
        if (!areas[i].used && !slot)
            slot = &areas[i];
    }
    if (!slot)
        return;
    if (!rgba || width <= 0 || height <= 0) {
        if (slot->used && slot->base == base)
            memset(slot, 0, sizeof(*slot));
        return;
    }
    slot->used = 1;
    slot->base = base;
    slot->rgba = rgba;
    slot->width = width;
    slot->height = height;
}

static int clamp(int value, int low, int high) {
    return value < low ? low : value > high ? high : value;
}

/* Copies the rectangle out of a source picture, repeating the edge pixels outside of it. */
static void copy_clamped(const unsigned char *source, int source_x, int source_y, int source_width, int source_height,
                         int x, int y, int width, int height, unsigned char *out) {
    int row, column;

    for (row = 0; row < height; row++) {
        int from_y = clamp(y + row, source_y, source_y + source_height - 1) - source_y;
        for (column = 0; column < width; column++) {
            int from_x = clamp(x + column, source_x, source_x + source_width - 1) - source_x;
            memcpy(out + ((size_t)row * width + column) * 4, source + ((size_t)from_y * source_width + from_x) * 4, 4);
        }
    }
}

int x3_picture_read(int base, int x, int y, int width, int height, void *rgba_out) {
    ZrContext *context;
    unsigned char *part;
    int left, top, right, bottom;
    int i;

    if (width <= 0 || height <= 0 || !rgba_out)
        return -1;
    for (i = 0; i < AREA_SLOTS; i++) {
        if (areas[i].used && areas[i].base == base) {
            copy_clamped(areas[i].rgba, 0, 0, areas[i].width, areas[i].height, x, y, width, height, rgba_out);
            return 0;
        }
    }

    /* A picture buffer: the part of the rectangle that lies on the game target is read, the
     * rest repeats its edge. */
    context = render_context();
    if (!context)
        return -1;
    left = clamp(x, 0, ZR_GAME_WIDTH - 1);
    top = clamp(y, 0, ZR_GAME_HEIGHT - 1);
    right = clamp(x + width, left + 1, ZR_GAME_WIDTH);
    bottom = clamp(y + height, top + 1, ZR_GAME_HEIGHT);
    if (left == x && top == y && right == x + width && bottom == y + height)
        return zr_target_read(context, x + x3_frame_picture_extend(), y, width, height, rgba_out) == 0 ? 0 : -1;
    part = malloc((size_t)(right - left) * (bottom - top) * 4);
    if (!part)
        return -1;
    /* The rectangle is in the original picture's coordinates, which lie in the middle of a wider
     * picture: what the game reads back for itself is its middle. */
    if (zr_target_read(context, left + x3_frame_picture_extend(), top, right - left, bottom - top, part) != 0) {
        free(part);
        return -1;
    }
    copy_clamped(part, left, top, right - left, bottom - top, x, y, width, height, rgba_out);
    free(part);
    return 0;
}

/* ---- Texture sets read to a buffer of the game ---- */

#define UPLOAD_SLOTS 16

/* The buffers of the sets uploaded and their block offsets from the texture area base, the last one first. */
static struct {
    const void *buffer;
    unsigned int base_offset;
} uploads[UPLOAD_SLOTS];

static void uploads_remove(const void *buffer) {
    int i, out = 0;

    if (!buffer)
        return;
    for (i = 0; i < UPLOAD_SLOTS && uploads[i].buffer; i++) {
        if (uploads[i].buffer != buffer)
            uploads[out++] = uploads[i];
    }
    for (; out < UPLOAD_SLOTS; out++) {
        uploads[out].buffer = 0;
        uploads[out].base_offset = 0;
    }
}

static void uploads_remove_range(const void *start, size_t size) {
    const unsigned char *low = start;
    int i, out = 0;

    if (!start || size == 0)
        return;
    for (i = 0; i < UPLOAD_SLOTS && uploads[i].buffer; i++) {
        const unsigned char *address = uploads[i].buffer;
        if (!(address >= low && (size_t)(address - low) < size))
            uploads[out++] = uploads[i];
    }
    for (; out < UPLOAD_SLOTS; out++) {
        uploads[out].buffer = 0;
        uploads[out].base_offset = 0;
    }
}

int x3_picture_set_load(const void *buffer, const char *game_path) {
    x3_symbols_forget();
    return zgs_texture_buffer_load(x3_files_system(), render_context(), buffer, game_path);
}

ZrImage *x3_picture_set_image(const void *buffer, unsigned int base_block, unsigned int buffer_width, int *width,
                              int *height) {
    return zgs_texture_set_image(zgs_texture_buffer_set(buffer), render_context(), base_block, buffer_width,
                                 ZGS_TEXTURE_FORMAT_32, 0, 0, width, height);
}

void x3_picture_set_release(const void *buffer) {
    x3_symbols_forget();
    uploads_remove(buffer);
    zgs_texture_buffer_release(render_context(), buffer);
}

void x3_picture_set_release_range(const void *start, size_t size) {
    x3_symbols_forget();
    uploads_remove_range(start, size);
    zgs_texture_buffer_release_range(render_context(), start, size);
}

/* ---- The texture sets uploaded ---- */

/* 24-bit texels, the format a later draw of a loaded picture may name (its alpha came from elsewhere). */
#define PICTURE_FORMAT_24 0x01

/* The last plain load into texture memory (x3_picture_load), valid until a set is uploaded after it. */
static struct {
    unsigned int base_block; /* from the base of the texture area */
    int width;
    int height;
    int valid;
    ZrImage *image;
    uint64_t generation;
    const void *source;
    unsigned char key[16];
    int key_valid;
} loaded;

extern unsigned int x3_draw_texture_base_blocks(void);

void x3_picture_load(unsigned int base_block, const void *rgba, int width, int height) {
    ZrImage *image;
    uint64_t generation;
    unsigned char key[16];

    if (!rgba || width <= 0 || height <= 0)
        return;
    image = x3_picture_image(&loaded, width, height);
    if (!image)
        return;
    generation = x3_picture_image_generation(&loaded);
    zfs_content_key(rgba, (size_t)width * (size_t)height * 4, key);
    if (loaded.image != image || generation == 0 || loaded.generation != generation || loaded.source != rgba ||
        loaded.width != width || loaded.height != height || !loaded.key_valid ||
        memcmp(loaded.key, key, sizeof(key)) != 0) {
        zr_image_update(image, rgba);
        loaded.image = image;
        loaded.generation = generation;
        loaded.source = rgba;
        memcpy(loaded.key, key, sizeof(key));
        loaded.key_valid = 1;
    }
    loaded.base_block = base_block - x3_draw_texture_base_blocks();
    loaded.width = width;
    loaded.height = height;
    loaded.valid = 1;
}

void x3_picture_set_uploaded_at(const void *buffer, unsigned int base_offset) {
    int i, at = UPLOAD_SLOTS - 1;

    if (!buffer)
        return;
    for (i = 0; i < UPLOAD_SLOTS; i++) {
        if (!uploads[i].buffer || (uploads[i].buffer == buffer && uploads[i].base_offset == base_offset)) {
            at = i;
            break;
        }
    }
    for (i = at; i > 0; i--)
        uploads[i] = uploads[i - 1];
    uploads[0].buffer = buffer;
    uploads[0].base_offset = base_offset;
    loaded.valid = 0;
}

void x3_picture_set_uploaded(const void *buffer) {
    x3_picture_set_uploaded_at(buffer, 0);
}

ZrImage *x3_picture_uploaded_image(unsigned int base_block, unsigned int buffer_width, unsigned int pixel_format,
                                   int match_palette, unsigned int palette_block, int *width, int *height) {
    ZrContext *context = render_context();
    int i;

    (void)buffer_width;
    if (loaded.valid && loaded.base_block == base_block && !match_palette &&
        (pixel_format == ZGS_TEXTURE_FORMAT_32 || pixel_format == PICTURE_FORMAT_24)) {
        ZrImage *image = x3_picture_image(&loaded, loaded.width, loaded.height);

        if (image) {
            *width = loaded.width;
            *height = loaded.height;
            return image;
        }
    }
    for (i = 0; i < UPLOAD_SLOTS && uploads[i].buffer; i++) {
        unsigned int offset = uploads[i].base_offset;
        unsigned int rel_base;
        unsigned int rel_palette;
        ZgsTextureSet *set;
        ZrImage *image;

        if (base_block < offset || (match_palette && palette_block < offset))
            continue;
        set = zgs_texture_buffer_set(uploads[i].buffer);
        if (!set)
            continue;
        rel_base = base_block - offset;
        rel_palette = match_palette ? palette_block - offset : 0;
        image = zgs_texture_set_image(set, context, rel_base, buffer_width, pixel_format, match_palette,
                                      rel_palette, width, height);
        if (image) {
            x3_symbols_note(image, set, rel_base, buffer_width, pixel_format, match_palette, rel_palette);
            return image;
        }
    }
    return 0;
}
