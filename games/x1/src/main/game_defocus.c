#include "common.h"
#include "shared.h"
#include "main/game_defocus.h"
#include "main/xgl_2.h"
#include "main/xgl_render.h"
#include "xgl_render.h"
#include "x1_field_screens.h"
#include "x1_frame.h"
#include "main/xgl_thread.h"

#include <math.h>
#include <stdlib.h>

#define NULL ((void *)0)

/*
 * The defocus effects. While any layer has a type, DefocusMain runs as a final-packet callback
 * of the render step, after the models and before the text, and draws every layer in order.
 *
 * The original drew most layers with one of three picture buffers as a texture (GetTex0):
 *   0  the buffer the frame is drawn into, read while it is drawn over,
 *   1  the buffer on screen, which holds the frame before,
 *   2  the flip buffer, a third buffer that the effects and the game copy pictures into.
 * The render services have one game target and capture slots. Source 0 becomes a capture of
 * the target made just before the draw that reads it, source 2 the capture slot that stands
 * for the flip buffer, and source 1 a capture of the picture as DefocusMain left it in the
 * frame before (see defocus_source).
 */

/* Positions in the drawing space (4 fraction bits) of the 512x448 screen: the left / top
 * edge biased half a pixel, and the right / bottom edge one width / height later. */
#define DEFOCUS_SCREEN_X_BIAS 28664
#define DEFOCUS_SCREEN_Y_BIAS 29175
#define DEFOCUS_SCREEN_WIDTH_FIXED 8192
#define DEFOCUS_SCREEN_HEIGHT_FIXED 7168
#define DEFOCUS_SCREEN_X_END (DEFOCUS_SCREEN_X_BIAS + DEFOCUS_SCREEN_WIDTH_FIXED)
#define DEFOCUS_SCREEN_Y_END (DEFOCUS_SCREEN_Y_BIAS + DEFOCUS_SCREEN_HEIGHT_FIXED)
#define DEFOCUS_LAYER_COUNT GAME_DEFOCUS_LAYER_COUNT
#define DEFOCUS_GROUP_LAYERS 4
#define DEFOCUS_GROUP_COUNT (DEFOCUS_LAYER_COUNT / DEFOCUS_GROUP_LAYERS)
#define DEFOCUS_SCREEN_WIDTH 512
#define DEFOCUS_SCREEN_HEIGHT 448
/* Vertex colours: neutral (0x80 per channel) with alpha 0x40 / 0x80. */
#define DEFOCUS_COLOR_HALF_ALPHA 0x40808080
#define DEFOCUS_COLOR_NEUTRAL 0x80808080
#define DEFOCUS_LAYER_PARAMETERS GAME_DEFOCUS_LAYER_PARAMETERS
/* The final-packet callback that DefocusMain occupies. */
#define DEFOCUS_CALLBACK_SLOT 4
/* The picture sources of GetTex0. */
#define DEFOCUS_SOURCE_TARGET 0
#define DEFOCUS_SOURCE_DISPLAY 1
#define DEFOCUS_SOURCE_FLIP 2
/* The scan line mode that interpolates the fields with a packet (xgl_render.c). */
#define DEFOCUS_SCANLINE_INTERP_PACKET 2
#define DEFOCUS_DISPLAY_ALPHA_FULL 255
/* The largest depth, which the original wrote as -1. */
#define DEFOCUS_DEPTH_NEAREST 0xFFFFFFFFu

static void DefocusMain(XglPacket *packet);
static void DefocusMainType09Final(DefocusLayer *layer);
static void DefocusMainType01(DefocusLayer *layer, ZrFrame *frame);
static void DefocusMainType06(DefocusLayer *layer, ZrFrame *frame);
static void DefocusMainType02(DefocusLayer *layer, ZrFrame *frame);
static void DefocusMainType07(DefocusLayer *layer, ZrFrame *frame);
static void DefocusMainType11(DefocusLayer *layer, ZrFrame *frame);
static void DefocusMainType09(DefocusLayer *layer, ZrFrame *frame);
static void DefocusMainType03(DefocusLayer *layer, ZrFrame *frame);
static void DefocusMainType05(DefocusLayer *layer, ZrFrame *frame);
static void DefocusMainType08(DefocusLayer *layer, ZrFrame *frame);
static void DefocusMainType10(DefocusLayer *layer, ZrFrame *frame);

/* Alpha levels of the ring strips of type 8. Odd levels are drawn black, even ones white. */
static u8 rate_9[37] = {17, 9, 1, 0, 0, 0,  0,  8,  16, 24, 32, 48, 48, 48, 32, 24, 16, 8, 0,
                        0,  0, 0, 1, 9, 17, 25, 33, 49, 49, 49, 33, 25, 17, 9,  1,  0,  0};

/* The draw of each layer type, by type - 1. Type 4 draws as type 1. */
static void (*const func_14[11])(DefocusLayer *layer, ZrFrame *frame) = {
    DefocusMainType01, DefocusMainType02, DefocusMainType03, DefocusMainType01, DefocusMainType05, DefocusMainType06,
    DefocusMainType07, DefocusMainType08, DefocusMainType09, DefocusMainType10, DefocusMainType11};

/* Layer table written by GameDefocusSet and GameDefocusQuickSet; every
 * entry starts zeroed. */
DefocusLayer x1_GameDefocusParam[DEFOCUS_LAYER_COUNT] = {0};

/* The frame count at the last capture of the picture for source 1, and whether a type 9 layer
 * asked for the flip buffer to receive the picture this frame. */
static uint32_t sLastCaptureFlip = 0xFFFFFFFFu;
static int sFlipWriteBack;
/* The flip buffer holds the picture of the frame before (a type 9 layer wrote it back at the
 * end of that frame, and no layer of this frame has copied a picture into it since). */
static int sFlipHoldsLast;
/*
 * The picture of the frame before, which source 1 reads, and the flip buffer while a type 9
 * layer writes the picture back into it. The original drew it over the new picture once per
 * logic frame, so that its trail of the frames before stayed one logic frame behind the picture
 * and went through one blend per logic frame. A frame shorter than a logic frame reads instead a
 * picture made of the pictures held at the starts of the last two logic frames (sHeld[1] the
 * last, sHeld[0] the one before), mixed by the part of the logic frame the frame reaches: the
 * picture of one logic frame earlier, so that the trail follows one logic frame behind at every
 * drawn frame, as smoothly as the picture, through one blend per logic frame. A trail drawn over
 * the frame just before on every drawn frame would go through several blends per logic frame,
 * whose rounding to whole levels of the picture leaves it darker and never quite gone. Each
 * drawn frame is captured into sNextSlot. A loop of whole logic frames reads the frame before,
 * as the original did.
 */
static int sHeld[2] = {X1_FRAME_CAPTURE_SCREEN_LAST_BEFORE, X1_FRAME_CAPTURE_SCREEN_LAST};
static int sNextSlot = X1_FRAME_CAPTURE_SCREEN_LAST_NEXT;
/* How many of sHeld hold pictures of this run of the effect, from the last one back. */
static int sHeldCount;
/* The frame count at which X1_FRAME_CAPTURE_SCREEN_BETWEEN was last made. */
static uint32_t sBetweenFlip = 0xFFFFFFFFu;

/* ---- Frames shorter than a logic frame ----
 *
 * DefocusMain runs on every drawn frame. What its layers count (fade steps, moves, phases,
 * lifetimes, random sparks) advances on the frames that hold the start of a logic frame
 * (x1_StepDrawTick), as the original's frames did, and the frames between draw the layer at
 * the moment they reach in the logic frame, without counting. The layers that draw the picture
 * of the frame before over the new one read the picture of one logic frame earlier
 * (defocus_last), with the original's alpha. A loop of whole logic frames draws every layer as
 * the original did. */

/* The part of the logic frame that the frame being drawn reaches: 1 in a loop of whole logic
 * frames. */
static float defocus_reached(void) {
    float reached = x1_StepPhase;

    if (!(reached > 0.0f && reached < 1.0f)) {
        return 1.0f;
    }
    return reached;
}


/* A private generator for the random sparks of the frames between two logic frames: the
 * game's generators are drawn from once per logic frame, as the original drew from them. */
static u32 sBetweenRandom = 0x2545F491u;

static u32 defocus_between_rand(void) {
    sBetweenRandom = sBetweenRandom * 1103515245u + 12345u;
    return (sBetweenRandom >> 16) & 0x7fff;
}

/* A number from 1.0 up to 2.0, as x1_xglFRand gives. */
static float defocus_between_frand(void) {
    return 1.0f + (float)defocus_between_rand() / 32768.0f;
}

/* Linear steps of a layer between two logic frames: the values of the last logic frame's
 * picture and of the one before, by layer. */
static int sStepBefore[DEFOCUS_LAYER_COUNT][5];
static int sStepAfter[DEFOCUS_LAYER_COUNT][5];

/* The value a part `reached` of the way from `before` to `after`, rounded down; `after` at the
 * end of the logic frame. */
static int defocus_between(int before, int after, float reached) {
    if (reached >= 1.0f) {
        return after;
    }
    return before + (int)floorf((float)(after - before) * reached);
}

/* ---- Drawing ---- */

/* The state every defocus draw starts from: the depth test "greater" and, as the original's
 * DefocusMain had masked the depth buffer for all its layers, no depth write. Textures clamp
 * at their edges. */
static void defocus_state(ZrState *state, int blend, int fixed_alpha) {
    zr_state_default(state);
    state->blend = blend;
    state->fixed_alpha = fixed_alpha;
    state->depth_test = ZR_DEPTH_GREATER;
    state->depth_write = 0;
    state->clamp_u = 1;
    state->clamp_v = 1;
    /* The layers copy pictures of the screen over it, placed half a pixel up and left of the
     * area they cover as the original's rasteriser took them: at a higher resolution they cover
     * the same areas, so that a copy keeps its place through the copies of the frames after. */
    state->area_scaled = 1;
}

/* The original's alpha test that never passes and then writes the color and alpha only. */
static void defocus_test_color_only(ZrState *state) {
    state->alpha_test = ZR_ATEST_NEVER;
    state->alpha_fail = ZR_AFAIL_COLOR_ONLY;
}

/* The original's alpha test "greater than 0", which keeps everything of a failing pixel. */
static void defocus_test_alpha_above_zero(ZrState *state) {
    state->alpha_test = ZR_ATEST_GREATER;
    state->alpha_ref = 0;
    state->alpha_fail = ZR_AFAIL_KEEP;
}

/* A capture slot as the texture. texture_alpha says whether the texels' alpha takes part
 * (the original's color component bit of the texture setting). */
static void defocus_texture(ZrState *state, int slot, int texture_alpha, int linear) {
    state->texture.kind = ZR_TEXTURE_CAPTURE;
    state->texture.slot = slot;
    state->texture_function = ZR_TFX_MODULATE;
    state->texture_alpha = texture_alpha;
    state->filter_linear = linear;
}

/* A vertex at (x, y) of the drawing space with a texture position (u, v) in sixteenths of a
 * texel of the 512 by 448 picture. */
static void defocus_vertex(Zr2dVertex *vertex, int x, int y, int u, int v, uint32_t z, uint32_t rgba) {
    x1_screen_vertex(vertex, x, y, z, rgba, (float)u / (float)(DEFOCUS_SCREEN_WIDTH * 16),
                     (float)v / (float)(DEFOCUS_SCREEN_HEIGHT * 16));
}

static void defocus_sprite(ZrFrame *frame, int x0, int y0, int u0, int v0, int x1, int y1, int u1, int v1, uint32_t z,
                           uint32_t rgba) {
    Zr2dVertex corners[2];

    defocus_vertex(&corners[0], x0, y0, u0, v0, z, rgba);
    defocus_vertex(&corners[1], x1, y1, u1, v1, z, rgba);
    zr_2d_sprite(frame, corners);
}

/*
 * The slot of the picture of the frame before (sHeld). On a frame between two logic frames that
 * reaches the part r of its logic frame, the picture held at the start of the logic frame before
 * and the one held at the start of this one, mixed by r, made once per frame: an exact copy of
 * the first and the second over it with the alpha r. When no picture of the effect is held yet
 * (its first frame), the picture as it is now stands in.
 */
static int defocus_last(ZrFrame *frame) {
    const float dt = x1_StepFrameDt;
    float reached;
    ZrState state;

    if (sHeldCount == 0) {
        zr_target_capture(frame, sHeld[1]);
        sHeldCount = 1;
    }
    reached = defocus_reached();
    if (!(dt > 0.0f && dt < 1.0f) || sHeldCount < 2 || reached >= 1.0f) {
        return sHeld[1];
    }
    if (sBetweenFlip != x1_frame_flips()) {
        zr_target_page_begin(frame, X1_FRAME_CAPTURE_SCREEN_BETWEEN);
        zr_fx_draw_capture(frame, sHeld[0], NULL, NULL, 0x80808080u);
        zr_state_default(&state);
        state.blend = ZR_BLEND_NORMAL;
        state.texture_alpha = 0;
        zr_fx_draw_capture(frame, sHeld[1], &state, NULL, 0x00808080u | (u32)lroundf(reached * 128.0f) << 24);
        zr_target_page_end(frame);
        sBetweenFlip = x1_frame_flips();
    }
    return X1_FRAME_CAPTURE_SCREEN_BETWEEN;
}

/*
 * The capture slot that stands for picture source `type` of GetTex0, or -1 for a type the
 * original had no buffer for (its texture setting was 0).
 *
 * Source 0: the picture as it is at this point of the frame, captured into the work slot.
 * Source 1: the picture DefocusMain left the frame before. The original read the buffer on
 * screen, which also held the text and the global fade of that frame. When no capture of the
 * frame before exists (the first frame of an effect), the picture as it is now stands in.
 * Source 2: the flip buffer.
 */
static int defocus_source(ZrFrame *frame, int type) {
    switch (type) {
    case DEFOCUS_SOURCE_TARGET: zr_target_capture(frame, X1_FRAME_CAPTURE_SCREEN_WORK); return X1_FRAME_CAPTURE_SCREEN_WORK;
    case DEFOCUS_SOURCE_DISPLAY: return defocus_last(frame);
    case DEFOCUS_SOURCE_FLIP:
        /* Between two logic frames, the frame before written back reads as source 1 does. */
        if (sFlipHoldsLast && x1_StepFrameDt > 0.0f && x1_StepFrameDt < 1.0f) {
            return defocus_last(frame);
        }
        return X1_FRAME_CAPTURE_FLIP;
    default: return -1;
    }
}

/* ---- The layer types ---- */

/*
 * The copy of a type 1 layer spread over the last pixel of the step it is moved or widened by, for
 * a picture of more pixels than the original's (zr_frame_soft_copies): copies pieces, each side of
 * piece k placed by zr_soft_copy_step. They all read the picture as it was before the layer. Each is mixed
 * in with its fixed alpha, as (Cs - Cd) * FIX + Cd, the same mix as the alpha of the colour gives
 * the one copy, and its vertices keep the layer's colour, so the target receives the colour's alpha
 * as it does from the one copy.
 */
static void defocus_soft_copy(DefocusLayer *layer, ZrFrame *frame, int copies, int right, int bottom, u32 color) {
    const int slot = defocus_source(frame, DEFOCUS_SOURCE_TARGET);
    const int alpha = (int)(color >> 24);
    int piece;

    if (slot < 0) {
        return;
    }
    for (piece = 1; piece <= copies; piece++) {
        ZrState state;

        defocus_state(&state, ZR_BLEND_FIXED, zr_soft_copy_alpha(alpha, copies, piece));
        defocus_texture(&state, slot, 0, 1);
        zr_2d_set_state(frame, &state);
        defocus_sprite(frame, DEFOCUS_SCREEN_X_BIAS + zr_soft_copy_step(layer->parameters[4] * 16, 16, copies, piece),
                       DEFOCUS_SCREEN_Y_BIAS + zr_soft_copy_step(layer->parameters[5] * 16, 16, copies, piece), 0, 0,
                       DEFOCUS_SCREEN_X_END + zr_soft_copy_step(right * 16, 16, copies, piece),
                       DEFOCUS_SCREEN_Y_END + zr_soft_copy_step(bottom * 16, 16, copies, piece),
                       DEFOCUS_SCREEN_WIDTH_FIXED, DEFOCUS_SCREEN_HEIGHT_FIXED, layer->parameters[2], color);
    }
}

/*
 * Draws picture source parameters[0] over the layer rect (parameters[4..7] widen the screen
 * rectangle), parameters[1] times, with the colour parameters[3] and at depth parameters[2].
 * Blended as (Cs - Cd) * As + Cd with the alpha of the colour, filtered linearly. Each pass
 * over source 0 reads the picture the pass before left.
 *
 * One pass over source 0 that moves or widens the rectangle, with an alpha of at most 1.0, is the
 * soft copy of the picture that the defocus presets build their blur from. At a picture of more
 * pixels it is spread over the last pixel of its step (defocus_soft_copy).
 */
static void DefocusMainType01(DefocusLayer *layer, ZrFrame *frame) {
    ZrState state;
    int right;
    int bottom;
    int slot;
    int copies;
    u32 repeat = 0;
    u32 color;

    if (frame == NULL || layer->parameters[1] == 0) {
        return;
    }
    right = layer->parameters[4] + layer->parameters[6];
    bottom = layer->parameters[5] + layer->parameters[7];
    color = (u32)layer->parameters[3];
    copies = x1_frame_soft_copies();
    if (copies > 1 && layer->parameters[0] == DEFOCUS_SOURCE_TARGET && layer->parameters[1] == 1 &&
        (color >> 24) != 0 && (color >> 24) <= 0x80 &&
        (layer->parameters[4] != 0 || layer->parameters[5] != 0 || right != 0 || bottom != 0)) {
        defocus_soft_copy(layer, frame, copies, right, bottom, color);
        return;
    }
    do {
        repeat++;
        slot = defocus_source(frame, layer->parameters[0]);
        if (slot < 0) {
            return;
        }
        defocus_state(&state, ZR_BLEND_NORMAL, 0x80);
        defocus_texture(&state, slot, 0, 1);
        zr_2d_set_state(frame, &state);
        defocus_sprite(frame, (layer->parameters[4] << 4) + DEFOCUS_SCREEN_X_BIAS,
                       (layer->parameters[5] << 4) + DEFOCUS_SCREEN_Y_BIAS, 0, 0, (right << 4) + DEFOCUS_SCREEN_X_END,
                       (bottom << 4) + DEFOCUS_SCREEN_Y_END, DEFOCUS_SCREEN_WIDTH_FIXED, DEFOCUS_SCREEN_HEIGHT_FIXED,
                       layer->parameters[2], color);
    } while (repeat < (u32)layer->parameters[1]);
}

/*
 * Copies the picture into the flip buffer. When parameters[1] is nonzero, the pixels of the
 * copy whose depth lies behind parameters[1] (the depth test "greater" passes there) become
 * black with alpha 0, so that the type 3 layers that follow, which skip alpha 0, spread only
 * the nearer parts.
 *
 * The original drew the draw buffer into the flip buffer with the top alpha bit forced on,
 * then drew the black sprite into the flip buffer against the depth buffer of the frame. The
 * render services draw only into the game target, so the same steps run there: the picture
 * is kept in the work slot, its alpha set to 0x80, the black sprite drawn, the result captured
 * into the flip slot, and the kept picture put back.
 */
static void DefocusMainType02(DefocusLayer *layer, ZrFrame *frame) {
    ZrState state;
    Zr2dVertex corners[2];
    uint32_t opaque = x1_screen_rgba(0, 0, 0, 0x80);
    uint32_t black = x1_screen_rgba(0, 0, 0, 0);
    int tint_depth = layer->parameters[1];

    if (frame == NULL) {
        return;
    }
    zr_target_capture(frame, X1_FRAME_CAPTURE_SCREEN_WORK);

    /* The alpha of the copy: 0x80 everywhere, as the forced top bit made it. */
    zr_state_default(&state);
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.depth_write = 0;
    state.color_mask = ZR_WRITE_A;
    state.area_scaled = 1;
    zr_2d_set_state(frame, &state);
    x1_screen_vertex(&corners[0], DEFOCUS_SCREEN_X_BIAS, DEFOCUS_SCREEN_Y_BIAS, 0, opaque, 0.0f, 0.0f);
    x1_screen_vertex(&corners[1], DEFOCUS_SCREEN_X_END, DEFOCUS_SCREEN_Y_END, 0, opaque, 0.0f, 0.0f);
    zr_2d_sprite(frame, corners);

    if (tint_depth != 0) {
        zr_state_default(&state);
        state.depth_test = ZR_DEPTH_GREATER;
        state.depth_write = 0;
        state.area_scaled = 1;
        zr_2d_set_state(frame, &state);
        x1_screen_vertex(&corners[0], DEFOCUS_SCREEN_X_BIAS, DEFOCUS_SCREEN_Y_BIAS, tint_depth, black, 0.0f, 0.0f);
        x1_screen_vertex(&corners[1], DEFOCUS_SCREEN_X_END, DEFOCUS_SCREEN_Y_END, tint_depth, black, 0.0f, 0.0f);
        zr_2d_sprite(frame, corners);
    }
    zr_target_capture(frame, X1_FRAME_CAPTURE_FLIP);
    sFlipHoldsLast = 0;

    /* The picture as it was, color and alpha. */
    zr_state_default(&state);
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.depth_write = 0;
    state.texture.kind = ZR_TEXTURE_CAPTURE;
    state.texture.slot = X1_FRAME_CAPTURE_SCREEN_WORK;
    state.texture_function = ZR_TFX_DECAL;
    state.texture_alpha = 1;
    state.clamp_u = 1;
    state.clamp_v = 1;
    state.area_scaled = 1;
    zr_2d_set_state(frame, &state);
    defocus_sprite(frame, DEFOCUS_SCREEN_X_BIAS, DEFOCUS_SCREEN_Y_BIAS, 0, 0, DEFOCUS_SCREEN_X_END,
                   DEFOCUS_SCREEN_Y_END, DEFOCUS_SCREEN_WIDTH_FIXED, DEFOCUS_SCREEN_HEIGHT_FIXED, 0,
                   DEFOCUS_COLOR_NEUTRAL);
}

/*
 * Draws the flip buffer over the rect parameters[2..5] (a screen rectangle moved and widened
 * by them), parameters[0] times, with the colour parameters[1] at the nearest depth. Blended
 * half and half ((Cs - Cd) * 0x40 + Cd), the texels' alpha taking part, and pixels with alpha
 * 0 are skipped.
 *
 * One pass that moves or widens the rectangle is a soft copy like type 1's, which the defocus
 * presets build their blur by depth from. At a picture of more pixels it is spread over the last
 * pixel of its step (zr_frame_soft_copies).
 */
static void DefocusMainType03(DefocusLayer *layer, ZrFrame *frame) {
    ZrState state;
    int right;
    int bottom;
    int copies;
    int piece;
    u32 repeat = 0;

    if (frame == NULL || layer->parameters[0] == 0) {
        return;
    }
    right = layer->parameters[2] + layer->parameters[4];
    bottom = layer->parameters[3] + layer->parameters[5];
    defocus_state(&state, ZR_BLEND_FIXED, 0x40);
    defocus_test_alpha_above_zero(&state);
    defocus_texture(&state, defocus_source(frame, DEFOCUS_SOURCE_FLIP), 1, 1);
    copies = x1_frame_soft_copies();
    if (copies > 1 && layer->parameters[0] == 1 &&
        (layer->parameters[2] != 0 || layer->parameters[3] != 0 || right != 0 || bottom != 0)) {
        for (piece = 1; piece <= copies; piece++) {
            state.fixed_alpha = (uint8_t)zr_soft_copy_alpha(0x40, copies, piece);
            zr_2d_set_state(frame, &state);
            defocus_sprite(frame,
                           DEFOCUS_SCREEN_X_BIAS + zr_soft_copy_step(layer->parameters[2] * 16, 16, copies, piece),
                           DEFOCUS_SCREEN_Y_BIAS + zr_soft_copy_step(layer->parameters[3] * 16, 16, copies, piece), 0, 0,
                           DEFOCUS_SCREEN_X_END + zr_soft_copy_step(right * 16, 16, copies, piece),
                           DEFOCUS_SCREEN_Y_END + zr_soft_copy_step(bottom * 16, 16, copies, piece),
                           DEFOCUS_SCREEN_WIDTH_FIXED, DEFOCUS_SCREEN_HEIGHT_FIXED, DEFOCUS_DEPTH_NEAREST,
                           (u32)layer->parameters[1]);
        }
        return;
    }
    zr_2d_set_state(frame, &state);
    do {
        repeat++;
        defocus_sprite(frame, (layer->parameters[2] << 4) + DEFOCUS_SCREEN_X_BIAS,
                       (layer->parameters[3] << 4) + DEFOCUS_SCREEN_Y_BIAS, 0, 0, (right << 4) + DEFOCUS_SCREEN_X_END,
                       (bottom << 4) + DEFOCUS_SCREEN_Y_END, DEFOCUS_SCREEN_WIDTH_FIXED, DEFOCUS_SCREEN_HEIGHT_FIXED,
                       DEFOCUS_DEPTH_NEAREST, (u32)layer->parameters[1]);
    } while (repeat < (u32)layer->parameters[0]);
}

/* The runs of one axis of the mosaic: positions whose texel, after the mask, is the same. */
static int defocus_mosaic_runs(int first, int count, int mask, int *starts, int *sources) {
    int runs = 0;
    int position;

    for (position = first; position < first + count; position++) {
        int source = position & mask;
        if (runs == 0 || sources[runs - 1] != source) {
            starts[runs] = position;
            sources[runs] = source;
            runs++;
        }
    }
    starts[runs] = first + count;
    return runs;
}

/*
 * The mosaic: the picture over the rect parameters[2..5] drawn back with each texel position
 * masked, x with parameters[6] ^ 0x3FF and y with parameters[7] ^ 0x3FF, so that blocks of
 * pixels repeat the texel at their corner. Colour parameters[1], depth parameters[0], nearest
 * sampling, blended by the colour's alpha and written without the alpha test.
 *
 * The original drew one sprite over source 0 with the texture's region-repeat mode doing the
 * masking. Here the pixels that share a texel are found per row and per column and each block
 * is drawn as a rectangle with that one texel.
 */
static void DefocusMainType05(DefocusLayer *layer, ZrFrame *frame) {
    static int column_starts[DEFOCUS_SCREEN_WIDTH + 1];
    static int column_sources[DEFOCUS_SCREEN_WIDTH + 1];
    static int row_starts[DEFOCUS_SCREEN_HEIGHT + 1];
    static int row_sources[DEFOCUS_SCREEN_HEIGHT + 1];
    ZrState state;
    ZrFxRect *rects;
    int x = layer->parameters[2];
    int y = layer->parameters[3];
    int width = layer->parameters[4];
    int height = layer->parameters[5];
    int columns;
    int rows;
    int column;
    int row;
    int count;
    int slot;

    if (frame == NULL) {
        return;
    }
    /* The rectangle inside the picture; texels outside it do not exist in the capture. */
    if (x < 0) {
        width += x;
        x = 0;
    }
    if (y < 0) {
        height += y;
        y = 0;
    }
    if (x + width > DEFOCUS_SCREEN_WIDTH) {
        width = DEFOCUS_SCREEN_WIDTH - x;
    }
    if (y + height > DEFOCUS_SCREEN_HEIGHT) {
        height = DEFOCUS_SCREEN_HEIGHT - y;
    }
    if (width <= 0 || height <= 0) {
        return;
    }
    columns = defocus_mosaic_runs(x, width, (layer->parameters[6] ^ 0x3FF) & 0x3FF, column_starts, column_sources);
    rows = defocus_mosaic_runs(y, height, (layer->parameters[7] ^ 0x3FF) & 0x3FF, row_starts, row_sources);
    rects = malloc((size_t)columns * (size_t)rows * sizeof(*rects));
    if (rects == NULL) {
        return;
    }
    count = 0;
    for (row = 0; row < rows; row++) {
        for (column = 0; column < columns; column++) {
            ZrFxRect *rect = &rects[count++];
            rect->x0 = (column_starts[column] << 4) + DEFOCUS_SCREEN_X_BIAS - X1_SCREEN_ORIGIN_X;
            rect->x1 = (column_starts[column + 1] << 4) + DEFOCUS_SCREEN_X_BIAS - X1_SCREEN_ORIGIN_X;
            rect->y0 = (row_starts[row] << 4) + DEFOCUS_SCREEN_Y_BIAS - X1_SCREEN_ORIGIN_Y;
            rect->y1 = (row_starts[row + 1] << 4) + DEFOCUS_SCREEN_Y_BIAS - X1_SCREEN_ORIGIN_Y;
            rect->u0 = rect->u1 = ((float)column_sources[column] + 0.5f) / (float)DEFOCUS_SCREEN_WIDTH;
            rect->v0 = rect->v1 = ((float)row_sources[row] + 0.5f) / (float)DEFOCUS_SCREEN_HEIGHT;
            rect->rgba = (u32)layer->parameters[1];
            rect->z = x1_screen_depth((u32)layer->parameters[0]);
        }
    }
    slot = defocus_source(frame, DEFOCUS_SOURCE_TARGET);
    defocus_state(&state, ZR_BLEND_NORMAL, 0x80);
    defocus_test_color_only(&state);
    defocus_texture(&state, slot, 0, 0);
    zr_fx_draw_capture_rects(frame, slot, &state, rects, count);
    free(rects);
}

/*
 * A flat rectangle over parameters[2..5] in the colour parameters[1] at depth parameters[0],
 * mixed as (Cs - Cd) * As: with white at full alpha the picture's negative.
 */
static void DefocusMainType06(DefocusLayer *layer, ZrFrame *frame) {
    ZrState state;
    Zr2dVertex corners[2];
    u32 left;
    u32 top;

    if (frame == NULL) {
        return;
    }
    left = ((u32)layer->parameters[2] << 4) + DEFOCUS_SCREEN_X_BIAS;
    top = ((u32)layer->parameters[3] << 4) + DEFOCUS_SCREEN_Y_BIAS;
    defocus_state(&state, ZR_BLEND_DIFFERENCE, 0x80);
    defocus_test_color_only(&state);
    zr_2d_set_state(frame, &state);
    x1_screen_vertex(&corners[0], (int)left, (int)top, (u32)layer->parameters[0], (u32)layer->parameters[1], 0.0f, 0.0f);
    x1_screen_vertex(&corners[1], (int)(left + ((u32)layer->parameters[4] << 4)),
                     (int)(top + ((u32)layer->parameters[5] << 4)), (u32)layer->parameters[0],
                     (u32)layer->parameters[1], 0.0f, 0.0f);
    zr_2d_sprite(frame, corners);
}

/*
 * A radial zoom of the flip buffer around (parameters[2], parameters[3]) with the radii
 * parameters[4] and parameters[5]: 32 sectors, each a strip from the rim to the centre in
 * eight steps. The texture radius shrinks by parameters[6] / 2048 of the radius per step
 * while the screen radius shrinks by an eighth, which pulls the picture toward the rim.
 * Colour parameters[1], depth parameters[0], blended by the colour's alpha.
 */
static void DefocusMainType07(DefocusLayer *layer, ZrFrame *frame) {
    Zr2dVertex strip[17];
    ZrState state;
    float angle;
    float next_angle;
    float sin_angle;
    float cos_angle;
    float sin_next;
    float cos_next;
    float uv_radius_x;
    float uv_radius_y;
    float screen_radius_x;
    float screen_radius_y;
    int ring;
    int step;
    int offset_u;
    int offset_v;
    int offset_x;
    int offset_y;
    u32 color = (u32)layer->parameters[1];
    u32 depth = (u32)layer->parameters[0];

    if (frame == NULL) {
        return;
    }
    defocus_state(&state, ZR_BLEND_NORMAL, 0x80);
    defocus_texture(&state, defocus_source(frame, DEFOCUS_SOURCE_FLIP), 0, 1);
    zr_2d_set_state(frame, &state);
    /* Each sector is eight pairs of vertices from the rim inward, then the centre. */
    for (ring = 0; ring < 32; ring++) {
        angle = x1_I2F(ring) * 0.03125f * 2.0f * 3.1415927f;
        next_angle = x1_I2F(ring + 1) * 0.03125f * 2.0f * 3.1415927f;
        sin_angle = x1_xglSin(angle);
        cos_angle = x1_xglCos(angle);
        sin_next = x1_xglSin(next_angle);
        cos_next = x1_xglCos(next_angle);
        for (step = 0; step < 8; step++) {
            screen_radius_x = x1_I2F(layer->parameters[4] * (8 - step)) * 0.125f;
            screen_radius_y = x1_I2F(layer->parameters[5] * (8 - step)) * 0.125f;
            uv_radius_x =
                x1_I2F(layer->parameters[4]) - x1_I2F(layer->parameters[4] * step * layer->parameters[6]) * 0.00048828125f;
            uv_radius_y =
                x1_I2F(layer->parameters[5]) - x1_I2F(layer->parameters[5] * step * layer->parameters[6]) * 0.00048828125f;
            offset_u = x1_F2I(cos_angle * uv_radius_x);
            offset_v = x1_F2I(sin_angle * uv_radius_y);
            offset_x = x1_F2I(cos_angle * screen_radius_x);
            offset_y = x1_F2I(sin_angle * screen_radius_y);
            defocus_vertex(&strip[step * 2], ((layer->parameters[2] + offset_x) << 4) + DEFOCUS_SCREEN_X_BIAS,
                           ((layer->parameters[3] + offset_y) << 4) + DEFOCUS_SCREEN_Y_BIAS,
                           (layer->parameters[2] + offset_u) << 4, (layer->parameters[3] + offset_v) << 4, depth, color);
            offset_u = x1_F2I(cos_next * uv_radius_x);
            offset_v = x1_F2I(sin_next * uv_radius_y);
            offset_x = x1_F2I(cos_next * screen_radius_x);
            offset_y = x1_F2I(sin_next * screen_radius_y);
            defocus_vertex(&strip[step * 2 + 1], ((layer->parameters[2] + offset_x) << 4) + DEFOCUS_SCREEN_X_BIAS,
                           ((layer->parameters[3] + offset_y) << 4) + DEFOCUS_SCREEN_Y_BIAS,
                           (layer->parameters[2] + offset_u) << 4, (layer->parameters[3] + offset_v) << 4, depth, color);
        }
        defocus_vertex(&strip[16], (layer->parameters[2] << 4) + DEFOCUS_SCREEN_X_BIAS,
                       (layer->parameters[3] << 4) + DEFOCUS_SCREEN_Y_BIAS, layer->parameters[2] << 4,
                       layer->parameters[3] << 4, depth, color);
        zr_2d_strip(frame, strip, 17);
    }
}

/* One vertex of type 8: a colour with alpha, at (x, y) of the drawing space. */
static void defocus_star_vertex(Zr2dVertex *vertex, int x, int y, int depth, int shade, int alpha) {
    x1_screen_vertex(vertex, x, y, (u32)depth, x1_screen_rgba(shade, shade, shade, alpha), 0.0f, 0.0f);
}

/*
 * Sparks and rings. parameters[2] sparks are drawn at random points, each a fan of four
 * triangles: white with alpha 0x40 in the middle, fading to alpha 0 at the tips of a cross
 * 4 pixels long along the angle parameters[3] (spread by parameters[4], in degrees) and 128
 * pixels across. parameters[5] rings keep a position and a lifetime in parameters[8..]; each
 * ring is 32 segments between radii 8, 28 and 48, black or white by the parity of their alpha
 * level. Depth parameters[0], blended by the vertex alpha, no alpha test.
 */
static void DefocusMainType08(DefocusLayer *layer, ZrFrame *frame) {
    static struct {
        int x;
        int y;
    } inner[33], middle[33], outer[33];
    Zr2dVertex fan[6];
    Zr2dVertex strip[6];
    ZrState state;
    float base_angle;
    float spread;
    float angle;
    float sine;
    float cosine;
    u32 index = 0;
    int x;
    int y;
    int spark_depth;
    int spark_x;
    int spark_y;
    int along_x;
    int along_y;
    int across_x;
    int across_y;
    int segment;
    int depth;
    int ring;
    u32 row;
    u32 spawn_x;
    u32 spawn_y;
    u32 lifetime;
    u32 *slot;
    u32 phase;
    /* The sparks and the rings' lifetimes and phases are drawn from the game's generators
     * once per logic frame. The frames between draw sparks of their own from a private
     * generator and keep the rings' lifetimes. */
    const int logic = x1_StepDrawTick;

    if (frame != NULL) {
        defocus_state(&state, ZR_BLEND_NORMAL, 0x80);
        defocus_test_color_only(&state);
        zr_2d_set_state(frame, &state);
    }
    base_angle = x1_I2F(layer->parameters[3]) / 180.0f * 3.1415927f;
    spread = x1_I2F(layer->parameters[4]) / 180.0f * 3.1415927f;
    spark_depth = layer->parameters[0];
    /* One spark per iteration, centred on a random point. */
    if (layer->parameters[2] != 0) {
        do {
            index++;
            if (logic) {
                spark_x = x1_xglSRand() & 0x1fff;
                spark_y = x1_xglSRand() & 0x1fff;
                angle = base_angle + (x1_xglFRand() - 1.5f) * spread;
            } else {
                spark_x = defocus_between_rand() & 0x1fff;
                spark_y = defocus_between_rand() & 0x1fff;
                angle = base_angle + (defocus_between_frand() - 1.5f) * spread;
            }
            spark_x += 28672;
            spark_y += 29184;
            along_x = x1_F2I(x1_xglCos(angle) * 4.0f * 16.0f);
            along_y = x1_F2I(x1_xglSin(angle) * 4.0f * 16.0f);
            across_x = x1_F2I(x1_xglSin(angle) * 128.0f * 16.0f);
            across_y = x1_F2I(-x1_xglCos(angle) * 128.0f * 16.0f);
            if (frame != NULL) {
                defocus_star_vertex(&fan[0], spark_x, spark_y, spark_depth, 255, 64);
                defocus_star_vertex(&fan[1], spark_x + along_x, spark_y + along_y, spark_depth, 255, 0);
                defocus_star_vertex(&fan[2], spark_x + across_x, spark_y + across_y, spark_depth, 255, 0);
                defocus_star_vertex(&fan[3], spark_x - along_x, spark_y - along_y, spark_depth, 255, 0);
                defocus_star_vertex(&fan[4], spark_x - across_x, spark_y - across_y, spark_depth, 255, 0);
                defocus_star_vertex(&fan[5], spark_x + along_x, spark_y + along_y, spark_depth, 255, 0);
                zr_2d_fan(frame, fan, 6);
            }
        } while (index < (u32)layer->parameters[2]);
    }
    /* Offsets of the inner, middle and outer ring (8, 28 and 48 pixels) at 33 angles. */
    for (ring = 0; ring <= 32; ring++) {
        sine = x1_xglSin(x1_I2F(ring) * 2.0f * 3.1415927f * (1.0f / 32.0f));
        cosine = x1_xglCos(x1_I2F(ring) * 2.0f * 3.1415927f * (1.0f / 32.0f));
        inner[ring].x = x1_F2I(cosine * 8.0f * 16.0f);
        inner[ring].y = x1_F2I(sine * 8.0f * 16.0f);
        middle[ring].x = x1_F2I(cosine * 28.0f * 16.0f);
        middle[ring].y = x1_F2I(sine * 28.0f * 16.0f);
        outer[ring].x = x1_F2I(cosine * 48.0f * 16.0f);
        outer[ring].y = x1_F2I(sine * 48.0f * 16.0f);
    }
    /* Each ring keeps a lifetime counter in its slot, respawned when it runs out, then draws
     * 32 segments of six vertices. */
    for (row = 0; row < (u32)layer->parameters[5]; row++) {
        slot = (u32 *)&layer->parameters[8 + row];
        if (logic) {
            if ((*slot >> 24) == 0) {
                spawn_x = x1_xglSRand();
                spawn_y = x1_xglSRand();
                lifetime = x1_xglSRand();
                *slot = ((((spawn_x & 0x1fff) + 28672) & 0xfff0) << 8) + (((spawn_y & 0x1fff) + 29184) >> 4) +
                        ((lifetime % (u32)layer->parameters[6] + 1) << 24);
            }
            *slot -= 0x1000000;
        }
        x = (*slot >> 8) & 0xfff0;
        y = (*slot << 4) & 0xfff0;
        depth = layer->parameters[0];
        phase = (logic ? x1_xglSRand() : defocus_between_rand()) & 3;
        if (frame == NULL) {
            continue;
        }
        for (segment = 0; segment < 32; segment++) {
            int level0 = rate_9[phase + segment];
            int level1 = rate_9[phase + segment + 1];
            int shade0 = (level0 & 1) ? 0 : 255;
            int shade1 = (level1 & 1) ? 0 : 255;

            defocus_star_vertex(&strip[0], x + inner[segment].x, y + inner[segment].y, depth, shade0, 0);
            defocus_star_vertex(&strip[1], x + inner[segment + 1].x, y + inner[segment + 1].y, depth, shade1, 0);
            defocus_star_vertex(&strip[2], x + middle[segment].x, y + middle[segment].y, depth, shade0, level0);
            defocus_star_vertex(&strip[3], x + middle[segment + 1].x, y + middle[segment + 1].y, depth, shade1, level1);
            defocus_star_vertex(&strip[4], x + outer[segment].x, y + outer[segment].y, depth, shade0, 0);
            defocus_star_vertex(&strip[5], x + outer[segment + 1].x, y + outer[segment + 1].y, depth, shade1, 0);
            zr_2d_strip(frame, strip, 6);
        }
    }
}

/*
 * Monochrome luminance display filter (used e.g. in ev1190 / SCE01019, SCE02045, SCE02050).
 * On PS2 hardware this programmed GS EXTBUF with EMODC=1 (BT.601 luminance Y) into flip_base
 * and displayed RC1 (DISPFB1 = flip_base, PMODE.EN1 = 1, ALP = 255). The port reproduces this
 * at the end of DefocusMainPass by running a ZR_LAYER_POST BT.601 luminance pass over the
 * rendered frame and capturing the result into X1_FRAME_CAPTURE_FLIP (sFlipWriteBack).
 */
static void DefocusMainType09(DefocusLayer *layer, ZrFrame *frame) {
    (void)frame;
    if (layer->state == 0) {
        layer->parameters[0] = x1_ScanLineInterpolate;
        layer->parameters[1] = x1_DispEnv.pmode.en1;
        if (layer->parameters[2] == 0) {
            x1_ScanLineInterpolate = DEFOCUS_SCANLINE_INTERP_PACKET;
        }
        layer->state = 1;
    } else {
        x1_ScanLineInterpolate = DEFOCUS_SCANLINE_INTERP_PACKET;
        x1_DispEnv.dispfb2.field.fbp = x1_sRender.flip_base;
        x1_DispEnv.pmode.en1 = 1;
        x1_DispEnv.pmode.alp = DEFOCUS_DISPLAY_ALPHA_FULL;
        x1_DispEnv.display2.field.dy = x1_DispEnv.display1.field.dy;
    }
    sFlipWriteBack = 1;
}

/* Restores the scan line interpolation and display switch saved by DefocusMainType09. */
static void DefocusMainType09Final(DefocusLayer *layer) {
    x1_ScanLineInterpolate = layer->parameters[0];
    x1_DispEnv.pmode.en1 = (u32)layer->parameters[1] & 1;
}

/*
 * The copy of a type 10 layer at the part `reached` of a logic frame: colour and rectangle
 * (the colour word, then parameters[6..9]) on their way from `before` to `after`.
 */
static void DefocusMainType10Draw(ZrFrame *frame, const int *before, const int *after, float reached) {
    ZrState state;
    u32 color = 0;
    int shift;
    int left;
    int top;
    int width;
    int height;

    if (frame == NULL) {
        return;
    }
    for (shift = 0; shift < 32; shift += 8) {
        int from = (int)(((u32)before[0] >> shift) & 0xFF);
        int to = (int)(((u32)after[0] >> shift) & 0xFF);

        color |= (u32)defocus_between(from, to, reached) << shift;
    }
    left = defocus_between(before[1] << 4, after[1] << 4, reached);
    top = defocus_between(before[2] << 4, after[2] << 4, reached);
    width = defocus_between(before[3] << 4, after[3] << 4, reached);
    height = defocus_between(before[4] << 4, after[4] << 4, reached);
    defocus_state(&state, ZR_BLEND_NORMAL, 0x80);
    defocus_test_alpha_above_zero(&state);
    defocus_texture(&state, defocus_source(frame, DEFOCUS_SOURCE_FLIP), 0, 1);
    zr_2d_set_state(frame, &state);
    defocus_sprite(frame, left + DEFOCUS_SCREEN_X_BIAS, top + DEFOCUS_SCREEN_Y_BIAS, 0, 0,
                   left + width + DEFOCUS_SCREEN_X_END, top + height + DEFOCUS_SCREEN_Y_END,
                   DEFOCUS_SCREEN_WIDTH_FIXED, DEFOCUS_SCREEN_HEIGHT_FIXED, DEFOCUS_DEPTH_NEAREST, color);
}

/*
 * Fades a copy of the picture out. State 0 copies the picture into the flip buffer. Every
 * frame then takes the per-channel decrement parameters[0] from the colour kept in
 * parameters[5] and draws the flip buffer with that colour over a rectangle that moves by
 * parameters[1..4] per frame, blended by the colour's alpha. At alpha 0 the layer ends.
 */
static void DefocusMainType10(DefocusLayer *layer, ZrFrame *frame) {
    ZrState state;
    u8 red;
    u8 green;
    u8 blue;
    u8 alpha;
    u8 red_decrement;
    u8 green_decrement;
    u8 blue_decrement;
    u8 alpha_decrement;
    int right;
    u32 color;
    int started = 0;
    int number = (int)(layer - x1_GameDefocusParam);
    int *before = sStepBefore[number];
    int *after = sStepAfter[number];

    switch (layer->state) {
    /* State 0: copy the picture and start the fade. */
    case 0:
        if (frame != NULL) {
            zr_target_capture(frame, X1_FRAME_CAPTURE_FLIP);
        }
        sFlipHoldsLast = 0;
        layer->parameters[5] = DEFOCUS_COLOR_NEUTRAL;
        layer->state = 1;
        layer->parameters[6] = 0;
        layer->parameters[7] = 0;
        layer->parameters[8] = 0;
        layer->parameters[9] = 0;
        started = 1;
        /* The copy is followed by the first fade step. */
    case 1:
        /* A frame between two logic frames draws the copy on its way from the last logic
         * frame's picture to the one before it, at the moment it reaches. */
        if (!x1_StepDrawTick && !started) {
            DefocusMainType10Draw(frame, before, after, defocus_reached());
            break;
        }
        before[0] = layer->parameters[5];
        before[1] = layer->parameters[6];
        before[2] = layer->parameters[7];
        before[3] = layer->parameters[8];
        before[4] = layer->parameters[9];
        red_decrement = (u32)layer->parameters[0] & 0xFF;
        green_decrement = ((u32)layer->parameters[0] >> 8) & 0xFF;
        blue_decrement = ((u32)layer->parameters[0] >> 16) & 0xFF;
        alpha_decrement = ((u32)layer->parameters[0] >> 24) & 0xFF;
        red = (u32)layer->parameters[5] & 0xFF;
        green = ((u32)layer->parameters[5] >> 8) & 0xFF;
        blue = ((u32)layer->parameters[5] >> 16) & 0xFF;
        alpha = ((u32)layer->parameters[5] >> 24) & 0xFF;
        red = red >= red_decrement ? red - red_decrement : 0;
        green = green >= green_decrement ? green - green_decrement : 0;
        blue = blue >= blue_decrement ? blue - blue_decrement : 0;
        alpha = alpha >= alpha_decrement ? alpha - alpha_decrement : 0;
        if (alpha == 0) {
            x1_GameDefocusSet(layer->index, 0, NULL);
            return;
        }
        color = x1_screen_rgba(red, green, blue, alpha);
        layer->parameters[5] = (int)color;
        layer->parameters[6] += layer->parameters[1];
        layer->parameters[7] += layer->parameters[2];
        layer->parameters[8] += layer->parameters[3];
        layer->parameters[9] += layer->parameters[4];
        after[0] = layer->parameters[5];
        after[1] = layer->parameters[6];
        after[2] = layer->parameters[7];
        after[3] = layer->parameters[8];
        after[4] = layer->parameters[9];
        if (frame == NULL) {
            break;
        }
        if (defocus_reached() < 1.0f) {
            DefocusMainType10Draw(frame, before, after, defocus_reached());
            break;
        }
        right = layer->parameters[6] + layer->parameters[8];
        defocus_state(&state, ZR_BLEND_NORMAL, 0x80);
        defocus_test_alpha_above_zero(&state);
        defocus_texture(&state, defocus_source(frame, DEFOCUS_SOURCE_FLIP), 0, 1);
        zr_2d_set_state(frame, &state);
        defocus_sprite(frame, (layer->parameters[6] << 4) + DEFOCUS_SCREEN_X_BIAS,
                       (layer->parameters[7] << 4) + DEFOCUS_SCREEN_Y_BIAS, 0, 0, (right << 4) + DEFOCUS_SCREEN_X_END,
                       ((layer->parameters[7] + layer->parameters[9]) << 4) + DEFOCUS_SCREEN_Y_END,
                       DEFOCUS_SCREEN_WIDTH_FIXED, DEFOCUS_SCREEN_HEIGHT_FIXED, DEFOCUS_DEPTH_NEAREST, color);
        break;
    }
}

/*
 * A wave over the flip buffer: the picture as 14 rows of 16 cells of 32 pixels, each cell
 * sampling a rectangle whose corners are moved by two sine waves. The phases kept in
 * parameters[8] and parameters[9] advance by parameters[4] and parameters[7] each frame, the
 * amplitudes are parameters[2] (along x) and parameters[5] (along y), the steps between
 * samples parameters[3] and parameters[6]. Colour parameters[1], depth parameters[0].
 */
static void DefocusMainType11(DefocusLayer *layer, ZrFrame *frame) {
    int wave_x_table[17];
    int wave_y_table[17];
    ZrState state;
    float phase_x;
    float phase_y;
    int index;
    int row;
    int column;
    int x;
    int y;
    u32 color = (u32)layer->parameters[1];
    float reached = defocus_reached();

    /* The phases advance once per logic frame. A picture drawn before the end of the logic
     * frame shows them that much earlier, in the same units (4096 to a turn). */
    if (x1_StepDrawTick) {
        layer->parameters[8] += layer->parameters[4];
        layer->parameters[9] += layer->parameters[7];
    }
    if (reached >= 1.0f) {
        phase_x = x1_I2F(layer->parameters[8] & 0xfff) * 0.0015339808f;
        phase_y = x1_I2F(layer->parameters[9] & 0xfff) * 0.0015339808f;
    } else {
        float earlier = 1.0f - reached;
        float turn_x = (float)(layer->parameters[8] & 0xfff) - (float)layer->parameters[4] * earlier;
        float turn_y = (float)(layer->parameters[9] & 0xfff) - (float)layer->parameters[7] * earlier;

        phase_x = (turn_x - 4096.0f * floorf(turn_x / 4096.0f)) * 0.0015339808f;
        phase_y = (turn_y - 4096.0f * floorf(turn_y / 4096.0f)) * 0.0015339808f;
    }
    /* Sample 17 points of each sine wave, stepping the phases by parameters[3] and [6]. */
    for (index = 0; index <= 16; index++) {
        wave_x_table[index] = x1_F2I(x1_xglSin(phase_x) * x1_I2F(layer->parameters[2]));
        phase_x += x1_I2F(layer->parameters[3]) * (1.0f / 4096.0f);
        wave_y_table[index] = x1_F2I(x1_xglSin(phase_y) * x1_I2F(layer->parameters[5]));
        phase_y += x1_I2F(layer->parameters[6]) * (1.0f / 4096.0f);
    }
    if (frame == NULL) {
        return;
    }
    defocus_state(&state, ZR_BLEND_NORMAL, 0x80);
    defocus_texture(&state, defocus_source(frame, DEFOCUS_SOURCE_FLIP), 0, 1);
    zr_2d_set_state(frame, &state);
    /* 14 rows of 16 cells, each corner taken from the wave tables. */
    for (row = 0; row < 14; row++) {
        y = row * 512;
        for (column = 0; column < 16; column++) {
            x = column * 512;
            defocus_sprite(frame, x + DEFOCUS_SCREEN_X_BIAS, y + DEFOCUS_SCREEN_Y_BIAS, x + wave_x_table[column],
                           y + wave_y_table[row], x + DEFOCUS_SCREEN_X_BIAS + 512, y + DEFOCUS_SCREEN_Y_BIAS + 512,
                           x + 512 + wave_x_table[column + 1], y + 512 + wave_y_table[row + 1],
                           (u32)layer->parameters[0], color);
        }
    }
}

/*
 * The final-packet callback: draws every layer that has a type, in order. Afterwards the
 * picture is kept for source 1 of the next frame and, while a type 9 layer runs, copied into
 * the flip buffer.
 */
static void DefocusMainPass(XglPacket *packet) {
    DefocusLayer *layer = x1_GameDefocusParam;
    ZrFrame *frame = x1_screen_frame();
    int remaining;
    int type;

    (void)packet;
    /* The picture of the last logic frame: the frame before, captured when it ended, becomes
     * source 1 on the frame that starts a logic frame. A pause of the effect drops it. */
    if (sLastCaptureFlip + 1 != x1_frame_flips()) {
        sHeldCount = 0;
    } else if (x1_StepDrawTick) {
        int slot = sHeld[0];

        sHeld[0] = sHeld[1];
        sHeld[1] = sNextSlot;
        sNextSlot = slot;
        sHeldCount = sHeldCount < 2 ? sHeldCount + 1 : 2;
    }
    /* The flip buffer holds the frame before when that frame wrote it back at its end. */
    sFlipHoldsLast = sFlipWriteBack && sLastCaptureFlip + 1 == x1_frame_flips();
    sFlipWriteBack = 0;
    remaining = DEFOCUS_LAYER_COUNT - 1;
    do {
        type = layer->type;
        switch (type) {
        case 0: break;
        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
        case 6:
        case 7:
        case 8:
        case 9:
        case 10:
        case 11:
            /* A copy of the picture drawn back over a rectangle that the layer moves or widens
             * keeps those distances in a wider picture. The other layers have no size of their
             * own across the screen and are scaled to its width. */
            x1_frame_anchor_apply(type <= 4 || type == 10 ? ZR_ANCHOR_COVER : ZR_ANCHOR_FILL);
            func_14[type - 1](layer, frame);
            break;
        }
        remaining--;
        layer++;
    } while (remaining >= 0);
    if (frame != NULL) {
        if (sFlipWriteBack) {
            ZrState mono;

            zr_state_default(&mono);
            mono.depth_test = ZR_DEPTH_ALWAYS;
            mono.depth_write = 0;
            mono.color_mask = ZR_WRITE_RGB;
            mono.mask_write = ZR_MASK_KEEP;
            mono.texture_function = ZR_TFX_DECAL;
            mono.texture_alpha = 0;
            mono.luma_weights[0] = 0x26;
            mono.luma_weights[1] = 0x4B;
            mono.luma_weights[2] = 0x0F;
            zr_frame_layer_begin(frame, ZR_LAYER_POST);
            zr_target_capture(frame, X1_FRAME_CAPTURE_SCREEN_WORK);
            zr_fx_draw_capture(frame, X1_FRAME_CAPTURE_SCREEN_WORK, &mono, NULL, DEFOCUS_COLOR_NEUTRAL);
            zr_frame_layer_end(frame);
        }
        zr_target_capture(frame, sNextSlot);
        sLastCaptureFlip = x1_frame_flips();
        if (sFlipWriteBack) {
            zr_target_capture(frame, X1_FRAME_CAPTURE_FLIP);
        }
    }
}

/* The pass covers the screen: each layer is drawn over the whole width of a picture wider than
 * the original's. */
static void DefocusMain(XglPacket *packet) {
    DefocusMainPass(packet);
    x1_frame_anchor_apply(x1_frame_anchor());
}

/* Points the render callback at DefocusMain while any layer has a type, and
 * clears it otherwise. */
void x1_GameDefocusCheck(void) {
    int layer_index;
    int active;

    active = 0;
    layer_index = 0;
    while (layer_index < DEFOCUS_LAYER_COUNT) {
        if (x1_GameDefocusParam[layer_index].type != 0) {
            active = 1;
            break;
        }
        layer_index++;
    }
    if (active == 0) {
        x1_sRender.final_packet_callback[DEFOCUS_CALLBACK_SLOT] = NULL;
        return;
    }
    x1_sRender.final_packet_callback[DEFOCUS_CALLBACK_SLOT] = DefocusMain;
}

/* Ends one layer: type 9 runs DefocusMainType09Final first, then the index
 * and state are reset and the type is cleared. */
static void GameDefocusFinalize(int index) {
    DefocusLayer *layer;

    layer = &x1_GameDefocusParam[index];
    if (layer->type == 9) {
        DefocusMainType09Final(layer);
    }
    layer->index = index;
    layer->state = 0;
    layer->type = 0;
}

/* Installs a layer of the given type at index with 16 settings words (zeros
 * when settings is NULL). A negative index finalizes every layer; an index of
 * 16 or more is rejected. */
void x1_GameDefocusSet(int index, int type, const int *settings) {
    int clear_index;
    int parameter_index;
    DefocusLayer *layer;

    if (index >= 16) {
        /* Text: Invalid argument to GameDefocusSet() (%d). */
        printf("GameDefocusSet()\xA4\xCE\xB0\xFA\xBF\xF4\xA4\xAC\xB0\xDB\xBE\xEF\xA4\xC7\xA4\xB9(%d)\xA1\xA3\n", index);
        return;
    }
    if (index < 0) {
        for (clear_index = 0; clear_index < DEFOCUS_LAYER_PARAMETERS; clear_index++) {
            GameDefocusFinalize(clear_index);
        }
    } else {
        layer = &x1_GameDefocusParam[index];
        GameDefocusFinalize(index);
        layer->type = type;
        if (type > 0) {
            for (parameter_index = 0; parameter_index < DEFOCUS_LAYER_PARAMETERS; parameter_index++) {
                if (settings == NULL) {
                    layer->parameters[parameter_index] = 0;
                } else {
                    layer->parameters[parameter_index] = settings[parameter_index];
                }
            }
        }
    }
    x1_GameDefocusCheck();
}

void x1_GameDefocusParamSet(int layer, int field, int value) {
    DefocusLayer *next;

    if (layer < 0 || layer >= DEFOCUS_LAYER_COUNT || field < 0 || field > DEFOCUS_LAYER_PARAMETERS) {
        return;
    }
    if (field < DEFOCUS_LAYER_PARAMETERS) {
        x1_GameDefocusParam[layer].parameters[field] = value;
        return;
    }
    if (layer + 1 >= DEFOCUS_LAYER_COUNT) {
        return;
    }
    next = &x1_GameDefocusParam[layer + 1];
    next->type = (u32)value & 0xFF;
    next->state = ((u32)value >> 8) & 0xFF;
    next->index = ((u32)value >> 16) & 0xFF;
    next->unmodeled_03 = ((u32)value >> 24) & 0xFF;
}

/* Replaces the four layers of one group with a preset (preset 0 only clears
 * them). color and intensity are written into the preset parameters. */
void x1_GameDefocusQuickSet(int group_index, int preset, int color, int intensity) {
    DefocusLayer *layers;
    u32 first_index;

    if (group_index >= DEFOCUS_GROUP_COUNT) {
        /* Text: Invalid argument to GameDefocusQuickSet() (%d). */
        printf("GameDefocusQuickSet()\xA4\xCE\xB0\xFA\xBF\xF4\xA4\xAC\xB0\xDB\xBE\xEF\xA4\xC7\xA4\xB9(%d)\xA1\xA3\n",
               group_index);
        return;
    }
    layers = &x1_GameDefocusParam[group_index * DEFOCUS_GROUP_LAYERS];

    first_index = (u32)group_index * DEFOCUS_GROUP_LAYERS;
    GameDefocusFinalize(first_index);
    GameDefocusFinalize(first_index + 1);
    GameDefocusFinalize(first_index + 2);
    GameDefocusFinalize(first_index + 3);

    /* Presets 1 and 2 fill several layers; the others fill only layers[0]. */
    switch (preset) {
    case 0: break;
    case 1:
        layers[0].type = 1;
        layers[0].parameters[0] = 0;
        layers[0].parameters[1] = 1;
        layers[0].parameters[2] = color;
        layers[0].parameters[3] = DEFOCUS_COLOR_HALF_ALPHA;
        layers[0].parameters[4] = intensity;
        layers[0].parameters[5] = 0;
        layers[0].parameters[6] = 0;
        layers[0].parameters[7] = 0;
        layers[1].type = 1;
        layers[1].parameters[0] = 0;
        layers[1].parameters[1] = 1;
        layers[1].parameters[2] = color;
        layers[1].parameters[3] = DEFOCUS_COLOR_HALF_ALPHA;
        layers[1].parameters[4] = 0;
        layers[1].parameters[5] = intensity;
        layers[1].parameters[6] = 0;
        layers[1].parameters[7] = 0;
        break;
    case 2:
        layers[0].type = 2;
        layers[0].parameters[0] = 0;
        layers[0].parameters[1] = color;
        layers[1].type = 3;
        layers[1].parameters[0] = 1;
        layers[1].parameters[1] = DEFOCUS_COLOR_HALF_ALPHA;
        layers[1].parameters[2] = intensity;
        layers[1].parameters[3] = 0;
        layers[1].parameters[4] = 0;
        layers[1].parameters[5] = 0;
        layers[2].type = 3;
        layers[2].parameters[0] = 1;
        layers[2].parameters[1] = DEFOCUS_COLOR_HALF_ALPHA;
        layers[2].parameters[2] = 0;
        layers[2].parameters[3] = intensity;
        layers[2].parameters[4] = 0;
        layers[2].parameters[5] = 0;
        layers[3].type = 3;
        layers[3].parameters[0] = 1;
        layers[3].parameters[1] = DEFOCUS_COLOR_HALF_ALPHA;
        layers[3].parameters[2] = intensity;
        layers[3].parameters[3] = intensity;
        layers[3].parameters[4] = 0;
        layers[3].parameters[5] = 0;
        break;
    case 4:
        layers[0].type = 1;
        layers[0].parameters[0] = 1;
        layers[0].parameters[1] = 1;
        layers[0].parameters[2] = color;
        layers[0].parameters[3] = 0x00808080u + ((u32)intensity << 24);
        layers[0].parameters[4] = 0;
        layers[0].parameters[5] = 0;
        layers[0].parameters[6] = 0;
        layers[0].parameters[7] = 0;
        break;
    case 5:
        layers[0].type = 5;
        layers[0].parameters[0] = color;
        layers[0].parameters[1] = DEFOCUS_COLOR_NEUTRAL;
        layers[0].parameters[4] = DEFOCUS_SCREEN_WIDTH;
        layers[0].parameters[5] = DEFOCUS_SCREEN_HEIGHT;
        layers[0].parameters[2] = 0;
        layers[0].parameters[3] = 0;
        layers[0].parameters[6] = intensity;
        layers[0].parameters[7] = intensity;
        break;
    case 6:
        layers[0].type = 6;
        layers[0].parameters[0] = color;
        layers[0].parameters[1] = 0x80ffffff;
        layers[0].parameters[2] = 0;
        layers[0].parameters[3] = 0;
        layers[0].parameters[4] = DEFOCUS_SCREEN_WIDTH;
        layers[0].parameters[5] = DEFOCUS_SCREEN_HEIGHT;
        break;
    case 9: layers[0].type = 9; break;
    case 10:
        layers[0].type = 10;
        layers[0].parameters[0] = (u32)intensity << 24;
        layers[0].parameters[1] = 0;
        layers[0].parameters[2] = 0;
        layers[0].parameters[3] = 0;
        layers[0].parameters[4] = 0;
        break;
    }
    x1_GameDefocusCheck();
}
