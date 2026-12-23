/* The pages of picture memory that the screen effects draw into and read back, on the frame services.
 *
 * The original kept its pictures and work areas in pages of picture memory and its screen effects
 * copied rectangles between them: the page the frame is drawn into, the page that holds the picture
 * before it, a full-size work page and three spare pages that the effects use at half size. The
 * render services have one game target and capture slots. A page read as a texture is a capture
 * slot, and the draws into a page other than the frame go into its slot (zr_target_page_begin),
 * with the game target's depth and mask. This is Episode II's page layer (its gs_queue.c) with
 * Episode III's six pages.
 *
 * Coordinates: x and y are in sixteenths of a pixel of the original 512 x 448 picture, the drawing
 * origin taken away. Texture places are sixteenths of a texel of a page. Every page is as large as
 * the picture (the whole width of a wider one), so a half-size page uses the top-left quarter of its
 * slot, as the original used the start of its page. */
#ifndef X3_PAGE_H
#define X3_PAGE_H

#include "x3_draw.h"
#include "zohar/zr.h"

#include <stdint.h>

enum {
    X3_PAGE_FRAME = 0,   /* the page the frame is drawn into (display_buffer_base) */
    X3_PAGE_LAST = 1,    /* the picture of the frame before (flip_base, dispfb_base in the scaled mode) */
    X3_PAGE_WORK = 2,    /* the full-size work page (work_buffer_base) */
    X3_PAGE_AUX = 3,     /* a spare page used at half size (aux_page) */
    X3_PAGE_TEXTURE = 4,   /* a spare page used at half size and as the glow's source (texture_base) */
    X3_PAGE_AUX2 = 5,      /* a spare page used at half size (aux_page2) */
    X3_PAGE_ECHO_WORK = 6, /* 1x native-resolution scratch work page for the echo blur at >1x scale */
    X3_PAGE_ECHO_TEX = 7,  /* 1x native-resolution scratch texture page for the echo blur at >1x scale */
    X3_PAGE_COUNT = 8
};

/* The page of a base of picture memory, as the render state block names it, or -1. */
int x3_pageOfBase(unsigned int base);
/* The width in texels of the page at a base when it is read as a texture: 640 for the scaled
 * display mode's display page, 512 for the others. */
int x3_pageTexelWidth(unsigned int base);
/* Makes a page the target of the 2D draws that follow. Returns 0 for a page that cannot be drawn
 * into (the picture of the frame before) or without a frame. */
int x3_pageTarget(int page);
/* The capture slot that shows a page as a texture now (ZR_TEXTURE_CAPTURE), or -1. */
int x3_pageTexture(int page);
/* Copies a page whole into another. */
void x3_pageCopy(int fromPage, int toPage);
/* Box-downsamples a full-resolution page into a 1x native-resolution scratch page. */
void x3_pageDownsample(int fromPage, int toPage);
/* Whether a page has been the target of draws or a copy in the frame being built. */
int x3_pageDrawnThisFrame(int page);
/* Marks the work page as holding glow drawn in the frame being built (not water reflections). */
void x3_pageMarkGlowDrawn(void);
/* Whether glow has been drawn into the work page in the frame being built. */
int x3_pageGlowDrawnThisFrame(void);
/* Makes the frame the target again. */
void x3_pageDone(void);
/* The end of the screen effects of a frame: the frame is the target again and the picture is kept
 * as the page of the frame before for the next logic frame while an effect reads that page. The
 * render step calls it once a frame after the last effect (xglRenderMove). */
void x3_pageKeepLast(void);
/* A vertex at x, y (sixteenths of a pixel, the drawing origin taken away) with a texture place u, v
 * in sixteenths of a texel of a page texel_width texels wide (512, or 640 for the scaled mode's
 * display page). */
void x3_pageVertex(Zr2dVertex *vertex, int x, int y, uint32_t z, uint32_t rgba, int u, int v, int texel_width);
/* The anchor x3_pageState gives: ZR_ANCHOR_FILL, or another while a caller asks for it. */
void x3_pageAnchorSet(int anchor);
/* On (1) the vertices of the draws that follow are also enlarged downwards and upwards about the
 * middle of a wider picture, as much as ZR_ANCHOR_FILL enlarges them across, together with where
 * they read their page: the shapes of a draw over the whole screen (a ring, a ripple) stay round. */
void x3_pageRoundSet(int round);
/* A state for the effects: placed over the whole picture (ZR_ANCHOR_FILL unless x3_pageAnchorSet
 * asked for another), depth not written, colours in the original's whole levels, areas scaled with
 * the internal resolution, and with slot >= 0 the capture slot as a texture modulated by the vertex
 * colour, clamped at its edges. */
void x3_pageState(ZrState *state, int slot, int textureAlpha, int linear);
/* The state of a draw from one page into another: makes target the target and texture (-1 for
 * none) the texture as x3_pageState gives it. Returns 0 when it cannot be drawn: no frame, a target
 * that cannot be drawn into, or a texture page that cannot be read. The caller adds the blend, the
 * tests and the masks of the draw. */
int x3_pageDrawState(ZrState *state, int target, int texture, int textureAlpha, int linear);
/* One sprite in a state: corners in sixteenths of a pixel (the drawing origin taken away), texture
 * places in sixteenths of a texel of a page texel_width texels wide, the colour and depth of both
 * corners. Nothing without a frame. */
void x3_pageSprite(const ZrState *state, int x0, int y0, int x1, int y1, int u0, int v0, int u1, int v1, uint32_t z,
                   uint32_t rgba, int texel_width);

/* The state of one draw of the screen effects as the original's registers gave it: the target and
 * texture pages, the blend, the tests, the masks, the scissor and the region clamp. The effects fill
 * it whole for each draw, since every register the original left set by an earlier packet has to be
 * named here. */
typedef struct X3PageDraw {
    int target;          /* X3_PAGE_ */
    int texture;         /* X3_PAGE_, -1 for none */
    int textureAlpha;    /* the texel alpha takes part */
    int linear;          /* bilinear sampling */
    int texelWidth;      /* the texture page's width in texels: 512, or 640 for the scaled display page */
    int blend[4];        /* the selectors A, B, C, D of (A - B) * C + D, as x3_draw_blend takes them */
    int fixedAlpha;      /* the constant of the blend */
    int colorScale;      /* the vertex colour scaled by it over 128: the blend Cs * FIX, drawn without blending */
    uint32_t test;       /* the original's test word */
    int fba;             /* the top alpha bit forced on drawn pixels: the mask set */
    int colorMask;       /* ZR_WRITE_ */
    int maskWrite;       /* ZR_MASK_ when fba is 0 */
    int scissorOn;
    int scissor[4];      /* x0, x1, y0, y1 inclusive, in pixels */
    int clampOn;
    int clamp[4];           /* the texels the region clamp keeps: u min, u max, v min, v max */
    uint8_t lumaWeights[3]; /* when non-zero, sampled RGB becomes (R * w0 + G * w1 + B * w2) / 128 on all three channels */
} X3PageDraw;

/* A draw from texture (-1 for none) into target with no blend, no tests, everything written. */
void x3_pageDrawValues(X3PageDraw *draw, int target, int texture, int textureAlpha, int linear);
/* The blend (A - B) * C + D with the constant fix. Cs * FIX (A the source, B and D zero, C the
 * constant) is drawn without blending, the vertex colour scaled by FIX. */
void x3_pageDrawBlend(X3PageDraw *draw, int a, int b, int c, int d, int fix);
/* The blend of the original's eight blend modes (0 normal, 1 add, 2 subtract, 3 copy, each by the
 * constant, then 4 to 7 the same by the destination alpha) with the constant fix. */
void x3_pageDrawBlendMode(X3PageDraw *draw, int mode, int fix);
/* The scissor, inclusive, in pixels. */
void x3_pageDrawScissor(X3PageDraw *draw, int x0, int x1, int y0, int y1);
/* The region clamp: texels outside u min..u max and v min..v max read as the nearest edge texel. */
void x3_pageDrawClamp(X3PageDraw *draw, int umin, int umax, int vmin, int vmax);
/* The state of a draw with its target made current. Returns 0 when it cannot be drawn. */
int x3_pageDrawBegin(const X3PageDraw *draw, ZrState *state);
/* One sprite. Corners are the original's vertex words (sixteenths of a pixel with the drawing origin
 * added, X3_DRAW_X takes it away), texture places sixteenths of a texel. A region clamp is drawn as
 * up to nine pieces: the part whose texture place lies inside the region, and the parts beyond it
 * with the edge texel's place. */
void x3_pageDrawSprite(const X3PageDraw *draw, int x0, int y0, int x1, int y1, int u0, int v0, int u1, int v1,
                       uint32_t z, uint32_t rgba);
/* One sprite without texture, corners as vertex words. With the forced top alpha bit the alpha
 * written has its top bit set, as the original wrote it. */
void x3_pageDrawFill(const X3PageDraw *draw, int x0, int y0, int x1, int y1, uint32_t z, uint32_t rgba);
/* A list of primitives (X3_DRAW_ kinds) whose vertices are in the units of x3_draw.h (the origin
 * taken away), in the state of draw. The region clamp is not applied to them. */
void x3_pageDrawPrimitives(const X3PageDraw *draw, int kind, const X3DrawVertex *vertices, int count);
/* Same as x3_pageDrawPrimitives, using a state already initialised by x3_pageDrawBegin (no re-capture). */
void x3_pageDrawPrimitivesState(const X3PageDraw *draw, const ZrState *state, int kind, const X3DrawVertex *vertices,
                                int count);

#endif
