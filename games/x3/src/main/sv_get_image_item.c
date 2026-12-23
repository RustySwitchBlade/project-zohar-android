#include "common.h"
#include "shared.h"
#include "main/sv_get_image_item.h"
#include "main/Packet.h"
#include "main/sefGeometry.h"
#include "main/nml_model_set.h"
#include "main/sdv.h"
#include "main/xgl_2.h"
#include "vu0_macro.h"
#include "quadword.h"
#include "main/xgl_render.h"
#include "main/xgl_thread.h"
#include "main/seft.h"
#include "main/vu0_matrix.h"
#include "x3_effect.h"
#include "x3_draw.h"
#include "x3_frame.h"
#include "x3_page.h"
#include "engine/zgs_vec.h"
#include "engine/zgs_console_float.h"
#include "zohar/zstep.h"
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "main/sefEffectTable.h"
#include "main/m_math.h"

struct XglLightSet;
void *x3_sefLightSetActiveGet(void);
/* 16-byte aligned in the original (its copies use ld/sd); the getters below only take its address. */
extern XglLightSet x3_sefActiveLightSet;

/*
 * Two 0x180-byte light sets exist: sefActiveLightSet and gSefDefaultLightSet. sefLightSetsResetDefault and
 * sefLightSetsApply move them; the getter below returns the active one.
 */
void *x3_sefLightSetActiveGet(void) {
    return &x3_sefActiveLightSet;
}

/* Default-reset routine of a light set (asm); takes the light set to reset. */
void x3_xglLightSetDefaults(XglLightSet *lightSet);
extern XglLightSet x3_gSefDefaultLightSet;

/* Resets sefActiveLightSet to the defaults (xglLightSetDefaults) and copies it to the default light set block
 * gSefDefaultLightSet. */
void x3_sefLightSetsResetDefault(void) {
    x3_xglLightSetDefaults(&x3_sefActiveLightSet);
    x3_gSefDefaultLightSet = x3_sefActiveLightSet;
}

/* Block copy of one light set through a view of align 4: the original's source pointer has no 16-byte alignment. */
typedef struct LightSetWords {
    float words[96];
} LightSetWords;

/* Copies one 0x180-byte light set into gSefDefaultLightSet and into sefActiveLightSet. */
void x3_sefLightSetsApply(XglLightSet *lights) {
    *(LightSetWords *)&x3_gSefDefaultLightSet = *(LightSetWords *)lights;
    *(LightSetWords *)&x3_sefActiveLightSet = *(LightSetWords *)lights;
}

extern int x3_svDepthNodeCount;
typedef struct SvDepthNode {
    s16 next;
    s16 itemId;
    s16 itemFlags;
    s16 tail;
    f32 depth;
} SvDepthNode;
extern SvDepthNode x3_svDepthBuckets[40];
extern SvDepthNode x3_svDepthNodes[1100];

/* Empties the depth-sort lists: all 40 buckets and the 1100 nodes are set to -1 and the node count to 0. */
void x3_svSortReset(void) {
    x3_svDepthNodeCount = 0;
    memset(x3_svDepthBuckets, -1, 480);
    memset(x3_svDepthNodes, -1, 13200);
}


/*
 * Inserts one node into depth bucket bucketIndex (40 buckets, depth * 20 clamped to 39)
 * of svDepthBuckets, keeping each bucket sorted by depth; nodes come from svDepthNodes and
 * svDepthNodeCount counts them. Depths below zero are kept only in scene mode 2 (viewers) and clamp to 0.
 */
void x3_svDepthListInsert(int itemId, int itemFlags, float depth) {
    int nodeIndex = x3_svDepthNodeCount;
    int bucketIndex;
    SvDepthNode *bucketHead;
    SvDepthNode *node;
    SvDepthNode *nextNode;
    SvDepthNode *prevNode;
    int nextNodeIndex;

    if (depth < 0.0f) {
        if (((int)((x3_gSbStudioBlock[2] >> 2) & 3)) != 2) {
            return;
        }
        depth = 0.0f;
    }
    bucketIndex = (int)(depth * 20.0f);
    if (bucketIndex >= 40) {
        bucketIndex = 39;
    }
    if (nodeIndex >= 1100) {
        return;
    }
    bucketHead = &x3_svDepthBuckets[bucketIndex];
    node = &x3_svDepthNodes[nodeIndex];
    /* The bucket head sits where an item keeps its next index, so the walk starts on the bucket. */
    prevNode = bucketHead;
    if (bucketHead->next < 0) {
        bucketHead->next = nodeIndex;
        bucketHead->tail = nodeIndex;
        node->depth = depth;
        node->itemFlags = itemFlags;
        node->itemId = itemId;
    } else {
        node->itemId = itemId;
        node->itemFlags = itemFlags;
        node->depth = depth;
        while (prevNode->next >= 0) {
            nextNodeIndex = prevNode->next;
            nextNode = &x3_svDepthNodes[nextNodeIndex];
            if (nextNode->depth < depth) {
                prevNode->next = nodeIndex;
                node->next = nextNodeIndex;
                break;
            }
            prevNode = nextNode;
        }
        if (prevNode->next < 0) {
            prevNode->next = nodeIndex;
        }
    }
    x3_svDepthNodeCount++;
}

/* Row-major 4x4 float matrix. */
#define SV_ENTRY_COUNT 140

/* Byte offset from a base pointer by a runtime amount read from the data (no field expresses it). */
#define BYTE_OFFSET(base, off) ((u8 *)(base) + (off))
/* The chunk after this one: chunks are laid out back to back, each byteSize bytes long. */
#define SV_CHUNK_NEXT(chunk) ((SvResourceBlob *)BYTE_OFFSET(chunk, (chunk)->byteSize))

extern int x3__draw3D;

/* The _draw3D modes: 2D items, 2D kind-8 sprites and 3D models. */
enum SvRenderMode { SV_RENDER_2D = 0, SV_RENDER_2D_SPRITE = 1, SV_RENDER_3D_MODEL = 2 };

int x3_svImageListAlloc(SvTypeList *resourceTypeList);
SvTypeListEntry *x3_svGetImageListItem(int type, unsigned int flags);

#define GS_PSMT8 0x13
#define GS_PSMT4 0x14

static int svDrawMode;
void x3_svDrawListAppend(int code, int operandA, int operandB);
void x3_svDrawListEmit(DrawListEntry *entry, int pendingCount);

/* Queued records that trigger svDrawListFlush from svDrawListTryFlush. */
#define SV_DRAW_LIST_FLUSH_THRESHOLD 0x1AE

/* The draw list and, after it, the size of the packet reserved for it (svDrawListBegin). */
typedef struct DrawListWithCapacity {
    DrawList list;
    int capacity;
} DrawListWithCapacity;

extern DrawListWithCapacity x3_svDrawList;

/* The record at the end cursor: svDrawList.list.entries is the base of the 16-byte slots, begin_index a slot count. */
#define SV_DRAW_LIST_BEGIN_RECORD ((DrawListEntry *)(x3_svDrawList.list.entries + x3_svDrawList.list.begin_index))

/* The VU1 program address and the quadwords per record of each draw mode. */
typedef struct SvDrawMode {
    u32 programAddress;
    u32 recordQuadwords;
} SvDrawMode;

extern SvDrawMode x3_svDrawModeTagTable[16];
extern DrawStatePacket *x3_svDrawStatePacket;

/* VRAM size svAddImage reserves for a square 4-bit image of at most 16 pixels. */
#define SV_IMAGE_SQUARE_4BIT_VRAM 0x100
/* Bytes svAddClut advances the list by: a 256-colour or a 16-colour CLUT block. */
#define SV_CLUT_8BIT_BYTES 256
#define SV_CLUT_4BIT_BYTES 128

/* The type lists sit back to back at 0x475600 (scaffold data, no name in config/symbols): svGetTypeList
 * indexes them by 5084 bytes (one SvTypeList). svImageListCreate clears one 5084-byte list at 0x4AC2C0. List 0 is the
 * scene package, 2-3 the fixed buffers and 4-43 the registered effect files (44 lists in all; _imageMapper views 56
 * lists of storage). */
extern SvTypeList x3_svResourceTypeLists[];
extern SvTypeList x3_svResourceTypeListScratch;
const u64 x3_svAlphaTestTable[4] = {0x0000000000000044ULL, 0x0000000000000048ULL, 0x0000008000000042ULL,
                                 0x000000000000006AULL};
const u64 x3_svPairAlphaTable[5] = {0x0000000000000054ULL, 0x0000000000000058ULL, 0x0000008000000052ULL,
                                 0x000000000000006AULL, 0x0000000000000000ULL};
const Matrix4 x3_svUnitQuadCornerMatrix = {
    {0.0f, 0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 1.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 0.0f}};
SvTypeList *x3_svGetTypeList(int type);
SvTypeListEntry *x3_svGetImageListItemSub(int type, unsigned int flags);

int x3_svAddModel(SvTypeList *resourceTypeList, SvResourceBlob *chunk);
int x3_svAddScript(SvTypeList *resourceTypeList, SvResourceBlob *chunk);
/* * Adds an image chunk to a type list: the entry takes the image's size, depth, * name and data, and the VRAM cursor
 * advances by the storage the image takes. */
int x3_svAddImage(SvTypeList *list, SvImageBlob *image);
/* Adds a CLUT chunk as a list entry and advances savedSize by 256 (8 bits per pixel) or 128. Returns the entry * index,
 * or -1 when the list is full. */ int x3_svAddClut(SvTypeList *resourceTypeList, SvClutBlob *chunk);
int x3_svAddScript2(SvTypeList *resourceTypeList, SvResourceBlob *script);

/* The two buffer addresses sefEffectTallyAt hands back: the first one is used when the flag is set, the second one
 * otherwise. */
typedef struct DrawBufferPair {
    u32 first;
    u32 second;
} DrawBufferPair;

/* One 20-byte entry of the table sefEffectTallyAt indexes: the first two words are the buffer pair, +8 is the count of
 * draw entries of that kind. */
typedef struct DrawKindEntry {
    DrawBufferPair buffers;
    int count;
    unsigned char unmodeled_0c[8];
} DrawKindEntry;

/* One 0x18-byte record of the entry count table: four counters (the last one at +0xC) and a total. */
typedef struct SefDrawKindCounts {
    int counts[4];                 /* +0x00 */
    unsigned int total;            /* +0x10 */
    unsigned char unmodeled_14[4]; /* +0x14 */
} SefDrawKindCounts;

#define SV_DRAW_LIST_FLUSH_CODE 0x28

/*
 * Opens a draw list buffer: picks the buffer by useFirst and reserves a packet of the chosen size.
 * Returns the reserved size (callers test it against zero); 0 when nothing was reserved.
 */
SefDrawKindCounts *x3_sefEffectTallyAt(int entryIndex);
extern void *x3_xglPacketReserve(int);

/*
 * Reserves the draw-list packet for this frame, sized from the scene mode and the draw-kind buffer counts,
 * starts the list in it and returns the reserved size.
 */
/* The records of the batch being built for the draw programs (see svQueue below). */
static int svQueueCount;

/*
 * Reserves the draw-list packet for this frame, sized from the scene mode and the draw-kind buffer counts,
 * starts the list in it and returns the reserved size.
 */
int x3_svDrawListBegin(int useFirst) {
    DrawKindEntry *drawKind;
    DrawListWithCapacity *list;
    int sceneMode;
    int bufferBytes;
    int baseOffset;
    int packetSize;
    void *packet;

    drawKind = (DrawKindEntry *)x3_sefEffectTallyAt(0x2C);
    sceneMode = ((int)((x3_gSbStudioBlock[2] >> 2) & 3));
    if (sceneMode == 2) {
        baseOffset = 0x1000;
        bufferBytes = 0x400;
    } else {
        baseOffset = 0x800;
        bufferBytes = 0x200;
    }
    if (useFirst != 0) {
        if (useFirst == 2) {
            int countBase = drawKind->count;
            packetSize = countBase != 0 ? countBase + baseOffset : bufferBytes;
        } else {
            int firstBase = drawKind->buffers.first;
            packetSize = firstBase != 0 ? firstBase + baseOffset : bufferBytes;
        }
    } else {
        int secondBase = drawKind->buffers.second;
        packetSize = secondBase != 0 ? secondBase + 0x400 : 0;
    }
    list = &x3_svDrawList;
    list->list.entries = 0;
    list->capacity = 0;
    svQueueCount = 0;
    if (packetSize == 0) {
        return 0;
    }
    packet = x3_xglPacketReserve(packetSize);
    if (packet == 0) {
        return 0;
    }
    list->list.entries = packet;
    list->list.flush_code = SV_DRAW_LIST_FLUSH_CODE;
    list->list.end_index = 0;
    list->list.begin_index = 0;
    list->capacity = packetSize;
    return packetSize;
}

/*
 * Appends the first record of a batch at the end cursor: the program address and the operands. The record starts at
 * the old end, which becomes begin_index, and end_index moves on by 2.
 */
void x3_svDrawListAppend(int vuAddress, int operandA, int operandB) {
    DrawListEntry *flushRecord;

    x3_svDrawList.list.begin_index = x3_svDrawList.list.end_index;
    /* Records of the batch before that were not sent are not sent with this one either. */
    svQueueCount = 0;
    flushRecord = SV_DRAW_LIST_BEGIN_RECORD;
    memset(flushRecord, 0, sizeof(*flushRecord));
    flushRecord->unpack_word = vuAddress;
    flushRecord->count_word = 0;
    flushRecord->operand_a = operandA;
    flushRecord->operand_b = operandB;
    x3_svDrawList.list.end_index += 2;
}

/* The view block the view setup program took: the unit rotation, the screen scale and offset, and the texture corners
 * of the unit quad. */
typedef struct SvViewUpload {
    Matrix4 unitRotation;
    Vector4 scale;
    Vector4 offset;
    Matrix4 viewMatrix;
} SvViewUpload;

/*
 * The draw programs.
 *
 * The original ran a program of its vector unit 1 over each batch of records: it moved the record's point into the
 * camera's clip space, built the four corners of the record's quad from the corner table of the state block, tested
 * them against the clip volume, divided them, took them to the drawing coordinates and handed each record to the
 * graphics chip as a textured, blended triangle strip of four vertices with the record's texture, test and blend
 * words. Here the records of a batch are kept as they are appended (svQueue) and the same computation is made in C
 * when the batch runs (sv_emit_run_draw_program); the strips go to the render services through x3_effect.h.
 */

/* What the program held when a batch ran: the view block of the last view setup (the screen scale and offset, and the
 * texture corners of the unit quad) and the state block last sent (the clip matrix, the base matrix, the corner table
 * and the clamp). */
static SvViewUpload svProgramView;
static DrawStatePacket svProgramState;
/* Lane z of the first record of the batch (svFogValue): nonzero when the record's scale applies before its point. */
static int svProgramScaleFirst;
/* PORT: set while drawing a multi-quad 2D sprite record whose quads combine to span the full 4:3
 * width (e.g. 2-half, 4-quadrant, mixed full+partial, or speedline frames), promoting them to
 * ZR_ANCHOR_FILL. */
static int svProgramWide2d;
/* PORT: set while drawing a camera-locked 3D record (lineKind == 7) promoted to widescreen. */
static int svProgramWideVol;
/* PORT: set while drawing a lineKind == 7 line whose clip matrix uses svVolumeMatrixWide so
 * x3_effect.c bypasses effect_cover and never double-scales widened draws. */
static int svProgramVolumeWide;
/* Margin tolerance (in 4:3 pixels) for full-width coverage checks (matching EFFECT_COVER_MARGIN). */
#define SV_WIDE_COVER_MARGIN 24.0f

extern SefEffectRecord *x3_sefCurrentEffectRecord;
SefEffectRecord *x3_sefGetScheduler(void);

/* PORT: per-SefEffectRecord sticky wide flags, keyed by the record's identity tuple so flags are
 * automatically invalidated whenever a record is allocated, reused, freed, or the pool moves. */
typedef struct SvRecordWideState {
    const void *inUse;
    const void *scriptBase;
    int effectKey;
    unsigned short createdStep;
    unsigned char wide2d;
    unsigned char wideVol;
} SvRecordWideState;

static const SefEffectRecord *svWideRecordTable;
static SvRecordWideState svWideRecordState[SEF_EFFECT_RECORD_POOL_COUNT];

/* PORT: UI/HUD effect keys that must keep their 4:3 or edge-anchored layout on >4:3 frames:
 * 0x1006402F (DATABASE UPDATE notice, left-anchored), 0x1006402A (screen rectangle UI highlight),
 * 0x10064024 (field enemy warning indicator). */
static int svRecordIsUiExcluded(const SefEffectRecord *record) {
    unsigned int key;

    if (record == 0) {
        return 1;
    }
    key = (unsigned int)record->effectKey;
    return key == 0x1006402Fu || key == 0x1006402Au || key == 0x10064024u;
}

static void svWideRecordStateResetAll(void) {
    svWideRecordTable = 0;
    memset(svWideRecordState, 0, sizeof(svWideRecordState));
}

static SvRecordWideState *svWideRecordStateSync(int recordIndex, const SefEffectRecord *record) {
    const SefEffectRecord *table = x3_sefGetScheduler();
    SvRecordWideState *state;

    if (svWideRecordTable != table) {
        svWideRecordTable = table;
        memset(svWideRecordState, 0, sizeof(svWideRecordState));
    }
    if (recordIndex < 0 || recordIndex >= SEF_EFFECT_RECORD_POOL_COUNT) {
        return 0;
    }
    state = &svWideRecordState[recordIndex];
    if (record == 0 || record->inUse == 0 || record->effectKey == 0) {
        memset(state, 0, sizeof(*state));
        return 0;
    }
    if (state->inUse != record->inUse || state->scriptBase != record->scriptBase ||
        state->effectKey != record->effectKey || state->createdStep != record->createdStep) {
        memset(state, 0, sizeof(*state));
        state->inUse = record->inUse;
        state->scriptBase = record->scriptBase;
        state->effectKey = record->effectKey;
        state->createdStep = record->createdStep;
    }
    return state;
}

/* The records a batch can hold: the list is sent at SV_DRAW_LIST_FLUSH_THRESHOLD quadwords, which is at most 31 records
 * of the smallest kind, and a polygon pass is sent on its own. */
#define SV_QUEUE_RECORDS 64
/* The most vertices of a polygon cut by sefClipPolygon: the quad and one more per clip plane. */
#define SV_POLYGON_VERTICES 9

/* One record of a batch as the program read it. A pair has two layers that share the corners: the first draws the
 * second image into the destination alpha only, the second blends the first image by it. */
typedef struct SvQueuedRecord {
    int layers;
    u64 tex0[2];
    u64 test[2];
    u64 alpha[2];
    Vector4 offset[2]; /* the texture offset of each layer, added to the texture corners of the unit quad */
    int color[4];
    Vector4 position; /* the record's point */
    Vector4 point;    /* the point moved into the record's place (the point's point vector) */
    Vector4 coords;   /* the size of the image on each axis */
    Vector4 scale;    /* the scale of each row */
    Matrix4 matrix;
    /* A polygon pass (modes 13 and 14): its clamp and its cut vertices with their texture positions. */
    unsigned int clamp;
    int vertexCount;
    Vector4 vertex[SV_POLYGON_VERTICES];
    Vector4 texCoord[SV_POLYGON_VERTICES];
} SvQueuedRecord;

static SvQueuedRecord svQueue[SV_QUEUE_RECORDS];

static void svProgramRun(int drawMode);

/* The next free record of the batch. A full batch, which the list's own threshold prevents, is drawn first. */
static SvQueuedRecord *svQueueNext(void) {
    SvQueuedRecord *record;

    if (svQueueCount >= SV_QUEUE_RECORDS) {
        svProgramRun(svDrawMode);
    }
    record = &svQueue[svQueueCount++];
    memset(record, 0, sizeof(*record));
    return record;
}

/* A texture offset as a 2D point keeps it: two floats in one doubleword. */
static Vector4 svOffsetFromWord(u64 word) {
    float pair[2];

    memcpy(pair, &word, sizeof(pair));
    return zgs_vec_make(pair[0], pair[1], 0.0f, 0.0f);
}

/* out = v.x * m[0] + v.y * m[1] + v.z * m[2] + v.w * m[3], lane by lane, summed in that order as the program did. */
static void svProgramApply(float out[4], const float v[4], const float m[4][4]) {
    float r[4];
    int lane;

    for (lane = 0; lane < 4; lane++) {
        r[lane] = v[0] * m[0][lane] + v[1] * m[1][lane];
        r[lane] = r[lane] + v[2] * m[2][lane];
        r[lane] = r[lane] + v[3] * m[3][lane];
    }
    memcpy(out, r, sizeof(r));
}

/* Rows 0 to 3 times the four lanes of scale. */
static void svProgramScaleRows(float rows[4][4], const float scale[4]) {
    int row;
    int lane;

    for (row = 0; row < 4; row++) {
        for (lane = 0; lane < 4; lane++) {
            rows[row][lane] *= scale[row];
        }
    }
}

/* Moves row 3 by the record's point through rows 0 to 2 and scales the rows by the record's scale, the scale first when
 * the batch says so. */
static void svProgramPlace(float rows[4][4], const SvQueuedRecord *record) {
    const float point[4] = {record->point.x, record->point.y, record->point.z, 1.0f};

    if (svProgramScaleFirst) {
        svProgramScaleRows(rows, &record->scale.x);
        svProgramApply(rows[3], point, rows);
    } else {
        svProgramApply(rows[3], point, rows);
        svProgramScaleRows(rows, &record->scale.x);
    }
}

/* Builds the four rows for a 2D screen sprite (modes 3 and 4), scaled by coords. */
static void svProgramRows2d(const float (*matrix)[4], const Vector4 *position, const Vector4 *point,
                            const Vector4 *scale, const Vector4 *coords, int scaleFirst, float rows[4][4]) {
    const float *s = &scale->x;
    const float pt[4] = {point->x, point->y, point->z, 1.0f};
    int row;
    int lane;

    memcpy(rows, matrix, sizeof(float) * 12);
    if (scaleFirst) {
        for (row = 0; row < 3; row++) {
            for (lane = 0; lane < 4; lane++) {
                rows[row][lane] *= s[row];
            }
        }
        for (lane = 0; lane < 4; lane++) {
            rows[3][lane] = (&position->x)[lane] * s[3];
        }
        svProgramApply(rows[3], pt, rows);
    } else {
        memcpy(rows[3], &position->x, sizeof(rows[3]));
        svProgramApply(rows[3], pt, rows);
        svProgramScaleRows(rows, s);
    }
    svProgramScaleRows(rows, &coords->x);
}

#define SV_NEAR_MIN_W 1.0e-4f
#define SV_SCREEN_MAX 65536.0f

/* Computes the horizontal screen bounds (in 4:3 pixels) of one 2D screen sprite quad. Returns 0
 * when any corner is non-finite or the quad lies completely outside the 4:3 screen. */
static int svSprite2dXBounds(const float (*matrix)[4], const Vector4 *position, const Vector4 *point,
                             const Vector4 *scale, const Vector4 *coords, int scaleFirst, const float (*corners)[4],
                             float scaleX, float offsetX, float scaleY, float offsetY, float *outMinX,
                             float *outMaxX) {
    float rows[4][4];
    float minX = 1.0e9f;
    float maxX = -1.0e9f;
    float minY = 1.0e9f;
    float maxY = -1.0e9f;
    int corner;

    svProgramRows2d(matrix, position, point, scale, coords, scaleFirst, rows);
    for (corner = 0; corner < 4; corner++) {
        const float at[4] = {corners[corner][0], corners[corner][1], corners[corner][2], 1.0f};
        float clip[4];
        float sx;
        float sy;

        svProgramApply(clip, at, rows);
        sx = clip[0] * scaleX + offsetX - (float)X3_DRAW_ORIGIN_X;
        sy = clip[1] * scaleY + offsetY - (float)X3_DRAW_ORIGIN_Y;
        if (!(sx >= -SV_SCREEN_MAX && sx <= SV_SCREEN_MAX && sy >= -SV_SCREEN_MAX && sy <= SV_SCREEN_MAX)) {
            return 0;
        }
        if (sx < minX) {
            minX = sx;
        }
        if (sx > maxX) {
            maxX = sx;
        }
        if (sy < minY) {
            minY = sy;
        }
        if (sy > maxY) {
            maxY = sy;
        }
    }
    if (maxX <= 0.0f || minX >= (float)ZR_GAME_WIDTH || maxY <= 0.0f || minY >= (float)ZR_GAME_HEIGHT) {
        return 0;
    }
    *outMinX = minX;
    *outMaxX = maxX;
    return 1;
}

/* The four rows the corners of a record go through, by draw mode:
 *   1, 2: billboard. The record's matrix through the base matrix of the state block (the camera's turn), its point
 *         through the clip matrix as row 3.
 *   3, 4: screen sprite. The record's matrix rows as they are, its position as row 3.
 *   5 to 10: board. The record's matrix through the clip matrix, its point through it as row 3.
 *   11: the record's own rows, scaled; 12: the base matrix rows, scaled (the pair form does not read the record's).
 * Then each row is scaled by the size of the image on its axis. */
static void svProgramRows(const SvQueuedRecord *record, int drawMode, float rows[4][4]) {
    const float (*clip)[4] = (const float (*)[4])svProgramState.matrixA;
    const float (*base)[4] = (const float (*)[4])svProgramState.baseMatrix;
    const float (*matrix)[4] = (const float (*)[4])record->matrix;
    const float *scale = &record->scale.x;
    float center[4];
    float axes[4][4];
    int row;
    int lane;

    switch (drawMode) {
    case 1:
    case 2:
        svProgramApply(center, &record->position.x, clip);
        memcpy(axes[0], base[0], sizeof(axes[0]));
        memcpy(axes[1], base[1], sizeof(axes[1]));
        memcpy(axes[2], base[2], sizeof(axes[2]));
        memcpy(axes[3], center, sizeof(axes[3]));
        for (row = 0; row < 4; row++) {
            svProgramApply(rows[row], matrix[row], axes);
        }
        svProgramPlace(rows, record);
        break;
    case 3:
    case 4:
        svProgramRows2d(matrix, &record->position, &record->point, &record->scale, &record->coords, svProgramScaleFirst,
                        rows);
        return;
    case 11:
    case 12:
        svProgramApply(center, &record->position.x, clip);
        for (row = 0; row < 3; row++) {
            for (lane = 0; lane < 4; lane++) {
                rows[row][lane] = (drawMode == 11 ? matrix[row][lane] : base[row][lane]) * scale[row];
            }
        }
        for (lane = 0; lane < 4; lane++) {
            rows[3][lane] = center[lane] * scale[3];
        }
        break;
    default:
        svProgramApply(center, &record->position.x, clip);
        memcpy(axes[0], clip[0], sizeof(axes[0]));
        memcpy(axes[1], clip[1], sizeof(axes[1]));
        memcpy(axes[2], clip[2], sizeof(axes[2]));
        memcpy(axes[3], center, sizeof(axes[3]));
        for (row = 0; row < 4; row++) {
            svProgramApply(rows[row], matrix[row], axes);
        }
        svProgramPlace(rows, record);
        break;
    }
    svProgramScaleRows(rows, &record->coords.x);
}

/* A homogeneous clip-space quad vertex with its unit-quad texture coordinates, for near-plane
 * Sutherland-Hodgman clipping. */
typedef struct SvNearClipVertex {
    float clip[4];
    float uv[4];
} SvNearClipVertex;

/* Whether all four lanes of a clip-space point are finite (rejects NaN and infinity). */
static int svClipFinite(const float point[4]) {
    return (point[0] - point[0] == 0.0f) && (point[1] - point[1] == 0.0f) && (point[2] - point[2] == 0.0f) &&
           (point[3] - point[3] == 0.0f);
}

/* Linearly interpolates an edge from inside (dIn > 0) to outside (dOut < 0) onto the near clip
 * plane (clip.z + clip.w == 0, where clip.z / clip.w == -1 maps to reversed-Z 0xFFFFFF). */
static void svClipLerpNear(SvNearClipVertex *out, const SvNearClipVertex *inVert, const SvNearClipVertex *outVert,
                           float dIn, float dOut) {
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
    for (lane = 0; lane < 4; lane++) {
        out->uv[lane] = inVert->uv[lane] + (outVert->uv[lane] - inVert->uv[lane]) * t;
    }
}

/* Clips a strip-ordered quad (perimeter 0, 1, 3, 2) against the homogeneous near plane
 * clip.z + clip.w >= 0. Returns the clipped polygon vertex count (0, or 3..6). */
static int svClipQuadNear(SvNearClipVertex out[6], const float clip[4][4], const float (*unit)[4]) {
    static const int perimeter[4] = {0, 1, 3, 2};
    SvNearClipVertex in[4];
    int outCount = 0;
    int i;

    for (i = 0; i < 4; i++) {
        int idx = perimeter[i];

        memcpy(in[i].clip, clip[idx], sizeof(in[i].clip));
        memcpy(in[i].uv, unit[idx], sizeof(in[i].uv));
    }
    for (i = 0; i < 4; i++) {
        int next = (i + 1) & 3;
        float d0 = in[i].clip[2] + in[i].clip[3];
        float d1 = in[next].clip[2] + in[next].clip[3];

        if (d0 >= 0.0f) {
            out[outCount++] = in[i];
            if (d0 > 0.0f && d1 < 0.0f) {
                svClipLerpNear(&out[outCount++], &in[i], &in[next], d0, d1);
            }
        } else if (d1 > 0.0f) {
            svClipLerpNear(&out[outCount++], &in[next], &in[i], d1, d0);
        }
    }
    return outCount;
}

/* Minimum clip w accepted for perspective division and maximum GS screen coordinate accepted before
 * x3_effect_vertex's independent +-1e6 clamp would bend edges across the screen. */

/* Whether a projected polygon has finite, bounded screen coordinates and overlaps the visible frame. */
static int svProjectedVisible(const float (*divided)[3], int count) {
    const float *scale = x3_effect_view_scale();
    const float *offset = x3_effect_view_offset();
    int frameWidth = x3_gRenderStateBlock.frame_width > 0 ? x3_gRenderStateBlock.frame_width : 512;
    int frameHeight = x3_gRenderStateBlock.frame_height > 0 ? x3_gRenderStateBlock.frame_height : 448;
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

        if (!(sx >= -SV_SCREEN_MAX && sx <= SV_SCREEN_MAX && sy >= -SV_SCREEN_MAX && sy <= SV_SCREEN_MAX)) {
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

/* Clips a polygon of count vertices against the homogeneous near plane clip.z + clip.w >= 0.
 * out must hold at least 2 * count vertices. Returns the clipped vertex count. */
static int svClipPolygonNear(SvNearClipVertex *out, const SvNearClipVertex *in, int count) {
    int outCount = 0;
    int i;

    for (i = 0; i < count; i++) {
        int next = (i + 1 < count) ? i + 1 : 0;
        float d0 = in[i].clip[2] + in[i].clip[3];
        float d1 = in[next].clip[2] + in[next].clip[3];

        if (d0 >= 0.0f) {
            out[outCount++] = in[i];
            if (d0 > 0.0f && d1 < 0.0f) {
                svClipLerpNear(&out[outCount++], &in[i], &in[next], d0, d1);
            }
        } else if (d1 > 0.0f) {
            svClipLerpNear(&out[outCount++], &in[next], &in[i], d1, d0);
        }
    }
    return outCount;
}

/* Computes the 4:3-relative horizontal screen bounds (0..512 is the 4:3 middle of a wide frame) of
 * one clip-space quad, matching svProgramDrawQuad's single-w / near-clipped projection and screen
 * visibility test. Returns 1 when visible and finite, 0 when culled or degenerate. */
static int svClipQuadXBounds43(const float clip[4][4], int singleW, float scaleX, float offsetX, float scaleY,
                               float offsetY, float originX, float originY, float frameWidth, float frameHeight,
                               float extend, float *outMinX, float *outMaxX) {
    float qMinX = 1.0e9f;
    float qMaxX = -1.0e9f;
    int allLeft = 1;
    int allRight = 1;
    int allTop = 1;
    int allBottom = 1;
    int corner;

    if (singleW) {
        float q;
        int allFar = 1;

        for (corner = 0; corner < 4; corner++) {
            if (!svClipFinite(clip[corner])) {
                return 0;
            }
        }
        if (!(clip[0][3] > SV_NEAR_MIN_W)) {
            return 0;
        }
        q = zgs_console_div(1.0f, clip[0][3]);
        for (corner = 0; corner < 4; corner++) {
            float sxFull;
            float syFull;
            float sx;

            if (!(clip[corner][2] > clip[0][3])) {
                allFar = 0;
            }
            sxFull = (clip[corner][0] * q) * scaleX + offsetX - originX;
            syFull = (clip[corner][1] * q) * scaleY + offsetY - originY;
            if (!(sxFull >= -SV_SCREEN_MAX && sxFull <= SV_SCREEN_MAX && syFull >= -SV_SCREEN_MAX &&
                  syFull <= SV_SCREEN_MAX)) {
                return 0;
            }
            if (sxFull > 0.0f) {
                allLeft = 0;
            }
            if (sxFull < frameWidth) {
                allRight = 0;
            }
            if (syFull > 0.0f) {
                allTop = 0;
            }
            if (syFull < frameHeight) {
                allBottom = 0;
            }
            sx = sxFull - extend;
            if (sx < qMinX) {
                qMinX = sx;
            }
            if (sx > qMaxX) {
                qMaxX = sx;
            }
        }
        if (allFar || allLeft || allRight || allTop || allBottom) {
            return 0;
        }
    } else {
        int inNear = 0;
        int allFar = 1;

        for (corner = 0; corner < 4; corner++) {
            if (!svClipFinite(clip[corner])) {
                return 0;
            }
            if (clip[corner][3] > SV_NEAR_MIN_W && clip[corner][2] + clip[corner][3] >= 0.0f) {
                inNear++;
            }
            if (!(clip[corner][2] > clip[corner][3])) {
                allFar = 0;
            }
        }
        if (inNear == 0 || allFar) {
            return 0;
        }
        if (inNear < 4) {
            SvNearClipVertex clipped[6];
            int clipCount = svClipQuadNear(clipped, clip, (const float (*)[4])x3_svUnitQuadCornerMatrix);
            int clippedAllFar = 1;
            int i;

            if (clipCount < 3) {
                return 0;
            }
            for (i = 0; i < clipCount; i++) {
                float q;
                float sxFull;
                float syFull;
                float sx;

                if (!svClipFinite(clipped[i].clip) || !(clipped[i].clip[3] > SV_NEAR_MIN_W)) {
                    return 0;
                }
                if (!(clipped[i].clip[2] > clipped[i].clip[3])) {
                    clippedAllFar = 0;
                }
                q = zgs_console_div(1.0f, clipped[i].clip[3]);
                sxFull = (clipped[i].clip[0] * q) * scaleX + offsetX - originX;
                syFull = (clipped[i].clip[1] * q) * scaleY + offsetY - originY;
                if (!(sxFull >= -SV_SCREEN_MAX && sxFull <= SV_SCREEN_MAX && syFull >= -SV_SCREEN_MAX &&
                      syFull <= SV_SCREEN_MAX)) {
                    return 0;
                }
                if (sxFull > 0.0f) {
                    allLeft = 0;
                }
                if (sxFull < frameWidth) {
                    allRight = 0;
                }
                if (syFull > 0.0f) {
                    allTop = 0;
                }
                if (syFull < frameHeight) {
                    allBottom = 0;
                }
                sx = sxFull - extend;
                if (sx < qMinX) {
                    qMinX = sx;
                }
                if (sx > qMaxX) {
                    qMaxX = sx;
                }
            }
            if (clippedAllFar || allLeft || allRight || allTop || allBottom) {
                return 0;
            }
        } else {
            for (corner = 0; corner < 4; corner++) {
                float q = zgs_console_div(1.0f, clip[corner][3]);
                float sxFull = (clip[corner][0] * q) * scaleX + offsetX - originX;
                float syFull = (clip[corner][1] * q) * scaleY + offsetY - originY;
                float sx;

                if (!(sxFull >= -SV_SCREEN_MAX && sxFull <= SV_SCREEN_MAX && syFull >= -SV_SCREEN_MAX &&
                      syFull <= SV_SCREEN_MAX)) {
                    return 0;
                }
                if (sxFull > 0.0f) {
                    allLeft = 0;
                }
                if (sxFull < frameWidth) {
                    allRight = 0;
                }
                if (syFull > 0.0f) {
                    allTop = 0;
                }
                if (syFull < frameHeight) {
                    allBottom = 0;
                }
                sx = sxFull - extend;
                if (sx < qMinX) {
                    qMinX = sx;
                }
                if (sx > qMaxX) {
                    qMaxX = sx;
                }
            }
            if (allLeft || allRight || allTop || allBottom) {
                return 0;
            }
        }
    }
    *outMinX = qMinX;
    *outMaxX = qMaxX;
    return 1;
}

/* The texture position of a vertex: the corner of the unit quad plus the layer's offset, s and t divided by its third
 * lane (1 for the unit quad), which the vertex keeps as q times the perspective factor. */
static void svProgramTexture(Zr2dVertex *vertex, const float corner[4], const Vector4 *offset, float perspective,
                             const float stScale[2]) {
    float s = corner[0] + offset->x;
    float t = corner[1] + offset->y;
    float q = corner[2] + offset->z;

    if (q != 0.0f) {
        s /= q;
        t /= q;
    }
    vertex->s = s * stScale[0];
    vertex->t = t * stScale[1];
    vertex->q = q * perspective;
}

/* Draws one record of a sprite mode as the program kicked it: both layers of a pair with the same corners.
 * wideAnchorFill promotes a centered 2D sprite to ZR_ANCHOR_FILL. */
static void svProgramDrawQuad(const SvQueuedRecord *record, int drawMode, int wideAnchorFill) {
    const float (*corners)[4] = (const float (*)[4])svProgramState.corners;
    const float (*unit)[4] = (const float (*)[4])svProgramView.viewMatrix;
    unsigned int clamp = (unsigned int)svProgramState.clamp.data;
    float rows[4][4];
    float clip[4][4];
    float divided[4][3];
    float perspective[4];
    int corner;
    int layer;

    svProgramRows(record, drawMode, rows);
    for (corner = 0; corner < 4; corner++) {
        const float at[4] = {corners[corner][0], corners[corner][1], corners[corner][2], 1.0f};

        svProgramApply(clip[corner], at, rows);
    }
    if (drawMode == 3 || drawMode == 4) {
        /* Screen sprites: scaled and offset without a divide and without a clip test. */
        for (corner = 0; corner < 4; corner++) {
            memcpy(divided[corner], clip[corner], sizeof(divided[corner]));
            perspective[corner] = 1.0f;
        }
    } else {
        int isBoard = drawMode >= 5 && drawMode <= 10;

        if (!isBoard) {
            /* Billboards divide every corner by the first corner's w (single-w projection) so
             * corners stay coplanar and never diverge through per-corner near clipping. */
            float q;
            int allFar = 1;

            for (corner = 0; corner < 4; corner++) {
                if (!svClipFinite(clip[corner])) {
                    return;
                }
            }
            if (!(clip[0][3] > SV_NEAR_MIN_W)) {
                return;
            }
            q = zgs_console_div(1.0f, clip[0][3]);
            for (corner = 0; corner < 4; corner++) {
                if (!(clip[corner][2] > clip[0][3])) {
                    allFar = 0;
                }
                divided[corner][0] = clip[corner][0] * q;
                divided[corner][1] = clip[corner][1] * q;
                divided[corner][2] = clip[corner][2] * q;
                perspective[corner] = 1.0f;
            }
            if (allFar || !svProjectedVisible(divided, 4)) {
                return;
            }
        } else {
            int inNear = 0;
            int allFar = 1;

            for (corner = 0; corner < 4; corner++) {
                if (!svClipFinite(clip[corner])) {
                    return;
                }
                if (clip[corner][3] > SV_NEAR_MIN_W && clip[corner][2] + clip[corner][3] >= 0.0f) {
                    inNear++;
                }
                if (!(clip[corner][2] > clip[corner][3])) {
                    allFar = 0;
                }
            }
            if (inNear == 0 || allFar) {
                return;
            }
            if (inNear < 4) {
                /* 3D board straddling the near plane: clip in homogeneous space before dividing by
                 * w so reversed-Z depth never clamps and w stays strictly positive. */
                SvNearClipVertex clipped[6];
                float clippedDivided[6][3];
                float clippedQ[6];
                int clipCount = svClipQuadNear(clipped, clip, unit);
                int clippedAllFar = 1;
                int i;

                if (clipCount < 3) {
                    return;
                }
                for (i = 0; i < clipCount; i++) {
                    float q;

                    if (!svClipFinite(clipped[i].clip) || !(clipped[i].clip[3] > SV_NEAR_MIN_W)) {
                        return;
                    }
                    if (!(clipped[i].clip[2] > clipped[i].clip[3])) {
                        clippedAllFar = 0;
                    }
                    q = zgs_console_div(1.0f, clipped[i].clip[3]);
                    clippedDivided[i][0] = clipped[i].clip[0] * q;
                    clippedDivided[i][1] = clipped[i].clip[1] * q;
                    clippedDivided[i][2] = clipped[i].clip[2] * q;
                    clippedQ[i] = q;
                }
                if (clippedAllFar || !svProjectedVisible(clippedDivided, clipCount)) {
                    return;
                }
                for (layer = 0; layer < record->layers; layer++) {
                    Zr2dVertex vertices[6];
                    ZrState state;
                    float stScale[2];

                    if (!x3_effect_state(&state, record->tex0[layer], record->test[layer], record->alpha[layer], clamp,
                                         stScale)) {
                        continue;
                    }
                    if (wideAnchorFill && state.anchor == ZR_ANCHOR_CENTRE) {
                        state.anchor = ZR_ANCHOR_FILL;
                    }
                    for (i = 0; i < clipCount; i++) {
                        x3_effect_vertex(&vertices[i], clippedDivided[i], 0.0f, 0.0f, 1.0f,
                                         x3_effect_rgba(record->color));
                        svProgramTexture(&vertices[i], clipped[i].uv, &record->offset[layer], clippedQ[i], stScale);
                    }
                    x3_effect_draw(&state, X3_EFFECT_FAN, vertices, clipCount);
                }
                return;
            }
            for (corner = 0; corner < 4; corner++) {
                float q = zgs_console_div(1.0f, clip[corner][3]);

                divided[corner][0] = clip[corner][0] * q;
                divided[corner][1] = clip[corner][1] * q;
                divided[corner][2] = clip[corner][2] * q;
                perspective[corner] = q;
            }
            if (!svProjectedVisible(divided, 4)) {
                return;
            }
        }
    }
    for (layer = 0; layer < record->layers; layer++) {
        Zr2dVertex vertices[4];
        ZrState state;
        float stScale[2];

        if (!x3_effect_state(&state, record->tex0[layer], record->test[layer], record->alpha[layer], clamp, stScale)) {
            continue;
        }
        if (wideAnchorFill && state.anchor == ZR_ANCHOR_CENTRE) {
            state.anchor = ZR_ANCHOR_FILL;
        }
        for (corner = 0; corner < 4; corner++) {
            x3_effect_vertex(&vertices[corner], divided[corner], 0.0f, 0.0f, 1.0f, x3_effect_rgba(record->color));
            svProgramTexture(&vertices[corner], unit[corner], &record->offset[layer], perspective[corner], stScale);
        }
        x3_effect_draw(&state, X3_EFFECT_STRIP, vertices, 4);
    }
}

/* Draws one polygon pass (modes 13 and 14): every vertex through the clip matrix and divided by its own w, its texture
 * position kept with 1 / w, as a fan. Near-clips and rejects vertices behind the camera or with extreme projection. */
static void svProgramDrawPolygon(const SvQueuedRecord *record) {
    const float (*clip)[4] = (const float (*)[4])svProgramState.matrixA;
    SvNearClipVertex in[SV_POLYGON_VERTICES];
    SvNearClipVertex clipped[SV_POLYGON_VERTICES * 2];
    const SvNearClipVertex *poly;
    int polyCount;
    float divided[SV_POLYGON_VERTICES * 2][3];
    float polyQ[SV_POLYGON_VERTICES * 2];
    Zr2dVertex vertices[SV_POLYGON_VERTICES * 2];
    ZrState state;
    float stScale[2];
    int inNear = 0;
    int allFar = 1;
    int polyAllFar = 1;
    int i;

    if (record->vertexCount < 3 || record->vertexCount > SV_POLYGON_VERTICES) {
        return;
    }
    if (!x3_effect_state(&state, record->tex0[0], record->test[0], record->alpha[0], record->clamp, stScale)) {
        return;
    }
    for (i = 0; i < record->vertexCount; i++) {
        const float at[4] = {record->vertex[i].x, record->vertex[i].y, record->vertex[i].z, 1.0f};

        svProgramApply(in[i].clip, at, clip);
        if (!svClipFinite(in[i].clip)) {
            return;
        }
        in[i].uv[0] = record->texCoord[i].x;
        in[i].uv[1] = record->texCoord[i].y;
        in[i].uv[2] = record->texCoord[i].z;
        in[i].uv[3] = record->texCoord[i].w;
        if (in[i].clip[3] > SV_NEAR_MIN_W && in[i].clip[2] + in[i].clip[3] >= 0.0f) {
            inNear++;
        }
        if (!(in[i].clip[2] > in[i].clip[3])) {
            allFar = 0;
        }
    }
    if (inNear == 0 || allFar) {
        return;
    }
    if (inNear < record->vertexCount) {
        polyCount = svClipPolygonNear(clipped, in, record->vertexCount);
        poly = clipped;
    } else {
        polyCount = record->vertexCount;
        poly = in;
    }
    if (polyCount < 3) {
        return;
    }
    for (i = 0; i < polyCount; i++) {
        float q;

        if (!svClipFinite(poly[i].clip) || !(poly[i].clip[3] > SV_NEAR_MIN_W)) {
            return;
        }
        if (!(poly[i].clip[2] > poly[i].clip[3])) {
            polyAllFar = 0;
        }
        q = zgs_console_div(1.0f, poly[i].clip[3]);
        divided[i][0] = poly[i].clip[0] * q;
        divided[i][1] = poly[i].clip[1] * q;
        divided[i][2] = poly[i].clip[2] * q;
        polyQ[i] = q;
    }
    if (polyAllFar || !svProjectedVisible(divided, polyCount)) {
        return;
    }
    for (i = 0; i < polyCount; i++) {
        x3_effect_vertex(&vertices[i], divided[i], 0.0f, 0.0f, 1.0f, x3_effect_rgba(record->color));
        svProgramTexture(&vertices[i], poly[i].uv, &record->offset[0], polyQ[i], stScale);
    }
    x3_effect_draw(&state, X3_EFFECT_FAN, vertices, polyCount);
}

/* Runs the program of drawMode over the records of the batch, in their order, and empties the batch. */
static void svProgramRun(int drawMode) {
    int wideAnchorFill = 0;
    int coverBypass = 0;
    int i;

    if (x3_gRenderStateBlock.frame_width > ZR_GAME_WIDTH) {
        if ((drawMode == 3 || drawMode == 4) && !svRecordIsUiExcluded(x3_sefCurrentEffectRecord)) {
            if (svProgramWide2d) {
                wideAnchorFill = 1;
            } else if (svQueueCount > 1) {
                const float (*corners)[4] = (const float (*)[4])svProgramState.corners;
                float allMinX = 1.0e9f;
                float allMaxX = -1.0e9f;
                int totalCount = 0;
                int nonFullCount = 0;

                for (i = 0; i < svQueueCount; i++) {
                    float qMinX;
                    float qMaxX;

                    if (!svSprite2dXBounds((const float (*)[4])svQueue[i].matrix, &svQueue[i].position,
                                           &svQueue[i].point, &svQueue[i].scale, &svQueue[i].coords,
                                           svProgramScaleFirst, corners, svProgramView.scale.x, svProgramView.offset.x,
                                           svProgramView.scale.y, svProgramView.offset.y, &qMinX, &qMaxX)) {
                        continue;
                    }
                    if (qMinX < allMinX) {
                        allMinX = qMinX;
                    }
                    if (qMaxX > allMaxX) {
                        allMaxX = qMaxX;
                    }
                    totalCount++;
                    if (!(qMinX <= SV_WIDE_COVER_MARGIN && qMaxX >= (float)ZR_GAME_WIDTH - SV_WIDE_COVER_MARGIN)) {
                        nonFullCount++;
                    }
                }
                if (totalCount > 1 && nonFullCount > 0 && allMinX <= SV_WIDE_COVER_MARGIN &&
                    allMaxX >= (float)ZR_GAME_WIDTH - SV_WIDE_COVER_MARGIN) {
                    wideAnchorFill = 1;
                }
            }
        } else if (drawMode > 0 && drawMode <= 14 && drawMode != 3 && drawMode != 4 && svProgramVolumeWide) {
            coverBypass = 1;
        }
    }

    if (coverBypass) {
        x3_effect_view_set_cover_bypass(1);
    }
    for (i = 0; i < svQueueCount; i++) {
        if (drawMode == 13 || drawMode == 14) {
            svProgramDrawPolygon(&svQueue[i]);
        } else if (drawMode > 0 && drawMode < 13) {
            svProgramDrawQuad(&svQueue[i], drawMode, wideAnchorFill);
        }
    }
    if (coverBypass) {
        x3_effect_view_set_cover_bypass(0);
    }
    svQueueCount = 0;
}

/* The original sent the queued batch to vector unit 1: pendingCount quadwords from the first record of the batch on,
 * with the record count, the record size and lane z (svFogValue) in the first record. The records are already in
 * svQueue; the lane decides the order of the scale and the point for the whole batch. */
static void sv_emit_record_batch(int drawMode, int pendingCount, int recordCount, int quadwordsPerRecord,
                                 int fogValue) {
    (void)drawMode;
    (void)pendingCount;
    (void)recordCount;
    (void)quadwordsPerRecord;
    svProgramScaleFirst = fogValue != 0;
}

/* Sends the queued batch of pending_count quadwords that starts at the first record: the record count of the batch
 * goes into the first record (modes 13 and 14 hold polygons of their own size). */
void x3_svDrawListEmit(DrawListEntry *records, int pending_count) {
    DrawListEntry *header;
    int drawMode;
    int divisor;
    int countMinusOne;

    drawMode = svDrawMode;
    divisor = x3_svDrawModeTagTable[drawMode].recordQuadwords;
    header = (DrawListEntry *)(x3_svDrawList.list.entries + x3_svDrawList.list.begin_index);
    countMinusOne = pending_count - 1;
    if (drawMode == 13) {
        header->count_word = (pending_count - 8) / divisor;
        header->operand_a = divisor;
    } else if (drawMode == 14) {
        header->count_word = ((pending_count - 14) / divisor) >> 1;
        header->operand_a = divisor;
    } else {
        header->count_word = countMinusOne / divisor;
        header->operand_a = divisor;
    }
    sv_emit_record_batch(drawMode, pending_count, header->count_word, header->operand_a, records->operand_b);
}

/* Draws the batch: the program of drawMode over every record of it (svProgramRun). */
static void sv_emit_run_draw_program(int drawMode, unsigned int programAddress) {
    (void)programAddress;
    svProgramRun(drawMode);
}

/*
 * Flushes the queued draw records. Runs only with at least three queued,
 * _draw3D != 2 and svDrawMode > 0: it sends the records, runs the draw
 * program of the current mode, then starts the next batch with record 0x28.
 */
void x3_svDrawListFlush(int pending_count) {
    DrawListEntry *entry;

    if (pending_count >= 3 && x3__draw3D != SV_RENDER_3D_MODEL && svDrawMode > 0) {
        x3_svDrawListEmit((DrawListEntry *)(x3_svDrawList.list.entries + x3_svDrawList.list.begin_index), pending_count);
        sv_emit_run_draw_program(svDrawMode, x3_svDrawModeTagTable[svDrawMode].programAddress);
        entry = (DrawListEntry *)(x3_svDrawList.list.entries + x3_svDrawList.list.begin_index);
        x3_svDrawListAppend(SV_DRAW_LIST_FLUSH_CODE, entry->operand_a, entry->operand_b);
    }
}

void x3_svDrawListTryFlush(void) {
    int pending_count;

    pending_count = x3_svDrawList.list.end_index - x3_svDrawList.list.begin_index;
    if (pending_count >= SV_DRAW_LIST_FLUSH_THRESHOLD) {
        x3_svDrawListFlush(pending_count);
    }
}

/* The original sent its effect program (the static reference block) to the code memory of vector unit 1 here. The
 * port's program is the C code of this file (svProgramRun), so nothing is sent. */
void x3_svDrawSendStaticRef(void) {
}

/* The 2D view offset and view scale. */
extern Vector4 x3_gSvViewOffsetScale[2];
extern int x3_svEffectSceneFlag;
extern const Matrix4 x3_MMathUnitMatrix;
extern const Matrix4 x3_svUnitQuadCornerMatrix;
struct XglCamera *x3_xglStudioGetActiveCamera(void);

extern SvViewUpload x3_svViewUpload;
DrawListWithCapacity x3_svDrawList;

extern SefEffectRecord *x3_sefCurrentEffectRecord;

/* Takes the view setup as the program did: the screen scale and offset (z scaled by 1/16) and the texture corners of
 * the unit quad, and the clamp of the original's setup block (CLAMP_1 5: clamped in u and v), which the particles of
 * sdv.c draw with. The screen of a camera spans the picture's own width, the default screen of the 2D sprites
 * (_draw3D 1) the original picture. */
static void sv_emit_view_setup(const SvViewUpload *view) {
    svProgramView = *view;
    if (x3__draw3D == 1) {
        int anchor = ZR_ANCHOR_CENTRE;
        /* PORT: ce100_047.esd is the field DATABASE UPDATE notice, laid out at the left edge. */
        if (x3_sefCurrentEffectRecord != 0 && x3_sefCurrentEffectRecord->effectKey == 0x1006402Fu) {
            anchor = ZR_ANCHOR_LEFT;
        }
        x3_effect_view_set_screen(&view->scale.x, &view->offset.x, (float)X3_DRAW_ORIGIN_X, (float)X3_DRAW_ORIGIN_Y,
                                  anchor);
    } else {
        x3_effect_view_set_screen(&view->scale.x, &view->offset.x,
                                  2048.0f - (float)(x3_gRenderStateBlock.frame_width / 2),
                                  2048.0f - (float)(x3_gRenderStateBlock.frame_height / 2), ZR_ANCHOR_PICTURE);
    }
    x3_effect_view_set_clamp(5);
}

/* The picture the effects draw into, which the original's FRAME_1 register of the view packet named: the work page
 * (work_buffer_base) for the effect scene, the display page (display_buffer_base) otherwise. */
static void sv_emit_view_target(void) {
    unsigned int base;
    int page;

    if (x3_svEffectSceneFlag != 0) {
        base = x3_gRenderStateBlock.work_buffer_base;
    } else {
        base = x3_gRenderStateBlock.display_buffer_base;
    }
    page = x3_pageOfBase(base);
    if (page >= 0) {
        if (x3_pageTarget(page) && x3_svEffectSceneFlag != 0) {
            x3_pageMarkGlowDrawn();
        }
    }
}

/*
 * Sends the view frame: the target picture, then the view block svViewUpload (the unit rotation, the screen scale and
 * offset of the active camera or, in 3D mode 1, the defaults, and svUnitQuadCornerMatrix) and the view setup program.
 */
void x3_svUploadViewFrame(void) {
    XglCamera *camera;

    camera = x3_xglStudioGetActiveCamera();
    sv_emit_view_target();
    /* PORT: match the original's SCISSOR_1 from the camera's window (+0x60) so event letterbox bands
     * clip smoke, rain, sky and fire effects. Full-frame windows leave scissor off so wide-picture
     * effect_cover draws span the sides; vertical-only letterbox windows in 2D sprite mode span
     * horizontally after anchor placement while still clipping top and bottom bands. */
    if (camera != 0) {
        const Vector4 *window = &camera->screen.window.vector;
        int sx0 = (int)window->x;
        int sy0 = (int)window->y;
        int sx1 = (int)window->z;
        int sy1 = (int)window->w;
        int fullWidth = sx0 <= 0 && sx1 >= x3_gRenderStateBlock.frame_width;
        int fullHeight = sy0 <= 0 && sy1 >= x3_gRenderStateBlock.frame_height;

        if (sx1 > sx0 && sy1 > sy0 && !(fullWidth && fullHeight)) {
            if (x3__draw3D == 1 && fullWidth) {
                sx0 = -1024;
                sx1 = 1536;
            }
            x3_effect_view_set_scissor(1, sx0, sy0, sx1 - sx0, sy1 - sy0);
        } else {
            x3_effect_view_set_scissor(0, 0, 0, 0, 0);
        }
    } else {
        x3_effect_view_set_scissor(0, 0, 0, 0, 0);
    }
    Vu0CopyUnitMatrix(x3_svViewUpload.unitRotation, x3_MMathUnitMatrix);
    memcpy(x3_svViewUpload.viewMatrix, x3_svUnitQuadCornerMatrix, sizeof(Matrix4));
    if (x3__draw3D == 1) {
        x3_svViewUpload.scale = x3_gSvViewOffsetScale[1];
        x3_svViewUpload.offset = x3_gSvViewOffsetScale[0];
    } else {
        x3_svViewUpload.scale = camera->screen.screenScale;
        x3_svViewUpload.offset = camera->screen.screenOffset;
    }
    x3_svViewUpload.scale.z = x3_svViewUpload.scale.z * 0.0625f;
    x3_svViewUpload.scale.w = 0;
    x3_svViewUpload.offset.z = x3_svViewUpload.offset.z * 0.0625f;
    x3_svViewUpload.offset.w = 0;
    sv_emit_view_setup(&x3_svViewUpload);
}

/* Fills the draw state packet: a GIF tag with the 0xE register list, CLAMP, ZBUF and the ALPHA entry alphaTableIndex of
 * svAlphaTestTable. */
void x3_svDrawSetState(int clampEnable, int alphaTableIndex, int clampRepeat) {
    DrawStatePacket *statePacket;
    DrawStatePacket *statePacketAlias;
    u64 alphaData;

    statePacket = x3_svDrawStatePacket;
    statePacket->gif_tag = 0x1000000000008003ULL;
    statePacket->gif_registers = 0xE;
    if (clampEnable != 0 && clampRepeat == 0) {
        statePacket->clamp.data = 0;
    } else {
        statePacket->clamp.data = 5;
    }
    statePacketAlias = x3_svDrawStatePacket;
    statePacketAlias->clamp.address = 8;
    statePacketAlias->zbuf.data = 0x9880ULL << 17;
    statePacketAlias->zbuf.address = 78;
    alphaData = x3_svAlphaTestTable[alphaTableIndex];
    statePacketAlias->alpha.address = 66;
    statePacketAlias->alpha.data = alphaData;
}

/* Takes the state block as the program did (svProgramState): the clip matrix, the base matrix, the corner table and the
 * clamp of the records, which svProgramDrawQuad reads. The blend of the block is replaced by each record's own. */
static void sv_emit_draw_state(const DrawStatePacket *state) {
    svProgramState = *state;
    x3_effect_view_set_clip(&state->matrixA[0][0]);
}

/* Sends the draw state block, then runs the state program of the current mode (sprites or boards). Both programs took
 * the same block. */
void x3_svDrawSubmitMode(void) {
    if (x3__draw3D == SV_RENDER_3D_MODEL) {
        return;
    }
    sv_emit_draw_state(x3_svDrawStatePacket);
}

/* Clears the scratch type list svResourceTypeListScratch (no caller in this file). */
void x3_svImageListCreate(void) {
    memset(&x3_svResourceTypeListScratch, 0, sizeof(SvTypeList));
}

/* Frees every entry of a type list and resets its counters and kind. */
void x3_svImageListDestroy(SvTypeList *resourceTypeList) {
    int resourceEntryIndex;

    for (resourceEntryIndex = 0; resourceEntryIndex < SV_ENTRY_COUNT; resourceEntryIndex++) {
        if (resourceTypeList->entries[resourceEntryIndex].used != 0) {
            resourceTypeList->entries[resourceEntryIndex].used = 0;
        }
    }
    x3_effect_mapper_set((int)(resourceTypeList - x3_svResourceTypeLists), 0, 0);
    resourceTypeList->releaseWhenUnused = 0;
    resourceTypeList->vramCursor = resourceTypeList->vramStart;
    resourceTypeList->userCount = 0;
    resourceTypeList->file = 0;
    resourceTypeList->fileName[0] = 0;
    resourceTypeList->effectKey = 0;
}

/* Returns the index of the first unused entry of a type list, or -1 when all entries are in use. */
int x3_svImageListAlloc(SvTypeList *resourceTypeList) {
    int resourceEntryIndex;

    for (resourceEntryIndex = 0; resourceEntryIndex < SV_ENTRY_COUNT; resourceEntryIndex++) {
        if (resourceTypeList->entries[resourceEntryIndex].used == 0) {
            return resourceEntryIndex;
        }
    }
    return -1;
}

/* Returns the type list of one resource type (the lists in svResourceTypeLists, one 5084-byte list each). */
SvTypeList *x3_svGetTypeList(int resourceTypeId) {
    return &x3_svResourceTypeLists[resourceTypeId];
}

/* Returns the first used entry of a resource type whose type byte equals typeKey, or 0 when none matches. */
SvTypeListEntry *x3_svGetImageListItemSub(int resourceTypeId, unsigned int typeKey) {
    SvTypeList *resourceTypeList;
    SvTypeListEntry *entryCursor;
    int resourceEntryIndex;

    resourceTypeList = x3_svGetTypeList(resourceTypeId);
    entryCursor = resourceTypeList->entries;
    resourceEntryIndex = 0;
    while (resourceEntryIndex < SV_ENTRY_COUNT) {
        if (entryCursor->used != 0 && entryCursor->type == (unsigned char)typeKey) {
            return entryCursor;
        }
        entryCursor++;
        resourceEntryIndex++;
    }
    return 0;
}

/* Looks the list up with the type 0 for flag 0x100, else with the given type; a negative type returns 0. */
SvTypeListEntry *x3_svGetImageListItem(int resourceTypeId, unsigned int typeKey) {
    if ((typeKey & 0x100) != 0) {
        resourceTypeId = 0;
    }
    if (resourceTypeId < 0) {
        return 0;
    }
    return x3_svGetImageListItemSub(resourceTypeId, typeKey);
}

/* The original queued the image upload of one texture entry here (its format, base, width and size). The converter
 * makes those uploads offline (x3_effect.h), so nothing is sent. */
void x3_svLoadTexture(SvTypeListEntry *textureEntry) {
    (void)textureEntry;
}

/* The original queued the upload of a palette here (16x16 for 8-bit entries, 8x2 for 4-bit). The converter makes it
 * offline, so nothing is sent. */
void x3_svLoadClut(SvTypeListEntry *clutEntry) {
    (void)clutEntry;
}

/* The original sent FLUSH before the first texture of a type list, so the uploads waited for the draws before them.
 * The draws are made in order here. What remains is to note which list's pictures the texture area now holds next to
 * list 0 (x3_effect_mapper_uploaded). */
static void sv_emit_upload_flush(const SvTypeList *resourceTypeList) {
    x3_effect_mapper_uploaded((int)(resourceTypeList - x3_svResourceTypeLists));
}

/* Loads every image and CLUT entry of a list and returns the image count. */
int x3_svLoadImageList(SvTypeList *resourceTypeList) {
    int resourceEntryIndex;
    unsigned int imageCount;

    imageCount = 0;
    for (resourceEntryIndex = 0; resourceEntryIndex < SV_ENTRY_COUNT; resourceEntryIndex++) {
        if (resourceTypeList->entries[resourceEntryIndex].used) {
            if (resourceTypeList->entries[resourceEntryIndex].resourceKind == SV_RES_IMAGE) {
                if (imageCount == 0) {
                    sv_emit_upload_flush(resourceTypeList);
                }
                imageCount++;
                x3_svLoadTexture(&resourceTypeList->entries[resourceEntryIndex]);
            } else if (resourceTypeList->entries[resourceEntryIndex].resourceKind == SV_RES_CLUT) {
                x3_svLoadClut(&resourceTypeList->entries[resourceEntryIndex]);
            }
        }
    }
    return imageCount;
}

/* Returns the index of the lowest set bit of dimension from bit 1 up (its texture size exponent), or 0. */
static int svGetSizeBit(unsigned int dimension) {
    unsigned int mask;
    int bitIndex;

    mask = 2;
    bitIndex = 1;
    while (bitIndex < 32) {
        if ((dimension & mask) != 0) {
            return bitIndex;
        }
        mask <<= 1;
        bitIndex++;
    }
    return 0;
}

/*
 * Adds an image chunk to a type list: the entry takes the image's size, depth,
 * name and data, and the VRAM cursor advances by the storage the image takes.
 */
int x3_svAddImage(SvTypeList *resourceTypeList, SvImageBlob *image) {
    SvTypeListEntry *imageEntry;
    unsigned int width;
    unsigned int height;
    unsigned int storageSize;
    int resourceEntryIndex;

    resourceEntryIndex = x3_svImageListAlloc(resourceTypeList);
    if (resourceEntryIndex < 0) {
        return -1;
    }
    imageEntry = &resourceTypeList->entries[resourceEntryIndex];
    imageEntry->resourceKind = SV_RES_IMAGE;
    imageEntry->data = image + 1;
    imageEntry->typeFlags = image->typeFlags;
    imageEntry->used = 1;
    imageEntry->width = image->width;
    width = imageEntry->width;
    imageEntry->height = image->height;
    imageEntry->bitsPerPixel = image->bitsPerPixel;
    imageEntry->textureWidthExponent = svGetSizeBit(width);
    height = imageEntry->height;
    imageEntry->textureHeightExponent = svGetSizeBit(height);
    imageEntry->name = image->name;
    storageSize = image->pixelDataSize;
    if (image->bitsPerPixel == 4) {
        x3_u64 comparedHeight; /* height widened for the side comparisons */

        imageEntry->bufferWidthPixels = (short)image->width >> 1;
        comparedHeight = height;
        if (comparedHeight != width) {
            if (comparedHeight < width) {
                storageSize *= (width / height) >> 1;
            } else {
                storageSize *= (height / width) >> 1;
            }
        } else if (comparedHeight <= 16) {
            storageSize = SV_IMAGE_SQUARE_4BIT_VRAM;
        }
    } else {
        x3_u64 comparedHeight; /* height widened for the side comparisons */

        comparedHeight = height;
        if (comparedHeight != width) {
            if (comparedHeight < width) {
                storageSize *= (width / height) >> 1;
            } else {
                storageSize *= (height / width) >> 1;
            }
        }
        if (imageEntry->height > imageEntry->width) {
            imageEntry->bufferWidthPixels = (short)image->width * (int)height / (int)width;
        } else {
            imageEntry->bufferWidthPixels = image->width;
        }
    }
    imageEntry->basePointer = resourceTypeList->vramCursor >> 6;
    resourceTypeList->vramCursor += storageSize >> 2;
    return resourceEntryIndex;
}

/* Adds a CLUT chunk as a list entry and advances savedSize by 256 (8 bits per pixel) or 128. Returns the entry
 * index, or -1 when the list is full. */
int x3_svAddClut(SvTypeList *resourceTypeList, SvClutBlob *chunk) {
    SvTypeListEntry *clutEntry;
    int resourceEntryIndex;

    resourceEntryIndex = x3_svImageListAlloc(resourceTypeList);
    if (resourceEntryIndex < 0) {
        return -1;
    }
    clutEntry = &resourceTypeList->entries[resourceEntryIndex];
    clutEntry->data = chunk->data;
    clutEntry->used = 1;
    clutEntry->resourceKind = SV_RES_CLUT;
    clutEntry->typeFlags = chunk->typeFlags;
    clutEntry->width = chunk->width;
    clutEntry->height = chunk->height;
    clutEntry->bitsPerPixel = chunk->bitsPerPixel;
    clutEntry->textureWidthExponent = svGetSizeBit(clutEntry->width);
    clutEntry->textureHeightExponent = svGetSizeBit(clutEntry->height);
    clutEntry->bufferWidthPixels = (short)chunk->width * 4;
    clutEntry->name = chunk->name;
    clutEntry->basePointer = resourceTypeList->vramCursor >> 6;
    resourceTypeList->vramCursor += clutEntry->bitsPerPixel == 8 ? SV_CLUT_8BIT_BYTES : SV_CLUT_4BIT_BYTES;
    return resourceEntryIndex;
}

/* Adds a model resource as a list entry; returns its index, or -1 when the list is full. */
int x3_svAddModel(SvTypeList *resourceTypeList, SvResourceBlob *modelResource) {
    int resourceEntryIndex;
    SvTypeListEntry *modelEntry;

    resourceEntryIndex = x3_svImageListAlloc(resourceTypeList);
    if (resourceEntryIndex < 0) {
        return -1;
    }
    modelEntry = &resourceTypeList->entries[resourceEntryIndex];
    modelEntry->resourceKind = SV_RES_MODEL;
    modelEntry->name = modelResource->payload + 8;
    modelEntry->typeFlags = modelResource->typeFlags | 0x2000;
    modelEntry->data = modelResource + 1;
    modelEntry->used = 1;
    modelEntry->height = 0;
    modelEntry->width = 0;
    return resourceEntryIndex;
}

/* Adds a script resource as a list entry; returns its index, or -1 when the list is full. */
int x3_svAddScript(SvTypeList *resourceTypeList, SvResourceBlob *scriptResource) {
    int resourceEntryIndex;
    SvTypeListEntry *scriptEntry;

    resourceEntryIndex = x3_svImageListAlloc(resourceTypeList);
    if (resourceEntryIndex < 0) {
        return -1;
    }
    scriptEntry = &resourceTypeList->entries[resourceEntryIndex];
    scriptEntry->resourceKind = SV_RES_SCRIPT;
    scriptEntry->name = scriptResource->payload + 8;
    scriptEntry->typeFlags = scriptResource->typeFlags;
    scriptEntry->data = scriptResource + 1;
    scriptEntry->used = 1;
    scriptEntry->height = 0;
    scriptEntry->width = 0;
    return resourceEntryIndex;
}

/* A script resource: the header (chunk and script header) fills the first 0xC0 bytes, the script data follows. */
typedef struct SvScriptBlob {
    unsigned char unmodeled_00[0xC0];
    unsigned char data[0];
} SvScriptBlob;

/*
 * Adds a script resource to a type list: takes a free entry, marks it as a script and returns its index,
 * or -1 when the list is full.
 */
int x3_svAddScript2(SvTypeList *resourceTypeList, SvResourceBlob *scriptResource) {
    int resourceEntryIndex;
    SvTypeListEntry *scriptEntry;

    resourceEntryIndex = x3_svImageListAlloc(resourceTypeList);
    if (resourceEntryIndex < 0) {
        return -1;
    }
    scriptEntry = &resourceTypeList->entries[resourceEntryIndex];
    scriptEntry->resourceKind = SV_RES_SCRIPT;
    scriptEntry->name = scriptResource->payload + 8;
    scriptEntry->typeFlags = scriptResource->typeFlags;
    scriptEntry->data = ((SvScriptBlob *)scriptResource)->data;
    scriptEntry->used = 1;
    scriptEntry->height = 0;
    scriptEntry->width = 0;
    return resourceEntryIndex;
}

const DrawStateWords x3_gSvDrawStateTableA = {{0x3F800000BF800000ULL, 0x3F80000000000000ULL, 0x3F8000003F800000ULL,
                                            0x3F80000000000000ULL, 0xBF800000BF800000ULL, 0x3F80000000000000ULL,
                                            0xBF8000003F800000ULL, 0x3F80000000000000ULL}};
const DrawStateWords x3_gSvDrawStateTableB = {{0x00000000BF800000ULL, 0x3F8000003F800000ULL, 0x000000003F800000ULL,
                                            0x3F8000003F800000ULL, 0x00000000BF800000ULL, 0x3F800000BF800000ULL,
                                            0x000000003F800000ULL, 0x3F800000BF800000ULL}};
const DrawStateWords x3_gSvDrawStateTableC = {{0x3F80000000000000ULL, 0x3F800000BF800000ULL, 0x3F80000000000000ULL,
                                            0x3F8000003F800000ULL, 0xBF80000000000000ULL, 0x3F800000BF800000ULL,
                                            0xBF80000000000000ULL, 0x3F8000003F800000ULL}};
const DrawStateWords x3_gSvDrawStateTableD = {{0x42C80000C2C80000ULL, 0x3F80000000000000ULL, 0x42C8000042C80000ULL,
                                            0x3F80000000000000ULL, 0xC2C80000C2C80000ULL, 0x3F80000000000000ULL,
                                            0xC2C8000042C80000ULL, 0x3F80000000000000ULL}};
const Vector4 x3_gSvOriginPoint = {0.0f, 0.0f, 0.0f, 1.0f};
const u64 x3_gSvDefaultUvWords[2] = {0xC02A400000008000ULL, 0x0000525252521EEEULL};

/* Adds each chunk of a resource file to the list from firstResource on, until a kind 0 or an unknown kind. */
void x3_svAnalyzeChunk(SvTypeList *resourceTypeList, SvResourceBlob **firstResource) {
    SvResourceBlob *currentResource;

    currentResource = *firstResource;
    while (currentResource->kind != 0) {
        switch (currentResource->kind) {
        case 1:
        case 2: currentResource = currentResource + 1; continue;
        case SV_RES_IMAGE:
            x3_svAddImage(resourceTypeList, (SvImageBlob *)currentResource);
            currentResource = SV_CHUNK_NEXT(currentResource);
            continue;
        case SV_RES_CLUT:
            x3_svAddClut(resourceTypeList, (SvClutBlob *)currentResource);
            currentResource = SV_CHUNK_NEXT(currentResource);
            continue;
        case 7:
            x3_svAddImage(resourceTypeList, (SvImageBlob *)currentResource);
            currentResource = SV_CHUNK_NEXT(currentResource);
            continue;
        case SV_RES_MODEL:
        case 9:
            x3_svAddModel(resourceTypeList, currentResource);
            currentResource = SV_CHUNK_NEXT(currentResource);
            continue;
        case SV_RES_SCRIPT:
            x3_svAddScript(resourceTypeList, currentResource);
            currentResource = SV_CHUNK_NEXT(currentResource);
            continue;
        case 10:
            x3_svAddScript2(resourceTypeList, currentResource);
            currentResource = SV_CHUNK_NEXT(currentResource);
            continue;
        default: return;
        }
    }
}

/* Clears the 44 type lists of svResourceTypeLists and sets each one's storage size and capacity. */
void x3_svInitImageMapper(void) {
    int resourceTypeId;
    unsigned int typeListStorageBytes;
    int listCapacity;

    memset(x3_svResourceTypeLists, 0, 44 * sizeof(SvTypeList));
    svWideRecordStateResetAll();
    for (resourceTypeId = 0; resourceTypeId < 44; resourceTypeId++) {
        if (resourceTypeId == 0) {
            typeListStorageBytes = 0xE0000;
            listCapacity = 0x10000;
        } else {
            typeListStorageBytes = 0xF0000;
            listCapacity = 0x10000;
        }
        x3_svResourceTypeLists[resourceTypeId].vramStart = typeListStorageBytes;
        x3_svResourceTypeLists[resourceTypeId].vramCursor = typeListStorageBytes;
        x3_svResourceTypeLists[resourceTypeId].capacity = listCapacity;
        x3_svResourceTypeLists[resourceTypeId].userCount = 0;
        x3_effect_mapper_set(resourceTypeId, 0, 0);
    }
}

#define SV_FIRST_PART_LIST 4
#define SV_PART_LIST_COUNT 40

/*
 * Registers a resource file. A plain file becomes the type list `type`; in a file of nested lists every part chunk
 * (kinds 5 and 10) becomes the first free list from SV_FIRST_PART_LIST on.
 */
void x3_svRegisterResourceFile(int type, SvFileRequest *request) {
    SvResourceBlob *chunk;
    int partIndex;
    int part_no = 0;

    if (((request->size >> 28) & 3) != 3) {
        SvTypeList *list;

        list = x3_svGetTypeList(type);
        if (request->name != 0) {
            strcpy(list->fileName, request->name);
        } else {
            list->fileName[0] = 0;
        }
        list->effectKey = request->size;
        list->file = request->data;
        list->releaseWhenUnused = request->kind;
        x3_svAnalyzeChunk(list, &request->data);
        /* The file whose pictures the list's blocks name. */
        x3_effect_mapper_set(type, list->file, (unsigned int)list->vramStart >> 6);
        return;
    }
    chunk = request->data;
    while (chunk->kind != 0) {
        switch (chunk->kind) {
        case 1:
        case 2: chunk++; continue;
        case 5:
        case 10:
            chunk++;
            for (partIndex = 0; partIndex < SV_PART_LIST_COUNT; partIndex++) {
                if (x3_svResourceTypeLists[partIndex + SV_FIRST_PART_LIST].file == 0) {
                    break;
                }
            }
            if (partIndex != SV_PART_LIST_COUNT) {
                SvTypeList *list;
                SvFileRequest part;

                list = x3_svGetTypeList(partIndex + SV_FIRST_PART_LIST);
                part.size = request->size;
                part.name = request->name;
                part.data = chunk;
                part.kind = request->kind;
                if (part.name != 0) {
                    strcpy(list->fileName, part.name);
                } else {
                    list->fileName[0] = 0;
                }
                list->effectKey = request->size;
                list->file = chunk;
                x3_svAnalyzeChunk(list, &part.data);
                x3_effect_mapper_set_part(partIndex + SV_FIRST_PART_LIST, request->data, part_no, list->file,
                                          (unsigned int)list->vramStart >> 6);
            }
            part_no++;
            chunk = SV_CHUNK_NEXT(chunk);
            continue;
        case 3:
        case 4:
        case 6:
        case 7:
        case 9: chunk = SV_CHUNK_NEXT(chunk); continue;
        case 8:
        default: return;
        }
    }
}

/* One entry of the visible list svVisibleSlots: disabled is set for a resource slot, whose recordIndex is then
 * a sefResourceTable index, so svDrawEntriesByKind skips it. */
typedef struct SvDrawSlot {
    short recordIndex;
    short disabled;
    float depth; /* +0x4: the sort key, the record's clip depth */
} SvDrawSlot;

#undef SV_ENTRY_COUNT
#define SV_ENTRY_COUNT 0x100

void x3_svLoadDrawViewMatrix(void);
void x3_svBuildDrawStatePacket(void);
void x3_sefTransformClipPoint(Vector4 *out, const Vector4 *in);
/* The entry scale of an actor (the entry is found by the actor, sefFindEntryById). */
float x3_sefGetEntryScale(struct XenoActor *actor);
void x3_sefGetPosition(Vector4 *dest, const Vector4 *source, int kind);

/* A line (SefLineData of main/seft.h) as the draws read it. The header shorts in front of its key lists give: the kind
 * of the line (two before its first position key), its draw mode bits (one before its first angle key), the blend
 * of its points (two before its first alpha key) and the order of the scale and the point (one before its first part
 * key: 0 the point first, a positive value the scale first, a negative one no point at all). */
typedef SefLineData SvDrawItem;
#define SV_LINE_KIND(line) SEF_KEY_HEADER((line)->keys[0], -2)
#define SV_LINE_MODE(line) ((line)->angleKeys != 0 ? SEF_KEY_HEADER((line)->angleKeys, -1) : 0)
#define SV_LINE_SOURCE_KEY(line) ((line)->angleKeys != 0 ? SEF_KEY_HEADER((line)->angleKeys, -2) : 0)
#define SV_LINE_ALPHA_KIND(line) ((line)->alphaKeys != 0 ? SEF_KEY_HEADER((line)->alphaKeys, -2) : 0)
/* The flags of a line (its in-use word) and the image flags of its first image packet. */
#define SV_LINE_FLAGS(line) ((line)->inUse)
#define SV_LINE_IMAGE_FLAGS(line) ((line)->packets[0].flags)
/* Flags 0x8000 and 0x1 of the line together: its points are moved by the frame between two kinds. */
#define SV_LINE_FRAME_MOVED(line) ((SV_LINE_FLAGS(line) & 0x8001) == 0x8001)

void x3_svDrawScene2D(void);
void x3_svDrawSceneSprites(void);
void x3_sdvDrawAlters(int layer);

int x3_MMathIsVectorEqual(const Vector4 *first, const Vector4 *second);
float x3_MMathVectorDotProduct(const Vector4 *first, const Vector4 *second);
Vector4 *x3_MMathApplyMatrix(Vector4 *out, Matrix4 *matrix, const Vector4 *vector);
Matrix4 *x3_MMathMulMatrix(Matrix4 *out, Matrix4 *rhs, Matrix4 *lhs);
Matrix4 *x3_MMathScaleMatrix(Matrix4 *out, Matrix4 *matrix, const Vector4 *scale);
Matrix4 *x3_MMathScaleMatrixRotS(Matrix4 *out, Matrix4 *matrix, float scale);
struct XglCamera;

SefEffectRecord *x3_sefGetScheduler(void);
int x3_sefEffectFlagTest(int mask);

struct SefRecordOwner;

/* The fog override block sefSetFogOverride fills (the statics sefOverrideFlag and the two override vectors of sef.c,
 * one object in the original): the enabled word, four fog distances at +0x10 and the fog colour at +0x20. */
typedef struct SefFogOverride {
    int enabled;
    unsigned char unmodeled_04[0x10 - 0x04];
    float dist[4];
    Vector4 fogColor;
} SefFogOverride;

SefFogOverride *x3_sefGetFogOverrideBlock(void);

void x3_nmlModelSetAlphaReg(long long value);
void x3_nmlModelSetDrawMatrix(Matrix4 matrix);
void x3_nmlModelSetStencil(int enabled);
void x3_nmlModelSetFogCol(Vector4 *position);
void x3_nmlModelSetFogDist(float fogNear, float fogFar, float fogMin, float fogMax);

void x3_nmlModelSetScale(const Vector4 *src);
void x3_nmlModelSetSortOffset(float value);
void x3_nmlModelSetTexture(TxyBlock *block);
void x3_nmlModelSetTransparency(float value);
void x3_nmlModelSetZwrite(int enabled);
void x3_pxySetAnimTime(float value);
void x3_pxySetLightCopy(XglLightSet *light);
int x3_pxySubmitModel(PxyModelHeader *header);
void x3_vu0CurMatrixMulRight(Vector4 *rows);

void x3_vu0RotateCurrentZ(float angle);
void x3_vu0TransformPoint(Vector4 *point);
void x3_vu0CurMatrixMul(Matrix4 matrix);

static u64 svZTestWord;
/* The Z-test enable flag written by svSetZTestEnv. */
static int svZTestEnable;
/* The optional colour scale of the draw records (the alpha of the item is scaled by its w), null when unset. */
static const Vector4 *svColourScale;

void x3_svSortReset(void);

int x3_svDrawListBegin(int useFirst);
void x3_svDrawListAppend(int code, int operand_a, int operand_b);

void x3_svDrawListEmit(DrawListEntry *records, int pending_count);
void x3_svDrawListFlush(int pending_count);
void x3_svDrawListTryFlush(void);
void x3_svDrawSendStaticRef(void);

void x3_svDrawSubmitMode(void);

void x3_svLoadTexture(SvTypeListEntry *entry);
void x3_svLoadClut(SvTypeListEntry *entry);
int x3_svLoadImageList(SvTypeList *resourceTypeList);

/* The TEST_1 words svSetZTestEnv stores: Z test on (GEQUAL) and always pass. */
#define SV_ZTEST_ON 0x5000D
#define SV_ZTEST_OFF 0x3000D

void x3_sefInitClipViewVolume(void *clipVolume);

/* Draws the scene (see the definition). */
void x3_svDrawScene(void);

typedef struct SvDrawTagArea {
    u64 tags[4]; /* +0x00: the tags of the original's block */
    u64 tag;     /* +0x20: the TEST_1 value */
    u64 tagAddress;
    u64 zbuf[2];
} SvDrawTagArea;

/* The draw-state tag area: its tag at +0x20 starts as the ON word. */
extern SvDrawTagArea x3_svDrawStateTagArea;
void x3_svSetZTestEnv(int enable);

/* The upper per-lane clamp (255) of the scaled colour. */
extern Vector4 x3_svColourClampMax;

/* The point records of the lines (SefPoint of main/seft.h, the slots of sevGetPtAllocator2) as the draws read them:
 * the matrix, the position, the scale, the colour (its alpha 0 for a point that is not drawn), the two image packets
 * (the first image and the second one of a pair), the texture offsets of the two images (drift x and y, z and w),
 * the z angle (the sample of the angle track plus its value's z), the blend index (word1FC) and the point moved by
 * the rows (partValue). */
typedef SefPoint SvDrawState;
typedef SefPoint SvRenderItem;
typedef SefPoint SefDepthSlot;
typedef SefPoint SvPolygonRecord;
typedef SefPoint SvItemTransform;
#define SV_POINT_IMAGE(point) ((point)->packets.packet)
#define SV_POINT_SECOND_IMAGE(point) ((point)->packets.altPacket)
#define SV_POINT_BLEND(point) ((point)->word1FC)

void x3_svDrawListAppendSpriteRecord(SvDrawState *state, u64 alpha);
void x3_svDrawListAppendSpriteRecordPair(SvDrawState *state, u64 alpha);
void x3_svSetModelRenderState(SvRenderItem *item, Matrix4 *matrix, int sortKey);

/* Screen vertex written by svProjectVertex: x and y in 12.4 fixed point, then z and the clip flags. */
typedef struct SvScreenVertex {
    int x;
    int y;
    int z;
    int clipFlags;
} SvScreenVertex;

/* One unit of screen space is 16 subpixel steps (12.4 fixed point coordinates). */
#define SV_SUBPIXEL_STEPS 16.0f

/* A vertex of the two clip buffers: the vector, its components (element[3] holds the signed plane distance
 * while a plane is being clipped) and its raw words. */
typedef union SefClipVertex {
    Vector4 vector;
    float element[4];
    int word[4];
} SefClipVertex;

/* One vertex sefClipPolygon emits: the clipped position, then its texture coordinate. */
typedef struct SvClipVertex {
    Vector4 position;
    Vector4 texCoord;
} SvClipVertex;

int x3_sefClipPolygon(void *slot, Matrix4 *matrix, SvClipVertex *out);

/* The argument block the item draw and the sorted-line draw hand to the record builders, which read only quad: the
 * vector of the rows' scale (the point's scale), then two reference blocks and the draw-mode bits (-1 before the
 * first line). */
typedef struct SvDrawCall {
    Vector4 *quad;
    const void *texture;
    const void *uv;
    int mode;
} SvDrawCall;

/* The fixed TEST_1 data (0x31003) and alpha data (0x4A) of the first record of a pair. */
#define SV_TEST_FIXED_DATA 0x31003
#define SV_ALPHA_FIXED_DATA 0x4A

/* The record the effect is drawing (sef.c). */
extern SefEffectRecord *x3_sefCurrentEffectRecord;
extern int x3_svSceneFlags;

typedef struct SvLineSortKey {
    short lineIndex;
    short sortKey;
    short on; /* +0x04: the on flag of the EffectRequest layout; zero in the collected pairs */
} SvLineSortKey;

/* The pairs svCollectSortedLines gathers (the original kept them in the scratchpad): at most 32 lines of 32 slots. */
#define SV_SORTED_PAIR_LIMIT 1024
static SvLineSortKey svSortedPairs[SV_SORTED_PAIR_LIMIT];

/* The stencil words of svSetModelRenderState. */
extern const u64 svStencilTable[3];

/* Clears the image list of one resource type (through svImageListDestroy). */
void x3_svImageListRelease(int resourceTypeId) {
    SvTypeList *resourceTypeList;
    resourceTypeList = x3_svGetTypeList(resourceTypeId);
    x3_svImageListDestroy(resourceTypeList);
}

/* The original sent its mapper environment here (svMapperPacketEnv: a texture flush), so the draws after a switch of
 * the image mapper read the textures just loaded. The pictures of the port need no flush. */
static void sv_emit_mapper_env(void) {
}

/* Runs after every mapper switch. */
void x3_svRefMapperPacket(void) {
    sv_emit_mapper_env();
}

/* Selects the Z test: on (GEQUAL, always pass) or off; the flag and the draw-state word follow. */
void x3_svSetZTestEnv(int zTestEnable) {
    if (zTestEnable != 0) {
        x3_svDrawStateTagArea.tag = SV_ZTEST_ON;
    } else {
        x3_svDrawStateTagArea.tag = SV_ZTEST_OFF;
    }
    svZTestEnable = zTestEnable;
    svZTestWord = x3_svDrawStateTagArea.tag;
}

/* The two clip matrices sefInitClipViewVolume takes from a camera (the original kept them in vector registers): the
 * first for the second pass of sefClipViewVolumeA, the second for its first pass. */
static Matrix4 svClipMatrices[2];
/* The matrix sefTransformClipPoint applies (the camera's view matrix, set by sefCullSchedulerEntries; the original
 * kept it in vector registers too). */
static Matrix4 svClipTransform;

/* Takes the clip matrices of a camera volume (its plane set). */
void x3_sefInitClipViewVolume(void *clipVolume) {
    memcpy(svClipMatrices, clipVolume, sizeof(svClipMatrices));
}

/*
 * The clip test of an effect against the view volume: 0 (inside) in scene mode 0 (battle). Otherwise the point
 * (model's x, y and z, w 1) goes through the second clip matrix, and its x, y and z must each be below limit; then
 * through the first, with the same test. Returns 1 at the first lane that is not below limit (a lane that is not a
 * number included), else 0.
 */
int x3_sefClipViewVolumeA(const Vector4 *model, float limit) {
    Vector4 point;
    Vector4 clipped;

    if (((int)((x3_gSbStudioBlock[2] >> 2) & 3)) == 0) {
        return 0;
    }
    point = zgs_vec_with_w(zgs_vec_load(model), 1.0f);
    clipped = zgs_vec_apply(svClipMatrices[1], point);
    if (!(clipped.x < limit) || !(clipped.y < limit) || !(clipped.z < limit)) {
        return 1;
    }
    clipped = zgs_vec_apply(svClipMatrices[0], point);
    if (!(clipped.x < limit) || !(clipped.y < limit) || !(clipped.z < limit)) {
        return 1;
    }
    return 0;
}

/* The colour of a record: the point's integer colour, or, when a colour scale is set, that colour as floats times the
 * scale, with x, y and z limited to svColourClampMax, converted back to integers toward zero. */
static void svScaleColour(int out[4], const int colour[4]) {
    const Vector4 *scale = svColourScale;
    float lanes[4];

    if (scale == 0) {
        out[0] = colour[0];
        out[1] = colour[1];
        out[2] = colour[2];
        out[3] = colour[3];
        return;
    }
    lanes[0] = zgs_vec_from_fixed(colour[0], 0) * scale->x;
    lanes[1] = zgs_vec_from_fixed(colour[1], 0) * scale->y;
    lanes[2] = zgs_vec_from_fixed(colour[2], 0) * scale->z;
    lanes[3] = zgs_vec_from_fixed(colour[3], 0) * scale->w;
    lanes[0] = zgs_vec_min(lanes[0], x3_svColourClampMax.x);
    lanes[1] = zgs_vec_min(lanes[1], x3_svColourClampMax.y);
    lanes[2] = zgs_vec_min(lanes[2], x3_svColourClampMax.z);
    out[0] = zgs_vec_to_fixed(lanes[0], 0);
    out[1] = zgs_vec_to_fixed(lanes[1], 0);
    out[2] = zgs_vec_to_fixed(lanes[2], 0);
    out[3] = zgs_vec_to_fixed(lanes[3], 0);
}

/* The current matrix (x3_vu0CurrentMatrix) = matrix. */
static void svLoadCurrent(const Matrix4 matrix) {
    memcpy(x3_vu0CurrentMatrix, matrix, sizeof(Matrix4));
}

/* The current matrix = the identity rotation with point as row 3. */
static void svLoadCurrentAt(const Vector4 *point) {
    memcpy(x3_vu0CurrentMatrix, x3_vu0IdentityMatrix, sizeof(Vector4) * 3);
    zgs_vec_store(x3_vu0CurrentMatrix[3], zgs_vec_load(point));
}

/* Rows 0 to 3 of the current matrix times x, y, z and w of scale, all four lanes. */
static void svScaleCurrentRows(const Vector4 *scale) {
    zgs_vec_set_row(x3_vu0CurrentMatrix, 0, zgs_vec_scale(zgs_vec_row(x3_vu0CurrentMatrix, 0), scale->x));
    zgs_vec_set_row(x3_vu0CurrentMatrix, 1, zgs_vec_scale(zgs_vec_row(x3_vu0CurrentMatrix, 1), scale->y));
    zgs_vec_set_row(x3_vu0CurrentMatrix, 2, zgs_vec_scale(zgs_vec_row(x3_vu0CurrentMatrix, 2), scale->z));
    zgs_vec_set_row(x3_vu0CurrentMatrix, 3, zgs_vec_scale(zgs_vec_row(x3_vu0CurrentMatrix, 3), scale->w));
}

/* Rows 0 to 2 of the current matrix times x, y and z, all four lanes; row 3 is kept. */
static void svScaleCurrentRows3(float x, float y, float z) {
    zgs_vec_set_row(x3_vu0CurrentMatrix, 0, zgs_vec_scale(zgs_vec_row(x3_vu0CurrentMatrix, 0), x));
    zgs_vec_set_row(x3_vu0CurrentMatrix, 1, zgs_vec_scale(zgs_vec_row(x3_vu0CurrentMatrix, 1), y));
    zgs_vec_set_row(x3_vu0CurrentMatrix, 2, zgs_vec_scale(zgs_vec_row(x3_vu0CurrentMatrix, 2), z));
}

/* Rows 0 to 2 of the current matrix times x, y and z, lanes x, y and z only; lane w and row 3 are kept. */
static void svScaleCurrentRows3XYZ(float x, float y, float z) {
    zgs_vec_set_row(x3_vu0CurrentMatrix, 0, zgs_vec_scale_xyz(zgs_vec_row(x3_vu0CurrentMatrix, 0), x));
    zgs_vec_set_row(x3_vu0CurrentMatrix, 1, zgs_vec_scale_xyz(zgs_vec_row(x3_vu0CurrentMatrix, 1), y));
    zgs_vec_set_row(x3_vu0CurrentMatrix, 2, zgs_vec_scale_xyz(zgs_vec_row(x3_vu0CurrentMatrix, 2), z));
}

/* (1, 1, 1, 1), the vector a record takes instead of the point's scale when its image flags have 0x10. */
static Vector4 svOnes(void) {
    return zgs_vec_make(1.0f, 1.0f, 1.0f, 1.0f);
}

/* The texture offset of a record: drift x and y of the point (the primary image), or z and w (the second image). */
static Vector4 svPointOffset(const SefPoint *point, int secondary) {
    if (secondary) {
        return zgs_vec_make(point->drift.z, point->drift.w, 0.0f, 0.0f);
    }
    return zgs_vec_make(point->drift.x, point->drift.y, 0.0f, 0.0f);
}

/* The image's size as the texture coordinates of a record: (u, v, 0, 1). */
static Vector4 svImageCoords(const SefImagePacket *image) {
    return zgs_vec_make(image->scaledWidth, image->scaledHeight, 0.0f, 1.0f);
}

/* The z angle of a point: the sample of its angle track plus the z of the angle's value. */
static float svPointAngleZ(const SefPoint *point) {
    return point->angleCursor.track.sampled + point->angleCursor.value.z;
}

/*
 * The records of the draw programs (14 quadwords for one, 28 or 34 for a pair, 17 for a board) all began with the tag
 * of a textured, blended strip of four vertices (the quad corners of the state block through the record's matrix),
 * and the texture, test and blend words of the record. In a pair the first record drew the texture of the point's
 * second image with the test 0x31003 (alpha and depth tests always passing) and the blend 0x4A (the colour kept, only
 * the destination alpha written), and the second record blended the first image's texture by that destination alpha
 * (an svPairAlphaTable entry). Here each record is queued for the program of the batch (svQueue) with the values it
 * held, and the list's cursor moves on by the record's size as before.
 */

/* Sprite record (modes 1 to 4, and the pairs of kind A and B): queued with the colour (four integers, 0x80 = 1.0),
 * the position, the texture offset of each layer, the point moved by the rows, the image's size on each axis, the
 * scale of the rows and the matrix. */
static void sv_emit_sprite_record(int pair, u64 tex0, u64 test, u64 alpha, u64 pairTex0, u64 pairTest, u64 pairAlpha,
                                  const int colour[4], const Vector4 *position, Vector4 offset, Vector4 pairOffset,
                                  const Vector4 *point, const Vector4 *coords, const Vector4 *scale,
                                  const Matrix4 matrix) {
    SvQueuedRecord *record = svQueueNext();

    record->layers = pair ? 2 : 1;
    record->tex0[0] = tex0;
    record->test[0] = test;
    record->alpha[0] = alpha;
    record->tex0[1] = pairTex0;
    record->test[1] = pairTest;
    record->alpha[1] = pairAlpha;
    record->offset[0] = offset;
    record->offset[1] = pairOffset;
    memcpy(record->color, colour, sizeof(record->color));
    record->position = *position;
    record->point = *point;
    record->coords = *coords;
    record->scale = *scale;
    memcpy(record->matrix, matrix, sizeof(Matrix4));
}

/* Appends one sprite record (14 quadwords): the image's tex0, svZTestWord, the alpha word, the position, the colour
 * (scaled by svColourScale when set), the primary offset, the point vector, the coordinates (u, v, 0, 1), the scale
 * and the point's matrix. */
void x3_svDrawListAppendSpriteRecord(SvDrawState *state, u64 alpha) {
    int colour[4];
    Vector4 coords;

    svScaleColour(colour, state->color);
    coords = svImageCoords(SV_POINT_IMAGE(state));
    sv_emit_sprite_record(0, SV_POINT_IMAGE(state)->tex0, svZTestWord, alpha, 0, 0, 0, colour,
                          (const Vector4 *)&state->position, svPointOffset(state, 0), zgs_vec_origin(),
                          (const Vector4 *)&state->partValue, &coords, (const Vector4 *)&state->scale, state->matrix);
    x3_svDrawList.list.end_index += 14;
}

/* Appends a pair of sprite records (28 quadwords): the second image with the fixed test and blend, then the first
 * image with svZTestWord and the alpha argument. The colour goes to both, the secondary and primary offsets to the
 * first and second, the rest as svDrawListAppendSpriteRecord. */
void x3_svDrawListAppendSpriteRecordPair(SvDrawState *drawState, u64 alpha) {
    int colour[4];
    Vector4 coords;

    svScaleColour(colour, drawState->color);
    coords = svImageCoords(SV_POINT_IMAGE(drawState));
    sv_emit_sprite_record(1, SV_POINT_SECOND_IMAGE(drawState)->tex0, SV_TEST_FIXED_DATA, SV_ALPHA_FIXED_DATA,
                          SV_POINT_IMAGE(drawState)->tex0, svZTestWord, alpha, colour,
                          (const Vector4 *)&drawState->position, svPointOffset(drawState, 1),
                          svPointOffset(drawState, 0), (const Vector4 *)&drawState->partValue, &coords,
                          (const Vector4 *)&drawState->scale, drawState->matrix);
    x3_svDrawList.list.end_index += 28;
}

Vector4 *x3_MMathQuatToMatrix(Vector4 *outVector, const Vector4 *inputQuat);
/* The effect matrix, the effect scale vector, the transform order of a point (svTransformOrder) and the record matrix
 * pointer. */
extern Matrix4 x3_svEffectMatrix;
extern Vector4 x3_svEffectScaleVector;
extern int x3_svTransformOrder;
static Matrix4 *svRecordMatrix;

/* Builds the current matrix of one point: the fixed matrix svEffectMatrix, the record matrix svRecordMatrix (without
 * its translation when ignoreRecordTranslation is set) or the identity at point, times the point's matrix, then the
 * scale rows and the point vector in the order of svTransformOrder. useItemRows also replaces rows 0 to 2 by the rows
 * of the point's rotation quaternion, scaled, and applies the camera rows to the right. */
void x3_svBuildItemMatrix(Vector4 *point, SvItemTransform *transform, int useFixedMatrix, int useItemRows,
                          int ignoreRecordTranslation) {
    Vector4 rotationRows[4];

    if (useFixedMatrix != 0) {
        svLoadCurrent(x3_svEffectMatrix);
        x3_vu0TransformPoint(point);
        x3_vu0CurMatrixMul(transform->matrix);
        svScaleCurrentRows(&x3_svEffectScaleVector);
    } else {
        if (svRecordMatrix != 0) {
            if (ignoreRecordTranslation != 0) {
                memcpy(x3_vu0CurrentMatrix, *svRecordMatrix, sizeof(Vector4) * 3);
                zgs_vec_store(x3_vu0CurrentMatrix[3], zgs_vec_origin());
            } else {
                svLoadCurrent(*svRecordMatrix);
            }
            x3_vu0TransformPoint(point);
        } else {
            svLoadCurrentAt(point);
        }
        x3_vu0CurMatrixMul(transform->matrix);
    }
    if (x3_svTransformOrder != 0) {
        svScaleCurrentRows((const Vector4 *)&transform->scale);
        if (x3_svTransformOrder >= 0) {
            x3_vu0TransformPoint((Vector4 *)&transform->partValue);
        }
    } else {
        x3_vu0TransformPoint((Vector4 *)&transform->partValue);
        svScaleCurrentRows((const Vector4 *)&transform->scale);
    }
    if (useItemRows != 0) {
        x3_MMathQuatToMatrix(rotationRows, (const Vector4 *)&transform->row60);
        memcpy(x3_vu0CurrentMatrix, rotationRows, sizeof(Vector4) * 3);
        svScaleCurrentRows(&x3_svEffectScaleVector);
        svScaleCurrentRows((const Vector4 *)&transform->scale);
        x3_vu0CurMatrixMulRightAffine((Vector4 *)x3_sefCameraMatrix[0]);
    }
}

/* The light set the model points read (the vertex view block: gSefDefaultLightSet or gSvVertexViewVectors). */
extern void *x3_svCurrentVertexViewBlock;
static int svModelDrawFlags;
void x3_pxyAddRenderLevel(int level);

/* Sets the render state of one model point and submits it: the stencil word from svAlphaTestTable, the scaled colour
 * as the two ambient colours of the light set (x, y and z over 128, w as it is), the transparency, the flag bits, the
 * fog override, the sort offset (sortKey, the depth rank of the item, times -0.1), the scale and the submit. */
void x3_svSetModelRenderState(SvRenderItem *renderItem, Matrix4 *matrix, int sortKey) {
    u64 stencil;
    int scaledColour[4];
    XglLightSet *lightSet;
    SefImagePacket *part;
    SefFogOverride *fogOverride;
    int modelDrawFlags;
    float transparency;

    if (SV_POINT_BLEND(renderItem) == 0 && renderItem->color[3] == 0x80) {
        stencil = 0;
    } else {
        stencil = x3_svAlphaTestTable[SV_POINT_BLEND(renderItem)];
    }
    svScaleColour(scaledColour, renderItem->color);
    lightSet = x3_svCurrentVertexViewBlock;
    lightSet->ambientColor.x = zgs_vec_from_fixed(scaledColour[0], 0) * 0.0078125f;
    lightSet->ambientColor.y = zgs_vec_from_fixed(scaledColour[1], 0) * 0.0078125f;
    lightSet->ambientColor.z = zgs_vec_from_fixed(scaledColour[2], 0) * 0.0078125f;
    lightSet->ambientColor.w = zgs_vec_from_fixed(scaledColour[3], 0);
    lightSet->ambientColorLower = lightSet->ambientColor;

    /* Mutate global PXY next-model stencil state only when a model will actually be submitted so
     * null-texture effect points cannot leak stencil/subtractive blend onto subsequent models. */
    part = SV_POINT_IMAGE(renderItem);
    if (part != 0 && part->palette != 0 && part->image != 0) {
        if (stencil != 0) {
            x3_nmlModelSetStencil(stencil);
            x3_nmlModelSetAlphaReg(stencil);
        }
        modelDrawFlags = svModelDrawFlags;
        transparency = (unsigned int)renderItem->color[3] * 0.0078125f;
        x3_pxySetLightCopy(x3_svCurrentVertexViewBlock);
        {
            float animTime = (float)renderItem->age;

            if (zstep_active() && x3_StepShown < 1.0f && x3_sefEffectFlagTest(1) == 0 && renderItem->age > 0) {
                animTime -= 1.0f - x3_StepShown;
            }
            x3_pxySetAnimTime(animTime);
        }
        x3_nmlModelSetTexture((TxyBlock *)part->palette);
        x3_nmlModelSetDrawMatrix(*matrix);
        if (svColourScale != 0) {
            transparency *= svColourScale->w;
        }
        x3_nmlModelSetTransparency(transparency);
        if ((modelDrawFlags & 1) != 0) {
            x3_pxyAddRenderLevel(4);
        }
        if ((modelDrawFlags & 8) != 0) {
            x3_nmlModelSetZwrite(1);
        } else {
            x3_nmlModelSetZwrite(0);
        }
        if ((modelDrawFlags & 2) != 0) {
            x3_pxyAddRenderLevel(8);
        }
        if ((modelDrawFlags & 0x80) != 0) {
            x3_pxyAddRenderLevel(0x200);
        }
        if ((modelDrawFlags & 0x40) != 0) {
            x3_pxyAddRenderLevel(0x100);
        } else {
            fogOverride = x3_sefGetFogOverrideBlock();
            if (fogOverride->enabled != 0) {
                x3_nmlModelSetFogCol(&fogOverride->fogColor);
                x3_nmlModelSetFogDist(fogOverride->dist[0], fogOverride->dist[1], fogOverride->dist[2],
                                      fogOverride->dist[3]);
            }
        }
        if (sortKey > 0) {
            x3_nmlModelSetSortOffset(sortKey * -0.1f);
        }
        x3_nmlModelSetScale((const Vector4 *)&renderItem->scale);
        x3_pxySubmitModel((PxyModelHeader *)part->image);
    }
}

/* Projects a homogeneous vertex to the screen: divides by w, flags 0x8000 when the result lies outside the unit cube,
 * then applies the active camera's screen scale and offset. Returns the flags. */
int x3_svProjectVertex(SvScreenVertex *screenVertex, Matrix4 *matrix, const Vector4 *vector) {
    Vector4 clip;
    float invW;
    int clipFlags;
    XglCamera *camera;

    x3_MMathApplyMatrix(&clip, matrix, vector);
    invW = zgs_console_div(1.0f, clip.w);
    clip = zgs_vec_scale_xyz(clip, invW);
    if (clip.x < -1.0f || 1.0f < clip.x || clip.y < -1.0f || 1.0f < clip.y || clip.z < -1.0f || 1.0f < clip.z) {
        clipFlags = 0x8000;
    } else {
        clipFlags = 0;
    }
    screenVertex->clipFlags = clipFlags;
    camera = x3_xglStudioGetActiveCamera();
    /* x, y and z: clip * screen scale + screen offset * 1; w is kept. */
    clip.x = clip.x * camera->screen.screenScale.x + camera->screen.screenOffset.x * 1.0f;
    clip.y = clip.y * camera->screen.screenScale.y + camera->screen.screenOffset.y * 1.0f;
    clip.z = clip.z * camera->screen.screenScale.z + camera->screen.screenOffset.z * 1.0f;
    screenVertex->z = (int)clip.z;
    screenVertex->x = (int)(clip.x * SV_SUBPIXEL_STEPS);
    screenVertex->y = (int)(clip.y * SV_SUBPIXEL_STEPS);
    return screenVertex->clipFlags;
}

/* Signed distance of a point (its w) from a clip plane whose offset comes from MMathVectorDotProduct. */
f32 x3_sefClipPlaneDistance(Vector4 *plane, Vector4 *point) {
    return -(x3_MMathVectorDotProduct(plane, point) + plane->w);
}

/* Intersects the segment p1-p2 with a plane (one divide); writes the crossing point with w = 1:
 * p1 + (p1 - p2) * -(plane . p1 + plane.w) / (plane . (p1 - p2)), the dot products of x, y and z summed in that
 * order. */
void x3_sefClipEdgeToPlane(Vector4 *crossingPoint, const Vector4 *plane, const Vector4 *edgeStartPoint,
                           const Vector4 *edgeEndPoint) {
    Vector4 edge;
    float distance;
    float slope;
    float q;

    edge = zgs_vec_make(edgeStartPoint->x - edgeEndPoint->x, edgeStartPoint->y - edgeEndPoint->y,
                        edgeStartPoint->z - edgeEndPoint->z, 1.0f);
    distance = plane->x * edgeStartPoint->x + plane->y * edgeStartPoint->y;
    distance = distance + plane->z * edgeStartPoint->z;
    slope = plane->x * edge.x + plane->y * edge.y;
    slope = slope + plane->z * edge.z;
    distance = distance + plane->w;
    distance = 0.0f - distance;
    q = zgs_vec_quotient(distance, slope);
    edge.x = edge.x * q;
    edge.y = edge.y * q;
    edge.z = edge.z * q;
    edge.x = edge.x + edgeStartPoint->x;
    edge.y = edge.y + edgeStartPoint->y;
    edge.z = edge.z + edgeStartPoint->z;
    *crossingPoint = edge;
}

/* Clips the state block's quad, transformed by matrix, against the first five planes of the active camera's view
 * volume (Sutherland-Hodgman, two vertex buffers). Each surviving vertex goes to out as a pair: the position with
 * w = 1, then the first row of svUnitQuadCornerMatrix with x and y replaced by the position's projections on the
 * quad's two edges. The matrix becomes the current matrix. Returns the vertex count, 0 when the quad is degenerate
 * or clipped away. */
int x3_sefClipPolygon(void *drawSlot, Matrix4 *matrix, SvClipVertex *outVertices) {
    int vertexCounts[2];
    float edgeLengths[2];
    Vector4 corners[4];
    Vector4 edges[2];
    SefClipVertex clipBuffers[2][9];
    Vector4 cornerOffset;
    int planeIndex;
    XglCamera *camera;
    DrawStatePacket *drawPacket;
    Vector4 *planeVector;
    Vector4 *origin;
    Vector4 *outVertex;
    int clipBufferIndex;
    int nextClipBufferIndex;
    int packetCorner;
    int clipCount;
    int i;
    int nextVertex;

    (void)drawSlot;
    camera = x3_xglStudioGetActiveCamera();
    clipBufferIndex = 0;
    vertexCounts[1] = 0;
    vertexCounts[0] = 0;
    svLoadCurrent(*matrix);
    drawPacket = x3_svDrawStatePacket;
    /* the loop reads the packet corners in the order 0, 1, 3, 2 */
    for (i = 0; i < 4; i++) {
        if (i == 2) {
            packetCorner = 3;
        } else if (i == 3) {
            packetCorner = 2;
        } else {
            packetCorner = i;
        }
        corners[i] = zgs_vec_apply(x3_vu0CurrentMatrix, drawPacket->corners[packetCorner]);
        clipBuffers[clipBufferIndex][i].vector = corners[i];
    }
    vertexCounts[clipBufferIndex] = 4;
    origin = &corners[0];
    Vu0SubVectorXYZ(&edges[0], &corners[1], origin);
    Vu0SubVectorXYZ(&edges[1], &corners[3], origin);
    edgeLengths[0] = x3_MMathVectorDotProduct(&edges[0], &edges[0]);
    edgeLengths[1] = x3_MMathVectorDotProduct(&edges[1], &edges[1]);
    if (edgeLengths[0] == 0.0f || edgeLengths[1] == 0.0f) {
        return 0;
    }
    for (planeIndex = 0; planeIndex < 5; planeIndex++) {
        planeVector = &camera->volume[0].plane[planeIndex].vector;
        nextClipBufferIndex = clipBufferIndex ^ 1;
        for (i = 0; i < vertexCounts[clipBufferIndex]; i++) {
            clipBuffers[clipBufferIndex][i].element[3] =
                x3_sefClipPlaneDistance(planeVector, &clipBuffers[clipBufferIndex][i].vector);
        }
        clipCount = 0;
        for (i = 0; i < vertexCounts[clipBufferIndex]; i++) {
            nextVertex = (i + 1) % vertexCounts[clipBufferIndex];
            if (clipBuffers[clipBufferIndex][i].element[3] >= 0.0f) {
                clipBuffers[nextClipBufferIndex][clipCount++] = clipBuffers[clipBufferIndex][i];
                if (clipBuffers[clipBufferIndex][nextVertex].element[3] < 0.0f) {
                    x3_sefClipEdgeToPlane(&clipBuffers[nextClipBufferIndex][clipCount++].vector, planeVector,
                                          &clipBuffers[clipBufferIndex][i].vector,
                                          &clipBuffers[clipBufferIndex][nextVertex].vector);
                }
            } else if (clipBuffers[clipBufferIndex][nextVertex].element[3] >= 0.0f) {
                x3_sefClipEdgeToPlane(&clipBuffers[nextClipBufferIndex][clipCount++].vector, planeVector,
                                      &clipBuffers[clipBufferIndex][i].vector,
                                      &clipBuffers[clipBufferIndex][nextVertex].vector);
            }
        }
        vertexCounts[nextClipBufferIndex] = clipCount;
        clipBufferIndex = nextClipBufferIndex;
        if (clipCount < 3) {
            return 0;
        }
    }
    for (i = 0; i < vertexCounts[clipBufferIndex]; i++) {
        outVertex = &outVertices[i].position;
        outVertex[0] = clipBuffers[clipBufferIndex][i].vector;
        outVertex[0].w = 1.0f;
        outVertex[1] = zgs_vec_load(x3_svUnitQuadCornerMatrix[0]);
        Vu0SubVectorXYZ(&cornerOffset, &outVertex[0], origin);
        outVertex[1].x = x3_MMathVectorDotProduct(&cornerOffset, &edges[0]) / edgeLengths[0];
        outVertex[1].y = x3_MMathVectorDotProduct(&cornerOffset, &edges[1]) / edgeLengths[1];
    }
    return vertexCounts[clipBufferIndex];
}

/* The polygon flags and matrices of svDrawPolygonItem: the overlay flag (a pair), the battle-linked matrix of the
 * line and the axes mode. */
extern int x3_gSvPolygonOverlayEnabled;
static Matrix4 *svBattleLinkedMatrix;
static int svPolygonAxesMode;

/* One pass of a clipped polygon (modes 13 and 14): queued with its texture, test and blend words, its clamp (the
 * clamp register value of the state block), the colour (four integers, 0x80 = 1.0) and the cut vertices, each with
 * its texture position plus (offsetX, offsetY). The program draws it as a fan. */
static void sv_emit_polygon(u64 tex0, u64 test, u64 alpha, unsigned int clamp, const SvClipVertex *vertices,
                            int vertexCount, float offsetX, float offsetY, const int colour[4]) {
    SvQueuedRecord *record = svQueueNext();
    int i;

    record->layers = 1;
    record->tex0[0] = tex0;
    record->test[0] = test;
    record->alpha[0] = alpha;
    record->clamp = clamp;
    record->offset[0] = zgs_vec_make(offsetX, offsetY, 0.0f, 0.0f);
    memcpy(record->color, colour, sizeof(record->color));
    if (vertexCount > SV_POLYGON_VERTICES) {
        vertexCount = SV_POLYGON_VERTICES;
    }
    record->vertexCount = vertexCount;
    for (i = 0; i < vertexCount; i++) {
        record->vertex[i] = vertices[i].position;
        record->texCoord[i] = vertices[i].texCoord;
    }
}

/* Transforms a polygon point by its matrix, the global part scale, its scale and the image's size on the axes
 * svPolygonAxesMode picks, then the record and battle-linked matrices, clips the quad with sefClipPolygon and queues
 * it: the second image over the first when gSvPolygonOverlayEnabled is set, the first image alone otherwise. */
void x3_svDrawPolygonItem(SvPolygonRecord *polygonItem, Vector4 *position, SvDrawCall *drawCall, int scaled) {
    Matrix4 matrix;
    int clipCount;
    Vector4 axes;
    SvClipVertex clipVertices[9];
    int colour[4];
    SefImagePacket *polygonPart;
    unsigned int clamp;
    int axesMode;

    (void)drawCall;
    (void)scaled;
    polygonPart = SV_POINT_IMAGE(polygonItem);
    svLoadCurrentAt(position);
    x3_vu0CurMatrixMul(polygonItem->matrix);
    if (x3_gSdvCameraPartTransform.scaled != 0) {
        svScaleCurrentRows3(x3_gSdvCameraPartTransform.scale, x3_gSdvCameraPartTransform.scale,
                            x3_gSdvCameraPartTransform.scale);
    }
    if (x3_svTransformOrder != 0) {
        svScaleCurrentRows((const Vector4 *)&polygonItem->scale);
        if (x3_svTransformOrder >= 0) {
            x3_vu0TransformPoint((Vector4 *)&polygonItem->partValue);
        }
    } else {
        x3_vu0TransformPoint((Vector4 *)&polygonItem->partValue);
        svScaleCurrentRows((const Vector4 *)&polygonItem->scale);
    }
    axes = svOnes();
    axesMode = svPolygonAxesMode;
    if (axesMode == 5) {
        axes.x = polygonPart->scaledWidth;
        axes.y = polygonPart->scaledHeight;
    } else if (axesMode == 7) {
        axes.x = polygonPart->scaledWidth;
        axes.z = polygonPart->scaledHeight;
    } else {
        axes.y = polygonPart->scaledWidth;
        axes.z = polygonPart->scaledHeight;
    }
    svScaleCurrentRows(&axes);
    if (svRecordMatrix != 0) {
        x3_vu0CurMatrixMulRight((Vector4 *)*svRecordMatrix);
    }
    if (svBattleLinkedMatrix != 0) {
        x3_vu0CurMatrixMulRight((Vector4 *)*svBattleLinkedMatrix);
    }
    memcpy(matrix, x3_vu0CurrentMatrix, sizeof(Matrix4));
    clipCount = x3_sefClipPolygon(polygonItem, &matrix, clipVertices);
    if (clipCount == 0) {
        return;
    }
    svScaleColour(colour, polygonItem->color);
    clamp = (unsigned int)x3_svDrawStatePacket->clamp.data;
    if (x3_gSvPolygonOverlayEnabled != 0) {
        sv_emit_polygon(SV_POINT_SECOND_IMAGE(polygonItem)->tex0, SV_TEST_FIXED_DATA, SV_ALPHA_FIXED_DATA, clamp,
                        clipVertices, clipCount, polygonItem->drift.z, polygonItem->drift.w, colour);
        sv_emit_polygon(polygonPart->tex0, svZTestWord, x3_svPairAlphaTable[SV_POINT_BLEND(polygonItem)], clamp,
                        clipVertices, clipCount, polygonItem->drift.x, polygonItem->drift.y, colour);
        x3_svDrawList.list.end_index += (unsigned int)((clipCount * 3 + 6) * 2);
    } else {
        sv_emit_polygon(polygonPart->tex0, svZTestWord, x3_svAlphaTestTable[SV_POINT_BLEND(polygonItem)], clamp,
                        clipVertices, clipCount, polygonItem->drift.x, polygonItem->drift.y, colour);
        x3_svDrawList.list.end_index += (unsigned int)(clipCount * 3 + 6);
    }
}

/* The pivot of the global part scale of the line being drawn (the part transform's position or the point's parent
 * position), null when no part scale applies; while it is set the records also scale their matrix rows by the part
 * scale. */
static const Vector4 *svLinePivot;

/* The texture coordinates of a board record: the image's size placed by the draw mode (u in x and v in y for
 * xyMode, u in x and v in z for xzMode, u in y and v in z otherwise), the remaining lane 0 and w 1. */
static Vector4 svModeCoords(const SefImagePacket *image, int xyMode, int xzMode) {
    if (svDrawMode == xyMode) {
        return zgs_vec_make(image->scaledWidth, image->scaledHeight, 0.0f, 1.0f);
    }
    if (svDrawMode == xzMode) {
        return zgs_vec_make(image->scaledWidth, 0.0f, image->scaledHeight, 1.0f);
    }
    return zgs_vec_make(0.0f, image->scaledWidth, image->scaledHeight, 1.0f);
}

/* The rows of a board record: the point's matrix, rows 0 to 2 scaled on x, y and z by the part scale while a pivot
 * is set and by svEffectScaleVector when useScale is set. */
static void svBoardRows(const SefPoint *drawState, int useScale) {
    svLoadCurrent(drawState->matrix);
    if (svLinePivot != 0) {
        svScaleCurrentRows3XYZ(x3_gSdvCameraPartTransform.scale, x3_gSdvCameraPartTransform.scale,
                               x3_gSdvCameraPartTransform.scale);
    }
    if (useScale != 0) {
        svScaleCurrentRows3XYZ(x3_svEffectScaleVector.x, x3_svEffectScaleVector.y, x3_svEffectScaleVector.z);
    }
}

/* Appends one board record (17 quadwords): the first image's tex0, svZTestWord and the svAlphaTestTable entry, the
 * position, the primary offset, the colour (scaled by svColourScale when set), the point vector, the coordinates
 * placed by svDrawMode, the vector quad (all ones when the image's flags have 0x10) and the scaled matrix rows. */
void x3_svDrawListAppendRecordB(SvDrawState *drawState, Vector4 *point, SvDrawCall *drawCall, int useScale) {
    int colour[4];
    Vector4 coords;
    Vector4 quad;
    SefImagePacket *image;

    image = SV_POINT_IMAGE(drawState);
    svScaleColour(colour, drawState->color);
    coords = svModeCoords(image, 5, 7);
    if ((image->flags & 0x10) != 0) {
        quad = svOnes();
    } else {
        quad = *drawCall->quad;
    }
    svBoardRows(drawState, useScale);
    sv_emit_sprite_record(0, image->tex0, svZTestWord, x3_svAlphaTestTable[SV_POINT_BLEND(drawState)], 0, 0, 0, colour,
                          point, svPointOffset(drawState, 0), zgs_vec_origin(), (const Vector4 *)&drawState->partValue,
                          &coords, &quad, x3_vu0CurrentMatrix);
    x3_svDrawList.list.end_index += 17;
}

/* Appends a pair of board records (34 quadwords): the second image with the fixed test and blend, then the first image
 * with svZTestWord and the svPairAlphaTable entry. The rows are those of svDrawListAppendRecordB, then the
 * battle-linked matrix applied to the right. */
void x3_svDrawListAppendRecordBPair(SvDrawState *drawState, Vector4 *point, SvDrawCall *drawCall, int useScale) {
    int colour[4];
    Vector4 coords;

    svScaleColour(colour, drawState->color);
    coords = svModeCoords(SV_POINT_IMAGE(drawState), 6, 8);
    svBoardRows(drawState, useScale);
    if (svBattleLinkedMatrix != 0) {
        x3_vu0CurMatrixMulRight((Vector4 *)*svBattleLinkedMatrix);
    }
    sv_emit_sprite_record(1, SV_POINT_SECOND_IMAGE(drawState)->tex0, SV_TEST_FIXED_DATA, SV_ALPHA_FIXED_DATA,
                          SV_POINT_IMAGE(drawState)->tex0, svZTestWord, x3_svPairAlphaTable[SV_POINT_BLEND(drawState)],
                          colour, point, svPointOffset(drawState, 1), svPointOffset(drawState, 0),
                          (const Vector4 *)&drawState->partValue, &coords, drawCall->quad, x3_vu0CurrentMatrix);
    x3_svDrawList.list.end_index += 34;
}

/* The matrix of a kind A record: the current matrix from the fixed matrix (useFixedMatrix, scaled by
 * svEffectScaleVector), the record matrix or the identity at point, times the point's matrix. Rows 0 to 2 are scaled
 * by the part scale while a pivot is set, the point's point vector goes into row 3 before or after the scale by quad
 * as svTransformOrder says, and the battle-linked matrix applies to the right. Writes row 3 to position, then makes
 * matrix the base matrix of the state block turned about z by the point's z angle. */
static void svRecordAMatrix(SefPoint *drawState, Vector4 *point, const Vector4 *quad, int useFixedMatrix,
                            Vector4 *position, Matrix4 matrix) {
    float zRotation;

    if (useFixedMatrix != 0) {
        svLoadCurrent(x3_svEffectMatrix);
        x3_vu0TransformPoint(point);
        x3_vu0CurMatrixMul(drawState->matrix);
        svScaleCurrentRows(&x3_svEffectScaleVector);
    } else {
        if (svRecordMatrix != 0) {
            svLoadCurrent(*svRecordMatrix);
            x3_vu0TransformPoint(point);
        } else {
            svLoadCurrentAt(point);
        }
        x3_vu0CurMatrixMul(drawState->matrix);
    }
    if (svLinePivot != 0) {
        svScaleCurrentRows3(x3_gSdvCameraPartTransform.scale, x3_gSdvCameraPartTransform.scale,
                            x3_gSdvCameraPartTransform.scale);
    }
    if (x3_svTransformOrder != 0) {
        svScaleCurrentRows(quad);
        if (x3_svTransformOrder >= 0) {
            x3_vu0TransformPoint((Vector4 *)&drawState->partValue);
        }
    } else {
        x3_vu0TransformPoint((Vector4 *)&drawState->partValue);
        svScaleCurrentRows(quad);
    }
    if (svBattleLinkedMatrix != 0) {
        x3_vu0CurMatrixMulRight((Vector4 *)*svBattleLinkedMatrix);
    }
    *position = zgs_vec_load(x3_vu0CurrentMatrix[3]);
    zRotation = svPointAngleZ(drawState);
    svLoadCurrent(x3_svDrawStatePacket->baseMatrix);
    if (zRotation != 0.0f) {
        x3_vu0RotateCurrentZ(zRotation);
    }
    memcpy(matrix, x3_vu0CurrentMatrix, sizeof(Matrix4));
}

/* Appends one kind A record (14 quadwords): the first image's tex0, svZTestWord and the svAlphaTestTable entry, the
 * colour, the primary offset, the point vector, the coordinates (u, v, 0, 1), the vector quad (all ones when the
 * image's flags have 0x10) and the matrix of svRecordAMatrix. */
void x3_svDrawListAppendRecordA(SvDrawState *drawState, Vector4 *point, SvDrawCall *drawCall, int useFixedMatrix) {
    int colour[4];
    Vector4 coords;
    Vector4 quad;
    Vector4 position;
    Matrix4 matrix;
    SefImagePacket *image;

    image = SV_POINT_IMAGE(drawState);
    svScaleColour(colour, drawState->color);
    coords = svImageCoords(image);
    if ((image->flags & 0x10) != 0) {
        quad = svOnes();
    } else {
        quad = *drawCall->quad;
    }
    svRecordAMatrix(drawState, point, drawCall->quad, useFixedMatrix, &position, matrix);
    sv_emit_sprite_record(0, image->tex0, svZTestWord, x3_svAlphaTestTable[SV_POINT_BLEND(drawState)], 0, 0, 0, colour,
                          &position, svPointOffset(drawState, 0), zgs_vec_origin(),
                          (const Vector4 *)&drawState->partValue, &coords, &quad, matrix);
    x3_svDrawList.list.end_index += 14;
}

/* Appends a pair of kind A records (28 quadwords): the second image with the fixed test and blend, then the first
 * image with svZTestWord and the svPairAlphaTable entry, the rest as svDrawListAppendRecordA. */
void x3_svDrawListAppendRecordAPair(SvDrawState *drawState, Vector4 *point, SvDrawCall *drawCall, int useFixedMatrix) {
    int colour[4];
    Vector4 coords;
    Vector4 quad;
    Vector4 position;
    Matrix4 matrix;
    SefImagePacket *image;

    image = SV_POINT_IMAGE(drawState);
    svScaleColour(colour, drawState->color);
    coords = svImageCoords(image);
    if ((image->flags & 0x10) != 0) {
        quad = svOnes();
    } else {
        quad = *drawCall->quad;
    }
    svRecordAMatrix(drawState, point, drawCall->quad, useFixedMatrix, &position, matrix);
    sv_emit_sprite_record(1, SV_POINT_SECOND_IMAGE(drawState)->tex0, SV_TEST_FIXED_DATA, SV_ALPHA_FIXED_DATA,
                          image->tex0, svZTestWord, x3_svPairAlphaTable[SV_POINT_BLEND(drawState)], colour, &position,
                          svPointOffset(drawState, 1), svPointOffset(drawState, 0),
                          (const Vector4 *)&drawState->partValue, &coords, &quad, matrix);
    x3_svDrawList.list.end_index += 28;
}

/* Appends one part record (14 quadwords): the point's matrix rows (scaled by svEffectScaleVector when scaleRows is
 * set), the vertex (moved by the battle-linked matrix when one is set), the colour, the primary offset, the point
 * vector, the image's size and the vector quad (all ones when the image's flags have 0x10). */
void x3_svDrawListAppendPart(SvDrawState *drawState, const Vector4 *vertex, SvDrawCall *drawCall, int scaleRows) {
    int colour[4];
    Vector4 coords;
    Vector4 quad;
    Vector4 position;
    SefImagePacket *image;

    image = SV_POINT_IMAGE(drawState);
    svScaleColour(colour, drawState->color);
    coords = svImageCoords(image);
    if ((image->flags & 0x10) != 0) {
        quad = svOnes();
    } else {
        quad = *drawCall->quad;
    }
    svLoadCurrent(drawState->matrix);
    if (scaleRows != 0) {
        svScaleCurrentRows(&x3_svEffectScaleVector);
    }
    position = *vertex;
    if (svBattleLinkedMatrix != 0) {
        x3_MMathApplyMatrix(&position, svBattleLinkedMatrix, vertex);
    }
    sv_emit_sprite_record(0, image->tex0, svZTestWord, x3_svAlphaTestTable[SV_POINT_BLEND(drawState)], 0, 0, 0, colour,
                          &position, svPointOffset(drawState, 0), zgs_vec_origin(),
                          (const Vector4 *)&drawState->partValue, &coords, &quad, x3_vu0CurrentMatrix);
    x3_svDrawList.list.end_index += 14;
}

/* Appends a pair of kind A records (28 quadwords) like svDrawListAppendRecordAPair, placing the point directly: the
 * point is the position, and the matrix is the point's own, scaled per row by svEffectScaleVector when scaleRows is
 * set, then the battle-linked matrix applied to the right. */
void x3_svDrawListAppendStatePair(SvDrawState *drawState, Vector4 *point, SvDrawCall *drawCall, int scaleRows) {
    int colour[4];
    Vector4 coords;

    svScaleColour(colour, drawState->color);
    coords = svImageCoords(SV_POINT_IMAGE(drawState));
    svLoadCurrent(drawState->matrix);
    if (scaleRows != 0) {
        svScaleCurrentRows(&x3_svEffectScaleVector);
    }
    if (svBattleLinkedMatrix != 0) {
        x3_vu0CurMatrixMulRight((Vector4 *)*svBattleLinkedMatrix);
    }
    sv_emit_sprite_record(1, SV_POINT_SECOND_IMAGE(drawState)->tex0, SV_TEST_FIXED_DATA, SV_ALPHA_FIXED_DATA,
                          SV_POINT_IMAGE(drawState)->tex0, svZTestWord, x3_svPairAlphaTable[SV_POINT_BLEND(drawState)],
                          colour, point, svPointOffset(drawState, 1), svPointOffset(drawState, 0),
                          (const Vector4 *)&drawState->partValue, &coords, drawCall->quad, x3_vu0CurrentMatrix);
    x3_svDrawList.list.end_index += 28;
}

/*
 * Sets the scale of a part from its kind: kinds with flag 0x100 (or kinds 59 and 62) take the entry scale of
 * scaleActor100, kinds with flag 0x200 (or 61, 63, 64 and 65) that of scaleActor200. A scale other than 1 makes the
 * part matrix the scaled identity with the part's position in row 3. Returns partKindId.
 */
int x3_sefInitPartTransform(SefPartTransform *partTransform, int partKindId, struct XenoActor *scaleActor100,
                            struct XenoActor *scaleActor200) {
    float partScale = 1.0f;

    if ((partKindId & 0x100) != 0 || partKindId == 59 || partKindId == 62) {
        partScale = x3_sefGetEntryScale(scaleActor100);
    } else if ((partKindId & 0x200) != 0 || partKindId == 61 || partKindId == 63 || partKindId == 64 ||
               partKindId == 65) {
        partScale = x3_sefGetEntryScale(scaleActor200);
    }
    partTransform->scaled = 0;
    if (partScale != 1.0f) {
        partTransform->scale = partScale;
        partTransform->scaled = 1;
        partTransform->kind = partKindId;
        x3_sefGetPosition((Vector4 *)&partTransform->position, 0, partKindId);
        Vu0CopyUnitMatrix(partTransform->matrix, x3_MMathUnitMatrix);
        Vu0MMathSetTranslation(partTransform->matrix, &partTransform->position);
        partTransform->matrix[0][0] = partScale;
        partTransform->matrix[1][1] = partScale;
        partTransform->matrix[2][2] = partScale;
    }
    return partKindId;
}

/* Reads the kind of a line (kinds 16 and 17 take the word at +0x8A4 of the line instead) and passes it to
 * sefInitPartTransform. */
int x3_svInitItemDrawKind(SefPartTransform *partTransform, SvDrawItem *drawItem, struct XenoActor *scaleActor100,
                          struct XenoActor *scaleActor200) {
    int partKindId = SV_LINE_KIND(drawItem);

    if ((unsigned int)(partKindId - 16) < 2) {
        partKindId = (short)drawItem->reserved8A4;
    }
    return x3_sefInitPartTransform(partTransform, partKindId, scaleActor100, scaleActor200);
}

short x3_sefSelectRunThreshold(SefRunEntry *entries);
void x3_sefBuildKindPairFrame(Matrix4 *destination, Vector4 *pointAOut, Vector4 *pointBOut, int kindA, int kindB);
Matrix4 *x3_sefResolveKindPoint(Vector4 *dest, const Vector4 *source, int kind);
void x3_sefCopyMatrixMidpoint(Matrix4 *out, Matrix4 *in, Vector4 *basePosition, Vector4 *extraPosition);
/* Takes its kind bits as an int (the lead's ruling, sefGeometry.c still has const void *). */
void x3_sefGetSourceMatrix(void *matrix, int kindBits);

static Matrix4 *svViewMatrix;
static const Vector4 *svRecordScale;
static struct XenoActor *svRecordFlagOwner;
static int sSvDrawFlagsMode;
extern const DrawStateWords x3_gSvDrawStateTableA;
extern const DrawStateWords x3_gSvDrawStateTableB;
extern const DrawStateWords x3_gSvDrawStateTableC;
extern const DrawStateWords x3_gSvDrawStateTableD;
extern const Vector4 x3_gSvOriginPoint;
extern const u64 x3_gSvDefaultUvWords[2];
extern Vector4 x3_gSvScaleIdentityPair[2];
extern Matrix4 x3_gSvItemMatrixPair[2];
/* PORT: two camera-locked lineKind == 7 volume matrices on >4:3 frames:
 * - svVolumeMatrix43: X shrunk by 512/frame_width for 4:3/UI camera-locked elements (also mirrored
 *   in x3_gSvItemMatrixPair[1]).
 * - svVolumeMatrixWide: unshrunk x3_gSvVolumeProjectionMatrix, naturally spanning full widescreen.
 * - svItemMatrixLeft: left-anchored variant of svVolumeMatrix43 for ce100_047.esd (DATABASE UPDATE),
 *   whose 2D sprites anchor to ZR_ANCHOR_LEFT on >4:3 frames. */
static Matrix4 svVolumeMatrix43;
static Matrix4 svVolumeMatrixWide;
static Matrix4 svItemMatrixLeft;

static Matrix4 *svVolumeItemMatrix(const SefEffectRecord *record, int useWide) {
    if (record != 0 && (unsigned int)record->effectKey == 0x1006402Fu) {
        return &svItemMatrixLeft;
    }
    if (useWide && !svRecordIsUiExcluded(record)) {
        return &svVolumeMatrixWide;
    }
    return &svVolumeMatrix43;
}
extern Vector4 x3_gSvVertexViewVectors[24];

/* The position of a point moved by the part scale about pivot (pivot + (position - pivot) * scale on x, y and z),
 * then through frameMatrix (w taken as 1) when one is given. */
static Vector4 svScaleAboutPivot(const Vector4 *position, const Vector4 *pivot, const Matrix4 *frameMatrix) {
    Vector4 moved;
    float scale = x3_gSdvCameraPartTransform.scale;

    moved = *position;
    moved.x = moved.x - pivot->x;
    moved.y = moved.y - pivot->y;
    moved.z = moved.z - pivot->z;
    moved.x = moved.x * scale;
    moved.y = moved.y * scale;
    moved.z = moved.z * scale;
    moved.x = moved.x + pivot->x;
    moved.y = moved.y + pivot->y;
    moved.z = moved.z + pivot->z;
    if (frameMatrix != 0) {
        moved = zgs_vec_apply_point(*frameMatrix, moved);
    }
    return moved;
}

/* Row 3 of the part transform for the model points: the pivot, plus row 3 of the record matrix when one is set (x, y
 * and z). */
static void svSetPartTranslation(const Vector4 *pivot) {
    Vector4 row;

    row = zgs_vec_load(x3_gSdvCameraPartTransform.matrix[3]);
    if (svRecordMatrix != 0) {
        row.x = (*svRecordMatrix)[3][0] + pivot->x;
        row.y = (*svRecordMatrix)[3][1] + pivot->y;
        row.z = (*svRecordMatrix)[3][2] + pivot->z;
        row.w = (*svRecordMatrix)[3][3];
    } else {
        row = *pivot;
    }
    zgs_vec_store(x3_gSdvCameraPartTransform.matrix[3], row);
}

/* The original sent FLUSH after the last batch of a line, so the next line's state waited for its draws. The draws are
 * made in order here. */
static void sv_emit_line_end(void) {
}

/* Draws one line (sortKey is the depth rank of the sorted pairs, it only feeds the model sort offset): sets the draw
 * mode and state words from its flags, builds its matrices, then appends the record of each live point handle for the
 * current draw mode and flushes the list. */
void x3_svDrawImageItem(SvDrawItem *drawItem, int sortKey) {
    Matrix4 matrixRows;
    Matrix4 frameMatrix;
    Matrix4 sourceMatrix;
    Vector4 scaledPosition;
    SvDrawCall drawCall;
    Vector4 basePosition;
    Vector4 extraPosition;
    Vector4 localPosition;
    Vector4 workPosition;
    int i;
    int s19Bit3Flag;
    int hasPartScale;
    int wideModeMatch;
    int sourceFlag;
    int usesItemMatrix;
    int clipFlag;
    int s19Mask8;
    int pivotFlag;
    SefPoint *depthSlots;
    Matrix4 *itemMatrix;
    int s19;
    SefPoint *slot;
    SefPartTransform *cameraPart;
    const DrawStateWords *stateTable;
    Vector4 *slotPosition;
    short pointHandleSlot;
    int drawMode;
    int hasRecordMatrix;
    int isKind8;
    int drawState;
    int flagsMode;
    int showFlagged;
    int modeFlags;
    int imageFlags;
    int remainingRows;
    int sceneMode;
    int lineKind;
    SefLinkedContext *battleData;
    SefEffectRecord *effectRecord;

    drawMode = x3__draw3D;
    lineKind = SV_LINE_KIND(drawItem);
    isKind8 = lineKind == 8;
    modeFlags = SV_LINE_FLAGS(drawItem);
    wideModeMatch = SV_LINE_FRAME_MOVED(drawItem);
    sourceFlag = modeFlags & 0x20000;
    s19Bit3Flag = 0;
    hasPartScale = 0;
    flagsMode = modeFlags & 0x6;
    hasRecordMatrix = 0;
    if ((lineKind & 0x100) != 0) {
        hasRecordMatrix = svRecordMatrix != 0;
    }
    usesItemMatrix = lineKind == 3 || lineKind == 7;
    s19 = SV_LINE_MODE(drawItem);
    clipFlag = SV_LINE_IMAGE_FLAGS(drawItem) & 0x4000;
    pivotFlag = modeFlags & 0x1;
    showFlagged = x3_svSceneFlags & 0x2;
    s19Mask8 = 0;
    depthSlots = (SefPoint *)x3_sevGetPtAllocator2(0);
    stateTable = &x3_gSvDrawStateTableA;
    if (svRecordFlagOwner == 0) {
        flagsMode = 0;
    }
    x3_svTransformOrder = -1;
    sSvDrawFlagsMode = flagsMode;
    itemMatrix = 0;
    imageFlags = SV_LINE_IMAGE_FLAGS(drawItem);
    svModelDrawFlags = imageFlags & 0xCB;
    sceneMode = ((int)((x3_gSbStudioBlock[2] >> 2) & 3));
    if (sceneMode == 0 && SV_LINE_ALPHA_KIND(drawItem) != 0) {
        svModelDrawFlags |= 0x40;
    }
    if ((imageFlags & 0x10) != 0 && showFlagged == 0) {
        return;
    }
    if (drawMode == 1 && !isKind8) {
        return;
    }
    if (drawMode != 1 && isKind8) {
        return;
    }

    drawCall.texture = x3_svUnitQuadCornerMatrix;
    drawCall.uv = x3_gSvDefaultUvWords;
    drawCall.mode = s19;
    drawCall.quad = 0;
    svLinePivot = 0;
    cameraPart = &x3_gSdvCameraPartTransform;
    cameraPart->scaled = 0;
    if (hasRecordMatrix != 0) {
        hasRecordMatrix = x3_MMathIsVectorEqual(&x3_svEffectScaleVector, x3_gSvScaleIdentityPair) == 0 ? hasRecordMatrix : 0;
    }
    effectRecord = x3_sefCurrentEffectRecord;
    if (drawMode != 1) {
        if ((modeFlags & 0x2000) != 0) {
            x3_svInitItemDrawKind(cameraPart, drawItem, effectRecord->actors[0], effectRecord->actors[1]);
            hasPartScale = cameraPart->scaled;
        }
        if (wideModeMatch != 0) {
            x3_sefBuildKindPairFrame(&frameMatrix, &basePosition, &extraPosition, lineKind,
                                     x3_sefSelectRunThreshold((SefRunEntry *)drawItem->keys[0]));
            x3_sefCopyMatrixMidpoint(&frameMatrix, &frameMatrix, &basePosition, &extraPosition);
        }
    }

    if (drawMode == 1) {
        svDrawMode = clipFlag != 0 ? 4 : 3;
        stateTable = &x3_gSvDrawStateTableD;
    } else if (drawMode == 0) {
        if ((modeFlags & 0x80) != 0 || svZTestEnable == 0) {
            svZTestWord = SV_ZTEST_OFF;
        } else {
            svZTestWord = SV_ZTEST_ON;
        }
        if (drawCall.mode == 0) {
            drawState = clipFlag != 0 ? 2 : 1;
            svModelDrawFlags &= ~2;
            svDrawMode = drawState;
            svPolygonAxesMode = drawState;
        } else {
            if ((s19 & 1) != 0) {
                svDrawMode = 5;
            } else if ((s19 & 2) != 0) {
                svDrawMode = 7;
                stateTable = &x3_gSvDrawStateTableB;
            } else if ((s19 & 8) != 0) {
                svModelDrawFlags &= ~2;
                s19Bit3Flag = 1;
                svDrawMode = 11;
            } else {
                svDrawMode = 9;
                stateTable = &x3_gSvDrawStateTableC;
            }
            svPolygonAxesMode = svDrawMode;
            if ((svModelDrawFlags & 2) != 0) {
                svDrawMode = 13;
            }
            if (clipFlag != 0) {
                x3_gSvPolygonOverlayEnabled = 1;
                svDrawMode = svDrawMode + 1;
            } else {
                x3_gSvPolygonOverlayEnabled = 0;
            }
        }
    } else {
        s19Mask8 = s19 & 0x8;
        svDrawMode = 0;
        svPolygonAxesMode = 0;
        x3_svCurrentVertexViewBlock =
            ((imageFlags & 0x4) != 0) ? (void *)&x3_gSefDefaultLightSet : (void *)x3_gSvVertexViewVectors;
    }
    x3_svDrawStatePacket->stateWords = *stateTable;

    if (usesItemMatrix != 0) {
        int useWideVol = 0;

        if (lineKind == 7 && x3_gRenderStateBlock.frame_width > ZR_GAME_WIDTH && !svRecordIsUiExcluded(effectRecord)) {
            if (drawMode == SV_RENDER_3D_MODEL) {
                useWideVol = svProgramWideVol || sceneMode == 0;
            } else {
                useWideVol = svProgramWideVol && s19Bit3Flag == 0;
            }
        }
        itemMatrix = lineKind == 3 ? &x3_gSvItemMatrixPair[0] : svVolumeItemMatrix(effectRecord, useWideVol);
        Vu0CopyUnitMatrix(x3_svDrawStatePacket->baseMatrix, x3_MMathUnitMatrix);
        x3_MMathMulMatrix(&x3_svDrawStatePacket->matrixA, svViewMatrix, itemMatrix);
    } else {
        x3_MMathMulMatrix(&x3_svDrawStatePacket->baseMatrix, svViewMatrix, x3_sefCameraMatrix);
        if (hasRecordMatrix == 0) {
            x3_MMathScaleMatrix(&x3_svDrawStatePacket->baseMatrix, &x3_svDrawStatePacket->baseMatrix,
                                (const Vector4 *)&effectRecord->scale);
        }
        memcpy(x3_svDrawStatePacket->matrixA, *svViewMatrix, sizeof(Matrix4));
    }
    if (s19Bit3Flag != 0) {
        memcpy(x3_svDrawStatePacket->matrixA, *svViewMatrix, sizeof(Matrix4));
    } else if (svRecordMatrix != 0 && (svModelDrawFlags & 0x2) == 0) {
        if (hasRecordMatrix != 0) {
            x3_MMathMulMatrix(&x3_svDrawStatePacket->matrixA, &x3_svDrawStatePacket->matrixA, &x3_svEffectMatrix);
        } else {
            x3_MMathMulMatrix(&x3_svDrawStatePacket->matrixA, &x3_svDrawStatePacket->matrixA, svRecordMatrix);
        }
    }
    if (hasPartScale != 0 && (svModelDrawFlags & 0x2) == 0) {
        x3_MMathScaleMatrixRotS(&x3_svDrawStatePacket->baseMatrix, &x3_svDrawStatePacket->baseMatrix,
                                x3_gSdvCameraPartTransform.scale);
        x3_svDrawStatePacket->baseMatrix[3][3] = 1.0f;
    }
    if (drawItem->partKeys != 0) {
        x3_svTransformOrder = SEF_KEY_HEADER(drawItem->partKeys, -1);
    }
    if (sourceFlag != 0) {
        x3_sefGetSourceMatrix(&sourceMatrix, SV_LINE_SOURCE_KEY(drawItem));
        x3_sefResolveKindPoint((Vector4 *)sourceMatrix[3], 0, lineKind);
    }
    svBattleLinkedMatrix = 0;
    if ((flagsMode & 0x2) != 0) {
        battleData = x3_sefGetRequestKeys();
        svBattleLinkedMatrix = (Matrix4 *)battleData->kind256Matrix;
        if ((unsigned int)(svDrawMode - 5) < 6U) {
            x3_MMathMulMatrix(&x3_svDrawStatePacket->matrixA, &x3_svDrawStatePacket->matrixA, svBattleLinkedMatrix);
        }
    }
    if (svDrawMode != 0) {
        svProgramVolumeWide = usesItemMatrix != 0 && lineKind == 7 && s19Bit3Flag == 0 &&
                              x3_gRenderStateBlock.frame_width > ZR_GAME_WIDTH && svProgramWideVol &&
                              !svRecordIsUiExcluded(effectRecord);
        x3_svDrawSetState(modeFlags & 0x200, SV_LINE_ALPHA_KIND(drawItem), (signed char)drawItem->imageMode);
        x3_svDrawSubmitMode();
        x3_svDrawListAppend(SV_DRAW_LIST_FLUSH_CODE, 0, x3_svTransformOrder);
    }
    remainingRows = drawItem->pointCount;

    for (i = 0; i < SV_ENTRY_COUNT && remainingRows > 0; i++) {
        pointHandleSlot = drawItem->pointHandles[i];
        if (pointHandleSlot < 0) {
            continue;
        }
        slot = depthSlots + pointHandleSlot;
        remainingRows--;
        if (slot->color[3] == 0) {
            continue;
        }
        svColourScale = svRecordScale;
        if (drawMode != 2 && x3_sefEffectFlagTest(2) != 0 && SV_POINT_BLEND(slot) == 0) {
            svColourScale = &x3_gSvOriginPoint;
        }
        switch (drawMode) {
        case 2:
            if (SV_POINT_IMAGE(slot)->resourceKind != 6) {
                continue;
            }
            if (hasPartScale != 0) {
                Vector4 *position = (Vector4 *)&slot->position;
                if (pivotFlag != 0) {
                    Vu0SubVectorXYZ(&localPosition, position, &x3_gSdvCameraPartTransform.position);
                    x3_svBuildItemMatrix(&localPosition, slot, hasRecordMatrix, s19Mask8, 1);
                    zgs_vec_store(x3_gSdvCameraPartTransform.matrix[3], zgs_vec_load(&x3_gSdvCameraPartTransform.position));
                    svSetPartTranslation((const Vector4 *)&x3_gSdvCameraPartTransform.position);
                } else {
                    Vu0SubVectorXYZ(&localPosition, position, &slot->parentPosition);
                    x3_svBuildItemMatrix(&localPosition, slot, hasRecordMatrix, s19Mask8, 1);
                    svSetPartTranslation((const Vector4 *)&slot->parentPosition);
                }
                x3_vu0CurMatrixMulRight((Vector4 *)x3_gSdvCameraPartTransform.matrix);
            } else if (sourceFlag != 0) {
                x3_MMathApplyMatrix(&workPosition, &sourceMatrix, (const Vector4 *)&slot->position);
                x3_svBuildItemMatrix(&workPosition, slot, hasRecordMatrix, s19Mask8, 0);
            } else {
                x3_svBuildItemMatrix((Vector4 *)&slot->position, slot, hasRecordMatrix, s19Mask8, 0);
            }
            if (svBattleLinkedMatrix != 0) {
                x3_vu0CurMatrixMulRight((Vector4 *)*svBattleLinkedMatrix);
            }
            if (usesItemMatrix != 0) {
                x3_vu0CurMatrixMulRight((Vector4 *)*itemMatrix);
            }
            memcpy(matrixRows, x3_vu0CurrentMatrix, sizeof(Matrix4));
            x3_svSetModelRenderState(slot, &matrixRows, sortKey);
            break;
        case 1:
            if (SV_POINT_IMAGE(slot)->resourceKind != 4) {
                continue;
            }
            if (clipFlag != 0) {
                x3_svDrawListAppendSpriteRecordPair(slot, x3_svPairAlphaTable[SV_POINT_BLEND(slot)]);
            } else {
                x3_svDrawListAppendSpriteRecord(slot, x3_svAlphaTestTable[SV_POINT_BLEND(slot)]);
            }
            x3_svDrawListTryFlush();
            break;
        case 0:
            if (SV_POINT_IMAGE(slot)->resourceKind != 4) {
                continue;
            }
            drawCall.quad = (Vector4 *)&slot->scale;
            slotPosition = (Vector4 *)&slot->position;
            if (hasPartScale != 0) {
                if (pivotFlag != 0) {
                    svLinePivot = (const Vector4 *)&x3_gSdvCameraPartTransform.position;
                } else {
                    svLinePivot = (const Vector4 *)&slot->parentPosition;
                }
                scaledPosition = svScaleAboutPivot(slotPosition, svLinePivot, wideModeMatch != 0 ? &frameMatrix : 0);
                slotPosition = &scaledPosition;
            } else if (wideModeMatch != 0) {
                x3_MMathApplyMatrix(&scaledPosition, &frameMatrix, (const Vector4 *)&slot->position);
                slotPosition = &scaledPosition;
            } else if (sourceFlag != 0) {
                x3_MMathApplyMatrix(&scaledPosition, &sourceMatrix, (const Vector4 *)&slot->position);
                slotPosition = &scaledPosition;
            }
            if (drawCall.mode == 0) {
                if (clipFlag != 0) {
                    x3_svDrawListAppendStatePair(slot, slotPosition, &drawCall, hasRecordMatrix);
                } else {
                    x3_svDrawListAppendPart(slot, slotPosition, &drawCall, hasRecordMatrix);
                }
            } else {
                if (clipFlag != 0) {
                    if (svDrawMode == 12) {
                        x3_svDrawListAppendRecordAPair(slot, slotPosition, &drawCall, hasRecordMatrix);
                    } else if (svDrawMode == 14) {
                        x3_svDrawListFlush(x3_svDrawList.list.end_index - x3_svDrawList.list.begin_index);
                        x3_svDrawPolygonItem(slot, slotPosition, &drawCall, hasRecordMatrix);
                        x3_svDrawListFlush(x3_svDrawList.list.end_index - x3_svDrawList.list.begin_index);
                    } else {
                        x3_svDrawListAppendRecordBPair(slot, slotPosition, &drawCall, hasRecordMatrix);
                    }
                } else {
                    if (svDrawMode == 11) {
                        x3_svDrawListAppendRecordA(slot, slotPosition, &drawCall, hasRecordMatrix);
                    } else if (svDrawMode == 13) {
                        x3_svDrawListFlush(x3_svDrawList.list.end_index - x3_svDrawList.list.begin_index);
                        x3_svDrawPolygonItem(slot, slotPosition, &drawCall, hasRecordMatrix);
                        x3_svDrawListFlush(x3_svDrawList.list.end_index - x3_svDrawList.list.begin_index);
                    } else {
                        x3_svDrawListAppendRecordB(slot, slotPosition, &drawCall, hasRecordMatrix);
                    }
                }
            }
            x3_svDrawListTryFlush();
            break;
        }
    }
    x3_svDrawListFlush(x3_svDrawList.list.end_index - x3_svDrawList.list.begin_index);
    svProgramVolumeWide = 0;
    sv_emit_line_end();
}

/* Draws the lines of the depth buckets, from bucket 39 down to 0, that the scene flag selects: sets each line's draw
 * mode and state table, moves the matrices for camera-facing or frame-moved lines, and sends every point to the draw
 * helper of its mode. */
void x3_svDrawSortedLines(SefEffectRecord *effectRecord) {
    SvDrawCall drawRef;
    Matrix4 recordMatrix;
    Matrix4 frameMatrix;
    Vector4 framePointA;
    Vector4 framePointB;
    Vector4 movedPosition;
    int bucketIndex;
    int lastLineIndex;
    SefPoint *points;
    int pendingCount;
    unsigned short additiveBit;
    int partScaled;
    int useRawViewMatrix;
    int usesFrameMatrix;
    SvDrawItem *lineData;
    SvDepthNode *sortItem;
    SefPoint *slotState;
    Vector4 *position;
    Matrix4 *faceMatrix;
    const DrawStateWords *stateTable;
    const DrawStateWords *lastStateTable;
    short lineMode;
    short itemIndex;
    int facesCamera;
    int drawMode;
    int modeBit80;
    int lineKind;
    SefEffectRecord *currentRecord;

    (void)effectRecord;
    currentRecord = x3_sefCurrentEffectRecord;
    lastStateTable = 0;
    lastLineIndex = -1;
    points = (SefPoint *)x3_sevGetPtAllocator2(0);
    drawRef.uv = x3_gSvDefaultUvWords;
    drawRef.texture = x3_svUnitQuadCornerMatrix;
    drawRef.quad = 0;
    svDrawMode = 5;
    drawRef.mode = -1;
    svLinePivot = 0;
    x3_svDrawStatePacket->clamp.address = 8;
    x3_svDrawStatePacket->clamp.data = 5;
    pendingCount = 0;
    additiveBit = 0;
    partScaled = 0;
    stateTable = &x3_gSvDrawStateTableA;
    x3_MMathMulMatrix(&recordMatrix, svViewMatrix, x3_sefCameraMatrix);
    usesFrameMatrix = 0;
    for (bucketIndex = 39; bucketIndex >= 0; bucketIndex--) {
        sortItem = &x3_svDepthBuckets[bucketIndex];
        while (sortItem->next >= 0) {
            itemIndex = sortItem->next;
            sortItem = &x3_svDepthNodes[itemIndex];
            lineData = (SvDrawItem *)x3_sefGetLineAdr(sortItem->itemFlags);
            if (lineData == 0) {
                continue;
            }
            if (x3_svEffectSceneFlag != 0 && (SV_LINE_FLAGS(lineData) & 0x4000) == 0) {
                continue;
            }
            if (x3_svEffectSceneFlag == 0 && (SV_LINE_FLAGS(lineData) & 0x4000) != 0) {
                continue;
            }
            if (sortItem->itemFlags != lastLineIndex) {
                lastLineIndex = sortItem->itemFlags;
                lineKind = SV_LINE_KIND(lineData);
                facesCamera = 0;
                if (lineKind == 3 || lineKind == 7) {
                    facesCamera = 1;
                }
                additiveBit = SV_LINE_IMAGE_FLAGS(lineData) & 0x4000;
                lineMode = SV_LINE_MODE(lineData);
                drawRef.mode = lineMode;
                x3_gSdvCameraPartTransform.scaled = 0;
                partScaled = 0;
                useRawViewMatrix = 0;
                svLinePivot = 0;
                usesFrameMatrix = SV_LINE_FRAME_MOVED(lineData);
                if (usesFrameMatrix) {
                    x3_sefBuildKindPairFrame(&frameMatrix, &framePointA, &framePointB, lineKind,
                                             x3_sefSelectRunThreshold((SefRunEntry *)lineData->keys[0]));
                    x3_sefCopyMatrixMidpoint(&frameMatrix, &frameMatrix, &framePointA, &framePointB);
                }
                modeBit80 = SV_LINE_FLAGS(lineData) & 0x80;
                svModelDrawFlags = SV_LINE_IMAGE_FLAGS(lineData) & 2;
                if (modeBit80 != 0 || svZTestEnable == 0) {
                    svZTestWord = SV_ZTEST_OFF;
                } else {
                    svZTestWord = SV_ZTEST_ON;
                }
                if (pendingCount > 0) {
                    pendingCount = 0;
                    x3_svDrawListFlush(x3_svDrawList.list.end_index - x3_svDrawList.list.begin_index);
                }
                if (lineData->partKeys != 0) {
                    x3_svTransformOrder = SEF_KEY_HEADER(lineData->partKeys, -1);
                } else {
                    x3_svTransformOrder = -1;
                }
                if (lineMode == 0) {
                    drawMode = additiveBit ? 2 : 1;
                    svDrawMode = drawMode;
                    svPolygonAxesMode = drawMode;
                    stateTable = &x3_gSvDrawStateTableA;
                    svModelDrawFlags &= ~2;
                } else {
                    if (lineMode & 1) {
                        stateTable = &x3_gSvDrawStateTableA;
                        svDrawMode = 5;
                    } else if (lineMode & 2) {
                        svDrawMode = 7;
                        stateTable = &x3_gSvDrawStateTableB;
                    } else if (lineMode & 8) {
                        svDrawMode = 11;
                        stateTable = &x3_gSvDrawStateTableA;
                        useRawViewMatrix = 1;
                    } else {
                        svDrawMode = 9;
                        stateTable = &x3_gSvDrawStateTableC;
                    }
                    svPolygonAxesMode = svDrawMode;
                    if ((svModelDrawFlags & 2) != 0) {
                        svDrawMode = 13;
                    }
                    if (additiveBit) {
                        svDrawMode++;
                    }
                }
                if (lastStateTable != stateTable) {
                    lastStateTable = stateTable;
                    x3_svDrawStatePacket->stateWords = *lastStateTable;
                }
                if ((SV_LINE_FLAGS(lineData) & 0x2000) != 0) {
                    x3_svInitItemDrawKind(&x3_gSdvCameraPartTransform, lineData, currentRecord->actors[0],
                                          currentRecord->actors[1]);
                    partScaled = x3_gSdvCameraPartTransform.scaled;
                }
                if (facesCamera) {
                    if (lineKind == 3) {
                        faceMatrix = &x3_gSvItemMatrixPair[0];
                    } else {
                        int useWideVol = !useRawViewMatrix && x3_gRenderStateBlock.frame_width > ZR_GAME_WIDTH &&
                                         svProgramWideVol && !svRecordIsUiExcluded(currentRecord);
                        faceMatrix = svVolumeItemMatrix(currentRecord, useWideVol);
                    }
                    Vu0CopyUnitMatrix(x3_svDrawStatePacket->baseMatrix, x3_MMathUnitMatrix);
                    x3_MMathMulMatrix(&x3_svDrawStatePacket->matrixA, svViewMatrix, faceMatrix);
                } else {
                    memcpy(x3_svDrawStatePacket->baseMatrix, recordMatrix, sizeof(Matrix4));
                    x3_MMathScaleMatrix(&x3_svDrawStatePacket->baseMatrix, &x3_svDrawStatePacket->baseMatrix,
                                        (const Vector4 *)&currentRecord->scale);
                    memcpy(x3_svDrawStatePacket->matrixA, *svViewMatrix, sizeof(Matrix4));
                }
                if (useRawViewMatrix) {
                    memcpy(x3_svDrawStatePacket->matrixA, *svViewMatrix, sizeof(Matrix4));
                } else if (svRecordMatrix != 0 && (svModelDrawFlags & 2) == 0) {
                    x3_MMathMulMatrix(&x3_svDrawStatePacket->matrixA, &x3_svDrawStatePacket->matrixA, svRecordMatrix);
                }
                if (partScaled && (svModelDrawFlags & 2) == 0) {
                    x3_MMathScaleMatrixRotS(&x3_svDrawStatePacket->baseMatrix, &x3_svDrawStatePacket->baseMatrix,
                                            x3_gSdvCameraPartTransform.scale);
                    x3_svDrawStatePacket->baseMatrix[3][3] = 1.0f;
                }
                svProgramVolumeWide = facesCamera && lineKind == 7 && !useRawViewMatrix &&
                                      x3_gRenderStateBlock.frame_width > ZR_GAME_WIDTH && svProgramWideVol &&
                                      !svRecordIsUiExcluded(currentRecord);
                x3_svDrawSetState(SV_LINE_FLAGS(lineData) & 0x200, SV_LINE_ALPHA_KIND(lineData),
                                  (signed char)lineData->imageMode);
                x3_svDrawSubmitMode();
                x3_svDrawListAppend(SV_DRAW_LIST_FLUSH_CODE, 0, x3_svTransformOrder);
            }
            slotState = &points[sortItem->itemId];
            if (SV_POINT_IMAGE(slotState)->resourceKind != 4) {
                continue;
            }
            position = (Vector4 *)&slotState->position;
            if (partScaled) {
                if ((SV_LINE_FLAGS(lineData) & 1) != 0) {
                    svLinePivot = (const Vector4 *)&x3_gSdvCameraPartTransform.position;
                } else {
                    svLinePivot = (const Vector4 *)&slotState->parentPosition;
                }
                movedPosition = svScaleAboutPivot(position, svLinePivot, usesFrameMatrix ? &frameMatrix : 0);
                position = &movedPosition;
            } else if (usesFrameMatrix) {
                x3_MMathApplyMatrix(&movedPosition, &frameMatrix, position);
                position = &movedPosition;
            }
            drawRef.quad = (Vector4 *)&slotState->scale;
            if (drawRef.mode == 0) {
                if (additiveBit) {
                    x3_svDrawListAppendStatePair(slotState, position, &drawRef, 0);
                } else {
                    x3_svDrawListAppendPart(slotState, position, &drawRef, 0);
                }
            } else if (additiveBit) {
                if (svDrawMode == 12) {
                    x3_svDrawListAppendRecordAPair(slotState, position, &drawRef, 0);
                } else if (svDrawMode == 14) {
                    x3_svDrawListFlush(x3_svDrawList.list.end_index - x3_svDrawList.list.begin_index);
                    x3_svDrawPolygonItem(slotState, position, &drawRef, 0);
                    x3_svDrawListFlush(x3_svDrawList.list.end_index - x3_svDrawList.list.begin_index);
                } else {
                    x3_svDrawListAppendRecordBPair(slotState, position, &drawRef, 0);
                }
            } else if (svDrawMode == 11) {
                x3_svDrawListAppendRecordA(slotState, position, &drawRef, 0);
            } else if (svDrawMode == 13) {
                x3_svDrawListFlush(x3_svDrawList.list.end_index - x3_svDrawList.list.begin_index);
                x3_svDrawPolygonItem(slotState, position, &drawRef, 0);
                x3_svDrawListFlush(x3_svDrawList.list.end_index - x3_svDrawList.list.begin_index);
            } else {
                x3_svDrawListAppendRecordB(slotState, position, &drawRef, 0);
            }
            pendingCount++;
            x3_svDrawListTryFlush();
        }
    }
    x3_svDrawListFlush(x3_svDrawList.list.end_index - x3_svDrawList.list.begin_index);
    svProgramVolumeWide = 0;
}

/* Adds each drawn point of the pairs' lines to the depth sort, with the z of its position through viewMatrix as
 * depth. Returns the summed point count. */
int x3_svSortLineSlotsByDepth(SefEffectRecord *effectRecord, SvLineSortKey *sortPairs, int sortPairCount,
                              Matrix4 *viewMatrix) {
    SefPoint *points;
    SvDrawItem *lineItem;
    SefPoint *depthSlot;
    SefImagePacket *image;
    int showFlagged;
    int lineTotal;
    int pointSlotIndex;
    int lineIndex;
    int pairIndex;
    int slotIndex;
    Vector4 depthVector;

    (void)effectRecord;
    points = (SefPoint *)x3_sevGetPtAllocator2(0);
    lineTotal = 0;
    showFlagged = x3_svSceneFlags & 2;
    x3_svSortReset();
    for (pairIndex = 0; pairIndex < sortPairCount; pairIndex++) {
        lineIndex = sortPairs[pairIndex].lineIndex;
        lineItem = (SvDrawItem *)x3_sefGetLineAdr(lineIndex);
        if (lineItem->count == 0 || SV_LINE_KIND(lineItem) == 8) {
            continue;
        }
        lineTotal += lineItem->count;
        for (slotIndex = 0; slotIndex < SEF_LINE_PARTICLE_COUNT; slotIndex++) {
            pointSlotIndex = lineItem->pointHandles[slotIndex];
            if (pointSlotIndex < 0) {
                continue;
            }
            depthSlot = &points[pointSlotIndex];
            image = SV_POINT_IMAGE(depthSlot);
            if ((image->flags & 0x10) != 0 && showFlagged == 0) {
                continue;
            }
            if (image->resourceKind != 4) {
                continue;
            }
            if (depthSlot->color[3] == 0) {
                continue;
            }
            depthVector = zgs_vec_apply(*viewMatrix, zgs_vec_load(&depthSlot->position));
            x3_svDepthListInsert(pointSlotIndex, lineIndex, depthVector.z);
        }
    }
    return lineTotal;
}

/* The requests of a record (sefRibbon.c): an EffectRequest is a line index, a kind and an on flag, as SvLineSortKey. */
struct EffectRequest;
int x3_sefWriteEffectRequests(int id, struct EffectRequest *requests, int count);

/* Gathers the line index and sort key of every line of the active effect slots of a record into sortedPairs, lets
 * sefWriteEffectRequests add the requests of the record, sorts the pairs by ascending sort key and returns their
 * count. */
int x3_svCollectSortedLines(SefEffectRecord *schedulerEntry, SvLineSortKey *sortedPairs) {
    SefEffectSlot *effectSlot;
    SvDrawItem *lineItem;
    SvLineSortKey *later;
    SvLineSortKey swapPair;
    int showFlagged;
    int pairCount;
    int i;
    int j;

    showFlagged = x3_svSceneFlags & 2;
    pairCount = 0;
    for (j = 0; j < 32; j++) {
        effectSlot = x3_sefGetEffectSlot(schedulerEntry->slotIds[j]);
        if (effectSlot == 0 || !(effectSlot->flags & 0x80000000)) {
            continue;
        }
        for (i = 0; i < 32; i++) {
            if (effectSlot->lineHandles[i] < 0) {
                continue;
            }
            lineItem = (SvDrawItem *)x3_sefGetLineAdr(effectSlot->lineHandles[i]);
            if (lineItem->pointCount == 0) {
                continue;
            }
            if ((SV_LINE_IMAGE_FLAGS(lineItem) & 0x10) && showFlagged == 0) {
                continue;
            }
            if (pairCount >= SV_SORTED_PAIR_LIMIT) {
                continue;
            }
            sortedPairs[pairCount].lineIndex = effectSlot->lineHandles[i];
            sortedPairs[pairCount].sortKey = (signed char)effectSlot->lineTags[i];
            sortedPairs[pairCount].on = 0;
            pairCount++;
        }
    }
    pairCount = x3_sefWriteEffectRequests(schedulerEntry->recordIndex, (struct EffectRequest *)sortedPairs, pairCount);
    for (i = 0; i < pairCount - 1; i++) {
        for (j = i + 1; j < pairCount; j++) {
            later = &sortedPairs[j];
            if (later->sortKey < sortedPairs[i].sortKey) {
                swapPair = sortedPairs[i];
                sortedPairs[i] = *later;
                *later = swapPair;
            }
        }
    }
    return pairCount;
}

/* Copies the active camera's view matrix (volume 0) into the clip matrix of the draw-state block. */
void x3_svLoadDrawViewMatrix(void) {
    XglCamera *camera;

    camera = x3_xglStudioGetActiveCamera();
    memcpy(x3_svDrawStatePacket->matrixA, camera->volume[0].viewMatrix, sizeof(Matrix4));
}

/* Sends the draw-state block (sdv.c sends it before its alters): the program takes its clip matrix, base matrix,
 * corner table and clamp. */
void x3_svBuildDrawStatePacket(void) {
    sv_emit_draw_state(x3_svDrawStatePacket);
}

static struct XenoActor *svRecordOwnedObject;
void x3_sefFillRequestKeyBlock(struct XenoActor *source, struct XenoActor *target, struct XenoActor *actor0,
                               struct XenoActor *actor1, struct XenoActor *actor2, struct XenoActor *actor3);
extern Matrix4 x3_svEffectScaledMatrix;
static int svLineEffectPending;
int x3_sefBuildEffectMatrix(const Vector4 *rotation, const Vector4 *translation, const Vector4 *scale,
                            Matrix4 *effectMatrix);
void x3_sefRibbonDraw(unsigned int emitterIndex, int *lastResourceType);

/* PORT: returns 1 when the 2D sprite lines (lineKind == 8) of one effect record contain multiple
 * quads (at least one partial-width, including mixes of 1 full-width veil + 1 partial-width slash
 * or flash) whose combined horizontal span covers the full 4:3 width (minX <= 24 && maxX >= 488). */
static int svRecordIsMultiQuadWide2d(const SvLineSortKey *pairs, int pairCount) {
    float corners[4][4];
    SefPoint *depthSlots = (SefPoint *)x3_sevGetPtAllocator2(0);
    int showFlagged = x3_svSceneFlags & 0x2;
    float scaleX = x3_svViewUpload.scale.x;
    float offsetX = x3_svViewUpload.offset.x;
    float scaleY = x3_svViewUpload.scale.y;
    float offsetY = x3_svViewUpload.offset.y;
    float allMinX = 1.0e9f;
    float allMaxX = -1.0e9f;
    int totalCount = 0;
    int nonFullCount = 0;
    int pairIndex;

    memcpy(corners, x3_gSvDrawStateTableD.words, sizeof(corners));
    for (pairIndex = 0; pairIndex < pairCount; pairIndex++) {
        SvDrawItem *item;
        int remainingRows;
        int scaleFirst;
        int i;

        if (pairs[pairIndex].on != 0) {
            continue;
        }
        item = (SvDrawItem *)x3_sefGetLineAdr(pairs[pairIndex].lineIndex);
        if (item == 0 || SV_LINE_KIND(item) != 8) {
            continue;
        }
        if ((SV_LINE_IMAGE_FLAGS(item) & 0x10) != 0 && showFlagged == 0) {
            continue;
        }
        scaleFirst = item->partKeys != 0 ? (SEF_KEY_HEADER(item->partKeys, -1) != 0) : 1;
        remainingRows = item->pointCount;
        for (i = 0; i < SV_ENTRY_COUNT && remainingRows > 0; i++) {
            int pointHandleSlot = item->pointHandles[i];
            SefPoint *slot;
            SefImagePacket *image;
            Vector4 coords;
            float qMinX;
            float qMaxX;

            if (pointHandleSlot < 0) {
                continue;
            }
            slot = depthSlots + pointHandleSlot;
            remainingRows--;
            image = SV_POINT_IMAGE(slot);
            if (slot->color[3] == 0 || image == 0 || image->resourceKind != 4) {
                continue;
            }
            coords = svImageCoords(image);
            if (!svSprite2dXBounds((const float (*)[4])slot->matrix, (const Vector4 *)&slot->position,
                                   (const Vector4 *)&slot->partValue, (const Vector4 *)&slot->scale, &coords,
                                   scaleFirst, (const float (*)[4])corners, scaleX, offsetX, scaleY, offsetY, &qMinX,
                                   &qMaxX)) {
                continue;
            }
            if (qMinX < allMinX) {
                allMinX = qMinX;
            }
            if (qMaxX > allMaxX) {
                allMaxX = qMaxX;
            }
            totalCount++;
            if (!(qMinX <= SV_WIDE_COVER_MARGIN && qMaxX >= (float)ZR_GAME_WIDTH - SV_WIDE_COVER_MARGIN)) {
                nonFullCount++;
            }
        }
    }
    return totalCount > 1 && nonFullCount > 0 && allMinX <= SV_WIDE_COVER_MARGIN &&
           allMaxX >= (float)ZR_GAME_WIDTH - SV_WIDE_COVER_MARGIN;
}

/* PORT: returns 1 when the camera-locked 3D lines (lineKind == 7) of one effect record contain
 * active quads or polygons whose combined 4:3-projected horizontal span covers the full 4:3 width
 * (minX <= 24 && maxX >= 488), including multi-line overlays, depth-sorted batches, and mixed
 * full-width + partial-width effects. */
static int svRecordIsWideVolume(const SefEffectRecord *record, const SvLineSortKey *pairs, int pairCount,
                                const XglCamera *camera, const Matrix4 *viewMatrix) {
    SefPoint *depthSlots = (SefPoint *)x3_sevGetPtAllocator2(0);
    int showFlagged = x3_svSceneFlags & 0x2;
    int sortedLines = (record->ownerGroupFlags & 0x800000) != 0;
    int frameWidthInt = x3_gRenderStateBlock.frame_width > 0 ? x3_gRenderStateBlock.frame_width : ZR_GAME_WIDTH;
    int frameHeightInt = x3_gRenderStateBlock.frame_height > 0 ? x3_gRenderStateBlock.frame_height : ZR_GAME_HEIGHT;
    float frameWidth = (float)frameWidthInt;
    float frameHeight = (float)frameHeightInt;
    float extend = (frameWidth - (float)ZR_GAME_WIDTH) * 0.5f;
    float originX = 2048.0f - (float)(frameWidthInt / 2);
    float originY = 2048.0f - (float)(frameHeightInt / 2);
    float scaleX = camera->screen.screenScale.x;
    float offsetX = camera->screen.screenOffset.x;
    float scaleY = camera->screen.screenScale.y;
    float offsetY = camera->screen.screenOffset.y;
    Matrix4 baseViewMat;
    Matrix4 volMat;
    Matrix4 baseClipMat;
    Matrix4 baseMatrix;
    float allMinX = 1.0e9f;
    float allMaxX = -1.0e9f;
    int totalCount = 0;
    int pairIndex;

    memcpy(baseViewMat, *viewMatrix, sizeof(Matrix4));
    memcpy(volMat, svVolumeMatrix43, sizeof(Matrix4));
    x3_MMathMulMatrix(&baseClipMat, &baseViewMat, &volMat);
    Vu0CopyUnitMatrix(baseMatrix, x3_MMathUnitMatrix);

    for (pairIndex = 0; pairIndex < pairCount; pairIndex++) {
        SvDrawItem *item;
        const DrawStateWords *stateTable;
        Matrix4 clipMatrix;
        Matrix4 frameMatrix;
        Matrix4 sourceMatrix;
        Matrix4 *battleLinkedMatrix = 0;
        Vector4 basePosition;
        Vector4 extraPosition;
        float corners[4][4];
        int modeFlags;
        int imageFlags;
        int s19;
        int clipFlag;
        int lineDrawMode;
        int axesMode = 0;
        int isPolygon = 0;
        int isBillboard = 0;
        int wideModeMatch;
        int sourceFlag;
        int transformOrder;
        int scaleFirst;
        int remainingRows;
        int i;

        if (pairs[pairIndex].on != 0) {
            continue;
        }
        item = (SvDrawItem *)x3_sefGetLineAdr(pairs[pairIndex].lineIndex);
        if (item == 0 || SV_LINE_KIND(item) != 7) {
            continue;
        }
        imageFlags = SV_LINE_IMAGE_FLAGS(item);
        if ((imageFlags & 0x10) != 0 && showFlagged == 0) {
            continue;
        }
        modeFlags = SV_LINE_FLAGS(item);
        s19 = SV_LINE_MODE(item);
        clipFlag = imageFlags & 0x4000;
        stateTable = &x3_gSvDrawStateTableA;
        if (s19 == 0) {
            isBillboard = 1;
            lineDrawMode = clipFlag != 0 ? 2 : 1;
        } else {
            if ((s19 & 1) != 0) {
                lineDrawMode = 5;
            } else if ((s19 & 2) != 0) {
                lineDrawMode = 7;
                stateTable = &x3_gSvDrawStateTableB;
            } else if ((s19 & 8) != 0) {
                /* s19Bit3Flag / useRawViewMatrix: uses raw *svViewMatrix, not svVolumeMatrix43. */
                continue;
            } else {
                lineDrawMode = 9;
                stateTable = &x3_gSvDrawStateTableC;
            }
            axesMode = lineDrawMode;
            if ((imageFlags & 0x2) != 0) {
                isPolygon = 1;
                lineDrawMode = 13;
            }
            if (clipFlag != 0) {
                lineDrawMode++;
            }
        }
        memcpy(corners, stateTable->words, sizeof(corners));
        memcpy(clipMatrix, baseClipMat, sizeof(Matrix4));
        if (svRecordMatrix != 0 && !isPolygon) {
            x3_MMathMulMatrix(&clipMatrix, &clipMatrix, svRecordMatrix);
        }
        if (!sortedLines && svRecordFlagOwner != 0 && (modeFlags & 0x2) != 0) {
            battleLinkedMatrix = (Matrix4 *)x3_sefGetRequestKeys()->kind256Matrix;
            if (!isPolygon && lineDrawMode >= 5 && lineDrawMode <= 10) {
                x3_MMathMulMatrix(&clipMatrix, &clipMatrix, battleLinkedMatrix);
            }
        }
        wideModeMatch = SV_LINE_FRAME_MOVED(item);
        if (wideModeMatch != 0) {
            x3_sefBuildKindPairFrame(&frameMatrix, &basePosition, &extraPosition, 7,
                                     x3_sefSelectRunThreshold((SefRunEntry *)item->keys[0]));
            x3_sefCopyMatrixMidpoint(&frameMatrix, &frameMatrix, &basePosition, &extraPosition);
        }
        sourceFlag = !sortedLines && (modeFlags & 0x20000) != 0;
        if (sourceFlag) {
            x3_sefGetSourceMatrix(&sourceMatrix, SV_LINE_SOURCE_KEY(item));
            x3_sefResolveKindPoint((Vector4 *)sourceMatrix[3], 0, 7);
        }
        transformOrder = item->partKeys != 0 ? SEF_KEY_HEADER(item->partKeys, -1) : -1;
        scaleFirst = transformOrder != 0;
        remainingRows = item->pointCount;
        for (i = 0; i < SV_ENTRY_COUNT && remainingRows > 0; i++) {
            int pointHandleSlot = item->pointHandles[i];
            SefPoint *slot;
            SefImagePacket *image;
            Vector4 slotPos;
            float clip[4][4];
            float qMinX;
            float qMaxX;
            int corner;

            if (pointHandleSlot < 0) {
                continue;
            }
            slot = depthSlots + pointHandleSlot;
            remainingRows--;
            if (slot->color[3] == 0) {
                continue;
            }
            image = SV_POINT_IMAGE(slot);
            if (image == 0 || image->resourceKind != 4) {
                continue;
            }
            slotPos = zgs_vec_load(&slot->position);
            if (wideModeMatch != 0) {
                x3_MMathApplyMatrix(&slotPos, &frameMatrix, &slotPos);
            } else if (sourceFlag) {
                x3_MMathApplyMatrix(&slotPos, &sourceMatrix, &slotPos);
            }
            if (isPolygon) {
                float trans[4][4];
                float poly[4][4];
                Vector4 axes;
                int row;

                memcpy(trans, x3_vu0IdentityMatrix, sizeof(Vector4) * 3);
                memcpy(trans[3], &slotPos.x, sizeof(trans[3]));
                for (row = 0; row < 4; row++) {
                    svProgramApply(poly[row], slot->matrix[row], trans);
                }
                if (transformOrder != 0) {
                    svProgramScaleRows(poly, &slot->scale.x);
                    if (transformOrder >= 0) {
                        svProgramApply(poly[3], &slot->partValue.x, poly);
                    }
                } else {
                    svProgramApply(poly[3], &slot->partValue.x, poly);
                    svProgramScaleRows(poly, &slot->scale.x);
                }
                axes = svOnes();
                if (axesMode == 5) {
                    axes.x = image->scaledWidth;
                    axes.y = image->scaledHeight;
                } else if (axesMode == 7) {
                    axes.x = image->scaledWidth;
                    axes.z = image->scaledHeight;
                } else {
                    axes.y = image->scaledWidth;
                    axes.z = image->scaledHeight;
                }
                svProgramScaleRows(poly, &axes.x);
                if (svRecordMatrix != 0) {
                    for (row = 0; row < 4; row++) {
                        svProgramApply(poly[row], poly[row], (const float (*)[4])*svRecordMatrix);
                    }
                }
                if (battleLinkedMatrix != 0) {
                    for (row = 0; row < 4; row++) {
                        svProgramApply(poly[row], poly[row], (const float (*)[4])*battleLinkedMatrix);
                    }
                }
                for (corner = 0; corner < 4; corner++) {
                    const float at[4] = {corners[corner][0], corners[corner][1], corners[corner][2], 1.0f};
                    float world[4];

                    svProgramApply(world, at, poly);
                    world[3] = 1.0f;
                    svProgramApply(clip[corner], world, clipMatrix);
                }
            } else {
                float slotMat[4][4];
                float axes[4][4];
                float rows[4][4];
                float center[4];
                const float pt[4] = {slot->partValue.x, slot->partValue.y, slot->partValue.z, 1.0f};
                Vector4 coords;
                Vector4 quad;
                int row;

                memcpy(slotMat, slot->matrix, sizeof(slotMat));
                if (isBillboard) {
                    coords = svImageCoords(image);
                    if (clipFlag != 0) {
                        quad = zgs_vec_load(&slot->scale);
                        if (battleLinkedMatrix != 0) {
                            for (row = 0; row < 4; row++) {
                                svProgramApply(slotMat[row], slotMat[row], (const float (*)[4])*battleLinkedMatrix);
                            }
                        }
                    } else {
                        quad = (image->flags & 0x10) != 0 ? svOnes() : zgs_vec_load(&slot->scale);
                        if (battleLinkedMatrix != 0) {
                            x3_MMathApplyMatrix(&slotPos, battleLinkedMatrix, &slotPos);
                        }
                    }
                } else {
                    if (axesMode == 5) {
                        coords = zgs_vec_make(image->scaledWidth, image->scaledHeight, 0.0f, 1.0f);
                    } else if (axesMode == 7) {
                        coords = zgs_vec_make(image->scaledWidth, 0.0f, image->scaledHeight, 1.0f);
                    } else {
                        coords = zgs_vec_make(0.0f, image->scaledWidth, image->scaledHeight, 1.0f);
                    }
                    if (clipFlag != 0) {
                        quad = zgs_vec_load(&slot->scale);
                        if (battleLinkedMatrix != 0) {
                            for (row = 0; row < 4; row++) {
                                svProgramApply(slotMat[row], slotMat[row], (const float (*)[4])*battleLinkedMatrix);
                            }
                        }
                    } else {
                        quad = (image->flags & 0x10) != 0 ? svOnes() : zgs_vec_load(&slot->scale);
                    }
                }
                svProgramApply(center, &slotPos.x, clipMatrix);
                if (isBillboard) {
                    memcpy(axes[0], baseMatrix[0], sizeof(axes[0]));
                    memcpy(axes[1], baseMatrix[1], sizeof(axes[1]));
                    memcpy(axes[2], baseMatrix[2], sizeof(axes[2]));
                } else {
                    memcpy(axes[0], clipMatrix[0], sizeof(axes[0]));
                    memcpy(axes[1], clipMatrix[1], sizeof(axes[1]));
                    memcpy(axes[2], clipMatrix[2], sizeof(axes[2]));
                }
                memcpy(axes[3], center, sizeof(axes[3]));
                for (row = 0; row < 4; row++) {
                    svProgramApply(rows[row], slotMat[row], axes);
                }
                if (scaleFirst) {
                    svProgramScaleRows(rows, &quad.x);
                    svProgramApply(rows[3], pt, rows);
                } else {
                    svProgramApply(rows[3], pt, rows);
                    svProgramScaleRows(rows, &quad.x);
                }
                svProgramScaleRows(rows, &coords.x);
                for (corner = 0; corner < 4; corner++) {
                    const float at[4] = {corners[corner][0], corners[corner][1], corners[corner][2], 1.0f};

                    svProgramApply(clip[corner], at, rows);
                }
            }
            if (!svClipQuadXBounds43(clip, isBillboard, scaleX, offsetX, scaleY, offsetY, originX, originY, frameWidth,
                                     frameHeight, extend, &qMinX, &qMaxX)) {
                continue;
            }
            if (qMinX < allMinX) {
                allMinX = qMinX;
            }
            if (qMaxX > allMaxX) {
                allMaxX = qMaxX;
            }
            totalCount++;
        }
    }
    return totalCount > 0 && allMinX <= SV_WIDE_COVER_MARGIN &&
           allMaxX >= (float)ZR_GAME_WIDTH - SV_WIDE_COVER_MARGIN;
}

/* Draws one effect record: sets its owners and matrices as the current ones, then draws its lines in sort order. */
void x3_svDrawEntry(int recordIndex) {
    SefEffectRecord *record;
    SefLinkedContext *requestBlock;
    XglCamera *camera;
    Matrix4 *viewMatrix;
    const Vector4 *scale;
    SvDrawItem *item;
    int pairCount;
    int pairIndex;

    record = &x3_sefGetScheduler()[recordIndex];
    if (record->inUse == 0 || record->gate == 0) {
        return;
    }
    x3_sefCurrentEffectRecord = record;
    if (x3__draw3D != SV_RENDER_3D_MODEL) {
        x3_svUploadViewFrame();
        x3_svSetZTestEnv(!((record->ownerGroupFlags >> 2) & 1));
    }
    svRecordFlagOwner = record->actors[0];
    svRecordOwnedObject = record->actors[1];
    requestBlock = x3_sefGetRequestKeys();
    requestBlock->effectKey = record->effectKey;
    requestBlock->kind1VectorY = record->floatF4;
    x3_sefFillRequestKeyBlock(record->actors[0], record->actors[1], record->actors[2], record->actors[3],
                              record->actors[4], record->actors[5]);
    svRecordMatrix = 0;
    Vu0CopyUnitMatrix(x3_svEffectMatrix, x3_MMathUnitMatrix);
    camera = x3_xglStudioGetActiveCamera();
    viewMatrix = (Matrix4 *)camera->volume[0].viewMatrix;
    svViewMatrix = viewMatrix;
    memcpy(x3_svDrawStatePacket->matrixA, *viewMatrix, sizeof(Matrix4));
    if (record->ownerGroupFlags & 0x1000000) {
        x3_sefBuildEffectMatrix((const Vector4 *)&record->rotation, (const Vector4 *)&record->position, 0,
                                &x3_svEffectMatrix);
        scale = (const Vector4 *)&record->scale;
        x3_MMathScaleMatrix(&x3_svEffectScaledMatrix, &x3_svEffectMatrix, scale);
        svRecordMatrix = &x3_svEffectScaledMatrix;
        x3_MMathMulMatrix(&x3_svDrawStatePacket->matrixA, svViewMatrix, &x3_svEffectScaledMatrix);
    } else {
        scale = (const Vector4 *)&record->scale;
    }
    x3_svEffectScaleVector = *scale;
    x3_MMathMulMatrix(&x3_svDrawStatePacket->baseMatrix, viewMatrix, x3_sefCameraMatrix);
    pairCount = x3_svCollectSortedLines(record, svSortedPairs);
    if (record->color.x == 1.0f && record->color.y == 1.0f && record->color.z == 1.0f && record->color.w == 1.0f) {
        svColourScale = 0;
    } else {
        svColourScale = (const Vector4 *)&record->color;
    }
    svRecordScale = svColourScale;
    svProgramWide2d = 0;
    svProgramWideVol = 0;
    if (x3_gRenderStateBlock.frame_width > ZR_GAME_WIDTH && !svRecordIsUiExcluded(record)) {
        SvRecordWideState *wideState = svWideRecordStateSync(recordIndex, record);

        if (x3__draw3D == SV_RENDER_2D_SPRITE) {
            if (wideState != 0 && wideState->wide2d != 0) {
                svProgramWide2d = 1;
            } else if (svRecordIsMultiQuadWide2d(svSortedPairs, pairCount)) {
                svProgramWide2d = 1;
                if (wideState != 0) {
                    wideState->wide2d = 1;
                }
            }
        } else {
            if (wideState != 0 && wideState->wideVol != 0) {
                svProgramWideVol = 1;
            } else if (svRecordIsWideVolume(record, svSortedPairs, pairCount, camera, viewMatrix)) {
                svProgramWideVol = 1;
                if (wideState != 0) {
                    wideState->wideVol = 1;
                }
            }
        }
    }
    if (x3__draw3D == SV_RENDER_2D && (record->ownerGroupFlags & 0x800000)) {
        x3_svSortLineSlotsByDepth(record, svSortedPairs, pairCount, viewMatrix);
        x3_svDrawSortedLines(record);
    } else {
        svLineEffectPending = 0;
        for (pairIndex = 0; pairIndex < pairCount; pairIndex++) {
            if (svSortedPairs[pairIndex].on == 0) {
                item = (SvDrawItem *)x3_sefGetLineAdr(svSortedPairs[pairIndex].lineIndex);
                if (x3__draw3D == SV_RENDER_2D &&
                    ((x3_svEffectSceneFlag != 0 && !(SV_LINE_FLAGS(item) & 0x4000)) ||
                     (x3_svEffectSceneFlag == 0 && (SV_LINE_FLAGS(item) & 0x4000)))) {
                    continue;
                }
                if (svLineEffectPending != 0 && x3__draw3D != SV_RENDER_3D_MODEL) {
                    x3_svUploadViewFrame();
                    svLineEffectPending = 0;
                }
                x3_svDrawImageItem(item, svSortedPairs[pairIndex].sortKey);
            } else if (x3__draw3D == SV_RENDER_2D) {
                x3_sefRibbonDraw(svSortedPairs[pairIndex].lineIndex, 0);
                svLineEffectPending = 1;
            }
        }
    }
    svProgramWide2d = 0;
    svProgramWideVol = 0;
}

/* Transforms a point by the clip transform (the camera's view matrix that sefCullSchedulerEntries sets); a null input
 * means the origin. */
void x3_sefTransformClipPoint(Vector4 *outPoint, const Vector4 *inPoint) {
    Vector4 point;

    if (inPoint != 0) {
        point = zgs_vec_load(inPoint);
    } else {
        point = zgs_vec_make(0.0f, 0.0f, 0.0f, 1.0f);
    }
    *outPoint = zgs_vec_apply(svClipTransform, point);
}

extern int x3_sefEffectRecordCount;
void x3_sefAppendVisibleEffectHits(void);
extern SvDrawSlot x3_svVisibleSlots[];
extern int x3_svVisibleEntryCount;

/* The position a record is culled at: its source actor's (flag 0x2000) or its followed object's (flag 0x4000) when
 * set, else its own. */
static const Vector4 *svRecordCullPoint(const SefEffectRecord *record) {
    const SefRecordOwner *owner;

    if (record->ownerGroupFlags & 0x2000) {
        owner = (const SefRecordOwner *)record->actors[0];
    } else if (record->ownerGroupFlags & 0x4000) {
        owner = record->ownedObject;
    } else {
        owner = 0;
    }
    return owner != 0 ? &owner->position : (const Vector4 *)&record->position;
}

/* Culls the effect records into the visible slot list (svVisibleEntryCount gets the count), then sorts it by depth,
 * largest first. */
void x3_sefCullSchedulerEntries(void) {
    int recordIndex;
    SefEffectRecord *record;
    XglCamera *camera;
    SvDrawSlot *visibleSlots;
    SvDrawSlot swapSlot;
    const Vector4 *point;
    Vector4 clipPoint;
    float originZ;
    float radius;
    int visibleCount = 0;
    int lowerIndex;
    int sortGap;
    int sortPos;

    record = x3_sefGetScheduler();
    camera = x3_xglStudioGetActiveCamera();
    visibleSlots = x3_svVisibleSlots;
    memset(visibleSlots, 0, 80 * sizeof(SvDrawSlot));
    memcpy(svClipTransform, camera->volume[0].viewMatrix, sizeof(Matrix4));
    x3_sefInitClipViewVolume(camera->volume[0].planeSet);
    x3_sefTransformClipPoint(&clipPoint, 0);
    originZ = clipPoint.z;
    for (recordIndex = 0; recordIndex < x3_sefEffectRecordCount; recordIndex++, record++) {
        svWideRecordStateSync(recordIndex, record);
        if (record->inUse == 0 || record->effectKey == 0 || record->gate == 0) {
            continue;
        }
        visibleSlots[visibleCount].recordIndex = recordIndex;
        visibleSlots[visibleCount].disabled = 0;
        if (record->ownerGroupFlags & 0x01006000) {
            radius = record->cullRadius;
            point = svRecordCullPoint(record);
            if ((record->ownerGroupFlags & 0x6000) == 0 && 1.0f < record->scale.x) {
                radius = radius * record->scale.x;
            }
            x3_sefTransformClipPoint(&clipPoint, point);
            if (!((record->ownerGroupFlags & 0x10) == 0 && x3_sefClipViewVolumeA(point, radius))) {
                visibleSlots[visibleCount].depth = clipPoint.z;
                visibleCount++;
            }
        } else {
            visibleSlots[visibleCount].depth = originZ;
            visibleCount++;
        }
    }
    x3_svVisibleEntryCount = visibleCount;
    x3_sefAppendVisibleEffectHits();
    visibleCount = x3_svVisibleEntryCount;
    for (sortGap = visibleCount / 2; sortGap > 0; sortGap /= 2) {
        for (sortPos = sortGap; sortPos < visibleCount; sortPos++) {
            for (lowerIndex = sortPos - sortGap; lowerIndex >= 0; lowerIndex -= sortGap) {
                if (!(visibleSlots[lowerIndex + sortGap].depth > visibleSlots[lowerIndex].depth)) {
                    break;
                }
                swapSlot = visibleSlots[lowerIndex + sortGap];
                visibleSlots[lowerIndex + sortGap] = visibleSlots[lowerIndex];
                visibleSlots[lowerIndex] = swapSlot;
            }
        }
    }
}

extern int x3_sefDraw3DForced;

/* Draws the visible records whose image list is entryIndex; while sefDraw3DForced is set, only the records with
 * effectKey 0x1006402A. unusedFlag is not read (the callers pass 0). */
void x3_svDrawEntriesByKind(int entryIndex, int unusedFlag) {
    SefEffectRecord *records;
    int visibleIndex;
    short recordIndex;

    (void)unusedFlag;
    records = x3_sefGetScheduler();
    for (visibleIndex = 0; visibleIndex < x3_svVisibleEntryCount; visibleIndex++) {
        recordIndex = x3_svVisibleSlots[visibleIndex].recordIndex;
        if (x3_svVisibleSlots[visibleIndex].disabled != 0) {
            continue;
        }
        if (x3_sefDraw3DForced != 0 && records[recordIndex].effectKey != 0x1006402A) {
            continue;
        }
        if (records[recordIndex].mapper == entryIndex) {
            x3_svDrawEntry(recordIndex);
        }
    }
}

/* Draws the alter layer only in 2D mode (_draw3D == SV_RENDER_2D). */
void x3_svDrawAlters(int layer) {
    if (x3__draw3D == SV_RENDER_2D) {
        x3_sdvDrawAlters(layer);
    }
}

void x3_sdvFlareBlockDraw(SdvFlareOwner *block, int resourceType);
void x3_sefDrawEffectGroup(int index, int *activeMapper, int flag);
void x3_sdvAlterDrawOwned(int index);
void x3_sefDrawEffectsForKey(int layer, int drawn);

/*
 * Draws the scene. List 0 is loaded first. In 2D with flag 1 of svSceneFlags every visible effect record is drawn in
 * depth order, switching type lists as the records need them; otherwise each list 2..43 that has images is loaded and
 * its entries and alters are drawn. The records' lens flares come last, outside the effect scene.
 */
void x3_svDrawScene(void) {
    SefDrawKindCounts *drawCounts;
    SefEffectRecord *record;
    int drawMode;
    int hasEntries;
    int activeMapper;
    int visibleIndex;
    int listIndex;
    int recordIndex;

    activeMapper = -1;
    drawMode = x3__draw3D;
    drawCounts = x3_sefEffectTallyAt(0);
    if (x3_sefDraw3DForced != 0 && drawMode != 1) {
        return;
    }
    x3_svDrawSendStaticRef();
    hasEntries = 0;
    x3_sefCurrentEffectRecord = 0;
    x3_svUploadViewFrame();
    x3_svSetZTestEnv(1);
    if ((drawMode == SV_RENDER_2D && drawCounts[0].counts[0] != 0) ||
        (drawMode == SV_RENDER_2D_SPRITE && drawCounts[0].counts[1] != 0) ||
        (x3_svEffectSceneFlag != 0 && drawCounts[0].counts[2] != 0)) {
        hasEntries = 1;
    }
    if (x3_svResourceTypeLists[0].file != 0) {
        x3_svLoadImageList(&x3_svResourceTypeLists[0]);
        x3_svRefMapperPacket();
    }
    if ((x3_svSceneFlags & 1) && drawMode == SV_RENDER_2D) {
        SefEffectRecord *records;

        records = x3_sefGetScheduler();
        for (visibleIndex = 0; visibleIndex < x3_svVisibleEntryCount; visibleIndex++) {
            recordIndex = x3_svVisibleSlots[visibleIndex].recordIndex;
            if (x3_svVisibleSlots[visibleIndex].disabled == 0) {
                record = &records[recordIndex];
                if (record->mapper >= 2 && record->mapper != activeMapper &&
                    x3_svResourceTypeLists[record->mapper].userCount > 0) {
                    activeMapper = record->mapper;
                    x3_svLoadImageList(&x3_svResourceTypeLists[record->mapper]);
                    x3_svRefMapperPacket();
                }
                if (record->gate != 0) {
                    x3_svDrawEntry(recordIndex);
                    x3_sdvAlterDrawOwned(recordIndex);
                }
            } else if (x3_svVisibleSlots[visibleIndex].disabled == 2) {
                if (x3__draw3D != SV_RENDER_2D_SPRITE) {
                    x3_sefDrawEffectGroup(recordIndex, &activeMapper, 1);
                }
            }
        }
    } else {
        if (hasEntries) {
            x3_svDrawEntriesByKind(0, 0);
        }
        if (x3_sefDraw3DForced == 0) {
            x3_svDrawAlters(0);
        }
        for (listIndex = 2; listIndex < 44; listIndex++) {
            if (x3_svResourceTypeLists[listIndex].userCount > 0) {
                hasEntries = 0;
                x3_svLoadImageList(&x3_svResourceTypeLists[listIndex]);
                x3_svRefMapperPacket();
                if ((drawMode == SV_RENDER_2D && drawCounts[listIndex].counts[0] != 0) ||
                    (drawMode == SV_RENDER_2D_SPRITE && drawCounts[listIndex].counts[1] != 0) ||
                    (x3_svEffectSceneFlag != 0 && drawCounts[listIndex].counts[2] != 0)) {
                    hasEntries = 1;
                }
                if (hasEntries) {
                    x3_svDrawEntriesByKind(listIndex, 0);
                }
                if (x3_sefDraw3DForced == 0) {
                    if (svLineEffectPending != 0) {
                        x3_svUploadViewFrame();
                    }
                    x3_svDrawAlters(listIndex);
                    if (x3__draw3D != SV_RENDER_2D_SPRITE) {
                        x3_sefDrawEffectsForKey(listIndex, hasEntries);
                    }
                }
            }
        }
    }
    if (x3_svEffectSceneFlag == 0) {
        SefEffectRecord *records;

        records = x3_sefGetScheduler();
        for (listIndex = 0; listIndex < x3_sefEffectRecordCount; listIndex++) {
            record = &records[listIndex];
            if (record->scriptBase != 0) {
                x3_sefCurrentEffectRecord = record;
                x3_sdvFlareBlockDraw(&record->tail, record->mapper);
            }
        }
    }
}

/* Sets the 3D flag and draws the scene when svDrawListBegin(0) reports it. */
void x3_svDrawSceneSprites(void) {
    if (x3_svDrawListBegin(0) != 0) {
        x3__draw3D = SV_RENDER_2D_SPRITE;
        x3_svDrawScene();
    }
}

/* Clears the 3D flag and draws the scene when svDrawListBegin(1) reports it. */
void x3_svDrawScene2D(void) {
    x3__draw3D = SV_RENDER_2D;
    if (x3_svDrawListBegin(1) != 0) {
        x3_svDrawScene();
    }
}

/* Draws the effect scene: list 2 of svDrawListBegin, with svEffectSceneFlag set while svDrawScene runs. */
void x3_svDrawSceneEffects(void) {
    x3__draw3D = SV_RENDER_2D;
    if (x3_svDrawListBegin(2) != 0) {
        x3_svEffectSceneFlag = 1;
        x3_svDrawScene();
        x3_svEffectSceneFlag = 0;
        /* PORT: the effect scene drew into the work page (svUploadViewFrame), the frame is the target again. */
        x3_pageDone();
    }
}

extern const Matrix4 x3_gSvVolumeProjectionMatrix;

/* Original names that no function of this file uses. */
void *nmlPacketSetAttributeAlloc16N(int count);
int sefCalcRotTransSMatrix(const Vector4 *rotation, const Vector4 *translation, const Vector4 *scale, Matrix4 *out);
void nmlModelSetRenderLevel(int flags);
extern s16 _sefBattleMode;
typedef struct SvImageMapperStorage {
    SvTypeList typeListStorage[56];
    unsigned char unmodeled_tail[0x2420];
} SvImageMapperStorage;
extern SvImageMapperStorage _imageMapper;

const Matrix4 x3_gSvVolumeProjectionMatrix = {{0.264445007f, 0.0f, 0.0f, 0.0f},
                                           {0.0f, 0.343434989f, 0.0f, 0.0f},
                                           {0.0f, 0.0f, -1.00000203f, -1.0f},
                                           {0.0f, 0.0f, -0.0199999996f, 0.0f}};

/* Draws the effect records in 3D mode (_draw3D = SV_RENDER_3D_MODEL): sets the camera matrices, culls the records, then
 * draws each visible kind. */
void x3_svDrawEffectRecords3D(void) {
    Matrix4 volumeMatrix;
    Matrix4 volumeProjection;
    XglCamera *camera;
    SefDrawKindCounts *drawKindCounts;
    int drawKindIndex;

    drawKindCounts = x3_sefEffectTallyAt(0);
    x3__draw3D = SV_RENDER_3D_MODEL;
    camera = x3_xglStudioGetActiveCamera();
    memcpy(x3_gSvItemMatrixPair[0], camera->travel.transform.rows, sizeof(Matrix4));
    x3_MMathInvertAffineMatrix(&volumeMatrix, camera->volume[0].viewMatrix[0]);
    memcpy(volumeProjection, x3_gSvVolumeProjectionMatrix, sizeof(Matrix4));
    x3_MMathMulMatrix(&svVolumeMatrixWide, &volumeMatrix, &volumeProjection);
    if (x3_gRenderStateBlock.frame_width > 512) {
        volumeProjection[0][0] *= 512.0f / (float)x3_gRenderStateBlock.frame_width;
    }
    x3_MMathMulMatrix(&svVolumeMatrix43, &volumeMatrix, &volumeProjection);
    memcpy(x3_gSvItemMatrixPair[1], svVolumeMatrix43, sizeof(Matrix4));
    if (x3_gRenderStateBlock.frame_width > 512 && camera->screen.screenScale.x != 0.0f) {
        /* Compute the effective w-factor (E[2][3]) of viewMatrix * volumeMatrix * volumeProjection,
         * which differs from -1 because MMathInvertAffineMatrix inverts only the affine part of
         * the perspective viewMatrix. Scaling the frustum X-shear by E[2][3] shifts clip x / w
         * by the exact ZR_ANCHOR_LEFT offset at every camera near/far and aspect ratio. */
        Matrix4 effective;
        int shiftPx = x3_frame_anchor_shift(ZR_ANCHOR_LEFT) - x3_frame_anchor_shift(ZR_ANCHOR_CENTRE);
        x3_MMathMulMatrix(&effective, &camera->volume[0].viewMatrix, &svVolumeMatrix43);
        volumeProjection[2][0] = zgs_console_div(effective[2][3] * (float)shiftPx, camera->screen.screenScale.x);
    }
    x3_MMathMulMatrix(&svItemMatrixLeft, &volumeMatrix, &volumeProjection);
    memset(x3_gSvVertexViewVectors, 0, 0x180);
    x3_gSvVertexViewVectors[6] = zgs_vec_load(x3_vu0IdentityMatrix[0]);
    x3_sefCullSchedulerEntries();
    for (drawKindIndex = 0; drawKindIndex < 44; drawKindIndex++) {
        if (drawKindCounts[drawKindIndex].counts[3] > 0) {
            x3_svDrawEntriesByKind(drawKindIndex, 0);
        }
    }
}

Vector4 x3_gSvViewOffsetScale[2] = {{2048.0f, 2048.0f, 268435360.0f, 0.0f}, {1.0f, -1.14285719f, 0.0625f, 1.0f}};
SvDrawMode x3_svDrawModeTagTable[16] = {
    {0, 0},      {0x6D0, 14}, {0x9D8, 28}, {0x1D8, 14},  {0x430, 28},  {0xD28, 17}, {0xD58, 34}, {0xD38, 17},
    {0xD68, 34}, {0xD48, 17}, {0xD78, 34}, {0x1688, 14}, {0x18D8, 28}, {0xD88, 3},  {0xDD8, 3},  {0, 14},
};
/* One GS register setting of a packed A+D packet. */
typedef struct SvGsRegister {
    u64 value;
    u64 address;
} SvGsRegister;

/* The register list of the original's view frame packet (the port sets the target and the screen itself). */
SvGsRegister x3_gSvViewGsRegisters[8] = {
    {0x1000000000008007ULL, 0xE},
    {0x5000D, 0x47},        /* TEST_1 */
    {0x60, 0x14},           /* TEX1_1 */
    {5, 0x08},              /* CLAMP_1 */
    {0x131000000ULL, 0x4E}, /* ZBUF_1 */
    {0, 0x4A},              /* FBA_1 */
    {0, 0x4C},              /* FRAME_1 */
    {0, 0x40},              /* SCISSOR_1 */
};
/* VIF direct of two quadwords: TEXFLUSH. */
u64 x3_svMapperPacketEnv[6] = {0, 0x5100000200000000ULL, 0x1000000000008001ULL, 0xE, 0, 0x3F};
/* VIF direct of three quadwords: TEST_1 and ZBUF_1. */
SvDrawTagArea x3_svDrawStateTagArea = {
    {0, 0x5100000300000000ULL, 0x1000000000008002ULL, 0xE}, 0x5000D, 0x47, {0x131000000ULL, 0x4E}};
Vector4 x3_svColourClampMax = {255.0f, 255.0f, 255.0f, 255.0f};
Vector4 x3_gSvScaleIdentityPair[2] = {{1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 0.0f}};
SvTypeList x3_svResourceTypeLists[44] = {0};
SefPartTransform x3_gSdvCameraPartTransform = {0};
SvDrawSlot x3_svVisibleSlots[82] = {0}; /* sefCullSchedulerEntries clears and fills only the first 80 */
SvTypeList x3_svResourceTypeListScratch = {0};

void *x3_svCurrentVertexViewBlock = x3_gSvVertexViewVectors;
int x3_svDepthNodeCount = 0;
int x3__draw3D = 0;
int x3_svTransformOrder = -1;
extern DrawStatePacket x3_gSvDrawStatePacketStorage;
DrawStatePacket *x3_svDrawStatePacket = &x3_gSvDrawStatePacketStorage;
int x3_gSvPolygonOverlayEnabled = 0;
int x3_svVisibleEntryCount = 0;

XglLightSet x3_gSefDefaultLightSet;
XglLightSet x3_sefActiveLightSet;
Vector4 x3_gSvVertexViewVectors[24];
SvDepthNode x3_svDepthNodes[1100];
SvDepthNode x3_svDepthBuckets[40];
Matrix4 x3_gSvItemMatrixPair[2];
Matrix4 x3_svEffectScaledMatrix;
Matrix4 x3_svEffectMatrix;
Vector4 x3_svEffectScaleVector;
DrawStatePacket x3_gSvDrawStatePacketStorage;
SvViewUpload x3_svViewUpload;
