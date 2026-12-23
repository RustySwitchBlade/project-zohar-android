#include "common.h"
#include "shared.h"
#include "main/m_math.h"
#include "ov01/m_ef.h"
#include "quadword.h"
#include "ov01/m_gs.h"
#include "vu0_macro.h"
#include "main/xgl_2.h"
#include "main/xgl_studio.h"
#include "main/m_se_obj.h"
#include "main/sm_initilize.h"
#include "main/sef.h"
#include "ov01/m_ef_draw.h"

/* Actor origin, raised origin, or an accessory coordinate selector. */
typedef enum MEfActorPoint {
    MEF_POINT_ACTOR = -1,
    MEF_POINT_ACTOR_RAISED = -2,
    MEF_POINT_ACCESSORY_COUNT = 0x28
} MEfActorPoint;

typedef struct MEfPhaseBlock {
    float cornerAngles[4]; /* four float corner bearings, read as float[4] by MEfMake4Vertex2 */
} MEfPhaseBlock;

typedef struct MEfCornerTable {
    MEfPhaseBlock phases; /* +0x00 */
    unsigned char unmodeled_10[0x08];
    unsigned long long corner[2]; /* +0x18: the corner words MEfMakeTranslationMatrix loads */
} MEfCornerTable;

extern const MEfCornerTable x2_MEfVertex2CornerTable;
extern const float x2_mefWaitQuaternion[4];

/* Corner offset tables of the step and path trails, defined at the end of this file. */
extern const float x2_mefStepCornerRadiusTable[4];
extern const float x2_mefStepCornerDepthTable[4];
extern const float x2_mefPathCornerRadiusTable[4];
extern const float x2_mefPathCornerDepthTable[4];

/* Height of the raised origin (MEF_POINT_ACTOR_RAISED) above the actor. */
#define MEF_ACTOR_RAISED_HEIGHT 1.5f

/* sqrt(2), the diagonal factor of a square's half side. */
#define MEF_SQRT2 1.41421356f

/* Frames a wait step runs before MSeObjRequestFree (MEfWaitStep). */
#define MEF_WAIT_FRAMES 31

/* Steps of a phase-flag sweep (MEfSetPhaseFlags): from step MEF_PHASE_STEPS on, the flags stay clear. */
#define MEF_PHASE_STEPS 30

/* Points on the path curve (mefPathCurve). */
#define MEF_CURVE_POINTS 4

/* Bits of MEfStepRecord.flags_history[0]: the phase is active, starting or ending. */
typedef enum MEfPhaseFlag { MEF_PHASE_ACTIVE = 0x01, MEF_PHASE_START = 0x10, MEF_PHASE_END = 0x20 } MEfPhaseFlag;

/* The drawing of the step and path trails (m_ef_draw.h). */
static MEfDraw mefTrailDraw;

/*
 * The state of the trails: alpha test (a pixel of alpha 0 is not drawn), depth test greater or equal, no depth
 * write, and additive blending by the source alpha ((Cs - 0) * As + Cd), the original's TEST_1 0x5000D, ZBUF_1
 * 0x131000000 and ALPHA_1 0x48.
 */
static void MEfEmitTrailSetup(void) {
    mefDrawSetup(&mefTrailDraw, MEF_GS_TEST_1_ATE_ATST_GREATER_ZGEQUAL, MEF_GS_ZBUF_1_NO_DEPTH_WRITE,
                 MEF_GS_ALPHA_1_ADDITIVE);
}

/* Opens a strip of one strand: a Gouraud-shaded, blended triangle strip without texture (the original's PRIM 0x4C). */
static void MEfEmitStripOpen(void) {
    mefDrawOpen(&mefTrailDraw, X2_DRAW_TRIANGLE_STRIP, 1);
}

/*
 * Adds the inner and outer vertex of a step to the strip: top in colour0 and bottom in colour1, the points
 * MMathRotTransPersClip projected. A vertex with MEF_GS_XYZ_ADC in its last word (the two after a clipped one)
 * closes no triangle.
 */
static void MEfEmitStripPair(const MEfGsColor *colour0, const MEfGsVertex *top, const MEfGsColor *colour1,
                             const MEfGsVertex *bottom) {
    mefDrawAdd(&mefTrailDraw, top, colour0->rgba);
    mefDrawAdd(&mefTrailDraw, bottom, colour1->rgba);
}

/* Draws the strip of pairCount pairs; a strip without pair draws nothing. */
static void MEfEmitStripClose(int pairCount) {
    (void)pairCount;
    mefDrawClose(&mefTrailDraw);
}

/* Colour templates (two RGBAQ quadwords each) and the per-strand edge vectors read by MEfDrawStepTrail. */
extern const MEfGsColor x2_mefStepHeadColors[2];
extern const MEfGsColor x2_mefStepTailColors[2];
extern const DoublewordAlignedVector4 x2_mefStepBodyInnerEdgeVectors[4];
extern const DoublewordAlignedVector4 x2_mefStepBodyOuterEdgeVectors[4];
extern const DoublewordAlignedVector4 x2_mefStepEndInnerEdgeVectors[4];
extern const DoublewordAlignedVector4 x2_mefStepEndOuterEdgeVectors[4];

/*
 * The block of the wait and stepped trail objects (MSeObj.entry on): the request MSeFire copied in (its owner is the
 * actor, ownerPart the coordinate, offset the point the trail starts from), then the trail state.
 */
typedef struct MEfStepRecord {
    MSeFireEntry entry;
    MGsPacket packet; /* MGsGPInit / MGsGPTerm */
    short step;
    Vector4 origin; /* matrix row 3 with w = 1 */
    union {
        int counter;    /* the wait step's frame count */
        Matrix4 matrix; /* the step's matrix, MEfStartFromActor/MEfSampleHermitePath */
    };
    float angle;
    unsigned short flags_history[25]; /* [0] is the flags halfword, [1..24] its history */
    union {
        Vector4 path[4][25];
        RgVector path_rows[4][25];
    }; /* rows 0 and 1 the two key walks, rows 2 and 3 the sampled curve */
} MEfStepRecord;

/* The wait and stepped trail object: the head of MSeObj (main/m_se_obj.h) with its mode callbacks, then the block. */
typedef struct MEfStepObject {
    unsigned short flags; /* MSeObj.flags */
    unsigned char unmodeled_02[2];
    unsigned int imageMapper;     /* MSeObj.imageMapper */
    void (*flags_callback)();     /* MSeObj.modeProc[0] */
    void (*modeProc1)();          /* MSeObj.modeProc[1], not set by these effects */
    void (*draw_callback)();      /* MSeObj.modeProc[2] */
    void (*advance_callback)();   /* MSeObj.modeProc[3] */
    unsigned char unmodeled_18[8];
    MEfStepRecord record; /* MSeObj.entry */
} MEfStepObject;

_Static_assert(offsetof(MEfStepObject, flags_callback) == offsetof(MSeObj, modeProc), "callbacks are modeProc");
_Static_assert(offsetof(MEfStepObject, record) == offsetof(MSeObj, entry), "the block starts at MSeObj.entry");
_Static_assert(sizeof(MEfStepObject) <= sizeof(MSeObj), "the effect object fits in an MSeObj");

/*
 * The block of the path step object: the same request and trail state as MEfStepRecord up to the history, with a
 * matrix where the wait step keeps its counter and a 19-step track.
 */
typedef struct MEfPathRecord {
    MSeFireEntry entry;
    MGsPacket packet; /* MGsGPInit / MGsGPTerm */
    short step;
    Vector4 origin; /* matrix row 3 with w = 1 */
    Matrix4 matrix;
    float angle;
    unsigned short history[19];
    Vector4 track[4][19]; /* rows 0-1 sampled points, rows 2-3 their angles */
} MEfPathRecord;


void x2_MEfWaitPhaseFlagsDummy(void);
void x2_MEfWaitDraw(void);
void x2_MEfWaitStep(MEfStepObject *object);

void x2_MEfStartFromActor(MEfStepRecord *record);
void x2_MEfSampleHermitePath(MEfStepRecord *record);
void x2_MEfSetPhaseFlags(MEfStepObject *object);
void x2_MEfAdvanceStep(MEfStepObject *object);
void x2_MEfDrawStepTrail(MEfStepObject *object);

void x2_MEfStartPathFromActor(MEfPathRecord *record);
void x2_MEfSamplePathTrack(MEfPathRecord *record);


Matrix4 *x2_MSeGetActorMatrix(Matrix4 *destination, struct XenoActor *actor, u32 coordinate) {
    /* Rows 0 to 2 of the unit matrix and the origin (0, 0, 0, 1) as row 3. */
    Vu0CopyUnitMatrix(destination, x2_MMathUnitMatrix);
    if (actor == 0) {
        x2_MOutputDebugStringWarn("MSeGetActorMatrix: actor is NULL");
        return destination;
    }
    switch (coordinate) {
    case MEF_POINT_ACTOR:
        x2_MMathRotateMatrixY(destination, destination, actor->rotation.y);
        Vu0MMathSetTranslation(destination, &actor->position);
        return destination;
    case MEF_POINT_ACTOR_RAISED:
        x2_MMathRotateMatrixY(destination, destination, actor->rotation.y);
        Vu0MMathSetTranslation(destination, &actor->position);
        (*destination)[3][1] = MEF_ACTOR_RAISED_HEIGHT;
        break;
    default:
        if (x2_sefActorMulLocalMatrix(actor, coordinate, destination, 1) == 0) {
            x2_MMathRotateMatrixY(destination, destination, actor->rotation.y);
            Vu0MMathSetTranslation(destination, &actor->position);
            x2_MOutputDebugStringWarn("MSeGetActorMatrix: Invalid point (%d)", coordinate);
        }
        break;
    }
    return destination;
}

/*
 * MEfGetActorCoord: the translation row of MSeGetActorMatrix, with w = 1.
 */
Vector4 *x2_MEfGetActorCoord(Vector4 *destination, struct XenoActor *actor, u32 coordinate) {
    Matrix4 actorMatrix;

    x2_MSeGetActorMatrix(&actorMatrix, actor, coordinate);
    Vu0MMathCopyPoint(destination, actorMatrix[3]);
    return destination;
}

Vector4 *x2_MEfMakeRandomVector(Vector4 *destination) {
    destination->x = x2_MMathMakeRandomPI();
    destination->y = x2_MMathMakeRandomPI();
    destination->z = x2_MMathMakeRandomPI();
    destination->w = 1.0f;
    return destination;
}

Vector4 *x2_MEfScatterXY(Vector4 *destination, Vector4 *target, Vector4 *source, float spread) {
    Vector4 angles;
    Matrix4 rotation;
    Vector4 cosSin[2]; /* [0].x = cosine, [1].x = sine */
    float randomAngle;

    x2_MMathCalcAngle(&angles, source, target);
    x2_MMathRotateMatrixYX(&rotation, 0, &angles);
    Vu0MMathSetTranslation(&rotation, source);
    randomAngle = x2_MMathMakeRandom2PI();
    spread *= x2_MMathMakeRandom();
    Vu0SetOrigin(&angles);
    Vu0Cos(cosSin[0].x, randomAngle);
    angles.x = spread * cosSin[0].x;
    Vu0Sin(cosSin[1].x, randomAngle);
    angles.y = spread * cosSin[1].x;
    x2_MMathApplyMatrix(destination, &rotation, &angles);
    return destination;
}

int x2_MEfMake4Vertex(Vector4 *destination, const Vector4 *source, float halfSize) {
    MEfCameraParams *camera;
    Matrix4 basis;
    Vector4 offset;
    Vector4 *vertex;
    int rejected;
    int i;

    camera = &x2_MEfCamParams;
    rejected = 0;
    QuadwordCopyMatrix(basis, camera->rotationMatrix);
    Vu0MMathSetTranslation(basis, source);
    vertex = destination;
    for (i = 0; i < 4; i++) {
        Vu0SetOrigin(&offset);
        offset.x = (i & 2) ? -halfSize : halfSize;
        offset.y = (i & 1) ? -halfSize : halfSize;
        x2_MMathApplyMatrix(&offset, &basis, &offset);
        if (x2_MMathRotTransPersClip(vertex, camera->camera, &camera->viewMatrix, &offset)) {
            rejected++;
        }
        vertex++;
    }
    return rejected;
}

int x2_MEfMake4Vertex2(Vector4 *destination, const Vector4 *source, float halfSize, float angleBase) {
    MEfCameraParams *camera;
    MEfPhaseBlock phaseCopy;
    Matrix4 basis;
    Vector4 offset;
    Vector4 cosSin[2]; /* [0].x = cosine, [1].x = sine */
    float cornerAngle;
    int rejected;
    int i;
    Vector4 *vertex;
    Matrix4 *viewMatrix;

    camera = &x2_MEfCamParams;
    rejected = 0;
    phaseCopy = x2_MEfVertex2CornerTable.phases;
    QuadwordCopyMatrixT0(basis, camera->rotationMatrix);
    Vu0MMathSetTranslation(basis, source);
    vertex = destination;
    viewMatrix = &camera->viewMatrix;
    /* The corners sit on the diagonal: their radius is the half side times sqrt(2). */
    halfSize *= MEF_SQRT2;
    for (i = 0; i <= 3; i++) {
        cornerAngle = angleBase + phaseCopy.cornerAngles[i];
        Vu0SetOrigin(&offset);
        Vu0Cos(cosSin[0].x, cornerAngle);
        offset.x = halfSize * cosSin[0].x;
        Vu0Sin(cosSin[1].x, cornerAngle);
        offset.y = halfSize * cosSin[1].x;
        x2_MMathApplyMatrix(&offset, &basis, &offset);
        if (x2_MMathRotTransPersClip(vertex, camera->camera, viewMatrix, &offset)) {
            rejected++;
        }
        vertex++;
    }
    return rejected;
}

int x2_MEfCreateWait(MEfStepObject *object) {
    object->flags_callback = x2_MEfWaitPhaseFlagsDummy;
    object->draw_callback = x2_MEfWaitDraw;
    object->record.counter = 0;
    object->advance_callback = x2_MEfWaitStep;
    return 1;
}

void x2_MEfWaitPhaseFlagsDummy(void) {}

Matrix4 *x2_MEfMakeTranslationMatrix(Matrix4 *destination) {
    const unsigned long long *cornerWords = x2_MEfVertex2CornerTable.corner;
    DoublewordVector4 translation;

    translation.words[0] = cornerWords[0];
    translation.words[1] = cornerWords[1];
    /* Rows 0 to 2 of the unit matrix and the translation, with w = 1, as row 3. */
    Vu0CopyUnitMatrix(destination, x2_MMathUnitMatrix);
    Vu0MMathSetTranslation(destination, &translation.vector);
    return destination;
}

/* The original ran a 0x14050-iteration quaternion-to-matrix busy-wait loop here to burn CPU cycles;
 * the result was discarded and x2_MEfWaitStep owns the MEF_WAIT_FRAMES lifetime counter. */
void x2_MEfWaitDraw(void) {
}

void x2_MEfWaitStep(MEfStepObject *object) {
    MEfStepRecord *record;

    record = &object->record;
    record->counter = record->counter + 1;
    if (record->counter >= MEF_WAIT_FRAMES) {
        x2_MSeObjRequestFree(object);
    }
}

/* PORT: the trail runs along its fixed path by one step per logic frame (the history of its flags): between two
 * logic frames the points and turns it is drawn at are shown on their way from the step before. */
static const MSeShownValues mefStepShownValues[] = {
    {offsetof(MEfStepObject, record.path[0]), 25, MSE_SHOWN_TRAIL_POINTS},
    {offsetof(MEfStepObject, record.path[1]), 25, MSE_SHOWN_TRAIL_POINTS},
    {offsetof(MEfStepObject, record.path[2]), 25, MSE_SHOWN_TRAIL_ANGLES},
    {offsetof(MEfStepObject, record.path[3]), 25, MSE_SHOWN_TRAIL_ANGLES},
};
static const MSeShownForm mefStepShownForm = {mefStepShownValues, 4, offsetof(MEfStepObject, record.step)};

int x2_MEfCreateHermitePath(MEfStepObject *object) {
    MEfStepRecord *record;
    Vector4 *keyWalks;

    record = &object->record;
    keyWalks = object->record.path[0];
    record->step = 0;
    x2_MEfStartFromActor(record);
    memset(record->flags_history, 0, sizeof(record->flags_history));
    memset(keyWalks, 0, sizeof(record->path[0]) * 2);
    QuadwordCopy(keyWalks, &object->record.origin);
    QuadwordCopyT0(object->record.path[1], &object->record.origin);
    x2_MEfSampleHermitePath(record);
    x2_MGsGPInit(&object->record.packet, 0, 0);
    object->flags_callback = x2_MEfSetPhaseFlags;
    object->draw_callback = x2_MEfDrawStepTrail;
    object->advance_callback = x2_MEfAdvanceStep;
    x2_MSeObjShowForm(object, &mefStepShownForm);
    return 1;
}

void x2_MEfStartFromActor(MEfStepRecord *record) {
    MEfPathCurve *curve;
    Matrix4 matrix;
    Vector4 corner;
    Vector4 lanes[2];
    float angle;
    float randomScale;
    float angleStep;
    int i;

    curve = &x2_mefPathCurve.curve;
    x2_MSeGetActorMatrix(&matrix, record->entry.owner, record->entry.ownerPart);
    x2_MMathApplyMatrix(&corner, &matrix, &record->entry.offset);
    Vu0MMathSetTranslation(matrix, &corner);
    QuadwordCopyMatrixT0(record->matrix, matrix);
    Vu0MMathCopyPoint(&record->origin, matrix[3]);
    do {
        angle = x2_MMathMakeRandom2PI();
    } while (!(angle < 3.83972430229187f) && !(5.585053443908691f < angle));
    record->angle = angle;
    angleStep = 0.10471976f;
    if ((x2_xglSRand() & 1) == 0) {
        angleStep = -0.10471976f;
    }
    randomScale = x2_MMathMakeRandom() + 0.05f;
    x2_MEfHermitePathInit(curve, MEF_CURVE_POINTS);
    for (i = 0; i < MEF_CURVE_POINTS; i++) {
        Vu0SetOrigin(&corner);
        Vu0Cos(lanes[0].x, angle);
        corner.x = lanes[0].x * x2_mefStepCornerRadiusTable[i] * randomScale;
        Vu0Sin(lanes[1].x, angle);
        corner.y = lanes[1].x * x2_mefStepCornerRadiusTable[i] * randomScale;
        corner.z = x2_mefStepCornerDepthTable[i];
        angle += angleStep;
        x2_MMathApplyMatrix(&curve->points[i], &matrix, &corner);
    }
}

void x2_MEfSampleHermitePath(MEfStepRecord *record) {
    MEfPathCurve *curve;
    MEfStepRecord *rec;
    Matrix4 matrix;
    Vector4 hermitePoint;
    Vector4 corner;
    Vector4 lanes[2];
    float angle;
    float sineValue;
    float cosineValue;
    float weightSpeed;
    float weight;
    float negWeight;
    int i;
    int segment;
    int segmentStep;
    int k;

    curve = &x2_mefPathCurve.curve;
    rec = record;
    weight = 0.0f;
    weightSpeed = 0.5f;
    angle = x2_MMathMakeRandom2PI();
    Vu0Sin(sineValue, angle);
    lanes[0].x = sineValue;
    Vu0Cos(cosineValue, angle);
    lanes[1].x = cosineValue;
    QuadwordCopyMatrixT0(matrix, record->matrix);
    Vu0MMathSetTranslation(matrix, &x2_MMathUnitVector);

    for (i = 0; i < 25; i++) {
        segment = i / 8;
        segmentStep = i - segment * 8;
        if (segment == 3) {
            segment = 2;
            segmentStep = 8;
        }
        x2_MMathCalcHermiteKeyPrm(curve, segment);
        x2_MMathCalcHermiteKey(&hermitePoint, curve, segment, (float)segmentStep * 0.125f);
        /* The two key walks: the curve point moved by +weight and -weight along the random direction, w from the
         * curve point. */
        Vu0SetOrigin(&corner);
        corner.x = cosineValue * weight;
        corner.y = sineValue * weight;
        x2_MMathApplyMatrix(&corner, &matrix, &corner);
        Vu0AddVectorXYZ(&corner, &hermitePoint, &corner);
        QuadwordCopy(&rec->path[0][i], &corner);
        Vu0SetOrigin(&corner);
        negWeight = -weight;
        corner.x = cosineValue * negWeight;
        corner.y = sineValue * negWeight;
        x2_MMathApplyMatrix(&corner, &matrix, &corner);
        Vu0AddVectorXYZ(&corner, &hermitePoint, &corner);
        QuadwordCopy(&rec->path[1][i], &corner);
        if (i >= 11) {
            weightSpeed *= 0.85f;
            weight += weightSpeed;
        }
    }

    for (k = 0; k < 2; k++) {
        for (i = 0; i < 24; i++) {
            x2_MMathCalcAngle(&rec->path[k + 2][i], &rec->path[k][i], &rec->path[k][i + 1]);
            rec->path_rows[k + 2][i][2] = rec->angle;
        }
        QuadwordCopyT0(&rec->path[k + 2][24], &rec->path[k + 2][23]);
    }
}

void x2_MEfSetPhaseFlags(MEfStepObject *object) {
    MEfStepRecord *record;
    short step;

    record = &object->record;
    if (x2_ov01EffectPauseGet() == 0) {
        step = record->step;
        record->flags_history[0] = 0U;
        if (step < MEF_PHASE_STEPS) {
            record->flags_history[0] = MEF_PHASE_ACTIVE;
            if (step == 0) {
                record->flags_history[0] = MEF_PHASE_START | MEF_PHASE_ACTIVE;
            }
            if (step == MEF_PHASE_STEPS - 1) {
                record->flags_history[0] |= MEF_PHASE_END;
            }
        }
    }
}

/*
 * Draws the stepped trail as triangle strips. Each visible step gives a pair of
 * vertices: the strand's two edge vectors rotated by the step's angles, moved to the
 * step's point and projected; a clipped vertex restarts the strip (ADC on the next two).
 */
void x2_MEfDrawStepTrail(MEfStepObject *object) {
    AlignedVector4 edge[2];
    AlignedVector4 corner;
    Matrix4 matrix;
    MEfGsVertex top;
    MEfGsVertex bottom;
    MEfGsColor colour[2];
    MEfStepRecord *record;
    struct XglCamera *camera;
    Matrix4 *viewMatrix;
    int stripLength;
    int strand;
    int row;
    MGsPacket *packet;
    int cullLeft;
    int step;
    int sample;
    int fade;

    packet = &object->record.packet;
    camera = x2_MEfCamParams.camera;
    viewMatrix = &x2_MEfCamParams.viewMatrix;
    x2_MGsGPInit(packet, 0, 0);
    MEfEmitTrailSetup();
    record = &object->record;

    /* The head of the trail: one strip per strand, fading with the step. */
    for (strand = 0; strand < 4; strand++) {
        stripLength = 0;
        cullLeft = 0;
        MEfEmitStripOpen();
        for (step = 0; step < 12; step++) {
            if ((short)record->flags_history[step] == 0) {
                continue;
            }
            fade = 11 - step;
            colour[0].whole = x2_mefStepHeadColors[0].whole;
            colour[1].whole = x2_mefStepHeadColors[1].whole;
            colour[0].rgba[1] += fade * 8;
            colour[1].rgba[1] += fade;
            colour[0].rgba[2] -= fade * 8;
            colour[1].rgba[2] -= fade * 8;
            if ((record->flags_history[step] & (MEF_PHASE_START | MEF_PHASE_END)) != 0) {
                colour[0].rgba[3] = colour[1].rgba[3] = 0;
                Vu0SetOrigin(&edge[0]);
                Vu0SetOrigin(&edge[1]);
            } else if (step == 11) {
                colour[0].rgba[3] = colour[1].rgba[3] = 0;
                QuadwordCopy(&edge[0], &x2_mefStepEndInnerEdgeVectors[strand]);
                QuadwordCopy(&edge[1], &x2_mefStepEndOuterEdgeVectors[strand]);
            } else {
                QuadwordCopy(&edge[0], &x2_mefStepBodyInnerEdgeVectors[strand]);
                QuadwordCopy(&edge[1], &x2_mefStepBodyOuterEdgeVectors[strand]);
            }
            x2_MMathRotateMatrixYXZ(&matrix, 0, &record->path[2][step]);
            Vu0MMathSetTranslation(matrix, &record->path[0][step]);
            x2_MMathApplyMatrix(&corner, &matrix, &edge[0]);
            if (x2_MMathRotTransPersClip(&top.vector, camera, viewMatrix, &corner) != 0) {
                cullLeft = 2;
            } else if (cullLeft != 0) {
                cullLeft--;
                top.words[3] = MEF_GS_XYZ_ADC;
            }
            x2_MMathApplyMatrix(&corner, &matrix, &edge[1]);
            if (x2_MMathRotTransPersClip(&bottom.vector, camera, viewMatrix, &corner) != 0) {
                cullLeft = 2;
            } else if (cullLeft != 0) {
                cullLeft--;
                bottom.words[3] = MEF_GS_XYZ_ADC;
            }
            MEfEmitStripPair(&colour[0], &top, &colour[1], &bottom);
            stripLength++;
        }
        MEfEmitStripClose(stripLength);
    }

    /* The tail: both rows of the path, with four samples between the points of steps 22 and 23. */
    for (row = 0; row < 2; row++) {
        for (strand = 0; strand < 4; strand++) {
            MEfEmitStripOpen();
            cullLeft = 0;
            stripLength = 0;
            for (step = 10; step < 25; step++) {
                if ((short)record->flags_history[step] == 0) {
                    continue;
                }
                colour[1].whole = x2_mefStepTailColors[1].whole;
                colour[0].whole = x2_mefStepTailColors[0].whole;
                colour[1].rgba[1] -= step - 10;
                if ((record->flags_history[step] & (MEF_PHASE_START | MEF_PHASE_END)) != 0) {
                    colour[0].rgba[3] = colour[1].rgba[3] = 0;
                    Vu0SetOrigin(&edge[0]);
                    Vu0SetOrigin(&edge[1]);
                } else if (step == 10) {
                    colour[0].rgba[3] = colour[1].rgba[3] = 0;
                } else {
                    QuadwordCopy(&edge[0], &x2_mefStepEndInnerEdgeVectors[strand]);
                    QuadwordCopy(&edge[1], &x2_mefStepEndOuterEdgeVectors[strand]);
                }
                x2_MMathRotateMatrixYXZ(&matrix, 0, &record->path[2 + row][step]);
                for (sample = 0; sample < 4 && (sample == 0 || (step == 22 || step == 23)); sample++) {
                    x2_MMathVectorInterpolation(&corner, &record->path[row][step], &record->path[row][step + 1],
                                             (float)sample * 0.25f);
                    Vu0MMathSetTranslation(matrix, &corner);
                    x2_MMathApplyMatrix(&corner, &matrix, &edge[0]);
                    if (x2_MMathRotTransPersClip(&top.vector, camera, viewMatrix, &corner) != 0) {
                        cullLeft = 2;
                    } else if (cullLeft != 0) {
                        cullLeft--;
                        top.words[3] = MEF_GS_XYZ_ADC;
                    }
                    x2_MMathApplyMatrix(&corner, &matrix, &edge[1]);
                    if (x2_MMathRotTransPersClip(&bottom.vector, camera, viewMatrix, &corner) != 0) {
                        cullLeft = 2;
                    } else if (cullLeft != 0) {
                        cullLeft--;
                        bottom.words[3] = MEF_GS_XYZ_ADC;
                    }
                    MEfEmitStripPair(&colour[0], &top, &colour[1], &bottom);
                    stripLength++;
                }
            }
            MEfEmitStripClose(stripLength);
        }
    }
    x2_MGsGPTerm(&record->packet);
}

void x2_MEfAdvanceStep(MEfStepObject *object) {
    MEfStepRecord *record;
    unsigned short *shiftSlot;
    int shiftsLeft;
    int next_step;

    record = &object->record;
    if (x2_ov01EffectPauseGet() != 0) {
        return;
    }
    shiftsLeft = 24;
    shiftSlot = &record->flags_history[24];
    do {
        shiftsLeft -= 1;
        *shiftSlot = shiftSlot[-1];
        shiftSlot -= 1;
    } while (shiftsLeft > 0);
    next_step = (unsigned short)record->step + 1;
    record->step = next_step;
    if ((short)next_step >= 0x37) {
        x2_MSeObjRequestFree(object);
    }
}

/* The path step object: the same head as MEfStepObject, with the path block. */
typedef struct MEfPathObject {
    unsigned short flags; /* MSeObj.flags */
    unsigned char unmodeled_02[2];
    unsigned int imageMapper;     /* MSeObj.imageMapper */
    void (*flags_callback)();     /* MSeObj.modeProc[0] */
    void (*modeProc1)();          /* MSeObj.modeProc[1], not set by this effect */
    void (*draw_callback)();      /* MSeObj.modeProc[2] */
    void (*advance_callback)();   /* MSeObj.modeProc[3] */
    unsigned char unmodeled_18[8];
    MEfPathRecord record; /* MSeObj.entry */
} MEfPathObject;

_Static_assert(offsetof(MEfPathObject, flags_callback) == offsetof(MSeObj, modeProc), "callbacks are modeProc");
_Static_assert(offsetof(MEfPathObject, record) == offsetof(MSeObj, entry), "the block starts at MSeObj.entry");
_Static_assert(sizeof(MEfPathObject) <= sizeof(MSeObj), "the effect object fits in an MSeObj");

void x2_MEfSetPathPhaseFlags(MEfPathObject *object);
void x2_MEfDrawPathStepTrail(MEfPathObject *object);
void x2_MEfAdvanceStepShort(MEfPathObject *object);

/*
 * Creator of the path step: clears the step and the history, takes the actor
 * frame, clears both sampled rows and starts each at the frame origin, samples
 * the path, then installs the flags, draw and advance callbacks. Returns 1.
 */
/* PORT: the path step's trail moves on its track as the stepped trail on its path. */
static const MSeShownValues mefPathShownValues[] = {
    {offsetof(MEfPathObject, record.track[0]), 19, MSE_SHOWN_TRAIL_POINTS},
    {offsetof(MEfPathObject, record.track[1]), 19, MSE_SHOWN_TRAIL_POINTS},
    {offsetof(MEfPathObject, record.track[2]), 19, MSE_SHOWN_TRAIL_ANGLES},
    {offsetof(MEfPathObject, record.track[3]), 19, MSE_SHOWN_TRAIL_ANGLES},
};
static const MSeShownForm mefPathShownForm = {mefPathShownValues, 4, offsetof(MEfPathObject, record.step)};

int x2_MEfCreatePathStep(MEfPathObject *object) {
    MEfPathRecord *record;
    Vector4 *trackRows;

    record = &object->record;
    trackRows = object->record.track[0];
    record->step = 0;
    x2_MEfStartPathFromActor(record);
    memset(record->history, 0, sizeof(record->history));
    memset(trackRows, 0, sizeof(record->track[0]) * 2);
    QuadwordCopy(trackRows, &object->record.origin);
    QuadwordCopyT0(object->record.track[1], &object->record.origin);
    x2_MEfSamplePathTrack(record);
    x2_MGsGPInit(&record->packet, 0, 0);
    object->flags_callback = x2_MEfSetPathPhaseFlags;
    object->draw_callback = x2_MEfDrawPathStepTrail;
    object->advance_callback = x2_MEfAdvanceStepShort;
    x2_MSeObjShowForm(object, &mefPathShownForm);
    return 1;
}

/* Path step set-up: samples the actor's matrix, moves the offset point into it, and fills the four curve points on a
 * circle around that point. */
void x2_MEfStartPathFromActor(MEfPathRecord *record) {
    unsigned short randomBits;
    int i;
    Matrix4 matrix;
    Vector4 point;
    Vector4 cosine;
    Vector4 sine;
    float angleStep;
    Vector4 *from;
    Vector4 *to;
    float angle;
    float scale;
    Vector4 *out;
    MEfPathCurve *curve = &x2_mefPathCurve.curve;

    x2_MSeGetActorMatrix(&matrix, record->entry.owner, record->entry.ownerPart);
    x2_MMathApplyMatrix(&point, &matrix, &record->entry.offset);
    Vu0MMathSetTranslation(matrix, &point);
    QuadwordCopyMatrixT0(record->matrix, matrix);
    Vu0MMathCopyPoint(&record->origin, matrix[3]);
    angle = x2_MMathMakeRandom2PI();
    angleStep = 0.10471976f;
    record->angle = angle;
    randomBits = x2_xglSRand();
    if ((randomBits & 1) == 0) {
        angleStep = -0.10471976f;
    }
    scale = x2_MMathMakeRandom() + 0.05f;
    x2_MEfHermitePathInit(curve, MEF_CURVE_POINTS);
    for (i = 0; i < MEF_CURVE_POINTS; i++) {
        out = &curve->points[i];
        Vu0SetOrigin(&point);
        Vu0Cos(cosine.x, angle);
        point.x = cosine.x * x2_mefPathCornerRadiusTable[i] * scale;
        Vu0Sin(sine.x, angle);
        point.y = sine.x * x2_mefPathCornerRadiusTable[i] * scale;
        point.z = x2_mefPathCornerDepthTable[i];
        x2_MMathApplyMatrix(out, &matrix, &point);
        angle = angle + angleStep;
    }
}

void x2_MEfSamplePathTrack(MEfPathRecord *record) {
    Matrix4 matrix;
    Vector4 point;
    Vector4 entry;
    Vector4 sine;
    Vector4 cosine;
    float angle;
    float sineValue;
    float cosineValue;
    float distance;
    float spacing;
    Vector4 *from;
    Vector4 *to;
    float sixth;
    float damp;
    int perSegment;
    int i;
    MEfPathCurve *curve;
    int segment;
    int sampleInSegment;
    int row;
    MEfPathRecord *rec;

    rec = record;
    curve = &x2_mefPathCurve.curve;
    angle = x2_MMathMakeRandom2PI();
    distance = 0.0f;
    spacing = 2.0f;
    Vu0Sin(sineValue, angle);
    sine.x = sineValue;
    Vu0Cos(cosineValue, angle);
    cosine.x = cosineValue;
    QuadwordCopyMatrixT0(matrix, rec->matrix);
    Vu0MMathSetTranslation(matrix, &x2_MMathUnitVector);
    sixth = 1.0f / 6.0f;
    damp = 0.85f;
    for (i = 0, perSegment = 6; i < 19; i++) {
        segment = i / perSegment;
        sampleInSegment = i % perSegment;
        if (segment == 3) {
            segment = 2;
            sampleInSegment = 6;
        }
        x2_MMathCalcHermiteKeyPrm(curve, segment);
        x2_MMathCalcHermiteKey(&point, curve, segment, (float)sampleInSegment * sixth);
        Vu0SetOrigin(&entry);
        entry.x = cosineValue * distance;
        entry.y = sineValue * distance;
        x2_MMathApplyMatrix(&entry, &matrix, &entry);
        Vu0AddVectorXYZ(&entry, &point, &entry);
        QuadwordCopy(&rec->track[0][i], &entry);
        Vu0SetOrigin(&entry);
        entry.x = cosineValue * -distance;
        entry.y = sineValue * -distance;
        x2_MMathApplyMatrix(&entry, &matrix, &entry);
        Vu0AddVectorXYZ(&entry, &point, &entry);
        QuadwordCopy(&rec->track[1][i], &entry);
        if (i >= 9) {
            spacing = spacing * damp;
            distance = distance + spacing;
        }
    }
    for (row = 0; row < 2; row++) {
        for (i = 0; i < 18; i++) {
            x2_MMathCalcAngle(&rec->track[row + 2][i], &rec->track[row][i], &rec->track[row][i + 1]);
            rec->track[row + 2][i].z = rec->angle;
        }
        QuadwordCopyT0(&rec->track[row + 2][18], &rec->track[row + 2][17]);
    }
}

/* MEfSetPhaseFlags for the path step: the same sweep over its history[0]. */
void x2_MEfSetPathPhaseFlags(MEfPathObject *object) {
    MEfPathRecord *record;
    short step;

    record = &object->record;
    if (x2_ov01EffectPauseGet() == 0) {
        step = record->step;
        record->history[0] = 0U;
        if (step < MEF_PHASE_STEPS) {
            record->history[0] = MEF_PHASE_ACTIVE;
            if (step == 0) {
                record->history[0] = MEF_PHASE_START | MEF_PHASE_ACTIVE;
            }
            if (step == MEF_PHASE_STEPS - 1) {
                record->history[0] |= MEF_PHASE_END;
            }
        }
    }
}

/* Colour templates and per-strand edge vectors of the path trail (the layout of MEfDrawStepTrail's tables). */
extern const MEfGsColor x2_mefPathHeadColors[2];
extern const MEfGsColor x2_mefPathTailColors[2];
extern const DoublewordAlignedVector4 x2_mefPathBodyInnerEdgeVectors[4];
extern const DoublewordAlignedVector4 x2_mefPathBodyOuterEdgeVectors[4];
extern const DoublewordAlignedVector4 x2_mefPathEndInnerEdgeVectors[4];
extern const DoublewordAlignedVector4 x2_mefPathEndOuterEdgeVectors[4];

/* Draws the path trail the way MEfDrawStepTrail draws the stepped one, over its 19-step record. */
void x2_MEfDrawPathStepTrail(MEfPathObject *object) {
    AlignedVector4 edge[2];
    AlignedVector4 corner;
    Matrix4 matrix;
    MEfGsVertex top;
    MEfGsVertex bottom;
    MEfGsColor colour[2];
    MEfPathRecord *record;
    struct XglCamera *camera;
    Matrix4 *viewMatrix;
    int stripLength;
    int strand;
    int row;
    MGsPacket *packet;
    int cullLeft;
    int step;
    int sample;
    int fade;

    packet = &object->record.packet;
    camera = x2_MEfCamParams.camera;
    viewMatrix = &x2_MEfCamParams.viewMatrix;
    x2_MGsGPInit(packet, 0, 0);
    MEfEmitTrailSetup();
    record = &object->record;

    /* The head of the trail: one strip per strand, fading with the step. */
    for (strand = 0; strand < 4; strand++) {
        stripLength = 0;
        cullLeft = 0;
        MEfEmitStripOpen();
        for (step = 0; step < 10; step++) {
            if ((short)record->history[step] == 0) {
                continue;
            }
            fade = 9 - step;
            colour[0].whole = x2_mefPathHeadColors[0].whole;
            colour[1].whole = x2_mefPathHeadColors[1].whole;
            colour[0].rgba[1] += fade * 8;
            colour[1].rgba[1] += fade;
            colour[0].rgba[2] -= fade * 8;
            colour[1].rgba[2] -= fade * 8;
            if ((record->history[step] & (MEF_PHASE_START | MEF_PHASE_END)) != 0) {
                colour[0].rgba[3] = colour[1].rgba[3] = 0;
                Vu0SetOrigin(&edge[0]);
                Vu0SetOrigin(&edge[1]);
            } else if (step == 9) {
                colour[0].rgba[3] = colour[1].rgba[3] = 0;
                QuadwordCopy(&edge[0], &x2_mefPathEndInnerEdgeVectors[strand]);
                QuadwordCopy(&edge[1], &x2_mefPathEndOuterEdgeVectors[strand]);
            } else {
                QuadwordCopy(&edge[0], &x2_mefPathBodyInnerEdgeVectors[strand]);
                QuadwordCopy(&edge[1], &x2_mefPathBodyOuterEdgeVectors[strand]);
            }
            x2_MMathRotateMatrixYXZ(&matrix, 0, &record->track[2][step]);
            Vu0MMathSetTranslation(matrix, &record->track[0][step]);
            x2_MMathApplyMatrix(&corner, &matrix, &edge[0]);
            if (x2_MMathRotTransPersClip(&top.vector, camera, viewMatrix, &corner) != 0) {
                cullLeft = 2;
            } else if (cullLeft != 0) {
                cullLeft--;
                top.words[3] = MEF_GS_XYZ_ADC;
            }
            x2_MMathApplyMatrix(&corner, &matrix, &edge[1]);
            if (x2_MMathRotTransPersClip(&bottom.vector, camera, viewMatrix, &corner) != 0) {
                cullLeft = 2;
            } else if (cullLeft != 0) {
                cullLeft--;
                bottom.words[3] = MEF_GS_XYZ_ADC;
            }
            MEfEmitStripPair(&colour[0], &top, &colour[1], &bottom);
            stripLength++;
        }
        MEfEmitStripClose(stripLength);
    }

    /* The tail: both rows of the path, with four samples between the points of steps 16 and 17. */
    for (row = 0; row < 2; row++) {
        for (strand = 0; strand < 4; strand++) {
            MEfEmitStripOpen();
            cullLeft = 0;
            stripLength = 0;
            for (step = 8; step < 19; step++) {
                if ((short)record->history[step] == 0) {
                    continue;
                }
                colour[1].whole = x2_mefPathTailColors[1].whole;
                colour[0].whole = x2_mefPathTailColors[0].whole;
                colour[1].rgba[1] -= step - 8;
                if ((record->history[step] & (MEF_PHASE_START | MEF_PHASE_END)) != 0) {
                    colour[0].rgba[3] = colour[1].rgba[3] = 0;
                    Vu0SetOrigin(&edge[0]);
                    Vu0SetOrigin(&edge[1]);
                } else if (step == 8) {
                    colour[0].rgba[3] = colour[1].rgba[3] = 0;
                } else {
                    QuadwordCopy(&edge[0], &x2_mefPathEndInnerEdgeVectors[strand]);
                    QuadwordCopy(&edge[1], &x2_mefPathEndOuterEdgeVectors[strand]);
                }
                x2_MMathRotateMatrixYXZ(&matrix, 0, &record->track[2 + row][step]);
                for (sample = 0; sample < 4 && (sample == 0 || (step == 16 || step == 17)); sample++) {
                    x2_MMathVectorInterpolation(&corner, &record->track[row][step], &record->track[row][step + 1],
                                             (float)sample * 0.25f);
                    Vu0MMathSetTranslation(matrix, &corner);
                    x2_MMathApplyMatrix(&corner, &matrix, &edge[0]);
                    if (x2_MMathRotTransPersClip(&top.vector, camera, viewMatrix, &corner) != 0) {
                        cullLeft = 2;
                    } else if (cullLeft != 0) {
                        cullLeft--;
                        top.words[3] = MEF_GS_XYZ_ADC;
                    }
                    x2_MMathApplyMatrix(&corner, &matrix, &edge[1]);
                    if (x2_MMathRotTransPersClip(&bottom.vector, camera, viewMatrix, &corner) != 0) {
                        cullLeft = 2;
                    } else if (cullLeft != 0) {
                        cullLeft--;
                        bottom.words[3] = MEF_GS_XYZ_ADC;
                    }
                    MEfEmitStripPair(&colour[0], &top, &colour[1], &bottom);
                    stripLength++;
                }
            }
            MEfEmitStripClose(stripLength);
        }
    }
    x2_MGsGPTerm(&record->packet);
}

/*
 * The advance callback of the path step. Returns unless ov01EffectPauseGet reports 0. Otherwise shifts
 * history[0..17] up by one entry, advances the step counter, and calls MSeObjRequestFree once the
 * incremented step reaches 0x31.
 */
void x2_MEfAdvanceStepShort(MEfPathObject *object) {
    int shiftIndex;
    short next_step;
    MEfPathRecord *record;

    record = &object->record;
    if (x2_ov01EffectPauseGet() != 0) {
        return;
    }
    shiftIndex = 18;
    do {
        record->history[shiftIndex] = record->history[shiftIndex - 1];
        shiftIndex -= 1;
    } while (shiftIndex > 0);
    next_step = (short)((unsigned short)record->step + 1);
    record->step = (short)((unsigned short)record->step + 1);
    if (next_step >= 0x31) {
        x2_MSeObjRequestFree(object);
    }
}

/* Read-only tables of the step and path trails (original .rodata), in address order. */
/* Corner table of the vertex-2 corners: four corner bearings, then the two corner words. */
const MEfCornerTable x2_MEfVertex2CornerTable = {
    {{0.0f, 1.5707964f, 4.712389f, 3.1415927f}},
    {0},
    {0x400000003f800000ULL, 0x3f80000040400000ULL},
};

const float x2_mefWaitQuaternion[4] = {-4.0f, 3.0f, -2.0f, 1.0f};
const float x2_mefStepCornerRadiusTable[4] = {0.0f, 5.0f, 7.0f, 8.0f};
const float x2_mefStepCornerDepthTable[4] = {0.0f, 1.6f, 8.0f, 20.0f};
const MEfGsColor x2_mefStepHeadColors[2] = {{rgba : {0x10, 0x30, 0xa0, 0xff}}, {rgba : {0x00, 0x10, 0x80, 0xff}}};
const DoublewordAlignedVector4 x2_mefStepBodyInnerEdgeVectors[4] = {
    {-0.005f, 0.0f, 0.0f, 1.0f}, {0.0f, -0.005f, 0.0f, 1.0f}, {0.005f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.005f, 0.0f, 1.0f}};
const DoublewordAlignedVector4 x2_mefStepBodyOuterEdgeVectors[4] = {
    {0.06f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.06f, 0.0f, 1.0f}, {-0.06f, 0.0f, 0.0f, 1.0f}, {0.0f, -0.06f, 0.0f, 1.0f}};
const MEfGsColor x2_mefStepTailColors[2] = {{rgba : {0x10, 0x30, 0xa0, 0xff}}, {rgba : {0x00, 0x10, 0x80, 0xff}}};
const DoublewordAlignedVector4 x2_mefStepEndInnerEdgeVectors[4] = {
    {-0.003f, 0.0f, 0.0f, 1.0f}, {0.0f, -0.003f, 0.0f, 1.0f}, {0.003f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.003f, 0.0f, 1.0f}};
const DoublewordAlignedVector4 x2_mefStepEndOuterEdgeVectors[4] = {
    {0.03f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.03f, 0.0f, 1.0f}, {-0.03f, 0.0f, 0.0f, 1.0f}, {0.0f, -0.03f, 0.0f, 1.0f}};
const float x2_mefPathCornerRadiusTable[4] = {0.0f, 30.0f, 42.0f, 48.0f};
const float x2_mefPathCornerDepthTable[4] = {0.0f, 30.4f, 152.0f, 380.0f};
const MEfGsColor x2_mefPathHeadColors[2] = {{rgba : {0x10, 0x30, 0xa0, 0xff}}, {rgba : {0x00, 0x10, 0x80, 0xff}}};
const DoublewordAlignedVector4 x2_mefPathBodyInnerEdgeVectors[4] = {
    {-0.03f, 0.0f, 0.0f, 1.0f}, {0.0f, -0.03f, 0.0f, 1.0f}, {0.03f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.03f, 0.0f, 1.0f}};
const DoublewordAlignedVector4 x2_mefPathBodyOuterEdgeVectors[4] = {
    {0.32f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.32f, 0.0f, 1.0f}, {-0.32f, 0.0f, 0.0f, 1.0f}, {0.0f, -0.32f, 0.0f, 1.0f}};
const MEfGsColor x2_mefPathTailColors[2] = {{rgba : {0x10, 0x30, 0xa0, 0xff}}, {rgba : {0x00, 0x10, 0x80, 0xff}}};
const DoublewordAlignedVector4 x2_mefPathEndInnerEdgeVectors[4] = {
    {-0.015f, 0.0f, 0.0f, 1.0f}, {0.0f, -0.015f, 0.0f, 1.0f}, {0.015f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.015f, 0.0f, 1.0f}};
const DoublewordAlignedVector4 x2_mefPathEndOuterEdgeVectors[4] = {
    {0.17f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.17f, 0.0f, 1.0f}, {-0.17f, 0.0f, 0.0f, 1.0f}, {0.0f, -0.17f, 0.0f, 1.0f}};

/* mefPathCurve: 8192 bytes of zero storage, shared with the other path TUs. */
MEfPathCurveObject x2_mefPathCurve = {0};
