#ifndef INCLUDE_MAIN_FCV2_H
#define INCLUDE_MAIN_FCV2_H

#include "shared.h"

/*
 * FCV2Value is the curve FCV2_getValue samples: the key count of a run, the
 * type code (1 = constant sample, 3 = sampled spline), and either the constant
 * itself or the first key of the run, which starts in the same word.
 */
typedef struct FCV2Value {
    u16 x1_cursor;
    u16 type;
    f32 value;
} FCV2Value;

/*
 * The disc layout of a curve set. These structures describe file bytes: every field has a
 * fixed width and nothing in them is ever replaced by an address.
 */

/* One record of an attribute stream. The size counts the four header bytes. */
typedef struct FCV2AttributeRecord {
    u16 size;
    u16 type;
    u32 payload_words[2];
} FCV2AttributeRecord;

/* The attribute stream of a curve set of format 2 or later. The byte size counts itself. */
typedef struct FCV2AttributeStream {
    u32 byte_size;
    FCV2AttributeRecord records[1];
} FCV2AttributeStream;

/* The header of a curve set ("FCV"). anm.c reads the same bytes as a pack entry. */
typedef struct FCV2CurveData {
    u32 signature;
    u16 format;
    u16 frame_count;
    u16 first_frame;
    u16 last_frame;
    s16 frame_offset;
    u16 unused_0e;
    FCV2AttributeStream attributes;
} FCV2CurveData;

/* The type 4 record that starts each channel. Here the size counts the bytes after the
 * four header bytes: 4 without the link indices and 12 with them. */
typedef struct FcvPackAttribute {
    u16 size;
    u16 type;
    u16 channel_flags;
    u16 value_mask;        /* 0x06 */
    u16 translation_index; /* 0x08 */
    u16 pivot_index;       /* 0x0A */
    u16 rotation_index;    /* 0x0C */
    u16 unused_0e;
} FcvPackAttribute;

/* The header of one component's keys. */
typedef struct FCV2KeyHeader {
    u16 key_count;
    u16 type_flags;
    f32 value_or_spline_data;
} FCV2KeyHeader;

/* A type 2 attribute record's payload: the frames one entry of a pack plays. */
typedef struct FcvPlaybackRange {
    u8 selector;
    signed char speed;
    u16 first_frame;
    u16 last_frame;
    u16 unused_06;
} FcvPlaybackRange;

_Static_assert(sizeof(FCV2AttributeRecord) == 12, "disc layout");
_Static_assert(offsetof(FCV2CurveData, attributes) == 0x10, "disc layout");
_Static_assert(sizeof(FcvPackAttribute) == 16, "disc layout");
_Static_assert(sizeof(FCV2KeyHeader) == 8, "disc layout");
_Static_assert(sizeof(FcvPlaybackRange) == 8, "disc layout");

/*
 * The cursor that walks a curve set. It is a runtime structure: its pointers are real
 * addresses inside the loaded file.
 *
 *   x1_cursor            the next key header or channel record.
 *   frame_scale          seconds per unit of a 16-bit key time.
 *   frame_offset         seconds added to the sampling time.
 *   attribute_hash       the key of the skeleton name record, 0 without one.
 *   attribute_id         the attribute index of the pack entry being played. The caller
 *                        sets it before FCV2_readAttribute.
 *   curve_attribute      the payload of the user data record (type 3), or null.
 *   attribute_flagged    the playback range record that matches attribute_id, or null.
 *   attribute_unflagged  the reset range record that matches attribute_id, or null.
 *   step                 half the clock speed: a sample this close to a key takes the
 *                        key's value.
 */
typedef struct FCV2Pack {
    void *x1_cursor;
    float frame_scale;
    float frame_offset;
    unsigned int attribute_hash;
    unsigned short attribute_id;
    void *curve_attribute;
    void *attribute_flagged;
    void *attribute_unflagged;
    float step;
} FCV2Pack;

/* FCVPack is defined in src/main/fcv2.c; callers only pass it by pointer. */
typedef struct FCVPack FCVPack;

/* Functions and data used by other translation units. */
void x1_FCV2_setStep(f32 step);
float x1_FCV_getPackValue(FCVPack *pack, float frame);
float x1_FCV2_getPackValue(FCV2Pack *pack, float frame);
void x1_FCV2_readAttribute(FCV2Pack *pack, FCV2AttributeStream *attributes);
FcvPackAttribute *x1_FCV2_getPackAttribute(void **x1_cursor);
int x1_FCV2_checkData(void *data);

/* While set, a compact spline read at a moment between two steps of the clock mixes the values of
 * the two steps around it (the poses of the pictures between two logic frames).
 * x1_FCV2_setBetweenSpan supplies the exact [from, to] logic-frame sample times and interpolation
 * fraction so non-1.0 playback speeds or arbitrary start frames never quantize backwards across a cut. */
void x1_FCV2_setBetween(int between);
void x1_FCV2_setBetweenSpan(f32 from, f32 to, f32 part);

#endif /* INCLUDE_MAIN_FCV2_H */
