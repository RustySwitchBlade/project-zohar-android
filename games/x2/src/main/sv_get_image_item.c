#include "common.h"
#include "shared.h"
#include "main/sv_get_image_item.h"
#include "main/srs.h"
#include "main/sdv.h"
#include "main/m_math.h"
#include "main/m_math_geom.h"
#include "main/sef.h"
#include "main/sef_point.h"
#include "main/res_get_path.h"
#include "main/sm_initilize.h"
#include "quadword.h"
#include "vu0_macro.h"
#include "gs.h"
#include "main/nml_model_set.h"
#include "main/pxy_packet_state.h"
#include "main/xgl_studio.h"
#include "main/xgl_camera.h"
#include "main/xgl_light.h"
#include "main/vu0_matrix.h"
#include "main/vu0_rotate.h"
#include "main/vu0_vector.h"
#include "main/sv_scene_flags.h"
#include "main/xgl_2.h"
#include "main/gr_screen.h"
#include "x2_draw.h"
#include "x2_effect.h"

#include <math.h>

/*
 * The effect renderer of the original drew through programs of its vector unit 1: this file filled a list of records
 * (the draw list svDrawList) and sent them in batches, with the program of the current draw mode run over each batch.
 * Here the values each record held are computed as before and kept for the batch (svQueue), and when the batch runs
 * the program's computation is made in C (see "The draw programs" below) and its primitives are drawn through
 * x2_effect.h. The draw list keeps its counters, so the batches and their flushes happen at the same places.
 */

/* The light set of the effect models (svActiveLightSet points at it, or at sefAppliedLightSet). */
static AlignedXglLightSet svEffectLightSet;
XglLightSet *x2_svActiveLightSet = &svEffectLightSet;
const char x2_lightLogDirectionLabel[8] = "sDir";
const char x2_lightLogColorLabel[8] = "sCol";
const char x2_lightLogShadowLabel[8] = "sSha";
const char x2_lightLogPointPositionLabel[8] = "sPntP";
const char x2_lightLogPointColorLabel[8] = "sPntC";
int x2_svSortCount = 0;
int x2__draw3D = 0;
int x2_svFogValue = -1;

/* Small data of this file only (no other file reads them), in address order from svDrawTestWord. svDrawTestWord is
 * the depth test of the records (SV_ZTEST_ON or SV_ZTEST_OFF, a TEST_1 value of the original). */
static u64 svDrawTestWord;
static int svZTestEnable;
static const Vector4 *svVertexScale;
static const Vector4 *svRecordScale;
static int svRequestedMapperIndex;
static int svActiveMapperIndex;
static void *svRecordSourcePointer;
static void *svRecordTargetPointer;
static int svItemModeFlags;
static Vector4 *svRecordSourceRowsPointer;
static int svDrawMode;
static int svPolygonAxesMode;
static Matrix4 *svRecordMatrix;
/* The pivot the 2D draw scaled the point about (the global transform's position or the point's colorBase), null
 * when no scale applies; while it is set the records also scale their matrix by the global scale. */
static Vector4 *svPivotAddress;
static Matrix4 *svViewMatrix;
static int svItemDrawFlags;

/* The first record of a batch in the draw list: the code of the place the original unpacked the batch to
 * (SV_DRAW_LIST_FLUSH_CODE), the record count of the batch and the two operands (operand_b is svFogValue). The rest
 * of its two slots is not used. */
typedef struct DrawListEntry {
    int code;
    unsigned char unused_04[0xC];
    int count_word;
    int operand_a;
    int operand_b;
    unsigned int tail_word;
} DrawListEntry;

void x2_svDrawListAppend(int code, int operand_a, int operand_b);
extern int x2_svSortCount;
/* Quadwords the draw list takes past the counts of sefEntryCounts entry 57 (the world sprites in 2D, the screen
 * sprites in 3D), and the code of the first record of a batch (svDrawList.flush_code). */
#define SV_DRAW_LIST_FIRST_OFFSET 0xE00
#define SV_DRAW_LIST_SECOND_OFFSET 0x200
#define SV_DRAW_LIST_FLUSH_CODE 0x28
/* Queued records that trigger svDrawListFlush from svDrawListTryFlush. */
#define SV_DRAW_LIST_FLUSH_THRESHOLD 0x1AE
/* Depth-sort buckets (svSortBuckets) and the queued item limit (svSortItems). */
#define SV_SORT_BUCKET_COUNT 512
#define SV_SORT_ITEM_LIMIT 1200
/* One depth-sort item (svSortItems, 12 bytes): the next item index in its bucket, -1 at the end, then the id, flags and
 * depth. */
typedef struct SortItem {
    short next;
    short id;
    short flags;
    float depth;
} SortItem;

/* One depth bucket (svSortBuckets, 12 bytes): the head item index, -1 when empty, and the tail word that the first
 * insert sets. The head is where an item keeps its next index, so a walk can start on the bucket. */
typedef struct SortBucket {
    short head;
    unsigned char unmodeled_02[4];
    short tail;
    unsigned char unmodeled_08[4];
} SortBucket;

/* The view block svDrawSendViewSetup sends: a unit rotation with the origin, the screen scale and offset (z scaled by
 * 1/16, w cleared) and the quad corner matrix. */
typedef struct SvViewUpload {
    Matrix4 unit;
    Vector4 scale;
    Vector4 offset;
    Matrix4 view;
} SvViewUpload;

/* The state block of the draw programs: two matrices, the four corners of the quad the records are drawn on (one of
 * the corner tables below), and the texture clamp and the blend of the records. */
typedef struct DrawStatePacket {
    Matrix4 matrixA;    /* the view product written by the matrix pipeline */
    Matrix4 baseMatrix; /* the base matrix svDrawListAppendRecordA loads (the item matrix) */
    Vector4 corners[4]; /* copied from the corner table of the item's mode; sefClipPolygon transforms them */
    int repeatWrap;     /* nonzero: the texture repeats (CLAMP_1 0); 0: it is clamped in u and v (CLAMP_1 5) */
    u64 alpha;          /* the ALPHA_1 value of the blend (an svAlphaTestTable entry) */
} DrawStatePacket;

/* .bss of this file in address order: the sort chain, the matrix and vector scratch, the state block, the view
 * upload and the draw list. In the original svEffectCameraProjectionMatrix, svEffectScaledMatrix and svEffectMatrix
 * were names of the last three matrices of svEffectCameraMatrices. */
static SortItem svSortItems[SV_SORT_ITEM_LIMIT];
static SortBucket svSortBuckets[SV_SORT_BUCKET_COUNT];
static Matrix4 svEffectCameraMatrices[4];
#define svEffectCameraProjectionMatrix (svEffectCameraMatrices[1])
#define svEffectScaledMatrix (svEffectCameraMatrices[2])
#define svEffectMatrix (svEffectCameraMatrices[3])
static Vector4 svEffectScaleVector;
static DrawStatePacket svDrawStatePacketBuffer;
static SvViewUpload svViewUpload;
/* draw_list.c reaches the draw list too. */
DrawList svDrawList;
static u8 _scheduler[0x29C00];

/* One draw mode of the effect renderer: the address of its program in the code memory of vector unit 1 and the
 * quadwords of one of its records. svDrawMode indexes it. */
typedef struct SvDrawModeEntry {
    unsigned int programAddress;
    int recordQuadwords;
} SvDrawModeEntry;

#define SV_DRAW_MODE_COUNT 16

static const SvDrawModeEntry svDrawModeTable[SV_DRAW_MODE_COUNT] = {
    {0x0000, 0x00}, {0x06D0, 0x0E}, {0x09D8, 0x1C}, {0x01D8, 0x0E}, {0x0430, 0x1C}, {0x0D28, 0x11},
    {0x0D58, 0x22}, {0x0D38, 0x11}, {0x0D68, 0x22}, {0x0D48, 0x11}, {0x0D78, 0x22}, {0x1688, 0x0E},
    {0x18D8, 0x1C}, {0x0D88, 0x03}, {0x0DD8, 0x03}, {0x0000, 0x0E},
};

/* The addresses in the code memory of vector unit 1 of the programs the original ran besides the draw programs: the
 * view setup, and the state setups of the sprite modes (below 5, and 11 and 12) and of the other modes. */
#define SV_PROGRAM_VIEW_SETUP 0x50
#define SV_PROGRAM_STATE_SPRITE 0x80
#define SV_PROGRAM_STATE_SHAPE 0x110

/*
 * Clears the depth-sort state: the item count, the 0x200 bucket heads
 * (svSortBuckets, 12 bytes each) and the item table (svSortItems, 12 bytes
 * each). Every slot is set to -1, the empty marker.
 */
void x2_svSortReset(void) {
    x2_svSortCount = 0;
    memset(svSortBuckets, -1, sizeof(svSortBuckets));
    memset(svSortItems, -1, sizeof(svSortItems));
}

/*
 * Inserts an item (id, flags, depth) into the depth-sort buckets. The bucket
 * is depth * 20, clamped to 0x1FF; inside a bucket the items stay in
 * ascending depth order. Refused once 0x4B0 items are queued.
 */
void x2_svSortAdd(int id, int flags, float depth) {
    int itemIndex = x2_svSortCount;
    int bucketIndex;
    SortBucket *bucket;
    SortItem *item;
    SortItem *nextItem;
    SortItem *prev;
    int nextIndex;

    if (depth < 0.0f) {
        return;
    }
    bucketIndex = (int)(depth * 20.0f);
    if (bucketIndex >= SV_SORT_BUCKET_COUNT) {
        bucketIndex = SV_SORT_BUCKET_COUNT - 1;
    }
    if (itemIndex >= SV_SORT_ITEM_LIMIT) {
        return;
    }
    bucket = &svSortBuckets[bucketIndex];
    item = &svSortItems[itemIndex];
    /* The bucket head sits where an item keeps its next index, so the walk starts on the bucket. */
    prev = (SortItem *)bucket;
    if (bucket->head < 0) {
        bucket->head = itemIndex;
        bucket->tail = itemIndex;
        item->depth = depth;
        item->flags = flags;
        item->id = id;
    } else {
        item->id = id;
        item->flags = flags;
        item->depth = depth;
        for (;;) {
            if (prev->next < 0) {
                break;
            }
            nextIndex = prev->next;
            nextItem = &svSortItems[nextIndex];
            if (nextItem->depth < depth) {
                prev->next = itemIndex;
                item->next = nextIndex;
                break;
            }
            prev = nextItem;
        }
        if (prev->next < 0) {
            prev->next = itemIndex;
        }
    }
    x2_svSortCount++;
}

/* The four corners of the quad of a draw mode (x, y, z, w each): the default quad in the xy plane, the quad of mode 7
 * in the xz plane, of mode 9 in the yz plane, and the 2D sprite quad 200 units wide. */
static const Matrix4 svDefaultDrawStateTable = {
    {-1.0f, 1.0f, 0.0f, 1.0f}, {1.0f, 1.0f, 0.0f, 1.0f}, {-1.0f, -1.0f, 0.0f, 1.0f}, {1.0f, -1.0f, 0.0f, 1.0f}};
static const Matrix4 svMode7DrawStateTable = {
    {-1.0f, 0.0f, 1.0f, 1.0f}, {1.0f, 0.0f, 1.0f, 1.0f}, {-1.0f, 0.0f, -1.0f, 1.0f}, {1.0f, 0.0f, -1.0f, 1.0f}};
static const Matrix4 svMode9DrawStateTable = {
    {0.0f, 1.0f, -1.0f, 1.0f}, {0.0f, 1.0f, 1.0f, 1.0f}, {0.0f, -1.0f, -1.0f, 1.0f}, {0.0f, -1.0f, 1.0f, 1.0f}};
static const Matrix4 svSpriteDrawStateTable = {{-100.0f, 100.0f, 0.0f, 1.0f},
                                               {100.0f, 100.0f, 0.0f, 1.0f},
                                               {-100.0f, -100.0f, 0.0f, 1.0f},
                                               {100.0f, -100.0f, 0.0f, 1.0f}};

/* The ALPHA_1 values of the blends a record selects by its texture index, as (A - B) * C + D of the GS: 0x44
 * (Cs - Cd) * As + Cd, the usual blend; 0x48 Cs * As + Cd, additive; 0x8000000042 (0 - Cs) * As + Cd, subtractive
 * (FIX 0x80 unused); 0x6A (0 - 0) * FIX + Cd with FIX 0, nothing drawn. The pair table is the same blends with the
 * destination alpha Ad in place of As, for the second record of a pair. */
const u64 x2_svAlphaTestTable[4] = {0x44ULL, 0x48ULL, 0x8000000042ULL, 0x6AULL};
const u64 x2_svPairAlphaTable[4] = {0x54ULL, 0x58ULL, 0x8000000052ULL, 0x6AULL};
const Matrix4 x2_svUnitQuadCornerMatrix = {
    {0.0f, 0.0f, 1.0f, 0.0f},
    {1.0f, 0.0f, 1.0f, 0.0f},
    {0.0f, 1.0f, 1.0f, 0.0f},
    {1.0f, 1.0f, 1.0f, 0.0f},
};
const Vector4 x2_svDefaultVertexScale = {0.0f, 0.0f, 0.0f, 1.0f};

extern DrawStatePacket *x2_svDrawStatePacket;
extern Vector4 x2_svDefaultScreenParamsTail;

/* Starts the draw list (svDrawList) with both cursors at zero, in a frame allocation of the entry 57 count of the
 * mode (the world sprites for the 2D list, the screen sprites for the 3D one) and some more quadwords. Returns 0 when
 * the 3D count is 0 or nothing could be allocated, else the quadword count of the list. */
/* The records of the batch being built for the draw programs (see svQueue below). */
static int svQueueCount;

int x2_svDrawListBegin(int useFirst) {
    SefEntryCounts *counts;
    int quadwordCount;
    void *packetStart;

    counts = x2_sefEntryCountsEntryGet(57);
    if (useFirst != 0) {
        quadwordCount = counts->worldSprites + SV_DRAW_LIST_FIRST_OFFSET;
    } else {
        if (counts->screenSprites == 0) {
            return 0;
        }
        quadwordCount = counts->screenSprites + SV_DRAW_LIST_SECOND_OFFSET;
    }
    svDrawList.entries = 0;
    svQueueCount = 0;
    packetStart = x2_nmlPacketSetAttributeAlloc16N(quadwordCount);
    if (packetStart == 0) {
        return 0;
    }
    svDrawList.entries = (Quadword *)packetStart;
    svDrawList.flush_code = SV_DRAW_LIST_FLUSH_CODE;
    svDrawList.end_index = 0;
    svDrawList.begin_index = 0;
    return quadwordCount;
}

/*
 * Appends the first record of a batch at the end cursor: the code and the operands. The record starts at the old end,
 * which becomes begin_index, and end_index moves on by 2.
 */
void x2_svDrawListAppend(int code, int operand_a, int operand_b) {
    DrawListEntry *record;

    svDrawList.begin_index = svDrawList.end_index;
    /* Records of the batch before that were not sent are not sent with this one either. */
    svQueueCount = 0;
    record = (DrawListEntry *)(svDrawList.entries + svDrawList.begin_index);
    memset(record, 0, sizeof(*record));
    record->code = code;
    record->count_word = 0;
    record->operand_a = operand_a;
    record->operand_b = operand_b;
    svDrawList.end_index += 2;
}

/*
 * The draw programs.
 *
 * The original ran a program of its vector unit 1 over each batch of records: it moved the record's point into the
 * camera's clip space, built the four corners of the record's quad from the corner table of the state block, tested
 * them against the clip volume, divided them, took them to the drawing coordinates and handed each record to the
 * graphics chip as a textured, blended triangle strip of four vertices with the record's texture, test and blend
 * words. Here the records of a batch are kept as they are appended (svQueue) and the same computation is made in C
 * when the batch runs (sv_emit_run_draw_program); the strips go to the render services through x2_effect.h.
 */

/* What the program held when a batch ran: the view block of the last view setup (the screen scale and offset, and the
 * texture corners of the unit quad) and the state block last sent (the clip matrix, the base matrix, the corner table
 * and the clamp). */
static SvViewUpload svProgramView;
static DrawStatePacket svProgramState;
/* Lane z of the first record of the batch (svFogValue): nonzero when the record's scale applies before its point. */
static int svProgramScaleFirst;
/* PORT: margin tolerance (in 4:3 pixels) for full-width coverage checks (matching EFFECT_COVER_MARGIN). */
#define SV_WIDE_COVER_MARGIN 24.0f
/* PORT: capacity of the per-SefEffectRecord sticky wide latch table (covers x2_sefEffectRecordCount up to 256). */
#define SV_RECORD_WIDE_COUNT 256
/* PORT: unshrunk camera-locked volume matrix (lineKind == 7) spanning the full wide picture, paired with
 * svEffectCameraProjectionMatrix (svEffectCameraMatrices[1]) which stays 4:3-centered. */
static Matrix4 svVolumeMatrixWide;
/* PORT: set while drawing an effect record promoted to widescreen (kept separate for lineKind == 8
 * 2D sprites vs lineKind == 7 camera-locked 3D volume effects so neither pass contaminates the other). */
static int svProgramWide2d;
static int svProgramWideVol;

/* PORT: per-SefEffectRecord sticky wide promotion state, fingerprinted so slot reuse, re-init or teardown
 * always clears the latched flags. */
typedef struct SvRecordWideState {
    const void *inUse;
    const void *loadTag;
    int ownerKey;
    unsigned short groupKey;
    unsigned char wide2d;
    unsigned char wideVol;
} SvRecordWideState;

static const SefEffectRecord *svRecordWideTable;
static SvRecordWideState svRecordWide[SV_RECORD_WIDE_COUNT];

static void svRecordWideResetAll(void) {
    memset(svRecordWide, 0, sizeof(svRecordWide));
    svRecordWideTable = 0;
}

static SvRecordWideState *svRecordWideSync(int recordIndex, const SefEffectRecord *records,
                                           const SefEffectRecord *record) {
    SvRecordWideState *state;

    if (svRecordWideTable != records) {
        memset(svRecordWide, 0, sizeof(svRecordWide));
        svRecordWideTable = records;
    }
    if (recordIndex < 0 || recordIndex >= SV_RECORD_WIDE_COUNT) {
        return 0;
    }
    state = &svRecordWide[recordIndex];
    if (record == 0 || record->inUse == 0 || record->ownerKey == 0) {
        memset(state, 0, sizeof(*state));
        return 0;
    }
    if (state->inUse != record->inUse || state->loadTag != record->loadTag ||
        state->ownerKey != record->ownerKey || state->groupKey != record->value) {
        state->inUse = record->inUse;
        state->loadTag = record->loadTag;
        state->ownerKey = record->ownerKey;
        state->groupKey = record->value;
        state->wide2d = 0;
        state->wideVol = 0;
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
 * x2_effect_vertex's independent +-1e6 clamp would bend edges across the screen. */
#define SV_NEAR_MIN_W 1.0e-4f
#define SV_SCREEN_MAX 65536.0f

/* Whether a projected polygon has finite, bounded screen coordinates and overlaps the visible frame. */
static int svProjectedVisible(const float (*divided)[3], int count) {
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

/* PORT: computes the horizontal screen bounds (in 4:3 pixels) of one 2D screen sprite quad
 * (lineKind == 8). Returns 1 when the quad has finite bounds overlapping the 4:3 screen. */
static int svSprite2dXBounds(const float (*matrix)[4], const Vector4 *position, const Vector4 *point,
                             const Vector4 *scale, const Vector4 *coords, int scaleFirst,
                             const float (*corners)[4], float scaleX, float offsetX, float scaleY, float offsetY,
                             float *outMinX, float *outMaxX) {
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
        sx = clip[0] * scaleX + offsetX - (float)X2_DRAW_ORIGIN_X;
        sy = clip[1] * scaleY + offsetY - (float)X2_DRAW_ORIGIN_Y;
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

/* PORT: projects a camera-locked 3D (lineKind == 7) quad or polygon (clip-space corners produced
 * through the 4:3-shrunk volume matrix) to 4:3 screen-space X bounds [0..512]. Returns 1 when the
 * primitive is visible and bounded. */
static int svVolume3dClipBounds(const float clip[4][4], int isBoard, float scaleX, float offsetX, float scaleY,
                                float offsetY, float originX, float originY, float frameWidth, float frameHeight,
                                float extend, float *outMinX, float *outMaxX) {
    float divided[6][3];
    int count = 0;
    int allLeft = 1;
    int allRight = 1;
    int allTop = 1;
    int allBottom = 1;
    float minX = 1.0e9f;
    float maxX = -1.0e9f;
    int i;

    if (!isBoard) {
        float q;
        int allFar = 1;

        for (i = 0; i < 4; i++) {
            if (!svClipFinite(clip[i])) {
                return 0;
            }
        }
        if (!(clip[0][3] > SV_NEAR_MIN_W)) {
            return 0;
        }
        q = zgs_console_div(1.0f, clip[0][3]);
        for (i = 0; i < 4; i++) {
            if (!(clip[i][2] > clip[0][3])) {
                allFar = 0;
            }
            divided[i][0] = clip[i][0] * q;
            divided[i][1] = clip[i][1] * q;
            divided[i][2] = clip[i][2] * q;
        }
        if (allFar) {
            return 0;
        }
        count = 4;
    } else {
        int inNear = 0;
        int allFar = 1;

        for (i = 0; i < 4; i++) {
            if (!svClipFinite(clip[i])) {
                return 0;
            }
            if (clip[i][3] > SV_NEAR_MIN_W && clip[i][2] + clip[i][3] >= 0.0f) {
                inNear++;
            }
            if (!(clip[i][2] > clip[i][3])) {
                allFar = 0;
            }
        }
        if (inNear == 0 || allFar) {
            return 0;
        }
        if (inNear < 4) {
            SvNearClipVertex clipped[6];
            int clippedAllFar = 1;

            count = svClipQuadNear(clipped, clip, (const float (*)[4])x2_svUnitQuadCornerMatrix);
            if (count < 3) {
                return 0;
            }
            for (i = 0; i < count; i++) {
                float q;

                if (!svClipFinite(clipped[i].clip) || !(clipped[i].clip[3] > SV_NEAR_MIN_W)) {
                    return 0;
                }
                if (!(clipped[i].clip[2] > clipped[i].clip[3])) {
                    clippedAllFar = 0;
                }
                q = zgs_console_div(1.0f, clipped[i].clip[3]);
                divided[i][0] = clipped[i].clip[0] * q;
                divided[i][1] = clipped[i].clip[1] * q;
                divided[i][2] = clipped[i].clip[2] * q;
            }
            if (clippedAllFar) {
                return 0;
            }
        } else {
            for (i = 0; i < 4; i++) {
                float q = zgs_console_div(1.0f, clip[i][3]);

                divided[i][0] = clip[i][0] * q;
                divided[i][1] = clip[i][1] * q;
                divided[i][2] = clip[i][2] * q;
            }
            count = 4;
        }
    }

    for (i = 0; i < count; i++) {
        float sx = divided[i][0] * scaleX + offsetX;
        float sy = divided[i][1] * scaleY + offsetY;
        float px;
        float py;
        float x43;

        if (!(sx >= -SV_SCREEN_MAX && sx <= SV_SCREEN_MAX && sy >= -SV_SCREEN_MAX && sy <= SV_SCREEN_MAX)) {
            return 0;
        }
        px = sx - originX;
        py = sy - originY;
        if (px >= 0.0f) {
            allLeft = 0;
        }
        if (px <= frameWidth) {
            allRight = 0;
        }
        if (py >= 0.0f) {
            allTop = 0;
        }
        if (py <= frameHeight) {
            allBottom = 0;
        }
        x43 = px - extend;
        if (x43 < minX) {
            minX = x43;
        }
        if (x43 > maxX) {
            maxX = x43;
        }
    }
    if (allLeft || allRight || allTop || allBottom) {
        return 0;
    }
    *outMinX = minX;
    *outMaxX = maxX;
    return 1;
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
 * wideAnchorFill promotes a centered 2D sprite to ZR_ANCHOR_FILL on >4:3 frames. */
static void svProgramDrawQuad(const SvQueuedRecord *record, int drawMode, int wideAnchorFill) {
    const float (*corners)[4] = (const float (*)[4])svProgramState.corners;
    const float (*unit)[4] = (const float (*)[4])svProgramView.view;
    unsigned int clamp = svProgramState.repeatWrap != 0 ? 0 : 5;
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

                    if (!x2_effect_state(&state, record->tex0[layer], record->test[layer], record->alpha[layer], clamp,
                                         stScale)) {
                        continue;
                    }
                    for (i = 0; i < clipCount; i++) {
                        x2_effect_vertex(&vertices[i], clippedDivided[i], 0.0f, 0.0f, 1.0f,
                                         x2_effect_rgba(record->color));
                        svProgramTexture(&vertices[i], clipped[i].uv, &record->offset[layer], clippedQ[i], stScale);
                    }
                    x2_effect_draw(&state, X2_EFFECT_FAN, vertices, clipCount);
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

        if (!x2_effect_state(&state, record->tex0[layer], record->test[layer], record->alpha[layer], clamp, stScale)) {
            continue;
        }
        if (wideAnchorFill && state.anchor == ZR_ANCHOR_CENTRE) {
            state.anchor = ZR_ANCHOR_FILL;
        }
        for (corner = 0; corner < 4; corner++) {
            x2_effect_vertex(&vertices[corner], divided[corner], 0.0f, 0.0f, 1.0f, x2_effect_rgba(record->color));
            svProgramTexture(&vertices[corner], unit[corner], &record->offset[layer], perspective[corner], stScale);
        }
        x2_effect_draw(&state, X2_EFFECT_STRIP, vertices, 4);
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
    if (!x2_effect_state(&state, record->tex0[0], record->test[0], record->alpha[0], record->clamp, stScale)) {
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
        x2_effect_vertex(&vertices[i], divided[i], 0.0f, 0.0f, 1.0f, x2_effect_rgba(record->color));
        svProgramTexture(&vertices[i], poly[i].uv, &record->offset[0], polyQ[i], stScale);
    }
    x2_effect_draw(&state, X2_EFFECT_FAN, vertices, polyCount);
}

/* Runs the program of drawMode over the records of the batch, in their order, and empties the batch. */
static void svProgramRun(int drawMode) {
    int wideAnchorFill = 0;
    int i;

    if (x2_sRender.reso.frame_width > ZR_GAME_WIDTH && (drawMode == 3 || drawMode == 4) && svProgramWide2d) {
        wideAnchorFill = 1;
    }
    for (i = 0; i < svQueueCount; i++) {
        if (drawMode == 13 || drawMode == 14) {
            svProgramDrawPolygon(&svQueue[i]);
        } else if (drawMode > 0 && drawMode < 13) {
            svProgramDrawQuad(&svQueue[i], drawMode, wideAnchorFill);
        }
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
void x2_svDrawListEmit(DrawListEntry *records, int pending_count) {
    DrawListEntry *header;
    int drawMode;
    int divisor;
    int countMinusOne;

    drawMode = svDrawMode;
    divisor = svDrawModeTable[drawMode].recordQuadwords;
    header = (DrawListEntry *)(svDrawList.entries + svDrawList.begin_index);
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
void x2_svDrawListFlush(int pending_count) {
    DrawListEntry *entry;

    if (pending_count >= 3 && x2__draw3D != SV_RENDER_3D_MODEL && svDrawMode > 0) {
        x2_svDrawListEmit((DrawListEntry *)(svDrawList.entries + svDrawList.begin_index), pending_count);
        sv_emit_run_draw_program(svDrawMode, svDrawModeTable[svDrawMode].programAddress);
        entry = (DrawListEntry *)(svDrawList.entries + svDrawList.begin_index);
        x2_svDrawListAppend(SV_DRAW_LIST_FLUSH_CODE, entry->operand_a, entry->operand_b);
    }
}

void x2_svDrawListTryFlush(void) {
    int pending_count;

    pending_count = svDrawList.end_index - svDrawList.begin_index;
    if (pending_count >= SV_DRAW_LIST_FLUSH_THRESHOLD) {
        x2_svDrawListFlush(pending_count);
    }
}

/* The original sent its effect program to the code memory of vector unit 1 here. The port's program is the C code of
 * this file (svProgramRun), so nothing is sent. */
static void sv_emit_effect_program(void) {
}

void x2_svDrawLoadEffectMicrocode(void) {
    sv_emit_effect_program();
}

/* Takes the view setup as the program did: the screen scale and offset (z scaled by 1/16) and the texture corners of
 * the unit quad, and the clamp of the original's setup block (CLAMP_1 5: clamped in u and v), which the particles of
 * sdv.c draw with; its other fixed states (depth writes masked, bilinear filtering) every effect state keeps. The screen of a camera spans the picture's own width, the
 * default screen of the 2D sprites (_draw3D 1) the original picture. */
static void sv_emit_view_setup(const SvViewUpload *view, unsigned int programAddress) {
    (void)programAddress;
    svProgramView = *view;
    if (x2__draw3D == 1) {
        x2_effect_view_set_screen(&view->scale.x, &view->offset.x, (float)X2_DRAW_ORIGIN_X, (float)X2_DRAW_ORIGIN_Y,
                                  ZR_ANCHOR_CENTRE);
    } else {
        x2_effect_view_set_screen(&view->scale.x, &view->offset.x, 2048.0f - (float)(x2_sRender.reso.frame_width / 2),
                                  2048.0f - (float)(x2_sRender.reso.frame_height / 2), ZR_ANCHOR_PICTURE);
    }
    x2_effect_view_set_clamp(5);
}

/*
 * Sends the view setup: the view block (unit rotation, the screen scale and offset of the active camera or, in 3D
 * mode 1, the defaults, and svUnitQuadCornerMatrix) and the view setup program.
 */
void x2_svDrawSendViewSetup(void) {
    XglCamera *camera;

    camera = x2_xglStudioGetActiveCamera();
    /* PORT: match the original's SCISSOR_1 from the camera's window so event letterbox bands
     * clip smoke, rain, sky and fire effects. Full-frame windows leave scissor off so wide-picture
     * effect_cover draws span the sides; vertical-only letterbox windows in 2D sprite mode span
     * horizontally after anchor placement while still clipping top and bottom bands. */
    if (camera != 0) {
        const Vector4 *window = &camera->screen.window;
        int sx0 = (int)window->x;
        int sy0 = (int)window->y;
        int sx1 = (int)window->z;
        int sy1 = (int)window->w;
        int fullWidth = sx0 <= 0 && sx1 >= x2_sRender.reso.frame_width;
        int fullHeight = sy0 <= 0 && sy1 >= x2_sRender.reso.frame_height;

        if (sx1 > sx0 && sy1 > sy0 && !(fullWidth && fullHeight)) {
            if (x2__draw3D == 1 && fullWidth) {
                sx0 = -1024;
                sx1 = 1536;
            }
            x2_effect_view_set_scissor(1, sx0, sy0, sx1 - sx0, sy1 - sy0);
        } else {
            x2_effect_view_set_scissor(0, 0, 0, 0, 0);
        }
    } else {
        x2_effect_view_set_scissor(0, 0, 0, 0, 0);
    }
    Vu0CopyUnitMatrix(svViewUpload.unit, x2_MMathUnitMatrix);
    QuadwordCopyMatrix(svViewUpload.view, x2_svUnitQuadCornerMatrix);
    if (x2__draw3D == 1) {
        /* The default scale is svDefaultScreenParamsTail, the default offset the third vector of
         * svDefaultScreenParams. */
        svViewUpload.scale = x2_svDefaultScreenParamsTail;
        svViewUpload.offset = zgs_vec_load(&x2_svDefaultScreenParams[8]);
    } else {
        svViewUpload.scale = camera->screen.screenScale;
        svViewUpload.offset = camera->screen.screenOffset;
    }
    svViewUpload.scale.z = svViewUpload.scale.z * 0.0625f;
    svViewUpload.scale.w = 0;
    svViewUpload.offset.z = svViewUpload.offset.z * 0.0625f;
    svViewUpload.offset.w = 0;
    sv_emit_view_setup(&svViewUpload, SV_PROGRAM_VIEW_SETUP);
}

/* Sets the texture clamp and the blend of the state block. The original's block held them as A+D entries: CLAMP_1 (0,
 * repeat, when repeatWrap is set, else 5, clamped in u and v), ZBUF_1 0x9880 << 17 (PSMZ24, depth writes masked) and
 * ALPHA_1 (the svAlphaTestTable entry). */
void x2_svDrawSetState(short repeatWrap, int alphaIndex) {
    DrawStatePacket *state;

    state = x2_svDrawStatePacket;
    state->repeatWrap = repeatWrap != 0;
    state->alpha = x2_svAlphaTestTable[alphaIndex];
}

/* Takes the state block as the program did (svProgramState): the clip matrix, the base matrix, the corner table and the
 * clamp of the records (repeated when repeatWrap is set, else clamped in u and v), which svProgramDrawQuad reads. The
 * blend of the block is replaced by each record's own. */
static void sv_emit_draw_state(const DrawStatePacket *state, unsigned int programAddress) {
    (void)programAddress;
    svProgramState = *state;
    x2_effect_view_set_clip(&state->matrixA[0][0]);
}

void x2_svDrawSubmitMode(void) {
    if (x2__draw3D == SV_RENDER_3D_MODEL) {
        return;
    }
    if (svDrawMode < 5 || svDrawMode == 11 || svDrawMode == 12) {
        sv_emit_draw_state(x2_svDrawStatePacket, SV_PROGRAM_STATE_SPRITE);
    } else {
        sv_emit_draw_state(x2_svDrawStatePacket, SV_PROGRAM_STATE_SHAPE);
    }
}

/* VRAM size svAddImage reserves for a square 4-bit image of at most 16 pixels. */
#define SV_IMAGE_SQUARE_4BIT_VRAM 0x100
/* Mapper list sizes: list 0 is 0xE0000 bytes, the others 0xF0000; every list has capacity 0x10000. */
#define SV_LIST0_SIZE 0xE0000
#define SV_LIST_SIZE 0xF0000
#define SV_LIST_CAPACITY 0x10000
/* Bytes svAddClut advances the list by: a 256-colour or a 16-colour CLUT block. */
#define SV_CLUT_8BIT_BYTES 256
#define SV_CLUT_4BIT_BYTES 128
/* The type lists of the image mapper. */
#define SV_IMAGE_MAPPER_LIST_COUNT 57

/*
 * One 0x24-byte entry of the working image list svImageListCreate clears
 * and svGetImageItem indexes; only its address is ever taken in this
 * allocation, so its fields stay unmodeled.
 */
typedef struct SvImageItem {
    unsigned char unmodeled_00[0x24];
} SvImageItem;

/* _imageMapper: the 57 type lists of the image mapper. In the original the object ran up to sefGlobalTransform, with
 * four bytes to spare after the 57th list. */
typedef struct SvImageMapperStorage {
    SvTypeList typeLists[SV_IMAGE_MAPPER_LIST_COUNT];
} SvImageMapperStorage;

SvTypeList *x2_svGetTypeList(int type);
/* _imageList: a 0x1C-byte header (untouched by this allocation), SV_ENTRY_COUNT SvImageItem entries, a gap and a
 * table of 1024 floats, one object in the original. svImageListCreate clears the header and the items. */
typedef struct SvImageListStorage {
    unsigned char header[0x1C];
    SvImageItem items[SV_ENTRY_COUNT];
    unsigned char gap[0x28];
    float table[1024];
    unsigned char tail[12];
} SvImageListStorage;
static SvImageListStorage _imageList;
extern SvImageMapperStorage x2__imageMapper;

void *x2_svGetImageItem(int index) {
    return &_imageList.items[index];
}

void x2_svImageListCreate(void) {
    memset(&_imageList, 0, offsetof(SvImageListStorage, gap));
}

/* Releases every entry of a type list (the used flags), then resets its counters, tag and dimensions. */
void x2_svImageListDestroy(SvTypeList *typeList) {
    int index;

    for (index = 0; index < SV_ENTRY_COUNT; index++) {
        if (typeList->entries[index].used != 0) {
            typeList->entries[index].used = 0;
        }
    }
    x2_effect_mapper_set((int)(typeList - x2__imageMapper.typeLists), 0, 0);
    typeList->savedSize = typeList->size;
    typeList->total = 0;
    typeList->entryCount = 0;
    typeList->tag = 0;
    typeList->dimensions = 0;
    typeList->pendingCount = 0;
}

int x2_svImageListAlloc(SvTypeList *typeList) {
    int index;

    for (index = 0; index < SV_ENTRY_COUNT; index++) {
        if (typeList->entries[index].used == 0) {
            return index;
        }
    }
    return -1;
}

SvTypeList *x2_svGetTypeList(int type) {
    return &x2__imageMapper.typeLists[type];
}

SvTypeListEntry *x2_svGetImageListItemSub(int type, unsigned int flags) {
    SvTypeList *typeList;
    SvTypeListEntry *entry;
    int index;

    typeList = x2_svGetTypeList(type);
    entry = typeList->entries;
    index = 0;
    while (index < SV_ENTRY_COUNT) {
        if (entry->used != 0 && entry->type == (unsigned char)flags) {
            return entry;
        }
        entry++;
        index++;
    }
    return 0;
}

/* Looks the list up with the type 0 for flag 0x100, else with the given type; a negative type returns 0. */
SvTypeListEntry *x2_svGetImageListItem(int type, unsigned int flags) {
    if ((flags & 0x100) != 0) {
        type = 0;
    }
    if (type < 0) {
        return 0;
    }
    return x2_svGetImageListItemSub(type, flags);
}

/* Scans the type list `type` for an active entry whose name equals `name`; returns the entry or 0. */
SvTypeListEntry *x2_svGetResFromName(const char *name, int type) {
    SvTypeListEntry *entry;
    int index;

    entry = x2_svGetTypeList(type)->entries;
    for (index = 0; index < SV_ENTRY_COUNT; index++) {
        if (entry->used != 0 && strcmp(entry->name, name) == 0) {
            return entry;
        }
        entry++;
    }
    return 0;
}


typedef struct SvSuffix {
    char text[4];
} SvSuffix;

/*
 * Builds the texture parameters of a bitmap and its CLUT from a base name,
 * looking the resource names up with svGetResFromName (name pieces "bmp",
 * "pxy", "clt", "txy"): texture register bits, width and height scaled by
 * 0.01. Clears the parameter and returns 0 when either resource is missing.
 */
SvTexParam *x2_svGetPrmFromName(const char *resourceName, int type, SvTexParam *parameter) {
    char pairedName[128];
    SvTypeListEntry *primary;
    SvTypeListEntry *companion;
    const char *suffix;
    int stemLength;
    int isPxy;
    int pixelFormat;

    memset(parameter, 0, sizeof(*parameter));
    isPxy = 0;
    stemLength = strlen(resourceName);
    if (stemLength < 4) {
        return 0;
    }
    stemLength -= 3;
    suffix = resourceName + stemLength;
    if (strcmp(suffix, "bmp") == 0) {
        strcpy(pairedName, resourceName);
        *(SvSuffix *)(pairedName + stemLength) = *(const SvSuffix *)"clt";
    } else if (strcmp(suffix, "pxy") == 0) {
        strcpy(pairedName, resourceName);
        *(SvSuffix *)(pairedName + stemLength) = *(const SvSuffix *)"txy";
        isPxy = 1;
    } else {
        return 0;
    }
    primary = x2_svGetResFromName(resourceName, type);
    companion = x2_svGetResFromName(pairedName, type);
    if (primary != 0 && companion != 0) {
        if (isPxy != 0) {
            /* The two pointer locals stay: direct field stores changed the code. */
            PxyHeader *primaryPointer = primary->data;
            TxyBlock *companionPointer = companion->data;

            parameter->primaryData = primaryPointer;
            parameter->companionData = companionPointer;
        } else {
            if (primary->bitsPerPixel == 8) {
                pixelFormat = GS_PSMT8;
            } else {
                pixelFormat = GS_PSMT4;
            }
            parameter->tex0 = primary->basePointer | ((u64)(primary->bufferWidthPixels >> 6) << 14) |
                              ((u64)pixelFormat << 20) | ((u64)primary->textureWidthExponent << 26) |
                              ((u64)primary->textureHeightExponent << 30) | (1ULL << 34) /* TCC: RGBA */
                              | ((u64)companion->basePointer << 37) | (1ULL << 61);      /* CLD: load the CLUT */
            parameter->scaledWidth = primary->width * 0.01f;
            parameter->scaledHeight = primary->height * 0.01f;
        }
        return parameter;
    }
    memset(parameter, 0, sizeof(*parameter));
    return 0;
}

/* Small data after the bitmap name strings of svGetPrmFromName: the draw path flag and the visible entry count. */
short x2_svPolygonClipFlag = 0;
int x2_svVisibleEntryCount = 0;

/* Number of 128-pixel pages of a texture: 128x64 pages for PSMT8, 128x128 for PSMT4, width * height / 128 otherwise. */
int x2_svGetTexturePageCount(int pixelFormat, int width, int height) {
    int pages = 0;

    switch (pixelFormat) {
    case GS_PSMT8: { /* 128x64 pages */
        int roundedWidth;

        roundedWidth = width + 127;
        pages = roundedWidth / 128;
        pages = pages * ((height + 63) / 64);
        return pages;
    }
    case GS_PSMT4: /* 128x128 pages */ return ((width + 127) / 128) * ((height + 127) / 128);
    default: return (width * height) / 128;
    }
    return pages;
}

/* Buffer width of a texture in 64-pixel units, rounded up to an even number, for PSMT8 and PSMT4; 0 for other formats.
 */
int x2_svGetTextureBufferWidth(int pixelFormat, int width) {
    if (pixelFormat <= GS_PSMT4) {
        if (pixelFormat >= GS_PSMT8) {
            width = (width + 63) / 64;
            return width + (width & 1);
        }
    }
    return 0;
}

/* The original sent an image or a palette chunk to the texture area here (the image in its 8 or 4 bit format, a
 * palette as a 16 x 16 or 8 x 2 rectangle of 32-bit colours) at basePointer. The converter made these uploads and
 * stored the pictures of the file's image and palette pairs in its twin, which x2_effect.h finds by the same blocks,
 * so nothing is sent. */
static void sv_emit_image_upload(int basePointer, int psm, int bufferWidth, const void *data, int quadwordCount,
                                 int width, int height) {
    (void)basePointer;
    (void)psm;
    (void)bufferWidth;
    (void)data;
    (void)quadwordCount;
    (void)width;
    (void)height;
}

void x2_svLoadTexture(SvTypeListEntry *entry) {
    int psm;
    int quadwordCount;
    u16 basePointer;
    u16 width;
    u16 height;

    height = entry->height;
    basePointer = entry->basePointer;
    width = entry->width;
    psm = GS_PSMT8;
    if (entry->bitsPerPixel != 8) {
        psm = GS_PSMT4;
    }
    quadwordCount = (entry->bufferWidthPixels * height) / 16;
    sv_emit_image_upload(basePointer, psm, (entry->bufferWidthPixels >> 6) + 1, entry->data, quadwordCount, width,
                         height);
}

/* Uploads a palette: 16x16 for 8-bit entries, 8x2 for 4-bit. */
void x2_svLoadClut(SvTypeListEntry *entry) {
    u16 basePointer;

    basePointer = entry->basePointer;
    if (entry->bitsPerPixel == 8) {
        sv_emit_image_upload(basePointer, 0, 1, entry->data, 0x40, 0x10, 0x10);
        return;
    }
    sv_emit_image_upload(basePointer, 0, 1, entry->data, 4, 8, 2);
}

/* The original sent FLUSH before the first texture of a type list, so the uploads waited for the draws before them.
 * The draws are made in order here; what remains is to note which list's pictures the texture area now holds next to
 * mapper 0 (x2_effect_mapper_uploaded). */
static void sv_emit_upload_flush(const SvTypeList *typeList) {
    x2_effect_mapper_uploaded((int)(typeList - x2__imageMapper.typeLists));
}

int x2_svLoadImageList(SvTypeList *typeList) {
    int index;
    unsigned int imageCount;

    imageCount = 0;
    for (index = 0; index < SV_ENTRY_COUNT; index++) {
        if (typeList->entries[index].used) {
            if (typeList->entries[index].resourceKind == SV_RES_IMAGE) {
                if (imageCount == 0) {
                    sv_emit_upload_flush(typeList);
                }
                imageCount++;
                x2_svLoadTexture(&typeList->entries[index]);
            } else if (typeList->entries[index].resourceKind == SV_RES_CLUT) {
                x2_svLoadClut(&typeList->entries[index]);
            }
        }
    }
    return imageCount;
}

int x2_svAddModel(SvTypeList *typeList, SvResourceChunk *chunk);
int x2_svAddScript(SvTypeList *typeList, SvResourceChunk *chunk);

static int svGetSizeBit(unsigned int value) {
    unsigned int mask;
    int bitIndex;

    mask = 2;
    bitIndex = 1;
    while (bitIndex < 32) {
        if ((value & mask) != 0) {
            return bitIndex;
        }
        mask <<= 1;
        bitIndex++;
    }
    return 0;
}

/* Registers an image chunk in the type list: its pixels follow the 0x40-byte header. The VRAM size it reserves is
 * the chunk's byte size times half the ratio of its longer side to its shorter one (a square 4-bit image of at most
 * 16 pixels takes 0x100), and its base pointer is the list's running size in 64-byte units. */
int x2_svAddImage(SvTypeList *list, SvImageChunk *image) {
    SvTypeListEntry *entry;
    unsigned int width;
    unsigned int height;
    unsigned int storageSize;
    int index;

    index = x2_svImageListAlloc(list);
    if (index < 0) {
        return -1;
    }
    entry = &list->entries[index];
    entry->resourceKind = SV_RES_IMAGE;
    entry->data = image + 1;
    entry->typeFlags = image->typeFlags;
    entry->used = 1;
    entry->width = image->width;
    width = entry->width;
    entry->height = image->height;
    entry->bitsPerPixel = image->bitsPerPixel;
    entry->textureWidthExponent = svGetSizeBit(width);
    height = entry->height;
    entry->textureHeightExponent = svGetSizeBit(height);
    entry->name = image->name;
    storageSize = image->dataSize;
    if (image->bitsPerPixel == 4) {
        x2_u64 comparedHeight; /* height widened for the side comparisons */

        entry->bufferWidthPixels = (short)image->width >> 1;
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
        x2_u64 comparedHeight; /* height widened for the side comparisons */

        comparedHeight = height;
        if (comparedHeight != width) {
            if (comparedHeight < width) {
                storageSize *= (width / height) >> 1;
            } else {
                storageSize *= (height / width) >> 1;
            }
        }
        if (entry->height > entry->width) {
            entry->bufferWidthPixels = (short)image->width * (int)height / (int)width;
        } else {
            entry->bufferWidthPixels = image->width;
        }
    }
    entry->basePointer = list->savedSize >> 6;
    list->savedSize += storageSize >> 2;
    return index;
}

/* Adds a CLUT chunk as a list entry and advances savedSize by 256 (8 bits per pixel) or 128. Returns the entry
 * index, or -1 when the list is full. */
int x2_svAddClut(SvTypeList *typeList, SvClutChunk *chunk) {
    SvTypeListEntry *entry;
    int index;

    index = x2_svImageListAlloc(typeList);
    if (index < 0) {
        return -1;
    }
    entry = &typeList->entries[index];
    entry->data = chunk->data;
    entry->used = 1;
    entry->resourceKind = SV_RES_CLUT;
    entry->typeFlags = chunk->typeFlags;
    entry->width = chunk->width;
    entry->height = chunk->height;
    entry->bitsPerPixel = chunk->bitsPerPixel;
    entry->textureWidthExponent = svGetSizeBit(entry->width);
    entry->textureHeightExponent = svGetSizeBit(entry->height);
    entry->bufferWidthPixels = (short)chunk->width * 4;
    entry->name = chunk->name;
    entry->basePointer = typeList->savedSize >> 6;
    typeList->savedSize += entry->bitsPerPixel == 8 ? SV_CLUT_8BIT_BYTES : SV_CLUT_4BIT_BYTES;
    return index;
}

int x2_svAddModel(SvTypeList *typeList, SvResourceChunk *chunk) {
    SvTypeListEntry *entry;
    unsigned short typeFlags;
    int index;

    index = x2_svImageListAlloc(typeList);
    if (index < 0) {
        return -1;
    }
    entry = &typeList->entries[index];
    entry->resourceKind = SV_RES_MODEL;
    entry->name = &chunk->payload[8];
    typeFlags = chunk->typeFlags | 0x2000;
    entry->data = &chunk->payload[sizeof(chunk->payload)];
    entry->typeFlags = typeFlags;
    entry->used = 1;
    entry->height = 0;
    entry->width = 0;
    return index;
}

int x2_svAddScript(SvTypeList *typeList, SvResourceChunk *chunk) {
    SvTypeListEntry *entry;
    unsigned short typeFlags;
    int index;

    index = x2_svImageListAlloc(typeList);
    if (index < 0) {
        return -1;
    }
    entry = &typeList->entries[index];
    entry->resourceKind = SV_RES_SCRIPT;
    entry->name = &chunk->payload[8];
    typeFlags = chunk->typeFlags;
    entry->data = &chunk->payload[sizeof(chunk->payload)];
    entry->typeFlags = typeFlags;
    entry->used = 1;
    entry->height = 0;
    entry->width = 0;
    return index;
}

/* Registers a script resource of the list: its code sits at +0xC0 of the chunk (the entry's data), its data at +0x14
 * (kept as the entry's name), its id (typeFlags) at +0xA. The size words of the entry are cleared. */
int x2_svAddScript2(SvTypeList *typeList, SvResourceChunk *script) {
    int index;
    void *codePtr;
    void *dataPtr;
    SvTypeListEntry *entry;

    index = x2_svImageListAlloc(typeList);
    codePtr = (unsigned char *)script + 0xC0;
    dataPtr = (unsigned char *)script + 0x14;
    if (index < 0) {
        return -1;
    }
    entry = &typeList->entries[index];
    entry->resourceKind = SV_RES_SCRIPT;
    entry->name = (const char *)dataPtr;
    entry->data = codePtr;
    entry->typeFlags = (unsigned short)script->typeFlags;
    entry->used = 1;
    entry->height = 0;
    entry->width = 0;
    return index;
}

void x2_svAnalyzeChunk(SvTypeList *list, void *chunkFile) {
    SvResourceChunk *chunk;

    chunk = *(SvResourceChunk **)chunkFile;
    while (chunk->kind != 0) {
        switch (chunk->kind) {
        case 1:
        case 2: chunk = chunk + 1; continue;
        case SV_RES_IMAGE:
            x2_svAddImage(list, (SvImageChunk *)chunk);
            chunk = (SvResourceChunk *)((unsigned char *)chunk + chunk->byteSize);
            continue;
        case SV_RES_CLUT:
            x2_svAddClut(list, (SvClutChunk *)chunk);
            chunk = (SvResourceChunk *)((unsigned char *)chunk + chunk->byteSize);
            continue;
        case 7:
            x2_svAddImage(list, (SvImageChunk *)chunk);
            chunk = (SvResourceChunk *)((unsigned char *)chunk + chunk->byteSize);
            continue;
        case SV_RES_MODEL:
        case 9:
            x2_svAddModel(list, chunk);
            chunk = (SvResourceChunk *)((unsigned char *)chunk + chunk->byteSize);
            continue;
        case SV_RES_SCRIPT:
            x2_svAddScript(list, chunk);
            chunk = (SvResourceChunk *)((unsigned char *)chunk + chunk->byteSize);
            continue;
        case 10:
            x2_svAddScript2(list, chunk);
            chunk = (SvResourceChunk *)((unsigned char *)chunk + chunk->byteSize);
            continue;
        default: return;
        }
    }
}

/* Clears the 57 type lists of _imageMapper and gives each its sizes: list 0 starts with 0xE0000, the others with
 * 0xF0000 (lists 1..8 and the rest take separate, identical arms), and every capacity is 0x10000, set in each arm. */
void x2_svInitImageMapper(void) {
    unsigned int size;
    int capacity;
    int listIndex;

    memset(&x2__imageMapper, 0, sizeof(x2__imageMapper.typeLists));
    svRecordWideResetAll();
    for (listIndex = 0; listIndex < SV_IMAGE_MAPPER_LIST_COUNT; listIndex++) {
        x2_effect_mapper_set(listIndex, 0, 0);
    }
    for (listIndex = 0; listIndex < SV_IMAGE_MAPPER_LIST_COUNT; listIndex++) {
        if (listIndex <= 0) {
            size = SV_LIST0_SIZE;
            capacity = SV_LIST_CAPACITY;
        } else if (listIndex < 9) {
            size = SV_LIST_SIZE;
            capacity = SV_LIST_CAPACITY;
        } else {
            size = SV_LIST_SIZE;
            capacity = SV_LIST_CAPACITY;
        }
        x2__imageMapper.typeLists[listIndex].size = size;
        x2__imageMapper.typeLists[listIndex].savedSize = size;
        x2__imageMapper.typeLists[listIndex].capacity = capacity;

        x2__imageMapper.typeLists[listIndex].pendingCount = 0;
        x2__imageMapper.typeLists[listIndex].entryCount = 0;
        x2__imageMapper.typeLists[listIndex].tag = 0;
    }
}

void x2_svAddImageMapper(int typeListId, int entryCount, void *chunk, int tag) {
    SvTypeList *list;

    list = x2_svGetTypeList(typeListId);
    if (list->pendingCount != 0) {
        x2_svImageListDestroy(list);
    }
    list->tag = tag;
    list->entryCount = entryCount;
    list->pendingCount = list->pendingCount + 1;
    x2_svAnalyzeChunk(list, chunk);
    /* The file whose pictures the list's blocks name (chunk holds its address). */
    x2_effect_mapper_set(typeListId, *(void **)chunk, (unsigned int)list->size >> 6);
}

void x2_svDeleteImageMapper(int typeListId) {
    SvTypeList *list;

    list = x2_svGetTypeList(typeListId);
    if (list->pendingCount != 0) {
        x2_svImageListDestroy(list);
    }
}

void x2_svDeleteImageMapperID(int entryCount) {
    int listIndex;

    for (listIndex = 1; listIndex < 9; listIndex++) {
        if (x2__imageMapper.typeLists[listIndex].entryCount == entryCount) {
            x2_svImageListDestroy(&x2__imageMapper.typeLists[listIndex]);
            return;
        }
    }
}

/* Destroys the first list from 9 on whose dimensions word equals dimensions. The original's loop went one list
 * further, to index 57, past the 57 lists: that read took the word at +0x10 of the list after them (a word of
 * sefGlobalTransform's matrix). The loop stops at the last list. */
void x2_svDeleteImageMapperByDimensions(int dimensions) {
    int listIndex;

    for (listIndex = 9; listIndex < SV_IMAGE_MAPPER_LIST_COUNT; listIndex++) {
        if (x2__imageMapper.typeLists[listIndex].dimensions == dimensions) {
            x2_svImageListDestroy(&x2__imageMapper.typeLists[listIndex]);
            return;
        }
    }
}

void x2_svDeleteImageMapperData(int tag) {
    int listIndex;

    for (listIndex = 1; listIndex < 9; listIndex++) {
        if (x2__imageMapper.typeLists[listIndex].tag == tag) {
            x2_svImageListDestroy(&x2__imageMapper.typeLists[listIndex]);
            return;
        }
    }
}

#define SRS_KEPT_KEY_COUNT 6
/* The type list whose entry 0 is a direct effect (svGetScript returns it without a name search). */
#define SV_DIRECT_ENTRY_LIST 9
/* svSetZTestEnv's TEST_1 words: Z test on (GEQUAL) and always pass. */
#define SV_ZTEST_ON 0x5000D
#define SV_ZTEST_OFF 0x2000D

/* Returns the first free effect slot, or -1 when all are in use. */
int x2_srsFindFreeEffectSlot(void) {
    int index;

    for (index = 0; index < SRS_SLOT_COUNT; index++) {
        if (x2_srsRecordTable.slots[index].handle == 0) {
            return index;
        }
    }
    return -1;
}

/* Clears effect slot index: frees the buffer its record owns (by the record's kind), then
 * zeroes the record. */
void x2_srsFreeEffectSlot(unsigned int index) {
    if (index < SRS_SLOT_COUNT) {
        if (x2_srsRecordTable.slots[index].handle != 0) {
            if (x2_srsRecordTable.slots[index].kind == SRS_KIND_SM_BLOCK) {
                x2_smFree(x2_srsRecordTable.slots[index].handle);
            } else if (x2_srsRecordTable.slots[index].kind == SRS_KIND_GAME_RES_BLOCK) {
                x2_GameResBlockFreeByBuffer(x2_srsRecordTable.slots[index].handle);
            }
        }
        memset(&x2_srsRecordTable.slots[index], 0, sizeof(SrsRecord));
    }
}

/* Unloads effect slot `index`: deletes its image list (index + 9), then frees the slot. */
void x2_srsUnloadEffectSlot(unsigned int index) {
    if (index < SRS_SLOT_COUNT) {
        x2_svDeleteImageMapper(index + SRS_KEY_RECORD_COUNT);
        x2_srsFreeEffectSlot(index);
    }
}

/* Unloads the least recently used slot whose owner-only effect is not busy and whose kind is
 * 0. Returns its index, or -1 when no slot qualifies. */
int x2_srsEvictEffectSlot(void) {
    int index;
    int victim;
    int key;

    victim = SRS_SLOT_COUNT;
    x2_srsRecordTable.slots[SRS_SLOT_COUNT].stamp = -1;
    for (index = 0; index < SRS_SLOT_COUNT; index++) {
        if (x2_srsRecordTable.slots[index].handle == 0 || x2_srsRecordTable.slots[index].busy != 0 ||
            x2_srsRecordTable.slots[index].kind != 0) {
            continue;
        }
        key = x2_srsRecordTable.slots[index].key;
        if (!x2_sefIsFinishEffect2(key)) {
            continue;
        }
        if (x2_srsRecordTable.slots[index].stamp <= x2_srsRecordTable.slots[victim].stamp) {
            victim = index;
        }
    }
    if (victim != SRS_SLOT_COUNT) {
        x2_srsUnloadEffectSlot(victim);
        return victim;
    }
    return -1;
}

/* Evicts least recently used slots until a block of size can be allocated. Returns 1 once the allocation can be made,
 * or the negative eviction result when no slot is left to evict. */
int x2_srsEvictEffectSlotsForSize(int size) {
    int evicted;
    int allocation;

    evicted = 0;
    while (evicted >= 0) {
        evicted = x2_srsEvictEffectSlot();
        if (evicted < 0) {
            return evicted;
        }
        allocation = x2_smFindFree(size) != 0;
        if (allocation != 0) {
            break;
        }
    }
    return allocation;
}


extern int x2_srsKeptEffectKeys[];

/* Returns 1 when key is one of the six keys in srsKeptEffectKeys, else 0. */
int x2_srsIsEffectKeyListed(int key) {
    unsigned int index;

    for (index = 0; index < SRS_KEPT_KEY_COUNT; index++) {
        if (x2_srsKeptEffectKeys[index] == key) {
            return 1;
        }
    }
    return 0;
}

/* Unloads every in-use effect slot that is not owned by the current owner, not busy, not of
 * kind 2 and not listed in srsKeptEffectKeys. */
void x2_srsReleaseOtherOwnerEffectSlots(void) {
    int index;
    int currentOwner;

    currentOwner = x2_sefGetCurrentOwner();
    for (index = 0; index < SRS_SLOT_COUNT; index++) {
        if (x2_srsRecordTable.slots[index].handle == 0) {
            continue;
        }
        if (x2_srsRecordTable.slots[index].busy != 0) {
            continue;
        }
        if (x2_srsRecordTable.slots[index].kind == SRS_KIND_CALLER_BUFFER) {
            continue;
        }
        if (x2_srsRecordTable.slots[index].owner == currentOwner) {
            continue;
        }
        if (x2_srsIsEffectKeyListed(x2_srsRecordTable.slots[index].key)) {
            continue;
        }
        if (x2_sefIsFinishEffect2(x2_srsRecordTable.slots[index].key)) {
            x2_srsUnloadEffectSlot(index);
        }
    }
}

/* Makes effect effectId (a type 9 effect) resident in an effect slot. An effect already in a slot only takes
 * the current owner and a new stamp (0). Otherwise a free slot is taken, after releasing other owners'
 * slots (owner bits 28..29 set) or evicting slots for the file size; the slot uses buffer when given (kind
 * 2), else a buffer from smAlloc (kind 0) or, for owner mode 1, GameResBufferAlloc (kind 1). Returns 1 when
 * the data load starts, -1 on a bad id or a failed load, -2 when no slot or buffer is free (a mode 0 effect
 * is then queued with sefSetLoadQue). */
int x2_srsLoadEffectSlot(void *buffer, int effectId, int arg) {
    int charNo;
    int effectType;
    int owner;
    int ownerMode;
    int size;
    int index;
    int slot;
    char *effectName;

    if (effectId == 0) {
        return -1;
    }
    effectId = x2_sefCanonicalEffectId(effectId);
    x2_srsAnalyzeEftNo(effectId, &charNo, &effectType);
    if (effectType == 9) {
        owner = x2_sefGetCurrentOwner();
        ownerMode = (effectId >> 28) & 3;
        size = 0;
        for (index = 0; index < SRS_SLOT_COUNT; index++) {
            if (x2_srsRecordTable.slots[index].handle != 0 && x2_srsRecordTable.slots[index].key == effectId) {
                x2_srsRecordTable.slots[index].owner = owner;
                x2_srsRecordTable.slots[index].stamp = ++x2_srsEffectStamp;
                return 0;
            }
        }
        effectName = x2_srsGetEffectName(effectId);
        if (buffer == 0) {
            size = x2_srsGetFileLen(effectName);
            if (size == 0) {
                return -1;
            }
        }
        slot = x2_srsFindFreeEffectSlot();
        if (slot < 0 || (buffer == 0 && x2_smFindFree(size) == 0)) {
            if (ownerMode != 0) {
                x2_srsReleaseOtherOwnerEffectSlots();
            } else {
                x2_srsEvictEffectSlotsForSize(size);
            }
            slot = x2_srsFindFreeEffectSlot();
        }
        if (slot < 0) {
            if (ownerMode != 0) {
                return -2;
            }
            x2_sefSetLoadQue(effectId, arg);
            return -2;
        }
        memset(&x2_srsRecordTable.slots[slot], 0, sizeof(SrsRecord));
        if (buffer != 0) {
            x2_srsRecordTable.slots[slot].handle = buffer;
            x2_srsRecordTable.slots[slot].kind = SRS_KIND_CALLER_BUFFER;
            x2_srsRecordTable.slots[slot].owner = 0;
            x2_srsRecordTable.slots[slot].arg = 0;
            x2_srsRecordTable.slots[slot].stamp = ++x2_srsEffectStamp;
        } else {
            x2_srsRecordTable.slots[slot].handle = x2_smAlloc(size);
            if (x2_srsRecordTable.slots[slot].handle != 0) {
                x2_srsRecordTable.slots[slot].kind = SRS_KIND_SM_BLOCK;
                x2_srsRecordTable.slots[slot].owner = owner;
                x2_srsRecordTable.slots[slot].arg = arg;
                x2_srsRecordTable.slots[slot].size = size;
                x2_srsRecordTable.slots[slot].stamp = ++x2_srsEffectStamp;
            } else {
                if (((effectId >> 28) & 3) == 1) {
                    x2_srsRecordTable.slots[slot].handle = x2_GameResBufferAlloc(size);
                    if (x2_srsRecordTable.slots[slot].handle != 0) {
                        x2_srsRecordTable.slots[slot].kind = (effectId >> 28) & 3;
                        x2_srsRecordTable.slots[slot].owner = owner;
                        x2_srsRecordTable.slots[slot].arg = arg;
                        x2_srsRecordTable.slots[slot].size = size;
                        x2_srsRecordTable.slots[slot].stamp = ++x2_srsEffectStamp;
                    }
                }
                if (x2_srsRecordTable.slots[slot].handle == 0) {
                    if (ownerMode != 0) {
                        return -2;
                    }
                    x2_sefSetLoadQue(effectId, arg);
                    return -2;
                }
            }
        }
        x2_srsRecordTable.slots[slot].busy = 1;
        x2_srsRecordTable.slots[slot].key = effectId;
        if (x2_srsLoadEffectData(x2_srsRecordTable.slots[slot].handle, effectId) < 0) {
            x2_srsFreeEffectSlot(slot);
            return -1;
        }
        return 1;
    }
    return -1;
}

void x2_sefInitClipViewVolume(void *view);

/* Finds the entry for an effect id: entry 0 of a mapper from index 9 on when it is used and has a kind, else the first
 * script entry whose name matches the effect's stem. */
SvTypeListEntry *x2_svGetScript(int effectId) {
    int canonicalId;
    int typeListIndex;
    SvTypeList *typeList;
    char stem[0x100];
    int entryIndex;
    SvTypeListEntry *entry;

    if (effectId == 0) {
        return 0;
    }
    canonicalId = x2_sefCanonicalEffectId(effectId);
    typeListIndex = x2_sefSearchMapperIndex(canonicalId);
    if (typeListIndex < 0) {
        return 0;
    }
    typeList = &x2__imageMapper.typeLists[typeListIndex];
    if (typeListIndex >= SV_DIRECT_ENTRY_LIST && typeList->entries[0].used != 0 &&
        typeList->entries[0].resourceKind != 0) {
        return &typeList->entries[0];
    }
    x2_srsFormatEffectStem(canonicalId, stem, 1);
    for (entryIndex = 0; entryIndex < SV_ENTRY_COUNT; entryIndex++) {
        if (typeList->entries[entryIndex].used != 0 && typeList->entries[entryIndex].resourceKind == SV_RES_SCRIPT &&
            typeList->entries[entryIndex].name != (const char *)-1) {
            if (strncmp(stem, typeList->entries[entryIndex].name, strlen(stem)) == 0) {
                return &typeList->entries[entryIndex];
            }
        }
    }
    return 0;
}

/* The original sent its mapper environment here (svMapperPacketEnv: a texture flush), so the draws after a switch of
 * the image mapper read the textures just loaded. The pictures of the port need no flush. */
static void sv_emit_mapper_env(void) {
}

/* Runs after every mapper switch. */
void x2_svRefMapperPacket(void) {
    sv_emit_mapper_env();
}

/* Selects the depth test of the records: SV_ZTEST_ON (alpha test GREATER than 0, depth test GEQUAL) or SV_ZTEST_OFF
 * (alpha test GREATER than 0, depth test ALWAYS). */
void x2_svSetZTestEnv(int enable) {
    if (enable != 0) {
        svDrawTestWord = SV_ZTEST_ON;
    } else {
        svDrawTestWord = SV_ZTEST_OFF;
    }
    svZTestEnable = enable;
}

/* The two clip matrices sefInitClipViewVolume takes from a camera (the original kept them in vector registers): the
 * first for the far side tests of sefClipViewVolumeA, the second for its near side tests. */
static Matrix4 svClipMatrices[2];
/* The matrix sefTransformClipPoint applies (the camera's view matrix, set by sefCullSchedulerEntries; the original
 * kept it in vector registers too). */
static Matrix4 svClipTransform;

void x2_sefInitClipViewVolume(void *view) {
    memcpy(svClipMatrices, view, sizeof(svClipMatrices));
}

extern s16 x2__sefBattleMode;

/*
 * The clip test of an effect against the view volume: always 0 (inside) in battle mode. Otherwise the point (model's x,
 * y and z, w 1) goes through the second clip matrix, and its x, y and z must each be below limit; then through the
 * first, with the same test. Returns 1 at the first lane that is not below limit (a lane that is not a number
 * included), else 0.
 */
int x2_sefClipViewVolumeA(const Vector4 *model, float limit) {
    Vector4 point;
    Vector4 clipped;

    if (x2__sefBattleMode != 0) {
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

extern Vector4 x2_svColorMaxVector;

/* The fixed TEST_1 data (0x31003) and alpha data (0x4A) of the first record of a pair. */
#define SV_TEST_FIXED_DATA 0x31003
#define SV_ALPHA_FIXED_DATA 0x4A

/* The argument block the item draw (svDrawImageItem) and the sorted-image draw (svDrawSortedImages) hand to the record
 * builders: the vector quad (the point's scale) and the draw-mode bits (-1 before the first line). The original's
 * block also held two references to packet data the builders did not read. */
typedef struct SvDrawCall {
    Vector4 *quad;
    int mode;
} SvDrawCall;

/* The colour of a record: the point's integer colour, or, when a vertex scale is set, that colour as floats times the
 * scale, with x, y and z limited to svColorMaxVector, converted back to integers toward zero. */
static void svScaleColor(int out[4], const int color[4], const Vector4 *scale) {
    float lanes[4];

    if (scale == 0) {
        out[0] = color[0];
        out[1] = color[1];
        out[2] = color[2];
        out[3] = color[3];
        return;
    }
    lanes[0] = zgs_vec_from_fixed(color[0], 0) * scale->x;
    lanes[1] = zgs_vec_from_fixed(color[1], 0) * scale->y;
    lanes[2] = zgs_vec_from_fixed(color[2], 0) * scale->z;
    lanes[3] = zgs_vec_from_fixed(color[3], 0) * scale->w;
    lanes[0] = zgs_vec_min(lanes[0], x2_svColorMaxVector.x);
    lanes[1] = zgs_vec_min(lanes[1], x2_svColorMaxVector.y);
    lanes[2] = zgs_vec_min(lanes[2], x2_svColorMaxVector.z);
    out[0] = zgs_vec_to_fixed(lanes[0], 0);
    out[1] = zgs_vec_to_fixed(lanes[1], 0);
    out[2] = zgs_vec_to_fixed(lanes[2], 0);
    out[3] = zgs_vec_to_fixed(lanes[3], 0);
}

/* The two PRIM words a 2D point keeps in its drift vector: the primary one in x and y, the secondary one in z and w. */
static u64 svPointPrim(const SefPoint *point, int secondary) {
    u64 prim;

    memcpy(&prim, secondary ? &point->drift.z : &point->drift.x, sizeof(prim));
    return prim;
}

/* The current matrix (x2_vu0CurrentMatrix) = matrix. */
static void svLoadCurrent(const Matrix4 matrix) {
    memcpy(x2_vu0CurrentMatrix, matrix, sizeof(Matrix4));
}

/* The current matrix = the identity rotation with point as row 3. */
static void svLoadCurrentAt(const Vector4 *point) {
    memcpy(x2_vu0CurrentMatrix, x2_vu0IdentityMatrix, sizeof(Vector4) * 3);
    zgs_vec_store(x2_vu0CurrentMatrix[3], zgs_vec_load(point));
}

/* Rows 0 to 3 of the current matrix times x, y, z and w of scale, all four lanes. */
static void svScaleCurrentRows(const Vector4 *scale) {
    zgs_vec_set_row(x2_vu0CurrentMatrix, 0, zgs_vec_scale(zgs_vec_row(x2_vu0CurrentMatrix, 0), scale->x));
    zgs_vec_set_row(x2_vu0CurrentMatrix, 1, zgs_vec_scale(zgs_vec_row(x2_vu0CurrentMatrix, 1), scale->y));
    zgs_vec_set_row(x2_vu0CurrentMatrix, 2, zgs_vec_scale(zgs_vec_row(x2_vu0CurrentMatrix, 2), scale->z));
    zgs_vec_set_row(x2_vu0CurrentMatrix, 3, zgs_vec_scale(zgs_vec_row(x2_vu0CurrentMatrix, 3), scale->w));
}

/* Rows 0 to 2 of the current matrix times x, y and z, all four lanes; row 3 is kept. */
static void svScaleCurrentRows3(float x, float y, float z) {
    zgs_vec_set_row(x2_vu0CurrentMatrix, 0, zgs_vec_scale(zgs_vec_row(x2_vu0CurrentMatrix, 0), x));
    zgs_vec_set_row(x2_vu0CurrentMatrix, 1, zgs_vec_scale(zgs_vec_row(x2_vu0CurrentMatrix, 1), y));
    zgs_vec_set_row(x2_vu0CurrentMatrix, 2, zgs_vec_scale(zgs_vec_row(x2_vu0CurrentMatrix, 2), z));
}

/* Rows 0 to 2 of the current matrix times x, y and z, lanes x, y and z only; lane w and row 3 are kept. */
static void svScaleCurrentRows3XYZ(float x, float y, float z) {
    zgs_vec_set_row(x2_vu0CurrentMatrix, 0, zgs_vec_scale_xyz(zgs_vec_row(x2_vu0CurrentMatrix, 0), x));
    zgs_vec_set_row(x2_vu0CurrentMatrix, 1, zgs_vec_scale_xyz(zgs_vec_row(x2_vu0CurrentMatrix, 1), y));
    zgs_vec_set_row(x2_vu0CurrentMatrix, 2, zgs_vec_scale_xyz(zgs_vec_row(x2_vu0CurrentMatrix, 2), z));
}

/* (1, 1, 1, 1), the vector a record takes instead of the point's scale when its image flags have 0x10. */
static Vector4 svOnes(void) {
    return zgs_vec_make(1.0f, 1.0f, 1.0f, 1.0f);
}

/*
 * The records of the draw programs (14 quadwords for one, 28 or 34 for a pair, 17 for a slot) all began with a GIF tag
 * of a textured, alpha-blended triangle strip of four vertices (the quad corners of the state block through the
 * record's matrix), each vertex ST and XYZ2 with one RGBAQ, and the A+D entries TEX0_1 (tex0), TEST_1 (test) and
 * ALPHA_1 (alpha). In a pair the first record drew the texture of the point's second image packet with TEST_1 0x31003
 * (alpha and depth tests always passing) and ALPHA_1 0x4A (the colour kept, only the destination alpha written), and
 * the second record blended the first image's texture by that destination alpha (an svPairAlphaTable entry).
 */

/* Kind C sprite record (modes 1 to 4): queued for the batch's program with the colour (four integers, 0x80 = 1.0),
 * the position, the texture offset (the point's drift, kept as a doubleword), the point moved by the rows (the
 * point's point vector), the image's size on each axis (u, v, 0, 1), the scale of the rows (the point's scale) and
 * the point's matrix. A pair draws the second image (tex0, test 0x31003: every test passes, alpha 0x4A: only the
 * destination alpha is written) with the secondary offset, then the first image (pairTex0, pairTest, pairAlpha: blended
 * by that destination alpha) with the primary one. */
static void sv_emit_sprite_record(int pair, u64 tex0, u64 test, u64 alpha, u64 pairTex0, u64 pairTest, u64 pairAlpha,
                                  const int color[4], const Vector4 *position, u64 prim, u64 pairPrim,
                                  const Vector4 *extraState, const Vector4 *coords, const Vector4 *pointB,
                                  const Matrix4 matrix) {
    SvQueuedRecord *record = svQueueNext();

    record->layers = pair ? 2 : 1;
    record->tex0[0] = tex0;
    record->test[0] = test;
    record->alpha[0] = alpha;
    record->tex0[1] = pairTex0;
    record->test[1] = pairTest;
    record->alpha[1] = pairAlpha;
    record->offset[0] = svOffsetFromWord(prim);
    record->offset[1] = svOffsetFromWord(pairPrim);
    memcpy(record->color, color, sizeof(record->color));
    record->position = *position;
    record->point = *extraState;
    record->coords = *coords;
    record->scale = *pointB;
    memcpy(record->matrix, matrix, sizeof(Matrix4));
}

/*
 * Appends a kind C draw record (14 quadwords): the image's tex0, svDrawTestWord, the alpha word, the first point, the
 * colour (scaled by svVertexScale when set), the primary prim, the extra state, the coordinates (u, v, 0, 1), the
 * second point and the point's matrix.
 */
void x2_svDrawListAppendSpriteRecord(SefPoint *state, u64 alpha) {
    int color[4];
    Vector4 coords;

    svScaleColor(color, state->color.lane, svVertexScale);
    coords = zgs_vec_make(state->curve.segment_a->scaledWidth, state->curve.segment_a->scaledHeight, 0.0f, 1.0f);
    sv_emit_sprite_record(0, state->curve.segment_a->tex0, svDrawTestWord, alpha, 0, 0, 0, color, &state->position,
                          svPointPrim(state, 0), 0, &state->point, &coords, &state->scale, state->matrix);
    svDrawList.end_index += 14;
}

/*
 * Appends a pair of kind C draw records (28 quadwords): the first carries the second image's tex0, the fixed test
 * word 0x31003 and alpha 0x4A; the second the first image's tex0, svDrawTestWord and the alpha argument. The colour
 * (scaled by svVertexScale when set) goes to both, the secondary and primary prims to the first and second, then the
 * first point, the extra state, coordinates (u, v, 0, 1), second point and matrix like svDrawListAppendSpriteRecord.
 */
void x2_svDrawListAppendSpriteRecordPair(SefPoint *state, u64 alpha) {
    int color[4];
    Vector4 coords;

    svScaleColor(color, state->color.lane, svVertexScale);
    coords = zgs_vec_make(state->curve.segment_a->scaledWidth, state->curve.segment_a->scaledHeight, 0.0f, 1.0f);
    sv_emit_sprite_record(1, state->curve.segment_b->tex0, SV_TEST_FIXED_DATA, SV_ALPHA_FIXED_DATA,
                          state->curve.segment_a->tex0, svDrawTestWord, alpha, color, &state->position, svPointPrim(state, 1), svPointPrim(state, 0), &state->point,
                          &coords, &state->scale, state->matrix);
    svDrawList.end_index += 28;
}

extern int x2_svFogValue;
extern Matrix4 x2_sefCameraMatrix[1];

/* Builds the current matrix from the fixed matrix, the identity with the point as translation, or the matrix at
 * svRecordMatrix, multiplies in the point's matrix and scales the rows; useItemRows also replaces rows 0..2 by the
 * point's rotated rows and applies the camera rows to the right. */
void x2_svBuildItemMatrix(Vector4 *point, SefPoint *transform, int useFixedMatrix, int useItemRows) {
    if (useFixedMatrix != 0) {
        svLoadCurrent(svEffectMatrix);
        x2_vu0TransformPoint(point);
        x2_vu0CurMatrixMul(transform->matrix);
        svScaleCurrentRows(&svEffectScaleVector);
    } else {
        if (svRecordMatrix != 0) {
            svLoadCurrent(*svRecordMatrix);
            x2_vu0TransformPoint(point);
        } else {
            svLoadCurrentAt(point);
        }
        x2_vu0CurMatrixMul(transform->matrix);
    }
    if (x2_svFogValue != 0) {
        svScaleCurrentRows(&transform->scale);
        if (x2_svFogValue >= 0) {
            x2_vu0TransformPoint(&transform->point);
        }
    } else {
        x2_vu0TransformPoint(&transform->point);
        svScaleCurrentRows(&transform->scale);
    }
    if (useItemRows != 0) {
        memcpy(x2_vu0CurrentMatrix, transform->rotated_rows, sizeof(transform->rotated_rows));
        svScaleCurrentRows(&svEffectScaleVector);
        svScaleCurrentRows(&transform->scale);
        x2_vu0CurMatrixMulRows3((Vector4 *)x2_sefCameraMatrix[0]);
    }
}

extern const u64 x2_svStencilTable[];
extern XglLightSet *x2_svActiveLightSet;
extern const f32 x2_svSortOffsetScale;

/* The colour as the light set takes it: x, y and z of the integer colour as floats divided by 128 (times 1/128), w the
 * integer w as a float. */
static Vector4 svLightColor(const int color[4]) {
    Vector4 light;

    light.x = zgs_vec_from_fixed(color[0], 0) * 0.0078125f;
    light.y = zgs_vec_from_fixed(color[1], 0) * 0.0078125f;
    light.z = zgs_vec_from_fixed(color[2], 0) * 0.0078125f;
    light.w = zgs_vec_from_fixed(color[3], 0);
    return light;
}

/* Sets the render state of one model point and submits it: the stencil word from the table at svStencilTable, the
 * point's colour as the ambient colours of the light sets, the matrix, the transparency (the colour's w), the flag
 * bits and the fog override, then the scale and the submit. */
void x2_svSetModelRenderState(SefPoint *item, Matrix4 *matrix, int scale) {
    u64 stencil;
    XglLightSet *view;
    SefFogOverride *fog;
    int itemFlags;
    int vertex[4];
    unsigned int transparency;
    SefImagePacket *part;

    transparency = (unsigned int)item->color.lane[3];
    if (item->textureIndex.i == 0 && transparency == 0x80) {
        stencil = 0;
    } else {
        stencil = x2_svStencilTable[item->textureIndex.i];
    }
    svEffectLightSet.ambientColor = svLightColor(item->color.lane);
    svScaleColor(vertex, item->color.lane, svVertexScale);
    /* svActiveLightSet is a light set; its two ambient colours take the scaled colour */
    view = x2_svActiveLightSet;
    view->ambientColor = svLightColor(vertex);
    view->ambientColorLower = view->ambientColor;

    /* The model and its texture: the image and palette words of the point's image packet.
     * Mutate global PXY next-model stencil state only when a model will actually be submitted so
     * null-texture effect points cannot leak stencil/subtractive blend onto subsequent models. */
    part = item->curve.segment_a;
    if (part != 0 && part->palette != 0 && part->image != 0) {
        x2_nmlModelSetStencil(stencil);
        if (stencil != 0) {
            x2_nmlModelSetStencilAlpha(stencil);
        }
        itemFlags = svItemDrawFlags;
        x2_pxySetLightCopy(x2_svActiveLightSet);
        x2_pxySetAnimTime(item->age);
        x2_nmlModelSetTexture((TxyBlock *)part->palette);
        x2_nmlModelSetDrawMatrix(*matrix);
        x2_nmlModelSetTransparency((float)transparency * 0.0078125f);
        if ((itemFlags & 1) != 0) {
            x2_nmlModelSetRenderLevel(4);
        }
        if ((itemFlags & 8) != 0) {
            x2_nmlModelSetZwrite(1);
        } else {
            x2_nmlModelSetZwrite(0);
        }
        if ((itemFlags & 2) != 0) {
            x2_nmlModelSetRenderLevel(8);
        }
        if ((itemFlags & 0x80) != 0) {
            x2_nmlModelSetRenderLevel(0x200);
        }
        if ((itemFlags & 0x40) != 0) {
            x2_nmlModelSetRenderLevel(0x100);
        } else {
            fog = x2_sefGetFogOverrideBlock();
            if (fog->enabled != 0) {
                x2_nmlModelSetFogCol(&fog->fogColor);
                x2_nmlModelSetFogDist(fog->dist[0], fog->dist[1], fog->dist[2], fog->dist[3]);
            }
        }
        if (scale > 0) {
            x2_nmlModelSetSortOffset((float)scale * x2_svSortOffsetScale);
        }
        x2_nmlModelSetScale(&item->scale);
        x2_pxySubmitModel((PxyHeader *)part->image);
    }
}

/* Screen vertex written by svProjectVertex: x and y in 12.4 fixed point, then z and the clip flags. */
typedef struct SvScreenVertex {
    int x;
    int y;
    int z;
    int clipFlags;
} SvScreenVertex;

/* One unit of screen space is 16 subpixel steps (12.4 fixed point coordinates). */
#define SV_SUBPIXEL_STEPS 16.0f

/* Projects a homogeneous vertex to the screen: divides by w, flags 0x8000 when the result lies outside the unit cube,
 * then applies the active camera's screen scale and offset. Returns the flags. */
int x2_svProjectVertex(SvScreenVertex *out, Matrix4 *matrix, const Vector4 *vector) {
    Vector4 clip;
    float invW;
    int clipFlags;
    XglCamera *camera;

    x2_MMathApplyMatrix(&clip, matrix, vector);
    invW = zgs_console_div(1.0f, clip.w);
    clip = zgs_vec_scale_xyz(clip, invW);
    if (clip.x < -1.0f || 1.0f < clip.x || clip.y < -1.0f || 1.0f < clip.y || clip.z < -1.0f || 1.0f < clip.z) {
        clipFlags = 0x8000;
    } else {
        clipFlags = 0;
    }
    out->clipFlags = clipFlags;
    camera = x2_xglStudioGetActiveCamera();
    /* x, y and z: clip * screen scale + screen offset * 1; w is kept. */
    clip.x = clip.x * camera->screen.screenScale.x + camera->screen.screenOffset.x * 1.0f;
    clip.y = clip.y * camera->screen.screenScale.y + camera->screen.screenOffset.y * 1.0f;
    clip.z = clip.z * camera->screen.screenScale.z + camera->screen.screenOffset.z * 1.0f;
    out->z = (int)clip.z;
    out->x = (int)(clip.x * SV_SUBPIXEL_STEPS);
    out->y = (int)(clip.y * SV_SUBPIXEL_STEPS);
    return out->clipFlags;
}

/* Signed distance of a point (its w) from a clip plane whose offset comes from MMathVectorDotProduct. */
f32 x2_sefClipPlaneDistance(Vector4 *plane, Vector4 *point) {
    return -(x2_MMathVectorDotProduct(plane, point) + plane->w);
}

/* Intersects the segment p1-p2 with a plane (one divide); writes the crossing point with w = 1:
 * p1 + (p1 - p2) * -(plane . p1 + plane.w) / (plane . (p1 - p2)), the dot products of x, y and z summed in that
 * order. */
void x2_sefClipEdgeToPlane(Vector4 *out, const Vector4 *plane, const Vector4 *p1, const Vector4 *p2) {
    Vector4 edge;
    float distance;
    float slope;
    float q;

    edge = zgs_vec_make(p1->x - p2->x, p1->y - p2->y, p1->z - p2->z, 1.0f);
    distance = plane->x * p1->x + plane->y * p1->y;
    distance = distance + plane->z * p1->z;
    slope = plane->x * edge.x + plane->y * edge.y;
    slope = slope + plane->z * edge.z;
    distance = distance + plane->w;
    distance = 0.0f - distance;
    q = zgs_vec_quotient(distance, slope);
    edge.x = edge.x * q;
    edge.y = edge.y * q;
    edge.z = edge.z * q;
    edge.x = edge.x + p1->x;
    edge.y = edge.y + p1->y;
    edge.z = edge.z + p1->z;
    *out = edge;
}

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

/* Clips the state block's quad, transformed by matrix, against the first five planes of the active camera's view
 * volume (Sutherland-Hodgman, two vertex buffers). Each surviving vertex goes to out as a pair: the position with
 * w = 1, then the first row of svUnitQuadCornerMatrix with x and y replaced by the position's projections on the
 * quad's two edges. The matrix becomes the current matrix. Returns the vertex count, 0 when the quad is degenerate
 * or clipped away. */
int x2_sefClipPolygon(void *slot, Matrix4 *matrix, SvClipVertex *out) {
    int vertexCounts[2];
    float edgeLengths[2];
    Vector4 corners[4];
    Vector4 edges[2];
    SefClipVertex clipBuffers[2][9];
    Vector4 offset;
    int planeIndex;
    XglCamera *camera;
    DrawStatePacket *drawPacket;
    Vector4 *planeVector;
    Vector4 *origin;
    Vector4 *dst;
    int currentBuffer;
    int nextBuffer;
    int packetCorner;
    int clipCount;
    int i;
    int nextVertex;

    camera = x2_xglStudioGetActiveCamera();
    currentBuffer = 0;
    vertexCounts[1] = 0;
    vertexCounts[0] = 0;
    svLoadCurrent(*matrix);
    drawPacket = x2_svDrawStatePacket;
    for (i = 0; i < 4; i++) {
        if (i == 2) {
            packetCorner = 3;
        } else if (i == 3) {
            packetCorner = 2;
        } else {
            packetCorner = i;
        }
        corners[i] = zgs_vec_apply(x2_vu0CurrentMatrix, drawPacket->corners[packetCorner]);
        clipBuffers[currentBuffer][i].vector = corners[i];
    }
    vertexCounts[currentBuffer] = 4;
    origin = &corners[0];
    Vu0SubVectorXYZ(&edges[0], &corners[1], origin);
    Vu0SubVectorXYZ(&edges[1], &corners[3], origin);
    edgeLengths[0] = x2_MMathVectorDotProduct(&edges[0], &edges[0]);
    edgeLengths[1] = x2_MMathVectorDotProduct(&edges[1], &edges[1]);
    if (edgeLengths[0] == 0.0f || edgeLengths[1] == 0.0f) {
        return 0;
    }
    for (planeIndex = 0; planeIndex < 5; planeIndex++) {
        planeVector = &camera->volume[0].plane[planeIndex].vector;
        nextBuffer = currentBuffer ^ 1;
        for (i = 0; i < vertexCounts[currentBuffer]; i++) {
            clipBuffers[currentBuffer][i].element[3] =
                x2_sefClipPlaneDistance(planeVector, &clipBuffers[currentBuffer][i].vector);
        }
        clipCount = 0;
        for (i = 0; i < vertexCounts[currentBuffer]; i++) {
            nextVertex = (i + 1) % vertexCounts[currentBuffer];
            if (clipBuffers[currentBuffer][i].element[3] >= 0.0f) {
                clipBuffers[nextBuffer][clipCount++] = clipBuffers[currentBuffer][i];
                if (clipBuffers[currentBuffer][nextVertex].element[3] < 0.0f) {
                    x2_sefClipEdgeToPlane(&clipBuffers[nextBuffer][clipCount++].vector, planeVector,
                                       &clipBuffers[currentBuffer][i].vector,
                                       &clipBuffers[currentBuffer][nextVertex].vector);
                }
            } else if (clipBuffers[currentBuffer][nextVertex].element[3] >= 0.0f) {
                x2_sefClipEdgeToPlane(&clipBuffers[nextBuffer][clipCount++].vector, planeVector,
                                   &clipBuffers[currentBuffer][i].vector,
                                   &clipBuffers[currentBuffer][nextVertex].vector);
            }
        }
        vertexCounts[nextBuffer] = clipCount;
        currentBuffer = nextBuffer;
        if (clipCount < 3) {
            return 0;
        }
    }
    for (i = 0; i < vertexCounts[currentBuffer]; i++) {
        dst = &out[i].position;
        dst[0] = clipBuffers[currentBuffer][i].vector;
        dst[0].w = 1.0f;
        dst[1] = zgs_vec_load(x2_svUnitQuadCornerMatrix[0]);
        Vu0SubVectorXYZ(&offset, &dst[0], origin);
        dst[1].x = x2_MMathVectorDotProduct(&offset, &edges[0]) / edgeLengths[0];
        dst[1].y = x2_MMathVectorDotProduct(&offset, &edges[1]) / edgeLengths[1];
    }
    return vertexCounts[currentBuffer];
}

extern short x2_svPolygonClipFlag;
extern const u64 x2_svPairAlphaTable[];

/* One pass of a clipped polygon (modes 13 and 14): queued with its texture, test and blend words, its clamp
 * (clampRepeat: repeated, else clamped in u and v), the colour (four integers, 0x80 = 1.0) and the cut vertices, each
 * with its texture position plus (offsetX, offsetY). The program draws it as a fan. */
static void sv_emit_polygon(u64 tex0, u64 test, u64 alpha, int clampRepeat, const SvClipVertex *vertices,
                            int vertexCount, float offsetX, float offsetY, const int color[4]) {
    SvQueuedRecord *record = svQueueNext();
    int i;

    record->layers = 1;
    record->tex0[0] = tex0;
    record->test[0] = test;
    record->alpha[0] = alpha;
    record->clamp = clampRepeat != 0 ? 0 : 5;
    record->offset[0] = zgs_vec_make(offsetX, offsetY, 0.0f, 0.0f);
    memcpy(record->color, color, sizeof(record->color));
    if (vertexCount > SV_POLYGON_VERTICES) {
        vertexCount = SV_POLYGON_VERTICES;
    }
    record->vertexCount = vertexCount;
    for (i = 0; i < vertexCount; i++) {
        record->vertex[i] = vertices[i].position;
        record->texCoord[i] = vertices[i].texCoord;
    }
}

/* Draws the point's clipped polygon: the point's matrix scaled by the image's size on the axes svPolygonAxesMode picks
 * goes to sefClipPolygon, then the vertices are drawn with the point's colour, once with the second image over the
 * first image when svPolygonClipFlag is set, otherwise once with the first image. */
void x2_svDrawPolygonItem(SefPoint *item, Vector4 *position, SvDrawCall *quadRef, int flag) {
    Matrix4 matrix;
    Vector4 axes;
    SvClipVertex vertices[9];
    int color[4];
    SefImagePacket *part;
    int clipCount;
    int mode;

    part = item->curve.segment_a;
    svLoadCurrentAt(position);
    x2_vu0CurMatrixMul(item->matrix);
    if (x2_sefGlobalTransform.scaled != 0) {
        svScaleCurrentRows3(x2_sefGlobalTransform.scale, x2_sefGlobalTransform.scale, x2_sefGlobalTransform.scale);
    }
    if (x2_svFogValue != 0) {
        svScaleCurrentRows(&item->scale);
        if (x2_svFogValue >= 0) {
            x2_vu0TransformPoint(&item->point);
        }
    } else {
        x2_vu0TransformPoint(&item->point);
        svScaleCurrentRows(&item->scale);
    }
    axes = svOnes();
    mode = svPolygonAxesMode;
    if (mode == 5) {
        axes.x = part->scaledWidth;
        axes.y = part->scaledHeight;
    } else if (mode == 7) {
        axes.x = part->scaledWidth;
        axes.z = part->scaledHeight;
    } else {
        axes.y = part->scaledWidth;
        axes.z = part->scaledHeight;
    }
    svScaleCurrentRows(&axes);
    if (svRecordMatrix != 0) {
        x2_vu0CurMatrixMulRight((Vector4 *)*svRecordMatrix);
    }
    memcpy(matrix, x2_vu0CurrentMatrix, sizeof(Matrix4));
    clipCount = x2_sefClipPolygon(item, &matrix, vertices);
    if (clipCount == 0) {
        return;
    }
    svScaleColor(color, item->color.lane, svVertexScale);
    if (x2_svPolygonClipFlag != 0) {
        sv_emit_polygon(item->curve.segment_b->tex0, 0x31003, 0x4A, x2_svDrawStatePacket->repeatWrap, vertices,
                        clipCount, item->drift.z, item->drift.w, color);
        sv_emit_polygon(item->curve.segment_a->tex0, svDrawTestWord, x2_svPairAlphaTable[item->textureIndex.i],
                        x2_svDrawStatePacket->repeatWrap, vertices, clipCount, item->drift.x, item->drift.y, color);
        svDrawList.end_index += (unsigned int)((clipCount * 3 + 6) * 2);
    } else {
        sv_emit_polygon(item->curve.segment_a->tex0, svDrawTestWord, x2_svAlphaTestTable[item->textureIndex.i],
                        x2_svDrawStatePacket->repeatWrap, vertices, clipCount, item->drift.x, item->drift.y, color);
        svDrawList.end_index += (unsigned int)(clipCount * 3 + 6);
    }
}

/* Slot record (modes 5, 7 and 9): queued with the position, the texture offset (the point's drift x and y), the
 * colour (four integers, 0x80 = 1.0), the point moved by the rows (the point's point vector), the image's size placed
 * on the axes of the mode (modeWords), the scale of the rows (state) and the matrix rows. */
static void sv_emit_slot_record(u64 tex0, u64 test, u64 alpha, const Vector4 *position, const Vector4 *partBlock,
                                const int color[4], const Vector4 *slotBlock, const Vector4 *modeWords,
                                const Vector4 *state, const Matrix4 matrix) {
    SvQueuedRecord *record = svQueueNext();

    record->layers = 1;
    record->tex0[0] = tex0;
    record->test[0] = test;
    record->alpha[0] = alpha;
    record->offset[0] = *partBlock;
    memcpy(record->color, color, sizeof(record->color));
    record->position = *position;
    record->point = *slotBlock;
    record->coords = *modeWords;
    record->scale = *state;
    memcpy(record->matrix, matrix, sizeof(Matrix4));
}

/* Appends one slot draw record: the image and state words, the scaled matrix rows and the position block. The image's
 * size goes into the mode words (u in x and v in y for mode 5, u in x and v in z for mode 7, u in y and v in z
 * otherwise, w 1). */
void x2_svDrawListAppendSlot(SefPoint *slot, const Vector4 *position, const SvDrawCall *args, int useScale) {
    int color[4];
    Vector4 partBlock;
    Vector4 modeWords;
    Vector4 state;
    SefImagePacket *part;

    part = slot->curve.segment_a;
    partBlock = zgs_vec_make(slot->drift.x, slot->drift.y, 0.0f, 0.0f);
    svScaleColor(color, slot->color.lane, svVertexScale);
    if (svDrawMode == 5) {
        modeWords = zgs_vec_make(part->scaledWidth, part->scaledHeight, 0.0f, 1.0f);
    } else if (svDrawMode == 7) {
        modeWords = zgs_vec_make(part->scaledWidth, 0.0f, part->scaledHeight, 1.0f);
    } else {
        modeWords = zgs_vec_make(0.0f, part->scaledWidth, part->scaledHeight, 1.0f);
    }
    if ((part->flags & 0x10) != 0) {
        state = svOnes();
    } else {
        state = *args->quad;
    }
    svLoadCurrent(slot->matrix);
    if (svPivotAddress != 0) {
        svScaleCurrentRows3XYZ(x2_sefGlobalTransform.scale, x2_sefGlobalTransform.scale, x2_sefGlobalTransform.scale);
    }
    if (useScale != 0) {
        svScaleCurrentRows3XYZ(svEffectScaleVector.x, svEffectScaleVector.y, svEffectScaleVector.z);
    }
    sv_emit_slot_record(part->tex0, svDrawTestWord, x2_svAlphaTestTable[slot->textureIndex.i], position, &partBlock,
                        color, &slot->point, &modeWords, &state, x2_vu0CurrentMatrix);
    svDrawList.end_index += 0x11;
}

/* Kind A records (modes 11 and 12) and kind B pairs (modes 6, 8 and 10): queued like a sprite record, with the vector
 * quad as the scale of the rows. kind does not change what the program reads. */
static void sv_emit_shape_record(int kind, int pair, u64 tex0, u64 test, u64 alpha, u64 pairTex0, u64 pairTest,
                                 u64 pairAlpha,
                                 const Vector4 *position, const int color[4], u64 prim, u64 pairPrim,
                                 const Vector4 *extraState, const Vector4 *coords, const Vector4 *quad,
                                 const Matrix4 matrix) {
    (void)kind;
    sv_emit_sprite_record(pair, tex0, test, alpha, pairTex0, pairTest, pairAlpha, color, position, prim, pairPrim,
                          extraState, coords, quad, matrix);
}

/* The texture coordinates of a kind B record: the image's size placed by svDrawMode (u in x and v in y for mode 6, u
 * in x and v in z for mode 8, u in y and v in z otherwise), the remaining lane 0 and w 1. */
static Vector4 svModeCoords(const SefImagePacket *uv) {
    if (svDrawMode == 6) {
        return zgs_vec_make(uv->scaledWidth, uv->scaledHeight, 0.0f, 1.0f);
    }
    if (svDrawMode == 8) {
        return zgs_vec_make(uv->scaledWidth, 0.0f, uv->scaledHeight, 1.0f);
    }
    return zgs_vec_make(0.0f, uv->scaledWidth, uv->scaledHeight, 1.0f);
}

/*
 * Appends a pair of kind B draw records (34 quadwords): the first carries the second image's tex0, the fixed test word
 * 0x31003 and alpha 0x4A; the second the first image's tex0, svDrawTestWord and the svPairAlphaTable entry of the
 * texture index. The point, the prims, the colour (scaled by svVertexScale when set), the extra state, the coordinates
 * (placed by the svDrawMode mode), the quadword and the point's matrix (scaled by the global scale and
 * svEffectScaleVector) follow.
 */
void x2_svDrawListAppendRecordBPair(SefPoint *state, Vector4 *point, SvDrawCall *quadRef, int useScale) {
    int color[4];
    Vector4 coords;

    svScaleColor(color, state->color.lane, svVertexScale);
    coords = svModeCoords(state->curve.segment_a);
    svLoadCurrent(state->matrix);
    if (svPivotAddress != 0) {
        svScaleCurrentRows3XYZ(x2_sefGlobalTransform.scale, x2_sefGlobalTransform.scale, x2_sefGlobalTransform.scale);
    }
    if (useScale != 0) {
        svScaleCurrentRows3XYZ(svEffectScaleVector.x, svEffectScaleVector.y, svEffectScaleVector.z);
    }
    sv_emit_shape_record(1, 1, state->curve.segment_b->tex0, SV_TEST_FIXED_DATA, SV_ALPHA_FIXED_DATA,
                         state->curve.segment_a->tex0, svDrawTestWord, x2_svPairAlphaTable[state->textureIndex.i], point,
                         color,
                         svPointPrim(state, 1), svPointPrim(state, 0), &state->point, &coords, quadRef->quad,
                         x2_vu0CurrentMatrix);
    svDrawList.end_index += 34;
}


/* The matrix of a kind A record: the current matrix from the fixed matrix (useFixedMatrix), the record matrix or the
 * identity at point, times the point's matrix, scaled, with the point's point transformed into row 3 before or after
 * the scale by quad as svFogValue says. Writes row 3 to position, then makes matrix the base matrix of the state block
 * turned about z by the point's z angle (angle_base + angles.z). */
static void svRecordAMatrix(SefPoint *state, Vector4 *point, const Vector4 *quad, int useFixedMatrix,
                            Vector4 *position, Matrix4 matrix) {
    float zAngle;

    if (useFixedMatrix != 0) {
        svLoadCurrent(svEffectMatrix);
        x2_vu0TransformPoint(point);
        x2_vu0CurMatrixMul(state->matrix);
        svScaleCurrentRows(&svEffectScaleVector);
    } else {
        if (svRecordMatrix != 0) {
            svLoadCurrent(*svRecordMatrix);
            x2_vu0TransformPoint(point);
        } else {
            svLoadCurrentAt(point);
        }
        x2_vu0CurMatrixMul(state->matrix);
    }
    if (svPivotAddress != 0) {
        svScaleCurrentRows3(x2_sefGlobalTransform.scale, x2_sefGlobalTransform.scale, x2_sefGlobalTransform.scale);
    }
    if (x2_svFogValue != 0) {
        svScaleCurrentRows(quad);
        if (x2_svFogValue >= 0) {
            x2_vu0TransformPoint(&state->point);
        }
    } else {
        x2_vu0TransformPoint(&state->point);
        svScaleCurrentRows(quad);
    }
    *position = zgs_vec_load(x2_vu0CurrentMatrix[3]);
    zAngle = state->angle_base + state->angles.z;
    svLoadCurrent(x2_svDrawStatePacket->baseMatrix);
    if (zAngle != 0.0f) {
        x2_vu0RotateCurrentZ(zAngle);
    }
    memcpy(matrix, x2_vu0CurrentMatrix, sizeof(Matrix4));
}

/*
 * Appends a kind A draw record: the image's tex0, svDrawTestWord and the svAlphaTestTable entry, the colour scaled by
 * svVertexScale when set, the prim, the extra state, the coordinates (u, v, 0, 1), the vector quad (or all ones when
 * the image's flags have 0x10) and the matrix rows (svRecordAMatrix). end_index moves on by 14.
 */
void x2_svDrawListAppendRecordA(SefPoint *state, Vector4 *point, SvDrawCall *quadRef, int useFixedMatrix) {
    int color[4];
    Vector4 coords;
    Vector4 quad;
    Vector4 position;
    Matrix4 matrix;

    svScaleColor(color, state->color.lane, svVertexScale);
    coords = zgs_vec_make(state->curve.segment_a->scaledWidth, state->curve.segment_a->scaledHeight, 0.0f, 1.0f);
    if ((state->curve.segment_a->flags & 0x10) != 0) {
        quad = svOnes();
    } else {
        quad = *quadRef->quad;
    }
    svRecordAMatrix(state, point, quadRef->quad, useFixedMatrix, &position, matrix);
    sv_emit_shape_record(0, 0, state->curve.segment_a->tex0, svDrawTestWord, x2_svAlphaTestTable[state->textureIndex.i],
                         0, 0, 0, &position, color, svPointPrim(state, 0), 0, &state->point, &coords, &quad, matrix);
    svDrawList.end_index += 0x0E;
}

/*
 * Appends a pair of kind A draw records (28 quadwords): the first carries the second image's tex0, the fixed test word
 * 0x31003 and alpha 0x4A; the second the first image's tex0, svDrawTestWord and the svPairAlphaTable entry of the
 * texture index. The colour (scaled by svVertexScale when set) goes to both, the secondary and primary prims to the
 * first and second, then the extra state, coordinates, quadword and matrix like svDrawListAppendRecordA.
 */
void x2_svDrawListAppendRecordAPair(SefPoint *state, Vector4 *point, SvDrawCall *quadRef, int useFixedMatrix) {
    int color[4];
    Vector4 coords;
    Vector4 quad;
    Vector4 position;
    Matrix4 matrix;

    svScaleColor(color, state->color.lane, svVertexScale);
    coords = zgs_vec_make(state->curve.segment_a->scaledWidth, state->curve.segment_a->scaledHeight, 0.0f, 1.0f);
    if ((state->curve.segment_a->flags & 0x10) != 0) {
        quad = svOnes();
    } else {
        quad = *quadRef->quad;
    }
    svRecordAMatrix(state, point, quadRef->quad, useFixedMatrix, &position, matrix);
    sv_emit_shape_record(0, 1, state->curve.segment_b->tex0, SV_TEST_FIXED_DATA, SV_ALPHA_FIXED_DATA,
                         state->curve.segment_a->tex0, svDrawTestWord, x2_svPairAlphaTable[state->textureIndex.i], &position, color,
                         svPointPrim(state, 1), svPointPrim(state, 0), &state->point, &coords, &quad, matrix);
    svDrawList.end_index += 28;
}

/* Part record (mode 1): queued with the vertex as the position, the colour (four integers, 0x80 = 1.0), the texture
 * offset (the point's drift x and y), the point moved by the rows (extentB, the point's point vector), the image's size
 * (u, v, 0, 1), the scale of the rows (the reference vector) and the matrix rows. */
static void sv_emit_part_record(u64 tex0, u64 test, u64 alpha, const Vector4 *vertex, const int color[4],
                                const Vector4 *extentA, const Vector4 *extentB, const Vector4 *source,
                                const Vector4 *ref, const Matrix4 rows) {
    SvQueuedRecord *record = svQueueNext();

    record->layers = 1;
    record->tex0[0] = tex0;
    record->test[0] = test;
    record->alpha[0] = alpha;
    record->offset[0] = *extentA;
    memcpy(record->color, color, sizeof(record->color));
    record->position = *vertex;
    record->point = *extentB;
    record->coords = *source;
    record->scale = *ref;
    memcpy(record->matrix, rows, sizeof(Matrix4));
}

/* Appends one part record: the point's matrix rows (scaled by svEffectScaleVector when scaleRows is set), then the
 * vertex, the colour, the drift, the extra state, the image's size and the reference vector. */
void x2_svDrawListAppendPart(SefPoint *part, const Vector4 *vertex, SvDrawCall *ref, int scaleRows) {
    int color[4];
    Vector4 extentA;
    Vector4 source;
    Vector4 refVector;
    SefImagePacket *image;

    image = part->curve.segment_a;
    svScaleColor(color, part->color.lane, svVertexScale);
    extentA = zgs_vec_make(part->drift.x, part->drift.y, 0.0f, 0.0f);
    source = zgs_vec_make(image->scaledWidth, image->scaledHeight, 0.0f, 1.0f);
    if ((image->flags & 0x10) != 0) {
        refVector = svOnes();
    } else {
        refVector = *ref->quad;
    }
    svLoadCurrent(part->matrix);
    if (scaleRows != 0) {
        svScaleCurrentRows(&svEffectScaleVector);
    }
    sv_emit_part_record(image->tex0, svDrawTestWord, x2_svAlphaTestTable[part->textureIndex.i], vertex, color,
                        &extentA, &part->point, &source, &refVector, x2_vu0CurrentMatrix);
    svDrawList.end_index += 14;
}

/*
 * Appends a pair of kind A draw records (28 quadwords) like svDrawListAppendRecordAPair, but places the point directly:
 * the point is the first record's position, and the matrix is the point's own, scaled per row by svEffectScaleVector
 * when scaleRows is set.
 */
void x2_svDrawListAppendStatePair(SefPoint *state, Vector4 *point, SvDrawCall *quadRef, int scaleRows) {
    int color[4];
    Vector4 coords;

    svScaleColor(color, state->color.lane, svVertexScale);
    coords = zgs_vec_make(state->curve.segment_a->scaledWidth, state->curve.segment_a->scaledHeight, 0.0f, 1.0f);
    svLoadCurrent(state->matrix);
    if (scaleRows != 0) {
        svScaleCurrentRows(&svEffectScaleVector);
    }
    sv_emit_shape_record(0, 1, state->curve.segment_b->tex0, SV_TEST_FIXED_DATA, SV_ALPHA_FIXED_DATA,
                         state->curve.segment_a->tex0, svDrawTestWord, x2_svPairAlphaTable[state->textureIndex.i], point, color,
                         svPointPrim(state, 1), svPointPrim(state, 0), &state->point, &coords, quadRef->quad,
                         x2_vu0CurrentMatrix);
    svDrawList.end_index += 28;
}

/* Sets the part's scale from one of three keys (0x40, 0x80, 0x100 select scaleKey40, scaleKey80 or scaleKey100); a unit
 * scale leaves scaled at 0. Otherwise the matrix becomes the scaled identity with the position in row 3. Returns kind.
 */
int x2_sefInitPartTransform(SefPartTransform *part, int kind, const void *scaleKey40, const void *scaleKey80,
                            const void *scaleKey100) {
    float partScale = 1.0f;

    if ((kind & 0x40) != 0) {
        partScale = x2_sefGetEntryScale(scaleKey40);
    } else if ((kind & 0x80) != 0) {
        partScale = x2_sefGetEntryScale(scaleKey80);
    } else if ((kind & 0x100) != 0) {
        partScale = x2_sefGetEntryScale(scaleKey100);
    }
    part->scaled = 0;
    if (partScale != 1.0f) {
        part->scaled = 1;
        part->scale = partScale;
        part->kind = kind;
        x2_sefGetPosition(&part->position, 0, kind);
        Vu0CopyUnitMatrix(part->matrix, x2_MMathUnitMatrix);
        Vu0MMathSetTranslation(part->matrix, &part->position);
        part->matrix[0][0] = partScale;
        part->matrix[1][1] = partScale;
        part->matrix[2][2] = partScale;
    }
    return kind;
}

/* The kind of a line: the key word of the header record before its first position key. */
static short svLineKind(const SefLocalData *line) {
    return line->keys[0][-1].key;
}

/* Reads the kind of the line (svLineKind); kinds 0x10 and 0x11 use the line's count instead. The line comes as the
 * opaque struct SvDrawItem of the header (sef.c passes its SefLocalData). */
void x2_svInitItemDrawKind(SefPartTransform *part, struct SvDrawItem *item, const void *scaleKey40,
                           const void *scaleKey80, const void *scaleKey100) {
    const SefLocalData *line = (const SefLocalData *)item;
    short kind;

    kind = svLineKind(line);
    if ((unsigned int)(kind - 0x10) < 2U) {
        kind = line->count;
    }
    x2_sefInitPartTransform(part, kind, scaleKey40, scaleKey80, scaleKey100);
}

/* The mode bits of a line: the halfword before its first angle key (the last halfword of the header record), 0
 * without angle keys. */
static int svLineModeBits(const SefLocalData *line) {
    if (line->angleKeys == 0) {
        return 0;
    }
    return ((const short *)line->angleKeys)[-1];
}

/* The alpha index of a line: the halfword four bytes before its first alpha key (the low half of the header record's
 * value word), 0 without alpha keys. */
static int svLineAlphaKind(const SefLocalData *line) {
    if (line->alphaKeys == 0) {
        return 0;
    }
    return ((const short *)line->alphaKeys)[-2];
}

/* The image flags of a line: those of its first image packet. */
#define SV_LINE_IMAGE_FLAGS(line) ((line)->packets[0].flags)

extern SefEffectRecord *x2_sefCurrentRecord;
extern Vector4 x2_svDefaultScaleVectors[3];
extern const Vector4 x2_svDefaultVertexScale;
/* The light set of the effects that sef_light_set.c applies (defined by test_128.c). */
extern AlignedXglLightSet sefAppliedLightSet;

/* The original sent FLUSH after the last batch of a line, so the next line's state waited for its draws. The draws are
 * made in order here. */
static void sv_emit_line_end(void) {
}

/* Draws one line: its 256 point handles select points whose image kind and the _draw3D mode pick the draw call. */
void x2_svDrawImageItem(SefLocalData *item, int renderState) {
    Matrix4 matrixRows;
    Vector4 scaledPosition;
    SvDrawCall ctx;
    Vector4 localPosition;
    int i;
    int s19Bit3Flag;
    int hasPartScale;
    int usesItemMatrix;
    int clipFlag;
    int s19Mask8;
    int reflectFlag;
    SefPoint *slots;
    Matrix4 *itemMatrix;
    int s19;
    SefPoint *slot;
    SefPartTransform *scalePart;
    const Matrix4 *stateTable;
    Vector4 *slotPosition;
    SefEffectRecord *currentRecord;
    short *indexPtr;
    short idx;
    int drawMode;
    int kind;
    int hasRecordMatrix;
    int scaledRecord;
    int isKind8;
    int drawState;
    int flagsMode;
    int showFlagged;
    int modeFlags;
    int flags;
    int useWideVolume;
    int isWidened;

    s19Bit3Flag = 0;
    hasPartScale = 0;
    useWideVolume = 0;
    isWidened = 0;
    drawMode = x2__draw3D;
    modeFlags = item->in_use;
    flagsMode = modeFlags & 0x6;
    kind = svLineKind(item);
    isKind8 = kind == 8;
    hasRecordMatrix = 0;
    if (((unsigned short)svLineKind(item) & 0x40) != 0) {
        hasRecordMatrix = svRecordMatrix != 0;
    }
    scaledRecord = hasRecordMatrix;
    usesItemMatrix = 0;
    if (kind == 2 || kind == 7) {
        usesItemMatrix = 1;
    }
    s19 = svLineModeBits(item);
    clipFlag = (unsigned short)(SV_LINE_IMAGE_FLAGS(item) & 0x4000);
    reflectFlag = modeFlags & 0x1;
    showFlagged = x2_svSceneFlags & 0x2;
    s19Mask8 = 0;
    slots = (SefPoint *)x2_sevGetPtAllocator2(0);
    stateTable = &svDefaultDrawStateTable;
    if (svRecordSourcePointer == 0) {
        flagsMode = 0;
    }
    x2_svFogValue = -1;
    itemMatrix = 0;
    flags = SV_LINE_IMAGE_FLAGS(item);
    svItemDrawFlags = flags & 0xCB;
    svItemModeFlags = flagsMode;
    if (x2__sefBattleMode != 0) {
        if (svLineAlphaKind(item) != 0) {
            svItemDrawFlags |= 0x40;
        }
        if ((unsigned int)(x2_sefCurrentRecord->ownerKey - 55) < 3U) {
            svItemDrawFlags |= 0x40;
        }
        if ((unsigned int)(x2_sefCurrentRecord->ownerKey - 0x32001) < 16U) {
            svItemDrawFlags |= 0x40;
        }
    }
    if ((flags & 0x10) != 0 && showFlagged == 0) {
        return;
    }
    if (drawMode == SV_RENDER_2D_SPRITE && !isKind8) {
        return;
    }
    if (drawMode != SV_RENDER_2D_SPRITE && isKind8) {
        return;
    }
    ctx.quad = 0;
    ctx.mode = s19;
    svPivotAddress = 0;
    scalePart = &x2_sefGlobalTransform;
    scalePart->scaled = 0;
    if (hasRecordMatrix != 0) {
        scaledRecord = x2_MMathIsVectorEqual(&svEffectScaleVector, x2_svDefaultScaleVectors) == 0 ? hasRecordMatrix : 0;
    }
    if (drawMode != SV_RENDER_2D_SPRITE && (item->in_use & 0x2000) != 0) {
        currentRecord = x2_sefCurrentRecord;
        /* The three scale keys of the record: its owner (key 0x40), object (key 0x80) and high owner word (key
         * 0x100). */
        x2_svInitItemDrawKind(scalePart, (struct SvDrawItem *)item, currentRecord->owner, currentRecord->object,
                              currentRecord->ownerHigh);
        hasPartScale = scalePart->scaled;
    }
    if (drawMode == SV_RENDER_2D_SPRITE) {
        svDrawMode = clipFlag != 0 ? 4 : 3;
        stateTable = &svSpriteDrawStateTable;
    } else if (drawMode == SV_RENDER_2D) {
        if ((item->in_use & 0x80) != 0 || svZTestEnable == 0) {
            svDrawTestWord = SV_ZTEST_OFF;
        } else {
            svDrawTestWord = SV_ZTEST_ON;
        }
        if (ctx.mode == 0) {
            drawState = clipFlag != 0 ? 2 : 1;
            svItemDrawFlags &= ~2;
            svDrawMode = drawState;
            svPolygonAxesMode = drawState;
        } else {
            if ((s19 & 1) != 0) {
                svDrawMode = 5;
            } else if ((s19 & 2) != 0) {
                svDrawMode = 7;
                stateTable = &svMode7DrawStateTable;
            } else if ((s19 & 8) != 0) {
                svItemDrawFlags &= ~2;
                s19Bit3Flag = 1;
                svDrawMode = 11;
            } else {
                svDrawMode = 9;
                stateTable = &svMode9DrawStateTable;
            }
            svPolygonAxesMode = svDrawMode;
            if ((svItemDrawFlags & 2) != 0) {
                svDrawMode = 13;
            }
            if (clipFlag != 0) {
                x2_svPolygonClipFlag = 1;
                svDrawMode = svDrawMode + 1;
            } else {
                x2_svPolygonClipFlag = 0;
            }
        }
    } else {
        s19 &= 0x8;
        s19Mask8 = s19;
        svDrawMode = 0;
        svPolygonAxesMode = 0;
        x2_svActiveLightSet = ((SV_LINE_IMAGE_FLAGS(item) & 0x4) != 0) ? &sefAppliedLightSet : &svEffectLightSet;
    }

    if (x2_sRender.reso.frame_width > ZR_GAME_WIDTH) {
        if (usesItemMatrix != 0 && kind == 7) {
            if (drawMode == SV_RENDER_3D_MODEL) {
                useWideVolume = (x2__sefBattleMode != 0 || svProgramWideVol != 0);
            } else if (s19Bit3Flag == 0) {
                useWideVolume = (svProgramWideVol != 0);
            }
        }
        if ((drawMode == SV_RENDER_2D_SPRITE && svProgramWide2d != 0) ||
            (drawMode == SV_RENDER_2D && useWideVolume)) {
            isWidened = 1;
        }
    }

    memcpy(x2_svDrawStatePacket->corners, *stateTable, sizeof(x2_svDrawStatePacket->corners));
    if (usesItemMatrix != 0) {
        if (svLineKind(item) == 2) {
            itemMatrix = &svEffectCameraMatrices[0];
        } else if (useWideVolume) {
            itemMatrix = &svVolumeMatrixWide;
        } else {
            itemMatrix = &svEffectCameraProjectionMatrix;
        }
        Vu0CopyUnitMatrix(x2_svDrawStatePacket->baseMatrix, x2_MMathUnitMatrix);
        x2_MMathMulMatrix(&x2_svDrawStatePacket->matrixA, svViewMatrix, itemMatrix);
    } else {
        x2_MMathMulMatrix(&x2_svDrawStatePacket->baseMatrix, svViewMatrix, &x2_sefCameraMatrix[0]);
        if (scaledRecord == 0) {
            x2_MMathScaleMatrix(&x2_svDrawStatePacket->baseMatrix, &x2_svDrawStatePacket->baseMatrix,
                                &x2_sefCurrentRecord->scale);
        }
        QuadwordCopyMatrix(x2_svDrawStatePacket->matrixA, *svViewMatrix);
    }
    if (s19Bit3Flag != 0) {
        QuadwordCopyMatrix(x2_svDrawStatePacket->matrixA, *svViewMatrix);
    } else if (svRecordMatrix != 0 && (svItemDrawFlags & 0x2) == 0) {
        if (scaledRecord != 0) {
            x2_MMathMulMatrix(&x2_svDrawStatePacket->matrixA, &x2_svDrawStatePacket->matrixA, &svEffectMatrix);
        } else {
            x2_MMathMulMatrix(&x2_svDrawStatePacket->matrixA, &x2_svDrawStatePacket->matrixA, svRecordMatrix);
        }
    }
    if (hasPartScale != 0 && (svItemDrawFlags & 0x2) == 0) {
        x2_MMathScaleMatrixRotS(&x2_svDrawStatePacket->baseMatrix, &x2_svDrawStatePacket->baseMatrix,
                                x2_sefGlobalTransform.scale);
        x2_svDrawStatePacket->baseMatrix[3][3] = 1.0f;
    }
    /* The fog value of the line: byte 15 of its first part key. */
    if (item->partKeys != 0) {
        x2_svFogValue = (signed char)item->partKeys[0].unmodeled_00f[0];
    }
    if (svDrawMode != 0) {
        x2_effect_view_set_widened(isWidened);
        x2_svDrawSetState((short)(item->in_use & 0x200), svLineAlphaKind(item));
        x2_svDrawSubmitMode();
        x2_svDrawListAppend(SV_DRAW_LIST_FLUSH_CODE, 0, x2_svFogValue);
    }
    /* The rows 256 bytes into the record's owner block. */
    if ((flagsMode & 0x2) != 0) {
        svRecordSourceRowsPointer = (Vector4 *)((u8 *)svRecordSourcePointer + 256);
    } else {
        svRecordSourceRowsPointer = 0;
    }

    indexPtr = item->pointHandles;
    for (i = 0; i < 256; i++, indexPtr++) {
        idx = *indexPtr;
        if (idx < 0) {
            continue;
        }
        slot = slots + idx;
        /* A point whose colour w (its transparency) is 0 is not drawn. */
        if (slot->color.lane[3] == 0) {
            continue;
        }
        svVertexScale = svRecordScale;
        if (drawMode != SV_RENDER_3D_MODEL && x2_sefFlagTest(2) != 0 && slot->textureIndex.i == 0) {
            svVertexScale = &x2_svDefaultVertexScale;
        }

        switch (drawMode) {
        case SV_RENDER_3D_MODEL:
            if (slot->curve.segment_a->resourceKind != 6) {
                continue;
            }
            if (hasPartScale != 0) {
                if (reflectFlag != 0) {
                    Vu0SubVectorXYZ(&localPosition, &slot->position, &x2_sefGlobalTransform.position);
                    x2_svBuildItemMatrix(&localPosition, slot, scaledRecord, s19Mask8);
                    QuadwordCopy(x2_sefGlobalTransform.matrix[3], &x2_sefGlobalTransform.position);
                } else {
                    Vu0SubVectorXYZ(&localPosition, &slot->position, &slot->colorBase);
                    x2_svBuildItemMatrix(&localPosition, slot, scaledRecord, s19Mask8);
                    QuadwordCopy(x2_sefGlobalTransform.matrix[3], &slot->colorBase);
                }
                x2_vu0CurMatrixMulRight((Vector4 *)x2_sefGlobalTransform.matrix);
            } else {
                x2_svBuildItemMatrix(&slot->position, slot, scaledRecord, s19Mask8);
            }
            if (svRecordSourceRowsPointer != 0) {
                x2_vu0CurMatrixMulRight(svRecordSourceRowsPointer);
            }
            if (usesItemMatrix != 0) {
                x2_vu0CurMatrixMulRight((Vector4 *)*itemMatrix);
            }
            memcpy(matrixRows, x2_vu0CurrentMatrix, sizeof(Matrix4));
            x2_svSetModelRenderState(slot, &matrixRows, renderState);
            break;
        case SV_RENDER_2D_SPRITE:
            if (slot->curve.segment_a->resourceKind != 4) {
                continue;
            }
            if (clipFlag != 0) {
                x2_svDrawListAppendSpriteRecordPair(slot, x2_svPairAlphaTable[slot->textureIndex.i]);
            } else {
                x2_svDrawListAppendSpriteRecord(slot, x2_svAlphaTestTable[slot->textureIndex.i]);
            }
            x2_svDrawListTryFlush();
            break;
        case SV_RENDER_2D:
            if (slot->curve.segment_a->resourceKind != 4) {
                continue;
            }
            ctx.quad = &slot->scale;
            slotPosition = &slot->position;
            if (hasPartScale != 0) {
                Vector4 *pivot;

                /* The position scaled about the pivot by the global scale: x, y and z, w kept. */
                if (reflectFlag != 0) {
                    pivot = &x2_sefGlobalTransform.position;
                } else {
                    pivot = &slot->colorBase;
                }
                svPivotAddress = pivot;
                scaledPosition = zgs_vec_sub_xyz(zgs_vec_load(slotPosition), zgs_vec_load(pivot));
                scaledPosition = zgs_vec_scale_xyz(scaledPosition, x2_sefGlobalTransform.scale);
                scaledPosition = zgs_vec_add_xyz(scaledPosition, zgs_vec_load(pivot));
                slotPosition = &scaledPosition;
            }
            if (ctx.mode == 0) {
                if (clipFlag != 0) {
                    x2_svDrawListAppendStatePair(slot, slotPosition, &ctx, scaledRecord);
                } else {
                    x2_svDrawListAppendPart(slot, slotPosition, &ctx, scaledRecord);
                }
            } else if (clipFlag != 0) {
                if (svDrawMode == 12) {
                    x2_svDrawListAppendRecordAPair(slot, slotPosition, &ctx, scaledRecord);
                } else if (svDrawMode == 14) {
                    x2_svDrawListFlush(svDrawList.end_index - svDrawList.begin_index);
                    x2_svDrawPolygonItem(slot, slotPosition, &ctx, scaledRecord);
                    x2_svDrawListFlush(svDrawList.end_index - svDrawList.begin_index);
                } else {
                    x2_svDrawListAppendRecordBPair(slot, slotPosition, &ctx, scaledRecord);
                }
            } else {
                if (svDrawMode == 11) {
                    x2_svDrawListAppendRecordA(slot, slotPosition, &ctx, scaledRecord);
                } else if (svDrawMode == 13) {
                    x2_svDrawListFlush(svDrawList.end_index - svDrawList.begin_index);
                    x2_svDrawPolygonItem(slot, slotPosition, &ctx, scaledRecord);
                    x2_svDrawListFlush(svDrawList.end_index - svDrawList.begin_index);
                } else {
                    x2_svDrawListAppendSlot(slot, slotPosition, &ctx, scaledRecord);
                }
            }
            x2_svDrawListTryFlush();
            break;
        }
    }

    x2_svDrawListFlush(svDrawList.end_index - svDrawList.begin_index);
    x2_effect_view_set_widened(0);
    sv_emit_line_end();
}

/* Makes mapper `index` the active one (svActiveMapperIndex caches it) and refers its packet; does nothing when it is
 * already active. */
void x2_svSelectImageMapper(int index) {
    if (svActiveMapperIndex != index) {
        svActiveMapperIndex = index;
        x2_svLoadImageList(&x2__imageMapper.typeLists[index]);
        x2_svRefMapperPacket();
    }
}

/* Chooses the mapper for a line: mapper 0 when its 0x2000 image flag is set, else the requested index
 * svRequestedMapperIndex. Does nothing while _draw3D is 2. */
void x2_svSelectImageMapperForItem(SefLocalData *item) {
    int index;

    if (x2__draw3D != SV_RENDER_3D_MODEL) {
        if (SV_LINE_IMAGE_FLAGS(item) & 0x2000) {
            if (svActiveMapperIndex != 0) {
                svActiveMapperIndex = 0;
                x2_svLoadImageList(&x2__imageMapper.typeLists[0]);
                x2_svRefMapperPacket();
            }
        } else {
            index = svRequestedMapperIndex;
            if (svActiveMapperIndex != index) {
                svActiveMapperIndex = index;
                x2_svLoadImageList(&x2__imageMapper.typeLists[index]);
                x2_svRefMapperPacket();
            }
        }
    }
}

/* Draws the depth-sorted image points of the current effect record: walks the 512 sort buckets from the back, switches
 * the draw state (mode, quad corners, clamp, fog) whenever the line changes, then appends each image point through
 * the record builder of its mode. */
void x2_svDrawSortedImages(SefEffectRecord *effectRecord) {
    SvDrawCall drawRef;
    int bucketIndex;
    SefLocalData *lineData;
    SortItem *sortItem;
    SefPoint *slotState;
    SefPoint *slotBase;
    const Matrix4 *stateTable;
    const Matrix4 *lastStateTable;
    unsigned short additiveBit;
    short lineMode;
    int lastLineIndex;
    int stateChanged;
    int pendingCount;
    short itemIndex;

    lastStateTable = 0;
    pendingCount = 0;
    additiveBit = 0;
    stateTable = &svDefaultDrawStateTable;
    lastLineIndex = -1;
    slotBase = (SefPoint *)x2_sevGetPtAllocator2(0);
    drawRef.quad = 0;
    svDrawMode = 5;
    x2_sefGlobalTransform.scaled = 0;
    drawRef.mode = -1;
    svPivotAddress = 0;
    /* CLAMP_1 5: the textures are clamped in u and v. */
    x2_svDrawStatePacket->repeatWrap = 0;
    x2_MMathMulMatrix(&x2_svDrawStatePacket->baseMatrix, svViewMatrix, &x2_sefCameraMatrix[0]);
    x2_MMathScaleMatrix(&x2_svDrawStatePacket->baseMatrix, &x2_svDrawStatePacket->baseMatrix, &x2_sefCurrentRecord->scale);
    x2_svDrawSubmitMode();
    bucketIndex = 511;
    do {
        sortItem = (SortItem *)&svSortBuckets[bucketIndex];
        while (sortItem->next >= 0) {
            itemIndex = sortItem->next;
            sortItem = &svSortItems[itemIndex];
            lineData = x2_sefGetLineAdr(sortItem->flags);
            if (lineData == 0) {
                continue;
            }
            if (sortItem->flags != lastLineIndex) {
                lastLineIndex = sortItem->flags;
                stateChanged = 0;
                additiveBit = SV_LINE_IMAGE_FLAGS(lineData) & 0x4000;
                lineMode = svLineModeBits(lineData);
                drawRef.mode = lineMode;
                if ((lineData->in_use & 0x80) || svZTestEnable == 0) {
                    svDrawTestWord = SV_ZTEST_OFF;
                } else {
                    svDrawTestWord = SV_ZTEST_ON;
                }
                if (pendingCount > 0) {
                    pendingCount = 0;
                    x2_svDrawListFlush(svDrawList.end_index - svDrawList.begin_index);
                }
                if (lineData->partKeys != 0) {
                    x2_svFogValue = (signed char)lineData->partKeys[0].unmodeled_00f[0];
                } else {
                    x2_svFogValue = -1;
                }
                if (lineMode == 0) {
                    svDrawMode = additiveBit ? 2 : 1;
                    stateTable = &svDefaultDrawStateTable;
                } else {
                    if (lineMode & 1) {
                        stateTable = &svDefaultDrawStateTable;
                        svDrawMode = 5;
                    } else if (lineMode & 2) {
                        svDrawMode = 7;
                        stateTable = &svMode7DrawStateTable;
                    } else if (lineMode & 8) {
                        stateTable = &svDefaultDrawStateTable;
                        svDrawMode = 11;
                    } else {
                        svDrawMode = 9;
                        stateTable = &svMode9DrawStateTable;
                    }
                    if (additiveBit) {
                        svDrawMode++;
                    }
                }
                if (lastStateTable != stateTable) {
                    lastStateTable = stateTable;
                    stateChanged = 1;
                    memcpy(x2_svDrawStatePacket->corners, *lastStateTable, sizeof(x2_svDrawStatePacket->corners));
                }
                x2_svDrawSetState(lineData->in_use & 0x200, svLineAlphaKind(lineData));
                if (stateChanged) {
                    x2_svDrawSubmitMode();
                }
                x2_svDrawListAppend(SV_DRAW_LIST_FLUSH_CODE, 0, x2_svFogValue);
            }
            slotState = &slotBase[sortItem->id];
            if (slotState->curve.segment_a->resourceKind != 4) {
                continue;
            }
            svVertexScale = svRecordScale;
            if (x2_sefFlagTest(2)) {
                if (slotState->textureIndex.i == 0) {
                    svVertexScale = &x2_svDefaultVertexScale;
                }
            }
            drawRef.quad = &slotState->scale;
            if (drawRef.mode == 0) {
                if (additiveBit) {
                    x2_svDrawListAppendStatePair(slotState, &slotState->position, &drawRef, 0);
                } else {
                    x2_svDrawListAppendPart(slotState, &slotState->position, &drawRef, 0);
                }
            } else if (additiveBit) {
                if (svDrawMode == 12) {
                    x2_svDrawListAppendRecordAPair(slotState, &slotState->position, &drawRef, 0);
                } else {
                    x2_svDrawListAppendRecordBPair(slotState, &slotState->position, &drawRef, 0);
                }
            } else if (svDrawMode == 11) {
                x2_svDrawListAppendRecordA(slotState, &slotState->position, &drawRef, 0);
            } else {
                x2_svDrawListAppendSlot(slotState, &slotState->position, &drawRef, 0);
            }
            pendingCount++;
            x2_svDrawListTryFlush();
        }
    } while (--bucketIndex >= 0);
    x2_svDrawListFlush(svDrawList.end_index - svDrawList.begin_index);
}

/* One line of an effect record and its sort key, sorted ascending by sortKey. */
typedef struct SvEntryPair {
    short lineIndex;
    short sortKey;
} SvEntryPair;

/* The (lineIndex, sortKey) pairs svCollectSortedLines gathers for svDrawEntry: 32 lines of 32 entries at most. The
 * original kept them in the scratchpad memory. */
static SvEntryPair svSortedPairs[32 * 32];

/* Adds each drawn point of the pairs' lines to the depth sort, with the view-space z of its position under the
 * camera's view matrix as depth (the view matrix becomes the current matrix); returns the summed point count. */
int x2_svSortLineSlots(SefEffectRecord *record, SvEntryPair *pairs, int pairCount, XglCamera *camera) {
    SefPoint *slotBase;
    SefLocalData *lineData;
    SefPoint *slotRecord;
    SefImagePacket *slotPart;
    short *slotIndexPtr;
    int showFlagged;
    int lineTotal;
    int slotIndex;
    int lineIndex;
    int pairsLeft;
    SvEntryPair *pair;
    int slotsLeft;
    int wantedPartKind;
    float depth;

    slotBase = (SefPoint *)x2_sevGetPtAllocator2(0);
    lineTotal = 0;
    showFlagged = x2_svSceneFlags & 2;
    x2_svSortReset();
    svLoadCurrent(camera->volume[0].viewMatrix);
    if (pairCount > 0) {
        pair = pairs;
        for (pairsLeft = pairCount; pairsLeft != 0; pairsLeft--, pair++) {
            lineIndex = pair->lineIndex;
            lineData = x2_sefGetLineAdr(lineIndex);
            if (lineData->pointCount == 0 || svLineKind(lineData) == 8) {
                continue;
            }
            lineTotal += lineData->pointCount;
            wantedPartKind = 4;
            slotIndexPtr = lineData->pointHandles;
            for (slotsLeft = 255; slotsLeft >= 0; slotsLeft--, slotIndexPtr++) {
                slotIndex = *slotIndexPtr;
                if (slotIndex < 0) {
                    continue;
                }
                slotRecord = &slotBase[slotIndex];
                slotPart = slotRecord->curve.segment_a;
                if ((slotPart->flags & 0x10) != 0 && showFlagged == 0) {
                    continue;
                }
                if (slotPart->resourceKind != wantedPartKind) {
                    continue;
                }
                if (slotRecord->color.lane[3] == 0) {
                    continue;
                }
                /* 0 + z of the position through the current matrix (all four lanes). */
                depth = 0.0f + zgs_vec_apply(x2_vu0CurrentMatrix, slotRecord->position).z;
                x2_svSortAdd(slotIndex, lineIndex, depth);
            }
        }
    }
    return lineTotal;
}

/* Gathers the line index and sort key of every line of the active entries into out, sorts the pairs ascending by sort
 * key and returns their count. */
int x2_svCollectSortedLines(SefEffectRecord *record, SvEntryPair *out) {
    SefEffectEntry *effectEntry;
    SefLocalData *lineData;
    SvEntryPair *pair;
    SvEntryPair *earlier;
    SvEntryPair *later;
    SvEntryPair swapPair;
    int showFlagged;
    int pairCount;
    int i;
    int j;

    showFlagged = x2_svSceneFlags & 2;
    pairCount = 0;
    for (j = 0; j < 32; j++) {
        effectEntry = &record->entries[j];
        if (effectEntry->flags & 0x80000000) {
            pair = &out[pairCount];
            for (i = 0; i < 32; i++) {
                if (effectEntry->lineIndex[i] >= 0) {
                    lineData = x2_sefGetLineAdr(effectEntry->lineIndex[i]);
                    if (!(SV_LINE_IMAGE_FLAGS(lineData) & 0x10) || showFlagged != 0) {
                        pairCount++;
                        pair->lineIndex = effectEntry->lineIndex[i];
                        pair->sortKey = effectEntry->sortKey[i];
                        pair++;
                    }
                }
            }
        }
    }
    for (i = 0; i < pairCount - 1; i++) {
        for (j = i + 1; j < pairCount; j++) {
            earlier = &out[i];
            later = &out[j];
            if (later->sortKey < earlier->sortKey) {
                swapPair = *earlier;
                *earlier = *later;
                *later = swapPair;
            }
        }
    }
    return pairCount;
}

void x2_svLoadDrawViewMatrix(void) {
    XglCamera *camera;

    camera = x2_xglStudioGetActiveCamera();
    QuadwordCopyMatrix(x2_svDrawStatePacket->matrixA, camera->volume[0].viewMatrix);
}

/* Takes the state block without running a program (the alters of sdv.c draw with it): the clip matrix, the base
 * matrix, the corner table and the clamp, as sv_emit_draw_state does. */
static void sv_emit_state_block(const DrawStatePacket *state) {
    sv_emit_draw_state(state, 0);
}

/* Sends the state block. */
void x2_svBuildDrawStatePacket(void) {
    sv_emit_state_block(x2_svDrawStatePacket);
}

/* PORT: scans only the 2D screen-space lines (lineKind == 8) of one SefEffectRecord across
 * svSortedPairs. Requires multiple active quads with at least one partial-width quad (so single
 * full-screen 2D overlays keep aspect-preserving uniform scaling via effect_cover) whose combined
 * horizontal span covers the 4:3 width (minX <= 24 && maxX >= 488). */
static int svRecordSpans43Width2d(const SvEntryPair *pairs, int pairCount) {
    SefPoint *slots = (SefPoint *)x2_sevGetPtAllocator2(0);
    int showFlagged = x2_svSceneFlags & 0x2;
    float scaleX8 = x2_svDefaultScreenParamsTail.x;
    float offsetX8 = x2_svDefaultScreenParams[8];
    float scaleY8 = x2_svDefaultScreenParamsTail.y;
    float offsetY8 = x2_svDefaultScreenParams[9];
    float minX = 1.0e9f;
    float maxX = -1.0e9f;
    int totalCount = 0;
    int nonFullCount = 0;
    int pairIndex;

    for (pairIndex = 0; pairIndex < pairCount; pairIndex++) {
        SefLocalData *item = x2_sefGetLineAdr(pairs[pairIndex].lineIndex);
        int flags;
        int fogValue;
        int scaleFirst;
        int i;

        if (item == 0 || item->pointCount <= 0) {
            continue;
        }
        flags = SV_LINE_IMAGE_FLAGS(item);
        if ((flags & 0x10) != 0 && showFlagged == 0) {
            continue;
        }
        if (svLineKind(item) != 8) {
            continue;
        }
        fogValue = item->partKeys != 0 ? (signed char)item->partKeys[0].unmodeled_00f[0] : -1;
        scaleFirst = fogValue != 0;
        for (i = 0; i < SV_ENTRY_COUNT; i++) {
            short idx = item->pointHandles[i];
            SefPoint *slot;
            Vector4 coords;
            float qMinX;
            float qMaxX;

            if (idx < 0) {
                continue;
            }
            slot = slots + idx;
            if (slot->color.lane[3] == 0 || slot->curve.segment_a == 0 || slot->curve.segment_a->resourceKind != 4) {
                continue;
            }
            coords = zgs_vec_make(slot->curve.segment_a->scaledWidth, slot->curve.segment_a->scaledHeight, 0.0f, 1.0f);
            if (svSprite2dXBounds((const float (*)[4])slot->matrix, &slot->position, &slot->point, &slot->scale,
                                  &coords, scaleFirst, (const float (*)[4])svSpriteDrawStateTable, scaleX8, offsetX8,
                                  scaleY8, offsetY8, &qMinX, &qMaxX)) {
                if (qMinX < minX) {
                    minX = qMinX;
                }
                if (qMaxX > maxX) {
                    maxX = qMaxX;
                }
                totalCount++;
                if (!(qMinX <= SV_WIDE_COVER_MARGIN && qMaxX >= (float)ZR_GAME_WIDTH - SV_WIDE_COVER_MARGIN)) {
                    nonFullCount++;
                }
            }
        }
    }
    return totalCount > 1 && nonFullCount > 0 && minX <= SV_WIDE_COVER_MARGIN &&
           maxX >= (float)ZR_GAME_WIDTH - SV_WIDE_COVER_MARGIN;
}

/* PORT: scans only the camera-locked 3D lines (lineKind == 7) of one SefEffectRecord across
 * svSortedPairs, counting all active quads and polygons (including mixes of full-width and
 * partial-width draws). Returns 1 when their combined 4:3-projected span covers 4:3 width. */
static int svRecordSpans43WidthVol(const SefEffectRecord *effectRecord, const SvEntryPair *pairs, int pairCount,
                                   const XglCamera *camera) {
    SefPoint *slots = (SefPoint *)x2_sevGetPtAllocator2(0);
    int showFlagged = x2_svSceneFlags & 0x2;
    int frameWidthInt = x2_sRender.reso.frame_width > 0 ? x2_sRender.reso.frame_width : ZR_GAME_WIDTH;
    int frameHeightInt = x2_sRender.reso.frame_height > 0 ? x2_sRender.reso.frame_height : ZR_GAME_HEIGHT;
    float frameWidth = (float)frameWidthInt;
    float frameHeight = (float)frameHeightInt;
    float extend = (frameWidth - (float)ZR_GAME_WIDTH) * 0.5f;
    float originX7 = 2048.0f - (float)(frameWidthInt / 2);
    float originY7 = 2048.0f - (float)(frameHeightInt / 2);
    float minX = 1.0e9f;
    float maxX = -1.0e9f;
    int activeCount = 0;
    int pairIndex;

    if (camera == 0 || (effectRecord->flags & 0x800000) != 0) {
        return 0;
    }

    for (pairIndex = 0; pairIndex < pairCount; pairIndex++) {
        SefLocalData *item = x2_sefGetLineAdr(pairs[pairIndex].lineIndex);
        int flags;
        int fogValue;
        int scaleFirst;
        int i;

        if (item == 0 || item->pointCount <= 0) {
            continue;
        }
        flags = SV_LINE_IMAGE_FLAGS(item);
        if ((flags & 0x10) != 0 && showFlagged == 0) {
            continue;
        }
        if (svLineKind(item) != 7) {
            continue;
        }
        fogValue = item->partKeys != 0 ? (signed char)item->partKeys[0].unmodeled_00f[0] : -1;
        scaleFirst = fogValue != 0;
        {
            int s19 = svLineModeBits(item);
            int clipFlag = (unsigned short)(flags & 0x4000);
            int itemDrawFlags = flags & 0xCB;
            const Matrix4 *stateTable = &svDefaultDrawStateTable;
            int lineDrawMode;
            int polygonAxesMode = 0;
            int isPolygon = 0;
            Matrix4 matrixA;

            if (s19 == 0) {
                lineDrawMode = clipFlag != 0 ? 2 : 1;
            } else {
                if ((s19 & 1) != 0) {
                    lineDrawMode = 5;
                } else if ((s19 & 2) != 0) {
                    lineDrawMode = 7;
                    stateTable = &svMode7DrawStateTable;
                } else if ((s19 & 8) != 0) {
                    /* Modes 11/12 overwrite matrixA with *svViewMatrix, so they are not volume-locked. */
                    continue;
                } else {
                    lineDrawMode = 9;
                    stateTable = &svMode9DrawStateTable;
                }
                polygonAxesMode = lineDrawMode;
                if ((itemDrawFlags & 2) != 0) {
                    isPolygon = 1;
                    lineDrawMode = 13;
                }
                if (clipFlag != 0) {
                    lineDrawMode++;
                }
            }

            x2_MMathMulMatrix(&matrixA, svViewMatrix, &svEffectCameraProjectionMatrix);
            if (svRecordMatrix != 0 && !isPolygon) {
                x2_MMathMulMatrix(&matrixA, &matrixA, svRecordMatrix);
            }

            for (i = 0; i < SV_ENTRY_COUNT; i++) {
                short idx = item->pointHandles[i];
                SefPoint *slot;
                SefImagePacket *part;
                float clip[4][4];
                int isBoard;
                int corner;
                int row;
                float qMinX;
                float qMaxX;

                if (idx < 0) {
                    continue;
                }
                slot = slots + idx;
                if (slot->color.lane[3] == 0 || slot->curve.segment_a == 0 ||
                    slot->curve.segment_a->resourceKind != 4) {
                    continue;
                }
                part = slot->curve.segment_a;

                if (isPolygon) {
                    float atPos[4][4];
                    float polyRows[4][4];
                    Vector4 polyAxes;

                    memcpy(atPos, x2_vu0IdentityMatrix, sizeof(float) * 12);
                    memcpy(atPos[3], &slot->position.x, sizeof(atPos[3]));
                    for (row = 0; row < 4; row++) {
                        svProgramApply(polyRows[row], slot->matrix[row], atPos);
                    }
                    if (fogValue != 0) {
                        svProgramScaleRows(polyRows, &slot->scale.x);
                        if (fogValue >= 0) {
                            svProgramApply(polyRows[3], &slot->point.x, polyRows);
                        }
                    } else {
                        svProgramApply(polyRows[3], &slot->point.x, polyRows);
                        svProgramScaleRows(polyRows, &slot->scale.x);
                    }
                    polyAxes = svOnes();
                    if (polygonAxesMode == 5) {
                        polyAxes.x = part->scaledWidth;
                        polyAxes.y = part->scaledHeight;
                    } else if (polygonAxesMode == 7) {
                        polyAxes.x = part->scaledWidth;
                        polyAxes.z = part->scaledHeight;
                    } else {
                        polyAxes.y = part->scaledWidth;
                        polyAxes.z = part->scaledHeight;
                    }
                    svProgramScaleRows(polyRows, &polyAxes.x);
                    if (svRecordMatrix != 0) {
                        for (row = 0; row < 4; row++) {
                            svProgramApply(polyRows[row], polyRows[row], (const float (*)[4])*svRecordMatrix);
                        }
                    }
                    for (corner = 0; corner < 4; corner++) {
                        const float at[4] = {(*stateTable)[corner][0], (*stateTable)[corner][1],
                                             (*stateTable)[corner][2], 1.0f};
                        float world[4];

                        svProgramApply(world, at, polyRows);
                        world[3] = 1.0f;
                        svProgramApply(clip[corner], world, (const float (*)[4])matrixA);
                    }
                    isBoard = 1;
                } else {
                    float center[4];
                    float axes[4][4];
                    float rows[4][4];
                    Vector4 coords;
                    Vector4 scale;
                    const float pt[4] = {slot->point.x, slot->point.y, slot->point.z, 1.0f};

                    isBoard = lineDrawMode >= 5 && lineDrawMode <= 10;
                    if (lineDrawMode == 1 || lineDrawMode == 2 || lineDrawMode == 5 || lineDrawMode == 6) {
                        coords = zgs_vec_make(part->scaledWidth, part->scaledHeight, 0.0f, 1.0f);
                    } else if (lineDrawMode == 7 || lineDrawMode == 8) {
                        coords = zgs_vec_make(part->scaledWidth, 0.0f, part->scaledHeight, 1.0f);
                    } else {
                        coords = zgs_vec_make(0.0f, part->scaledWidth, part->scaledHeight, 1.0f);
                    }
                    if (!clipFlag && (part->flags & 0x10) != 0) {
                        scale = svOnes();
                    } else {
                        scale = slot->scale;
                    }
                    svProgramApply(center, &slot->position.x, (const float (*)[4])matrixA);
                    if (!isBoard) {
                        memcpy(axes, x2_MMathUnitMatrix, sizeof(float) * 12);
                    } else {
                        memcpy(axes, matrixA, sizeof(float) * 12);
                    }
                    memcpy(axes[3], center, sizeof(axes[3]));
                    for (row = 0; row < 4; row++) {
                        svProgramApply(rows[row], slot->matrix[row], axes);
                    }
                    if (scaleFirst) {
                        svProgramScaleRows(rows, &scale.x);
                        svProgramApply(rows[3], pt, rows);
                    } else {
                        svProgramApply(rows[3], pt, rows);
                        svProgramScaleRows(rows, &scale.x);
                    }
                    svProgramScaleRows(rows, &coords.x);
                    for (corner = 0; corner < 4; corner++) {
                        const float at[4] = {(*stateTable)[corner][0], (*stateTable)[corner][1],
                                             (*stateTable)[corner][2], 1.0f};

                        svProgramApply(clip[corner], at, rows);
                    }
                }

                if (svVolume3dClipBounds(clip, isBoard, camera->screen.screenScale.x, camera->screen.screenOffset.x,
                                         camera->screen.screenScale.y, camera->screen.screenOffset.y, originX7,
                                         originY7, frameWidth, frameHeight, extend, &qMinX, &qMaxX)) {
                    if (qMinX < minX) {
                        minX = qMinX;
                    }
                    if (qMaxX > maxX) {
                        maxX = qMaxX;
                    }
                    activeCount++;
                }
            }
        }
    }
    return activeCount > 0 && minX <= SV_WIDE_COVER_MARGIN && maxX >= (float)ZR_GAME_WIDTH - SV_WIDE_COVER_MARGIN;
}

/* Draws effect record recordIndex: publishes it as the current record, loads its
 * request parameters, builds its matrices (the view, and the effect's own
 * rotation/translation/scale when flag 0x1000000 is set), then draws its
 * lines either through the depth sort (2D with flag 0x800000) or one by one. */
void x2_svDrawEntry(int recordIndex) {
    SefEffectRecord *records;
    SefEffectRecord *effectRecord;
    SefLinkedContext *request;
    XglCamera *camera;
    Matrix4 *viewMatrix;
    Matrix4 *effectMatrix;
    SvEntryPair *sortedPairs;
    int pairCount;
    int pairIndex;
    Vector4 *scale;

    records = x2_sefGetScheduler();
    effectRecord = records + recordIndex;
    if (effectRecord->inUse == 0 || effectRecord->gate == 0) {
        return;
    }
    if (x2__draw3D != SV_RENDER_3D_MODEL) {
        x2_svDrawSendViewSetup();
    }
    x2_sefCurrentRecord = effectRecord;
    svRecordSourcePointer = effectRecord->owner;
    svRecordTargetPointer = effectRecord->object;
    request = x2_sefGetBattleData();
    request->kind = effectRecord->ownerKey;
    request->mode = (signed char)effectRecord->requestMode;
    request->kind1VectorY = effectRecord->fieldA5C;
    x2_sefLoadRequestBuffer(effectRecord->owner, effectRecord->ownerHigh, effectRecord->object, effectRecord->values[0],
                            effectRecord->values[1], effectRecord->values[2], effectRecord->requestTail,
                            effectRecord->flags & 0x400);
    svRecordMatrix = 0;
    effectMatrix = &svEffectMatrix;
    Vu0CopyUnitMatrix(*effectMatrix, x2_MMathUnitMatrix);
    camera = x2_xglStudioGetActiveCamera();
    viewMatrix = &camera->volume[0].viewMatrix;
    svViewMatrix = viewMatrix;
    QuadwordCopyMatrix(x2_svDrawStatePacket->matrixA, *viewMatrix);
    if (effectRecord->flags & 0x1000000) {
        x2_sefCalcRotTransSMatrix(&effectRecord->rotation, &effectRecord->position, 0, effectMatrix);
        scale = &effectRecord->scale;
        x2_MMathScaleMatrix(&svEffectScaledMatrix, effectMatrix, scale);
        svRecordMatrix = &svEffectScaledMatrix;
        x2_MMathMulMatrix(&x2_svDrawStatePacket->matrixA, svViewMatrix, &svEffectScaledMatrix);
    } else {
        scale = &effectRecord->scale;
    }
    QuadwordCopy(&svEffectScaleVector, scale);
    x2_MMathMulMatrix(&x2_svDrawStatePacket->baseMatrix, viewMatrix, &x2_sefCameraMatrix[0]);
    sortedPairs = svSortedPairs;
    pairCount = x2_svCollectSortedLines(effectRecord, sortedPairs);
    if (effectRecord->vertexScale.x == 1.0f && effectRecord->vertexScale.y == 1.0f &&
        effectRecord->vertexScale.z == 1.0f) {
        svVertexScale = 0;
    } else {
        svVertexScale = &effectRecord->vertexScale;
    }
    svRecordScale = svVertexScale;
    svProgramWide2d = 0;
    svProgramWideVol = 0;
    if (x2_sRender.reso.frame_width > ZR_GAME_WIDTH) {
        SvRecordWideState *wideState = svRecordWideSync(recordIndex, records, effectRecord);

        if (x2__draw3D == SV_RENDER_2D_SPRITE) {
            if (wideState != 0 && wideState->wide2d != 0) {
                svProgramWide2d = 1;
            } else if (svRecordSpans43Width2d(sortedPairs, pairCount)) {
                svProgramWide2d = 1;
                if (wideState != 0) {
                    wideState->wide2d = 1;
                }
            }
        } else {
            if (wideState != 0 && wideState->wideVol != 0) {
                svProgramWideVol = 1;
            } else if (svRecordSpans43WidthVol(effectRecord, sortedPairs, pairCount, camera)) {
                svProgramWideVol = 1;
                if (wideState != 0) {
                    wideState->wideVol = 1;
                }
            }
        }
    }
    if (x2__draw3D == SV_RENDER_2D && (effectRecord->flags & 0x800000)) {
        x2_svSortLineSlots(effectRecord, sortedPairs, pairCount, camera);
        x2_svDrawSortedImages(effectRecord);
    } else {
        for (pairIndex = 0; pairIndex < pairCount; pairIndex++) {
            x2_svDrawImageItem(x2_sefGetLineAdr(sortedPairs[pairIndex].lineIndex), sortedPairs[pairIndex].sortKey);
        }
    }
    svProgramWide2d = 0;
    svProgramWideVol = 0;
}

/* Transforms a point by the clip transform (the view matrix sefCullSchedulerEntries set); a null input means the
 * origin (0, 0, 0, 1). */
void x2_sefTransformClipPoint(Vector4 *out, const Vector4 *in) {
    Vector4 point;

    if (in != 0) {
        point = zgs_vec_load(in);
    } else {
        point = zgs_vec_origin();
    }
    zgs_vec_store(out, zgs_vec_apply(svClipTransform, point));
}

extern SvDrawSlot x2_svVisibleSlots[];
extern int x2_svVisibleEntryCount;
extern int x2_sefEffectRecordCount;
/* The visible slots sefCullSchedulerEntries clears before it fills them. */
#define SV_VISIBLE_SLOT_CLEAR_COUNT 256

/* Culls the effect records into svVisibleSlots (visible ones only, with their depth), then sorts them by depth, largest
 * first. */
void x2_sefCullSchedulerEntries(void) {
    int i;
    int insertPos;
    int visibleCount;
    SefEffectRecord *record;
    Vector4 clipPoint;
    XglCamera *camera;
    SvDrawSlot *visibleSlots;
    SvDrawSlot insertSlot;
    float originZ;
    float radius;

    visibleCount = 0;
    record = x2_sefGetScheduler();
    {
        SefEffectRecord *records = record;

        camera = x2_xglStudioGetActiveCamera();
        visibleSlots = x2_svVisibleSlots;
        memset(visibleSlots, 0, SV_VISIBLE_SLOT_CLEAR_COUNT * sizeof(SvDrawSlot));
        memcpy(svClipTransform, camera->volume[0].viewMatrix, sizeof(Matrix4));
        x2_sefInitClipViewVolume(camera->volume[0].planeSet);
        x2_sefTransformClipPoint(&clipPoint, 0);
        originZ = clipPoint.z;
        for (i = 0; i < x2_sefEffectRecordCount; i++, record++) {
            svRecordWideSync(i, records, record);
            if (record->inUse == 0 || record->ownerKey == 0 || record->gate == 0) {
                continue;
            }
            visibleSlots[visibleCount].recordIndex = i;
            visibleSlots[visibleCount].disabled = 0;
            if (record->flags & 0x01000000) {
                radius = record->cullRadius;
                x2_sefTransformClipPoint(&clipPoint, &record->position);
                if (1.0f < record->scale.x) {
                    radius *= record->scale.x;
                }
                if (!(record->flags & 0x10) && x2_sefClipViewVolumeA(&record->position, radius) != 0) {
                    continue;
                }
                visibleSlots[visibleCount].depth = clipPoint.z;
                visibleCount++;
            } else {
                visibleSlots[visibleCount].depth = originZ;
                visibleCount++;
            }
        }
    }
    x2_svVisibleEntryCount = visibleCount;
    if (x2__sefBattleMode == 0) {
        x2_sefCullResourceSlots();
        visibleCount = x2_svVisibleEntryCount;
    }
    i = 1;
    if (i < visibleCount) {
        do {
            insertSlot = visibleSlots[i];
            insertPos = i;
            while (insertPos > 0 && visibleSlots[insertPos - 1].depth < insertSlot.depth) {
                visibleSlots[insertPos] = visibleSlots[insertPos - 1];
                insertPos--;
            }
            visibleSlots[insertPos] = insertSlot;
            i++;
        } while (i < visibleCount);
    }
}

void x2_svDrawEntriesByKind(int kind, int flags) {
    SefEffectRecord *records;
    SefEffectRecord *record;
    int visibleIndex;
    int recordIndex;

    records = x2_sefGetScheduler();
    for (visibleIndex = 0; visibleIndex < x2_svVisibleEntryCount; visibleIndex++) {
        recordIndex = x2_svVisibleSlots[visibleIndex].recordIndex;
        if (x2_svVisibleSlots[visibleIndex].disabled != 0) {
            continue;
        }
        record = &records[recordIndex];
        if (record->entryId != kind) {
            continue;
        }
        if (x2__draw3D != SV_RENDER_3D_MODEL) {
            x2_svSetZTestEnv(!((record->flags >> 2) & 1));
        }
        x2_svDrawEntry(recordIndex);
    }
}

/* Makes mapper `index` the active one without touching the cache; indices of 0x100 and above are ignored. */
void x2_svForceImageMapper(unsigned int index) {
    if (index < 0x100U) {
        x2_svLoadImageList(&x2__imageMapper.typeLists[index]);
        x2_svRefMapperPacket();
    }
}

/* Draws the alter layer only in 2D mode (_draw3D == 0). */
void x2_svDrawAlters(int layer) {
    if (x2__draw3D == SV_RENDER_2D) {
        x2_sdvDrawAlters(layer);
    }
}

/* Draws the scene. Mapper 0 is loaded first (also when effects are active), with its kind-0 entries pending when the
 * count of the current mode in entry 0 of sefEntryCounts is not 0. In 2D with flag 1 of svSceneFlags every visible
 * effect record is then drawn in depth order, switching mappers as the records need them; otherwise each mapper 1..56
 * that has images is loaded and its entries and alters are drawn. */
void x2_svDrawScene(void) {
    SefEntryCounts *entries;
    SefEntryCounts *entry;
    SefEffectRecord *records;
    SefEffectRecord *record;
    SvTypeList *mapper;
    int drawMode;
    int hasStaticEntries;
    int hasDrawEntries;
    int activeMapper;
    int visibleIndex;
    int mapperIndex;
    int recordIndex;
    int recordKind;

    hasStaticEntries = 0;
    activeMapper = -1;
    drawMode = x2__draw3D;
    entries = x2_sefEntryCountsEntryGet(0);
    x2_svDrawLoadEffectMicrocode();
    x2_svDrawSendViewSetup();
    x2_svSetZTestEnv(1);
    if ((drawMode == SV_RENDER_2D && entries[0].worldSprites != 0) ||
        (drawMode == SV_RENDER_2D_SPRITE && entries[0].screenSprites != 0)) {
        hasStaticEntries = 1;
    }
    mapper = &x2__imageMapper.typeLists[0];
    if (mapper->pendingCount > 0 || x2_sefGetActiveCount() > 0) {
        svActiveMapperIndex = 0;
        svRequestedMapperIndex = 0;
        x2_svLoadImageList(mapper);
        x2_svRefMapperPacket();
    }
    if ((x2_svSceneFlags & 1) && drawMode == SV_RENDER_2D) {
        records = x2_sefGetScheduler();
        for (visibleIndex = 0; visibleIndex < x2_svVisibleEntryCount; visibleIndex++) {
            recordIndex = x2_svVisibleSlots[visibleIndex].recordIndex;
            if (x2_svVisibleSlots[visibleIndex].disabled == 0) {
                record = &records[recordIndex];
                recordKind = record->entryId;
                if (recordKind != 0 && recordKind != activeMapper) {
                    if (x2__imageMapper.typeLists[recordKind].pendingCount > 0) {
                        activeMapper = recordKind;
                        svActiveMapperIndex = activeMapper;
                        svRequestedMapperIndex = activeMapper;
                        x2_svLoadImageList(&x2__imageMapper.typeLists[recordKind]);
                        x2_svRefMapperPacket();
                    }
                }
                if (x2__draw3D != SV_RENDER_3D_MODEL) {
                    x2_svSetZTestEnv(!((record->flags >> 2) & 1));
                }
                if (record->gate != 0) {
                    x2_svDrawEntry(recordIndex);
                    x2_sdvDrawOwnerAlters(recordIndex);
                }
            } else {
                x2_sefDrawResources(recordIndex);
            }
        }
        return;
    }
    if (hasStaticEntries) {
        svActiveMapperIndex = 0;
        svRequestedMapperIndex = 0;
        x2_svDrawEntriesByKind(0, 0);
    }
    x2_svDrawAlters(0);
    for (mapperIndex = 1; mapperIndex < 57; mapperIndex++) {
        entry = &entries[mapperIndex];
        hasDrawEntries = 0;
        if ((drawMode == SV_RENDER_2D && entry->worldSprites != 0) ||
            (drawMode == SV_RENDER_2D_SPRITE && entry->screenSprites != 0)) {
            hasDrawEntries = 1;
        }
        if (x2__imageMapper.typeLists[mapperIndex].pendingCount > 0) {
            svActiveMapperIndex = mapperIndex;
            svRequestedMapperIndex = mapperIndex;
            x2_svLoadImageList(&x2__imageMapper.typeLists[mapperIndex]);
            x2_svRefMapperPacket();
            if (hasDrawEntries) {
                x2_svDrawEntriesByKind(mapperIndex, 0);
            }
            x2_svDrawAlters(mapperIndex);
        }
    }
}

/* Sets the 3D flag and draws the scene when svDrawListBegin(0) reports it. */
void x2_svDrawScene3D(void) {
    if (x2_svDrawListBegin(0) != 0) {
        x2__draw3D = 1;
        x2_svDrawScene();
    }
}

/* Clears the 3D flag and draws the scene when svDrawListBegin(1) reports it. */
void x2_svDrawScene2D(void) {
    x2__draw3D = SV_RENDER_2D;
    if (x2_svDrawListBegin(1) != 0) {
        x2_svDrawScene();
    }
}

extern const Matrix4 x2_svEffectProjectionMatrix;

void x2_svDrawEffectRecords3D(void) {
    SefEntryCounts *kindEntries;
    Matrix inverse;
    Matrix4 volumeProjection;
    XglCamera *camera;
    int i;

    kindEntries = x2_sefEntryCountsEntryGet(0);
    x2__draw3D = SV_RENDER_3D_MODEL;
    camera = x2_xglStudioGetActiveCamera();
    QuadwordCopyMatrix(svEffectCameraMatrices[0], camera->travel.transform);
    x2_xglMatrixInverse(&inverse, (Matrix *)&camera->volume[0].viewMatrix);
    /* PORT: keep both an unshrunk wide volume matrix (for wide/battle camera-locked effects)
     * and a 4:3-shrunk volume matrix (for non-wide/UI camera-locked elements). */
    x2_MMathMulMatrix(&svVolumeMatrixWide, &inverse.rows, (Matrix4 *)&x2_svEffectProjectionMatrix);
    memcpy(volumeProjection, x2_svEffectProjectionMatrix, sizeof(Matrix4));
    if (x2_sRender.reso.frame_width > ZR_GAME_WIDTH) {
        volumeProjection[0][0] *= (float)ZR_GAME_WIDTH / (float)x2_sRender.reso.frame_width;
    }
    x2_MMathMulMatrix(&svEffectCameraMatrices[1], &inverse.rows, &volumeProjection);
    memset(&svEffectLightSet, 0, sizeof(svEffectLightSet));
    QuadwordCopy(&svEffectLightSet.viewDirection, x2_vu0IdentityMatrix);
    x2_sefCullSchedulerEntries();
    for (i = 0; i < 57; i++) {
        if (kindEntries[i].modelPoints > 0) {
            x2_svDrawEntriesByKind(i, 0);
        }
    }
}

/* Read-only items after the literals: the stencil table svStencilTable (ALPHA values of the stencil modes) and the
 * matrix svEffectProjectionMatrix. */
const u64 x2_svStencilTable[3] = {0x44ULL, 0x48ULL, 0x42ULL};
const Matrix4 x2_svEffectProjectionMatrix = {
    {0.264445007f, 0.0f, 0.0f, 0.0f},
    {0.0f, 0.343434989f, 0.0f, 0.0f},
    {0.0f, 0.0f, -1.00000203f, -1.0f},
    {0.0f, 0.0f, -0.0199999996f, 0.0f},
};

/* .data of this file: definitions in address order. svDefaultScreenParamsTail follows svDefaultScreenParams
 * (m_math_geom.c): the default screen scale of svDrawSendViewSetup. */
const float x2_svSortOffsetScale = -0.1f;
Vector4 x2_svDefaultScreenParamsTail = {1.0f, -1.1428571939468384f, 0.0625f, 1.0f};

int x2_srsKeptEffectKeys[8] = {
    268435507, 268435509, 268435511, 268435489, 268435519, 268435520, 0, 0,
};

Vector4 x2_svColorMaxVector = {255.0f, 255.0f, 255.0f, 255.0f};

Vector4 x2_svDefaultScaleVectors[3] = {{1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 0.0f}};

SvImageMapperStorage x2__imageMapper = {0};

/* sefGlobalTransform: the transform of the global part scale (sefInitPartTransform fills it). */
SefPartTransform x2_sefGlobalTransform = {0};

SvDrawSlot x2_svVisibleSlots[260] = {0};

/* svDrawStatePacket: the pointer the draw-state code reads, set to the state block svDrawStatePacketBuffer. */
DrawStatePacket *x2_svDrawStatePacket = &svDrawStatePacketBuffer;

/* _imageList (0x46E940..0x471D90): header, SV_ENTRY_COUNT items, a 0x28-byte gap and the 1024-entry float table, one
 * object. */
static SvImageListStorage _imageList = {
    {0},
    {{{0}}},
    {0},
    {0.000976999989f, 0.00195299997f, 0.00292999996f, 0.00390599994f, 0.00488300016f, 0.00585900014f, 0.0068359999f,
     0.00781199988f,  0.0087890001f,  0.00976500008f, 0.0107420003f,  0.0117180003f,  0.0126949996f,  0.0136709996f,
     0.0146469995f,   0.0156239998f,  0.0165999997f,  0.0175759997f,  0.0185529999f,  0.0195289999f,  0.0205049999f,
     0.0214809999f,   0.0224569999f,  0.0234329998f,  0.0244089998f,  0.0253849998f,  0.0263609998f,  0.0273369998f,
     0.0283129998f,   0.0292879995f,  0.0302639995f,  0.0312399995f,  0.0322149992f,  0.0331909992f,  0.0341660008f,
     0.0351420008f,   0.0361169986f,  0.0370920002f,  0.0380680002f,  0.0390430018f,  0.0400179997f,  0.0409930013f,
     0.0419679992f,   0.0429419987f,  0.0439170003f,  0.0448919982f,  0.0458660014f,  0.0468409993f,  0.0478149988f,
     0.0487889983f,   0.0497639999f,  0.0507379994f,  0.0517119989f,  0.0526859984f,  0.0536589995f,  0.054632999f,
     0.0556069985f,   0.0565799996f,  0.0575539991f,  0.0585270002f,  0.0595000014f,  0.0604729988f,  0.0614459999f,
     0.062419001f,    0.0633919984f,  0.0643640012f,  0.0653370023f,  0.0663089976f,  0.0672810003f,  0.0682530031f,
     0.0692249984f,   0.0701970011f,  0.0711689964f,  0.0721400008f,  0.0731120035f,  0.0740830004f,  0.0750539973f,
     0.0760250017f,   0.0769959986f,  0.077967003f,   0.0789370015f,  0.0799079984f,  0.080877997f,   0.081848003f,
     0.0828180015f,   0.083788f,      0.0847570002f,  0.0857269987f,  0.0866959989f,  0.0876649991f,  0.0886339992f,
     0.0896029994f,   0.0905719995f,  0.0915400013f,  0.0925090015f,  0.0934770033f,  0.0944449976f,  0.0954129994f,
     0.0963800028f,   0.0973479971f,  0.0983150005f,  0.0992819965f,  0.100249f,      0.101214997f,   0.102182001f,
     0.103147998f,    0.104114003f,   0.105080001f,   0.106045999f,   0.107012004f,   0.107977003f,   0.108942002f,
     0.109907001f,    0.110872f,      0.111836001f,   0.112800002f,   0.113764003f,   0.114727996f,   0.115691997f,
     0.116655f,       0.117619f,      0.118582003f,   0.119543999f,   0.120507002f,   0.121468998f,   0.122431003f,
     0.123392999f,    0.124355003f,   0.125315994f,   0.126277998f,   0.127239004f,   0.128198996f,   0.129160002f,
     0.130119994f,    0.131080002f,   0.132039994f,   0.132999003f,   0.133958995f,   0.134918004f,   0.135876f,
     0.136834994f,    0.137793005f,   0.138751f,      0.139708996f,   0.140665993f,   0.141624004f,   0.142581001f,
     0.143537f,       0.144493997f,   0.145449996f,   0.146405995f,   0.147360995f,   0.148316994f,   0.149271995f,
     0.150226995f,    0.151180997f,   0.152135998f,   0.15309f,       0.154043004f,   0.154997006f,   0.155949995f,
     0.156902999f,    0.157855004f,   0.158807993f,   0.159759998f,   0.160711005f,   0.161662996f,   0.162614003f,
     0.163564995f,    0.164515004f,   0.165464997f,   0.166415006f,   0.167365f,      0.168313995f,   0.169263005f,
     0.170212001f,    0.171159998f,   0.172107995f,   0.173056006f,   0.174004003f,   0.174951002f,   0.175898001f,
     0.176844001f,    0.177790001f,   0.178736001f,   0.179682001f,   0.180627003f,   0.181572005f,   0.182515994f,
     0.183459997f,    0.184404001f,   0.185348004f,   0.186290994f,   0.187233999f,   0.188177004f,   0.189118996f,
     0.190061003f,    0.191001996f,   0.191943005f,   0.192883998f,   0.193825006f,   0.194765002f,   0.195704997f,
     0.196643993f,    0.197583005f,   0.198522002f,   0.199460998f,   0.200398996f,   0.201335996f,   0.202273995f,
     0.203210995f,    0.204146996f,   0.205082998f,   0.206018999f,   0.206955001f,   0.207890004f,   0.208825007f,
     0.209758997f,    0.210693002f,   0.211627007f,   0.212559998f,   0.213493004f,   0.214425996f,   0.215358004f,
     0.216288999f,    0.217221007f,   0.218152002f,   0.219082996f,   0.220012993f,   0.220943004f,   0.221872002f,
     0.222801f,       0.223729998f,   0.224657997f,   0.225585997f,   0.226513997f,   0.227440998f,   0.228367001f,
     0.229294002f,    0.230220005f,   0.231144994f,   0.232069999f,   0.232995003f,   0.233918995f,   0.234843001f,
     0.235767007f,    0.23669f,       0.237611994f,   0.238535002f,   0.239455998f,   0.240378007f,   0.241299003f,
     0.242219001f,    0.243139997f,   0.244058996f,   0.244978994f,   0.245897993f,   0.246815994f,   0.247733995f,
     0.248651996f,    0.249568999f,   0.250485986f,   0.251401991f,   0.252317995f,   0.253232986f,   0.25414899f,
     0.255062997f,    0.255977005f,   0.256891012f,   0.257804006f,   0.258717f,      0.259629995f,   0.260542005f,
     0.261453003f,    0.262364f,      0.263274997f,   0.264185011f,   0.265094995f,   0.266003996f,   0.266912997f,
     0.267821014f,    0.268729001f,   0.269636989f,   0.270543993f,   0.271450013f,   0.272356987f,   0.273261994f,
     0.274167001f,    0.275072008f,   0.275976002f,   0.276879996f,   0.27778399f,    0.278687f,      0.279588997f,
     0.280490994f,    0.281392008f,   0.282292992f,   0.283194005f,   0.284094006f,   0.284994006f,   0.285892993f,
     0.286790997f,    0.287690014f,   0.288587004f,   0.289485008f,   0.290381014f,   0.291278005f,   0.292172998f,
     0.293069005f,    0.293962985f,   0.294858009f,   0.295751989f,   0.296644986f,   0.297538012f,   0.298429996f,
     0.299322009f,    0.300213993f,   0.301104993f,   0.301995009f,   0.302884996f,   0.303773999f,   0.304663002f,
     0.305552006f,    0.306439996f,   0.307327002f,   0.308214009f,   0.309100002f,   0.309985995f,   0.310871989f,
     0.311756998f,    0.312640995f,   0.313524991f,   0.314408988f,   0.315290987f,   0.316174001f,   0.317056f,
     0.317936987f,    0.318818003f,   0.319698006f,   0.320578009f,   0.321458012f,   0.322335988f,   0.323215008f,
     0.324092001f,    0.324970007f,   0.325845987f,   0.326723009f,   0.327598006f,   0.328473985f,   0.329347998f,
     0.330222011f,    0.331095994f,   0.331968993f,   0.332841992f,   0.333714008f,   0.334585011f,   0.335456014f,
     0.336326987f,    0.337197006f,   0.338066012f,   0.338934988f,   0.33980301f,    0.340671003f,   0.341538012f,
     0.342404991f,    0.343270987f,   0.344137013f,   0.345001996f,   0.345867008f,   0.346731007f,   0.347593993f,
     0.348457009f,    0.349319994f,   0.350181997f,   0.351042986f,   0.351904005f,   0.35276401f,    0.353623986f,
     0.354483008f,    0.355342001f,   0.35620001f,    0.357057005f,   0.357914001f,   0.358770996f,   0.359627008f,
     0.360482007f,    0.361337006f,   0.362190992f,   0.363045007f,   0.363898009f,   0.364749998f,   0.365601987f,
     0.366454005f,    0.367305011f,   0.368155003f,   0.369004995f,   0.369854003f,   0.370703012f,   0.371551007f,
     0.372397989f,    0.373245001f,   0.374092013f,   0.374938011f,   0.375782996f,   0.376628011f,   0.377472013f,
     0.378315985f,    0.379159003f,   0.380001009f,   0.380843014f,   0.381684005f,   0.382524997f,   0.383365005f,
     0.384205014f,    0.385044008f,   0.385883003f,   0.386720985f,   0.387558013f,   0.388395011f,   0.389230996f,
     0.390067011f,    0.390902013f,   0.391736001f,   0.392569989f,   0.393402994f,   0.394235998f,   0.39506799f,
     0.395900011f,    0.396730989f,   0.397561997f,   0.398391008f,   0.399221003f,   0.400050014f,   0.400878012f,
     0.401704997f,    0.402532011f,   0.403358996f,   0.404184014f,   0.405010015f,   0.405833989f,   0.406657994f,
     0.407481998f,    0.408304989f,   0.409126997f,   0.409949005f,   0.410769999f,   0.41159001f,    0.412409991f,
     0.413230002f,    0.414049f,      0.414867014f,   0.415684015f,   0.416500986f,   0.417317986f,   0.418134004f,
     0.418949008f,    0.419764012f,   0.420578003f,   0.42139101f,    0.422203988f,   0.423016012f,   0.423828006f,
     0.424638987f,    0.425449997f,   0.426259995f,   0.427069008f,   0.427877992f,   0.428685993f,   0.42949301f,
     0.430299997f,    0.431107014f,   0.431912005f,   0.432716995f,   0.433521986f,   0.434325993f,   0.435128987f,
     0.43593201f,     0.436733991f,   0.437536001f,   0.438336998f,   0.439137012f,   0.439936996f,   0.440735996f,
     0.441534013f,    0.442332f,      0.443129987f,   0.443926007f,   0.444721997f,   0.445517987f,   0.446312994f,
     0.447106987f,    0.447901011f,   0.448693991f,   0.449485987f,   0.450278014f,   0.451070011f,   0.451860011f,
     0.452650011f,    0.453440011f,   0.454228997f,   0.455017f,      0.455805004f,   0.456591994f,   0.457378f,
     0.458164006f,    0.458949f,      0.459733993f,   0.460518003f,   0.461300999f,   0.462083995f,   0.462866008f,
     0.463647991f,    0.464428991f,   0.465209007f,   0.465988994f,   0.466767997f,   0.467545986f,   0.468324006f,
     0.469101012f,    0.469877988f,   0.470654011f,   0.471430004f,   0.472204f,      0.472979009f,   0.473751992f,
     0.474525005f,    0.475297987f,   0.476069003f,   0.476839989f,   0.477611005f,   0.478381008f,   0.479149997f,
     0.479918987f,    0.480686992f,   0.481454015f,   0.482221007f,   0.482988f,      0.483752996f,   0.484517992f,
     0.485282987f,    0.486045986f,   0.486808985f,   0.487572014f,   0.488334f,      0.489095002f,   0.489856005f,
     0.490615994f,    0.491374999f,   0.492134005f,   0.49289301f,    0.493649989f,   0.494406998f,   0.495164007f,
     0.495918989f,    0.496674001f,   0.497429013f,   0.498183012f,   0.498935997f,   0.499689013f,   0.500441015f,
     0.501191974f,    0.501942992f,   0.502692997f,   0.503443003f,   0.504191995f,   0.504939973f,   0.505688012f,
     0.506434977f,    0.507180989f,   0.507927001f,   0.508673012f,   0.509416997f,   0.510160983f,   0.510905027f,
     0.511646986f,    0.512389004f,   0.513131022f,   0.513872027f,   0.514612019f,   0.515352011f,   0.516090989f,
     0.516829014f,    0.517566979f,   0.51830399f,    0.519041002f,   0.519777f,      0.520511985f,   0.521247029f,
     0.521981001f,    0.522714972f,   0.523446977f,   0.524179995f,   0.524910986f,   0.525641978f,   0.526373029f,
     0.527101994f,    0.527831972f,   0.528559983f,   0.529287994f,   0.530014992f,   0.53074199f,    0.531467974f,
     0.532193005f,    0.532917976f,   0.533641994f,   0.534366012f,   0.535089016f,   0.535811007f,   0.536532998f,
     0.537253976f,    0.537975013f,   0.538694024f,   0.539413989f,   0.540131986f,   0.540849984f,   0.541567981f,
     0.542284012f,    0.543000996f,   0.543716013f,   0.544430971f,   0.545144975f,   0.545858979f,   0.54657203f,
     0.547284007f,    0.547995985f,   0.548707008f,   0.549417973f,   0.550127983f,   0.55083698f,    0.551545978f,
     0.552254021f,    0.552962005f,   0.553668022f,   0.554374993f,   0.555079997f,   0.555785f,      0.556490004f,
     0.557193995f,    0.557896972f,   0.558598995f,   0.559301019f,   0.560002983f,   0.56070298f,    0.561402977f,
     0.562102973f,    0.562802017f,   0.563499987f,   0.564198017f,   0.564894974f,   0.565590978f,   0.566286981f,
     0.566981971f,    0.567676008f,   0.568369985f,   0.569064021f,   0.569755971f,   0.570448995f,   0.571139991f,
     0.571830988f,    0.572520971f,   0.573211014f,   0.573899984f,   0.574588001f,   0.575276017f,   0.57596302f,
     0.576650023f,    0.577336013f,   0.57802099f,    0.578706026f,   0.579389989f,   0.580072999f,   0.580756009f,
     0.581439018f,    0.582120001f,   0.582800984f,   0.583482027f,   0.584161997f,   0.584841013f,   0.585520029f,
     0.586197972f,    0.586875021f,   0.587552011f,   0.588227987f,   0.58890301f,    0.589577973f,   0.590252995f,
     0.590927005f,    0.591600001f,   0.592271984f,   0.592944026f,   0.593614995f,   0.594286025f,   0.594955981f,
     0.595625997f,    0.596294999f,   0.596962988f,   0.597630978f,   0.598298013f,   0.598963976f,   0.599629998f,
     0.600295007f,    0.600960016f,   0.601624012f,   0.602286994f,   0.602949977f,   0.603612006f,   0.604273975f,
     0.60493499f,     0.605594993f,   0.606254995f,   0.606913984f,   0.607572973f,   0.608231008f,   0.60888797f,
     0.609544992f,    0.610201001f,   0.61085701f,    0.611512005f,   0.612165987f,   0.612820029f,   0.613472998f,
     0.614126027f,    0.614777982f,   0.615428984f,   0.616079986f,   0.616729975f,   0.617380023f,   0.618028998f,
     0.61867702f,     0.619324982f,   0.619971991f,   0.620618999f,   0.621264994f,   0.621909976f,   0.622555017f,
     0.623198986f,    0.623843014f,   0.624486029f,   0.625127971f,   0.625769973f,   0.626411021f,   0.627052009f,
     0.627691984f,    0.628332019f,   0.628970027f,   0.629608989f,   0.630245984f,   0.630882978f,   0.631519973f,
     0.632156014f,    0.632790983f,   0.633426011f,   0.634060025f,   0.63469398f,    0.635326982f,   0.635959029f,
     0.636591017f,    0.637221992f,   0.637852013f,   0.638481975f,   0.639111996f,   0.639741004f,   0.640368998f,
     0.640995979f,    0.64162302f,    0.642250001f,   0.642876029f,   0.643500984f,   0.644125998f,   0.644749999f,
     0.645372987f,    0.645995975f,   0.646619022f,   0.647240996f,   0.647862017f,   0.648482025f,   0.649101973f,
     0.64972198f,     0.650340974f,   0.650959015f,   0.651576996f,   0.652194023f,   0.652809978f,   0.653425992f,
     0.654042006f,    0.654657006f,   0.655270994f,   0.655884027f,   0.656497002f,   0.657109976f,   0.657721996f,
     0.658333004f,    0.658944011f,   0.659554005f,   0.660163999f,   0.660772979f,   0.661381006f,   0.661988974f,
     0.662595987f,    0.663203001f,   0.663809001f,   0.664415002f,   0.665019989f,   0.665624022f,   0.666227996f,
     0.666831017f,    0.667433977f,   0.668035984f,   0.668637991f,   0.669238985f,   0.669839025f,   0.670439005f,
     0.671037972f,    0.671636999f,   0.672235012f,   0.672833025f,   0.673430026f,   0.674026012f,   0.674621999f,
     0.675216973f,    0.675812006f,   0.676406026f,   0.676999986f,   0.677592993f,   0.678184986f,   0.678776979f,
     0.679368019f,    0.679958999f,   0.680549026f,   0.681138992f,   0.681728005f,   0.682317019f,   0.682904005f,
     0.683492005f,    0.684078991f,   0.684665024f,   0.685250998f,   0.685836017f,   0.686420023f,   0.687004983f,
     0.687587976f,    0.688171029f,   0.688753009f,   0.689334989f,   0.689916015f,   0.690496981f,   0.691076994f,
     0.691657007f,    0.692236006f,   0.692813993f,   0.693391979f,   0.693969011f,   0.694545984f,   0.695122004f,
     0.695698023f,    0.696273029f,   0.696847975f,   0.697422028f,   0.697995007f,   0.698567986f,   0.699141026f,
     0.699711978f,    0.700284004f,   0.700854003f,   0.701425016f,   0.701994002f,   0.702562988f,   0.703131974f,
     0.703700006f,    0.704267025f,   0.704833984f,   0.70539999f,    0.705965996f,   0.706532001f,   0.707095981f,
     0.707660019f,    0.708223999f,   0.708787024f,   0.70934999f,    0.709912002f,   0.710473001f,   0.711034f,
     0.711593986f,    0.712153971f,   0.712713003f,   0.713271976f,   0.713829994f,   0.714388013f,   0.714945018f,
     0.715502024f,    0.716058016f,   0.716612995f,   0.717167974f,   0.717723012f,   0.718276978f,   0.718829989f,
     0.719383001f,    0.719935f,      0.720486999f,   0.721037984f,   0.721589029f,   0.722139001f,   0.722688973f,
     0.723237991f,    0.723785996f,   0.724334002f,   0.724882007f,   0.725428998f,   0.725974977f,   0.726521015f,
     0.72706598f,     0.727611005f,   0.728155971f,   0.728699028f,   0.72924298f,    0.729785025f,   0.730328023f,
     0.730868995f,    0.73141098f,    0.731950998f,   0.732491016f,   0.733030975f,   0.73356998f,    0.734108984f,
     0.734646022f,    0.735184014f,   0.735720992f,   0.736257017f,   0.736792982f,   0.737329006f,   0.737864017f,
     0.738398015f,    0.738932014f,   0.739464998f,   0.739997983f,   0.740530014f,   0.741061985f,   0.741593003f,
     0.742124021f,    0.742654026f,   0.74318397f,    0.743713021f,   0.744242013f,   0.74476999f,    0.745298028f,
     0.745824993f,    0.746352017f,   0.746878028f,   0.747403026f,   0.747928023f,   0.748453021f,   0.748977005f,
     0.74950099f,     0.750024021f,   0.750545979f,   0.751067996f,   0.751590014f,   0.752111018f,   0.752631009f,
     0.753151f,       0.75367099f,    0.754190028f,   0.754707992f,   0.755226016f,   0.75574398f,    0.756260991f,
     0.756776989f,    0.757292986f,   0.757808983f,   0.758324027f,   0.758837998f,   0.759352028f,   0.759864986f,
     0.760378003f,    0.76089102f,    0.761403024f,   0.761914015f,   0.762425005f,   0.762935996f,   0.763445973f,
     0.763954997f,    0.764464021f,   0.764972985f,   0.765479982f,   0.765987992f,   0.766494989f,   0.767000973f,
     0.767507017f,    0.768013f,      0.768517971f,   0.769021988f,   0.769526005f,   0.770030022f,   0.770533025f,
     0.771036029f,    0.771538019f,   0.772038996f,   0.772539973f,   0.77304101f,    0.773540974f,   0.774040997f,
     0.774540007f,    0.775038004f,   0.775537014f,   0.776033998f,   0.776530981f,   0.777028024f,   0.777523994f,
     0.778020024f,    0.778514981f,   0.779009998f,   0.779504001f,   0.779998004f,   0.780490994f,   0.780983984f,
     0.781476974f,    0.781967998f,   0.782459974f,   0.782950997f,   0.783441007f,   0.783931017f,   0.784421027f,
     0.784910023f,    0.785398006f},
    {0}};

