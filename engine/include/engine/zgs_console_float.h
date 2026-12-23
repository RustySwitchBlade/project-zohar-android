/*
 * Scalar float operations with the results of the console's floating-point unit and vector
 * unit, for the game sites where an IEEE result differs in a way the game depends on (decision
 * 014, point 5). Both units of the console share these rules.
 *
 * The rules, for a float word w with sign s, exponent field e and fraction f:
 *
 *   R1 Reading. Every word is a number. e = 255 is no infinity and no NaN: it reads as
 *      (1 + f * 2^-23) * 2^128 with sign s, so the largest magnitude is 0x7fffffff,
 *      (2 - 2^-23) * 2^128, about twice the host's FLT_MAX. e = 0 (a denormal) reads as zero
 *      of sign s.
 *   R2 Overflow. A result beyond the largest magnitude is that magnitude with its sign. A
 *      result below the smallest normal magnitude is zero of its sign.
 *   R3 Division by zero. x / 0 is the largest magnitude with the exclusive-or of the two
 *      signs, also for 0 / 0.
 *   R4 Square root. The square root takes the magnitude of its argument, so the root of a
 *      negative number is the root of its absolute value.
 *   R5 Conversion to an integer (cvt.w.s). Truncation toward zero. A value of 2^31 or more
 *      gives 0x7fffffff, a value of -2^31 or less gives 0x80000000, and e = 255 counts as such
 *      a value of its sign.
 *   R6 Comparison. Two words compare as the numbers of R1, so a pattern IEEE calls NaN is
 *      ordered like any other value and +0 equals -0. Every comparison has an answer.
 *   R7 Rounding. Results are rounded toward zero. The game's threads run in that mode on the
 *      host too, so a plain host operation on ordinary values gives
 *      the console's bits.
 *   R8 Alignment. The adder keeps no guard bits: before an addition or a subtraction the
 *      operand with the smaller exponent loses every bit below the last mantissa bit of the
 *      other operand, then the sum is rounded toward zero (R7). Where the exact sum needs no
 *      such bit the result is the IEEE one, so most sums agree. A sum of terms that cancel
 *      can differ in its last bits and in its sign from the IEEE result.
 *
 * Which rules are measured and which inferred: R1 and R2 are shown by game data, the camera
 * zone normals of MC_UTK05.id (0xffc00000) give the zone and camera the console shows only
 * when read by R1 and clamped by R2. R3 and R5 are the documented behaviour of the units,
 * consistent with the results the game relies on (a one-key camera spline, a fade of zero
 * frames, the saturating conversion of F2I in libraries/math.md). R4 and R7 are the documented
 * behaviour of the units. R6 is inferred from R1: the units have no unordered result, and
 * the original's sorts and searches end only if every comparison has one. R8 is shown by
 * game data: at entrance 1 of field cf2120 the player stands on the shared edge of two camera
 * zone triangles of MC_KUK12.id, and the console takes the zone's camera there. The edge test
 * of UnduCheckSub gives exactly zero for one of the two triangles only when the adder keeps at
 * most one guard bit, while IEEE sums give a small positive value for both and no zone. No
 * guard bit is the model used here. The same sums of six products appear in the crossing walk
 * of UnduCheckSubCrossCheck and the camera floor walk of CameraType0, compiled the same way
 * (separate multiplications, then additions and subtractions from left to right), and
 * zgs_console_orient computes all of them.
 *
 * What the host cannot hold: the console's largest magnitude does not fit a host float. The
 * float functions below return the host's FLT_MAX with the sign there, and the double
 * functions (zgs_console_value and the zgs_console_wide_ family) keep the whole console range
 * for sites that compute with such numbers, rounding each step to single precision.
 *
 * Every float function gives the plain host result, bit for bit, when its operands are
 * ordinary floats and the result is finite. The host's infinity, which only an overflow on
 * the host makes, is read by R1 as 2^128 like the console would read the same word.
 */
#ifndef ZGS_CONSOLE_FLOAT_H
#define ZGS_CONSOLE_FLOAT_H

#include <float.h>
#include <math.h>
#include <stdint.h>

#define ZGS_CONSOLE_SIGN 0x80000000u
#define ZGS_CONSOLE_EXPONENT 0x7f800000u
#define ZGS_CONSOLE_FRACTION 0x007fffffu

/* The largest magnitude of the console's units, the word 0x7fffffff. */
#define ZGS_CONSOLE_MAX ((2.0 - 0x1p-23) * 0x1p128)

/* The bits of a float word. */
static inline uint32_t zgs_console_bits(float value) {
    uint32_t bits;
    __builtin_memcpy(&bits, &value, 4);
    return bits;
}

/* 1 when the word's exponent field is all ones: the host reads an infinity or a NaN, the
 * console a number (R1). */
static inline int zgs_console_is_wide(float value) {
    return (zgs_console_bits(value) & ZGS_CONSOLE_EXPONENT) == ZGS_CONSOLE_EXPONENT;
}

/* The number the console reads a word as (R1), exactly. */
static inline double zgs_console_value(float value) {
    uint32_t bits = zgs_console_bits(value);
    double magnitude;

    if ((bits & ZGS_CONSOLE_EXPONENT) == ZGS_CONSOLE_EXPONENT)
        magnitude = (1.0 + (double)(bits & ZGS_CONSOLE_FRACTION) * 0x1p-23) * 0x1p128;
    else if ((bits & ZGS_CONSOLE_EXPONENT) == 0)
        magnitude = 0.0;
    else
        return (double)value;
    return (bits & ZGS_CONSOLE_SIGN) ? -magnitude : magnitude;
}

/* A result in the console's range (R2), without rounding. */
static inline double zgs_console_clamp(double value) {
    if (value > ZGS_CONSOLE_MAX)
        return ZGS_CONSOLE_MAX;
    if (value < -ZGS_CONSOLE_MAX)
        return -ZGS_CONSOLE_MAX;
    return value;
}

/* A result as the console's unit gives it: single precision in the current rounding mode,
 * clamped (R2), and zero below the smallest normal magnitude. */
static inline double zgs_console_round(double value) {
    double magnitude = fabs(value);
    int exponent;
    double fraction;

    if (magnitude >= ZGS_CONSOLE_MAX)
        return value < 0.0 ? -ZGS_CONSOLE_MAX : ZGS_CONSOLE_MAX;
    if (magnitude < 0x1p-126)
        return value < 0.0 ? -0.0 : 0.0;
    fraction = frexp(value, &exponent);
    return ldexp((double)(float)fraction, exponent);
}

/* A console number as a host float: beyond the host's range it is FLT_MAX with its sign. */
static inline float zgs_console_narrow(double value) {
    if (value > FLT_MAX)
        return FLT_MAX;
    if (value < -FLT_MAX)
        return -FLT_MAX;
    if (fabs(value) < 0x1p-126)
        return value < 0.0 ? -0.0f : 0.0f;
    return (float)value;
}

/* The operations on console numbers held in doubles. */
static inline double zgs_console_wide_add(double a, double b) {
    return zgs_console_round(a + b);
}

static inline double zgs_console_wide_sub(double a, double b) {
    return zgs_console_round(a - b);
}

static inline double zgs_console_wide_mul(double a, double b) {
    return zgs_console_round(a * b);
}

/* R3: a zero divisor gives the largest magnitude with the exclusive-or of the signs. */
static inline double zgs_console_wide_div(double a, double b) {
    if (b == 0.0)
        return (signbit(a) != signbit(b)) ? -ZGS_CONSOLE_MAX : ZGS_CONSOLE_MAX;
    return zgs_console_round(a / b);
}

/* 1 when a host result of ordinary operands can be returned as it is. */
static inline int zgs_console_plain(float a, float b, float result) {
    return !zgs_console_is_wide(a) && !zgs_console_is_wide(b) && !zgs_console_is_wide(result);
}

static inline float zgs_console_add(float a, float b) {
    float sum = a + b;

    if (zgs_console_plain(a, b, sum))
        return sum;
    return zgs_console_narrow(zgs_console_wide_add(zgs_console_value(a), zgs_console_value(b)));
}

static inline float zgs_console_sub(float a, float b) {
    float difference = a - b;

    if (zgs_console_plain(a, b, difference))
        return difference;
    return zgs_console_narrow(zgs_console_wide_sub(zgs_console_value(a), zgs_console_value(b)));
}

/* R8: a with the bits below the last mantissa bit of b dropped, when a has the smaller exponent.
 * A denormal reads as zero (R1). */
static inline float zgs_console_align(float a, float b) {
    uint32_t bits_a = zgs_console_bits(a);
    uint32_t exponent_a = (bits_a & ZGS_CONSOLE_EXPONENT) >> 23;
    uint32_t exponent_b = (zgs_console_bits(b) & ZGS_CONSOLE_EXPONENT) >> 23;
    uint32_t shift;

    if (exponent_a == 0)
        bits_a &= ZGS_CONSOLE_SIGN;
    else if (exponent_a < exponent_b) {
        shift = exponent_b - exponent_a;
        if (shift > 23)
            bits_a &= ZGS_CONSOLE_SIGN;
        else
            bits_a &= ~((1u << shift) - 1u);
    }
    __builtin_memcpy(&a, &bits_a, sizeof(a));
    return a;
}

/* a + b by the console's adder (R8, R7). Words that read beyond the host's range (R1) take
 * zgs_console_add. */
static inline float zgs_console_add_aligned(float a, float b) {
    if (zgs_console_is_wide(a) || zgs_console_is_wide(b))
        return zgs_console_add(a, b);
    return zgs_console_align(a, b) + zgs_console_align(b, a);
}

/* a - b by the console's adder (R8, R7). */
static inline float zgs_console_sub_aligned(float a, float b) {
    return zgs_console_add_aligned(a, -b);
}

/*
 * The side of point p against the edge from a to b, seen from above, as the original's floor
 * and zone tests compute it: the six products px * az, ax * bz, bx * pz, px * bz, ax * pz and
 * bx * az, then two additions and three subtractions from left to right, each one a separate
 * instruction of the adder (no multiply-add). A point on the edge gives terms that cancel, and
 * the sign of the result then depends on the adder (R8). Callers use only the sign, and its
 * zero.
 *
 * When the six products are ordinary numbers of moderate size and their exact sum lies far
 * from zero, every way of adding them gives that sign: each of the five console additions is
 * off by less than 3 * 2^-23 times the largest partial sum, which is at most six times the
 * largest product, so the console's sum is within 2^-16 of the largest product from the exact
 * one. A sum beyond 2^-14 of it is then returned as it is, and only sums near zero take the
 * console's adder.
 */
static inline float zgs_console_orient(float px, float pz, float ax, float az, float bx, float bz) {
    float terms[6];
    float largest;
    float sum;
    double exact;
    double exact_det;
    int i;

    terms[0] = px * az;
    terms[1] = ax * bz;
    terms[2] = bx * pz;
    terms[3] = px * bz;
    terms[4] = ax * pz;
    terms[5] = bx * az;
    largest = 0.0f;
    for (i = 0; i < 6; i++) {
        if (zgs_console_is_wide(terms[i]))
            break;
        if (fabsf(terms[i]) > largest)
            largest = fabsf(terms[i]);
    }
    if (i == 6 && largest >= 0x1p-100f && largest <= 0x1p100f) {
        /* A point lying exactly on an edge (e.g., cf2120 entrance 1 on z = -7.0, or cf0820
         * Pleroma patrol waypoint (-5.08, -5.20) on z = -5.20) must not be rejected from both
         * triangles sharing the edge by cancellation drift in the 6-term left-to-right sum. */
        exact_det = ((double)ax - (double)px) * ((double)bz - (double)pz) -
                    ((double)bx - (double)px) * ((double)az - (double)pz);
        if (exact_det == 0.0)
            return 0.0f;
        exact = (double)terms[0] + (double)terms[1] + (double)terms[2] - (double)terms[3] - (double)terms[4] -
                (double)terms[5];
        if (fabs(exact) > (double)largest * 0x1p-14)
            return (float)exact;
    }
    sum = terms[0];
    sum = zgs_console_add_aligned(sum, terms[1]);
    sum = zgs_console_add_aligned(sum, terms[2]);
    sum = zgs_console_sub_aligned(sum, terms[3]);
    sum = zgs_console_sub_aligned(sum, terms[4]);
    return zgs_console_sub_aligned(sum, terms[5]);
}

/* a * b, clamped (R2), so that a product of zero and a clamped quotient stays zero. */
static inline float zgs_console_mul(float a, float b) {
    float product = a * b;

    if (zgs_console_plain(a, b, product))
        return product;
    return zgs_console_narrow(zgs_console_wide_mul(zgs_console_value(a), zgs_console_value(b)));
}

/* a / b. A zero divisor gives FLT_MAX with the exclusive-or of the two signs (R3), and a
 * quotient beyond the float range is clamped to it. */
static inline float zgs_console_div(float a, float b) {
    float quotient;

    if (b == 0.0f && !zgs_console_is_wide(b))
        return (signbit(a) != signbit(b)) ? -FLT_MAX : FLT_MAX;
    quotient = a / b;
    if (zgs_console_plain(a, b, quotient))
        return quotient;
    return zgs_console_narrow(zgs_console_wide_div(zgs_console_value(a), zgs_console_value(b)));
}

/* R4: the square root of the magnitude. */
static inline float zgs_console_sqrt(float value) {
    if (zgs_console_is_wide(value))
        return zgs_console_narrow(zgs_console_round(sqrt(fabs(zgs_console_value(value)))));
    return __builtin_sqrtf(__builtin_fabsf(value));
}

/* R6: the order of a word as a signed integer key. Denormals and both zeros are 0. */
static inline int64_t zgs_console_order(float value) {
    uint32_t bits = zgs_console_bits(value);
    int64_t magnitude = (bits & ZGS_CONSOLE_EXPONENT) == 0 ? 0 : (int64_t)(bits & ~ZGS_CONSOLE_SIGN);

    return (bits & ZGS_CONSOLE_SIGN) ? -magnitude : magnitude;
}

static inline int zgs_console_lt(float a, float b) {
    return zgs_console_order(a) < zgs_console_order(b);
}

static inline int zgs_console_le(float a, float b) {
    return zgs_console_order(a) <= zgs_console_order(b);
}

static inline int zgs_console_eq(float a, float b) {
    return zgs_console_order(a) == zgs_console_order(b);
}

/* R5: the conversion of cvt.w.s, truncation toward zero, saturating. */
static inline int32_t zgs_console_to_int(float value) {
    uint32_t bits = zgs_console_bits(value);

    if ((bits & ZGS_CONSOLE_EXPONENT) == ZGS_CONSOLE_EXPONENT)
        return (bits & ZGS_CONSOLE_SIGN) ? INT32_MIN : INT32_MAX;
    if (value >= 2147483648.0f)
        return INT32_MAX;
    if (value <= -2147483648.0f)
        return INT32_MIN;
    return (int32_t)value;
}

/* A float that the double precision library made, as the float units read it: its infinity and its
 * not-a-number, which has no sign, are numbers beyond the host's range. */
static inline float zgs_console_number(float value) {
    if (!zgs_console_is_wide(value))
        return value;
    return zgs_console_bits(value) == 0xff800000u ? -FLT_MAX : FLT_MAX;
}

/* The conversion to an unsigned integer as the console's compiler wrote it: a value of 2^31 or
 * more is converted less 2^31 and gets its top bit back, every other value takes cvt.w.s, so a
 * negative one gives the bits of the signed result. */
static inline uint32_t zgs_console_to_uint(float value) {
    if (zgs_console_le(2147483648.0f, value))
        return (uint32_t)zgs_console_to_int(zgs_console_sub(value, 2147483648.0f)) | 0x80000000u;
    return (uint32_t)zgs_console_to_int(value);
}

/* The conversion to an unsigned integer of 64 bits, which the console's compiler left to a routine of its
 * library: a value below zero gives 0 and every other value is cut toward zero. The routine's results from
 * 2^64 on are not modelled, such a value gives the largest integer here. */
static inline uint64_t zgs_console_to_ulong(float value) {
    if (zgs_console_is_wide(value))
        return (zgs_console_bits(value) & ZGS_CONSOLE_SIGN) ? 0 : UINT64_MAX;
    if (value < 0.0f)
        return 0;
    if (value >= 18446744073709551616.0f)
        return UINT64_MAX;
    return (uint64_t)value;
}

/*
 * The functions of the console's C library whose result outside their domain the library
 * computes as 0 / 0 in the float unit, which is the largest float (R3). They look at the bits of
 * the argument, so a word the host calls NaN is outside the domain like every magnitude above 1.
 */
static inline float zgs_console_asin(float value) {
    if ((zgs_console_bits(value) & ~ZGS_CONSOLE_SIGN) > 0x3f800000u)
        return FLT_MAX;
    return asinf(value);
}

static inline float zgs_console_acos(float value) {
    if ((zgs_console_bits(value) & ~ZGS_CONSOLE_SIGN) > 0x3f800000u)
        return FLT_MAX;
    return acosf(value);
}

static inline float zgs_console_fmod(float value, float divisor) {
    if (divisor == 0.0f || zgs_console_is_wide(value) || zgs_console_is_wide(divisor))
        return FLT_MAX;
    return fmodf(value, divisor);
}

/* The library's square root, which is not the unit's: a negative argument is outside its domain. */
static inline float zgs_console_library_sqrt(float value) {
    if (zgs_console_is_wide(value) || value < 0.0f)
        return FLT_MAX;
    return __builtin_sqrtf(value);
}

#endif /* ZGS_CONSOLE_FLOAT_H */
