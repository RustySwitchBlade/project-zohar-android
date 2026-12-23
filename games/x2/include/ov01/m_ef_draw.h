/* The drawing of the battle's attack effects (src/ov01/m_ef*.c) on the render services.
 *
 * The original sent each effect as a packet of the graphics chip: a small state (tests, depth write, blend), then
 * strips, line strips, triangles or textured squares whose vertices are points that MMathRotTransPersClip projected
 * (MEfGsVertex: X and Y in sixteenths of a pixel with the drawing origin added, Z the depth, and in word 3 the mark
 * MEF_GS_XYZ_ADC that keeps a vertex from closing a triangle or a segment). The functions here take those values as
 * the effect code computes them and draw them at once into the frame being built, in the effects layer.
 *
 * Each effect file keeps one MEfDraw of its own (file-static): its "setup" emit sets the state, the emits that
 * follow open a strip, add vertices and close it, which draws it.
 *
 * Placement: the projected points lie in the picture of the camera, whose drawing origin is (2048 - width / 2,
 * 2048 - height / 2) for the picture's width and height (the 3D scene uses the same origin); they are drawn with
 * ZR_ANCHOR_PICTURE, so that a wider picture shows them where the scene stands. */
#ifndef INCLUDE_OV01_M_EF_DRAW_H
#define INCLUDE_OV01_M_EF_DRAW_H

#include "main/gr_screen.h"
#include "ov01/m_ef.h"
#include "ov01/m_gs.h"
#include "x2_draw.h"
#include "x2_effect.h"
#include "x2_frame.h"

#include <stdint.h>
#include <string.h>

/* The most vertices one strip or line strip of an effect holds. The longest strips of the effects have 52 (the wave's
 * 26 samples, two vertices each); a vertex beyond the limit is not drawn. */
#define MEF_DRAW_STRIP_VERTICES 128
/* The triangles (or segments) a strip of that many vertices makes, three vertices each. */
#define MEF_DRAW_LIST_VERTICES ((MEF_DRAW_STRIP_VERTICES - 2) * 3)
/* The largest depth of the 24-bit depth buffer. */
#define MEF_DRAW_DEPTH_MAX 0xFFFFFFu

/* The drawing of one effect: the state of its setup, the open strip and the list it is drawn from. */
typedef struct MEfDraw {
    ZrState state;
    int kind;    /* X2_DRAW_TRIANGLE_STRIP or X2_DRAW_LINE_STRIP: the open strip */
    int blended; /* the primitive blends (its alpha blending bit was set) */
    int count;   /* vertices of the open strip */
    int origin_x, origin_y;
    X2DrawVertex vertices[MEF_DRAW_STRIP_VERTICES];
    unsigned char kicks[MEF_DRAW_STRIP_VERTICES]; /* the vertex closes a triangle or segment (no ADC mark) */
    X2DrawVertex list[MEF_DRAW_LIST_VERTICES];
} MEfDraw;

/* The state of the setup the original wrote: its TEST_1, ZBUF_1 and ALPHA_1 values. TEX1_1 and CLAMP_1, for the
 * textured squares, are set by mefDrawSetTextureMode. */
static inline void mefDrawSetup(MEfDraw *draw, u64 test, u64 zbuf, u64 alpha) {
    x2_draw_state(&draw->state);
    x2_draw_test_word(&draw->state, (uint32_t)test);
    /* ZBUF_1 bit 32 masks the depth write. */
    x2_draw_depth_write(&draw->state, ((zbuf >> 32) & 1) == 0);
    x2_draw_blend(&draw->state, (int)(alpha & 3), (int)((alpha >> 2) & 3), (int)((alpha >> 4) & 3),
                  (int)((alpha >> 6) & 3), (int)((alpha >> 32) & 0xFF));
    draw->state.anchor = ZR_ANCHOR_PICTURE;
    draw->origin_x = 2048 - x2_sRender.reso.frame_width / 2;
    draw->origin_y = 2048 - x2_sRender.reso.frame_height / 2;
    draw->count = 0;
}

/* The filtering (TEX1_1: linear when its magnification bit is set) and wrap (CLAMP_1: clamp in S and T when their
 * mode is 1) of the textured squares. */
static inline void mefDrawSetTextureMode(MEfDraw *draw, u64 tex1, u64 clamp) {
    x2_draw_filter(&draw->state, ((tex1 >> 5) & 1) != 0);
    draw->state.clamp_u = (clamp & 3) == 1;
    draw->state.clamp_v = ((clamp >> 2) & 3) == 1;
}

/* A projected point and an RGBAQ colour (R, G, B, A as words, of which the chip took the low byte) as a vertex of
 * the picture. */
static inline void mefDrawVertex(const MEfDraw *draw, X2DrawVertex *out, const int words[4], const unsigned int rgba[4]) {
    int32_t z = words[2];

    out->x = (int32_t)(words[0] & 0xFFFF) - (draw->origin_x << 4);
    out->y = (int32_t)(words[1] & 0xFFFF) - (draw->origin_y << 4);
    out->z = z < 0 ? 0u : (uint32_t)z > MEF_DRAW_DEPTH_MAX ? MEF_DRAW_DEPTH_MAX : (uint32_t)z;
    out->rgba = (rgba[0] & 0xFFu) | ((rgba[1] & 0xFFu) << 8) | ((rgba[2] & 0xFFu) << 16) | ((rgba[3] & 0xFFu) << 24);
    out->u = 0;
    out->v = 0;
}

/* Draws a list in the effects layer with the setup's state; without blending when the primitive had none. */
static inline void mefDrawList(const MEfDraw *draw, int kind, const X2DrawVertex *vertices, int count, int blended,
                               int width, int height) {
    ZrState state = draw->state;

    if (count <= 0) {
        return;
    }
    if (!blended) {
        state.blend = ZR_BLEND_NONE;
    }
    x2_frame_layer_begin(ZR_LAYER_EFFECTS);
    x2_draw_primitives(&state, kind, vertices, count, width, height);
    x2_frame_layer_end();
}

/* Opens a strip: kind X2_DRAW_TRIANGLE_STRIP or X2_DRAW_LINE_STRIP, blended when its primitive had alpha blending. */
static inline void mefDrawOpen(MEfDraw *draw, int kind, int blended) {
    draw->kind = kind;
    draw->blended = blended;
    draw->count = 0;
}

/* Adds a vertex to the open strip. */
static inline void mefDrawAdd(MEfDraw *draw, const MEfGsVertex *vertex, const unsigned int rgba[4]) {
    if (draw->count >= MEF_DRAW_STRIP_VERTICES) {
        return;
    }
    mefDrawVertex(draw, &draw->vertices[draw->count], vertex->words, rgba);
    draw->kicks[draw->count] = (vertex->words[3] & MEF_GS_XYZ_ADC) == 0;
    draw->count++;
}

/* Closes the open strip and draws it. A triangle of a strip is drawn when its last vertex has no ADC mark, a
 * segment of a line strip likewise, as the chip drew them; the strip goes out as separate triangles or lines. */
static inline void mefDrawClose(MEfDraw *draw) {
    int used = 0;
    int i;

    if (draw->kind == X2_DRAW_LINE_STRIP) {
        for (i = 1; i < draw->count; i++) {
            if (draw->kicks[i]) {
                draw->list[used++] = draw->vertices[i - 1];
                draw->list[used++] = draw->vertices[i];
            }
        }
        mefDrawList(draw, X2_DRAW_LINES, draw->list, used, draw->blended, 0, 0);
    } else {
        for (i = 2; i < draw->count; i++) {
            if (draw->kicks[i]) {
                draw->list[used++] = draw->vertices[i - 2];
                draw->list[used++] = draw->vertices[i - 1];
                draw->list[used++] = draw->vertices[i];
            }
        }
        mefDrawList(draw, X2_DRAW_TRIANGLES, draw->list, used, draw->blended, 0, 0);
    }
    draw->count = 0;
}

/*
 * One textured square of four corners in strip order (the corners MEfMake4Vertex or MEfMake4Vertex2 projected, as
 * the Vector4 that holds their words), each with its texture position s, t (0.0 or 1.0 of the texture, Q 1.0), all
 * in the colour rgba, drawn as a blended strip with the effect picture tex0 names (x2_effect_texture). When no
 * picture lies at its place the square is skipped rather than drawn untextured.
 */
static inline void mefDrawTexturedSquare(MEfDraw *draw, u64 tex0, const Vector4 corners[4], const float st[4][2],
                                         const unsigned int rgba[4]) {
    ZrFrame *frame = x2_frame_current();
    ZrState state = draw->state;
    Zr2dVertex square[4];
    float stScale[2];
    int words[4];
    int i;

    if (!frame || tex0 == 0 || !x2_effect_texture(&state, tex0, stScale)) {
        return;
    }
    for (i = 0; i < 4; i++) {
        X2DrawVertex vertex;

        memcpy(words, &corners[i], sizeof(words));
        mefDrawVertex(draw, &vertex, words, rgba);
        memset(&square[i], 0, sizeof(square[i]));
        square[i].x = vertex.x;
        square[i].y = vertex.y;
        square[i].z = vertex.z & MEF_DRAW_DEPTH_MAX;
        square[i].rgba = vertex.rgba;
        square[i].s = st[i][0] * stScale[0];
        square[i].t = st[i][1] * stScale[1];
        square[i].q = 1.0f;
        square[i].fog = 255;
    }
    x2_frame_layer_begin(ZR_LAYER_EFFECTS);
    zr_2d_set_state(frame, &state);
    zr_2d_strip(frame, square, 4);
    x2_frame_layer_end();
}

/* The S and T of a quadword of the original's ST table (S in word 0, T in word 1, Q 1.0 in word 2). */
static inline void mefDrawStTable(float st[4][2], const Quadword table[4]) {
    int i;

    for (i = 0; i < 4; i++) {
        float words[4];

        memcpy(words, &table[i], sizeof(words));
        st[i][0] = words[0];
        st[i][1] = words[1];
    }
}

#endif /* INCLUDE_OV01_M_EF_DRAW_H */
