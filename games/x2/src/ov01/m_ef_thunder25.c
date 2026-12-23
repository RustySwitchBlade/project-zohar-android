/* The path effect functions, from MEfCreateThunder25. */

#include "common.h"

#include "shared.h"
#include "main/m_math.h"
#include "ov01/m_ef.h"
#include "ov01/m_ef_thunder25.h"

#include "quadword.h"

#include "ov01/m_gs.h"

#include "vu0_macro.h"

#include "main/m_se_obj.h"
#include "main/sm_initilize.h"
#include "main/sef.h"
#include "main/xgl_thread.h"
#include "ov01/m_ef_draw.h"

/* GS register addresses and values of the effect packets. */
#define MEF_GS_TEXTURED_STRIP_TAG 0x302A400000008000
#define MEF_GS_TEXTURED_STRIP_REGS 0x512
/* Samples of the 25-sample path; the tick count at which its effect ends. */
#define MEF_PATH_SAMPLES 25
#define MEF_PATH_LIFETIME_TICKS 0x1C

/* A packed RGBAQ quadword (R, G, B, A in words 0 to 3; Q 0). */
#define MEF_RGBAQ(r, g, b, a) (((Quadword)(a) << 96) | ((Quadword)(b) << 64) | ((Quadword)(g) << 32) | (Quadword)(r))

/* The path block of the effect object (MSeObj, main/m_se_obj.h) from its entry on: the request MSeFire copied in
 * (link and linkPart give the first actor and its coordinate, target and targetPart the second), the GS packet, the
 * two end points, a transform matrix and the 25 Hermite samples. */
typedef struct MEfThunder25Block {
    MSeFireEntry entry; /* +0x00 */
    MGsPacket gsPacket; /* +0x40: the GS packet MGsGPInit prepares */
    u16 ticks;          /* +0x54: frames since creation */
    Vector4 firstPoint;  /* +0x60 */
    Vector4 secondPoint; /* +0x70 */
    Matrix4 matrix;      /* +0x80 */
    Vector4 samples[25]; /* +0xC0 */
} MEfThunder25Block;

/* The pooled path effect: the head of MSeObj with three of its mode callbacks typed for this object, then the
 * block. */
typedef struct MEfThunder25Effect {
    unsigned short flags; /* +0x00: MSeObj.flags */
    unsigned char unmodeled_02[2];
    int paramName; /* +0x04: MSeObj.imageMapper, the svGetPrmFromName type argument */
    void (*unusedCallback)(struct MEfThunder25Effect *); /* +0x08: MSeObj.modeProc[0], not set */
    void (*drawCallback)(struct MEfThunder25Effect *);   /* +0x0C: the spark models */
    void (*updateCallback)(struct MEfThunder25Effect *); /* +0x10: the GS packet */
    void (*tickCallback)(struct MEfThunder25Effect *);   /* +0x14 */
    unsigned char unmodeled_18[8];
    MEfThunder25Block block; /* +0x20: MSeObj.entry */
} MEfThunder25Effect;

_Static_assert(offsetof(MEfThunder25Effect, paramName) == offsetof(MSeObj, imageMapper), "paramName is imageMapper");
_Static_assert(offsetof(MEfThunder25Effect, unusedCallback) == offsetof(MSeObj, modeProc), "callbacks are modeProc");
_Static_assert(offsetof(MEfThunder25Effect, block) == offsetof(MSeObj, entry), "the block starts at MSeObj.entry");
_Static_assert(sizeof(MEfThunder25Effect) <= sizeof(MSeObj), "the effect object fits in an MSeObj");

/* The ST coordinates of the four corners of a textured quad (m_gs.c). */
extern const Quadword x2_McEfSTQtbl[4];

int x2_MEfAppendThunderQuad25(MGsPacket *packet, u64 *texture, Vector4 *point, float size);

extern float x2_mefSampleJitter25[];
extern float x2_mefQuadSize25[];

void x2_MEfBuildThunder25Record(MEfThunder25Block *block);
void x2_MEfFillThunderSamples25(MEfThunder25Block *block);
void x2_MEfDrawThunderSparks25(MEfThunder25Effect *object);
void x2_MEfDrawThunderQuads25(MEfThunder25Effect *object);
void x2_MEfAdvanceThunder25(MEfThunder25Effect *object);

int x2_MEfCreateThunder25(MEfThunder25Effect *object) {
    MEfThunder25Block *block;

    block = &object->block;
    block->ticks = 0;
    x2_MEfGetActorCoord(&block->firstPoint, block->entry.link, block->entry.linkPart);
    x2_MEfGetActorCoord(&block->secondPoint, block->entry.target, block->entry.targetPart);
    x2_sefActorMulLocalVector(block->entry.target, block->entry.targetPart, &block->secondPoint, 1);
    x2_MSeGetActorMatrix(&block->matrix, block->entry.link, block->entry.linkPart);
    memset(block->samples, 0, sizeof(block->samples));
    x2_MEfBuildThunder25Record(block);
    x2_MEfFillThunderSamples25(block);
    x2_MGsGPInit(&block->gsPacket, 0, 0);
    object->drawCallback = x2_MEfDrawThunderSparks25;
    object->updateCallback = x2_MEfDrawThunderQuads25;
    object->tickCallback = x2_MEfAdvanceThunder25;
    return 1;
}

void x2_MEfBuildThunder25Record(MEfThunder25Block *block) {
    MEfPathCurve *curve;
    AlignedVector4 offset;
    AlignedVector4 angles;
    AlignedVector4 endAngles;
    Matrix4 rotation;

    curve = &x2_mefPathCurve.curve;
    x2_MEfHermitePathInit(curve, 4);
    curve->points[0] = block->firstPoint;
    curve->points[3] = block->secondPoint;
    Vu0SetOrigin(&offset);
    offset.z = x2_MMathCalcDist(&block->firstPoint, &block->secondPoint) * 0.333333f;
    x2_MMathApplyMatrix(&curve->points[1], &block->matrix, &offset);
    x2_MMathCalcAngle(&angles, &curve->points[0], &curve->points[1]);
    x2_MMathCalcAngle(&endAngles, &curve->points[1], &curve->points[3]);
    x2_MMathVectorInterpolation(&angles, &angles, &endAngles, 0.5f);
    x2_MMathRotateMatrixYX(&rotation, 0, &angles);
    /* Row 3 of the rotation: the middle point with w = 1. */
    rotation[3][0] = curve->points[1].x;
    rotation[3][1] = curve->points[1].y;
    rotation[3][2] = curve->points[1].z;
    rotation[3][3] = 1.0f;
    Vu0SetOrigin(&offset);
    offset.z = x2_MMathCalcDist(&curve->points[1], &curve->points[3]) * 0.5f;
    x2_MMathApplyMatrix(&curve->points[2], &rotation, &offset);
}

void x2_MEfFillThunderSamples25(MEfThunder25Block *block) {
    MEfPathCurve *curve;
    Matrix4 matrix;
    AlignedVector4 sample;
    Vector4 *store;
    int index;
    int segment;
    int step;

    curve = &x2_mefPathCurve.curve;
    QuadwordCopyMatrixT0(&matrix, &block->matrix);
    /* Row 3 of the matrix: the unit vector with w = 1. */
    matrix[3][0] = x2_MMathUnitVector.x;
    matrix[3][1] = x2_MMathUnitVector.y;
    matrix[3][2] = x2_MMathUnitVector.z;
    matrix[3][3] = 1.0f;
    for (index = 0; index < 25; index++) {
        segment = index / 8;
        step = index % 8;
        if (segment == 3) {
            segment = 2;
            step = 8;
        }
        x2_MMathCalcHermiteKeyPrm(curve, segment);
        x2_MMathCalcHermiteKey(&sample, curve, segment, (float)step * 0.125f);
        store = block->samples + index;
        /* The samples lie in the effect's own memory, which is not aligned to 16 bytes here. */
        memcpy(store, &sample, sizeof(sample));
    }
}

/* Drawing of the path effect's squares (m_ef_draw.h). */
static MEfDraw mefThunder25Draw;

/*
 * The state of the squares from the original's register values: test (alpha test greater than 0, depth test
 * greater or equal), tex1 (96: linear filtering), clamp (5: the texture clamped in S and T), zbuf (the depth write
 * masked) and alpha (MEF_GS_ALPHA_1_ADDITIVE_FIX: (Cs - 0) * As + Cd, additive by the source alpha; its FIX of 0x80
 * is not selected).
 */
static void mefThunderEmitSetup(u64 test, u64 tex1, u64 clamp, u64 zbuf, u64 alpha) {
    mefDrawSetup(&mefThunder25Draw, test, zbuf, alpha);
    mefDrawSetTextureMode(&mefThunder25Draw, tex1, clamp);
}

/*
 * One textured square: the four corners verts[i] MEfMake4Vertex2 projected, in strip order, with the texture
 * positions of st (S and T of 0.0 or 1.0) and the colour colour, drawn as a blended, textured strip (the original's
 * PRIM 0x54) with the picture tex0 names ("sh_hikari.bmp" of the effect's resources, svGetPrmFromName).
 */
static void mefThunderEmitQuad(u64 tex0, const Quadword st[4], Quadword colour, const Vector4 verts[4]) {
    float corners[4][2];
    unsigned int rgba[4];

    mefDrawStTable(corners, st);
    memcpy(rgba, &colour, sizeof(rgba));
    mefDrawTexturedSquare(&mefThunder25Draw, tex0, verts, (const float (*)[2])corners, rgba);
}

/* PORT: per-logic-frame random cache for draw runs so intermediate high-FPS frames do not
 * advance the global MT19937 RNG or flicker sparks/quads. */
#define MEF_THUNDER25_CACHE_MAX 128

typedef struct MEfThunder25SparkCache {
    const MEfThunder25Effect *object;
    Vector4 angles[10];
    float scale[10];
} MEfThunder25SparkCache;

typedef struct MEfThunder25QuadCache {
    const MEfThunder25Effect *object;
    float jitter[8][3];
    float angle[8];
    unsigned char valid[8];
} MEfThunder25QuadCache;

static MEfThunder25SparkCache mefThunder25SparkCache[MEF_THUNDER25_CACHE_MAX];
static uint64_t mefThunder25SparkLogic = ~(uint64_t)0;
static int mefThunder25SparkCount;

static MEfThunder25QuadCache mefThunder25QuadCache[MEF_THUNDER25_CACHE_MAX];
static uint64_t mefThunder25QuadLogic = ~(uint64_t)0;
static int mefThunder25QuadCount;

static int mefAppendThunderQuad25WithAngle(MGsPacket *packet, u64 *texture, Vector4 *point, float size, float angle) {
    /* RGBAQ of the quad: grey at half alpha. */
    static const Quadword quadColor = MEF_RGBAQ(0x80, 0x80, 0x80, 0x40);
    Vector4 verts[4];
    Quadword color;
    int culled;

    (void)packet;
    culled = x2_MEfMake4Vertex2(verts, point, size, angle);
    color = quadColor;
    if (culled != 0) {
        return 0;
    }
    mefThunderEmitQuad(*texture, x2_McEfSTQtbl, color, verts);
    return 1;
}

/*
 * Draws one textured quad around a point: a randomly turned square of the given size, with the texture setting
 * and the four corners (ST, a fixed half-alpha grey, XYZ). Returns 0 when the quad is culled.
 */
int x2_MEfAppendThunderQuad25(MGsPacket *packet, u64 *texture, Vector4 *point, float size) {
    return mefAppendThunderQuad25WithAngle(packet, texture, point, size, x2_MMathMakeRandom2PI());
}

void x2_MEfDrawThunderSparks25(MEfThunder25Effect *object) {
    MEfThunder25Block *block;
    Vector4 angles;
    Matrix4 rotation;
    SvTexParam param;
    MEfThunder25SparkCache *cache = 0;
    const uint64_t logic = x2_xglStepPictureLogicFrame();
    int i;
    int j;

    block = &object->block;
    if ((short)block->ticks < MEF_PATH_SAMPLES) {
        if (!x2_StepDrawRun) {
            if (mefThunder25SparkLogic != logic) {
                mefThunder25SparkLogic = logic;
                mefThunder25SparkCount = 0;
            }
            if (mefThunder25SparkCount < MEF_THUNDER25_CACHE_MAX) {
                cache = &mefThunder25SparkCache[mefThunder25SparkCount++];
                cache->object = object;
            }
        } else if (mefThunder25SparkLogic == logic) {
            for (i = 0; i < mefThunder25SparkCount; i++) {
                if (mefThunder25SparkCache[i].object == object) {
                    cache = &mefThunder25SparkCache[i];
                    break;
                }
            }
        }
        x2_svGetPrmFromName("de_thun01.pxy", 0, &param);
        for (i = 0; i < 6; i++) {
            float scale;

            if (!x2_StepDrawRun) {
                x2_MEfMakeRandomVector(&angles);
                scale = x2_MMathMakeRandom() * 0.3f + 0.5f;
                if (cache != 0) {
                    cache->angles[i] = angles;
                    cache->scale[i] = scale;
                }
            } else if (cache != 0) {
                angles = cache->angles[i];
                scale = cache->scale[i];
            } else {
                memset(&angles, 0, sizeof(angles));
                scale = 0.5f;
            }
            x2_MMathRotateMatrixXYZ(&rotation, 0, &angles);
            x2_MMathScaleMatrixRotS(&rotation, &rotation, scale);
            /* Row 3 of the matrix: the sample of the current tick with w = 1. */
            rotation[3][0] = block->samples[(short)block->ticks].x;
            rotation[3][1] = block->samples[(short)block->ticks].y;
            rotation[3][2] = block->samples[(short)block->ticks].z;
            rotation[3][3] = 1.0f;
            x2_nmlModelSetTexture(param.companionData);
            x2_nmlModelSetDrawMatrix(rotation);
            x2_nmlModelSetStencilAlpha(x2_mefSparkStencilAlpha25);
            x2_nmlModelSetStencil(1);
            x2_pxySubmitModel(param.primaryData);
        }
        x2_svGetPrmFromName("tex_thun01.pxy", object->paramName, &param);
        for (j = 0; j < 4; j++) {
            float scale;

            if (!x2_StepDrawRun) {
                x2_MEfMakeRandomVector(&angles);
                scale = x2_MMathMakeRandom() * 0.3f + 0.4f;
                if (cache != 0) {
                    cache->angles[6 + j] = angles;
                    cache->scale[6 + j] = scale;
                }
            } else if (cache != 0) {
                angles = cache->angles[6 + j];
                scale = cache->scale[6 + j];
            } else {
                memset(&angles, 0, sizeof(angles));
                scale = 0.4f;
            }
            x2_MMathRotateMatrixXYZ(&rotation, 0, &angles);
            x2_MMathScaleMatrixRotS(&rotation, &rotation, scale);
            /* Row 3 of the matrix: the sample of the current tick with w = 1. */
            rotation[3][0] = block->samples[(short)block->ticks].x;
            rotation[3][1] = block->samples[(short)block->ticks].y;
            rotation[3][2] = block->samples[(short)block->ticks].z;
            rotation[3][3] = 1.0f;
            x2_nmlModelSetTexture(param.companionData);
            x2_nmlModelSetDrawMatrix(rotation);
            x2_nmlModelSetStencilAlpha(x2_mefSparkStencilAlpha25);
            x2_nmlModelSetStencil(1);
            x2_pxySubmitModel(param.primaryData);
        }
    }
}

/*
 * Draws the path effect's samples as textured quads: the packet opens with
 * five A+D settings, then each in-range sample of the last four steps adds
 * two jittered quads (MEfAppendThunderQuad25) before the packet is flushed.
 */
void x2_MEfDrawThunderQuads25(MEfThunder25Effect *object) {
    MEfThunder25Block *block;
    MGsPacket *packet;
    AlignedVector4 point;
    SvTexParam param;
    Vector4 *sample;
    MEfThunder25QuadCache *cache = 0;
    const uint64_t logic = x2_xglStepPictureLogicFrame();
    int layer;
    int sampleIndex;
    int quad;

    block = &object->block;
    packet = &block->gsPacket;
    if (!x2_StepDrawRun) {
        if (mefThunder25QuadLogic != logic) {
            mefThunder25QuadLogic = logic;
            mefThunder25QuadCount = 0;
        }
        if (mefThunder25QuadCount < MEF_THUNDER25_CACHE_MAX) {
            cache = &mefThunder25QuadCache[mefThunder25QuadCount++];
            cache->object = object;
            memset(cache->valid, 0, sizeof(cache->valid));
        }
    } else if (mefThunder25QuadLogic == logic) {
        for (layer = 0; layer < mefThunder25QuadCount; layer++) {
            if (mefThunder25QuadCache[layer].object == object) {
                cache = &mefThunder25QuadCache[layer];
                break;
            }
        }
    }
    x2_MGsGPInit(packet, 0, 0);
    mefThunderEmitSetup(MEF_GS_TEST_1_ATE_ATST_GREATER_ZGEQUAL, 96, 5, MEF_GS_ZBUF_1_NO_DEPTH_WRITE,
                        MEF_GS_ALPHA_1_ADDITIVE_FIX);
    x2_svGetPrmFromName("sh_hikari.bmp", object->paramName, &param);

    for (layer = 0; layer < 4; layer++) {
        sampleIndex = (short)block->ticks - layer;
        if ((unsigned int)sampleIndex < MEF_PATH_SAMPLES) {
            sample = &block->samples[sampleIndex];
            for (quad = 0; quad < 2; quad++) {
                const int slot = layer * 2 + quad;
                float jx, jy, jz, angle;

                point = *sample;
                if (!x2_StepDrawRun) {
                    jx = x2_MMathMakeRandomSigned();
                    jy = x2_MMathMakeRandomSigned();
                    jz = x2_MMathMakeRandomSigned();
                    angle = x2_MMathMakeRandom2PI();
                    if (cache != 0) {
                        cache->jitter[slot][0] = jx;
                        cache->jitter[slot][1] = jy;
                        cache->jitter[slot][2] = jz;
                        cache->angle[slot] = angle;
                        cache->valid[slot] = 1;
                    }
                } else if (cache != 0 && cache->valid[slot]) {
                    jx = cache->jitter[slot][0];
                    jy = cache->jitter[slot][1];
                    jz = cache->jitter[slot][2];
                    angle = cache->angle[slot];
                } else {
                    jx = jy = jz = angle = 0.0f;
                }
                point.x += jx * x2_mefSampleJitter25[layer];
                point.y += jy * x2_mefSampleJitter25[layer];
                point.z += jz * x2_mefSampleJitter25[layer];
                mefAppendThunderQuad25WithAngle(&block->gsPacket, &param.tex0, &point, x2_mefQuadSize25[layer], angle);
            }
        }
    }
    x2_MGsGPTerm(&block->gsPacket);
}

void x2_MEfAdvanceThunder25(MEfThunder25Effect *object) {
    MEfThunder25Block *block;
    int ticks;

    block = &object->block;
    if (x2_ov01EffectPauseGet() != 0) {
        return;
    }
    ticks = block->ticks + 1;
    block->ticks = ticks;
    if ((short)ticks >= MEF_PATH_LIFETIME_TICKS) {
        x2_MSeObjRequestFree(object);
    }
}

/* Path-effect tables of the 25-sample effect: the spark stencil alpha, the sample jitter and the quad sizes. */
long long x2_mefSparkStencilAlpha25 = 0x48;

float x2_mefSampleJitter25[4] = {0.05f, 0.04f, 0.03f, 0.02f};

float x2_mefQuadSize25[4] = {1.0f, 0.55f, 0.35f, 0.2f};
