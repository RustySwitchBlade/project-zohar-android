/*
 * Episode I: HD font shadow/outline ordering under ZR_BLEND_DEST_ALPHA (used by field dialogue
 * windows) vs ZR_BLEND_NORMAL (used by main menus). Under ZR_BLEND_DEST_ALPHA, drawing the shadow
 * first would overwrite framebuffer alpha Ad with 1.0 and mask out the glyph face; the face must
 * be drawn first at depth and the shadow second at depth - 1 with color_mask = ZR_WRITE_RGB and
 * mask_write = ZR_MASK_KEEP.
 */
#include "main/xgl_font.h"
#include "x1_font.h"
#include "x1_frame.h"
#include "ztest.h"

#include <string.h>

static int fake_frame_storage;
static int fake_image_storage;
static ZrFrame *const fake_frame = (ZrFrame *)&fake_frame_storage;
static ZrImage *const fake_image = (ZrImage *)&fake_image_storage;
static ZGameRunArgs fake_session;
static int fake_image_scale = 1;

typedef struct RecordedDraw {
    int is_sprite;
    ZrState state;
    uint32_t z;
    uint32_t rgba;
    int32_t left;
    int32_t top;
} RecordedDraw;

#define MAX_DRAWS 32
static RecordedDraw draws[MAX_DRAWS];
static int draw_count;
static ZrState current_state;

const ZGameRunArgs *x1_frame_session(void) {
    return &fake_session;
}

ZrFrame *x1_frame_current(void) {
    return fake_frame;
}

void x1_frame_layer_begin(int layer) {
    (void)layer;
}

void x1_frame_layer_end(void) {}

int x1_frame_anchor(void) {
    return ZR_ANCHOR_CENTRE;
}

int x1_frame_anchor_applied(void) {
    return ZR_ANCHOR_CENTRE;
}

void x1_frame_anchor_apply(int anchor) {
    (void)anchor;
}

int x1_frame_picture_extend(void) {
    return 0;
}

ZrImage *x1_font_twin_image(int sheet) {
    (void)sheet;
    return fake_image;
}

int x1_font_twin_sheets(int *width, int *height) {
    if (width)
        *width = 640;
    if (height)
        *height = 768;
    return 4;
}

int zr_image_scale(const ZrImage *image) {
    return image == fake_image ? fake_image_scale : 1;
}

void zr_2d_set_state(ZrFrame *frame, const ZrState *state) {
    ZTEST_CHECK(frame == fake_frame);
    current_state = *state;
}

void zr_2d_triangles(ZrFrame *frame, const Zr2dVertex *vertices, int count) {
    ZTEST_CHECK(frame == fake_frame);
    ZTEST_CHECK(count == 6);
    if (draw_count < MAX_DRAWS) {
        draws[draw_count].is_sprite = 0;
        draws[draw_count].state = current_state;
        draws[draw_count].z = vertices[0].z;
        draws[draw_count].rgba = vertices[0].rgba;
        draws[draw_count].left = vertices[0].x;
        draws[draw_count].top = vertices[0].y;
        draw_count++;
    }
}

void zr_2d_sprite(ZrFrame *frame, const Zr2dVertex corners[2]) {
    ZTEST_CHECK(frame == fake_frame);
    if (draw_count < MAX_DRAWS) {
        draws[draw_count].is_sprite = 1;
        draws[draw_count].state = current_state;
        draws[draw_count].z = corners[0].z;
        draws[draw_count].rgba = corners[0].rgba;
        draws[draw_count].left = corners[0].x;
        draws[draw_count].top = corners[0].y;
        draw_count++;
    }
}

static void reset_draws(void) {
    draw_count = 0;
    memset(draws, 0, sizeof(draws));
    memset(&current_state, 0, sizeof(current_state));
}

int main(void) {
    const int depth = 0x00FFFFF0;
    /* Shadow mode (2), offset (+2, +3), shadow RGB (0x18,0x18,0x18), white face (0x80,0x80,0x80),
     * blend 0x11 = ZR_BLEND_DEST_ALPHA (field dialogue windows). */
    const char *dest_alpha_shadow = "\x0d\x02\x0e\x02\x03\x18\x18\x18\x0f\x11\x00\x80\x0c\x80\x80\x80"
                                    "A";
    /* Same shadow params with blend 0x44 = ZR_BLEND_NORMAL (main menu). */
    const char *normal_shadow = "\x0d\x02\x0e\x02\x03\x18\x18\x18\x0f\x44\x00\x80\x0c\x80\x80\x80"
                                "A";

    x1_xglFontSetFlags(1);
    x1_xglFontFlush(); /* resets queue_cursor to FONT_QUEUE_FIRST */

    /* Case 1: 4x HD font + ZR_BLEND_DEST_ALPHA (field dialogue window).
     * Face must be emitted FIRST at depth with ZR_WRITE_ALL, then shadow SECOND at depth - 1
     * with color_mask = ZR_WRITE_RGB and mask_write = ZR_MASK_KEEP so Ad is not clobbered. */
    reset_draws();
    fake_image_scale = 4;
    x1_xglFontPrint(32, 48, depth, dest_alpha_shadow);
    x1_xglFontFlush();
    ZTEST_CHECK_EQ(draw_count, 2);
    ZTEST_CHECK_EQ(draws[0].is_sprite, 0);
    ZTEST_CHECK_EQ(draws[0].z, (uint32_t)depth);
    ZTEST_CHECK_EQ(draws[0].rgba, 0x80808080u);
    ZTEST_CHECK_EQ(draws[0].state.blend, ZR_BLEND_DEST_ALPHA);
    ZTEST_CHECK_EQ(draws[0].state.color_mask, ZR_WRITE_ALL);
    ZTEST_CHECK_EQ(draws[1].is_sprite, 0);
    ZTEST_CHECK_EQ(draws[1].z, (uint32_t)(depth - 1));
    ZTEST_CHECK_EQ(draws[1].rgba, 0x80181818u);
    ZTEST_CHECK_EQ(draws[1].left, draws[0].left + 2 * 16);
    ZTEST_CHECK_EQ(draws[1].top, draws[0].top + 3 * 16);
    ZTEST_CHECK_EQ(draws[1].state.blend, ZR_BLEND_DEST_ALPHA);
    ZTEST_CHECK_EQ(draws[1].state.color_mask, ZR_WRITE_RGB);
    ZTEST_CHECK_EQ(draws[1].state.mask_write, ZR_MASK_KEEP);
    ZTEST_CHECK_EQ(current_state.color_mask, ZR_WRITE_ALL);

    /* Case 2: 4x HD font + ZR_BLEND_NORMAL (main menu).
     * Keeps shadow FIRST at depth - 1 with ZR_DEPTH_GEQUAL, then face SECOND at depth with ZR_DEPTH_GREATER. */
    reset_draws();
    fake_image_scale = 4;
    x1_xglFontPrint(32, 48, depth, normal_shadow);
    x1_xglFontFlush();
    ZTEST_CHECK_EQ(draw_count, 2);
    ZTEST_CHECK_EQ(draws[0].is_sprite, 0);
    ZTEST_CHECK_EQ(draws[0].z, (uint32_t)(depth - 1));
    ZTEST_CHECK_EQ(draws[0].rgba, 0x80181818u);
    ZTEST_CHECK_EQ(draws[0].state.depth_test, ZR_DEPTH_GEQUAL);
    ZTEST_CHECK_EQ(draws[0].state.color_mask, ZR_WRITE_ALL);
    ZTEST_CHECK_EQ(draws[1].is_sprite, 0);
    ZTEST_CHECK_EQ(draws[1].z, (uint32_t)depth);
    ZTEST_CHECK_EQ(draws[1].rgba, 0x80808080u);
    ZTEST_CHECK_EQ(draws[1].state.depth_test, ZR_DEPTH_GREATER);

    /* Case 3: 1x original font + ZR_BLEND_DEST_ALPHA keeps the original sprite path (face first, shadow second). */
    reset_draws();
    fake_image_scale = 1;
    x1_xglFontPrint(32, 48, depth, dest_alpha_shadow);
    x1_xglFontFlush();
    ZTEST_CHECK_EQ(draw_count, 2);
    ZTEST_CHECK_EQ(draws[0].is_sprite, 1);
    ZTEST_CHECK_EQ(draws[0].z, (uint32_t)depth);
    ZTEST_CHECK_EQ(draws[0].rgba, 0x80808080u);
    ZTEST_CHECK_EQ(draws[1].is_sprite, 1);
    ZTEST_CHECK_EQ(draws[1].z, (uint32_t)(depth - 1));
    ZTEST_CHECK_EQ(draws[1].rgba, 0x80181818u);

    ZTEST_END();
}
