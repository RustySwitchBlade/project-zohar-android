/*
 * Episode II: battle effect textured squares (ov01/m_ef_draw.h) resolve their textures through the
 * effect image mapper (x2_effect_texture), scale ST by st_scale, and skip drawing when no texture
 * is found instead of falling back to an untextured solid square.
 */
#include "ov01/m_ef_draw.h"
#include "ztest.h"

#include <math.h>
#include <string.h>

static int fake_frame_storage;
static int fake_image_storage;
static ZrFrame *const fake_frame = (ZrFrame *)&fake_frame_storage;
static ZrImage *const fake_image = (ZrImage *)&fake_image_storage;

static int effect_texture_calls;
static uint64_t effect_texture_last_tex0;
static int effect_texture_succeed;
static float effect_texture_scale[2];

static int draw_texture_word_calls;

static int layer_begin_calls;
static int layer_end_calls;
static int last_layer;
static int in_layer;

static int set_state_calls;
static ZrState last_state;

static int strip_calls;
static int strip_layer_active;
static int strip_count;
static Zr2dVertex strip_vertices[8];

ZrFrame *x2_frame_current(void) {
    return fake_frame;
}

void x2_frame_layer_begin(int layer) {
    layer_begin_calls++;
    last_layer = layer;
    in_layer = 1;
}

void x2_frame_layer_end(void) {
    layer_end_calls++;
    in_layer = 0;
}

int x2_effect_texture(ZrState *state, uint64_t tex0, float st_scale[2]) {
    effect_texture_calls++;
    effect_texture_last_tex0 = tex0;
    if (!effect_texture_succeed) {
        state->texture.kind = ZR_TEXTURE_NONE;
        state->texture.image = 0;
        return 0;
    }
    state->texture.kind = ZR_TEXTURE_IMAGE;
    state->texture.image = fake_image;
    state->texture_alpha = 1;
    state->texture_function = ZR_TFX_MODULATE;
    st_scale[0] = effect_texture_scale[0];
    st_scale[1] = effect_texture_scale[1];
    return 1;
}

int x2_draw_texture_word(ZrState *state, uint64_t tex0, int *width, int *height) {
    (void)state;
    (void)tex0;
    (void)width;
    (void)height;
    draw_texture_word_calls++;
    return 0;
}

void zr_2d_set_state(ZrFrame *frame, const ZrState *state) {
    ZTEST_CHECK(frame == fake_frame);
    set_state_calls++;
    last_state = *state;
}

void zr_2d_strip(ZrFrame *frame, const Zr2dVertex *vertices, int count) {
    ZTEST_CHECK(frame == fake_frame);
    strip_calls++;
    strip_layer_active = in_layer;
    strip_count = count;
    if (count > 0 && count <= 8) {
        memcpy(strip_vertices, vertices, (size_t)count * sizeof(Zr2dVertex));
    }
}

static void reset_recorders(void) {
    effect_texture_calls = 0;
    effect_texture_last_tex0 = 0;
    draw_texture_word_calls = 0;
    layer_begin_calls = 0;
    layer_end_calls = 0;
    last_layer = -1;
    in_layer = 0;
    set_state_calls = 0;
    memset(&last_state, 0, sizeof(last_state));
    strip_calls = 0;
    strip_layer_active = 0;
    strip_count = 0;
    memset(strip_vertices, 0, sizeof(strip_vertices));
}

static void set_corner(Vector4 *out, int x, int y, int z) {
    int words[4] = {x, y, z, 0};

    memcpy(out, words, sizeof(words));
}

int main(void) {
    MEfDraw draw;
    Vector4 corners[4];
    const float st[4][2] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}};
    const unsigned int rgba[4] = {0x80u, 0x80u, 0x80u, 0x40u};
    const u64 tex0 = 0x2000088414500000ULL | 0x3C30ULL;

    x2_sRender.reso.frame_width = 512;
    x2_sRender.reso.frame_height = 448;
    mefDrawSetup(&draw, MEF_GS_TEST_1_ATE_ATST_GREATER_ZGEQUAL, MEF_GS_ZBUF_1_NO_DEPTH_WRITE,
                 MEF_GS_ALPHA_1_ADDITIVE_FIX);
    mefDrawSetTextureMode(&draw, 96, 5);
    set_corner(&corners[0], (draw.origin_x + 10) << 4, (draw.origin_y + 20) << 4, 100);
    set_corner(&corners[1], (draw.origin_x + 30) << 4, (draw.origin_y + 20) << 4, 100);
    set_corner(&corners[2], (draw.origin_x + 10) << 4, (draw.origin_y + 40) << 4, 100);
    set_corner(&corners[3], (draw.origin_x + 30) << 4, (draw.origin_y + 40) << 4, 100);

    /* Zero texture word: skipped without touching either texture lookup or emitting a strip. */
    reset_recorders();
    effect_texture_succeed = 1;
    mefDrawTexturedSquare(&draw, 0, corners, st, rgba);
    ZTEST_CHECK_EQ(effect_texture_calls, 0);
    ZTEST_CHECK_EQ(draw_texture_word_calls, 0);
    ZTEST_CHECK_EQ(strip_calls, 0);

    /* Missing effect texture: looked up via x2_effect_texture and skipped rather than drawn white. */
    reset_recorders();
    effect_texture_succeed = 0;
    mefDrawTexturedSquare(&draw, tex0, corners, st, rgba);
    ZTEST_CHECK_EQ(effect_texture_calls, 1);
    ZTEST_CHECK(effect_texture_last_tex0 == tex0);
    ZTEST_CHECK_EQ(draw_texture_word_calls, 0);
    ZTEST_CHECK_EQ(strip_calls, 0);
    ZTEST_CHECK_EQ(draw.state.texture.kind, ZR_TEXTURE_NONE);

    /* Resolved effect texture: drawn in ZR_LAYER_EFFECTS with scaled UVs and draw->state intact. */
    reset_recorders();
    effect_texture_succeed = 1;
    effect_texture_scale[0] = 0.5f;
    effect_texture_scale[1] = 0.25f;
    mefDrawTexturedSquare(&draw, tex0, corners, st, rgba);
    ZTEST_CHECK_EQ(effect_texture_calls, 1);
    ZTEST_CHECK(effect_texture_last_tex0 == tex0);
    ZTEST_CHECK_EQ(draw_texture_word_calls, 0);
    ZTEST_CHECK_EQ(layer_begin_calls, 1);
    ZTEST_CHECK_EQ(layer_end_calls, 1);
    ZTEST_CHECK_EQ(last_layer, ZR_LAYER_EFFECTS);
    ZTEST_CHECK_EQ(set_state_calls, 1);
    ZTEST_CHECK_EQ(last_state.texture.kind, ZR_TEXTURE_IMAGE);
    ZTEST_CHECK(last_state.texture.image == fake_image);
    ZTEST_CHECK_EQ(strip_calls, 1);
    ZTEST_CHECK_EQ(strip_layer_active, 1);
    ZTEST_CHECK_EQ(strip_count, 4);
    ZTEST_CHECK_EQ(strip_vertices[0].x, 10 << 4);
    ZTEST_CHECK_EQ(strip_vertices[0].y, 20 << 4);
    ZTEST_CHECK_EQ(strip_vertices[3].x, 30 << 4);
    ZTEST_CHECK_EQ(strip_vertices[3].y, 40 << 4);
    ZTEST_CHECK_EQ(strip_vertices[0].z, 100u);
    ZTEST_CHECK_EQ(strip_vertices[0].rgba, 0x40808080u);
    ZTEST_CHECK(fabsf(strip_vertices[0].s - 0.0f) < 1e-6f);
    ZTEST_CHECK(fabsf(strip_vertices[0].t - 0.0f) < 1e-6f);
    ZTEST_CHECK(fabsf(strip_vertices[1].s - 0.5f) < 1e-6f);
    ZTEST_CHECK(fabsf(strip_vertices[1].t - 0.0f) < 1e-6f);
    ZTEST_CHECK(fabsf(strip_vertices[2].s - 0.0f) < 1e-6f);
    ZTEST_CHECK(fabsf(strip_vertices[2].t - 0.25f) < 1e-6f);
    ZTEST_CHECK(fabsf(strip_vertices[3].s - 0.5f) < 1e-6f);
    ZTEST_CHECK(fabsf(strip_vertices[3].t - 0.25f) < 1e-6f);
    ZTEST_CHECK(fabsf(strip_vertices[0].q - 1.0f) < 1e-6f);
    ZTEST_CHECK_EQ(strip_vertices[0].fog, 255u);
    ZTEST_CHECK_EQ(draw.state.texture.kind, ZR_TEXTURE_NONE);
    ZTEST_CHECK(draw.state.texture.image == 0);

    ZTEST_END();
}
