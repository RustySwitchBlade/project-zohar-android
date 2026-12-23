#include "common.h"
#include "shared.h"
#include "main/xgl_2.h"
#include "main/xgl_task.h"
#include "main/game_defocus.h"
#include "main/xgl_render.h"
#include "main/gr_screen.h"
#include "main/gs_queue.h"
#include "x2_draw.h"
#include "x2_frame.h"
#include "main/xgl_thread.h"
#include "x2_freecam.h"
#include "x2_step_audit.h"
#include "zohar/zdbg_freecam.h"
#include <math.h>
#include <string.h>

typedef struct XglPacket XglPacket;

#define NULL ((void *)0)
/* XY coordinates are 12.4 fixed point in the original's drawing space, whose 512x448 screen starts at
 * (0x700, 0x720): the left / top edge biased by half a pixel, and the right / bottom edge one width / height
 * later. */
#define DEFOCUS_SCREEN_X_BIAS 28664
#define DEFOCUS_SCREEN_Y_BIAS 29175
#define DEFOCUS_SCREEN_WIDTH_FIXED 8192
#define DEFOCUS_SCREEN_HEIGHT_FIXED 7168
#define DEFOCUS_SCREEN_X_END (DEFOCUS_SCREEN_X_BIAS + DEFOCUS_SCREEN_WIDTH_FIXED)
#define DEFOCUS_SCREEN_Y_END (DEFOCUS_SCREEN_Y_BIAS + DEFOCUS_SCREEN_HEIGHT_FIXED)
#define DEFOCUS_LAYER_COUNT 16
#define DEFOCUS_COLOR_NEUTRAL 0x80808080
/* DEFOCUS_COLOR_NEUTRAL's RGB with alpha 0x40 (half). */
#define DEFOCUS_COLOR_HALF_ALPHA 0x40808080
#define DEFOCUS_LAYER_PARAMETERS 16
/* The vertex flag that keeps a strip vertex from drawing (the ADC bit of XYZ2). */
#define DEFOCUS_VERTEX_NO_KICK 0x8000

/* Partial view of one GameDefocusParam entry: 16 entries.
 * The first three bytes are used by the recovered state handlers and the
 * following sixteen words hold the settings copied by GameDefocusSet. */
typedef struct {
    u8 type;
    u8 state;
    u8 index;
    u8 unmodeled_03;
    int parameters[DEFOCUS_LAYER_PARAMETERS];
} DefocusLayer;

/* The displacement of the wave grid of type 11, per column and per row. */
typedef struct {
    int x[17];
    int y[17];
} DefocusWaveTable;

typedef struct {
    int x;
    int y;
} DefocusRingPoint;

/* The three circles of a star of type 08 (12.4 offsets from its centre). */
typedef struct {
    DefocusRingPoint inner[33];
    DefocusRingPoint middle[33];
    DefocusRingPoint outer[33];
} DefocusRingTable;

/* One vertex of a star ring strip of type 08. */
typedef struct {
    int red;
    int green;
    int blue;
    int alpha;
    int x;
    int y;
    int z;
    int adc;
} DefocusStarVertex;

extern DefocusLayer x2_GameDefocusParam[DEFOCUS_LAYER_COUNT];
void x2_DefocusMain(XglPacket *packet);
static void DefocusMainType09Final(DefocusLayer *layer);
void x2_DefocusMainType01(DefocusLayer *layer, XglPacket *packet);
void x2_DefocusMainType06(DefocusLayer *layer, XglPacket *packet);
void x2_DefocusMainType02(DefocusLayer *layer, XglPacket *packet);
void x2_DefocusMainType07(DefocusLayer *layer, XglPacket *packet);
void x2_DefocusMainType11(DefocusLayer *layer, XglPacket *packet);
void x2_DefocusMainType09(DefocusLayer *layer, XglPacket *packet);
void x2_DefocusMainType03(DefocusLayer *layer, XglPacket *packet);
void x2_DefocusMainType05(DefocusLayer *layer, XglPacket *packet);
void x2_DefocusMainType08(DefocusLayer *layer, XglPacket *packet);
void x2_DefocusMainType10(DefocusLayer *layer, XglPacket *packet);
extern u8 x2_rate_9[48];

/*
 * The drawing of the screen effects. The original added its draws to the frame packet (the final packet pass of the
 * renderer, callback slot 6). Common to all: positions are in sixteenths of a pixel of the drawing space described at
 * DEFOCUS_SCREEN_X_BIAS, z is the 24-bit depth (larger is nearer), texture coordinates are in sixteenths of a texel,
 * and a page is one of the picture's pages of 512 x 448: the page the frame is drawn into (the render state's display
 * page), the other picture buffer (the frame before) and the work page. A page read as a texture is a capture
 * (gs_queue.c's x2_gsPage functions), modulated by the vertex colour (0x80 is 1); tcc 1 takes the texel alpha, 0 the
 * vertex alpha. Every draw leaves depth unwritten, as the original masked depth writes for the whole pass, and covers
 * the whole of a wider picture, as the captures do: a layer that draws a copy of the picture back over a rectangle it
 * moves or widens (types 01 to 04 and 10) keeps those distances in pixels and reaches the picture's edges
 * (ZR_ANCHOR_COVER), the other layers have no size of their own across the screen and are spread over its width
 * (ZR_ANCHOR_FILL), as in Episode I.
 */

/* The anchor of the layer being drawn. */
static int defocusAnchor = ZR_ANCHOR_FILL;

/* The vertices of the radial strip of type 07: 32 sectors of eight pairs and the centre. */
#define DEFOCUS_RADIAL_VERTICES (32 * 17)
/* Triangles gathered before they are drawn. */
#define DEFOCUS_BATCH_VERTICES 384
/* Rectangles of the mosaic drawn at once. */
#define DEFOCUS_MOSAIC_RECTS 1024

/* The state of the draws that follow, as the last state emit set it. */
static struct {
    int page;          /* the texture page (X2_GS_PAGE_), -1 for none */
    int textureAlpha;  /* tcc */
    int linear;        /* bilinear sampling */
    int blend;         /* ZR_BLEND_ */
    int fixedAlpha;
    int alphaTest;     /* ZR_ATEST_ */
    int alphaFail;     /* ZR_AFAIL_ */
    int mosaic;        /* type 05: texel positions masked */
    int uMask, vMask;
    u32 color;         /* the colour of the vertices of a strip or a wave grid */
    int expected;      /* vertices of the radial strip still to come */
    Zr2dVertex window[3];
    int entered;
    Zr2dVertex out[DEFOCUS_BATCH_VERTICES];
    int outCount;
} defocusDraw;

/* Whether a type 09 layer asked this frame for the picture to be written back into the work page. */
static int defocusFlipWriteBack;

/* ---- Pictures shorter than a logic frame ----
 *
 * PORT: DefocusMain runs in the render step of every picture, the draw runs between two logic frames included. What
 * its layers count (the fade steps and moves of type 10, the phases of type 11, the lifetimes and random sparks of
 * type 08) advances on the picture that holds the start of a logic frame, as on every picture at the original rate,
 * and the pictures between draw the layer at the part of the logic frame they show without counting. The layers that
 * the logic frame sets (the screen filters of the effects' specials, sdvDrawSpecial, which sets them anew on every
 * logic frame) show their place, size, colour, depth and strength on their way from the logic frame before to the
 * logic frame's, as Episode I shows its specials: a layer that keeps its type from one logic frame to the next moves,
 * one that starts, ends or changes type shows the logic frame's values. The game's code only sees the logic frame's
 * values: the shown ones are put in before the layers draw and taken back after. At the original rate every picture
 * holds a logic frame and shows all of it, and the layers draw as the original's did. */

/* The picture advances the layers: it holds the start of a logic frame (no draw run). */
static int defocus_logic(void) {
    return !x2_StepDrawRun;
}

/* The part of the logic frame that the picture shows: 1 in a loop of whole logic frames. */
static float defocus_reached(void) {
    const float reached = x2_StepShown;

    return reached > 0.0f && reached < 1.0f ? reached : 1.0f;
}

/* The value a part `reached` of the way from `before` to `after`; `after` at the end of the logic frame. */
static int defocus_between(int before, int after, float reached) {
    if (reached >= 1.0f) {
        return after;
    }
    return before + (int)((float)(after - before) * reached);
}

/* A packed colour part of the way, a byte at a time. */
static int defocus_between_color(int before, int after, float reached) {
    u32 result = 0;
    int shift;

    for (shift = 0; shift < 32; shift += 8) {
        result |= (u32)defocus_between((int)(((u32)before >> shift) & 0xFF), (int)(((u32)after >> shift) & 0xFF),
                                       reached)
                  << shift;
    }
    return (int)result;
}

/* A private generator for the random sparks of the pictures between two logic frames: the game's generator is drawn
 * from once per logic frame, as the original drew from it. */
static u32 defocusBetweenRandom = 0x2545F491u;

static u32 defocus_between_rand(void) {
    defocusBetweenRandom = defocusBetweenRandom * 1103515245u + 12345u;
    return (defocusBetweenRandom >> 16) & 0x7FFF;
}

/* A number from 1.0 up to 2.0, as x2_xglFRand gives. */
static float defocus_between_frand(void) {
    return 1.0f + (float)defocus_between_rand() / 32768.0f;
}

/* PORT: type 08 spark RNG state and ring phases kept from the logic frame so X2_STEP_FREEZE=1
 * draw runs reproduce the exact logic-frame picture without mutating RNG state. */
static unsigned long long defocusType08KeptSparkRand[DEFOCUS_LAYER_COUNT];
static u8 defocusType08KeptPhase[DEFOCUS_LAYER_COUNT][8];
static unsigned char defocusType08KeptValid[DEFOCUS_LAYER_COUNT];

/* The parameters of a layer type that move between two logic frames, one bit each, and the parameter that holds a
 * packed colour (-1 for none). The other types count on their own (08, 10, 11) or have nothing that moves. */
static u32 defocus_show_mask(int type, int *color) {
    *color = -1;
    switch (type) {
    case 7:
    case 6:
    case 5:
    case 3:
        *color = 1;
        return type == 7 ? 0x7Fu : 0x3Fu;
    case 1:
        *color = 3;
        return 0xFEu;
    default:
        return 0;
    }
}

/* Each layer's parameters as the logic frame before drew them and as this logic frame draws them, and the values
 * that a picture put in. */
static struct {
    int type;
    int start[DEFOCUS_LAYER_PARAMETERS];
    int end[DEFOCUS_LAYER_PARAMETERS];
    int shown[DEFOCUS_LAYER_PARAMETERS];
    u32 put;
    int paired;
} defocusShow[DEFOCUS_LAYER_COUNT];
/* The logic frame whose values defocusShow ends with, plus one (0: none). */
static unsigned long long defocusShowLogic;

/* Before the layers draw: keeps the logic frame's values once per logic frame and puts in the values of the part of
 * the logic frame that the picture shows. */
void x2_GameDefocusShowPut(void) {
    const unsigned long long logic = x2_xglStepPictureLogicFrame() + 1;
    const float reached = defocus_reached();
    int index;
    int p;

    if (defocus_logic() && defocusShowLogic != logic) {
        const int paired = defocusShowLogic != 0 && defocusShowLogic + 1 == logic;

        for (index = 0; index < DEFOCUS_LAYER_COUNT; index++) {
            DefocusLayer *layer = &x2_GameDefocusParam[index];
            int color;

            defocusShow[index].paired = paired && layer->type != 0 && defocusShow[index].type == layer->type &&
                                        defocus_show_mask(layer->type, &color) != 0;
            memcpy(defocusShow[index].start, defocusShow[index].end, sizeof(defocusShow[index].start));
            memcpy(defocusShow[index].end, layer->parameters, sizeof(defocusShow[index].end));
            defocusShow[index].type = layer->type;
        }
        defocusShowLogic = logic;
    }
    for (index = 0; index < DEFOCUS_LAYER_COUNT; index++) {
        DefocusLayer *layer = &x2_GameDefocusParam[index];
        int color;
        u32 mask;

        defocusShow[index].put = 0;
        if (defocusShowLogic != logic || !defocusShow[index].paired || layer->type != defocusShow[index].type ||
            !(reached < 1.0f)) {
            continue;
        }
        mask = defocus_show_mask(layer->type, &color);
        for (p = 0; p < DEFOCUS_LAYER_PARAMETERS; p++) {
            const int start = defocusShow[index].start[p];
            const int end = defocusShow[index].end[p];

            /* A value that something wrote after the logic frame's draw is left as written. */
            if (!(mask & (1u << p)) || start == end || layer->parameters[p] != end) {
                continue;
            }
            layer->parameters[p] = p == color ? defocus_between_color(start, end, reached)
                                              : defocus_between(start, end, reached);
            defocusShow[index].shown[p] = layer->parameters[p];
            defocusShow[index].put |= 1u << p;
        }
    }
}

/* After the layers draw: the logic frame's values back where they still hold the shown ones. */
void x2_GameDefocusShowTake(void) {
    int index;
    int p;

    for (index = 0; index < DEFOCUS_LAYER_COUNT; index++) {
        DefocusLayer *layer = &x2_GameDefocusParam[index];

        for (p = 0; p < DEFOCUS_LAYER_PARAMETERS && defocusShow[index].put != 0; p++) {
            if ((defocusShow[index].put & (1u << p)) && layer->type == defocusShow[index].type &&
                layer->parameters[p] == defocusShow[index].shown[p]) {
                layer->parameters[p] = defocusShow[index].end[p];
            }
        }
        defocusShow[index].put = 0;
    }
}

static u32 defocus_rgba(int red, int green, int blue, int alpha) {
    return (u32)(red & 0xFF) | ((u32)(green & 0xFF) << 8) | ((u32)(blue & 0xFF) << 16) | ((u32)(alpha & 0xFF) << 24);
}

/* A state from the original's values: the texture page of the state (read now: page 0 is captured as it is at this
 * point), the blend, the tests with the depth test "greater", depth not written. Returns 0 when the draw cannot be
 * made. The frame's page is made the target. */
static int defocus_state(ZrState *state, int textured) {
    int slot = -1;

    if (!x2_gsPageTarget(X2_GS_PAGE_FRAME)) {
        return 0;
    }
    if (textured) {
        if (defocusDraw.page < 0) {
            return 0;
        }
        slot = x2_gsPageTexture(defocusDraw.page);
        if (slot < 0) {
            return 0;
        }
    }
    x2_gsPageState(state, slot, defocusDraw.textureAlpha, defocusDraw.linear);
    state->anchor = (uint8_t)defocusAnchor;
    state->blend = (uint8_t)defocusDraw.blend;
    state->fixed_alpha = (uint8_t)defocusDraw.fixedAlpha;
    state->alpha_test = (uint8_t)defocusDraw.alphaTest;
    state->alpha_ref = 0;
    state->alpha_fail = (uint8_t)defocusDraw.alphaFail;
    state->depth_test = ZR_DEPTH_GREATER;
    state->depth_write = 0;
    return 1;
}

static void defocus_state_values(int page, int tcc, int linear, int blend, int fixedAlpha, int alphaTest,
                                 int alphaFail) {
    defocusDraw.page = page;
    defocusDraw.textureAlpha = tcc;
    defocusDraw.linear = linear;
    defocusDraw.blend = blend;
    defocusDraw.fixedAlpha = fixedAlpha;
    defocusDraw.alphaTest = alphaTest;
    defocusDraw.alphaFail = alphaFail;
    defocusDraw.mosaic = 0;
}

/* A vertex of the drawing space (sixteenths, origin added) with a texture place in sixteenths of a texel. */
static void defocus_vertex(Zr2dVertex *vertex, int x, int y, u32 z, u32 rgba, int u, int v) {
    x2_gsPageVertex(vertex, X2_DRAW_X(x), X2_DRAW_Y(y), z, rgba, u, v);
}

/* Draws the triangles gathered. */
static void defocus_flush(int textured) {
    ZrFrame *frame = x2_frame_current();
    ZrState state;

    if (frame != NULL && defocusDraw.outCount > 0 && defocus_state(&state, textured)) {
        zr_2d_set_state(frame, &state);
        zr_2d_triangles(frame, defocusDraw.out, defocusDraw.outCount);
    }
    defocusDraw.outCount = 0;
}

/* One vertex of a triangle strip; a vertex with the no-kick flag only enters the strip. */
static void defocus_strip_vertex(const Zr2dVertex *vertex, u32 adc, int textured) {
    if (!(adc & DEFOCUS_VERTEX_NO_KICK) && defocusDraw.entered >= 2) {
        if (defocusDraw.outCount + 3 > DEFOCUS_BATCH_VERTICES) {
            defocus_flush(textured);
        }
        defocusDraw.out[defocusDraw.outCount++] = defocusDraw.window[1];
        defocusDraw.out[defocusDraw.outCount++] = defocusDraw.window[2];
        defocusDraw.out[defocusDraw.outCount++] = *vertex;
    }
    defocusDraw.window[1] = defocusDraw.window[2];
    defocusDraw.window[2] = *vertex;
    defocusDraw.entered++;
}

/* The pass begins: the depth buffer's writes were masked for all layers, which every state here does itself. */
static void defocus_emit_frame_begin(void) {
    defocusFlipWriteBack = 0;
}

/* The pass ends: while a type 09 layer runs, convert the picture to BT.601 luminance (matching the
 * original GS EXTBUF EMODC=1 display write-back into the work page) before capturing for the next
 * frame and copying back to the work page. */
static void defocus_emit_frame_end(void) {
    if (defocusFlipWriteBack) {
        ZrFrame *frame = x2_frame_current();
        if (frame != NULL) {
            ZrState mono;
            x2_gsPageDone();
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
            zr_target_capture(frame, X2_FRAME_CAPTURE_WORK);
            zr_fx_draw_capture(frame, X2_FRAME_CAPTURE_WORK, &mono, NULL, DEFOCUS_COLOR_NEUTRAL);
            zr_frame_layer_end(frame);
        }
    }
    x2_gsPageKeepLast();
    if (defocusFlipWriteBack && defocus_logic()) {
        x2_gsPageCopy(X2_GS_PAGE_FRAME, X2_GS_PAGE_WORK);
        x2_gsPageDone();
    }
}

/* The texture page GetTex0 selected: 0 the frame's page, 1 the other picture buffer, 2 the work buffer; -1 for an
 * unknown type (the original then sent a texture of 0, which this port does not draw). */
static int DefocusTexturePage(int type) {
    switch (type) {
    case 0: return x2_sRender.display_buffer_base;
    case 1: return x2_sRender.draw_buffer_base;
    case 2: return x2_sRender.vram.work_buffer_base;
    default: return -1;
    }
}

/* State of types 01, 07 and 11: bilinear sampling, no alpha test, the depth test "greater", the blend
 * (Cs - Cd) * As + Cd, the texture page with tcc. */
static void defocus_emit_blend_texture_state(int texturePage, int tcc) {
    defocus_state_values(texturePage < 0 ? -1 : x2_gsPageOfBase((unsigned int)texturePage), tcc, 1, ZR_BLEND_NORMAL,
                         0x80, ZR_ATEST_ALWAYS, ZR_AFAIL_KEEP);
}

/* State of types 03 and 10: as defocus_emit_blend_texture_state with the alpha test "greater than 0" (failing texels
 * are not drawn); type 03 blends half and half, (Cs - Cd) * 0x40 + Cd, type 10 (halfBlend 0) by the alpha. */
static void defocus_emit_alpha_test_texture_state(int texturePage, int tcc, int halfBlend) {
    defocus_state_values(texturePage < 0 ? -1 : x2_gsPageOfBase((unsigned int)texturePage), tcc, 1,
                         halfBlend ? ZR_BLEND_FIXED : ZR_BLEND_NORMAL, halfBlend ? 0x40 : 0x80, ZR_ATEST_GREATER,
                         ZR_AFAIL_KEEP);
}

/* State of type 05 (mosaic): nearest sampling, the alpha test that never passes and writes the colour only (no
 * depth), the depth test "greater", the blend (Cs - Cd) * As + Cd, the texture page with the vertex alpha, and the
 * texel positions masked by uMask and vMask (the original's region repeat with fixed parts 0). */
static void defocus_emit_mosaic_state(int texturePage, int uMask, int vMask) {
    defocus_state_values(texturePage < 0 ? -1 : x2_gsPageOfBase((unsigned int)texturePage), 0, 0, ZR_BLEND_NORMAL, 0x80,
                         ZR_ATEST_NEVER, ZR_AFAIL_COLOR_ONLY);
    defocusDraw.mosaic = 1;
    defocusDraw.uMask = uMask & 0x3FF;
    defocusDraw.vMask = vMask & 0x3FF;
}

/* The runs of one axis of the mosaic: pixels that show one texel, or a span whose pixels show the texels one after
 * another (the parts the mask leaves whole). */
typedef struct DefocusMosaicRun {
    int start;
    int length;
    int source;
    int linear;
} DefocusMosaicRun;

static int defocus_mosaic_runs(int first, int count, int mask, DefocusMosaicRun *runs) {
    int used = 0;
    int position;

    for (position = first; position < first + count; position++) {
        int source = position & mask;
        DefocusMosaicRun *last = used > 0 ? &runs[used - 1] : NULL;

        if (last != NULL && !last->linear && last->source == source) {
            last->length++;
        } else if (last != NULL && last->length == 1 && source == last->source + 1) {
            last->linear = 1;
            last->length++;
        } else if (last != NULL && last->linear && source == last->source + last->length) {
            last->length++;
        } else {
            runs[used].start = position;
            runs[used].length = 1;
            runs[used].source = source;
            runs[used].linear = 0;
            used++;
        }
    }
    return used;
}

/*
 * The mosaic sprite: the picture over the rectangle from (u0, v0) to (u1, v1) (pixels and texels alike) drawn back
 * with each texel position masked, so that blocks of pixels repeat the texel at their corner. The original's region
 * repeat did the masking; here the pixels that share a texel are found per row and per column and each block is
 * drawn as a rectangle of that one texel (a part the mask leaves whole as one rectangle).
 */
static void defocus_mosaic_sprite(u32 rgba, int u0, int v0, int u1, int v1, u32 z) {
    static DefocusMosaicRun columns[DEFOCUS_SCREEN_WIDTH_FIXED / 16 + 1];
    static DefocusMosaicRun rows[DEFOCUS_SCREEN_HEIGHT_FIXED / 16 + 1];
    static ZrFxRect rects[DEFOCUS_MOSAIC_RECTS];
    ZrFrame *frame = x2_frame_current();
    ZrState state;
    int x = u0 >> 4;
    int y = v0 >> 4;
    int width = (u1 >> 4) - x;
    int height = (v1 >> 4) - y;
    int columnCount;
    int rowCount;
    int column;
    int row;
    int count = 0;

    if (frame == NULL) {
        return;
    }
    if (x < 0) {
        width += x;
        x = 0;
    }
    if (y < 0) {
        height += y;
        y = 0;
    }
    if (x + width > DEFOCUS_SCREEN_WIDTH_FIXED / 16) {
        width = DEFOCUS_SCREEN_WIDTH_FIXED / 16 - x;
    }
    if (y + height > DEFOCUS_SCREEN_HEIGHT_FIXED / 16) {
        height = DEFOCUS_SCREEN_HEIGHT_FIXED / 16 - y;
    }
    if (width <= 0 || height <= 0 || !defocus_state(&state, 1)) {
        return;
    }
    columnCount = defocus_mosaic_runs(x, width, defocusDraw.uMask, columns);
    rowCount = defocus_mosaic_runs(y, height, defocusDraw.vMask, rows);
    for (row = 0; row < rowCount; row++) {
        for (column = 0; column < columnCount; column++) {
            const DefocusMosaicRun *across = &columns[column];
            const DefocusMosaicRun *down = &rows[row];
            ZrFxRect *rect = &rects[count++];

            /* The pixel centre bias of the original's positions: half a pixel left and up. */
            rect->x0 = (across->start << 4) - 8;
            rect->x1 = ((across->start + across->length) << 4) - 8;
            rect->y0 = (down->start << 4) - 9;
            rect->y1 = ((down->start + down->length) << 4) - 9;
            if (across->linear) {
                rect->u0 = (float)across->source / (float)(DEFOCUS_SCREEN_WIDTH_FIXED / 16);
                rect->u1 = (float)(across->source + across->length) / (float)(DEFOCUS_SCREEN_WIDTH_FIXED / 16);
            } else {
                rect->u0 = rect->u1 = ((float)across->source + 0.5f) / (float)(DEFOCUS_SCREEN_WIDTH_FIXED / 16);
            }
            if (down->linear) {
                rect->v0 = (float)down->source / (float)(DEFOCUS_SCREEN_HEIGHT_FIXED / 16);
                rect->v1 = (float)(down->source + down->length) / (float)(DEFOCUS_SCREEN_HEIGHT_FIXED / 16);
            } else {
                rect->v0 = rect->v1 = ((float)down->source + 0.5f) / (float)(DEFOCUS_SCREEN_HEIGHT_FIXED / 16);
            }
            rect->rgba = rgba;
            rect->z = z & 0xFFFFFFu;
            if (count == DEFOCUS_MOSAIC_RECTS) {
                zr_fx_draw_capture_rects(frame, state.texture.slot, &state, rects, count);
                count = 0;
            }
        }
    }
    if (count > 0) {
        zr_fx_draw_capture_rects(frame, state.texture.slot, &state, rects, count);
    }
}

/* One textured sprite in the state set last, with the colour (red, green, blue, alpha), from (x0, y0) at the texel
 * (u0, v0) to (x1, y1) at (u1, v1); a sprite takes the depth of its second corner. A page read as a texture is taken
 * as it is now, so each sprite over the frame's own page reads what the sprite before it left. */
static void defocus_emit_textured_sprite(int red, int green, int blue, int alpha, int u0, int v0, int x0, int y0,
                                         u32 z0, int u1, int v1, int x1, int y1, u32 z1) {
    ZrFrame *frame = x2_frame_current();
    Zr2dVertex corners[2];
    ZrState state;
    u32 rgba = defocus_rgba(red, green, blue, alpha);

    (void)z0;
    if (frame == NULL) {
        return;
    }
    if (defocusDraw.mosaic) {
        defocus_mosaic_sprite(rgba, u0, v0, u1, v1, z1);
        return;
    }
    if (!defocus_state(&state, 1)) {
        return;
    }
    zr_2d_set_state(frame, &state);
    defocus_vertex(&corners[0], x0, y0, z1, rgba, u0, v0);
    defocus_vertex(&corners[1], x1, y1, z1, rgba, u1, v1);
    zr_2d_sprite(frame, corners);
}

/* Type 02, the copy of the frame into the work page: the frame's colours with alpha 0x80 (the original copied with
 * the top alpha bit forced on, which the type 03 layers' alpha test reads), over the whole screen at the depth
 * 0xFFFFFF with the depth test "greater" and no blend. The work page stays the target for the depth mask. */
static void defocus_emit_type02_copy(int displayPage, int workPage) {
    ZrFrame *frame = x2_frame_current();
    Zr2dVertex corners[2];
    ZrState state;
    int slot;

    if (frame == NULL) {
        return;
    }
    slot = x2_gsPageTexture(x2_gsPageOfBase((unsigned int)displayPage));
    if (slot < 0 || !x2_gsPageTarget(x2_gsPageOfBase((unsigned int)workPage))) {
        return;
    }
    x2_gsPageState(&state, slot, 0, 0);
    state.anchor = (uint8_t)defocusAnchor;
    state.depth_test = ZR_DEPTH_GREATER;
    zr_2d_set_state(frame, &state);
    defocus_vertex(&corners[0], 0x6FF8, 0x71F7, 0xFFFFFFu, 0x80808080u, 0, 0);
    defocus_vertex(&corners[1], 0x8FF8, 0x8DF7, 0xFFFFFFu, 0x80808080u, DEFOCUS_SCREEN_WIDTH_FIXED,
                   DEFOCUS_SCREEN_HEIGHT_FIXED);
    zr_2d_sprite(frame, corners);
}

/* Type 02 with a depth: a black sprite of alpha 0 over the copy in the work page with the depth test "greater" at
 * that depth, so that the pixels behind it are left out by the type 03 layers; then the frame is the target again. */
static void defocus_emit_type02_depth_mask(int workPage, int displayPage, u32 depth) {
    ZrFrame *frame = x2_frame_current();
    Zr2dVertex corners[2];
    ZrState state;

    (void)displayPage;
    if (frame != NULL && x2_gsPageTarget(x2_gsPageOfBase((unsigned int)workPage))) {
        x2_gsPageState(&state, -1, 0, 0);
        state.anchor = (uint8_t)defocusAnchor;
        state.depth_test = ZR_DEPTH_GREATER;
        zr_2d_set_state(frame, &state);
        defocus_vertex(&corners[0], 0x6FF8, 0x71F7, depth, 0, 0, 0);
        defocus_vertex(&corners[1], 0x8FF8, 0x8DF7, depth, 0, 0, 0);
        zr_2d_sprite(frame, corners);
    }
    x2_gsPageTarget(X2_GS_PAGE_FRAME);
}

/* Type 02 without a depth: the frame is the target again. */
static void defocus_emit_type02_frame_restore(int displayPage) {
    x2_gsPageTarget(x2_gsPageOfBase((unsigned int)displayPage));
}

/* State of type 06: no texture, the alpha test that never passes and writes the colour only, the depth test
 * "greater", the blend (Cs - Cd) * As without the destination added. */
static void defocus_emit_type06_state(void) {
    defocus_state_values(-1, 0, 0, ZR_BLEND_DIFFERENCE, 0x80, ZR_ATEST_NEVER, ZR_AFAIL_COLOR_ONLY);
}

/* One untextured sprite with the colour (red, green, blue, alpha) from (x0, y0) to (x1, y1) at depth z. */
static void defocus_emit_solid_sprite(int red, int green, int blue, int alpha, u32 x0, u32 y0, u32 x1, u32 y1,
                                      u32 z) {
    ZrFrame *frame = x2_frame_current();
    Zr2dVertex corners[2];
    ZrState state;
    u32 rgba = defocus_rgba(red, green, blue, alpha);

    if (frame == NULL || !defocus_state(&state, 0)) {
        return;
    }
    zr_2d_set_state(frame, &state);
    defocus_vertex(&corners[0], (int)x0, (int)y0, z, rgba, 0, 0);
    defocus_vertex(&corners[1], (int)x1, (int)y1, z, rgba, 0, 0);
    zr_2d_sprite(frame, corners);
}

/* Start of the radial strip of type 07: a textured triangle strip of DEFOCUS_RADIAL_VERTICES vertices in the colour
 * (red, green, blue, alpha), in the state set before. */
static void defocus_emit_radial_begin(int red, int green, int blue, int alpha) {
    defocusDraw.color = defocus_rgba(red, green, blue, alpha);
    defocusDraw.entered = 0;
    defocusDraw.outCount = 0;
    defocusDraw.expected = DEFOCUS_RADIAL_VERTICES;
}

/* One vertex of the radial strip at (x, y) with the texel (u, v); with the no-kick flag it only enters the strip.
 * The strip is drawn when its last vertex has come. */
static void defocus_emit_uv_vertex(int u, int v, int x, int y, int z, u32 adc) {
    Zr2dVertex vertex;

    defocus_vertex(&vertex, x, y, (u32)z, defocusDraw.color, u, v);
    defocus_strip_vertex(&vertex, adc, 1);
    if (defocusDraw.expected > 0 && --defocusDraw.expected == 0) {
        defocus_flush(1);
    }
}

/* State of type 08: no texture, the alpha test that never passes and writes the colour only, the depth test
 * "greater", the blend (Cs - Cd) * As + Cd. */
static void defocus_emit_type08_state(void) {
    defocus_state_values(-1, 0, 0, ZR_BLEND_NORMAL, 0x80, ZR_ATEST_NEVER, ZR_AFAIL_COLOR_ONLY);
}

/* One spark of type 08: a Gouraud shaded triangle fan, white with alpha 64 at the centre and alpha 0 at the points
 * 0 to 4, all at depth z. */
static void defocus_emit_spark_fan(int centerX, int centerY, const int pointsX[5], const int pointsY[5], int z) {
    ZrFrame *frame = x2_frame_current();
    Zr2dVertex fan[6];
    ZrState state;
    int i;

    if (frame == NULL || !defocus_state(&state, 0)) {
        return;
    }
    defocus_vertex(&fan[0], centerX, centerY, (u32)z, defocus_rgba(255, 255, 255, 64), 0, 0);
    for (i = 0; i < 5; i++) {
        defocus_vertex(&fan[i + 1], pointsX[i], pointsY[i], (u32)z, defocus_rgba(255, 255, 255, 0), 0, 0);
    }
    zr_2d_set_state(frame, &state);
    zr_2d_fan(frame, fan, 6);
}

/* One star of type 08: a Gouraud shaded triangle strip of the given vertices, each with its own colour; a vertex with
 * the no-kick flag only enters the strip. */
static void defocus_emit_star_strip(const DefocusStarVertex *vertices, int count) {
    Zr2dVertex vertex;
    int i;

    defocusDraw.entered = 0;
    defocusDraw.outCount = 0;
    for (i = 0; i < count; i++) {
        defocus_vertex(&vertex, vertices[i].x, vertices[i].y, (u32)vertices[i].z,
                       defocus_rgba(vertices[i].red, vertices[i].green, vertices[i].blue, vertices[i].alpha), 0, 0);
        defocus_strip_vertex(&vertex, (u32)vertices[i].adc, 0);
    }
    defocus_flush(0);
}

/* Type 10, the first frame: the frame copied into the work page. */
static void defocus_emit_type10_copy(int displayPage, int workPage) {
    x2_gsPageCopy(x2_gsPageOfBase((unsigned int)displayPage), x2_gsPageOfBase((unsigned int)workPage));
    x2_gsPageDone();
}

/* Start of the wave grid of type 11: textured sprites in the colour (red, green, blue, alpha), in the state set
 * before. */
static void defocus_emit_wave_begin(int red, int green, int blue, int alpha) {
    defocusDraw.color = defocus_rgba(red, green, blue, alpha);
}

/* One sprite of the wave grid from (x0, y0) at the texel (u0, v0) to (x1, y1) at (u1, v1), at depth z. */
static void defocus_emit_wave_sprite(int u0, int v0, int x0, int y0, int u1, int v1, int x1, int y1, int z) {
    ZrFrame *frame = x2_frame_current();
    Zr2dVertex corners[2];
    ZrState state;

    if (frame == NULL || !defocus_state(&state, 1)) {
        return;
    }
    zr_2d_set_state(frame, &state);
    defocus_vertex(&corners[0], x0, y0, (u32)z, defocusDraw.color, u0, v0);
    defocus_vertex(&corners[1], x1, y1, (u32)z, defocusDraw.color, u1, v1);
    zr_2d_sprite(frame, corners);
}

/*
 * PORT: the copy of a type 01 or 03 layer spread over the last pixel of the step it is moved or widened by, for a
 * picture of more pixels than the original's (zr_frame_soft_copies): copies pieces, each side of piece k placed by
 * zr_soft_copy_step. They all read the page as it was before the layer. Each is mixed in with its fixed alpha, as
 * (Cs - Cd) * FIX + Cd, the same mix as the copy's alpha (0x80 for 1.0) gives the one copy, and its vertices keep
 * the layer's colour, so the target receives the colour's alpha as it does from the one copy. The steps are in
 * pixels. The state is the one set last.
 */
static void defocus_emit_soft_copy(const u8 *color, int alpha, int copies, int left, int top, int right, int bottom,
                                   u32 depth) {
    ZrFrame *frame = x2_frame_current();
    const u32 rgba = defocus_rgba(color[0], color[1], color[2], color[3]);
    Zr2dVertex corners[2];
    ZrState state;
    int piece;

    if (frame == NULL || !defocus_state(&state, 1)) {
        return;
    }
    state.blend = ZR_BLEND_FIXED;
    for (piece = 1; piece <= copies; piece++) {
        state.fixed_alpha = (uint8_t)zr_soft_copy_alpha(alpha, copies, piece);
        zr_2d_set_state(frame, &state);
        defocus_vertex(&corners[0], DEFOCUS_SCREEN_X_BIAS + zr_soft_copy_step(left * 16, 16, copies, piece),
                       DEFOCUS_SCREEN_Y_BIAS + zr_soft_copy_step(top * 16, 16, copies, piece), depth, rgba, 0, 0);
        defocus_vertex(&corners[1], DEFOCUS_SCREEN_X_END + zr_soft_copy_step(right * 16, 16, copies, piece),
                       DEFOCUS_SCREEN_Y_END + zr_soft_copy_step(bottom * 16, 16, copies, piece), depth, rgba,
                       DEFOCUS_SCREEN_WIDTH_FIXED, DEFOCUS_SCREEN_HEIGHT_FIXED);
        zr_2d_sprite(frame, corners);
    }
}

/*
 * Draws picture source parameters[0] over the layer's rectangle (parameters[4..7] move and widen the screen
 * rectangle), parameters[1] times, with the colour parameters[3] at the depth parameters[2].
 *
 * PORT: one pass over the frame's own page that moves or widens the rectangle, with an alpha of at most 1.0, is the
 * soft copy of the picture that the defocus presets build their blur from. At a picture of more pixels it is spread
 * over the last pixel of its step (defocus_emit_soft_copy).
 */
void x2_DefocusMainType01(DefocusLayer *layer, XglPacket *packet) {
    u8 *color;
    int left;
    int top;
    int right;
    int bottom;
    int copies;
    u32 depth;
    u32 repeat = 0;

    defocus_emit_blend_texture_state(DefocusTexturePage(layer->parameters[0]), 0);
    color = (u8 *)&layer->parameters[3];
    copies = x2_frame_soft_copies();
    if (copies > 1 && layer->parameters[0] == 0 && layer->parameters[1] == 1 && color[3] != 0 && color[3] <= 0x80 &&
        (layer->parameters[4] != 0 || layer->parameters[5] != 0 || layer->parameters[4] + layer->parameters[6] != 0 ||
         layer->parameters[5] + layer->parameters[7] != 0)) {
        defocus_emit_soft_copy(color, color[3], copies, layer->parameters[4], layer->parameters[5],
                               layer->parameters[4] + layer->parameters[6],
                               layer->parameters[5] + layer->parameters[7], (u32)layer->parameters[2]);
        return;
    }
    left = (layer->parameters[4] << 4) + DEFOCUS_SCREEN_X_BIAS;
    right = layer->parameters[4] + layer->parameters[6];
    right = (right << 4) + DEFOCUS_SCREEN_X_END;
    top = (layer->parameters[5] << 4) + DEFOCUS_SCREEN_Y_BIAS;
    bottom = layer->parameters[5] + layer->parameters[7];
    bottom = (bottom << 4) + DEFOCUS_SCREEN_Y_END;
    depth = layer->parameters[2];
    if (layer->parameters[1] != 0) {
        do {
            repeat++;
            defocus_emit_textured_sprite(color[0], color[1], color[2], color[3], 0, 0, left, top, depth,
                                         DEFOCUS_SCREEN_WIDTH_FIXED, DEFOCUS_SCREEN_HEIGHT_FIXED, right, bottom, depth);
        } while (repeat < (u32)layer->parameters[1]);
    }
}

void x2_DefocusMainType02(DefocusLayer *layer, XglPacket *packet) {
    int depth;

    defocus_emit_type02_copy(x2_sRender.display_buffer_base, x2_sRender.vram.work_buffer_base);
    depth = layer->parameters[1];
    if (depth != 0) {
        defocus_emit_type02_depth_mask(x2_sRender.vram.work_buffer_base, x2_sRender.display_buffer_base, depth);
        return;
    }
    defocus_emit_type02_frame_restore(x2_sRender.display_buffer_base);
}

void x2_DefocusMainType03(DefocusLayer *layer, XglPacket *packet) {
    u8 *color;
    int left;
    int top;
    int right;
    int bottom;
    u32 repeat = 0;

    defocus_emit_alpha_test_texture_state(DefocusTexturePage(2), 1, 1);
    color = (u8 *)&layer->parameters[1];
    /* PORT: one pass that moves or widens the rectangle is a soft copy like type 01's. */
    if (x2_frame_soft_copies() > 1 && layer->parameters[0] == 1 &&
        (layer->parameters[2] != 0 || layer->parameters[3] != 0 || layer->parameters[2] + layer->parameters[4] != 0 ||
         layer->parameters[3] + layer->parameters[5] != 0)) {
        defocus_emit_soft_copy(color, 0x40, x2_frame_soft_copies(), layer->parameters[2], layer->parameters[3],
                               layer->parameters[2] + layer->parameters[4],
                               layer->parameters[3] + layer->parameters[5], 0xffffffffu);
        return;
    }
    left = (layer->parameters[2] << 4) + DEFOCUS_SCREEN_X_BIAS;
    right = layer->parameters[2] + layer->parameters[4];
    right = (right << 4) + DEFOCUS_SCREEN_X_END;
    top = (layer->parameters[3] << 4) + DEFOCUS_SCREEN_Y_BIAS;
    bottom = layer->parameters[3] + layer->parameters[5];
    bottom = (bottom << 4) + DEFOCUS_SCREEN_Y_END;
    if (layer->parameters[0] != 0) {
        do {
            repeat++;
            defocus_emit_textured_sprite(color[0], color[1], color[2], color[3], 0, 0, left, top, 0xffffffff,
                                         DEFOCUS_SCREEN_WIDTH_FIXED, DEFOCUS_SCREEN_HEIGHT_FIXED, right, bottom,
                                         0xffffffff);
        } while (repeat < (u32)layer->parameters[0]);
    }
}

void x2_DefocusMainType05(DefocusLayer *layer, XglPacket *packet) {
    const u8 *color;
    int x;
    int y;
    int right;
    int bottom;
    u32 depth;

    defocus_emit_mosaic_state(DefocusTexturePage(0), layer->parameters[6] ^ 0x3ff, layer->parameters[7] ^ 0x3ff);
    color = (const u8 *)&layer->parameters[1];
    x = layer->parameters[2] << 4;
    y = layer->parameters[3] << 4;
    right = (layer->parameters[2] + layer->parameters[4]) << 4;
    bottom = (layer->parameters[3] + layer->parameters[5]) << 4;
    depth = layer->parameters[0];
    defocus_emit_textured_sprite(color[0], color[1], color[2], color[3], x, y, x + DEFOCUS_SCREEN_X_BIAS,
                                 y + DEFOCUS_SCREEN_Y_BIAS, depth, right, bottom, right + DEFOCUS_SCREEN_X_BIAS,
                                 bottom + DEFOCUS_SCREEN_Y_BIAS, depth);
}

void x2_DefocusMainType06(DefocusLayer *layer, XglPacket *packet) {
    unsigned char *color;
    u32 left;
    u32 top;
    u32 depth;

    color = (unsigned char *)&layer->parameters[1];
    left = ((u32)layer->parameters[2] << 4) + DEFOCUS_SCREEN_X_BIAS;
    top = ((u32)layer->parameters[3] << 4) + DEFOCUS_SCREEN_Y_BIAS;
    depth = layer->parameters[0];
    defocus_emit_type06_state();
    defocus_emit_solid_sprite(color[0], color[1], color[2], color[3], left, top,
                              left + ((u32)layer->parameters[4] << 4), top + ((u32)layer->parameters[5] << 4), depth);
}

void x2_DefocusMainType07(DefocusLayer *layer, XglPacket *packet) {
    const u8 *color;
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
    u32 flags;
    u32 skip_flag = DEFOCUS_VERTEX_NO_KICK;

    defocus_emit_blend_texture_state(DefocusTexturePage(2), 0);
    color = (const u8 *)&layer->parameters[1];
    defocus_emit_radial_begin(color[0], color[1], color[2], color[3]);
    for (ring = 0; ring < 32; ring++) {
        angle = x2_I2F(ring) * 0.03125f * 2.0f * 3.1415927f;
        next_angle = x2_I2F(ring + 1) * 0.03125f * 2.0f * 3.1415927f;
        sin_angle = x2_xglSin(angle);
        cos_angle = x2_xglCos(angle);
        sin_next = x2_xglSin(next_angle);
        cos_next = x2_xglCos(next_angle);
        for (step = 0; step < 8; step++) {
            flags = 0;
            if (step == 0) {
                flags = skip_flag;
            }
            screen_radius_x = x2_I2F(layer->parameters[4] * (8 - step)) * 0.125f;
            screen_radius_y = x2_I2F(layer->parameters[5] * (8 - step)) * 0.125f;
            uv_radius_x =
                x2_I2F(layer->parameters[4]) - x2_I2F(layer->parameters[4] * step * layer->parameters[6]) * 0.00048828125f;
            uv_radius_y =
                x2_I2F(layer->parameters[5]) - x2_I2F(layer->parameters[5] * step * layer->parameters[6]) * 0.00048828125f;
            offset_u = x2_F2I(cos_angle * uv_radius_x);
            offset_v = x2_F2I(sin_angle * uv_radius_y);
            offset_x = x2_F2I(cos_angle * screen_radius_x);
            offset_y = x2_F2I(sin_angle * screen_radius_y);
            defocus_emit_uv_vertex((layer->parameters[2] + offset_u) << 4, (layer->parameters[3] + offset_v) << 4,
                                   ((layer->parameters[2] + offset_x) << 4) + DEFOCUS_SCREEN_X_BIAS,
                                   ((layer->parameters[3] + offset_y) << 4) + DEFOCUS_SCREEN_Y_BIAS, layer->parameters[0],
                                   flags);
            offset_u = x2_F2I(cos_next * uv_radius_x);
            offset_v = x2_F2I(sin_next * uv_radius_y);
            offset_x = x2_F2I(cos_next * screen_radius_x);
            offset_y = x2_F2I(sin_next * screen_radius_y);
            defocus_emit_uv_vertex((layer->parameters[2] + offset_u) << 4, (layer->parameters[3] + offset_v) << 4,
                                   ((layer->parameters[2] + offset_x) << 4) + DEFOCUS_SCREEN_X_BIAS,
                                   ((layer->parameters[3] + offset_y) << 4) + DEFOCUS_SCREEN_Y_BIAS, layer->parameters[0],
                                   flags);
        }
        defocus_emit_uv_vertex(layer->parameters[2] << 4, layer->parameters[3] << 4,
                               (layer->parameters[2] << 4) + DEFOCUS_SCREEN_X_BIAS,
                               (layer->parameters[3] << 4) + DEFOCUS_SCREEN_Y_BIAS, layer->parameters[0], 0);
    }
}

void x2_DefocusMainType08(DefocusLayer *layer, XglPacket *packet) {
    DefocusRingTable rings;
    DefocusStarVertex stripVertices[32 * 6];
    int fanX[5];
    int fanY[5];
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
    int *parameters;
    DefocusStarVertex *strip;
    u32 phase;
    int inner_brightness;
    int inner_next_brightness;
    int middle_brightness;
    int middle_next_brightness;
    int outer_brightness;
    int outer_next_brightness;
    int middle_rate;
    int middle_next_rate;

    /* PORT: the sparks and the rings' lifetimes and phases are drawn from the game's generator once per logic frame
     * (defocus_logic). The pictures between draw sparks of their own from a private generator and keep the rings'
     * lifetimes; under X2_STEP_FREEZE=1 they replay the logic frame's exact seed and phases. */
    const int logic = defocus_logic();
    const int layerIndex = (int)(layer - x2_GameDefocusParam);
    const int validLayer = layerIndex >= 0 && layerIndex < DEFOCUS_LAYER_COUNT;
    const int freezeReuse = !logic && x2_step_freeze() && validLayer && defocusType08KeptValid[layerIndex];
    unsigned long long savedRand = 0;

    if (logic && validLayer) {
        defocusType08KeptSparkRand[layerIndex] = x2_xglRandStateGet();
        defocusType08KeptValid[layerIndex] = 1;
    } else if (freezeReuse) {
        savedRand = x2_xglRandStateGet();
        x2_xglRandStateSet(defocusType08KeptSparkRand[layerIndex]);
    }

    defocus_emit_type08_state();
    base_angle = x2_I2F(layer->parameters[3]) / 180.0f * 3.1415927f;
    spread = x2_I2F(layer->parameters[4]) / 180.0f * 3.1415927f;
    spark_depth = layer->parameters[0];
    if (layer->parameters[2] != 0) {
        do {
            index++;
            if (logic || freezeReuse) {
                spark_x = x2_xglSRand() & 0x1fff;
                spark_y = x2_xglSRand() & 0x1fff;
                angle = base_angle + (x2_xglFRand() - 1.5f) * spread;
            } else {
                spark_x = defocus_between_rand() & 0x1fff;
                spark_y = defocus_between_rand() & 0x1fff;
                angle = base_angle + (defocus_between_frand() - 1.5f) * spread;
            }
            spark_x += 28672;
            spark_y += 29184;
            along_x = x2_F2I(x2_xglCos(angle) * 4.0f * 16.0f);
            along_y = x2_F2I(x2_xglSin(angle) * 4.0f * 16.0f);
            across_x = x2_F2I(x2_xglSin(angle) * 128.0f * 16.0f);
            across_y = x2_F2I(-x2_xglCos(angle) * 128.0f * 16.0f);
            fanX[0] = spark_x + along_x;
            fanY[0] = spark_y + along_y;
            fanX[1] = spark_x + across_x;
            fanY[1] = spark_y + across_y;
            fanX[2] = spark_x - along_x;
            fanY[2] = spark_y - along_y;
            fanX[3] = spark_x - across_x;
            fanY[3] = spark_y - across_y;
            fanX[4] = spark_x + along_x;
            fanY[4] = spark_y + along_y;
            defocus_emit_spark_fan(spark_x, spark_y, fanX, fanY, spark_depth);
        } while (index < (u32)layer->parameters[2]);
    }
    if (freezeReuse) {
        x2_xglRandStateSet(savedRand);
    }
    for (ring = 0; ring <= 32; ring++) {
        sine = x2_xglSin(x2_I2F(ring) * 2.0f * 3.1415927f * (1.0f / 32.0f));
        cosine = x2_xglCos(x2_I2F(ring) * 2.0f * 3.1415927f * (1.0f / 32.0f));
        rings.inner[ring].x = x2_F2I(cosine * 8.0f * 16.0f);
        rings.inner[ring].y = x2_F2I(sine * 8.0f * 16.0f);
        rings.middle[ring].x = x2_F2I(cosine * 28.0f * 16.0f);
        rings.middle[ring].y = x2_F2I(sine * 28.0f * 16.0f);
        rings.outer[ring].x = x2_F2I(cosine * 48.0f * 16.0f);
        rings.outer[ring].y = x2_F2I(sine * 48.0f * 16.0f);
    }
    for (row = 0; row < (u32)layer->parameters[5]; row++) {
        slot = (u32 *)&layer->parameters[8 + row];
        strip = stripVertices;
        if (logic) {
            if ((*slot >> 24) == 0) {
                spawn_x = x2_xglSRand();
                spawn_y = x2_xglSRand();
                lifetime = x2_xglSRand();
                *slot = ((((spawn_x & 0x1fff) + 28672) & 0xfff0) << 8) + (((spawn_y & 0x1fff) + 29184) >> 4) +
                        ((lifetime % (u32)layer->parameters[6] + 1) << 24);
            }
            *slot -= 0x1000000;
        }
        x = (*slot >> 8) & 0xfff0;
        y = (*slot << 4) & 0xfff0;
        parameters = layer->parameters;
        depth = *parameters;
        if (logic) {
            phase = x2_xglSRand() & 3;
            if (validLayer && row < 8u) {
                defocusType08KeptPhase[layerIndex][row] = (u8)phase;
            }
        } else if (freezeReuse && row < 8u) {
            phase = defocusType08KeptPhase[layerIndex][row];
        } else {
            phase = defocus_between_rand() & 3;
        }
        /* Each of the six strip vertices per segment takes brightness 255 when its rate_9 entry
         * has bit 0 clear, else 0. */
        for (segment = 0; segment < 32; segment++) {
            inner_brightness = 0;
            if (!(x2_rate_9[phase + segment] & 1)) {
                inner_brightness = 255;
            }
            strip[0].red = inner_brightness;
            strip[0].green = inner_brightness;
            strip[0].blue = inner_brightness;
            strip[0].alpha = 0;
            strip[0].x = x + rings.inner[segment].x;
            strip[0].y = y + rings.inner[segment].y;
            strip[0].z = depth;
            strip[0].adc = DEFOCUS_VERTEX_NO_KICK;
            inner_next_brightness = 0;
            if (!(x2_rate_9[phase + segment + 1] & 1)) {
                inner_next_brightness = 255;
            }
            strip[1].alpha = 0;
            strip[1].red = inner_next_brightness;
            strip[1].green = inner_next_brightness;
            strip[1].blue = inner_next_brightness;
            strip[1].x = x + rings.inner[segment + 1].x;
            strip[1].y = y + rings.inner[segment + 1].y;
            strip[1].z = depth;
            strip[1].adc = DEFOCUS_VERTEX_NO_KICK;
            middle_rate = x2_rate_9[phase + segment];
            middle_brightness = 0;
            if (!(middle_rate & 1)) {
                middle_brightness = 255;
            }
            strip[2].alpha = middle_rate;
            strip[2].red = middle_brightness;
            strip[2].green = middle_brightness;
            strip[2].blue = middle_brightness;
            strip[2].x = x + rings.middle[segment].x;
            strip[2].y = y + rings.middle[segment].y;
            strip[2].z = depth;
            strip[2].adc = 0;
            middle_next_rate = x2_rate_9[phase + segment + 1];
            middle_next_brightness = 0;
            if (!(middle_next_rate & 1)) {
                middle_next_brightness = 255;
            }
            strip[3].red = middle_next_brightness;
            strip[3].green = middle_next_brightness;
            strip[3].blue = middle_next_brightness;
            strip[3].alpha = middle_next_rate;
            strip[3].x = x + rings.middle[segment + 1].x;
            strip[3].y = y + rings.middle[segment + 1].y;
            strip[3].z = depth;
            strip[3].adc = 0;
            outer_brightness = 0;
            if (!(x2_rate_9[phase + segment] & 1)) {
                outer_brightness = 255;
            }
            strip[4].red = outer_brightness;
            strip[4].green = outer_brightness;
            strip[4].blue = outer_brightness;
            strip[4].alpha = 0;
            strip[4].x = x + rings.outer[segment].x;
            strip[4].y = y + rings.outer[segment].y;
            strip[4].z = depth;
            strip[4].adc = 0;
            outer_next_brightness = 0;
            if (!(x2_rate_9[phase + segment + 1] & 1)) {
                outer_next_brightness = 255;
            }
            strip[5].red = outer_next_brightness;
            strip[5].green = outer_next_brightness;
            strip[5].blue = outer_next_brightness;
            strip[5].alpha = 0;
            strip[5].x = x + rings.outer[segment + 1].x;
            strip[5].y = y + rings.outer[segment + 1].y;
            strip[5].z = depth;
            strip[5].adc = 0;
            strip += 6;
        }
        defocus_emit_star_strip(stripVertices, 32 * 6);
    }
}

void x2_DefocusMainType09(DefocusLayer *layer, XglPacket *packet) {
    u64 *extbuf;

    (void)packet;
    /* Keep the monochrome write-back active on every rendered frame (including interpolated
     * sub-frames above 30 FPS) so the filter never flickers between color and B&W. */
    defocusFlipWriteBack = 1;
    if (!defocus_logic()) {
        return;
    }
    if (layer->state == 0) {
        layer->parameters[0] = x2_ScanLineInterpolate;
        layer->parameters[1] = (u32)x2_DispEnv.flags & 1;
        if (layer->parameters[2] == 0) {
            x2_ScanLineInterpolate = 2;
        }
        layer->state = 1;
    } else {
        x2_ScanLineInterpolate = 2;
        x2_DispEnv.dispfb2.field.fbp = x2_sRender.vram.work_buffer_base;
        x2_DispEnv.pmode.en1 = 1;
        x2_DispEnv.pmode.alp = 255;
        x2_DispEnv.display2.field.dy = x2_DispEnv.display1.field.dy;
    }
    extbuf = &x2_DispEnv.extbuf;
    *extbuf = 0x2120000 | (x2_sRender.vram.work_buffer_base << 5);
    x2_DispEnv.extdata.field.sx = x2_DispEnv.display1.field.dx + 7;
    x2_DispEnv.extdata.field.sy = x2_DispEnv.display1.field.dy / 2;
    x2_DispEnv.extdata.field.smph = x2_DispEnv.display1.field.magh;
    x2_DispEnv.extdata.field.smpv = x2_DispEnv.display1.field.magv;
    x2_DispEnv.extdata.field.ww = 511;
    x2_DispEnv.extdata.field.wh = 223;
    x2_DispEnv.extwrite |= 1;
    /* The display writes the picture it shows back into the work page: done when the pass ends. */
    defocusFlipWriteBack = 1;
}

static void DefocusMainType09Final(DefocusLayer *layer) {
    u64 enable = (u32)layer->parameters[1];

    x2_ScanLineInterpolate = layer->parameters[0];
    x2_DispEnv.pmode.en1 = enable;
    x2_DispEnv.extwrite &= ~1ULL;
}

/* PORT: the fade of each type 10 layer as the picture before its last step showed it and after it: the colour word and
 * parameters[6..9]. */
static int defocusFadeBefore[DEFOCUS_LAYER_COUNT][5];
static int defocusFadeAfter[DEFOCUS_LAYER_COUNT][5];

/* The copy of a type 10 layer at the part `reached` of a logic frame: the colour and the rectangle on their way from
 * the values before the logic frame's step to the values after it (those at 1). */
static void DefocusMainType10Draw(const int *before, const int *after, float reached) {
    const u32 color = (u32)defocus_between_color(before[0], after[0], reached);
    const int left = defocus_between(before[1] << 4, after[1] << 4, reached);
    const int top = defocus_between(before[2] << 4, after[2] << 4, reached);
    const int width = defocus_between(before[3] << 4, after[3] << 4, reached);
    const int height = defocus_between(before[4] << 4, after[4] << 4, reached);
    const u32 depth = 0xffffffff;

    defocus_emit_alpha_test_texture_state(DefocusTexturePage(2), 0, 0);
    defocus_emit_textured_sprite(color & 0xFF, (color >> 8) & 0xFF, (color >> 16) & 0xFF, color >> 24, 0, 0,
                                 left + DEFOCUS_SCREEN_X_BIAS, top + DEFOCUS_SCREEN_Y_BIAS, depth,
                                 DEFOCUS_SCREEN_WIDTH_FIXED, DEFOCUS_SCREEN_HEIGHT_FIXED,
                                 left + width + DEFOCUS_SCREEN_X_END, top + height + DEFOCUS_SCREEN_Y_END, depth);
}

void x2_DefocusMainType10(DefocusLayer *layer, XglPacket *packet) {
    const int number = (int)(layer - x2_GameDefocusParam);
    int *before = defocusFadeBefore[number];
    int *after = defocusFadeAfter[number];
    int started = 0;
    u8 red;
    u8 green;
    u8 blue;
    u8 alpha;
    u8 red_decrement;
    u8 green_decrement;
    u8 blue_decrement;
    u8 alpha_decrement;
    int right;
    u32 depth;

    switch (layer->state) {
    case 0:
        defocus_emit_type10_copy(x2_sRender.display_buffer_base, x2_sRender.vram.work_buffer_base);
        layer->parameters[5] = DEFOCUS_COLOR_NEUTRAL;
        layer->state = 1;
        layer->parameters[6] = 0;
        layer->parameters[7] = 0;
        layer->parameters[8] = 0;
        layer->parameters[9] = 0;
        started = 1;
        /* The initial frame copy is followed by the first fade update. */
    case 1:
        /* PORT: a picture between two logic frames draws the copy at the part of the logic frame it shows. */
        if (!defocus_logic() && !started) {
            DefocusMainType10Draw(before, after, defocus_reached());
            break;
        }
        before[0] = layer->parameters[5];
        before[1] = layer->parameters[6];
        before[2] = layer->parameters[7];
        before[3] = layer->parameters[8];
        before[4] = layer->parameters[9];
        red_decrement = *(const u8 *)&layer->parameters[0];
        green_decrement = ((const u8 *)&layer->parameters[0])[1];
        blue_decrement = ((const u8 *)&layer->parameters[0])[2];
        alpha_decrement = ((const u8 *)&layer->parameters[0])[3];
        red = *(u8 *)&layer->parameters[5];
        green = ((u8 *)&layer->parameters[5])[1];
        blue = ((u8 *)&layer->parameters[5])[2];
        alpha = ((u8 *)&layer->parameters[5])[3];
        red = red >= red_decrement ? red - red_decrement : 0;
        green = green >= green_decrement ? green - green_decrement : 0;
        blue = blue >= blue_decrement ? blue - blue_decrement : 0;
        alpha = alpha >= alpha_decrement ? alpha - alpha_decrement : 0;
        if (alpha == 0) {
            x2_GameDefocusSet(layer->index, 0, NULL);
            return;
        }
        *((u8 *)&layer->parameters[5]) = red;
        ((u8 *)&layer->parameters[5])[1] = green;
        ((u8 *)&layer->parameters[5])[2] = blue;
        ((u8 *)&layer->parameters[5])[3] = alpha;
        layer->parameters[6] += layer->parameters[1];
        layer->parameters[7] += layer->parameters[2];
        layer->parameters[8] += layer->parameters[3];
        layer->parameters[9] += layer->parameters[4];
        after[0] = layer->parameters[5];
        after[1] = layer->parameters[6];
        after[2] = layer->parameters[7];
        after[3] = layer->parameters[8];
        after[4] = layer->parameters[9];
        if (defocus_reached() < 1.0f) {
            DefocusMainType10Draw(before, after, defocus_reached());
            break;
        }
        right = layer->parameters[6] + layer->parameters[8];
        depth = 0xffffffff;
        defocus_emit_alpha_test_texture_state(DefocusTexturePage(2), 0, 0);
        defocus_emit_textured_sprite(red, green, blue, alpha, 0, 0, (layer->parameters[6] << 4) + DEFOCUS_SCREEN_X_BIAS,
                                     (layer->parameters[7] << 4) + DEFOCUS_SCREEN_Y_BIAS, depth,
                                     DEFOCUS_SCREEN_WIDTH_FIXED, DEFOCUS_SCREEN_HEIGHT_FIXED,
                                     (right << 4) + DEFOCUS_SCREEN_X_END,
                                     ((layer->parameters[7] + layer->parameters[9]) << 4) + DEFOCUS_SCREEN_Y_END, depth);
        break;
    }
}

void x2_DefocusMainType11(DefocusLayer *layer, XglPacket *packet) {
    DefocusWaveTable wave;
    const u8 *color;
    float phase_x;
    float phase_y;
    int index;
    int row;
    int column;
    int *wave_x;
    int *wave_y;
    int x;
    int y;
    int next_x;
    int next_y;
    int sprite_y;
    int sprite_next_y;

    defocus_emit_blend_texture_state(DefocusTexturePage(2), 0);
    color = (const u8 *)&layer->parameters[1];
    defocus_emit_wave_begin(color[0], color[1], color[2], color[3]);
    /* PORT: the phases advance once per logic frame. A picture that shows a part of the logic frame shows them that
     * much earlier, in the same units (4096 to a turn). */
    if (defocus_logic()) {
        layer->parameters[8] += layer->parameters[4];
        layer->parameters[9] += layer->parameters[7];
    }
    if (defocus_reached() >= 1.0f) {
        phase_x = x2_I2F(layer->parameters[8] & 0xfff) * 0.0015339808f;
        phase_y = x2_I2F(layer->parameters[9] & 0xfff) * 0.0015339808f;
    } else {
        const float earlier = 1.0f - defocus_reached();
        const float turn_x = (float)(layer->parameters[8] & 0xfff) - (float)layer->parameters[4] * earlier;
        const float turn_y = (float)(layer->parameters[9] & 0xfff) - (float)layer->parameters[7] * earlier;

        phase_x = (turn_x - 4096.0f * floorf(turn_x / 4096.0f)) * 0.0015339808f;
        phase_y = (turn_y - 4096.0f * floorf(turn_y / 4096.0f)) * 0.0015339808f;
    }
    for (index = 0; index <= 16; index++) {
        wave.x[index] = x2_F2I(x2_xglSin(phase_x) * x2_I2F(layer->parameters[2]));
        phase_x += x2_I2F(layer->parameters[3]) * (1.0f / 4096.0f);
        wave.y[index] = x2_F2I(x2_xglSin(phase_y) * x2_I2F(layer->parameters[5]));
        phase_y += x2_I2F(layer->parameters[6]) * (1.0f / 4096.0f);
    }
    /* The edges of the grid do not move: the first and last column (x[0], x[16]) and the first and last row
     * (y[0], y[14]) get no displacement. */
    wave.x[16] = 0;
    wave.x[0] = 0;
    wave.y[14] = 0;
    wave.y[0] = 0;
    for (row = 0, wave_y = wave.y, y = 0; row < 14; row++, y = row * 512) {
        column = 0;
        sprite_y = y + DEFOCUS_SCREEN_Y_BIAS;
        next_y = y + 512;
        sprite_next_y = y + 29687;
        wave_x = wave.x;
        for (; column < 16; column++) {
            x = column * 512;
            next_x = x + 512;
            defocus_emit_wave_sprite(x + wave_x[0], y + wave_y[0], x + DEFOCUS_SCREEN_X_BIAS, sprite_y,
                                     next_x + wave_x[1], next_y + wave_y[1], x + 29176, sprite_next_y,
                                     layer->parameters[0]);
            wave_x++;
        }
        wave_y++;
    }
}

extern void (*x2_defocusTypeHandlers[])(DefocusLayer *layer, XglPacket *packet);

void x2_DefocusMain(XglPacket *packet) {
    DefocusLayer *layer;
    int index;
    int type;

    /* PORT: the free camera's switch "no filters" leaves the defocus layers out (x2_freecam.h). */
    if (x2_freecam_draw_switches() & ZDBG_FREECAM_NO_FILTERS) {
        return;
    }
    layer = x2_GameDefocusParam;
    x2_GameDefocusShowPut();
    defocus_emit_frame_begin();
    for (index = 0; index < DEFOCUS_LAYER_COUNT; index++) {
        type = layer->type;
        if (type != 0) {
            if (type >= 0) {
                if (type < 0xD) {
                    defocusAnchor = type <= 4 || type == 10 ? ZR_ANCHOR_COVER : ZR_ANCHOR_FILL;
                    x2_defocusTypeHandlers[type - 1](layer, packet);
                }
            }
        }
        layer++;
    }

    defocusAnchor = ZR_ANCHOR_FILL;
    defocus_emit_frame_end();
    x2_GameDefocusShowTake();
}

void x2_GameDefocusCheck(void) {
    int layer_index;
    int active;

    active = 0;
    layer_index = 0;
    while (layer_index < DEFOCUS_LAYER_COUNT) {
        if (x2_GameDefocusParam[layer_index].type != 0) {
            active = 1;
            break;
        }
        layer_index++;
    }
    if (active == 0) {
        x2_sRender.final_packet_callback[6] = NULL;
        return;
    }
    x2_sRender.final_packet_callback[6] = x2_DefocusMain;
}

void x2_GameDefocusFinalize(int index) {
    DefocusLayer *layer;

    layer = &x2_GameDefocusParam[index];
    if (layer->type == 9) {
        DefocusMainType09Final(layer);
    }
    layer->index = index;
    layer->state = 0;
    layer->type = 0;
    if (index >= 0 && index < DEFOCUS_LAYER_COUNT) {
        defocusType08KeptValid[index] = 0;
    }
}

void x2_GameDefocusSet(int index, int type, const int *settings) {
    int clear_index;
    int parameter_index;
    DefocusLayer *layer;

    if (index >= DEFOCUS_LAYER_COUNT) {
        /* JP: GameDefocusSet()の引数が異常です(%d)。\n
         * EN: Invalid argument to GameDefocusSet() (%d).\n */
        printf("GameDefocusSet()\xA4\xCE\xB0\xFA\xBF\xF4\xA4\xAC\xB0\xDB\xBE\xEF\xA4\xC7\xA4\xB9(%d)\xA1\xA3\n", index);
        return;
    }
    if (index < 0) {
        for (clear_index = 0; clear_index < DEFOCUS_LAYER_COUNT; clear_index++) {
            x2_GameDefocusFinalize(clear_index);
        }
    } else {
        layer = &x2_GameDefocusParam[index];
        x2_GameDefocusFinalize(index);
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
    x2_GameDefocusCheck();
}

void x2_GameDefocusQuickSet(int group_index, int preset, int depth, int intensity) {
    DefocusLayer *layers;
    int first_index;

    /* The group pointer is formed before the range check; it is only dereferenced once group_index passed it. */
    layers = &x2_GameDefocusParam[group_index * 4];
    if (group_index >= 4) {
        /* JP: GameDefocusQuickSet()の引数が異常です(%d)。\n
         * EN: Invalid argument to GameDefocusQuickSet() (%d).\n */
        printf("GameDefocusQuickSet()\xA4\xCE\xB0\xFA\xBF\xF4\xA4\xAC\xB0\xDB\xBE\xEF\xA4\xC7\xA4\xB9"
               "(%d)\xA1\xA3\n",
               group_index);
        return;
    }

    first_index = group_index * 4;
    x2_GameDefocusFinalize(first_index);
    x2_GameDefocusFinalize(first_index + 1);
    x2_GameDefocusFinalize(first_index + 2);
    x2_GameDefocusFinalize(first_index + 3);

    /* Presets 1, 2, 4, 5, 6, 9 and 10 fill the group's layers; 0 and any other value (there is
     * no preset 3, 7 or 8) leave the four layers as GameDefocusFinalize left them. */
    switch (preset) {
    case 0: break;
    case 1:
        layers[0].type = 1;
        layers[0].parameters[0] = 0;
        layers[0].parameters[1] = 1;
        layers[0].parameters[2] = depth;
        layers[0].parameters[3] = DEFOCUS_COLOR_HALF_ALPHA;
        layers[0].parameters[4] = intensity;
        layers[0].parameters[5] = 0;
        layers[0].parameters[6] = 0;
        layers[0].parameters[7] = 0;
        layers[1].type = 1;
        layers[1].parameters[0] = 0;
        layers[1].parameters[1] = 1;
        layers[1].parameters[2] = depth;
        layers[1].parameters[3] = DEFOCUS_COLOR_HALF_ALPHA;
        layers[1].parameters[4] = 0;
        layers[1].parameters[5] = intensity;
        layers[1].parameters[6] = 0;
        layers[1].parameters[7] = 0;
        break;
    case 2:
        layers[0].type = 2;
        layers[0].parameters[0] = 0;
        layers[0].parameters[1] = depth;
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
        layers[0].parameters[2] = depth;
        layers[0].parameters[3] = 0x00808080u + ((u32)intensity << 24);
        layers[0].parameters[4] = 0;
        layers[0].parameters[5] = 0;
        layers[0].parameters[6] = 0;
        layers[0].parameters[7] = 0;
        break;
    case 5:
        layers[0].type = 5;
        layers[0].parameters[0] = depth;
        layers[0].parameters[1] = DEFOCUS_COLOR_NEUTRAL;
        layers[0].parameters[4] = 512;
        layers[0].parameters[5] = 448;
        layers[0].parameters[2] = 0;
        layers[0].parameters[3] = 0;
        layers[0].parameters[6] = intensity;
        layers[0].parameters[7] = intensity;
        break;
    case 6:
        layers[0].type = 6;
        layers[0].parameters[0] = depth;
        layers[0].parameters[1] = 0x80ffffff;
        layers[0].parameters[2] = 0;
        layers[0].parameters[3] = 0;
        layers[0].parameters[4] = 512;
        layers[0].parameters[5] = 448;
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
    x2_GameDefocusCheck();
}

unsigned char x2_rate_9[48] = {17, 9,  1,  0,  0,  0,  0,  8,  16, 24, 32, 48, 48, 48, 32, 24, 16, 8, 0, 0, 0, 0, 1, 9,
                            17, 25, 33, 49, 49, 49, 33, 25, 17, 9,  1,  0,  0,  0,  0,  0,  0,  0, 0, 0, 0, 0, 0, 0};

void (*x2_defocusTypeHandlers[12])(DefocusLayer *layer, XglPacket *packet) = {
    x2_DefocusMainType01, x2_DefocusMainType02, x2_DefocusMainType03, x2_DefocusMainType01, x2_DefocusMainType05, x2_DefocusMainType06,
    x2_DefocusMainType07, x2_DefocusMainType08, x2_DefocusMainType09, x2_DefocusMainType10, x2_DefocusMainType11, 0};

DefocusLayer x2_GameDefocusParam[DEFOCUS_LAYER_COUNT] = {0};
