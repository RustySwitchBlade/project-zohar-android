/* The pages of picture memory of the screen effects (x3_page.h).
 *
 * Page 0 read as a texture is a capture of the target made just before the draw, page 1 the
 * picture as the effects left it in the frame before (x3_pageKeepLast), the other pages capture
 * slots of their own. To draw into another page, the frame is kept in a capture (page 0 read as a
 * texture while another page is the target) and the draws go into the page's slot itself
 * (zr_target_page_begin), with the game target's depth and mask. The game target keeps the frame
 * until page 0 is the target again. A draw that reads the page it draws into reads a copy of it.
 *
 * A texture coordinate of a page is in texels of a 512 x 448 picture (640 wide for the scaled
 * mode's display page). The draws of the effects are placed with ZR_ANCHOR_FILL, which spreads the
 * original's 512 units over the whole picture as the captures do, and at a higher internal
 * resolution scale as areas of the picture (ZrState.area_scaled), so that chains of copies keep
 * their place. */
#include "x3_page.h"

#include "main/xgl_render.h"
#include "x3_draw.h"
#include "x3_frame.h"
#include "zohar/zlog.h"
#include "zohar/zr.h"

#include <string.h>

extern XglRenderStateBlock x3_gRenderStateBlock;
extern int x3_StepDrawRun;

#define PAGE_WIDTH 512
#define PAGE_HEIGHT 448
#define PAGE_SCALED_WIDTH 640

/* The capture slot of each page read as a texture. Page 0's slot also keeps the frame while
 * another page is the target. */
static int pageSlots[X3_PAGE_COUNT] = {X3_FRAME_CAPTURE_WORK,    X3_FRAME_CAPTURE_LAST,      X3_FRAME_CAPTURE_FLIP,
                                       X3_FRAME_CAPTURE_AUX,     X3_FRAME_CAPTURE_TEXTURE,   X3_FRAME_CAPTURE_AUX2,
                                       X3_FRAME_CAPTURE_ECHO_WORK, X3_FRAME_CAPTURE_ECHO_TEX};
/* The page the game target holds now, and the frame (count of drawn frames) it was made the target in. */
static int pageOpen;
static uint32_t pageOpenDrawn;
/* Whether each spare page has been drawn into since the start: one never drawn into is black. */
static int pageFilled[X3_PAGE_COUNT];
/* The frame in which each page was last drawn or copied into. */
static uint32_t pageDrawn[X3_PAGE_COUNT] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
                                            0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
/* The frame in which glow (not water reflections) was last drawn into X3_PAGE_WORK. */
static uint32_t pageGlowDrawn = 0xFFFFFFFFu;

static int page_is_native(int page) {
    return page == X3_PAGE_ECHO_WORK || page == X3_PAGE_ECHO_TEX;
}
/* The frame whose picture the slot of page 1 holds, and the last frame that read page 1. */
static uint32_t pageLastFlips = 0xFFFFFFFFu;
static uint32_t pageLastWanted = 0xFFFFFFFEu;

/*
 * PORT: page 1 is the picture of the logic frame before. The frames are counted in logic frames
 * (x3_frame_drawn_logic), and the last picture that a logic frame leaves is kept in a slot of its
 * own until the next logic frame begins to read, so that the draw runs between two logic frames
 * (x3_StepDrawRun) read the page that the logic frame read. At the original rate every frame is a
 * logic frame and the page is the frame before, as in the original.
 */
#define PAGE_LAST_NONE 0xFFFFFFFFu
static int pageLastNextSlot = X3_FRAME_CAPTURE_LAST_NEXT;
static uint32_t pageLastNextFlips = PAGE_LAST_NONE;
static uint32_t pageLastNextDrawn = PAGE_LAST_NONE;
/*
 * PORT: the logic frame whose page 1 is a stand-in (the frame as it was when an effect first read
 * it, with no picture of the logic frame before kept), and the frame drawn that took it.
 */
static uint32_t pageStandInFlips = PAGE_LAST_NONE;
static uint32_t pageStandInDrawn = PAGE_LAST_NONE;

static void page_last_take(uint32_t flips) {
    int slot;

    if (pageLastNextFlips == PAGE_LAST_NONE || pageLastNextFlips == flips) {
        return;
    }
    slot = pageSlots[X3_PAGE_LAST];
    pageSlots[X3_PAGE_LAST] = pageLastNextSlot;
    pageLastNextSlot = slot;
    pageLastFlips = pageLastNextFlips;
    pageLastNextFlips = PAGE_LAST_NONE;
}

int x3_pageOfBase(unsigned int base) {
    const XglRenderStateBlock *block = &x3_gRenderStateBlock;

    /* In the scaled mode the frame and the picture before share one page: the frame comes first, and
     * the picture before is the display page. */
    if (base == block->display_buffer_base) {
        return X3_PAGE_FRAME;
    }
    if (base == block->flip_base || base == block->dispfb_base) {
        return X3_PAGE_LAST;
    }
    if (base == block->work_buffer_base) {
        return X3_PAGE_WORK;
    }
    if (base == block->aux_page) {
        return X3_PAGE_AUX;
    }
    if (base == block->texture_base) {
        return X3_PAGE_TEXTURE;
    }
    if (base == block->aux_page2) {
        return X3_PAGE_AUX2;
    }
    return -1;
}

int x3_pageTexelWidth(unsigned int base) {
    const XglRenderStateBlock *block = &x3_gRenderStateBlock;

    if (block->scaledDisplayMode && base == block->dispfb_base && base != block->display_buffer_base) {
        return PAGE_SCALED_WIDTH;
    }
    return PAGE_WIDTH;
}

/* A new frame starts with the frame as the target. */
static void page_sync(void) {
    if (pageOpen != X3_PAGE_FRAME && pageOpenDrawn != x3_frame_drawn()) {
        pageOpen = X3_PAGE_FRAME;
    }
}

/* Draws a capture over the whole target as it is, colour and alpha, without touching depth or mask. */
static void page_show(ZrFrame *frame, int slot) {
    ZrState state;

    zr_state_default(&state);
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.depth_write = 0;
    state.texture_function = ZR_TFX_DECAL;
    state.texture_alpha = 1;
    zr_fx_draw_capture(frame, slot, &state, 0, 0x80808080u);
}

/* Blacks a spare page drawn into for the first time, as the original's memory read before anything
 * was drawn there. */
static void page_fill_black(ZrFrame *frame) {
    ZrState state;
    Zr2dVertex corners[2];

    zr_state_default(&state);
    state.depth_write = 0;
    state.anchor = ZR_ANCHOR_PICTURE;
    zr_2d_set_state(frame, &state);
    memset(corners, 0, sizeof(corners));
    corners[1].x = zr_frame_picture_width(frame) * 16;
    corners[1].y = PAGE_HEIGHT * 16;
    corners[0].q = corners[1].q = 1.0f;
    corners[0].fog = corners[1].fog = 255;
    zr_2d_sprite(frame, corners);
}

int x3_pageTarget(int page) {
    ZrFrame *frame = x3_frame_current();

    if (frame == 0 || page < 0 || page >= X3_PAGE_COUNT) {
        return 0;
    }
    page_sync();
    if (page == X3_PAGE_LAST) {
        static int reported;

        if (!reported) {
            reported = 1;
            zlog_write(zlog_channel("x3.draw"), ZLOG_WARN,
                       "a screen effect draws into the picture of the frame before, which is left out");
        }
        return 0;
    }
    if (page == pageOpen) {
        return 1;
    }
    /* PORT: page 0 read as a texture while another page is the target reads this copy. Every frame
     * that reads page 0 makes it again first, so it is left out when nothing of this frame reads it. */
    if (pageOpen == X3_PAGE_FRAME) {
        zr_target_capture_for_frame(frame, pageSlots[X3_PAGE_FRAME]);
    }
    /* PORT: the draws go into the page's slot (zr_target_page_begin) until page 0 is the target. */
    if (page == X3_PAGE_FRAME) {
        zr_target_page_end(frame);
    } else {
        if (page_is_native(page)) {
            zr_target_page_begin_native(frame, pageSlots[page]);
        } else {
            zr_target_page_begin(frame, pageSlots[page]);
        }
        if (!pageFilled[page]) {
            page_fill_black(frame);
            pageFilled[page] = 1;
        }
    }
    pageOpen = page;
    pageOpenDrawn = x3_frame_drawn();
    pageDrawn[page] = pageOpenDrawn;
    return 1;
}

int x3_pageDrawnThisFrame(int page) {
    if (page < 0 || page >= X3_PAGE_COUNT) {
        return 0;
    }
    return pageDrawn[page] == x3_frame_drawn();
}

void x3_pageMarkGlowDrawn(void) {
    pageGlowDrawn = x3_frame_drawn();
}

int x3_pageGlowDrawnThisFrame(void) {
    return pageGlowDrawn == x3_frame_drawn();
}

int x3_pageTexture(int page) {
    ZrFrame *frame = x3_frame_current();
    uint32_t flips;

    if (frame == 0 || page < 0 || page >= X3_PAGE_COUNT) {
        return -1;
    }
    page_sync();
    switch (page) {
    case X3_PAGE_FRAME:
        if (pageOpen == X3_PAGE_FRAME) {
            zr_target_capture(frame, pageSlots[X3_PAGE_FRAME]);
        }
        break;
    case X3_PAGE_LAST:
        flips = x3_frame_drawn_logic();
        page_last_take(flips);
        pageLastWanted = flips;
        if (pageLastFlips + 1 != flips && pageLastFlips != flips) {
            /* No picture of the frame before: the frame as it is stands in, as on the first frame of
             * an effect. */
            if (pageOpen != X3_PAGE_FRAME) {
                return pageSlots[X3_PAGE_FRAME];
            }
            zr_target_capture(frame, pageSlots[X3_PAGE_LAST]);
            pageLastFlips = flips;
            pageStandInFlips = flips;
            pageStandInDrawn = x3_frame_drawn();
        } else if (pageStandInFlips == flips && pageStandInDrawn != x3_frame_drawn()) {
            /* A later picture of a logic frame whose page is a stand-in takes the frame as it is now. */
            if (pageOpen != X3_PAGE_FRAME) {
                return pageSlots[X3_PAGE_FRAME];
            }
            zr_target_capture(frame, pageSlots[X3_PAGE_LAST]);
            pageStandInDrawn = x3_frame_drawn();
        }
        break;
    default:
        if (pageOpen == page) {
            /* The page the draws go into, read as a texture: a copy of it as it is now. */
            zr_target_capture(frame, X3_FRAME_CAPTURE_PAGE_COPY);
            return X3_FRAME_CAPTURE_PAGE_COPY;
        }
        break;
    }
    return pageSlots[page];
}

void x3_pageCopy(int fromPage, int toPage) {
    ZrFrame *frame = x3_frame_current();
    int slot;

    if (frame == 0) {
        return;
    }
    page_sync();
    if (fromPage == X3_PAGE_FRAME && pageOpen == X3_PAGE_FRAME && toPage != X3_PAGE_LAST &&
        toPage != X3_PAGE_FRAME && toPage >= 0 && toPage < X3_PAGE_COUNT) {
        /* The frame straight into the page's slot. */
        zr_target_capture(frame, pageSlots[toPage]);
        pageFilled[toPage] = 1;
        pageDrawn[toPage] = x3_frame_drawn();
        return;
    }
    slot = x3_pageTexture(fromPage);
    if (slot < 0 || !x3_pageTarget(toPage)) {
        return;
    }
    page_show(frame, slot);
}

void x3_pageDownsample(int fromPage, int toPage) {
    ZrFrame *frame = x3_frame_current();
    int fromSlot;

    if (frame == 0 || toPage < 0 || toPage >= X3_PAGE_COUNT || !page_is_native(toPage)) {
        return;
    }
    page_sync();
    fromSlot = x3_pageTexture(fromPage);
    if (fromSlot < 0) {
        return;
    }
    if (pageOpen == toPage) {
        x3_pageDone();
    }
    zr_target_downsample(frame, fromSlot, pageSlots[toPage]);
    pageFilled[toPage] = 1;
    pageDrawn[toPage] = x3_frame_drawn();
}

void x3_pageDone(void) {
    ZrFrame *frame = x3_frame_current();

    if (frame == 0) {
        return;
    }
    page_sync();
    if (pageOpen != X3_PAGE_FRAME) {
        x3_pageTarget(X3_PAGE_FRAME);
    }
}

void x3_pageKeepLast(void) {
    ZrFrame *frame = x3_frame_current();
    uint32_t flips = x3_frame_drawn_logic();
    uint32_t drawn = x3_frame_drawn();

    if (frame == 0) {
        return;
    }
    x3_pageDone();
    if (pageLastNextDrawn == drawn) {
        return;
    }
    /* Kept while an effect reads it: in this logic frame or the one before. A draw run keeps its
     * picture in place of the one before it in the same logic frame. */
    if (!x3_StepDrawRun && (pageLastWanted == flips || pageLastWanted + 1 == flips)) {
        page_last_take(flips);
        zr_target_capture(frame, pageLastNextSlot);
        pageLastNextFlips = flips;
        pageLastNextDrawn = drawn;
    } else if (x3_StepDrawRun && pageLastNextFlips == flips) {
        zr_target_capture(frame, pageLastNextSlot);
        pageLastNextDrawn = drawn;
    }
}

/* Whether the draws that follow keep their shapes on a wider picture (x3_pageRoundSet). */
static int pageRound;

void x3_pageRoundSet(int round) {
    pageRound = round;
}

void x3_pageVertex(Zr2dVertex *vertex, int x, int y, uint32_t z, uint32_t rgba, int u, int v, int texel_width) {
    memset(vertex, 0, sizeof(*vertex));
    vertex->x = x;
    vertex->y = y;
    vertex->z = z & 0xFFFFFFu;
    vertex->rgba = rgba;
    vertex->s = (float)u / (16.0f * (float)(texel_width > 0 ? texel_width : PAGE_WIDTH));
    vertex->t = (float)v / (16.0f * PAGE_HEIGHT);
    vertex->q = 1.0f;
    vertex->fog = 255;
    if (pageRound) {
        page_sync();
    }
    if (pageRound && pageOpen == X3_PAGE_FRAME) {
        /* PORT: the draws spread over a wider picture's width (ZR_ANCHOR_FILL) are enlarged as much
         * downwards and upwards about the middle of the picture, and the page is read at the same
         * place, so that their circles stay round. What goes beyond the top and the bottom is not seen. */
        const int width = x3_frame_picture_width();

        if (width > PAGE_WIDTH) {
            const double scale = (double)width / PAGE_WIDTH;
            const int64_t middle = (PAGE_HEIGHT / 2) * 16;

            vertex->y = (int32_t)(middle + (int64_t)((double)(y - middle) * scale));
            vertex->t = (float)(0.5 + ((double)vertex->t - 0.5) * scale);
        }
    }
}

/* The anchor of the pages' draws: ZR_ANCHOR_FILL unless a caller asks for another. */
static int pageAnchor = ZR_ANCHOR_FILL;

void x3_pageAnchorSet(int anchor) {
    pageAnchor = anchor;
}

void x3_pageState(ZrState *state, int slot, int textureAlpha, int linear) {
    zr_state_default(state);
    state->anchor = (uint8_t)pageAnchor;
    state->depth_write = 0;
    /* The rasteriser of the original computed the texture function and the factor of an added blend
     * in whole levels: chains of faint shifted copies sum as they did there only so. */
    state->integer_color = 1;
    /* At a higher internal resolution each pixel of the original stands for the same area of the
     * picture, so that copies, reductions and enlargements of the pages keep their place. */
    state->area_scaled = 1;
    if (slot >= 0) {
        state->texture.kind = ZR_TEXTURE_CAPTURE;
        state->texture.slot = (uint8_t)slot;
        state->texture_function = ZR_TFX_MODULATE;
        state->texture_alpha = textureAlpha != 0;
        state->filter_linear = linear != 0;
        state->clamp_u = 1;
        state->clamp_v = 1;
    }
}

int x3_pageDrawState(ZrState *state, int target, int texture, int textureAlpha, int linear) {
    int slot = -1;

    if (!x3_pageTarget(target)) {
        return 0;
    }
    if (texture >= 0) {
        slot = x3_pageTexture(texture);
        if (slot < 0) {
            return 0;
        }
    }
    x3_pageState(state, slot, textureAlpha, linear);
    return 1;
}

void x3_pageSprite(const ZrState *state, int x0, int y0, int x1, int y1, int u0, int v0, int u1, int v1, uint32_t z,
                   uint32_t rgba, int texel_width) {
    ZrFrame *frame = x3_frame_current();
    Zr2dVertex corners[2];

    if (frame == 0) {
        return;
    }
    zr_2d_set_state(frame, state);
    x3_pageVertex(&corners[0], x0, y0, z, rgba, u0, v0, texel_width);
    x3_pageVertex(&corners[1], x1, y1, z, rgba, u1, v1, texel_width);
    zr_2d_sprite(frame, corners);
}

void x3_pageDrawValues(X3PageDraw *draw, int target, int texture, int textureAlpha, int linear) {
    memset(draw, 0, sizeof(*draw));
    draw->target = target;
    draw->texture = texture;
    draw->textureAlpha = textureAlpha;
    draw->linear = linear;
    draw->texelWidth = PAGE_WIDTH;
    /* (Cs - Cs) * FIX + Cs: no blend. */
    draw->blend[0] = 0;
    draw->blend[1] = 0;
    draw->blend[2] = 2;
    draw->blend[3] = 0;
    draw->fixedAlpha = 0x80;
    draw->colorScale = 0x80;
    draw->colorMask = ZR_WRITE_ALL;
    draw->maskWrite = ZR_MASK_KEEP;
}

void x3_pageDrawBlend(X3PageDraw *draw, int a, int b, int c, int d, int fix) {
    draw->colorScale = 0x80;
    if (a == 0 && b == 2 && c == 2 && d == 2) {
        /* Cs * FIX: no blend, the vertex colour scaled. */
        draw->colorScale = fix & 0xFF;
        a = 0;
        b = 0;
        d = 0;
    }
    draw->blend[0] = a;
    draw->blend[1] = b;
    draw->blend[2] = c;
    draw->blend[3] = d;
    draw->fixedAlpha = fix & 0xFF;
}

void x3_pageDrawBlendMode(X3PageDraw *draw, int mode, int fix) {
    /* C: the constant for modes 0 to 3, the destination alpha for 4 to 7. */
    int c = mode >= 4 && mode <= 7 ? 1 : 2;

    switch (mode & 3) {
    case 1: x3_pageDrawBlend(draw, 0, 2, c, 1, fix); break;
    case 2: x3_pageDrawBlend(draw, 2, 0, c, 1, fix); break;
    case 3: x3_pageDrawBlend(draw, 0, 2, c, 2, fix); break;
    default: x3_pageDrawBlend(draw, 0, 1, c, 1, fix); break;
    }
    if (mode < 0 || mode > 7) {
        x3_pageDrawBlend(draw, 0, 1, 2, 1, fix);
    }
}

void x3_pageDrawScissor(X3PageDraw *draw, int x0, int x1, int y0, int y1) {
    draw->scissorOn = 1;
    draw->scissor[0] = x0;
    draw->scissor[1] = x1;
    draw->scissor[2] = y0;
    draw->scissor[3] = y1;
}

void x3_pageDrawClamp(X3PageDraw *draw, int umin, int umax, int vmin, int vmax) {
    draw->clampOn = 1;
    draw->clamp[0] = umin;
    draw->clamp[1] = umax;
    draw->clamp[2] = vmin;
    draw->clamp[3] = vmax;
}

int x3_pageDrawBegin(const X3PageDraw *draw, ZrState *state) {
    if (!x3_pageDrawState(state, draw->target, draw->texture, draw->textureAlpha, draw->linear)) {
        return 0;
    }
    x3_draw_blend(state, draw->blend[0], draw->blend[1], draw->blend[2], draw->blend[3], draw->fixedAlpha);
    x3_draw_test_word(state, draw->test);
    state->depth_write = 0;
    state->color_mask = (uint8_t)draw->colorMask;
    state->mask_write = (uint8_t)((draw->fba && (draw->colorMask & ZR_WRITE_A)) ? ZR_MASK_SET : draw->maskWrite);
    state->luma_weights[0] = draw->lumaWeights[0];
    state->luma_weights[1] = draw->lumaWeights[1];
    state->luma_weights[2] = draw->lumaWeights[2];
    if (draw->scissorOn) {
        x3_draw_scissor(state, draw->scissor[0], draw->scissor[1], draw->scissor[2], draw->scissor[3]);
    }
    return 1;
}

/* The vertex colour of a draw: red, green and blue scaled by colorScale over 128 and held at 255. */
static uint32_t page_draw_rgba(const X3PageDraw *draw, uint32_t rgba) {
    uint32_t out = rgba & 0xFF000000u;
    int shift;

    if (draw->colorScale == 0x80) {
        return rgba;
    }
    for (shift = 0; shift < 24; shift += 8) {
        uint32_t channel = (((rgba >> shift) & 0xFFu) * (uint32_t)draw->colorScale) >> 7;

        out |= (channel > 0xFFu ? 0xFFu : channel) << shift;
    }
    return out;
}

/* One piece of a sprite, corners in sixteenths of a pixel of the picture. */
static void page_draw_piece(const X3PageDraw *draw, const ZrState *state, int x0, int y0, int x1, int y1, int u0,
                            int v0, int u1, int v1, uint32_t z, uint32_t rgba) {
    if (x1 == x0 || y1 == y0) {
        return;
    }
    x3_pageSprite(state, x0, y0, x1, y1, u0, v0, u1, v1, z, page_draw_rgba(draw, rgba), draw->texelWidth);
}

/* The parts of a sprite's span [p0, p1] whose texture place (linear from t0 to t1) lies below lo,
 * between lo and hi, and above hi: the corners of the three parts in out[4] and the texture places
 * at their ends in place[4], the outer parts held at the bound. */
static void page_clamp_split(int p0, int p1, int t0, int t1, int lo, int hi, int out[4], int place[4]) {
    double scale = p1 != p0 ? (double)(t1 - t0) / (double)(p1 - p0) : 0.0;
    int a = p0;
    int b = p1;
    int tlo;
    int thi;

    if (scale != 0.0) {
        double crossLo = p0 + (lo - t0) / scale;
        double crossHi = p0 + (hi - t0) / scale;
        double first = scale > 0.0 ? crossLo : crossHi;
        double last = scale > 0.0 ? crossHi : crossLo;

        /* p0 <= p1 here: the caller leaves mirrored sprites whole. */
        a = first > p0 ? (first < p1 ? (int)first : p1) : p0;
        b = last < p1 ? (last > p0 ? (int)last : p0) : p1;
    }
    if (b < a) {
        b = a;
    }
    tlo = t0 + (int)((a - p0) * scale);
    thi = t0 + (int)((b - p0) * scale);
    tlo = tlo < lo ? lo : tlo > hi ? hi : tlo;
    thi = thi < lo ? lo : thi > hi ? hi : thi;
    out[0] = p0;
    out[1] = a;
    out[2] = b;
    out[3] = p1;
    place[0] = t0 < lo ? lo : t0 > hi ? hi : t0;
    place[1] = tlo;
    place[2] = thi;
    place[3] = t1 < lo ? lo : t1 > hi ? hi : t1;
}

void x3_pageDrawSprite(const X3PageDraw *draw, int x0, int y0, int x1, int y1, int u0, int v0, int u1, int v1,
                       uint32_t z, uint32_t rgba) {
    ZrState state;
    int xs[4];
    int us[4];
    int ys[4];
    int vs[4];
    int i;
    int j;

    if (!x3_pageDrawBegin(draw, &state)) {
        return;
    }
    x0 = X3_DRAW_X(x0);
    x1 = X3_DRAW_X(x1);
    y0 = X3_DRAW_Y(y0);
    y1 = X3_DRAW_Y(y1);
    if (!draw->clampOn || draw->texture < 0 || x1 < x0 || y1 < y0) {
        page_draw_piece(draw, &state, x0, y0, x1, y1, u0, v0, u1, v1, z, rgba);
        return;
    }
    /* The region in sixteenths of a texel: bilinear reads hold the edge texel from its middle on,
     * nearest reads from its far side. */
    if (draw->linear) {
        page_clamp_split(x0, x1, u0, u1, draw->clamp[0] * 16 + 8, draw->clamp[1] * 16 + 8, xs, us);
        page_clamp_split(y0, y1, v0, v1, draw->clamp[2] * 16 + 8, draw->clamp[3] * 16 + 8, ys, vs);
    } else {
        page_clamp_split(x0, x1, u0, u1, draw->clamp[0] * 16, draw->clamp[1] * 16 + 15, xs, us);
        page_clamp_split(y0, y1, v0, v1, draw->clamp[2] * 16, draw->clamp[3] * 16 + 15, ys, vs);
    }
    for (j = 0; j < 3; j++) {
        for (i = 0; i < 3; i++) {
            page_draw_piece(draw, &state, xs[i], ys[j], xs[i + 1], ys[j + 1], us[i], vs[j], us[i + 1], vs[j + 1], z,
                            rgba);
        }
    }
}

void x3_pageDrawFill(const X3PageDraw *draw, int x0, int y0, int x1, int y1, uint32_t z, uint32_t rgba) {
    X3PageDraw fill = *draw;

    fill.texture = -1;
    fill.clampOn = 0;
    if (fill.fba) {
        rgba |= 0x80000000u;
    }
    x3_pageDrawSprite(&fill, x0, y0, x1, y1, 0, 0, 0, 0, z, rgba);
}

void x3_pageDrawPrimitivesState(const X3PageDraw *draw, const ZrState *state, int kind, const X3DrawVertex *vertices,
                                int count) {
    /* A batch of scaled/rounded vertices: whole sprites, lines and triangles (a multiple of 2 and 3,
     * large enough for the 510-vertex ripple strips and 502-vertex radial blur fans). */
    enum { SCALED_BATCH = 516 };
    X3DrawVertex scaled[SCALED_BATCH];
    int width = draw->texture >= 0 ? draw->texelWidth : 0;
    int height = draw->texture >= 0 ? PAGE_HEIGHT : 0;
    int pictureWidth;
    int round;
    double roundScale = 1.0;
    int start;
    int part;
    int i;

    if (count <= 0) {
        return;
    }
    pictureWidth = x3_frame_picture_width();
    round = pageRound && draw->target == X3_PAGE_FRAME && pictureWidth > PAGE_WIDTH;
    if (draw->colorScale == 0x80 && !round) {
        x3_draw_primitives(state, kind, vertices, count, width, height);
        return;
    }
    if (round) {
        roundScale = (double)pictureWidth / PAGE_WIDTH;
    }
    if ((kind == X3_DRAW_TRIANGLE_STRIP || kind == X3_DRAW_TRIANGLE_FAN || kind == X3_DRAW_LINE_STRIP) &&
        count > SCALED_BATCH) {
        static int reported;

        if (!reported) {
            reported = 1;
            zlog_write(zlog_channel("x3.draw"), ZLOG_WARN, "a scaled strip of %d vertices is cut", count);
        }
        count = SCALED_BATCH;
    }
    for (start = 0; start < count; start += part) {
        part = count - start < SCALED_BATCH ? count - start : SCALED_BATCH;
        for (i = 0; i < part; i++) {
            scaled[i] = vertices[start + i];
            if (draw->colorScale != 0x80) {
                scaled[i].rgba = page_draw_rgba(draw, scaled[i].rgba);
            }
            if (round) {
                const int64_t middle = (PAGE_HEIGHT / 2) * 16;

                scaled[i].y = (int32_t)(middle + (int64_t)((double)(scaled[i].y - middle) * roundScale));
                if (draw->texture >= 0) {
                    scaled[i].v = (int32_t)(middle + (int64_t)((double)(scaled[i].v - middle) * roundScale));
                }
            }
        }
        x3_draw_primitives(state, kind, scaled, part, width, height);
    }
}

void x3_pageDrawPrimitives(const X3PageDraw *draw, int kind, const X3DrawVertex *vertices, int count) {
    ZrState state;

    if (count <= 0 || !x3_pageDrawBegin(draw, &state)) {
        return;
    }
    x3_pageDrawPrimitivesState(draw, &state, kind, vertices, count);
}
