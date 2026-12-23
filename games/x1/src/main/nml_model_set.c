#include "main/xgl_thread.h"
#include "main/step_loop.h"
#include "common.h"
#include "main/game.h"
#include "main/game_loop_state.h"
#include "main/xgl_render.h"
#include "main/xgl_2.h"
#include "shared.h"
#include "nml_model_set.h"
#include "main/xgl_studio.h"
#include "main/xgl_camera.h"
#include "main/get.h"
#include "main/nml_model_set.h"
#include "main/face_point.h"
#include "main/nml_filter_set.h"
#include "main/xgl_light.h"
#include "main/script.h"
#include "quadword.h"
#include "x1_frame.h"
#include "x1_freecam.h"
#include "zohar/zdbg_freecam.h"
#include "x1_nml.h"
#include "x1_item_key.h"
#include "x1_pick.h"
#include "engine/zgs_vec.h"
#include "engine/zgs_console_float.h"
#include "zohar/zlog.h"
#include "zohar/zr_scene.h"

/*
 * The model library, entry and flush.
 *
 * Game code describes one model at a time with the nmlModelSet* setters and
 * registers it with nmlModelEntry. The entry copies the settings, routes the
 * model's blocks into the non-alpha and alpha groups and resets the settings.
 * nmlModelFlush later walks the groups in the original's pass order.
 *
 * The original copied the settings, the matrices and the clip bytes into the
 * frame's packet and the flush wrote the drawing commands of the console
 * behind them. Here the copies go to the library's frame memory (x1_nml.h).
 * The flush keeps the original's control flow, and every place where it wrote
 * packet data calls one of the nml_emit_* hooks below, whose comment says
 * what the original wrote there. The hooks draw into the frame being built
 * (x1_frame.h): the blocks as draw items of the scene renderer, in the order
 * of the original's program calls, and the captures, fades and composites
 * through the frame services.
 *
 * What the flush needs to fill a draw item for a block slot is in the
 * entry's records:
 *   - s_apBlock[slot], s_aBlockIndex[slot]: the block and its index in the model
 *   - s_aBlockLayout[slot]: the index of the entered model, whose layout copy
 *     s_apModelLayout[] holds the twins (modelTwin, textureTwin), the placement,
 *     the light matrices, the point lights, the colors, the fog and the
 *     per-window values
 *   - layout->weightedMatrices: the frame's copy of the model's matrices. The
 *     block's part matrix is entry matrixIndices[0] - 1, the bones follow in
 *     matrixIndices[1..] up to the first 0, all 1-based
 *   - x1_nmlModelBlockFamily(block, layout): the program family
 */

/* The ACT_modelDrawSub caller supplies the stencil alpha as a signed word from
 * its actor. */

#define NML_NAME_MATCH_PREFIX 1
#define NML_NAME_MATCH_EXACT 2
#define NML_NAME_MATCH_SUBSTRING 3

/* Reads a float from the StudioCamera scissor rectangle: x0 at +0x60, y0 at
 * +0x64, x1 at +0x68 and y1 at +0x6c. */
#define SCISSOR_F(c, i) (*(float *)((char *)(c) + 0x60 + 4 * (i)))

/*
 * The projected texture ("proreal") parameters as the entry fills them: the
 * record that nmlModelSetProreal completes and nmlModelEntry copies into the
 * frame. The flush reads the copy as an NmlProRealParam, which is the same
 * bytes with the names of its own fields.
 */
typedef struct NmlProRealFields {
    Matrix4 matrix_000;
    Matrix4 inverseTransform;
    NmlVector4Overlay unmodeled_080[4];
    NmlVector4Overlay unmodeled_0c0[4];
    int unmodeled_100;
    int unmodeled_104;
    int unmodeled_108;
    int unmodeled_10c;
    short unmodeled_110;
    short unmodeled_112;
    short unmodeled_114;
    short unmodeled_116;
    int unmodeled_118;
    int unmodeled_11c;
    float unmodeled_120;
    float unmodeled_124;
    unsigned char unmodeled_128[8];
    u64 textureWord;
    u64 clampWord;
    float textureUOffset;
    float textureUScale;
    float textureVOffset;
    float textureVScale;
    Vector4 transformOrigin;
    Vector4 unmodeled_160;
    NmlVector4Overlay unmodeled_170[2];
    NmlVector4Overlay unmodeled_190[3];
} NmlProRealFields;

typedef struct NmlProRealState {
    NmlProRealFields fields;
    u64 texture_slot; /* +0x1c0: the texture reference of NmlProRealParam. The entry only clears it */
    u64 unmodeled_1c8;
    u64 unmodeled_1d0;
    unsigned char unmodeled_1d8[0x1e0 - 0x1d8];
} NmlProRealState;

_Static_assert(sizeof(NmlProRealState) == sizeof(NmlProRealParam), "two views of one record");
_Static_assert(offsetof(NmlProRealState, unmodeled_1c8) == offsetof(NmlProRealParam, alpha), "two views of one record");
_Static_assert(offsetof(NmlProRealState, fields.unmodeled_190) == offsetof(NmlProRealParam, reference_point),
               "two views of one record");

typedef struct NmlMaterialName {
    char text[32];
} NmlMaterialName;

/* The circle shadow: 64 x 64 palette indices, 14 in the middle and 0 from the
 * rim outward. The original kept the transfer headers of the texture and of
 * its palette in front of each. */
struct NmlShadowTexture {
    unsigned char pixels[NML_CIRCLE_SHADOW_SIZE][NML_CIRCLE_SHADOW_SIZE];
};

/*
 * One queued piece of direct data. The flush inserts the records between its
 * passes by their attribute. The original also queued the callers' own
 * console drawing commands (nmlModelDirectSend): every sender of those draws
 * through a function queued with nmlModelDirectDraw instead, so that kind is
 * gone. The two kinds that nmlModelDirectSendXtx queues for each upload
 * rectangle of a texture set point into the set.
 */
enum NmlDirectKind {
    NML_DIRECT_UPLOAD_SETUP = 1, /* data: the rectangle's record in the texture set */
    NML_DIRECT_UPLOAD_PIXELS = 2, /* data: the rectangle's pixels, count quadwords */
    NML_DIRECT_CALL = 3           /* draw: a function of the port that draws, data: its argument */
};

typedef struct NmlDirectRecord {
    const void *data;
    void (*draw)(void *user);
    u16 count;
    u16 attribute;
    u16 kind;
} NmlDirectRecord;

/* The header of a texture set and one of its upload rectangles, as the file
 * has them. */
typedef struct {
    unsigned char unmodeled_00[8];
    int entryCount;
    int entriesOffset;
} NmlDirectXtxBlock;

typedef struct {
    unsigned int packed;
    unsigned int word4;
    unsigned int word8;
    int size;
    int dataOffset;
} NmlDirectXtxEntry;

typedef int NmlProjectedPoint[4];

/* Pixel format codes of a projected texture (NmlProRealFields.unmodeled_114),
 * in the original's numbers. */
enum { NML_PROREAL_FORMAT_32BIT = 0, NML_PROREAL_FORMAT_8BIT = 0x13, NML_PROREAL_FORMAT_4BIT = 0x14 };

/* A block whose material flag 0x10 is set keeps its own bounding box, the
 * maximum corner at +0x70 and the minimum at +0x80, in the bytes a weighted
 * block uses for its matrix index list. */
typedef union NmlModelBlockBounds {
    NmlModelBlock block;
    struct {
        unsigned char unmodeled_00[0x70];
        Vector4 boxMaxOffset; /* +0x70 */
        Vector4 boxMinOffset; /* +0x80 */
    } bounds;
} NmlModelBlockBounds;

extern float x1_nonLinearCameraMinAngleY;
extern float x1_nonLinearCameraMaxAngleY;
extern f32 x1_stealthDepthScale;
extern f32 x1_stealthSortThreshold;
extern f32 x1_stealthDistanceTolerance;
extern f32 x1_shapeWeightEpsilon;
extern f32 x1_entryClipWidthScale;
extern char x1_faceNameSuffix[];
extern float x1_calcSampleThreshold;
extern int x1_g_nPacketOver;
extern const DoublewordAlignedVector4 x1_proRealOrigin;
extern float x1_circleViewLimitMin;
extern float x1_textureTransparencyMin;
extern const char x1_magicCarpetComeName[];
extern const char x1_eyeMaterialName[];
extern float x1_entryPartsClipScale;
extern const DoublewordAlignedVector4 x1_circleScaleVector;
extern const DoublewordAlignedVector4 x1_circleCenterVector;
extern const DoublewordAlignedVector4 x1_circleOffsetVector;
extern const NmlVector4Overlay x1_mapScaleVector;
extern const NmlVector4Overlay x1_mapCenterVector;
extern const NmlVector4Overlay x1_mapOffsetVector;

static void CONSTRUCT_MODELSYSTEM(void);
static void INIT_BACK_BUFFER(void);
static void fade_render(XglPacket *packet, FadeControl *control);
static void fade_set(FadeControl *, float *, int, int, int, int, int);
static void nmlModelFogPara(Vector4 *fog, float fogNear, float fogFar, float fogMin, float fogMax);
static void nmlModelDirectXtxSub(const void *data, int modelId, int nextModelId);
static void CONSTRUCT_CIRCLR_SHADOW(void);
static void x1_CLEAR_LAYOUT_MODEL(LayoutStore *arg0);
static void CLEAR_MODEL_ENTRY(void);
static void FLUSH_MODELSYSTEM(void);
static float deapth_for_studio(int studio, Vector4 *position, float scale);
static void AlphaGroupSort(void);
static int nmlModelRenderProreal(LayoutStore *model, int frame);
static void set_circle_shadow_ratio(int scale);
static void _WeightToGlobalVec(Vector4 *destination, Matrix4 matrix, Matrix4 weights);
void x1_nmlFadePacketWrite(XglPacket *packet);
static void AlphaGroupLastEntry(void);
static int nmlModelRenderTexture(NmlBlockGroup *, int, int);
static int nmlModelRenderCircle(const NmlBlockGroup *group, int pitch, int frame);
static int nmlModelRenderDropCircle(const NmlBlockGroup *, int, StudioCamera *);
static int nmlModelRenderDrop(NmlBlockGroup *range, int step, StudioCamera *screen, int mode);

/* Functions of other files. */
extern float x1_xglPointLength(Vector4 *first, Vector4 *second);
extern int x1_nmlModelCalcClipStudio(const Vector4 *, int);
extern int x1_nmlModelCalcClipNoCulling(const Vector4 *);
extern int x1_nmlModelCalcClipMat2AllCam(const Vector4 *model, const Matrix4 *matrix1, const Matrix4 *matrix2);
extern void x1__ApplyMatrix(Vector4 *, Matrix4, const Vector4 *);
void x1_xglCullingMapLastCheck(void);
/* The stealth filter's outline geometry for one pair of joints (the filter
 * file). It stores the geometry in layout->fields.stealthParts[index]. */
extern void x1_nmlFilterStealthMake(int partIndex, StudioCamera *camera, LayoutStore *layout, float widthScale);
/* The effect library's draw, which the flush places between its passes. */
extern void x1_sefDrawEffect(void);

int x1_g_aSubWindow[NML_WINDOW_COUNT] = {0};

LayoutStore x1_s_inLayout = {0};

/* The model whose blocks may go to the last entry list, set with the list. */
static const void *s_pMapLast = 0;

/* Number of parent records in use. */
static int s_nParentBuf = 0;

static int s_nToumeiNum = 0;

static unsigned int s_nShadowVec = 0;

static int s_nMapShadowParts = 0;

static float s_fSortOffsetEntry = 0.0f;

static void *s_nParent = 0;

static int s_nClip = 0;

/* Whether entries are clipped against the cameras (s_nClip other than 1). */
static int nml_clip_on(void) {
    return s_nClip != 1;
}

static int s_nShapeNum = 0;

static int s_nMapClip = 0;

static int s_nPacketSignal = 0;

static int s_nUseZwrite = 0;

static int s_nUseBackBuffer = 0;

static int s_nEffectWrite = 1;

static int s_nMapLast = 0;

static int s_nFadeDoit = 0;

static int s_nPause = 0;

static float nmlStepReached(void);
void x1_nmlFilterSetLater(float later);

static int s_nMenu = 0;

static int s_nFrameLockOff = 0;

static int s_nRenderCancelOld = 0;

static int s_aShapeMathPara[10] = {4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048};

float x1_nonLinearCameraMinAngleY = 1.0471975803375244f;

float x1_nonLinearCameraMaxAngleY = 5.235987663269043f;

f32 x1_shapeWeightEpsilon = 0.0010000000474974513f;

f32 x1_stealthDepthScale = 0.018999999389052391f;

f32 x1_stealthSortThreshold = 0.0099999997764825821f;

f32 x1_stealthDistanceTolerance = 0.10000000149011612f;

float x1_calcSampleThreshold = 0.0099999997764825821f;

f32 x1_entryClipWidthScale = 1.2999999523162842f;

float x1_entryPartsClipScale = 1.2000000476837158f;

float x1_textureTransparencyMin = 0.0010000000474974513f;

float x1_circleViewLimitMin = 0.0010000000474974513f;

static int s_nCircleShadow = 0;

static float s_fSortOffset = 0.0f;

static int s_nDispVisible = -1;

static int s_nStencilVal = -2147483648;

static int s_nCount = 0;

static int s_nModel = 0;
/* The key builder keeps a key per entry of a frame (x1_item_key.h). */
_Static_assert(X1_KEY_ENTRIES >= NML_MODEL_MAX, "the key table holds every entry of a frame");

static int s_nBlocks = 1;

static int s_nDirect = 0;

static int s_nBlocksAlpha = 0;

static int s_nBlocksAlphaLast = 0;

static int s_nAnotherStudio = 0;

static int s_nUseStealth = 0;

static int s_nUseGnosys = 0;

static int s_nMapAlphaEntry = 0;

static int s_nMainCameraWarp = 0;
/* The models whose bounding sphere lay outside every active window, and the blocks left out by
 * the per-block culls, since the last flush: counters of the port for the frame's statistics. */
static unsigned int s_nCulledModels = 0;
static unsigned int s_nCulledBlocks = 0;

static int s_nRenderCancel = 0;

char x1_faceNameSuffix[8] = "_face";

const char x1_eyeMaterialName[8] = "eye";

int x1_g_nPacketOver = 0;

static unsigned char s_aDispVisible[1024];

static int s_nAlphaGroup;

static int s_nNonAlphaGroup;

static int s_aToumeiId[NML_TOUMEI_MAX];

static LayoutSlot s_aToumei[NML_TOUMEI_MAX];

static int s_aShapeId[NML_SHAPE_MAX];

static float s_aShapeWeight[NML_SHAPE_MAX];

static int s_aMapLast[12];

static Vector4 s_inShadowVec;

static Vector4 s_inGblPos;

/*
 * The alpha ramp of the circle shadow's palette: set_circle_shadow_ratio
 * writes entries 0-7 and 16-23, the 16 used colors of a palette in the
 * console's order. The original storage is 0x1000 bytes of which the first
 * 0x400 were sent with the texture.
 */
static int circleShadowRatioTable[1024];

/* The projected texture parameters of the next entry. */
static NmlProRealState s_inProReal[1];

/*
 * The back buffer record: 0 capture requested, 1 frames left to show, 2 total
 * frames, 3 frames to wait before the capture, 4 the page to capture or -1,
 * 5 the mode (0 timed, 1 held), 6 frames left in mode 1, 7 the capture was
 * shown this frame (what nmlModelIsBackBufferRequest returns), 8 fade the
 * capture out, 9 the cross-fade time after a movie.
 */
enum {
    NML_BACK_CAPTURE = 0,
    NML_BACK_FRAMES_LEFT = 1,
    NML_BACK_FRAMES_TOTAL = 2,
    NML_BACK_DELAY = 3,
    NML_BACK_PAGE = 4,
    NML_BACK_MODE = 5,
    NML_BACK_HOLD_LEFT = 6,
    NML_BACK_SHOWN = 7,
    NML_BACK_FADE = 8,
    NML_BACK_MOVIE_CROSS_FADE = 9
};

static int s_inBackBuffer[10];

/* The map handle: whether the next entry is the map, and the layout copy of
 * the map entered this frame. */
static struct {
    int entry;
    LayoutStore *layout;
} s_inMapHandle;

static FadeControl s_inFadeOut;

static FadeControl s_inFadeIn;

static FadeControl s_inActiveFadeOut;

static FadeControl s_inActiveFadeIn;

static char s_aTexName[32];

static NmlMaterialName s_aMatName;

static Matrix4 s_inGblPlace;

static struct NmlShadowTexture s_aCircleShadow;

static NmlDirectRecord s_aDirect[NML_DIRECT_MAX];

/*
 * The block pool: non-alpha blocks upward from slot 1, alpha blocks downward
 * from the last slot. Parallel arrays give a slot's block, the index of the
 * block in its model, the index of the entered model, what the entry's view
 * rule says about the block (ZR_CULL_ bits) and a sphere around it in the world.
 *
 * The pool holds every block of an entered model, also those the view rule of
 * the entry leaves out for the game's camera, which the original dropped. The
 * scene's view test decides per view which blocks are drawn (nml_cull_census):
 * for the game's own camera exactly those the rule kept. The groups and the
 * limits stay those of the original, counted in the blocks the rule keeps
 * (s_nGameBlocks, s_nGameBlocksAlpha, the groups' gameBlockCount), so that the
 * game's own view draws the same blocks in the same groups and order:
 *   - a left-out block of a model whose blocks of the same kind go to a group
 *     (blocks the rule kept, or a group the model joins) is stored beside them
 *     in that group, in its place in the model's order;
 *   - the left-out blocks of a model that has no group of that kind otherwise
 *     form a group of their own in a region and a group list apart
 *     (s_aOutAlphaGroup, s_aOutNonAlphaGroup), which the game's own view never
 *     walks.
 */
#define NML_BLOCK_MIXED_ROOM 8192
#define NML_BLOCK_MAIN_SLOTS (NML_BLOCK_POOL_SIZE + NML_BLOCK_MIXED_ROOM)
#define NML_BLOCK_MAIN_LAST (NML_BLOCK_MAIN_SLOTS - 1)
#define NML_BLOCK_OUT_ROOM 8192
#define NML_BLOCK_SLOTS (NML_BLOCK_MAIN_SLOTS + NML_BLOCK_OUT_ROOM)
#define NML_BLOCK_OUT_LAST (NML_BLOCK_SLOTS - 1)
_Static_assert(NML_BLOCK_SLOTS <= 32767, "a group's first slot is a short");

static NmlModelBlock *s_apBlock[NML_BLOCK_SLOTS];

static unsigned short s_aBlockIndex[NML_BLOCK_SLOTS];

static unsigned short s_aBlockLayout[NML_BLOCK_SLOTS];

static unsigned short s_aBlockCull[NML_BLOCK_SLOTS];

static Vector4 s_aBlockSphere[NML_BLOCK_SLOTS];

/* Per slot, which passes of the view being flushed draw the block, from nml_cull_census: the
 * shading passes, the group's presence in them, and the other passes (projected textures and
 * shadows), which the original's culls of a whole model and of a window did not stop. */
enum { NML_DRAW_COLOR = 1, NML_DRAW_GROUP = 2, NML_DRAW_OTHER = 4 };
static unsigned char s_aBlockDraw[NML_BLOCK_SLOTS];

/* The blocks the rule keeps, in the original's counts, and the blocks it leaves out that are
 * stored among them. */
static int s_nGameBlocks = 1;
static int s_nGameBlocksAlpha = 0;
static int s_nMixedBlocks = 0;
/* The region of the groups of left-out blocks alone: non-alpha upward from its first slot,
 * alpha downward from its last. */
static int s_nOutBlocks = 0;
static int s_nOutBlocksAlpha = 0;

/* The map's last entry list, with the same values per block. 32 places hold the blocks the
 * rule keeps, as in the original, the others those it leaves out. */
#define NML_LAST_ENTRY_MAX 32
#define NML_LAST_ENTRY_SLOTS 256

static NmlModelBlock *s_apBlockLast[NML_LAST_ENTRY_SLOTS];

static unsigned short s_aBlockIndexLast[NML_LAST_ENTRY_SLOTS];

static unsigned short s_aBlockLayoutLast[NML_LAST_ENTRY_SLOTS];

static unsigned short s_aBlockCullLast[NML_LAST_ENTRY_SLOTS];

static Vector4 s_aBlockSphereLast[NML_LAST_ENTRY_SLOTS];

static int s_nGameBlocksAlphaLast = 0;

/* The groups of left-out blocks alone (see the pool), and of them the alpha groups sorted by
 * their distance, before the last entry list's. */
#define NML_OUT_GROUP_MAX (NML_MODEL_MAX + NML_LAST_ENTRY_SLOTS)
static NmlBlockGroup s_aOutAlphaGroup[NML_OUT_GROUP_MAX];
static NmlBlockGroup s_aOutNonAlphaGroup[NML_MODEL_MAX];
static int s_nOutAlphaGroup = 0;
static int s_nOutAlphaGroupSorted = 0;
static int s_nOutNonAlphaGroup = 0;
static int s_nAlphaGroupSorted = 0;
/* The alpha groups in the order the flush walks them (nml_alpha_order). */
static NmlBlockGroup *s_apAlphaOrder[NML_GROUP_MAX + NML_OUT_GROUP_MAX];
static int s_nAlphaOrder = 0;

static LayoutStore *s_apModelLayout[NML_MODEL_MAX];

static Vector4 s_inMulColor;

static NmlBlockGroup s_aNonAlphaGroup[NML_GROUP_MAX];

/* The original's bound on the blocks of a face model moved inside its parent's alpha group. */
#define NML_FACE_SAVE_MAX 256

static float s_aTexOffset[2];

static Vector4 s_inScale;

static NmlParentBuffer s_aParentBuf[NML_PARENT_BUF_MAX];

static Vector4 s_inGblPointC[4];

static Vector4 s_inGblFogPara;

static Vector4 s_inMainCameraPos;

static Vector4 s_inMainCameraAng;

static NmlBlockGroup s_aAlphaGroup[NML_GROUP_MAX];

static Vector4 s_inGblPointP[4];

static Vector4 s_inGblFogCol[1];

/*
 * ---- Flush hooks ----
 *
 * Each hook stands where the flush called a packet builder or a filter pass
 * of the original. The comment states what the original put into the frame's
 * packet at that call, and the body does the same with the frame services and
 * the scene renderer: the register values become the state of the next draw
 * items, the matrices and materials become their fields, and the program call
 * of a block becomes one draw item for each program the original called.
 *
 * The builders queued most register values in a list and sent the list at
 * the next "flush" of it. The values here take effect at once, which comes to
 * the same because every list was flushed before the next program call. The
 * second variants (frame, blend, depth, test, scissor and destination alpha
 * with the suffix 2) set the same register of the second drawing context,
 * which the highlight strips of a block drew with.
 */

/* What the flush has set so far, as the original's register values. Index 0
 * is the first drawing context, 1 the second. */
typedef struct NmlFlushContext {
    u32 test;     /* TEST: enum NmlPixelTest */
    u64 blend;    /* ALPHA: enum NmlBlend, fixed alpha in bits 32 to 39 */
    int depthOff; /* ZBUF mask: 1 leaves the depth buffer as it is */
    int frameMask;
    int destAlpha; /* FBA */
    u64 scissor;
} NmlFlushContext;

/* Where the flush draws: the picture, or an auxiliary target for the flip
 * buffer of a BACK_CLEAR group or for the texture area of a silhouette. */
enum { NML_TARGET_PICTURE = 0, NML_TARGET_FLIP = 1, NML_TARGET_TEXTURE = 2 };

static struct {
    ZrFrame *frame; /* null: no session to draw for, every hook does nothing */
    NmlFlushContext context[2];
    /* The block's primitive tag: texturing, blending and fog. */
    int textured;
    int blended;
    int fog;
    int target;      /* where the next draws go */
    int targetOpen;  /* the auxiliary target that is open */
    int viewOpen;    /* the scene view that is open: 0 none, 1 the camera's, 2 a projection */
    const StudioCamera *camera;
    const float *viewClip; /* the clip matrix of the open view */
    ZrTextureSet *textureSet;
    int family; /* the program family loaded */
    int viewport;
    int pass;
    /* The block's values, from nml_emit_block_material and nml_emit_block_matrices. */
    float transparency;
    int normalize;
    float shapeWeight;
    float part[16];
    float world[16]; /* the block's space to the world, without the drop pass's flattening */
    float bones[48 * 16];
    int boneCount;
    ZrLightParams lights;
    ZrFogParams fogParams;
    /* The reflection of a ReflSpec program. */
    ZrHighlightParams highlight;
    ZrState highlightState;
    ZrState reflectionState;
    int reflectionRotationType;
    /* The pixel test packet that the ReflSpec programs kick before the reflection strip (VU1
     * 0x3fa): the TEST value, the ALPHA value when the packet carries one (else the block's
     * own stays), and whether the packet masks depth writes. */
    u32 reflectionTest;
    u64 reflectionBlend;
    int reflectionBlendSet;
    int reflectionDepthOff;
    /* What the texture area holds for the projected texture pass: enum NmlProjectedTexture. */
    int projectedTexture;
    ZrProjectionParams projection;
} s_flush;

/* The contents of the texture area that a projected texture pass samples: the circle shadow
 * texture (nmlPacketSendCircleTexture) or the finished silhouette of a caster. */
enum { NML_PROJECTED_NONE = 0, NML_PROJECTED_CIRCLE = 1, NML_PROJECTED_SILHOUETTE = 2 };

/* The part of the texture area a silhouette is drawn into and projected from: the region of
 * nmlModelCalcEntryProjectMap, 256 x 224 texels at the area's corner. The auxiliary target
 * that stands for the area has this size, so that clamping to its edges is the region clamp
 * of the original's CLAMP word. */
#define NML_SILHOUETTE_WIDTH 256
#define NML_SILHOUETTE_HEIGHT 224

static ZrImage *s_circleImage;

/* The reflection map's turn: s_inReflRotY advances by this every frame. */
static float s_inReflRotX = 0.0f;
static float s_inReflRotY = 0.0f;
static const float x1_inReflRotYStep = 0.0099999997764825821f;

/* Limits of the length of a matrix row outside of which the programs scale
 * normals back to length 1. */
static const float x1_alphaLimitHigh = 1.0199999809265137f;
static const float x1_alphaLimitLow = 0.98000001907348633f;

/* The names of the eye blocks of a face model, whose highlight and
 * reflection stay on with every render level. */
static const char x1_lenz_name[8] = "lenz";

/* The cache of the pixel test word of the original builder: the word is only
 * sent again when the kind of block changes or the model changes. */
static int s_nPixelTestType = -1;
static const NmlModel *s_pModelCache = 0;

static int nml_log_channel(void) {
    static int channel = -1;

    if (channel < 0) {
        channel = zlog_channel("x1.nml");
    }
    return channel;
}

/* Logs a missing feature once per kind. */
static void nml_not_drawn(int kind, const char *what) {
    static unsigned int reported;

    if ((reported & (1u << kind)) == 0) {
        reported |= 1u << kind;
        zlog_write(nml_log_channel(), ZLOG_WARN, "model flush: %s", what);
    }
}

/* ---- Register values to states ---- */

/* The blend equation of an ALPHA word: (A - B) * C + D, each a two-bit
 * selector (0 source, 1 destination, 2 zero or the fixed alpha). */
static unsigned char nml_blend_of(u64 word) {
    unsigned int a = (unsigned int)word & 3;
    unsigned int b = ((unsigned int)word >> 2) & 3;
    unsigned int c = ((unsigned int)word >> 4) & 3;
    unsigned int d = ((unsigned int)word >> 6) & 3;

    if (a == b) {
        return d == 0 ? ZR_BLEND_NONE : d == 1 ? ZR_BLEND_KEEP : ZR_BLEND_ZERO;
    }
    if (a == 0 && b == 1 && d == 1) {
        return c == 2 ? ZR_BLEND_FIXED : c == 1 ? ZR_BLEND_BY_DEST_ALPHA : ZR_BLEND_NORMAL;
    }
    if (a == 0 && b == 2 && d == 1) {
        return c == 2 ? ZR_BLEND_FIXED_ADD : c == 1 ? ZR_BLEND_ADD_BY_DEST_ALPHA : ZR_BLEND_ADD;
    }
    if (a == 2 && b == 0 && d == 1) {
        return c == 2 ? ZR_BLEND_FIXED_SUBTRACT : c == 1 ? ZR_BLEND_SUBTRACT_BY_DEST_ALPHA : ZR_BLEND_SUBTRACT;
    }
    if (a == 1 && b == 2 && d == 2) {
        return c == 2 ? ZR_BLEND_DARKEN_FIXED : ZR_BLEND_DARKEN;
    }
    if (a == 1 && b == 2 && c == 2 && d == 0) {
        return ZR_BLEND_DARKEN_FIXED_ADD;
    }
    if (a == 0 && b == 1 && c == 0 && d == 2) {
        return ZR_BLEND_DIFFERENCE;
    }
    if (a == 1 && b == 0 && c == 1 && d == 0) {
        return ZR_BLEND_DEST_ALPHA;
    }
    nml_not_drawn(0, "a blend word without an equation of the render services is drawn with normal blending");
    return ZR_BLEND_NORMAL;
}

/* The scissor of the whole picture. The original's was 512 by 448 pixels (NML_SCISSOR_WHOLE_PICTURE).
 * The states count from the left edge of a wider picture (ZR_ANCHOR_PICTURE), so it runs over the
 * picture's own width. */
static u64 nml_scissor_whole_picture(void) {
    return ((u64)NML_SCISSOR_LAST_Y << 48) | ((u64)(x1_frame_picture_width() - 1) << 16);
}

/* The state of a drawing context, with the primitive tag's blend switch. */
static void nml_state_of(ZrState *state, const NmlFlushContext *context, int blended) {
    static const unsigned char depthTests[4] = {ZR_DEPTH_NEVER, ZR_DEPTH_ALWAYS, ZR_DEPTH_GEQUAL, ZR_DEPTH_GREATER};
    u32 test = context->test;
    u64 scissor = context->scissor;
    int x0 = (int)(scissor & 0x7ff);
    int x1 = (int)((scissor >> 16) & 0x7ff);
    int y0 = (int)((scissor >> 32) & 0x7ff);
    int y1 = (int)((scissor >> 48) & 0x7ff);

    zr_state_default(state);
    state->blend = blended ? nml_blend_of(context->blend) : ZR_BLEND_NONE;
    state->fixed_alpha = (unsigned char)(context->blend >> 32);
    state->alpha_test = (test & 1) ? (unsigned char)((test >> 1) & 7) : ZR_ATEST_ALWAYS;
    state->alpha_ref = (unsigned char)(test >> 4);
    state->alpha_fail = (unsigned char)((test >> 12) & 3);
    state->mask_test = (test & NML_TEST_DEST_ALPHA_ON) == 0 ? ZR_MASKTEST_NONE
                       : (test & NML_TEST_DEST_ALPHA_ONE)   ? ZR_MASKTEST_WHERE_SET
                                                            : ZR_MASKTEST_WHERE_CLEAR;
    state->depth_test = (test & NML_TEST_DEPTH_ON) ? depthTests[(test >> 17) & 3] : ZR_DEPTH_ALWAYS;
    state->depth_write = context->depthOff == 0;
    state->color_mask = ((u32)context->frameMask & 0xffffffu) == 0xffffffu ? ZR_WRITE_A : ZR_WRITE_ALL;
    if (context->destAlpha) {
        state->mask_write = ZR_MASK_SET;
    } else if ((u32)context->frameMask & 0x80000000u) {
        state->mask_write = ZR_MASK_KEEP;
    } else {
        state->mask_write = ZR_MASK_FROM_ALPHA;
    }
    /* The context's rectangle and what is drawn with this state come from the camera's window,
     * which runs over the picture's own width. */
    state->anchor = ZR_ANCHOR_PICTURE;
    if (x1 >= x0 && y1 >= y0) {
        state->scissor_enable = 1;
        state->scissor[0] = (int16_t)x0;
        state->scissor[1] = (int16_t)y0;
        state->scissor[2] = (int16_t)(x1 - x0 + 1);
        state->scissor[3] = (int16_t)(y1 - y0 + 1);
    }
}

/* ---- Targets and views ---- */

static void nml_view_close(void) {
    if (s_flush.viewOpen) {
        zr_scene_end_view(s_flush.frame);
        s_flush.viewOpen = 0;
    }
}

/* Opens the target that the last FRAME value names, when another one is open. */
static void nml_target_apply(void) {
    if (s_flush.targetOpen == s_flush.target) {
        return;
    }
    if (s_flush.targetOpen != NML_TARGET_PICTURE) {
        zr_target_aux_end(s_flush.frame);
    }
    if (s_flush.target == NML_TARGET_TEXTURE) {
        zr_target_aux_begin(s_flush.frame, NML_SILHOUETTE_WIDTH, NML_SILHOUETTE_HEIGHT);
    } else if (s_flush.target != NML_TARGET_PICTURE) {
        zr_target_aux_begin(s_flush.frame, x1_frame_picture_width(), ZR_GAME_HEIGHT);
    }
    s_flush.targetOpen = s_flush.target;
}

/* The camera of the view a studio camera draws: its record (x1_xglCameraViewParams), with the
 * game's own view rule marked as having run for it. The port's free camera draws another camera
 * than the one the rule ran for, and its switch "no culling" draws every block. */
static void nml_view_camera(const StudioCamera *camera, int viewport, ZrViewParams *view) {
    x1_xglCameraViewParams(camera, x1_xglStudioActiveCameraId(viewport), view);
    if (x1_freecam_game_camera((StudioCamera *)camera) == camera) {
        view->camera.flags |= ZR_VIEW_CAMERA_CALLER_CULLS;
    } else if (x1_freecam_draw_switches & ZDBG_FREECAM_NO_CULLING) {
        view->camera.flags |= ZR_VIEW_CAMERA_DRAW_ALL;
    }
}

/* The non-alpha groups the flush walks: the entry's, then those of left-out blocks alone. */
static int nml_non_alpha_group_count(void) {
    return s_nNonAlphaGroup + s_nOutNonAlphaGroup;
}

static NmlBlockGroup *nml_non_alpha_group(int index) {
    return index < s_nNonAlphaGroup ? &s_aNonAlphaGroup[index] : &s_aOutNonAlphaGroup[index - s_nNonAlphaGroup];
}

/* Sorts the alpha groups of the first window again from where its camera stands, when the flush
 * draws it with another camera than the one the models were entered with (the port's free
 * camera): the distances of the entry are the game camera's. The game camera's own view keeps
 * the entry's sort. */
static float _VectorLengthSQ(const Vector4 *first, const Vector4 *second);
static void alpha_group_sort(NmlBlockGroup *groups, int count);
static void nml_alpha_sort_presented(void) {
    StudioCamera *camera = x1_xglStudioSelectGetActiveCamera(0);
    NmlBlockGroup *lists[2] = {s_aAlphaGroup, s_aOutAlphaGroup};
    int counts[2] = {s_nAlphaGroupSorted, s_nOutAlphaGroupSorted};
    int list;
    int index;

    if (camera == 0 || x1_freecam_game_camera(camera) == camera) {
        return;
    }
    for (list = 0; list < 2; list++) {
        for (index = 0; index < counts[list]; index++) {
            NmlBlockGroup *group = &lists[list][index];

            if (group->owner.layout->fields.window == 0) {
                group->sortDistance =
                    zgs_console_add(_VectorLengthSQ(&camera->position.vector, &group->sortPosition), group->sortOffset);
            }
        }
        alpha_group_sort(lists[list], counts[list]);
    }
}

/* The alpha groups in the order the flush walks them: the sorted groups of the entry and those
 * of left-out blocks alone, merged far to near (the entry's first at equal distances), then the
 * groups of the last entry list, the entry's first. Left-out blocks are drawn in no view whose
 * camera the entry's rule ran for, so for that view the order is the original's. */
static void nml_alpha_order(void) {
    int main = 0;
    int out = 0;
    int index;

    s_nAlphaOrder = 0;
    while (main < s_nAlphaGroupSorted || out < s_nOutAlphaGroupSorted) {
        if (out >= s_nOutAlphaGroupSorted ||
            (main < s_nAlphaGroupSorted &&
             zgs_console_le(s_aOutAlphaGroup[out].sortDistance, s_aAlphaGroup[main].sortDistance))) {
            s_apAlphaOrder[s_nAlphaOrder++] = &s_aAlphaGroup[main++];
        } else {
            s_apAlphaOrder[s_nAlphaOrder++] = &s_aOutAlphaGroup[out++];
        }
    }
    for (index = s_nAlphaGroupSorted; index < s_nAlphaGroup; index++) {
        s_apAlphaOrder[s_nAlphaOrder++] = &s_aAlphaGroup[index];
    }
    for (index = s_nOutAlphaGroupSorted; index < s_nOutAlphaGroup; index++) {
        s_apAlphaOrder[s_nAlphaOrder++] = &s_aOutAlphaGroup[index];
    }
}

/* Which passes of a viewport's view draw each block of a group, by the scene's test of the view
 * (zr_scene_cull_block): the entry's reasons for the block, the original's cull of the whole
 * model for the shading passes of its group, and the original's cull of a window for the
 * shading passes of a block when several windows are drawn. */
static void nml_cull_census_group(NmlBlockGroup *group, int step, int viewport, const ZrViewCamera *camera) {
    int index;
    int count;

    group->draw = 0;
    for (count = 0, index = group->firstBlock; count < group->blockCount; count++, index += step) {
        LayoutStore *layout = s_apModelLayout[s_aBlockLayout[index]];
        unsigned int entry = s_aBlockCull[index];
        unsigned int shown = entry | ((group->flags & NML_GROUP_CULLED) != 0 ? ZR_CULL_MODEL : 0);
        unsigned int color = shown;
        ZrCullBlock block;
        unsigned char draw;

        if (s_nAnotherStudio != 0 && (layout->fields.viewportFlags[viewport] != 0 ||
                                      (layout->fields.clipMasks != 0 &&
                                       ((layout->fields.clipMasks[s_aBlockIndex[index]] >> viewport) & 1) != 0))) {
            color |= ZR_CULL_WINDOW;
        }
        memcpy(block.sphere, &s_aBlockSphere[index], sizeof(block.sphere));
        block.caller = color;
        draw =
            zr_scene_cull_block(s_flush.frame, camera, &block) ? NML_DRAW_COLOR | NML_DRAW_GROUP | NML_DRAW_OTHER : 0;
        if (shown != color) {
            block.caller = shown;
            draw = (unsigned char)((draw & NML_DRAW_COLOR) |
                                   (zr_scene_cull_block(s_flush.frame, camera, &block) ? NML_DRAW_GROUP | NML_DRAW_OTHER
                                                                                       : 0));
        }
        if (entry != shown) {
            block.caller = entry;
            draw = (unsigned char)((draw & (NML_DRAW_COLOR | NML_DRAW_GROUP)) |
                                   (zr_scene_cull_block(s_flush.frame, camera, &block) ? NML_DRAW_OTHER : 0));
        }
        s_aBlockDraw[index] = draw;
        group->draw |= draw;
    }
}

/* Runs the view's test over every block of the groups for a viewport, before its passes. */
static void nml_cull_census(int viewport, const StudioCamera *camera) {
    ZrViewParams view;
    int index;

    memset(&view, 0, sizeof(view));
    nml_view_camera(camera, viewport, &view);
    for (index = 0; index < nml_non_alpha_group_count(); index++) {
        nml_cull_census_group(nml_non_alpha_group(index), 1, viewport, &view.camera);
    }
    for (index = 0; index < s_nAlphaOrder; index++) {
        nml_cull_census_group(s_apAlphaOrder[index], -1, viewport, &view.camera);
    }
}

/* A view with this clip matrix: over the camera's screen (kind 1), or, for the silhouette
 * pass (kind 2), with the projection matrix alone. The layout's projection matrix ends in
 * the scale and the offset of the texture area's drawing coordinates (the screen vectors of
 * nmlModelCalcEntryProjectMap), so the silhouette programs take its result as the drawing
 * position and the view has no screen scale of its own. */
static void nml_view_open(int kind, const float *clip) {
    ZrViewParams view;
    const StudioCamera *camera = s_flush.camera;
    int lane;

    if (s_flush.viewOpen == kind && s_flush.viewClip == clip) {
        return;
    }
    nml_view_close();
    memset(&view, 0, sizeof(view));
    memcpy(view.clip_matrix, clip, sizeof(view.clip_matrix));
    if (kind == 2) {
        for (lane = 0; lane < 3; lane++) {
            view.screen_scale[lane] = 1.0f;
        }
    } else if (camera != 0) {
        /* The camera apart: its view and projection, its studio and slot, and the game's cuts. */
        nml_view_camera(camera, s_flush.viewport, &view);
    }
    view.draw_origin[0] = 2048.0f - (float)(x1_frame_picture_width() / 2);
    view.draw_origin[1] = 2048.0f - ZR_GAME_HEIGHT / 2;
    view.fog_params[0] = 0.0f;
    view.fog_params[1] = 255.0f;
    view.fog_params[2] = 255.0f;
    zr_scene_begin_view(s_flush.frame, &view);
    s_flush.viewOpen = kind;
    s_flush.viewClip = clip;
}

/* A sprite over a rectangle of the picture, in pixels. */
static void nml_sprite(const ZrState *state, int x0, int y0, int x1, int y1, u32 rgba, u32 depth) {
    Zr2dVertex corners[2];

    memset(corners, 0, sizeof(corners));
    corners[0].x = x0 * 16;
    corners[0].y = y0 * 16;
    corners[1].x = x1 * 16;
    corners[1].y = y1 * 16;
    corners[1].s = corners[1].t = 1.0f;
    corners[0].q = corners[1].q = 1.0f;
    corners[0].z = corners[1].z = depth & 0xffffffu;
    corners[0].rgba = corners[1].rgba = rgba;
    corners[0].fog = corners[1].fog = 255;
    zr_2d_set_state(s_flush.frame, state);
    zr_2d_sprite(s_flush.frame, corners);
}

/* Starts the flush's drawing: the frame of the session, or nothing without one. */
static void nml_flush_begin(void) {
    const ZGameRunArgs *session = x1_frame_session();
    int index;

    memset(&s_flush.context, 0, sizeof(s_flush.context));
    s_flush.frame = (session != 0 && session->render != 0) ? x1_frame_current() : 0;
    s_flush.viewOpen = 0;
    s_flush.target = s_flush.targetOpen = NML_TARGET_PICTURE;
    s_flush.camera = 0;
    s_flush.textureSet = 0;
    s_flush.textured = 1;
    s_flush.blended = 0;
    s_flush.fog = 0;
    s_flush.pass = 0;
    s_flush.viewport = 0;
    s_flush.projectedTexture = NML_PROJECTED_NONE;
    for (index = 0; index < 2; index++) {
        s_flush.context[index].scissor = nml_scissor_whole_picture();
        s_flush.context[index].test = NML_TEST_DEPTH_GEQUAL;
    }
}

static void nml_flush_end(void) {
    if (s_flush.frame != 0) {
        nml_view_close();
        s_flush.target = NML_TARGET_PICTURE;
        nml_target_apply();
    }
    s_flush.frame = 0;
}

/* ---- The hooks ---- */

/* nmlPacketGsInit: started an empty register list. */
static void nml_emit_state_begin(void) {}

/* nmlPacketAddGsFlush: closed the register list with its tag, unpacked it to
 * VU1 memory at 0x3d5 and ran the current program family's register kick, so
 * the queued values took effect before the next block. Here the values are in
 * effect already. A change of the target takes effect here. */
static void nml_emit_state_flush(void) {
    if (s_flush.frame != 0) {
        nml_target_apply();
    }
}

/* nmlPacketAddGsZbuf / nmlPacketAddGsZbuf1: queued ZBUF_1 / ZBUF_2 with the
 * depth buffer page, 24-bit depth and the given mask bit: 0 writes depth,
 * 1 leaves the depth buffer unchanged. */
static void nml_emit_depth_write_off(int off) {
    s_flush.context[0].depthOff = off;
}
static void nml_emit_depth_write_off_2(unsigned int off) {
    s_flush.context[1].depthOff = (int)off;
}

/* nmlPacketAddGsFBA / nmlPacketAddGsFBA1: queued FBA_1 / FBA_2. A nonzero
 * value sets the destination alpha bit of every pixel drawn (the stencil
 * mark of a model). */
static void nml_emit_dest_alpha_mark(int on) {
    s_flush.context[0].destAlpha = on != 0;
}
static void nml_emit_dest_alpha_mark_2(unsigned int on) {
    s_flush.context[1].destAlpha = on != 0;
}

/* nmlPacketAddGsPixeltest / nmlPacketAddGsPixeltest1: queued TEST_1 / TEST_2
 * with the given word (enum NmlPixelTest). */
static void nml_emit_pixel_test(unsigned int test) {
    s_flush.context[0].test = test;
}
static void nml_emit_pixel_test_2(unsigned int test) {
    s_flush.context[1].test = test;
}

/* nmlPacketAddGsAlpha / nmlPacketAddGsAlpha1: queued ALPHA_1 / ALPHA_2 with
 * the given blend word (enum NmlBlend, fixed alpha in bits 32 to 39). */
static void nml_emit_blend(u64 blend) {
    s_flush.context[0].blend = blend;
}
static void nml_emit_blend_2(u64 blend) {
    s_flush.context[1].blend = blend;
}

/* The target that a FRAME page names. */
static int nml_target_of(int page) {
    page &= 0xffff;
    if (page == (x1_sRender.display_buffer_base & 0xffff)) {
        return NML_TARGET_PICTURE;
    }
    if (page == (x1_sRender.flip_base & 0xffff)) {
        return NML_TARGET_FLIP;
    }
    if (page == (x1_sRender.texture_buffer_base & 0xffff)) {
        return NML_TARGET_TEXTURE;
    }
    return NML_TARGET_PICTURE;
}

/* nmlPacketAddGsFrame / nmlPacketAddGsFrame1: queued FRAME_1 / FRAME_2 with
 * the buffer page (the display page, the flip buffer or the texture area),
 * 512 pixels wide, 32-bit color, and a write mask: bits set in the mask are
 * not written (0x80000000 protects the destination alpha bit, 0xffffff
 * leaves only alpha writable). The flip buffer and the texture area are
 * auxiliary targets here. */
static void nml_emit_target(int page, int mask) {
    s_flush.context[0].frameMask = mask;
    s_flush.target = nml_target_of(page);
}
static void nml_emit_target_2(int page, int mask) {
    (void)page;
    s_flush.context[1].frameMask = mask;
}

/* nmlPacketAddGsScissor / nmlPacketAddGsScissor1: queued SCISSOR_1 /
 * SCISSOR_2: first x in bits 0, last x in bits 16, first y in bits 32, last
 * y in bits 48. */
static void nml_emit_scissor(u64 scissor) {
    s_flush.context[0].scissor = scissor;
}
static void nml_emit_scissor_2(u64 scissor) {
    s_flush.context[1].scissor = scissor;
}

/* nmlPacketAddGsTexture: queued TEX1_1 (bilinear filter, no mipmaps) and a
 * texture flush. The filter of a block's texture comes with its material. */
static void nml_emit_texture_defaults(void) {}

/* nmlPacketAddGsClamp: queued CLAMP_1 with the given wrap word (0 repeats).
 * The wrap of a block's texture comes with its material. */
static void nml_emit_texture_wrap(unsigned int wrap) {
    (void)wrap;
}

/* nmlPacketAddGsFogCol: queued FOGCOL with the three color values as bytes. */
static void nml_emit_fog_color(const float color[3]) {
    s_flush.fogParams.color[0] = color[0];
    s_flush.fogParams.color[1] = color[1];
    s_flush.fogParams.color[2] = color[2];
}

/* nmlPacketAddFog: uploaded the layout's fog color to VU1 0x3e6 (lane w: the
 * one fog value of a skinned model, from the fog intensity of the viewport,
 * as an integer with four fraction bits) and its fog parameters to 0x3ef. */
static void nml_emit_fog(LayoutStore *layout, int viewport) {
    if (x1_g_aSubWindow[viewport] != 0) {
        layout->fields.fogColor.intensity = ((int)(layout->fields.fogIntensity[viewport] * 255.0f)) << 4;
    }
    s_flush.fogParams.color[3] = (float)layout->fields.fogColor.intensity * (1.0f / 16.0f);
    memcpy(s_flush.fogParams.params, &layout->fields.fogPara, sizeof(s_flush.fogParams.params));
}

/* nmlPacketAddGifTagStandard(texture, blend): uploaded the three primitive
 * tags of a block (strip 0x3f3, highlight 0x3f4, reflection 0x3f2) for a
 * pass that names no block: a triangle strip with or without texture and
 * with or without blending. */
static void nml_emit_strip_tags_standard(int textured, int blended) {
    s_flush.textured = textured != 0;
    s_flush.blended = blended != 0;
    s_flush.fog = 0;
}

/* nmlPacketAddGifTag(block, layout, alpha): uploaded the block's own
 * primitive tag in its three variants. The tag enables texturing by material
 * flag 1 and fog by the layout's fog bits. alpha 1 turns blending on. */
static void nml_emit_strip_tags(NmlModelBlock *block, LayoutStore *layout, int alpha) {
    u32 status = layout->fields.render_status;

    s_flush.fog = (status & (NML_RENDER_GLOBAL_FOG | NML_RENDER_FOG)) != 0 && (status & NML_RENDER_FOG_CANCEL) == 0;
    /* The port's free camera can leave the fog out (x1_freecam.h). */
    if (x1_freecam_draw_switches & ZDBG_FREECAM_NO_FOG) {
        s_flush.fog = 0;
    }
    s_flush.textured = (block->materialFlags & 1) != 0;
    s_flush.blended = alpha != 0;
    if (status & NML_RENDER_TEXTURE_PASS) {
        s_flush.textured = 0;
        s_flush.blended = 0;
    }
    if (status & NML_RENDER_PROREAL) {
        s_flush.textured = 1;
    }
}

/* nmlPacketAddScreen: uploaded the camera's screen scale to VU1 0x3c6 and
 * its screen offset to 0x3c7 (lane w of the offset nonzero when the textures
 * sit in the flip buffer). */
static void nml_emit_screen(const StudioCamera *camera) {
    s_flush.camera = camera;
    if (s_flush.viewOpen) {
        nml_view_close();
    }
}

/* nmlPacketAddScreenClear: drew a sprite over the sub-window's rectangle
 * that clears its color and depth. */
static void nml_emit_screen_clear(void) {
    ZrState state;
    const StudioCamera *camera = s_flush.camera;

    if (s_flush.frame == 0 || camera == 0) {
        return;
    }
    nml_target_apply();
    zr_state_default(&state);
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.depth_write = 1;
    /* The camera's rectangle is in the coordinates of the picture's own width. */
    state.anchor = ZR_ANCHOR_PICTURE;
    nml_sprite(&state, (int)SCISSOR_F(camera, 0), (int)SCISSOR_F(camera, 1), (int)SCISSOR_F(camera, 2),
               (int)SCISSOR_F(camera, 3), 0, 0);
}

/* nmlPacketAddTransMicrocodeInit: sent the PLAIN program family and forgot
 * which family was loaded, the pixel test and every cache. It also advanced
 * the turn of the reflection map unless the game was paused. */
static int nmlLogicFrameFlush(void) {
    return x1_StepDrawTick && !x1_StepDrawRun;
}

static float nmlShownReached(void) {
    if (x1_StepDrawRun || x1_StepDrawReached < 1.0f) {
        return x1_StepDrawReached;
    }
    return nmlStepReached();
}

static void nml_emit_family_reset(void) {
    s_flush.family = NML_FAMILY_PLAIN;
    s_nPixelTestType = -1;
    s_pModelCache = 0;
    s_flush.reflectionRotationType = 1;
    /* The turn is a count of logic frames: a draw run and a frame without a logic frame leave
     * it, and the drawn angle goes back by the part of the step not yet reached. */
    if (nmlLogicFrameFlush()) {
        s_inReflRotX = x1_xglSin(s_inReflRotY);
        if ((x1_GameLoopState.flags & 1) == 0) {
            s_inReflRotY += x1_inReflRotYStep;
        }
    }
}

/* nmlPacketAddTransMicrocode: loaded the program family of the block
 * (x1_nmlModelBlockFamily) when it differed from the loaded one. The ADD and
 * PROREAL families also received the table of 114 unit normals at VU1 0x350,
 * which the scene renderer has of its own. */
static void nml_emit_family(const NmlModelBlock *block, const LayoutStore *layout) {
    s_flush.family = x1_nmlModelBlockFamily(block, layout);
}

/* nmlPacketAddTexture: uploaded the layout's texture set (or the set embedded
 * in the model) to the texture area when it differed from the last one sent.
 * Returned nonzero when the packet was full. The entry looked the twin up
 * already, and the frame has no size limit. */
static int nml_emit_texture_set(LayoutStore *layout) {
    s_flush.textureSet = layout->fields.textureTwin;
    return 0;
}

/* nmlPacketAddTextureParam: queued TEX0_1, TEX1_1 and CLAMP_1 from the
 * block's texture values, with the texture area's base added. The scene
 * renderer takes the texture of each run from the twin's material. */
static void nml_emit_texture_registers(NmlModelBlock *block, LayoutStore *layout) {
    (void)block;
    (void)layout;
}

/* nmlPacketSetPixelBlend: the pixel test of a block kind and the fixed alpha
 * of its highlight strips, sent when the kind changed. */
static void nml_pixel_blend(LayoutStore *layout, int kind, float alpha, float reflectAlpha, int reference,
                            int useReference) {
    if (s_nPixelTestType != kind) {
        int alphaValue = (int)(layout->fields.transparency * 128.0f * alpha);
        u32 test = NML_TEST_DEPTH_GEQUAL;

        if (reflectAlpha < 2.0f) {
            alphaValue = (int)(reflectAlpha * 128.0f * alpha);
        }
        if (useReference) {
            test = NML_TEST_ALPHA_ON | (3u << 1) | ((u32)reference << 4) | NML_TEST_DEPTH_GEQUAL;
        }
        s_nPixelTestType = kind;
        s_flush.context[0].test = test;
        s_flush.context[1].blend = ((u64)(alphaValue & 0xff) << 32) | NML_BLEND_FIXED_ADD;
        /* The packet's test values: the depth test alone and the fixed alpha. */
        s_flush.reflectionTest = NML_TEST_DEPTH_GEQUAL;
        s_flush.reflectionBlend = s_flush.context[1].blend;
        s_flush.reflectionBlendSet = 1;
        s_flush.reflectionDepthOff = 0;
    }
}

/* nmlPacketAddPixelControl(block, layout, mode): queued the pixel test and
 * blend of the block's kind, and the two pixel test packets of the
 * reflection strips at VU1 0x3fa and 0x3fd (the scene renderer gives the
 * reflection strip its own state). The low bits of mode are the viewport.
 * 0x10000 selects the color pass of an alpha group and 0x30000 its depth pass
 * (color masked by a failing alpha test for a block that only writes depth). */
static void nml_emit_pixel_control(NmlModelBlock *block, LayoutStore *layout, int mode) {
    int viewport = mode & 0xffff;
    int reference = layout->fields.pixelAlpha;
    float reflectAlpha = layout->fields.reflTransparency;
    float alpha = layout->fields.defaultBlockAlpha;
    int special = 0;
    u32 materialFlags = block->materialFlags;
    int index;

    if (viewport != layout->fields.window) {
        alpha = layout->fields.viewportAlpha[viewport];
    }
    if ((layout->fields.render_status & NML_RENDER_FACE_MODEL) &&
        (strstr(block->name, x1_lenz_name) != 0 || strstr(block->name, x1_eyeMaterialName) != 0)) {
        alpha = layout->fields.specialBlockAlpha;
        reflectAlpha = 2.0f;
        special = 1;
        s_nPixelTestType = -1;
    }
    /* The alpha reference listed for this part, when there is one. */
    for (index = 0; index < layout->fields.partPixelAlphaCount; index++) {
        s_nPixelTestType = -1;
        if (layout->fields.partPixelAlpha[index].partId == block->partId) {
            reference = layout->fields.partPixelAlpha[index].alpha;
            break;
        }
    }
    if (materialFlags & NML_BLOCK_MATERIAL_NAMED_PARTS) {
        reference = 0x7f;
    }
    if (s_pModelCache != layout->fields.model) {
        s_nPixelTestType = -1;
        s_pModelCache = layout->fields.model;
    }

    if (mode & 0x10000) {
        if (materialFlags & 4) {
            if (mode & 0x20000) {
                if (s_nPixelTestType != 1) {
                    s_nPixelTestType = 1;
                    if (block->materialFlags & 0x8000) {
                        s_flush.context[0].test = NML_TEST_DEPTH_GEQUAL;
                    } else {
                        s_flush.context[0].test =
                            NML_TEST_ALPHA_ON | (5u << 1) | ((u32)(reference & 0xff) << 4) | NML_TEST_DEPTH_GEQUAL;
                    }
                    s_flush.context[0].blend = NML_BLEND_FIXED_ADD;
                }
            } else if (layout->fields.render_status & NML_RENDER_TOUMEI) {
                nml_pixel_blend(layout, 2, alpha, reflectAlpha, reference, 0);
            } else {
                nml_pixel_blend(layout, 3, alpha, reflectAlpha, reference & 0xff, 1);
            }
        } else if (mode & 0x20000) {
            if (s_nPixelTestType != 4) {
                s_nPixelTestType = 4;
                s_flush.context[0].test = NML_TEST_DEPTH_GEQUAL;
                s_flush.context[0].blend = NML_BLEND_FIXED_ADD;
                /* The packet's test values: the depth test, and Cs * 0 + Cd. */
                s_flush.reflectionTest = NML_TEST_DEPTH_GEQUAL;
                s_flush.reflectionBlend = NML_BLEND_FIXED_ADD;
                s_flush.reflectionBlendSet = 1;
                s_flush.reflectionDepthOff = 0;
            }
        } else {
            nml_pixel_blend(layout, 5, alpha, reflectAlpha, reference, 0);
        }
    } else if (materialFlags & 4) {
        if (s_nPixelTestType != 6) {
            reference = (int)(layout->fields.transparency * (float)reference);
            s_flush.context[0].test =
                NML_TEST_ALPHA_ON | (5u << 1) | ((u32)(reference & 0xff) << 4) | NML_TEST_DEPTH_GEQUAL;
            s_nPixelTestType = 6;
            /* The packet's test values: the depth test plus 1, an alpha test that never
             * passes and keeps the pixel, and depth writes masked. */
            s_flush.reflectionTest = NML_TEST_DEPTH_GEQUAL | NML_TEST_ALPHA_ON;
            s_flush.reflectionBlendSet = 0;
            s_flush.reflectionDepthOff = 1;
        }
    } else if (s_nPixelTestType != 7) {
        s_nPixelTestType = 7;
        /* The packet's test values: the depth test, and depth writes masked. */
        s_flush.reflectionTest = NML_TEST_DEPTH_GEQUAL;
        s_flush.reflectionBlendSet = 0;
        s_flush.reflectionDepthOff = 1;
        s_flush.context[0].test = NML_TEST_DEPTH_GEQUAL;
        s_flush.context[1].blend = ((u64)((int)(alpha * 128.0f) & 0xff) << 32) | NML_BLEND_FIXED_ADD;
    }
    if (special) {
        s_nPixelTestType = -1;
    }
}

/* nmlPacketAddReflRot: uploaded the reflection rotation to VU1 0x3ec: the
 * identity, or for material flag 0x2000 the turn about y and x that advances
 * every frame. */
static void nml_emit_reflection_rotation(NmlModelBlock *block, LayoutStore *layout) {
    float matrix[4][4];
    int type = (block->materialFlags & 0x2000u) ? 2 : 1;
    int row;

    (void)layout;
    if (type == 2) {
        x1_xglMatrixStackUnit();
        float angleY = s_inReflRotY;
        float angleX = s_inReflRotX;
        float reached = nmlShownReached();

        if (reached < 1.0f && (x1_GameLoopState.flags & 1) == 0) {
            angleY -= x1_inReflRotYStep * (1.0f - reached);
            angleX = x1_xglSin(angleY - x1_inReflRotYStep);
        }
        x1_xglMatrixStackRotY(angleY);
        x1_xglMatrixStackRotX(angleX);
        x1_xglMatrixStackSave(matrix);
    } else {
        x1_xglMatrixUnit(matrix);
    }
    for (row = 0; row < 3; row++) {
        memcpy(&s_flush.highlight.reflection_rotation[row * 4], matrix[row], 4 * sizeof(float));
    }
    s_flush.reflectionRotationType = type;
}

/* nmlPacketAddReflectParam: uploaded the reflection texture registers to VU1
 * 0x3da, the reflection window to 0x3c9 (the block's +0xe0, sent with the
 * material) and the reflection color to 0x3f1: the layout's reflection
 * transparency times 128, or the block's own reflection alpha times 128 when
 * that transparency is 2 or more (the default, and always for the eyes of a
 * face model). */
static void nml_emit_reflection(NmlModelBlock *block, LayoutStore *layout) {
    float reflection = layout->fields.reflTransparency;

    if ((layout->fields.render_status & NML_RENDER_FACE_MODEL) && strstr(block->name, x1_eyeMaterialName) != 0) {
        reflection = 2.0f;
    }
    s_flush.highlight.reflection_alpha = reflection < 2.0f ? reflection : block->reflectAlpha;
}

/* The projected texture record a layout draws with: the caster's while it is lent for a
 * receiver's pass, else its own. The flush's NmlProRealParam and the entry's NmlProRealState
 * are two views of one record. */
static const NmlProRealState *nml_proreal_of(const LayoutStore *layout) {
    const NmlProRealParam *proreal = layout->fields.prorealOverride != 0 ? layout->fields.prorealOverride
                                                                         : layout->fields.proreal;

    return (const NmlProRealState *)(const void *)proreal;
}

/* The length of the first three lanes of a matrix row. */
static float nml_row_length(const Vector4 *row) {
    float length;

    x1_xglVectorLength(&length, row);
    return length;
}

/* nmlPacketAddBlockMaterial(block, layout, depthPass, viewport): uploaded
 * the block's material to VU1: material color with the alpha scale times the
 * layout's transparency (or the part's transparency from row 1 w of its
 * matrix) at 0x3c8, specular color, multiply color, UV scroll, the light
 * colors and ambient at 0x3d1 to 0x3d4 (the drop shadow strength in ambient
 * w for the drop pass), the point light colors, the material tag at 0x3f0
 * (specular exponent, highlight scale, the normalize switch, the shape
 * target kind) and the mirror value at 0x3f9. */
static void nml_emit_block_material(NmlModelBlock *block, LayoutStore *layout, int depthPass, int viewport) {
    union {
        float value;
        u32 bits;
    } partAlpha;
    float alpha = layout->fields.defaultBlockAlpha;
    const NmlWeightedMatrix *matrices = layout->fields.weightedMatrices;
    float length;
    int row;

    /* The alpha: the model's transparency, times the part's in row 1 w when its
     * lowest bit is set. The depth pass of an alpha group takes the material's
     * own. */
    s_flush.transparency = layout->fields.transparency;
    partAlpha.value = matrices[block->partId].rows[1].w;
    if (partAlpha.bits & 1) {
        s_flush.transparency *= partAlpha.value;
    }
    if (depthPass) {
        s_flush.transparency = 1.0f;
    }

    /* The highlight scale of the material tag. */
    if (viewport != layout->fields.window) {
        alpha = layout->fields.viewportAlpha[viewport];
    }
    if ((layout->fields.render_status & NML_RENDER_FACE_MODEL) &&
        (strstr(block->name, x1_lenz_name) != 0 || strstr(block->name, x1_eyeMaterialName) != 0)) {
        alpha = layout->fields.specialBlockAlpha;
    }
    s_flush.highlight.scale = alpha;
    memcpy(s_flush.highlight.reflection_window, &block->materialParameters.lanes[4],
           sizeof(s_flush.highlight.reflection_window));

    /* The normalize switch: a model or a part matrix with a scale. */
    s_flush.normalize = layout->fields.alphaLimit > x1_alphaLimitHigh || layout->fields.alphaLimit < x1_alphaLimitLow;
    length = nml_row_length(&matrices[block->partId].rows[0]);
    if (length > x1_alphaLimitHigh || length < x1_alphaLimitLow) {
        s_flush.normalize = 1;
    }
    if (block->flags & 1) {
        length = nml_row_length(&matrices[block->matrixIndices[1] - 1].rows[0]);
        if (length > x1_alphaLimitHigh || length < x1_alphaLimitLow) {
            s_flush.normalize = 1;
        }
    }

    /* The light colors and the ambient color. */
    if (layout->fields.render_status & NML_RENDER_DROP_PASS) {
        layout->fields.lightColorMatrix[3][3] =
            (float)(0x80 - (int)(layout->fields.texMapSize * layout->fields.transparency *
                                 layout->fields.fogIntensity[viewport]));
    }
    for (row = 0; row < 3; row++) {
        memcpy(s_flush.lights.color[row], layout->fields.lightColorMatrix[row], 4 * sizeof(float));
    }
    memcpy(s_flush.lights.ambient, layout->fields.lightColorMatrix[3], 4 * sizeof(float));
    if (layout->fields.render_status & NML_RENDER_PROREAL) {
        /* The projected texture pass sends the light colors and the ambient color of the
         * projected record in place of the layout's. */
        const NmlProRealState *proreal = nml_proreal_of(layout);

        if (proreal != 0) {
            for (row = 0; row < 3; row++) {
                memcpy(s_flush.lights.color[row], &proreal->fields.unmodeled_0c0[row].v, 4 * sizeof(float));
            }
            memcpy(s_flush.lights.ambient, &proreal->fields.unmodeled_0c0[3].v, 4 * sizeof(float));
        }
    }
    if (block->materialFlags & NML_MATERIAL_LIGHT_PARA) {
        /* The single light parameter set: no light, an ambient of 1. */
        memset(s_flush.lights.color, 0, sizeof(s_flush.lights.color));
        s_flush.lights.ambient[0] = s_flush.lights.ambient[1] = s_flush.lights.ambient[2] = 1.0f;
        s_flush.lights.ambient[3] = 1.0f;
    }
    for (row = 0; row < 3; row++) {
        memcpy(s_flush.lights.point_color[row], &layout->fields.pointColor[row], 4 * sizeof(float));
    }
}

/* a times b for row vectors: a is applied first. */
static void nml_matrix_multiply(float out[16], const float *a, const float *b) {
    float result[16];
    int row;
    int column;

    for (row = 0; row < 4; row++) {
        for (column = 0; column < 4; column++) {
            result[row * 4 + column] = a[row * 4 + 0] * b[0 * 4 + column] + a[row * 4 + 1] * b[1 * 4 + column] +
                                       a[row * 4 + 2] * b[2 * 4 + column] + a[row * 4 + 3] * b[3 * 4 + column];
        }
    }
    memcpy(out, result, sizeof(result));
}

/* A point as a row vector through a matrix, w taken as 1. */
static void nml_apply_point(float out[4], const float *point, const float *matrix) {
    int column;
    float result[4];

    for (column = 0; column < 4; column++) {
        result[column] = point[0] * matrix[0 * 4 + column] + point[1] * matrix[1 * 4 + column] +
                         point[2] * matrix[2 * 4 + column] + matrix[3 * 4 + column];
    }
    memcpy(out, result, sizeof(result));
}

/* nmlPacketAddParts: uploaded the matrices of the block: the bone matrices
 * of its matrix index list at VU1 0x2dc (only when the list changed), the
 * light directions in the part's space at 0x3cd, the camera position in the
 * part's space at 0x3d0, the point light positions at 0x3f5 and the clip
 * matrix at 0x3c2 (the camera's view matrix times the placement times the
 * part. The silhouette pass used the layout's projection matrix instead and
 * the drop pass both). Returned nonzero when the packet was full.
 *
 * Here the bone list, the part's matrix times the placement (and the drop
 * pass's projection) and the light inputs go to the next draw item. The
 * renderer multiplies by the view itself. */
static int nml_emit_block_matrices(NmlModelBlock *block, LayoutStore *layout, StudioCamera *camera) {
    const NmlWeightedMatrix *matrices = layout->fields.weightedMatrices;
    const unsigned short *bones = block->matrixIndices;
    const float *partRows = &matrices[bones[0] - 1].matrix[0][0];
    const float(*normals)[4] = layout->fields.lightNormalMatrix;
    float part[16];
    float inverse[16];
    float toPart[16];
    float camera_position[4];
    int index;
    int row;

    /* The bone matrices, up to the first 0 of the list. */
    s_flush.boneCount = 0;
    for (index = 0; index < 48 && bones[index] != 0; index++) {
        memcpy(&s_flush.bones[index * 16], &matrices[bones[index] - 1], 16 * sizeof(float));
        s_flush.boneCount++;
    }
    /* The shape weight of the blend: lane w of row 2 of the first of them. */
    s_flush.shapeWeight = partRows[2 * 4 + 3];

    /* The part's matrix without the values the game keeps in lane w, and its
     * inverse: computed for a rigid block, the next matrix array of the file
     * for a skinned block and a block with named parts. */
    memcpy(part, partRows, sizeof(part));
    part[3] = part[7] = part[11] = 0.0f;
    if ((block->flags & 1) == 0 && (block->materialFlags & NML_BLOCK_MATERIAL_NAMED_PARTS) == 0) {
        x1_xglMatrixInverse((float(*)[4])inverse, (float(*)[4])part);
    } else {
        memcpy(inverse, &matrices[bones[0] - 1 + layout->fields.model->partCount], sizeof(inverse));
    }

    /* The world to the part's space: the inverse placement, then the part's
     * inverse. The light directions, the camera and the point lights go
     * through it. */
    nml_matrix_multiply(toPart, &layout->fields.inversePlace[0][0], inverse);
    if ((layout->fields.render_status & NML_RENDER_PROREAL) && layout->fields.prorealOverride != 0) {
        normals = layout->fields.prorealOverride->normal_transform;
    } else if (layout->fields.render_status & NML_RENDER_PROREAL) {
        normals = layout->fields.proreal->normal_transform;
    }
    for (row = 0; row < 3; row++) {
        float direction[3];
        float length;
        int lane;

        for (lane = 0; lane < 3; lane++) {
            direction[lane] = normals[row][0] * toPart[0 * 4 + lane] + normals[row][1] * toPart[1 * 4 + lane] +
                              normals[row][2] * toPart[2 * 4 + lane];
        }
        length = __builtin_sqrtf(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
        for (lane = 0; lane < 3; lane++) {
            s_flush.lights.direction[row][lane] = length > 0.0f ? direction[lane] / length : 0.0f;
        }
        s_flush.lights.direction[row][3] = 0.0f;
    }
    nml_apply_point(camera_position, &camera->position.vector.x, toPart);
    memcpy(s_flush.lights.camera, camera_position, sizeof(camera_position));
    s_flush.lights.point_count = 0;
    if (layout->fields.render_status & (NML_RENDER_GLOBAL_POINT_LIGHT | NML_RENDER_POINT_LIGHT)) {
        s_flush.lights.point_count = NML_POINT_LIGHT_MAX;
        for (index = 0; index < (int)NML_POINT_LIGHT_MAX; index++) {
            nml_apply_point(s_flush.lights.point_position[index], &layout->fields.pointPosition[index].x, toPart);
        }
    }

    /* The block's space to the world, through the placement when the model
     * has one. The drop pass flattens the model with its projection before
     * the view. */
    if (layout->fields.render_status & NML_RENDER_PLACE) {
        nml_matrix_multiply(s_flush.part, part, &layout->fields.place[0][0]);
    } else {
        memcpy(s_flush.part, part, sizeof(part));
    }
    memcpy(s_flush.world, s_flush.part, sizeof(s_flush.world));
    if (layout->fields.render_status & NML_RENDER_DROP_PASS) {
        nml_matrix_multiply(s_flush.part, s_flush.part, &layout->fields.projectionMatrix[0][0]);
    }
    s_flush.camera = camera;
    return 0;
}

/* The index of a block in its model, by the model's offset table. */
static int nml_block_index(const NmlModel *model, const NmlModelBlock *block) {
    int offset = (int)((const char *)block - (const char *)model);
    int index;

    for (index = 0; index < model->blockCount; index++) {
        if (model->blockOffsets[index] == offset) {
            return index;
        }
    }
    return -1;
}

/* The lighting variant of the program that add_exec_prog chose, and whether
 * the table had one, by the rules of its slots. row is the row of
 * s_aUcodeTbl: 0 the depth pass, 1 face, 2 back, 3 normal, 4 and 5 the
 * extended face and back rows. */
static int nml_program(const NmlModelBlock *block, const LayoutStore *layout, int family, int row, int *variant,
                       int *sides) {
    int eye = (layout->fields.render_status & NML_RENDER_FACE_MODEL) &&
              (strstr(block->name, x1_lenz_name) != 0 || strstr(block->name, x1_eyeMaterialName) != 0);
    int named = (block->materialFlags & NML_BLOCK_MATERIAL_NAMED_PARTS) != 0;
    int skinned = family == NML_FAMILY_ENV || family == NML_FAMILY_ADD_ENV;

    *sides = row == 1 || row == 4 ? ZR_SIDES_FRONT : row == 2 || row == 5 ? ZR_SIDES_BACK : ZR_SIDES_BOTH;
    *variant = ZR_VARIANT_LIGHT;
    switch (family) {
    case NML_FAMILY_TEX_ENV:
    case NML_FAMILY_DROP:
        /* One table in every row but the depth pass's, without a face test, and
         * an empty slot for the map layout. */
        *sides = ZR_SIDES_BOTH;
        return row != 0 && !(named && (block->flags & 1) == 0);
    case NML_FAMILY_PROREAL:
        /* The normal programs in the face tables, nothing in the back tables. The map
         * layout takes the vertex color programs (VertcolTexPro, VertcolTexProNoShade), the
         * others the lit ones (LightTexPro for skinned blocks, ProStrip). */
        *sides = ZR_SIDES_BOTH;
        if (named) {
            *variant = ZR_VARIANT_VERTEX_COLOR;
        }
        return row == 1 || row == 3 || row == 4;
    case NML_FAMILY_ADD:
        if (row == 0) {
            return 0;
        }
        break;
    default: break;
    }
    if (skinned && row == 5) {
        return 0;
    }
    if (skinned && row == 4) {
        *sides = ZR_SIDES_BOTH;
    }
    if (!skinned && named) {
        *variant = ZR_VARIANT_VERTEX_COLOR;
        return 1;
    }
    if (row == 0) {
        return 1;
    }
    if ((block->materialFlags & NML_MATERIAL_REFLECT) && (!(layout->fields.renderLevel & 0x10) || eye)) {
        *variant = ZR_VARIANT_REFLECTION;
    } else if ((block->materialFlags & 8) && (!(layout->fields.renderLevel & 2) || eye)) {
        if ((block->materialFlags & 0x800) || ((layout->fields.renderLevel & 1) && !eye)) {
            *variant = ZR_VARIANT_SPECULAR;
        } else {
            *variant = ZR_VARIANT_SPECULAR_TWO_STRIPS;
        }
    }
    /* The back tables of the rigid families (s_aUcodeBackAdr, s_aUcodeAddBackAdr) hold the
     * plain lit program in every lit slot: their back faces have no highlight and no second
     * strip. */
    if (!skinned && (row == 2 || row == 5) && *variant > ZR_VARIANT_LIGHT) {
        *variant = ZR_VARIANT_LIGHT;
    }
    return 1;
}

/*
 * The projected texture of a PROREAL program call: the texture that the texture area holds,
 * the projector's matrix and window of the projected record, and the step of
 * VertcolTexProNoShade. The window of the record is in texels of the texture area over its
 * size (512 x 512 for 32-bit pixels, 1024 x 512 for palette pixels): here it is brought to
 * the image that stands for the record's region. Returns 0 when there is nothing to project.
 *
 * The program read the position through the part's matrix and the projector matrix (the
 * record's projection times the placement): the scene renderer applies the item's part
 * matrix (the part times the placement) and then the record's projection.
 */
static int nml_projection_of(const NmlModelBlock *block, const LayoutStore *layout, ZrDrawItem *item) {
    const NmlProRealState *proreal = nml_proreal_of(layout);
    const NmlProRealFields *fields;
    ZrProjectionParams *projection = &s_flush.projection;
    float areaWidth;
    float areaHeight;
    float regionWidth;
    float regionHeight;

    if (proreal == 0) {
        return 0;
    }
    fields = &proreal->fields;
    item->state.texture.kind = ZR_TEXTURE_NONE;
    item->state.texture.image = 0;
    switch (s_flush.projectedTexture) {
    case NML_PROJECTED_CIRCLE:
        if (s_circleImage == 0) {
            return 0;
        }
        item->state.texture.kind = ZR_TEXTURE_IMAGE;
        item->state.texture.image = s_circleImage;
        break;
    case NML_PROJECTED_SILHOUETTE: item->state.texture.kind = ZR_TEXTURE_AUX; break;
    default: return 0;
    }
    /* TEX0 with the texture's alpha and modulation, TEX1 bilinear, CLAMP to the region. */
    item->state.texture_function = ZR_TFX_MODULATE;
    item->state.texture_alpha = 1;
    item->state.filter_linear = 1;
    item->state.clamp_u = item->state.clamp_v = 1;
    item->flags |= ZR_ITEM_STATE_TEXTURE;

    areaWidth = fields->unmodeled_114 == NML_PROREAL_FORMAT_32BIT ? 512.0f : 1024.0f;
    areaHeight = 512.0f;
    regionWidth = fields->unmodeled_108 > 0 ? (float)fields->unmodeled_108 : 1.0f;
    regionHeight = fields->unmodeled_10c > 0 ? (float)fields->unmodeled_10c : 1.0f;
    projection->kind = ((block->materialFlags & NML_BLOCK_MATERIAL_NAMED_PARTS) && proreal->fields.unmodeled_11c != 0)
                           ? ZR_PROJECTION_HARD_STEP
                           : ZR_PROJECTION_SHADE;
    memcpy(projection->matrix, fields->inverseTransform, sizeof(projection->matrix));
    projection->uv_window[0] = (fields->textureUOffset * areaWidth - (float)fields->unmodeled_100) / regionWidth;
    projection->uv_window[1] = fields->textureUScale * areaWidth / regionWidth;
    projection->uv_window[2] = (fields->textureVOffset * areaHeight - (float)fields->unmodeled_104) / regionHeight;
    projection->uv_window[3] = fields->textureVScale * areaHeight / regionHeight;
    item->projection = projection;
    return 1;
}

/* What the items of a pass are to the scene (ZR_ROLE_). */
static uint8_t nml_role_of(int pass) {
    switch (pass) {
    case NML_PASS_ALPHA_DEPTH: return ZR_ROLE_DEPTH_PREPASS;
    case NML_PASS_PROREAL: return ZR_ROLE_REDRAW;
    case NML_PASS_DROP: return ZR_ROLE_FAKE_SHADOW;
    case NML_PASS_SILHOUETTE: return ZR_ROLE_AUX;
    default: return ZR_ROLE_MAIN;
    }
}

/* The number of the frame's light set (zr_scene_add_light_set) that the programs of the item take
 * their lights from: the layout's lights in the world, as nml_emit_block_matrices reads them before
 * it brings them into the part's space. 0 for an item that takes none: the map layout's vertex
 * color programs without point lights, a block of the single light parameter set, the projected
 * texture pass (a projector's direction and colors) and the drop pass (a flat color). Light 0 is
 * the light whose direction the shadows of the model library and of the actors follow. */
static uint32_t nml_light_set_of(const NmlModelBlock *block, const LayoutStore *layout, int variant) {
    ZrSceneLightSet set;
    int points = s_flush.family == NML_FAMILY_ADD || s_flush.family == NML_FAMILY_ADD_ENV;
    int lit = variant != ZR_VARIANT_VERTEX_COLOR && (block->materialFlags & NML_MATERIAL_LIGHT_PARA) == 0;
    int row;

    if (s_flush.pass == NML_PASS_PROREAL || s_flush.pass == NML_PASS_DROP || (!lit && !points)) {
        return 0;
    }
    memset(&set, 0, sizeof(set));
    for (row = 0; row < 3; row++) {
        memcpy(set.direction[row], layout->fields.lightNormalMatrix[row], 3 * sizeof(float));
        memcpy(set.color[row], layout->fields.lightColorMatrix[row], 4 * sizeof(float));
    }
    memcpy(set.ambient, layout->fields.lightColorMatrix[3], 3 * sizeof(float));
    if (layout->fields.render_status & (NML_RENDER_GLOBAL_POINT_LIGHT | NML_RENDER_POINT_LIGHT)) {
        set.point_count = NML_POINT_LIGHT_MAX;
        for (row = 0; row < (int)NML_POINT_LIGHT_MAX; row++) {
            memcpy(set.point_position[row], &layout->fields.pointPosition[row].x, 3 * sizeof(float));
            set.point_position[row][3] = 1.0f;
            memcpy(set.point_color[row], &layout->fields.pointColor[row], 4 * sizeof(float));
        }
    }
    set.key_light = 0;
    return zr_scene_add_light_set(s_flush.frame, &set);
}

/* The sphere of the block that the shadow pass hands its item to (nml_shadow_casters), or null
 * while the flush draws the views. */
static const float *s_pShadowSphere = 0;

/* The draw item of one program call of the block. */
static void nml_draw_program(NmlModelBlock *block, LayoutStore *layout, int blockIndex, int variant, int sides) {
    ZrDrawItem item;
    int textureFamily = s_flush.family == NML_FAMILY_TEX_ENV;
    u32 status = layout->fields.render_status;
    /* The depth pass of an alpha group uploaded the layout's set and the block's texture
     * registers only for a block with material flag 4 (cut by its texture's alpha). Every
     * other block was drawn with the texture area and TEX0 that the block before it left,
     * another model's texture under this block's coordinates. That pass blends with fixed
     * alpha 0 and so leaves the colors as they are: its items name no set and draw without
     * a texture. The difference is the alpha written below the stencil bit, which the
     * original took from that unrelated texel. */
    int staleTexture = s_flush.pass == NML_PASS_ALPHA_DEPTH && (block->materialFlags & 4) == 0;

    /* The silhouette pass drew without texturing and sent no set, so its items name none. */
    zr_draw_item_default(&item, layout->fields.modelTwin,
                         ((status & NML_RENDER_TEXTURE_PASS) || staleTexture) ? 0 : s_flush.textureSet,
                         (uint32_t)blockIndex);
    item.key = x1_key_item(layout->fields.modelIndex, blockIndex);
    /* The object for the scene's own shadows: the owner of the model, or of the model it is entered
     * under (a face and its hair under the body). The map's blocks belong to none. */
    item.owner = x1_key_kind(item.key) == X1_KEY_MAP || x1_key_kind(item.key) == X1_KEY_BATTLE_MAP
                     ? 0u
                     : x1_key_group(layout->fields.modelIndex);
    item.family = (uint16_t)s_flush.family;
    item.variant = (uint16_t)variant;
    item.pass = (uint16_t)(s_flush.pass | (s_flush.viewport << 8));
    item.sides = (uint16_t)sides;
    nml_state_of(&item.state, &s_flush.context[0], s_flush.blended);
    item.state.fog = (uint8_t)s_flush.fog;
    item.flags = 0;
    if (!s_flush.textured || staleTexture) {
        item.flags |= ZR_ITEM_STATE_TEXTURE;
        item.state.texture.kind = ZR_TEXTURE_NONE;
    }
    if (s_flush.normalize) {
        item.flags |= ZR_ITEM_NORMALIZE;
    }
    if (layout->fields.axisSymmetryFlag & 1) {
        item.flags |= ZR_ITEM_MIRROR_Y;
    }
    /* Characters, enemies and mechs cast no contact shadows: only the objects of the map do. */
    if (x1_key_kind(item.key) == X1_KEY_ACTOR) {
        item.flags |= ZR_ITEM_NO_CONTACT_CAST;
    }
    /* Eye and lens materials use NML_MATERIAL_REFLECT for a stylized anime catchlight, not mirror SSR. */
    if ((layout->fields.render_status & NML_RENDER_FACE_MODEL) &&
        (strstr(block->name, x1_eyeMaterialName) != 0 || strstr(block->name, x1_lenz_name) != 0)) {
        item.flags |= ZR_ITEM_NO_SSR;
    }
    /* Sloped translucent map surfaces (cockpit glass canopies, water) stay kept beyond the guard band
     * so close-up or widescreen shots never drop visible panes, while dead-vertical translucent walls
     * and holograms (e.g. ev2290 MC_ELS01 holo01) remain subject to the ground guard when the camera
     * stands behind or inside them. */
    if (s_flush.pass == NML_PASS_ALPHA_COLOR && s_flush.blended &&
        (x1_key_kind(item.key) == X1_KEY_MAP || x1_key_kind(item.key) == X1_KEY_BATTLE_MAP)) {
        item.flags |= ZR_ITEM_KEEP_SLOPED;
    }
    item.part_matrix = s_flush.part;
    item.world_matrix = s_flush.world;
    item.role = nml_role_of(s_flush.pass);
    item.light_set = nml_light_set_of(block, layout, variant);
    if (block->flags & 1) {
        item.bone_matrices = s_flush.bones;
        item.bone_count = s_flush.boneCount;
    }
    item.lights = &s_flush.lights;
    item.fog = item.state.fog ? &s_flush.fogParams : 0;
    memcpy(item.multiply_color, &block->multiplyColor, sizeof(item.multiply_color));
    item.uv_scroll[0] = block->translationX;
    item.uv_scroll[1] = block->translationY;
    item.shape_weight = s_flush.shapeWeight;
    item.transparency = s_flush.transparency;
    if (variant > ZR_VARIANT_LIGHT) {
        /* The highlight strip draws with the second context. */
        nml_state_of(&s_flush.highlightState, &s_flush.context[1], 1);
        s_flush.highlightState.fog = item.state.fog;
        s_flush.highlight.highlight_state = &s_flush.highlightState;
        s_flush.highlight.reflection_state = 0;
        if (variant == ZR_VARIANT_REFLECTION) {
            /* The reflection strip draws with the first context (its tag clears the context
             * bit and sets the blend bit), under the test values of the pixel test packet:
             * the ALPHA the block draws with unless the packet replaces it. */
            NmlFlushContext reflection = s_flush.context[0];

            reflection.test = s_flush.reflectionTest;
            if (s_flush.reflectionBlendSet) {
                reflection.blend = s_flush.reflectionBlend;
            }
            if (s_flush.reflectionDepthOff) {
                reflection.depthOff = 1;
            }
            nml_state_of(&s_flush.reflectionState, &reflection, 1);
            s_flush.reflectionState.fog = item.state.fog;
            s_flush.highlight.reflection_state = &s_flush.reflectionState;
        }
        if (s_flush.reflectionRotationType == 1) {
            memset(s_flush.highlight.reflection_rotation, 0, sizeof(s_flush.highlight.reflection_rotation));
            s_flush.highlight.reflection_rotation[0] = 1.0f;
            s_flush.highlight.reflection_rotation[5] = 1.0f;
            s_flush.highlight.reflection_rotation[10] = 1.0f;
        }
        item.highlight = &s_flush.highlight;
    }
    if (s_flush.family == NML_FAMILY_PROREAL && !nml_projection_of(block, layout, &item)) {
        return;
    }
    if (s_pShadowSphere != 0) {
        zr_scene_shadow_draw(s_flush.frame, &item, s_pShadowSphere);
        return;
    }
    if (textureFamily && (status & NML_RENDER_TEXTURE_PASS)) {
        nml_view_open(2, &layout->fields.projectionMatrix[0][0]);
    } else if (s_flush.camera != 0) {
        nml_view_open(1, &s_flush.camera->viewMatrix[0][0]);
    }
    zr_scene_draw(s_flush.frame, &item, 1);
}

/* nmlPacketAddExecProg(block, layout, alphaPass, depthPass): called the
 * block's program (one or two entry points of the loaded family, by the
 * face and back rules) and sent the block's own vertex data behind it. Each
 * call becomes a draw item of the twin's block. */
static void nml_emit_block(NmlModelBlock *block, LayoutStore *layout, int alphaPass, int depthPass) {
    u32 status = layout->fields.render_status;
    int rows[2];
    int rowCount = 1;
    int blockIndex;
    int index;

    if (s_flush.frame == 0) {
        return;
    }
    if (layout->fields.modelTwin == 0) {
        nml_not_drawn(1, "a model without a registered twin is not drawn");
        return;
    }
    blockIndex = nml_block_index(layout->fields.model, block);
    if (blockIndex < 0) {
        return;
    }
    if (status & NML_RENDER_TEXTURE_PASS) {
        s_flush.pass = NML_PASS_SILHOUETTE;
    } else if (status & NML_RENDER_PROREAL) {
        s_flush.pass = NML_PASS_PROREAL;
    } else if (status & NML_RENDER_DROP_PASS) {
        s_flush.pass = NML_PASS_DROP;
    } else if (depthPass) {
        s_flush.pass = NML_PASS_ALPHA_DEPTH;
    } else {
        s_flush.pass = alphaPass ? NML_PASS_ALPHA_COLOR : NML_PASS_OPAQUE;
    }

    rows[0] = 3;
    if (depthPass) {
        rows[0] = 0;
    } else if ((block->flags & 0x80) || (status & 0x100)) {
        rows[0] = 1;
    } else if ((block->flags & 0x100) || (status & 0x200)) {
        rows[0] = 2;
    } else if (block->flags & 0x200) {
        rows[0] = 2;
        rows[1] = 1;
        rowCount = 2;
    } else if (alphaPass && (block->flags & 0x400) == 0 && (status & NML_RENDER_ZWRITE) == 0) {
        if ((layout->fields.renderLevel & 0x4) == 0) {
            rows[0] = 5;
            rows[1] = 4;
            rowCount = 2;
        }
    }
    nml_target_apply();
    for (index = 0; index < rowCount; index++) {
        int variant;
        int sides;

        if (nml_program(block, layout, s_flush.family, rows[index], &variant, &sides)) {
            nml_draw_program(block, layout, blockIndex, variant, sides);
        }
    }
}

/* ---- The shadow pass of the render services' own shadows ---- */

/* The light set of a layout's lights, as nml_light_set_of enters it for the layout's items. */
static uint32_t nml_shadow_light_set(const LayoutStore *layout) {
    ZrSceneLightSet set;
    int row;

    memset(&set, 0, sizeof(set));
    for (row = 0; row < 3; row++) {
        memcpy(set.direction[row], layout->fields.lightNormalMatrix[row], 3 * sizeof(float));
        memcpy(set.color[row], layout->fields.lightColorMatrix[row], 4 * sizeof(float));
    }
    memcpy(set.ambient, layout->fields.lightColorMatrix[3], 3 * sizeof(float));
    if (layout->fields.render_status & (NML_RENDER_GLOBAL_POINT_LIGHT | NML_RENDER_POINT_LIGHT)) {
        set.point_count = NML_POINT_LIGHT_MAX;
        for (row = 0; row < (int)NML_POINT_LIGHT_MAX; row++) {
            memcpy(set.point_position[row], &layout->fields.pointPosition[row].x, 3 * sizeof(float));
            set.point_position[row][3] = 1.0f;
            memcpy(set.point_color[row], &layout->fields.pointColor[row], 4 * sizeof(float));
        }
    }
    set.key_light = 0;
    return zr_scene_add_light_set(s_flush.frame, &set);
}

/*
 * Whether a caster's entry casts in this frame: whether the original's shadow of its kind is there,
 * with the size as the original weighs it for that kind above 0: the circles and the volumes of the
 * actors (kinds 1 to 4) at their size, the projected silhouettes (5, 6 and 10) by the fade with the
 * distance, the flattened model (7) by the transparency and the fog, the projected circle (8)
 * dropped where the fade ends, the circle on the floor (9) by the transparency. A caster without a
 * shadow of its own (kind 0) takes the game mode's size by its transparency. Every shadow that is
 * there is as dark as the others (zr_scene_shadow_draw).
 */
static int nml_shadow_present(const LayoutStore *layout, int viewport) {
    float size = (float)layout->fields.shadowCasterSize;

    switch (layout->fields.shadowCasterKind) {
    case 1:
    case 2:
    case 3:
    case 4: break;
    case 5:
    case 6:
    case 10:
        size = layout->fields.textureTransparency <= x1_textureTransparencyMin
                   ? 0.0f
                   : size * layout->fields.textureTransparency;
        break;
    case 7: size *= layout->fields.transparency * layout->fields.fogIntensity[viewport]; break;
    case 8:
        if (layout->fields.textureTransparency <= x1_circleViewLimitMin) {
            size = 0.0f;
        }
        break;
    case 9: size *= layout->fields.circleShadowScale; break;
    default: size *= layout->fields.transparency; break;
    }
    return size > 0.0f;
}

/* One block of the shadow pass: the item of the program its pass in the picture calls first, handed
 * to the pass with the block's sphere. */
static void nml_shadow_block(NmlModelBlock *block, LayoutStore *layout, int alphaPass, const Vector4 *sphere) {
    u32 status = layout->fields.render_status;
    int blockIndex;
    int row = 3;
    int variant;
    int sides;

    if (layout->fields.modelTwin == 0 ||
        (status & (NML_RENDER_TEXTURE_PASS | NML_RENDER_PROREAL | NML_RENDER_DROP_PASS)) != 0) {
        return;
    }
    blockIndex = nml_block_index(layout->fields.model, block);
    if (blockIndex < 0) {
        return;
    }
    s_flush.pass = alphaPass ? NML_PASS_ALPHA_COLOR : NML_PASS_OPAQUE;
    if ((block->flags & 0x80) || (status & 0x100)) {
        row = 1;
    } else if ((block->flags & 0x100) || (status & 0x200) || (block->flags & 0x200)) {
        row = 2;
    }
    if (nml_shadow_present(layout, s_flush.viewport) &&
        nml_program(block, layout, s_flush.family, row, &variant, &sides)) {
        s_pShadowSphere = &sphere->x;
        nml_draw_program(block, layout, blockIndex, variant, sides);
        s_pShadowSphere = 0;
    }
}

/* Whether a block of a group casts: a block of a caster's entry, not of the map, and not an unlit
 * self-illuminated material (NML_MATERIAL_LIGHT_PARA: space skyboxes like mobj_133/mobj_134 even
 * when loaded as actors, glowing panels). The render services leave out its painted blocks
 * themselves. */
static int nml_shadow_casts(const NmlBlockGroup *group, const LayoutStore *layout, const NmlModelBlock *material) {
    return layout->fields.shadowCaster != 0 && (group->flags & NML_GROUP_MAP) == 0 &&
           (material->materialFlags & NML_MATERIAL_LIGHT_PARA) == 0;
}

/*
 * The shadow pass of the render services' own shadows (zr_scene_shadow_begin), before the views of
 * the main viewport: every block of the casters' entries (x1_nmlModelSetShadowCaster: characters and
 * objects) that the light's volume reaches, whatever the view's test said, as its pass in the
 * picture draws it. The opaque groups give every block, the alpha groups the blocks cut by their
 * texture's alpha (material flag 4) that are not added to the picture. The map casts nothing: its
 * paint holds its shadows. The light is that of the map (the first group of the map layout), or of
 * the first group, and the shadows' direction the original's: the key light's across the ground
 * with a fixed rise of 1.5, or the scene's shadow vector. The flush's own state is left as it was.
 */
static void nml_shadow_casters(int viewport, StudioCamera *camera) {
    static unsigned char saved[sizeof(s_flush)];
    const ZGameRunArgs *session = x1_frame_session();
    LayoutStore *light = 0;
    ZrViewParams view;
    float direction[3];
    uint32_t lightSet;
    int savedTest = s_nPixelTestType;
    const NmlModel *savedCache = s_pModelCache;
    int index;

    if (s_flush.frame == 0 || camera == 0 || session == 0 || session->render == 0 ||
        zr_scene_shadows(session->render) != ZR_SHADOWS_DYNAMIC) {
        return;
    }
    for (index = 0; index < nml_non_alpha_group_count() && light == 0; index++) {
        NmlBlockGroup *group = nml_non_alpha_group(index);
        if ((group->flags & NML_GROUP_MAP) != 0 && group->blockCount > 0) {
            light = s_apModelLayout[s_aBlockLayout[group->firstBlock]];
        }
    }
    if (light == 0 && nml_non_alpha_group_count() > 0 && nml_non_alpha_group(0)->blockCount > 0) {
        light = s_apModelLayout[s_aBlockLayout[nml_non_alpha_group(0)->firstBlock]];
    }
    if (light == 0) {
        return;
    }
    lightSet = nml_shadow_light_set(light);
    direction[0] = light->fields.lightNormalMatrix[0][0];
    direction[1] = 1.5f;
    direction[2] = light->fields.lightNormalMatrix[0][2];
    if (s_nShadowVec != 0) {
        direction[0] = s_inShadowVec.x;
        direction[2] = s_inShadowVec.z;
    }
    memset(&view, 0, sizeof(view));
    nml_view_camera(camera, viewport, &view);
    if (!zr_scene_shadow_begin(s_flush.frame, &view.camera, lightSet, direction)) {
        return;
    }
    memcpy(saved, &s_flush, sizeof(s_flush));

    for (index = 0; index < nml_non_alpha_group_count(); index++) {
        NmlBlockGroup *group = nml_non_alpha_group(index);
        int blockIndex;

        if ((group->flags & NML_GROUP_PROREAL) != 0) {
            continue;
        }
        for (blockIndex = group->firstBlock; blockIndex < group->firstBlock + group->blockCount; blockIndex++) {
            NmlModelBlock *material = s_apBlock[blockIndex];
            LayoutStore *layout = s_apModelLayout[s_aBlockLayout[blockIndex]];
            ZrCullBlock cull;

            if (!nml_shadow_casts(group, layout, material)) {
                continue;
            }
            memcpy(cull.sphere, &s_aBlockSphere[blockIndex], sizeof(cull.sphere));
            cull.caller = 0;
            if (!zr_scene_shadow_cull(s_flush.frame, &cull)) {
                continue;
            }
            nml_emit_depth_write_off(0);
            nml_emit_strip_tags(material, layout, 0);
            nml_emit_family(material, layout);
            nml_emit_texture_set(layout);
            s_nPixelTestType = -1;
            nml_emit_pixel_control(material, layout, viewport);
            nml_emit_block_material(material, layout, 0, viewport);
            nml_emit_block_matrices(material, layout, camera);
            nml_shadow_block(material, layout, 0, &s_aBlockSphere[blockIndex]);
        }
    }
    for (index = 0; index < s_nAlphaOrder; index++) {
        NmlBlockGroup *group = s_apAlphaOrder[index];
        int blockIndex;

        if ((group->flags & NML_GROUP_PROREAL) != 0) {
            continue;
        }
        for (blockIndex = group->firstBlock; blockIndex > group->firstBlock - group->blockCount; --blockIndex) {
            NmlModelBlock *material = s_apBlock[blockIndex];
            LayoutStore *layout = s_apModelLayout[s_aBlockLayout[blockIndex]];
            ZrCullBlock cull;

            if (!nml_shadow_casts(group, layout, material) || (material->materialFlags & 4) == 0 ||
                (material->materialFlags & (NML_MATERIAL_BLEND_ADD | NML_MATERIAL_BLEND_SUB)) != 0) {
                continue;
            }
            memcpy(cull.sphere, &s_aBlockSphere[blockIndex], sizeof(cull.sphere));
            cull.caller = 0;
            if (!zr_scene_shadow_cull(s_flush.frame, &cull)) {
                continue;
            }
            nml_emit_depth_write_off(1);
            nml_emit_strip_tags(material, layout, 1);
            nml_emit_family(material, layout);
            nml_emit_texture_set(layout);
            s_nPixelTestType = -1;
            nml_emit_pixel_control(material, layout, viewport | 0x10000);
            nml_emit_blend(layout->fields.alpha);
            nml_emit_block_material(material, layout, 0, viewport);
            nml_emit_block_matrices(material, layout, camera);
            nml_shadow_block(material, layout, 1, &s_aBlockSphere[blockIndex]);
        }
    }
    zr_scene_shadow_end(s_flush.frame);
    memcpy(&s_flush, saved, sizeof(s_flush));
    s_nPixelTestType = savedTest;
    s_pModelCache = savedCache;
}

/* nmlPacketClrModelCache: forgot the last bone matrix list, primitive tag
 * and pixel test sent, so the next block sends its own. */
static void nml_emit_forget_block_state(void) {
    s_pModelCache = 0;
}

/* nmlPacketClrTextureCache: forgot the last texture set sent. */
static void nml_emit_forget_texture_set(void) {}

/* nmlPacketDirectData: added a reference to the queued direct data, count
 * quadwords that start with their own transfer tag. Returned nonzero when
 * the packet was full. A function queued with nmlModelDirectDraw draws
 * through the frame services at this place of the order. The texture uploads
 * of nmlModelDirectSendXtx need nothing, the textures are twins. */
static int nml_emit_direct(const NmlDirectRecord *record) {
    if (s_flush.frame == 0) {
        return 0;
    }
    switch (record->kind) {
    case NML_DIRECT_CALL:
        if (record->draw != 0) {
            nml_view_close();
            nml_target_apply();
            X1_PICK_TAG(X1_PICK_TAG_DIRECT);
            record->draw((void *)record->data);
            X1_PICK_TAG(X1_PICK_TAG_MODELS);
        }
        break;
    default: break;
    }
    return 0;
}

/* The circle shadow texture as images of the render services: the 64 x 64 palette
 * indices through the palette, black with the alpha of the ramp. The render services
 * write an image's pixels before any draw of the frame they were given in, so an image
 * that a draw of this frame used is not given another ramp before the next frame: every
 * draw shows the ramp that was sent just before it, as the original's did. A new ramp
 * takes an image that no draw of this frame used, the one used longest ago first, or a
 * new image. s_circleImage is declared with the flush's state and holds the image of the
 * last ramp sent. */
#define NML_CIRCLE_IMAGES 64

typedef struct NmlCircleImage {
    ZrImage *image;
    ZrContext *context; /* the render services the image belongs to */
    u8 alpha[16];
    int filled;
    uint32_t used; /* the frame (x1_frame_flips) that drew with it last */
} NmlCircleImage;

static NmlCircleImage s_circleImages[NML_CIRCLE_IMAGES];
static int s_circleImageCount;

/* The image for a new ramp: one from an ended context, one that no draw of this frame
 * used (the one used longest ago first), or a new one; when every image is in use in
 * this frame, the one used first in it. */
static NmlCircleImage *nml_circle_take(ZrContext *context, uint32_t frame) {
    NmlCircleImage *oldest = 0;
    int i;

    for (i = 0; i < s_circleImageCount; i++) {
        NmlCircleImage *c = &s_circleImages[i];

        if (c->context != context) {
            return c;
        }
        if (c->filled && c->used == frame) {
            continue;
        }
        if (oldest == 0 || (uint32_t)(frame - c->used) > (uint32_t)(frame - oldest->used)) {
            oldest = c;
        }
    }
    if (oldest != 0) {
        return oldest;
    }
    if (s_circleImageCount < NML_CIRCLE_IMAGES) {
        return &s_circleImages[s_circleImageCount++];
    }
    return &s_circleImages[0];
}

/* nmlPacketSendCircleTexture: uploaded the 64 x 64 circle shadow texture and
 * its palette (with the alpha ramp of circleShadowRatioTable) to the texture
 * area, for the projected circle shadow and the drop circle that follow. Here
 * an image of the render services that stands for this ramp is chosen or filled. */
static void nml_emit_circle_texture(const struct NmlShadowTexture *shadow, const int *alphaRamp) {
    static u32 rgba[NML_CIRCLE_SHADOW_SIZE * NML_CIRCLE_SHADOW_SIZE];
    ZrContext *context;
    uint32_t frame;
    NmlCircleImage *c;
    u8 alpha[16];
    int index;

    s_circleImage = 0;
    if (s_flush.frame == 0) {
        return;
    }
    context = zr_frame_context(s_flush.frame);
    if (context == 0) {
        return;
    }
    frame = x1_frame_flips();
    s_flush.projectedTexture = NML_PROJECTED_CIRCLE;
    /* The ramp's 16 colors in palette order: the original's table has them in the
     * console's order, entries 0 to 7 and 16 to 23. */
    for (index = 0; index < 16; index++) {
        alpha[index] = (u8)((u32)alphaRamp[index < 8 ? index : index + 8] >> 24);
    }
    for (index = 0; index < s_circleImageCount; index++) {
        c = &s_circleImages[index];
        if (c->filled && c->context == context && memcmp(alpha, c->alpha, sizeof(alpha)) == 0) {
            c->used = frame;
            s_circleImage = c->image;
            return;
        }
    }
    c = nml_circle_take(context, frame);
    if (c->image == 0 || c->context != context) {
        /* An image of a session that ended went with its render services. */
        c->image = zr_image_create(context, NML_CIRCLE_SHADOW_SIZE, NML_CIRCLE_SHADOW_SIZE);
        c->context = context;
        c->filled = 0;
    }
    if (c->image == 0) {
        return;
    }
    for (index = 0; index < NML_CIRCLE_SHADOW_SIZE * NML_CIRCLE_SHADOW_SIZE; index++) {
        unsigned int pixel = shadow->pixels[index / NML_CIRCLE_SHADOW_SIZE][index % NML_CIRCLE_SHADOW_SIZE] & 15;

        rgba[index] = (u32)alpha[pixel] << 24;
    }
    zr_image_update(c->image, rgba);
    memcpy(c->alpha, alpha, sizeof(alpha));
    c->filled = 1;
    c->used = frame;
    s_circleImage = c->image;
}

/* nmlPacketMakeCircleTexture: projected four corners of a square around the
 * model's centre (x and z plus and minus circleScale times 0.4, at the
 * placement's height or the shadow height, plus 0.005) and drew it as a strip
 * with the circle texture over it (s and t from 0 to 1, perspective-correct):
 * the picture times the texture's alpha (blend Cd * As), with the depth test
 * "greater" and no depth write. A triangle with a clipped corner was not
 * drawn. */
static void nml_emit_drop_circle(LayoutStore *layout, StudioCamera *camera) {
    static const float xOffsets[4] = {-1.0f, 1.0f, -1.0f, 1.0f};
    static const float zOffsets[4] = {-1.0f, -1.0f, 1.0f, 1.0f};
    const float radiusScale = 0.40000000596046448f;
    const float heightOffset = 0.004999999888241291f;
    Zr2dVertex corners[4];
    Zr2dVertex triangles[6];
    int clipped[4];
    ZrState state;
    int count = 0;
    int i;

    if (s_flush.frame == 0 || layout == 0 || camera == 0) {
        return;
    }
    if (s_circleImage == 0) {
        nml_not_drawn(3, "the drop circle shadow has no circle texture");
        return;
    }
    for (i = 0; i < 4; i++) {
        float position[4];
        float clip[4];
        float q;
        int lane;

        position[0] = layout->fields.center.v.x + xOffsets[i] * layout->fields.circleScale * radiusScale;
        position[2] = layout->fields.center.v.z + zOffsets[i] * layout->fields.circleScale * radiusScale;
        position[1] = layout->fields.place[3][1] + heightOffset;
        if (layout->fields.shadowHeightEnabled != 0) {
            position[1] = layout->fields.shadowHeight + heightOffset;
        }
        position[3] = 1.0f;
        for (lane = 0; lane < 4; lane++) {
            clip[lane] = position[0] * camera->viewMatrix[0][lane] + position[1] * camera->viewMatrix[1][lane] +
                         position[2] * camera->viewMatrix[2][lane] + position[3] * camera->viewMatrix[3][lane];
        }
        clipped[i] = fabsf(clip[0]) > fabsf(clip[3]) || fabsf(clip[1]) > fabsf(clip[3]) ||
                     fabsf(clip[2]) > fabsf(clip[3]);
        q = zgs_console_div(1.0f, clip[3]);
        memset(&corners[i], 0, sizeof(corners[i]));
        corners[i].x = (int)((clip[0] * q * camera->screenScale.x + camera->screenOffset.x) * 16.0f) -
                       (2048 - ZR_GAME_WIDTH / 2) * 16;
        corners[i].y = (int)((clip[1] * q * camera->screenScale.y + camera->screenOffset.y) * 16.0f) -
                       (2048 - ZR_GAME_HEIGHT / 2) * 16;
        corners[i].z = (u32)(int)(clip[2] * q * camera->screenScale.z + camera->screenOffset.z) & 0xffffffu;
        corners[i].s = (float)(i & 1);
        corners[i].t = (float)(i >> 1);
        corners[i].q = q;
        corners[i].rgba = 0x80808080u;
        corners[i].fog = 255;
    }
    for (i = 0; i < 2; i++) {
        if (clipped[i] || clipped[i + 1] || clipped[i + 2]) {
            continue;
        }
        triangles[count++] = corners[i];
        triangles[count++] = corners[i + 1];
        triangles[count++] = corners[i + 2];
    }
    if (count == 0) {
        return;
    }
    nml_view_close();
    nml_target_apply();
    zr_state_default(&state);
    state.blend = ZR_BLEND_DARKEN;
    state.depth_test = ZR_DEPTH_GREATER;
    state.depth_write = 0;
    state.mask_write = ZR_MASK_KEEP;
    state.filter_linear = 1;
    state.clamp_u = state.clamp_v = 0;
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = s_circleImage;
    zr_2d_set_state(s_flush.frame, &state);
    zr_2d_triangles(s_flush.frame, triangles, count);
}

/* The filters (nml_filter_set.c) draw on the picture, as the original's set
 * its frame buffer and FBA 0 in the first drawing context. */
static void nml_filter_on_picture(void) {
    s_flush.context[0].frameMask = 0;
    s_flush.context[0].destAlpha = 0;
    s_flush.target = NML_TARGET_PICTURE;
    nml_view_close();
    nml_target_apply();
}

/* nmlFilterSetFrameAlphaClear: a sprite over the picture with the color
 * channels masked, which cleared the destination alpha. */
static void nml_emit_filter_dest_alpha_clear(void) {
    if (s_flush.frame == 0) {
        return;
    }
    nml_filter_on_picture();
    x1_nmlFilterSetFrameAlphaClear();
}

/* nmlFilterSetFrameToBuffer(page): copied the 512 x 448 picture at the page
 * into the flip buffer: the capture slot that stands for it. */
static void nml_emit_filter_capture(int page) {
    if (s_flush.frame == 0) {
        return;
    }
    nml_view_close();
    nml_target_apply();
    x1_nmlFilterSetFrameToBuffer(page);
}

/* nmlFilterSetBufferRender(opacity): drew the flip buffer over the picture
 * as one sprite with a fixed alpha. */
static void nml_emit_filter_capture_draw(float opacity) {
    if (s_flush.frame == 0) {
        return;
    }
    /* The port's free camera can leave the screen filters out (x1_freecam.h). */
    if (x1_freecam_draw_switches & ZDBG_FREECAM_NO_FILTERS) {
        return;
    }
    nml_view_close();
    nml_target_apply();
    x1_nmlFilterSetBufferRender(opacity);
}

/* nmlFilterBackClear: cleared the flip buffer, with the depth test off. Its
 * frame buffer stays set for the BACK_CLEAR group that draws into it next. */
static void nml_emit_filter_back_clear(void) {
    if (s_flush.frame == 0) {
        return;
    }
    s_flush.context[0].depthOff = 1;
    s_flush.target = NML_TARGET_FLIP;
    nml_view_close();
    nml_target_apply();
    x1_nmlFilterBackClear();
}

/* nmlFilterSetFlatRender(layout): composited the flip buffer onto the
 * picture (the auxiliary target that stands for it), additively with the
 * layout's transparency (its copy in circleShadowScale) as fixed alpha. */
static void nml_emit_filter_flat(LayoutStore *layout) {
    if (s_flush.frame == 0) {
        return;
    }
    if (x1_freecam_draw_switches & ZDBG_FREECAM_NO_FILTERS) {
        return;
    }
    s_flush.context[0].depthOff = 1;
    nml_filter_on_picture();
    x1_nmlFilterSetFlatRender(layout);
}

/* nmlFilterSetPacket(layout, count): drew the filters of the layout's mask:
 * bit 0 the Gnosis grid, bit 1 the stealth strips. count is the library's
 * frame counter, which animates them. */
static void nml_emit_filter(LayoutStore *layout, int count) {
    if (s_flush.frame == 0) {
        return;
    }
    if (x1_freecam_draw_switches & ZDBG_FREECAM_NO_FILTERS) {
        return;
    }
    nml_filter_on_picture();
    /* The grid swings by logic frames: a picture short of the end of one shows an earlier phase. */
    x1_nmlFilterSetLater(s_nPause == 0 ? 1.0f - nmlStepReached() : 0.0f);
    x1_nmlFilterSetPacket(layout, count);
}

/* nmlFilterSetTexClear(page): cleared the texture area used as a target. */
static void nml_emit_filter_texture_clear(int page) {
    if (s_flush.frame == 0) {
        return;
    }
    nml_view_close();
    nml_target_apply();
    x1_nmlFilterSetTexClear(page);
}

/* nmlFilterSetTexFillDraw(page, layout): finished the silhouette texture of
 * a projected shadow (flattened its alpha to the shadow strength). The
 * receivers' pass that follows projects it. */
static void nml_emit_filter_texture_fill(int page, LayoutStore *layout) {
    if (s_flush.frame == 0) {
        return;
    }
    nml_view_close();
    nml_target_apply();
    x1_nmlFilterSetTexFillDraw(page, layout);
    s_flush.projectedTexture = NML_PROJECTED_SILHOUETTE;
}

/* nmlFilterSetVolumeCubeRender(min, max): drew the box of the projected
 * shadow's volume into the destination alpha for the receiver test. Returned
 * nonzero when a face of the box needed clipping, in which case the receivers
 * are drawn without the destination alpha test. */
static int nml_emit_filter_volume(Vector4 *min, Vector4 *max) {
    if (x1_xglStudioGetActiveCamera() == 0) {
        return 0;
    }
    if (s_flush.frame != 0) {
        nml_filter_on_picture();
    }
    return x1_nmlFilterSetVolumeCubeRender(min, max);
}

/* fade_render: added direct data with the whole-picture scissor, normal
 * blending, the depth test set to "always" and one sprite over the picture
 * in the fade color with the level (0 to 128) as alpha. The sprite's depth
 * was 0x00fffffc for a fade-out and 0x02ffffff for a fade-in (24 bits of it
 * reach the depth buffer). */
static void nml_emit_fade_sprite(XglPacket *packet, const int color[3], int level, unsigned int depth) {
    const ZGameRunArgs *session = x1_frame_session();
    ZrFrame *frame;
    ZrFrame *saved = s_flush.frame;
    ZrState state;
    u32 rgba;

    (void)packet;
    if (session == 0 || session->render == 0) {
        return;
    }
    frame = x1_frame_current();
    zr_state_default(&state);
    state.blend = ZR_BLEND_NORMAL;
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.depth_write = 1;
    rgba = ((u32)color[0] & 0xff) | (((u32)color[1] & 0xff) << 8) | (((u32)color[2] & 0xff) << 16) |
           (((u32)level & 0xff) << 24);
    s_flush.frame = frame;
    /* Over the whole picture, which has the original's in its middle. */
    nml_sprite(&state, -x1_frame_picture_extend(), 0, ZR_GAME_WIDTH + x1_frame_picture_extend(), ZR_GAME_HEIGHT, rgba,
               depth);
    s_flush.frame = saved;
}

static float _VectorLengthSQ(const Vector4 *first, const Vector4 *second) {
    float lengthSq;

    lengthSq = zgs_vec_distance_squared_xyz(zgs_vec_load(first), zgs_vec_load(second));
    return lengthSq;
}

/* The screen point of vector through the camera's view matrix, screen scale and offset
 * (zgs_vec_project_clip), and its clip flags. */
static int _CurRotTransPersClip(int *destination, const StudioCamera *camera, const Vector4 *vector) {
    return zgs_vec_project_clip(destination, camera->viewMatrix, camera->screenScale, camera->screenOffset,
                               zgs_vec_load(vector));
}

/*
 * Transforms a position by matrix and stores the fog value of the result in lane w of the
 * destination: fog z plus fog w times 1/w, clamped between fog x and fog y. The other lanes
 * receive the transformed position.
 */
static void _CurRotTransPersFog(Vector4 *destination, const Matrix4 matrix, const Vector4 *vector, const Vector4 *fog) {
    Vector4 fogPara = zgs_vec_load(fog);
    Vector4 transformed = zgs_vec_apply_point(matrix, zgs_vec_load(vector));
    float reciprocal = zgs_vec_quotient(1.0f, transformed.w);
    float level = fogPara.z + fogPara.w * reciprocal;

    level = zgs_vec_max(level, fogPara.x);
    level = zgs_vec_min(level, fogPara.y);
    *destination = zgs_vec_with_w(transformed, level);
}

static void _CurApplyMatrix(Vector4 *destination, const Matrix4 matrix, const Vector4 *vector) {
    *destination = zgs_vec_apply_point(matrix, zgs_vec_load(vector));
}

/*
 * The centre of a skinned model in the model's space. weights is the constant
 * matrix of a skin joint and matrix its skin matrix. The joint's rest position
 * (row 3 of weights) is taken through the transposed rotation (rows 0 to 2) and
 * negated, and that point is transformed by the skin matrix: the destination
 * receives where the joint's origin is now.
 */
static void _WeightToGlobalVec(Vector4 *destination, Matrix4 matrix, Matrix4 weights) {
    Vector4 rest = zgs_vec_load(weights[3]);
    float local[3];
    int row;

    for (row = 0; row < 3; row++) {
        local[row] = weights[row][0] * rest.x + weights[row][1] * rest.y + weights[row][2] * rest.z;
    }
    *destination = zgs_vec_apply_point(matrix, zgs_vec_make(0.0f - local[0], 0.0f - local[1], 0.0f - local[2], 1.0f));
}

/* Resets a LayoutStore to its default state: identity place matrices, default slot values and zeroed point colors. */
void x1_CLEAR_LAYOUT_MODEL(LayoutStore *arg0) {
    StudioLight *light;

    x1_xglStudioChange(0);
    x1_xglStudioGetLight(&light);
    x1_xglLightCalcMatrix(light);
    QuadwordCopyMatrix(arg0->fields.lightColorMatrix, &light->color_modifier_matrix);
    QuadwordCopyMatrix(arg0->fields.lightNormalMatrix, light->normal_matrix);
    QuadwordCopyMatrix(s_inGblPlace, arg0->fields.place);
    QuadwordCopy(&s_inGblPos, &arg0->fields.center);
    arg0->fields.transparency = 1.0f;
    arg0->fields.reflTransparency = 2.0f;
    arg0->fields.circleShadowScale = 1.0f;
    arg0->fields.shadowCaster = 0;
    arg0->fields.texture = 0;
    x1_xglMatrixUnit(arg0->fields.place);
    x1_xglMatrixUnit(arg0->fields.inversePlace);
    arg0->fields.currentMatrix = 0;
    arg0->fields.render_status &= 0xFF000000;
    arg0->fields.alpha = 0x44;
    arg0->fields.defaultBlockAlpha = 1.0f;
    arg0->fields.viewportAlpha[0] = 1.0f;
    arg0->fields.viewportAlpha[1] = 1.0f;
    arg0->fields.viewportAlpha[2] = 1.0f;
    arg0->fields.viewportAlpha[3] = 1.0f;
    arg0->fields.viewportFlags[0] = 0.0f;
    arg0->fields.viewportFlags[1] = 0.0f;
    arg0->fields.viewportFlags[2] = 0.0f;
    arg0->fields.viewportFlags[3] = 0.0f;
    s_inScale.z = 1.0f;
    s_inScale.y = 1.0f;
    s_inScale.x = 1.0f;
    arg0->fields.pixelAlpha = 117;
    arg0->fields.alphaLimit = 1.0f;
    arg0->fields.multiplyColor.w = 1.0f;
    arg0->fields.multiplyColor.z = 1.0f;
    arg0->fields.multiplyColor.y = 1.0f;
    arg0->fields.multiplyColor.x = 1.0f;
    arg0->fields.packetFilterFlags = 0.0f;
    arg0->fields.stealthParts[0] = 0;
    arg0->fields.stealthEntryCount = 0.0f;
    arg0->fields.axisSymmetry = 0.0f;
    arg0->fields.texMapWeight = 1.0f;
    arg0->fields.window = 0.0f;
    arg0->fields.texMapMode = 0.0f;
    arg0->fields.shadowHeightEnabled = 0.0f;
    arg0->fields.renderLevel = 0.0f;
    arg0->fields.partPixelAlphaCount = 0.0f;
    arg0->fields.clipMasks = 0;
    arg0->fields.specialBlockAlpha = 1.0f;
    arg0->fields.fogIntensity[0] = 1.0f;
    arg0->fields.fogIntensity[1] = 1.0f;
    arg0->fields.fogIntensity[2] = 1.0f;
    arg0->fields.fogIntensity[3] = 1.0f;
    arg0->fields.circleScale = 0.0f;
    QuadwordZeroMatrix(&arg0->fields.pointColor[0]);
    QuadwordZero(&arg0->fields.center);
    QuadwordZero(&arg0->fields.currentPosition);
    arg0->fields.modelTwin = 0;
    arg0->fields.textureTwin = 0;
}

/* Builds the radial circle shadow texture once and its first alpha ramp. */
static void CONSTRUCT_CIRCLR_SHADOW(void) {
    int row;
    int column;
    struct NmlShadowTexture *shadow;
    float pixelScale = 14.0f;

    if (s_nCircleShadow != 0) {
        return;
    }
    row = 0;
    shadow = &s_aCircleShadow;

    for (; row < NML_CIRCLE_SHADOW_SIZE; row++) {
        float y = (float)row - 32.0f;
        for (column = 0; column < NML_CIRCLE_SHADOW_SIZE; column++) {
            float x = (float)column - 32.0f;
            float distance = __builtin_sqrtf(x * x + y * y);
            if (distance <= 1.0f) {
                distance = 0.0f;
            } else if (distance > 32.0f) {
                distance = 1.0f;
            } else {
                distance = (distance - 1.0f) / 31.0f;
            }
            shadow->pixels[row][column] = (unsigned char)zgs_console_to_uint((1.0f - distance) * pixelScale);
        }
    }

    set_circle_shadow_ratio(0x1e);
    s_nCircleShadow = 1;
}

static void CONSTRUCT_ALPHA_GROUP(void) {
    s_nAlphaGroup = 0;
    s_nNonAlphaGroup = 0;
    s_nOutAlphaGroup = 0;
    s_nOutNonAlphaGroup = 0;
}

static void INIT_ALPHA_GROUP(void) {
    CONSTRUCT_ALPHA_GROUP();
}

static void FLUSH_ALPHA_GROUP(void) {
    s_nAlphaGroup = 0;
    s_nNonAlphaGroup = 0;
    s_nOutAlphaGroup = 0;
    s_nOutNonAlphaGroup = 0;
}

static void CLEAR_PROREAL(NmlProRealState *proReal) {
    proReal->texture_slot = 0;
}

static void CONSTRUCT_BACK_BUFFER(void) {
    s_inBackBuffer[0x10 / 4] = -1;
    s_inBackBuffer[0x14 / 4] = 0;
    s_inBackBuffer[0x00 / 4] = 0;
    s_inBackBuffer[0x04 / 4] = 0;
    s_inBackBuffer[0x08 / 4] = 0;
    s_inBackBuffer[0x0c / 4] = 0;
    s_inBackBuffer[0x18 / 4] = 0;
    s_inBackBuffer[0x1c / 4] = 0;
    s_inBackBuffer[0x20 / 4] = 0;
    s_inBackBuffer[0x24 / 4] = 0;
}

static void INIT_BACK_BUFFER(void) {
    s_inBackBuffer[0x10 / 4] = -1;
    s_inBackBuffer[0x14 / 4] = 0;
    s_inBackBuffer[0x00 / 4] = 0;
    s_inBackBuffer[0x04 / 4] = 0;
    s_inBackBuffer[0x08 / 4] = 0;
    s_inBackBuffer[0x0c / 4] = 0;
    s_inBackBuffer[0x18 / 4] = 0;
    s_inBackBuffer[0x1c / 4] = 0;
    s_inBackBuffer[0x20 / 4] = 0;
}

static void FLUSH_BACK_BUFFER(void) {
    s_inBackBuffer[0x00 / 4] = 0;
}

static void CONSTRUCT_PARENT_BUF(void) {
    s_nParentBuf = 0;
}

static void INIT_PARENT_BUF(void) {
    CONSTRUCT_PARENT_BUF();
}

static void FLUSH_PARENT_BUF(void) {
    s_nParentBuf = 0;
}

static void CONSTRUCT_MAP_HANDLE(void) {
    s_inMapHandle.layout = 0;
    s_inMapHandle.entry = 0;
}

static void INIT_MAP_HANDLE(void) {
    CONSTRUCT_MAP_HANDLE();
}

static void CLEAR_MAP_HANDLE(void) {
    s_inMapHandle.entry = 0;
}

static void FLUSH_MAP_HANDLE(void) {
    s_inMapHandle.layout = 0;
}

static void CONSTRUCT_FADE_CONTROL(FadeControl *control) {
    control->frame = -1;
    control->duration = 1;
    control->skipRender = 0;
    control->dispose = 0;
    control->cancelFrames = 0;
    control->startDelay = 0;
    control->locked = 0;
    control->drawn = 0;
}

static void INIT_FADE_CONTROL(FadeControl *control) {
    CONSTRUCT_FADE_CONTROL(control);
}

static void CLEAR_MODEL_ENTRY(void) {
    s_nDispVisible = -1;
    s_nToumeiNum = s_nShadowVec = s_nMapShadowParts = s_aTexName[0] = s_aMatName.text[0] = 0;
    s_fSortOffsetEntry = 0.0f;
    s_nParent = 0;
    s_nClip = 0;
    s_nShapeNum = 0;
    s_nMapClip = 0;
}

static void CONSTRUCT_MODELSYSTEM(void) {
    int primaryWindow = 2;
    int inactiveWindow = 0;
    unsigned int initialBlockCount = 1;

    x1_g_aSubWindow[0] = primaryWindow;
    s_nModel = 0;
    s_nBlocks = initialBlockCount;
    s_nGameBlocks = initialBlockCount;
    s_nDirect = 0;
    s_nBlocksAlpha = 0;
    s_nGameBlocksAlpha = 0;
    s_nMixedBlocks = 0;
    s_nOutBlocks = 0;
    s_nOutBlocksAlpha = 0;
    s_nBlocksAlphaLast = 0;
    s_nGameBlocksAlphaLast = 0;
    s_nAnotherStudio = 0;
    s_nUseStealth = 0;
    s_nUseGnosys = 0;
    s_nUseZwrite = 0;
    s_nMapAlphaEntry = 0;
    s_nMapLast = 0;
    s_nMainCameraWarp = 0;
    s_nRenderCancel = 0;
    s_nRenderCancelOld = 0;
    s_nFrameLockOff = 0;
    s_nPause = 0;
    s_nMenu = 0;
    x1_g_aSubWindow[3] = x1_g_aSubWindow[2] = x1_g_aSubWindow[1] = inactiveWindow;
    s_nEffectWrite = 1;
    QuadwordZeroMatrix(s_inGblPointC);
    QuadwordZero(&s_inGblFogCol[0]);
    QuadwordZero(&s_inGblFogPara);
}

static void INIT_MODELSYSTEM(void) {
    CONSTRUCT_MODELSYSTEM();
}

static void FLUSH_MODELSYSTEM(void) {
    StudioCamera *camera;

    s_nPacketSignal = s_nPacketSignal + 1;
    /* The records of the frame just flushed stay readable until the next
     * flush. The entries of the next frame go to the other generation. */
    x1_nml_frame_flip();
    s_nBlocks = 1;
    s_nModel = 0;
    x1_key_frame_begin();
    s_nCulledModels = 0;
    s_nCulledBlocks = 0;
    s_nDirect = 0;
    s_nBlocksAlpha = 0;
    s_nGameBlocks = 1;
    s_nGameBlocksAlpha = 0;
    s_nMixedBlocks = 0;
    s_nOutBlocks = 0;
    s_nOutBlocksAlpha = 0;
    s_nBlocksAlphaLast = 0;
    s_nGameBlocksAlphaLast = 0;
    s_nAnotherStudio = 0;
    s_nUseStealth = 0;
    s_nUseGnosys = 0;
    s_nUseZwrite = 0;
    s_nUseBackBuffer = 0;
    s_nMapAlphaEntry = 0;
    s_nFrameLockOff = 0;
    /* The jump test follows the game camera, also while the port's free camera draws
     * (x1_freecam.h keeps the free view's own). */
    camera = x1_freecam_game_camera(x1_xglStudioSelectGetActiveCamera(0));
    if (camera != 0) {
        /* The jump test compares with the camera of one logic frame before: a draw run or a
         * frame without a logic frame keeps the saved one. */
        if (x1_StepDrawTick && !x1_StepDrawRun) {
            QuadwordCopy(&s_inMainCameraPos, &camera->position);
            QuadwordCopy(&s_inMainCameraAng, &camera->rotation);
        }
        s_nMainCameraWarp = 0;
    }
}

void x1_nmlModelSetBackBufferClear(void) {
    INIT_BACK_BUFFER();
}

void x1_nmlModelSetFaceModel(int enabled) {
    if (enabled != 0) {
        x1_s_inLayout.fields.render_status |= NML_RENDER_FACE_MODEL;
    }
}

void x1_nmlModelSetHumanModel(int enabled) {
    if (enabled != 0) {
        x1_s_inLayout.fields.render_status |= NML_RENDER_HUMAN_MODEL;
    }
}

void x1_nmlModelSetMapClip(int enabled) {
    if (enabled != 0) {
        s_nMapClip = 1;
    }
}

void x1_nmlModelSendRenderCancel(void) {}

int x1_nmlModelGetRenderCancel(void) {
    return s_nRenderCancelOld;
}

void x1_nmlModelSendBackBufferSignal(void) {
    s_nUseBackBuffer = 1;
}

int x1_nmlModelIsBackBufferRequest(void) {
    return s_inBackBuffer[NML_BACK_SHOWN];
}

void x1_nmlModelSendPauseSignal(int pause) {
    s_nPause = pause;
}

void x1_nmlModelSendMenuStart(void) {
    s_nMenu = 1;
}

void x1_nmlModelSendMenuEnd(void) {
    s_nMenu = 0;
}

int x1_nmlModelGetMenuStatus(void) {
    return s_nMenu;
}

void x1_nmlModelSendSignalStartBattle(void) {
    s_nFrameLockOff = 1;
}

void x1_nmlModelSendSignalEventFinish(void) {
    s_nFrameLockOff = 1;
}

void x1_nmlModelSendPacketChangeSignal(void) {
    s_nPacketSignal = 0;
    s_inBackBuffer[NML_BACK_SHOWN] = 0;
}

void x1_nmlModelSendSignalMovieStart(void) {
    INIT_BACK_BUFFER();
    INIT_FADE_CONTROL(&s_inFadeIn);
    INIT_FADE_CONTROL(&s_inFadeOut);
    INIT_FADE_CONTROL(&s_inActiveFadeIn);
    INIT_FADE_CONTROL(&s_inActiveFadeOut);
}

void x1_nmlModelSetMpeg2CrossFadeTime(int time) {
    s_inBackBuffer[NML_BACK_MOVIE_CROSS_FADE] = time;
}

static inline void NmlMovieRestoreSavedBuffer(void) {
    x1_nmlModelSetBackBuffer(s_inBackBuffer[NML_BACK_MOVIE_CROSS_FADE], 1, x1_sRender.draw_buffer_base, 1);
    x1_nmlModelSetFadeInCancel(NML_MOVIE_FADE_CANCEL_FRAMES);
}

/* The end of a movie: the last movie picture, which the render state names
 * as its draw page, becomes the back buffer's capture. */
void x1_nmlModelSendSignalMovieFinish(int mode) {
    switch (mode - 1) {
    case 0:
        x1_nmlModelSetBackBufferToBattle(x1_sRender.draw_buffer_base);
        x1_nmlModelSetFadeInCancel(NML_MOVIE_FADE_CANCEL_FRAMES);
        x1_nmlModelSetFadeOutCancel(NML_MOVIE_FADE_CANCEL_FRAMES);
        break;
    case 1:
        x1_nmlModelSetBackBuffer(0x26, 1, x1_sRender.draw_buffer_base, 0);
        x1_nmlModelSetFadeInCancel(NML_MOVIE_FADE_CANCEL_FRAMES);
        break;
    case 4:
        x1_nmlModelSetBackBuffer(0x26, 1, x1_sRender.draw_buffer_base, 0);
        x1_nmlModelSetFadeOutCancel(NML_MOVIE_FADE_CANCEL_FRAMES);
        x1_nmlModelSetFadeInCancel(NML_MOVIE_FADE_CANCEL_FRAMES);
        break;
    case 2:
        x1_nmlModelSetBackBuffer(3, 1, x1_sRender.draw_buffer_base, 0);
        x1_nmlModelSetFadeInCancel(NML_MOVIE_FADE_CANCEL_FRAMES);
        break;
    case 3: NmlMovieRestoreSavedBuffer(); break;
    }
}

int x1_nmlModelSetRenderLevel(int level) {
    int renderLevel = x1_s_inLayout.fields.renderLevel | level;
    x1_s_inLayout.fields.renderLevel = renderLevel;
    return renderLevel;
}

/*
 * The part of the logic frame that the frame being drawn reaches (x1_StepPhase when it is
 * drawn). A loop of whole logic frames draws each one at its end: 1.
 */
static float nmlStepReached(void) {
    float reached = x1_StepPhase;

    if (!(reached > 0.0f && reached < 1.0f)) {
        return 1.0f;
    }
    return reached;
}

/*
 * The level of a fade at frame count `frame` plus `later` frames. A fade counts down, so a
 * picture drawn a part of a logic frame before the logic frame's end shows the count that
 * much higher. With later 0 the arithmetic is the original's.
 */
static int fade_level(const FadeControl *control, int frame, float later) {
    int level;

    /* A fade of 0 frames divides by 0: the console's quotient is the largest float and its
     * conversion to an integer saturates, so the level is clamped to its end below. IEEE gives
     * NaN for 0 / 0, which converts to the smallest integer. */
    if (later == 0.0f) {
        if (control->direction == 0) {
            level = zgs_vec_to_fixed(
                zgs_console_mul(zgs_console_div((float)(frame - 5), (float)control->duration), 128.0f), 0);
        } else {
            level = zgs_vec_to_fixed(zgs_console_mul(zgs_console_div((float)frame, (float)control->duration), 128.0f), 0);
        }
    } else if (control->direction == 0) {
        level = zgs_vec_to_fixed(
            zgs_console_mul(zgs_console_div((float)(frame - 5) + later, (float)control->duration), 128.0f), 0);
    } else {
        level = zgs_vec_to_fixed(zgs_console_mul(zgs_console_div((float)frame + later, (float)control->duration), 128.0f),
                                0);
    }
    if (control->direction == 0) {
        level = NML_FADE_LEVEL_MAX - level;
    }
    if (level < 0) {
        level = 0;
    }
    if (level > NML_FADE_LEVEL_MAX) {
        level = NML_FADE_LEVEL_MAX;
    }
    return level;
}

/*
 * A frame drawn between two logic frames: the fade's counts stay as the logic frame left them,
 * and the sprite that frame drew is drawn again at the level of the moment this frame reaches.
 */
static void fade_render_between(XglPacket *packet, FadeControl *control) {
    unsigned int depthAndFog = control->direction == 0 ? 0x00fffffc : 0x02ffffff;

    if (control->drawn) {
        nml_emit_fade_sprite(packet, control->color, fade_level(control, control->drawnFrame, 1.0f - nmlStepReached()),
                             depthAndFog);
    }
}

/*
 * Advances one fade control by a logic frame and, unless skipRender is set, queues its fade
 * sprite on packet. The frames drawn between two logic frames only draw (fade_render_between).
 */
static void fade_render(XglPacket *packet, FadeControl *control) {
    int mode = control->direction;
    unsigned int zeroModeDepthAndFog = 0x00fffffc;
    unsigned int depthAndFog = 0x02ffffff;
    int frame;

    if (!x1_StepDrawTick || x1_StepDrawRun) {
        fade_render_between(packet, control);
        return;
    }
    control->drawn = 0;
    if (mode == 0) {
        depthAndFog = zeroModeDepthAndFog;
    }
    if (control->startDelay != 0) {
        control->startDelay--;
        return;
    }

    frame = control->frame;
    if (frame >= 0) {
        if (control->dispose != 0) {
            control->frame = 0;
            frame = 0;
        }
        if (frame >= 0) {
            if (control->cancelFrames == 0) {
                /* The picture is drawn where it reaches in the logic frame: at its end, the
                 * original's level. */
                float later = 1.0f - nmlStepReached();

                control->level = fade_level(control, frame, later);
                /* Queue the fade as one sprite over the picture. */
                if (control->skipRender == 0) {
                    nml_emit_fade_sprite(packet, control->color, control->level, depthAndFog);
                    control->drawn = 1;
                    control->drawnFrame = frame;
                    frame = control->frame;
                }
            }
            if (frame >= 0) {
                int nextFrame = frame - 1;

                control->frame = nextFrame;
                if (nextFrame < 0) {
                    if (control->locked != 0) {
                        control->frame = 0;
                    } else {
                        control->skipRender = 0;
                    }
                }
            }
        }
    }
    /* A disposed or cancelled fade returns to its idle state. */
    if (control->dispose != 0 || control->cancelFrames > 0) {
        control->frame = -1;
        control->duration = 1;
        control->skipRender = 0;
        control->dispose = 0;
        control->locked = 0;
    }
}

void x1_nmlFadePacketWrite(XglPacket *packet) {
    fade_render(packet, &s_inActiveFadeIn);
    fade_render(packet, &s_inActiveFadeOut);
    fade_render(packet, &s_inFadeIn);
    fade_render(packet, &s_inFadeOut);
    s_nFadeDoit = 0;
}

/*
 * Starts a fade on control from a float RGB color (scaled to 0-255), a
 * duration, a direction and a start delay, and hooks nmlFadePacketWrite into
 * the render callback.
 */
static void fade_set(FadeControl *control, float *color, int skipRender, int duration, int direction, int mode,
                     int startDelay) {
    float red, green, blue;

    control->frame = duration;
    control->duration = duration;
    __builtin_memcpy(&red, &color[0], sizeof(red));
    control->color[0] = (int)(red * 255.0f);
    __builtin_memcpy(&green, &color[1], sizeof(green));
    control->color[1] = (int)(green * 255.0f);
    __builtin_memcpy(&blue, &color[2], sizeof(blue));
    control->color[2] = (int)(blue * 255.0f);
    control->skipRender = skipRender;
    control->direction = direction;
    control->mode = mode;
    control->startDelay = startDelay;
    control->level = 0;
    control->dispose = 0;
    if (duration < 0) {
        control->frame = -1;
    }
    x1_sRender.fade_callback = x1_nmlFadePacketWrite;
}

void x1_nmlModelSetFadeOutLock(void) {
    s_inFadeOut.locked = 1;
}

void x1_nmlModelSetFadeOutLockOff(void) {
    s_inFadeOut.locked = 0;
}

void x1_nmlModelSetActiveFadeInCancel(int frames) {
    s_inActiveFadeIn.cancelFrames = (frames < 0) ? 0 : frames;
}

void x1_nmlModelSetFadeInCancel(int frames) {
    s_inFadeIn.cancelFrames = (frames < 0) ? 0 : frames;
}

void x1_nmlModelSetActiveFadeOutCancel(int frames) {
    s_inActiveFadeOut.cancelFrames = (frames < 0) ? 0 : frames;
}

void x1_nmlModelSetFadeOutCancel(int frames) {
    s_inFadeOut.cancelFrames = (frames < 0) ? 0 : frames;
}

/* Counts the fades' cancel frames down, once per logic frame. */
void x1_nmlModelFadeDoit(void) {
    if (!x1_StepDrawTick || x1_StepDrawRun) {
        return;
    }
    if (s_inFadeIn.cancelFrames != 0) {
        s_inFadeIn.cancelFrames--;
    }
    if (s_inFadeOut.cancelFrames != 0) {
        s_inFadeOut.cancelFrames--;
    }
    if (s_inActiveFadeIn.cancelFrames != 0) {
        s_inActiveFadeIn.cancelFrames--;
    }
    if (s_inActiveFadeOut.cancelFrames != 0) {
        s_inActiveFadeOut.cancelFrames--;
    }
}

void x1_nmlModelSetFadeDoit(void) {
    s_nFadeDoit = 1;
}

void x1_nmlModelSetFadeOutDispose(void) {
    s_inFadeOut.dispose = 1;
}

void x1_nmlModelSetFadeInDispose(void) {
    s_inFadeIn.dispose = 1;
}

void x1_nmlModelSetFadeOut(int duration, int mode) {
    fade_set(&s_inFadeOut, x1_GameLoopState.fade_out.color, x1_GameLoopState.fade_mode, duration + 2, 0, mode, 0);
}

void x1_nmlModelSetFadeIn(int duration, int mode) {
    float zeroValue;

    fade_set(&s_inFadeIn, x1_GameLoopState.fade_in.color, x1_GameLoopState.previous_fade_mode, duration, 1, mode, 0);
    zeroValue = 0.0f;
    x1_GameLoopState.fade_mode = 0;
    x1_GameLoopState.fade_in.color[2] = zeroValue;
    x1_GameLoopState.fade_in.color[1] = zeroValue;
    x1_GameLoopState.fade_in.color[0] = zeroValue;
    x1_GameLoopState.fade_in.frames = 30.0f;
    x1_GameLoopState.previous_fade_mode = 0;
    x1_GameLoopState.fade_out.color[2] = zeroValue;
    x1_GameLoopState.fade_out.color[1] = zeroValue;
    x1_GameLoopState.fade_out.frames = 30.0f;
    x1_GameLoopState.fade_out.color[0] = zeroValue;
}

/*
 * The kept picture of the back buffer (Stage.setFrameRender): what the flush of the last logic
 * frame drew of it, for the frames drawn before the next one. -1 nothing, 0 the cross-fade of
 * mode 0 at the count sBackDrawnCount, 1 the picture of mode 1.
 */
static int sBackDrawnMode = -1;
static int sBackDrawnCount;

/* The blend of the cross-fade of mode 0 at count `count` plus `later` frames: with later 0 the
 * original's. The cross-fade counts down, so a picture drawn before the end of its logic frame
 * shows more of the kept picture, never more than all of it. */
static float nmlBackBufferBlend(int count, float later) {
    float blend;

    if (later == 0.0f) {
        return zgs_console_div((float)count, (float)s_inBackBuffer[2]);
    }
    blend = zgs_console_div((float)count + later, (float)s_inBackBuffer[2]);
    if (blend > 1.0f) {
        blend = 1.0f;
    }
    return blend;
}

/* The back buffer's draw and counts of a logic frame. */
static void nmlBackBufferTick(void) {
    int back_buffer_mode = s_inBackBuffer[5];

    switch (back_buffer_mode) {
    case 0: {
        float blend = 1.0f;
        if (s_inBackBuffer[8] != 0) {
            blend = nmlBackBufferBlend(s_inBackBuffer[1], 1.0f - nmlStepReached());
        }
        if (s_inBackBuffer[1] > 0) {
            sBackDrawnMode = 0;
            sBackDrawnCount = s_inBackBuffer[1];
            --s_inBackBuffer[1];
            nml_emit_filter_capture_draw(blend);
            s_inBackBuffer[7] = 1;
        }
        break;
    }
    case 1:
        nml_emit_filter_capture_draw(1.0f);
        sBackDrawnMode = 1;
        s_inBackBuffer[7] = back_buffer_mode;
        if (s_inBackBuffer[6] > 0 && --s_inBackBuffer[6] == 0) {
            INIT_BACK_BUFFER();
        }
        if (s_nFrameLockOff != 0) {
            INIT_BACK_BUFFER();
        }
        break;
    }
}

/* A frame drawn between two logic frames: the counts stay, and what the logic frame drew of
 * the kept picture is drawn again at the moment this frame reaches. */
static void nmlBackBufferBetween(void) {
    if (sBackDrawnMode == 0) {
        float blend = 1.0f;

        if (s_inBackBuffer[8] != 0) {
            blend = nmlBackBufferBlend(sBackDrawnCount, 1.0f - nmlStepReached());
        }
        nml_emit_filter_capture_draw(blend);
    } else if (sBackDrawnMode == 1) {
        nml_emit_filter_capture_draw(1.0f);
    }
}

void x1_nmlModelSetFadeInInterrupt(int frames, float red, float green, float blue) {
    s_inFadeIn.level = 0;
    s_inFadeIn.duration = frames;
    s_inFadeIn.frame = frames;
    s_inFadeIn.color[0] = (int)(red * 255.0f);
    s_inFadeIn.color[1] = (int)(green * 255.0f);
    s_inFadeIn.color[2] = (int)(blue * 255.0f);
}

void x1_nmlModelSetActiveFadeOut(int duration, int packedColor, int startDelay) {
    float color[3];
    u32 rgb = packedColor;

    if (s_inActiveFadeOut.frame < 0) {
        color[0] = (float)(rgb & 0xff) * 0.0078125f;
        color[1] = (float)((rgb >> 8) & 0xff) * 0.0078125f;
        color[2] = (float)((rgb >> 16) & 0xff) * 0.0078125f;
        fade_set(&s_inActiveFadeOut, color, 0, duration + 2, 0, 1, startDelay);
    }
}

void x1_nmlModelSetActiveFadeIn(int duration, int packedColor, int startDelay) {
    float color[3];
    u32 rgb = packedColor;

    color[0] = (float)(rgb & 0xff) * 0.0078125f;
    color[1] = (float)((rgb >> 8) & 0xff) * 0.0078125f;
    color[2] = (float)((rgb >> 16) & 0xff) * 0.0078125f;
    fade_set(&s_inActiveFadeIn, color, 0, duration, 1, 1, startDelay);
}

int x1_nmlModelGetFadeLevel(void) {
    int active = 1;

    if (s_inFadeIn.frame < 0) {
        active = 0;
    }
    if (s_inFadeOut.frame >= 0) {
        active = 1;
    }
    if (s_inActiveFadeIn.frame >= 0) {
        active = 1;
    }
    if (s_inActiveFadeOut.frame >= 0) {
        active = 1;
    }
    return active;
}

/*
 * Whether the main camera has jumped in position or in Y angle since the
 * saved main camera state: 2 when it has, 1 when not, 0 without a camera.
 * x1_nmlModelAskNonLinearCamera caches the result in s_nMainCameraWarp once
 * it has been computed. The flush asks it again, without the cache, for the
 * port's count of camera cuts.
 */
static int main_camera_warp(void) {
    StudioCamera *camera;
    Vector4 angleDelta;
    float length;
    float angleY;

    camera = x1_freecam_game_camera(x1_xglStudioSelectGetActiveCamera(0));
    if (camera == 0) {
        return 0;
    }
    length = x1_xglPointLength(&s_inMainCameraPos, &camera->position.vector);
    if (length >= 1.0f) {
        return 2;
    }
    zgs_vec_store(&angleDelta, zgs_vec_sub_xyz(zgs_vec_load(&s_inMainCameraAng), zgs_vec_load(&camera->rotation)));
    angleY = __builtin_fabsf(angleDelta.y);
    if (x1_nonLinearCameraMinAngleY < angleY && angleY < x1_nonLinearCameraMaxAngleY) {
        return 2;
    }
    return 1;
}

int x1_nmlModelAskNonLinearCamera(void) {
    if (s_nMainCameraWarp == 0) {
        s_nMainCameraWarp = main_camera_warp();
    }
    return s_nMainCameraWarp == 2;
}

void x1_nmlModelGetGblPosition(Vector4 *position) {
    QuadwordCopy(position, &s_inGblPos);
    position->w = 1.0f;
}

/* Battle and event-skip configure the same held back buffer: a capture now
 * from the given page (ownerIndex) and a hold of 0x28 frames. */
void x1_nmlModelSetBackBufferToBattle(int ownerIndex) {
    s_inBackBuffer[NML_BACK_HOLD_LEFT] = NML_BACK_BUFFER_TIME;
    s_inBackBuffer[NML_BACK_MODE] = 1;
    s_inBackBuffer[NML_BACK_CAPTURE] = 1;
    s_inBackBuffer[NML_BACK_PAGE] = ownerIndex;
    s_inBackBuffer[NML_BACK_FRAMES_LEFT] = 0;
    s_inBackBuffer[NML_BACK_FADE] = 0;
}

void x1_nmlModelSetBackBufferToEventSkip(int ownerIndex) {
    s_inBackBuffer[NML_BACK_HOLD_LEFT] = NML_BACK_BUFFER_TIME;
    s_inBackBuffer[NML_BACK_MODE] = 1;
    s_inBackBuffer[NML_BACK_CAPTURE] = 1;
    s_inBackBuffer[NML_BACK_PAGE] = ownerIndex;
    s_inBackBuffer[NML_BACK_FRAMES_LEFT] = 0;
    s_inBackBuffer[NML_BACK_FADE] = 0;
}

/* The timed back buffer: modelId is the number of frames to show the
 * capture, duration the frames to wait before it (at least 1), ownerIndex
 * the page to capture or -1, value whether the capture fades out. */
void x1_nmlModelSetBackBuffer(int modelId, int duration, int ownerIndex, int value) {
    s_inBackBuffer[NML_BACK_FRAMES_TOTAL] = modelId;
    s_inBackBuffer[NML_BACK_PAGE] = ownerIndex;
    s_inBackBuffer[NML_BACK_FADE] = value;
    s_inBackBuffer[NML_BACK_DELAY] = duration;
    s_inBackBuffer[NML_BACK_MODE] = 0;
    s_inBackBuffer[NML_BACK_CAPTURE] = 0;
    s_inBackBuffer[NML_BACK_FRAMES_LEFT] = 0;
    if (duration <= 0) {
        s_inBackBuffer[NML_BACK_DELAY] = 1;
    }
}

void x1_nmlModelSetEffectWrite(int enabled) {
    s_nEffectWrite = enabled;
}

void x1_nmlModelUseSubWindow(unsigned int index, int enabled) {
    if (index < NML_WINDOW_COUNT) {
        x1_g_aSubWindow[index] = enabled;
    }
}

void x1_nmlModelSetWindow(u32 window) {
    if (window < NML_WINDOW_COUNT) {
        x1_s_inLayout.fields.window = window;
    }
}

void x1_nmlModelSetSortOffset(float offset) {
    s_fSortOffsetEntry = offset;
}

void x1_nmlModelSetGlobalPointLight(int index, const Vector4 *position, const Vector4 *color) {
    if (index < NML_POINT_LIGHT_MAX) {
        Vector4 *point = &s_inGblPointP[index];

        QuadwordCopy(point, position);
        x1_xglVectorScaleXYZ(&s_inGblPointC[index], color, 128.0f);
        x1_s_inLayout.fields.render_status |= NML_RENDER_GLOBAL_POINT_LIGHT;
    }
}

void x1_nmlModelSetGlobalPointLightCol(int index, const Vector4 *color) {
    if (index < NML_POINT_LIGHT_MAX) {
        x1_xglVectorScaleXYZ(&s_inGblPointC[index], color, 128.0f);
        x1_s_inLayout.fields.render_status |= NML_RENDER_GLOBAL_POINT_LIGHT;
    }
}

void x1_nmlModelSetGlobalPointLightPos(unsigned int index, const Vector4 *position) {
    if (index < NML_POINT_LIGHT_MAX) {
        Vector4 *destination = &s_inGblPointP[index];
        QuadwordCopy(destination, position);
        x1_s_inLayout.fields.render_status |= NML_RENDER_GLOBAL_POINT_LIGHT;
    }
}

void x1_nmlModelSetGlobalPointLightReset(void) {
    x1_s_inLayout.fields.render_status &= ~NML_RENDER_GLOBAL_POINT_LIGHT;
    QuadwordZeroMatrix(s_inGblPointC);
}

/* For the port's debug drawing: global point light index (0 to 2) as the setters above keep it,
 * the colour as given to them (the stored colour is 128 times larger). Returns whether the
 * global point lights are on. Reads only. */
int x1_nmlModelGetGlobalPointLight(unsigned int index, Vector4 *position, Vector4 *color) {
    if (index >= NML_POINT_LIGHT_MAX) {
        return 0;
    }
    *position = s_inGblPointP[index];
    color->x = s_inGblPointC[index].x / 128.0f;
    color->y = s_inGblPointC[index].y / 128.0f;
    color->z = s_inGblPointC[index].z / 128.0f;
    color->w = s_inGblPointC[index].w;
    return (x1_s_inLayout.fields.render_status & NML_RENDER_GLOBAL_POINT_LIGHT) != 0;
}

void x1_nmlModelSetPointLight(unsigned int index, const Vector4 *position, const Vector4 *color) {
    if (index < NML_POINT_LIGHT_MAX) {
        QuadwordCopy(&x1_s_inLayout.fields.pointPosition[index], position);
        x1_xglVectorScaleXYZ(&x1_s_inLayout.fields.pointColor[index], color, 128.0f);
        x1_s_inLayout.fields.render_status |= NML_RENDER_POINT_LIGHT;
    }
}

void x1_nmlModelSetSpecularOff(int disableSpecular) {
    if (disableSpecular != 0) {
        x1_s_inLayout.fields.renderLevel |= NML_LEVEL_NO_SPECULAR;
    }
}

void x1_nmlModelSetShadowMapId(void) {}

void x1_nmlModelSetShadowHeight(float height) {
    x1_s_inLayout.fields.shadowHeight = height;
    x1_s_inLayout.fields.shadowHeightEnabled = 1;
}

void x1_nmlModelSetShadowVec(const Vector4 *shadowVector) {
    QuadwordCopy(&s_inShadowVec, shadowVector);
    s_nShadowVec = 1;
}

void x1_nmlModelSetTexMap(int mode, int size, float weight) {
    LayoutStore *layout = &x1_s_inLayout;
    unsigned int texMapState;

    layout->fields.texMapMode = mode;
    layout->fields.texMapSize = size;
    layout->fields.texMapWeight = weight;

    if (layout->fields.texMapSize < 0) {
        layout->fields.texMapSize = 0;
    }
    if (layout->fields.texMapSize >= 0x81) {
        layout->fields.texMapSize = 0x80;
    }

    texMapState = (unsigned int)layout->fields.texMapMode;
    /* With the render services' own shadows the model casts its shadow from its geometry
     * (x1_nmlModelSetShadowCaster): none of the flattened model, the circle or the projected
     * silhouette is drawn. */
    if (x1_frame_dynamic_shadows()) {
        return;
    }
    if ((texMapState & 0x10001) == 0x10001) {
        layout->fields.render_status |= NML_RENDER_TEXMAP_DROP;
    } else if ((texMapState & 0x20001) == 0x20001) {
        layout->fields.render_status |= NML_RENDER_TEXMAP_CIRCLE;
    } else if ((texMapState & 0x30000) == 0x30000) {
        layout->fields.render_status |= NML_RENDER_TEXMAP_DROP_CIRCLE;
    } else {
        layout->fields.render_status |= NML_RENDER_TEXMAP_TEXTURE;
    }
}

/* The size of the game mode's own shadows, for a caster without a shadow of its own: the party's
 * in the field (16), the principals' in events (45), every unit's in battle (60). */
static int nml_shadow_mode_size(void) {
    switch (x1_GameLoopState.kind) {
    case GAME_MODE_CF_EVENT: return 45;
    case GAME_MODE_BATTLE: return 60;
    default: return 16;
    }
}

void x1_nmlModelSetShadowCaster(int kind, int size) {
    x1_s_inLayout.fields.shadowCaster = 1;
    /* A kind the original does not know draws its circle (x1_ACT_DrawShadow). */
    x1_s_inLayout.fields.shadowCasterKind = kind < 0 || kind > 10 ? 1 : kind;
    x1_s_inLayout.fields.shadowCasterSize = kind == 0 ? nml_shadow_mode_size() : size;
}

/* Stores input in s_inProReal and derives its transform, texture window and clamp words. */
void x1_nmlModelSetProreal(NmlProRealState *input) {
    DoublewordAlignedVector4 transformOrigin;
    Vector4 scale;
    Matrix4 scaledTransform;
    int textureStartX;
    int textureEndX;
    int textureStartY;
    int textureEndY;
    u64 textureXDirection;
    u64 textureYDirection;
    int screenWidth;
    int screenHeight;
    int textureMode;

    screenWidth = 0x400;
    screenHeight = 0x200;
    scale.x = (float)input->fields.unmodeled_108 * 0.015625f * input->fields.unmodeled_120;
    scale.y = (float)input->fields.unmodeled_10c * 0.015625f * input->fields.unmodeled_124;
    transformOrigin = x1_proRealOrigin;
    scale.w = 1.0f;
    scale.z = 1.0f;
    x1_xglMatrixScale(scaledTransform, input->fields.matrix_000, &scale.x);
    x1_xglVectorMulMat(&input->fields.transformOrigin, scaledTransform, &transformOrigin);

    zgs_vec_store(&input->fields.unmodeled_160,
                 zgs_vec_sub_xyz(zgs_vec_load(&input->fields.transformOrigin), zgs_vec_load(&scaledTransform[3])));

    x1_xglMatrixInverse(input->fields.inverseTransform, scaledTransform);
    x1_xglVectorNormal(&input->fields.unmodeled_160, &input->fields.unmodeled_160);

    /* Texture base and format word, chosen by the texture pixel format. */
    textureMode = input->fields.unmodeled_114;
    switch (textureMode) {
    case NML_PROREAL_FORMAT_4BIT: {
        int textureBase = input->fields.unmodeled_116 << 5;
        input->fields.textureWord = (u64)(textureBase | 0x29440000) |
                                    ((u64)(textureBase + input->fields.unmodeled_118) << 37) | 0x2000000640000000ULL;
        break;
    }
    case NML_PROREAL_FORMAT_8BIT: {
        int textureBase = input->fields.unmodeled_116 << 5;
        input->fields.textureWord = (u64)(textureBase | 0x29340000) |
                                    ((u64)(textureBase + input->fields.unmodeled_118) << 37) | 0x2000000640000000ULL;
        break;
    }
    case NML_PROREAL_FORMAT_32BIT:
        screenWidth = 0x200;
        input->fields.textureWord = (u64)(input->fields.unmodeled_116 << 5) | 0x24020000ULL | 0x2000000640000000ULL;
        break;
    }

    /* Texture window: start and end texel per axis, with the direction flags. */
    textureXDirection = input->fields.unmodeled_110 != 0 ? 3 : 2;
    textureYDirection = input->fields.unmodeled_112 != 0 ? 3 : 2;
    textureStartX = input->fields.unmodeled_110 != 0 ? input->fields.unmodeled_108 - 1 : input->fields.unmodeled_100;
    textureEndX = input->fields.unmodeled_110 != 0 ? input->fields.unmodeled_100
                                                   : input->fields.unmodeled_100 + input->fields.unmodeled_108 - 1;
    textureStartY = input->fields.unmodeled_112 != 0 ? input->fields.unmodeled_10c - 1 : input->fields.unmodeled_104;
    textureEndY = input->fields.unmodeled_112 != 0 ? input->fields.unmodeled_104
                                                   : input->fields.unmodeled_104 + input->fields.unmodeled_10c - 1;

    input->fields.clampWord = textureXDirection | (textureYDirection << 2) | ((u64)textureStartX << 4) |
                              ((u64)textureEndX << 14) | ((u64)textureStartY << 24) | ((u64)textureEndY << 34);
    input->fields.textureUScale = (float)input->fields.unmodeled_108 / (float)screenWidth;
    input->fields.textureUOffset =
        (float)input->fields.unmodeled_100 / (float)screenWidth + input->fields.textureUScale * 0.5f;
    input->fields.textureVScale = -(float)input->fields.unmodeled_10c / (float)screenHeight;
    input->fields.textureVOffset =
        (float)input->fields.unmodeled_104 / (float)screenHeight - input->fields.textureVScale * 0.5f;

    QuadwordCopy(&input->fields.unmodeled_0c0[0], &s_inProReal[0].fields.unmodeled_170[0]);
    QuadwordZero(&input->fields.unmodeled_0c0[1]);
    QuadwordZero(&input->fields.unmodeled_0c0[2]);
    QuadwordCopy(&input->fields.unmodeled_0c0[3], &s_inProReal[0].fields.unmodeled_170[1]);
    QuadwordCopy(&input->fields.unmodeled_080[0], &s_inProReal[0].fields.unmodeled_160);
    input->fields.unmodeled_11c = 0;
    x1_s_inLayout.fields.render_status |= NML_RENDER_PROREAL;
    s_inProReal[0] = *input;
}

int x1_nmlModelSetTexProreal(void) {
    int renderStatus = x1_s_inLayout.fields.render_status | NML_RENDER_PROREAL;
    x1_s_inLayout.fields.render_status = renderStatus;
    return renderStatus;
}

int x1_nmlModelSetAxisSymmetry(float symmetry) {
    int flags;

    x1_s_inLayout.fields.axisSymmetry = symmetry * 0.0f;
    flags = x1_s_inLayout.fields.axisSymmetryFlag | 1;
    x1_s_inLayout.fields.axisSymmetryFlag = flags;
    return flags;
}

void x1_nmlModelSetParent(void *parent) {
    s_nParent = parent;
}

void x1_nmlModelSetRenderStatus(int status) {
    if (status == 0x100) {
        x1_s_inLayout.fields.render_status |= 0x100;
    } else if (status == 0x200) {
        x1_s_inLayout.fields.render_status |= 0x200;
    }
}

void x1_nmlModelSetShapeId(int shapeId, float weight) {
    if (s_nShapeNum < NML_SHAPE_MAX) {
        s_aShapeId[s_nShapeNum] = shapeId;
        s_aShapeWeight[s_nShapeNum++] = weight;
    }
}

void x1_nmlModelSetToumeiParts(int partId, float alpha) {
    if (s_nToumeiNum < NML_TOUMEI_MAX) {
        s_aToumeiId[s_nToumeiNum] = partId;
        s_aToumei[s_nToumeiNum++].f = alpha;
    }
}

void x1_nmlModelSetFilter(int filter, float x1_start, float end) {
    x1_s_inLayout.fields.packetFilterFlags = filter;
    if (x1_start < 0.0f) {
        x1_start = 0.0f;
    }
    if (x1_start > 128.0f) {
        x1_start = 128.0f;
    }
    x1_s_inLayout.fields.filterAlpha = x1_start;
    x1_s_inLayout.fields.filterAmplitude = end;
    if ((filter & 2) != 0) {
        s_nUseStealth = 1;
        if (x1_GameLoopState.kind == 2 && x1_SCRIPT_getCfTime() < 2) {
            s_nUseStealth = 0;
        }
    }
}

void x1_nmlModelSetPixelAlpha(int alpha) {
    if (alpha <= 0) {
        alpha = 1;
    }
    if (alpha >= 128) {
        alpha = 127;
    }
    x1_s_inLayout.fields.pixelAlpha = alpha;
}

void x1_nmlModelSetPartsPixelAlpha(int partId, int alpha) {
    if (alpha <= 0) {
        alpha = 1;
    }
    if (alpha >= 128) {
        alpha = 127;
    }
    if (x1_s_inLayout.fields.partPixelAlphaCount < 4) {
        x1_s_inLayout.fields.partPixelAlpha[x1_s_inLayout.fields.partPixelAlphaCount].alpha = alpha;
        x1_s_inLayout.fields.partPixelAlpha[x1_s_inLayout.fields.partPixelAlphaCount].partId = partId;
        ++x1_s_inLayout.fields.partPixelAlphaCount;
    }
}

void x1_nmlModelSetScale(const Vector4 *scale) {
    QuadwordCopy(&s_inScale, scale);
    if (s_inScale.x < s_inScale.y) {
        s_inScale.x = s_inScale.y;
    }
    if (s_inScale.x < s_inScale.z) {
        s_inScale.x = s_inScale.z;
    }
    if (s_inScale.x < 1.0f) {
        s_inScale.x = 1.0f;
    }
    x1_s_inLayout.fields.alphaLimit = s_inScale.x;
}

void x1_nmlModelSetClip(int clip) {
    s_nClip = clip;
}

void x1_nmlModelSetAlpha(u64 alpha) {
    x1_s_inLayout.fields.alpha = alpha;
}

void x1_nmlModelSetStencil(int enabled) {
    if (enabled) {
        x1_s_inLayout.fields.render_status |= NML_RENDER_STENCIL;
    }
}

void x1_nmlModelSetZwrite(int enabled) {
    if (enabled) {
        x1_s_inLayout.fields.render_status |= NML_RENDER_ZWRITE;
    }
}

void x1_nmlModelSetTransparency(float transparency) {
    if (transparency < 0.0f) {
        transparency = 0.0f;
    }
    if (1.0f < transparency) {
        transparency = 1.0f;
    }
    x1_s_inLayout.fields.transparency = transparency;
    x1_s_inLayout.fields.circleShadowScale = transparency;
}

void x1_nmlModelSetReflTransparency(float transparency) {
    if (transparency < 0.0f) {
        transparency = 0.0f;
    }
    if (1.0f < transparency) {
        transparency = 1.0f;
    }
    x1_s_inLayout.fields.reflTransparency = transparency;
}

void x1_nmlModelSetToumei(int enabled) {
    if (enabled) {
        x1_s_inLayout.fields.render_status |= NML_RENDER_TOUMEI;
    }
}

void x1_nmlModelSetLight(Matrix4 *colorMatrix, Matrix4 *normalMatrix) {
    QuadwordCopyMatrix(&x1_s_inLayout.fields.lightColorMatrix, colorMatrix);
    QuadwordCopyMatrix(&x1_s_inLayout.fields.lightNormalMatrix, normalMatrix);
    x1_s_inLayout.fields.render_status |= NML_RENDER_LIGHT;
}

void x1_nmlModelSetTexture(const char *texture) {
    /* Accepts only a pointer to game data (the original: inside the console's
     * memory and aligned to 16 bytes) whose header starts with "XT" and
     * repeats its first byte as the third (texture[2] is compared with
     * texture[0], not with a literal, as the original does). */
    if (!x1_nml_data_pointer_ok(texture) || texture[0] != 'X' || texture[1] != 'T' || texture[2] != texture[0]) {
        return;
    }
    x1_s_inLayout.fields.texture = texture;
}

void x1_nmlModelSetTexfunc(int texfunc) {
    x1_s_inLayout.fields.texfunc = texfunc;
}

/* Stores the current model matrix pointer in the layout store. */
void x1_nmlModelSetMatrix(void *matrix) {
    x1_s_inLayout.fields.currentMatrix = matrix;
}

void x1_nmlModelSetPlace(Matrix4 *place) {
    QuadwordCopyMatrix(&x1_s_inLayout.fields.place, place);
    x1_xglMatrixInverse(x1_s_inLayout.fields.inversePlace, *place);
    x1_s_inLayout.fields.render_status |= NML_RENDER_PLACE;
}

void x1_nmlModelSetTexOffset(const char *name, float offsetU, float offsetV) {
    __builtin_memcpy(s_aTexName, name, sizeof(s_aTexName));
    s_aTexName[31] = 0;
    s_aTexOffset[0] = offsetU;
    s_aTexOffset[1] = offsetV;
}

void x1_nmlModelSetMatOffset(const NmlMaterialName *name, const Vector4 *color) {
    s_aMatName = *name;
    s_aMatName.text[31] = 0;
    QuadwordCopy(&s_inMulColor, color);
}

void x1_nmlModelSetMulColor(const Vector4 *color) {
    QuadwordCopy(&x1_s_inLayout.fields.multiplyColor, color);
}

void x1_nmlModelSetFogCol(const Vector4 *color) {
    QuadwordCopy(&x1_s_inLayout.fields.fogColor, color);
    x1_s_inLayout.fields.render_status |= NML_RENDER_FOG;
}

/* The four fog distances of RgFog.dist (defaults 50, 250, 0, 1). */
static void nmlModelFogPara(Vector4 *fog, float fogNear, float fogFar, float fogMin, float fogMax) {
    float shadeMax;
    float shadeMin;

    shadeMax = (1.0f - fogMax) * 255.0f;
    shadeMin = (1.0f - fogMin) * 255.0f;
    if (shadeMax < 0.0f) {
        shadeMax = 0.0f;
    }
    if (shadeMax > 255.0f) {
        shadeMax = 255.0f;
    }
    if (shadeMin < 0.0f) {
        shadeMin = 0.0f;
    }
    if (shadeMin > 255.0f) {
        shadeMin = 255.0f;
    }
    fog->x = shadeMax;
    fog->y = shadeMin;
    fog->w = zgs_console_div(fogFar * fogNear * (shadeMin - shadeMax), fogFar - fogNear);
    fog->z =
        (zgs_console_div((shadeMax - shadeMin) * (fogFar + fogNear), fogFar - fogNear) + (shadeMax + shadeMin)) * 0.5f;
}

void x1_nmlModelSetFogDist(float fogNear, float fogFar, float fogMin, float fogMax) {
    nmlModelFogPara(&x1_s_inLayout.fields.fogPara, fogNear, fogFar, fogMin, fogMax);
    x1_s_inLayout.fields.render_status |= NML_RENDER_FOG;
}

void x1_nmlModelSetGlobalFogCol(const Vector4 *color) {
    QuadwordCopy(&s_inGblFogCol[0], color);
    x1_s_inLayout.fields.render_status |= NML_RENDER_GLOBAL_FOG;
}

void x1_nmlModelSetGlobalFogDist(float fogNear, float fogFar, float fogMin, float fogMax) {
    nmlModelFogPara(&s_inGblFogPara, fogNear, fogFar, fogMin, fogMax);
    x1_s_inLayout.fields.render_status |= NML_RENDER_GLOBAL_FOG;
}

unsigned int x1_nmlModelGetFogPara(const Vector4 *position) {
    const Vector4 *fog;
    StudioCamera *camera;
    Vector4 projected;
    unsigned int result;

    result = 0xff;
    fog = &s_inGblFogPara;
    if (x1_s_inLayout.fields.render_status & NML_RENDER_FOG) {
        fog = &x1_s_inLayout.fields.fogPara;
    }
    camera = x1_xglStudioSelectGetActiveCamera(x1_s_inLayout.fields.window);
    if (camera != 0) {
        _CurRotTransPersFog(&projected, camera->viewMatrix, position, fog);
        result = (unsigned int)zgs_console_to_uint(projected.w);
    }
    return result;
}

unsigned int x1_nmlModelGetFogParaStudio(const Vector4 *position, int studio) {
    const Vector4 *fog;
    StudioCamera *camera;
    Vector4 projected;
    unsigned int result;

    result = 0xff;
    fog = &s_inGblFogPara;
    if ((x1_s_inLayout.fields.render_status & NML_RENDER_FOG) != 0) {
        fog = &x1_s_inLayout.fields.fogPara;
    }
    camera = x1_xglStudioSelectGetActiveCamera(studio);
    if (camera != 0) {
        _CurRotTransPersFog(&projected, camera->viewMatrix, position, fog);
        result = (unsigned int)zgs_console_to_uint(projected.w);
    }
    return result;
}

int x1_nmlModelSetGlobalFogReset(void) {
    int renderStatus = x1_s_inLayout.fields.render_status & ~NML_RENDER_GLOBAL_FOG;
    x1_s_inLayout.fields.render_status = renderStatus;
    return renderStatus;
}

void x1_nmlModelSetFogCancel(void) {
    int renderStatus = x1_s_inLayout.fields.render_status | NML_RENDER_FOG_CANCEL;
    x1_s_inLayout.fields.render_status = renderStatus;
}

void x1_nmlModelInitPartsVisible(NmlModel *model, int visible) {
    int blockIndex;
    NmlModelBlock *block;

    if (x1_nmlModelLexDataCheck(model) != 0) {
        return;
    }
    for (blockIndex = 0; blockIndex < model->blockCount; blockIndex++) {
        block = nmlModelBlockAt(model, blockIndex);
        if (visible != 0) {
            block->flags = block->flags & ~NML_BLOCK_HIDDEN;
        } else {
            block->flags |= NML_BLOCK_HIDDEN;
        }
    }
}

void x1_nmlModelSetMapEntry(void) {
    x1_s_inLayout.fields.render_status |= NML_RENDER_MAP_ENTRY;
    s_inMapHandle.entry = 1;
}

void x1_nmlModelSetShadowMapEntry(void) {
    x1_s_inLayout.fields.render_status |= NML_RENDER_MAP_ENTRY;
}

/* Records partId in the layout's map shadow part list, which holds eight entries. */
void x1_nmlModelSetMapShadowParts(int partId) {
    if (s_nMapShadowParts < NML_MAP_SHADOW_PARTS_MAX) {
        x1_s_inLayout.fields.mapShadowParts[s_nMapShadowParts++] = partId;
    }
}

/* Notes a part of the map whose transparent blocks are drawn after every
 * alpha group. map is the map's model. */
void x1_nmlModelSetMapLastEntry(void *map, int blockId) {
    if (s_nMapLast < 12) {
        s_pMapLast = map;
        s_aMapLast[s_nMapLast++] = blockId;
    }
}

void x1_nmlModelSetMapLastInit(void) {
    s_nMapLast = 0;
}

/*
 * Shows or hides the blocks of partId. Models without named parts instead
 * record a hidden part in s_aDispVisible.
 */
void x1_nmlModelSetPartsVisible(NmlModel *model, int partId, int visible) {
    int blockIndex;
    NmlModelBlock *block;
    u32 hideBits;
    u32 keepBits;

    if (x1_nmlModelLexDataCheck(model) != 0 || partId >= model->partCount) {
        return;
    }
    if ((nmlModelBlockAt(model, 0)->materialFlags & NML_BLOCK_MATERIAL_NAMED_PARTS) != 0) {
        hideBits = NML_BLOCK_HIDDEN;
        keepBits = 0xffffffffu;
        if (visible != 0) {
            hideBits = 0;
            keepBits = ~NML_BLOCK_HIDDEN;
        }
        for (blockIndex = 0; blockIndex < model->blockCount; blockIndex++) {
            block = nmlModelBlockAt(model, blockIndex);
            if (block->partId == partId) {
                block->flags = (block->flags | hideBits) & keepBits;
            }
        }
    } else if (visible == 0 && s_nDispVisible < 1023) {
        s_aDispVisible[++s_nDispVisible] = (unsigned char)partId;
    }
}

/*
 * Shows or hides the blocks whose name matches name, by prefix, exact or
 * substring comparison as selected by match. Only models whose first block
 * has the named-parts material flag are changed.
 */
void x1_nmlModelSetNameVisible(NmlModel *model, const char *name, int visible, int match) {
    NmlModelBlock *first_block;
    NmlModelBlock *block;
    u32 set_flags;
    u32 keep_flags;
    int block_index;

    if (x1_nmlModelLexDataCheck(model) != 0) {
        return;
    }

    first_block = nmlModelBlockAt(model, 0);
    if (!(first_block->materialFlags & NML_BLOCK_MATERIAL_NAMED_PARTS)) {
        return;
    }

    set_flags = NML_BLOCK_HIDDEN;
    keep_flags = ~0u;
    if (visible) {
        set_flags = 0;
        keep_flags = ~NML_BLOCK_HIDDEN;
    }

    switch (match) {
    case NML_NAME_MATCH_PREFIX:
        for (block_index = 0; block_index < model->blockCount; block_index++) {
            block = nmlModelBlockAt(model, block_index);
            if (memcmp(block->name, name, strlen(name)) == 0) {
                block->flags = (block->flags | set_flags) & keep_flags;
            }
        }
        break;
    case NML_NAME_MATCH_EXACT:
        for (block_index = 0; block_index < model->blockCount; block_index++) {
            block = nmlModelBlockAt(model, block_index);
            if (strcmp(block->name, name) == 0) {
                block->flags = (block->flags | set_flags) & keep_flags;
            }
        }
        break;
    case NML_NAME_MATCH_SUBSTRING:
        for (block_index = 0; block_index < model->blockCount; block_index++) {
            block = nmlModelBlockAt(model, block_index);
            if (strstr(block->name, name) != 0) {
                block->flags = (block->flags | set_flags) & keep_flags;
            }
        }
        break;
    }
}

/* The attribute of a direct data mode: where the flush inserts the record. */
static int direct_attribute(int mode) {
    switch (mode) {
    case 1:
    case 2: return 1;
    case 3:
    case 4: return 2;
    case 5:
    case 6: return 3;
    case 7:
    case 8: return 4;
    case 9:
    case 10: return 5;
    case 11:
    case 12: return 6;
    }
    return 1;
}

/*
 * The port's form of direct data: a function that draws with the frame
 * services, called by the flush where the original sent the data of the same
 * mode. It is queued under the same conditions as the original's
 * nmlModelDirectSend: no packet signal and room in the list.
 */
void x1_nmlModelDirectDraw(int mode, void (*draw)(void *user), void *user) {
    NmlDirectRecord *entry;

    if (s_nPacketSignal != 0 || s_nDirect >= NML_DIRECT_MAX || draw == 0) {
        return;
    }
    entry = &s_aDirect[s_nDirect++];
    entry->data = user;
    entry->draw = draw;
    entry->count = 0;
    entry->attribute = (u16)direct_attribute(mode);
    entry->kind = NML_DIRECT_CALL;
}

/*
 * For a function queued with nmlModelDirectDraw: the state of the first
 * drawing context as the flush has set it at this place of the order. The
 * original's direct data set only the registers it named and drew with the
 * others as they were, the depth buffer mask among them. The caller replaces
 * what its data set. Outside the flush this is the reset state.
 */
void x1_nmlModelDirectState(ZrState *state) {
    if (s_flush.frame == 0) {
        zr_state_default(state);
        return;
    }
    nml_state_of(state, &s_flush.context[0], 1);
}

/*
 * Queues the upload of every rectangle of a texture set. The original queued
 * two records per rectangle: a copied block of six quadwords that set up the
 * transfer (the destination page from the rectangle's third word plus the
 * texture area, the width in units of 64 pixels, the position and the size),
 * under modelId, and a reference to the pixels under nextModelId. The two
 * records are queued here as well, in the same order and with the same
 * attributes. The first names the rectangle's record in the set instead of
 * holding console transfer words. The second points at the pixels without
 * the copy the original made for an odd mode, since nothing reads them.
 */
static void nmlModelDirectXtxSub(const void *data, int modelId, int nextModelId) {
    const NmlDirectXtxBlock *block;
    const NmlDirectXtxEntry *entry;
    int index;

    block = data;
    entry = (const NmlDirectXtxEntry *)((const char *)data + block->entriesOffset);
    for (index = 0; index < block->entryCount; index++) {
        if (s_nPacketSignal == 0 && s_nDirect < NML_DIRECT_MAX) {
            NmlDirectRecord *setup = &s_aDirect[s_nDirect++];

            setup->data = entry;
            setup->draw = 0;
            setup->count = 6;
            setup->attribute = (u16)direct_attribute(modelId);
            setup->kind = NML_DIRECT_UPLOAD_SETUP;
        }
        if (s_nPacketSignal == 0 && s_nDirect < NML_DIRECT_MAX) {
            NmlDirectRecord *pixels = &s_aDirect[s_nDirect++];

            pixels->data = (const char *)data + entry->dataOffset;
            pixels->draw = 0;
            pixels->count = (u16)entry->size;
            pixels->attribute = (u16)direct_attribute(nextModelId);
            pixels->kind = NML_DIRECT_UPLOAD_PIXELS;
        }
        entry++;
    }
}

/*
 * Queues a texture set's uploads when no packet signal is set and data is a
 * texture set. The callers (GameRadarDraw, unit6003_draw) do not inspect a
 * result, so this returns void.
 */
void x1_nmlModelDirectSendXtx(int modelId, void *data) {
    const signed char *bytes = data;

    if (s_nPacketSignal == 0 && x1_nml_data_pointer_ok(data) && bytes[0] == 'X' && bytes[1] == 'T' &&
        bytes[2] == bytes[0]) {
        nmlModelDirectXtxSub(data, modelId, modelId + 1);
    }
}

static void set_group_flags(const LayoutStore *layout, u32 *status);

/* The group flags of a layout's render_status. */
static u32 group_status_of(const LayoutStore *layout) {
    u32 status = 0;

    set_group_flags(layout, &status);
    return status;
}

/* Builds the group flags from render_status and sets s_nUseZwrite when the Z-write bit is set. */
static void set_group_status(LayoutStore *layout, u32 *status) {
    set_group_flags(layout, status);
    if (layout->fields.render_status & NML_RENDER_ZWRITE) {
        s_nUseZwrite = 1;
    }
}

static void set_group_flags(const LayoutStore *layout, u32 *status) {
    *status = 0;
    if (layout->fields.render_status & NML_RENDER_FOG) {
        *status = NML_GROUP_FOG;
    }
    if (layout->fields.render_status & NML_RENDER_STENCIL) {
        *status |= NML_GROUP_STENCIL;
    }
    if (layout->fields.render_status & NML_RENDER_TEXMAP_TEXTURE) {
        *status |= NML_GROUP_TEXTURE;
    }
    if (layout->fields.render_status & NML_RENDER_PROREAL) {
        *status |= NML_GROUP_PROREAL;
    }
    if (layout->fields.render_status & NML_RENDER_MAP_ENTRY) {
        *status |= NML_GROUP_MAP;
    }
    if (layout->fields.render_status & NML_RENDER_TOUMEI) {
        *status |= NML_GROUP_TOUMEI;
    }
    if (layout->fields.render_status & NML_RENDER_CULLED) {
        *status |= NML_GROUP_CULLED;
    }
    if (layout->fields.render_status & NML_RENDER_TEXMAP_DROP) {
        *status |= NML_GROUP_DROP;
    }
    if (layout->fields.render_status & NML_RENDER_TEXMAP_CIRCLE) {
        *status |= NML_GROUP_CIRCLE;
    }
    if (layout->fields.render_status & NML_RENDER_TEXMAP_DROP_CIRCLE) {
        *status |= NML_GROUP_DROP_CIRCLE;
    }
    if (layout->fields.render_status & NML_RENDER_BACK_CLEAR) {
        *status |= NML_GROUP_BACK_CLEAR;
    }
    if (layout->fields.render_status & NML_RENDER_ZWRITE) {
        *status |= NML_GROUP_ZWRITE;
    }
}

/* The sort distance of an alpha group with this position. */
static float alpha_group_sort_distance(const Vector4 *position) {
    StudioCamera *camera = x1_xglStudioSelectGetActiveCamera(x1_s_inLayout.fields.window);
    float distance = 0.0f;
    if (camera != 0) {
        distance = _VectorLengthSQ(&camera->position.vector, position);
    }
    return zgs_console_add(distance, s_fSortOffset);
}

static void AlphaGroupSortEntry(const Vector4 *position) {
    s_aAlphaGroup[s_nAlphaGroup].sortDistance = alpha_group_sort_distance(position);
    s_aAlphaGroup[s_nAlphaGroup].sortPosition = *position;
    s_aAlphaGroup[s_nAlphaGroup].sortOffset = s_fSortOffset;
}

/* Moves the saved last-entry blocks into the alpha block pool, one alpha group per block while the group limit allows.
 * A block the view rule left out becomes a group of its own among the groups of left-out blocks. */
static void AlphaGroupLastEntry(void) {
    int index;

    s_nAlphaGroupSorted = s_nAlphaGroup;
    s_nOutAlphaGroupSorted = s_nOutAlphaGroup;
    for (index = 0; index < s_nBlocksAlphaLast; ++index) {
        LayoutStore *modelLayout = s_apModelLayout[s_aBlockLayoutLast[index]];
        NmlBlockGroup *group;
        int slot;

        if (s_aBlockCullLast[index] & ZR_CULL_REASONS) {
            if (s_nOutBlocks + s_nOutBlocksAlpha >= NML_BLOCK_OUT_ROOM || s_nOutAlphaGroup >= NML_OUT_GROUP_MAX) {
                continue;
            }
            slot = NML_BLOCK_OUT_LAST - s_nOutBlocksAlpha++;
            group = &s_aOutAlphaGroup[s_nOutAlphaGroup++];
            group->gameBlockCount = 0;
            group->flags = group_status_of(modelLayout);
        } else {
            if (!(s_nGameBlocksAlpha + s_nGameBlocks < NML_BLOCK_POOL_LAST && s_nAlphaGroup < NML_GROUP_LIMIT)) {
                continue;
            }
            slot = NML_BLOCK_MAIN_LAST - s_nBlocksAlpha;
            group = &s_aAlphaGroup[s_nAlphaGroup];
            s_nBlocksAlpha++;
            s_nGameBlocksAlpha++;
            group->gameBlockCount = 1;
            /* The original left the owner of the group as the slot's last
             * user had set it. The flush reads the block's own layout. */
            set_group_status(modelLayout, &group->flags);
            ++s_nAlphaGroup;
        }
        s_apBlock[slot] = s_apBlockLast[index];
        s_aBlockIndex[slot] = s_aBlockIndexLast[index];
        s_aBlockLayout[slot] = s_aBlockLayoutLast[index];
        s_aBlockCull[slot] = s_aBlockCullLast[index];
        s_aBlockSphere[slot] = s_aBlockSphereLast[index];
        group->firstBlock = (short)slot;
        group->blockCount = 1;
        group->sortDistance = 0.0f;
        group->owner.layout = modelLayout;
    }
}

/*
 * Sorts alpha groups by descending sortDistance, far to near, preserving entry order
 * for equal distances using the console's total float ordering (zgs_console_le).
 * Uses a stable insertion + bottom-up merge sort over a static scratch buffer for
 * guaranteed O(N log N) time instead of the original's O(N^2) bubble sort.
 */
static void alpha_group_insertion_sort(NmlBlockGroup *groups, int lo, int hi) {
    int i;

    for (i = lo + 1; i < hi; i++) {
        NmlBlockGroup key = groups[i];
        int j = i;

        while (j > lo && !zgs_console_le(key.sortDistance, groups[j - 1].sortDistance)) {
            groups[j] = groups[j - 1];
            j--;
        }
        groups[j] = key;
    }
}

static void alpha_group_sort(NmlBlockGroup *groups, int count) {
    enum { RUN_SIZE = 16 };
    static NmlBlockGroup scratch[NML_OUT_GROUP_MAX];
    NmlBlockGroup *src;
    NmlBlockGroup *dst;
    int width;
    int lo;

    _Static_assert(NML_OUT_GROUP_MAX >= NML_GROUP_MAX, "scratch buffer must hold s_aAlphaGroup and s_aOutAlphaGroup");

    if (count < 2) {
        return;
    }
    if (count <= RUN_SIZE || count > NML_OUT_GROUP_MAX) {
        alpha_group_insertion_sort(groups, 0, count);
        return;
    }
    for (lo = 0; lo < count; lo += RUN_SIZE) {
        int hi = lo + RUN_SIZE;

        if (hi > count) {
            hi = count;
        }
        alpha_group_insertion_sort(groups, lo, hi);
    }
    src = groups;
    dst = scratch;
    for (width = RUN_SIZE; width < count; width *= 2) {
        for (lo = 0; lo < count; lo += width * 2) {
            int mid = lo + width;
            int hi = mid + width;

            if (mid >= count) {
                memcpy(dst + lo, src + lo, (size_t)(count - lo) * sizeof(NmlBlockGroup));
                continue;
            }
            if (hi > count) {
                hi = count;
            }
            if (zgs_console_le(src[mid].sortDistance, src[mid - 1].sortDistance)) {
                memcpy(dst + lo, src + lo, (size_t)(hi - lo) * sizeof(NmlBlockGroup));
                continue;
            }
            {
                int a = lo;
                int b = mid;
                int out = lo;

                while (a < mid && b < hi) {
                    if (zgs_console_le(src[b].sortDistance, src[a].sortDistance)) {
                        dst[out++] = src[a++];
                    } else {
                        dst[out++] = src[b++];
                    }
                }
                while (a < mid) {
                    dst[out++] = src[a++];
                }
                while (b < hi) {
                    dst[out++] = src[b++];
                }
            }
        }
        {
            NmlBlockGroup *tmp = src;

            src = dst;
            dst = tmp;
        }
    }
    if (src != groups) {
        memcpy(groups, src, (size_t)count * sizeof(NmlBlockGroup));
    }
}

/* The alpha groups, and apart from them the groups of left-out blocks for the other views. */
static void AlphaGroupSort(void) {
    alpha_group_sort(s_aAlphaGroup, s_nAlphaGroup);
    alpha_group_sort(s_aOutAlphaGroup, s_nOutAlphaGroup);
}

static int is_shadow_map_parts(const LayoutStore *layout, int partId) {
    int found = 0;
    int count = layout->fields.mapShadowPartCount;
    if (count != 0) {
        int index;
        for (index = 0; index < count; ++index) {
            if (layout->fields.mapShadowParts[index] == partId) {
                found = 1;
                break;
            }
        }
    }
    return found;
}

static int is_parts_transparency(const NmlModelBlock *block) {
    int index;
    int found = 0;
    for (index = 0; index < s_nToumeiNum; ++index) {
        if (s_aToumeiId[index] == block->partId) {
            found = 1;
            break;
        }
    }
    return found;
}

static int is_block_last_entry(const NmlModelBlock *block) {
    int index;
    int found = 0;
    for (index = 0; index < s_nMapLast; ++index) {
        if (block->partId == s_aMapLast[index]) {
            found = 1;
            break;
        }
    }
    return found;
}

NmlParentBuffer *x1_parent_buf_entry(LayoutStore *inLayout) {
    NmlParentBuffer *entry = 0;

    (void)inLayout;
    if (s_nParentBuf < NML_PARENT_BUF_MAX) {
        entry = &s_aParentBuf[s_nParentBuf];
        entry->layout = 0;
        entry->nonAlphaCount = 0;
        entry->alphaCount = 0;
        s_nParentBuf++;
    }
    return entry;
}

static NmlParentBuf *parent_buf_search(const NmlModel *parent) {
    NmlParentBuf *found;
    int i;

    found = 0;
    for (i = s_nParentBuf - 1; i >= 0; i--) {
        NmlParentBuf *record = &s_aParentBuf[i];

        if (record->layout != 0 && record->layout->fields.model == parent && parent != 0) {
            found = record;
            break;
        }
    }
    return found;
}

static void set_circle_shadow_ratio(int scale) {
    float ratio = (float)scale * 0.0625f;
    int i;

    for (i = 0; i < 16; i++) {
        int index = (i < 8) ? i : i + 8;

        circleShadowRatioTable[index] = (int)(128.0f - (float)i * ratio) << 24;
    }
}

/*
 * Returns 0 for a usable model: a pointer to game data (the original: inside
 * the console's memory and aligned to 16 bytes) that starts with "lex" and
 * has at least one block. When the header's flag at +0x3f is set and the
 * model has no embedded texture set, the string "MagicCarpetCome" must follow
 * the last block's data (behind the block sphere table when the model has
 * one). Returns 1 otherwise.
 */
int x1_nmlModelLexDataCheck(NmlModel *model) {
    int result = 1;
    const unsigned char *bytes = (const unsigned char *)model;

    if (x1_nml_data_pointer_ok(model) && bytes[0] == 'l' && bytes[1] == 'e' && bytes[2] == 'x') {
        int accepted = model->unclassified_3f == 0 || model->textureSetOffset != 0;

        if (!accepted) {
            const NmlModelBlock *lastBlock = nmlModelBlockAt(model, model->blockCount - 1);
            const char *name = (const char *)lastBlock + lastBlock->dataOffset;

            name += model->unclassified_a0 != 0 ? model->blockCount << 4 : 0;
            accepted = strstr(name + lastBlock->dataSize, x1_magicCarpetComeName) != 0;
        }
        if (accepted && model->blockCount > 0) {
            result = 0;
        }
    }
    return result;
}

/*
 * Per-frame block update: advances each block's translation by its step,
 * wrapping at 0.5 (x) and 1.0 (y), applies the multiply color and collects the
 * shape blocks.
 */
static void nmlModelLexBlockDoit(NmlModel *model) {
    int blockIndex;

    blockIndex = 0;
    if (model->blockCount > 0) {
        do {
            NmlModelBlock *block;
            block = nmlModelBlockAt(model, blockIndex);

            if (s_nPause == 0 && (block->translationStepX != 0.0f || block->translationStepY != 0.0f)) {
                float wrapX = 0.5f;
                float wrapY = 1.0f;
                /* The steps are per logic frame: a drawn frame scrolls by its share of one. */
                float scrollDt = x1_StepFrameDt;

                /* In a drawable pass loop the pass sets x1_StepFrameDt to 1.0 for logic; scroll
                 * by the rendered frame's full length (including pieces[0].dt on two-piece tick
                 * frames). */
                if (!x1_StepDrawRun && x1_StepDrawDt > 0.0f) {
                    scrollDt = x1_StepDrawDt;
                } else if (!x1_StepDrawRun && x1_StepDrawReached < 1.0f && scrollDt == 1.0f) {
                    scrollDt = x1_StepDrawReached;
                }
                block->translationX += block->translationStepX * scrollDt;
                block->translationY += block->translationStepY * scrollDt;

                if (block->translationX >= wrapX) {
                    block->translationX -= wrapX;
                } else if (block->translationX <= -wrapX) {
                    block->translationX += wrapX;
                }
                if (block->translationY >= wrapY) {
                    block->translationY -= wrapY;
                } else if (block->translationY <= -wrapY) {
                    block->translationY += wrapY;
                }
            }

            /* A non-empty material name selects one material's multiply color; otherwise the layout color applies. */
            if (s_aMatName.text[0] != '\0') {
                if (strcmp(s_aMatName.text, block->materialName) == 0) {
                    QuadwordCopy(&block->multiplyColor, &s_inMulColor);
                }
            } else {
                QuadwordCopy(&block->multiplyColor, &x1_s_inLayout.fields.multiplyColor);
            }

            /* Shape blocks (shapeFlags 2 or 3) whose part ID is not listed yet get a weight entry. */
            if ((u32)(block->shapeFlags - 2) < 2) {
                int partId = block->partId;
                int index;
                int divisor;
                float phase;
                float later = s_nPause == 0 ? 1.0f - nmlStepReached() : 0.0f;

                for (index = 0; index < s_nShapeNum; ++index) {
                    if (s_aShapeId[index] == partId) {
                        partId = -1;
                        break;
                    }
                }

                if (partId >= 0 && s_nShapeNum < NML_SHAPE_MAX) {
                    divisor = s_aShapeMathPara[(int)block->shapeMathParameter];
                    phase = (float)(s_nCount & (divisor - 1));
                    /* The count is one of logic frames: a picture short of the end of one shows the
                     * phase a part earlier, wrapping at the divisor. */
                    if (later != 0.0f) {
                        phase -= later;
                        if (phase < 0.0f) {
                            phase += (float)divisor;
                        }
                    }
                    switch (block->shapeMode) {
                    case 0: {
                        int halfDivisor = divisor >> 1;
                        float *weightEntry;

                        s_aShapeId[s_nShapeNum] = partId;
                        weightEntry = &s_aShapeWeight[s_nShapeNum];
                        *weightEntry = zgs_console_div(phase >= (float)halfDivisor ? (float)divisor - phase : phase,
                                                       (float)halfDivisor) *
                                       (float)block->shapeWeight;
                        break;
                    }
                    case 1: {
                        float phaseFraction = zgs_console_div(phase, (float)divisor);

                        s_aShapeId[s_nShapeNum] = partId;
                        s_aShapeWeight[s_nShapeNum] = phaseFraction * (float)block->shapeWeight;
                        break;
                    }
                    }
                    if ((float)block->shapeWeight <= s_aShapeWeight[s_nShapeNum]) {
                        s_aShapeWeight[s_nShapeNum] = (float)block->shapeWeight - x1_shapeWeightEpsilon;
                    }
                    ++s_nShapeNum;
                }
            }
        } while (++blockIndex < model->blockCount);
    }
}

/*
 * Projects the centre sample with the camera and computes the stealth depth,
 * fills the stealth entries, then sorts them with bubble passes by sort class
 * and endpoint depth.
 */
static void nmlModelStealthEntry(NmlModel *model, StudioCamera *camera) {
    const Vector4 *samplePosition;
    NmlProjectedPoint projected;
    f32 depth;
    int index;
    int swapped;

    samplePosition = &x1_s_inLayout.fields.center.v;
    _CurRotTransPersClip(projected, camera, samplePosition);
    depth = zgs_console_div((float)projected[2] * x1_stealthDepthScale, tanf(camera->fov * 0.5f));

    if (model->sampleCount != 0) {
        LayoutStore *const layout = &x1_s_inLayout;
        for (index = 0; index < 10; ++index) {
            x1_nmlFilterStealthMake(index, camera, layout, depth);
            ++layout->fields.stealthEntryCount;
        }
        {
            float sortThreshold = x1_stealthSortThreshold;
            float distanceTolerance = x1_stealthDistanceTolerance;
            swapped = 1;
            while (swapped != 0) {
                swapped = 0;
                for (index = 1; index <= 9; ++index) {
                    struct NmlStealthGeometry *left = layout->fields.stealthParts[index - 1];
                    struct NmlStealthGeometry *right = layout->fields.stealthParts[index];

                    /* Parts exist once the filter file has made them. */
                    if (left == 0 || right == 0) {
                        continue;
                    }
                    if (sortThreshold < left->sortClass) {
                        if (left->endpoints[0].w + distanceTolerance < right->endpoints[0].w) {
                            layout->fields.stealthParts[index - 1] = right;
                            swapped = 1;
                            layout->fields.stealthParts[index] = left;
                        }
                    }
                }
            }
        }
    } else {
        x1_nmlFilterStealthMake(0, camera, &x1_s_inLayout, depth);
        ++x1_s_inLayout.fields.stealthEntryCount;
    }
}

/*
 * Computes the sampled centre and current position of one model. Models with
 * samples are weighted by their blend matrices; the others are offset by their
 * entry translation.
 */
static void nmlModelCalcSample(NmlModel *model, NmlParentBuf *parent) {
    unsigned char *modelBytes = (unsigned char *)model;
    Vector4 *weightedPosition;
    Vector4 *currentPosition;

    if (model->sampleCount != 0) {
        weightedPosition = &x1_s_inLayout.fields.center.v;
        _WeightToGlobalVec(weightedPosition, (float (*)[4])(modelBytes + model->skinMatrixOffset),
                           (float (*)[4])(modelBytes + model->jointMatrixOffset));
        if ((x1_s_inLayout.fields.axisSymmetryFlag & 1) != 0) {
            x1_s_inLayout.fields.center.v.y = x1_s_inLayout.fields.axisSymmetry - x1_s_inLayout.fields.center.v.y;
        }
        currentPosition = &x1_s_inLayout.fields.currentPosition;
        QuadwordCopy(currentPosition, weightedPosition);
        if (parent != 0) {
            Vector4 *parentPosition = &parent->layout->fields.currentPosition;
            QuadwordCopy(currentPosition, parentPosition);
        }
    } else {
        zgs_vec_store(&x1_s_inLayout.fields.center,
                     zgs_vec_add_xyz(zgs_vec_load(&x1_s_inLayout.fields.center), zgs_vec_load(&model->entryTranslation)));
    }

    _CurApplyMatrix(&x1_s_inLayout.fields.center.v, x1_s_inLayout.fields.place, &x1_s_inLayout.fields.center.v);
    x1_s_inLayout.fields.center.v.w = model->entryTranslation.w;
    x1_s_inLayout.fields.circleScale = model->entryTranslation.w;
    if (parent != 0) {
        NmlModel *parentModel = parent->layout->fields.model;
        x1_s_inLayout.fields.circleScale = parentModel->entryTranslation.w;
    }

    if (strstr((char *)modelBytes + 0x11, "boss_030") != 0 && model->sampleCount >= 30) {
        Vector4 sample;
        int sampleOffset = 0x7C0;

        _WeightToGlobalVec(&sample, (float (*)[4])(modelBytes + model->skinMatrixOffset + sampleOffset),
                           (float (*)[4])(modelBytes + model->jointMatrixOffset + sampleOffset));
        _CurApplyMatrix(&sample, x1_s_inLayout.fields.place, &sample);
        if (sample.y < 0.0f) {
            x1_s_inLayout.fields.circleScale = model->entryTranslation.w * 0.25f;
        }
    }

    if (x1_s_inLayout.fields.center.v.w < x1_calcSampleThreshold) {
        x1_s_inLayout.fields.center.v.w = 1.0f;
    }
    {
        float length = __builtin_sqrtf(x1_s_inLayout.fields.place[0][0] * x1_s_inLayout.fields.place[0][0] +
                                       x1_s_inLayout.fields.place[0][1] * x1_s_inLayout.fields.place[0][1] +
                                       x1_s_inLayout.fields.place[0][2] * x1_s_inLayout.fields.place[0][2]);

        if (length < 1.0f) {
            length = 1.0f;
        }
        x1_s_inLayout.fields.center.v.w = x1_s_inLayout.fields.center.v.w * (x1_s_inLayout.fields.alphaLimit * length);
    }
}

/* Culls the model against the active sub-windows; sets NML_RENDER_CULLED when every active window rejects it. */
static int nmlModelCalcEntryClip(NmlModel *model, StudioCamera *camera) {
    Vector4 clip;
    int anySubwindow;
    int index;

    if (nml_clip_on()) {
        QuadwordCopy(&clip, &x1_s_inLayout.fields.center);
        clip.w *= x1_entryClipWidthScale;

        if (model->sampleCount != 0) {
            anySubwindow = 0;
            for (index = 1; index < 4; ++index) {
                if (x1_g_aSubWindow[index] != 0) {
                    anySubwindow = 1;
                }
            }
            if (anySubwindow) {
                int passed = 0;
                int active = 0;
                for (index = 0; index < 4; ++index) {
                    if (x1_g_aSubWindow[index] != 0) {
                        int result = x1_nmlModelCalcClipStudio(&clip, index);
                        ++active;
                        x1_s_inLayout.fields.viewportFlags[index] = result;
                        passed += result;
                    }
                }
                if (passed == active) {
                    x1_s_inLayout.fields.render_status |= NML_RENDER_CULLED;
                    s_nCulledModels++;
                }
            } else if (x1_nmlModelCalcClipStudio(&clip, 0) != 0) {
                x1_s_inLayout.fields.viewportFlags[0] = 1;
                x1_s_inLayout.fields.render_status |= NML_RENDER_CULLED;
                s_nCulledModels++;
            }
        }
    }
    return 0;
}

/* Returns the depth of position seen through the camera of studio, scaled by scale and the camera's field of view. */
static float deapth_for_studio(int studio, Vector4 *position, float scale) {
    StudioCamera *camera;
    NmlProjectedPoint projected;
    float depth;
    float factor;

    depth = 0.0f;
    factor = scale;
    camera = x1_xglStudioSelectGetActiveCamera(studio);
    if (camera == 0) {
        return depth;
    }
    _CurRotTransPersClip(projected, camera, position);
    depth = zgs_console_div((float)projected[2] * factor, tanf(camera->fov * 0.5f));
    return depth;
}

/*
 * Derives the specular and sub-window weights from the depth of the model
 * centre through the camera. The parent's depth scale is used when
 * useParentDepth is set, or when the model is not a face and has a parent.
 */
static void nmlModelCalcSpecularClip(NmlModel *model, int useParentDepth) {
    f32 distanceScale = x1_s_inLayout.fields.center.v.w;
    f32 depth;
    f32 subwindowEnd;
    f32 subwindowRange;
    int flags;
    int index;

    if (strstr((char *)model + 0x10, x1_faceNameSuffix) == 0 && s_nParent != 0) {
        NmlModel *parent = (NmlModel *)s_nParent;
        distanceScale = parent->entryTranslation.w;
    }
    if (useParentDepth != 0) {
        NmlModel *parent = (NmlModel *)s_nParent;
        distanceScale = parent->entryTranslation.w;
    }

    depth = deapth_for_studio(x1_s_inLayout.fields.window, &x1_s_inLayout.fields.center.v, distanceScale);
    flags = x1_s_inLayout.fields.renderLevel;
    if ((flags & 2) == 0) {
        if ((flags & 0x20) == 0) {
            if (__builtin_fabsf(depth) < 62582.0f) {
                x1_s_inLayout.fields.renderLevel = flags | 2;
            } else if (__builtin_fabsf(depth) <= 147523.0f) {
                x1_s_inLayout.fields.defaultBlockAlpha =
                    (x1_s_inLayout.fields.defaultBlockAlpha * (__builtin_fabsf(depth) - 62582.0f)) / 84941.0f;
            }
            if (model->entryTranslation.w > 10.0f) {
                x1_s_inLayout.fields.defaultBlockAlpha = 1.0f;
                x1_s_inLayout.fields.renderLevel &= ~2;
            }
        }
        if (__builtin_fabsf(depth) < 10000.0f) {
            x1_s_inLayout.fields.textureTransparency = 0.0f;
        } else if (__builtin_fabsf(depth) <= 20000.0f) {
            x1_s_inLayout.fields.textureTransparency =
                (x1_s_inLayout.fields.textureTransparency * (__builtin_fabsf(depth) - 10000.0f)) / 10000.0f;
        }
        if (x1_s_inLayout.fields.reflTransparency <= 0.0f) {
            x1_s_inLayout.fields.renderLevel |= 0x10;
        }
        flags = x1_s_inLayout.fields.renderLevel;
        if ((flags & 0x10) != 0) {
            x1_s_inLayout.fields.reflTransparency = 0.0f;
        }
        if ((flags & 0x102) != 0) {
            x1_s_inLayout.fields.defaultBlockAlpha = 0.0f;
            x1_s_inLayout.fields.renderLevel = flags | 2;
        }

        x1_s_inLayout.fields.viewportAlpha[x1_s_inLayout.fields.window] = x1_s_inLayout.fields.defaultBlockAlpha;
        subwindowEnd = 147523.0f;
        subwindowRange = 84941.0f;
        for (index = 0; index < 4; ++index) {
            if (x1_s_inLayout.fields.window != index && x1_g_aSubWindow[index] != 0) {
                f32 subwindowAbsoluteDepth;
                depth = deapth_for_studio(index, &x1_s_inLayout.fields.center.v, distanceScale);
                subwindowAbsoluteDepth = __builtin_fabsf(depth);

                if (subwindowAbsoluteDepth < 62582.0f) {
                    x1_s_inLayout.fields.viewportAlpha[index] = 0.0f;
                } else if (subwindowAbsoluteDepth <= subwindowEnd) {
                    x1_s_inLayout.fields.viewportAlpha[index] =
                        zgs_console_div(x1_s_inLayout.fields.viewportAlpha[index] * (subwindowAbsoluteDepth - 62582.0f),
                                        subwindowRange);
                }
            }
        }
    } else {
        x1_s_inLayout.fields.viewportAlpha[0] = 0.0f;
        x1_s_inLayout.fields.viewportAlpha[1] = 0.0f;
        x1_s_inLayout.fields.viewportAlpha[2] = 0.0f;
        x1_s_inLayout.fields.viewportAlpha[3] = 0.0f;
        x1_s_inLayout.fields.defaultBlockAlpha = 0.0f;
    }
    /* Face and human models get flag 0x800 when they are near the camera. */
    if ((x1_s_inLayout.fields.render_status & (NML_RENDER_FACE_MODEL | NML_RENDER_HUMAN_MODEL)) != 0) {
        float clipDistance = __builtin_fabsf(depth);
        float clipLimit = 32582.0f;
        if (clipDistance < clipLimit) {
            x1_s_inLayout.fields.renderLevel |= 0x800;
        }
    }
}

/*
 * Builds the drop-shadow matrix and its offsets from the shadow vector when one
 * is set, otherwise from layout slots 0x40 and 0x60.
 */
static void nmlModelCalcDropShadow(NmlModel *model) {
    x1_xglMatrixUnit(x1_s_inLayout.fields.projectionMatrix);

    {
        Vector4 shadow;

        shadow.x = x1_s_inLayout.fields.lightNormalMatrix[0][0];
        shadow.y = 1.5f;
        shadow.z = x1_s_inLayout.fields.lightNormalMatrix[2][0];

        if (s_nShadowVec != 0) {
            shadow.x = s_inShadowVec.x;
            shadow.z = s_inShadowVec.z;
        }

        if (shadow.y != 0.0f) {
            x1_s_inLayout.fields.projectionMatrix[1][0] = -shadow.x / shadow.y;
            x1_s_inLayout.fields.projectionMatrix[1][2] = -shadow.z / shadow.y;
        } else {
            x1_s_inLayout.fields.projectionMatrix[1][0] = 0.0f;
            x1_s_inLayout.fields.projectionMatrix[1][2] = 0.0f;
        }

        x1_s_inLayout.fields.projectionMatrix[1][1] = 0.0f;
        x1_s_inLayout.fields.projectionMatrix[3][1] = x1_s_inLayout.fields.place[3][1] + 0.005f;
        x1_s_inLayout.fields.projectionMatrix[3][0] =
            -x1_s_inLayout.fields.place[3][1] * x1_s_inLayout.fields.projectionMatrix[1][0];
        x1_s_inLayout.fields.projectionMatrix[3][2] =
            -x1_s_inLayout.fields.place[3][1] * x1_s_inLayout.fields.projectionMatrix[1][2];

        if (x1_s_inLayout.fields.shadowHeightEnabled != 0) {
            x1_s_inLayout.fields.projectionMatrix[3][1] = x1_s_inLayout.fields.shadowHeight + 0.005f;
            x1_s_inLayout.fields.projectionMatrix[3][0] =
                -x1_s_inLayout.fields.shadowHeight * x1_s_inLayout.fields.projectionMatrix[1][0];
            x1_s_inLayout.fields.projectionMatrix[3][2] =
                -x1_s_inLayout.fields.shadowHeight * x1_s_inLayout.fields.projectionMatrix[1][2];
        }
    }
}

/*
 * Sets up the circle projection: builds the camera matrix stack for the
 * projected circle, fills s_inProReal and hands it to nmlModelSetProreal.
 */
static void nmlModelCalcEntryProjectCircle(NmlModel *model) {
    Vector3 projectionAngles;
    Matrix savedMatrix;
    DoublewordAlignedVector4 screenScaleStorage = x1_circleScaleVector;
    DoublewordAlignedVector4 screenCenter = x1_circleCenterVector;
    DoublewordAlignedVector4 screenOffsetStorage = x1_circleOffsetVector;
    Vector4 cameraTranslation;
    Vector4 normal;
    float scale;
    float inverseScale;
    float modelScale;
    float offset;
    float value;
    float one;

    s_inProReal[0].fields.unmodeled_190[0].q = x1_s_inLayout.fields.center.q;
    inverseScale = 0.9f;
    modelScale = model->entryTranslation.w * inverseScale;
    scale = 1.0f;
    one = 1.0f;
    scale = zgs_console_div(scale, modelScale);

    screenScaleStorage.x *= scale;
    screenScaleStorage.y *= scale;
    projectionAngles.x = 1.5707964f;
    cameraTranslation.x = 0.0f;
    cameraTranslation.y = one;
    cameraTranslation.z = 0.0f;
    cameraTranslation.w = one;
    projectionAngles.z = 0.0f;
    projectionAngles.y = 0.0f;
    zgs_vec_store(&cameraTranslation, zgs_vec_add_xyz(zgs_vec_load(&cameraTranslation),
                                                    zgs_vec_load(&s_inProReal[0].fields.unmodeled_190[0].v)));

    x1_xglMatrixStackUnit();
    x1_xglMatrixStackTrans(&cameraTranslation.x);
    x1_xglMatrixStackRotY(projectionAngles.y);
    x1_xglMatrixStackRotX(projectionAngles.x);
    x1_xglMatrixStackSave(s_inProReal[0].fields.matrix_000);
    x1_xglMatrixStackInverse();
    x1_xglMatrixStackSave((float (*)[4])savedMatrix.elements);
    x1_xglMatrixStackUnit();

    screenOffsetStorage.x -= ((float)x1_sRender.reso.frame_width - screenCenter.x) * 0.5f;
    screenOffsetStorage.y -= ((float)x1_sRender.reso.frame_height - screenCenter.y) * 0.5f;
    x1_xglMatrixStackTrans(&screenOffsetStorage.x);
    x1_xglMatrixStackScale(&screenScaleStorage.x);
    x1_xglMatrixStackMul(savedMatrix.rows);
    x1_xglMatrixStackSave(x1_s_inLayout.fields.projectionMatrix);

    /* Fills the ProReal state; its size fields are 0x40 by 0x40. */
    s_inProReal[0].unmodeled_1c8 = 0x89;
    s_inProReal[0].unmodeled_1d0 = 0x3200000062LL;
    s_inProReal[0].fields.unmodeled_100 = 0;
    s_inProReal[0].fields.unmodeled_104 = 0;
    s_inProReal[0].fields.unmodeled_108 = 0x40;
    s_inProReal[0].fields.unmodeled_10c = 0x40;
    s_inProReal[0].fields.unmodeled_116 = x1_sRender.texture_buffer_base;
    s_inProReal[0].fields.unmodeled_118 = 0x80;
    s_inProReal[0].fields.unmodeled_114 = 0x13;
    s_inProReal[0].fields.unmodeled_110 = 0;
    s_inProReal[0].fields.unmodeled_112 = 0;
    s_inProReal[0].fields.unmodeled_120 = zgs_console_div(64.0f, scale * 64.0f);
    s_inProReal[0].fields.unmodeled_124 = zgs_console_div(64.0f, scale * 64.0f);
    s_inProReal[0].fields.unmodeled_170[0].v.x = s_inProReal[0].fields.unmodeled_170[0].v.y =
        s_inProReal[0].fields.unmodeled_170[0].v.z = 0.0f;
    s_inProReal[0].fields.unmodeled_170[0].v.w = one;
    s_inProReal[0].fields.unmodeled_170[1].v.x = s_inProReal[0].fields.unmodeled_170[1].v.y =
        s_inProReal[0].fields.unmodeled_170[1].v.z = one;
    s_inProReal[0].fields.unmodeled_170[1].v.w = one;
    s_inProReal[0].texture_slot = 0;
    x1_nmlModelSetProreal(s_inProReal);
    s_inProReal[0].fields.unmodeled_11c = 1;

    QuadwordZeroMatrix(&s_inProReal[0].fields.unmodeled_0c0[0]);
    QuadwordCopy(&s_inProReal[0].fields.unmodeled_0c0[0], &s_inProReal[0].fields.unmodeled_170[0]);
    QuadwordCopy(&s_inProReal[0].fields.unmodeled_0c0[3], &s_inProReal[0].fields.unmodeled_170[1]);
    x1_xglVectorScaleXYZ(&s_inProReal[0].fields.unmodeled_160, &s_inProReal[0].fields.unmodeled_160, -1.0f);
    QuadwordCopy(&s_inProReal[0].fields.unmodeled_080[0], &s_inProReal[0].fields.unmodeled_160);

    s_inProReal[0].fields.unmodeled_190[1].q = s_inProReal[0].fields.unmodeled_190[0].q;
    s_inProReal[0].fields.unmodeled_190[2].q = s_inProReal[0].fields.unmodeled_190[0].q;
    x1_s_inLayout.fields.render_status &= ~NML_RENDER_PROREAL;
    s_inProReal[0].fields.unmodeled_080[0].v.x = 0.0f;
    s_inProReal[0].fields.unmodeled_080[1].v.x = one;
    s_inProReal[0].fields.unmodeled_080[2].v.x = 0.0f;
    offset = zgs_console_div(x1_s_inLayout.fields.texMapWeight * 0.8f, scale);
    s_inProReal[0].fields.unmodeled_190[2].v.x += offset;
    s_inProReal[0].fields.unmodeled_190[2].v.z += offset;
    s_inProReal[0].fields.unmodeled_190[1].v.x -= offset;
    s_inProReal[0].fields.unmodeled_190[1].v.z -= offset;
    value = s_inProReal[0].fields.unmodeled_190[1].v.y -
            (model->entryTranslation.w * x1_s_inLayout.fields.texMapWeight + 0.5f);
    s_inProReal[0].fields.unmodeled_190[1].v.y = value;
    if (x1_s_inLayout.fields.place[3][1] < value) {
        s_inProReal[0].fields.unmodeled_190[1].v.y = x1_s_inLayout.fields.place[3][1] - 0.5f;
    }

    normal.x = 0.0f;
    normal.y = one;
    normal.z = 0.0f;
    x1_xglVectorNormal(&normal, &normal);
    inverseScale = zgs_console_div(one, scale);
    x1_xglVectorScaleXYZ(&normal, &normal, inverseScale);
    if (normal.x < 0.0f) {
        s_inProReal[0].fields.unmodeled_190[1].v.x += normal.x;
    } else {
        s_inProReal[0].fields.unmodeled_190[2].v.x += normal.x;
    }
    if (normal.z < 0.0f) {
        s_inProReal[0].fields.unmodeled_190[1].v.z += normal.z;
    } else {
        s_inProReal[0].fields.unmodeled_190[2].v.z += normal.z;
    }
}

/*
 * Sets up the map projection for the model: derives the surface direction and
 * projection matrix, fills s_inProReal and hands it to nmlModelSetProreal.
 * Clears the texture-map flag and returns when the camera is too low for the map.
 */
static void nmlModelCalcEntryProjectMap(NmlModel *model, StudioCamera *camera) {
    Vector3 angles;
    Matrix savedMatrix;
    NmlVector4Overlay projectionScale;
    NmlVector4Overlay screenCenter;
    NmlVector4Overlay screenOffset;
    Vector4 surfaceDir;
    Vector4 normal;
    float distance;
    float denom;
    float scale;
    float offset;
    projectionScale = x1_mapScaleVector;
    screenCenter = x1_mapCenterVector;
    screenOffset = x1_mapOffsetVector;
    denom = model->entryTranslation.w;
    if (5.0f + camera->position.vector.y < x1_s_inLayout.fields.center.v.y) {
        if (5.0f + camera->position.vector.y < x1_s_inLayout.fields.place[3][1]) {
            x1_s_inLayout.fields.render_status &= ~NML_RENDER_TEXMAP_TEXTURE;
            return;
        }
    }

    QuadwordCopy(&s_inProReal[0].fields.unmodeled_190[0], &x1_s_inLayout.fields.center);
    s_inProReal[0].fields.unmodeled_190[0].v.y -= 0.2f;
    distance = __builtin_fabsf(s_inProReal[0].fields.unmodeled_190[0].v.y - x1_s_inLayout.fields.place[3][1]);
    if (distance > model->entryTranslation.w) {
        denom = distance;
    }
    if (denom < 0.968f) {
        denom = 0.968f;
    }
    scale = 0.968f / denom;
    projectionScale.v.x *= scale;
    projectionScale.v.y *= scale;
    surfaceDir.x = x1_s_inLayout.fields.lightNormalMatrix[0][0];
    surfaceDir.y = 1.5f;
    surfaceDir.z = x1_s_inLayout.fields.lightNormalMatrix[2][0];
    surfaceDir.w = 1.0f;
    if (s_nShadowVec != 0) {
        surfaceDir.x = s_inShadowVec.x;
        surfaceDir.z = s_inShadowVec.z;
    }
    angles.z = __builtin_sqrtf(surfaceDir.x * surfaceDir.x + surfaceDir.z * surfaceDir.z);
    angles.y = -atan2f(surfaceDir.x, -surfaceDir.z);
    angles.x = atan2f(surfaceDir.y, angles.z);

    x1_xglVectorNormal(&surfaceDir, &surfaceDir);
    x1_xglVectorScale(&surfaceDir, &surfaceDir, 3.0f);
    zgs_vec_store(&surfaceDir,
                 zgs_vec_add_xyz(zgs_vec_load(&surfaceDir), zgs_vec_load(&s_inProReal[0].fields.unmodeled_190[0].v)));

    x1_xglMatrixStackUnit();
    x1_xglMatrixStackTrans(&surfaceDir.x);
    x1_xglMatrixStackRotY(angles.y);
    x1_xglMatrixStackRotX(angles.x);
    x1_xglMatrixStackRotZ(1.5707964f);
    x1_xglMatrixStackSave(s_inProReal[0].fields.matrix_000);
    x1_xglMatrixStackInverse();
    x1_xglMatrixStackSave((float (*)[4])savedMatrix.elements);
    x1_xglMatrixStackUnit();

    screenOffset.v.x -= ((float)x1_sRender.reso.frame_width - screenCenter.v.x) * 0.5f;
    screenOffset.v.y -= ((float)x1_sRender.reso.frame_height - screenCenter.v.y) * 0.5f;
    x1_xglMatrixStackTrans(&screenOffset.v.x);
    x1_xglMatrixStackScale(&projectionScale.v.x);
    x1_xglMatrixStackMul(savedMatrix.rows);
    x1_xglMatrixStackSave(x1_s_inLayout.fields.projectionMatrix);

    /* Fills the ProReal state; its size fields are 0x100 by 0xe0. */
    s_inProReal[0].unmodeled_1c8 = 0x89;
    s_inProReal[0].unmodeled_1d0 = 0x3200000062LL;
    s_inProReal[0].fields.unmodeled_100 = 0;
    s_inProReal[0].fields.unmodeled_104 = 0;
    s_inProReal[0].fields.unmodeled_108 = 0x100;
    s_inProReal[0].fields.unmodeled_10c = 0xe0;
    s_inProReal[0].fields.unmodeled_116 = x1_sRender.texture_buffer_base;
    s_inProReal[0].fields.unmodeled_110 = 0;
    s_inProReal[0].fields.unmodeled_112 = 0;
    s_inProReal[0].fields.unmodeled_120 = zgs_console_div(64.0f, scale * 128.0f);
    s_inProReal[0].fields.unmodeled_124 = s_inProReal[0].fields.unmodeled_120;
    s_inProReal[0].fields.unmodeled_170[0].v.x = s_inProReal[0].fields.unmodeled_170[0].v.y =
        s_inProReal[0].fields.unmodeled_170[0].v.z = 0.0f;
    s_inProReal[0].fields.unmodeled_170[0].v.w = 1.0f;
    s_inProReal[0].fields.unmodeled_170[1].v.x = s_inProReal[0].fields.unmodeled_170[1].v.y =
        s_inProReal[0].fields.unmodeled_170[1].v.z = 1.0f;
    s_inProReal[0].fields.unmodeled_170[1].v.w = 1.0f;
    s_inProReal[0].texture_slot = 0;
    s_inProReal[0].fields.unmodeled_118 = 0;
    s_inProReal[0].fields.unmodeled_114 = 0;
    x1_nmlModelSetProreal(s_inProReal);
    s_inProReal[0].fields.unmodeled_11c = 1;

    QuadwordZeroMatrix(&s_inProReal[0].fields.unmodeled_0c0[0]);
    QuadwordCopy(&s_inProReal[0].fields.unmodeled_0c0[0], &s_inProReal[0].fields.unmodeled_170[0]);
    QuadwordCopy(&s_inProReal[0].fields.unmodeled_0c0[3], &s_inProReal[0].fields.unmodeled_170[1]);
    x1_xglVectorScaleXYZ(&s_inProReal[0].fields.unmodeled_160, &s_inProReal[0].fields.unmodeled_160, -1.0f);
    QuadwordCopy(&s_inProReal[0].fields.unmodeled_080[0], &s_inProReal[0].fields.unmodeled_160);

    x1_s_inLayout.fields.render_status &= ~NML_RENDER_PROREAL;
    QuadwordCopy(&s_inProReal[0].fields.unmodeled_190[1], &s_inProReal[0].fields.unmodeled_190[0]);
    QuadwordCopy(&s_inProReal[0].fields.unmodeled_190[2], &s_inProReal[0].fields.unmodeled_190[0]);

    offset = x1_s_inLayout.fields.texMapWeight * 0.8f;
    s_inProReal[0].fields.unmodeled_190[2].v.x += offset;
    s_inProReal[0].fields.unmodeled_190[2].v.z += offset;
    s_inProReal[0].fields.unmodeled_190[1].v.x -= offset;
    s_inProReal[0].fields.unmodeled_190[1].v.z -= offset;
    s_inProReal[0].fields.unmodeled_190[2].v.y += model->entryTranslation.w * x1_s_inLayout.fields.texMapWeight;
    s_inProReal[0].fields.unmodeled_190[1].v.y -= model->entryTranslation.w * x1_s_inLayout.fields.texMapWeight;

    normal.x = -x1_s_inLayout.fields.lightNormalMatrix[0][0];
    normal.y = 0.0f;
    normal.z = -x1_s_inLayout.fields.lightNormalMatrix[2][0];
    if (s_nShadowVec != 0) {
        normal.x = -s_inShadowVec.x;
        normal.z = -s_inShadowVec.z;
    }
    x1_xglVectorNormal(&normal, &normal);
    x1_xglVectorScaleXYZ(&normal, &normal, zgs_console_div(1.0f, scale));
    if (normal.x < 0.0f) {
        s_inProReal[0].fields.unmodeled_190[1].v.x += normal.x;
    } else {
        s_inProReal[0].fields.unmodeled_190[2].v.x += normal.x;
    }
    if (normal.z < 0.0f) {
        s_inProReal[0].fields.unmodeled_190[1].v.z += normal.z;
    } else {
        s_inProReal[0].fields.unmodeled_190[2].v.z += normal.z;
    }
    if (s_inProReal[0].fields.unmodeled_190[1].v.y > x1_s_inLayout.fields.place[3][1]) {
        s_inProReal[0].fields.unmodeled_190[1].v.y = x1_s_inLayout.fields.place[3][1] - 0.5f;
    }
    if ((x1_s_inLayout.fields.texMapMode & 0x40000) != 0) {
        if (0.0f < s_inProReal[0].fields.unmodeled_190[1].v.y) {
            s_inProReal[0].fields.unmodeled_190[1].v.y = -0.2f;
        }
    }
}

/*
 * Computes the clip mask of each block. Sampled models first take the centre
 * of every skin joint to the world. A rigid block is tested with its own
 * sphere. A skinned block gets mask 1 only when every joint of its list
 * fails the view test with the block's radius.
 */
static void nmlModelCalcEntryPartsClip(NmlModel *model, LayoutStore *layout) {
    Vector4 *jointCentres;
    int vertexIndex;
    int partIndex;

    if (layout->fields.clipMasks != 0) {
        /* The original computed the joint centres in the scratchpad. */
        jointCentres = x1_nml_frame_alloc((size_t)model->sampleCount * sizeof(Vector4));
        if (jointCentres == 0) {
            return;
        }
        for (vertexIndex = 0; vertexIndex < model->sampleCount; ++vertexIndex) {
            Vector4 *weightedVector = &jointCentres[vertexIndex];
            int firstMatrix = model->partCount * 2 + vertexIndex;
            int secondMatrix = model->partCount * 2 + model->sampleCount + vertexIndex;
            NmlWeightedMatrix *matrixRecords = layout->fields.weightedMatrices;

            _WeightToGlobalVec(weightedVector, matrixRecords[firstMatrix].matrix, matrixRecords[secondMatrix].matrix);
            if ((x1_s_inLayout.fields.axisSymmetryFlag & 1) != 0) {
                weightedVector->y = x1_s_inLayout.fields.axisSymmetry - weightedVector->y;
            }
            x1__ApplyMatrix(weightedVector, layout->fields.place, weightedVector);
        }
        for (partIndex = 0; partIndex < model->blockCount; ++partIndex) {
            NmlModelBlock *block = nmlModelBlockAt(model, partIndex);

            if ((block->flags & 1) == 0) {
                Vector4 partClipBounds;

                x1__ApplyMatrix(&partClipBounds,
                                (layout->fields.weightedMatrices + block->matrixIndices[0] - 1)->matrix,
                                &block->clipBounds);
                x1__ApplyMatrix(&partClipBounds, layout->fields.place, &partClipBounds);
                layout->fields.clipMasks[partIndex] = (unsigned char)x1_nmlModelCalcClipParts(&partClipBounds);
            } else {
                int weightedIndex = 0;
                unsigned char passingCount = 0;

                for (;; ++weightedIndex) {
                    unsigned int firstWeightedMatrix;
                    unsigned int clipIndex;
                    Vector4 *clipBounds;

                    if (block->matrixIndices[weightedIndex + 1] == 0) {
                        break;
                    }
                    firstWeightedMatrix = (unsigned int)model->partCount * 2u;
                    clipIndex = block->matrixIndices[weightedIndex + 1] - firstWeightedMatrix - 1;
                    /* An index that names no skin joint read foreign bytes of
                     * the scratchpad in the original. Here it counts as in view. */
                    if (clipIndex >= (unsigned int)model->sampleCount) {
                        continue;
                    }
                    clipBounds = &jointCentres[clipIndex];
                    clipBounds->w = block->clipBounds.w * x1_entryPartsClipScale;
                    if (x1_nmlModelCalcClipNoCulling(clipBounds) != 0) {
                        ++passingCount;
                    }
                }
                if (passingCount != 0 && passingCount == weightedIndex) {
                    layout->fields.clipMasks[partIndex] = 1;
                }
            }
        }
    }
}

/*
 * ---- The frame copies of an entry ----
 *
 * The original put these at the top of the frame's packet. A null result
 * means that no memory is left, and the entry then drops the model as it
 * does when a list is full.
 */

/* The model's four matrix arrays: (partCount + sampleCount) * 2 matrices. */
static NmlWeightedMatrix *entry_copy_matrices(const NmlModel *model) {
    size_t count = (size_t)(model->partCount + model->sampleCount) * 2;

    return x1_nml_frame_copy(nmlModelDataAt(model, model->weightedMatrixOffset), count * sizeof(NmlWeightedMatrix));
}

/* One clip byte per block, cleared, in whole quadwords as the original
 * reserved them. */
static unsigned char *entry_alloc_clip_masks(const NmlModel *model) {
    int size = model->blockCount;
    unsigned char *masks;

    if ((size & 0xf) != 0) {
        size = size - (size & 0xf) + 16;
    }
    masks = x1_nml_frame_alloc((size_t)size);
    if (masks != 0) {
        memset(masks, 0, (size_t)size);
    }
    return masks;
}

/* Looks up the twins that the scene renderer draws for the model and for its
 * texture set: the set embedded in the model when it has one, as in the
 * original's texture upload, otherwise the set given with
 * nmlModelSetTexture. */
static void entry_bind_twins(const NmlModel *model) {
    const void *textureSet = x1_s_inLayout.fields.texture;

    if (model->textureSetOffset - 1 <= 0x7ffffeu) {
        textureSet = nmlModelDataAt(model, (int)model->textureSetOffset);
    }
    x1_s_inLayout.fields.modelTwin = x1_nml_twin_get(model);
    x1_s_inLayout.fields.textureTwin = x1_nml_twin_get(textureSet);
}

/* The settings of the model, as they are at this point of the entry. */
static LayoutStore *entry_copy_layout(void) {
    return x1_nml_frame_copy(&x1_s_inLayout, sizeof(x1_s_inLayout));
}

/* Stores a block in a slot of the pool, with what the view rule said of it and its sphere. */
static void entry_store_block(int slot, NmlModelBlock *block, int blockIndex, unsigned int cull,
                              const Vector4 *sphere) {
    s_apBlock[slot] = block;
    s_aBlockIndex[slot] = (unsigned short)blockIndex;
    s_aBlockLayout[slot] = (unsigned short)s_nModel;
    s_aBlockCull[slot] = (unsigned short)cull;
    s_aBlockSphere[slot] = *sphere;
}

static void slot_swap(int first, int second) {
    NmlModelBlock *block = s_apBlock[first];
    unsigned short blockIndex = s_aBlockIndex[first];
    unsigned short layout = s_aBlockLayout[first];
    unsigned short cull = s_aBlockCull[first];
    Vector4 sphere = s_aBlockSphere[first];

    s_apBlock[first] = s_apBlock[second];
    s_aBlockIndex[first] = s_aBlockIndex[second];
    s_aBlockLayout[first] = s_aBlockLayout[second];
    s_aBlockCull[first] = s_aBlockCull[second];
    s_aBlockSphere[first] = s_aBlockSphere[second];
    s_apBlock[second] = block;
    s_aBlockIndex[second] = blockIndex;
    s_aBlockLayout[second] = layout;
    s_aBlockCull[second] = cull;
    s_aBlockSphere[second] = sphere;
}

static void slots_reverse(int low, int high) {
    while (low < high) {
        slot_swap(low++, high--);
    }
}

/* Turns the slots first to first + count - 1 so that the slot first + by comes first. */
static void slots_rotate(int first, int count, int by) {
    slots_reverse(first, first + by - 1);
    slots_reverse(first + by, first + count - 1);
    slots_reverse(first, first + count - 1);
}

/* Copies count slots from source to destination, which do not overlap. */
static void slots_copy(int destination, int source, int count) {
    int index;

    for (index = 0; index < count; index++) {
        s_apBlock[destination + index] = s_apBlock[source + index];
        s_aBlockIndex[destination + index] = s_aBlockIndex[source + index];
        s_aBlockLayout[destination + index] = s_aBlockLayout[source + index];
        s_aBlockCull[destination + index] = s_aBlockCull[source + index];
        s_aBlockSphere[destination + index] = s_aBlockSphere[source + index];
    }
}

/* A sphere around a block in the world, for the views' tests: a rigid block's own bounds through
 * its part and the placement, for a skinned block the model's sphere of the entry's test. */
static void entry_block_sphere(Vector4 *out, const NmlModelBlock *block, LayoutStore *layout) {
    if ((block->flags & 1) == 0) {
        x1__ApplyMatrix(out, layout->fields.weightedMatrices[block->matrixIndices[0] - 1].matrix, &block->clipBounds);
        x1__ApplyMatrix(out, layout->fields.place, out);
        out->w = block->clipBounds.w;
    } else {
        QuadwordCopy(out, &layout->fields.center);
        out->w *= x1_entryClipWidthScale;
    }
}

/* What the per-block culls of the entry say of a block: 0 kept without a test, ZR_CULL_TESTED
 * kept by a test, or the reasons it is left out. clipMasks has the original's bits: bit 0 from
 * the test of the part (NML_CLIP_OCCLUDED beside it when only the culling volumes failed), the
 * bits of the windows and CLIP_ALL_VIEWS_CLIPPED from the test against every window. */
static unsigned int entry_block_cull(const NmlModelBlock *block, LayoutStore *layout, int index, int partsTested) {
    unsigned char mask = layout->fields.clipMasks[index];

    if ((block->materialFlags & NML_BLOCK_MATERIAL_NAMED_PARTS) != 0 || s_nMapClip != 0) {
        return (mask & 0x80) != 0 ? ZR_CULL_TESTED | ZR_CULL_BOUNDS : ZR_CULL_TESTED;
    }
    if (mask != 0) {
        if ((block->flags & 1) != 0) {
            return ZR_CULL_TESTED | ZR_CULL_JOINTS;
        }
        return ZR_CULL_TESTED | ((mask & NML_CLIP_OCCLUDED) != 0 ? ZR_CULL_OCCLUDED : ZR_CULL_BOUNDS);
    }
    return partsTested ? ZR_CULL_TESTED : 0;
}

/* Moves the left-out blocks a model stored last in the pool, count of them from slot first, to
 * the region of left-out blocks as a group of their own. Returns 0 when that region is full: the
 * blocks are then not kept. */
static int entry_move_out(int first, int count, int alpha, LayoutStore *layout, const Vector4 *sortPos) {
    NmlBlockGroup *group;
    int destination;

    if (s_nOutBlocks + s_nOutBlocksAlpha + count > NML_BLOCK_OUT_ROOM ||
        (alpha ? s_nOutAlphaGroup >= NML_OUT_GROUP_MAX : s_nOutNonAlphaGroup >= NML_MODEL_MAX)) {
        return 0;
    }
    if (alpha) {
        destination = NML_BLOCK_OUT_LAST - s_nOutBlocksAlpha - count + 1;
        s_nOutBlocksAlpha += count;
        group = &s_aOutAlphaGroup[s_nOutAlphaGroup++];
        group->firstBlock = (short)(destination + count - 1);
        group->sortDistance = alpha_group_sort_distance(sortPos);
        group->sortPosition = *sortPos;
        group->sortOffset = s_fSortOffset;
    } else {
        destination = NML_BLOCK_MAIN_SLOTS + s_nOutBlocks;
        s_nOutBlocks += count;
        group = &s_aOutNonAlphaGroup[s_nOutNonAlphaGroup++];
        group->firstBlock = (short)destination;
        group->sortDistance = 0.0f;
    }
    slots_copy(destination, first, count);
    group->blockCount = (short)count;
    group->gameBlockCount = 0;
    group->owner.layout = layout;
    group->flags = group_status_of(layout);
    return 1;
}

/*
 * Adds one model to the render lists: runs the sample, clip and projection
 * steps, copies the layout into the frame's memory, and appends the visible
 * blocks to the alpha and non-alpha block groups.
 */
void x1_nmlModelEntry(NmlModel *model) {
    NmlParentBuffer *parentEntry;
    NmlParentBuf *parent;
    StudioCamera *camera;
    LayoutStore *layout;
    NmlModelBlock *block;
    int nonAlphaParentAdded;
    int alphaParentAdded;
    LayoutSlot toumeiSlot;
    int index;
    int groupScan;
    int shapeIndex;
    int toumeiIndex;
    int alphaAdded;
    int nonAlphaAdded;
    int parentAlphaCount;
    int parentNonAlphaCount;
    int alphaBlockCount;
    int alphaSlotCount;
    int nonAlphaSlotCount;
    int partsTested;
    unsigned int cull;
    Vector4 sphere;
    unsigned int fogValue;
    int groupIndex;
    int copyCount;
    int displayed;
    int listIndex;
    int alphaGroupDelta;
    int nonAlphaGroupDelta;
    unsigned int clipBits;
    NmlModelBlock *first;
    Vector4 sortPos;
    NmlBlockGroup *alphaGroup;

    while (x1_nmlModelLexDataCheck(model) == 0 && s_nModel < NML_MODEL_MAX &&
           s_nGameBlocks + s_nGameBlocksAlpha + model->blockCount < NML_BLOCK_POOL_LAST) {
        parentEntry = 0;
        parent = parent_buf_search(s_nParent);
        nonAlphaParentAdded = 0;
        alphaParentAdded = 0;
        camera = x1_xglStudioSelectGetActiveCamera(x1_s_inLayout.fields.window);
        if (camera != 0) {
            x1_s_inLayout.fields.model = model;
            x1_s_inLayout.fields.modelIndex = s_nModel;
            x1_s_inLayout.fields.mapShadowPartCount = s_nMapShadowParts;
            if ((x1_s_inLayout.fields.render_status & (NML_RENDER_GLOBAL_FOG | NML_RENDER_FOG)) ==
                NML_RENDER_GLOBAL_FOG) {
                QuadwordCopy(&x1_s_inLayout.fields.fogPara, &s_inGblFogPara);
                QuadwordCopy(&x1_s_inLayout.fields.fogColor, &s_inGblFogCol[0]);
            }
            if ((x1_s_inLayout.fields.render_status & (NML_RENDER_GLOBAL_POINT_LIGHT | NML_RENDER_POINT_LIGHT)) ==
                NML_RENDER_GLOBAL_POINT_LIGHT) {
                QuadwordCopyMatrix(&x1_s_inLayout.fields.pointPosition[0], &s_inGblPointP[0]);
                QuadwordCopyMatrix(&x1_s_inLayout.fields.pointColor[0], &s_inGblPointC[0]);
            }
            if (parent != 0) {
                x1_s_inLayout.fields.render_status |=
                    parent->layout->fields.render_status & (NML_RENDER_TEXMAP_CIRCLE | NML_RENDER_TEXMAP_TEXTURE);
            } else {
                s_fSortOffset = s_fSortOffsetEntry;
            }
            x1_nmlModelAskNonLinearCamera();
            if (x1_s_inLayout.fields.render_status & NML_RENDER_BACK_CLEAR) {
                x1_s_inLayout.fields.transparency = 1.0f;
            }
            if (strstr((char *)model + 0x11, x1_faceNameSuffix) != 0) {
                x1_s_inLayout.fields.render_status |= NML_RENDER_FACE_MODEL;
            }
            x1_xglCullingMapLastCheck();
            nmlModelLexBlockDoit(model);
            if (s_nParent == 0) {
                parentEntry = x1_parent_buf_entry(&x1_s_inLayout);
            }
            nmlModelCalcSample(model, parent);
            if (parent == 0 && (x1_s_inLayout.fields.packetFilterFlags & 2)) {
                nmlModelStealthEntry(model, camera);
            } else {
                x1_s_inLayout.fields.packetFilterFlags &= 0xfffffffd;
            }
            if (nmlModelCalcEntryClip(model, camera) == 0) {
                if ((x1_s_inLayout.fields.renderLevel & 0x400) != 0 &&
                    (x1_s_inLayout.fields.packetFilterFlags & 1) != 0) {
                    s_nUseGnosys = 1;
                    x1_s_inLayout.fields.packetFilterFlags |= 4;
                }
                if (x1_s_inLayout.fields.render_status & (NML_RENDER_GLOBAL_FOG | NML_RENDER_FOG)) {
                    int window = x1_s_inLayout.fields.window;

                    fogValue = x1_nmlModelGetFogParaStudio(&x1_s_inLayout.fields.center.v, window);
                    x1_s_inLayout.fields.specialBlockAlpha = (float)fogValue / 255.0f;
                    x1_s_inLayout.fields.fogIntensity[window] = x1_s_inLayout.fields.specialBlockAlpha;
                    x1_s_inLayout.fields.defaultBlockAlpha =
                        x1_s_inLayout.fields.defaultBlockAlpha * x1_s_inLayout.fields.specialBlockAlpha;
                    x1_s_inLayout.fields.viewportAlpha[window] =
                        x1_s_inLayout.fields.viewportAlpha[window] * x1_s_inLayout.fields.specialBlockAlpha;
                    x1_s_inLayout.fields.fogColor.intensity = (int)fogValue << 4;
                    for (groupIndex = 1; groupIndex < 4; groupIndex++) {
                        if (x1_g_aSubWindow[groupIndex] != 0) {
                            fogValue = x1_nmlModelGetFogParaStudio(&x1_s_inLayout.fields.center.v, groupIndex);
                            x1_s_inLayout.fields.fogIntensity[groupIndex] = (float)fogValue / 255.0f;
                        }
                    }
                }
                x1_s_inLayout.fields.textureTransparency = 1.0f;
                nmlModelCalcSpecularClip(model, parent != 0);
                if ((x1_s_inLayout.fields.render_status & NML_RENDER_TEXMAP_DROP) != 0 && s_nParent == 0) {
                    nmlModelCalcDropShadow(model);
                }
                if ((x1_s_inLayout.fields.render_status & NML_RENDER_TEXMAP_CIRCLE) != 0 && s_nParent == 0) {
                    nmlModelCalcEntryProjectCircle(model);
                }
                if ((x1_s_inLayout.fields.render_status & NML_RENDER_TEXMAP_TEXTURE) != 0 && s_nParent == 0) {
                    nmlModelCalcEntryProjectMap(model, camera);
                }
                x1_xglMatrixReverse(x1_s_inLayout.fields.lightNormalMatrix, x1_s_inLayout.fields.lightNormalMatrix);
                /* The map's matrices are read in the model itself. The other
                 * models get a copy, which the entry and the flush change. */
                if (s_inMapHandle.entry != 0) {
                    x1_s_inLayout.fields.weightedMatrices = nmlModelDataAt(model, model->weightedMatrixOffset);
                } else {
                    x1_s_inLayout.fields.weightedMatrices = entry_copy_matrices(model);
                }
                x1_s_inLayout.fields.clipMasks = entry_alloc_clip_masks(model);
                if ((x1_s_inLayout.fields.render_status &
                     (NML_RENDER_TEXMAP_CIRCLE | NML_RENDER_TEXMAP_TEXTURE | NML_RENDER_PROREAL)) != 0) {
                    x1_s_inLayout.fields.proreal = x1_nml_frame_copy(s_inProReal, sizeof(s_inProReal[0]));
                }
                x1_s_inLayout.fields.prorealOverride = 0;
                entry_bind_twins(model);
                layout = entry_copy_layout();
                if (layout == 0 || layout->fields.weightedMatrices == 0 || layout->fields.clipMasks == 0) {
                    break;
                }
                s_apModelLayout[s_nModel] = layout;
                x1_key_note_entry(s_nModel, model, s_nParent);
                if (s_inMapHandle.entry != 0) {
                    s_inMapHandle.layout = layout;
                }
                if (parentEntry != 0) {
                    parentEntry->layout = layout;
                }
                if (s_nShapeNum != 0) {
                    for (shapeIndex = 0; shapeIndex < s_nShapeNum; shapeIndex++) {
                        float (*shapeMatrix)[4] = layout->fields.weightedMatrices[s_aShapeId[shapeIndex]].matrix;
                        if (s_aShapeWeight[shapeIndex] < 0.0f) {
                            s_aShapeWeight[shapeIndex] = 0.0f;
                        }
                        shapeMatrix[2][3] = s_aShapeWeight[shapeIndex];
                    }
                }
                if (s_nToumeiNum != 0) {
                    toumeiSlot.i = 0;
                    for (toumeiIndex = 0; toumeiIndex < s_nToumeiNum; toumeiIndex++) {
                        float (*toumeiMatrix)[4] = layout->fields.weightedMatrices[s_aToumeiId[toumeiIndex]].matrix;
                        toumeiSlot.i = s_aToumei[toumeiIndex].i | 1;
                        toumeiMatrix[1][3] = toumeiSlot.f;
                    }
                }
                partsTested = nml_clip_on() && model->sampleCount != 0 &&
                              (layout->fields.render_status & NML_RENDER_FACE_MODEL) == 0 &&
                              (layout->fields.renderLevel & 0x200) != 0;
                if (partsTested) {
                    nmlModelCalcEntryPartsClip(model, layout);
                }
                /* Open this model's alpha and non-alpha block groups. */
                alphaGroup = &s_aAlphaGroup[s_nAlphaGroup];
                alphaAdded = 0;
                nonAlphaAdded = 0;
                alphaBlockCount = 0;
                alphaSlotCount = 0;
                nonAlphaSlotCount = 0;
                parentAlphaCount = 0;
                parentNonAlphaCount = 0;
                if (s_nAlphaGroup < NML_GROUP_LIMIT) {
                    alphaGroup->firstBlock = (short)(NML_BLOCK_MAIN_LAST - s_nBlocksAlpha);
                    alphaGroup->blockCount = 0;
                    alphaGroup->gameBlockCount = 0;
                    alphaGroup->sortDistance = 0.0f;
                    alphaGroup->owner.layout = layout;
                    set_group_status(layout, &alphaGroup->flags);
                }
                if (s_nNonAlphaGroup < NML_GROUP_LIMIT) {
                    s_aNonAlphaGroup[s_nNonAlphaGroup].firstBlock = (short)s_nBlocks;
                    s_aNonAlphaGroup[s_nNonAlphaGroup].blockCount = 0;
                    s_aNonAlphaGroup[s_nNonAlphaGroup].gameBlockCount = 0;
                    s_aNonAlphaGroup[s_nNonAlphaGroup].owner.layout = layout;
                    set_group_status(layout, &s_aNonAlphaGroup[s_nNonAlphaGroup].flags);
                }
                if (s_nParent != 0 && parent != 0) {
                    parentAlphaCount = parent->alphaCount;
                    parentNonAlphaCount = parent->nonAlphaCount;
                }
                alphaGroupDelta = (s_nParent != 0 && parent != 0 && parentAlphaCount != 0) ? -1 : 0;
                nonAlphaGroupDelta = (s_nParent != 0 && parent != 0 && parentNonAlphaCount != 0) ? -1 : 0;
                /* Route each block into the alpha or non-alpha group, skipping hidden parts. A block
                 * the view rule leaves out is routed too, with its reasons (see the pool). */
                for (index = 0; index < model->blockCount; index++) {
                    block = nmlModelBlockAt(model, index);
                    cull = 0;
                    if (nml_clip_on()) {
                        if ((block->materialFlags & NML_BLOCK_MATERIAL_NAMED_PARTS) != 0 || s_nMapClip != 0) {
                            clipBits = x1_nmlModelCalcClipMat2AllCam(
                                &block->clipBounds, &layout->fields.place,
                                &layout->fields.weightedMatrices[block->matrixIndices[0] - 1].matrix);
                            layout->fields.clipMasks[index] |= clipBits;
                        }
                        cull = entry_block_cull(block, layout, index, partsTested);
                        if (cull & ZR_CULL_REASONS) {
                            s_nCulledBlocks++;
                        }
                    }
                    if (s_nDispVisible >= 0) {
                        displayed = 0;
                        for (listIndex = 0; listIndex < s_nDispVisible + 1; listIndex++) {
                            if (block->partId == s_aDispVisible[listIndex]) {
                                displayed = 1;
                                break;
                            }
                        }
                        if (displayed) {
                            continue;
                        }
                    }
                    /* The original's room counts the blocks the rule keeps. A block it leaves out
                     * takes room of its own, two slots at most. */
                    if ((block->flags & 0x48) == 0 &&
                        ((cull & ZR_CULL_REASONS) == 0 ? s_nGameBlocksAlpha + s_nGameBlocks < NML_BLOCK_POOL_LAST
                                                       : s_nMixedBlocks + 2 <= NML_BLOCK_MIXED_ROOM)) {
                        entry_block_sphere(&sphere, block, layout);
                        if (((layout->fields.renderLevel & 0x800) == 0 ||
                             (x1_s_inLayout.fields.render_status & NML_RENDER_TOUMEI) != 0) &&
                            !((block->materialFlags & 6) == 0 &&
                              (layout->fields.render_status & NML_RENDER_TOUMEI) == 0 &&
                              is_parts_transparency(block) == 0)) {
                            if (s_pMapLast == model && is_block_last_entry(block) != 0) {
                                /* The original did not bound this list. Its
                                 * 32 places hold more than the 12 parts that
                                 * a map names only when those parts have more
                                 * transparent blocks, and a block beyond them
                                 * is left out here. */
                                if ((cull & ZR_CULL_REASONS) == 0 ? s_nGameBlocksAlphaLast < NML_LAST_ENTRY_MAX
                                                                  : s_nBlocksAlphaLast - s_nGameBlocksAlphaLast <
                                                                        NML_LAST_ENTRY_SLOTS - NML_LAST_ENTRY_MAX) {
                                    s_apBlockLast[s_nBlocksAlphaLast] = block;
                                    s_aBlockIndexLast[s_nBlocksAlphaLast] = (unsigned short)index;
                                    s_aBlockCullLast[s_nBlocksAlphaLast] = (unsigned short)cull;
                                    s_aBlockSphereLast[s_nBlocksAlphaLast] = sphere;
                                    s_aBlockLayoutLast[s_nBlocksAlphaLast++] = (unsigned short)s_nModel;
                                    if ((cull & ZR_CULL_REASONS) == 0) {
                                        s_nGameBlocksAlphaLast++;
                                    }
                                }
                            } else {
                                if ((cull & ZR_CULL_REASONS) == 0) {
                                    alphaAdded = 1;
                                    s_aAlphaGroup[s_nAlphaGroup + alphaGroupDelta].gameBlockCount++;
                                    s_nGameBlocksAlpha++;
                                    alphaBlockCount++;
                                    if (parentEntry != 0) {
                                        parentEntry->alphaCount++;
                                    }
                                    if (s_nParent != 0 && parent != 0 && parentAlphaCount == 0) {
                                        alphaParentAdded = 1;
                                        parent->alphaCount++;
                                    }
                                } else {
                                    s_nMixedBlocks++;
                                }
                                s_aAlphaGroup[s_nAlphaGroup + alphaGroupDelta].blockCount++;
                                entry_store_block(NML_BLOCK_MAIN_LAST - s_nBlocksAlpha, block, index, cull, &sphere);
                                s_nBlocksAlpha++;
                                alphaSlotCount++;
                            }
                        }
                        if ((block->materialFlags & 2) == 0 &&
                            (layout->fields.render_status & NML_RENDER_TOUMEI) == 0 &&
                            (block->materialFlags & 0x40004) != 0x40004 && is_parts_transparency(block) == 0) {
                            if ((cull & ZR_CULL_REASONS) == 0) {
                                nonAlphaAdded = 1;
                                s_aNonAlphaGroup[s_nNonAlphaGroup + nonAlphaGroupDelta].gameBlockCount++;
                                s_nGameBlocks++;
                                if (parentEntry != 0) {
                                    parentEntry->nonAlphaCount++;
                                }
                                if (s_nParent != 0 && parent != 0 && parentNonAlphaCount == 0) {
                                    nonAlphaParentAdded = 1;
                                    parent->nonAlphaCount++;
                                }
                            } else {
                                s_nMixedBlocks++;
                            }
                            s_aNonAlphaGroup[s_nNonAlphaGroup + nonAlphaGroupDelta].blockCount++;
                            entry_store_block(s_nBlocks, block, index, cull, &sphere);
                            s_nBlocks++;
                            nonAlphaSlotCount++;
                        }
                    }
                }
                s_nModel = s_nModel + 1;
                /*
                 * A face model entered behind its parent: its alpha blocks,
                 * which were added at the low end of the parent's alpha
                 * group, move to the group's first slots, and the parent's
                 * blocks move down behind them. The test counts the blocks
                 * the view rule keeps, as the original's, and the move takes
                 * the left-out blocks along in their places.
                 */
                if (s_nAlphaGroup > 0 && s_aAlphaGroup[s_nAlphaGroup - 1].gameBlockCount > 0 && alphaBlockCount > 0 &&
                    alphaBlockCount < s_aAlphaGroup[s_nAlphaGroup - 1].gameBlockCount && s_nParent != 0 &&
                    parent != 0 && alphaParentAdded == 0 &&
                    (layout->fields.render_status & NML_RENDER_FACE_MODEL) != 0 && s_nAlphaGroup < NML_GROUP_LIMIT &&
                    alphaBlockCount <= NML_FACE_SAVE_MAX) {
                    int lowest = NML_BLOCK_MAIN_SLOTS - s_nBlocksAlpha;

                    copyCount = s_aAlphaGroup[s_nAlphaGroup - 1].blockCount - alphaSlotCount;
                    slots_rotate(lowest, alphaSlotCount + copyCount, alphaSlotCount);
                }
                /* The left-out blocks of a model without a group of their kind form one of their own
                 * apart, where the game's own view does not walk. */
                QuadwordCopy(&sortPos, &layout->fields.center);
                first = nmlModelBlockAt(model, 0);
                if (first->materialFlags & NML_BLOCK_MATERIAL_NAMED_PARTS) {
                    sortPos.z = 10000.0f;
                    sortPos.y = 10000.0f;
                    sortPos.x = 10000.0f;
                }
                if (alphaAdded == 0 && alphaSlotCount != 0 && alphaGroupDelta == 0) {
                    s_nBlocksAlpha -= alphaSlotCount;
                    s_nMixedBlocks -= alphaSlotCount;
                    entry_move_out(NML_BLOCK_MAIN_SLOTS - s_nBlocksAlpha - alphaSlotCount, alphaSlotCount, 1, layout,
                                   &sortPos);
                }
                if (nonAlphaAdded == 0 && nonAlphaSlotCount != 0 && nonAlphaGroupDelta == 0) {
                    s_nBlocks -= nonAlphaSlotCount;
                    s_nMixedBlocks -= nonAlphaSlotCount;
                    entry_move_out(s_nBlocks, nonAlphaSlotCount, 0, layout, &sortPos);
                }
                if (alphaAdded != 0 && (s_nParent == 0 || alphaParentAdded != 0) && s_nAlphaGroup < NML_GROUP_LIMIT) {
                    AlphaGroupSortEntry(&sortPos);
                    s_nAlphaGroup = s_nAlphaGroup + 1;
                }
                if (nonAlphaAdded != 0 && (s_nParent == 0 || nonAlphaParentAdded != 0)) {
                    s_nNonAlphaGroup = s_nNonAlphaGroup + 1;
                }
            }
        }
        break;
    }
    for (groupScan = 0; groupScan < s_nAlphaGroup; groupScan++) {
        if (s_aAlphaGroup[groupScan].flags & NML_GROUP_MAP) {
            s_nMapAlphaEntry = 1;
        }
    }
    x1_nmlModelClear();
}

/*
 * The part that nmlModelEntryEffect and nmlModelEntryCard share: the centre
 * from the placement, the frame copies, the two groups and the routing of
 * every block without clipping. card adds what the card entry does on top:
 * no highlight, and the light directions turned into the model's space. A
 * child entered with nmlModelSetParent adds its non-alpha blocks to the group
 * before the current one (the effect entry only).
 */
static void entry_simple(NmlModel *model, int card) {
    LayoutStore *layout;
    NmlModelBlock *block;
    int index;
    int alphaAdded;
    int nonAlphaAdded;
    int nonAlphaGroupDelta;
    Vector4 sortPos;
    Vector4 sphere;

    if (s_nModel < NML_MODEL_MAX && s_nGameBlocks + s_nGameBlocksAlpha + model->blockCount < NML_BLOCK_POOL_LAST) {
        x1_s_inLayout.fields.modelIndex = s_nModel;
        s_fSortOffset = s_fSortOffsetEntry;
        x1_s_inLayout.fields.model = model;
        zgs_vec_store(&x1_s_inLayout.fields.center,
                     zgs_vec_add_xyz(zgs_vec_load(&x1_s_inLayout.fields.center), zgs_vec_load(&model->entryTranslation)));
        _CurApplyMatrix(&x1_s_inLayout.fields.center.v, x1_s_inLayout.fields.place, &x1_s_inLayout.fields.center.v);
        x1_s_inLayout.fields.center.v.w = model->entryTranslation.w;
        x1_s_inLayout.fields.textureTransparency = 1.0f;
        x1_s_inLayout.fields.defaultBlockAlpha = 0.0f;
        x1_s_inLayout.fields.viewportAlpha[x1_s_inLayout.fields.window] = 0.0f;
        if (card) {
            x1_s_inLayout.fields.renderLevel |= 2;
            x1_xglMatrixReverse(x1_s_inLayout.fields.lightNormalMatrix, x1_s_inLayout.fields.lightNormalMatrix);
        }
        x1_s_inLayout.fields.weightedMatrices = entry_copy_matrices(model);
        x1_s_inLayout.fields.prorealOverride = 0;
        x1_s_inLayout.fields.clipMasks = entry_alloc_clip_masks(model);
        entry_bind_twins(model);
        layout = entry_copy_layout();
        if (layout == 0 || layout->fields.weightedMatrices == 0 || layout->fields.clipMasks == 0) {
            x1_nmlModelClear();
            return;
        }
        alphaAdded = 0;
        nonAlphaAdded = 0;
        s_apModelLayout[s_nModel] = layout;
        x1_key_note_entry(s_nModel, model, s_nParent);
        if (s_nAlphaGroup < NML_GROUP_LIMIT) {
            s_aAlphaGroup[s_nAlphaGroup].firstBlock = (short)(NML_BLOCK_MAIN_LAST - s_nBlocksAlpha);
            s_aAlphaGroup[s_nAlphaGroup].blockCount = 0;
            s_aAlphaGroup[s_nAlphaGroup].gameBlockCount = 0;
            s_aAlphaGroup[s_nAlphaGroup].sortDistance = 0.0f;
            s_aAlphaGroup[s_nAlphaGroup].owner.layout = layout;
            set_group_status(layout, &s_aAlphaGroup[s_nAlphaGroup].flags);
        }
        if (s_nNonAlphaGroup < NML_GROUP_LIMIT) {
            s_aNonAlphaGroup[s_nNonAlphaGroup].firstBlock = (short)s_nBlocks;
            s_aNonAlphaGroup[s_nNonAlphaGroup].blockCount = 0;
            s_aNonAlphaGroup[s_nNonAlphaGroup].gameBlockCount = 0;
            s_aNonAlphaGroup[s_nNonAlphaGroup].owner.layout = layout;
            set_group_status(layout, &s_aNonAlphaGroup[s_nNonAlphaGroup].flags);
        }
        for (index = 0; index < model->blockCount; index++) {
            block = nmlModelBlockAt(model, index);
            if (s_nGameBlocksAlpha + s_nGameBlocks < NML_BLOCK_POOL_LAST) {
                entry_block_sphere(&sphere, block, layout);
                if ((block->materialFlags & 6) != 0 || (layout->fields.render_status & NML_RENDER_TOUMEI) != 0 ||
                    is_parts_transparency(block) != 0) {
                    s_aAlphaGroup[s_nAlphaGroup].blockCount++;
                    s_aAlphaGroup[s_nAlphaGroup].gameBlockCount++;
                    alphaAdded = 1;
                    entry_store_block(NML_BLOCK_MAIN_LAST - s_nBlocksAlpha, block, index, 0, &sphere);
                    s_nBlocksAlpha++;
                    s_nGameBlocksAlpha++;
                }
                if ((block->materialFlags & 2) == 0 && (layout->fields.render_status & NML_RENDER_TOUMEI) == 0 &&
                    (block->materialFlags & 0x40004) != 0x40004 && is_parts_transparency(block) == 0) {
                    nonAlphaGroupDelta = (!card && s_nParent != 0) ? -1 : 0;
                    nonAlphaAdded = 1;
                    s_aNonAlphaGroup[s_nNonAlphaGroup + nonAlphaGroupDelta].blockCount++;
                    s_aNonAlphaGroup[s_nNonAlphaGroup + nonAlphaGroupDelta].gameBlockCount++;
                    entry_store_block(s_nBlocks, block, index, 0, &sphere);
                    s_nBlocks++;
                    s_nGameBlocks++;
                }
            }
        }
        s_nModel = s_nModel + 1;
        if (alphaAdded != 0 && s_nAlphaGroup < NML_GROUP_LIMIT) {
            QuadwordCopy(&sortPos, &layout->fields.center);
            AlphaGroupSortEntry(&sortPos);
            s_nAlphaGroup = s_nAlphaGroup + 1;
        }
        if (nonAlphaAdded != 0) {
            s_nNonAlphaGroup = s_nNonAlphaGroup + 1;
        }
    }
    x1_nmlModelClear();
}

/* Adds one effect model to the render lists, without the model check, the
 * parents' records, clipping or shadow setup. */
void x1_nmlModelEntryEffect(NmlModel *model) {
    entry_simple(model, 0);
}

/* Adds one card model to the render lists, with the same group handling as nmlModelEntryEffect. */
void x1_nmlModelEntryCard(NmlModel *model) {
    entry_simple(model, 1);
}

/*
 * Draws the ProReal passes for the non-alpha groups that the model can see.
 * Each block is culled against the model's bounds and plane before it is
 * added to the packet. Returns the last nmlPacketAddParts result.
 */
static int nmlModelRenderProreal(LayoutStore *model, int frame) {
    int groupIndex;
    int index;
    int result;
    Vector4 pointA;
    Vector4 pointB;
    Vector4 pointC;
    Vector4 pointD;
    Vector4 *worldMin;
    Vector4 *worldMax;
    StudioCamera *camera;

    groupIndex = 0;
    result = groupIndex;
    camera = x1_xglStudioSelectGetActiveCamera(model->fields.window);
    if (camera == 0) {
        return 0;
    }
    nml_emit_forget_block_state();
    for (groupIndex = 0; groupIndex < nml_non_alpha_group_count(); groupIndex++) {
        NmlBlockGroup *group = nml_non_alpha_group(groupIndex);
        int cube;
        int pass;
        int visible;

        if ((group->draw & NML_DRAW_OTHER) == 0) {
            continue;
        }
        visible = (group->flags & NML_GROUP_MAP) ? (model->fields.texMapMode & 1) : (model->fields.texMapMode & 2);
        if (visible == 0) {
            continue;
        }
        cube = nml_emit_filter_volume(&model->fields.proreal->bounds_min, &model->fields.proreal->bounds_max);
        pass = (model->fields.texMapMode & 0x40000) ? 1 : cube;
        if (model == group->owner.layout) {
            continue;
        }
        if ((group->flags & NML_GROUP_MAP) == 0) {
            Vector4 *bound = &group->owner.layout->fields.center.v;
            if (model->fields.proreal->bounds_max.x < bound->x || bound->z > model->fields.proreal->bounds_max.z ||
                bound->x < model->fields.proreal->bounds_min.x || bound->z < model->fields.proreal->bounds_min.z) {
                continue;
            }
            zgs_vec_store(&pointA,
                         zgs_vec_sub_xyz(zgs_vec_load(&model->fields.proreal->reference_point), zgs_vec_load(bound)));
            if (pointA.x * model->fields.proreal->plane_normal_x + pointA.z * model->fields.proreal->plane_normal_z <
                0.0f) {
                continue;
            }
        }

        /* Set up the GS state for one ProReal pass. */
        nml_emit_state_begin();
        nml_emit_texture_defaults();
        nml_emit_depth_write_off(1);
        nml_emit_target(x1_sRender.display_buffer_base, 0);
        if (pass != 0) {
            nml_emit_pixel_test(NML_TEST_DEPTH_GEQUAL | NML_TEST_ALPHA_ON | NML_TEST_ALPHA_FAIL_COLOR_ONLY);
        } else {
            nml_emit_pixel_test(NML_TEST_DEPTH_GEQUAL | NML_TEST_ALPHA_ON | NML_TEST_ALPHA_FAIL_COLOR_ONLY |
                                NML_TEST_DEST_ALPHA_ON | NML_TEST_DEST_ALPHA_ONE);
        }
        if (group->flags & NML_GROUP_MAP) {
            nml_emit_blend(model->fields.proreal->alpha);
        } else {
            nml_emit_blend(model->fields.proreal->alpha);
        }
        nml_emit_state_flush();
        nml_emit_strip_tags_standard(1, 1);

        /* Cull each block by its bounds, then add it to the packet. */
        for (index = group->firstBlock; index < group->firstBlock + group->blockCount; index++) {
            NmlModelBlockBounds *entry = (NmlModelBlockBounds *)s_apBlock[index];
            LayoutStore *layout = s_apModelLayout[s_aBlockLayout[index]];

            if ((s_aBlockDraw[index] & NML_DRAW_OTHER) == 0) {
                continue;
            }

            worldMin = &pointC;
            worldMax = &pointD;
            if (layout->fields.render_status & NML_RENDER_FACE_MODEL) {
                continue;
            }
            if (group->flags & NML_GROUP_MAP) {
                if (layout == s_inMapHandle.layout && model->fields.mapShadowPartCount != 0) {
                    if (!is_shadow_map_parts(model, entry->block.partId)) {
                        continue;
                    }
                } else if (entry->block.materialFlags & NML_BLOCK_MATERIAL_NAMED_PARTS) {
                    Vector4 *maxCorner = &pointB;
                    float *matrixRow = layout->fields.weightedMatrices[entry->block.matrixIndices[0] - 1].matrix[3];

                    zgs_vec_store(&pointA,
                                 zgs_vec_add_xyz(zgs_vec_load(&entry->bounds.boxMinOffset), zgs_vec_load(matrixRow)));
                    zgs_vec_store(maxCorner,
                                 zgs_vec_add_xyz(zgs_vec_load(&entry->bounds.boxMaxOffset), zgs_vec_load(matrixRow)));
                    if (model->fields.proreal->bounds_max.x < pointA.x ||
                        pointA.y > model->fields.proreal->bounds_max.y ||
                        pointA.z > model->fields.proreal->bounds_max.z ||
                        pointB.x < model->fields.proreal->bounds_min.x ||
                        pointB.y < model->fields.proreal->bounds_min.y ||
                        pointB.z < model->fields.proreal->bounds_min.z) {
                        continue;
                    }
                } else {
                    zgs_vec_store(worldMin, zgs_vec_add_xyz(zgs_vec_load(&layout->fields.model->boxMinOffset),
                                                          zgs_vec_load(&layout->fields.place[3])));
                    zgs_vec_store(worldMax, zgs_vec_add_xyz(zgs_vec_load(&layout->fields.model->boxMaxOffset),
                                                          zgs_vec_load(&layout->fields.place[3])));
                    if (model->fields.proreal->bounds_max.x < pointC.x ||
                        pointC.y > model->fields.proreal->bounds_max.y ||
                        pointC.z > model->fields.proreal->bounds_max.z ||
                        pointD.x < model->fields.proreal->bounds_min.x ||
                        pointD.y < model->fields.proreal->bounds_min.y ||
                        pointD.z < model->fields.proreal->bounds_min.z) {
                        continue;
                    }
                }
            }

            /* Add the block with the ProReal override set on its layout. */
            layout->fields.render_status |= NML_RENDER_PROREAL;
            layout->fields.prorealOverride = model->fields.proreal;
            /* The draw item names the receiver's own texture set: the original sent no set in
             * this pass, and the set of the last block drawn is another model's. */
            nml_emit_texture_set(layout);
            nml_emit_family(&entry->block, layout);
            nml_emit_texture_registers(&entry->block, layout);
            nml_emit_block_material(&entry->block, layout, 0, frame);
            result = nml_emit_block_matrices(&entry->block, layout, camera);
            if (result != 0) {
                break;
            }
            nml_emit_state_flush();
            nml_emit_block(&entry->block, layout, 1, 0);
            layout->fields.render_status &= ~NML_RENDER_PROREAL;
            layout->fields.prorealOverride = 0;
        }
        if (result != 0) {
            return result;
        }
    }
    return result;
}

/*
 * Renders the texture groups in range for the frame. Returns early when the
 * camera is missing or the owner's transparency is below the minimum;
 * otherwise draws each non-face layout, then its ProReal pass.
 */
static int nmlModelRenderTexture(NmlBlockGroup *range, int step, int frame) {
    LayoutStore *firstLayout;
    unsigned int capturedBase;
    int frameBase;
    int result = 0;
    StudioCamera *camera;
    LayoutStore *layout;
    NmlModelBlock *material;
    int index;

    capturedBase = x1_sRender.texture_buffer_base;
    camera = x1_xglStudioSelectGetActiveCamera(frame);
    if (camera != 0) {
        goto test_fov;
    }
    return 0;

render_body:
    nml_emit_state_begin();
    frameBase = capturedBase & 0xffff;
    nml_emit_depth_write_off(1);
    nml_emit_dest_alpha_mark(0);
    nml_emit_target(frameBase, 0);
    nml_emit_state_flush();
    nml_emit_filter_texture_clear(frameBase);
    nml_emit_state_begin();
    nml_emit_pixel_test(NML_TEST_DEPTH_ON | NML_TEST_DEPTH_ALWAYS | NML_TEST_ALPHA_ON | NML_TEST_ALPHA_FAIL_COLOR_ONLY);
    /* The upper 512 x 224 pixels of the texture area. */
    nml_emit_scissor(0x00df000001ff0000ULL);
    nml_emit_state_flush();
    nml_emit_strip_tags_standard(0, 0);
    if (s_nAnotherStudio != 0) {
        nml_emit_screen(camera);
    }

    index = range->firstBlock - step;
    while (index != range->firstBlock + range->blockCount * step - step) {
        index += step;
        if ((s_aBlockDraw[index] & NML_DRAW_OTHER) == 0) {
            continue;
        }
        material = s_apBlock[index];
        layout = s_apModelLayout[s_aBlockLayout[index]];
        if ((layout->fields.render_status & NML_RENDER_FACE_MODEL) == 0) {
            layout->fields.render_status |= NML_RENDER_TEXTURE_PASS;
            if (firstLayout == 0) {
                firstLayout = layout;
            }
            nml_emit_family(material, layout);
            result = nml_emit_block_matrices(material, layout, camera);
            if (result != 0) {
                break;
            }
            nml_emit_block(material, layout, 0, 0);
            layout->fields.render_status &= ~NML_RENDER_TEXTURE_PASS;
        }
    }

    if (result == 0) {
        if (firstLayout != 0) {
            nml_emit_filter_texture_fill(frameBase, firstLayout);
        }
        nml_emit_state_begin();
        nml_emit_scissor(nml_scissor_whole_picture());
        nml_emit_state_flush();
        if (firstLayout != 0) {
            result = nmlModelRenderProreal(firstLayout, frame);
        }
    }
    goto render_done;

test_fov:
    if (x1_textureTransparencyMin >= range->owner.layout->fields.textureTransparency) {
        goto render_done;
    }
    firstLayout = 0;
    goto render_body;

render_done:
    return result;
}

/* Draws the circle shadow for the first non-face model of the group. Returns 0 when the owner is not visible enough. */
static int nmlModelRenderCircle(const NmlBlockGroup *group, int pitch, int frame) {
    LayoutStore *owner;
    LayoutStore *model;
    int result;
    int index;
    int end;
    int ratio;

    model = 0;
    result = 0;
    owner = group->owner.layout;
    if (owner->fields.textureTransparency <= x1_circleViewLimitMin) {
        result = 0;
    } else {
        index = group->firstBlock - pitch;
        for (;;) {
            end = group->firstBlock + group->blockCount * pitch - pitch;
            if (index == end) {
                break;
            }
            index += pitch;
            if ((s_aBlockDraw[index] & NML_DRAW_OTHER) == 0) {
                model = 0;
                continue;
            }
            model = s_apModelLayout[s_aBlockLayout[index]];
            if ((model->fields.render_status & NML_RENDER_FACE_MODEL) != 0) {
                model = 0;
            } else {
                break;
            }
        }
        if (model != 0) {
            ratio = (int)((float)model->fields.texMapSize * model->fields.circleShadowScale);
            set_circle_shadow_ratio(ratio);
            nml_emit_circle_texture(&s_aCircleShadow, circleShadowRatioTable);
            result = nmlModelRenderProreal(model, frame);
        }
    }
    return result;
}

/* Creates the drop-shadow circle texture from the group's first non-face model. Always returns 0. */
static int nmlModelRenderDropCircle(const NmlBlockGroup *group, int pitch, StudioCamera *camera) {
    int index;
    int end;
    LayoutStore *model = 0;

    do {
        index = group->firstBlock - pitch;
        end = group->firstBlock + group->blockCount * pitch - pitch;
        while (index != end) {
            index += pitch;
            if ((s_aBlockDraw[index] & NML_DRAW_OTHER) == 0) {
                continue;
            }
            model = s_apModelLayout[s_aBlockLayout[index]];
            if ((model->fields.render_status & NML_RENDER_FACE_MODEL) == 0)
                break;
        }
    } while (0);

    set_circle_shadow_ratio((int)((float)model->fields.texMapSize * model->fields.circleShadowScale));
    nml_emit_circle_texture(&s_aCircleShadow, circleShadowRatioTable);
    nml_emit_drop_circle(model, camera);
    return 0;
}

/* Draws the drop-shadow pass for the non-face blocks of range, marking each layout with NML_RENDER_DROP_PASS while its
 * parts are added. */
static int nmlModelRenderDrop(NmlBlockGroup *range, int step, StudioCamera *screen, int mode) {
    int partsResult = 0;
    unsigned int index;
    NmlModelBlock *block;
    LayoutStore *layout;

    nml_emit_filter_dest_alpha_clear();
    nml_emit_state_begin();
    nml_emit_dest_alpha_mark(1);
    nml_emit_depth_write_off(1);
    nml_emit_blend(NML_BLEND_DEST_BY_SOURCE);
    nml_emit_pixel_test(NML_TEST_DEPTH_GEQUAL | NML_TEST_DEST_ALPHA_ON);
    nml_emit_strip_tags_standard(0, 1);
    nml_emit_state_flush();
    if (s_nAnotherStudio) {
        nml_emit_screen(screen);
    }
    do {
        index = range->firstBlock - step;
        while (index != range->firstBlock + range->blockCount * step - step) {
            index += step;
            if ((s_aBlockDraw[index] & NML_DRAW_OTHER) == 0) {
                continue;
            }
            block = s_apBlock[index];
            layout = s_apModelLayout[s_aBlockLayout[index]];
            if ((layout->fields.render_status & NML_RENDER_FACE_MODEL) == 0) {
                layout->fields.render_status |= NML_RENDER_DROP_PASS;
                nml_emit_family(block, layout);
                nml_emit_block_material(block, layout, 0, mode);
                partsResult = nml_emit_block_matrices(block, layout, screen);
                if (partsResult != 0) {
                    break;
                }
                nml_emit_block(block, layout, 0, 0);
                layout->fields.render_status &= ~NML_RENDER_DROP_PASS;
            }
        }
    } while (0);
    return partsResult;
}

/*
 * Flushes the non-alpha groups for one viewport. Groups that are ProReal or
 * culled, and groups outside the viewport's subwindow, are skipped. Returns the
 * first nonzero packet result, or 0.
 */
static int nmlModelFlushSubNonAlpha(int viewport, StudioCamera *camera) {
    int result;
    int group_index;
    int previous_tag;
    NmlModelBlock *material;
    int tag;

    nml_emit_forget_block_state();
    nml_emit_state_begin();
    nml_emit_pixel_test(NML_TEST_DEPTH_GEQUAL);
    nml_emit_depth_write_off(0);
    nml_emit_state_flush();

    group_index = 0;
    result = group_index;
    for (group_index = 0; group_index < nml_non_alpha_group_count(); group_index++) {
        NmlBlockGroup *group = nml_non_alpha_group(group_index);
        LayoutStore *layout;
        int block_index;

        previous_tag = -1;

        /* A culled model's group is left out where the view's test says so (nml_cull_census). */
        if ((group->flags & NML_GROUP_PROREAL) != 0 || (group->draw & NML_DRAW_GROUP) == 0) {
            continue;
        }

        nml_emit_target(x1_sRender.display_buffer_base, ((group->flags & NML_GROUP_STENCIL) == 0) ? s_nStencilVal : 0);
        nml_emit_dest_alpha_mark(group->flags & NML_GROUP_STENCIL);

        layout = s_apModelLayout[s_aBlockLayout[group->firstBlock]];
        {
            int subwindow = x1_g_aSubWindow[viewport];
            if (subwindow == 1) {
                if (viewport != layout->fields.window) {
                    continue;
                }
            } else if (subwindow == 2) {
                if (layout->fields.window != 0) {
                    continue;
                }
            }
        }

        nml_emit_fog(layout, viewport);
        nml_emit_fog_color(layout->fields.fogColor.color);
        {
            float viewportAlpha = layout->fields.viewportAlpha[viewport];
            nml_emit_blend(((unsigned long long)(int)(viewportAlpha * 128.0f) << 32) | NML_BLEND_FIXED_ADD);
        }
        nml_emit_state_flush();

        for (block_index = group->firstBlock; block_index < group->firstBlock + group->blockCount; block_index++) {
            /* The view's test, with the windows' culls of the original (nml_cull_census). */
            if ((s_aBlockDraw[block_index] & NML_DRAW_COLOR) == 0) {
                continue;
            }
            material = s_apBlock[block_index];
            layout = s_apModelLayout[s_aBlockLayout[block_index]];

            tag = (material->materialFlags & 1) |
                  (layout->fields.render_status & (NML_RENDER_GLOBAL_FOG | NML_RENDER_TEXMAP_TEXTURE | NML_RENDER_FOG));
            if (previous_tag != tag) {
                previous_tag = tag;
                nml_emit_strip_tags(material, layout, 0);
            }
            nml_emit_family(material, layout);
            if ((result = nml_emit_texture_set(layout)) != 0) {
                break;
            }

            nml_emit_texture_registers(material, layout);
            nml_emit_pixel_control(material, layout, viewport);
            nml_emit_state_flush();

            if ((material->materialFlags & NML_MATERIAL_REFLECT) &&
                (!(layout->fields.renderLevel & 0x10) || ((layout->fields.render_status & NML_RENDER_FACE_MODEL) &&
                                                          strstr(material->name, x1_eyeMaterialName) != 0))) {
                nml_emit_reflection_rotation(material, layout);
                nml_emit_reflection(material, layout);
            }

            nml_emit_block_material(material, layout, 0, viewport);
            if ((result = nml_emit_block_matrices(material, layout, camera)) != 0) {
                break;
            }
            nml_emit_block(material, layout, 0, 0);
        }
    }
    return result;
}

/*
 * Flushes the alpha groups for one viewport, walking each group's blocks in
 * reverse order. Returns the first nonzero packet result, or 0.
 */
static int nmlModelFlushSubAlpha(int viewport, StudioCamera *camera) {
    int result;
    int group_index;
    int previous_gif_flags;

    group_index = 0;
    result = group_index;
    nml_emit_forget_block_state();
    for (group_index = 0; group_index < s_nAlphaOrder; ++group_index) {
        NmlBlockGroup *group = s_apAlphaOrder[group_index];
        LayoutStore *filter_model;
        int display_base;
        int block_index;

        filter_model = 0;
        /* A culled model's group is left out where the view's test says so (nml_cull_census). */
        if ((group->flags & NML_GROUP_PROREAL) != 0 || (group->draw & NML_DRAW_GROUP) == 0) {
            continue;
        }
        if (result != 0) {
            break;
        }
        nml_emit_depth_write_off(0);
        nml_emit_blend(NML_BLEND_FIXED_ADD);
        nml_emit_target(x1_sRender.display_buffer_base, (group->flags & NML_GROUP_STENCIL) ? 0xffffff : s_nStencilVal);
        nml_emit_target_2(x1_sRender.display_buffer_base,
                          (group->flags & NML_GROUP_STENCIL) ? 0xffffff : s_nStencilVal);
        nml_emit_dest_alpha_mark(group->flags & NML_GROUP_STENCIL);
        nml_emit_dest_alpha_mark_2(group->flags & NML_GROUP_STENCIL);
        nml_emit_strip_tags_standard(1, 1);
        nml_emit_state_flush();
        nml_emit_forget_block_state();

        for (block_index = group->firstBlock; block_index > group->firstBlock - group->blockCount; --block_index) {
            LayoutStore *layout = s_apModelLayout[s_aBlockLayout[block_index]];
            NmlModelBlock *material = s_apBlock[block_index];

            /* The view's test, with the windows' culls of the original (nml_cull_census). */
            if ((s_aBlockDraw[block_index] & NML_DRAW_COLOR) == 0) {
                continue;
            }
            if (layout->fields.packetFilterFlags != 0) {
                filter_model = layout;
            }
            if (x1_g_aSubWindow[viewport] == 1) {
                if (viewport != layout->fields.window) {
                    continue;
                }
            } else if (x1_g_aSubWindow[viewport] == 2) {
                if (layout->fields.window != 0) {
                    continue;
                }
            }
            if ((layout->fields.weightedMatrices[material->partId].part.flags & 1) == 0 &&
                (material->materialFlags & 0x8000) == 0 && (layout->fields.render_status & NML_RENDER_ZWRITE) == 0) {
                continue;
            }
            if (material->materialFlags & 2) {
                continue;
            }
            nml_emit_family(material, layout);
            if (material->materialFlags & 4) {
                result = nml_emit_texture_set(layout);
                if (result != 0) {
                    break;
                }
                nml_emit_texture_registers(material, layout);
            }
            nml_emit_block_material(material, layout, 1, viewport);
            result = nml_emit_block_matrices(material, layout, camera);
            if (result != 0) {
                break;
            }
            nml_emit_pixel_control(material, layout, viewport | 0x30000);
            nml_emit_state_flush();
            nml_emit_block(material, layout, 1, 1);
        }

        if (filter_model != 0 && (filter_model->fields.packetFilterFlags & 2) != 0) {
            unsigned int filter_flags = filter_model->fields.packetFilterFlags;
            int *count_ptr = &s_nCount;
            filter_model->fields.packetFilterFlags = 2;
            nml_emit_filter(filter_model, *count_ptr);
            filter_model->fields.packetFilterFlags = filter_flags & ~2u;
        }
        if (result != 0) {
            break;
        }

        {
            if (group->flags & NML_GROUP_BACK_CLEAR) {
                nml_emit_filter_back_clear();
            }
            nml_emit_state_begin();
            nml_emit_depth_write_off(1);
            nml_emit_pixel_test(NML_TEST_DEPTH_GEQUAL);
            display_base = x1_sRender.display_buffer_base;
            if (group->flags & NML_GROUP_BACK_CLEAR) {
                display_base = x1_sRender.flip_base;
            }
            previous_gif_flags = -1;
            nml_emit_target((unsigned short)display_base, (group->flags & NML_GROUP_STENCIL) ? 0 : s_nStencilVal);
            nml_emit_target_2((unsigned short)display_base, (group->flags & NML_GROUP_STENCIL) ? 0 : s_nStencilVal);
            nml_emit_dest_alpha_mark(group->flags & NML_GROUP_STENCIL);
            nml_emit_dest_alpha_mark_2(group->flags & NML_GROUP_STENCIL);
            nml_emit_state_flush();

            for (block_index = group->firstBlock; block_index > group->firstBlock - group->blockCount; --block_index) {
                LayoutStore *layout = s_apModelLayout[s_aBlockLayout[block_index]];
                NmlModelBlock *material = s_apBlock[block_index];
                unsigned int flags;
                unsigned int render_status;

                /* The view's test, with the windows' culls of the original (nml_cull_census). */
                if ((s_aBlockDraw[block_index] & NML_DRAW_COLOR) == 0) {
                    continue;
                }
                if (x1_g_aSubWindow[viewport] == 1) {
                    if (viewport != layout->fields.window) {
                        continue;
                    }
                } else if (x1_g_aSubWindow[viewport] == 2) {
                    if (layout->fields.window != 0) {
                        continue;
                    }
                }

                if (layout->fields.packetFilterFlags != 0) {
                    filter_model = layout;
                }
                if (filter_model == 0 && (group->flags & NML_GROUP_BACK_CLEAR) != 0) {
                    filter_model = layout;
                }

                render_status = layout->fields.render_status;
                flags = (material->materialFlags & 1) |
                        (render_status & (NML_RENDER_GLOBAL_FOG | NML_RENDER_TEXMAP_TEXTURE | NML_RENDER_FOG));
                if (render_status & NML_RENDER_FOG_CANCEL) {
                    flags &= ~(render_status & (NML_RENDER_GLOBAL_FOG | NML_RENDER_FOG));
                }
                nml_emit_family(material, layout);
                if (previous_gif_flags != flags) {
                    previous_gif_flags = flags;
                    nml_emit_strip_tags(material, layout, 1);
                }
                result = nml_emit_texture_set(layout);
                if (result != 0) {
                    break;
                }
                nml_emit_texture_registers(material, layout);
                if (flags & (NML_RENDER_GLOBAL_FOG | NML_RENDER_FOG)) {
                    nml_emit_fog(layout, viewport);
                    nml_emit_fog_color(layout->fields.fogColor.color);
                }
                if ((material->materialFlags & NML_MATERIAL_REFLECT) != 0 &&
                    ((layout->fields.renderLevel & 0x10) == 0 ||
                     ((layout->fields.render_status & NML_RENDER_FACE_MODEL) != 0 &&
                      strstr(material->name, x1_eyeMaterialName) != 0))) {
                    nml_emit_reflection_rotation(material, layout);
                }
                nml_emit_block_material(material, layout, 0, viewport);
                result = nml_emit_block_matrices(material, layout, camera);
                if (result != 0) {
                    break;
                }
                nml_emit_pixel_control(material, layout, viewport | 0x10000);
                if (material->materialFlags & NML_MATERIAL_BLEND_ADD) {
                    nml_emit_blend(NML_BLEND_ADD);
                } else if (material->materialFlags & NML_MATERIAL_BLEND_SUB) {
                    nml_emit_blend(NML_BLEND_SUBTRACT);
                } else {
                    nml_emit_blend(layout->fields.alpha);
                }
                nml_emit_state_flush();
                if ((material->materialFlags & NML_MATERIAL_REFLECT) != 0 &&
                    ((layout->fields.renderLevel & 0x10) == 0 ||
                     ((layout->fields.render_status & NML_RENDER_FACE_MODEL) != 0 &&
                      strstr(material->name, x1_eyeMaterialName) != 0))) {
                    nml_emit_reflection(material, layout);
                }
                nml_emit_block(material, layout, 1, 0);
            }
        }

        if (group->flags & NML_GROUP_BACK_CLEAR) {
            nml_emit_filter_flat(filter_model);
        }
        if (s_nUseStealth != 0) {
            nml_emit_filter_dest_alpha_clear();
        }
        if (filter_model != 0) {
            nml_emit_filter(filter_model, s_nCount);
        }
        if (result != 0) {
            break;
        }
        if ((group->flags & NML_GROUP_MAP) != 0 && viewport == 0 && s_nUseStealth != 0 && s_nMapAlphaEntry != 0) {
            nml_emit_filter_capture(x1_sRender.display_buffer_base);
        }
        if (result != 0) {
            break;
        }
    }
    return result;
}

/*
 * Draws one viewport: sets its camera screen and scissor, then the non-alpha
 * groups, the texture, circle and drop groups, the alpha groups and the direct
 * data for that viewport.
 */
static int nmlModelFlushSub(int viewport) {
    int result;
    StudioCamera *camera;
    int index;
    int result_clear;

    camera = x1_xglStudioSelectGetActiveCamera(viewport);
    if (camera == 0) {
        return 0;
    }
    s_flush.viewport = viewport;
    nml_cull_census(viewport, camera);
    if (viewport == 0) {
        nml_shadow_casters(viewport, camera);
    }
    nml_emit_screen(camera);
    nml_emit_state_begin();
    nml_emit_scissor(((u64)(int)SCISSOR_F(camera, 0) | ((u64)(int)SCISSOR_F(camera, 1) << 32)) |
                     (((u64)((int)SCISSOR_F(camera, 3) - 1) << 48) | ((u64)((int)SCISSOR_F(camera, 2) - 1) << 16)));
    nml_emit_scissor_2(((u64)(int)SCISSOR_F(camera, 0) | ((u64)(int)SCISSOR_F(camera, 1) << 32)) |
                       (((u64)((int)SCISSOR_F(camera, 3) - 1) << 48) | ((u64)((int)SCISSOR_F(camera, 2) - 1) << 16)));
    nml_emit_state_flush();
    if (viewport != 0) {
        nml_emit_screen_clear();
        if (s_nAnotherStudio == 0) {
            return 0;
        }
    }
    /* Non-alpha groups first; direct data is sent only for viewport 0. */
    result = nmlModelFlushSubNonAlpha(viewport, camera);
    if (result == 0 && viewport == 0) {
        for (index = 0; index < s_nDirect; index++) {
            NmlDirectRecord *record = &s_aDirect[index];
            if (record->attribute == 1) {
                result = nml_emit_direct(record);
                if (result != 0) {
                    break;
                }
            }
        }
    }
    nml_emit_forget_block_state();
    result_clear = (result == 0);
    if (result_clear) {
        nml_emit_filter_dest_alpha_clear();
        index = result;
        for (; index < nml_non_alpha_group_count(); index++) {
            NmlBlockGroup *group = nml_non_alpha_group(index);
            unsigned int flags = group->flags;
            if ((group->draw & NML_DRAW_OTHER) == 0) {
                continue;
            }
            if (flags & NML_GROUP_TEXTURE) {
                result = nmlModelRenderTexture(group, 1, viewport);
                if (result != 0) {
                    break;
                }
                continue;
            }
            if (flags & NML_GROUP_CIRCLE) {
                result = nmlModelRenderCircle(group, 1, viewport);
                if (result != 0) {
                    break;
                }
                continue;
            }
            if (flags & NML_GROUP_DROP_CIRCLE) {
                result = nmlModelRenderDropCircle(group, 1, camera);
                if (result != 0) {
                    break;
                }
                continue;
            }
            if (flags & NML_GROUP_DROP) {
                result = nmlModelRenderDrop(group, 1, camera, viewport);
                if (result != 0) {
                    break;
                }
            }
            if (result != 0) {
                break;
            }
        }
        {
            int callback_mode = -1;
            for (index = 0; index < s_nAlphaOrder && result == 0; index++) {
                NmlBlockGroup *group = s_apAlphaOrder[index];
                if ((group->draw & NML_DRAW_OTHER) == 0) {
                    continue;
                }
                if (group->flags & NML_GROUP_TOUMEI) {
                    if (group->flags & NML_GROUP_TEXTURE) {
                        result = nmlModelRenderTexture(group, callback_mode, viewport);
                        if (result != 0) {
                            break;
                        }
                        continue;
                    } else if (group->flags & NML_GROUP_CIRCLE) {
                        result = nmlModelRenderCircle(group, callback_mode, viewport);
                        if (result != 0) {
                            break;
                        }
                        continue;
                    } else if (group->flags & NML_GROUP_DROP_CIRCLE) {
                        result = nmlModelRenderDropCircle(group, callback_mode, camera);
                        if (result != 0) {
                            break;
                        }
                        continue;
                    } else if ((group->flags & NML_GROUP_DROP) == 0) {
                        continue;
                    } else {
                        result = nmlModelRenderDrop(group, callback_mode, camera, viewport);
                        if (result != 0) {
                            break;
                        }
                        continue;
                    }
                }
            }
        }
        if (result == 0) {
            if (viewport == 0 && s_nEffectWrite == 0) {
                nml_emit_state_begin();
                nml_emit_depth_write_off(0);
                nml_emit_pixel_test(NML_TEST_DEPTH_GEQUAL);
                nml_emit_target(x1_sRender.display_buffer_base, 0);
                nml_emit_state_flush();
                x1_sefDrawEffect();
            }
        }
        if (result == 0) {
            if (viewport == 0 && s_nUseStealth != 0 && s_nMapAlphaEntry == 0) {
                nml_emit_filter_capture(x1_sRender.display_buffer_base);
            }
        }
        if (result == 0) {
            nml_emit_state_begin();
            nml_emit_pixel_test(NML_TEST_DEPTH_GEQUAL);
            nml_emit_state_flush();
            nml_emit_filter_dest_alpha_clear();
            nml_emit_forget_texture_set();
            result = nmlModelFlushSubAlpha(viewport, camera);
            if (result == 0) {
                for (index = 0; index < s_nDirect; index++) {
                    NmlDirectRecord *record = &s_aDirect[index];
                    if ((record->attribute == 2 && viewport == 0) || record->attribute - 3 == viewport) {
                        result = nml_emit_direct(record);
                        if (result != 0) {
                            break;
                        }
                    }
                }
            }
        }
    }
    nml_emit_state_begin();
    nml_emit_scissor(nml_scissor_whole_picture());
    nml_emit_scissor_2(nml_scissor_whole_picture());
    nml_emit_state_flush();
    nml_emit_forget_texture_set();
    return result;
}

void x1_nmlModelConstruct(void) {
    CONSTRUCT_MODELSYSTEM();
    CONSTRUCT_CIRCLR_SHADOW();
    CONSTRUCT_BACK_BUFFER();
    CONSTRUCT_ALPHA_GROUP();
    CONSTRUCT_PARENT_BUF();
    CONSTRUCT_MAP_HANDLE();
    CONSTRUCT_FADE_CONTROL(&s_inFadeIn);
    CONSTRUCT_FADE_CONTROL(&s_inFadeOut);
    CONSTRUCT_FADE_CONTROL(&s_inActiveFadeIn);
    CONSTRUCT_FADE_CONTROL(&s_inActiveFadeOut);
    x1_nmlModelClear();
    x1_s_inLayout.fields.render_status = 0;
}

void x1_nmlModelInit(void) {
    INIT_MODELSYSTEM();
    INIT_BACK_BUFFER();
    INIT_ALPHA_GROUP();
    INIT_PARENT_BUF();
    INIT_MAP_HANDLE();
    x1_nmlModelClear();
    x1_s_inLayout.fields.render_status = 0;
    s_inBackBuffer[NML_BACK_MOVIE_CROSS_FADE] = 30;
}

void x1_nmlModelClear(void) {
    x1_CLEAR_LAYOUT_MODEL(&x1_s_inLayout);
    CLEAR_PROREAL(s_inProReal);
    CLEAR_MAP_HANDLE();
    CLEAR_MODEL_ENTRY();
}

/*
 * Renders the frame: sets the back-buffer and GS state, sorts the alpha groups,
 * draws the main viewport and the sub-windows, then advances the back-buffer
 * and fade timers.
 */
void x1_nmlModelFlush(void) {
    int result = 0;
    int group_index;
    int subwindow_index;
    unsigned int game_flags;

    if (s_nRenderCancel == 0) {
        int back_buffer_mode = s_inBackBuffer[5];
        switch (back_buffer_mode) {
        case 0:
            if (s_inBackBuffer[1] > 0 && s_inBackBuffer[8] == 0) {
                s_nRenderCancel = 1;
            }
            break;
        case 1: s_nRenderCancel = back_buffer_mode; break;
        }
    }

    /* The game's own notions of a camera cut, for the scene views of this flush: the original's
     * jump test of the main camera since the last flush, a cancelled main view, and the frozen
     * or captured picture of the back buffer. */
    if (main_camera_warp() == 2 || s_nRenderCancel != 0 || s_inBackBuffer[0] != 0 || s_inBackBuffer[5] == 1) {
        x1_frame_camera_cut();
    }
    AlphaGroupSort();
    AlphaGroupLastEntry();
    nml_alpha_sort_presented();
    nml_alpha_order();
    X1_PICK_TAG(X1_PICK_TAG_MODELS);
    nml_flush_begin();
    zr_scene_note_culled(s_flush.frame, s_nCulledModels, s_nCulledBlocks);
    nml_emit_family_reset();
    nml_emit_state_begin();
    nml_emit_depth_write_off(0);
    nml_emit_depth_write_off_2(1);
    nml_emit_dest_alpha_mark(0);
    nml_emit_dest_alpha_mark_2(0);
    nml_emit_pixel_test(NML_TEST_DEPTH_GEQUAL);
    nml_emit_pixel_test_2(NML_TEST_DEPTH_GEQUAL);
    nml_emit_target(x1_sRender.display_buffer_base, 0);
    nml_emit_target_2(x1_sRender.display_buffer_base, 0);
    nml_emit_blend_2(((u64)0x80 << 32) | NML_BLEND_FIXED_ADD);
    nml_emit_state_flush();

    /* The count is one of logic frames: shapes and filters that swing by it keep their pace. */
    if (s_nPause == 0 && x1_StepDrawTick && !x1_StepDrawRun) {
        ++s_nCount;
    }
    game_flags = x1_GameLoopState.flags;
    if (game_flags & 0x01000000) {
        s_nStencilVal = 0;
    } else {
        s_nStencilVal = (int)0x80000000u;
    }
    for (subwindow_index = 1; subwindow_index < 4; ++subwindow_index) {
        if (x1_g_aSubWindow[subwindow_index] != 0) {
            s_nAnotherStudio = 1;
        }
    }

    /* Main viewport first, then the sub-windows. */
    if (s_nRenderCancel == 0) {
        result = nmlModelFlushSub(0);
    }
    if (result == 0 && s_nEffectWrite == 1 && s_nRenderCancel == 0) {
        nml_emit_state_begin();
        nml_emit_depth_write_off(0);
        nml_emit_pixel_test(NML_TEST_DEPTH_GEQUAL);
        nml_emit_target(x1_sRender.display_buffer_base, 0);
        nml_emit_state_flush();
        x1_sefDrawEffect();
    }
    if (result == 0 && s_nUseGnosys != 0) {
        nml_emit_filter_capture(x1_sRender.display_buffer_base);
    }
    if (result == 0 && s_nRenderCancel == 0) {
        for (group_index = 1; group_index < 4; ++group_index) {
            if (x1_g_aSubWindow[group_index] != 0) {
                result = nmlModelFlushSub(group_index);
                if (result != 0) {
                    break;
                }
            }
        }
    }

    /* Advance the back-buffer timers, then capture the buffer when one is requested. The
     * timers count logic frames: a frame drawn between two logic frames draws the kept picture
     * at the blend of the moment it reaches (nmlBackBufferBetween). */
    if (!x1_StepDrawTick || x1_StepDrawRun) {
        nmlBackBufferBetween();
    } else {
        sBackDrawnMode = -1;
        if (s_inBackBuffer[3] != 0 && --s_inBackBuffer[3] == 0) {
            s_inBackBuffer[0] = 1;
            s_inBackBuffer[1] = s_inBackBuffer[2];
        }
        if (s_inBackBuffer[0] != 0) {
            int display_buffer = (short)x1_sRender.display_buffer_base;
            s_inBackBuffer[0] = 0;
            if (s_inBackBuffer[4] >= 0) {
                display_buffer = (short)s_inBackBuffer[4];
            }
            nml_emit_filter_capture((unsigned short)display_buffer);
        }
        nmlBackBufferTick();
    }

    x1_nmlModelFadeDoit();
    nml_emit_state_begin();
    nml_emit_texture_defaults();
    nml_emit_texture_wrap(0);
    nml_emit_depth_write_off(0);
    nml_emit_pixel_test(NML_TEST_DEPTH_GEQUAL);
    nml_emit_blend(((u64)0x80 << 32) | NML_BLEND_NORMAL);
    nml_emit_target(x1_sRender.display_buffer_base, 0);
    nml_emit_state_flush();
    if (result != 0 || x1_g_nPacketOver != 0) {
        x1_sRender.render_status = 1;
    }
    x1_g_nPacketOver = 0;
    s_nRenderCancelOld = s_nRenderCancel;
    if (s_nRenderCancel > 0) {
        --s_nRenderCancel;
    } else {
        s_nRenderCancel = 0;
    }
    nml_flush_end();
    X1_PICK_TAG(X1_PICK_TAG_NONE);
    x1_nmlModelFlushClear();
}

void x1_nmlModelFlushClear(void) {
    FLUSH_MODELSYSTEM();
    FLUSH_ALPHA_GROUP();
    FLUSH_MAP_HANDLE();
    FLUSH_PARENT_BUF();
    FLUSH_BACK_BUFFER();
    x1_nmlModelClear();
}

/*
 * The program family of a block under a layout. The pass bits of the render
 * status come first: the silhouette pass, the projected texture pass, the
 * drop shadow pass. Outside those a model with point lights takes the point
 * light families, except a block of the map layout without normal indices
 * (material flag 0x10 without 0x10000), which has no normals to light. The
 * skin bit of the block picks the skinned family.
 */
int x1_nmlModelBlockFamily(const NmlModelBlock *block, const LayoutStore *layout) {
    u32 status = layout->fields.render_status;

    if (status & NML_RENDER_TEXTURE_PASS) {
        return NML_FAMILY_TEX_ENV;
    }
    if (status & NML_RENDER_PROREAL) {
        return NML_FAMILY_PROREAL;
    }
    if (status & NML_RENDER_DROP_PASS) {
        return NML_FAMILY_DROP;
    }
    if (status & (NML_RENDER_GLOBAL_POINT_LIGHT | NML_RENDER_POINT_LIGHT)) {
        if (block->flags & 1) {
            return NML_FAMILY_ADD_ENV;
        }
        if ((block->materialFlags & 0x10010) == 0x10) {
            return NML_FAMILY_PLAIN;
        }
        return NML_FAMILY_ADD;
    }
    return (block->flags & 1) ? NML_FAMILY_ENV : NML_FAMILY_PLAIN;
}

/* ---- The entry side's records, for tests and tools ---- */

int x1_nmlModelEntryCount(void) {
    return s_nModel;
}

const LayoutStore *x1_nmlModelEntryLayout(int modelIndex) {
    if (modelIndex < 0 || modelIndex >= s_nModel) {
        return 0;
    }
    return s_apModelLayout[modelIndex];
}

int x1_nmlModelGroupCount(int alpha) {
    return alpha ? s_nAlphaGroup : s_nNonAlphaGroup;
}

int x1_nmlModelGroupInfo(int alpha, int groupIndex, NmlEntryGroupInfo *out) {
    const NmlBlockGroup *group;

    if (groupIndex < 0 || groupIndex >= x1_nmlModelGroupCount(alpha)) {
        return -1;
    }
    group = alpha ? &s_aAlphaGroup[groupIndex] : &s_aNonAlphaGroup[groupIndex];
    out->firstSlot = group->firstBlock;
    out->blockCount = group->blockCount;
    out->gameBlockCount = group->gameBlockCount;
    out->sortDistance = group->sortDistance;
    out->flags = group->flags;
    out->layout = group->owner.layout;
    return 0;
}

int x1_nmlModelOutGroupCount(int alpha) {
    return alpha ? s_nOutAlphaGroup : s_nOutNonAlphaGroup;
}

int x1_nmlModelOutGroupInfo(int alpha, int groupIndex, NmlEntryGroupInfo *out) {
    const NmlBlockGroup *group;

    if (groupIndex < 0 || groupIndex >= x1_nmlModelOutGroupCount(alpha)) {
        return -1;
    }
    group = alpha ? &s_aOutAlphaGroup[groupIndex] : &s_aOutNonAlphaGroup[groupIndex];
    out->firstSlot = group->firstBlock;
    out->blockCount = group->blockCount;
    out->gameBlockCount = group->gameBlockCount;
    out->sortDistance = group->sortDistance;
    out->flags = group->flags;
    out->layout = group->owner.layout;
    return 0;
}

int x1_nmlModelSlotInfo(int slot, NmlEntrySlotInfo *out) {
    if (slot < 1 || slot > NML_BLOCK_OUT_LAST || (slot >= s_nBlocks && slot <= NML_BLOCK_MAIN_LAST - s_nBlocksAlpha) ||
        (slot >= NML_BLOCK_MAIN_SLOTS + s_nOutBlocks && slot <= NML_BLOCK_OUT_LAST - s_nOutBlocksAlpha)) {
        return -1;
    }
    out->block = s_apBlock[slot];
    out->blockIndex = s_aBlockIndex[slot];
    out->modelIndex = s_aBlockLayout[slot];
    out->layout = s_apModelLayout[s_aBlockLayout[slot]];
    out->family = x1_nmlModelBlockFamily(out->block, out->layout);
    out->cull = s_aBlockCull[slot];
    return 0;
}

int x1_nmlModelLastEntryCount(void) {
    return s_nBlocksAlphaLast;
}

void x1_nmlModelGroupSort(void) {
    AlphaGroupSort();
}

int x1_nmlModelGroupSetDistances(const float *distances, int count) {
    int index;

    if (count > NML_GROUP_LIMIT) {
        count = NML_GROUP_LIMIT;
    }
    for (index = 0; index < count; index++) {
        memset(&s_aAlphaGroup[index], 0, sizeof(s_aAlphaGroup[index]));
        s_aAlphaGroup[index].firstBlock = (short)index;
        s_aAlphaGroup[index].sortDistance = distances[index];
    }
    s_nAlphaGroup = count;
    return count;
}

void x1_nmlModelGroupLastEntry(void) {
    AlphaGroupLastEntry();
}

int x1_nmlModelBackBufferWord(int index) {
    if (index < 0 || index >= 10) {
        return 0;
    }
    return s_inBackBuffer[index];
}

const LayoutStore *x1_nmlModelInputLayout(void) {
    return &x1_s_inLayout;
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
const DoublewordAlignedVector4 x1_proRealOrigin = {0.0f, 0.0f, 1000.0f, 1.0f};

const char x1_magicCarpetComeName[16] = "MagicCarpetCome";

const DoublewordAlignedVector4 x1_circleScaleVector = {.x = 64.0f, .y = -64.0f, .z = 8000.0f, .w = 1.0f};

const DoublewordAlignedVector4 x1_circleCenterVector = {.x = 64.0f, .y = 64.0f, .z = 1.0f, .w = 1.0f};

const DoublewordAlignedVector4 x1_circleOffsetVector = {.x = 2048.0f, .y = 2048.0f, .z = 0.0f, .w = 1.0f};

const NmlVector4Overlay x1_mapScaleVector = {.v = {.x = 128.0f, .y = -128.0f, .z = 8000.0f, .w = 1.0f}};

const NmlVector4Overlay x1_mapCenterVector = {.v = {.x = 256.0f, .y = 224.0f, .z = 1.0f, .w = 1.0f}};

const NmlVector4Overlay x1_mapOffsetVector = {.v = {.x = 2045.5f, .y = 2046.0f, .z = 0.0f, .w = 1.0f}};
