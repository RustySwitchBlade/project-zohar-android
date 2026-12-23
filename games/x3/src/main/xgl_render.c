/*
 * Frame control: the step that finishes the frame the game drew into, paces the game and starts the next frame.
 *
 * The original collected a frame as a list of hardware packets, closed the list here, waited for the hardware and the
 * vertical sync, swapped or stretched its picture buffers and started the transfer of the list. The port collects a
 * frame of the render services (x3_frame_current), adds the late layers in the same order, waits on the frame clock
 * and hands the frame over (x3_frame_flip) where the original started the transfer. The same design as Episode II's
 * render step (docs/x2/start-up-and-code-overlays.md).
 *
 * The two display modes. The console drew a picture of 512 x 448 and showed it either through a stretch pass into a
 * display buffer of 640 x 448 with 16-bit colour (the scaled mode, the normal mode of the game) or by swapping two
 * buffers of 512 x 448 (the page swap mode of the event viewer). The port produces the picture at the internal
 * resolution and in the picture shape the settings ask for, and the presenter brings it to the window: the stretch is
 * the presenter's. What stays of the two modes is what the game sees of them: the page identities it compares
 * (display_buffer_base, flip_base), the brightness factor that the stretch applied (the same multiply as the
 * brightness pass of the page swap mode), and when the clear is left out. The 16-bit dithering of the stretch is
 * the console's output and is not reproduced.
 */
#include "common.h"
#include "shared.h"
#include "main/xgl_render.h"
#include "main/gs_packet_setup.h"
#include "main/nml_model_set.h"
#include "main/xgl_thread.h"
#include "main/step_loop.h"
#include "x3_frame.h"
#include "x3_gs_page.h"
#include "x3_page.h"
#include "x3_step_audit.h"
#include "x3_battle_pilot.h"
#include "zohar/zr.h"
#include "zohar/zrt.h"
#include "zohar/zstep.h"

#include <string.h>
#include "main/filter.h"

/* The steps of the render step that other files own. */
void x3_sefDrawEffectRecords3D(void);
void x3_pxyStateConsumeDirty(void);
void x3_xglFontUpdateState(void);
void x3_pxyResetAndDisablePending(void);
void x3_soundApplySettings(void);
void x3_xglPadRead(void);
void x3_xglPadPollBetween(void);
void x3_moviePlayerInit(void);
void x3_xglStudioReset(void);
void x3_xglStudioMainCameraInit(void);
/* PORT: the cameras take the width of a wider picture (xgl_studio.c, as Episode II's x2_xglStudioPictureWidth). */
void x3_xglStudioPictureWidth(int before, int now);

/* The fixed display geometry of this build: a 512x448 frame, 32-bit colour, 24-bit depth. The page numbers are those
 * of the console's picture memory (one frame is 0x70 pages): the port keeps them as the identities of the buffers. */
#define RENDER_DEPTH_PSM 0x31 /* 24-bit depth */
#define RENDER_FRAME_PSM 0    /* 32-bit colour */
#define RENDER_FRAME_WIDTH 512
#define RENDER_FRAME_HEIGHT 448
#define RENDER_FRAME_PAGES 0x70
#define RENDER_PAGE_WORK (RENDER_FRAME_PAGES * 3)
#define RENDER_PAGE_AUX 0xC0
#define RENDER_PAGE_TEXTURE 0x1C0
#define RENDER_PAGE_AUX2 0x1E0
#define RENDER_DEFAULT_VSYNCS 2
#define RENDER_FADE_NEUTRAL 0x80
#define RENDER_CLEAR_COLOR_DEFAULT 0x80000000
/* The picture formats of the scaled display (16-bit colour, 640 wide, the picture stretched by 1.25). */
#define RENDER_PSM_CT16 2
#define RENDER_SCALED_DISPLAY_WIDTH 0x280
#define RENDER_DISPLAY_HEIGHT 0x1C0
/* The second circuit's switch and the blend source in the display settings. */
#define RENDER_PMODE_SECOND_CIRCUIT 0x2
#define RENDER_PMODE_ALPHA_FROM_PMODE 0x40
/* 480p moves the picture down by 16 scan lines. */
#define RENDER_PROGRESSIVE_DISPLAY_DY 0x10
/* Where the console's library put a picture on an NTSC screen: the position, and the count of output dots that a
 * line of pixels is spread over. */
#define RENDER_DISPLAY_X 636
#define RENDER_DISPLAY_Y 50
#define RENDER_DISPLAY_DOTS 2560
/* The scan line modes. */
#define SCANLINE_INTERP_OFF 0
#define SCANLINE_INTERP_CIRCUIT_BLEND 1 /* the second circuit one line higher, mixed half and half */
#define SCANLINE_INTERP_PACKET 2        /* the picture drawn over itself one line lower */
#define RENDER_CIRCUIT_BLEND_ALPHA 0x80
/* The display settings that the switch of the scaled mode writes: the picture buffer, its width and format, and the
 * magnification of the first circuit (640 wide in 16 bits with MAGH 3, or 512 wide in 32 bits with MAGH 4). */
#define RENDER_DISPFB_SCALED 0x11470
#define RENDER_DISPFB_PAGE_SWAP 0x10E0
#define RENDER_DISPLAY_MAGH_MASK 0xFFFFFFFFF87FFFFFULL
#define RENDER_DISPLAY_MAGH_SCALED 0x01800000ULL
#define RENDER_DISPLAY_MAGH_PAGE_SWAP 0x02000000ULL

/* Small data of xgl_render (.sdata, in the original's order). */
s32 x3_xglRenderGlobalFadeValue = 0;
u8 x3_gStateExchangeEnabled = 0;
unsigned char x3_xglRenderLocked = 0;
unsigned char x3_xglRenderClearSkip = 0;
s8 x3_gStateExchangeOverride = 0;
unsigned char x3_xglRenderHeld = 0;
signed char x3_gVsyncsPerFrame = 0;
int x3_xglRenderMoveCount = 0;
int x3_LoopCount = 0;
int x3_ScanLineInterpolate = 0;
s32 x3_xglRenderIoActive = 0;
int x3_xglRenderRepeat = 0;
int x3_xglRenderFontAgain = 0;
static unsigned char sScaledModeRequested;

GsDispEnv x3_xglRenderDispEnvBlock = {0};
XglClearPacket x3_gEnvFlags = {0};
XglRenderStateBlock x3_gRenderStateBlock = {0};

/* The base of the texture area in blocks, for the 2D draws that name a texture by its place (x3_draw.h, x3_picture.h)
 * and for the game code that builds the texture words of the menu atlas. */
unsigned int x3_draw_texture_base_blocks(void) {
    return (unsigned int)x3_gRenderStateBlock.texture_base << 5;
}

/* Turns the state exchange off and clears its override. Returns whether it was on. */
u8 x3_stateExchangeOff(void) {
    s32 wasEnabled;

    wasEnabled = x3_gStateExchangeEnabled;
    x3_gStateExchangeOverride = 0;
    x3_gStateExchangeEnabled = 0;
    return wasEnabled;
}

/* Turns the state exchange on and sets its override. Returns whether it was on before. */
u8 x3_stateExchangeOn(void) {
    s32 wasEnabled;

    wasEnabled = x3_gStateExchangeEnabled;
    x3_gStateExchangeOverride = 1;
    x3_gStateExchangeEnabled = 1;
    return wasEnabled;
}

/* Clears the state exchange override flag. */
void x3_stateExchangeOverrideClear(void) {
    x3_gStateExchangeOverride = 0;
}

/* Sets the state exchange override flag. */
void x3_stateExchangeOverrideSet(void) {
    x3_gStateExchangeOverride = 1;
}

/* Nonzero while the render state is in the scaled display mode. */
s32 x3_xglRenderScaledModeIsOn(void) {
    return x3_gRenderStateBlock.scaledDisplayMode != 0;
}

/*
 * Copied the display page into the work page (a local copy of 512 x 448 sent at once, outside the frame's packet).
 * The work page is the capture slot X3_FRAME_CAPTURE_FLIP: the picture of the frame being built is captured as it
 * stands. The title calls it (titleSendFrameTags) right after a frame boundary, before it draws, with the clear set
 * to the depth only: the frame then still holds the last finished picture, the picture on show that the original
 * copied and that the title's fades read.
 */
void x3_xglRenderCopyDisplayToWork(void) {
    ZrFrame *frame = x3_frame_current();

    if (frame != 0)
        zr_target_capture(frame, X3_FRAME_CAPTURE_FLIP);
}

/* ---- Frame pacing ---- */

X3RenderPace x3_xglRenderPaces[X3_RENDER_PACE_KINDS];

int x3_xglRenderPaceOf(unsigned long long *fieldMillionths, int *logic) {
    const ZstepSpan span = x3_xglStepHandedSpan();

    *fieldMillionths = 1000000ull * (unsigned long long)x3_xglStepLoopFields() * span.num / span.den;
    *logic = span.ticks != 0;
    return x3_xglStepHandedWhole() ? X3_RENDER_PACE_WHOLE : X3_RENDER_PACE_PIECES;
}

/* PORT: counts the picture by the kind of loop that ended it (x3_xglRenderPaces, the run report). */
static int xglRenderPaceCount(void) {
    unsigned long long fieldMillionths;
    int logic;
    const int kind = x3_xglRenderPaceOf(&fieldMillionths, &logic);

    x3_xglRenderPaces[kind].pictures++;
    x3_xglRenderPaces[kind].logicFrames += (unsigned long long)logic;
    x3_xglRenderPaces[kind].fieldMillionths += fieldMillionths;
    return kind;
}

/*
 * Waits until the frame has lasted its display fields (x3_gVsyncsPerFrame).
 *
 * The original counted vertical syncs in an interrupt handler, polled the counter here together with the state of
 * the transfer of the frame before (which it restarted with a copy of the picture on show when it hung), and gave the
 * movie middleware its turn between the polls. The frame clock does the waiting now and reports the extra fields:
 * frame_delta says that the frame before was late, syncBacklogFull that it lasted three fields or more, and
 * vsync_tick_count holds the fields it lasted (the render step turns them into skipped_frame_count). The render
 * services take a whole frame at the hand-over, so no transfer can hang.
 */
static void xglRenderSyncWait(void) {
    int late = 0;
    const int fields = x3_xglStepLoopFields();
    const ZstepSpan span = x3_xglStepHandedSpan();
    const int kind = xglRenderPaceCount();
    const bool counts = span.ticks != 0;

    x3_gRenderStateBlock.frame_delta = 0;
    x3_gRenderStateBlock.syncBacklogFull = 0;
    if (span.num == span.den && span.den != 1000000u) {
        zrt_clock_wait_frame(fields, &late);
        if (late > 0)
            x3_gRenderStateBlock.frame_delta = 1;
        if (fields + late >= 3)
            x3_gRenderStateBlock.syncBacklogFull = 1;
        x3_gRenderStateBlock.vsync_tick_count = (unsigned short)(fields + late);
        return;
    }
    if (kind == X3_RENDER_PACE_PIECES)
        x3_step_test_delay();
    /* A frame shorter than a logic frame of the loop lasts its share of the logic frame's fields, or what it took
     * when nothing fixes the rate. A logic frame is counted when one began in it. */
    if (zstep_measured()) {
        x3_xglStepElapsed(zrt_clock_mark_span(fields, counts));
    } else {
        /* A frame that took longer than its share hands the time it lost to the next frames, which advance the game
         * by that on top of their share: the game keeps pace with the clock and with the sound. */
        const unsigned int planned = zstep_frame_millionths();
        const unsigned int actual = zrt_clock_wait_span(fields, planned, 1000000u, counts, &late);

        if (actual > planned)
            x3_xglStepLate(actual - planned);
    }
    /* The fields of a frame shorter than a logic frame count only on the frame that holds its start. */
    x3_gRenderStateBlock.vsync_tick_count = (unsigned short)(span.ticks != 0 ? fields : 0);
}

/* ---- The display and clear settings ---- */

void x3_xglRenderSetDefDispEnv(GsDispEnv *env, short psm, short width, short height, int dx, int dy) {
    const int dotsPerPixel = (RENDER_DISPLAY_DOTS + width - 1) / width;

    memset(env, 0, sizeof(*env));
    env->pmode.secondCircuitEnable = 1;
    env->pmode.mmod = 1;
    env->firstDispfb.dispfbFields.fbw = (unsigned int)(width + 63) / 64;
    env->firstDispfb.dispfbFields.psm = (unsigned int)psm;
    env->firstDisplay.displayFields.dx = (unsigned int)(RENDER_DISPLAY_X + dx * dotsPerPixel);
    env->firstDisplay.displayFields.dy = (unsigned int)(RENDER_DISPLAY_Y + dy);
    env->firstDisplay.displayFields.magh = (unsigned int)(dotsPerPixel - 1);
    env->firstDisplay.displayFields.magv = 0;
    env->firstDisplay.displayFields.dw = (unsigned int)(width * dotsPerPixel - 1);
    env->firstDisplay.displayFields.dh = (unsigned int)(height - 1);
}

/* Sets up the display settings from the render state (or the scaled mode), enables only the first circuit, and copies
 * its buffer and place into the second circuit and the base display. */
static void xglRenderDispEnvInit(void) {
    if (x3_gRenderStateBlock.scaledDisplayMode) {
        x3_xglRenderSetDefDispEnv(&x3_xglRenderDispEnvBlock, RENDER_PSM_CT16, RENDER_SCALED_DISPLAY_WIDTH,
                                  RENDER_DISPLAY_HEIGHT, 0, 0);
    } else {
        x3_xglRenderSetDefDispEnv(&x3_xglRenderDispEnvBlock, x3_gRenderStateBlock.psm, x3_gRenderStateBlock.frame_width,
                                  x3_gRenderStateBlock.frame_height, 0, 0);
    }
    x3_xglRenderDispEnvBlock.pmodeWord &= ~RENDER_PMODE_SECOND_CIRCUIT;
    x3_xglRenderDispEnvBlock.pmodeWord &= ~RENDER_PMODE_ALPHA_FROM_PMODE;
    if (x3_gRenderStateBlock.progressiveMode) {
        x3_xglRenderDispEnvBlock.firstDisplay.displayFields.dy += RENDER_PROGRESSIVE_DISPLAY_DY;
    }
    x3_xglRenderDispEnvBlock.baseDisplay.packed = x3_xglRenderDispEnvBlock.firstDisplay.packed;
    x3_xglRenderDispEnvBlock.secondDispfb.packed = x3_xglRenderDispEnvBlock.firstDispfb.packed;
    x3_xglRenderDispEnvBlock.secondDisplay.packed = x3_xglRenderDispEnvBlock.firstDisplay.packed;
    x3_xglRenderDispEnvBlock.extbuf = 0;
    x3_xglRenderDispEnvBlock.extdata.packed = 0;
    x3_xglRenderDispEnvBlock.extwrite = 0;
}

/*
 * Applies the scan line mode to the display settings. Mode 1 (the only mode of the release) showed the picture
 * through both display circuits, the second one a line higher, mixed half and half to calm the flicker of the
 * interlaced picture. Mode 2 left the circuits as they were and drew the picture over itself one line lower at one
 * half at the end of the frame.
 *
 * PORT: the mix goes to the presenter, which shows it as the player's line blend setting allows, over a picture of
 * any width and size. The game picture stays as drawn.
 */
static void xglRenderDispEnvMove(void) {
    switch (x3_ScanLineInterpolate) {
    case SCANLINE_INTERP_OFF: x3_xglRenderDispEnvBlock.pmode.firstCircuitEnable = 0; break;
    case SCANLINE_INTERP_CIRCUIT_BLEND:
        x3_xglRenderDispEnvBlock.secondDispfb.dispfbFields.fbp = x3_xglRenderDispEnvBlock.firstDispfb.dispfbFields.fbp;
        x3_xglRenderDispEnvBlock.pmode.firstCircuitEnable = x3_xglRenderDispEnvBlock.pmode.secondCircuitEnable;
        x3_xglRenderDispEnvBlock.pmode.alp = RENDER_CIRCUIT_BLEND_ALPHA;
        x3_xglRenderDispEnvBlock.secondDisplay.displayFields.dx = x3_xglRenderDispEnvBlock.firstDisplay.displayFields.dx;
        x3_xglRenderDispEnvBlock.secondDisplay.displayFields.dy =
            x3_xglRenderDispEnvBlock.firstDisplay.displayFields.dy - 1;
        break;
    default: break;
    }
    if (x3_frame_session() != 0) {
        int lines = 0;
        int weight = 255;

        if (x3_ScanLineInterpolate == SCANLINE_INTERP_PACKET) {
            lines = 1;
            weight = RENDER_CIRCUIT_BLEND_ALPHA;
        } else if (x3_xglRenderDispEnvBlock.pmode.firstCircuitEnable &&
                   x3_xglRenderDispEnvBlock.pmode.secondCircuitEnable) {
            lines = (int)x3_xglRenderDispEnvBlock.firstDisplay.displayFields.dy -
                    (int)x3_xglRenderDispEnvBlock.secondDisplay.displayFields.dy;
            weight = (int)x3_xglRenderDispEnvBlock.pmode.alp;
        }
        zr_frame_line_blend(x3_frame_session()->render, lines > 0 ? lines : 0, weight);
    }
}

/* Selects the depth-clear: the clear at the start of a frame writes the depth only. */
void x3_xglRenderClearDepth(void) {
    x3_gEnvFlags.test = RENDER_CLEAR_TEST_DEPTH;
}

/* Selects the frame-clear: the clear at the start of a frame writes colour, alpha and depth. */
void x3_xglRenderClearFrame(void) {
    x3_gEnvFlags.test = RENDER_CLEAR_TEST_FRAME;
}

/* Sets the clear colour from one 0xAABBGGRR word, one byte per channel. */
void x3_xglRenderClearColor(u32 color) {
    x3_gEnvFlags.color.red = color;
    x3_gEnvFlags.color.green = color >> 8;
    x3_gEnvFlags.color.blue = color >> 16;
    x3_gEnvFlags.color.alpha = color >> 24;
}

/* The clear of a frame: colour and depth, with the default colour. */
static void xglRenderClearEnvInit(void) {
    x3_xglRenderClearFrame();
    x3_xglRenderClearColor(RENDER_CLEAR_COLOR_DEFAULT);
}

/*
 * Passes the clear settings on to the frame that begins next.
 *
 * The original placed the clear sprites of 512 x 448 at the start of the frame's drawing: in the scaled mode after the
 * stretch pass at the start of the next packet, in the page swap mode over a transfer of their own just before the
 * packet. It left them out while the render was locked (the movies keep their picture), and in the page swap mode for
 * one frame after the switch out of the scaled mode (xglRenderClearSkip, so that the copied picture stays). Here every
 * frame begins with the matching clear of the render services, over the whole picture of any shape. A frame without
 * a clear starts from the picture of the frame before.
 *
 * PORT: the page swap mode took the settings of the frame being ended for its clear, the scaled mode those of the
 * frame before it. The port takes them at the end of the frame before in both modes (a screen that changes the clear
 * in the page swap mode sees it one frame later).
 */
static void xglRenderClearEnvMove(void) {
    const u32 rgba = (u32)x3_gEnvFlags.color.red | ((u32)x3_gEnvFlags.color.green << 8) |
                     ((u32)x3_gEnvFlags.color.blue << 16) | ((u32)x3_gEnvFlags.color.alpha << 24);

    /* PORT: the developer's check X3_STEP_FREEZE starts every frame from a picture cleared to magenta, so that a
     * draw run that leaves out something the logic frame drew shows it. */
    if (x3_step_freeze()) {
        x3_frame_set_clear(1, 1, 0x80FF00FFu);
        return;
    }
    if (x3_xglRenderLocked != 0 || (x3_gRenderStateBlock.scaledDisplayMode == 0 && x3_xglRenderClearSkip != 0)) {
        x3_frame_set_clear(0, 0, rgba);
        return;
    }
    switch (x3_gEnvFlags.test) {
    case RENDER_CLEAR_TEST_FRAME: x3_frame_set_clear(1, 1, rgba); break;
    case RENDER_CLEAR_TEST_DEPTH: x3_frame_set_clear(0, 1, rgba); break;
    default: x3_frame_set_clear(0, 0, rgba); break;
    }
}

/* The fixed display geometry: the display page is the second frame in the scaled mode, else the first. Then the
 * settings and the studio cameras. The resolution is not read. */
void x3_xglRenderSetReso(int resolution) {
    const int picture_width = x3_frame_picture_width();

    (void)resolution;
    x3_gRenderStateBlock.depth_psm = RENDER_DEPTH_PSM;
    x3_gRenderStateBlock.psm = RENDER_FRAME_PSM;
    x3_gRenderStateBlock.frame_width = (short)(picture_width >= ZR_GAME_WIDTH ? picture_width : RENDER_FRAME_WIDTH);
    x3_gRenderStateBlock.frame_height = RENDER_FRAME_HEIGHT;
    x3_gRenderStateBlock.zbuf_base = 0;
    x3_gRenderStateBlock.dispfb_base = RENDER_FRAME_PAGES;
    x3_gRenderStateBlock.prev_dispfb_base = RENDER_FRAME_PAGES * 2;
    x3_gRenderStateBlock.work_buffer_base = RENDER_PAGE_WORK;
    x3_gRenderStateBlock.aux_page = RENDER_PAGE_AUX;
    x3_gRenderStateBlock.texture_base = RENDER_PAGE_TEXTURE;
    x3_gRenderStateBlock.aux_page2 = RENDER_PAGE_AUX2;
    if (x3_gRenderStateBlock.scaledDisplayMode != 0) {
        x3_gRenderStateBlock.display_buffer_base = RENDER_FRAME_PAGES * 2;
    } else {
        x3_gRenderStateBlock.display_buffer_base = RENDER_FRAME_PAGES;
    }
    x3_gRenderStateBlock.flip_base = x3_gRenderStateBlock.prev_dispfb_base;
    xglRenderDispEnvInit();
    xglRenderClearEnvInit();
    x3_xglStudioReset();
    x3_xglStudioMainCameraInit();
}

/* Fade alpha: the fade level times the fade gain (shift 7), clamped to 0xFF at the top. */
s32 x3_xglRenderFadeAlpha(void) {
    s32 scaled;
    scaled = (x3_gRenderStateBlock.fade_level * x3_gRenderStateBlock.fade_gain) >> 7;
    return (scaled >= 0x100) ? (0xFF) : (scaled);
}

/*
 * Takes a picture width that changed since the last frame (the option of the picture's shape): the width of the
 * render state, and with it the cameras that drew the whole picture or a window of it.
 */
static void xglRenderPictureWidth(void) {
    const int before = x3_gRenderStateBlock.frame_width;
    const int now = x3_frame_picture_width();

    if (now == before || now < ZR_GAME_WIDTH) {
        return;
    }
    x3_gRenderStateBlock.frame_width = (short)now;
    x3_xglStudioPictureWidth(before, now);
    /* The wider or narrower picture does not follow on from the last one. */
    x3_frame_camera_cut();
}

/* The page roles after a frame. In the scaled mode the pages stay (the stretch pass of the original copied the
 * finished picture out to the display buffer at the start of the next frame, and the clear followed it). In the page
 * swap mode the page just drawn is shown and the page shown becomes the next one drawn into. Then the frame count
 * takes a late frame into account. */
void x3_xglRenderSwapBase(void) {
    unsigned short previousDisplayBase;

    xglRenderPictureWidth();
    if (x3_gRenderStateBlock.scaledDisplayMode == 0) {
        x3_gRenderStateBlock.prev_dispfb_base = x3_gRenderStateBlock.dispfb_base;
        previousDisplayBase = x3_gRenderStateBlock.display_buffer_base;
        x3_gRenderStateBlock.dispfb_base = x3_gRenderStateBlock.flip_base;
        x3_gRenderStateBlock.display_buffer_base = x3_gRenderStateBlock.flip_base;
        x3_gRenderStateBlock.flip_base = previousDisplayBase;
    }
    x3_gRenderStateBlock.render_status = 0;
    x3_gRenderStateBlock.frame_count += x3_gRenderStateBlock.frame_delta;
}

/* Clears the switch of the second circuit in the display settings. */
void x3_xglRenderDispEnvFlagClear(void) {
    x3_xglRenderDispEnvBlock.pmodeWord &= ~RENDER_PMODE_SECOND_CIRCUIT;
}

/* Sets the switch of the second circuit in the display settings: the picture is shown. */
void x3_xglRenderDispEnvFlagSet(void) {
    x3_xglRenderDispEnvBlock.pmodeWord |= RENDER_PMODE_SECOND_CIRCUIT;
}

/* Locks the frame: while xglRenderLocked is set the clear is left out. */
void x3_xglRenderLockSet(void) {
    x3_xglRenderLocked = 1;
}

/* Unlocks the frame: the clear is made again. */
void x3_xglRenderLockClear(void) {
    x3_xglRenderLocked = 0;
}

/* Releases the hold of the page swap (xglRenderHeld cleared). */
void x3_xglRenderHoldClear(void) {
    x3_xglRenderHeld = 0;
}

/* Holds the page swap: while xglRenderHeld is set, the render step does not swap the pages. Its only caller (the
 * end of the event viewer, EventViewer.c) sets and clears it with no frame between. */
void x3_xglRenderHoldSet(void) {
    x3_xglRenderHeld = 1;
}

/* Sets the requested scaled-mode flag from the argument. PAL or progressive mode forces it on. */
void x3_xglRenderScaledModeSet(s32 active) {
    if (x3_gRenderStateBlock.palMode != 0 || x3_gRenderStateBlock.progressiveMode != 0) {
        active = 1;
    }
    sScaledModeRequested = active;
}

/*
 * Switches the page roles when the requested scaled-mode flag changes, as the original did: a switch from the page
 * swap mode waits until the page on show is the first one.
 *
 * The original copied the picture between the pages at the switch (out of the scaled mode: the last picture into the
 * page that the page swap shows first, and the next clear left out, into it: the stretch pass at once). The render
 * services keep one picture, which the next frame starts from when its clear is left out: the copies are the
 * bookkeeping of the pages and of the display settings only.
 */
static void xglRenderScaledModeSwitch(void) {
    u8 scaledRequested;
    s32 scaledRequestedRaw;

    scaledRequestedRaw = sScaledModeRequested;
    scaledRequested = scaledRequestedRaw;
    if (x3_gRenderStateBlock.scaledDisplayMode == scaledRequested) {
        return;
    }
    if (x3_gRenderStateBlock.scaledDisplayMode == 0 && x3_gRenderStateBlock.dispfb_base != RENDER_FRAME_PAGES) {
        return;
    }
    x3_gRenderStateBlock.scaledDisplayMode = scaledRequestedRaw;
    if (scaledRequested != 0) {
        x3_xglRenderDispEnvBlock.firstDispfb.packed = RENDER_DISPFB_SCALED;
        x3_xglRenderDispEnvBlock.firstDisplay.packed =
            (x3_xglRenderDispEnvBlock.firstDisplay.packed & RENDER_DISPLAY_MAGH_MASK) | RENDER_DISPLAY_MAGH_SCALED;
        x3_gRenderStateBlock.dispfb_base = RENDER_FRAME_PAGES;
        x3_gRenderStateBlock.prev_dispfb_base = RENDER_FRAME_PAGES * 2;
    } else {
        x3_xglRenderDispEnvBlock.firstDispfb.packed = RENDER_DISPFB_PAGE_SWAP;
        x3_xglRenderDispEnvBlock.firstDisplay.packed =
            (x3_xglRenderDispEnvBlock.firstDisplay.packed & RENDER_DISPLAY_MAGH_MASK) | RENDER_DISPLAY_MAGH_PAGE_SWAP;
        x3_xglRenderClearSkip = 1;
        x3_gRenderStateBlock.dispfb_base = RENDER_FRAME_PAGES * 2;
        x3_gRenderStateBlock.prev_dispfb_base = RENDER_FRAME_PAGES;
    }
    x3_xglRenderDispEnvBlock.secondDispfb.packed = x3_xglRenderDispEnvBlock.firstDispfb.packed;
    x3_xglRenderDispEnvBlock.secondDisplay.packed = x3_xglRenderDispEnvBlock.firstDisplay.packed;
    x3_gRenderStateBlock.display_buffer_base = RENDER_FRAME_PAGES * 2;
    x3_gRenderStateBlock.flip_base = x3_gRenderStateBlock.prev_dispfb_base;
}

/*
 * The render reset: neutral brightness, scan line mode 1, the fixed display geometry, cleared counters and per-frame
 * state, no final packet callbacks, fade and state exchange reset, unlocked and not held.
 *
 * The original also reset the console's display (the video mode, the vertical sync handler) and enabled the
 * interrupt of the transfer markers. The program's window and the frame clock stand for them.
 */
void x3_xglRenderInit(void) {
    int i;

    x3_gRenderStateBlock.fade_gain = RENDER_FADE_NEUTRAL;
    x3_gRenderStateBlock.fade_level = RENDER_FADE_NEUTRAL;
    x3_gRenderStateBlock.palMode = 0;
    x3_gRenderStateBlock.progressiveMode = 0;
    x3_gRenderStateBlock.stretchFullColor = 0;
    x3_ScanLineInterpolate = SCANLINE_INTERP_CIRCUIT_BLEND;
    x3_xglRenderSetReso(0);
    x3_xglRenderMoveCount = 0;
    x3_LoopCount = 0;
    x3_gVsyncsPerFrame = RENDER_DEFAULT_VSYNCS;
    x3_gRenderStateBlock.render_status = 0;
    x3_gRenderStateBlock.frame_count = 0;
    x3_gRenderStateBlock.frame_delta = 0;
    x3_gRenderStateBlock.path_busy_flag = 0;
    x3_gRenderStateBlock.vsync_tick_count = 0;
    x3_gRenderStateBlock.skipped_frame_count = 0;
    for (i = 0; i < RENDER_FINAL_CALLBACK_COUNT; i++) {
        x3_gRenderStateBlock.finalPacketCallbacks[i] = 0;
    }
    x3_xglRenderGlobalFadeReset();
    x3_nmlModelConstruct();
    x3_stateExchangeOff();
    x3_xglRenderLocked = 0;
    x3_xglRenderHoldClear();
    /* The first frame begins with the default clear. */
    xglRenderClearEnvMove();
}

/*
 * Runs the final packet callbacks in slot order. The original handed each one the frame's packet. The callbacks draw
 * into the frame being built (x3_frame_current) and get no packet.
 *
 * PORT: a frame without a logic frame (a draw run, x3_StepDrawRun) runs the callbacks of the logic frame before it
 * again, as they were installed then: most of them change state when they run (a fade's step, records and queues
 * that they empty), so their 2D draws of the logic frame are kept and drawn again in their place.
 * A pass that draws from the state alone and draws what cannot be kept runs again: the model library's entry group.
 * The slots of Episode III: 2 the echo blur (gifState.c), 7 and 18 the screen filter (filter.c), 10 the range
 * indicator and 19 the message planes (njPlane.c, databaseNatives.c), 13 and 14 the model library, the battle's slot
 * (ov02) and the placed records of the minigame (ov04). The passes that read the picture (2, 7, 18) are reviewed when
 * their systems advance by pieces.
 */
static XglRenderFadeCallback renderTickSlots[RENDER_FINAL_CALLBACK_COUNT];

/* Menu and battle HUD hooks that run again on between-frame draw runs (padStatus.c, dataMode.c, NarrEv.c,
 * hudScene.c, hudSequence.c). */
void x3_menuDrawListRun(XglPacket *packet);
int x3_menuDrawListPending(void);
void x3_dataModeDrawHook(XglPacket *packet);
void x3_narrEvDrawHud(XglPacket *packet);
void x3_sceneDrawLayers(XglPacket *packet);
void x3_sceneDispatchFrame(XglPacket *packet);
void x3_sceneShatterTransitionUpdate(XglPacket *packet);
void x3_placedRecordsDrawCallback(XglPacket *packet);
void x3_messageFrameDraw(XglPacket *packet);

/* The slots that draw again in a draw run: the effects' glow, 2D and 3D passes (slots 1, 4, 8 and 16, seft.c),
 * the battle/E.S. face cut-ins (slot 9), the model library's entry group five (slot 13), the screen effects and
 * filters (gifState, filter, shatter, gifFade), and the battle HUD hooks (which manage their own kept draws).
 * The frame copy of slot 14 belongs to the logic frame. */
#define RENDER_CALLBACK_SEF_GLOW 1
#define RENDER_CALLBACK_SEF_2D 4
#define RENDER_CALLBACK_SEF_3D 8
#define RENDER_CALLBACK_SEF_FLAGGED_3D 16

static int renderHookDrawsAgain(int index, XglRenderFadeCallback function) {
    return index == RENDER_CALLBACK_SEF_GLOW || index == RENDER_CALLBACK_SEF_2D || index == RENDER_CALLBACK_SEF_3D ||
           index == RENDER_CALLBACK_SEF_FLAGGED_3D || index == RENDER_CALLBACK_PXY_ENTRY_GROUP ||
           index == X3_RENDER_HOOK_ROBO_SCENE || function == x3_gifStateDrawEchoBlur ||
           function == x3_gifStateModeDraw || function == x3_slotSendFrame || function == x3_slotSetFixedValue ||
           function == x3_sceneShatterTransitionUpdate || function == x3_gifFadeFrameCallback ||
           function == x3_sceneDrawLayers || function == x3_sceneDispatchFrame ||
           function == x3_placedRecordsDrawCallback || function == x3_messageFrameDraw;
}

static void xglRenderFinalPacketAgain(void) {
    int i;

    for (i = 0; i < RENDER_FINAL_CALLBACK_COUNT; i++) {
        XglRenderFadeCallback function = renderTickSlots[i];
        if (function == 0 || i == RENDER_CALLBACK_PXY_FRAME_COPY)
            continue;
        if (renderHookDrawsAgain(i, function) ||
            (i == X3_RENDER_HOOK_GAME_LOOP &&
             ((function == x3_menuDrawListRun && x3_menuDrawListPending()) || function == x3_dataModeDrawHook ||
              function == x3_narrEvDrawHud)))
            function(0);
        else
            x3_frame_keep_replay(X3_KEEP_RENDER_HOOKS + i);
    }
}

static void xglRenderFinalPacket(void) {
    XglRenderFadeCallback function;
    int i;

    if (x3_StepDrawRun) {
        xglRenderFinalPacketAgain();
        return;
    }
    for (i = 0; i < RENDER_FINAL_CALLBACK_COUNT; i++) {
        function = x3_gRenderStateBlock.finalPacketCallbacks[i];
        if (i == X3_RENDER_HOOK_GIF_STATE && function != 0)
            function = x3_gifStateModeDraw;
        renderTickSlots[i] = function;
        if (function == 0)
            continue;
        if (renderHookDrawsAgain(i, function)) {
            function(0);
        } else {
            x3_frame_keep_begin();
            function(0);
            x3_frame_keep_end(X3_KEEP_RENDER_HOOKS + i);
        }
    }
}

/* Clears the global fade value and its callback. */
void x3_xglRenderGlobalFadeReset(void) {
    x3_xglRenderGlobalFadeValue = 0;
    x3_gRenderStateBlock.globalFadeCallback = 0;
    x3_xglRenderGlobalFadeCut();
}

/* Returns the packed global fade colour (0xAABBGGRR). */
s32 x3_xglRenderGlobalFadeValueGet(void) {
    return x3_xglRenderGlobalFadeValue;
}

/* Sets the packed global fade colour (0xAABBGGRR). */
void x3_xglRenderGlobalFadeValueSet(s32 fadeValue) {
    x3_xglRenderGlobalFadeValue = fadeValue;
}

/* Clamps the four components to 0..1, then packs red, green and blue (x255) and alpha (x128) bytes into
 * xglRenderGlobalFadeValue as 0xAABBGGRR. No file calls it. */
void x3_xglRenderGlobalFadeSet(float red, float green, float blue, float alpha) {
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
    if (1.0f < red) {
        red = 1.0f;
    }
    if (1.0f < green) {
        green = 1.0f;
    }
    if (1.0f < blue) {
        blue = 1.0f;
    }
    if (1.0f < alpha) {
        alpha = 1.0f;
    }
    x3_xglRenderGlobalFadeValue = ((int)(red * 255.0f) & 0xff) + (((int)(green * 255.0f) & 0xff) << 8) +
                                  (((int)(blue * 255.0f) & 0xff) << 16) + (((int)(alpha * 128.0f) & 0xff) << 24);
}

/* A sprite over the whole picture, in picture coordinates (ZR_ANCHOR_PICTURE). Corners with four fraction bits. */
static void xglRenderScreenSprite(Zr2dVertex corners[2], u32 rgba, u32 z) {
    memset(corners, 0, 2 * sizeof(corners[0]));
    corners[0].x = 0;
    corners[1].x = x3_frame_picture_width() << 4;
    corners[1].y = RENDER_FRAME_HEIGHT << 4;
    corners[0].z = corners[1].z = z;
    corners[0].rgba = corners[1].rgba = rgba;
    corners[0].q = corners[1].q = 1.0f;
    corners[0].fog = corners[1].fog = 255;
}

/* PORT: the fade colour that the picture of a logic frame drew, for the logic frame and the one before it. In a screen
 * that advances by pieces (main/step_loop.h) a picture between two logic frames draws the fade on its way from the
 * logic frame before, each byte along a line. The fade itself steps once per logic frame. A fade put on or taken off
 * whole in one logic frame is a cut and shows at once. */
typedef struct RenderFadeKept {
    uint64_t logic;
    int color;
} RenderFadeKept;

static RenderFadeKept renderFadeKept[2] = {{~(uint64_t)0, 0}, {~(uint64_t)0, 0}};

/* Marks the next global fade value as a cut so a fresh fade snaps cleanly on frame 0 instead of interpolating from an
 * unrelated previous fade value. */
void x3_xglRenderGlobalFadeCut(void) {
    renderFadeKept[0].logic = ~(uint64_t)0;
    renderFadeKept[1].logic = ~(uint64_t)0;
}

static int xglRenderGlobalFadeShown(void) {
    const uint64_t logic = x3_xglStepPictureLogicFrame();
    int shown = 0;
    int shift;

    if (!x3_StepDrawRun) {
        if (renderFadeKept[1].logic != logic) {
            renderFadeKept[0] = renderFadeKept[1];
            renderFadeKept[1].logic = logic;
        }
        renderFadeKept[1].color = x3_xglRenderGlobalFadeValue;
    }
    if (!zstep_active() || x3_StepShown >= 1.0f || renderFadeKept[1].logic != logic ||
        renderFadeKept[0].logic == ~(uint64_t)0 || renderFadeKept[0].logic + 1 != logic) {
        return x3_xglRenderGlobalFadeValue;
    }
    {
        const unsigned int oldAlpha = ((unsigned int)renderFadeKept[0].color >> 24) & 0xff;
        const unsigned int newAlpha = ((unsigned int)renderFadeKept[1].color >> 24) & 0xff;

        if ((oldAlpha == 0 && newAlpha >= 0x80) || (oldAlpha >= 0x80 && newAlpha == 0)) {
            return x3_xglRenderGlobalFadeValue;
        }
        for (shift = 0; shift < 32; shift += 8) {
            int from = (int)(((unsigned int)renderFadeKept[0].color >> shift) & 0xff);
            int to = (int)(((unsigned int)renderFadeKept[1].color >> shift) & 0xff);

            if (shift < 24) {
                if (oldAlpha == 0) {
                    from = to;
                } else if (newAlpha == 0) {
                    to = from;
                }
            }
            shown |= (x3_StepShownBetween(from, to, x3_StepShown) & 0xff) << shift;
        }
    }
    return shown;
}

/*
 * Runs the fade callback, then draws the global fade colour over the frame when its alpha byte and the whole value
 * are nonzero: one untextured sprite over the whole picture, mixed as (Cs - Cd) * FIX + Cd with FIX the fade alpha
 * (0x80 is 1.0), the depth test always passing and the depth not written. The original drew the sprite on every frame,
 * with a factor of 0 when there is no fade, which leaves the picture as it is, followed by 80 writes of the blend
 * setting that change nothing.
 */
static void xglRenderGlobalFadeDraw(void) {
    const int color = xglRenderGlobalFadeShown();
    const unsigned int alpha = ((unsigned int)color >> 24) & 0xff;
    ZrFrame *frame;
    ZrState state;
    Zr2dVertex corners[2];

    /* The fade and its callback draw over the whole picture, interface included. */
    x3_frame_layer_begin(ZR_LAYER_POST);
    if (x3_gRenderStateBlock.globalFadeCallback != 0)
        x3_gRenderStateBlock.globalFadeCallback(0);
    frame = x3_frame_current();
    if (frame != 0 && alpha != 0 && color != 0) {
        zr_state_default(&state);
        state.anchor = ZR_ANCHOR_PICTURE;
        state.depth_test = ZR_DEPTH_ALWAYS;
        state.depth_write = 0;
        state.blend = ZR_BLEND_FIXED;
        state.fixed_alpha = alpha;
        zr_2d_set_state(frame, &state);
        xglRenderScreenSprite(corners, (u32)color & 0xFFFFFF, 0);
        zr_2d_sprite(frame, corners);
    }
    x3_frame_layer_end();
}

/*
 * The brightness of the screen adjust menu (fade_level, 0x80 for the normal brightness): the picture multiplied by
 * the factor of x3_xglRenderFadeAlpha / 128. In the scaled mode the original gave the factor to the colour of the
 * stretch sprites that copied the picture out to the display buffer, in the page swap mode it drew a pass of eight
 * strips with Cd * FIX at the end of the frame. Both give the same picture: one sprite over the whole picture with
 * Cd * FIX, colour only.
 */
static void xglRenderBrightnessDraw(void) {
    const int factor = x3_xglRenderFadeAlpha();
    ZrFrame *frame;
    ZrState state;
    Zr2dVertex corners[2];

    if (factor == RENDER_FADE_NEUTRAL)
        return;
    x3_frame_layer_begin(ZR_LAYER_POST);
    frame = x3_frame_current();
    if (frame != 0) {
        zr_state_default(&state);
        state.anchor = ZR_ANCHOR_PICTURE;
        state.depth_test = ZR_DEPTH_ALWAYS;
        state.depth_write = 0;
        state.blend = ZR_BLEND_DARKEN_FIXED;
        state.fixed_alpha = (uint8_t)factor;
        zr_2d_set_state(frame, &state);
        xglRenderScreenSprite(corners, 0x808080u, 0);
        zr_2d_sprite(frame, corners);
    }
    x3_frame_layer_end();
}

/*
 * The render step, in the original's order: the 3D effect records, the models, the glow callback of the screen
 * effects, the final packet callbacks, the models flagged dirty, the text, the global fade, the line blend and the
 * brightness, then the wait on the frame clock, the page roles, the display and clear settings and the hand-over of
 * the frame. The model library's per-frame state is reset last.
 *
 * Left out: the two markers that timed the drawing of the frame's packet with an interrupt (the profiler of
 * xgl_intc.c), the closing of the packet, the reset of the drawing paths and the sending of the environments to the
 * hardware.
 */
static void xglRenderMove(void) {
    /* A frame in which the game drew nothing new (x3_xglRenderRepeat): nothing is drawn and the picture before is
     * shown again. What the steps below count per logic frame waits for a frame that holds one. */
    if (x3_xglRenderRepeat) {
        x3_xglRenderRepeat = 0;
        xglRenderSyncWait();
        if (x3_StepDrawTick) {
            x3_xglRenderMoveCount++;
            x3_LoopCount++;
        }
        if (x3_xglRenderHeld == 0) {
            x3_xglRenderSwapBase();
        }
        xglRenderDispEnvMove();
        xglRenderClearEnvMove();
        x3_frame_repeat();
        return;
    }
    x3_sefDrawEffectRecords3D();
    x3_pxyFlush();
    if (!x3_StepDrawRun) {
        x3_gifStateUpdateGlowCallback();
    }
    xglRenderFinalPacket();
    x3_pxyStateConsumeDirty();
    /* PORT: the text of a logic frame is kept and drawn again in the draw runs after it. */
    if (x3_StepDrawRun) {
        if (!x3_xglRenderFontAgain)
            x3_frame_keep_replay(X3_KEEP_FONT);
        x3_xglFontUpdateState();
    } else {
        x3_frame_keep_begin();
        x3_xglFontUpdateState();
        x3_frame_keep_end(X3_KEEP_FONT);
    }
    xglRenderGlobalFadeDraw();
    /* In the scaled mode the brightness came with the stretch, after the picture was finished: the effects of the
     * next frame read the picture without it. In the page swap mode it was drawn into the picture. */
    if (x3_gRenderStateBlock.scaledDisplayMode != 0) {
        x3_pageKeepLast();
        x3_gsPageKeepLast();
        xglRenderBrightnessDraw();
    } else {
        xglRenderBrightnessDraw();
        x3_pageKeepLast();
        x3_gsPageKeepLast();
    }
    xglRenderSyncWait();
    if (x3_StepDrawTick) {
        x3_xglRenderMoveCount++;
        x3_LoopCount++;
    }
    if (x3_xglRenderHeld == 0) {
        x3_xglRenderSwapBase();
    }
    xglRenderScaledModeSwitch();
    xglRenderDispEnvMove();
    xglRenderClearEnvMove();
    x3_frame_flip();
    xglRenderPictureWidth();
    x3_xglRenderClearSkip = 0;
    x3_gRenderStateBlock.skipped_frame_count = (short)x3_gRenderStateBlock.vsync_tick_count / 2 - 1;
    if (x3_gRenderStateBlock.skipped_frame_count < 0) {
        x3_gRenderStateBlock.skipped_frame_count = 0;
    }
    x3_gRenderStateBlock.vsync_tick_count = 0;
    x3_pxyResetAndDisablePending();
}

/* Enters the scaled mode (called at boot): sets scaledDisplayMode and the requested scaled-mode flag, then initialises
 * the render state and starts the movie player. */
void x3_xglRenderScaledBegin(void) {
    x3_gRenderStateBlock.scaledDisplayMode = 1;
    sScaledModeRequested = 1;
    x3_xglRenderInit();
    x3_moviePlayerInit();
}

/* One frame step of the frame boundary: the render step, the sound settings and the pad read. The pads that the
 * game's logic reads change once per logic frame: they are read when the frame that comes holds the start of one. */
void x3_xglRenderFrame(void) {
    xglRenderMove();
    x3_soundApplySettings();
    if (x3_xglStepRoundTick()) {
        x3_xglPadRead();
        /* PORT: the battle pilot of unattended runs (pilot=1) writes its buttons over the pads just read. */
        x3_battle_pilot_pad();
    } else {
        x3_xglPadPollBetween();
    }
}

/* Marks an I/O transfer as started (xglRenderIoActive set). */
void x3_xglRenderIoBegin(void) {
    x3_xglRenderIoActive = 1;
}

/* Marks the I/O transfer as finished (xglRenderIoActive cleared). */
void x3_xglRenderIoEnd(void) {
    x3_xglRenderIoActive = 0;
}
