#include "common.h"
#include "shared.h"
#include "quadword.h"
#include "vu0_macro.h"
#include "main/act_3.h"
#include "main/xgl_camera.h"
#include "main/gr_screen.h"
#include "main/nml_model_set.h"
#include "main/pxy_packet_state.h"
#include "main/xenoActor.h"
#include "main/xgl_studio.h"
#include "main/ytachi_test.h"

#include "main/xgl_2.h"
#include "x2_draw.h"
#include "x2_frame.h"
#include "x2_nml.h"
#include "zohar/zr.h"

#include <string.h>

/*
 * The shadows of the actors.
 *
 * The shadow pass (XenoActorDisp) calls ACT_DrawShadowBegin, then ACT_DrawShadow for every actor, then
 * ACT_DrawShadowEnd. The original projected the shadow's points on the main processor and queued small drawing command
 * blocks with nmlModelDirectSend (key 8: the model library's direct packets of the main pass), which the flush sent
 * after the opaque models of the main camera. Here the points are projected the same way and copied with what their
 * draw needs into the library's frame memory, and a draw function is queued in their place (x2_nmlModelDirectDraw).
 * The flush calls it at the same place, and it draws with the 2D interface of the render services, as Episode I's
 * shadows do (games/x1/src/main/act_3.c).
 *
 * The projected points are in the original's drawing coordinates: x and y with four fraction bits in the area of 4096
 * units centred on 2048, and 24 bits of depth with larger values nearer.
 *
 * The circle and Zelda shadows are fans of black whose alpha falls to 0 at the rim, blended (Cs - Cd) * As + Cd with
 * the depth test "greater or equal" and without depth writes (the original's alpha test "never" failing to the frame
 * only).
 *
 * The drop shadows (kinds 6 and 7) are shadow volumes drawn on the picture's alpha byte, as in Episode I. The render
 * services keep its top bit as the mask and the rest in the picture's alpha:
 * ACT_DrawShadowBegin: a sprite over the picture with the depth test "greater" at depth 0xF00000 that writes only
 * alpha 0x80 (FBMSK 0x00FFFFFF), so the mask is set where the scene is not nearer.
 * Per volume segment, with the depth test "greater":
 * 1. Back quads, only the alpha's top bit written (FBMSK 0x7FFFFFFF), alpha 0: clear the mask where the back of the
 *    volume is in front of the scene.
 * 2. A texture flush, then the front quads textured with the picture itself (the display buffer, 512 by 512, its alpha
 *    used, modulated by black with the shadow strength A as alpha), blended (Cs - Cd) * A / 128 + Cd, so every channel
 *    becomes Cd * (128 - A) / 128, with the alpha test "equal" to A: a pixel is darkened where the scene lies inside the
 *    volume and its alpha is still the 0x80 the begin wrote. The port takes the picture as a capture at the flush and
 *    tests the top bit with the mask and the rest with the capture's alpha.
 * 3. The back quads again with alpha 0x80: set the mask again where the back is in front.
 */
/* Each source point contributes three words to the rear-shadow packet. */
typedef struct {
    int x;
    int y;
    int z;
} DropShadowSourcePoint;

typedef struct {
    DropShadowSourcePoint *points[4];
} DropShadowBackEntry;

/* A projected point as the shadow packets used it: GS x, y and z, and in w the ADC flag (0x8000: the vertex is
 * placed but draws no primitive). */
typedef struct {
    u32 x;
    u32 y;
    int z;
    u32 w;
} DropShadowPacketPoint;

typedef struct {
    DropShadowSourcePoint point;
    u32 valid;
} DropShadowSourceVertex;

/* The projected vertices of a shadow: xglRotTransPersN stores them as screen vectors, then the draw code
   reads the point and keeps the valid flag in the fourth word. */
typedef union {
    ScreenVector4 screen[128];
    DropShadowSourceVertex vertices[128];
} DropShadowProjection;

/* A textured drop-shadow vertex: the ST texture coordinates and the point. */
typedef struct {
    float s;
    float t;
    DropShadowPacketPoint point;
} DropShadowTexturedPoint;

typedef struct {
    Matrix4 elements;
} ActShadowMatrix;

/* An actor shadow matrix, also viewed as the xgl Matrix union the matrix helpers take. */
typedef union {
    ActShadowMatrix shadow;
    Matrix matrix;
} ActShadowMatrixView;

typedef struct {
    Vector4Elements temporary; /* built as four floats, passed to the Vector4 helpers as a whole */
    Vector4 outer_offset;
    Vector4 inner_offset;
    Vector4 axial_offset;
    Vector4 perpendicular;
    ActShadowMatrix model;
    ActShadowMatrix flatten;
    ActShadowMatrixView translated_end;
    ActShadowMatrix first_world;
    ActShadowMatrix second_world;
    Vector4 vertices[128];
    DropShadowProjection projection;
    u8 back_shadow_status[16];
    DropShadowBackEntry back_shadow_entries[16];
    u8 camera_index;
    u8 alpha;
    /* The display buffer frame (displayBase | 0x80000) the quads of the drop shadows are drawn to. */
    u32 frame;
} ActDropShadowWorkspace;

/* A projected shadow point: the screen vector xglRotTransPersN stores, read back as the packet point. */
typedef union {
    DropShadowPacketPoint value;
    ScreenVector4 screen;
} ActZeldaShadowPoint;

/* The RGBAQ colour of a shadow vertex. */
typedef struct {
    u32 red;
    u32 green;
    u32 blue;
    u32 alpha;
} ActZeldaShadowColor;

typedef struct {
    ActZeldaShadowColor color;
    ActZeldaShadowPoint point;
} ActZeldaShadowVertex;

typedef struct {
    Vector4 translation;
    ActShadowMatrix matrix;
    ActShadowMatrix transform;
    Vector4 vertices[5];
    ActZeldaShadowPoint projected[5];
    float height;
    float angle;
    float radius;
    u32 camera_index;
    ActZeldaShadowVertex fan[6];
} ActShadowScratchpad;

/* local view: xgl_2.c takes Vector4 *destination and const Vector4 *source; this file passes its own vertex views. */

#define SCREEN_CLIP_MASK 0xffff0000u
#define GROUND_HEIGHT_NONE (-1000.0f)
#define SHADOW_GROUND_LIFT 0.02f
#define SHADOW_CAMERA_SLOT_COUNT 8           /* camera slots searched for the active camera */
#define SHADOW_RING_CORNER_SCALE 0.7f        /* diagonal ring points sit at 0.7 of the radius */
#define SHADOW_ALPHA_SCALE 90.0f             /* shadow_alpha, 0..1, becomes the packet alpha 0..90 */
#define SHADOW_GROUND_SEARCH_START 100000.0f /* above any joint height: the lowest joint wins */

/* Status of a drop-shadow quad, set by DrawDropShadowSubChk: 1 back-facing, 2 front-facing. */
enum {
    DROP_SHADOW_STATUS_BACK = 1,
    DROP_SHADOW_STATUS_FRONT = 2,
};

/* Shadow kinds of ACT_DrawShadow (actor->shadowType). */
enum {
    SHADOW_TYPE_CIRCLE = 4,
    SHADOW_TYPE_ZELDA = 5,
    SHADOW_TYPE_DROP_CIRCLE = 6,
    SHADOW_TYPE_DROP_SHADOW = 7,
};

extern u8 x2_shadowCirclePointFlags[16];

typedef struct {
    u8 unmodeled_000[0x10];
    ActShadowMatrix transform;
    ActShadowMatrix model;
    Vector4 vertices[16];
    ActZeldaShadowPoint projected[16];
    u32 camera_index;
    ActZeldaShadowVertex fan[8];
} ActCircleShadowScratchpad;

/* The work area of the shadows. In the original it was the scratchpad (0x70000000), which the three kinds of
 * shadow each laid out in their own way; here it is one object with the three layouts. */
static union {
    ActCircleShadowScratchpad circle;
    ActShadowScratchpad zelda;
    ActDropShadowWorkspace drop;
} actShadowWork __attribute__((aligned(16)));

/* The actor's motion matrices (pMotionGlobalMat), one per hierarchy transform, as the shadow matrices. */
#define ACT_SHADOW_MATRICES(actor) ((ActShadowMatrixView *)(actor)->pMotionGlobalMat)
/* The light the drop and Zelda shadows fall along: the first light direction, or the fourth one when its w is set. */
#define ACT_LIGHT_DIRECTION(actor) ((Vector4 *)(actor)->light.directions[0])
#define ACT_ALTERNATE_LIGHT(actor) ((Vector4 *)(actor)->light.fourthDirection)

/* The port's: the flush of the model library calls draw(user) where it sent the direct packets of key (see
 * main/nml_model_set.h). */

/* The capture that stands for the picture the front quads of the drop shadows read. */
#define SHADOW_CAPTURE_SLOT X2_FRAME_CAPTURE_WORK
/* The depth of the sprite of ACT_DrawShadowBegin. */
#define SHADOW_MASK_SPRITE_DEPTH 0x00F00000u
/* The key the shadows were queued with: the direct packets of the main pass. */
#define SHADOW_DIRECT_KEY 8
/* The quads of one drop shadow volume segment. */
#define SHADOW_DROP_QUADS 14

/* A projected point as a vertex of the 2D interface. */
static void shadow_vertex(Zr2dVertex *vertex, u32 x, u32 y, int z, u32 rgba) {
    vertex->x = X2_DRAW_X((int)x);
    vertex->y = X2_DRAW_Y((int)y);
    vertex->z = (u32)z & 0xFFFFFFu;
    vertex->rgba = rgba;
    vertex->s = 0.0f;
    vertex->t = 0.0f;
    vertex->q = 1.0f;
    vertex->fog = 255;
}

/* The state of the circle and Zelda shadows: (Cs - Cd) * As + Cd, the depth test "greater or equal" without depth
 * writes, and only the colour written (the original's alpha test "never" failing to the frame only). */
static void shadow_flat_state(ZrState *state) {
    x2_draw_state(state);
    x2_draw_blend(state, 0, 1, 0, 1, 0);
    state->depth_test = ZR_DEPTH_GEQUAL;
    state->depth_write = 0;
    state->color_mask = ZR_WRITE_RGB;
    state->mask_write = ZR_MASK_KEEP;
}

/* What the flush draws for one fan of a circle or Zelda shadow. */
typedef struct ActShadowFanDraw {
    int count;
    Zr2dVertex points[8];
} ActShadowFanDraw;

static void shadow_fan_draw(void *user) {
    const ActShadowFanDraw *draw = user;
    ZrFrame *frame = x2_frame_current();
    ZrState state;

    shadow_flat_state(&state);
    zr_2d_set_state(frame, &state);
    zr_2d_fan(frame, draw->points, draw->count);
}

/* Queues one fan of count vertices (8 or 6) of black with the vertices' alpha. */
static void shadow_queue_fan(const ActZeldaShadowVertex *vertices, int count) {
    ActShadowFanDraw *draw = x2_nml_frame_alloc(sizeof(*draw));
    int i;

    if (draw == 0) {
        return;
    }
    draw->count = count;
    for (i = 0; i < count; i++) {
        shadow_vertex(&draw->points[i], vertices[i].point.value.x, vertices[i].point.value.y,
                      vertices[i].point.value.z, (vertices[i].color.alpha & 0xFF) << 24);
    }
    x2_nmlModelDirectDraw(SHADOW_DIRECT_KEY, shadow_fan_draw, draw);
}

/* Circle shadow, start: the original set the depth writes off (ZBUF_1 0x131000000), the test TEST_1 0x53001 and the
 * blend ALPHA_1 0x44 for the fans that follow. Each fan's draw sets that state itself. */
static void act_shadow_emit_circle_begin(void) {}

/* Circle shadow, one fan: eight vertices of black, each with its alpha, as a triangle fan (the vertices that only open
 * the fan, which the original marked to draw nothing, draw nothing in a fan either). */
static void act_shadow_emit_circle_fan(const ActZeldaShadowVertex vertices[8]) {
    shadow_queue_fan(vertices, 8);
}

/* Circle shadow, end: the original set the depth writes on again (ZBUF_1 0x31000000); no draw of the port changed them.
 */
static void act_shadow_emit_circle_end(void) {}

/* Zelda shadow, one contact: the fan of the contact point (its alpha from the height) and the four points around it
 * (alpha 0), closed on the first of them, drawn as the circle shadow's fans are. */
static void act_shadow_emit_zelda_fan(const ActZeldaShadowVertex vertices[6]) {
    shadow_queue_fan(vertices, 6);
}

/* The drop shadow quads being collected: the quads of one pass of one segment (back quads of one alpha, or front
 * quads), queued as one draw when the pass changes. */
typedef struct ActShadowVolumeDraw {
    int front;
    int alpha;
    int fix;
    int count;
    Zr2dVertex quads[SHADOW_DROP_QUADS][4];
} ActShadowVolumeDraw;

static ActShadowVolumeDraw actShadowVolume;

/* Draws the quads of a pass as triangles: each quad is a strip of its four points. */
static void shadow_volume_quads(ZrFrame *frame, const ActShadowVolumeDraw *draw) {
    static const u8 strip[6] = {0, 1, 2, 1, 2, 3};
    Zr2dVertex triangles[SHADOW_DROP_QUADS * 6];
    int count = 0;
    int quad;
    int corner;

    for (quad = 0; quad < draw->count; quad++) {
        for (corner = 0; corner < 6; corner++) {
            triangles[count++] = draw->quads[quad][strip[corner]];
        }
    }
    zr_2d_triangles(frame, triangles, count);
}

/* The texture flush was queued before the draw that comes. */
static int shadowCapturePending;

/* Captures the part of the picture that the quads of a pass cover. */
static void shadow_volume_capture(ZrFrame *frame, const ActShadowVolumeDraw *draw) {
    float left = 1.0e6f, top = 1.0e6f, right = -1.0e6f, bottom = -1.0e6f;
    int quad;
    int corner;

    for (quad = 0; quad < draw->count; quad++) {
        for (corner = 0; corner < 4; corner++) {
            const float x = (float)draw->quads[quad][corner].x / 16.0f;
            const float y = (float)draw->quads[quad][corner].y / 16.0f;

            left = x < left ? x : left;
            right = x > right ? x : right;
            top = y < top ? y : top;
            bottom = y > bottom ? y : bottom;
        }
    }
    if (right >= left) {
        /* The texture stands half a pixel of the original's beside the quads. */
        zr_target_capture_area(frame, SHADOW_CAPTURE_SLOT, left - 1.0f, top - 1.0f, right + 1.0f, bottom + 1.0f);
    }
}

/* One pass of a volume segment. Back quads: no colour, only the mask, cleared by alpha 0 and set by alpha 0x80, where
 * the back of the volume is in front of the scene. Front quads: black blended by the shadow strength where they are in
 * front of the scene, the mask is set and the pixel's alpha is still the begin's 0x80 (the alpha test "equal" to the
 * strength on the captured picture's alpha times the strength / 128). */
static void shadow_volume_draw(void *user) {
    const ActShadowVolumeDraw *draw = user;
    ZrFrame *frame = x2_frame_current();
    ZrState state;

    if (draw->front && shadowCapturePending) {
        shadow_volume_capture(frame, draw);
        shadowCapturePending = 0;
    }
    x2_draw_state(&state);
    state.depth_test = ZR_DEPTH_GREATER;
    state.depth_write = 0;
    if (!draw->front) {
        state.color_mask = 0;
        state.mask_write = draw->alpha >= 0x80 ? ZR_MASK_SET : ZR_MASK_CLEAR;
    } else {
        x2_draw_blend(&state, 0, 1, 2, 1, draw->fix);
        state.alpha_test = ZR_ATEST_EQUAL;
        state.alpha_ref = (u8)draw->alpha;
        state.alpha_fail = ZR_AFAIL_KEEP;
        state.color_mask = ZR_WRITE_ALL;
        state.mask_test = ZR_MASKTEST_WHERE_SET;
        state.mask_write = draw->alpha >= 0x80 ? ZR_MASK_SET : ZR_MASK_CLEAR;
        state.texture.kind = ZR_TEXTURE_CAPTURE;
        state.texture.slot = SHADOW_CAPTURE_SLOT;
        state.texture_function = ZR_TFX_MODULATE;
        state.texture_alpha = 1;
        state.clamp_u = 1;
        state.clamp_v = 1;
    }
    zr_2d_set_state(frame, &state);
    shadow_volume_quads(frame, draw);
}

/* The texture flush between the passes: the front quads read the picture as it is at this point.
 * The draw that reads it captures the part that its quads cover: nothing is drawn between. */
static void shadow_capture_draw(void *user) {
    (void)user;
    shadowCapturePending = 1;
}

/* Queues the quads collected so far as one draw. */
static void shadow_volume_flush(void) {
    ActShadowVolumeDraw *draw;

    if (actShadowVolume.count == 0) {
        return;
    }
    draw = x2_nml_frame_copy(&actShadowVolume, sizeof(actShadowVolume));
    actShadowVolume.count = 0;
    if (draw != 0) {
        x2_nmlModelDirectDraw(SHADOW_DIRECT_KEY, shadow_volume_draw, draw);
    }
}

/* Adds a quad to the pass being collected, which another pass first queues. */
static Zr2dVertex *shadow_volume_add(int front, int alpha) {
    if (actShadowVolume.count != 0 && (actShadowVolume.front != front || actShadowVolume.alpha != alpha)) {
        shadow_volume_flush();
    }
    if (actShadowVolume.count >= SHADOW_DROP_QUADS) {
        shadow_volume_flush();
    }
    actShadowVolume.front = front;
    actShadowVolume.alpha = alpha;
    return actShadowVolume.quads[actShadowVolume.count++];
}

/* Drop shadow, back-facing quad: the four points with alpha 0 or 0x80, which writes only the mask (the original wrote
 * only the alpha's top bit, FBMSK 0x7FFFFFFF, with the alpha test "never" failing to the frame and the depth test
 * "greater"). */
static void act_shadow_emit_drop_back_quad(u32 frame, u32 alpha, const DropShadowPacketPoint points[4]) {
    Zr2dVertex *quad = shadow_volume_add(0, (int)alpha);
    int corner;

    (void)frame;
    for (corner = 0; corner < 4; corner++) {
        shadow_vertex(&quad[corner], points[corner].x, points[corner].y, points[corner].z, (alpha & 0xFF) << 24);
    }
}

/* Drop shadow, front-facing quad: the four points in black with the shadow strength as alpha, textured with the
 * picture at their own place (the original's texture position, measured from its texture origin (0x6FF8, 0x71F7) over
 * the 512 by 512 display buffer, taken over to the capture of the picture, which spans its own width and the picture's
 * 448 lines). */
static void act_shadow_emit_drop_front_quad(u32 frame, u32 alpha, const DropShadowTexturedPoint points[4]) {
    Zr2dVertex *quad = shadow_volume_add(1, (int)alpha);
    float width = (float)x2_frame_picture_width();
    float extend = (float)x2_frame_picture_extend();
    int corner;

    (void)frame;
    for (corner = 0; corner < 4; corner++) {
        shadow_vertex(&quad[corner], points[corner].point.x, points[corner].point.y, points[corner].point.z,
                      (alpha & 0xFF) << 24);
        quad[corner].s = zgs_console_div(points[corner].s * 512.0f + extend, width);
        quad[corner].t = points[corner].t * 512.0f / (float)ZR_GAME_HEIGHT;
    }
}

/* Drop shadow and drop circle, start: the original set the blend (Cs - Cd) * FIX + Cd with FIX alpha and the picture as
 * the texture for the front quads. The front quads keep the blend's constant. */
static void act_shadow_emit_drop_begin(u32 alpha, u32 displayBase) {
    (void)displayBase;
    shadow_volume_flush();
    actShadowVolume.fix = (int)(alpha & 0xFF);
}

/* Drop shadow, between the back and the front quads: the texture flush, after which the front quads read the picture as
 * it is (a capture of it). */
static void act_shadow_emit_drop_texflush(void) {
    shadow_volume_flush();
    x2_nmlModelDirectDraw(SHADOW_DIRECT_KEY, shadow_capture_draw, 0);
}

/* Drop shadow and drop circle, end: the original drew into the display buffer again with nothing masked (FRAME_1);
 * the quads collected last are queued. */
static void act_shadow_emit_drop_end(u32 frame) {
    (void)frame;
    shadow_volume_flush();
}

/* ACT_DrawShadowBegin's draw: a sprite over the whole picture that writes only alpha 0x80, and so sets the mask, where
 * the depth test "greater" against a depth near the camera passes. */
static void shadow_begin_draw(void *user) {
    ZrFrame *frame = x2_frame_current();
    Zr2dVertex corners[2];
    ZrState state;

    (void)user;
    x2_draw_state(&state);
    state.depth_test = ZR_DEPTH_GREATER;
    state.depth_write = 0;
    state.color_mask = ZR_WRITE_A;
    state.mask_write = ZR_MASK_SET;
    memset(corners, 0, sizeof(corners));
    /* The whole picture, which may be wider than the original's and has it in its middle. */
    corners[0].x = -(x2_frame_picture_extend() * 16);
    corners[1].x = (ZR_GAME_WIDTH + x2_frame_picture_extend()) * 16;
    corners[1].y = ZR_GAME_HEIGHT * 16;
    corners[0].z = corners[1].z = SHADOW_MASK_SPRITE_DEPTH;
    corners[0].rgba = corners[1].rgba = 0x80000000u;
    corners[0].q = corners[1].q = 1.0f;
    corners[0].fog = corners[1].fog = 255;
    zr_2d_set_state(frame, &state);
    zr_2d_sprite(frame, corners);
}

/* Start of the shadows of a frame: the original set the depth writes off for the whole pass (ZBUF_1 0x131000000) and
 * drew a sprite over the 512 x 448 picture at depth 0xF00000 with the depth test "greater" that wrote only alpha 0x80
 * (shadow_begin_draw). */
static void act_shadow_emit_begin(u32 displayBase) {
    (void)displayBase;
    actShadowVolume.count = 0;
    x2_nmlModelDirectDraw(SHADOW_DIRECT_KEY, shadow_begin_draw, 0);
}

/* End of the shadows of a frame: the original set the depth writes on again (ZBUF_1 0x31000000); every draw of the port
 * sets its own. */
static void act_shadow_emit_end(void) {
    shadow_volume_flush();
}

/* Draws the round shadow of an actor: a sixteen-point ring projected from the
 * camera, skipped when a point is outside the GS window or behind the camera. */
void x2_DrawCircleShadow(void *actor_pointer) {
    XenoActor *actor = actor_pointer;
    ActCircleShadowScratchpad *scratchpad = &actShadowWork.circle;
    float radius;
    float corner;
    int camera_index;
    int i;
    int batch;
    ActZeldaShadowPoint *projected;
    ActZeldaShadowVertex *output;
    u8 *point_flags;

    x2_xglMatrixUnit(scratchpad->model.elements);
    scratchpad->model.elements[3][0] = actor->position.x;
    scratchpad->model.elements[3][2] = actor->position.z;
    if (actor->collision.distance == GROUND_HEIGHT_NONE) {
        scratchpad->model.elements[3][1] = actor->position.y + SHADOW_GROUND_LIFT;
    } else {
        scratchpad->model.elements[3][1] = actor->collision.distance + SHADOW_GROUND_LIFT;
    }
    x2_xglMatrixRotY(scratchpad->transform.elements, scratchpad->model.elements, actor->rotation.y);
    for (camera_index = 0; camera_index < SHADOW_CAMERA_SLOT_COUNT; camera_index++) {
        if (x2_xglStudioGetCamera2(camera_index)->active == 1) {
            break;
        }
    }
    radius = actor->radius;
    corner = radius * SHADOW_RING_CORNER_SCALE;
    scratchpad->vertices[0].x = scratchpad->vertices[1].x = scratchpad->vertices[5].x = scratchpad->vertices[14].x =
        scratchpad->vertices[15].x = 0.0f;
    scratchpad->vertices[6].x = scratchpad->vertices[7].x = scratchpad->vertices[8].x = scratchpad->vertices[9].x =
        scratchpad->vertices[13].x = -scratchpad->vertices[0].x;
    scratchpad->vertices[2].x = scratchpad->vertices[4].x = radius - (radius - corner);
    scratchpad->vertices[10].x = scratchpad->vertices[12].x = -scratchpad->vertices[2].x;
    scratchpad->vertices[3].x = radius;
    scratchpad->vertices[11].x = -radius;
    scratchpad->vertices[1].y = scratchpad->vertices[2].y = scratchpad->vertices[3].y = scratchpad->vertices[4].y =
        scratchpad->vertices[5].y = scratchpad->vertices[6].y = scratchpad->vertices[7].y = scratchpad->vertices[8].y =
            scratchpad->vertices[9].y = scratchpad->vertices[10].y = scratchpad->vertices[11].y =
                scratchpad->vertices[12].y = scratchpad->vertices[13].y = scratchpad->vertices[14].y =
                    scratchpad->vertices[15].y = scratchpad->vertices[0].x;
    scratchpad->camera_index = camera_index;
    scratchpad->vertices[0].y = scratchpad->vertices[0].x;
    scratchpad->vertices[3].z = scratchpad->vertices[7].z = scratchpad->vertices[8].z = scratchpad->vertices[11].z =
        scratchpad->vertices[15].z = scratchpad->vertices[0].x;
    scratchpad->vertices[0].z = scratchpad->vertices[0].x;
    scratchpad->vertices[2].z = scratchpad->vertices[12].z = corner;
    scratchpad->vertices[4].z = scratchpad->vertices[10].z = -corner;
    scratchpad->vertices[1].z = scratchpad->vertices[13].z = scratchpad->vertices[14].z = radius;
    scratchpad->vertices[5].z = scratchpad->vertices[6].z = scratchpad->vertices[9].z = -radius;
    scratchpad->vertices[0].w = scratchpad->vertices[1].w = scratchpad->vertices[2].w = scratchpad->vertices[3].w =
        scratchpad->vertices[4].w = scratchpad->vertices[5].w = scratchpad->vertices[6].w = scratchpad->vertices[7].w =
            scratchpad->vertices[8].w = scratchpad->vertices[9].w = scratchpad->vertices[10].w =
                scratchpad->vertices[11].w = scratchpad->vertices[12].w = scratchpad->vertices[13].w =
                    scratchpad->vertices[14].w = scratchpad->vertices[15].w = 1.0f;
    x2_xglRotTransPersN(&scratchpad->projected[0].screen, scratchpad->transform.elements, scratchpad->vertices, 16,
                     camera_index);
    {
        ActZeldaShadowPoint *clip = scratchpad->projected;
        int clip_index;

        for (clip_index = 0; clip_index < 16; clip_index++, clip++) {
            if (clip->value.x & SCREEN_CLIP_MASK) {
                return;
            }
            if (clip->value.y & SCREEN_CLIP_MASK) {
                return;
            }
            if (clip->value.z < 0) {
                return;
            }
        }
    }
    act_shadow_emit_circle_begin();
    point_flags = x2_shadowCirclePointFlags;
    projected = scratchpad->projected;
    for (batch = 0; batch < 2; batch++) {
        output = scratchpad->fan;
        for (i = 7; i >= 0; i--, output++, projected++, point_flags++) {
            output->color.red = 0;
            output->color.green = 0;
            output->color.blue = 0;
            if ((*point_flags & 1) == 0) {
                output->color.alpha = (u32)(int)(actor->drawParam * SHADOW_ALPHA_SCALE);
            } else {
                output->color.alpha = 0;
            }
            output->point.value.x = projected->value.x;
            output->point.value.y = projected->value.y;
            output->point.value.z = projected->value.z;
            output->point.value.w = (*point_flags & 2) ? 0x8000 : 0;
        }
        act_shadow_emit_circle_fan(scratchpad->fan);
    }
    act_shadow_emit_circle_end();
}

/* Projects the five points of one Zelda shadow contact and sends them as one
 * packet. The shadow is skipped when a point is outside the GS window or behind
 * the camera. */
void x2_DrawZeldaShadowSub(ActShadowScratchpad *scratchpad, ActShadowMatrix *matrix) {
    float alpha;
    int i;
    ActZeldaShadowPoint *point;

    x2_xglMatrixMul(scratchpad->transform.elements, scratchpad->matrix.elements, matrix->elements);
    scratchpad->translation.x = scratchpad->transform.elements[3][0];
    scratchpad->translation.y = scratchpad->transform.elements[3][1];
    scratchpad->translation.z = scratchpad->transform.elements[3][2];
    scratchpad->translation.w = 1.0f;
    x2_xglMatrixStackUnit();
    x2_xglMatrixStackTrans(&scratchpad->translation);
    x2_xglMatrixStackRotY(scratchpad->angle);

    scratchpad->translation.x = 0.0f;
    scratchpad->translation.y = 0.0f;
    scratchpad->translation.z = 0.0f;
    x2_xglMatrixStackMulVector(&scratchpad->vertices[0], &scratchpad->translation);
    scratchpad->translation.x = -0.1f;
    x2_xglMatrixStackMulVector(&scratchpad->vertices[1], &scratchpad->translation);
    scratchpad->translation.x = 0.1f;
    x2_xglMatrixStackMulVector(&scratchpad->vertices[3], &scratchpad->translation);
    scratchpad->translation.x = 0.0f;
    scratchpad->translation.z = -0.15f;
    x2_xglMatrixStackMulVector(&scratchpad->vertices[2], &scratchpad->translation);
    scratchpad->translation.z = scratchpad->radius;
    x2_xglMatrixStackMulVector(&scratchpad->vertices[4], &scratchpad->translation);

    x2_xglRotTransPersN(&scratchpad->projected[0].screen, 0, scratchpad->vertices, 5, scratchpad->camera_index);
    for (point = scratchpad->projected, i = 0; i < 5; i++, point++) {
        if (point->value.x & SCREEN_CLIP_MASK) {
            return;
        }
        if (point->value.y & SCREEN_CLIP_MASK) {
            return;
        }
        if (point->value.z < 0) {
            return;
        }
        point->value.w = 0;
    }

    /* Alpha falls off with the matrix height above the shadow height, clamped to 0..1. */
    alpha = (0.05f - ((matrix->elements[3][1] - scratchpad->height) - 0.13f)) * 20.0f;
    if (alpha < 0.0f) {
        alpha = 0.0f;
    }
    if (alpha > 1.0f) {
        alpha = 1.0f;
    }

    scratchpad->fan[0].color.red = 0;
    scratchpad->fan[0].color.green = 0;
    scratchpad->fan[0].color.blue = 0;
    scratchpad->fan[0].color.alpha = x2_F2I(alpha * 96.0f);
    scratchpad->fan[1].color.red = 0;
    scratchpad->fan[1].color.green = 0;
    scratchpad->fan[1].color.blue = 0;
    scratchpad->fan[1].color.alpha = 0;
    /* The fan: the contact point, then the four points around it and the first of them again; every vertex after
     * the first takes the colour of vertex 1. */
    scratchpad->fan[0].point = scratchpad->projected[0];
    scratchpad->fan[1].point = scratchpad->projected[1];
    scratchpad->fan[5].color = scratchpad->fan[1].color;
    scratchpad->fan[5].point = scratchpad->projected[1];
    scratchpad->fan[2].color = scratchpad->fan[1].color;
    scratchpad->fan[2].point = scratchpad->projected[2];
    scratchpad->fan[3].color = scratchpad->fan[1].color;
    scratchpad->fan[3].point = scratchpad->projected[3];
    scratchpad->fan[4].color = scratchpad->fan[1].color;
    scratchpad->fan[4].point = scratchpad->projected[4];
    act_shadow_emit_zelda_fan(scratchpad->fan);
}

/* Draws the round shadow of a Zelda-style actor from its ground direction. */
void x2_DrawZeldaShadow(void *actor_pointer) {
    XenoActor *actor = actor_pointer;
    ActShadowScratchpad *scratchpad = &actShadowWork.zelda;
    int camera_index;
    float *direction;

    if (actor->pMotionGlobalMat == 0) {
        return;
    }
    if (actor->collision.distance == GROUND_HEIGHT_NONE) {
        scratchpad->height = actor->position.y + SHADOW_GROUND_LIFT;
    } else {
        scratchpad->height = actor->collision.distance + SHADOW_GROUND_LIFT;
    }
    for (camera_index = 0; camera_index < SHADOW_CAMERA_SLOT_COUNT; camera_index++) {
        if (x2_xglStudioGetCamera2(camera_index)->active == 1) {
            break;
        }
    }
    scratchpad->camera_index = camera_index;
    {
        ActShadowMatrix *destination = &scratchpad->matrix;
        ActShadowMatrix *matrix = &ACT_SHADOW_MATRICES(actor)[1].shadow;
        /* Copies the four quadwords of the matrix through a scratch register. */
        QuadwordCopyMatrix(destination, matrix);
    }
    if (actor->light.fourthDirection[3] == 0.0f) {
        direction = actor->light.directions[0];
    } else {
        direction = actor->light.fourthDirection;
    }
    scratchpad->radius = zgs_console_sqrt(1.0f - direction[1] * direction[1]) * 0.5f;
    if (scratchpad->radius < 0.15f) {
        scratchpad->radius = 0.15f;
    }
    scratchpad->angle = atan2f(-direction[0], -direction[2]);
    x2_DrawZeldaShadowSub(scratchpad, &ACT_SHADOW_MATRICES(actor)[9].shadow);
    x2_DrawZeldaShadowSub(scratchpad, &ACT_SHADOW_MATRICES(actor)[5].shadow);
}

int x2_DrawDropShadowSubChk(ActDropShadowWorkspace *shadow, u8 *quad_indices, int source_index, int quad_count) {
    int processed = 0;
    int status_sum = 0;
    u8 *status = shadow->back_shadow_status;
    DropShadowBackEntry *entry = shadow->back_shadow_entries;
    DropShadowSourceVertex *vertices;

    if (quad_count > 0) {
        vertices = &shadow->projection.vertices[source_index];
        do {
            DropShadowSourceVertex *point0 = &vertices[quad_indices[0]];
            DropShadowSourceVertex *point1 = &vertices[quad_indices[1]];
            DropShadowSourceVertex *point2 = &vertices[quad_indices[2]];
            DropShadowSourceVertex *point3 = &vertices[quad_indices[3]];
            int x0;
            int x1;
            int x2;
            int y0;
            int y1;
            int y2;
            int orientation_word;

            if (point0->valid == 0 || point1->valid == 0 || point2->valid == 0 || point3->valid == 0) {
                return 0;
            }
            x0 = point0->point.x;
            x2 = point2->point.x;
            y0 = point0->point.y;
            y1 = point1->point.y;
            x1 = point1->point.x;
            y2 = point2->point.y;
            entry->points[3] = &point3->point;
            entry->points[0] = &point0->point;
            entry->points[1] = &point1->point;
            entry->points[2] = &point2->point;
            entry++;

            orientation_word = x2 * y0 + x0 * y1 + x1 * y2 - x2 * y1 - x0 * y2 - x1 * y0;
            if ((float)orientation_word >= 0.0f) {
                *status = DROP_SHADOW_STATUS_BACK;
            } else {
                *status = DROP_SHADOW_STATUS_FRONT;
            }
            status_sum += *status;
            status++;
            quad_indices += 4;
            processed++;
        } while (processed < quad_count);
    }
    return status_sum;
}

/* Sends each back-facing shadow quad (status 1) as one quad of four points, coloured (0, 0, 0, draw_mode). */
void x2_DrawDropShadowSubBack(ActDropShadowWorkspace *shadow, int quad_count, int draw_mode) {
    int remaining;
    u8 *status;
    DropShadowBackEntry *entry;
    int active_status;
    DropShadowPacketPoint points[4];

    entry = shadow->back_shadow_entries;
    points[0].w = 0;
    points[1].w = 0;
    points[2].w = 0;
    points[3].w = 0;

    if (quad_count <= 0) {
        return;
    }

    remaining = quad_count;
    active_status = DROP_SHADOW_STATUS_BACK;
    status = shadow->back_shadow_status;

    /* Status bytes and back-shadow entries advance together, one per quad. */
    do {
        if (*status == active_status) {
            points[0].x = entry->points[0]->x;
            points[0].y = entry->points[0]->y;
            points[0].z = entry->points[0]->z;
            points[1].x = entry->points[1]->x;
            points[1].y = entry->points[1]->y;
            points[1].z = entry->points[1]->z;
            points[2].x = entry->points[2]->x;
            points[2].y = entry->points[2]->y;
            points[2].z = entry->points[2]->z;
            points[3].x = entry->points[3]->x;
            points[3].y = entry->points[3]->y;
            points[3].z = entry->points[3]->z;
            act_shadow_emit_drop_back_quad(shadow->frame, draw_mode, points);
        }
        remaining--;
        status++;
        entry++;
    } while (remaining != 0);
}

/* Texture coordinate origin and scale of the textured drop-shadow quads. */
#define DROP_SHADOW_TEXTURE_U_ORIGIN 0x6ff8
#define DROP_SHADOW_TEXTURE_V_ORIGIN 0x71f7
#define DROP_SHADOW_TEXTURE_COORDINATE_SCALE (1.0f / 8192.0f)

/* Sends each front-facing shadow quad (status 2) as one textured quad, coloured (0, 0, 0, alpha). */
void x2_DrawDropShadowSubFront(ActDropShadowWorkspace *shadow, int quad_count) {
    float coordinate_scale = DROP_SHADOW_TEXTURE_COORDINATE_SCALE;
    DropShadowTexturedPoint points[4];
    DropShadowBackEntry *entry = shadow->back_shadow_entries;
    u8 *status;
    int remaining;

    points[0].point.w = 0;
    points[1].point.w = 0;
    points[2].point.w = 0;
    points[3].point.w = 0;
    if (quad_count > 0) {
        remaining = quad_count;
        status = shadow->back_shadow_status;
        do {
            if (*status == DROP_SHADOW_STATUS_FRONT) {
                points[0].s = x2_I2F(entry->points[0]->x - DROP_SHADOW_TEXTURE_U_ORIGIN) * coordinate_scale;
                points[0].t = x2_I2F(entry->points[0]->y - DROP_SHADOW_TEXTURE_V_ORIGIN) * coordinate_scale;
                points[0].point.x = entry->points[0]->x;
                points[0].point.y = entry->points[0]->y;
                points[0].point.z = entry->points[0]->z;
                points[1].s = x2_I2F(entry->points[1]->x - DROP_SHADOW_TEXTURE_U_ORIGIN) * coordinate_scale;
                points[1].t = x2_I2F(entry->points[1]->y - DROP_SHADOW_TEXTURE_V_ORIGIN) * coordinate_scale;
                points[1].point.x = entry->points[1]->x;
                points[1].point.y = entry->points[1]->y;
                points[1].point.z = entry->points[1]->z;
                points[2].s = x2_I2F(entry->points[2]->x - DROP_SHADOW_TEXTURE_U_ORIGIN) * coordinate_scale;
                points[2].t = x2_I2F(entry->points[2]->y - DROP_SHADOW_TEXTURE_V_ORIGIN) * coordinate_scale;
                points[2].point.x = entry->points[2]->x;
                points[2].point.y = entry->points[2]->y;
                points[2].point.z = entry->points[2]->z;
                points[3].s = x2_I2F(entry->points[3]->x - DROP_SHADOW_TEXTURE_U_ORIGIN) * coordinate_scale;
                points[3].t = x2_I2F(entry->points[3]->y - DROP_SHADOW_TEXTURE_V_ORIGIN) * coordinate_scale;
                points[3].point.x = entry->points[3]->x;
                points[3].point.y = entry->points[3]->y;
                points[3].point.z = entry->points[3]->z;
                act_shadow_emit_drop_front_quad(shadow->frame, shadow->alpha, points);
            }
            status++;
            remaining--;
            entry++;
        } while (remaining != 0);
    }
}

#define SHADOW_CONTACT_END 255
#define SHADOW_VERTEX_COUNT 16
#define SHADOW_CIRCLE_QUAD_COUNT 14
#define SHADOW_DROP_CONTACT_DEPTH 0.5f
#define SHADOW_CONTACT_COORDINATE_SCALE 0.01f
#define SHADOW_RENDER_STATE_FLAG 0x80000

/* One contact of a drop-shadow list: the matrix index, then either the segment
 * widths or, on the terminal record, the offset and axis of the end point. */
typedef union {
    struct {
        signed char end_width;
        signed char midpoint_width;
    } segment;
    struct {
        signed char offset;
        signed char axis;
    } terminal;
} DropShadowContactPayload;

typedef struct {
    u8 matrix_index;
    DropShadowContactPayload payload;
} DropShadowContactRecord;

typedef struct {
    u8 quad_indices[14][4];
} DropShadowQuadIndexTable;

extern const DropShadowQuadIndexTable x2_dropShadowContactQuadIndices;

/* Projects each contact segment's shadow onto the ground and sends its quads;
 * returns the contact list position after the terminal record. */
DropShadowContactRecord *x2_DrawDropShadowSub(XenoActor *actor, ActDropShadowWorkspace *work,
                                           DropShadowContactRecord *contacts) {
    float ground_height;
    float length;
    int segments;
    int vertex_count;
    int visible;
    int i;
    ActShadowMatrixView *translated_end;
    Matrix4 *model;
    Vector4 *perpendicular;
    Vector4 *inner_offset;
    Vector4 *axial_offset;
    Matrix4 *second_world;
    Vector4 *light_direction;
    Vector4 *vertices = work->vertices;
    Matrix4 *first_world;
    float *first_position;
    float *second_position;
    Vector4 *points = vertices;
    DropShadowSourceVertex *projected;

    if (actor->collision.distance == GROUND_HEIGHT_NONE) {
        ground_height = actor->position.y - SHADOW_DROP_CONTACT_DEPTH;
    } else {
        ground_height = actor->collision.distance - SHADOW_DROP_CONTACT_DEPTH;
    }
    segments = 0;
    if (contacts[0].matrix_index != SHADOW_CONTACT_END) {
        first_world = &work->first_world.elements;
        second_world = &work->second_world.elements;
        light_direction = ACT_LIGHT_DIRECTION(actor);
        translated_end = &work->translated_end;
        model = &work->model.elements;
        perpendicular = &work->perpendicular;
        inner_offset = &work->inner_offset;
        axial_offset = &work->axial_offset;
        first_position = (*first_world)[3];
        second_position = (*second_world)[3];

        do {
            ActShadowMatrixView *first = &ACT_SHADOW_MATRICES(actor)[contacts[segments].matrix_index];
            ActShadowMatrixView *second;
            Vector4 *selected_light;
            float *minuend;
            float *subtrahend;
            DropShadowContactRecord *next_contact = &contacts[segments + 1];
            DropShadowContactRecord *contact = &contacts[segments];

            if (next_contact->matrix_index != SHADOW_CONTACT_END) {
                second = &ACT_SHADOW_MATRICES(actor)[next_contact->matrix_index];
            } else {
                work->temporary.component[0] = 0.0f;
                work->temporary.component[1] = 0.0f;
                work->temporary.component[2] = 0.0f;
                work->temporary.component[next_contact->payload.terminal.axis] =
                    x2_I2F(next_contact->payload.terminal.offset) * SHADOW_CONTACT_COORDINATE_SCALE;
                work->temporary.component[3] = 1.0f;
                x2_xglMatrixTrans(&translated_end->matrix, &first->matrix, &work->temporary.vector);
                second = translated_end;
            }
            x2_xglMatrixMul(*first_world, *model, first->shadow.elements);
            x2_xglMatrixMul(*second_world, *model, second->shadow.elements);

            subtrahend = first_position;
            minuend = second_position;
            selected_light = light_direction;
            if (actor->light.fourthDirection[3] != 0.0f) {
                selected_light = ACT_ALTERNATE_LIGHT(actor);
            }
            Vu0SubVectorXYZ(work->temporary.component, minuend, subtrahend);
            x2_xglVectorOuter(perpendicular, &work->temporary.vector, selected_light);
            x2_xglVectorLength(&length, perpendicular);
            x2_xglVectorScaleXYZ(
                &work->outer_offset, perpendicular,
                zgs_console_div(x2_I2F(contact->payload.segment.end_width) * SHADOW_CONTACT_COORDINATE_SCALE, length));
            x2_xglVectorScaleXYZ(
                inner_offset, perpendicular,
                zgs_console_div(x2_I2F(contact->payload.segment.midpoint_width) * SHADOW_CONTACT_COORDINATE_SCALE,
                                length));
            x2_xglVectorLength(&length, &work->temporary.vector);
            x2_xglVectorScaleXYZ(
                axial_offset, &work->temporary.vector,
                zgs_console_div(x2_I2F(contact->payload.segment.end_width) * SHADOW_CONTACT_COORDINATE_SCALE, length));

            work->temporary.component[3] = ground_height;
            work->temporary.component[0] = first_position[0];
            work->temporary.component[1] = first_position[1];
            work->temporary.component[2] = first_position[2];
            Vu0AddVectorXYZ(&points[0], work->temporary.component, &work->outer_offset);
            x2_xglVectorMulMat(&points[8], work->flatten.elements, &points[0]);
            points[0].w = 1.0f;
            points[8].w = 1.0f;
            Vu0SubVectorXYZ(&points[1], work->temporary.component, &work->outer_offset);
            x2_xglVectorMulMat(&points[9], work->flatten.elements, &points[1]);
            points[1].w = 1.0f;
            points[9].w = 1.0f;
            Vu0SubVectorXYZ(&points[4], work->temporary.component, axial_offset);
            x2_xglVectorMulMat(&points[12], work->flatten.elements, &points[4]);
            points[4].w = 1.0f;
            points[12].w = 1.0f;

            work->temporary.component[0] = second_position[0];
            work->temporary.component[1] = second_position[1];
            work->temporary.component[2] = second_position[2];
            Vu0AddVectorXYZ(&points[2], work->temporary.component, &work->outer_offset);
            x2_xglVectorMulMat(&points[10], work->flatten.elements, &points[2]);
            points[2].w = 1.0f;
            points[10].w = 1.0f;
            Vu0SubVectorXYZ(&points[3], work->temporary.component, &work->outer_offset);
            x2_xglVectorMulMat(&points[11], work->flatten.elements, &points[3]);
            points[3].w = 1.0f;
            points[11].w = 1.0f;
            Vu0AddVectorXYZ(&points[5], work->temporary.component, axial_offset);
            x2_xglVectorMulMat(&points[13], work->flatten.elements, &points[5]);
            points[5].w = 1.0f;
            points[13].w = 1.0f;

            work->temporary.component[0] = (first_position[0] + second_position[0]) * 0.5f;
            work->temporary.component[1] = (first_position[1] + second_position[1]) * 0.5f;
            work->temporary.component[2] = (first_position[2] + second_position[2]) * 0.5f;
            Vu0AddVectorXYZ(&points[6], work->temporary.component, inner_offset);
            x2_xglVectorMulMat(&points[14], work->flatten.elements, &points[6]);
            points[6].w = 1.0f;
            points[14].w = 1.0f;
            Vu0SubVectorXYZ(&points[7], work->temporary.component, inner_offset);
            x2_xglVectorMulMat(&points[15], work->flatten.elements, &points[7]);
            points[7].w = 1.0f;
            points[15].w = 1.0f;
            points += 16;
            segments++;
        } while (contacts[segments].matrix_index != SHADOW_CONTACT_END);
    }

    /* Project every segment vertex, then mark the ones outside the GS window or
     * behind the camera as invalid. */
    vertex_count = segments * SHADOW_VERTEX_COUNT;
    x2_xglRotTransPersN(work->projection.screen, 0, vertices, vertex_count, work->camera_index);
    visible = 0;
    projected = work->projection.vertices;
    if (vertex_count > 0) {
        int remaining = vertex_count;

        do {
            if ((projected->point.x & SCREEN_CLIP_MASK) || (projected->point.y & SCREEN_CLIP_MASK) ||
                projected->point.z < 0) {
                projected->valid = 0;
            } else {
                visible = 1;
            }
            projected++;
        } while (--remaining != 0);
    }
    if (!visible) {
        return contacts + segments + 1;
    }

    work->alpha = (int)(actor->drawParam * SHADOW_ALPHA_SCALE);
    work->frame = x2_sRender.display_buffer_base | SHADOW_RENDER_STATE_FLAG;
    for (i = 0; i < segments; i++) {
        DropShadowQuadIndexTable indices = x2_dropShadowContactQuadIndices;

        if (x2_DrawDropShadowSubChk(work, &indices.quad_indices[0][0], i * SHADOW_VERTEX_COUNT,
                                 SHADOW_CIRCLE_QUAD_COUNT)) {
            x2_DrawDropShadowSubBack(work, SHADOW_CIRCLE_QUAD_COUNT, 0);
            act_shadow_emit_drop_texflush();
            x2_DrawDropShadowSubFront(work, SHADOW_CIRCLE_QUAD_COUNT);
            x2_DrawDropShadowSubBack(work, SHADOW_CIRCLE_QUAD_COUNT, 128);
        }
    }
    return contacts + segments + 1;
}

typedef struct {
    u32 kind_mask;
    u32 kind_value;
    DropShadowContactRecord *contacts;
} DropShadowContactDefinition;

extern DropShadowContactDefinition x2_dropShadowContactDefinitions[];

void x2_DrawDropShadow(XenoActor *actor) {
    ActDropShadowWorkspace *work = &actShadowWork.drop;
    DropShadowContactDefinition *entry;
    DropShadowContactRecord *contacts;
    Vector4 *light;
    u32 actor_kind;
    int camera_index;

    act_shadow_emit_drop_begin((int)(actor->drawParam * SHADOW_ALPHA_SCALE), x2_sRender.display_buffer_base);
    for (camera_index = 0; camera_index < SHADOW_CAMERA_SLOT_COUNT; camera_index++) {
        if (x2_xglStudioGetCamera2(camera_index)->active == 1) {
            break;
        }
    }
    work->camera_index = camera_index;
    QuadwordCopyMatrix(&work->model, &actor->localMatrix);
    light = ACT_LIGHT_DIRECTION(actor);
    if (actor->light.fourthDirection[3] != 0.0f) {
        light = ACT_ALTERNATE_LIGHT(actor);
    }
    {
        float light_x = light->x;
        float light_z = light->z;
        work->flatten.elements[0][0] = 1.0f;
        work->flatten.elements[0][1] = 0.0f;
        work->flatten.elements[0][2] = 0.0f;
        work->flatten.elements[0][3] = 0.0f;
        work->flatten.elements[1][0] = -light_x;
        work->flatten.elements[1][1] = 0.0f;
        work->flatten.elements[1][2] = -light_z;
        work->flatten.elements[1][3] = 0.0f;
        work->flatten.elements[2][0] = 0.0f;
        work->flatten.elements[2][1] = 0.0f;
        work->flatten.elements[2][2] = 1.0f;
        work->flatten.elements[2][3] = 0.0f;
        work->flatten.elements[3][0] = light_x;
        work->flatten.elements[3][1] = 1.0f;
        work->flatten.elements[3][2] = light_z;
        work->flatten.elements[3][3] = 0.0f;
    }
    /* Use the first definition whose kind mask matches the actor kind. */
    actor_kind = actor->kind;
    for (entry = x2_dropShadowContactDefinitions; entry->contacts != 0; entry++) {
        if ((actor_kind & entry->kind_mask) == entry->kind_value) {
            contacts = entry->contacts;
            while (contacts->matrix_index != SHADOW_CONTACT_END) {
                /* Draws one run of contact records and returns the record after it. */
                contacts = x2_DrawDropShadowSub(actor, work, contacts);
            }
            break;
        }
    }
    act_shadow_emit_drop_end(x2_sRender.display_buffer_base | SHADOW_RENDER_STATE_FLAG);
}

extern const DropShadowQuadIndexTable x2_dropCircleQuadIndices;

void x2_DrawDropCircle(XenoActor *actor) {
    ActDropShadowWorkspace *scratch = &actShadowWork.drop;
    Vector4 *vertices = scratch->vertices;
    float *center = scratch->temporary.component;
    float radius;
    float corner;
    float ground;
    int camera;
    int visible;
    int i;
    DropShadowQuadIndexTable indices;
    DropShadowSourceVertex *projected;
    PxyHeader *model;

    act_shadow_emit_drop_begin((int)(actor->drawParam * SHADOW_ALPHA_SCALE), x2_sRender.display_buffer_base);
    for (camera = 0; camera < SHADOW_CAMERA_SLOT_COUNT; camera++) {
        if (x2_xglStudioGetCamera2(camera)->active == 1) {
            break;
        }
    }
    scratch->camera_index = camera;
    center[0] = actor->position.x;
    center[2] = actor->position.z;
    if (actor->collision.distance == GROUND_HEIGHT_NONE) {
        center[1] = actor->position.y + SHADOW_GROUND_LIFT;
    } else {
        center[1] = actor->collision.distance + SHADOW_GROUND_LIFT;
    }
    if (actor->pGlobalMat != 0) {
        if (actor->vector80.x != 0.0f || actor->vector80.y != 0.0f ||
            actor->vector80.z != 0.0f) {
            x2_xglVectorMulMat(&scratch->temporary.vector, actor->localMatrix.m, &actor->vector80);
            model = actor->rsrc[XAct_Rsrc_MDL];
            if (model != 0 && model->magic[0] == 'p' && model->magic[1] == 'x' && model->magic[2] == 'y') {
                /* The lowest joint height (matrix translation y) is the ground under the circle. */
                ActShadowMatrixView *joint = &ACT_SHADOW_MATRICES(actor)[2];
                ground = SHADOW_GROUND_SEARCH_START;
                i = model->nJointMatrix;
                if (i > 0) {
                    int remaining = i;
                    do {
                        if (joint->shadow.elements[3][1] + actor->position.y < ground) {
                            ground = joint->shadow.elements[3][1] + actor->position.y;
                        }
                        joint++;
                        remaining--;
                    } while (remaining != 0);
                }
                center[1] = ground;
            }
        }
    }
    radius = actor->radius;
    /* Vertices 0-7 form the ring at the ground height; 8-15 copy their x/z below it. */
    vertices[4].x = vertices[5].x = center[0];
    corner = radius * SHADOW_RING_CORNER_SCALE;
    vertices[0].x = vertices[2].x = center[0] + corner;
    vertices[1].x = vertices[3].x = center[0] - corner;
    vertices[6].x = center[0] + radius;
    vertices[7].x = center[0] - radius;
    vertices[0].y = vertices[1].y = vertices[2].y = vertices[3].y = vertices[4].y = vertices[5].y = vertices[6].y =
        vertices[7].y = center[1] + 0.2f;
    vertices[6].z = vertices[7].z = center[2];
    vertices[0].z = vertices[1].z = center[2] + corner;
    vertices[2].z = vertices[3].z = center[2] - corner;
    vertices[4].z = center[2] + radius;
    vertices[5].z = center[2] - radius;
    vertices[0].w = vertices[1].w = vertices[2].w = vertices[3].w = vertices[4].w = vertices[5].w = vertices[6].w =
        vertices[7].w = 1.0f;
    vertices[8].x = vertices[0].x;
    vertices[8].z = vertices[0].z;
    vertices[9].x = vertices[1].x;
    vertices[9].z = vertices[1].z;
    vertices[10].x = vertices[2].x;
    vertices[10].z = vertices[2].z;
    vertices[11].x = vertices[3].x;
    vertices[11].z = vertices[3].z;
    vertices[12].x = vertices[4].x;
    vertices[12].z = vertices[4].z;
    vertices[13].x = vertices[5].x;
    vertices[13].z = vertices[5].z;
    vertices[14].x = vertices[6].x;
    vertices[14].z = vertices[6].z;
    vertices[15].x = vertices[7].x;
    vertices[15].z = vertices[7].z;
    vertices[8].y = vertices[9].y = vertices[10].y = vertices[11].y = vertices[12].y = vertices[13].y = vertices[14].y =
        vertices[15].y = center[1] - 0.5f;
    vertices[8].w = vertices[9].w = vertices[10].w = vertices[11].w = vertices[12].w = vertices[13].w = vertices[14].w =
        vertices[15].w = 1.0f;
    x2_xglRotTransPersN(scratch->projection.screen, 0, scratch->vertices, 16, scratch->camera_index);
    projected = scratch->projection.vertices;
    visible = 0;
    for (i = 0; i < SHADOW_VERTEX_COUNT; i++, projected++) {
        if ((projected->point.x & SCREEN_CLIP_MASK) != 0) {
            projected->valid = 0;
        } else if ((projected->point.y & SCREEN_CLIP_MASK) != 0) {
            projected->valid = 0;
        } else if (projected->point.z < 0) {
            projected->valid = 0;
        } else {
            visible = 1;
        }
    }
    if (visible == 0) {
        return;
    }
    scratch->alpha = (u8)(int)(actor->drawParam * SHADOW_ALPHA_SCALE);
    scratch->frame = SHADOW_RENDER_STATE_FLAG | x2_sRender.display_buffer_base;
    indices = x2_dropCircleQuadIndices;
    if (x2_DrawDropShadowSubChk(scratch, &indices.quad_indices[0][0], 0, SHADOW_CIRCLE_QUAD_COUNT) != 0) {
        x2_DrawDropShadowSubBack(scratch, SHADOW_CIRCLE_QUAD_COUNT, 0);
        act_shadow_emit_drop_texflush();
        x2_DrawDropShadowSubFront(scratch, SHADOW_CIRCLE_QUAD_COUNT);
        x2_DrawDropShadowSubBack(scratch, SHADOW_CIRCLE_QUAD_COUNT, 128);
        act_shadow_emit_drop_end(x2_sRender.display_buffer_base | SHADOW_RENDER_STATE_FLAG);
    }
}

void x2_ACT_DrawShadowBegin(void) {
    act_shadow_emit_begin(x2_sRender.display_buffer_base);
}

void x2_ACT_DrawShadowEnd(void) {
    act_shadow_emit_end();
}

const DropShadowQuadIndexTable x2_dropCircleQuadIndices = {
    {
        {4, 0, 1, 6},
        {1, 6, 7, 2},
        {7, 2, 3, 5},
        {12, 9, 8, 15},
        {8, 15, 14, 11},
        {14, 11, 10, 13},
        {0, 4, 8, 12},
        {4, 1, 12, 9},
        {1, 7, 9, 15},
        {7, 3, 15, 11},
        {3, 5, 11, 13},
        {5, 2, 13, 10},
        {2, 6, 10, 14},
        {6, 0, 14, 8},
    },
};

/* Draws the shadow selected by shadow_type. Types 0-3 and 8-9 draw nothing, 4 and
 * every value from 10 up draw a circle shadow, 5 a Zelda shadow, 6 a drop circle and
 * 7 a drop shadow. */
void x2_ACT_DrawShadow(XenoActor *actor) {
    if (actor->pMotionGlobalMat == 0) {
        return;
    }
    /* With the render services' own shadows the actor's model casts its shadow from its geometry. */
    if (x2_frame_dynamic_shadows()) {
        /* Attached child actors (weapons, shields, accessories) share their parent's batch and
         * follow its shadow casting via batch_root_packet() in pxy_packet_state.c. Do not let a
         * child's default CFE shadowType cast a detached shadow when the parent does not. */
        if (actor->parent != 0)
            return;
        switch (actor->shadowType) {
        case 0:
            /* Field NPCs/characters and CFE cutscene characters/mechs often have shadowType 0 to
             * save PS2 shadow passes (or because PS2's small drop-circle shadow did not fit); let
             * visible opaque character/mech/enemy actors cast dynamic shadows too. */
            if (!(actor->drawFlags & 4) && !(actor->drawFlags & 0x8000000) && actor->alpha >= 0.5f &&
                ((actor->kind >= 0x10000 && actor->kind <= 0x6FFFF) ||
                 (actor->kind >= 0x80000 && actor->kind <= 0x8FFFF))) {
                x2_pxyMarkShadowCaster(actor->rsrc[XAct_Rsrc_MDL]);
            }
            break;
        case 1:
        case 2:
        case 3:
        case 8:
        case 9: break;
        case SHADOW_TYPE_DROP_CIRCLE:
            /* CFE loads map objects (RES_KIND_MOBJ = 0x70000, e.g. cockpit interiors like mobj037)
             * with default shadowType = 6 (a small ground circle on PS2). Do not turn an enclosing
             * map-object structure into a 3D shadow caster from that default drop-circle mode. */
            if ((actor->kind & 0xFF0000) == 0x70000)
                break;
            x2_pxyMarkShadowCaster(actor->rsrc[XAct_Rsrc_MDL]);
            break;
        default: x2_pxyMarkShadowCaster(actor->rsrc[XAct_Rsrc_MDL]); break;
        }
        return;
    }
    switch (actor->shadowType) {
    default:
    case SHADOW_TYPE_CIRCLE: x2_DrawCircleShadow(actor); break;
    case SHADOW_TYPE_ZELDA: x2_DrawZeldaShadow(actor); break;
    case SHADOW_TYPE_DROP_CIRCLE: x2_DrawDropCircle(actor); break;
    case SHADOW_TYPE_DROP_SHADOW: x2_DrawDropShadow(actor); break;
    case 0:
    case 1:
    case 2:
    case 3:
    case 8:
    case 9: break;
    }
}

u8 x2_shadowCirclePointFlags[16] = {
    0x02, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x02, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
};

static DropShadowContactRecord dropShadowContactSmallTable[32] = {
    {2, {{8, 10}}},
    {7, {{5, 7}}},
    {8, {{3, 5}}},
    {9, {{3, 5}}},
    {10, {{3, 5}}},
    {SHADOW_CONTACT_END, {.terminal = {10, 0}}},
    {2, {{8, 10}}},
    {3, {{5, 7}}},
    {4, {{3, 5}}},
    {5, {{3, 5}}},
    {6, {{3, 5}}},
    {SHADOW_CONTACT_END, {.terminal = {10, 0}}},
    {11, {{8, 10}}},
    {12, {{6, 8}}},
    {13, {{8, 10}}},
    {28, {{3, 5}}},
    {29, {{8, 10}}},
    {SHADOW_CONTACT_END, {.terminal = {-25, 1}}},
    {14, {{3, 5}}},
    {21, {{3, 5}}},
    {22, {{4, 6}}},
    {23, {{3, 5}}},
    {24, {{4, 6}}},
    {SHADOW_CONTACT_END, {.terminal = {15, 0}}},
    {14, {{3, 5}}},
    {15, {{4, 6}}},
    {16, {{3, 5}}},
    {17, {{4, 6}}},
    {SHADOW_CONTACT_END, {.terminal = {15, 0}}},
    {SHADOW_CONTACT_END, {.terminal = {0, 0}}},
    {0, {{0, 0}}},
    {0, {{0, 0}}},
};

static DropShadowContactRecord dropShadowContactLargeTable[29] = {
    {2, {{80, 100}}},
    {9, {{50, 70}}},
    {10, {{30, 50}}},
    {12, {{30, 50}}},
    {13, {{30, 50}}},
    {SHADOW_CONTACT_END, {.terminal = {10, 0}}},
    {2, {{80, 100}}},
    {3, {{50, 70}}},
    {4, {{30, 50}}},
    {6, {{30, 50}}},
    {7, {{30, 50}}},
    {SHADOW_CONTACT_END, {.terminal = {10, 0}}},
    {15, {{80, 100}}},
    {16, {{60, 80}}},
    {17, {{80, 100}}},
    {34, {{30, 50}}},
    {35, {{80, 100}}},
    {SHADOW_CONTACT_END, {.terminal = {-25, 1}}},
    {18, {{30, 50}}},
    {26, {{30, 50}}},
    {28, {{40, 60}}},
    {31, {{40, 60}}},
    {SHADOW_CONTACT_END, {.terminal = {15, 0}}},
    {18, {{30, 50}}},
    {20, {{40, 60}}},
    {23, {{40, 60}}},
    {SHADOW_CONTACT_END, {.terminal = {15, 0}}},
    {SHADOW_CONTACT_END, {.terminal = {0, 0}}},
    {0, {{0, 0}}},
};

DropShadowContactDefinition x2_dropShadowContactDefinitions[3] = {
    {0xffff4000, 0x00010000, dropShadowContactSmallTable},
    {0xffff4000, 0x00014000, dropShadowContactLargeTable},
    {0, 0, 0},
};
