/* The projection of world effects by the render services (zohar/zr_effects.h) against the game's
 * own arithmetic: the sprite particles' projection as the effect code computed it with the vector
 * functions of zgs_vec.h (kept here as the reference), and the effect objects' and trails' points
 * through x1_MMathRotTransPersClip. Every vertex must be the same bit for bit, and the rules the
 * same: a quad dropped when a corner is outside its w, a camera-facing quad divided by its first
 * corner's w with q 1, a strip's point outside when its divided x, y or z leaves -1 to 1, the
 * depth clamped for quads and cut to 24 bits for strips. Also the positions of the frame before
 * through another camera. Runs in the game's float mode. Needs no game data and no device. */
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "shared.h"
#include "engine/zgs_vec.h"
#include "zohar/zr_effects.h"
#include "zohar/zrt.h"

#undef printf

int x1_MMathRotTransPersClip(Vector4 *destination, const StudioCamera *camera, const Matrix4 *matrix,
                             const Vector4 *point);

static int checks;
static int failures;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            if (failures < 20)                                                                                         \
                printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                            \
        }                                                                                                              \
    } while (0)

/* The drawing origin of the game's picture in sixteenths of a pixel. */
#define ORIGIN_X 0x7000
#define ORIGIN_Y 0x7200

static uint32_t seed = 12345;

static float random_in(float low, float high) {
    seed = seed * 1103515245u + 12345u;
    return low + (high - low) * (float)((seed >> 8) & 0xFFFF) / 65535.0f;
}

/* A camera like the game's: a view turned and moved, through a frustum widened 8 times. */
static void make_camera(Matrix4 clip, StudioCamera *camera, float yaw, float pitch, Vector4 position) {
    Matrix4 view, frustum;
    Vector4 low = {-0.0364f * 8.0f * 1.143f, -0.0364f * 8.0f, 0.01f, 0.0f};
    Vector4 high = {0.0364f * 8.0f * 1.143f, 0.0364f * 8.0f, 99000.0f, 0.0f};

    zgs_vec_matrix_identity(view);
    zgs_vec_matrix_rotate_y(view, yaw);
    zgs_vec_matrix_rotate_x(view, pitch);
    zgs_vec_set_row(view, 3, position);
    zgs_vec_matrix_invert(view);
    zgs_vec_matrix_identity(frustum);
    zgs_vec_matrix_frustum(frustum, low, high);
    zgs_vec_mul_matrix(clip, frustum, view);
    memset(camera, 0, sizeof(*camera));
    camera->screenScale = zgs_vec_make(2048.0f, -2048.0f * 0.875f, -8388607.5f, 0.0f);
    camera->screenOffset = zgs_vec_make(2048.0f, 2048.0f, 8388607.5f, 0.0f);
}

static void make_view(ZrViewParams *view, const Matrix4 clip, const StudioCamera *camera, uint32_t id) {
    memset(view, 0, sizeof(*view));
    memcpy(view->clip_matrix, clip, sizeof(view->clip_matrix));
    memcpy(view->screen_scale, &camera->screenScale, sizeof(view->screen_scale));
    memcpy(view->screen_offset, &camera->screenOffset, sizeof(view->screen_offset));
    view->draw_origin[0] = ORIGIN_X / 16;
    view->draw_origin[1] = ORIGIN_Y / 16;
    view->camera.id = id;
}

/* ---- The game's sprite projection, as the effect code computed it ---- */

static void screen_corner(int32_t screen[3], const StudioCamera *camera, Vector4 corner) {
    float x = camera->screenOffset.x + corner.x * camera->screenScale.x;
    float y = camera->screenOffset.y + corner.y * camera->screenScale.y;
    float z = camera->screenOffset.z + corner.z * camera->screenScale.z;

    screen[0] = zgs_vec_to_fixed(x, 4);
    screen[1] = zgs_vec_to_fixed(y, 4);
    screen[2] = zgs_vec_to_fixed(z, 0);
}

static void corner_vertex(Zr2dVertex *vertex, const int32_t screen[3], unsigned int rgba, float s, float t, float q) {
    int32_t z = screen[2];

    memset(vertex, 0, sizeof(*vertex));
    vertex->x = (int)((uint32_t)screen[0] - (uint32_t)ORIGIN_X);
    vertex->y = (int)((uint32_t)screen[1] - (uint32_t)ORIGIN_Y);
    vertex->z = z < 0 ? 0u : (z > 0xFFFFFF ? 0xFFFFFFu : (unsigned int)z);
    vertex->rgba = rgba;
    vertex->s = s;
    vertex->t = t;
    vertex->q = q;
    vertex->fog = 255;
}

/* Returns 1 when the sprite is drawn. facing: all corners by the first corner's w, q 1. */
static int game_sprite(const Matrix4 clip, const StudioCamera *camera, const Matrix4 rows, const Vector4 corners[4],
                       int facing, unsigned int rgba, Zr2dVertex out[4]) {
    Matrix4 projection;
    Vector4 projected[4];
    int32_t screen[4][3];
    uint32_t flags = 0;
    float q[4];
    int i;

    zgs_vec_mul_matrix(projection, clip, rows);
    for (i = 0; i < 4; i++) {
        projected[i] = zgs_vec_apply_point(projection, corners[i]);
        flags = zgs_vec_clip_push(flags, zgs_vec_clip_judgement(projected[i], projected[i].w));
    }
    for (i = 0; i < 4; i++) {
        q[i] = zgs_vec_quotient(1.0f, facing ? projected[0].w : projected[i].w);
        screen_corner(screen[i], camera, zgs_vec_scale_xyz(projected[i], q[i]));
        corner_vertex(&out[i], screen[i], rgba, (float)(i & 1), (float)(i >> 1), facing ? 1.0f : q[i]);
    }
    return flags == 0;
}

static int same_vertex(const Zr2dVertex *a, const Zr2dVertex *b) {
    return a->x == b->x && a->y == b->y && a->z == b->z && a->rgba == b->rgba && memcmp(&a->s, &b->s, 4) == 0 &&
           memcmp(&a->t, &b->t, 4) == 0 && memcmp(&a->q, &b->q, 4) == 0 && a->fog == b->fog;
}

static int quads_drawn, quads_dropped, points_outside;

static void check_quad(const Matrix4 clip, const StudioCamera *camera, const ZrViewParams *view, const Matrix4 rows,
                       const Vector4 corners[4], int facing) {
    Zr2dVertex expected[4], got[4];
    ZrEffectVertex in[4];
    int drawn, kept, i;

    for (i = 0; i < 4; i++) {
        memcpy(in[i].position, &corners[i], sizeof(in[i].position));
        in[i].s = (float)(i & 1);
        in[i].t = (float)(i >> 1);
        in[i].rgba = 0x80402010u;
    }
    drawn = game_sprite(clip, camera, rows, corners, facing, 0x80402010u, expected);
    kept = zr_effect_project_quad(view, &rows[0][0], in, facing ? ZR_EFFECT_FACING : 0, got);
    CHECK(drawn == kept);
    for (i = 0; i < 4; i++)
        CHECK(same_vertex(&expected[i], &got[i]));
    if (drawn)
        quads_drawn++;
    else
        quads_dropped++;
}

/* A sprite's rows as the effect code builds them: an orientation through a rotation, placed at a
 * position and scaled. */
static void random_rows(Matrix4 rows, Vector4 at) {
    zgs_vec_matrix_identity(rows);
    zgs_vec_matrix_rotate_y(rows, random_in(-3.0f, 3.0f));
    zgs_vec_matrix_rotate_z(rows, random_in(-3.0f, 3.0f));
    zgs_vec_matrix_scale(rows, zgs_vec_make(random_in(0.1f, 3.0f), random_in(0.1f, 3.0f), random_in(0.1f, 3.0f), 1.0f));
    zgs_vec_set_row(rows, 3, at);
}

static void test_quads(void) {
    Matrix4 clip;
    StudioCamera camera;
    ZrViewParams view;
    int n, i;

    make_camera(clip, &camera, 0.4f, -0.2f, zgs_vec_make(1.5f, 2.0f, 9.0f, 1.0f));
    make_view(&view, clip, &camera, 9);
    for (n = 0; n < 20000; n++) {
        Matrix4 rows;
        Vector4 corners[4];
        /* Points around the camera: most in view, some beside it, behind it or on its plane. */
        Vector4 at = zgs_vec_make(random_in(-30.0f, 30.0f), random_in(-20.0f, 20.0f), random_in(-60.0f, 20.0f), 1.0f);

        random_rows(rows, at);
        zgs_vec_quad_corners(corners, zgs_vec_make(random_in(-1.0f, 1.0f), random_in(-1.0f, 1.0f), 0.0f, 1.0f),
                            random_in(0.01f, 4.0f), random_in(0.01f, 4.0f), 0, n & 1 ? 1 : 2);
        check_quad(clip, &camera, &view, rows, corners, n & 2);
    }
    /* Special cases: a corner on the camera's plane (w 0), a sprite far beyond the guard band
     * whose screen position saturates, corners that are not numbers, and minus zero. */
    {
        Matrix4 rows;
        Vector4 corners[4];
        float specials[] = {0.0f, -0.0f, 1e30f, -1e30f, NAN, 1e-40f};

        for (i = 0; i < (int)(sizeof(specials) / sizeof(specials[0])); i++) {
            zgs_vec_matrix_identity(rows);
            zgs_vec_set_row(rows, 3, zgs_vec_make(specials[i], 1.0f, 9.0f, 1.0f));
            zgs_vec_quad_corners(corners, zgs_vec_make(0.0f, 0.0f, 0.0f, 1.0f), 1.0f, specials[i], 0, 1);
            check_quad(clip, &camera, &view, rows, corners, 0);
            check_quad(clip, &camera, &view, rows, corners, 1);
        }
    }
}

/* ---- Strips: the effect objects' and trails' points through the game's helper ---- */

static void test_strips(void) {
    Matrix4 clip;
    StudioCamera camera;
    ZrViewParams view;
    enum { COUNT = 64 };
    int n, i;

    make_camera(clip, &camera, -1.1f, 0.3f, zgs_vec_make(-4.0f, 1.0f, 3.0f, 1.0f));
    make_view(&view, clip, &camera, 9);
    for (n = 0; n < 400; n++) {
        ZrEffectVertex points[COUNT];
        Zr2dVertex got[COUNT];
        uint8_t outside[COUNT];
        int outside_count = 0;
        int counted;

        for (i = 0; i < COUNT; i++) {
            Vector4 p = zgs_vec_make(random_in(-40.0f, 40.0f), random_in(-30.0f, 30.0f), random_in(-80.0f, 30.0f),
                                    n % 3 == 0 ? random_in(0.5f, 1.5f) : 1.0f);
            if (n == 0 && i < 6) {
                float specials[] = {0.0f, NAN, 1e30f, -1e30f, -0.0f, 1e-40f};
                p.x = specials[i];
            }
            memcpy(points[i].position, &p, sizeof(points[i].position));
            points[i].s = random_in(0.0f, 4.0f);
            points[i].t = (float)(i & 1);
            points[i].rgba = 0x20406080u + (uint32_t)i;
        }
        counted = zr_effect_project_strip(&view, points, COUNT, got, outside);
        for (i = 0; i < COUNT; i++) {
            Vector4 screen, p;
            int32_t fixed[4];
            Zr2dVertex expected;
            int clipped;

            memcpy(&p, points[i].position, sizeof(p));
            clipped = x1_MMathRotTransPersClip(&screen, &camera, (const Matrix4 *)clip, &p);
            memcpy(fixed, &screen, sizeof(fixed));
            /* Signed sixteenths less the origin, without 16-bit GS wraparound, depth cut to 24 bits. */
            memset(&expected, 0, sizeof(expected));
            expected.x = (int)((uint32_t)fixed[0] - (uint32_t)ORIGIN_X);
            expected.y = (int)((uint32_t)fixed[1] - (uint32_t)ORIGIN_Y);
            expected.z = (unsigned int)fixed[2] & 0xFFFFFFu;
            expected.rgba = points[i].rgba;
            expected.s = points[i].s;
            expected.t = points[i].t;
            expected.q = 1.0f;
            expected.fog = 255;
            CHECK(same_vertex(&expected, &got[i]));
            CHECK((clipped != 0) == (outside[i] != 0));
            outside_count += clipped != 0;
        }
        CHECK(counted == outside_count);
        points_outside += outside_count;
    }
}

/* ---- Positions of the frame before ---- */

static int near_value(float a, double b, double tolerance) {
    return fabs((double)a - b) <= tolerance;
}

static void test_previous(void) {
    Matrix4 clip, before_clip;
    StudioCamera camera, before;
    ZrViewParams view, previous;
    ZrGpuMotion motion[4];
    ZrEffectVertex corners[4];
    Zr2dVertex now[4];
    Matrix4 rows;
    int moved = 0;
    int i;

    make_camera(clip, &camera, 0.2f, 0.0f, zgs_vec_make(0.0f, 1.0f, 10.0f, 1.0f));
    make_camera(before_clip, &before, 0.25f, 0.02f, zgs_vec_make(0.3f, 1.0f, 10.5f, 1.0f));
    make_view(&view, clip, &camera, 3);
    make_view(&previous, before_clip, &before, 3);
    zgs_vec_matrix_identity(rows);
    zgs_vec_set_row(rows, 3, zgs_vec_make(0.5f, 1.5f, 2.0f, 1.0f));
    for (i = 0; i < 4; i++) {
        memset(&corners[i], 0, sizeof(corners[i]));
        corners[i].position[0] = (i & 1) ? 0.5f : -0.5f;
        corners[i].position[1] = (i & 2) ? -0.5f : 0.5f;
    }
    /* The same camera gives the vertex's own position, without the cut to sixteenths. */
    CHECK(zr_effect_project_quad(&view, &rows[0][0], corners, 0, now) == 1);
    zr_effect_previous_quad(&view, &rows[0][0], corners, 0, motion);
    for (i = 0; i < 4; i++) {
        CHECK(near_value(motion[i].x, now[i].x / 16.0, 1.0 / 16.0));
        CHECK(near_value(motion[i].y, now[i].y / 16.0, 1.0 / 16.0));
        CHECK(near_value(motion[i].q, now[i].q, 1e-6));
    }
    /* The camera of the frame before: the world corner through its matrix, in double. */
    zr_effect_previous_quad(&previous, &rows[0][0], corners, 0, motion);
    for (i = 0; i < 4; i++) {
        double world[4] = {corners[i].position[0] + 0.5, corners[i].position[1] + 1.5, 2.0, 1.0};
        double p[4];
        int lane;

        for (lane = 0; lane < 4; lane++)
            p[lane] = world[0] * before_clip[0][lane] + world[1] * before_clip[1][lane] +
                      world[2] * before_clip[2][lane] + world[3] * before_clip[3][lane];
        CHECK(near_value(motion[i].x, 2048.0 + p[0] / p[3] * 2048.0 - ORIGIN_X / 16, 1e-2));
        CHECK(near_value(motion[i].y, 2048.0 + p[1] / p[3] * (-2048.0 * 0.875) - ORIGIN_Y / 16, 1e-2));
        CHECK(near_value(motion[i].q, 1.0 / p[3], 1e-6));
        moved = moved || fabs(motion[i].x - now[i].x / 16.0) > 0.5;
    }
    CHECK(moved);
    /* A facing quad keeps q 1. Without a camera there is no position. */
    zr_effect_previous_quad(&previous, &rows[0][0], corners, ZR_EFFECT_FACING, motion);
    for (i = 0; i < 4; i++)
        CHECK(motion[i].q == 1.0f);
    zr_effect_previous_quad(0, &rows[0][0], corners, 0, motion);
    for (i = 0; i < 4; i++)
        CHECK(motion[i].q == 0.0f);
}

/* Widescreen cameras scale screen_scale.x past 2048 so valid in-view coordinates (|x/w| <= 1) can
 * land below 0 or above 4096 in GS space; they must keep their true signed coordinates instead of
 * wrapping modulo 4096 across the screen. */
static void test_widescreen_no_wrap(void) {
    ZrViewParams view;
    float identity[16];
    ZrEffectVertex corners[4];
    Zr2dVertex out[4];
    uint8_t outside[4];
    int i;

    memset(&view, 0, sizeof(view));
    memset(identity, 0, sizeof(identity));
    identity[0] = identity[5] = identity[10] = identity[15] = 1.0f;
    memcpy(view.clip_matrix, identity, sizeof(identity));
    view.screen_scale[0] = 2728.0f; /* 16:9 widescreen (682 / 512 * 2048) */
    view.screen_scale[1] = -1792.0f;
    view.screen_scale[2] = -8388607.5f;
    view.screen_offset[0] = 2048.0f;
    view.screen_offset[1] = 2048.0f;
    view.screen_offset[2] = 8388607.5f;
    view.draw_origin[0] = 2048 - 341;
    view.draw_origin[1] = 2048 - 224;

    /* Left side of the guard band: x = -0.90 -> 2048 - 2455.2 = -407.2 px (< 0 in GS space). */
    for (i = 0; i < 4; i++) {
        memset(&corners[i], 0, sizeof(corners[i]));
        corners[i].position[0] = (i & 1) ? -0.80f : -0.90f;
        corners[i].position[1] = (i & 2) ? 0.10f : -0.10f;
        corners[i].position[2] = 0.0f;
        corners[i].position[3] = 1.0f;
    }
    CHECK(zr_effect_project_quad(&view, identity, corners, 0, out) == 1);
    for (i = 0; i < 4; i++)
        CHECK(out[i].x < 0);
    CHECK(out[0].x < out[1].x);
    CHECK(zr_effect_project_strip(&view, corners, 4, out, outside) == 0);
    for (i = 0; i < 4; i++) {
        CHECK(outside[i] == 0);
        CHECK(out[i].x < 0);
    }

    /* Right side of the guard band: x = +0.90 -> 2048 + 2455.2 = 4503.2 px (> 4096 in GS space). */
    for (i = 0; i < 4; i++)
        corners[i].position[0] = (i & 1) ? 0.90f : 0.80f;
    CHECK(zr_effect_project_quad(&view, identity, corners, 0, out) == 1);
    for (i = 0; i < 4; i++)
        CHECK(out[i].x > 682 * 16);
    CHECK(out[0].x < out[1].x);
    CHECK(zr_effect_project_strip(&view, corners, 4, out, outside) == 0);
    for (i = 0; i < 4; i++) {
        CHECK(outside[i] == 0);
        CHECK(out[i].x > 682 * 16);
    }
}

int main(void) {
    zrt_float_mode_enter();
    test_quads();
    test_strips();
    test_previous();
    test_widescreen_no_wrap();
    printf("%d quads drawn, %d dropped, %d strip points outside\n", quads_drawn, quads_dropped, points_outside);
    CHECK(quads_drawn > 1000 && quads_dropped > 1000 && points_outside > 1000);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
