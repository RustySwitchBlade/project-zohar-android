/* The vector math of the Episode I code: the routines of the resident vector unit program, the
 * math module on top of them, and the camera, light and studio modules.
 *
 * Every result is compared with a reference that is computed here in double precision from
 * the documented operation. The program runs in the float mode of the game threads. A
 * standalone program: it returns non-zero when a check fails.
 *
 * A matrix in memory is four rows of four floats. The vector unit program holds one row per
 * register and treats it as a column, so the memory row i is the column i of the matrix in
 * the usual notation, and row 3 is the translation. The references below work on the memory
 * layout: the product of two matrices is "first right, then left" for a row vector. */
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "common.h"
#include "shared.h"
#include "main/xgl_2.h"
#include "xgl_2.h"
#include "main/xgl_camera.h"
#include "main/xgl_light.h"
#include "main/xgl_studio.h"
#include "main/outer_product.h"
#include "main/transform_vector.h"
#include "quadword.h"
#include "engine/zgs_vec.h"
#include "zohar/zrt.h"

typedef struct XglCamera XglCamera;
typedef struct XglCameraScreen XglCameraScreen;
#include "xgl_camera.h"

#undef printf

#define PI 3.14159265358979323846

static int checks;
static int failures;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                                \
        }                                                                                                              \
    } while (0)

/* ---- Stand-ins for the parts of the game this test does not link ---- */

/* The render state: the screen size as two signed halfwords at +4 and +6. */
struct {
    unsigned char unmodeled_00[4];
    short width;
    short height;
    unsigned char unmodeled_08[0x54];
} x1_sRender;

/* Two pad records of 0x68 bytes: held buttons at +0x28, pressed at +0x2a, the stick
 * magnitudes at +0x60 and the signed stick values at +0x64. */
struct TestPad {
    unsigned char unmodeled_00[0x28];
    unsigned short held;
    unsigned short pressed;
    unsigned char unmodeled_2c[0x34];
    unsigned char analog_magnitude[4];
    signed char analog_signed[4];
} x1_PadData[2];

/* The display environment: the display register at +0x18. */
struct {
    unsigned char unmodeled_00[0x18];
    int64_t display;
    unsigned char unmodeled_20[0x30];
} x1_DispEnv;

int x1_StudioEntrySkip;

void x1_xglSleep(void) {}
void x1_xglYield(void) {}
int x1_StepDrawTick = 1;
float x1_StepFrameDt = 1.0f;
int x1_xglStepRoundTick(void) {
    return 1;
}

/* The current matrix helpers of the matrix print file, which align.c calls after the part
 * that is checked here. */
void x1_CUR_MATRIX_Unit(void) {}
void x1_CUR_MATRIX_Get(Matrix4 matrix) {
    (void)matrix;
}
void x1_CUR_MATRIX_Rx4s(const int *angle) {
    (void)angle;
}
void x1_CUR_MATRIX_Ry4s(const int *angle) {
    (void)angle;
}
void x1_CUR_MATRIX_Rz4s(const int *angle) {
    (void)angle;
}

/* Functions of the ported files that no shared header declares. */
void x1_xglPlaneParameter(Vector4 *destination, const Vector4 *p0, const Vector4 *p1, const Vector4 *p2);
float x1_xglPointLength(const Vector4 *point1, const Vector4 *point2);
float x1_xglPointLengthXZ(const Vector4 *point1, const Vector4 *point2);
float x1_xglRotTransPers(Vector4 *out, Matrix4 matrix, Vector4 *point, int cameraId);
void x1_xglMatrixRotV(Matrix *destination, Matrix *source, Vector4 *axis, float angle);
void x1_xglMatrixRotX(Matrix4 destination, const Matrix4 source, float angle);
void x1_xglMatrixRotY(Matrix4 destination, const Matrix4 source, float angle);
void x1_xglMatrixRotZ(Matrix4 destination, const Matrix4 source, float angle);
void x1_xglMatrixFrustum(Matrix *destination, Matrix *source, float left, float right, float bottom, float top,
                         float nearPlane, float farPlane);
void x1_xglQuaternion2Matrix(Matrix4 destination, const Vector4 *quaternion);
void x1_xglQuaternionInterpolateLinear(Vector4 *destination, const Vector4 *left, const Vector4 *right,
                                       float left_weight, float right_weight);
void x1_xglMemCopy64(void *destination, const void *source, int count);
void x1_xglMemCopy64b(void *destination, const void *source, int count);
void x1_xglMemCopy16(void *destination, const void *source, int count);
void x1_xglMemCopy16b(void *destination, const void *source, int count);
void x1_xglMemCopy8(void *destination, const void *source, int count);
void x1_xglMemCopy8b(void *destination, const void *source, int count);
void x1_xglMemCopy4(void *destination, const void *source, int count);
void x1_xglMemCopy4b(void *destination, const void *source, int count);
void x1_xglMemCopy2(void *destination, const void *source, int count);
void x1_xglMemCopy2b(void *destination, const void *source, int count);
void x1_xglGeometryInit(void);
int x1_xglCameraTravelProc(StudioCamera *studio);
void x1_xglCameraMoveOffset(StudioCamera *camera, Vector4 *offset);
void x1_xglLightInit(StudioLight *lightSet);
void x1_xglLightDirection(StudioLight *lightSet, unsigned int index, const Vector4 *source);
void x1_alignXAxisEuler(const Vector4 *direction, Vector4 *euler);
void x1_CalcCrossPoint(const Vector4 *first, const Vector4 *second, const Vector4 *third, const Vector4 *fourth,
                       Vector4 *cross_point);
float x1_CalcLength(const Vector4 *first, const Vector4 *second, const Vector4 *third);
void x1_transformVector2(Vector4 *destination, const Vector4 *vectors, int count, TransformParams *params);

/* ---- References in double precision ---- */

typedef double DMat[4][4];
typedef float FMat[4][4] __attribute__((aligned(16)));
typedef Vector4 Vec __attribute__((aligned(16)));

static void d_unit(DMat m) {
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            m[i][j] = i == j ? 1.0 : 0.0;
}

static void d_from(DMat d, FMat f) {
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            d[i][j] = f[i][j];
}

/* d = the matrix "left, then right applied before it": row i of d is row i of right taken
 * through left. This is what xglMatrixMul(d, left, right) and the matrix stack compute. */
static void d_mul(DMat d, DMat left, DMat right) {
    DMat t;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            t[i][j] = 0.0;
            for (int k = 0; k < 4; k++)
                t[i][j] += right[i][k] * left[k][j];
        }
    memcpy(d, t, sizeof(t));
}

/* d = v as a row vector through m. */
static void d_apply(double d[4], DMat m, const double v[4]) {
    double t[4];
    for (int j = 0; j < 4; j++) {
        t[j] = 0.0;
        for (int k = 0; k < 4; k++)
            t[j] += v[k] * m[k][j];
    }
    memcpy(d, t, sizeof(t));
}

static void d_translation(DMat m, double x, double y, double z) {
    d_unit(m);
    m[3][0] = x;
    m[3][1] = y;
    m[3][2] = z;
}

static void d_rot_x(DMat m, double a) {
    d_unit(m);
    m[1][1] = cos(a);
    m[1][2] = sin(a);
    m[2][1] = -sin(a);
    m[2][2] = cos(a);
}

static void d_rot_y(DMat m, double a) {
    d_unit(m);
    m[0][0] = cos(a);
    m[0][2] = -sin(a);
    m[2][0] = sin(a);
    m[2][2] = cos(a);
}

static void d_rot_z(DMat m, double a) {
    d_unit(m);
    m[0][0] = cos(a);
    m[0][1] = sin(a);
    m[1][0] = -sin(a);
    m[1][1] = cos(a);
}

/* The rotation by a about the unit axis (x, y, z): row j is the image of the unit vector j. */
static void d_rot_axis(DMat m, double x, double y, double z, double a) {
    double axis[3] = {x, y, z};
    double c = cos(a), s = sin(a);
    d_unit(m);
    for (int j = 0; j < 3; j++) {
        double unit[3] = {j == 0, j == 1, j == 2};
        double cross[3] = {axis[1] * unit[2] - axis[2] * unit[1], axis[2] * unit[0] - axis[0] * unit[2],
                           axis[0] * unit[1] - axis[1] * unit[0]};
        for (int i = 0; i < 3; i++)
            m[j][i] = (1.0 - c) * axis[j] * axis[i] + c * unit[i] + s * cross[i];
    }
}

static void d_frustum(DMat m, double l, double r, double b, double t, double n, double f) {
    memset(m, 0, sizeof(DMat));
    m[0][0] = 2.0 * n / (r - l);
    m[1][1] = 2.0 * n / (t - b);
    m[2][0] = (r + l) / (r - l);
    m[2][1] = (t + b) / (t - b);
    m[2][2] = -(f + n) / (f - n);
    m[2][3] = -1.0;
    m[3][2] = -2.0 * f * n / (f - n);
}

/* The inverse by elimination with pivoting. */
static void d_inverse(DMat d, DMat source) {
    double a[4][8];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 8; j++)
            a[i][j] = j < 4 ? source[i][j] : (j - 4 == i ? 1.0 : 0.0);
    for (int c = 0; c < 4; c++) {
        int pivot = c;
        for (int r = c + 1; r < 4; r++)
            if (fabs(a[r][c]) > fabs(a[pivot][c]))
                pivot = r;
        for (int j = 0; j < 8; j++) {
            double t = a[c][j];
            a[c][j] = a[pivot][j];
            a[pivot][j] = t;
        }
        double scale = a[c][c];
        for (int j = 0; j < 8; j++)
            a[c][j] /= scale;
        for (int r = 0; r < 4; r++) {
            if (r == c)
                continue;
            double factor = a[r][c];
            for (int j = 0; j < 8; j++)
                a[r][j] -= factor * a[c][j];
        }
    }
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            d[i][j] = a[i][j + 4];
}

static int close_to(double value, double expected, double tolerance) {
    return fabs(value - expected) <= tolerance * (1.0 + fabs(expected));
}

static int mat_close(FMat m, DMat expected, double tolerance) {
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            if (!close_to(m[i][j], expected[i][j], tolerance)) {
                printf("  element [%d][%d]: %.9g, expected %.9g\n", i, j, (double)m[i][j], expected[i][j]);
                return 0;
            }
    return 1;
}

static int vec_close(const Vector4 *v, double x, double y, double z, double w, double tolerance) {
    int ok = close_to(v->x, x, tolerance) && close_to(v->y, y, tolerance) && close_to(v->z, z, tolerance) &&
             close_to(v->w, w, tolerance);
    if (!ok)
        printf("  vector (%.9g, %.9g, %.9g, %.9g), expected (%.9g, %.9g, %.9g, %.9g)\n", (double)v->x, (double)v->y,
               (double)v->z, (double)v->w, x, y, z, w);
    return ok;
}

static int same_bits(const void *left, const void *right, size_t size) {
    return memcmp(left, right, size) == 0;
}

static int32_t int_bits(float value) {
    int32_t bits;
    memcpy(&bits, &value, 4);
    return bits;
}

/* A matrix with no special structure: a rotation, a scale and a translation. */
static FMat sample_a = {
    {0.36f, 0.48f, -0.8f, 0.0f}, {-0.8f, 0.6f, 0.0f, 0.0f}, {0.96f, 1.28f, 1.2f, 0.0f}, {3.0f, -2.0f, 5.0f, 1.0f}};
static FMat sample_b = {
    {1.5f, 0.25f, 0.0f, 0.0f}, {-0.5f, 2.0f, 0.75f, 0.0f}, {0.125f, -1.0f, 1.0f, 0.0f}, {-4.0f, 0.5f, 2.0f, 1.0f}};
/* All sixteen elements in use. */
static FMat sample_full = {
    {1.0f, 2.0f, 3.0f, 4.0f}, {-2.0f, 0.5f, 1.5f, -1.0f}, {0.25f, -3.0f, 2.0f, 0.5f}, {7.0f, -6.0f, 5.0f, 1.5f}};

/* ---- Sine and cosine ---- */

static double sweep_sine(double low, double high, int steps, int cosine) {
    double worst = 0.0;
    for (int i = 0; i <= steps; i++) {
        float angle = (float)(low + (high - low) * i / steps);
        float result = cosine ? x1_xglCos(angle) : x1_xglSin(angle);
        double expected = cosine ? cos((double)angle) : sin((double)angle);
        double error = fabs((double)result - expected);
        if (error > worst)
            worst = error;
    }
    return worst;
}

static void test_sine_cosine(void) {
    /* The routine in single precision with truncating arithmetic. Without a reduction step
     * the nine operations of the sum each lose up to one unit in the last place. */
    double core = sweep_sine(-PI / 2 * 0.999, PI / 2 * 0.999, 400000, 0);
    /* With the reduction r = angle - n * pi: the single-precision pi is 8.7e-8 above pi, and
     * the product n * pi is truncated. Both grow with n. */
    double sine_turn = sweep_sine(-2 * PI, 2 * PI, 800000, 0);
    double cosine_turn = sweep_sine(-2 * PI, 2 * PI, 800000, 1);
    double sine_far = sweep_sine(-100.0, 100.0, 800000, 0);
    double cosine_far = sweep_sine(-100.0, 100.0, 800000, 1);
    printf("sine: worst error on [-pi/2, pi/2]: %.3g\n", core);
    printf("sine: worst error on [-2pi, 2pi]: %.3g, cosine: %.3g\n", sine_turn, cosine_turn);
    printf("sine: worst error on [-100, 100]: %.3g, cosine: %.3g\n", sine_far, cosine_far);
    CHECK(core < 4.0e-7);
    CHECK(sine_turn < 8.0e-7);
    CHECK(cosine_turn < 8.0e-7);
    /* At 100 radians n is 32: 32 * 8.7e-8 = 2.8e-6 from pi alone, plus up to one unit in the
     * last place of 100 (7.6e-6) from the truncated product. */
    CHECK(sine_far < 1.2e-5);
    CHECK(cosine_far < 1.2e-5);

    /* Exact cases. */
    CHECK(x1_xglSin(0.0f) == 0.0f);
    CHECK(x1_xglSin(-0.5f) == -x1_xglSin(0.5f));
    float result = zgs_vec_sin(0.75f);
    CHECK(close_to(result, sin(0.75), 2e-7));
    CHECK(result == x1_xglSin(0.75f));
    result = zgs_vec_cos(-0.25f);
    CHECK(close_to(result, cos(0.25), 2e-7));
    /* The cosine is the sine of the angle plus a quarter turn. */
    CHECK(result == zgs_vec_sin(-0.25f + 1.5707963268f));
    /* n = 1 is odd: the result is negated, so sin(3) is positive and close to sin(3). */
    CHECK(close_to(x1_xglSin(3.0f), sin(3.0), 3e-7) && close_to(x1_xglSin(6.0f), sin(6.0), 3e-7));

    /* The arc tangent of the math module, a polynomial as well. */
    double worst = 0.0;
    for (int i = 0; i < 3600; i++) {
        double a = -PI + 2 * PI * (i + 0.5) / 3600;
        float y = (float)(3.0 * sin(a)), x = (float)(3.0 * cos(a));
        double error = fabs((double)x1_xglAtan2(y, x) - atan2((double)y, (double)x));
        if (error > worst)
            worst = error;
    }
    printf("arc tangent: worst error around the circle: %.3g\n", worst);
    CHECK(worst < 2e-6);
}

/* ---- The matrix and vector functions of the math module ---- */

static void test_matrix_functions(void) {
    FMat result;
    DMat a, b, expected;
    d_from(a, sample_a);
    d_from(b, sample_b);

    /* Multiply. */
    x1_xglMatrixMul((Matrix *)result, (Matrix *)sample_a, (Matrix *)sample_b);
    d_mul(expected, a, b);
    CHECK(mat_close(result, expected, 1e-6));
    /* The destination may be an operand. */
    FMat in_place;
    memcpy(in_place, sample_a, sizeof(FMat));
    x1_xglMatrixMul((Matrix *)in_place, (Matrix *)in_place, (Matrix *)sample_b);
    CHECK(same_bits(in_place, result, sizeof(FMat)));

    /* Transform of a vector, all four lanes. */
    Vec v = {1.5f, -2.0f, 0.25f, 1.0f}, out;
    double dv[4] = {1.5, -2.0, 0.25, 1.0}, dout[4];
    x1_xglVectorMulMat(&out, sample_full, &v);
    DMat full;
    d_from(full, sample_full);
    d_apply(dout, full, dv);
    CHECK(vec_close(&out, dout[0], dout[1], dout[2], dout[3], 1e-6));

    /* Transpose and inverse. */
    x1_xglMatrixReverse(result, sample_full);
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            CHECK(result[i][j] == sample_full[j][i]);
    x1_xglMatrixInverse(result, sample_a);
    d_inverse(expected, a);
    CHECK(mat_close(result, expected, 1e-5));

    /* Scale and translate. */
    float scale[4] = {2.0f, 3.0f, -1.0f, 1.0f};
    x1_xglMatrixScale(result, sample_a, scale);
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            CHECK(result[i][j] == sample_a[i][j] * scale[i]);
    float move[4] = {1.0f, 2.0f, 3.0f, 1.0f};
    DMat t;
    x1_xglMatrixTrans(result, sample_a, move);
    d_translation(t, 1.0, 2.0, 3.0);
    d_mul(expected, a, t);
    CHECK(mat_close(result, expected, 1e-6));

    /* Rotations. */
    DMat r;
    x1_xglMatrixRotX(result, sample_a, 0.7f);
    d_rot_x(r, 0.7f);
    d_mul(expected, a, r);
    CHECK(mat_close(result, expected, 2e-6));
    x1_xglMatrixRotY(result, sample_a, -1.9f);
    d_rot_y(r, -1.9f);
    d_mul(expected, a, r);
    CHECK(mat_close(result, expected, 2e-6));
    x1_xglMatrixRotZ(result, sample_a, 2.6f);
    d_rot_z(r, 2.6f);
    d_mul(expected, a, r);
    CHECK(mat_close(result, expected, 2e-6));
    Vec axis = {0.6f, -0.48f, 0.64f, 1.0f};
    x1_xglMatrixRotV((Matrix *)result, (Matrix *)sample_a, &axis, 1.1f);
    d_rot_axis(r, axis.x, axis.y, axis.z, 1.1f);
    d_mul(expected, a, r);
    CHECK(mat_close(result, expected, 2e-6));

    /* Frustum. */
    x1_xglMatrixFrustum((Matrix *)result, (Matrix *)sample_a, -0.4f, 0.6f, -0.3f, 0.2f, 0.5f, 200.0f);
    d_frustum(r, -0.4f, 0.6f, -0.3f, 0.2f, 0.5f, 200.0f);
    d_mul(expected, a, r);
    CHECK(mat_close(result, expected, 2e-6));

    /* Lengths, on the square root of the unit. */
    Vec p = {3.0f, 4.0f, 12.0f, 9.0f}, q = {1.0f, 1.0f, 1.0f, 1.0f};
    float length = 0.0f;
    x1_xglVectorLength(&length, &p);
    CHECK(length == 13.0f);
    CHECK(close_to(x1_xglPointLength(&p, &q), sqrt(4.0 + 9.0 + 121.0), 1e-6));
    CHECK(close_to(x1_xglPointLengthXZ(&p, &q), sqrt(4.0 + 121.0), 1e-6));

    /* Normalize: w is copied, and a zero vector stays zero as on the console. */
    Vec n;
    x1_xglVectorNormal(&n, &p);
    CHECK(vec_close(&n, 3.0 / 13.0, 4.0 / 13.0, 12.0 / 13.0, 9.0, 1e-6));
    Vec zero = {0.0f, 0.0f, 0.0f, 2.0f};
    x1_xglVectorNormal(&n, &zero);
    CHECK(n.x == 0.0f && n.y == 0.0f && n.z == 0.0f && n.w == 2.0f);

    /* The plane through three points: the unit normal and minus its product with a point. */
    Vec p0 = {1.0f, 0.0f, 2.0f, 1.0f}, p1 = {4.0f, 0.0f, 2.0f, 1.0f}, p2 = {4.0f, 5.0f, 2.0f, 1.0f}, plane;
    x1_xglPlaneParameter(&plane, &p0, &p1, &p2);
    CHECK(vec_close(&plane, 0.0, 0.0, 1.0, -2.0, 1e-6));

    /* Quaternion to matrix: the rotation by 2 * acos(w) about the axis of (x, y, z). */
    double half = 0.45;
    Vec quaternion = {(float)(0.6 * sin(half)), (float)(-0.48 * sin(half)), (float)(0.64 * sin(half)),
                      (float)cos(half)};
    x1_xglQuaternion2Matrix(result, &quaternion);
    d_rot_axis(expected, 0.6, -0.48, 0.64, 2 * half);
    CHECK(mat_close(result, expected, 1e-6));
    /* And back. */
    float back[4];
    x1_xglMatrix2Quaternion(back, (const Matrix *)result);
    CHECK(close_to(back[0], quaternion.x, 1e-6) && close_to(back[1], quaternion.y, 1e-6) &&
          close_to(back[2], quaternion.z, 1e-6) && close_to(back[3], quaternion.w, 1e-6));

    /* The blend of two quaternions, normalized. The second is negated when the two point
     * away from each other. */
    Vec qa = {0.0f, 0.0f, 0.0f, 1.0f}, qb = {0.0f, 0.6f, 0.0f, 0.8f}, blend;
    x1_xglQuaternionInterpolateLinear(&blend, &qa, &qb, 0.5f, 0.5f);
    double norm = sqrt(0.3 * 0.3 + 0.9 * 0.9);
    CHECK(vec_close(&blend, 0.0, 0.3 / norm, 0.0, 0.9 / norm, 1e-6));
    Vec qc = {0.0f, -0.6f, 0.0f, -0.8f};
    x1_xglQuaternionInterpolateLinear(&blend, &qa, &qc, 0.5f, 0.5f);
    CHECK(vec_close(&blend, 0.0, 0.3 / norm, 0.0, 0.9 / norm, 1e-6));

    /* Float to integer as the console's processor did it. */
    CHECK(x1_F2I(2.9f) == 2 && x1_F2I(-2.9f) == -2);
    CHECK(x1_F2I(3.0e9f) == INT32_MAX && x1_F2I(-3.0e9f) == INT32_MIN);
    CHECK(x1_I2F(-7) == -7.0f);
}

static void test_copies(void) {
    unsigned char source[256], destination[256];
    for (int i = 0; i < 256; i++)
        source[i] = (unsigned char)(i * 7 + 3);

    /* Forward copies start at the address, backward copies at the last unit. */
    memset(destination, 0, sizeof(destination));
    x1_xglMemCopy64(destination, source, 3);
    CHECK(memcmp(destination, source, 192) == 0 && destination[192] == 0);
    memset(destination, 0, sizeof(destination));
    x1_xglMemCopy16(destination, source, 5);
    CHECK(memcmp(destination, source, 80) == 0 && destination[80] == 0);
    memset(destination, 0, sizeof(destination));
    x1_xglMemCopy8(destination, source, 5);
    CHECK(memcmp(destination, source, 40) == 0 && destination[40] == 0);
    memset(destination, 0, sizeof(destination));
    x1_xglMemCopy4(destination, source, 5);
    CHECK(memcmp(destination, source, 20) == 0 && destination[20] == 0);
    memset(destination, 0, sizeof(destination));
    x1_xglMemCopy2(destination, source, 5);
    CHECK(memcmp(destination, source, 10) == 0 && destination[10] == 0);

    /* A 64-byte block of the backward copy is addressed by its last quadword. */
    memset(destination, 0, sizeof(destination));
    x1_xglMemCopy64b(destination + 64 + 48, source + 64 + 48, 1);
    CHECK(memcmp(destination + 64, source + 64, 64) == 0 && destination[63] == 0 && destination[128] == 0);
    memset(destination, 0, sizeof(destination));
    x1_xglMemCopy64b(destination + 128 + 48, source + 128 + 48, 2);
    CHECK(memcmp(destination + 64, source + 64, 128) == 0 && destination[63] == 0 && destination[192] == 0);
    memset(destination, 0, sizeof(destination));
    x1_xglMemCopy16b(destination + 64, source + 64, 3);
    CHECK(memcmp(destination + 32, source + 32, 48) == 0 && destination[31] == 0 && destination[80] == 0);
    memset(destination, 0, sizeof(destination));
    x1_xglMemCopy8b(destination + 64, source + 64, 3);
    CHECK(memcmp(destination + 48, source + 48, 24) == 0 && destination[47] == 0 && destination[72] == 0);
    memset(destination, 0, sizeof(destination));
    x1_xglMemCopy4b(destination + 64, source + 64, 3);
    CHECK(memcmp(destination + 56, source + 56, 12) == 0 && destination[55] == 0 && destination[68] == 0);
    memset(destination, 0, sizeof(destination));
    x1_xglMemCopy2b(destination + 64, source + 64, 3);
    CHECK(memcmp(destination + 60, source + 60, 6) == 0 && destination[59] == 0 && destination[66] == 0);
    /* An overlapping move up by one unit, which is what the backward loops are for. */
    memcpy(destination, source, sizeof(destination));
    x1_xglMemCopy16b(destination + 64, destination + 48, 4);
    CHECK(memcmp(destination + 16, source, 64) == 0);
}

/* ---- The matrix stack of the resident program ---- */

static void test_matrix_stack(void) {
    FMat saved, other;
    DMat a, b, r, expected;
    d_from(a, sample_a);
    d_from(b, sample_b);

    x1_xglMatrixStackUnit();
    x1_xglMatrixStackSave(saved);
    d_unit(expected);
    CHECK(mat_close(saved, expected, 0.0));

    /* Load and save move the current matrix of the stack. */
    x1_xglMatrixStackLoad(sample_full);
    x1_xglMatrixStackSave(saved);
    CHECK(same_bits(saved, sample_full, sizeof(FMat)));
    CHECK(same_bits(x1_xglMatrixStack.current, sample_full, sizeof(FMat)));

    /* Multiply: the same operations as xglMatrixMul, so the same bits. */
    x1_xglMatrixStackLoad(sample_a);
    x1_xglMatrixStackMul(sample_b);
    x1_xglMatrixStackSave(saved);
    d_mul(expected, a, b);
    CHECK(mat_close(saved, expected, 1e-6));
    x1_xglMatrixMul((Matrix *)other, (Matrix *)sample_a, (Matrix *)sample_b);
    CHECK(same_bits(saved, other, sizeof(FMat)));

    /* Reverse is the transpose of all sixteen elements. */
    x1_xglMatrixStackLoad(sample_full);
    x1_xglMatrixStackReverse();
    x1_xglMatrixStackSave(saved);
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            CHECK(saved[i][j] == sample_full[j][i]);

    /* Inverse of a matrix with a translation: against the reference, against the C function
     * of the math module, and the product with the original is the identity. */
    x1_xglMatrixStackLoad(sample_a);
    x1_xglMatrixStackInverse();
    x1_xglMatrixStackSave(saved);
    d_inverse(expected, a);
    CHECK(mat_close(saved, expected, 1e-5));
    x1_xglMatrixInverse(other, sample_a);
    DMat c_inverse;
    d_from(c_inverse, other);
    CHECK(mat_close(saved, c_inverse, 1e-5));
    x1_xglMatrixStackMul(sample_a);
    x1_xglMatrixStackSave(saved);
    d_unit(expected);
    CHECK(mat_close(saved, expected, 1e-5));
    /* A matrix without an inverse: the reciprocal of the determinant is the largest finite
     * value and no element becomes infinite or not a number. */
    FMat flat = {
        {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 2.0f, 3.0f, 1.0f}};
    x1_xglMatrixStackLoad(flat);
    x1_xglMatrixStackInverse();
    x1_xglMatrixStackSave(saved);
    CHECK(saved[2][2] == FLT_MAX && saved[0][0] == 0.0f && saved[3][2] == -FLT_MAX);
    CHECK(saved[0][3] == 0.0f && saved[1][3] == 0.0f && saved[2][3] == 0.0f && saved[3][3] == 1.0f);

    /* Scale: column i times factor i. */
    float scale[4] = {2.0f, 3.0f, -1.0f, 0.5f};
    x1_xglMatrixStackLoad(sample_full);
    x1_xglMatrixStackScale(scale);
    x1_xglMatrixStackSave(saved);
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            CHECK(saved[i][j] == sample_full[i][j] * scale[i]);

    /* Translate: only the last row changes. */
    float move[4] = {1.0f, 2.0f, 3.0f, 1.0f};
    DMat t;
    x1_xglMatrixStackLoad(sample_a);
    x1_xglMatrixStackTrans(move);
    x1_xglMatrixStackSave(saved);
    d_translation(t, 1.0, 2.0, 3.0);
    d_mul(expected, a, t);
    CHECK(mat_close(saved, expected, 1e-6));
    CHECK(same_bits(saved, sample_a, 48));

    /* The rotations about the coordinate axes: the same operations as the functions of the
     * math module, so the same bits. */
    x1_xglMatrixStackLoad(sample_a);
    x1_xglMatrixStackRotX(0.7f);
    x1_xglMatrixStackSave(saved);
    d_rot_x(r, 0.7f);
    d_mul(expected, a, r);
    CHECK(mat_close(saved, expected, 2e-6));
    x1_xglMatrixRotX(other, sample_a, 0.7f);
    CHECK(same_bits(saved, other, sizeof(FMat)));

    x1_xglMatrixStackLoad(sample_a);
    x1_xglMatrixStackRotY(-1.9f);
    x1_xglMatrixStackSave(saved);
    d_rot_y(r, -1.9f);
    d_mul(expected, a, r);
    CHECK(mat_close(saved, expected, 2e-6));
    x1_xglMatrixRotY(other, sample_a, -1.9f);
    CHECK(same_bits(saved, other, sizeof(FMat)));

    x1_xglMatrixStackLoad(sample_a);
    x1_xglMatrixStackRotZ(2.6f);
    x1_xglMatrixStackSave(saved);
    d_rot_z(r, 2.6f);
    d_mul(expected, a, r);
    CHECK(mat_close(saved, expected, 2e-6));
    x1_xglMatrixRotZ(other, sample_a, 2.6f);
    CHECK(same_bits(saved, other, sizeof(FMat)));

    /* The rotation about an axis. */
    Vec axis = {0.6f, -0.48f, 0.64f, 1.0f};
    x1_xglMatrixStackLoad(sample_a);
    x1_xglMatrixStackRotV(&axis.x, 1.1f);
    x1_xglMatrixStackSave(saved);
    d_rot_axis(r, axis.x, axis.y, axis.z, 1.1f);
    d_mul(expected, a, r);
    CHECK(mat_close(saved, expected, 2e-6));
    /* A quarter turn about Z takes X to Y. */
    Vec z_axis = {0.0f, 0.0f, 1.0f, 0.0f};
    x1_xglMatrixStackUnit();
    x1_xglMatrixStackRotV(&z_axis.x, (float)(PI / 2));
    x1_xglMatrixStackSave(saved);
    CHECK(close_to(saved[0][0], 0.0, 1e-6) && close_to(saved[0][1], 1.0, 1e-6) && close_to(saved[1][0], -1.0, 1e-6));

    /* The frustum. */
    x1_xglMatrixStackLoad(sample_a);
    x1_xglMatrixStackFrustum(-0.4f, 0.6f, -0.3f, 0.2f, 0.5f, 200.0f);
    x1_xglMatrixStackSave(saved);
    d_frustum(r, -0.4f, 0.6f, -0.3f, 0.2f, 0.5f, 200.0f);
    d_mul(expected, a, r);
    CHECK(mat_close(saved, expected, 2e-6));
    x1_xglMatrixStackUnit();
    x1_xglMatrixStackFrustum(-1.0f, 1.0f, -1.0f, 1.0f, 1.0f, 3.0f);
    x1_xglMatrixStackSave(saved);
    FMat symmetric = {
        {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -2.0f, -1.0f}, {0.0f, 0.0f, -3.0f, 0.0f}};
    CHECK(same_bits(saved, symmetric, sizeof(FMat)));

    /* A vector through the current matrix. */
    Vec v = {1.5f, -2.0f, 0.25f, 1.0f}, out;
    double dv[4] = {1.5, -2.0, 0.25, 1.0}, dout[4];
    DMat full;
    d_from(full, sample_full);
    x1_xglMatrixStackLoad(sample_full);
    x1_xglMatrixStackMulVector(&out, &v);
    d_apply(dout, full, dv);
    CHECK(vec_close(&out, dout[0], dout[1], dout[2], dout[3], 1e-6));
    Vec by_function;
    x1_xglVectorMulMat(&by_function, sample_full, &v);
    CHECK(same_bits(&out, &by_function, 16));

    /* Rotate, translate and project: x and y with 4 fraction bits, z whole, w = 1 / w. */
    Vec screen_scale = {320.0f, -224.0f, -1000.0f, 0.0f}, screen_offset = {2048.0f, 2048.0f, 5000.0f, 0.0f};
    x1_xglMatrixStackLoad(sample_full);
    x1_xglMatrixStackRTPS(&out, &v, &screen_scale, &screen_offset);
    double sx = dout[0] / dout[3] * 320.0 + 2048.0, sy = dout[1] / dout[3] * -224.0 + 2048.0;
    double sz = dout[2] / dout[3] * -1000.0 + 5000.0;
    CHECK(abs(int_bits(out.x) - (int32_t)(sx * 16.0)) <= 1);
    CHECK(abs(int_bits(out.y) - (int32_t)(sy * 16.0)) <= 1);
    CHECK(abs(int_bits(out.z) - (int32_t)sz) <= 1);
    CHECK(close_to(out.w, 1.0 / dout[3], 1e-6));
}

static void test_matrix_stack_push_pop(void) {
    FMat saved;
    FMat numbered[40];
    for (int n = 0; n < 40; n++)
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                numbered[n][i][j] = (float)(n * 100 + i * 4 + j);

    unsigned int base = x1_xglMatrixStack.top;
    CHECK(base < XGL_MATRIX_STACK_DEPTH);

    /* Three pushes and three pops, one of them of two matrices. */
    x1_xglMatrixStackLoad(numbered[0]);
    x1_xglMatrixStackPush();
    CHECK(x1_xglMatrixStack.top == ((base + 1) & 31));
    CHECK(same_bits(x1_xglMatrixStack.entries[base], numbered[0], sizeof(FMat)));
    /* The push leaves the current matrix as it is. */
    x1_xglMatrixStackSave(saved);
    CHECK(same_bits(saved, numbered[0], sizeof(FMat)));
    x1_xglMatrixStackLoad(numbered[1]);
    x1_xglMatrixStackPush();
    x1_xglMatrixStackLoad(numbered[2]);
    x1_xglMatrixStackPush();
    x1_xglMatrixStackLoad(numbered[3]);
    CHECK(x1_xglMatrixStack.top == ((base + 3) & 31));
    x1_xglMatrixStackPop(1);
    x1_xglMatrixStackSave(saved);
    CHECK(same_bits(saved, numbered[2], sizeof(FMat)));
    x1_xglMatrixStackPop(2);
    x1_xglMatrixStackSave(saved);
    CHECK(same_bits(saved, numbered[0], sizeof(FMat)));
    CHECK(x1_xglMatrixStack.top == base);

    /* Push and unit. */
    x1_xglMatrixStackLoad(numbered[5]);
    x1_xglMatrixStackPushUnit();
    x1_xglMatrixStackSave(saved);
    FMat unit = {
        {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    CHECK(same_bits(saved, unit, sizeof(FMat)));
    x1_xglMatrixStackPop(1);
    x1_xglMatrixStackSave(saved);
    CHECK(same_bits(saved, numbered[5], sizeof(FMat)));
    CHECK(x1_xglMatrixStack.top == base);

    /* The stack is a ring of 32 matrices: the 33rd push lands on the first. */
    for (int n = 0; n < 33; n++) {
        x1_xglMatrixStackLoad(numbered[n]);
        x1_xglMatrixStackPush();
    }
    CHECK(x1_xglMatrixStack.top == ((base + 1) & 31));
    x1_xglMatrixStackPop(1);
    x1_xglMatrixStackSave(saved);
    CHECK(same_bits(saved, numbered[32], sizeof(FMat)));
    x1_xglMatrixStackPop(31);
    x1_xglMatrixStackSave(saved);
    CHECK(same_bits(saved, numbered[1], sizeof(FMat)));
    /* One more goes below the first push and wraps to the slot of the 33rd. */
    x1_xglMatrixStackPop(1);
    x1_xglMatrixStackSave(saved);
    CHECK(same_bits(saved, numbered[32], sizeof(FMat)));
    x1_xglMatrixStackPop(31);
    CHECK(x1_xglMatrixStack.top == ((base + 1) & 31));
    x1_xglMatrixStackPop(1);
    CHECK(x1_xglMatrixStack.top == base);
}

/* ---- Lights ---- */

static void test_lights(void) {
    static StudioLight light;
    memset(&light, 0, sizeof(light));

    /* Init: ambient 1, the three lights dark and pointing along the normalized (1, 1, 1). */
    x1_xglLightInit(&light);
    double third = 1.0 / sqrt(3.0);
    CHECK(vec_close(&light.ambient_color, 1.0, 1.0, 1.0, 1.0, 0.0));
    for (int i = 0; i < 3; i++) {
        CHECK(vec_close(&light.lights[i].color, 0.0, 0.0, 0.0, 0.0, 0.0));
        CHECK(vec_close(&light.lights[i].direction, third, third, third, 1.0, 1e-6));
    }

    /* The two matrices of the light routine. */
    Vector4 ambient = {0.25f, 0.5f, 0.75f, 9.0f};
    Vector4 colors[3] = {{1.0f, 2.0f, 3.0f, 9.0f}, {4.0f, 5.0f, 6.0f, 9.0f}, {7.0f, 8.0f, 9.0f, 9.0f}};
    Vector4 directions[3] = {{0.1f, 0.2f, 0.3f, 9.0f}, {0.4f, 0.5f, 0.6f, 9.0f}, {0.7f, 0.8f, 0.9f, 9.0f}};
    light.ambient_color = ambient;
    for (int i = 0; i < 3; i++) {
        light.lights[i].color = colors[i];
        light.lights[i].direction = directions[i];
    }
    x1_xglLightCalcMatrix(&light);
    /* The direction matrix: row j holds coordinate j of the three directions. */
    const float *d[3] = {&directions[0].x, &directions[1].x, &directions[2].x};
    for (int j = 0; j < 3; j++) {
        for (int i = 0; i < 3; i++)
            CHECK(light.normal_matrix[j][i] == d[i][j]);
        CHECK(light.normal_matrix[j][3] == 0.0f);
    }
    CHECK(light.normal_matrix[3][0] == 0.0f && light.normal_matrix[3][1] == 0.0f && light.normal_matrix[3][2] == 0.0f &&
          light.normal_matrix[3][3] == 1.0f);
    /* The colour matrix: the three colours with w = 0, then the ambient colour with w = 1. */
    for (int i = 0; i < 3; i++) {
        CHECK(light.color_modifier_matrix[i][0] == colors[i].x && light.color_modifier_matrix[i][1] == colors[i].y &&
              light.color_modifier_matrix[i][2] == colors[i].z && light.color_modifier_matrix[i][3] == 0.0f);
    }
    CHECK(light.color_modifier_matrix[3][0] == 0.25f && light.color_modifier_matrix[3][1] == 0.5f &&
          light.color_modifier_matrix[3][2] == 0.75f && light.color_modifier_matrix[3][3] == 1.0f);
    /* The parameters are not changed. */
    CHECK(light.ambient_color.w == 9.0f && light.lights[2].direction.w == 9.0f);

    /* A direction from three angles: the third row of the rotations Z, Y, X in that order. */
    Vector4 angle = {0.3f, -0.8f, 1.7f, 1.0f};
    x1_xglLightAngle(&light, 1, &angle);
    DMat m, r;
    d_unit(m);
    d_rot_z(r, 1.7f);
    d_mul(m, m, r);
    d_rot_y(r, -0.8f);
    d_mul(m, m, r);
    d_rot_x(r, 0.3f);
    d_mul(m, m, r);
    CHECK(vec_close(&light.lights[1].direction, m[2][0], m[2][1], m[2][2], m[2][3], 2e-6));
    /* An index past the three lights is ignored. */
    Vector4 before = light.lights[2].direction;
    x1_xglLightAngle(&light, 3, &angle);
    x1_xglLightDirection(&light, 3, &angle);
    CHECK(same_bits(&before, &light.lights[2].direction, 16));

    /* The default set: the ambient and three intensities, and three directions from angles. */
    x1_xglLightSetDefault(&light);
    CHECK(vec_close(&light.ambient_color, 0.25, 0.25, 0.25, 1.0, 0.0));
    CHECK(vec_close(&light.lights[0].color, 0.8, 0.8, 0.8, 1.0, 1e-7));
    CHECK(vec_close(&light.lights[2].color, 0.5, 0.5, 0.5, 1.0, 0.0));
    for (int i = 0; i < 3; i++) {
        Vector4 *direction = &light.lights[i].direction;
        double length = sqrt((double)direction->x * direction->x + (double)direction->y * direction->y +
                             (double)direction->z * direction->z);
        CHECK(close_to(length, 1.0, 2e-6));
    }
}

/* ---- Cameras and the studio ---- */

static void pad_clear(void) {
    memset(x1_PadData, 0, sizeof(x1_PadData));
}

static void test_camera(void) {
    /* A screen of 640 by 448 and a display magnification field of 3. */
    x1_sRender.width = 640;
    x1_sRender.height = 448;
    x1_DispEnv.display = (int64_t)3 << 23;
    pad_clear();
    int first_move_is_number;

    x1_xglStudioInit();
    CHECK(x1_StudioEntrySkip == 0);
    StudioCamera *studio_camera = x1_xglStudioGetCamera2(0);
    XglCamera *camera = (XglCamera *)studio_camera;
    CHECK(sizeof(XglCamera) <= sizeof(StudioCamera));

    /* Init: the defaults. */
    CHECK(camera->active == 0 && camera->state == 0);
    CHECK(camera->screen.depthMax == 0xffffff && camera->screen.depthMin == 0);
    CHECK(vec_close(&camera->screen.clipRange, 0.01f, 99000.0, 0.0, 0.0, 0.0));
    CHECK(vec_close(&camera->screen.resolution, 640.0, 448.0, 640.0, 448.0, 0.0));
    CHECK(vec_close(&camera->screen.window, 0.0, 0.0, 640.0, 448.0, 0.0));
    CHECK(camera->travel.focus == 5.0f && camera->travel.fov == 0.69813174f);
    CHECK(vec_close(&camera->travel.position, 0.0, 1.0, 4.0, 1.0, 0.0));
    CHECK(vec_close(&camera->travel.rotation, 0.0, 0.0, 0.0, 1.0, 0.0));
    CHECK(camera->travel.chase_distance == 4.0f && camera->travel.chase_yaw == 0.0f);
    x1_xglStudioMainCameraInit();
    CHECK(camera->active == 1 && camera->state == 1);
    CHECK(x1_xglStudioGetActiveCamera() == studio_camera);

    /* Move. The clip range of the window depends on the projection of the move before, so
     * the second move is the steady state. */
    x1_xglCameraMove(studio_camera);
    /* The first move: the wide window is still 0 by 0, its ratio is the console's 0 / 0 (the
     * largest value) and the wide lanes of the frustum are 0. Every value is a number. */
    first_move_is_number = 1;
    for (int row = 0; row < 4; row++) {
        for (int lane = 0; lane < 4; lane++) {
            if (!isfinite(camera->volume[0].viewMatrix[row][lane]))
                first_move_is_number = 0;
        }
        if (!isfinite(camera->travel.frustum[row].x) || !isfinite(camera->travel.frustum[row].y))
            first_move_is_number = 0;
        CHECK(camera->travel.frustum[row].z == 0.0f && camera->travel.frustum[row].w == 0.0f);
    }
    for (int k = 0; k < 12; k++) {
        for (int lane = 0; lane < 4; lane++) {
            if (!isfinite(camera->volume[0].plane[k].element[lane]))
                first_move_is_number = 0;
        }
    }
    CHECK(first_move_is_number);
    CHECK(camera->volume[0].viewMatrix[0][0] > 1e30f);
    x1_xglCameraMove(studio_camera);
    printf("camera: the view matrix after the first move %s\n",
           first_move_is_number ? "holds numbers" : "holds values that are not numbers");

    /* The screen: hand-computed from the set-up above.
     *   magnification 54 / (3 + 1) = 13.5, aspect = 12.272727 / 13.5
     *   the window is the whole screen, so both centres are 0
     *   scale of the resolution to the 4096 units of the drawing space: 4096 / 640 = 6.4 */
    double aspect = 12.272727 / 13.5;
    double depth = 16777215.0;
    CHECK(vec_close(&camera->screen.projection, 640.0 * aspect, 448.0, 640.0 * aspect, 448.0, 1e-6));
    CHECK(vec_close(&camera->screen.screenOffset, 2048.0, 2048.0, depth * 0.5, 0.0, 1e-6));
    CHECK(vec_close(&camera->screen.screenScale, 2048.0, -(448.0 * 6.4 * 0.5), -(depth * 0.5), 25500.0, 1e-6));
    CHECK(vec_close(&camera->screen.clipRange, 0.01f, 99000.0, 640.0 * aspect * 6.4, 448.0 * 6.4, 1e-6));
    /* The shared camera record names the same two vectors. */
    CHECK(same_bits(&studio_camera->screenOffset, &camera->screen.screenOffset, 16));
    CHECK(same_bits(&studio_camera->screenScale, &camera->screen.screenScale, 16));

    /* The travel frustum: rows are -x, +x, -y, +y, lanes are near, far, wide near, wide far. */
    double tangent = tan(0.69813174f * 0.5);
    double n = 0.01f, f = 99000.0, ratio = 640.0 * aspect / 448.0;
    CHECK(vec_close(&camera->travel.frustum[3], n * tangent, f * tangent, n * tangent * 6.4, f * tangent * 6.4, 2e-6));
    CHECK(vec_close(&camera->travel.frustum[2], -n * tangent, -f * tangent, -n * tangent * 6.4, -f * tangent * 6.4,
                    2e-6));
    CHECK(vec_close(&camera->travel.frustum[1], n * tangent * ratio, f * tangent * ratio, n * tangent * 6.4 * ratio,
                    f * tangent * 6.4 * ratio, 2e-6));
    CHECK(vec_close(&camera->travel.frustum[0], -n * tangent * ratio, -f * tangent * ratio, -n * tangent * 6.4 * ratio,
                    -f * tangent * 6.4 * ratio, 2e-6));

    /* The camera stands at (0, 1, 4) without rotation: its matrix is that translation and
     * the inverse the opposite one. */
    FMat stand = {
        {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 4.0f, 1.0f}};
    FMat stand_inverse = {
        {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {0.0f, -1.0f, -4.0f, 1.0f}};
    CHECK(same_bits(camera->transform, stand, sizeof(FMat)));
    CHECK(same_bits(camera->inverseTransform, stand_inverse, sizeof(FMat)));
    CHECK(same_bits(studio_camera->cameraToWorldMatrix, stand, sizeof(FMat)));

    /* The view matrix: the frustum of the wide near window, after the inverse. */
    DMat view, projection, inverse;
    double half_height = n * tangent * 6.4, half_width = half_height * ratio;
    d_frustum(projection, -half_width, half_width, -half_height, half_height, n, f);
    d_translation(inverse, 0.0, -1.0, -4.0);
    d_mul(view, projection, inverse);
    FMat view_matrix;
    memcpy(view_matrix, camera->volume[0].viewMatrix, sizeof(FMat));
    CHECK(mat_close(view_matrix, view, 2e-5));
    CHECK(same_bits(studio_camera->viewMatrix, view_matrix, sizeof(FMat)));

    /* The corners of the view volume: the near corner at -x, -y of the narrow set, and the
     * far corner at +x, +y of the wide set. */
    CHECK(vec_close(&camera->volume[0].vertex[0].vector, -n * tangent * ratio, 1.0 - n * tangent, 4.0 - n, 1.0, 2e-6));
    CHECK(vec_close(&camera->volume[0].vertex[8 + 7].vector, f * tangent * 6.4 * ratio, 1.0 + f * tangent * 6.4,
                    4.0 - f, 1.0, 2e-6));
    /* Each plane has a unit normal and holds the corners it was made from. The first plane
     * of a set is the left side: it holds the eye, which is at (0, 1, 4). */
    for (int k = 0; k < 12; k++) {
        Vector4 *plane = &camera->volume[0].plane[k].vector;
        double length = sqrt((double)plane->x * plane->x + (double)plane->y * plane->y + (double)plane->z * plane->z);
        CHECK(close_to(length, 1.0, 2e-6));
    }
    Vector4 *left_plane = &camera->volume[0].plane[0].vector;
    CHECK(fabs(left_plane->x * 0.0 + left_plane->y * 1.0 + left_plane->z * 4.0 + left_plane->w) < 1e-4);
    CHECK(fabs(left_plane->y) < 1e-6);
    /* The packed planes: set s, lane j, plane k of the set. */
    CHECK(camera->volume[0].planeSet[0][2][1] == camera->volume[0].plane[1].element[2]);
    CHECK(camera->volume[0].planeSet[3][3][2] == camera->volume[0].plane[11].element[3]);

    /* A point straight ahead of the camera lands in the middle of the screen, with the
     * reciprocal of its distance as w. A point one unit to the right lands right of it. */
    Vec ahead = {0.0f, 1.0f, 0.0f, 1.0f}, right = {1.0f, 1.0f, 0.0f, 1.0f}, projected;
    unsigned int stack_before = x1_xglMatrixStack.top;
    float w = x1_xglRotTransPers(&projected, 0, &ahead, 0);
    CHECK(x1_xglMatrixStack.top == stack_before);
    CHECK(int_bits(projected.x) == 2048 * 16 && int_bits(projected.y) == 2048 * 16);
    CHECK(close_to(w, 0.25, 1e-6) && w == projected.w);
    double z_clip = -(f + n) / (f - n) * -4.0 - 2.0 * f * n / (f - n);
    double z_screen = depth * 0.5 + (z_clip / 4.0) * -(depth * 0.5);
    CHECK(fabs((double)int_bits(projected.z) - z_screen) < 64.0);
    (void)x1_xglRotTransPers(&projected, 0, &right, 0);
    double x_screen = 2048.0 + 2048.0 * (2.0 * n / (2.0 * half_width)) / 4.0;
    CHECK(fabs((double)int_bits(projected.x) / 16.0 - x_screen) < 0.25);
    CHECK(int_bits(projected.y) == 2048 * 16);
    /* With a matrix in front: the point moved one unit to the right gives the same. */
    FMat shift = {
        {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f}};
    Vec shifted;
    (void)x1_xglRotTransPers(&shifted, shift, &ahead, 0);
    CHECK(same_bits(&shifted, &projected, 16));

    /* A camera that is turned and moved, against the reference: translation, then the
     * rotations Y, X, Z. The offset of the second form shifts the position. */
    camera->travel.position = (Vector4){2.0f, -1.5f, 7.0f, 1.0f};
    camera->travel.rotation = (Vector4){0.3f, -1.1f, 0.2f, 1.0f};
    Vec offset = {0.5f, 0.25f, -1.0f, 0.0f};
    x1_xglCameraMoveOffset(studio_camera, &offset);
    DMat placed, r;
    d_translation(placed, 1.5, -1.75, 8.0);
    d_rot_y(r, -1.1f);
    d_mul(placed, placed, r);
    d_rot_x(r, 0.3f);
    d_mul(placed, placed, r);
    d_rot_z(r, 0.2f);
    d_mul(placed, placed, r);
    FMat transform;
    memcpy(transform, camera->transform, sizeof(FMat));
    CHECK(mat_close(transform, placed, 3e-6));
    d_inverse(inverse, placed);
    memcpy(transform, camera->inverseTransform, sizeof(FMat));
    CHECK(mat_close(transform, inverse, 1e-5));
    d_mul(view, projection, inverse);
    memcpy(view_matrix, camera->volume[0].viewMatrix, sizeof(FMat));
    CHECK(mat_close(view_matrix, view, 5e-5));

    /* Travel, manual flight: an idle pad leaves the camera where it is. L1 held moves it up
     * by 0.0064 in the first frame, and the velocity decays by 0.8 per frame after release. */
    camera->travel.position = (Vector4){0.0f, 1.0f, 4.0f, 1.0f};
    camera->travel.rotation = (Vector4){0.0f, 0.0f, 0.0f, 1.0f};
    camera->state = 2;
    CHECK(x1_xglCameraTravelProc(studio_camera) == 0);
    CHECK(vec_close(&camera->travel.position, 0.0, 1.0, 4.0, 1.0, 0.0));
    x1_PadData[1].held = PAD_L1;
    x1_xglCameraTravelProc(studio_camera);
    CHECK(vec_close(&camera->travel.position, 0.0, 1.0 + 0.0064, 4.0, 1.0, 1e-6));
    pad_clear();
    x1_xglCameraTravelProc(studio_camera);
    CHECK(vec_close(&camera->travel.position, 0.0, 1.0 + 0.0064 + 0.0064 * 0.8, 4.0, 1.0, 1e-6));
    /* The right stick forward (a signed value of -100 with a dead zone of 20) moves along
     * the view axis: -80 * 0.0002 on z. */
    camera->travel.position = (Vector4){0.0f, 1.0f, 4.0f, 1.0f};
    camera->travel.place_velocity = (Vector4){0.0f, 0.0f, 0.0f, 1.0f};
    x1_PadData[1].analog_signed[3] = -100;
    x1_PadData[1].analog_magnitude[3] = 20;
    x1_xglCameraTravelProc(studio_camera);
    CHECK(vec_close(&camera->travel.position, 0.0, 1.0, 4.0 - 80 * 0.0002, 1.0, 1e-6));
    pad_clear();
    /* Select held suspends the travel, and Triangle with it resets the travel. */
    camera->travel.focus = 7.0f;
    x1_PadData[1].held = PAD_SELECT;
    x1_PadData[1].pressed = PAD_TRIANGLE;
    x1_xglCameraTravelProc(studio_camera);
    CHECK(camera->travel.focus == 5.0f && vec_close(&camera->travel.position, 0.0, 1.0, 4.0, 1.0, 0.0));
    pad_clear();

    /* Travel, chase: the camera sits at the chase distance behind the chase point, turned by
     * the chase yaw, and looks at it. A quarter turn puts it at (4, 1, 0) looking along -x. */
    camera->state = 3;
    x1_xglCameraTravelProc(studio_camera);
    CHECK(vec_close(&camera->travel.position, 0.0, 1.0, 4.0, 1.0, 1e-6));
    CHECK(fabs(camera->travel.rotation.x) < 1e-6 && fabs(camera->travel.rotation.y) < 1e-6);
    camera->travel.chase_yaw = (float)(PI / 2);
    x1_xglCameraTravelProc(studio_camera);
    CHECK(fabs(camera->travel.position.x - 4.0) < 1e-5 && camera->travel.position.y == 1.0f &&
          fabs(camera->travel.position.z) < 1e-5);
    CHECK(fabs(camera->travel.rotation.y - PI / 2) < 1e-5 && fabs(camera->travel.rotation.x) < 1e-5);
    /* The view of that camera puts the chase point in the middle of the screen. */
    x1_xglCameraMove(studio_camera);
    Vec chase_point = {0.0f, 1.0f, 0.0f, 1.0f};
    w = x1_xglRotTransPers(&projected, 0, &chase_point, 0);
    CHECK(abs(int_bits(projected.x) - 2048 * 16) <= 1 && abs(int_bits(projected.y) - 2048 * 16) <= 1);
    CHECK(close_to(w, 0.25, 1e-5));
    /* The chase point follows its reference: a fifth of the way per frame within one unit,
     * at once beyond. The step leaves the distance to the reference in w. */
    camera->travel.chase_reference = (Vector4){0.5f, 1.0f, 0.0f, 1.0f};
    x1_xglCameraTravelProc(studio_camera);
    CHECK(vec_close(&camera->travel.chase_position, 0.1, 1.0, 0.0, 0.5, 1e-6));
    camera->travel.chase_reference = (Vector4){9.0f, 1.0f, 0.0f, 1.0f};
    x1_xglCameraTravelProc(studio_camera);
    CHECK(vec_close(&camera->travel.chase_position, 9.0, 1.0, 0.0, 1.0, 0.0));

    /* The studio moves every active camera of the four studios and ends on studio 0. */
    camera->state = 1;
    x1_xglStudioMove();
    CHECK(x1_xglStudioGetCamera2(0) == studio_camera);
    CHECK(x1_xglStudioSelectGetActiveCamera(2) != 0 && x1_xglStudioSelectGetActiveCamera(2) != studio_camera);
}

static void test_camera_widescreen_guard_band(void) {
    /* Episode I's 512x448 mode (MAGH = 4 -> 5 dots/pixel) across 4:3 (512), 16:9 (682), and 21:9 (906):
     * widescreen must keep the exact original PS2 camera-space guard band on both axes (±2048 X, ±1792 Y)
     * while preserving identical projected screen coordinates for visible points. Widening X past ±2048
     * lets close walls right against the camera (e.g. ev1430 MC_VOK15 naka(10)) slip past the guard band;
     * shrinking Y past ±1792 drops close floors/panes vertically in widescreen. */
    x1_sRender.width = 512;
    x1_sRender.height = 448;
    x1_DispEnv.display = (int64_t)4 << 23;
    pad_clear();

    x1_xglStudioInit();
    x1_xglStudioMainCameraInit();
    StudioCamera *studio_camera = x1_xglStudioGetCamera2(0);
    XglCamera *camera = (XglCamera *)studio_camera;
    x1_xglCameraMove(studio_camera);
    x1_xglCameraMove(studio_camera);

    Vec sample = {0.5f, 1.3f, 0.0f, 1.0f};
    Vec projected_43;
    (void)x1_xglRotTransPers(&projected_43, 0, &sample, 0);

    /* Close side wall vertex at z_cam = -0.15 that lies just outside the 4:3 horizontal guard band
     * (|clip.x| / clip.w ~= 1.15 > 1.0), and a close floor vertex inside the 4:3 vertical guard band
     * (|clip.y| / clip.w ~= 0.87 < 1.0). */
    const double wall_world[4] = {0.65, 1.0, 3.85, 1.0};
    const double floor_world[4] = {0.0, 0.62, 3.85, 1.0};

    DMat view_43;
    FMat fview;
    memcpy(fview, camera->volume[0].viewMatrix, sizeof(FMat));
    d_from(view_43, fview);
    double wall_43[4], floor_43[4];
    d_apply(wall_43, view_43, wall_world);
    d_apply(floor_43, view_43, floor_world);
    CHECK(fabs(wall_43[0]) > wall_43[3]);
    CHECK(fabs(floor_43[1]) < floor_43[3]);
    CHECK(close_to(camera->screen.screenScale.x, 2048.0, 1e-3));
    CHECK(close_to(camera->screen.screenScale.y, -1792.0, 1e-3));

    const int widths[2] = {682, 906};
    int prev = 512;
    for (int i = 0; i < 2; i++) {
        x1_sRender.width = (short)widths[i];
        x1_xglCameraPictureWidth(studio_camera, prev, widths[i]);
        x1_xglCameraMove(studio_camera);
        prev = widths[i];

        CHECK(close_to(camera->screen.screenScale.x, 2048.0, 1e-3));
        CHECK(close_to(camera->screen.screenScale.y, -1792.0, 1e-3));

        Vec projected_wide;
        (void)x1_xglRotTransPers(&projected_wide, 0, &sample, 0);
        CHECK(abs(int_bits(projected_wide.x) - int_bits(projected_43.x)) <= 1);
        CHECK(abs(int_bits(projected_wide.y) - int_bits(projected_43.y)) <= 1);

        DMat view_wide;
        memcpy(fview, camera->volume[0].viewMatrix, sizeof(FMat));
        d_from(view_wide, fview);
        double wall_wide[4], floor_wide[4];
        d_apply(wall_wide, view_wide, wall_world);
        d_apply(floor_wide, view_wide, floor_world);
        /* Both clip ratios must match 4:3: the close side wall stays outside X, and the floor stays inside Y. */
        CHECK(fabs(wall_wide[0]) > wall_wide[3]);
        CHECK(close_to(wall_wide[0] / wall_wide[3], wall_43[0] / wall_43[3], 1e-4));
        CHECK(fabs(floor_wide[1]) < floor_wide[3]);
        CHECK(close_to(floor_wide[1] / floor_wide[3], floor_43[1] / floor_43[3], 1e-4));
    }
}

/* ---- The small geometry files ---- */

static void test_geometry_files(void) {
    /* The Euler pair that turns the X axis onto a direction: the heading from -y and x, the
     * pitch from z and the length in the plane. */
    Vec direction = {1.0f, 2.0f, 3.0f, 1.0f}, euler;
    x1_alignXAxisEuler(&direction, &euler);
    CHECK(vec_close(&euler, 0.0, atan2(3.0, sqrt(5.0)), atan2(-2.0, 1.0), 1.0, 3e-6));

    /* The crossing of the line through the third and fourth point with the first edge, all
     * in the plane z = 0: the line x = 0.5 meets the X axis at (0.5, 0, 0). */
    Vec first = {0.0f, 0.0f, 0.0f, 1.0f}, second = {1.0f, 0.0f, 0.0f, 1.0f}, third = {0.5f, 2.0f, 0.0f, 1.0f};
    Vec fourth = {0.5f, -2.0f, 0.0f, 1.0f}, cross;
    CHECK(close_to(x1_CalcLength(&first, &second, &third), 2.0, 1e-6));
    x1_CalcCrossPoint(&first, &second, &third, &fourth, &cross);
    CHECK(vec_close(&cross, 0.5, 0.0, 0.0, 2.0, 1e-6));

    /* The batch transform: world and local combined, the division by w and the screen. */
    static TransformParams params;
    static Matrix4 local;
    memcpy(params.world, sample_a, sizeof(Matrix4));
    memcpy(local, sample_full, sizeof(Matrix4));
    params.local = &local;
    params.screenScale = (Vector4){320.0f, -224.0f, 100.0f, 1.0f};
    params.screenOffset = (Vector4){2048.0f, 2048.0f, 50.0f, 0.0f};
    Vector4 points[2] = {{1.5f, -2.0f, 0.25f, 1.0f}, {0.5f, 0.75f, -3.0f, 1.0f}}, results[2];
    x1_transformVector(results, points, 2, &params);
    DMat world, dlocal, combined;
    d_from(world, sample_a);
    d_from(dlocal, sample_full);
    d_mul(combined, world, dlocal);
    for (int i = 0; i < 2; i++) {
        double v[4] = {points[i].x, points[i].y, points[i].z, points[i].w}, t[4];
        d_apply(t, combined, v);
        CHECK(vec_close(&results[i], t[0] / t[3] * 320.0 + 2048.0, t[1] / t[3] * -224.0 + 2048.0,
                        t[2] / t[3] * 100.0 + 50.0, 1.0, 2e-5));
    }
    x1_transformVector2(results, points, 1, &params);
    double v[4] = {points[0].x, points[0].y, points[0].z, points[0].w}, t[4];
    d_apply(t, combined, v);
    CHECK(close_to(results[0].z, t[2] * 100.0 + 50.0, 2e-5));
}

int main(void) {
    /* Game threads run with rounding toward zero and without denormals. */
    zrt_float_mode_enter();

    x1_xglGeometryInit();

    test_sine_cosine();
    test_matrix_functions();
    test_copies();
    test_matrix_stack();
    test_matrix_stack_push_pop();
    test_lights();
    test_camera();
    test_camera_widescreen_guard_band();
    test_geometry_files();

    printf("test_x1_math: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
