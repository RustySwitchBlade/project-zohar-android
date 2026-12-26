// Single-precision float operations as functions over 32-bit integer bit patterns.
//
// Each function gives the bits the processor's own instruction gives in the float mode of the
// vertex stage (zrt_float_mode_enter): IEEE binary32, every result rounded toward zero, an
// operand with a zero exponent field read as zero of its sign, a result below the smallest
// normal written as zero of its sign. Infinities and NaNs follow the processor's rules: a NaN
// operand comes back quietened (the first NaN operand when both are NaNs), an invalid
// operation (infinity minus infinity, zero times infinity, zero over zero, infinity over
// infinity, the root of a negative number) gives the default NaN 0xffc00000, a division of a
// nonzero number by zero gives infinity, and an overflow gives the largest finite magnitude,
// which is what rounding toward zero makes of it.
//
// Only integer arithmetic is used for the exact operations, which every shading language defines
// exactly (wrapping u32 arithmetic, shifts below 32). Division and square root seed their 24-bit
// quotient/root with a native f32 operation over normalized operands and verify/correct it with
// exact 48-bit integer arithmetic, so the final bits are proven independent of the card's float
// rounding. One call is one operation of the C++ code that the caller follows, in the same order.
//
// base/render/gpu/zr_soft_float.h is the same algorithm in C++, line for line.

const SF_SIGN: u32 = 0x80000000u;
const SF_ABS: u32 = 0x7fffffffu;
const SF_EXP: u32 = 0x7f800000u;
const SF_MAN: u32 = 0x007fffffu;
const SF_HIDDEN: u32 = 0x00800000u;
const SF_QUIET: u32 = 0x00400000u;
const SF_DEFAULT_NAN: u32 = 0xffc00000u;
const SF_LARGEST: u32 = 0x7f7fffffu;
const SF_ONE: u32 = 0x3f800000u;

fn sf_is_nan(a: u32) -> bool {
    return (a & SF_ABS) > SF_EXP;
}

fn sf_is_inf(a: u32) -> bool {
    return (a & SF_ABS) == SF_EXP;
}

// An operand with a zero exponent field (a zero or a denormal) reads as zero of its sign.
fn sf_daz(a: u32) -> u32 {
    return select(a, a & SF_SIGN, (a & SF_EXP) == 0u);
}

// The NaN result of an operation with a NaN operand: the first NaN operand, quietened.
fn sf_nan2(a: u32, b: u32) -> u32 {
    if (sf_is_nan(a)) {
        return a | SF_QUIET;
    }
    return b | SF_QUIET;
}

// A finite result from its sign, its biased exponent (any value) and a significand with the
// leading one at bit 23. Above the range it is the largest magnitude, below it zero.
fn sf_pack(sign: u32, e: i32, m: u32) -> u32 {
    if (u32(e - 1) >= 254u) {
        return select(sign, sign | SF_LARGEST, e >= 255);
    }
    return sign | (u32(e) << 23u) | (m & SF_MAN);
}

fn sf_add(a_in: u32, b_in: u32) -> u32 {
    let ea = (a_in >> 23u) & 0xffu;
    let eb = (b_in >> 23u) & 0xffu;
    if (max(ea - 1u, eb - 1u) >= 254u) {
        if (sf_is_nan(a_in) || sf_is_nan(b_in)) {
            return sf_nan2(a_in, b_in);
        }
        let a = sf_daz(a_in);
        let b = sf_daz(b_in);
        if (ea == 255u) {
            if (eb == 255u && ((a ^ b) & SF_SIGN) != 0u) {
                return SF_DEFAULT_NAN;
            }
            return a;
        }
        if (eb == 255u) {
            return b;
        }
        if (ea == 0u) {
            if (eb == 0u) {
                // Two zeros: -0 only when both are -0.
                return a & b;
            }
            return b;
        }
        return a;
    }
    // x is the operand of the larger magnitude.
    let swap = (b_in & SF_ABS) > (a_in & SF_ABS);
    let x = select(a_in, b_in, swap);
    let y = select(b_in, a_in, swap);
    let ex = select(ea, eb, swap);
    let ey = select(eb, ea, swap);
    // The significands with seven bits below them: the leading one at bit 30.
    let mx = ((x & SF_MAN) | SF_HIDDEN) << 7u;
    let my = ((y & SF_MAN) | SF_HIDDEN) << 7u;
    let d = ex - ey;
    // sticky: bits of y shifted out below the working precision.
    let d_in_range = d < 31u;
    let shift = select(0u, d, d_in_range);
    let shifted_my = select(0u, my >> shift, d_in_range);
    let dropped = !d_in_range || (d != 0u && (my << ((32u - shift) & 31u)) != 0u);
    let sticky = select(0u, 1u, dropped);
    // Same sign: truncating the sum of the kept bits truncates the exact sum.
    // Opposite sign: exact difference lies below mx - shifted_my when bits were shifted out.
    let sum = select(mx - shifted_my - sticky, mx + shifted_my, ((x ^ y) & SF_SIGN) == 0u);
    if (sum == 0u) {
        // x - x is +0 when rounding toward zero.
        return 0u;
    }
    let lz = countLeadingZeros(sum);
    let m = (sum << lz) >> 8u;
    return sf_pack(x & SF_SIGN, i32(ex) + 1 - i32(lz), m);
}

fn sf_sub(a: u32, b: u32) -> u32 {
    return sf_add(a, select(b ^ SF_SIGN, b, sf_is_nan(b)));
}

fn sf_mul(a_in: u32, b_in: u32) -> u32 {
    let ea = (a_in >> 23u) & 0xffu;
    let eb = (b_in >> 23u) & 0xffu;
    let sign = (a_in ^ b_in) & SF_SIGN;
    if (max(ea - 1u, eb - 1u) >= 254u) {
        if (sf_is_nan(a_in) || sf_is_nan(b_in)) {
            return sf_nan2(a_in, b_in);
        }
        if (ea == 255u || eb == 255u) {
            if (ea == 0u || eb == 0u) {
                return SF_DEFAULT_NAN;
            }
            return sign | SF_EXP;
        }
        return sign;
    }
    let ma = (a_in & SF_MAN) | SF_HIDDEN;
    let mb = (b_in & SF_MAN) | SF_HIDDEN;
    // The 48-bit product from 16-bit halves, as hi * 2^32 + lo.
    let a0 = ma & 0xffffu;
    let a1 = ma >> 16u;
    let b0 = mb & 0xffffu;
    let b1 = mb >> 16u;
    let p00 = a0 * b0;
    let mid = a0 * b1 + a1 * b0;
    let lo = p00 + (mid << 16u);
    let hi = a1 * b1 + (mid >> 16u) + select(0u, 1u, lo < p00);
    let norm = hi >> 15u;
    let e = i32(ea + eb) - 127 + i32(norm);
    let m = (hi << (9u - norm)) | (lo >> (23u + norm));
    return sf_pack(sign, e, m);
}

fn sf_div(a_in: u32, b_in: u32) -> u32 {
    let ea = (a_in >> 23u) & 0xffu;
    let eb = (b_in >> 23u) & 0xffu;
    if (max(ea - 1u, eb - 1u) >= 254u) {
        if (sf_is_nan(a_in) || sf_is_nan(b_in)) {
            return sf_nan2(a_in, b_in);
        }
        let a = sf_daz(a_in);
        let b = sf_daz(b_in);
        let sign = (a ^ b) & SF_SIGN;
        let a_zero = (a & SF_ABS) == 0u;
        let b_zero = (b & SF_ABS) == 0u;
        if (sf_is_inf(a)) {
            if (sf_is_inf(b)) {
                return SF_DEFAULT_NAN;
            }
            return sign | SF_EXP;
        }
        if (sf_is_inf(b)) {
            return sign;
        }
        if (b_zero) {
            if (a_zero) {
                return SF_DEFAULT_NAN;
            }
            return sign | SF_EXP;
        }
        return sign;
    }
    let sign = (a_in ^ b_in) & SF_SIGN;
    let ma = (a_in & SF_MAN) | SF_HIDDEN;
    let mb = (b_in & SF_MAN) | SF_HIDDEN;
    let shift_up = ma < mb;
    let e = i32(ea) - i32(eb) + 127 - select(0i, 1i, shift_up);
    // Exact 48-bit numerator N = (shift_up ? 2 * ma : ma) * 2^23, as n_hi * 2^32 + n_lo.
    let n_hi = select(ma >> 9u, ma >> 8u, shift_up);
    let n_lo = select(ma << 23u, ma << 24u, shift_up);
    // Native f32 seed for q = floor(N / mb) in [2^23, 2^24 - 1]:
    // fa = (shift_up ? 2 * ma : ma) exactly; fb = mb * 2^-23 in [1, 2) exactly.
    let fa = bitcast<f32>(select(0x4b000000u, 0x4b800000u, shift_up) | (a_in & SF_MAN));
    let fb = bitcast<f32>(SF_ONE | (b_in & SF_MAN));
    var q = u32(clamp(fa / fb, 8388608.0, 16777215.0));
    // Exact 48-bit product P = q * mb from 16-bit halves, verified against N.
    let q0 = q & 0xffffu;
    let q1 = q >> 16u;
    let b0 = mb & 0xffffu;
    let b1 = mb >> 16u;
    let p00 = q0 * b0;
    let mid = q0 * b1 + q1 * b0;
    var p_lo = p00 + (mid << 16u);
    var p_hi = q1 * b1 + (mid >> 16u) + select(0u, 1u, p_lo < p00);
    // Adjust q so q * mb <= N < (q + 1) * mb (exact RTZ quotient). Bounded to prevent a
    // miscompiled native seed or carry from hanging the GPU.
    for (var iter = 0u; iter < 16u && (p_hi > n_hi || (p_hi == n_hi && p_lo > n_lo)); iter = iter + 1u) {
        p_hi = p_hi - select(0u, 1u, p_lo < mb);
        p_lo = p_lo - mb;
        q = q - 1u;
    }
    var r_lo = n_lo - p_lo;
    var r_hi = n_hi - p_hi - select(0u, 1u, n_lo < p_lo);
    for (var iter = 0u; iter < 16u && (r_hi > 0u || r_lo >= mb); iter = iter + 1u) {
        r_hi = r_hi - select(0u, 1u, r_lo < mb);
        r_lo = r_lo - mb;
        q = q + 1u;
    }
    return sf_pack(sign, e, q);
}

fn sf_sqrt(a_in: u32) -> u32 {
    if ((a_in - 0x00800000u) >= 0x7f000000u) {
        if (sf_is_nan(a_in)) {
            return a_in | SF_QUIET;
        }
        let a = sf_daz(a_in);
        if ((a & SF_ABS) == 0u) {
            return a;
        }
        if ((a & SF_SIGN) != 0u) {
            return SF_DEFAULT_NAN;
        }
        return a;
    }
    let ea = a_in >> 23u;
    let m = (a_in & SF_MAN) | SF_HIDDEN;
    let odd_ea = (ea & 1u) != 0u;
    // Exact 48-bit X = m * 2^23 (even unbiased exponent) or m * 2^24 (odd), as x_hi * 2^32 + x_lo.
    let x_hi = select(m >> 8u, m >> 9u, odd_ea);
    let x_lo = select(m << 24u, m << 23u, odd_ea);
    let e = (ea + 127u) >> 1u;
    // Native f32 seed for q = floor(sqrt(X)) in [2^23, 2^24 - 1]: nf = X exactly.
    let nf = bitcast<f32>(select(0x57000000u, 0x56800000u, odd_ea) | (a_in & SF_MAN));
    var q = u32(clamp(sqrt(nf), 8388608.0, 16777215.0));
    // Exact 48-bit square P = q * q from 16-bit halves, verified against X.
    let q0 = q & 0xffffu;
    let q1 = q >> 16u;
    let p00 = q0 * q0;
    let mid = (q0 * q1) << 1u;
    var p_lo = p00 + (mid << 16u);
    var p_hi = q1 * q1 + (mid >> 16u) + select(0u, 1u, p_lo < p00);
    // Adjust q so q^2 <= X < (q + 1)^2 (exact RTZ square root). Bounded to prevent a
    // miscompiled native seed or borrow from hanging the GPU.
    for (var iter = 0u; iter < 16u && (p_hi > x_hi || (p_hi == x_hi && p_lo > x_lo)); iter = iter + 1u) {
        let step = (q << 1u) - 1u;
        p_hi = p_hi - select(0u, 1u, p_lo < step);
        p_lo = p_lo - step;
        q = q - 1u;
    }
    var r_lo = x_lo - p_lo;
    var r_hi = x_hi - p_hi - select(0u, 1u, x_lo < p_lo);
    for (var iter = 0u; iter < 16u; iter = iter + 1u) {
        let step = (q << 1u) + 1u;
        if (r_hi == 0u && r_lo < step) {
            break;
        }
        r_hi = r_hi - select(0u, 1u, r_lo < step);
        r_lo = r_lo - step;
        q = q + 1u;
    }
    return (e << 23u) | (q & SF_MAN);
}

// 1 / x and 1 / sqrt(x), written as the stage writes them: two operations.
fn sf_rcp(a: u32) -> u32 {
    return sf_div(SF_ONE, a);
}

fn sf_rsqrt(a: u32) -> u32 {
    return sf_div(SF_ONE, sf_sqrt(a));
}

fn sf_abs(a: u32) -> u32 {
    return a & SF_ABS;
}

fn sf_neg(a: u32) -> u32 {
    return a ^ SF_SIGN;
}

// Comparisons: ordered (false when either operand is a NaN), denormals read as zero, and
// +0 equal to -0. The key orders the remaining values as unsigned integers.
fn sf_key(a: u32) -> u32 {
    let non_zero = select(a | SF_SIGN, ~a, (a & SF_SIGN) != 0u);
    return select(non_zero, SF_SIGN, (a & SF_EXP) == 0u);
}

fn sf_lt(a: u32, b: u32) -> bool {
    if (sf_is_nan(a) || sf_is_nan(b)) {
        return false;
    }
    return sf_key(a) < sf_key(b);
}

fn sf_le(a: u32, b: u32) -> bool {
    if (sf_is_nan(a) || sf_is_nan(b)) {
        return false;
    }
    return sf_key(a) <= sf_key(b);
}

fn sf_gt(a: u32, b: u32) -> bool {
    return sf_lt(b, a);
}

fn sf_ge(a: u32, b: u32) -> bool {
    return sf_le(b, a);
}

fn sf_eq(a: u32, b: u32) -> bool {
    if (sf_is_nan(a) || sf_is_nan(b)) {
        return false;
    }
    return sf_key(a) == sf_key(b);
}

// The selections of the stage: value < limit ? value : limit (lane_min), and
// value > 0 ? value : 0 (the light weights). The compiler makes the first the processor's
// minimum instruction, which reads its operands with denormals as zero like every other
// operation, so a denormal comes out as zero of its sign.
fn sf_lane_min(value: u32, limit: u32) -> u32 {
    return select(sf_daz(limit), sf_daz(value), sf_lt(value, limit));
}

fn sf_positive_or_zero(value: u32) -> u32 {
    return select(0u, value, (value - 0x00800000u) <= 0x7f000000u);
}

// Float to signed integer, cut toward zero. A NaN or a value outside the range of i32 gives
// 0x80000000, the processor's "integer indefinite". Returned as the i32's bits.
fn sf_to_i32(a_in: u32) -> u32 {
    let e = (a_in >> 23u) & 0xffu;
    if (e < 127u) {
        return 0u;
    }
    if (e >= 158u) {
        return 0x80000000u;
    }
    let m = (a_in & SF_MAN) | SF_HIDDEN;
    let mag = (m << 7u) >> (157u - e);
    return select(mag, 0u - mag, (a_in & SF_SIGN) != 0u);
}

// Float to unsigned integer, cut toward zero, for values from 0 up to 2^32 (the stage only
// converts values it has clamped into that range). Outside it the C++ conversion is not
// defined: this gives 0 below the range and for a NaN, and 0xffffffff above it.
fn sf_to_u32(a_in: u32) -> u32 {
    let e = (a_in >> 23u) & 0xffu;
    if (sf_is_nan(a_in) || (a_in & SF_SIGN) != 0u || e < 127u) {
        return 0u;
    }
    if (e >= 159u) {
        return 0xffffffffu;
    }
    let m = (a_in & SF_MAN) | SF_HIDDEN;
    return (m << 8u) >> (158u - e);
}

// Signed integer (its bits) to float, cut toward zero.
fn sf_from_i32(i: u32) -> u32 {
    if (i == 0u) {
        return 0u;
    }
    let sign = i & SF_SIGN;
    let mag = select(i, 0u - i, sign != 0u);
    let lz = countLeadingZeros(mag);
    let m = (mag << lz) >> 8u;
    return sign | ((158u - lz) << 23u) | (m & SF_MAN);
}

// The conversions of the stage with their clamps (zr_scene.cpp).

// color_byte: clamped above to the limit (a NaN too), below to -2147483520, cut to a whole
// number and reduced to 8 bits, so a negative value wraps.
fn sf_color_byte(value: u32, limit: u32) -> u32 {
    var v = select(limit, value, sf_lt(value, limit));
    if (sf_lt(v, 0xceffffffu)) {
        v = 0xceffffffu;
    }
    return sf_to_i32(v) & 0xffu;
}

// clamp_byte: the fog byte, 0 for a value that is not above 0, 255 from 255 on.
fn sf_clamp_byte(value: u32) -> u32 {
    if ((value - 0x00800000u) > 0x7f000000u) {
        return 0u;
    }
    if (value >= 0x437f0000u) {
        return 255u;
    }
    let e = value >> 23u;
    if (e < 127u) {
        return 0u;
    }
    return ((value & SF_MAN) | SF_HIDDEN) >> (150u - e);
}

// The depth of stage_positions: 0 for a value that is not above 0, 16777215 from there on.
fn sf_depth(value: u32) -> u32 {
    if ((value - 0x00800000u) > 0x7f000000u) {
        return 0u;
    }
    if (value >= 0x4b7fffffu) {
        return 0xffffffu;
    }
    let e = value >> 23u;
    if (e < 127u) {
        return 0u;
    }
    return ((value & SF_MAN) | SF_HIDDEN) >> (150u - e);
}
