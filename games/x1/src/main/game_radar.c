#include "common.h"
#include "shared.h"
#include "main/act_1.h"
#include "main/enemy_1.h"
#include "main/game_loop_state.h"
#include "main/game_radar.h"
#include "main/save_block.h"
#include "main/step_loop.h"
#include "main/twsys_init.h"
#include "main/xgl_thread.h"
#include "main/xgl_2.h"
#include "x1_boot.h"
#include "x1_field_screens.h"
#include "x1_nml.h"
#include "x1_minimap.h"
#include "zohar/zlog.h"
#include "x1_frame.h"

#define TWO_PI (6.2831854820251465f)
#define ACTOR_ANGLE_MAX (6.2831854820251465f)
#define ACTOR_ANGLE_MIN (-6.2831854820251465f)

/* Radar: markers for the first RADAR_ACTOR_COUNT actors are placed with
 * RADAR_WORLD_SCALE units per world unit, and only shown within
 * RADAR_RANGE_X / RADAR_RANGE_Z of the player. radarRate is the fade
 * alpha, 0..RADAR_RATE_MAX; the ping ring is drawn as RADAR_PING_SEGMENTS
 * quads and grows RADAR_PING_RING_WIDTH wide. */
#define RADAR_ACTOR_COUNT 64
#define RADAR_RATE_MAX 128
#define RADAR_WORLD_SCALE 64.0f
#define RADAR_RANGE_X 0x380
#define RADAR_RANGE_Z 0x300
#define RADAR_PING_SEGMENTS 24
#define RADAR_PING_VERTICES ((RADAR_PING_SEGMENTS + 1) * 2)
#define RADAR_PING_RING_WIDTH 16
#define RADAR_MARKER_ALPHA 0x80
#define RADAR_SPRITE_COUNT 3
/* The game loop flag that shows the radar, and the one that stops its ping. */
#define RADAR_GAME_FLAG_SHOWN 0x80000
#define RADAR_GAME_FLAG_PING_STOPPED 1
/* The queue of the model library the radar is drawn in (direct data of mode 5). */
#define RADAR_DIRECT_MODE 5

/* The window of the radar texture the sprites sample: 8-bit indices from the set's first
 * block, 1024 texels wide, through the palette at block 0x338 (the grid) or 0x33C (the side
 * bars), counted from where the set was loaded. */
#define RADAR_TEXTURE_BUFFER_WIDTH 16
#define RADAR_PALETTE_GRID 0x338
#define RADAR_PALETTE_BARS 0x33C

/* What GameRadarDraw takes: the radar's position in pixels, its depth, and the color of the
 * picture (the alpha is scaled by the fade). */
typedef struct RadarOrigin RadarOrigin;

/* One sprite of the radar picture: corners in the drawing space and texels, both with 4
 * fraction bits. */
typedef struct RadarSprite {
    int x0, y0, x1, y1;
    int u0, v0, u1, v1;
    int palette;
} RadarSprite;

/* One marker: a triangle in the drawing space. */
typedef struct RadarMarker {
    int x[3];
    int y[3];
    u32 depth;
    u32 rgba;
} RadarMarker;

/*
 * What one frame of the radar draws, in the order the original queued it as direct data of
 * the model library: the picture, the ping ring and the markers. Built in the frame's memory
 * when GameRadarDraw runs and drawn when the library flushes the frame.
 */
typedef struct RadarDrawRecord {
    RadarSprite sprites[RADAR_SPRITE_COUNT];
    u32 sprite_depth;
    u32 sprite_rgba;
    int ping_x[RADAR_PING_VERTICES];
    int ping_y[RADAR_PING_VERTICES];
    u32 ping_rgba[RADAR_PING_VERTICES];
    u32 ping_depth;
    int scissor[4]; /* x0, x1, y0, y1 in pixels, inclusive */
    int minimap;
    MinimapView view;
    int marker_count;
    RadarMarker markers[RADAR_ACTOR_COUNT + 1];
} RadarDrawRecord;

extern Actor x1_actor[ACTOR_COUNT];
extern EnemyWorkEntry x1_enepc[ENEMY_COUNT];

/* The port's form of direct data (main/nml_model_set.c). */
extern void x1_nmlModelDirectDraw(int mode, void (*draw)(void *user), void *user);

static void DrawActorPoint(RadarDrawRecord *record, float angle, int *position, u32 *color);
static void DrawRadarPing(RadarDrawRecord *record, int *);
static void DrawRadarInfo(RadarDrawRecord *record, const RadarOrigin *origin, const Actor *player);

static const char radarTexturePath[32] = "data\\yajima\\cf_rader00.xtx";

/* The twin of the radar texture. The original read the set into the free memory behind
 * WorkEnd and uploaded it with each frame. */
static X1TextureSet *radarImage;

static u8 radarRate;
/* 0 while the radar is drawn again for a frame that starts no logic frame. */
static int radarAdvance = 1;
static RadarOrigin radarOrigin;
static int radarDrawn;   /* the last logic frame drew the radar */
static int radarMinimap; /* an enabled mod requests the field minimap */

static u8 ping;

/* What a logic frame's call drew before, for the frames between logic frames: the fade before
 * its step, the ring radius drawn by the call before, and the color cycle step the call before
 * drew. The shown values are those at the part of the logic frame that the picture reached. */
static int radarRateFrom;
static int pingFrom;
static int pingDrawn;
static int radarShownRate;
static int radarShownPing;
static u32 cycleShown;

/*
 * The picture of the radar texture through one palette: the window of the set's first block,
 * 1024 texels wide with 8-bit indices, that the twin of cf_rader00.xtx holds once for each of
 * the two palettes. Null without the twin, which is logged once.
 */
static ZrImage *RadarTexture(int palette, int *width, int *height) {
    static int noted;
    ZrImage *image = x1_texture_set_image_palette(radarImage, 0, RADAR_TEXTURE_BUFFER_WIDTH, X1_TEXTURE_FORMAT_INDEX_8,
                                                  (unsigned int)palette, width, height);

    if (image == 0 && radarImage != 0 && !noted) {
        noted = 1;
        zlog_write(zlog_channel("x1"), ZLOG_WARN,
                   "the twin of data\\yajima\\cf_rader00.xtx has no window with palette 0x%x: the radar picture is "
                   "not drawn (the render pack is older than the game)",
                   palette);
    }
    return image;
}

static void RadarDrawActorMarkers(ZrFrame *frame, const RadarDrawRecord *record) {
    for (int i = 0; i < record->marker_count; i++) {
        const RadarMarker *marker = &record->markers[i];
        Zr2dVertex vertices[3];
        for (int corner = 0; corner < 3; corner++) {
            x1_screen_vertex(&vertices[corner], marker->x[corner], marker->y[corner], marker->depth, marker->rgba, 0.0f,
                             0.0f);
        }
        zr_2d_triangles(frame, vertices, 3);
    }
}

/*
 * Draws a frame's radar: the three sprites of the picture with blending, the ping ring as a
 * strip with alpha fading outward, cut to the inside of the picture, and the markers as flat
 * triangles. Everything is blended by its alpha with the depth test "greater".
 *
 * The original asked for smoothed edges of the markers, which the render services do not
 * offer.
 */
static void RadarDrawOriginal(ZrFrame *frame, const RadarDrawRecord *record) {
    Zr2dVertex vertices[RADAR_PING_VERTICES];
    ZrState state;
    ZrImage *image;
    int width;
    int height;
    int i;

    zr_state_default(&state);
    state.blend = ZR_BLEND_NORMAL;
    state.depth_test = ZR_DEPTH_GREATER;
    state.depth_write = 1;
    for (i = 0; i < RADAR_SPRITE_COUNT; i++) {
        const RadarSprite *sprite = &record->sprites[i];
        image = RadarTexture(sprite->palette, &width, &height);
        if (image == 0) {
            continue;
        }
        state.texture.kind = ZR_TEXTURE_IMAGE;
        state.texture.image = image;
        state.texture_function = ZR_TFX_MODULATE;
        state.texture_alpha = 1;
        state.filter_linear = 0;
        state.clamp_u = 0;
        state.clamp_v = 0;
        zr_2d_set_state(frame, &state);
        x1_screen_vertex(&vertices[0], sprite->x0, sprite->y0, record->sprite_depth, record->sprite_rgba,
                         (float)sprite->u0 / (float)(width * 16), (float)sprite->v0 / (float)(height * 16));
        x1_screen_vertex(&vertices[1], sprite->x1, sprite->y1, record->sprite_depth, record->sprite_rgba,
                         (float)sprite->u1 / (float)(width * 16), (float)sprite->v1 / (float)(height * 16));
        zr_2d_sprite(frame, vertices);
    }

    /* The ping ring inside the scissor rectangle. */
    zr_state_default(&state);
    state.blend = ZR_BLEND_NORMAL;
    state.depth_test = ZR_DEPTH_GREATER;
    state.depth_write = 1;
    state.scissor_enable = 1;
    state.scissor[0] = record->scissor[0];
    state.scissor[1] = record->scissor[2];
    state.scissor[2] = record->scissor[1] - record->scissor[0] + 1;
    state.scissor[3] = record->scissor[3] - record->scissor[2] + 1;
    zr_2d_set_state(frame, &state);
    for (i = 0; i < RADAR_PING_VERTICES; i++) {
        x1_screen_vertex(&vertices[i], record->ping_x[i], record->ping_y[i], record->ping_depth, record->ping_rgba[i],
                         0.0f, 0.0f);
    }
    zr_2d_strip(frame, vertices, RADAR_PING_VERTICES);

    /* The markers, without the scissor. */
    state.scissor_enable = 0;
    zr_2d_set_state(frame, &state);
    RadarDrawActorMarkers(frame, record);
}

/* The radar is interface, drawn at its place inside the model library's flush, before the world
 * effects. */
static void RadarDraw(void *user) {
    const RadarDrawRecord *record = user;
    ZrFrame *frame = x1_screen_frame();

    if (frame == 0) {
        return;
    }
    x1_frame_layer_begin(ZR_LAYER_INTERFACE);
    /* The radar sits at the right edge of the picture: its sprites, ring, scissor and markers
     * keep their distance to it. */
    x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
    if (record->minimap) {
        x1_minimap_draw(frame, &record->view, record->sprite_depth);
        RadarDrawActorMarkers(frame, record);
    } else {
        RadarDrawOriginal(frame, record);
    }
    x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
    x1_frame_layer_end();
}

/*
 * Draws the radar overlay. `rate` fades out while the radar is hidden (a save
 * flag or a GameLoopState bit is clear, or a window is active) and fades in
 * otherwise; nothing is drawn once it reaches zero.
 */
void x1_GameRadarDrawAgain(void) {
    if (radarDrawn) {
        RadarOrigin origin = radarOrigin;

        radarAdvance = 0;
        x1_GameRadarDraw(&origin);
        radarAdvance = 1;
    }
}

void x1_GameRadarLogicFrame(void) {
    radarDrawn = 0;
}

void x1_GameRadarDraw(RadarOrigin *origin) {
    RadarDrawRecord *record;
    const Actor *player = x1_GameLoopState.controlled_actor;
    int xOrigin;
    int yOrigin;

    /* The fade and the ring advance once per logic frame. A frame that starts none draws the
     * radar as the last logic frame left it. */
    const float reached = x1_StepPhase + x1_Step.dt;

    radarOrigin = *origin;
    radarDrawn = 1;
    if (player == 0) {
        return;
    }
    if (radarAdvance) {
        radarRateFrom = radarRate;
    }
    if (!radarAdvance) {
        if (!radarRate)
            return;
    } else if (!x1_SaveData[X1_SAVE_RADAR] || !(x1_GameLoopState.flags & RADAR_GAME_FLAG_SHOWN) ||
               x1_WIN_checkActiveWindow()) {
        if (!radarRate)
            return;
        radarRate >>= 1;
    } else {
        int difference = RADAR_RATE_MAX - radarRate;
        if (difference >= 8)
            difference >>= 1;
        radarRate += difference;
    }
    record = x1_nml_frame_alloc(sizeof(*record));
    if (record == 0) {
        return;
    }
    memset(record, 0, sizeof(*record));
    radarShownRate = x1_StepBetween(radarRateFrom, radarRate, reached);
    cycleShown = (u32)x1_StepBetween(0, 0x10, reached) - 0x10;
    record->sprite_depth = origin->depth;
    if (radarMinimap) {
        record->minimap = 1;
        record->view = (MinimapView){player->data_header, player->position.x, player->position.y, player->position.z,
                                     (unsigned int)radarShownRate};
        DrawRadarInfo(record, origin, player);
        x1_nmlModelDirectDraw(RADAR_DIRECT_MODE, RadarDraw, record);
        return;
    }
    if (radarAdvance) {
        /* The ring is drawn at the radius of this call and moves on after the draw: it ends
         * the logic frame where the call before left off plus one step. */
        pingFrom = pingDrawn;
        pingDrawn = ping;
    }
    radarShownPing =
        (pingFrom <= pingDrawn || reached >= 1.0f) ? x1_StepBetween(pingFrom, pingDrawn, reached) : pingFrom;
    record->sprite_rgba = x1_screen_rgba(origin->red, origin->green, origin->blue, origin->alpha * radarShownRate >> 7);
    xOrigin = origin->x * 16;
    yOrigin = origin->y * 16;
    /* The grid in the middle, then the bars left and right of it. */
    record->sprites[0] = (RadarSprite){
        xOrigin + 0x7078, yOrigin + 0x7277, xOrigin + 0x7878, yOrigin + 0x7a77, 0, 0, 0x800, 0x800, RADAR_PALETTE_GRID};
    record->sprites[1] =
        (RadarSprite){xOrigin + 0x6ff8,  yOrigin + 0x71f7, xOrigin + 0x7078, yOrigin + 0x7af7, 0x800, 0, 0x880, 0x900,
                      RADAR_PALETTE_BARS};
    record->sprites[2] = (RadarSprite){
        xOrigin + 0x7878,  yOrigin + 0x71f7, xOrigin + 0x7878 + 128, yOrigin + 0x7af7, 0x880, 0, 0x900, 0x900,
        RADAR_PALETTE_BARS};
    DrawRadarPing(record, &origin->x);
    DrawRadarInfo(record, origin, player);
    x1_nmlModelDirectDraw(RADAR_DIRECT_MODE, RadarDraw, record);
}

/*
 * The expanding ping ring around the radar centre, then advances `ping`
 * by 8 unless the game loop's flag 1 is set.
 */
static void DrawRadarPing(RadarDrawRecord *record, int *origin) {
    int segment = 0;
    int xOrigin;
    int yOrigin;
    int vertex = 0;

    record->scissor[0] = origin[0] + 16;
    record->scissor[1] = origin[0] + 128;
    record->scissor[2] = origin[1] + 16;
    record->scissor[3] = origin[1] + 128;
    record->ping_depth = origin[2] + 1;
    xOrigin = origin[0] * 16 + 0x7478;
    yOrigin = origin[1] * 16 + 0x7677;
    do {
        float innerRadius = x1_I2F(radarShownPing) * 0.5f;
        float outerRadius = x1_I2F(radarShownPing + RADAR_PING_RING_WIDTH) * 0.5f;
        float angle = x1_I2F(segment) * TWO_PI / 24.0f;
        float sine;
        float cosine;
        innerRadius *= 16.0f;
        outerRadius *= 16.0f;
        segment++;
        sine = x1_xglSin(angle);
        cosine = x1_xglCos(angle);
        record->ping_x[vertex] = xOrigin + x1_F2I(sine * innerRadius);
        record->ping_y[vertex] = yOrigin + x1_F2I(cosine * innerRadius);
        record->ping_rgba[vertex] = x1_screen_rgba(96, 96, 128, 0);
        vertex++;
        record->ping_x[vertex] = xOrigin + x1_F2I(sine * outerRadius);
        record->ping_y[vertex] = yOrigin + x1_F2I(cosine * outerRadius);
        record->ping_rgba[vertex] = x1_screen_rgba(96, 96, 128, radarShownRate >> 1);
        vertex++;
    } while (segment < RADAR_PING_SEGMENTS + 1);
    if (radarAdvance && !(x1_GameLoopState.flags & RADAR_GAME_FLAG_PING_STOPPED))
        ping += 8;
}

/*
 * A marker for each live actor within the radar range of the player,
 * then the player's own red marker at the radar centre. Actors with an enemy
 * record (state_flags bit 0) are yellow, or red-cycling for action types 6
 * and 10; other actors are green.
 */
static void DrawRadarInfo(RadarDrawRecord *record, const RadarOrigin *origin, const Actor *player) {
    static u32 cnt;
    /* The step the last logic frame drew, which the frames after it show again. */
    static u32 cycleDrawn;

    u32 color[4];
    int point[4];
    Actor *current;
    int xOrigin;
    int yOrigin;
    int actorIndex;
    int xDistance;
    int yDistance;
    const int minimap = record->minimap;
    const float scale = minimap ? MINIMAP_WORLD_SCALE : RADAR_WORLD_SCALE;
    const int rangeX = minimap ? MINIMAP_MARKER_RANGE : RADAR_RANGE_X;
    const int rangeY = minimap ? MINIMAP_MARKER_RANGE : RADAR_RANGE_Z;
    const int actorDepth = origin->depth + (minimap ? 4 : 2);

    if (radarAdvance) {
        cycleDrawn = cnt;
    }
    xOrigin = minimap ? X1_SCREEN_ORIGIN_X + MINIMAP_CENTRE_X * 16 : origin->x * 16 + 0x7498;
    yOrigin = minimap ? X1_SCREEN_ORIGIN_Y + MINIMAP_CENTRE_Y * 16 : origin->y * 16 + 0x7680;
    /* Other actors inside the range box. */
    for (actorIndex = 0; actorIndex < RADAR_ACTOR_COUNT; actorIndex++) {
        current = &x1_actor[actorIndex];
        if (actorIndex == player->number || !x1_CheckActorExist(current) || (current->flags & 0x80)) {
            continue;
        }
        if (minimap && fabsf(current->position.y - player->position.y) > MINIMAP_HEIGHT_RANGE) {
            continue;
        }
        const float dx = (current->position.x - player->position.x) * scale;
        const float dz = (current->position.z - player->position.z) * scale;
        if (!(fabsf(dx) < rangeX + 1 && fabsf(dz) < rangeY + 1))
            continue;
        xDistance = (int)dx;
        yDistance = (int)dz;
        color[2] = 0;
        if (current->number < ENEMY_COUNT && (x1_enepc[current->number].state_flags & ENEMY_STATE_FLAG_ENCOUNTER)) {
            if (current->translate_y == UNDU_NO_HEIGHT) {
                continue;
            }
            const int action = x1_enepc[current->number].action;
            const int alert = action == 6 || action == 10;
            color[0] = alert ? (cycleDrawn + cycleShown) & 0xFF : 255;
            color[1] = alert ? 0 : 255;
        } else {
            color[0] = 0;
            color[1] = 255;
        }
        color[3] = RADAR_MARKER_ALPHA;
        point[0] = xOrigin + xDistance;
        point[1] = yOrigin + yDistance;
        point[2] = actorDepth;
        point[3] = 0;
        DrawActorPoint(record, current->rotation.y, point, color);
    }

    /* The player's own marker at the radar centre. */
    color[0] = 0xFF;
    color[1] = minimap ? 0xFF : 0;
    color[2] = minimap ? 0xFF : 0;
    color[3] = RADAR_MARKER_ALPHA;
    point[0] = xOrigin;
    point[1] = yOrigin;
    point[2] = actorDepth + 1;
    point[3] = 0;
    DrawActorPoint(record, player->rotation.y, point, color);
    /* The color cycle steps once per logic frame. */
    if (radarAdvance) {
        cnt = (cnt + 0x10) & 0xFF;
    }
}

/*
 * A triangle marker centred on `position`, pointing along `angle`, with
 * the RGBA words in `color`. Does nothing when `angle` is outside +/-2*pi.
 */
static void DrawActorPoint(RadarDrawRecord *record, float angle, int *position, u32 *color) {
    RadarMarker *marker;

    if (angle > ACTOR_ANGLE_MAX || angle < ACTOR_ANGLE_MIN) {
        return;
    }
    if (record->marker_count >= RADAR_ACTOR_COUNT + 1) {
        return;
    }
    marker = &record->markers[record->marker_count++];
    marker->rgba = x1_screen_rgba(color[0], color[1], color[2], color[3] * radarShownRate >> 7);

    position[0] -= x1_xglSin(angle) * 48.0f;
    position[1] -= x1_xglCos(angle) * 48.0f;

    marker->x[0] = position[0] + x1_xglSin(angle) * 128.0f;
    marker->y[0] = position[1] + x1_xglCos(angle) * 128.0f;
    marker->x[1] = position[0] + x1_xglCos(angle) * 48.0f;
    marker->y[1] = position[1] - x1_xglSin(angle) * 48.0f;
    marker->x[2] = position[0] - x1_xglCos(angle) * 48.0f;
    marker->y[2] = position[1] + x1_xglSin(angle) * 48.0f;
    marker->depth = position[2];
}

/* Returns nonzero when the actor is in use, not flagged 0x08, and has no parent. */
int x1_CheckActorExist(Actor *x1_actor) {
    if (x1_actor->inUseId <= 0) {
        return 0;
    }
    if (x1_actor->flags & 8) {
        return 0;
    }
    return x1_actor->parent == 0;
}

/* Reads the installed mods for this session and opens the original radar texture when in use. */
void x1_GameRadarInit(void) {
    radarMinimap = x1_minimap_enabled();
    if (!radarMinimap && radarImage == 0) {
        radarImage = x1_texture_set_open(radarTexturePath);
    }
    radarRate = 0;
}
