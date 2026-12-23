#include "common.h"
#include "shared.h"
#include "fcv2.h"
#include "main/fcv2.h"

#define FCV2_CURSOR_COUNT_SCALE (1.5259021893143654e-05f)
#define FCV2_PACK_OFFSET_FRAME_TIME (0.033333335071802139f)
#define FCV2_RANGE_COUNT_SCALE (1.5259021893143654e-05f)
#define FCV2_PACK_SCALE_FRAME_TIME (0.033333335071802139f)
#define FCV2_KEY_FRAME_SCALE (0.033333335071802139f)
#define FCV2_KEY_FRAME_TIME (0.033333335071802139f)
#define FCV2_SEGMENT_FRAME_TIME (0.033333335071802139f)

/*
 * Per-key-set source record read by FCV_resetPack: a packed 2-bit key-type
 * table (4 keys per byte) at +0x10, 16 key frames at +0x14 and the key-value
 * stream from +0x34. key_values has one element only to name where the value
 * stream starts; its length is not evidenced here.
 */
typedef struct FCVKeyData {
    unsigned char unmodeled_00[0x10];
    u8 key_types[4];
    u16 key_frames[16];
    f32 key_values[1];
} FCVKeyData;

/*
 * Read state for a FCVKeyData, set by FCV_resetPack and used by
 * FCV_getPackValue, FCV_getPackVal2f, FCV_getPackVal2s and FCV_skipPack:
 * pointers into the key-type, key-frame and key-value streams, plus the
 * index of the next key. The leading word is not modeled.
 */
struct FCVPack {
    unsigned char unmodeled_00[4];
    u8 *key_types;
    u16 *key_frames;
    f32 *key_values;
    s16 key_index;
};

typedef struct FCVKeyFrame {
    f32 frame;
    f32 in_tangent;
    f32 out_tangent;
    f32 value;
} FCVKeyFrame;

typedef struct FCVCurve {
    u32 interpolation_modes;
    FCVKeyFrame *keys;
    u16 key_count;
    u16 unmodeled_0A;
} FCVCurve;

typedef struct FCV2SampleValues {
    f32 value;
    f32 in_tangent;
    f32 out_tangent;
} FCV2SampleValues;

/* Compact spline keys extend their type/frame prefix with value and tangents. */
typedef struct FCV2Sample {
    u16 type;
    u16 frame;
    FCV2SampleValues values;
} FCV2Sample;

/* Float-frame keys use the same variable-length value/tangent payload. */
typedef struct FCVFloatSample {
    u32 type;
    f32 frame;
    FCV2SampleValues values;
} FCVFloatSample;

static f32 FCV_getPackVal2f(FCVPack *pack, s32 keyCount, f32 frame);

static f32 FCV2_getVal(void *output, void *data, s32 key, f32 frame);

static f32 FCV_getPackVal2s(FCVPack *pack, u32 keyCount, f32 frame);
/*
 * types is a packed array of 2-bit interpolation-type codes, four keys per
 * byte. Key 0 of each byte is in the two high bits.
 */
static u32 FCV_getFKeyType(u32 keyIndex, u8 *types);
static f32 FCV2_getPackVal(FCV2Pack *pack, void *key_data, s32 key_count, f32 frame);

static f32 fcv2Step = 0.033333335f;

/* The record FCV2_getPackAttribute returns where the stream holds no channel record. Its
 * channel flags are the end marker, so the channel list ends there. */
static FcvPackAttribute defaultAttr = {.size = 0, .type = 0, .channel_flags = 0xFFFF};

/*
 * Evaluates a key-frame curve at frame. The low nibble of interpolation_modes
 * selects the segment interpolation (0 step, 1 linear, 2 cubic Hermite); the
 * nibbles at bits 4-7 and 8-11 select the behaviour after the last key and
 * before the first (0 hold, 1 repeat).
 */
f32 x1_FCV_getValue(FCVCurve *curve, f32 frame) {
    FCVKeyFrame *key;
    f32 first_frame = curve->keys[0].frame;
    f32 last_frame;
    f32 period;
    f32 previous_frame;
    f32 previous_value;
    f32 previous_out_tangent;
    f32 next_frame;
    f32 next_value;
    f32 next_in_tangent;

    /* Before the first key: hold its value, or repeat the curve. */
    if (frame < first_frame) {
        switch ((curve->interpolation_modes >> 8) & 0xF) {
        case 0: return curve->keys[0].value;
        case 1: {
            FCVKeyFrame *last_key = &curve->keys[curve->key_count];
            period = last_key[-1].frame - first_frame;
            while (frame < first_frame) {
                frame += period;
            }
            break;
        }
        }
    }

    key = &curve->keys[curve->key_count - 1];
    last_frame = key->frame;
    if (last_frame <= frame) {
        switch ((curve->interpolation_modes >> 4) & 0xF) {
        case 0: return key->value;
        case 1:
            period = last_frame - curve->keys[0].frame;
            while (last_frame < frame) {
                frame -= period;
            }
            key = &curve->keys[1];
            break;
        default: return 0.0f;
        }
    } else {
        key = &curve->keys[1];
    }

    /* Find the segment that contains frame. */
    while (key->frame <= frame) {
        if (frame == key->frame) {
            return key->value;
        }
        key++;
    }

    next_frame = key->frame;
    next_value = key->value;
    next_in_tangent = key->in_tangent;
    key--;
    previous_frame = key->frame;
    previous_value = key->value;
    previous_out_tangent = key->out_tangent;

    switch (curve->interpolation_modes & 0xF) {
    case 1: {
        f32 value_difference = next_value - previous_value;
        f32 frame_offset = frame - previous_frame;
        f32 frame_span = next_frame - previous_frame;

        return previous_value + zgs_console_div(value_difference * frame_offset, frame_span);
    }
    case 0: return previous_value;
    case 2: {
        f32 frame_offset = frame - previous_frame;
        f32 inverse_span = zgs_console_div(1.0f, next_frame - previous_frame);
        f32 offset_squared = frame_offset * frame_offset;
        f32 offset_cubed = offset_squared * frame_offset;
        f32 three_times_offset_squared = offset_squared * 3.0f;
        f32 inverse_span_squared = inverse_span * inverse_span;
        f32 offset_squared_over_span = offset_squared * inverse_span;
        f32 offset_cubed_over_span_squared = offset_cubed * inverse_span_squared;
        f32 three_offset_squared_over_span_squared = three_times_offset_squared * inverse_span_squared;
        f32 twice_offset_cubed_over_span_cubed =
            (offset_cubed_over_span_squared + offset_cubed_over_span_squared) * inverse_span;
        f32 next_tangent_weight = offset_cubed_over_span_squared - offset_squared_over_span;
        f32 previous_tangent_weight = (next_tangent_weight - offset_squared_over_span) + frame_offset;
        f32 previous_value_weight =
            (twice_offset_cubed_over_span_cubed - three_offset_squared_over_span_squared) + 1.0f;
        f32 next_value_weight = three_offset_squared_over_span_squared - twice_offset_cubed_over_span_cubed;

        return previous_value * previous_value_weight + next_value * next_value_weight +
               previous_out_tangent * previous_tangent_weight + next_in_tangent * next_tangent_weight;
    }
    default: return 0.0f;
    }
}

void x1_FCV_resetPack(FCVPack *pack, FCVKeyData *source) {
    pack->key_types = source->key_types;
    pack->key_frames = source->key_frames;
    pack->key_values = source->key_values;
    pack->key_index = 0;
}

void x1_FCV_skipPack(FCVPack *pack, s32 keyCount) {
    FCV_getPackVal2f(pack, keyCount, 0.0f);
}

/*
 * Returns the value of the next key in a pack and advances the key index.
 * Key type 1 reads a stored value, type 3 decodes a run of keys, and the
 * other types give 0.
 */
f32 x1_FCV_getPackValue(FCVPack *pack, f32 frame) {
    u32 keyType = FCV_getFKeyType((u32)pack->key_index, pack->key_types);
    f32 value;

    switch (keyType) {
    case 1: value = *pack->key_values++; break;
    case 0: value = 0.0f; break;
    case 3: {
        u16 keyCount = *pack->key_frames++;

        value = FCV_getPackVal2s(pack, keyCount, frame);
        break;
    }
    default: value = 0.0f; break;
    }

    pack->key_index = (u16)pack->key_index + 1;
    return value;
}

/*
 * Evaluates a run of key_count float-keyed values at frame, then moves
 * pack->key_values past the run.
 */
static f32 FCV_getPackVal2f(FCVPack *pack, s32 key_count, f32 frame) {
    FCVFloatSample *previous = (FCVFloatSample *)pack->key_values;
    FCVFloatSample *next;
    FCVFloatSample *last;
    FCVFloatSample *end;
    FCV2SampleValues *values;
    u32 previous_type = previous->type;
    u32 index;
    f32 boundary_frame;
    f32 previous_frame;
    f32 next_frame;
    f32 previous_value;
    f32 next_value;
    f32 previous_out_tangent;
    f32 next_in_tangent;

    switch (previous_type) {
    case 0:
    case 2:
    case 3: next = (FCVFloatSample *)((f32 *)previous + 3); break;
    case 4: next = (FCVFloatSample *)((f32 *)previous + 4); break;
    case 1: next = previous; break;
    default: next = previous; break;
    }

    last = previous;
    end = next;
    for (index = 1; index < key_count; index++) {
        last = end;
        switch (last->type) {
        case 0:
        case 2:
        case 3: end = (FCVFloatSample *)((f32 *)end + 3); break;
        case 4: end = (FCVFloatSample *)((f32 *)end + 4); break;
        case 1: end = (FCVFloatSample *)((f32 *)last + 5); break;
        default: break;
        }
    }

    boundary_frame = previous->frame;
    pack->key_values = (f32 *)end;
    if (frame < boundary_frame) {
        return previous->values.value;
    }
    boundary_frame = last->frame;
    if (boundary_frame <= frame) {
        return last->values.value;
    }

    next_frame = next->frame;
    for (index = 1; index < key_count; index++) {
        if (frame <= next_frame) {
            if (frame == next_frame) {
                return next->values.value;
            }
            break;
        }

        previous = next;
        previous_type = previous->type;
        switch (previous_type) {
        case 0:
        case 2:
            next = (FCVFloatSample *)((f32 *)next + 3);
            next_frame = next->frame;
            break;
        case 1:
            next = (FCVFloatSample *)((f32 *)previous + 5);
            next_frame = next->frame;
            break;
        case 4:
            next = (FCVFloatSample *)((f32 *)previous + 4);
            next_frame = next->frame;
            break;
        default: break;
        }
    }

    previous_frame = previous->frame;
    values = &next->values;
    switch (next->type) {
    case 0:
    case 2:
        next_in_tangent = 0.0f;
        next_value = values->value;
        break;
    case 1:
    case 4:
        next_value = values->value;
        next_in_tangent = values->in_tangent;
        break;
    default:
        next_in_tangent = 0.0f;
        next_value = 0.0f;
        break;
    }

    values = &previous->values;
    switch (previous_type) {
    case 0:
    case 2:
        previous_out_tangent = 0.0f;
        previous_value = values->value;
        break;
    case 4:
        previous_value = values->value;
        previous_out_tangent = values->in_tangent;
        break;
    case 1:
        previous_value = values->value;
        previous_out_tangent = values->out_tangent;
        break;
    default:
        previous_out_tangent = 0.0f;
        previous_value = 0.0f;
        break;
    }

    switch (previous_type) {
    case 0:
        return previous_value +
               zgs_console_div((next_value - previous_value) * (frame - previous_frame), next_frame - previous_frame);
    case 1:
    case 2:
    case 4: {
        f32 inverse_span = zgs_console_div(1.0f, next_frame - previous_frame);
        f32 frame_offset = frame - previous_frame;
        f32 offset_squared = frame_offset * frame_offset;
        f32 offset_cubed = offset_squared * frame_offset;
        f32 three_times_offset_squared = offset_squared * 3.0f;
        f32 inverse_span_squared = inverse_span * inverse_span;
        f32 offset_squared_over_span = offset_squared * inverse_span;
        f32 offset_cubed_over_span_squared = offset_cubed * inverse_span_squared;
        f32 three_offset_squared_over_span_squared = three_times_offset_squared * inverse_span_squared;
        f32 twice_offset_cubed_over_span_cubed =
            (offset_cubed_over_span_squared + offset_cubed_over_span_squared) * inverse_span;
        f32 next_tangent_weight = offset_cubed_over_span_squared - offset_squared_over_span;
        f32 previous_tangent_weight = (next_tangent_weight - offset_squared_over_span) + frame_offset;
        f32 previous_value_weight =
            (twice_offset_cubed_over_span_cubed - three_offset_squared_over_span_squared) + 1.0f;
        f32 next_value_weight = three_offset_squared_over_span_squared - twice_offset_cubed_over_span_cubed;

        return previous_value * previous_value_weight + next_value * next_value_weight +
               previous_out_tangent * previous_tangent_weight + next_in_tangent * next_tangent_weight;
    }
    default: return 0.0f;
    }
}

/*
 * Evaluates a run of key_count keys with 16-bit frame times (scaled by 1/30)
 * at frame, then moves pack->key_values past the run.
 */
static f32 FCV_getPackVal2s(FCVPack *pack, u32 key_count, f32 frame) {
    FCV2Sample *previous = (FCV2Sample *)pack->key_values;
    FCV2Sample *next = previous + 1;
    FCV2Sample *last;
    FCV2Sample *end;
    FCV2SampleValues *values;
    u16 previous_type = previous->type;
    s32 next_frame_index;
    u32 index;
    f32 previous_frame;
    f32 next_frame;
    f32 previous_value;
    f32 next_value;
    f32 previous_out_tangent;
    f32 next_in_tangent;
    f32 frame_scale;
    f32 boundary_frame;

    switch (previous_type) {
    case 0:
    case 2: next = (FCV2Sample *)((u16 *)previous + 4); break;
    case 1: break;
    default: next = previous; break;
    }

    last = previous;
    end = next;
    for (index = 1; index < key_count; index++) {
        last = end;
        switch (last->type) {
        case 0:
        case 2: end = (FCV2Sample *)((u16 *)end + 4); break;
        case 1: end = last + 1; break;
        default: break;
        }
    }

    frame_scale = 0.033333335f;
    boundary_frame = (f32)previous->frame * frame_scale;
    pack->key_values = (f32 *)end;
    if (frame < boundary_frame) {
        return previous->values.value;
    }
    boundary_frame = (f32)last->frame * frame_scale;
    if (boundary_frame <= frame) {
        return last->values.value;
    }

    for (index = 1; (next_frame_index = next->frame, index < key_count); index++) {
        boundary_frame = (f32)next_frame_index * 0.033333335f;

        if (frame <= boundary_frame) {
            if (frame == boundary_frame) {
                return next->values.value;
            }
            break;
        }

        previous = next;
        previous_type = previous->type;
        switch (previous_type) {
        case 0:
        case 2: next = (FCV2Sample *)((u16 *)next + 4); break;
        case 1: next = previous + 1; break;
        default: break;
        }
    }

    next_frame = (f32)next->frame * 0.033333335f;
    previous_frame = (f32)previous->frame * 0.033333335f;
    values = &next->values;
    switch (next->type) {
    case 0:
    case 2:
        next_in_tangent = 0.0f;
        next_value = values->value;
        break;
    case 1:
        next_value = values->value;
        next_in_tangent = values->in_tangent;
        break;
    default:
        next_value = 0.0f;
        next_in_tangent = 0.0f;
        break;
    }

    values = &previous->values;
    switch (previous_type) {
    case 0:
    case 2:
        previous_out_tangent = 0.0f;
        previous_value = values->value;
        break;
    case 1:
        previous_value = values->value;
        previous_out_tangent = values->out_tangent;
        break;
    default:
        previous_value = 0.0f;
        previous_out_tangent = 0.0f;
        break;
    }

    switch (previous_type) {
    case 0:
        return previous_value +
               zgs_console_div((next_value - previous_value) * (frame - previous_frame), next_frame - previous_frame);
    case 1:
    case 2: {
        f32 inverse_span = zgs_console_div(1.0f, next_frame - previous_frame);
        f32 frame_offset = frame - previous_frame;
        f32 offset_squared = frame_offset * frame_offset;
        f32 offset_cubed = offset_squared * frame_offset;
        f32 three_times_offset_squared = offset_squared * 3.0f;
        f32 inverse_span_squared = inverse_span * inverse_span;
        f32 offset_squared_over_span = offset_squared * inverse_span;
        f32 offset_cubed_over_span_squared = offset_cubed * inverse_span_squared;
        f32 three_offset_squared_over_span_squared = three_times_offset_squared * inverse_span_squared;
        f32 twice_offset_cubed_over_span_cubed =
            (offset_cubed_over_span_squared + offset_cubed_over_span_squared) * inverse_span;
        f32 next_tangent_weight = offset_cubed_over_span_squared - offset_squared_over_span;
        f32 previous_tangent_weight = (next_tangent_weight - offset_squared_over_span) + frame_offset;
        f32 previous_value_weight =
            (twice_offset_cubed_over_span_cubed - three_offset_squared_over_span_squared) + 1.0f;
        f32 next_value_weight = three_offset_squared_over_span_squared - twice_offset_cubed_over_span_cubed;

        return previous_value * previous_value_weight + next_value * next_value_weight +
               previous_out_tangent * previous_tangent_weight + next_in_tangent * next_tangent_weight;
    }
    default: return 0.0f;
    }
}

static u32 FCV_getFKeyType(u32 keyIndex, u8 *types) {
    unsigned char packed = types[keyIndex >> 2];
    return (packed >> ((3 - (keyIndex & 3)) * 2)) & 3;
}

/*
 * Evaluates a compact spline at frame. A key within half of pack->step of
 * frame is returned as is. Otherwise the value interpolates between the keys
 * on each side of frame, by the type of the earlier key. pack->cursor
 * receives the key after the scanned run.
 */
/*
 * The value of a compact spline at frame, as the original read it: on the clock's steps, a key
 * within half a step of the sample gives its own value (FCV2_getPackValOnStep). A frame between
 * two steps (a picture between two logic frames) mixes the values of the two steps around it, as
 * the original would have read them, in a straight line: reading the curve at the frame itself
 * would let that half-step catch a key part of the way through the step and let the joint jump to
 * the key and back within a logic frame (a hand that jerks off its place for two pictures).
 */
static f32 FCV2_getPackValOnStep(FCV2Pack *pack, void *key_data, s32 key_count, f32 frame);
static f32 FCV2_getPackValPair(FCV2Pack *pack, void *key_data, s32 key_count, f32 from, f32 to, f32 part);

/* Set while the pose of a picture between two logic frames is produced (x1_FCV2_setBetween). */
static int fcv2Between;
static int fcv2BetweenSpan;
static f32 fcv2SpanFrom;
static f32 fcv2SpanTo;
static f32 fcv2SpanPart;

void x1_FCV2_setBetween(int between) {
    fcv2Between = between;
    fcv2BetweenSpan = 0;
}

void x1_FCV2_setBetweenSpan(f32 from, f32 to, f32 part) {
    fcv2Between = 1;
    fcv2BetweenSpan = 1;
    fcv2SpanFrom = from;
    fcv2SpanTo = to;
    fcv2SpanPart = part;
}

static f32 FCV2_getPackVal(FCV2Pack *pack, void *key_data, s32 key_count, f32 frame) {
    /* x1_FCV2_setStep stores half the logic-frame step in pack->step. */
    const f32 step = __builtin_fabsf(pack->step) * 2.0f;

    if (fcv2BetweenSpan) {
        if (fcv2SpanPart > 0.001f && fcv2SpanPart < 0.999f) {
            return FCV2_getPackValPair(pack, key_data, key_count, fcv2SpanFrom, fcv2SpanTo, fcv2SpanPart);
        }
        return FCV2_getPackValOnStep(pack, key_data, key_count, frame);
    }
    if (fcv2Between && step > 0.0f) {
        const f32 steps = frame / step;
        const f32 whole = __builtin_floorf(steps + 0.001f);
        const f32 part = steps - whole;

        if (part > 0.001f && part < 0.999f) {
            return FCV2_getPackValPair(pack, key_data, key_count, whole * step, (whole + 1.0f) * step, part);
        }
    }
    return FCV2_getPackValOnStep(pack, key_data, key_count, frame);
}

static f32 fcv2EvalInterval(const FCV2Sample *near_previous, const FCV2Sample *near_next, f32 frame, f32 frame_scale,
                            f32 step_thresh, f32 near_distance, const FCV2Sample *last_previous) {
    const FCV2SampleValues *values;
    u16 previous_type;
    f32 previous_frame;
    f32 next_frame;
    f32 previous_value;
    f32 next_value;
    f32 previous_out_tangent;
    f32 next_in_tangent;

    if (near_previous == 0) {
        return last_previous->values.value;
    }
    if (near_distance < step_thresh * 0.5f) {
        return near_next->values.value;
    }

    previous_frame = frame_scale * (f32)near_previous->frame;
    next_frame = frame_scale * (f32)near_next->frame;
    values = &near_next->values;
    switch (near_next->type) {
    case 2:
    case 0:
        next_in_tangent = 0.0f;
        next_value = values->value;
        break;
    case 1:
    case 4:
        next_value = values->value;
        next_in_tangent = values->in_tangent;
        break;
    default:
        next_in_tangent = 0.0f;
        next_value = 0.0f;
        break;
    }

    previous_type = near_previous->type;
    values = &near_previous->values;
    switch (previous_type) {
    case 0:
    case 2:
    case 3:
        previous_out_tangent = 0.0f;
        previous_value = values->value;
        break;
    case 4:
        previous_value = values->value;
        previous_out_tangent = values->in_tangent;
        break;
    case 1:
        previous_value = values->value;
        previous_out_tangent = values->out_tangent;
        break;
    default:
        previous_out_tangent = 0.0f;
        previous_value = 0.0f;
        break;
    }

    switch (near_previous->type) {
    case 3: return previous_value;
    case 0:
        return previous_value +
               zgs_console_div((next_value - previous_value) * (frame - previous_frame), next_frame - previous_frame);
    case 1:
    case 2:
    case 4: {
        f32 inverse_span = zgs_console_div(1.0f, next_frame - previous_frame);
        f32 frame_offset = frame - previous_frame;
        f32 offset_squared = frame_offset * frame_offset;
        f32 offset_cubed = offset_squared * frame_offset;
        f32 three_times_offset_squared = offset_squared * 3.0f;
        f32 inverse_span_squared = inverse_span * inverse_span;
        f32 offset_squared_over_span = offset_squared * inverse_span;
        f32 offset_cubed_over_span_squared = offset_cubed * inverse_span_squared;
        f32 three_offset_squared_over_span_squared = three_times_offset_squared * inverse_span_squared;
        f32 twice_offset_cubed_over_span_cubed =
            (offset_cubed_over_span_squared + offset_cubed_over_span_squared) * inverse_span;
        f32 next_tangent_weight = offset_cubed_over_span_squared - offset_squared_over_span;
        f32 previous_tangent_weight = (next_tangent_weight - offset_squared_over_span) + frame_offset;
        f32 previous_value_weight =
            (twice_offset_cubed_over_span_cubed - three_offset_squared_over_span_squared) + 1.0f;
        f32 next_value_weight = three_offset_squared_over_span_squared - twice_offset_cubed_over_span_cubed;

        return previous_value * previous_value_weight + next_value * next_value_weight +
               previous_out_tangent * previous_tangent_weight + next_in_tangent * next_tangent_weight;
    }
    default: return 0.0f;
    }
}

/*
 * Single-pass fused evaluation for high-FPS sub-frame interpolation between `from` and `to`:
 * walks the variable-stride key array once to locate both intervals, test whether `from` lands
 * on a step key (type == 3), and advance pack->x1_cursor, producing bit-for-bit identical
 * results to calling FCV2_getPackValOnStep(from), fcv2IsStepKey(from), and FCV2_getPackValOnStep(to).
 */
static f32 FCV2_getPackValPair(FCV2Pack *pack, void *key_data, s32 key_count, f32 from, f32 to, f32 part) {
    FCV2Sample *keys = key_data;
    FCV2Sample *previous = keys;
    FCV2Sample *next = previous;
    FCV2Sample *near_prev_a = 0;
    FCV2Sample *near_next_a = 0;
    FCV2Sample *near_prev_b = 0;
    FCV2Sample *near_next_b = 0;
    f32 frame_scale = pack->frame_scale;
    f32 step_thresh = pack->step;
    f32 fa = from + pack->frame_offset;
    f32 fb = to + pack->frame_offset;
    f32 first_frame = (f32)keys->frame * frame_scale;
    f32 near_dist_a = first_frame;
    f32 near_dist_b = first_frame;
    int a_before_first = (fa <= first_frame);
    int b_before_first = (fb <= first_frame);
    int a_bad_type = 0;
    s32 index;
    f32 before;
    f32 after;
    int is_step = 0;

    switch (previous->type) {
    case 0:
    case 2:
    case 3: next = (FCV2Sample *)((u16 *)keys + 4); break;
    case 4: next = (FCV2Sample *)((u16 *)keys + 6); break;
    case 1: next = keys + 1; break;
    default: a_bad_type = 1; break;
    }

    for (index = 1; index < key_count; index++) {
        if ((!a_before_first && near_prev_a == 0) || (!b_before_first && near_prev_b == 0)) {
            f32 key_frame = (f32)next->frame * frame_scale;

            if (!a_before_first && near_prev_a == 0) {
                f32 dist_a = fa - key_frame;
                if (dist_a < step_thresh) {
                    near_dist_a = __builtin_fabsf(dist_a);
                    near_prev_a = previous;
                    near_next_a = next;
                }
            }
            if (!b_before_first && near_prev_b == 0) {
                f32 dist_b = fb - key_frame;
                if (dist_b < step_thresh) {
                    near_dist_b = __builtin_fabsf(dist_b);
                    near_prev_b = previous;
                    near_next_b = next;
                }
            }
        }
        previous = next;
        switch (previous->type) {
        case 0:
        case 2:
        case 3: next = (FCV2Sample *)((u16 *)next + 4); break;
        case 4: next = (FCV2Sample *)((u16 *)next + 6); break;
        case 1: next = next + 1; break;
        default:
            if (!a_before_first && near_prev_a == 0)
                a_bad_type = 1;
            break;
        }
    }
    pack->x1_cursor = next;

    before = a_before_first
                 ? keys->values.value
                 : fcv2EvalInterval(near_prev_a, near_next_a, fa, frame_scale, step_thresh, near_dist_a, previous);

    if (key_count > 1) {
        if (a_before_first)
            is_step = (keys->type == 3);
        else if (!a_bad_type && near_prev_a != 0)
            is_step = (near_dist_a < step_thresh * 0.5f) ? (near_next_a->type == 3) : (near_prev_a->type == 3);
    }
    if (is_step)
        return before;

    after = b_before_first
                ? keys->values.value
                : fcv2EvalInterval(near_prev_b, near_next_b, fb, frame_scale, step_thresh, near_dist_b, previous);

    return before + (after - before) * part;
}

static f32 FCV2_getPackValOnStep(FCV2Pack *pack, void *key_data, s32 key_count, f32 frame) {
    FCV2Sample *keys = key_data;
    FCV2Sample *previous = keys;
    FCV2Sample *next = previous;
    FCV2Sample *near_previous;
    FCV2Sample *near_next;
    s32 index;
    f32 frame_scale;
    f32 first_frame;
    f32 near_distance;

    switch (previous->type) {
    case 0:
    case 2:
    case 3: next = (FCV2Sample *)((u16 *)keys + 4); break;
    case 4: next = (FCV2Sample *)((u16 *)keys + 6); break;
    case 1: next = keys + 1; break;
    default: break;
    }

    frame_scale = pack->frame_scale;
    frame += pack->frame_offset;
    first_frame = (f32)keys->frame * frame_scale;
    /* near_distance starts at the first key's time; a key within pack->step replaces it. */
    near_distance = first_frame;
    if (frame <= first_frame) {
        for (index = 1; index < key_count; index++) {
            switch (next->type) {
            case 0:
            case 2:
            case 3: next = (FCV2Sample *)((u16 *)next + 4); break;
            case 4: next = (FCV2Sample *)((u16 *)next + 6); break;
            case 1: next = next + 1; break;
            default: break;
            }
        }
        pack->x1_cursor = next;
        return keys->values.value;
    }

    /* Scan the keys for one within pack->step of frame. */
    near_previous = 0;
    near_next = 0;
    for (index = 1; index < key_count; index++) {
        f32 key_frame = (f32)next->frame * frame_scale;
        f32 distance = frame - key_frame;

        if (near_previous == 0 && distance < pack->step) {
            near_distance = __builtin_fabsf(distance);
            near_previous = previous;
            near_next = next;
        }
        previous = next;
        switch (previous->type) {
        case 0:
        case 2:
        case 3: next = (FCV2Sample *)((u16 *)next + 4); break;
        case 4: next = (FCV2Sample *)((u16 *)next + 6); break;
        case 1: next = next + 1; break;
        default: break;
        }
    }
    pack->x1_cursor = next;
    return fcv2EvalInterval(near_previous, near_next, frame, frame_scale, pack->step, near_distance, previous);
}

/*
 * Evaluates a compact spline at frame. When output is not null, it receives
 * the key that frame lands on (within FCV2_KEY_FRAME_TIME) or null.
 */
static f32 FCV2_getVal(void *output, void *data, s32 key_count, f32 frame) {
    FCV2Sample **key_output = output;
    FCV2Sample *previous = data;
    FCV2Sample *next = previous + 1;
    FCV2SampleValues *values;
    u16 previous_type = previous->type;
    s32 index;
    f32 key_frame;
    f32 previous_frame;
    f32 next_frame;
    f32 previous_value;
    f32 next_value;
    f32 previous_out_tangent;
    f32 next_in_tangent;

    switch (previous_type) {
    case 0:
    case 2:
    case 3: next = (FCV2Sample *)((u16 *)previous + 4); break;
    case 1: break;
    default: next = previous; break;
    }

    if (output != 0) {
        *key_output = 0;
    }
    key_frame = (f32)previous->frame * FCV2_KEY_FRAME_TIME;
    if (frame <= key_frame) {
        if (__builtin_fabsf(frame - key_frame) < FCV2_KEY_FRAME_TIME && output != 0) {
            *key_output = previous;
        }
        return previous->values.value;
    }

    for (index = 1; index < key_count; index++) {
        f32 next_key_frame = (f32)next->frame * 0.033333335f;

        if (frame <= next_key_frame) {
            if (__builtin_fabsf(frame - next_key_frame) < 0.033333335f) {
                if (output != 0) {
                    *key_output = next;
                }
                return next->values.value;
            }
            break;
        }

        previous = next;
        previous_type = previous->type;
        switch (previous_type) {
        case 0:
        case 2:
        case 3: next = (FCV2Sample *)((u16 *)next + 4); break;
        case 1: next = previous + 1; break;
        default: break;
        }
    }

    if (index == key_count) {
        return previous->values.value;
    }

    previous_frame = (f32)previous->frame * FCV2_SEGMENT_FRAME_TIME;
    next_frame = (f32)next->frame * FCV2_SEGMENT_FRAME_TIME;
    values = &next->values;
    switch (next->type) {
    case 0:
    case 2:
        next_in_tangent = 0.0f;
        next_value = values->value;
        break;
    case 1:
        next_value = values->value;
        next_in_tangent = values->in_tangent;
        break;
    default:
        next_in_tangent = 0.0f;
        next_value = 0.0f;
        break;
    }

    values = &previous->values;
    switch (previous_type) {
    case 0:
    case 2:
    case 3:
        previous_out_tangent = 0.0f;
        previous_value = values->value;
        break;
    case 1:
        previous_value = values->value;
        previous_out_tangent = values->out_tangent;
        break;
    default:
        previous_out_tangent = 0.0f;
        previous_value = 0.0f;
        break;
    }

    switch (previous_type) {
    case 3: return previous_value;
    case 0:
        return previous_value +
               zgs_console_div((next_value - previous_value) * (frame - previous_frame), next_frame - previous_frame);
    case 1:
    case 2: {
        f32 inverse_span = zgs_console_div(1.0f, next_frame - previous_frame);
        f32 frame_offset = frame - previous_frame;
        f32 offset_squared = frame_offset * frame_offset;
        f32 offset_cubed = offset_squared * frame_offset;
        f32 three_times_offset_squared = offset_squared * 3.0f;
        f32 inverse_span_squared = inverse_span * inverse_span;
        f32 offset_squared_over_span = offset_squared * inverse_span;
        f32 offset_cubed_over_span_squared = offset_cubed * inverse_span_squared;
        f32 three_offset_squared_over_span_squared = three_times_offset_squared * inverse_span_squared;
        f32 twice_offset_cubed_over_span_cubed =
            (offset_cubed_over_span_squared + offset_cubed_over_span_squared) * inverse_span;
        f32 next_tangent_weight = offset_cubed_over_span_squared - offset_squared_over_span;
        f32 previous_tangent_weight = (next_tangent_weight - offset_squared_over_span) + frame_offset;
        f32 previous_value_weight =
            (twice_offset_cubed_over_span_cubed - three_offset_squared_over_span_squared) + 1.0f;
        f32 next_value_weight = three_offset_squared_over_span_squared - twice_offset_cubed_over_span_cubed;

        return previous_value * previous_value_weight + next_value * next_value_weight +
               previous_out_tangent * previous_tangent_weight + next_in_tangent * next_tangent_weight;
    }
    default: return 0.0f;
    }
}

f32 x1_FCV2_getValue(FCV2Value *curve, f32 frame) {
    if (curve->type == 3) {
        return FCV2_getVal(0, &curve->value, curve->x1_cursor, frame);
    }
    if (curve->type == 1) {
        return curve->value;
    }
    return 0.0f;
}

/*
 * Evaluates a curve like FCV2_getValue and reports in *key whether the frame landed on a
 * key of a spline run: 1 when it did, 0 otherwise. The original stored the key's address
 * in *key. The callers only test it against zero, and an address does not fit an int.
 */
f32 x1_FCV2_getValueAndKey(s32 *key, FCV2Value *curve, f32 frame) {
    *key = 0;
    if (curve->type == 3) {
        FCV2Sample *found = 0;
        f32 value = FCV2_getVal(&found, &curve->value, curve->x1_cursor, frame);

        *key = found != 0;
        return value;
    }
    if (curve->type == 1) {
        return curve->value;
    }
    return 0.0f;
}

/*
 * Scans an attribute stream into the pack: the hash from a type 1 record,
 * the curve attribute from a type 3 record, and the type 2 records whose
 * id matches attribute_id (split by their flag bit).
 */
void x1_FCV2_readAttribute(FCV2Pack *pack, FCV2AttributeStream *attributes) {
    FCV2AttributeStream *stream = attributes;
    FCV2AttributeRecord *attribute;
    u32 *stream_size = &stream->byte_size;
    u32 bytes_used;

    pack->curve_attribute = 0;
    bytes_used = 4;
    pack->attribute_flagged = 0;
    attribute = stream->records;
    pack->attribute_unflagged = 0;

    for (;;) {
        s32 type = attribute->type;

        switch (type) {
        case 1: {
            u32 *payload = attribute->payload_words;

            pack->attribute_hash = payload[0] * 0x1f + payload[1];
            break;
        }
        case 3: pack->curve_attribute = &attribute->payload_words[0]; break;
        case 2: {
            u32 *payload = attribute->payload_words;
            u8 flags = (u8)payload[0];

            if ((flags & 0x7f) == pack->attribute_id) {
                if ((flags & 0x80) != 0) {
                    pack->attribute_flagged = payload;
                } else {
                    pack->attribute_unflagged = payload;
                }
            }
            break;
        }
        }

        if (attribute->type == 0) {
            return;
        }

        bytes_used += attribute->size;
        attribute = (FCV2AttributeRecord *)((u8 *)attribute + attribute->size);
        if (*stream_size <= bytes_used) {
            return;
        }
    }
}

/* Returns 0 when data starts with the "FCV" signature, 1 for null and 2 otherwise. */
int x1_FCV2_checkData(void *data) {
    FCV2CurveData *header;

    if (data == 0) {
        return 1;
    }

    header = data;
    if (header->signature != 0x00564346) {
        return 2;
    }
    return 0;
}

void x1_FCV2_setStep(f32 step) {
    fcv2Step = __builtin_fabsf(step) * 0.5f;
}

/*
 * Initializes a pack for a curve: frame scale and offset, the default step,
 * and the cursor at the first key. Format 2 and later read their attribute
 * stream first and start the keys after it.
 */
void x1_FCV2_resetPack(FCV2Pack *pack, FCV2CurveData *curve) {
    f32 frame_scale;
    f32 frame_offset;
    u16 *frame_cursor;
    void *x1_cursor;

    if (curve == 0) {
        return;
    }

    if (curve->format >= 2) {
        f32 normalized_count;
        frame_cursor = &curve->frame_count;
        normalized_count = (f32)*frame_cursor * FCV2_CURSOR_COUNT_SCALE;
        frame_offset = (f32)curve->frame_offset * FCV2_PACK_OFFSET_FRAME_TIME;
        frame_scale = normalized_count * FCV2_PACK_OFFSET_FRAME_TIME;
    } else {
        f32 normalized_count = (f32)(curve->last_frame - curve->first_frame) * FCV2_RANGE_COUNT_SCALE;
        frame_scale = normalized_count * FCV2_PACK_SCALE_FRAME_TIME;
        frame_offset = 0.0f;
    }

    pack->attribute_hash = 0;
    if (curve->format >= 2) {
        FCV2AttributeStream *attributes = &curve->attributes;
        u32 stream_size;

        x1_FCV2_readAttribute(pack, attributes);
        stream_size = attributes->byte_size;
        x1_cursor = (u8 *)attributes + stream_size;
    } else {
        x1_cursor = &curve->attributes;
    }
    pack->x1_cursor = x1_cursor;
    pack->frame_scale = frame_scale;
    pack->frame_offset = frame_offset;
    pack->step = fcv2Step;
}

/*
 * Returns the type 4 attribute at *cursor and advances the cursor past it.
 * Any other record yields defaultAttr and leaves the cursor in place.
 */
FcvPackAttribute *x1_FCV2_getPackAttribute(void **x1_cursor) {
    FcvPackAttribute *attribute = *x1_cursor;
    FcvPackAttribute *result;

    if (attribute->type == 4) {
        result = attribute;
        *x1_cursor = (u8 *)attribute + 4 + attribute->size;
    } else {
        result = &defaultAttr;
    }
    return result;
}

/*
 * Returns the next key's value from a compact pack and advances the cursor.
 * Type 1 is a constant, type 3 a spline run, and type 0 or others give 0.
 */
f32 x1_FCV2_getPackValue(FCV2Pack *pack, f32 frame) {
    FCV2KeyHeader *key = pack->x1_cursor;
    s32 type = key->type_flags & 0xf;
    f32 value = 0.0f;

    switch (type) {
    case 1:
        value = key->value_or_spline_data;
        pack->x1_cursor = key + 1;
        break;
    case 0: pack->x1_cursor = &key->value_or_spline_data; break;
    case 3: value = FCV2_getPackVal(pack, &key->value_or_spline_data, key->key_count, frame); break;
    default:
        value = 0.0f;
        pack->x1_cursor = &key->value_or_spline_data;
        break;
    }

    return value;
}

/*
 * Returns the first key of a type 3 key stream whose frame is at or after
 * frame, or the last key when none is. Returns 0 for other streams.
 */
u16 *x1_FCV2_getKey(u16 *x1_cursor, f32 frame) {
    s32 last_key;
    s32 index;
    u16 type;

    if ((x1_cursor[1] & 0xf) == 3) {
        last_key = (s32)x1_cursor[0] - 1;
        x1_cursor += 2;
        index = 0;
        if (last_key > 0) {
            f32 frame_scale = FCV2_KEY_FRAME_SCALE;

            do {
                if (frame <= (f32)x1_cursor[1] * frame_scale) {
                    return x1_cursor;
                }

                type = x1_cursor[0];
                switch (type) {
                case 0:
                case 2:
                case 3: x1_cursor += 4; break;
                case 1: x1_cursor += 8; break;
                default: break;
                }

                index++;
            } while (index < last_key);
        }

        return x1_cursor;
    }

    return 0;
}

/* Steps through the keys of a type 3 stream. It computes and returns nothing. */
void x1_FCV2_dump(u16 *data) {
    u16 key_count;
    u16 *x1_cursor;
    s32 index;

    if (data[1] == 3) {
        key_count = data[0];
        x1_cursor = data + 2;
        index = 0;
        if (key_count != 0) {
            do {
                switch (x1_cursor[0]) {
                case 0:
                case 2:
                case 3: x1_cursor += 4; break;
                case 1: x1_cursor += 8; break;
                default: break;
                }
                index++;
            } while (index < key_count);
        }
    }
}
