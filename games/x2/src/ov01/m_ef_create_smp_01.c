#include "common.h"

#include "shared.h"
#include "ov01/m_ef.h"
#include "main/m_math.h"

#include "quadword.h"

#include "ov01/m_gs.h"

#include "main/m_se_obj.h"

#include "vu0_macro.h"
#include "ov01/m_ef_draw.h"

#include <stddef.h>

/* The path curve samples: ring[0..28] hold them, ring[29..57] the directions between them. */
#define MEF_PATH_SAMPLES 29
/* The smoke: nine trails of five points each, newest trail first. */
#define MEF_SMOKE_TRAILS 9
#define MEF_SMOKE_POINTS 5
/* A trail frees its effect at this tick count. */
#define MEF_TRAIL_LIFETIME_TICKS 0x26

/*
 * The trail block, from MSeObj.entry on. It starts with the fire request MSeFire copied in: the owner actor and part
 * (the first actor) and the target actor and part (the second actor). Then the GS packet, a 16-bit tick count, two
 * samples and a ring of samples indexed by the tick count.
 */
typedef struct TrailBlock {
    MSeFireEntry entry;
    MGsPacket packet;
    unsigned short ticks;
    AlignedVector4 sample;
    AlignedVector4 prevSample;
    AlignedVector4 ring[58];
    short smokeActive[MEF_SMOKE_TRAILS]; /* one flag per smoke trail */
    AlignedVector4 smokePoints[MEF_SMOKE_TRAILS][MEF_SMOKE_POINTS]; /* trail 0 is the newest */
    float smokeAngles[MEF_SMOKE_TRAILS][MEF_SMOKE_POINTS];
} TrailBlock;

/* The MSe object (MSeObj, main/m_se_obj.h) as MEfCreateTepodon uses it: resourceType is MSeObj.imageMapper, the
 * callbacks are modeProc[0] (step), modeProc[1] (drawModel), modeProc[2] (draw) and modeProc[3] (advance), and the
 * block takes the place of MSeObj.entry and the bytes after it. The checks below keep the two layouts together. */
typedef struct TrailHost {
    unsigned short flags;
    unsigned char unmodeled_02[2];
    unsigned int resourceType;
    void (*step)(struct TrailHost *);
    void (*drawModel)(struct TrailHost *);
    void (*draw)(struct TrailHost *);
    void (*advance)(struct TrailHost *);
    unsigned char unmodeled_18[8];
    TrailBlock block;
} TrailHost;

_Static_assert(offsetof(TrailHost, resourceType) == offsetof(MSeObj, imageMapper), "resourceType is imageMapper");
_Static_assert(offsetof(TrailHost, step) == offsetof(MSeObj, modeProc[0]), "trail step is modeProc[0]");
_Static_assert(offsetof(TrailHost, drawModel) == offsetof(MSeObj, modeProc[1]), "trail drawModel is modeProc[1]");
_Static_assert(offsetof(TrailHost, draw) == offsetof(MSeObj, modeProc[2]), "trail draw is modeProc[2]");
_Static_assert(offsetof(TrailHost, advance) == offsetof(MSeObj, modeProc[3]), "trail advance is modeProc[3]");
_Static_assert(offsetof(TrailHost, block) == offsetof(MSeObj, entry), "the trail block starts at the entry");
_Static_assert(sizeof(TrailHost) <= sizeof(MSeObj), "the trail object fits an MSe object");

/* The ST and Q words of the four corners of a textured quad (m_gs.c). */
extern const Quadword x2_McEfSTQtbl[4];

/* The scale of the trail model: a quarter across, half along. */
static const Vector4 mefTrailModelScale = {0.25f, 0.25f, 0.5f, 1.0f};

void x2_MEfBuildTepodonArcKeys(TrailBlock *work);
void x2_MEfFillTepodonSamples(TrailBlock *block);
void x2_updateSmoke(TrailHost *object);
void x2_MEfDrawTepodonModel(TrailHost *object);
void x2_MEfDrawRotatedQuads(TrailHost *object);
void x2_MEfAdvanceTepodon(TrailHost *host);

/*
 * Creates the Tepodon trail (fire type 5): the curve runs from the first actor to the
 * second one, whose end is pushed sideways by a random angle and a signed
 * random distance; the trail rings and the smoke are cleared, the path is
 * sampled, and both samples start at the first actor.
 */
int x2_MEfCreateTepodon(TrailHost *object) {
    TrailBlock *block;
    MEfSmokePathCurve *curve;
    AlignedVector4 *startControl;
    AlignedVector4 *endControl;
    AlignedVector4 *sampleDest;
    AlignedVector4 *prevSampleDest;
    AlignedVector4 cosine;
    AlignedVector4 sine;
    float pushAngle;
    float pushDistance;

    curve = &x2_mefPathCurve.smoke;
    block = &object->block;
    startControl = &curve->startControl;
    block->ticks = 0;
    x2_MEfGetActorCoord(startControl, block->entry.owner, block->entry.ownerPart);
    endControl = &curve->endControl;
    x2_MEfGetActorCoord(endControl, block->entry.target, block->entry.targetPart);
    pushAngle = x2_MMathMakeRandomPI();
    pushDistance = x2_MMathMakeRandomSigned() * 2.0f;
    Vu0Cos(cosine.x, pushAngle);
    endControl->x += cosine.x * pushDistance;
    Vu0Sin(sine.x, pushAngle);
    curve->endAxes[1] += sine.x * pushDistance;
    x2_MSeGetActorMatrix(&curve->actorMatrix, block->entry.owner, block->entry.ownerPart);
    memset(block->ring, 0, MEF_PATH_SAMPLES * sizeof(AlignedVector4));
    memset(&block->ring[MEF_PATH_SAMPLES], 0, MEF_PATH_SAMPLES * sizeof(AlignedVector4));
    memset(block->smokeActive, 0, sizeof(block->smokeActive));
    memset(block->smokePoints, 0, sizeof(block->smokePoints));
    memset(block->smokeAngles, 0, sizeof(block->smokeAngles));
    x2_MEfBuildTepodonArcKeys(block);
    x2_MEfFillTepodonSamples(block);
    sampleDest = &block->sample;
    QuadwordCopy(sampleDest, startControl);
    prevSampleDest = &block->prevSample;
    QuadwordCopy(prevSampleDest, startControl);
    x2_MGsGPInit(&block->packet, 0, 0);
    object->step = x2_updateSmoke;
    object->drawModel = x2_MEfDrawTepodonModel;
    object->draw = x2_MEfDrawRotatedQuads;
    object->advance = x2_MEfAdvanceTepodon;
    return 1;
}

/*
 * Lays out the five keys of the arc between the two control points: the ends
 * are the controls themselves, the three inner keys sit at 3%, 15% and 40% of
 * the way, lifted by 1.6, 3.0 and 2.8.
 */
void x2_MEfBuildTepodonArcKeys(TrailBlock *work) {
    MEfSmokePathCurve *curve;
    Vector4 *startControl;
    Vector4 *endControl;
    Vector4 *firstKey;
    Vector4 *lastKey;

    curve = &x2_mefPathCurve.smoke;
    x2_MEfHermitePathInit(&curve->head, 5);
    startControl = &curve->startControl;
    firstKey = &curve->head.points[0];
    QuadwordCopy(firstKey, startControl);
    lastKey = &curve->head.points[4];
    endControl = &curve->endControl;
    QuadwordCopy(lastKey, endControl);
    x2_MMathVectorInterpolation(&curve->head.points[1], startControl, endControl, 0.03f);
    curve->head.points[1].y += 1.6f;
    x2_MMathVectorInterpolation(&curve->head.points[2], startControl, endControl, 0.15f);
    curve->head.points[2].y += 3.0f;
    x2_MMathVectorInterpolation(&curve->head.points[3], startControl, endControl, 0.4f);
    curve->head.points[3].y += 2.8f;
}

/*
 * Samples the Tepodon path into 29 points (Hermite keys at 1/7 steps, the
 * last one the end of segment 3) and the 28 directions between neighbours; the
 * last direction repeats. Samples and directions fill the block's ring.
 */
void x2_MEfFillTepodonSamples(TrailBlock *block) {
    MEfSmokePathCurve *curve;
    Matrix4 frame;
    AlignedVector4 sample;
    AlignedVector4 *sampleSource;
    AlignedVector4 *finalSlot;
    AlignedVector4 *angleSlot;
    AlignedVector4 *direction;
    int index;
    int segment;
    int step;
    int perSegment;

    curve = &x2_mefPathCurve.smoke;
    QuadwordCopyMatrixT0(&frame, &curve->actorMatrix);
    Vu0MMathSetTranslation(&frame, &x2_MMathUnitVector);
    sampleSource = &sample;
    index = 0;
    perSegment = 7;
    for (; index < MEF_PATH_SAMPLES; index++) {
        segment = index / perSegment;
        step = index % perSegment;
        if (segment == 4) {
            segment = 3;
            step = 7;
        }
        x2_MMathCalcHermiteKeyPrm(&curve->head, segment);
        x2_MMathCalcHermiteKey(&sample, &curve->head, segment, (float)step * (1.0f / 7.0f));
        QuadwordCopy(&block->ring[index], &sample);
    }
    for (index = 0; index < 28; index++) {
        direction = &sample;
        x2_MMathCalcAngle(direction, &block->ring[index], &block->ring[index + 1]);
        angleSlot = &block->ring[MEF_PATH_SAMPLES + index];
        QuadwordCopy(angleSlot, direction);
    }
    finalSlot = &block->ring[MEF_PATH_SAMPLES + 28];
    QuadwordCopy(finalSlot, sampleSource);
}

/*
 * Ages the nine smoke trails by one slot and, while the step is below 29,
 * emits a new trail of five points jittered along the step from the previous
 * sample to the current one, each with a random angle.
 */
void x2_updateSmoke(TrailHost *object) {
    TrailBlock *block;
    AlignedVector4 offset;
    Matrix4 frame;
    int tick;
    int trail;
    int point;

    block = &object->block;
    tick = (short)block->ticks;
    if (x2_ov01EffectPauseGet() != 0) {
        return;
    }
    for (trail = 8; trail > 0; trail--) {
        block->smokeActive[trail] = block->smokeActive[trail - 1];
        for (point = 0; point < MEF_SMOKE_POINTS; point++) {
            QuadwordCopyT0(&block->smokePoints[trail][point], &block->smokePoints[trail - 1][point]);
            block->smokeAngles[trail][point] = block->smokeAngles[trail - 1][point];
        }
    }
    block->smokeActive[0] = 0;
    if (tick < MEF_PATH_SAMPLES) {
        block->smokeActive[0] = 1;
        for (point = 0; point < MEF_SMOKE_POINTS; point++) {
            x2_MMathVectorInterpolation(&offset, &block->sample, &block->prevSample,
                                     (float)point / (float)MEF_SMOKE_POINTS);
            x2_MMathRotateMatrixYXZ(&frame, 0, &block->ring[MEF_PATH_SAMPLES + tick]);
            Vu0MMathSetTranslation(frame, &offset);
            Vu0SetOrigin(&offset);
            offset.x = x2_MMathMakeRandom() * 0.06f - 0.03f;
            offset.y = x2_MMathMakeRandom() * 0.06f - 0.03f;
            x2_MMathApplyMatrix(&block->smokePoints[0][point], &frame, &offset);
            block->smokeAngles[0][point] = x2_MMathMakeRandom2PI();
        }
    }
}

void x2_MEfDrawTepodonModel(TrailHost *object) {
    TrailBlock *block;
    Matrix4 drawMatrix;
    SvTexParam texParam;
    short ticks;

    block = &object->block;
    ticks = block->ticks;
    if (ticks < MEF_PATH_SAMPLES) {
        x2_svGetPrmFromName("tepodon.pxy", object->resourceType, &texParam);
        x2_MMathRotateMatrixYXZ(&drawMatrix, 0, &block->ring[MEF_PATH_SAMPLES + ticks]);
        x2_MMathScaleMatrix(&drawMatrix, &drawMatrix, &mefTrailModelScale);
        Vu0MMathSetTranslation(drawMatrix, &block->ring[ticks]);
        x2_nmlModelSetTexture(texParam.companionData);
        x2_nmlModelSetDrawMatrix(drawMatrix);
        x2_pxySubmitModel(texParam.primaryData);
    }
}

/* The drawing of the smoke (m_ef_draw.h). */
static MEfDraw mefSmokeDraw;

/* The original's TEX1_1 (linear filtering when magnified and minified) and CLAMP_1 (S and T clamped) of the smoke. */
#define MEF_SMOKE_TEX1 0x60
#define MEF_SMOKE_CLAMP 5

/* The state of the smoke: alpha test (a pixel of alpha 0 is not drawn), depth test greater or equal, linear
 * filtering, the texture clamped at its edges, no depth write, additive blending by the source alpha
 * ((Cs - 0) * As + Cd), the original's TEST_1, TEX1_1, CLAMP_1, ZBUF_1 and ALPHA_1 values. */
static void smokeEmitState(void) {
    mefDrawSetup(&mefSmokeDraw, MEF_GS_TEST_1_ATE_ATST_GREATER_ZGEQUAL, MEF_GS_ZBUF_1_NO_DEPTH_WRITE,
                 MEF_GS_ALPHA_1_ADDITIVE);
    mefDrawSetTextureMode(&mefSmokeDraw, MEF_SMOKE_TEX1, MEF_SMOKE_CLAMP);
}

/* One square of smoke: the four corners MEfMake4Vertex2 projected, in strip order, with the texture positions of
 * stq (S and T of 0.0 or 1.0), in the colour color, drawn as a blended, textured strip (the original's PRIM 0x54)
 * with the picture tex0 names ("kemuri01_.bmp" of the effect's resources, svGetPrmFromName). */
static void smokeEmitQuad(u64 tex0, const MEfGsColor *color, const Quadword stq[4], const Vector4 corners[4]) {
    float st[4][2];

    mefDrawStTable(st, stq);
    mefDrawTexturedSquare(&mefSmokeDraw, tex0, corners, (const float (*)[2])st, color->rgba);
}

/*
 * Draws the smoke: the GS state, then one textured strip of four corners for each visible point of each active
 * trail (X1 fnSMP01_DP000).
 */
void x2_MEfDrawRotatedQuads(TrailHost *object) {
    /* RGBAQ of each smoke trail, newest first: grey that loses a little alpha at both ends (X1 coltbl). */
    static const MEfGsColor coltbl[MEF_SMOKE_TRAILS] = {
        {{0x80, 0x80, 0x80, 0x78}}, {{0x80, 0x80, 0x80, 0x80}}, {{0x80, 0x80, 0x80, 0x80}},
        {{0x80, 0x80, 0x80, 0x80}}, {{0x80, 0x80, 0x80, 0x80}}, {{0x80, 0x80, 0x80, 0x80}},
        {{0x80, 0x80, 0x80, 0x80}}, {{0x80, 0x80, 0x80, 0x78}}, {{0x80, 0x80, 0x80, 0x70}},
    };
    /* Quad size of each smoke trail: the smoke grows as it ages and shrinks on the last step (X1 sztbl). */
    static const float sztbl[MEF_SMOKE_TRAILS] = {0.1f, 0.13f, 0.16f, 0.18f, 0.2f, 0.22f, 0.24f, 0.26f, 0.22f};
    TrailBlock *block;
    int trail;
    AlignedVector4 corners[4];
    SvTexParam texParam;
    const MEfGsColor *rgbaq;
    int point;

    x2_svGetPrmFromName("kemuri01_.bmp", 0, &texParam);
    x2_MGsGPInit(&object->block.packet, 0, 0);
    smokeEmitState();
    /* Emit the textured strip of each active smoke trail. */
    block = &object->block;
    for (trail = 0; trail < MEF_SMOKE_TRAILS; trail++) {
        if (block->smokeActive[trail] != 0) {
            rgbaq = &coltbl[trail];
            for (point = 0; point < MEF_SMOKE_POINTS; point++) {
                if (x2_MEfMake4Vertex2(corners, &block->smokePoints[trail][point], sztbl[trail],
                                    block->smokeAngles[trail][point]) == 0) {
                    smokeEmitQuad(texParam.tex0, rgbaq, x2_McEfSTQtbl, corners);
                }
            }
        }
    }
    x2_MGsGPTerm(&block->packet);
}

void x2_MEfAdvanceTepodon(TrailHost *host) {
    TrailBlock *block;
    int ticks;

    block = &host->block;
    if (x2_ov01EffectPauseGet() != 0) {
        return;
    }
    ticks = block->ticks + 1;
    block->ticks = ticks;
    if ((short)ticks < MEF_PATH_SAMPLES) {
        QuadwordCopy(&block->prevSample, &block->sample);
        QuadwordCopy(&block->sample, &block->ring[(short)ticks]);
    }
    if ((short)ticks >= MEF_TRAIL_LIFETIME_TICKS) {
        x2_MSeObjRequestFree(host);
    }
}
