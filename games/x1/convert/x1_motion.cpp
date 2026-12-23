#include "x1_motion.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace x1 {

namespace {

uint16_t u16_at(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
int16_t s16_at(const uint8_t *p) {
    return static_cast<int16_t>(u16_at(p));
}
uint32_t u32_at(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}
int32_t s32_at(const uint8_t *p) {
    return static_cast<int32_t>(u32_at(p));
}
float f32_at(const uint8_t *p) {
    uint32_t bits = u32_at(p);
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
}

const uint32_t kFpkMagic = 0x004B5046u; /* "FPK" */
const uint32_t kFcvMagic = 0x00564346u; /* "FCV" */
const uint32_t kMagicMask = 0x00FFFFFFu;

const float kFrameDuration = 0.033333335071802139f; /* 1 / 30 s */
const float kCursorScale = 1.5259021893143654e-05f; /* 1 / 65535 */
const uint32_t kMaxClipFrames = 3600;

const uint16_t kChannelFlagsEnd = 0xFFFF;
const uint16_t kChannelFlagInherit = 0x8000;
const uint16_t kKeyLinkPivot = 2;
const uint16_t kKeyLinkTranslation = 4;
const uint16_t kKeyLinkRotation = 8;
const uint16_t kKeyLinkMask = 0x0E;

/* ---- X1 CUR_MATRIX 4s representation (matches matrix_print.c & align.c) ----
 * Each matrix is 4 rows x 4 floats (column-major in glTF terms: rows[0..2].xyz are unit basis
 * vectors, rows[0..2].w hold per-axis scales, rows[3].xyz is translation, rows[3].w = 1). */
struct Mat4s {
    double m[4][4];
};

void mat4s_identity(Mat4s &out) {
    std::memset(&out, 0, sizeof(out));
    out.m[0][0] = out.m[1][1] = out.m[2][2] = 1.0;
    out.m[0][3] = out.m[1][3] = out.m[2][3] = out.m[3][3] = 1.0;
}

void mat4s_translate(Mat4s &cur, double dx, double dy, double dz) {
    const double s0 = cur.m[0][3] * dx;
    const double s1 = cur.m[1][3] * dy;
    const double s2 = cur.m[2][3] * dz;
    cur.m[3][0] += cur.m[0][0] * s0 + cur.m[1][0] * s1 + cur.m[2][0] * s2;
    cur.m[3][1] += cur.m[0][1] * s0 + cur.m[1][1] * s1 + cur.m[2][1] * s2;
    cur.m[3][2] += cur.m[0][2] * s0 + cur.m[1][2] * s1 + cur.m[2][2] * s2;
}

void mat4s_scale(Mat4s &cur, double sx, double sy, double sz) {
    cur.m[0][3] *= sx;
    cur.m[1][3] *= sy;
    cur.m[2][3] *= sz;
}

void mat4s_rot_x(Mat4s &cur, double a) {
    const double c = std::cos(a), s = std::sin(a);
    double r1[3] = {cur.m[1][0], cur.m[1][1], cur.m[1][2]};
    double r2[3] = {cur.m[2][0], cur.m[2][1], cur.m[2][2]};
    for (int k = 0; k < 3; k++) {
        cur.m[2][k] = r2[k] * c - r1[k] * s;
        cur.m[1][k] = r1[k] * c + r2[k] * s;
    }
    cur.m[3][3] = 1.0;
}

void mat4s_rot_y(Mat4s &cur, double a) {
    const double c = std::cos(a), s = std::sin(a);
    double r0[3] = {cur.m[0][0], cur.m[0][1], cur.m[0][2]};
    double r2[3] = {cur.m[2][0], cur.m[2][1], cur.m[2][2]};
    for (int k = 0; k < 3; k++) {
        cur.m[2][k] = r2[k] * c + r0[k] * s;
        cur.m[0][k] = r0[k] * c - r2[k] * s;
    }
    cur.m[3][3] = 1.0;
}

void mat4s_rot_z(Mat4s &cur, double a) {
    const double c = std::cos(a), s = std::sin(a);
    double r0[3] = {cur.m[0][0], cur.m[0][1], cur.m[0][2]};
    double r1[3] = {cur.m[1][0], cur.m[1][1], cur.m[1][2]};
    for (int k = 0; k < 3; k++) {
        cur.m[1][k] = r1[k] * c - r0[k] * s;
        cur.m[0][k] = r0[k] * c + r1[k] * s;
    }
    cur.m[3][3] = 1.0;
}

/* angles[0]=Z, angles[1]=Y, angles[2]=X (matches x1_CUR_MATRIX_Rzyx4s). */
void mat4s_rot_zyx(Mat4s &cur, const double angles[3]) {
    mat4s_rot_z(cur, angles[0]);
    mat4s_rot_y(cur, angles[1]);
    mat4s_rot_x(cur, angles[2]);
}

/* Multiplies cur by 4x3 local matrix (matches x1_CUR_MATRIX_4s3). */
void mat4s_mul3(Mat4s &cur, const Mat4s &local) {
    double r[3][3];
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 3; k++)
            r[i][k] = cur.m[0][k] * local.m[i][0] + cur.m[1][k] * local.m[i][1] + cur.m[2][k] * local.m[i][2];
    const double s0[3] = {cur.m[0][0] * cur.m[0][3], cur.m[0][1] * cur.m[0][3], cur.m[0][2] * cur.m[0][3]};
    const double s1[3] = {cur.m[1][0] * cur.m[1][3], cur.m[1][1] * cur.m[1][3], cur.m[1][2] * cur.m[1][3]};
    const double s2[3] = {cur.m[2][0] * cur.m[2][3], cur.m[2][1] * cur.m[2][3], cur.m[2][2] * cur.m[2][3]};
    for (int k = 0; k < 3; k++) {
        cur.m[3][k] += s0[k] * local.m[3][0] + s1[k] * local.m[3][1] + s2[k] * local.m[3][2];
        cur.m[0][k] = r[0][k];
        cur.m[1][k] = r[1][k];
        cur.m[2][k] = r[2][k];
    }
    cur.m[3][3] = 1.0;
}

/* Converts Mat4s to standard affine column-major 4x4 float matrix (matches x1_MATRIX_convert4). */
void mat4s_to_float16(const Mat4s &src, float out[16]) {
    for (int row = 0; row < 3; row++) {
        out[row * 4 + 0] = static_cast<float>(src.m[row][0] * src.m[row][3]);
        out[row * 4 + 1] = static_cast<float>(src.m[row][1] * src.m[row][3]);
        out[row * 4 + 2] = static_cast<float>(src.m[row][2] * src.m[row][3]);
        out[row * 4 + 3] = 0.0f;
    }
    out[12] = static_cast<float>(src.m[3][0]);
    out[13] = static_cast<float>(src.m[3][1]);
    out[14] = static_cast<float>(src.m[3][2]);
    out[15] = 1.0f;
}

/* Rotation turning the X axis onto direction, then transposed (matches x1_alignXAxis + transpose3). */
void align_x_axis_transposed(const double dir[3], Mat4s &out) {
    const double plane = dir[0] * dir[0] + dir[1] * dir[1];
    const double whole = plane + dir[2] * dir[2];
    const double h = std::sqrt(plane);
    double ay = 0.0, az = 0.0;
    if (whole > 1e-24) {
        ay = std::atan2(dir[2], h);
        if (plane > 1e-24)
            az = std::atan2(-dir[1], dir[0]);
    }
    Mat4s m;
    mat4s_identity(m);
    mat4s_rot_y(m, ay);
    mat4s_rot_z(m, az);
    /* Transpose upper 3x3. */
    mat4s_identity(out);
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            out.m[i][j] = m.m[j][i];
    out.m[3][0] = out.m[3][1] = out.m[3][2] = 0.0;
}

/* ---- FCV2 stream parsing & evaluation ---- */

struct FcvAttr {
    uint16_t channel_flags = 0;
    uint16_t value_mask = 0;
    uint16_t translation_index = 0;
    uint16_t pivot_index = 0;
    uint16_t rotation_index = 0;
};

struct FcvCursor {
    const uint8_t *p = nullptr;
    const uint8_t *end = nullptr;
    double frame_scale = 0.0;
    double frame_offset = 0.0;
    double step = kFrameDuration * 0.5;
};

size_t fcv2_sample_bytes(uint16_t type) {
    switch (type) {
    case 0:
    case 2:
    case 3: return 8;
    case 4: return 12;
    case 1: return 16;
    default: return 0;
    }
}

bool fcv2_read_attr(FcvCursor &cur, FcvAttr &attr) {
    attr = FcvAttr();
    if (!cur.p || cur.p + 4 > cur.end)
        return false;
    const uint16_t size = u16_at(cur.p);
    const uint16_t type = u16_at(cur.p + 2);
    if (type != 4) {
        attr.channel_flags = kChannelFlagsEnd;
        return true; /* returns end attr, leaves cursor untouched */
    }
    if (size < 4 || cur.p + 4 + size > cur.end)
        return false;
    attr.channel_flags = u16_at(cur.p + 4);
    attr.value_mask = u16_at(cur.p + 6);
    if (size >= 6)
        attr.translation_index = u16_at(cur.p + 8);
    if (size >= 8)
        attr.pivot_index = u16_at(cur.p + 10);
    if (size >= 10)
        attr.rotation_index = u16_at(cur.p + 12);
    cur.p += 4 + size;
    return true;
}

bool fcv2_eval_spline(FcvCursor &cur, uint16_t key_count, double frame_sec, double &out) {
    out = 0.0;
    if (key_count == 0 || cur.p + 8 > cur.end)
        return false;
    const uint8_t *keys = cur.p;
    const uint8_t *prev = keys;
    const uint16_t first_type = u16_at(prev);
    const size_t first_stride = fcv2_sample_bytes(first_type);
    if (first_stride == 0 || prev + first_stride > cur.end)
        return false;
    const uint8_t *next = prev + first_stride;
    const double t = frame_sec + cur.frame_offset;
    const double first_t = static_cast<double>(u16_at(prev + 2)) * cur.frame_scale;

    if (t <= first_t || key_count == 1) {
        out = f32_at(prev + 4);
        const uint8_t *scan = next;
        for (uint16_t i = 1; i < key_count; i++) {
            if (scan + 4 > cur.end)
                return false;
            const size_t st = fcv2_sample_bytes(u16_at(scan));
            if (st == 0 || scan + st > cur.end)
                return false;
            scan += st;
        }
        cur.p = scan;
        return true;
    }

    const uint8_t *near_prev = nullptr;
    const uint8_t *near_next = nullptr;
    double near_dist = first_t;
    for (uint16_t i = 1; i < key_count; i++) {
        if (next + 4 > cur.end)
            return false;
        const size_t st = fcv2_sample_bytes(u16_at(next));
        if (st == 0 || next + st > cur.end)
            return false;
        const double kt = static_cast<double>(u16_at(next + 2)) * cur.frame_scale;
        const double dist = t - kt;
        if (!near_prev && dist < cur.step) {
            near_dist = std::fabs(dist);
            near_prev = prev;
            near_next = next;
        }
        prev = next;
        next += st;
    }
    cur.p = next;
    if (!near_prev) {
        out = f32_at(prev + 4);
        return true;
    }
    if (near_dist < cur.step * 0.5) {
        out = f32_at(near_next + 4);
        return true;
    }

    const uint16_t pt = u16_at(near_prev);
    const uint16_t nt = u16_at(near_next);
    const double prev_t = static_cast<double>(u16_at(near_prev + 2)) * cur.frame_scale;
    const double next_t = static_cast<double>(u16_at(near_next + 2)) * cur.frame_scale;
    const double pv = f32_at(near_prev + 4);
    const double nv = f32_at(near_next + 4);
    double p_out = 0.0, n_in = 0.0;
    if (pt == 4)
        p_out = f32_at(near_prev + 8);
    else if (pt == 1)
        p_out = f32_at(near_prev + 12);
    if (nt == 1 || nt == 4)
        n_in = f32_at(near_next + 8);

    if (pt == 3) {
        out = pv;
    } else if (pt == 0) {
        const double span = next_t - prev_t;
        out = span != 0.0 ? pv + (nv - pv) * (t - prev_t) / span : pv;
    } else if (pt == 1 || pt == 2 || pt == 4) {
        const double span = next_t - prev_t;
        if (std::fabs(span) < 1e-12) {
            out = pv;
        } else {
            const double inv = 1.0 / span;
            const double dt = t - prev_t;
            const double dt2 = dt * dt;
            const double dt3 = dt2 * dt;
            const double inv2 = inv * inv;
            const double dt2_inv = dt2 * inv;
            const double dt3_inv2 = dt3 * inv2;
            const double three_dt2_inv2 = 3.0 * dt2 * inv2;
            const double two_dt3_inv3 = 2.0 * dt3_inv2 * inv;
            const double w_nt = dt3_inv2 - dt2_inv;
            const double w_pt = (w_nt - dt2_inv) + dt;
            const double w_pv = (two_dt3_inv3 - three_dt2_inv2) + 1.0;
            const double w_nv = three_dt2_inv2 - two_dt3_inv3;
            out = pv * w_pv + nv * w_nv + p_out * w_pt + n_in * w_nt;
        }
    }
    return true;
}

bool fcv2_get_pack_value(FcvCursor &cur, double frame_sec, double &out) {
    out = 0.0;
    if (!cur.p || cur.p + 4 > cur.end)
        return false;
    const uint16_t key_count = u16_at(cur.p);
    const uint16_t type_flags = u16_at(cur.p + 2);
    const uint16_t type = type_flags & 0xFu;
    switch (type) {
    case 1:
        if (cur.p + 8 > cur.end)
            return false;
        out = f32_at(cur.p + 4);
        cur.p += 8;
        return true;
    case 0:
        cur.p += 4;
        return true;
    case 3:
        cur.p += 4;
        return fcv2_eval_spline(cur, key_count, frame_sec, out);
    default:
        cur.p += 4;
        return true;
    }
}

bool read_vec3_fallback(FcvCursor &cur, const float fallback[3], uint32_t mask, double frame_sec, double out[3]) {
    for (int i = 0; i < 3; i++) {
        if (mask & (1u << i)) {
            if (!fcv2_get_pack_value(cur, frame_sec, out[i]))
                return false;
        } else {
            out[i] = fallback[i];
        }
    }
    return true;
}

bool read_vec3_fixed(FcvCursor &cur, double def_val, uint32_t mask, double frame_sec, double out[3]) {
    for (int i = 0; i < 3; i++) {
        if (mask & (1u << i)) {
            if (!fcv2_get_pack_value(cur, frame_sec, out[i]))
                return false;
        } else {
            out[i] = def_val;
        }
    }
    return true;
}

struct FcvEntry {
    const uint8_t *stream = nullptr;
    const uint8_t *end = nullptr;
    uint16_t first_frame = 0;
    uint16_t last_frame = 0;
    double frame_scale = 0.0;
    double frame_offset = 0.0;
    uint32_t attribute_hash = 0;
};

bool parse_fcv_entry(const uint8_t *data, size_t size, uint32_t attribute_id, FcvEntry &out) {
    out = FcvEntry();
    if (!data || size < 0x14 || (u32_at(data) & kMagicMask) != kFcvMagic)
        return false;
    const uint16_t format = u16_at(data + 4);
    const uint16_t frame_count = u16_at(data + 6);
    out.first_frame = u16_at(data + 8);
    out.last_frame = u16_at(data + 10);
    const int16_t frame_offset = s16_at(data + 12);
    out.end = data + size;

    if (format >= 2) {
        out.frame_scale = static_cast<double>(frame_count) * kCursorScale * kFrameDuration;
        out.frame_offset = static_cast<double>(frame_offset) * kFrameDuration;
        const uint32_t attr_size = u32_at(data + 0x10);
        if (attr_size < 4 || 0x10u + attr_size > size)
            return false;
        /* Walk attribute records (x1_FCV2_readAttribute). */
        size_t pos = 4;
        while (pos + 4 <= attr_size) {
            const uint8_t *rec = data + 0x10 + pos;
            const uint16_t rsize = u16_at(rec);
            const uint16_t rtype = u16_at(rec + 2);
            if (rtype == 1 && pos + 12 <= attr_size) {
                out.attribute_hash = u32_at(rec + 4) * 31u + u32_at(rec + 8);
            } else if (rtype == 2 && pos + 12 <= attr_size) {
                const uint8_t sel = rec[4];
                if ((sel & 0x7Fu) == (attribute_id & 0x7Fu) && (sel & 0x80u) != 0) {
                    out.first_frame = u16_at(rec + 6);
                    out.last_frame = u16_at(rec + 8);
                }
            }
            if (rtype == 0 || rsize == 0)
                break;
            pos += rsize;
        }
        out.stream = data + 0x10 + attr_size;
    } else {
        out.frame_scale =
            static_cast<double>(out.last_frame - out.first_frame) * kCursorScale * kFrameDuration;
        out.frame_offset = 0.0;
        out.stream = data + 0x10;
    }
    return out.last_frame >= out.first_frame;
}

struct SampledElement {
    double translation[3] = {0, 0, 0};
    double rotation[3] = {0, 0, 0};
    double scale[3] = {1, 1, 1};
    FcvAttr attr;
    bool valid = false;
};

struct ChainSlot {
    FcvAttr attr;
    double translation[3] = {0, 0, 0};
    double rotation[3] = {0, 0, 0};
    double scale[3] = {1, 1, 1};
};

/* Evaluates one frame of jnt with fcv at frame_sec, returning global affine matrices per channel. */
bool solve_jnt_frame(const JntFile &jnt, const FcvEntry &fcv, double frame_sec, std::vector<float> &out_mats) {
    const size_t n = jnt.channels.size();
    if (n == 0)
        return false;
    FcvCursor cur;
    cur.p = fcv.stream;
    cur.end = fcv.end;
    cur.frame_scale = fcv.frame_scale;
    cur.frame_offset = fcv.frame_offset;
    cur.step = kFrameDuration * 0.5;

    std::vector<SampledElement> elems(n);
    const bool attr_mismatch =
        (jnt.attribute_key != 0 && fcv.attribute_hash != 0 && fcv.attribute_hash != jnt.attribute_key);
    const size_t anim_limit = attr_mismatch ? std::min(static_cast<size_t>(jnt.primary_id), n) : n;
    bool pack_ended = false;
    /* Pass 1: sample all channels (x1_JNT_getVal / x1_JNT_getStaticVal2). When the pack hits
     * kChannelFlagsEnd or when skeleton/pack attribute keys differ past primary_id, remaining
     * channels fall back to their static .jnt default pose so hair/cloth chains stay attached. */
    for (size_t i = 0; i < n; i++) {
        const JntChannel &ch = jnt.channels[i];
        SampledElement &el = elems[i];
        FcvAttr attr;
        if (pack_ended || i >= anim_limit) {
            attr = FcvAttr();
        } else {
            if (!fcv2_read_attr(cur, attr))
                return false;
            if (attr.channel_flags == kChannelFlagsEnd) {
                pack_ended = true;
                attr = FcvAttr();
            }
        }
        el.attr = attr;
        el.valid = true;
        uint32_t mask = attr.value_mask;
        const bool inherit = (attr.channel_flags & kChannelFlagInherit) != 0;
        if (inherit) {
            if (!read_vec3_fallback(cur, ch.translation, mask, frame_sec, el.translation))
                return false;
            mask >>= 3;
            if (!read_vec3_fallback(cur, ch.rotation, mask, frame_sec, el.rotation))
                return false;
            mask >>= 3;
            if (!read_vec3_fixed(cur, 1.0, mask, frame_sec, el.scale))
                return false;
            if ((mask >> 1) & 1u) {
                double flag_val = 0.0;
                if (!fcv2_get_pack_value(cur, frame_sec, flag_val))
                    return false;
            }
            mask = 0;
        }
        switch (ch.type) {
        case 0:
        case 1:
            if (!inherit) {
                if (!read_vec3_fallback(cur, ch.translation, mask, frame_sec, el.translation))
                    return false;
                mask >>= 3;
                if (!read_vec3_fallback(cur, ch.rotation, mask, frame_sec, el.rotation))
                    return false;
                if (!read_vec3_fixed(cur, 1.0, mask >> 3, frame_sec, el.scale))
                    return false;
            }
            break;
        case 3:
            if (!read_vec3_fallback(cur, ch.translation, mask, frame_sec, el.translation))
                return false;
            if (!read_vec3_fallback(cur, ch.rotation, mask >> 3, frame_sec, el.rotation))
                return false;
            break;
        case 2:
            mask >>= 3;
            if (!read_vec3_fallback(cur, ch.rotation, mask, frame_sec, el.rotation))
                return false;
            if (!read_vec3_fixed(cur, 1.0, mask >> 3, frame_sec, el.scale))
                return false;
            for (int k = 0; k < 3; k++)
                el.translation[k] = ch.translation[k];
            if (ch.has_limits) {
                for (int k = 0; k < 3; k++) {
                    if ((ch.limit_flags >> k) & 1u)
                        el.rotation[k] = std::max(el.rotation[k], static_cast<double>(ch.limit_min[k]));
                    if ((ch.limit_flags >> (k + 3)) & 1u)
                        el.rotation[k] = std::min(el.rotation[k], static_cast<double>(ch.limit_max[k]));
                }
            }
            break;
        case 4:
            for (int k = 0; k < 3; k++)
                el.translation[k] = ch.translation[k];
            break;
        case 5:
            if (!read_vec3_fallback(cur, ch.translation, mask, frame_sec, el.translation))
                return false;
            mask >>= 3;
            if (!read_vec3_fallback(cur, ch.rotation, mask, frame_sec, el.rotation))
                return false;
            if (!read_vec3_fixed(cur, 1.0, mask >> 3, frame_sec, el.scale))
                return false;
            break;
        case 6:
        default: break;
        }
    }

    /* Pass 2: construct global Mat4s per channel (x1_JNT_constructMatrix). */
    std::vector<Mat4s> mats(n);
    for (size_t i = 0; i < n; i++)
        mat4s_identity(mats[i]);
    double root_corr[3] = {0.0, 0.0, 0.0};
    Mat4s basis;
    mat4s_identity(basis);
    ChainSlot chain[16];
    int chain_base = 0;
    int chain_count = 0;
    double chain_len = 0.0;

    for (size_t i = 0; i < n; i++) {
        const JntChannel &ch = jnt.channels[i];
        const SampledElement &el = elems[i];
        if (!el.valid)
            continue;
        const uint16_t flags = el.attr.channel_flags;
        const size_t parent_idx = ch.parent < n ? static_cast<size_t>(ch.parent) : 0;
        switch (ch.type) {
        case 0:
        case 1: {
            Mat4s curm = mats[parent_idx];
            if (flags & kKeyLinkMask) {
                if ((flags & kKeyLinkTranslation) && el.attr.translation_index < i) {
                    const Mat4s &src = mats[el.attr.translation_index];
                    curm.m[3][0] = src.m[3][0];
                    curm.m[3][1] = src.m[3][1];
                    curm.m[3][2] = src.m[3][2];
                } else {
                    mat4s_translate(curm, el.translation[0], el.translation[1], el.translation[2]);
                }
                if ((flags & kKeyLinkRotation) && el.attr.rotation_index < i) {
                    const Mat4s &src = mats[el.attr.rotation_index];
                    for (int r = 0; r < 3; r++)
                        for (int c = 0; c < 3; c++)
                            curm.m[r][c] = src.m[r][c];
                } else {
                    mat4s_rot_zyx(curm, el.rotation);
                    mat4s_scale(curm, el.scale[0], el.scale[1], el.scale[2]);
                }
            } else {
                mat4s_translate(curm, el.translation[0], el.translation[1], el.translation[2]);
                mat4s_rot_zyx(curm, el.rotation);
                mat4s_scale(curm, el.scale[0], el.scale[1], el.scale[2]);
            }
            mats[i] = curm;
            break;
        }
        case 3: {
            Mat4s curm = mats[parent_idx];
            chain_base = static_cast<int>(i);
            mat4s_translate(curm, el.translation[0], el.translation[1], el.translation[2]);
            mat4s_rot_zyx(curm, el.rotation);
            basis = curm;
            mats[i] = curm;
            chain_len = 0.0;
            chain[0].attr = el.attr;
            chain[0].translation[0] = basis.m[3][0];
            chain[0].translation[1] = basis.m[3][1];
            chain[0].translation[2] = basis.m[3][2];
            chain_count = 1;
            break;
        }
        case 2: {
            if (chain_count < 15) {
                ChainSlot &slot = chain[chain_count];
                chain_len += el.translation[0];
                slot.attr = el.attr;
                for (int k = 0; k < 3; k++) {
                    slot.translation[k] = el.translation[k];
                    slot.rotation[k] = el.rotation[k];
                    slot.scale[k] = el.scale[k];
                }
                if (ch.translation_direction >= 0.0f)
                    slot.translation[0] = -el.translation[0];
                chain_count++;
            }
            break;
        }
        case 4: {
            bool have_target = false;
            double target[3] = {0, 0, 0};
            if ((flags & kKeyLinkMask) && (flags & kKeyLinkTranslation) && el.attr.translation_index < i) {
                const Mat4s &tmat = mats[el.attr.translation_index];
                target[0] = tmat.m[3][0] + root_corr[0];
                target[1] = tmat.m[3][1] + root_corr[1];
                target[2] = tmat.m[3][2] + root_corr[2];
                have_target = true;
            }
            if (!have_target) {
                Mat4s curm = basis;
                for (int idx = 1; idx < chain_count; idx++) {
                    ChainSlot &slot = chain[idx];
                    slot.translation[0] = std::fabs(slot.translation[0]);
                    if ((slot.attr.channel_flags & kKeyLinkRotation) && slot.attr.rotation_index < i) {
                        const Mat4s &rmat = mats[slot.attr.rotation_index];
                        mat4s_translate(curm, slot.translation[0], slot.translation[1], slot.translation[2]);
                        for (int r = 0; r < 3; r++)
                            for (int c = 0; c < 3; c++)
                                curm.m[r][c] = rmat.m[r][c];
                    } else {
                        mat4s_translate(curm, slot.translation[0], slot.translation[1], slot.translation[2]);
                        mat4s_rot_zyx(curm, slot.rotation);
                        mat4s_scale(curm, slot.scale[0], slot.scale[1], slot.scale[2]);
                    }
                    if (chain_base + idx < static_cast<int>(n))
                        mats[static_cast<size_t>(chain_base + idx)] = curm;
                }
                mat4s_translate(curm, el.translation[0], el.translation[1], el.translation[2]);
                mats[i] = curm;
            } else if (chain_count < 16) {
                ChainSlot &end_slot = chain[chain_count];
                end_slot.attr = el.attr;
                for (int k = 0; k < 3; k++)
                    end_slot.translation[k] = el.translation[k];
                chain_count++;

                auto to_basis_local = [&](const Mat4s &b, const double v[3], double out[3]) {
                    out[0] = b.m[0][0] * v[0] + b.m[0][1] * v[1] + b.m[0][2] * v[2];
                    out[1] = b.m[1][0] * v[0] + b.m[1][1] * v[1] + b.m[1][2] * v[2];
                    out[2] = b.m[2][0] * v[0] + b.m[2][1] * v[1] + b.m[2][2] * v[2];
                };

                if (chain_count == 4) {
                    /* 2-bone analytical IK chain (upper + lower limb). */
                    double diff[3] = {target[0] - chain[0].translation[0], target[1] - chain[0].translation[1],
                                      target[2] - chain[0].translation[2]};
                    double axis[3];
                    to_basis_local(basis, diff, axis);
                    double dist_sq = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
                    Mat4s align;
                    align_x_axis_transposed(axis, align);
                    mat4s_mul3(basis, align);
                    if ((chain[1].attr.channel_flags & kKeyLinkPivot) && chain[1].attr.pivot_index < i) {
                        const Mat4s &pmat = mats[chain[1].attr.pivot_index];
                        double pd[3] = {pmat.m[3][0] - basis.m[3][0], pmat.m[3][1] - basis.m[3][1],
                                        pmat.m[3][2] - basis.m[3][2]};
                        double paxis[3];
                        to_basis_local(basis, pd, paxis);
                        const double rad = std::sqrt(paxis[1] * paxis[1] + paxis[2] * paxis[2]);
                        double pangle = rad > 1e-12 ? -std::atan2(-paxis[2] / rad, paxis[1] / rad) : 0.0;
                        mat4s_rot_x(basis, pangle);
                        mat4s_scale(basis, chain[1].scale[0], chain[1].scale[1], chain[1].scale[2]);
                    } else {
                        mat4s_rot_x(basis, chain[1].rotation[2]);
                        mat4s_scale(basis, chain[1].scale[0], chain[1].scale[1], chain[1].scale[2]);
                    }
                    double dist = std::sqrt(dist_sq);
                    double seg = chain[2].translation[0];
                    const double lower_len = chain[3].translation[0];
                    const bool neg = seg < 0.0;
                    const double mag = std::fabs(seg);
                    if (neg)
                        chain[2].translation[0] = mag;
                    double cosine = 1.0, sine = 0.0;
                    const double denom = 2.0 * mag * dist;
                    if (denom > 1e-12) {
                        cosine = (dist * dist + mag * mag - lower_len * lower_len) / denom;
                        if (cosine > 1.0)
                            cosine = 1.0;
                        else if (cosine < -1.0)
                            cosine = -1.0;
                        sine = std::sqrt(std::max(0.0, 1.0 - cosine * cosine));
                        if (neg)
                            sine = -sine;
                    }
                    const double jangle = std::atan2(sine, cosine);
                    Mat4s upper = basis;
                    mat4s_rot_z(upper, jangle);
                    if (chain_base + 1 < static_cast<int>(n))
                        mats[static_cast<size_t>(chain_base + 1)] = upper;
                    mat4s_translate(upper, chain[2].translation[0], chain[2].translation[1], chain[2].translation[2]);
                    basis = upper;
                    double d2[3] = {target[0] - basis.m[3][0], target[1] - basis.m[3][1], target[2] - basis.m[3][2]};
                    double axis2[3];
                    to_basis_local(basis, d2, axis2);
                    align_x_axis_transposed(axis2, align);
                    mat4s_mul3(basis, align);
                    if (chain_base + 2 < static_cast<int>(n))
                        mats[static_cast<size_t>(chain_base + 2)] = basis;
                    mat4s_translate(basis, el.translation[0], el.translation[1], el.translation[2]);
                    mats[i] = basis;
                } else if (chain_count == 3) {
                    /* 1-bone aim chain. */
                    double diff[3] = {target[0] - chain[0].translation[0], target[1] - chain[0].translation[1],
                                      target[2] - chain[0].translation[2]};
                    double axis[3];
                    to_basis_local(basis, diff, axis);
                    Mat4s align;
                    align_x_axis_transposed(axis, align);
                    Mat4s curm = basis;
                    mat4s_mul3(curm, align);
                    mat4s_rot_x(curm, chain[1].rotation[2]);
                    mat4s_scale(curm, chain[1].scale[0], chain[1].scale[1], chain[1].scale[2]);
                    if (chain_base + 1 < static_cast<int>(n))
                        mats[static_cast<size_t>(chain_base + 1)] = curm;
                    mat4s_translate(curm, el.translation[0], el.translation[1], el.translation[2]);
                    if (chain_base + 2 < static_cast<int>(n))
                        mats[static_cast<size_t>(chain_base + 2)] = curm;
                } else if (chain_count > 4) {
                    /* Multi-link IK chain. */
                    double diff[3] = {target[0] - chain[0].translation[0], target[1] - chain[0].translation[1],
                                      target[2] - chain[0].translation[2]};
                    double axis[3];
                    to_basis_local(basis, diff, axis);
                    double dist_sq = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
                    Mat4s align;
                    align_x_axis_transposed(axis, align);
                    mat4s_mul3(basis, align);
                    int idx = 2;
                    for (; idx < chain_count - 1; idx++) {
                        double seg = chain[idx + 1].translation[0];
                        const double rem = chain_len - seg;
                        const bool neg = seg < 0.0;
                        const double mag = std::fabs(seg);
                        if (neg)
                            chain[idx + 1].translation[0] = mag;
                        const double dist = std::sqrt(dist_sq);
                        double cosine = 1.0, sine = 0.0;
                        const double denom = 2.0 * mag * dist;
                        if (denom > 1e-12) {
                            cosine = (dist * dist + mag * mag - rem * rem) / denom;
                            if (cosine > 1.0)
                                cosine = 1.0;
                            else if (cosine < -1.0)
                                cosine = -1.0;
                            sine = std::sqrt(std::max(0.0, 1.0 - cosine * cosine));
                            if (neg)
                                sine = -sine;
                        }
                        const double cangle = std::atan2(sine, cosine);
                        Mat4s curm = basis;
                        mat4s_rot_z(curm, cangle);
                        if (chain_base + idx < static_cast<int>(n))
                            mats[static_cast<size_t>(chain_base + idx)] = curm;
                        mat4s_translate(curm, elems[static_cast<size_t>(idx)].translation[0],
                                        elems[static_cast<size_t>(idx)].translation[1],
                                        elems[static_cast<size_t>(idx)].translation[2]);
                        basis = curm;
                    }
                    double d2[3] = {target[0] - basis.m[3][0], target[1] - basis.m[3][1], target[2] - basis.m[3][2]};
                    double axis2[3];
                    to_basis_local(basis, d2, axis2);
                    align_x_axis_transposed(axis2, align);
                    mat4s_mul3(basis, align);
                    if (chain_base + idx < static_cast<int>(n))
                        mats[static_cast<size_t>(chain_base + idx)] = basis;
                    if (idx + 1 < 16)
                        mat4s_translate(basis, chain[idx + 1].translation[0], chain[idx + 1].translation[1],
                                        chain[idx + 1].translation[2]);
                    mats[i] = basis;
                }
            }
            break;
        }
        case 5: {
            Mat4s curm = mats[parent_idx];
            mat4s_translate(curm, el.translation[0], el.translation[1], el.translation[2]);
            mat4s_rot_zyx(curm, el.rotation);
            mat4s_scale(curm, el.scale[0], el.scale[1], el.scale[2]);
            mats[i] = curm;
            break;
        }
        case 6:
        default: break;
        }

        if (flags & kChannelFlagInherit) {
            root_corr[0] = root_corr[1] = root_corr[2] = 0.0;
            if (i >= 4 && std::fabs(mats[i - 1].m[3][1]) > 1e-12) {
                mats[i].m[3][1] *= (static_cast<double>(jnt.channels[i - 1].translation[1]) + mats[0].m[3][1]) /
                                   mats[i - 1].m[3][1];
            }
            /* Default channel_index = 0: snap root translation onto parent and store offset in root_corr. */
            const Mat4s &pmat = mats[parent_idx];
            root_corr[0] = -(mats[i].m[3][0] - pmat.m[3][0]);
            root_corr[1] = -(mats[i].m[3][1] - pmat.m[3][1]);
            root_corr[2] = -(mats[i].m[3][2] - pmat.m[3][2]);
            mats[i].m[3][0] = pmat.m[3][0];
            mats[i].m[3][1] = pmat.m[3][1];
            mats[i].m[3][2] = pmat.m[3][2];
        }
    }

    out_mats.resize(n * 16);
    for (size_t i = 0; i < n; i++)
        mat4s_to_float16(mats[i], &out_mats[i * 16]);
    return true;
}

} // namespace

bool parse_jnt(const uint8_t *data, size_t size, JntFile &out) {
    out = JntFile();
    if (!data || size < 0x14)
        return false;
    out.version = u16_at(data + 4);
    out.channel_limit = u16_at(data + 6);
    out.primary_id = u16_at(data + 8);
    out.secondary_id = u16_at(data + 10);
    if (out.channel_limit == 0 || out.channel_limit > 1024)
        return false;

    size_t ch_offset = 0x10;
    if (out.version >= 2) {
        const int32_t attr_size = s32_at(data + 0x10);
        if (attr_size < 4 || 0x10u + static_cast<size_t>(attr_size) > size)
            return false;
        /* Read skeleton attribute block (x1_JNT_readAttribute). */
        size_t pos = 4;
        while (pos + 4 <= static_cast<size_t>(attr_size)) {
            const uint8_t *rec = data + 0x10 + pos;
            const uint16_t rsize = u16_at(rec);
            const uint16_t rtype = u16_at(rec + 2);
            if (rtype == 1 && pos + 12 <= static_cast<size_t>(attr_size)) {
                out.attribute_key = u32_at(rec + 4) * 31u + u32_at(rec + 8);
                const char *text = reinterpret_cast<const char *>(rec + 4);
                out.attribute_name.assign(text, strnlen(text, 8));
            }
            if (rtype == 0 || rsize == 0)
                break;
            pos += rsize;
        }
        ch_offset = 0x10u + static_cast<size_t>(attr_size);
    }

    if (ch_offset + static_cast<size_t>(out.channel_limit) * 0x40u > size)
        return false;

    out.channels.resize(out.channel_limit);
    for (uint16_t i = 0; i < out.channel_limit; i++) {
        const size_t at = ch_offset + static_cast<size_t>(i) * 0x40u;
        const uint8_t *p = data + at;
        JntChannel &ch = out.channels[i];
        ch.type = u16_at(p + 0x00);
        ch.interp_flags = u16_at(p + 0x02);
        const int32_t rlim_off = s32_at(p + 0x04);
        ch.parent = u16_at(p + 0x0E);
        for (int k = 0; k < 3; k++) {
            ch.translation[k] = f32_at(p + 0x10 + k * 4);
            ch.rotation[k] = f32_at(p + 0x20 + k * 4);
        }
        ch.translation_direction = f32_at(p + 0x38);
        if (rlim_off > 0 && at + static_cast<size_t>(rlim_off) + 4 <= size) {
            const size_t hdr = at + static_cast<size_t>(rlim_off);
            const uint16_t val_off = u16_at(data + hdr);
            if (val_off > 0 && hdr + val_off + 28 <= size) {
                const uint8_t *lim = data + hdr + val_off;
                ch.has_limits = true;
                for (int k = 0; k < 3; k++)
                    ch.limit_min[k] = f32_at(lim + k * 4);
                ch.limit_flags = u16_at(lim + 12);
                for (int k = 0; k < 3; k++)
                    ch.limit_max[k] = f32_at(lim + 16 + k * 4);
            }
        }
    }

    /* Map channels -> skin joint indices following x1_JNT_setModelMatrix's two passes. */
    out.channel_to_skin_joint.assign(out.channel_limit, -1);
    const size_t pass1 =
        std::min(static_cast<size_t>(out.primary_id) + static_cast<size_t>(out.secondary_id), out.channels.size());
    int32_t matrix_index = 0;
    for (size_t i = 0; i < pass1; i++) {
        if (out.channels[i].type == 2) {
            out.channel_to_skin_joint[i] = matrix_index;
            if (static_cast<size_t>(matrix_index) >= out.skin_joint_to_channel.size())
                out.skin_joint_to_channel.resize(static_cast<size_t>(matrix_index) + 1, -1);
            out.skin_joint_to_channel[static_cast<size_t>(matrix_index)] = static_cast<int32_t>(i);
            matrix_index++;
        } else if (out.channels[i].type == 5 || out.channels[i].type == 6) {
            matrix_index++;
        }
    }
    matrix_index = 0;
    for (size_t i = pass1; i < out.channels.size(); i++) {
        if (out.channels[i].type == 2) {
            out.channel_to_skin_joint[i] = matrix_index;
            if (static_cast<size_t>(matrix_index) >= out.skin_joint_to_channel.size())
                out.skin_joint_to_channel.resize(static_cast<size_t>(matrix_index) + 1, -1);
            if (out.skin_joint_to_channel[static_cast<size_t>(matrix_index)] < 0)
                out.skin_joint_to_channel[static_cast<size_t>(matrix_index)] = static_cast<int32_t>(i);
            matrix_index++;
        } else if (out.channels[i].type == 5 || out.channels[i].type == 6) {
            matrix_index++;
        }
    }
    return true;
}

void apply_jnt_parents(const JntFile &jnt, const std::vector<int32_t> &skin_joint_nodes,
                       std::vector<zgc::GltfJoint> &joints) {
    const size_t count = std::min(skin_joint_nodes.size(), jnt.skin_joint_to_channel.size());
    for (size_t k = 0; k < count; k++) {
        const int32_t node = skin_joint_nodes[k];
        const int32_t ch = jnt.skin_joint_to_channel[k];
        if (node < 0 || static_cast<size_t>(node) >= joints.size() || ch < 0 ||
            static_cast<size_t>(ch) >= jnt.channels.size())
            continue;
        /* Walk up ancestors in the .jnt channel tree until we find a skin joint (type == 2). */
        int32_t p = jnt.channels[static_cast<size_t>(ch)].parent;
        int32_t parent_skin = -1;
        for (int steps = 0; steps < 64 && p >= 0 && static_cast<size_t>(p) < jnt.channels.size(); steps++) {
            if (p == ch)
                break;
            const int32_t sj = jnt.channel_to_skin_joint[static_cast<size_t>(p)];
            if (sj >= 0 && static_cast<size_t>(sj) < skin_joint_nodes.size() && sj != static_cast<int32_t>(k)) {
                parent_skin = sj;
                break;
            }
            const int32_t next_p = jnt.channels[static_cast<size_t>(p)].parent;
            if (next_p == p)
                break;
            p = next_p;
        }
        joints[static_cast<size_t>(node)].parent = parent_skin >= 0 ? skin_joint_nodes[static_cast<size_t>(parent_skin)]
                                                                    : -1;
    }
}

void append_fpk_animations(const JntFile &jnt, const uint8_t *fpk_data, size_t fpk_size,
                           const std::string &name_prefix, const std::vector<int32_t> &skin_joint_nodes,
                           const std::vector<zgc::GltfJoint> &joints,
                           std::vector<zgc::GltfAnimation> &out_animations) {
    if (!fpk_data || fpk_size < 16 || jnt.channels.empty() || skin_joint_nodes.empty())
        return;

    /* Collect valid (skin_joint_index -> gltf_joint_index, jnt_channel_index) pairs. */
    std::vector<int32_t> joint_indices;
    std::vector<size_t> joint_channels;
    const size_t limit = std::min(skin_joint_nodes.size(), jnt.skin_joint_to_channel.size());
    for (size_t k = 0; k < limit; k++) {
        if (skin_joint_nodes[k] >= 0 && jnt.skin_joint_to_channel[k] >= 0) {
            joint_indices.push_back(skin_joint_nodes[k]);
            joint_channels.push_back(static_cast<size_t>(jnt.skin_joint_to_channel[k]));
        }
    }
    if (joint_indices.empty())
        return;

    struct RawEntry {
        uint32_t index = 0;
        const uint8_t *data = nullptr;
        size_t size = 0;
        uint32_t attr_id = 0;
    };
    std::vector<RawEntry> entries;
    const uint32_t sig = u32_at(fpk_data) & kMagicMask;
    if (sig == kFcvMagic) {
        entries.push_back({0, fpk_data, fpk_size, 0});
    } else if (sig == kFpkMagic) {
        const uint16_t format = u16_at(fpk_data + 4);
        const int32_t count_i = s32_at(fpk_data + 8);
        const uint16_t data_offset = u16_at(fpk_data + 14);
        if (count_i <= 0 || count_i > 1024 || 16u + static_cast<size_t>(count_i) * 4u > fpk_size)
            return;
        const uint32_t count = static_cast<uint32_t>(count_i);
        const bool has_slots =
            format >= 3 && (16u + static_cast<size_t>(count) * 8u <= fpk_size);
        for (uint32_t i = 0; i < count; i++) {
            uint32_t off = u32_at(fpk_data + 16 + static_cast<size_t>(i) * 4);
            if (off == 0)
                continue;
            if (format == 2)
                off += data_offset;
            if (off >= fpk_size)
                continue;
            const uint32_t attr_id = has_slots ? u16_at(fpk_data + 16 + (static_cast<size_t>(count) + i) * 4) : 0;
            entries.push_back({i, fpk_data + off, fpk_size - off, attr_id});
        }
    } else {
        return;
    }

    for (const RawEntry &raw : entries) {
        FcvEntry fcv;
        if (!parse_fcv_entry(raw.data, raw.size, raw.attr_id, fcv))
            continue;
        const uint32_t frame_count =
            std::min(kMaxClipFrames, static_cast<uint32_t>(fcv.last_frame - fcv.first_frame) + 1u);
        std::vector<float> times(frame_count);
        std::vector<float> global_poses(static_cast<size_t>(frame_count) * joint_indices.size() * 16);
        std::vector<float> frame_mats;
        bool ok = true;
        for (uint32_t f = 0; f < frame_count; f++) {
            const double sample_sec = static_cast<double>(fcv.first_frame + f) * kFrameDuration;
            times[f] = static_cast<float>(f) * kFrameDuration;
            if (!solve_jnt_frame(jnt, fcv, sample_sec, frame_mats)) {
                ok = false;
                break;
            }
            for (size_t s = 0; s < joint_indices.size(); s++) {
                std::memcpy(&global_poses[(static_cast<size_t>(f) * joint_indices.size() + s) * 16],
                            &frame_mats[joint_channels[s] * 16], 16 * sizeof(float));
            }
        }
        if (!ok)
            continue;
        char clip_name[128];
        std::snprintf(clip_name, sizeof(clip_name), "%s_%03u", name_prefix.c_str(), raw.index);
        zgc::GltfAnimation anim;
        if (zgc::build_gltf_animation(clip_name, joints, joint_indices, times, global_poses, anim))
            out_animations.push_back(std::move(anim));
    }
}

} // namespace x1
