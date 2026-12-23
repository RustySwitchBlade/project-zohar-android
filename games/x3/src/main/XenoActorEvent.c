#include "common.h"
#include "quadword.h"
#include "main/xenoActor.h"
#include "main/assert_fail.h"
#include "main/xgl_2.h"
#include "main/xgl_cd.h"
#include "main/xgl_render.h"
#include "main/TiMotionSolver.h"
#include "main/XenoActorEvent.h"
#include "main/sv_get_image_item.h"
#include "main/xglCdReadRing.h"
#include "x3_memory.h"
#include "main/cameraShared.h"
#include "main/filter.h"

/* The cluster interpreter of the event player.
 *
 * Port: the original reached the event descriptor through a different view of fixed offsets in almost every function,
 * and the actors through views that reached their members across fixed padding. Here the descriptor is the structure
 * of XenoActorEvent.h, defined at the end of this file, and the actors are XenoActor with their named members. The
 * records of a cluster are file data and are read through the record structures of the header. The four cluster
 * buffers of the read ring, which the original kept at the fixed addresses 0x980000 to 0xA40000, are one static area
 * of this file (x3_xevReadArea). */

/* The header of a model pack (.pxy) as far as the matrix tables go: the offset of its sub-pack. */
typedef struct XenoCdRsrcHeader {
    u8 unmodeled_00[0xD0];
    s32 subPackOffset; /* +0xD0 */
} XenoCdRsrcHeader;

/* The sub-pack of a model pack: its matrices. */
typedef struct XenoSubPack {
    u8 unmodeled_00[0x60];
    s32 matrixCount; /* +0x60 */
    u8 unmodeled_64[0x4];
    s32 matrixOffset; /* +0x68 */
} XenoSubPack;

void x3_pxyUnscrambleHeader(void *header);
XenoMatrix *x3_XenoActorAllocMatrixBlock(s32 count);

/* When the matrix table of source index is empty, allocates it and copies the matrices of the actor's sub-pack into
 * it. */
void x3_xenoActorMatrixTableLoad(XenoActor *actor, s32 index) {
    XenoCdRsrcHeader *rsrcHeader;
    XenoSubPack *subPack;
    u8 *matrixSource;
    s32 i;

    if (actor == 0) {
        return;
    }
    rsrcHeader = (XenoCdRsrcHeader *)actor->rsrc[XAct_Rsrc_MDL];
    if (rsrcHeader == 0) {
        return;
    }
    x3_pxyUnscrambleHeader(rsrcHeader);
    if (x3_gXevDesc.matrixTable[index] != 0) {
        return;
    }
    if (rsrcHeader->subPackOffset == 0) {
        return;
    }
    subPack = (XenoSubPack *)((u8 *)rsrcHeader + rsrcHeader->subPackOffset);
    x3_pxyUnscrambleHeader(subPack);
    matrixSource = (u8 *)subPack + subPack->matrixOffset;
    x3_gXevDesc.matrixTable[index] = x3_XenoActorAllocMatrixBlock(subPack->matrixCount);
    for (i = 0; i < subPack->matrixCount; i++) {
        QuadwordCopyMatrix(x3_gXevDesc.matrixTable[index] + i, matrixSource + i * sizeof(XenoMatrix));
    }
}

/* Stores the matrices of the matrix table of source index back into the actor's sub-pack (the reverse of
 * xenoActorMatrixTableLoad). */
void x3_xenoActorMatrixTableStore(XenoActor *actor, s32 index) {
    XenoCdRsrcHeader *rsrcHeader;
    XenoSubPack *subPack;
    u8 *matrixDest;
    s32 i;

    if (actor == 0) {
        return;
    }
    rsrcHeader = (XenoCdRsrcHeader *)actor->rsrc[XAct_Rsrc_MDL];
    if (rsrcHeader == 0) {
        return;
    }
    if (x3_gXevDesc.matrixTable[index] == 0) {
        return;
    }
    i = 0;
    subPack = (XenoSubPack *)((u8 *)rsrcHeader + rsrcHeader->subPackOffset);
    matrixDest = (u8 *)subPack + subPack->matrixOffset;
    if (subPack->matrixCount <= 0) {
        return;
    }
    for (; i < subPack->matrixCount; i++) {
        QuadwordCopyMatrix(matrixDest + i * sizeof(XenoMatrix), x3_gXevDesc.matrixTable[index] + i);
    }
}

/* Returns the registered actor whose character record has the lookup id id, or whose set record of kind 1 has it, or
 * 0 when none matches. */
XenoActor *x3_xenoCdActorSlotFind(s32 id) {
    u32 i;
    XenoActor *actor;
    const XevCharacterRecord *characterRecord;
    const XevSetRecord *setRecord;

    if (id < 0) {
        return 0;
    }
    i = 0;
    while (i < x3_gXevDesc.actorCount) {
        actor = x3_gXevDesc.actors[i];
        characterRecord = (const XevCharacterRecord *)actor->xstEntry;
        setRecord = (const XevSetRecord *)actor->xstEntryKey;
        if (characterRecord != 0) {
            if (characterRecord->lookupId == id) {
                return actor;
            }
        } else if (setRecord != 0 && setRecord->lookupKind == 1 && setRecord->lookupId == id) {
            return actor;
        }
        i++;
    }
    return 0;
}

void x3_pxySetSyncMode(s32 syncMode);
void x3_pxySetFieldMode(s32 enabled);
s32 x3_xevFrameStatusLowBitSet(void);

/* Enables header scanning only when frame status bit 0x1 is clear, then sets sync mode 2. */
void x3_xenoActorEventSetSyncMode(void) {
    if (x3_xevFrameStatusLowBitSet() != 0) {
        x3_pxySetFieldMode(0);
    } else {
        x3_pxySetFieldMode(1);
    }
    x3_pxySetSyncMode(2);
}

void x3_tiVu0LoadIdentityMatrix(void);
void x3_xglCurMulTranslate(float *translation);
void x3_xglCurMulRotateX(float angle);
void x3_xglCurMulRotateY(float angle);
void x3_xglCurMulRotateZ(float angle);
void x3_xglCurMulScaleXYZ(const float scale[3]);
void x3_xglCurMatrixGet(Matrix4 matrix);

/* The translate, rotate and scale of one node placement. */
typedef struct XenoPlacementRecord {
    float translate[3];
    float rotate[3];
    float scale[3];
} XenoPlacementRecord;

/* One matrix of a sub-pack: 15 floats and a flag word in the place of the last one. */
typedef struct XenoMatrixSlot {
    float matrix[15];
    u32 flags;
} XenoMatrixSlot;

/* Sets the flagged matrices of the actor's sub-pack from the node placements of its set record: each placement's
 * translate, rotate and scale is applied to the current matrix and stored. */
void x3_xenoActorSubPackApplyPlacements(XenoActor *actor, const XevSetRecord *placement, s32 frameIndex) {
    XenoCdRsrcHeader *rsrcHeader;
    XenoSubPack *subPack;
    XenoMatrixSlot *matrices;
    XenoPlacementRecord record;
    u8 *cursor;
    u32 i;

    rsrcHeader = (XenoCdRsrcHeader *)actor->rsrc[XAct_Rsrc_MDL];
    if (placement->placementCount == 0) {
        return;
    }
    x3_pxyUnscrambleHeader(rsrcHeader);
    subPack = (XenoSubPack *)((u8 *)rsrcHeader + rsrcHeader->subPackOffset);
    x3_pxyUnscrambleHeader(subPack);
    if (placement->placementCount != (u32)subPack->matrixCount) {
        return;
    }
    matrices = (XenoMatrixSlot *)((u8 *)subPack + subPack->matrixOffset);
    cursor = (u8 *)placement + placement->placementOffset;
    for (i = 0; i < placement->placementCount; i++) {
        x3_tiMotionReadAnimatedValues(record.translate, &cursor, frameIndex, 9);
        if (record.translate[0] > -99999.0f) {
            x3_tiVu0LoadIdentityMatrix();
            if (record.translate[0] != 0.0f || record.translate[1] != 0.0f || record.translate[2] != 0.0f) {
                x3_xglCurMulTranslate(record.translate);
            }
            if (record.rotate[2] != 0.0f) {
                x3_xglCurMulRotateZ(record.rotate[2]);
            }
            if (record.rotate[1] != 0.0f) {
                x3_xglCurMulRotateY(record.rotate[1]);
            }
            if (record.rotate[0] != 0.0f) {
                x3_xglCurMulRotateX(record.rotate[0]);
            }
            x3_xglCurMulScaleXYZ(record.scale);
            x3_xglCurMatrixGet((float (*)[4]) & matrices[i]);
            matrices[i].flags |= 1;
        }
    }
}

void x3_xglMatrixStackUnit(void);
void x3_xglMatrixStackFrustum(float left, float right, float bottom, float top, float nearPlane, float farPlane);
void x3_xglMatrixStackSave(Matrix4 matrix);
void x3_xglCurMatrixSet(Matrix4 matrix);
void x3_xglCurApplyVector(float *destination, float *source);
struct XglCamera *x3_xglStudioSelectGetActiveCamera(int studio_index);

/* Projects the point worldPoint through the active camera's frustum and returns its depth, 0 when it is behind the
 * camera. The frustum bounds are the third column of the camera volume's frustum rows, the depth scale and offset the
 * third components of the screen scale and offset. */
s32 x3_xenoActorEventDepthOfPoint(const float worldPoint[4]) {
    struct XglCamera *camera;
    float vector[4];
    float saved[4][4];
    s32 depth;

    camera = x3_xglStudioSelectGetActiveCamera(0);
    x3_xglMatrixStackUnit();
    x3_xglMatrixStackFrustum(camera->volume[0].frustum[0][2], camera->volume[0].frustum[1][2],
                             camera->volume[0].frustum[2][2], camera->volume[0].frustum[3][2],
                             camera->screen.clipRange.vector.x, camera->screen.clipRange.vector.y);
    x3_xglMatrixStackSave(saved);
    memcpy(vector, worldPoint, sizeof(vector));
    x3_xglCurMatrixSet(saved);
    x3_xglCurApplyVector(vector, vector);
    depth = 0;
    if (vector[2] < 0.0f) {
        depth = 0;
    } else {
        depth = (s32)zgs_console_to_uint(zgs_console_div(vector[2], vector[3]) * camera->screen.screenScale.z +
                                         camera->screen.screenOffset.z);
    }
    return depth;
}

/* Returns base advanced by displacementBytes, as a byte pointer. */
u8 *x3_xenoActorEventAddOffset(const void *base, s32 displacementBytes) {
    return (u8 *)base + displacementBytes;
}

void x3_tiWindApplySetEntries(void *collisionSet, s32 time);

/* Wind pass: runs tiWindApplySetEntries for every wind record of the current cluster, with the frame within the
 * cluster. */
void x3_xevApplyWind(void) {
    u32 windCount;
    u32 windIndex;
    u32 visitedCount;
    u8 *windRecord;

    visitedCount = 0;
    if (x3_gXevDesc.cluster->windCount != 0) {
        do {
            windIndex = visitedCount;
            visitedCount += 1;
            windRecord = x3_eventRecordAt144(x3_gXevDesc.cluster, windIndex);
            x3_tiWindApplySetEntries(windRecord, x3_gXevDesc.clusterFrame);
            windCount = x3_gXevDesc.cluster->windCount;
        } while (visitedCount < windCount);
    }
}

void x3_tiGlobalCollBuildTables(unsigned char *collisionSet, int sampleMode);

/* Collision pass: clears the collision tables, then runs tiGlobalCollBuildTables for every collision record of the
 * current cluster (assert on a missing record). */
void x3_xevApplyCollision(void) {
    u32 index;
    u8 *collisionRecord;

    x3_tiGlobalCollBuildTables(0, 0);
    for (index = 0; index < x3_gXevDesc.cluster->collisionCount; index++) {
        collisionRecord = x3_xenoActorEntryAt336(x3_gXevDesc.cluster, index);
        if (collisionRecord == 0) {
            x3_assertFailed("pColl", "XenoActorEvent.euc.c", 533);
        }
        x3_tiGlobalCollBuildTables(collisionRecord, x3_gXevDesc.clusterFrame);
    }
}

/* The send parameters of the cross fade a screen-filter record of kind 0x2E starts. */
static s32 sSlotCommandWords[2];
/* The slot functions of filter.c (no shared header declares them yet). The fixed record setter takes the slot payload
 * record of filter.c, a const SlotPayload *. */

/* The fixed part of a screen-filter record (EPEF, 0xD4 bytes): its entries, their kinds and the offsets of their
 * values from the start of the record. */
typedef struct XevFilterRecord {
    char tag[4];         /* +0x00 */
    u8 unk_04[8];        /* +0x04 */
    u32 entryCount;      /* +0x0C */
    s32 entryKind[16];   /* +0x10 */
    s32 entryOffset[16]; /* +0x50 */
    s32 variableSize;    /* +0x90 */
    u8 unk_94[0x40];     /* +0x94 */
} XevFilterRecord;

_Static_assert(sizeof(XevFilterRecord) == 0xD4, "the screen-filter record keeps its file size");

typedef struct XenoStreamRecord8 {
    f32 field0;
    f32 field4;
    f32 field8;
    f32 fieldC;
    f32 field10;
    f32 field14;
    f32 field18;
    f32 field1C;
} XenoStreamRecord8;

typedef struct XenoPackedRecord8 {
    s32 field0;
    s32 field4;
    s32 field8;
    s32 fieldC;
    s32 field10;
    s32 field14;
    s32 field18;
    s32 field1C;
} XenoPackedRecord8;

typedef struct XenoStreamRecord5 {
    f32 field0;
    f32 field4;
    f32 field8;
    f32 fieldC;
    f32 field10;
} XenoStreamRecord5;

typedef struct XenoPackedRecord5 {
    s32 field0;
    s32 field4;
    s32 field8;
    s32 fieldC;
    s32 field10;
} XenoPackedRecord5;

typedef struct XenoPackedRecord6 {
    s32 field0;
    s32 field4;
    s32 field8;
    s32 fieldC;
    s32 field10;
    s32 field14;
} XenoPackedRecord6;

typedef struct XenoStreamRecord3 {
    f32 field0;
    f32 field4;
    f32 field8;
} XenoStreamRecord3;

typedef struct XenoPackedRecord3 {
    s32 field0;
    s32 field4;
    s32 field8;
} XenoPackedRecord3;

typedef struct XenoPackedRecord4 {
    s32 field0;
    s32 field4;
    s32 field8;
    s32 fieldC;
} XenoPackedRecord4;

typedef struct XenoFloatPair2 {
    f32 field0;
    f32 field4;
} XenoFloatPair2;

typedef union XenoFloatBits {
    f32 f;
    s32 s;
} XenoFloatBits;

const char x3_gAssertElemHeaderName[24] = "pElemHeader";

/* Sends the words of a filter record to a filter slot. A slot takes a send block of 15 words, and the original passed
 * its shorter record, so the slot also kept the words that followed it on the stack (ORIGINAL_DEFECTS B4). The port
 * sends zeros after the record. */
static s32 xevFilterSend(s32 slotIndex, s32 filterNumber, const void *record, size_t recordBytes) {
    s32 sendWords[15] = {0};

    memcpy(sendWords, record, recordBytes);
    return x3_slotSetupMode0(slotIndex, filterNumber, sendWords);
}

/* Screen-filter pass: for every filter record of the current cluster, reads each animated entry at the frame within
 * the cluster and sends it to the filter slot entryIndex + 0xA0 (or to the fixed-record or cross-fade setters);
 * enableSlots == 1 enables all filter slots, else they are paused. Assert when a record is missing. */
void x3_xevApplyScreenFilters(s32 enableSlots) {
    XenoStreamRecord8 kind0Record;
    XenoPackedRecord8 kind0Payload;
    XenoStreamRecord5 kind1Record;
    XenoPackedRecord6 kind1Payload;
    XenoStreamRecord3 kind2Record;
    XenoPackedRecord3 kind2Payload;
    XenoStreamRecord3 kind3Record;
    XenoPackedRecord4 kind3Payload;
    XenoStreamRecord5 kind4Record;
    XenoPackedRecord5 kind4Payload;
    XenoStreamRecord5 kind6Record;
    XenoPackedRecord5 kind6Payload;
    f32 kind6Point[4];
    XenoStreamRecord3 kind7Record;
    XenoPackedRecord4 kind7Payload;
    XenoFloatPair2 kind5Pair;
    u8 *kind0Cursor;
    u8 *kind1Cursor;
    u8 *kind2Cursor;
    u8 *kind3Cursor;
    u8 *kind4Cursor;
    u8 *kind6Cursor;
    u8 *kind7Cursor;
    u8 *kind5Cursor;
    XevFilterRecord *actorBlock;
    s32 actorIndex;
    s32 entryIndex;
    s32 commandWord;
    XenoFloatBits floatBits;

    x3_slotReleaseAllPools();
    actorIndex = 0;
    while ((u32)actorIndex < x3_gXevDesc.cluster->filterCount) {
        actorBlock = (XevFilterRecord *)x3_actorRecordsEnd(x3_gXevDesc.cluster, (u32)actorIndex);
        if (actorBlock == 0) {
            x3_assertFailed(x3_gAssertElemHeaderName, "XenoActorEvent.euc.c", 0x229);
        }
        entryIndex = 0;
        while ((u32)entryIndex < actorBlock->entryCount) {
            switch (actorBlock->entryKind[entryIndex] - 0x29) {
            case 0:
                kind0Cursor = x3_xenoActorEventAddOffset(actorBlock, actorBlock->entryOffset[entryIndex]);
                x3_tiMotionReadAnimatedValues(&kind0Record.field0, &kind0Cursor, x3_gXevDesc.clusterFrame, 8);
                kind0Payload.field0 = (s32)kind0Record.field0;
                kind0Payload.field4 = (s32)kind0Record.field4;
                kind0Payload.field8 = (s32)kind0Record.field8;
                kind0Payload.fieldC = (s32)kind0Record.fieldC;
                kind0Payload.field10 = (s32)kind0Record.field10;
                kind0Payload.field14 = (s32)kind0Record.field14;
                kind0Payload.field18 = (s32)kind0Record.field18;
                kind0Payload.field1C = (s32)kind0Record.field1C;
                xevFilterSend(entryIndex + 0xA0, 4, &kind0Payload, sizeof(kind0Payload));
                break;
            case 1:
                kind1Cursor = x3_xenoActorEventAddOffset(actorBlock, actorBlock->entryOffset[entryIndex]);
                x3_tiMotionReadAnimatedValues(&kind1Record.field0, &kind1Cursor, x3_gXevDesc.clusterFrame, 5);
                kind1Payload.field14 = 0x80;
                kind1Payload.field8 = (s32)(kind1Record.field0 * 255.0f);
                kind1Payload.fieldC = (s32)(kind1Record.field4 * 255.0f);
                kind1Payload.field0 = (s32)(kind1Record.fieldC * 255.0f) - 0x80;
                kind1Payload.field4 = (s32)(kind1Record.field10 * 255.0f) - 0x80;
                kind1Payload.field10 = (s32)(kind1Record.field8 * 255.0f);
                x3_slotFixedRecordSetPayload((const SlotPayload *)&kind1Payload);
                break;
            case 2:
                kind2Cursor = x3_xenoActorEventAddOffset(actorBlock, actorBlock->entryOffset[entryIndex]);
                x3_tiMotionReadAnimatedValues(&kind2Record.field0, &kind2Cursor, x3_gXevDesc.clusterFrame, 3);
                kind2Payload.field0 = (s32)kind2Record.field0;
                kind2Payload.field4 = (s32)kind2Record.field4;
                kind2Payload.field8 = (s32)kind2Record.field8;
                xevFilterSend(entryIndex + 0xA0, 0x1E, &kind2Payload, sizeof(kind2Payload));
                break;
            case 3:
                kind3Cursor = x3_xenoActorEventAddOffset(actorBlock, actorBlock->entryOffset[entryIndex]);
                x3_tiMotionReadAnimatedValues(&kind3Record.field0, &kind3Cursor, x3_gXevDesc.clusterFrame, 3);
                kind3Payload.fieldC = 0;
                kind3Payload.field0 = (s32)kind3Record.field0;
                kind4Record.field0 = 0.0f;
                kind3Payload.field4 = (s32)(kind3Record.field4 * 255.0f);
                kind3Payload.field8 = (s32)(kind3Record.field8 * 255.0f);
                xevFilterSend(entryIndex + 0xA0, 9, &kind3Payload, sizeof(kind3Payload));
                break;
            case 4:
                kind4Cursor = x3_xenoActorEventAddOffset(actorBlock, actorBlock->entryOffset[entryIndex]);
                x3_tiMotionReadAnimatedValues(&kind4Record.field0, &kind4Cursor, x3_gXevDesc.clusterFrame, 5);
                kind4Payload.field0 = (s32)kind4Record.field0;
                kind4Payload.fieldC = (s32)kind4Record.fieldC;
                kind4Payload.field4 = (s32)(kind4Record.field4 * 255.0f);
                kind4Payload.field8 = (s32)(kind4Record.field8 * 255.0f);
                kind4Payload.field10 = (s32)kind4Record.field10;
                xevFilterSend(entryIndex + 0xA0, 9, &kind4Payload, sizeof(kind4Payload));
                break;
            case 6:
                kind6Cursor = x3_xenoActorEventAddOffset(actorBlock, actorBlock->entryOffset[entryIndex]);
                memset(kind6Point, 0, sizeof(kind6Point));
                kind6Point[3] = 1.0f;
                x3_tiMotionReadAnimatedValues(&kind6Record.field0, &kind6Cursor, x3_gXevDesc.clusterFrame, 5);
                kind6Point[2] = -kind6Record.fieldC;
                kind6Payload.field0 = x3_xenoActorEventDepthOfPoint(kind6Point);
                kind6Payload.field4 = zgs_console_to_uint(kind6Record.field0);
                kind6Payload.field8 = zgs_console_to_uint(kind6Record.field8 * 128.0f);
                kind6Payload.fieldC = zgs_console_to_uint(kind6Record.field10);
                kind6Payload.field10 = zgs_console_to_uint(kind6Record.field4);
                xevFilterSend(entryIndex + 0xA0, 0x21, &kind6Payload, sizeof(kind6Payload));
                break;
            case 7:
                kind7Cursor = x3_xenoActorEventAddOffset(actorBlock, actorBlock->entryOffset[entryIndex]);
                x3_tiMotionReadAnimatedValues(&kind7Record.field0, &kind7Cursor, x3_gXevDesc.clusterFrame, 3);
                kind7Payload.field0 = 0xFFFFFF;
                kind7Payload.field4 = zgs_console_to_uint(kind7Record.field0);
                kind7Payload.field8 = zgs_console_to_uint(kind7Record.field8 * 128.0f);
                kind7Payload.fieldC = 0;
                floatBits.s = zgs_console_to_uint(kind7Record.field4);
                kind5Pair.field0 = floatBits.f;
                xevFilterSend(entryIndex + 0xA0, 0x21, &kind7Payload, sizeof(kind7Payload));
                break;
            case 5:
                kind5Cursor = x3_xenoActorEventAddOffset(actorBlock, actorBlock->entryOffset[entryIndex]);
                x3_tiMotionReadAnimatedValues(&kind5Pair.field0, &kind5Cursor, x3_gXevDesc.clusterFrame, 2);
                if (0.9999f <= kind5Pair.field0) {
                    commandWord = (s32)kind5Pair.field4;
                    sSlotCommandWords[0] = commandWord;
                    sSlotCommandWords[1] = 1;
                    x3_filterCrossFadeStart(sSlotCommandWords);
                }
                break;
            }
            entryIndex += 1;
        }
        actorIndex += 1;
    }
    if (enableSlots != 1) {
        x3_slotSetAllPaused(0);
        return;
    }
    x3_slotSetAllPaused(1);
}

static void x3_xevStepCutReset(void);

/* Opens the event path: strips its extension, keeps the bare name in buffer C, builds evt\<name>.xev in buffer A and
 * evt\<name>.xep in buffer B, then resets the read position, the frame counters and the ring indexes and marks the
 * sizes of the pack as unknown. */
void x3_xenoActorEventOpenFile(const char *path) {
    char *eventFileName;
    char *charCursor;
    s32 pathLength;

    eventFileName = x3_gXevDesc.pathXev;
    charCursor = x3_gXevDesc.name;
    strcpy(charCursor, path);
    while (*charCursor != '.' && *charCursor != 0) {
        charCursor++;
    }
    if (*charCursor == '.') {
        *charCursor = 0;
    }
    sprintf(eventFileName, "evt\\%s", path);
    charCursor = eventFileName;
    while (*charCursor != '.' && *charCursor != 0) {
        charCursor++;
    }
    if (*charCursor == '.') {
        *charCursor = 0;
    }
    strcat(eventFileName, ".xev");
    pathLength = strlen(eventFileName);
    x3_gXevDesc.state = 1;
    x3_gXevDesc.readOffset = 0;
    x3_gXevDesc.clusterFrame = 0;
    x3_gXevDesc.globalFrame = 0;
    x3_gXevDesc.ringReadIndex = 0;
    x3_gXevDesc.ringEntryIndex = 0;
    memset(x3_gXevDesc.pathXep, 0, sizeof(x3_gXevDesc.pathXep));
    strcpy(x3_gXevDesc.pathXep, x3_gXevDesc.pathXev);
    x3_gXevDesc.pathXep[pathLength - 1] = 'p';
    x3_gXevDesc.packFileSize = -1;
    x3_gXevDesc.packPayloadSize = -1;
    x3_xevStepCutReset();
}

/* Returns buffer A, the path of the event file, which xenoActorPlayBufferedAdx (xenoActorAdxSound.c) passes to
 * xenoActorPlayAdxSound. */
char *x3_xenoActorEventGetBufferA(void) {
    return x3_gXevDesc.pathXev;
}

/* Returns buffer B, the path of the resource pack. */
char *x3_xenoActorEventGetBufferB(void) {
    return x3_gXevDesc.pathXep;
}

/* Returns buffer C, the bare event name. */
char *x3_xenoActorEventGetBufferC(void) {
    return x3_gXevDesc.name;
}

s32 x3_xglCdServiceIfPending(void);

/* When the cluster buffers are set, reads the 0x1800-byte header of the event file into the descriptor and points
 * the cut list and the header pointer at it. */
void x3_xenoActorEventPrefetchBlock(void) {
    if (x3_gXevDesc.ringEntry[0] != 0) {
        while (x3_xglCdServiceIfPending() != 0) {
        }
        x3_xglCdReadFilePart(x3_gXevDesc.pathXev, &x3_gXevDesc.header, CD_READ_SYNC, x3_xglCdRingReadNoNotify, 0,
                             sizeof(x3_gXevDesc.header));
        while (x3_xglCdServiceIfPending() != 0) {
        }
        x3_gXevDesc.cutCount = &x3_gXevDesc.header.cutCount;
        x3_gXevDesc.cutFrames = x3_gXevDesc.header.cutFrames;
        x3_gXevDesc.eventHeader = &x3_gXevDesc.header;
    }
}

/* Returns the cached size of the resource pack. A negative cache means it is not known yet, so xglCdGetFileSize
 * fills it in. */
s32 x3_xglCdGetCachedFileSize(void) {
    s32 cachedSize;

    cachedSize = x3_gXevDesc.packFileSize;
    if (cachedSize < 0) {
        cachedSize = x3_xglCdGetFileSize(x3_gXevDesc.pathXep);
        x3_gXevDesc.packFileSize = cachedSize;
    }
    return cachedSize;
}

#define XGL_CD_SECTOR_SIZE 0x800

/* Returns the cached size of the resource pack rounded up to whole sectors of XGL_CD_SECTOR_SIZE bytes. */
s32 x3_xglCdGetSectorAlignedFileSize(void) {
    return (x3_xglCdGetCachedFileSize() + (XGL_CD_SECTOR_SIZE - 1)) & ~(XGL_CD_SECTOR_SIZE - 1);
}

/* Returns the payload size of the resource pack (word 1 of the pack, -1 before it is read), which the resource loader
 * copies into the payload counter of the descriptor. */
s32 x3_xenoActorEventGetStatus45C(void) {
    return x3_gXevDesc.packPayloadSize;
}

u8 *x3_xevResourceIndexResolve(u8 *request, const XevResourceList *list);
u8 *x3_xevResourceListLoad(u8 *request, const XevResourceList *list);

/* Picks the resource list loader by the mode word: xevResourceIndexResolve (the pack resolver) when only mode bit 0x1
 * is set, xevResourceListLoad (loose files) when bit 0x20 is set or bit 0x1 is clear. */
u8 *x3_xenoActorEventReadDispatch(u8 *request) {
    if (x3_xevModeLooseFiles() != 0) {
        request = x3_xevResourceListLoad(request, &x3_gXevDesc.eventHeader->list);
    } else if (x3_xevModeIsGame() != 0) {
        request = x3_xevResourceIndexResolve(request, &x3_gXevDesc.eventHeader->list);
    } else {
        request = x3_xevResourceListLoad(request, &x3_gXevDesc.eventHeader->list);
    }
    return request;
}

/* Reads the first 0x800 bytes of the first cluster into the buffer of the read index, makes the buffer of the entry
 * index the current cluster, then reads the whole cluster and moves the read offset past it. */
void x3_xenoActorEventReadNextChunk(void) {
    XevCluster *currentEntry;
    XevCluster *readBuffer;
    s32 dataSize;

    x3_gXevDesc.readOffset += sizeof(XevHeader);
    x3_xglCdReadFilePart(x3_gXevDesc.pathXev, x3_gXevDesc.ringEntry[x3_gXevDesc.ringReadIndex], CD_READ_SYNC,
                         x3_xglCdRingReadNoNotify, x3_gXevDesc.readOffset, 0x800);
    while (x3_xglCdServiceIfPending() != 0) {
    }
    currentEntry = x3_gXevDesc.ringEntry[x3_gXevDesc.ringEntryIndex];
    readBuffer = x3_gXevDesc.ringEntry[x3_gXevDesc.ringReadIndex];
    dataSize = currentEntry->dataSize;
    x3_gXevDesc.cluster = currentEntry;
    x3_xglCdReadFilePart(x3_gXevDesc.pathXev, readBuffer, CD_READ_SYNC, x3_xglCdRingReadNoNotify,
                         x3_gXevDesc.readOffset, dataSize + sizeof(XevCluster));
    x3_gXevDesc.readOffset += x3_gXevDesc.cluster->dataSize + sizeof(XevCluster);
    while (x3_xglCdServiceIfPending() != 0) {
    }
}

void x3_xglEulerFromRotation(Vector4 *euler, Vector4 *rotation);

/* Sets the camera travel position, rotation and field of view from each camera record of the current cluster (fixed
 * clip range). */
void x3_xenoActorEventApplyCamera(XglCamera *camera) {
    Vector4 rotation;
    float values[6];
    u8 *recordCursor;
    u32 i;
    u8 *cameraRecord;

    for (i = 0; i < x3_gXevDesc.cluster->cameraCount; i++) {
        cameraRecord = x3_tiSlotTableEnd(x3_gXevDesc.cluster, x3_gXevDesc.clusterFrame, i);
        if (cameraRecord == 0) {
            x3_assertFailed("pElemCamera", "XenoActorEvent.euc.c", 1048);
        }
        recordCursor = cameraRecord + 32;
        x3_tiMotionReadAnimatedValues(values, &recordCursor, x3_gXevDesc.clusterFrame, 6);
        camera->travel.position.x = values[0];
        camera->travel.position.y = values[1];
        camera->travel.position.z = values[2];
        rotation.x = values[3];
        rotation.y = values[4];
        rotation.z = values[5];
        x3_xglEulerFromRotation(&camera->travel.rotation, &rotation);
        x3_tiMotionReadAnimatedValues(values, &recordCursor, x3_gXevDesc.clusterFrame, 1);
        camera->screen.clipRange.vector.x = 0.08f;
        camera->screen.clipRange.vector.y = 15000.0f;
        camera->travel.fov = values[0];
    }
}

const char x3_gAssertPRgName[8] = "pRg";

/* Applies the render global records (36 values each) of the current cluster: camera clip range, two frame status
 * flags (texture drop, model flag) and the gifState filter timings. */
void x3_xevApplyRenderGlobals(XglCamera *camera) {
    float values[36];
    u8 *recordCursor;
    u8 *cameraRecord;
    u32 i;

    for (i = 0; i < x3_gXevDesc.cluster->renderGlobalCount; i++) {
        cameraRecord = x3_xenoActorEntryAt96(x3_gXevDesc.cluster, i);
        if (cameraRecord == 0) {
            x3_assertFailed(x3_gAssertPRgName, "XenoActorEvent.euc.c", 1088);
        }
        recordCursor = cameraRecord + 96;
        x3_tiMotionReadAnimatedValues(values, &recordCursor, x3_gXevDesc.clusterFrame, 36);
        camera->screen.clipRange.vector.x = values[0];
        camera->screen.clipRange.vector.y = values[1];
        if (0.9999899864f <= values[2]) {
            x3_gXevDesc.frameStatus |= 8;
        }
        if (values[3] < 9.999999747e-06f) {
            x3_gXevDesc.frameStatus |= 0x10;
        }
        x3_gifStateSetTimings((s32)values[4], (s32)(values[5] * 128.0f), (s32)values[6]);
    }
}

void x3_xenoActorLightLoadPrimaryFrame(u8 *entry, s32 frame);
void x3_xenoActorLightLoadElement(s32 index, void *entry, const void *elementRecord, s32 frame);
void x3_xglLightPrepare(XglLightSet *light);
void x3_pxyModelRenderStateLoadLight(const void *lightSet);
void x3_xenoActorLightFlagsClear(void);
s32 x3_xenoActorLightFlagIsSet(void);
u8 *x3_xenoActorLightTableGet(void);

/* The fixed part of a light record (ELGT, 0x118 bytes): its light sub-elements and their offsets from the start of
 * the record. */
typedef struct XevLightRecord {
    u8 unk_00[0x54];
    s32 variableSize;         /* +0x54 */
    u8 unk_58[0x38];          /* +0x58 */
    u32 elementCount;         /* +0x90 */
    u32 elementOffsets[0x21]; /* +0x94 */
} XevLightRecord;

_Static_assert(sizeof(XevLightRecord) == 0x118, "the light record keeps its file size");

/* Clears the light flags, prepares the light table and loads every light of the current cluster (up to 0x21
 * elements per record), then loads the table into the model render state. */
void x3_xenoActorEventSetupLights(void) {
    XevLightRecord *lightRecord;
    u32 i;
    s32 lightIndex;

    x3_xenoActorLightFlagsClear();
    x3_gXevDesc.frameStatus &= ~1;
    x3_xglLightPrepare((XglLightSet *)x3_xenoActorLightTableGet());
    for (i = 0; i < x3_gXevDesc.cluster->lightCount; i++) {
        lightRecord = (XevLightRecord *)x3_xevResourceAt(x3_gXevDesc.cluster, i);
        if (lightRecord == 0) {
            x3_assertFailed("pLight", "XenoActorEvent.euc.c", 1124);
        }
        x3_xenoActorLightLoadPrimaryFrame((u8 *)lightRecord, x3_gXevDesc.clusterFrame);
        for (lightIndex = 0; (u32)lightIndex < lightRecord->elementCount && lightIndex < 0x21; lightIndex++) {
            x3_xenoActorLightLoadElement(lightIndex, lightRecord,
                                         (u8 *)lightRecord + lightRecord->elementOffsets[lightIndex],
                                         x3_gXevDesc.clusterFrame);
        }
    }
    if (x3_xenoActorLightFlagIsSet() != 0) {
        x3_gXevDesc.frameStatus |= 1;
    }
    x3_pxyModelRenderStateLoadLight(x3_xenoActorLightTableGet());
}

/* Hides every registered actor and clears its event fields: the sort offset, its character and set records and the
 * draw flags the event sets. */
void x3_xenoActorSlotEntriesReset(void) {
    u32 i;
    XenoActor *actor;
    s32 flags;

    i = 0;
    if (x3_gXevDesc.actorCount != 0) {
        do {
            actor = x3_gXevDesc.actors[i];
            i++;
            flags = actor->drawFlags;
            actor->unmodeled_0fc = 0;
            flags = flags | 4;
            actor->xstEntry = 0;
            flags = flags & ~8;
            actor->xstEntryKey = 0;
            flags = flags & ~0x10;
            flags = flags & ~0x80000;
            flags = flags & ~0x100000;
            flags = flags & ~0x10000;
            flags = flags & ~1;
            actor->drawFlags = flags;
        } while (i < x3_gXevDesc.actorCount);
    }
}

/* For each set record whose actor index is valid: loads the 9 values of the actor's position, rotation and scale,
 * rebuilds the actor's matrices, sets its flags and, when present, loads the 15 extra values (the first is the
 * alpha). */
void x3_xenoActorEventUpdateSlots(void) {
    float slotValues[9];
    float slotExtraValues[15];
    float slotAlpha;
    u8 *recordCursor;
    XenoActor *slot;
    XevSetRecord *actorSlotRecord;
    u32 i;
    u32 flags;

    for (i = 0; i < x3_gXevDesc.cluster->setCount; i++) {
        actorSlotRecord = x3_xenoActorCountedEntryAt96(x3_gXevDesc.cluster, x3_gXevDesc.clusterFrame, i);
        if (actorSlotRecord != 0) {
            if (actorSlotRecord->actorIndex < x3_gXevDesc.actorCount) {
                slot = x3_gXevDesc.actors[actorSlotRecord->actorIndex];
                recordCursor = (u8 *)actorSlotRecord + sizeof(XevSetRecord);
                x3_tiMotionReadAnimatedValues(slotValues, &recordCursor, x3_gXevDesc.clusterFrame, 9);
                flags = slot->drawFlags;
                slot->position.x = slotValues[0];
                flags &= ~4;
                slot->drawFlags = flags;
                slot->position.y = slotValues[1];
                slot->position.z = slotValues[2];
                slot->rotation.x = slotValues[3];
                slot->rotation.y = slotValues[4];
                slot->rotation.z = slotValues[5];
                slot->scale.x = slotValues[6];
                slot->scale.y = slotValues[7];
                slot->scale.z = slotValues[8];
                x3_xenoActorMatrixTableStore(slot, actorSlotRecord->actorIndex);
                x3_xenoActorSubPackApplyPlacements(slot, actorSlotRecord, x3_gXevDesc.clusterFrame);
                slot->drawFlags |= 0x18;
                slot->drawFlags &= ~0x1000;
                slot->drawFlags &= ~0x10000;
                slot->xstEntryKey = actorSlotRecord;
                if (actorSlotRecord->extraFlag != 0) {
                    recordCursor = (u8 *)actorSlotRecord + actorSlotRecord->extraOffset;
                    x3_tiMotionReadAnimatedValues(slotExtraValues, &recordCursor, x3_gXevDesc.clusterFrame, 15);
                    slotAlpha = slotExtraValues[0];
                    slot->alpha = slotAlpha;
                    if (slotAlpha < 0.999f) {
                        slot->drawFlags |= 0x10000;
                    }
                    if (0.99999f < slotExtraValues[1]) {
                        slot->drawFlags |= 0x1000;
                    }
                }
            }
        }
    }
}

/* Links every character record with a valid actor index to its actor: the actor takes the record as its xst entry
 * and the frame within the cluster as its index, and its flags get bits 0x18. */
void x3_xenoActorEventLinkSlots(void) {
    u32 i;
    XevCharacterRecord *actorTableEntry;
    XenoActor *slot;
    s32 flags;
    s32 slotKey;

    for (i = 0; i < x3_gXevDesc.cluster->characterCount; i++) {
        if (x3_gXevDesc.cluster == 0) {
            x3_assertFailed("sXevDesc.pCluster", "XenoActorEvent.euc.c", 1266);
        }
        actorTableEntry = x3_xenoActorCountedEntryAt128(x3_gXevDesc.cluster, x3_gXevDesc.clusterFrame, i);
        if (actorTableEntry != 0) {
            if (actorTableEntry->actorIndex < x3_gXevDesc.actorCount) {
                slot = x3_gXevDesc.actors[actorTableEntry->actorIndex];
                flags = slot->drawFlags;
                slot->xstEntry = actorTableEntry;
                flags &= ~4;
                slot->drawFlags = flags;
                flags |= 0x18;
                slotKey = x3_gXevDesc.clusterFrame;
                slot->drawFlags = flags;
                slot->xstEntryIndex = slotKey;
            }
        }
    }
}

void x3_XenoActorSetSolverPasses(XenoActor *actor, int value);

/* PORT: the cut index evaluated on the frame that just ran (sampled before x3_xenoActorEventAudioSyncStep
 * advances globalFrame) and whether x3_xevHandleCut hit any cut boundary during the current step. */
static s32 xevEvaluatedCut = -1;
static int xevCutTriggered = 0;

static void x3_xevStepCutReset(void) {
    xevEvaluatedCut = -1;
    xevCutTriggered = 0;
}

void x3_xevStepCutBegin(void) {
    xevCutTriggered = 0;
}

int x3_xevStepCutHit(void) {
    return xevCutTriggered;
}

int x3_xevEvaluatedCut(void) {
    return xevEvaluatedCut;
}

/* Cut handler: for each cut frame equal to the global frame, resets the event effects, then sets 30 solver passes on
 * every actor that a character record poses. */
void x3_xevHandleCut(void) {
    s32 i;
    u32 j;

    for (i = 0; (u32)i < *x3_gXevDesc.cutCount; i++) {
        if ((s32)x3_gXevDesc.cutFrames[i] == x3_gXevDesc.globalFrame) {
            xevCutTriggered = 1;
            x3_xenoActorEventResetEffects();
            for (j = 0; j < x3_gXevDesc.actorCount; j++) {
                if (x3_gXevDesc.actors[j]->xstEntry != 0) {
                    x3_XenoActorSetSolverPasses(x3_gXevDesc.actors[j], 30);
                }
            }
        }
    }
}

/* Advances the two frame counters (both jump by 6 when frame status bit 0x4 is set) unless paused is 1; every 30
 * global frames latches the extra-update counter. */
void x3_xenoActorEventAdvanceFrame(s32 paused) {
    s32 savedCounter;
    s32 savedTick;

    if (paused != 1) {
        savedCounter = x3_gXevDesc.clusterFrame;
        savedTick = x3_gXevDesc.globalFrame;
        x3_gXevDesc.globalFrame = savedTick + 1;
        x3_gXevDesc.clusterFrame = savedCounter + 1;
        if ((x3_gXevDesc.frameStatus & 4) != 0) {
            x3_gXevDesc.clusterFrame = savedCounter + 6;
            x3_gXevDesc.globalFrame = savedTick + 6;
        }
    }
    if ((u32)x3_gXevDesc.globalFrame % 30 == 0) {
        x3_gXevDesc.extraUpdatesLatched = x3_gXevDesc.extraUpdates;
        x3_gXevDesc.extraUpdates = 0;
    }
}

void x3_xglCdServiceSlotRead(void);

/* When the frame within the cluster has passed the cluster's span, moves the ring to its next buffer (finishing a
 * read still in flight into it first), takes back the overshoot from the global frame and makes the buffer the
 * current cluster; sets frame status bit 0x2 once the global frame reaches the end of the event range. */
void x3_xenoActorEventAdvanceRing(void) {
    XevCluster *currentRecord;
    XevHeader *eventHeader;
    XevCluster *nextRecord;
    u32 recordSpan;
    s32 consumedInRecord;
    u32 nextEntryIndex;
    s32 nextGlobalFrame;

    currentRecord = x3_gXevDesc.cluster;
    consumedInRecord = x3_gXevDesc.clusterFrame;
    recordSpan = currentRecord->endFrame - currentRecord->startFrame;
    if (recordSpan < (u32)consumedInRecord) {
        x3_gXevDesc.state++;
        nextGlobalFrame =
            x3_gXevDesc.globalFrame + (currentRecord->endFrame - currentRecord->startFrame - consumedInRecord) + 1;
        nextEntryIndex = x3_gXevDesc.ringEntryIndex + 1;
        x3_gXevDesc.clusterFrame = 0;
        x3_gXevDesc.ringEntryIndex = nextEntryIndex;
        x3_gXevDesc.globalFrame = nextGlobalFrame;
        if (nextEntryIndex >= 4) {
            x3_gXevDesc.ringEntryIndex = 0;
        }
        if (x3_xglCdGetServicePending() != 0) {
            if (x3_gXevDesc.ringEntryIndex == x3_gXevDesc.ringReadIndex) {
                do {
                } while (x3_xglCdServiceIfPending() != 0);
                if (x3_gXevDesc.readStage != 0) {
                    x3_xglCdServiceSlotRead();
                    do {
                    } while (x3_xglCdServiceIfPending() != 0);
                }
            }
        }
        eventHeader = x3_gXevDesc.eventHeader;
        nextRecord = x3_gXevDesc.ringEntry[x3_gXevDesc.ringEntryIndex];
        x3_gXevDesc.cluster = nextRecord;
        if (!((u32)x3_gXevDesc.globalFrame < (u32)(eventHeader->endFrame - eventHeader->firstFrame - 1))) {
            x3_gXevDesc.frameStatus |= 2;
        }
    }
}

s32 x3_soundSlotPositionFrames(s32 soundSlotNumber);
s32 x3_soundSlotStatus(s32 soundSlotNumber);

/* Audio sync and frame advance of one step: compares the position of sound slot 1 with the global frame and sets
 * frame status bit 0x40 (audio ahead) or 0x80 (audio more than 2 frames behind, which holds the frame); otherwise
 * advances the frame counters and the ring and sets frame status bit 0x100. */
void x3_xenoActorEventAudioSyncStep(s32 paused) {
    s32 mayProceed;
    s32 soundSlotValue;
    s32 frameStatusBits;
    s32 slotDrift;

    mayProceed = 1;
    soundSlotValue = x3_soundSlotPositionFrames(1);
    frameStatusBits = x3_gXevDesc.frameStatus;
    if ((frameStatusBits & 4) != 0) {
        x3_gXevDesc.mode &= ~4;
    }
    x3_gXevDesc.frameStatus = frameStatusBits & ~0xC0;
    if ((x3_gXevDesc.mode & 4) != 0) {
        /* PORT: sync only while slot 1 is actively playing (PLAYING=3), not just when != PLAYEND (5),
         * so a failed, stopped, or unopened ADX stream cannot freeze a cutscene permanently. */
        if (x3_soundSlotStatus(1) == 3) {
            slotDrift = soundSlotValue - x3_gXevDesc.globalFrame;
            if (slotDrift != 0) {
                if (slotDrift > 0) {
                    x3_gXevDesc.frameStatus |= 0x40;
                } else if (slotDrift < 0) {
                    if (slotDrift < -2) {
                        x3_gXevDesc.frameStatus |= 0x80;
                        mayProceed = 0;
                    }
                }
            }
        }
    }
    if (mayProceed != 0) {
        x3_xenoActorEventAdvanceFrame(paused);
        x3_xenoActorEventAdvanceRing();
        x3_gXevDesc.frameStatus |= 0x100;
    }
}

void x3_xglStudioMove(void);
void x3_pxySetTranslucentFirstAll(void);
void x3_pxyEnableFlag8(void);
void x3_xglCdPollRead(void);
void x3_xenoActorEventSpawnEffects(s32 paused);
void x3_xenoActorEventEmptyHookB(void);

/* One event frame: when an actor is registered, runs the camera, render global, studio, light, actor, wind,
 * collision, cut, effect, sync mode, screen-filter and read ring steps in order, then the audio sync; finally drops
 * the texture maps or sets model flag 8 by the frame status bits. paused is the pause state of the player. */
void x3_xenoActorEventFrameUpdate(s32 paused) {
    struct XglCamera *camera;

    camera = x3_xglStudioSelectGetActiveCamera(0);
    if (x3_gXevDesc.actorCount == 0) {
        xevEvaluatedCut = -1;
        return;
    }
    x3_gXevDesc.frameStatus = 0;
    x3_xenoActorEventApplyCamera(camera);
    x3_xevApplyRenderGlobals(camera);
    x3_xglStudioMove();
    x3_xenoActorEventSetupLights();
    x3_xenoActorSlotEntriesReset();
    x3_xenoActorEventUpdateSlots();
    x3_xenoActorEventLinkSlots();
    x3_xevApplyWind();
    x3_xevApplyCollision();
    x3_xevHandleCut();
    x3_xenoActorEventSpawnEffects(paused);
    x3_xenoActorEventSetSyncMode();
    x3_xevApplyScreenFilters(paused);
    x3_xglCdServiceSlotRead();
    x3_xglCdPollRead();
    x3_xenoActorEventEmptyHookB();
    xevEvaluatedCut = x3_xevCurrentCut();
    x3_xenoActorEventAudioSyncStep(paused);
    if ((x3_gXevDesc.frameStatus & 8) != 0) {
        x3_pxySetTranslucentFirstAll();
    }
    if ((x3_gXevDesc.frameStatus & 0x10) == 0) {
        x3_pxyEnableFlag8();
    }
}

/* Counts the registered actors that have a hierarchy (the OBJ count of the developer HUD). */
s32 x3_xenoActorEventCountActive(void) {
    u32 i;
    s32 activeCount;

    i = 0;
    activeCount = 0;
    if (x3_gXevDesc.actorCount != 0) {
        do {
            if (x3_gXevDesc.actors[i]->rsrc[XAct_Rsrc_XHR] != 0) {
                activeCount++;
            }
            i++;
        } while (i < x3_gXevDesc.actorCount);
    }
    return activeCount;
}

/* Counts the registered actors without a hierarchy (the MAP count of the developer HUD). */
s32 x3_xenoActorEventCountInactive(void) {
    u32 i;
    s32 activeCount;

    i = 0;
    activeCount = 0;
    if (x3_gXevDesc.actorCount != 0) {
        do {
            if (x3_gXevDesc.actors[i]->rsrc[XAct_Rsrc_XHR] == 0) {
                activeCount++;
            }
            i++;
        } while (i < x3_gXevDesc.actorCount);
    }
    return activeCount;
}

/* Returns the count of effect instances of the resource list (the EFF capacity of the developer HUD). */
s32 x3_xenoActorEventGetEffectCapacity(void) {
    return x3_gXevDesc.loadedBytes;
}

/* Returns the count of set records of the current cluster, 0 when no cluster is set. */
s32 x3_xenoActorEventGetCurrentField38(void) {
    if (!(x3_gXevDesc.cluster != 0)) {
        return 0;
    }
    return x3_gXevDesc.cluster->setCount;
}

/* Returns the count of character records of the current cluster, 0 when no cluster is set. */
s32 x3_xenoActorEventGetCurrentField18(void) {
    if (!(x3_gXevDesc.cluster != 0)) {
        return 0;
    }
    return x3_gXevDesc.cluster->characterCount;
}

/* Returns the count of effect records of the current cluster, 0 when no cluster is set. */
s32 x3_xenoActorEventGetCurrentField30(void) {
    if (!(x3_gXevDesc.cluster != 0)) {
        return 0;
    }
    return x3_gXevDesc.cluster->effectCount;
}

/* Returns the current cut number: 1 + the index of the cut interval that holds the global frame; -1 without actors
 * or without a cut list. */
s32 x3_xevCurrentCut(void) {
    s32 i;
    u32 *boundaryTable;
    u32 position;

    if (x3_gXevDesc.actorCount == 0 || x3_gXevDesc.cutCount == 0) {
        return -1;
    }
    for (i = 0; i < (s32)*x3_gXevDesc.cutCount - 1; i++) {
        boundaryTable = x3_gXevDesc.cutFrames;
        position = x3_gXevDesc.globalFrame;
        if (position >= boundaryTable[i] && position < boundaryTable[i + 1]) {
            return i + 1;
        }
    }
    return i + 1;
}

extern XglRenderStateBlock x3_gRenderStateBlock;

/* Four-blank pacing test: returns 0 when frame status bit 0x80 (audio behind) is set, otherwise whether the render
 * state says the renderer is behind (byte +0x84 of the render state block). */
s32 x3_xevHalfRateMode(void) {
    if (!(!(x3_gXevDesc.frameStatus & 0x80))) {
        return 0;
    }
    return x3_gRenderStateBlock.syncBacklogFull != 0;
}

/* Returns the global frame of the event. */
s32 x3_xevGetGlobalFrame(void) {
    return x3_gXevDesc.globalFrame;
}

/* Returns the length of the event range of the header, 0 before the header is read. */
s32 x3_xenoActorEventGetCurrentRangeLength(void) {
    if (!(x3_gXevDesc.eventHeader != 0)) {
        return 0;
    }
    return x3_gXevDesc.eventHeader->endFrame - x3_gXevDesc.eventHeader->firstFrame;
}

/* Increments the two extra-update counters by one each. */
void x3_xenoActorEventAdvanceCounters(void) {
    s32 advancedCounter30;
    s32 advancedCounter38;

    advancedCounter30 = x3_gXevDesc.extraUpdates + 1;
    advancedCounter38 = x3_gXevDesc.extraUpdatesTotal + 1;
    x3_gXevDesc.extraUpdatesTotal = advancedCounter38;
    x3_gXevDesc.extraUpdates = advancedCounter30;
}

/* Returns the latched extra-update count (the DISP counter of the developer HUD). */
s32 x3_xevGetDisplayCounter(void) {
    return x3_gXevDesc.extraUpdatesLatched;
}

/* Returns the running count of extra updates (no caller reads it). */
s32 x3_xenoActorEventGetStatus238(void) {
    return x3_gXevDesc.extraUpdatesTotal;
}

/* Returns the bytes of character files loaded, which the developer HUD shows in megabytes. */
s32 x3_xenoActorEventGetMemorySizeA(void) {
    return x3_gXevDesc.characterBytes;
}

/* Returns the bytes of models and textures loaded, which the developer HUD shows in megabytes. */
s32 x3_xenoActorEventGetMemorySizeB(void) {
    return x3_gXevDesc.modelBytes;
}

/* Returns the bytes of effect files loaded, which the developer HUD shows in megabytes. */
s32 x3_xenoActorEventGetMemorySizeC(void) {
    return x3_gXevDesc.effectBytes;
}

/* Returns the payload size of the unpacked pack, which the developer HUD shows in megabytes in game mode. */
s32 x3_xenoActorEventGetGameModeMemorySize(void) {
    return x3_gXevDesc.payloadBytes;
}

/* Returns bit 0x1 of the mode word (game mode; non-zero when set). */
s32 x3_xevModeIsGame(void) {
    return x3_gXevDesc.mode & 1;
}

/* Returns bit 0x20 of the mode word (loose files; non-zero when set). */
s32 x3_xevModeLooseFiles(void) {
    return x3_gXevDesc.mode & 0x20;
}

/* Empty hook (no body). */
void x3_xenoActorEventEmptyHookA(void) {}

/* Returns bit 0x1 of the frame status word (event lights active; non-zero when set). */
s32 x3_xevFrameStatusLowBitSet(void) {
    return x3_gXevDesc.frameStatus & 1;
}

/* Returns the size of the current cluster with its header, 0 when no cluster is set. */
s32 x3_xenoActorEventGetCurrentDataBase(void) {
    if (!(x3_gXevDesc.cluster != 0)) {
        return 0;
    }
    return x3_gXevDesc.cluster->dataSize + sizeof(XevCluster);
}

/* Empty hook (no body). */
void x3_xenoActorEventEmptyHookB(void) {}

/* Classifies an event effect name: 1 for "ee200_000", 2 for "ee200_001", 0 otherwise. */
s32 x3_xenoActorEventClassifyId(const char *id) {
    if (strcmp(id, "ee200_000") == 0) {
        return 1;
    }
    return (strcmp(id, "ee200_001") != 0) ? 0 : 2;
}

void x3_sefReleaseOwnerEffects(s32 effectKey);

/* Releases the owner effects and the filter pools, then clears the effect handles of the 64 effect groups. */
void x3_xenoActorEventResetEffects(void) {
    s32 i;

    x3_sefReleaseOwnerEffects(-1);
    x3_slotReleaseAllPools();
    for (i = 0; i < 64; i++) {
        memset(x3_gXevDesc.effects[i].handles, 0, sizeof(x3_gXevDesc.effects[i].handles));
    }
}

/* Only resets the event effects (xenoActorEventResetEffects); there is no event step in it. */
void x3_xevResetEffectsOnReset(void) {
    x3_xevStepCutReset();
    x3_xenoActorEventResetEffects();
}

/* The event descriptor. */
XevDesc x3_gXevDesc;

/* The 1 MiB of the four cluster buffers of the read ring: the fixed window of game memory from 0x980000 (x3_memory.h),
 * which the parts of a packed event file and other users share by the original's layout. */
u8 *x3_xevReadArea(void) {
    return x3_memWindowAt(X3_WIN_EVENT_READ_0);
}
