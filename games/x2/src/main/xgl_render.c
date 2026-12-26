/*
 * Frame control: the step that finishes the frame the game drew into, paces the game and
 * starts the next frame.
 *
 * The original collected a frame as a list of hardware packets, closed the list here, waited
 * for the vertical sync, exchanged its picture buffers and started the transfer of the list.
 * The port collects a frame of the render services (x2_frame_current), adds the late layers
 * in the same order, waits on the frame clock and hands the frame over (x2_frame_flip) where
 * the original started the transfer.
 */
#include "common.h"
#include "main/gs_queue.h"
#include "shared.h"
#include "main/movie_player.h"
#include "main/sound_driver.h"
#include "main/xgl_render.h"
#include "main/gr_screen.h"
#include "main/xgl_camera.h"
#include "main/xgl_packet.h"
#include "main/xgl_pad.h"
#include "main/xgl_font.h"
#include "main/gifState.h"
#include "main/nml_model_set.h"
#include "main/xgl_studio.h"
#include "main/bg_layer.h"
#include "main/sef.h"
#include "main/xgl_thread.h"
#include "main/effect_request.h"
#include "main/xgl_cd_arena.h"
#include "main/step_loop.h"
#include "main/yg2path.h"
#include "x2_frame.h"
#include "x2_step_audit.h"
#include "zohar/zr.h"
#include "zohar/zrt.h"

/* Display resolution table rows (asDispReso / asVramBase). */
#define RENDER_RESO_512 1
#define RENDER_COUNT_RESO 6
#define RENDER_HEIGHT 448
/* The original's codes of its picture formats: 32 bits of colour, 24 bits of depth. */
#define RENDER_FORMAT_COLOR_32 0
#define RENDER_FORMAT_DEPTH_24 0x31
/* ScanLineInterpolate modes. */
#define SCANLINE_INTERP_OFF 0
#define SCANLINE_INTERP_CIRCUIT_BLEND 1 /* second display circuit shifted one line and blended */
#define SCANLINE_INTERP_PACKET 2        /* the picture drawn over itself one line higher */
/* What the clear at the start of a frame writes (GsClearEnv.target): colour and depth, or
 * depth alone. The values are the ones the original kept there. */
#define RENDER_CLEAR_TARGET_DEPTH 0x00032001
#define RENDER_CLEAR_TARGET_FRAME 0x00030003
/* Default clear colour: black with alpha 0x80. */
#define RENDER_CLEAR_COLOR_DEFAULT 0x80000000
/* The callbacks of the final packet pass inside the render state. */
#define RENDER_STATE_CALLBACKS 12
/* The display switch of the display settings: the picture is shown while it is set. */
#define RENDER_DISPLAY_ON 2

/* Read by the wait at the end of the frame: 1 selects the 60 Hz mode, a frame of one field
 * that counts no logic frame. The model profiler also sets it, to change its tick scale. */
signed char x2_pxyTickScaleDouble = 0;
/* The global fade colour, one byte per channel with red in the low byte and alpha (0x80 is
 * 1.0) in the high byte. */
int x2_xglRenderGlobalFadeColor = 0;
int x2_xglRenderCpUDispFlag = 0; /* 0 by xglRenderCpUDispOff, 1 by xglRenderCpUDispOn */
int x2_xglRenderClearSkip = 0;   /* 1 by xglRenderClearSkipOn, 0 by xglRenderClearSkipOff */
/* Display fields per frame: 2 at start, 1 while a movie plays, 3 in one phase of the title. */
signed char x2_xglRenderVSyncInterval = 0;
int x2_xglRenderMoveCount = 0;
int x2_LoopCount = 0;
int x2_ScanLineInterpolate = 0;
int x2_xglRenderFontAgain = 0;
int x2_xglCullingMapEmptyName = 0;
/* A frame in which the game drew nothing new: the render step draws nothing and the picture
 * before is shown again. Set by a loop that advances by pieces, for a frame without a logic
 * frame. */
int x2_xglRenderRepeat = 0;

static const XglRenderReso asDispReso[RENDER_COUNT_RESO] = {
    {RENDER_FORMAT_DEPTH_24, RENDER_FORMAT_COLOR_32, 640, RENDER_HEIGHT},
    {RENDER_FORMAT_DEPTH_24, RENDER_FORMAT_COLOR_32, 512, RENDER_HEIGHT},
    {RENDER_FORMAT_DEPTH_24, RENDER_FORMAT_COLOR_32, 448, RENDER_HEIGHT},
    {RENDER_FORMAT_DEPTH_24, RENDER_FORMAT_COLOR_32, 384, RENDER_HEIGHT},
    {RENDER_FORMAT_DEPTH_24, RENDER_FORMAT_COLOR_32, 320, RENDER_HEIGHT},
    {RENDER_FORMAT_DEPTH_24, RENDER_FORMAT_COLOR_32, 256, RENDER_HEIGHT},
};
/* The buffer identities of each resolution: page numbers of the console's picture memory.
 * The port has no such pages. The numbers stay as the names that game code compares. */
static const XglRenderVram asVramBase[RENDER_COUNT_RESO] = {
    {0x0, {0x8C, 0x118, 0x1A4}, 0x8C, 0x118, 0x1A4, {0x230, 0x2BC}, 0x1A4, {0x1C4, 0x1E4}},
    {0x0, {0x70, 0xE0, 0x150}, 0x70, 0xE0, 0x150, {0x1C0, 0x230}, 0x1C0, {0x1E0, 0x200}},
    {0x0, {0x62, 0xC4, 0x126}, 0x62, 0xC4, 0x126, {0x188, 0x1EA}, 0x188, {0x1A8, 0x1C8}},
    {0x0, {0x54, 0xA8, 0xFC}, 0x54, 0xA8, 0xFC, {0x150, 0x1A4}, 0x1A4, {0x1C4, 0x1E4}},
    {0x0, {0x46, 0x8C, 0xD2}, 0x46, 0x8C, 0xD2, {0x118, 0x15E}, 0x1A4, {0x1C4, 0x1E4}},
    {0x0, {0x38, 0x70, 0xA8}, 0x38, 0x70, 0xA8, {0xE0, 0x118}, 0x150, {0x170, 0x190}},
};

GsDispEnv x2_DispEnv = {0};
GsClearPacket x2_ClearEnv = {0};
XglRenderState x2_sRender = {0};

/* The base of the texture area in blocks, for the 2D draws that name a texture by its place (x2_draw.h). */
unsigned int x2_draw_texture_base_blocks(void) {
    return (unsigned int)x2_sRender.vram.texture_base << 5;
}

/* Hooks that several files set. The original's final packet pass ran over seventeen slots:
 * the twelve of the render state and then these five, which followed the state in its data,
 * each called with the frame's packet whatever its own argument was. */
void (*x2_pxyEntryGroupHooks[1])(int) = {0};
void (*x2_pxyFrameCopyHooks[1])(XglPacket *) = {0};
void (*x2_msgFrameHooks[1])(void) = {0};
void (*x2_gifStateEffectHook[1])(XglPacket *) = {0};
void (*x2_pauseDrawHook[1])(XglPacket *) = {0};

/* Called before the global fade is drawn. */
static XglRenderPacketCallback xglRenderGlobalFadeCallback;
/* 1 when the frame before lasted longer than its fields. */
static int xglRenderFrameDelta;
static int xglRenderFrameCount;
/* Frames that were late since the last frame, for the frame counter of the debug display. */
static int xglRenderSkippedFrameCount;

/* Byte 0 is the render module's scene-disable flag: the frame step reads it, xglRenderInit
 * clears it and the hard disk error screen sets it. The strokes of the digits of the model
 * library's debug display start at byte 4. */
unsigned char x2_pxyDigitStrokeTable[252] = {
    0x00, 0x00, 0x00, 0x00, 0x07, 0x01, 0x02, 0x01, 0x06, 0x02, 0x07, 0x04, 0x07, 0x05, 0x06, 0x05, 0x02, 0x04,
    0x01, 0x02, 0x01, 0x01, 0x02, 0xfe, 0xfe, 0x05, 0x02, 0x01, 0x06, 0x05, 0x02, 0xff, 0x00, 0x00, 0x00, 0x00,
    0x07, 0x02, 0x02, 0x03, 0x01, 0x03, 0x07, 0x03, 0x01, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0x01,
    0x02, 0x02, 0x01, 0x04, 0x01, 0x05, 0x02, 0x05, 0x03, 0x01, 0x07, 0x05, 0x07, 0x01, 0x07, 0xff, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x07, 0x01, 0x02, 0x02, 0x01, 0x04, 0x01, 0x05, 0x02, 0x05, 0x03, 0x04, 0x04, 0x02,
    0x04, 0x04, 0x04, 0x05, 0x05, 0x05, 0x06, 0x04, 0x07, 0x02, 0x07, 0x01, 0x06, 0x02, 0x07, 0xff, 0x00, 0x00,
    0x07, 0x04, 0x07, 0x04, 0x01, 0x01, 0x06, 0x05, 0x06, 0x01, 0x06, 0xff, 0x00, 0x00, 0x00, 0x00, 0x07, 0x05,
    0x01, 0x01, 0x01, 0x01, 0x04, 0x04, 0x04, 0x05, 0x05, 0x05, 0x06, 0x04, 0x07, 0x02, 0x07, 0x01, 0x06, 0x02,
    0x07, 0xff, 0x00, 0x00, 0x07, 0x05, 0x02, 0x04, 0x01, 0x02, 0x01, 0x01, 0x02, 0x01, 0x06, 0x02, 0x07, 0x04,
    0x07, 0x05, 0x06, 0x05, 0x05, 0x04, 0x04, 0x01, 0x04, 0xff, 0x07, 0x01, 0x01, 0x05, 0x01, 0x02, 0x07, 0x05,
    0x01, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0x02, 0x01, 0x04, 0x01, 0x05, 0x02, 0x05, 0x03, 0x04,
    0x04, 0x02, 0x04, 0x01, 0x05, 0x01, 0x06, 0x02, 0x07, 0x04, 0x07, 0x05, 0x06, 0x05, 0x05, 0x04, 0x04, 0x02,
    0x04, 0x01, 0x03, 0x02, 0x03, 0x02, 0x01, 0xff, 0x00, 0x00, 0x00, 0x00, 0x07, 0x01, 0x06, 0x02, 0x07, 0x04,
    0x07, 0x05, 0x06, 0x05, 0x02, 0x04, 0x01, 0x02, 0x01, 0x01, 0x02, 0x01, 0x03, 0x02, 0x04, 0x05, 0x04, 0xff,
};
#define RENDER_SCENE_DISABLED (x2_pxyDigitStrokeTable[0])

void x2_xglRenderCpUDispOff(void) {
    x2_xglRenderCpUDispFlag = 0;
}

void x2_xglRenderCpUDispOn(void) {
    x2_xglRenderCpUDispFlag = 1;
}

/*
 * The buffer copies. The console had three picture buffers of the same size: the one shown,
 * the one drawn into and a work buffer that kept a finished picture, for the screens that
 * fade from the last picture or draw over it. The render services have one game target and
 * capture slots. The work buffer is the capture slot X2_FRAME_CAPTURE_FLIP, the picture shown
 * the slot X2_FRAME_CAPTURE_SHOWN, which every finished frame fills (xglRenderMove).
 *
 * xglRenderCopyDisp2Draw copied the picture shown into the buffer being drawn: the last
 * finished picture drawn back over the whole picture. The work buffer is not that picture:
 * the glow draws its glowing parts into it, and the end of a skipped cut scene, which copies
 * the black picture of the scene's end, showed the lamps alone.
 */
static void capture_redraw(void) {
    ZrFrame *frame = x2_frame_current();

    /* An opaque copy without filtering, the colours as they are. */
    if (frame != 0)
        zr_fx_draw_capture(frame, X2_FRAME_CAPTURE_SHOWN, 0, 0, 0x80808080u);
}

void x2_xglRenderCopyDisp2Draw(void) {
    capture_redraw();
}

/* Copied the picture shown into the work buffer: the picture as drawn so far is captured. */
void x2_xglRenderCopyDisp2Flip(void) {
    ZrFrame *frame = x2_frame_current();

    if (frame != 0)
        zr_target_capture(frame, X2_FRAME_CAPTURE_FLIP);
}

/* Copied the buffer being drawn into the work buffer. No file calls it. */
void x2_xglRenderCopyDraw2Flip(void) {
    x2_xglRenderCopyDisp2Flip();
}

/* Exchanged the two buffers and pointed the drawing at the new one. No file calls it, and
 * the render services have one game target, so only the bookkeeping remains. */
void x2_xglRenderDrawFlip(void) {
    u16 base = x2_sRender.display_buffer_base;

    x2_sRender.display_buffer_base = x2_sRender.vram.work_buffer_base;
    x2_sRender.vram.work_buffer_base = base;
}

/* Added a copy of the work buffer into the buffer being drawn to a packet list: the kept
 * picture is drawn over the whole picture at this point of the frame. */
void x2_xglRenderDrawFlipPk(XglPacket *packet) {
    (void)packet;
    capture_redraw();
}

/*
 * Waits until the frame has lasted its display fields (x2_xglRenderVSyncInterval).
 * xglRenderFrameDelta is set when more fields went by.
 *
 * The original counted vertical syncs in an interrupt handler and polled the counter here,
 * together with the state of the transfer of the frame before, which it restarted when it
 * hung. The handler also gave the sound streams of the movie middleware their turn. The
 * frame clock now does the waiting and reports the extra fields. The render services take a
 * whole frame at the hand-over, so no transfer can be late.
 */
X2RenderPace x2_xglRenderPaces[X2_RENDER_PACE_KINDS];

int x2_xglRenderPaceOf(unsigned long long *fieldMillionths, int *logic) {
    const ZstepSpan span = x2_xglStepHandedSpan();

    *fieldMillionths = 1000000ull * (unsigned long long)x2_xglStepLoopFields() * span.num / span.den;
    if (x2_pxyTickScaleDouble == 1) {
        *logic = 0;
        return X2_RENDER_PACE_FIELD;
    }
    *logic = span.ticks != 0;
    return x2_xglStepHandedWhole() ? X2_RENDER_PACE_WHOLE : X2_RENDER_PACE_PIECES;
}

/* PORT: counts the picture by the kind of loop that ended it (x2_xglRenderPaces, the run report). */
static int xglRenderPaceCount(void) {
    unsigned long long fieldMillionths;
    int logic;
    const int kind = x2_xglRenderPaceOf(&fieldMillionths, &logic);

    x2_xglRenderPaces[kind].pictures++;
    x2_xglRenderPaces[kind].logicFrames += (unsigned long long)logic;
    x2_xglRenderPaces[kind].fieldMillionths += fieldMillionths;
    return kind;
}

static void xglRenderSyncMove(void) {
    int late = 0;
    const int fields = x2_xglStepLoopFields();
    const ZstepSpan span = x2_xglStepHandedSpan();

    xglRenderFrameDelta = 0;
    xglRenderSkippedFrameCount = 0;
    const int kind = xglRenderPaceCount();
    /* The frames of the 60 Hz mode (the configuration screen, the save and load screen, the
     * battle's result) last one field, as Episode I's 60 Hz mode does, and count no logic frame.
     * Without the wait they would follow the display's refresh or the frame limiter, and run four
     * times too fast at 240 pictures a second. */
    const bool counts = kind != X2_RENDER_PACE_FIELD && span.ticks != 0;
    if (span.num == span.den && span.den != 1000000u) {
        if (kind == X2_RENDER_PACE_FIELD) {
            zrt_clock_wait_span(1, 1, 1, false, &late);
            return;
        }
        zrt_clock_wait_frame(fields, &late);
        if (late > 0) {
            xglRenderFrameDelta = 1;
            xglRenderSkippedFrameCount = (fields + late) / 2 - 1;
            if (xglRenderSkippedFrameCount < 0)
                xglRenderSkippedFrameCount = 0;
        }
        return;
    }
    if (kind == X2_RENDER_PACE_PIECES)
        x2_step_test_delay();
    /* A frame shorter than a logic frame of the loop lasts its share of the logic frame's fields,
     * or what it took when nothing fixes the rate. A logic frame is counted when one began in it. */
    if (zstep_measured()) {
        x2_xglStepElapsed(zrt_clock_mark_span(fields, counts));
    } else {
        /* A frame that took longer than its share (a slow moment, or a display that shows fewer
         * pictures than the rate asks for) hands the time it lost to the next frames, which advance
         * the game by that on top of their share: the game keeps pace with the clock and with the
         * sound. The wait is the rate's own period, whatever the frame advanced. */
        const unsigned int planned = zstep_frame_millionths();
        const unsigned int actual = zrt_clock_wait_span(fields, planned, 1000000u, counts, &late);

        if (actual > planned)
            x2_xglStepLate(actual - planned);
    }
}

/*
 * Where the default display settings put a picture of 448 lines on an NTSC screen: the
 * position, and the count of output dots that a line of pixels is spread over. The camera
 * reads the dots per pixel from display1 for its aspect correction.
 */
#define RENDER_DISPLAY_X 636
#define RENDER_DISPLAY_Y 50
#define RENDER_DISPLAY_DOTS 2560

/* Sets the default display settings for the current resolution, with the second circuit
 * copied from the first. The picture is off until xglRenderDispOn. */
static void xglRenderDispEnvInit(void) {
    int width = x2_sRender.reso.frame_width;
    int dots_per_pixel = (RENDER_DISPLAY_DOTS + width - 1) / width;

    memset(&x2_DispEnv, 0, sizeof(x2_DispEnv));
    x2_DispEnv.display1.field.dx = RENDER_DISPLAY_X;
    x2_DispEnv.display1.field.dy = RENDER_DISPLAY_Y;
    x2_DispEnv.display1.field.magh = dots_per_pixel - 1;
    x2_DispEnv.display1.field.magv = 0;
    x2_DispEnv.display1.field.dw = width * dots_per_pixel - 1;
    x2_DispEnv.display1.field.dh = x2_sRender.reso.frame_height - 1;
    x2_DispEnv.dispfb2.value = x2_DispEnv.dispfb1.value;
    x2_DispEnv.display2.value = x2_DispEnv.display1.value;
    /* The place the screen position setting counts from (tya_display_setting.c). */
    x2_DispEnv.display1Base.value = x2_DispEnv.display1.value;
}

/*
 * The scan line modes: mode 1 (set by xglRenderInit) showed the picture through both display
 * circuits, the second one a line higher, mixed half and half to calm the flicker of the
 * interlaced picture. Mode 0 switched the second circuit off. Mode 2 left the circuits as the
 * frame before had set them: the defocus of type 9 selects it while it needs the first circuit
 * for its trail, and the original then made the same mix with one sprite at the end of the
 * frame's packet list, after the text and the global fade, which drew the picture over itself
 * one line higher, bilinear, as (Cs - Cd) * FIX + Cd with FIX 0x40, one half.
 */
#define RENDER_CIRCUIT_BLEND_ALPHA 0x80

static void xglRenderDispEnvMove(void) {
    switch (x2_ScanLineInterpolate) {
    case SCANLINE_INTERP_OFF:
        x2_DispEnv.pmode.en1 = 0;
        break;
    case SCANLINE_INTERP_CIRCUIT_BLEND:
        x2_DispEnv.dispfb2.field.fbp = x2_DispEnv.dispfb1.field.fbp;
        x2_DispEnv.pmode.en1 = x2_DispEnv.pmode.en2;
        x2_DispEnv.pmode.alp = RENDER_CIRCUIT_BLEND_ALPHA;
        x2_DispEnv.display2.field.dx = x2_DispEnv.display1.field.dx;
        x2_DispEnv.display2.field.dy = x2_DispEnv.display1.field.dy - 1;
        break;
    default:
        break;
    }
    /* PORT: the mix of the two circuits goes to the presenter, which shows it as the player's
     * line blend setting allows. With both circuits on the same buffer, the second one placed
     * display1.dy - display2.dy lines higher shows each line the rows below it. The mix of mode 2
     * goes there too, one line at one half while the scene passes run, so that it follows the
     * same setting, covers a picture of any width and size, and leaves the game picture as drawn. */
    if (x2_frame_session() != 0) {
        int lines = 0;
        int weight = 255;

        if (x2_ScanLineInterpolate == SCANLINE_INTERP_PACKET && RENDER_SCENE_DISABLED == 0) {
            lines = 1;
            weight = RENDER_CIRCUIT_BLEND_ALPHA;
        } else if (x2_DispEnv.pmode.en1 && x2_DispEnv.pmode.en2) {
            lines = (int)x2_DispEnv.display1.field.dy - (int)x2_DispEnv.display2.field.dy;
            weight = (int)x2_DispEnv.pmode.alp;
        }
        zr_frame_line_blend(x2_frame_session()->render, lines > 0 ? lines : 0, weight);
    }
}

/* The clear at the start of each frame clears the depth only. The picture of the frame
 * before stays, for scenes that draw their own background over it. */
void x2_xglRenderClearDepth(void) {
    x2_ClearEnv.value.target = RENDER_CLEAR_TARGET_DEPTH;
}

/* The clear at the start of each frame clears colour and depth. */
void x2_xglRenderClearFrame(void) {
    x2_ClearEnv.value.target = RENDER_CLEAR_TARGET_FRAME;
}

void x2_xglRenderClearColor(u32 color) {
    x2_ClearEnv.value.color_r = color & 0xff;
    x2_ClearEnv.value.color_g = (color >> 8) & 0xff;
    x2_ClearEnv.value.color_b = (color >> 16) & 0xff;
    x2_ClearEnv.value.color_a = (color >> 24) & 0xff;
}

static void xglRenderClearEnvInit(void) {
    x2_xglRenderClearFrame();
    x2_xglRenderClearColor(RENDER_CLEAR_COLOR_DEFAULT);
}

/*
 * Passes the clear settings on to the frames that begin from now on.
 *
 * The original sent a sprite over the whole picture, at the farthest depth, straight to the
 * hardware after each buffer exchange and before the frame's packet list started, unless
 * the clear was switched off (xglRenderClearSkipOn). Here every frame begins with the
 * matching clear of the render services.
 */
static void xglRenderClearEnvMove(void) {
    u32 rgba;

    rgba = (x2_ClearEnv.value.color_r & 0xff) | ((x2_ClearEnv.value.color_g & 0xff) << 8) |
           ((x2_ClearEnv.value.color_b & 0xff) << 16) | ((x2_ClearEnv.value.color_a & 0xff) << 24);
    /* PORT: the developer's check X2_STEP_FREEZE starts every frame from a picture cleared to
     * magenta, so that a draw run that leaves out something the logic frame drew shows it. */
    if (x2_step_freeze()) {
        x2_frame_set_clear(1, 1, 0x80FF00FFu);
        return;
    }
    if (x2_xglRenderClearSkip != 0) {
        x2_frame_set_clear(0, 0, rgba);
        return;
    }
    switch (x2_ClearEnv.value.target) {
    case RENDER_CLEAR_TARGET_FRAME: x2_frame_set_clear(1, 1, rgba); break;
    case RENDER_CLEAR_TARGET_DEPTH: x2_frame_set_clear(0, 1, rgba); break;
    default: x2_frame_set_clear(0, 0, rgba); break;
    }
}

/* Selects a resolution row, rebuilds the display and clear settings and reinitializes the
 * studio cameras. */
void x2_xglRenderSetReso(int resolution) {
    const int picture_width = x2_frame_picture_width();

    x2_sRender.reso = asDispReso[resolution];
    x2_sRender.vram = asVramBase[resolution];
    x2_sRender.display_buffer_base = x2_sRender.vram.display_page;
    x2_sRender.draw_buffer_base = x2_sRender.vram.draw_page;
    xglRenderDispEnvInit();
    if (resolution == RENDER_RESO_512 && picture_width >= ZR_GAME_WIDTH) {
        x2_sRender.reso.frame_width = (short)picture_width;
    }
    xglRenderClearEnvInit();
    x2_xglStudioInit();
    x2_xglStudioMainCameraInit();
}

/* Exchanges the buffer identities and takes the late frame into the frame count. */
/*
 * Takes a picture width that changed since the last frame (the option of the picture's shape):
 * the resolution's width, and with it the cameras that drew the whole picture or a window of it.
 */
static void xglRenderPictureWidth(void) {
    const int before = x2_sRender.reso.frame_width;
    const int now = x2_frame_picture_width();

    if (now == before || now < ZR_GAME_WIDTH) {
        return;
    }
    x2_sRender.reso.frame_width = (short)now;
    x2_xglStudioPictureWidth(before, now);
    x2_bgLayerPictureWidth();
    /* The wider or narrower picture does not follow on from the last one. */
    x2_frame_camera_cut();
}

static void xglRenderSwapBase(void) {
    xglRenderPictureWidth();
    u16 previous_display_base;

    previous_display_base = x2_sRender.display_buffer_base;
    x2_sRender.vram.draw_page = x2_sRender.vram.display_page;
    x2_sRender.vram.display_page = x2_sRender.draw_buffer_base;
    x2_sRender.display_buffer_base = x2_sRender.draw_buffer_base;
    x2_sRender.draw_buffer_base = previous_display_base;
    xglRenderFrameCount += xglRenderFrameDelta;
}

/* Hides the picture from the next frame on. */
void x2_xglRenderDispOff(void) {
    x2_DispEnv.flags &= ~(u64)RENDER_DISPLAY_ON;
}

/* Shows the picture from the next frame on. */
void x2_xglRenderDispOn(void) {
    x2_DispEnv.flags |= RENDER_DISPLAY_ON;
}

void x2_xglRenderClearSkipOn(void) {
    x2_xglRenderClearSkip = 1;
}

void x2_xglRenderClearSkipOff(void) {
    x2_xglRenderClearSkip = 0;
}

/* Sets the 512-wide resolution with circuit-blend interpolation and clears the render state. */
void x2_xglRenderInit(void) {
    int i;

    x2_xglRenderSetReso(RENDER_RESO_512);
    x2_xglRenderMoveCount = 0;
    x2_LoopCount = 0;
    x2_xglRenderVSyncInterval = 2;
    x2_ScanLineInterpolate = SCANLINE_INTERP_CIRCUIT_BLEND;
    xglRenderFrameCount = 0;
    xglRenderFrameDelta = 0;
    xglRenderSkippedFrameCount = 0;
    RENDER_SCENE_DISABLED = 0;
    for (i = 0; i < 8; i++)
        x2_sRender.final_packet_callback[i] = 0;
    x2_sRender.battle_draw_callback = 0;
    x2_sRender.menu_callback = 0;
    x2_sRender.gif_mode_callback = 0;
    x2_sRender.fade_update_callback = 0;
    x2_pxyEntryGroupHooks[0] = 0;
    x2_pxyFrameCopyHooks[0] = 0;
    x2_msgFrameHooks[0] = 0;
    x2_gifStateEffectHook[0] = 0;
    x2_pauseDrawHook[0] = 0;
    x2_xglRenderGlobalFadeInit();
    x2_nmlModelConstruct();
    x2_xglRenderCpUDispOff();
    x2_xglRenderClearSkip = 0;
    /* The first frame begins with the default clear. */
    xglRenderClearEnvMove();
}

/*
 * Runs the callbacks of the final packet pass in their order. The original handed each one
 * the frame's packet list. The callbacks draw into the frame being built (x2_frame_current)
 * and get no packet.
 *
 * PORT: a frame without a logic frame (a draw run, x2_StepDrawRun) runs the hooks of the logic
 * frame before it again, as they were installed then: most of them change state when they run (a
 * fade's step, the animation of the windows, records and queues that they empty, hooks that remove
 * themselves), so their 2D draws of the logic frame are kept and drawn again in their place. The
 * passes that only draw what the state holds, and draw what cannot be kept (scene draws, captures),
 * run again.
 */
#define RENDER_HOOK_MSG (RENDER_STATE_CALLBACKS + 2)
#define RENDER_HOOK_GIF_EFFECT (RENDER_STATE_CALLBACKS + 3)
#define RENDER_HOOK_PAUSE (RENDER_STATE_CALLBACKS + 4)

/* The hooks that ran in the last logic frame. */
static XglRenderPacketCallback renderTickSlots[RENDER_STATE_CALLBACKS];
static void (*renderTickEntryGroup)(int);
static void (*renderTickMsg)(void);
static XglRenderPacketCallback renderTickGifEffect;
static XglRenderPacketCallback renderTickPause;

void x2_DefocusMain(XglPacket *packet);
void x2_gifStateDrawBlurFrame(XglPacket *packet);
void x2_gifStateDrawBreakShards(XglPacket *packet);
void x2_recordRenderAll(XglPacket *packet);

/* The battle's draw hook (sRender.battle_draw_callback, ov01DrawAll). */
#define RENDER_HOOK_BATTLE 8
/* The screens' draw hook (sRender.menu_callback): the queue of their draw callbacks. */
#define RENDER_HOOK_MENU 9

/* The effects' 2D and 3D passes (slots 3 and 7), the glow of the frame (gifStateDrawBlurFrame)
 * and the defocus layers draw from the state alone, and the effect of the GIF mode draws again from
 * the state the logic frame's draw kept (x2_gifStateModeDraw). The screen records (recordRenderAll) draw
 * from the values that the logic frame's draw kept. The battle's draw hook draws its objects at
 * the part of the logic frame that the picture shows and keeps the rest itself (ov01DrawAll). */
static int renderHookDrawsAgain(int index, XglRenderPacketCallback hook) {
    return index == 3 || index == 7 || index == RENDER_HOOK_BATTLE || hook == x2_gifStateDrawBlurFrame ||
           hook == x2_gifStateModeDraw || hook == x2_DefocusMain || hook == x2_recordRenderAll ||
           hook == (XglRenderPacketCallback)x2_yg2PathDrawFrame;
}

static void renderHookKept(int index) {
    x2_frame_keep_end(X2_KEEP_RENDER_HOOKS + index);
}

static void xglRenderFinalPacketAgain(void) {
    int i;

    for (i = 0; i < RENDER_STATE_CALLBACKS; i++) {
        if (renderTickSlots[i] == 0)
            continue;
        /* A screen that advances by pieces queues its draws again in its draw run, which draw the screen
         * at the part of the logic frame that the picture shows (main/step_loop.h). */
        if (renderHookDrawsAgain(i, renderTickSlots[i]) ||
            (i == RENDER_HOOK_MENU && renderTickSlots[i] == (XglRenderPacketCallback)x2_xglCallbackQueueRun &&
             x2_xglCallbackQueuePending()))
            renderTickSlots[i](0);
        else
            x2_frame_keep_replay(X2_KEEP_RENDER_HOOKS + i);
    }
    /* The entry group of the model library plays what this frame's draws entered. */
    if (renderTickEntryGroup != 0)
        renderTickEntryGroup(0);
    /* The copy of the picture that the frame copy hook makes belongs to the logic frame. */
    /* The message slots draw again at the part of the logic frame that the picture shows. */
    if (renderTickMsg == x2_msgWindowFlush)
        x2_msgWindowFlushAgain();
    else if (renderTickMsg != 0)
        x2_frame_keep_replay(X2_KEEP_RENDER_HOOKS + RENDER_HOOK_MSG);
    /* The encounter's break effect draws again at the part of the logic frame (x2_gifStateEffectDraw). */
    if (renderTickGifEffect == x2_gifStateDrawBreakShards)
        x2_gifStateEffectDraw(0);
    else if (renderTickGifEffect != 0)
        x2_frame_keep_replay(X2_KEEP_RENDER_HOOKS + RENDER_HOOK_GIF_EFFECT);
    if (renderTickPause != 0)
        x2_frame_keep_replay(X2_KEEP_RENDER_HOOKS + RENDER_HOOK_PAUSE);
}

static void xglRenderFinalPacket(void) {
    XglRenderPacketCallback slots[RENDER_STATE_CALLBACKS];
    int i;

    if (x2_StepDrawRun) {
        xglRenderFinalPacketAgain();
        return;
    }
    for (i = 0; i < 8; i++)
        slots[i] = x2_sRender.final_packet_callback[i];
    slots[8] = x2_sRender.battle_draw_callback;
    slots[9] = x2_sRender.menu_callback;
    /* The effect of the mode draws again in the pictures between two logic frames (x2_gifStateModeDraw). */
    slots[10] = x2_sRender.gif_mode_callback != 0 ? x2_gifStateModeDraw : 0;
    slots[11] = x2_sRender.fade_update_callback;
    for (i = 0; i < RENDER_STATE_CALLBACKS; i++) {
        renderTickSlots[i] = slots[i];
        if (slots[i] != 0 && renderHookDrawsAgain(i, slots[i])) {
            slots[i](0);
        } else if (slots[i] != 0) {
            x2_frame_keep_begin();
            slots[i](0);
            renderHookKept(i);
        }
    }
    /* The five hooks that followed the render state. The first took the entry group and the
     * third nothing: here each gets what the original's loop gave it, a packet that is null. */
    renderTickEntryGroup = x2_pxyEntryGroupHooks[0];
    renderTickMsg = x2_msgFrameHooks[0];
    renderTickGifEffect = x2_gifStateEffectHook[0];
    renderTickPause = x2_pauseDrawHook[0];
    if (x2_pxyEntryGroupHooks[0] != 0)
        x2_pxyEntryGroupHooks[0](0);
    if (x2_pxyFrameCopyHooks[0] != 0)
        x2_pxyFrameCopyHooks[0](0);
    if (x2_msgFrameHooks[0] == x2_msgWindowFlush) {
        x2_msgFrameHooks[0]();
    } else if (x2_msgFrameHooks[0] != 0) {
        x2_frame_keep_begin();
        x2_msgFrameHooks[0]();
        renderHookKept(RENDER_HOOK_MSG);
    }
    if (x2_gifStateEffectHook[0] == x2_gifStateDrawBreakShards) {
        x2_gifStateEffectDraw(0);
    } else if (x2_gifStateEffectHook[0] != 0) {
        x2_frame_keep_begin();
        x2_gifStateEffectHook[0](0);
        renderHookKept(RENDER_HOOK_GIF_EFFECT);
    }
    if (x2_pauseDrawHook[0] != 0) {
        x2_frame_keep_begin();
        x2_pauseDrawHook[0](0);
        renderHookKept(RENDER_HOOK_PAUSE);
    }
}

void x2_xglRenderGlobalFadeInit(void) {
    x2_xglRenderGlobalFadeColor = 0;
    xglRenderGlobalFadeCallback = 0;
}

int x2_xglRenderGlobalFadeGet(void) {
    return x2_xglRenderGlobalFadeColor;
}

void x2_xglRenderGlobalFadeSetPacked(int value) {
    x2_xglRenderGlobalFadeColor = value;
}

void x2_xglRenderGlobalFadeSet(float r, float g, float b, float a) {
    if (r < 0.0f)
        r = 0.0f;
    if (g < 0.0f)
        g = 0.0f;
    if (b < 0.0f)
        b = 0.0f;
    if (a < 0.0f)
        a = 0.0f;
    if (1.0f < r)
        r = 1.0f;
    if (1.0f < g)
        g = 1.0f;
    if (1.0f < b)
        b = 1.0f;
    if (1.0f < a)
        a = 1.0f;
    x2_xglRenderGlobalFadeColor = ((int)(r * 255.0f) & 0xff) + (((int)(g * 255.0f) & 0xff) << 8) +
                                  (((int)(b * 255.0f) & 0xff) << 16) + (((int)(a * 128.0f) & 0xff) << 24);
}

/* A sprite over the whole picture, in picture coordinates (ZR_ANCHOR_PICTURE). Corners with four fraction bits. */
static void xglRenderScreenSprite(Zr2dVertex corners[2], u32 rgba, u32 z) {
    memset(corners, 0, 2 * sizeof(corners[0]));
    corners[0].x = 0;
    corners[1].x = x2_frame_picture_width() << 4;
    corners[1].y = RENDER_HEIGHT << 4;
    corners[0].z = corners[1].z = z;
    corners[0].rgba = corners[1].rgba = rgba;
    corners[0].q = corners[1].q = 1.0f;
    corners[0].fog = corners[1].fog = 255;
}

/*
 * Calls the fade callback, then draws the global fade colour over the frame when its alpha
 * is nonzero: one untextured sprite over the whole picture, mixed with the picture as
 * (Cs - Cd) * FIX + Cd with FIX the fade alpha (0x80 is 1.0), with the depth test always
 * passing.
 *
 * The original drew its sprite on every frame, with a factor of 0 that leaves the colours as
 * they are when there is no fade, at depth 0 and with the depth written: the font's drawing
 * settings, sent just before, leave the depth writes on. The depth is therefore back at its
 * farthest after every frame, as the clear at the start of a frame leaves it, also while the
 * field has that clear switched off (xglRenderClearSkipOn). The text of the next frame, drawn
 * at the nearest depth with the depth test GREATER, needs it: the chapter-end screen asks its
 * question over a picture that writes no depth while the clear is off, and without this the
 * question would be drawn on its first frame only.
 */
/* PORT: the fade colour that the picture of a logic frame drew, for the logic frame and the one before it. In a
 * screen that advances by pieces (main/step_loop.h) a picture between two logic frames draws the fade on its way
 * from the logic frame before, each byte along a line; the fade itself steps once per logic frame. */
typedef struct RenderFadeKept {
    uint64_t logic;
    int color;
} RenderFadeKept;

static RenderFadeKept renderFadeKept[2] = {{~(uint64_t)0, 0}, {~(uint64_t)0, 0}};

static int xglRenderGlobalFadeShown(void) {
    const uint64_t logic = x2_xglStepPictureLogicFrame();
    int shown = 0;
    int shift;

    if (!x2_StepDrawRun) {
        if (renderFadeKept[1].logic != logic) {
            renderFadeKept[0] = renderFadeKept[1];
            renderFadeKept[1].logic = logic;
        }
        renderFadeKept[1].color = x2_xglRenderGlobalFadeColor;
    }
    if (!zstep_active() || x2_StepShown >= 1.0f || renderFadeKept[1].logic != logic ||
        renderFadeKept[0].logic == ~(uint64_t)0 || renderFadeKept[0].logic + 1 != logic) {
        return x2_xglRenderGlobalFadeColor;
    }
    /* A fade put on or taken off whole in one logic frame (none to opaque, or back) is a cut, not
     * a step of a fade: the screens that cover the picture so (the opening of the menu, after a
     * picture the game darkened by other means) leave beneath it what the original never showed. */
    {
        const unsigned int fromAlpha = ((unsigned int)renderFadeKept[0].color >> 24) & 0xff;
        const unsigned int toAlpha = ((unsigned int)renderFadeKept[1].color >> 24) & 0xff;
        unsigned int fromColor = (unsigned int)renderFadeKept[0].color;
        unsigned int toColor = (unsigned int)renderFadeKept[1].color;

        if ((fromAlpha == 0 && toAlpha >= 0x80) || (fromAlpha >= 0x80 && toAlpha == 0)) {
            return x2_xglRenderGlobalFadeColor;
        }
        if (fromAlpha == 0) {
            fromColor = toColor & 0x00ffffffu;
        } else if (toAlpha == 0) {
            toColor = fromColor & 0x00ffffffu;
        }
        for (shift = 0; shift < 32; shift += 8) {
            const int from = (int)((fromColor >> shift) & 0xff);
            const int to = (int)((toColor >> shift) & 0xff);

            shown |= (x2_StepShownBetween(from, to, x2_StepShown) & 0xff) << shift;
        }
    }
    return shown;
}

static void xglRenderGlobalFade(void) {
    const int color = xglRenderGlobalFadeShown();
    unsigned int alpha = ((unsigned int)color >> 24) & 0xff;
    ZrFrame *frame;
    ZrState state;
    Zr2dVertex corners[2];

    /* The fade and its callback draw over the whole picture, interface included. */
    x2_frame_layer_begin(ZR_LAYER_POST);
    if (xglRenderGlobalFadeCallback != 0)
        xglRenderGlobalFadeCallback(0);
    frame = x2_frame_current();
    if (frame != 0) {
        zr_state_default(&state);
        state.anchor = ZR_ANCHOR_PICTURE;
        state.depth_test = ZR_DEPTH_ALWAYS;
        state.depth_write = 1;
        if (alpha != 0 && color != 0) {
            state.blend = ZR_BLEND_FIXED;
            state.fixed_alpha = alpha;
        } else {
            /* Only the depth: the colours and their alpha stay. */
            state.color_mask = 0;
        }
        zr_2d_set_state(frame, &state);
        xglRenderScreenSprite(corners, (u32)color & 0xFFFFFF, 0);
        zr_2d_sprite(frame, corners);
    }
    x2_frame_layer_end();
}

/*
 * Per-frame render step: the effects, the models, the frame hook of the screen effects, the
 * final packet callbacks, the fonts and the global fade, then the wait on the frame clock,
 * the buffer exchange and the hand-over of the frame. Scene passes are skipped while the
 * scene-disable flag is set.
 *
 * At the hand-over the original waited for the hardware to finish the frame before, sent
 * the drawing, display and clear settings and started the transfer of the closed packet
 * list. The port hands the frame to the render services there and begins the next one,
 * which starts with the clear.
 */
static void xglRenderMove(void) {
    /* A frame in which the game drew nothing new (x2_xglRenderRepeat): nothing is drawn and the
     * picture before is shown again. What the steps below count per logic frame waits for a
     * frame that holds one. */
    if (x2_xglRenderRepeat) {
        x2_xglRenderRepeat = 0;
        xglRenderSyncMove();
        if (x2_StepDrawTick) {
            x2_xglRenderMoveCount++;
            x2_LoopCount++;
        }
        xglRenderSwapBase();
        xglRenderDispEnvMove();
        xglRenderClearEnvMove();
        x2_frame_repeat();
        return;
    }
    x2_xglRenderFrameBeginFlushEIrq();
    if (RENDER_SCENE_DISABLED == 0)
        x2_sefDrawEffect();
    if (RENDER_SCENE_DISABLED == 0)
        x2_pxyFlush();
    else
        x2_nmlModelFlushClear();
    if (!x2_StepDrawRun)
        x2_gifStateUpdateDrawHook();
    if (RENDER_SCENE_DISABLED == 0)
        xglRenderFinalPacket();
    /* PORT: the text of a logic frame is kept and drawn again in the draw runs after it. */
    if (x2_StepDrawRun) {
        if (!x2_xglRenderFontAgain)
            x2_frame_keep_replay(X2_KEEP_FONT);
        x2_xglFontFlush();
    } else {
        x2_frame_keep_begin();
        x2_xglFontFlush();
        x2_frame_keep_end(X2_KEEP_FONT);
    }
    if (RENDER_SCENE_DISABLED == 0)
        xglRenderGlobalFade();
    /* The finished picture is the other picture buffer of the next frame, for the effects that read it. */
    x2_gsPageKeepLast();
    x2_xglRenderFrameEndFlushEIrq();
    xglRenderSyncMove();
    if (x2_StepDrawTick) {
        x2_xglRenderMoveCount++;
        x2_LoopCount++;
    }
    xglRenderSwapBase();
    xglRenderDispEnvMove();
    xglRenderClearEnvMove();
    /* The finished picture is the picture shown until the next one (capture_redraw). */
    {
        ZrFrame *frame = x2_frame_current();

        if (frame != 0)
            zr_target_capture(frame, X2_FRAME_CAPTURE_SHOWN);
    }
    x2_frame_flip();
    /* The drawing settings sent with a frame hold the scissor of the whole frame. Without it the rows that a list
     * window limits its text to (msgWindowDrawLineList) would cut every menu and text of the frames after it. */
    x2_grResetScissor();
    xglRenderPictureWidth();
    x2_pxyBeginFrame();
}

void x2_xglRenderAndMovieInit(void) {
    x2_xglRenderInit();
    x2_moviePlayerLibraryInit();
}

/* One frame step of the main loop: the render step, the sound settings and the pad read. The
 * pads that the game's logic reads change once per logic frame: they are read when the frame
 * that comes holds the start of one. */
void x2_xglRenderFrame(void) {
    xglRenderMove();
    x2_soundApplySettings();
    if (x2_xglStepRoundTick())
        x2_xglPadRead();
    else
        x2_xglPadLatchBetween();
}
