/* Decoded pictures on the render services, see x1_picture.h. */
#include "x1_picture.h"

#include "engine/zgs_texture_set.h"
#include "x1_files.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "x1_boot.h"
#include "x1_frame.h"
#include "zohar/zlog.h"

/* Pictures alive at the same time: the title picture, a logo, the thumbnails of a save
 * screen. */
#define PICTURE_SLOTS 128
#define AREA_SLOTS 4
/* Buffers with a texture set: the window texture buffer and the second menu buffer of
 * main/window_tex_load.c, with room for others. */

typedef struct Picture {
    const void *owner;
    ZrContext *context;
    ZrImage *image;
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

static ZrContext *render_context(void) {
    const ZGameRunArgs *session = x1_frame_session();
    return session ? session->render : 0;
}

ZrImage *x1_picture_image(const void *owner_key, int width, int height) {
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
    if (!slot->image)
        return 0;
    slot->owner = owner_key;
    slot->context = context;
    slot->width = width;
    slot->height = height;
    return slot->image;
}

void x1_picture_release(const void *owner_key) {
    int i;

    for (i = 0; i < PICTURE_SLOTS; i++) {
        if (pictures[i].image && pictures[i].owner == owner_key) {
            if (pictures[i].context == render_context())
                zr_image_destroy(pictures[i].image);
            memset(&pictures[i], 0, sizeof(pictures[i]));
        }
    }
}

void x1_picture_transfer_state(ZrState *state) {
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

void x1_picture_draw(ZrImage *image, int x, int y, int width, int height, uint32_t depth, const ZrState *state) {
    ZrFrame *frame;
    ZrState drawn;
    Zr2dVertex corners[2];

    if (!image || !render_context())
        return;
    frame = x1_frame_current();
    if (!frame)
        return;
    if (state)
        drawn = *state;
    else
        x1_picture_transfer_state(&drawn);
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

void x1_picture_area_set(int base, const void *rgba, int width, int height) {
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

int x1_picture_read(int base, int x, int y, int width, int height, void *rgba_out) {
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
        return zr_target_read(context, x + x1_frame_picture_extend(), y, width, height, rgba_out) == 0 ? 0 : -1;
    part = malloc((size_t)(right - left) * (bottom - top) * 4);
    if (!part)
        return -1;
    /* The rectangle is in the original picture's coordinates, which lie in the middle of a wider
     * picture: what the game reads back for itself is its middle. */
    if (zr_target_read(context, left + x1_frame_picture_extend(), top, right - left, bottom - top, part) != 0) {
        free(part);
        return -1;
    }
    copy_clamped(part, left, top, right - left, bottom - top, x, y, width, height, rgba_out);
    free(part);
    return 0;
}

/* ---- Texture sets read to a buffer of the game ----
 * The engine keeps them (engine/zgs_texture_set.h). */

int x1_picture_set_load(const void *buffer, const char *game_path) {
    return zgs_texture_buffer_load(x1_files_system(), render_context(), buffer, game_path);
}

X1TextureSet *x1_picture_set(const void *buffer) {
    return zgs_texture_buffer_set(buffer);
}

const char *x1_picture_set_path(const void *buffer) {
    return zgs_texture_buffer_path(buffer);
}

void x1_picture_set_release(const void *buffer) {
    zgs_texture_buffer_release(render_context(), buffer);
}

void x1_picture_set_release_range(const void *start, size_t size) {
    zgs_texture_buffer_release_range(render_context(), start, size);
}

int x1_picture_set_count(void) {
    return zgs_texture_buffer_count();
}
