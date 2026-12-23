#ifndef INCLUDE_MAIN_BATTLECAMSHOTSHARED_H
#define INCLUDE_MAIN_BATTLECAMSHOTSHARED_H

/* The battle camera director's shared types: the shot entries, the shot control block, the running shot state and the
 * battle mode block. battleCamShot.c, battleCamShotLists.c, battleCamShotState.c and battleCameraFraming.c use them.
 * The original read these blocks through several overlapping views of byte arrays. Each is one typed object here, so
 * the pointers they hold take their real size. */

#include "shared.h"

/* One camera shot: its command stream (floats) and its name ("c03", "r80", ...). */
typedef struct CamShotEntry {
    f32 *shotStream;
    const char *shotName;
} CamShotEntry;

/* The camera shot control block: the current shot, its command cursor and the random pick state. */
typedef struct BattleCamShotControl {
    u8 shotFlags; /* bit 0x2 suspends shot submissions, bit 0x1 selects the shot lists of the line submitters */
    s16 waitFrames;
    CamShotEntry *lastModeLine; /* the shot picked by the mode submitter */
    CamShotEntry *lastLine;     /* the shot picked by the last submission */
    CamShotEntry *const *queue; /* the shot list last submitted */
    f32 *currentShot;           /* stream of the running shot */
    f32 *shotCursor;            /* command cursor, starts at the stream and is advanced by camShotRunCommands */
    const char *shotName;       /* name of the running shot, the empty shot after camShotReset */
} BattleCamShotControl;

extern BattleCamShotControl x3_gBattleCamShotControl;

/* The call of the camera channel that the shot state stores: a position or an orbit, over frames with a curve kind. */
typedef void (*CamShotChannelFn)(const Vector4 *point, s32 frames, s32 curve);

/* The running camera shot: the flags, the two actors, the end points between them, the mirror and the roll. */
typedef struct CamShotState {
    u8 commandFlags;      /* 0x00: bit 0x1 first frame set, bit 0x2 move set by camShotSetMove, bit 0x4 retarget */
    u8 firstFrame;        /* 0x01 */
    u8 mirrorFlag;        /* 0x02: nonzero negates the first value (with shotFlags bit 0x100 clear) */
    u8 firstActorSlot;    /* 0x03: 3 or more negates the second value */
    u8 secondActorSlot;   /* 0x04 */
    u8 reserved05[0x0B];
    Vector4 startPoint;   /* 0x10: first end of the blend of battleSlotBlendPoint */
    Vector4 endPoint;     /* 0x20: second end of the blend */
    u8 useMatrixFlag;     /* 0x30: nonzero transforms the blend by the matrix */
    u8 reserved31[0x0F];
    Matrix4 matrix;       /* 0x40 */
    s32 shotFlags;        /* 0x80 */
    f32 blendFactor[4];   /* 0x84: indexed by the caller's index in battleSlotBlendPoint */
    f32 keptRoll;         /* 0x94: written by camShotSetRoll unless commandFlags bit 0x2 is set */
    f32 lastRoll;         /* 0x98: written by camShotSetRoll */
    f32 reserved9C;
    Vector4 vectors[4];   /* 0xA0: indexed by the caller's index in battleSlotBlendPoint */
    f32 scale;            /* 0xE0 */
    u8 moveKind;          /* 0xE4 */
    u8 moveFrames;        /* 0xE5: 0..255 frames (original passed it through u8 params) */
    CamShotChannelFn commandCallback; /* cameraPositionSet or cameraOrbitSet */
    s32 fitFlags;         /* shotFlags & 0x603C, written by camShotBegin */
} CamShotState;

extern CamShotState x3_gCamShotState;

/* The battle mode block (battleMode.c defines it): the mode, the two actor slots of the shot, the camera phase bytes
 * and the suspend byte. */
typedef struct BattleModeBlock {
    s8 battleMode;
    s8 firstActorSlot;
    s8 secondActorSlot;
    s8 nextSyncMode; /* the camera phase */
    s8 syncMode;
    s8 suspended;
    u8 reserved06[10];
} BattleModeBlock;

extern BattleModeBlock x3_gBattleModeActors;

/* The battle camera record (battleMode.c keeps one, 0xA0 bytes, and hands it out through battleGetRecord). Phase 3 (the
 * pair view) and phase 4 (the closing view) read it differently, so the end of it is a union. The first 0x24 bytes are
 * the camera source block that cameraSourcesCopyFromObject reads: the position, the angles and the field of view. */
typedef struct BattleCameraRecord {
    Vector4 position; /* 0x00: the closing view keeps its floor limit in y */
    Vector4 angles;   /* 0x10: its w is the distance of the closing view */
    f32 fov;          /* 0x20: set to 0.6981312 at reset, the closing view reads it as its radius */
    s32 lookAtActorSlot;
    s32 cameraActorSlot;
    f32 radiusBase; /* 0x2C */
    Vector4 endAngles;   /* 0x30: the closing view calls it the end of the orbit */
    Vector4 startAngles; /* 0x40: the closing view keeps the last position there */
    union {
        struct {
            s32 transitionStep; /* 0x50 */
            s32 started;        /* 0x54 */
        };
        struct {
            s16 ringSlotCount; /* 0x50 */
            s16 ringSlotIndex; /* 0x52 */
            s16 ringStage;     /* 0x54 */
            s16 ringMode;      /* 0x56 */
        };
    };
    u8 reserved58[0x08];
} BattleCameraRecord;

void x3_battleCameraSetPhase(s32 nextBattlePhase);
void x3_battleSetActorSlots(s8 firstActorSlot, s8 secondActorSlot);
void *x3_battleGetRecord(void);
void x3_camShotSubmitRandom(CamShotEntry *const *shotList, s32 actorSlotA, s32 actorSlotB);

#endif /* INCLUDE_MAIN_BATTLECAMSHOTSHARED_H */
