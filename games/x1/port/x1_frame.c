/* The frame being built, see x1_frame.h. */
#include "x1_frame.h"

#include "zohar/zr_scene.h"
#include "zohar/zrt.h"
#include "main/xgl_thread.h"

static const ZGameRunArgs *session_override;
static ZrFrame *current;
static uint32_t flips;
static uint32_t logic_flips;
static uint32_t camera_cuts;

/* The anchor of the interface draws that follow (x1_frame_anchor_set). */
static int current_anchor;
static int applied_anchor; /* the one the draws take now (x1_frame_anchor_apply) */

/* The clear recorded at the start of every frame. */
static int clear_color;
static int clear_depth;
static uint32_t clear_rgba;

/* The session of the running program. A test that brings its own session does not link the module. */
extern const ZGameRunArgs *x1_session(void) __attribute__((weak));

const ZGameRunArgs *x1_frame_session(void) {
    if (session_override)
        return session_override;
    return x1_session ? x1_session() : 0;
}

void x1_frame_session_set(const ZGameRunArgs *args) {
    session_override = args;
    current = 0;
    flips = 0;
    logic_flips = 0;
    camera_cuts = 0;
    current_anchor = applied_anchor = ZR_ANCHOR_CENTRE;
}


/* The clear comes first in the frame, so everything drawn later lands on top of it. The
 * original sent its clear sprite to the hardware ahead of the frame's packet list. */
static void begin(void) {
    const ZGameRunArgs *session = x1_frame_session();

    /* A test without a render context draws nothing. */
    if (session == 0 || session->render == 0)
        return;
    current = zr_frame_begin(session->render);
    zr_frame_set_anchor(current, applied_anchor);
    /* PORT: the screen-space reflections follow the reflection strips of Episode I's places and
     * models (video.reflections). */
    zr_frame_reflections(current);
    if (clear_color || clear_depth)
        zr_clear(current, clear_color, clear_depth, clear_rgba);
}

ZrFrame *x1_frame_current(void) {
    if (!current)
        begin();
    return current;
}

void x1_frame_set_clear(int color, int depth, uint32_t rgba) {
    clear_color = color;
    clear_depth = depth;
    clear_rgba = rgba;
}

void x1_frame_flip(void) {
    const ZGameRunArgs *session = x1_frame_session();
    ZrFrame *frame = x1_frame_current();

    if (frame != 0)
        zr_frame_submit(frame);
    flips++;
    /* A frame starts with its draws in the middle of the picture. */
    current_anchor = applied_anchor = ZR_ANCHOR_CENTRE;
    /* The limit of an automated run counts logic frames, so that a run lasts the same game time
     * at every frame rate. */
    if (x1_StepDrawTick)
        logic_flips++;
    current = 0;
    begin();
    if (session != 0 && session->frame_limit > 0 && logic_flips >= (uint32_t)session->frame_limit)
        zrt_coop_request_exit(Z_EXIT_QUIT);
}

void x1_frame_repeat(void) {
    const ZGameRunArgs *session = x1_frame_session();

    /* A frame starts from the picture of the frame before it: one without draws shows that
     * picture again. The frame being built stays open for the next one. */
    if (session != 0 && session->render != 0)
        zr_frame_submit(zr_frame_begin(session->render));
    flips++;
    /* A frame starts with its draws in the middle of the picture. */
    current_anchor = applied_anchor = ZR_ANCHOR_CENTRE;
    if (x1_StepDrawTick)
        logic_flips++;
    if (session != 0 && session->frame_limit > 0 && logic_flips >= (uint32_t)session->frame_limit)
        zrt_coop_request_exit(Z_EXIT_QUIT);
}

/* The frame being built, or null without a session to draw for. */
static ZrFrame *frame_if_drawing(void) {
    const ZGameRunArgs *session = x1_frame_session();

    return session != 0 && session->render != 0 ? x1_frame_current() : 0;
}

int x1_frame_picture_width(void) {
    /* The width of the frame being built: one width for everything the frame draws, whenever the
     * option changes. */
    return zr_frame_picture_width(frame_if_drawing());
}

int x1_frame_picture_extend(void) {
    return (x1_frame_picture_width() - ZR_GAME_WIDTH) / 2;
}

int x1_frame_soft_copies(void) {
    return zr_frame_soft_copies(frame_if_drawing());
}

void x1_frame_anchor_set(int anchor) {
    current_anchor = applied_anchor = anchor;
    zr_frame_set_anchor(frame_if_drawing(), anchor);
}

int x1_frame_anchor(void) {
    return current_anchor;
}

int x1_frame_anchor_shift(int anchor) {
    ZrFrame *frame = frame_if_drawing();
    const int extend = zr_frame_picture_extend(frame), edge = zr_frame_picture_edge(frame);

    switch (anchor) {
    case ZR_ANCHOR_LEFT: return extend - edge;
    case ZR_ANCHOR_RIGHT: return extend + edge;
    case ZR_ANCHOR_PICTURE: return 0;
    default: return extend;
    }
}

int x1_frame_span_widening(void) {
    return x1_frame_anchor_shift(ZR_ANCHOR_RIGHT) - x1_frame_anchor_shift(ZR_ANCHOR_LEFT);
}

void x1_frame_anchor_apply(int anchor) {
    applied_anchor = anchor;
    zr_frame_set_anchor(frame_if_drawing(), anchor);
}

int x1_frame_anchor_applied(void) {
    return applied_anchor;
}

void x1_frame_layer_begin(int layer) {
    zr_frame_layer_begin(frame_if_drawing(), layer);
}

void x1_frame_layer_end(void) {
    zr_frame_layer_end(frame_if_drawing());
}

void x1_frame_set_cinema(int enabled) {
    ZrFrame *frame = frame_if_drawing();

    if (frame != 0)
        zr_frame_set_cinema(frame, enabled);
}

void x1_frame_camera_cut(void) {
    camera_cuts++;
}

uint32_t x1_frame_camera_cuts(void) {
    return camera_cuts;
}

uint32_t x1_frame_flips(void) {
    return flips;
}

int x1_frame_dynamic_shadows(void) {
    const ZGameRunArgs *session = x1_frame_session();

    return session != 0 && session->render != 0 && zr_scene_shadows(session->render) == ZR_SHADOWS_DYNAMIC;
}
