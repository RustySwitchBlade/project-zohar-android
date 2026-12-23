/* Game sites that divide or take a square root where the console's float unit and IEEE differ:
 * the console has no infinity and no NaN (a division by zero gives the largest finite float with
 * the sign of the quotient, a square root takes the magnitude, and a conversion of an
 * out-of-range float to an integer saturates). Each case below gave infinity or NaN on the host
 * before the site followed the console, and still gives the plain result where nothing
 * overflows.
 *
 * The helpers of zgs_console_float.h are checked against a table of special inputs and the
 * rules written in that header.
 *
 * The test needs no game data. */
#include "shared.h"
#include "main/act_1.h"
#include "main/enemy_1.h"
#include "enemy_1.h"
#include "main/xgl_2.h"
#include "nml_model_set.h"
#include "ov01/calc.h"
#include "ov12/rg_geom_ball.h"
#include "engine/zgs_console_float.h"
#include "engine/zgs_vec.h"
#include "zohar/zlog.h"
#include "zohar/zrt.h"

#include <float.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/time.h>

#undef printf

void x1_Get_One_Step(float length, const Vector4 *source, const Vector4 *destination, Vector4 *output);
float x1_xglAsin(float value);

static int failures;
static int checks;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            printf("FAILED line %d: %s\n", __LINE__, #condition);                                                      \
        }                                                                                                              \
    } while (0)

static int finite4(const Vector4 *v) {
    return isfinite(v->x) && isfinite(v->y) && isfinite(v->z) && isfinite(v->w);
}

/* main/get.c: an enemy that stands on its step limit takes a step of 0. */
static void test_one_step(void) {
    Vector4 source = {3.0f, 1.0f, -2.0f, 1.0f};
    Vector4 destination = source;
    Vector4 away = {6.0f, 1.0f, 2.0f, 1.0f};
    Vector4 output;

    x1_Get_One_Step(0.5f, &source, &destination, &output);
    CHECK(finite4(&output));
    CHECK(output.x == 0.0f && output.y == 0.0f && output.z == 0.0f && output.w == 1.0f);
    /* A distance of 5 along (3, 4): the plain step. */
    x1_Get_One_Step(0.5f, &source, &away, &output);
    CHECK(fabsf(output.x - 0.3f) < 1e-6f && fabsf(output.z - 0.4f) < 1e-6f);
}

/* main/look.c: the arc sine of a matrix element rounded just past 1. */
static void test_asin(void) {
    float above = nextafterf(1.0f, 2.0f);
    float at_one = x1_xglAsin(1.0f);
    float result = x1_xglAsin(above);

    CHECK(isfinite(result));
    CHECK(fabsf(result - at_one) < 1e-3f);
    CHECK(fabsf(x1_xglAsin(0.5f) - 0.5235988f) < 1e-3f);
}

/* ov01/calc.c: a battle path of one frame has a segment step of 0. */
static void test_spline_one_frame(void) {
    static Vector4 points[5] = {{0, 0, 0, 1}, {1, 0, 0, 1}, {2, 0, 0, 1}, {3, 0, 0, 1}, {4, 0, 0, 1}};
    CalcSpline spline;
    Vector4 out = {7.0f, 8.0f, 9.0f, 1.0f};
    uint64_t reports = zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG);
    int mode;

    for (mode = 0; mode <= 3; mode++) {
        if (mode == 2)
            continue;
        x1_calcSplineInit(&spline, points, 5, 1);
        out.x = 7.0f;
        CHECK(x1_calcSpline(&spline, &out, mode) == 0);
        CHECK(finite4(&out) && out.x == 7.0f);
        /* The next frame ends the curve on its last point. */
        CHECK(x1_calcSpline(&spline, &out, mode) == 1);
        CHECK(out.x == 4.0f);
    }
    CHECK(zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG) == reports + 1);
    /* A longer path: the plain evaluation. */
    x1_calcSplineInit(&spline, points, 5, 9);
    spline.frame = 4;
    CHECK(x1_calcSpline(&spline, &out, 0) == 0);
    CHECK(fabsf(out.x - 2.0f) < 1e-5f);
}

/* ---- The helpers against the rules of zgs_console_float.h ---- */

static float from_bits(uint32_t bits) {
    float value;
    memcpy(&value, &bits, 4);
    return value;
}

static uint32_t to_bits(float value) {
    uint32_t bits;
    memcpy(&bits, &value, 4);
    return bits;
}

static void test_helper_rules(void) {
    /* R1: the reading of special words. */
    static const struct {
        uint32_t word;
        double value;
    } readings[] = {
        {0x7f800000u, 0x1p128},
        {0xff800000u, -0x1p128},
        {0x7fc00000u, 1.5 * 0x1p128},
        {0xffc00000u, -1.5 * 0x1p128},
        {0x7fffffffu, (2.0 - 0x1p-23) * 0x1p128},
        {0x00000001u, 0.0},
        {0x807fffffu, -0.0},
        {0x3f800000u, 1.0},
        {0x00800000u, 0x1p-126},
    };
    /* R5: conversions. */
    static const struct {
        uint32_t word;
        int32_t value;
    } conversions[] = {
        {0x7f800000u, INT32_MAX}, {0xff800000u, INT32_MIN}, {0x7fc00000u, INT32_MAX}, {0xffc00000u, INT32_MIN},
        {0x4f000000u, INT32_MAX}, {0xcf000000u, INT32_MIN}, {0x7f7fffffu, INT32_MAX}, {0xbfc00000u, -1},
        {0x3fc00000u, 1},         {0x4effffffu, 2147483520},
    };
    static const float values[] = {1.0f, -3.25f, 0.1f, 1e30f, -7e-20f, 123456.789f, 0.0f, -0.0f};
    size_t i;
    size_t a;
    size_t b;

    for (i = 0; i < sizeof(readings) / sizeof(readings[0]); i++) {
        double value = zgs_console_value(from_bits(readings[i].word));
        CHECK(value == readings[i].value && signbit(value) == signbit(readings[i].value));
    }
    CHECK(zgs_console_is_wide(from_bits(0x7f800000u)) && zgs_console_is_wide(from_bits(0xffc00000u)));
    CHECK(!zgs_console_is_wide(FLT_MAX) && !zgs_console_is_wide(0.0f));
    for (i = 0; i < sizeof(conversions) / sizeof(conversions[0]); i++)
        CHECK(zgs_console_to_int(from_bits(conversions[i].word)) == conversions[i].value);

    /* R2: overflow clamps, also in the console's own range. */
    CHECK(zgs_console_mul(FLT_MAX, 2.0f) == FLT_MAX);
    CHECK(zgs_console_mul(-FLT_MAX, 2.0f) == -FLT_MAX);
    CHECK(zgs_console_add(FLT_MAX, FLT_MAX) == FLT_MAX);
    CHECK(zgs_console_sub(-FLT_MAX, FLT_MAX) == -FLT_MAX);
    CHECK(zgs_console_wide_mul(ZGS_CONSOLE_MAX, 2.0) == ZGS_CONSOLE_MAX);
    CHECK(zgs_console_round(0x1p-130) == 0.0);
    /* A word the host calls NaN times 0 is 0, not NaN. */
    CHECK(zgs_console_mul(from_bits(0x7fc00000u), 0.0f) == 0.0f);
    CHECK(zgs_console_mul(from_bits(0xffc00000u), 0.5f) == -0x1.8p127f);
    CHECK(zgs_console_mul(from_bits(0xffc00000u), 2.0f) == -FLT_MAX);
    CHECK(zgs_console_sub(from_bits(0x7f800000u), from_bits(0x7f800000u)) == 0.0f);

    /* R3: division by zero. */
    CHECK(zgs_console_div(1.0f, 0.0f) == FLT_MAX);
    CHECK(zgs_console_div(-1.0f, 0.0f) == -FLT_MAX);
    CHECK(zgs_console_div(1.0f, -0.0f) == -FLT_MAX);
    CHECK(zgs_console_div(0.0f, 0.0f) == FLT_MAX);
    CHECK(zgs_console_div(-0.0f, 0.0f) == -FLT_MAX);
    CHECK(zgs_console_div(-0.0f, -0.0f) == FLT_MAX);
    CHECK(zgs_console_wide_div(-ZGS_CONSOLE_MAX, -1.5 * 0x1p128) == zgs_console_round((2.0 - 0x1p-23) / 1.5));
    CHECK(zgs_console_div(1e10f, -1e-30f) == -FLT_MAX);

    /* R4: the square root of the magnitude. */
    CHECK(zgs_console_sqrt(-4.0f) == 2.0f);
    CHECK(isfinite(zgs_console_sqrt(from_bits(0xffc00000u))));

    /* R5 and the conversions made of it. */
    CHECK(zgs_console_to_int(FLT_MAX) == INT32_MAX && zgs_console_to_int(-FLT_MAX) == INT32_MIN);
    CHECK(zgs_console_to_uint(-5.0f) == 0xfffffffbu);
    CHECK(zgs_console_to_uint(3000000000.0f) == 3000000000u);
    CHECK(zgs_console_to_uint(FLT_MAX) == 0xffffffffu);
    CHECK(zgs_console_to_uint(-FLT_MAX) == 0x80000000u);
    {
        /* A plain conversion to int of the game code (zohar_console_casts). */
        volatile float large = 1e20f;

        CHECK((int)large == INT32_MAX && (int)-large == INT32_MIN && (int)(large - large) == 0);
    }

    /* The functions of the C library outside their domain. */
    CHECK(zgs_console_asin(1.5f) == FLT_MAX && zgs_console_asin(-1.5f) == FLT_MAX);
    CHECK(zgs_console_acos(1.5f) == FLT_MAX && zgs_console_acos(from_bits(0xffc00000u)) == FLT_MAX);
    CHECK(zgs_console_asin(0.5f) == asinf(0.5f) && zgs_console_acos(-1.0f) == acosf(-1.0f));
    CHECK(zgs_console_fmod(3.0f, 0.0f) == FLT_MAX && zgs_console_fmod(7.5f, 2.0f) == 1.5f);
    CHECK(zgs_console_library_sqrt(-4.0f) == FLT_MAX && zgs_console_library_sqrt(4.0f) == 2.0f);

    /* R6: every word compares, in the order of R1. */
    CHECK(zgs_console_lt(1.0f, from_bits(0x7fc00000u)));
    CHECK(zgs_console_lt(from_bits(0xffc00000u), -FLT_MAX));
    CHECK(zgs_console_lt(FLT_MAX, from_bits(0x7f800000u)));
    CHECK(zgs_console_eq(0.0f, -0.0f) && zgs_console_le(-0.0f, 0.0f));
    CHECK(zgs_console_eq(from_bits(0x7fc00000u), from_bits(0x7fc00000u)));
    CHECK(!zgs_console_le(from_bits(0x7fc00000u), 1.0f));

    /* Ordinary operands give the host's bits. */
    for (a = 0; a < sizeof(values) / sizeof(values[0]); a++)
        for (b = 0; b < sizeof(values) / sizeof(values[0]); b++) {
            float x = values[a];
            float y = values[b];
            volatile float sum = x + y;
            volatile float difference = x - y;
            volatile float product = x * y;

            CHECK(to_bits(zgs_console_add(x, y)) == to_bits(sum));
            CHECK(to_bits(zgs_console_sub(x, y)) == to_bits(difference));
            CHECK(to_bits(zgs_console_mul(x, y)) == to_bits(product) || !isfinite(product));
            if (y != 0.0f) {
                volatile float quotient = x / y;
                CHECK(to_bits(zgs_console_div(x, y)) == to_bits(quotient) || !isfinite(quotient));
            }
            CHECK(zgs_console_lt(x, y) == (x < y));
            CHECK(zgs_console_le(x, y) == (x <= y));
            CHECK(zgs_console_eq(x, y) == (x == y));
        }
}

/* ---- main/nml_model_set.c and zgs_vec.h: the alpha sort ends for any distance ---- */

static void sort_timeout(int signal_number) {
    (void)signal_number;
    printf("FAILED: the alpha sort did not end (%d failures before it)\n", failures);
    fflush(stdout);
    _Exit(1);
}

static void test_alpha_sort(void) {
    /* Far to near in the console's order: the NaN word (1.5 * 2^128), the infinity word
     * (2^128), 3, 2, 1, then the negative NaN word. */
    static const int expected[6] = {1, 5, 2, 4, 0, 3};
    float distances[6] = {1.0f, 0.0f, 3.0f, 0.0f, 2.0f, 0.0f};
    Vector4 camera = {0.0f, 0.0f, 0.0f, 1.0f};
    Vector4 point = {3.0f, 4.0f, 12.0f, 1.0f};
    Vector4 lost = {0.0f, 0.0f, 0.0f, 1.0f};
    struct itimerval timer;
    NmlEntryGroupInfo info;
    int i;

    memset(&timer, 0, sizeof(timer));
    distances[1] = from_bits(0x7fc00000u);
    distances[3] = from_bits(0xffc00000u);
    distances[5] = from_bits(0x7f800000u);
    CHECK(x1_nmlModelGroupSetDistances(distances, 6) == 6);
    signal(SIGALRM, sort_timeout);
    timer.it_value.tv_sec = 10;
    setitimer(ITIMER_REAL, &timer, 0);
    x1_nmlModelGroupSort();
    timer.it_value.tv_sec = 0;
    setitimer(ITIMER_REAL, &timer, 0);
    for (i = 0; i < 6; i++) {
        CHECK(x1_nmlModelGroupInfo(1, i, &info) == 0);
        CHECK(info.firstSlot == expected[i]);
    }
    x1_nmlModelGroupSetDistances(distances, 0);

    /* The distance itself: a NaN or infinite position gives a clamped distance. */
    CHECK(zgs_vec_distance_squared_xyz(camera, point) == 169.0f);
    lost.x = from_bits(0x7fc00000u);
    CHECK(zgs_vec_distance_squared_xyz(camera, lost) == FLT_MAX);
    lost.x = from_bits(0x7f800000u);
    lost.y = from_bits(0x7f800000u);
    CHECK(zgs_vec_distance_squared_xyz(lost, lost) == 0.0f);
    point.x = 1e30f;
    CHECK(zgs_vec_distance_squared_xyz(camera, point) == FLT_MAX);
}

/* ---- main/xgl_2.c: the inverse of a matrix of scale 0 ---- */

static void test_singular_inverse(void) {
    Matrix4 source = {{0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}, {1, 2, 3, 1}};
    Matrix4 scaled = {{2, 0, 0, 0}, {0, 4, 0, 0}, {0, 0, 8, 0}, {2, 4, 8, 1}};
    Matrix4 inverse;
    int row;
    int column;
    int finite = 1;

    x1_xglMatrixInverse(inverse, source);
    for (row = 0; row < 4; row++)
        for (column = 0; column < 4; column++)
            finite &= isfinite(inverse[row][column]) != 0;
    CHECK(finite);
    CHECK(inverse[0][0] == 0.0f && inverse[1][1] == 0.0f && inverse[3][0] == 0.0f && inverse[3][3] == 1.0f);
    /* An ordinary matrix: the plain inverse. */
    x1_xglMatrixInverse(inverse, scaled);
    CHECK(inverse[0][0] == 0.5f && inverse[1][1] == 0.25f && inverse[2][2] == 0.125f);
    CHECK(inverse[3][0] == -1.0f && inverse[3][1] == -1.0f && inverse[3][2] == -1.0f);
}

/* ---- ov12/rg_geom_ball.c: two balls with the same motion ---- */

static void test_parallel_balls(void) {
    RgGeomBall first;
    RgGeomBall second;
    RgGeomBallContact contact;

    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));
    memset(&contact, 0, sizeof(contact));
    first.point.oldPosition[3] = first.point.position[3] = 1.0f;
    second.point.oldPosition[3] = second.point.position[3] = 1.0f;
    first.point.position[0] = 1.0f;
    second.point.oldPosition[2] = 2.0f;
    second.point.position[0] = 1.0f;
    second.point.position[2] = 2.0f;
    x1_RgGeomBallCheckBall(&first, &second, &contact);
    /* The console's 0 / 0 makes s 1: the contact is at the end of both motions. */
    CHECK(isfinite(contact.distance) && contact.distance == 2.0f);
    CHECK(contact.position1[0] == 1.0f && contact.position2[0] == 1.0f && contact.position2[2] == 2.0f);
}

/* ---- main/get.c: a B-spline mover of speed 0 ---- */

static void test_spline_speed_zero(void) {
    static Vector4 points[4] = {{0, 0, 0, 1}, {4, 0, 0, 1}, {4, 0, 4, 1}, {0, 0, 4, 1}};
    static Actor mover;
    Vector4 out;

    memset(&mover, 0, sizeof(mover));
    mover.number = 0;
    mover.enemy.move_speed = 0.0f;
    x1_enepc[0].spline_parameter = 1;
    x1_GetBSplineLoopDummy(1, 4, 128, points, &out, &mover);
    /* 0x7fffffff kept in a short is -1, as on the console. IEEE's infinity gave 0. */
    CHECK(x1_enepc[0].hit_limit == -1);
    CHECK(isfinite(out.x) && isfinite(out.z));
    mover.enemy.move_speed = 0.5f;
    x1_GetBSplineLoopDummy(1, 4, 128, points, &out, &mover);
    CHECK(x1_enepc[0].hit_limit == 8);
}

/* ---- R8: the adder without guard bits, and the edge test of UnduCheckSub ---- */

static void test_aligned_adder(void) {
    /* Triangle 118 of the camera zone layer of MC_KUK12.id and the locator of entrance 1 of
     * cf2120: the point (1, -7) lies on the edge from A to B. */
    volatile float px = 1.0f, pz = -7.0f;
    volatile float ax = 0.602551997f, az = -7.0f, bx = 1.76999998f, bz = -7.0f;
    float plain;
    float aligned;

    plain = px * az + ax * bz + bx * pz - px * bz - ax * pz - bx * az;
    aligned = zgs_console_add_aligned(px * az, ax * bz);
    aligned = zgs_console_add_aligned(aligned, bx * pz);
    aligned = zgs_console_sub_aligned(aligned, px * bz);
    aligned = zgs_console_sub_aligned(aligned, ax * pz);
    aligned = zgs_console_sub_aligned(aligned, bx * az);
    /* IEEE sums toward zero leave a positive rest and the point falls outside the triangle. */
    CHECK(plain == 0x1p-20f);
    CHECK(aligned == 0.0f);

    /* The smaller operand loses the bits below the larger one's last mantissa bit. */
    CHECK(zgs_console_align(1.0f + 0x1p-23f, 2.0f) == 1.0f);
    CHECK(zgs_console_align(-(1.0f + 0x1p-23f), 2.0f) == -1.0f);
    CHECK(zgs_console_align(0x1p-30f, 1.0f) == 0.0f);
    CHECK(zgs_console_align(1.0f + 0x1p-23f, 1.5f) == 1.0f + 0x1p-23f);
    CHECK(zgs_console_add_aligned(1.0f, 0x1p-24f) == 1.0f);
    CHECK(zgs_console_add_aligned(1.0f, -0x1p-24f) == 1.0f);
    /* IEEE toward zero: 1 - 2^-24 is below 1 and truncates to the float under 1. */
    CHECK(1.0f - (volatile float)0x1p-24f == 1.0f - 0x1p-24f);
    CHECK(zgs_console_add_aligned(3.0f, 5.0f) == 8.0f);
    {
        volatile float largest = FLT_MAX;

        CHECK(zgs_console_add_aligned(largest, largest) == FLT_MAX);
    }

    /* The shared side test gives the console's zero on the measured edge, and the exact sign
     * away from it. */
    CHECK(zgs_console_orient(px, pz, ax, az, bx, bz) == 0.0f);
    CHECK(zgs_console_orient(1.0f, -6.0f, ax, az, bx, bz) > 0.0f);
    CHECK(zgs_console_orient(1.0f, -8.0f, ax, az, bx, bz) < 0.0f);
    CHECK(zgs_console_orient(0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f) == -1.0f);

    /* Pleroma (cf0820) patrol waypoint (-5.08, -5.20) lies on the shared z = -5.20 edge of
     * triangles 94 and 347 of MC_PRO02: positive products caused the R8 adder to return +2^-19
     * for both triangles, leaving a hole that stuck patrolling soldiers on that corner. */
    CHECK(zgs_console_orient(-5.08f, -5.20f, -2.0f, -5.20f, -6.0f, -5.20f) == 0.0f);
    CHECK(zgs_console_orient(-5.08f, -5.20f, -6.0f, -5.20f, -2.0f, -5.20f) == 0.0f);
    CHECK(zgs_console_orient(-5.08f, -5.10f, -2.0f, -5.20f, -6.0f, -5.20f) < 0.0f);
    CHECK(zgs_console_orient(-5.08f, -5.30f, -2.0f, -5.20f, -6.0f, -5.20f) > 0.0f);
}

int main(void) {
    zrt_float_mode_enter();
    test_aligned_adder();
    test_one_step();
    test_asin();
    test_spline_one_frame();
    test_helper_rules();
    test_singular_inverse();
    test_parallel_balls();
    test_spline_speed_zero();
    /* Last: with the host's comparison it never ends, and its timer ends the test. */
    test_alpha_sort();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
