#include "common.h"
#include <stdlib.h>
#include <string.h>
#include "main/Packet.h"
#include "main/xgl_pad.h"
#include "main/xgl_2.h"
#include "main/xgl_render.h"
#include "main/xgl_thread.h"
#include "main/step_loop.h"
#include "main/filter.h"
#include "x3_draw.h"
#include "x3_frame.h"
#include "x3_freecam.h"
#include "x3_page.h"
#include "zohar/zdbg_freecam.h"
#include "zohar/zlog.h"
#include "main/sefGeometry.h"
#include "vu0_macro.h"
#include <stdint.h>

typedef int s32;

typedef long long s64;

/*
 * PORT: the screen filters.
 *
 * The original built a list of drawing registers for each step of a filter in the scratchpad and sent it with the
 * frame's packet. Here every step draws at once into the frame being built through the pages of x3_page.h: a page is
 * named by its base in the render state block as the original named it, and x3_pageOfBase finds the page. Each draw
 * carries its whole state (X3PageDraw): the original's registers that an earlier list left set (the scissor of the
 * dispatcher, the test, the clamp) are named at each draw from their values at that point of the frame. Vertex places
 * are the original's register words (sixteenths of a pixel with the drawing origin added), texture places sixteenths
 * of a texel of the page, as in x3_draw.h. Pages are as wide as the picture, and the draws cover a wider picture whole
 * (ZR_ANCHOR_FILL).
 */

typedef struct DrawEnvRecord {
    s32 workBase;
    s32 frameBase;
    s32 red;
    s32 green;
    s32 blue;
    s32 blendFix;  /* +0x14: the constant of the blend */
    s32 blendMode; /* +0x18: 0 to 7, picks the blend equation */
    s32 sourceRect[4];
    s32 destinationRect[4];
    s32 textureBlockWidth; /* +0x3C: width of the source page in units of 64 pixels */
    s32 frameBlockWidth;   /* +0x40: width of the target page in units of 64 pixels */
    s32 texturePsm;        /* +0x44: pixel format of the source */
    s32 framePsm;          /* +0x48: pixel format of the target */
    s32 unk4C;
    s64 zbuf;  /* the original's depth buffer word: depth writes masked */
    s64 test;  /* the original's test word */
    s64 clamp; /* the original's clamp word */
    union {
        u64 all;
        s32 pageOffset;
        struct {
            s32 z;
            s32 bits;
        } word;
    } flags; /* +0x68 */
} DrawEnvRecord;

/* The single draw environment record every filter and area sender fills before sending it. */
static struct DrawEnvRecord gDrawArea;

/* PORT: standard-C floor division by 32 for continuous wave scroll deltas across wraparound, and
 * per-slot fade staying state for modes 3/5 (PREV/POST FADE) after reaching length. */
static s32 filterFloorDiv32(s32 value) {
    return value >= 0 ? (value >> 5) : -(((-value) + 31) >> 5);
}

static int gFilterFadeStaying;

/* Returns the draw environment record gDrawArea. */
struct DrawEnvRecord *x3_drawEnvGetRecord(void) {
    return &gDrawArea;
}

#define DRAW_FLAG_EDGES (0xFULL << 32) /* bits 32..35: redraw an edge line */
#define DRAW_FLAG_EDGE(edge) (1ULL << (32 + (edge)))
#define DRAW_FLAG_INSETS (0xFULL << 40) /* bits 40..43: shrink the source rectangle */
#define DRAW_FLAG_INSET(edge) (1ULL << (40 + (edge)))
#define DRAW_FLAG_COLOR (1ULL << 48) /* use the record's own colour */
/* The drawing origin less the pixel centre bias, in sixteenths: a pixel x is at (x << 4) + DRAW_VERTEX_ORIGIN_X. */
#define DRAW_VERTEX_ORIGIN_X 0x6FF8
#define DRAW_VERTEX_ORIGIN_Y 0x71F7
/* A pixel place as a vertex word. */
#define DRAW_X(x) (((x) << 4) + DRAW_VERTEX_ORIGIN_X)
#define DRAW_Y(y) (((y) << 4) + DRAW_VERTEX_ORIGIN_Y)
/* The vertex colour that leaves a texel as it is. */
#define DRAW_RGBA_NEUTRAL 0x80808080u
/* The test words: depth test on and passing always, greater or equal, greater. */
#define DRAW_TEST_ALWAYS 0x30000u
#define DRAW_TEST_GEQUAL 0x50000u
#define DRAW_TEST_GREATER 0x70000u
/* The width of a full page and of the scaled mode's display page, in texels. */
#define DRAW_PAGE_WIDTH 512
#define DRAW_SCALED_WIDTH 640

DrawEnvRecord *x3_drawEnvGetRecord(void);
void x3_drawEnvSendRecordPacket(void);

/* The scissor of the filters: the camera window the dispatcher sets before each filter (drawEnvSetCameraScissor), or
 * the whole picture (xglPacketSendFixedHeader). x0, x1, y0, y1 inclusive. The original kept it in the scissor
 * register between its lists. */
static s32 filterScissor[4] = {0, DRAW_PAGE_WIDTH - 1, 0, 447};

/* A filter's draw from the page at textureBase (-1 for none) into the page at targetBase, in the filters' scissor,
 * bilinear, no blend, no tests, everything written. */
static void filterDrawValues(X3PageDraw *draw, s32 targetBase, s32 textureBase, s32 textureAlpha) {
    x3_pageDrawValues(draw, x3_pageOfBase((unsigned int)targetBase),
                      textureBase < 0 ? -1 : x3_pageOfBase((unsigned int)textureBase), textureAlpha, 1);
    if (textureBase >= 0) {
        draw->texelWidth = x3_pageTexelWidth((unsigned int)textureBase);
    }
    x3_pageDrawScissor(draw, filterScissor[0], filterScissor[1], filterScissor[2], filterScissor[3]);
}

/* The region clamp of a clamp word (mode 2 on both axes), as the original's clamp register held it. */
static void filterDrawClampWord(X3PageDraw *draw, u64 clamp) {
    if ((clamp & 3) == 2 && ((clamp >> 2) & 3) == 2) {
        x3_pageDrawClamp(draw, (s32)((clamp >> 4) & 0x3FF), (s32)((clamp >> 14) & 0x3FF), (s32)((clamp >> 24) & 0x3FF),
                         (s32)((clamp >> 34) & 0x3FF));
    }
}

/* Draws the copy of the draw environment record: the rectangle sourceRect of the page workBase into the rectangle
 * destinationRect of the page frameBase with the record's blend, colour channels only (the target's alpha is kept),
 * bilinear, at depth flags.word.z. First the one-pixel edge lines of the flagged edges (DRAW_FLAG_EDGES) or the inset
 * source rectangle (DRAW_FLAG_INSETS). The flag bits are cleared. */
void x3_drawEnvSendRecordPacket(void) {
    DrawEnvRecord *drawRecord;
    X3PageDraw draw;
    u32 rgba;
    s32 z;

    drawRecord = x3_drawEnvGetRecord();
    z = drawRecord->flags.word.z;
    filterDrawValues(&draw, drawRecord->frameBase, drawRecord->workBase, 1);
    draw.texelWidth = drawRecord->textureBlockWidth * 64 == DRAW_SCALED_WIDTH ? DRAW_SCALED_WIDTH : DRAW_PAGE_WIDTH;
    draw.test = (u32)drawRecord->test;
    draw.colorMask = ZR_WRITE_RGB;
    filterDrawClampWord(&draw, (u64)drawRecord->clamp);
    x3_pageDrawBlendMode(&draw, drawRecord->blendMode, drawRecord->blendFix);
    if (drawRecord->flags.all & DRAW_FLAG_COLOR) {
        rgba = (u32)(drawRecord->red & 0xFF) | ((u32)(drawRecord->green & 0xFF) << 8) |
               ((u32)(drawRecord->blue & 0xFF) << 16) | 0x80000000u;
    } else {
        rgba = DRAW_RGBA_NEUTRAL;
    }
    /* PORT: on the original hardware DRAW_FLAG_EDGES drew four one-pixel edge lines and shrank destinationRect by one
     * pixel on each flagged side to prevent bilinear sampling across adjacent 256-wide VRAM pages. On a wide picture
     * (e.g. 21:9) shrinking destinationRect scales the one-pixel inset horizontally, leaving unwritten gaps between
     * the edge lines and the body sprite that DRAW_FLAG_INSETS then samples as non-black side strips. Drawing the full
     * un-shrunk destinationRect overwrites every pixel cleanly at all aspect ratios and internal resolutions. */
    if (!(drawRecord->flags.all & DRAW_FLAG_EDGES) && (drawRecord->flags.all & DRAW_FLAG_INSETS)) {
        if (drawRecord->flags.all & DRAW_FLAG_INSET(0)) {
            drawRecord->sourceRect[1]++;
        }
        if (drawRecord->flags.all & DRAW_FLAG_INSET(1)) {
            drawRecord->sourceRect[3]--;
        }
        if (drawRecord->flags.all & DRAW_FLAG_INSET(2)) {
            drawRecord->sourceRect[0]++;
        }
        if (drawRecord->flags.all & DRAW_FLAG_INSET(3)) {
            drawRecord->sourceRect[2]--;
        }
    }
    x3_pageDrawSprite(&draw, DRAW_X(drawRecord->destinationRect[0]), DRAW_Y(drawRecord->destinationRect[1]),
                      DRAW_X(drawRecord->destinationRect[2]), DRAW_Y(drawRecord->destinationRect[3]),
                      drawRecord->sourceRect[0] * 16, drawRecord->sourceRect[1] * 16, drawRecord->sourceRect[2] * 16,
                      drawRecord->sourceRect[3] * 16, (u32)z, rgba);
    x3_pageDone();
    drawRecord->flags.word.bits = 0;
}

/* PORT: the original read the page numbers through a view of the render state block of its own. The members of
 * XglRenderStateBlock are named here: depthBase is zbuf_base, displayPage dispfb_base, workBase work_buffer_base, unk10
 * aux_page, spareBase texture_base, unk14 aux_page2, drawBase display_buffer_base and largeBase flip_base. */
extern XglRenderStateBlock x3_gRenderStateBlock;
#define RENDER_PAGES x3_gRenderStateBlock

void x3_drawEnvSendLargeArea();

/* Draw area: work page = display page, frame page = work page, 8x8 blocks, no edge or inset flags. */
void x3_drawEnvSendLargeArea(void) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = x3_gRenderStateBlock.display_buffer_base;
    drawRecord->frameBase = x3_gRenderStateBlock.work_buffer_base;
    drawRecord->textureBlockWidth = 8;
    drawRecord->frameBlockWidth = 8;
    drawRecord->texturePsm = 0;
    drawRecord->framePsm = 0;
    x3_drawEnvSendRecordPacket();
}

void x3_drawEnvSendHalfDrawArea();

/* Draw area for the half draw: work = display, frame = unk10 page, 8x4 blocks, edge flags. */
void x3_drawEnvSendHalfDrawArea(void) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = x3_gRenderStateBlock.display_buffer_base;
    drawRecord->frameBase = x3_gRenderStateBlock.aux_page;
    drawRecord->textureBlockWidth = 8;
    drawRecord->frameBlockWidth = 4;
    drawRecord->texturePsm = 0;
    drawRecord->framePsm = 0;
    drawRecord->flags.all |= DRAW_FLAG_EDGES;
    x3_drawEnvSendRecordPacket();
}

s32 x3_xglRenderScaledModeIsOn();
void x3_drawEnvSetFieldArea(void);

/* Draw area for the field: in the scaled display mode the 640-wide display page (10 blocks wide), otherwise the large
 * page. */
void x3_drawEnvSetFieldArea(void) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    if (x3_xglRenderScaledModeIsOn()) {
        drawRecord->textureBlockWidth = 10;
        drawRecord->texturePsm = 2;
        drawRecord->workBase = x3_gRenderStateBlock.dispfb_base;
    } else {
        drawRecord->textureBlockWidth = 8;
        drawRecord->texturePsm = 0;
        drawRecord->workBase = x3_gRenderStateBlock.flip_base;
    }
    drawRecord->frameBlockWidth = 8;
    drawRecord->framePsm = 0;
    drawRecord->frameBase = x3_gRenderStateBlock.work_buffer_base;
    x3_drawEnvSendRecordPacket();
}

void x3_drawEnvSendWorkFrameArea();

/* Draw area: work = work page, frame = frame page, 8x4 blocks, edge flags. */
void x3_drawEnvSendWorkFrameArea(void) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = x3_gRenderStateBlock.work_buffer_base;
    drawRecord->frameBase = x3_gRenderStateBlock.texture_base;
    drawRecord->textureBlockWidth = 8;
    drawRecord->frameBlockWidth = 4;
    drawRecord->texturePsm = 0;
    drawRecord->framePsm = 0;
    drawRecord->flags.all |= DRAW_FLAG_EDGES;
    x3_drawEnvSendRecordPacket();
}

void x3_drawEnvSendHalfDrawLastArea();

/* Draw area for the last half draw: work = work, frame = unk14 page, 8x4, edge flags. */
void x3_drawEnvSendHalfDrawLastArea(void) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = x3_gRenderStateBlock.work_buffer_base;
    drawRecord->frameBase = x3_gRenderStateBlock.aux_page2;
    drawRecord->textureBlockWidth = 8;
    drawRecord->frameBlockWidth = 4;
    drawRecord->texturePsm = 0;
    drawRecord->framePsm = 0;
    drawRecord->flags.all |= DRAW_FLAG_EDGES;
    x3_drawEnvSendRecordPacket();
}

/* Draw area: work = work page, frame = unk10 page, 8x4 blocks, edge flags. */
void x3_drawEnvSendWorkFrameEdges(void) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = x3_gRenderStateBlock.work_buffer_base;
    drawRecord->frameBase = x3_gRenderStateBlock.aux_page;
    drawRecord->textureBlockWidth = 8;
    drawRecord->frameBlockWidth = 4;
    drawRecord->texturePsm = 0;
    drawRecord->framePsm = 0;
    drawRecord->flags.all |= DRAW_FLAG_EDGES;
    x3_drawEnvSendRecordPacket();
}

/* Draw area: work = work page, frame = display page, 8x8 blocks, no flags. */
void x3_drawEnvSendWorkDisplayArea(void) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = x3_gRenderStateBlock.work_buffer_base;
    drawRecord->frameBase = x3_gRenderStateBlock.display_buffer_base;
    drawRecord->textureBlockWidth = 8;
    drawRecord->frameBlockWidth = 8;
    drawRecord->texturePsm = 0;
    drawRecord->framePsm = 0;
    x3_drawEnvSendRecordPacket();
}

/* Draw area: work = unk14 page, frame = frame page, 4x4 blocks, no flags. */
void x3_drawEnvSendSecondaryFrameArea(void) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = x3_gRenderStateBlock.aux_page2;
    drawRecord->frameBase = x3_gRenderStateBlock.texture_base;
    drawRecord->textureBlockWidth = 4;
    drawRecord->frameBlockWidth = 4;
    drawRecord->texturePsm = 0;
    drawRecord->framePsm = 0;
    x3_drawEnvSendRecordPacket();
}

/* Draw area: work = unk14 page, frame = display page, 4x8 blocks, inset flags. */
void x3_drawEnvSendSecondaryDisplayInsets(void) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = x3_gRenderStateBlock.aux_page2;
    drawRecord->frameBase = x3_gRenderStateBlock.display_buffer_base;
    drawRecord->textureBlockWidth = 4;
    drawRecord->frameBlockWidth = 8;
    drawRecord->texturePsm = 0;
    drawRecord->framePsm = 0;
    drawRecord->flags.all |= DRAW_FLAG_INSETS;
    x3_drawEnvSendRecordPacket();
}

void x3_drawEnvSendHalfDisplayArea();

/* Draw area: work = unk10 page, frame = display page, 4x8 blocks, inset flags. */
void x3_drawEnvSendHalfDisplayArea(void) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = x3_gRenderStateBlock.aux_page;
    drawRecord->frameBase = x3_gRenderStateBlock.display_buffer_base;
    drawRecord->textureBlockWidth = 4;
    drawRecord->frameBlockWidth = 8;
    drawRecord->texturePsm = 0;
    drawRecord->framePsm = 0;
    drawRecord->flags.all |= DRAW_FLAG_INSETS;
    x3_drawEnvSendRecordPacket();
}

void x3_drawEnvSendHalfDisplayNextArea();

/* Draw area: work = unk10 page, frame = work page, 4x8 blocks, inset flags. */
void x3_drawEnvSendHalfDisplayNextArea(void) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = x3_gRenderStateBlock.aux_page;
    drawRecord->frameBase = x3_gRenderStateBlock.work_buffer_base;
    drawRecord->textureBlockWidth = 4;
    drawRecord->frameBlockWidth = 8;
    drawRecord->texturePsm = 0;
    drawRecord->framePsm = 0;
    drawRecord->flags.all |= DRAW_FLAG_INSETS;
    x3_drawEnvSendRecordPacket();
}

/* Draw area: work = unk10 page, frame = frame page, 4x4 blocks, no flags. */
void x3_drawEnvSendPrimaryFrameArea(void) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = x3_gRenderStateBlock.aux_page;
    drawRecord->frameBase = x3_gRenderStateBlock.texture_base;
    drawRecord->textureBlockWidth = 4;
    drawRecord->frameBlockWidth = 4;
    drawRecord->texturePsm = 0;
    drawRecord->framePsm = 0;
    x3_drawEnvSendRecordPacket();
}

/* Draw area: work = frame page, frame = work page, 4x8 blocks, inset flags. */
void x3_drawEnvSendFrameWorkInsetArea(void) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = x3_gRenderStateBlock.texture_base;
    drawRecord->frameBase = x3_gRenderStateBlock.work_buffer_base;
    drawRecord->textureBlockWidth = 4;
    drawRecord->frameBlockWidth = 8;
    drawRecord->texturePsm = 0;
    drawRecord->framePsm = 0;
    drawRecord->flags.all |= DRAW_FLAG_INSETS;
    x3_drawEnvSendRecordPacket();
}

/* Draw area: work = frame page, frame = display page, 4x8 blocks, inset flags. */
void x3_drawEnvSendFrameDisplayInsetArea(void) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = x3_gRenderStateBlock.texture_base;
    drawRecord->frameBase = x3_gRenderStateBlock.display_buffer_base;
    drawRecord->textureBlockWidth = 4;
    drawRecord->frameBlockWidth = 8;
    drawRecord->texturePsm = 0;
    drawRecord->framePsm = 0;
    drawRecord->flags.all |= DRAW_FLAG_INSETS;
    x3_drawEnvSendRecordPacket();
}

/* Large window (512x448) and the default draw area drawEnvSendLargeArea. */
void x3_drawEnvSetLarge(void) {
    x3_drawAreaSetWindow(0x80, 3, 0, 0, 0x200, 0x1C0, 0, 0, 0x200, 0x1C0);
    x3_drawEnvSendLargeArea();
}

/* Half-draw window (256x224) and the half-draw area drawEnvSendHalfDrawArea. */
void x3_drawEnvSetHalfDraw(void) {
    x3_drawAreaSetWindow(0x80, 3, 0, 0, 0x200, 0x1C0, 0, 0, 0x100, 0xE0);
    x3_drawEnvSendHalfDrawArea();
}

/* Field window: 640 wide in the scaled display mode, else 512; 447 high. Then drawEnvSetFieldArea(). */
void x3_drawEnvSetField(void) {
    if (x3_xglRenderScaledModeIsOn() != 0) {
        x3_drawAreaSetWindow(0x80, 3, 0, 0, 0x280, 0x1BF, 0, 0, 0x200, 0x1BF);
    } else {
        x3_drawAreaSetWindow(0x80, 3, 0, 0, 0x200, 0x1BF, 0, 0, 0x200, 0x1BF);
    }
    x3_drawEnvSetFieldArea();
}

/* Half-display window (256x224) and the area drawEnvSendHalfDisplayArea. */
void x3_drawEnvSetHalfDisplay(void) {
    x3_drawAreaSetWindow(0x80, 3, 0, 0, 0x100, 0xE0, 0, 0, 0x200, 0x1C0);
    x3_drawEnvSendHalfDisplayArea();
}

/* Half-display window (256x224) and the area drawEnvSendHalfDisplayNextArea. */
void x3_drawEnvSetHalfDisplayNext(void) {
    x3_drawAreaSetWindow(0x80, 3, 0, 0, 0x100, 0xE0, 0, 0, 0x200, 0x1C0);
    x3_drawEnvSendHalfDisplayNextArea();
}

/* Window pair 512x448 / 256x224, then the area drawEnvSendWorkFrameArea. */
void x3_drawEnvSetHalfDrawNext(void) {
    x3_drawAreaSetWindow(0x80, 3, 0, 0, 0x200, 0x1C0, 0, 0, 0x100, 0xE0);
    x3_drawEnvSendWorkFrameArea();
}

/* Window pair 512x448 / 256x224, then the area drawEnvSendHalfDrawLastArea (last half draw). */
void x3_drawEnvSetHalfDrawLast(void) {
    x3_drawAreaSetWindow(0x80, 3, 0, 0, 0x200, 0x1C0, 0, 0, 0x100, 0xE0);
    x3_drawEnvSendHalfDrawLastArea();
}

/* Same window pair and area drawEnvSendHalfDrawLastArea as drawEnvSetHalfDrawLast, for a repeated half draw. */
void x3_drawEnvSetHalfDrawRepeat(void) {
    x3_drawAreaSetWindow(0x80, 3, 0, 0, 0x200, 0x1C0, 0, 0, 0x100, 0xE0);
    x3_drawEnvSendHalfDrawLastArea();
}

/* A fill of the rectangle (startX,startY)-(endX,endY) of a page in pixels, with the filters' scissor, the depth test
 * "always" and the alpha channel alone written (the original's frame mask kept red, green and blue). */
static void drawRectOnPageValues(X3PageDraw *draw, s32 pageId) {
    filterDrawValues(draw, pageId, -1, 0);
    draw->test = DRAW_TEST_ALWAYS;
    draw->colorMask = ZR_WRITE_A;
}

/* Writes alpha into the alpha channel of the rectangle (startX,startY)-(endX,endY) of a page. PORT: the mask of the
 * render services takes the top bit of the alpha written. */
void x3_drawRectOnPage(s32 pageId, s32 alpha, s32 startX, s32 startY, s32 endX, s32 endY) {
    X3PageDraw draw;

    drawRectOnPageValues(&draw, pageId);
    draw.maskWrite = ZR_MASK_FROM_ALPHA;
    x3_pageDrawFill(&draw, DRAW_X(startX), DRAW_Y(startY), DRAW_X(endX), DRAW_Y(endY), 0, (u32)alpha << 24);
    x3_pageDone();
}

/* Writes alpha 0 into the rectangle (startX,startY)-(endX,endY) of a page (the mask cleared). */
void x3_drawRectOnPageNoFba(s32 pageId, s32 startX, s32 startY, s32 endX, s32 endY) {
    X3PageDraw draw;

    drawRectOnPageValues(&draw, pageId);
    draw.maskWrite = ZR_MASK_CLEAR;
    x3_pageDrawFill(&draw, DRAW_X(startX), DRAW_Y(startY), DRAW_X(endX), DRAW_Y(endY), 0, 0);
    x3_pageDone();
}

/* Writes alpha 0 with the top bit forced, 0x80, into the rectangle (startX,startY)-(endX,endY) of a page (the mask
 * set). */
void x3_drawRectOnPageFba(s32 pageId, s32 startX, s32 startY, s32 endX, s32 endY) {
    X3PageDraw draw;

    drawRectOnPageValues(&draw, pageId);
    draw.fba = 1;
    x3_pageDrawFill(&draw, DRAW_X(startX), DRAW_Y(startY), DRAW_X(endX), DRAW_Y(endY), 0, 0);
    x3_pageDone();
}

/* Writes alpha 0x80 (the forced top bit) into the pixels of the rectangle (startX,startY)-(endX,endY) of a page whose
 * depth lies behind depth (the depth test "greater"). */
void x3_drawRectOnPageDepth(s32 pageId, s32 depth, s32 startX, s32 startY, s32 endX, s32 endY) {
    X3PageDraw draw;

    drawRectOnPageValues(&draw, pageId);
    draw.test = DRAW_TEST_GREATER;
    draw.fba = 1;
    x3_pageDrawFill(&draw, DRAW_X(startX), DRAW_Y(startY), DRAW_X(endX), DRAW_Y(endY), (u32)depth, 0);
    x3_pageDone();
}

/* Fills the rectangle (startX,startY)-(endX,endY) of a page with colour (0xRRGGBB), its alpha kept. */
void x3_drawRectOnPageColour(s32 pageId, u32 color, s32 startX, s32 startY, s32 endX, s32 endY) {
    X3PageDraw draw;
    u32 rgba;

    rgba = ((color >> 16) & 0xFF) | (color & 0xFF00) | ((color & 0xFF) << 16);
    filterDrawValues(&draw, pageId, -1, 0);
    draw.test = DRAW_TEST_ALWAYS;
    draw.colorMask = ZR_WRITE_RGB;
    x3_pageDrawFill(&draw, DRAW_X(startX), DRAW_Y(startY), DRAW_X(endX), DRAW_Y(endY), 0, rgba);
    x3_pageDone();
}

typedef struct XglObject {
    s32 unk00;
    s32 depth;       /* +0x04: z of every vertex */
    s32 centerX;     /* +0x08 */
    s32 centerY;     /* +0x0C */
    s32 wavelength;  /* +0x10 */
    s32 amplitude;   /* +0x14 */
    s32 extentX;     /* +0x18 */
    s32 extentY;     /* +0x1C */
    s32 phaseStep;   /* +0x20 */
    s32 blendAmount; /* +0x24: fixed alpha */
    s32 blendMode;   /* +0x28 */
    s32 halfHeight;  /* +0x2C: draws to the half-height page */
    u8 unk30[0x0C];
    s32 modeId; /* +0x3C: 1 displaces along the radius, 2 along both axes */
    s32 phaseX; /* +0x40 */
    s32 phaseY; /* +0x44 */
    u8 unk48[0x08];
    s32 flags; /* +0x50: either of bits 3 and 4 stops the phase */
} XglObject;

/* Converts hue (degrees), saturation and value (0-255) to RGB (0-255): the standard HSV sector formula. */
void x3_colorHsvToRgb(s32 hue, u8 saturation, u8 maxChannel, s32 *red, s32 *green, s32 *blue) {
    s32 angle;
    s32 sector;
    f32 fraction;
    s32 minChannel;
    s32 fallingChannel;
    s32 risingChannel;

    angle = hue % 360;
    sector = angle / 60;
    fraction = (f32)angle / 60.0f - (f32)sector;
    minChannel = maxChannel * (255 - saturation);
    minChannel >>= 8;
    fallingChannel = maxChannel * (255.0f - saturation * fraction);
    fallingChannel >>= 8;
    risingChannel = maxChannel * (255.0f - saturation * (1.0f - fraction));
    risingChannel >>= 8;
    switch (sector) {
    case 0:
        *red = maxChannel;
        *green = risingChannel;
        *blue = minChannel;
        break;
    case 1:
        *red = fallingChannel;
        *green = maxChannel;
        *blue = minChannel;
        break;
    case 2:
        *red = minChannel;
        *green = maxChannel;
        *blue = risingChannel;
        break;
    case 3:
        *red = minChannel;
        *green = fallingChannel;
        *blue = maxChannel;
        break;
    case 4:
        *red = risingChannel;
        *green = minChannel;
        *blue = maxChannel;
        break;
    case 5:
        *red = maxChannel;
        *green = minChannel;
        *blue = fallingChannel;
        break;
    }
}

/* Sets the filters' scissor to the whole picture, x 0..511, y 0..447. */
void x3_xglPacketSendFixedHeader(void) {
    filterScissor[0] = 0;
    filterScissor[1] = 0x1FF;
    filterScissor[2] = 0;
    filterScissor[3] = 0x1BF;
}

XglCamera *x3_xglStudioSelectGetActiveCamera(int studioIndex);

/* PORT: camera->screen.window is widened to frame_width pixels for 3D projection, while the page layer (x3_page.h)
 * works in the original 512 x 448 coordinates and widens its draws through ZR_ANCHOR_FILL. Map the window's horizontal
 * bounds back to [0, 512] when wider than 4:3, leaving 4:3 untouched. */
static void cameraPageWindow(const XglCamera *camera, float out[4]) {
    const int frameWidth = x3_gRenderStateBlock.frame_width;

    out[0] = camera->screen.window.component[0];
    out[1] = camera->screen.window.component[1];
    out[2] = camera->screen.window.component[2];
    out[3] = camera->screen.window.component[3];
    if (frameWidth <= ZR_GAME_WIDTH) {
        return;
    }
    if (out[0] == 0.0f && out[2] == (float)frameWidth) {
        out[0] = 0.0f;
        out[2] = (float)ZR_GAME_WIDTH;
    } else {
        const float scale = zgs_console_div((float)ZR_GAME_WIDTH, (float)frameWidth);

        out[0] *= scale;
        out[2] *= scale;
    }
}

/* Sets the filters' scissor to the active camera window: left to right - 1, top to bottom - 1. */
void x3_drawEnvSetCameraScissor(void) {
    XglCamera *camera;
    float win[4];

    camera = x3_xglStudioSelectGetActiveCamera(0);
    cameraPageWindow(camera, win);
    filterScissor[0] = (s32)win[0];
    filterScissor[1] = (s32)win[2] - 1;
    filterScissor[2] = (s32)win[1];
    filterScissor[3] = (s32)win[3] - 1;
}

extern f32 x3_gXglPacketBudgetMargin;

/* Stores the safety margin of the packet budget in gXglPacketBudgetMargin (checked by xglFilterPacketBudgetExceeded).
 */
void x3_xglSetPacketBudgetMargin(f32 offsetAmount) {
    x3_gXglPacketBudgetMargin = offsetAmount;
}

f32 x3_xglPacketUsedPercentBySize(void);
f32 x3_xglPacketUsedPercentByCursor(void);

/* Nonzero when the packet buffer is nearly full: 85 minus the stored margin is below either packet fill percentage
 * (xglPacketUsedPercentBySize or xglPacketUsedPercentByCursor). */
s32 x3_xglFilterPacketBudgetExceeded(void) {
    f32 xLimit;
    f32 yLimit;
    f32 remaining;
    s32 xInRange;
    s32 yInRange;

    xLimit = x3_xglPacketUsedPercentBySize();
    yLimit = x3_xglPacketUsedPercentByCursor();
    yInRange = 1;
    remaining = 85.0f - x3_gXglPacketBudgetMargin;
    xInRange = 1;
    if (!(remaining < xLimit)) {
        xInRange = 0;
    }
    if (!(remaining < yLimit)) {
        yInRange = 0;
    }
    return xInRange | yInRange;
}

/* Head of the studio block: the flags word at +0x00 and the counter at +0x18. */
typedef struct StudioBlockHead {
    long long studioFlags;
    unsigned char unmodeled_08[0x10];
    s32 unmodeled_18;
} StudioBlockHead;

extern s64 x3_gSbStudioBlock[];
#define STUDIO_BLOCK_HEAD (*(StudioBlockHead *)x3_gSbStudioBlock)

/* True when the filter passes must be skipped: the studio block has flag 1 set with its word at +0x18 clear, the
 * packet buffer is nearly full (xglFilterPacketBudgetExceeded), or the free camera's "no filters" switch is on. */
s32 x3_xglFilterShouldSkip(void) {
    s32 skipFilter;

    /* PORT: the free camera's switch "no filters" leaves the screen filters out (x3_freecam.h). */
    if ((x3_freecam_draw_switches() & ZDBG_FREECAM_NO_FILTERS) != 0) {
        return 1;
    }
    skipFilter = 0;
    if (((s32)(STUDIO_BLOCK_HEAD.studioFlags & 1) && STUDIO_BLOCK_HEAD.unmodeled_18 == 0) ||
        x3_xglFilterPacketBudgetExceeded()) {
        skipFilter = 1;
    }
    return skipFilter;
}

/* Like interpolateLinear, with the result in 12.4 fixed point (times 16). */
s32 x3_interpolateLinearFixed16(s32 mapInput, s32 mapMin, s32 mapMax, s32 scaledMin, s32 scaledMax) {
    f32 mapOffset;
    f32 scaledSpan;
    f32 mapSpan;

    mapOffset = mapInput - mapMin;
    scaledSpan = scaledMax - scaledMin;
    mapSpan = mapMax - mapMin;
    return ((mapOffset * (zgs_console_div(scaledSpan, mapSpan))) + scaledMin) * 16.0f;
}

/* Maps mapInput from [mapMin, mapMax] linearly onto [scaledMin, scaledMax]. */
s32 x3_interpolateLinear(s32 mapInput, s32 mapMin, s32 mapMax, s32 scaledMin, s32 scaledMax) {
    f32 mapOffset;
    f32 scaledSpan;
    f32 mapSpan;

    mapOffset = mapInput - mapMin;
    scaledSpan = scaledMax - scaledMin;
    mapSpan = mapMax - mapMin;
    return (mapOffset * (zgs_console_div(scaledSpan, mapSpan))) + scaledMin;
}

/* One vertex of a list: x and y as the original's vertex words (the drawing origin added), u and v in sixteenths of a
 * texel. */
static void filterVertex(X3DrawVertex *vertex, s32 xWord, s32 yWord, u32 z, u32 rgba, s32 u, s32 v) {
    vertex->x = X3_DRAW_X(xWord);
    vertex->y = X3_DRAW_Y(yWord);
    vertex->z = z;
    vertex->rgba = rgba;
    vertex->u = u;
    vertex->v = v;
}

typedef struct WindowCopy {
    s32 unmodeled_00;
    s32 alpha;       /* +0x04 */
    s32 blendMode;   /* +0x08 */
    s32 insetLeft;   /* +0x0C */
    s32 insetRight;  /* +0x10 */
    s32 insetTop;    /* +0x14 */
    s32 insetBottom; /* +0x18 */
    s32 offsetX;     /* +0x1C */
    s32 offsetY;     /* +0x20 */
    s32 unmodeled_24[6];
    s32 source; /* +0x3C: 0 copies the shown frame */
    s32 unmodeled_40[4];
    u32 unmodeled_50 : 2;
    u32 large : 1;
    u32 unmodeled_bits : 29;
} WindowCopy;

void x3_drawEnvSetLarge(void);
s32 x3_xglFilterShouldSkip(void);

/* Screen filter 4, BLUR in the game's filter name list.
 * Draws the studio copy window: the source is the display page (copy->source == 0) or the work page,
 * with insets, offset, alpha and blend mode. Skipped when xglFilterShouldSkip(). */
void x3_filterBlurDraw(WindowCopy *copy) {
    XglCamera *camera;
    u32 insetLeft;
    u32 insetRight;
    u32 insetTop;
    u32 insetBottom;
    s32 offsetX;
    s32 offsetY;
    s32 alpha;
    s32 blendMode;
    s32 fromDisplay;
    s32 textureLeft;
    s32 textureTop;
    s32 textureRight;
    s32 textureBottom;
    s32 left;
    s32 top;
    s32 right;
    s32 bottom;
    s32 textureBase;
    X3PageDraw draw;

    fromDisplay = copy->source == 0;
    alpha = (u8)copy->alpha;
    blendMode = copy->blendMode;
    insetLeft = (u8)copy->insetLeft;
    insetRight = (u8)copy->insetRight;
    insetTop = (u8)copy->insetTop;
    insetBottom = (u8)copy->insetBottom;
    offsetX = copy->offsetX;
    offsetY = copy->offsetY;
    camera = x3_xglStudioSelectGetActiveCamera(0);
    if (x3_xglFilterShouldSkip()) {
        return;
    }
    if (copy->large || !fromDisplay) {
        x3_drawEnvSetLarge();
    }
    {
        float win[4];

        cameraPageWindow(camera, win);
        if (x3_xglRenderScaledModeIsOn()) {
            if (fromDisplay) {
                textureLeft = ZGS_DOUBLE(zgs_console_to_uint(win[0]) * 1.25 * 16.0 + (insetLeft << 4));
                textureRight = ZGS_DOUBLE(zgs_console_to_uint(win[2]) * 1.25 * 16.0 - (insetRight << 4));
            } else {
                textureLeft = (zgs_console_to_uint(win[0]) + insetLeft) << 4;
                textureRight = (zgs_console_to_uint(win[2]) - insetRight) << 4;
            }
        } else {
            textureLeft = (zgs_console_to_uint(win[0]) + insetLeft) << 4;
            textureRight = (zgs_console_to_uint(win[2]) - insetRight) << 4;
        }
        textureTop = (zgs_console_to_uint(win[1]) + insetTop) << 4;
        textureBottom = (zgs_console_to_uint(win[3]) - insetBottom) << 4;
        left = (zgs_console_to_uint(win[0]) << 4) + (offsetX << 4) + DRAW_VERTEX_ORIGIN_X;
        right = (zgs_console_to_uint(win[2]) << 4) + (offsetX << 4) + DRAW_VERTEX_ORIGIN_X;
        top = (zgs_console_to_uint(win[1]) << 4) + (offsetY << 4) + DRAW_VERTEX_ORIGIN_Y;
        bottom = (zgs_console_to_uint(win[3]) << 4) + (offsetY << 4) + DRAW_VERTEX_ORIGIN_Y;
    }
    /* The source: the picture before (the scaled mode's display page, 640 wide) or the work page. */
    if (!fromDisplay) {
        textureBase = RENDER_PAGES.work_buffer_base;
    } else if (x3_xglRenderScaledModeIsOn()) {
        textureBase = RENDER_PAGES.dispfb_base;
    } else {
        textureBase = RENDER_PAGES.flip_base;
    }
    filterDrawValues(&draw, copy->large ? RENDER_PAGES.work_buffer_base : RENDER_PAGES.display_buffer_base, textureBase,
                     1);
    draw.test = DRAW_TEST_ALWAYS;
    draw.colorMask = ZR_WRITE_RGB;
    x3_pageDrawBlendMode(&draw, blendMode >= 1 && blendMode <= 3 ? blendMode : 0, alpha);
    x3_pageDrawSprite(&draw, left, top, right, bottom, textureLeft, textureTop, textureRight, textureBottom, 0,
                      DRAW_RGBA_NEUTRAL);
    if (copy->large) {
        /* The work page onto the display through the destination alpha: (Cs - Cd) * Ad + Cd. */
        filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 1);
        draw.test = DRAW_TEST_ALWAYS;
        draw.colorMask = ZR_WRITE_RGB;
        x3_pageDrawBlendMode(&draw, 4, 0);
        x3_pageDrawSprite(&draw, DRAW_X(0), DRAW_Y(0), DRAW_X(512), DRAW_Y(448), 0, 0, 512 << 4, 448 << 4, 0,
                          DRAW_RGBA_NEUTRAL);
    }
    x3_pageDone();
}

typedef struct MosaicParams {
    u8 unmodeled_00[4];
    s32 depth;
    s32 centerX;
    s32 centerY;
    s32 width;
    s32 height;
    s32 tagBits;
    s32 red;
    s32 green;
    s32 blue;
    s32 alpha;
    s32 type;
} MosaicParams;

/* The end (exclusive) of the run of pixels from start on whose texel, kept by the mask (u & mask), stays the same, at
 * most end. */
static s32 mosaicRunEnd(s32 start, s32 end, s32 mask) {
    s32 position = start + 1;

    while (position < end && (position & mask) == (start & mask)) {
        position++;
    }
    return position;
}

/* Screen filter 5, MOSAIC in the game's filter name list.
 * Draws one sprite centred on (centerX, centerY) whose texels are kept by the mask tagBits ^ 0x3FF (the original's
 * region repeat), so the picture shows as blocks, blended by the vertex alpha after type. PORT: the region repeat is
 * drawn as one sprite a block, each reading the texel its block kept, nearest. */
void x3_filterMosaicDraw(MosaicParams *params, XglPacket *packet) {
    s32 depth = params->depth;
    s32 centerX = params->centerX;
    s32 centerY = params->centerY;
    s32 width = params->width;
    s32 height = params->height;
    s32 tagBits = params->tagBits;
    s32 red = params->red;
    s32 green = params->green;
    s32 blue = params->blue;
    s32 alpha = params->alpha;
    s32 type = params->type;
    s32 halfWidth;
    s32 halfHeight;
    s32 mask;
    s32 x0;
    s32 y0;
    s32 x1;
    s32 y1;
    s32 x;
    s32 y;
    s32 xEnd;
    s32 yEnd;
    u32 rgba;
    X3PageDraw draw;

    (void)packet;
    if (x3_xglFilterShouldSkip() != 0) {
        return;
    }
    halfWidth = width >> 1;
    halfHeight = height >> 1;
    mask = (tagBits ^ 0x3FF) & 0x3FF;
    filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.display_buffer_base, 0);
    draw.linear = 0;
    draw.test = DRAW_TEST_GREATER;
    switch (type) {
    case 1: x3_pageDrawBlend(&draw, 0, 2, 0, 1, 0); break;
    case 2: x3_pageDrawBlend(&draw, 2, 0, 0, 1, 0); break;
    default: x3_pageDrawBlend(&draw, 0, 1, 0, 1, 0); break;
    }
    rgba = (u32)(red & 0xFF) | ((u32)(green & 0xFF) << 8) | ((u32)(blue & 0xFF) << 16) | ((u32)(alpha & 0xFF) << 24);
    x0 = centerX - halfWidth;
    y0 = centerY - halfHeight;
    x1 = centerX + halfWidth;
    y1 = centerY + halfHeight;
    if (x0 < 0 || y0 < 0 || x1 > 1024 || y1 > 1024) {
        return;
    }
    if (x0 < x1 && y0 < y1) {
        enum { MOSAIC_BATCH_VERTS = 1024 };
        X3DrawVertex tiles[MOSAIC_BATCH_VERTS];
        ZrState state;
        int count = 0;

        if (x3_pageDrawBegin(&draw, &state)) {
            for (y = y0; y < y1; y = yEnd) {
                yEnd = mosaicRunEnd(y, y1, mask);
                for (x = x0; x < x1; x = xEnd) {
                    s32 u = ((x & mask) << 4) + 8;
                    s32 v = ((y & mask) << 4) + 8;

                    xEnd = mosaicRunEnd(x, x1, mask);
                    filterVertex(&tiles[count], DRAW_X(x), DRAW_Y(y), (u32)depth, rgba, u, v);
                    filterVertex(&tiles[count + 1], DRAW_X(xEnd), DRAW_Y(yEnd), (u32)depth, rgba, u, v);
                    count += 2;
                    if (count == MOSAIC_BATCH_VERTS) {
                        x3_pageDrawPrimitivesState(&draw, &state, X3_DRAW_SPRITES, tiles, count);
                        count = 0;
                    }
                }
            }
            if (count > 0) {
                x3_pageDrawPrimitivesState(&draw, &state, X3_DRAW_SPRITES, tiles, count);
            }
        }
    }
    x3_pageDone();
}

/* Screen quad of the filter passes: the rectangle and its colour, read from the caller's record. */
typedef struct ScreenQuad {
    u8 unmodeled_00[4];
    s32 depth;
    s32 centerX;
    s32 centerY;
    s32 width;
    s32 height;
    s32 red;
    s32 green;
    s32 blue;
    u8 unmodeled_24[0x2C];
    u32 flags;
} ScreenQuad;

/* Screen filter 6, NEGAPOSI in the game's filter name list.
 * Draws the screen quad in its colour with the blend (Cs - Cd) * 128 (a white quad gives the negative) into the page
 * chosen by quad->flags bit 2 (set: work page), red, green and blue alone. PORT: the blend by the constant 128 is the
 * blend by the source alpha with the quad's alpha 0x80. */
void x3_filterNegaposiDraw(ScreenQuad *quad) {
    s32 halfWidth;
    s32 halfHeight;
    u32 rgba;
    X3PageDraw draw;

    if (x3_xglFilterShouldSkip() != 0) {
        return;
    }
    halfWidth = quad->width >> 1;
    halfHeight = quad->height >> 1;
    rgba = (u32)(quad->red & 0xFF) | ((u32)(quad->green & 0xFF) << 8) | ((u32)(quad->blue & 0xFF) << 16) | 0x80000000u;
    filterDrawValues(&draw, ((quad->flags >> 2) & 1) ? RENDER_PAGES.work_buffer_base : RENDER_PAGES.display_buffer_base,
                     -1, 0);
    draw.test = DRAW_TEST_ALWAYS;
    draw.colorMask = ZR_WRITE_RGB;
    x3_pageDrawBlend(&draw, 0, 1, 0, 2, 0x80);
    x3_pageDrawFill(&draw, DRAW_X(quad->centerX - halfWidth), DRAW_Y(quad->centerY - halfHeight),
                    DRAW_X(quad->centerX + halfWidth), DRAW_Y(quad->centerY + halfHeight), (u32)quad->depth, rgba);
    x3_pageDone();
}

/* The screen filter settings passed to the filter passes. */
typedef struct ScreenFilter {
    u8 unk00[4];
    s32 hue;        /* +0x04: degrees */
    s32 saturation; /* +0x08 */
    s32 value;      /* +0x0C */
    s32 blendFix;   /* +0x10: the constant of the blend */
    s32 blendMode;  /* +0x14 */
    u8 unk18[0x50 - 0x18];
    u32 unk50_0 : 2;
    u32 additiveBlend : 1; /* +0x50 bit 2 */
} ScreenFilter;

/* Screen filter 9, MONOTONE in the game's filter name list.
 * Converts the display to luminance with the original's weights (0x26, 0x4B, 0x0F of 128) and tints it by the HSV
 * colour into the spare texture page, blends the original display over it with blendMode and blendFix, then draws
 * the result back onto the display within the active camera window (through the destination alpha when
 * additiveBlend is set, else opaque). */
void x3_filterMonotoneDraw(ScreenFilter *filter, XglPacket *vifPacket) {
    s32 red;
    s32 green;
    s32 blue;
    u32 rgba;
    X3PageDraw draw;

    (void)vifPacket;
    if (x3_xglFilterShouldSkip()) {
        return;
    }
    x3_colorHsvToRgb(filter->hue % 360, (u8)filter->saturation, (u8)filter->value, &red, &green, &blue);
    rgba = (u32)(red & 0xFF) | ((u32)(green & 0xFF) << 8) | ((u32)(blue & 0xFF) << 16) | 0x80000000u;

    /* Pass 1: luminance and HSV tint of the display into the texture page. */
    x3_xglPacketSendFixedHeader();
    filterDrawValues(&draw, RENDER_PAGES.texture_base, RENDER_PAGES.display_buffer_base, 1);
    draw.linear = 0;
    draw.test = DRAW_TEST_ALWAYS;
    draw.colorMask = ZR_WRITE_ALL;
    draw.lumaWeights[0] = 0x26;
    draw.lumaWeights[1] = 0x4B;
    draw.lumaWeights[2] = 0x0F;
    x3_pageDrawSprite(&draw, DRAW_X(0), DRAW_Y(0), DRAW_X(512), DRAW_Y(448), 0, 0, 512 << 4, 448 << 4, 0, rgba);

    /* Pass 2: original display blended over the tinted luminance page. */
    filterDrawValues(&draw, RENDER_PAGES.texture_base, RENDER_PAGES.display_buffer_base, 1);
    draw.linear = 0;
    draw.test = DRAW_TEST_ALWAYS;
    draw.colorMask = ZR_WRITE_RGB;
    x3_pageDrawBlendMode(&draw, filter->blendMode, filter->blendFix & 0xFF);
    x3_pageDrawSprite(&draw, DRAW_X(0), DRAW_Y(0), DRAW_X(512), DRAW_Y(448), 0, 0, 512 << 4, 448 << 4, 0,
                      DRAW_RGBA_NEUTRAL);

    /* Pass 3: composite the result back onto the display within the camera scissor. */
    x3_drawEnvSetCameraScissor();
    filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.texture_base, 1);
    draw.linear = 0;
    draw.test = DRAW_TEST_ALWAYS;
    draw.colorMask = ZR_WRITE_RGB;
    if (filter->additiveBlend) {
        x3_pageDrawBlendMode(&draw, 4, 0);
    } else {
        x3_pageDrawBlend(&draw, 0, 2, 2, 2, 0x80);
    }
    x3_pageDrawSprite(&draw, DRAW_X(0), DRAW_Y(0), DRAW_X(512), DRAW_Y(448), 0, 0, 512 << 4, 448 << 4, 0,
                      DRAW_RGBA_NEUTRAL);
    x3_pageDone();
}

struct DrawEnvRecord *x3_drawEnvGetRecord(void);

/* Parameters of CROSS FADE (filter 10): the old picture is captured (state 0) and then drawn fading out over `duration`
 * frames (state 1) with the window layout chosen by `kind`. unmodeled_XX fields are not yet read by the code. */
typedef struct CrossFadeParams {
    u8 unk00;
    u8 state;
    u8 unk02;
    u8 unk03;
    u32 duration;
    s32 kind;
    s32 nextPass;
    u8 unmodeled_10[0x30];
    s32 elapsed;
    u8 unmodeled_44[0xC];
    u32 unk50_0 : 1;
    u32 done : 1;
    u32 unk50_2 : 2;
    u32 paused : 1;
    u32 unk50_6 : 27;
} CrossFadeParams;

/* Sets the blend and the source and destination rectangles of the draw environment record. */
static inline void setWin(s32 blendFix, s32 blendMode, s32 sourceX, s32 sourceY, s32 sourceW, s32 sourceH,
                          s32 destinationX, s32 destinationY, s32 destinationW, s32 destinationH) {
    DrawEnvRecord *record = x3_drawEnvGetRecord();

    record->blendFix = blendFix;
    record->blendMode = blendMode;
    record->sourceRect[0] = sourceX;
    record->sourceRect[1] = sourceY;
    record->sourceRect[2] = sourceW;
    record->sourceRect[3] = sourceH;
    record->destinationRect[0] = destinationX;
    record->destinationRect[1] = destinationY;
    record->destinationRect[2] = destinationW;
    record->destinationRect[3] = destinationH;
}

/* Sets the work and frame pages, the block size, the blend and the rectangles of the draw environment record. */
static inline void setWindowPages(s32 workBase, s32 frameBase, s32 textureBlockWidth, s32 frameBlockWidth,
                                  s32 texturePsm, s32 framePsm, s32 blendFix, s32 blendMode, s32 sourceX, s32 sourceY,
                                  s32 sourceW, s32 sourceH, s32 destinationX, s32 destinationY, s32 destinationW,
                                  s32 destinationH) {
    DrawEnvRecord *record = x3_drawEnvGetRecord();

    record->workBase = workBase;
    record->textureBlockWidth = textureBlockWidth;
    record->texturePsm = texturePsm;
    record->frameBase = frameBase;
    record->frameBlockWidth = frameBlockWidth;
    record->framePsm = framePsm;
    record->blendFix = blendFix;
    record->blendMode = blendMode;
    record->sourceRect[0] = sourceX;
    record->sourceRect[1] = sourceY;
    record->sourceRect[2] = sourceW;
    record->sourceRect[3] = sourceH;
    record->destinationRect[0] = destinationX;
    record->destinationRect[1] = destinationY;
    record->destinationRect[2] = destinationW;
    record->destinationRect[3] = destinationH;
}

/* Screen filter 10, CROSS FADE in the game's filter name list. */
void x3_filterCrossFadeDraw(CrossFadeParams *crossFade) {
    s32 elapsed;
    u32 duration;
    u32 kind;
    s32 alpha;
    s32 done;
    s32 paused;
    s32 *elapsedPtr;
    s32 *nextPtr;
    nextPtr = &crossFade->nextPass;
    elapsedPtr = &crossFade->elapsed;
again:
    elapsed = *elapsedPtr;
    duration = crossFade->duration;
    kind = crossFade->kind;
    done = elapsed == duration;
    paused = crossFade->paused;
    if (zstep_active() && x3_StepShown < 1.0f && !paused && elapsed > 0 && duration > 0 && (!done || *nextPtr == 0)) {
        f32 shownElapsed = (f32)elapsed - (1.0f - x3_StepShown);

        alpha = (s32)(128.0f - zgs_console_div(shownElapsed, (f32)duration) * 128.0f);
    } else {
        alpha = 128.0f - zgs_console_div((f32)elapsed, (f32)duration) * 128.0f;
    }
    switch (crossFade->state) {
    case 0:
        if (!x3_StepDrawRun) {
            x3_xglPacketSendFixedHeader();
            switch (kind) {
            case 0:
            default: x3_drawEnvSetLarge(); break;
            case 1: x3_drawEnvSetHalfDraw(); break;
            case 2:
                setWindowPages(x3_gRenderStateBlock.display_buffer_base, x3_gRenderStateBlock.aux_page, 8, 8, 0, 2, 128,
                               3, 0, 0, 0x200, 0x1C0, 0, 0, 0x200, 0xE0);
                x3_drawEnvGetRecord()->flags.all |= (u64)1 << 32;
                x3_drawEnvGetRecord()->flags.all |= (u64)1 << 33;
                x3_drawEnvSendRecordPacket();
                break;
            case 3:
                setWindowPages(x3_gRenderStateBlock.display_buffer_base, x3_gRenderStateBlock.aux_page, 8, 4, 0, 2, 128,
                               3, 0, 0, 0x200, 0x1C0, 0, 0, 0x100, 0x1C0);
                x3_drawEnvGetRecord()->flags.all |= (u64)1 << 34;
                x3_drawEnvGetRecord()->flags.all |= (u64)1 << 35;
                x3_drawEnvSendRecordPacket();
                break;
            }
            x3_drawEnvSetCameraScissor();
        }
    case 1:
        if (done) {
            if (!x3_StepDrawRun && *nextPtr == 0) {
                crossFade->done = 1;
            }
            if (!(!paused && *nextPtr == 0 && duration > 0 && zstep_active() && x3_StepShown < 1.0f)) {
                break;
            }
        } else if (!paused && !x3_StepDrawRun) {
            (*elapsedPtr)++;
        }
        if (x3_xglFilterShouldSkip()) {
            break;
        }
        switch (kind) {
        case 0:
        default:
            setWin(alpha, 0, 0, 0, 0x200, 0x1C0, 0, 0, 0x200, 0x1C0);
            x3_drawEnvSendWorkDisplayArea();
            break;
        case 1:
            setWin(alpha, 0, 0, 0, 0x100, 0xE0, 0, 0, 0x200, 0x1C0);
            x3_drawEnvSendHalfDisplayArea();
            break;
        case 2:
            setWindowPages(x3_gRenderStateBlock.aux_page, x3_gRenderStateBlock.display_buffer_base, 8, 8, 2, 0, alpha,
                           0, 0, 0, 0x200, 0xE0, 0, 0, 0x200, 0x1C0);
            x3_drawEnvGetRecord()->flags.all |= (u64)1 << 40;
            x3_drawEnvGetRecord()->flags.all |= (u64)1 << 41;
            x3_drawEnvSendRecordPacket();
            break;
        case 3:
            setWindowPages(x3_gRenderStateBlock.aux_page, x3_gRenderStateBlock.display_buffer_base, 4, 8, 2, 0, alpha,
                           0, 0, 0, 0x100, 0x1C0, 0, 0, 0x200, 0x1C0);
            x3_drawEnvGetRecord()->flags.all |= (u64)1 << 42;
            x3_drawEnvGetRecord()->flags.all |= (u64)1 << 43;
            x3_drawEnvSendRecordPacket();
            break;
        }
        break;
    }
    if (!x3_StepDrawRun && *nextPtr != 0) {
        crossFade->state = 0;
        *elapsedPtr = 0;
        *nextPtr = 0;
        goto again;
    }
}

typedef struct WaveFilter {
    u8 unmodeled_00[4];
    s32 depth;       /* +0x04: z of every sprite */
    s32 amplitudeX;  /* +0x08 */
    s32 phaseStepX;  /* +0x0C */
    s32 offsetStepX; /* +0x10 */
    s32 amplitudeY;  /* +0x14 */
    s32 phaseStepY;  /* +0x18 */
    s32 offsetStepY; /* +0x1C */
    s32 blendAmount; /* +0x20: fixed alpha */
    s32 mode;        /* +0x24 */
    u8 unmodeled_28[0x40 - 0x28];
    s32 offsetX; /* +0x40: 12-bit phase of the x wave */
    s32 offsetY; /* +0x44: 12-bit phase of the y wave */
    u8 unmodeled_48[0x50 - 0x48];
    u32 unmodeled_50 : 3;
    u32 frozen : 1; /* either bit stops the wave's phase */
    u32 stopped : 1;
    u32 unmodeled_50_5 : 27;
} WaveFilter;

#define WAVE_COLUMNS 16
#define WAVE_ROWS 14
#define WAVE_CELL 512 /* 32 pixels in 12.4 fixed point */
#define WAVE_ORIGIN_X 0x6FF8
#define WAVE_ORIGIN_Y 0x71F7
#define WAVE_PIXEL_FIXED(pixels) ((pixels) << 4)

/* Clamps value into [low, high]. */
static inline u32 waveClamp(u32 coord, u32 lowBound, u32 highBound) {
    u32 result;

    if (coord < lowBound) {
        result = lowBound;
    } else {
        result = (highBound < coord) ? highBound : coord;
    }
    return result;
}

float x3_xglSin(float angle);

/* Screen filter 11, SWELL2 in the game's filter name list.
 * Wave pass: advances the two 12-bit wave phases and draws a 16 x 14 grid of sprites of the work page (a copy of the
 * display) whose texture corners are displaced by the wave, clamped to the window. */
void x3_filterSwell2Draw(WaveFilter *filter, XglPacket *packet) {
    s32 depth = filter->depth;
    s32 amplitudeX = filter->amplitudeX;
    s32 phaseStepX = filter->phaseStepX;
    s32 offsetStepX = filter->offsetStepX;
    s32 amplitudeY = filter->amplitudeY;
    s32 phaseStepY = filter->phaseStepY;
    s32 offsetStepY = filter->offsetStepY;
    s32 blendAmount = filter->blendAmount;
    s32 mode = filter->mode;
    s32 *offsetX = &filter->offsetX;
    s32 *offsetY = &filter->offsetY;
    s32 windowLeft;
    s32 windowTop;
    s32 windowRight;
    s32 windowBottom;
    s32 column;
    s32 row;
    f32 phaseX;
    f32 phaseY;
    s32 left;
    s32 top;
    s32 right;
    s32 bottom;
    XglCamera *camera;
    u32 columnOffsets[WAVE_COLUMNS + 1];
    u32 rowOffsets[WAVE_COLUMNS + 1];
    X3DrawVertex sprites[WAVE_COLUMNS * WAVE_ROWS * 2];
    X3DrawVertex *sprite = sprites;
    s32 nextColumn;
    s32 i;
    X3PageDraw draw;

    (void)packet;
    camera = x3_xglStudioSelectGetActiveCamera(0);
    {
        float win[4];

        cameraPageWindow(camera, win);
        windowLeft = win[0];
        windowTop = win[1];
        windowRight = win[2];
        windowBottom = win[3];
    }
    {
        s32 curOffsetX = *offsetX;
        s32 curOffsetY = *offsetY;

        if (!(filter->frozen || filter->stopped)) {
            curOffsetX = (curOffsetX + offsetStepX) & 0xFFF;
            curOffsetY = (curOffsetY + offsetStepY) & 0xFFF;
            if (!x3_StepDrawRun) {
                *offsetX = curOffsetX;
                *offsetY = curOffsetY;
            }
        }
        if (x3_xglFilterShouldSkip()) {
            return;
        }
        x3_drawEnvSetLarge();
        filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 1);
        draw.test = DRAW_TEST_GREATER;
        draw.colorMask = ZR_WRITE_RGB;
        switch (mode) {
        case 1: x3_pageDrawBlendMode(&draw, 1, blendAmount); break;
        case 2: x3_pageDrawBlendMode(&draw, 2, blendAmount); break;
        default: x3_pageDrawBlendMode(&draw, 0, blendAmount); break;
        }

        if (zstep_active() && x3_StepShown < 1.0f && !(filter->frozen || filter->stopped)) {
            const f32 earlier = 1.0f - x3_StepShown;

            phaseX = ((f32)curOffsetX - (f32)offsetStepX * earlier) * 0.0015343555f;
            phaseY = ((f32)curOffsetY - (f32)offsetStepY * earlier) * 0.0015343555f;
        } else {
            phaseX = (f32)curOffsetX * 0.0015343555f;
            phaseY = (f32)curOffsetY * 0.0015343555f;
        }
    }
    for (i = 0; i < 17; i++) {
        /* A negative offset wraps, as the console's conversion gave it. */
        columnOffsets[i] = (u32)(s32)((f32)amplitudeX * x3_xglSin(phaseX));
        rowOffsets[i] = (u32)(s32)((f32)amplitudeY * x3_xglSin(phaseY));
        phaseX += (f32)(255 - phaseStepX) * 3.1415927f / 255.0f;
        phaseY += (f32)(255 - phaseStepY) * 3.1415927f / 255.0f;
    }
    /* The edges of the screen do not move. */
    columnOffsets[WAVE_COLUMNS] = 0;
    columnOffsets[0] = 0;
    rowOffsets[WAVE_ROWS] = 0;
    rowOffsets[0] = 0;

    left = WAVE_PIXEL_FIXED(windowLeft);
    top = WAVE_PIXEL_FIXED(windowTop);
    right = WAVE_PIXEL_FIXED(windowRight);
    bottom = WAVE_PIXEL_FIXED(windowBottom);
    for (column = 0; column < WAVE_COLUMNS; column++) {
        for (row = 0; row < WAVE_ROWS; row++) {
            nextColumn = column * WAVE_CELL + WAVE_CELL;
            filterVertex(&sprite[0], column * WAVE_CELL + WAVE_ORIGIN_X, WAVE_PIXEL_FIXED(row * 32) + WAVE_ORIGIN_Y,
                         (u32)depth, DRAW_RGBA_NEUTRAL,
                         (s32)waveClamp(column * WAVE_CELL + columnOffsets[column], left, right),
                         (s32)waveClamp(WAVE_PIXEL_FIXED(row * 32) + rowOffsets[row], top, bottom));
            filterVertex(&sprite[1], WAVE_PIXEL_FIXED((column + 1) * 32) + WAVE_ORIGIN_X,
                         (row + 1) * WAVE_CELL + WAVE_ORIGIN_Y, (u32)depth, DRAW_RGBA_NEUTRAL,
                         (s32)waveClamp(nextColumn + columnOffsets[column + 1], left, right),
                         (s32)waveClamp(WAVE_PIXEL_FIXED((row + 1) * 32) + rowOffsets[row + 1], top, bottom));
            sprite += 2;
        }
    }
    x3_pageDrawPrimitives(&draw, X3_DRAW_SPRITES, sprites, WAVE_COLUMNS * WAVE_ROWS * 2);
    x3_pageDone();
}

typedef struct WavyBlurParams {
    u8 unmodeled_00[4];
    s32 alpha;         /* +0x04: copied into every tile */
    s32 originX;       /* +0x08 */
    s32 originY;       /* +0x0C */
    s32 step;          /* +0x10: tile spacing, at least 4 */
    s32 enabled;       /* +0x14: zero skips the warp */
    s32 mode;          /* +0x18: selects the GS alpha word of the header */
    s32 useFieldAreas; /* +0x1C: nonzero when the field draw areas are used (display-sized in the scaled mode), else the
                          large areas */
} WavyBlurParams;

static f32 gXglWarpRandomScales[512];

typedef struct WarpVertex {
    s32 u;
    s32 v;
    s32 unmodeled_08;
    s32 unmodeled_0C;
    s32 x;
    s32 y;
    s32 alpha;
    s32 unmodeled_1C;
} WarpVertex;

#define DRAW_ENV_SET_BLOCK(record, destX, destY, destW, destH, srcW, srcH)                                             \
    (record) = x3_drawEnvGetRecord();                                                                                  \
    (record)->blendFix = 0x80;                                                                                         \
    (record)->blendMode = 3;                                                                                           \
    (record)->sourceRect[0] = 0;                                                                                       \
    (record)->sourceRect[1] = 0;                                                                                       \
    (record)->sourceRect[2] = (srcW);                                                                                  \
    (record)->sourceRect[3] = (srcH);                                                                                  \
    (record)->destinationRect[0] = (destX);                                                                            \
    (record)->destinationRect[1] = (destY);                                                                            \
    (record)->destinationRect[2] = (destW);                                                                            \
    (record)->destinationRect[3] = (destH)

#define WARP_SCREEN_WIDTH 0x200
#define WARP_SCREEN_HEIGHT 0x1C0

/* Screen filter 12, WAVY BLUR in the game's filter name list.
 * Radial zoom blur: four draw passes over the 512x448 screen, then a triangle fan from the zoom centre with one
 * vertex per step along the screen edges (each edge texel pulled towards the centre by a random scale), drawn as
 * one fan. */
void x3_filterWavyBlurDraw(WavyBlurParams *params, XglPacket *packet) {
    /* The centre, at most 128 + 112 + 128 + 112 edge vertices at the smallest step, and the closing vertex. */
    static X3DrawVertex fan[1 + 128 + 112 + 128 + 112 + 1];
    s32 alpha;
    s32 originX;
    s32 originY;
    s32 step;
    s32 enabled;
    s32 mode;
    s32 useFieldAreas;
    XglCamera *camera;
    s32 windowLeft;
    s32 windowTop;
    s32 windowRight;
    s32 windowBottom;
    s32 mirrorShiftX;
    s32 mirrorShiftY;
    DrawEnvRecord *record;
    X3DrawVertex *vertex;
    X3PageDraw draw;
    u32 randomRange;
    f32 *scaleCursor;
    s32 vertexCount;
    s32 scaleIndex;
    s32 i;
    s32 j;

    mirrorShiftX = 0;
    mirrorShiftY = 0;
    alpha = params->alpha;
    step = params->step;
    originX = params->originX;
    originY = params->originY;
    enabled = params->enabled;
    mode = params->mode;
    useFieldAreas = params->useFieldAreas;
    camera = x3_xglStudioSelectGetActiveCamera(0);
    {
        float win[4];

        cameraPageWindow(camera, win);
        windowLeft = win[0];
        windowTop = win[1];
        windowRight = win[2];
        windowBottom = win[3];
    }
    if (step < 4) {
        step = 4;
    }
    if (enabled == 0) {
        return;
    }
    if (x3_xglFilterShouldSkip() != 0) {
        return;
    }
    randomRange = 11U;
    scaleCursor = gXglWarpRandomScales;
    for (scaleIndex = 511; scaleIndex >= 0; scaleIndex--) {
        f32 hundredths = ((s32)(x3_xglSRand() % randomRange)) * 0.01f;

        *scaleCursor = ZGS_DOUBLE_TO_FLOAT(hundredths + 0.9);
        scaleCursor++;
    }
    scaleIndex = 0;

    /* The origin is pulled back inside the window, mirrored across its edge. */
    if (originX < windowLeft) {
        s32 mirroredOriginX = windowLeft - (windowRight - windowLeft);

        mirrorShiftX = 0x100;
        if (originX < mirroredOriginX) {
            originX = mirroredOriginX;
        }
    }
    if (windowRight < originX) {
        s32 mirroredOriginX = windowRight + (windowRight - windowLeft);

        mirrorShiftX = 0;
        if (mirroredOriginX < originX) {
            originX = mirroredOriginX;
        }
    }
    if (originY < windowTop) {
        s32 mirroredOriginY = windowTop - (windowBottom - windowTop);

        mirrorShiftY = 0xE0;
        if (originY < mirroredOriginY) {
            originY = mirroredOriginY;
        }
    }
    if (windowBottom < originY) {
        s32 mirroredOriginY = windowBottom + (windowBottom - windowTop);

        mirrorShiftY = 0;
        if (mirroredOriginY < originY) {
            originY = mirroredOriginY;
        }
    }

    x3_xglPacketSendFixedHeader();
    if (useFieldAreas != 0) {
        if (x3_xglRenderScaledModeIsOn() != 0) {
            DRAW_ENV_SET_BLOCK(record, 0, 0, 0x100, 0xE0, 0x100, 0xE0);
            x3_drawEnvSendHalfDisplayNextArea();
            DRAW_ENV_SET_BLOCK(record, 0x100, 0, 0x200, 0xE0, 0x100, 0xE0);
            x3_drawEnvSendHalfDisplayNextArea();
            DRAW_ENV_SET_BLOCK(record, 0, 0xE0, 0x100, 0x1C0, 0x100, 0xE0);
            x3_drawEnvSendHalfDisplayNextArea();
            DRAW_ENV_SET_BLOCK(record, 0x100, 0xE0, 0x200, 0x1C0, 0x100, 0xE0);
            x3_drawEnvSendHalfDisplayNextArea();
        } else {
            DRAW_ENV_SET_BLOCK(record, 0, 0, 0x100, 0xE0, 0x200, 0x1C0);
            x3_drawEnvSetFieldArea();
            DRAW_ENV_SET_BLOCK(record, 0x100, 0, 0x200, 0xE0, 0x200, 0x1C0);
            x3_drawEnvSetFieldArea();
            DRAW_ENV_SET_BLOCK(record, 0, 0xE0, 0x100, 0x1C0, 0x200, 0x1C0);
            x3_drawEnvSetFieldArea();
            DRAW_ENV_SET_BLOCK(record, 0x100, 0xE0, 0x200, 0x1C0, 0x200, 0x1C0);
            x3_drawEnvSetFieldArea();
        }
    } else {
        DRAW_ENV_SET_BLOCK(record, 0, 0, 0x100, 0xE0, 0x200, 0x1C0);
        x3_drawEnvSendLargeArea();
        DRAW_ENV_SET_BLOCK(record, 0x100, 0, 0x200, 0xE0, 0x200, 0x1C0);
        x3_drawEnvSendLargeArea();
        DRAW_ENV_SET_BLOCK(record, 0, 0xE0, 0x100, 0x1C0, 0x200, 0x1C0);
        x3_drawEnvSendLargeArea();
        DRAW_ENV_SET_BLOCK(record, 0x100, 0xE0, 0x200, 0x1C0, 0x200, 0x1C0);
        x3_drawEnvSendLargeArea();
    }

    /* Vertex 0 is the centre. PORT: the word the original's vertices carried as alpha is their depth. */
    vertex = fan;
    vertexCount = 1;
    vertex->u = (mirrorShiftX * 2 + originX) * 8;
    vertex->v = (mirrorShiftY * 2 + originY) * 8;
    vertex->x = X3_DRAW_X(originX * 16 + 0x6FF8);
    vertex->y = X3_DRAW_Y(originY * 16 + 0x71F7);
    vertex->z = (u32)alpha;
    vertex->rgba = DRAW_RGBA_NEUTRAL;
    vertex++;

    /* Top edge, left to right. */
    for (i = 0; i < WARP_SCREEN_WIDTH; i += step) {
        f32 scale = gXglWarpRandomScales[scaleIndex];
        u32 vertexU;
        u32 vertexV;

        scaleIndex++;
        vertexU =
            zgs_console_to_uint(((f32)originX + (f32)(i - originX) * scale) * 16.0f * 0.5f + (f32)(mirrorShiftX * 16));
        vertex->u = vertexU;
        vertexV =
            zgs_console_to_uint(((f32)originY + (f32)(-originY) * scale) * 16.0f * 0.5f + (f32)(mirrorShiftY * 16));
        vertex->v = vertexV;
        vertex->x = X3_DRAW_X(i * 16 + 0x6FF8);
        vertex->y = X3_DRAW_Y(0x71F7);
        vertex->z = (u32)alpha;
        vertex->rgba = DRAW_RGBA_NEUTRAL;
        vertex++;
        vertexCount++;
    }

    /* Right edge, top to bottom. */
    for (j = 0; j < WARP_SCREEN_HEIGHT; j += step) {
        f32 scale = gXglWarpRandomScales[scaleIndex];
        u32 vertexU;
        u32 vertexV;

        scaleIndex++;
        vertexU = zgs_console_to_uint(((f32)originX + (f32)(WARP_SCREEN_WIDTH - originX) * scale) * 16.0f * 0.5f +
                                      (f32)(mirrorShiftX * 16));
        vertex->u = vertexU;
        vertexV =
            zgs_console_to_uint(((f32)originY + (f32)(j - originY) * scale) * 16.0f * 0.5f + (f32)(mirrorShiftY * 16));
        vertex->v = vertexV;
        vertex->x = X3_DRAW_X(0x8FF8);
        vertex->y = X3_DRAW_Y(j * 16 + 0x71F7);
        vertex->z = (u32)alpha;
        vertex->rgba = DRAW_RGBA_NEUTRAL;
        vertex++;
        vertexCount++;
    }

    /* Bottom edge, right to left. */
    for (i = WARP_SCREEN_WIDTH; i > 0; i -= step) {
        f32 scale = gXglWarpRandomScales[scaleIndex];
        u32 vertexU;
        u32 vertexV;

        scaleIndex++;
        vertexU =
            zgs_console_to_uint(((f32)originX + (f32)(i - originX) * scale) * 16.0f * 0.5f + (f32)(mirrorShiftX * 16));
        vertex->u = vertexU;
        vertexV = zgs_console_to_uint(((f32)originY + (f32)(WARP_SCREEN_HEIGHT - originY) * scale) * 16.0f * 0.5f +
                                      (f32)(mirrorShiftY * 16));
        vertex->v = vertexV;
        vertex->x = X3_DRAW_X(i * 16 + 0x6FF8);
        vertex->y = X3_DRAW_Y(0x8DF7);
        vertex->z = (u32)alpha;
        vertex->rgba = DRAW_RGBA_NEUTRAL;
        vertex++;
        vertexCount++;
    }

    /* Left edge, bottom to top. */
    for (j = WARP_SCREEN_HEIGHT - step; j > 0; j -= step) {
        f32 scale = gXglWarpRandomScales[scaleIndex];
        u32 vertexU;
        u32 vertexV;

        scaleIndex++;
        vertexU =
            zgs_console_to_uint(((f32)originX + (f32)(-originX) * scale) * 16.0f * 0.5f + (f32)(mirrorShiftX * 16));
        vertex->u = vertexU;
        vertexV =
            zgs_console_to_uint(((f32)originY + (f32)(j - originY) * scale) * 16.0f * 0.5f + (f32)(mirrorShiftY * 16));
        vertex->v = vertexV;
        vertex->x = X3_DRAW_X(0x6FF8);
        vertex->y = X3_DRAW_Y(j * 16 + 0x71F7);
        vertex->z = (u32)alpha;
        vertex->rgba = DRAW_RGBA_NEUTRAL;
        vertex++;
        vertexCount++;
    }

    /* The fan closes on the first edge vertex (vertex 1). */
    *vertex = fan[1];
    vertexCount++;
    filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 0);
    x3_pageDrawScissor(&draw, windowLeft, windowRight - 1, windowTop, windowBottom - 1);
    draw.test = DRAW_TEST_GEQUAL;
    draw.colorMask = ZR_WRITE_RGB;
    switch (mode) {
    case 1: x3_pageDrawBlendMode(&draw, 1, enabled); break;
    case 2: x3_pageDrawBlendMode(&draw, 2, enabled); break;
    default: x3_pageDrawBlendMode(&draw, 0, enabled); break;
    }
    x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_FAN, fan, vertexCount);
    x3_pageDone();
}

typedef struct RadialBlur {
    s32 unmodeled_00;
    s32 depth;       /* +0x04 */
    s32 centerX;     /* +0x08 */
    s32 centerY;     /* +0x0C */
    s32 radius;      /* +0x10 */
    s32 sectorCount; /* +0x14 */
    s32 stretch;     /* +0x18: rim stretch range, in 1/10000 */
    u8 red;          /* +0x1C */
    u8 unmodeled_1D[3];
    u8 green; /* +0x20 */
    u8 unmodeled_21[3];
    u8 blue; /* +0x24 */
    u8 unmodeled_25[3];
    u8 alpha; /* +0x28 */
    u8 unmodeled_29[3];
    s32 blendMode; /* +0x2C */
    s32 field;     /* +0x30: nonzero copies through the field buffers */
} RadialBlur;

float x3_xglCos(float angle);

/* Sets the draw record of a radial blur copy: the given source rectangle and the destination (256,0)-(512,256). */
static inline void radialBlurCopySet(s32 blendFix, s32 blendMode, s32 left, s32 top, s32 right, s32 bottom) {
    DrawEnvRecord *record = x3_drawEnvGetRecord();

    record->blendFix = blendFix;
    record->blendMode = blendMode;
    record->sourceRect[0] = left;
    record->sourceRect[1] = top;
    record->sourceRect[2] = right;
    record->sourceRect[3] = bottom;
    record->destinationRect[0] = 0x100;
    record->destinationRect[1] = 0;
    record->destinationRect[2] = 0x200;
    record->destinationRect[3] = 0x100;
}

/* The texel place of the WAVY BLUR2 copy in the work page: u as given, v less 256 rows, each held by the region clamp
 * 0x101..0x1FF of the original (in sixteenths, from the middle of the edge texel). */
#define WAVY_BLUR2_CLAMP(place)                                                                                        \
    ((place) < 0x101 * 16 + 8 ? 0x101 * 16 + 8 : (place) > 0x1FF * 16 + 8 ? 0x1FF * 16 + 8 : (place))
#define WAVY_BLUR2_U(place) WAVY_BLUR2_CLAMP(place)
#define WAVY_BLUR2_V(place) (WAVY_BLUR2_CLAMP(place) - 0x1000)

/* Screen filter 38, WAVY BLUR2 in the game's filter name list.
 * Radial blur: copies the current frame into the work buffer under a blended
 * quad, then builds a fan of rim vertices around the blur centre and draws it
 * as one fan. */
void x3_filterWavyBlur2Draw(RadialBlur *blur) {
    /* The centre, at most 500 rim vertices and the closing one. */
    static X3DrawVertex fan[1 + 500 + 1];
    s32 depth;
    s32 centerX;
    s32 centerY;
    s32 radius;
    s32 sectorCount;
    s32 stretch;
    s32 red;
    s32 green;
    s32 blue;
    s32 alpha;
    s32 blendMode;
    s32 field;
    s32 windowLeft;
    s32 windowTop;
    s32 windowRight;
    s32 windowBottom;
    s32 texelU;
    s32 texelV;
    s32 clampedSectorCount;
    s32 sectorIndex;
    s32 texelOrigin;
    X3DrawVertex *entry;
    X3PageDraw draw;
    s32 fixedCenterX;
    s32 fixedCenterY;
    XglCamera *camera;
    f32 stretchScale;

    depth = blur->depth;
    centerX = blur->centerX;
    centerY = blur->centerY;
    radius = blur->radius;
    sectorCount = blur->sectorCount;
    stretch = blur->stretch;
    red = blur->red;
    green = blur->green;
    blue = blur->blue;
    alpha = blur->alpha;
    blendMode = blur->blendMode;
    field = blur->field;
    camera = x3_xglStudioSelectGetActiveCamera(0);
    {
        float win[4];

        cameraPageWindow(camera, win);
        windowLeft = win[0];
        windowTop = win[1];
        windowRight = win[2];
        windowBottom = win[3];
    }
    if (x3_xglFilterShouldSkip()) {
        return;
    }
    x3_xglPacketSendFixedHeader();
    if (field) {
        if (x3_xglRenderScaledModeIsOn()) {
            radialBlurCopySet(0x80, 3, windowLeft / 2, windowTop / 2, windowRight / 2, windowBottom / 2);
            x3_drawEnvSendHalfDisplayNextArea();
        } else {
            radialBlurCopySet(0x80, 3, windowLeft, windowTop, windowRight, windowBottom);
            x3_drawEnvSetFieldArea();
        }
    } else {
        radialBlurCopySet(0x80, 3, windowLeft, windowTop, windowRight, windowBottom);
        x3_drawEnvSendLargeArea();
    }

    filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 0);
    x3_pageDrawScissor(&draw, windowLeft, windowRight - 1, windowTop, windowBottom - 1);
    draw.test = DRAW_TEST_GEQUAL;
    draw.colorMask = ZR_WRITE_RGB;
    switch (blendMode) {
    case 3: x3_pageDrawBlend(&draw, 0, 1, 2, 1, alpha); break;
    case 1: x3_pageDrawBlend(&draw, 0, 2, 0, 1, 0x80); break;
    case 2: x3_pageDrawBlend(&draw, 2, 0, 0, 1, 0x80); break;
    default: x3_pageDrawBlend(&draw, 0, 1, 0, 1, 0x80); break;
    }

    /* PORT: the original read the copy at (256, 0) of the work page as a texture of its own that began 256 rows
     * above the page, texel places from 0x1000, held by a region clamp to 0x101..0x1FF on both axes. Here the work
     * page is read with v less 0x1000 and the clamp is applied to each vertex's place. */
    fixedCenterX = centerX << 4;
    fixedCenterY = centerY << 4;
    /* kept: both field arms store 0x1000; the branch decides the emitted code. */
    if (field) {
        texelOrigin = 0x1000;
    } else {
        texelOrigin = 0x1000;
    }
    texelU = x3_interpolateLinearFixed16(centerX, windowLeft, windowRight, 0, 0x100) + texelOrigin;
    texelV = x3_interpolateLinearFixed16(centerY, windowTop, windowBottom, 0, 0x100) + texelOrigin;
    entry = fan;
    filterVertex(entry, fixedCenterX + 0x6FF8, fixedCenterY + 0x71F7, (u32)depth,
                 (u32)red | ((u32)green << 8) | ((u32)blue << 16) | ((u32)alpha << 24), WAVY_BLUR2_U(texelU),
                 WAVY_BLUR2_V(texelV));
    entry++;

    stretchScale = stretch ? (f32)stretch / 10000.0f : 0.0f;
    if (sectorCount <= 500) {
        clampedSectorCount = sectorCount;
        if (clampedSectorCount < 3) {
            clampedSectorCount = 3;
        }
    } else {
        clampedSectorCount = 500;
    }
    radius <<= 4;
    windowLeft <<= 4;
    windowRight <<= 4;
    windowTop <<= 4;
    windowBottom <<= 4;
    {
        const int frameWidth = x3_frame_picture_width();

        for (sectorIndex = 0; sectorIndex < clampedSectorCount; sectorIndex++) {
            f32 angle;
            f32 cosine;
            f32 sine;
            f32 rimScale;
            s32 rimX;
            s32 rimY;
            s32 rimU;
            s32 rimV;
            s32 randomStretch;

            angle = zgs_console_div(6.283184f, (f32)clampedSectorCount) * (f32)sectorIndex;
            sine = x3_xglSin(angle);
            cosine = x3_xglCos(angle);
            randomStretch = (s32)x3_xglSRand() % (__builtin_abs(stretch) + 1);
            rimScale = (f32)randomStretch * stretchScale + 1.0f;
            if (frameWidth > ZR_GAME_WIDTH) {
                rimX = (s32)((f32)radius * cosine * zgs_console_div((f32)ZR_GAME_WIDTH, (f32)frameWidth));
            } else {
                rimX = (f32)radius * cosine;
            }
            rimY = (f32)radius * sine;
            texelU = (f32)rimX * rimScale;
            texelV = (f32)rimY * rimScale;
            texelV += fixedCenterY;
            rimX += fixedCenterX;
            rimY += fixedCenterY;
            rimU = x3_interpolateLinear(texelU + fixedCenterX, windowLeft, windowRight, 0, 0x1000);
            rimV = x3_interpolateLinear(texelV, windowTop, windowBottom, 0, 0x1000);
            /* The rim's colour is the centre's with alpha 0. */
            filterVertex(entry, rimX + 0x6FF8, rimY + 0x71F7, (u32)depth,
                         (u32)red | ((u32)green << 8) | ((u32)blue << 16), WAVY_BLUR2_U(rimU + 0x1000),
                         WAVY_BLUR2_V(rimV + 0x1000));
            entry++;
        }
    }

    /* Close the fan with the first rim vertex. */
    *entry = fan[1];
    entry++;
    x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_FAN, fan, (s32)(entry - fan));
    x3_pageDone();
}

#define SLOT_SIZE 0x54

typedef struct SlotControlBlock {
    u8 filterNumber; /* +0x00: filter number, the index into gSlotHandlers and gSlotReleaseHooks */
    u8 unk01;
    u8 allocIndex; /* +0x02 */
    u8 slotId;     /* +0x03: key compared by slotFindById, 0 when the record is free */
    s32 issuedCount;
    u8 unmodeled_08[0x40 - 0x08];
    s32 doneCount;
    u8 unmodeled_44[0x50 - 0x44];
    u32 controlFlags; /* +0x50 */
} SlotControlBlock;

static SlotControlBlock gFixedSlots[5];

typedef struct {
    u8 p[0x60];
    f32 win[4];
} CAM;

typedef struct {
    s32 unmodeled_00;
    s32 depth;
    s32 offsetX;
    s32 offsetY;
    s32 unmodeled_10[2];
    s32 alpha;
    s32 mode;
    s32 field;
} ScreenQuadRecord;

void x3_drawEnvSetHalfDisplayNext(void);
void x3_drawEnvSetField(void);

/* Screen filter 14, DIR BLUR in the game's filter name list.
 * Screen quad: draws the frame through a blended quad covering the window,
 * shifted by the record's offset and placed at its depth. */
void x3_filterDirBlurDraw(ScreenQuadRecord *quad, XglPacket *packet) {
    s32 depth = quad->depth;
    s32 offsetX = quad->offsetX;
    s32 offsetY = quad->offsetY;
    s32 alpha = quad->alpha;
    s32 mode = quad->mode;
    s32 field = quad->field;
    XglCamera *camera = x3_xglStudioSelectGetActiveCamera(0);
    s32 windowLeft;
    s32 windowTop;
    s32 windowRight;
    s32 windowBottom;
    s32 offsetXY[2];
    X3DrawVertex strip[4];
    X3PageDraw draw;

    (void)packet;
    {
        float win[4];

        cameraPageWindow(camera, win);
        windowLeft = win[0];
        windowTop = win[1];
        windowRight = win[2];
        windowBottom = win[3];
    }
    if (x3_xglFilterShouldSkip()) {
        return;
    }
    if (gFixedSlots[3].unk01 == 0) {
        if (x3_xglRenderScaledModeIsOn()) {
            if (field) {
                x3_drawEnvSetHalfDisplayNext();
            } else {
                x3_drawEnvSetLarge();
            }
        } else {
            if (field) {
                x3_drawEnvSetField();
            } else {
                x3_drawEnvSetLarge();
            }
        }
    } else {
        if (field) {
            x3_drawEnvSetField();
        } else {
            x3_drawEnvSetLarge();
        }
    }
    offsetXY[0] = offsetX;
    offsetXY[1] = -offsetY;
    filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 1);
    draw.test = DRAW_TEST_GEQUAL;
    draw.colorMask = ZR_WRITE_RGB;
    switch (mode) {
    case 1: x3_pageDrawBlendMode(&draw, 1, alpha); break;
    case 2: x3_pageDrawBlendMode(&draw, 2, alpha); break;
    default: x3_pageDrawBlendMode(&draw, 0, alpha); break;
    }
    filterVertex(&strip[0], (windowLeft + offsetXY[0]) * 16 + 0x6FF8, (windowTop + offsetXY[1]) * 16 + 0x71F7,
                 (u32)depth, DRAW_RGBA_NEUTRAL, windowLeft * 16, windowTop * 16);
    filterVertex(&strip[1], (windowRight + offsetXY[0]) * 16 + 0x6FF8, (windowTop + offsetXY[1]) * 16 + 0x71F7,
                 (u32)depth, DRAW_RGBA_NEUTRAL, windowRight * 16, windowTop * 16);
    filterVertex(&strip[2], (windowLeft + offsetXY[0]) * 16 + 0x6FF8, (windowBottom + offsetXY[1]) * 16 + 0x71F7,
                 (u32)depth, DRAW_RGBA_NEUTRAL, windowLeft * 16, windowBottom * 16);
    filterVertex(&strip[3], (windowRight + offsetXY[0]) * 16 + 0x6FF8, (windowBottom + offsetXY[1]) * 16 + 0x71F7,
                 (u32)depth, DRAW_RGBA_NEUTRAL, windowRight * 16, windowBottom * 16);
    x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, strip, 4);
    x3_pageDone();
}

typedef struct TwistRingFilter {
    s32 unk00;
    s32 depth;      /* +0x04: z of every vertex */
    s32 centerX;    /* +0x08 */
    s32 centerY;    /* +0x0C */
    s32 radiusX;    /* +0x10: inner radius */
    s32 radiusY;    /* +0x14 */
    s32 width;      /* +0x18: width of the ring */
    s32 twist;      /* +0x1C: largest twist, in degrees */
    s32 noise;      /* +0x20: range of the random radius offset */
    s32 red;        /* +0x24 */
    s32 green;      /* +0x28 */
    s32 blue;       /* +0x2C */
    s32 alpha;      /* +0x30 */
    s32 blendMode;  /* +0x34 */
    s32 halfHeight; /* +0x38: draws to the half-height page */
} TwistRingFilter;

typedef struct TwistRingVertex {
    s32 red;
    s32 green;
    s32 blue;
    s32 alpha;
    s32 texelX;
    s32 texelY;
    s32 unk18;
    s32 unk1C;
    s32 gsX;
    s32 gsY;
    s32 depth;
    s32 unk2C;
} TwistRingVertex;

#define TWIST_RING_SLICES 36
#define TWIST_RING_SLICE_ANGLE 0.17453289f /* 10 degrees */
#define TWIST_RING_PI 3.1415927f
#define TWIST_RING_TWIST(phase, twist) (x3_xglSin(phase) * (f32)(twist) / 180.0f * TWIST_RING_PI)

/* Clamps a 12.4 texel coordinate into [low, high], keeping 16 units (one texel) of margin at each end. */
static inline s32 twistRingTexel(s32 coord, s32 lowBound, s32 highBound) {
    s32 minimum = (lowBound << 4) + 16;
    s32 result;

    if (coord < minimum) {
        result = minimum;
    } else {
        s32 maximum = (highBound << 4) - 16;

        result = coord;
        if (maximum < result) {
            result = maximum;
        }
    }
    return result;
}

/* Converts a pixel coordinate clamped to [low, high] to 12.4 fixed point, plus bias. */
static inline s32 twistRingGsCoordinate(s32 coord, s32 lowBound, s32 highBound, s32 bias) {
    if (lowBound <= coord) {
        return (((highBound < coord) ? highBound : coord) << 4) + bias;
    }
    return (lowBound << 4) + bias;
}

/* Sets the draw record of a twist-ring copy: blend fields, source and destination rectangles. */
static inline void twistRingSetCopy(s32 blendFix, s32 blendMode, s32 sourceLeft, s32 sourceTop, s32 sourceRight,
                                    s32 sourceBottom, s32 left, s32 top, s32 right, s32 bottom) {
    DrawEnvRecord *record = x3_drawEnvGetRecord();

    record->blendFix = blendFix;
    record->blendMode = blendMode;
    record->sourceRect[0] = sourceLeft;
    record->sourceRect[1] = sourceTop;
    record->sourceRect[2] = sourceRight;
    record->sourceRect[3] = sourceBottom;
    record->destinationRect[0] = left;
    record->destinationRect[1] = top;
    record->destinationRect[2] = right;
    record->destinationRect[3] = bottom;
}

/* Screen filter 13, TORUS in the game's filter name list. */
void x3_filterTorusDraw(TwistRingFilter *filter, XglPacket *vifPacket) {
    s32 depth;
    s32 centerX;
    s32 centerY;
    s32 radiusX;
    s32 radiusY;
    s32 width;
    s32 twist;
    s32 noise;
    s32 red;
    s32 green;
    s32 blue;
    s32 filterAlpha;
    s32 blendMode;
    s32 halfHeight;
    s32 left;
    s32 top;
    s32 right;
    s32 bottom;
    s32 radiusNoise[TWIST_RING_SLICES + 2];
    s32 slice;
    s32 blurPass;

    depth = filter->depth;
    centerX = filter->centerX;
    centerY = filter->centerY;
    radiusX = filter->radiusX;
    radiusY = filter->radiusY;
    width = filter->width;
    twist = filter->twist;
    noise = filter->noise;
    red = filter->red;
    green = filter->green;
    blue = filter->blue;
    filterAlpha = filter->alpha;
    blendMode = filter->blendMode;
    halfHeight = filter->halfHeight;

    {
        XglCamera *camera = x3_xglStudioSelectGetActiveCamera(0);
        float win[4];

        cameraPageWindow(camera, win);
        left = (s32)win[0];
        top = (s32)win[1];
        right = (s32)win[2];
        bottom = (s32)win[3];
    }
    if (x3_xglFilterShouldSkip()) {
        return;
    }
    if (noise < 0) {
        return;
    }
    x3_xglPacketSendFixedHeader();
    if (x3_xglRenderScaledModeIsOn()) {
        if (halfHeight != 0) {
            x3_drawEnvSetHalfDisplayNext();
        } else {
            x3_drawEnvSetLarge();
        }
    } else {
        if (halfHeight != 0) {
            x3_drawEnvSetField();
        } else {
            x3_drawEnvSetLarge();
        }
    }

    for (blurPass = 0; blurPass < 3; blurPass++) {
        twistRingSetCopy(0x81, 3, 0, 0, 0x200, 0x1C0, 0, 0, 0x100, 0xE0);
        x3_drawEnvSendWorkFrameArea();
        gDrawArea.test = DRAW_TEST_GEQUAL;
        gDrawArea.flags.pageOffset = depth;
        twistRingSetCopy(0x80, 3, 0, 0, 0x100, 0xE0, 0, 0, 0x200, 0x1C0);
        x3_drawEnvSendFrameWorkInsetArea();
        gDrawArea.test = DRAW_TEST_ALWAYS;
    }

    {
        X3DrawVertex strip[2 * (3 + 1)];
        X3DrawVertex *vertex;
        X3PageDraw draw;
        s32 vertexCount;
        f32 bandWidth;
        s32 bandCount = 3;
        s32 band;

        x3_drawEnvSetCameraScissor();
        filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 0);
        draw.test = DRAW_TEST_GEQUAL;
        draw.colorMask = ZR_WRITE_RGB;
        switch (blendMode) {
        case 1: x3_pageDrawBlend(&draw, 0, 2, 0, 1, 0); break;
        case 2: x3_pageDrawBlend(&draw, 2, 0, 0, 1, 0); break;
        default: x3_pageDrawBlend(&draw, 0, 1, 0, 1, 0); break;
        }

        bandWidth = zgs_console_div((f32)width, (f32)bandCount);
        for (slice = 0; slice < TWIST_RING_SLICES; slice++) {
            if (noise != 0) {
                radiusNoise[slice] = (s32)x3_xglSRand() % noise;
            } else {
                radiusNoise[slice] = 0;
            }
        }
        radiusNoise[TWIST_RING_SLICES] = radiusNoise[0];
        radiusNoise[TWIST_RING_SLICES + 1] = radiusNoise[1];

        for (slice = 0; slice < TWIST_RING_SLICES; slice++) {
            f32 sine = x3_xglSin((f32)slice * TWIST_RING_SLICE_ANGLE);
            f32 cosine = x3_xglCos((f32)slice * TWIST_RING_SLICE_ANGLE);
            f32 nextSine = x3_xglSin((f32)(slice + 1) * TWIST_RING_SLICE_ANGLE);
            f32 nextCosine = x3_xglCos((f32)(slice + 1) * TWIST_RING_SLICE_ANGLE);

            vertexCount = 0;
            vertex = strip;
            for (band = 0; band <= bandCount; band++) {
                s32 alpha = filterAlpha;
                f32 bandRadiusX = (f32)(radiusX + width / 2) - (f32)(bandCount - band) * bandWidth;
                f32 bandRadiusY = (f32)(radiusY + width / 2) - (f32)(bandCount - band) * bandWidth;
                f32 phase = zgs_console_div(TWIST_RING_PI, (f32)bandCount) * (f32)band;
                s32 x = (s32)((bandRadiusX + (f32)radiusNoise[slice]) * cosine);
                s32 y = (s32)((bandRadiusY + (f32)radiusNoise[slice]) * sine);
                s32 nextX = (s32)((bandRadiusX + (f32)radiusNoise[slice + 1]) * nextCosine);
                s32 nextY = (s32)((bandRadiusY + (f32)radiusNoise[slice + 1]) * nextSine);
                f32 twistSine = x3_xglSin((f32)slice * TWIST_RING_SLICE_ANGLE + TWIST_RING_TWIST(phase, twist));
                f32 twistCosine = x3_xglCos((f32)slice * TWIST_RING_SLICE_ANGLE + TWIST_RING_TWIST(phase, twist));
                f32 nextTwistSine =
                    x3_xglSin((f32)(slice + 1) * TWIST_RING_SLICE_ANGLE + TWIST_RING_TWIST(phase, twist));
                f32 nextTwistCosine =
                    x3_xglCos((f32)(slice + 1) * TWIST_RING_SLICE_ANGLE + TWIST_RING_TWIST(phase, twist));
                s32 offsetX = (s32)(bandRadiusX * twistCosine) << 4;
                s32 offsetY = (s32)(bandRadiusY * twistSine) << 4;
                s32 nextOffsetX = (s32)(bandRadiusX * nextTwistCosine) << 4;
                s32 nextOffsetY = (s32)(bandRadiusY * nextTwistSine) << 4;

                x += centerX;
                y += centerY;
                nextX += centerX;
                nextY += centerY;
                if (band == 0 || band == bandCount) {
                    alpha = 0;
                }

                filterVertex(vertex, twistRingGsCoordinate(x, left, right, 0x6FF8),
                             twistRingGsCoordinate(y, top, bottom, 0x71F7), (u32)depth,
                             (u32)(red & 0xFF) | ((u32)(green & 0xFF) << 8) | ((u32)(blue & 0xFF) << 16) |
                                 ((u32)(alpha & 0xFF) << 24),
                             twistRingTexel((centerX << 4) + offsetX, left, right),
                             twistRingTexel((centerY << 4) + offsetY, top, bottom));
                vertex++;
                vertexCount++;
                filterVertex(vertex, twistRingGsCoordinate(nextX, left, right, 0x6FF8),
                             twistRingGsCoordinate(nextY, top, bottom, 0x71F7), (u32)depth,
                             (u32)(red & 0xFF) | ((u32)(green & 0xFF) << 8) | ((u32)(blue & 0xFF) << 16) |
                                 ((u32)(alpha & 0xFF) << 24),
                             twistRingTexel((centerX << 4) + nextOffsetX, left, right),
                             twistRingTexel((centerY << 4) + nextOffsetY, top, bottom));
                vertex++;
                vertexCount++;
            }

            x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, strip, vertexCount);
        }
    }
    x3_pageDone();
}

void x3_xglObjectRippleDraw(XglObject *object, XglPacket *vifPacket);

/* Screen filter 17, RIPPLE in the game's filter name list. */
void x3_filterRippleDraw(XglObject *object, XglPacket *vifPacket) {
    object->modeId = 1;
    x3_xglObjectRippleDraw(object, vifPacket);
}

/* Screen filter 18, RIPPLE2 in the game's filter name list. */
void x3_filterRipple2Draw(XglObject *object, XglPacket *vifPacket) {
    object->modeId = 2;
    x3_xglObjectRippleDraw(object, vifPacket);
}

typedef struct RingRecord {
    s32 texelX;
    s32 texelY;
    s32 color0;
    s32 color1;
    s32 gsX;
    s32 gsY;
    s32 depth;
    s32 zero;
} RingRecord;

#define RING_SLICES 18
#define RING_SLICE_ANGLE 0.34906578f /* 20 degrees */
#define RING_TWO_PI 6.283184f
#define RING_HALF_PI 1.5707964f
#define RING_FAR 1024.0f

/* Writes the four words of a ring record: texel X and Y, then the two colour words. */
static inline void ringSetTag(RingRecord *tag, s32 firstWord, s32 secondWord, s32 thirdWord, s32 fourthWord) {
    tag->texelX = firstWord;
    tag->texelY = secondWord;
    tag->color0 = thirdWord;
    tag->color1 = fourthWord;
}

/* Sets the count of a ring record, keeping flag bit 0x8000 of texelX. */
static inline void ringSetCount(RingRecord *tag, s32 count) {
    tag->texelX = (tag->texelX & 0x8000) | count;
}

/* Clamps value into [low, high]. */
static inline s32 ringClamp(s32 coord, s32 lowBound, s32 highBound) {
    s32 result;

    if (coord < lowBound) {
        result = lowBound;
    } else {
        result = coord;
        if (highBound < result) {
            result = highBound;
        }
    }
    return result;
}

/* Converts a pixel coordinate clamped to [low, high] to 12.4 fixed point, plus bias. */
static inline s32 ringGsCoordinate(s32 coord, s32 lowBound, s32 highBound, s32 bias) {
    if (lowBound <= coord) {
        return (((highBound < coord) ? highBound : coord) << 4) + bias;
    }
    return (lowBound << 4) + bias;
}

/* Draws the ripple of an XglObject: a ring mesh of RING_SLICES radial slices whose vertices are displaced by damped
 * sines of the x and y phases (modeId 1 along the radius, 2 along both axes), then sent through vifPacket. */
/* The vertices of one slice of the ripple at most: (16 KB less the tag) over 32 bytes, as the original's scratchpad. */
#define RING_VERTEX_MAX 510

void x3_xglObjectRippleDraw(XglObject *object, XglPacket *vifPacket) {
    s32 depth;
    s32 centerX;
    s32 centerY;
    s32 wavelength;
    s32 amplitude;
    s32 extentX;
    s32 extentY;
    s32 phaseStep;
    s32 blendAmount;
    s32 blendMode;
    s32 halfHeight;
    s32 modeId;
    s32 ringStep;
    s32 ringCount;

    depth = object->depth;
    centerX = object->centerX;
    centerY = object->centerY;
    wavelength = object->wavelength;
    amplitude = object->amplitude;
    extentX = object->extentX;
    extentY = object->extentY;
    phaseStep = object->phaseStep;
    blendAmount = object->blendAmount;
    blendMode = object->blendMode;
    halfHeight = object->halfHeight;
    modeId = object->modeId;
    ringStep = wavelength / 8;
    if (ringStep < 6) {
        ringStep = 6;
    }
    if (wavelength < ringStep + 1) {
        return;
    }
    ringCount = ((extentX < extentY) ? extentY : extentX) / ringStep;

    {
        s32 left;
        s32 right;
        s32 top;
        s32 bottom;
        float scaleX;
        float scaleY;
        s32 periodX;
        s32 periodY;
        s32 amplitudeX;
        s32 amplitudeY;
        s32 phaseStepX;
        s32 phaseStepY;
        s32 *phaseX;
        s32 *phaseY;
        s32 curPhaseX;
        s32 curPhaseY;
        float drawPhaseX;
        float drawPhaseY;
        s32 ring;
        float ringStepX;
        float ringStepY;
        s32 slice;
        /* As many vertices as the original's scratchpad held after the tag. */
        static X3DrawVertex strip[RING_VERTEX_MAX];
        X3DrawVertex *cursor;
        X3PageDraw draw;
        s32 vertexCount;
        float angle;
        float nextAngle;
        float sine;
        float cosine;
        float nextSine;
        float nextCosine;

        {
            XglCamera *camera = x3_xglStudioSelectGetActiveCamera(0);
            float win[4];

            cameraPageWindow(camera, win);
            left = (s32)win[0];
            top = (s32)win[1];
            right = (s32)win[2];
            bottom = (s32)win[3];
        }
        scaleX = (extentX < extentY) ? zgs_console_div((float)extentX, (float)extentY) : 1.0f;
        scaleY = (extentY < extentX) ? zgs_console_div((float)extentY, (float)extentX) : 1.0f;
        periodX = (s32)((float)wavelength * scaleX) << 5;
        periodY = (s32)((float)wavelength * scaleY) << 5;
        phaseStepX = (s32)((float)phaseStep * scaleX);
        phaseStepY = (s32)((float)phaseStep * scaleY);
        amplitudeX = (s32)((float)amplitude * scaleX);
        amplitudeY = (s32)((float)amplitude * scaleY);

        phaseX = &object->phaseX;
        phaseY = &object->phaseY;
        curPhaseX = *phaseX;
        curPhaseY = *phaseY;
        if ((object->flags & 0x18) == 0) {
            curPhaseX += phaseStepX;
            curPhaseY += phaseStepY;
            if (curPhaseX >= periodX) {
                curPhaseX -= periodX;
            }
            if (curPhaseX <= -periodX) {
                curPhaseX += periodX;
            }
            if (curPhaseY >= periodY) {
                curPhaseY -= periodY;
            }
            if (curPhaseY <= -periodY) {
                curPhaseY += periodY;
            }
            if (!x3_StepDrawRun) {
                *phaseX = curPhaseX;
                *phaseY = curPhaseY;
            }
        }
        if (zstep_active() && x3_StepShown < 1.0f && (object->flags & 0x18) == 0) {
            const float earlier = 1.0f - x3_StepShown;

            drawPhaseX = (float)curPhaseX - (float)phaseStepX * earlier;
            drawPhaseY = (float)curPhaseY - (float)phaseStepY * earlier;
        } else {
            drawPhaseX = (float)curPhaseX;
            drawPhaseY = (float)curPhaseY;
        }

        if (x3_xglFilterShouldSkip()) {
            return;
        }
        x3_xglPacketSendFixedHeader();
        if (x3_xglRenderScaledModeIsOn() != 0) {
            if (halfHeight != 0) {
                x3_drawEnvSetHalfDisplayNext();
            } else {
                x3_drawEnvSetLarge();
            }
        } else {
            if (halfHeight != 0) {
                x3_drawEnvSetField();
            } else {
                x3_drawEnvSetLarge();
            }
        }

        filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 0);
        x3_pageDrawScissor(&draw, left, right - 1, top, bottom - 1);
        draw.test = DRAW_TEST_GEQUAL;
        draw.colorMask = ZR_WRITE_RGB;
        switch (blendMode) {
        case 1: x3_pageDrawBlendMode(&draw, 1, blendAmount); break;
        case 2: x3_pageDrawBlendMode(&draw, 2, blendAmount); break;
        default: x3_pageDrawBlendMode(&draw, 0, blendAmount); break;
        }

        ringStepX = (float)ringStep * scaleX;
        ringStepY = (float)ringStep * scaleY;

        for (slice = 0; slice < RING_SLICES; slice++) {
            angle = (float)slice * RING_SLICE_ANGLE;
            sine = x3_xglSin(angle);
            cosine = x3_xglCos(angle);
            nextAngle = (float)(slice + 1) * RING_SLICE_ANGLE;
            nextSine = x3_xglSin(nextAngle);
            nextCosine = x3_xglCos(nextAngle);

            vertexCount = 0;
            cursor = strip;
            for (ring = 0; ring <= ringCount; ring++) {
                s32 nextOffsetY;
                s32 offsetX;
                s32 offsetY;
                s32 nextOffsetX;
                s32 ringX;
                s32 nextRingX;
                s32 ringY;
                s32 nextRingY;
                float ringIndex;
                float radiusX;
                float radiusY;
                float sineX;
                float damping;
                float waveX;
                float sineY;
                float waveY;
                s32 maxTexelX;
                s32 maxTexelY;

                maxTexelX = (right << 4) - 16;
                maxTexelY = (bottom << 4) - 16;
                ringIndex = (float)ring;
                nextOffsetY = 0;
                nextOffsetX = 0;
                offsetY = 0;
                offsetX = 0;
                radiusX = ringIndex * ringStepX;
                radiusY = ringIndex * ringStepY;
                if (RING_FAR < radiusX) {
                    continue;
                }
                if (RING_FAR < radiusY) {
                    continue;
                }

                sineX = x3_xglSin((zgs_console_div(RING_TWO_PI, (float)periodX)) *
                                  (-drawPhaseX + radiusX * 16.0f + (float)periodX));
                damping = (zgs_console_div(RING_HALF_PI, (float)ringCount)) * ringIndex;
                waveX = ((float)(amplitudeX << 4) * sineX) * x3_xglCos(damping);
                sineY = x3_xglSin((zgs_console_div(RING_TWO_PI, (float)periodY)) *
                                  (-drawPhaseY + radiusY * 16.0f + (float)periodY));
                waveY = ((float)(amplitudeY << 4) * sineY) * x3_xglCos(damping);

                switch (modeId) {
                case 1:
                default:
                    if (ring != 0) {
                        offsetX = (s32)(cosine * waveX);
                        offsetY = (s32)(sine * waveY);
                        nextOffsetX = (s32)(nextCosine * waveX);
                        nextOffsetY = (s32)(nextSine * waveY);
                    }
                    break;
                case 2:
                    nextOffsetY = (s32)waveY;
                    nextOffsetX = (s32)waveX;
                    offsetX = nextOffsetX;
                    offsetY = nextOffsetY;
                    break;
                }

                ringX = (s32)(radiusX * cosine);
                ringY = (s32)(radiusY * sine);
                nextRingX = (s32)(radiusX * nextCosine);
                nextRingY = (s32)(radiusY * nextSine);
                ringX += centerX;
                ringY += centerY;
                nextRingX += centerX;
                nextRingY += centerY;
                if (ringX < -ringStep || ringStep + 0x200 < ringX) {
                    if (nextRingX < -ringStep || ringStep + 0x200 < nextRingX) {
                        continue;
                    }
                }
                if (ringY < -ringStep || ringStep + 0x1C0 < ringY) {
                    if (nextRingY < -ringStep || ringStep + 0x1C0 < nextRingY) {
                        continue;
                    }
                }
                /* B47: the original wrote past its 16 KB scratchpad with more ring vertices than it held. */
                if (vertexCount + 2 > RING_VERTEX_MAX) {
                    break;
                }

                filterVertex(cursor, ringGsCoordinate(ringX, left, right, 0x6FF8),
                             ringGsCoordinate(ringY, top, bottom, 0x71F7), (u32)depth, DRAW_RGBA_NEUTRAL,
                             ringClamp((ringX << 4) + offsetX, (left << 4) + 16, maxTexelX),
                             ringClamp((ringY << 4) + offsetY, (top << 4) + 16, maxTexelY));
                cursor++;
                vertexCount++;
                filterVertex(cursor, ringGsCoordinate(nextRingX, left, right, 0x6FF8),
                             ringGsCoordinate(nextRingY, top, bottom, 0x71F7), (u32)depth, DRAW_RGBA_NEUTRAL,
                             ringClamp((nextRingX << 4) + nextOffsetX, (left << 4) + 16, maxTexelX),
                             ringClamp((nextRingY << 4) + nextOffsetY, (top << 4) + 16, maxTexelY));
                cursor++;
                vertexCount++;
            }

            if (vertexCount != 0) {
                x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, strip, vertexCount);
            }
        }
        x3_pageDone();
    }
}

typedef struct ScrollWaveFilter {
    u8 unmodeled_00[4];
    s32 vertexZ;   /* +0x04 */
    s32 size;      /* +0x08: wave period and amplitude scale */
    s32 speedX;    /* +0x0C */
    s32 speedY;    /* +0x10 */
    s32 alpha;     /* +0x14 */
    s32 blendMode; /* +0x18 */
    s32 field;     /* +0x1C */
    u8 unmodeled_20[0x20];
    s32 scrollX; /* +0x40 */
    s32 scrollY; /* +0x44 */
    u8 unmodeled_48[8];
    u32 flags; /* +0x50 */
} ScrollWaveFilter;

typedef struct WaveVertex {
    s32 s;
    s32 t;
    s32 u;
    s32 v;
    s32 x;
    s32 y;
    s32 z;
    s32 w;
} WaveVertex;

/* Converts value to 12.4 fixed point and folds it into [low, high]: reflects below low, wraps above high. */
static inline s32 waveWrap(s32 coord, s32 lowBound, s32 highBound) {
    s32 scaled;

    if (coord < lowBound) {
        scaled = ((lowBound - coord) + lowBound) * 16;
    } else {
        scaled = coord * 16;
        if (highBound < coord) {
            scaled = (highBound - coord % highBound) * 16;
        }
    }
    return scaled;
}

/* As waveWrap, for the next cell (value + 8). */
static inline s32 waveWrapNext(s32 coord, s32 lowBound, s32 highBound) {
    if (coord + 8 < lowBound) {
        return ((lowBound - (coord + 8)) + lowBound) * 16;
    }
    if (coord + 8 <= highBound) {
        return (coord + 8) * 16;
    }
    return (highBound - (coord + 8) % highBound) * 16;
}

/* Screen filter 19, DISTORT in the game's filter name list.
 * Scrolling wave filter: advances the scroll unless flags bits 3 and 4 freeze it, then draws the
 * screen as strips whose texture coordinates follow two sine tables. */
void x3_filterDistortDraw(ScrollWaveFilter *filter, XglPacket *packet) {
    s32 vertexZ;
    s32 waveSize;
    s32 period;
    s32 speedX;
    s32 speedY;
    s32 alpha;
    s32 blendMode;
    s32 field;
    s32 *scrollX;
    s32 *scrollY;
    XglCamera *camera;
    s32 left;
    s32 top;
    s32 right;
    s32 bottom;
    s32 columnWave[65 * 8];
    s32 rowWave[57 * 8];
    X3DrawVertex strip[65 * 2];
    X3DrawVertex *vertex;
    X3PageDraw draw;
    s32 vertexCount;
    s32 x;
    s32 y;
    s32 nextY;

    waveSize = filter->size;
    vertexZ = filter->vertexZ;
    period = waveSize * 32;
    scrollX = &filter->scrollX;
    scrollY = &filter->scrollY;
    speedX = filter->speedX;
    speedY = filter->speedY;
    alpha = filter->alpha;
    blendMode = filter->blendMode;
    field = filter->field;
    camera = x3_xglStudioSelectGetActiveCamera(0);
    {
        float win[4];

        cameraPageWindow(camera, win);
        left = win[0];
        top = win[1];
        right = win[2];
        bottom = win[3];
    }
    {
        s32 curScrollX = *scrollX;
        s32 curScrollY = *scrollY;

        if ((filter->flags & 0x18) == 0) { /* bits 3 and 4: frozen */
            curScrollX += speedX;
            curScrollY += speedY;
            if (curScrollX >= period) {
                curScrollX -= period;
            }
            if (curScrollY >= period) {
                curScrollY -= period;
            }
            if (!x3_StepDrawRun) {
                *scrollX = curScrollX;
                *scrollY = curScrollY;
            }
        }
        if (x3_xglFilterShouldSkip()) {
            return;
        }
        if (x3_xglRenderScaledModeIsOn()) {
            if (field) {
                x3_drawEnvSetHalfDisplayNext();
            } else {
                x3_drawEnvSetLarge();
            }
        } else {
            if (field) {
                x3_drawEnvSetField();
            } else {
                x3_drawEnvSetLarge();
            }
        }
        filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 0);
        draw.test = DRAW_TEST_GEQUAL;
        draw.colorMask = ZR_WRITE_RGB;
        switch (blendMode) {
        case 1: x3_pageDrawBlendMode(&draw, 1, alpha); break;
        case 2: x3_pageDrawBlendMode(&draw, 2, alpha); break;
        default: x3_pageDrawBlendMode(&draw, 0, alpha); break;
        }
        if (zstep_active() && x3_StepShown < 1.0f && (filter->flags & 0x18) == 0) {
            const f32 earlier = 1.0f - x3_StepShown;
            const s32 nowPxX = filterFloorDiv32(curScrollX);
            const s32 nowPxY = filterFloorDiv32(curScrollY);
            const s32 deltaPxX = nowPxX - filterFloorDiv32(curScrollX - speedX);
            const s32 deltaPxY = nowPxY - filterFloorDiv32(curScrollY - speedY);
            const f32 scrollPxX = (f32)nowPxX - (f32)deltaPxX * earlier;
            const f32 scrollPxY = (f32)nowPxY - (f32)deltaPxY * earlier;

            for (x = 0; x < 513; x += 8) {
                columnWave[x] = (s32)((f32)(waveSize / 2) *
                                      x3_xglSin(zgs_console_div(((f32)x + scrollPxX) * 6.283184f, (f32)waveSize)));
            }
            for (y = 0; y < 449; y += 8) {
                rowWave[y] = (s32)((f32)(waveSize / 2) *
                                   x3_xglSin(zgs_console_div(((f32)y + scrollPxY) * 6.283184f, (f32)waveSize)));
            }
        } else {
            for (x = 0; x < 513; x += 8) {
                columnWave[x] = (s32)((f32)(waveSize / 2) *
                                      x3_xglSin(zgs_console_div((f32)(x + (curScrollX >> 5)) * 6.283184f,
                                                                (f32)waveSize)));
            }
            for (y = 0; y < 449; y += 8) {
                rowWave[y] = (s32)((f32)(waveSize / 2) *
                                   x3_xglSin(zgs_console_div((f32)(y + (curScrollY >> 5)) * 6.283184f, (f32)waveSize)));
            }
        }
    }
    for (y = 0; y < 448; y = nextY) {
        nextY = y + 8;
        vertex = strip;
        vertexCount = 0;
        for (x = 0; x < 513; x += 8) {
            filterVertex(vertex, (x << 4) + 0x6FF8, y * 16 + 0x71F7, (u32)vertexZ, DRAW_RGBA_NEUTRAL,
                         waveWrap(x + columnWave[x], left, right), waveWrap(y + rowWave[y], top, bottom));
            vertex++;
            vertexCount++;
            filterVertex(vertex, (x << 4) + 0x6FF8, nextY * 16 + 0x71F7, (u32)vertexZ, DRAW_RGBA_NEUTRAL,
                         waveWrap(x + columnWave[x], left, right), waveWrapNext(y + rowWave[y + 8], top, bottom));
            vertex++;
            vertexCount++;
        }
        x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, strip, vertexCount);
    }
    x3_pageDone();
}

typedef struct GlobalScrollWaveFilter {
    u8 unmodeled_00[4];
    s32 depth;      /* +0x04: the z word of each vertex */
    s32 wavelength; /* +0x08: in pixels; the scroll wraps at wavelength * 32 */
    s32 amplitude;  /* +0x0C: in pixels */
    s32 speedX;     /* +0x10: scroll step, 1/32 pixel */
    s32 speedY;     /* +0x14 */
    s32 alpha;      /* +0x18: the high word of the alpha register */
    s32 blendMode;  /* +0x1C: 1 and 2 select their own blend codes */
    s32 field;      /* +0x20: nonzero draws the half-height variant */
    u8 unmodeled_24[0x50 - 0x24];
    u32 unk50_0 : 3;
    u32 stopped : 1; /* +0x50: bits 3 and 4 freeze the scroll */
    u32 paused : 1;
    u32 unk50_5 : 27;
} GlobalScrollWaveFilter;

extern s32 x3_gXglWaveScrollX;
extern s32 x3_gXglWaveScrollY;

#define WAVE_COORDINATE(coordinate, near, far)                                                                         \
    (((coordinate) < (near)   ? (near) - (coordinate) + (near)                                                         \
      : (coordinate) <= (far) ? (coordinate)                                                                           \
                              : (far) - (coordinate) % (far)) *                                                        \
     16)

/* Screen filter 20, SWELL in the game's filter name list.
 * Wave filter like filterDistortDraw, but its scroll is kept in the globals gXglWaveScrollX (x) and gXglWaveScrollY (y)
 * and the wavelength is the scroll period. */
void x3_filterSwellDraw(GlobalScrollWaveFilter *filter, XglPacket *packet) {
    s32 shiftByColumn[520];
    s32 shiftByRow[456];
    XglCamera *camera;
    s32 depth;
    s32 wavelength;
    s32 amplitude;
    s32 speedX;
    s32 speedY;
    s32 alpha;
    s32 blendMode;
    s32 field;
    s32 left;
    s32 top;
    s32 right;
    s32 bottom;
    s32 scrollLimit;
    s32 x;
    s32 y;
    s32 vertexCount;
    X3DrawVertex strip[65 * 2];
    X3DrawVertex *entry;
    X3PageDraw draw;

    depth = filter->depth;
    wavelength = filter->wavelength;
    scrollLimit = wavelength << 5;
    amplitude = filter->amplitude;
    speedX = filter->speedX;
    speedY = filter->speedY;
    alpha = filter->alpha;
    blendMode = filter->blendMode;
    field = filter->field;
    camera = x3_xglStudioSelectGetActiveCamera(0);
    {
        float win[4];

        cameraPageWindow(camera, win);
        left = win[0];
        top = win[1];
        right = win[2];
        bottom = win[3];
    }

    if (!x3_StepDrawRun && !(filter->stopped || filter->paused)) {
        x3_gXglWaveScrollX += speedX;
        x3_gXglWaveScrollY += speedY;
        if (x3_gXglWaveScrollX >= scrollLimit) {
            x3_gXglWaveScrollX -= scrollLimit;
        }
        if (x3_gXglWaveScrollY >= scrollLimit) {
            x3_gXglWaveScrollY -= scrollLimit;
        }
    }
    if (x3_xglFilterShouldSkip()) {
        return;
    }
    if (x3_xglRenderScaledModeIsOn()) {
        if (field) {
            x3_drawEnvSetHalfDisplayNext();
        } else {
            x3_drawEnvSetLarge();
        }
    } else {
        if (field) {
            x3_drawEnvSetField();
        } else {
            x3_drawEnvSetLarge();
        }
    }

    filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 0);
    draw.test = DRAW_TEST_GEQUAL;
    draw.colorMask = ZR_WRITE_RGB;
    switch (blendMode) {
    case 1: x3_pageDrawBlendMode(&draw, 1, alpha); break;
    case 2: x3_pageDrawBlendMode(&draw, 2, alpha); break;
    default: x3_pageDrawBlendMode(&draw, 0, alpha); break;
    }

    if (zstep_active() && x3_StepShown < 1.0f && !(filter->stopped || filter->paused)) {
        const f32 earlier = 1.0f - x3_StepShown;
        const s32 nowPxX = filterFloorDiv32(x3_gXglWaveScrollX);
        const s32 nowPxY = filterFloorDiv32(x3_gXglWaveScrollY);
        const s32 deltaPxX = nowPxX - filterFloorDiv32(x3_gXglWaveScrollX - speedX);
        const s32 deltaPxY = nowPxY - filterFloorDiv32(x3_gXglWaveScrollY - speedY);
        const f32 scrollPxX = (f32)nowPxX - (f32)deltaPxX * earlier;
        const f32 scrollPxY = (f32)nowPxY - (f32)deltaPxY * earlier;

        for (x = 0; x <= 512; x += 8) {
            shiftByColumn[x] = (f32)amplitude *
                               x3_xglSin(zgs_console_div(((f32)x + scrollPxX) * 6.283184f, (f32)wavelength));
        }
        for (y = 0; y <= 448; y += 8) {
            shiftByRow[y] = (f32)amplitude *
                            x3_xglSin(zgs_console_div(((f32)y + scrollPxY) * 6.283184f, (f32)wavelength));
        }
    } else {
        for (x = 0; x <= 512; x += 8) {
            shiftByColumn[x] = (f32)amplitude *
                               x3_xglSin(zgs_console_div((f32)(x + (x3_gXglWaveScrollX >> 5)) * 6.283184f,
                                                         (f32)wavelength));
        }
        for (y = 0; y <= 448; y += 8) {
            shiftByRow[y] = (f32)amplitude *
                            x3_xglSin(zgs_console_div((f32)(y + (x3_gXglWaveScrollY >> 5)) * 6.283184f,
                                                      (f32)wavelength));
        }
    }

    for (y = 0; y < 448; y += 8) {
        entry = strip;
        vertexCount = 0;
        for (x = 0; x <= 512; x += 8) {
            filterVertex(entry, (x << 4) + 0x6FF8, (y << 4) + 0x71F7, (u32)depth, DRAW_RGBA_NEUTRAL,
                         WAVE_COORDINATE(x + shiftByRow[y], left, right),
                         WAVE_COORDINATE(y + shiftByColumn[x], top, bottom));
            entry++;
            vertexCount++;
            filterVertex(entry, (x << 4) + 0x6FF8, ((y + 8) << 4) + 0x71F7, (u32)depth, DRAW_RGBA_NEUTRAL,
                         WAVE_COORDINATE(x + shiftByRow[y + 8], left, right),
                         WAVE_COORDINATE(y + shiftByColumn[x] + 8, top, bottom));
            entry++;
            vertexCount++;
        }
        x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, strip, vertexCount);
    }
    x3_pageDone();
}

typedef struct FrameDrawParams {
    u8 unk00[4];
    s32 focusDepth;
    s32 count;
    s32 alpha;
    s32 enabled;
} FrameDrawParams;

/* Fills a draw record for a copy: blend fields, source (0,0)-(srcW,srcH) and destination (0,0)-(dstW,dstH). */
static inline void drawRecordFill(DrawEnvRecord *record, s32 blendFix, s32 blendMode, s32 srcW, s32 srcH, s32 dstW,
                                  s32 dstH) {
    record->blendFix = blendFix;
    record->blendMode = blendMode;
    record->sourceRect[0] = 0;
    record->sourceRect[1] = 0;
    record->sourceRect[2] = srcW;
    record->sourceRect[3] = srcH;
    record->destinationRect[0] = 0;
    record->destinationRect[1] = 0;
    record->destinationRect[2] = dstW;
    record->destinationRect[3] = dstH;
}

/* Screen filter 21, DOF in the game's filter name list.
 * Frame pass: `count` (at most 10) rounds of a half-size fill and a blended copy back to full size;
 * `enabled` selects the variant that first prepares the work page. */
void x3_filterDofDraw(FrameDrawParams *frameParams) {
    DrawEnvRecord *enabledShrinkRecord;
    DrawEnvRecord *enabledExpandRecord;
    DrawEnvRecord *shrinkRecord;
    DrawEnvRecord *expandRecord;
    DrawEnvRecord *fullSizeRecord;
    s32 enabled;
    s32 focusDepth;
    s32 count;
    s32 alpha;
    s32 i;

    focusDepth = frameParams->focusDepth;
    count = frameParams->count;
    alpha = frameParams->alpha;
    enabled = frameParams->enabled;
    if (x3_xglFilterShouldSkip()) {
        return;
    }
    if (count < 0) {
        return;
    }
    count = (count > 10) ? 10 : count;
    x3_xglPacketSendFixedHeader();
    x3_drawEnvSetLarge();
    if (enabled != 0) {
        x3_drawRectOnPageNoFba(x3_gRenderStateBlock.work_buffer_base, 0, 0, 0x200, 0x1C0);
        x3_drawRectOnPageDepth(x3_gRenderStateBlock.work_buffer_base, focusDepth, 0, 0, 0x200, 0x1C0);
        for (i = 0; i < count; i++) {
            enabledShrinkRecord = x3_drawEnvGetRecord();
            drawRecordFill(enabledShrinkRecord, 0x80, 3, 0x200, 0x1C0, 0x100, 0xE0);
            x3_drawEnvSendWorkFrameArea();
            gDrawArea.test = 0x34000;
            enabledExpandRecord = x3_drawEnvGetRecord();
            drawRecordFill(enabledExpandRecord, alpha, 0, 0x100, 0xE0, 0x200, 0x1C0);
            x3_drawEnvSendFrameWorkInsetArea();
            gDrawArea.test = 0x30000;
        }
    } else if (count > 0) {
        for (i = count; i != 0; i--) {
            shrinkRecord = x3_drawEnvGetRecord();
            drawRecordFill(shrinkRecord, 0x81, 3, 0x200, 0x1C0, 0x100, 0xE0);
            x3_drawEnvSendWorkFrameArea();
            gDrawArea.test = 0x50000;
            gDrawArea.flags.pageOffset = focusDepth;
            expandRecord = x3_drawEnvGetRecord();
            drawRecordFill(expandRecord, alpha, 0, 0x100, 0xE0, 0x200, 0x1C0);
            x3_drawEnvSendFrameWorkInsetArea();
            gDrawArea.test = 0x30000;
        }
    }
    x3_drawEnvSetCameraScissor();
    fullSizeRecord = x3_drawEnvGetRecord();
    drawRecordFill(fullSizeRecord, 0x80, 3, 0x200, 0x1C0, 0x200, 0x1C0);
    /* kept: the do/while(0) around the last call decides the emitted order */
    do {
        x3_drawEnvSendWorkDisplayArea();
    } while (0);
}

typedef struct NoiseFilter {
    u8 unmodeled_00[4];
    s32 drawFlags;   /* +0x04: copied to the draw area's +0x68 word */
    s32 count;       /* +0x08: points drawn, low 14 bits */
    s32 red;         /* +0x0C: the colour 1, 2, 3 asks for a random colour per point */
    s32 green;       /* +0x10 */
    s32 blue;        /* +0x14 */
    s32 blendAmount; /* +0x18: fixed alpha */
    s32 blendMode;   /* +0x1C */
    s32 shape;       /* +0x20: 0 whole screen, 1 rectangle, 2 ellipse */
    s32 centerX;     /* +0x24 */
    s32 centerY;     /* +0x28 */
    s32 radiusX;     /* +0x2C */
    s32 radiusY;     /* +0x30 */
} NoiseFilter;

#define NOISE_TILE_SIZE 128
#define NOISE_BATCH 500 /* points of one packet, two quadwords each */
#define NOISE_CELL 64   /* side of one screen tile, in pixels */
#define NOISE_ELLIPSE_POINTS 37
#define NOISE_CELL_LOW(cell) ((cell) * NOISE_CELL)
#define NOISE_CELL_HIGH(cell) (((cell) + 1) * NOISE_CELL)
/* Random value in [0, limit) from xglSRand. */
static inline s32 noiseRandomBelow(s32 limit) {
    u32 value;

    value = x3_xglSRand();
    value %= limit;
    return (u16)value;
}

/* Sets the draw record of a noise copy: blend fields, source and destination rectangles. */
static inline void noiseQueueCopy(s32 blendAmount, s32 blendMode, s32 sourceLeft, s32 sourceTop, s32 sourceRight,
                                  s32 sourceBottom, s32 left, s32 top, s32 right, s32 bottom) {
    DrawEnvRecord *drawRecord = x3_drawEnvGetRecord();

    drawRecord->blendFix = blendAmount;
    drawRecord->blendMode = blendMode;
    drawRecord->sourceRect[0] = sourceLeft;
    drawRecord->sourceRect[1] = sourceTop;
    drawRecord->sourceRect[2] = sourceRight;
    drawRecord->sourceRect[3] = sourceBottom;
    drawRecord->destinationRect[0] = left;
    drawRecord->destinationRect[1] = top;
    drawRecord->destinationRect[2] = right;
    drawRecord->destinationRect[3] = bottom;
}

/* Screen filter 22, NOISE in the game's filter name list.
 * Noise filter: queues random points (or random colours when red, green and blue are 1, 2, 3) and
 * copies the frame back through one of three shapes: 0 whole screen, 1 rectangle, 2 ellipse. */
void x3_filterNoiseDraw(NoiseFilter *filter, XglPacket *packet) {
    s32 drawFlags;
    s32 pointCount;
    s32 red;
    s32 green;
    s32 blue;
    s32 blendAmount;
    s32 blendMode;
    s32 shape;
    s32 centerX;
    s32 centerY;
    s32 radiusX;
    s32 radiusY;
    u32 pointsLeft;
    s32 queuedPoints = 0;
    static X3DrawVertex points[NOISE_BATCH];
    X3DrawVertex *entry;
    X3DrawVertex tile[2];
    X3PageDraw draw;
    s32 row;
    s32 column;
    s32 ellipseSegment;
    s32 x;
    s32 y;
    XglCamera *camera;
    s32 windowLeft;
    s32 windowTop;
    s32 windowRight;
    s32 windowBottom;

    drawFlags = filter->drawFlags;
    pointCount = filter->count & 0x3FFF;
    red = filter->red;
    green = filter->green;
    blue = filter->blue;
    blendAmount = filter->blendAmount;
    blendMode = filter->blendMode;
    shape = filter->shape;
    centerX = filter->centerX;
    centerY = filter->centerY;
    radiusX = filter->radiusX;
    radiusY = filter->radiusY;
    if (x3_xglFilterShouldSkip()) {
        return;
    }
    if (pointCount <= 0) {
        return;
    }
    if (shape != 0) {
        if (radiusX <= 0) {
            return;
        }
        if (radiusY <= 0) {
            return;
        }
    }

    x3_xglPacketSendFixedHeader();
    x3_drawRectOnPageColour(RENDER_PAGES.texture_base, 0, 0, 0, 0x100, 0x100);
    x3_drawRectOnPageNoFba(RENDER_PAGES.texture_base, 0, 0, 0x100, 0x100);

    /* The points into the 128 x 128 corner of the spare page, all four channels written. */
    filterDrawValues(&draw, RENDER_PAGES.texture_base, -1, 0);
    draw.test = DRAW_TEST_ALWAYS;
    entry = points;
    pointsLeft = pointCount;
    do {
        u32 rgba;

        x = noiseRandomBelow(NOISE_TILE_SIZE + 1);
        y = noiseRandomBelow(NOISE_TILE_SIZE + 1);
        if (red == 1 && green == 2 && blue == 3) {
            rgba = x3_xglSRand() & 0xFF;
            rgba |= (x3_xglSRand() & 0xFF) << 8;
            rgba |= (x3_xglSRand() & 0xFF) << 16;
        } else {
            rgba = (u32)(red & 0xFF) | ((u32)(green & 0xFF) << 8) | ((u32)(blue & 0xFF) << 16);
        }
        filterVertex(entry, (x << 4) + 0x6FF8, (y << 4) + 0x71F7, 0, rgba | 0x80000000u, 0, 0);
        queuedPoints++;
        entry++;
        if ((u32)queuedPoints >= NOISE_BATCH) {
            x3_pageDrawPrimitives(&draw, X3_DRAW_POINTS, points, NOISE_BATCH);
            queuedPoints = 0;
            entry = points;
        }
    } while (--pointsLeft);
    if (queuedPoints) {
        x3_pageDrawPrimitives(&draw, X3_DRAW_POINTS, points, queuedPoints);
    }

    camera = x3_xglStudioSelectGetActiveCamera(0);
    {
        float win[4];

        cameraPageWindow(camera, win);
        windowLeft = win[0];
        windowTop = win[1];
        windowRight = win[2];
        windowBottom = win[3];
    }
    /* The work page tiled with random quarters of the points' corner, 64 pixels a tile, within the window. */
    x3_drawEnvSetCameraScissor();
    filterDrawValues(&draw, RENDER_PAGES.work_buffer_base, RENDER_PAGES.texture_base, 1);
    x3_pageDrawScissor(&draw, windowLeft, windowRight - 1, windowTop, windowBottom - 1);
    draw.test = DRAW_TEST_ALWAYS;
    for (row = 0; row < 7; row++) {
        for (column = 0; column < 8; column++) {
            /* The quarter's texel corner, in sixteenths: 0 or 0x400 across and down. */
            s32 quarter = (s32)x3_xglSRand() & 3;
            s32 u = (quarter & 1) ? 0x400 : 0;
            s32 v = (quarter & 2) ? 0x400 : 0;

            filterVertex(&tile[0], (NOISE_CELL_LOW(column) << 4) + 0x6FF8, (NOISE_CELL_LOW(row) << 4) + 0x71F7, 0,
                         DRAW_RGBA_NEUTRAL, u, v);
            filterVertex(&tile[1], (NOISE_CELL_HIGH(column) << 4) + 0x6FF8, (NOISE_CELL_HIGH(row) << 4) + 0x71F7, 0,
                         DRAW_RGBA_NEUTRAL, u + 0x400, v + 0x400);
            x3_pageDrawPrimitives(&draw, X3_DRAW_SPRITES, tile, 2);
        }
    }

    switch (shape) {
    case 0:
        gDrawArea.test = 0x5000D;
        gDrawArea.flags.pageOffset = drawFlags;
        noiseQueueCopy(blendAmount, blendMode, 0, 0, 512, 448, 0, 0, 512, 448);
        x3_drawEnvSendWorkDisplayArea();
        gDrawArea.test = DRAW_TEST_ALWAYS;
        break;
    case 1: {
        s32 left = centerX - radiusX;
        s32 top = centerY - radiusY;
        s32 right = centerX + radiusX;
        s32 bottom = centerY + radiusY;

        if (left < 0) {
            left = 0;
        }
        if (right > 512) {
            right = 512;
        }
        if (top < 0) {
            top = 0;
        }
        if (bottom > 448) {
            bottom = 448;
        }
        x3_drawRectOnPageFba(x3_gRenderStateBlock.display_buffer_base, 0, 0, 512, 448);
        x3_drawRectOnPageNoFba(x3_gRenderStateBlock.display_buffer_base, left, top, right, bottom);
        gDrawArea.test = 0x5400D;
        gDrawArea.flags.pageOffset = drawFlags;
        noiseQueueCopy(blendAmount, blendMode, 0, 0, 512, 448, 0, 0, 512, 448);
        x3_drawEnvSendWorkDisplayArea();
        gDrawArea.test = DRAW_TEST_ALWAYS;
        break;
    }
    case 2: {
        f32 angle;
        f32 sine;
        f32 cosine;

        x3_drawRectOnPageFba(x3_gRenderStateBlock.display_buffer_base, 0, 0, 512, 448);
        /* The ellipse's alpha cleared on the display (the mask cleared), as a fan from the centre. */
        {
            X3DrawVertex fan[NOISE_ELLIPSE_POINTS + 1];

            filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, -1, 0);
            draw.test = DRAW_TEST_ALWAYS;
            draw.colorMask = ZR_WRITE_A;
            draw.maskWrite = ZR_MASK_CLEAR;
            filterVertex(&fan[0], (centerX << 4) + 0x6FF8, (centerY << 4) + 0x71F7, 0, 0, 0, 0);
            for (ellipseSegment = 0; ellipseSegment < NOISE_ELLIPSE_POINTS; ellipseSegment++) {
                angle = (f32)ellipseSegment * 0.17453289f; /* 10 degrees per segment */
                sine = x3_xglSin(angle);
                cosine = x3_xglCos(angle);
                x = (s32)((f32)radiusX * cosine);
                y = (s32)((f32)radiusY * sine);
                x += centerX;
                y += centerY;
                filterVertex(&fan[ellipseSegment + 1], (x << 4) + 0x6FF8, (y << 4) + 0x71F7, 0, 0, 0, 0);
            }
            x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_FAN, fan, NOISE_ELLIPSE_POINTS + 1);
            x3_pageDone();
        }
        gDrawArea.test = 0x5400D;
        gDrawArea.flags.pageOffset = drawFlags;
        noiseQueueCopy(blendAmount, blendMode, 0, 0, 512, 448, 0, 0, 512, 448);
        x3_drawEnvSendWorkDisplayArea();
        gDrawArea.test = DRAW_TEST_ALWAYS;
        break;
    }
    }
    x3_pageDone();
}

typedef struct LineJitterFilter {
    s32 unk00;
    s32 depth;      /* +0x04: z of every vertex */
    s32 vertical;   /* +0x08: 1 = columns shifted vertically, otherwise rows shifted horizontally */
    s32 range;      /* +0x0C: range of the random shift, in pixels */
    s32 chance;     /* +0x10: percentage of shifted lines */
    s32 fixedAlpha; /* +0x14: fixed alpha of the blend */
    s32 blendMode;  /* +0x18 */
    s32 halfHeight; /* +0x1C: draws to the half-height page */
} LineJitterFilter;

#define LINE_JITTER_WIDTH 0x200
#define LINE_JITTER_HEIGHT 0x1C0
#define LINE_JITTER_COLUMNS (LINE_JITTER_WIDTH / 2)
#define LINE_JITTER_ROWS (LINE_JITTER_HEIGHT / 2)
#define LINE_JITTER_GS_X(x) (((x) << 4) + 0x6FF8)
#define LINE_JITTER_GS_Y(y) (((y) << 4) + 0x71F7)
#define LINE_JITTER_ADD_VERTEX(texX, texY, screenX, screenY)                                                           \
    filterVertex(vertex, LINE_JITTER_GS_X(screenX), LINE_JITTER_GS_Y(screenY), (u32)depth, DRAW_RGBA_NEUTRAL,          \
                 (texX) << 4, (texY) << 4);                                                                            \
    vertex++;                                                                                                          \
    vertexCount++

/* Screen filter 23, NOISE2 in the game's filter name list. */
void x3_filterNoise2Draw(LineJitterFilter *filter, XglPacket *vifPacket) {
    s32 depth = filter->depth;
    s32 vertical = filter->vertical;
    s32 shiftRange = filter->range;
    s32 chance = filter->chance;
    s32 fixedAlpha = filter->fixedAlpha;
    s32 blendMode = filter->blendMode;
    s32 halfHeight = filter->halfHeight;
    s32 line;

    if (x3_xglFilterShouldSkip()) {
        return;
    }
    if (chance <= 0) {
        return;
    }
    if (shiftRange <= 0) {
        return;
    }
    if (x3_xglRenderScaledModeIsOn()) {
        if (halfHeight) {
            x3_drawEnvSetHalfDisplayNext();
        } else {
            x3_drawEnvSetLarge();
        }
    } else {
        if (halfHeight) {
            x3_drawEnvSetField();
        } else {
            x3_drawEnvSetLarge();
        }
    }

    {
        X3DrawVertex strip[4];
        X3DrawVertex *vertex;
        X3PageDraw draw;
        s32 vertexCount;

        filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 0);
        draw.test = DRAW_TEST_GEQUAL;
        draw.colorMask = ZR_WRITE_RGB;
        switch (blendMode) {
        case 1: x3_pageDrawBlendMode(&draw, 1, fixedAlpha); break;
        case 2: x3_pageDrawBlendMode(&draw, 2, fixedAlpha); break;
        default: x3_pageDrawBlendMode(&draw, 0, fixedAlpha); break;
        }
        vertexCount = 0;

        if (vertical == 1) {
            for (line = 0; line < LINE_JITTER_COLUMNS; line++) {
                s32 shift = 0;
                s32 split;
                s32 rest;
                s32 left;
                s32 right;
                s32 height;

                if ((s32)(x3_xglSRand() % 100U) + 1 <= chance) {
                    shift = (s32)x3_xglSRand() % (shiftRange * 2) - shiftRange;
                }
                left = line * 2;
                right = left + 2;
                height = LINE_JITTER_HEIGHT;
                split = 0;
                rest = 0;

                /* The piece that stays on the screen. */
                vertex = strip;
                if (shift > 0) {
                    rest = height - shift;
                    split = shift;
                    LINE_JITTER_ADD_VERTEX(left, split, left, 0);
                    LINE_JITTER_ADD_VERTEX(right, 0, right, 0);
                    LINE_JITTER_ADD_VERTEX(left, LINE_JITTER_HEIGHT, left, rest);
                    LINE_JITTER_ADD_VERTEX(right, LINE_JITTER_HEIGHT, right, LINE_JITTER_HEIGHT);
                } else if (shift < 0) {
                    rest = -shift;
                    split = height + shift;
                    LINE_JITTER_ADD_VERTEX(left, 0, left, rest);
                    LINE_JITTER_ADD_VERTEX(right, 0, right, 0);
                    LINE_JITTER_ADD_VERTEX(left, split, left, LINE_JITTER_HEIGHT);
                    LINE_JITTER_ADD_VERTEX(right, LINE_JITTER_HEIGHT, right, LINE_JITTER_HEIGHT);
                }
                x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, strip, vertexCount);
                vertexCount = 0;

                /* The piece that comes back at the other end. */
                vertex = strip;
                if (shift > 0) {
                    LINE_JITTER_ADD_VERTEX(left, 0, left, rest);
                    LINE_JITTER_ADD_VERTEX(right, 0, right, LINE_JITTER_HEIGHT);
                    LINE_JITTER_ADD_VERTEX(left, split, left, LINE_JITTER_HEIGHT);
                } else if (shift < 0) {
                    LINE_JITTER_ADD_VERTEX(left, split, left, 0);
                    LINE_JITTER_ADD_VERTEX(right, LINE_JITTER_HEIGHT, right, 0);
                    LINE_JITTER_ADD_VERTEX(left, LINE_JITTER_HEIGHT, left, rest);
                }
                x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, strip, vertexCount);
                vertexCount = 0;
            }
        } else {
            for (line = 0; line < LINE_JITTER_ROWS; line++) {
                s32 shift = 0;
                s32 split;
                s32 rest;
                s32 top;
                s32 bottom;
                s32 width;

                if ((s32)(x3_xglSRand() % 100U) < chance) {
                    shift = (s32)x3_xglSRand() % shiftRange - (shiftRange >> 1);
                }
                top = line * 2;
                bottom = top + 2;
                width = LINE_JITTER_WIDTH;
                split = 0;
                rest = 0;

                /* The piece that stays on the screen. */
                vertex = strip;
                if (shift > 0) {
                    rest = width - shift;
                    split = shift;
                    LINE_JITTER_ADD_VERTEX(split, top, 0, top);
                    LINE_JITTER_ADD_VERTEX(0, bottom, 0, bottom);
                    LINE_JITTER_ADD_VERTEX(LINE_JITTER_WIDTH, top, rest, top);
                    LINE_JITTER_ADD_VERTEX(LINE_JITTER_WIDTH, bottom, LINE_JITTER_WIDTH, bottom);
                } else if (shift < 0) {
                    rest = -shift;
                    split = width + shift;
                    LINE_JITTER_ADD_VERTEX(0, top, rest, top);
                    LINE_JITTER_ADD_VERTEX(0, bottom, 0, bottom);
                    LINE_JITTER_ADD_VERTEX(split, top, LINE_JITTER_WIDTH, top);
                    LINE_JITTER_ADD_VERTEX(LINE_JITTER_WIDTH, bottom, LINE_JITTER_WIDTH, bottom);
                }
                x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, strip, vertexCount);
                vertexCount = 0;

                /* The piece that comes back at the other end. */
                vertex = strip;
                if (shift > 0) {
                    LINE_JITTER_ADD_VERTEX(0, top, rest, top);
                    LINE_JITTER_ADD_VERTEX(0, bottom, LINE_JITTER_WIDTH, bottom);
                    LINE_JITTER_ADD_VERTEX(split, top, LINE_JITTER_WIDTH, top);
                } else if (shift < 0) {
                    LINE_JITTER_ADD_VERTEX(split, top, 0, top);
                    LINE_JITTER_ADD_VERTEX(LINE_JITTER_WIDTH, bottom, 0, bottom);
                    LINE_JITTER_ADD_VERTEX(LINE_JITTER_WIDTH, top, rest, top);
                }
                x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, strip, vertexCount);
                vertexCount = 0;
            }
        }
        x3_pageDone();
    }
}

/* Parameters of SPECULER (filter 24), read by filterSpeculerDraw. */
typedef struct SpecularParams {
    s32 unk00;
    s32 pageRow;
    s32 blitCount;
    s32 copyPages;
    s32 red;
    s32 green;
    s32 blue;
    s32 argA;
    s32 argB;
    s32 halfField;
    s32 unk28[10];
    u32 unk50Bit0 : 1;
    u32 unk50Bit1 : 1;
    u32 composite : 1;
    u32 unk50High : 29;
} SpecularParams;

/* Fills the draw record: the blend constant and mode (the two blit words), source and destination rectangles. */
static inline void SetBlitRecord(s32 blitA, s32 blitB, s32 sourceX, s32 sourceY, s32 sourceWidth, s32 sourceHeight,
                                 s32 destX, s32 destY, s32 destWidth, s32 destHeight) {
    DrawEnvRecord *record = x3_drawEnvGetRecord();

    record->blendFix = blitA;
    record->blendMode = blitB;
    record->sourceRect[0] = sourceX;
    record->sourceRect[1] = sourceY;
    record->sourceRect[2] = sourceWidth;
    record->sourceRect[3] = sourceHeight;
    record->destinationRect[0] = destX;
    record->destinationRect[1] = destY;
    record->destinationRect[2] = destWidth;
    record->destinationRect[3] = destHeight;
}

/* Screen filter 24, SPECULER in the game's filter name list.
 * Colour pass of repeated blits: fills and copies the pages to keep and spread the bright parts of the picture, and
   sends the composite packet when specular->composite is set. */
void x3_filterSpeculerDraw(SpecularParams *specular) {
    s32 pageRow = specular->pageRow;
    s32 blitCount = specular->blitCount;
    s32 copyPages = specular->copyPages;
    s32 argA = specular->argA;
    s32 argB = specular->argB;
    s32 halfField = specular->halfField;
    s32 invertedColour = ((255 - specular->red) << 16) | ((255 - specular->green) << 8) | (255 - specular->blue);
    s32 i;
    s32 page;
    if (x3_xglFilterShouldSkip()) {
        return;
    }
    if (blitCount < 0) {
        return;
    }
    if (blitCount >= 11) {
        blitCount = 10;
    }
    x3_xglPacketSendFixedHeader();
    if (x3_xglRenderScaledModeIsOn()) {
        if (halfField) {
            x3_drawEnvSetHalfDisplayNext();
        } else {
            x3_drawEnvSetLarge();
        }
    } else {
        if (halfField) {
            x3_drawEnvSetField();
        } else {
            x3_drawEnvSetLarge();
        }
    }
    x3_drawRectOnPageColour(x3_gRenderStateBlock.texture_base, invertedColour, 0, 0, 0x100, 0xE0);
    SetBlitRecord(0x80, 2, 0, 0, 0x100, 0xE0, 0, 0, 0x200, 0x1C0);
    x3_drawEnvSendFrameWorkInsetArea();
    SetBlitRecord(0x80, 3, 0, 0, 0x200, 0x1C0, 0, 0, 0x100, 0xE0);
    x3_drawEnvSendWorkFrameArea();
    if (specular->composite) {
        x3_drawEnvSetLarge();
    }
    if (copyPages) {
        if (specular->composite) {
            page = x3_gRenderStateBlock.work_buffer_base;
        } else {
            page = x3_gRenderStateBlock.display_buffer_base;
        }
        x3_drawRectOnPageNoFba(page, 0, 0, 0x200, 0x1C0);
        if (specular->composite) {
            page = x3_gRenderStateBlock.work_buffer_base;
        } else {
            page = x3_gRenderStateBlock.display_buffer_base;
        }
        x3_drawRectOnPageDepth(page, pageRow, 0, 0, 0x200, 0x1C0);
        x3_drawEnvSetCameraScissor();
        gDrawArea.test = 0x34000;
        for (i = 0; i < blitCount; i++) {
            SetBlitRecord(argA, argB, 0, 0, 0x100, 0xE0, 0, 0, 0x200, 0x1C0);
            if (specular->composite) {
                x3_drawEnvSendFrameWorkInsetArea();
            } else {
                x3_drawEnvSendFrameDisplayInsetArea();
            }
        }
        gDrawArea.test = 0x30000;
    } else {
        x3_drawEnvSetCameraScissor();
        gDrawArea.test = 0x50000;
        gDrawArea.flags.pageOffset = pageRow;
        for (i = 0; i < blitCount; i++) {
            SetBlitRecord(argA, argB, 0, 0, 0x100, 0xE0, 0, 0, 0x200, 0x1C0);
            if (specular->composite) {
                x3_drawEnvSendFrameWorkInsetArea();
            } else {
                x3_drawEnvSendFrameDisplayInsetArea();
            }
        }
        gDrawArea.test = 0x30000;
    }
    if (specular->composite) {
        /* The work page onto the display through the destination alpha. */
        X3PageDraw draw;

        filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 1);
        draw.test = DRAW_TEST_ALWAYS;
        draw.colorMask = ZR_WRITE_RGB;
        x3_pageDrawBlendMode(&draw, 4, 0);
        x3_pageDrawSprite(&draw, DRAW_X(0), DRAW_Y(0), DRAW_X(512), DRAW_Y(448), 0, 0, 512 << 4, 448 << 4, 0,
                          DRAW_RGBA_NEUTRAL);
        x3_pageDone();
    }
}

static signed char gXglEffectSlotMask;

/* Claims the lowest free bit of the effect-slot mask gXglEffectSlotMask. Returns the 1-based slot id, or 0 when all
 * eight are used. */
s32 x3_xglEffectSlotAlloc(void) {
    s32 bit;

    for (bit = 0; bit < 8; bit++) {
        if ((gXglEffectSlotMask & (1 << bit)) == 0) {
            gXglEffectSlotMask |= 1 << bit;
            return bit + 1;
        }
    }
    return 0;
}

#define EFFECT_SLOT_BYTES 0x1800

typedef struct EffectSlotOwner {
    u8 unk00[0x40];
    s32 slotId; /* +0x40: 1..8 while the owner holds a slot, 0 when empty */
} EffectSlotOwner;

/* The eight effect slots (a slot id is 1 to 8, a bit of gXglEffectSlotMask). */
#define EFFECT_SLOT_COUNT 8

static _Alignas(16) u8 gXglEffectSlots[EFFECT_SLOT_COUNT * EFFECT_SLOT_BYTES];

/* Releases the effect slot held by owner: clears its particle block and its bit in gXglEffectSlotMask. */
void x3_xglEffectSlotRelease(EffectSlotOwner *owner) {
    s32 *slotIdPtr;
    s32 slotId;
    s32 bit;
    u8 flags;
    u8 *slot;

    slotIdPtr = &owner->slotId;
    slotId = *slotIdPtr;
    if (slotId != 0) {
        slot = gXglEffectSlots + slotId * EFFECT_SLOT_BYTES - EFFECT_SLOT_BYTES;
        if (slot != 0) {
            memset(slot, 0, EFFECT_SLOT_BYTES);
            bit = *slotIdPtr - 1;
            flags = gXglEffectSlotMask;
            *slotIdPtr = 0;
            gXglEffectSlotMask = flags & ~(1 << bit);
        }
    }
}

#define EFFECT_DEGREE 0.017453292f
#define EFFECT_PI_OVER_4 0.785398f
#define EFFECT_EMITTER_STATE_MASK 0x18

enum EffectParticleMode {
    PARTICLE_MODE_SPAWN = 0,
    PARTICLE_MODE_FALL = 1,
    PARTICLE_MODE_HOLD = 2,
    PARTICLE_MODE_TURN = 3
};

typedef struct EffectParticle {
    s32 x;    /* +0x00 */
    s32 y;    /* +0x04 */
    s32 z;    /* +0x08 */
    s32 time; /* +0x0C: y << 4 at spawn, then += step */
    unsigned char unk10[0x20 - 0x10];
    signed char angleX; /* +0x20: degrees */
    signed char angleY; /* +0x21: degrees */
    signed char life;   /* +0x22 */
    signed char mode;   /* +0x23: enum EffectParticleMode */
    s16 step;           /* +0x24 */
    unsigned char unk26[0x30 - 0x26];
} EffectParticle;

typedef struct EffectSlot {
    EffectParticle particles[128];
} EffectSlot;

typedef struct ParticleEmitter {
    unsigned char unk00;
    unsigned char staggered; /* +0x01: nonzero = lives are not reseeded */
    unsigned char unk02[2];
    s32 originX;             /* +0x04 */
    s32 originY;             /* +0x08 */
    s32 originZ;             /* +0x0C */
    s32 spreadBase;          /* +0x10 */
    s32 spreadRange;         /* +0x14 */
    u32 extentX;             /* +0x18 */
    u32 count;               /* +0x1C */
    u32 amplitude;           /* +0x20 */
    u32 extentY;             /* +0x24 */
    u32 lifeMax;             /* +0x28 */
    unsigned char colour[4]; /* +0x2C: r, g, b, a */
    u32 pattern;             /* +0x30: high half style, low half segments */
    s32 motionRecord;        /* +0x34: setup word 12, the effect record whose actors move it, as its index + 1 */
    unsigned char unk38[4];
    s32 shape; /* +0x3C */
    s32 slot;  /* +0x40: 1..8 from xglEffectSlotAlloc */
    unsigned char unk44[0x50 - 0x44];
    u32 flags; /* +0x50: bits 3 and 4 select the stored state */
} ParticleEmitter;

f32 x3_sefNoiseNext(void);
void x3_sefFillRequestKeyBlock(struct XenoActor *source, struct XenoActor *target, struct XenoActor *actor0,
                               struct XenoActor *actor1, struct XenoActor *actor2, struct XenoActor *actor3);

/* Clamps a 12.4 window-inset coordinate into [low, high], keeping one texel of margin at each end. */
static inline s32 ClampInsetWindow(s32 coord, s32 lowBound, s32 highBound) {
    s32 result;

    if (coord < (lowBound << 4) + 16) {
        result = (lowBound << 4) + 16;
    } else {
        result = coord;
        if ((highBound << 4) - 16 < result) {
            result = (highBound << 4) - 16;
        }
    }
    return result;
}

/* Converts a pixel coordinate clamped into [low+1, high-1] to 12.4 fixed point. The low end is one texel in. */
static inline s32 ClampInsetPixel(s32 coord, s32 lowBound, s32 highBound) {
    s32 result;

    if (coord < lowBound + 1) {
        result = (lowBound << 4) + 16;
    } else {
        s32 clamped = highBound - 1 < coord ? highBound - 1 : coord;

        result = clamped << 4;
    }
    return result;
}

/* Clamps value into [low, high] and converts it to 12.4 fixed point, plus offset. */
static inline s32 ClampGsCoord(s32 coord, s32 lowBound, s32 highBound, s32 offset) {
    s32 result;

    if (coord >= lowBound) {
        s32 clamped;

        if (highBound < coord) {
            clamped = highBound;
        } else {
            clamped = coord;
        }
        result = (clamped << 4) + offset;
    } else {
        result = (lowBound << 4) + offset;
    }
    return result;
}

/* Screen filter 25, SHIMMER in the game's filter name list.
 * Emits the particle sprites of one emitter: each live particle runs its mode state machine
   (spawn, fall, hold, turn), then its star of nine spokes and its sprite packets are sent. */
void x3_filterShimmerDraw(ParticleEmitter *emitter) {
    s32 originX = emitter->originX;
    s32 originY = emitter->originY;
    s32 originZ = emitter->originZ;
    s32 spreadBase = emitter->spreadBase;
    s32 spreadRange = emitter->spreadRange;
    u32 extentX = emitter->extentX;
    u32 count = emitter->count;
    u32 amplitude = emitter->amplitude;
    u32 extentY = emitter->extentY;
    u32 lifeMax = emitter->lifeMax;
    s32 colourR = emitter->colour[0];
    s32 colourG = emitter->colour[1];
    s32 colourB = emitter->colour[2];
    u32 colourA = emitter->colour[3];
    s32 segments = emitter->pattern & 0xFFFF;
    s32 style = emitter->pattern >> 16;
    SefEffectRecord *motion = x3_sdvSetupWordRecord(emitter->motionRecord);
    s32 shape = emitter->shape;
    XglCamera *camera;
    s32 clipLeft;
    s32 clipTop;
    s32 clipRight;
    s32 clipBottom;
    s32 origin[4];
    s32 *slotIdPtr = &emitter->slot;
    f32 scale[4];
    u32 particleIndex;
    s32 spoke;
    EffectParticle *particle;
    f32 spin;
    f32 noise;
    f32 angle;
    f32 sinAngle;
    f32 cosAngle;
    f32 stepAngle;
    X3DrawVertex fan[10];
    X3PageDraw copyDraw;
    X3PageDraw backDraw;

    camera = x3_xglStudioSelectGetActiveCamera(0);
    {
        float win[4];

        cameraPageWindow(camera, win);
        clipLeft = (s32)win[0];
        clipTop = (s32)win[1];
        clipRight = (s32)win[2];
        clipBottom = (s32)win[3];
    }
    if ((*slotIdPtr) <= 0) {
        if (x3_StepDrawRun) {
            return;
        }
        (*slotIdPtr) = x3_xglEffectSlotAlloc();
        if ((*slotIdPtr) <= 0) {
            return;
        }
    }
    if (count - 1 < 128 && lifeMax != 0 && lifeMax <= 128 && extentX != 0) {
        if (x3_xglFilterShouldSkip() == 0) {
            x3_drawEnvSetLarge();
        }
        /* Each particle's star is first copied from the display into the work page, then drawn back from there
         * blended by its vertex alpha after shape, depth tested "greater or equal". */
        filterDrawValues(&copyDraw, RENDER_PAGES.work_buffer_base, RENDER_PAGES.display_buffer_base, 0);
        copyDraw.test = DRAW_TEST_GEQUAL;
        copyDraw.colorMask = ZR_WRITE_RGB;
        filterDrawValues(&backDraw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 0);
        backDraw.test = DRAW_TEST_GEQUAL;
        backDraw.colorMask = ZR_WRITE_RGB;
        switch (shape) {
        case 1: x3_pageDrawBlend(&backDraw, 0, 2, 0, 1, 0); break;
        case 2: x3_pageDrawBlend(&backDraw, 2, 0, 0, 1, 0); break;
        default: x3_pageDrawBlend(&backDraw, 0, 1, 0, 1, 0); break;
        }
        if (motion != 0) {
            x3_sefFillRequestKeyBlock(motion->actors[0], motion->actors[1], motion->actors[2], motion->actors[3],
                                      motion->actors[4], motion->actors[5]);
        }
        origin[0] = originX;
        origin[1] = originY;
        origin[2] = originZ;
        origin[3] = 0;

        for (particleIndex = 0; particleIndex < count; particleIndex++) {
            const int frozen = x3_StepDrawRun || (emitter->flags & EFFECT_EMITTER_STATE_MASK) != 0;
            s32 deltaX;
            s32 deltaY;
            s32 x;
            s32 y;
            s32 z;

            particle = &((EffectSlot *)&gXglEffectSlots)[(*slotIdPtr) - 1].particles[particleIndex];
            spin = 0.0f;
            if (!frozen) {
                if (emitter->staggered == 0) {
                    particle->life = x3_xglSRand() % lifeMax;
                    particle->mode = PARTICLE_MODE_SPAWN;
                }
                particle->life -= 1;
            }
            switch (particle->mode) {
            case PARTICLE_MODE_SPAWN:
                if (particle->life > 0) {
                    continue;
                }
                if (!frozen) {
                    noise = x3_sefNoiseNext();
                    particle->x = (s32)((f32)originX + (noise + noise) * (f32)amplitude);
                    noise = x3_sefNoiseNext();
                    particle->y = (s32)((f32)originY + (noise + noise) * (f32)amplitude);
                    noise = x3_sefNoiseNext();
                    z = (s32)((f32)originZ + (noise + noise) * (f32)amplitude);
                    particle->time = particle->y << 4;
                    particle->life = 9;
                    particle->z = z;
                    particle->mode = PARTICLE_MODE_FALL;
                    if (spreadBase != 0) {
                        if (spreadRange != 0) {
                            particle->step = spreadBase + ((s32)(x3_xglSRand() % (spreadRange * 2)) - spreadRange);
                        } else {
                            particle->step = spreadBase;
                        }
                    } else {
                        particle->step = 0;
                    }
                    particle->angleX = (signed char)(x3_xglSRand() % 180);
                    particle->angleY = (signed char)(x3_xglSRand() % 180);
                }
                /* fall through */
            case PARTICLE_MODE_FALL:
                if (particle->life > 0) {
                    if (!frozen) {
                        particle->time += particle->step;
                    }
                    angle = (f32)(20 * particle->life) * EFFECT_DEGREE;
                    spin = (x3_xglCos(angle) + 1.0f) * 0.5f;
                    break;
                }
                if (!frozen) {
                    particle->mode = PARTICLE_MODE_HOLD;
                    particle->life = lifeMax;
                }
                /* fall through */
            case PARTICLE_MODE_HOLD:
                if (particle->life >= 9) {
                    if (!frozen) {
                        particle->time += particle->step;
                    }
                    spin = 1.0f;
                    break;
                }
                if (!frozen) {
                    particle->mode = PARTICLE_MODE_TURN;
                }
                /* fall through */
            case PARTICLE_MODE_TURN:
                if (particle->life > 0) {
                    if (!frozen) {
                        particle->time += particle->step;
                    }
                    angle = (f32)(9 - particle->life) * EFFECT_DEGREE * 20.0f;
                    spin = (x3_xglCos(angle) + 1.0f) * 0.5f;
                    break;
                }
                if (frozen) {
                    continue;
                }
                particle->mode = PARTICLE_MODE_SPAWN;
                particle->life = x3_xglSRand() % 30;
                continue;
            default: break;
            }
            if (x3_xglFilterShouldSkip() != 0) {
                continue;
            }
            /* The vector (0, 0, 0, 1). */
            scale[0] = 0.0f;
            scale[1] = 0.0f;
            scale[2] = 0.0f;
            scale[3] = 1.0f;
            scale[0] = ZGS_DOUBLE_TO_FLOAT((double)extentX * 0.01);
            scale[1] = ZGS_DOUBLE_TO_FLOAT((double)extentY * 0.01);
            {
                s32 drawTime = particle->time;
                s32 drawY;

                if (zstep_active() && x3_StepShown < 1.0f && (emitter->flags & EFFECT_EMITTER_STATE_MASK) == 0) {
                    drawTime = particle->time - (s32)((f32)particle->step * (1.0f - x3_StepShown));
                }
                drawY = drawTime >> 4;
                if (segments == 8) {
                    if (!x3_StepDrawRun) {
                        particle->y = particle->time >> 4;
                    }
                    {
                        const int point[4] = {particle->x, drawY, particle->z, drawTime};

                        x3_sdvProjectEffectPoint(origin, point, 8, originZ, scale, style, 0);
                    }
                    if (!x3_StepDrawRun) {
                        particle->z = originZ;
                    }
                    scale[0] = (f32)extentX;
                    scale[1] = (f32)extentY;
                } else {
                    if (!x3_StepDrawRun) {
                        particle->y = particle->time >> 4;
                    }
                    {
                        const int point[4] = {particle->x, drawY, particle->z, drawTime};

                        x3_sdvProjectEffectPoint(origin, point, segments, 0, scale, style, 0);
                    }
                }
            }
            x = origin[0];
            y = origin[1];
            cosAngle = x3_xglCos((f32)particle->angleX * EFFECT_DEGREE);
            deltaX = (s32)(scale[1] * cosAngle);
            deltaY = (s32)(scale[1] * x3_xglCos((f32)particle->angleY * EFFECT_DEGREE));

            filterVertex(&fan[0], ClampGsCoord(x, clipLeft, clipRight, 0x6FF8),
                         ClampGsCoord(y, clipTop, clipBottom, 0x71F7), (u32)origin[2],
                         (u32)colourR | ((u32)colourG << 8) | ((u32)colourB << 16) |
                             ((zgs_console_to_uint((f32)colourA * spin) & 0xFF) << 24),
                         ClampInsetWindow((x << 4) + deltaX, clipLeft, clipRight),
                         ClampInsetWindow((y << 4) + deltaY, clipTop, clipBottom));
            for (spoke = 0; spoke < 9; spoke++) {
                stepAngle = (f32)spoke * EFFECT_PI_OVER_4;
                sinAngle = x3_xglSin(stepAngle);
                x = (s32)((f32)origin[0] + scale[0] * sinAngle);
                cosAngle = x3_xglCos(stepAngle);
                y = (s32)((f32)origin[1] + scale[0] * cosAngle);
                filterVertex(&fan[spoke + 1], ClampGsCoord(x, clipLeft, clipRight, 0x6FF8),
                             ClampGsCoord(y, clipTop, clipBottom, 0x71F7), (u32)origin[2],
                             (u32)colourR | ((u32)colourG << 8) | ((u32)colourB << 16),
                             ClampInsetPixel(x, clipLeft, clipRight), ClampInsetPixel(y, clipTop, clipBottom));
            }
            x3_pageDrawPrimitives(&copyDraw, X3_DRAW_TRIANGLE_FAN, fan, 10);
            x3_pageDrawPrimitives(&backDraw, X3_DRAW_TRIANGLE_FAN, fan, 10);
        }
        x3_pageDone();
    }
}

typedef union EffectVector {
    Vector4 vector;
    s32 words[4];
} EffectVector __attribute__((aligned(16)));

typedef union EffectScreenVector {
    struct {
        s32 x;
        s32 y;
        s32 z;
        s32 w;
    } vector;
    s32 words[4];
} EffectScreenVector __attribute__((aligned(16)));

typedef struct EffectMatrix {
    Vector4 row[4];
} EffectMatrix;

enum MistParticleMode { MIST_MODE_SPAWN = 0, MIST_MODE_APPEAR = 1, MIST_MODE_HOLD = 2, MIST_MODE_VANISH = 3 };

typedef struct MistParticle {
    union {
        Vector4 vector;
        f32 component[4];
        s32 words[4];
    } position;         /* +0x00 */
    Vector4 velocity;   /* +0x10 */
    signed char angleX; /* +0x20: degrees */
    signed char angleY; /* +0x21: degrees */
    signed char life;   /* +0x22 */
    signed char mode;   /* +0x23: enum MistParticleMode */
    s16 unk24;
    s16 size; /* +0x26: radius, in hundredths */
    unsigned char unk28[0x30 - 0x28];
} MistParticle;

typedef struct MistSlot {
    MistParticle particles[128];
} MistSlot;

_Static_assert(sizeof(EffectSlot) == EFFECT_SLOT_BYTES && sizeof(MistSlot) == EFFECT_SLOT_BYTES,
               "the views of an effect slot are one slot long");

typedef struct MistEmitter {
    unsigned char unk00;
    unsigned char staggered; /* +0x01: nonzero = lives are not reseeded */
    unsigned char unk02[2];
    s32 originX;      /* +0x04 */
    s32 originY;      /* +0x08 */
    s32 originZ;      /* +0x0C */
    s32 velocityX;    /* +0x10 */
    s32 velocityY;    /* +0x14 */
    s32 velocityZ;    /* +0x18 */
    u32 sizeBase;     /* +0x1C */
    u32 sizeRange;    /* +0x20 */
    u32 count;        /* +0x24 */
    u32 amplitude;    /* +0x28: spread of the spawn points */
    u32 extentY;      /* +0x2C */
    u32 lives;        /* +0x30: low half total life, high half fade time */
    u32 alpha;        /* +0x34 */
    u32 pattern;      /* +0x38: low half shape, high half style */
    s32 motionRecord; /* +0x3C: setup word 14, the effect record whose actors move it, as its index + 1 */
    s32 slot;         /* +0x40: 1..8 from xglEffectSlotAlloc */
    unsigned char unk44[0x50 - 0x44];
    union {
        u32 word;
        struct {
            u32 spawning : 1;
            u32 finished : 1;
            u32 unk2 : 1;
            u32 frozen : 2;
            u32 drawn : 1;
        } bits;
    } flags; /* +0x50 */
} MistEmitter;

#define MIST_FLAG_FINISHED 0x02
#define MIST_FLAG_FROZEN 0x18
#define MIST_FLAG_DRAWN 0x20
#define MIST_PI 3.1415927f

/* Adds the XYZ parts of two vectors (Vu0SefAddVectorXYZ). */
static inline void MistAddVector(Vector4 *destination, Vector4 *first, Vector4 *second) {
    Vu0SefAddVectorXYZ(destination, first, second);
}

/* Scales the XYZ part of a vector by scale (Vu0SefScaleVectorXYZNI). */
static inline void MistScaleVector(Vector4 *destination, Vector4 *vector, f32 scale) {
    Vu0SefScaleVectorXYZNI(destination, vector, scale);
}

Vector4 *x3_MMathApplyMatrix(Vector4 *destination, EffectMatrix *matrix, Vector4 *source);
void x3_sefGetSourceMatrix(void *matrix, int kindBits);

/* Draws the mist of one emitter: particles spawn in a cloud around the origin, rise with
   their velocity, hold and vanish, and each one is sent as a nine-spoke sprite. */
static inline s32 MistClampTexel(s32 value, s32 low, s32 high) {
    s32 result;

    if (value < (low << 4) + 16) {
        result = (low << 4) + 16;
    } else {
        result = value;
        if ((high << 4) - 16 < result) {
            result = (high << 4) - 16;
        }
    }
    return result;
}

/* Same as ClampInsetPixel: pixel coordinate clamped into [low+1, high-1], in 12.4 fixed point. */
static inline s32 MistClampPixel(s32 coord, s32 lowBound, s32 highBound) {
    s32 result;

    if (coord < lowBound + 1) {
        result = (lowBound << 4) + 16;
    } else {
        s32 clamped = highBound - 1 < coord ? highBound - 1 : coord;

        result = clamped << 4;
    }
    return result;
}

/* Same as ClampGsCoord: value clamped into [low, high], in 12.4 fixed point, plus offset. */
static inline s32 MistClampGsCoord(s32 coord, s32 lowBound, s32 highBound, s32 offset) {
    s32 result;

    if (coord >= lowBound) {
        s32 clamped;

        if (highBound < coord) {
            clamped = highBound;
        } else {
            clamped = coord;
        }
        result = (clamped << 4) + offset;
    } else {
        result = (lowBound << 4) + offset;
    }
    return result;
}

/* Draws a mist emitter: its particles are integrated (MistAddVector, MistScaleVector) and emitted as sprite quads,
 * clamped to the studio window with the Mist clamps. */
void x3_xglMistEmitterDraw(MistEmitter *emitter) {
    s32 originX = emitter->originX;
    s32 originY = emitter->originY;
    s32 originZ = emitter->originZ;
    EffectVector velocity = {{(f32)emitter->velocityX, (f32)emitter->velocityY, (f32)emitter->velocityZ, 1.0f}};
    EffectVector offset;
    EffectMatrix matrix;
    AlignedVector4 center;
    f32 scale[4];
    s32 screen[4];
    u32 sizeBase = emitter->sizeBase;
    u32 sizeRange = emitter->sizeRange;
    u32 count = emitter->count;
    u32 amplitude = emitter->amplitude;
    u32 extentY = emitter->extentY;
    u32 totalLife = emitter->lives & 0xFFFF;
    u32 fadeTime = emitter->lives >> 16;
    u32 alpha = emitter->alpha;
    s32 shape = emitter->pattern & 0xFFFF;
    s32 style = emitter->pattern >> 16;
    SefEffectRecord *motion = x3_sdvSetupWordRecord(emitter->motionRecord);
    s32 *slotIdPtr = &emitter->slot;
    s32 stopped = !emitter->flags.bits.spawning;
    XglCamera *camera;
    s32 clipLeft;
    s32 clipTop;
    s32 clipRight;
    s32 clipBottom;
    s32 drawCount = 0;
    u32 particleIndex;
    s32 sector;
    MistParticle *particle;
    f32 fade;
    f32 noise;
    f32 angle;
    f32 sine;
    f32 cosine;
    f32 sectorAngle;
    X3DrawVertex fan[10];
    X3PageDraw copyDraw;
    X3PageDraw backDraw;

    camera = x3_xglStudioSelectGetActiveCamera(0);
    {
        float win[4];

        cameraPageWindow(camera, win);
        clipLeft = (s32)win[0];
        clipTop = (s32)win[1];
        clipRight = (s32)win[2];
        clipBottom = (s32)win[3];
    }
    if (!x3_StepDrawRun) {
        emitter->flags.word |= MIST_FLAG_DRAWN;
    }
    if (*slotIdPtr <= 0) {
        if (x3_StepDrawRun) {
            return;
        }
        *slotIdPtr = x3_xglEffectSlotAlloc();
        if (*slotIdPtr <= 0) {
            return;
        }
    }
    if (count - 1 >= 128) {
        return;
    }
    if (totalLife == 0) {
        return;
    }
    if (totalLife >= 129) {
        return;
    }
    if (sizeBase == 0) {
        return;
    }

    if (x3_xglFilterShouldSkip() == 0) {
        x3_drawEnvSetLarge();
    }
    /* Each particle's star is first copied from the display into the work page, then drawn back from there blended
     * by its vertex alpha, depth tested "greater or equal". */
    filterDrawValues(&copyDraw, RENDER_PAGES.work_buffer_base, RENDER_PAGES.display_buffer_base, 0);
    copyDraw.test = DRAW_TEST_GEQUAL;
    copyDraw.colorMask = ZR_WRITE_RGB;
    filterDrawValues(&backDraw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 0);
    backDraw.test = DRAW_TEST_GEQUAL;
    backDraw.colorMask = ZR_WRITE_RGB;
    x3_pageDrawBlend(&backDraw, 0, 1, 0, 1, 0);

    if (motion != 0) {
        x3_sefFillRequestKeyBlock(motion->actors[0], motion->actors[1], motion->actors[2], motion->actors[3],
                                  motion->actors[4], motion->actors[5]);
        /* The shape number goes in as the kind bits the source matrix is picked by. */
        x3_sefGetSourceMatrix(&matrix, shape);
        offset.vector = matrix.row[3];
        matrix.row[3].x = matrix.row[3].y = matrix.row[3].z = 0.0f;
        matrix.row[3].w = 1.0f;
        MistScaleVector(&offset.vector, &offset.vector, 100.0f);
    }
    center.x = (f32)originX;
    center.y = (f32)originY;
    center.z = (f32)originZ;
    center.w = 0.0f;
    x3_MMathApplyMatrix(&center, &matrix, &center);

    for (particleIndex = 0; particleIndex < count; particleIndex++) {
        const int frozen = x3_StepDrawRun || (emitter->flags.word & MIST_FLAG_FROZEN) != 0;
        s32 texelOffsetX;
        s32 texelOffsetY;
        s32 x;
        s32 y;

        particle = &((MistSlot *)&gXglEffectSlots)[(*slotIdPtr) - 1].particles[particleIndex];
        fade = 0.0f;
        if (!frozen) {
            if (emitter->staggered == 0) {
                particle->life = x3_xglSRand() % (totalLife + fadeTime);
                particle->mode = MIST_MODE_SPAWN;
            }
            particle->life -= 1;
        }
        switch (particle->mode) {
        case MIST_MODE_SPAWN:
            if (particle->life > 0 || stopped) {
                continue;
            }
            if (!frozen) {
                noise = x3_sefNoiseNext();
                particle->position.component[0] = center.x + (noise + noise) * (f32)amplitude;
                noise = x3_sefNoiseNext();
                particle->position.component[1] = center.y + (noise + noise) * (f32)amplitude;
                noise = x3_sefNoiseNext();
                particle->position.component[2] = center.z + (noise + noise) * (f32)amplitude;
                particle->life = fadeTime;
                particle->mode = MIST_MODE_APPEAR;
                if (sizeRange != 0) {
                    particle->size = sizeBase + x3_xglSRand() % (sizeRange * 2) - sizeRange;
                } else {
                    particle->size = sizeBase;
                }
                particle->angleX = x3_xglSRand() % 180;
                particle->angleY = x3_xglSRand() % 180;
                x3_MMathApplyMatrix(&particle->velocity, &matrix, &velocity.vector);
                MistAddVector(&particle->position.vector, &particle->position.vector, &offset.vector);
            }
            /* fall through */
        case MIST_MODE_APPEAR:
            if (particle->life > 0) {
                if (!frozen) {
                    MistAddVector(&particle->position.vector, &particle->position.vector, &particle->velocity);
                }
                angle = zgs_console_div(MIST_PI, (f32)fadeTime) * (f32)particle->life;
                fade = (x3_xglCos(angle) + 1.0f) * 0.5f;
                break;
            }
            if (!frozen) {
                particle->mode = MIST_MODE_HOLD;
                particle->life = totalLife;
            }
            /* fall through */
        case MIST_MODE_HOLD:
            if (particle->life >= fadeTime) {
                if (!frozen) {
                    MistAddVector(&particle->position.vector, &particle->position.vector, &particle->velocity);
                }
                fade = 1.0f;
                break;
            }
            if (!frozen) {
                particle->mode = MIST_MODE_VANISH;
            }
            /* fall through */
        case MIST_MODE_VANISH:
            if (particle->life > 0) {
                if (!frozen) {
                    MistAddVector(&particle->position.vector, &particle->position.vector, &particle->velocity);
                }
                angle = zgs_console_div(MIST_PI, (f32)fadeTime) * (f32)(fadeTime - particle->life);
                fade = (x3_xglCos(angle) + 1.0f) * 0.5f;
                break;
            }
            if (frozen) {
                continue;
            }
            particle->mode = MIST_MODE_SPAWN;
            particle->life = x3_xglSRand() % 30;
            continue;
        default: break;
        }
        drawCount++;
        if (x3_xglFilterShouldSkip() != 0) {
            continue;
        }
        memset(screen, 0, 16);
        {
            f32 posX = particle->position.component[0];
            f32 posY = particle->position.component[1];
            f32 posZ = particle->position.component[2];

            if (zstep_active() && x3_StepShown < 1.0f && (emitter->flags.word & MIST_FLAG_FROZEN) == 0) {
                const f32 earlier = 1.0f - x3_StepShown;

                posX -= particle->velocity.x * earlier;
                posY -= particle->velocity.y * earlier;
                posZ -= particle->velocity.z * earlier;
            }
            {
                EffectScreenVector position = {{(s32)posX, (s32)posY, (s32)posZ, 0}};

                /* The vector (0, 0, 0, 1). */
                scale[0] = 0.0f;
                scale[1] = 0.0f;
                scale[2] = 0.0f;
                scale[3] = 1.0f;
                scale[0] = ZGS_DOUBLE_TO_FLOAT((double)particle->size * 0.01);
                scale[1] = ZGS_DOUBLE_TO_FLOAT((double)extentY * 0.01);
                if (shape == 8) {
                    x3_sdvProjectEffectPoint(screen, position.words, 8, originZ, scale, style, 0);
                    scale[0] = (f32)particle->size;
                    if (!x3_StepDrawRun) {
                        particle->position.words[2] = originZ;
                    }
                    scale[1] = (f32)extentY;
                } else {
                    x3_sdvProjectEffectPoint(screen, position.words, 0, 0, scale, style, 0);
                }
            }
        }

        x = screen[0];
        y = screen[1];
        cosine = x3_xglCos((f32)particle->angleX * EFFECT_DEGREE);
        texelOffsetX = (s32)(scale[1] * cosine);
        texelOffsetY = (s32)(scale[1] * x3_xglCos((f32)particle->angleY * EFFECT_DEGREE));

        filterVertex(&fan[0], MistClampGsCoord(x, clipLeft, clipRight, 0x6FF8),
                     MistClampGsCoord(y, clipTop, clipBottom, 0x71F7), (u32)screen[2],
                     0x808080u | ((zgs_console_to_uint((f32)alpha * fade) & 0xFF) << 24),
                     MistClampTexel((x << 4) + texelOffsetX, clipLeft, clipRight),
                     MistClampTexel((y << 4) + texelOffsetY, clipTop, clipBottom));
        for (sector = 0; sector < 9; sector++) {
            sectorAngle = (f32)sector * EFFECT_PI_OVER_4;
            sine = x3_xglSin(sectorAngle);
            x = (s32)((f32)screen[0] + scale[0] * sine);
            cosine = x3_xglCos(sectorAngle);
            y = (s32)((f32)screen[1] + scale[0] * cosine);
            filterVertex(&fan[sector + 1], MistClampGsCoord(x, clipLeft, clipRight, 0x6FF8),
                         MistClampGsCoord(y, clipTop, clipBottom, 0x71F7), (u32)screen[2], 0x808080u,
                         MistClampPixel(x, clipLeft, clipRight), MistClampPixel(y, clipTop, clipBottom));
        }

        /* Draw it to the work page, then the same star from the work page to the displayed one. */
        x3_pageDrawPrimitives(&copyDraw, X3_DRAW_TRIANGLE_FAN, fan, 10);
        x3_pageDrawPrimitives(&backDraw, X3_DRAW_TRIANGLE_FAN, fan, 10);
    }
    x3_pageDone();
    if (!x3_StepDrawRun && stopped && drawCount == 0) {
        emitter->flags.word |= MIST_FLAG_FINISHED;
    }
}

typedef struct RefractParams {
    s32 header;    /* +0x00: not read by this function */
    s32 depth;     /* +0x04: copied into each vertex record */
    s32 offsetX;   /* +0x08 */
    s32 offsetY;   /* +0x0C */
    s32 ratioX;    /* +0x10 */
    s32 ratioY;    /* +0x14 */
    s32 phase;     /* +0x18: angle multiplier of the fade */
    s32 alphaFix;  /* +0x1C: high word of the blend quad */
    s32 blendMode; /* +0x20: 1 -> 0x68, 2 -> 0x62, else 0x64 */
    s32 useField;  /* +0x24 */
} RefractParams;

/* Converts a pixel coordinate clamped to [low, high] to 12.4 fixed point, plus bias. */
static inline s32 ringCoord(s32 coord, s32 lowBound, s32 highBound, s32 bias) {
    s32 result;

    if (coord >= lowBound) {
        result = ((coord > highBound) ? highBound : coord) * 16 + bias;
    } else {
        result = lowBound * 16 + bias;
    }
    return result;
}

#define CLAMP(v, lo, hi) (((v) < (lo)) ? (lo) : (((v) > (hi)) ? (hi) : (v)))

static X3DrawVertex refractStrip[RING_VERTEX_MAX];

/* Screen filter 26, REFRACT in the game's filter name list.
 * Lens bulge: 36 angle steps of vertex strips over the camera window, with each texel pushed
 * outwards by a pulsing amount that grows to the rim, one strip per step. */
void x3_filterRefractDraw(RefractParams *params, XglPacket *packet) {
    s32 depth = params->depth;
    s32 offsetX = params->offsetX;
    s32 offsetY = params->offsetY;
    s32 ratioX = params->ratioX;
    s32 ratioY = params->ratioY;
    s32 phase = params->phase;
    s32 alphaFix = params->alphaFix;
    s32 blendMode = params->blendMode;
    s32 useField = params->useField;
    f32 scaleX;
    f32 scaleY;
    f32 angleStep;
    f32 sinA;
    f32 cosA;
    f32 sinB;
    f32 cosB;
    f32 alpha;
    s32 alphaOn = 1;
    f32 stepX;
    f32 stepY;
    s32 ringSteps;
    s32 camLeft;
    s32 camTop;
    s32 camRight;
    s32 camBottom;
    s32 vertexCount;
    X3DrawVertex *strip;
    X3DrawVertex *vertex;
    X3PageDraw draw;
    s32 i;
    s32 j;
    XglCamera *camera;

    if (ratioX < ratioY) {
        scaleX = zgs_console_div((f32)ratioX, (f32)ratioY);
    } else {
        scaleX = 1.0f;
    }
    if (ratioY < ratioX) {
        scaleY = zgs_console_div((f32)ratioY, (f32)ratioX);
    } else {
        scaleY = 1.0f;
    }
    ringSteps = ((ratioX < ratioY) ? ratioY : ratioX) / 16;

    camera = x3_xglStudioSelectGetActiveCamera(0);
    {
        float win[4];

        cameraPageWindow(camera, win);
        camLeft = win[0];
        camTop = win[1];
        camRight = win[2];
        camBottom = win[3];
    }

    if (x3_xglFilterShouldSkip() == 0) {
        if (x3_xglRenderScaledModeIsOn() != 0) {
            if (useField != 0) {
                x3_drawEnvSetHalfDisplayNext();
            } else {
                x3_drawEnvSetLarge();
            }
        } else if (useField != 0) {
            x3_drawEnvSetField();
        } else {
            x3_drawEnvSetLarge();
        }

        filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 0);
        x3_pageDrawScissor(&draw, 0, 0x1FF, 0, 0x1BF);
        draw.test = DRAW_TEST_GEQUAL;
        draw.colorMask = ZR_WRITE_RGB;
        switch (blendMode) {
        case 1: x3_pageDrawBlendMode(&draw, 1, alphaFix); break;
        case 2: x3_pageDrawBlendMode(&draw, 2, alphaFix); break;
        default: x3_pageDrawBlendMode(&draw, 0, alphaFix); break;
        }
        angleStep = 0.17453289f;
        stepX = scaleX * 16.0f;
        stepY = scaleY * 16.0f;
        /* Two vertices for each of the ringSteps + 1 rings of a step. The original built them in its 16 KB work
         * area, room for RING_VERTEX_MAX of them. */
        strip = refractStrip;
        if ((ringSteps + 1) * 2 > RING_VERTEX_MAX) {
            /* B47: a refract wider than 4064 pixels overran the original's work area, and its rings are cut here */
            ringSteps = RING_VERTEX_MAX / 2 - 1;
        }

        for (i = 0; i < 36; i++) {
            vertex = strip;
            vertexCount = 0;
            sinA = x3_xglSin((f32)i * angleStep);
            cosA = x3_xglCos((f32)i * angleStep);
            sinB = x3_xglSin((f32)(i + 1) * angleStep);
            cosB = x3_xglCos((f32)(i + 1) * angleStep);
            {
                for (j = 0; j <= ringSteps; j++) {
                    s32 ringAX;
                    s32 ringAY;
                    s32 ringBX;
                    s32 ringBY;
                    s32 fadedAX;
                    s32 fadedAY;
                    s32 fadedBX;
                    s32 fadedBY;

                    ringAX = (s32)((f32)(ringSteps - j) * stepX * cosA);
                    ringAY = (s32)((f32)(ringSteps - j) * stepY * sinA);
                    ringBX = (s32)((f32)(ringSteps - j) * stepX * cosB);
                    ringBY = (s32)((f32)(ringSteps - j) * stepY * sinB);
                    alpha = 0.0f;
                    if (alphaOn == 1) {
                        alpha = x3_xglCos((f32)phase * 0.012319972f) *
                                (1.0f - x3_xglCos((zgs_console_div(1.5707964f, (f32)ringSteps)) * (f32)j));
                    }
                    fadedAX = (s32)((f32)(ringAX << 4) + (f32)(ratioX << 4) * cosA * alpha);
                    fadedAY = (s32)((f32)(ringAY << 4) + (f32)(ratioY << 4) * sinA * alpha);
                    fadedBX = (s32)((f32)(ringBX << 4) + (f32)(ratioX << 4) * cosB * alpha);
                    fadedBY = (s32)((f32)(ringBY << 4) + (f32)(ratioY << 4) * sinB * alpha);
                    ringAX += offsetX;
                    ringBX += offsetX;
                    ringBY += offsetY;
                    ringAY += offsetY;

                    if ((((u32)(ringAX + 0x10) < 0x221U) || ((u32)(ringBX + 0x10) < 0x221U)) &&
                        (((u32)(ringAY + 0x10) < 0x1E1U) || ((u32)(ringBY + 0x10) < 0x1E1U))) {
                        filterVertex(vertex, ringCoord(ringAX, camLeft, camRight, 0x6FF8),
                                     ringCoord(ringAY, camTop, camBottom, 0x71F7), (u32)depth, DRAW_RGBA_NEUTRAL,
                                     CLAMP(offsetX * 16 + fadedAX, camLeft * 16 + 16, camRight * 16 - 16),
                                     CLAMP(offsetY * 16 + fadedAY, camTop * 16 + 16, camBottom * 16 - 16));
                        vertex++;
                        vertexCount++;
                        filterVertex(vertex, ringCoord(ringBX, camLeft, camRight, 0x6FF8),
                                     ringCoord(ringBY, camTop, camBottom, 0x71F7), (u32)depth, DRAW_RGBA_NEUTRAL,
                                     CLAMP(offsetX * 16 + fadedBX, camLeft * 16 + 16, camRight * 16 - 16),
                                     CLAMP(offsetY * 16 + fadedBY, camTop * 16 + 16, camBottom * 16 - 16));
                        vertex++;
                        vertexCount++;
                    }
                }
            }
            x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, strip, vertexCount);
        }
        x3_pageDone();
    }
}

typedef struct FilterRing {
    u8 unk00[0x4];
    s32 frameTag;
    s32 count;
    s32 radiusX;
    s32 radiusY;
} FilterRing;

/* Sets the draw record of a filter pass: blend fields, source and destination rectangles. */
static inline void queueFilterDraw(s32 blendFix, s32 blendMode, s32 sourceLeft, s32 sourceTop, s32 sourceRight,
                                   s32 sourceBottom, s32 destinationLeft, s32 destinationTop, s32 destinationRight,
                                   s32 destinationBottom) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->blendFix = blendFix;
    drawRecord->blendMode = blendMode;
    drawRecord->sourceRect[0] = sourceLeft;
    drawRecord->sourceRect[1] = sourceTop;
    drawRecord->sourceRect[2] = sourceRight;
    drawRecord->sourceRect[3] = sourceBottom;
    drawRecord->destinationRect[0] = destinationLeft;
    drawRecord->destinationRect[1] = destinationTop;
    drawRecord->destinationRect[2] = destinationRight;
    drawRecord->destinationRect[3] = destinationBottom;
}

/* Draws the filter ring: a 37-point circle packet over the work page, then count passes of two queued draws. */
void x3_filterRingDraw(FilterRing *ring) {
    s32 frameTag;
    s32 count;
    s32 radiusX;
    s32 radiusY;
    s32 i;
    s32 remaining;
    f32 angle;
    f32 sinAngle;
    f32 cosAngle;
    s32 pointX;
    s32 pointY;

    frameTag = ring->frameTag;
    count = ring->count;
    radiusX = ring->radiusX;
    radiusY = ring->radiusY;
    if (x3_xglFilterShouldSkip()) {
        return;
    }
    x3_drawEnvSetLarge();
    x3_drawRectOnPage(RENDER_PAGES.work_buffer_base, 192, 0, 0, 512, 448);
    {
        /* The alpha of the work page: 0 at the centre and 0xC0 at the rim, as a fan of 37 points. The colours are
         * kept, and the mask follows the alpha written. */
        X3DrawVertex fan[38];
        X3PageDraw draw;
        const int frameWidth = x3_frame_picture_width();

        filterDrawValues(&draw, RENDER_PAGES.work_buffer_base, -1, 0);
        draw.test = DRAW_TEST_ALWAYS;
        draw.colorMask = ZR_WRITE_A;
        draw.maskWrite = ZR_MASK_FROM_ALPHA;
        filterVertex(&fan[0], 0x7FF8, 0x7FF7, 0, 0, 0, 0);
        for (i = 0; i < 37; i++) {
            angle = (f32)i * 0.17453289f;
            sinAngle = x3_xglSin(angle);
            cosAngle = x3_xglCos(angle);
            if (frameWidth > ZR_GAME_WIDTH) {
                pointX = (s32)((f32)radiusX * cosAngle * zgs_console_div((f32)ZR_GAME_WIDTH, (f32)frameWidth));
            } else {
                pointX = (s32)(radiusX * cosAngle);
            }
            pointY = (s32)(radiusY * sinAngle);
            pointY += 224;
            pointY <<= 4;
            pointY += 0x71F7;
            pointX += 256;
            pointX <<= 4;
            pointX += 0x6FF8;
            filterVertex(&fan[i + 1], pointX, pointY, 0, 0xC0000000u, 0, 0);
        }
        x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_FAN, fan, 38);
        x3_pageDone();
    }
    if (count > 0) {
        remaining = count;
        do {
            remaining--;
            queueFilterDraw(0x81, 3, 0, 0, 512, 448, 0, 0, 256, 224);
            x3_drawEnvSendWorkFrameArea();
            gDrawArea.test = 0x50000;
            gDrawArea.flags.pageOffset = frameTag;
            queueFilterDraw(0x80, 3, 0, 0, 256, 224, 0, 0, 512, 448);
            x3_drawEnvSendFrameWorkInsetArea();
            gDrawArea.test = 0x30000;
        } while (remaining != 0);
    }
    queueFilterDraw(0x80, 3, 0, 0, 512, 448, 0, 0, 512, 448);
    do {
        x3_drawEnvSendWorkDisplayArea();
    } while (0);
}

/* The color filter settings: brightness, contrast and a tint color. */
typedef struct ColorFilter {
    u8 unk00[4];
    s32 brightness; /* +0x04: added to the 0x80 (1.0) blend factor */
    s32 contrast;   /* +0x08: > 0 raises, < 0 lowers the contrast */
    s32 red;        /* +0x0C: the hue in degrees when alpha is 0 */
    s32 green;      /* +0x10: the saturation when alpha is 0 */
    s32 blue;       /* +0x14: the value - 0x80 when alpha is 0 */
    s32 alpha;      /* +0x18: 0 = the tint is hue, saturation and value with alpha 0x80 */
    u8 unk1C[0x50 - 0x1C];
    u32 unk50_0 : 2;
    u32 composite : 1; /* +0x50 bit 2: filter the work page, then blend it onto the displayed page */
} ColorFilter;

/* Queues the copy of one column of the source page, rows top to bottom, to the top half of the frame page. */
static inline void xglFilterQueueColumnCopy(s32 workBase, s32 frameBase, s32 left, s32 top, s32 right, s32 bottom) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = workBase;
    drawRecord->frameBase = frameBase;
    drawRecord->textureBlockWidth = 8;
    drawRecord->texturePsm = 0;
    drawRecord->frameBlockWidth = 8;
    drawRecord->framePsm = 0;
    drawRecord->blendFix = 0x80;
    drawRecord->blendMode = 3;
    drawRecord->sourceRect[0] = left;
    drawRecord->sourceRect[1] = top;
    drawRecord->sourceRect[2] = right;
    drawRecord->sourceRect[3] = bottom;
    drawRecord->destinationRect[0] = left;
    drawRecord->destinationRect[1] = 0;
    drawRecord->destinationRect[2] = right;
    drawRecord->destinationRect[3] = 0xE0;
    x3_drawEnvSendRecordPacket();
}

/* Untextured sprite over the full screen width, from row top to row bottom (vertex words). */
static void correctFillStrips(const X3PageDraw *draw, s32 top, s32 bottom, u32 rgba) {
    x3_pageDrawFill(draw, 0x6FF8, top, 0x200 * 16 + 0x6FF8, bottom, 0, rgba);
}

/* Textured sprite over the full screen width reading columns 0..512 and rows 0..textureBottom (sixteenths of a texel). */
static void correctTextureStrips(const X3PageDraw *draw, s32 top, s32 textureBottom, s32 bottom, u32 rgba) {
    x3_pageDrawSprite(draw, 0x6FF8, top, 0x200 * 16 + 0x6FF8, bottom, 0, 0, 0x200 * 16, textureBottom, 0, rgba);
}

/* Inverts the page: white minus the frame, written to the colours only. */
static void correctInvert(s32 page) {
    X3PageDraw draw;

    filterDrawValues(&draw, page, -1, 0);
    draw.test = DRAW_TEST_ALWAYS;
    draw.colorMask = ZR_WRITE_RGB;
    /* (Cs - Cd) * 0x80 / 128 with Cs white: the difference by the source alpha 0x80. */
    x3_pageDrawBlend(&draw, 0, 1, 0, 2, 0);
    correctFillStrips(&draw, 0x71F7, 0x8DF7, 0x80FFFFFFu);
}

/* Keeps the part of the page above mid gray: the page minus 0x80, from row top to row bottom. */
static void correctThreshold(s32 page, s32 top, s32 bottom) {
    X3PageDraw draw;

    filterDrawValues(&draw, page, -1, 0);
    draw.test = DRAW_TEST_ALWAYS;
    draw.colorMask = ZR_WRITE_RGB;
    /* (Cd - Cs) * 0x80 / 128 is Cd - Cs * 0x80 / 128. */
    x3_pageDrawBlend(&draw, 2, 0, 2, 1, 0x80);
    correctFillStrips(&draw, top, bottom, 0x80808080u);
}

/* Adds (contrast > 0) or subtracts the thresholded texture page, times the contrast, to the destination page. */
static void correctAddScaled(s32 destinationPage, s32 texturePage, s32 contrast, s32 top, s32 textureBottom,
                             s32 bottom) {
    X3PageDraw draw;

    filterDrawValues(&draw, destinationPage, texturePage, 1);
    draw.test = DRAW_TEST_ALWAYS;
    draw.colorMask = ZR_WRITE_RGB;
    if (contrast > 0) {
        x3_pageDrawBlend(&draw, 0, 2, 2, 1, contrast);
    } else {
        x3_pageDrawBlend(&draw, 2, 0, 2, 1, -contrast);
    }
    correctTextureStrips(&draw, top, textureBottom, bottom, DRAW_RGBA_NEUTRAL);
}

/* The contrast step on the work page: each half of sourcePage is copied to the spare page, thresholded there and
 * added back onto its half of the work page. */
static void correctContrastHalves(s32 sourcePage, s32 contrast) {
    s32 half;
    s32 top;
    s32 bottom;

    for (half = 0, top = 0; half < 2; half++) {
        bottom = top + 0xE0;
        xglFilterQueueColumnCopy(sourcePage, RENDER_PAGES.texture_base, 0, top, 0x200, bottom);
        correctThreshold(RENDER_PAGES.texture_base, 0x71F7, 0x7FF7);
        correctAddScaled(RENDER_PAGES.work_buffer_base, RENDER_PAGES.texture_base, contrast, top * 16 + 0x71F7, 0xE00,
                         bottom * 16 + 0x71F7);
        top = bottom;
    }
}

/* The contrast step on the displayed page itself. */
static void correctContrastDirect(s32 contrast) {
    x3_drawEnvSetLarge();
    correctThreshold(RENDER_PAGES.work_buffer_base, 0x71F7, 0x8DF7);
    correctAddScaled(RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, contrast, 0x71F7, 0x1C00, 0x8DF7);
}

/* Screen filter 29, CORRECT in the game's filter name list.
 * Applies the colour filter (brightness, contrast, tint) to the frame. With the composite flag it works on the work
 * page and blends the result onto the displayed page. Colours are clamped at 255 as the original set them. */
void x3_filterCorrectDraw(ColorFilter *filter) {
    s32 hue = filter->red % 360;
    s32 saturation = filter->green & 0xFF;
    s32 maxChannel = (filter->blue + 0x80) & 0xFF;
    s32 alpha = 0x80;
    s32 tintAlpha = filter->alpha;
    s32 red;
    s32 green;
    s32 blue;
    s32 brightness = filter->brightness;
    s32 contrast = filter->contrast;
    s32 page;
    X3PageDraw draw;

    green = saturation;
    if (tintAlpha != 0) {
        alpha = tintAlpha & 0xFF;
    }
    red = filter->red & 0xFF;
    blue = filter->blue & 0xFF;
    if (x3_xglFilterShouldSkip()) {
        return;
    }
    if (filter->composite) {
        x3_drawEnvSetLarge();
    }

    if (brightness != 0) {
        page = filter->composite ? x3_gRenderStateBlock.work_buffer_base : x3_gRenderStateBlock.display_buffer_base;
        /* The page read back into itself, times (brightness + 0x80) / 128. */
        filterDrawValues(&draw, page, page, 1);
        draw.test = DRAW_TEST_ALWAYS;
        draw.colorMask = ZR_WRITE_RGB;
        x3_pageDrawBlend(&draw, 0, 2, 2, 2, brightness + 0x80);
        correctTextureStrips(&draw, 0x71F7, 0x1C00, 0x8DF7, DRAW_RGBA_NEUTRAL);
    }

    if (contrast != 0) {
        if (filter->composite) {
            correctContrastHalves(x3_gRenderStateBlock.display_buffer_base, contrast);
        } else {
            correctContrastDirect(contrast);
        }
        if (filter->composite) {
            correctInvert(x3_gRenderStateBlock.work_buffer_base);
            correctContrastHalves(x3_gRenderStateBlock.work_buffer_base, contrast);
            correctInvert(x3_gRenderStateBlock.work_buffer_base);
        } else {
            correctInvert(x3_gRenderStateBlock.display_buffer_base);
            correctContrastDirect(contrast);
            correctInvert(x3_gRenderStateBlock.display_buffer_base);
        }
    }

    if (tintAlpha != 0 ? (red != 0x80 || green != 0x80 || blue != 0x80)
                       : (hue != 0 || saturation != 0 || maxChannel != 0x80)) {
        page = filter->composite ? x3_gRenderStateBlock.work_buffer_base : x3_gRenderStateBlock.display_buffer_base;
        if (tintAlpha == 0) {
            x3_colorHsvToRgb(hue, saturation, maxChannel, &red, &green, &blue);
        }
        /* The page read back into itself, modulated by the tint and times alpha / 128. */
        filterDrawValues(&draw, page, page, 1);
        draw.test = DRAW_TEST_ALWAYS;
        draw.colorMask = ZR_WRITE_RGB;
        x3_pageDrawBlend(&draw, 0, 2, 2, 2, alpha);
        correctTextureStrips(&draw, 0x71F7, 0x1C00, 0x8DF7,
                             (u32)(red & 0xFF) | ((u32)(green & 0xFF) << 8) | ((u32)(blue & 0xFF) << 16) | 0x80000000u);
    }

    if (filter->composite) {
        /* The work page onto the display through the destination alpha. */
        filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 1);
        draw.test = DRAW_TEST_ALWAYS;
        draw.colorMask = ZR_WRITE_RGB;
        x3_pageDrawBlendMode(&draw, 4, 0);
        correctTextureStrips(&draw, 0x71F7, 0x1C00, 0x8DF7, DRAW_RGBA_NEUTRAL);
    }
    x3_pageDone();
}

XglCamera *x3_xglStudioSelectGetActiveCamera(int studio_index);

/* The pages the blur passes use: the display page, the work page and the spare page. */
#define BLUR_WORK_PAGE RENDER_PAGES.work_buffer_base
#define BLUR_SPARE_PAGE RENDER_PAGES.texture_base
#define BLUR_DRAW_PAGE RENDER_PAGES.display_buffer_base
/* The 512x448 frame buffer in pixels, centred on the 2048 drawing origin. */
#define BLUR_HEIGHT 448
/* The shrunk copy: a quarter of the frame in each direction, never smaller than the minimum. */
#define BLUR_SHRUNK_WIDTH 128
#define BLUR_SHRUNK_HEIGHT 112
#define BLUR_MIN_SHRUNK_WIDTH 64
#define BLUR_MIN_SHRUNK_HEIGHT 56
#define BLUR_X(x) (((2048 - WAVE_CELL / 2 + (x)) << 4) - 8)
/* Camera window corners as vertex words, from cameraPageWindow(). */
#define BLUR_WINDOW_LEFT_X(win) BLUR_X((int)(win)[0])
#define BLUR_Y(y) (((2048 - BLUR_HEIGHT / 2 + (y)) << 4) - 9)
#define BLUR_WINDOW_TOP_Y(win) BLUR_Y((int)(win)[1])
#define BLUR_WINDOW_RIGHT_X(win) BLUR_X((int)(win)[2])
#define BLUR_WINDOW_BOTTOM_Y(win) BLUR_Y((int)(win)[3])

/* The state of the sprites of one blend pass of the soft focus. */
static X3PageDraw blurDraw;

/* A draw of the blur family: target from texture (-1 for none), the texel alpha taken, bilinear, over the whole
 * picture, the depth test "always", the mask kept. */
static void blurDrawValues(X3PageDraw *draw, s32 targetBase, s32 textureBase) {
    filterDrawValues(draw, targetBase, textureBase, 1);
    draw->linear = 1;
    draw->test = DRAW_TEST_ALWAYS;
    x3_pageDrawScissor(draw, 0, WAVE_CELL - 1, 0, BLUR_HEIGHT - 1);
}

/* Starts a pass that adds the spare page into the work page at alpha, all four channels written. */
void x3_blurBeginBlendPass(XglPacket *packet, int alpha) {
    (void)packet;
    blurDrawValues(&blurDraw, BLUR_WORK_PAGE, BLUR_SPARE_PAGE);
    x3_pageDrawBlend(&blurDraw, 0, 2, 2, 1, alpha);
}

/* Ends a pass of sprites. The original sent its queued registers here. */
void x3_gifStateFlushAndCloseDirect(XglPacket *packet) {
    (void)packet;
}

/* One sprite of the pass: width x height texels of the spare page drawn 128 x 112 at (offsetX, offsetY). */
void x3_blurQueueSprite(XglPacket *packet, unsigned int width, unsigned int height, int offsetX, int offsetY,
                        int alpha) {
    (void)packet;
    (void)alpha;
    x3_pageDrawSprite(&blurDraw, BLUR_X(offsetX), BLUR_Y(offsetY), BLUR_X(offsetX + BLUR_SHRUNK_WIDTH),
                      BLUR_Y(offsetY + BLUR_SHRUNK_HEIGHT), 0, 0, (s32)width * 16, (s32)height * 16, 0,
                      DRAW_RGBA_NEUTRAL);
}

/* Where the pass copies are offset: radial = eight neighbours, diagonal = four corners, horizontal/vertical = sides. */
typedef enum BlurOffsetPattern {
    BLUR_PATTERN_RADIAL,
    BLUR_PATTERN_DIAGONAL,
    BLUR_PATTERN_HORIZONTAL,
    BLUR_PATTERN_VERTICAL
} BlurOffsetPattern;

/* Parameter block of filterSoftFocusDraw. */
typedef struct BlurParams {
    s32 unusedWord00;
    s32 alpha;         /* +0x04 */
    s32 offsetPattern; /* +0x08: BlurOffsetPattern */
    s32 passCount;     /* +0x0C */
} BlurParams;

/* One blur pass tail: the copy size is the full size divided by the pass number (not below the minimum), then the
 * 128 x 112 corner of the work page is drawn into the spare page at that size, colours only, without blending. */
#define BLUR_SHRINK_PASS(packet, fullWidth, fullHeight, passIndex, alpha, width, height)                               \
    {                                                                                                                  \
        X3PageDraw shrinkDraw;                                                                                         \
                                                                                                                       \
        width = fullWidth / passIndex;                                                                                 \
        if (width < BLUR_MIN_SHRUNK_WIDTH) {                                                                           \
            width = BLUR_MIN_SHRUNK_WIDTH;                                                                             \
        }                                                                                                              \
        height = fullHeight / passIndex;                                                                               \
        if (height < BLUR_MIN_SHRUNK_HEIGHT) {                                                                         \
            height = BLUR_MIN_SHRUNK_HEIGHT;                                                                           \
        }                                                                                                              \
        blurDrawValues(&shrinkDraw, BLUR_SPARE_PAGE, BLUR_WORK_PAGE);                                                  \
        shrinkDraw.colorMask = ZR_WRITE_RGB;                                                                           \
        x3_pageDrawSprite(&shrinkDraw, BLUR_X(0), BLUR_Y(0), BLUR_X(width), BLUR_Y(height), 0, 0,                      \
                          BLUR_SHRUNK_WIDTH * 16, BLUR_SHRUNK_HEIGHT * 16, 0, DRAW_RGBA_NEUTRAL);                      \
    }

/* Screen filter 30, SOFTFOCUS in the game's filter name list.
 * Shrinks the camera window into the corner of page BLUR_SPARE_PAGE, darkens page BLUR_WORK_PAGE, then blends the
 * shrunk copy back passCount - 1 times with offsets of the pass number (the pattern picked by offsetPattern), shrinking
 * it again after every pass, and finally stretches the result back over the camera window. */
void x3_filterSoftFocusDraw(BlurParams *blurParams, XglPacket *packet) {
    int offsetPattern;
    int passCount;
    int alpha;
    XglCamera *camera;
    int fullWidth;
    int fullHeight;
    int width;
    int height;
    int passIndex;
    X3PageDraw draw;
    float win[4];

    alpha = blurParams->alpha;
    offsetPattern = blurParams->offsetPattern;
    passCount = blurParams->passCount;
    camera = x3_xglStudioSelectGetActiveCamera(0);

    if (x3_xglFilterShouldSkip() != 0) {
        return;
    }
    cameraPageWindow(camera, win);
    fullWidth = (win[2] - win[0]) / WAVE_CELL * 256.0f;
    fullHeight = (win[3] - win[1]) * (1.0f / BLUR_HEIGHT) * 224.0f;

    /* The camera window of the display shrunk into the spare page's corner, colours only, without blending. */
    blurDrawValues(&draw, BLUR_SPARE_PAGE, BLUR_DRAW_PAGE);
    draw.colorMask = ZR_WRITE_RGB;
    x3_pageDrawSprite(&draw, BLUR_X(0), BLUR_Y(0), BLUR_X(fullWidth), BLUR_Y(fullHeight), (s32)(win[0] * 16.0f),
                      (s32)(win[1] * 16.0f), (s32)(win[2] * 16.0f), (s32)(win[3] * 16.0f), 0, DRAW_RGBA_NEUTRAL);

    /* The work page's corner filled black, colours only (the blend set for it is not enabled). */
    blurDrawValues(&draw, BLUR_WORK_PAGE, -1);
    draw.colorMask = ZR_WRITE_RGB;
    x3_pageDrawFill(&draw, BLUR_X(0), BLUR_Y(0), BLUR_X(148), BLUR_Y(132), 0, 0);

    width = fullWidth;
    height = fullHeight;
    switch (offsetPattern) {
    case BLUR_PATTERN_RADIAL:
        for (passIndex = 1; passIndex < passCount; passIndex++) {
            x3_blurBeginBlendPass(packet, alpha);
            if (passIndex >= 3) {
                x3_blurQueueSprite(packet, width, height, passIndex, 0, alpha);
                x3_blurQueueSprite(packet, width, height, -passIndex, 0, alpha);
                x3_blurQueueSprite(packet, width, height, 0, passIndex, alpha);
                x3_blurQueueSprite(packet, width, height, 0, -passIndex, alpha);
            }
            x3_blurQueueSprite(packet, width, height, passIndex, passIndex, alpha);
            x3_blurQueueSprite(packet, width, height, -passIndex, passIndex, alpha);
            x3_blurQueueSprite(packet, width, height, passIndex, -passIndex, alpha);
            x3_blurQueueSprite(packet, width, height, -passIndex, -passIndex, alpha);
            x3_gifStateFlushAndCloseDirect(packet);
            BLUR_SHRINK_PASS(packet, fullWidth, fullHeight, passIndex, alpha, width, height);
        }
        break;
    case BLUR_PATTERN_DIAGONAL:
        for (passIndex = 1; passIndex < passCount; passIndex++) {
            x3_blurBeginBlendPass(packet, alpha);
            x3_blurQueueSprite(packet, width, height, passIndex, passIndex, alpha);
            x3_blurQueueSprite(packet, width, height, -passIndex, passIndex, alpha);
            x3_blurQueueSprite(packet, width, height, passIndex, -passIndex, alpha);
            x3_blurQueueSprite(packet, width, height, -passIndex, -passIndex, alpha);
            x3_gifStateFlushAndCloseDirect(packet);
            BLUR_SHRINK_PASS(packet, fullWidth, fullHeight, passIndex, alpha, width, height);
        }
        break;
    case BLUR_PATTERN_HORIZONTAL:
        for (passIndex = 1; passIndex < passCount; passIndex++) {
            x3_blurBeginBlendPass(packet, alpha);
            x3_blurQueueSprite(packet, width, height, passIndex, 0, alpha);
            x3_blurQueueSprite(packet, width, height, -passIndex, 0, alpha);
            x3_blurQueueSprite(packet, width, height, passIndex, 0, alpha);
            x3_blurQueueSprite(packet, width, height, -passIndex, 0, alpha);
            x3_gifStateFlushAndCloseDirect(packet);
            BLUR_SHRINK_PASS(packet, fullWidth, fullHeight, passIndex, alpha, width, height);
        }
        break;
    case BLUR_PATTERN_VERTICAL:
        for (passIndex = 1; passIndex < passCount; passIndex++) {
            x3_blurBeginBlendPass(packet, alpha);
            x3_blurQueueSprite(packet, width, height, 0, passIndex, alpha);
            x3_blurQueueSprite(packet, width, height, 0, -passIndex, alpha);
            x3_blurQueueSprite(packet, width, height, 0, passIndex, alpha);
            x3_blurQueueSprite(packet, width, height, 0, -passIndex, alpha);
            x3_gifStateFlushAndCloseDirect(packet);
            BLUR_SHRINK_PASS(packet, fullWidth, fullHeight, passIndex, alpha, width, height);
        }
        break;
    }

    /* The work page's corner added back over the camera window of the display, its texels held to the corner. */
    blurDrawValues(&draw, BLUR_DRAW_PAGE, BLUR_WORK_PAGE);
    draw.colorMask = ZR_WRITE_RGB;
    x3_pageDrawScissor(&draw, (s32)win[0], (s32)win[2] - 1, (s32)win[1], (s32)win[3] - 1);
    x3_pageDrawClamp(&draw, 0, BLUR_SHRUNK_WIDTH, 0, BLUR_SHRUNK_HEIGHT);
    x3_pageDrawBlend(&draw, 0, 2, 2, 1, 0x80);
    x3_pageDrawSprite(&draw, BLUR_WINDOW_LEFT_X(win), BLUR_WINDOW_TOP_Y(win), BLUR_WINDOW_RIGHT_X(win),
                      BLUR_WINDOW_BOTTOM_Y(win), 0, 0, BLUR_SHRUNK_WIDTH * 16, BLUR_SHRUNK_HEIGHT * 16, 0,
                      DRAW_RGBA_NEUTRAL);
    x3_pageDone();
}

/* Parameter block of filterScreenBlurDraw. */
typedef struct FocusBlurParams {
    s32 unusedWord00;
    u32 depth;     /* +0x04: Z of the sharp plane */
    u32 passCount; /* +0x08 */
    s32 alpha;     /* +0x0C: FIX of the final blend */
    s32 depthTest; /* +0x10: nonzero tests the destination alpha instead of the depth */
    u32 blendMode; /* +0x14 */
} FocusBlurParams;

/* A copy of width x height texels of texture into target at (0, 0) as dw x dh pixels, all four channels written,
 * after a black fill of fillW x fillH with alpha 0x80. A region clamp is kept when clampOn is set. */
static void screenBlurCopy(s32 targetBase, s32 textureBase, s32 fillW, s32 fillH, s32 u0, s32 v0, s32 u1, s32 v1,
                           s32 dw, s32 dh, s32 clampOn) {
    X3PageDraw draw;

    blurDrawValues(&draw, targetBase, textureBase);
    if (clampOn) {
        x3_pageDrawClamp(&draw, 0, 319, 0, 279);
    }
    x3_pageDrawFill(&draw, BLUR_X(0), BLUR_Y(0), BLUR_X(fillW), BLUR_Y(fillH), 0, 0x80000000u);
    x3_pageDrawSprite(&draw, BLUR_X(0), BLUR_Y(0), BLUR_X(0) + dw * 16, BLUR_Y(0) + dh * 16, u0, v0, u1, v1, 0,
                      DRAW_RGBA_NEUTRAL);
}

/* Screen filter 33, SCR BLUR in the game's filter name list.
 * Marks the pixels behind the sharp plane in the mask of the display page, shrinks the frame into page
 * BLUR_SPARE_PAGE, blurs it there passCount + 1 times through page BLUR_WORK_PAGE, and blends the result back over the
 * camera window where the mask (or the depth) allows it. */
void x3_filterScreenBlurDraw(FocusBlurParams *blurParams, XglPacket *packet) {
    u32 depth;
    u32 passCount;
    int alpha;
    int depthTest;
    u32 blendMode;
    XglCamera *camera;
    u32 blurPass;
    int width;
    int height;
    X3PageDraw draw;
    float win[4];

    (void)packet;
    depth = blurParams->depth;
    passCount = blurParams->passCount;
    alpha = blurParams->alpha;
    depthTest = blurParams->depthTest;
    blendMode = blurParams->blendMode;
    camera = x3_xglStudioSelectGetActiveCamera(0);

    if (x3_xglFilterShouldSkip() != 0) {
        return;
    }
    cameraPageWindow(camera, win);

    if (depthTest) {
        /* The mask of the camera window cleared, then set where the plane at depth passes "greater or equal". The
         * original followed with a third alpha-only sprite whose alpha test (alpha 0x80 at most 1) never passed. */
        blurDrawValues(&draw, BLUR_DRAW_PAGE, -1);
        draw.colorMask = ZR_WRITE_A;
        draw.maskWrite = ZR_MASK_CLEAR;
        x3_pageDrawFill(&draw, BLUR_WINDOW_LEFT_X(win), BLUR_WINDOW_TOP_Y(win), BLUR_WINDOW_RIGHT_X(win),
                        BLUR_WINDOW_BOTTOM_Y(win), 0xFFFFFF, 0);
        draw.maskWrite = ZR_MASK_KEEP;
        draw.fba = 1;
        draw.test = DRAW_TEST_GEQUAL;
        x3_pageDrawFill(&draw, BLUR_WINDOW_LEFT_X(win), BLUR_WINDOW_TOP_Y(win), BLUR_WINDOW_RIGHT_X(win),
                        BLUR_WINDOW_BOTTOM_Y(win), depth, DRAW_RGBA_NEUTRAL);
    }
    /* The camera window of the display shrunk into the spare page's 256 x 224 corner. */
    screenBlurCopy(BLUR_SPARE_PAGE, BLUR_DRAW_PAGE, 266, 234, (s32)(win[0] * 16.0f), (s32)(win[1] * 16.0f),
                   (s32)(win[2] * 16.0f), (s32)(win[3] * 16.0f), 256, 224, 0);

    /* The work page's corner filled black. */
    blurDrawValues(&draw, BLUR_WORK_PAGE, -1);
    x3_pageDrawFill(&draw, BLUR_X(0), BLUR_Y(0), BLUR_X(266), BLUR_Y(234), 0, 0x80000000u);

    for (blurPass = 0; blurPass <= passCount; blurPass++) {
        if (depthTest) {
            screenBlurCopy(BLUR_WORK_PAGE, BLUR_SPARE_PAGE, 330, 290, 0, 0, 256 * 16, 224 * 16, 320, 280, 1);
            screenBlurCopy(BLUR_SPARE_PAGE, BLUR_WORK_PAGE, 0, 0, 0, 0, 320 * 16, 280 * 16, 256, 224, 1);
        } else {
            height = 560 / (int)(blurPass + 2);
            width = 640 / (int)(blurPass + 2);
            screenBlurCopy(BLUR_WORK_PAGE, BLUR_SPARE_PAGE, width + 10, height + 10, 0, 0, 256 * 16, 224 * 16, width,
                           height, 1);
            screenBlurCopy(BLUR_SPARE_PAGE, BLUR_WORK_PAGE, 0, 0, 0, 0, width * 16, height * 16, 256, 224, 1);
        }
    }

    /* The blurred corner over the camera window of the display, where the mask is clear or by depth. */
    blurDrawValues(&draw, BLUR_DRAW_PAGE, BLUR_SPARE_PAGE);
    draw.colorMask = ZR_WRITE_RGB;
    x3_pageDrawScissor(&draw, (s32)win[0], (s32)win[2] - 1, (s32)win[1], (s32)win[3] - 1);
    x3_pageDrawClamp(&draw, 0, 319, 0, 279);
    draw.test = depthTest ? 0x34000 : DRAW_TEST_GEQUAL;
    switch (blendMode) {
    case 1: x3_pageDrawBlendMode(&draw, 1, alpha); break;
    case 2: x3_pageDrawBlendMode(&draw, 2, alpha); break;
    default: x3_pageDrawBlendMode(&draw, 0, alpha); break;
    }
    x3_pageDrawSprite(&draw, BLUR_WINDOW_LEFT_X(win), BLUR_WINDOW_TOP_Y(win), BLUR_WINDOW_RIGHT_X(win),
                      BLUR_WINDOW_BOTTOM_Y(win), 0, 0, 256 * 16, 224 * 16, depth, DRAW_RGBA_NEUTRAL);
    x3_pageDone();
}

typedef struct ColorTintParams {
    u8 unmodeled_00[4];
    u8 red; /* +0x04 */
    u8 unmodeled_05[3];
    u8 green; /* +0x08 */
    u8 unmodeled_09[3];
    u8 blue; /* +0x0C */
    u8 unmodeled_0D[3];
    u8 fix; /* +0x10: the constant of the blend */
    u8 unmodeled_11[3];
    u8 blendMode; /* +0x14 */
} ColorTintParams;

/* Screen filter 34, COLOR in the game's filter name list.
 * Draws a copy of the camera window tinted with the red, green and blue fields of tint into the display page. The
 * blend is picked by blendMode (0, 1, 2, other values behave as 0) and uses the fix field as its constant. */
void x3_filterColorDraw(ColorTintParams *tint, XglPacket *packet) {
    u8 green;
    s32 blendMode;
    u8 red;
    u8 blue;
    u8 fix;
    XglCamera *camera;
    X3PageDraw draw;
    s32 left;
    s32 top;
    s32 right;
    s32 bottom;
    float win[4];

    (void)packet;
    red = tint->red;
    green = tint->green;
    blue = tint->blue;
    fix = tint->fix;
    blendMode = tint->blendMode;
    camera = x3_xglStudioSelectGetActiveCamera(0);
    if (x3_xglFilterShouldSkip() != 0) {
        return;
    }
    cameraPageWindow(camera, win);
    left = (s32)win[0];
    top = (s32)win[1];
    right = (s32)win[2];
    bottom = (s32)win[3];

    /* The camera window of the display copied into the work page, colours only. */
    filterDrawValues(&draw, RENDER_PAGES.work_buffer_base, RENDER_PAGES.display_buffer_base, 1);
    draw.test = DRAW_TEST_ALWAYS;
    draw.colorMask = ZR_WRITE_RGB;
    x3_pageDrawScissor(&draw, left, right - 1, top, bottom - 1);
    x3_pageDrawSprite(&draw, BLUR_WINDOW_LEFT_X(win), BLUR_WINDOW_TOP_Y(win), BLUR_WINDOW_RIGHT_X(win),
                      BLUR_WINDOW_BOTTOM_Y(win), left * 16, top * 16, right * 16, bottom * 16, 0, DRAW_RGBA_NEUTRAL);

    /* Drawn back tinted. The original's test word here has the depth test off, which draws as "always". */
    filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.work_buffer_base, 1);
    draw.test = 0x20000;
    draw.colorMask = ZR_WRITE_RGB;
    x3_pageDrawScissor(&draw, left, right - 1, top, bottom - 1);
    switch (blendMode) {
    case 1: x3_pageDrawBlendMode(&draw, 1, fix); break;
    case 2: x3_pageDrawBlendMode(&draw, 2, fix); break;
    default: x3_pageDrawBlendMode(&draw, 0, fix); break;
    }
    x3_pageDrawSprite(&draw, BLUR_WINDOW_LEFT_X(win), BLUR_WINDOW_TOP_Y(win), BLUR_WINDOW_RIGHT_X(win),
                      BLUR_WINDOW_BOTTOM_Y(win), left * 16, top * 16, right * 16, bottom * 16, 0,
                      (u32)red | ((u32)green << 8) | ((u32)blue << 16) | 0x80000000u);
    x3_pageDone();
}

#define DRAW_BUFFERS (&x3_gRenderStateBlock)

/* Parameters of WIPE (filter 31): step counts the steps taken towards phaseLimit. */
typedef struct WipeParams {
    u8 unmodeled_00;
    u8 state;
    u8 unmodeled_02[2];
    u32 phaseLimit;
    s32 drawMode;
    s32 wipeKind;
    s32 restartRequested;
    u8 unmodeled_14[44];
    s32 step;
    u8 unmodeled_44[12];
    u32 flags;
} WipeParams;

/* Sets the blend fields and the source and destination rectangles of the draw record. */
static inline void drawAreaSetWindowRect(s32 blendFix, s32 blendMode, s32 sourceX, s32 sourceY, s32 sourceW,
                                         s32 sourceH, s32 destinationX, s32 destinationY, s32 destinationW,
                                         s32 destinationH) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->blendFix = blendFix;
    drawRecord->blendMode = blendMode;
    drawRecord->sourceRect[0] = sourceX;
    drawRecord->sourceRect[1] = sourceY;
    drawRecord->sourceRect[2] = sourceW;
    drawRecord->sourceRect[3] = sourceH;
    drawRecord->destinationRect[0] = destinationX;
    drawRecord->destinationRect[1] = destinationY;
    drawRecord->destinationRect[2] = destinationW;
    drawRecord->destinationRect[3] = destinationH;
}

/* Sets the draw record of a frame: work and frame pages, block size, texturePsm/framePsm, blend fields and both
 * rectangles. */
static inline void drawAreaQueueFrame(s32 workBase, s32 frameBase, s32 textureBlockWidth, s32 frameBlockWidth,
                                      s32 texturePsm, s32 framePsm, s32 blendFix, s32 blendMode, s32 sourceX,
                                      s32 sourceY, s32 sourceW, s32 sourceH, s32 destinationX, s32 destinationY,
                                      s32 destinationW, s32 destinationH) {
    DrawEnvRecord *drawRecord;

    drawRecord = x3_drawEnvGetRecord();
    drawRecord->workBase = workBase;
    drawRecord->textureBlockWidth = textureBlockWidth;
    drawRecord->texturePsm = texturePsm;
    drawRecord->frameBase = frameBase;
    drawRecord->frameBlockWidth = frameBlockWidth;
    drawRecord->framePsm = framePsm;
    drawRecord->blendFix = blendFix;
    drawRecord->blendMode = blendMode;
    drawRecord->sourceRect[0] = sourceX;
    drawRecord->sourceRect[1] = sourceY;
    drawRecord->sourceRect[2] = sourceW;
    drawRecord->sourceRect[3] = sourceH;
    drawRecord->destinationRect[0] = destinationX;
    drawRecord->destinationRect[1] = destinationY;
    drawRecord->destinationRect[2] = destinationW;
    drawRecord->destinationRect[3] = destinationH;
}

/* Screen filter 31, WIPE in the game's filter name list.
 * One frame of a wipe transition over the draw page. State 0 sets the draw mode and moves to state 1; state 1
 * draws the wipe rectangle of wipeKind for the current step, then advances the step. A pending restart resets the
 * wipe to state 0. */
void x3_filterWipeDraw(WipeParams *wipe, XglPacket *packet) {
    s32 *wipeStep;
    s32 *restartRequest;
    u32 drawMode;
    u32 wipeKind;
    f32 progress;
    s32 reachedEnd;

    wipeStep = &wipe->step;
    restartRequest = &wipe->restartRequested;
    drawMode = wipe->drawMode;
    wipeKind = wipe->wipeKind;
    reachedEnd = *wipeStep == (s32)wipe->phaseLimit;
    if (zstep_active() && x3_StepShown < 1.0f && *wipeStep > 0 && wipe->phaseLimit > 0 &&
        (!reachedEnd || *restartRequest == 0)) {
        progress = zgs_console_div((f32)*wipeStep - (1.0f - x3_StepShown), (f32)wipe->phaseLimit);
    } else {
        progress = zgs_console_div((f32)*wipeStep, (f32)wipe->phaseLimit);
    }
    x3_drawRectOnPageNoFba(DRAW_BUFFERS->display_buffer_base, 0, 0, 512, 448);

    switch (wipe->state) {
    case 0:
        if (!x3_StepDrawRun) {
            switch (drawMode) {
            case 0:
            default: x3_drawEnvSetLarge(); break;
            case 1: x3_drawEnvSetHalfDraw(); break;
            case 2:
                drawAreaQueueFrame(DRAW_BUFFERS->display_buffer_base, DRAW_BUFFERS->aux_page, 8, 8, 0, drawMode, 128, 3,
                                   0, 0, 512, 448, 0, 0, 512, 224);
                x3_drawEnvGetRecord()->flags.all |= 0x8000ULL << 17;
                x3_drawEnvGetRecord()->flags.all |= 0x8000ULL << 18;
                x3_drawEnvSendRecordPacket();
                break;
            }
            wipe->state = 1;
        }
        /* fall through */
    case 1:
        if (reachedEnd) {
            if (!x3_StepDrawRun && *restartRequest == 0) {
                wipe->flags |= 2;
            }
            if (!(*restartRequest == 0 && wipe->phaseLimit > 0 && zstep_active() && x3_StepShown < 1.0f)) {
                break;
            }
        } else if (!x3_StepDrawRun) {
            (*wipeStep)++;
        }
        if (x3_xglFilterShouldSkip()) {
            break;
        }
        switch (wipeKind) {
        case 0: x3_drawRectOnPageFba(DRAW_BUFFERS->display_buffer_base, 0, 0, (s32)(progress * 512.0f), 448); break;
        case 1:
            x3_drawRectOnPageFba(DRAW_BUFFERS->display_buffer_base, (s32)((1.0f - progress) * 512.0f), 0, 512, 448);
            break;
        case 2: x3_drawRectOnPageFba(DRAW_BUFFERS->display_buffer_base, 0, 0, 512, (s32)(progress * 448.0f)); break;
        case 3:
            x3_drawRectOnPageFba(DRAW_BUFFERS->display_buffer_base, 0, (s32)((1.0f - progress) * 448.0f), 512, 448);
            break;
        case 4:
            x3_drawRectOnPageFba(DRAW_BUFFERS->display_buffer_base, 0, 0, (s32)(progress * 512.0f),
                                 (s32)(progress * 448.0f));
            break;
        case 5:
            x3_drawRectOnPageFba(DRAW_BUFFERS->display_buffer_base, (s32)((1.0f - progress) * 512.0f), 0, 512,
                                 (s32)(progress * 448.0f));
            break;
        case 6:
            x3_drawRectOnPageFba(DRAW_BUFFERS->display_buffer_base, 0, (s32)((1.0f - progress) * 448.0f),
                                 (s32)(progress * 512.0f), 448);
            break;
        case 7:
            x3_drawRectOnPageFba(DRAW_BUFFERS->display_buffer_base, (s32)((1.0f - progress) * 512.0f),
                                 (s32)((1.0f - progress) * 448.0f), 512, 448);
            break;
        case 8:
            x3_drawRectOnPageFba(DRAW_BUFFERS->display_buffer_base, 256 - (s32)(progress * 256.0f),
                                 224 - (s32)(progress * 224.0f), (s32)(progress * 256.0f) + 256,
                                 (s32)(progress * 224.0f) + 224);
            break;
        case 9:
            x3_drawRectOnPageFba(DRAW_BUFFERS->display_buffer_base, 256 - (s32)(progress * 256.0f), 0,
                                 (s32)(progress * 256.0f) + 256, 448);
            break;
        case 10:
            x3_drawRectOnPageFba(DRAW_BUFFERS->display_buffer_base, 0, 224 - (s32)(progress * 224.0f), 512,
                                 (s32)(progress * 224.0f) + 224);
            break;
        default:
            if (!x3_StepDrawRun) {
                wipe->flags |= 2;
            }
            return;
        }

        gDrawArea.test = 0x34000ULL;
        switch (drawMode) {
        case 0:
        default:
            drawAreaSetWindowRect(128, 3, 0, 0, 512, 448, 0, 0, 512, 448);
            x3_drawEnvSendWorkDisplayArea();
            break;
        case 1:
            drawAreaSetWindowRect(128, 3, 0, 0, 256, 224, 0, 0, 512, 448);
            x3_drawEnvSendHalfDisplayArea();
            break;
        case 2:
            drawAreaQueueFrame(DRAW_BUFFERS->aux_page, DRAW_BUFFERS->display_buffer_base, 8, 8, drawMode, 0, 128, 3, 0,
                               0, 512, 224, 0, 0, 512, 448);
            x3_drawEnvGetRecord()->flags.all |= 0x8000ULL << 25;
            x3_drawEnvGetRecord()->flags.all |= 0x8000ULL << 26;
            x3_drawEnvSendRecordPacket();
            break;
        }
        gDrawArea.test = 0x30000ULL;
        break;
    }

    if (!x3_StepDrawRun && *restartRequest != 0) {
        wipe->state = 0;
        *wipeStep = 0;
        *restartRequest = 0;
        x3_filterWipeDraw(wipe, packet);
    }
}

typedef struct GradationParams {
    u8 unmodeled_00[4];
    u8 red; /* +0x04 */
    u8 unmodeled_05[3];
    u8 green; /* +0x08 */
    u8 unmodeled_09[3];
    u8 blue; /* +0x0C */
    u8 unmodeled_0d[3];
    u8 alpha; /* +0x10 */
    u8 unmodeled_11[3];
    unsigned int kind; /* +0x14: GradationKind */
    int position;      /* +0x18: progress in pixels, or the centre's x */
    int centerY;       /* +0x1C */
    int width;         /* +0x20 */
    int height;        /* +0x24 */
} GradationParams;

typedef enum GradationKind {
    GRADATION_FROM_BOTTOM,
    GRADATION_FROM_TOP,
    GRADATION_FROM_RIGHT,
    GRADATION_FROM_LEFT,
    GRADATION_CORNER_BOTTOM_LEFT,
    GRADATION_CORNER_TOP_LEFT,
    GRADATION_CORNER_BOTTOM_RIGHT,
    GRADATION_CORNER_TOP_RIGHT,
    GRADATION_ELLIPSE,
    GRADATION_RECTANGLE,
    GRADATION_KIND_COUNT
} GradationKind;

#define GRADATION_PROGRESS_MAX 0x200
#define GRADATION_ELLIPSE_STEPS 41
#define GRADATION_SIDE_STEPS 10

/* The vertices of one gradient strip: the ellipse's 41 steps of two vertices at most. */
static X3DrawVertex gradationStrip[GRADATION_ELLIPSE_STEPS * 2];
static s32 gradationCount;

/* Starts a strip. */
static inline void gradationPacketBegin(void) {
    gradationCount = 0;
}

/* Draws the strip over the display, colours only, blended by its vertex alpha, the depth test "always". */
static inline void gradationPacketSend(void) {
    X3PageDraw draw;

    filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, -1, 0);
    draw.test = DRAW_TEST_ALWAYS;
    draw.colorMask = ZR_WRITE_RGB;
    x3_pageDrawBlend(&draw, 0, 1, 0, 1, 0);
    x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, gradationStrip, gradationCount);
    x3_pageDone();
}

#define GRADATION_VERTEX(alpha, x, y)                                                                                  \
    filterVertex(&gradationStrip[gradationCount++], ((x) << 4) + 0x6FF8, ((y) << 4) + 0x71F7, 0,                       \
                 (u32)(red & 0xFF) | ((u32)(green & 0xFF) << 8) | ((u32)(blue & 0xFF) << 16) |                         \
                     ((u32)((alpha) & 0xFF) << 24),                                                                    \
                 0, 0)

/* Screen filter 32, GRADATION in the game's filter name list.
 * Draws a gouraud-shaded colour gradient over the studio camera's screen: a band from an edge, a corner triangle, or
 * the colour everywhere except an ellipse or rectangle hole. */
void x3_filterGradationDraw(GradationParams *gradation) {
    int red;
    int green;
    int blue;
    int alpha;
    unsigned int kind;
    int position;
    int centerY;
    unsigned int halfWidth;
    unsigned int halfHeight;
    XglCamera *camera;
    float angle;
    float sine;
    float cosine;
    int boxLeft;
    int boxTop;
    int boxRight;
    int boxBottom;
    int screenLeft;
    int screenTop;
    int screenRight;
    int screenBottom;

    red = gradation->red;
    green = gradation->green;
    blue = gradation->blue;
    alpha = gradation->alpha;
    kind = gradation->kind;
    position = gradation->position;
    centerY = gradation->centerY;
    halfWidth = gradation->width >> 1;
    halfHeight = gradation->height >> 1;
    camera = x3_xglStudioSelectGetActiveCamera(0);
    {
        float win[4];

        cameraPageWindow(camera, win);
        screenLeft = win[0];
        screenTop = win[1];
        screenRight = win[2];
        screenBottom = win[3];
    }
    if (x3_xglFilterShouldSkip()) {
        return;
    }
    if (alpha == 0) {
        return;
    }
    if (kind >= GRADATION_KIND_COUNT) {
        return;
    }
    if ((unsigned int)position > GRADATION_PROGRESS_MAX) {
        return;
    }

    switch (kind) {
    case GRADATION_FROM_BOTTOM:
    case GRADATION_FROM_TOP:
    case GRADATION_FROM_RIGHT:
    case GRADATION_FROM_LEFT: {
        int left;
        int top;
        int right;
        int bottom;
        int alphaTopLeft;
        int alphaBottomLeft;
        int alphaTopRight;
        int alphaBottomRight;

        switch (kind) {
        case GRADATION_FROM_BOTTOM:
            left = screenLeft;
            top = screenTop + position;
            right = screenRight;
            bottom = screenBottom;
            alphaTopLeft = alphaTopRight = 0;
            alphaBottomLeft = alphaBottomRight = alpha;
            break;
        case GRADATION_FROM_TOP:
            left = screenLeft;
            top = screenTop;
            right = screenRight;
            bottom = screenBottom - position;
            alphaTopLeft = alphaTopRight = alpha;
            alphaBottomLeft = alphaBottomRight = 0;
            break;
        case GRADATION_FROM_RIGHT:
            left = screenLeft + position;
            top = screenTop;
            right = screenRight;
            bottom = screenBottom;
            alphaTopLeft = alphaBottomLeft = 0;
            alphaTopRight = alphaBottomRight = alpha;
            break;
        case GRADATION_FROM_LEFT:
            left = screenLeft;
            top = screenTop;
            right = screenRight - position;
            bottom = screenBottom;
            alphaTopLeft = alphaBottomLeft = alpha;
            alphaTopRight = alphaBottomRight = 0;
            break;
        default:
            left = top = right = bottom = alphaTopLeft = alphaBottomLeft = alphaTopRight = alphaBottomRight = 0;
            break;
        }
        gradationPacketBegin();
        GRADATION_VERTEX(alphaTopLeft, left, top);
        GRADATION_VERTEX(alphaTopRight, right, top);
        GRADATION_VERTEX(alphaBottomLeft, left, bottom);
        GRADATION_VERTEX(alphaBottomRight, right, bottom);
        gradationPacketSend();
        break;
    }
    case GRADATION_CORNER_BOTTOM_LEFT:
    case GRADATION_CORNER_TOP_LEFT:
    case GRADATION_CORNER_BOTTOM_RIGHT:
    case GRADATION_CORNER_TOP_RIGHT: {
        int cornerX;
        int cornerY;
        int secondX;
        int secondY;
        int thirdX;
        int thirdY;
        int cornerAlpha;
        int farAlpha;
        int sideWidth;
        int sideHeight;

        sideWidth = (position - 0x100) << 1;
        sideHeight = (float)sideWidth * 0.875f;
        cornerAlpha = alpha;
        farAlpha = 0;
        switch (kind) {
        case GRADATION_CORNER_BOTTOM_LEFT:
            cornerX = screenLeft;
            cornerY = screenBottom;
            secondX = screenLeft;
            secondY = screenTop + sideHeight;
            thirdX = screenRight - sideWidth;
            thirdY = screenBottom;
            break;
        case GRADATION_CORNER_TOP_LEFT:
            cornerX = screenLeft;
            cornerY = screenTop;
            secondX = screenRight - sideWidth;
            secondY = screenTop;
            thirdX = screenLeft;
            thirdY = screenBottom - sideHeight;
            break;
        case GRADATION_CORNER_BOTTOM_RIGHT:
            cornerX = screenRight;
            cornerY = screenBottom;
            secondX = screenLeft + sideWidth;
            secondY = screenBottom;
            thirdX = screenRight;
            thirdY = screenTop + sideHeight;
            break;
        case GRADATION_CORNER_TOP_RIGHT:
            cornerX = screenRight;
            cornerY = screenTop;
            secondX = screenRight;
            secondY = screenBottom - sideHeight;
            thirdX = screenLeft + sideWidth;
            thirdY = screenTop;
            break;
        default: cornerX = cornerY = secondX = secondY = thirdX = thirdY = cornerAlpha = 0; break;
        }
        gradationPacketBegin();
        GRADATION_VERTEX(cornerAlpha, cornerX, cornerY);
        GRADATION_VERTEX(farAlpha, secondX, secondY);
        GRADATION_VERTEX(farAlpha, thirdX, thirdY);
        gradationPacketSend();
        break;
    }
    case GRADATION_ELLIPSE: {
        int ellipseX;
        int ellipseY;
        int side;
        int step;
        int sideStep;
        int edgeX;
        int edgeY;
        int screenWidth;
        int screenHeight;

        gradationPacketBegin();
        sideStep = GRADATION_SIDE_STEPS / 2;
        side = 0;
        for (step = 0; step < GRADATION_ELLIPSE_STEPS; step++) {
            screenWidth = screenRight - screenLeft;
            screenHeight = screenBottom - screenTop;
            angle = (float)step * 0.1570796f;
            sine = x3_xglSin(angle);
            cosine = x3_xglCos(angle);
            ellipseX = (int)((float)halfWidth * cosine) + position;
            ellipseY = (int)((float)halfHeight * -sine) + centerY;
            if (sideStep >= GRADATION_SIDE_STEPS) {
                sideStep = 0;
                side++;
            }
            /* The outer vertex walks the screen's edge: right side up, top, left side down, bottom, right side again.
             */
            switch (side) {
            case 0:
            case 4:
                edgeX = screenRight;
                edgeY = (float)screenBottom - (float)screenHeight * ((float)sideStep / 10.0f);
                break;
            case 1:
                edgeX = (float)screenRight - (float)screenWidth * ((float)sideStep / 10.0f);
                edgeY = screenTop;
                break;
            case 2:
                edgeX = screenLeft;
                edgeY = (float)screenTop + (float)screenHeight * ((float)sideStep / 10.0f);
                break;
            case 3:
                edgeX = (float)screenLeft + (float)screenWidth * ((float)sideStep / 10.0f);
                edgeY = screenBottom;
                break;
            default: edgeX = edgeY = 0; break;
            }
            sideStep++;
            GRADATION_VERTEX(0, ellipseX, ellipseY);
            GRADATION_VERTEX(alpha, edgeX, edgeY);
        }
        gradationPacketSend();
        break;
    }
    case GRADATION_RECTANGLE:
        boxLeft = position - halfWidth;
        boxTop = centerY - halfHeight;
        boxRight = position + halfWidth;
        boxBottom = centerY + halfHeight;
        gradationPacketBegin();
        GRADATION_VERTEX(alpha, screenLeft, screenTop);
        GRADATION_VERTEX(0, boxLeft, boxTop);
        GRADATION_VERTEX(alpha, screenRight, screenTop);
        GRADATION_VERTEX(0, boxRight, boxTop);
        GRADATION_VERTEX(alpha, screenRight, screenBottom);
        GRADATION_VERTEX(0, boxRight, boxBottom);
        GRADATION_VERTEX(alpha, screenLeft, screenBottom);
        GRADATION_VERTEX(0, boxLeft, boxBottom);
        GRADATION_VERTEX(alpha, screenLeft, screenTop);
        GRADATION_VERTEX(0, boxLeft, boxTop);
        gradationPacketSend();
        break;
    }
}

typedef struct FadeColor {
    u8 unmodeled_00[4];
    int red;   /* +0x04 */
    int green; /* +0x08 */
    int blue;  /* +0x0C */
    int alpha; /* +0x10 */
    int unmodeled_14[16];
} FadeColor;

/* Screen filter 36, PLANE in the game's filter name list.
 * Draws one full-screen sprite of colour (red, green, blue, alpha) for the fade. */
void x3_filterPlaneDraw(FadeColor *color, XglPacket *packet) {
    u8 red = (u8)color->red;
    u8 green = (u8)color->green;
    u8 blue = (u8)color->blue;
    u8 alpha = (u8)color->alpha;
    if (x3_xglFilterShouldSkip()) {
        return;
    }
    {
        X3PageDraw draw;

        (void)packet;
        filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, -1, 0);
        draw.test = DRAW_TEST_ALWAYS;
        draw.colorMask = ZR_WRITE_RGB;
        x3_pageDrawBlend(&draw, 0, 1, 2, 1, alpha);
        x3_pageDrawFill(&draw, 0x6FF8, 0x71F7, 0x8FF8, 0x8DF7, 0, (u32)red | ((u32)green << 8) | ((u32)blue << 16));
        x3_pageDone();
    }
}

typedef struct FadeClock {
    int frame; /* +0x00 */
    int unmodeled_04[3];
    union {
        unsigned int word; /* +0x10 */
        struct {
            unsigned int state : 4;
            unsigned int paused : 1;
            unsigned int unmodeled_bits : 27;
        } bits;
    } flags;
} FadeClock;

typedef struct FadeRecord {
    int unmodeled_00;
    unsigned int length; /* +0x04 */
    int red;             /* +0x08 */
    int green;           /* +0x0C */
    int blue;            /* +0x10 */
    int alpha;           /* +0x14 */
    int mode;            /* +0x18 */
    int unmodeled_1C[9];
    FadeClock clock; /* +0x40 */
} FadeRecord;

/* Screen filter 35, GLOBAL FADE (also 39 PREV FADE and 40 POST FADE) in the game's filter name list.
 * Advances a fade: modes 0 and 1 set the global fade colour. Modes 2 to 5 draw a full-screen sprite. */
void x3_filterFadeDraw(FadeRecord *fade, XglPacket *packet) {
    FadeClock *clock = &fade->clock;
    int frame = clock->frame;
    unsigned int length = fade->length;
    int paused = fade->clock.flags.bits.paused;
    int finished = frame == length;
    int mode = fade->mode;
    int red = (u8)fade->red;
    int green = (u8)fade->green;
    int blue = (u8)fade->blue;
    int alpha = (u8)fade->alpha;
    FadeColor sprite;
    unsigned int color;
    /* How far the fade is. A fade of zero frames divides by zero, which the console answers with its largest number:
     * the level then converts to the largest or the smallest integer, whose low byte is the full or the empty level. */
    float fraction = zgs_console_div((float)frame, (float)length);

    switch (mode) {
    case 0:
    case 1: {
        unsigned int alphaRed;
        unsigned int greenBlue;

        if (x3_StepDrawRun) {
            break;
        }
        if (mode == 1) {
            alpha = zgs_console_to_int(alpha * fraction);
        } else {
            alpha = zgs_console_to_int(alpha * (1.0f - fraction));
        }
        alphaRed = ((unsigned int)alpha << 24) | red;
        greenBlue = (green << 8) | (blue << 16);
        color = alphaRed | greenBlue;
        if (frame == 0) {
            x3_xglRenderGlobalFadeCut();
        }
        if (finished) {
            x3_xglRenderGlobalFadeValueSet(color);
            fade->clock.flags.word |= 2;
        } else {
            x3_xglRenderGlobalFadeValueSet(color);
            if (!paused) {
                clock->frame++;
            }
        }
        break;
    }
    case 2:
    case 3:
    case 4:
    case 5: {
        float drawFraction = fraction;

        if (zstep_active() && x3_StepShown < 1.0f && !paused && frame > 0 && length > 0 &&
            (!finished || mode == 2 || mode == 4 || !gFilterFadeStaying)) {
            drawFraction = zgs_console_div((float)frame - (1.0f - x3_StepShown), (float)length);
        }
        if (mode == 3 || mode == 5) {
            alpha = zgs_console_to_int(alpha * drawFraction);
        } else {
            alpha = zgs_console_to_int(alpha * (1.0f - drawFraction));
        }
        sprite.red = red;
        sprite.green = green;
        sprite.blue = blue;
        sprite.alpha = alpha;
        x3_filterPlaneDraw(&sprite, packet);
        if (!x3_StepDrawRun) {
            if (finished) {
                if (mode == 2 || mode == 4) {
                    fade->clock.flags.word |= 2;
                }
            } else {
                if (!paused) {
                    clock->frame++;
                }
            }
        }
        break;
    }
    }
}

typedef struct ScreenEffectArgs {
    u8 unmodeled_00[4];
    int pageOffset;  /* +0x04 */
    int blendSource; /* +0x08 */
    int wholeFrame;  /* +0x0C */
} ScreenEffectArgs;

typedef struct DrawOffset {
    s32 x;
    s32 y;
} DrawOffset;

#define DRAW_TEST_ZALWAYS 0x30000
#define DRAW_TEST_ZGEQUAL 0x50000

#define SCREEN_HEIGHT 448
#define HALF_WIDTH 256
#define HALF_HEIGHT 224
#define BLUR_COPIES 4
#define BLUR_STEP 3

/* Sets the blend fields and the source and destination rectangles of the draw record. */
static inline void drawEnvPush(s32 blendFix, s32 blendMode, s32 sourceX, s32 sourceY, s32 sourceW, s32 sourceH,
                               s32 destX, s32 destY, s32 destW, s32 destH) {
    DrawEnvRecord *record = x3_drawEnvGetRecord();

    record->blendFix = blendFix;
    record->blendMode = blendMode;
    record->sourceRect[0] = sourceX;
    record->sourceRect[1] = sourceY;
    record->sourceRect[2] = sourceW;
    record->sourceRect[3] = sourceH;
    record->destinationRect[0] = destX;
    record->destinationRect[1] = destY;
    record->destinationRect[2] = destW;
    record->destinationRect[3] = destH;
}

/* Pushes a half-size destination window and then sends the area drawEnvSendWorkFrameArea. */
static inline void drawEnvShrink(void) {
    drawEnvPush(128, 3, 0, 0, WAVE_CELL, SCREEN_HEIGHT, 0, 0, HALF_WIDTH, HALF_HEIGHT);
    x3_drawEnvSendWorkFrameArea();
}

/* Screen filter 37, DOF2 in the game's filter name list.
 * Blurs the large page: four offset copies blended on top, then one full-frame blend. */
void x3_filterDof2Draw(ScreenEffectArgs *effect) {
    s32 pageOffset = effect->pageOffset;
    s32 blurAlpha = effect->blendSource >> 2;
    s32 wholeFrame = effect->wholeFrame;
    s32 i;
    s32 offsetX;
    s32 offsetY;

    if (x3_xglFilterShouldSkip()) {
        return;
    }
    x3_xglPacketSendFixedHeader();
    x3_drawEnvSetLarge();
    if (wholeFrame) {
        x3_drawRectOnPageNoFba(x3_gRenderStateBlock.display_buffer_base, 0, 0, WAVE_CELL, SCREEN_HEIGHT);
        x3_drawRectOnPageDepth(x3_gRenderStateBlock.display_buffer_base, pageOffset, 0, 0, WAVE_CELL, SCREEN_HEIGHT);
    }
    drawEnvShrink();
    {
        DrawOffset offsets[BLUR_COPIES] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};

        for (i = 0; i < BLUR_COPIES; i++) {
            offsetX = offsets[i].x * BLUR_STEP;
            offsetY = offsets[i].y * BLUR_STEP;
            drawEnvPush(blurAlpha, 0, 0, 0, HALF_WIDTH, HALF_HEIGHT, offsetX, offsetY, offsetX + WAVE_CELL,
                        offsetY + SCREEN_HEIGHT);
            x3_drawEnvSendFrameWorkInsetArea();
            drawEnvShrink();
        }
    }
    x3_drawEnvSetCameraScissor();
    if (wholeFrame) {
        gDrawArea.test = DRAW_TEST_ZALWAYS;
    } else {
        gDrawArea.test = DRAW_TEST_ZGEQUAL;
        gDrawArea.flags.pageOffset = pageOffset;
    }
    drawEnvPush(128, 3, 0, 0, WAVE_CELL, SCREEN_HEIGHT, 0, 0, WAVE_CELL, SCREEN_HEIGHT);
    x3_drawEnvSendWorkDisplayArea();
    gDrawArea.test = DRAW_TEST_ZALWAYS;
}

#define DRAW_ENV_FLAG(bit) ((u64)1 << (bit))

typedef struct DissolveCell {
    s8 speed; /* 0: no bubble */
    s8 alpha;
} DissolveCell;

#define DISSOLVE_ROWS 36
#define DISSOLVE_COLUMNS 19
#define DISSOLVE_ROW_STEP 31
#define DISSOLVE_COLUMN_STEP 27

#define DISSOLVE_TOP (-304)
#define DISSOLVE_RADIUS 17.0f
#define DISSOLVE_CORNERS 7
#define DISSOLVE_CORNER_ANGLE 1.0471973f /* 60 degrees */
#define DISSOLVE_FADE_FRAMES 5

static DissolveCell gXglDissolveCells[DISSOLVE_ROWS * DISSOLVE_COLUMNS];

/* PORT: per-logic-frame snapshot of the filter slots, RNG state, global wave scroll, and CutIn dissolve state so
 * between-frame draw runs (x3_StepDrawRun) replay every active filter deterministically without mutating live slots,
 * releasing one-shot records, or re-running state-0 page captures. */
typedef struct FilterFrameSnapshot {
    int valid;
    uint64_t logic;
    SlotControlBlock directory[32];
    s32 activeIndices[32];
    s32 activeCount;
    u32 activeRanMask;
    unsigned long long activeRand[32];
    SlotControlBlock poolDir[8];
    s32 poolActiveIndices[8];
    s32 poolActiveCount;
    unsigned long long poolRand[8];
    SlotControlBlock fixedSlots[5];
    u8 fixedFadeStaying[5];
    unsigned long long fixedRand[5];
    SlotControlBlock fixedRecord;
    unsigned long long fixedRecordRand;
    unsigned long long randState;
    s32 waveScrollBeforeX;
    s32 waveScrollBeforeY;
    s32 waveScrollAfterX;
    s32 waveScrollAfterY;
    int cutInActive;
    int cutInPrevValid;
    s32 cutInEdgeBefore;
    s32 cutInEdgeAfter;
    s32 cutInShadeBefore;
    s32 cutInShadeAfter;
    DissolveCell dissolveBefore[DISSOLVE_ROWS * DISSOLVE_COLUMNS];
    DissolveCell dissolveAfter[DISSOLVE_ROWS * DISSOLVE_COLUMNS];
} FilterFrameSnapshot;

typedef struct FilterFixed4Snap {
    int valid;
    uint64_t logic;
    SlotControlBlock slot;
    unsigned long long randState;
    int fadeStaying;
} FilterFixed4Snap;

static FilterFrameSnapshot filterSnap;
static FilterFixed4Snap filterFixed4Snap;

typedef enum DissolvePhase { DISSOLVE_START = 1, DISSOLVE_CAPTURE, DISSOLVE_RUN, DISSOLVE_DONE } DissolvePhase;

typedef struct DissolveEffect {
    u8 unmodeled_00;
    u8 phase; /* +0x01: DissolvePhase */
    u8 unmodeled_02[0x3E];
    f32 row;         /* +0x40: the row the edge has reached */
    f32 previousRow; /* +0x44 */
    s32 fadeCounter; /* +0x48 */
    s32 isCapturing; /* +0x4C */
    union {
        u32 word;
        struct {
            u32 unmodeled0 : 1;
            u32 isFinished : 1;
            u32 unmodeled2 : 2;
            u32 isPaused : 1;
        } bits;
    } flags; /* +0x50 */
} DissolveEffect;

#define DISSOLVE_FLAG_FINISHED 2

/* Sets the draw record for a page copy: work and frame pages with widths and formats, blend fields and rectangles. */
static inline void drawEnvCopyPage(s32 workBase, s32 workWidth, s32 workFormat, s32 frameBase, s32 frameWidth,
                                   s32 frameFormat, s32 blendMode, s32 sourceLeft, s32 sourceTop, s32 sourceRight,
                                   s32 sourceBottom, s32 left, s32 top, s32 right, s32 bottom, s32 blendFix) {
    DrawEnvRecord *record = x3_drawEnvGetRecord();

    record->workBase = workBase;
    record->textureBlockWidth = workWidth;
    record->texturePsm = workFormat;
    record->frameBase = frameBase;
    record->frameBlockWidth = frameWidth;
    record->framePsm = frameFormat;
    record->blendMode = blendMode;
    record->blendFix = blendFix;
    record->sourceRect[0] = sourceLeft;
    record->sourceRect[1] = sourceTop;
    record->sourceRect[2] = sourceRight;
    record->sourceRect[3] = sourceBottom;
    record->destinationRect[0] = left;
    record->destinationRect[1] = top;
    record->destinationRect[2] = right;
    record->destinationRect[3] = bottom;
}

/* As drawEnvCopyPage, plus the colour (red, green, blue) and draw flag 48. */
static inline void drawEnvCopyPageTinted(s32 workBase, s32 workWidth, s32 workFormat, s32 frameBase, s32 frameWidth,
                                         s32 frameFormat, s32 blendMode, s32 sourceLeft, s32 sourceTop, s32 sourceRight,
                                         s32 sourceBottom, s32 left, s32 top, s32 right, s32 bottom, s32 red, s32 green,
                                         s32 blue, s32 blendFix) {
    DrawEnvRecord *record = x3_drawEnvGetRecord();

    record->workBase = workBase;
    record->textureBlockWidth = workWidth;
    record->texturePsm = workFormat;
    record->frameBase = frameBase;
    record->frameBlockWidth = frameWidth;
    record->framePsm = frameFormat;
    record->blendMode = blendMode;
    record->red = red;
    record->green = green;
    record->blue = blue;
    record->blendFix = blendFix;
    record->sourceRect[0] = sourceLeft;
    record->sourceRect[1] = sourceTop;
    record->sourceRect[2] = sourceRight;
    record->sourceRect[3] = sourceBottom;
    record->destinationRect[0] = left;
    record->destinationRect[1] = top;
    record->destinationRect[2] = right;
    record->destinationRect[3] = bottom;
    record->flags.all |= DRAW_ENV_FLAG(48);
}

/* Sets flag bit "bit" (DRAW_ENV_FLAG) of the draw record. */
static inline void drawEnvSetFlag(s32 bit) {
    x3_drawEnvGetRecord()->flags.all |= DRAW_ENV_FLAG(bit);
}

#define DISSOLVE_X(x) (((x) << 4) + 0x6FF8)
#define DISSOLVE_Y(y) (((y) << 4) + 0x71F7)
#define DISSOLVE_MAP_POINT                                                                                             \
    if (pointX < 0) {                                                                                                  \
        texU = (-pointX) << 4;                                                                                         \
    } else if (pointX > WAVE_CELL) {                                                                                   \
        texU = (WAVE_CELL - pointX % WAVE_CELL) << 4;                                                                  \
    } else {                                                                                                           \
        texU = pointX << 4;                                                                                            \
    }                                                                                                                  \
    vertexX = pointX << 4;                                                                                             \
    if (pointY < 0) {                                                                                                  \
        texV = (s32)((f32)((-pointY) << 4) * 0.5f);                                                                    \
        vertexY = pointY << 4;                                                                                         \
    } else if (pointY > SCREEN_HEIGHT) {                                                                               \
        texV = (s32)((f32)((SCREEN_HEIGHT - pointY % SCREEN_HEIGHT) << 4) * 0.5f);                                     \
        vertexY = pointY << 4;                                                                                         \
    } else {                                                                                                           \
        vertexY = pointY << 4;                                                                                         \
        texV = (s32)((f32)vertexY * 0.5f);                                                                             \
    }

/* PORT: draws CUT IN from the logic frame's snapshotted edge, shade and dissolve cells at the part `shown` of the
 * logic frame (used on both the logic frame and between-frame draw runs when zstep_active()). */
static void filterCutInEmitDraw(f32 shown) {
    s32 tintRed = 0x80;
    s32 tintGreen = 0xC8;
    s32 tintBlue = 0xC2;
    s32 edge;
    s32 shade;
    s32 cellX;
    s32 cellY;
    s32 cellAlpha;
    s32 j;
    s32 k;
    s32 i;
    s32 texU;
    s32 texV;
    s32 vertexX;
    s32 vertexY;
    s32 pointX;
    s32 pointY;
    f32 angle;
    X3PageDraw draw;
    X3DrawVertex fan[DISSOLVE_CORNERS + 1];

    x3_drawRectOnPageFba(x3_gRenderStateBlock.display_buffer_base, 0, 0, WAVE_CELL, SCREEN_HEIGHT);
    edge = shown < 1.0f ? x3_StepShownBetween(filterSnap.cutInEdgeBefore, filterSnap.cutInEdgeAfter, shown)
                        : filterSnap.cutInEdgeAfter;
    {
        s32 upperLeft = edge - 397;
        s32 upperRight = edge - 304;
        s32 lowerLeft = edge - 93;
        X3DrawVertex edgeStrip[4];

        filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, -1, 0);
        draw.test = DRAW_TEST_ALWAYS;
        draw.colorMask = ZR_WRITE_A;
        draw.maskWrite = ZR_MASK_FROM_ALPHA;
        filterVertex(&edgeStrip[0], DISSOLVE_X(upperLeft), DISSOLVE_Y(0), 0, 0, 0, 0);
        filterVertex(&edgeStrip[1], DISSOLVE_X(upperRight), DISSOLVE_Y(0), 0, 0x80808080u, 0, 0);
        filterVertex(&edgeStrip[2], DISSOLVE_X(lowerLeft), DISSOLVE_Y(513), 0, 0, 0, 0);
        filterVertex(&edgeStrip[3], DISSOLVE_X(edge), DISSOLVE_Y(513), 0, 0x80808080u, 0, 0);
        x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, edgeStrip, 4);
        if (lowerLeft > 0) {
            filterVertex(&edgeStrip[0], DISSOLVE_X(upperLeft), DISSOLVE_Y(0), 0, 0, 0, 0);
            filterVertex(&edgeStrip[1], DISSOLVE_X(0), DISSOLVE_Y(SCREEN_HEIGHT), 0, 0, 0, 0);
            filterVertex(&edgeStrip[2], DISSOLVE_X(lowerLeft), DISSOLVE_Y(513), 0, 0, 0, 0);
            x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, edgeStrip, 3);
        }
        if (upperLeft > 0) {
            filterVertex(&edgeStrip[0], DISSOLVE_X(0), DISSOLVE_Y(0), 0, 0, 0, 0);
            filterVertex(&edgeStrip[1], DISSOLVE_X(upperLeft), DISSOLVE_Y(0), 0, 0, 0, 0);
            filterVertex(&edgeStrip[2], DISSOLVE_X(0), DISSOLVE_Y(513), 0, 0, 0, 0);
            x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, edgeStrip, 3);
        }
    }
    shade = shown < 1.0f ? x3_StepShownBetween(filterSnap.cutInShadeBefore, filterSnap.cutInShadeAfter, shown)
                         : filterSnap.cutInShadeAfter;
    drawEnvCopyPageTinted(x3_gRenderStateBlock.aux_page, 8, 2, x3_gRenderStateBlock.display_buffer_base, 8, 0, 4, 0, 0,
                          WAVE_CELL, HALF_HEIGHT, 0, 0, WAVE_CELL, SCREEN_HEIGHT, shade, shade, shade, 0);
    drawEnvSetFlag(40);
    drawEnvSetFlag(41);
    x3_drawEnvSendRecordPacket();

    for (j = 0; j < DISSOLVE_ROWS; j++) {
        cellX = j * DISSOLVE_ROW_STEP + DISSOLVE_TOP;
        for (k = 0; k < DISSOLVE_COLUMNS; k++) {
            const s32 idx = j * DISSOLVE_COLUMNS + k;
            const DissolveCell before = filterSnap.dissolveBefore[idx];
            const DissolveCell after = filterSnap.dissolveAfter[idx];

            cellX += WAVE_COLUMNS;
            cellY = k * DISSOLVE_COLUMN_STEP;
            if (shown >= 1.0f) {
                cellAlpha = after.speed != 0 ? (s32)after.alpha : 0;
            } else if (after.speed != 0 && before.speed != 0) {
                cellAlpha = x3_StepShownBetween((int)before.alpha, (int)after.alpha, shown);
            } else if (after.speed != 0) {
                cellAlpha = (s32)after.alpha;
            } else if (before.speed != 0 && before.alpha > 0) {
                cellAlpha = x3_StepShownBetween((int)before.alpha, 0, shown);
            } else {
                cellAlpha = 0;
            }
            if (cellAlpha <= 0) {
                continue;
            }
            filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.aux_page, 0);
            draw.linear = 1;
            draw.test = DRAW_TEST_ALWAYS;
            draw.colorMask = ZR_WRITE_RGB;
            x3_pageDrawBlend(&draw, 0, 1, 2, 1, cellAlpha);
            pointX = cellX;
            pointY = cellY;
            DISSOLVE_MAP_POINT
            filterVertex(&fan[0], vertexX + 0x6FF8, vertexY + 0x71F7, 0xFFFFFF, DRAW_RGBA_NEUTRAL, texU, texV);
            for (i = 0; i < DISSOLVE_CORNERS; i++) {
                angle = (f32)i;
                angle *= DISSOLVE_CORNER_ANGLE;
                pointX = (s32)(x3_xglSin(angle) * DISSOLVE_RADIUS);
                pointY = (s32)(x3_xglCos(angle) * DISSOLVE_RADIUS);
                pointX += cellX;
                pointY += cellY;
                DISSOLVE_MAP_POINT
                filterVertex(&fan[i + 1], vertexX + 0x6FF8, vertexY + 0x71F7, 0xFFFFFF, DRAW_RGBA_NEUTRAL, texU, texV);
            }
            x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_FAN, fan, DISSOLVE_CORNERS + 1);

            filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, -1, 0);
            draw.test = DRAW_TEST_ALWAYS;
            draw.colorMask = ZR_WRITE_RGB;
            x3_pageDrawBlend(&draw, 0, 1, 2, 1, cellAlpha / 2);
            pointX = cellX;
            pointY = cellY;
            filterVertex(&fan[0], DISSOLVE_X(pointX), DISSOLVE_Y(pointY), 0xFFFFFF,
                         (u32)tintRed | ((u32)tintGreen << 8) | ((u32)tintBlue << 16) | 0x80000000u, 0, 0);
            for (i = 0; i < DISSOLVE_CORNERS; i++) {
                angle = (f32)i;
                angle *= DISSOLVE_CORNER_ANGLE;
                pointX = (s32)(x3_xglSin(angle) * DISSOLVE_RADIUS);
                pointY = (s32)(x3_xglCos(angle) * DISSOLVE_RADIUS);
                pointX += cellX;
                pointY += cellY;
                filterVertex(&fan[i + 1], DISSOLVE_X(pointX), DISSOLVE_Y(pointY), 0xFFFFFF,
                             (u32)tintRed | ((u32)tintGreen << 8) | ((u32)tintBlue << 16) | 0x80000000u, 0, 0);
            }
            x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_FAN, fan, DISSOLVE_CORNERS + 1);
        }
    }
    x3_pageDone();
}

/* Screen filter 41, CUT IN in the game's filter name list.
 * Advances the dissolve: captures the frame, sweeps the edge row down and draws the bubble cells. */
void x3_filterCutInDraw(DissolveEffect *effect) {
    s32 tintRed = 0x80;
    s32 tintGreen = 0xC8;
    s32 tintBlue = 0xC2;
    s32 isPaused;
    f32 *rowPos;
    f32 *previousRowPos;
    s32 *fadeFrames;
    s32 *capturing;
    s32 cellX;
    s32 j;
    s32 k;
    s32 cellAlpha;
    s32 cellY;
    s32 edge;
    s32 rowCount;
    s32 i;
    s32 shade;
    s32 texU;
    s32 texV;
    s32 vertexX;
    s32 vertexY;
    s32 pointX;
    s32 pointY;
    f32 angle;
    X3PageDraw draw;
    X3DrawVertex fan[DISSOLVE_CORNERS + 1];

    if (x3_StepDrawRun) {
        if (filterSnap.cutInActive) {
            filterCutInEmitDraw(x3_StepShown);
        }
        return;
    }

    rowPos = &effect->row;
    isPaused = effect->flags.bits.isPaused;
    previousRowPos = &effect->previousRow;
    fadeFrames = &effect->fadeCounter;
    capturing = &effect->isCapturing;

    if (zstep_active()) {
        const u8 prevPhase = effect->phase;
        s32 edgeTo;
        s32 shadeTo;

        switch (effect->phase) {
        case DISSOLVE_START:
            *rowPos = 0.0f;
            memset(gXglDissolveCells, 0, sizeof(gXglDissolveCells));
            *fadeFrames = DISSOLVE_FADE_FRAMES;
            *capturing = 1;
            effect->phase = DISSOLVE_CAPTURE;
            drawEnvCopyPage(x3_gRenderStateBlock.display_buffer_base, 8, 0, x3_gRenderStateBlock.aux_page, 8, 2, 3, 0,
                            0, WAVE_CELL, SCREEN_HEIGHT, 0, 0, WAVE_CELL, HALF_HEIGHT, 0x80);
            drawEnvSetFlag(32);
            drawEnvSetFlag(33);
            x3_drawEnvSendRecordPacket();
            filterSnap.cutInPrevValid = 0;
            break;
        case DISSOLVE_CAPTURE:
            if (!isPaused) {
                if (--*fadeFrames == 0) {
                    *capturing = 0;
                    effect->phase = DISSOLVE_RUN;
                }
            }
            break;
        case DISSOLVE_RUN: break;
        case DISSOLVE_DONE:
            effect->flags.word |= DISSOLVE_FLAG_FINISHED;
            filterSnap.cutInActive = 0;
            filterSnap.cutInPrevValid = 0;
            return;
        }
        if (x3_xglFilterShouldSkip()) {
            filterSnap.cutInActive = 0;
            return;
        }
        edgeTo = (*capturing ? (s32)*previousRowPos : (s32)*rowPos) * DISSOLVE_ROW_STEP + 16;
        shadeTo = 128 - (DISSOLVE_FADE_FRAMES - *fadeFrames) * 10;
        if (filterSnap.cutInPrevValid && prevPhase != DISSOLVE_START) {
            filterSnap.cutInEdgeBefore = filterSnap.cutInEdgeAfter;
            filterSnap.cutInShadeBefore = filterSnap.cutInShadeAfter;
            memcpy(filterSnap.dissolveBefore, filterSnap.dissolveAfter, sizeof(filterSnap.dissolveBefore));
        } else {
            filterSnap.cutInEdgeBefore = edgeTo;
            filterSnap.cutInShadeBefore = shadeTo;
            memset(filterSnap.dissolveBefore, 0, sizeof(filterSnap.dissolveBefore));
        }
        filterSnap.cutInEdgeAfter = edgeTo;
        filterSnap.cutInShadeAfter = shadeTo;
        filterSnap.cutInActive = 1;
        filterSnap.cutInPrevValid = 1;

        if (*capturing == 0 && !isPaused) {
            rowCount = (s32)*rowPos - (s32)*previousRowPos;
            for (j = 0; j < DISSOLVE_COLUMNS; j++) {
                s32 step;

                gXglDissolveCells[(s32)*rowPos * DISSOLVE_COLUMNS + j].alpha = 127;
                gXglDissolveCells[(s32)*rowPos * DISSOLVE_COLUMNS + j].speed = rand() % 56 + 32;
                for (step = 1; step < rowCount; step++) {
                    gXglDissolveCells[((s32)*previousRowPos + step) * DISSOLVE_COLUMNS + j].alpha = 95;
                    gXglDissolveCells[((s32)*previousRowPos + step) * DISSOLVE_COLUMNS + j].speed = rand() % 56 + 32;
                }
            }
        }
        for (j = 0; j < DISSOLVE_ROWS; j++) {
            for (k = 0; k < DISSOLVE_COLUMNS; k++) {
                const s32 idx = j * DISSOLVE_COLUMNS + k;

                cellAlpha = gXglDissolveCells[idx].alpha;
                if (gXglDissolveCells[idx].speed != 0) {
                    if (*capturing != 0 || isPaused) {
                        cellAlpha += gXglDissolveCells[idx].speed;
                    }
                    if (cellAlpha <= 0) {
                        gXglDissolveCells[idx].alpha -= gXglDissolveCells[idx].speed;
                        gXglDissolveCells[idx].speed = 0;
                        filterSnap.dissolveAfter[idx].speed = 0;
                        filterSnap.dissolveAfter[idx].alpha = 0;
                    } else {
                        filterSnap.dissolveAfter[idx].speed = gXglDissolveCells[idx].speed;
                        filterSnap.dissolveAfter[idx].alpha = (s8)(cellAlpha > 127 ? 127 : cellAlpha);
                        if (*capturing == 0 && !isPaused) {
                            gXglDissolveCells[idx].alpha -= gXglDissolveCells[idx].speed;
                        }
                    }
                } else {
                    filterSnap.dissolveAfter[idx].speed = 0;
                    filterSnap.dissolveAfter[idx].alpha = 0;
                }
            }
        }
        filterCutInEmitDraw(x3_StepShown);
        if (*capturing == 0 && !isPaused) {
            *previousRowPos = *rowPos;
            *rowPos += 4.0f;
        }
        if (*rowPos >= 36.0f) {
            effect->phase = DISSOLVE_DONE;
        }
        return;
    }

    switch (effect->phase) {
    case DISSOLVE_START:
        *rowPos = 0.0f;
        memset(gXglDissolveCells, 0, sizeof(gXglDissolveCells));
        *fadeFrames = DISSOLVE_FADE_FRAMES;
        *capturing = 1;
        effect->phase = DISSOLVE_CAPTURE;
        drawEnvCopyPage(x3_gRenderStateBlock.display_buffer_base, 8, 0, x3_gRenderStateBlock.aux_page, 8, 2, 3, 0, 0,
                        WAVE_CELL, SCREEN_HEIGHT, 0, 0, WAVE_CELL, HALF_HEIGHT, 0x80);
        drawEnvSetFlag(32);
        drawEnvSetFlag(33);
        x3_drawEnvSendRecordPacket();
        break;
    case DISSOLVE_CAPTURE:
        if (!isPaused) {
            if (--*fadeFrames == 0) {
                *capturing = 0;
                effect->phase = DISSOLVE_RUN;
            }
        }
        break;
    case DISSOLVE_RUN: break;
    case DISSOLVE_DONE: effect->flags.word |= DISSOLVE_FLAG_FINISHED; return;
    }
    if (x3_xglFilterShouldSkip()) {
        return;
    }
    x3_drawRectOnPageFba(x3_gRenderStateBlock.display_buffer_base, 0, 0, WAVE_CELL, SCREEN_HEIGHT);
    if (*capturing) {
        edge = (s32)*previousRowPos * DISSOLVE_ROW_STEP + 16;
    } else {
        edge = (s32)*rowPos * DISSOLVE_ROW_STEP + 16;
    }
    {
        s32 upperLeft = edge - 397;
        s32 upperRight = edge - 304;
        s32 lowerLeft = edge - 93;

        X3DrawVertex edgeStrip[4];

        /* The alpha of the display: 0 left of the slanted edge band and rising to 0x80 across it. The colours are
         * kept, and the mask follows the alpha written. */
        filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, -1, 0);
        draw.test = DRAW_TEST_ALWAYS;
        draw.colorMask = ZR_WRITE_A;
        draw.maskWrite = ZR_MASK_FROM_ALPHA;
        filterVertex(&edgeStrip[0], DISSOLVE_X(upperLeft), DISSOLVE_Y(0), 0, 0, 0, 0);
        filterVertex(&edgeStrip[1], DISSOLVE_X(upperRight), DISSOLVE_Y(0), 0, 0x80808080u, 0, 0);
        filterVertex(&edgeStrip[2], DISSOLVE_X(lowerLeft), DISSOLVE_Y(513), 0, 0, 0, 0);
        filterVertex(&edgeStrip[3], DISSOLVE_X(edge), DISSOLVE_Y(513), 0, 0x80808080u, 0, 0);
        x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, edgeStrip, 4);
        if (lowerLeft > 0) {
            filterVertex(&edgeStrip[0], DISSOLVE_X(upperLeft), DISSOLVE_Y(0), 0, 0, 0, 0);
            filterVertex(&edgeStrip[1], DISSOLVE_X(0), DISSOLVE_Y(SCREEN_HEIGHT), 0, 0, 0, 0);
            filterVertex(&edgeStrip[2], DISSOLVE_X(lowerLeft), DISSOLVE_Y(513), 0, 0, 0, 0);
            x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, edgeStrip, 3);
        }
        if (upperLeft > 0) {
            filterVertex(&edgeStrip[0], DISSOLVE_X(0), DISSOLVE_Y(0), 0, 0, 0, 0);
            filterVertex(&edgeStrip[1], DISSOLVE_X(upperLeft), DISSOLVE_Y(0), 0, 0, 0, 0);
            filterVertex(&edgeStrip[2], DISSOLVE_X(0), DISSOLVE_Y(513), 0, 0, 0, 0);
            x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_STRIP, edgeStrip, 3);
        }
    }
    shade = 128 - (DISSOLVE_FADE_FRAMES - *fadeFrames) * 10;
    drawEnvCopyPageTinted(x3_gRenderStateBlock.aux_page, 8, 2, x3_gRenderStateBlock.display_buffer_base, 8, 0, 4, 0, 0,
                          WAVE_CELL, HALF_HEIGHT, 0, 0, WAVE_CELL, SCREEN_HEIGHT, shade, shade, shade, 0);
    drawEnvSetFlag(40);
    drawEnvSetFlag(41);
    x3_drawEnvSendRecordPacket();

    if (*capturing == 0 && !isPaused) {
        rowCount = (s32)*rowPos - (s32)*previousRowPos;
        for (j = 0; j < DISSOLVE_COLUMNS; j++) {
            s32 step;

            gXglDissolveCells[(s32)*rowPos * DISSOLVE_COLUMNS + j].alpha = 127;
            gXglDissolveCells[(s32)*rowPos * DISSOLVE_COLUMNS + j].speed = rand() % 56 + 32;
            for (step = 1; step < rowCount; step++) {
                gXglDissolveCells[((s32)*previousRowPos + step) * DISSOLVE_COLUMNS + j].alpha = 95;
                gXglDissolveCells[((s32)*previousRowPos + step) * DISSOLVE_COLUMNS + j].speed = rand() % 56 + 32;
            }
        }
    }
    for (j = 0; j < DISSOLVE_ROWS; j++) {
        cellX = j * DISSOLVE_ROW_STEP + DISSOLVE_TOP;
        for (k = 0; k < DISSOLVE_COLUMNS; k++) {
            cellX += WAVE_COLUMNS;
            cellY = k * DISSOLVE_COLUMN_STEP;
            cellAlpha = gXglDissolveCells[j * DISSOLVE_COLUMNS + k].alpha;
            if (gXglDissolveCells[j * DISSOLVE_COLUMNS + k].speed != 0) {
                if (*capturing != 0 || isPaused) {
                    cellAlpha += gXglDissolveCells[j * DISSOLVE_COLUMNS + k].speed;
                }
                if (cellAlpha <= 0) {
                    gXglDissolveCells[j * DISSOLVE_COLUMNS + k].alpha -=
                        gXglDissolveCells[j * DISSOLVE_COLUMNS + k].speed;
                    gXglDissolveCells[j * DISSOLVE_COLUMNS + k].speed = 0;
                } else {
                    /* The bubble: the captured half-height frame read back on a hexagon, blended by cellAlpha, colours
                     * only, as the copy before it left the state. */
                    filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.aux_page, 0);
                    draw.linear = 1;
                    draw.test = DRAW_TEST_ALWAYS;
                    draw.colorMask = ZR_WRITE_RGB;
                    x3_pageDrawBlend(&draw, 0, 1, 2, 1, cellAlpha);
                    pointX = cellX;
                    pointY = cellY;
                    DISSOLVE_MAP_POINT
                    filterVertex(&fan[0], vertexX + 0x6FF8, vertexY + 0x71F7, 0xFFFFFF, DRAW_RGBA_NEUTRAL, texU, texV);
                    for (i = 0; i < DISSOLVE_CORNERS; i++) {
                        angle = (f32)i;
                        angle *= DISSOLVE_CORNER_ANGLE;
                        pointX = (s32)(x3_xglSin(angle) * DISSOLVE_RADIUS);
                        pointY = (s32)(x3_xglCos(angle) * DISSOLVE_RADIUS);
                        pointX += cellX;
                        pointY += cellY;
                        DISSOLVE_MAP_POINT
                        filterVertex(&fan[i + 1], vertexX + 0x6FF8, vertexY + 0x71F7, 0xFFFFFF, DRAW_RGBA_NEUTRAL, texU,
                                     texV);
                    }
                    x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_FAN, fan, DISSOLVE_CORNERS + 1);

                    /* The tint over it at half the alpha. */
                    filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, -1, 0);
                    draw.test = DRAW_TEST_ALWAYS;
                    draw.colorMask = ZR_WRITE_RGB;
                    x3_pageDrawBlend(&draw, 0, 1, 2, 1, cellAlpha / 2);
                    pointX = cellX;
                    pointY = cellY;
                    filterVertex(&fan[0], DISSOLVE_X(pointX), DISSOLVE_Y(pointY), 0xFFFFFF,
                                 (u32)tintRed | ((u32)tintGreen << 8) | ((u32)tintBlue << 16) | 0x80000000u, 0, 0);
                    for (i = 0; i < DISSOLVE_CORNERS; i++) {
                        angle = (f32)i;
                        angle *= DISSOLVE_CORNER_ANGLE;
                        pointX = (s32)(x3_xglSin(angle) * DISSOLVE_RADIUS);
                        pointY = (s32)(x3_xglCos(angle) * DISSOLVE_RADIUS);
                        pointX += cellX;
                        pointY += cellY;
                        filterVertex(&fan[i + 1], DISSOLVE_X(pointX), DISSOLVE_Y(pointY), 0xFFFFFF,
                                     (u32)tintRed | ((u32)tintGreen << 8) | ((u32)tintBlue << 16) | 0x80000000u, 0, 0);
                    }
                    x3_pageDrawPrimitives(&draw, X3_DRAW_TRIANGLE_FAN, fan, DISSOLVE_CORNERS + 1);
                    if (*capturing == 0 && !isPaused) {
                        gXglDissolveCells[j * DISSOLVE_COLUMNS + k].alpha -=
                            gXglDissolveCells[j * DISSOLVE_COLUMNS + k].speed;
                    }
                }
            }
        }
    }
    x3_pageDone();
    if (*capturing == 0 && !isPaused) {
        *previousRowPos = *rowPos;
        *rowPos += 4.0f;
    }
    if (*rowPos >= 36.0f) {
        effect->phase = DISSOLVE_DONE;
    }
}

/* Screen filter 42, TEST in the game's filter name list. */
void x3_filterTestDraw(void) {}

/* Screen filter 43, TEST2 in the game's filter name list. */
void x3_filterTest2Draw(void) {}

extern PadRecord x3_PadData[];

void x3_slotPauseCrossFade(s32 enableFlag);
void x3_filterCrossFadeStart(const s32 *sendParams);

/* The test filters copy their send words into a work area that nothing reads (the original's fast work memory). The
 * empty do/while kept the order of the copies. */
static u32 gFilterTestWords[14];
#define TEST_WORDS_ORDER_BARRIER()                                                                                     \
    do {                                                                                                               \
    } while (0)

/* Screen filter 44, TEST3 in the game's filter name list.
 * Copies the 14 words of sendParams to a work area, then sends the stored command 0x0A pairs by pad button:
   held 0x10 calls slotPauseCrossFade (pause the cross fade); pressed 4 starts a CROSS FADE with (30, 2), pressed 1 with
 (30, 3). */
void x3_filterTest3Draw(u32 *sendParams) {
    u32 packetWord1;
    u32 packetWord2;
    u32 packetWord3;
    u32 packetWord4;
    u32 packetWord5;
    u32 packetWord6;
    u32 packetWord7;
    u32 packetWord8;
    u32 packetWord9;
    u32 packetWord10;
    u32 packetWord11;
    u32 packetWord12;
    u32 packetWord13;
    u32 packetWord14;
    u16 held;
    u16 pressed;
    packetWord1 = sendParams[1];
    packetWord2 = sendParams[2];
    packetWord3 = sendParams[3];
    packetWord4 = sendParams[4];
    packetWord5 = sendParams[5];
    packetWord6 = sendParams[6];
    packetWord7 = sendParams[7];
    packetWord8 = sendParams[8];
    packetWord9 = sendParams[9];
    packetWord10 = sendParams[10];
    packetWord11 = sendParams[11];
    packetWord12 = sendParams[12];
    packetWord13 = sendParams[13];
    packetWord14 = sendParams[14];
    TEST_WORDS_ORDER_BARRIER();
    gFilterTestWords[0] = packetWord1;
    gFilterTestWords[1] = packetWord2;
    gFilterTestWords[2] = packetWord3;
    gFilterTestWords[3] = packetWord4;
    gFilterTestWords[4] = packetWord5;
    gFilterTestWords[5] = packetWord6;
    gFilterTestWords[6] = packetWord7;
    gFilterTestWords[7] = packetWord8;
    gFilterTestWords[8] = packetWord9;
    gFilterTestWords[9] = packetWord10;
    gFilterTestWords[10] = packetWord11;
    gFilterTestWords[11] = packetWord12;
    gFilterTestWords[12] = packetWord13;
    gFilterTestWords[13] = packetWord14;

    held = x3_PadData[0].held;
    x3_slotPauseCrossFade(held & 0x10);
    pressed = x3_PadData[0].pressed;
    if (pressed & 4) {
        s32 firstCommand[2] = {30, 2};

        x3_filterCrossFadeStart(firstCommand);
    }
    pressed = x3_PadData[0].pressed;
    if (pressed & 1) {
        s32 secondCommand[2] = {30, 3};

        x3_filterCrossFadeStart(secondCommand);
    }
}

void x3_filterCutInStart(void);
s32 x3_filterCutInIdle(void);

/* Screen filter 45, TEST4 in the game's filter name list.
 * Copies the 9 words of sendParams to a work area. Pressed 0x80 starts CUT IN (filterCutInStart) and held 0x10 tests
   whether CUT IN is outside its capture state (filterCutInIdle). */
void x3_filterTest4Draw(u32 *sendParams) {
    u32 packetWord1;
    u32 packetWord2;
    u32 packetWord3;
    u32 packetWord4;
    u32 packetWord5;
    u32 packetWord6;
    u32 packetWord7;
    u32 packetWord8;
    u32 packetWord9;
    packetWord1 = sendParams[1];
    packetWord2 = sendParams[2];
    packetWord3 = sendParams[3];
    packetWord4 = sendParams[4];
    packetWord5 = sendParams[5];
    packetWord6 = sendParams[6];
    packetWord7 = sendParams[7];
    packetWord8 = sendParams[8];
    packetWord9 = sendParams[9];
    TEST_WORDS_ORDER_BARRIER();
    gFilterTestWords[0] = packetWord1;
    gFilterTestWords[1] = packetWord2;
    gFilterTestWords[2] = packetWord3;
    gFilterTestWords[3] = packetWord4;
    gFilterTestWords[4] = packetWord5;
    gFilterTestWords[5] = packetWord6;
    gFilterTestWords[6] = packetWord7;
    gFilterTestWords[7] = packetWord8;
    gFilterTestWords[8] = packetWord9;

    if (x3_PadData[0].pressed & 0x80) {
        x3_filterCutInStart();
    }

    if (x3_PadData[0].held & 0x10) {
        x3_filterCutInIdle();
    }
}

/* Screen filter 46, TEST5 in the game's filter name list.
 * Sets the draw environment to a 256x224 window at the origin with a 256x224 clip and a 512x448 draw size, then
   calls drawEnvSendHalfDisplayArea. */
void x3_filterTest5Draw(void) {
    DrawEnvRecord *drawArea;

    drawArea = x3_drawEnvGetRecord();
    drawArea->sourceRect[1] = drawArea->sourceRect[0] = 0;
    drawArea->sourceRect[2] = 0x100;
    drawArea->sourceRect[3] = 0xE0;
    drawArea->blendFix = 0x80;
    drawArea->blendMode = 3;
    drawArea->destinationRect[0] = 0x100;
    drawArea->destinationRect[1] = 0xE0;
    drawArea->destinationRect[2] = 0x200;
    drawArea->destinationRect[3] = 0x1C0;
    x3_drawEnvSendHalfDisplayArea();
}

/* Screen filter 47, TEST6 in the game's filter name list.
 * Copies the display into the spare page at half size and its corner back into the middle of the display. */
void x3_filterTest6Draw(void) {
    X3PageDraw draw;

    /* The display into the spare page at half size, then the spare page's 256 x 224 corner back into the middle of
     * the display, colours only. The original took the spare page as 256 texels wide and its texture as 256 x 256. */
    filterDrawValues(&draw, RENDER_PAGES.aux_page, RENDER_PAGES.display_buffer_base, 0);
    draw.test = DRAW_TEST_ALWAYS;
    draw.colorMask = ZR_WRITE_RGB;
    draw.linear = 1;
    x3_pageDrawSprite(&draw, 0x6FF8, 0x71F7, 0x7FF8, 0x81F7, 0, 0, 0x2000, 0x1C00, 0, 0x00808080u);
    filterDrawValues(&draw, RENDER_PAGES.display_buffer_base, RENDER_PAGES.aux_page, 0);
    draw.test = DRAW_TEST_ALWAYS;
    draw.colorMask = ZR_WRITE_RGB;
    draw.linear = 1;
    x3_pageDrawSprite(&draw, 0x7FF8, 0x7FF7, 0x8FF8, 0x8DF7, 0x1000, 0x1000, 0x2000, 0x2000, 0, 0x00808080u);
    x3_pageDone();
}

/* Screen filter 48, TEST7 in the game's filter name list.
 * Empty step: no body in the original. */
void x3_filterTest7Draw(void) {}

void x3_slotSetFixedValue(XglPacket *packet);
void x3_slotSendFrame(XglPacket *packet);

static SlotControlBlock gFixedRecordSlot[1];
static SlotControlBlock gSlotDirectory[32];
static SlotControlBlock *gSlotActiveList[32];
static SlotControlBlock *gSlotPoolActiveList[8];
static SlotControlBlock gSlotPoolDirectory[8];

typedef struct SlotSendBlock {
    s32 words[15];
} SlotSendBlock;

/* The 0x54-byte slot block viewed as a send record: sendBlock at +0x04 is kept apart from SlotControlBlock.issuedCount
   because the field types decide the emitted order. */
typedef struct SlotSendRecord {
    u8 filterNumber; /* +0x00: filter number, the index into gSlotHandlers and gSlotReleaseHooks */
    u8 unk01;
    u8 allocIndex;           /* +0x02 */
    u8 slotId;               /* +0x03: 0 when the record is free */
    SlotSendBlock sendBlock; /* +0x04: 60-byte send block */
    s32 doneCount;
    u8 unmodeled_44[0x50 - 0x44];
    u32 controlFlags; /* +0x50 */
} SlotSendRecord;

#define FILTER_SHOW_SLOTS (32 + 8 + 1)
#define FILTER_SHOW_POOL_BASE 32
#define FILTER_SHOW_FIXED_RECORD 40

typedef struct FilterShowEntry {
    u8 filterNumber;
    u8 paired;
    u8 active;
    u8 compositeBit;
    s32 start[15];
    s32 end[15];
} FilterShowEntry;

static FilterShowEntry filterShow[FILTER_SHOW_SLOTS];
static uint64_t filterShowLogic = ~(uint64_t)0;

/* Continuous integer parameter words in sendBlock.words[0..14] for stateless filters (excluding discrete enums/modes).
 */
static u32 filterShowMask(u8 filterNumber) {
    switch (filterNumber) {
    case 4: return 0x00FDu;  /* BLUR: alpha, insetL/R/T/B, offsetX/Y */
    case 5: return 0x03DFu;  /* MOSAIC: depth, centerX/Y, width, height, r/g/b/a */
    case 6: return 0x00FFu;  /* NEGAPOSI: depth, centerX/Y, width, height, r/g/b */
    case 9: return 0x000Fu;  /* MONOTONE: hue, saturation, value, blendFix */
    case 14: return 0x0027u; /* DIR BLUR: depth, offsetX/Y, alpha */
    case 21: return 0x0005u; /* DOF: focusDepth, alpha */
    case 24: return 0x0079u; /* SPECULER: pageRow, r/g/b, argA */
    case 26: return 0x007Fu; /* REFRACT: depth, offsetX/Y, ratioX/Y, phase, alphaFix */
    case 29: return 0x003Fu; /* CORRECT: brightness, contrast, r/g/b/a */
    case 30: return 0x0001u; /* SOFTFOCUS: alpha */
    case 32: return 0x01EFu; /* GRADATION: r/g/b/a, position, centerY, width, height */
    case 33: return 0x0005u; /* SCR BLUR: depth, alpha */
    case 34: return 0x000Fu; /* COLOR: r/g/b, fix */
    case 36: return 0x000Fu; /* PLANE: r/g/b/a */
    case 37: return 0x0003u; /* DOF2: pageOffset, blendSource */
    default: return 0u;
    }
}

static void filterShowUpdateSlot(s32 showIndex, const SlotControlBlock *slot, int running, int consecutive) {
    FilterShowEntry *entry = &filterShow[showIndex];
    const u32 mask = running ? filterShowMask(slot->filterNumber) : 0u;

    if (!running || mask == 0u) {
        entry->active = 0;
        entry->paired = 0;
        entry->filterNumber = 0;
        return;
    }
    {
        const SlotSendRecord *rec = (const SlotSendRecord *)slot;
        const u8 compositeBit = (u8)((slot->controlFlags >> 2) & 1u);
        int sameMode = 1;
        s32 w;

        if (consecutive && entry->active && entry->filterNumber == slot->filterNumber &&
            entry->compositeBit == compositeBit) {
            for (w = 0; w < 15; w++) {
                if (!(mask & (1u << w)) && entry->end[w] != rec->sendBlock.words[w]) {
                    sameMode = 0;
                    break;
                }
            }
            if (sameMode && slot->filterNumber == 29 &&
                (entry->end[5] == 0) != (rec->sendBlock.words[5] == 0)) {
                sameMode = 0;
            }
        } else {
            sameMode = 0;
        }
        entry->paired = (u8)sameMode;
        memcpy(entry->start, entry->end, sizeof(entry->start));
        memcpy(entry->end, rec->sendBlock.words, sizeof(entry->end));
        entry->filterNumber = slot->filterNumber;
        entry->compositeBit = compositeBit;
        entry->active = 1;
    }
}

static void filterShowKeep(uint64_t logic, u32 dirRunningMask, u32 poolRunningMask) {
    const int consecutive = filterShowLogic != ~(uint64_t)0 && filterShowLogic + 1 == logic;
    s32 i;

    for (i = 0; i < 32; i++) {
        filterShowUpdateSlot(i, &gSlotDirectory[i], (dirRunningMask & (1u << i)) != 0, consecutive);
    }
    for (i = 0; i < 8; i++) {
        filterShowUpdateSlot(FILTER_SHOW_POOL_BASE + i, &gSlotPoolDirectory[i], (poolRunningMask & (1u << i)) != 0,
                             consecutive);
    }
    filterShowUpdateSlot(FILTER_SHOW_FIXED_RECORD, &gFixedRecordSlot[0], gFixedRecordSlot[0].filterNumber != 0,
                         consecutive);
    filterShowLogic = logic;
}

/* Post-step snapshot fixup so draw runs never re-run state-0 captures (CrossFade/Wipe/CutIn) and see newly allocated
 * effect slot ids (Shimmer/MistEmitter). */
static void filterSnapFixupSlot(SlotControlBlock *snap, const SlotControlBlock *live) {
    switch (snap->filterNumber) {
    case 10: {
        CrossFadeParams *cf = (CrossFadeParams *)snap;

        if (cf->nextPass != 0) {
            cf->state = 1;
            cf->elapsed = 0;
            cf->nextPass = 0;
        } else if (cf->state == 0) {
            cf->state = 1;
        }
        break;
    }
    case 31: {
        WipeParams *wp = (WipeParams *)snap;

        if (wp->restartRequested != 0) {
            wp->state = 1;
            wp->step = 0;
            wp->restartRequested = 0;
        } else if (wp->state == 0) {
            wp->state = 1;
        }
        break;
    }
    case 41: {
        DissolveEffect *de = (DissolveEffect *)snap;

        if (de->phase == DISSOLVE_START) {
            de->phase = DISSOLVE_CAPTURE;
            de->row = 0.0f;
            de->previousRow = 0.0f;
            de->fadeCounter = DISSOLVE_FADE_FRAMES;
            de->isCapturing = 1;
        }
        break;
    }
    case 25:
    case 27:
        snap->doneCount = live->doneCount;
        snap->unk01 = live->unk01;
        break;
    default: break;
    }
}

/* Clears the slot tables and the draw-area record, then installs the two callbacks of gRenderStateBlock. */
void x3_slotSystemInit(void) {
    x3_gXglPacketBudgetMargin = 0;
    memset(gSlotDirectory, 0, SLOT_SIZE * 32);
    memset(gSlotActiveList, 0, sizeof(SlotControlBlock *) * 32);
    memset(gSlotPoolDirectory, 0, SLOT_SIZE * 8);
    memset(gSlotPoolActiveList, 0, sizeof(SlotControlBlock *) * 8);
    memset(gFixedSlots, 0, SLOT_SIZE * 5);
    memset(gFixedRecordSlot, 0, SLOT_SIZE);
    memset(&filterSnap, 0, sizeof(filterSnap));
    memset(&filterFixed4Snap, 0, sizeof(filterFixed4Snap));
    memset(filterShow, 0, sizeof(filterShow));
    filterShowLogic = ~(uint64_t)0;
    memset(&gDrawArea, 0, sizeof(gDrawArea));
    gDrawArea.test = 0x30000;
    gDrawArea.clamp = 0;
    gDrawArea.zbuf = ((unsigned long long)0x9880 << 17) | x3_gRenderStateBlock.zbuf_base;
    x3_gRenderStateBlock.finalPacketCallbacks[7] = x3_slotSendFrame;
    x3_gRenderStateBlock.finalPacketCallbacks[18] = x3_slotSetFixedValue;
}

/* A filter of the slot records: its record and the frame packet. The table casts the filters, whose records are of
 * their own types. */
typedef void (*SlotHandler)(SlotControlBlock *slotControl, XglPacket *packet);

extern SlotHandler x3_gSlotHandlers[];

void x3_slotInvokeHandler(SlotControlBlock *slotControl, XglPacket *packet);

/* Runs the handler of one slot record (filterNumber 1..48 in gSlotHandlers) and updates its control flags. */
void x3_slotInvokeHandler(SlotControlBlock *slotControl, XglPacket *packet) {
    u32 controlFlags;

    if (slotControl == 0) {
        return;
    }
    if (slotControl->filterNumber == 0) {
        return;
    }
    if (slotControl->filterNumber >= 49) {
        return;
    }
    if (x3_gSlotHandlers[slotControl->filterNumber] == 0) {
        return;
    }
    x3_drawEnvSetCameraScissor();
    switch (slotControl->filterNumber) {
    case 13:
    case 17:
    case 18:
        x3_pageRoundSet(1);
        break;
    case 4:
    case 14:
        x3_pageAnchorSet(ZR_ANCHOR_COVER);
        break;
    default:
        break;
    }
    x3_gSlotHandlers[slotControl->filterNumber](slotControl, packet);
    x3_pageRoundSet(0);
    x3_pageAnchorSet(ZR_ANCHOR_FILL);
    if (slotControl->unk01 == 0) {
        slotControl->unk01++;
    }
    controlFlags = slotControl->controlFlags & ~1;
    slotControl->controlFlags = controlFlags;
    if ((STUDIO_BLOCK_HEAD.studioFlags & 1) != 0 && STUDIO_BLOCK_HEAD.unmodeled_18 != 0 &&
        slotControl->filterNumber != 27) {
        slotControl->controlFlags = controlFlags | 1;
    }
    slotControl->controlFlags &= ~8;
}

/* The command words the fade starts build before they send them (14 words, as the original's block in its fast work
 * memory). Word 5 is the sendMode of the send. */
static s32 gSlotCommandWords[14];

/* Release hook called for a record before the record is cleared. gSlotReleaseHooks[filterNumber]. */
/* A release hook gets the slot record. The original declared it without arguments and the record was still in the
 * first argument register at the call. */
typedef void (*SlotHook)(SlotControlBlock *slotControl);

extern SlotHook x3_gSlotReleaseHooks[];
void x3_slotSendCommand(s32 command, const void *sendParams);
void x3_slotCallReleaseHookAndClear(SlotControlBlock *slotControl);
void x3_slotRelease(s32 slotIndex);

/* Calls the release hook of a slot control block (gSlotReleaseHooks[filterNumber]) when set, then clears the block. */
void x3_slotCallReleaseHookAndClear(SlotControlBlock *slotControl) {
    SlotHook releaseHook;

    if (slotControl != 0) {
        releaseHook = x3_gSlotReleaseHooks[slotControl->filterNumber];
        if (releaseHook != 0) {
            releaseHook(slotControl);
        }
        memset(slotControl, 0, SLOT_SIZE);
    }
}

static void filterInvokeShown(SlotControlBlock *slot, s32 showIndex, XglPacket *packet) {
    if (showIndex >= 0 && zstep_active() && x3_StepShown < 1.0f && filterShow[showIndex].paired) {
        const u32 mask = filterShowMask(slot->filterNumber);

        if (mask != 0u) {
            SlotControlBlock temp = *slot;
            SlotSendRecord *rec = (SlotSendRecord *)&temp;
            s32 w;

            for (w = 0; w < 15; w++) {
                if (mask & (1u << w)) {
                    rec->sendBlock.words[w] =
                        x3_StepShownBetween(filterShow[showIndex].start[w], filterShow[showIndex].end[w], x3_StepShown);
                }
            }
            x3_slotInvokeHandler(&temp, packet);
            if (!x3_StepDrawRun) {
                slot->unk01 = temp.unk01;
                slot->controlFlags = temp.controlFlags;
            }
            return;
        }
    }
    x3_slotInvokeHandler(slot, packet);
}

/* Runs fixed slot 4 with the frame packet (slotInvokeHandler) and releases that slot when its flag bit 1 is set. */
void x3_slotSetFixedValue(XglPacket *packet) {
    u32 controlFlags;

    if (!zstep_active()) {
        x3_slotInvokeHandler(&gFixedSlots[4], packet);
        controlFlags = gFixedSlots[4].controlFlags;
        if ((controlFlags >> 1) & 1) {
            x3_slotRelease(4);
        }
        return;
    }
    if (x3_StepDrawRun) {
        if (!filterFixed4Snap.valid || filterFixed4Snap.logic != x3_xglStepPictureLogicFrame()) {
            return;
        }
        {
            SlotControlBlock copy = filterFixed4Snap.slot;
            const unsigned long long savedRand = x3_xglRandStateGet();

            if (copy.filterNumber >= 42 && copy.filterNumber <= 48) {
                return;
            }
            x3_xglRandStateSet(filterFixed4Snap.randState);
            gFilterFadeStaying = filterFixed4Snap.fadeStaying;
            x3_slotInvokeHandler(&copy, packet);
            gFilterFadeStaying = 0;
            x3_xglRandStateSet(savedRand);
        }
        return;
    }
    {
        const uint64_t logic = x3_xglStepPictureLogicFrame();
        const int prevConsecutive = filterFixed4Snap.valid && filterFixed4Snap.logic + 1 == logic;
        int staying = 0;

        if (prevConsecutive && (filterFixed4Snap.slot.filterNumber == 39 || filterFixed4Snap.slot.filterNumber == 40) &&
            gFixedSlots[4].filterNumber == filterFixed4Snap.slot.filterNumber &&
            filterFixed4Snap.slot.doneCount == filterFixed4Snap.slot.issuedCount &&
            gFixedSlots[4].doneCount == gFixedSlots[4].issuedCount) {
            staying = 1;
        }
        filterFixed4Snap.valid = 1;
        filterFixed4Snap.logic = logic;
        filterFixed4Snap.slot = gFixedSlots[4];
        filterFixed4Snap.randState = x3_xglRandStateGet();
        filterFixed4Snap.fadeStaying = staying;

        gFilterFadeStaying = staying;
        x3_slotInvokeHandler(&gFixedSlots[4], packet);
        gFilterFadeStaying = 0;
        filterSnapFixupSlot(&filterFixed4Snap.slot, &gFixedSlots[4]);
    }
    controlFlags = gFixedSlots[4].controlFlags;
    if ((controlFlags >> 1) & 1) {
        x3_slotRelease(4);
    }
}

void x3_slotReleaseChecked(s32 slotIndex, s32 forceRelease);
void x3_slotReleaseKind8Checked(s32 slotIndex);

s32 x3_shatterTransitionDone(void);

/* Runs the slot records of the frame: the filters draw within the active studio camera window (each handler sets it),
 * then the filters' scissor is the whole picture again. */
void x3_slotSendFrame(XglPacket *packet) {
    s32 i;
    s32 j;
    s32 busy;
    s32 notReady;
    SlotControlBlock *slotRecord;

    if (!zstep_active()) {
        x3_drawEnvSetCameraScissor();

        for (i = 0; i < 32; i++) {
            if (gSlotActiveList[i] == 0) {
                break;
            }
            if (gSlotActiveList[i]->filterNumber == 27 || (gSlotActiveList[i]->controlFlags & 1)) {
                x3_slotInvokeHandler(gSlotActiveList[i], packet);
            }
        }
        for (i = 0; i < 8; i++) {
            if (gSlotPoolActiveList[i] == 0) {
                break;
            }
            x3_slotInvokeHandler(gSlotPoolActiveList[i], packet);
        }
        for (i = 0; i < 5; i++) {
            if (i != 4) {
                x3_slotInvokeHandler(&gFixedSlots[i], packet);
            }
        }
        x3_slotInvokeHandler(&gFixedRecordSlot[0], packet);

        for (i = 0; i < 32; i++) {
            if ((gSlotDirectory[i].controlFlags >> 1) & 1) {
                x3_slotReleaseChecked(gSlotDirectory[i].slotId, 0);
            }
        }
        for (i = 0; i < 8; i++) {
            if ((gSlotPoolDirectory[i].controlFlags >> 1) & 1) {
                x3_slotReleaseKind8Checked(gSlotPoolDirectory[i].slotId);
            }
        }
        for (i = 0; i < 5; i++) {
            if (((gFixedSlots[i].controlFlags >> 1) & 1) && i != 4) {
                x3_slotRelease(i);
            }
        }
        if ((gFixedRecordSlot[0].controlFlags >> 1) & 1) {
            x3_slotReleaseChecked(gFixedRecordSlot[0].slotId, 0);
        }

        if (x3_xglRenderScaledModeIsOn() != 0) {
            busy = 0;
            for (j = 0; j < 5; j++) {
                if (gFixedSlots[j].filterNumber != 0) {
                    busy = 1;
                    break;
                }
            }
            busy |= x3_shatterTransitionDone() == 0;
            if (!busy) {
                x3_xglPacketSendFixedHeader();
                x3_drawEnvSetHalfDraw();
                x3_drawEnvSetCameraScissor();
            }
        }

        x3_xglPacketSendFixedHeader();
        return;
    }

    if (x3_StepDrawRun) {
        if (!filterSnap.valid || filterSnap.logic != x3_xglStepPictureLogicFrame()) {
            x3_xglPacketSendFixedHeader();
            return;
        }
        {
            const unsigned long long savedRand = x3_xglRandStateGet();
            const s32 savedWaveX = x3_gXglWaveScrollX;
            const s32 savedWaveY = x3_gXglWaveScrollY;

            x3_xglRandStateSet(filterSnap.randState);
            x3_gXglWaveScrollX = filterSnap.waveScrollAfterX;
            x3_gXglWaveScrollY = filterSnap.waveScrollAfterY;
            x3_drawEnvSetCameraScissor();

            for (i = 0; i < filterSnap.activeCount; i++) {
                if (filterSnap.activeRanMask & (1u << i)) {
                    const s32 idx = filterSnap.activeIndices[i];
                    SlotControlBlock copy = filterSnap.directory[idx];

                    if (copy.filterNumber >= 42 && copy.filterNumber <= 48) {
                        continue;
                    }
                    x3_xglRandStateSet(filterSnap.activeRand[i]);
                    filterInvokeShown(&copy, idx, packet);
                }
            }
            for (i = 0; i < filterSnap.poolActiveCount; i++) {
                const s32 idx = filterSnap.poolActiveIndices[i];
                SlotControlBlock copy = filterSnap.poolDir[idx];

                if (copy.filterNumber >= 42 && copy.filterNumber <= 48) {
                    continue;
                }
                x3_xglRandStateSet(filterSnap.poolRand[i]);
                filterInvokeShown(&copy, FILTER_SHOW_POOL_BASE + idx, packet);
            }
            for (i = 0; i < 5; i++) {
                if (i != 4) {
                    SlotControlBlock copy = filterSnap.fixedSlots[i];

                    if (copy.filterNumber >= 42 && copy.filterNumber <= 48) {
                        continue;
                    }
                    x3_xglRandStateSet(filterSnap.fixedRand[i]);
                    gFilterFadeStaying = filterSnap.fixedFadeStaying[i];
                    x3_slotInvokeHandler(&copy, packet);
                    gFilterFadeStaying = 0;
                }
            }
            {
                SlotControlBlock copy = filterSnap.fixedRecord;

                if (!(copy.filterNumber >= 42 && copy.filterNumber <= 48)) {
                    x3_xglRandStateSet(filterSnap.fixedRecordRand);
                    filterInvokeShown(&copy, FILTER_SHOW_FIXED_RECORD, packet);
                }
            }

            x3_xglRandStateSet(savedRand);
            x3_gXglWaveScrollX = savedWaveX;
            x3_gXglWaveScrollY = savedWaveY;
            x3_xglPacketSendFixedHeader();
        }
        return;
    }

    {
        const uint64_t logic = x3_xglStepPictureLogicFrame();
        const int prevConsecutive = filterSnap.valid && filterSnap.logic + 1 == logic;
        u8 prevStaying[5] = {0, 0, 0, 0, 0};
        u32 dirRunningMask = 0;
        u32 poolRunningMask = 0;

        for (i = 0; i < 5; i++) {
            if (prevConsecutive && (filterSnap.fixedSlots[i].filterNumber == 39 || filterSnap.fixedSlots[i].filterNumber == 40) &&
                gFixedSlots[i].filterNumber == filterSnap.fixedSlots[i].filterNumber &&
                filterSnap.fixedSlots[i].doneCount == filterSnap.fixedSlots[i].issuedCount &&
                gFixedSlots[i].doneCount == gFixedSlots[i].issuedCount) {
                prevStaying[i] = 1;
            }
        }

        filterSnap.valid = 1;
        filterSnap.logic = logic;
        filterSnap.randState = x3_xglRandStateGet();
        filterSnap.waveScrollBeforeX = x3_gXglWaveScrollX;
        filterSnap.waveScrollBeforeY = x3_gXglWaveScrollY;
        memcpy(filterSnap.directory, gSlotDirectory, sizeof(gSlotDirectory));
        filterSnap.activeCount = 0;
        filterSnap.activeRanMask = 0;
        for (i = 0; i < 32; i++) {
            if (gSlotActiveList[i] == 0) {
                break;
            }
            {
                const s32 idx = (s32)(gSlotActiveList[i] - gSlotDirectory);

                filterSnap.activeIndices[filterSnap.activeCount] = idx;
                if (gSlotActiveList[i]->filterNumber == 27 || (gSlotActiveList[i]->controlFlags & 1)) {
                    filterSnap.activeRanMask |= (1u << filterSnap.activeCount);
                    if (idx >= 0 && idx < 32) {
                        dirRunningMask |= (1u << idx);
                    }
                }
                filterSnap.activeCount++;
            }
        }
        memcpy(filterSnap.poolDir, gSlotPoolDirectory, sizeof(gSlotPoolDirectory));
        filterSnap.poolActiveCount = 0;
        for (i = 0; i < 8; i++) {
            if (gSlotPoolActiveList[i] == 0) {
                break;
            }
            {
                const s32 idx = (s32)(gSlotPoolActiveList[i] - gSlotPoolDirectory);

                filterSnap.poolActiveIndices[filterSnap.poolActiveCount++] = idx;
                if (idx >= 0 && idx < 8) {
                    poolRunningMask |= (1u << idx);
                }
            }
        }
        memcpy(filterSnap.fixedSlots, gFixedSlots, sizeof(gFixedSlots));
        memcpy(filterSnap.fixedFadeStaying, prevStaying, sizeof(prevStaying));
        filterSnap.fixedRecord = gFixedRecordSlot[0];
        if (gFixedSlots[3].filterNumber != 41) {
            filterSnap.cutInActive = 0;
            filterSnap.cutInPrevValid = 0;
        }

        filterShowKeep(logic, dirRunningMask, poolRunningMask);
    }

    x3_drawEnvSetCameraScissor();

    for (i = 0; i < 32; i++) {
        if (gSlotActiveList[i] == 0) {
            break;
        }
        if (gSlotActiveList[i]->filterNumber == 27 || (gSlotActiveList[i]->controlFlags & 1)) {
            const s32 dirIdx = (s32)(gSlotActiveList[i] - gSlotDirectory);

            if (i < filterSnap.activeCount) {
                filterSnap.activeRand[i] = x3_xglRandStateGet();
            }
            filterInvokeShown(gSlotActiveList[i], dirIdx, packet);
            if (dirIdx >= 0 && dirIdx < 32) {
                filterSnapFixupSlot(&filterSnap.directory[dirIdx], gSlotActiveList[i]);
            }
        }
    }
    for (i = 0; i < 8; i++) {
        if (gSlotPoolActiveList[i] == 0) {
            break;
        }
        {
            const s32 poolIdx = (s32)(gSlotPoolActiveList[i] - gSlotPoolDirectory);

            if (i < filterSnap.poolActiveCount) {
                filterSnap.poolRand[i] = x3_xglRandStateGet();
            }
            filterInvokeShown(gSlotPoolActiveList[i], FILTER_SHOW_POOL_BASE + poolIdx, packet);
            if (poolIdx >= 0 && poolIdx < 8) {
                filterSnapFixupSlot(&filterSnap.poolDir[poolIdx], gSlotPoolActiveList[i]);
            }
        }
    }
    for (i = 0; i < 5; i++) {
        if (i != 4) {
            filterSnap.fixedRand[i] = x3_xglRandStateGet();
            gFilterFadeStaying = filterSnap.fixedFadeStaying[i];
            x3_slotInvokeHandler(&gFixedSlots[i], packet);
            gFilterFadeStaying = 0;
            filterSnapFixupSlot(&filterSnap.fixedSlots[i], &gFixedSlots[i]);
        }
    }
    filterSnap.fixedRecordRand = x3_xglRandStateGet();
    filterInvokeShown(&gFixedRecordSlot[0], FILTER_SHOW_FIXED_RECORD, packet);

    filterSnap.waveScrollAfterX = x3_gXglWaveScrollX;
    filterSnap.waveScrollAfterY = x3_gXglWaveScrollY;

    for (i = 0; i < 32; i++) {
        if ((gSlotDirectory[i].controlFlags >> 1) & 1) {
            x3_slotReleaseChecked(gSlotDirectory[i].slotId, 0);
        }
    }
    for (i = 0; i < 8; i++) {
        if ((gSlotPoolDirectory[i].controlFlags >> 1) & 1) {
            x3_slotReleaseKind8Checked(gSlotPoolDirectory[i].slotId);
        }
    }
    for (i = 0; i < 5; i++) {
        if (((gFixedSlots[i].controlFlags >> 1) & 1) && i != 4) {
            x3_slotRelease(i);
        }
    }
    if ((gFixedRecordSlot[0].controlFlags >> 1) & 1) {
        x3_slotReleaseChecked(gFixedRecordSlot[0].slotId, 0);
    }

    if (x3_xglRenderScaledModeIsOn() != 0) {
        busy = 0;
        for (j = 0; j < 5; j++) {
            if (gFixedSlots[j].filterNumber != 0) {
                busy = 1;
                break;
            }
        }
        busy |= x3_shatterTransitionDone() == 0;
        if (!busy) {
            x3_xglPacketSendFixedHeader();
            x3_drawEnvSetHalfDraw();
            x3_drawEnvSetCameraScissor();
        }
    }

    x3_xglPacketSendFixedHeader();
}

SlotControlBlock *x3_slotFindById(s32 slotIndex, s32 entryCount, u8 *slotTable);

/* Returns the record in a table of 0x54-byte blocks whose slotId equals slotIndex, or 0. */
SlotControlBlock *x3_slotFindById(s32 slotIndex, s32 entryCount, u8 *slotTable) {
    SlotControlBlock *tableEntry;
    s32 i;

    if (slotIndex == 0) {
        return 0;
    }
    i = 0;
    if (entryCount > 0) {
        tableEntry = (SlotControlBlock *)slotTable;
        slotTable += 3;
        do {
            if (*slotTable == slotIndex) {
                return tableEntry;
            }
            tableEntry++;
            slotTable += SLOT_SIZE;
            i++;
        } while (i < entryCount);
    }
    return 0;
}

/* Claims a free block of blocks for kind, registers it in table, and returns it (0 when none is free). */
SlotControlBlock *x3_slotClaimRecord(s32 slotKind, s32 blockCount, SlotControlBlock *blocks,
                                     SlotControlBlock **slotTable) {
    s32 blockIndex;
    s32 tableIndex;

    if (slotKind == 0) {
        return 0;
    }
    blockIndex = 0;
    if (blockCount > 0) {
        for (; blockIndex < blockCount; blockIndex++) {
            if (blocks[blockIndex].slotId == 0) {
                for (tableIndex = 0; tableIndex < blockCount; tableIndex++) {
                    if (slotTable[tableIndex] == 0) {
                        slotTable[tableIndex] = &blocks[blockIndex];
                        blocks[blockIndex].slotId = slotKind;
                        blocks[blockIndex].allocIndex = blockIndex;
                        return &blocks[blockIndex];
                    }
                }
            }
        }
    }
    return 0;
}

void x3_slotTableDelete(s32 slotKind, SlotControlBlock *slotControl, SlotControlBlock **slotTable);

/* Removes slotControl from the pointer table slotTable (up to slotKind entries), compacting the rest and
 * zero-terminating it. */
void x3_slotTableDelete(s32 slotKind, SlotControlBlock *slotControl, SlotControlBlock **slotTable) {
    SlotControlBlock **tableEntry;
    s32 readIndex;
    s32 skipIndex;
    s32 writeIndex;

    if (slotControl == 0) {
        return;
    }
    tableEntry = slotTable;
    writeIndex = 0;
    if (slotKind > 0 && slotTable[0] != 0) {
        readIndex = (slotTable[0] == slotControl);
        slotTable[0] = slotTable[readIndex];
    loop:
        readIndex++;
        skipIndex = readIndex + 1;
        tableEntry++;
        writeIndex++;
        if (readIndex >= slotKind || slotTable[readIndex] == 0) {
            goto done;
        }
        if (*tableEntry == slotControl) {
            readIndex++;
        }
        *tableEntry = slotTable[readIndex];
        goto loop;
    }
done:
    slotTable[writeIndex] = 0;
}

/* First slot id in 1..31 that no entry of the table at gSlotDirectory uses; 0 when every id is used. */
s32 x3_slotFindFreeId(void) {
    SlotControlBlock *slotTable;
    s32 slotId;
    s32 entryIndex;

    slotTable = gSlotDirectory;
    for (slotId = 1; slotId < 32; slotId++) {
        for (entryIndex = 0; entryIndex < 32; entryIndex++) {
            if (slotTable[entryIndex].slotId == slotId) {
                goto found;
            }
        }
        return slotId;
    found:;
    }
    return 0;
}

/* The slot delay flag (the original named it gSlotDelayEnabled, 0x00452D6C): bit 32 of word 5 of the studio block
 * (x3_gSbStudioBlock, 0x00452D40). The sdv scheduler step copies bit 22 of its flags into it (sdv.c). */
#define SLOT_DELAY_ENABLED ((int)((x3_gSbStudioBlock[5] >> 32) & 1))

/* Bitfield view of a slot record (controlFlags at +0x50). The same layout as SlotSendRecord up to +0x40. */
typedef struct SlotControlBits {
    u8 filterNumber;
    u8 unk01;
    u8 allocIndex;
    u8 slotId;
    SlotSendBlock sendBlock;
    s32 unmodeled_40[4];
    u32 active : 1;
    u32 sendMode : 1;
    u32 bit2 : 1;
    u32 delayed : 1;
    u32 bit4 : 1;
    u32 bit5 : 1;
    u32 rest : 26;
} SlotControlBits;

s32 x3_slotSetupRecord(s32 id, s32 subId, const SlotSendBlock *sendParams, s32 sendMode);

/* Stores a send for subId in the gSlotDirectory record of id (claiming one when absent). Returns the slot id. */
s32 x3_slotSetupRecord(s32 id, s32 subId, const SlotSendBlock *sendParams, s32 sendMode) {
    SlotControlBits *slotControl = (SlotControlBits *)x3_slotFindById(id, 32, (u8 *)gSlotDirectory);

    if (subId == 0) {
        return 0;
    }
    if (slotControl == 0) {
        if (id == 0) {
            id = x3_slotFindFreeId();
        }
        slotControl = (SlotControlBits *)x3_slotClaimRecord(id, 32, gSlotDirectory, gSlotActiveList);
        if (slotControl == 0) {
            return 0;
        }
    }
    if (sendParams == 0) {
        x3_slotReleaseChecked(id, 0);
    }
    slotControl->filterNumber = subId;
    slotControl->sendMode = sendMode;
    slotControl->active = 1;
    slotControl->delayed = SLOT_DELAY_ENABLED;
    if (subId == 41) {
        slotControl->bit5 = 1;
    }
    slotControl->sendBlock = *sendParams;
    return id;
}

/* Sets up a slot record in mode 0 (slotSetupRecord) from the setup words. Returns the slot id. */
s32 x3_slotSetupMode0(s32 slotIndex, s32 setupValue, const void *setup) {
    return x3_slotSetupRecord(slotIndex, setupValue, (const SlotSendBlock *)setup, 0);
}

/* Sets up a slot record in mode 1 (slotSetupRecord) from the setup words. Returns the slot id. */
s32 x3_slotSetupMode1(s32 slotIndex, s32 setupValue, const void *setup) {
    return x3_slotSetupRecord(slotIndex, setupValue, (const SlotSendBlock *)setup, 1);
}

s32 x3_slotRecordClaimUpdate(s32 id, s32 hook, const SlotSendBlock *sendParams, s32 sendMode);
XglPacket *x3_xglPacketGetCurrent(void);

/* Finds the record of slotRecord id (or claims a free one when id is 0 or new), stores hook, sendParams and sendMode,
   then runs its update. Returns the slotRecord id, or 0 when no record is free. */
s32 x3_slotRecordClaimUpdate(s32 id, s32 hook, const SlotSendBlock *sendParams, s32 sendMode) {
    SlotControlBits *record;
    SlotControlBits *freeRecord;
    s32 recordIndex;
    s32 i;
    XglPacket *packet;

    packet = x3_xglPacketGetCurrent();
    if (hook) {
        record = 0;
        freeRecord = 0;
        recordIndex = 0;
        if (id == 0) {
            id = x3_slotFindFreeId();
        }
        for (i = 0; i < 32; i++) {
            record = (SlotControlBits *)&gSlotDirectory[i];
            if (record->slotId == id) {
                recordIndex = i;
                break;
            }
            if (record->slotId == 0) {
                freeRecord = record;
                recordIndex = i;
            }
        }
        if (i == 32) {
            record = freeRecord;
        }
        if (record == 0) {
            return 0;
        }
        record->filterNumber = hook;
        record->allocIndex = recordIndex;
        record->slotId = id;
        record->bit2 = sendMode;
        record->active = 1;
        if (sendParams) {
            record->sendBlock = *sendParams;
        } else {
            memset(&record->sendBlock, 0, sizeof(SlotSendBlock));
        }
        x3_slotInvokeHandler((SlotControlBlock *)record, packet);
    }
    return id;
}

/* Updates a slot record in mode 0 (slotRecordClaimUpdate) from the setup words. Returns the slot id. */
s32 x3_slotUpdateMode0(s32 slotIndex, s32 updateValue, const void *setup) {
    return x3_slotRecordClaimUpdate(slotIndex, updateValue, (const SlotSendBlock *)setup, 0);
}

/* Updates a slot record in mode 1 (slotRecordClaimUpdate) from the setup words. Returns the slot id. */
s32 x3_slotUpdateMode1(s32 slotIndex, s32 updateValue, const void *setup) {
    return x3_slotRecordClaimUpdate(slotIndex, updateValue, (const SlotSendBlock *)setup, 1);
}

/* Releases the record of slot slotIndex in gSlotDirectory when forced or when its flags are not the ready state 0x20
 * (slotTableDelete and the release hook). */
void x3_slotReleaseChecked(s32 slotIndex, s32 forceRelease) {
    SlotControlBlock **slotControlPtr;
    SlotControlBlock *slotControl;

    slotControlPtr = &slotControl;
    slotControl = x3_slotFindById(slotIndex, 0x20, (u8 *)gSlotDirectory);
    if (*slotControlPtr != 0 && (forceRelease != 0 || ((*slotControlPtr)->controlFlags & 0x22) != 0x20)) {
        x3_slotTableDelete(0x20, *slotControlPtr, gSlotActiveList);
        x3_slotCallReleaseHookAndClear(slotControl);
    }
}

void x3_slotReleasePoolHooks(void);

/* Releases the gSlotActiveList records unless one is pinned (flag 5 set, flag 1 clear), clears both pools, then runs
 * slotReleasePoolHooks. */
void x3_slotReleaseAllPools(void) {
    s32 i;
    SlotControlBlock *slotControl;
    u32 controlFlags;

    for (i = 0; i < 32; i++) {
        slotControl = gSlotActiveList[i];
        if (slotControl != 0) {
            controlFlags = slotControl->controlFlags;
            if (((controlFlags >> 1) & 1) == 0 && ((controlFlags >> 5) & 1) != 0) {
                return;
            }
            x3_slotCallReleaseHookAndClear(slotControl);
        }
    }
    memset(gSlotDirectory, 0, SLOT_SIZE * 32);
    memset(gSlotActiveList, 0, sizeof(SlotControlBlock *) * 32);
    x3_slotReleasePoolHooks();
}

void x3_slotSendPoolRecord(s32 id, s32 subId, const SlotSendBlock *sendParams, s32 sendMode);

/* Stores a send for subId in the gSlotPoolDirectory pool record of id (claiming one when absent). */
void x3_slotSendPoolRecord(s32 id, s32 subId, const SlotSendBlock *sendParams, s32 sendMode) {
    SlotSendRecord *slotControl;
    u32 controlFlags;

    slotControl = (SlotSendRecord *)x3_slotFindById(id, 8, (u8 *)gSlotPoolDirectory);
    if (subId == 0) {
        return;
    }
    if (slotControl == 0) {
        slotControl = (SlotSendRecord *)x3_slotClaimRecord(id, 8, gSlotPoolDirectory, gSlotPoolActiveList);
        if (slotControl == 0) {
            return;
        }
    }
    controlFlags = slotControl->controlFlags;
    slotControl->filterNumber = subId;
    controlFlags &= ~2;
    controlFlags |= (sendMode & 1) << 1;
    controlFlags |= 1;
    slotControl->controlFlags = controlFlags;
    if (sendParams != 0) {
        slotControl->sendBlock = *sendParams;
    } else {
        memset(&slotControl->sendBlock, 0, 60);
    }
}

/* Stores a pool record that keeps running (send mode 0, slotSendPoolRecord). */
void x3_slotPoolSendKeep(s32 id, s32 subId, const s32 *sendParams) {
    x3_slotSendPoolRecord(id, subId, (const SlotSendBlock *)sendParams, 0);
}

/* Stores a pool record that is released at the end of the frame (send mode 1, slotSendPoolRecord). */
void x3_slotPoolSendOnce(s32 id, s32 subId, const s32 *sendParams) {
    x3_slotSendPoolRecord(id, subId, (const SlotSendBlock *)sendParams, 1);
}

s32 x3_slotTransitionFramesLeft(void);

/* Pauses (enableFlag > 0) or resumes bit 4 of the controlFlags of gFixedSlots[1] while that slot runs filter 10 (CROSS
 * FADE) with frames left. */
void x3_slotPauseCrossFade(s32 enableFlag) {
    u32 bit;

    if (gFixedSlots[1].filterNumber == 10 && x3_slotTransitionFramesLeft()) {
        bit = (u32)enableFlag > 0;
        gFixedSlots[1].controlFlags = (gFixedSlots[1].controlFlags & ~0x10) | (bit << 4);
    }
}

/* Starts CROSS FADE (command 0x0A) with the given parameters. */
void x3_filterCrossFadeStart(const s32 *sendParams) {
    x3_slotSendCommand(0xA, sendParams);
}

/* Starts WIPE (command 0x1F) with the given parameters. */
void x3_filterWipeStart(const s32 *sendParams) {
    x3_slotSendCommand(0x1F, sendParams);
}

/* Copies five words of sendParams into the command words. */
void x3_scratchpadLoadParams(const s32 *sendParams) {
    gSlotCommandWords[0] = sendParams[0];
    gSlotCommandWords[1] = sendParams[1];
    gSlotCommandWords[2] = sendParams[2];
    gSlotCommandWords[3] = sendParams[3];
    gSlotCommandWords[4] = sendParams[4];
}

/* Starts GLOBAL FADE (command 0x23) in mode 0: loads the parameters and sets the command mode to 0. */
void x3_filterGlobalFadeAwayStart(const s32 *sendParams) {
    x3_scratchpadLoadParams(sendParams);
    gSlotCommandWords[5] = 0;
    x3_slotSendCommand(0x23, gSlotCommandWords);
}

/* Starts GLOBAL FADE (command 0x23) in mode 1: loads the parameters and sets the command mode to 1. */
void x3_filterGlobalFadeInStart(const s32 *sendParams) {
    x3_scratchpadLoadParams(sendParams);
    gSlotCommandWords[5] = 1;
    x3_slotSendCommand(0x23, gSlotCommandWords);
}

/* Starts PREV FADE (command 0x27) in mode 2: loads the parameters and sets the command mode to 2. */
void x3_filterPrevFadeAwayStart(const s32 *sendParams) {
    x3_scratchpadLoadParams(sendParams);
    gSlotCommandWords[5] = 2;
    x3_slotSendCommand(0x27, gSlotCommandWords);
}

/* Starts PREV FADE (command 0x27) in mode 3: loads the parameters and sets the command mode to 3. */
void x3_filterPrevFadeStayStart(const s32 *sendParams) {
    x3_scratchpadLoadParams(sendParams);
    gSlotCommandWords[5] = 3;
    x3_slotSendCommand(0x27, gSlotCommandWords);
}

/* Starts PREV FADE (command 0x27) in mode 4: loads the parameters and sets the command mode to 4. */
void x3_filterPrevFadeInStart(const s32 *sendParams) {
    x3_scratchpadLoadParams(sendParams);
    gSlotCommandWords[5] = 4;
    x3_slotSendCommand(0x27, gSlotCommandWords);
}

/* Starts PREV FADE (command 0x27) in mode 5 with the given parameters. */
void x3_filterPrevFadeOutStart(const s32 *sendParams) {
    x3_scratchpadLoadParams(sendParams);
    gSlotCommandWords[5] = 5;
    x3_slotSendCommand(0x27, gSlotCommandWords);
}

typedef struct SlotSend2 {
    s32 w[2];
} SlotSend2;

typedef struct SlotSend3 {
    s32 w[3];
} SlotSend3;

typedef struct SlotSend6 {
    s32 w[6];
} SlotSend6;

typedef struct SlotSendView {
    u8 filterNumber;
    u8 busy;
    u8 unmodeled_02[2];
    union {
        SlotSend6 six;
        struct {
            SlotSend3 three;
            s32 wasBusy;
        } withThree;
        struct {
            SlotSend2 two;
            s32 wasBusy;
        } withTwo;
        s32 words[15];
    } send;
    s32 doneCount;
    s32 unmodeled_44[4];
} SlotSendView;

/* Copies a send payload into the slot view that matches command: 0x27/0x28 the fixed slots, 0x1F/0x0A gFixedSlots[1],
 * 0x23 gFixedSlots[2], 0x29 marks gFixedSlots[3] busy. */
void x3_slotSendCommand(s32 command, const void *sendParams) {
    SlotSendView *slotRecord;

    if (sendParams == 0) {
        return;
    }
    switch (command) {
    case 0x27: slotRecord = (SlotSendView *)&gFixedSlots[0]; goto tail;
    case 0x28: slotRecord = (SlotSendView *)&gFixedSlots[4]; goto tail;
    case 0x1F:
        slotRecord = (SlotSendView *)&gFixedSlots[1];
        slotRecord->filterNumber = command;
        slotRecord->send.withThree.three = *(const SlotSend3 *)sendParams;
        slotRecord->send.withThree.wasBusy = slotRecord->busy != 0;
        break;
    case 0x0A:
        slotRecord = (SlotSendView *)&gFixedSlots[1];
        slotRecord->filterNumber = command;
        slotRecord->send.withTwo.two = *(const SlotSend2 *)sendParams;
        slotRecord->send.withTwo.wasBusy = slotRecord->busy != 0;
        break;
    case 0x23:
        slotRecord = (SlotSendView *)&gFixedSlots[2];
    tail:
        slotRecord->filterNumber = command;
        slotRecord->doneCount = 0;
        slotRecord->send.six = *(const SlotSend6 *)sendParams;
        break;
    case 0x29:
        slotRecord = (SlotSendView *)&gFixedSlots[3];
        slotRecord->filterNumber = command;
        slotRecord->busy = 1;
        break;
    default: break;
    }
}

/* Releases fixed slot 1. */
void x3_slotReleaseSlot1(void) {
    x3_slotRelease(1);
}

/* Clears fixed slot slotIndex, calling its release hook first. */
void x3_slotRelease(s32 slotIndex) {
    SlotControlBlock *slotControl;

    slotControl = &gFixedSlots[slotIndex];
    if (slotControl != 0) {
        x3_slotCallReleaseHookAndClear(slotControl);
    }
}

/* Releases the five fixed slots gFixedSlots[0..4]. */
void x3_slotReleaseFixedSlots(void) {
    s32 slotIndex;

    for (slotIndex = 0; slotIndex < 5; slotIndex++) {
        x3_slotRelease(slotIndex);
    }
}

/* Releases the 8-entry pool record of slot slotIndex when its flag bit 5 is clear or its release request bit 1 is set.
 */
void x3_slotReleaseKind8Checked(s32 slotIndex) {
    u32 controlFlags;
    SlotControlBlock **slotControlPtr;
    SlotControlBlock *slotControl;

    slotControlPtr = &slotControl;
    slotControl = x3_slotFindById(slotIndex, 8, (u8 *)gSlotPoolDirectory);
    if (*slotControlPtr != 0) {
        controlFlags = (*slotControlPtr)->controlFlags;
        if ((((controlFlags >> 5) & 1) == 0) || ((controlFlags >> 1) & 1)) {
            x3_slotTableDelete(8, *slotControlPtr, gSlotPoolActiveList);
            x3_slotCallReleaseHookAndClear(slotControl);
        }
    }
}

/* Releases the gSlotPoolActiveList records unless one is pinned (flag 5 set, flag 1 clear), then clears the
 * gSlotPoolDirectory pool. */
void x3_slotReleasePoolHooks(void) {
    s32 i;
    SlotControlBlock *slotControl;
    u32 controlFlags;

    for (i = 0; i < 8; i++) {
        slotControl = gSlotPoolActiveList[i];
        if (slotControl != 0) {
            controlFlags = slotControl->controlFlags;
            if (((controlFlags >> 5) & 1) != 0 && ((controlFlags >> 1) & 1) == 0) {
                return;
            }
            x3_slotCallReleaseHookAndClear(slotControl);
        }
    }
    memset(gSlotPoolDirectory, 0, SLOT_SIZE * 8);
    memset(gSlotPoolActiveList, 0, sizeof(SlotControlBlock *) * 8);
}

typedef union RecordWord {
    s32 word;
    u8 byte;
} RecordWord;

typedef struct RecordWords5 {
    RecordWord words[5];
} RecordWords5;

typedef struct RecordWords6 {
    RecordWords5 head;
    s32 extra;
} RecordWords6;

typedef struct FixedRecord {
    u8 slotKind;        /* +0x00 */
    RecordWords6 block; /* +0x04 */
    s32 tail;           /* +0x1C */
    u8 unmodeled_20[0x50 - 0x20];
    s32 flags; /* +0x50 */
} FixedRecord;

/* Typed view of the fixed slotRecord record gFixedRecordSlot (the slotRecord-control block of the fixed record). */
#define gFixedRecord (*(FixedRecord *)gFixedRecordSlot)

/* Fills the fixed record gFixedRecord: slot kind 29, flags |= 3, head copied from src, and its word 2 byte scaled
 * by 1.412. */
void x3_slotFixedRecordSetHead(const RecordWords5 *src) {
    u8 byte;

    gFixedRecord.slotKind = 29;
    gFixedRecord.flags |= 3;
    gFixedRecord.block.head = *src;
    gFixedRecord.tail = 0;
    byte = gFixedRecord.block.head.words[2].byte;
    gFixedRecord.block.extra = 0;
    gFixedRecord.block.head.words[2].word = (s32)(byte * 1.412f);
}

/* Second view of the fixed record, kept apart from FixedRecord: the field types decide the emitted order
   (six plain words here, a union of bytes and words in FixedRecord.block). */
typedef struct FixedRecordPayload {
    u8 slotKind;         /* +0x00 */
    SlotPayload payload; /* +0x04 */
    s32 tail;            /* +0x1C */
    u8 unmodeled_20[0x50 - 0x20];
    s32 flags; /* +0x50 */
} FixedRecordPayload;

#define gFixedRecordPayload (*(FixedRecordPayload *)gFixedRecordSlot)

/* Stores a 6-word payload into the fixed record and marks it with slotKind 29 and flags 3. */
void x3_slotFixedRecordSetPayload(const SlotPayload *src) {
    gFixedRecordPayload.slotKind = 29;
    gFixedRecordPayload.flags |= 3;
    gFixedRecordPayload.payload = *src;
    gFixedRecordPayload.tail = 0;
}

/* Frames left in the CROSS FADE or WIPE of fixed slot 1: issued minus done count. */
s32 x3_slotTransitionFramesLeft(void) {
    return gFixedSlots[1].issuedCount - gFixedSlots[1].doneCount;
}

/* Frames left in the GLOBAL FADE of fixed slot 2: issued minus done count. */
s32 x3_slotGlobalFadeFramesLeft(void) {
    return gFixedSlots[2].issuedCount - gFixedSlots[2].doneCount;
}

/* Starts CUT IN (filter 41): zeroes the 0x38 bytes of command words and sends command 0x29. */
void x3_filterCutInStart(void) {
    memset(gSlotCommandWords, 0, 0x38);

    x3_slotSendCommand(0x29, gSlotCommandWords);
}

/* True when the state of fixed slot 3 (CUT IN) is 1 or 2: the old picture is still being captured. */
s32 x3_filterCutInCapturing(void) {
    u32 stateMinusOne;

    stateMinusOne = (((SlotSendView *)&gFixedSlots[3])->busy + 0xFF) & 0xFF;
    return stateMinusOne < 2U;
}

/* True when the state of fixed slot 3 (CUT IN) is 0 or 3 and above: not capturing (the opposite of
 * filterCutInCapturing). */
s32 x3_filterCutInIdle(void) {
    u32 stateMinusOne;

    stateMinusOne = (((SlotSendView *)&gFixedSlots[3])->busy + 0xFF) & 0xFF;
    return stateMinusOne >= 2U;
}

/* Pauses or resumes the directory record of slotIndex: sets or clears the pause bit 0x10 of its control flags. */
void x3_slotSetPaused(s32 slotIndex, s32 isEnabled) {
    s32 controlFlags;
    s32 flagBit;
    SlotControlBlock *slotControl;

    flagBit = isEnabled;
    slotControl = x3_slotFindById(slotIndex, 0x20, (u8 *)gSlotDirectory);
    flagBit = flagBit != 0;
    flagBit *= 0x10;
    if (slotControl != 0) {
        controlFlags = (slotControl->controlFlags & ~0x10) | flagBit;
        slotControl->controlFlags = controlFlags;
    }
}

/* Pauses or resumes every directory record in use and every fixed slot: sets or clears bit 4 (pause) of the
 * controlFlags from isEnabled. */
void x3_slotSetAllPaused(s32 isEnabled) {
    SlotControlBlock *slotRecord;
    s32 busy;
    s32 flagBits;
    s32 clearMask;
    s32 keepMask;
    s32 i;

    busy = isEnabled != 0;
    flagBits = busy << 4;
    clearMask = ~0x10;
    slotRecord = gSlotDirectory;
    for (i = 31; i >= 0; i--, slotRecord++) {
        if (slotRecord->slotId != 0) {
            slotRecord->controlFlags = (slotRecord->controlFlags & clearMask) | flagBits;
        }
    }
    slotRecord = gFixedSlots;
    keepMask = ~0x10;
    for (i = 4; i >= 0; i--, slotRecord++) {
        slotRecord->controlFlags = (slotRecord->controlFlags & keepMask) | ((u8)busy << 4);
    }
}

/* Empty release hook. */
void x3_slotHookNoop(void) {}

/* The handlers of the table take the slot record and the packet of the frame. Each filter reads the slot record as
 * its own parameter block, and some take no packet or nothing at all. */
#define FILTER_HANDLER_PACKET(handler, filter, Params)                                                                 \
    static void handler(SlotControlBlock *slotControl, XglPacket *packet) {                                            \
        filter((Params *)slotControl, packet);                                                                         \
    }
#define FILTER_HANDLER_RECORD(handler, filter, Params)                                                                 \
    static void handler(SlotControlBlock *slotControl, XglPacket *packet) {                                            \
        (void)packet;                                                                                                  \
        filter((Params *)slotControl);                                                                                 \
    }
#define FILTER_HANDLER_PLAIN(handler, filter)                                                                          \
    static void handler(SlotControlBlock *slotControl, XglPacket *packet) {                                            \
        (void)slotControl;                                                                                             \
        (void)packet;                                                                                                  \
        filter();                                                                                                      \
    }

FILTER_HANDLER_RECORD(blurHandler, x3_filterBlurDraw, WindowCopy)
FILTER_HANDLER_PACKET(mosaicHandler, x3_filterMosaicDraw, MosaicParams)
FILTER_HANDLER_RECORD(negaposiHandler, x3_filterNegaposiDraw, ScreenQuad)
FILTER_HANDLER_PACKET(monotoneHandler, x3_filterMonotoneDraw, ScreenFilter)
FILTER_HANDLER_RECORD(crossFadeHandler, x3_filterCrossFadeDraw, CrossFadeParams)
FILTER_HANDLER_PACKET(swell2Handler, x3_filterSwell2Draw, WaveFilter)
FILTER_HANDLER_PACKET(wavyBlurHandler, x3_filterWavyBlurDraw, WavyBlurParams)
FILTER_HANDLER_PACKET(torusHandler, x3_filterTorusDraw, TwistRingFilter)
FILTER_HANDLER_PACKET(dirBlurHandler, x3_filterDirBlurDraw, ScreenQuadRecord)
FILTER_HANDLER_PACKET(rippleHandler, x3_filterRippleDraw, XglObject)
FILTER_HANDLER_PACKET(ripple2Handler, x3_filterRipple2Draw, XglObject)
FILTER_HANDLER_PACKET(distortHandler, x3_filterDistortDraw, ScrollWaveFilter)
FILTER_HANDLER_PACKET(swellHandler, x3_filterSwellDraw, GlobalScrollWaveFilter)
FILTER_HANDLER_RECORD(dofHandler, x3_filterDofDraw, FrameDrawParams)
FILTER_HANDLER_PACKET(noiseHandler, x3_filterNoiseDraw, NoiseFilter)
FILTER_HANDLER_PACKET(noise2Handler, x3_filterNoise2Draw, LineJitterFilter)
FILTER_HANDLER_RECORD(speculerHandler, x3_filterSpeculerDraw, SpecularParams)
FILTER_HANDLER_RECORD(shimmerHandler, x3_filterShimmerDraw, ParticleEmitter)
FILTER_HANDLER_PACKET(refractHandler, x3_filterRefractDraw, RefractParams)
FILTER_HANDLER_RECORD(mistEmitterHandler, x3_xglMistEmitterDraw, MistEmitter)
FILTER_HANDLER_RECORD(ringHandler, x3_filterRingDraw, FilterRing)
FILTER_HANDLER_RECORD(correctHandler, x3_filterCorrectDraw, ColorFilter)
FILTER_HANDLER_PACKET(softFocusHandler, x3_filterSoftFocusDraw, BlurParams)
FILTER_HANDLER_PACKET(wipeHandler, x3_filterWipeDraw, WipeParams)
FILTER_HANDLER_RECORD(gradationHandler, x3_filterGradationDraw, GradationParams)
FILTER_HANDLER_PACKET(screenBlurHandler, x3_filterScreenBlurDraw, FocusBlurParams)
FILTER_HANDLER_PACKET(colorHandler, x3_filterColorDraw, ColorTintParams)
FILTER_HANDLER_PACKET(fadeHandler, x3_filterFadeDraw, FadeRecord)
FILTER_HANDLER_PACKET(planeHandler, x3_filterPlaneDraw, FadeColor)
FILTER_HANDLER_RECORD(dof2Handler, x3_filterDof2Draw, ScreenEffectArgs)
FILTER_HANDLER_RECORD(wavyBlur2Handler, x3_filterWavyBlur2Draw, RadialBlur)
FILTER_HANDLER_RECORD(cutInHandler, x3_filterCutInDraw, DissolveEffect)
FILTER_HANDLER_PLAIN(testHandler, x3_filterTestDraw)
FILTER_HANDLER_PLAIN(test2Handler, x3_filterTest2Draw)
FILTER_HANDLER_RECORD(test3Handler, x3_filterTest3Draw, u32)
FILTER_HANDLER_RECORD(test4Handler, x3_filterTest4Draw, u32)
FILTER_HANDLER_PLAIN(test5Handler, x3_filterTest5Draw)
FILTER_HANDLER_PLAIN(test6Handler, x3_filterTest6Draw)
FILTER_HANDLER_PLAIN(test7Handler, x3_filterTest7Draw)

/* Initialized data of the TU (.data and .sdata), in address order. */
SlotHandler x3_gSlotHandlers[50] = {
    0,
    0,
    0,
    0,
    blurHandler,
    mosaicHandler,
    negaposiHandler,
    0,
    0,
    monotoneHandler,
    crossFadeHandler,
    swell2Handler,
    wavyBlurHandler,
    torusHandler,
    dirBlurHandler,
    0,
    0,
    rippleHandler,
    ripple2Handler,
    distortHandler,
    swellHandler,
    dofHandler,
    noiseHandler,
    noise2Handler,
    speculerHandler,
    shimmerHandler,
    refractHandler,
    mistEmitterHandler,
    ringHandler,
    correctHandler,
    softFocusHandler,
    wipeHandler,
    gradationHandler,
    screenBlurHandler,
    colorHandler,
    fadeHandler,
    planeHandler,
    dof2Handler,
    wavyBlur2Handler,
    fadeHandler,
    fadeHandler,
    cutInHandler,
    testHandler,
    test2Handler,
    test3Handler,
    test4Handler,
    test5Handler,
    test6Handler,
    test7Handler,
    0,
};

/* The release hook of the filters that hold an effect slot: the slot record is the owner. */
static void effectSlotReleaseHook(SlotControlBlock *slotControl) {
    x3_xglEffectSlotRelease((EffectSlotOwner *)slotControl);
}

SlotHook x3_gSlotReleaseHooks[50] = {
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, effectSlotReleaseHook,
    0, effectSlotReleaseHook,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
    0, 0,
};

s32 x3_gXglWaveScrollX = 0;
s32 x3_gXglWaveScrollY = 0;

const char x3_gDebugIndexedValueFormat[40] = "\x1b"
                                             "[31m\x1b"
                                             "[47m\x00"
                                             "\x00"
                                             "\x00"
                                             "\x00"
                                             "\x00"
                                             "\x00"
                                             "[%d]=%d \x00"
                                             "\x00"
                                             "\x00"
                                             "\x00"
                                             "\x00"
                                             "\x00"
                                             "\x00"
                                             "\x00"
                                             "\x1b"
                                             "[0m\n";
