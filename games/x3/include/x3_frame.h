/* The frame being built: the port's stand-in for the original's current packet list.
 *
 * Game code draws into the frame that x3_frame_current returns. The render step ends it once
 * per frame with x3_frame_flip, which hands it to the render services and begins the next one. */
#ifndef X3_FRAME_H
#define X3_FRAME_H

#include "zohar/zgame.h"
#include "zohar/zr.h"

/* Capture slot that stands for the original's flip buffer, the third picture buffer that
 * kept a finished picture for cross-fades. */
#define X3_FRAME_CAPTURE_FLIP 0
/* Capture slot for a copy of the picture that an effect reads while it draws over it. */
#define X3_FRAME_CAPTURE_WORK 1
/* Capture slot for the picture as the screen effects left it in the frame before: the original's
 * other picture buffer, which still held that frame while the next one was drawn. */
#define X3_FRAME_CAPTURE_LAST 2
/* Capture slot for the scratch page of the effects (the start of texture memory, which the
 * original's glow and break effects drew reduced copies of the picture into). */
#define X3_FRAME_CAPTURE_TEXTURE 3
/* Capture slot that holds the picture of the last logic frame until the next one reads it as
 * the frame before (gs_queue.c). */
#define X3_FRAME_CAPTURE_LAST_NEXT 4
/* Capture slot for a copy of the page the effects draw into, for a draw that reads that page while
 * it draws into it (gs_queue.c). */
#define X3_FRAME_CAPTURE_PAGE_COPY 5
/* Capture slot for the last finished picture: the original's picture buffer on show, which
 * xglRenderCopyDisp2Draw copied into the one being drawn. The flip buffer is not that picture:
 * the glow draws its glowing parts into it. */
#define X3_FRAME_CAPTURE_SHOWN 6
/* The picture under the pause screen of a movie (game_pause_disp.c). */
#define X3_FRAME_CAPTURE_PAUSE 7
/* Capture slots of the two spare pages that the screen effects use at half size besides the
 * texture page (aux_page and aux_page2 of the render state block, x3_page.h). */
#define X3_FRAME_CAPTURE_AUX 8
#define X3_FRAME_CAPTURE_AUX2 9
/* Capture slots of the two 1x native-resolution scratch pages used by the echo blur pyramid when
 * internal resolution scale > 1x (x3_page.h). Needs ZR_CAPTURE_SLOTS of at least 12. */
#define X3_FRAME_CAPTURE_ECHO_WORK 10
#define X3_FRAME_CAPTURE_ECHO_TEX 11

/* The session the frame code draws for: the one given to x3_frame_session_set, or else the
 * running module's session. */
const ZGameRunArgs *x3_frame_session(void);
/* Makes args the session, for a program that drives the game code without the module's run
 * function. Null returns to the module's session. Call it while no frame is being built. */
void x3_frame_session_set(const ZGameRunArgs *args);

/* The frame that drawing code adds to. Begins one when none is open. Null while the draws are
 * muted (x3_frame_mute: a menu page that the logic frame runs before the picture shows it). Code that keeps something for later from the shape
 * of the picture (its width, the sides of a wide picture) reads it with x3_frame_picture_width and
 * x3_frame_picture_extend, which answer also then: kept from a null frame, it would be the 4:3
 * picture's (the break effect's shards once covered only the 4:3 middle above 30 pictures a second). */
ZrFrame *x3_frame_current(void);
/* Mutes the draws (1) or lets them through again (0): drawing code that runs only for what it
 * changes in the game's state (a menu page that the logic frame runs and the picture does not show
 * yet, main/step_loop.h) draws into no frame. */
void x3_frame_mute(int mute);
/* What every new frame starts with: a clear of the color, of the depth, of both or of
 * neither. rgba has red in the low byte and alpha on the original scale. */
void x3_frame_set_clear(int color, int depth, uint32_t rgba);
/* Hands the frame being built to the render services and begins the next one. Asks the
 * threads to exit when the session's frame limit is reached. */
void x3_frame_flip(void);
/* Hands over a frame without draws in place of the frame being built, which stays open: the
 * picture of the frame before is shown again. For a turn in which the game drew nothing new.
 * Counts as a flip. */
void x3_frame_repeat(void);
/* Frames handed over so far. */
uint32_t x3_frame_flips(void);
/* Whether the frames are drawn with the render services' own shadows (video.shadows = dynamic,
 * zr_scene_shadows): the game's own shadows are then left out and its models cast from their geometry. */
int x3_frame_dynamic_shadows(void);
/* Frames handed over that the game drew: the flips without the repeats of the picture before.
 * What keeps a picture for the frames that follow it counts these. */
uint32_t x3_frame_drawn(void);
/* The drawn frames that held the start of a logic frame, as the frame being built sees them: a
 * draw run between two logic frames (x3_StepDrawRun) sees the count of the logic frame that it
 * draws again. The same as x3_frame_drawn while every frame is a whole logic frame. */
uint32_t x3_frame_drawn_logic(void);

/* Marks the draws added from now on as a layer of the picture (ZR_LAYER_, zr_frame_layer_begin)
 * until the matching end. Nothing without a session, as for a program that only runs game code. */
void x3_frame_layer_begin(int layer);
/* The picture's width in drawing units: 512 for the original picture, more for a wider one, in
 * which the original's 512 lie in the middle. And how far it runs beyond them on each side. */
int x3_frame_picture_width(void);
int x3_frame_picture_extend(void);
/* The pieces a soft copy of the picture is spread into in the frame being built
 * (zr_frame_soft_copies): 1 without a session to draw for. */
int x3_frame_soft_copies(void);
/* Where the 2D draws that follow lie across a picture wider than the original's (ZR_ANCHOR_ of
 * zohar/zr.h): the code of an interface element sets its anchor before it draws or prints and
 * sets ZR_ANCHOR_CENTRE again after. Text and draws that are queued keep the anchor of the moment
 * they were queued. Without effect on the original picture. */
void x3_frame_anchor_set(int anchor);
int x3_frame_anchor(void);
/* For a queue that draws later: makes an anchor current for the draws of one queued record
 * without changing what x3_frame_anchor gives. x3_frame_anchor_applied returns the anchor
 * currently in effect for draws (the last set or applied anchor). */
void x3_frame_anchor_apply(int anchor);
int x3_frame_anchor_applied(void);
/* How far right of its place in the original picture a point of an element with the given
 * anchor lies in the coordinates of the wide picture (0 at its left edge): for code that places
 * something in those coordinates (a camera's window) inside an anchored element. 0 for the
 * original picture. */
int x3_frame_anchor_shift(int anchor);
/* How much wider than in the original picture an element drawn with ZR_ANCHOR_SPAN is: what
 * its right edge moves right and its left edge moves left together. 0 for the original picture. */
int x3_frame_span_widening(void);
void x3_frame_layer_end(void);
/* Enables (1) or disables (0) cinematic post-processing for the frame being built
 * (zr_frame_set_cinema). Nothing without a session. */
void x3_frame_set_cinema(int enabled);

/* Keeping the 2D draws of code that runs once per logic frame for the frames between two logic
 * frames (zr_frame_keep_begin and the functions after it): the render step keeps what its hooks
 * and the text of a logic frame draw and draws it again in a draw run (x3_StepDrawRun). Nothing
 * happens while every frame is a whole logic frame (zstep_active is 0). */
enum {
    X3_KEEP_FONT = 0,
    X3_KEEP_RENDER_HOOKS = 1,
    /* The 21 final packet callbacks of the render state (xgl_render.c). */
    X3_KEEP_RENDER_HOOK_COUNT = 21,
    /* The battle's draw hook: the tables drawn before the object table, and the tasks after it. */
    X3_KEEP_BATTLE_TABLES = X3_KEEP_RENDER_HOOKS + X3_KEEP_RENDER_HOOK_COUNT,
    X3_KEEP_BATTLE_TASKS,
    /* The text that a logic frame queued before the flush of the message slots (msgWindowFlush). */
    X3_KEEP_MSG_TEXT
};
void x3_frame_keep_begin(void);
void x3_frame_keep_end(int slot);
void x3_frame_keep_replay(int slot);

/* The game's count of camera cuts, which the scene views carry (ZrViewCamera.cut): the places
 * where what the cameras show does not follow on from the frame before call x3_frame_camera_cut. */
void x3_frame_camera_cut(void);
uint32_t x3_frame_camera_cuts(void);

#endif
