#include "common.h"
#include "x2_frame.h"
#include "x2_draw.h"
#include "shared.h"
#include "main/nml_model_set.h"
#include "main/xgl_thread.h"
#include "main/pxy_frame_alpha.h"
#include "main/pxy_packet_state.h"
#include "main/TiWater.h"
#include "main/pxy_shadow.h"
#include "main/xgl_2.h"
#include "main/xgl_camera.h"
#include "main/xgl_light.h"
#include "main/xgl_studio.h"
#include "main/gr_screen.h"
#include "x2_nml.h"
#include "x2_freecam.h"
#include "main/xgl_render.h"
#include "main/nml_packet_add.h"
#include "main/pxy_profile.h"
#include "main/face_point.h"
#include "main/cur_matrix_asm.h"
#include "main/model_calc_clip.h"
#include <stdint.h>


/* Quadword helpers of the end of this file. */
void x2_xglVectorCopy_001CC998(void *destination, const void *source);
void x2_xglMatrixCopy_001CC9C4(Matrix4 destination, Matrix4 source);
void x2_xglVectorAddXYZ_001CCA30(void *dst, void *first, void *second);
void x2_xglVectorSubXYZ_001CCA68(void *dst, void *minuend, void *subtrahend);

typedef unsigned int XglQuadword __attribute__((mode(TI)));

typedef union GsTag {
    u64 value;
    u32 words[2];
} GsTag;

#define NML_MAP_SHADOW_PARTS_MAX 8

/* pxySetClipPlaneWithAngle fills it (at most two entries, five quadwords allocated). It is the PxyClipPlanes of a
 * packet with float-array rows: indexing a row as v[i] folds the field offset into the address the way the original
 * does, a vector member does not (pxyClipPlanes, the table under construction, is the only user). */
typedef struct PxyPlaneTable {
    Vector4Elements plane[2]; /* +0x00: plane normal and distance */
    Vector4Elements angle[2]; /* +0x20: rotX, rotY, then the next rotX, rotY */
} PxyPlaneTable;

/* A 0x20-byte range of parts: [0] opaque, [1] translucent. */
typedef struct PxyPartRange {
    u8 unk00[0x14];
    int first; /* +0x14 */
    int count; /* +0x18 */
    u8 unk1C[4];
} PxyPartRange;

/* Address of a table inside the pxy file image: header + byte offset. */
#define PXY_HEADER_AT(header, offset) ((char *)(header) + (offset))

#define PXY_SLOT_COUNT 4 /* ring of recently drawn packets */

typedef struct PxySlot {
    PxyPacket *packet;
    int batch;
    int translucentBatch;
    int unk0C;
} PxySlot;

/* One best-value record of a flags-0x10 pxy header (pxyState +0x560, stride 16).
   pxyEvaluateTracks stores the index and count words through the word view, which
   the original addresses as index * 16 + word offset from pxyState. */
enum { PXY_BEST_WORD_INDEX = 1, PXY_BEST_WORD_COUNT = 2 };
typedef union PxyBestRecord {
    struct {
        float best; /* +0x00 */
        int index;  /* +0x04 */
        int count;  /* +0x08 */
        int unk0C;  /* +0x0c: not read here */
    };
    int words[4];
    u64 doublewords[2]; /* the records are doubleword aligned */
} PxyBestRecord;



#define pxyDrawWork (&x2_pxyDrawWork)
/* The picture buffers and the size of the picture, from the render state. */
#define sRenderDisplayBase x2_sRender.display_buffer_base
#define sRenderFrameBase x2_sRender.vram.work_buffer_base
#define sRenderTextureBase x2_sRender.vram.texture_base
#define sRenderDepthBase x2_sRender.vram.depth_base
#define sRenderPsm x2_sRender.reso.frame_psm
#define cameraScreenWidth x2_sRender.reso.frame_width
#define cameraScreenHeight x2_sRender.reso.frame_height
#define PXY_BATCH_MAX 0x100
#define PXY_OPAQUE_ENTRY_END 0x1000      /* end of the opaque draw-entry range */
#define PXY_TRANSLUCENT_ENTRY_END 0x1A00 /* end of the translucent draw-entry range */
#define PXY_SHADOW_QUADWORDS 0x36        /* size of a PxyShadow in quadwords */
/* Bits of the per-part flag bytes (PxyPacket.partFlags). */
#define PXY_PART_VISIBLE 0x80 /* set for every part when the model is entered */
#define PXY_PART_MERGED 0x40  /* translucent part already attached to the previous entry */
#define PXY_PART_LOD_MASK 0xF /* level-of-detail bits tested for header flag 1 */

typedef struct PxySortEntry {
    u8 unk00[0xC];
    s16 matrix; /* +0x0c */
    s16 key;    /* +0x0e */
} PxySortEntry;

typedef struct PxySortItem {
    Vector4 position;
    s16 start; /* +0x10 */
    s16 count;
    s16 key;
    s16 matrix;
    float depth; /* +0x18 */
    u8 unk1C[4];
} PxySortItem;

typedef struct PxySortGroup {
    int count;
    s16 start;      /* +0x04 */
    s16 entryCount; /* +0x06 */
    u8 unk08[8];
    PxySortItem items[32];   /* +0x10 */
    PxySortItem *sorted[32]; /* +0x410 */
} PxySortGroup;

typedef struct PxySortWork {
    PxySortGroup groups[8];
    int groupCount; /* +0x2480 */
    int entryCount;
    PxyDrawEntry *entries;     /* +0x2488 */
    PxySortItem *item;         /* +0x248c */
    PxySortGroup *group;       /* +0x2490 */
    int i;                     /* +0x2494 */
    PxySortEntry *sortEntries; /* +0x2498 */
    PxySortEntry *sortEntry;   /* +0x249c */
    int j;                     /* +0x24a0 */
    PxyDrawEntry *out;         /* +0x24a4 */
    PxySortItem **cursor;      /* +0x24a8 */
    PxySortItem *swapped;      /* +0x24ac */
    Matrix *matrixSet;         /* +0x24b0 */
    Matrix *matrices;          /* +0x24b4 */
    u8 unk24B8[8];
    float matrix[4][4];         /* +0x24c0 */
    Vector4 eye;                /* +0x2500 */
    PxyDrawEntry buffer[0x35E]; /* +0x2510 */
} PxySortWork;

typedef struct PxyHideMask {
    u32 bits[1];
} PxyHideMask;

/* Slot of a render layout store: one 32-bit word read as float or int. */
typedef union {
    float f;
    int i;
} LayoutSlot;

/*
 * Request bits of the layout store's render-status word (LayoutStore +0x250).
 * Each nmlModelSet* setter ORs its own bit; the render entries set the
 * microcode-family bit around nmlPacketAddTransMicrocode.
 */
enum NmlRenderStatus {
    NML_RENDER_FOG = 0x1,           /* fog colour/parameters set (nmlModelSetFogCol, nmlModelSetFogDist, global fog) */
    NML_RENDER_FORCE_VISIBLE = 0x2, /* shadow models and pxyRequestForcedVisibility: camera visibility forced on */
    NML_RENDER_TRANSLUCENT =
        0x4, /* draw the whole model as translucent (nmlModelSetStencil); also set while a fade factor is below 1 */
    NML_RENDER_ZWRITE = 0x8,               /* nmlModelSetZwrite */
    NML_RENDER_HIDDEN = 0x10,              /* not visible in any camera: the model is skipped */
    NML_RENDER_LIGHT_VERTICAL = 0x20,      /* light direction has no x/z component */
    NML_RENDER_UPLOAD_POINT_LIGHTS = 0x40, /* upload the point lights (nmlModelSetHumanModel) */
    NML_RENDER_STENCIL_ALPHA = 0x80,       /* nmlModelSetStencilAlpha */
    NML_RENDER_ANIM_TIME = 0x100,          /* pxySetAnimTime: animation time overridden */
    NML_RENDER_FOG_WHITE = 0x400,          /* pxySetFogWhite: fog forced to white, full strength */
    NML_RENDER_PART_MATRICES = 0x800,     /* always visible, drawn with the per-part matrices (nmlModelSetTexProreal) */
    NML_RENDER_POINT_LIGHT = 0x1000,      /* nmlModelSetPointLight */
    NML_RENDER_CLIP_PLANE_ANGLE = 0x2000, /* pxySetClipPlaneWithAngle */
    NML_RENDER_CLIP_PLANE_PAIR = 0x4000,  /* pxyAddClipPlanePair */
    NML_RENDER_CLIP_PLANE_MASKED = 0x8000,  /* pxySetClipPlaneMasked */
    NML_RENDER_MAP_ENTRY = 0x10000,         /* nmlModelSetMapEntry / SetShadowMapEntry */
    NML_RENDER_SOURCE_PASS = 0x20000,       /* the source pass request (pxySetSourceDrawPass) */
    NML_RENDER_TRANSLUCENT_FIRST = 0x40000, /* translucent parts in the first round (pxySetShadowFirstPass) */
    NML_RENDER_SOFT_OUTLINE = 0x80000,      /* the soft outline (nmlModelSetDropPass) */
    NML_RENDER_FACE_MODEL = 0x100000,       /* nmlModelSetFaceModel */
    NML_RENDER_TEXMAP_CIRCLE = 0x200000,
    NML_RENDER_TEXMAP_DROP_CIRCLE = 0x400000,
    NML_RENDER_BACK_CLEAR = 0x800000,  /* group becomes NML_GROUP_BACK_CLEAR */
    NML_RENDER_GLOBAL_FOG = 0x1000000, /* nmlModelSetGlobalFogCol / Dist */
    NML_RENDER_GLOBAL_POINT_LIGHT = 0x2000000
};

/*
 * A loaded model resource.  Its block count is +0x44 and the table at +0xb0
 * holds byte offsets from this record to individual NmlModelBlock records.
 */
typedef struct NmlModel {
    unsigned char unmodeled_000[0x3f];
    signed char unclassified_3f;
    int partCount; /* +0x40 */
    int blockCount;
    int sampleCount; /* +0x48 */
    unsigned char unmodeled_04c[4];
    int weightedMatrixOffset; /* +0x50: byte offset from the model to its weighted matrices */
    unsigned char unmodeled_054[4];
    int weightOffset;        /* +0x58: byte offset from the model to the sample weights */
    int transformOffset;     /* +0x5c: byte offset from the model to the sample transforms */
    u32 geometryTableOffset; /* +0x60: byte offset to the geometry block offset table */
    unsigned char unmodeled_064[8];
    u32 textureSetOffset;     /* +0x6c: byte offset to the model's texture set; 0 = none */
    Vector4 boxMinOffset;     /* +0x70: bounding box corners relative to the placement */
    Vector4 boxMaxOffset;     /* +0x80 */
    Vector4 entryTranslation; /* +0x90; w at +0x9c */
    int unclassified_a0;
    unsigned char unmodeled_0a4[0x0c];
    int blockOffsets[1];
} NmlModel;

/* The same 16 bytes as two doublewords, for the plain ld/sd copies. */
typedef struct NmlQword {
    unsigned long long lo;
    unsigned long long hi;
} NmlQword;

/* A vector on a doubleword boundary: the original copies it with ld/sd. */
typedef union NmlVector4Overlay {
    Vector4 v;
    NmlQword q;
} NmlVector4Overlay;

typedef struct NmlPartPixelAlpha {
    short alpha;
    short partId;
} NmlPartPixelAlpha;

/* One 0x40-byte weighted record: a transform matrix, or the part flags word
 * at +0x1c (matrix[1][3]).  The packet builders send it as four vectors. */
typedef struct NmlPartFlagData {
    unsigned char unmodeled_00[0x1c];
    unsigned int flags; /* +0x1c */
    unsigned char unmodeled_20[0x40 - 0x20];
} NmlPartFlagData;

typedef union NmlWeightedMatrix {
    Matrix4 matrix;
    Vector4 rows[4];
    NmlPartFlagData part;
} NmlWeightedMatrix;

/* +0x1c0 of a layout: the fog colour parcel; the fourth word is the integer
 * fog intensity nmlModelEntry and nmlPacketAddFog store. */
typedef struct NmlFogColor {
    float color[3];
    int intensity;
} NmlFogColor;

typedef union NmlPartsReferenceScratch {
    u64 halves[2];
    Vector4 vector;
    float components[4];
} NmlPartsReferenceScratch;

/*
 * The "proreal" parameter block: the 0x1e0 bytes nmlModelSetProreal builds in
 * s_inProReal (0x95A890 + 0x10B0) and nmlModelEntry copies into the packet with
 * nmlPacketSetAttributeData16N(s_inProReal, 0x1e), storing the packet address
 * it returns in the layout's proreal (ysegfDrawItemNameFrame +0xE8 to +0xF0).
 */
typedef struct NmlProRealParam {
    unsigned char unmodeled_000[0x40];
    Matrix projection_transform;
    Matrix4 normal_transform;
    u32 block_material_data[16];
    unsigned char unmodeled_100[0x1c];
    /*
     * +0x11c: nmlModelSetProreal clears it (yg2PathDrawMainMenu +0x1F4) and the two
     * projection entries set it to 1 immediately after calling that function,
     * nmlModelCalcEntryProjectCircle (ysegfAllocFileBuffer +0x3C) and
     * nmlModelCalcEntryProjectMap (ysegfDrawWindow +0xC0), so it marks a block built
     * for a projected entry.  add_exec_prog reads it to take the projected
     * slot of the "Pro" microcode family instead of the plain one.
     */
    u32 projection_entry;
    unsigned char unmodeled_120[0x10];
    GsTag texture_gs_parameters[2];
    unsigned char unmodeled_140[0x20];
    /* +0x160: the last normal row; the map projection's volume test reads
     * its x and z as the clipping plane normal. */
    union {
        XglQuadword final_normal_row;
        struct {
            float plane_normal_x;
            unsigned char unmodeled_164[4];
            float plane_normal_z;
        };
    };
    unsigned char unmodeled_170[0x20];
    NmlPartsReferenceScratch reference_point; /* +0x190 */
    Vector4 bounds_min;                       /* +0x1a0 */
    Vector4 bounds_max;                       /* +0x1b0 */
    void *texture;                            /* +0x1c0 */
    unsigned char unmodeled_1c4[4];
    u64 alpha; /* +0x1c8 */
} NmlProRealParam;

struct NmlStealthGeometry;

/*
 * The model layout the engine renders from: the single nmlLayoutStore (0x320 bytes) that the nmlModelSet* API fills,
 * plus the per-entry copies nmlModelEntry stores in s_apModelLayout.  The packet builders and the filter renderers read
 * the same record.
 */
union LayoutStore {
    LayoutSlot slots[200];
    unsigned long long qwords[100];
    struct {
        /* +0x0; row 3 w (+0x3c) carries the block material alpha the drop
         * shadow path computes. */
        Matrix4 lightDirection;
        Matrix4 lightColor;   /* +0x40; rows 0-2 are the normal light vectors; row 3 (+0x70) holds the scaffold labels
                               * D_00969E20 and   s_inLayout (+0x78), which no code references */
        Matrix4 place;        /* +0x80 */
        Matrix4 inversePlace; /* +0xc0 */
        Vector4 pointPosition[4]; /* +0x100 */
        Vector4 pointColor[4];    /* +0x140 */
        Matrix4 projectionMatrix; /* +0x180; saved by the circle and map projection paths */
        NmlFogColor fogColor;     /* +0x1c0 */
        Vector4 fogPara;          /* +0x1d0 */
        float filterAlpha;        /* +0x1e0 */
        float filterAmplitude;    /* +0x1e4 */
        unsigned char unmodeled_1e8[8];
        /* +0x1f0: the model centre (w = radius): copied as a projection input,
         * passed to AlphaGroupSortEntry, the circle shadow centre and the
         * stealth filter's fallback sphere. */
        NmlVector4Overlay center;
        Vector4 multiplyColor;   /* +0x200 */
        Vector4 currentPosition; /* +0x210; copied from the weighted position by nmlModelCalcSample */
        float transparency;      /* +0x220; nmlModelSetTransparency (also +0x2c0) */
        float reflTransparency;  /* +0x224; nmlModelSetReflTransparency */
        float defaultBlockAlpha; /* +0x228 */
        float alphaLimit;        /* +0x22c */
        union {
            u32 alphaOptions;
            float alphaOptionsValue;
        }; /* +0x230 */
        unsigned int packetFilterFlags;
        int pixelAlpha;      /* +0x238, full-width pixel-alpha word */
        void *currentMatrix; /* +0x23c; the model matrix nmlModelSetMatrix stores */
        const void *texture; /* +0x240; the texture set nmlModelSetTexture stores */
        int texfunc;         /* +0x244 */
        u64 alpha;           /* +0x248 */
        /*
         * +0x250: the render-status word.  nmlModelSetRenderStatus is the
         * setter that names it, and it ORs the value it is given (yg2PathDrawMainMenu +0x2C8 sets 0x100,
         * yg2PathDrawMainMenu +0x2E8 sets 0x200); the rest of the nmlModelSet* API ORs one request bit each into the
         * same word - nmlModelSetPlace 0x1 (yg2PathDrawDetailPrompt +0x8C), nmlModelSetFogCol 0x2
         * (yg2PathDrawMessagePage +0x88), nmlModelSetStencil 0x4 (yg2PathDrawPathGrid +0x160), nmlModelSetZwrite
         * 0x8 (yg2PathDrawPathGrid +0x180), nmlModelSetLight 0x10 (yg2PathDrawPathGrid +0x288),
         * nmlModelSetToumei 0x20 (yg2PathDrawPathGrid +0x228), nmlModelSetHumanModel 0x40
         * (renderSpriteClutAlpha +0x50), nmlModelSetTexProreal 0x800 (yg2PathDrawMainMenu +0x274),
         * nmlModelSetPointLight 0x1000 (yg2PathDrawFramedImage +0x44), nmlModelSetFogCancel
         * 0x2000 (yg2PathDrawMessagePage +0x3A4), nmlModelSetTexMap 0x4000 (yg2PathDrawCellFrame +0xA8) and
         * nmlModelSetFaceModel 0x100000 (renderSpriteClutAlpha +0x2C).  The three render
         * entries set the bit that picks their microcode family just before
         * calling nmlPacketAddTransMicrocode: nmlModelRenderProreal 0x800
         * (battleResultDrawEntries +0x1C4), nmlModelRenderTexture 0x8000 (battleResultDrawScreen +0x70) and
         * nmlModelRenderDrop 0x80000 (battleResultBuildEntries +0x130).
         */
        u32 render_status;
        NmlModel *model;                     /* +0x254; also how a child entry finds its parent layout */
        NmlWeightedMatrix *weightedMatrices; /* +0x258 */
        unsigned char unmodeled_25c[4];
        /*
         * +0x260: this layout's own proreal block, the packet address
         * nmlModelEntry stores after copying s_inProReal (ysegfDrawItemNameFrame +0xF0).
         */
        NmlProRealParam *proreal;
        /*
         * +0x264: another layout's proreal block, borrowed for the length of
         * one render.  nmlModelRenderProreal stores the entry's own +0x260
         * here (battleResultDrawEntries +0x1DC) and clears it again afterwards (battleResultDrawEntries +0x23C);
         * nmlModelEntry clears it as well (ysegfDrawItemNameFrame +0xF4). add_exec_prog reads it in preference to
         * proreal whenever it is set.
         */
        NmlProRealParam *prorealOverride;
        int texMapMode; /* +0x268; supplied by map and actor shadow setup */
        float textureTransparency;
        int texMapSize;                              /* +0x270 */
        float texMapWeight;                          /* +0x274 */
        int mapShadowPartCount;                      /* +0x278 */
        int window;                                  /* +0x27c; nmlModelSetWindow */
        struct NmlStealthGeometry *stealthParts[10]; /* +0x280 */
        int shadowHeightEnabled;                     /* +0x2a8 */
        float shadowHeight;                          /* +0x2ac */
        /*
         * +0x2b0: the render-level word nmlModelSetRenderLevel ORs its whole
         * argument into (citizenFlagSet +0x4).  nmlModelSetSpecularOff sets bit 1
         * (yg2PathDrawFramedImage +0x70), and nmlModelCalcSpecularClip sets and clears that
         * same bit (yg2PathEaseCursor +0xC0, yg2PathRun +0x9C) and sets bit 4 (yg2PathRun +0x7C).
         */
        unsigned int renderLevel;
        int partPixelAlphaCount;  /* +0x2b4 */
        unsigned char *clipMasks; /* +0x2b8 */
        float specialBlockAlpha;  /* +0x2bc */
        float circleShadowScale;  /* +0x2c0 */
        float circleScale;        /* +0x2c4 */
        int stealthEntryCount;    /* +0x2c8 */
        unsigned char unmodeled_2cc[4];
        NmlPartPixelAlpha partPixelAlpha[4];                     /* +0x2d0 */
        unsigned short mapShadowParts[NML_MAP_SHADOW_PARTS_MAX]; /* +0x2e0 */
        float fogIntensity[4];                                   /* +0x2f0; one fog intensity multiplier per viewport */
        float viewportAlpha[4];
        int viewportFlags[4];
    } fields;
};

typedef union LayoutStore LayoutStore;

/* canon: config/header-canon.json chose src/math/main/spark-cont01-00231d50/nmlModelCalcDropShadow.c over 0 other
 * accepted spellings */

/* nmlFilterStealthMake allocates 31 sixteen-byte records. Its draw consumer
 * witnesses fourteen XYZ records at +0x30 and fourteen UV records at +0x110.
 * Each record is one vector slot: the projection helper writes its integer
 * screen coordinates into the same storage it would hold a float vector in. */
union NmlStealthXYZ {
    Vector4 vector;
    struct {
        int x;
        int y;
        int z;
        int w;
    };
};

union NmlStealthUV {
    Vector4 vector;
    struct {
        int u;
        int v;
        int clipFlags;
        unsigned char unmodeled_0c[4];
    };
};

/*
 * The allocator's 31 sixteen-byte records, including actual endpoint
 * vectors.  The first endpoint's w is the squared camera distance of the
 * part centre; nmlModelEntry depth sorts a layout's stealth parts by it
 * within a sort class.
 */
struct NmlStealthGeometry {
    Vector4 endpoints[2];
    float sortClass;
    unsigned char unmodeled_24[0x0c];
    union NmlStealthXYZ xyz[14];
    union NmlStealthUV uv[14];
};

/*
 * The 16-byte tail of a batch table (PxyBatchTable.unk2000 .. unk200C). The
 * record is doubleword aligned: with a word-aligned record GCC folds the field
 * offset into the pxyState address, the original keeps it as the store offset.
 */
typedef union PxyBatchTableTail {
    struct {
        int unk2000;
        int unk2004;
        int count;
        int unk200C;
    };
    u64 doublewords[2];
} PxyBatchTableTail;

/*
 * pxyState as 16-byte records: batch table i (pxyState + 0x9A0, 0x2010 bytes each)
 * ends at record i * 513 + 0x29A, the index this file's reset addresses its tail by.
 */
typedef struct PxyStateRecords {
    PxyBatchTableTail records[1];
} PxyStateRecords;

/* What the library keeps beside the next-model block and the batch tables. The original had
 * all of it in one stretch of memory with the block in its middle. */
typedef struct PxyState {
    XglLightSet light;              /* the default light */
    PxyBestRecord bestRecords[13];  /* written by pxyEvaluateTracks, read by pxyCalcFogFactors */
    void (*drawCallbacks[16])(int); /* registered by pxyRegisterDrawCallback, called with the camera index */
    struct PxyBatch *overlayBatches[32]; /* batches of header flags 0x81, pxyOverlayBatchCount of them */
    struct PxyBatch *shadowBatches[64];  /* batches of the shadow casters */
    struct PxyBatch *unk820[0xA0];
    PxySlot slots[PXY_SLOT_COUNT];
    PxyHeader *headerList[256]; /* headers of the flags-0x10 search */
} PxyState;

static PxyState pxyState;

/* The next model: the block the setters fill and pxySubmitModel copies (PxyPacket). */
static PxyPacket pxyNext;
#define nmlRenderStatus (*(int *)&pxyNext.renderStatus)
#define pxyActiveCameraIndex pxyNext.camera
#define pxyShadowMode pxyNext.drawMode
#define pxyHideMask pxyNext.hideMask
#define pxyCurrentHeader pxyNext.header
#define pxyPartRanges pxyNext.ranges
#define pxyHeaderTable58 pxyNext.materialTable
#define pxyHeaderTable6C (*(void **)&pxyNext.channelTable)
#define pxyParts pxyNext.parts
#define pxyDefaultPartMatrices pxyNext.defaultPartMatrices
#define pxyDefaultJointMatrices pxyNext.defaultJointMatrices
#define pxyJointMatrices (*(Matrix **)&pxyNext.matrixTable)
#define pxyHeaderTable64 pxyNext.jointBaseMatrices
#define pxyPartVisibilityFlags pxyNext.partFlags
#define pxyTxyBlock pxyNext.textureTable
#define pxyHeaderTable3C (*(void **)&pxyNext.entries)
#define pxyParentHeader pxyNext.parentHeader
#define pxyReflTransparency pxyNext.reflectTransparency
#define pxyTransparency pxyNext.transparency
#define pxyCircleShadowScale pxyNext.circleShadowScale
#define pxyHeaderTable74 pxyNext.trackHeader
#define pxyHeaderTable78 pxyNext.trackTable
#define pxyShadowAlpha pxyNext.shadowAlpha
#define pxyPartMatrices pxyNext.boneMatrices
#define pxyFocusX pxyNext.focusX
#define pxyFocusY pxyNext.focusY
#define pxyGeometryFogFactors (*(void **)&pxyNext.levelTable)
#define pxyCurrentLight pxyNext.light
#define nmlStencilAlphaData pxyNext.stencilAlpha[0]
#define nmlStencilAlphaRegister pxyNext.stencilAlpha[1]
#define pxyCurrentShadow pxyNext.shadow
#define pxyRenderLevel (*(int *)&pxyNext.drawFlags)
#define pxyModelScaleMax pxyNext.modelScaleMax
#define pxyAnimTime pxyNext.animTime
#define pxyClipEnabled pxyNext.clipEnabled
#define pxyShadowPlaneHeight pxyNext.shadowY
#define pxyShadowMatrix pxyNext.shadowMatrix
#define pxyVisibleOverride pxyNext.frameWriteMask
#define pxyMotionGlobalMatrices pxyNext.motionGlobalMatrices
#define pxyClipPlaneCount pxyNext.planeCount
#define pxyClipPlaneMaskedCount (*(u16 *)&pxyNext.clipPlaneMaskedCount)
#define pxyClipPlanes (*(PxyPlaneTable **)&pxyNext.planes)
#define pxyGlobalMatrices pxyNext.globalMatrices
#define pxyClipPlaneMaskedX pxyNext.clipPlaneMaskedTime
#define pxyClipPlaneMask (*(u32 **)&pxyNext.clipPlaneMask)
#define pxyClipPlaneMaskedY pxyNext.clipPlaneMaskedScale
#define pxyClipPlaneMaskedZ pxyNext.clipPlaneMaskedPush
#define pxyShadowHeightLower pxyNext.lowerClipHeight
#define pxySecondPartMask (*(void **)&pxyNext.secondPartMask)
#define pxyShadowHeightUpper pxyNext.upperClipHeight
#define pxyFadeMetric pxyNext.fadeMetric
#define pxyColorIndexSource pxyNext.shadowReceiverParts
#define pxyStateFlags (*(int *)&pxyNext.unmodeled_D4)
#define pxyFadeAlpha pxyNext.fadeAlpha
#define nmlModelDrawMatrix (*(Matrix *)&pxyNext.localMatrix)
#define pxyShadowOffsetX pxyNext.localMatrix[3][0]
#define pxyShadowOffsetY pxyNext.localMatrix[3][1]
#define pxyShadowOffsetZ pxyNext.localMatrix[3][2]
#define nmlModelDrawInverseMatrix pxyNext.worldMatrix
#define pxyModelScale pxyNext.modelScale
#define pxyColorLimitR pxyNext.cameraFog[0]
#define pxyColorLimitG pxyNext.cameraFog[1]
#define pxyColorLimitB pxyNext.cameraFog[2]
#define pxyColorLimitA pxyNext.cameraFog[3]
#define pxyFogColor pxyNext.fogColor
#define pxyFogParams pxyNext.fogParams
#define pxyModelPosition pxyNext.center
#define pxyLatchedActorState pxyNext.preDraw
#define pxyLatchedSecondState pxyNext.postDraw
#define pxyTrackFocusTable pxyNext.unmodeled_1E0

/* The library's own variables. */
static PxyBatchTable pxyBatchTables[2];
static PxyEntry pxyEntryQueue[3048];
static int pxyOverlayBatchCount;
static int pxyShadowBatchCount;
static int pxySeparateBatchCount;
static int pxyExtraBatchCount;
static int pxySlotWriteIndex;
static struct PxyBatch *pxyFirstBatch;
static float nmlModelSortOffset;
static int pxyBatchedModelCount;
static int pxyTrackedHeaderCount;
static int pxyFlags;
static int pxyDrawCallbackCount;
static int pxyAlphaCorrectionFlag;
static void (*pxyDrawCallback)(int);
static int pxyForcedVisibilityRequested;
static int pxyShadowCasterMode;
static int pxyCurrentCamera;
static int pxyDrawPass;
static XglCamera *pxyActiveCamera;
static int pxyEntryGroupMask;
static int pxyEntryCount;
static int pxyFrameCopyRequested;
static int pxyFlushSubmitCount;
static f32 pxyPacketFillPercent;
static f32 pxyPacketBufferPercent;
static int pxyFlushDoneFlag;
static int pxyOpaqueEntryCursor;
static int pxyTranslucentEntryCursor;
static f32 pxyOpaqueEntryUsagePercent;
static f32 pxyTranslucentEntryUsagePercent;
static f32 pxyShadowScale;
static int pxyModelHiddenFlag;
static struct PxyBatch *pxyLastBatch;
static int pxyMom2B04LightFlag;
static DoublewordVector4 pxyBoundSphere;
static AlignedVector4 pxyGlobalFogColor;
static AlignedVector4 pxyGlobalFogPara;
int pxyFreezeAnimation;
/* The seven rows of light slots: a table of 16-byte rows. */
/* 24 vectors, as the original's table (0x180 bytes); the first seven are named below. */
static float pxyLightSlots[24][4];
#define pxyLightSlotTable pxyLightSlots[0][0]
#define pxyLightSlot1Unit pxyLightSlots[1][0]
#define pxyLightSlot2Unit pxyLightSlots[2][0]
#define pxyLightSlot3Unit pxyLightSlots[3][0]
#define pxyLightSlot4Unit pxyLightSlots[4][0]
#define pxyLightSlot5Unit pxyLightSlots[5][0]
#define pxyLightSlot6Unit pxyLightSlots[6][0]

#define PXY_BATCH_TABLE_TAIL(i) pxyBatchTables[i]

/* Declared with 400 entries; the queue is filled up to pxyEntryCount < 3048 (original). */
static PxyDrawEntry pxyDrawEntryTable[6656];
static unsigned char pxyResetWork[48];
static unsigned char pxyCircleShadowTexture[4128];
static unsigned int s_aCircleShadowClut[8];
static int pxyFadeRamp[1024];

/* Empties both batch tables and the batch lists. */
void x2_pxyResetBatchTables(void) {
    int i;

    for (i = 0; i < 2; i++) {
        PXY_BATCH_TABLE_TAIL(i).count = 0;
        PXY_BATCH_TABLE_TAIL(i).unk2000 = 0;
        PXY_BATCH_TABLE_TAIL(i).unk2004 = 0;
        memset(&pxyBatchTables[i], 0, sizeof(pxyBatchTables[i].batches));
    }
    pxySeparateBatchCount = 0;
    pxyOverlayBatchCount = 0;
    pxyShadowBatchCount = 0;
    pxyFirstBatch = 0;
    pxyLastBatch = 0;
    pxyExtraBatchCount = 0;
}

void x2_pxyResetBatchTables(void);

void x2_pxyInitBatchTables(void) {
    x2_pxyResetBatchTables();
}

void x2_pxyResetSlots(void);

void x2_pxyResetSlots(void) {
    int i;

    pxySlotWriteIndex = 0;
    for (i = 0; i < PXY_SLOT_COUNT; i++) {
        pxyState.slots[i].packet = 0;
    }
}

void x2_pxyInitSlots(void) {
    x2_pxyResetSlots();
}

void x2_xglVectorClear(Vector4 *destination);
/* Four words of the camera fog (pxyNext.cameraFog), reset to 0xFF0 = no fog, not colour limits. */

void x2_pxyResetGlobals(void) {
    x2_xglMatrixUnit(nmlModelDrawMatrix.rows);
    x2_xglMatrixUnit(nmlModelDrawInverseMatrix.rows);
    nmlRenderStatus = 0;
    pxyStateFlags = 0;
    pxyShadowMode = 0;
    pxyActiveCameraIndex = 0;
    pxyReflTransparency = 1.0f;
    pxyTransparency = 1.0f;
    pxyCircleShadowScale = 1.0f;
    pxyModelScaleMax = 1.0f;
    pxyModelScale.x = 1.0f;
    pxyModelScale.y = 1.0f;
    pxyModelScale.z = 1.0f;
    pxyModelScale.w = 1.0f;
    pxyColorLimitR = 0xFF0;
    pxyColorLimitG = 0xFF0;
    pxyColorLimitB = 0xFF0;
    pxyColorLimitA = 0xFF0;
    pxyFocusX = 0;
    pxyFocusY = 0;
    pxyRenderLevel = 0;
    pxyVisibleOverride = 0;
    pxyClipPlaneCount = 0;
    pxyShadowHeightUpper = 0.5f;
    pxyShadowHeightLower = -1.0f;
    x2_xglVectorClear(&pxyModelPosition);
    pxyFadeAlpha = 1.0f;
    pxyHideMask = 0;
    pxyCurrentHeader = 0;
    pxyPartRanges = 0;
    pxyHeaderTable58 = 0;
    pxyHeaderTable6C = 0;
    pxyParts = 0;
    pxyDefaultPartMatrices = 0;
    pxyDefaultJointMatrices = 0;
    pxyJointMatrices = 0;
    pxyHeaderTable64 = 0;
    pxyPartVisibilityFlags = 0;
    pxyTxyBlock = 0;
    pxyHeaderTable3C = 0;
    pxyParentHeader = 0;
    pxyHeaderTable74 = 0;
    pxyHeaderTable78 = 0;
    pxyPartMatrices = 0;
    pxyGeometryFogFactors = 0;
    pxyCurrentLight = &pxyState.light;
    pxyCurrentShadow = 0;
    pxyClipEnabled = 0;
    pxyShadowMatrix = 0;
    pxyMotionGlobalMatrices = 0;
    pxyClipPlanes = 0;
    pxyGlobalMatrices = 0;
    pxySecondPartMask = 0;
    pxyClipPlaneMask = 0;
    pxyColorIndexSource = 0;
    pxyLatchedActorState = 0;
    pxyLatchedSecondState = 0;
    nmlModelSortOffset = 0;
    pxyForcedVisibilityRequested = 0;
    pxyShadowScale = 1.0f;
    memset(&pxyResetWork, 0, 0x30);
}

void x2_pxyResetGlobals(void);

void x2_pxyResetCounters(void) {
    x2_pxyResetGlobals();
    pxyBatchedModelCount = 0;
    pxyTrackedHeaderCount = 0;
    pxyShadowCasterMode = 1;
    pxyOpaqueEntryCursor = 0;
    pxyTranslucentEntryCursor = 0x1000;
    pxyMom2B04LightFlag = 0;
}

void x2_pxyResetCounters(void);

void x2_pxyInitCounters(void) {
    x2_pxyResetCounters();
}

extern Vector4 x2_pxyGlobalColor;

void x2_pxyClearEntryTable(void) {
    int i;

    x2_pxyGlobalColor.x = 1.0f;
    x2_pxyGlobalColor.y = 1.0f;
    x2_pxyGlobalColor.z = 1.0f;
    x2_pxyGlobalColor.w = 1.0f;
    pxyEntryCount = 0;
    pxyEntryGroupMask = 0;
    pxyFreezeAnimation = 0;
    for (i = 0; i < 16; i++) {
        pxyState.drawCallbacks[i] = 0;
    }
    pxyDrawCallbackCount = 0;
    pxyFlags = 0;
    pxyDrawCallback = 0;
}

void x2_pxyClearEntryTable(void);
extern int x2_pxyCameraEnable[4];

/*
 * PORT: the settings of a frame of the library that the logic of a logic frame gives (the colour
 * scale, the frame's options, the animation freeze, the shadow casters' mode and the draw
 * callbacks), which every frame begins without. A loop that advances by pieces keeps them when its
 * logic frame's code is done, and a draw run between two logic frames (x2_StepDrawRun) takes them
 * again before it draws.
 */
typedef struct PxyFrameSettings {
    Vector4 globalColor;
    int flags;
    int freezeAnimation;
    int shadowCasterMode;
    void (*drawCallback)(int);
    void (*drawCallbacks[16])(int);
    int drawCallbackCount;
} PxyFrameSettings;
static PxyFrameSettings pxyKeptSettings;

void x2_pxyFrameSettingsKeep(void) {
    int i;

    pxyKeptSettings.globalColor = x2_pxyGlobalColor;
    pxyKeptSettings.flags = pxyFlags;
    pxyKeptSettings.freezeAnimation = pxyFreezeAnimation;
    pxyKeptSettings.shadowCasterMode = pxyShadowCasterMode;
    pxyKeptSettings.drawCallback = pxyDrawCallback;
    for (i = 0; i < 16; i++) {
        pxyKeptSettings.drawCallbacks[i] = pxyState.drawCallbacks[i];
    }
    pxyKeptSettings.drawCallbackCount = pxyDrawCallbackCount;
}

void x2_pxyFrameSettingsAgain(void) {
    int i;

    x2_pxyGlobalColor = pxyKeptSettings.globalColor;
    pxyFlags = pxyKeptSettings.flags;
    pxyFreezeAnimation = pxyKeptSettings.freezeAnimation;
    pxyShadowCasterMode = pxyKeptSettings.shadowCasterMode;
    pxyDrawCallback = pxyKeptSettings.drawCallback;
    for (i = 0; i < 16; i++) {
        pxyState.drawCallbacks[i] = pxyKeptSettings.drawCallbacks[i];
    }
    pxyDrawCallbackCount = pxyKeptSettings.drawCallbackCount;
}

void x2_pxyInitTables(void) {
    x2_pxyCameraEnable[0] = 1;
    x2_pxyCameraEnable[1] = 0;
    x2_pxyCameraEnable[2] = 0;
    x2_pxyCameraEnable[3] = 0;
    x2_xglLightSetDefault(&pxyState.light);
    memset(pxyLightSlots, 0, sizeof(pxyLightSlots));
    pxyLightSlotTable = 1.0f;
    pxyLightSlot1Unit = 1.0f;
    pxyLightSlot2Unit = 1.0f;
    pxyLightSlot3Unit = 1.0f;
    pxyLightSlot4Unit = 1.0f;
    pxyLightSlot5Unit = 1.0f;
    pxyLightSlot6Unit = 1.0f;
    pxyOpaqueEntryUsagePercent = 0;
    pxyTranslucentEntryUsagePercent = 0;
    x2_pxyClearEntryTable();
}

extern int x2_pxyFadeRampOrderTable[];

void x2_pxyBuildFadeRamp(float spread) {
    int *ramp;
    int i;
    float faded;
    float step;

    ramp = pxyFadeRamp;
    faded = 0.0f;
    step = spread;
    ramp[x2_pxyFadeRampOrderTable[0]] = 0x80000000;
    for (i = 1; i < 32; i++) {
        if ((int)faded < 129) {
            ramp[x2_pxyFadeRampOrderTable[i]] = (128 - (int)faded) << 24;
        } else {
            ramp[x2_pxyFadeRampOrderTable[i]] = 0;
        }
        faded = faded + step;
        step = step + (spread * 0.2f + 0.0f);
    }
}

/* The first two words of this unit's .sdata (0x69E0C0), defined in address order so that
 * every access is $gp-relative. */
int x2_pxyProfileDrawFlag = 0;
int x2_pxyShadowTexturesReady = 0;

void x2_CONSTRUCT_CIRCLR_SHADOW(void) {
    int row;
    float maxLevel;
    int column;

    maxLevel = 31.0f;
    if (x2_pxyShadowTexturesReady != 0) {
        return;
    }
    {
        for (row = 0; row < 64; row++) {
            for (column = 0; column < 64; column++) {
                int cellIndex;
                float x;
                float y;
                float radius;
                register unsigned char *cell;
                register unsigned int level;
                register int offset;
                register unsigned char *base;

                cellIndex = row * 64 + column;
                x = (float)column - 32.0f;
                y = (float)row - 32.0f;
                radius = sqrtf(x * x + y * y);
                if (radius <= 1.0f) {
                    radius = 0.0f;
                } else if (32.0f < radius) {
                    radius = 1.0f;
                } else {
                    radius = (radius - 1.0f) / 31.0f;
                }
                radius = (1.0f - radius) * maxLevel;
                offset = cellIndex + 32;
                base = pxyCircleShadowTexture;
                cell = base + offset;
                level = (unsigned int)zgs_console_to_uint(radius);
                *cell = level;
            }
        }
    }
    {
        struct PxyRow {
            unsigned int w[4];
        } *packet;

        packet = (struct PxyRow *)s_aCircleShadowClut;
        packet[0].w[0] = 0;
        packet[0].w[1] = 0;
        packet[0].w[2] = 0;
        packet[0].w[3] = 0x50000041;
        packet[1].w[0] = 0x8040;
        packet[1].w[1] = 0x08000000;
        packet[1].w[2] = 0;
        packet[1].w[3] = 0;
    }
    {
        struct PxyRow {
            unsigned int w[4];
        } *packet;

        packet = (struct PxyRow *)pxyCircleShadowTexture;
        packet[0].w[0] = 0;
        packet[0].w[1] = 0;
        packet[0].w[2] = 0;
        packet[0].w[3] = 0x50000101;
        packet[1].w[0] = 0x8100;
        packet[1].w[1] = 0x08000000;
        packet[1].w[2] = 0;
        packet[1].w[3] = 0;
    }
    x2_pxyBuildFadeRamp(0.3f);
    x2_pxyShadowTexturesReady = 1;
}

typedef int s32;

void x2_pxySetStateFlag(void) {
    pxyStateFlags |= 1;
}

void x2_pxySetColorIndexSource(u8 *colorIndex) {
    pxyColorIndexSource = colorIndex;
}

void x2_pxySetFogWhite(void) {
    nmlRenderStatus |= NML_RENDER_FOG_WHITE;
}

void x2_pxySetDefaultLight(XglLightSet *light) {
    register XglLightSet *src = light;
    register PxyState *dst = &pxyState;
    /* (src = src) is a dead same-value set: it adds a reference to src, so the light
     * pointer, not the address, takes the first volatile-free register as in the original */
    memcpy(dst, (src = src), 0x180);
}

/* Address of the pxy state block: the 16-slot entry table at +0x630 and the slot records. */
void *x2_pxyGetState(void) {
    return &pxyState;
}

void x2_pxyResetLightToDefault(void) {
    x2_xglLightSetDefault(&pxyState.light);
}

void x2_pxySetShadowCasterMode(int value) {
    pxyShadowCasterMode = value;
}

const u64 x2_xglForwardVector[2] = {0, 0x3f8000003f800000ULL};

void x2_xglDirectionFromAngles(Vector4 *direction, const Vector4 *rotation) {
    Matrix4 matrix;
    DoublewordVector4 forward;
    AlignedVector4 spare;

    forward.words[0] = x2_xglForwardVector[0];
    forward.words[1] = x2_xglForwardVector[1];
    x2_xglMatrixStackUnit();
    x2_xglMatrixStackRotX(rotation->x);
    x2_xglMatrixStackRotY(rotation->y);
    x2_xglMatrixStackSave(matrix);
    x2_xglVectorMulMat(&forward.vector, matrix, &forward.vector);
    x2_xglVectorCopy_001CC998(direction, &forward.vector);
}


int x2_pxyFindEntryIndex(PxyHeader *header, const char *name) {
    char *base;
    int i;

    if (name != 0 && header != 0 && header != 0 && header->magic[0] == 'p' && header->magic[1] == 'x' &&
        header->magic[2] == 'y') {
        base = PXY_HEADER_AT(header, header->geometryOffset);
        for (i = 0; i < header->geometryCount; i++) {
            if (strcmp(base, name) == 0) {
                return i;
            }
            base += 112;
        }
    }
    return -1;
}

void *x2_pxyGetEntry(PxyHeader *header, int index) {
    char *base;

    if (header != 0 && header != 0 && header->magic[0] == 'p' && header->magic[1] == 'x' && header->magic[2] == 'y') {
        base = PXY_HEADER_AT(header, header->geometryOffset);
        if (header->geometryCount > index) {
            return base + index * 112;
        }
    }
    return 0;
}

void x2_pxySetFocus(f32 first, f32 second) {
    pxyFocusX = first;
    pxyFocusY = second;
}

void x2_pxyRequestTextureCopyPass(void) {
    pxyFlags |= 2;
}

void x2_pxyRequestOverlayPass(void) {
    pxyFlags |= 8;
}

void x2_pxySetOverlayAlphaMaskMode(void) {
    pxyFlags |= 0x2000;
}

void x2_pxySkipOverlayDraw(void) {
    pxyFlags |= 0x200;
}

void x2_pxyRequestFrameClearOnly(void) {
    pxyFlags |= 0x4000;
}

void x2_pxySetShadowUploadFlag(void) {
    pxyFlags |= 0x20000;
}

void x2_pxyRequestForcedVisibility(void) {
    nmlRenderStatus |= NML_RENDER_FORCE_VISIBLE;
    pxyForcedVisibilityRequested = 1;
}

/* Requests packet mode 3 (bit 0x10 of pxyFlags); pxyFlush passes that bit to xglPacketSetMode3Flag. */
void x2_pxySetMode3Flag(int enabled) {
    if (enabled) {
        pxyFlags |= 0x10;
    }
}

/* Requests packet mode 4 (bit 0x80000 of pxyFlags); pxyFlush passes that bit to xglPacketSetMode4Flag. */
void x2_pxySetMode4Flag(void) {
    pxyFlags |= 0x80000;
}

void x2_pxySetShadowProjectOff(void) {
    pxyFlags |= 0x40000;
}

/* Frame option 0x40: no texture upload. It also selects the untextured GIF tag tables (pxyUpdateBreakRotation). */
void x2_pxySetSkipTextureUpload(void) {
    pxyFlags |= 0x40;
}

void x2_pxySetBlackFog(void) {
    pxyFlags |= 0x80;
}

void x2_nmlModelSetTexProreal(void) {
    nmlRenderStatus |= NML_RENDER_PART_MATRICES;
}

void x2_pxySetSourceDrawPass(void) {
    nmlRenderStatus |= NML_RENDER_SOURCE_PASS;
    pxyFlags |= 0x8000;
}

void x2_nmlModelSetClip(int value) {
    pxyClipEnabled = value;
}


void x2_pxySetAnimTime(float value) {
    pxyAnimTime = value;
    nmlRenderStatus |= NML_RENDER_ANIM_TIME;
}

void x2_pxySetShadowFirstPass(void) {
    nmlRenderStatus |= NML_RENDER_TRANSLUCENT_FIRST;
    pxyFlags |= 0x100000;
}

void x2_nmlModelSetShadowMapEntry(void) {
    nmlRenderStatus |= NML_RENDER_MAP_ENTRY;
}

void x2_pxySetFreezeAnimation(void) {
    pxyFreezeAnimation = 1;
}

void x2_pxyLatchActorState(void (*value)(int, int)) {
    if (pxyLatchedActorState == 0) {
        pxyLatchedActorState = value;
    }
}

void x2_pxyLatchSecondState(void (*value)(int, int)) {
    if (pxyLatchedSecondState == 0) {
        pxyLatchedSecondState = value;
    }
}

void x2_pxyRegisterDrawCallback(void (*entry)(int)) {
    int i;

    for (i = 0; i < 16; i++) {
        if (pxyState.drawCallbacks[i] == 0) {
            pxyState.drawCallbacks[i] = entry;
            pxyDrawCallbackCount++;
            return;
        }
        if (pxyState.drawCallbacks[i] == entry) {
            return;
        }
    }
}

/* Installs the callback that nmlModelFlushSub calls through pxyDrawCallback (TiWater passes its draw function). */
void x2_pxySetDrawCallback(void (*callback)(int)) {
    pxyDrawCallback = callback;
}

void x2_pxySetCameraEnable(int index, int value) {
    x2_pxyCameraEnable[index] = value;
}

void x2_nmlModelSetRenderLevel(int flags) {
    pxyRenderLevel |= flags;
    if (pxyRenderLevel & 0x40) {
        pxyFlags |= 0x100;
    }
}


void x2_pxySetShadowMode(int mode, f32 a, f32 b, f32 c) {
    if (a <= 0.0f) {
        return;
    }
    pxyShadowMode = mode;
    pxyShadowAlpha = a;
    pxyShadowPlaneHeight = b;
    pxyShadowScale = c;
    if (pxyShadowMode == 4 || pxyShadowMode == 1 || pxyShadowMode == 5) {
        nmlRenderStatus |= NML_RENDER_FORCE_VISIBLE;
    }
}

void x2_pxySetShadowHeightRange(f32 first, f32 second) {
    pxyShadowHeightUpper = first;
    pxyShadowHeightLower = second;
}

void x2_pxySetJointMatrices(Matrix *joints, Matrix *global) {
    pxyJointMatrices = joints;
    pxyGlobalMatrices = global;
}

void x2_pxySetMotionGlobalMatrices(Matrix *global) {
    pxyMotionGlobalMatrices = global;
}

void x2_pxySetPartMatrices(Matrix *matrices) {
    pxyPartMatrices = matrices;
}


void x2_nmlModelSetFogCol(Vector4 *position) {
    pxyFogColor = *position;
    nmlRenderStatus |= NML_RENDER_FOG;
}


void x2_nmlModelFogPara(AlignedVector4 *out, float fogNear, float fogFar, float fogMin, float fogMax) {
    float shadeMin;
    float shadeMax;

    shadeMin = (1.0f - fogMin) * 255.0f;
    shadeMax = (1.0f - fogMax) * 255.0f;
    if (shadeMax < 0.0f) {
        shadeMax = 0.0f;
    }
    if (255.0f < shadeMax) {
        shadeMax = 255.0f;
    }
    if (shadeMin < 0.0f) {
        shadeMin = 0.0f;
    }
    if (255.0f < shadeMin) {
        shadeMin = 255.0f;
    }
    out->x = shadeMax;
    out->y = shadeMin;
    out->z =
        (zgs_console_div((shadeMax - shadeMin) * (fogFar + fogNear), fogFar - fogNear) + (shadeMax + shadeMin)) * 0.5f;
    out->w = zgs_console_div((fogFar * fogNear) * (shadeMin - shadeMax), fogFar - fogNear);
}


void x2_nmlModelSetFogDist(float fogNear, float fogFar, float fogMin, float fogMax) {
    x2_nmlModelFogPara(&pxyFogParams, fogNear, fogFar, fogMin, fogMax);
    nmlRenderStatus |= NML_RENDER_FOG;
}

int x2_nmlModelGetFogParaStudio(const Vector4 *position, int studio) {
    int result = 255;
    AlignedVector4 *fogPara = &pxyFogParams;
    XglCamera *camera;
    AlignedVector4 projected;

    if (nmlRenderStatus & NML_RENDER_FOG) {
        fogPara = &pxyFogParams;
    }
    camera = x2_xglStudioSelectGetActiveCamera(studio);
    if (camera != 0) {
        x2__CurMatrixSet(&camera->volume[0].viewMatrix);
        x2__CurRotTransPersFog(&projected, position, fogPara);
        result = (u32)zgs_console_to_uint(projected.w);
        if (projected.z < 0.0f) {
            result = (u32)zgs_console_to_uint(fogPara->y);
        }
    }
    return result;
}


void x2_nmlModelSetGlobalFogDist(float fogNear, float fogFar, float fogMin, float fogMax) {
    x2_nmlModelFogPara(&pxyGlobalFogPara, fogNear, fogFar, fogMin, fogMax);
    pxyFlags |= 0x20;
}


void x2_nmlModelSetGlobalFogCol(Vector4 *value) {
    pxyGlobalFogColor = *value;
    pxyFlags |= 0x20;
}

/* PORT: the global fog as the models take it, and the frame's default light, for a picture that
 * shows other values and gives back the logic frame's after it (the event scene, cfePlugIn.c). */
void x2_nmlModelGlobalFogGet(Vector4 *color, Vector4 *para) {
    *color = pxyGlobalFogColor;
    *para = pxyGlobalFogPara;
}

void x2_nmlModelGlobalFogPut(const Vector4 *color, const Vector4 *para) {
    pxyGlobalFogColor = *color;
    pxyGlobalFogPara = *para;
}

const XglLightSet *x2_pxyDefaultLight(void) {
    return &pxyState.light;
}

void x2_nmlModelSetSortOffset(float value) {
    nmlModelSortOffset = value;
}

void x2_pxySetColorScale(Vector4 *value) {
    x2_pxyGlobalColor = *value;
}

void x2_pxySetHideMask(void *value) {
    pxyHideMask = value;
}

void x2_pxySetSecondPartMask(void *value) {
    pxySecondPartMask = value;
}

void x2_nmlModelSetTexture(TxyBlock *block) {
    u8 *bytes;
    u32 i;

    if ((uintptr_t)block & 0xF) {
        return;
    }
    if (block != 0 && block->magic[0] == 't' && block->magic[1] == 'x' && block->magic[2] == 'y') {
        if (block->flags & 0x80000000) {
            bytes = (u8 *)block;
            i = 16;
            while (i < block->size) {
                if (bytes[i] == 1) {
                    bytes[i] = -1;
                } else if (bytes[i] != 0) {
                    bytes[i] = bytes[i] + 0xFF;
                }
                i++;
            }
            block->flags &= 0x7FFFFFFF;
        }
        pxyTxyBlock = block;
    }
}

void x2_pxySetModelPosition(Vector4 *position) {
    pxyModelPosition = *position;
}

void x2_nmlModelSetParent(PxyHeader *value) {
    pxyParentHeader = value;
}

void x2_nmlModelSetDrawMatrix(Matrix4 matrix) {
    x2_xglMatrixCopy_001CC9C4(nmlModelDrawMatrix.rows, matrix);
}

void x2_nmlModelSetScale(const Vector4 *src) {
    pxyModelScale = *src;
    pxyModelScaleMax = src->x;
    if (pxyModelScaleMax < src->y) {
        pxyModelScaleMax = src->y;
    }
    if (pxyModelScaleMax < src->z) {
        pxyModelScaleMax = src->z;
    }
}

void x2_nmlModelSetZwrite(int enabled) {
    if (enabled) {
        nmlRenderStatus |= NML_RENDER_ZWRITE;
    }
}

void x2_nmlModelSetTransparency(float value) {
    if (value < 0.0f) {
        value = 0.0f;
    }
    if (value > 1.0f) {
        value = 1.0f;
    }
    pxyTransparency = value;
    pxyCircleShadowScale = value;
}

void x2_nmlModelSetReflTransparency(float value) {
    if (value < 0.0f) {
        value = 0.0f;
    }
    if (value > 1.0f) {
        value = 1.0f;
    }
    pxyReflTransparency = value;
}

void x2_nmlModelSetStencil(int enabled) {
    if (enabled) {
        nmlRenderStatus |= NML_RENDER_TRANSLUCENT;
    }
}

void x2_pxySetLightPtr(XglLightSet *light) {
    pxyCurrentLight = light;
}

void x2_pxySetLightCopy(XglLightSet *light) {
    pxyCurrentLight = x2_nmlPacketSetAttributeAlloc16N(0x19);
    memcpy(pxyCurrentLight, light, 0x180);
}

void x2_nmlModelSetHumanModel(void) {
    nmlRenderStatus |= NML_RENDER_UPLOAD_POINT_LIGHTS;
}


/* Stencil passes: stores the GS ALPHA_1 (register 0x42) data word gsAlphaData in nmlStencilAlphaData and the register
 * address in nmlStencilAlphaRegister. */
void x2_nmlModelSetStencilAlpha(long long gsAlphaData) {
    nmlStencilAlphaData = gsAlphaData;
    nmlStencilAlphaRegister = 0x42;
    nmlRenderStatus |= NML_RENDER_STENCIL_ALPHA;
}

void x2_nmlModelSetDropPass(void) {
    nmlRenderStatus |= NML_RENDER_SOFT_OUTLINE;
}

void x2_nmlModelSetTexMapCircle(void) {
    nmlRenderStatus |= NML_RENDER_TEXMAP_CIRCLE;
}

void x2_nmlModelSetModel(NmlModel *model) {
    /* The word this setter wrote is the camera that owns the next model. No code calls it. */
    pxyActiveCameraIndex = (int)(intptr_t)model;
}

void x2_pxyAbortModel(void) {
    x2_pxyResetGlobals();
}

/* Bounding sphere of the model being drawn: centre and radius (w), computed by pxyCalcModelBounds. */

void *x2_pxyGetBoundSphere(void) {
    return &pxyBoundSphere.vector;
}


int x2_pxyIsModelHidden(void) {
    return pxyModelHiddenFlag;
}


/* Frame start for the pxy module: reset the state, clear pxyFlushDoneFlag (pxyFlush sets it at its end). */
void x2_pxyBeginFrame(void) {
    x2_nmlModelFlushClear();
    pxyFlushDoneFlag = 0;
    x2_pxyClearFlushDone();
}

void x2_pxySetTexMapDropAll(void) {
    pxyFlags |= 0x400;
}

void x2_pxyEnableFrameMaskPass(void) {
    pxyFlags |= 0x800;
}

void x2_pxyForceCameraVisibleSet(void) {
    pxyFlags |= 0x1000;
}

int x2_pxyGlowPendingGet(void) {
    return pxyFlags & 4;
}

int x2_pxyWaterReflectionPendingGet(void) {
    return pxyFlags & 1;
}

void x2_pxySetClipPlaneWithAngle(Vector4Elements *plane, Vector4Elements *angle, PxyAngle *rotation) {
    if (pxyClipPlanes == 0) {
        pxyClipPlanes = x2_nmlPacketSetAttributeAlloc16N(5);
    }
    if (pxyClipPlaneCount < 2) {
        pxyClipPlanes->plane[pxyClipPlaneCount] = *plane;
        pxyClipPlanes->angle[pxyClipPlaneCount] = *angle;
        pxyClipPlanes->angle[pxyClipPlaneCount].component[2] = rotation->rotX;
        pxyClipPlanes->angle[pxyClipPlaneCount].component[3] = rotation->rotY;
        pxyClipPlaneCount++;
        nmlRenderStatus |= NML_RENDER_CLIP_PLANE_ANGLE;
    }
}

void x2_pxyAddClipPlanePair(PxyRowBits *plane, PxyRowBits *angle) {
    if (plane->words[0] != 0 || plane->words[1] != 0 || plane->words[2] != 0 || angle->words[0] != 0 ||
        angle->words[1] != 0 || angle->words[2] != 0) {
        if (pxyClipPlanes == 0) {
            pxyClipPlanes = x2_nmlPacketSetAttributeAlloc16N(5);
        }
        if (pxyClipPlaneCount < 2) {
            pxyClipPlanes->plane[pxyClipPlaneCount] = plane->row;
            pxyClipPlanes->angle[pxyClipPlaneCount] = angle->row;
            if (pxyClipPlaneCount == 0) {
                pxyClipPlanes->plane[1] = plane->row;
                pxyClipPlanes->angle[1] = angle->row;
            }
            nmlRenderStatus |= NML_RENDER_CLIP_PLANE_PAIR;
            pxyClipPlaneCount++;
        }
    }
}

void x2_pxySetClipPlaneMasked(PxyRowBits *plane, PxyRowBits *angle, int count, float x, float y, float z, u32 *mask) {
    if (plane->words[0] != 0 || plane->words[1] != 0 || plane->words[2] != 0 || angle->words[0] != 0 ||
        angle->words[1] != 0 || angle->words[2] != 0) {
        if (pxyClipPlanes == 0) {
            pxyClipPlanes = x2_nmlPacketSetAttributeAlloc16N(5);
        }
        pxyClipPlanes->plane[0] = plane->row;
        pxyClipPlanes->angle[0] = angle->row;
        nmlRenderStatus |= NML_RENDER_CLIP_PLANE_MASKED;
        pxyClipPlaneCount = 1;
        pxyClipPlaneMaskedCount = (u16)count;
        pxyClipPlaneMaskedX = x;
        pxyRenderLevel |= 8;
        pxyClipPlaneMask = mask;
        pxyClipPlaneMaskedY = y;
        pxyClipPlaneMaskedZ = z;
    }
}

float x2_pxyInterpolateKeys(int count, Vector4Elements *keyframes, float time, float weight) {
    int i;

    if (time <= keyframes[0].component[0]) {
        return keyframes[0].component[1];
    }
    if (time >= keyframes[count - 1].component[0]) {
        return keyframes[count - 1].component[1];
    }
    if (count == 1) {
        return keyframes[0].component[1];
    }
    i = 0;
    while (i < count) {
        if (time < keyframes[i].component[0]) {
            break;
        }
        i++;
    }
    i--;
    if (i < 0) {
        return keyframes[0].component[1];
    }
    if (weight >= 0.2f) {
        float value = keyframes[i].component[1];

        if (*(u32 *)&value & 1) {
            return keyframes[i].component[1];
        }
    }
    return x2_pxyKeyInterpolate(&keyframes[i], &keyframes[i + 1], time, 1.0f);
}

/* Shadow projector state read by pxySetupShadowProjector. */

/* Aims the shadow projector at the model from the light and builds its matrices and texture registers. */
void x2_pxySetupShadowProjector(PxyHeader *header) {
    int texWidth = 0x400;
    int texHeight = 0x200;
    PxyShadow *shadow = pxyCurrentShadow;
    float rotX;
    float rotY;
    float horizontal;
    Matrix inverse;
    AlignedVector4 scale = {pxyShadowScale * 128.0f, pxyShadowScale * -128.0f, 8000.0f, 1.0f};
    AlignedVector4 size = {256.0f, 256.0f, 1.0f, 1.0f};
    AlignedVector4 offset = {2045.0f, 2045.0f, 0.0f, 1.0f};
    AlignedVector4 direction;
    float zoom = 1.0f;
    float extent = header->sphere.w;

    if (pxyFlags & 0x10) {
        if (pxyShadowOffsetX != 0.0f || pxyShadowOffsetY != 0.0f || pxyShadowOffsetZ != 0.0f) {
        }
        if (pxyFadeMetric < 139000.0f) {
            pxyShadowMode = 0;
            return;
        } else if (pxyFadeMetric < 173000.0f) {
            pxyShadowAlpha *= 1.0f - (173000.0f - pxyFadeMetric) / 34000.0f;
        }
    }
    if (pxyCurrentShadow == 0) {
        pxyCurrentShadow = x2_nmlPacketSetAttributeAlloc16N(PXY_SHADOW_QUADWORDS);
    }
    shadow = pxyCurrentShadow;
    x2_xglVectorCopy_001CC998(&shadow->center, &pxyModelPosition);
    extent = header->sphere.w * 2.0f;
    if (header->sphere.w >= 5.0f) {
        extent = header->sphere.w * 3.0f;
    }
    if (extent < 0.968f) {
        extent = 0.968f;
    }
    zoom = 0.968f / extent;
    scale.x *= zoom;
    scale.y *= zoom;
    if (pxyCurrentLight->shadows[0].w == 0.0f) {
        direction.x = pxyCurrentLight->directions[0][0];
        direction.y = 2.0f;
        direction.z = pxyCurrentLight->directions[0][2];
        direction.w = 1.0f;
        if (pxyFlags & 0x10) {
            direction.y = pxyCurrentLight->directions[0][1];
        }
    } else {
        direction.x = pxyCurrentLight->shadows[0].x;
        direction.y = pxyCurrentLight->shadows[0].y;
        direction.z = pxyCurrentLight->shadows[0].z;
        direction.w = 1.0f;
    }
    x2_xglVectorNormal(&direction, &direction);
    x2_xglVectorCopy_001CC998(&shadow->min, &shadow->center);
    x2_xglVectorCopy_001CC998(&shadow->max, &shadow->center);
    if (pxyFlags & 0x10) {
        float tilt;

        shadow->min.x -= header->sphere.w;
        shadow->min.y -= header->sphere.w;
        shadow->min.z -= header->sphere.w;
        shadow->max.x += header->sphere.w;
        shadow->max.y += header->sphere.w;
        shadow->max.z += header->sphere.w;
        tilt = 1.0f;
        if (direction.y != 0.0f) {
            tilt = __builtin_fabsf((direction.x * direction.x + direction.z * direction.z) / direction.y);
        }
        if (tilt < 1.0f) {
            tilt = 1.0f;
        }
        if (direction.x > 0.0f) {
            shadow->min.x -= direction.x * tilt * header->sphere.w * 1.3f;
            shadow->max.x += direction.x * tilt * header->sphere.w * 0.3f;
        } else {
            shadow->max.x -= direction.x * tilt * header->sphere.w * 1.3f;
            shadow->min.x += direction.x * tilt * header->sphere.w * 0.3f;
        }
        if (direction.z > 0.0f) {
            shadow->min.z -= direction.z * tilt * header->sphere.w * 1.3f;
            shadow->max.z += direction.z * tilt * header->sphere.w * 0.3f;
        } else {
            shadow->max.z -= direction.z * tilt * header->sphere.w * 1.3f;
            shadow->min.z += direction.z * tilt * header->sphere.w * 0.3f;
        }
        if (!(direction.y > 0.0f)) {
            shadow->max.y += header->sphere.w;
            shadow->min.y -= header->sphere.w * 0.5f;
        } else {
            shadow->min.y -= header->sphere.w * 1.5f;
            shadow->max.y -= header->sphere.w * 0.5f;
        }
    } else {
        float spread;
        float side;
        float tilt;
        float lift;

        shadow->min.x -= header->sphere.w;
        shadow->min.y -= header->sphere.w;
        shadow->min.z -= header->sphere.w;
        shadow->max.x += header->sphere.w;
        shadow->max.y += header->sphere.w;
        shadow->max.z += header->sphere.w;
        spread = 1.5f;
        side = 0.3f;
        tilt = 1.0f;
        lift = 0.0f;
        if (header->sphere.w >= 5.0f) {
            lift = header->sphere.w * 1.9f;
        } else if (header->sphere.w >= 2.0f) {
            lift = header->sphere.w;
        }
        if (direction.y != 0.0f) {
            tilt = __builtin_fabsf((direction.x * direction.x + direction.z * direction.z) / direction.y);
        }
        if (tilt < 1.0f) {
            tilt = 1.0f;
        }
        if (direction.x != 0.0f || direction.z != 0.0f) {
            if (direction.x > 0.0f) {
                shadow->min.x -= __builtin_fabsf(direction.x * tilt * header->sphere.w * spread + lift);
                shadow->max.x += __builtin_fabsf(direction.x * tilt * header->sphere.w * side);
            } else {
                shadow->max.x += __builtin_fabsf(direction.x * tilt * header->sphere.w * spread + lift);
                shadow->min.x -= __builtin_fabsf(direction.x * tilt * header->sphere.w * side);
            }
            if (direction.z > 0.0f) {
                shadow->min.z -= __builtin_fabsf(direction.z * tilt * header->sphere.w * spread + lift);
                shadow->max.z += __builtin_fabsf(direction.z * tilt * header->sphere.w * side);
            } else {
                shadow->max.z += __builtin_fabsf(direction.z * tilt * header->sphere.w * spread + lift);
                shadow->min.z -= __builtin_fabsf(direction.z * tilt * header->sphere.w * side);
            }
        }
        if (direction.y > 0.0f) {
            shadow->min.y -= header->sphere.w * 1.5f;
            shadow->max.y -= header->sphere.w * 0.5f;
        } else {
            shadow->max.y += header->sphere.w;
            shadow->min.y -= header->sphere.w * 0.5f;
        }
    }
    shadow->bounds.x = (shadow->max.x + shadow->min.x) * 0.5f;
    shadow->bounds.y = (shadow->max.y + shadow->min.y) * 0.5f;
    shadow->bounds.z = (shadow->max.z + shadow->min.z) * 0.5f;
    shadow->bounds.w = x2_xglPointLength(&shadow->max, &shadow->min) * 0.5f;
    {
        XglCamera *camera = x2_xglStudioSelectGetActiveCamera(0);

        if (camera != 0) {
            Matrix clip;

            x2_xglMatrixUnit(clip.rows);
            x2__ModelCalcClipInitMat1(camera->volume[0].planeSet[0], clip.rows);
            if (x2__ModelCalcClipMat1(&shadow->bounds) == 0) {
                nmlRenderStatus &= ~NML_RENDER_FORCE_VISIBLE;
            } else if ((pxyFlags & 0x10) && x2_nmlModelCalcClipCulling(camera, &shadow->bounds)) {
                nmlRenderStatus &= ~NML_RENDER_FORCE_VISIBLE;
            }
            if ((nmlRenderStatus & NML_RENDER_LIGHT_VERTICAL) && (nmlRenderStatus & NML_RENDER_HIDDEN)) {
                nmlRenderStatus &= ~NML_RENDER_FORCE_VISIBLE;
            }
        }
    }
    horizontal = sqrtf(direction.x * direction.x + direction.z * direction.z);
    rotY = -atan2f(direction.x, -direction.z);
    rotX = atan2f(direction.y, horizontal);
    {
        AlignedVector4 eye = direction;

        x2_xglVectorScale(&eye, &eye, 0.0f);
        x2_xglVectorAddXYZ_001CCA30(&eye, &eye, &shadow->center);
        x2_xglMatrixStackUnit();
        x2_xglMatrixStackTrans(&eye);
        x2_xglMatrixStackRotY(rotY);
        x2_xglMatrixStackRotX(rotX);
        x2_xglMatrixStackInverse();
        x2_xglMatrixStackSave(shadow->view.rows);
        x2_xglVectorNormal(&direction, &direction);
        x2_xglVectorScale(&direction, &direction, 3.0f);
        x2_xglVectorAddXYZ_001CCA30(&direction, &direction, &shadow->center);
        x2_xglMatrixStackUnit();
        x2_xglMatrixStackTrans(&direction);
        x2_xglMatrixStackRotY(rotY);
        x2_xglMatrixStackRotX(rotX);
        x2_xglMatrixStackRotZ(1.5707964f);
        x2_xglMatrixStackSave(shadow->light.rows);
        x2_xglMatrixStackInverse();
        x2_xglMatrixStackSave(inverse.rows);
        x2_xglMatrixStackUnit();
        /* PORT: the original's screen width, 512: the projector places the shadow on the texture
         * page, whose region does not grow with a wider picture. */
        offset.x -= (ZR_GAME_WIDTH - size.x) * 0.5f;
        offset.y -= (cameraScreenHeight - size.y) * 0.5f;
        x2_xglMatrixStackTrans(&offset);
        x2_xglMatrixStackScale(&scale);
        x2_xglMatrixStackMul(inverse.rows);
        x2_xglMatrixStackSave(shadow->project.rows);
        memset(&shadow->lighting, 0, sizeof(shadow->lighting));
        if (pxyShadowMode == 4) {
            shadow->alphaData = 0x42;
        } else {
            shadow->alphaData = 0x89;
        }
        shadow->x = 0;
        shadow->y = 0;
        shadow->width = 0x100;
        shadow->height = 0x100;
        shadow->repeatU = 0;
        shadow->repeatV = 0;
        shadow->frameBase = sRenderTextureBase;
        shadow->scaleU = zgs_console_div(64.0f, zoom * 128.0f);
        shadow->scaleV = zgs_console_div(64.0f, zoom * 128.0f);
        shadow->unk330 = 0;
        shadow->clutOffset = 0;
        shadow->psm = PXY_SHADOW_FORMAT_32;
        {
            AlignedVector4 depth = {0.0f, 0.0f, 1000.0f, 1.0f};
            Matrix texture;
            int wrapU;
            int wrapV;
            int minU;
            int maxU;
            int minV;
            int maxV;

            scale.x = (float)shadow->width * 0.015625f * shadow->scaleU;
            scale.y = (float)shadow->height * 0.015625f * shadow->scaleV;
            scale.z = scale.w = 1.0f;
            x2_xglMatrixScale(&texture, &shadow->light, &scale);
            x2_xglVectorMulMat(&shadow->unk2D0, texture.rows, &depth);
            x2_xglVectorSubXYZ_001CCA68(&shadow->direction, &shadow->unk2D0, texture.rows[3]);
            x2_xglMatrixInverse(&shadow->textureInverse, &texture);
            x2_xglVectorNormal(&shadow->direction, &shadow->direction);
            /* The shadow texture is the picture page at frameBase in the format psm. Only the
             * 32-bit format, which is the one set above, has the whole page as its sheet. */
            shadow->tex0 = shadow->psm;
            if (shadow->psm == PXY_SHADOW_FORMAT_32) {
                texWidth = 0x200;
                texHeight = 0x200;
            }
            wrapU = shadow->repeatU ? PXY_WRAP_REGION_REPEAT : PXY_WRAP_REGION_CLAMP;
            wrapV = shadow->repeatV ? PXY_WRAP_REGION_REPEAT : PXY_WRAP_REGION_CLAMP;
            minU = shadow->repeatU ? shadow->width - 1 : shadow->x;
            maxU = shadow->repeatU ? shadow->x : shadow->x + shadow->width - 1;
            minV = shadow->repeatV ? shadow->height - 1 : shadow->y;
            maxV = shadow->repeatV ? shadow->y : shadow->y + shadow->height - 1;
            shadow->clamp = PXY_WRAP_VALUE(wrapU, wrapV, minU, maxU, minV, maxV);
            shadow->uv.y = (float)shadow->width / (float)texWidth;
            shadow->uv.x = (float)shadow->x / (float)texWidth + shadow->uv.y * 0.5f;
            shadow->uv.w = -(float)shadow->height / (float)texHeight;
            shadow->uv.z = (float)shadow->y / (float)texHeight - shadow->uv.w * 0.5f;
            x2_xglVectorScaleXYZ(&shadow->direction, &shadow->direction, -1.0f);
            shadow->lighting.direction.x = shadow->direction.x;
            shadow->lighting.direction.y = shadow->direction.y;
            shadow->lighting.direction.z = shadow->direction.z;
            shadow->lighting.color[0] = shadow->lighting.color[1] = shadow->lighting.color[2] = 1.0f;
        }
    }
}

/*
 * A keyed track part of a pxy file: key count, 24.8 fixed-point play time and
 * the keyframe rows. Part entries of the flags-0x10 tracks with a zero key
 * count are leaves that carry a single value instead.
 */
typedef struct PxyTrackRecord {
    int count;   /* +0x00: key count, zero for a leaf */
    int minTime; /* +0x04 */
    int maxTime; /* +0x08 */
    u8 unk0C[4];
    int time;                /* +0x10: 24.8 fixed point, advances 256 per frame */
    float leafValue;         /* +0x14: value of a leaf */
    signed char mode;        /* +0x18: 0 or 1 selects pxyFocusX or pxyFocusY when focus driven */
    signed char focusDriven; /* +0x19: nonzero takes pxyFocusX/Y instead of keyframes */
    u8 unk1A[6];
    Vector4Elements keys; /* +0x20: first keyframe row */
} PxyTrackRecord;

/* Same memory as pxyNext.unmodeled_1E0. */

void x2_pxyTrackStoreFocus(PxyHeader *header, PxyTrackRecord *record, int trackIndex) {
    float *trackSlot;
    if (record->focusDriven != 1) {
        return;
    }
    trackSlot = &pxyTrackFocusTable[(trackIndex + 1) / 4][(trackIndex + 1) % 4];
    if (record->mode == 0) {
        *trackSlot = pxyFocusX;
    } else {
        if (record->mode == 1) {
            *trackSlot = pxyFocusY;
        }
    }
}

/*
 * PORT: the tracks of a model advance by a whole frame of their time once per logic frame. A picture at the part r
 * below 1 of a logic frame (x2_StepShown) shows them at their time r of the way from the logic frame before's: the
 * part of a frame taken back from the logic frame's time. At 1, and while the animation is frozen, nothing.
 */
static float pxyTrackShownBack(void) {
    return pxyFreezeAnimation == 0 && x2_StepShown > 0.0f && x2_StepShown < 1.0f ? 1.0f - x2_StepShown : 0.0f;
}

/*
 * PORT: evaluates a PXY track keyframe curve on sub-frame pictures (>30 FPS). Artists authored many
 * screen/hologram flipbooks and loop-reset keys without the step-key LSB bit, relying on PS2's
 * integer-only 30 Hz sampling. Hold 1-tick/sub-tick discrete jumps, flat holds, and loop-wrap resets
 * so screens do not smear, bounce, wobble, or flash backwards across texture sheets at >30 FPS.
 */
static float pxyInterpolateTrackShown(int count, Vector4Elements *keyframes, float time, float weight, int maxTime,
                                      int isUv) {
    int i;
    float t0, t1, y0, y1, dt, dy;

    if (count <= 0) {
        return 0.0f;
    }
    if (time <= keyframes[0].component[0]) {
        return keyframes[0].component[1];
    }
    if (time >= keyframes[count - 1].component[0]) {
        return keyframes[count - 1].component[1];
    }
    if (count == 1) {
        return keyframes[0].component[1];
    }
    i = 0;
    while (i < count) {
        if (time < keyframes[i].component[0]) {
            break;
        }
        i++;
    }
    i--;
    if (i < 0) {
        return keyframes[0].component[1];
    }
    t0 = keyframes[i].component[0];
    t1 = keyframes[i + 1].component[0];
    y0 = keyframes[i].component[1];
    y1 = keyframes[i + 1].component[1];
    if (weight >= 0.2f && (*(u32 *)&y0 & 1)) {
        return y0;
    }
    dt = t1 - t0;
    dy = __builtin_fabsf(y1 - y0);
    if (dt <= 1.05f) {
        if (dy <= 1e-5f || dt < 0.95f) {
            return y0;
        }
        /* A per-tick UV track jumping >= 6% of the texture in a single 30 Hz tick (e.g. 1/16, 1/8, 1/4
         * spritesheet cells) is a discrete flipbook, not a continuous scroll. */
        if (isUv && dy >= 0.06f) {
            return y0;
        }
        if (t1 >= (float)maxTime - 1e-3f && dy >= 0.04f) {
            int continuous = 0;
            if (i > 0) {
                float pDt = t0 - keyframes[i - 1].component[0];
                if (pDt > 1e-4f) {
                    float v = (y1 - y0) / dt;
                    float vPrev = (y0 - keyframes[i - 1].component[1]) / pDt;
                    if (v * vPrev > 0.0f &&
                        __builtin_fabsf(v - vPrev) <= 0.5f * __builtin_fabsf(vPrev) + 0.02f) {
                        continuous = 1;
                    }
                }
            }
            if (!continuous) {
                return y0;
            }
        }
        if (dy >= 0.04f) {
            float v = (y1 - y0) / dt;
            int prevFlatOrOpp = 0;
            int nextFlatOrOpp = 0;
            if (i > 0) {
                float pDt = t0 - keyframes[i - 1].component[0];
                if (pDt > 1e-4f) {
                    float vPrev = (y0 - keyframes[i - 1].component[1]) / pDt;
                    if (__builtin_fabsf(vPrev) < 0.1f * __builtin_fabsf(v) || v * vPrev < 0.0f) {
                        prevFlatOrOpp = 1;
                    }
                }
            }
            if (i + 2 < count) {
                float nDt = keyframes[i + 2].component[0] - t1;
                if (nDt > 1e-4f) {
                    float vNext = (keyframes[i + 2].component[1] - y1) / nDt;
                    if (__builtin_fabsf(vNext) < 0.1f * __builtin_fabsf(v) || v * vNext < 0.0f) {
                        nextFlatOrOpp = 1;
                    }
                }
            }
            if (prevFlatOrOpp || nextFlatOrOpp || (i == 0 && i + 2 == count)) {
                return y0;
            }
        }
    }
    return x2_pxyKeyInterpolate(&keyframes[i], &keyframes[i + 1], time, 1.0f);
}

/* The time of an entry of the tracks that choose a branch, at the part of the logic frame: taken back across the
 * start of its loop to its end. */
static float pxyTrackShownTime(int fixedTime, int loopStart, int loopEnd) {
    float time = (float)(fixedTime / 256) + (float)(fixedTime % 256) / 256.0f - pxyTrackShownBack();

    if (time < (float)loopStart && loopEnd > loopStart) {
        time += (float)(loopEnd - loopStart);
    }
    return time;
}

typedef struct PxyTrack {
    float weight; /* +0x00 */
    int count;    /* +0x04 */
} PxyTrack;

typedef struct PxyTrackEntry {
    int count;           /* +0x00 */
    int loopStart;       /* +0x04 */
    int loopEnd;         /* +0x08 */
    int time;            /* +0x0c */
    int partOffsets[31]; /* +0x10 */
    signed char frozen;  /* +0x8c */
} PxyTrackEntry;


void x2_pxyEvaluateTracks(PxyHeader *header) {
    int i;
    int trackedIndex;

    trackedIndex = -1;
    for (i = 0; i < pxyTrackedHeaderCount; i++) {
        if (pxyState.headerList[i] == header) {
            trackedIndex = i;
            break;
        }
    }
    if (trackedIndex < 0 || (nmlRenderStatus & NML_RENDER_ANIM_TIME) != 0) {
        if ((header->flags & 4) != 0) {
            int k;
            PxyTrack *track;
            int *offsets;
            PxyTrackRecord *trackPart;
            float result;
            float value;

            track = (PxyTrack *)PXY_HEADER_AT(header, header->trackHeaderOffset);
            offsets = (int *)PXY_HEADER_AT(header, header->trackTableOffset);
            for (k = 0; k < track->count; k++) {
                trackPart = (PxyTrackRecord *)PXY_HEADER_AT(header, offsets[k]);
                value = pxyAnimTime;
                if (trackPart->focusDriven != 0) {
                    x2_pxyTrackStoreFocus(header, trackPart, k);
                    continue;
                }
                /* PORT: a draw run between two logic frames (x2_StepDrawRun) evaluates the
                 * tracks at the time the logic frame reached. */
                if (pxyFreezeAnimation == 0 && !x2_StepDrawRun) {
                    trackPart->time = trackPart->time + 256;
                }
                if ((nmlRenderStatus & NML_RENDER_ANIM_TIME) == 0) {
                    /* time is 24.8 fixed point; PORT: a picture at the part r of a logic frame shows the time r of
                     * the way from the logic frame before's (pxyTrackShownBack). */
                    value = (float)(trackPart->time / 256) + (float)(trackPart->time % 256) / 256.0f - pxyTrackShownBack();
                }
                if (trackPart->maxTime > trackPart->minTime) {
                    float span = (float)(trackPart->maxTime - trackPart->minTime);
                    value = zgs_console_fmod(value, span);
                    if (value < 0.0f) {
                        value += span;
                    }
                    value += (float)trackPart->minTime;
                } else {
                    value = (float)trackPart->maxTime;
                }
                if (zstep_active() && x2_StepShown < 1.0f) {
                    int isUv = (trackPart->mode == 0 || trackPart->mode == 1);
                    result = pxyInterpolateTrackShown(trackPart->count, &trackPart->keys, value, track->weight,
                                                      trackPart->maxTime, isUv);
                } else {
                    result = x2_pxyInterpolateKeys(trackPart->count, &trackPart->keys, value, track->weight);
                }
                if (trackPart->mode == 2) {
                    float fraction;
                    fraction = result - (float)(int)result;
                    if (fraction >= 0.5f) {
                        result = result + 0.5f;
                    }
                } else if (trackPart->mode == 0 || trackPart->mode == 1) {
                    while (result > 8.0f) {
                        result = result - 8.0f;
                    }
                    {
                        while (result < -8.0f) {
                            result = result + 8.0f;
                        }
                    }
                }
                pxyNext.unmodeled_1E0[(k + 1) / 4][(k + 1) % 4] = result;
            }
        }
        if ((header->flags & 0x10) != 0) {
            float best;
            float value;
            float result; /* unused */
            int k;
            PxyTrack *track;
            int *offsets;
            int i;
            PxyTrackEntry *entry;
            int bestIndex;
            PxyTrackRecord *branch;

            track = (PxyTrack *)PXY_HEADER_AT(header, header->trackOffset);
            offsets = (int *)PXY_HEADER_AT(header, header->entryOffsets);
            for (k = 0; k < track->count; k++) {
                entry = (PxyTrackEntry *)PXY_HEADER_AT(header, offsets[k]);
                bestIndex = 0;
                best = 0.0f;
                if (entry->frozen != 0) {
                    continue;
                }
                if (pxyFreezeAnimation == 0 && !x2_StepDrawRun) {
                    entry->time = entry->time + 256;
                }
                if (entry->time > (entry->loopEnd << 8)) {
                    entry->time = entry->time - (entry->loopEnd << 8) + (entry->loopStart << 8);
                }
                if (entry->time < (entry->loopStart << 8)) {
                    entry->time = entry->loopStart << 8;
                }
                {
                    for (i = 0; i < entry->count; i++) {
                        value = 0.0f;
                        branch = (PxyTrackRecord *)PXY_HEADER_AT(header, entry->partOffsets[i]);
                        if (branch->count == 0) {
                            value = branch->leafValue;
                        } else {
                            value = x2_pxyInterpolateKeys(branch->count, &branch->keys,
                                                       pxyTrackShownTime(entry->time, entry->loopStart, entry->loopEnd),
                                                       track->weight);
                        }
                        if (best < value) {
                            best = value;
                            bestIndex = i;
                        }
                    }
                }
                pxyState.bestRecords[k].best = best;
                pxyState.bestRecords[k].words[PXY_BEST_WORD_INDEX] = bestIndex;
                pxyState.bestRecords[k].words[PXY_BEST_WORD_COUNT] = entry->count;
            }
        }
    }
    if (header->waterOffset != 0) {
        x2_tiWaterObjectUpdate(header, pxyFreezeAnimation || x2_StepDrawRun);
    }
}


void x2_pxyQueueBatch(PxySlot *slot, PxyPacket *packet) {
    PxyBatchTable *table;
    PxyBatch *batch;
    int cursor;

    if (slot == 0) {
        return;
    }
    table = pxyBatchTables;
    batch = &table->batches[table->count];
    if (packet->header->flags & 0x81) {
        pxyState.overlayBatches[pxyOverlayBatchCount++] = batch;
        slot->packet = packet;
        slot->batch = pxyBatchTables[0].count++;
        slot->translucentBatch = pxyBatchTables[1].count++;
        return;
    }
    if (batch->flags & 0x100000) {
        pxyState.unk820[pxySeparateBatchCount++] = batch;
        slot->packet = packet;
        slot->batch = pxyBatchTables[0].count++;
        slot->translucentBatch = pxyBatchTables[1].count++;
        return;
    }
    if (packet->drawMode && !x2_frame_dynamic_shadows() &&
        pxyShadowBatchCount < (int)(sizeof(pxyState.shadowBatches) / sizeof(pxyState.shadowBatches[0]))) {
        pxyState.shadowBatches[pxyShadowBatchCount++] = batch;
    }
    if (pxyFirstBatch == 0) {
        table->unk2000 = table->count;
        table->unk2004 = table->count;
        pxyFirstBatch = batch;
        pxyLastBatch = batch;
    } else {
        cursor = table->unk2000;
        while (1) {
            if (cursor < 0 || cursor >= 256) {
                break;
            }
            if ((table->batches[cursor].depth < batch->depth && !(table->batches[cursor].packet->drawFlags & 0x10)) ||
                (packet->drawFlags & 0x10)) {
                if (table->batches[cursor].unk10 < 0) {
                    table->batches[cursor].unk10 = table->count;
                    batch->next = cursor;
                    table->unk2000 = table->count;
                    pxyFirstBatch = batch;
                    break;
                }
                if (table->batches[cursor].unk10 < 0 || table->batches[cursor].unk10 >= 256) {
                    break;
                }
                table->batches[table->batches[cursor].unk10].next = table->count;
                batch->unk10 = table->batches[cursor].unk10;
                batch->next = cursor;
                table->batches[cursor].unk10 = table->count;
                break;
            }
            if (table->batches[cursor].next < 0) {
                table->batches[cursor].next = table->count;
                batch->unk10 = cursor;
                batch->next = -1;
                pxyLastBatch = batch;
                break;
            }
            cursor = table->batches[cursor].next;
        }
    }
    slot->packet = packet;
    slot->batch = pxyBatchTables[0].count++;
    slot->translucentBatch = pxyBatchTables[1].count++;
}

void x2_pxyQueueBatchBasic(PxySlot *slot, PxyPacket *packet) {
    PxyBatchTable *table;
    PxyBatch *batch;

    if (slot == 0) {
        return;
    }
    table = &pxyBatchTables[0];
    batch = &table->batches[table->count];
    if (pxyFirstBatch == 0) {
        table->unk2000 = table->count;
        table->unk2004 = table->count;
        pxyFirstBatch = batch;
        pxyLastBatch = batch;
    } else if (pxyLastBatch != 0) {
        pxyLastBatch->next = (u16)table->count;
        batch->unk10 = (u16)table->unk2000;
        batch->next = -1;
        pxyLastBatch = batch;
    }
    slot->packet = packet;
    slot->batch = pxyBatchTables[0].count++;
    slot->translucentBatch = pxyBatchTables[1].count++;
}

float x2_pxyCalcFadeMetric(int cameraIndex, const Vector4 *point, float scale);

float x2_pxyCalcFadeMetric(int cameraIndex, const Vector4 *point, float scale) {
    union {
        Vector4 vector;
        int words[4];
        ScreenVector4 projected;
    } screen; /* the projection helper stores fixed-point coordinates in vector storage */
    float result;
    XglCamera *camera;

    result = 0.0f;
    camera = x2_xglStudioSelectGetActiveCamera(cameraIndex);
    if (camera == 0) {
        return result;
    }
    x2__CurMatrixSet(&camera->volume[0].viewMatrix);
    x2__CurSetViewScaleTrans(&camera->screen.screenScale, &camera->screen.screenOffset);
    x2__CurRotTransPersClipScreen(&screen.projected, point);
    result = zgs_console_div((float)screen.words[2] * scale, tanf(camera->travel.fov * 0.5f));
    if (result < 0.0f) {
        result = 10000000.0f;
    }
    return result;
}

void x2_pxyCalcModelBounds(PxyHeader *header) {
    DoublewordVector4 sphere;
    Vector4 spare;

    x2_xglVectorScaleXYZ(&sphere.vector, &pxyModelPosition, zgs_console_div(1.0f, pxyModelScaleMax));
    if (pxyJointMatrices == 0) {
        x2_xglVectorCopy_001CC998(&sphere.vector, &header->sphere);
    }
    sphere.vector.w = 1.0f;
    x2_xglVectorMulMat(&pxyModelPosition, nmlModelDrawMatrix.rows, &sphere.vector);
    x2_xglVectorCopy_001CC998(&sphere, &pxyModelPosition);
    sphere.vector.w = header->sphere.w * pxyModelScaleMax;
    pxyModelPosition.w = sphere.vector.w;
    pxyBoundSphere.words[0] = sphere.words[0];
    pxyBoundSphere.words[1] = sphere.words[1];
    pxyShadowHeightLower += pxyShadowOffsetY;
    pxyShadowHeightUpper += pxyShadowOffsetY;
    pxyFadeMetric = x2_pxyCalcFadeMetric(0, &pxyModelPosition, pxyModelPosition.w);
}

void x2_pxyCalcCameraVisibility(void) {
    int i;
    int anyVisible;
    Matrix4 clipMatrix;
    PxyHeader *header;
    int forceMask;
    XglCamera *camera;
    int visible;

    anyVisible = 0;
    header = pxyCurrentHeader;
    forceMask = (nmlRenderStatus & NML_RENDER_TEXMAP_CIRCLE) | (pxyFlags & 0x1000);
    x2_xglMatrixUnit(clipMatrix);
    for (i = 0; i < 4; i++) {
        camera = x2_xglStudioSelectGetActiveCamera(i);
        if (x2_pxyCameraEnable[i] != 0 && camera != 0) {
            if (nmlRenderStatus & NML_RENDER_PART_MATRICES || pxyRenderLevel & 0x8 || header->flags & 0x88 ||
                forceMask != 0) {
                pxyNext.cameraMask[i] = 1;
            } else {
                x2__ModelCalcClipInitMat1(camera->volume[0].planeSet[0], clipMatrix);
                visible = x2__ModelCalcClipMat1(&pxyBoundSphere.vector);
                if (visible && (header->flags & 2)) {
                    visible = x2_nmlModelCalcClipCulling(camera, &pxyBoundSphere.vector) == 0;
                }
                /* PORT: the free camera's switch "no culling" keeps every model (x2_freecam.h). */
                if (x2_freecam_draws_all(camera)) {
                    visible = 1;
                }
                if ((pxyNext.cameraMask[i] = visible)) {
                    anyVisible = 1;
                } else if ((pxyRenderLevel & 0x80) && pxyGlobalMatrices != 0 && !(pxyFlags & 0x10)) {
                    int j;

                    x2__ModelCalcClipInitMat1(camera->volume[0].planeSet[0], clipMatrix);
                    for (j = 0; j < header->nJointMatrix; j++) {
                        if (x2__ModelCalcClipMat1(&pxyGlobalMatrices[j].vectors[3])) {
                            pxyNext.cameraMask[i] = 1;
                            anyVisible = 1;
                            break;
                        }
                    }
                }
            }
            if (nmlRenderStatus & NML_RENDER_FORCE_VISIBLE) {
                pxyNext.cameraMask[i] = 1;
            }
        }
    }
    if (anyVisible == 0) {
        if (!(nmlRenderStatus & NML_RENDER_PART_MATRICES) && !(pxyRenderLevel & 0x8) && !(header->flags & 0x88) &&
            forceMask == 0) {
            nmlRenderStatus |= NML_RENDER_HIDDEN;
        }
    }
    if (pxyForcedVisibilityRequested != 0 && pxyVisibleOverride == 0) {
        nmlRenderStatus |= NML_RENDER_HIDDEN;
    }
    if (nmlRenderStatus & NML_RENDER_HIDDEN) {
        pxyModelHiddenFlag = 1;
    }
}

typedef struct {
    u32 word[4];
} PxySlotWords;

void x2_pxyCalcFogFactors(PxyHeader *header) {
    int i;
    int j;

    if (!(nmlRenderStatus & NML_RENDER_FOG)) {
        return;
    }
    {
        for (i = 0; i < 4; i++) {
            if (x2_pxyCameraEnable[i] != 0) {
                if (nmlRenderStatus & NML_RENDER_FOG_WHITE) {
                    pxyNext.cameraFog[i] = 0xA00;
                } else {
                    pxyNext.cameraFog[i] = x2_nmlModelGetFogParaStudio(&pxyBoundSphere.vector, i) << 4;
                }
                if (pxyGeometryFogFactors != 0) {
                    for (j = 0; j < header->geometryCount; j++) {
                        Vector4 local;
                        x2_xglVectorAddXYZ_001CCA30(&local, pxyPartMatrices[j].rows[3], &pxyBoundSphere.vector);
                        ((PxySlotWords *)pxyGeometryFogFactors)[j].word[i] = x2_nmlModelGetFogParaStudio(&local, i) << 4;
                    }
                }
            }
        }
    }
}

void x2_pxyCalcPartVisibility(PxyHeader *header) {
    int i;
    int j;
    XglCamera *camera;
    PxyPart *part;
    u8 forcedBits;
    u8 flags21;
    Matrix4 partMatrix;
    u8 flags96;
    int all;

    for (i = 0; i < 4; i++) {
        camera = x2_xglStudioSelectGetActiveCamera(i);
        if (x2_pxyCameraEnable[i] != 0 && camera != 0) {
            part = pxyParts;
            forcedBits = 0;
            if ((header->nJointMatrix != 0 && pxyJointMatrices != 0) || (pxyRenderLevel & 0x8)) {
                forcedBits = 15;
            }
            /* PORT: the free camera's switch "no culling" keeps every part (x2_freecam.h). */
            all = x2_freecam_draws_all(camera) ? 1 : 0;
            if (forcedBits == 15) {
                u8 *partFlagPtr = pxyPartVisibilityFlags;
                for (j = 0; j < header->partCount; j++) {
                    partFlagPtr[j] |= 15;
                }
                return;
            }
            if (all != 0) {
                u8 bit = (u8)(1 << i);
                u8 *partFlagPtr = pxyPartVisibilityFlags;
                for (j = 0; j < header->partCount; j++) {
                    partFlagPtr[j] |= bit;
                }
                continue;
            }
            x2__ModelCalcClipInitMat1(camera->volume[0].planeSet[0], nmlModelDrawMatrix.rows);
            if (nmlRenderStatus & NML_RENDER_PART_MATRICES || header->flags & 0x88) {
                flags21 = 1 << i;
                for (j = 0; j < header->partCount; j++) {
                    int visible;
                    Vector4 sphereWorld;

                    flags96 = (part->flags & 0x60) ? flags21 : 0;
                    if (flags96 != 0) {
                        pxyPartVisibilityFlags[j] |= flags96;
                        part++;
                        continue;
                    }
                    visible = 1;
                    x2_xglMatrixMul(partMatrix, nmlModelDrawMatrix.rows, pxyPartMatrices[part->matrixIndex].rows);
                    if (x2_xglCullingExist()) {
                        sphereWorld = part->sphere;
                        sphereWorld.w = 1.0f;
                        x2_xglVectorMulMat(&sphereWorld, partMatrix, &sphereWorld);
                        sphereWorld.w = part->sphere.w;
                        visible = x2_nmlModelCalcClipCulling(camera, &sphereWorld) == 0;
                    }
                    x2__ModelCalcClipInitMat1(camera->volume[0].planeSet[0], partMatrix);
                    pxyPartVisibilityFlags[j] |= (u8)((x2__ModelCalcClipMat1(&part->sphere) & visible) << i);
                    part++;
                }
            } else {
                u8 *partFlagPtr;

                flags96 = 1 << i;
                partFlagPtr = pxyPartVisibilityFlags;
                for (j = 0; j < header->partCount; j++, partFlagPtr++) {
                    Vector4 sphereScaled;
                    int inside;

                    flags21 = (part->flags & 0x60) ? flags96 : 0;
                    if (flags21 != 0) {
                        *partFlagPtr |= flags21;
                        part++;
                        continue;
                    }
                    inside = 1;
                    x2_xglVectorCopy_001CC998(&sphereScaled, &part->sphere);
                    sphereScaled.w *= pxyModelScaleMax;
                    if ((pxyCurrentHeader->flags & 1) && x2_xglCullingExist()) {
                        inside = x2_nmlModelCalcClipCulling(camera, &sphereScaled) == 0;
                    }
                    *partFlagPtr |= (u8)((x2__ModelCalcClipMat1(&sphereScaled) & inside) << i);
                    part++;
                }
            }
        }
    }
}

typedef struct {
    int e[8][2];
} PxyShuffleTable;

const PxyShuffleTable x2_pxyDescrambleSwapTable = {.e = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {0, 2}, {1, 3}, {2, 0}, {3, 1}}};

void x2_pxyDescrambleHeader(PxyHeader *hdr) {
    PxyHeader *h;
    u8 *bytes;
    int i;
    int seed;
    u32 j;
    u8 pairTemp;
    PxyShuffleTable swapPairs;
    u8 shuffleTemp;
    int unused100;

    if (hdr->flags & 0x80000000) {
        h = hdr;
        bytes = (u8 *)hdr;
        seed = 0x16253495;
        j = 13;
        swapPairs = x2_pxyDescrambleSwapTable;
        for (i = *h->fileSize - 1; i >= 16; i--) {
            j = seed;
            j = ((2121 * i - 909) * (i - 1) + j) - 1;
            j = j % i;
            if (bytes[i] && bytes[j] && j >= 16) {
                shuffleTemp = bytes[i];
                bytes[i] = bytes[j];
                bytes[j] = shuffleTemp;
            }
        }
        i = 4;
        for (; i < (*h->fileSize >> 2); i++) {
            if (i * 4 >= *h->fileSize) {
                continue;
            }
            if (bytes[i * 4] || bytes[i * 4 + 1] || bytes[i * 4 + 2] || bytes[i * 4 + 3]) {
                pairTemp = bytes[i * 4 + swapPairs.e[i % 8][0]];
                bytes[i * 4 + swapPairs.e[i % 8][0]] = bytes[i * 4 + swapPairs.e[i % 8][1]];
                bytes[i * 4 + swapPairs.e[i % 8][1]] = pairTemp;
            }
        }
        hdr->flags &= 0x7fffffff;
    }
}

void x2_pxyDescrambleHeader(PxyHeader *hdr);
void x2_pxyEvaluateTracks(PxyHeader *);
void x2_pxyCalcFogFactors(PxyHeader *header);
void x2_pxyCalcModelBounds(PxyHeader *header);
void x2_pxyCalcCameraVisibility(void);
void x2_pxyCalcPartVisibility(PxyHeader *header);
void x2_pxyQueueBatch(PxySlot *slot, PxyPacket *packet);

/* Validates a "pxy" model header and queues its parts as opaque and translucent draw batches (shadow, light and fade
 * setup included). */
int x2_pxySubmitModel(PxyHeader *header) {
    XglCamera *camera;
    PxySlot *newSlot;
    PxySlot *slot;
    Vector4Elements vector;
    void *ptr;
    intptr_t i;
    intptr_t j;
    float fadeFullDistance;
    float fadeZeroDistance;
    float fadeFactor;
    Vector4 direction;
    PxyDrawEntry *entry;
    PxyDrawEntry *translucentEntry;
    PxyBatchTable *table;
    PxyBatch *batch;
    PxyBatchTable *translucentTable;
    PxyBatch *translucentBatch;
    intptr_t a;
    intptr_t b;
    intptr_t c;
    intptr_t d;
    PxySortWork work;
    PxySortWork *w;

    camera = x2_xglStudioSelectGetActiveCamera(pxyActiveCameraIndex);
    newSlot = 0;
    slot = 0;
    pxyModelHiddenFlag = 0;
    if (camera == 0) {
        x2_pxyResetGlobals();
        return 1;
    }
    if (pxyBatchedModelCount >= PXY_BATCH_MAX || pxyBatchTables[0].count >= PXY_BATCH_MAX) {
        x2_pxyResetGlobals();
        return 1;
    }
    if ((uintptr_t)header & 0xF) {
        x2_pxyResetGlobals();
        return 1;
    }
    if (header == 0 || header->magic[0] != 'p' || header->magic[1] != 'x' || header->magic[2] != 'y' ||
        (int)(header->version * 10.0f) <= 0) {
        x2_pxyResetGlobals();
        return 1;
    }
    x2_pxyDescrambleHeader(header);
    x2_pxyEvaluateTracks(header);
    if ((header->flags & 0x40) && (pxyFlags & 2)) {
        pxyFlags |= 1;
    }
    if ((header->flags & 0x100) && (pxyFlags & 8)) {
        pxyFlags |= 4;
    }
    if (header->flags & 0x800) {
        pxyFlags |= 0x8000;
    }
    if ((pxyFlags & 0x20) && !(pxyRenderLevel & 0x100)) {
        pxyFogParams = pxyGlobalFogPara;
        pxyFogColor = pxyGlobalFogColor;
        nmlRenderStatus |= NML_RENDER_FOG;
    }
    if (header->flags & 2) {
        if (pxyShadowMode == 1 || pxyShadowMode == 5 || pxyShadowMode == 4) {
            pxyRenderLevel |= 0x80;
        }
    }
    if (pxyRenderLevel & 0x10) {
        pxyVisibleOverride = -1;
    }
    if (pxyFlags & 0x80) {
        pxyFogColor.x = 0;
        pxyFogColor.y = 0;
        pxyFogColor.z = 0;
    }
    if (pxyFlags & 0x400) {
        nmlRenderStatus |= NML_RENDER_TRANSLUCENT_FIRST;
    }
    if (nmlRenderStatus & NML_RENDER_FOG_WHITE) {
        nmlRenderStatus |= NML_RENDER_FOG;
        pxyFogColor.x = 255.0f;
        pxyFogColor.y = 255.0f;
        pxyFogColor.z = 255.0f;
    }
    if (pxyCurrentLight->shadows[0].w == 0.0f) {
        vector.component[0] = pxyCurrentLight->directions[0][0];
        vector.component[2] = pxyCurrentLight->directions[0][2];
    } else {
        vector.component[0] = pxyCurrentLight->shadows[0].x;
        vector.component[2] = pxyCurrentLight->shadows[0].z;
    }
    if (vector.component[0] == 0.0f && vector.component[2] == 0.0f) {
        nmlRenderStatus |= NML_RENDER_LIGHT_VERTICAL;
    }
    if (pxyFlags & 0x80000) {
        if (strcmp(header->name, "MOM2_B04") == 0) {
            pxyMom2B04LightFlag = 1;
        } else if (pxyMom2B04LightFlag != 0) {
            ptr = &pxyState.light;
            ((XglLightSet *)ptr)->ambientColorLower.x = ((XglLightSet *)ptr)->ambientColor.x;
            ((XglLightSet *)ptr)->ambientColorLower.y = ((XglLightSet *)ptr)->ambientColor.y;
            ((XglLightSet *)ptr)->ambientColorLower.z = ((XglLightSet *)ptr)->ambientColor.z;
            ptr = pxyCurrentLight;
            ((XglLightSet *)ptr)->ambientColorLower.x = ((XglLightSet *)ptr)->ambientColor.x;
            ((XglLightSet *)ptr)->ambientColorLower.y = ((XglLightSet *)ptr)->ambientColor.y;
            ((XglLightSet *)ptr)->ambientColorLower.z = ((XglLightSet *)ptr)->ambientColor.z;
        }
    }
    pxyBatchedModelCount++;
    ptr = 0;
    pxyCurrentHeader = header;
    pxyParts = (PxyPart *)PXY_HEADER_AT(header, header->partOffset);
    pxyPartRanges = (PxyPartRange *)PXY_HEADER_AT(header, header->rangeOffset);
    pxyHeaderTable58 = PXY_HEADER_AT(header, header->materialOffset);
    pxyHeaderTable6C = PXY_HEADER_AT(header, header->geometryOffset);
    pxyHeaderTable3C = PXY_HEADER_AT(header, header->entryTableOffset);
    pxyDefaultPartMatrices = PXY_HEADER_AT(header, header->entryMatrixOffset);
    pxyDefaultJointMatrices = PXY_HEADER_AT(header, header->defaultJointOffset);
    pxyHeaderTable64 = PXY_HEADER_AT(header, header->jointMatrixOffset);
    pxyHeaderTable74 = PXY_HEADER_AT(header, header->trackHeaderOffset);
    pxyHeaderTable78 = PXY_HEADER_AT(header, header->trackTableOffset);
    if ((nmlRenderStatus & NML_RENDER_PART_MATRICES) || (header->flags & 0x88)) {
        if (nmlRenderStatus & NML_RENDER_FOG) {
            pxyGeometryFogFactors = x2_nmlPacketSetAttributeAlloc16N(header->geometryCount);
        }
    }
    pxyPartVisibilityFlags = x2_nmlPacketSetAttributeAlloc16N(header->partCount / 16 + 1);
    x2_xglVectorScaleXYZ(&pxyModelPosition, &pxyModelPosition, pxyModelScaleMax);
    memset(pxyPartVisibilityFlags, PXY_PART_VISIBLE, header->partCount);
    if (pxyPartMatrices == 0) {
        pxyPartMatrices = pxyDefaultPartMatrices;
    }
    x2_xglMatrixInverse(&nmlModelDrawInverseMatrix, &nmlModelDrawMatrix);
    if ((nmlRenderStatus & (NML_RENDER_CLIP_PLANE_ANGLE | NML_RENDER_CLIP_PLANE_PAIR | NML_RENDER_CLIP_PLANE_MASKED)) &&
        pxyClipPlanes != 0) {
        vector = (Vector4Elements){{0.0f, 0.0f, 1.0f, 0.0f}};
        for (i = 0; i < pxyClipPlaneCount; i++) {
            pxyClipPlanes->plane[i].component[3] = 1.0f;
            x2_xglMatrixStackLoad(nmlModelDrawInverseMatrix.rows);
            x2_xglMatrixStackMulVector(&pxyClipPlanes->plane[i].vector, &pxyClipPlanes->plane[i].vector);
            x2_xglMatrixStackRotY(pxyClipPlanes->angle[i].component[1]);
            x2_xglMatrixStackRotX(pxyClipPlanes->angle[i].component[0]);
            x2_xglMatrixStackMulVector(&vector.vector, &vector.vector);
            vector.component[3] = -(vector.component[0] * pxyClipPlanes->plane[i].component[0] +
                                    vector.component[1] * pxyClipPlanes->plane[i].component[1] +
                                    vector.component[2] * pxyClipPlanes->plane[i].component[2]);
            pxyClipPlanes->plane[i] = vector;
            pxyClipPlanes->angle[i].component[0] = pxyClipPlanes->angle[i].component[2];
            pxyClipPlanes->angle[i].component[1] = pxyClipPlanes->angle[i].component[3];
            pxyClipPlanes->angle[i].component[2] =
                pxyClipPlanes->angle[i].component[0] + pxyClipPlanes->angle[i].component[1];
        }
    }
    if (pxyParentHeader != 0) {
        i = pxySlotWriteIndex;
        for (j = PXY_SLOT_COUNT; j > 0; j--) {
            if (--i < 0) {
                i = PXY_SLOT_COUNT - 1;
            }
            if (pxyState.slots[i].packet != 0 && pxyState.slots[i].packet->header == pxyParentHeader) {
                slot = &pxyState.slots[i];
                ptr = slot->packet;
                pxyCurrentLight = ((PxyPacket *)ptr)->light;
                pxyCurrentShadow = ((PxyPacket *)ptr)->shadow;
                pxyShadowMatrix = ((PxyPacket *)ptr)->shadowMatrix;
                if (pxyTxyBlock == 0) {
                    pxyTxyBlock = ((PxyPacket *)ptr)->textureTable;
                }
                break;
            }
        }
        x2_pxyCalcFogFactors(header);
    } else {
        newSlot = &pxyState.slots[pxySlotWriteIndex++];
        if (pxySlotWriteIndex >= PXY_SLOT_COUNT) {
            pxySlotWriteIndex = 0;
        }
        x2_pxyCalcModelBounds(header);
        x2_pxyCalcCameraVisibility();
        x2_pxyCalcFogFactors(header);
    }
    if ((pxyFlags & 0x80010) && (header->flags & 2)) {
        fadeFullDistance = 173000.0f;
        fadeZeroDistance = 139000.0f;
        if (pxyFlags & 0x80000) {
            fadeFullDistance = 1073000.0f;
            fadeZeroDistance = 839000.0f;
        }
        if (pxyFadeMetric < fadeZeroDistance) {
            pxyReflTransparency = 0;
            pxyFadeAlpha = 0;
        } else if (pxyFadeMetric < fadeFullDistance) {
            pxyReflTransparency *=
                1.0f - zgs_console_div(fadeFullDistance - pxyFadeMetric, fadeFullDistance - fadeZeroDistance);
            pxyFadeAlpha *=
                1.0f - zgs_console_div(fadeFullDistance - pxyFadeMetric, fadeFullDistance - fadeZeroDistance);
        }
        if (pxyRenderLevel & 0x800) {
            pxyReflTransparency = 0;
        }
        if (pxyReflTransparency == 0.0f) {
            pxyRenderLevel |= 0x800;
        }
    }
    if (pxyRenderLevel & 0x1000) {
        fadeZeroDistance = 223000.0f;
        fadeFullDistance = 209000.0f;
        fadeFactor = 1.0f;
        if (pxyFadeMetric < fadeFullDistance) {
            fadeFactor = 0;
        } else if (pxyFadeMetric < fadeZeroDistance) {
            fadeFactor *= 1.0f - zgs_console_div(fadeZeroDistance - pxyFadeMetric, fadeZeroDistance - fadeFullDistance);
        }
        if (fadeFactor <= 0.0f) {
            x2_pxyResetGlobals();
            return 0;
        }
        if (fadeFactor < 1.0f) {
            nmlRenderStatus |= NML_RENDER_TRANSLUCENT;
            pxyReflTransparency *= fadeFactor;
            pxyTransparency *= fadeFactor;
            pxyCircleShadowScale *= fadeFactor;
            pxyFadeAlpha *= fadeFactor;
        }
    }
    if (!(nmlRenderStatus & NML_RENDER_HIDDEN) || (nmlRenderStatus & NML_RENDER_FORCE_VISIBLE)) {
        x2_pxyCalcPartVisibility(header);
        if (header->geometryCount < 0x100 && pxyHideMask != 0) {
            i = (intptr_t)pxyParts;
            for (j = 0; j < header->partCount; i += sizeof(PxyPart), j++) {
                if (pxyHideMask->bits[(s16)(((PxyPart *)i)->matrixIndex >> 5)] &
                    (1 << (s16)(((PxyPart *)i)->matrixIndex & 0x1F))) {
                    pxyPartVisibilityFlags[j] = pxyPartVisibilityFlags[j] & 0x7F;
                }
            }
        }
    }
    if (header->nJointMatrix != 0 && pxyJointMatrices == 0) {
        pxyJointMatrices = pxyDefaultJointMatrices;
    }
    /* PORT: with dynamic shadows the PS2 shadow projector / mode-3 plane passes are skipped, so
     * keep pxyShadowMode intact without running the PS2 close-range fadeMetric cutoff (< 139000). */
    if (pxyParentHeader == 0 && !x2_frame_dynamic_shadows()) {
        switch (pxyShadowMode) {
        case 1:
        case 4:
        case 5:
            if (!(header->flags & 1)) {
                x2_pxySetupShadowProjector(header);
            }
            break;
        case 3:
            pxyShadowMatrix = x2_nmlPacketSetAttributeAlloc16N(4);
            x2_xglMatrixUnit(pxyShadowMatrix->rows);
            if (pxyCurrentLight->shadows[0].w == 0.0f) {
                direction.x = pxyCurrentLight->directions[0][0];
                direction.y = 2.0f;
                direction.z = pxyCurrentLight->directions[0][2];
                if (pxyFlags & 0x10) {
                    direction.y = pxyCurrentLight->directions[0][1];
                }
            } else {
                direction.x = pxyCurrentLight->shadows[0].x;
                direction.y = pxyCurrentLight->shadows[0].y;
                direction.z = pxyCurrentLight->shadows[0].z;
            }
            x2_xglVectorNormal(&direction, &direction);
            if (direction.y != 0.0f) {
                pxyShadowMatrix->rows[1][0] = -direction.x / direction.y;
                pxyShadowMatrix->rows[1][2] = -direction.z / direction.y;
            } else {
                pxyShadowMatrix->rows[1][0] = 0;
                pxyShadowMatrix->rows[1][2] = 0;
            }
            pxyShadowMatrix->rows[1][1] = 0;
            pxyShadowMatrix->rows[3][1] = pxyShadowOffsetY + 0.005f;
            pxyShadowMatrix->rows[3][0] = -pxyShadowOffsetY * pxyShadowMatrix->rows[1][0];
            pxyShadowMatrix->rows[3][2] = -pxyShadowOffsetY * pxyShadowMatrix->rows[1][2];
            pxyShadowMatrix->rows[3][1] = pxyShadowPlaneHeight + 0.005f;
            pxyShadowMatrix->rows[3][0] = -pxyShadowPlaneHeight * pxyShadowMatrix->rows[1][0];
            pxyShadowMatrix->rows[3][2] = -pxyShadowPlaneHeight * pxyShadowMatrix->rows[1][2];
            break;
        case 2: break;
        }
    }
    j = (intptr_t)x2_nml_frame_copy(&pxyNext, sizeof(pxyNext));
    i = (intptr_t)((PxyPacket *)j)->ranges;
    ptr = &((PxyPacket *)j)->ranges[1];
    entry = &pxyDrawEntryTable[pxyOpaqueEntryCursor];
    translucentEntry = &pxyDrawEntryTable[pxyTranslucentEntryCursor];
    table = &pxyBatchTables[0];
    batch = &table->batches[table->count];
    translucentTable = &pxyBatchTables[1];
    translucentBatch = &translucentTable->batches[translucentTable->count];
    if (slot == 0) {
        batch->start = pxyOpaqueEntryCursor;
        batch->count = 0;
        batch->depth = x2_xglPointLength(&((PxyPacket *)j)->center, &camera->travel.position) + nmlModelSortOffset;
        batch->flags = ((PxyPacket *)j)->renderStatus;
        batch->unk10 = -1;
        batch->next = -1;
        batch->packet = (PxyPacket *)j;
        batch->translucent = translucentBatch;
        translucentBatch->start = pxyTranslucentEntryCursor;
        translucentBatch->count = 0;
        translucentBatch->depth = 0;
        translucentBatch->flags = ((PxyPacket *)j)->renderStatus;
        translucentBatch->unk10 = -1;
        translucentBatch->next = -1;
        translucentBatch->packet = (PxyPacket *)j;
    } else {
        batch = &table->batches[slot->batch];
        translucentBatch = &translucentTable->batches[slot->translucentBatch];
        if (!(translucentBatch->flags & 4) && (((PxyPacket *)j)->renderStatus & 4)) {
            translucentBatch->flags |= 0x80000000;
        }
        batch->flags |= 0x400000;
        translucentBatch->flags |= 0x400000;
        translucentBatch->flags |= ((PxyPacket *)j)->renderStatus & 8;
        entry = &pxyDrawEntryTable[batch->start + batch->count];
        translucentEntry = &pxyDrawEntryTable[translucentBatch->start + translucentBatch->count];
    }
    if ((nmlRenderStatus & (NML_RENDER_CLIP_PLANE_MASKED | NML_RENDER_PART_MATRICES)) || (header->flags & 0x88)) {
        batch->flags |= 0x40000000;
        translucentBatch->flags |= 0x40000000;
    }
    if (header->flags & 0x40) {
        batch->flags |= 0x4000000;
        translucentBatch->flags |= 0x4000000;
    }
    if (header->flags & 0x100) {
        batch->flags |= 0x2000000;
        translucentBatch->flags |= 0x2000000;
    }
    if ((header->flags & 0x800) || (nmlRenderStatus & NML_RENDER_SOURCE_PASS)) {
        batch->flags |= 0x20000;
        translucentBatch->flags |= 0x20000;
    }
    if (pxyRenderLevel & 0x40) {
        batch->flags |= 0x100000;
        translucentBatch->flags |= 0x100000;
    }
    if (header->flags & 0x200) {
        batch->flags |= 0x800000;
        translucentBatch->flags |= 0x800000;
    }
    if (((PxyPacket *)j)->levelTable != 0) {
        batch->flags |= 0x80000000;
        translucentBatch->flags |= 0x80000000;
    }
    if ((header->flags & 0x20) || (nmlRenderStatus & NML_RENDER_ZWRITE)) {
        batch->flags |= 0x8000000;
        translucentBatch->flags |= 0x8000000;
    }
    if (!(((PxyPacket *)j)->renderStatus & 4)) {
        for (a = 0; a < header->layerCount; a++) {
            c = (intptr_t)&((PxyPacket *)j)->parts[((PxyPartRange *)i)->first];
            d = ((PxyPartRange *)i)->count;
            if (!(nmlRenderStatus & NML_RENDER_HIDDEN) || (nmlRenderStatus & NML_RENDER_FORCE_VISIBLE)) {
                for (b = 0; b < d; b++, c += sizeof(PxyPart)) {
                    if (((PxyPart *)c)->layer == a) {
                        if (!(((PxyPacket *)j)->partFlags[((PxyPart *)c)->index] & PXY_PART_VISIBLE)) {
                            continue;
                        }
                        if ((header->flags & 1) &&
                            !(((PxyPacket *)j)->partFlags[((PxyPart *)c)->index] & PXY_PART_LOD_MASK)) {
                            continue;
                        }
                        if (batch->start + batch->count >= PXY_OPAQUE_ENTRY_END) {
                            break;
                        }
                        entry->part = (PxyPart *)c;
                        (entry++)->packet = (PxyPacket *)j;
                        batch->count++;
                    }
                }
            }
        }
    }
    if (((PxyPacket *)j)->renderStatus & 4) {
        for (d = 0; d < header->layerCount; d++) {
            b = (intptr_t)&((PxyPacket *)j)->parts[((PxyPartRange *)i)->first];
            a = ((PxyPartRange *)i)->count;
            if (!(nmlRenderStatus & NML_RENDER_HIDDEN) || (nmlRenderStatus & NML_RENDER_FORCE_VISIBLE)) {
                for (c = 0; c < a; c++, b += sizeof(PxyPart)) {
                    if (((PxyPart *)b)->layer == d) {
                        if (!(((PxyPacket *)j)->partFlags[((PxyPart *)b)->index] & PXY_PART_VISIBLE)) {
                            continue;
                        }
                        if (((PxyPart *)b)->flags & 0x10) {
                            continue;
                        }
                        if ((header->flags & 1) &&
                            !(((PxyPacket *)j)->partFlags[((PxyPart *)b)->index] & PXY_PART_LOD_MASK)) {
                            continue;
                        }
                        if (translucentBatch->start + translucentBatch->count >= PXY_TRANSLUCENT_ENTRY_END) {
                            break;
                        }
                        translucentEntry->part = (PxyPart *)b;
                        (translucentEntry++)->packet = (PxyPacket *)j;
                        translucentBatch->count++;
                    }
                }
            }
        }
    }
    if (!(((PxyPacket *)j)->unmodeled_D4 & 1)) {
        if (!(nmlRenderStatus & NML_RENDER_HIDDEN) || (nmlRenderStatus & NML_RENDER_FORCE_VISIBLE)) {
            for (d = header->layerCount - 1; d >= 0; d--) {
                b = (intptr_t)&((PxyPacket *)j)->parts[((PxyPartRange *)ptr)->first];
                if (header->flags & 0x200) {
                    for (c = 0; c < ((PxyPartRange *)ptr)->count; c++, b += sizeof(PxyPart)) {
                        if (((PxyPart *)b)->layer == d) {
                            if (((PxyPacket *)j)->partFlags[((PxyPart *)b)->index] & PXY_PART_MERGED) {
                                continue;
                            }
                            if (((((PxyPart *)b)->flags & 0x80) || !(((PxyPart *)b)->flags & 0x40)) &&
                                !(((PxyPart *)b)->flags & 0x200)) {
                                if (!(((PxyPart *)b)->flags & 0x240)) {
                                    if (!(((PxyPacket *)j)->partFlags[((PxyPart *)b)->index] & PXY_PART_VISIBLE)) {
                                        continue;
                                    }
                                    if ((header->flags & 1) &&
                                        !(((PxyPacket *)j)->partFlags[((PxyPart *)b)->index] & PXY_PART_LOD_MASK)) {
                                        continue;
                                    }
                                }
                                if (translucentBatch->start + translucentBatch->count >= PXY_TRANSLUCENT_ENTRY_END) {
                                    break;
                                }
                                translucentEntry->part = (PxyPart *)b;
                                (translucentEntry++)->packet = (PxyPacket *)j;
                                translucentBatch->count++;
                                if (((PxyPart *)b)->flags & 0x80) {
                                    for (a = c + 1; a < ((PxyPartRange *)ptr)->count; a++) {
                                        if (((PxyPart *)b + 1)->flags & 0x80) {
                                            break;
                                        }
                                        if (((PxyPart *)b + 1)->flags & 0x240) {
                                            if (translucentBatch->start + translucentBatch->count >=
                                                PXY_TRANSLUCENT_ENTRY_END) {
                                                break;
                                            }
                                            c++;
                                            b += sizeof(PxyPart);
                                            translucentEntry->part = (PxyPart *)b;
                                            (translucentEntry++)->packet = (PxyPacket *)j;
                                            ((PxyPacket *)j)->partFlags[((PxyPart *)b)->index] =
                                                ((PxyPacket *)j)->partFlags[((PxyPart *)b)->index] | PXY_PART_MERGED;
                                            translucentBatch->count++;
                                        } else {
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    if (((PxyPacket *)j)->drawFlags & 2) {
                        break;
                    }
                } else {
                    a = ((PxyPartRange *)ptr)->count;
                    if (!(header->flags & 0x1000) || header->sortEntryOffset == 0) {
                        for (c = 0; c < a; c++, b += sizeof(PxyPart)) {
                            if (((PxyPart *)b)->layer == d) {
                                if (!(((PxyPacket *)j)->partFlags[((PxyPart *)b)->index] & PXY_PART_VISIBLE)) {
                                    continue;
                                }
                                if ((header->flags & 1) &&
                                    !(((PxyPacket *)j)->partFlags[((PxyPart *)b)->index] & PXY_PART_LOD_MASK)) {
                                    continue;
                                }
                                if (translucentBatch->start + translucentBatch->count >= PXY_TRANSLUCENT_ENTRY_END) {
                                    break;
                                }
                                translucentEntry->part = (PxyPart *)b;
                                (translucentEntry++)->packet = (PxyPacket *)j;
                                translucentBatch->count++;
                            }
                        }
                    } else {
                        w = &work;
                        w->sortEntries = (PxySortEntry *)PXY_HEADER_AT(header, header->sortEntryOffset);
                        w->entryCount = 0;
                        w->group = w->groups;
                        w->entries = translucentEntry;
                        w->groupCount = 0;
                        w->group->count = 0;
                        w->item = w->group->items;
                        w->item->count = 0;
                        w->matrixSet = pxyGlobalMatrices;
                        w->matrices = pxyJointMatrices;
                        x2_xglMatrixCopy_001CC9C4(w->matrix, nmlModelDrawMatrix.rows);
                        x2_xglVectorCopy_001CC998(&w->eye, &camera->travel.position);
                        for (c = 0; c < a; c++, b += sizeof(PxyPart)) {
                            if (((PxyPart *)b)->layer == d) {
                                if (!(((PxyPacket *)j)->partFlags[((PxyPart *)b)->index] & PXY_PART_VISIBLE)) {
                                    continue;
                                }
                                if ((header->flags & 1) &&
                                    !(((PxyPacket *)j)->partFlags[((PxyPart *)b)->index] & PXY_PART_LOD_MASK)) {
                                    continue;
                                }
                                if (translucentBatch->start + translucentBatch->count >= PXY_TRANSLUCENT_ENTRY_END) {
                                    break;
                                }
                                translucentEntry->part = (PxyPart *)b;
                                (translucentEntry++)->packet = (PxyPacket *)j;
                                translucentBatch->count++;
                                w->entryCount++;
                            }
                        }
                        {
                            for (w->i = 0; w->i < w->entryCount; w->i++) {
                                w->sortEntry = &w->sortEntries[w->entries[w->i].part->matrixIndex];
                                if (w->sortEntry->key >= 0) {
                                    if (w->item->count == 0 || w->item->key != w->sortEntry->key) {
                                        if (w->item->count != 0) {
                                            w->item++;
                                            w->group->count++;
                                        }
                                        w->item->start = w->i;
                                        w->item->count = 1;
                                        w->item->key = w->sortEntry->key;
                                        w->item->matrix = w->sortEntry->matrix;
                                        x2_xglVectorCopy_001CC998(w->item, w->sortEntry);
                                    } else {
                                        w->item->count++;
                                    }
                                    if (w->i == w->entryCount - 1) {
                                        w->group->count++;
                                        w->group++;
                                        w->groupCount++;
                                        w->group->count = 0;
                                        w->item = w->group->items;
                                        w->item->count = 0;
                                    }
                                } else if (w->item->count != 0) {
                                    w->group->count++;
                                    w->group++;
                                    w->groupCount++;
                                    w->group->count = 0;
                                    w->item = w->group->items;
                                    w->item->count = 0;
                                }
                            }
                        }
                        w->group = w->groups;
                        for (w->i = 0; w->i < w->groupCount; w->i++, w->group++) {
                            w->item = w->group->items;
                            w->group->start = w->group->items[0].start;
                            w->group->entryCount = 0;
                            for (w->j = 0; w->j < w->group->count; w->j++, w->item++) {
                                w->group->entryCount += w->item->count;
                                w->group->sorted[w->j] = w->item;
                                w->item->position.w = 1.0f;
                                if (w->item->matrix >= 0 && w->matrixSet != 0 && w->matrices != 0) {
                                    x2_xglMatrixStackLoad(w->matrix);
                                    x2_xglMatrixStackMul(w->matrices[w->item->matrix].rows);
                                    x2_xglMatrixStackMulVector(&w->item->position, &w->item->position);
                                    w->item->depth = x2_xglPointLength(&w->item->position, &w->eye);
                                } else {
                                    x2_xglMatrixStackLoad(w->matrix);
                                    x2_xglMatrixStackMulVector(&w->item->position, &w->item->position);
                                    w->item->depth = x2_xglPointLength(&w->item->position, &w->eye);
                                }
                            }
                            {
                                do {
                                    w->swapped = 0;
                                    w->cursor = w->group->sorted;
                                    for (w->j = 0; w->j < w->group->count - 1; w->j++, w->cursor++) {
                                        if (w->cursor[0]->depth < w->cursor[1]->depth) {
                                            w->swapped = *w->cursor;
                                            *w->cursor = w->cursor[1];
                                            w->cursor[1] = w->swapped;
                                        }
                                    }
                                } while (w->swapped != 0);
                            }
                            w->out = w->buffer;
                            w->cursor = w->group->sorted;
                            for (w->j = 0; w->j < w->group->count; w->j++, w->cursor++) {
                                memcpy(w->out, &w->entries[(*w->cursor)->start], (*w->cursor)->count * sizeof(PxyDrawEntry));
                                w->out += (*w->cursor)->count;
                            }
                            memcpy(&w->entries[w->group->start], w->buffer, w->group->entryCount * sizeof(PxyDrawEntry));
                        }
                    }
                }
            }
        }
    }
    x2_pxyQueueBatch(newSlot, (PxyPacket *)j);
    pxyOpaqueEntryCursor += batch->count;
    pxyTranslucentEntryCursor += translucentBatch->count;
    x2_pxyResetGlobals();
    return 0;
}

void x2_pxyQueueBatchBasic(PxySlot *slot, PxyPacket *packet);

/* Reduced variant of pxySubmitModel: no header validation, shadow or fade setup; queues the parts as draw batches. */
int x2_pxySubmitModelBasic(PxyHeader *header) {
    XglCamera *camera;
    PxySlot *newSlot;
    intptr_t j;
    intptr_t i;
    void *ptr;
    PxyDrawEntry *entry;
    PxyDrawEntry *translucentEntry;
    PxyBatchTable *table;
    PxyBatch *batch;
    PxyBatchTable *translucentTable;
    PxyBatch *translucentBatch;
    intptr_t a;
    intptr_t b;
    intptr_t c;
    intptr_t d;

    camera = x2_xglStudioSelectGetActiveCamera(pxyActiveCameraIndex);
    newSlot = 0;
    pxyModelHiddenFlag = 0;
    if (pxyBatchedModelCount >= PXY_BATCH_MAX || pxyBatchTables[0].count >= PXY_BATCH_MAX) {
        x2_pxyResetGlobals();
        return 1;
    }
    x2_pxyEvaluateTracks(header);
    if ((header->flags & 0x100) && (pxyFlags & 8)) {
        pxyFlags |= 4;
    }
    if (pxyRenderLevel & 0x10) {
        pxyVisibleOverride = -1;
    }
    if (pxyFlags & 0x80) {
        pxyFogColor.x = 0;
        pxyFogColor.y = 0;
        pxyFogColor.z = 0;
    }
    if (pxyFlags & 0x400) {
        nmlRenderStatus |= NML_RENDER_TRANSLUCENT_FIRST;
    }
    pxyBatchedModelCount++;
    pxyCurrentHeader = header;
    pxyParts = (PxyPart *)PXY_HEADER_AT(header, header->partOffset);
    pxyPartRanges = (PxyPartRange *)PXY_HEADER_AT(header, header->rangeOffset);
    pxyHeaderTable58 = PXY_HEADER_AT(header, header->materialOffset);
    pxyHeaderTable6C = PXY_HEADER_AT(header, header->geometryOffset);
    pxyHeaderTable3C = PXY_HEADER_AT(header, header->entryTableOffset);
    pxyDefaultPartMatrices = PXY_HEADER_AT(header, header->entryMatrixOffset);
    pxyDefaultJointMatrices = PXY_HEADER_AT(header, header->defaultJointOffset);
    pxyHeaderTable64 = PXY_HEADER_AT(header, header->jointMatrixOffset);
    pxyHeaderTable74 = PXY_HEADER_AT(header, header->trackHeaderOffset);
    pxyHeaderTable78 = PXY_HEADER_AT(header, header->trackTableOffset);
    pxyPartVisibilityFlags = x2_nmlPacketSetAttributeAlloc16N(header->partCount / 16 + 1);
    x2_xglVectorScaleXYZ(&pxyModelPosition, &pxyModelPosition, pxyModelScaleMax);
    memset(pxyPartVisibilityFlags, PXY_PART_VISIBLE, header->partCount);
    pxyPartMatrices = pxyDefaultPartMatrices;
    x2_xglMatrixInverse(&nmlModelDrawInverseMatrix, &nmlModelDrawMatrix);
    newSlot = &pxyState.slots[pxySlotWriteIndex++];
    if (pxySlotWriteIndex >= PXY_SLOT_COUNT) {
        pxySlotWriteIndex = 0;
    }
    x2_pxyCalcModelBounds(header);
    x2_pxyCalcCameraVisibility();
    if (!(nmlRenderStatus & NML_RENDER_HIDDEN) || (nmlRenderStatus & NML_RENDER_FORCE_VISIBLE)) {
        x2_pxyCalcPartVisibility(header);
        if (header->geometryCount < 0x100 && pxyHideMask != 0) {
            i = (intptr_t)pxyParts;
            for (j = 0; j < header->partCount; i += sizeof(PxyPart), j++) {
                if (pxyHideMask->bits[(s16)(((PxyPart *)i)->matrixIndex >> 5)] &
                    (1 << (s16)(((PxyPart *)i)->matrixIndex & 0x1F))) {
                    pxyPartVisibilityFlags[j] = pxyPartVisibilityFlags[j] & 0x7F;
                }
            }
        }
    }
    i = (intptr_t)x2_nml_frame_copy(&pxyNext, sizeof(pxyNext));
    j = (intptr_t)((PxyPacket *)i)->ranges;
    ptr = &((PxyPacket *)i)->ranges[1];
    entry = &pxyDrawEntryTable[pxyOpaqueEntryCursor];
    translucentEntry = &pxyDrawEntryTable[pxyTranslucentEntryCursor];
    table = &pxyBatchTables[0];
    batch = &table->batches[table->count];
    translucentTable = &pxyBatchTables[1];
    translucentBatch = &translucentTable->batches[translucentTable->count];
    batch->start = pxyOpaqueEntryCursor;
    batch->count = 0;
    batch->depth = x2_xglPointLength(&((PxyPacket *)i)->center, &camera->travel.position) + nmlModelSortOffset;
    batch->flags = ((PxyPacket *)i)->renderStatus;
    batch->unk10 = -1;
    batch->next = -1;
    batch->packet = (PxyPacket *)i;
    batch->translucent = translucentBatch;
    translucentBatch->start = pxyTranslucentEntryCursor;
    translucentBatch->count = 0;
    translucentBatch->depth = 0;
    translucentBatch->flags = ((PxyPacket *)i)->renderStatus;
    translucentBatch->unk10 = -1;
    translucentBatch->next = -1;
    translucentBatch->packet = (PxyPacket *)i;
    if (header->flags & 0x100) {
        batch->flags |= 0x2000000;
        translucentBatch->flags |= 0x2000000;
    }
    if (pxyRenderLevel & 0x40) {
        batch->flags |= 0x100000;
        translucentBatch->flags |= 0x100000;
    }
    if ((header->flags & 0x20) || (nmlRenderStatus & NML_RENDER_ZWRITE)) {
        batch->flags |= 0x8000000;
        translucentBatch->flags |= 0x8000000;
    }
    if (!(((PxyPacket *)i)->renderStatus & 4)) {
        for (a = 0; a < header->layerCount; a++) {
            c = (intptr_t)&((PxyPacket *)i)->parts[((PxyPartRange *)j)->first];
            d = ((PxyPartRange *)j)->count;
            if (!(nmlRenderStatus & NML_RENDER_HIDDEN) || (nmlRenderStatus & NML_RENDER_FORCE_VISIBLE)) {
                for (b = 0; b < d; b++, c += sizeof(PxyPart)) {
                    if (((PxyPart *)c)->layer == a) {
                        if (!(((PxyPacket *)i)->partFlags[((PxyPart *)c)->index] & PXY_PART_VISIBLE)) {
                            continue;
                        }
                        if (batch->start + batch->count >= PXY_OPAQUE_ENTRY_END) {
                            break;
                        }
                        entry->part = (PxyPart *)c;
                        (entry++)->packet = (PxyPacket *)i;
                        batch->count++;
                    }
                }
            }
        }
    }
    if (((PxyPacket *)i)->renderStatus & 4) {
        for (d = 0; d < header->layerCount; d++) {
            b = (intptr_t)&((PxyPacket *)i)->parts[((PxyPartRange *)j)->first];
            a = ((PxyPartRange *)j)->count;
            if (!(nmlRenderStatus & NML_RENDER_HIDDEN) || (nmlRenderStatus & NML_RENDER_FORCE_VISIBLE)) {
                for (c = 0; c < a; c++, b += sizeof(PxyPart)) {
                    if (((PxyPart *)b)->layer == d) {
                        if (!(((PxyPacket *)i)->partFlags[((PxyPart *)b)->index] & PXY_PART_VISIBLE)) {
                            continue;
                        }
                        if (((PxyPart *)b)->flags & 0x10) {
                            continue;
                        }
                        if (translucentBatch->start + translucentBatch->count >= PXY_TRANSLUCENT_ENTRY_END) {
                            break;
                        }
                        translucentEntry->part = (PxyPart *)b;
                        (translucentEntry++)->packet = (PxyPacket *)i;
                        translucentBatch->count++;
                    }
                }
            }
        }
    }
    if (!(((PxyPacket *)i)->unmodeled_D4 & 1)) {
        if (!(nmlRenderStatus & NML_RENDER_HIDDEN) || (nmlRenderStatus & NML_RENDER_FORCE_VISIBLE)) {
            for (d = header->layerCount - 1; d >= 0; d--) {
                b = (intptr_t)&((PxyPacket *)i)->parts[((PxyPartRange *)ptr)->first];
                a = ((PxyPartRange *)ptr)->count;
                for (c = 0; c < a; c++, b += sizeof(PxyPart)) {
                    if (((PxyPart *)b)->layer == d) {
                        if (!(((PxyPacket *)i)->partFlags[((PxyPart *)b)->index] & PXY_PART_VISIBLE)) {
                            continue;
                        }
                        if (translucentBatch->start + translucentBatch->count >= PXY_TRANSLUCENT_ENTRY_END) {
                            break;
                        }
                        translucentEntry->part = (PxyPart *)b;
                        (translucentEntry++)->packet = (PxyPacket *)i;
                        translucentBatch->count++;
                    }
                }
            }
        }
    }
    x2_pxyQueueBatchBasic(newSlot, (PxyPacket *)i);
    pxyOpaqueEntryCursor += batch->count;
    pxyTranslucentEntryCursor += translucentBatch->count;
    x2_pxyResetGlobals();
    return 0;
}

void x2_pxyPlayEntryGroup(int group) {
    int i;
    PxyEntry *entry;

    if (((1 << group) & (unsigned int)pxyEntryGroupMask) != 0) {
        for (i = 0; i < pxyEntryCount; i++) {
            entry = &pxyEntryQueue[i];
            if (entry->group == group) {
                entry->draw(entry->data);
            }
        }
    }
}

void x2_pxyPlayEntryGroupFiltered(int group, int filter) {
    int i;
    PxyEntry *entry;
    register int mask;

    mask = 1 << group;
    if ((mask & pxyEntryGroupMask) != 0) {
        for (i = 0; i < pxyEntryCount; i++) {
            entry = &pxyEntryQueue[i];
            if (entry->group == group) {
                if (entry->flag == filter) {
                    entry->draw(entry->data);
                }
            }
        }
    }
}

/* PORT, for the debug detectors: the entries in use of the queues, 0 the entry queue, 1 the draw
 * entry table (its opaque part from the start and its translucent part from entry 0x1000 on);
 * -1 for another queue. */
int x2_nmlModelQueueUsage(int queue, int *limit) {
    switch (queue) {
    case 0:
        *limit = (int)(sizeof(pxyEntryQueue) / sizeof(pxyEntryQueue[0]));
        return pxyEntryCount;
    case 1:
        *limit = (int)(sizeof(pxyDrawEntryTable) / sizeof(pxyDrawEntryTable[0]));
        return pxyOpaqueEntryCursor + (pxyTranslucentEntryCursor - 0x1000);
    default: return -1;
    }
}

/*
 * PORT: the entry queue. The original's callers queued packets of drawing registers under a key
 * (nmlModelDirectSend), which the flush sent where it played the key's group: (key % 12) >> 1, the
 * groups 0, 1 and 4 inside the passes of each camera (for the camera given as the entry's flag),
 * group 3 before the cameras, group 2 after them and group 5 with the hooks at the end of the
 * frame. Here a caller queues a draw function, which the flush calls at that place with user.
 */
void x2_nmlModelDirectDraw(int key, void (*draw)(void *user), void *user) {
    PxyEntry *entry;

    if (pxyFlushDoneFlag != 0 || pxyEntryCount >= 3048 || draw == 0) {
        return;
    }
    entry = &pxyEntryQueue[pxyEntryCount];
    entry->data = user;
    entry->draw = draw;
    entry->flag = 0;
    entry->group = (key % 12) >> 1;
    entry->row = key / 12;
    pxyEntryGroupMask |= 1 << entry->group;
    pxyEntryCount += 1;
}

/* 2D draws queued under a key, kept in the library's frame memory until their group is played. */
typedef struct PxyDirectDraws {
    ZrState state;
    int kind;  /* X2_DRAW_, or -1 for a strip of the render services' vertices */
    int count; /* vertices */
    int width, height;
    X2DrawVertex *vertices;
    Zr2dVertex *strip;
} PxyDirectDraws;

static void pxy_direct_draws_play(void *user) {
    const PxyDirectDraws *draws = user;
    ZrFrame *frame = x2_frame_current();

    /* The parts of the open scene view come first. */
    x2_pxyViewClose();
    if (draws->kind >= 0) {
        x2_draw_primitives(&draws->state, draws->kind, draws->vertices, draws->count, draws->width, draws->height);
    } else if (frame != 0) {
        zr_2d_set_state(frame, &draws->state);
        zr_2d_strip(frame, draws->strip, (uint32_t)draws->count);
    }
}

void x2_nmlModelDirectPrimitives(int key, const ZrState *state, int kind, const X2DrawVertex *vertices, int count,
                                 int width, int height) {
    PxyDirectDraws *draws;

    if (count <= 0 || (draws = x2_nml_frame_alloc(sizeof(*draws))) == 0) {
        return;
    }
    memset(draws, 0, sizeof(*draws));
    draws->vertices = x2_nml_frame_copy(vertices, (size_t)count * sizeof(*vertices));
    if (draws->vertices == 0) {
        return;
    }
    draws->state = *state;
    draws->kind = kind;
    draws->count = count;
    draws->width = width;
    draws->height = height;
    x2_nmlModelDirectDraw(key, pxy_direct_draws_play, draws);
}

void x2_nmlModelDirectStrip(int key, const ZrState *state, const Zr2dVertex *vertices, int count) {
    PxyDirectDraws *draws;

    if (count <= 0 || (draws = x2_nml_frame_alloc(sizeof(*draws))) == 0) {
        return;
    }
    memset(draws, 0, sizeof(*draws));
    draws->strip = x2_nml_frame_copy(vertices, (size_t)count * sizeof(*vertices));
    if (draws->strip == 0) {
        return;
    }
    draws->state = *state;
    draws->kind = -1;
    draws->count = count;
    x2_nmlModelDirectDraw(key, pxy_direct_draws_play, draws);
}

int x2_pxyPartNotInIndexList(PxyPacket *packet, PxyDrawWork *work) {
    if (packet->shadowReceiverParts != 0) {
        int i = 0;

        for (i = 0; i < 16; i++) {
            if (packet->shadowReceiverParts[i] == 0xFF) {
                break;
            }
            if (work->part->index == packet->shadowReceiverParts[i]) {
                return 0;
            }
        }
        return 1;
    }
    return 0;
}


int x2_pxyPartNotInIndexList(PxyPacket *packet, PxyDrawWork *work);

/* Draws the batches of shadow caster `caster` into its shadow texture at frameBase. */
void x2_pxyDrawShadowCaster(int caster, u32 frameBase) {
    int i;
    PxyPacket *packet;
    PxyShadow *shadow;
    int savedPass;

    packet = pxyState.shadowBatches[caster]->packet;
    shadow = packet->shadow;
    savedPass = pxyDrawPass;
    pxyDrawWork->frameBase = frameBase;
    pxyDrawWork->unk28 = 0;
    x2_nmlPacketClrModelCache();
    x2_nmlPacketClrMatrixCache();
    {

        x2_pxyEmitDepthMask(1, 1);
        x2_pxyEmitAlphaCorrection(1, 0);
        x2_pxyEmitTest(1, 0, 0, 0, 0, 0, 0, 1, 2);
        x2_pxyEmitClamp(shadow->clamp);
        x2_pxyEmitTextureValue(shadow->tex0);
        x2_pxyEmitBlendValue(1, shadow->alphaData);
    }
    x2_nmlPacketClrMatrixCache();
    for (i = 0; i < pxyOverlayBatchCount; i++) {
        int pass;
        AlignedVector4 v;
        void *q;
        Matrix m;
        Vector4 box[2];
        Vector4 position;
        AlignedVector4 sphere;
        Matrix local;

        pxyDrawWork->batch = pxyState.overlayBatches[i];
        if ((pxyFlags & 0x10) && !(pxyFlags & 0x40000) && (packet->drawMode == 1 || packet->drawMode == 4) &&
            packet->lowerClipHeight < packet->upperClipHeight) {
            v = (AlignedVector4){0.0f, -1.0f, 0.0f, 0.0f};
            v.w = -(v.x * packet->center.x + v.y * packet->lowerClipHeight + v.z * packet->center.z);
            if (pxyDrawWork->batch->packet->planes == 0) {
                pxyDrawWork->batch->packet->planes = x2_nmlPacketSetAttributeAlloc16N(5);
            }
            pxyDrawWork->batch->packet->planes->plane[0] = v;
            pxyDrawWork->batch->packet->planes->plane[1] = v;
            v = (AlignedVector4){0.0f, 1.0f, 0.0f, 0.0f};
            v.w = -(v.x * packet->center.x + v.y * packet->upperClipHeight + v.z * packet->center.z);
            if (pxyDrawWork->batch->packet->planes == 0) {
                pxyDrawWork->batch->packet->planes = x2_nmlPacketSetAttributeAlloc16N(5);
            }
            pxyDrawWork->batch->packet->planes->plane[1] = v;
            pxyDrawWork->batch->packet->planeCount = 2;
            pxyDrawWork->batch->packet->renderStatus |= 0x4000;
        }
        x2_pxyEmitTarget(1, frameBase, pxyDrawWork->batch->packet->frameWriteMask | 0xFF000000);
        x2_pxyEmitTarget(2, frameBase, pxyDrawWork->batch->packet->frameWriteMask | 0xFF000000);
        for (pass = 0; pass < 2; pass++) {
            pxyDrawWork->lastPacket = pxyDrawWork->batch->packet;
            pxyDrawPass = pass;
            x2_pxySetDrawPass(pxyDrawPass);
            if (pass != 0) {
                pxyDrawWork->batch = pxyDrawWork->batch->translucent;
            }
            if (!((x2_pxyCameraEnable[pxyCurrentCamera] == 1 || pxyCurrentCamera == pxyDrawWork->batch->packet->camera) &&
                  pxyDrawWork->batch->packet->cameraMask[pxyCurrentCamera] != 0)) {
                continue;
            }
            pxyDrawWork->batch->packet->renderStatus |= 0x20000000;
            x2_pxyUploadPacketState(pxyDrawWork->batch->packet->renderStatus & 4, pxyDrawWork->batch->packet);
            x2_nmlPacketAddTransMicrocode(pxyDrawWork->batch->packet);
            x2_xglMatrixStackLoad(shadow->textureInverse.rows);
            x2_xglMatrixStackMul(pxyDrawWork->batch->packet->localMatrix);
            x2_xglMatrixStackSave(m.rows);
            x2_pxyEmitShadowProjection(&m, &shadow->uv);
            x2_xglMatrixUnit(m.rows);
            shadow->center.w = 1.0f;
            shadow->lighting.direction.w = 0;
            x2_xglVectorCopy_001CC998(m.rows[3], &shadow->lighting.direction);
            m.rows[0][3] = m.rows[3][0];
            m.rows[1][3] = m.rows[3][1];
            m.rows[2][3] = m.rows[3][2];
            m.rows[0][2] = shadow->center.x;
            m.rows[1][2] = shadow->center.y;
            m.rows[2][2] = shadow->center.z;
            m.rows[0][0] = zgs_console_div(128.0f, packet->center.w * 2.0f);
            if (packet->drawMode == 4) {
                m.words[0][1] = 1;
            }
            if (pxyFlags & 0x20000) {
                m.words[1][0] = 1;
            }
            x2_pxyEmitShadowReceiver(&m);
            pxyDrawWork->entry = &pxyDrawEntryTable[pxyDrawWork->batch->start];
            for (pxyDrawWork->i = 0; pxyDrawWork->i < pxyDrawWork->batch->count;
                 pxyDrawWork->i++, pxyDrawWork->entry++) {
                pxyDrawWork->packet = pxyDrawWork->entry->packet;
                pxyDrawWork->part = pxyDrawWork->entry->part;
                if (pxyDrawWork->packet->header->flags & 0x80) {
                    break;
                }
                if (x2_pxyPartNotInIndexList(packet, pxyDrawWork)) {
                    continue;
                }
                if (pxyDrawWork->part->flags & 0x1000) {
                    continue;
                }
                if (pxyFlags & 0x10) {
                    if (pxyShadowCasterMode == 2) {
                        if (pass != 0 && !(pxyDrawWork->part->flags & 0x20000)) {
                            continue;
                        }
                        if (pass == 0 && !(pxyDrawWork->part->flags & 0x20000) && (pxyDrawWork->part->flags & 0x10)) {
                            continue;
                        }
                    } else if (pxyShadowCasterMode == 1 && (pxyDrawWork->part->flags & 0x10)) {
                        continue;
                    }
                } else if (pxyShadowCasterMode == 1 && (pxyDrawWork->part->flags & 0x10)) {
                    continue;
                }
                if (pxyFlags & 0x10) {
                    x2_xglVectorAddXYZ_001CCA30(&box[0], &pxyDrawWork->part->boundsMax,
                                             pxyDrawWork->batch->packet->localMatrix[3]);
                    x2_xglVectorAddXYZ_001CCA30(&box[1], &pxyDrawWork->part->boundsMin,
                                             pxyDrawWork->batch->packet->localMatrix[3]);
                    if (shadow->min.x > box[0].x || shadow->min.y > box[0].y || shadow->min.z > box[0].z ||
                        shadow->max.x < box[1].x || shadow->max.y < box[1].y || shadow->max.z < box[1].z) {
                        continue;
                    }
                } else {
                    v = pxyDrawWork->part->sphere;
                    v.w = 1.0f;
                    x2_xglVectorMulMat(&box[0], pxyDrawWork->batch->packet->localMatrix, &v);
                    if (shadow->min.x > box[0].x + pxyDrawWork->part->sphere.w ||
                        shadow->min.y > box[0].y + pxyDrawWork->part->sphere.w ||
                        shadow->min.z > box[0].z + pxyDrawWork->part->sphere.w ||
                        shadow->max.x < box[0].x - pxyDrawWork->part->sphere.w ||
                        shadow->max.y < box[0].y - pxyDrawWork->part->sphere.w ||
                        shadow->max.z < box[0].z - pxyDrawWork->part->sphere.w) {
                        continue;
                    }
                }
                pxyDrawWork->packet->renderStatus |= 0x20000000;
                x2_pxyUploadBoneMatrices();
                if ((pxyDrawWork->batch->flags & 0x40000000) || pxyDrawWork->lastPacket != pxyDrawWork->packet) {
                    x2_pxyUploadViewMatrices();
                }
                x2_pxyDrawPartData();
                pxyDrawWork->packet->renderStatus &= ~0x20000000;
                pxyDrawWork->lastPacket = pxyDrawWork->packet;
            }
            if (pxyDrawWork->i < pxyDrawWork->batch->count) {
                for (; pxyDrawWork->i < pxyDrawWork->batch->count; pxyDrawWork->i++, pxyDrawWork->entry++) {
                    q = &pxyDrawWork->entry->packet->boneMatrices[pxyDrawWork->entry->part->matrixIndex];
                    pxyDrawWork->packet = pxyDrawWork->entry->packet;
                    pxyDrawWork->part = pxyDrawWork->entry->part;
                    if (pxyDrawWork->part->flags & 0x1000) {
                        continue;
                    }
                    if (pxyFlags & 0x10) {
                        if (pxyShadowCasterMode == 2) {
                            if (pass != 0 && !(pxyDrawWork->part->flags & 0x20000)) {
                                continue;
                            }
                            if (pass == 0 && !(pxyDrawWork->part->flags & 0x20000) &&
                                (pxyDrawWork->part->flags & 0x10)) {
                                continue;
                            }
                        } else if (pxyShadowCasterMode == 1 && (pxyDrawWork->part->flags & 0x10)) {
                            continue;
                        }
                    } else if (pxyShadowCasterMode == 1 && (pxyDrawWork->part->flags & 0x10)) {
                        continue;
                    }
                    if (pxyFlags & 0x10) {
                        v = pxyDrawWork->part->sphere;
                        v.w = 1.0f;
                        x2_xglMatrixStackLoad(pxyDrawWork->entry->packet->localMatrix);
                        x2_xglMatrixStackMul(q);
                        x2_xglMatrixStackMulVector(&v, &v);
                        v.w = pxyDrawWork->part->sphere.w;
                        if (shadow->min.x > v.x + pxyDrawWork->part->sphere.w ||
                            shadow->min.y > v.y + pxyDrawWork->part->sphere.w ||
                            shadow->min.z > v.z + pxyDrawWork->part->sphere.w ||
                            shadow->max.x < v.x - pxyDrawWork->part->sphere.w ||
                            shadow->max.y < v.y - pxyDrawWork->part->sphere.w ||
                            shadow->max.z < v.z - pxyDrawWork->part->sphere.w) {
                            continue;
                        }
                    } else {
                        sphere = pxyDrawWork->part->sphere;
                        sphere.w = 1.0f;
                        x2_xglVectorMulMat(&position, q, &sphere);
                        if (shadow->min.x > position.x + pxyDrawWork->part->sphere.w ||
                            shadow->min.y > position.y + pxyDrawWork->part->sphere.w ||
                            shadow->min.z > position.z + pxyDrawWork->part->sphere.w ||
                            shadow->max.x < position.x - pxyDrawWork->part->sphere.w ||
                            shadow->max.y < position.y - pxyDrawWork->part->sphere.w ||
                            shadow->max.z < position.z - pxyDrawWork->part->sphere.w) {
                            continue;
                        }
                    }
                    x2_xglMatrixMul(local.rows, shadow->textureInverse.rows, pxyDrawWork->packet->localMatrix);
                    x2_xglMatrixMul(local.rows, local.rows,
                                 pxyDrawWork->packet->boneMatrices[pxyDrawWork->part->matrixIndex].rows);
                    x2_pxyEmitShadowProjection(&local, &shadow->uv);
                    x2_xglMatrixMul(local.rows, pxyDrawWork->packet->localMatrix,
                                 pxyDrawWork->packet->boneMatrices[pxyDrawWork->part->matrixIndex].rows);
                    x2_xglMatrixInverse(&local, &local);
                    shadow->center.w = 1.0f;
                    x2_xglVectorMulMat(&sphere, local.rows, &shadow->center);
                    shadow->lighting.direction.w = 0;
                    x2_xglVectorMulMat((Vector4 *)local.rows[3], local.rows, &shadow->lighting.direction);
                    local.rows[0][3] = local.rows[3][0];
                    local.rows[1][3] = local.rows[3][1];
                    local.rows[2][3] = local.rows[3][2];
                    local.rows[0][2] = sphere.x;
                    local.rows[1][2] = sphere.y;
                    local.rows[2][2] = sphere.z;
                    local.rows[0][0] = zgs_console_div(128.0f, packet->center.w * 2.0f);
                    if (packet->drawMode == 4) {
                        local.words[0][1] = 1;
                    }
                    if (pxyFlags & 0x20000) {
                        local.words[1][0] = 1;
                    }
                    x2_pxyEmitShadowReceiver(&local);
                    pxyDrawWork->packet->renderStatus |= 0x20000000;
                    x2_pxyUploadBoneMatrices();
                    if ((pxyDrawWork->batch->flags & 0x40000000) || pxyDrawWork->lastPacket != pxyDrawWork->packet) {
                        x2_pxyUploadViewMatrices();
                    }
                    x2_pxyDrawPartData();
                    pxyDrawWork->packet->renderStatus &= ~0x20000000;
                    pxyDrawWork->lastPacket = pxyDrawWork->packet;
                }
            }
            pxyDrawWork->batch->packet->renderStatus &= ~0x20000000;
            if (pxyShadowCasterMode == 1) {
                break;
            }
        }
        if ((pxyFlags & 0x10) && (packet->drawMode == 1 || packet->drawMode == 4)) {
            pxyDrawWork->batch->packet->renderStatus &= ~0x4000;
        }
    }
    x2_nmlPacketClrTextureCache();
    x2_nmlPacketClrModelCache();
    x2_nmlPacketClrMatrixCache();
    pxyDrawPass = savedPass;
    x2_pxySetDrawPass(pxyDrawPass);
}

void x2_pxyBuildFadeRamp(float f);

void x2_pxyDrawCircleShadows(int frameBase) {
    int i;

    {

        x2_pxyEmitTarget(1, frameBase, 0);
        x2_pxyEmitTarget(2, frameBase, 0xFF000000);
    }
    for (i = 0; i < pxyShadowBatchCount; i++) {
        PxyBatch *batch = pxyState.shadowBatches[i];

        if (batch->packet->renderStatus & 4) {
            batch = batch->translucent;
        }
        if (!((x2_pxyCameraEnable[pxyCurrentCamera] == 1 || pxyCurrentCamera == batch->packet->camera) &&
              batch->packet->cameraMask[pxyCurrentCamera] != 0 && batch->packet->drawMode == 2)) {
            continue;
        }
        {
            x2_pxyBuildFadeRamp(batch->packet->shadowAlpha * batch->packet->circleShadowScale);
            /* The original sent the palette's transfer header with it, which lay before the ramp. */
            x2_nmlPacketSendCircleTexture(pxyCircleShadowTexture, pxyFadeRamp);
            x2_nmlPacketMakeCircleTexture(batch->packet);
        }
    }
}

/* Draws the shadow caster batches of the current camera, then their glow, at frameBase. */
void x2_pxyDrawShadowPass(u32 frameBase) {
    int i;
    int savedPass;
    int translucent;
    int frameBuffer;

    savedPass = pxyDrawPass;
    pxyDrawWork->frameBase = frameBase;
    pxyDrawWork->unk28 = 0;
    x2_nmlPacketClrModelCache();
    x2_nmlPacketClrMatrixCache();
    for (i = 0; i < pxyShadowBatchCount; i++) {
        translucent = 0;
        frameBuffer = sRenderTextureBase;
        pxyDrawWork->batch = pxyState.shadowBatches[i];
        pxyDrawWork->lastPacket = pxyDrawWork->batch->packet;
        if (pxyDrawWork->batch->packet->renderStatus & 4) {
            translucent = 1;
            pxyDrawWork->batch = pxyDrawWork->batch->translucent;
        }
        if (!((x2_pxyCameraEnable[pxyCurrentCamera] == 1 || pxyCurrentCamera == pxyDrawWork->batch->packet->camera) &&
              (pxyDrawWork->batch->packet->renderStatus & 2) &&
              pxyDrawWork->batch->packet->cameraMask[pxyCurrentCamera] != 0 &&
              (pxyDrawWork->batch->packet->drawMode == 1 || pxyDrawWork->batch->packet->drawMode == 5 ||
               pxyDrawWork->batch->packet->drawMode == 4))) {
            continue;
        }
        if (x2_xglPacketQueuedPercent() > 85.0f || x2_xglPacketBufferUsedPercent() > 85.0f) {
            return;
        }
        pxyDrawPass = translucent;
        x2_pxySetDrawPass(pxyDrawPass);
        {

            x2_pxyEmitDepthMask(1, 1);
            x2_pxyEmitTarget(1, frameBuffer, 0);
            x2_pxyEmitTarget(2, frameBuffer, 0xFFFFFFFF);
        }
        {

            x2_pxyEmitScissor(1, 0, cameraScreenWidth - 1, 0, 0xFF);
        }
        x2_pxyFillFrameAlphaMsbStrip(frameBuffer);
        pxyDrawWork->batch->packet->renderStatus |= 0x10000000;
        x2_nmlPacketClrModelCache();
        x2_pxyUploadPacketState(pxyDrawWork->batch->packet->renderStatus & 4, pxyDrawWork->batch->packet);
        x2_nmlPacketAddTransMicrocode(pxyDrawWork->batch->packet);
        pxyDrawWork->entry = &pxyDrawEntryTable[pxyDrawWork->batch->start];
        for (pxyDrawWork->i = 0; pxyDrawWork->i < pxyDrawWork->batch->count; pxyDrawWork->i++, pxyDrawWork->entry++) {
            pxyDrawWork->packet = pxyDrawWork->entry->packet;
            pxyDrawWork->part = pxyDrawWork->entry->part;
            pxyDrawWork->packet->renderStatus |= 0x10000000;
            x2_pxyUploadBoneMatrices();
            if ((pxyDrawWork->batch->flags & 0x40000000) || pxyDrawWork->lastPacket != pxyDrawWork->packet) {
                x2_pxyUploadViewMatrices();
            }
            x2_pxyDrawPartData();
            pxyDrawWork->packet->renderStatus &= ~0x10000000;
            pxyDrawWork->lastPacket = pxyDrawWork->packet;
        }
        pxyDrawWork->batch->packet->renderStatus &= ~0x10000000;
        x2_pxySoftenShadow(frameBuffer, pxyDrawWork->batch->packet);
        x2_xglStudioSetScissor();
        x2_pxyDrawShadowCaster(i, pxyDrawWork->frameBase);
    }
    x2_nmlPacketClrTextureCache();
    x2_nmlPacketClrModelCache();
    x2_nmlPacketClrMatrixCache();
    pxyDrawPass = savedPass;
    x2_pxySetDrawPass(pxyDrawPass);
}

void x2_pxyDrawMode3Pass(u32 frameBase) {
    int batchIndex;
    int started;
    int savedPass;

    started = 0;
    savedPass = pxyDrawPass;
    pxyDrawWork->frameBase = frameBase;
    pxyDrawWork->unk28 = 0;
    {

        x2_pxyEmitTarget(1, pxyDrawWork->frameBase, 0);
        x2_pxyEmitTarget(2, pxyDrawWork->frameBase, 0xFF000000);
    }
    x2_nmlPacketClrModelCache();
    x2_nmlPacketClrMatrixCache();
    for (batchIndex = 0; batchIndex < pxyShadowBatchCount; batchIndex++) {
        int translucent;

        translucent = 0;
        pxyDrawWork->batch = pxyState.shadowBatches[batchIndex];
        pxyDrawWork->lastPacket = pxyDrawWork->batch->packet;
        if (pxyDrawWork->lastPacket->renderStatus & 4) {
            translucent = 1;
            pxyDrawWork->batch = pxyDrawWork->batch->translucent;
        }
        if (!((x2_pxyCameraEnable[pxyCurrentCamera] == 1 || pxyCurrentCamera == pxyDrawWork->batch->packet->camera) &&
              pxyDrawWork->batch->packet->cameraMask[pxyCurrentCamera] != 0 &&
              pxyDrawWork->batch->packet->drawMode == 3 && pxyDrawWork->batch->packet->shadowMatrix != 0)) {
            continue;
        }
        if (!started) {

            x2_pxyFillFrameAlpha80(pxyDrawWork->batch->packet->frameWriteMask, pxyDrawWork->frameBase);
            x2_pxyEmitTarget(1, pxyDrawWork->frameBase, 0x00FFFFFF);
            x2_pxyEmitTarget(2, pxyDrawWork->frameBase, 0xFFFFFFFF);
            started = 1;
        }
        {

            x2_pxyEmitDepthMask(1, 1);
        }
        pxyDrawWork->batch->packet->renderStatus |= 0x01000000;
        x2_pxySetDrawPass(0);
        x2_nmlPacketClrModelCache();
        x2_pxyUploadPacketState(pxyDrawWork->batch->packet->renderStatus & 0x01000000, pxyDrawWork->batch->packet);
        x2_nmlPacketAddTransMicrocode(pxyDrawWork->batch->packet);
        pxyDrawPass = translucent;
        x2_pxySetDrawPass(pxyDrawPass);
        pxyDrawWork->entry = &pxyDrawEntryTable[pxyDrawWork->batch->start];
        for (pxyDrawWork->i = 0; pxyDrawWork->i < pxyDrawWork->batch->count; pxyDrawWork->i++, pxyDrawWork->entry++) {
            pxyDrawWork->packet = pxyDrawWork->entry->packet;
            pxyDrawWork->part = pxyDrawWork->entry->part;
            if (pxyDrawWork->packet->shadowMatrix == 0) {
                continue;
            }
            pxyDrawWork->packet->renderStatus |= 0x01000000;
            x2_pxyUploadBoneMatrices();
            if ((pxyDrawWork->batch->flags & 0x40000000) || pxyDrawWork->lastPacket != pxyDrawWork->packet) {
                x2_pxyUploadViewMatrices();
            }
            x2_pxyDrawPartData();
            pxyDrawWork->packet->renderStatus &= 0xFEFFFFFF;
            pxyDrawWork->lastPacket = pxyDrawWork->packet;
        }
        pxyDrawWork->batch->packet->renderStatus &= 0xFEFFFFFF;
    }
    if (started) {

        x2_pxyEmitAlphaCorrection(1, 0);
        x2_pxyEmitTarget(1, pxyDrawWork->frameBase, 0);
        x2_pxyEmitTarget(2, pxyDrawWork->frameBase, 0xFF000000);
        x2_pxyModulateFrameByAlpha(pxyDrawWork->frameBase, 1.0f);
    }
    x2_nmlPacketClrModelCache();
    x2_nmlPacketClrMatrixCache();
    pxyDrawPass = savedPass;
    x2_pxySetDrawPass(pxyDrawPass);
}


/* Writes the GS prelude and frame state of batch into the direct queue, then the entries of the batch. */
void x2_pxyDrawScreenSampledParts(PxyBatch *batch, u32 frameBase) {

    pxyDrawWork->cameraBit = 1 << pxyCurrentCamera;
    pxyDrawWork->batch = batch;
    pxyDrawWork->frameBase = frameBase;
    pxyDrawWork->unk28 = 0;
    if (!(pxyDrawWork->batch->packet->header->flags & 0x400)) {
        return;
    }
    x2_pxyEmitTarget(1, sRenderTextureBase, 0);
    
    x2_pxyEmitDepthMask(1, 1);
    x2_pxyEmitTest(1, 0, 0, 0, 0, 0, 0, 1, 1);
    x2_pxyEmitPictureTexture(sRenderDisplayBase << 5, 1);
    x2_pxyEmitClamp(0);
    x2_pxyEmitFilter(1);
    x2_pxyEmitColor(0x80, 0x80, 0x80, 0x80);
    x2_pxyEmitSprite(1, 0);
    x2_pxyEmitUv(0, 0);
    x2_pxyEmitCorner(0x800 << 4, (0x800 - (s16)(cameraScreenHeight / 2)) << 4);
    x2_pxyEmitUv(cameraScreenWidth << 4, cameraScreenHeight << 4);
    x2_pxyEmitCorner(0x900 << 4, (0x900 - (s16)(cameraScreenHeight / 2)) << 4);
    x2_pxyEmitTarget(1, sRenderDisplayBase, 0);
    x2_pxyEmitTest(1, 0, 0, 0, 0, 0, 0, 1, 2);
    x2_nmlPacketClrMatrixCache();
    x2_nmlPacketClrMatrixCache();
    x2_nmlPacketClrModelCache();

    x2_pxyEmitTarget(1, pxyDrawWork->frameBase, (u32)pxyDrawWork->batch->packet->frameWriteMask);
    x2_pxyEmitTarget(2, pxyDrawWork->frameBase, pxyDrawWork->batch->packet->frameWriteMask | 0xFF000000);
    x2_pxyUploadPacketState(0x1000, pxyDrawWork->batch->packet);
    x2_nmlPacketAddTransMicrocode(pxyDrawWork->batch->packet);
    pxyDrawWork->entry = &pxyDrawEntryTable[pxyDrawWork->batch->start];
    x2_pxyUploadScreenSampleParams();
    for (pxyDrawWork->i = 0; pxyDrawWork->i < pxyDrawWork->batch->count; pxyDrawWork->i++, pxyDrawWork->entry++) {
        pxyDrawWork->packet = pxyDrawWork->entry->packet;
        pxyDrawWork->part = pxyDrawWork->entry->part;
        if (!(pxyDrawWork->part->flags & 0x8000)) {
            continue;
        }
        if (!(pxyDrawWork->packet->partFlags[pxyDrawWork->part->index] & pxyDrawWork->cameraBit)) {
            continue;
        }
        x2_pxyUploadBoneMatrices();
        x2_pxyDrawPartData();
    }

    x2_pxyEmitTarget(1, pxyDrawWork->frameBase, 0);
    x2_pxyEmitTarget(2, pxyDrawWork->frameBase, 0xFF000000);
    x2_nmlPacketClrModelCache();
    x2_nmlPacketClrTextureCache();
}

void x2_pxyDrawZwriteParts(PxyBatch *batch, u32 frameBase) {

    pxyDrawWork->cameraBit = 1 << pxyCurrentCamera;
    pxyDrawWork->lastPacket = 0;
    pxyDrawWork->batch = batch;
    pxyDrawWork->frameBase = frameBase;
    pxyDrawWork->batchFlags = pxyDrawWork->batch->flags;
    pxyDrawWork->unk28 = 0;
    if (pxyDrawWork->batchFlags & 0x08000008) {
        if (pxyDrawPass == 1) {
            x2_nmlPacketClrModelCache();
            x2_pxyEmitTarget(1, pxyDrawWork->frameBase, -1);
            x2_pxyEmitTarget(2, pxyDrawWork->frameBase, -1);
            x2_pxyUploadPacketState(8, pxyDrawWork->batch->packet);
            x2_nmlPacketAddTransMicrocode(pxyDrawWork->batch->packet);
            pxyDrawWork->entry = &pxyDrawEntryTable[pxyDrawWork->batch->start];
            pxyDrawWork->i = 0;
            for (; pxyDrawWork->i < pxyDrawWork->batch->count; pxyDrawWork->i++, pxyDrawWork->entry++) {
                pxyDrawWork->packet = pxyDrawWork->entry->packet;
                pxyDrawWork->part = pxyDrawWork->entry->part;
                if (!(pxyDrawWork->packet->partFlags[pxyDrawWork->part->index] & pxyDrawWork->cameraBit)) {
                    continue;
                }
                if (!(pxyDrawWork->packet->renderStatus & 0x8) && !(pxyDrawWork->part->flags & 0x2)) {
                    continue;
                }
                if (!(pxyFlags & 0x40)) {
                    x2_nmlPacketAddTexture();
                }
                x2_pxyUploadBoneMatrices();
                if ((pxyDrawWork->batchFlags & 0x40000000) || pxyDrawWork->lastPacket != pxyDrawWork->packet) {
                    x2_pxyUploadViewMatrices();
                }
                if (pxyDrawWork->batchFlags & 0x80000000) {
                    x2_pxyUploadRenderFlags(pxyDrawWork->packet->renderStatus & 4);
                }
                x2_pxyDrawPartData();
                pxyDrawWork->lastPacket = pxyDrawWork->packet;
            }

            x2_pxyEmitTarget(1, pxyDrawWork->frameBase, 0);
            x2_pxyEmitTarget(2, pxyDrawWork->frameBase, 0xFF000000);
            x2_nmlPacketClrModelCache();
        }
    }
}

void x2_pxyDrawFrameMaskParts(PxyBatch *batch, u32 frameBase) {

    pxyDrawWork->cameraBit = 1 << pxyCurrentCamera;
    pxyDrawWork->lastPacket = 0;
    pxyDrawWork->batch = batch;
    pxyDrawWork->frameBase = frameBase;
    pxyDrawWork->unk28 = 0;
    if (!(pxyFlags & 0x800)) {
        return;
    }
    x2_nmlPacketClrModelCache();
    x2_nmlPacketClrMatrixCache();
    x2_pxyEmitTarget(1, pxyDrawWork->frameBase, 0xFFFFFFFF);
    x2_pxyEmitTarget(2, pxyDrawWork->frameBase, 0xFFFFFFFF);
    x2_pxySetAlphaRef(64);
    x2_pxyUploadPacketState(pxyDrawWork->batch->packet->renderStatus & 4, pxyDrawWork->batch->packet);
    x2_nmlPacketAddTransMicrocode(pxyDrawWork->batch->packet);
    pxyDrawWork->entry = &pxyDrawEntryTable[pxyDrawWork->batch->start];
    for (pxyDrawWork->i = 0; pxyDrawWork->i < pxyDrawWork->batch->count; pxyDrawWork->i++, pxyDrawWork->entry++) {
        pxyDrawWork->packet = pxyDrawWork->entry->packet;
        pxyDrawWork->part = pxyDrawWork->entry->part;
        if (!(pxyDrawWork->packet->partFlags[pxyDrawWork->part->index] & pxyDrawWork->cameraBit)) {
            continue;
        }
        if (!(pxyDrawWork->part->flags & 0x10)) {
            continue;
        }
        if (pxyDrawWork->part->flags & 0x800) {
            continue;
        }
        if (!(pxyFlags & 0x40)) {
            x2_nmlPacketAddTexture();
        }
        x2_pxyUploadBoneMatrices();
        if ((pxyDrawWork->batch->flags & 0x40000000) || pxyDrawWork->lastPacket != pxyDrawWork->packet) {
            x2_pxyUploadViewMatrices();
        }
        if (pxyDrawWork->batch->flags & 0x80000000) {
            x2_pxyUploadRenderFlags(pxyDrawWork->packet->renderStatus & 4);
        }
        x2_pxyUploadPartState();
        x2_pxyDrawPartData();
        pxyDrawWork->lastPacket = pxyDrawWork->packet;
    }
    x2_pxyEmitTarget(1, pxyDrawWork->frameBase, 0);
    x2_pxyEmitTarget(2, pxyDrawWork->frameBase, 0xFF000000);
    x2_pxySetAlphaRef(117);
    x2_nmlPacketClrMatrixCache();
}


/* Draws the entries of `batch` in draw mode `mode` into the frame at frameBase; `frameMask`
 * is or-ed into the FRAME write mask of the batch. A part is drawn only in the modes its flags
 * select: flag 4 parts in mode 1 and only there, flag 0x2000 parts in mode 2, and parts that
 * are hidden-capable (packet 0x20000 or part 0x10000) in mode 4; mode 3 stops at the first
 * entry unless the batch has flag 0x100000. Parts with flag 0x4000 write their own FRAME masks. */
void x2_pxyDrawBatch(int mode, PxyBatch *batch, u32 frameBase, int frameMask) {

    pxyDrawWork->cameraBit = 1 << pxyCurrentCamera;
    pxyDrawWork->lastPacket = 0;
    pxyDrawWork->batch = batch;
    pxyDrawWork->mode = mode;
    pxyDrawWork->frameBase = frameBase;
    pxyDrawWork->frameMask = frameMask;
    pxyDrawWork->unk28 = 0;
    x2_nmlPacketClrModelCache();
    x2_nmlPacketClrMatrixCache();
    x2_pxyEmitTarget(1, pxyDrawWork->frameBase, pxyDrawWork->frameMask | pxyDrawWork->batch->packet->frameWriteMask);
    x2_pxyEmitTarget(2, pxyDrawWork->frameBase, pxyDrawWork->frameMask | pxyDrawWork->batch->packet->frameWriteMask | 0xFF000000);
    x2_pxyUploadPacketState(pxyDrawWork->batch->packet->renderStatus & 4, pxyDrawWork->batch->packet);
    x2_nmlPacketAddTransMicrocode(pxyDrawWork->batch->packet);
    if (pxyDrawWork->batch->flags & 0x6920000) {
        pxyDrawWork->entry = &pxyDrawEntryTable[pxyDrawWork->batch->start];
        pxyDrawWork->count = pxyDrawWork->batch->count;
        pxyDrawWork->batchFlags = pxyDrawWork->batch->flags;
        pxyDrawWork->mode = mode;
        for (pxyDrawWork->i = 0; pxyDrawWork->i < pxyDrawWork->count; pxyDrawWork->i++, pxyDrawWork->entry++) {
            pxyDrawWork->unk28 = 0;
            pxyDrawWork->packet = pxyDrawWork->entry->packet;
            pxyDrawWork->part = pxyDrawWork->entry->part;
            pxyDrawWork->partFlags = pxyDrawWork->part->flags;
            pxyDrawWork->packetFlags = pxyDrawWork->packet->renderStatus;
            if (!(pxyDrawWork->packet->partFlags[pxyDrawWork->part->index] & pxyDrawWork->cameraBit)) {
                continue;
            }
            if ((pxyDrawWork->mode == 1) ^ ((pxyDrawWork->partFlags & 4) != 0)) {
                continue;
            }
            if ((pxyDrawWork->mode == 2) ^ ((pxyDrawWork->partFlags & 0x2000) != 0)) {
                continue;
            }
            if (pxyDrawWork->mode == 3 && !(pxyDrawWork->batchFlags & 0x100000)) {
                break;
            }
            if (pxyDrawWork->packet->secondPartMask != 0) {
                if (pxyDrawWork->mode != 4 &&
                    !(pxyDrawWork->packet->secondPartMask->bits[(s16)(pxyDrawWork->part->matrixIndex >> 5)] &
                      (1 << (s16)(pxyDrawWork->part->matrixIndex & 0x1F))) &&
                    ((pxyDrawWork->packetFlags & 0x20000) || (pxyDrawWork->partFlags & 0x10000))) {
                    continue;
                }
                if (pxyDrawWork->mode == 4 &&
                    ((pxyDrawWork->packet->secondPartMask->bits[(s16)(pxyDrawWork->part->matrixIndex >> 5)] &
                      (1 << (s16)(pxyDrawWork->part->matrixIndex & 0x1F))) ||
                     !((pxyDrawWork->packetFlags & 0x20000) || (pxyDrawWork->partFlags & 0x10000)))) {
                    continue;
                }
            } else if ((pxyDrawWork->mode == 4) ^
                       (((pxyDrawWork->packetFlags & 0x20000) || (pxyDrawWork->partFlags & 0x10000)) != 0)) {
                continue;
            }
            if (pxyDrawPass != 0 && (pxyDrawWork->partFlags & 0x80)) {
                x2_pxyClearFrameAlphaMsb(pxyDrawWork->batch->packet->frameWriteMask, pxyDrawWork->frameBase);
            }
            if (pxyDrawWork->partFlags & 0x4000) {
                if (!(pxyDrawWork->partFlags & 0x1000)) {
                    x2_pxyEmitTarget(1, pxyDrawWork->frameBase, 0xFFFFFFFF);
                    x2_pxyEmitTarget(2, pxyDrawWork->frameBase, 0xFFFFFFFF);
                    pxyDrawWork->unk28 = 1;
                } else {
                    x2_pxyEmitTarget(1, pxyDrawWork->frameBase, 0xFF000000);
                    x2_pxyEmitTarget(2, pxyDrawWork->frameBase, 0xFFFFFFFF);
                }
            } else if ((pxyDrawWork->partFlags & 0x200) && (pxyDrawWork->partFlags & 0x1000)) {
                continue;
            }
            if (pxyDrawWork->partFlags & 0x40) {
                x2_pxyEmitAlphaCorrection(1, 1);
            } else {
                x2_pxyEmitAlphaCorrection(1, pxyAlphaCorrectionFlag);
            }
            if (!(pxyFlags & 0x40)) {
                x2_nmlPacketAddTexture();
            }
            x2_pxyUploadBoneMatrices();
            if ((pxyDrawWork->batchFlags & 0x40000000) || pxyDrawWork->lastPacket != pxyDrawWork->packet) {
                x2_pxyUploadViewMatrices();
            }
            if (pxyDrawWork->batchFlags & 0x80000000) {
                x2_pxyUploadRenderFlags(pxyDrawWork->packetFlags & 4);
            }
            x2_pxyUploadPartState();
            x2_pxyDrawPartData();
            if (pxyDrawWork->partFlags & 0x4000) {
                x2_pxyEmitTarget(1, pxyDrawWork->frameBase, (u32)pxyDrawWork->batch->packet->frameWriteMask);
                x2_pxyEmitTarget(2, pxyDrawWork->frameBase, pxyDrawWork->batch->packet->frameWriteMask | 0xFF000000);
            }
            if (pxyDrawPass != 0 && (pxyDrawWork->partFlags & 0x100)) {
                x2_pxyClearDepthByFrameAlpha(pxyDrawWork->batch->packet->frameWriteMask, pxyDrawWork->frameBase);
            }
            pxyDrawWork->lastPacket = pxyDrawWork->packet;
        }
    } else {
        pxyDrawWork->entry = &pxyDrawEntryTable[pxyDrawWork->batch->start];
        pxyDrawWork->count = pxyDrawWork->batch->count;
        pxyDrawWork->batchFlags = pxyDrawWork->batch->flags;
        if (pxyDrawWork->batchFlags & 0xC0400000) {
            for (pxyDrawWork->i = 0; pxyDrawWork->i < pxyDrawWork->count; pxyDrawWork->i++, pxyDrawWork->entry++) {
                pxyDrawWork->packet = pxyDrawWork->entry->packet;
                pxyDrawWork->part = pxyDrawWork->entry->part;
                if (!(pxyDrawWork->packet->partFlags[pxyDrawWork->part->index] & pxyDrawWork->cameraBit)) {
                    continue;
                }
                if (!(pxyFlags & 0x40)) {
                    x2_nmlPacketAddTexture();
                }
                x2_pxyUploadBoneMatrices();
                if ((pxyDrawWork->batchFlags & 0x40000000) || pxyDrawWork->lastPacket != pxyDrawWork->packet) {
                    x2_pxyUploadViewMatrices();
                }
                if (pxyDrawWork->batchFlags & 0x80000000) {
                    x2_pxyUploadRenderFlags(pxyDrawWork->packet->renderStatus & 4);
                }
                x2_pxyUploadPartState();
                x2_pxyDrawPartData();
                pxyDrawWork->lastPacket = pxyDrawWork->packet;
            }
        } else {
            for (pxyDrawWork->i = 0; pxyDrawWork->i < pxyDrawWork->count; pxyDrawWork->i++, pxyDrawWork->entry++) {
                pxyDrawWork->packet = pxyDrawWork->entry->packet;
                pxyDrawWork->part = pxyDrawWork->entry->part;
                if (!(pxyDrawWork->packet->partFlags[pxyDrawWork->part->index] & pxyDrawWork->cameraBit)) {
                    continue;
                }
                if (!(pxyFlags & 0x40)) {
                    x2_nmlPacketAddTexture();
                }
                x2_pxyUploadBoneMatrices();
                x2_pxyUploadPartState();
                x2_pxyDrawPartData();
            }
        }
    }
    x2_pxyEmitTarget(1, pxyDrawWork->frameBase, 0);
    x2_pxyEmitTarget(2, pxyDrawWork->frameBase, 0xFF000000);
    x2_nmlPacketClrMatrixCache();
}

void x2_pxyPlayEntryGroupFiltered(int kind, int sub);
void x2_pxyDrawBatch(int, PxyBatch *, u32, int);

void x2_pxyDrawZwriteParts(PxyBatch *batch, u32 frameBase);
/* Writes the GS prelude and frame state of batch into the direct queue, then the entries of the batch. */ void
x2_pxyDrawScreenSampledParts(PxyBatch *batch, u32 frameBase);
void x2_pxyDrawFrameMaskParts(PxyBatch *batch, u32 frameBase);
/* Draws the shadow caster batches of the current camera, then their glow, at frameBase. */ void
x2_pxyDrawShadowPass(u32 frameBase);
void x2_pxyDrawCircleShadows(int frameBase);
void x2_pxyDrawMode3Pass(u32 frameBase);

/* Draws the overlay and then the sorted batches of the current camera in draw mode `mode`, then shadow casters and the
 * translucent pass. */
void x2_pxyDrawBatches(int mode, u32 frameBase) {
    PxyBatchTable *table;
    int i;
    PxyBatch *batch;

    table = 0;
    batch = 0;
    x2_nmlPacketClrModelCache();
    x2_nmlPacketClrMatrixCache();
    pxyDrawPass = 0;
    x2_pxySetDrawPass(pxyDrawPass);
    for (i = 0; i < pxyOverlayBatchCount; i++) {
        batch = pxyState.overlayBatches[i];
        if (!((x2_pxyCameraEnable[pxyCurrentCamera] == 1 || pxyCurrentCamera == batch->packet->camera) &&
              batch->packet->cameraMask[pxyCurrentCamera] != 0) ||
            (mode == 4 && !(batch->packet->renderStatus & 0x20000) && !(batch->flags & 0x20000)) ||
            (mode == 1 && !(batch->flags & 0x4000000)) || (mode == 2 && !(batch->flags & 0x2000000))) {
            continue;
        }
        if (x2_xglPacketQueuedPercent() > 85.0f || x2_xglPacketBufferUsedPercent() > 85.0f) {
            return;
        }
        if (mode == 0 && batch->packet->preDraw != 0) {
            batch->packet->preDraw(pxyCurrentCamera, pxyDrawPass);
        }
        x2_pxyDrawBatch(mode, batch, frameBase, 0);
        if (mode == 0 && batch->packet->postDraw != 0) {
            batch->packet->postDraw(pxyCurrentCamera, pxyDrawPass);
        }
    }
    if (mode == 0) {
        x2_pxyPlayEntryGroupFiltered(4, pxyCurrentCamera);
    }
    table = &pxyBatchTables[pxyDrawPass];
    batch = pxyFirstBatch;
    while (pxyFirstBatch != 0) {
        if (!((x2_pxyCameraEnable[pxyCurrentCamera] == 1 || pxyCurrentCamera == batch->packet->camera) &&
              batch->packet->cameraMask[pxyCurrentCamera] != 0 && !(batch->packet->renderStatus & 0x10)) ||
            (mode == 4 && !(batch->packet->renderStatus & 0x20000) && !(batch->flags & 0x20000)) ||
            (mode == 1 && !(batch->flags & 0x4000000)) || (mode == 2 && !(batch->flags & 0x2000000))) {
            if (batch->next < 0) {
                break;
            }
            batch = &table->batches[batch->next];
            continue;
        }
        if (x2_xglPacketQueuedPercent() > 85.0f || x2_xglPacketBufferUsedPercent() > 85.0f) {
            return;
        }
        if (mode == 0 && batch->packet->preDraw != 0) {
            batch->packet->preDraw(pxyCurrentCamera, pxyDrawPass);
        }
        if (batch->packet->renderStatus & 0x80000) {

            x2_pxyClearFrameAlphaMsb(batch->packet->frameWriteMask, frameBase);
            x2_pxyEmitAlphaCorrection(1, 1);
        }
        x2_pxyDrawBatch(mode, batch, frameBase, 0);
        if (batch->packet->renderStatus & 0x80000) {
            x2_pxyEmitAlphaCorrection(1, 0);
            x2_pxyDrawSoftOutline();
            x2_nmlPacketClrTextureCache();
        }
        if (mode == 0 && batch->packet->postDraw != 0) {
            batch->packet->postDraw(pxyCurrentCamera, pxyDrawPass);
        }
        if (batch->next < 0) {
            break;
        }
        batch = &table->batches[batch->next];
    }
    {

        x2_pxyEmitTarget(1, frameBase, 0);
        x2_pxyEmitTarget(2, frameBase, 0xFF000000);
    }
    if (mode == 0) {
        x2_pxyPlayEntryGroupFiltered(0, pxyCurrentCamera);
    }
    pxyDrawPass = 1;
    x2_pxySetDrawPass(pxyDrawPass);
    table = &pxyBatchTables[0];
    batch = pxyFirstBatch;
    while (pxyFirstBatch != 0) {
        if (!((x2_pxyCameraEnable[pxyCurrentCamera] == 1 || pxyCurrentCamera == batch->packet->camera) &&
              batch->packet->cameraMask[pxyCurrentCamera] != 0 && (batch->packet->renderStatus & 0x40000) &&
              !(batch->packet->renderStatus & 0x10) && !(batch->packet->unmodeled_D4 & 1)) ||
            (mode == 4 && !(batch->packet->renderStatus & 0x20000) && !(batch->flags & 0x20000)) ||
            (mode == 1 && !(batch->flags & 0x4000000)) || (mode == 2 && !(batch->flags & 0x2000000))) {
            if (batch->next < 0) {
                break;
            }
            batch = &table->batches[batch->next];
            continue;
        }
        if (x2_xglPacketQueuedPercent() > 85.0f || x2_xglPacketBufferUsedPercent() > 85.0f) {
            return;
        }
        if (mode == 0 || mode == 2 || mode == 4) {
            x2_pxyDrawZwriteParts(batch->translucent, frameBase);
        }
        if (mode == 0 || mode == 2 || mode == 4) {
            x2_pxyDrawScreenSampledParts(batch->translucent, frameBase);
        }
        x2_pxyDrawBatch(mode, batch->translucent, frameBase, 0);
        if (mode == 0 || mode == 2 || mode == 4) {
            pxyDrawPass = 0;
            x2_pxySetDrawPass(pxyDrawPass);
            x2_pxyDrawFrameMaskParts(batch, frameBase);
            pxyDrawPass = 1;
            x2_pxySetDrawPass(pxyDrawPass);
        }
        if (batch->next < 0) {
            break;
        }
        batch = &table->batches[batch->next];
    }
    /* With the render services' own shadows the models cast from their geometry instead. */
    if ((pxyFlags & 0x100000) && mode == 0 && !x2_frame_dynamic_shadows()) {
        if (x2_xglPacketQueuedPercent() > 85.0f || x2_xglPacketBufferUsedPercent() > 85.0f) {
            return;
        }
        x2_pxyDrawShadowPass(frameBase);
        x2_pxyDrawCircleShadows(frameBase);
        x2_pxyDrawMode3Pass(frameBase);
    }
    {
        for (i = 0; i < pxyOverlayBatchCount; i++) {
            batch = pxyState.overlayBatches[i];
            if (!((x2_pxyCameraEnable[pxyCurrentCamera] == 1 || pxyCurrentCamera == batch->packet->camera) &&
                  batch->packet->cameraMask[pxyCurrentCamera] != 0) ||
                (mode == 4 && !(batch->packet->renderStatus & 0x20000) && !(batch->flags & 0x20000)) ||
                (mode == 1 && !(batch->flags & 0x4000000)) || (mode == 2 && !(batch->flags & 0x2000000))) {
                continue;
            }
            if (x2_xglPacketQueuedPercent() > 85.0f || x2_xglPacketBufferUsedPercent() > 85.0f) {
                return;
            }
            if (mode == 0 || mode == 2 || mode == 4) {
                x2_pxyDrawZwriteParts(batch->translucent, frameBase);
            }
            x2_pxyDrawBatch(mode, batch->translucent, frameBase, 0);
        }
    }
    if (!(pxyFlags & 0x100000) && mode == 0 && !x2_frame_dynamic_shadows()) {
        if (x2_xglPacketQueuedPercent() > 85.0f || x2_xglPacketBufferUsedPercent() > 85.0f) {
            return;
        }
        x2_pxyDrawShadowPass(frameBase);
        x2_pxyDrawCircleShadows(frameBase);
        x2_pxyDrawMode3Pass(frameBase);
    }
    table = &pxyBatchTables[0];
    batch = pxyFirstBatch;
    while (pxyFirstBatch != 0) {
        if (!((x2_pxyCameraEnable[pxyCurrentCamera] == 1 || pxyCurrentCamera == batch->packet->camera) &&
              batch->packet->cameraMask[pxyCurrentCamera] != 0 && !(batch->packet->renderStatus & 0x40000) &&
              !(batch->packet->renderStatus & 0x10) && !(batch->packet->unmodeled_D4 & 1)) ||
            (mode == 4 && !(batch->packet->renderStatus & 0x20000) && !(batch->flags & 0x20000)) ||
            (mode == 1 && !(batch->flags & 0x4000000)) || (mode == 2 && !(batch->flags & 0x2000000))) {
            if (batch->next < 0) {
                break;
            }
            batch = &table->batches[batch->next];
            continue;
        }
        if (x2_xglPacketQueuedPercent() > 85.0f || x2_xglPacketBufferUsedPercent() > 85.0f) {
            return;
        }
        if (mode == 0 || mode == 2 || mode == 4) {
            x2_pxyDrawZwriteParts(batch->translucent, frameBase);
        }
        if (mode == 0 || mode == 2 || mode == 4) {
            x2_pxyDrawScreenSampledParts(batch->translucent, frameBase);
        }
        x2_pxyDrawBatch(mode, batch->translucent, frameBase, 0);
        if (mode == 0 || mode == 2 || mode == 4) {
            pxyDrawPass = 0;
            x2_pxySetDrawPass(pxyDrawPass);
            x2_pxyDrawFrameMaskParts(batch, frameBase);
            pxyDrawPass = 1;
            x2_pxySetDrawPass(pxyDrawPass);
        }
        if (batch->next < 0) {
            break;
        }
        batch = &table->batches[batch->next];
    }
    {

        x2_pxyEmitTarget(1, frameBase, 0);
        x2_pxyEmitTarget(2, frameBase, 0xFF000000);
    }
    if (mode == 0) {
        if (x2_xglPacketQueuedPercent() > 85.0f || x2_xglPacketBufferUsedPercent() > 85.0f) {
            return;
        }
        x2_pxyPlayEntryGroupFiltered(1, pxyCurrentCamera);
    }
}

void x2_pxyDrawSeparateBatches(int mode, u32 frameBase) {
    int i;
    PxyBatch *batch = 0;

    x2_nmlPacketClrModelCache();
    x2_nmlPacketClrMatrixCache();
    pxyDrawPass = 0;
    x2_pxySetDrawPass(pxyDrawPass);
    for (i = 0; i < pxySeparateBatchCount; i++) {
        batch = pxyState.unk820[i];
        if (!((x2_pxyCameraEnable[pxyCurrentCamera] == 1 || pxyCurrentCamera == batch->packet->camera) &&
              batch->packet->cameraMask[pxyCurrentCamera] != 0)) {
            continue;
        }
        if (x2_xglPacketQueuedPercent() > 85.0f) {
            return;
        }
        if (x2_xglPacketBufferUsedPercent() > 85.0f) {
            return;
        }
        x2_pxyDrawBatch(mode, batch, frameBase, 0);
    }

    x2_pxyEmitTarget(1, frameBase, 0);
    x2_pxyEmitTarget(2, frameBase, 0xFF000000);
    pxyDrawPass = 1;
    x2_pxySetDrawPass(pxyDrawPass);
    for (i = 0; i < pxySeparateBatchCount; i++) {
        batch = pxyState.unk820[i];
        if (!((x2_pxyCameraEnable[pxyCurrentCamera] == 1 || pxyCurrentCamera == batch->packet->camera) &&
              batch->packet->cameraMask[pxyCurrentCamera] != 0)) {
            continue;
        }
        if (x2_xglPacketQueuedPercent() > 85.0f) {
            return;
        }
        if (x2_xglPacketBufferUsedPercent() > 85.0f) {
            return;
        }
        x2_pxyDrawZwriteParts(batch->translucent, frameBase);
        x2_pxyDrawScreenSampledParts(batch->translucent, frameBase);
        x2_pxyDrawBatch(mode, batch->translucent, frameBase, 0);
    }

    x2_pxyEmitTarget(1, frameBase, 0);
    x2_pxyEmitTarget(2, frameBase, 0xFF000000);
}


void x2_nmlModelFlushSub(void) {
    int i;

    pxyActiveCamera = x2_xglStudioSelectGetActiveCamera(pxyCurrentCamera);
    pxyAlphaCorrectionFlag = 0;
    x2_xglStudioSelect(pxyCurrentCamera);
    x2_nmlPacketClrTextureCache();
    x2_nmlPacketClrModelCache();
    x2_xglPacketModeReset();
    x2_nmlPacketClrMatrixCache();
    if (pxyActiveCamera == 0) {
        return;
    }
    if (x2_pxyCameraEnable[pxyCurrentCamera] == 0) {
        return;
    }
    x2_xglPacketSelectDefaultMode();
    x2_pxyResetGsState();
    /* The water's reflection picture: the parts of draw mode 1 into the work page. The original then copied the
     * camera's window of the page at half its size into the corner of the display page and that corner back into the
     * corner of the work page, where the water's second pass read it. The port keeps the picture at its full size in
     * the work page and the water samples it there (tiWaterEmitStrip of xgl_packet_unpack.c), as the surface pass
     * samples its copy of the picture at its full size: the rasteriser's clamp to the corner, which kept the bent
     * look-ups inside the halved picture, is the clamp to the whole page here. */
    if (pxyFlags & 1) {
        x2_xglStudioSetScissor();
        x2_xglPacketInitVuState();
        x2_pxyWorkPassOpen(0);
        x2_nmlPacketAddScreenClear(sRenderFrameBase, 3);
        if (!(pxyFlags & 0x4000)) {
            x2_pxyDrawBatches(1, sRenderFrameBase);
        }
        x2_pxyWorkPassClose();
        x2_xglSetFullScreenScissor();
    }
    if (pxyFlags & 0x8000) {
        x2_xglStudioSetScissor();
        x2_xglPacketInitVuState();
        if (pxyCurrentCamera != 0 || (pxyFlags & 1)) {
            x2_nmlPacketAddScreenClear(sRenderDisplayBase, 3);
        }
        if (!(pxyFlags & 0x4000)) {
            x2_pxyDrawBatches(4, sRenderDisplayBase);
        }
        if (pxyDrawCallback != 0) {
            pxyDrawCallback(pxyCurrentCamera);
        }
        x2_xglSetFullScreenScissor();
    }
    x2_xglStudioSetScissor();
    x2_xglPacketInitVuState();
    if (!(pxyFlags & 0x8000)) {
        x2_nmlPacketAddScreenClear(sRenderDisplayBase, 11);
    }
    x2_pxyDrawBatches(0, sRenderDisplayBase);
    for (i = 0; i < 16; i++) {
        if (pxyState.drawCallbacks[i] != 0) {
            pxyState.drawCallbacks[i](pxyCurrentCamera);
        }
    }
    if (!(pxyFlags & 0x8000)) {
        if (pxyDrawCallback != 0) {
            pxyDrawCallback(pxyCurrentCamera);
        }
    }
    x2_xglSetFullScreenScissor();
    if (pxyFlags & 0x100) {
        x2_nmlPacketAddScreenClear(sRenderDisplayBase, 8);
        x2_xglStudioSetScissor();
        x2_xglPacketInitVuState();
        x2_pxyDrawSeparateBatches(3, sRenderDisplayBase);
        x2_xglSetFullScreenScissor();
    }
    if (pxyFlags & 0x4000) {
        x2_nmlPacketAddScreenClear(sRenderDisplayBase, 2);
    }
    if (pxyFlags & 4) {
        if (pxyFlags & 0x2000) {
            x2_xglStudioSetScissor();
            x2_xglPacketInitVuState();
            x2_pxyClearFrameAlphaMsb(0, sRenderDisplayBase);
            pxyAlphaCorrectionFlag = 1;
            x2_pxyDrawBatches(2, sRenderDisplayBase);
            x2_xglSetFullScreenScissor();
            pxyAlphaCorrectionFlag = 0;
        } else {
            x2_xglStudioSetScissor();
            x2_xglPacketInitVuState();
            x2_pxyWorkPassOpen(1);
            x2_nmlPacketAddScreenClear(sRenderFrameBase, 7);
            if (!(pxyFlags & 0x200)) {
                x2_pxyDrawBatches(2, sRenderFrameBase);
            }
            x2_pxyWorkPassClose();
            x2_xglSetFullScreenScissor();
        }
        x2_pxyResetGsState();
    }
}

extern int x2_pxyPacketIsShadowCaster(const PxyPacket *packet);

static int pxy_light_has_direction(const XglLightSet *l) {
    float d0, s0;

    if (l == 0)
        return 0;
    if (l->shadows[0].w != 0.0f) {
        s0 = l->shadows[0].x * l->shadows[0].x + l->shadows[0].y * l->shadows[0].y +
             l->shadows[0].z * l->shadows[0].z;
        if (s0 > 1e-6f)
            return 1;
    }
    d0 = l->directions[0][0] * l->directions[0][0] + l->directions[0][1] * l->directions[0][1] +
         l->directions[0][2] * l->directions[0][2];
    return d0 > 1e-6f;
}

static int pxy_shadow_batch_better(const PxyPacket *cand, const PxyPacket *best) {
    if (best == 0)
        return 1;
    if ((uintptr_t)cand->header != (uintptr_t)best->header)
        return (uintptr_t)cand->header < (uintptr_t)best->header;
    return (uintptr_t)cand < (uintptr_t)best;
}

/*
 * The shadow pass of the render services' own shadows (video.shadows = dynamic), before the cameras:
 * the opaque batches of the main camera drawn as in its draw mode 0, of which the parts of the
 * casters go into the pass (x2_pxyShadowCastersBegin, pxy_packet_state.c). The scene shadow light
 * is chosen deterministically from visible casting non-map models with a valid light direction.
 */
static void pxy_draw_shadow_casters(void) {
    const XglLightSet *light = 0;
    const PxyPacket *bestCaster = 0;
    const PxyPacket *bestFallback = 0;
    PxyBatchTable *table;
    PxyBatch *batch;
    int i;

    pxyCurrentCamera = 0;
    pxyActiveCamera = x2_xglStudioSelectGetActiveCamera(0);
    if (pxyActiveCamera == 0 || x2_pxyCameraEnable[0] == 0)
        return;

    table = &pxyBatchTables[0];
    for (i = 0; i < pxyOverlayBatchCount; i++) {
        const PxyPacket *pkt = pxyState.overlayBatches[i]->packet;
        if ((x2_pxyCameraEnable[0] == 1 || pkt->camera == 0) && pkt->cameraMask[0] != 0 &&
            !(pkt->header->flags & 1) && pxy_light_has_direction(pkt->light)) {
            if (x2_pxyPacketIsShadowCaster(pkt)) {
                if (pxy_shadow_batch_better(pkt, bestCaster))
                    bestCaster = pkt;
            } else if (pxy_shadow_batch_better(pkt, bestFallback)) {
                bestFallback = pkt;
            }
        }
    }
    batch = pxyFirstBatch;
    while (pxyFirstBatch != 0) {
        const PxyPacket *pkt = batch->packet;
        if ((x2_pxyCameraEnable[0] == 1 || pkt->camera == 0) && pkt->cameraMask[0] != 0 &&
            !(pkt->renderStatus & 0x10) && !(pkt->header->flags & 1) && pxy_light_has_direction(pkt->light)) {
            if (x2_pxyPacketIsShadowCaster(pkt)) {
                if (pxy_shadow_batch_better(pkt, bestCaster))
                    bestCaster = pkt;
            } else if (pxy_shadow_batch_better(pkt, bestFallback)) {
                bestFallback = pkt;
            }
        }
        if (batch->next < 0)
            break;
        batch = &table->batches[batch->next];
    }
    if (bestCaster != 0)
        light = bestCaster->light;
    else if (bestFallback != 0)
        light = bestFallback->light;
    else if (pxy_light_has_direction(&pxyState.light))
        light = &pxyState.light;

    x2_xglStudioSelect(0);
    if (!x2_pxyShadowCastersBegin(light, (pxyFlags & 0x10) != 0))
        return;
    x2_nmlPacketClrTextureCache();
    x2_nmlPacketClrModelCache();
    x2_nmlPacketClrMatrixCache();
    pxyDrawPass = 0;
    x2_pxySetDrawPass(pxyDrawPass);
    for (i = 0; i < pxyOverlayBatchCount; i++) {
        batch = pxyState.overlayBatches[i];
        if ((x2_pxyCameraEnable[0] == 1 || batch->packet->camera == 0) && batch->packet->cameraMask[0] != 0)
            x2_pxyDrawBatch(0, batch, sRenderDisplayBase, 0);
    }
    batch = pxyFirstBatch;
    while (pxyFirstBatch != 0) {
        if ((x2_pxyCameraEnable[0] == 1 || batch->packet->camera == 0) && batch->packet->cameraMask[0] != 0 &&
            !(batch->packet->renderStatus & 0x10))
            x2_pxyDrawBatch(0, batch, sRenderDisplayBase, 0);
        if (batch->next < 0)
            break;
        batch = &table->batches[batch->next];
    }
    x2_pxyShadowCastersEnd();
    x2_nmlPacketClrTextureCache();
    x2_nmlPacketClrModelCache();
    x2_nmlPacketClrMatrixCache();
}

void x2_pxyPlayEntryGroup(int key);
void x2_nmlModelFlushSub(void);
const char x2_pxyFlushProfileName[24] = "pxyFlush";

void x2_pxyFlush(void) {
    x2_pxyProfileBegin(x2_pxyFlushProfileName);
    x2_pxyResetSubmitCount();
    x2_xglPacketSelectDefaultMode();
    x2_pxySetGlobalColor(&x2_pxyGlobalColor);
    x2_pxySetBlackFogFlag(pxyFlags & 0x80);
    x2_pxyUpdateBreakRotation(pxyFlags & 0x40);
    x2_xglPacketSetMode3Flag(pxyFlags & 0x10);
    x2_xglPacketSetMode4Flag(pxyFlags & 0x80000);
    x2_pxySetRotateFreeze(pxyFreezeAnimation);
    x2_pxyResetGsState();
    x2_pxyPlayEntryGroup(3);
    if ((pxyBatchedModelCount != 0) || (pxyEntryCount != 0) || (pxyDrawCallbackCount != 0)) {
        if (x2_frame_dynamic_shadows()) {
            pxy_draw_shadow_casters();
        }
        for (pxyCurrentCamera = 0; pxyCurrentCamera < 4; pxyCurrentCamera += 1) {
            x2_nmlModelFlushSub();
        }
    }
    x2_pxyPlayEntryGroup(2);
    x2_xglLightPackCacheInvalidate();
    x2_pxyProfileEnd(x2_pxyFlushProfileName);
    if (x2_pxyProfileDrawFlag != 0) {
        x2_pxyProfileDrawEntries();
    }
    x2_pxyProfileClearEntries();
    pxyFlushSubmitCount = x2_pxyGetSubmitCount();
    pxyPacketFillPercent = x2_xglPacketQueuedPercent();
    pxyPacketBufferPercent = x2_xglPacketBufferUsedPercent();
    pxyFlushDoneFlag = 1;
    x2_pxyShadowCastersClear();
    pxyOpaqueEntryUsagePercent = ((f32)pxyOpaqueEntryCursor / 4096.0f) * 100.0f;
    pxyTranslucentEntryUsagePercent = ((f32)(pxyTranslucentEntryCursor - 0x1000) / 2560.0f) * 100.0f;
    x2_pxySetFlushDone();
}

void x2_pxyInitBatchTables(void);
void x2_pxyInitSlots(void);

/* Reset the pxy state: records, counters and globals, entry table and slots. */
void x2_nmlModelFlushClear(void) {
    /* The records of the frame before the last are not read any more. */
    x2_nml_frame_flip();
    x2_pxyInitSlots();
    x2_pxyResetCounters();
    x2_pxyClearEntryTable();
    x2_pxyInitBatchTables();
}

void x2_xglRenderFrameBeginFlushEIrq(void) {
    x2_nmlPacketAddWaitMicrocodeIrq();
}

void x2_xglRenderFrameEndFlushEIrq(void) {
    x2_nmlPacketAddWaitMicrocodeIrq();
}

int x2_pxyFlushSubmitCountGet(void) {
    return pxyFlushSubmitCount;
}

f32 x2_pxyFlushPacketFillPercentGet(void) {
    return pxyPacketFillPercent;
}

f32 x2_pxyFlushPacketBufferPercentGet(void) {
    return pxyPacketBufferPercent;
}

f32 x2_pxyOpaqueEntryUsagePercentGet(void) {
    return pxyOpaqueEntryUsagePercent;
}

f32 x2_pxyTranslucentEntryUsagePercentGet(void) {
    return pxyTranslucentEntryUsagePercent;
}


void x2_pxyFrameCopyRequest(void) {
    pxyFrameCopyRequested = 1;
}


/* The copy of the finished picture into the work buffer, when a caller asked for it this
 * frame: the render step calls it after the frame's draws. */
void x2_pxyAddFrameCopyPacket(XglPacket *packet) {
    (void)packet;
    if (pxyFrameCopyRequested != 0) {
        x2_xglRenderCopyDisp2Flip();
    }
    pxyFrameCopyRequested = 0;
}

void x2_pxyPlayEntryGroup5(int unused) {
    x2_pxyPlayEntryGroup(5);
}

void x2_pxyInitCounters(void);
void x2_pxyInitTables(void);
void x2_CONSTRUCT_CIRCLR_SHADOW(void);
void x2_pxyAddFrameCopyPacket(XglPacket *packet);
void x2_pxyPlayEntryGroup5(int unused);

/* Init the pxy module: the reset helpers, then the two callbacks it installs in pxyFrameCopyHooks and
 * pxyEntryGroupHooks. */
void x2_nmlModelConstruct(void) {
    x2_pxyProfileDrawFlag = 0;
    x2_pxyResetSlots();
    x2_pxyInitCounters();
    x2_pxyInitTables();
    x2_pxyResetBatchTables();
    x2_CONSTRUCT_CIRCLR_SHADOW();
    pxyFrameCopyRequested = 0;
    x2_pxyFrameCopyHooks[0] = &x2_pxyAddFrameCopyPacket;
    x2_pxyEntryGroupHooks[0] = &x2_pxyPlayEntryGroup5;
}

#include "quadword.h"

/* Copies one 16-byte vector through the $2 quadword register. Any quadword (a Vector4, a matrix row, a sort entry) is
 * passed by address, so the parameters are untyped. */
void x2_xglVectorCopy_001CC998(register void *destination, register const void *source) {
    QuadwordCopy(destination, source);
}

/* Copies a 4x4 float matrix (four quadwords) through the $2 quadword register. */
void x2_xglMatrixCopy_001CC9C4(register Matrix4 destination, register Matrix4 source) {
    QuadwordCopyMatrix(destination, source);
}

/* Clears one 16-byte vector to zero with a quadword store of $0. */
void x2_xglVectorClear(register Vector4 *destination) {
    QuadwordZero(destination);
}

#include "vu0_macro.h"

void x2_xglVectorAddXYZ_001CCA30(register void *dst, register void *first, register void *second) {
    Vu0AddVectorXYZ(dst, first, second);
}

void x2_xglVectorSubXYZ_001CCA68(register void *dst, register void *minuend, register void *subtrahend) {
    Vu0SubVectorXYZ(dst, minuend, subtrahend);
}

/* .data of this file (0x645F10-0x645FB0). */
int x2_pxyFadeRampOrderTable[32] = {0, 1, 2,  3,  4,  5,  6,  7,  16, 17, 18, 19, 20, 21, 22, 23,
                                 8, 9, 10, 11, 12, 13, 14, 15, 24, 25, 26, 27, 28, 29, 30, 31};

int x2_pxyCameraEnable[4] = {0};

Vector4 x2_pxyGlobalColor = {0};
