/* header_harvest: hand-maintained (X3 express integration; tools/header_harvest.py leaves it alone). */
#ifndef INCLUDE_MAIN_SDV_H
#define INCLUDE_MAIN_SDV_H

/* Key sequence type of sdv.c, shared with the effect files (offsets measured with the compiler). */

#include "shared.h"

/* A key sequence: the frame counter (fractional, in thousandths), the key rows and the row it has reached. */
typedef struct SdvSequence {
    float elapsed;        /* +0x00 frames since the sequence started */
    short *keys;          /* +0x04 */
    signed char position; /* +0x08 current row */
    signed char stride;   /* +0x09 halfwords per row */
} SdvSequence;

/* Camera schedule types of sdv.c, shared with other files (offsets measured with the compiler). */

/* One key track of a camera schedule. */
typedef struct SdvScheduleChannel {
    short keyIndex; /* +0x00 */
    unsigned char unmodeled_02[2];
    short *keys; /* +0x04 */
} SdvScheduleChannel;

/* A camera schedule (memset to 0x2C by its owner on the console): the selected camera and four key tracks. */
typedef struct SdvCameraSchedule {
    unsigned char unmodeled_00[4];
    const void *camera; /* +0x04: the selected camera's script, null when none */
    unsigned char unmodeled_08;
    unsigned char animation; /* +0x09: cleared on selection */
    unsigned char unmodeled_0a[2];
    SdvScheduleChannel channels[4]; /* +0x0c */
} SdvCameraSchedule;

/* The camera pad override sdv fills (sdvSetCameraPadOverride) and the camera pad updates of xgl_camera.c read
 * instead of the pads while it is active; sdvInitSpecialWork clears it. */
typedef struct CameraPadOverride {
    unsigned short held;
    unsigned short pressed;
    unsigned short repeated;
    unsigned char unmodeled_06[2];
    signed char rightX;
    signed char rightY;
    signed char leftX;
    signed char leftY;
    unsigned int active;
} CameraPadOverride;

extern CameraPadOverride x3_sdvSpecialBuf;

struct XenoActor;

/* The six actors of an effect request (SefEffectRecord.actors): an alter loads them into the request key block before
 * it samples its parts. */
typedef struct SdvSefRequest {
    struct XenoActor *actors[6];
} SdvSefRequest;

/* One keyframe of a special record's key table: its frame, then fifteen values. Frame 0x2000 is always due, 0x1000
 * ends the table. As a slot event the same sixteen halfwords are the event's arguments. */
typedef struct SdvKeyframe {
    unsigned short frame;
    short components[15];
} SdvKeyframe;

/* The key table of a special record (in the loaded effect file): a twelve byte header, then the keyframes. */
typedef struct SdvKeyTable {
    unsigned short kind; /* +0x00: low byte the effect opcode of the slot event, high byte (signed) its target */
    short mode;          /* +0x02: 8 when the event arguments are absolute; the table selector of the entry matrix */
    short transform;     /* +0x04: the transform of the entry vector, 0x16 for none */
    short vector[3];     /* +0x06: the entry vector */
    SdvKeyframe keys[1]; /* +0x0C */
} SdvKeyTable;

/* One of the 32 special records (gSdvSpecialRecords, 128 bytes on the console): a slot event and its key track. A
 * record is free while its table is null. */
typedef struct SdvSpecialRecord {
    float time;               /* +0x00: the time of the track */
    const SdvKeyTable *table; /* +0x04: the key table, null for a free record */
    union {
        SdvKeyframe key; /* +0x08: the interpolated keyframe */
        short args[16];  /* the same halfwords as the slot event's arguments */
    };
    short keyIndex;          /* +0x28: the key segment the track is in */
    unsigned short windowed; /* +0x2A: nonzero when the entry matrix came from the table */
    union {
        Matrix4 matrix; /* +0x30: the entry matrix (the unit matrix when the table has none) */
        AlignedVector4 matrixRows[4];
    };
    int offset[4]; /* +0x70: the entry vector as integers, added to the event position */
} SdvSpecialRecord;

extern SdvSpecialRecord x3_gSdvSpecialRecords[32];

/* A key sequence that owns up to six special records and the slots that play them (SefEffectRecord.special). The
 * sequence position doubles as the number of records in use. */
typedef struct SdvSlotOwner {
    SdvSequence sequence;
    signed char specialIds[6]; /* +0x0C */
    signed char channels[6];   /* +0x12 */
} SdvSlotOwner;

/* The part an alter is anchored to (SdvAlterRequest +0x18 on the console): the part's data and the point handle of
 * its allocator, as sefGetPartKindPoint reads them. */
typedef struct SdvPartRef {
    const void *part;
    short point;
} SdvPartRef;

/* The request of one alter (0x68 bytes on the console), also its part of the alter record from +0xAA0. */
typedef struct SdvAlterRequest {
    u64 tex0[2];                 /* +0x00: the texture words of the two images */
    struct XenoActor **actors;   /* +0x10: the six actors of the effect request (SdvSefRequest) */
    unsigned char rgba[4];       /* +0x14 */
    SdvPartRef anchor;           /* +0x18: the part the alter is anchored to, its point handle at +0x1C (negative for
                                    none) */
    float length;                /* +0x24 */
    float imageTime;             /* +0x28: frames the current image has been shown */
    float imageFrames;           /* +0x2C: frames each image is shown */
    float life;                  /* +0x30 */
    float ringSpacing;           /* +0x34 */
    float height;                /* +0x38 */
    float minDelta;              /* +0x3C */
    short parts[2];              /* +0x40 */
    short maxSamples;            /* +0x44 */
    unsigned short shrink;       /* +0x46 */
    short blend;                 /* +0x48 */
    short imageCount;            /* +0x4A */
    short mode;                  /* +0x4C */
    short image;                 /* +0x4E: the image drawn, 0..imageCount-1 */
    short layer;                 /* +0x50 */
    short owner;                 /* +0x52: index of the owning effect record */
    short follow;                /* +0x54: nonzero: the alter trails the part of parts[0] */
    short spread;                /* +0x56 */
    unsigned short spin;         /* +0x58 */
    short timeBase;              /* +0x5A */
    short timeStep;              /* +0x5C */
    float drift;                 /* +0x60: downward drift of every sample per step */
    unsigned short driftMode;    /* +0x64: 0 lets the drift accumulate */
} SdvAlterRequest;

int x3_sdvProjectEffectPoint(int screen[4], const int point[4], int positionKind, int depth, float screenSize[4],
                             int usePartTransform, Matrix4 *localMatrix);
/* The entry points the effect records call (seft.c). */
void x3_sdvReleaseOwnerSpecials(SdvSlotOwner *owner);
void x3_sdvFeedOwnerSpecials(SdvSlotOwner *owner, const void *base);
void x3_sdvStartSlotEvents(SdvSlotOwner *list);
void x3_sdvApplySlotEvent(signed char *slot, SdvSpecialRecord *event, int update);
void x3_sdvStartSequenceAlters(SdvSequence *sequence, SdvSefRequest *sefRequest, int layer, int owner,
                               const void *scriptBase);
int x3_sdvCameraScheduleUpdate(SdvCameraSchedule *cameraSchedule, float frame);
struct SefLinkedContext;
const void *x3_sdvSelectCamera(SdvCameraSchedule *schedule, const void *scriptBase, unsigned short *cameraEntryTable,
                               const struct SefLinkedContext *cameraRequest);
struct SefEffectRecord;
void x3_sdvExecOwnerAlters(struct SefEffectRecord *ownerRecord);
void x3_sdvInitAlters(void);
void x3_sdvDestroyAlters(void);
void x3_sdvDestroyOwnerAlters(int owner);
void x3_sdvExecAlters(void);
void x3_sdvDrawAlters(int layer);
void x3_sdvAlterDrawOwned(int owner);
void x3_sdvResetSpecialWork(void);
int x3_sdvAllocAlter(const SdvAlterRequest *request, const void *specialTag, int partArg);

/* The effect record a setup word written by sdvApplySlotEvent names (null for 0). */
struct SefEffectRecord *x3_sdvSetupWordRecord(int word);

#endif
