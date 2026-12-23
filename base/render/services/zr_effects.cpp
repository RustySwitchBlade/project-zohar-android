/* World effects: the projection of effect primitives that a game places in the world, in the
 * arithmetic of the original's vector unit, and their draws (zohar/zr_effects.h). */
#include "zohar/zr_effects.h"

#include "zr_effects_internal.h"

#include "zohar/zlog.h"
#include "zohar/zrt.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

namespace {

/* Every multiply and every add below is rounded on its own (this file is compiled without fused
 * multiply-add), and the sums run left to right as the vector unit's code accumulated them. */

struct V4 {
    float x, y, z, w;
};

uint32_t bits(float value) {
    uint32_t b;
    std::memcpy(&b, &value, 4);
    return b;
}

float from_bits(uint32_t b) {
    float value;
    std::memcpy(&value, &b, 4);
    return value;
}

/* m applied to v on all four lanes: row 0 times x, row 1 times y, row 2 times z, row 3 times w. */
V4 apply(const float *m, V4 v) {
    V4 r;
    r.x = m[0] * v.x + m[4] * v.y + m[8] * v.z + m[12] * v.w;
    r.y = m[1] * v.x + m[5] * v.y + m[9] * v.z + m[13] * v.w;
    r.z = m[2] * v.x + m[6] * v.y + m[10] * v.z + m[14] * v.w;
    r.w = m[3] * v.x + m[7] * v.y + m[11] * v.z + m[15] * v.w;
    return r;
}

/* m applied to the point (v.x, v.y, v.z, 1): row 3 is added as it is. */
V4 apply_point(const float *m, V4 v) {
    V4 r;
    r.x = m[0] * v.x + m[4] * v.y + m[8] * v.z + m[12];
    r.y = m[1] * v.x + m[5] * v.y + m[9] * v.z + m[13];
    r.z = m[2] * v.x + m[6] * v.y + m[10] * v.z + m[14];
    r.w = m[3] * v.x + m[7] * v.y + m[11] * v.z + m[15];
    return r;
}

/* The projection of a placement: row i is the clip matrix applied to row i of place. */
void projection(const float *clip, const float *place, float out[16]) {
    for (int row = 0; row < 4; row++) {
        const V4 r = apply(clip, V4{place[row * 4], place[row * 4 + 1], place[row * 4 + 2], place[row * 4 + 3]});
        out[row * 4] = r.x;
        out[row * 4 + 1] = r.y;
        out[row * 4 + 2] = r.z;
        out[row * 4 + 3] = r.w;
    }
}

/* 1 / w, with the largest finite value of the quotient's sign for w = 0. */
float reciprocal(float w) {
    if (w == 0.0f)
        return ((bits(1.0f) ^ bits(w)) & 0x80000000u) ? -FLT_MAX : FLT_MAX;
    return 1.0f / w;
}

/* The value times 2 to the power of fraction_bits, truncated toward zero to 32 bits, saturated at
 * the ends of the range and at the end of its sign when it is not a number. */
int32_t to_fixed(float value, int fraction_bits) {
    const float scaled = value * static_cast<float>(1 << fraction_bits);
    if (scaled >= 2147483648.0f)
        return INT32_MAX;
    if (scaled <= -2147483648.0f)
        return INT32_MIN;
    if (scaled != scaled)
        return (bits(value) & 0x80000000u) ? INT32_MIN : INT32_MAX;
    return static_cast<int32_t>(scaled);
}

/* Whether x, y or z of p exceeds the magnitude of limit. A lane that is not a number does not. */
bool beyond(V4 p, float limit) {
    const float magnitude = from_bits(bits(limit) & 0x7FFFFFFFu);
    const float negative = -magnitude;
    const float lanes[3] = {p.x, p.y, p.z};
    bool out = false;
    for (float lane : lanes)
        out = out || lane > magnitude || lane < negative;
    return out;
}

/* The screen position of a point divided by its w: offset plus the point times the scale, as
 * sixteenths of a pixel for x and y and whole units for z. */
void screen(const ZrViewParams &view, float x, float y, float z, int32_t out[3]) {
    out[0] = to_fixed(view.screen_offset[0] + x * view.screen_scale[0], 4);
    out[1] = to_fixed(view.screen_offset[1] + y * view.screen_scale[1], 4);
    out[2] = to_fixed(view.screen_offset[2] + z * view.screen_scale[2], 0);
}

/* A vertex from its screen position: signed x and y in sixteenths less the drawing origin (kept
 * full-width rather than masked to 16 bits, because widescreen cameras scale screen_scale.x past
 * 2048 so valid in-view coordinates can lie outside [0, 4096)), the depth clamped or cut to 24
 * bits. */
Zr2dVertex vertex(const ZrViewParams &view, const int32_t s[3], bool clamp_depth, const ZrEffectVertex &in, float q) {
    const int32_t origin_x = static_cast<int32_t>(view.draw_origin[0] * 16.0f);
    const int32_t origin_y = static_cast<int32_t>(view.draw_origin[1] * 16.0f);
    Zr2dVertex v = {};
    v.x = static_cast<int32_t>(static_cast<uint32_t>(s[0]) - static_cast<uint32_t>(origin_x));
    v.y = static_cast<int32_t>(static_cast<uint32_t>(s[1]) - static_cast<uint32_t>(origin_y));
    if (clamp_depth)
        v.z = s[2] < 0 ? 0u : (s[2] > 0xFFFFFF ? 0xFFFFFFu : static_cast<uint32_t>(s[2]));
    else
        v.z = static_cast<uint32_t>(s[2]) & 0xFFFFFFu;
    v.rgba = in.rgba;
    v.s = in.s;
    v.t = in.t;
    v.q = q;
    v.fog = 255;
    return v;
}

V4 position(const ZrEffectVertex &v) {
    return V4{v.position[0], v.position[1], v.position[2], v.position[3]};
}

/* A position of the frame before from a point through that frame's clip matrix, divided by r: in
 * pixels from the picture's top left, without the cut to sixteenths. Not for the picture. */
ZrGpuMotion previous_point(const ZrViewParams &view, V4 p, float r, float q) {
    ZrGpuMotion m;
    m.x = view.screen_offset[0] + p.x * r * view.screen_scale[0] - view.draw_origin[0];
    m.y = view.screen_offset[1] + p.y * r * view.screen_scale[1] - view.draw_origin[1];
    m.q = q;
    return m;
}

/* ---- The cameras of the scene views, for the positions of the frame before ---- */

struct CameraHistory {
    std::mutex mutex;
    ZrContext *context = nullptr;
    uint64_t frame = 0; /* frames submitted when the views of current were noted */
    std::vector<ZrViewParams> previous, current;
};
CameraHistory history;

/* Starts the history's lists for the frame being built, under the lock. */
void history_frame(CameraHistory &h, ZrContext *context) {
    const uint64_t frame = zr_context_submitted(context);
    if (h.context == context && h.frame == frame)
        return;
    if (h.context == context && h.frame + 1 == frame)
        h.previous.swap(h.current);
    else
        h.previous.clear();
    h.current.clear();
    h.context = context;
    h.frame = frame;
}

void note(ZrFrame *f, const ZrViewParams *view) {
    if (view->camera.id == 0)
        return;
    std::lock_guard<std::mutex> lock(history.mutex);
    history_frame(history, zr_frame_context(f));
    for (const ZrViewParams &v : history.current)
        if (v.camera.id == view->camera.id)
            return;
    history.current.push_back(*view);
}

/* The draw of projected vertices with their positions of the frame before, after their state.
 * Nothing to draw leaves the frame's state as it was. */
void draw(ZrFrame *f, const ZrState *state, ZrEffectShape shape, const Zr2dVertex *v, const ZrGpuMotion *m, int count) {
    if (count <= 0)
        return;
    if (state)
        zr_2d_set_state(f, state);
    zr_frame_effect_draw(f, shape, v, m, count);
}

/* When a camera-facing world effect quad covers the 4:3 screen (a full-screen flash or veil placed
 * in front of the camera) without already spanning a wider picture, scale its projected corners
 * uniformly about screen center so it covers the wide picture too. */
void wide_cover_quad(const ZrFrame *f, const ZrState *state, int extend, Zr2dVertex v[4]) {
    const int anchor = state ? state->anchor : ZR_ANCHOR_CENTRE;
    if (anchor != ZR_ANCHOR_CENTRE && anchor != ZR_ANCHOR_PICTURE)
        return;
    const int64_t margin = 24 * 16;
    const int64_t left = anchor == ZR_ANCHOR_PICTURE ? static_cast<int64_t>(extend) * 16 : 0;
    const int64_t right = left + static_cast<int64_t>(ZR_GAME_WIDTH) * 16;
    const int64_t wide_left = left - static_cast<int64_t>(extend) * 16;
    const int64_t wide_right = right + static_cast<int64_t>(extend) * 16;
    int64_t x0 = v[0].x, x1 = x0, y0 = v[0].y, y1 = y0;
    for (int i = 0; i < 4; i++) {
        if (!(v[i].q > 0.0f))
            return;
        if (v[i].x < x0)
            x0 = v[i].x;
        if (v[i].x > x1)
            x1 = v[i].x;
        if (v[i].y < y0)
            y0 = v[i].y;
        if (v[i].y > y1)
            y1 = v[i].y;
    }
    if (!(x0 <= left + margin && x1 >= right - margin && y0 <= margin &&
          y1 >= static_cast<int64_t>(ZR_GAME_HEIGHT) * 16 - margin))
        return;
    /* A quad that already spans the wide picture needs no scaling. */
    if (x0 <= wide_left + 16 && x1 >= wide_right - 16)
        return;
    const int64_t middle_x = left + static_cast<int64_t>(ZR_GAME_WIDTH / 2) * 16;
    const int64_t middle_y = static_cast<int64_t>(ZR_GAME_HEIGHT / 2) * 16;
    const double k = static_cast<double>(zr_frame_picture_width(f)) / static_cast<double>(ZR_GAME_WIDTH);
    for (int i = 0; i < 4; i++) {
        const int64_t sx = middle_x + static_cast<int64_t>(std::llround((v[i].x - middle_x) * k));
        const int64_t sy = middle_y + static_cast<int64_t>(std::llround((v[i].y - middle_y) * k));
        v[i].x = static_cast<int32_t>(std::clamp<int64_t>(sx, INT32_MIN, INT32_MAX));
        v[i].y = static_cast<int32_t>(std::clamp<int64_t>(sy, INT32_MIN, INT32_MAX));
    }
}

} // namespace

void zr_effects_note_view(ZrFrame *f, const ZrViewParams *view) {
    if (zr_frame_wants_motion(f))
        note(f, view);
}

int zr_effect_previous_view(ZrFrame *f, const ZrViewParams *view, ZrViewParams *previous_out) {
    if (view->camera.id == 0)
        return 0;
    std::lock_guard<std::mutex> lock(history.mutex);
    history_frame(history, zr_frame_context(f));
    for (const ZrViewParams &v : history.previous) {
        if (v.camera.id == view->camera.id) {
            if (v.camera.cut != view->camera.cut)
                return 0;
            *previous_out = v;
            return 1;
        }
    }
    return 0;
}

int zr_effect_project_quad(const ZrViewParams *view, const float place[16], const ZrEffectVertex corners[4],
                           uint32_t flags, Zr2dVertex out[4]) {
    float m[16];
    projection(view->clip_matrix, place, m);
    V4 p[4];
    bool outside = false;
    for (int i = 0; i < 4; i++) {
        p[i] = apply_point(m, position(corners[i]));
        outside = beyond(p[i], p[i].w) || outside;
    }
    const bool facing = (flags & ZR_EFFECT_FACING) != 0;
    const float first = reciprocal(p[0].w);
    for (int i = 0; i < 4; i++) {
        const float q = facing ? first : reciprocal(p[i].w);
        int32_t s[3];
        screen(*view, p[i].x * q, p[i].y * q, p[i].z * q, s);
        out[i] = vertex(*view, s, true, corners[i], facing ? 1.0f : q);
    }
    return outside ? 0 : 1;
}

int zr_effect_project_strip(const ZrViewParams *view, const ZrEffectVertex *points, int count, Zr2dVertex *out,
                            uint8_t *outside) {
    int out_count = 0;
    for (int i = 0; i < count; i++) {
        const V4 p = apply(view->clip_matrix, position(points[i]));
        const float r = reciprocal(p.w);
        const float x = p.x * r, y = p.y * r, z = p.z * r;
        const bool out_of_view = x > 1.0f || x < -1.0f || y > 1.0f || y < -1.0f || z > 1.0f || z < -1.0f;
        int32_t s[3];
        screen(*view, x, y, z, s);
        out[i] = vertex(*view, s, false, points[i], 1.0f);
        if (outside)
            outside[i] = out_of_view ? 1 : 0;
        out_count += out_of_view ? 1 : 0;
    }
    return out_count;
}

void zr_effect_previous_quad(const ZrViewParams *previous, const float place[16], const ZrEffectVertex corners[4],
                             uint32_t flags, ZrGpuMotion out[4]) {
    if (!previous) {
        for (int i = 0; i < 4; i++)
            out[i] = ZrGpuMotion{0.0f, 0.0f, 0.0f};
        return;
    }
    float m[16];
    projection(previous->clip_matrix, place, m);
    V4 p[4];
    for (int i = 0; i < 4; i++)
        p[i] = apply_point(m, position(corners[i]));
    const bool facing = (flags & ZR_EFFECT_FACING) != 0;
    for (int i = 0; i < 4; i++) {
        const float w = facing ? p[0].w : p[i].w;
        if (!(w > 0.0f)) {
            out[i] = ZrGpuMotion{0.0f, 0.0f, 0.0f};
            continue;
        }
        const float r = 1.0f / w;
        out[i] = previous_point(*previous, p[i], r, facing ? 1.0f : r);
    }
}

void zr_effect_previous_strip(const ZrViewParams *previous, const ZrEffectVertex *points, int count, ZrGpuMotion *out) {
    for (int i = 0; i < count; i++) {
        if (!previous) {
            out[i] = ZrGpuMotion{0.0f, 0.0f, 0.0f};
            continue;
        }
        const V4 p = apply(previous->clip_matrix, position(points[i]));
        out[i] = p.w > 0.0f ? previous_point(*previous, p, 1.0f / p.w, 1.0f) : ZrGpuMotion{0.0f, 0.0f, 0.0f};
    }
}

int zr_effect_quad(ZrFrame *f, const ZrViewParams *view, const float place[16], const ZrEffectVertex corners[4],
                   uint32_t flags, const ZrState *state) {
    /* The results are the game's own only in its float mode: round toward zero, denormals
     * flushed. */
    ZDBG_ASSERT(zrt_float_mode_active());
    const bool want_motion = zr_frame_wants_motion(f);
    if (want_motion)
        note(f, view);
    Zr2dVertex v[4];
    if (!zr_effect_project_quad(view, place, corners, flags, v))
        return 0;
    const int extend = zr_frame_picture_extend(f);
    if (extend > 0 &&
        (flags & (ZR_EFFECT_FACING | ZR_EFFECT_WIDE_COVER)) == (ZR_EFFECT_FACING | ZR_EFFECT_WIDE_COVER)) {
        wide_cover_quad(f, state, extend, v);
    }
    ZrGpuMotion m[4];
    if (want_motion) {
        ZrViewParams before;
        const bool found = zr_effect_previous_view(f, view, &before) != 0;
        zr_effect_previous_quad(found ? &before : nullptr, place, corners, flags, m);
    }
    draw(f, state, ZrEffectShape::Strip, v, want_motion ? m : nullptr, 4);
    return 1;
}

int zr_effect_strip(ZrFrame *f, const ZrViewParams *view, const ZrEffectVertex *points, int count, uint32_t flags,
                    const ZrState *state) {
    ZDBG_ASSERT(zrt_float_mode_active());
    const bool want_motion = zr_frame_wants_motion(f);
    if (want_motion)
        note(f, view);
    if (count <= 0)
        return 0;
    constexpr int kStackCount = 64;
    Zr2dVertex stack_v[kStackCount];
    uint8_t stack_outside[kStackCount];
    std::vector<Zr2dVertex> heap_v;
    std::vector<uint8_t> heap_outside;
    Zr2dVertex *v = stack_v;
    uint8_t *outside = stack_outside;
    if (count > kStackCount) {
        heap_v.resize(static_cast<size_t>(count));
        heap_outside.resize(static_cast<size_t>(count));
        v = heap_v.data();
        outside = heap_outside.data();
    }
    const int out_count = zr_effect_project_strip(view, points, count, v, outside);
    if (out_count > 0 && (flags & ZR_EFFECT_DROP_ANY))
        return out_count;
    ZrGpuMotion stack_m[kStackCount];
    std::vector<ZrGpuMotion> heap_m;
    ZrGpuMotion *m = nullptr;
    if (want_motion) {
        ZrViewParams before;
        const bool found = zr_effect_previous_view(f, view, &before) != 0;
        if (count <= kStackCount) {
            m = stack_m;
        } else {
            heap_m.resize(static_cast<size_t>(count));
            m = heap_m.data();
        }
        zr_effect_previous_strip(found ? &before : nullptr, points, count, m);
    }

    const bool lines = (flags & ZR_EFFECT_LINES) != 0;
    if (!lines && out_count == 0) {
        draw(f, state, ZrEffectShape::Strip, v, m, count);
        return 0;
    }
    /* What remains: the segments, or the triangles of three consecutive points, whose points are
     * all inside. */
    const int size = lines ? 2 : 3;
    const int max_kept = count >= size ? (count - size + 1) * size : 0;
    constexpr int kStackKept = 192;
    Zr2dVertex stack_kept[kStackKept];
    ZrGpuMotion stack_kept_m[kStackKept];
    std::vector<Zr2dVertex> heap_kept;
    std::vector<ZrGpuMotion> heap_kept_m;
    Zr2dVertex *kept = stack_kept;
    ZrGpuMotion *kept_motion = want_motion ? stack_kept_m : nullptr;
    if (max_kept > kStackKept) {
        heap_kept.resize(static_cast<size_t>(max_kept));
        kept = heap_kept.data();
        if (want_motion) {
            heap_kept_m.resize(static_cast<size_t>(max_kept));
            kept_motion = heap_kept_m.data();
        }
    }
    int kept_count = 0;
    for (int last = size - 1; last < count; last++) {
        bool inside = true;
        for (int k = last - size + 1; k <= last; k++)
            inside = inside && !outside[k];
        if (!inside)
            continue;
        for (int k = last - size + 1; k <= last; k++) {
            kept[kept_count] = v[k];
            if (kept_motion)
                kept_motion[kept_count] = m[k];
            kept_count++;
        }
    }
    draw(f, state, lines ? ZrEffectShape::Lines : ZrEffectShape::Triangles, kept, kept_motion, kept_count);
    return out_count;
}
