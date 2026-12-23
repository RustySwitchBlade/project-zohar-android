#include "common.h"
#include "x2_sb_ref.h"
#include "shared.h"
#include "main/sdv.h"
#include "main/srs.h"
#include "gs.h"
#include "main/sef.h"
#include "main/sv_get_image_item.h"
#include "main/game_camera.h"
#include "vu0_macro.h"
#include "main/TiWindBase.h"
#include "main/gifState.h"
#include "main/m_math.h"
#include "main/vu0_matrix.h"
#include "main/xgl_camera.h"
#include "main/sm_initilize.h"
#include "main/xgl_2.h"
#include "quadword.h"
#include "main/game_defocus.h"
#include "ov01/m_gs.h"
#include "main/pxy_packet_state.h"
#include "main/xgl_studio.h"
#include "main/sc_get.h"
#include "x2_effect.h"

#include "main/vu0_rotate.h"
#include "main/xgl_thread.h"
#include "x2_step_audit.h"
extern int x2__sdvAmbFrame;
extern int x2__sdvAmbState;
void x2_sdvSetAmbStateSub(int state, int effect_no, int force);
extern float x2__sdvMapRgb[4];
extern float x2__sdvAmbient[4];
void x2_sdvSetAmbient(void *map_rgb, void *ambient);

void x2_sdvInitAmbient(void) {
    x2__sdvAmbFrame = 0;
    x2__sdvAmbState = 0;
}

void x2_sdvSaveAmbient(void) {}
static int sdvAmbEffectCharNo;
static int sdvAmbEffectType;

void x2_sdvSetAmbStateSub(int state, int effect_no, int force) {
    if (force != 0) {
        x2__sdvAmbState = state;
        return;
    }
    x2_srsAnalyzeEftNo(effect_no, &sdvAmbEffectCharNo, &sdvAmbEffectType);
    if (sdvAmbEffectType == 9) {
        x2__sdvAmbState = state;
    }
}

void x2_sdvSetAmbState(int state, int effect_no) {
    x2_sdvSetAmbStateSub(state, effect_no, 0);
}

void x2_sdvSetAmbState2(int state, int effect_no) {
    x2_sdvSetAmbStateSub(state, effect_no, 1);
}

void x2_sdvSetAmbient(void *map_rgb, void *ambient) {}

void x2_sdvRestoreAmbient(void) {
    x2_sdvSetAmbient(x2__sdvMapRgb, x2__sdvAmbient);
}

void x2_sdvExecAmbient(void) {
    Vector4 map_rgb;
    Vector4 ambient;
    float parameter;
    int state = x2__sdvAmbState;

    if (state == 0) {
        return;
    }

    if (state == 1) {
        if (x2__sdvAmbFrame >= 20) {
            x2__sdvAmbState = 0;
            x2__sdvAmbFrame = 20;
            state = 0;
        } else {
            x2__sdvAmbFrame++;
        }
    } else if (state == 2) {
        if (x2__sdvAmbFrame <= 0) {
            x2__sdvAmbFrame = 0;
            state = 0;
            x2__sdvAmbState = 0;
        } else {
            x2__sdvAmbFrame--;
        }
    }

    if (state != 0) {
        float half = 0.5f;
        float divisor = 20.0f;

        parameter = zgs_console_div((float)x2__sdvAmbFrame, divisor);
        /* The halves of the map colour and the ambient colour (x, y and z halved, w copied). */
        map_rgb.x = x2__sdvMapRgb[0] * half;
        map_rgb.y = x2__sdvMapRgb[1] * half;
        map_rgb.z = x2__sdvMapRgb[2] * half;
        map_rgb.w = x2__sdvMapRgb[3];
        ambient.x = x2__sdvAmbient[0] * half;
        ambient.y = x2__sdvAmbient[1] * half;
        ambient.z = x2__sdvAmbient[2] * half;
        ambient.w = x2__sdvAmbient[3];
        x2_MMathVectorInterpolation(&map_rgb, (const Vector4 *)x2__sdvMapRgb, &map_rgb, parameter);
        x2_MMathVectorInterpolation(&ambient, (const Vector4 *)x2__sdvAmbient, &ambient, parameter);
        x2_sdvSetAmbient(&map_rgb, &ambient);
    }
}
float x2__sdvMapRgb[4] = {1.0f, 1.0f, 1.0f, 1.0f};
float x2__sdvAmbient[4] = {0.25f, 0.25f, 0.25f, 1.0f};
int x2__sdvAmbFrame = 0;
int x2__sdvAmbState = 0;

/* Quad-corner and unit-square tables of the alter strips (read by sdvCreateAlter and sdvExecAlter). */
const AlignedVector4 x2_sdvAlterForward = {0.0f, 0.0f, -1.0f, 1.0f};
const AlignedVector4 x2_sdvAlterStartDelta = {0.0f, 0.0f, -1.0f, 1.0f};
const AlignedVector4 x2_sdvAlterUpVector = {0.0f, 1.0f, 0.0f, 1.0f};
const AlignedVector4 x2_sdvAlterMirrorXY = {-1.0f, -1.0f, 1.0f, 1.0f};
const AlignedVector4 x2_sdvAlterOriginVector = {0.0f, 0.0f, 0.0f, 1.0f};

#define SDV_KEY_END 0x400        /* frame value that ends the table */
#define SDV_KEY_WAIT_HIT 0x1000  /* the row waits for the hit signal */
#define SDV_KEY_FRAME_MASK 0xFFF /* frame of a hit-wait row */

/* Actor select bits of a key row: which actor of the effect request the row applies to. They live in the select
   column, not the frame column, so LINK_1 and LINK_3 share their values with SDV_KEY_END and SDV_KEY_WAIT_HIT. */
#define SDV_KEY_SOURCE 0x40  /* the request's source actor */
#define SDV_KEY_TARGET 0x80  /* the request's target actor */
#define SDV_KEY_LINK_1 0x400 /* the request's linked actors (links[0..2]) */
#define SDV_KEY_LINK_2 0x800
#define SDV_KEY_LINK_3 0x1000
#define SDV_KEY_OBJECT1 0x100 /* the request's partner, the second actor of a pair technique (camera kinds only) */

/* Hit signal of the current effect step; sefExecStep clears it. */
extern short x2__hitSignal;

/* A vector stored component by component through a one-member union, so that the stores have alias set 0:
 * the functions using it say which plain Vector4 form changed the output. */
typedef union SdvVectorView {
    Vector4 vector;
} SdvVectorView;

/* Returns the current row when the sequence reaches it (and advances to the next row), else -1
 * (sdvExecSeqTbl's key test in X1). */
int x2_sdvCheckSeqKey(SdvSequence *sequence) {
    int result = -1;
    short key = sequence->keys[sequence->position * sequence->stride];
    SefRequest *request = (SefRequest *)x2_sefGetBattleData();
    int hitFrame = key & SDV_KEY_FRAME_MASK;

    if ((key & SDV_KEY_WAIT_HIT) && x2__hitSignal != 0 && sequence->elapsed >= hitFrame) {
        if (request->waitHit == 0) {
            sequence->position++;
        } else {
            result = sequence->position++;
        }
    } else if (sequence->elapsed >= key) {
        result = sequence->position++;
    }
    return result;
}

/* Counts one frame (up to 0x3FF) and runs the key test; SDV_KEY_END when the sequence has ended
 * (sdvExecSeqTbl in X1, which counts after the test). */
int x2_sdvExecSeqTbl(SdvSequence *sequence) {
    if (sequence->keys[sequence->position * sequence->stride] == SDV_KEY_END) {
        return SDV_KEY_END;
    }
    sequence->elapsed++;
    if (sequence->elapsed >= 0x400) {
        sequence->elapsed = 0x3FF;
    }
    return x2_sdvCheckSeqKey(sequence);
}

/* The same key test on a row position kept by the caller and an elapsed frame count passed in;
 * SDV_KEY_END when the sequence has ended (sdvProgressKey in X1). */
int x2_sdvProgressKey(short *keys, short *position, int stride, int elapsed) {
    int result = -1;
    int key = keys[*position * stride];
    SefRequest *request = (SefRequest *)x2_sefGetBattleData();
    int waitsForHit = key & SDV_KEY_WAIT_HIT;
    int hitFrame = key & SDV_KEY_FRAME_MASK;

    if (key == SDV_KEY_END) {
        return SDV_KEY_END;
    }
    if (waitsForHit && x2__hitSignal != 0 && elapsed >= hitFrame) {
        if (request->waitHit == 0) {
            (*position)++;
        } else {
            result = (*position)++;
        }
    } else if (elapsed >= key) {
        result = (*position)++;
    }
    return result;
}

/* Columns of an effect key row: the halfwords after the row's frame. */
enum SdvEffectKeyColumn {
    SDV_EFFECT_KIND = 1,     /* the MSe effect kind */
    SDV_EFFECT_TARGET = 2,   /* SDV_KEY_TARGET plus the part the effect targets */
    SDV_EFFECT_OWNER = 3,    /* SDV_KEY_SOURCE or SDV_KEY_LINK_n plus the part it is attached to */
    SDV_EFFECT_OFFSET_X = 4, /* offset from that actor, in thousandths */
    SDV_EFFECT_OFFSET_Y = 5,
    SDV_EFFECT_OFFSET_Z = 6
};

/* Steps an effect key sequence and fires the MSe effect of the row it reaches, attached to
 * the actors of the current effect request. */
void x2_sdvExecEffectSeq(SdvSequence *sequence, int effectId) {
    MSeFireEntry fire;
    SdvVectorView offset;
    short *keys;
    int row;
    int index;
    SefRequest *request;
    int kind;
    int targetSelect;
    int ownerSelect;

    if (sequence == 0 || sequence->keys == 0) {
        return;
    }
    index = x2_sdvExecSeqTbl(sequence);
    if ((unsigned int)index >= SDV_KEY_END) {
        return;
    }
    request = (SefRequest *)x2_sefGetBattleData();
    /* The row is read halfword by halfword: through a row pointer gcc keeps the row in keys' register.
       offset is an SdvVectorView: as a plain Vector4 gcc loads and converts the y and z halfwords before the
       x store. */
    keys = sequence->keys;
    row = index * sequence->stride;
    kind = keys[row + SDV_EFFECT_KIND];
    targetSelect = keys[row + SDV_EFFECT_TARGET];
    ownerSelect = keys[row + SDV_EFFECT_OWNER];
    offset.vector.x = keys[row + SDV_EFFECT_OFFSET_X];
    offset.vector.y = keys[row + SDV_EFFECT_OFFSET_Y];
    offset.vector.z = keys[row + SDV_EFFECT_OFFSET_Z];
    offset.vector.w = 1.0f;
    x2_MSeFireEntryClear(&fire);
    Vu0SefScaleVectorXYZNI(&fire.offset, &offset.vector, 0.001f);
    fire.type = kind;
    fire.param = effectId;
    fire.owner = request->source;
    /* A select is the actor bit plus the part index plus one; 0xA1 (part 0x1F), 0x80 and 0xA2 (part 1)
     * and the bare SDV_KEY_SOURCE (part 1) are remapped. */
    if (targetSelect == 0xA1) {
        fire.target = request->target;
        fire.targetPart = 0x1F;
    } else if (targetSelect == SDV_KEY_TARGET || targetSelect == 0xA2) {
        fire.target = request->target;
        fire.targetPart = 1;
    } else if (targetSelect & SDV_KEY_TARGET) {
        fire.target = request->target;
        fire.targetPart = targetSelect - (SDV_KEY_TARGET + 1);
    }
    if (ownerSelect & SDV_KEY_LINK_1) {
        fire.link = request->links[0];
        fire.linkPart = ownerSelect - (SDV_KEY_LINK_1 + 1);
    } else if (ownerSelect & SDV_KEY_LINK_2) {
        fire.link = request->links[1];
        fire.linkPart = ownerSelect - (SDV_KEY_LINK_2 + 1);
    } else if (ownerSelect & SDV_KEY_LINK_3) {
        fire.link = request->links[2];
        fire.linkPart = ownerSelect - (SDV_KEY_LINK_3 + 1);
    } else if (ownerSelect == SDV_KEY_SOURCE) {
        fire.ownerPart = 1;
    } else if (ownerSelect & SDV_KEY_SOURCE) {
        fire.ownerPart = ownerSelect - (SDV_KEY_SOURCE + 1);
    }
    x2_MSeFire(&fire);
}

/* One row of a shadow key sequence. */
typedef struct SdvShadowKey {
    short frame;             /* +0x00 */
    short flags;             /* +0x02 SDV_KEY_SOURCE / SDV_KEY_TARGET pick the actor */
    signed char shadowCount; /* +0x04 */
    signed char state;       /* +0x05 */
    short velocity;          /* +0x06 tenths */
    short shadowValue;       /* +0x08 hundredths */
    short angle;             /* +0x0A hundredths */
    short shadowValue3;      /* +0x0C hundredths */
} SdvShadowKey;

/* Steps a shadow key sequence and copies the row it reaches into the shadow fields of the
 * request's source or target actor. */
void x2_sdvExecShadowSeq(SdvSequence *sequence) {
    int index;
    SefRequest *request;
    SdvShadowKey *key;
    struct XenoActor *actor;
    int flags;
    int state;
    int shadowCount;
    int shadowValue3Hundredths;
    int velocityTenths;
    int shadowValueHundredths;
    int angleHundredths;
    float velocity;
    float shadowValue;
    float angle;
    float shadowValue3;

    if (sequence == 0 || sequence->keys == 0) {
        return;
    }
    index = x2_sdvExecSeqTbl(sequence);
    if ((unsigned int)index >= SDV_KEY_END) {
        return;
    }
    request = (SefRequest *)x2_sefGetBattleData();
    actor = 0;
    key = (SdvShadowKey *)(sequence->keys + index * sequence->stride);
    /* The row is read first and scaled afterwards, shadowValue3 last: scaling each halfword as it
     * is read makes gcc issue the angle product before the shadowValue one. */
    shadowValue3Hundredths = key->shadowValue3;
    velocityTenths = key->velocity;
    shadowValueHundredths = key->shadowValue;
    angleHundredths = key->angle;
    flags = key->flags;
    state = key->state;
    shadowCount = key->shadowCount;
    velocity = velocityTenths * 0.1f;
    shadowValue = shadowValueHundredths * 0.01f;
    angle = angleHundredths * 0.01f;
    shadowValue3 = shadowValue3Hundredths * 0.01f;
    if (flags & SDV_KEY_TARGET) {
        actor = request->target;
    } else if (flags & SDV_KEY_SOURCE) {
        actor = request->source;
    }
    if (actor != 0) {
        actor->sweepPhase = angle;
        actor->clipPlaneValue = shadowValue;
        actor->sweepSpeed = velocity;
        actor->clipPlaneCount = shadowCount;
        actor->clipPlaneValue3 = shadowValue3;
        actor->moveState = state;
    }
}

/* One wind slot: the effect key and sub-key that own it and the kind of its wind (the wind key
 * table's kind: 0 directional, else point). Four slots, the same count as the directional and
 * point wind tables of TiWindBase. */
typedef struct TiWindSlot {
    int key;
    unsigned short subkey;
    short windKind;
} TiWindSlot;

static TiWindSlot tiWindSlots[4];

/* Stores key, subkey and windKind in the first empty wind slot (key 0) and returns
 * its index, or -1 when all four slots are in use. */
int x2_tiWindAcquireSlot(int key, unsigned short subkey, int windKind) {
    TiWindSlot *slot;
    int i;

    slot = tiWindSlots;
    for (i = 0; i < 4; i++) {
        if (slot->key == 0) {
            slot->key = key;
            slot->subkey = subkey;
            slot->windKind = windKind;
            return i;
        }
        slot++;
    }
    return -1;
}

/* Releases every wind slot owned by key and subkey (key 0 matches all slots):
 * each one is disabled and cleared. */
void x2_tiWindReleaseSlots(int key, int subkey) {
    TiWindSlot *slot;
    int i;

    slot = tiWindSlots;
    for (i = 0; i < 4; i++) {
        if (key == 0 || (slot->key == key && slot->subkey == (subkey & 0xFFFF))) {
            x2_tiWindDirSetEnabled(i, 0);
            x2_tiWindPointSetEnabled(i, 0);
            slot->key = 0;
            slot->subkey = 0;
            slot->windKind = 0;
        }
        slot++;
    }
}

/* Index of the wind slot whose key and subkey match, or -1. */
int x2_tiWindFindSlot(int key, unsigned short subkey) {
    TiWindSlot *slot;
    int i;

    slot = tiWindSlots;
    for (i = 0; i < 4; i++) {
        if (slot->key == key && slot->subkey == subkey) {
            return i;
        }
        slot++;
    }
    return -1;
}


/* Clears the first wind slot only (sizeof of one entry). */
void x2_tiWindClearFirstSlot(void) {
    memset(tiWindSlots, 0, sizeof(tiWindSlots[0]));
}

/* Releases all wind slots and clears the first one. */
void x2_tiWindResetSlots(void) {
    x2_tiWindReleaseSlots(0, 0);
    x2_tiWindClearFirstSlot();
}

/* One row of a wind key table (11 halfwords). The two halfwords before the first row are the
 * table's header: keys[-2] the speed and keys[-1] the wind kind (0 directional, else point).
 * Lengths are in hundredths. */
typedef struct TiWindKey {
    short frame;        /* +0x00 */
    short positionKind; /* +0x02 sefGetPosition kind of the offset */
    short offset[3];    /* +0x04 */
    short rangeUpper;   /* +0x0A phase bounds */
    short rangeLower;   /* +0x0C */
    short radius;       /* +0x0E negative: global wind; 0 or TIWIND_RADIUS_OFF and beyond: wind off */
    short direction[3]; /* +0x10 directional wind only */
} TiWindKey;

#define TIWIND_RADIUS_OFF 20000

/* One length of the key reached: the row's value, moved towards the next key by t (in 256ths of
 * the interval) when the two keys differ (SDV_BLEND of sdvExecSpecial in X1). */
#define TIWIND_BLEND(member)                                                                                           \
    frame_key->member =                                                                                                \
        (next->member == row->member ? row->member                                                                     \
                                     : (row->member + (((next->member - row->member) * t + 0x80) >> 8)) & 0xFFFF)

/* Steps a wind key sequence and applies the key it reaches (interpolated towards the next key)
 * to the wind slot of key and subkey, acquiring one when needed: the point or directional wind
 * of the table's kind is placed, given its speed, range and radius and enabled; a radius of 0
 * or TIWIND_RADIUS_OFF and beyond disables it and releases the slot.
 * Two plain forms change the output: offset as a bare AlignedVector4 lets gcc load and convert
 * the y and z halfwords before the x store (hence SdvVectorView), and a bare
 * `if (radius != 0 && radius < TIWIND_RADIUS_OFF)` gives slti/movz instead of the enabled flag's
 * movn (declared per branch: one function-scope flag gave other registers). */
void x2_tiWindUpdateKeyframes(SdvSequence *sequence, int key, unsigned short subkey) {
    TiWindKey current;
    SdvVectorView offset;
    AlignedVector4 position;
    TiWindKey *frame_key;
    TiWindKey *row;
    TiWindKey *next;
    int index;
    int found;
    int kind;
    int speed;
    int elapsed;
    int frame;
    int nextFrame;
    int t;
    int slot;
    int radius;

    if (sequence == 0 || sequence->keys == 0) {
        return;
    }
    index = x2_sdvExecSeqTbl(sequence);
    if (index < 0) {
        index = sequence->position - 1;
    }
    if (index < 0) {
        index = 0;
    }
    if (index == SDV_KEY_END) {
        return;
    }
    found = 0;
    frame_key = &current;
    row = (TiWindKey *)(sequence->keys + index * sequence->stride);
    next = row + 1;
    elapsed = sequence->elapsed;
    speed = sequence->keys[-2];
    kind = sequence->keys[-1];
    frame = row->frame;
    if (frame != SDV_KEY_END && elapsed >= frame) {
        nextFrame = next->frame;
        if (nextFrame >= SDV_KEY_END) {
            frame_key = row;
            found = 1;
        } else if (frame != nextFrame) {
            t = ((elapsed - frame) << 8) / (nextFrame - frame);
            TIWIND_BLEND(offset[0]);
            TIWIND_BLEND(offset[1]);
            TIWIND_BLEND(offset[2]);
            TIWIND_BLEND(radius);
            TIWIND_BLEND(rangeUpper);
            TIWIND_BLEND(rangeLower);
            TIWIND_BLEND(direction[0]);
            TIWIND_BLEND(direction[1]);
            TIWIND_BLEND(direction[2]);
            found = 1;
            frame_key->positionKind = row->positionKind;
        }
    }
    if (found == 0) {
        return;
    }
    slot = x2_tiWindFindSlot(key, subkey);
    if (slot < 0) {
        slot = x2_tiWindAcquireSlot(key, subkey, kind);
        if (slot < 0) {
            return;
        }
    }
    offset.vector.x = frame_key->offset[0] * 0.01f;
    offset.vector.y = frame_key->offset[1] * 0.01f;
    offset.vector.z = frame_key->offset[2] * 0.01f;
    offset.vector.w = 1.0f;
    x2_sefGetPosition(&position, &offset.vector, frame_key->positionKind);
    if (kind != 0) {
        int enabled;

        x2_tiWindDirSetEnabled(slot, 0);
        x2_tiWindPointSetPosition(slot, &position.x);
        x2_tiWindPointSetSpeed(slot, speed * 0.01f);
        x2_tiWindPointSetRange(slot, frame_key->rangeUpper * 0.01f, frame_key->rangeLower * 0.01f);
        enabled = 0;
        radius = frame_key->radius;
        if (radius != 0 && radius < TIWIND_RADIUS_OFF) {
            enabled = 1;
        }
        if (enabled) {
            if (radius < 0) {
                x2_tiWindPointSetRadius(slot, 0.0f, 1);
            } else {
                x2_tiWindPointSetRadius(slot, radius * 0.01f, 0);
            }
            x2_tiWindPointSetEnabled(slot, 1);
        } else {
            x2_tiWindPointSetEnabled(slot, 0);
            x2_tiWindReleaseSlots(key, subkey);
        }
    } else {
        int enabled;

        x2_tiWindPointSetEnabled(slot, 0);
        x2_tiWindDirSetPosition(slot, &position.x);
        offset.vector.x = frame_key->direction[0] * 0.01f;
        offset.vector.y = frame_key->direction[1] * 0.01f;
        offset.vector.z = frame_key->direction[2] * 0.01f;
        offset.vector.w = 1.0f;
        x2_MMathNormalizeVector2(&offset.vector, &offset.vector);
        x2_tiWindDirSetDirection(slot, offset.vector.x, offset.vector.y, offset.vector.z);
        x2_tiWindDirSetSpeed(slot, speed * 0.01f);
        x2_tiWindDirSetRange(slot, frame_key->rangeUpper * 0.01f, frame_key->rangeLower * 0.01f);
        enabled = 0;
        radius = frame_key->radius;
        if (radius != 0 && radius < TIWIND_RADIUS_OFF) {
            enabled = 1;
        }
        if (enabled) {
            if (radius < 0) {
                x2_tiWindDirSetRadius(slot, 0.0f, 1);
            } else {
                x2_tiWindDirSetRadius(slot, radius * 0.01f, 0);
            }
            x2_tiWindDirSetEnabled(slot, 1);
        } else {
            x2_tiWindDirSetEnabled(slot, 0);
            x2_tiWindReleaseSlots(key, subkey);
        }
    }
}

static short _sdvSpecialBuf[8];

/* A packed RGBA colour; the channels are written one by one as bit-fields. */
typedef union SdvColor {
    struct {
        unsigned int red : 8;
        unsigned int green : 8;
        unsigned int blue : 8;
        unsigned int alpha : 8;
    } channel;
    int word;
} SdvColor;

/* One key of a special table (26 bytes). */
typedef struct SdvSpecialKey {
    unsigned short frame;    /* +0x00 */
    unsigned short depth;    /* +0x02 */
    unsigned char color[4];  /* +0x04 */
    short x;                 /* +0x08 */
    short y;                 /* +0x0A */
    short z;                 /* +0x0C */
    short width;             /* +0x0E */
    short height;            /* +0x10 */
    short subWindow2;        /* +0x12 sub-window 2 value (kind 11: x0.005 into sub-window 3) */
    short subWindow3;        /* +0x14 sub-window 3 value (kind 11: x0.005 into sub-window 1) */
    short intensity;         /* +0x16 */
    unsigned short decrease; /* +0x18 */
} SdvSpecialKey;

/* A key viewed as raw bytes: the char member makes the key copies alias every type. */
typedef union SdvKeyBytes {
    SdvSpecialKey key;
    char byte[sizeof(SdvSpecialKey)];
} SdvKeyBytes;

/* A special table: the kind in the low byte of the first halfword, a signed argument in its high byte. */
typedef struct SdvSpecialTable {
    unsigned short kind;  /* +0x00 */
    short part;           /* +0x02 */
    unsigned short modes; /* +0x04 sdvSpecialFlags turns it into the work flags */
    SdvKeyBytes keys[1];  /* +0x06 */
} SdvSpecialTable;

/* One special record of sdvSpecialTable (32 of them, indexed by special slot). */
typedef struct SdvSpecialWork {
    SdvSpecialTable *table;   /* +0x00 */
    SdvSpecialKey key;        /* +0x04 the interpolated key */
    short frame;              /* +0x1E */
    short keyIndex;           /* +0x20 */
    unsigned char flags;      /* +0x22 bits 0-1 alpha type, bit 4 fbp, bit 6 mode set */
    signed char decreaseWait; /* +0x23 */
    unsigned short clip;      /* +0x24 */
    unsigned char unmodeled_26[10];
    Matrix4 matrix; /* +0x30 */
} SdvSpecialWork;

static SdvSpecialWork sdvSpecialTable[32];


/* Picks a camera of table by weighted chance (weights in percent) and loads its four tracks; table holds five
   entries, all five are read, but only the first four can be picked. */
int x2_sdvSelectCamera(SdvCameraSchedule *schedule, const void *base, unsigned short *table) {
    int weights[5];
    void *cameras[5];
    int roll;
    void *camera;
    int total;
    int i;

    camera = 0;
    roll = rand() % 100;
    if (table == 0 || base == 0) {
        return 0;
    }
    for (i = 0; i < 5; i++) {
        cameras[i] = x2_scGetImmAdrImmIdx2(base, table, i * 2);
        weights[i] = x2_scGetImmNumIdx((short *)table, i * 2 + 1);
    }
    total = 0;
    for (i = 0; i < 4; i++) {
        total += weights[i];
        if (roll < total && cameras[i] != 0) {
            camera = cameras[i];
            break;
        }
    }
    if (camera != 0) {
        schedule->channels[0].keys = (short *)x2_scGetImmAdrImmIdx2(base, (unsigned short *)camera, 0);
        schedule->channels[1].keys = (short *)x2_scGetImmAdrImmIdx2(base, (unsigned short *)camera, 1);
        schedule->channels[2].keys = (short *)x2_scGetImmAdrImmIdx2(base, (unsigned short *)camera, 2);
        schedule->channels[3].keys = (short *)x2_scGetImmAdrImmIdx2(base, (unsigned short *)camera, 3);
    }
    schedule->camera = camera;
    schedule->animation = 0;
    /* The original returned the camera's address; its caller only tests it against 0. */
    return camera != 0;
}

/* A camera point request: sefGetPosition resolves offset (relative to object) into point. */
typedef struct SdvCameraParam {
    Vector4 point; /* +0x00 */
    /* SdvVectorView: with a plain Vector4 member gcc hoists the three placement loads of sdvSetCameraParam above
       the offset stores; the original keeps load, store, load, store. */
    SdvVectorView offset; /* +0x10 */
    void *object;         /* +0x20: the actor the point is relative to */
    int part;             /* +0x24 */
} SdvCameraParam;

/* Returns its second argument. kind is int: declared short, a sll/sra pair extends it before the call. */

/* Builds a camera point from a key, relative to the object that kind selects: the request's kind1Key
   (SDV_KEY_SOURCE), kind0Key (SDV_KEY_TARGET) or kind5Key (SDV_KEY_OBJECT1). With mode 1 placement is an orbit
   (pitch and yaw in degrees, distance in hundredths), otherwise an x, y, z offset in hundredths. */
void x2_sdvSetCameraParam(SdvCameraParam *camera, int kind, short *placement, int scaled, int mode) {
    Vector4 orbit;
    Vector4 vector;
    SefLinkedContext *request;
    Vector4 *offset;
    float scale;
    float radians;
    int vectorKind;

    vectorKind = -1;
    request = x2_sefGetBattleData();
    scale = 1.0f;
    memset(camera, 0, sizeof(*camera));
    if (scaled != 0) {
        x2_sefInitPartTransform(&x2_sefGlobalTransform, kind, request->kind1Key, request->kind0Key, request->kind5Key);
        if (x2_sefGlobalTransform.scaled != 0) {
            scale = x2_sefGlobalTransform.scale;
        }
    }
    mode &= 0xF;
    camera->offset.vector.x = placement[0];
    camera->offset.vector.y = placement[1];
    camera->offset.vector.z = placement[2];
    camera->offset.vector.w = 1.0f;
    if (mode == 1) {
        /* orbit = (0, 0, distance, 1) turned by yaw and pitch through the vu0 current matrix */
        orbit.x = 0.0f;
        orbit.y = 0.0f;
        orbit.z = 0.0f;
        orbit.w = 1.0f;
        orbit.z = camera->offset.vector.z * 0.01f;
        radians = 0.017453292f;
        x2_vu0SetCurrentRotationY(camera->offset.vector.y * radians);
        x2_vu0RotateCurrentX(camera->offset.vector.x * radians);
        offset = &camera->offset.vector;
        *offset = zgs_vec_apply(x2_vu0CurrentMatrix, orbit);
    } else {
        offset = &camera->offset.vector;
        Vu0SefScaleVectorXYZNI(offset, offset, 0.01f);
    }
    if ((kind & SDV_KEY_SOURCE) && kind != SDV_KEY_SOURCE) {
        camera->object = request->kind1Key;
        camera->part = kind - (SDV_KEY_SOURCE + 1);
    } else if ((kind & SDV_KEY_TARGET) && kind != SDV_KEY_TARGET) {
        camera->object = request->kind0Key;
        camera->part = kind - (SDV_KEY_TARGET + 1);
    } else if ((kind & SDV_KEY_OBJECT1) && kind != SDV_KEY_OBJECT1) {
        camera->object = request->kind5Key;
        camera->part = kind - (SDV_KEY_OBJECT1 + 1);
    } else if (kind == SDV_KEY_SOURCE) {
        camera->object = request->kind1Key;
        camera->part = 1;
        kind = SDV_KEY_SOURCE + 2;
        vectorKind = 1;
    } else if (kind == SDV_KEY_TARGET) {
        camera->object = request->kind0Key;
        camera->part = 1;
        kind = SDV_KEY_TARGET + 2;
        vectorKind = 0;
    } else if (kind == SDV_KEY_OBJECT1) {
        camera->object = request->kind5Key;
        camera->part = 1;
        kind = SDV_KEY_OBJECT1 + 2;
        vectorKind = 5;
    }
    if (vectorKind >= 0) {
        x2_sefGetKindVector(&vector, camera->object, 1, vectorKind);
        if (vector.y != 0.0f) {
            camera->offset.vector.y -= 1.3f;
        } else {
            camera->offset.vector.y -= 7.8f;
        }
    }
    Vu0SefScaleVectorXYZNI(offset, offset, scale);
    x2_sefGetPosition(&camera->point, offset, kind);
}

/* Applies the slots, then clears CAMERA_FLAG_SLOTS_APPLIED so the next camera update re-blends.
   The camera address is taken before the call (kept in $s0); a bare `gameWork.camera.flags &= ...` rebuilds it
   after the call. */
void x2_sdvApplyCameraSlots(int slot_mask, int blend_mode, int ease_mode, int frames) {
    GameWorkCamera *camera = &x2_gameWork.camera;

    x2_cameraApplySlots(slot_mask, blend_mode, ease_mode, frames);
    camera->flags &= ~CAMERA_FLAG_SLOTS_APPLIED;
}

/* Wraps angle (radians) into [0, 2 pi) by subtracting the whole turns its degrees hold. */
float x2_sdvWrapAngle(float angle) {
    float scale = 57.29578f;  /* degrees per radian */
    float range = 6.2831855f; /* one turn */
    int quotient;
    float wrapped;

    quotient = (int)(angle * scale) / 360;
    wrapped = angle - (float)quotient * range;
    if (wrapped < 0.0f) {
        wrapped += range;
    }
    return wrapped;
}

/* Returns angle moved by whole turns towards current (radians): the other way round is taken when the whole
   degrees of the difference exceed 180. */
float x2_sdvNearestAngle(float angle, float current) {
    float wrappedCurrent = x2_sdvWrapAngle(current);
    float delta = x2_sdvWrapAngle(angle) - wrappedCurrent;
    float degrees = ZGS_DOUBLE_TO_FLOAT(__builtin_fabs(delta) * 57.29578f);

    if (degrees == 0.0f) {
        return current;
    }
    if ((int)degrees % 360 > 180) {
        /* the other way round is shorter */
        if (delta > 0.0f) {
            return current - (6.2831855f - degrees * 0.017453292f);
        }
        return current + (6.2831855f - degrees * 0.017453292f);
    }
    return current + delta;
}

/* The track kinds sdvScheduleCamera passes to sdvProgressPrm. */
#define SDV_TRACK_POSITION 0
#define SDV_TRACK_LOOK_AT 1
#define SDV_TRACK_LENS 3
#define SDV_TRACK_SHAKE 0x41

/* The second halfword of a camera key: the ease and blend modes of the slot transition from this key to the
   next; the request log copies it whole (the union: a struct copy comes out as two byte moves,
   the original copies the halfword). */
typedef union SdvKeyModes {
    short word;
    struct {
        unsigned char ease; /* +0x02: the ease mode cameraSlotSetup stores */
        signed char blend;  /* +0x03: the blend mode; nonzero also drives the angles from the positions */
    } mode;
} SdvKeyModes;

/* Bit of a camera key's mode: the look-at follows the object (gameWork.camera.range.anchorIndex). */
#define SDV_CAMERA_MODE_ANCHOR 0x10

/* A key of the look-at (kind 1) and position (kind 0) tracks: 8 halfwords. Every track's key starts with its frame. */
typedef struct SdvCameraKey {
    short frame;        /* +0x00: the key's frame, or a hit wait (SDV_KEY_WAIT_HIT) */
    SdvKeyModes modes;  /* +0x02 */
    short mode;         /* +0x04: sdvSetCameraParam's mode, plus SDV_CAMERA_MODE_ANCHOR */
    short scaled;       /* +0x06 */
    short placement[3]; /* +0x08: sdvSetCameraParam's placement */
    short kind;         /* +0x0E: the object and part the camera orbits */
} SdvCameraKey;

/* A key of the perspective and roll track (kind 3): 4 halfwords, both angles in degrees. */
typedef struct SdvLensKey {
    short frame;
    SdvKeyModes modes;
    short perspective; /* +0x04 */
    short roll;        /* +0x06 */
} SdvLensKey;

/* A key of the shake track (kind 0x41): 6 halfwords; a negative mask leaves the waves as they are. */
typedef struct SdvShakeKey {
    short frame;
    short waveMask;  /* +0x02: bits 0-2 select the waves; its low byte becomes shakeFlags */
    short amplitude; /* +0x04: degrees */
    short period;    /* +0x06 */
    short hold;      /* +0x08 */
    short cycles;    /* +0x0A */
} SdvShakeKey;

/* The last look-at and position keys applied: kind, scale flag and modes of each. */
typedef struct SdvCameraKeyLog {
    short lookAtKind;          /* +0x00 */
    short lookAtScaled;        /* +0x02 */
    short positionKind;        /* +0x04 */
    short positionScaled;      /* +0x06 */
    SdvKeyModes lookAtModes;   /* +0x08 */
    SdvKeyModes positionModes; /* +0x0A */
    unsigned char unmodeled_0C[0x28 - 0x0C];
} SdvCameraKeyLog;

extern SdvCameraKeyLog x2_sdvCameraKeyLog;
/* Minus the distance from the camera position to its look-at point. */
extern float x2_sdvCameraDistance;

/* Distance between two points (m_math.c). */

/* Advances one track to frame: applies the key frame reaches (look-at, position, perspective and roll, or the
   shake waves), then starts the slot transition to the next key; when the key after next is the end marker,
   keyIndex is stepped onto it early (sdvProgressKey leaves it there).
   Returns the key index, SDV_KEY_END when the track is over.
   The key after next is an integer sum with the key size first: with `(short *)next + keySize` (or
   `(unsigned char *)next + keyBytes`) gcc emits `addu $2,$20,$3` for the original's `addu $2,$3,$20`. */
int x2_sdvProgressPrm(int kind, SdvScheduleChannel *channel, int keySize, int frame) {
    SdvCameraParam param;
    Vector4 angles;
    GameWorkCamera *camera;
    short *keys = channel->keys;
    SdvCameraKey *key;
    int keyBytes; /* a key's size in bytes */
    SdvCameraKey *next;
    SdvCameraKey *after;
    SdvLensKey *lensKey;
    SdvLensKey *lensNext;
    SdvShakeKey *shakeKey;
    unsigned int index;
    int remaining;         /* frames from key to next */
    signed char blend;     /* key's blend mode while applying it */
    signed char blendMode; /* key's blend and ease modes, read again for the slot transition */
    unsigned char easeMode;
    CameraWave *wave;
    float amplitude; /* the shake key's amplitude in radians */
    int bit;
    int i;

    index = x2_sdvProgressKey(keys, &channel->keyIndex, keySize, frame);
    if (index < SDV_KEY_END) {
        camera = &x2_gameWork.camera;
        key = (SdvCameraKey *)&keys[index * keySize];
        keyBytes = keySize * sizeof(short);
        next = (SdvCameraKey *)((unsigned char *)key + keyBytes);
        remaining = next->frame - key->frame;
        if (key->frame & SDV_KEY_WAIT_HIT) {
            if ((next->frame & SDV_KEY_WAIT_HIT) == 0) {
                remaining = next->frame - frame + 1;
            } else {
                remaining = 0;
            }
        }
        if (kind == SDV_TRACK_SHAKE) {
            shakeKey = (SdvShakeKey *)key;
            if (shakeKey->waveMask >= 0) {
                camera->shakeFlags = shakeKey->waveMask;
                for (i = 0; i < 3; i++) {
                    bit = 1 << i;
                    if (shakeKey->waveMask & bit) {
                        if (bit & 1) {
                            wave = &camera->waves[0];
                        } else if (bit & 2) {
                            wave = &camera->waves[1];
                        } else if (bit & 4) {
                            wave = &camera->waves[2];
                        } else {
                            wave = 0;
                        }
                        if (wave != 0) {
                            amplitude = (float)shakeKey->amplitude * 0.017453292f * 0.05f;
                            wave->period = shakeKey->period;
                            wave->hold = shakeKey->hold;
                            wave->remaining = shakeKey->cycles;
                            wave->value = amplitude;
                            if (shakeKey->cycles != 0) {
                                wave->step = zgs_console_div(amplitude, (float)shakeKey->cycles);
                            } else {
                                wave->step = 0.0f;
                            }
                        }
                    }
                }
            }
        } else {
            blend = key->modes.mode.blend;
            if (kind == SDV_TRACK_LOOK_AT) {
                if (index == 0) {
                    /* the first look-at key resets the camera when the studio camera's state is 4, then restores
                       that state */
                    XglCamera *studio = x2_xglStudioGetActiveCamera();
                    unsigned int state = studio->state;

                    if (state == 4) {
                        x2_cameraInit();
                    }
                    studio->state = state;
                }
                x2_sdvCameraKeyLog.lookAtKind = key->kind;
                x2_sdvCameraKeyLog.lookAtScaled = key->scaled;
                x2_sdvCameraKeyLog.lookAtModes.word = key->modes.word;
                x2_sdvSetCameraParam(&param, key->kind, key->placement, key->scaled, key->mode);
                camera->slot[0].duration = 0.0f;
                camera->slot[0].progress = 0.0f;
                camera->slot[0].fraction = 0.0f;
                if ((key->mode & SDV_CAMERA_MODE_ANCHOR) && param.object != 0) {
                    camera->range.anchorIndex = x2_sb_ref(param.object);
                    camera->range.anchorSubIndex = param.part;
                    camera->range.lookAt.x = param.point.x;
                    camera->range.lookAt.y = param.point.y;
                    camera->range.lookAt.z = param.point.z;
                    camera->range.offset.x = param.offset.vector.x;
                    camera->range.offset.y = param.offset.vector.y;
                    camera->range.offset.z = param.offset.vector.z;
                    camera->range.offset.w = 1.0f;
                    camera->to.lookAt.x = param.point.x;
                    camera->to.lookAt.y = param.point.y;
                    camera->to.lookAt.z = param.point.z;
                    camera->fromOffset.x = param.offset.vector.x;
                    camera->fromOffset.y = param.offset.vector.y;
                    camera->fromOffset.z = param.offset.vector.z;
                    camera->fromOffset.w = 1.0f;
                } else {
                    camera->range.anchorIndex = -1;
                    camera->range.lookAt.x = param.point.x;
                    camera->range.lookAt.y = param.point.y;
                    camera->range.lookAt.z = param.point.z;
                    camera->to.lookAt.x = param.point.x;
                    camera->to.lookAt.y = param.point.y;
                    camera->to.lookAt.z = param.point.z;
                }
            } else if (kind == SDV_TRACK_POSITION) {
                x2_sdvCameraKeyLog.positionKind = key->kind;
                x2_sdvCameraKeyLog.positionScaled = key->scaled;
                x2_sdvCameraKeyLog.positionModes.word = key->modes.word;
                x2_sdvSetCameraParam(&param, key->kind, key->placement, key->scaled, key->mode);
                camera->slot[1].duration = 0.0f;
                camera->slot[1].progress = 0.0f;
                camera->range.cameraPosition.x = param.point.x;
                camera->range.cameraPosition.y = param.point.y;
                camera->range.cameraPosition.z = param.point.z;
                camera->slot[1].fraction = 0.0f;
                x2_sdvCameraDistance = -x2_MMathCalcDist(&camera->range.cameraPosition, &camera->range.lookAt);
                if (blend != 0) {
                    x2_cameraAnglesBetween(&angles, &camera->range.lookAt, &camera->range.cameraPosition);
                    camera->range.angles.x = angles.x;
                    camera->range.angles.y = angles.y;
                    camera->range.angles.w = angles.w;
                } else {
                    camera->range.angles.x = 0.0f;
                    camera->range.angles.y = 0.0f;
                    camera->range.angles.w = 0.0f;
                }
            } else if (kind == SDV_TRACK_LENS) {
                lensKey = (SdvLensKey *)key;
                camera->slot[2].duration = 0.0f;
                camera->slot[2].progress = 0.0f;
                camera->slot[2].fraction = 0.0f;
                camera->slot[3].duration = 0.0f;
                camera->slot[3].progress = 0.0f;
                camera->slot[3].fraction = 0.0f;
                camera->range.cameraPosition.w = (float)lensKey->perspective * 0.017453292f;
                camera->range.lookAt.w = (float)lensKey->roll * 0.017453292f;
            }
            if (remaining >= 2 && next->frame < SDV_KEY_END) {
                blendMode = key->modes.mode.blend;
                easeMode = key->modes.mode.ease;
                if (kind == SDV_TRACK_LOOK_AT) {
                    x2_sdvSetCameraParam(&param, next->kind, next->placement, key->scaled, next->mode);
                    if ((next->mode & SDV_CAMERA_MODE_ANCHOR) && param.object != 0) {
                        camera->to.lookAt.x = param.point.x;
                        camera->to.lookAt.y = param.point.y;
                        camera->to.lookAt.z = param.point.z;
                        camera->fromOffset.x = param.offset.vector.x;
                        camera->fromOffset.y = param.offset.vector.y;
                        camera->fromOffset.z = param.offset.vector.z;
                        camera->fromOffset.w = 1.0f;
                    } else {
                        camera->to.lookAt.x = param.point.x;
                        camera->to.lookAt.y = param.point.y;
                        camera->to.lookAt.z = param.point.z;
                        camera->range.anchorIndex = -1;
                        x2_sdvApplyCameraSlots(1, blendMode, easeMode, remaining);
                    }
                } else if (kind == SDV_TRACK_POSITION) {
                    x2_sdvSetCameraParam(&param, next->kind, next->placement, key->scaled, next->mode);
                    camera->to.position.x = param.point.x;
                    camera->to.position.y = param.point.y;
                    camera->to.position.z = param.point.z;
                    if (blendMode != 0) {
                        x2_cameraAnglesBetween(&angles, &camera->to.lookAt, &camera->to.position);
                        camera->range.angles.x = x2_sdvWrapAngle(camera->range.angles.x);
                        camera->range.angles.y = x2_sdvWrapAngle(camera->range.angles.y);
                        camera->to.angles.x = x2_sdvNearestAngle(angles.x, camera->range.angles.x);
                        camera->to.angles.y = x2_sdvNearestAngle(angles.y, camera->range.angles.y);
                        camera->to.angles.w = angles.w;
                    } else {
                        camera->to.angles.x = 0.0f;
                        camera->to.angles.y = 0.0f;
                        camera->to.angles.w = 0.0f;
                    }
                    x2_sdvApplyCameraSlots(2, blendMode, easeMode, remaining);
                } else if (kind == SDV_TRACK_LENS) {
                    lensKey = (SdvLensKey *)key;
                    lensNext = (SdvLensKey *)next;
                    if (lensNext->perspective != lensKey->perspective) {
                        camera->to.position.w = (float)lensNext->perspective * 0.017453292f;
                        x2_sdvApplyCameraSlots(4, blendMode, easeMode, remaining);
                    }
                    if (lensNext->roll != lensKey->roll) {
                        camera->to.lookAt.w = (float)lensNext->roll * 0.017453292f;
                        x2_sdvApplyCameraSlots(8, blendMode, easeMode, remaining);
                    }
                }
                after = (SdvCameraKey *)((unsigned char *)next + keyBytes);
                if (after->frame == SDV_KEY_END) {
                    /* the key after next is the end marker: step onto it now */
                    channel->keyIndex++;
                }
            }
        }
    }
    return index;
}

extern s16 x2__sefBattleMode;

/* Advances the four tracks of a schedule to frame; returns how many of the look-at and position tracks applied
   their first key (key index 0) on this frame. */
int x2_sdvScheduleCamera(SdvCameraSchedule *schedule, int frame) {
    int started = 0;

    if (x2__sefBattleMode == 0) {
        return 0;
    }
    if (schedule == 0 || schedule->camera == 0) {
        return 0;
    }
    if (schedule->channels[1].keys != 0) {
        if (x2_sdvProgressPrm(SDV_TRACK_LOOK_AT, &schedule->channels[1], 8, frame) == 0) {
            started++;
        }
    }
    if (schedule->channels[0].keys != 0) {
        if (x2_sdvProgressPrm(SDV_TRACK_POSITION, &schedule->channels[0], 8, frame) == 0) {
            started++;
        }
    }
    if (schedule->channels[2].keys != 0) {
        x2_sdvProgressPrm(SDV_TRACK_LENS, &schedule->channels[2], 4, frame);
    }
    if (schedule->channels[3].keys != 0) {
        x2_sdvProgressPrm(SDV_TRACK_SHAKE, &schedule->channels[3], 6, frame);
    }
    return started;
}

/* (0, 0, 0, 1): the point sdvTransOffset projects and the offset sdvExecSpecial asks sefGetPoint for. */
const AlignedVector4 x2_sdvOriginPoint = {0.0f, 0.0f, 0.0f, 1.0f};

/* The quadword helpers of the vector code. */
/* *destination = *source, sixteen bytes. */
static inline void SdvCopyQuadword(void *destination, const void *source) {
    memcpy(destination, source, 16);
}

/* destination = (float) source, all four lanes. */
static inline void SdvIntToFloatVector(Vector4 *destination, const int *source) {
    destination->x = (float)source[0];
    destination->y = (float)source[1];
    destination->z = (float)source[2];
    destination->w = (float)source[3];
}

/* destination.xyz = first.xyz * second.xyz, w keeps first's. */
static inline void SdvMulVectorXYZ(Vector4 *destination, const Vector4 *first, const Vector4 *second) {
    Vector4 result = *first;

    result.x = first->x * second->x;
    result.y = first->y * second->y;
    result.z = first->z * second->z;
    *destination = result;
}

/* The translation row (row 3) of a matrix as a point with w = 1. */
static inline void SdvGetTranslation(Vector4 *destination, Matrix4 *matrix) {
    destination->x = (*matrix)[3][0];
    destination->y = (*matrix)[3][1];
    destination->z = (*matrix)[3][2];
    destination->w = 1.0f;
}

/* Part kinds with this bit take their position from the matrix the caller passes (when it passes one) instead of from
   sefGetPosition. */
#define SDV_PART_USES_MATRIX 0x40

/*
 * Projects offset (hundredths, relative to the part, or to matrix when the part has bit 0x40) to the screen:
 * screen gets the fixed-point position minus the screen origin and the depth in z, scale (a point on input)
 * its projected extent from the position. Part 8 is already a screen position. Returns 0 when clipped.
 */
int x2_sdvTransOffset(int *screen, int *offset, int part, int depth, Vector4Elements *scale, int argument,
                   Matrix4 *matrix) {
    Vector4 point;
    Vector4 local;
    Matrix4 cameraMatrix;
    Matrix4 projection;
    int edge[4];
    XglCamera *camera;
    SefLinkedContext *request;
    Matrix4 *view;
    int useMatrix;
    int deltaX;
    int deltaY;

    if (part == 8) {
        SdvCopyQuadword(screen, offset);
        screen[2] = depth << 8;
        screen[0] += 0x100;
        screen[1] += 0xE0;
        return 1;
    }
    camera = x2_xglStudioGetActiveCamera();
    request = x2_sefGetBattleData();
    view = &camera->volume[0].viewMatrix;
    useMatrix = 0;
    if (matrix != 0 && (part & SDV_PART_USES_MATRIX)) {
        useMatrix = 1;
    }
    SdvIntToFloatVector(&local, offset);
    Vu0SefScaleVectorXYZNI(&local, &local, 0.01f);
    local.w = 1.0f;
    x2_sefCalcInvView(&cameraMatrix);
    x2_MMathMulMatrix(&projection, view, &cameraMatrix);
    if (useMatrix) {
        x2_MMathApplyMatrix(&point, matrix, &local);
    } else {
        x2_sefGetPosition(&point, &local, part);
    }
    if (argument != 0) {
        x2_sefInitPartTransform(&x2_sefGlobalTransform, part, request->kind1Key, request->kind0Key, request->kind5Key);
        if (useMatrix) {
            SdvGetTranslation(&x2_sefGlobalTransform.position, matrix);
            Vu0MMathSetTranslation(&x2_sefGlobalTransform.matrix, &x2_sefGlobalTransform.position);
        }
        if (x2_sefGlobalTransform.scaled != 0) {
            x2_MMathMulMatrix(&cameraMatrix, view, &x2_sefGlobalTransform.matrix);
            x2_MMathScaleMatrixRotS(&projection, &projection, x2_sefGlobalTransform.scale);
            Vu0SefSubVectorXYZ(&point, &point, &x2_sefGlobalTransform.position);
            view = &cameraMatrix;
        }
    }
    x2_MMathApplyMatrix((Vector4 *)projection[3], view, &point);
    if (x2_MMathRotTransPersClip((Vector4 *)screen, camera, &projection, &x2_sdvOriginPoint) != 0) {
        return 0;
    }
    x2_MMathRotTransPersClip((Vector4 *)edge, camera, &projection, &scale->vector);
    deltaX = screen[0] - edge[0];
    scale->component[0] = (deltaX < 0 ? -deltaX : deltaX) >> 4;
    deltaY = screen[1] - edge[1];
    scale->component[1] = (deltaY < 0 ? -deltaY : deltaY) >> 4;
    if (x2_sRender.reso.frame_width > 512) {
        screen[0] = 256 + (int)((float)((screen[0] >> 4) - 0x800) * 512.0f / (float)x2_sRender.reso.frame_width);
    } else {
        screen[0] = (screen[0] >> 4) - 0x700;
    }
    screen[1] = (screen[1] >> 4) - 0x720;
    if (depth != 0) {
        screen[2] += depth << 8;
        if (screen[2] > 0xF00000) {
            screen[2] = 0xF00000;
        }
    }
    return 1;
}

/* Reset: zeroes the slot flags and every special record, then gifStateClearModeHook. */
void x2_sdvResetSpecialWork(void) {
    memset(_sdvSpecialBuf, 0, sizeof(_sdvSpecialBuf));
    memset(sdvSpecialTable, 0, sizeof(sdvSpecialTable));
    x2_gifStateClearModeHook();
}

void x2_sdvClearSpecialWork(void) {
    int i;

    for (i = 0; i < 8; i++) {
        if (_sdvSpecialBuf[i] != 0) {
            x2_GameDefocusSet(i, 0, 0);
            _sdvSpecialBuf[i] = 0;
        }
    }
}

int x2_sdvAllocSpecialWork(int kind) {
    int slot;

    if (kind == 0) {
        if (_sdvSpecialBuf[0] == 0) {
            _sdvSpecialBuf[0] = 1;
            return 0;
        }
        return -1;
    }

    for (slot = 1; slot < 8; slot++) {
        if (_sdvSpecialBuf[slot] == 0) {
            _sdvSpecialBuf[slot] = 1;
            return slot;
        }
    }
    return -1;
}

/* Finds a free special record (index 1..31); 0 when none is free. */
int x2_sdvFindFreeSpecialWork(void) {
    int slot;

    for (slot = 1; slot < 0x20; slot++) {
        if (sdvSpecialTable[slot].table == 0) {
            return slot;
        }
    }
    return 0;
}

/* Clears the record of one special slot; slot 0 is kept. */
void x2_sdvClearSpecialRecord(int slot) {
    if (slot > 0) {
        memset(&sdvSpecialTable[slot], 0, sizeof(SdvSpecialWork));
    }
}

/* Bits of SdvSpecialWork.flags. */
#define SDV_FLAG_ALPHA_TYPE 0x03
#define SDV_FLAG_FBP_SHIFT 4
#define SDV_FLAG_MODE_SET_SHIFT 6
#define SDV_FLAG_MODE_SET (1 << SDV_FLAG_MODE_SET_SHIFT)

/* The number of slots a special lists. */
#define SDV_SPECIAL_SLOT_COUNT 6

/* Kinds from this one on are screen effects (kinds 10-15); they interpolate all four size halfwords of a key. */
#define SDV_SPECIAL_KIND_SCREEN 10
#define SDV_SPECIAL_SCREEN_KINDS 6

/* Frees the special slots an owner lists; a screen-effect record (kinds 10-15) with no key decrease, or of
   kind 13, also clears the gifState mode value. */
void x2_sdvFreeSpecialSlots(SdvSpecial *special) {
    int i;
    int slot;
    SdvSpecialWork *record;
    unsigned int kind;
    signed char *position;

    if (special == 0 || special->sequence.keys == 0) {
        return;
    }
    /* The first row test reads the position through its address: read as special->sequence.position, the compiler
       shares this load with the one that ends each pass of the loop, which the original reloads every time. */
    position = &special->sequence.position;
    i = 0;
    if (*position <= 0) {
        return;
    }
    do {
        slot = special->slotIds[i];
        if (slot > 0) {
            record = &sdvSpecialTable[slot];
            special->slotIds[i] = 0;
            if (record->table != 0) {
                kind = record->table->kind & 0xFF;
                if (kind - SDV_SPECIAL_KIND_SCREEN < SDV_SPECIAL_SCREEN_KINDS) {
                    if (record->key.decrease == 0 || kind == 13) {
                        x2_gifStateClearModeHook();
                    }
                }
                record->table = 0;
                record->flags &= ~SDV_FLAG_MODE_SET;
                x2_sdvClearSpecialRecord(slot);
            }
        }
        i++;
        if (i >= special->sequence.position) {
            break;
        }
    } while (i < SDV_SPECIAL_SLOT_COUNT);
}

/* One step of a key interpolation: from + (to - from) * blend / 256, rounded; from itself when both are equal. */
#define SDV_LERP(from, to, blend) ((to) == (from) ? (from) : ((((to) - (from)) * (blend) + 0x80) >> 8) + (from))

/* The SdvSpecialWork.flags of a table: bits 0-3 are modes bits 0-3 ORed with bits 4-7, bits 4-7 are modes bits 8-11. */
static inline int sdvSpecialFlags(short modes) {
    return (modes >> 4) | (modes & 0xF);
}

/* Runs one special: every row its sequence reaches takes a free special record (the row names the record's
   table), then the key of each slot's record is interpolated and its frame counted. A key followed by a frame
   above SDV_KEY_END frees the record once its frame is passed; a following SDV_KEY_END holds the key. */
void x2_sdvExecSpecial(SdvSpecial *special, const void *base) {
    AlignedVector4 point;
    SdvSpecialWork *record;
    SdvSpecialTable *table;
    SdvKeyBytes *keys;
    SdvSpecialKey *key;
    SdvSpecialKey *next;
    Matrix4 *matrix;
    unsigned int step;
    int kind;
    int blend;
    int i;
    int j;
    short *fromSize;
    short *toSize;
    short *size;

    if (special == 0 || special->sequence.keys == 0) {
        return;
    }
    step = x2_sdvExecSeqTbl(&special->sequence);
    while (step < SDV_KEY_END) {
        for (i = 0; i < SDV_SPECIAL_SLOT_COUNT; i++) {
            if (special->slotIds[i] <= 0 && (special->slotIds[i] = x2_sdvFindFreeSpecialWork()) > 0) {
                record = &sdvSpecialTable[special->slotIds[i]];
                record->table = (SdvSpecialTable *)x2_scGetImmAdrImmIdx2(
                    base, (unsigned short *)(special->sequence.keys + step * special->sequence.stride), 1);
                record->frame = 0;
                record->keyIndex = 0;
                record->flags = sdvSpecialFlags(record->table->modes);
                record->decreaseWait = 1;
                record->clip = 0;
                if (record->table != 0) {
                    matrix = x2_sefGetPoint(&point, &x2_sdvOriginPoint, record->table->part);
                    if (matrix != 0) {
                        record->clip = 1;
                        QuadwordCopyMatrixT0(record->matrix, matrix);
                    } else {
                        record->clip = 0;
                        Vu0CopyUnitMatrix(&record->matrix, &x2_MMathUnitMatrix);
                    }
                }
                break;
            }
        }
        if (i == SDV_SPECIAL_SLOT_COUNT) {
            break;
        }
        step = x2_sdvCheckSeqKey(&special->sequence);
    }

    for (i = 0; i < special->sequence.position && i < SDV_SPECIAL_SLOT_COUNT; i++) {
        record = &sdvSpecialTable[special->slotIds[i]];
        table = record->table;
        if (table == 0) {
            continue;
        }
        kind = table->kind & 0xFF;
        keys = table->keys;
        key = &keys[record->keyIndex].key;
        next = key + 1;
        if (key->frame != SDV_KEY_END && record->frame >= key->frame) {
            if (record->frame > key->frame && next->frame > SDV_KEY_END) {
                if (kind >= SDV_SPECIAL_KIND_SCREEN && kind < SDV_SPECIAL_KIND_SCREEN + 6 &&
                    record->key.decrease == 0) {
                    x2_gifStateClearModeHook();
                }
                record->table = 0;
                record->flags &= ~SDV_FLAG_MODE_SET;
                x2_sdvClearSpecialRecord(special->slotIds[i]);
                special->slotIds[i] = 0;
                continue;
            }
            if (next->frame >= SDV_KEY_END) {
                record->key = *key;
                record->decreaseWait = 1;
            } else if (key->frame != next->frame) {
                blend = ((record->frame - key->frame) << 8) / (next->frame - key->frame);
                record->key.depth = SDV_LERP(key->depth, next->depth, blend);
                record->key.color[0] = SDV_LERP(key->color[0], next->color[0], blend);
                record->key.color[1] = SDV_LERP(key->color[1], next->color[1], blend);
                record->key.color[2] = SDV_LERP(key->color[2], next->color[2], blend);
                record->key.color[3] = SDV_LERP(key->color[3], next->color[3], blend);
                record->key.x = SDV_LERP(key->x, next->x, blend);
                record->key.y = SDV_LERP(key->y, next->y, blend);
                /* z moves toward the next key's intensity (as the original does) once the two z differ. */
                record->key.z =
                    next->z == key->z ? key->z : (((next->intensity - key->z) * blend + 0x80) >> 8) + key->z;
                record->key.intensity = SDV_LERP(key->intensity, next->intensity, blend);
                record->key.decrease = key->decrease;
                if (record->decreaseWait < 0) {
                    record->decreaseWait = 1;
                }
                if (kind >= SDV_SPECIAL_KIND_SCREEN) {
                    fromSize = &key->width;
                    toSize = &next->width;
                    size = &record->key.width;
                    for (j = 0; j < 4; j++) {
                        size[j] = SDV_LERP(fromSize[j], toSize[j], blend);
                    }
                } else {
                    record->key.width = SDV_LERP(key->width, next->width, blend);
                    record->key.height = SDV_LERP(key->height, next->height, blend);
                }
            }
        }
        if (record->frame < SDV_KEY_END) {
            record->frame++;
            if (record->frame >= next->frame) {
                record->decreaseWait = -1;
                record->keyIndex++;
            }
        }
    }
}

/* sefActiveOwnerKey value while a battle runs: the clip matrix is used and boxes stay square. */
#define SDV_BATTLE_MODE 0x1012F003

/* The 512x448 screen in pixels. */
#define SDV_SCREEN_WIDTH 0x200
#define SDV_SCREEN_HEIGHT 0x1C0

/* Depth of a kind-6 key without a depth: the far plane. */
#define SDV_DEPTH_FAR 0xFFFFF8

extern int x2_sefActiveOwnerKey;
extern short x2_sdvDefocusSizeSteps[9];

#define SDV_SET_COLOR(rgba, source)                                                                                    \
    ((rgba).channel.red = (source)->color[0], (rgba).channel.green = (source)->color[1],                               \
     (rgba).channel.blue = (source)->color[2], (rgba).channel.alpha = (source)->color[3], (rgba).word)

/* Normalizes a vector in place. */
static inline void *sdvNormalize(Vector4 *vector) {
    return x2_MMathNormalizeVector2(vector, vector);
}

/* Draws the slots of one special: sdvTransOffset per slot, GameDefocusSet when allocated. */
void x2_sdvDrawSpecial(SdvSpecial *special) {
    int defocusParams[16];
    Vector4Elements scale;
    int offset[4];
    int screen[4];
    int slotIndex;

    for (slotIndex = 0; slotIndex < special->sequence.position && slotIndex < SDV_SPECIAL_SLOT_COUNT; slotIndex++) {
        SdvSpecialWork *record = &sdvSpecialTable[special->slotIds[slotIndex]];
        SdvSpecialTable *table = record->table;
        SdvSpecialKey *key;
        SdvKeyBytes *nextKey;
        SdvKeyBytes *keys;
        int inBattle;
        Matrix4 *matrix;
        int kind;
        int argument;
        SdvColor color;
        int defocusSlot;
        int overshoot;
        int sizeStep;
        unsigned int i;
        Vector4Elements *sizeVector;
        int depth;

        if (table == 0) {
            continue;
        }
        kind = table->kind & 0xFF;
        argument = (short)table->kind >> 8;
        keys = table->keys;
        nextKey = &keys[record->keyIndex];
        inBattle = x2_sefActiveOwnerKey == SDV_BATTLE_MODE;
        if (record->clip != 0 && inBattle) {
            matrix = &record->matrix;
        } else {
            matrix = 0;
        }
        defocusParams[0] = 0;
        key = &record->key;
        if (record->frame < nextKey->key.frame) {
            continue;
        }
        switch (kind) {
        case 7: /* box drawn at the projected point, sized by width/height */
            if (key->color[3] == 0) {
                break;
            }
            sizeVector = &scale;
            offset[0] = key->x;
            offset[1] = key->y;
            offset[2] = key->z;
            /* sizeVector = (0, 0, 0, 1) */
            sizeVector->vector.x = 0.0f;
            sizeVector->vector.y = 0.0f;
            sizeVector->vector.z = 0.0f;
            sizeVector->vector.w = 1.0f;
            scale.component[0] = ZGS_DOUBLE_TO_FLOAT(key->width * 0.01);
            scale.component[1] = ZGS_DOUBLE_TO_FLOAT(key->height * 0.01);
            if (x2_sdvTransOffset(screen, offset, table->part, key->depth, sizeVector, argument, matrix) == 0) {
                break;
            }
            if (screen[0] < 0 || screen[1] < 0 || screen[0] >= SDV_SCREEN_WIDTH || screen[1] >= SDV_SCREEN_HEIGHT) {
                break;
            }
            defocusParams[1] = 1;
            defocusParams[0] = 0;
            if (x2_sdvAllocSpecialWork(0) >= 0) {
                x2_GameDefocusSet(0, 2, defocusParams);
            }
            SDV_SET_COLOR(color, key);
            defocusParams[0] = screen[2];
            defocusParams[1] = color.word;
            defocusParams[2] = screen[0];
            defocusParams[3] = screen[1];
            if (record->table->part == 8) {
                defocusParams[4] = key->width;
                defocusParams[5] = key->height;
            } else {
                if (x2_sRender.reso.frame_width > 512) {
                    defocusParams[4] = (int)(scale.component[0] * 512.0f / (float)x2_sRender.reso.frame_width);
                } else {
                    defocusParams[4] = scale.component[0];
                }
                defocusParams[5] = scale.component[1];
                if (record->clip != 0) {
                    /* keep the box inside the screen */
                    overshoot = defocusParams[2] - defocusParams[4];
                    if (overshoot < 0) {
                        defocusParams[4] += overshoot;
                    }
                    overshoot = defocusParams[2] + defocusParams[4] - SDV_SCREEN_WIDTH;
                    if (overshoot > 0) {
                        defocusParams[4] -= overshoot;
                    }
                    overshoot = defocusParams[3] - defocusParams[5];
                    if (overshoot < 0) {
                        defocusParams[5] += overshoot;
                    }
                    overshoot = defocusParams[3] + defocusParams[5] - SDV_SCREEN_HEIGHT;
                    if (overshoot > 0) {
                        defocusParams[5] -= overshoot;
                    }
                    if (x2_sefActiveOwnerKey == SDV_BATTLE_MODE) {
                        if (x2_sRender.reso.frame_width > 512) {
                            int wideHalfX = (int)((float)defocusParams[4] * (float)x2_sRender.reso.frame_width / 512.0f);

                            if ((unsigned int)wideHalfX < (unsigned int)defocusParams[5]) {
                                defocusParams[5] = wideHalfX;
                            }
                            if ((unsigned int)defocusParams[5] < (unsigned int)wideHalfX) {
                                defocusParams[4] =
                                    (int)((float)defocusParams[5] * 512.0f / (float)x2_sRender.reso.frame_width);
                            }
                        } else {
                            if ((unsigned int)defocusParams[4] < (unsigned int)defocusParams[5]) {
                                defocusParams[5] = defocusParams[4];
                            }
                            if ((unsigned int)defocusParams[5] < (unsigned int)defocusParams[4]) {
                                defocusParams[4] = defocusParams[5];
                            }
                        }
                    }
                }
            }
            defocusParams[6] = key->intensity;
            defocusSlot = x2_sdvAllocSpecialWork(1);
            if (defocusSlot > 0) {
                x2_GameDefocusSet(defocusSlot, 7, defocusParams);
            }
            break;
        case 6:
            if (key->color[3] == 0) {
                break;
            }
            defocusParams[1] = 1;
            defocusParams[0] = 0;
            if (x2_sdvAllocSpecialWork(0) >= 0) {
                x2_GameDefocusSet(0, 2, defocusParams);
            }
            depth = key->depth != 0 ? key->depth << 8 : SDV_DEPTH_FAR;
            SDV_SET_COLOR(color, key);
            defocusParams[0] = depth;
            defocusParams[2] = key->x;
            defocusParams[3] = key->y;
            defocusParams[4] = key->width;
            defocusParams[5] = key->height;
            defocusParams[1] = color.word;
            defocusSlot = x2_sdvAllocSpecialWork(1);
            if (defocusSlot > 0) {
                x2_GameDefocusSet(defocusSlot, 6, defocusParams);
            }
            break;
        case 5:
            if (key->color[3] == 0) {
                break;
            }
            defocusParams[0] = key->depth << 8;
            SDV_SET_COLOR(color, key);
            sizeStep = 1;
            defocusParams[1] = color.word;
            defocusParams[2] = key->x;
            defocusParams[3] = key->y;
            defocusParams[4] = key->width;
            defocusParams[5] = key->height;
            for (i = 0; i < 9; i++) {
                if (x2_sdvDefocusSizeSteps[i] >= key->intensity) {
                    sizeStep = x2_sdvDefocusSizeSteps[i];
                    break;
                }
            }
            defocusParams[6] = sizeStep;
            defocusParams[7] = sizeStep;
            defocusSlot = x2_sdvAllocSpecialWork(1);
            if (defocusSlot > 0) {
                x2_GameDefocusSet(defocusSlot, 5, defocusParams);
            }
            break;
        case 3:
            if (key->color[3] == 0) {
                break;
            }
            x2_GameDefocusSet(0, 2, defocusParams);
            defocusParams[0] = key->intensity;
            SDV_SET_COLOR(color, key);
            defocusParams[2] = key->x;
            defocusParams[1] = color.word;
            defocusParams[3] = key->y;
            defocusParams[4] = key->width;
            defocusParams[5] = key->height;
            defocusSlot = x2_sdvAllocSpecialWork(1);
            if (defocusSlot > 0) {
                x2_GameDefocusSet(defocusSlot, 3, defocusParams);
            }
            break;
        case 1:
            if (key->color[3] == 0) {
                break;
            }
            defocusParams[0] = 0;
            defocusParams[3] = SDV_SET_COLOR(color, key);
            defocusParams[1] = key->intensity;
            defocusParams[2] = key->depth << 8;
            defocusParams[4] = key->x;
            defocusParams[5] = key->y;
            defocusParams[6] = key->width;
            defocusParams[7] = key->height;
            defocusSlot = x2_sdvAllocSpecialWork(1);
            if (defocusSlot > 0) {
                x2_GameDefocusSet(defocusSlot, 1, defocusParams);
            }
            break;
        case 4:
            if (key->color[3] == 0) {
                break;
            }
            defocusParams[0] = 1;
            defocusParams[3] = SDV_SET_COLOR(color, key);
            defocusParams[4] = 0;
            defocusParams[5] = 0;
            defocusParams[6] = 0;
            defocusParams[7] = 0;
            defocusParams[1] = 1;
            defocusParams[2] = key->depth << 8;
            defocusSlot = x2_sdvAllocSpecialWork(1);
            if (defocusSlot > 0) {
                x2_GameDefocusSet(defocusSlot, 1, defocusParams);
            }
            break;
        case 9:
            defocusSlot = x2_sdvAllocSpecialWork(1);
            if (defocusSlot > 0) {
                x2_GameDefocusSet(defocusSlot, 9, defocusParams);
            }
            break;
        /* kinds 10-14: screen effects, handed to gifState (kind 10 + mode) */
        case SDV_SPECIAL_KIND_SCREEN:
        case SDV_SPECIAL_KIND_SCREEN + 1:
        case SDV_SPECIAL_KIND_SCREEN + 2:
        case SDV_SPECIAL_KIND_SCREEN + 3:
        case SDV_SPECIAL_KIND_SCREEN + 4: {
            unsigned char modeSet;
            Vector4Elements *vector = &scale;

            offset[0] = key->x;
            offset[1] = key->y;
            offset[2] = key->z;
            Vu0SetOrigin(vector);
            scale.component[0] = key->height * 0.005f;
            scale.component[1] = key->subWindow2 * 0.005f;
            modeSet = (record->flags >> SDV_FLAG_MODE_SET_SHIFT) & 1;
            if (record->decreaseWait > 0 && (modeSet == 0 || key->decrease != 0)) {
                x2_gifStateSetDecrease(key->decrease * (1.0f / 256.0f));
                record->decreaseWait = 0;
            }
            if (modeSet == 0) {
                x2_gifStateSetMode(kind - SDV_SPECIAL_KIND_SCREEN);
                record->flags |= SDV_FLAG_MODE_SET;
            }
            if (x2_sdvTransOffset(screen, offset, record->table->part, key->depth, vector, argument, 0) == 0) {
                break;
            }
            x2_gifStateSetCenter(screen[0], screen[1]);
            x2_gifStateSetEffectAlpha(record->flags & SDV_FLAG_ALPHA_TYPE, key->color[3]);
            x2_gifStateSetFbp((record->flags >> SDV_FLAG_FBP_SHIFT) & 1);
            x2_gifStateSetBlur(key->intensity);
            x2_gifStateSetDepth(screen[2]);
            x2_nmlModelUseSubWindow(0, key->width);
            if (kind == 11 && record->table->part != 8) {
                x2_nmlModelUseSubWindow(2, scale.component[0]);
                x2_nmlModelUseSubWindow(3, scale.component[1]);
                scale.component[0] = key->subWindow3 * 0.005f;
                x2_sdvTransOffset(screen, offset, record->table->part, key->depth, vector, argument, 0);
                x2_nmlModelUseSubWindow(1, scale.component[0]);
            } else {
                x2_nmlModelUseSubWindow(1, key->height);
                x2_nmlModelUseSubWindow(2, key->subWindow2);
                x2_nmlModelUseSubWindow(3, key->subWindow3);
            }
            if (kind == 12) {
                signed char *direction = (signed char *)key->color;

                scale.component[0] = direction[0];
                scale.component[1] = direction[1];
                scale.component[2] = direction[2];
                scale.component[3] = 1.0f;
                sdvNormalize(&scale.vector);
                x2_sefApplyPartTransform(&vector->vector, &vector->vector, record->table->part);
                x2_nmlModelSetMulColor(&scale.vector);
            }
            break;
        }
        }
    }
}

/*
 * The 0x58-byte request an alter is created from: sdvScheduleAlter fills it from an event, sdvCreateAlter
 * copies it into the record at +0xAD0 and sdvExecAlter/sdvDrawAlter read it there.
 */
typedef struct SdvAlterRequest {
    /* +0x00 GS TEX0 of the two images */
    unsigned long long tex0[2];
    SdvSefRequest *sefRequest; /* +0x10 the seven words sdvExecAlter copies into the sef request buffer */
    unsigned char rgba[4];     /* +0x14 */
    unsigned char unmodeled_18[4];
    float length;          /* +0x1C progress added over maxSamples points (each frame length / maxSamples) */
    float imageTime;       /* +0x20 frames the current image has been shown */
    float imageFrames;     /* +0x24 frames each image is shown */
    float life;            /* +0x28 frames left; 2048 never runs out */
    float ringSpacing;     /* +0x2C: distance between the rings of a follow trail */
    float height;          /* +0x30 */
    float minDelta;        /* +0x34 a shorter move keeps the previous delta */
    short parts[2];        /* +0x38 sefGetPosition kinds; with follow set, parts[1] is the heading turn
                              rate in 1/100 */
    short maxSamples;      /* +0x3C points the record grows to: at most 64, 32 with follow set */
    unsigned short shrink; /* +0x3E frames taken per frame once the life is spent */
    short blend;           /* +0x40 */
    short imageCount;      /* +0x42 */
    short mode;            /* +0x44 */
    short image;           /* +0x46 the image drawn, 0..imageCount-1 */
    short layer;           /* +0x48 sdvDrawAlters draws the records of one layer */
    short owner;           /* +0x4A index of the owning effect record; negative for none */
    short follow;          /* +0x4C nonzero: the record trails the part of parts[0] */
    short spread;          /* +0x4E */
    short spin;            /* +0x50 degrees the point angles turn per frame */
    short timeBase;        /* +0x52 */
    short timeStep;        /* +0x54 */
    unsigned char unmodeled_56[2];
} SdvAlterRequest;

/* One alter event row of a sequence (the keys of an SdvSequence read as a record). */
typedef struct SdvAlterEvent {
    unsigned short frame;    /* +0x00 the frame the row starts at (SDV_KEY_ rules) */
    short life;              /* +0x02 */
    unsigned short mode;     /* +0x04 low nibble the mode, the high 12 bits (signed) the follow flag */
    unsigned short blend;    /* +0x06 */
    unsigned short rgba[4];  /* +0x08 the low byte of each */
    short parts[2];          /* +0x10 */
    short maxSamples;        /* +0x14 */
    unsigned short shrink;   /* +0x16 */
    short imageFrames;       /* +0x18 */
    short length;            /* +0x1A */
    short images[2][2];      /* +0x1C the image and the palette index of each pair */
    float ringSpacing;       /* +0x24 */
    float height;            /* +0x28 */
    unsigned short spread;   /* +0x2C */
    unsigned short spin;     /* +0x2E */
    unsigned short timeBase; /* +0x30 */
    unsigned short timeStep; /* +0x32 */
    short minDelta;          /* +0x34 in 1/1000 */
} SdvAlterEvent;

/* An alter record keeps its points in rings of 64 (32 while it trails a part); the mode of an event is its low four
   bits. */
#define SDV_ALTER_POINT_COUNT 64
#define SDV_ALTER_RING_COUNT 32
#define SDV_ALTER_MODE_MASK 0xF

/* The parts kinds whose alters fan out over a table of linked members. */
#define SDV_PART_LINKED_A 0x61
#define SDV_PART_LINKED_B 0x62

/* sef.c declares it without a prototype; sdvScheduleAlter passes a member index (part kind - 0x41). */
int x2_sdvCreateAlter(SdvAlterRequest *request);
/* Zero-terminated lists of the part kinds that parts kinds SDV_PART_LINKED_A and SDV_PART_LINKED_B fan out to. */
extern unsigned short x2_sdvLinkedPartsA[];
extern unsigned short x2_sdvLinkedPartsB[];

/* Builds an alter request from each event the sequence steps onto, then creates it through sdvCreateAlter. */
void x2_sdvScheduleAlter(SdvSequence *sequence, SdvSefRequest *sefRequest, int layer, int recordIndex) {
    SdvAlterRequest request;
    SdvAlterEvent *event;
    SvTypeListEntry *image;
    SvTypeListEntry *palette;
    unsigned short *parts;
    int step;
    int i;
    int partIndex;
    short imageIndex;
    short paletteIndex;
    int psm;
    unsigned short part;

    if (sequence == 0) {
        return;
    }
    if (sequence->keys == 0) {
        return;
    }
    for (step = x2_sdvExecSeqTbl(sequence); (unsigned int)step < SDV_KEY_END; step = x2_sdvCheckSeqKey(sequence)) {
        event = (SdvAlterEvent *)&sequence->keys[step * sequence->stride];
        memset(&request, 0, sizeof(request));
        request.life = event->life;
        request.parts[0] = event->parts[0];
        request.sefRequest = sefRequest;
        request.parts[1] = event->parts[1];
        request.maxSamples = event->maxSamples > SDV_ALTER_POINT_COUNT ? SDV_ALTER_POINT_COUNT : event->maxSamples;
        request.shrink = event->shrink;
        request.mode = event->mode & SDV_ALTER_MODE_MASK;
        request.follow = (short)event->mode >> 4;
        request.blend = event->blend;
        request.rgba[0] = event->rgba[0];
        request.rgba[1] = event->rgba[1];
        request.rgba[2] = event->rgba[2];
        request.rgba[3] = event->rgba[3];
        request.imageFrames = event->imageFrames;
        request.length = event->length;
        request.layer = layer;
        request.owner = recordIndex;
        request.spread = event->spread;
        request.ringSpacing = event->ringSpacing;
        request.spin = event->spin;
        request.height = event->height;
        request.timeBase = event->timeBase;
        request.timeStep = event->timeStep;
        request.minDelta = event->minDelta * 0.001f;
        if (request.follow != 0 && request.maxSamples > SDV_ALTER_RING_COUNT) {
            request.maxSamples = SDV_ALTER_RING_COUNT;
        }
        for (i = 0; i < 2; i++) {
            imageIndex = event->images[i][0];
            paletteIndex = event->images[i][1];
            if (imageIndex >= 0 && paletteIndex >= 0) {
                image = x2_svGetImageListItem(layer, imageIndex);
                palette = x2_svGetImageListItem(layer, paletteIndex);
                if (image != 0 && palette != 0) {
                    psm = image->bitsPerPixel == 8 ? GS_PSMT8 : GS_PSMT4;
                    request.tex0[request.imageCount] =
                        GS_SET_TEX0(image->basePointer, image->bufferWidthPixels >> 6, psm, image->textureWidthExponent,
                                    image->textureHeightExponent, 1, 0, palette->basePointer, 0, 0, 0, 1);
                    request.imageCount++;
                    request.layer = layer;
                }
            }
        }
        part = event->parts[0];
        if ((unsigned int)(part - SDV_PART_LINKED_A) <= SDV_PART_LINKED_B - SDV_PART_LINKED_A) {
            parts = (short)part == SDV_PART_LINKED_A ? x2_sdvLinkedPartsA : x2_sdvLinkedPartsB;
            for (partIndex = 0; parts[partIndex] != 0; partIndex++) {
                if (x2_sefGetLinkedFlag(parts[partIndex] - 0x41) != 0) {
                    request.parts[0] = parts[partIndex];
                    x2_sdvCreateAlter(&request);
                }
            }
        } else {
            x2_sdvCreateAlter(&request);
        }
    }
}

/*
 * One alter record: 0xD40 bytes. The quadword members make the record 16-byte aligned, which is why
 * gcc addresses +0xD38 as +0xD30 + 8 and +0xB18 as +0xB10 + 8.
 */
typedef struct SdvAlter {
    Matrix4 worldMatrix; /* +0x000 */
    Matrix4 matrix;      /* +0x040 */
    /* +0x080 two 64-point rings, one per sef part; when the record trails a part (follow), [0] holds the
       sampled anchors and [1] the ring swung around them */
    SdvVectorView points[2][64];
    AlignedVector4 quats[33];        /* +0x880 heading quaternions, newest first */
    AlignedVector4 heading;          /* +0xA90 */
    AlignedVector4 lastDelta;        /* +0xAA0 */
    AlignedVector4 position;         /* +0xAB0 sdvCreateAlter stores the sefGetPosition result here (lq/sq) */
    AlignedVector4 previousPosition; /* +0xAC0 */
    SdvAlterRequest request;         /* +0xAD0 */
    float texturePhases[64];         /* +0xB28: texture phase of each sample */
    float progress;                  /* +0xC28 */
    float angles[32];                /* +0xC2C */
    unsigned char unmodeled_CAC[0xCB0 - 0xCAC];
    float radii[32]; /* +0xCB0 */
    unsigned char unmodeled_D30[0xD34 - 0xD30];
    short frame;            /* +0xD34 */
    unsigned short index;   /* +0xD36 the point written this frame, 0..63 */
    unsigned short active;  /* +0xD38 */
    unsigned short wrapped; /* +0xD3A set once index has wrapped */
    short serial;           /* +0xD3C */
    unsigned char unmodeled_D3E[0xD40 - 0xD3E];
} SdvAlter;

static SdvAlter sdvAlterTable[49];

/*
 * PORT: the trails between two logic frames (see sefShowBegin in sef.c). A trail takes a sample per logic frame. A
 * picture at the part r below 1 draws the newest sample r of the way from the sample before it, and, when the step
 * kept the count of samples, the oldest drawn one r of the way from the sample that the step dropped, which stays
 * in the ring behind it. A trail that follows a part moves with the place of its matrix. The samples are given back
 * after the draw.
 */
typedef struct SdvAlterShow {
    unsigned long long logic; /* the logic frame kept last, SEF_SHOW_NONE for none */
    unsigned short index;     /* the alter's index and sample count as kept */
    short frame;
    unsigned char head; /* the picture may move the newest sample */
    unsigned char tail; /* and the oldest drawn one */
    unsigned char put;  /* 1: the head is the picture's now, 2: the tail */
    SefShowKept place;  /* a trail that follows a part: the place of its matrix */
    Vector4 headSaved[2];
    Vector4 headShown[2];
    Vector4 tailSaved[2];
    Vector4 tailShown[2];
} SdvAlterShow;

static SdvAlterShow sdvAlterShow[49];
/* The scroll that the picture of the logic frame drew each trail with (sdvDrawAlter). */
static float sdvAlterDrawnProgress[49];

static void sdvAlterShowPlaceValues(SdvAlter *alter, float *values[SEF_SHOW_VALUES_MAX]) {
    int component;

    for (component = 0; component < 3; component++) {
        values[component] = &alter->matrix[3][component];
    }
}

static void sdvAlterShowKeep(int i, unsigned long long logic) {
    SdvAlter *alter = &sdvAlterTable[i];
    SdvAlterShow *show = &sdvAlterShow[i];
    float *values[SEF_SHOW_VALUES_MAX];
    int paired;

    if (alter->active == 0) {
        show->logic = SEF_SHOW_NONE;
        x2_sefShowForget(&show->place);
        return;
    }
    paired = show->logic != SEF_SHOW_NONE && show->logic + 1 == logic;
    show->head = 0;
    show->tail = 0;
    if (alter->request.follow != 0) {
        sdvAlterShowPlaceValues(alter, values);
        x2_sefShowKeep(&show->place, values, 3, logic);
    } else if (paired && alter->index == ((show->index + 1) & (SDV_ALTER_POINT_COUNT - 1)) && alter->frame >= 2) {
        show->head = 1;
        show->tail = alter->frame == show->frame && alter->frame < SDV_ALTER_POINT_COUNT &&
                     (alter->wrapped != 0 || alter->index > alter->frame);
    }
    show->logic = logic;
    show->index = alter->index;
    show->frame = alter->frame;
}

static void sdvAlterShowSample(Vector4 *sample, const Vector4 *from, float r) {
    sample->x = from->x + (sample->x - from->x) * r;
    sample->y = from->y + (sample->y - from->y) * r;
    sample->z = from->z + (sample->z - from->z) * r;
}

static int sdvAlterShowSame(const Vector4 *a, const Vector4 *b) {
    return memcmp(a, b, sizeof(float) * 3) == 0;
}

static void sdvAlterShowPut(int i, unsigned long long logic, float r) {
    SdvAlter *alter = &sdvAlterTable[i];
    SdvAlterShow *show = &sdvAlterShow[i];
    float *values[SEF_SHOW_VALUES_MAX];
    int newest = (alter->index - 1) & (SDV_ALTER_POINT_COUNT - 1);
    int j;

    show->put = 0;
    if (alter->active == 0 || show->logic != logic) {
        return;
    }
    if (alter->request.follow != 0) {
        sdvAlterShowPlaceValues(alter, values);
        x2_sefShowPut(&show->place, values, 3, r);
        return;
    }
    if (show->head && alter->index == show->index && alter->frame == show->frame) {
        for (j = 0; j < 2; j++) {
            Vector4 *sample = &alter->points[j][newest].vector;

            show->headSaved[j] = *sample;
            sdvAlterShowSample(sample, &alter->points[j][(newest - 1) & (SDV_ALTER_POINT_COUNT - 1)].vector, r);
            show->headShown[j] = *sample;
        }
        show->put |= 1;
    }
    if (show->tail && alter->index == show->index && alter->frame == show->frame) {
        const int oldest = (newest - alter->frame + 1) & (SDV_ALTER_POINT_COUNT - 1);
        const int dropped = (newest - alter->frame) & (SDV_ALTER_POINT_COUNT - 1);

        for (j = 0; j < 2; j++) {
            Vector4 *sample = &alter->points[j][oldest].vector;

            show->tailSaved[j] = *sample;
            sdvAlterShowSample(sample, &alter->points[j][dropped].vector, r);
            show->tailShown[j] = *sample;
        }
        show->put |= 2;
    }
}

static void sdvAlterShowTake(int i) {
    SdvAlter *alter = &sdvAlterTable[i];
    SdvAlterShow *show = &sdvAlterShow[i];
    float *values[SEF_SHOW_VALUES_MAX];
    int newest = (alter->index - 1) & (SDV_ALTER_POINT_COUNT - 1);
    int j;

    if (show->place.put != 0) {
        sdvAlterShowPlaceValues(alter, values);
        x2_sefShowTake(&show->place, values, 3);
    }
    /* The tail first: with two samples drawn the oldest one is the sample before the newest. */
    if (show->put & 2) {
        const int oldest = (newest - alter->frame + 1) & (SDV_ALTER_POINT_COUNT - 1);

        for (j = 0; j < 2; j++) {
            if (sdvAlterShowSame(&alter->points[j][oldest].vector, &show->tailShown[j])) {
                alter->points[j][oldest].vector = show->tailSaved[j];
            }
        }
    }
    if (show->put & 1) {
        for (j = 0; j < 2; j++) {
            if (sdvAlterShowSame(&alter->points[j][newest].vector, &show->headShown[j])) {
                alter->points[j][newest].vector = show->headSaved[j];
            }
        }
    }
    show->put = 0;
}

static void sdvAlterShowForget(int i) {
    sdvAlterShow[i].logic = SEF_SHOW_NONE;
    sdvAlterShow[i].put = 0;
    x2_sefShowForget(&sdvAlterShow[i].place);
}

/* Zeroes one alter record (sdvInitAlter). */
void x2_sdvInitAlter(SdvAlter *alter) {
    x2_sefMemZero(alter, sizeof(*alter));
}

#define SDV_ALTER_COUNT 49
#define SDV_DEG_TO_RAD 0.017453292f
#define SDV_PI 3.1415927f
/* The noise vector sefNoiseNextVector returns is in [-0.5, 0.5): scaled to +-5 degrees around each axis. */
#define SDV_ALTER_NOISE_ANGLE 0.17453292f
/* The random radius offset of the trailing ring, in units; its timeBase/timeStep radii are in 1/1000. */
#define SDV_ALTER_RADIUS_RANDOM 0.1f
#define SDV_ALTER_RADIUS_UNIT 0.001f

extern int x2_sdvAlterSerial;

/*
 * Takes the first free alter record, stamps a serial and copies the request in; returns index | serial << 16,
 * -1 when every record is taken. A trailing record (follow) also gets its start position, a slightly
 * noisy world matrix, its heading quaternions and the angle and radius of each ring point.
 */
int x2_sdvCreateAlter(SdvAlterRequest *request) {
    AlignedVector4 position;
    AlignedVector4 noise;
    SdvAlter *alter;
    int i;
    int k;
    int maxSamples;
    float radius;
    float angle;

    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        if (sdvAlterTable[i].active == 0) {
            alter = &sdvAlterTable[i];
            /* PORT: a trail taken anew shows its samples at once. */
            sdvAlterShowForget(i);
            x2_sdvAlterSerial++;
            x2_sdvAlterSerial &= 0xFF;
            alter->request = *request;
            alter->active = 1;
            alter->serial = x2_sdvAlterSerial;
            alter->frame = 0;
            alter->index = 0;
            alter->progress = 0.0f;
            if (request->follow != 0) {
                maxSamples = request->maxSamples;
                radius = x2_sefRandf() * SDV_ALTER_RADIUS_RANDOM;
                x2_sefGetPosition(&position, 0, request->parts[0]);
                QuadwordCopyT0(&alter->position, &position);
                QuadwordCopyT0(&alter->previousPosition, &position);
                x2_sefNoiseNextVector(&noise);
                noise.x *= SDV_ALTER_NOISE_ANGLE;
                noise.y *= SDV_ALTER_NOISE_ANGLE;
                noise.z *= SDV_ALTER_NOISE_ANGLE;
                x2_MMathRotateMatrixXYZ(&alter->worldMatrix, 0, &noise);
                QuadwordCopyT0(&alter->heading, &x2_sdvAlterForward);
                SdvCopyQuadword(&alter->lastDelta, &x2_sdvAlterStartDelta);
                for (k = 0; k < SDV_ALTER_RING_COUNT; k++) {
                    SdvMulVectorXYZ(&alter->quats[k], &alter->quats[k], &x2_sdvAlterMirrorXY);
                    x2_MMathQuatBetweenVectors(&alter->quats[k], &alter->quats[k], &x2_sdvAlterForward);
                }
                angle = x2_sefRandf() * SDV_PI;
                /* maxSamples + 1 passes, as in the original: with maxSamples 64 the last one is one element past the
                   ring. */
                for (k = 0; k <= maxSamples; k++) {
                    SdvVectorView *anchor = &alter->points[0][k];

                    Vu0SetOrigin(anchor);
                    Vu0SetOrigin(&alter->points[1][k]);
                    anchor->vector.z = (float)-k * alter->request.ringSpacing;
                    alter->angles[k] = (float)(alter->request.spread / maxSamples * k) * SDV_DEG_TO_RAD + angle;
                    alter->radii[k] =
                        radius + (float)(alter->request.timeBase + k * alter->request.timeStep) * SDV_ALTER_RADIUS_UNIT;
                }
            }
            return (x2_sdvAlterSerial << 16) | i;
        }
    }
    return -1;
}

/* Zeroes one alter record (same code as sdvInitAlter; the callers tell them apart). */
void x2_sdvDestroyAlter(SdvAlter *alter) {
    x2_sefMemZero(alter, sizeof(*alter));
}

/* Kills alter id (index | serial << 16) when it is active and the serial matches. */
void x2_sdvKillAlter(int id) {
    if (id >= 0) {
        int index = id & 0xFFFF;
        int serial = id >> 16;

        if (sdvAlterTable[index].active != 0 && sdvAlterTable[index].serial == serial) {
            x2_sdvDestroyAlter(&sdvAlterTable[index]);
        }
    }
}

/*
 * Destroys every active alter record that belongs to owner; a negative owner destroys nothing.
 */
void x2_sdvDestroyOwnerAlters(int owner) {
    int i;

    if (owner >= 0) {
        for (i = 0; i < 49; i++) {
            if (sdvAlterTable[i].active != 0) {
                SdvAlter *alter = &sdvAlterTable[i];

                if (alter->request.owner == owner) {
                    x2_sdvDestroyAlter(alter);
                }
            }
        }
    }
}

/* A vector read as a quadword or as a float array indexed by axis. */


extern AlignedVector4 x2_sdvAxisPositiveX; /* (1, 0, 0, 1) */
extern AlignedVector4 x2_sdvAxisNegativeX; /* (-1, 0, 0, 1) */
extern int x2_sdvSlerpNudgeCount;          /* counts the opposite-vector nudges; bit 0 picks the direction */

/* destination.xyz = first.xyz + second.xyz, w keeps first's. */
static inline void SdvAddVectorXYZ4(AlignedVector4 *destination, const AlignedVector4 *first,
                                    const AlignedVector4 *second) {
    AlignedVector4 result = *first;

    result.x = first->x + second->x;
    result.y = first->y + second->y;
    result.z = first->z + second->z;
    *destination = result;
}

/* out = normalize(first * firstWeight + second * secondWeight) on xyz. */
static inline void sdvBlendVectors(AlignedVector4 *out, AlignedVector4 *first, float firstWeight,
                                   AlignedVector4 *second, float secondWeight) {
    AlignedVector4 firstPart;
    AlignedVector4 secondPart;

    Vu0SefScaleVectorXYZNI(&firstPart, first, firstWeight);
    Vu0SefScaleVectorXYZNI(&secondPart, second, secondWeight);
    SdvAddVectorXYZ4(out, &firstPart, &secondPart);
    x2_MMathNormalizeVector2(out, out);
}

/* Spherical interpolation from current (t = 0) towards target (t = 1), normalized into out. Nearly parallel
 * vectors give current; nearly opposite ones first nudge a component of target by 0.002 (z for the x axes,
 * else x). */
void x2_sdvSlerpVector(AlignedVector4 *out, AlignedVector4 *target, AlignedVector4 *current, float t) {
    AlignedVector4Elements nudged;
    AlignedVector4 *source = target;
    float cosine;
    float angle;
    float sine;
    float targetWeight;
    float currentWeight;
    double absCosine;
    int axis;

    cosine = x2_MMathVectorDotProduct(source, current);
    absCosine = cosine;
    if (absCosine < 0.0) {
        absCosine = -absCosine;
    }
    if (absCosine >= 0.9999f) {
        if (cosine < 0.0f) {
            short onXAxis;

            axis = 0;
            onXAxis = x2_MMathIsVectorEqual(source, &x2_sdvAxisPositiveX) | x2_MMathIsVectorEqual(source, &x2_sdvAxisNegativeX);
            QuadwordCopyT0(&nudged.vector, source);
            if (onXAxis) {
                axis = 2;
            }
            source = &nudged.vector;
            if (x2_sdvSlerpNudgeCount & 1) {
                nudged.component[axis] += 0.002f;
            } else {
                nudged.component[axis] -= 0.002f;
            }
            cosine = x2_MMathVectorDotProduct(source, current);
            x2_sdvSlerpNudgeCount++;
        } else {
            SdvCopyQuadword(out, current);
            return;
        }
    }
    angle = zgs_console_acos(cosine);
    sine = x2_xglSin(angle);
    if (sine != 0.0f) {
        targetWeight = x2_xglSin(t * angle) / sine;
        currentWeight = x2_xglSin((1.0f - t) * angle) / sine;
    } else {
        targetWeight = t;
        currentWeight = 1.0f - targetWeight;
    }
    sdvBlendVectors(out, source, targetWeight, current, currentWeight);
}

#define SEF_RECORD_HIDDEN 0x80 /* SefEffectRecord flags (+0x44, beside sef.h's SEF_RECORD_* bits): not shown */
#define SDV_ALTER_LIFETIME_FOREVER 2048.0f

/*
 * Advances one alter record by a frame: the lifetime and frame counters, the sef request, then either the
 * trailing ring (follow) or the next point of each part; a spent record is destroyed.
 */
void x2_sdvExecAlter(SdvAlter *alter) {
    AlignedVector4 delta;
    Matrix4 localMatrix;
    Matrix4 inverse;
    Vector4Elements sinFirst;
    Vector4Elements sinValue;
    SdvAlterRequest *request = &alter->request;
    AlignedVector4 *position;
    AlignedVector4 *previousPosition;
    SdvSefRequest *sefRequest;
    SdvSefRequest *buffer;
    float *height;
    float *radius;
    float *angle;
    SefEffectRecord *record;
    int hidden = 0;
    int follow = request->follow;
    int partCount;
    float length;
    int i;

    if (request->owner >= 0) {
        record = x2_sefGetScheduler() + request->owner;
        if (record->flags & SEF_RECORD_HIDDEN) {
            hidden = 1;
        }
    }
    if (request->life != SDV_ALTER_LIFETIME_FOREVER) {
        request->life -= 1.0f;
    }
    if (hidden) {
        if (alter->frame > 0) {
            alter->frame--;
        }
    } else if (request->life > 0.0f) {
        if (alter->frame < SDV_ALTER_POINT_COUNT && alter->frame < alter->request.maxSamples) {
            alter->frame++;
        }
    } else {
        alter->frame -= alter->request.shrink;
    }
    if (alter->frame > 0) {
        sefRequest = request->sefRequest;
        buffer = (SdvSefRequest *)x2_sefGetBattleData();
        buffer->target.actor = sefRequest->target.actor;
        buffer->params[0] = sefRequest->params[0];
        buffer->params[1] = sefRequest->params[1];
        buffer->params[2] = sefRequest->params[2];
        buffer->params[3] = sefRequest->params[3];
        buffer->params[4] = sefRequest->params[4];
        buffer->params[5] = sefRequest->params[5];
        x2_sefLoadRequestBuffer(sefRequest->target.actor, sefRequest->params[0], sefRequest->params[1],
                             sefRequest->params[2], sefRequest->params[3], sefRequest->params[4], sefRequest->params[5],
                             0);
        if (follow) {
            previousPosition = &alter->previousPosition;
            position = &alter->position;
            SdvCopyQuadword(previousPosition, position);
            x2_sefGetPosition(position, 0, request->parts[0]);
            Vu0SefSubVectorXYZ(&delta, previousPosition, position);
            if (sefRequest->target.actor != 0) {
                x2_sefMergeMatrixPos(&alter->matrix, &sefRequest->target.actor->localMatrix.m, position);
            }
            QuadwordCopyMatrixT0(localMatrix, alter->matrix);
            Vu0SetOrigin(localMatrix[3]);
            x2_xglMatrixInverse((Matrix *)&inverse, (Matrix *)&localMatrix);
            x2_MMathMulMatrix(&alter->matrix, &alter->matrix, &alter->worldMatrix);
            x2_MMathApplyMatrix(&delta, &inverse, &delta);
            length = x2_MMathCalcLength(&delta);
            x2_MMathNormalizeVector2(&delta, &delta);
            if (length < alter->request.minDelta) {
                QuadwordCopyT0(&delta, &alter->lastDelta);
            } else {
                QuadwordCopyT0(&alter->lastDelta, &delta);
            }
            x2_sdvSlerpVector(&alter->heading, &delta, &alter->heading, (float)request->parts[1] * 0.01f);
            for (i = SDV_ALTER_RING_COUNT; i > 0; i--) {
                QuadwordCopyT0(&alter->quats[i], &alter->quats[i - 1]);
            }
            Vu0SefMulVectorXYZ(&delta, &alter->heading, &x2_sdvAlterMirrorXY);
            x2_MMathQuatBetweenVectors(&alter->quats[0], &delta, &x2_sdvAlterForward);
            Vu0SinNI(sinFirst.component[0], alter->angles[0]);
            length = sinFirst.component[0] * alter->radii[0];
            radius = alter->radii;
            height = &alter->points[1][0].vector.y;
            angle = alter->angles;
            for (i = 0; i < SDV_ALTER_RING_COUNT; i++, height += 4) {
                *angle += (float)-alter->request.spin * SDV_DEG_TO_RAD;
                height[-1] = 0.0f;
                height[1] = 0.0f;
                Vu0SinNI(sinValue.component[0], *angle);
                height[0] = sinValue.component[0] * *radius;
                Vu0SefAddVectorXYZ(&alter->points[1][i], &alter->points[1][i], &alter->points[0][i]);
                height[0] -= length;
                radius++;
                angle++;
            }
        } else {
            partCount = 2;
            if (request->mode == 8) {
                partCount = 1;
            }
            for (i = 0; i < partCount; i++) {
                x2_sefGetPosition(&alter->points[i][alter->index].vector, 0, request->parts[i]);
            }
        }
        if (request->mode >= 3 && request->mode <= 7) {
            float progress = alter->progress;

            alter->progress = progress + zgs_console_div(alter->request.length, (float)alter->request.maxSamples);
            if (request->mode == 3) {
                if (alter->wrapped == 0) {
                    alter->texturePhases[alter->index] = progress;
                } else {
                    alter->texturePhases[alter->index] = 4.0f;
                }
            }
            if (request->mode == 4) {
                alter->texturePhases[alter->index] = progress;
                if (alter->progress > 10.0f) {
                    alter->progress -= 10.0f;
                }
            }
        }
        alter->index++;
        if (alter->index >= SDV_ALTER_POINT_COUNT) {
            alter->wrapped = 1;
            alter->index &= SDV_ALTER_POINT_COUNT - 1;
        }
    } else if (request->life < 0.0f) {
        x2_sdvDestroyAlter(alter);
    }
}

/* The original added to the frame packet the VIF codes FLUSH and MSCNT here: the alter program went on with the strip
 * sent next. The strips are drawn as they are sent (sdv_emit_alter_strip), so nothing is needed. */
static void sdv_emit_vu_flush_continue(void) {
}

void x2_sdvPacketFlushMscnt(void) {
    sdv_emit_vu_flush_continue();
}

/* A 128-bit quadword (one lq/sq), as the VIF1 packet writers take it. */
typedef unsigned int XglQuadword __attribute__((mode(TI)));

/* The header sdvDrawAlter puts in front of each strip it sends by reference: sdvSetStripHeader clears its first
   two quadwords, fills the UNPACK code, primitive count and strip flag, and ORs the primitive count into the
   loop count at +0x20 (the third quadword is not cleared). */
typedef union SdvStripHeader {
    XglQuadword quad[3];
    struct {
        unsigned int unmodeled_00[3];
        unsigned int unpack;         /* +0x0C VIF UNPACK code for the whole strip */
        unsigned int primitiveCount; /* +0x10 */
        unsigned int strip;          /* +0x14 sdvDrawAlter passes 1 with its count / 2, else 0 with count / 3 */
        unsigned int unmodeled_18[2];
        unsigned short loopCount; /* +0x20 ORed with the primitive count */
    } layout;
} SdvStripHeader;

static void sdvAlterDrawStrip(const SdvStripHeader *header, int count, int strip);

/* Draws one alter strip as the alter program did with the qwc quadwords sent from header: primitiveCount vertices after
 * the header and its primitive tag, two quadwords each for a line strip (strip set: colour, position), three for a
 * ribbon (texture position, colour, position). See sdvAlterDrawStrip. */
static void sdv_emit_alter_strip(const SdvStripHeader *header, int qwc, int primitiveCount, int strip) {
    (void)qwc;
    sdvAlterDrawStrip(header, primitiveCount, strip);
}

/*
 * Clears and fills a strip header, then sends its qwc quadwords.
 */
void x2_sdvSetStripHeader(SdvStripHeader *header, int unused, int qwc, int primitiveCount, int strip) {
    x2_sdvPacketFlushMscnt();
    header->quad[0] = 0;
    header->quad[1] = 0;
    header->layout.unpack = ((qwc - 1) << 16) | 0x6C008000;
    header->layout.primitiveCount = primitiveCount;
    header->layout.strip = strip;
    header->layout.loopCount |= primitiveCount;
    sdv_emit_alter_strip(header, qwc, primitiveCount, strip);
}

/* The TEX0 pair of the same packet. Its value is a different 64-bit type than the others (long is 64 bits in
   ee-gcc): with one type for all six registers, gcc keeps the TEX0 store ahead of the blend table load in
   sdvDrawAlter. */
typedef struct SdvGsTextureRegister {
    x2_u64 data;
    x2_u64 address;
} SdvGsTextureRegister;

/* The environment itself: a six-register A+D packet (TEX0, TEST, TEX1, CLAMP, ZBUF, ALPHA). */
typedef struct SdvAlterEnvironment {
    u64 giftag[2];
    SdvGsTextureRegister tex0;
    DrawStateRegister test;
    DrawStateRegister tex1;
    DrawStateRegister clamp;
    DrawStateRegister zbuf;
    DrawStateRegister alpha;
} SdvAlterEnvironment;

/* One quadword of an alter strip: a texture coordinate, a colour or a position. */
typedef union SdvAlterQuad {
    XglQuadword quad;
    float f[4];
    Vector4 vector;
    unsigned int rgba[4];
    u64 words[2];
} SdvAlterQuad;

/* A GIF tag with PRE set, EOP set and a loop count that sdvSetStripHeader fills in. */
#define SDV_GIF_TAG(prim, registerCount)                                                                               \
    (((u64)(registerCount) << 60) | ((u64)(prim) << 47) | ((u64)1 << 46) | GIF_TAG_EOP)
#define SDV_PRIM_LINE_STRIP 0x4A     /* line strip, gouraud, alpha blend */
#define SDV_PRIM_TRIANGLE_STRIP 0x4C /* triangle strip, gouraud, alpha blend */
#define SDV_PRIM_TEXTURED 0x10       /* TME */

#define SDV_ALTER_MODE_SCROLL 2
#define SDV_ALTER_MODE_REPEAT 3
#define SDV_ALTER_MODE_SINGLE 8
#define SDV_ALTER_FOLLOW_LINE 2
#define SDV_ALTER_STEPS 4              /* each segment is drawn as four steps (five points) */
#define SDV_ALTER_SEGMENT_QUADWORDS 45 /* packet quadwords counted per segment */
/* Quadwords of one segment: the three of its header and at most 2 sides x 5 steps x 3 quadwords. */
#define SDV_ALTER_SEGMENT_BUFFER (3 + 2 * (SDV_ALTER_STEPS + 1) * 3)

extern SdvAlterEnvironment x2_sdvAlterEnvironment;

/* The environment the alter program sent before the strips of an alter: the texture word, the test word, the clamp and
 * the blend word. */
static SdvAlterEnvironment sdvAlterProgramEnvironment;

/* Sets the draw state of the alters: environment as the original sent it to the alter program, which kicked it to the
 * graphics chip before the strips (TEX0_1 environment->tex0.data, TEST_1 0x5000D: alpha test GREATER than 0, depth
 * test GEQUAL; TEX1_1 0x60: bilinear; CLAMP_1 environment->clamp.data: 5, u and v clamped, for the repeating mode, 4,
 * u repeated and v clamped, otherwise; ZBUF_1 0x131000000: depth writes masked; ALPHA_1 environment->alpha.data). It
 * also stays the fixed state the particle program sends later (its clamp). */
static void sdv_emit_alter_environment(const SdvAlterEnvironment *environment) {
    sdvAlterProgramEnvironment = *environment;
    x2_effect_view_set_clamp((unsigned int)environment->clamp.data);
}

/* The thirds the alter program cut a ribbon into, as its constants held them. */
#define SDV_ALTER_THIRD 0.333332986f
#define SDV_ALTER_TWO_THIRDS 0.666665971f
/* The most vertices of one strip: a ribbon segment has two sides of SDV_ALTER_STEPS + 1 points. */
#define SDV_ALTER_STRIP_VERTICES (2 * (SDV_ALTER_STEPS + 1))

/* A vertex of an alter strip as the program read it: texture position (s, t and q), colour and position. */
typedef struct SdvAlterVertex {
    float st[4];
    int rgba[4];
    float xyz[4];
} SdvAlterVertex;

/* A homogeneous clip-space alter vertex with its texture coordinates and colour, for near-plane
 * clipping. */
typedef struct SdvAlterClipVertex {
    float clip[4];
    float st[3];
    float rgba[4];
} SdvAlterClipVertex;

/* Whether all four lanes of a clip-space point are finite (rejects NaN and infinity). */
static int sdvAlterClipFinite(const float point[4]) {
    return (point[0] - point[0] == 0.0f) && (point[1] - point[1] == 0.0f) && (point[2] - point[2] == 0.0f) &&
           (point[3] - point[3] == 0.0f);
}

/* Transforms one alter vertex through the active effects clip matrix (w 1) into homogeneous clip
 * space. Returns 1 when finite, 0 otherwise. */
static int sdvAlterTransformClip(SdvAlterClipVertex *out, const SdvAlterVertex *vertex) {
    const float (*clip)[4] = (const float (*)[4])x2_effect_view_clip();
    int lane;

    for (lane = 0; lane < 4; lane++) {
        out->clip[lane] = vertex->xyz[0] * clip[0][lane] + vertex->xyz[1] * clip[1][lane];
        out->clip[lane] = out->clip[lane] + vertex->xyz[2] * clip[2][lane];
        out->clip[lane] = out->clip[lane] + clip[3][lane];
    }
    out->st[0] = vertex->st[0];
    out->st[1] = vertex->st[1];
    out->st[2] = vertex->st[2];
    for (lane = 0; lane < 4; lane++) {
        out->rgba[lane] = (float)vertex->rgba[lane];
    }
    return sdvAlterClipFinite(out->clip);
}

/* Linearly interpolates an edge from inside (dIn > 0) to outside (dOut < 0) onto the near clip
 * plane (clip.z + clip.w == 0, where clip.z / clip.w == -1 maps to reversed-Z 0xFFFFFF). */
static void sdvAlterClipLerpNear(SdvAlterClipVertex *out, const SdvAlterClipVertex *inVert,
                                 const SdvAlterClipVertex *outVert, float dIn, float dOut) {
    float t = zgs_console_div(dIn, dIn - dOut);
    int lane;

    if (t < 0.0f) {
        t = 0.0f;
    } else if (t > 1.0f) {
        t = 1.0f;
    }
    out->clip[0] = inVert->clip[0] + (outVert->clip[0] - inVert->clip[0]) * t;
    out->clip[1] = inVert->clip[1] + (outVert->clip[1] - inVert->clip[1]) * t;
    out->clip[3] = inVert->clip[3] + (outVert->clip[3] - inVert->clip[3]) * t;
    out->clip[2] = -out->clip[3];
    for (lane = 0; lane < 3; lane++) {
        out->st[lane] = inVert->st[lane] + (outVert->st[lane] - inVert->st[lane]) * t;
    }
    for (lane = 0; lane < 4; lane++) {
        out->rgba[lane] = inVert->rgba[lane] + (outVert->rgba[lane] - inVert->rgba[lane]) * t;
    }
}

/* Clips a triangle against the homogeneous near plane clip.z + clip.w >= 0. Returns 0, 3 or 4. */
static int sdvAlterClipTriangleNear(SdvAlterClipVertex out[4], const SdvAlterClipVertex in[3]) {
    int outCount = 0;
    int i;

    for (i = 0; i < 3; i++) {
        int next = (i + 1 < 3) ? i + 1 : 0;
        float d0 = in[i].clip[2] + in[i].clip[3];
        float d1 = in[next].clip[2] + in[next].clip[3];

        if (d0 >= 0.0f) {
            out[outCount++] = in[i];
            if (d0 > 0.0f && d1 < 0.0f) {
                sdvAlterClipLerpNear(&out[outCount++], &in[i], &in[next], d0, d1);
            }
        } else if (d1 > 0.0f) {
            sdvAlterClipLerpNear(&out[outCount++], &in[next], &in[i], d1, d0);
        }
    }
    return outCount;
}

/* Minimum clip w accepted for perspective division and maximum GS screen coordinate accepted before
 * x2_effect_vertex's independent +-1e6 clamp would bend edges across the screen. */
#define SDV_NEAR_MIN_W 1.0e-4f
#define SDV_SCREEN_MAX 65536.0f

/* Whether a projected primitive has finite, bounded screen coordinates and overlaps the visible frame. */
static int sdvAlterProjectedVisible(const float (*divided)[3], int count) {
    const float *scale = x2_effect_view_scale();
    const float *offset = x2_effect_view_offset();
    int frameWidth = x2_sRender.reso.frame_width > 0 ? x2_sRender.reso.frame_width : 512;
    int frameHeight = x2_sRender.reso.frame_height > 0 ? x2_sRender.reso.frame_height : 448;
    float left = 2048.0f - (float)(frameWidth / 2);
    float right = left + (float)frameWidth;
    float top = 2048.0f - (float)(frameHeight / 2);
    float bottom = top + (float)frameHeight;
    int allLeft = 1;
    int allRight = 1;
    int allTop = 1;
    int allBottom = 1;
    int i;

    for (i = 0; i < count; i++) {
        float sx = divided[i][0] * scale[0] + offset[0];
        float sy = divided[i][1] * scale[1] + offset[1];

        if (!(sx >= -SDV_SCREEN_MAX && sx <= SDV_SCREEN_MAX && sy >= -SDV_SCREEN_MAX && sy <= SDV_SCREEN_MAX)) {
            return 0;
        }
        if (sx >= left) {
            allLeft = 0;
        }
        if (sx <= right) {
            allRight = 0;
        }
        if (sy >= top) {
            allTop = 0;
        }
        if (sy <= bottom) {
            allBottom = 0;
        }
    }
    return !(allLeft || allRight || allTop || allBottom);
}

/* Projects a validated clip-space alter vertex (w > 0) to a 2D interface vertex and stores its
 * divided NDC coordinates into dividedOut. */
static void sdvAlterProject(Zr2dVertex *out, float dividedOut[3], const float clip[4], const float st[3],
                            const int rgba[4], const float stScale[2]) {
    float q;
    float s = st[0];
    float t = st[1];

    q = zgs_console_div(1.0f, clip[3]);
    dividedOut[0] = clip[0] * q;
    dividedOut[1] = clip[1] * q;
    dividedOut[2] = clip[2] * q;
    if (st[2] != 0.0f) {
        s = zgs_console_div(s, st[2]);
        t = zgs_console_div(t, st[2]);
    }
    x2_effect_vertex(out, dividedOut, s * stScale[0], t * stScale[1], st[2] * q, x2_effect_rgba(rgba));
}

/* Projects a clipped alter vertex, rounding its interpolated colour lanes back to integers. */
static void sdvAlterProjectClip(Zr2dVertex *out, float dividedOut[3], const SdvAlterClipVertex *vertex,
                                const float stScale[2]) {
    int rgba[4];
    int lane;

    for (lane = 0; lane < 4; lane++) {
        float value = vertex->rgba[lane];

        rgba[lane] = (int)(value >= 0.0f ? value + 0.5f : value - 0.5f);
    }
    sdvAlterProject(out, dividedOut, vertex->clip, vertex->st, rgba, stScale);
}

/* Draws a triangle strip of count vertices as the program kicked it: triangles completely outside
 * the near or far planes are skipped, and triangles straddling the near plane are clipped in
 * homogeneous clip space before dividing by w so depth stays exact. */
static void sdvAlterDrawBand(const ZrState *state, const SdvAlterVertex *band, int count, const float stScale[2]) {
    SdvAlterClipVertex clipVerts[SDV_ALTER_STRIP_VERTICES];
    float dividedVerts[SDV_ALTER_STRIP_VERTICES][3];
    Zr2dVertex projected[SDV_ALTER_STRIP_VERTICES];
    Zr2dVertex triangles[6 * SDV_ALTER_STRIP_VERTICES];
    unsigned char valid[SDV_ALTER_STRIP_VERTICES];
    unsigned char inNear[SDV_ALTER_STRIP_VERTICES];
    unsigned char pastFar[SDV_ALTER_STRIP_VERTICES];
    int used = 0;
    int i;

    for (i = 0; i < count; i++) {
        valid[i] = (unsigned char)sdvAlterTransformClip(&clipVerts[i], &band[i]);
        inNear[i] = (unsigned char)(valid[i] && clipVerts[i].clip[3] > SDV_NEAR_MIN_W &&
                                    clipVerts[i].clip[2] + clipVerts[i].clip[3] >= 0.0f);
        pastFar[i] = (unsigned char)(valid[i] && clipVerts[i].clip[2] > clipVerts[i].clip[3]);
        if (inNear[i]) {
            sdvAlterProject(&projected[i], dividedVerts[i], clipVerts[i].clip, band[i].st, band[i].rgba, stScale);
        }
        if (i >= 2 && valid[i] && valid[i - 1] && valid[i - 2] &&
            !(pastFar[i] && pastFar[i - 1] && pastFar[i - 2])) {
            if (inNear[i] && inNear[i - 1] && inNear[i - 2]) {
                if (sdvAlterProjectedVisible(&dividedVerts[i - 2], 3)) {
                    triangles[used++] = projected[i - 2];
                    triangles[used++] = projected[i - 1];
                    triangles[used++] = projected[i];
                }
            } else if (inNear[i] || inNear[i - 1] || inNear[i - 2]) {
                SdvAlterClipVertex tri[3];
                SdvAlterClipVertex clipped[4];
                float outDivided[4][3];
                Zr2dVertex outVerts[4];
                int clipCount;
                int clippedAllFar = 1;
                int ok = 1;
                int k;

                tri[0] = clipVerts[i - 2];
                tri[1] = clipVerts[i - 1];
                tri[2] = clipVerts[i];
                clipCount = sdvAlterClipTriangleNear(clipped, tri);
                if (clipCount >= 3) {
                    for (k = 0; k < clipCount; k++) {
                        if (!sdvAlterClipFinite(clipped[k].clip) || !(clipped[k].clip[3] > SDV_NEAR_MIN_W)) {
                            ok = 0;
                            break;
                        }
                        if (!(clipped[k].clip[2] > clipped[k].clip[3])) {
                            clippedAllFar = 0;
                        }
                        sdvAlterProjectClip(&outVerts[k], outDivided[k], &clipped[k], stScale);
                    }
                    if (ok && !clippedAllFar && sdvAlterProjectedVisible(outDivided, clipCount)) {
                        triangles[used++] = outVerts[0];
                        triangles[used++] = outVerts[1];
                        triangles[used++] = outVerts[2];
                        if (clipCount == 4) {
                            triangles[used++] = outVerts[0];
                            triangles[used++] = outVerts[2];
                            triangles[used++] = outVerts[3];
                        }
                    }
                }
            }
        }
    }
    if (used > 0) {
        x2_effect_draw(state, X2_EFFECT_TRIANGLES, triangles, used);
    }
}

/* Draws one alter strip as the alter program did, with the environment sent last and the effects' clip matrix and
 * screen:
 * - a line strip (strip set): segments straddling the near plane are clipped in homogeneous clip
 *   space before dividing by w;
 * - a ribbon: its vertices come in pairs, one on each edge. The program cut it into three bands along its length, the
 *   inner edges at one third and two thirds of the way from the first edge to the second, with the second texture
 *   coordinate at 1/3 and 2/3 there, and drew the three bands one after the other as strips, so that a wide, curved
 *   ribbon does not show the texture bending of long thin triangles. The tag of the strip says whether it is textured. */
static void sdvAlterDrawStrip(const SdvStripHeader *header, int count, int strip) {
    const SdvAlterEnvironment *environment = &sdvAlterProgramEnvironment;
    const SdvAlterQuad *in = (const SdvAlterQuad *)(header + 1);
    u64 tag[2];
    int textured;
    ZrState state;
    float stScale[2];
    int i;

    memcpy(tag, &header->quad[2], sizeof(tag));
    textured = ((tag[0] >> 47) & SDV_PRIM_TEXTURED) != 0;
    if (count > SDV_ALTER_STRIP_VERTICES) {
        count = SDV_ALTER_STRIP_VERTICES;
    }
    if (!x2_effect_state(&state, textured ? environment->tex0.data : 0, environment->test.data,
                         environment->alpha.data, (unsigned int)environment->clamp.data, stScale)) {
        return;
    }
    if (strip) {
        SdvAlterClipVertex clipVerts[SDV_ALTER_STRIP_VERTICES];
        float dividedVerts[SDV_ALTER_STRIP_VERTICES][3];
        Zr2dVertex projected[SDV_ALTER_STRIP_VERTICES];
        unsigned char valid[SDV_ALTER_STRIP_VERTICES];
        unsigned char inNear[SDV_ALTER_STRIP_VERTICES];
        unsigned char pastFar[SDV_ALTER_STRIP_VERTICES];

        for (i = 0; i < count; i++) {
            SdvAlterVertex vertex;

            memset(&vertex, 0, sizeof(vertex));
            vertex.st[2] = 1.0f;
            memcpy(vertex.rgba, in[i * 2].rgba, sizeof(vertex.rgba));
            memcpy(vertex.xyz, in[i * 2 + 1].f, sizeof(vertex.xyz));
            valid[i] = (unsigned char)sdvAlterTransformClip(&clipVerts[i], &vertex);
            inNear[i] = (unsigned char)(valid[i] && clipVerts[i].clip[3] > SDV_NEAR_MIN_W &&
                                        clipVerts[i].clip[2] + clipVerts[i].clip[3] >= 0.0f);
            pastFar[i] = (unsigned char)(valid[i] && clipVerts[i].clip[2] > clipVerts[i].clip[3]);
            if (inNear[i]) {
                sdvAlterProject(&projected[i], dividedVerts[i], clipVerts[i].clip, vertex.st, vertex.rgba, stScale);
            }
            if (i >= 1 && valid[i] && valid[i - 1] && !(pastFar[i] && pastFar[i - 1])) {
                if (inNear[i] && inNear[i - 1]) {
                    if (sdvAlterProjectedVisible(&dividedVerts[i - 1], 2)) {
                        x2_effect_draw(&state, X2_EFFECT_LINE_STRIP, &projected[i - 1], 2);
                    }
                } else if (inNear[i] || inNear[i - 1]) {
                    float d0 = clipVerts[i - 1].clip[2] + clipVerts[i - 1].clip[3];
                    float d1 = clipVerts[i].clip[2] + clipVerts[i].clip[3];
                    SdvAlterClipVertex mid;
                    float segDivided[2][3];
                    Zr2dVertex seg[2];

                    if (inNear[i - 1] && d0 > 0.0f && d1 < 0.0f) {
                        sdvAlterClipLerpNear(&mid, &clipVerts[i - 1], &clipVerts[i], d0, d1);
                        if (sdvAlterClipFinite(mid.clip) && mid.clip[3] > SDV_NEAR_MIN_W &&
                            !(pastFar[i - 1] && mid.clip[2] > mid.clip[3])) {
                            memcpy(segDivided[0], dividedVerts[i - 1], sizeof(segDivided[0]));
                            seg[0] = projected[i - 1];
                            sdvAlterProjectClip(&seg[1], segDivided[1], &mid, stScale);
                            if (sdvAlterProjectedVisible(segDivided, 2)) {
                                x2_effect_draw(&state, X2_EFFECT_LINE_STRIP, seg, 2);
                            }
                        }
                    } else if (inNear[i] && d1 > 0.0f && d0 < 0.0f) {
                        sdvAlterClipLerpNear(&mid, &clipVerts[i], &clipVerts[i - 1], d1, d0);
                        if (sdvAlterClipFinite(mid.clip) && mid.clip[3] > SDV_NEAR_MIN_W &&
                            !(pastFar[i] && mid.clip[2] > mid.clip[3])) {
                            sdvAlterProjectClip(&seg[0], segDivided[0], &mid, stScale);
                            memcpy(segDivided[1], dividedVerts[i], sizeof(segDivided[1]));
                            seg[1] = projected[i];
                            if (sdvAlterProjectedVisible(segDivided, 2)) {
                                x2_effect_draw(&state, X2_EFFECT_LINE_STRIP, seg, 2);
                            }
                        }
                    }
                }
            }
        }
    } else {
        SdvAlterVertex bands[3][SDV_ALTER_STRIP_VERTICES];

        for (i = 0; i + 1 < count; i += 2) {
            SdvAlterVertex a;
            SdvAlterVertex b;
            float third[4];
            float twoThirds[4];
            int lane;

            memcpy(a.st, in[i * 3].f, sizeof(a.st));
            memcpy(a.rgba, in[i * 3 + 1].rgba, sizeof(a.rgba));
            memcpy(a.xyz, in[i * 3 + 2].f, sizeof(a.xyz));
            memcpy(b.st, in[i * 3 + 3].f, sizeof(b.st));
            memcpy(b.rgba, in[i * 3 + 4].rgba, sizeof(b.rgba));
            memcpy(b.xyz, in[i * 3 + 5].f, sizeof(b.xyz));
            for (lane = 0; lane < 3; lane++) {
                float edge = b.xyz[lane] - a.xyz[lane];

                third[lane] = a.xyz[lane] + edge * SDV_ALTER_THIRD;
                twoThirds[lane] = a.xyz[lane] + edge * SDV_ALTER_TWO_THIRDS;
            }
            third[3] = twoThirds[3] = 1.0f;
            /* The first band: the first edge, then the third with the first edge's s and t 1/3 in the second
             * edge's colour. */
            bands[0][i] = a;
            bands[0][i + 1] = b;
            memcpy(bands[0][i + 1].st, a.st, sizeof(a.st));
            bands[0][i + 1].st[1] = SDV_ALTER_THIRD;
            memcpy(bands[0][i + 1].xyz, third, sizeof(third));
            /* The middle band: the third in the first edge's colour, the two thirds with the second edge's s. */
            bands[1][i] = bands[0][i + 1];
            memcpy(bands[1][i].rgba, a.rgba, sizeof(a.rgba));
            bands[1][i + 1] = b;
            bands[1][i + 1].st[1] = SDV_ALTER_TWO_THIRDS;
            memcpy(bands[1][i + 1].xyz, twoThirds, sizeof(twoThirds));
            /* The last band: the two thirds in the first edge's colour, then the second edge. */
            bands[2][i] = bands[1][i + 1];
            memcpy(bands[2][i].rgba, a.rgba, sizeof(a.rgba));
            bands[2][i + 1] = b;
        }
        count &= ~1;
        for (i = 0; i < 3; i++) {
            sdvAlterDrawBand(&state, bands[i], count, stScale);
        }
    }
}
/* GS ALPHA_1 values per alter blend mode (sdvDrawAlter indexes it; sefBuildModelPacket reads [0] and [1]):
 * normal (Cs - Cd) * As + Cd, additive Cs * As + Cd, subtractive (0 - Cs) * As + Cd with FIX 0x80, and Cd alone. */
const u64 x2_sefAlphaBlendValues[4] = {
    GS_SET_ALPHA(0, 1, 0, 1, 0),
    GS_SET_ALPHA(0, 2, 0, 1, 0),
    GS_SET_ALPHA(2, 0, 0, 1, 0x80),
    GS_SET_ALPHA(2, 2, 2, 1, 0),
};

/* Copies one float vector (four floats). */
static inline void sdvCopyVector(float *destination, float *source) {
    memcpy(destination, source, sizeof(float) * 4);
}

/* Whether the request draws a single line along the followed part instead of a ribbon. */
static inline int sdvAlterIsFlat(const SdvAlterRequest *request) {
    return request->follow == SDV_ALTER_FOLLOW_LINE;
}

/* The same test on a follow value that is already loaded. */
static inline int sdvFollowIsFlat(int follow) {
    return follow == SDV_ALTER_FOLLOW_LINE;
}

/*
 * Draws one alter: each pair of neighbouring points becomes one strip
 * of four Hermite steps (five samples), a ribbon between the two point rings (or, when the record trails a part,
 * between the turned anchors moved up and down by the height) or a single line; texture coordinate and alpha run
 * along it.
 */
void x2_sdvDrawAlter(SdvAlter *alter) {
    Vector4 tangents[2];
    float edges[2][10][4];
    AlignedVector4 positions[32];
    SdvAlterQuad color;
    SdvAlterQuad giftag;
    SdvAlterQuad texcoords[2];
    Matrix4 heading;
    int previous;
    int last;
    int vertexCount;
    int newest;
    SdvAlterRequest *request;
    SdvStripHeader *header;
    int total;
    int follow;
    int line;
    int current;
    SdvAlterQuad *vertex;
    Vector4 *turned;
    Vector4 *points;
    void *buffer;
    float progress;
    float progressStep;
    float alpha;
    float alphaStep;
    float parameter;
    int next;
    int ring;
    int flat;
    int kind;
    int i;
    int sides;
    int side;
    int step;
    int count;
    SdvAlterQuad segment[SDV_ALTER_SEGMENT_BUFFER];

    alphaStep = 0.0f;
    request = &alter->request;
    progressStep = 0.0f;
    count = alter->frame;
    newest = alter->index - 1;
    progress = alter->progress;
    /* one scratch holds the follow value and then the mode, as the original reuses it */
    kind = request->follow;
    flat = sdvFollowIsFlat(kind);
    total = 0;
    line = 0;
    follow = kind;
    if (flat || (kind = request->mode) == SDV_ALTER_MODE_SINGLE) {
        line = 1;
    }
    texcoords[0].f[0] = 0.0f;
    texcoords[0].f[1] = 0.0f;
    texcoords[0].f[2] = 1.0f;
    texcoords[0].f[3] = 0.0f;
    texcoords[1].quad = texcoords[0].quad;
    texcoords[1].f[1] = 1.0f;
    if (count < 2) {
        return;
    }
    /* The original reserved count * SDV_ALTER_SEGMENT_QUADWORDS quadwords of frame packet memory here and returned
     * when there was none; each segment is now built in segment and sent at once. */
    buffer = segment;
    header = (SdvStripHeader *)buffer;
    /* PORT: the scroll and the images advance on the picture that holds the start of a logic frame
     * (x2_StepDrawTick), as on every picture at the original rate, and the other pictures of the logic frame draw
     * the scroll of its picture; a picture at the part r below 1 of the logic frame draws it r of the way from
     * the scroll of the logic frame before. */
    if (request->mode == SDV_ALTER_MODE_SCROLL) {
        const int shown = alter >= sdvAlterTable && alter < sdvAlterTable + 49;
        const float scroll = zgs_console_div(alter->request.length, (float)alter->request.maxSamples * 2.0f);

        if (x2_StepDrawTick || !shown) {
            if (shown) {
                sdvAlterDrawnProgress[alter - sdvAlterTable] = progress;
            }
            alter->progress -= scroll;
            if (alter->progress < -20.0f) {
                alter->progress += 20.0f;
            }
        } else {
            progress = sdvAlterDrawnProgress[alter - sdvAlterTable];
        }
        if (x2_StepShown < 1.0f) {
            progress += scroll * (1.0f - x2_StepShown);
        }
    }
    if (buffer == 0) {
        return;
    }
    color.rgba[0] = alter->request.rgba[0];
    color.rgba[1] = alter->request.rgba[1];
    color.rgba[2] = alter->request.rgba[2];
    alpha = alter->request.rgba[3];
    if (count >= 2) {
        progressStep = zgs_console_div(alpha, (float)(count - 1));
        alphaStep = progressStep * 0.25f;
        progressStep = zgs_console_div(alter->request.length, (float)alter->request.maxSamples);
        progressStep *= 0.25f;
    }
    if (request->imageCount != 0) {
        if (x2_StepDrawTick) {
            request->imageTime += 1.0f;
            if (request->imageTime >= request->imageFrames) {
                request->imageTime = 0.0f;
                request->image++;
                if (request->image >= request->imageCount) {
                    request->image = 0;
                }
            }
        }
        giftag.words[1] = GS_ST | (GS_RGBAQ << 4) | (GS_XYZ2 << 8);
        giftag.words[0] = SDV_GIF_TAG(SDV_PRIM_TRIANGLE_STRIP | SDV_PRIM_TEXTURED, 3);
    } else {
        giftag.words[1] = GS_ST | (GS_RGBAQ << 4) | (GS_XYZ2 << 8);
        giftag.words[0] = SDV_GIF_TAG(SDV_PRIM_TRIANGLE_STRIP, 3);
    }
    if (line) {
        giftag.words[1] = GS_RGBAQ | (GS_XYZ2 << 4);
        giftag.words[0] = SDV_GIF_TAG(SDV_PRIM_LINE_STRIP, 2);
    }
    x2_sdvAlterEnvironment.tex0.data = request->imageCount != 0 ? alter->request.tex0[request->image] : 0;
    x2_sdvAlterEnvironment.clamp.data = request->mode == SDV_ALTER_MODE_REPEAT ? 5 : 4;
    x2_sdvAlterEnvironment.alpha.data = x2_sefAlphaBlendValues[request->blend];
    vertexCount = 0;
    vertex = (SdvAlterQuad *)(header + 1);
    sdv_emit_alter_environment(&x2_sdvAlterEnvironment);
    if (follow != 0) {
        for (i = 0; i < count; i++) {
            x2_MMathQuatToMatrix((Vector4 *)heading, &alter->quats[i]);
            x2_MMathApplyMatrix(&positions[i], &heading, (Vector4 *)&alter->points[1][i]);
        }
    }
    for (i = 0; i < count - 1; i++) {
        if (follow != 0) {
            if (i == 0) {
                previous = 0;
                current = 0;
            } else {
                previous = i - 1;
                current = i;
            }
            if (i >= count - 2) {
                next = i + 1;
                last = next;
            } else {
                last = i + 2;
                next = i + 1;
            }
        } else {
            ring = (newest - i) & (SDV_ALTER_POINT_COUNT - 1);
            if (i == 0) {
                previous = ring;
                current = ring;
            } else {
                previous = (ring + 1) & (SDV_ALTER_POINT_COUNT - 1);
                current = ring;
            }
            if (i >= count - 2) {
                next = (ring - 1) & (SDV_ALTER_POINT_COUNT - 1);
                last = next;
            } else {
                next = (ring - 1) & (SDV_ALTER_POINT_COUNT - 1);
                last = (ring - 2) & (SDV_ALTER_POINT_COUNT - 1);
            }
        }
        if (follow != 0) {
            flat = sdvAlterIsFlat(request);
            turned = positions;
            x2_MMathCalcHermitePrm(&tangents[0], &tangents[1], &turned[previous], &turned[current], &turned[next],
                                &turned[last]);
            parameter = 0.0f;
            for (step = 0; step < SDV_ALTER_STEPS + 1; step++) {
                x2_MMathCalcHermite(edges[0][step], &tangents[0], &tangents[1], &turned[current], &turned[next],
                                 parameter);
                sdvCopyVector(edges[1][step], edges[0][step]);
                if (!flat) {
                    edges[0][step][1] += alter->request.height;
                    edges[1][step][1] -= alter->request.height;
                }
                parameter += 0.25f;
            }
        } else {
            sides = request->mode != SDV_ALTER_MODE_SINGLE ? 2 : 1;
            for (side = 0; side < sides; side++) {
                points = (Vector4 *)alter->points[side];
                x2_MMathCalcHermitePrm(&tangents[0], &tangents[1], &points[previous], &points[current], &points[next],
                                    &points[last]);
                parameter = 0.0f;
                for (step = 0; step < SDV_ALTER_STEPS + 1; step++) {
                    x2_MMathCalcHermite(edges[side][step], &tangents[0], &tangents[1], &points[current], &points[next],
                                     parameter);
                    parameter += 0.25f;
                }
            }
        }
        if (request->mode >= 3 && request->mode <= 7) {
            progress = alter->texturePhases[current];
            progressStep = (alter->texturePhases[next] - progress) * 0.25f;
        }
        for (step = 0; step < SDV_ALTER_STEPS + 1; step++) {
            color.rgba[3] = (unsigned int)zgs_console_to_uint(alpha);
            if (line) {
                vertex[0].quad = color.quad;
                if (sdvAlterIsFlat(request)) {
                    x2_MMathApplyMatrix(&vertex[1].vector, &alter->matrix, (Vector4 *)edges[0][step]);
                } else {
                    vertex[1].quad = *(XglQuadword *)edges[0][step];
                }
                vertex += 2;
                vertexCount += 2;
            } else {
                for (side = 0; side < 2; side++) {
                    vertex[0].quad = side != 0 ? texcoords[1].quad : texcoords[0].quad;
                    vertex[0].f[0] = progress;
                    vertex[1].quad = color.quad;
                    if (follow != 0) {
                        x2_MMathApplyMatrix(&vertex[2].vector, &alter->matrix, (Vector4 *)edges[side][step]);
                    } else {
                        vertex[2].quad = *(XglQuadword *)edges[side][step];
                    }
                    vertex += 3;
                    vertexCount += 3;
                }
            }
            if (step < SDV_ALTER_STEPS) {
                progress += progressStep;
                alpha -= alphaStep;
            }
        }
        total += SDV_ALTER_SEGMENT_QUADWORDS;
        header->quad[2] = giftag.quad;
        if (line) {
            x2_sdvSetStripHeader(header, 0, vertexCount + 3, vertexCount / 2, 1);
        } else {
            x2_sdvSetStripHeader(header, 0, vertexCount + 3, vertexCount / 3, 0);
        }
        /* The next segment is built in the same buffer: this one has been sent. */
        header = (SdvStripHeader *)buffer;
        vertex = (SdvAlterQuad *)(header + 1);
        vertexCount = 0;
    }
    if (total > 0) {
        x2_sdvPacketFlushMscnt();
        x2_sefPacketFlush();
    }
}

/* Zeroes all 49 alter records (sdvInitAlters). */
void x2_sdvInitAlters(void) {
    SdvAlter *alter;

    alter = sdvAlterTable;
    do {
        x2_sdvInitAlter(alter);
        alter++;
    } while (alter < sdvAlterTable + 49);
}

/* Zeroes all 49 alter records through sdvDestroyAlter (sdvDestroyAlters). */
void x2_sdvDestroyAlters(void) {
    SdvAlter *alter;

    alter = sdvAlterTable;
    do {
        x2_sdvDestroyAlter(alter);
        alter++;
    } while (alter < sdvAlterTable + 49);
}

/* Runs every active alter record (sdvExecAlters). */
void x2_sdvExecAlters(void) {
    int i;

    for (i = 0; i < 49; i++) {
        if (sdvAlterTable[i].active != 0) {
            x2_sdvExecAlter(&sdvAlterTable[i]);
        }
    }
}

/* Draws every active alter record of one layer; the draw state is set up before the first one. */
void x2_sdvDrawAlters(int layer) {
    int i;
    int stateBuilt = 0;

    for (i = 0; i < 49; i++) {
        if (sdvAlterTable[i].active != 0 && sdvAlterTable[i].request.layer == layer) {
            if (!stateBuilt) {
                stateBuilt = 1;
                x2_svLoadDrawViewMatrix();
                x2_svBuildDrawStatePacket();
            }
            x2_sdvDrawAlter(&sdvAlterTable[i]);
        }
    }
}

/* Draws every active alter record that belongs to owner, like sdvDrawAlters. */
void x2_sdvDrawOwnerAlters(int owner) {
    int i;
    int stateBuilt = 0;

    for (i = 0; i < 49; i++) {
        if (sdvAlterTable[i].active != 0 && sdvAlterTable[i].request.owner == owner) {
            if (!stateBuilt) {
                stateBuilt = 1;
                x2_svLoadDrawViewMatrix();
                x2_svBuildDrawStatePacket();
            }
            x2_sdvDrawAlter(&sdvAlterTable[i]);
        }
    }
}

short x2_sdvDefocusSizeSteps[9] = {1, 3, 7, 15, 31, 63, 127, 255, 511};

/* Zero-terminated lists of effect part ids walked by sdvScheduleAlter. */
unsigned short x2_sdvLinkedPartsA[32] = {68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83,
                                      84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94, 95, 0,  0,  0,  0};
unsigned short x2_sdvLinkedPartsB[20] = {70, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84, 85, 86, 0, 0, 0, 0};
AlignedVector4 x2_sdvAxisPositiveX = {1.0f, 0.0f, 0.0f, 1.0f};
AlignedVector4 x2_sdvAxisNegativeX = {-1.0f, 0.0f, 0.0f, 1.0f};
SdvAlterEnvironment x2_sdvAlterEnvironment = {
    {0x1000000000008006UL, 14},
    {0, 6},              /* TEX0 */
    {0x5000D, 71},       /* TEST */
    {96, 20},            /* TEX1 */
    {5, 8},              /* CLAMP */
    {0x131000000UL, 78}, /* ZBUF */
    {72, 66}             /* ALPHA */
};

float x2_sdvCameraDistance = 0.0f;
int x2_sdvAlterSerial = 0;
int x2_sdvSlerpNudgeCount = 0;

/* One matrix row as the code writes it: single floats, a doubleword half (sd) or the whole quadword (sq). */
typedef union SefRotationRow {
    f32 element[4];
    u64 halves[2];
    XglQuadword quad;
} SefRotationRow;

/*
 * The 0xA0-byte particle of sefEntryPool has one layout per effect kind; the words every kind uses keep one
 * name in all three. sefPoolAlloc returns a particle's pool index, 0 when its search finds no free entry.
 */

/* Kinds 0 to 7: spawned by sefSpawnKinds0To2 (0 to 2), sefSpawnKinds3To4 (3 and 4) and sefSpawnKinds5To7 (5 to 7);
 * kinds 0 to 2 drift in sefUpdateBurstParticles, kinds 5 to 7 grow and fade in sefUpdateFadeOutParticles. */
typedef struct SefFadeParticle {
    SefRotationRow rotation[3]; /* +0x00: built by sefRotationZRows */
    AlignedVector4 position;    /* +0x30 */
    int red;                    /* +0x40 */
    int green;                  /* +0x44 */
    int blue;                   /* +0x48 */
    int alpha;                  /* +0x4C */
    AlignedVector4 scale;       /* +0x50: xyz the axis scales, w the particle size */
    AlignedVector4 velocity;    /* +0x60: kinds 0 to 2: the step per frame for the first 20 frames */
    f32 life;                   /* +0x70: the particle dies once age reaches it; nonzero while the entry is in use */
    f32 age;                    /* +0x74: frames lived */
    f32 verticalSpeed;          /* +0x78: added to position.y each frame by the kind 3 and 4 update; zeroed on spawn */
    f32 axisOffset;             /* +0x7C: distance along rotation[0] that sefDrawEmitter moves the drawn particle */
    AlignedVector4 target;      /* +0x80: kinds 0 to 2: the step velocity turns towards after frame 20 */
    AlignedVector4 growth;      /* +0x90: per-axis factors around 1.0, w = 1.0 */
} SefFadeParticle;

/* Kinds 8 to 19 and 22 up: they fly along velocity at speed. */
typedef struct SefDriftParticle {
    SefRotationRow rotation[3]; /* +0x00: built by sefRotationZRows or sefRandomRotateMatrix */
    AlignedVector4 position;    /* +0x30 */
    int red;                    /* +0x40 */
    int green;                  /* +0x44 */
    int blue;                   /* +0x48 */
    int alpha;                  /* +0x4C */
    AlignedVector4 scale;       /* +0x50: xyz the axis scales, w the particle size */
    AlignedVector4 velocity;    /* +0x60: unit direction of flight (or already scaled by speed, sefSpawnKinds14To16) */
    f32 life;                   /* +0x70 */
    f32 age;                    /* +0x74 */
    f32 verticalSpeed;          /* +0x78: added to position.y each frame, lowered by a constant (gravity) per frame */
    f32 axisOffset;             /* +0x7C: zeroed on spawn */
    f32 speed;                  /* +0x80: sefSpawnKinds14To16 scales the unit velocity by it */
    int landed;                 /* +0x84: set once the particle reaches the floor (sefFloorHeight), when it bounces */
    unsigned char unmodeled_88[0x90 - 0x88];
    AlignedVector4 growth; /* +0x90 */
} SefDriftParticle;

/* Kinds 20 and 21: they turn about Z in place (sefUpdateKind20Particles, sefUpdateSpinParticles). */
typedef struct SefSpinParticle {
    SefRotationRow rotation[3]; /* +0x00: rebuilt from angle by sefRotationZRows */
    AlignedVector4 position;    /* +0x30 */
    int red;                    /* +0x40 */
    int green;                  /* +0x44 */
    int blue;                   /* +0x48 */
    int alpha;                  /* +0x4C */
    AlignedVector4 scale;       /* +0x50 */
    unsigned char unmodeled_60[0x70 - 0x60];
    f32 life;          /* +0x70 */
    f32 age;           /* +0x74 */
    f32 verticalSpeed; /* +0x78: zeroed on spawn */
    /* +0x7C: the f32 axisOffset of the other kinds (sefDrawEmitter reads it for every kind), cleared on spawn. Typed
     * int: as f32, sefSpawnKind21 stores the 0.0f from $f20 (swc1) where the original stores $zero (sw). */
    int axisOffset;
    f32 angle; /* +0x80: degrees, 0 on spawn */
    unsigned char unmodeled_84[0x90 - 0x84];
    AlignedVector4 growth; /* +0x90 */
} SefSpinParticle;

/* Any kind as sefPoolAlloc sees it: it tests the life word's bits (lw, beqz), zero (0.0f) for a free entry. */
typedef struct SefPoolRecord {
    u8 unmodeled_00[0x70];
    int life; /* +0x70 */
    u8 unmodeled_74[0xA0 - 0x74];
} SefPoolRecord;

/* One entry of sefEntryPool. The kind 8-21 spawners and the group updates reach the particle through the
 * union (a union access may alias anything, so gcc keeps the particle stores and the age reloads in the
 * original's order); sefSpawnKinds5To7 and sefUpdateSpinParticles take a pointer to their kind's member. */
typedef union SefPoolEntry {
    SefFadeParticle fade;
    SefDriftParticle drift;
    SefSpinParticle spin;
    SefPoolRecord record;
    Matrix4 matrix; /* every kind: rotation rows 0 to 2 and the position as row 3 (sefDrawEmitter) */
} SefPoolEntry;

/* The particle pool (0x500B0 bytes, cleared by sefResetPool). Entry 0 is never handed out: sefPoolAlloc returns
 * 0 for no free entry. The SEF_POOL_RING_SIZE entries after it form a ring that the search for a free one walks. */
#define SEF_POOL_RING_SIZE 2048

typedef struct SefPool {
    SefPoolEntry entries[SEF_POOL_RING_SIZE + 1];
    int cursor; /* +0x500A0: where the next search starts */
} SefPool;

static Matrix4 sefViewCameraMatrix;
static SefPool sefEntryPool;

void x2_sefResetPool(void) {
    memset(&sefEntryPool, 0, sizeof(SefPool));
}

extern unsigned char x2_sefSmallHeap[];

void x2_sefResetBuffers(void) {
    x2_smInitilizeSmall(x2_sefSmallHeap, 0x20000);
    x2_sefResetPool();
}

/* Set when sefPoolAlloc finds no free entry; sefRunEmitters clears it every frame. */
s16 x2_sefPoolFull = 0;

/* Returns the sefEntryPool index of a free entry (ring entry r is entries[r + 1]), searching the ring from the
 * cursor; the cursor moves to the ring entry after the one handed out. Returns 0 and sets sefPoolFull when no
 * free entry is found: the search stops at the ring entry just before the start, so it looks at 2047 of the 2048.
 * The free test reads life through SefPoolRecord: the plain `entry->fade.life == 0.0f` compiles to a float
 * compare (mtc1, lwc1, c.eq.s), the original tests the word (lw, beqz). The cursor is stored through poolCursor:
 * with `pool->cursor = ...` gcc folds the 0x500A0 offset into the store instead of keeping its address in a
 * register as the original does. */
/* PORT: the records of what the pictures between two logic frames show (x2_sdvShowKeep). */
static void sdvShowForgetEntry(int index);

int x2_sefPoolAlloc(void) {
    SefPool *pool;
    SefPoolEntry *ring;
    SefPoolEntry *entry;
    int *poolCursor;
    int start;
    int last;
    int index;

    pool = &sefEntryPool;
    ring = &pool->entries[1];
    start = pool->cursor;
    poolCursor = &pool->cursor;
    last = (start - 1) & (SEF_POOL_RING_SIZE - 1);
    if (x2_sefPoolFull != 0) {
        return 0;
    }
    for (index = start; index != last; index &= SEF_POOL_RING_SIZE - 1) {
        entry = &ring[index++];
        if (entry->record.life == 0) {
            *poolCursor = index & (SEF_POOL_RING_SIZE - 1);
            /* PORT: a particle taken anew is shown at once in its place. */
            sdvShowForgetEntry(index);
            return index;
        }
    }
    x2_sefPoolFull = 1;
    return 0;
}

/* VIF UNPACK code: CMD 0x6C (V4-32, USN set), NUM = count in bits 16-23, the low word 0x8000 fixed. */
#define VIF_UNPACK_V4_32_USN 0x6C008000U

/* The first data quadword of a block. The same 16 bytes are written at two widths: sefUnpackBlockInit clears the
 * whole quadword (sq) and then the count in its first word (sw), sefPacketUnpackRef writes the count (sw).
 * Flat fields (entryCount plus three zeroed words) compile to four sw instead of the original's por/sq. */
typedef union SefUnpackData {
    XglQuadword quad;
    unsigned int entryCount; /* the particles in the block */
} SefUnpackData;

/* The head of a quadword block that sefDrawEmitter builds and sends by reference: sefUnpackBlockInit zeroes the
 * first VIF codes and writes a one-quadword UNPACK, which sefPacketUnpackRef widens to the whole block. */
typedef struct SefUnpackBlock {
    unsigned int vifNop[3];  /* +0x00: zero VIF codes (NOP) */
    unsigned int unpackCode; /* +0x0C: VIF UNPACK V4-32 of the block's data */
    SefUnpackData data;      /* +0x10 */
} SefUnpackBlock;

/* Starts a block: zeroes its VIF NOPs, writes a one-quadword UNPACK and clears the first data quadword and its
 * count. */
void x2_sefUnpackBlockInit(SefUnpackBlock *block) {
    block->vifNop[0] = 0;
    block->vifNop[1] = 0;
    block->vifNop[2] = 0;
    block->unpackCode = VIF_UNPACK_V4_32_USN | (1 << 16);
    block->data.quad = 0;
    block->data.entryCount = 0;
}

/* VIF codes (command in bits 24..30): FLUSH, MSCNT, and MSCAL whose immediate is the micro program address / 8. */
#define VIF_CODE_FLUSH 0x11000000
#define VIF_CODE_MSCAL 0x14000000
#define VIF_CODE_MSCNT 0x17000000

/* The original added the VIF code FLUSH to the frame packet here: the next state waited for the particle program. The
 * particles are drawn in order as their blocks are sent, so nothing is needed. */
static void sef_emit_vu_flush(void) {
}

/* The original added the VIF code MSCNT to the frame packet here: the particle program went on with the block sent
 * next. The blocks are drawn as they are sent (sef_emit_particle_block). */
static void sef_emit_vu_continue(void) {
}

/* What the particle program held: the corners of the unit quad, the model-view matrix, the first three rows of the
 * camera matrix and the texture, blend and test words, as sef_emit_vu_camera and sef_emit_vu_model sent them, and which
 * of its two forms runs. */
static struct {
    float corners[4][4];
    float modelView[4][4];
    float camera[4][4];
    u64 tex0;
    u64 alpha;
    u64 test;
    int alternate;
} sefParticleProgram;

/* One particle as a block holds it: the rows of its matrix (rows 0 to 2 its axes, row 3 its position) and its colour
 * (four integers, 0x80 = 1.0). */
typedef struct SefParticleWords {
    float rows[4][4];
    int colour[4];
} SefParticleWords;

/* out = v.x * m[0] + v.y * m[1] + v.z * m[2] + v.w * m[3], summed in that order as the program did. */
static void sefParticleApply(float out[4], const float v[4], const float m[4][4]) {
    float r[4];
    int lane;

    for (lane = 0; lane < 4; lane++) {
        r[lane] = v[0] * m[0][lane] + v[1] * m[1][lane];
        r[lane] = r[lane] + v[2] * m[2][lane];
        r[lane] = r[lane] + v[3] * m[3][lane];
    }
    memcpy(out, r, sizeof(r));
}

/* A homogeneous clip-space particle corner with its unit-quad texture coordinates, for near-plane
 * Sutherland-Hodgman clipping. */
typedef struct SefParticleClipVertex {
    float clip[4];
    float uv[3];
} SefParticleClipVertex;

/* Linearly interpolates an edge from inside (dIn > 0) to outside (dOut < 0) onto the near clip
 * plane (clip.z + clip.w == 0, where clip.z / clip.w == -1 maps to reversed-Z 0xFFFFFF). */
static void sefParticleClipLerpNear(SefParticleClipVertex *out, const SefParticleClipVertex *inVert,
                                    const SefParticleClipVertex *outVert, float dIn, float dOut) {
    float t = zgs_console_div(dIn, dIn - dOut);
    int lane;

    if (t < 0.0f) {
        t = 0.0f;
    } else if (t > 1.0f) {
        t = 1.0f;
    }
    out->clip[0] = inVert->clip[0] + (outVert->clip[0] - inVert->clip[0]) * t;
    out->clip[1] = inVert->clip[1] + (outVert->clip[1] - inVert->clip[1]) * t;
    out->clip[3] = inVert->clip[3] + (outVert->clip[3] - inVert->clip[3]) * t;
    out->clip[2] = -out->clip[3];
    for (lane = 0; lane < 3; lane++) {
        out->uv[lane] = inVert->uv[lane] + (outVert->uv[lane] - inVert->uv[lane]) * t;
    }
}

/* Clips a strip-ordered particle quad (perimeter 0, 1, 3, 2) against the homogeneous near plane
 * clip.z + clip.w >= 0. Returns the clipped polygon vertex count (0, or 3..6). */
static int sefParticleClipQuadNear(SefParticleClipVertex out[6], const float clip[4][4], const float (*unit)[4]) {
    static const int perimeter[4] = {0, 1, 3, 2};
    SefParticleClipVertex in[4];
    int outCount = 0;
    int i;

    for (i = 0; i < 4; i++) {
        int idx = perimeter[i];

        memcpy(in[i].clip, clip[idx], sizeof(in[i].clip));
        in[i].uv[0] = unit[idx][0];
        in[i].uv[1] = unit[idx][1];
        in[i].uv[2] = unit[idx][2];
    }
    for (i = 0; i < 4; i++) {
        int next = (i + 1) & 3;
        float d0 = in[i].clip[2] + in[i].clip[3];
        float d1 = in[next].clip[2] + in[next].clip[3];

        if (d0 >= 0.0f) {
            out[outCount++] = in[i];
            if (d0 > 0.0f && d1 < 0.0f) {
                sefParticleClipLerpNear(&out[outCount++], &in[i], &in[next], d0, d1);
            }
        } else if (d1 > 0.0f) {
            sefParticleClipLerpNear(&out[outCount++], &in[next], &in[i], d1, d0);
        }
    }
    return outCount;
}

extern const Matrix4 x2_svUnitQuadCornerMatrix;

/* Draws one block of particles as the particle program did: entryCount particles of five quadwords after the block's
 * two header quadwords. Each particle is a textured strip of the four corners of the unit quad (x and y of -1 and 1)
 * with the texture corners of the unit quad, in its colour, with the texture, blend and test words of the program and
 * the clamp of the fixed state it sent first:
 * - the camera-facing form: the particle's position through the model-view matrix is its centre, its axes are turned
 *   by the camera matrix and moved to the centre, and the four corners are divided by the first corner's w;
 * - the alternate form (spinning particles, which lie in their own plane): the axes go through the model-view matrix
 *   too, and every corner is divided by its own w with its texture position kept with 1 / w. After a particle it
 *   draws, this form takes the next particle's centre from the texture position of the drawn particle's second corner
 *   instead of the next position (the original's program read the wrong register there); after one it leaves out, from
 *   the position.
 * Particles straddling the near plane are clipped in homogeneous clip space before dividing by w so depth stays exact. */
#define SEF_PARTICLE_BATCH_VERTS (64 * 6)
/* Minimum horizontal span (in 12.4 fixed point) for a single particle to possibly trigger
 * fullscreen cover widening in effect_cover (ZR_GAME_WIDTH - 48 pixels). */
#define SEF_PARTICLE_COVER_SPAN ((ZR_GAME_WIDTH - 48) * 16)

static int sef_particle_may_cover(const Zr2dVertex *vertices, int count) {
    int64_t x0 = vertices[0].x;
    int64_t x1 = x0;
    int i;

    for (i = 1; i < count; i++) {
        if (vertices[i].x < x0) {
            x0 = vertices[i].x;
        }
        if (vertices[i].x > x1) {
            x1 = vertices[i].x;
        }
    }
    return (x1 - x0) >= SEF_PARTICLE_COVER_SPAN;
}

static void sef_emit_particle_block(const SefUnpackBlock *block, int count, unsigned int entryCount) {
    const SefParticleWords *particles = (const SefParticleWords *)((const unsigned char *)block + 2 * 16);
    const float (*unit)[4] = (const float (*)[4])x2_svUnitQuadCornerMatrix;
    float center[4];
    float axes[4][4];
    int drawnBefore = 0;
    float secondTexture[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    ZrState state;
    float stScale[2];
    Zr2dVertex batch[SEF_PARTICLE_BATCH_VERTS];
    int batchCount = 0;
    unsigned int i;

    if (!x2_effect_state(&state, sefParticleProgram.tex0, sefParticleProgram.test, sefParticleProgram.alpha,
                         x2_effect_view_clamp(), stScale)) {
        return;
    }
    if (!sefParticleProgram.alternate) {
        const float (*camera)[4] = (const float (*)[4])sefParticleProgram.camera;

        memcpy(axes[0], camera[0], sizeof(axes[0]) * 3);
    }
    for (i = 0; i < entryCount && (int)(2 + i * 5 + 5) <= count; i++) {
        const SefParticleWords *particle = &particles[i];
        float rows[3][4];
        float clip[4][4];
        Zr2dVertex vertices[4];
        int corner;
        int row;
        int valid = 1;
        int inNear = 0;
        int allFar = 1;

        if (sefParticleProgram.alternate && drawnBefore) {
            sefParticleApply(center, secondTexture, sefParticleProgram.modelView);
        } else {
            sefParticleApply(center, particle->rows[3], sefParticleProgram.modelView);
        }
        if (sefParticleProgram.alternate) {
            for (row = 0; row < 3; row++) {
                sefParticleApply(rows[row], particle->rows[row], sefParticleProgram.modelView);
            }
        } else {
            memcpy(axes[3], center, sizeof(axes[3]));
            for (row = 0; row < 3; row++) {
                sefParticleApply(rows[row], particle->rows[row], axes);
            }
        }
        for (corner = 0; corner < 4; corner++) {
            const float *at = sefParticleProgram.corners[corner];
            int lane;

            for (lane = 0; lane < 4; lane++) {
                clip[corner][lane] = at[0] * rows[0][lane] + at[1] * rows[1][lane];
                clip[corner][lane] = clip[corner][lane] + at[2] * rows[2][lane];
                clip[corner][lane] = clip[corner][lane] + center[lane];
            }
            if (!sdvAlterClipFinite(clip[corner])) {
                valid = 0;
                break;
            }
            if (sefParticleProgram.alternate) {
                if (clip[corner][3] > SDV_NEAR_MIN_W && clip[corner][2] + clip[corner][3] >= 0.0f) {
                    inNear++;
                }
                if (!(clip[corner][2] > clip[corner][3])) {
                    allFar = 0;
                }
            } else {
                if (!(clip[corner][2] > clip[0][3])) {
                    allFar = 0;
                }
            }
        }
        if (!valid || allFar || (sefParticleProgram.alternate ? inNear == 0 : !(clip[0][3] > SDV_NEAR_MIN_W))) {
            drawnBefore = 0;
            continue;
        }
        if (sefParticleProgram.alternate && inNear < 4) {
            SefParticleClipVertex clipped[6];
            float clippedDivided[6][3];
            Zr2dVertex fan[6];
            int clipCount = sefParticleClipQuadNear(clipped, clip, unit);
            int clippedAllFar = 1;
            int ok = clipCount >= 3;
            int k;

            for (k = 0; ok && k < clipCount; k++) {
                float q;
                float s;
                float t;
                float uq;

                if (!sdvAlterClipFinite(clipped[k].clip) || !(clipped[k].clip[3] > SDV_NEAR_MIN_W)) {
                    ok = 0;
                    break;
                }
                if (!(clipped[k].clip[2] > clipped[k].clip[3])) {
                    clippedAllFar = 0;
                }
                q = zgs_console_div(1.0f, clipped[k].clip[3]);
                clippedDivided[k][0] = clipped[k].clip[0] * q;
                clippedDivided[k][1] = clipped[k].clip[1] * q;
                clippedDivided[k][2] = clipped[k].clip[2] * q;
                s = clipped[k].uv[0];
                t = clipped[k].uv[1];
                uq = clipped[k].uv[2];
                if (uq != 0.0f) {
                    s = zgs_console_div(s, uq);
                    t = zgs_console_div(t, uq);
                }
                x2_effect_vertex(&fan[k], clippedDivided[k], s * stScale[0], t * stScale[1], uq * q,
                                 x2_effect_rgba(particle->colour));
            }
            if (!ok || clippedAllFar || !sdvAlterProjectedVisible(clippedDivided, clipCount)) {
                drawnBefore = 0;
                continue;
            }
            drawnBefore = 1;
            {
                float w1 = clip[1][3] > SDV_NEAR_MIN_W ? clip[1][3] : clipped[1].clip[3];
                float q = zgs_console_div(1.0f, w1);

                secondTexture[0] = unit[1][0] * q;
                secondTexture[1] = unit[1][1] * q;
                secondTexture[2] = unit[1][2] * q;
                secondTexture[3] = unit[1][3];
            }
            if (sef_particle_may_cover(fan, clipCount)) {
                if (batchCount > 0) {
                    x2_effect_draw_triangles_raw(&state, batch, batchCount);
                    batchCount = 0;
                }
                x2_effect_draw(&state, X2_EFFECT_FAN, fan, clipCount);
            } else {
                int needed = (clipCount - 2) * 3;
                if (batchCount + needed > SEF_PARTICLE_BATCH_VERTS) {
                    x2_effect_draw_triangles_raw(&state, batch, batchCount);
                    batchCount = 0;
                }
                for (k = 1; k + 1 < clipCount; k++) {
                    batch[batchCount++] = fan[0];
                    batch[batchCount++] = fan[k];
                    batch[batchCount++] = fan[k + 1];
                }
            }
            continue;
        }
        {
            float divided[4][3];

            for (corner = 0; corner < 4; corner++) {
                float q = zgs_console_div(1.0f, clip[sefParticleProgram.alternate ? corner : 0][3]);
                float s = unit[corner][0];
                float t = unit[corner][1];
                float perspective = sefParticleProgram.alternate ? q : 1.0f;

                divided[corner][0] = clip[corner][0] * q;
                divided[corner][1] = clip[corner][1] * q;
                divided[corner][2] = clip[corner][2] * q;
                if (unit[corner][2] != 0.0f) {
                    s = zgs_console_div(s, unit[corner][2]);
                    t = zgs_console_div(t, unit[corner][2]);
                }
                x2_effect_vertex(&vertices[corner], divided[corner], s * stScale[0], t * stScale[1],
                                 unit[corner][2] * perspective, x2_effect_rgba(particle->colour));
            }
            if (!sdvAlterProjectedVisible(divided, 4)) {
                drawnBefore = 0;
                continue;
            }
        }
        drawnBefore = 1;
        if (sefParticleProgram.alternate) {
            /* The second corner's texture position times its 1 / w, w 0. */
            float q = zgs_console_div(1.0f, clip[1][3]);

            secondTexture[0] = unit[1][0] * q;
            secondTexture[1] = unit[1][1] * q;
            secondTexture[2] = unit[1][2] * q;
            secondTexture[3] = unit[1][3];
        }
        if (sef_particle_may_cover(vertices, 4)) {
            if (batchCount > 0) {
                x2_effect_draw_triangles_raw(&state, batch, batchCount);
                batchCount = 0;
            }
            x2_effect_draw(&state, X2_EFFECT_STRIP, vertices, 4);
        } else {
            if (batchCount + 6 > SEF_PARTICLE_BATCH_VERTS) {
                x2_effect_draw_triangles_raw(&state, batch, batchCount);
                batchCount = 0;
            }
            batch[batchCount++] = vertices[0];
            batch[batchCount++] = vertices[1];
            batch[batchCount++] = vertices[2];
            batch[batchCount++] = vertices[1];
            batch[batchCount++] = vertices[2];
            batch[batchCount++] = vertices[3];
        }
    }
    if (batchCount > 0) {
        x2_effect_draw_triangles_raw(&state, batch, batchCount);
    }
}

void x2_sefPacketFlush(void) {
    sef_emit_vu_flush();
}

void x2_sefPacketMscnt(void) {
    sef_emit_vu_continue();
}

/* blockSize (always 0x28 at every caller) is read nowhere here. */
void x2_sefPacketUnpackRef(SefUnpackBlock *block, int blockSize, int count, unsigned int entryCount) {
    x2_sefPacketMscnt();
    block->data.entryCount = entryCount;
    block->unpackCode = VIF_UNPACK_V4_32_USN | ((unsigned int)(count - 1) << 16);
    sef_emit_particle_block(block, count, entryCount);
}

/* Opens a VIF UNPACK of the following data: VU address, UNPACK command, cycle and write lengths
   (pxy_packet_state.c calls it too). */
/* The corners of a unit quad, (x, y, 0, 1) for x, y = -1, 1, as vectors and as the eight doublewords
 * sefBuildCameraPacket copies. */
typedef union SefQuadCorners {
    DoublewordAlignedVector4 corner[4];
    u64 words[8];
} SefQuadCorners;

/* The VU packet at sefVuPacket: sefBuildVuPacket sends 0x11 quadwords from +0x00, 0xD from +0x40
 * or 3 from +0xE0. */
typedef struct SefVuPacket {
    SefQuadCorners corners;  /* +0x00: copy of sefQuadCorners (sefBuildCameraPacket) */
    Matrix4 modelViewMatrix; /* +0x40: *sefViewMatrixPtr x the model matrix (sefBuildModelPacket) */
    Matrix4 cameraMatrix;    /* +0x80: copy of sefViewCameraMatrix (sefBuildModelPacket) */
    u64 stripTag;            /* +0xC0: GIF tag: NLOOP 1, EOP, PRIM 0x54 (textured, blended triangle strip), NREG 13 */
    u64 stripRegisters;      /* +0xC8: its registers: A+D, then ST, RGBAQ and XYZ2 for four vertices */
    u64 settingsTag;         /* +0xD0: GIF tag of the three A+D pairs from tex0 on: NLOOP 3, EOP, NREG 1 */
    u64 settingsRegisters;   /* +0xD8: GIF_AD */
    u64 tex0;                /* +0xE0: A+D TEX0_1 value */
    u64 tex0Register;        /* +0xE8: GS_TEX0_1 */
    u64 alpha;               /* +0xF0: A+D ALPHA_1 value */
    u64 alphaRegister;       /* +0xF8: GS_ALPHA_1 */
    u64 test;                /* +0x100: A+D TEST_1 value (sefSetupEmitterPacket) */
    u64 testRegister;        /* +0x108: GS_TEST_1 */
} SefVuPacket;

static SefVuPacket sefVuPacket;

/* Sends the camera part of sefVuPacket to the particle program: the corners of the unit quad and the two matrices (the
 * original's first 0x11 quadwords of it, with the strip tag). */
static void sef_emit_vu_camera(const SefVuPacket *vuPacket) {
    memcpy(sefParticleProgram.corners, vuPacket->corners.corner, sizeof(sefParticleProgram.corners));
    memcpy(sefParticleProgram.modelView, vuPacket->modelViewMatrix, sizeof(sefParticleProgram.modelView));
    memcpy(sefParticleProgram.camera, vuPacket->cameraMatrix, sizeof(sefParticleProgram.camera));
}

/* Starts the particle program in one of its two forms (alternate: the spinning particles) and sends the model part of
 * sefVuPacket: for kind 1 both matrices and the texture, blend and test words, for kind 2 the three words alone (the
 * matrices of the emitter before stay, as in the original). */
static void sef_emit_vu_model(const SefVuPacket *vuPacket, int kind, int alternate) {
    sefParticleProgram.alternate = alternate != 0;
    if (kind == 1) {
        memcpy(sefParticleProgram.modelView, vuPacket->modelViewMatrix, sizeof(sefParticleProgram.modelView));
        memcpy(sefParticleProgram.camera, vuPacket->cameraMatrix, sizeof(sefParticleProgram.camera));
    }
    sefParticleProgram.tex0 = vuPacket->tex0;
    sefParticleProgram.alpha = vuPacket->alpha;
    sefParticleProgram.test = vuPacket->test;
}

void x2_sefBuildVuPacket(int kind, int alternate) {
    if (kind == 0) {
        sef_emit_vu_camera(&sefVuPacket);
    } else {
        sef_emit_vu_model(&sefVuPacket, kind, alternate);
    }
}

/* The height of the floor under the effects, set by sefRunEmitters. A one-member record (alias set device): the
 * member read has the float alias set, so the scheduler does not tie the load to the liveCount store that follows
 * it; sefUpdateKinds8To10Particles, sefUpdateKinds11To13Particles, sefUpdateKinds14To16Particles and
 * sefUpdateKinds17To19Particles depend on it. */
typedef struct SefFloor {
    f32 height;
} SefFloor;

/* The active camera's view matrix (sefBuildCameraPacket), the kind sefDrawResources drew last, and the floor height.
 * The floor record sits at 0x69E334: the original object was 4-aligned, while the record is 8-aligned, so the data
 * carve places this .sbss in two spans at their original addresses. */
static Matrix4 *sefViewMatrixPtr;
static int sefLastDrawnKind;
static SefFloor sefFloorHeight;
extern Matrix4 x2_sefCameraMatrix[1];
/* The unit quad (rodata). */
extern const SefQuadCorners x2_sefQuadCorners;

/* Takes the active camera's view matrix (sefViewMatrixPtr) into the VU packet and sefViewCameraMatrix (view x
   sefCameraMatrix),
 * and fills the packet's quad corners, GIF tags and depth test. */
void x2_sefBuildCameraPacket(void) {
    XglCamera *camera;

    camera = x2_xglStudioGetActiveCamera();
    sefViewMatrixPtr = &camera->volume[0].viewMatrix;
    QuadwordCopyMatrixT0(&sefVuPacket.modelViewMatrix, sefViewMatrixPtr);
    x2_MMathMulMatrix(&sefViewCameraMatrix, sefViewMatrixPtr, x2_sefCameraMatrix);
    sefVuPacket.stripTag = 0xD02A400000008001ULL;
    sefVuPacket.stripRegisters = 0x000512512512512EULL;
    sefVuPacket.settingsTag = 0x1000000000008003ULL;
    sefVuPacket.settingsRegisters = GIF_AD;
    sefVuPacket.test = GS_SET_TEST(1, 6, 0, 0, 0, 0, 1, 2);
    sefVuPacket.testRegister = GS_TEST_1;
    sefVuPacket.corners.words[0] = x2_sefQuadCorners.words[0];
    sefVuPacket.corners.words[1] = x2_sefQuadCorners.words[1];
    sefVuPacket.corners.words[2] = x2_sefQuadCorners.words[2];
    sefVuPacket.corners.words[3] = x2_sefQuadCorners.words[3];
    sefVuPacket.corners.words[4] = x2_sefQuadCorners.words[4];
    sefVuPacket.corners.words[5] = x2_sefQuadCorners.words[5];
    sefVuPacket.corners.words[6] = x2_sefQuadCorners.words[6];
    sefVuPacket.corners.words[7] = x2_sefQuadCorners.words[7];
}

/*
 * Fills the packet's model-view and camera matrices and its TEX0_1/ALPHA_1 A+D pairs for emitter emitterIndex.
 * Additive blending for blend kinds 3-4; 5-7 for even emitter indices; 11-13 for emitters 0 and 3; 14-16 for
 * emitters 0 and 1; 17-19 for emitter 2; 20 for emitter 1. Normal blending otherwise. Each test keeps its own
 * store, as the original's one block per test shows.
 */
void x2_sefBuildModelPacket(u64 tex0, Matrix4 *matrix, int blendKind, int emitterIndex) {
    x2_MMathMulMatrix(&sefVuPacket.modelViewMatrix, sefViewMatrixPtr, matrix);
    QuadwordCopyMatrixT0(&sefVuPacket.cameraMatrix, &sefViewCameraMatrix);
    sefVuPacket.tex0 = tex0;
    sefVuPacket.tex0Register = GS_TEX0_1;
    if (blendKind >= 3 && blendKind <= 4) {
        sefVuPacket.alpha = x2_sefAlphaBlendValues[1];
    } else if (blendKind >= 5 && blendKind <= 7) {
        if (emitterIndex & 1) {
            sefVuPacket.alpha = x2_sefAlphaBlendValues[0];
        } else {
            sefVuPacket.alpha = x2_sefAlphaBlendValues[1];
        }
    } else if (blendKind >= 11 && blendKind <= 13 && (emitterIndex == 0 || emitterIndex == 3)) {
        sefVuPacket.alpha = x2_sefAlphaBlendValues[1];
    } else if (blendKind >= 14 && blendKind <= 16 && emitterIndex < 2) {
        sefVuPacket.alpha = x2_sefAlphaBlendValues[1];
    } else if (blendKind >= 17 && blendKind <= 19 && emitterIndex == 2) {
        sefVuPacket.alpha = x2_sefAlphaBlendValues[1];
    } else if (blendKind == 20 && emitterIndex == 1) {
        sefVuPacket.alpha = x2_sefAlphaBlendValues[1];
    } else {
        sefVuPacket.alpha = x2_sefAlphaBlendValues[0];
    }
    sefVuPacket.alphaRegister = GS_ALPHA_1;
}

int x2_sefActiveCount = 0;
f32 x2_sefKind3StartRadii[2] = {0.2f, 0.1f};

/* The unit quad, read by sefBuildCameraPacket above. */
const SefQuadCorners x2_sefQuadCorners = {
    {{-1.0f, 1.0f, 0.0f, 1.0f}, {1.0f, 1.0f, 0.0f, 1.0f}, {-1.0f, -1.0f, 0.0f, 1.0f}, {1.0f, -1.0f, 0.0f, 1.0f}}};

int x2_sefGetActiveCount(void) {
    return x2_sefActiveCount;
}

/* One 0x28-byte emitter of a resource slot: it spawns particles into its ring of pool indices
 * (sefSpawnHandlers per kind) and its group update ages them (sefUpdateHandlers per kind). */
typedef struct SefEmitter {
    u64 tex0;                  /* +0x00: GS TEX0_1 value of the emitter's image (sefSetupEmitterPacket) */
    unsigned short *particles; /* +0x08: ring of sefEntryPool indices, particleCount long; 0 for a free entry */
    f32 elapsed;               /* +0x0C: frames run; truncated to the frame number */
    f32 delay;                 /* +0x10: frames left before the emitter runs, counted down by sefRunEmitters */
    int frame;                 /* +0x14: the last whole frame handled; -1 until the first */
    short cursor;              /* +0x18: where the search for a free ring entry starts */
    short liveCount;           /* +0x1A: activity count of the last update: its live particles (kind 20 always 1) */
    short spawned;             /* +0x1C: set by the emitters that spawn only once */
    short createdFlag;         /* +0x1E: set to 1 when the slot is created; no reader in main, ov01 or ov02 */
    short clearedOnCreate[2];  /* +0x20: zeroed when the slot is created; no reader in main, ov01 or ov02 */
    u8 unmodeled_24[0x28 - 0x24];
} SefEmitter;

/* A texture and its palette (image numbers in the effect's type list) for one emitter. */
typedef struct SefImagePair {
    short image;
    short clut;
} SefImagePair;

/* The part of a resource slot from +0x40 on (offsets below are slot offsets). sefSetSlotFlags walks the
 * table through this part: its loop pointer starts at sefResourceTable + 0x40. */
typedef struct ResourceBody {
    int resetFlag; /* +0x40: set to 1 by sefReleaseCellSlot after the slot is cleared */
    int flags;     /* +0x44: bit flags (RESOURCE_FLAG_*), set by sefSetSlotFlags and sefObjectSetFlags */
    /* +0x48: nonzero while the slot is in use. sefCreateResourceSlot stores its pairs argument here (the caller's
     * stack array, so a slot created with no pairs stays free); it is only tested against 0, never dereferenced. */
    const SefImagePair *activePairs;
    u8 unmodeled_4c[0x50 - 0x4c];
    /* +0x50: the owning actor or record (uwamono_objx.c passes pointers to sefSetRecordOwner); saved with the slot.
     * Typed as sef.c's SefSavedEffect holds it: a void * here changes sefCollectPersistentSlots' copies. */
    struct SefGroupObject *owner;
    u8 unmodeled_54[0x58 - 0x54];
    /* +0x58: saved with the slot and written back by sefPopEffect; no reader here. A pointer typed like owner:
     * as an int or a void *, sefCollectPersistentSlots's field copies come out in another order. */
    struct SefGroupObject *savedWord;
    /* A cell record of the effect list (SefEffectRecord) is the head of this slot: typeListIndex, visible and key
     * sit where its entryId, gate and ownerKey sit. The record holds values[3] and requestTail as words of a
     * pointer's size here, so the gap is that much longer than the original's 0x10 bytes. */
    u8 unmodeled_5c[0x6c - 0x5c + 4 * (sizeof(void *) - 4)];
    s16 typeListIndex; /* +0x6C: image type list of the effect (sefSearchMapperIndex), passed to svGetImageListItem */
    s16 visible;       /* +0x6E: set to 1 when the slot is set up; zero skips drawing */
    u8 unmodeled_70[0x74 - 0x70];
    int key; /* +0x74: the owner key that releases or flags the slot */
    u8 unmodeled_78[0x80 - 0x78];
    Matrix4 matrix;         /* +0x80: the slot's model matrix, handed to sefBuildModelPacket */
    SefEmitter emitters[5]; /* +0xC0 */
    /* +0x188: this slot's particle-index rings inside the small-cell heap (particleCount entries per
     * emitter), nonzero while the slot owns cells; sefReleaseCellSlot frees it with smFreeHandle(void *). */
    unsigned short *handle;
    int particleCount;   /* +0x18C: entries of each emitter's ring (a power of two) */
    int emitterCount;    /* +0x190: emitters in use: the loop bound of sefRunEmitters and sefDrawResources */
    s16 kind;            /* +0x194: effect kind: selects the handlers in sefSpawnHandlers and sefUpdateHandlers */
    s16 liveCount;       /* +0x196: sum of the emitters' liveCount, recounted by sefRunEmitters */
    s16 clearedOnCreate; /* +0x198: zeroed when the slot is created; no reader in main, ov01 or ov02 */
    u8 unmodeled_19a[0x1a0 - 0x19a];
} ResourceBody;

/* ResourceBody.flags bits read by sefRunEmitters (SUSPENDED is also set and cleared by sefResetSlotRecords). */
#define RESOURCE_FLAG_NO_DEPTH_TEST 0x4    /* sefSetupEmitterPacket draws the slot with the depth test off */
#define RESOURCE_FLAG_PAUSED 0x80          /* the spawn handler is skipped and an empty slot is kept */
#define RESOURCE_FLAG_SUSPENDED 0x400000   /* the slot is not updated at all */
#define RESOURCE_FLAG_PERSISTENT 0x4000000 /* an empty slot is kept */

/* One resource slot of sefResourceTable, 0x1A0 bytes in the original; only the fields the code touches are named. With
 * 8-byte pointers it is larger, and it is kept a multiple of 16 so that every slot has its vectors 16-byte aligned. */
typedef struct ResourceSlot {
    _Alignas(16) Vector4 position; /* +0x00: w set to 1.0f per draw by sefDrawResources */
    Vector4 rotation; /* +0x10 */
    Vector4 scale;    /* +0x20 */
    Vector4 tint;     /* +0x30: colour multiplier of the drawn particles (sefDrawEmitter);
                       * 1, 1, 1 draws them untinted; the slot is created with it set to ones */
    ResourceBody body;
} ResourceSlot;

_Static_assert(offsetof(ResourceSlot, body.resetFlag) == offsetof(SefEffectRecord, cellSlot), "slot head");
_Static_assert(offsetof(ResourceSlot, body.flags) == offsetof(SefEffectRecord, flags), "slot head");
_Static_assert(offsetof(ResourceSlot, body.activePairs) == offsetof(SefEffectRecord, inUse), "slot head");
_Static_assert(offsetof(ResourceSlot, body.owner) == offsetof(SefEffectRecord, owner), "slot head");
_Static_assert(offsetof(ResourceSlot, body.savedWord) == offsetof(SefEffectRecord, object), "slot head");
_Static_assert(offsetof(ResourceSlot, body.typeListIndex) == offsetof(SefEffectRecord, entryId), "slot head");
_Static_assert(offsetof(ResourceSlot, body.visible) == offsetof(SefEffectRecord, gate), "slot head");
_Static_assert(offsetof(ResourceSlot, body.key) == offsetof(SefEffectRecord, ownerKey), "slot head");

/* The slot table: SEF_RESOURCE_SLOT_COUNT slots. */
#define SEF_RESOURCE_SLOT_COUNT 192

extern ResourceSlot x2_sefResourceTable[SEF_RESOURCE_SLOT_COUNT];

/* PORT: the particles and the slots between two logic frames (see sefShowBegin in sef.c): a particle's place and
 * size, a slot's place, scale and the place of its matrix. */
static SefShowKept sdvShowEntries[SEF_POOL_RING_SIZE + 1];
static SefShowKept sdvShowSlots[SEF_RESOURCE_SLOT_COUNT];

static void sdvShowEntryValues(SefPoolEntry *entry, float *values[SEF_SHOW_VALUES_MAX]) {
    int component;

    for (component = 0; component < 3; component++) {
        values[component] = &entry->matrix[3][component];
    }
    for (component = 0; component < 4; component++) {
        values[3 + component] = &(&entry->drift.scale.x)[component];
    }
}

#define SDV_SHOW_ENTRY_VALUES 7

static void sdvShowSlotValues(ResourceSlot *slot, float *values[SEF_SHOW_VALUES_MAX]) {
    int component;

    for (component = 0; component < 3; component++) {
        values[component] = &(&slot->position.x)[component];
        values[3 + component] = &(&slot->scale.x)[component];
        values[6 + component] = &slot->body.matrix[3][component];
    }
}

#define SDV_SHOW_SLOT_VALUES 9

/* A particle or a slot taken anew. */
static void sdvShowForgetEntry(int index) {
    if (index > 0 && index <= SEF_POOL_RING_SIZE) {
        x2_sefShowForget(&sdvShowEntries[index]);
    }
}

static void sdvShowForgetSlot(int index) {
    if (index >= 0 && index < SEF_RESOURCE_SLOT_COUNT) {
        x2_sefShowForget(&sdvShowSlots[index]);
    }
}

void x2_sdvShowKeep(unsigned long long logic) {
    float *values[SEF_SHOW_VALUES_MAX];
    int i;

    for (i = 1; i <= SEF_POOL_RING_SIZE; i++) {
        if (sefEntryPool.entries[i].record.life == 0) {
            x2_sefShowForget(&sdvShowEntries[i]);
            continue;
        }
        sdvShowEntryValues(&sefEntryPool.entries[i], values);
        x2_sefShowKeep(&sdvShowEntries[i], values, SDV_SHOW_ENTRY_VALUES, logic);
    }
    for (i = 0; i < SEF_RESOURCE_SLOT_COUNT; i++) {
        if (x2_sefResourceTable[i].body.activePairs == 0) {
            x2_sefShowForget(&sdvShowSlots[i]);
            continue;
        }
        sdvShowSlotValues(&x2_sefResourceTable[i], values);
        x2_sefShowKeep(&sdvShowSlots[i], values, SDV_SHOW_SLOT_VALUES, logic);
    }
    for (i = 0; i < 49; i++) {
        sdvAlterShowKeep(i, logic);
    }
}

void x2_sdvShowPut(float r) {
    float *values[SEF_SHOW_VALUES_MAX];
    int i;

    for (i = 1; i <= SEF_POOL_RING_SIZE; i++) {
        if (sdvShowEntries[i].paired) {
            sdvShowEntryValues(&sefEntryPool.entries[i], values);
            x2_sefShowPut(&sdvShowEntries[i], values, SDV_SHOW_ENTRY_VALUES, r);
        }
    }
    for (i = 0; i < SEF_RESOURCE_SLOT_COUNT; i++) {
        if (sdvShowSlots[i].paired) {
            sdvShowSlotValues(&x2_sefResourceTable[i], values);
            x2_sefShowPut(&sdvShowSlots[i], values, SDV_SHOW_SLOT_VALUES, r);
        }
    }
    for (i = 0; i < 49; i++) {
        if (sdvAlterShow[i].logic != SEF_SHOW_NONE) {
            sdvAlterShowPut(i, sdvAlterShow[i].logic, r);
        }
    }
}

void x2_sdvShowTake(void) {
    float *values[SEF_SHOW_VALUES_MAX];
    int i;

    for (i = 1; i <= SEF_POOL_RING_SIZE; i++) {
        if (sdvShowEntries[i].put != 0) {
            sdvShowEntryValues(&sefEntryPool.entries[i], values);
            x2_sefShowTake(&sdvShowEntries[i], values, SDV_SHOW_ENTRY_VALUES);
        }
    }
    for (i = 0; i < SEF_RESOURCE_SLOT_COUNT; i++) {
        if (sdvShowSlots[i].put != 0) {
            sdvShowSlotValues(&x2_sefResourceTable[i], values);
            x2_sefShowTake(&sdvShowSlots[i], values, SDV_SHOW_SLOT_VALUES);
        }
    }
    for (i = 0; i < 49; i++) {
        sdvAlterShowTake(i);
    }
}

static unsigned int sdvShowChecks;

void x2_sdvShowAudit(unsigned long long logic, float reached) {
    float place;
    int i;

    for (i = 1; i <= SEF_POOL_RING_SIZE; i++) {
        if (sdvShowEntries[i].paired && sdvShowEntries[i].logic + 1 == logic) {
            if (x2_sefShowDiffers(&sdvShowEntries[i], SDV_SHOW_ENTRY_VALUES, reached, &place)) {
                x2_step_pose_mismatch(X2_STEP_POSE_EFFECT, 0x10000 + i, logic, reached, place, 0.0f);
            }
            x2_step_pose_count(X2_STEP_POSE_EFFECT, ++sdvShowChecks);
        }
    }
    for (i = 0; i < SEF_RESOURCE_SLOT_COUNT; i++) {
        if (sdvShowSlots[i].paired && sdvShowSlots[i].logic + 1 == logic) {
            if (x2_sefShowDiffers(&sdvShowSlots[i], SDV_SHOW_SLOT_VALUES, reached, &place)) {
                x2_step_pose_mismatch(X2_STEP_POSE_EFFECT, 0x20000 + i, logic, reached, place, 0.0f);
            }
            x2_step_pose_count(X2_STEP_POSE_EFFECT, ++sdvShowChecks);
        }
    }
    for (i = 0; i < 49; i++) {
        if (sdvAlterShow[i].place.paired && sdvAlterShow[i].place.logic + 1 == logic) {
            if (x2_sefShowDiffers(&sdvAlterShow[i].place, 3, reached, &place)) {
                x2_step_pose_mismatch(X2_STEP_POSE_EFFECT, 0x30000 + i, logic, reached, place, 0.0f);
            }
            x2_step_pose_count(X2_STEP_POSE_EFFECT, ++sdvShowChecks);
        }
    }
}

/* Clears the active count (sefActiveCount) and the whole slot table. */
void x2_sefResetResourceTable(void) {
    x2_sefActiveCount = 0;
    memset(x2_sefResourceTable, 0, sizeof(x2_sefResourceTable));
}

void x2_sefResetAll(void) {
    x2_sefReleaseByKey(-1);
    x2_sefResetBuffers();
    x2_sefResetResourceTable();
}

/* Releases every active slot whose key matches (a negative key matches all), then clears the active count. */
void x2_sefReleaseByKey(int key) {
    int index;

    for (index = 0; index < SEF_RESOURCE_SLOT_COUNT; index++) {
        if (x2_sefResourceTable[index].body.activePairs != 0 && x2_sefResourceTable[index].body.handle != 0 &&
            (key < 0 || key == x2_sefResourceTable[index].body.key)) {
            x2_sefReleaseCellSlot(&x2_sefResourceTable[index]);
        }
    }
    x2_sefActiveCount = 0;
}

/* Sets flagBits in every active slot whose key matches; a negative key matches all. */
void x2_sefSetSlotFlags(int key, int flagBits) {
    ResourceSlot *table;
    int index;
    ResourceBody *body;

    table = x2_sefResourceTable;
    for (index = 0; index < SEF_RESOURCE_SLOT_COUNT; index++) {
        body = &table[index].body;
        if (body->activePairs != 0 && body->handle != 0 && (key < 0 || key == body->key)) {
            body->flags |= flagBits;
        }
    }
}

/* Clears flagBits in every active slot whose key matches; a negative key matches all. */
void x2_sefClearSlotFlags(int key, int flagBits) {
    ResourceSlot *table;
    int index;
    ResourceBody *body;

    table = x2_sefResourceTable;
    for (index = 0; index < SEF_RESOURCE_SLOT_COUNT; index++) {
        body = &table[index].body;
        if (body->activePairs != 0 && body->handle != 0 && (key < 0 || key == body->key)) {
            body->flags &= ~flagBits;
        }
    }
}

/* Frees every particle the slot's rings still hold: the pool entry's life goes to 0 and the ring entry with it. */
void x2_sefFreeSlotCells(ResourceSlot *slot) {
    int i;

    for (i = 0; i < slot->body.particleCount * slot->body.emitterCount; i++) {
        if (slot->body.handle[i] != 0) {
            sefEntryPool.entries[slot->body.handle[i]].fade.life = 0.0f;
            slot->body.handle[i] = 0;
        }
    }
}

/* Stores (1, 1, 1, 1) through vector. */
static inline void sefSetOnes(Vector4 *vector) {
    vector->x = 1.0f;
    vector->y = 1.0f;
    vector->z = 1.0f;
    vector->w = 1.0f;
}

/* Loads rows 0..2 of MMathUnitMatrix into destination and (0, 0, 0, 1) as row 3. */
static inline void sefLoadUnitMatrix(Matrix4 *destination) {
    memcpy((*destination)[0], x2_MMathUnitMatrix[0], sizeof(Vector4) * 3);
    (*destination)[3][0] = 0.0f;
    (*destination)[3][1] = 0.0f;
    (*destination)[3][2] = 0.0f;
    (*destination)[3][3] = 1.0f;
}

/* Particles in each emitter ring, per effect kind. */
extern short x2_sefRingSizes[];

/* Creates a resource slot for effectId: the first free slot from slotIndex on (0 when negative; a busy
 * slotIndex fails), with emitterCount emitters drawing pairs. Ids 0x100C83A7 and 0x100C83A8 become
 * 0x100C8399 and 0x100C839A at five times the scale. Returns the slot, 0 on failure. rotation, the block
 * sefCreateEffectCf2 passes on, is not read. */
ResourceSlot *x2_sefCreateResourceSlot(int effectId, SefImagePair *pairs, int kind, const Vector4 *position,
                                    Vector4 *rotation, Vector4 *scale, int emitterCount, int slotIndex, f32 delayStep) {
    int enlarged;
    int size;
    unsigned short *rings;
    ResourceSlot *slot;
    SefEmitter *emitter;
    SvTypeListEntry *image;
    SvTypeListEntry *clut;
    int typeListIndex;
    int index;
    int emitterIndex;
    int psm;
    const SefImagePair *busy;

    size = x2_sefRingSizes[kind] * emitterCount * 2;
    enlarged = 0;
    rings = x2_smAllocSmall(size);
    if (rings == 0) {
        return 0;
    }
    if (effectId == 0x100C83A7) {
        effectId = 0x100C8399;
        enlarged = 1;
    } else if (effectId == 0x100C83A8) {
        effectId = 0x100C839A;
        enlarged = 1;
    }
    index = 0;
    if (slotIndex >= 0) {
        busy = x2_sefResourceTable[slotIndex].body.activePairs;
        index = slotIndex;
        if (busy != 0) {
            return 0;
        }
    }
    for (; index < SEF_RESOURCE_SLOT_COUNT; index++) {
        slot = &x2_sefResourceTable[index];
        if (slot->body.activePairs == 0) {
            typeListIndex = x2_sefSearchMapperIndex(0x100C8384);
            memset(rings, 0, size);
            memset(slot, 0, sizeof(ResourceSlot));
            /* PORT: a slot taken anew is shown at once in its place. */
            sdvShowForgetSlot(index);
            slot->body.activePairs = pairs;
            slot->body.key = effectId;
            slot->body.particleCount = x2_sefRingSizes[kind];
            slot->body.handle = rings;
            slot->body.kind = kind;
            slot->body.typeListIndex = typeListIndex;
            slot->body.resetFlag = 1;
            slot->body.emitterCount = emitterCount;
            slot->body.clearedOnCreate = 0;
            slot->body.liveCount = 0;
            slot->body.visible = 1;
            sefSetOnes(&slot->tint);
            Vu0SetOrigin(&slot->rotation);
            if (position != 0) {
                QuadwordCopyT0(&slot->position, position);
            } else {
                Vu0SetOrigin(&slot->position);
            }
            if (scale != 0) {
                QuadwordCopyT0(&slot->scale, scale);
            } else {
                sefSetOnes(&slot->scale);
            }
            if (enlarged) {
                Vu0SefScaleVectorXYZNI(&slot->scale, &slot->scale, 5.0f);
            }
            emitterIndex = 0;
            if (emitterCount > 0) {
                emitter = slot->body.emitters;
                do {
                    emitter->frame = -1;
                    emitter->cursor = 0;
                    emitter->spawned = 0;
                    emitter->createdFlag = 1;
                    emitter->clearedOnCreate[0] = 0;
                    emitter->delay = delayStep * emitterIndex;
                    emitter->clearedOnCreate[1] = 0;
                    emitter->elapsed = 0;
                    emitter->particles = rings + slot->body.particleCount * emitterIndex;
                    if (pairs != 0) {
                        image = x2_svGetImageListItem(typeListIndex, pairs[emitterIndex].image);
                        clut = x2_svGetImageListItem(typeListIndex, pairs[emitterIndex].clut);
                        if (image != 0 && clut != 0) {
                            psm = image->bitsPerPixel == 8 ? GS_PSMT8 : GS_PSMT4;
                            emitter->tex0 = GS_SET_TEX0(image->basePointer, image->bufferWidthPixels >> 6, psm,
                                                        image->textureWidthExponent, image->textureHeightExponent, 1, 0,
                                                        clut->basePointer, 0, 0, 0, 1);
                        }
                    }
                    emitter++;
                    emitterIndex++;
                } while (emitterIndex < emitterCount);
            }
            sefLoadUnitMatrix(&slot->body.matrix);
            if (slot->body.kind < 5 || (slot->body.kind >= 20 && slot->body.kind <= 21)) {
                slot->body.flags |= RESOURCE_FLAG_PERSISTENT;
            }
            slot->body.flags |= 2;
            return slot;
        }
    }
    if (rings != 0) {
        x2_smFreeHandle(rings);
    }
    return 0;
}

/* Frees the particles of a slot that owns cells and resets its emitters' frame, elapsed time and delay (the one-shot
 * spawned latch is kept), then sets or clears its suspended flag. */
void x2_sefResetSlotRecords(ResourceSlot *slot, int suspend) {
    int index;

    if (slot != 0 && slot->body.handle != 0) {
        x2_sefFreeSlotCells(slot);
        for (index = 0; index < slot->body.emitterCount; index++) {
            slot->body.emitters[index].frame = -1;
            slot->body.emitters[index].elapsed = 0.0f;
            slot->body.emitters[index].delay = 0.0f;
        }
        if (suspend) {
            slot->body.flags |= RESOURCE_FLAG_SUSPENDED;
        } else {
            slot->body.flags &= ~RESOURCE_FLAG_SUSPENDED;
        }
    }
}

void x2_sefObjectSetFlags(ResourceSlot *slot, int mask) {
    if (slot != 0 && slot->body.handle != 0) {
        slot->body.flags |= mask;
    }
}

void x2_sefObjectClearFlags(ResourceSlot *slot, int mask) {
    if (slot != 0 && slot->body.handle != 0) {
        slot->body.flags &= ~mask;
    }
}

void x2_sefReleaseCellSlot(ResourceSlot *slot) {
    if (slot != 0 && slot->body.handle != 0) {
        x2_sefFreeSlotCells(slot);
        x2_smFreeHandle(slot->body.handle);
        memset(slot, 0, sizeof(ResourceSlot));
        slot->body.resetFlag = 1;
    }
}

/* Picks the image pairs and emitter count for an effect kind (ids 0x100C83A7 and 0x100C83A8 force kinds 20
 * and 21) and creates its resource slot through sefCreateResourceSlot (rotation is only passed on). */
ResourceSlot *x2_sefCreateKindResourceSlot(int effectId, SefImageSource *sources, int kind, const Vector4 *position,
                                        Vector4 *rotation, Vector4 *scale, int slotIndex) {
    SefImagePair pairs[5];

    if (effectId == 0x100C83A7) {
        kind = 20;
    }
    if (effectId == 0x100C83A8) {
        kind = 21;
    }
    if (kind < 0) {
        return 0;
    }
    if (kind < 3) {
        pairs[0].image = sources[0].image;
        pairs[0].clut = sources[0].clut;
        return x2_sefCreateResourceSlot(effectId, pairs, kind, position, rotation, scale, 1, slotIndex, 0.0f);
    } else if (kind == 3) {
        pairs[0].image = sources[1].image;
        pairs[0].clut = sources[1].clut;
        pairs[1].image = sources[2].image;
        pairs[1].clut = sources[2].clut;
        return x2_sefCreateResourceSlot(effectId, pairs, 3, position, rotation, scale, 2, slotIndex, 0.0f);
    } else if (kind == 4) {
        pairs[0].image = sources[1].image;
        pairs[0].clut = sources[1].clut;
        pairs[1].image = sources[2].image;
        pairs[1].clut = sources[2].clut;
        return x2_sefCreateResourceSlot(effectId, pairs, 4, position, rotation, scale, 2, slotIndex, 0.0f);
    } else if (kind >= 5 && kind <= 7) {
        pairs[0].image = sources[3].image;
        pairs[0].clut = sources[3].clut;
        pairs[1].image = sources[0].image;
        pairs[1].clut = sources[0].clut;
        return x2_sefCreateResourceSlot(effectId, pairs, kind, position, rotation, scale, 2, slotIndex, 1.0f);
    } else if (kind >= 8 && kind <= 10) {
        pairs[0].image = sources[0].image;
        pairs[0].clut = sources[0].clut;
        pairs[1].image = sources[5].image;
        pairs[1].clut = sources[5].clut;
        pairs[2].image = sources[4].image;
        pairs[2].clut = sources[4].clut;
        pairs[3].image = sources[0].image;
        pairs[3].clut = sources[0].clut;
        return x2_sefCreateResourceSlot(effectId, pairs, kind, position, rotation, scale, 4, slotIndex, 1.0f);
    } else if (kind >= 11 && kind <= 13) {
        pairs[0].image = sources[3].image;
        pairs[0].clut = sources[3].clut;
        pairs[1].image = sources[0].image;
        pairs[1].clut = sources[0].clut;
        pairs[2].image = sources[7].image;
        pairs[2].clut = sources[7].clut;
        return x2_sefCreateResourceSlot(effectId, pairs, kind, position, rotation, scale, 3, slotIndex, 1.0f);
    } else if (kind >= 22 && kind <= 24) {
        pairs[0].image = sources[0].image;
        pairs[0].clut = sources[0].clut;
        pairs[1].image = sources[7].image;
        pairs[1].clut = sources[7].clut;
        pairs[2].image = sources[7].image;
        pairs[2].clut = sources[7].clut;
        pairs[3].image = sources[0].image;
        pairs[3].clut = sources[0].clut;
        return x2_sefCreateResourceSlot(effectId, pairs, kind, position, rotation, scale, 4, slotIndex, 1.0f);
    } else if (kind >= 14 && kind <= 16) {
        pairs[0].image = sources[8].image;
        pairs[0].clut = sources[8].clut;
        pairs[1].image = sources[9].image;
        pairs[1].clut = sources[9].clut;
        pairs[2].image = sources[10].image;
        pairs[2].clut = sources[10].clut;
        pairs[3].image = sources[11].image;
        pairs[3].clut = sources[11].clut;
        pairs[4].image = sources[12].image;
        pairs[4].clut = sources[12].clut;
        return x2_sefCreateResourceSlot(effectId, pairs, kind, position, rotation, scale, 5, slotIndex, 1.0f);
    } else if (kind >= 17 && kind <= 19) {
        pairs[0].image = sources[0].image;
        pairs[0].clut = sources[0].clut;
        pairs[1].image = sources[0].image;
        pairs[1].clut = sources[0].clut;
        pairs[2].image = sources[13].image;
        pairs[2].clut = sources[13].clut;
        pairs[3].image = sources[14].image;
        pairs[3].clut = sources[14].clut;
        pairs[4].image = sources[15].image;
        pairs[4].clut = sources[15].clut;
        return x2_sefCreateResourceSlot(effectId, pairs, kind, position, rotation, scale, 5, slotIndex, 0.0f);
    } else if (kind == 20) {
        pairs[0].image = sources[18].image;
        pairs[0].clut = sources[18].clut;
        pairs[1].image = sources[17].image;
        pairs[1].clut = sources[17].clut;
        pairs[2].image = sources[19].image;
        pairs[2].clut = sources[19].clut;
        return x2_sefCreateResourceSlot(effectId, pairs, 20, position, rotation, scale, 3, slotIndex, 0.0f);
    } else if (kind == 21) {
        pairs[0].image = sources[20].image;
        pairs[0].clut = sources[20].clut;
        pairs[1].image = sources[21].image;
        pairs[1].clut = sources[21].clut;
        return x2_sefCreateResourceSlot(effectId, pairs, 21, position, rotation, scale, 2, slotIndex, 0.0f);
    } else {
        return 0;
    }
}

void x2_sefGetCylinderPos(Vector4 *vector, f32 scale, f32 yScale) {
    x2_sefGetCirclePos(vector, x2_sefRandf() * scale);
    vector->y = x2_sefRandf() * yScale;
}

/* sef.h does not declare it: the definition takes a DoublewordVector4 (a codegen lever of its stores: with an
 * AlignedVector4 parameter sef.c's .text differs, checked 2026-11-20) and these callers hold AlignedVector4 vectors. */
void x2_sefGetUnitDirection(AlignedVector4 *vector);

/* Writes a random unit direction (sefGetUnitDirection) into vector and scales it: by -scale when scale is negative,
 * else by scale times sefRandf(). */
void x2_sefGetRandomScaledDirection(AlignedVector4 *vector, f32 scale) {
    f32 factor;

    x2_sefGetUnitDirection(vector);
    if (scale < 0.0f) {
        factor = -scale;
    } else {
        factor = x2_sefRandf() * scale;
    }
    Vu0SefScaleVectorXYZNI(vector, vector, factor);
}

/* Writes a rotation about Z by angle into the first three rows of rows: (c, s, 0, 0), (-s, c, 0, 0), (0, 0, 1, 0).
 * The cosine and sine are those of the vector unit's micro subroutines (zgs_vec_cos, zgs_vec_sin). */
static inline void sefWriteRotationZ(SefRotationRow *rows, f32 angle) {
    Vector4 cosine;
    Vector4 sine;

    cosine.x = zgs_vec_cos(angle);
    sine.x = zgs_vec_sin(angle);
    rows[0].element[0] = cosine.x;
    rows[0].element[1] = sine.x;
    rows[0].halves[1] = 0;
    rows[1].element[0] = -sine.x;
    rows[1].element[1] = cosine.x;
    rows[1].halves[1] = 0;
    rows[2].quad = 0;
    rows[2].element[2] = 1.0f;
}

/* The out-of-line copy of sefWriteRotationZ (0x26CEA8). */
void x2_sefRotationZRows(SefRotationRow *rows, f32 angle) {
    sefWriteRotationZ(rows, angle);
}

/* Writes a random rotation into the first three rows of rows: angle x 0, y and z random, composed by
 * MMathRotateMatrixYXZ. */
void x2_sefRandomRotateMatrix(SefRotationRow *rows) {
    Vector4 angles;
    /* The original copies the three rows out as six doublewords (ld/sd), so the matrix is also seen as u64 words:
     * the plain copy rows[row].element[column] = matrix[row][column] compiles to a lwc1/swc1 loop (39 insns for 29). */
    union {
        Matrix4 rows;
        u64 words[8];
    } matrix;

    angles.x = 0.0f;
    angles.y = x2_sefRandAngle();
    angles.z = x2_sefRandAngle();
    x2_MMathRotateMatrixYXZ(&matrix.rows, 0, &angles);
    rows[0].halves[0] = matrix.words[0];
    rows[0].halves[1] = matrix.words[1];
    rows[1].halves[0] = matrix.words[2];
    rows[1].halves[1] = matrix.words[3];
    rows[2].halves[0] = matrix.words[4];
    rows[2].halves[1] = matrix.words[5];
}

/*
 * The vector operations of the particle spawners and updates of effect kinds 0 to 19 and of sefSetSlotTransform and
 * sefCullResourceSlots: a copy, the origin, a scale of x, y and z, and a difference and sum of x, y and z (w keeps the
 * first operand's).
 */
static inline void sefCopyVector(AlignedVector4 *destination, AlignedVector4 *source) {
    memcpy(destination, source, sizeof(*destination));
}

static inline void sefSetOrigin(AlignedVector4 *vector) {
    Vu0SetOrigin(vector);
}

static inline void sefScaleVector(AlignedVector4 *destination, AlignedVector4 *vector, f32 scale) {
    AlignedVector4 result = *vector;

    result.x = vector->x * scale;
    result.y = vector->y * scale;
    result.z = vector->z * scale;
    *destination = result;
}

static inline void sefSubVector(AlignedVector4 *destination, AlignedVector4 *minuend, AlignedVector4 *subtrahend) {
    AlignedVector4 result = *minuend;

    result.x = minuend->x - subtrahend->x;
    result.y = minuend->y - subtrahend->y;
    result.z = minuend->z - subtrahend->z;
    *destination = result;
}

static inline void sefAddVector(AlignedVector4 *destination, AlignedVector4 *first, AlignedVector4 *second) {
    AlignedVector4 result = *first;

    result.x = first->x + second->x;
    result.y = first->y + second->y;
    result.z = first->z + second->z;
    *destination = result;
}

/* The burst emitter parameters of effect kinds 0 to 2 (12 bytes, sefKinds0To2Params indexed by kind). */
typedef struct SefBurstParams {
    int interval; /* +0x00: frames between spawns; 0 spawns every frame */
    int count;    /* +0x04: particles per spawn */
    int endFrame; /* +0x08: the first frame without spawning; 0 never stops */
} SefBurstParams;

extern SefBurstParams x2_sefKinds0To2Params[];
extern AlignedVector4 x2_sefKinds0To2Origin;
extern AlignedVector4 x2_sefKinds0To2AimCenter;
extern Matrix4 x2_sefKinds0To2AimMatrix;
extern int x2_sefKinds0To2Shades[];

/* Emitters of effect kinds 0 to 2: fires once per frame until params->endFrame, on the frames params->interval
 * divides: spawns up to count particles that start at sefKinds0To2Origin and fly towards a random point 3.0 around
 * sefKinds0To2AimCenter; target is that direction turned by sefKinds0To2AimMatrix; sefKinds0To2Shades holds the
 * shade per kind. */
void x2_sefSpawnKinds0To2(ResourceSlot *slot, int index) {
    SefEmitter *emitter = &slot->body.emitters[index];
    SefBurstParams *params;
    SefFadeParticle *particle;
    AlignedVector4 aim;
    int frame;
    int due;
    int mask;
    int cursor;
    int last;
    int id;
    int shade;
    int spawned;

    params = &x2_sefKinds0To2Params[slot->body.kind];
    frame = emitter->elapsed;
    due = 0;
    if (params->interval == 0 || frame % params->interval == 0) {
        due = 1;
    }
    if (emitter->frame == frame) {
        return;
    }
    if (params->endFrame != 0 && frame >= params->endFrame) {
        return;
    }
    emitter->frame = frame;
    if (!due) {
        return;
    }
    mask = slot->body.particleCount - 1;
    last = (emitter->cursor - 1) & mask;
    shade = x2_sefKinds0To2Shades[slot->body.kind];
    spawned = 0;
    for (cursor = emitter->cursor; cursor != last; cursor++) {
        cursor &= mask;
        if (emitter->particles[cursor] != 0) {
            continue;
        }
        id = x2_sefPoolAlloc();
        if (id == 0) {
            break;
        }
        particle = &sefEntryPool.entries[id].fade;
        emitter->particles[cursor] = id;
        sefCopyVector(&particle->position, &x2_sefKinds0To2Origin);
        sefSetOnes(&particle->growth);
        particle->position.w = 1.0f;
        x2_sefGetUnitDirection(&aim);
        sefScaleVector(&aim, &aim, 3.0f);
        sefAddVector(&aim, &aim, &x2_sefKinds0To2AimCenter);
        sefSubVector(&particle->velocity, &aim, &particle->position);
        x2_MMathNormalizeVector2(&particle->velocity, &particle->velocity);
        x2_MMathApplyMatrix(&particle->target, &x2_sefKinds0To2AimMatrix, &particle->velocity);
        sefWriteRotationZ(particle->rotation, x2_sefRandAngle());
        spawned++;
        particle->scale.x = particle->scale.y = particle->scale.z = 1.0f;
        particle->scale.w = (x2_sefNoiseNext() * 0.5f + 1.0f) * 0.5f * 0.64f;
        particle->life = 120.0f;
        particle->red = shade;
        particle->green = shade;
        particle->blue = shade;
        particle->alpha = 0;
        particle->age = 0;
        particle->verticalSpeed = 0;
        particle->axisOffset = 0;
        if (spawned >= params->count) {
            break;
        }
    }
}

extern AlignedVector4 x2_sefKinds3To4GrowthOffset;
extern f32 x2_sefKinds3To4Speeds[];
extern f32 x2_sefKinds3To4Counts[];

/* Emitters of effect kinds 3 and 4 (sefKinds3To4Speeds and sefKinds3To4Counts hold a speed and a count per kind
 * and emitter): on the frames that are a multiple of emitter->spawned + 1 (redrawn from 0 to 3 at each spawn),
 * spawns up to count particles that fly from a random start point towards a random target; emitter 1's are
 * smaller and offset along their first axis. */
void x2_sefSpawnKinds3To4(ResourceSlot *slot, int index) {
    SefEmitter *emitter = &slot->body.emitters[index];
    SefFadeParticle *particle;
    AlignedVector4 aim;
    int frame;
    int row;
    int mask;
    int cursor;
    int last;
    int id;
    int spawned;
    int count;
    short phase;
    f32 speed;

    frame = emitter->elapsed;
    if (emitter->frame == frame) {
        return;
    }
    phase = frame % (emitter->spawned + 1);
    emitter->frame = frame;
    if (phase != 0) {
        return;
    }
    row = index;
    if (slot->body.kind != 3) {
        row = index + 2;
    }
    mask = slot->body.particleCount - 1;
    last = (emitter->cursor - 1) & mask;
    count = x2_sefKinds3To4Counts[row];
    speed = x2_sefKinds3To4Speeds[row];
    spawned = 0;
    emitter->spawned = x2_xglSRand() & 3;
    for (cursor = emitter->cursor; cursor != last; cursor++) {
        cursor &= mask;
        if (emitter->particles[cursor] != 0) {
            continue;
        }
        id = x2_sefPoolAlloc();
        if (id == 0) {
            break;
        }
        emitter->particles[cursor] = id;
        particle = &sefEntryPool.entries[id].fade;
        if (slot->body.kind == 3) {
            x2_sefGetUnitDirection(&aim);
            sefScaleVector(&particle->position, &aim, x2_sefKind3StartRadii[index]);
            if (index != 0) {
                x2_sefGetRandomScaledDirection(&aim, 0.2f);
            } else {
                sefSetOrigin(&aim);
            }
        } else if (index != 0) {
            x2_sefGetCylinderPos(&particle->position, 0.3f, 0.1f);
            x2_sefGetCylinderPos(&aim, 0.2f, 0.0f);
            aim.y += 0.4f;
            speed = (x2_sefRandf() + 0.25f) * 0.015f;
        } else {
            x2_sefGetCylinderPos(&particle->position, 0.4f, 0.0f);
            sefSetOrigin(&aim);
        }
        sefSubVector(&particle->velocity, &aim, &particle->position);
        x2_MMathNormalizeVector2(&particle->velocity, &particle->velocity);
        sefScaleVector(&particle->velocity, &particle->velocity, speed);
        particle->velocity.w = 1.0f;
        particle->position.w = 1.0f;
        sefWriteRotationZ(particle->rotation, x2_sefRandAngle());
        particle->growth.x = x2_sefNoiseNext();
        particle->growth.y = x2_sefNoiseNext();
        particle->growth.z = x2_sefNoiseNext();
        particle->growth.w = 1.0f;
        if (index != 0) {
            sefSetOnes(&particle->scale);
            particle->scale.w = 0.02f;
            particle->axisOffset = -4.0f;
            sefScaleVector(&particle->growth, &particle->growth, 0.5f);
        } else {
            particle->scale.x = particle->scale.y = particle->scale.z = 0.2f;
            particle->scale.w = 0.2048f;
            particle->axisOffset = 0;
        }
        sefAddVector(&particle->growth, &particle->growth, &x2_sefKinds3To4GrowthOffset);
        spawned++;
        particle->life = 20.0f;
        particle->red = 0x80;
        particle->green = 0x80;
        particle->blue = 0x80;
        particle->alpha = 0;
        particle->age = 0;
        particle->verticalSpeed = 0;
        if (spawned >= count) {
            break;
        }
    }
}

/* What one emitter of an effect kind spawns (0x20 bytes). */
typedef struct SefEmitterParams {
    int interval;    /* +0x00: frames between spawns; 0 spawns every frame */
    int count;       /* +0x04: particles per spawn */
    f32 life;        /* +0x08 */
    f32 spread;      /* +0x0C: scale handed to sefGetRandomScaledDirection for the start position */
    f32 size;        /* +0x10 */
    f32 scaleW;      /* +0x14: stored in the particle's scale.w */
    short shade;     /* +0x18: red, green and blue */
    short alpha;     /* +0x1A */
    short lastFrame; /* +0x1C: no spawning after this frame */
    unsigned char unmodeled_1e[0x20 - 0x1E];
} SefEmitterParams;

/* The parameter rows of kinds 5 to 7, four per kind. The original indexed them from where the row of kind 0 would
 * lie. */
extern SefEmitterParams x2_sefEmitterParamsKinds5To7[12];

/* Emitters of effect kinds 0 to 7 (parameter rows of four per kind): once per frame, spawns up to count particles into
   free
 * entries of the ring. */
void x2_sefSpawnKinds5To7(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefEmitterParams *params;
    SefFadeParticle *particle;
    int frame;
    int fire;
    int mask;
    int cursor;
    int last;
    int spawned;
    int id;
    int lastFrame;
    f32 growth;

    emitter = &slot->body.emitters[index];
    fire = 0;
    frame = emitter->elapsed;
    params = &x2_sefEmitterParamsKinds5To7[(slot->body.kind - 5) * 4 + index];
    lastFrame = params->lastFrame;
    if (params->interval == 0 || frame % params->interval == 0) {
        fire = 1;
    }
    if (emitter->frame != frame && frame <= lastFrame) {
        emitter->frame = frame;
        if (fire) {
            mask = slot->body.particleCount - 1;
            last = (emitter->cursor - 1) & mask;
            cursor = emitter->cursor;
            spawned = 0;
            while (cursor != last) {
                cursor &= mask;
                if (emitter->particles[cursor] == 0) {
                    id = x2_sefPoolAlloc();
                    if (id == 0) {
                        break;
                    }
                    particle = &sefEntryPool.entries[id].fade;
                    emitter->particles[cursor] = id;
                    spawned++;
                    x2_sefGetRandomScaledDirection(&particle->position, params->spread);
                    x2_sefRotationZRows(particle->rotation, x2_sefRandAngle());
                    particle->scale.x = particle->scale.y = particle->scale.z = params->size;
                    particle->scale.w = params->scaleW;
                    growth = x2_sefNoiseNext() * 0.5f + 1.0f;
                    particle->growth.x = particle->growth.y = particle->growth.z = growth;
                    particle->growth.w = 1.0f;
                    particle->red = particle->green = particle->blue = params->shade;
                    particle->alpha = params->alpha;
                    particle->position.y += 0.25f;
                    particle->life = params->life;
                    particle->position.w = 1.0f;
                    particle->age = 0;
                    particle->verticalSpeed = 0;
                    particle->axisOffset = 0;
                    if (spawned >= params->count) {
                        break;
                    }
                }
                cursor++;
            }
        }
    }
}

/* velocity = target - position (xyz); velocity.w takes target's w. */
static inline void SefVelocityTowards(AlignedVector4 *velocity, const AlignedVector4 *target,
                                      const AlignedVector4 *position) {
    AlignedVector4 result = *target;

    result.x = target->x - position->x;
    result.y = target->y - position->y;
    result.z = target->z - position->z;
    *velocity = result;
}

extern SefEmitterParams x2_sefEmitterParamsKinds8To10[];

/* Emitters of effect kinds 8 to 10 (parameter rows of four per kind): 0 and 3 spin in place, 1 and 2 fly towards a
   random point
   above the origin; emitter 1 shrinks its particles after the ninth. */
void x2_sefSpawnKinds8To10(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefPoolEntry *entry;
    AlignedVector4 *position;
    SefEmitterParams *params;
    AlignedVector4 direction;
    int frame;
    int due;
    int mask;
    int cursor;
    int last;
    int id;
    int spawned;
    int row;
    int lastFrame;

    due = 0;
    emitter = &slot->body.emitters[index];
    frame = emitter->elapsed;
    row = slot->body.kind - 8;
    params = &x2_sefEmitterParamsKinds8To10[index + row * 4];
    lastFrame = params->lastFrame;
    if (params->interval == 0 || frame % params->interval == 0) {
        due = 1;
    }
    if (emitter->frame == frame || lastFrame < frame) {
        return;
    }
    emitter->frame = frame;
    if (!due) {
        return;
    }
    spawned = 0;
    mask = slot->body.particleCount - 1;
    last = (emitter->cursor - 1) & mask;
    for (cursor = emitter->cursor; cursor != last; cursor++) {
        cursor &= mask;
        if (emitter->particles[cursor] != 0) {
            continue;
        }
        id = x2_sefPoolAlloc();
        if (id == 0) {
            break;
        }
        entry = &sefEntryPool.entries[id];
        position = &entry->drift.position;
        emitter->particles[cursor] = id;
        x2_sefGetRandomScaledDirection(position, params->spread);
        entry->drift.scale.w = params->scaleW;
        entry->drift.growth.w = 1.0f;
        if (index == 0 || index == 3) {
            x2_sefRotationZRows(entry->drift.rotation, x2_sefRandAngle());
            entry->drift.scale.x = entry->drift.scale.y = entry->drift.scale.z = params->size;
            entry->drift.growth.x = entry->drift.growth.y = entry->drift.growth.z = x2_sefNoiseNext() * 0.5f + 1.0f;
        } else {
            x2_sefRandomRotateMatrix(entry->drift.rotation);
            if (index == 1 && spawned >= 9) {
                Vu0SetOrigin(&entry->drift.scale);
                entry->drift.scale.x = 1.0f;
                entry->drift.scale.y = 1.0f;
                entry->drift.scale.z = 1.0f;
                entry->drift.scale.w = 0.032f;
            } else {
                entry->drift.scale.x = 0.75f;
                entry->drift.scale.y = 3.0f;
                entry->drift.scale.z = 0.75f;
            }
            entry->drift.growth.x = x2_sefNoiseNext() * params->size + 1.0f;
            entry->drift.growth.y = x2_sefNoiseNext() * params->size + 1.0f;
            entry->drift.growth.z = x2_sefNoiseNext() * params->size + 1.0f;
            x2_sefGetRandomScaledDirection(&direction, -2.0f);
            direction.y += 1.5f;
            SefVelocityTowards(&entry->drift.velocity, &direction, position);
            x2_MMathNormalizeVector2(&entry->drift.velocity, &entry->drift.velocity);
            entry->drift.speed = x2_sefNoiseNext() * 0.025f + 0.15f;
            entry->drift.landed = 0;
        }
        entry->drift.position.y += 0.5f;
        entry->drift.position.w = 1.0f;
        entry->drift.red = entry->drift.green = entry->drift.blue = params->shade;
        entry->drift.alpha = params->alpha;
        entry->drift.life = params->life;
        entry->drift.age = 0;
        entry->drift.verticalSpeed = 0;
        entry->drift.axisOffset = 0;
        spawned++;
        if (spawned >= params->count) {
            break;
        }
    }
}

extern SefEmitterParams x2_sefEmitterParamsKinds11To13[];

/* Emitters of effect kinds 11 to 13 (parameter rows of five per kind; sefCreateKindResourceSlot creates three
   emitters):
 * each spawn emits up to count particles while free entries last, until lastFrame. */
void x2_sefSpawnKinds11To13(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefPoolEntry *entry;
    SefEmitterParams *params;
    AlignedVector4 direction;
    int frame;
    int due;
    int mask;
    int cursor;
    int last;
    int id;
    int spawned;
    int row;
    int lastFrame;

    due = 0;
    emitter = &slot->body.emitters[index];
    row = slot->body.kind - 11;
    params = &x2_sefEmitterParamsKinds11To13[index + row * 5];
    frame = emitter->elapsed;
    lastFrame = params->lastFrame;
    if (params->interval == 0 || frame % params->interval == 0) {
        due = 1;
    }
    if (emitter->frame == frame || lastFrame < frame) {
        return;
    }
    emitter->frame = frame;
    if (!due) {
        return;
    }
    spawned = 0;
    mask = slot->body.particleCount - 1;
    last = (emitter->cursor - 1) & mask;
    for (cursor = emitter->cursor; cursor != last; cursor++) {
        cursor &= mask;
        if (emitter->particles[cursor] != 0) {
            continue;
        }
        id = x2_sefPoolAlloc();
        if (id == 0) {
            break;
        }
        entry = &sefEntryPool.entries[id];
        emitter->particles[cursor] = id;
        x2_sefGetRandomScaledDirection(&entry->drift.position, params->spread);
        entry->drift.growth.w = 1.0f;
        entry->drift.scale.w = params->scaleW;
        if (index != 2) {
            x2_sefRotationZRows(entry->drift.rotation, x2_sefRandAngle());
            entry->drift.scale.x = entry->drift.scale.y = entry->drift.scale.z = params->size;
            entry->drift.growth.x = entry->drift.growth.y = entry->drift.growth.z = x2_sefNoiseNext() * 0.5f + 1.0f;
        } else {
            x2_sefRandomRotateMatrix(entry->drift.rotation);
            entry->drift.scale.x = 2.0f;
            entry->drift.scale.y = 5.0f;
            entry->drift.scale.z = 2.0f;
            entry->drift.growth.x = x2_sefNoiseNext() * 1.5f + 1.0f;
            entry->drift.growth.y = x2_sefNoiseNext() * 1.5f + 1.0f;
            entry->drift.growth.z = x2_sefNoiseNext() * 1.5f + 1.0f;
            x2_sefGetRandomScaledDirection(&direction, -2.0f);
            direction.y += 1.5f;
            Vu0SefSubVectorXYZ(&entry->drift.velocity, &direction, &entry->drift.position);
            x2_MMathNormalizeVector2(&entry->drift.velocity, &entry->drift.velocity);
            entry->drift.speed = x2_sefNoiseNext() * 0.05f + 0.2f;
            entry->drift.landed = 0;
        }
        entry->drift.position.y += 0.25f;
        entry->drift.position.w = 1.0f;
        entry->drift.red = entry->drift.green = entry->drift.blue = params->shade;
        entry->drift.alpha = params->alpha;
        entry->drift.life = params->life;
        entry->drift.age = 0;
        entry->drift.verticalSpeed = 0;
        entry->drift.axisOffset = 0;
        spawned++;
        if (spawned >= params->count) {
            break;
        }
    }
}

extern SefEmitterParams x2_sefEmitterParamsKinds22Up[];

/* Emitters 1 and 2 of these kinds add xglSRand() & SEF_SHADE_TINT_MASK, 0 to 31, to the shade. */
#define SEF_SHADE_TINT_MASK 0x1F

/* Emitters of effect kinds 22 and up (parameter rows of four per kind): like sefSpawnKinds8To10 with its emitters 1
   and 2 facing a random
   angle, adding a random tint to the shade and emitter 2 shrinking its particles. */
void x2_sefSpawnKinds22Up(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefPoolEntry *entry;
    AlignedVector4 *position;
    SefEmitterParams *params;
    AlignedVector4 direction;
    int frame;
    int due;
    int mask;
    int cursor;
    int last;
    int id;
    int spawned;
    int row;
    int lastFrame;
    int tint;

    due = 0;
    emitter = &slot->body.emitters[index];
    row = slot->body.kind - 22;
    params = &x2_sefEmitterParamsKinds22Up[index + row * 4];
    frame = emitter->elapsed;
    lastFrame = params->lastFrame;
    if (params->interval == 0 || frame % params->interval == 0) {
        due = 1;
    }
    if (emitter->frame == frame || lastFrame < frame) {
        return;
    }
    emitter->frame = frame;
    if (!due) {
        return;
    }
    spawned = 0;
    tint = 0;
    mask = slot->body.particleCount - 1;
    last = (emitter->cursor - 1) & mask;
    for (cursor = emitter->cursor; cursor != last; cursor++) {
        cursor &= mask;
        if (emitter->particles[cursor] != 0) {
            continue;
        }
        id = x2_sefPoolAlloc();
        if (id == 0) {
            break;
        }
        entry = &sefEntryPool.entries[id];
        position = &entry->drift.position;
        emitter->particles[cursor] = id;
        x2_sefGetRandomScaledDirection(position, params->spread);
        entry->drift.scale.w = params->scaleW;
        entry->drift.growth.w = 1.0f;
        if (index == 0 || index == 3) {
            x2_sefRotationZRows(entry->drift.rotation, x2_sefRandAngle());
            entry->drift.scale.x = entry->drift.scale.y = entry->drift.scale.z = params->size;
            entry->drift.growth.x = entry->drift.growth.y = entry->drift.growth.z = x2_sefNoiseNext() * 0.5f + 1.0f;
        } else {
            x2_sefRotationZRows(entry->drift.rotation, x2_sefRandAngle());
            tint = x2_xglSRand() & SEF_SHADE_TINT_MASK;
            if (index == 2) {
                Vu0SetOrigin(&entry->drift.scale);
                entry->drift.scale.x = 1.0f;
                entry->drift.scale.y = 1.0f;
                entry->drift.scale.z = 1.0f;
                entry->drift.scale.w = 0.025f;
            } else {
                entry->drift.scale.x = 1.5f;
                entry->drift.scale.y = 1.5f;
                entry->drift.scale.z = 1.5f;
            }
            entry->drift.growth.x = x2_sefNoiseNext() * params->size + 1.0f;
            entry->drift.growth.y = x2_sefNoiseNext() * params->size + 1.0f;
            entry->drift.growth.z = x2_sefNoiseNext() * params->size + 1.0f;
            x2_sefGetRandomScaledDirection(&direction, -2.0f);
            direction.y += 1.5f;
            SefVelocityTowards(&entry->drift.velocity, &direction, position);
            x2_MMathNormalizeVector2(&entry->drift.velocity, &entry->drift.velocity);
            entry->drift.speed = x2_sefNoiseNext() * 0.05f + 0.21f;
            entry->drift.landed = 0;
        }
        entry->drift.position.y += 0.5f;
        entry->drift.position.w = 1.0f;
        entry->drift.red = entry->drift.green = entry->drift.blue = params->shade + tint;
        entry->drift.alpha = params->alpha;
        entry->drift.life = params->life;
        entry->drift.age = 0;
        entry->drift.verticalSpeed = 0;
        entry->drift.axisOffset = 0;
        spawned++;
        if (spawned >= params->count) {
            break;
        }
    }
}

extern SefEmitterParams x2_sefEmitterParamsKinds14To16[];

/* Emitters of effect kinds 14 to 16 (parameter rows of five per kind): 0 to 2 fly outwards along their start position,
   3 and 4 fly
   towards a random point. */
void x2_sefSpawnKinds14To16(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefPoolEntry *entry;
    AlignedVector4 *position;
    SefEmitterParams *params;
    AlignedVector4 direction;
    float spread;
    int frame;
    int due;
    int mask;
    int cursor;
    int last;
    int id;
    int spawned;
    int row;
    int lastFrame;

    due = 0;
    emitter = &slot->body.emitters[index];
    row = slot->body.kind - 14;
    params = &x2_sefEmitterParamsKinds14To16[index + row * 5];
    frame = emitter->elapsed;
    lastFrame = params->lastFrame;
    if (params->interval == 0 || frame % params->interval == 0) {
        due = 1;
    }
    if (emitter->frame == frame || lastFrame < frame) {
        return;
    }
    emitter->frame = frame;
    if (!due) {
        return;
    }
    spawned = 0;
    mask = slot->body.particleCount - 1;
    last = (emitter->cursor - 1) & mask;
    for (cursor = emitter->cursor; cursor != last; cursor++) {
        cursor &= mask;
        if (emitter->particles[cursor] != 0) {
            continue;
        }
        id = x2_sefPoolAlloc();
        if (id == 0) {
            break;
        }
        entry = &sefEntryPool.entries[id];
        position = &entry->drift.position;
        emitter->particles[cursor] = id;
        x2_sefGetRandomScaledDirection(position, params->spread);
        entry->drift.scale.w = params->scaleW;
        entry->drift.growth.w = 1.0f;
        entry->drift.scale.x = entry->drift.scale.y = entry->drift.scale.z = params->size;
        if (index < 3) {
            x2_sefRotationZRows(entry->drift.rotation, x2_sefRandAngle());
            entry->drift.growth.x = entry->drift.growth.y = entry->drift.growth.z = x2_sefNoiseNext() * 0.5f + 1.0f;
            entry->drift.red = 0x50;
            entry->drift.green = 0x50;
            entry->drift.blue = 0x5A;
            if (index != 0) {
                entry->drift.speed = x2_sefNoiseNext() * 0.005f + 0.005f;
            } else {
                entry->drift.speed = 0.001f;
            }
            x2_MMathNormalizeVector2(&entry->drift.velocity, position);
            Vu0SefScaleVectorXYZNI(&entry->drift.velocity, &entry->drift.velocity, entry->drift.speed);
        } else {
            if (index == 3) {
                spread = 1.5f;
            } else {
                spread = 1.0f;
            }
            x2_sefRandomRotateMatrix(entry->drift.rotation);
            entry->drift.growth.x = x2_sefNoiseNext() * spread + 1.0f;
            entry->drift.growth.y = x2_sefNoiseNext() * spread + 1.0f;
            entry->drift.growth.z = x2_sefNoiseNext() * spread + 1.0f;
            entry->drift.red = entry->drift.green = entry->drift.blue = params->shade;
            entry->drift.landed = 0;
            entry->drift.speed = x2_sefNoiseNext() * 0.01f + 0.01f;
            x2_sefGetRandomScaledDirection(&direction, -2.0f);
            SefVelocityTowards(&entry->drift.velocity, &direction, position);
            x2_MMathNormalizeVector2(&entry->drift.velocity, &entry->drift.velocity);
        }
        entry->drift.position.y += 0.25f;
        entry->drift.alpha = params->alpha;
        entry->drift.axisOffset = 0;
        entry->drift.position.w = 1.0f;
        entry->drift.age = 0;
        entry->drift.verticalSpeed = 0;
        entry->drift.life = params->life;
        spawned++;
        if (spawned >= params->count) {
            break;
        }
    }
}

extern SefEmitterParams x2_sefEmitterParamsKinds17To19[];

/* Emitters of effect kinds 17 to 19 (parameter rows of five per kind, sefEmitterParamsKinds17To19 indexed from kind
   0): 0 and 1 start on a cylinder,
   2 at a random offset, 3 and 4 on a cylinder and fly towards a random point. */
void x2_sefSpawnKinds17To19(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefPoolEntry *entry;
    SefEmitterParams *params;
    AlignedVector4 direction;
    int frame;
    int due;
    int mask;
    int cursor;
    int last;
    int id;
    int spawned;
    int lastFrame;

    due = 0;
    emitter = &slot->body.emitters[index];
    params = &x2_sefEmitterParamsKinds17To19[index + (slot->body.kind - 17) * 5];
    frame = emitter->elapsed;
    lastFrame = params->lastFrame;
    if (params->interval == 0 || frame % params->interval == 0) {
        due = 1;
    }
    if (emitter->frame == frame || lastFrame < frame) {
        return;
    }
    emitter->frame = frame;
    if (!due) {
        return;
    }
    spawned = 0;
    mask = slot->body.particleCount - 1;
    last = (emitter->cursor - 1) & mask;
    for (cursor = emitter->cursor; cursor != last; cursor++) {
        cursor &= mask;
        if (emitter->particles[cursor] != 0) {
            continue;
        }
        id = x2_sefPoolAlloc();
        if (id == 0) {
            break;
        }
        entry = &sefEntryPool.entries[id];
        emitter->particles[cursor] = id;
        entry->drift.scale.w = params->scaleW;
        entry->drift.growth.w = 1.0f;
        if (index == 2) {
            x2_sefGetRandomScaledDirection(&entry->drift.position, params->spread);
            x2_sefRotationZRows(entry->drift.rotation, x2_sefRandAngle());
            entry->drift.scale.x = entry->drift.scale.y = entry->drift.scale.z = params->size;
            entry->drift.growth.x = entry->drift.growth.y = entry->drift.growth.z = x2_sefNoiseNext() + 1.0f;
            entry->drift.position.y = 0.2f;
        } else if (index == 1) {
            x2_sefRotationZRows(entry->drift.rotation, x2_sefRandAngle());
            x2_sefGetCylinderPos(&entry->drift.position, 0.2f, 0.0f);
            entry->drift.position.y += 0.5f;
            entry->drift.scale.x = entry->drift.scale.y = entry->drift.scale.z = params->size;
            entry->drift.growth.x = entry->drift.growth.y = entry->drift.growth.z = x2_sefNoiseNext() + 1.0f;
            entry->drift.velocity.x = x2_sefNoiseNext() * 4.0f;
            entry->drift.velocity.y = x2_sefRandf() * 2.0f;
            entry->drift.velocity.z = x2_sefRandf() * 4.0f;
            x2_MMathNormalizeVector2(&entry->drift.velocity, &entry->drift.velocity);
            entry->drift.speed = 0.06f;
        } else if (index == 0) {
            x2_sefRotationZRows(entry->drift.rotation, x2_sefRandAngle());
            x2_sefGetCylinderPos(&entry->drift.position, 0.2f, 0.0f);
            entry->drift.position.y += 0.5f;
            entry->drift.scale.x = entry->drift.scale.y = entry->drift.scale.z = params->size;
            entry->drift.growth.x = entry->drift.growth.y = entry->drift.growth.z = x2_sefNoiseNext() + 1.0f;
        } else {
            x2_sefRotationZRows(entry->drift.rotation, x2_sefRandAngle());
            entry->drift.scale.x = entry->drift.scale.y = entry->drift.scale.z = params->size;
            if (index == 3) {
                entry->drift.growth.x = x2_sefNoiseNext() + 1.0f;
                entry->drift.growth.y = x2_sefNoiseNext() + 1.0f;
                entry->drift.growth.z = x2_sefNoiseNext() + 1.0f;
                entry->drift.red = entry->drift.green = entry->drift.blue = 0x80;
            } else {
                entry->drift.growth.y = entry->drift.growth.z = entry->drift.growth.x = x2_sefNoiseNext() + 1.0f;
                entry->drift.red = entry->drift.green = entry->drift.blue = 0x28;
            }
            x2_sefGetCylinderPos(&entry->drift.position, 0.2f, 0.0f);
            entry->drift.position.y = 0.1f;
            x2_sefGetRandomScaledDirection(&direction, -2.0f);
            direction.y += 1.0f;
            direction.z += 2.0f;
            Vu0SefSubVectorXYZ(&entry->drift.velocity, &direction, &entry->drift.position);
            x2_MMathNormalizeVector2(&entry->drift.velocity, &entry->drift.velocity);
            entry->drift.speed = x2_sefRandf() * 0.05f + 0.2f;
            entry->drift.landed = 0;
        }
        entry->drift.position.w = 1.0f;
        if (index < 3) {
            entry->drift.red = entry->drift.green = entry->drift.blue = params->shade;
        }
        entry->drift.alpha = params->alpha;
        if (slot->body.kind == 19) {
            entry->drift.position.z += emitter->elapsed * 0.2f;
        }
        spawned++;
        entry->drift.life = params->life;
        entry->drift.age = 0;
        entry->drift.verticalSpeed = 0;
        entry->drift.axisOffset = 0;
        if (spawned >= params->count) {
            break;
        }
    }
}

/* Per emitter of effect kind 20: the spawn interval in frames (also the particle life) and the particle size. */
extern short x2_sefKind20Intervals[];
extern float x2_sefKind20Sizes[];

/* Emitters of effect kind 20: one particle every interval frames; emitter 1 starts it orange-red and transparent. */
void x2_sefSpawnKind20(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefPoolEntry *entry;
    int frame;
    int mask;
    int cursor;
    int last;
    int id;
    int due;

    emitter = &slot->body.emitters[index];
    frame = emitter->elapsed;
    due = frame % x2_sefKind20Intervals[index] == 0;
    if (emitter->frame != frame) {
        emitter->frame = frame;
        if (!due) {
            return;
        }
        mask = slot->body.particleCount - 1;
        last = (emitter->cursor - 1) & mask;
        for (cursor = emitter->cursor; cursor != last; cursor++) {
            cursor &= mask;
            if (emitter->particles[cursor] == 0) {
                id = x2_sefPoolAlloc();
                if (id == 0) {
                    break;
                }
                entry = &sefEntryPool.entries[id];
                emitter->particles[cursor] = id;
                sefSetOnes(&entry->spin.scale);
                sefSetOnes(&entry->spin.growth);
                entry->spin.scale.w = x2_sefKind20Sizes[index];
                Vu0SetOrigin(&entry->spin.position);
                x2_sefRotationZRows(entry->spin.rotation, 0.0f);
                if (index == 1) {
                    entry->spin.red = 200;
                    entry->spin.green = 60;
                    entry->spin.blue = 40;
                    entry->spin.alpha = 0;
                } else {
                    entry->spin.alpha = entry->spin.red = entry->spin.green = entry->spin.blue = 0x80;
                }
                entry->spin.life = x2_sefKind20Intervals[index];
                entry->spin.angle = 0.0f;
                entry->spin.age = 0.0f;
                entry->spin.verticalSpeed = 0.0f;
                entry->spin.axisOffset = 0;
                break;
            }
        }
    }
}

/* Emitters of effect kind 21: tries to spawn one particle on the first whole frame handled. The one-shot latch is set
 * before the search, so a failed search or allocation is not retried. */
void x2_sefSpawnKind21(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefPoolEntry *entry;
    int frame;
    int mask;
    int cursor;
    int last;
    int id;

    emitter = &slot->body.emitters[index];
    frame = emitter->elapsed;
    if (emitter->frame == frame) {
        return;
    }
    emitter->frame = frame;
    if (emitter->spawned != 0) {
        return;
    }
    emitter->spawned = 1;
    mask = slot->body.particleCount - 1;
    last = (emitter->cursor - 1) & mask;
    for (cursor = emitter->cursor; cursor != last; cursor++) {
        cursor &= mask;
        if (emitter->particles[cursor] == 0) {
            id = x2_sefPoolAlloc();
            if (id == 0) {
                break;
            }
            entry = &sefEntryPool.entries[id];
            emitter->particles[cursor] = id;
            sefSetOnes(&entry->spin.scale);
            sefSetOnes(&entry->spin.growth);
            if (index != 0) {
                entry->spin.scale.w = 0.32f;
            } else {
                entry->spin.scale.w = 0.64f;
            }
            Vu0SetOrigin(&entry->spin.position);
            x2_sefRotationZRows(entry->spin.rotation, 0.0f);
            entry->spin.red = 200;
            entry->spin.life = 10.0f;
            entry->spin.axisOffset = 0;
            entry->spin.blue = 0x80;
            entry->spin.green = 0x80;
            entry->spin.angle = 0.0f;
            entry->spin.age = 0.0f;
            entry->spin.verticalSpeed = 0.0f;
            entry->spin.alpha = 0x80;
            break;
        }
    }
}

/* destination.xyz = (to - from) * t + from, destination.w = 1. */
static inline void SefLerpVectorXYZ(AlignedVector4 *destination, const AlignedVector4 *from, const AlignedVector4 *to,
                                    float t) {
    AlignedVector4 result;

    result.x = (to->x - from->x) * t + from->x;
    result.y = (to->y - from->y) * t + from->y;
    result.z = (to->z - from->z) * t + from->z;
    result.w = 1.0f;
    *destination = result;
}

/* Group update of effect kinds 0 to 2 (sefUpdateHandlers): ages the live particles and moves each by a step that turns
 * from velocity towards target after frame 20 and lengthens with age; the particles grow (fastest up to frame 10),
 * fade in until frame 10 and out from frame 60. */
void x2_sefUpdateBurstParticles(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefPoolEntry *entry;
    AlignedVector4 step;
    unsigned short id;
    f32 age;
    int i;

    emitter = &slot->body.emitters[index];
    emitter->liveCount = 0;
    for (i = 0; i < slot->body.particleCount; i++) {
        id = emitter->particles[i];
        if (id != 0) {
            entry = &sefEntryPool.entries[id];
            if (entry->fade.age < entry->fade.life) {
                entry->fade.age = entry->fade.age + 1.0f;
                emitter->liveCount++;
                if (entry->fade.age > 20.0f) {
                    SefLerpVectorXYZ(&step, &entry->fade.velocity, &entry->fade.target,
                                     (entry->fade.age - 20.0f) * 0.01f);
                } else {
                    QuadwordCopyT0NoClobber(&step, &entry->fade.velocity);
                }
                Vu0SefScaleVectorXYZNI(&step, &step, entry->fade.age * 0.0008f + 0.025f);
                Vu0SefAddVectorXYZ(&entry->fade.position, &entry->fade.position, &step);
                age = entry->fade.age;
                if (age <= 10.0f) {
                    entry->fade.scale.x += 0.05f;
                } else if (age < 60.0f) {
                    entry->fade.scale.x += 0.03f;
                } else {
                    entry->fade.scale.x += 0.017f;
                }
                entry->fade.scale.z = entry->fade.scale.y = entry->fade.scale.x;
                if (age < 10.0f) {
                    entry->fade.alpha += 25;
                } else if (!(age < 60.0f)) {
                    entry->fade.alpha -= 4;
                    if (entry->fade.alpha < 0) {
                        entry->fade.alpha = 0;
                    }
                }
            } else {
                entry->fade.life = 0.0f;
                emitter->particles[i] = 0;
            }
        }
    }
    emitter->elapsed += 1.0f;
}

/* The lift of effect kinds 3 and 4 per frame, added to verticalSpeed: kind 3's two emitters, then kind 4's. */
extern f32 x2_sefKinds3To4Lift[];

/* Group update of effect kinds 3 and 4 (sefUpdateHandlers): ages the live particles, moves each along velocity and
 * up by its growing verticalSpeed; emitter 0's grow, the others slide out along their first axis; green and blue
 * drop (the particle reddens) while alpha fades in until frame 5 and out after it. The motion goes through the pool
 * entry's union; the look is changed through the kind's member (one more pointer copy inside the loop, which the
 * loop pass needs to leave the axis step's load behind the 15.0f one). */
void x2_sefUpdateKinds3To4Particles(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefPoolEntry *entry;
    SefFadeParticle *particle;
    unsigned short id;
    f32 gravity;
    int row;
    int i;

    emitter = &slot->body.emitters[index];
    row = index;
    if (slot->body.kind != 3) {
        row = index + 2;
    }
    gravity = x2_sefKinds3To4Lift[row];
    emitter->liveCount = 0;
    for (i = 0; i < slot->body.particleCount; i++) {
        id = emitter->particles[i];
        if (id != 0) {
            entry = &sefEntryPool.entries[id];
            if (entry->fade.age < entry->fade.life) {
                entry->fade.age = entry->fade.age + 1.0f;
                emitter->liveCount++;
                entry->fade.verticalSpeed += gravity;
                sefAddVector(&entry->fade.position, &entry->fade.position, &entry->fade.velocity);
                entry->fade.position.y += entry->fade.verticalSpeed;
                particle = &entry->fade;
                if (index == 0) {
                    particle->scale.x += 0.04f;
                    particle->scale.z = particle->scale.y = particle->scale.x;
                } else {
                    particle->axisOffset += 0.39999998f; /* 0x3ECCCCCC, one step under 0.4f */
                }
                if (index != 0) {
                    if (particle->age <= 10.0f) {
                        particle->green -= 3;
                        particle->blue -= 5;
                    } else {
                        particle->green -= 8;
                        particle->blue -= 4;
                    }
                } else if (particle->age < 15.0f) {
                    particle->green -= 2;
                    particle->blue -= 3;
                } else {
                    particle->green -= 12;
                    particle->blue -= 7;
                }
                if (particle->age <= 5.0f) {
                    particle->alpha += 26;
                } else if (particle->age <= 15.0f) {
                    particle->alpha -= 5;
                } else {
                    particle->alpha -= 16;
                    if (particle->alpha < 0) {
                        particle->alpha = 0;
                    }
                }
            } else {
                entry->fade.life = 0.0f;
                emitter->particles[i] = 0;
            }
        }
    }
    emitter->elapsed += 1.0f;
}

/* Group update of effect kinds 5-7 (sefUpdateHandlers): ages the live particles,
 * grows them and fades them out; odd emitters also brighten. */
void x2_sefUpdateFadeOutParticles(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefPoolEntry *entry;
    unsigned short id;
    int i;

    emitter = &slot->body.emitters[index];
    emitter->liveCount = 0;
    for (i = 0; i < slot->body.particleCount; i++) {
        id = emitter->particles[i];
        if (id != 0) {
            entry = &sefEntryPool.entries[id];
            if (entry->fade.age < entry->fade.life) {
                entry->fade.age = entry->fade.age + 1.0f;
                emitter->liveCount++;
                if (index & 1) {
                    if (slot->body.kind == 5) {
                        if (entry->fade.age <= 10.0f) {
                            entry->fade.scale.x += 0.025f;
                        } else {
                            entry->fade.scale.x += 0.02f;
                        }
                    } else if (slot->body.kind == 6) {
                        if (entry->fade.age <= 10.0f) {
                            entry->fade.scale.x += 0.03f;
                        } else {
                            entry->fade.scale.x += 0.02f;
                        }
                    } else if (entry->fade.age <= 10.0f) {
                        entry->fade.scale.x += 0.07f;
                    } else {
                        entry->fade.scale.x += 0.033f;
                    }
                    entry->fade.scale.z = entry->fade.scale.y = entry->fade.scale.x;
                    entry->fade.green = entry->fade.blue = entry->fade.red = entry->fade.red + 1;
                    if (entry->fade.age <= 10.0f) {
                        entry->fade.alpha += 25;
                    } else if (entry->fade.age > 20.0f) {
                        entry->fade.alpha -= 12;
                    }
                    if (entry->fade.alpha < 0) {
                        entry->fade.alpha = 0;
                    }
                } else {
                    if (entry->fade.age <= 5.0f) {
                        entry->fade.scale.x += 0.16f;
                    } else {
                        entry->fade.scale.x += 0.06f;
                    }
                    entry->fade.scale.z = entry->fade.scale.y = entry->fade.scale.x;
                    if (entry->fade.age >= 10.0f) {
                        entry->fade.green -= 2;
                        entry->fade.blue -= 4;
                        entry->fade.alpha -= 6;
                        if (entry->fade.alpha < 0) {
                            entry->fade.alpha = 0;
                        }
                    }
                }
            } else {
                entry->fade.life = 0.0f;
                emitter->particles[i] = 0;
            }
        }
    }
    emitter->elapsed += 1.0f;
}

/* Group update of effect kinds 8 to 10 and 22 to 24 (sefUpdateHandlers): ages the live particles. Emitters 0 and 3
 * grow, brighten on odd frames and fade from frame 15. The others fly along velocity at a falling speed and drop
 * under gravity (twice as strong for kinds 22 to 24) until they reach sefFloorHeight, where they keep half of
 * their step as velocity and bounce; they fade from frame 20. */
void x2_sefUpdateKinds8To10Particles(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefPoolEntry *entry;
    AlignedVector4 step;
    unsigned short id;
    f32 gravity;
    f32 floorY;
    int i;

    emitter = &slot->body.emitters[index];
    floorY = sefFloorHeight.height;
    emitter->liveCount = 0;
    gravity = (slot->body.kind >= 22 && slot->body.kind <= 24) ? 0.004f : 0.002f;
    for (i = 0; i < slot->body.particleCount; i++) {
        id = emitter->particles[i];
        if (id != 0) {
            entry = &sefEntryPool.entries[id];
            if (entry->drift.age < entry->drift.life) {
                entry->drift.age = entry->drift.age + 1.0f;
                emitter->liveCount++;
                if (index == 0 || index == 3) {
                    if (entry->drift.age <= 3.0f) {
                        entry->drift.scale.x += 0.125f;
                    } else {
                        entry->drift.scale.x += 0.037f;
                    }
                    entry->drift.scale.z = entry->drift.scale.y = entry->drift.scale.x;
                    if ((int)entry->drift.age & 1) {
                        entry->drift.green = entry->drift.blue = entry->drift.red = entry->drift.red + 1;
                    }
                    if (entry->drift.age > 15.0f) {
                        entry->drift.alpha -= 10;
                        if (entry->drift.alpha < 0) {
                            entry->drift.alpha = 0;
                        }
                    }
                } else {
                    if (entry->drift.landed != 0) {
                        entry->drift.velocity.y -= gravity;
                        sefAddVector(&entry->drift.position, &entry->drift.position, &entry->drift.velocity);
                    } else {
                        if (entry->drift.age < 10.0f) {
                            entry->drift.speed -= 0.012f;
                        } else {
                            entry->drift.speed -= 0.002f;
                        }
                        sefScaleVector(&step, &entry->drift.velocity, entry->drift.speed);
                        entry->drift.verticalSpeed -= gravity;
                        sefAddVector(&entry->drift.position, &entry->drift.position, &step);
                        entry->drift.position.y += entry->drift.verticalSpeed;
                    }
                    if (entry->drift.position.y <= floorY) {
                        if (entry->drift.landed == 0) {
                            sefCopyVector(&entry->drift.velocity, &step);
                            entry->drift.velocity.y += entry->drift.verticalSpeed;
                            sefScaleVector(&entry->drift.velocity, &entry->drift.velocity, 0.5f);
                        }
                        entry->drift.landed = 1;
                        if (entry->drift.velocity.y < 0.0f) {
                            entry->drift.velocity.y = -entry->drift.velocity.y;
                        }
                    }
                    if (entry->drift.age > 20.0f) {
                        entry->drift.alpha -= 13;
                        if (entry->drift.alpha < 0) {
                            entry->drift.alpha = 0;
                        }
                    }
                }
            } else {
                entry->drift.life = 0.0f;
                emitter->particles[i] = 0;
            }
        }
    }
    emitter->elapsed += 1.0f;
}

/* Group update of effect kinds 11 to 13 (sefUpdateHandlers): ages the live particles. Emitters 0 and 3 grow and
 * redden as they fade, emitters 1 and 4 grow, brighten and fade from frame 15. The others shrink while they fly
 * along velocity at a falling speed and drop under gravity until they reach sefFloorHeight, where they keep half
 * of their step as velocity and bounce; they fade from frame 20. */
void x2_sefUpdateKinds11To13Particles(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefPoolEntry *entry;
    AlignedVector4 step;
    unsigned short id;
    f32 floorY;
    f32 speed;
    int i;

    emitter = &slot->body.emitters[index];
    floorY = sefFloorHeight.height;
    emitter->liveCount = 0;
    for (i = 0; i < slot->body.particleCount; i++) {
        id = emitter->particles[i];
        if (id != 0) {
            entry = &sefEntryPool.entries[id];
            if (entry->drift.age < entry->drift.life) {
                entry->drift.age = entry->drift.age + 1.0f;
                emitter->liveCount++;
                if (index == 0 || index == 3) {
                    if (entry->drift.age <= 5.0f) {
                        entry->drift.scale.x += 0.32f;
                    } else {
                        entry->drift.scale.x += 0.1f;
                    }
                    entry->drift.scale.z = entry->drift.scale.y = entry->drift.scale.x;
                    if (entry->drift.age > 2.0f) {
                        entry->drift.green -= 6;
                        entry->drift.blue -= 11;
                    }
                    if (entry->drift.age < 2.0f) {
                        entry->drift.alpha -= 128;
                    } else {
                        entry->drift.alpha -= 12;
                        if (entry->drift.alpha < 0) {
                            entry->drift.alpha = 0;
                        }
                    }
                } else if (index == 1 || index == 4) {
                    if (entry->drift.age <= 3.0f) {
                        entry->drift.scale.x += 0.25f;
                    } else {
                        entry->drift.scale.x += 0.037f;
                    }
                    entry->drift.scale.z = entry->drift.scale.y = entry->drift.scale.x;
                    entry->drift.red++;
                    entry->drift.green++;
                    entry->drift.blue++;
                    if (entry->drift.age >= 15.0f) {
                        entry->drift.alpha -= 17;
                        if (entry->drift.alpha < 0) {
                            entry->drift.alpha = 0;
                        }
                    }
                } else {
                    if (entry->drift.age < 4.0f) {
                        entry->drift.scale.y -= 1.0f;
                    } else {
                        entry->drift.scale.z = entry->drift.scale.y = entry->drift.scale.x =
                            entry->drift.scale.x - 0.058f;
                    }
                    if (entry->drift.landed != 0) {
                        entry->drift.velocity.y -= 0.002f;
                        sefAddVector(&entry->drift.position, &entry->drift.position, &entry->drift.velocity);
                    } else {
                        speed = entry->drift.speed - 0.006f;
                        entry->drift.speed = speed;
                        sefScaleVector(&step, &entry->drift.velocity, speed);
                        entry->drift.verticalSpeed -= 0.002f;
                        sefAddVector(&entry->drift.position, &entry->drift.position, &step);
                        entry->drift.position.y += entry->drift.verticalSpeed;
                    }
                    if (entry->drift.position.y <= floorY) {
                        if (entry->drift.landed == 0) {
                            sefCopyVector(&entry->drift.velocity, &step);
                            entry->drift.velocity.y += entry->drift.verticalSpeed;
                            sefScaleVector(&entry->drift.velocity, &entry->drift.velocity, 0.5f);
                        }
                        entry->drift.landed = 1;
                        if (entry->drift.velocity.y < 0.0f) {
                            entry->drift.velocity.y = -entry->drift.velocity.y;
                        }
                    }
                    if (entry->drift.age > 20.0f) {
                        entry->drift.alpha -= 13;
                        if (entry->drift.alpha < 0) {
                            entry->drift.alpha = 0;
                        }
                    }
                }
            } else {
                entry->drift.life = 0.0f;
                emitter->particles[i] = 0;
            }
        }
    }
    emitter->elapsed += 1.0f;
}

/* Group update of effect kinds 14 to 16 (sefUpdateHandlers): ages the live particles. Emitters 0 and 1 drift along
 * velocity and sink while they brighten and fade (emitter 1 also pulses its x and y scales in a 10-frame cycle),
 * emitter 2 grows, brightens and fades in place. The others (emitter 4 shrinking) fly along velocity at a falling
 * speed and drop under gravity until they reach sefFloorHeight, where they keep a tenth of their step as velocity
 * and bounce; they fade from frame 20. */
void x2_sefUpdateKinds14To16Particles(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefPoolEntry *entry;
    AlignedVector4 step;
    unsigned short id;
    f32 floorY;
    int phase;
    int i;

    emitter = &slot->body.emitters[index];
    floorY = sefFloorHeight.height;
    emitter->liveCount = 0;
    for (i = 0; i < slot->body.particleCount; i++) {
        id = emitter->particles[i];
        if (id != 0) {
            entry = &sefEntryPool.entries[id];
            if (entry->drift.age < entry->drift.life) {
                entry->drift.age = entry->drift.age + 1.0f;
                emitter->liveCount++;
                if (index < 2) {
                    entry->drift.verticalSpeed -= 0.001f;
                    sefAddVector(&entry->drift.position, &entry->drift.position, &entry->drift.velocity);
                    entry->drift.position.y += entry->drift.verticalSpeed;
                    if (index != 0) {
                        phase = (int)entry->drift.age % 10;
                        if (phase < 2) {
                            entry->drift.scale.x -= 0.5f;
                        } else if (phase < 4) {
                            entry->drift.scale.x += 0.5f;
                            entry->drift.scale.y -= 0.5f;
                        } else if (phase < 6) {
                            entry->drift.scale.y += 0.5f;
                        } else if (phase < 8) {
                            entry->drift.scale.x -= 0.5f;
                        } else {
                            entry->drift.scale.x += 0.5f;
                        }
                        entry->drift.red = 100;
                        entry->drift.green = 100;
                        entry->drift.blue = 110;
                        entry->drift.alpha -= 7;
                    } else {
                        if (entry->drift.age <= 3.0f) {
                            entry->drift.scale.y = entry->drift.scale.z = entry->drift.scale.x =
                                entry->drift.scale.x + 0.125f;
                        } else {
                            entry->drift.scale.y = entry->drift.scale.z = entry->drift.scale.x =
                                entry->drift.scale.x + 0.055f;
                        }
                        entry->drift.alpha -= 4;
                    }
                    entry->drift.red++;
                    entry->drift.green++;
                    entry->drift.blue++;
                    if (entry->drift.alpha < 0) {
                        entry->drift.alpha = 0;
                    }
                } else if (index == 2) {
                    if (entry->drift.age <= 3.0f) {
                        entry->drift.scale.x += 0.125f;
                    } else {
                        entry->drift.scale.x += 0.037f;
                    }
                    entry->drift.scale.z = entry->drift.scale.y = entry->drift.scale.x;
                    entry->drift.red++;
                    entry->drift.green++;
                    entry->drift.blue++;
                    entry->drift.alpha -= 4;
                    if (entry->drift.alpha < 0) {
                        entry->drift.alpha = 0;
                    }
                } else {
                    if (index == 4) {
                        entry->drift.scale.z = entry->drift.scale.y = entry->drift.scale.x =
                            entry->drift.scale.x - 0.0033f;
                    }
                    if (entry->drift.landed != 0) {
                        entry->drift.velocity.y -= 0.002f;
                        sefAddVector(&entry->drift.position, &entry->drift.position, &entry->drift.velocity);
                    } else {
                        entry->drift.speed -= 0.00016f;
                        sefScaleVector(&step, &entry->drift.velocity, entry->drift.speed * 3.0f);
                        entry->drift.verticalSpeed -= 0.002f;
                        sefAddVector(&entry->drift.position, &entry->drift.position, &step);
                        entry->drift.position.y += entry->drift.verticalSpeed;
                    }
                    if (entry->drift.position.y <= floorY) {
                        if (entry->drift.landed == 0) {
                            sefCopyVector(&entry->drift.velocity, &step);
                            entry->drift.velocity.y += entry->drift.verticalSpeed;
                            sefScaleVector(&entry->drift.velocity, &entry->drift.velocity, 0.1f);
                        }
                        entry->drift.landed = 1;
                        if (entry->drift.velocity.y < 0.0f) {
                            entry->drift.velocity.y = -entry->drift.velocity.y;
                        }
                    }
                    if (entry->drift.age > 20.0f) {
                        entry->drift.alpha -= 13;
                        if (entry->drift.alpha < 0) {
                            entry->drift.alpha = 0;
                        }
                    }
                }
            } else {
                entry->drift.life = 0.0f;
                emitter->particles[i] = 0;
            }
        }
    }
    emitter->elapsed += 1.0f;
}

/* Group update of effect kinds 17 to 19 (sefUpdateHandlers): ages the live particles. Emitter 1's slow down along
 * velocity, grow, brighten and fade out after frame 15; emitter 0's brighten, fade in until frame 10 and out after
 * frame 20; emitter 2's stay as spawned. The other emitters' particles squash and stretch over the first 30 frames,
 * fall with a slowing step until they reach sefFloorHeight: the first landing halves their velocity, a later one only
 * reverses a downward y velocity; they fade out after frame 20. */
void x2_sefUpdateKinds17To19Particles(ResourceSlot *slot, int index) {
    AlignedVector4 move;
    AlignedVector4 step;
    SefEmitter *emitter;
    SefPoolEntry *entry;
    unsigned short id;
    f32 floorY;
    f32 speed;
    int phase;
    int i;

    emitter = &slot->body.emitters[index];
    floorY = sefFloorHeight.height;
    emitter->liveCount = 0;
    for (i = 0; i < slot->body.particleCount; i++) {
        id = emitter->particles[i];
        if (id != 0) {
            entry = &sefEntryPool.entries[id];
            if (entry->drift.age < entry->drift.life) {
                entry->drift.age = entry->drift.age + 1.0f;
                emitter->liveCount++;
                if (index != 2) {
                    if (index == 1) {
                        entry->drift.speed = ZGS_DOUBLE_TO_FLOAT(entry->drift.speed - 0.00125);
                        Vu0SefScaleVectorXYZNI(&move, &entry->drift.velocity, entry->drift.speed);
                        Vu0SefAddVectorXYZ(&entry->drift.position, &entry->drift.position, &move);
                        if (entry->drift.age <= 5.0f) {
                            entry->drift.scale.x += 0.1f;
                        } else {
                            entry->drift.scale.x += 0.0428f;
                        }
                        entry->drift.scale.z = entry->drift.scale.y = entry->drift.scale.x;
                        entry->drift.green = entry->drift.blue = entry->drift.red = entry->drift.red + 1;
                        if (entry->drift.age > 15.0f) {
                            entry->drift.alpha -= 10;
                            if (entry->drift.alpha < 0) {
                                entry->drift.alpha = 0;
                            }
                        }
                    } else if (index == 0) {
                        entry->drift.red++;
                        entry->drift.green++;
                        entry->drift.blue++;
                        if (entry->drift.age < 10.0f) {
                            entry->drift.alpha += 25;
                        } else if (entry->drift.age > 20.0f) {
                            entry->drift.alpha -= 25;
                            if (entry->drift.alpha < 0) {
                                entry->drift.alpha = 0;
                            }
                        }
                    } else {
                        phase = entry->drift.age;
                        if (phase < 10) {
                            entry->drift.scale.x -= 0.1f;
                        } else if (phase < 20) {
                            entry->drift.scale.x += 0.1f;
                            entry->drift.scale.y -= 0.1f;
                        } else if (phase < 30) {
                            entry->drift.scale.y += 0.1f;
                        }
                        if (entry->drift.landed != 0) {
                            entry->drift.velocity.y -= 0.001f;
                            Vu0SefAddVectorXYZ(&entry->drift.position, &entry->drift.position, &entry->drift.velocity);
                        } else {
                            speed = entry->drift.speed - 0.006f;
                            entry->drift.speed = speed;
                            sefScaleVector(&step, &entry->drift.velocity, speed);
                            entry->drift.verticalSpeed -= 0.001f;
                            sefAddVector(&entry->drift.position, &entry->drift.position, &step);
                            entry->drift.position.y += entry->drift.verticalSpeed;
                        }
                        if (entry->drift.position.y <= floorY) {
                            if (entry->drift.landed == 0) {
                                sefCopyVector(&entry->drift.velocity, &step);
                                entry->drift.velocity.y += entry->drift.verticalSpeed;
                                Vu0SefScaleVectorXYZNI(&entry->drift.velocity, &entry->drift.velocity, 0.5f);
                            }
                            entry->drift.landed = 1;
                            if (entry->drift.velocity.y < 0.0f) {
                                entry->drift.velocity.y = -entry->drift.velocity.y;
                            }
                        }
                        if (entry->drift.age > 20.0f) {
                            entry->drift.alpha -= 13;
                            if (entry->drift.alpha < 0) {
                                entry->drift.alpha = 0;
                            }
                        }
                    }
                }
            } else {
                entry->drift.life = 0.0f;
                emitter->particles[i] = 0;
            }
        }
    }
    emitter->elapsed += 1.0f;
}

/* Group update of effect kind 20 (sefUpdateHandlers): emitter 1 shifts the colour and
 * grows at ages 0 to 30 while alive, emitter 2 turns 6 degrees a frame and pulses its size. */
void x2_sefUpdateKind20Particles(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefPoolEntry *entry;
    unsigned short id;
    int i;

    emitter = &slot->body.emitters[index];
    emitter->liveCount = 1;
    for (i = 0; i < slot->body.particleCount; i++) {
        id = emitter->particles[i];
        if (id != 0) {
            entry = &sefEntryPool.entries[id];
            if (entry->spin.age < entry->spin.life) {
                if (index == 1) {
                    if (entry->spin.age <= 30.0f) {
                        entry->spin.green = 60 - (int)(entry->spin.age + entry->spin.age);
                        entry->spin.red = (int)(entry->spin.age * 1.667f) + 200;
                        entry->spin.blue = (int)(entry->spin.age * 1.333f) + 40;
                    }
                    if (entry->spin.age <= 16.0f) {
                        entry->spin.alpha += 8;
                    } else if (entry->spin.age <= 31.0f) {
                        entry->spin.alpha -= 8;
                    }
                    if (entry->spin.age <= 30.0f) {
                        entry->spin.scale.y = entry->spin.scale.z = entry->spin.scale.x = entry->spin.scale.x + 0.0333f;
                    }
                }
                if (index == 2) {
                    entry->spin.angle -= 6.0f;
                    x2_sefRotationZRows(entry->spin.rotation, entry->spin.angle * 0.017453292f);
                    if (entry->spin.age < 18.0f) {
                        entry->spin.scale.x += 0.0222f;
                    } else if (entry->spin.age < 22.0f) {
                        entry->spin.scale.x += 0.025f;
                    } else if (entry->spin.age < 25.0f) {
                        entry->spin.scale.x -= 0.2f;
                    } else if (entry->spin.age < 30.0f) {
                        entry->spin.scale.x += 0.02f;
                    } else if (entry->spin.age < 48.0f) {
                        entry->spin.scale.x += 0.0222f;
                    } else if (entry->spin.age < 52.0f) {
                        entry->spin.scale.x += 0.025f;
                    } else if (entry->spin.age < 55.0f) {
                        entry->spin.scale.x -= 0.2f;
                    } else if (entry->spin.age < 60.0f) {
                        entry->spin.scale.x += 0.02f;
                    }
                    entry->spin.scale.y = entry->spin.scale.x;
                }
                entry->spin.age = entry->spin.age + 1.0f;
            } else {
                entry->spin.life = 0.0f;
                emitter->particles[i] = 0;
            }
        }
    }
    emitter->elapsed += 1.0f;
    if (emitter->elapsed > 59.9f) {
        emitter->elapsed = 0.0f;
    }
}

/* Counts the live particles of the emitter; except for emitter 0 each one also turns 6 degrees (back to 0 once
 * at or past -359) and gets its matrix rebuilt. Then the emitter ages by one frame. */
void x2_sefUpdateSpinParticles(ResourceSlot *slot, int index) {
    SefEmitter *emitter;
    SefSpinParticle *particle;
    int i;
    unsigned short id;

    emitter = &slot->body.emitters[index];
    emitter->liveCount = 0;
    for (i = 0; i < slot->body.particleCount; i++) {
        id = emitter->particles[i];
        if (id != 0) {
            particle = &sefEntryPool.entries[id].spin;
            if (index != 0) {
                particle->angle -= 6.0f;
                if (particle->angle <= -359.0f) {
                    particle->angle = 0.0f;
                }
                x2_sefRotationZRows(particle->rotation, particle->angle * 0.017453292f);
            }
            emitter->liveCount++;
        }
    }
    emitter->elapsed += 1.0f;
}

/* A per-kind emitter handler, called with the slot and the emitter index. */
typedef void (*SefEmitterFunc)(ResourceSlot *slot, int index);

extern SefEmitterFunc x2_sefSpawnHandlers[];
extern SefEmitterFunc x2_sefUpdateHandlers[];

/* Runs the emitters of every active slot (or only of target when it is not null) and recounts sefActiveCount:
 * an emitter waits out its delay first, then runs its kind's spawn and group-update handlers. A slot left
 * without live particles is released unless it is paused or persistent. */
void x2_sefRunEmitters(ResourceSlot *target) {
    ResourceSlot *slot;
    SefEmitter *emitter;
    int index;
    int emitterIndex;

    x2_sefActiveCount = 0;
    x2_sefPoolFull = 0;
    if (x2__sefBattleMode != 0) {
        return;
    }
    for (index = 0; index < SEF_RESOURCE_SLOT_COUNT; index++) {
        slot = &x2_sefResourceTable[index];
        if (slot->body.activePairs == 0) {
            continue;
        }
        if (target != 0 && target != slot) {
            continue;
        }
        if (slot->body.flags & RESOURCE_FLAG_SUSPENDED) {
            continue;
        }
        sefFloorHeight.height = (0.0f < slot->position.y) ? -slot->position.y : 0.0f;
        slot->body.liveCount = 0;
        for (emitterIndex = 0; emitterIndex < slot->body.emitterCount; emitterIndex++) {
            emitter = &slot->body.emitters[emitterIndex];
            if (0.0f < emitter->delay) {
                emitter->delay -= 1.0f;
            } else {
                if (!(slot->body.flags & RESOURCE_FLAG_PAUSED)) {
                    x2_sefSpawnHandlers[slot->body.kind](slot, emitterIndex);
                }
                x2_sefUpdateHandlers[slot->body.kind](slot, emitterIndex);
                slot->body.liveCount += emitter->liveCount;
            }
        }
        x2_sefActiveCount += slot->body.liveCount;
        if (slot->body.liveCount == 0 && !(slot->body.flags & (RESOURCE_FLAG_PERSISTENT | RESOURCE_FLAG_PAUSED))) {
            if (((slot->body.key >> 28) & 3) == 1) {
                /* The slot is passed as the effect record it heads (see sdv.h). */
                x2_uwamonoReleaseOwnedRecords((SefEffectRecord *)slot);
            }
            x2_sefReleaseCellSlot(slot);
        }
    }
}

/* Nonzero when x, y or z has any bit set: the original tests the raw words (x and y as one doubleword, z as a
 * word), so -0.0f counts as set. */
static inline short sefVectorXYZSet(const Vector4 *vector) {
    return (*(const int *)&vector->z | *(const u64 *)&vector->x) != 0;
}

/* Sets the VU packet up for one emitter of slot: with the slot matrix, or, when the slot has a position, rotation
 * or scale of its own, with that transform applied to it first (and the camera matrix scaled too); then TEST_1,
 * whose depth test is off (ZTST ALWAYS) under RESOURCE_FLAG_NO_DEPTH_TEST or for kinds 20 and 21, else GEQUAL.
 * tex0 and kind, the caller's copies of emitter->tex0 and slot->body.kind, are not read. */
void x2_sefSetupEmitterPacket(u64 tex0, ResourceSlot *slot, short kind, int emitterIndex) {
    Matrix4 matrix;
    SefEmitter *emitter;
    short hasPosition;
    short hasRotation;
    short hasScale;

    emitter = &slot->body.emitters[emitterIndex];
    hasPosition = sefVectorXYZSet(&slot->position);
    hasRotation = sefVectorXYZSet(&slot->rotation);
    hasScale = sefVectorXYZSet(&slot->scale);
    if (hasPosition || hasRotation || hasScale) {
        sefLoadUnitMatrix(&matrix);
        if (hasPosition) {
            QuadwordCopyT0(matrix[3], &slot->position);
        }
        if (hasRotation) {
            x2_MMathRotateMatrixXYZ(&matrix, &matrix, &slot->rotation);
        }
        if (hasScale) {
            x2_MMathScaleMatrix(&matrix, &matrix, &slot->scale);
        }
        x2_MMathMulMatrix(&matrix, &matrix, &slot->body.matrix);
        x2_sefBuildModelPacket(emitter->tex0, &matrix, slot->body.kind, emitterIndex);
        x2_MMathScaleMatrix(&sefVuPacket.cameraMatrix, &sefVuPacket.cameraMatrix, &slot->scale);
    } else {
        x2_sefBuildModelPacket(emitter->tex0, &slot->body.matrix, slot->body.kind, emitterIndex);
    }
    if (slot->body.flags & RESOURCE_FLAG_NO_DEPTH_TEST) {
        sefVuPacket.test = GS_SET_TEST(1, 6, 0, 0, 0, 0, 0, 1);
    } else if (slot->body.kind == 20 || slot->body.kind == 21) {
        sefVuPacket.test = GS_SET_TEST(1, 6, 0, 0, 0, 0, 0, 1);
    } else {
        sefVuPacket.test = GS_SET_TEST(1, 6, 0, 0, 0, 0, 1, 2);
    }
}

/* One particle as sefDrawEmitter sends it: rows 0 to 3 of its matrix and its colour. */
typedef struct SefParticleQuads {
    Matrix4 rows;
    int colour[4];
} SefParticleQuads;

/* Builds the five quadwords of one particle: the rows of matrix, rows 0 to 2 scaled by scale.xyz * scale.w *
 * growth.xyz (row 0 by the x factor, row 1 by y, row 2 by z, all four lanes), and the colour words, multiplied by tint
 * (through float and truncated back) when tint is not null; a nonzero axisOffset moves row 3 along the scaled row 0:
 * row 3 = row 0 * axisOffset + row 1 * 0 + row 2 * 0 + row 3 * 1, summed in that order. */
static void sefBuildParticle(SefParticleQuads *out, Matrix4 *matrix, SefPoolEntry *entry, const AlignedVector4 *tint) {
    float factor[3];
    int row;
    int lane;

    memcpy(out->rows, *matrix, sizeof(Matrix4));
    factor[0] = entry->drift.scale.x * entry->drift.scale.w * entry->drift.growth.x;
    factor[1] = entry->drift.scale.y * entry->drift.scale.w * entry->drift.growth.y;
    factor[2] = entry->drift.scale.z * entry->drift.scale.w * entry->drift.growth.z;
    for (row = 0; row < 3; row++) {
        for (lane = 0; lane < 4; lane++) {
            out->rows[row][lane] *= factor[row];
        }
    }
    out->colour[0] = entry->drift.red;
    out->colour[1] = entry->drift.green;
    out->colour[2] = entry->drift.blue;
    out->colour[3] = entry->drift.alpha;
    if (tint != 0) {
        out->colour[0] = (int)((float)out->colour[0] * tint->x);
        out->colour[1] = (int)((float)out->colour[1] * tint->y);
        out->colour[2] = (int)((float)out->colour[2] * tint->z);
        out->colour[3] = (int)((float)out->colour[3] * tint->w);
    }
    if (entry->drift.axisOffset != 0.0f) {
        for (lane = 0; lane < 4; lane++) {
            out->rows[3][lane] = out->rows[0][lane] * entry->drift.axisOffset + out->rows[1][lane] * 0.0f +
                                 out->rows[2][lane] * 0.0f + out->rows[3][lane] * 1.0f;
        }
    }
}

/* Quadwords of one block: two header quadwords and up to 24 particles of five (0x7A); a block is sent once it
 * reaches 0x79. */
#define SEF_PARTICLE_BLOCK_QWORDS 0x7A

/* Draws the live particles of emitter emitterIndex of slot: per particle five quadwords (its matrix with rows 0 to 2
 * scaled by its size, then its colour, tinted by slot->tint), 24 particles per full block (two header quadwords
 * plus 120 particle quadwords, 0x7A in all). The spinning emitters turn the matrix by the particle age first;
 * axisOffset moves it along row 0. */
void x2_sefDrawEmitter(ResourceSlot *slot, int emitterIndex) {
    Matrix4 matrix;
    Vector4 angles;
    int drawn;
    SefEmitter *emitter;
    SefPoolEntry *entry;
    XglQuadword block[SEF_PARTICLE_BLOCK_QWORDS];
    XglQuadword *packet;
    SefParticleQuads particle;
    int qwc;
    int batch;
    int i;
    int alternate;
    int spinning;
    int tinted;
    unsigned short id;

    qwc = 2;
    batch = 0;
    emitter = &slot->body.emitters[emitterIndex];
    drawn = 0;
    alternate = 0;
    if (slot->body.kind >= 8 && slot->body.kind <= 10) {
        alternate = emitterIndex == 1 || emitterIndex == 2;
    }
    spinning = alternate;
    if (slot->body.kind >= 14 && slot->body.kind <= 16 && emitterIndex >= 3) {
        alternate = 1;
        spinning = 1;
    } else if (slot->body.kind >= 11 && slot->body.kind <= 13 && emitterIndex == 2) {
        alternate = 1;
    }
    if (slot->body.visible == 0) {
        return;
    }
    if (emitter->liveCount <= 0) {
        if (emitterIndex == 0) {
            x2_sefSetupEmitterPacket(emitter->tex0, slot, slot->body.kind, 0);
            x2_sefBuildVuPacket(1, alternate);
        }
        return;
    }
    x2_sefSetupEmitterPacket(emitter->tex0, slot, slot->body.kind, emitterIndex);
    if (emitterIndex != 0) {
        x2_sefBuildVuPacket(2, alternate);
    } else {
        x2_sefBuildVuPacket(1, alternate);
    }
    /* The original reserved liveCount * 5 quadwords plus two per block of 24 and 8 of frame packet memory here and
     * returned when there was none; each block is now built in block and sent when it is full. */
    packet = block;
    x2_sefUnpackBlockInit((SefUnpackBlock *)packet);
    if (slot->tint.x == 1.0f && slot->tint.y == 1.0f && slot->tint.z == 1.0f) {
        tinted = 0;
    } else {
        tinted = 1;
    }
    for (i = 0; i < slot->body.particleCount; i++) {
        id = emitter->particles[i];
        if (id == 0) {
            continue;
        }
        entry = &sefEntryPool.entries[id];
        if (!(0.0f < entry->drift.life)) {
            continue;
        }
        if (spinning) {
            angles.x = angles.z = (entry->drift.age + entry->drift.age) * 0.017453292f;
            angles.y = entry->drift.age * 1.5f * 0.017453292f;
            x2_MMathRotateMatrixYXZ(&matrix, &entry->matrix, &angles);
            sefBuildParticle(&particle, &matrix, entry, tinted ? (const AlignedVector4 *)&slot->tint : 0);
        } else {
            sefBuildParticle(&particle, &entry->matrix, entry, tinted ? (const AlignedVector4 *)&slot->tint : 0);
        }
        memcpy(&packet[qwc], &particle, sizeof(particle));
        qwc += 5;
        batch++;
        drawn++;
        if ((unsigned int)qwc >= 0x79) {
            x2_sefPacketUnpackRef((SefUnpackBlock *)packet, 0x28, qwc, batch);
            batch = 0;
            qwc = 2;
            x2_sefUnpackBlockInit((SefUnpackBlock *)packet);
        }
    }
    if (qwc >= 3) {
        x2_sefPacketUnpackRef((SefUnpackBlock *)packet, 0x28, qwc, batch);
    }
    if (drawn != 0) {
        x2_sefPacketMscnt();
    }
}

/* Sets the slot's position, rotation and scale (each only when given) and rebuilds its model matrix from them:
 * the unit matrix, rotated, scaled, then translated to the position. Nothing for a null slot. */
void x2_sefSetSlotTransform(ResourceSlot *slot, Vector4 *position, Vector4 *rotation, Vector4 *scale) {
    if (slot != 0) {
        if (position != 0) {
            sefCopyVector(&slot->position, position);
        }
        if (rotation != 0) {
            sefCopyVector(&slot->rotation, rotation);
        }
        if (scale != 0) {
            sefCopyVector(&slot->scale, scale);
        }
        sefLoadUnitMatrix(&slot->body.matrix);
        if (rotation != 0) {
            x2_MMathRotateMatrixXYZ(&slot->body.matrix, &slot->body.matrix, rotation);
        }
        if (scale != 0) {
            x2_MMathScaleMatrix(&slot->body.matrix, &slot->body.matrix, scale);
        }
        if (position != 0) {
            sefCopyVector((AlignedVector4 *)slot->body.matrix[3], position);
        }
    }
}

extern SvDrawSlot x2_svVisibleSlots[];
extern int x2_svVisibleEntryCount;

/* The slot culling's work points (the original kept them on the scratchpad): sefTransformClipPoint's output and
 * input. */
typedef struct SefClipScratch {
    Vector4 clipPoint;  /* +0x00: the point in clip space */
    Vector4 worldPoint; /* +0x10: the slot origin in world space */
} SefClipScratch;

/* The work points as sefCullResourceSlots sees them. */
typedef union SefScratchpad {
    SefClipScratch clip;
} SefScratchpad;


/* Appends every active slot with live particles whose bounding sphere (radius 6, times scale.x when that is
 * above 1) is not clipped by the view volume to the visible list, with its clip-space depth. */
void x2_sefCullResourceSlots(void) {
    ResourceSlot *slot;
    SvDrawSlot *visibleSlot;
    SefScratchpad scratchBuffer;
    SefScratchpad *scratch;
    int count;
    int index;
    f32 radius;

    count = x2_svVisibleEntryCount;
    visibleSlot = &x2_svVisibleSlots[count];
    slot = x2_sefResourceTable;
    scratch = &scratchBuffer;
    for (index = 0; index < SEF_RESOURCE_SLOT_COUNT; index++, slot++) {
        if (slot->body.activePairs != 0 && slot->body.liveCount > 0) {
            radius = 6.0f;
            sefAddVector(&scratch->clip.worldPoint, (AlignedVector4 *)slot->body.matrix[3], &slot->position);
            scratch->clip.worldPoint.w = 1.0f;
            x2_sefTransformClipPoint(&scratch->clip.clipPoint, &scratch->clip.worldPoint);
            if (1.0f < slot->scale.x) {
                radius = slot->scale.x * radius;
            }
            if (x2_sefClipViewVolumeA(&scratch->clip.worldPoint, radius) == 0) {
                visibleSlot->recordIndex = index;
                visibleSlot->disabled = 1;
                visibleSlot->depth = scratch->clip.clipPoint.z;
                count++;
                visibleSlot++;
            }
        }
    }
    x2_svVisibleEntryCount = count;
}

ResourceSlot *x2_sefGetResourceSlot(int index) {
    return &x2_sefResourceTable[index];
}

/* Rebuilds the draw-state and VU packets, then draws every emitter of slot
 * slotIndex (one call per emitter, up to emitterCount); nothing when no particle
 * is active or slotIndex is outside the table. The packet is flushed when the
 * slot had an emitter. */
void x2_sefDrawResources(int slotIndex) {
    ResourceSlot *slot;
    int emitterIndex;

    if (x2_sefActiveCount <= 0) {
        return;
    }
    if ((unsigned int)slotIndex >= SEF_RESOURCE_SLOT_COUNT) {
        return;
    }
    sefLastDrawnKind = -1;
    x2_svLoadDrawViewMatrix();
    x2_svBuildDrawStatePacket();
    x2_sefBuildCameraPacket();
    x2_sefBuildVuPacket(0, 0);

    slot = &x2_sefResourceTable[slotIndex];
    emitterIndex = 0;
    if (slot->body.emitterCount > 0) {
        do {
            slot->position.w = 1.0f;
            x2_sefDrawEmitter(slot, emitterIndex);
            emitterIndex += 1;
            sefLastDrawnKind = slot->body.kind;
        } while (emitterIndex < slot->body.emitterCount);
    }
    if (sefLastDrawnKind >= 0) {
        x2_sefPacketFlush();
    }
}

/* The original body is a bare return: no code between entry and return. */
void x2_sefNoOp(void) {}

/* Appends every active persistent slot to the saved list from entry count on, up to 64 entries (sefPushEffect
 * tail-calls it after collecting the effect records). */
void x2_sefCollectPersistentSlots(SefSavedEffect *list, int count) {
    ResourceSlot *slot;
    int index;

    slot = x2_sefResourceTable;
    for (index = 0; index < SEF_RESOURCE_SLOT_COUNT; index++, slot++) {
        if (slot->body.activePairs != 0 && count < 64 && (slot->body.flags & RESOURCE_FLAG_PERSISTENT)) {
            QuadwordCopyT0(&list[count].position, &slot->position);
            QuadwordCopyT0(&list[count].rotation, &slot->rotation);
            QuadwordCopyT0(&list[count].scale, &slot->scale);
            list[count].flags = slot->body.flags;
            list[count].owner = slot->body.owner;
            list[count].key = slot->body.key;
            list[count].object = slot->body.savedWord;
            list[count].gate = slot->body.visible;
            list[count].cellSlot = slot->body.resetFlag;
            list[count].slotIndex = index;
            count++;
        }
    }
}

/* Particle ring size (entries per emitter) of each effect kind. */
short x2_sefRingSizes[28] = {32, 32, 32, 128, 128, 32,  32, 64, 32, 64, 64, 64, 64, 64,
                          64, 64, 64, 64,  64,  128, 16, 16, 64, 64, 64, 0,  0,  0};

SefBurstParams x2_sefKinds0To2Params[4] = {{4, 1, 0}, {4, 1, 0}, {4, 1, 0}, {4, 1, 0}};
AlignedVector4 x2_sefKinds0To2Origin = {0.0f, 0.5f, 0.0f, 1.0f};
AlignedVector4 x2_sefKinds0To2AimCenter = {0.0f, 10.0f, 0.0f, 1.0f};
Matrix4 x2_sefKinds0To2AimMatrix = {
    {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {0.0f, -1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
int x2_sefKinds0To2Shades[4] = {80, 50, 25, 25};
AlignedVector4 x2_sefKinds3To4GrowthOffset = {1.0f, 1.0f, 1.0f, 1.0f};
f32 x2_sefKinds3To4Speeds[4] = {0.01f, 0.01f, 0.005f, 0.005f};
f32 x2_sefKinds3To4Counts[4] = {3.0f, 3.0f, 3.0f, 2.0f};

SefEmitterParams x2_sefEmitterParamsKinds5To7[12] = {
    {2, 2, 30.0f, -0.3f, 0.3f, 0.22399999f, 128, 128, 10}, {2, 3, 40.0f, -0.4f, 0.75f, 0.512f, 25, 0, 10},
    {2, 2, 30.0f, -0.3f, 0.3f, 0.22399999f, 128, 128, 10}, {2, 3, 40.0f, -0.4f, 0.75f, 0.512f, 25, 0, 10},
    {2, 2, 30.0f, -0.3f, 0.3f, 0.24f, 128, 128, 10},       {2, 3, 40.0f, -0.4f, 0.85f, 0.544f, 25, 0, 10},
    {2, 2, 30.0f, -0.3f, 0.3f, 0.24f, 128, 128, 10},       {2, 3, 40.0f, -0.4f, 0.85f, 0.544f, 25, 0, 10},
    {2, 2, 30.0f, -0.4f, 0.3f, 0.24f, 128, 128, 10},       {2, 3, 40.0f, -0.7f, 0.4f, 0.41599998f, 25, 255, 10},
    {2, 2, 30.0f, -0.4f, 0.3f, 0.24f, 128, 128, 10},       {2, 3, 40.0f, -0.7f, 0.4f, 0.41599998f, 25, 255, 16}};
SefEmitterParams x2_sefEmitterParamsKinds8To10[12] = {
    {2, 5, 30.0f, 1.2f, 0.5f, 0.768f, 64, 150, 2},      {100, 8, 30.0f, 0.6f, 1.5f, 0.128f, 64, 150, 2},
    {100, 5, 30.0f, 0.6f, 1.0f, 0.128f, 64, 150, 2},    {2, 4, 30.0f, 1.2f, 0.5f, 0.64f, 64, 150, 2},
    {2, 5, 30.0f, 1.4f, 0.5f, 0.89599997f, 64, 150, 4}, {2, 10, 30.0f, 0.8f, 1.5f, 0.128f, 64, 150, 2},
    {2, 5, 30.0f, 0.8f, 1.0f, 0.128f, 64, 150, 4},      {2, 4, 30.0f, 1.4f, 0.5f, 0.768f, 64, 150, 4},
    {2, 5, 30.0f, 1.6f, 0.5f, 0.96f, 64, 150, 4},       {2, 10, 30.0f, 0.8f, 1.5f, 0.128f, 64, 150, 2},
    {2, 5, 30.0f, 0.8f, 1.0f, 0.128f, 64, 150, 4},      {2, 4, 30.0f, 1.6f, 0.5f, 0.89599997f, 64, 150, 4}};

SefEmitterParams x2_sefEmitterParamsKinds11To13[15] = {
    {2, 3, 10.0f, 0.6f, 0.5f, 0.22399999f, 128, 192, 2}, {2, 2, 30.0f, 0.8f, 0.6f, 0.576f, 25, 255, 2},
    {2, 5, 30.0f, 0.2f, 1.0f, 0.0448f, 40, 128, 2},      {2, 3, 10.0f, 0.6f, 0.5f, 0.22399999f, 128, 192, 2},
    {2, 2, 30.0f, 0.8f, 0.6f, 0.576f, 25, 255, 2},       {2, 4, 10.0f, 0.7f, 0.5f, 0.272f, 128, 192, 2},
    {2, 2, 30.0f, 1.0f, 0.6f, 0.64f, 25, 255, 2},        {2, 5, 30.0f, 0.3f, 1.0f, 0.048f, 40, 128, 2},
    {2, 3, 10.0f, 0.7f, 0.5f, 0.272f, 128, 192, 2},      {2, 3, 30.0f, 1.0f, 0.6f, 0.64f, 25, 255, 2},
    {2, 4, 10.0f, 0.85f, 0.5f, 0.32f, 128, 192, 2},      {2, 3, 30.0f, 1.1f, 0.6f, 0.768f, 25, 255, 2},
    {2, 6, 30.0f, 0.4f, 1.0f, 0.0512f, 40, 128, 2},      {2, 3, 10.0f, 0.85f, 0.5f, 0.32f, 128, 192, 2},
    {2, 3, 30.0f, 1.1f, 0.6f, 0.768f, 25, 255, 2}};

SefEmitterParams x2_sefEmitterParamsKinds22Up[12] = {
    {2, 5, 30.0f, 1.2f, 0.5f, 0.768f, 64, 150, 2},         {2, 5, 30.0f, 0.2f, 1.0f, 0.0448f, 110, 128, 2},
    {2, 7, 30.0f, 0.9f, 1.0f, 0.016f, 120, 255, 3},        {2, 4, 30.0f, 1.2f, 0.5f, 0.64f, 64, 150, 2},
    {2, 5, 30.0f, 1.4f, 0.5f, 0.89599997f, 64, 150, 4},    {2, 5, 30.0f, 0.3f, 1.0f, 0.048f, 110, 128, 2},
    {2, 6, 30.0f, 0.8f, 1.0f, 0.0139999995f, 120, 255, 3}, {2, 4, 30.0f, 1.4f, 0.5f, 0.768f, 64, 150, 4},
    {2, 5, 30.0f, 1.6f, 0.5f, 0.96f, 64, 150, 4},          {2, 6, 30.0f, 0.4f, 1.0f, 0.0512f, 110, 128, 2},
    {2, 4, 30.0f, 0.6f, 1.0f, 0.012f, 120, 255, 3},        {2, 4, 30.0f, 1.6f, 0.5f, 0.89599997f, 64, 150, 4}};

SefEmitterParams x2_sefEmitterParamsKinds14To16[15] = {
    {2, 4, 30.0f, 0.7f, 0.7f, 0.32f, 80, 128, 4},         {2, 4, 30.0f, 0.6f, 1.0f, 0.012f, 90, 255, 3},
    {2, 8, 30.0f, 0.8f, 0.7f, 0.64f, 80, 128, 2},         {2, 4, 30.0f, 0.3f, 2.4f, 0.048f, 128, 200, 2},
    {2, 6, 30.0f, 0.3f, 1.4f, 0.032f, 128, 200, 2},       {2, 4, 30.0f, 0.8f, 0.7f, 0.352f, 80, 128, 4},
    {2, 6, 30.0f, 0.8f, 1.0f, 0.0139999995f, 90, 255, 3}, {2, 10, 30.0f, 0.9f, 0.7f, 0.768f, 80, 128, 2},
    {2, 4, 30.0f, 0.7f, 2.4f, 0.055999998f, 128, 200, 2}, {2, 5, 30.0f, 0.7f, 1.4f, 0.04f, 128, 200, 2},
    {2, 4, 30.0f, 0.9f, 0.7f, 0.41599998f, 80, 128, 4},   {2, 7, 30.0f, 0.9f, 1.0f, 0.016f, 90, 255, 3},
    {2, 10, 30.0f, 1.0f, 0.7f, 0.89599997f, 80, 128, 2},  {2, 4, 30.0f, 0.9f, 2.4f, 0.064f, 128, 200, 2},
    {2, 5, 30.0f, 0.9f, 1.4f, 0.048f, 128, 200, 2}};

SefEmitterParams x2_sefEmitterParamsKinds17To19[15] = {
    {100, 1, 40.0f, 0.2f, 0.5f, 0.32f, 25, 0, 2},       {100, 4, 40.0f, 0.2f, 0.5f, 0.384f, 25, 255, 2},
    {100, 1, 2.0f, 0.0f, 1.0f, 0.384f, 128, 128, 2},    {2, 1, 30.0f, 0.2f, 1.0f, 0.064f, 128, 128, 4},
    {2, 1, 30.0f, 0.2f, 1.0f, 0.096f, 128, 128, 4},     {100, 1, 40.0f, 0.3f, 0.5f, 0.384f, 25, 0, 2},
    {2, 4, 40.0f, 0.2f, 0.5f, 0.384f, 25, 255, 4},      {2, 1, 2.0f, 0.0f, 1.0f, 0.384f, 128, 128, 2},
    {2, 1, 30.0f, 0.2f, 1.0f, 0.064f, 128, 128, 4},     {2, 1, 30.0f, 0.2f, 1.0f, 0.096f, 128, 128, 4},
    {100, 1, 40.0f, 0.5f, 0.8f, 0.41599998f, 25, 0, 2}, {2, 4, 40.0f, 0.5f, 0.8f, 0.41599998f, 25, 255, 8},
    {2, 1, 2.0f, 0.0f, 1.0f, 0.48f, 128, 128, 8},       {2, 2, 30.0f, 0.2f, 1.0f, 0.064f, 128, 128, 8},
    {2, 2, 30.0f, 0.2f, 1.0f, 0.096f, 128, 128, 8}};

short x2_sefKind20Intervals[] = {60, 30, 60, 0};
float x2_sefKind20Sizes[4] = {0.64f, 0.288f, 0.32f, 0.0f};
f32 x2_sefKinds3To4Lift[4] = {0.002f, 0.0032f, 0.0005f, 0.0008f};

SefEmitterFunc x2_sefSpawnHandlers[26] = {x2_sefSpawnKinds0To2,   x2_sefSpawnKinds0To2,
                                       x2_sefSpawnKinds0To2,   x2_sefSpawnKinds3To4,
                                       x2_sefSpawnKinds3To4,   x2_sefSpawnKinds5To7,
                                       x2_sefSpawnKinds5To7,   x2_sefSpawnKinds5To7,
                                       x2_sefSpawnKinds8To10,  x2_sefSpawnKinds8To10,
                                       x2_sefSpawnKinds8To10,  x2_sefSpawnKinds11To13,
                                       x2_sefSpawnKinds11To13, x2_sefSpawnKinds11To13,
                                       x2_sefSpawnKinds14To16, x2_sefSpawnKinds14To16,
                                       x2_sefSpawnKinds14To16, x2_sefSpawnKinds17To19,
                                       x2_sefSpawnKinds17To19, x2_sefSpawnKinds17To19,
                                       x2_sefSpawnKind20,      x2_sefSpawnKind21,
                                       x2_sefSpawnKinds22Up,   x2_sefSpawnKinds22Up,
                                       x2_sefSpawnKinds22Up,   0};

SefEmitterFunc x2_sefUpdateHandlers[26] = {x2_sefUpdateBurstParticles,       x2_sefUpdateBurstParticles,
                                        x2_sefUpdateBurstParticles,       x2_sefUpdateKinds3To4Particles,
                                        x2_sefUpdateKinds3To4Particles,   x2_sefUpdateFadeOutParticles,
                                        x2_sefUpdateFadeOutParticles,     x2_sefUpdateFadeOutParticles,
                                        x2_sefUpdateKinds8To10Particles,  x2_sefUpdateKinds8To10Particles,
                                        x2_sefUpdateKinds8To10Particles,  x2_sefUpdateKinds11To13Particles,
                                        x2_sefUpdateKinds11To13Particles, x2_sefUpdateKinds11To13Particles,
                                        x2_sefUpdateKinds14To16Particles, x2_sefUpdateKinds14To16Particles,
                                        x2_sefUpdateKinds14To16Particles, x2_sefUpdateKinds17To19Particles,
                                        x2_sefUpdateKinds17To19Particles, x2_sefUpdateKinds17To19Particles,
                                        x2_sefUpdateKind20Particles,      x2_sefUpdateSpinParticles,
                                        x2_sefUpdateKinds8To10Particles,  x2_sefUpdateKinds8To10Particles,
                                        x2_sefUpdateKinds8To10Particles,  0};

/* Last look-at and position keys applied (SdvCameraKeyLog, 0x28 bytes). */
SdvCameraKeyLog x2_sdvCameraKeyLog = {0};

/* The small-cell heap handed to smInitilizeSmall (0x20000 bytes), and the resource slot table behind it. */
_Alignas(16) unsigned char x2_sefSmallHeap[0x20000] = {0};
ResourceSlot x2_sefResourceTable[SEF_RESOURCE_SLOT_COUNT] = {0};

/* Whether the address lies in the slot table or at its end (the test sefFreeSchedulerCf makes on a record). */
int x2_sefInResourceTable(const void *record) {
    const unsigned char *bytes = record;
    const unsigned char *table = (const unsigned char *)x2_sefResourceTable;

    return bytes >= table && bytes <= table + sizeof(x2_sefResourceTable);
}
