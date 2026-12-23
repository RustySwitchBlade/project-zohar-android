#include "x1_step_audit.h"
#include "common.h"
#include "main/xgl_2.h"
#include "shared.h"
#include "main/xgl_thread.h"
#include "main/xgl_packet.h"
#include "main/Undulate.h"
#include "main/nml_model_set.h"
#include "main/xgl_pad.h"
#include "main/xgl_studio.h"
#include "main/xgl_render.h"
#include "xgl_render.h"
#include "x1_frame.h"
#include "x1_freecam.h"
#include "x1_pick.h"
#include "zohar/zr.h"
#include "zohar/zrt.h"

/*
 * Frame control: the render thread's step that finishes the frame the game threads drew
 * into, paces the game and starts the next frame.
 *
 * The original collected a frame as a list of hardware packets, closed the list here, waited
 * for the vertical sync, exchanged its two picture buffers and started the transfer of the
 * list. The port collects a frame of the render services (x1_frame_current), adds the late
 * layers in the same order, waits on the frame clock and hands the frame over
 * (x1_frame_flip) where the original started the transfer.
 */

/* Display resolution table rows (asDispReso / asVramBase). */
#define RENDER_RESO_640 0
#define RENDER_RESO_512 1
#define RENDER_RESO_448 2
#define RENDER_RESO_384 3
#define RENDER_RESO_320 4
#define RENDER_RESO_256 5
#define RENDER_COUNT_RESO 6
#define RENDER_HEIGHT 448

/* The original's codes of its picture formats: 32 bits of color, 24 bits of depth. Files
 * that are not ported yet still read them from sRender.reso. */
#define RENDER_FORMAT_COLOR_32 0
#define RENDER_FORMAT_DEPTH_24 49

/* ScanLineInterpolate modes. */
#define SCANLINE_INTERP_OFF 0
#define SCANLINE_INTERP_CIRCUIT_BLEND 1 /* second display circuit shifted one line and blended */
#define SCANLINE_INTERP_PACKET 2        /* the picture drawn over itself one line higher */
/* Weight of the blended circuit, 128 for one half. */
#define RENDER_CIRCUIT_BLEND_ALPHA 0x80

/*
 * Where the default display settings put a picture of 512 by 448 on an NTSC screen: the
 * position, five output dots per pixel, and the size in output dots less one. Other files
 * read these from DispEnv.display1, the camera for its aspect correction.
 */
#define RENDER_DISPLAY_X 636
#define RENDER_DISPLAY_Y 50
#define RENDER_DISPLAY_DOTS 2560

/*
 * s_nClearFrame: ClearOn sets RENDER_CLEAR_ON, which counts down to RENDER_CLEAR_DRAW.
 * The clear is drawn while the value is RENDER_CLEAR_DRAW, until ClearOff.
 */
#define RENDER_CLEAR_OFF 0
#define RENDER_CLEAR_DRAW 1
#define RENDER_CLEAR_ON 2

/* Fields per frame: the render thread waits for two, and a third means the frame ran late. */
#define RENDER_VSYNC_PER_FRAME 2
#define RENDER_VSYNC_LATE 3
/* The final-packet callback table. */
#define RENDER_FINAL_CALLBACK_COUNT 8

/* Default clear colour: black with alpha 0x80. */
#define RENDER_CLEAR_COLOR_DEFAULT 0x80000000
/* Alpha 0x80 is 1.0. */
#define RENDER_ALPHA_OPAQUE 0x80
/* Scale of the 0..1 fade components to bytes (alpha is 0..0x80). */
#define RENDER_FADE_COLOR_SCALE 255.0f
#define RENDER_FADE_ALPHA_SCALE 128.0f
/* The nearest depth value of the 24-bit depth buffer. */
#define RENDER_DEPTH_NEAREST 0xFFFFFF

/* One row of asVramBase: the buffer identities of a resolution, in the order of sRender
 * from depth_base to unmodeled_1c. */
typedef struct XglRenderVram {
    u16 depth_base;
    u16 unmodeled_0a[3];
    u16 width;
    u16 height;
    u16 flip_base;
    u16 unmodeled_16[2];
    u16 texture_buffer_base;
    u16 unmodeled_1c[2];
} XglRenderVram;

extern void x1_xglRenderSetReso(int index);
extern void x1_xglStudioPictureWidth(int before, int now);
extern int x1_nmlModelIsBackBufferRequest(void);
static void xglRenderMove(void);
extern void x1_xglSendSePacket(void);
extern void x1_nmlModelSendPacketChangeSignal(void);
extern void x1_sefDrawEffect3D(void);
extern void x1_xglFontFlush(void);

static int s_nGblFadeInit = 0;

/*
 * Global fade colour as one packed int: red, green and blue as bytes 0 to 2 and
 * alpha as byte 3, each scaled from 0..1 by xglRenderGlobalFadeSet.
 */
static int s_nGblFade = 0;

static int s_nClearFrame = 0;

int x1_FrameCount = 0;

int x1_LoopCount = 0;

/* Display fields counted since the render thread last waited. The original counted them in
 * an interrupt handler, see xglRenderSyncMove. */
u32 x1_VSyncCount = 0;

int x1_ScanLineInterpolate = 0;

int x1_xglRenderRepeat = 0;

static const XglRenderReso asDispReso[RENDER_COUNT_RESO] = {
    {RENDER_FORMAT_DEPTH_24, RENDER_FORMAT_COLOR_32, 640, RENDER_HEIGHT},
    {RENDER_FORMAT_DEPTH_24, RENDER_FORMAT_COLOR_32, 512, RENDER_HEIGHT},
    {RENDER_FORMAT_DEPTH_24, RENDER_FORMAT_COLOR_32, 448, RENDER_HEIGHT},
    {RENDER_FORMAT_DEPTH_24, RENDER_FORMAT_COLOR_32, 384, RENDER_HEIGHT},
    {RENDER_FORMAT_DEPTH_24, RENDER_FORMAT_COLOR_32, 320, RENDER_HEIGHT},
    {RENDER_FORMAT_DEPTH_24, RENDER_FORMAT_COLOR_32, 256, RENDER_HEIGHT},
};

static const XglRenderVram asVramBase[RENDER_COUNT_RESO] = {
    {0x0000, {0x008C, 0x0118, 0x01A4}, 0x008C, 0x0118, 0x01A4, {0x0230, 0x02BC}, 0x01A4, {0x01C4, 0x01E4}},
    {0x0000, {0x0070, 0x00E0, 0x0150}, 0x0070, 0x00E0, 0x0150, {0x01C0, 0x0230}, 0x01C0, {0x01E0, 0x0200}},
    {0x0000, {0x0062, 0x00C4, 0x0126}, 0x0062, 0x00C4, 0x0126, {0x0188, 0x01EA}, 0x0188, {0x01A8, 0x01C8}},
    {0x0000, {0x0054, 0x00A8, 0x00FC}, 0x0054, 0x00A8, 0x00FC, {0x0150, 0x01A4}, 0x01A4, {0x01C4, 0x01E4}},
    {0x0000, {0x0046, 0x008C, 0x00D2}, 0x0046, 0x008C, 0x00D2, {0x0118, 0x015E}, 0x01A4, {0x01C4, 0x01E4}},
    {0x0000, {0x0038, 0x0070, 0x00A8}, 0x0038, 0x0070, 0x00A8, {0x00E0, 0x0118}, 0x0150, {0x0170, 0x0190}},
};

GsDrawPacket x1_DrawEnv = {{0}};

GsDispEnv x1_DispEnv = {0};

GsClearPacket x1_ClearEnv = {.value = {{0}}};

XglRenderState x1_sRender = {0};

/*
 * Exchanges the display and flip buffer identities. The original also pointed the drawing
 * of both contexts at the new display buffer. No file calls this function, and the render
 * services have one game target, so only the bookkeeping remains.
 */
void x1_xglRenderDrawFlip(void) {
    u16 previous_base;

    previous_base = x1_sRender.display_buffer_base;
    x1_sRender.display_buffer_base = x1_sRender.flip_base;
    x1_sRender.flip_base = previous_base;
}

/*
 * The original copied the displayed buffer into the draw buffer at once, so that a frame
 * that draws no scene still shows the last picture after the next buffer exchange. The
 * render services have one game target and every frame starts from the picture of the frame
 * before, so the copy has already happened. Callers select the depth-only clear first
 * (xglRenderClearDepth), which keeps that picture. Nothing remains to do.
 */
void x1_xglRenderCopyDisp2Draw(void) {}

/*
 * Keeps the picture for a later cross-fade. The original added to the packet a copy of the
 * last finished picture into the flip buffer. Here the game target, as it is at this point
 * of the frame being built, goes to the capture slot that stands for the flip buffer. While
 * the depth-only clear is selected that is the last finished picture plus what the frame
 * has drawn so far.
 */
void x1_xglRenderDrawFlipPk(XglPacket *packet) {
    ZrFrame *frame = x1_frame_current();

    (void)packet;
    if (frame != 0) {
        zr_target_capture(frame, X1_FRAME_CAPTURE_FLIP);
    }
}

static void xglRenderSyncInit(void) {
    x1_VSyncCount = 0;
}

/*
 * Waits until the frame has lasted two display fields (one when FLAG_FRAME_60 is set),
 * ending on an even field. frame_delta is set when three or more fields went by.
 *
 * The original counted vertical syncs in an interrupt handler, xglRenderVSyncCallback, and
 * polled the counter here. The frame clock now does the waiting and reports the extra
 * fields, and the counter is rebuilt from its answer: the fields waited for plus the late
 * ones. In the 60 Hz mode the original waited for one sync and left the counter alone, so
 * the counter keeps growing there and the first frame after that mode counts as late.
 *
 * The handler had a second duty. At the second sync of a frame it set frame_status when the
 * hardware was still busy with the packet list of the frame before. The render services
 * take a whole frame at the hand-over, so that condition cannot occur and frame_status
 * stays 0.
 */
static void xglRenderSyncMove(void) {
    int late = 0;
    ZstepSpan span = x1_xglStepHandedSpan();

    x1_step_test_delay();

    /* A frame shorter than a logic frame lasts its share of the two fields, or what it took
     * when nothing fixes the rate. A logic frame is counted when one began in it. */
    if (span.num != span.den || span.den == 1000000u) {
        if (zstep_measured()) {
            x1_xglStepElapsed(zrt_clock_mark_span(RENDER_VSYNC_PER_FRAME, span.ticks != 0));
        } else {
            /* A frame that took longer than its share (a slow moment, or a display that shows
             * fewer pictures than the rate asks for) tells the next one how long it was, and
             * the next one advances the game by that: the game keeps pace with the clock and
             * with the sound. */
            /* The wait is the rate's own period, also for a frame that advanced the game by
             * more to make up for a late one. */
            unsigned int num = zstep_logic_millihertz(), den = zstep_picture_millihertz();
            unsigned int planned = (unsigned int)(1000000ull * num / den);
            unsigned int actual = zrt_clock_wait_span(RENDER_VSYNC_PER_FRAME, num, den, span.ticks != 0, &late);

            x1_xglStepElapsed(actual > planned + planned / 16 ? actual : 0);
        }
        x1_VSyncCount = 0;
        return;
    }

    if (x1_FLAG_FRAME_60 == 1) {
        zrt_clock_wait_frame(1, &late);
        x1_VSyncCount += 1 + late;
        return;
    }

    zrt_clock_wait_frame(RENDER_VSYNC_PER_FRAME, &late);
    x1_VSyncCount += RENDER_VSYNC_PER_FRAME + late;
    /* The original first waited for a sync that began an even field and
     * then for the count, so every frame began on an even field: a frame that overran by one
     * field lasted four fields, not three. A late frame that ended on an odd field waits one
     * field more, which lengthens the same frame (zrt_clock_frame_count does not count it).
     * This only happens in a real-time run: a step run is never late.
     * In ZRT_CLOCK_AUDIO mode the frame clock is locked to the movie's audio stream, so waiting
     * for an extra interlaced field would turn a tiny overrun into a permanent slip behind audio. */
    if (zrt_clock_mode() != ZRT_CLOCK_AUDIO && zrt_clock_speed() <= ZRT_SPEED_NORMAL) {
        while (late & 1) {
            zrt_clock_wait_field(&late);
            x1_VSyncCount += 1 + late;
        }
    }

    if (x1_VSyncCount >= RENDER_VSYNC_LATE) {
        x1_sRender.frame_delta = 1;
    }
    x1_VSyncCount = 0;
}

/*
 * The original sent the drawing settings here every frame: the draw buffer and the depth
 * buffer of the frame, the drawing offset that centres the picture, a scissor of the whole
 * picture, the depth test "greater or equal", opaque alpha for texels without alpha, colour
 * clamping and no dithering. The render services have one game target and every drawing
 * call names its own state, so nothing is sent.
 */
void x1_xglRenderDrawEnvMove(void) {}

/* Sets the default display settings for the current resolution, with the second circuit
 * copied from the first and the display switched off. */
/* The width of the selected row of the resolution table. */
static int sResoTableWidth = 512;

static void xglRenderDispEnvInit(void) {
    int dots_per_pixel;

    memset(&x1_DispEnv, 0, sizeof(x1_DispEnv));
    /* The dots of a pixel are those of the resolution's own width: a wider picture has more
     * pixels of the same shape, not wider ones. */
    dots_per_pixel = (RENDER_DISPLAY_DOTS + sResoTableWidth - 1) / sResoTableWidth;
    x1_DispEnv.display1.field.dx = RENDER_DISPLAY_X;
    x1_DispEnv.display1.field.dy = RENDER_DISPLAY_Y;
    x1_DispEnv.display1.field.magh = dots_per_pixel - 1;
    x1_DispEnv.display1.field.magv = 0;
    x1_DispEnv.display1.field.dw = sResoTableWidth * dots_per_pixel - 1;
    x1_DispEnv.display1.field.dh = x1_sRender.reso.frame_height - 1;
    x1_DispEnv.pmode.en2 = 0;
    x1_DispEnv.dispfb2.value = x1_DispEnv.dispfb1.value;
    x1_DispEnv.display2.value = x1_DispEnv.display1.value;
    x1_DispEnv.extbuf = 0;
    x1_DispEnv.extdata = 0;
    x1_DispEnv.extwrite = 0;
}

/*
 * Applies the display settings for the frame that is about to be shown.
 *
 * The display switch: the original showed the picture through its second output circuit,
 * which xglRenderDispOn and xglRenderDispOff enable. With the circuit off the television
 * got the background colour while the game went on drawing. Here the frames of a switched
 * off display are still executed, so the game target stays up to date, but they are not
 * presented (zr_frame_hold). The window then keeps its last presented picture where the
 * original showed black. The game only uses the switch during start-up, before any frame
 * has been presented, where the two agree.
 *
 * The scan line modes: mode 1 showed the same buffer through both circuits, one of them a
 * line higher, mixed half and half, to calm the flicker of the interlaced picture. The
 * presenter reproduces that mix from the settings (zr_frame_line_blend), subject to the
 * player's choice: the port presents whole frames, so the mix only softens one-line detail
 * as it did on the television. The settings are also kept up to date because the defocus
 * effect saves and restores them.
 *
 * Mode 2 is the same mix made another way. The defocus of type 9 selects it while it needs the
 * first circuit for its trail: the original then added one sprite at the end of the frame's packet
 * list (xglPacketInterpolate), after the text and the global fade, that drew the picture over
 * itself one line higher, bilinear, as (Cs - Cd) * FIX + Cd with FIX 0x40, one half. The port hands
 * that mix to the presenter as well, one line at one half, so that it follows the player's choice
 * like mode 1's, covers a picture of any width and size, and leaves the game picture as drawn.
 *
 * The main
 * circuit is the second one, placed a line above the first: a picture of the original taken
 * from that circuit alone in the frame of the first starts at line 1 of the buffer and ends
 * with an empty line, one line higher than the port's picture.
 */
/*
 * PORT: hands the mix of the two display circuits to the presenter. Circuit 1 lies over
 * circuit 2 with the share alp / 255. When both show the picture of one buffer, circuit 2
 * placed display1.dy - display2.dy lines higher shows each line the rows below it: the
 * presenter's copy moved up by that many rows. Circuit 2 reading another buffer (the trail
 * of defocus type 9, which sets alp to 255) is not a mix of the picture with itself. Mode 2
 * mixes each line with the one below at one half while the scene passes run.
 */
static void xglRenderDispBlendMove(void) {
    int lines = 0;
    int weight = 255;

    if (x1_ScanLineInterpolate == SCANLINE_INTERP_PACKET && x1_sRender.scene_disabled == 0) {
        lines = 1;
        weight = RENDER_CIRCUIT_BLEND_ALPHA;
    } else if (x1_DispEnv.pmode.en1 && x1_DispEnv.pmode.en2 &&
               x1_DispEnv.dispfb2.field.fbp == x1_DispEnv.dispfb1.field.fbp) {
        lines = (int)x1_DispEnv.display1.field.dy - (int)x1_DispEnv.display2.field.dy;
        weight = (int)x1_DispEnv.pmode.alp;
    }
    zr_frame_line_blend(x1_frame_session()->render, lines > 0 ? lines : 0, weight);
}

void x1_xglRenderDispEnvMove(void) {
    x1_DispEnv.dispfb1.field.fbp = x1_sRender.width;
    switch (x1_ScanLineInterpolate) {
    case SCANLINE_INTERP_OFF: x1_DispEnv.pmode.en1 = 0; break;
    case SCANLINE_INTERP_CIRCUIT_BLEND:
        x1_DispEnv.dispfb2.field.fbp = x1_sRender.width;
        x1_DispEnv.pmode.en1 = x1_DispEnv.pmode.en2;
        x1_DispEnv.pmode.alp = RENDER_CIRCUIT_BLEND_ALPHA;
        x1_DispEnv.display2.field.dx = x1_DispEnv.display1.field.dx;
        x1_DispEnv.display2.field.dy = x1_DispEnv.display1.field.dy - 1;
        break;
    case SCANLINE_INTERP_PACKET:
        /* the mix of mode 2 goes to the presenter (xglRenderDispBlendMove) */
        break;
    }
    /* Without a session there is no picture to hold (a run that has no graphics device). */
    if (x1_frame_session() != 0 && x1_frame_session()->render != 0) {
        zr_frame_hold(x1_frame_session()->render, x1_DispEnv.pmode.en2 == 0);
        xglRenderDispBlendMove();
    }
}

/* The clear at the start of each frame clears the depth only. The picture of the frame
 * before stays, for scenes that draw their own background over it. */
void x1_xglRenderClearDepth(void) {
    x1_ClearEnv.value.target = RENDER_CLEAR_TARGET_DEPTH;
}

/* The clear at the start of each frame clears colour and depth. */
void x1_xglRenderClearFrame(void) {
    x1_ClearEnv.value.target = RENDER_CLEAR_TARGET_FRAME;
}

void x1_xglRenderClearColor(u32 color) {
    x1_ClearEnv.value.color_r = color & 0xff;
    x1_ClearEnv.value.color_g = (color >> 8) & 0xff;
    x1_ClearEnv.value.color_b = (color >> 16) & 0xff;
    x1_ClearEnv.value.color_a = (color >> 24) & 0xff;
}

/* The clear colour as xglRenderClearColor takes it: red in the low byte, then green, blue and
 * alpha. For the port's debug panels. */
u32 x1_xglRenderClearColorGet(void) {
    return (x1_ClearEnv.value.color_r & 0xff) | ((x1_ClearEnv.value.color_g & 0xff) << 8) |
           ((x1_ClearEnv.value.color_b & 0xff) << 16) | ((x1_ClearEnv.value.color_a & 0xff) << 24);
}

/* Initializes ClearEnv: the full clear and the default black colour. */
static void xglRenderClearEnvInit(void) {
    x1_xglRenderClearFrame();
    x1_xglRenderClearColor(RENDER_CLEAR_COLOR_DEFAULT);
}

/*
 * Passes the clear settings on to the frames that begin from now on.
 *
 * The original sent a sprite over the whole picture, at the farthest depth, straight to the
 * hardware after each buffer exchange and before the frame's packet list started. So every
 * frame began with it. With the full clear it wrote colour, alpha and depth. With the
 * depth-only clear it wrote depth alone. Here every frame begins with the matching clear of
 * the render services.
 *
 * One difference in timing: the original's sprite used the settings as they were at this
 * point, after the game threads had built the frame it cleared. Here the clear is recorded
 * when a frame begins, before the game threads draw into it, so a change of the clear
 * colour or of the clear target reaches the picture one frame later than it did.
 */
void x1_xglRenderClearEnvMove(void) {
    u32 rgba;

    rgba = (x1_ClearEnv.value.color_r & 0xff) | ((x1_ClearEnv.value.color_g & 0xff) << 8) |
           ((x1_ClearEnv.value.color_b & 0xff) << 16) | ((x1_ClearEnv.value.color_a & 0xff) << 24);
    switch (x1_ClearEnv.value.target) {
    case RENDER_CLEAR_TARGET_FRAME: x1_frame_set_clear(1, 1, rgba); break;
    case RENDER_CLEAR_TARGET_DEPTH: x1_frame_set_clear(0, 1, rgba); break;
    default: x1_frame_set_clear(0, 0, rgba); break;
    }
}

/* Selects a resolution row, rebuilds the display and clear settings and reinitializes the studio cameras. */
void x1_xglRenderSetReso(int resolution) {
    const XglRenderVram *vram = &asVramBase[resolution];

    x1_sRender.reso = asDispReso[resolution];
    sResoTableWidth = x1_sRender.reso.frame_width;
    /* A picture wider than the original's takes its width: the cameras read it from here. */
    if (resolution == RENDER_RESO_512) {
        x1_sRender.reso.frame_width = (u16)x1_frame_picture_width();
    }
    x1_sRender.depth_base = vram->depth_base;
    memcpy(x1_sRender.unmodeled_0a, vram->unmodeled_0a, sizeof(x1_sRender.unmodeled_0a));
    x1_sRender.width = vram->width;
    x1_sRender.height = vram->height;
    x1_sRender.flip_base = vram->flip_base;
    memcpy(x1_sRender.unmodeled_16, vram->unmodeled_16, sizeof(x1_sRender.unmodeled_16));
    x1_sRender.texture_buffer_base = vram->texture_buffer_base;
    memcpy(x1_sRender.unmodeled_1c, vram->unmodeled_1c, sizeof(x1_sRender.unmodeled_1c));
    x1_sRender.display_buffer_base = x1_sRender.width;
    x1_sRender.draw_buffer_base = x1_sRender.height;
    xglRenderDispEnvInit();
    xglRenderClearEnvInit();
    x1_xglStudioInit();
    x1_xglStudioMainCameraInit();
}

/*
 * Takes a picture width that changed since the last frame (the option of the picture's shape):
 * the resolution's width, and with it the cameras that drew the whole picture or a window of it.
 * What a screen placed from the old width (a window that waits beside the picture) keeps its
 * place until the screen sets it again.
 */
static void xglRenderPictureWidth(void) {
    const int before = x1_sRender.reso.frame_width;
    const int now = x1_frame_picture_width();

    if (sResoTableWidth != ZR_GAME_WIDTH || now == before) {
        return;
    }
    x1_sRender.reso.frame_width = (u16)now;
    x1_xglStudioPictureWidth(before, now);
    /* The wider or narrower picture does not follow on from the last one. */
    x1_frame_camera_cut();
}

/* Swaps the display and draw buffer identities and resets the per-frame render state. */
void x1_xglRenderSwapBase(void) {
    xglRenderPictureWidth();
    u32 accumulated_frames;
    u16 next_display_base;
    u16 next_draw_base;
    u16 previous_width;

    accumulated_frames = x1_sRender.frame_count + x1_sRender.frame_delta;
    next_draw_base = x1_sRender.draw_buffer_base;
    next_display_base = x1_sRender.display_buffer_base;
    previous_width = x1_sRender.width;

    x1_sRender.width = next_draw_base;
    x1_sRender.height = previous_width;
    x1_sRender.display_buffer_base = next_draw_base;
    x1_sRender.draw_buffer_base = next_display_base;
    x1_sRender.render_status = 0;
    x1_sRender.frame_delta = 0;
    x1_sRender.frame_count = accumulated_frames;
    x1_sRender.frame_status = 0;
}

/* Hides the picture from the next frame on, see xglRenderDispEnvMove. */
void x1_xglRenderDispOff(void) {
    x1_DispEnv.pmode.en2 = 0;
}

/* Shows the picture from the next frame on, see xglRenderDispEnvMove. */
void x1_xglRenderDispOn(void) {
    x1_DispEnv.pmode.en2 = 1;
    /* What was hidden does not follow on from the last picture shown: a cut. */
    x1_frame_camera_cut();
}

/* Sets the 512-wide resolution with circuit-blend interpolation and clears the render state. */
void x1_xglRenderInit(void) {
    int i;

    xglRenderSyncInit();
    x1_xglRenderSetReso(RENDER_RESO_512);
    x1_FrameCount = 0;
    x1_ScanLineInterpolate = SCANLINE_INTERP_CIRCUIT_BLEND;
    x1_LoopCount = 0;
    x1_sRender.render_status = 0;
    x1_sRender.frame_count = 0;
    x1_sRender.frame_delta = 0;
    x1_sRender.frame_status = 0;
    x1_sRender.scene_disabled = 0;
    for (i = RENDER_FINAL_CALLBACK_COUNT - 1; i >= 0; i--) {
        x1_sRender.final_packet_callback[i] = 0;
    }
    x1_xglRenderGlobalFadeInit();
    x1_xglRenderClearOff();
    /* The first frame begins with the default clear. */
    x1_xglRenderClearEnvMove();
    x1_nmlModelConstruct();
}

/* Runs the final-packet callbacks unless the back buffer is requested. The original handed
 * each one the current packet list. The callbacks draw into the frame being built
 * (x1_frame_current) and get no packet. */
static void xglRenderFinalPacket(void) {
    XglRenderFadeCallback function;
    int i;

    X1_PICK_TAG(X1_PICK_TAG_FINAL);
    if (x1_nmlModelIsBackBufferRequest() == 0) {
        for (i = 0; i < RENDER_FINAL_CALLBACK_COUNT; i++) {
            function = x1_sRender.final_packet_callback[i];
            if (function != 0) {
                function(0);
            }
        }
    }
    X1_PICK_TAG(X1_PICK_TAG_NONE);
}

/* Enables the global fade and clears its colour and fade callback. */
void x1_xglRenderGlobalFadeInit(void) {
    s_nGblFadeInit = 1;
    x1_sRender.fade_callback = 0;
    s_nGblFade = 0;
}

/* Sets the global fade colour from red, green, blue and alpha values, clamped to 0..1 and packed as bytes. */
void x1_xglRenderGlobalFadeSet(float red, float green, float blue, float alpha) {
    if (red < 0.0f) {
        red = 0.0f;
    }
    if (green < 0.0f) {
        green = 0.0f;
    }
    if (blue < 0.0f) {
        blue = 0.0f;
    }
    if (alpha < 0.0f) {
        alpha = 0.0f;
    }
    if (red > 1.0f) {
        red = 1.0f;
    }
    if (green > 1.0f) {
        green = 1.0f;
    }
    if (blue > 1.0f) {
        blue = 1.0f;
    }
    if (alpha > 1.0f) {
        alpha = 1.0f;
    }
    s_nGblFade = (((int)(red * RENDER_FADE_COLOR_SCALE)) & 0xFF) + (((int)(alpha * RENDER_FADE_ALPHA_SCALE)) << 0x18);
    s_nGblFade = s_nGblFade + (((((int)(blue * RENDER_FADE_COLOR_SCALE)) & 0xFF) << 0x10) +
                               ((((int)(green * RENDER_FADE_COLOR_SCALE)) & 0xFF) << 8));
}

/* The two corners of a sprite over the whole picture, with the given colour and depth. */
static void xglRenderScreenSprite(Zr2dVertex corners[2], u32 rgba, u32 z) {
    memset(corners, 0, 2 * sizeof(corners[0]));
    /* From the left edge of the picture to its right one, in the coordinates of the original's
     * picture, which lies in the middle of a wider one. */
    corners[0].x = -(x1_frame_picture_extend() << 4);
    corners[1].x = (sResoTableWidth + x1_frame_picture_extend()) << 4;
    corners[1].y = x1_sRender.reso.frame_height << 4;
    corners[0].z = corners[1].z = z;
    corners[0].rgba = corners[1].rgba = rgba;
    corners[0].q = corners[1].q = 1.0f;
    corners[0].fog = corners[1].fog = 255;
}

/*
 * Calls the fade callback, then draws the global fade colour over the frame when its alpha
 * is nonzero: one untextured sprite over the whole picture, mixed with the picture as
 * (Cs - Cd) * FIX + Cd with FIX the fade alpha (0x80 is 1.0). The depth test always passes
 * and the sprite writes its depth, the farthest value, as the original did. Its own alpha
 * is 0.
 */
static void xglRenderGlobalFade(void) {
    unsigned char alpha;
    ZrFrame *frame;
    ZrState state;
    Zr2dVertex corners[2];

    alpha = (unsigned int)s_nGblFade >> 24;
    /* The fade and its callback draw over the whole picture, interface included. */
    x1_frame_layer_begin(ZR_LAYER_POST);
    /* Like the final-packet callbacks, the fade callback draws into the frame being built. */
    if (x1_sRender.fade_callback != 0) {
        x1_sRender.fade_callback(0);
    }
    if (alpha != 0 && s_nGblFadeInit != 0) {
        frame = x1_frame_current();
        if (frame != 0) {
            zr_state_default(&state);
            state.blend = ZR_BLEND_FIXED;
            state.fixed_alpha = alpha;
            state.depth_test = ZR_DEPTH_ALWAYS;
            state.depth_write = 1;
            zr_2d_set_state(frame, &state);
            xglRenderScreenSprite(corners, (u32)s_nGblFade & 0xFFFFFF, 0);
            zr_2d_sprite(frame, corners);
        }
    }
    x1_frame_layer_end();
}

void x1_xglRenderClearOn(void) {
    s_nClearFrame = RENDER_CLEAR_ON;
}

void x1_xglRenderClearOff(void) {
    s_nClearFrame = RENDER_CLEAR_OFF;
}

/*
 * The packet clear: a sprite in the clear colour, with opaque alpha, over the whole
 * picture. It comes after everything the game threads drew into the frame themselves and
 * before the layers of the render step, so it wipes the former and lies under the latter.
 * It is drawn at the nearest depth with the test "greater" and writes no depth: the depth
 * that is already there stays for the layers that follow.
 */
static void xglRenderClear(void) {
    ZrFrame *frame;
    ZrState state;
    Zr2dVertex corners[2];

    frame = x1_frame_current();
    if (frame == 0) {
        return;
    }
    zr_state_default(&state);
    state.blend = ZR_BLEND_NONE;
    state.depth_test = ZR_DEPTH_GREATER;
    state.depth_write = 0;
    zr_2d_set_state(frame, &state);
    xglRenderScreenSprite(corners,
                          (x1_ClearEnv.value.color_r & 0xff) | ((x1_ClearEnv.value.color_g & 0xff) << 8) |
                              ((x1_ClearEnv.value.color_b & 0xff) << 16) | ((u32)RENDER_ALPHA_OPAQUE << 24),
                          RENDER_DEPTH_NEAREST);
    zr_2d_sprite(frame, corners);
}

/*
 * Per-frame render step: packet clear, 3D effects, models, final packets, fonts and global
 * fade, then the wait on the frame clock, the buffer exchange and the hand-over of the
 * frame. Scene passes are skipped while scene_disabled is set.
 *
 * The scan line interpolation of mode 2 came last in the original. The presenter makes it
 * (x1_xglRenderDispEnvMove).
 *
 * At the hand-over the original waited for the hardware to finish the frame before, sent
 * the drawing, display and clear settings and started the transfer of the closed packet
 * list. The port hands the frame to the render services there and begins the next one,
 * which starts with the clear.
 */
static void xglRenderMove(void) {
    /* A turn in which the control thread drew nothing new (x1_xglRenderRepeat): nothing is
     * drawn and the picture before is shown again. What the steps below count per logic
     * frame or advance per draw waits for a turn that draws. */
    if (x1_xglRenderRepeat) {
        xglRenderSyncMove();
        if (x1_StepDrawTick) {
            x1_FrameCount++;
            x1_LoopCount++;
        }
        x1_xglRenderSwapBase();
        x1_xglRenderDrawEnvMove();
        x1_xglRenderDispEnvMove();
        x1_xglRenderClearEnvMove();
        x1_freecam_frame_end();
        x1_frame_repeat();
        xglRenderPictureWidth();
        x1_nmlModelSendPacketChangeSignal();
        return;
    }
    if (s_nClearFrame == RENDER_CLEAR_DRAW && x1_sRender.scene_disabled == 0) {
        xglRenderClear();
    } else if (s_nClearFrame >= RENDER_CLEAR_ON && x1_StepDrawTick) {
        s_nClearFrame--;
    }
    /* The 3D effects and the models draw with the port's free camera while it is on
     * (x1_freecam.h). */
    x1_freecam_scope_begin();
    if (x1_sRender.scene_disabled == 0) {
        x1_sefDrawEffect3D();
    }
    if (x1_sRender.scene_disabled == 0) {
        x1_nmlModelFlush();
    } else {
        x1_nmlModelFlushClear();
        /* No scene this frame: the next one does not follow on from the last. */
        x1_frame_camera_cut();
    }
    x1_freecam_scope_end();
    if (x1_sRender.scene_disabled == 0) {
        xglRenderFinalPacket();
    }
    x1_xglFontFlush();
    if (x1_sRender.scene_disabled == 0) {
        xglRenderGlobalFade();
    }
    xglRenderSyncMove();
    if (x1_StepDrawTick) {
        x1_FrameCount++;
        x1_LoopCount++;
    }
    x1_xglRenderSwapBase();
    x1_xglRenderDrawEnvMove();
    x1_xglRenderDispEnvMove();
    x1_xglRenderClearEnvMove();
    x1_freecam_frame_end();
    x1_frame_flip();
    xglRenderPictureWidth();
    x1_nmlModelSendPacketChangeSignal();
}

/* Render thread entry: initializes the renderer, then runs the frame loop forever. */
void x1_xglRenderEntry(void *argument) {
    (void)argument;
    x1_xglYield();
    x1_xglRenderInit();
    for (;;) {
        xglRenderMove();
        x1_xglSendSePacket();
        /* The pad that the game's logic reads changes once per logic frame. */
        if (x1_xglStepRoundTick()) {
            x1_xglPadRead();
        }
        x1_xglPadFrameRead();
        x1_xglYield();
    }
}
