#include "common.h"
#include <math.h>
#include <string.h>
#include "shared.h"
#include "main/Packet.h"
#include "main/gifState.h"
#include "main/xgl_render.h"
#include "main/gs_packet_setup.h"
#include "main/xgl_thread.h"
#include "main/xgl_2.h"
#include "main/filter.h"
#include "engine/zgs_console_float.h"
#include "x3_draw.h"
#include "x3_frame.h"
#include "x3_freecam.h"
#include "x3_gs_page.h"
#include "x3_page.h"
#include "zohar/zdbg_freecam.h"
#include "zohar/zr.h"

/* GS register numbers of the queue of drawing registers (x3_gifStateAddReg), which other files still fill. */
#define GS_PRIM 0x00
#define GS_TEX0_1 0x06
#define GS_TEX1_1 0x14
#define GS_TEXFLUSH 0x3F
#define GS_SCISSOR_1 0x40
#define GS_ALPHA_1 0x42
#define GS_TEST_1 0x47
#define GS_FBA_1 0x4A
#define GS_FRAME_1 0x4C
#define GS_ZBUF_1 0x4E
#define REG_SET_SCISSOR(x0, x1, y0, y1) ((u64)(x0) | ((u64)(x1) << 16) | ((u64)(y0) << 32) | ((u64)(y1) << 48))
#define REG_SET_ALPHA(a, b, c, d, fix)                                                                                 \
    ((u64)(a) | ((u64)(b) << 2) | ((u64)(c) << 4) | ((u64)(d) << 6) | ((u64)(fix) << 32))
#define REG_SET_ZBUF(zbp, psm, zmsk) ((u64)(zbp) | ((u64)(psm) << 24) | ((u64)(zmsk) << 32))

extern GifStatusBlock x3_gifStatus;
extern XglRenderStateBlock x3_gRenderStateBlock;
void x3_gifStateAddReg(int gifAddress, u64 gifData);
void x3_gifStateReset(void);
void x3_gifStateFlush(void);
unsigned short x3_xglSRand(void);
void x3_assertFailed(const char *message, const char *file, int line);

void x3_gifStateSetupContext(XglPacket *packet, signed char alphaFix);
extern int x3_gifStateOriginX;
extern int x3_gifStateOriginY;

/* The 512x448 frame buffer in pixels. */
#define FX_STATE_WIDTH 512
#define FX_STATE_HEIGHT 448
/* The quarter-size copy of the page: 128x112 pixels. */
#define FX_QUARTER_WIDTH (FX_STATE_WIDTH / 4)
#define FX_QUARTER_HEIGHT (FX_STATE_HEIGHT / 4)

/*
 * PORT: the drawing of the screen modes and the glow.
 *
 * The original built lists of drawing registers in the scratchpad and in a queue and sent them with the frame's packet.
 * Here each step draws at once into the frame being built, on the pages of x3_page.h: the page the frame is drawn into
 * (the original's FX_PAGE_SCREEN, display_buffer_base), the picture of the frame before (flip_base), the work page
 * (work_buffer_base) and the glow's source page (texture_base). The state of each draw (target and texture page, blend
 * selectors and constant, test word, forced top alpha bit, region clamp, scissor) is given whole by the step that
 * draws, from the values of the original's registers at that point of its packet. Positions are the original's
 * (sixteenths of a pixel with the drawing origin added and the pixel centre bias taken away). The draws cover the whole
 * of a wider picture (ZR_ANCHOR_FILL), as the pages do.
 *
 * The vertex list the effects build before they hand it to the draw: as many words as the original's 16 KB staging
 * area holds after its leading tag quadword. Two vertex layouts are used, both in the drawing units of the original:
 * - FX_COLOR_VERTEX_WORDS (12 words): r, g, b, a (0x80 is full intensity). u, v in 1/16 texel and two unused words;
 *   x, y in 1/16 pixel with the drawing origin added less 8 and 9 (the pixel centre bias), z, and one unused word.
 * - FX_UV_VERTEX_WORDS (8 words): the u, v and x, y, z words of the same layout, without the colour.
 */
#define FX_STATE_VERTEX_WORDS ((0x4000 - 0x10) / sizeof(u32))
#define FX_COLOR_VERTEX_WORDS 12
#define FX_UV_VERTEX_WORDS 8
static u32 gifStateVertexWords[FX_STATE_VERTEX_WORDS];

/* Vertices of one list at most: as many as the staging area holds in the smaller layout. */
#define FX_DRAW_VERTEX_MAX ((int)(FX_STATE_VERTEX_WORDS / FX_UV_VERTEX_WORDS))
static Zr2dVertex gifDrawVertices[FX_DRAW_VERTEX_MAX];

/* The state of the draws that follow, as the step that draws sets it. */
static X3PageDraw gifDraw;

/* The vertices of a list in one of the two layouts as vertices of the render services. */
static int gif_draw_convert(const u32 *vertices, int count, int colored) {
    int i;

    if (count > FX_DRAW_VERTEX_MAX) {
        count = FX_DRAW_VERTEX_MAX;
    }
    for (i = 0; i < count; i++) {
        if (colored) {
            const u32 *word = vertices + i * FX_COLOR_VERTEX_WORDS;
            u32 rgba = (word[0] & 0xFF) | ((word[1] & 0xFF) << 8) | ((word[2] & 0xFF) << 16) | ((word[3] & 0xFF) << 24);

            x3_pageVertex(&gifDrawVertices[i], X3_DRAW_X(word[8]), X3_DRAW_Y(word[9]), word[10], rgba, (int)word[4],
                          (int)word[5], FX_STATE_WIDTH);
        } else {
            const u32 *word = vertices + i * FX_UV_VERTEX_WORDS;

            /* The colour last set: 0x80808080 of the setup copy. */
            x3_pageVertex(&gifDrawVertices[i], X3_DRAW_X(word[4]), X3_DRAW_Y(word[5]), word[6], 0x80808080u,
                          (int)word[0], (int)word[1], FX_STATE_WIDTH);
        }
    }
    return count;
}

/* Draws a list as a strip (kind 0), a fan (1) or separate triangles (2) in the state of gifDraw. */
static void gif_draw_list(const u32 *vertices, int count, int colored, int kind) {
    ZrFrame *frame = x3_frame_current();
    ZrState state;

    if (frame == 0 || count < 3 || !x3_pageDrawBegin(&gifDraw, &state)) {
        return;
    }
    count = gif_draw_convert(vertices, count, colored);
    zr_2d_set_state(frame, &state);
    switch (kind) {
    case 0: zr_2d_strip(frame, gifDrawVertices, count); break;
    case 1: zr_2d_fan(frame, gifDrawVertices, count); break;
    default: zr_2d_triangles(frame, gifDrawVertices, count - count % 3); break;
    }
}

/* A textured, Gouraud shaded triangle strip of count vertices with their own colours, in the effect's state. */
static void gif_state_emit_color_uv_strip(const u32 *vertices, int count) {
    gif_draw_list(vertices, count, 1, 0);
}

/* A textured triangle fan of count vertices in the colour 0x80808080, in the effect's state. */
static void gif_state_emit_uv_fan(const u32 *vertices, int count) {
    gif_draw_list(vertices, count, 0, 1);
}

/* A textured triangle strip of count vertices in the colour 0x80808080, in the effect's state. */
static void gif_state_emit_uv_strip(const u32 *vertices, int count) {
    gif_draw_list(vertices, count, 0, 0);
}

#define FX_X(x) ((x3_gifStateOriginX + (x)) * 16 - 8)
#define FX_Y(y) ((x3_gifStateOriginY + (y)) * 16 - 9)
/* The neutral vertex colour (0x80 leaves a texel as it is) and black. */
#define FX_RGBA_NEUTRAL 0x80808080u
#define FX_RGBA_BLACK 0x00000000u
/* The test word "depth test on, always" and "depth test on, greater or equal". */
#define FX_TEST_DEPTH_ALWAYS 0x30000u
#define FX_TEST_DEPTH_GEQUAL 0x50000u

/* Sets up the frame context of the next draw: the source page selected by gifStatus.fbp is copied into the work page,
 * then the blend, clamp, texture and test state of the effect is set with the work page as its texture.
 * PORT: the original's setup packet copied the source page whole into the work page (its depth test passed every
 * pixel short of the farthest depth). The effect is drawn into the frame's page with the work page as its texture
 * (colour only, the vertex alpha), bilinear sampling, the depth test "greater or equal" without depth write, the mask
 * set on the pixels drawn (the original's forced top alpha bit), and the blend of the effect's alpha type with the
 * source alpha (state 1) or the fixed alpha alphaFix. */
void x3_gifStateSetupContext(XglPacket *packet, signed char alphaFix) {
    int sourcePage;

    (void)packet;
    switch (x3_gifStatus.fbp) {
    case 1: sourcePage = X3_PAGE_LAST; break;
    case 0:
    default: sourcePage = X3_PAGE_FRAME; break;
    }
    x3_pageCopy(sourcePage, X3_PAGE_WORK);
    x3_pageDrawValues(&gifDraw, X3_PAGE_FRAME, X3_PAGE_WORK, 0, 1);
    if (x3_gifStatus.state == 1) {
        switch (x3_gifStatus.effectAlphaType) {
        case 1: x3_pageDrawBlend(&gifDraw, 0, 2, 0, 1, 0); break;
        case 2: x3_pageDrawBlend(&gifDraw, 2, 0, 0, 1, 0); break;
        case 0:
        default: x3_pageDrawBlend(&gifDraw, 0, 1, 0, 1, 0); break;
        }
    } else {
        switch (x3_gifStatus.effectAlphaType) {
        case 1: x3_pageDrawBlend(&gifDraw, 0, 2, 2, 1, (u8)alphaFix); break;
        case 2: x3_pageDrawBlend(&gifDraw, 2, 0, 2, 1, (u8)alphaFix); break;
        case 0:
        default: x3_pageDrawBlend(&gifDraw, 0, 1, 2, 1, (u8)alphaFix); break;
        }
    }
    x3_pageDrawClamp(&gifDraw, 0, FX_STATE_WIDTH - 1, 0, FX_STATE_HEIGHT - 1);
    gifDraw.test = FX_TEST_DEPTH_GEQUAL;
    gifDraw.fba = 1;
}

extern int x3_gifStateRingCount;

/* Draws the shown page again as a ring of sprite points around the effect centre, in two passes: the
 * outer points at the radius of modeParams[1], then the second ring at the radius of modeParams[1] plus modeParams[3]
 * with its ratio-scaled start angle. Nothing is drawn while the ratio is 0; then the ratio is lowered by its
 * step. */
void x3_gifStateDrawRing(XglPacket *packet) {
    int trailAlpha;
    int ringAlpha;
    float step;
    float angle = 0.0f;
    float cosine;
    float sine;
    u32 *cursor;
    u32 *ring;
    u32 *first;
    unsigned int i;
    int count;
    int innerCount;
    int sub3;
    int sub2;
    int sub1;
    int x;
    int y;
    int x2;
    int y2;
    int u;
    int v;

    step = zgs_console_div(6.2831855f, x3_gifStateRingCount);
    if (x3_gifStatus.ratio == 0.0f) {
        return;
    }
    if (x3_gifStatus.modeParams[0] == 0) {
        trailAlpha = x3_gifStatus.ratio * x3_gifStatus.effectAlpha;
        ringAlpha = 0;
    } else {
        ringAlpha = x3_gifStatus.ratio * x3_gifStatus.effectAlpha;
        trailAlpha = 0;
    }
    x3_gifStatus.ratio -= x3_gifStatus.ratioStep;
    sub1 = x3_gifStatus.modeParams[1];
    sub2 = x3_gifStatus.modeParams[2];
    sub3 = x3_gifStatus.modeParams[3];
    if (x3_gifStatus.ratio < 0.0f) {
        x3_gifStatus.ratio = 0.0f;
    }
    x3_gifStateSetupContext(packet, 0);

    /* The outer ring: per step one point at the radius sub1 and one at sub1 + sub2 pulled in by the blur. */
    count = 0;
    cursor = gifStateVertexWords;
    angle = 0.0f;
    for (i = 0; i < 2 * x3_gifStateRingCount; i += 2) {
        cosine = cosf(angle);
        sine = sinf(angle);
        x = cosine * sub1 + x3_gifStatus.centerX;
        y = sine * sub1 + x3_gifStatus.centerY;
        x2 = cosine * (sub1 + sub2) + x3_gifStatus.centerX;
        y2 = sine * (sub1 + sub2) + x3_gifStatus.centerY;
        angle += step;
        x = x < 0 ? 0 : x;
        y = y < 0 ? 0 : y;
        x = x >= FX_STATE_WIDTH ? FX_STATE_WIDTH - 1 : x;
        y = y >= FX_STATE_HEIGHT ? FX_STATE_HEIGHT - 1 : y;
        cursor[0] = 0x80;
        cursor[1] = 0x80;
        cursor[2] = 0x80;
        cursor[3] = ringAlpha;
        cursor[6] = 0;
        cursor[7] = 0;
        cursor[4] = x << 4;
        cursor[5] = y << 4;
        cursor[8] = FX_X(x);
        cursor[9] = FX_Y(y);
        cursor[10] = x3_gifStatus.depth;
        cursor[11] = 0;
        cursor += FX_COLOR_VERTEX_WORDS;

        cursor[0] = 0x80;
        cursor[1] = 0x80;
        cursor[2] = 0x80;
        cursor[3] = trailAlpha;
        cosine *= x3_gifStatus.blur;
        u = x2 - (int)cosine;
        v = y2 - (int)(sine * x3_gifStatus.blur);
        v = v < 0 ? 0 : v;
        u = u < 0 ? 0 : u;
        v = v >= FX_STATE_HEIGHT ? FX_STATE_HEIGHT - 1 : v;
        u = u >= FX_STATE_WIDTH ? FX_STATE_WIDTH - 1 : u;
        cursor[6] = 0;
        cursor[7] = 0;
        cursor[5] = v << 4;
        cursor[4] = u << 4;
        cursor[8] = FX_X(x2);
        cursor[9] = FX_Y(y2);
        cursor[10] = x3_gifStatus.depth;
        cursor[11] = 0;
        cursor += FX_COLOR_VERTEX_WORDS;
        count += 2;
    }
    count += 2;
    i = 0;
    innerCount = 0;
    /* Close the strip: the first two points again. */
    first = gifStateVertexWords;
    memcpy(cursor, first, FX_COLOR_VERTEX_WORDS * sizeof(u32));
    cursor += FX_COLOR_VERTEX_WORDS;
    first += FX_COLOR_VERTEX_WORDS;
    memcpy(cursor, first, FX_COLOR_VERTEX_WORDS * sizeof(u32));
    gif_state_emit_color_uv_strip(gifStateVertexWords, count);

    ring = gifStateVertexWords;
    /* Move each outer point onto its inner neighbour. */
    for (; i < 2 * x3_gifStateRingCount + 2; i += 2) {
        memcpy(ring, ring + FX_COLOR_VERTEX_WORDS, FX_COLOR_VERTEX_WORDS * sizeof(u32));
        ring += 2 * FX_COLOR_VERTEX_WORDS;
    }

    /* The inner ring: the outer points again at the radius sub1 + sub3, from the ratio-scaled start angle. */
    angle = step * x3_gifStatus.ratio;
    ring = gifStateVertexWords;
    for (i = 0; i < 2 * x3_gifStateRingCount; i += 2) {
        int innerX;
        int innerY;

        ring += FX_COLOR_VERTEX_WORDS;
        cosine = cosf(angle);
        sine = sinf(angle);
        cosine *= sub1 + sub3;
        cosine += x3_gifStatus.centerX;
        innerY = sine * (sub1 + sub3) + x3_gifStatus.centerY;
        innerX = cosine;
        angle += step;
        innerY = innerY < 0 ? 0 : innerY;
        innerX = innerX < 0 ? 0 : innerX;
        innerX = innerX >= FX_STATE_WIDTH ? FX_STATE_WIDTH - 1 : innerX;
        innerY = innerY >= FX_STATE_HEIGHT ? FX_STATE_HEIGHT - 1 : innerY;
        ring[3] = ringAlpha;
        ring[5] = innerY << 4;
        ring[4] = innerX << 4;
        ring[8] = FX_X(innerX);
        ring[9] = FX_Y(innerY);
        ring[10] = x3_gifStatus.depth;
        ring += FX_COLOR_VERTEX_WORDS;
        innerCount += 2;
    }
    innerCount += 2;
    first = gifStateVertexWords;
    memcpy(ring, first, FX_COLOR_VERTEX_WORDS * sizeof(u32));
    ring += FX_COLOR_VERTEX_WORDS;
    first += FX_COLOR_VERTEX_WORDS;
    memcpy(ring, first, FX_COLOR_VERTEX_WORDS * sizeof(u32));
    gif_state_emit_color_uv_strip(gifStateVertexWords, innerCount);
}

/* The smallest texture scale of the blur, 0.9 of the ratio. */
extern f32 x3_gifBlurMinScale;
/* The texture scale of each edge point of the blur fan. */
static f32 gifBlurScales[512];

/* The edge points are this far apart at least. */
#define FX_BLUR_MIN_STEP 4

/* Draws the shown page again as a triangle fan from the effect centre to points around the screen edge, every
 * modeParams[0] pixels. Each edge point samples the texture at a random scale between 0.9 and 1.0 of the ratio
 * towards the centre, so the picture blurs radially. Nothing is drawn while the ratio is 0. */
void x3_gifStateDrawRadialBlur(XglPacket *packet) {
    u32 *cursor;
    u32 *first;
    int k;
    int count;
    int step;
    int pos;
    float scale = 0.0f;

    if (x3_gifStatus.ratio == scale) {
        return;
    }
    x3_gifBlurMinScale = x3_gifStatus.ratio * 0.9f;
    for (pos = 0; pos < 512; pos++) {
        gifBlurScales[pos] = (x3_xglSRand() % 10U) * 0.01f + x3_gifBlurMinScale;
    }
    k = 0;
    count = 1;
    pos = 0;
    x3_gifStateSetupContext(packet, (int)(x3_gifStatus.effectAlpha * x3_gifStatus.ratio));
    step = x3_gifStatus.modeParams[0];
    if (step < FX_BLUR_MIN_STEP) {
        step = FX_BLUR_MIN_STEP;
    }
    cursor = &gifStateVertexWords[0];
    cursor[0] = x3_gifStatus.centerX << 4;
    cursor[1] = x3_gifStatus.centerY << 4;
    cursor[2] = 0;
    cursor[3] = 0;
    cursor[4] = ((x3_gifStateOriginX + x3_gifStatus.centerX) << 4) - 8;
    cursor[5] = ((x3_gifStateOriginY + x3_gifStatus.centerY) << 4) - 9;
    cursor[6] = x3_gifStatus.depth;
    cursor[7] = 0;
    cursor = &gifStateVertexWords[FX_UV_VERTEX_WORDS];
    do {
        scale = gifBlurScales[k++];
        cursor[0] = zgs_console_to_uint((x3_gifStatus.centerX + (pos - x3_gifStatus.centerX) * scale) * 16.0f);
        cursor[1] = zgs_console_to_uint((x3_gifStatus.centerY + (0 - x3_gifStatus.centerY) * scale) * 16.0f);
        cursor[2] = 0;
        cursor[3] = 0;
        count++;
        cursor[4] = ((x3_gifStateOriginX + pos) << 4) - 8;
        pos += step;
        cursor[5] = ((x3_gifStateOriginY + 0) << 4) - 9;
        cursor[6] = x3_gifStatus.depth;
        cursor[7] = 0;
        cursor += FX_UV_VERTEX_WORDS;
    } while (pos < FX_STATE_WIDTH);
    for (pos = 0; pos < FX_STATE_HEIGHT; pos += step) {
        scale = gifBlurScales[k++];
        cursor[0] =
            zgs_console_to_uint((x3_gifStatus.centerX + ((FX_STATE_WIDTH - 1) - x3_gifStatus.centerX) * scale) * 16.0f);
        cursor[1] = zgs_console_to_uint((x3_gifStatus.centerY + (pos - x3_gifStatus.centerY) * scale) * 16.0f);
        cursor[2] = 0;
        cursor[3] = 0;
        count++;
        cursor[4] = ((x3_gifStateOriginX + (FX_STATE_WIDTH - 1)) << 4) - 8;
        cursor[5] = ((x3_gifStateOriginY + pos) << 4) - 9;
        cursor[6] = x3_gifStatus.depth;
        cursor[7] = 0;
        cursor += FX_UV_VERTEX_WORDS;
    }
    for (pos = FX_STATE_WIDTH - 1; pos >= 0; pos -= step) {
        scale = gifBlurScales[k++];
        cursor[0] = zgs_console_to_uint((x3_gifStatus.centerX + (pos - x3_gifStatus.centerX) * scale) * 16.0f);
        cursor[1] = zgs_console_to_uint(
            (x3_gifStatus.centerY + ((FX_STATE_HEIGHT - 1) - x3_gifStatus.centerY) * scale) * 16.0f);
        cursor[2] = 0;
        cursor[3] = 0;
        count++;
        cursor[4] = ((x3_gifStateOriginX + pos) << 4) - 8;
        cursor[5] = ((x3_gifStateOriginY + (FX_STATE_HEIGHT - 1)) << 4) - 9;
        cursor[6] = x3_gifStatus.depth;
        cursor[7] = 0;
        cursor += FX_UV_VERTEX_WORDS;
    }
    for (pos = FX_STATE_HEIGHT - 1; pos >= 0; pos -= step) {
        scale = gifBlurScales[k++];
        cursor[0] = zgs_console_to_uint((x3_gifStatus.centerX + (0 - x3_gifStatus.centerX) * scale) * 16.0f);
        cursor[1] = zgs_console_to_uint((x3_gifStatus.centerY + (pos - x3_gifStatus.centerY) * scale) * 16.0f);
        cursor[2] = 0;
        cursor[3] = 0;
        count++;
        cursor[4] = ((x3_gifStateOriginX + 0) << 4) - 8;
        cursor[5] = ((x3_gifStateOriginY + pos) << 4) - 9;
        cursor[6] = x3_gifStatus.depth;
        cursor[7] = 0;
        cursor += FX_UV_VERTEX_WORDS;
    }
    count++;
    /* The fan closes on its first edge point: vertex 1 goes once more to the end. */
    first = &gifStateVertexWords[FX_UV_VERTEX_WORDS];
    memcpy(cursor, first, FX_UV_VERTEX_WORDS * sizeof(u32));
    gif_state_emit_uv_fan(gifStateVertexWords, count);
    x3_gifStatus.ratio -= x3_gifStatus.ratioStep;
    if (x3_gifStatus.ratio < 0.0f) {
        x3_gifStatus.ratio = 0.0f;
    }
}

XglCamera *x3_xglStudioSelectGetActiveCamera(int studio_index);
void x3_tiVu0LoadIdentityMatrix(void);
void x3_xglCurMulRotateX(float angle);
void x3_xglCurMulRotateY(float angle);
void x3_xglCurMulRotateZ(float angle);
void x3_xglCurMatrixGet(Matrix4 matrix);
void x3_xglMatrixInverse(Matrix *destination, Matrix *source);
void x3_xglVectorScale(Vector4 *destination, const Vector4 *source, float scale);
void x3_xglVectorMulMat(Vector4 *destination, Matrix4 matrix, const Vector4 *vector);

/* Draws the shown page again as a 512x448 sprite, offset on the screen by the blur direction turned into
 * the active camera's view and scaled by the blur amount, with the effect alpha faded by the ratio. Then
 * lowers the ratio by its step while the decrease gate is 0. Nothing is drawn once the ratio is down to 0. */
void x3_gifStateDrawCameraQuad(XglPacket *packet) {
    Vector4 scaled;
    Vector4 offset;
    Matrix matrix;
    int corners[4][2];
    XglCamera *camera = x3_xglStudioSelectGetActiveCamera(0);
    u32 *cursor;
    int x;
    int y;

    if (x3_gifStatus.ratio <= 0.0f) {
        return;
    }
    x3_tiVu0LoadIdentityMatrix();
    x3_xglCurMulRotateY(camera->travel.rotation.y);
    x3_xglCurMulRotateX(camera->travel.rotation.x);
    x3_xglCurMulRotateZ(camera->travel.rotation.z);
    x3_xglCurMatrixGet(matrix.rows);
    x3_xglMatrixInverse(&matrix, &matrix);
    x3_xglVectorScale(&scaled, &x3_gifStatus.blurDirection, x3_gifStatus.blur);
    x3_xglVectorMulMat(&offset, matrix.rows, &scaled);
    x = -offset.x;
    y = offset.y;
    corners[0][0] = x;
    corners[0][1] = y;
    corners[1][0] = x;
    corners[1][1] = y;
    corners[2][0] = x;
    corners[2][1] = y;
    corners[3][0] = x;
    corners[3][1] = y;
    x3_gifStateSetupContext(packet, (int)(x3_gifStatus.ratio * x3_gifStatus.effectAlpha));
    cursor = &gifStateVertexWords[0 * FX_UV_VERTEX_WORDS];
    cursor[0] = 0;
    cursor[1] = 0;
    cursor[2] = 0;
    cursor[3] = 0;
    cursor[4] = ((x3_gifStateOriginX + corners[0][0]) << 4) - 8;
    cursor[5] = ((x3_gifStateOriginY + corners[0][1]) << 4) - 9;
    cursor[6] = x3_gifStatus.depth;
    cursor[7] = 0;
    cursor = &gifStateVertexWords[1 * FX_UV_VERTEX_WORDS];
    cursor[0] = (FX_STATE_WIDTH - 1) << 4;
    cursor[1] = 0;
    cursor[2] = 0;
    cursor[3] = 0;
    cursor[4] = ((x3_gifStateOriginX + corners[1][0] + (FX_STATE_WIDTH - 1)) << 4) - 8;
    cursor[5] = ((x3_gifStateOriginY + corners[1][1]) << 4) - 9;
    cursor[6] = x3_gifStatus.depth;
    cursor[7] = 0;
    cursor = &gifStateVertexWords[2 * FX_UV_VERTEX_WORDS];
    cursor[0] = 0;
    cursor[1] = (FX_STATE_HEIGHT - 1) << 4;
    cursor[2] = 0;
    cursor[3] = 0;
    cursor[4] = ((x3_gifStateOriginX + corners[2][0]) << 4) - 8;
    cursor[5] = ((x3_gifStateOriginY + corners[2][1] + (FX_STATE_HEIGHT - 1)) << 4) - 9;
    cursor[6] = x3_gifStatus.depth;
    cursor[7] = 0;
    cursor = &gifStateVertexWords[3 * FX_UV_VERTEX_WORDS];
    cursor[0] = (FX_STATE_WIDTH - 1) << 4;
    cursor[1] = (FX_STATE_HEIGHT - 1) << 4;
    cursor[2] = 0;
    cursor[3] = 0;
    cursor[4] = ((x3_gifStateOriginX + corners[3][0] + (FX_STATE_WIDTH - 1)) << 4) - 8;
    cursor[5] = ((x3_gifStateOriginY + corners[3][1] + (FX_STATE_HEIGHT - 1)) << 4) - 9;
    cursor[6] = x3_gifStatus.depth;
    cursor[7] = 0;
    gif_state_emit_uv_strip(gifStateVertexWords, 4);
    if (x3_gifStatus.decreaseGate == 0) {
        x3_gifStatus.ratio -= x3_gifStatus.ratioStep;
    }
}

/* Spacing of the jitter grid in pixels. */
extern int x3_gifStateGridStep;

/* Draws the shown page as a grid of vertices whose texture coordinates are shifted by a random amount scaled by
 * the ratio (never on the left column or the top row): the first pass builds a strip of the first two rows,
 * every later row copies the lower vertex of the strip above and adds a new one, each strip drawn on its own.
 * The ratio is then lowered by its step and clamped at 0. */
void x3_gifStateDrawJitterGrid(XglPacket *packet) {
    u32 *cursor;
    int x;
    int y;
    int count = 0;
    int jitter;
    int leftColumn;

    if (x3_gifStatus.ratio != 0.0f) {
        y = 0;
        x = y;
        count = x;
        cursor = gifStateVertexWords;
        x3_gifStateSetupContext(packet, (int)(x3_gifStatus.effectAlpha * x3_gifStatus.ratio));
        if (x3_gifStatus.blur == 0) {
            x3_gifStatus.blur = 1;
        }
        do {
            if (x == 0) {
                jitter = 0;
            } else {
                jitter = (int)((float)(x3_xglSRand() % x3_gifStatus.blur) * x3_gifStatus.ratio);
            }
            cursor[0] = (x + jitter) << 4;
            cursor[1] = y << 4;
            cursor[2] = 0;
            cursor[3] = 0;
            cursor[4] = ((x3_gifStateOriginX + x) << 4) - 8;
            cursor[5] = ((x3_gifStateOriginY + y) << 4) - 9;
            cursor[6] = x3_gifStatus.depth;
            cursor[7] = 0;
            count++;
            cursor += FX_UV_VERTEX_WORDS;
            y += x3_gifStateGridStep;
            leftColumn = x == 0;
            if (leftColumn) {
                jitter = x;
            } else {
                jitter = (int)((float)(x3_xglSRand() % x3_gifStatus.blur) * x3_gifStatus.ratio);
            }
            cursor[0] = (x + jitter) << 4;
            cursor[1] = y << 4;
            cursor[2] = 0;
            cursor[3] = 0;
            cursor[4] = ((x3_gifStateOriginX + x) << 4) - 8;
            cursor[5] = ((x3_gifStateOriginY + y) << 4) - 9;
            cursor[6] = x3_gifStatus.depth;
            cursor[7] = 0;
            count++;
            cursor += FX_UV_VERTEX_WORDS;
            y -= x3_gifStateGridStep;
            x += x3_gifStateGridStep;
        } while (x < FX_STATE_WIDTH);
        gif_state_emit_uv_strip(gifStateVertexWords, count);

        for (y += x3_gifStateGridStep; y < FX_STATE_HEIGHT; y += x3_gifStateGridStep) {
            x = 0;
            count = 0;
            cursor = gifStateVertexWords;
            do {
                memcpy(cursor, cursor + FX_UV_VERTEX_WORDS, FX_UV_VERTEX_WORDS * sizeof(u32));
                count++;
                cursor += FX_UV_VERTEX_WORDS;
                y += x3_gifStateGridStep;
                if (x == 0) {
                    jitter = 0;
                } else {
                    jitter = (int)((float)(x3_xglSRand() % x3_gifStatus.blur) * x3_gifStatus.ratio);
                }
                cursor[0] = (x + jitter) << 4;
                if (y == 0) {
                    jitter = 0;
                } else {
                    jitter = (int)((float)(x3_xglSRand() % x3_gifStatus.blur) * x3_gifStatus.ratio);
                }
                cursor[1] = (y + jitter) << 4;
                cursor[2] = 0;
                cursor[3] = 0;
                cursor[4] = ((x3_gifStateOriginX + x) << 4) - 8;
                cursor[5] = ((x3_gifStateOriginY + y) << 4) - 9;
                cursor[6] = x3_gifStatus.depth;
                cursor[7] = 0;
                count++;
                cursor += FX_UV_VERTEX_WORDS;
                x += x3_gifStateGridStep;
                y -= x3_gifStateGridStep;
            } while (x < FX_STATE_WIDTH);
            gif_state_emit_uv_strip(gifStateVertexWords, count);
        }
        x3_gifStatus.ratio -= x3_gifStatus.ratioStep;
        if (x3_gifStatus.ratio < 0.0f) {
            x3_gifStatus.ratio = 0.0f;
        }
    }
}

/* Draws the shown page again as a 512x448 sprite whose corners move by the mode offsets scaled by
 * the ratio, with the effect alpha faded by the ratio. Then lowers the ratio by its step. Nothing is
 * drawn once the ratio is down to 0. */
void x3_gifStateDrawFadeQuad(XglPacket *packet) {
    u32 *cursor;
    int count;

    if (x3_gifStatus.ratio <= 0.0f) {
        return;
    }
    x3_gifStateSetupContext(packet, (int)(x3_gifStatus.ratio * x3_gifStatus.effectAlpha));
    cursor = gifStateVertexWords;
    count = 0;
    cursor[0] = 0;
    cursor[1] = 0;
    cursor[2] = 0;
    cursor[3] = 0;
    cursor[4] =
        zgs_console_to_uint((x3_gifStateOriginX + x3_gifStatus.modeParams[0] * x3_gifStatus.ratio) * 16.0f - 8.0f);
    cursor[5] =
        zgs_console_to_uint((x3_gifStateOriginY + x3_gifStatus.modeParams[1] * x3_gifStatus.ratio) * 16.0f - 9.0f);
    cursor[6] = x3_gifStatus.depth;
    cursor[7] = 0;
    cursor += FX_UV_VERTEX_WORDS;
    count++;
    cursor[0] = (FX_STATE_WIDTH - 1) << 4;
    cursor[1] = 0;
    cursor[2] = 0;
    cursor[3] = 0;
    cursor[4] = zgs_console_to_uint(
        (x3_gifStateOriginX + (FX_STATE_WIDTH - 1) + x3_gifStatus.modeParams[0] * x3_gifStatus.ratio) * 16.0f - 8.0f);
    cursor[5] =
        zgs_console_to_uint((x3_gifStateOriginY + x3_gifStatus.modeParams[1] * x3_gifStatus.ratio) * 16.0f - 9.0f);
    cursor[6] = x3_gifStatus.depth;
    cursor[7] = 0;
    cursor += FX_UV_VERTEX_WORDS;
    count++;
    cursor[0] = 0;
    cursor[1] = (FX_STATE_HEIGHT - 1) << 4;
    cursor[2] = 0;
    cursor[3] = 0;
    cursor[4] =
        zgs_console_to_uint((x3_gifStateOriginX + x3_gifStatus.modeParams[2] * x3_gifStatus.ratio) * 16.0f - 8.0f);
    cursor[5] = zgs_console_to_uint(
        (x3_gifStateOriginY + (FX_STATE_HEIGHT - 1) + x3_gifStatus.modeParams[3] * x3_gifStatus.ratio) * 16.0f - 9.0f);
    cursor[6] = x3_gifStatus.depth;
    cursor[7] = 0;
    cursor += FX_UV_VERTEX_WORDS;
    count++;
    cursor[0] = (FX_STATE_WIDTH - 1) << 4;
    cursor[1] = (FX_STATE_HEIGHT - 1) << 4;
    cursor[2] = 0;
    cursor[3] = 0;
    cursor[4] = zgs_console_to_uint(
        (x3_gifStateOriginX + (FX_STATE_WIDTH - 1) + x3_gifStatus.modeParams[2] * x3_gifStatus.ratio) * 16.0f - 8.0f);
    cursor[5] = zgs_console_to_uint(
        (x3_gifStateOriginY + (FX_STATE_HEIGHT - 1) + x3_gifStatus.modeParams[3] * x3_gifStatus.ratio) * 16.0f - 9.0f);
    cursor[6] = x3_gifStatus.depth;
    cursor[7] = 0;
    count++;
    gif_state_emit_uv_strip(gifStateVertexWords, count);
    x3_gifStatus.ratio -= x3_gifStatus.ratioStep;
}

void x3_gifStateDrawNone(XglPacket *packet) {}

/* Three small-data words the timing setters below write: the echo pattern (switch of gifStateDrawEchoBlur), the
 * numerator of its alpha (alpha = gifStateEchoAlphaBase / gifStateEchoPassCount) and the pass count. */
extern int x3_gifStateEchoPattern;
extern int x3_gifStateEchoAlphaBase;
extern int x3_gifStateEchoPassCount;

/* Restores the echo timings to their defaults: pattern 0, alpha base 90, pass count 6. */
void x3_gifStateResetTimings(void) {
    x3_gifStateEchoAlphaBase = 90;
    x3_gifStateEchoPassCount = 6;
    x3_gifStateEchoPattern = 0;
}

/* Sets the echo pattern and alpha base. a pass count of zero or less becomes 1. */
void x3_gifStateSetTimings(int echoPattern, int echoAlphaBase, int echoPassCount) {
    x3_gifStateEchoPattern = echoPattern;
    x3_gifStateEchoAlphaBase = echoAlphaBase;
    if (echoPassCount <= 0) {
        x3_gifStateEchoPassCount = 1;
    } else {
        x3_gifStateEchoPassCount = echoPassCount;
    }
}

/* Active scratch pages for the echo blur ping-pong: X3_PAGE_WORK / X3_PAGE_TEXTURE at 1x native
 * resolution, or the dedicated 1x-resolution scratch pages when internal resolution scale > 1x so
 * the 256->128->85->64 pyramid blurs at the original PS2 texel density. */
static int gifEchoWorkPage = X3_PAGE_WORK;
static int gifEchoTexPage = X3_PAGE_TEXTURE;

/* The state the echo blur's draws share: depth test "always" without depth write, and RGB-only writes
 * (the original's FRAME fbmsk = 0xFF000000 kept destination alpha and the DATE mask untouched despite FBA = 1). */
static void gif_echo_values(int target, int texture) {
    x3_pageDrawValues(&gifDraw, target, texture, 1, 1);
    gifDraw.test = FX_TEST_DEPTH_ALWAYS;
    gifDraw.colorMask = ZR_WRITE_RGB;
    gifDraw.fba = 0;
}

/* The shown page as one quad: the width x height window at (100, 100) of the work page, moved by the offset, reduced
 * into the 128 x 112 corner of the glow's source page and added there, Cs * alpha + Cd, the window's texels held by
 * the region clamp. */
void x3_gifStateDrawQuad(XglPacket *packet, unsigned int width, unsigned int height, int offsetX, int offsetY,
                         int alpha) {
    (void)packet;
    gif_echo_values(gifEchoTexPage, gifEchoWorkPage);
    x3_pageDrawClamp(&gifDraw, 100, width + 99, 100, height + 99);
    x3_pageDrawBlend(&gifDraw, 0, 2, 2, 1, alpha);
    x3_pageDrawSprite(&gifDraw, FX_X(0), FX_Y(0), FX_X(128), FX_Y(112), offsetX * 16 + 1600, offsetY * 16 + 1600,
                      (width + offsetX) * 16 + 1600, (height + offsetY) * 16 + 1600, 0, FX_RGBA_NEUTRAL);
}

/* The shown page as one quad like gifStateDrawQuad, its texture window one texel wider and the far texel corner moved
 * back by the offset instead of forward. */
void x3_gifStateDrawPageQuadInset(XglPacket *packet, unsigned int width, unsigned int height, int offsetX, int offsetY,
                                  int alpha) {
    (void)packet;
    gif_echo_values(gifEchoTexPage, gifEchoWorkPage);
    x3_pageDrawClamp(&gifDraw, 100, width + 100, 100, height + 100);
    x3_pageDrawBlend(&gifDraw, 0, 2, 2, 1, alpha);
    x3_pageDrawSprite(&gifDraw, FX_X(0), FX_Y(0), FX_X(FX_QUARTER_WIDTH), FX_Y(FX_QUARTER_HEIGHT), offsetX * 16 + 1600,
                      offsetY * 16 + 1600, (width - offsetX) * 16 + 1600, (height - offsetY) * 16 + 1600, 0,
                      FX_RGBA_NEUTRAL);
}

/* Copies the other page back at full size: black border strips below and right of the width x height area, then the
 * 128x112 corner of the glow's source page as one textured sprite into the window at (100, 100) of the work page,
 * without blending. */
void x3_gifStateRestorePageBorder(XglPacket *packet, int width, int height) {
    (void)packet;
    gif_echo_values(gifEchoWorkPage, gifEchoTexPage);
    x3_pageDrawClamp(&gifDraw, 0, FX_QUARTER_WIDTH, 0, FX_QUARTER_HEIGHT);
    x3_pageDrawFill(&gifDraw, FX_X(100), FX_Y(height + 95), FX_X(width + 105), FX_Y(height + 105), 0, FX_RGBA_BLACK);
    x3_pageDrawFill(&gifDraw, FX_X(width + 105), FX_Y(100), FX_X(width + 105), FX_Y(height + 105), 0, FX_RGBA_BLACK);
    x3_pageDrawSprite(&gifDraw, FX_X(100), FX_Y(100), FX_X(width + 100), FX_Y(height + 100), 0, 0,
                      FX_QUARTER_WIDTH * 16, FX_QUARTER_HEIGHT * 16, 0, FX_RGBA_NEUTRAL);
}

/* Two more small-data words of the echo blur: the offset step of one echo pass and the divisor of the darkening alpha
 * (the darkening quad uses 40 / divisor). */
extern int x3_gifStateEchoOffsetStep;
extern int x3_gifStateEchoDarkenDivisor;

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

/* The first steps of both echo blurs: the camera window of the shown page reduced into the corner of the glow's
 * source page (fullWidth x fullHeight), then copied with black border strips into the window at (100, 100) of the
 * work page, and the corner of size darkW x darkH of darkPage filled with black (the original set the blend of its
 * darkening, but drew it without blending). */
static void gif_echo_shrink_window(const XglCamera *camera, int fullWidth, int fullHeight, int darkPage, int darkW,
                                   int darkH) {
    float win[4];

    cameraPageWindow(camera, win);
    gif_echo_values(gifEchoTexPage, gifEchoWorkPage);
    x3_pageDrawSprite(&gifDraw, FX_X(0), FX_Y(0), FX_X(fullWidth), FX_Y(fullHeight), (int)(win[0] * 16.0f),
                      (int)(win[1] * 16.0f), (int)(win[2] * 16.0f), (int)(win[3] * 16.0f), 0, FX_RGBA_NEUTRAL);
    gif_echo_values(gifEchoWorkPage, gifEchoTexPage);
    /* The original takes the echoWidth for both coordinates of these border strips. */
    x3_pageDrawFill(&gifDraw, FX_X(100), FX_Y(fullWidth + 99), FX_X(fullWidth + 101), FX_Y(fullWidth + 101), 0,
                    FX_RGBA_BLACK);
    x3_pageDrawFill(&gifDraw, FX_X(fullWidth + 99), FX_Y(100), FX_X(fullWidth + 101), FX_Y(fullWidth + 101), 0,
                    FX_RGBA_BLACK);
    x3_pageDrawSprite(&gifDraw, FX_X(100), FX_Y(100), FX_X(fullWidth + 100), FX_Y(fullHeight + 100), 0, 0,
                      fullWidth * 16, fullHeight * 16, 0, FX_RGBA_NEUTRAL);
    gif_echo_values(darkPage, -1);
    x3_pageDrawFill(&gifDraw, FX_X(0), FX_Y(0), FX_X(darkW), FX_Y(darkH), 0, FX_RGBA_BLACK);
}

/* The last step of both echo blurs: the 128 x 112 corner of texturePage stretched over the camera window of the shown
 * page and added, Cs * 0x80 + Cd, within the camera window. */
static void gif_echo_add_back(const XglCamera *camera, int texturePage) {
    float win[4];

    cameraPageWindow(camera, win);
    gif_echo_values(X3_PAGE_FRAME, texturePage);
    x3_pageDrawScissor(&gifDraw, (int)win[0], (int)win[2] - 1, (int)win[1], (int)win[3] - 1);
    x3_pageDrawClamp(&gifDraw, 0, FX_QUARTER_WIDTH, 0, FX_QUARTER_HEIGHT);
    x3_pageDrawBlend(&gifDraw, 0, 2, 2, 1, 0x80);
    x3_pageDrawSprite(&gifDraw, FX_X(win[0]), FX_Y(win[1]), FX_X(win[2]), FX_Y(win[3]), 0, 0,
                      FX_QUARTER_WIDTH * 16, FX_QUARTER_HEIGHT * 16, 0, FX_RGBA_NEUTRAL);
    x3_pageDone();
}

/* Echo blur of the camera window: adds the work page (the glowing parts the models drew into it) to the shown page,
 * copies the window shrunk into the corner of the glow's source page, darkens it, then draws the copy over itself in
 * shifted directions per pass with offsets growing every pass (the pattern is picked by gifStateEchoPattern, the pass
 * count is gifStateEchoPassCount), shrinking the copy between passes, and finally stretches the result back over the
 * window. */
void x3_gifStateDrawEchoBlur(XglPacket *packet) {
    int echoAlpha = 15;
    int fullWidth;
    int fullHeight;
    XglCamera *camera = x3_xglStudioSelectGetActiveCamera(0);
    /* One counter (kept as one variable): the strip column of the first copy, then the echo pass number. */
    int stripOrPass;
    int echoWidth;
    int echoHeight;
    float win[4];

    /* PORT: the free camera's switch "no filters" leaves the glow out (x3_freecam.h). */
    if (x3_freecam_draw_switches() & ZDBG_FREECAM_NO_FILTERS) {
        return;
    }
    /* PORT: a work page that no glow pass drew into in this frame holds an older picture or a water
     * reflection, and the glow draws nothing. */
    if (!x3_gsPageGlowDrawnThisFrame() || x3_frame_current() == 0) {
        return;
    }
    cameraPageWindow(camera, win);
    if (x3_gifStateEchoPattern != 0) {
        echoAlpha = x3_gifStateEchoAlphaBase / x3_gifStateEchoPassCount;
    }
    /* The work page added to the shown page within the camera window, nearest sampling. */
    gif_echo_values(X3_PAGE_FRAME, X3_PAGE_WORK);
    gifDraw.linear = 0;
    x3_pageDrawScissor(&gifDraw, (int)win[0], (int)win[2] - 1, (int)win[1], (int)win[3] - 1);
    x3_pageDrawBlend(&gifDraw, 0, 2, 2, 1, 0x80);
    x3_pageDrawSprite(&gifDraw, FX_X(0), (int)FX_Y(win[1]), FX_X(FX_STATE_WIDTH), (int)FX_Y(win[3]), 0,
                      (int)(win[1] * 16.0f), FX_STATE_WIDTH * 16, (int)(win[3] * 16.0f), 0, FX_RGBA_NEUTRAL);
    /* PORT: with video.glow on, the render services spread the work page themselves (zr_frame_glow):
     * a bloom of the same mean as the blurs below, and the light of the glowing parts on the
     * surfaces around them, in place of the blurs. */
    if (x3_frame_current() != 0) {
        int slot = x3_pageTexture(X3_PAGE_WORK);

        if (slot >= 0 && zr_frame_glow(x3_frame_current(), slot)) {
            x3_pageDone();
            return;
        }
    }

    fullWidth = (win[2] - win[0]) / FX_STATE_WIDTH * 256.0f;
    fullHeight = (win[3] - win[1]) * (1.0f / FX_STATE_HEIGHT) * 224.0f;
    /* PORT: at internal resolutions above 1x, run the echo blur ping-pong on 1x-resolution scratch
     * pages (box-downsampled from the high-res work page) so shifted copies blur over the original
     * PS2 texel footprint instead of producing sharp concentric rings and overbright peaks. */
    if (zr_frame_is_scaled(x3_frame_current())) {
        x3_pageDownsample(X3_PAGE_WORK, X3_PAGE_ECHO_WORK);
        gifEchoWorkPage = X3_PAGE_ECHO_WORK;
        gifEchoTexPage = X3_PAGE_ECHO_TEX;
    } else {
        gifEchoWorkPage = X3_PAGE_WORK;
        gifEchoTexPage = X3_PAGE_TEXTURE;
    }
    gif_echo_shrink_window(camera, fullWidth, fullHeight, gifEchoTexPage, 129, 113);

    echoWidth = fullWidth;
    echoHeight = fullHeight;
    switch (x3_gifStateEchoPattern) {
    case 0:
        for (stripOrPass = 1; stripOrPass < 6; stripOrPass++) {
            int passScale = stripOrPass / 2;

            if (passScale == 0) {
                passScale = 1;
            }
            if (stripOrPass >= 3) {
                x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoOffsetStep * passScale, 0, echoAlpha);
                x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoOffsetStep * passScale, 0,
                                    echoAlpha);
                x3_gifStateDrawQuad(packet, echoWidth, echoHeight, 0, x3_gifStateEchoOffsetStep * passScale, echoAlpha);
                x3_gifStateDrawQuad(packet, echoWidth, echoHeight, 0, -x3_gifStateEchoOffsetStep * passScale,
                                    echoAlpha);
            }
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoOffsetStep * passScale,
                                x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoOffsetStep * passScale,
                                x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoOffsetStep * passScale,
                                -x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoOffsetStep * passScale,
                                -x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            echoWidth = fullWidth / stripOrPass;
            if (echoWidth < 64) {
                echoWidth = 64;
            }
            echoHeight = fullHeight / stripOrPass;
            if (echoHeight < 56) {
                echoHeight = 56;
            }
            if (stripOrPass + 1 < 6) {
                x3_gifStateRestorePageBorder(packet, echoWidth, echoHeight);
            }
        }
        break;
    case 1:
        for (stripOrPass = 1; stripOrPass < x3_gifStateEchoPassCount; stripOrPass++) {
            int passScale = stripOrPass / 2;

            if (passScale == 0) {
                passScale = 1;
            }
            if (stripOrPass >= 3) {
                x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoOffsetStep * passScale, 0, echoAlpha);
                x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoOffsetStep * passScale, 0,
                                    echoAlpha);
                x3_gifStateDrawQuad(packet, echoWidth, echoHeight, 0, x3_gifStateEchoOffsetStep * passScale, echoAlpha);
                x3_gifStateDrawQuad(packet, echoWidth, echoHeight, 0, -x3_gifStateEchoOffsetStep * passScale,
                                    echoAlpha);
            }
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoOffsetStep * passScale,
                                x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoOffsetStep * passScale,
                                x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoOffsetStep * passScale,
                                -x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoOffsetStep * passScale,
                                -x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            echoWidth = fullWidth / stripOrPass;
            if (echoWidth < 64) {
                echoWidth = 64;
            }
            echoHeight = fullHeight / stripOrPass;
            if (echoHeight < 56) {
                echoHeight = 56;
            }
            if (stripOrPass + 1 < x3_gifStateEchoPassCount) {
                x3_gifStateRestorePageBorder(packet, echoWidth, echoHeight);
            }
        }
        break;
    case 2:
        for (stripOrPass = 1; stripOrPass < x3_gifStateEchoPassCount; stripOrPass++) {
            int passScale = stripOrPass / 2;

            if (passScale == 0) {
                passScale = 1;
            }
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoOffsetStep * passScale,
                                x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoOffsetStep * passScale,
                                x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoOffsetStep * passScale,
                                -x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoOffsetStep * passScale,
                                -x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            echoWidth = fullWidth / stripOrPass;
            if (echoWidth < 64) {
                echoWidth = 64;
            }
            echoHeight = fullHeight / stripOrPass;
            if (echoHeight < 56) {
                echoHeight = 56;
            }
            if (stripOrPass + 1 < x3_gifStateEchoPassCount) {
                x3_gifStateRestorePageBorder(packet, echoWidth, echoHeight);
            }
        }
        break;
    case 3:
        for (stripOrPass = 1; stripOrPass < x3_gifStateEchoPassCount; stripOrPass++) {
            int passScale = stripOrPass / 2;

            if (passScale == 0) {
                passScale = 1;
            }
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoOffsetStep * passScale, 0, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoOffsetStep * passScale, 0, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoOffsetStep * passScale, 0, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoOffsetStep * passScale, 0, echoAlpha);
            echoWidth = fullWidth / stripOrPass;
            if (echoWidth < 64) {
                echoWidth = 64;
            }
            echoHeight = fullHeight / stripOrPass;
            if (echoHeight < 56) {
                echoHeight = 56;
            }
            if (stripOrPass + 1 < x3_gifStateEchoPassCount) {
                x3_gifStateRestorePageBorder(packet, echoWidth, echoHeight);
            }
        }
        break;
    case 4:
        for (stripOrPass = 1; stripOrPass < x3_gifStateEchoPassCount; stripOrPass++) {
            int passScale = stripOrPass / 2;

            if (passScale == 0) {
                passScale = 1;
            }
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, 0, x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, 0, -x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, 0, x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, 0, -x3_gifStateEchoOffsetStep * passScale, echoAlpha);
            echoWidth = fullWidth / stripOrPass;
            if (echoWidth < 64) {
                echoWidth = 64;
            }
            echoHeight = fullHeight / stripOrPass;
            if (echoHeight < 56) {
                echoHeight = 56;
            }
            if (stripOrPass + 1 < x3_gifStateEchoPassCount) {
                x3_gifStateRestorePageBorder(packet, echoWidth, echoHeight);
            }
        }
        break;
    case 5:
        for (stripOrPass = 1; stripOrPass < x3_gifStateEchoPassCount; stripOrPass++) {
            int passScale = stripOrPass / 2;

            if (passScale == 0) {
                passScale = 1;
            }
            x3_gifStateDrawPageQuadInset(packet, echoWidth, echoHeight, x3_gifStateEchoOffsetStep * passScale,
                                         x3_gifStateEchoOffsetStep * passScale, 2.0f * echoAlpha);
            x3_gifStateDrawPageQuadInset(packet, echoWidth, echoHeight, x3_gifStateEchoOffsetStep * passScale,
                                         x3_gifStateEchoOffsetStep * passScale, 2.0f * echoAlpha);
            echoWidth = fullWidth / stripOrPass;
            if (echoWidth < 128) {
                echoWidth = 128;
            }
            echoHeight = fullHeight / stripOrPass;
            if (echoHeight < 112) {
                echoHeight = 112;
            }
            if (stripOrPass + 1 < x3_gifStateEchoPassCount) {
                x3_gifStateRestorePageBorder(packet, echoWidth, echoHeight);
            }
        }
        break;
    }

    gif_echo_add_back(camera, gifEchoTexPage);
    gifEchoWorkPage = X3_PAGE_WORK;
    gifEchoTexPage = X3_PAGE_TEXTURE;
}

/*
 * A depth of field (not a fade), in five steps: the screen is copied into the work page at half size, the alpha of the
 * screen is cleared at the far depth and set where the scene lies in front of depth = ratio * 0xFFFFFF, the work page
 * is blended back onto the screen where the alpha's top bit is still 0. No caller in this build. PORT: the alpha
 * written and its top bit tested are the mask of the render services: cleared with the alpha, set with the forced top
 * bit, tested by the blend back.
 */
void x3_gifStateDrawDepthFade(XglPacket *packet, float ratio) {
    u32 depth = zgs_console_to_uint(ratio * 16777215.0f);

    (void)packet;
    x3_pageDrawValues(&gifDraw, X3_PAGE_WORK, X3_PAGE_FRAME, 1, 1);
    gifDraw.test = FX_TEST_DEPTH_ALWAYS;
    x3_pageDrawSprite(&gifDraw, FX_X(0), FX_Y(0), FX_X(256), FX_Y(224), 0, 0, FX_STATE_WIDTH << 4, FX_STATE_HEIGHT << 4,
                      0, FX_RGBA_NEUTRAL);

    /* Alpha 0 written over the screen (colour masked), the farthest depth, depth tested "always". */
    x3_pageDrawValues(&gifDraw, X3_PAGE_FRAME, -1, 0, 0);
    gifDraw.test = FX_TEST_DEPTH_ALWAYS;
    gifDraw.colorMask = ZR_WRITE_A;
    gifDraw.maskWrite = ZR_MASK_CLEAR;
    x3_pageDrawFill(&gifDraw, FX_X(0), FX_Y(0), FX_X(FX_STATE_WIDTH), FX_Y(FX_STATE_HEIGHT), 0xFFFFFF, FX_RGBA_BLACK);

    /* Alpha 0xFF with the top bit forced where the scene is nearer than or as near as the depth. */
    x3_pageDrawValues(&gifDraw, X3_PAGE_FRAME, -1, 0, 0);
    gifDraw.test = FX_TEST_DEPTH_GEQUAL;
    gifDraw.colorMask = ZR_WRITE_A;
    gifDraw.fba = 1;
    x3_pageDrawFill(&gifDraw, FX_X(0), FX_Y(0), FX_X(FX_STATE_WIDTH), FX_Y(FX_STATE_HEIGHT), depth, 0xFFFFFFFFu);

    /* The half-size copy blended back where the top alpha bit is 0. */
    x3_pageDrawValues(&gifDraw, X3_PAGE_FRAME, X3_PAGE_WORK, 1, 1);
    gifDraw.test = FX_TEST_DEPTH_ALWAYS | 0x4000u;
    gifDraw.fba = 1;
    x3_pageDrawBlend(&gifDraw, 0, 1, 2, 1, 0x80);
    x3_pageDrawSprite(&gifDraw, FX_X(0), FX_Y(0), FX_X(FX_STATE_WIDTH), FX_Y(FX_STATE_HEIGHT), 0, 0, 256 << 4, 224 << 4,
                      0, FX_RGBA_NEUTRAL);
    x3_pageDone();
}

/*
 * Glow copy in passCount passes: pass p shrinks the glow source into the work page at 1/(p + 2) of the state size and
 * copies it back, then one blended copy at depth = ratio * 0xFFFFFF closes the sequence. No caller in this build.
 */
void x3_gifStateDrawGlowPasses(XglPacket *packet, int passCount, float ratio) {
    u32 depth = zgs_console_to_uint(ratio * 16777215.0f);
    int pass;

    (void)packet;
    /* The original left the texture filter as the last draw set it: linear, as the screen modes set it. */
    x3_pageDrawValues(&gifDraw, X3_PAGE_TEXTURE, X3_PAGE_FRAME, 1, 1);
    gifDraw.test = FX_TEST_DEPTH_ALWAYS;
    x3_pageDrawSprite(&gifDraw, FX_X(0), FX_Y(0), FX_X(256), FX_Y(224), 0, 0, FX_STATE_WIDTH << 4, FX_STATE_HEIGHT << 4,
                      0, FX_RGBA_NEUTRAL);

    for (pass = 1; pass <= passCount; pass++) {
        int divisor = pass + 2;
        int width = FX_STATE_WIDTH / divisor;
        int height = FX_STATE_HEIGHT / divisor;

        x3_pageDrawValues(&gifDraw, X3_PAGE_WORK, X3_PAGE_TEXTURE, 1, 1);
        gifDraw.test = FX_TEST_DEPTH_ALWAYS;
        x3_pageDrawSprite(&gifDraw, FX_X(0), FX_Y(0), FX_X(width), FX_Y(height), 0, 0, 256 << 4, 224 << 4, 0,
                          FX_RGBA_NEUTRAL);

        x3_pageDrawValues(&gifDraw, X3_PAGE_TEXTURE, X3_PAGE_WORK, 1, 1);
        gifDraw.test = FX_TEST_DEPTH_ALWAYS;
        x3_pageDrawSprite(&gifDraw, FX_X(0), FX_Y(0), FX_X(256), FX_Y(224), 0, 0, width << 4, height << 4, 0,
                          FX_RGBA_NEUTRAL);
    }

    x3_pageDrawValues(&gifDraw, X3_PAGE_FRAME, X3_PAGE_TEXTURE, 1, 1);
    gifDraw.test = FX_TEST_DEPTH_GEQUAL;
    x3_pageDrawBlend(&gifDraw, 0, 1, 2, 1, 0x40);
    x3_pageDrawSprite(&gifDraw, FX_X(0), FX_Y(0), FX_X(FX_STATE_WIDTH), FX_Y(FX_STATE_HEIGHT), 0, 0, 256 << 4, 224 << 4,
                      depth, FX_RGBA_NEUTRAL);
    x3_pageDone();
}

/* Offset step of the copies drawn by gifStateDrawCustomEchoBlur. */
extern int x3_gifStateEchoPassOffsetStep;

/* The step of the custom echo blur after each pass: the 128 x 112 corner of the work page copied into the corner of
 * size width x height of the glow's source page, without blending. */
static void gif_custom_echo_restore(int width, int height) {
    gif_echo_values(gifEchoTexPage, gifEchoWorkPage);
    x3_pageDrawSprite(&gifDraw, FX_X(0), FX_Y(0), FX_X(width), FX_Y(height), 0, 0, FX_QUARTER_WIDTH * 16,
                      FX_QUARTER_HEIGHT * 16, 0, FX_RGBA_NEUTRAL);
}

/* Echo blur of the camera window with explicit parameters (the counterpart of gifStateDrawEchoBlur): shrinks the window
 * into the corner of another page, darkens it, then draws the copy over itself echoPassCount - 1 times with
 * offsets growing by gifStateEchoPassOffsetStep per pass (the shifts picked by echoPattern), shrinking it again after
 * every pass, and finally stretches the result back over the window. No caller in this build.
 * PORT: the original set no test and no forced alpha bit of its own and drew with what the registers held: the state
 * the echo blur leaves is taken. */
void x3_gifStateDrawCustomEchoBlur(XglPacket *packet, int echoPattern, int echoAlpha, int echoPassCount) {
    XglCamera *camera = x3_xglStudioSelectGetActiveCamera(0);
    float win[4];
    int fullWidth;
    int fullHeight;
    int echoWidth;
    int echoHeight;
    int passIndex;

    cameraPageWindow(camera, win);
    fullWidth = (win[2] - win[0]) / FX_STATE_WIDTH * 256.0f;
    fullHeight = (win[3] - win[1]) * (1.0f / FX_STATE_HEIGHT) * 224.0f;

    if (zr_frame_is_scaled(x3_frame_current())) {
        x3_pageDownsample(X3_PAGE_FRAME, X3_PAGE_ECHO_WORK);
        gifEchoWorkPage = X3_PAGE_ECHO_WORK;
        gifEchoTexPage = X3_PAGE_ECHO_TEX;
        gif_echo_values(gifEchoTexPage, gifEchoWorkPage);
    } else {
        gifEchoWorkPage = X3_PAGE_WORK;
        gifEchoTexPage = X3_PAGE_TEXTURE;
        gif_echo_values(gifEchoTexPage, X3_PAGE_FRAME);
    }
    x3_pageDrawSprite(&gifDraw, FX_X(0), FX_Y(0), FX_X(fullWidth), FX_Y(fullHeight), (int)(win[0] * 16.0f),
                      (int)(win[1] * 16.0f), (int)(win[2] * 16.0f), (int)(win[3] * 16.0f), 0, FX_RGBA_NEUTRAL);
    /* The original set the blend of its darkening and drew it without blending: a black fill. */
    gif_echo_values(gifEchoWorkPage, -1);
    x3_pageDrawFill(&gifDraw, FX_X(0), FX_Y(0), FX_X(148), FX_Y(132), 0, FX_RGBA_BLACK);

    echoWidth = fullWidth;
    echoHeight = fullHeight;
    switch (echoPattern) {
    case 0:
        for (passIndex = 1; passIndex < echoPassCount; passIndex++) {
            if (passIndex >= 3) {
                x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoPassOffsetStep * passIndex, 0,
                                    echoAlpha);
                x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoPassOffsetStep * passIndex, 0,
                                    echoAlpha);
                x3_gifStateDrawQuad(packet, echoWidth, echoHeight, 0, x3_gifStateEchoPassOffsetStep * passIndex,
                                    echoAlpha);
                x3_gifStateDrawQuad(packet, echoWidth, echoHeight, 0, -x3_gifStateEchoPassOffsetStep * passIndex,
                                    echoAlpha);
            }
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoPassOffsetStep * passIndex,
                                x3_gifStateEchoPassOffsetStep * passIndex, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoPassOffsetStep * passIndex,
                                x3_gifStateEchoPassOffsetStep * passIndex, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoPassOffsetStep * passIndex,
                                -x3_gifStateEchoPassOffsetStep * passIndex, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoPassOffsetStep * passIndex,
                                -x3_gifStateEchoPassOffsetStep * passIndex, echoAlpha);
            echoWidth = fullWidth / passIndex;
            if (echoWidth < 64) {
                echoWidth = 64;
            }
            echoHeight = fullHeight / passIndex;
            if (echoHeight < 56) {
                echoHeight = 56;
            }
            gif_custom_echo_restore(echoWidth, echoHeight);
        }
        break;
    case 1:
        for (passIndex = 1; passIndex < echoPassCount; passIndex++) {
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoPassOffsetStep * passIndex,
                                x3_gifStateEchoPassOffsetStep * passIndex, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoPassOffsetStep * passIndex,
                                x3_gifStateEchoPassOffsetStep * passIndex, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoPassOffsetStep * passIndex,
                                -x3_gifStateEchoPassOffsetStep * passIndex, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoPassOffsetStep * passIndex,
                                -x3_gifStateEchoPassOffsetStep * passIndex, echoAlpha);
            echoWidth = fullWidth / passIndex;
            if (echoWidth < 64) {
                echoWidth = 64;
            }
            echoHeight = fullHeight / passIndex;
            if (echoHeight < 56) {
                echoHeight = 56;
            }
            gif_custom_echo_restore(echoWidth, echoHeight);
        }
        break;
    case 2:
        for (passIndex = 1; passIndex < echoPassCount; passIndex++) {
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoPassOffsetStep * passIndex, 0, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoPassOffsetStep * passIndex, 0,
                                echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, x3_gifStateEchoPassOffsetStep * passIndex, 0, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, -x3_gifStateEchoPassOffsetStep * passIndex, 0,
                                echoAlpha);
            echoWidth = fullWidth / passIndex;
            if (echoWidth < 64) {
                echoWidth = 64;
            }
            echoHeight = fullHeight / passIndex;
            if (echoHeight < 56) {
                echoHeight = 56;
            }
            gif_custom_echo_restore(echoWidth, echoHeight);
        }
        break;
    case 3:
        for (passIndex = 1; passIndex < echoPassCount; passIndex++) {
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, 0, x3_gifStateEchoPassOffsetStep * passIndex, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, 0, -x3_gifStateEchoPassOffsetStep * passIndex,
                                echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, 0, x3_gifStateEchoPassOffsetStep * passIndex, echoAlpha);
            x3_gifStateDrawQuad(packet, echoWidth, echoHeight, 0, -x3_gifStateEchoPassOffsetStep * passIndex,
                                echoAlpha);
            echoWidth = fullWidth / passIndex;
            if (echoWidth < 64) {
                echoWidth = 64;
            }
            echoHeight = fullHeight / passIndex;
            if (echoHeight < 56) {
                echoHeight = 56;
            }
            gif_custom_echo_restore(echoWidth, echoHeight);
        }
        break;
    }

    gif_echo_add_back(camera, gifEchoWorkPage);
    gifEchoWorkPage = X3_PAGE_WORK;
    gifEchoTexPage = X3_PAGE_TEXTURE;
}

/*
 * Draws the flip page into the work page, then count + 1 copies (i from count down to 0) from the work page
 * into the display page, moved by offset[] * i and with the alpha fix alphaFix. No caller in this build.
 * PORT: the corners went through the compiler's float to unsigned 64-bit conversion: a corner left of or above the
 * picture's origin wraps there as it wrapped in the register, and is drawn at its place here.
 */
void x3_gifStateDrawOffsetCopies(XglPacket *packet, f32 *offsetPerCopy, int maxCopyIndex, int alphaFix) {
    int i;
    f32 scale;
    int cornerX0;
    int cornerY0;
    int cornerX1;
    int cornerY1;

    (void)packet;
    x3_pageDrawValues(&gifDraw, X3_PAGE_WORK, X3_PAGE_LAST, 1, 1);
    gifDraw.test = FX_TEST_DEPTH_ALWAYS;
    x3_pageDrawSprite(&gifDraw, FX_X(0), FX_Y(0), FX_X(FX_STATE_WIDTH), FX_Y(FX_STATE_HEIGHT), 0, 0,
                      FX_STATE_WIDTH << 4, FX_STATE_HEIGHT << 4, 0, FX_RGBA_NEUTRAL);

    for (i = maxCopyIndex; i >= 0; i--) {
        scale = i;
        cornerX0 = (int)(((f32)x3_gifStateOriginX + offsetPerCopy[0] * scale) * 16.0f - 8.0f);
        cornerY0 = (int)(((f32)x3_gifStateOriginY + offsetPerCopy[1] * scale) * 16.0f - 9.0f);
        cornerX1 = (int)(((f32)(x3_gifStateOriginX + FX_STATE_WIDTH) + offsetPerCopy[0] * scale) * 16.0f - 8.0f);
        cornerY1 = (int)(((f32)(x3_gifStateOriginY + FX_STATE_HEIGHT) + offsetPerCopy[1] * scale) * 16.0f - 9.0f);
        x3_pageDrawValues(&gifDraw, X3_PAGE_FRAME, X3_PAGE_WORK, 1, 1);
        gifDraw.test = FX_TEST_DEPTH_ALWAYS;
        x3_pageDrawBlend(&gifDraw, 0, 1, 2, 1, alphaFix);
        x3_pageDrawSprite(&gifDraw, cornerX0, cornerY0, cornerX1, cornerY1, 0, 0, FX_STATE_WIDTH << 4,
                          FX_STATE_HEIGHT << 4, 0, FX_RGBA_NEUTRAL);
    }
    x3_pageDone();
}

/*
 * Keeps the camera travel position as the previous one (gifStateCameraPrevPosition), rebuilds the camera rotation and
 * its inverse, then draws a work-page copy of the previous picture and blends it over the screen with
 * gifStateTravelAlpha. The shift computed from the camera's travel is not applied to the drawn quad.
 */
void x3_gifStateDrawCameraTravelBlur(XglPacket *packet) {
    extern void x3_tiVu0LoadIdentityMatrix(void);
    extern f32 x3_gifStateTravelScale;
    extern f32 x3_gifStateCameraPrevPosition[12];
    extern int x3_gifStateTravelAlpha;
    XglCamera *camera;
    Vector4Elements delta;
    Matrix inverse;
    f32 *position;
    int i;

    (void)packet;
    camera = x3_xglStudioSelectGetActiveCamera(0);
    i = 0;
    position = (f32 *)&camera->travel.position;
    for (; i < 3; i++) {
        delta.component[i] = (*position++ - x3_gifStateCameraPrevPosition[i]) * x3_gifStateTravelScale;
    }
    if (!x3_StepDrawRun) {
        for (i = 0; i < 3; i++) {
            x3_gifStateCameraPrevPosition[i] = ((f32 *)&camera->travel.position)[i];
        }
    }
    x3_tiVu0LoadIdentityMatrix();
    x3_xglCurMulRotateY(camera->travel.rotation.y);
    x3_xglCurMulRotateX(camera->travel.rotation.x);
    x3_xglCurMulRotateZ(camera->travel.rotation.z);
    x3_xglCurMatrixGet(inverse.rows);
    x3_xglMatrixInverse(&inverse, &inverse);
    x3_xglVectorMulMat(&delta.vector, inverse.rows, &delta.vector);
    /* The original computed the length of the shift and did not use it. */

    x3_pageDrawValues(&gifDraw, X3_PAGE_WORK, X3_PAGE_LAST, 1, 1);
    gifDraw.test = FX_TEST_DEPTH_ALWAYS;
    gifDraw.fba = 1;
    x3_pageDrawSprite(&gifDraw, FX_X(0), FX_Y(0), FX_X(FX_STATE_WIDTH), FX_Y(FX_STATE_HEIGHT), 0, 0,
                      FX_STATE_WIDTH << 4, FX_STATE_HEIGHT << 4, 0, FX_RGBA_NEUTRAL);

    x3_pageDrawValues(&gifDraw, X3_PAGE_FRAME, X3_PAGE_WORK, 1, 1);
    gifDraw.test = FX_TEST_DEPTH_ALWAYS;
    gifDraw.fba = 1;
    x3_pageDrawBlend(&gifDraw, 0, 1, 2, 1, x3_gifStateTravelAlpha);
    x3_pageDrawSprite(&gifDraw, FX_X(0), FX_Y(0), FX_X(FX_STATE_WIDTH), FX_Y(FX_STATE_HEIGHT), 0, 0,
                      FX_STATE_WIDTH << 4, FX_STATE_HEIGHT << 4, 0, FX_RGBA_NEUTRAL);
    x3_pageDone();
}

/*
 * The queue of drawing registers (gifStatePacket, numPacket pairs after the tag). Other files still queue pairs with
 * x3_gifStateAddReg (the event viewer's scissor). PORT: the original sent the queue as one transfer of register
 * writes, which only set state for the draws that followed. Every draw of the port carries its own state, so the
 * queue is kept and emptied as the original kept it and its writes change nothing drawn.
 */
typedef union GifStateQword {
    u64 adPair[2]; /* A+D: the data, then the register address */
    u32 rawBits[4];
} GifStateQword;

/* The queue size the assert names: numPacket < (STATEPACKET_MAX - 1). The compare is against 63 in this build. */
#define STATEPACKET_MAX 0x40
#define FX_AD 0x0E
#define FX_TAG_EOP 0x8000
#define FX_TAG_NREG_1 (1u << 28)

static unsigned int gifStateNumPacket;
static GifStateQword gifStatePacket[STATEPACKET_MAX];

/* Empties the queue and writes the tag header: one register per loop, A+D descriptor. */
void x3_gifStateReset(void) {
    gifStateNumPacket = 0;
    gifStatePacket[0].rawBits[0] = FX_TAG_EOP;
    gifStatePacket[0].rawBits[1] = FX_TAG_NREG_1;
    gifStatePacket[0].rawBits[2] = FX_AD;
    gifStatePacket[0].rawBits[3] = 0;
}

/* Queues the A+D pair (gifAddress, gifData) as the next quadword of gifStatePacket (asserts while the
 * packet is not full). */
void x3_gifStateAddReg(int gifAddress, u64 gifData) {
    if (gifStateNumPacket >= STATEPACKET_MAX - 1) {
        x3_assertFailed("numPacket < (STATEPACKET_MAX - 1)", "gifState.euc.c", 37);
        return;
    }
    gifStateNumPacket++;
    gifStatePacket[gifStateNumPacket].adPair[0] = gifData;
    gifStatePacket[gifStateNumPacket].adPair[1] = gifAddress;
}

/* Queues four raw words as one quadword of gifStatePacket (asserts while the packet is not full). */
void x3_gifStateAddRawQword(u32 wordLow, u32 wordLowMid, u32 wordHighMid, u32 wordHigh) {
    if (gifStateNumPacket >= STATEPACKET_MAX - 1) {
        x3_assertFailed("numPacket < (STATEPACKET_MAX - 1)", "gifState.euc.c", 50);
        return;
    }
    gifStateNumPacket++;
    gifStatePacket[gifStateNumPacket].rawBits[0] = wordLow;
    gifStatePacket[gifStateNumPacket].rawBits[1] = wordLowMid;
    gifStatePacket[gifStateNumPacket].rawBits[2] = wordHighMid;
    gifStatePacket[gifStateNumPacket].rawBits[3] = wordHigh;
}

/* The original sent the queued pairs as one transfer (tag + pairs) and emptied the queue. */
void x3_gifStateFlush(void) {
    int queuedPairs;

    queuedPairs = gifStateNumPacket;
    if (queuedPairs != 0) {
        gifStatePacket[0].rawBits[0] = queuedPairs | FX_TAG_EOP;
        gifStateNumPacket = 0;
    }
}

/* GS TEXFLUSH with no data. */
void x3_gifStateTexFlush(void) {
    x3_gifStateAddReg(GS_TEXFLUSH, 0);
}

/* GS ALPHA_1: (Cs - Cd) * FIX + Cd with a fixed alpha. */
void x3_gifStateSetAlphaFix(int fixedAlpha) {
    x3_gifStateAddReg(GS_ALPHA_1, REG_SET_ALPHA(0, 1, 2, 1, fixedAlpha));
}

/* Sets the drawing scissor rectangle (SCISSOR_1). */
void x3_gifStateSetScissor(int minX, int minY, int maxX, int maxY) {
    x3_gifStateAddReg(GS_SCISSOR_1, REG_SET_SCISSOR(minX, maxX, minY, maxY));
}

/* GS ZBUF_1 at page 0 with the Z format code 0x31 in the PSM field. */
void x3_gifStateSetZBufFormat(void) {
    x3_gifStateAddReg(GS_ZBUF_1, REG_SET_ZBUF(0, 0x31, 0));
}

extern int x3_gifStateGlowHold;

/* Sets gifStateGlowHold: the next gifStateUpdateGlowCallback skips arming the echo blur and clears the hold. */
void x3_gifStateEnableFlag(void) {
    x3_gifStateGlowHold = 1;
}

/*
 * Per-frame glow hook: with a glow pending and gifStateGlowHold clear it arms gifStateDrawEchoBlur as final packet
 * callback 2; otherwise it clears final packet callback 2, makes the display page the target again and clears
 * gifStateGlowHold. PORT: the original reached callback 2 through a view of the render state block that started at
 * it (gRenderFadeCallbacks), the member is named here.
 */
void x3_gifStateUpdateGlowCallback(void) {
    extern int x3_pxyGlowPendingGet(void);

    if (x3_StepDrawRun) {
        return;
    }
    if (x3_pxyGlowPendingGet() != 0 && x3_gifStateGlowHold == 0) {
        x3_gRenderStateBlock.finalPacketCallbacks[2] = x3_gifStateDrawEchoBlur;
        return;
    }
    x3_gRenderStateBlock.finalPacketCallbacks[2] = 0;
    x3_pageDone();
    x3_gifStateGlowHold = 0;
}

/*
 * PORT: the effect of slot 11 (X3_RENDER_HOOK_GIF_STATE) in a loop that advances by pieces (as Episode II's
 * x2_gifStateModeDraw). On a logic frame it snapshots x3_gifStatus, the RNG state, x3_gifBlurMinScale, the hook and
 * the previous ratio (with a cut guard when the hook changes or ratio increases); on between-frame draw runs it
 * restores the snapshot with the interpolated ratio and RNG, invokes the hook, and restores live state.
 */
static GifStatusBlock gifModeKeptStatus;
static unsigned long long gifModeKeptRandom;
static f32 gifModeKeptBlurMinScale;
static XglRenderFadeCallback gifModeKeptHook;
static f32 gifModeKeptFromRatio;
static uint64_t gifModeKeptLogic = ~(uint64_t)0;

void x3_gifStateModeDraw(XglPacket *packet) {
    const XglRenderFadeCallback hook = x3_gRenderStateBlock.finalPacketCallbacks[X3_RENDER_HOOK_GIF_STATE];
    GifStatusBlock status;
    unsigned long long random;
    f32 blurMinScale;

    if (!x3_StepDrawRun) {
        if (!zstep_active()) {
            if (hook != 0) {
                hook(packet);
            }
            return;
        }
        {
            const uint64_t logic = x3_xglStepPictureLogicFrame();
            f32 fromRatio = x3_gifStatus.ratio;

            if (gifModeKeptLogic != ~(uint64_t)0 && gifModeKeptLogic + 1 == logic && gifModeKeptHook == hook &&
                x3_gifStatus.ratio <= gifModeKeptStatus.ratio) {
                fromRatio = gifModeKeptStatus.ratio;
            }
            gifModeKeptStatus = x3_gifStatus;
            gifModeKeptRandom = x3_xglRandStateGet();
            gifModeKeptBlurMinScale = x3_gifBlurMinScale;
            gifModeKeptHook = hook;
            gifModeKeptFromRatio = fromRatio;
            gifModeKeptLogic = logic;

            if (hook == 0) {
                return;
            }
            if (x3_StepShown >= 1.0f || fromRatio == x3_gifStatus.ratio) {
                hook(packet);
                return;
            }
            /* Advance live state and RNG identically to 30 fps without emitting draws, then draw at the
             * interpolated ratio from the snapshot and restore live post-step state. */
            x3_frame_mute(1);
            hook(packet);
            x3_frame_mute(0);

            status = x3_gifStatus;
            random = x3_xglRandStateGet();
            blurMinScale = x3_gifBlurMinScale;

            x3_gifStatus = gifModeKeptStatus;
            x3_gifStatus.ratio = fromRatio + (gifModeKeptStatus.ratio - fromRatio) * x3_StepShown;
            x3_xglRandStateSet(gifModeKeptRandom);
            x3_gifBlurMinScale = gifModeKeptBlurMinScale;
            hook(packet);

            x3_gifStatus = status;
            x3_xglRandStateSet(random);
            x3_gifBlurMinScale = blurMinScale;
            return;
        }
    }
    if (hook == 0 || hook != gifModeKeptHook) {
        return;
    }
    status = x3_gifStatus;
    random = x3_xglRandStateGet();
    blurMinScale = x3_gifBlurMinScale;

    x3_gifStatus = gifModeKeptStatus;
    if (zstep_active() && x3_StepShown < 1.0f && gifModeKeptFromRatio != gifModeKeptStatus.ratio) {
        x3_gifStatus.ratio = gifModeKeptFromRatio + (gifModeKeptStatus.ratio - gifModeKeptFromRatio) * x3_StepShown;
    }
    x3_xglRandStateSet(gifModeKeptRandom);
    x3_gifBlurMinScale = gifModeKeptBlurMinScale;
    hook(packet);

    x3_gifStatus = status;
    x3_xglRandStateSet(random);
    x3_gifBlurMinScale = blurMinScale;
}

float x3_gifStateCameraPrevPosition[12] = {0};

int x3_gifStateOriginX = 0x700;
int x3_gifStateOriginY = 0x720;
int x3_gifStateRingCount = 90;
float x3_gifBlurMinScale = 0.800000012f;
int x3_gifStateGridStep = 10;
int x3_gifStateEchoDarkenDivisor = 3;
int x3_gifStateEchoPattern = 0;
int x3_gifStateEchoAlphaBase = 90;
int x3_gifStateEchoPassCount = 6;
int x3_gifStateEchoOffsetStep = 1;
int x3_gifStateEchoUnreadWord = 0; /* no reader */
int x3_gifStateEchoPassOffsetStep = 1;
f32 x3_gifStateTravelScale = 20.0f;
int x3_gifStateTravelUnreadWord = 16; /* no reader */
int x3_gifStateTravelAlpha = 42;
/* PORT: the word after gifStateTravelAlpha, which debugTestMenu.c reached as &gifStateTravelAlpha + 1: it names it. */
int x3_gFontDebugPrefixValue = 0x319;
