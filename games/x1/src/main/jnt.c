#include "main/xgl_thread.h"
#include "common.h"
#include "main/xgl_2.h"
#include "shared.h"
#include "main/jnt.h"
#include "jnt.h"
#include "fcv2.h"
#include "main/act_1.h"
#include "main/align.h"
#include "main/matrix_print.h"
#include "quadword.h"
#include "engine/zgs_console_float.h"
#include "engine/zgs_vec.h"
#include "main/game_loop_state.h"
#include "x1_original_defect.h"
#include "zohar/zlog.h"

/*
 * The work area of the joint producer. The original kept it at the start of the console's
 * fast on-chip memory block and reached it through that fixed address. It is an object of
 * this file now, and other files reach it through JNT_getWork.
 */
static JntWork jntWork;

JntWork *x1_JNT_getWork(void) {
    return &jntWork;
}

/* Channel flags word of a packed FCV attribute (FcvPackAttribute.channel_flags). */
#define JNT_CHANNEL_FLAGS_END 0xFFFF    /* end-of-pack marker */
#define JNT_CHANNEL_FLAG_INHERIT 0x8000 /* carries its own translation/rotation/scale packs */

/* Joint element key (the channel flags kept in JntInterruptElement.key). */
#define JNT_KEY_LINK_PIVOT 2       /* pivot follows attribute->pivot_index */
#define JNT_KEY_LINK_TRANSLATION 4 /* translation follows attribute->translation_index */
#define JNT_KEY_LINK_ROTATION 8    /* rotation follows attribute->rotation_index */
#define JNT_KEY_LINK_MASK 0xe

/* JntWork.flags */
#define JNT_WORK_PACK_ENDED 0x04U /* the FCV pack's end marker was read */
#define JNT_WORK_NO_PACK 0x20     /* JNT_setFCurve got no pack: consumers do nothing */

/* JntProducer.consumer_ids: bit marking a filter rather than an interrupt channel. */
#define JNT_CONSUMER_ID_FILTER 0x8000

/* Hair id tag (JntChannelTag.tag): high half selects the kind, low half is the offset. */
#define JNT_TAG_KIND_MASK 0xFFFF0000
#define JNT_TAG_KIND_HAIR_OFFSET 0x008A0000
#define JNT_TAG_VALUE_MASK 0xFFFF

#define jntChainAt(work, index) (&(work)->chain_slots[(index)])

typedef struct JntAccessoryRecord {
    unsigned short size;
    unsigned short type;
} JntAccessoryRecord;

/*
 * JNT_getElement indexes the channel array of a skeleton file and JNT_nextElement advances
 * by one channel. A channel is 0x40 bytes on disc.
 */
typedef struct JntStaticChannel JntElement;

/*
 * The skeleton file header JNT_getRootElement reads: 0x10 bytes, then the byte size of the
 * attribute block, which is also the distance from that word to the first channel.
 */
typedef struct JntElementHeader {
    unsigned char unmodeled_00[0x10];
    int root_element_offset;
} JntElementHeader;

typedef struct JntMoveElement {
    unsigned short type;
    unsigned char unmodeled_02[0x3E];
} JntMoveElement;

typedef struct JntMoveElementHeader {
    unsigned char unmodeled_00[0x08];
    unsigned short element_count;
    unsigned char unmodeled_0A[0x06];
    int element_offset;
} JntMoveElementHeader;

typedef struct JntRotationLimitHeader {
    unsigned short values_offset;
    unsigned short deferred_offset;
} JntRotationLimitHeader;

typedef struct JntRotationLimits {
    float minimum[3];
    unsigned short flags;
    unsigned char unmodeled_0e[2];
    float maximum[3];
} JntRotationLimits;

typedef struct JntModelMatrixResource {
    unsigned char unmodeled_00[0x50];
    int matrices_offset; /* 0x50 */
    unsigned char unmodeled_54[4];
    int combined_matrices_offset; /* 0x58 */
    int model_matrices_offset;    /* 0x5C */
} JntModelMatrixResource;


void x1_xglMatrix2Quaternion(float quaternion[4], const void *matrix);
void x1_xglQuaternion2Matrix(Matrix4 destination, const Vector4 *quaternion);
void x1_xglQuaternionInterpolateLinear(Vector4 *destination, const Vector4 *left, const Vector4 *right, float left_weight,
                                    float right_weight);
void x1_CUR_MATRIX_4s3(Matrix4 matrix);
void x1_CUR_MATRIX_GetT(Vector4 *translation);
void x1_CUR_MATRIX_SetR(Matrix4 matrix);
JntStaticChannel *x1_EXM_CalcExMotion(JntWork *work, JntStaticChannel *channel);
void x1_EXM_PresetHair(JntWork *work);
void x1_xglMatrixMul(Matrix4 destination, Matrix4 left, Matrix4 right);
void x1_xglMatrixUnit4s(Matrix4 destination);

void x1_get_fcvpack(float *destination, const float *fallback_values, JntWork *pack, unsigned int pack_mask, float frame);

void x1_get_fcvpack_fix(float *destination, float default_value, JntWork *pack, unsigned int pack_mask, float frame);

void x1_get_fcvpack_flag(JntWork *pack, int channel_flags, float frame);



/*
 * Hair-smoothing toggle, set by JNT_onSmoothHair and JNT_offSmoothHair.
 * JNT_computeMatrix reads it to decide whether to apply the interpolated hair matrix.
 */
static signed char flagSmoothHair = 0;

/* The channel record of a joint that takes no values from a curve set: no flags, no links. */
static FcvPackAttribute dummyAttr = {0};

/*
 * The consumer table. Entry 0 stays empty. The consumers of this file are registered from
 * the start and the others when JNT_addConsumer first meets them.
 */
static JntProductionConsumer jntConsumerTable[JNT_CONSUMER_TABLE_SIZE] = {
    0,
    x1_JNT_computeMatrix,
    x1_JNT_defaultConsumer,
    x1_JNT_computeHair,
};

int x1_JNT_registerConsumer(JntProductionConsumer consumer) {
    int index;

    if (consumer == 0) {
        return JNT_CONSUMER_NONE;
    }
    for (index = 1; index < JNT_CONSUMER_TABLE_SIZE; index++) {
        if (jntConsumerTable[index] == consumer) {
            return index;
        }
        if (jntConsumerTable[index] == 0) {
            jntConsumerTable[index] = consumer;
            return index;
        }
    }
    printf("JNT: the consumer table is full\n");
    return JNT_CONSUMER_NONE;
}

JntProductionConsumer x1_JNT_consumerAt(int index) {
    if (index <= 0 || index >= JNT_CONSUMER_TABLE_SIZE) {
        return 0;
    }
    return jntConsumerTable[index];
}

JntChannelTag x1_dummyCntFree[2] = {0};

char x1_dummyName[0x10] = {0};

float x1_jointMovementFollowRate = 0.80000001192092896f;

static inline void jntCopyMatrix(JntMatrix *destination, const JntMatrix *source) {
    QuadwordCopyMatrix(destination, source);
}

static inline void jntCopyMatrixRow(float destination[4], const float source[4]) {
    QuadwordCopy(destination, source);
}

static inline JntMatrix *jntMatrixAt(void *base, int index) {
    return (JntMatrix *)base + index;
}

/* Fills three values: each from the pack when its mask bit is set, otherwise from fallback_values. */
void x1_get_fcvpack(float *destination, const float *fallback_values, JntWork *pack, unsigned int pack_mask, float frame) {
    int index;

    for (index = 0; index < 3; index++) {
        if (pack_mask & (1 << index)) {
            destination[index] = x1_FCV2_getPackValue(&pack->pack, frame);
        } else {
            const float *fallback_sample = fallback_values;

            fallback_sample += index;
            destination[index] = *fallback_sample;
        }
    }
}

/* Like get_fcvpack, but components whose mask bit is clear take default_value. */
void x1_get_fcvpack_fix(float *destination, float default_value, JntWork *pack, unsigned int pack_mask, float frame) {
    int index = 0;

    do {
        if (pack_mask & (1 << index)) {
            *destination = x1_FCV2_getPackValue(&pack->pack, frame);
        } else {
            *destination = default_value;
        }
        destination++;
        index++;
    } while (index < 3);
}

/* When channel_flags bit 0 is set, sets or clears pack->flags bit 0 from the next pack value. */
void x1_get_fcvpack_flag(JntWork *pack, int channel_flags, float frame) {
    if (channel_flags & 1) {
        if (x1_FCV2_getPackValue(&pack->pack, frame) != 0.0f) {
            pack->flags |= 1;
        } else {
            pack->flags &= ~1;
        }
    }
}

/*
 * Copies the static channel's translation and rotation into the current
 * element and its static record, then advances to the next channel.
 */
JntStaticChannel *x1_JNT_getStaticVal(JntWork *work, JntStaticChannel *channel) {
    int index;
    int type;
    JntInterruptElement *element;
    JntStaticChannel *next_channel;

    index = work->current_index;
    next_channel = channel + 1;
    type = channel->type;
    element = &work->elements[index];

    /* Types 1-4 also reset the element scale to 1; type 5 copies only translation and rotation. */
    switch (type) {
    case 5: {
        float *translation = &element->translation.x;
        float *rotation = element->rotation;
        const float *translate = &channel->translation.x;
        const float *rotate = channel->rotate.values;

        translation[0] = translate[0];
        translation[1] = translate[1];
        translation[2] = translate[2];
        rotation[0] = rotate[0];
        rotation[1] = rotate[1];
        rotation[2] = rotate[2];
    } break;
    case 1:
    case 2:
    case 3:
    case 4: {
        float *translation = &element->translation.x;
        float *rotation = element->rotation;
        const float *translate = &channel->translation.x;
        const float *rotate = channel->rotate.values;

        translation[0] = translate[0];
        translation[1] = translate[1];
        translation[2] = translate[2];
        rotation[0] = rotate[0];
        rotation[1] = rotate[1];
        rotation[2] = rotate[2];
        element->scale.z = 1.0f;
        element->scale.y = 1.0f;
        element->scale.x = 1.0f;
    } break;
    case 0:
    default: break;
    }

    if (work->value_records != 0 && work->static_value_records != 0) {
        JntTransformRecord *record = &work->static_value_records[index];
        Vector4 *rotation = &record->rotation;
        const float *translate = &channel->translation.x;
        const float *rotate = channel->rotate.values;

        record->translation.x = translate[0];
        record->translation.y = translate[1];
        record->translation.z = translate[2];
        rotation->x = rotate[0];
        rotation->y = rotate[1];
        rotation->z = rotate[2];
        record->translation.w = 1.0f;
        rotation->w = 1.0f;
    }

    work->current_index = index + 1;
    element->key = 0;
    element->attribute_data = &dummyAttr;
    element->interrupt_channel = 0;
    return next_channel;
}

/*
 * Reads a pack attribute, then the values its value_mask selects into values,
 * with a stride of four floats. Unselected entries are set to zero.
 */
FcvPackAttribute *x1_FCV_getAttrAndValue(float *values, FCV2Pack *pack, float frame) {
    FcvPackAttribute *attribute;
    unsigned int value_mask;
    unsigned int third_value;
    int remaining = 6;

    attribute = x1_FCV2_getPackAttribute(&pack->x1_cursor);
    value_mask = attribute->value_mask;
    do {
        if (value_mask & 1) {
            values[0] = x1_FCV2_getPackValue(pack, frame);
        } else {
            values[0] = 0.0f;
        }
        if (value_mask & 2) {
            values[1] = x1_FCV2_getPackValue(pack, frame);
        } else {
            values[1] = 0.0f;
        }
        third_value = value_mask & 4;
        value_mask >>= 3;
        if (third_value) {
            values[2] = x1_FCV2_getPackValue(pack, frame);
        } else {
            values[2] = 0.0f;
        }
        remaining -= 3;
        values += 4;
    } while (remaining >= 0);
    if (value_mask & 1) {
        values[0] = x1_FCV2_getPackValue(pack, frame);
    } else {
        values[0] = 0.0f;
    }
    return attribute;
}

/*
 * Samples the current channel from the joint pack into the current element,
 * applying inheritance and the type's rotation limits, then advances the
 * element index. Returns the next channel.
 */
JntStaticChannel *x1_JNT_getVal(JntWork *work, JntStaticChannel *channel, float frame) {
    JntInterruptElement *element = &work->elements[work->current_index];
    const float *translation = &channel->translation.x;
    const float *rotation = channel->rotate.values;
    void *attribute_data;
    unsigned int channel_flags;
    unsigned int value_mask;
    int inherit_channels;
    JntStaticChannel *next_channel;
    const float unit_scale = 1.0f;
    unsigned int scale_mask;

    element->interrupt_channel = 0;
    if (work->flags & JNT_WORK_PACK_ENDED) {
        value_mask = 0;
        attribute_data = &dummyAttr;
        channel_flags = 0;
    } else {
        FcvPackAttribute *attribute = x1_FCV2_getPackAttribute(&work->pack.x1_cursor);

        attribute_data = attribute;
        if (attribute->channel_flags == JNT_CHANNEL_FLAGS_END) {
            element->key = 0;
            element->attribute_data = 0;
            work->flags |= JNT_WORK_PACK_ENDED;
            return channel;
        }
        channel_flags = attribute->channel_flags;
        value_mask = attribute->value_mask;
    }
    inherit_channels = channel_flags & JNT_CHANNEL_FLAG_INHERIT;
    element->attribute_data = attribute_data;
    element->key = channel_flags;
    next_channel = channel + 1;
    if (inherit_channels) {
        work->channel_start_index = work->current_index;
        x1_get_fcvpack(&element->translation.x, translation, work, value_mask, frame);
        value_mask >>= 3;
        x1_get_fcvpack(element->rotation, rotation, work, value_mask, frame);
        value_mask >>= 3;
        x1_get_fcvpack_fix(&element->scale.x, unit_scale, work, value_mask, frame);
        x1_get_fcvpack_flag(work, value_mask >> 1, frame);
        value_mask = 0;
    }
    switch (channel->type) {
    case 0:
    case 1:
        if (!inherit_channels) {
            x1_get_fcvpack(&element->translation.x, translation, work, value_mask, frame);
            value_mask >>= 3;
            x1_get_fcvpack(element->rotation, rotation, work, value_mask, frame);
            x1_get_fcvpack_fix(&element->scale.x, 1.0f, work, value_mask >> 3, frame);
        }
        break;
    case 3:
        x1_get_fcvpack(&element->translation.x, translation, work, value_mask, frame);
        x1_get_fcvpack(element->rotation, rotation, work, value_mask >> 3, frame);
        break;
    case 2: {
        float (*angles)[3] = &element->rotation;
        float *sampled_translation;
        int limits_offset;

        value_mask >>= 3;
        x1_get_fcvpack(*angles, rotation, work, value_mask, frame);
        x1_get_fcvpack_fix(&element->scale.x, unit_scale, work, value_mask >> 3, frame);
        sampled_translation = &element->translation.x;
        limits_offset = channel->rotation_limits_offset;
        sampled_translation[0] = translation[0];
        sampled_translation[1] = translation[1];
        sampled_translation[2] = translation[2];
        if (limits_offset != 0) {
            JntRotationLimitHeader *header = (JntRotationLimitHeader *)((unsigned char *)channel + limits_offset);
            int index = 0;

            if (header->values_offset != 0) {
                JntRotationLimits *limits = (JntRotationLimits *)((unsigned char *)header + header->values_offset);
                unsigned short flags = limits->flags;
                const float *minimum = limits->minimum;

                do {
                    if ((flags >> index) & 1) {
                        float angle = (*angles)[(unsigned int)index];
                        float limit = minimum[index];

                        if (angle < limit) {
                            (*angles)[(unsigned int)index] = limit;
                        }
                    }
                    index++;
                } while (index < 3);
                {
                    const float *maximum = limits->maximum;

                    flags >>= 3;
                    index = 0;
                    do {
                        if ((flags >> index) & 1) {
                            float angle = (*angles)[(unsigned int)index];
                            float limit = maximum[index];

                            if (angle > limit) {
                                (*angles)[(unsigned int)index] = limit;
                            }
                        }
                        index++;
                    } while (index < 3);
                }
            }
        }
    } break;
    case 4: {
        float *sampled_translation = &element->translation.x;

        sampled_translation[0] = translation[0];
        sampled_translation[1] = translation[1];
        sampled_translation[2] = translation[2];
    } break;
    case 5: {
        x1_get_fcvpack(&element->translation.x, translation, work, value_mask, frame);
        value_mask >>= 3;
        x1_get_fcvpack(element->rotation, rotation, work, value_mask, frame);
        scale_mask = value_mask >> 3;
        x1_get_fcvpack_fix(&element->scale.x, unit_scale, work, scale_mask, frame);
    } break;
    case 6: break;
    }
    /* With both record tables set, blend with the previous frame's record (flag 0x80), then store the sample. */
    {
        const JntTransformRecord *previous = work->value_records;

        if (previous != 0 && work->static_value_records != 0) {
            JntTransformRecord *records = work->static_value_records;

            if (work->flags & 0x80) {
                const Vector4 *previous_translation;
                const Vector4 *previous_rotation;

                previous_translation = &previous[work->current_index].translation;

                if (previous_translation->w != 0.0f) {
                    previous_rotation = previous_translation + 1;
                    element->translation.x = previous_translation->x +
                                             (element->translation.x - previous_translation->x) * work->interpolation;
                    element->translation.y = previous_translation->y +
                                             (element->translation.y - previous_translation->y) * work->interpolation;
                    element->translation.z = previous_translation->z +
                                             (element->translation.z - previous_translation->z) * work->interpolation;
                    element->rotation[0] =
                        previous_rotation->x + (element->rotation[0] - previous_rotation->x) * work->interpolation;
                    element->rotation[1] =
                        previous_rotation->y + (element->rotation[1] - previous_rotation->y) * work->interpolation;
                    element->rotation[2] =
                        previous_rotation->z + (element->rotation[2] - previous_rotation->z) * work->interpolation;
                }
            }
            {
                float *sampled_translation = &element->translation.x;
                float *sampled_rotation = element->rotation;
                JntTransformRecord *record = &records[work->current_index];
                Vector4 *stored_rotation = &record->rotation;

                record->translation.x = sampled_translation[0];
                record->translation.y = sampled_translation[1];
                record->translation.z = sampled_translation[2];
                stored_rotation->x = sampled_rotation[0];
                stored_rotation->y = sampled_rotation[1];
                stored_rotation->z = sampled_rotation[2];
                record->translation.w = 1.0f;
                stored_rotation->w = 1.0f;
            }
        }
    }
    work->current_index++;
    return next_channel;
}

/*
 * Static-chain variant of JNT_getVal: samples the channel into the current
 * element without the previous-frame blend or the record-table store, then
 * advances the element index.
 */
JntStaticChannel *x1_JNT_getVal_staticChain(JntWork *work, JntStaticChannel *channel, float frame) {
    int index;
    JntInterruptElement *element = &work->elements[work->current_index];
    const float *translation = &channel->translation.x;
    const float *rotation = channel->rotate.values;
    void *attribute_data;
    unsigned int channel_flags;
    unsigned int value_mask;
    int inherit_channels;
    JntStaticChannel *next_channel;

    element->interrupt_channel = 0;
    if (work->flags & JNT_WORK_PACK_ENDED) {
        value_mask = 0;
        attribute_data = &dummyAttr;
        channel_flags = 0;
    } else {
        FcvPackAttribute *attribute = x1_FCV2_getPackAttribute(&work->pack.x1_cursor);

        attribute_data = attribute;
        if (attribute->channel_flags == JNT_CHANNEL_FLAGS_END) {
            element->key = 0;
            element->attribute_data = 0;
            work->flags |= JNT_WORK_PACK_ENDED;
            return channel;
        }
        channel_flags = attribute->channel_flags;
        value_mask = attribute->value_mask;
    }
    element->key = channel_flags;
    inherit_channels = channel_flags & JNT_CHANNEL_FLAG_INHERIT;
    next_channel = channel + 1;
    element->attribute_data = attribute_data;
    if (inherit_channels) {
        work->channel_start_index = work->current_index;
        x1_get_fcvpack(&element->translation.x, translation, work, value_mask, frame);
        value_mask >>= 3;
        x1_get_fcvpack(element->rotation, rotation, work, value_mask, frame);
        value_mask >>= 3;
        x1_get_fcvpack_fix(&element->scale.x, 1.0f, work, value_mask, frame);
        x1_get_fcvpack_flag(work, value_mask >> 1, frame);
        value_mask = 0;
    }
    switch (channel->type) {
    case 0:
    case 1:
        if (!inherit_channels) {
            unsigned int scale_mask;

            x1_get_fcvpack(&element->translation.x, translation, work, value_mask, frame);
            value_mask >>= 3;
            x1_get_fcvpack(element->rotation, rotation, work, value_mask, frame);
            scale_mask = value_mask >> 3;
            x1_get_fcvpack_fix(&element->scale.x, 1.0f, work, scale_mask, frame);
        }
        break;
    case 3: {
        for (index = 0; index < 3; index++) {
            int channel_bit = 1 << index;

            if (value_mask & channel_bit) {
                (&element->translation.x)[index] = x1_FCV2_getPackValue(&work->pack, frame);
            }
            {
                const float *static_sample = translation;

                static_sample += index;
                (&element->translation.x)[index] = *static_sample;
            }
        }
    }
        {
            unsigned int rotation_mask = value_mask >> 3;

            x1_get_fcvpack(element->rotation, rotation, work, rotation_mask, frame);
        }
        break;
    case 2: {
        float (*angles)[3];
        float *sampled_translation;
        int limits_offset;

        value_mask >>= 3;
        angles = &element->rotation;
        x1_get_fcvpack(*angles, rotation, work, value_mask, frame);
        x1_get_fcvpack_fix(&element->scale.x, 1.0f, work, value_mask >> 3, frame);
        sampled_translation = &element->translation.x;
        limits_offset = channel->rotation_limits_offset;
        sampled_translation[0] = translation[0];
        sampled_translation[1] = translation[1];
        sampled_translation[2] = translation[2];
        if (limits_offset != 0) {
            JntRotationLimitHeader *header = (JntRotationLimitHeader *)((unsigned char *)channel + limits_offset);

            index = 0;
            if (header->values_offset != 0) {
                JntRotationLimits *limits = (JntRotationLimits *)((unsigned char *)header + header->values_offset);
                unsigned short flags = limits->flags;
                const float *axis_limits = limits->minimum;

                for (index = 0; index < 3; index++) {
                    if ((flags >> index) & 1) {
                        float angle = (*angles)[(unsigned int)index];
                        float limit = axis_limits[index];

                        if (angle < limit) {
                            (*angles)[(unsigned int)index] = limit;
                        }
                    }
                }
                {
                    axis_limits = limits->maximum;

                    flags >>= 3;
                    index = 0;
                    do {
                        if ((flags >> index) & 1) {
                            float angle = (*angles)[(unsigned int)index];
                            float limit = axis_limits[index];

                            if (angle > limit) {
                                (*angles)[(unsigned int)index] = limit;
                            }
                        }
                        index++;
                    } while (index < 3);
                }
            }
        }
    } break;
    case 4: {
        float *sampled_translation = &element->translation.x;

        sampled_translation[0] = translation[0];
        sampled_translation[1] = translation[1];
        sampled_translation[2] = translation[2];
    } break;
    case 6: work->current_index++; return next_channel;
    case 5:
        x1_get_fcvpack(&element->translation.x, translation, work, value_mask, frame);
        value_mask >>= 3;
        x1_get_fcvpack(element->rotation, rotation, work, value_mask, frame);
        x1_get_fcvpack_fix(&element->scale.x, 1.0f, work, value_mask >> 3, frame);
        break;
    }
    work->current_index++;
    return next_channel;
}

static inline void JntCopyVector(Vector4 *destination, const Vector4 *source) {
    *destination = *source;
}

/*
 * Builds the current channel's matrix into matrix_buffer. Direct channels
 * (types 0, 1, 5) use their own transform, chain-root and chain-link channels
 * (types 3 and 2) add slots to the chain, and the chain end (type 4) solves it.
 * An interrupt consumer, when set, runs first.
 */
JntStaticChannel *x1_JNT_constructMatrix(JntWork *work, JntStaticChannel *channel) {
    Vector4 target;
    Matrix4 alignment;
    Vector4 two_link_axis;
    Vector4 endpoint;
    Vector4 chain_axis;
    Vector4 current_translation;
    float pivot_angle;
    float joint_angle;
    float chain_angle;
    JntStaticChannel *next_channel = channel + 1;
    JntInterruptElement *element = &work->elements[work->current_index];
    FcvPackAttribute *attribute = element->attribute_data;
    unsigned short flags = element->key;
    JntChainSlot *chain_slot;

    if (attribute != 0) {
        short interrupt_channel = element->interrupt_channel;
        if (interrupt_channel != 0) {
            JntProducer *producer = work->producer;
            JntProductionConsumer consumer = x1_JNT_consumerAt(producer->consumers[interrupt_channel]);
            void *argument = producer->consumer_arguments[interrupt_channel];
            /* The original called the consumer only when its address lay in the program's
             * code. The same guard is now that the producer names a registered consumer. */
            if (consumer != 0) {
                consumer(work, channel, argument);
            }
        }
        /* A link flag takes translation or rotation from an earlier joint's matrix when that joint is already built. */
        switch (channel->type) {
        case 0:
        case 1: {
            unsigned short link;
            x1_CUR_MATRIX_Set(work->matrix_buffer[channel->matrix_index].elements);
            if ((flags & JNT_KEY_LINK_MASK) != 0) {
                if ((flags & JNT_KEY_LINK_TRANSLATION) != 0) {
                    link = attribute->translation_index;
                    if (link < work->current_index) {
                        x1_CUR_MATRIX_SetT((const Vector4 *)work->matrix_buffer[link].elements[3]);
                    }
                } else {
                    x1_CUR_MATRIX_Txyz4s(&element->translation);
                }
                if ((flags & JNT_KEY_LINK_ROTATION) != 0) {
                    link = attribute->rotation_index;
                    if (link < work->current_index) {
                        x1_CUR_MATRIX_SetR(work->matrix_buffer[link].elements);
                    }
                } else {
                    x1_CUR_MATRIX_Rzyx4s((const int *)element->rotation);
                    x1_CUR_MATRIX_Sxyz4s(&element->scale);
                }
            } else {
                x1_CUR_MATRIX_Txyz4s(&element->translation);
                x1_CUR_MATRIX_Rzyx4s((const int *)element->rotation);
                x1_CUR_MATRIX_Sxyz4s(&element->scale);
            }
            if (channel->rotation_limits_offset != 0) {
                JntRotationLimitHeader *limit =
                    (JntRotationLimitHeader *)((unsigned char *)channel + channel->rotation_limits_offset);
                if (limit->deferred_offset != 0) {
                    JntProducer *producer = work->producer;
                    int slot = producer->deferred_count++;
                    producer->deferred_limits[slot] =
                        (struct ActorShapeBinding *)((unsigned char *)limit + limit->deferred_offset);
                    if ((flags & JNT_KEY_LINK_TRANSLATION) != 0) {
                        if (attribute->translation_index < work->current_index) {
                            element = &work->elements[attribute->translation_index];
                            x1_CUR_MATRIX_SetT(&element->translation);
                        }
                    } else {
                        x1_CUR_MATRIX_SetT(&element->translation);
                    }
                }
            }
            x1_CUR_MATRIX_Get(work->matrix_buffer[work->current_index].elements);
            break;
        }
        case 3: {
            Vector4 *root_translation;
            x1_CUR_MATRIX_Set(work->matrix_buffer[channel->matrix_index].elements);
            work->chain_base_index = work->current_index;
            x1_CUR_MATRIX_Txyz4s(&element->translation);
            x1_CUR_MATRIX_Rzyx4s((const int *)element->rotation);
            x1_CUR_MATRIX_Get(work->transform_basis);
            x1_CUR_MATRIX_Get(work->matrix_buffer[work->current_index].elements);
            work->chain_length = 0.0f;
            root_translation = &work->chain_slots[0].translation;
            {
                const Vector4 *basis_translation = (const Vector4 *)work->transform_basis[3];
                *root_translation = *basis_translation;
            }
            root_translation->w = 1.0f;
            work->chain_slots[0].attribute = attribute;
            work->matrix_index = 1;
            break;
        }
        case 2: {
            float initial_length = element->translation.x;
            float *source_rotation = element->rotation;
            Vector4 *translation;
            Vector4 *scale;
            Vector4 *rotation;
            chain_slot = &work->chain_slots[work->matrix_index];
            translation = &chain_slot->translation;
            scale = &chain_slot->scale;
            rotation = &chain_slot->rotation;
            work->chain_length += initial_length;
            {
                const Vector4 *translation_vector = &element->translation;
                *translation = *translation_vector;
            }
            translation->w = 1.0f;
            chain_slot->attribute = attribute;
            rotation->x = source_rotation[0];
            rotation->y = source_rotation[1];
            rotation->z = source_rotation[2];
            {
                const Vector4 *source_scale = &element->scale;
                *scale = *source_scale;
            }
            scale->w = 1.0f;
            if (0.0f <= channel->translation_direction) {
                chain_slot->translation.x = -element->translation.x;
            }
            work->matrix_index++;
            break;
        }
        /* Chain end: solves the collected chain toward its target, or places it without one. */
        case 4: {
            float distance;
            float z_component;
            int index;
            int have_target = 0;
            if ((flags & JNT_KEY_LINK_MASK) != 0 && (flags & JNT_KEY_LINK_TRANSLATION) != 0 &&
                attribute->translation_index < work->current_index) {
                float *translation = work->matrix_buffer[attribute->translation_index].elements[3];
                float x;
                float y;
                float z;
                have_target = 1;
                target.x = translation[0];
                target.y = translation[1];
                target.z = translation[2];
                x = target.x;
                y = target.y;
                z = target.z;
                target.x = x * work->root_correction[0][0] + y * work->root_correction[1][0] +
                           z * work->root_correction[2][0] + work->root_correction[3][0];
                target.y = x * work->root_correction[0][1] + y * work->root_correction[1][1] +
                           z * work->root_correction[2][1] + work->root_correction[3][1];
                target.z = x * work->root_correction[0][2] + y * work->root_correction[1][2] +
                           z * work->root_correction[2][2] + work->root_correction[3][2];
            }
            if (!have_target) {
                x1_CUR_MATRIX_Set(work->transform_basis);
                for (index = 1; index <= work->matrix_index - 1; index++) {
                    JntChainSlot *slot = &work->chain_slots[index];
                    slot->translation.x = __builtin_fabsf(slot->translation.x);
                    slot->translation.w = 1.0f;
                    if ((slot->attribute->channel_flags & JNT_KEY_LINK_ROTATION) != 0) {
                        unsigned short rotation_index = slot->attribute->rotation_index;
                        if (rotation_index < work->current_index) {
                            JntMatrix *rotation_matrix = &work->matrix_buffer[rotation_index];
                            x1_CUR_MATRIX_Txyz4s(&slot->translation);
                            x1_CUR_MATRIX_SetR(rotation_matrix->elements);
                            x1_CUR_MATRIX_Get(work->matrix_buffer[work->chain_base_index + index].elements);
                        }
                    } else {
                        slot->translation.x = __builtin_fabsf(slot->translation.x);
                        x1_CUR_MATRIX_Txyz4s(&slot->translation);
                        x1_CUR_MATRIX_Rzyx4s((const int *)&slot->rotation);
                        x1_CUR_MATRIX_Sxyz4s(&slot->scale);
                        x1_CUR_MATRIX_Get(work->matrix_buffer[work->chain_base_index + index].elements);
                    }
                }
                x1_CUR_MATRIX_Txyz4s(&element->translation);
                x1_CUR_MATRIX_Get(work->matrix_buffer[work->current_index].elements);
            } else {
                Vector4 *translation = &element->translation;
                FcvPackAttribute *slot_attribute = element->attribute_data;
                JntChainSlot *slot = &work->chain_slots[work->matrix_index];
                Vector4 *slot_translation = &slot->translation;
                *slot_translation = *translation;
                slot->attribute = slot_attribute;
                slot_translation->w = 1.0f;
                work->matrix_index++;
                if (work->matrix_index == 4) {
                    float (*basis)[4];
                    float cosine;
                    float homogeneous;
                    float segment_length;
                    float squared_difference;
                    float sine;
                    float sine_magnitude;
                    Vector4 *upper_translation;
                    Vector4 *lower_translation;
                    two_link_axis = zgs_vec_sub(target, work->chain_slots[0].translation);
                    {
                        float x = two_link_axis.x;
                        float y = two_link_axis.y;
                        float z = two_link_axis.z;
                        two_link_axis.x = work->transform_basis[0][0] * x + work->transform_basis[0][1] * y +
                                          work->transform_basis[0][2] * z;
                        two_link_axis.y = work->transform_basis[1][0] * x + work->transform_basis[1][1] * y +
                                          work->transform_basis[1][2] * z;
                        two_link_axis.z = work->transform_basis[2][0] * x + work->transform_basis[2][1] * y +
                                          work->transform_basis[2][2] * z;
                    }
                    distance = two_link_axis.x * two_link_axis.x + two_link_axis.y * two_link_axis.y +
                               two_link_axis.z * two_link_axis.z;
                    basis = work->transform_basis;
                    x1_alignXAxis(&two_link_axis, alignment);
                    x1_MATRIX_transpose3(alignment);
                    x1_CUR_MATRIX_Set(basis);
                    x1_CUR_MATRIX_4s3(alignment);
                    x1_CUR_MATRIX_Get(basis);
                    if ((work->chain_slots[1].attribute->channel_flags & JNT_KEY_LINK_PIVOT) != 0) {
                        Vector4 *pivot =
                            (Vector4 *)work->matrix_buffer[work->chain_slots[1].attribute->pivot_index].elements[3];
                        float radius;
                        float x;
                        float y;
                        float z;
                        float norm_squared;
                        pivot->w = 1.0f;
                        two_link_axis.x = pivot->x - work->transform_basis[3][0];
                        two_link_axis.y = pivot->y - work->transform_basis[3][1];
                        two_link_axis.z = pivot->z - work->transform_basis[3][2];
                        x = two_link_axis.x;
                        y = two_link_axis.y;
                        z = two_link_axis.z;
                        two_link_axis.x = work->transform_basis[0][0] * x + work->transform_basis[0][1] * y +
                                          work->transform_basis[0][2] * z;
                        two_link_axis.y = work->transform_basis[1][0] * x + work->transform_basis[1][1] * y +
                                          work->transform_basis[1][2] * z;
                        two_link_axis.z = work->transform_basis[2][0] * x + work->transform_basis[2][1] * y +
                                          work->transform_basis[2][2] * z;
                        radius = __builtin_sqrtf(two_link_axis.y * two_link_axis.y + two_link_axis.z * two_link_axis.z);
                        z_component = two_link_axis.z;
                        norm_squared = two_link_axis.x * two_link_axis.x + two_link_axis.y * two_link_axis.y +
                                       z_component * z_component;
                        zgs_console_sqrt(norm_squared);
                        z_component = two_link_axis.z;
                        /* The five angles about the bone axis divide by the distance from it. A
                         * target on the axis makes it 0: the console's quotients are the largest
                         * floats with the signs of the zeros and the angle an odd multiple of an
                         * eighth turn, IEEE's are NaN. */
                        pivot_angle =
                            -x1_xglAtan2(zgs_console_div(-z_component, radius), zgs_console_div(two_link_axis.y, radius));
                        x1_CUR_MATRIX_Set(basis);
                        x1_CUR_MATRIX_Rx4s((const int *)&pivot_angle);
                        x1_CUR_MATRIX_Sxyz4s(&work->chain_slots[1].scale);
                        x1_CUR_MATRIX_Get(basis);
                    } else {
                        x1_CUR_MATRIX_Rx4s((const int *)&work->chain_slots[1].rotation.z);
                        x1_CUR_MATRIX_Sxyz4s(&work->chain_slots[1].scale);
                        x1_CUR_MATRIX_Get(basis);
                    }
                    upper_translation = &work->chain_slots[2].translation;
                    lower_translation = &work->chain_slots[3].translation;
                    distance = zgs_console_sqrt(distance);
                    segment_length = upper_translation->x;
                    if (0.0f <= segment_length) {
                        float final_length = lower_translation->x;
                        squared_difference = segment_length * segment_length - final_length * final_length;
                        cosine = zgs_console_div(distance * distance + squared_difference,
                                                 (2.0f * segment_length) * distance);
                        sine_magnitude = zgs_console_sqrt(1.0f - cosine * cosine);
                        sine = sine_magnitude;
                    } else {
                        float final_length;
                        float magnitude = __builtin_fabsf(segment_length);
                        upper_translation->x = magnitude;
                        final_length = lower_translation->x;
                        squared_difference = magnitude * magnitude - final_length * final_length;
                        cosine =
                            zgs_console_div(distance * distance + squared_difference, (2.0f * magnitude) * distance);
                        sine_magnitude = zgs_console_sqrt(1.0f - cosine * cosine);
                        sine = -sine_magnitude;
                    }
                    if (1.0f < cosine) {
                        cosine = 1.0f;
                        sine = 0.0f;
                    } else if (cosine < -1.0f) {
                        cosine = -1.0f;
                        sine = 0.0f;
                    }
                    joint_angle = x1_xglAtan2(sine, cosine);
                    x1_CUR_MATRIX_Set(basis);
                    x1_CUR_MATRIX_Rz4s((const int *)&joint_angle);
                    x1_CUR_MATRIX_Get(work->matrix_buffer[work->chain_base_index + 1].elements);
                    x1_CUR_MATRIX_Txyz4s(upper_translation);
                    x1_CUR_MATRIX_Get(basis);
                    x1_CUR_MATRIX_Get(work->interpolation_root.elements);
                    homogeneous = 1.0f;
                    JntCopyVector(&endpoint, (const Vector4 *)work->interpolation_root.elements[3]);
                    endpoint.w = homogeneous;
                    two_link_axis = zgs_vec_sub(target, endpoint);
                    {
                        float *output_y = &two_link_axis.y;
                        float *output_z = &two_link_axis.z;
                        float x = two_link_axis.x;
                        float y = two_link_axis.y;
                        float z = two_link_axis.z;
                        two_link_axis.w = homogeneous;
                        two_link_axis.x =
                            basis[0][0] * x + work->transform_basis[0][1] * y + work->transform_basis[0][2] * z;
                        *output_y = work->transform_basis[1][0] * x + work->transform_basis[1][1] * y +
                                    work->transform_basis[1][2] * z;
                        *output_z = work->transform_basis[2][0] * x + work->transform_basis[2][1] * y +
                                    work->transform_basis[2][2] * z;
                    }
                    x1_alignXAxis(&two_link_axis, alignment);
                    x1_MATRIX_transpose3(alignment);
                    x1_CUR_MATRIX_Set(basis);
                    x1_CUR_MATRIX_4s3(alignment);
                    x1_CUR_MATRIX_Get(work->matrix_buffer[work->chain_base_index + 2].elements);
                    x1_CUR_MATRIX_Txyz4s(translation);
                    x1_CUR_MATRIX_Get(work->matrix_buffer[work->current_index].elements);
                } else if (work->matrix_index == 3) {
                    float x = target.x - work->chain_slots[0].translation.x;
                    float y = target.y - work->chain_slots[0].translation.y;
                    float z = target.z - work->chain_slots[0].translation.z;
                    endpoint.x = work->transform_basis[0][0] * x + work->transform_basis[0][1] * y +
                                 work->transform_basis[0][2] * z;
                    endpoint.y = work->transform_basis[1][0] * x + work->transform_basis[1][1] * y +
                                 work->transform_basis[1][2] * z;
                    endpoint.z = work->transform_basis[2][0] * x + work->transform_basis[2][1] * y +
                                 work->transform_basis[2][2] * z;
                    x1_alignXAxis(&endpoint, alignment);
                    x1_MATRIX_transpose3(alignment);
                    x1_CUR_MATRIX_Set(work->transform_basis);
                    x1_CUR_MATRIX_4s3(alignment);
                    x1_CUR_MATRIX_Rx4s((const int *)&work->chain_slots[1].rotation.z);
                    x1_CUR_MATRIX_Sxyz4s(&work->chain_slots[1].scale);
                    x1_CUR_MATRIX_Get(work->matrix_buffer[work->chain_base_index + 1].elements);
                    x1_CUR_MATRIX_Txyz4s(translation);
                    x1_CUR_MATRIX_Get(work->matrix_buffer[work->chain_base_index + 2].elements);
                } else {
                    chain_axis = zgs_vec_sub(target, work->chain_slots[0].translation);
                    {
                        float x = chain_axis.x;
                        float y = chain_axis.y;
                        float z = chain_axis.z;
                        chain_axis.x = work->transform_basis[0][0] * x + work->transform_basis[0][1] * y +
                                       work->transform_basis[0][2] * z;
                        chain_axis.y = work->transform_basis[1][0] * x + work->transform_basis[1][1] * y +
                                       work->transform_basis[1][2] * z;
                        chain_axis.z = work->transform_basis[2][0] * x + work->transform_basis[2][1] * y +
                                       work->transform_basis[2][2] * z;
                    }
                    distance = chain_axis.x * chain_axis.x + chain_axis.y * chain_axis.y + chain_axis.z * chain_axis.z;
                    chain_slot = &work->chain_slots[1];
                    x1_alignXAxis(&chain_axis, alignment);
                    x1_MATRIX_transpose3(alignment);
                    x1_CUR_MATRIX_Set(work->transform_basis);
                    x1_CUR_MATRIX_4s3(alignment);
                    x1_CUR_MATRIX_Get(work->transform_basis);
                    if ((chain_slot->attribute->channel_flags & JNT_KEY_LINK_PIVOT) != 0) {
                        Vector4 *pivot = (Vector4 *)work->matrix_buffer[chain_slot->attribute->pivot_index].elements[3];
                        float radius;
                        float x;
                        float y;
                        float z;
                        float norm_squared;
                        pivot->w = 1.0f;
                        chain_axis.x = pivot->x - work->transform_basis[3][0];
                        chain_axis.y = pivot->y - work->transform_basis[3][1];
                        chain_axis.z = pivot->z - work->transform_basis[3][2];
                        x = chain_axis.x;
                        y = chain_axis.y;
                        z = chain_axis.z;
                        chain_axis.x = work->transform_basis[0][0] * x + work->transform_basis[0][1] * y +
                                       work->transform_basis[0][2] * z;
                        chain_axis.y = work->transform_basis[1][0] * x + work->transform_basis[1][1] * y +
                                       work->transform_basis[1][2] * z;
                        chain_axis.z = work->transform_basis[2][0] * x + work->transform_basis[2][1] * y +
                                       work->transform_basis[2][2] * z;
                        radius = __builtin_sqrtf(chain_axis.y * chain_axis.y + chain_axis.z * chain_axis.z);
                        z_component = chain_axis.z;
                        norm_squared =
                            chain_axis.x * chain_axis.x + chain_axis.y * chain_axis.y + z_component * z_component;
                        zgs_console_sqrt(norm_squared);
                        z_component = chain_axis.z;
                        chain_slot->rotation.z =
                            -x1_xglAtan2(zgs_console_div(-z_component, radius), zgs_console_div(chain_axis.y, radius));
                    }
                    for (index = 2; index < work->matrix_index - 1; index++) {
                        float *joint_length = &work->chain_slots[index + 1].translation.x;
                        float remaining_length = work->chain_length - *joint_length;
                        float cosine;
                        float sine;
                        float sine_magnitude;
                        float segment_length;
                        float squared_difference;
                        distance = zgs_console_sqrt(distance);
                        segment_length = *joint_length;
                        if (0.0f <= segment_length) {
                            float segment_squared;
                            float denominator;
                            segment_squared = segment_length * segment_length;
                            squared_difference = segment_squared - remaining_length * remaining_length;
                            denominator = (2.0f * segment_length) * distance;
                            cosine = zgs_console_div(distance * distance + squared_difference, denominator);
                            sine_magnitude = zgs_console_sqrt(1.0f - cosine * cosine);
                            sine = sine_magnitude;
                        } else {
                            float magnitude;
                            float denominator;
                            magnitude = __builtin_fabsf(segment_length);
                            *joint_length = magnitude;
                            squared_difference = magnitude * magnitude - remaining_length * remaining_length;
                            denominator = (2.0f * magnitude) * distance;
                            cosine = zgs_console_div(distance * distance + squared_difference, denominator);
                            sine_magnitude = zgs_console_sqrt(1.0f - cosine * cosine);
                            sine = -sine_magnitude;
                        }
                        if (1.0f < cosine) {
                            cosine = 1.0f;
                            sine = 0.0f;
                        } else if (cosine < -1.0f) {
                            cosine = -1.0f;
                            sine = 0.0f;
                        }
                        chain_angle = x1_xglAtan2(sine, cosine);
                        x1_CUR_MATRIX_Set(work->transform_basis);
                        x1_CUR_MATRIX_Rz4s((const int *)&chain_angle);
                        x1_CUR_MATRIX_Get(work->matrix_buffer[work->chain_base_index + index].elements);
                        x1_CUR_MATRIX_Txyz4s(&work->elements[index].translation);
                        x1_CUR_MATRIX_Get(work->transform_basis);
                    }
                    x1_CUR_MATRIX_GetT(&current_translation);
                    {
                        float *output_y = &chain_axis.y;
                        float *output_z = &chain_axis.z;
                        float x = target.x - current_translation.x;
                        float y = target.y - current_translation.y;
                        z_component = target.z - current_translation.z;
                        chain_axis.x = work->transform_basis[0][0] * x + work->transform_basis[0][1] * y +
                                       work->transform_basis[0][2] * z_component;
                        chain_axis.w = 1.0f;
                        *output_y = work->transform_basis[1][0] * x + work->transform_basis[1][1] * y +
                                    work->transform_basis[1][2] * z_component;
                        *output_z = work->transform_basis[2][0] * x + work->transform_basis[2][1] * y +
                                    work->transform_basis[2][2] * z_component;
                    }
                    distance = chain_axis.x * chain_axis.x + chain_axis.y * chain_axis.y + chain_axis.z * chain_axis.z;
                    x1_alignXAxis(&chain_axis, alignment);
                    x1_MATRIX_transpose3(alignment);
                    x1_CUR_MATRIX_Set(work->transform_basis);
                    x1_CUR_MATRIX_4s3(alignment);
                    x1_CUR_MATRIX_Get(work->matrix_buffer[work->chain_base_index + index].elements);
                    x1_CUR_MATRIX_Txyz4s(&work->chain_slots[index + 1].translation);
                    x1_CUR_MATRIX_Get(work->matrix_buffer[work->current_index].elements);
                }
            }
            break;
        }
        case 5:
            x1_CUR_MATRIX_Set(work->matrix_buffer[channel->matrix_index].elements);
            x1_CUR_MATRIX_Txyz4s(&element->translation);
            x1_CUR_MATRIX_Rzyx4s((const int *)element->rotation);
            x1_CUR_MATRIX_Sxyz4s(&element->scale);
            x1_CUR_MATRIX_Get(work->matrix_buffer[work->current_index].elements);
            break;
        case 6: break;
        }
        if ((flags & JNT_CHANNEL_FLAG_INHERIT) != 0) {
            unsigned short channel_index;
            x1_xglMatrixUnit(work->root_correction);
            channel_index = work->channel_index;
            if (work->current_index >= 4) {
                float (*current)[4] = work->matrix_buffer[work->current_index].elements;
                JntStaticChannel *channels = work->channels;
                current[3][1] *=
                    (channels[work->current_index - 1].translation.y + work->matrix_buffer[0].elements[3][1]) *
                    zgs_console_div(1.0f, work->matrix_buffer[work->current_index - 1].elements[3][1]);
            }
            if ((channel_index & 7) == 0) {
                unsigned short parent_index = channel->matrix_index;
                float (*current)[4] = jntMatrixAt(work->matrix_buffer, work->current_index)->elements;
                float (*parent)[4] = jntMatrixAt(work->matrix_buffer, parent_index)->elements;
                work->root_correction[3][0] = -(current[3][0] - parent[3][0]);
                work->root_correction[3][1] = -(current[3][1] - parent[3][1]);
                work->root_correction[3][2] = -(current[3][2] - parent[3][2]);
                current[3][0] = parent[3][0];
                current[3][1] = parent[3][1];
                current[3][2] = parent[3][2];
            }
        }
        work->current_index++;
        return next_channel;
    }
    work->current_index++;
    return next_channel;
}

/* Builds the channel's static matrix into matrix_buffer and advances the element index. */
void *x1_JNT_getStaticVal2(JntWork *work, JntStaticChannel *channel) {
    int type;
    const Vector4 *translate;
    const int *rotate;
    void *next;
    void *matrix;

    type = channel->type;
    translate = &channel->translation;
    rotate = channel->rotate.bits;
    next = channel + 1;

    switch (type) {
    case 5:
        matrix = &work->matrix_buffer[channel->matrix_index];
        x1_CUR_MATRIX_Set(matrix);
        x1_CUR_MATRIX_Txyz4s(translate);
        x1_CUR_MATRIX_Rzyx4s(rotate);
        matrix = &work->matrix_buffer[work->current_index];
        x1_CUR_MATRIX_Get(matrix);
        break;
    case 1:
    case 2:
    case 3:
    case 4:
        matrix = &work->matrix_buffer[channel->matrix_index];
        x1_CUR_MATRIX_Set(matrix);
        x1_CUR_MATRIX_Txyz4s(translate);
        x1_CUR_MATRIX_Rzyx4s(rotate);
        matrix = &work->matrix_buffer[work->current_index];
        x1_CUR_MATRIX_Get(matrix);
        break;
    case 0:
    default: break;
    }

    work->current_index++;
    return next;
}

/*
 * Samples the current channel from the joint pack for the matrix path and
 * stores its matrix in matrix_buffer. Channels with the inherit flag also
 * update the root translation, rotation and scale.
 */
JntStaticChannel *x1_JNT_getVal2(JntWork *work, JntStaticChannel *channel, float frame) {
    Vector4 *translation = &channel->translation;
    JntChainSlot *slot;
    float *rotate = channel->rotate.values;
    float root_len;
    float last_len;
    FcvPackAttribute *attribute;
    JntStaticChannel *next_channel;
    unsigned int value_mask;
    unsigned int channel_flags;
    int has_fcv;
    int index;
    Vector4 sums_pair[2];
    Matrix4 basis_frame;
    Vector4 axis_a;
    Vector4 mid_b;
    Vector4 axis_c;
    Vector4 tip_c;
    float *ap = &axis_a.y;
    float *terminal_axis_tail = &axis_c.y;

    sums_pair[1].w = 1.0f;
    sums_pair[0].w = 1.0f;

    if (work->flags & JNT_WORK_PACK_ENDED) {
        attribute = &dummyAttr;
        value_mask = attribute->value_mask;
        channel_flags = attribute->channel_flags;
    } else {
        attribute = x1_FCV2_getPackAttribute(&work->pack.x1_cursor);
        if (attribute->channel_flags == JNT_CHANNEL_FLAGS_END) {
            work->flags |= JNT_WORK_PACK_ENDED;
            return channel;
        }
        value_mask = attribute->value_mask;
        channel_flags = attribute->channel_flags;
    }
    has_fcv = channel_flags & JNT_CHANNEL_FLAG_INHERIT;
    next_channel = channel + 1;
    if (has_fcv != 0) {
        x1_get_fcvpack(&work->channel_translation.x, &translation->x, work, value_mask, frame);
        value_mask >>= 3;
        x1_get_fcvpack(&work->channel_rotation.x, rotate, work, value_mask, frame);
        value_mask >>= 3;
        x1_get_fcvpack_fix(&work->channel_scale.x, 1.0f, work, value_mask, frame);
        x1_get_fcvpack_flag(work, value_mask >> 1, frame);
        value_mask = 0;
        work->root_translation.x = work->channel_translation.x;
        work->root_translation.y = work->channel_translation.y;
        work->root_translation.z = work->channel_translation.z;
        work->root_rotation.x = work->channel_rotation.z;
        work->root_rotation.y = work->channel_rotation.y;
        work->root_rotation.z = work->channel_rotation.x;
        work->root_scale.x = work->channel_scale.x;
        work->root_scale.y = work->channel_scale.y;
        work->root_scale.z = work->channel_scale.z;
    }
    /* Each case builds this channel's part of the chain by type: 1 direct, 3 chain root, 2 chain link, 4 chain end, 5
     * direct with pack values. */
    switch (channel->type) {
    case 0: break;
    case 1: {
        JntRotationLimitHeader *limit;
        int limit_offset;
        int *slot_count;
        int slot;
        int link;

        x1_CUR_MATRIX_Set((work->matrix_buffer + channel->matrix_index)->elements);
        work->channel_translation.w = 1.0f;
        work->channel_scale.w = 1.0f;
        if (has_fcv == 0) {
            x1_get_fcvpack(&work->channel_translation.x, &translation->x, work, value_mask, frame);
            value_mask >>= 3;
            x1_get_fcvpack(&work->channel_rotation.x, rotate, work, value_mask, frame);
            value_mask >>= 3;
            for (index = 0; index < 3; index++) {
                if ((value_mask & (1 << index)) != 0) {
                    ((float *)&work->channel_scale)[index] = x1_FCV2_getPackValue(&work->pack, frame);
                }
            }
        }
        if ((channel_flags & JNT_KEY_LINK_MASK) != 0) {
            if (channel_flags & JNT_KEY_LINK_TRANSLATION) {
                link = attribute->translation_index;
                if (link < work->current_index) {
                    x1_CUR_MATRIX_SetT((const Vector4 *)(work->matrix_buffer + link)->elements[3]);
                }
            } else {
                x1_CUR_MATRIX_Txyz4s(&work->channel_translation);
            }
            if (channel_flags & JNT_KEY_LINK_ROTATION) {
                link = attribute->rotation_index;
                if (link < work->current_index) {
                    x1_CUR_MATRIX_SetR((work->matrix_buffer + link)->elements);
                }
            } else {
                x1_CUR_MATRIX_Rzyx4s((const int *)&work->channel_rotation);
                x1_CUR_MATRIX_Sxyz4s(&work->channel_scale);
            }
        } else {
            x1_CUR_MATRIX_Txyz4s(&work->channel_translation);
            x1_CUR_MATRIX_Rzyx4s((const int *)&work->channel_rotation);
        }
        limit_offset = channel->rotation_limits_offset;
        if (limit_offset != 0) {
            limit = (JntRotationLimitHeader *)((unsigned char *)channel + limit_offset);
            if (limit->deferred_offset != 0) {
                slot_count = &work->producer->deferred_count;
                slot = (*slot_count)++;
                work->producer->deferred_limits[slot] =
                    (struct ActorShapeBinding *)((unsigned char *)limit + limit->deferred_offset);
                if (channel_flags & JNT_KEY_LINK_TRANSLATION) {
                    if (attribute->translation_index < work->current_index) {
                        x1_CUR_MATRIX_SetT(&work->channel_translation);
                    }
                } else {
                    x1_CUR_MATRIX_SetT(&work->channel_translation);
                }
            }
        }
        x1_CUR_MATRIX_Get((work->matrix_buffer + work->current_index)->elements);
        break;
    }
    case 3: {
        x1_CUR_MATRIX_Set((work->matrix_buffer + channel->matrix_index)->elements);
        work->chain_base_index = (short)work->current_index;
        x1_get_fcvpack(&work->channel_translation.x, &translation->x, work, value_mask, frame);
        x1_get_fcvpack(&work->channel_rotation.x, rotate, work, value_mask >> 3, frame);
        x1_CUR_MATRIX_Txyz4s(&work->channel_translation);
        x1_CUR_MATRIX_Rzyx4s((const int *)&work->channel_rotation);
        x1_CUR_MATRIX_Get((float (*)[4])work->transform_basis);
        x1_CUR_MATRIX_Get((work->matrix_buffer + work->current_index)->elements);
        work->chain_length = 0.0f;
        {
            Vector4 *root_translation = &jntChainAt(work, 0)->translation;

            *root_translation = *(Vector4 *)work->transform_basis[3];
            root_translation->w = 1.0f;
        }
        work->matrix_index = 1;
        break;
    }
    case 2: {
        float *rotation;
        JntRotationLimitHeader *limit;
        JntRotationLimits *bounds;
        float *upper;
        unsigned short limit_count;
        unsigned short mask;
        int limit_offset;

        slot = jntChainAt(work, work->matrix_index);
        rotation = &slot->rotation.x;
        value_mask >>= 3;
        x1_get_fcvpack(rotation, rotate, work, value_mask, frame);
        x1_get_fcvpack_fix(&slot->scale.x, 1.0f, work, value_mask >> 3, frame);
        limit_offset = channel->rotation_limits_offset;
        if (limit_offset != 0) {
            limit = (JntRotationLimitHeader *)((unsigned char *)channel + limit_offset);
            limit_count = limit->values_offset;
            if (limit_count != 0) {
                bounds = (JntRotationLimits *)((unsigned char *)limit + limit_count);
                upper = bounds->minimum;
                mask = bounds->flags;
                for (index = 0; index < 3; index++) {
                    if (((mask >> index) & 1) && rotation[index] < upper[index]) {
                        rotation[index] = upper[index];
                    }
                }
                upper = bounds->maximum;
                mask >>= 3;
                for (index = 0; index < 3; index++) {
                    if (((mask >> index) & 1) && rotation[index] > upper[index]) {
                        rotation[index] = upper[index];
                    }
                }
            }
        }
        work->chain_length += translation->x;
        slot->attribute = attribute;
        {
            Vector4 *slot_translation = &slot->translation;

            *slot_translation = *translation;
            slot_translation->w = 1.0f;
        }
        slot->scale.w = 1.0f;
        if (0.0f <= channel->translation_direction) {
            slot->translation.x = -translation->x;
        }
        work->matrix_index++;
        break;
    }
    /* Chain end: when the target joint is already built, solves the chain toward it. */
    case 4: {
        float *source;
        int computed = 0;
        float dz;
        unsigned short cf = attribute->channel_flags;
        if ((cf & 0xe) != 0 && (cf & 4) != 0 && attribute->translation_index < work->current_index) {
            float p0;
            float p1;
            float p2;

            computed = 1;
            source = (work->matrix_buffer + attribute->translation_index)->elements[3];
            p0 = source[0];
            sums_pair[1].x = p0;
            p1 = source[1];
            sums_pair[1].y = p1;
            p2 = source[2];
            sums_pair[1].z = p2;
            sums_pair[1].x = ((p0 * work->root_correction[0][0] + p1 * work->root_correction[1][0]) +
                              p2 * work->root_correction[2][0]) +
                             work->root_correction[3][0];
            sums_pair[1].y = ((p0 * work->root_correction[0][1] + p1 * work->root_correction[1][1]) +
                              p2 * work->root_correction[2][1]) +
                             work->root_correction[3][1];
            sums_pair[1].z = ((p0 * work->root_correction[0][2] + p1 * work->root_correction[1][2]) +
                              p2 * work->root_correction[2][2]) +
                             work->root_correction[3][2];
        }
        if (!computed) {
            Vector4 *slot_translation;

            x1_CUR_MATRIX_Set(work->transform_basis);
            for (index = 1; index <= work->matrix_index - 1; index++) {
                FcvPackAttribute *slot_attribute;

                slot = jntChainAt(work, index);
                slot->translation.x = __builtin_fabsf(slot->translation.x);
                slot->translation.w = 1.0f;
                slot_attribute = slot->attribute;
                if ((slot_attribute->channel_flags & JNT_KEY_LINK_ROTATION) != 0) {
                    int rotation_index = slot_attribute->rotation_index;

                    if (rotation_index < work->current_index) {
                        JntMatrix *rotation_matrix = work->matrix_buffer + rotation_index;

                        x1_CUR_MATRIX_Txyz4s(&slot->translation);
                        x1_CUR_MATRIX_SetR(rotation_matrix->elements);
                        x1_CUR_MATRIX_Get((work->matrix_buffer + (work->chain_base_index + index))->elements);
                    }
                } else {
                    slot->translation.x = __builtin_fabsf(slot->translation.x);
                    x1_CUR_MATRIX_Txyz4s(&slot->translation);
                    x1_CUR_MATRIX_Rzyx4s((const int *)&slot->rotation);
                    x1_CUR_MATRIX_Sxyz4s(&slot->scale);
                    x1_CUR_MATRIX_Get((work->matrix_buffer + (work->chain_base_index + index))->elements);
                }
            }
            slot_translation = &jntChainAt(work, index)->translation;
            *slot_translation = *translation;
            slot_translation->w = 1.0f;
            x1_CUR_MATRIX_Txyz4s(slot_translation);
            x1_CUR_MATRIX_Get((work->matrix_buffer + work->current_index)->elements);
        } else {
            Vector4 *slot_translation;

            slot = jntChainAt(work, work->matrix_index);
            slot_translation = &slot->translation;
            work->matrix_index++;
            *slot_translation = *translation;
            slot_translation->w = 1.0f;
            if (work->matrix_index == 4) {
                float lane_x;
                float lane_y;
                float lane_z;

                /* sums_pair[1] minus slot 0's translation, as one vector subtract. */
                zgs_vec_store(&axis_a, zgs_vec_sub(zgs_vec_load(&sums_pair[1]), zgs_vec_load(&jntChainAt(work, 0)->translation)));
                lane_x = axis_a.x;
                lane_y = axis_a.y;
                lane_z = axis_a.z;
                axis_a.x = work->transform_basis[0][0] * lane_x + work->transform_basis[0][1] * lane_y +
                           work->transform_basis[0][2] * lane_z;
                axis_a.y = work->transform_basis[1][0] * lane_x + work->transform_basis[1][1] * lane_y +
                           work->transform_basis[1][2] * lane_z;
                axis_a.z = work->transform_basis[2][0] * lane_x + work->transform_basis[2][1] * lane_y +
                           work->transform_basis[2][2] * lane_z;
                root_len = (axis_a.x * axis_a.x + axis_a.y * axis_a.y) + axis_a.z * axis_a.z;
                x1_alignXAxis(&axis_a, basis_frame);
                x1_MATRIX_transpose3(basis_frame);
                x1_CUR_MATRIX_Set(work->transform_basis);
                x1_CUR_MATRIX_4s3(basis_frame);
                x1_CUR_MATRIX_Get(work->transform_basis);
                if ((jntChainAt(work, 1)->attribute->channel_flags & JNT_KEY_LINK_PIVOT) != 0) {
                    float *pivot;
                    float len;
                    float angle;

                    pivot = (work->matrix_buffer + jntChainAt(work, 1)->attribute->pivot_index)->elements[3];
                    pivot[3] = 1.0f;
                    axis_a.x = pivot[0] - work->transform_basis[3][0];
                    axis_a.y = pivot[1] - work->transform_basis[3][1];
                    axis_a.z = pivot[2] - work->transform_basis[3][2];
                    lane_x = axis_a.x;
                    lane_y = axis_a.y;
                    lane_z = axis_a.z;
                    axis_a.x = (work->transform_basis[0][0] * lane_x + work->transform_basis[0][1] * lane_y) +
                               work->transform_basis[0][2] * lane_z;
                    axis_a.y = (work->transform_basis[1][0] * lane_x + work->transform_basis[1][1] * lane_y) +
                               work->transform_basis[1][2] * lane_z;
                    axis_a.z = (work->transform_basis[2][0] * lane_x + work->transform_basis[2][1] * lane_y) +
                               work->transform_basis[2][2] * lane_z;
                    len = __builtin_sqrtf(axis_a.y * axis_a.y + axis_a.z * axis_a.z);
                    __builtin_sqrtf(axis_a.x * axis_a.x + axis_a.y * axis_a.y + axis_a.z * axis_a.z);
                    angle = -x1_xglAtan2(zgs_console_div(-axis_a.z, len), zgs_console_div(axis_a.y, len));
                    x1_CUR_MATRIX_Set(work->transform_basis);
                    x1_CUR_MATRIX_Rx4s((const int *)&angle);
                    x1_CUR_MATRIX_Sxyz4s(&jntChainAt(work, 1)->scale);
                    x1_CUR_MATRIX_Get(work->transform_basis);
                } else {
                    x1_CUR_MATRIX_Rx4s((const int *)&jntChainAt(work, 1)->rotation.z);
                    x1_CUR_MATRIX_Sxyz4s(&jntChainAt(work, 1)->scale);
                    x1_CUR_MATRIX_Set(work->transform_basis);
                }
                {
                    float lane_x;
                    float lane_y;
                    float lane_z;
                    float a_ref;
                    float a_abs;
                    float cosine;
                    float diff;
                    float sine;
                    float yv;
                    float ang;
                    Vector4 *upper_joint = &jntChainAt(work, 2)->translation;
                    Vector4 *lower_joint = &jntChainAt(work, 3)->translation;

                    root_len = zgs_console_sqrt(root_len);
                    a_ref = upper_joint->x;
                    if (0.0f <= a_ref) {
                        diff = a_ref * a_ref - lower_joint->x * lower_joint->x;
                        cosine = zgs_console_div(root_len * root_len + diff, (a_ref + a_ref) * root_len);
                        sine = zgs_console_sqrt(1.0f - cosine * cosine);
                        yv = sine;
                    } else {
                        a_abs = __builtin_fabsf(a_ref);
                        upper_joint->x = a_abs;
                        diff = a_abs * a_abs - lower_joint->x * lower_joint->x;
                        cosine = zgs_console_div(root_len * root_len + diff, (a_abs + a_abs) * root_len);
                        sine = zgs_console_sqrt(1.0f - cosine * cosine);
                        yv = -sine;
                    }
                    if (1.0f < cosine) {
                        cosine = 1.0f;
                        yv = 0.0f;
                    } else if (cosine < -1.0f) {
                        cosine = -1.0f;
                        yv = 0.0f;
                    }
                    ang = x1_xglAtan2(yv, cosine);
                    x1_CUR_MATRIX_Set(work->transform_basis);
                    x1_CUR_MATRIX_Rz4s((const int *)&ang);
                    x1_CUR_MATRIX_Get((work->matrix_buffer + work->chain_base_index + 1)->elements);
                    x1_CUR_MATRIX_Txyz4s(&jntChainAt(work, 2)->translation);
                    x1_CUR_MATRIX_Get(work->transform_basis);
                    x1_CUR_MATRIX_GetT(&mid_b);
                    /* sums_pair[1] minus mid_b (the translation just read back), as one vector subtract. */
                    axis_a = zgs_vec_sub(sums_pair[1], mid_b);
                    lane_x = axis_a.x;
                    lane_y = axis_a.y;
                    lane_z = axis_a.z;
                    axis_a.w = 1.0f;
                    axis_a.x = (work->transform_basis[0][0] * lane_x + work->transform_basis[0][1] * lane_y) +
                               work->transform_basis[0][2] * lane_z;
                    ap[0] = (work->transform_basis[1][0] * lane_x + work->transform_basis[1][1] * lane_y) +
                            work->transform_basis[1][2] * lane_z;
                    ap[1] = (work->transform_basis[2][0] * lane_x + work->transform_basis[2][1] * lane_y) +
                            work->transform_basis[2][2] * lane_z;
                    x1_alignXAxis(&axis_a, basis_frame);
                    x1_MATRIX_transpose3(basis_frame);
                    x1_CUR_MATRIX_Set(work->transform_basis);
                    x1_CUR_MATRIX_4s3(basis_frame);
                    x1_CUR_MATRIX_Get((work->matrix_buffer + work->chain_base_index + 2)->elements);
                    x1_CUR_MATRIX_Txyz4s(&jntChainAt(work, 3)->translation);
                    x1_CUR_MATRIX_Get((work->matrix_buffer + work->current_index)->elements);
                }
            } else if (work->matrix_index == 3) {
                float dx = sums_pair[1].x - jntChainAt(work, 0)->translation.x;
                float dy = sums_pair[1].y - jntChainAt(work, 0)->translation.y;
                dz = sums_pair[1].z - jntChainAt(work, 0)->translation.z;

                mid_b.x = work->transform_basis[0][0] * dx + work->transform_basis[0][1] * dy +
                          work->transform_basis[0][2] * dz;
                mid_b.y = work->transform_basis[1][0] * dx + work->transform_basis[1][1] * dy +
                          work->transform_basis[1][2] * dz;
                mid_b.z = work->transform_basis[2][0] * dx + work->transform_basis[2][1] * dy +
                          work->transform_basis[2][2] * dz;
                x1_alignXAxis(&mid_b, basis_frame);
                x1_MATRIX_transpose3(basis_frame);
                x1_CUR_MATRIX_Set(work->transform_basis);
                x1_CUR_MATRIX_4s3(basis_frame);
                x1_CUR_MATRIX_Rx4s((const int *)&jntChainAt(work, 1)->rotation.z);
                x1_CUR_MATRIX_Sxyz4s(&jntChainAt(work, 1)->scale);
                x1_CUR_MATRIX_Get((work->matrix_buffer + work->chain_base_index + 1)->elements);
                x1_CUR_MATRIX_Txyz4s(&jntChainAt(work, 2)->translation);
                x1_CUR_MATRIX_Get((work->matrix_buffer + work->chain_base_index + 2)->elements);
            } else {
                Vector4 *cp = &axis_c;
                float lane_x;
                float lane_y;
                float lane_z;
                float direction_z;

                /* sums_pair[1] minus slot 0's translation, as one vector subtract. */
                zgs_vec_store(cp, zgs_vec_sub(zgs_vec_load(&sums_pair[1]), zgs_vec_load(&jntChainAt(work, 0)->translation)));
                lane_x = axis_c.x;
                lane_y = axis_c.y;
                lane_z = axis_c.z;
                axis_c.x = work->transform_basis[0][0] * lane_x + work->transform_basis[0][1] * lane_y +
                           work->transform_basis[0][2] * lane_z;
                axis_c.y = work->transform_basis[1][0] * lane_x + work->transform_basis[1][1] * lane_y +
                           work->transform_basis[1][2] * lane_z;
                direction_z = work->transform_basis[2][0] * lane_x + work->transform_basis[2][1] * lane_y +
                              work->transform_basis[2][2] * lane_z;
                axis_c.z = direction_z;
                root_len = (axis_c.x * axis_c.x + axis_c.y * axis_c.y) + axis_c.z * axis_c.z;
                x1_alignXAxis(cp, basis_frame);
                x1_MATRIX_transpose3(basis_frame);
                x1_CUR_MATRIX_Set(work->transform_basis);
                x1_CUR_MATRIX_4s3(basis_frame);
                x1_CUR_MATRIX_Get(work->transform_basis);
                slot = jntChainAt(work, 1);
                if ((slot->attribute->channel_flags & JNT_KEY_LINK_PIVOT) != 0) {
                    float *pivot;
                    float len;

                    pivot = (work->matrix_buffer + slot->attribute->pivot_index)->elements[3];
                    pivot[3] = 1.0f;
                    axis_c.x = pivot[0] - work->transform_basis[3][0];
                    axis_c.y = pivot[1] - work->transform_basis[3][1];
                    axis_c.z = pivot[2] - work->transform_basis[3][2];
                    lane_x = axis_c.x;
                    lane_y = axis_c.y;
                    lane_z = axis_c.z;
                    axis_c.x = (work->transform_basis[0][0] * lane_x + work->transform_basis[0][1] * lane_y) +
                               work->transform_basis[0][2] * lane_z;
                    axis_c.y = (work->transform_basis[1][0] * lane_x + work->transform_basis[1][1] * lane_y) +
                               work->transform_basis[1][2] * lane_z;
                    axis_c.z = (work->transform_basis[2][0] * lane_x + work->transform_basis[2][1] * lane_y) +
                               work->transform_basis[2][2] * lane_z;
                    direction_z = axis_c.y * axis_c.y + axis_c.z * axis_c.z;
                    len = zgs_console_sqrt(direction_z);
                    __builtin_sqrtf(axis_c.x * axis_c.x + axis_c.y * axis_c.y + axis_c.z * axis_c.z);
                    slot->rotation.z = -x1_xglAtan2(zgs_console_div(-axis_c.z, len), zgs_console_div(axis_c.y, len));
                }
                for (index = 2; index < work->matrix_index - 1; index++) {
                    float a_val;
                    float a_abs;
                    float b_val;
                    float diff;
                    float cosine;
                    float sine;
                    float yv;
                    float ang;
                    Vector4 *joint_translation = &jntChainAt(work, index + 1)->translation;

                    b_val = work->chain_length - joint_translation->x;
                    root_len = zgs_console_sqrt(root_len);
                    a_val = joint_translation->x;
                    if (0.0f <= a_val) {
                        diff = a_val * a_val - b_val * b_val;
                        cosine = zgs_console_div(root_len * root_len + diff, (a_val + a_val) * root_len);
                        sine = zgs_console_sqrt(1.0f - cosine * cosine);
                        yv = sine;
                    } else {
                        a_abs = __builtin_fabsf(a_val);
                        joint_translation->x = a_abs;
                        diff = a_abs * a_abs - b_val * b_val;
                        cosine = zgs_console_div(root_len * root_len + diff, (a_abs + a_abs) * root_len);
                        sine = zgs_console_sqrt(1.0f - cosine * cosine);
                        yv = -sine;
                    }
                    if (1.0f < cosine) {
                        cosine = 1.0f;
                        yv = 0.0f;
                    } else if (cosine < -1.0f) {
                        cosine = -1.0f;
                        yv = 0.0f;
                    }
                    ang = x1_xglAtan2(yv, cosine);
                    x1_CUR_MATRIX_Set(work->transform_basis);
                    x1_CUR_MATRIX_Rz4s((const int *)&ang);
                    x1_CUR_MATRIX_Get((work->matrix_buffer + (work->chain_base_index + index))->elements);
                    x1_CUR_MATRIX_Txyz4s(&jntChainAt(work, index)->translation);
                    x1_CUR_MATRIX_Get(work->transform_basis);
                }
                last_len = root_len;
                x1_CUR_MATRIX_GetT(&tip_c);
                {
                    float tip_dx = sums_pair[1].x - tip_c.x;
                    float tip_dy = sums_pair[1].y - tip_c.y;
                    direction_z = sums_pair[1].z - tip_c.z;

                    axis_c.x = (work->transform_basis[0][0] * tip_dx + work->transform_basis[0][1] * tip_dy) +
                               work->transform_basis[0][2] * direction_z;
                    last_len = 1.0f;
                    axis_c.w = last_len;
                    terminal_axis_tail[0] =
                        (work->transform_basis[1][0] * tip_dx + work->transform_basis[1][1] * tip_dy) +
                        work->transform_basis[1][2] * direction_z;
                    terminal_axis_tail[1] =
                        (work->transform_basis[2][0] * tip_dx + work->transform_basis[2][1] * tip_dy) +
                        work->transform_basis[2][2] * direction_z;
                }
                x1_alignXAxis(cp, basis_frame);
                x1_MATRIX_transpose3(basis_frame);
                x1_CUR_MATRIX_Set(work->transform_basis);
                x1_CUR_MATRIX_4s3(basis_frame);
                x1_CUR_MATRIX_Get((work->matrix_buffer + (work->chain_base_index + index))->elements);
                x1_CUR_MATRIX_Txyz4s(&jntChainAt(work, index + 1)->translation);
                x1_CUR_MATRIX_Get((work->matrix_buffer + work->current_index)->elements);
            }
        }
        break;
    }
    case 5:
        x1_CUR_MATRIX_Set((work->matrix_buffer + channel->matrix_index)->elements);
        x1_get_fcvpack(&work->channel_translation.x, &translation->x, work, value_mask, frame);
        value_mask >>= 3;
        x1_get_fcvpack(&work->channel_rotation.x, rotate, work, value_mask, frame);
        x1_get_fcvpack_fix(&work->channel_scale.x, 1.0f, work, value_mask >> 3, frame);
        x1_CUR_MATRIX_Txyz4s(&work->channel_translation);
        x1_CUR_MATRIX_Rzyx4s((const int *)&work->channel_rotation);
        x1_CUR_MATRIX_Sxyz4s(&work->channel_scale);
        x1_CUR_MATRIX_Get((work->matrix_buffer + work->current_index)->elements);
        break;
    case 6: break;
    }
    /* Inherited channels snap this matrix's translation onto its parent and keep the offset in root_correction. */
    if (has_fcv != 0) {
        x1_xglMatrixUnit(work->root_correction);
        value_mask = work->channel_index;
        if ((value_mask & 7) == 0) {
            float *dest = work->matrix_buffer[work->current_index].flat;
            float *source = work->matrix_buffer[channel->matrix_index].flat;

            work->root_correction[3][0] = -(dest[12] - source[12]);
            work->root_correction[3][1] = -(dest[13] - source[13]);
            work->root_correction[3][2] = -(dest[14] - source[14]);
            dest[12] = source[12];
            dest[13] = source[13];
            dest[14] = source[14];
        }
    }
    work->current_index++;
    return next_channel;
}

/*
 * Matrix-path sampler, a variant of JNT_getVal2 that falls back to the static
 * channel's translation when a pack value is unset.
 */
JntStaticChannel *x1_JNT_getVal_HOGE2(JntWork *work, JntStaticChannel *channel, float frame) {
    Vector4 displacement;
    Vector4 sums;
    float *translate = &channel->translation.x;
    float *rotate = channel->rotate.values;
    FcvPackAttribute *attribute;
    Vector4 *decoded_translation;
    JntStaticChannel *next_channel;
    unsigned int value_mask;
    int index;
    sums.w = 1.0f;
    displacement.w = 1.0f;
    next_channel = channel + 1;
    attribute = x1_FCV2_getPackAttribute(&work->pack.x1_cursor);
    value_mask = attribute->value_mask;
    if ((attribute->channel_flags & JNT_CHANNEL_FLAG_INHERIT) != 0) {
        decoded_translation = &work->channel_translation;
        x1_get_fcvpack(&decoded_translation->x, translate, work, value_mask, frame);
        value_mask >>= 3;
        x1_get_fcvpack(&work->channel_rotation.x, rotate, work, value_mask, frame);
        value_mask >>= 3;
        x1_get_fcvpack_fix(&work->channel_scale.x, 1.0f, work, value_mask, frame);
        x1_get_fcvpack_flag(work, value_mask >> 1, frame);
        value_mask = 0;
        work->root_translation.x = work->channel_translation.x;
        work->root_translation.y = work->channel_translation.y;
        work->root_translation.z = work->channel_translation.z;
        work->root_rotation.x = work->channel_rotation.z;
        work->root_rotation.y = work->channel_rotation.y;
        work->root_rotation.z = work->channel_rotation.x;
        work->root_scale.x = work->channel_scale.x;
        work->root_scale.y = work->channel_scale.y;
        work->root_scale.z = work->channel_scale.z;
    }
    switch (channel->type) {
    case 0:
    case 6: break;
    case 1: {
        JntRotationLimitHeader *limit;
        int limit_offset;
        int *slot_count;
        int slot;
        int link;

        x1_CUR_MATRIX_Set((work->matrix_buffer + channel->matrix_index)->elements);
        work->channel_translation.w = 1.0f;
        work->channel_scale.w = 1.0f;
        for (index = 0; index < 3; index++) {
            if ((value_mask & (1 << index)) != 0) {
                (&work->channel_translation.x)[index] = x1_FCV2_getPackValue(&work->pack, frame);
            }
        }
        value_mask >>= 3;
        for (index = 0; index < 3; index++) {
            if ((value_mask & (1 << index)) != 0) {
                (&work->channel_rotation.x)[index] = x1_FCV2_getPackValue(&work->pack, frame);
            }
        }
        value_mask >>= 3;
        for (index = 0; index < 3; index++) {
            if ((value_mask & (1 << index)) != 0) {
                (&work->channel_scale.x)[index] = x1_FCV2_getPackValue(&work->pack, frame);
            }
        }
        if ((attribute->channel_flags & JNT_KEY_LINK_MASK) != 0) {
            if (attribute->channel_flags & JNT_KEY_LINK_TRANSLATION) {
                link = attribute->translation_index;
                if (link < work->current_index) {
                    x1_CUR_MATRIX_SetT((const Vector4 *)(work->matrix_buffer + link)->elements[3]);
                }
            } else {
                x1_CUR_MATRIX_Txyz4s(&work->channel_translation);
            }
            if (attribute->channel_flags & JNT_KEY_LINK_ROTATION) {
                link = attribute->rotation_index;
                if (link < work->current_index) {
                    x1_CUR_MATRIX_SetR((work->matrix_buffer + link)->elements);
                }
            } else {
                x1_CUR_MATRIX_Rzyx4s((const int *)&work->channel_rotation);
                x1_CUR_MATRIX_Sxyz4s(&work->channel_scale);
            }
        } else {
            x1_CUR_MATRIX_Txyz4s(&work->channel_translation);
            x1_CUR_MATRIX_Rzyx4s((const int *)&work->channel_rotation);
            x1_CUR_MATRIX_Sxyz4s(&work->channel_scale);
        }
        limit_offset = channel->rotation_limits_offset;
        if (limit_offset != 0) {
            limit = (JntRotationLimitHeader *)((unsigned char *)channel + limit_offset);
            if (limit->deferred_offset != 0) {
                slot_count = &work->producer->deferred_count;
                slot = (*slot_count)++;
                work->producer->deferred_limits[slot] =
                    (struct ActorShapeBinding *)((unsigned char *)limit + limit->deferred_offset);
                if (attribute->channel_flags & JNT_KEY_LINK_TRANSLATION) {
                    if (attribute->translation_index < work->current_index) {
                        x1_CUR_MATRIX_SetT(&work->channel_translation);
                    }
                } else {
                    x1_CUR_MATRIX_SetT(&work->channel_translation);
                }
            }
        }
        x1_CUR_MATRIX_Get((work->matrix_buffer + work->current_index)->elements);
        break;
    }
    case 3: {
        decoded_translation = &work->channel_translation;
        x1_CUR_MATRIX_Set((work->matrix_buffer + channel->matrix_index)->elements);
        work->chain_base_index = (short)work->current_index;
        for (index = 0; index < 3; index++) {
            if ((value_mask & (1 << index)) != 0) {
                (&decoded_translation->x)[index] = x1_FCV2_getPackValue(&work->pack, frame);
                {
                    const float *fallback_sample = translate;

                    fallback_sample += index;
                    (&decoded_translation->x)[index] = *fallback_sample;
                }
            } else {
                (&decoded_translation->x)[index] = 0.0f;
            }
        }
        x1_get_fcvpack_fix(&work->channel_rotation.x, 0.0f, work, value_mask >> 3, frame);
        x1_CUR_MATRIX_Txyz4s(decoded_translation);
        x1_CUR_MATRIX_Rzyx4s((const int *)&work->channel_rotation);
        x1_CUR_MATRIX_Get((float (*)[4])work->transform_basis);
        x1_CUR_MATRIX_Get((work->matrix_buffer + work->current_index)->elements);
        {
            Vector4 *root_translation = &jntChainAt(work, 0)->translation;

            *root_translation = *(Vector4 *)work->transform_basis[3];
            work->matrix_index = 1;
            root_translation->w = 1.0f;
        }
        break;
    }
    case 2: {
        JntChainSlot *slot;
        float *rotation;
        JntRotationLimitHeader *limit;
        JntRotationLimits *bounds;
        float *upper;
        unsigned short limit_count;
        unsigned short mask;
        int limit_offset;

        slot = jntChainAt(work, work->matrix_index);
        rotation = &slot->rotation.x;
        value_mask >>= 3;
        x1_get_fcvpack_fix(rotation, 0.0f, work, value_mask, frame);
        x1_get_fcvpack_fix(&slot->scale.x, 0.0f, work, value_mask >> 3, frame);
        limit_offset = channel->rotation_limits_offset;
        if (limit_offset != 0) {
            limit = (JntRotationLimitHeader *)((unsigned char *)channel + limit_offset);
            limit_count = limit->values_offset;
            if (limit_count != 0) {
                bounds = (JntRotationLimits *)((unsigned char *)limit + limit_count);
                upper = bounds->minimum;
                mask = bounds->flags;
                for (index = 0; index < 3; index++) {
                    if (((mask >> index) & 1) && rotation[index] < upper[index]) {
                        rotation[index] = upper[index];
                    }
                }
                upper = bounds->maximum;
                mask >>= 3;
                for (index = 0; index < 3; index++) {
                    if (((mask >> index) & 1) && rotation[index] > upper[index]) {
                        rotation[index] = upper[index];
                    }
                }
            }
        }
        {
            Vector4 *slot_translation = &slot->translation;

            __builtin_memcpy(slot_translation, translate, sizeof(*slot_translation));
            slot_translation->w = 1.0f;
        }
        slot->attribute = attribute;
        slot->scale.w = 1.0f;
        if (channel->translation_direction >= 0.0f) {
            slot->translation.x = -translate[0];
        }
        work->matrix_index++;
        break;
    }
    case 4: {
        float root_len;
        Matrix4 basis_frame;
        Vector4 axis_a;
        Vector4 mid_b;
        float *source;
        int computed = 0;
        float dz;
        float a_abs;
        if ((attribute->channel_flags & JNT_KEY_LINK_MASK) != 0 &&
            (attribute->channel_flags & JNT_KEY_LINK_TRANSLATION) != 0 &&
            attribute->translation_index < work->current_index) {
            float p0;
            float p1;
            float p2;

            computed = 1;
            source = (work->matrix_buffer + attribute->translation_index)->elements[3];
            p0 = source[0];
            sums.x = p0;
            p1 = source[1];
            sums.y = p1;
            p2 = source[2];
            sums.z = p2;
            sums.x = ((p0 * work->root_correction[0][0] + p1 * work->root_correction[1][0]) +
                      p2 * work->root_correction[2][0]) +
                     work->root_correction[3][0];
            sums.y = ((p0 * work->root_correction[0][1] + p1 * work->root_correction[1][1]) +
                      p2 * work->root_correction[2][1]) +
                     work->root_correction[3][1];
            sums.z = ((p0 * work->root_correction[0][2] + p1 * work->root_correction[1][2]) +
                      p2 * work->root_correction[2][2]) +
                     work->root_correction[3][2];
        }
        if (!computed) {
            JntChainSlot *slot;
            Vector4 *slot_translation;

            x1_CUR_MATRIX_Set(work->transform_basis);
            for (index = 1; index <= work->matrix_index - 1; index++) {
                FcvPackAttribute *slot_attribute;

                slot = jntChainAt(work, index);
                slot->translation.x = __builtin_fabsf(slot->translation.x);
                slot->translation.w = 1.0f;
                slot_attribute = slot->attribute;
                if ((slot_attribute->channel_flags & JNT_KEY_LINK_ROTATION) != 0) {
                    int rotation_index = slot_attribute->rotation_index;

                    if (rotation_index < work->current_index) {
                        JntMatrix *rotation_matrix = work->matrix_buffer + rotation_index;

                        x1_CUR_MATRIX_Txyz4s(&slot->translation);
                        x1_CUR_MATRIX_SetR(rotation_matrix->elements);
                        x1_CUR_MATRIX_Get((work->matrix_buffer + (work->chain_base_index + index))->elements);
                    }
                } else {
                    slot->translation.x = __builtin_fabsf(slot->translation.x);
                    x1_CUR_MATRIX_Txyz4s(&slot->translation);
                    x1_CUR_MATRIX_Rzyx4s((const int *)&slot->rotation);
                    x1_CUR_MATRIX_Sxyz4s(&slot->scale);
                    x1_CUR_MATRIX_Get((work->matrix_buffer + (work->chain_base_index + index))->elements);
                }
            }
            slot_translation = &jntChainAt(work, index)->translation;
            slot_translation->x = translate[0];
            slot_translation->y = translate[1];
            slot_translation->z = translate[2];
            x1_CUR_MATRIX_Txyz4s(slot_translation);
            x1_CUR_MATRIX_Get((work->matrix_buffer + work->current_index)->elements);
        } else {
            JntChainSlot *slot = jntChainAt(work, work->matrix_index);

            Vector4 *slot_translation = &slot->translation;
            unsigned short chain_count = ++work->matrix_index;

            *slot_translation = *(Vector4 *)translate;
            slot_translation->w = 1.0f;
            if (chain_count == 4) {
                float lane_x;
                float lane_y;
                float lane_z;

                axis_a.x = sums.x - jntChainAt(work, 0)->translation.x;
                axis_a.y = sums.y - jntChainAt(work, 0)->translation.y;
                axis_a.z = sums.z - jntChainAt(work, 0)->translation.z;
                lane_x = axis_a.x;
                lane_y = axis_a.y;
                lane_z = axis_a.z;
                axis_a.x = (work->transform_basis[0][0] * lane_x + work->transform_basis[0][1] * lane_y) +
                           work->transform_basis[0][2] * lane_z;
                axis_a.y = (work->transform_basis[1][0] * lane_x + work->transform_basis[1][1] * lane_y) +
                           work->transform_basis[1][2] * lane_z;
                axis_a.z = (work->transform_basis[2][0] * lane_x + work->transform_basis[2][1] * lane_y) +
                           work->transform_basis[2][2] * lane_z;
                root_len = (axis_a.x * axis_a.x + axis_a.y * axis_a.y) + axis_a.z * axis_a.z;
                x1_alignXAxis(&axis_a, basis_frame);
                x1_MATRIX_transpose3(basis_frame);
                x1_CUR_MATRIX_Set(work->transform_basis);
                x1_CUR_MATRIX_4s3(basis_frame);
                x1_CUR_MATRIX_Get(work->transform_basis);
                if ((jntChainAt(work, 1)->attribute->channel_flags & JNT_KEY_LINK_PIVOT) != 0) {
                    float *pivot;
                    float len;
                    float angle;
                    float pivot_x;
                    float pivot_y;
                    float pivot_z;

                    pivot = (work->matrix_buffer + jntChainAt(work, 1)->attribute->pivot_index)->elements[3];
                    pivot[3] = 1.0f;
                    axis_a.x = pivot[0] - work->transform_basis[3][0];
                    axis_a.y = pivot[1] - work->transform_basis[3][1];
                    axis_a.z = pivot[2] - work->transform_basis[3][2];
                    pivot_x = axis_a.x;
                    pivot_y = axis_a.y;
                    pivot_z = axis_a.z;
                    axis_a.x = (work->transform_basis[0][0] * pivot_x + work->transform_basis[0][1] * pivot_y) +
                               work->transform_basis[0][2] * pivot_z;
                    axis_a.y = (work->transform_basis[1][0] * pivot_x + work->transform_basis[1][1] * pivot_y) +
                               work->transform_basis[1][2] * pivot_z;
                    axis_a.z = (work->transform_basis[2][0] * pivot_x + work->transform_basis[2][1] * pivot_y) +
                               work->transform_basis[2][2] * pivot_z;
                    lane_z = axis_a.y * axis_a.y + axis_a.z * axis_a.z;
                    len = zgs_console_sqrt(lane_z);
                    zgs_console_sqrt(axis_a.x * axis_a.x + axis_a.y * axis_a.z + axis_a.z * axis_a.z);
                    angle = -x1_xglAtan2(zgs_console_div(-axis_a.z, len), zgs_console_div(axis_a.y, len));
                    x1_CUR_MATRIX_Set(work->transform_basis);
                    x1_CUR_MATRIX_Rx4s((const int *)&angle);
                    x1_CUR_MATRIX_Sxyz4s(&jntChainAt(work, 1)->scale);
                    x1_CUR_MATRIX_Get(work->transform_basis);
                } else {
                    x1_CUR_MATRIX_Rx4s((const int *)&jntChainAt(work, 1)->rotation.z);
                    x1_CUR_MATRIX_Sxyz4s(&jntChainAt(work, 1)->scale);
                    x1_CUR_MATRIX_Get(work->transform_basis);
                }
                {
                    float lane_x;
                    float lane_y;
                    float a_ref;
                    float cosine;
                    float diff;
                    float sine;
                    float yv;
                    float ang;
                    Vector4 *upper_joint = &jntChainAt(work, 2)->translation;
                    Vector4 *lower_joint = &jntChainAt(work, 3)->translation;

                    root_len = zgs_console_sqrt(root_len);
                    a_ref = upper_joint->x;
                    if (a_ref >= 0.0f) {
                        diff = a_ref * a_ref - lower_joint->x * lower_joint->x;
                        cosine = zgs_console_div(root_len * root_len + diff, 2.0f * a_ref * root_len);
                        sine = zgs_console_sqrt(1.0f - cosine * cosine);
                        yv = sine;
                    } else {
                        a_abs = __builtin_fabsf(a_ref);
                        upper_joint->x = a_abs;
                        diff = a_abs * a_abs - lower_joint->x * lower_joint->x;
                        cosine = zgs_console_div(root_len * root_len + diff, (a_abs + a_abs) * root_len);
                        sine = zgs_console_sqrt(1.0f - cosine * cosine);
                        yv = -sine;
                    }
                    if (1.0f < cosine) {
                        cosine = 1.0f;
                        yv = 0.0f;
                    } else if (cosine < -1.0f) {
                        cosine = -1.0f;
                        yv = 0.0f;
                    }
                    ang = x1_xglAtan2(yv, cosine);
                    x1_CUR_MATRIX_Set(work->transform_basis);
                    x1_CUR_MATRIX_Rz4s((const int *)&ang);
                    x1_CUR_MATRIX_Get((work->matrix_buffer + work->chain_base_index + 1)->elements);
                    x1_CUR_MATRIX_Txyz4s(&jntChainAt(work, 2)->translation);
                    x1_CUR_MATRIX_Get(work->transform_basis);
                    x1_CUR_MATRIX_Get(work->interpolation_root.elements);
                    __builtin_memcpy(&mid_b, work->interpolation_root.elements[3], sizeof(mid_b));
                    mid_b.w = 1.0f;
                    lane_x = sums.x - mid_b.x;
                    lane_y = sums.y - mid_b.y;
                    lane_z = sums.z - mid_b.z;
                    axis_a.w = 1.0f;
                    axis_a.x = (work->transform_basis[0][0] * lane_x + work->transform_basis[0][1] * lane_y) +
                               work->transform_basis[0][2] * lane_z;
                    axis_a.y = (work->transform_basis[1][0] * lane_x + work->transform_basis[1][1] * lane_y) +
                               work->transform_basis[1][2] * lane_z;
                    axis_a.z = (work->transform_basis[2][0] * lane_x + work->transform_basis[2][1] * lane_y) +
                               work->transform_basis[2][2] * lane_z;
                    root_len = (axis_a.x * axis_a.x + axis_a.y * axis_a.y) + axis_a.z * axis_a.z;
                    x1_alignXAxis(&axis_a, basis_frame);
                    x1_MATRIX_transpose3(basis_frame);
                    x1_CUR_MATRIX_Set(work->transform_basis);
                    x1_CUR_MATRIX_4s3(basis_frame);
                    x1_CUR_MATRIX_Get((work->matrix_buffer + work->chain_base_index + 2)->elements);
                    x1_CUR_MATRIX_Txyz4s(&jntChainAt(work, 3)->translation);
                    x1_CUR_MATRIX_Get((work->matrix_buffer + work->current_index)->elements);
                }
            } else if (chain_count == 3) {
                float dx;
                float dy;

                dx = sums.x - jntChainAt(work, 0)->translation.x;
                dy = sums.y - jntChainAt(work, 0)->translation.y;
                dz = sums.z - jntChainAt(work, 0)->translation.z;

                mid_b.x = work->transform_basis[0][0] * dx + work->transform_basis[0][1] * dy +
                          work->transform_basis[0][2] * dz;
                mid_b.y = work->transform_basis[1][0] * dx + work->transform_basis[1][1] * dy +
                          work->transform_basis[1][2] * dz;
                mid_b.z = work->transform_basis[2][0] * dx + work->transform_basis[2][1] * dy +
                          work->transform_basis[2][2] * dz;
                root_len = (mid_b.x * mid_b.x + mid_b.y * mid_b.y) + mid_b.z * mid_b.z;
                x1_alignXAxis(&mid_b, basis_frame);
                x1_MATRIX_transpose3(basis_frame);
                x1_CUR_MATRIX_Set(work->transform_basis);
                x1_CUR_MATRIX_4s3(basis_frame);
                x1_CUR_MATRIX_Rx4s((const int *)&jntChainAt(work, 1)->rotation.z);
                x1_CUR_MATRIX_Sxyz4s(&jntChainAt(work, 1)->scale);
                x1_CUR_MATRIX_Get((work->matrix_buffer + work->chain_base_index + 1)->elements);
                x1_CUR_MATRIX_Txyz4s(&jntChainAt(work, 2)->translation);
                x1_CUR_MATRIX_Get((work->matrix_buffer + work->chain_base_index + 2)->elements);
            }
        }
        break;
    }
    case 5:
        x1_CUR_MATRIX_Set((work->matrix_buffer + channel->matrix_index)->elements);
        x1_get_fcvpack(&work->channel_translation.x, translate, work, value_mask, frame);
        value_mask >>= 3;
        x1_get_fcvpack(&work->channel_rotation.x, rotate, work, value_mask, frame);
        x1_get_fcvpack_fix(&work->channel_scale.x, 1.0f, work, value_mask >> 3, frame);
        x1_CUR_MATRIX_Txyz4s(&work->channel_translation);
        x1_CUR_MATRIX_Rzyx4s((const int *)&work->channel_rotation);
        x1_CUR_MATRIX_Sxyz4s(&work->channel_scale);
        x1_CUR_MATRIX_Get((work->matrix_buffer + work->current_index)->elements);
        break;
    }
    /* Inherited channels rescale this matrix's y translation from the previous channel, then take the parent's
     * translation. */
    if ((attribute->channel_flags & JNT_CHANNEL_FLAG_INHERIT) != 0) {
        JntMatrix *matrices;
        float (*dest)[4];
        float (*previous)[4];
        JntStaticChannel *previous_channel;

        x1_xglMatrixUnit(work->root_correction);
        value_mask = work->channel_index;
        matrices = work->matrix_buffer;
        dest = (matrices + work->current_index)->elements;
        previous = (matrices + work->current_index - 1)->elements;
        previous_channel = work->channels + work->current_index - 1;
        dest[3][1] = dest[3][1] * ((previous_channel->translation.y + matrices[0].elements[3][1]) *
                                   zgs_console_div(1.0f, previous[3][1]));
        if ((value_mask & 7) == 0) {
            float (*source)[4] = matrices[channel->matrix_index].elements;
            float previous_channel_y;
            float previous_matrix_y;

            work->root_correction[3][0] = -(dest[3][0] - source[3][0]);
            work->root_correction[3][1] = -(dest[3][1] - source[3][1]);
            work->root_correction[3][2] = -(dest[3][2] - source[3][2]);
            previous_channel_y = previous_channel->translation.y;
            previous_matrix_y = previous[3][1];
            dest[3][0] = source[3][0];
            dest[3][1] = source[3][1] * (previous_matrix_y * zgs_console_div(1.0f, previous_channel_y));
            dest[3][2] = source[3][2];
        }
    }
    work->current_index++;
    return next_channel;
}

/*
 * Blends the translation row of matrix toward other_matrix by blend. The
 * basis rows are kept from matrix, with their w lanes set to 1.
 *
 * The original computed the translation in a vector register that it wrote only on x, y and
 * z and then stored whole, so lane w of the translation row received whatever that register
 * last held. On every path that reaches here the last writer is a routine of the matrix
 * stack run for the frame before the motion update (the camera's view volume, or the
 * player's rotation about X), and the lane it left is lane w of the first row of an affine
 * matrix: zero. That zero is stored explicitly. The original's zero carried the sign of that
 * row's lane w (negative zero for some headings of the player), the port stores +0.
 */
static void liner_interpolate(JntMatrix *matrix, const JntMatrix *other_matrix, float blend) {
    Vector4 translation = zgs_vec_row(matrix->elements, 3);
    Vector4 other_translation = zgs_vec_row(other_matrix->elements, 3);
    Vector4 difference = zgs_vec_sub_xyz(translation, other_translation);
    Vector4 blended = zgs_vec_add_xyz(zgs_vec_scale_xyz(difference, blend), other_translation);

    matrix->elements[0][3] = 1.0f;
    matrix->elements[1][3] = 1.0f;
    matrix->elements[2][3] = 1.0f;
    zgs_vec_set_row(matrix->elements, 3, zgs_vec_with_w(blended, 0.0f));
}

static inline void jntCopyTranslation(float destination[3], const float translation[3]) {
    destination[0] = translation[0];
    destination[1] = translation[1];
    destination[2] = translation[2];
}

/* Blends the current matrix with the interpolation matrix for the channel type, then advances the element index. */
JntStaticChannel *x1_JNT_interpolate(JntWork *work, JntStaticChannel *channel) {
    JntMatrix result_matrix;
    Vector4 left_quaternion;
    Vector4 right_quaternion;
    Vector4 result_quaternion;
    JntStaticChannel *next_channel = channel + 1;
    float left_weight = 1.0f - work->interpolation;
    float right_weight = work->interpolation;

    switch (channel->type) {
    case 0:
    case 1:
        liner_interpolate(&work->matrix_buffer[work->current_index], &work->interp_matrix[work->current_index],
                          work->interpolation);
        break;
    case 3: {
        jntCopyMatrix(&work->interpolation_root, &work->matrix_buffer[channel->matrix_index]);
        x1_MATRIX_translate4s(work->interpolation_root.elements, channel->translation.x, channel->translation.y,
                           channel->translation.z);
        {
            jntCopyMatrix(&work->matrix_buffer[work->current_index], &work->interpolation_root);
            jntCopyTranslation(work->matrix_buffer[work->current_index + 1].elements[3],
                               work->matrix_buffer[work->current_index].elements[3]);
        }
        break;
    }
    case 4: {
        if (channel->interpolation_flags != 0) {
            x1_xglMatrix2Quaternion((float *)&left_quaternion, &work->interp_matrix[work->current_index]);
            x1_xglMatrix2Quaternion((float *)&right_quaternion, &work->matrix_buffer[work->current_index]);
            x1_xglQuaternionInterpolateLinear(&result_quaternion, &left_quaternion, &right_quaternion, left_weight,
                                           right_weight);
            x1_xglQuaternion2Matrix(result_matrix.elements, &result_quaternion);
            result_matrix.elements[0][3] = result_matrix.elements[1][3] = result_matrix.elements[2][3] =
                result_matrix.elements[3][3] = 1.0f;
            jntCopyTranslation(result_matrix.elements[3], work->matrix_buffer[work->current_index].elements[3]);
            jntCopyMatrix(&work->matrix_buffer[work->current_index], &result_matrix);
        }
        break;
    }
    case 2: {
        /* Rotation is interpolated as a quaternion; scale comes from the interpolation basis lengths when flag 0x20000
         * is set. */
        float scale;
        if (work->flags & 0x40000) {
            if ((work->current_index == 0x30) || (work->current_index == 0x24)) {
                left_weight = 0.0f;
                right_weight = 1.0f;
            }
        }
        x1_xglMatrix2Quaternion((float *)&left_quaternion, &work->interp_matrix[work->current_index]);
        x1_xglMatrix2Quaternion((float *)&right_quaternion, &work->matrix_buffer[work->current_index]);
        x1_xglQuaternionInterpolateLinear(&result_quaternion, &left_quaternion, &right_quaternion, left_weight,
                                       right_weight);
        x1_xglQuaternion2Matrix(result_matrix.elements, &result_quaternion);
        if (work->flags & 0x20000) {
            scale = 0.0f;
            x1_xglVectorLength(&scale, (const Vector4 *)&work->interp_matrix[work->current_index].elements[0][0]);
            result_matrix.elements[0][3] = scale;
            x1_xglVectorLength(&scale, (const Vector4 *)&work->interp_matrix[work->current_index].elements[1][0]);
            result_matrix.elements[1][3] = scale;
            x1_xglVectorLength(&scale, (const Vector4 *)&work->interp_matrix[work->current_index].elements[2][0]);
            result_matrix.elements[2][3] = scale;
            result_matrix.elements[3][3] = 1.0f;
        } else {
            result_matrix.elements[0][3] = result_matrix.elements[1][3] = result_matrix.elements[2][3] =
                result_matrix.elements[3][3] = 1.0f;
        }
        jntCopyMatrixRow(result_matrix.elements[3], work->matrix_buffer[work->current_index].elements[3]);
        jntCopyMatrix(&work->matrix_buffer[work->current_index], &result_matrix);
        x1_MATRIX_translate4s(result_matrix.elements, next_channel->translation.x, 0.0f, 0.0f);
        jntCopyTranslation(work->matrix_buffer[work->current_index + 1].elements[3], result_matrix.elements[3]);
        break;
    }
    case 5:
    case 6: break;
    }
    work->current_index++;
    return next_channel;
}

void x1_JNT_setFlags(int flags) {
    JntWork *work = &jntWork;
    work->flags = flags;
}

void x1_JNT_setClipR(float clip_radius) {
    JntWork *work = &jntWork;
    work->clip_radius = clip_radius;
}

void x1_JNT_animSetFlags(int anim_flags) {
    JntWork *work = &jntWork;
    work->animation_flags = anim_flags;
}

int x1_JNT_getFlags(void) {
    JntWork *work = &jntWork;
    return work->flags;
}

/* Returns the data after the list's type-4 accessory record, or 0 when there is none. */
void *x1_JNT_getAccessories(JntMoveResource *move) {
    unsigned int accumulated = 4;
    JntAccessoryRecord *record;
    int *chunk_size;

    if (move == 0) {
        return 0;
    }
    chunk_size = &move->accessory_size;
    record = (JntAccessoryRecord *)(move + 1);
    for (;;) {
        if (record->type == 4) {
            return record + 1;
        }
        if (record->type == 0) {
            break;
        }
        {
            unsigned int size = record->size;
            accumulated += size;
            record = (JntAccessoryRecord *)((unsigned char *)record + size);
            if (accumulated >= (unsigned int)*chunk_size) {
                break;
            }
        }
    }
    return 0;
}

/*
 * Walks an attribute buffer: a type-5 record sets the current value tag, and
 * a type-1 record sets the attribute key and its 8-character name.
 */
void x1_JNT_readAttribute(void *work_address, void *attribute_buffer) {
    typedef struct JntAttributeRecord {
        unsigned short size;
        unsigned short type;
        union {
            char text[8];
            unsigned char bytes[8];
            unsigned int words[2];
            JntChannelTag tag;
        } value;
    } JntAttributeRecord;
    typedef struct JntAttributeHeader {
        unsigned int byte_size;
    } JntAttributeHeader;
    JntWork *workspace = work_address;
    JntAttributeHeader *attributes = attribute_buffer;
    JntAttributeRecord *record = (JntAttributeRecord *)(attributes + 1);
    unsigned int offset = sizeof(*attributes);

    workspace->current_value = x1_dummyCntFree;
    workspace->attribute_name = x1_dummyName;
    x1_dummyName[0] = 0;

    for (;;) {
        switch (record->type) {
        case 5: workspace->current_value = &record->value.tag; break;
        case 1: {
            const unsigned int *value_words = record->value.words;

            workspace->attribute_key = value_words[0] * 31 + value_words[1];
            strncpy(workspace->attribute_name, record->value.text, 8);
            workspace->attribute_name[8] = 0;
        } break;
        }
        if (record->type == 0) {
            return;
        }
        {
            unsigned short record_size = record->size;

            offset += record_size;
            record = (JntAttributeRecord *)((unsigned char *)record + record_size);
        }
        if (offset >= attributes->byte_size) {
            return;
        }
    }
}

void x1_JNT_setMatrix(JntMatrixBuffer matrix_buffer) {
    JntWork *work = &jntWork;
    work->matrix_buffer = matrix_buffer;
    work->matrix_select = 0;
}

void x1_JNT_setMatrix2(JntMatrixBuffer matrix_buffer, JntMatrixSelect matrix_select) {
    JntWork *work = &jntWork;
    work->matrix_buffer = matrix_buffer;
    work->matrix_select = matrix_select;
}

void x1_JNT_setInterpMatrix(JntMatrixBuffer matrix_buffer, float interpolation) {
    JntWork *work = &jntWork;
    work->interp_matrix = matrix_buffer;
    work->interpolation = interpolation;
}

void x1_JNT_setCurve(void *static_value_records, void *value_records) {
    JntWork *work = &jntWork;
    work->static_value_records = static_value_records;
    work->value_records = value_records;
}

/*
 * Applies one channel to the model matrix tables: type 5 copies the current
 * matrix, type 2 multiplies it by the model matrix into the combined table.
 * Returns the next channel.
 */
JntStaticChannel *x1_JNT_setMDLMatrix(JntWork *work, JntStaticChannel *channel) {
    JntModelMatrixResource *model = work->model;
    JntStaticChannel *next_channel = channel + 1;

    if (model == 0) {
        return next_channel;
    }
    switch (channel->type) {
    case 0:
    case 1:
    case 3:
    case 4: break;
    case 5:
        x1_MATRIX_convert4(work->matrix_buffer[work->current_index].elements,
                        work->matrix_buffer[work->current_index].elements);
        {
            unsigned short matrix_index = work->matrix_index;
            int current_index = work->current_index;
            unsigned char *matrices = (unsigned char *)model + model->matrices_offset;
            JntMatrix *destination = jntMatrixAt(matrices, matrix_index);
            JntMatrix *source = jntMatrixAt(work->matrix_buffer, current_index);

            jntCopyMatrix(destination, source);
        }
        work->matrix_index++;
        break;
    case 2:
        x1_MATRIX_convert4(work->matrix_buffer[work->current_index].elements,
                        work->matrix_buffer[work->current_index].elements);
        x1_xglMatrixMul(
            (float (*)[4])((unsigned char *)model + model->combined_matrices_offset + (work->matrix_index << 6)),
            work->matrix_buffer[work->current_index].elements,
            (float (*)[4])((unsigned char *)model + model->model_matrices_offset + (work->matrix_index << 6)));
        work->matrix_index++;
        break;
    case 6: work->matrix_index++; break;
    }
    work->current_index++;
    return next_channel;
}

/* Runs JNT_setMDLMatrix over the channels in two passes: up to the hair-id primary and secondary counts, then up to the
 * channel limit. */
void x1_JNT_setModelMatrix(void) {
    JntWork *work = &jntWork;
    JntStaticChannel *channel;
    int first_channel_count;
    int channel_limit;

    if (work->channels != 0) {
        channel = work->channels;
        work->current_index = 0;
        first_channel_count = work->hair_id_source->primary_id + work->hair_id_source->secondary_id;
        work->matrix_index = 0;
        if (first_channel_count != 0) {
            do {
                channel = x1_JNT_setMDLMatrix(work, channel);
            } while (work->current_index < first_channel_count);
        }

        channel_limit = work->hair_id_source->channel_limit;
        work->matrix_index = 0;
        while (work->current_index < channel_limit) {
            channel = x1_JNT_setMDLMatrix(work, channel);
        }
    }
}

/*
 * Same as x1_JNT_setMDLMatrix, for a matrix buffer whose type 2 and type 5
 * joints were already converted in place by x1_JNT_setModelMatrix: re-uploads
 * the matrices to the shared model without running the destructive
 * x1_MATRIX_convert4 a second time.
 */
static JntStaticChannel *jntApplyMDLMatrix(JntWork *work, JntStaticChannel *channel) {
    JntModelMatrixResource *model = work->model;
    JntStaticChannel *next_channel = channel + 1;

    if (model == 0) {
        return next_channel;
    }
    switch (channel->type) {
    case 0:
    case 1:
    case 3:
    case 4: break;
    case 5:
        {
            unsigned short matrix_index = work->matrix_index;
            int current_index = work->current_index;
            unsigned char *matrices = (unsigned char *)model + model->matrices_offset;
            JntMatrix *destination = jntMatrixAt(matrices, matrix_index);
            JntMatrix *source = jntMatrixAt(work->matrix_buffer, current_index);

            jntCopyMatrix(destination, source);
        }
        work->matrix_index++;
        break;
    case 2:
        x1_xglMatrixMul(
            (float (*)[4])((unsigned char *)model + model->combined_matrices_offset + (work->matrix_index << 6)),
            work->matrix_buffer[work->current_index].elements,
            (float (*)[4])((unsigned char *)model + model->model_matrices_offset + (work->matrix_index << 6)));
        work->matrix_index++;
        break;
    case 6: work->matrix_index++; break;
    }
    work->current_index++;
    return next_channel;
}

/* Re-applies an already-converted pose buffer to the model matrix tables. */
void x1_JNT_applyModelMatrix(void) {
    JntWork *work = &jntWork;
    JntStaticChannel *channel;
    int first_channel_count;
    int channel_limit;

    if (work->channels != 0 && work->model != 0 && work->matrix_buffer != 0 && work->hair_id_source != 0) {
        channel = work->channels;
        work->current_index = 0;
        first_channel_count = work->hair_id_source->primary_id + work->hair_id_source->secondary_id;
        work->matrix_index = 0;
        if (first_channel_count != 0) {
            do {
                channel = jntApplyMDLMatrix(work, channel);
            } while (work->current_index < first_channel_count);
        }

        channel_limit = work->hair_id_source->channel_limit;
        work->matrix_index = 0;
        while (work->current_index < channel_limit) {
            channel = jntApplyMDLMatrix(work, channel);
        }
    }
}

/*
 * Scans the move elements from the first one and returns one less than the
 * index of the first element whose type is not 1, or 0 when none is found.
 */
int x1_JNT_getMoveElement(void *move) {
    JntMoveElementHeader *header = move;
    int *element_offset = &header->element_offset;
    unsigned short element_count = header->element_count;
    JntMoveElement *element;
    int element_index = 0;

    element = (JntMoveElement *)((unsigned char *)element_offset + *element_offset);
    if (element_count != 0) {
        for (;;) {
            unsigned short type = element->type;
            int return_index;

            element++;
            return_index = element_index - 1;
            element_index++;
            if (type != 1) {
                return return_index;
            }
            if (element_index >= element_count) {
                break;
            }
        }
    }

    return 0;
}

void *x1_JNT_getRootElement(void *joint) {
    JntElementHeader *header = joint;
    int *root_element_offset = &header->root_element_offset;
    return (unsigned char *)root_element_offset + *root_element_offset;
}

/*
 * Every joint file of the disc starts with the word "JNT" and a zero byte. A battle whose
 * enemy model pack is larger than its model area (games/x1/ORIGINAL_DEFECTS.txt D1, battle
 * 0.5: boss_018) has its joint file overwritten by the next enemy's model file, which the
 * original then walked as a joint: its counts and its attribute size came from that model's
 * bytes, and the channel table lay a gigabyte past the file, outside the console's memory.
 * The port reads such a resource as a joint of no channels (the static record below, whose
 * channels start at its attribute word as in a version 1 file), so every walk of it ends at
 * once and the actor keeps the joint matrices it had. Reported once.
 */
#define JNT_FILE_MAGIC 0x00544E4Au /* "JNT" and a zero byte, read as a little-endian word */

static struct {
    JntHairIdSource header;
    unsigned char spare[64]; /* room for the reads of a walk that start at the attribute word */
} jntEmptyJoint = {{{'J', 'N', 'T', 0}, 1, 0, 0, 0, 0, 0, 0}};

static JntHairIdSource *jntCheckJoint(JntHairIdSource *joint) {
    static int reported;
    unsigned int magic;

    if (joint == 0) {
        return 0;
    }
    __builtin_memcpy(&magic, joint->unmodeled_00, sizeof(magic));
    if (magic == JNT_FILE_MAGIC) {
        return joint;
    }
    if (!reported) {
        reported = 1;
        X1_ORIGINAL_DEFECT(D1, "JNT_setModel: the joint resource is not a joint file (overwritten by another file)");
    }
    return &jntEmptyJoint.header;
}

/*
 * Sets the model and hair-id source and locates the channel table. Version 2
 * and later resources read their attribute header first, and the channels
 * follow at its offset.
 */
void x1_JNT_setModel(void *model, JntHairIdSource *joint) {
    JntWork *work = &jntWork;

    joint = jntCheckJoint(joint);
    work->model = model;
    work->hair_id_source = joint;
    work->attribute_key = 0;
    if (joint == 0) {
        work->channels = 0;
        return;
    }
    if (joint->version >= 2) {
        int *attribute_header = &joint->attribute_size;

        x1_JNT_readAttribute(work, attribute_header);
        work->channels = (JntStaticChannel *)((unsigned char *)attribute_header + *attribute_header);
        return;
    }
    work->channels = (JntStaticChannel *)&joint->attribute_size;
}

/*
 * Starts an FCV pack for channel_index. A null pack sets JNT_WORK_NO_PACK, so
 * the consumers do nothing.
 */
void x1_JNT_setFCurve(void *pack, unsigned int channel_index) {
    JntWork *work = &jntWork;

    work->channel_index = channel_index;
    work->root_translation.w = 1.0f;
    work->flags |= 1;
    work->root_rotation.w = 1.0f;
    work->root_scale.w = 1.0f;
    if (pack == 0) {
        work->flags |= JNT_WORK_NO_PACK;
    } else {
        x1_FCV2_resetPack(&work->pack, pack);
    }
    work->elements = work->element_storage;
}

/*
 * Starts an FCV pack for channel_index and sets the matrix buffer. Unlike
 * JNT_setFCurve, the pack is not checked for null.
 */
void x1_JNT_setFCurve2(void *pack, void *matrix_buffer, unsigned int channel_index) {
    JntWork *work = &jntWork;

    x1_FCV2_resetPack(&work->pack, pack);
    work->matrix_buffer = matrix_buffer;
    work->channel_index = channel_index;
    work->root_translation.w = 1.0f;
    work->flags |= 1;
    work->root_rotation.w = 1.0f;
    work->root_scale.w = 1.0f;
}

/*
 * Copy the root's translation, rotation and scale of the last evaluation to four floats at
 * destination. The original also returned the same 128 bits in a register. No caller used
 * that value.
 */
void x1_JNT_getRootTrans(void *destination) {
    QuadwordCopy(destination, &jntWork.root_translation);
}

void x1_JNT_getRootRotate(void *destination) {
    QuadwordCopy(destination, &jntWork.root_rotation);
}

void x1_JNT_getRootScale(void *destination) {
    QuadwordCopy(destination, &jntWork.root_scale);
}

/* Registers a consumer and its argument under consumer_id, reusing an existing entry with that id. Returns 0. */
int x1_JNT_addConsumer(JntProducer *producer, int consumer_id, JntProductionConsumer consumer, void *argument) {
    int count = producer->count;
    int entry = -1;
    int index;

    for (index = 0; index < count; index++) {
        if (producer->consumer_ids[index] == consumer_id) {
            entry = index;
            break;
        }
    }
    if (entry < 0) {
        entry = count;
        producer->count = entry + 1;
    }
    producer->consumer_ids[entry] = consumer_id;
    producer->consumers[entry] = x1_JNT_registerConsumer(consumer);
    producer->consumer_arguments[entry] = argument;
    return 0;
}

void x1_JNT_initProducer(JntProducer *producer) {
    int i;

    producer->pending_output = 0;
    producer->count = 0;
    producer->accessory_joints = 0;
    producer->move_element_id = -1;
    for (i = 7; i >= 0; i--) {
        producer->consumers[i] = JNT_CONSUMER_NONE;
    }
}

/*
 * Starts one production pass for actor at current_frame. Passes with flag
 * 0x08000000 produce nothing; otherwise the first consumer runs when the
 * producer names a registered one. Returns 0.
 */
int x1_JNT_startProduction(float current_frame, JntProducer *producer, void *x1_actor) {
    JntWork *work = &jntWork;
    Actor *owner = x1_actor;
    JntStaticChannel *channels = work->channels;
    JntProductionConsumer consumer;
    void *consumer_argument;

    work->channel_start_index = 0;
    work->current_index = 0;
    producer->deferred_count = 0;
    work->current_frame = current_frame;
    work->owner = owner;
    work->producer = producer;

    if ((work->animation_flags & 0x08000000) != 0) {
        producer->pending_output = 0;
        return 0;
    }

    if (producer->count > 0) {
        consumer = x1_JNT_consumerAt(producer->consumers[0]);
        consumer_argument = producer->consumer_arguments[0];
        if (consumer != 0) {
            consumer(work, channels, consumer_argument);
            if (owner != 0) {
                owner->previous_joint_matrices = (union Matrix *)work->matrix_buffer;
            }
        }
    }

    producer->pending_output = work->flags;
    return 0;
}

void *x1_JNT_getElement(void *elements, int index) {
    JntElement *element_array = elements;
    return &element_array[index];
}

void *x1_JNT_nextElement(void *element) {
    JntElement *current = element;
    return current + 1;
}

/*
 * Default interrupt consumer. Samples the hair channels from the pack, then
 * from static values once the pack ends, and blends them when flag 2 is set.
 * Returns the next channel, or 0 when there is no channel or pack, or when the
 * pack ends with flag 0x40 set.
 */
void *x1_JNT_defaultConsumer(JntWork *work, JntStaticChannel *channel, void *consumer_argument) {
    JntStaticChannel *x1_cursor;
    unsigned int difference;
    float frame;
    int count;

    if (channel == 0) {
        return 0;
    }
    if (work->flags & JNT_WORK_NO_PACK) {
        return 0;
    }
    work->flags |= 0x18;
    x1_cursor = channel;
    difference = work->pack.attribute_hash - work->attribute_key;
    frame = work->current_frame;
    work->attribute_difference = difference;
    /* Matching attribute keys use JNT_getVal2 over the primary and secondary channels; other keys use JNT_getVal_HOGE2
     * for the primary ones. */
    if (difference == 0) {
        count = work->hair_id_source->primary_id;
        count += work->hair_id_source->secondary_id;
        while (work->current_index < count) {
            x1_cursor = x1_JNT_getVal2(work, x1_cursor, frame);
            if (work->flags & JNT_WORK_PACK_ENDED) {
                break;
            }
        }
        if (work->flags & JNT_WORK_PACK_ENDED) {
            if (work->flags & 0x40) {
                return 0;
            }
            while (work->current_index < count) {
                x1_cursor = x1_JNT_getStaticVal2(work, x1_cursor);
            }
        }
        if (work->flags & 2) {
            work->current_index = 0;
            x1_cursor = channel;
            while (work->current_index < count) {
                x1_cursor = x1_JNT_interpolate(work, x1_cursor);
            }
        }
        count += work->hair_id_source->additional_secondary_count;
        count += work->hair_id_source->additional_primary_count;
        if (work->flags & JNT_WORK_PACK_ENDED) {
            while (work->current_index < count) {
                x1_cursor = x1_JNT_getStaticVal2(work, x1_cursor);
            }
            return x1_cursor;
        }
        while (work->current_index < count) {
            x1_cursor = x1_JNT_getVal2(work, x1_cursor, frame);
            if (work->flags & JNT_WORK_PACK_ENDED) {
                break;
            }
        }
        if (work->flags & JNT_WORK_PACK_ENDED) {
            work->flags &= ~JNT_WORK_PACK_ENDED;
            while (work->current_index < count) {
                x1_cursor = x1_JNT_getStaticVal2(work, x1_cursor);
            }
        }
    } else {
        count = work->hair_id_source->primary_id;
        while (work->current_index < count) {
            x1_cursor = x1_JNT_getVal_HOGE2(work, x1_cursor, frame);
            if (work->flags & JNT_WORK_PACK_ENDED) {
                break;
            }
        }
        if (work->flags & JNT_WORK_PACK_ENDED) {
            while (work->current_index < count) {
                x1_cursor = x1_JNT_getStaticVal2(work, x1_cursor);
            }
        }
        count += work->hair_id_source->secondary_id;
        while (work->current_index < count) {
            x1_cursor = x1_JNT_getStaticVal2(work, x1_cursor);
        }
        if (work->flags & 2) {
            work->current_index = 0;
            x1_cursor = channel;
            while (work->current_index < count) {
                x1_cursor = x1_JNT_interpolate(work, x1_cursor);
            }
        }
        count += work->hair_id_source->additional_secondary_count;
        count += work->hair_id_source->additional_primary_count;
        while (work->current_index < count) {
            x1_cursor = x1_JNT_getStaticVal2(work, x1_cursor);
        }
    }
    return x1_cursor;
}

/* Refreshes the secondary hair channels from their static values. */
void x1_JNT_resetHair(void) {
    JntWork *work = &jntWork;
    JntHairIdSource *source = work->hair_id_source;
    int first = source->primary_id;
    int end;
    JntStaticChannel *channels = work->channels;
    JntStaticChannel *channel = &channels[first];

    work->current_index = first;
    end = first + source->secondary_id;
    if (first < end) {
        do {
            channel = x1_JNT_getStaticVal2(work, channel);
        } while (work->current_index < end);
    }
}

/*
 * Returns the channel count for the current tag: the primary count, plus the
 * secondary count when the tag's word count is 0 (it never is on the disc),
 * plus the tag value for hair-offset tags.
 */
static int JNT_hairID(JntWork *work) {
    JntChannelTag *tag = work->current_value;
    JntHairIdSource *source = work->hair_id_source;
    int id;

    id = source->primary_id;
    if (tag->word_count == 0) {
        id += source->secondary_id;
    }
    if ((tag->tag & JNT_TAG_KIND_MASK) == JNT_TAG_KIND_HAIR_OFFSET) {
        id += tag->tag & JNT_TAG_VALUE_MASK;
    }
    return id;
}

/*
 * Computes the hair channel run for the current hair id, sampling the pack,
 * static values or EXM motion depending on the attribute key and animation
 * flags. Returns the next channel, or 0 when there is no channel or pack.
 */
void *x1_JNT_computeHair(JntWork *work, JntStaticChannel *channel, void *consumer_argument) {
    JntStaticChannel *x1_cursor;
    unsigned int difference;
    float frame;
    int count;

    if (channel == 0) {
        return 0;
    }
    if (work->flags & JNT_WORK_NO_PACK) {
        return 0;
    }
    work->flags |= 0x18;
    x1_cursor = channel;
    difference = work->pack.attribute_hash - work->attribute_key;
    frame = work->current_frame;
    work->attribute_difference = difference;
    if (difference == 0) {
        count = JNT_hairID(work);
        while (work->current_index < count) {
            x1_cursor = x1_JNT_getVal2(work, x1_cursor, frame);
            if (work->flags & JNT_WORK_PACK_ENDED) {
                break;
            }
        }
        if (work->flags & JNT_WORK_PACK_ENDED) {
            while (work->current_index < count) {
                x1_cursor = x1_JNT_getStaticVal2(work, x1_cursor);
            }
        }
        /* Flag 0x80000000 samples the whole hair range from the pack; otherwise static values or EXM motion are used.
         */
        if (work->animation_flags & 0x80000000U) {
            count = work->hair_id_source->primary_id + work->hair_id_source->secondary_id;
            while (work->current_index < count) {
                x1_cursor = x1_JNT_getVal2(work, x1_cursor, frame);
                if (work->flags & JNT_WORK_PACK_ENDED) {
                    break;
                }
            }
        } else {
            count = work->hair_id_source->primary_id + work->hair_id_source->secondary_id;
            if (work->animation_flags & 0x40010000U) {
                while (work->current_index < count) {
                    x1_cursor = x1_JNT_getStaticVal2(work, x1_cursor);
                }
            } else {
                while (work->current_index < count) {
                    x1_cursor = x1_EXM_CalcExMotion(work, x1_cursor);
                }
            }
        }
        if (work->flags & 2) {
            work->current_index = 0;
            x1_cursor = channel;
            while (work->current_index < count) {
                x1_cursor = x1_JNT_interpolate(work, x1_cursor);
            }
        }
        count = work->hair_id_source->channel_limit;
        if (work->flags & JNT_WORK_PACK_ENDED) {
            while (work->current_index < count) {
                x1_cursor = x1_JNT_getStaticVal2(work, x1_cursor);
            }
            return x1_cursor;
        }
        while (work->current_index < count) {
            x1_cursor = x1_JNT_getVal2(work, x1_cursor, frame);
            if (work->flags & JNT_WORK_PACK_ENDED) {
                break;
            }
        }
        if (work->flags & JNT_WORK_PACK_ENDED) {
            work->flags &= ~JNT_WORK_PACK_ENDED;
            while (work->current_index < count) {
                x1_cursor = x1_JNT_getStaticVal2(work, x1_cursor);
            }
        }
    } else {
        count = work->hair_id_source->primary_id;
        while (work->current_index < count) {
            x1_cursor = x1_JNT_getVal_HOGE2(work, x1_cursor, frame);
            if (work->flags & JNT_WORK_PACK_ENDED) {
                break;
            }
        }
        if (work->flags & JNT_WORK_PACK_ENDED) {
            while (work->current_index < count) {
                x1_cursor = x1_JNT_getStaticVal2(work, x1_cursor);
            }
        }
        count = JNT_hairID(work);
        while (work->current_index < count) {
            x1_cursor = x1_JNT_getStaticVal2(work, x1_cursor);
        }
        count = JNT_hairID(work);
        if (work->animation_flags & 0x40010000U) {
            while (work->current_index < count) {
                x1_cursor = x1_JNT_getStaticVal2(work, x1_cursor);
            }
        } else {
            while (work->current_index < count) {
                x1_cursor = x1_EXM_CalcExMotion(work, x1_cursor);
            }
        }
        if (work->flags & 2) {
            work->current_index = 0;
            x1_cursor = channel;
            while (work->current_index < count) {
                x1_cursor = x1_JNT_interpolate(work, x1_cursor);
            }
        }
        count = work->hair_id_source->channel_limit;
        while (work->current_index < count) {
            x1_cursor = x1_JNT_getStaticVal2(work, x1_cursor);
        }
    }
    return x1_cursor;
}

/*
 * Points each element at the channel of every non-filter consumer id, and
 * returns how many were set.
 */
int x1_JNT_setInterrupt(JntWork *work, JntProducer *producer) {
    int count = producer->count;
    int result = 0;
    int channel;

    work->elements[0].interrupt_channel = 0;
    for (channel = 1; channel < count; channel++) {
        int element = producer->consumer_ids[channel];
        if (element != 0 && (element & JNT_CONSUMER_ID_FILTER) == 0) {
            work->elements[element].interrupt_channel = channel;
            result++;
        }
    }

    return result;
}

/*
 * Returns the first filter consumer, searched from index 1 of the producer's
 * consumer table. A filter is an entry whose consumer id has the 0x8000 bit
 * set; JNT_setInterrupt skips those ids.
 */
JntProductionConsumer x1_JNT_getFilter(void *work, JntProducer *producer) {
    int count = producer->count;
    int index = 1;

    if (index < count) {
        int remaining = count;
        int *filter = &producer->consumers[1];
        int *flag = &producer->consumer_ids[1];
        for (;;) {
            if ((*flag & JNT_CONSUMER_ID_FILTER) != 0) {
                return x1_JNT_consumerAt(*filter);
            }
            count = remaining;
            flag++;
            index++;
            if (index >= count) {
                break;
            }
            filter++;
        }
    }
    return 0;
}

/*
 * Keeps the root matrix and multiplies each matrix in the hair range by it,
 * advancing past the static channels first. Returns the next channel.
 */
JntStaticChannel *x1_JNT_resetMatrix(JntWork *work, JntStaticChannel *channel) {
    JntMatrix base_matrix;
    JntMatrix result_matrix;
    JntMatrix source_matrix;
    JntStaticChannel *next;
    int matrix_end;
    int matrix_start;
    int has_matrix_range;

    jntCopyMatrix(&work->root_matrix, &work->matrix_buffer[0]);
    x1_xglMatrixUnit4s(work->matrix_buffer[0].elements);
    next = channel;

    {
        JntHairIdSource *source = work->hair_id_source;
        matrix_start = work->current_index;
        matrix_end = source->primary_id;
        matrix_end += source->secondary_id;
        matrix_end += source->additional_primary_count;
    }
    while (matrix_start < matrix_end) {
        next = x1_JNT_getStaticVal2(work, next);
        matrix_start = work->current_index;
    }

    matrix_end += work->hair_id_source->additional_secondary_count;
    has_matrix_range = matrix_start < matrix_end;
    if (has_matrix_range) {
        do {
            next = x1_JNT_getStaticVal2(work, next);
        } while (work->current_index < matrix_end);
    }

    x1_MATRIX_convert4(base_matrix.elements, work->root_matrix.elements);
    work->current_index = matrix_start;
    if (has_matrix_range) {
        do {
            x1_MATRIX_convert4(source_matrix.elements, work->matrix_buffer[work->current_index].elements);
            x1_xglMatrixMul(result_matrix.elements, base_matrix.elements, source_matrix.elements);
            jntCopyMatrix(&work->matrix_buffer[work->current_index], &result_matrix);
            work->current_index++;
        } while (work->current_index < matrix_end);
    }
    jntCopyMatrix(&work->matrix_buffer[0], &work->root_matrix);
    return next;
}

/*
 * Computes the joint matrices of one channel run. The owner's movement sets a
 * follow speed, the inherit channel (flag 0x8000) is clip-tested, and the run
 * may be skipped by returning 0 when the clip test rejects it.
 */
void *x1_JNT_computeMatrix(JntWork *work, JntStaticChannel *channel, void *consumer_argument) {
    JntMatrix previous_matrix;
    JntMatrix dynamic_clip_basis;
    JntMatrix dynamic_clip_joint;
    JntMatrix dynamic_clip_result;
    Vector4 dynamic_clip_position;
    JntMatrix result_matrix;
    JntMatrix source_matrix;
    JntMatrix static_clip_basis;
    JntMatrix static_clip_joint;
    Vector4 static_clip_position;
    JntMatrix static_source_matrix;
    float distance;
    Actor *owner;
    JntStaticChannel *next_channel;
    JntStaticChannel *saved_channel;
    JntMatrix *clip_joint;
    unsigned int animation_flags;
    float frame;
    float previous_speed;
    float direction;
    float speed;
    int end_index;
    int matrix_start;
    int has_matrix_range;
    int x1_nmlModelCalcClip(Vector4 * position);
    extern float x1_jointMovementFollowRate;

    owner = work->owner;
    if (channel == 0) {
        return 0;
    }
    if (work->flags & JNT_WORK_NO_PACK) {
        return 0;
    }
    work->flags |= 0x18;
    next_channel = channel;
    frame = work->current_frame;
    jntCopyMatrix(&work->root_matrix, &work->matrix_buffer[0]);
    jntCopyMatrix(&previous_matrix, &work->matrix_buffer[0]);
    x1_xglMatrixUnit4s(work->matrix_buffer[0].elements);
    animation_flags = work->animation_flags;
    if (animation_flags & 0x10000) {
        if (animation_flags & 0x01000000) {
            animation_flags |= 0x40000000;
        } else if (flagSmoothHair || (animation_flags & 0x800000) || x1_GameLoopState.kind == 2) {
            work->animation_flags &= ~0x10000U;
            animation_flags = work->animation_flags;
        } else if (!(animation_flags & 0x02000000)) {
            animation_flags |= 0x40000000;
        }
    }
    /* Derive the owner's follow speed from how far it moved since the last frame. The measure is
     * one of whole logic frames: a pose produced between two of them keeps the last one's. */
    if (owner != 0 && x1_Step.tick) {
        previous_speed = owner->moved_hair_sway.y;
        speed = 0.0f;
        distance = speed;
        direction = speed;
        if ((owner->moved_hair_mode & 1) && !(animation_flags & 0x40010000)) {
            owner->moved_hair_sway.x -= owner->position.x;
            owner->moved_hair_sway.y = speed;
            owner->moved_hair_sway.z -= owner->position.z;
            x1_xglVectorLength(&distance, &owner->moved_hair_sway);
            direction = -x1_xglCos(owner->rotation.y - x1_xglAtan2(owner->moved_hair_sway.x, owner->moved_hair_sway.z));
            if (direction < 0.0f) {
                direction = 0.0f;
            }
        } else {
            owner->moved_hair_sway.w = 0.0f;
            if (owner->moved_hair_mode & 2) {
                previous_speed = owner->moved_hair_sway.w;
                owner->moved_hair_mode = 1;
            }
        }
        speed = distance * direction * owner->moved_hair_delay * 0.5f + previous_speed;
        distance = speed;
        if (speed < 0.0f) {
            speed = 0.0f;
            distance = speed;
        }
        owner->moved_hair_sway.y = (speed - owner->moved_hair_sway.w) * x1_jointMovementFollowRate;
        owner->moved_hair_sway.w = distance;
        owner->moved_hair_sway.x = owner->position.x;
        owner->moved_hair_sway.z = owner->position.z;
    }
    work->channel_start_index = -1;
    work->attribute_difference = work->pack.attribute_hash - work->attribute_key;
    /* Matching attribute keys sample the pack first; other keys take the static-chain path below. */
    if (work->attribute_difference == 0) {
        end_index = JNT_hairID(work);
        while (work->current_index < end_index) {
            next_channel = x1_JNT_getVal(work, next_channel, frame);
            if ((work->flags & JNT_WORK_PACK_ENDED) || work->channel_start_index >= 0) {
                break;
            }
        }
        if (work->flags & JNT_WORK_PACK_ENDED) {
            while (work->current_index < end_index) {
                next_channel = x1_JNT_getStaticVal(work, next_channel);
            }
        } else if (work->channel_start_index >= 0) {
            end_index = work->current_index;
            work->current_index = 1;
            next_channel = channel + 1;
            while (work->current_index < end_index) {
                next_channel = x1_JNT_constructMatrix(work, next_channel);
            }
            clip_joint = &work->matrix_buffer[work->channel_start_index];
            dynamic_clip_position.x = dynamic_clip_position.y = dynamic_clip_position.z = 0.0f;
            if (work->clip_radius <= 0.0f) {
                dynamic_clip_position.w = 2.0f;
            } else {
                dynamic_clip_position.w = work->clip_radius;
            }
            x1_MATRIX_convert4(dynamic_clip_basis.elements, work->root_matrix.elements);
            dynamic_clip_basis.elements[3][0] = 0.0f;
            dynamic_clip_basis.elements[3][1] = 0.0f;
            dynamic_clip_basis.elements[3][2] = 0.0f;
            x1_MATRIX_convert4(dynamic_clip_joint.elements, clip_joint->elements);
            x1_xglMatrixMul(dynamic_clip_result.elements, dynamic_clip_basis.elements, dynamic_clip_joint.elements);
            work->root_translation.x = dynamic_clip_result.elements[3][0];
            work->root_translation.y = dynamic_clip_result.elements[3][1];
            work->root_translation.z = dynamic_clip_result.elements[3][2];
            dynamic_clip_position.x = dynamic_clip_result.elements[3][0] += work->root_matrix.elements[3][0];
            dynamic_clip_position.y = dynamic_clip_result.elements[3][1] += work->root_matrix.elements[3][1];
            dynamic_clip_position.z = dynamic_clip_result.elements[3][2] += work->root_matrix.elements[3][2];
            /* Clip test on the inherit channel: a failing test marks the run, and it returns early unless flag 0x100 is
             * set. */
            if (x1_nmlModelCalcClip(&dynamic_clip_position) != 0 || (work->flags & 0x200)) {
                if (!(work->flags & 0x100)) {
                    work->flags |= 0x40;
                    if ((animation_flags & 0x10000000) || (work->flags & 0x200)) {
                        work->flags |= 0x44;
                        if (!(work->flags & 0x200)) {
                            jntCopyMatrix(&work->matrix_buffer[0], &previous_matrix);
                        }
                        return 0;
                    }
                }
            }
            end_index = JNT_hairID(work);
            while (work->current_index < end_index) {
                next_channel = x1_JNT_getVal(work, next_channel, frame);
                if (work->flags & JNT_WORK_PACK_ENDED) {
                    break;
                }
            }
            if (work->flags & JNT_WORK_PACK_ENDED) {
                while (work->current_index < end_index) {
                    next_channel = x1_JNT_getStaticVal(work, next_channel);
                }
            }
        }
        x1_JNT_setInterrupt(work, work->producer);
        end_index = work->current_index;
        work->current_index = work->channel_start_index + 1;
        next_channel = &channel[work->channel_start_index + 1];
        while (work->current_index < end_index) {
            next_channel = x1_JNT_constructMatrix(work, next_channel);
        }
        jntCopyMatrix(&work->matrix_buffer[0], &previous_matrix);
        /* The rest of the run uses the pack (flag 0x80000000), static values (0x40000000 or no owner matrix), or EXM
         * motion. */
        if ((int)animation_flags < 0) {
            end_index = work->hair_id_source->primary_id + work->hair_id_source->secondary_id;
            while (work->current_index < end_index) {
                next_channel = x1_JNT_getVal2(work, next_channel, frame);
                if (work->flags & JNT_WORK_PACK_ENDED) {
                    break;
                }
            }
            if (work->flags & 2) {
                work->current_index = 1;
                next_channel = channel + 1;
                while (work->current_index < end_index) {
                    next_channel = x1_JNT_interpolate(work, next_channel);
                }
            }
        } else if ((animation_flags & 0x40000000U) || (owner != 0 && owner->previous_joint_matrices == 0)) {
            end_index = work->hair_id_source->primary_id + work->hair_id_source->secondary_id;
            while (work->current_index < end_index) {
                next_channel = x1_JNT_getStaticVal2(work, next_channel);
            }
            if (work->flags & 2) {
                work->current_index = 1;
                next_channel = channel + 1;
                while (work->current_index < end_index) {
                    next_channel = x1_JNT_interpolate(work, next_channel);
                }
            }
        } else {
            if (work->flags & 2) {
                work->current_index = 1;
                next_channel = channel + 1;
                while (work->current_index < end_index) {
                    next_channel = x1_JNT_interpolate(work, next_channel);
                }
                end_index = work->hair_id_source->primary_id + work->hair_id_source->secondary_id;
                saved_channel = next_channel;
                matrix_start = work->current_index;
                while (work->current_index < end_index) {
                    next_channel = x1_JNT_interpolate(work, next_channel);
                }
                work->current_index = matrix_start;
                next_channel = saved_channel;
            }
            x1_EXM_PresetHair(work);
            end_index = work->hair_id_source->primary_id + work->hair_id_source->secondary_id;
            while (work->current_index < end_index) {
                next_channel = x1_EXM_CalcExMotion(work, next_channel);
            }
        }
        end_index = work->hair_id_source->primary_id;
        end_index += work->hair_id_source->secondary_id;
        end_index += work->hair_id_source->additional_primary_count;
        if (work->flags & JNT_WORK_PACK_ENDED) {
            while (work->current_index < end_index) {
                next_channel = x1_JNT_getStaticVal2(work, next_channel);
            }
        } else {
            while (work->current_index < end_index) {
                next_channel = x1_JNT_getVal2(work, next_channel, frame);
                if (work->flags & JNT_WORK_PACK_ENDED) {
                    break;
                }
            }
            if (work->flags & JNT_WORK_PACK_ENDED) {
                work->flags &= ~JNT_WORK_PACK_ENDED;
                while (work->current_index < end_index) {
                    next_channel = x1_JNT_getStaticVal2(work, next_channel);
                }
            }
        }
        matrix_start = work->current_index;
        end_index = work->hair_id_source->channel_limit;
        has_matrix_range = matrix_start < end_index;
        if (has_matrix_range) {
            do {
                next_channel = x1_JNT_getStaticVal2(work, next_channel);
            } while (work->current_index < end_index);
        }
        work->current_index = matrix_start;
        x1_MATRIX_convert4(previous_matrix.elements, previous_matrix.elements);
        work->current_index = matrix_start;
        if (has_matrix_range) {
            do {
                x1_MATRIX_convert4(source_matrix.elements, work->matrix_buffer[work->current_index].elements);
                x1_xglMatrixMul(result_matrix.elements, previous_matrix.elements, source_matrix.elements);
                jntCopyMatrix(&work->matrix_buffer[work->current_index], &result_matrix);
                work->current_index++;
            } while (work->current_index < end_index);
        }
    } else {
        end_index = JNT_hairID(work);
        while (work->current_index < end_index) {
            next_channel = x1_JNT_getVal_staticChain(work, next_channel, frame);
            if ((work->flags & JNT_WORK_PACK_ENDED) || work->channel_start_index >= 0) {
                break;
            }
        }
        if (work->flags & JNT_WORK_PACK_ENDED) {
            while (work->current_index < end_index) {
                next_channel = x1_JNT_getStaticVal(work, next_channel);
            }
        } else if (work->channel_start_index >= 0) {
            end_index = work->current_index;
            next_channel = channel;
            work->current_index = 0;
            while (work->current_index < end_index) {
                next_channel = x1_JNT_constructMatrix(work, next_channel);
            }
            clip_joint = &work->matrix_buffer[work->channel_start_index];
            static_clip_position.x = static_clip_position.y = static_clip_position.z = 0.0f;
            if (work->clip_radius <= 0.0f) {
                static_clip_position.w = 2.0f;
            } else {
                static_clip_position.w = work->clip_radius;
            }
            x1_MATRIX_convert4(static_clip_basis.elements, work->root_matrix.elements);
            static_clip_basis.elements[3][0] = 0.0f;
            static_clip_basis.elements[3][1] = 0.0f;
            static_clip_basis.elements[3][2] = 0.0f;
            x1_MATRIX_convert4(static_clip_joint.elements, clip_joint->elements);
            x1_xglMatrixMul(source_matrix.elements, static_clip_basis.elements, static_clip_joint.elements);
            work->root_translation.x = source_matrix.elements[3][0];
            work->root_translation.y = source_matrix.elements[3][1];
            work->root_translation.z = source_matrix.elements[3][2];
            static_clip_position.x = source_matrix.elements[3][0] += work->root_matrix.elements[3][0];
            static_clip_position.y = source_matrix.elements[3][1] += work->root_matrix.elements[3][1];
            static_clip_position.z = source_matrix.elements[3][2] += work->root_matrix.elements[3][2];
            if (x1_nmlModelCalcClip(&static_clip_position) != 0) {
                work->flags |= 0x40;
                if ((animation_flags & 0x10000000) || (work->flags & 0x200)) {
                    work->flags |= 0x44;
                    if (!(work->flags & 0x200)) {
                        jntCopyMatrix(&work->matrix_buffer[0], &previous_matrix);
                    }
                    return 0;
                }
            }
            end_index = JNT_hairID(work);
            while (work->current_index < end_index) {
                next_channel = x1_JNT_getVal_staticChain(work, next_channel, frame);
                if (work->flags & JNT_WORK_PACK_ENDED) {
                    break;
                }
            }
            if (work->flags & JNT_WORK_PACK_ENDED) {
                while (work->current_index < end_index) {
                    next_channel = x1_JNT_getStaticVal(work, next_channel);
                }
            }
        }
        x1_JNT_setInterrupt(work, work->producer);
        end_index = work->current_index;
        work->current_index = work->channel_start_index + 1;
        next_channel = &channel[work->channel_start_index + 1];
        while (work->current_index < end_index) {
            next_channel = x1_JNT_constructMatrix(work, next_channel);
        }
        if ((animation_flags & 0x40000000U) || (owner != 0 && owner->previous_joint_matrices == 0)) {
            end_index = work->hair_id_source->primary_id + work->hair_id_source->secondary_id;
            while (work->current_index < end_index) {
                next_channel = x1_JNT_getStaticVal2(work, next_channel);
            }
            if (work->flags & 2) {
                work->current_index = 1;
                next_channel = channel + 1;
                while (work->current_index < end_index) {
                    next_channel = x1_JNT_interpolate(work, next_channel);
                }
            }
        } else {
            if (work->flags & 2) {
                work->current_index = 1;
                next_channel = channel + 1;
                while (work->current_index < end_index) {
                    next_channel = x1_JNT_interpolate(work, next_channel);
                }
                end_index = work->hair_id_source->primary_id + work->hair_id_source->secondary_id;
                saved_channel = next_channel;
                matrix_start = work->current_index;
                while (work->current_index < end_index) {
                    next_channel = x1_JNT_interpolate(work, next_channel);
                }
                work->current_index = matrix_start;
                next_channel = saved_channel;
            }
            x1_EXM_PresetHair(work);
            end_index = work->hair_id_source->primary_id + work->hair_id_source->secondary_id;
            while (work->current_index < end_index) {
                next_channel = x1_EXM_CalcExMotion(work, next_channel);
            }
        }
        end_index += work->hair_id_source->additional_primary_count;
        while (work->current_index < end_index) {
            next_channel = x1_JNT_getStaticVal2(work, next_channel);
        }
        matrix_start = work->current_index;
        end_index += work->hair_id_source->additional_secondary_count;
        has_matrix_range = matrix_start < end_index;
        if (has_matrix_range) {
            do {
                next_channel = x1_JNT_getStaticVal2(work, next_channel);
            } while (work->current_index < end_index);
        }
        jntCopyMatrix(&work->matrix_buffer[0], &previous_matrix);
        x1_MATRIX_convert4(previous_matrix.elements, previous_matrix.elements);
        work->current_index = matrix_start;
        if (has_matrix_range) {
            do {
                x1_MATRIX_convert4(static_source_matrix.elements, work->matrix_buffer[work->current_index].elements);
                x1_xglMatrixMul(result_matrix.elements, previous_matrix.elements, static_source_matrix.elements);
                jntCopyMatrix(&work->matrix_buffer[work->current_index], &result_matrix);
                work->current_index++;
            } while (work->current_index < end_index);
        }
    }
    return next_channel;
}

void x1_JNT_onSmoothHair(void) {
    flagSmoothHair = 1;
}

void x1_JNT_offSmoothHair(void) {
    flagSmoothHair = 0;
}
