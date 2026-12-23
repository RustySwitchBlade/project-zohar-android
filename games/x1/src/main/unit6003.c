/* Map unit 0x6025, the monitor screen: a screen inside a map that shows the frames of a
 * texture sheet or plays a small movie.
 *
 * The original uploaded the sheet, or the movie's current picture, into texture memory and
 * drew a textured quad with its own drawing commands, queued as direct data of the model
 * library. The port draws the same quad through the 2D interface with a function queued in
 * the same place of the library's order (x1_nmlModelDirectDraw). A movie picture is the
 * runtime image of the movie (x1_movie.h). A sheet frame is the image of the texture set's
 * twin that has the window and the palette the original sampled. */
#include "common.h"
#include "shared.h"
#include "main/exm_2.h"
#include "main/xgl_1.h"
#include "main/xgl_studio.h"
#include "main/xgl_2.h"
#include "main/nml_model_set.h"
#include "main/res_get_path.h"
#include "nml_model_set.h"
#include "res_get_path.h"
#include "x1_battle_ui.h"
#include "x1_boot.h"
#include "x1_field_screens.h"
#include "x1_frame.h"
#include "x1_movie.h"
#include "x1_nml.h"
#include "engine/zgs_vec.h"

#define UNIT6003_FRAME_TYPE_ERROR_FORMAT "frame_type error(%d)\n"

/* JP: fm%04d を読み込みます\n
 * EN: Loading fm%04d\n */
#define UNIT6003_LOADING_FM_FORMAT "fm%04d \244\362\306\311\244\337\271\376\244\337\244\336\244\271\n"

/* JP: mvs%04d を読み込みます\n
 * EN: Loading mvs%04d\n */
#define UNIT6003_LOADING_MVS_FORMAT "mvs%04d \244\362\306\311\244\337\271\376\244\337\244\336\244\271\n"

#define UNIT6003_MOVIE_WORK_BROKEN_MESSAGE "movie work broken!\n"
#define UNIT6003_MOVIE_WORK_ADDRESS_FORMAT "%p->%p\n"

/* Which of the two texture-set headers of a movie (XglMovieWork.packetAddress) is which.
 * The first header built is the one of MOVIE_XTX_DATA. */
enum {
    MOVIE_NEXT_HEADER = 0,
    MOVIE_XTX_DATA = 1,
};

/*
 * The movie of a monitor: the work record of the picture stream player, with the loop set,
 * and the two texture-set headers that xglMovieMakeXtxHeader wrote for its pictures.
 *
 * The original allocated the record with room for two pictures, each behind its header,
 * decoded every picture into one of them (MOVIE_TRANS_MEMORY, bufferIndex chose which) and
 * uploaded the one that the header of bufferIndex described. The port's picture is the
 * movie's runtime image, so the record has no picture memory: its image addresses are null
 * and the player copies nothing. The headers stay, for the checks of x1_unit6003_update
 * and the upload records of nmlModelDirectSendXtx.
 */
typedef struct Unit6003Movie {
    XglMovieWork work;
    XglXtxHeader headers[2];
} Unit6003Movie;

/* The start of a resource that the unit loaded, for its signature. */
typedef struct Unit6003ResourceHeader {
    u32 signature;
} Unit6003ResourceHeader;

/* unit6003.frame_type: how the current frame is stored. */
enum {
    UNIT6003_FRAME_SHEET = 0, /* XTX texture sheet cut into frames */
    UNIT6003_FRAME_MOVIE = 1, /* IPUM movie decoded into XTX headers */
    UNIT6003_FRAME_NONE_LOADED = 0xff
};

/* Sheet frames are cut from a 512x448 texture, 128x112 per frame by default. */
#define UNIT6003_SHEET_WIDTH 0x200
#define UNIT6003_SHEET_HEIGHT 0x1c0
#define UNIT6003_DEFAULT_FRAME_WIDTH 0x80
#define UNIT6003_DEFAULT_FRAME_HEIGHT 0x70
#define UNIT6003_FADE_FRAMES 0x0f
#define UNIT6003_CAMERA_COUNT 8
#define UNIT6003_RES_TYPE_MVS 10
#define UNIT6003_RES_TYPE_FM 11
#define UNIT6003_SCREEN_CLIP_MASK 0xffff0000u
#define UNIT6003_COLOR_NEUTRAL 0x80
#define UNIT6003_DRAW_MODE_MONITOR 5
#define UNIT6003_DRAW_MODE_DEFAULT 1

/* The textures the quad sampled (TEX0 of the draw): a sheet was read as 8-bit indices from
 * the set's first block with a buffer width of 512 texels (8 units of 64) and a size of 512
 * by 512, through one of 32 palettes behind the picture, at block 0x380 of the set plus the
 * frame's entry of clut_1. A movie picture was read as 32-bit pixels from a 256 by 256
 * texture. Texture positions are fractions of those sizes. */
#define UNIT6003_SHEET_TEXTURE_SIZE 512.0f
#define UNIT6003_SHEET_BUFFER_WIDTH 8
#define UNIT6003_SHEET_PALETTE_BLOCK 0x380
#define UNIT6003_MOVIE_TEXTURE_SIZE 256.0f

enum {
    UNIT6003_RESOURCE_GROUP_FM = 10000,
    UNIT6003_RESOURCE_GROUP_MVS = 20000,
    UNIT6003_RESOURCE_GROUP_SIZE = 10000,
    UNIT6003_XTX_SIGNATURE = 0x00585458,
    UNIT6003_IPUM_SIGNATURE = 0x6d757069,
};

/* One corner of the quad as the original sent it: texture position times q, q, color,
 * and the screen position with 4 fraction bits and the depth. */
typedef struct Unit6003Corner {
    float texture_s;
    float texture_t;
    float texture_q;
    unsigned int red;
    unsigned int green;
    unsigned int blue;
    unsigned int alpha;
    int x;
    int y;
    int z;
} Unit6003Corner;

/* What the queued draw function draws at the flush: the quad's corners and its texture. */
typedef struct Unit6003Quad {
    Zr2dVertex vertices[4];
    ZrImage *image;
    /* The black sides of a quad that covers the original picture, on a wider picture. */
    Zr2dVertex sides[2][4];
    int has_sides;
} Unit6003Quad;

/* A quad covers the original picture when each of its edges lies within this many pixels of
 * the picture's edge or beyond it. */
#define UNIT6003_COVER_MARGIN 16

/* The placement of the quad: a rectangle in the unit's space or on the screen. */
typedef struct Unit6003Placement {
    float matrix[4][4];
    int screen_left;
    int screen_top;
    int screen_depth;
    int screen_width;
    int screen_height;
    int screen_coordinates;
    unsigned int alpha;
    float texture_left;
    float texture_top;
    float texture_width;
    float texture_height;
    float world_left;
    float world_top;
    float depth[2];
    float world_width;
    float world_height;
} Unit6003Placement;

extern void x1_MAP_updateUnitDefault(MapUnitRecord *unit);
extern float x1_xglRotTransPers(Vector4 *out, Matrix4 matrix, Vector4 *point, int camera_id);

/* The palette of each sheet frame, in blocks from the first palette. The palettes of the
 * frames follow the order of the blocks of the console's texture memory. The original read
 * past the table for a frame from 32 on, which no sheet has: the port wraps. */
static unsigned char clut_1[32] = {
    0x00, 0x04, 0x10, 0x14, 0x20, 0x24, 0x30, 0x34, 0x40, 0x44, 0x50, 0x54, 0x60, 0x64, 0x70, 0x74,
    0x08, 0x0c, 0x18, 0x1c, 0x28, 0x2c, 0x38, 0x3c, 0x48, 0x4c, 0x58, 0x5c, 0x68, 0x6c, 0x78, 0x7c,
};

/*
 * The quad at its place of the model library's flush. The original's drawing commands set
 * these registers and drew a triangle strip of the four corners, Gouraud shaded and
 * textured, with blending:
 *   TEX1  0x60: linear filtering for magnification and minification
 *   CLAMP 0: repeat in both directions. The texture of the original ran on beyond the
 *         picture into other memory. The image ends with the picture, so its edge texels
 *         are held instead.
 *   TEST  0x70000: no alpha test, no destination alpha test, depth test "greater"
 *   ALPHA 0x44: (Cs - Cd) * As + Cd
 *   TEX0: the texture of the frame, its alpha used (TCC 1), modulated by the vertex color
 * The other registers (the depth buffer mask, the frame mask, the scissor) were those of
 * the flush at this place, which x1_nmlModelDirectState gives.
 */
static void unit6003_emit(void *user) {
    const Unit6003Quad *quad = user;
    ZrFrame *frame = x1_frame_current();
    ZrState state;

    if (frame == 0 || quad->image == 0)
        return;
    x1_nmlModelDirectState(&state);
    state.blend = ZR_BLEND_NORMAL;
    state.alpha_test = ZR_ATEST_ALWAYS;
    state.mask_test = ZR_MASKTEST_NONE;
    state.depth_test = ZR_DEPTH_GREATER;
    state.texture_function = ZR_TFX_MODULATE;
    state.texture_alpha = 1;
    state.filter_linear = 1;
    state.clamp_u = 1;
    state.clamp_v = 1;
    state.fog = 0;
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = quad->image;
    zr_2d_set_state(frame, &state);
    zr_2d_strip(frame, quad->vertices, 4);
    if (quad->has_sides) {
        state.texture.kind = ZR_TEXTURE_NONE;
        state.texture.image = 0;
        zr_2d_set_state(frame, &state);
        zr_2d_strip(frame, quad->sides[0], 4);
        zr_2d_strip(frame, quad->sides[1], 4);
    }
}

/* Whether the corners cover the original picture, see UNIT6003_COVER_MARGIN. */
static int unit6003_covers_picture(const Unit6003Corner *corners) {
    const int margin = UNIT6003_COVER_MARGIN * 16;
    const int left = X1_SCREEN_ORIGIN_X + margin;
    const int right = X1_SCREEN_ORIGIN_X + ZR_GAME_WIDTH * 16 - margin;
    const int top = X1_SCREEN_ORIGIN_Y + margin;
    const int bottom = X1_SCREEN_ORIGIN_Y + ZR_GAME_HEIGHT * 16 - margin;

    return corners[0].x <= left && corners[2].x <= left && corners[1].x >= right && corners[3].x >= right &&
           corners[0].y <= top && corners[1].y <= top && corners[2].y >= bottom && corners[3].y >= bottom;
}

/*
 * The image that the frame is sampled from and the place of the image in the texture the
 * original sampled, in texels: the image covers the texels from (left, top) to (left + width,
 * top + height) of that texture, whatever the size of the image itself. Null when there is
 * none.
 */
static ZrImage *unit6003_frame_image(MapUnitRecord *unit, float *texture_size, int *left, int *top, int *width,
                                     int *height) {
    ZrImage *image = 0;

    *left = 0;
    *top = 0;
    switch (unit->unit6003.frame_type) {
    case UNIT6003_FRAME_SHEET:
        *texture_size = UNIT6003_SHEET_TEXTURE_SIZE;
        /* The pictures of the sheet are those of its twin, found by the file the slot was
         * read from. */
        image = x1_battle_ui_texture_of_path(x1_GameResourceName((int)unit->unit6003.resource_id), 0,
                                             UNIT6003_SHEET_BUFFER_WIDTH, X1_TEXTURE_FORMAT_INDEX_8,
                                             UNIT6003_SHEET_PALETTE_BLOCK + clut_1[unit->unit6003.frame_index % 32],
                                             left, top, width, height);
        break;
    case UNIT6003_FRAME_MOVIE: {
        const XglMovieWork *movie = &unit->unit6003.movie_work.movie->work;

        *texture_size = UNIT6003_MOVIE_TEXTURE_SIZE;
        image = x1_movie_image(movie);
        /* The picture lay at the top left of the texture, at the size the movie's header gives.
         * The image holds that whole picture, at that size or, for a mod's form of the movie
         * (x1_movie.h), at the form's own size: either shows whole over the quad's corners. */
        if (image != 0) {
            *width = movie->width;
            *height = movie->height;
        }
        break;
    }
    }
    return image;
}

/*
 * Draws one unit6003 frame as a quad with a neutral colour. The texture is
 * a sheet cell or the current movie frame. The corners are placed in world
 * or screen space, and the draw is skipped when a world corner is clipped.
 */
static void unit6003_draw(MapUnitRecord *unit) {
    Unit6003Placement placement;
    Unit6003Placement *scratch = &placement;
    Unit6003Corner corners[4];
    Unit6003Corner *vertex;
    Unit6003Quad *quad;
    int draw_mode = unit->monitor_priority == 0 ? UNIT6003_DRAW_MODE_MONITOR : UNIT6003_DRAW_MODE_DEFAULT;
    int camera_index;
    int corner;
    float texture_scale;
    float texture_size = 1.0f;
    int image_left;
    int image_top;
    int image_width = 0;
    int image_height = 0;
    int picture_shift;
    ZrImage *image;

    /* Send the sheet or the current movie frame's XTX data. */
    switch (unit->unit6003.frame_type) {
    case UNIT6003_FRAME_SHEET: x1_nmlModelDirectSendXtx(draw_mode, unit->unit6003.movie_work.resource); break;
    case UNIT6003_FRAME_MOVIE: {
        XglMovieWork *movie = &unit->unit6003.movie_work.movie->work;
        x1_nmlModelDirectSendXtx(draw_mode, movie->packetAddress[movie->bufferIndex]);
        break;
    }
    default: printf(UNIT6003_FRAME_TYPE_ERROR_FORMAT, unit->unit6003.frame_type); break;
    }

    /* The texture of the frame (the original's texture register word of the draw). */
    image = unit6003_frame_image(unit, &texture_size, &image_left, &image_top, &image_width, &image_height);
    vertex = corners;
    for (camera_index = 0; camera_index < UNIT6003_CAMERA_COUNT; ++camera_index) {
        if (x1_xglStudioGetCamera2(camera_index)->active != 0)
            break;
    }

    /* Texture rectangle of the frame inside its texture, as fractions. */
    switch (unit->unit6003.frame_type) {
    case UNIT6003_FRAME_SHEET:
        texture_scale = 1.0f / 512.0f;
        scratch->texture_left =
            x1_I2F((unit->unit6003.frame_index % unit->unit6003.frames_per_row) * unit->unit6003.texture_width) / 512.0f;
        scratch->texture_top =
            x1_I2F((unit->unit6003.frame_index / unit->unit6003.frames_per_row) * unit->unit6003.texture_height) / 512.0f;
        scratch->texture_width = x1_I2F(unit->unit6003.texture_width) * texture_scale;
        scratch->texture_height = x1_I2F(unit->unit6003.texture_height) * texture_scale;
        break;
    case UNIT6003_FRAME_MOVIE:
        scratch->texture_left = 0.0f;
        scratch->texture_top = 0.0f;
        texture_scale = 1.0f / 256.0f;
        scratch->texture_width = x1_I2F(unit->unit6003.texture_width) * texture_scale;
        scratch->texture_height = x1_I2F(unit->unit6003.texture_height) * texture_scale;
        break;
    }

    /* Placement: world-space rectangle, or screen rectangle when use_screen_coordinates is set. */
    scratch->screen_coordinates = unit->unit6003.use_screen_coordinates;
    scratch->alpha = unit->unit6003.alpha;
    if (scratch->screen_coordinates == 0) {
        scratch->world_left = unit->unit6003.left.world - unit->unit6003.width.world * 0.5f;
        scratch->world_top = unit->unit6003.top.world + unit->unit6003.height.world * 0.5f;
        scratch->depth[0] = unit->unit6003.top_depth;
        scratch->depth[1] = unit->unit6003.bottom_depth;
        scratch->world_width = unit->unit6003.width.world;
        scratch->world_height = unit->unit6003.height.world;
    } else {
        scratch->screen_left = unit->unit6003.left.screen * 16 + 0x6ff8;
        {
            int top = unit->unit6003.top.screen;
            scratch->screen_depth = -1;
            scratch->screen_top = top * 16 + 0x71f8;
        }
        scratch->screen_width = unit->unit6003.width.screen * 16;
        scratch->screen_height = unit->unit6003.height.screen * 16;
    }
    x1_xglMatrixStackSave(scratch->matrix);

    /* Transform the four corners of the quad. */
    for (corner = 0; corner < 4; ++corner, ++vertex) {
        int right = corner & 1;
        int bottom;
        float perspective;

        if (scratch->screen_coordinates == 0) {
            Vector4 position;
            Vector4 projected;
            ZgsVecScreenPoint screen;

            position.x = scratch->world_left + (right != 0 ? scratch->world_width : 0.0f);
            bottom = corner & 2;
            position.y = scratch->world_top - (bottom != 0 ? scratch->world_height : 0.0f);
            position.z = scratch->depth[bottom >> 1];
            position.w = 1.0f;
            perspective = x1_xglRotTransPers(&projected, scratch->matrix, &position, camera_index);
            /* The projected point holds x, y and z as integers. */
            __builtin_memcpy(&screen, &projected, sizeof(screen));
            vertex->x = screen.x;
            vertex->y = screen.y;
            vertex->z = screen.z;
            if (((unsigned int)vertex->x & UNIT6003_SCREEN_CLIP_MASK) != 0 ||
                ((unsigned int)vertex->y & UNIT6003_SCREEN_CLIP_MASK) != 0 || vertex->z < 0)
                return;
        } else {
            vertex->x = scratch->screen_left + (right != 0 ? scratch->screen_width : 0);
            vertex->y = scratch->screen_top + ((corner & 2) != 0 ? scratch->screen_height : 0);
            perspective = 1.0f;
            vertex->z = scratch->screen_depth;
        }
        vertex->texture_s = (scratch->texture_left + (right != 0 ? scratch->texture_width : 0.0f)) * perspective;
        vertex->texture_t = (scratch->texture_top + ((corner & 2) != 0 ? scratch->texture_height : 0.0f)) * perspective;
        vertex->red = UNIT6003_COLOR_NEUTRAL;
        vertex->green = UNIT6003_COLOR_NEUTRAL;
        vertex->blue = UNIT6003_COLOR_NEUTRAL;
        vertex->texture_q = perspective;
        vertex->alpha = scratch->alpha;
    }

    /* The quad for the flush, in frame memory: several monitors are drawn in a frame, and
     * the original copied its drawing commands for each (an odd mode). A frame without
     * an image is not drawn. */
    if (image == 0 || image_width <= 0 || image_height <= 0)
        return;
    quad = x1_nml_frame_alloc(sizeof(*quad));
    if (quad == 0)
        return;
    __builtin_memset(quad, 0, sizeof(*quad));
    quad->image = image;
    /* The corners are those of the original picture, which lies in the middle of a wider one.
     * The state of the flush counts from the wide picture's left edge. */
    picture_shift = x1_frame_picture_extend() * 16;
    quad->has_sides = picture_shift != 0 && unit6003_covers_picture(corners);
    if (quad->has_sides) {
        /* A picture made to fill the screen (a memory shown over the scene) cannot grow: its
         * sides are black, with the picture's own alpha and depth. */
        const uint32_t black = x1_screen_rgba(0, 0, 0, corners[0].alpha);
        int side;

        for (side = 0; side < 2; ++side) {
            const int left = side == 0 ? 0 : picture_shift + ZR_GAME_WIDTH * 16;

            for (corner = 0; corner < 4; ++corner)
                x1_screen_vertex_local(&quad->sides[side][corner], left + ((corner & 1) != 0 ? picture_shift : 0),
                                       (corner & 2) != 0 ? ZR_GAME_HEIGHT * 16 : 0, (uint32_t)corners[corner].z, black,
                                       0.0f, 0.0f);
        }
    }
    for (corner = 0; corner < 4; ++corner) {
        Zr2dVertex *out = &quad->vertices[corner];
        const Unit6003Corner *in = &corners[corner];
        /* The texture position of the original, as a texel of its texture, then as a
         * fraction of the image. */
        float u = zgs_console_div(in->texture_s, in->texture_q) * texture_size;
        float v = zgs_console_div(in->texture_t, in->texture_q) * texture_size;

        x1_screen_vertex(out, in->x + picture_shift, in->y, (uint32_t)in->z,
                         x1_screen_rgba(in->red, in->green, in->blue, in->alpha), (u - (float)image_left) / (float)image_width,
                         (v - (float)image_top) / (float)image_height);
        out->q = in->texture_q;
    }
    x1_nmlModelDirectDraw(draw_mode, unit6003_emit, quad);
}

/*
 * Allocates a movie work over source_data, opens it and builds its two XTX
 * headers. The movie loops.
 *
 * The original allocated 0xd0 bytes first, learned the picture size from the opened
 * movie and grew the block in place to hold the headers and the pictures. The port's
 * record has a fixed size, see Unit6003Movie.
 */
static Unit6003Movie *movie_work_setup(void *source_data, int source_size) {
    Unit6003Movie *movie;
    XglMovieWork *info;

    movie = x1_GameResourceAlloc(sizeof(Unit6003Movie));
    if (movie == 0)
        return 0;
    __builtin_memset(movie, 0, sizeof(*movie));
    info = &movie->work;
    x1_xglMovieInfoInit(info);
    info->loop = 1;
    info->source = source_data;
    info->sourceSize = source_size;
    x1_xglMovieOpen(info, 0);
    info->packetAddress[MOVIE_XTX_DATA] = &movie->headers[0];
    x1_xglMovieMakeXtxHeader(info, &movie->headers[0]);
    info->packetAddress[MOVIE_NEXT_HEADER] = &movie->headers[1];
    x1_xglMovieMakeXtxHeader(info, &movie->headers[1]);
    return movie;
}

/* Nonzero when the texture-set header starts with the XTX signature. */
static int movie_header_ok(const void *header) {
    return header != 0 && (u32)((const XglXtxHeader *)header)->identity == UNIT6003_XTX_SIGNATURE;
}

/*
 * Runs the unit6003 state machine for one frame. The first step loads the
 * resource and sets its frame type (sheet or movie). Then the unit fades in
 * and out with its signal, and the frame index advances after frame_delay ticks.
 */
void x1_unit6003_update(MapUnitRecord *unit) {
    switch (unit->actionSub) {
    case 0: {
        u32 resource_index = unit->unit6003.resource_id;
        Unit6003MovieSource source;

        if (resource_index - UNIT6003_RESOURCE_GROUP_FM < UNIT6003_RESOURCE_GROUP_SIZE) {
            unsigned int resource_file_id = resource_index % UNIT6003_RESOURCE_GROUP_SIZE;
            printf(UNIT6003_LOADING_FM_FORMAT, resource_file_id);
            resource_index =
                x1_GameResourceGetIndex(x1_RES_loadFile(-1, UNIT6003_RES_TYPE_FM, resource_file_id, 0));
            unit->unit6003.resource_id = resource_index;
        } else if (resource_index - UNIT6003_RESOURCE_GROUP_MVS < UNIT6003_RESOURCE_GROUP_SIZE) {
            unsigned int resource_file_id = resource_index % UNIT6003_RESOURCE_GROUP_SIZE;
            printf(UNIT6003_LOADING_MVS_FORMAT, resource_file_id);
            resource_index =
                x1_GameResourceGetIndex(x1_RES_loadFile(-1, UNIT6003_RES_TYPE_MVS, resource_file_id, 0));
            unit->unit6003.resource_id = resource_index;
        }

        unit->actionSub = 1;
        unit->flags |= 4;
        unit->draw = 0;
        unit->unit6003.frame_index = 0;
        unit->unit6003.frame_timer = 0;
        if (unit->unit6003.playback_direction < 0)
            unit->unit6003.frame_delay = -unit->unit6003.playback_direction;
        else
            unit->unit6003.frame_delay = unit->unit6003.playback_direction;

        /* A file that could not be loaded leaves -1 here. The original then read the word in
         * front of the table, which the port does not: such a unit has nothing to show. */
        source.resource = 0;
        if (unit->unit6003.resource_id < GAME_RESOURCE_COUNT)
            source.resource = (Unit6003ResourceHeader *)x1_GameResource[unit->unit6003.resource_id].address;
        unit->unit6003.frame_type = UNIT6003_FRAME_NONE_LOADED;
        if (source.resource != 0) {
            if (source.resource->signature == UNIT6003_XTX_SIGNATURE) {
                if (unit->unit6003.texture_width == 0)
                    unit->unit6003.texture_width = UNIT6003_DEFAULT_FRAME_WIDTH;
                if (unit->unit6003.texture_height == 0)
                    unit->unit6003.texture_height = UNIT6003_DEFAULT_FRAME_HEIGHT;
                unit->unit6003.frames_per_row = UNIT6003_SHEET_WIDTH / unit->unit6003.texture_width;
                unit->unit6003.frames_per_column = UNIT6003_SHEET_HEIGHT / unit->unit6003.texture_height;
                unit->unit6003.frame_type = UNIT6003_FRAME_SHEET;
            } else if (source.resource->signature == UNIT6003_IPUM_SIGNATURE) {
                u32 played;
                Unit6003Movie *movie_work;

                movie_work = movie_work_setup(source.resource, x1_GameResource[unit->unit6003.resource_id].size);
                if (movie_work != 0) {
                    played = 0;
                    unit->unit6003.texture_width = movie_work->work.width;
                    unit->unit6003.texture_height = movie_work->work.height;
                    do {
                        played += 1;
                        x1_xglMoviePlay(&movie_work->work);
                    } while (played <= unit->unit6003.movie_advance_count);
                    unit->unit6003.movie_advance_count = 0;
                    unit->unit6003.frame_type = UNIT6003_FRAME_MOVIE;
                    unit->unit6003.frame_count = movie_work->work.frameCount;
                }
                source.movie = movie_work;
            }
        }
        unit->unit6003.movie_work = source;
    }
        /* fall through */
    /* Idle until the signal arrives, then fade in while drawing. */
    case 1:
        if (unit->signal != 0) {
            unit->actionSub = 2;
            unit->sequenceNo = UNIT6003_FADE_FRAMES;
            unit->draw = unit6003_draw;
        case 2:
            if (unit->sequenceNo == 0) {
                unit->actionSub = 3;
            case 3:
                if (unit->signal == 0) {
                    unit->actionSub = 4;
                    unit->sequenceNo = UNIT6003_FADE_FRAMES;
                }
            } else {
                unit->sequenceNo = unit->sequenceNo - 1;
            }
        }
        break;
    /* Fade out, then stop drawing and return to the idle state. */
    case 4:
        if (unit->sequenceNo != 0) {
            unit->sequenceNo = unit->sequenceNo - 1;
            break;
        }
        unit->draw = 0;
        unit->actionSub = 1;
        break;
    }

    /* Rebuild the movie work when its source or XTX headers no longer match. */
    if (unit->unit6003.frame_type == UNIT6003_FRAME_MOVIE) {
        Unit6003Movie *movie_work = unit->unit6003.movie_work.movie;

        if (x1_GameResourceGetIndex(movie_work) == -1 ||
            movie_work->work.source != (void *)x1_GameResource[unit->unit6003.resource_id].address ||
            !movie_header_ok(movie_work->work.packetAddress[MOVIE_NEXT_HEADER]) ||
            !movie_header_ok(movie_work->work.packetAddress[MOVIE_XTX_DATA])) {
            Unit6003Movie *repaired_work;

            printf(UNIT6003_MOVIE_WORK_BROKEN_MESSAGE);
            /* The old record's movie reads memory that may be gone: it is closed by its
             * address, which is all that is read of it. */
            x1_xglMovieClose(&movie_work->work);
            repaired_work = movie_work_setup(x1_GameResource[unit->unit6003.resource_id].address,
                                             x1_GameResource[unit->unit6003.resource_id].size);
            printf(UNIT6003_MOVIE_WORK_ADDRESS_FORMAT, (void *)movie_work, (void *)repaired_work);
            unit->unit6003.movie_work.movie = repaired_work;
            if (repaired_work == 0)
                unit->unit6003.frame_type = UNIT6003_FRAME_NONE_LOADED;
        }
    }

    if (unit->signal != 0) {
        unsigned int frame_timer = unit->unit6003.frame_timer + 1;

        unit->unit6003.frame_timer = frame_timer;
        if ((u8)frame_timer >= unit->unit6003.frame_delay) {
            unit->unit6003.frame_timer = 0;
            switch (unit->unit6003.frame_type) {
            case UNIT6003_FRAME_SHEET: {
                unit->unit6003.frame_index++;
                if (unit->unit6003.frame_index > unit->unit6003.frame_count) {
                    if (unit->unit6003.playback_direction < 0)
                        unit->unit6003.frame_index = 0;
                    else
                        unit->unit6003.frame_index = unit->unit6003.frame_count;
                }
                break;
            }
            case UNIT6003_FRAME_MOVIE: {
                XglMovieWork *movie_work = &unit->unit6003.movie_work.movie->work;

                if (unit->unit6003.movie_advance_count == 0) {
                    if (x1_xglMoviePlay(movie_work) != 0) {
                        if (unit->unit6003.playback_direction >= 0)
                            unit->unit6003.movie_advance_count = 1;
                    }
                    unit->unit6003.frame_index = (u8)movie_work->currentFrame;
                }
                break;
            }
            }
        }
    }

    x1_MAP_updateUnitDefault(unit);
}
