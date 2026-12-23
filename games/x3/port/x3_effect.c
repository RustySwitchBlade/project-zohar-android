/* Effect pictures and the effect program's view on the render services, see x3_effect.h. */
#include "x3_effect.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "x3_draw.h"
#include "x3_frame.h"
#include "engine/zgs_loaded.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zr_scene.h"

/* The image mappers of the effect system (sv_get_image_item.c has 57). */
#define EFFECT_MAPPERS 64
/* The chunk header of an effect file and the twin layout, as Episode I's converter writes them
 * (x1_texture_twin.h). */
#define CHUNK_HEADER_BYTES 0x40
#define TWIN_MAGIC 0x3158545Au /* "ZTX1" */
#define TWIN_VERSION 1u
#define TWIN_HEADER_BYTES 32
#define TWIN_RECORD_BYTES 48

typedef struct Picture {
    unsigned int image_block;
    unsigned int palette_block;
    unsigned short width, height;
} Picture;

/* The pictures of one effect file. */
typedef struct Images {
    ZrContext *context;
    ZrTextureSet *set;
    int count;
    Picture pictures[];
} Images;

typedef struct Mapper {
    const void *file;
    const void *container;
    int part;
    unsigned int area_block;
    uint64_t key;
    Images *images;
    int tried;
    int mru_index;
    ZrImage *mru_image;
} Mapper;

static struct {
    float clip[16];
    float scale[4], offset[4];
    float origin[2];
    int anchor;
    int scissor_enable;
    int16_t scissor[4];
    unsigned int clamp;
    int cover_bypass;
    Mapper mappers[EFFECT_MAPPERS];
    int uploaded;
} effect = {.scale = {1.0f, 1.0f, 1.0f, 0.0f},
            .origin = {X3_DRAW_ORIGIN_X, X3_DRAW_ORIGIN_Y},
            .clamp = 5,
            .uploaded = -1};

static int effect_log(void) {
    return zlog_channel("x3.effect");
}

/* ---- The view ---- */

void x3_effect_view_set_clip(const float clip[16]) {
    memcpy(effect.clip, clip, sizeof(effect.clip));
}

void x3_effect_view_set_screen(const float scale[4], const float offset[4], float origin_x, float origin_y,
                               int anchor) {
    memcpy(effect.scale, scale, sizeof(effect.scale));
    memcpy(effect.offset, offset, sizeof(effect.offset));
    effect.origin[0] = origin_x;
    effect.origin[1] = origin_y;
    effect.anchor = anchor;
    effect.cover_bypass = 0;
}

void x3_effect_view_set_cover_bypass(int bypass) {
    effect.cover_bypass = bypass != 0;
}

void x3_effect_view_set_scissor(int enable, int x, int y, int width, int height) {
    effect.scissor_enable = enable != 0 && width > 0 && height > 0;
    effect.scissor[0] = (int16_t)x;
    effect.scissor[1] = (int16_t)y;
    effect.scissor[2] = (int16_t)width;
    effect.scissor[3] = (int16_t)height;
}

const float *x3_effect_view_clip(void) {
    return effect.clip;
}

const float *x3_effect_view_scale(void) {
    return effect.scale;
}

const float *x3_effect_view_offset(void) {
    return effect.offset;
}

void x3_effect_view_set_clamp(unsigned int clamp) {
    effect.clamp = clamp;
}

unsigned int x3_effect_view_clamp(void) {
    return effect.clamp;
}

/* The original's conversion to fixed point with four fraction bits: times 16, toward zero,
 * saturated. */
static int32_t fixed4(float value) {
    float scaled = value * 16.0f;

    if (!(scaled == scaled))
        return 0;
    if (scaled >= 2147483520.0f)
        return INT32_MAX;
    if (scaled <= -2147483648.0f)
        return INT32_MIN;
    return (int32_t)scaled;
}

void x3_effect_vertex(Zr2dVertex *out, const float point[3], float s, float t, float q, uint32_t rgba) {
    float sx = point[0] * effect.scale[0] + effect.offset[0];
    float sy = point[1] * effect.scale[1] + effect.offset[1];
    int64_t x;
    int64_t y;
    int32_t z = fixed4(point[2] * effect.scale[2] + effect.offset[2]);

    /* Clamp screen coordinates before fixed-point conversion so vertices very close to w = 0
     * cannot overflow int32_t (matching stage_positions in zr_scene.cpp). */
    if (!(sx > -1.0e6f))
        sx = -1.0e6f;
    if (sx > 1.0e6f)
        sx = 1.0e6f;
    if (!(sy > -1.0e6f))
        sy = -1.0e6f;
    if (sy > 1.0e6f)
        sy = 1.0e6f;
    x = (int64_t)fixed4(sx) - (int64_t)(effect.origin[0] * 16.0f);
    y = (int64_t)fixed4(sy) - (int64_t)(effect.origin[1] * 16.0f);
    out->x = (int32_t)(x < INT32_MIN ? INT32_MIN : x > INT32_MAX ? INT32_MAX : x);
    out->y = (int32_t)(y < INT32_MIN ? INT32_MIN : y > INT32_MAX ? INT32_MAX : y);
    out->z = z < 0 ? 0u : z > 0xFFFFFF ? 0xFFFFFFu : (uint32_t)z;
    out->rgba = rgba;
    out->s = s;
    out->t = t;
    out->q = q;
    out->fog = 255;
}

uint32_t x3_effect_rgba(const int color[4]) {
    return ((uint32_t)color[0] & 0xFF) | ((uint32_t)color[1] & 0xFF) << 8 | ((uint32_t)color[2] & 0xFF) << 16 |
           ((uint32_t)color[3] & 0xFF) << 24;
}

/* ---- Pictures ---- */

static unsigned int get16(const unsigned char *p) {
    return (unsigned int)p[0] | (unsigned int)p[1] << 8;
}

static unsigned int get32(const unsigned char *p) {
    return get16(p) | get16(p + 2) << 16;
}

static uint64_t fnv_add(uint64_t hash, const unsigned char *from, const unsigned char *to) {
    for (; from < to; from++)
        hash = (hash ^ *from) * 0x100000001B3ull;
    return hash;
}

/* The bytes of the file that the chunk walk reads headers from: the file header and kind 2 are
 * stepped over by their 64 bytes, the kinds the image mapper knows by their size, and the walk
 * ends behind the header of the end chunk or of a chunk it cannot step over. The data of the
 * models (kind 6) and of their texture blocks (kind 9) is left out, because the model library
 * writes into a loaded model. */
uint64_t x3_effect_file_key(const void *file) {
    const unsigned char *bytes = file;
    uint64_t hash = 0xCBF29CE484222325ull;
    size_t at = 0;

    for (;;) {
        unsigned int size = get32(bytes + at);
        unsigned int kind = get16(bytes + at + 8);

        if (kind == 1 || kind == 2) {
            hash = fnv_add(hash, bytes + at, bytes + at + CHUNK_HEADER_BYTES);
            at += CHUNK_HEADER_BYTES;
            continue;
        }
        if ((kind != 3 && kind != 4 && kind != 5 && kind != 6 && kind != 7 && kind != 9 && kind != 10) ||
            size < CHUNK_HEADER_BYTES)
            break;
        hash = fnv_add(hash, bytes + at, bytes + at + (kind == 6 || kind == 9 ? CHUNK_HEADER_BYTES : size));
        at += size;
    }
    return fnv_add(hash, bytes + at, bytes + at + CHUNK_HEADER_BYTES);
}

static Images *images_open(const void *file, const void *container, int part) {
    const ZGameRunArgs *session = x3_frame_session();
    Images *images = 0;
    char name[48];
    uint8_t key[16];
    ZfsFile *entry;
    const void *twin = 0;
    size_t twin_size = 0;
    int ok;

    if (!file || !session || !session->render || !session->files)
        return 0;
    snprintf(name, sizeof(name), "twin:effect:%016llx", (unsigned long long)x3_effect_file_key(file));
    entry = zfs_open(session->files, name);
    if (!entry) {
        zlog_write(effect_log(), ZLOG_INFO, "no pictures for the effect file %s", name);
        return 0;
    }
    ok = zfs_size(entry) == sizeof(key) && zfs_read(entry, 0, key, sizeof(key)) == 0;
    zfs_close(entry);
    if (!ok || zfs_twin_open(session->files, key, &twin, &twin_size) != 0)
        return 0;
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
        char base[ZGS_LOADED_PATH_BYTES], path[ZGS_LOADED_PATH_BYTES + 16];

        if (container != 0 && part >= 0 &&
            zgs_loaded_path(session->files, container, CHUNK_HEADER_BYTES, base, sizeof(base)) == 0) {
            snprintf(path, sizeof(path), "%s#%d", base, part);
            zr_texture_set_set_path(images->set, path);
        } else if (zgs_loaded_path(session->files, file, CHUNK_HEADER_BYTES, path, sizeof(path)) == 0) {
            zr_texture_set_set_path(images->set, path);
        }
    }
    if (!images->set || zr_texture_set_image_count(images->set) != (uint32_t)images->count) {
        if (images->set)
            zr_texture_set_close(images->set);
        free(images);
        return 0;
    }
    return images;
}

static ZrContext *render_context(void) {
    const ZGameRunArgs *session = x3_frame_session();
    return session ? session->render : 0;
}

static void images_close(Images *images) {
    if (!images)
        return;
    /* A set of a session that ended went with the session's render services. */
    if (render_context() == images->context)
        zr_texture_set_close(images->set);
    free(images);
}

void x3_effect_mapper_set_part(int mapper, const void *container, int part, const void *file,
                               unsigned int area_block) {
    Mapper *m;
    uint64_t key;

    if (mapper < 0 || mapper >= EFFECT_MAPPERS)
        return;
    m = &effect.mappers[mapper];
    key = file ? x3_effect_file_key(file) : 0;
    if (!file) {
        container = 0;
        part = -1;
    }
    if (m->file == file && m->container == container && m->part == part && m->area_block == area_block &&
        m->key == key)
        return;
    images_close(m->images);
    m->images = 0;
    m->tried = 0;
    m->mru_index = -1;
    m->mru_image = 0;
    m->file = file;
    m->container = container;
    m->part = part;
    m->area_block = area_block;
    m->key = key;
}

void x3_effect_mapper_set(int mapper, const void *file, unsigned int area_block) {
    x3_effect_mapper_set_part(mapper, 0, -1, file, area_block);
}

void x3_effect_mapper_uploaded(int mapper) {
    if (mapper > 0 && mapper < EFFECT_MAPPERS)
        effect.uploaded = mapper;
}

static ZrImage *mapper_find(Mapper *m, unsigned int base_block, unsigned int palette_block, int *width,
                            int *height) {
    ZrContext *context = render_context();
    unsigned int image_block = base_block - m->area_block;
    unsigned int clut_block = palette_block - m->area_block;
    int i;

    if (!m->file || !context)
        return 0;
    if (m->images && m->images->context != context) {
        images_close(m->images);
        m->images = 0;
        m->tried = 0;
        m->mru_index = -1;
        m->mru_image = 0;
    }
    if (!m->tried) {
        m->tried = 1;
        m->mru_index = -1;
        m->mru_image = 0;
        m->images = images_open(m->file, m->container, m->part);
    }
    if (!m->images)
        return 0;
    if (m->mru_index >= 0 && m->mru_index < m->images->count && m->mru_image != 0) {
        const Picture *picture = &m->images->pictures[m->mru_index];

        if (picture->image_block == image_block && picture->palette_block == clut_block) {
            *width = picture->width;
            *height = picture->height;
            return m->mru_image;
        }
    }
    for (i = 0; i < m->images->count; i++) {
        const Picture *picture = &m->images->pictures[i];

        if (picture->image_block == image_block && picture->palette_block == clut_block) {
            ZrImage *img = zr_texture_set_image(m->images->set, (uint32_t)i);

            *width = picture->width;
            *height = picture->height;
            m->mru_index = i;
            m->mru_image = img;
            return img;
        }
    }
    return 0;
}

int x3_effect_texture(ZrState *state, uint64_t tex0, float st_scale[2]) {
    unsigned int base_block = (unsigned int)(tex0 & 0x3FFF);
    unsigned int palette_block = (unsigned int)((tex0 >> 37) & 0x3FFF);
    int log_width = (int)((tex0 >> 26) & 0xF), log_height = (int)((tex0 >> 30) & 0xF);
    int width = 0, height = 0;
    ZrImage *image = 0;

    if (effect.uploaded > 0)
        image = mapper_find(&effect.mappers[effect.uploaded], base_block, palette_block, &width, &height);
    if (!image)
        image = mapper_find(&effect.mappers[0], base_block, palette_block, &width, &height);
    state->texture_alpha = (uint8_t)(((tex0 >> 34) & 1) && ((tex0 >> 20) & 0x3F) != 1);
    state->texture_function = (uint8_t)((tex0 >> 35) & 3);
    if (!image || width <= 0 || height <= 0) {
        state->texture.kind = ZR_TEXTURE_NONE;
        state->texture.image = 0;
        return 0;
    }
    state->texture.kind = ZR_TEXTURE_IMAGE;
    state->texture.image = image;
    /* The word's sizes are powers of two; s and t of 1 reach their end. */
    st_scale[0] = (float)(1 << log_width) / (float)width;
    st_scale[1] = (float)(1 << log_height) / (float)height;
    return 1;
}

/* ---- The draw ---- */

int x3_effect_state(ZrState *state, uint64_t tex0, uint64_t test, uint64_t alpha, unsigned int clamp,
                    float st_scale[2]) {
    x3_draw_state(state);
    x3_draw_test_word(state, (uint32_t)test);
    x3_draw_blend(state, (int)(alpha & 3), (int)((alpha >> 2) & 3), (int)((alpha >> 4) & 3), (int)((alpha >> 6) & 3),
                  (int)((alpha >> 32) & 0xFF));
    x3_draw_depth_write(state, 0);
    x3_draw_filter(state, 1);
    state->clamp_u = (clamp & 3) == 1;
    state->clamp_v = ((clamp >> 2) & 3) == 1;
    state->anchor = (uint8_t)effect.anchor;
    if (effect.scissor_enable) {
        state->scissor_enable = 1;
        state->scissor[0] = effect.scissor[0];
        state->scissor[1] = effect.scissor[1];
        state->scissor[2] = effect.scissor[2];
        state->scissor[3] = effect.scissor[3];
    }
    st_scale[0] = st_scale[1] = 1.0f;
    if (tex0 == 0)
        return 1;
    return x3_effect_texture(state, tex0, st_scale);
}

/*
 * PORT: a draw that covers the whole original picture (a flash or a veil of the screen sized to the
 * 4:3 screen with a margin, within tolerance for float rounding, NTSC safe area and hit-shake) is
 * made larger about the picture's middle on a wider picture, in both directions so that its texture
 * keeps its shape, until the original's width becomes the picture's. A full-width horizontal band or
 * letterboxed overlay (full width, partial height) stretches horizontally across the wide frame
 * while keeping its vertical extent intact. Other draws stay as they are.
 */
#define EFFECT_COVER_VERTICES 64
#define EFFECT_COVER_MARGIN (24 * 16)

static const Zr2dVertex *effect_cover(ZrFrame *frame, const ZrState *state, const Zr2dVertex *vertices, int count,
                                      Zr2dVertex *scaled) {
    int extend = zr_frame_picture_extend(frame);
    int64_t left, right, middle_x, middle_y = (ZR_GAME_HEIGHT / 2) * 16;
    int full_x, full_y;
    double k;
    int i;

    if (effect.cover_bypass || extend <= 0 || count <= 0 || count > EFFECT_COVER_VERTICES ||
        (state->anchor != ZR_ANCHOR_CENTRE && state->anchor != ZR_ANCHOR_PICTURE))
        return vertices;
    left = state->anchor == ZR_ANCHOR_PICTURE ? (int64_t)extend * 16 : 0;
    right = left + (int64_t)ZR_GAME_WIDTH * 16;
    /* Covering: the draw's box holds the original picture's width (and optionally full height).
     * Skip draws with any vertex behind the camera (q <= 0), which belong to 3D world geometry. */
    {
        int64_t x0 = vertices[0].x, x1 = x0, y0 = vertices[0].y, y1 = y0;

        if (!(vertices[0].q > 0.0f))
            return vertices;
        for (i = 1; i < count; i++) {
            if (!(vertices[i].q > 0.0f))
                return vertices;
            x0 = vertices[i].x < x0 ? vertices[i].x : x0;
            x1 = vertices[i].x > x1 ? vertices[i].x : x1;
            y0 = vertices[i].y < y0 ? vertices[i].y : y0;
            y1 = vertices[i].y > y1 ? vertices[i].y : y1;
        }
        full_x = x0 <= left + EFFECT_COVER_MARGIN && x1 >= right - EFFECT_COVER_MARGIN;
        full_y = y0 <= EFFECT_COVER_MARGIN && y1 >= (int64_t)ZR_GAME_HEIGHT * 16 - EFFECT_COVER_MARGIN;
        if (!full_x)
            return vertices;
        if (state->anchor == ZR_ANCHOR_PICTURE) {
            const int64_t wide_right = (int64_t)(ZR_GAME_WIDTH + 2 * extend) * 16;
            const int64_t wide_margin = 16;

            /* A 3D draw that already spans the wide picture needs no scaling. */
            if (x0 <= wide_margin && x1 >= wide_right - wide_margin)
                return vertices;
        }
    }
    middle_x = left + (ZR_GAME_WIDTH / 2) * 16;
    k = (double)(ZR_GAME_WIDTH + 2 * extend) / ZR_GAME_WIDTH;
    for (i = 0; i < count; i++) {
        scaled[i] = vertices[i];
        scaled[i].x = (int32_t)(middle_x + (int64_t)llround((vertices[i].x - middle_x) * k));
        if (full_y)
            scaled[i].y = (int32_t)(middle_y + (int64_t)llround((vertices[i].y - middle_y) * k));
    }
    return scaled;
}

void x3_effect_draw(const ZrState *state, int kind, const Zr2dVertex *vertices, int count) {
    ZrFrame *frame = x3_frame_current();
    Zr2dVertex scaled[EFFECT_COVER_VERTICES];
    int i;

    if (!frame || count <= 0)
        return;
    vertices = effect_cover(frame, state, vertices, count, scaled);
    x3_frame_layer_begin(ZR_LAYER_EFFECTS);
    zr_2d_set_state(frame, state);
    switch (kind) {
    case X3_EFFECT_STRIP:
        if (count >= 3)
            zr_2d_strip(frame, vertices, count);
        break;
    case X3_EFFECT_FAN:
        if (count >= 3)
            zr_2d_fan(frame, vertices, count);
        break;
    case X3_EFFECT_LINE_STRIP:
        for (i = 0; i + 1 < count; i++)
            zr_2d_lines(frame, &vertices[i], 2);
        break;
    case X3_EFFECT_TRIANGLES: zr_2d_triangles(frame, vertices, count - count % 3); break;
    default: break;
    }
    x3_frame_layer_end();
}
