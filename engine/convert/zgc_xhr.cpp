#include "engine/zgc_xhr.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace zgc {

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
void f32_array(const uint8_t *p, float *out, size_t n) {
    for (size_t i = 0; i < n; i++)
        out[i] = f32_at(p + i * 4);
}

const uint16_t kXacKeyTypeMask = 0x0FFF;
const uint16_t kXacKeyEnd = 0x4000;
const uint16_t kXacKeyLinear = 0x8000;
const float kFrameTime = 0.0333333351f; /* 1 / 30 s */
const float kTangentScale = 1.0e-4f;
const uint32_t kMaxClipFrames = 3600; /* 2 minutes at 30 fps safety cap */

/* Column-major 4x4 matrix operations matching xglCurMul*. */
void mat_identity(double m[16]) {
    for (int i = 0; i < 16; i++)
        m[i] = (i % 5 == 0) ? 1.0 : 0.0;
}

void mat_mul(const double a[16], const double b[16], double out[16]) {
    double r[16];
    for (int c = 0; c < 4; c++)
        for (int row = 0; row < 4; row++) {
            double s = 0.0;
            for (int k = 0; k < 4; k++)
                s += a[k * 4 + row] * b[c * 4 + k];
            r[c * 4 + row] = s;
        }
    std::memcpy(out, r, sizeof(r));
}

void mat_translate(double m[16], const double t[3]) {
    if (t[0] == 0.0 && t[1] == 0.0 && t[2] == 0.0)
        return;
    for (int row = 0; row < 3; row++)
        m[12 + row] += m[row] * t[0] + m[4 + row] * t[1] + m[8 + row] * t[2];
}

void mat_scale(double m[16], double sx, double sy, double sz) {
    if (sx == 1.0 && sy == 1.0 && sz == 1.0)
        return;
    for (int row = 0; row < 3; row++) {
        m[row] *= sx;
        m[4 + row] *= sy;
        m[8 + row] *= sz;
    }
}

void mat_rot_x(double m[16], double angle) {
    if (angle == 0.0)
        return;
    const double c = std::cos(angle), s = std::sin(angle);
    for (int row = 0; row < 3; row++) {
        const double c1 = m[4 + row], c2 = m[8 + row];
        m[4 + row] = c1 * c + c2 * s;
        m[8 + row] = c2 * c - c1 * s;
    }
}

void mat_rot_y(double m[16], double angle) {
    if (angle == 0.0)
        return;
    const double c = std::cos(angle), s = std::sin(angle);
    for (int row = 0; row < 3; row++) {
        const double c0 = m[row], c2 = m[8 + row];
        m[row] = c0 * c - c2 * s;
        m[8 + row] = c2 * c + c0 * s;
    }
}

void mat_rot_z(double m[16], double angle) {
    if (angle == 0.0)
        return;
    const double c = std::cos(angle), s = std::sin(angle);
    for (int row = 0; row < 3; row++) {
        const double c0 = m[row], c1 = m[4 + row];
        m[row] = c0 * c + c1 * s;
        m[4 + row] = c1 * c - c0 * s;
    }
}

void mat_rot_zyx(double m[16], const double r[3]) {
    mat_rot_z(m, r[2]);
    mat_rot_y(m, r[1]);
    mat_rot_x(m, r[0]);
}

/* ---- XAC keyframe curve evaluation ---- */

size_t xac_key_stride(uint16_t type) {
    switch (type) {
    case 0:
    case 1:
    case 6: return 8;
    case 2:
    case 3: return 12;
    case 5: return 16;
    default: return 0;
    }
}

float xac_key_fixed412(const uint8_t *p) {
    const int16_t fp = s16_at(p);
    return static_cast<float>(fp) * (1.0f / 4096.0f);
}

float xac_key_value(const uint8_t *key) {
    switch (u16_at(key) & kXacKeyTypeMask) {
    case 0:
    case 1: return f32_at(key + 4);
    case 2:
    case 3: return f32_at(key + 8);
    case 5: return f32_at(key + 12);
    case 6: return xac_key_fixed412(key + 6);
    default: return 0.0f;
    }
}

float xac_key_in_tangent(const uint8_t *key) {
    switch (u16_at(key) & kXacKeyTypeMask) {
    case 0: return 0.0f;
    case 2:
    case 5: return f32_at(key + 4);
    case 3: return static_cast<float>(u16_at(key + 4)) * kTangentScale;
    case 6: return xac_key_fixed412(key + 4);
    default: return 0.0f;
    }
}

float xac_key_out_tangent(const uint8_t *key) {
    switch (u16_at(key) & kXacKeyTypeMask) {
    case 0: return 0.0f;
    case 2: return f32_at(key + 4);
    case 3: return static_cast<float>(u16_at(key + 6)) * kTangentScale;
    case 5: return f32_at(key + 8);
    case 6: return xac_key_fixed412(key + 4);
    default: return 0.0f;
    }
}

float xac_eval_linear(float time, const uint8_t *k0, const uint8_t *k1) {
    const float t0 = static_cast<float>(s16_at(k0 + 2));
    const float t1 = static_cast<float>(s16_at(k1 + 2));
    float span = t1 - t0;
    if (span == 0.0f)
        span = 1.0f;
    const float v0 = xac_key_value(k0);
    const float v1 = xac_key_value(k1);
    return v0 + (v1 - v0) * ((time - t0) / span);
}

float xac_eval_cubic(float time, const uint8_t *k0, const uint8_t *k1) {
    const double v0 = xac_key_value(k0);
    const double v3 = xac_key_value(k1);
    const double a0 = xac_key_out_tangent(k0);
    const double a1 = xac_key_in_tangent(k1);
    const double t0 = static_cast<double>(s16_at(k0 + 2)) * static_cast<double>(kFrameTime);
    const double t3 = static_cast<double>(s16_at(k1 + 2)) * static_cast<double>(kFrameTime);
    const double span = t3 - t0;
    if (std::fabs(span) < 1e-12)
        return static_cast<float>(v0);
    const double cos0 = std::cos(a0), sin0 = std::sin(a0);
    const double cos1 = std::cos(a1), sin1 = std::sin(a1);
    const double r0 = cos0 != 0.0 ? sin0 / cos0 : 5729578.0;
    const double r1 = cos1 != 0.0 ? sin1 / cos1 : 5729578.0;
    const double delta = v3 - v0;
    const double s0 = span * r0;
    const double s1 = span * r1;
    const double inv_sq = 1.0 / (span * span);
    const double c3 = v0;
    const double c2 = r0;
    const double c1 = (3.0 * delta - 2.0 * s0 - s1) * inv_sq;
    const double c0 = ((s0 + s1) - 2.0 * delta) * inv_sq / span;
    const double dt = (static_cast<double>(time) - static_cast<double>(s16_at(k0 + 2))) * static_cast<double>(kFrameTime);
    return static_cast<float>(dt * (dt * (dt * c0 + c1) + c2) + c3);
}

/* Evaluates one XAC curve starting at *cursor and advances *cursor past the end key.
 * Returns false if the stream is out of bounds or hits an unknown key type. */
bool xac_eval_curve(float time, const uint8_t *end, const uint8_t *&cursor, float &out) {
    if (!cursor || cursor + 4 > end)
        return false;
    float eval_time = time;
    const float first_origin = static_cast<float>(s16_at(cursor + 2));
    if (eval_time < first_origin)
        eval_time = first_origin;
    bool searching = true;
    out = 0.0f;
    const uint8_t *key = cursor;
    for (int safety = 0; safety < 65536; safety++) {
        if (key + 4 > end)
            return false;
        const uint16_t tf = u16_at(key);
        const uint16_t type = tf & kXacKeyTypeMask;
        const size_t stride = xac_key_stride(type);
        if (stride == 0 || key + stride > end)
            return false;
        const uint8_t *next = key + stride;
        if (searching) {
            if (tf & kXacKeyEnd) {
                out = xac_key_value(key);
                searching = false;
            } else {
                if (next + 4 > end)
                    return false;
                const float origin = static_cast<float>(s16_at(key + 2));
                const float next_origin = static_cast<float>(s16_at(next + 2));
                if (origin <= eval_time && eval_time < next_origin) {
                    const uint16_t next_tf = u16_at(next);
                    if (type == 1 || ((tf & kXacKeyLinear) && next_tf == 1))
                        out = xac_eval_linear(eval_time, key, next);
                    else
                        out = xac_eval_cubic(eval_time, key, next);
                    searching = false;
                }
            }
        }
        key = next;
        if (tf & kXacKeyEnd) {
            cursor = key;
            return true;
        }
    }
    return false;
}

/* Reads one 9-channel transform block from cursor (or uses defaults when cursor == nullptr). */
bool xac_eval_node(const XhrNode &node, bool dynamics_weight, float time, const uint8_t *end, const uint8_t *&cursor,
                   double values[9], int32_t &flags_out) {
    flags_out = node.flags;
    values[0] = node.translation[0];
    values[1] = node.translation[1];
    values[2] = node.translation[2];
    values[3] = node.rotation[0];
    values[4] = node.rotation[1];
    values[5] = node.rotation[2];
    values[6] = node.scale[0];
    values[7] = node.scale[1];
    values[8] = node.scale[2];
    if (!cursor) {
        flags_out &= ~2;
        return true;
    }
    const size_t header_bytes = dynamics_weight ? 8 : 4;
    if (cursor + header_bytes > end)
        return false;
    const uint16_t ch_flags = u16_at(cursor);
    const uint16_t mode_flags = u16_at(cursor + 2);
    if (mode_flags & 1)
        flags_out |= 2;
    else
        flags_out &= ~2;
    const uint8_t *p = cursor + header_bytes;
    for (int ch = 0; ch < 9; ch++) {
        if (ch_flags & (1u << ch)) {
            float v = 0.0f;
            if (!xac_eval_curve(time, end, p, v))
                return false;
            values[ch] = static_cast<double>(v);
        }
    }
    cursor = p;
    return true;
}

struct XacEntryView {
    const uint8_t *base = nullptr;
    const uint8_t *end = nullptr;
    float version = 0.0f;
    float range_min = 0.0f;
    float range_max = 0.0f;
    int32_t joint_count = 0;
    int32_t joint2_count = 0;
    int32_t skip_count = 0;
    int32_t dynamics_count = 0;
    int32_t joint3_count = 0;
    int32_t joint_offset = 0;
    int32_t joint2_offset = 0;
    int32_t face_offset = 0;
    int32_t dynamics_offset = 0;
    int32_t joint3_offset = 0;
};

bool parse_xac_entry(const uint8_t *data, size_t size, XacEntryView &e) {
    e = XacEntryView();
    if (!data || size < 0x30)
        return false;
    e.base = data;
    e.end = data + size;
    e.version = f32_at(data + 4);
    e.range_min = f32_at(data + 8);
    e.range_max = f32_at(data + 12);
    if (!std::isfinite(e.version) || e.version < 0.5f || e.version > 10.0f)
        return false;
    if (!std::isfinite(e.range_min) || !std::isfinite(e.range_max) || e.range_max < e.range_min)
        return false;
    if (e.version < 1.4f) {
        e.joint_count = s32_at(data + 0x10);
        e.joint2_count = s32_at(data + 0x14);
        e.dynamics_count = s32_at(data + 0x1C);
        e.joint_offset = s32_at(data + 0x20);
        e.joint2_offset = s32_at(data + 0x24);
        e.dynamics_offset = s32_at(data + 0x2C);
    } else {
        if (size < 0x48)
            return false;
        e.joint_count = s32_at(data + 0x10);
        e.joint2_count = s32_at(data + 0x14);
        e.skip_count = s32_at(data + 0x18);
        e.dynamics_count = s32_at(data + 0x1C);
        e.joint3_count = s32_at(data + 0x24);
        e.joint_offset = s32_at(data + 0x30);
        e.joint2_offset = s32_at(data + 0x34);
        e.face_offset = s32_at(data + 0x38);
        e.dynamics_offset = s32_at(data + 0x3C);
        e.joint3_offset = s32_at(data + 0x44);
    }
    return true;
}

const uint8_t *ptr_at(const XacEntryView &e, int32_t offset) {
    if (offset <= 0 || static_cast<size_t>(offset) >= static_cast<size_t>(e.end - e.base))
        return nullptr;
    return e.base + offset;
}

/* Evaluates one frame of an XHR hierarchy with an optional body or face XAC entry, writing
 * global 4x4 column-major matrices into global_mats (xhr.nodes.size() * 16 doubles). */
bool solve_xhr_frame(const XhrFile &xhr, const XacEntryView *body, const XacEntryView *face, float time,
                     std::vector<double> &global_mats) {
    const size_t n = xhr.nodes.size();
    std::vector<double> local_mats(n * 16);
    std::vector<double> cur_scales(n * 3, 1.0);
    for (size_t i = 0; i < n; i++) {
        cur_scales[i * 3 + 0] = xhr.nodes[i].scale[0];
        cur_scales[i * 3 + 1] = xhr.nodes[i].scale[1];
        cur_scales[i * 3 + 2] = xhr.nodes[i].scale[2];
    }

    auto apply_inv_parent_scale = [&](double m[16], int32_t parent, int32_t flags) {
        if ((flags & 2) && parent >= 0 && static_cast<size_t>(parent) < n) {
            const double psx = cur_scales[static_cast<size_t>(parent) * 3 + 0];
            const double psy = cur_scales[static_cast<size_t>(parent) * 3 + 1];
            const double psz = cur_scales[static_cast<size_t>(parent) * 3 + 2];
            if ((psx != 1.0 || psy != 1.0 || psz != 1.0) && std::fabs(psx) > 1e-12 && std::fabs(psy) > 1e-12 &&
                std::fabs(psz) > 1e-12)
                mat_scale(m, 1.0 / psx, 1.0 / psy, 1.0 / psz);
        }
    };

    const uint8_t *body_end = body ? body->end : nullptr;
    const uint8_t *face_end = face ? face->end : nullptr;
    size_t idx = 0;

    /* Locators + primary joints share the body jointOffset stream. */
    const uint8_t *cursor = body ? ptr_at(*body, body->joint_offset) : nullptr;
    const uint32_t primary_total = xhr.joint_count;
    for (uint32_t i = 0; i < xhr.locator_count && idx < n; i++, idx++) {
        const XhrNode &node = xhr.nodes[idx];
        const uint8_t *c = (body && static_cast<int32_t>(i) < body->joint_count) ? cursor : nullptr;
        double v[9];
        int32_t flags = node.flags;
        if (!xac_eval_node(node, false, time, body_end, c, v, flags))
            return false;
        if (body && static_cast<int32_t>(i) < body->joint_count)
            cursor = c;
        double *m = &local_mats[idx * 16];
        mat_identity(m);
        mat_translate(m, v);
        apply_inv_parent_scale(m, node.parent, flags);
        mat_rot_zyx(m, &v[3]);
        mat_scale(m, v[6], v[7], v[8]);
        cur_scales[idx * 3 + 0] = v[6];
        cur_scales[idx * 3 + 1] = v[7];
        cur_scales[idx * 3 + 2] = v[8];
    }
    const uint32_t primary_joints = primary_total > xhr.locator_count ? primary_total - xhr.locator_count : 0;
    const int32_t body_primary_joints =
        body && body->joint_count > static_cast<int32_t>(xhr.locator_count)
            ? body->joint_count - static_cast<int32_t>(xhr.locator_count)
            : 0;
    for (uint32_t i = 0; i < primary_joints && idx < n; i++, idx++) {
        const XhrNode &node = xhr.nodes[idx];
        if (static_cast<int32_t>(i) >= body_primary_joints)
            cursor = nullptr;
        double v[9];
        int32_t flags = node.flags;
        if (!xac_eval_node(node, false, time, body_end, cursor, v, flags))
            return false;
        if (xhr.layout == XhrLayout::X2 && node.rotation_scale != 1.0f && node.rotation_scale != 0.0f) {
            v[3] *= node.rotation_scale;
            v[4] *= node.rotation_scale;
            v[5] *= node.rotation_scale;
        }
        double *m = &local_mats[idx * 16];
        mat_identity(m);
        mat_translate(m, v);
        apply_inv_parent_scale(m, node.parent, flags);
        const double orient[3] = {node.orient[0], node.orient[1], node.orient[2]};
        mat_rot_zyx(m, orient);
        mat_rot_zyx(m, &v[3]);
        mat_scale(m, v[6], v[7], v[8]);
        cur_scales[idx * 3 + 0] = v[6];
        cur_scales[idx * 3 + 1] = v[7];
        cur_scales[idx * 3 + 2] = v[8];
    }

    auto solve_extra_joints = [&](uint32_t count, int32_t anim_count, int32_t anim_offset) -> bool {
        const uint8_t *c = body ? ptr_at(*body, anim_offset) : nullptr;
        for (uint32_t i = 0; i < count && idx < n; i++, idx++) {
            const XhrNode &node = xhr.nodes[idx];
            if (!body || static_cast<int32_t>(i) >= anim_count)
                c = nullptr;
            double v[9];
            int32_t flags = node.flags;
            if (!xac_eval_node(node, false, time, body_end, c, v, flags))
                return false;
            if (xhr.layout == XhrLayout::X2 && node.rotation_scale != 1.0f && node.rotation_scale != 0.0f) {
                v[3] *= node.rotation_scale;
                v[4] *= node.rotation_scale;
                v[5] *= node.rotation_scale;
            }
            double *m = &local_mats[idx * 16];
            mat_identity(m);
            mat_translate(m, v);
            apply_inv_parent_scale(m, node.parent, flags);
            const double orient[3] = {node.orient[0], node.orient[1], node.orient[2]};
            mat_rot_zyx(m, orient);
            mat_rot_zyx(m, &v[3]);
            mat_scale(m, v[6], v[7], v[8]);
            cur_scales[idx * 3 + 0] = v[6];
            cur_scales[idx * 3 + 1] = v[7];
            cur_scales[idx * 3 + 2] = v[8];
        }
        return true;
    };

    if (!solve_extra_joints(xhr.joint2_count, body ? body->joint2_count : 0, body ? body->joint2_offset : 0))
        return false;
    if (!solve_extra_joints(xhr.joint3_count, body ? body->joint3_count : 0, body ? body->joint3_offset : 0))
        return false;

    /* Skip (face) nodes: driven by face animation when provided, else defaults. */
    {
        const uint8_t *c = face ? ptr_at(*face, face->face_offset) : nullptr;
        for (uint32_t i = 0; i < xhr.skip_count && idx < n; i++, idx++) {
            const XhrNode &node = xhr.nodes[idx];
            if (!face || static_cast<int32_t>(i) >= face->skip_count)
                c = nullptr;
            double v[9];
            int32_t flags = node.flags;
            if (!xac_eval_node(node, false, time, face_end, c, v, flags))
                return false;
            if (node.limit_flags & 0x01)
                v[3] = std::max(v[3], static_cast<double>(node.limit[0]));
            if (node.limit_flags & 0x02)
                v[3] = std::min(v[3], static_cast<double>(node.limit[1]));
            if (node.limit_flags & 0x04)
                v[4] = std::max(v[4], static_cast<double>(node.limit[2]));
            if (node.limit_flags & 0x08)
                v[4] = std::min(v[4], static_cast<double>(node.limit[3]));
            if (node.limit_flags & 0x10)
                v[5] = std::max(v[5], static_cast<double>(node.limit[4]));
            if (node.limit_flags & 0x20)
                v[5] = std::min(v[5], static_cast<double>(node.limit[5]));
            double *m = &local_mats[idx * 16];
            mat_identity(m);
            if (node.translation[0] != 0.0f || node.translation[1] != 0.0f || node.translation[2] != 0.0f)
                mat_translate(m, v);
            apply_inv_parent_scale(m, node.parent, flags);
            const double orient[3] = {node.orient[0], node.orient[1], node.orient[2]};
            mat_rot_zyx(m, orient);
            mat_rot_zyx(m, &v[3]);
            if (node.scale[0] != 1.0f || node.scale[1] != 1.0f || node.scale[2] != 1.0f)
                mat_scale(m, v[6], v[7], v[8]);
            cur_scales[idx * 3 + 0] = v[6];
            cur_scales[idx * 3 + 1] = v[7];
            cur_scales[idx * 3 + 2] = v[8];
        }
    }

    /* Dynamics nodes (evaluated at their animated base curve, without real-time cloth/hair physics). */
    {
        const bool has_weight = body && body->version >= 1.4f;
        const uint8_t *c = body ? ptr_at(*body, body->dynamics_offset) : nullptr;
        for (uint32_t i = 0; i < xhr.dynamics_count && idx < n; i++, idx++) {
            const XhrNode &node = xhr.nodes[idx];
            if (!body || static_cast<int32_t>(i) >= body->dynamics_count)
                c = nullptr;
            double v[9];
            int32_t flags = node.flags;
            if (!xac_eval_node(node, has_weight, time, body_end, c, v, flags))
                return false;
            double *m = &local_mats[idx * 16];
            mat_identity(m);
            mat_translate(m, v);
            if (xhr.layout == XhrLayout::X2)
                apply_inv_parent_scale(m, node.parent, flags);
            const double orient[3] = {node.orient[0], node.orient[1], node.orient[2]};
            mat_rot_zyx(m, orient);
            mat_rot_zyx(m, &v[3]);
            mat_scale(m, v[6], v[7], v[8]);
            cur_scales[idx * 3 + 0] = v[6];
            cur_scales[idx * 3 + 1] = v[7];
            cur_scales[idx * 3 + 2] = v[8];
        }
    }

    /* Static nodes. */
    for (uint32_t i = 0; i < xhr.static_count && idx < n; i++, idx++) {
        const XhrNode &node = xhr.nodes[idx];
        double *m = &local_mats[idx * 16];
        mat_identity(m);
        const double tr[3] = {node.translation[0], node.translation[1], node.translation[2]};
        const double rot[3] = {node.rotation[0], node.rotation[1], node.rotation[2]};
        mat_translate(m, tr);
        mat_rot_zyx(m, rot);
        mat_scale(m, node.scale[0], node.scale[1], node.scale[2]);
    }

    /* Chain local -> global in topological / index order. */
    global_mats.resize(n * 16);
    std::vector<uint8_t> solved(n, 0);
    auto solve_global = [&](auto &self, size_t k, int depth) -> void {
        if (solved[k])
            return;
        const int32_t p = xhr.nodes[k].parent;
        if (p >= 0 && static_cast<size_t>(p) < n && static_cast<size_t>(p) != k && depth < 256) {
            self(self, static_cast<size_t>(p), depth + 1);
            mat_mul(&global_mats[static_cast<size_t>(p) * 16], &local_mats[k * 16], &global_mats[k * 16]);
        } else {
            std::memcpy(&global_mats[k * 16], &local_mats[k * 16], 16 * sizeof(double));
        }
        solved[k] = 1;
    };
    for (size_t i = 0; i < n; i++)
        solve_global(solve_global, i, 0);
    return true;
}

} // namespace

bool parse_xhr(const uint8_t *data, size_t size, XhrLayout layout, XhrFile &out) {
    out = XhrFile();
    if (!data || size < 0x70)
        return false;
    out.layout = layout;
    out.version = f32_at(data + 0x04);
    out.transform_count = u32_at(data + 0x0C);
    const int32_t jc = s32_at(data + 0x10);
    const int32_t j2c = s32_at(data + 0x14);
    const int32_t j3c = s32_at(data + 0x18);
    const int32_t sc = s32_at(data + 0x1C);
    const int32_t dc = s32_at(data + 0x20);
    const int32_t stc = s32_at(data + 0x24);
    const int32_t j2o = s32_at(data + 0x28);
    const int32_t j3o = s32_at(data + 0x2C);
    const int32_t so = s32_at(data + 0x30);
    const int32_t doff = s32_at(data + 0x34);
    const int32_t sto = s32_at(data + 0x38);
    out.flags = s32_at(data + 0x5C);

    const uint32_t locators = (layout == XhrLayout::X3) ? 1u : 2u;
    const size_t joint_stride = (layout == XhrLayout::X3) ? 0x60u : 0x50u;
    const size_t dyn_base_size = (layout == XhrLayout::X3) ? 0xD0u : 0xB0u;

    if (!std::isfinite(out.version) || out.version < 0.5f || out.version > 10.0f)
        return false;
    if (jc < static_cast<int32_t>(locators) || j2c < 0 || j3c < 0 || sc < 0 || dc < 0 || stc < 0)
        return false;
    const uint64_t total = static_cast<uint64_t>(jc) + static_cast<uint64_t>(j2c) + static_cast<uint64_t>(j3c) +
                           static_cast<uint64_t>(sc) + static_cast<uint64_t>(dc) + static_cast<uint64_t>(stc);
    if (total == 0 || total > 4096)
        return false;

    out.locator_count = locators;
    out.joint_count = static_cast<uint32_t>(jc);
    out.joint2_count = static_cast<uint32_t>(j2c);
    out.joint3_count = static_cast<uint32_t>(j3c);
    out.skip_count = static_cast<uint32_t>(sc);
    out.dynamics_count = static_cast<uint32_t>(dc);
    out.static_count = static_cast<uint32_t>(stc);
    out.nodes.reserve(static_cast<size_t>(total));

    /* Locators at +0x70 (0x40 bytes each). */
    const size_t loc_end = 0x70 + static_cast<size_t>(locators) * 0x40;
    if (loc_end > size)
        return false;
    for (uint32_t i = 0; i < locators; i++) {
        const uint8_t *p = data + 0x70 + static_cast<size_t>(i) * 0x40;
        XhrNode node;
        node.kind = XhrNodeKind::Locator;
        node.parent = s32_at(p + 0x00);
        f32_array(p + 0x04, node.translation, 3);
        f32_array(p + 0x10, node.rotation, 3);
        f32_array(p + 0x1C, node.scale, 3);
        node.flags = s32_at(p + 0x34);
        out.nodes.push_back(node);
    }

    auto read_joints = [&](size_t start, uint32_t count, XhrNodeKind kind) -> bool {
        if (count == 0)
            return true;
        if (start > size || static_cast<uint64_t>(count) * joint_stride > size - start)
            return false;
        for (uint32_t i = 0; i < count; i++) {
            const uint8_t *p = data + start + static_cast<size_t>(i) * joint_stride;
            XhrNode node;
            node.kind = kind;
            node.parent = s32_at(p + 0x00);
            f32_array(p + 0x04, node.translation, 3);
            f32_array(p + 0x10, node.orient, 3);
            f32_array(p + 0x1C, node.rotation, 3);
            f32_array(p + 0x28, node.scale, 3);
            node.rotation_scale = f32_at(p + 0x40);
            node.flags = s32_at(p + 0x44);
            out.nodes.push_back(node);
        }
        return true;
    };

    if (!read_joints(loc_end, out.joint_count - locators, XhrNodeKind::Joint))
        return false;
    if (out.joint2_count > 0 && (j2o <= 0 || !read_joints(static_cast<size_t>(j2o), out.joint2_count, XhrNodeKind::Joint2)))
        return false;
    if (out.joint3_count > 0 && (j3o <= 0 || !read_joints(static_cast<size_t>(j3o), out.joint3_count, XhrNodeKind::Joint3)))
        return false;

    /* Skip (face) records: 0x70 bytes each. */
    if (out.skip_count > 0) {
        if (so <= 0 || static_cast<size_t>(so) > size ||
            static_cast<uint64_t>(out.skip_count) * 0x70u > size - static_cast<size_t>(so))
            return false;
        for (uint32_t i = 0; i < out.skip_count; i++) {
            const uint8_t *p = data + static_cast<size_t>(so) + static_cast<size_t>(i) * 0x70u;
            XhrNode node;
            node.kind = XhrNodeKind::Skip;
            node.parent = s32_at(p + 0x00);
            node.limit_flags = u32_at(p + 0x04);
            node.flags = s32_at(p + 0x08);
            f32_array(p + 0x0C, node.translation, 3);
            f32_array(p + 0x18, node.orient, 3);
            f32_array(p + 0x24, node.rotation, 3);
            f32_array(p + 0x30, node.scale, 3);
            f32_array(p + 0x4C, node.limit, 6);
            out.nodes.push_back(node);
        }
    }

    /* Dynamics records: variable stride dyn_base_size + (spheres + matrices + capsules) * 16. */
    if (out.dynamics_count > 0) {
        if (doff <= 0 || static_cast<size_t>(doff) > size)
            return false;
        size_t at = static_cast<size_t>(doff);
        for (uint32_t i = 0; i < out.dynamics_count; i++) {
            if (at + dyn_base_size > size)
                return false;
            const uint8_t *p = data + at;
            XhrNode node;
            node.kind = XhrNodeKind::Dynamics;
            node.parent = s32_at(p + 0x00);
            const uint32_t spheres = u32_at(p + 0x1C);
            const uint32_t matrices = u32_at(p + 0x20);
            const uint32_t capsules = u32_at(p + 0x24);
            node.flags = s32_at(p + 0x28);
            f32_array(p + 0x30, node.translation, 3);
            f32_array(p + 0x40, node.orient, 3);
            f32_array(p + 0x50, node.rotation, 3);
            f32_array(p + 0x60, node.scale, 3);
            out.nodes.push_back(node);
            const uint64_t entries = static_cast<uint64_t>(spheres) + matrices + capsules;
            const uint64_t step = dyn_base_size + entries * 16u;
            if (entries > 1024 || step > size - at)
                return false;
            at += static_cast<size_t>(step);
        }
    }

    /* Static records: 0x40 bytes each. */
    if (out.static_count > 0) {
        if (sto <= 0 || static_cast<size_t>(sto) > size ||
            static_cast<uint64_t>(out.static_count) * 0x40u > size - static_cast<size_t>(sto))
            return false;
        for (uint32_t i = 0; i < out.static_count; i++) {
            const uint8_t *p = data + static_cast<size_t>(sto) + static_cast<size_t>(i) * 0x40u;
            XhrNode node;
            node.kind = XhrNodeKind::Static;
            node.parent = s32_at(p + 0x00);
            f32_array(p + 0x04, node.translation, 3);
            f32_array(p + 0x10, node.rotation, 3);
            f32_array(p + 0x1C, node.scale, 3);
            out.nodes.push_back(node);
        }
    }
    return true;
}

void apply_xhr_parents(const XhrFile &xhr, uint32_t pxy_joint_count, int32_t first_joint_index,
                       std::vector<GltfJoint> &joints) {
    if (pxy_joint_count == 0 || first_joint_index < 0 ||
        static_cast<size_t>(first_joint_index) + pxy_joint_count > joints.size())
        return;
    /* PXY joint k maps to XHR node k + 2. */
    if (xhr.nodes.size() < 2 + static_cast<size_t>(pxy_joint_count))
        return;
    for (uint32_t k = 0; k < pxy_joint_count; k++) {
        int32_t p = xhr.nodes[k + 2].parent;
        int steps = 0;
        while (p >= 2 && static_cast<uint32_t>(p - 2) >= pxy_joint_count &&
               static_cast<size_t>(p) < xhr.nodes.size() && steps < 64) {
            p = xhr.nodes[static_cast<size_t>(p)].parent;
            steps++;
        }
        if (p >= 2 && static_cast<uint32_t>(p - 2) < pxy_joint_count && static_cast<uint32_t>(p - 2) != k)
            joints[static_cast<size_t>(first_joint_index) + k].parent = first_joint_index + (p - 2);
        else
            joints[static_cast<size_t>(first_joint_index) + k].parent = -1;
    }
}

void append_xap_animations(const XhrFile &xhr, const uint8_t *xap_data, size_t xap_size,
                           const std::string &name_prefix, bool face_anim, uint32_t pxy_joint_count,
                           int32_t first_joint_index, const std::vector<GltfJoint> &joints,
                           std::vector<GltfAnimation> &out_animations) {
    if (!xap_data || xap_size < 16 || pxy_joint_count == 0 || first_joint_index < 0 ||
        static_cast<size_t>(first_joint_index) + pxy_joint_count > joints.size() ||
        xhr.nodes.size() < 2 + static_cast<size_t>(pxy_joint_count))
        return;
    const uint32_t count = u32_at(xap_data + 8);
    if (count == 0 || count > 2048 || 12u + static_cast<uint64_t>(count) * 4u > xap_size)
        return;

    std::vector<int32_t> joint_indices(pxy_joint_count);
    for (uint32_t k = 0; k < pxy_joint_count; k++)
        joint_indices[k] = first_joint_index + static_cast<int32_t>(k);

    for (uint32_t idx = 0; idx < count; idx++) {
        const int32_t offset = s32_at(xap_data + 12 + static_cast<size_t>(idx) * 4);
        if (offset <= 0 || static_cast<size_t>(offset) >= xap_size)
            continue;
        /* Determine upper bound for this entry (next higher offset or end of buffer). */
        size_t entry_end = xap_size;
        for (uint32_t other = 0; other < count; other++) {
            const int32_t o = s32_at(xap_data + 12 + static_cast<size_t>(other) * 4);
            if (o > offset && static_cast<size_t>(o) < entry_end)
                entry_end = static_cast<size_t>(o);
        }
        XacEntryView entry;
        if (!parse_xac_entry(xap_data + offset, entry_end - static_cast<size_t>(offset), entry))
            continue;
        /* Basic compatibility check between the animation entry and this XHR skeleton. */
        if (face_anim) {
            if (xhr.skip_count == 0 || entry.skip_count <= 0 || entry.face_offset <= 0)
                continue;
        } else {
            if (entry.joint_count <= 0 || entry.joint_offset <= 0)
                continue;
            /* Reject packs built for a different skeleton topology (primary joint count mismatch). */
            if (entry.joint_count != static_cast<int32_t>(xhr.joint_count))
                continue;
        }

        const float span = entry.range_max - entry.range_min;
        const uint32_t frame_count = std::min(kMaxClipFrames, static_cast<uint32_t>(std::floor(span)) + 1u);
        std::vector<float> times(frame_count);
        std::vector<float> global_poses(static_cast<size_t>(frame_count) * pxy_joint_count * 16);
        std::vector<double> frame_global;
        bool ok = true;
        for (uint32_t f = 0; f < frame_count; f++) {
            const float sample_frame =
                (f + 1 == frame_count) ? entry.range_max : (entry.range_min + static_cast<float>(f));
            times[f] = (sample_frame - entry.range_min) / 30.0f;
            if (!solve_xhr_frame(xhr, face_anim ? nullptr : &entry, face_anim ? &entry : nullptr, sample_frame,
                                 frame_global)) {
                ok = false;
                break;
            }
            for (uint32_t k = 0; k < pxy_joint_count; k++) {
                const double *src = &frame_global[(static_cast<size_t>(k) + 2) * 16];
                float *dst = &global_poses[(static_cast<size_t>(f) * pxy_joint_count + k) * 16];
                for (int c = 0; c < 16; c++)
                    dst[c] = static_cast<float>(src[c]);
            }
        }
        if (!ok)
            continue;
        char clip_name[128];
        std::snprintf(clip_name, sizeof(clip_name), "%s_%03u", name_prefix.c_str(), idx);
        GltfAnimation anim;
        if (build_gltf_animation(clip_name, joints, joint_indices, times, global_poses, anim))
            out_animations.push_back(std::move(anim));
    }
}

} // namespace zgc
