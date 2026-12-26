/*
 * The packet code of the model library, on the render services.
 *
 * The original built the frame's packet here: it sent each model's values to the memory of the
 * vertex program (matrices, lights, the part's style, the joint matrices), uploaded the texture
 * set of the part's layer, wrote register values for the pass and then pointed the vector
 * interface at the part's vertex stream inside the model file. The module keeps the calls and
 * their order. Each one records what it would have sent, and pxyDrawPartData hands one draw
 * item to the scene renderer: the part's block of the model's twin, drawn with the matrices,
 * lights and state recorded for it.
 *
 * The vertex program chose the state of each material batch of a part's stream (tests, depth
 * write, blending, fog) from the values sent for the model. The item carries one state per
 * material of the twin. Its lit routines are drawn with the light program light_program chooses for the vertex
 * program, its vertex colour routine with the global colour as the multiply colour.
 *
 * The programs chose a routine per material kind (material_program): the lit programs the lit
 * routine, the highlight in the strip, and the routines with a second strip (a highlight, a second
 * texture or an environment map) drawn over the first with the second register set of the
 * rasteriser. The vertex colour program its plain routine and the environment map. Each material
 * scrolled its texture coordinates by values of the model's track table (material_scroll).
 *
 * The shadows: the circle shadows (draw mode 2) and the projected shadows (draw modes 1, 4 and 5)
 * are drawn as the original drew them (see their sections below). With the render services' own
 * shadows (video.shadows = dynamic) the casters go into the frame's shadow pass instead.
 *
 * The passes into the work page, the water's reflection picture (draw mode 1) and the glowing parts (draw mode 2), draw
 * into the page of the effects (x3_pxyWorkPassOpen).
 *
 * The parts of style 6 (a model with header flag 0x400, or drawn with mode bit 2 in Episode III) read a capture of
 * the picture at the place of a point near each vertex (screen_sampled_part).
 *
 * The embossed routines of the lit programs' kinds 9 and 12 (ZR_MATERIAL_PROGRAM_EMBOSS) draw from
 * the three vectors per vertex that the converter keeps in the model twin. No model file of
 * Episode III has a material of these kinds.
 *
 * A model drawn with the untextured strip templates (x3_pxyPacketUploadGifTemplates) draws its parts without
 * textures.
 *
 * The break-up program (a model with status bit 0x8000, see x3_pxySetBreakup) is drawn by the
 * scene renderer's break-up (ZrBreakUp, break_up_item below): the part's strips taken apart into loose
 * triangles that turn, drift and fall behind the model's plane.
 */
#include "common.h"
#include "main/xgl_thread.h"
#include "shared.h"
#include "main/pxy_packet_state.h"
#include "gs.h"
#include "main/nml_model_set.h"
#include "main/gameLoop.h"
#include "main/xenoActor.h"
#include "main/xgl_2.h"
#include "main/xgl_camera.h"
#include "main/xgl_matrix_stack.h"

void x3_xglMatrixMul(Matrix4 destination, Matrix4 left, Matrix4 right);
void x3_xglMatrixInverse(Matrix4 destination, Matrix4 source);
/* The camera's part of a scene view (the camera module, as Episode II's x2_xglCameraViewParams). */
#include "main/xgl_light.h"
#include "main/cur_matrix_asm.h"
#include "x3_gs_page.h"
#include "x3_picture.h"
#include "x3_draw.h"
#include "main/xgl_render.h"
#include "main/xgl_studio.h"
#include "x3_frame.h"
#include "x3_models.h"
#include "x3_nml.h"
#include "x3_freecam.h"
#include "zohar/zdbg_freecam.h"
#include "zohar/zlog.h"
#include "zohar/zr_scene.h"
#include "x3_options.h"
#include <stdlib.h>

/* The camera's part of a scene view (the camera module, as Episode II's x2_xglCameraViewParams). */
void x3_xglCameraViewParams(const XglCamera *camera, unsigned int id, ZrViewParams *view);

/* The reflection matrix and the words packed into its last column and row. */
typedef union PxyBreakMatrix {
    Matrix4 rows;
    int words[4][4];
} PxyBreakMatrix;

/* Static block of the break-up state (.bss 0x9899F0-0x989A50): the colour vector, the break-up matrix,
 * then the cleared vector and the rotation angle. */
typedef struct PxyBreakBlock {
    Vector4 colour; /* +0x00 pxyBreakBlock.colour (colorScale copy) */
    /* +0x10 break-up matrix (xglMatrixStackSave target). PxyPacketUploadMatrices fills its last column with the
     * blend, shade and mode words and its last row with the position vector and the flag. */
    PxyBreakMatrix matrix;
    int zeroVec[3]; /* +0x50 cleared by pxyPacketResetRotation */
    float angle;    /* +0x5C reflection rotation angle */
} PxyBreakBlock;

static PxyBreakBlock pxyBreakBlock;

int x3_pxyCachedCameraArg = 0;
int x3_pxySecondPass = 0;
XglCamera *x3_pxyCachedCamera = 0;
int x3_xglPacketMode = -1;
int x3_gPxySelectedPartStyle = 0;
int x3_pxyPacketCount = 0;
int x3_pxyTexturesOff = 0;
int x3_gPxyBlackFogFlag = 0;
int x3_pxyPacketPending = 0;
int x3_pxyAlphaRef = 117;
int x3_pxyRotationPaused = 0;
static int x3_pxyModeThreeEnabled;
static int x3_pxyModeFourEnabled;
static int x3_gPxyLastUploadMode;
static PxyPacket *x3_pxyUploadedPacket;
static struct {
    PxyPacket *packet;
    const void *jointMatrices;
    int matrixIndex;
    unsigned int serial;
    const float *bones;
    int boneCount;
} x3_pxyBoneCache;
static struct {
    unsigned int serial;
    const PxyPacket *actor_packet;
    const PxyPacket *actor_root;
    int is_actor;
    const PxyPacket *casts_packet;
    const PxyPacket *casts_root;
    int casts_mark_count;
    int casts;
} packet_prop_cache;
static TxyBlock *x3_pxyTextureTableCache;
static int x3_pxyTextureChannelCache = -1;

PxyDrawWork x3_pxyDrawWork;

/* The original's names for the packet and the part being drawn. */
#define CURRENT_PXY (x3_pxyDrawWork.packet)
#define CURRENT_PART (x3_pxyDrawWork.part)

/* One of the two sets of pass values the original kept: its strips chose one by their tag. */
typedef struct PxyPassValues {
    u32 target;     /* the picture buffer drawn into */
    u32 write_mask; /* bits of a pixel that are not written */
    int depth_masked;
    int alpha_correction;
    int alpha_test, alpha_method, alpha_reference, alpha_fail;
    int dest_test, dest_mode;
    int depth_test, depth_method;
} PxyPassValues;

/* What the calls of one part recorded for its draw item. */
static struct {
    PxyPassValues pass[3]; /* by context, 1 and 2 */
    int view_open;         /* a scene view is open for view_camera */
    int view_camera;
    Matrix4 part_matrix;  /* the part's space to the world */
    ZrLightParams lights; /* the lights of the vertex program, in the space it took them in */
    const float *bones;   /* entry 0 the part's own, then the joint matrices sent for the part */
    int bone_count;
    /* The six test words and the depth write masks of the model (pxyPacketUploadModelState): the
     * vertex program chose one test word and one mask for each material. */
    u32 test[6];
    int depth_mask[6];
    /* The flag word of the vertex program and the values sent with it (pxyPacketUploadFlagsAndFade). */
    u32 flag_bits;
    int fog_level; /* the fog value times 16 */
    float alpha, scale, fade;
    /* The fog distances of the vertex colour program, sent with the state of a model with fog and
     * kept for the models after it until the next such model (pxyPacketUploadModelState). */
    float fog_params[4];
    int style_level; /* the part's face test (pxyPacketUploadPartStyle) */
    int lit_only;    /* the part style word 1: every material kind drawn with the lit routine */
    /* The receiver words of a projected shadow (pxyEmitShadowReceiver): the light's direction and the
     * shadow's centre in the part's space, the scale of the distance, draw mode 4, and pxyFlags 0x20000. */
    float receiver_drop[8];
    float receiver_scale;
    int receiver_mode4, receiver_all;
    /* The track table of the vertex program (32 values), sent with the state of a model whose header
     * has flag 4 and kept for the models after it until the next such model (pxyPacketUploadModelState):
     * the parts of a model drawn in its parent's batch read the parent's. Null before the first. */
    const float *tracks;
    /* The clip planes uploaded with the batch's model state (pxyPacketUploadModelState): read by
     * shadow receivers in map mode (plane_drop), including child packets of the batch. */
    const PxyPlaneTable *clip_planes;
    /* The copy of the picture the screen-sampled parts (part style 6) read, taken before the parts
     * of their batch (x3_nmlPacketSendScreenSampleState), or -1, and the frame it was taken in. */
    int screen_slot;
    unsigned int screen_serial;
} draw;

/* The fog colour register: the original set it from the model with the upload of a texture set,
 * so a model drawn with the texture set still loaded kept the colour of the model before. */
static float fog_register[3];

static int log_channel(void) {
    static int channel = -1;
    if (channel < 0)
        channel = zlog_channel("x3.pxy");
    return channel;
}

void x3_pxyPacketResetRotation(void) {
    x3_xglMatrixUnit(pxyBreakBlock.matrix.rows);
    memset(pxyBreakBlock.zeroVec, 0, sizeof(pxyBreakBlock.zeroVec));
}

void x3_pxyPacketSetRotationPaused(int freeze) {
    x3_pxyRotationPaused = freeze;
}

void x3_pxyPacketSetAlphaRef(int value) {
    x3_pxyAlphaRef = value;
}

void x3_pxyPacketEnablePending(void) {
    x3_pxyPacketPending = 1;
}

void x3_pxyPacketDisablePending(void) {
    x3_pxyPacketPending = 0;
}

void x3_pxyPacketSetModeFlagThree(int value) {
    x3_pxyModeThreeEnabled = value;
}

void x3_pxyPacketSetModeFlagFour(int value) {
    x3_pxyModeFourEnabled = value;
}

void x3_pxyPacketSetUploadVector(const Vector4 *colorScale) {
    pxyBreakBlock.colour = *colorScale;
}

void x3_pxyPacketStepRotation(int reflect) {
    if (reflect != 0) {
        x3_pxyTexturesOff = 1;
    } else {
        x3_pxyTexturesOff = 0;
    }
    /* PORT: a draw run between two logic frames (x3_StepDrawRun) keeps the angle. */
    if (x3_pxyRotationPaused == 0 && !x3_StepDrawRun) {
        pxyBreakBlock.angle += 0.1f;
    }
    if (pxyBreakBlock.angle >= 6.283184f) {
        pxyBreakBlock.angle -= 6.283184f;
    }
    x3_xglMatrixStackUnit();
    x3_xglMatrixStackRotX(sinf(pxyBreakBlock.angle));
    x3_xglMatrixStackRotY(pxyBreakBlock.angle);
    x3_xglMatrixStackSave(pxyBreakBlock.matrix.rows);
}

/* Closes the scene view of the camera that was drawn. */
static void view_close(void) {
    if (draw.view_open) {
        ZrFrame *frame = x3_frame_session() != 0 ? x3_frame_current() : 0;

        if (frame != 0)
            zr_scene_end_view(frame);
        draw.view_open = 0;
    }
}

void x3_pxyViewClose(void) {
    view_close();
}

void x3_pxyPacketCacheCamera(int index) {
    view_close();
    x3_pxyCachedCameraArg = index;
    x3_pxyCachedCamera = x3_xglStudioSelectGetActiveCamera(index);
}

void x3_pxyPacketSetSecondPass(int value) {
    x3_pxySecondPass = value;
}

s32 x3_pxyPacketGetSecondPass(void) {
    return x3_pxySecondPass;
}

/* Sets the textures-off flag when testedValue is zero and clears it otherwise: the opposite of the store of
 * x3_pxyPacketStepRotation. No file of the game calls it. */
void x3_pxyPacketSetTexturesOnFlag(s32 testedValue) {
    x3_pxyTexturesOff = testedValue == 0;
}

void x3_nmlPacketClrTextureCache(void) {
    x3_pxyTextureTableCache = 0;
    x3_pxyTextureChannelCache = -1;
}

void x3_nmlPacketClrMatrixCache(void) {
    x3_pxyBoneCache.packet = 0;
    x3_pxyBoneCache.bones = 0;
    x3_pxyBoneCache.boneCount = 0;
}

void x3_xglPacketModeReset(void) {
    x3_xglPacketMode = -1;
    /* The track table and clip planes are read from the packets of this flush only. */
    draw.tracks = 0;
    draw.clip_planes = 0;
}

void x3_nmlPacketClrModelCache(void) {
    x3_pxyUploadedPacket = 0;
    packet_prop_cache.actor_packet = 0;
    packet_prop_cache.casts_packet = 0;
}

void x3_xglPacketInitVuStateArg(int value) {
    (void)value;
    x3_xglPacketInitVuState();
}

/* Sent the constants of the selected camera to the vertex program. The scene view of the
 * camera carries them, and it is opened when the first part is drawn. Episode III also chose the templates of the
 * strips here: the untextured ones while the textures are off (draw flag 0x40, x3_pxyPacketStepRotation). */
void x3_xglPacketInitVuState(void) {
    x3_pxyPacketUploadGifTemplates(x3_pxyTexturesOff);
}

/* Clears the mode and the caches of textures, models and matrices, then sets the vertex program's state again. */
void x3_nmlPacketClrAll(void) {
    x3_xglPacketModeReset();
    x3_nmlPacketClrTextureCache();
    x3_nmlPacketClrModelCache();
    x3_nmlPacketClrMatrixCache();
    x3_xglPacketInitVuState();
}

/* Set while the parts are drawn with the vertex program's untextured strip templates: their materials draw without
 * a texture (Episode III, a model with state flag 4 or the textures-off draw flag). */
static int untextured;

void x3_pxyPacketUploadGifTemplates(s32 alternate) {
    untextured = alternate != 0;
}

/* The twin of a model file, or 0: a model without a twin draws nothing, and the first one is reported. */
static ZrModel *model_twin(const PxyModelHeader *header) {
    ZrModel *model = x3_model_twin(header);

    if (model == 0) {
        static int reported;

        if (!reported) {
            reported = 1;
            zlog_write(log_channel(), ZLOG_WARN, "a model of the library has no twin and is left out");
        }
    }
    return model;
}

/* The twin of a texture set of the model's layer, or 0 while the parts are drawn untextured. A missing twin draws
 * the part without a texture. */
static ZrTextureSet *texture_twin(const PxyPacket *packet, const PxyPart *part) {
    if (untextured || packet->txyBlock == 0)
        return 0;
    return x3_texture_set_twin(packet->txyBlock, (unsigned int)part->layer);
}

/* Loaded the default vertex program and emptied the register queue. */
void x3_pxyPacketEnterPlainMode(void) {
    x3_xglPacketMode = 0;
}

/* Chose the vertex program of a model: the break-up program, the map program for a model with
 * vertex colours, or the lit program of the field or of the battle. */
void x3_pxyPacketSelectMode(PxyPacket *model) {
    int mode = 0;

    if (model->renderStatus & 0x8000) {
        mode = 2;
    } else if (model->modelHeader->flags & 1) {
        mode = 1;
    } else if (x3_pxyModeFourEnabled) {
        mode = 4;
    } else if (x3_pxyModeThreeEnabled) {
        mode = 3;
    }
    x3_xglPacketMode = mode;
}

/* ---- What the draw code states about the pass ---- */

void x3_pxyEmitTarget(int context, u32 frameBase, u32 writeMask) {
    draw.pass[context & 3].target = frameBase;
    draw.pass[context & 3].write_mask = writeMask;
}

void x3_pxyEmitDepthMask(int context, int masked) {
    draw.pass[context & 3].depth_masked = masked;
}

void x3_pxyEmitAlphaCorrection(int context, int on) {
    draw.pass[context & 3].alpha_correction = on;
}

void x3_pxyEmitTest(int context, int alphaTest, int alphaMethod, int alphaReference, int alphaFail, int destTest,
                    int destMode, int depthTest, int depthMethod) {
    PxyPassValues *pass = &draw.pass[context & 3];

    pass->alpha_test = alphaTest;
    pass->alpha_method = alphaMethod;
    pass->alpha_reference = alphaReference;
    pass->alpha_fail = alphaFail;
    pass->dest_test = destTest;
    pass->dest_mode = destMode;
    pass->depth_test = depthTest;
    pass->depth_method = depthMethod;
}

void x3_pxyEmitBlend(int context, int a, int b, int c, int d, int fix) {
    (void)context;
    (void)a;
    (void)b;
    (void)c;
    (void)d;
    (void)fix;
}

void x3_pxyEmitBlendValue(int context, u64 value) {
    (void)context;
    (void)value;
}

void x3_pxyEmitScissor(int context, int left, int right, int top, int bottom) {
    (void)context;
    (void)left;
    (void)right;
    (void)top;
    (void)bottom;
}

/* The sprites of the screen passes (copies of a picture buffer, the glow, the fills): not drawn
 * yet. */
void x3_pxyEmitClamp(u64 value) {
    (void)value;
}

void x3_pxyEmitPictureTexture(u32 block, int withAlpha) {
    (void)block;
    (void)withAlpha;
}

void x3_pxyEmitTextureValue(u64 value) {
    (void)value;
}

void x3_pxyEmitFilter(int linear) {
    (void)linear;
}

void x3_pxyEmitColor(int red, int green, int blue, int alpha) {
    (void)red;
    (void)green;
    (void)blue;
    (void)alpha;
}

void x3_pxyEmitSprite(int textured, int blended) {
    (void)textured;
    (void)blended;
}

void x3_pxyEmitUv(int u, int v) {
    (void)u;
    (void)v;
}

void x3_pxyEmitCorner(int x, int y) {
    (void)x;
    (void)y;
}

void x3_pxyEmitShadowProjection(const Matrix *matrix, const Vector4 *uv) {
    (void)matrix;
    (void)uv;
}

/* The receiver words sent to the memory of the vertex program for the parts of style 4: the matrix
 * holds the light's direction in its last column, the shadow's centre in its third, the scale of
 * the distance in the first word, the draw mode 4 switch in the second and pxyFlags 0x20000 in the
 * fifth. */
void x3_pxyEmitShadowReceiver(const Matrix *matrix) {
    int i;

    for (i = 0; i < 3; i++) {
        draw.receiver_drop[i] = matrix->rows[i][3];
        draw.receiver_drop[4 + i] = matrix->rows[i][2];
    }
    draw.receiver_drop[3] = draw.receiver_drop[7] = 0.0f;
    draw.receiver_scale = matrix->rows[0][0];
    draw.receiver_mode4 = matrix->words[0][1] != 0;
    draw.receiver_all = matrix->words[1][0] != 0;
}

/* ---- The values of a model and of a part ---- */

/* A test word with the depth test alone, and one that also tests the top alpha bit of the
 * destination. */
#define TEST_ZONLY(ztst) test_word(0, 0, 0, 0, 0, 0, 1, ztst)
#define TEST_ZDEST(date, ztst) test_word(0, 0, 0, 0, date, 1, 1, ztst)

/* A test word as the vertex program sent it: the alpha test (on, method, reference, fail), the destination alpha
 * test (on, mode) and the depth test (on, method), in the layout x3_draw_test_word reads. */
static u32 test_word(int alphaTest, int alphaMethod, int alphaReference, int alphaFail, int destTest, int destMode,
                     int depthTest, int depthMethod) {
    return (u32)alphaTest | (u32)alphaMethod << 1 | (u32)(alphaReference & 0xFF) << 4 | (u32)alphaFail << 12 |
           (u32)destTest << 14 | (u32)destMode << 15 | (u32)depthTest << 16 | (u32)depthMethod << 17;
}

/*
 * The values of a model for the pass: the part style, and the six test words and depth write
 * masks the vertex program chose from for each material (gsWords of the original, sent to the
 * memory of the vertex program). For a material without special flags it took the depth test
 * alone and the first mask. A material with flag 2 took the alpha test of the pass (the opaque
 * pass draws the pixels whose alpha reaches the reference, the translucent pass the others) and
 * the second mask. Flag 0x1000 chose the variants that also test the destination's top alpha bit.
 */
void x3_pxyPacketUploadModelState(int mode, PxyPacket *model) {
    x3_gPxyLastUploadMode = mode;
    x3_gPxySelectedPartStyle = 0;
    if (model->renderStatus & 0x20000000) {
        x3_gPxySelectedPartStyle = 4;
    } else if (model->renderStatus & PXY_STATUS_SHADOW_CAMERA) {
        x3_gPxySelectedPartStyle = 3;
    } else if (model->renderStatus & 0x1000000) {
        x3_gPxySelectedPartStyle = 5;
    } else if (mode & 8) {
        x3_gPxySelectedPartStyle = 2;
    } else if (mode & 0x1000) {
        x3_gPxySelectedPartStyle = 6;
    } else if (mode & 2) {
        x3_gPxySelectedPartStyle = 6;
    }
    if (x3_pxyUploadedPacket != model) {
        u32 *t = draw.test;
        int *z = draw.depth_mask;
        int date = (mode & 8) ? 0 : 1;
        int ztst = (model->renderLevel & 0x200) ? 1 : 2;

        CURRENT_PXY = model;
        CURRENT_PART = 0;
        if (model->renderStatus & 1)
            memcpy(draw.fog_params, &model->fogParams, sizeof(draw.fog_params));
        if (model->modelHeader->flags & 4)
            draw.tracks = &model->trackValues[0][0];
        draw.clip_planes = model->clipPlanes;
        x3_pxyPacketUploadMatrices();
        x3_pxyPacketUploadFlagsAndFade(mode);
        x3_pxyUploadPartStateDefault();
        if (model->renderStatus & PXY_STATUS_SHADOW_CAMERA) {
            t[0] = t[1] = t[2] = t[3] = TEST_ZONLY(1);
            z[4] = z[5] = 1;
        } else if (model->renderStatus & 0x1000000) {
            t[0] = t[1] = t[2] = t[3] = TEST_ZONLY(ztst);
            z[4] = z[5] = 1;
        } else {
            if (mode & 8) {
                t[1] = test_word(1, 5, x3_pxyAlphaRef, 0, 0, 0, 1, ztst);
                t[3] = test_word(1, 5, x3_pxyAlphaRef, 0, date, 1, 1, 1);
                z[5] = 0;
            } else if (mode & 4) {
                t[1] = TEST_ZONLY(ztst);
                t[3] = TEST_ZDEST(date, 1);
                z[5] = 1;
            } else if (x3_pxySecondPass == 1) {
                t[1] = test_word(1, 2, x3_pxyAlphaRef, 0, 0, 0, 1, ztst);
                t[3] = test_word(1, 2, x3_pxyAlphaRef, 0, date, 1, 1, 1);
                z[5] = 1;
            } else {
                t[1] = test_word(1, 5, x3_pxyAlphaRef, 0, 0, 0, 1, ztst);
                t[3] = test_word(1, 5, x3_pxyAlphaRef, 0, date, 1, 1, 1);
                z[5] = 0;
            }
            t[0] = TEST_ZONLY(ztst);
            t[2] = TEST_ZDEST(date, ztst);
            z[4] = (x3_pxySecondPass == 1 && !(x3_gPxyLastUploadMode & 8)) ? 1 : 0;
        }
        x3_pxyUploadedPacket = model;
    }
    x3_pxyAlphaRef = 0x75;
}

/* A direction through the 3 x 3 part of a matrix, at length 1 (zero stays zero). */
static void light_direction(float out[4], const Matrix *matrix, const float direction[4]) {
    float x = direction[0], y = direction[1], z = direction[2];
    float lx = x * matrix->rows[0][0] + y * matrix->rows[1][0] + z * matrix->rows[2][0];
    float ly = x * matrix->rows[0][1] + y * matrix->rows[1][1] + z * matrix->rows[2][1];
    float lz = x * matrix->rows[0][2] + y * matrix->rows[1][2] + z * matrix->rows[2][2];
    float length = sqrtf(lx * lx + ly * ly + lz * lz);

    if (length > 0.0f) {
        lx /= length;
        ly /= length;
        lz /= length;
    }
    out[0] = lx;
    out[1] = ly;
    out[2] = lz;
    out[3] = 0.0f;
}

/* A point through a whole matrix. */
static void light_point(float out[4], const Matrix *matrix, const float point[4]) {
    Vector4 v;

    v.x = point[0];
    v.y = point[1];
    v.z = point[2];
    v.w = 1.0f;
    x3_xglVectorMulMat(&v, (float (*)[4])matrix->rows, &v);
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
    out[3] = 1.0f;
}

/*
 * The light program of the scene renderer for each vertex program of the model library (x3_xglPacketMode). The
 *   mode 3 (the scene program of the field): the field light program, the lights 0 to 2 and the ambient without point
 *       lights. Its lit routine fades the alpha by the plane with the length in place of the plane's z factor, which
 *       is kept (ZR_LIGHT_FIX_FADE_PLANE corrects it).
 *   mode 4 (the E.S. battle): the six lights without the point lights, the fade by the plane and the fade factor of
 *       the highlight strip. Its routine of the kinds 8 and 11 is the field program's, with the fade by the plane
 *       (material_lights gives those materials the field program).
 *   mode 1 (the map program): the vertex colour, with the point lights weighted by the distance alone
 *       (ZR_LIGHT_POINTS_BY_DISTANCE).
 *   mode 0 (the plain program) and mode 2 (the break-up program): the six lights with the split ambient.
 */
static int light_program(int mode) {
    switch (mode) {
    case 3: return ZR_LIGHT_PROGRAM_FIELD;
    default: return ZR_LIGHT_PROGRAM_SIX_SPLIT;
    }
}

/*
 * The matrices and the lights of the part. The original brought the six light directions and the
 * axis of the split ambient (the light set's view direction) through the inverse of the model's
 * draw matrix, each at length 1, and the camera position and the three point lights (when the
 * model has them) through the same matrix. A part with flag 8 took the inverse of its own matrix
 * into it. It sent the eight colours (the six lights, the upper and the lower ambient) as the
 * light set has them, the model matrix with the part's matrix, and the matrix from the part's
 * space to the clip space.
 */
void x3_pxyPacketUploadMatrices(void) {
    PxyPacket *packet = CURRENT_PXY;
    PxyPart *part = CURRENT_PART;
    const XglLightSet *light;
    Matrix world;
    Vector4 camera;
    int i;

    if (x3_pxyCachedCamera == 0 || packet == 0)
        return;
    memcpy(draw.part_matrix, packet->drawMatrix.rows, sizeof(Matrix4));
    if (part != 0 && packet->partMatrices != 0)
        x3_xglMatrixMul(draw.part_matrix, draw.part_matrix, packet->partMatrices[part->matrixIndex].rows);
    world = packet->drawInverseMatrix;
    if (part != 0 && (part->flags & 8) && packet->partMatrices != 0) {
        x3_xglMatrixInverse(world.rows, packet->partMatrices[part->matrixIndex].rows);
        x3_xglMatrixMul(world.rows, packet->drawInverseMatrix.rows, world.rows);
    }
    memset(&draw.lights, 0, sizeof(draw.lights));
    draw.lights.program = light_program(x3_xglPacketMode);
    draw.lights.flags = x3_xglPacketMode == 1 ? ZR_LIGHT_POINTS_BY_DISTANCE : 0u;
    if (x3_option(X3_OPTION_FIX_FIELD_FADE_PLANE))
        draw.lights.flags |= ZR_LIGHT_FIX_FADE_PLANE;
    light = packet->currentLight;
    if (light != 0) {
        for (i = 0; i < 3; i++) {
            light_direction(draw.lights.direction[i], &world, light->directions[i]);
            light_direction(draw.lights.direction_more[i], &world, light->directions[i + 3]);
            memcpy(draw.lights.color[i], light->colors[i], 3 * sizeof(float));
            memcpy(draw.lights.color_more[i], light->colors[i + 3], 3 * sizeof(float));
        }
        light_direction(draw.lights.split_axis, &world, &light->viewDirection.x);
        draw.lights.ambient[0] = light->ambientColor.x;
        draw.lights.ambient[1] = light->ambientColor.y;
        draw.lights.ambient[2] = light->ambientColor.z;
        draw.lights.ambient_lower[0] = light->ambientColorLower.x;
        draw.lights.ambient_lower[1] = light->ambientColorLower.y;
        draw.lights.ambient_lower[2] = light->ambientColorLower.z;
        if ((packet->renderStatus & 0x40) && x3_xglPacketMode != 3 && x3_xglPacketMode != 4) {
            draw.lights.point_count = 3;
            for (i = 0; i < 3; i++) {
                light_point(draw.lights.point_position[i], &world, light->pointPositions[i]);
                memcpy(draw.lights.point_color[i], light->pointColors[i], 3 * sizeof(float));
            }
        }
    }
    camera = x3_pxyCachedCamera->travel.position;
    camera.w = 1.0f;
    x3_xglVectorMulMat(&camera, world.rows, &camera);
    draw.lights.camera[0] = camera.x;
    draw.lights.camera[1] = camera.y;
    draw.lights.camera[2] = camera.z;
    draw.lights.camera[3] = 1.0f;
}

/* The style of the part, and its face test: none for a style level of 0, one side for 1 and the
 * other side for 2 and 3. A model whose break-up pieces are fully transparent, or with draw flag
 * 0x800, had its parts drawn in style 1, the lit routine for every material kind. */
void x3_pxyPacketUploadPartStyle(void) {
    PxyPart *part = CURRENT_PART;
    PxyPacket *packet = CURRENT_PXY;

    draw.style_level = 0;
    if (part != 0 && part->styleLevel < 4 && part->styleLevel >= 0)
        draw.style_level = part->styleLevel;
    draw.lit_only = x3_gPxySelectedPartStyle == 0 && packet != 0 &&
                    (packet->reflTransparency == 0.0f || (packet->renderLevel & 0x800) != 0);
}

/* The part state of a model before its first part: style level 0 (pxyUploadPartStateDefault). */
void x3_pxyUploadPartStateDefault(void) {
    draw.style_level = 0;
    draw.lit_only = 0;
}

/*
 * The flag word of the vertex program and the values that went with it: the fog value of the
 * model for the camera (of the part's geometry record when the model has a table of them), the
 * alpha of the model (times the fog value for a lit model with fog), the scale of the vertex
 * alpha, and the fade of the specular colour.
 */
void x3_pxyPacketUploadFlagsAndFade(int mode) {
    PxyPacket *packet = CURRENT_PXY;
    PxyPart *part = CURRENT_PART;
    int level;
    u32 bits = 0;
    float scale = 1.0f, alpha;

    if (packet == 0)
        return;
    level = packet->cameraFog[x3_pxyCachedCameraArg & 3];
    if (!(mode & 8))
        scale *= packet->mainAlpha;
    if (mode & 0x1000000)
        scale = 1.0f - packet->shadowAlpha * packet->mainAlpha;
    alpha = packet->mainAlpha * packet->reflTransparency;
    if (packet->geometryFogFactors != 0 && part != 0)
        level = packet->geometryFogFactors[part->matrixIndex][x3_pxyCachedCameraArg & 3];
    if ((packet->renderStatus & 1) && !(packet->modelHeader->flags & 1))
        alpha *= (float)level / 4080.0f;
    if (mode & 8)
        bits |= 4;
    if (mode & 4)
        bits |= 8;
    if (x3_pxySecondPass == 1)
        bits |= 0x10;
    if (packet->renderStatus & 1)
        bits |= 2;
    if (packet->renderStatus & 0x20000000)
        bits |= 0x20;
    if (packet->renderStatus & 0x40)
        bits |= 0x40;
    if (packet->renderStatus & 0x80)
        bits |= 0x80;
    if (packet->renderLevel & 1)
        bits |= 0x100;
    if (packet->renderStatus & 0x210000)
        bits |= 0x400;
    if (x3_gPxyBlackFogFlag != 0)
        bits |= 0x800;
    if (((packet->renderStatus & 0x2000) && (packet->renderStatus & 4)) || (packet->renderStatus & 0x4000))
        bits |= 0x200;
    if (packet->renderStatus & 0x8000)
        bits |= 0x1000;
    /* Episode III: render status 0x2000 takes the alpha of the model away. */
    if (packet->renderStatus & 0x2000)
        alpha = 0.0f;
    draw.flag_bits = bits;
    draw.fog_level = level;
    draw.alpha = alpha;
    draw.scale = scale;
    draw.fade = packet->fadeAlpha;
}

/*
 * The same values for a part of the second pass (Episode III), drawn with the strength byte of its matrix (value, out
 * of 255): the vertex alpha's scale and the model's alpha are both taken times the strength, and the flag 8 of the
 * translucent mode only when the strength is less than whole. The model's status 0x2000 does not clear the alpha
 * here.
 */
void x3_pxyPacketUploadFlagsWithStrength(s32 mode, u8 value) {
    PxyPacket *packet = CURRENT_PXY;
    PxyPart *part = CURRENT_PART;
    int level;
    u32 bits = 0;
    float strength = (float)value / 255.0f;
    float scale, alpha;

    if (packet == 0)
        return;
    level = packet->cameraFog[x3_pxyCachedCameraArg & 3];
    scale = strength * packet->mainAlpha;
    alpha = strength * packet->mainAlpha * packet->reflTransparency;
    if (mode & 8)
        bits = 4;
    if ((mode & 4) && value != 0xFF)
        bits |= 8;
    if (packet->geometryFogFactors != 0 && part != 0)
        level = packet->geometryFogFactors[part->matrixIndex][x3_pxyCachedCameraArg & 3];
    if ((packet->renderStatus & 1) && !(packet->modelHeader->flags & 1))
        alpha *= (float)level / 4080.0f;
    if (x3_pxySecondPass == 1)
        bits |= 0x10;
    if (packet->renderStatus & 1)
        bits |= 2;
    if (packet->renderStatus & 0x20000000)
        bits |= 0x20;
    if (packet->renderStatus & 0x40)
        bits |= 0x40;
    if (packet->renderStatus & 0x80)
        bits |= 0x80;
    if (packet->renderLevel & 1)
        bits |= 0x100;
    if (packet->renderStatus & 0x210000)
        bits |= 0x400;
    if (x3_gPxyBlackFogFlag != 0)
        bits |= 0x800;
    if (((packet->renderStatus & 0x2000) && (packet->renderStatus & 4)) || (packet->renderStatus & 0x4000))
        bits |= 0x200;
    if (packet->renderStatus & 0x8000)
        bits |= 0x1000;
    draw.flag_bits = bits;
    draw.fog_level = level;
    draw.alpha = alpha;
    draw.scale = scale;
    draw.fade = packet->fadeAlpha;
}

/*
 * The joint matrices of the part. The original sent the whole table of a model with up to 0x40
 * joints once, and for a larger model the joints of the part's geometry record before each
 * part. Entry 0 of the list is the part's own place, the identity: the vertices of a batch
 * without joints name it.
 */
void x3_pxyPacketUploadBoneMatrices(void) {
    PxyPacket *packet = CURRENT_PXY;
    PxyPart *part = CURRENT_PART;
    unsigned int serial;
    int joints, cacheMatrixIndex, count = 0, i;
    float *list;

    draw.bones = 0;
    draw.bone_count = 0;
    if (packet == 0 || packet->modelHeader->nJointMatrix == 0 || packet->jointMatrices == 0)
        return;
    joints = packet->modelHeader->nJointMatrix;
    if (joints > 0x40 && (part == 0 || packet->headerTable6C == 0))
        return;
    serial = x3_nml_frame_serial();
    cacheMatrixIndex = joints <= 0x40 ? -1 : part->matrixIndex;
    if (x3_pxyBoneCache.packet == packet && x3_pxyBoneCache.jointMatrices == packet->jointMatrices &&
        x3_pxyBoneCache.matrixIndex == cacheMatrixIndex && x3_pxyBoneCache.serial == serial &&
        x3_pxyBoneCache.bones != 0) {
        draw.bones = x3_pxyBoneCache.bones;
        draw.bone_count = x3_pxyBoneCache.boneCount;
        return;
    }
    if (joints <= 0x40) {
        list = x3_nml_frame_alloc(((size_t)joints + 1) * sizeof(Matrix4));
        if (list == 0)
            return;
        memcpy(list + 16, packet->jointMatrices, (size_t)joints * sizeof(Matrix4));
        count = joints;
    } else {
        const u8 *ids = packet->headerTable6C + (size_t)part->matrixIndex * 0x70 + 0x30;

        while (count < 0x40 && ids[count] != 0)
            count++;
        list = x3_nml_frame_alloc(((size_t)count + 1) * sizeof(Matrix4));
        if (list == 0)
            return;
        for (i = 0; i < count; i++)
            memcpy(list + 16 * (i + 1), &packet->jointMatrices[ids[i] - 1], sizeof(Matrix4));
    }
    x3_xglMatrixUnit((float (*)[4])list);
    draw.bones = list;
    draw.bone_count = count + 1;
    x3_pxyBoneCache.packet = packet;
    x3_pxyBoneCache.jointMatrices = packet->jointMatrices;
    x3_pxyBoneCache.matrixIndex = cacheMatrixIndex;
    x3_pxyBoneCache.serial = serial;
    x3_pxyBoneCache.bones = list;
    x3_pxyBoneCache.boneCount = count + 1;
}

/* Uploaded the texture set of the part's layer when it was not the one in texture memory, and set
 * the fog colour register from the model. The scene renderer takes the set's twin with the draw
 * item. */
void x3_pxyPacketUploadTextureFog(void) {
    PxyPacket *packet = CURRENT_PXY;
    PxyPart *part = CURRENT_PART;

    if (packet == 0 || part == 0 || packet->txyBlock == 0)
        return;
    if (x3_pxyTextureTableCache != packet->txyBlock || x3_pxyTextureChannelCache != part->layer) {
        x3_pxyPacketCount++;
        /* The fog colour register went with the upload. */
        fog_register[0] = packet->fogColor.vector.x;
        fog_register[1] = packet->fogColor.vector.y;
        fog_register[2] = packet->fogColor.vector.z;
        x3_pxyTextureTableCache = packet->txyBlock;
        x3_pxyTextureChannelCache = part->layer;
    }
}

void x3_nmlPacketAddGsFlush(void) {}

void x3_nmlPacketAddGsFlushWide(void) {
    x3_nmlPacketClrMatrixCache();
}

/* The values a frame of the library starts from: depth is written, no alpha correction, the
 * depth test, the display buffer as the target with nothing masked. */
void x3_pxyPacketQueueDefaultDrawState(void) {
    int context;

    for (context = 1; context <= 2; context++) {
        x3_pxyEmitDepthMask(context, 0);
        x3_pxyEmitAlphaCorrection(context, 0);
        x3_pxyEmitTest(context, 0, 0, 0, 0, 0, 0, 1, 2);
        x3_pxyEmitTarget(context, x3_gRenderStateBlock.display_buffer_base, 0);
    }
    x3_nmlPacketClrMatrixCache();
}

/* Set while a pass that draws into the work page runs (x3_pxyWorkPassOpen). */
static int work_pass;

/* The scissor of the selected camera's window: the scene view carries it. */
void x3_pxyPacketQueueCameraScissor(void) {}

/* Back to the whole picture: the passes of the camera's window are over. */
void x3_pxyPacketQueueFullScissor(void) {
    view_close();
}

/* Opens the scene view of the selected camera, once for the parts drawn through it. */
static ZrFrame *view_open(void) {
    ZrFrame *frame = x3_frame_session() != 0 ? x3_frame_current() : 0;
    XglCamera *camera = x3_pxyCachedCamera;
    ZrViewParams view;

    if (frame == 0 || camera == 0)
        return 0;
    if (draw.view_open && draw.view_camera == x3_pxyCachedCameraArg)
        return frame;
    view_close();
    memset(&view, 0, sizeof(view));
    memcpy(view.clip_matrix, camera->volume[0].viewMatrix, sizeof(view.clip_matrix));
    x3_xglCameraViewParams(camera, 1u + (unsigned int)x3_pxyCachedCameraArg, &view);
    view.draw_origin[0] = 2048.0f - (float)(x3_gRenderStateBlock.frame_width / 2);
    view.draw_origin[1] = 2048.0f - (float)(x3_gRenderStateBlock.frame_height / 2);
    view.fog_params[0] = view.fog_params[1] = 255.0f;
    zr_scene_begin_view(frame, &view);
    draw.view_open = 1;
    draw.view_camera = x3_pxyCachedCameraArg;
    return frame;
}

/* The states and the flags of a model's materials, built for the parts of one model in one pass
 * and kept while the values they come from stay the same. */
static struct {
    unsigned int serial; /* x3_nml_frame_serial when built */
    ZrModel *model;
    u32 key[24];
    ZrState *states;
    ZrMaterialProgram *programs;
    u32 *flags;
    /* The opacity of each material as the vertex program took it (the batch's, or 1 less a track
     * value for a material with flag 0x2000), the opacity the twin states (which the render services
     * take once for the lit programs), and whether a material of the model has one other than 1. */
    float *opacity;
    float *file_opacity;
    int translucent;
    /* The places of each material's four scroll values in the track table and their factors. */
    u8 (*scroll_slot)[4];
    float (*scroll_scale)[4];
    int scrolls; /* a material has a scroll value from the table */
    int has_unlit_kind;
    int has_env_program;
    int has_black_exempt;
    uint32_t count;
} materials;

/* The values the material states and routines come from. */
/*
 * The blend register of a material batch. A model given a blend of its own (nmlModelSetStencilAlpha,
 * render status 0x80, flag 0x80 of the vertex program) carried it as the pair of the value and the
 * register ALPHA_1 (0x42), which the program sent after the material's own: the effects draw their
 * models by it (x3_svStencilTable: 0x44 mixed by alpha, 0x48 added, 0x42 taken away), such as the
 * rain, a black texture with light streaks that is added to the picture.
 */
static u32 stencil_blend(u32 material_blend) {
    const PxyPacket *packet = CURRENT_PXY;

    if ((draw.flag_bits & 0x80) && packet != 0 && packet->alphaRegAddress == 0x42)
        return (u32)packet->alphaRegValue;
    return material_blend;
}

static void material_key(u32 key[24], const PxyPassValues *pass) {
    const XglCamera *camera = x3_pxyCachedCamera;
    const PxyPassValues *second = &draw.pass[2];

    memset(key, 0, 24 * sizeof(u32));
    memcpy(key, draw.test, sizeof(draw.test));
    key[6] = (u32)draw.depth_mask[4] | (u32)draw.depth_mask[5] << 1 | (u32)(x3_pxyDrawWork.unk28 & 1) << 2 |
             (u32)pass->alpha_correction << 3 | (u32)x3_pxySecondPass << 4 | (u32)work_pass << 6 |
             (u32)draw.lit_only << 7 | (u32)second->alpha_test << 8 | (u32)second->alpha_method << 9 |
             (u32)second->dest_test << 12 | (u32)second->dest_mode << 13 | (u32)second->depth_test << 14 |
             (u32)second->depth_method << 15 | (u32)second->alpha_fail << 17;
    key[7] = draw.flag_bits;
    key[8] = pass->write_mask;
    if (camera != 0)
        memcpy(&key[9], &camera->screen.window, sizeof(camera->screen.window));
    memcpy(&key[13], &draw.alpha, sizeof(float));
    memcpy(&key[14], &draw.fade, sizeof(float));
    key[15] = second->write_mask;
    key[16] = (u32)second->alpha_reference;
    /* The track table the opacity and the scroll of the materials read. */
    key[17] = (u32)(uintptr_t)draw.tracks;
    key[18] = (u32)((uint64_t)(uintptr_t)draw.tracks >> 32);
    /* A blend of the model's own replaces the materials'. */
    key[19] = stencil_blend(0xFFFFFFFFu);
    /* The program chooses the routines (the break-up's are its own). */
    key[20] = (u32)x3_xglPacketMode;
}

/* Whether the model's draws take fog: the model's fog switch, unless the free camera's switch "no
 * fog" is on (x3_freecam.h). */
static int draw_fog(void) {
    return (draw.flag_bits & 2) != 0 && !(x3_freecam_draw_switches() & ZDBG_FREECAM_NO_FOG);
}

/*
 * The state of the runs of one material, as the vertex program chose it from the material's flags
 * and the values of the model: the test word and the depth write mask (see pxyPacketUploadModelState.
 * flag 0x200 masked the depth write of a material without flag 2, and x3_pxyDrawWork.unk28 & 1
 * cleared the mask), blending in the translucent pass only, with the material's own blend register,
 * and fog when the model has fog and the material has no flag 0x400.
 */
static void material_state(ZrState *state, const ZrModelMaterialInfo *info, const ZrState *base) {
    u32 flags = info->flags;
    int pick = (flags & 0x1000) ? 2 : 0;
    u32 test;
    int mask;

    *state = *base;
    if (flags & 2) {
        test = draw.test[1 + pick];
        mask = draw.depth_mask[5];
    } else {
        test = draw.test[pick];
        mask = draw.depth_mask[4];
        if (flags & 0x200)
            mask = 1;
        if (x3_pxyDrawWork.unk28 & 1)
            mask = 0;
    }
    x3_draw_test_word(state, test);
    x3_draw_depth_write(state, !mask);
    if (draw.flag_bits & 0x10) {
        u32 blend = stencil_blend(info->blend);

        x3_draw_blend(state, (int)(blend & 3), (int)((blend >> 2) & 3), (int)((blend >> 4) & 3),
                      (int)((blend >> 6) & 3), 0);
    } else {
        state->blend = ZR_BLEND_NONE;
    }
    state->fog = draw_fog() && !(flags & 0x400);
}

/*
 * The routine the vertex program ran for the runs of a material (the lit programs, style 0), by the
 * material kind, and what its second strip took. The kinds of the material batches:
 *   10  the lit routine.
 *   7   the lit routine with a highlight in the same strip: ((H (c S)) + P) + min(L c + U c, 255),
 *       S the material's specular color times the model's fade times the model's alpha.
 *   5, 6  the lit routine in the order ((L c) + P) + U c, and a second strip of H (c S) with S the
 *       specular color times the fade (and times the vertex's fade factor of flag 0x200), drawn with
 *       the coordinates ((s + scroll) w0, (t + scroll) w1) of the material's window row w.
 *   8, 11 the routine of kind 7, and a second strip of the vertex color with the coordinates
 *       ((e.x + 1) / 2 w1, (e.y + 1) / 2 w3) of the mirrored camera direction e through the part's
 *       matrix: the material's second texture as an environment map.
 *   6 and 8 took the lit routine when the material has the flags 2 and 8 outside the translucent pass.
 * The second strips were drawn with the second register set of the rasteriser: the material's second
 * texture when it has flag 8 (no texture otherwise), its second blend register (the colour times the
 * fixed value plus the picture) with the fixed value times the material's value and the model's alpha
 * (0 under the black fog switch unless the material has flag 0x400), no fog, no depth write, and the
 * test and the write mask of the second register set.
 *   9, 12 the embossed routine (ZR_MATERIAL_PROGRAM_EMBOSS): three strips with the colour of kind 7
 *       without the point lights and the clip plane fade, S the specular color times the fade (0
 *       for kind 12), drawn on both sides: the first texture as usual, then the second texture
 *       taken from the picture (the second blend register 0x62 with the fixed value 128) at the
 *       coordinates moved by the material colour's alpha times light 0's direction through three
 *       vectors per vertex (the stream's quadwords from 6n on) and scaled by the first two values of
 *       the window row, then the second texture added (0x68, 128) at the coordinates as they are,
 *       under the first strip's colour. Neither strip had fog or depth write. The program read the
 *       second strip's colour from the quadword that holds the coordinates as they are, so its colour
 *       was not one the program computed: the port draws it with the colour 128 (the texture as it
 *       is). The program's joint routine for these kinds turned the vectors it found at 5n, the joint
 *       references: the port keeps the vectors as stored on joints too. No model of the game has a
 *       material of these kinds.
 * The vertex program drew nothing for any other kind. A part of
 * style word 1 (a model whose reflection transparency is 0, or with draw flag 0x800) took the lit
 * routine for every kind.
 *
 * The vertex colour program (vertex_color) chose by the same word: its plain routine (the vertex
 * color times the global color, with the point lights) for the kinds 0 to 2 and any kind it has no
 * routine of its own for, and for the kinds 3 and 8 a first strip of the vertex color times the
 * global color without the point lights and a second strip of that color plus the point lights with
 * the coordinates of the lit programs' kind 11, the material's second texture as an environment map,
 * with the same second register set. Its kind 13 drew one strip of the first texture with the colour
 * (c S) q, without the global colour and the point lights: S the specular color times the fade, and
 * q = max(0, m . l) squared k + 1 times, m the mirrored camera direction and l the direction from
 * the vertex to the point that the first three values of the material's window row give. The alpha
 * is that of the plain routine. A block without normals takes the plain routine for it. Episode III
 * removed kind 4 in the vertex colour program (it skips drawing). Neither kind 13 nor kind 4 has a
 * material in the game's models. A part of style word 1 drew nothing. Every routine
 * of the vertex colour program faded the vertex alpha of a material with flag 0x4000 by the
 * distance from the camera, past the start and over the range of the material batch.
 *
 * The break-up program had routines of its own with the same second strips: the lit routine for
 * every kind but these, the kinds 5 and 6 with the highlight strip (6 took the lit routine with the
 * flags 2 and 8 outside the translucent pass, 8 kept its strip), and the kinds 8 and 11 with the
 * environment map. The scene renderer's break-up draws them from the
 * same routine numbers (ZrBreakUp).
 */
/* The embossed routine of a material: S the specular color times the fade (or 0), the shift by the
 * material colour's alpha, the scale of the window row's first two values, and the two strips of the
 * second register set, one taking the second texture from the picture and one adding it, each with
 * the fixed value 128, the test and the write mask of that set, no fog and no depth write. */
static void emboss_program(ZrMaterialProgram *out, const ZrModelMaterialInfo *info, const ZrState *base, int specular) {
    const PxyPassValues *second = &draw.pass[2];
    int k;

    out->program = ZR_MATERIAL_PROGRAM_EMBOSS;
    for (k = 0; k < 3; k++)
        out->specular[k] = specular ? info->specular[k] * draw.fade : 0.0f;
    out->emboss_scale = info->color[3];
    out->second_scale[0] = info->window[0];
    out->second_scale[1] = info->window[1];
    out->second_textured = (info->flags & 8) != 0 && info->second_textured;
    out->second_state = *base;
    out->second_state.color_mask = (uint8_t)(((second->write_mask & 0x00FFFFFFu) != 0x00FFFFFFu ? ZR_WRITE_RGB : 0) |
                                             ((second->write_mask & 0xFF000000u) != 0xFF000000u ? ZR_WRITE_A : 0));
    out->second_state.mask_write = ZR_MASK_KEEP;
    x3_draw_test(&out->second_state, second->alpha_test, second->alpha_method, second->alpha_reference,
                 second->alpha_fail, second->dest_test, second->dest_mode, second->depth_test, second->depth_method);
    x3_draw_depth_write(&out->second_state, 0);
    out->second_state.fog = 0;
    out->third_state = out->second_state;
    /* ALPHA 0x62: the picture less the colour times the fixed value. 0x68: the colour times the
     * fixed value plus the picture. */
    x3_draw_blend(&out->second_state, 2, 0, 2, 1, 128);
    x3_draw_blend(&out->third_state, 0, 2, 2, 1, 128);
}

static void material_program(ZrMaterialProgram *out, const ZrModelMaterialInfo *info, const ZrState *base,
                             int vertex_color) {
    const PxyPassValues *second = &draw.pass[2];
    u32 kind = info->kind, flags = info->flags;
    float fix;
    int k, fixed;

    memset(out, 0, sizeof(*out));
    out->program = ZR_MATERIAL_PROGRAM_LIGHT;
    out->second_scale[0] = out->second_scale[1] = 1.0f;
    out->keep_beyond = (flags & 0x800) != 0 || work_pass ||
                       ((draw.flag_bits & 0x10) != 0 && (stencil_blend(info->blend) & 0xCFu) == 0x48u);
    /* The vertex colour program's distance fade (material flag 0x4000): the alpha of a vertex past
     * the material's start distance from the camera fades over its range. */
    if (vertex_color && (flags & 0x4000) && info->fade_range != 0.0f) {
        out->distance_fade[0] = info->fade_start;
        out->distance_fade[1] = info->fade_range;
    }
    if (x3_xglPacketMode == 2) {
        /* The break-up program: the lit routine for every kind but 5, 6, 8 and 11, whatever the style
         * word, and 6 took it too when the material has the flags 2 and 8 outside the translucent
         * pass. */
        if (kind == 6 && (flags & 0xA) == 0xA && !(draw.flag_bits & 0x10))
            return;
        if (kind != 5 && kind != 6 && kind != 8 && kind != 11)
            return;
    } else if (vertex_color) {
        if (draw.lit_only) {
            out->program = ZR_MATERIAL_PROGRAM_NONE;
            return;
        }
        if (kind == 13) {
            /* Kind 13: one strip of the first texture in the colour (c S) q, S the material's
             * specular color times the model's fade, q from the camera direction mirrored at the
             * normal and the direction to the point of the material's window row (its first three
             * values, in the model's space). */
            out->program = ZR_MATERIAL_PROGRAM_POINT_HIGHLIGHT;
            for (k = 0; k < 3; k++) {
                out->specular[k] = info->specular[k] * draw.fade;
                out->point[k] = info->window[k];
            }
            return;
        }
        if (kind == 4) {
            /* Episode III removed kind 4 in the map program: its dispatch skips drawing. */
            out->program = ZR_MATERIAL_PROGRAM_NONE;
            return;
        }
        if (kind != 3 && kind != 8)
            return;
        /* The second strip of the lit programs' kind 11. */
        kind = 11;
    } else if (draw.lit_only) {
        return;
    }
    if (x3_xglPacketMode != 2 && (kind == 6 || kind == 8) && (flags & 0xA) == 0xA && !(draw.flag_bits & 0x10))
        kind = 10;
    switch (kind) {
    case 7: out->program = ZR_MATERIAL_PROGRAM_HIGHLIGHT; break;
    case 5:
    case 6:
        out->program = ZR_MATERIAL_PROGRAM_HIGHLIGHT_STRIP;
        out->fade_specular = x3_xglPacketMode != 4;
        out->second_scale[0] = info->window[0];
        out->second_scale[1] = info->window[1];
        break;
    case 8:
    case 11:
        out->program = ZR_MATERIAL_PROGRAM_ENVIRONMENT;
        out->second_scale[0] = info->window[1];
        out->second_scale[1] = info->window[3];
        break;
    case 9:
    case 12: emboss_program(out, info, base, kind == 9); return;
    case 10: return;
    default: out->program = ZR_MATERIAL_PROGRAM_NONE; return;
    }
    for (k = 0; k < 3; k++) {
        out->specular[k] = info->specular[k] * draw.fade;
        if (out->program != ZR_MATERIAL_PROGRAM_HIGHLIGHT_STRIP)
            out->specular[k] *= draw.alpha;
    }
    if (out->program == ZR_MATERIAL_PROGRAM_HIGHLIGHT)
        return;
    out->second_textured = (flags & 8) != 0 && info->second_textured;
    out->second_state = *base;
    out->second_state.color_mask = (uint8_t)(((second->write_mask & 0x00FFFFFFu) != 0x00FFFFFFu ? ZR_WRITE_RGB : 0) |
                                             ((second->write_mask & 0xFF000000u) != 0xFF000000u ? ZR_WRITE_A : 0));
    out->second_state.mask_write = ZR_MASK_KEEP;
    x3_draw_test(&out->second_state, second->alpha_test, second->alpha_method, second->alpha_reference,
                 second->alpha_fail, second->dest_test, second->dest_mode, second->depth_test, second->depth_method);
    x3_draw_depth_write(&out->second_state, 0);
    fix = info->blend_second_fix * info->value1 * draw.alpha;
    if ((draw.flag_bits & 0x800) && !(flags & 0x400))
        fix = 0.0f;
    fixed = (int)fix;
    x3_draw_blend(&out->second_state, (int)(info->blend_second & 3), (int)((info->blend_second >> 2) & 3),
                  (int)((info->blend_second >> 4) & 3), (int)((info->blend_second >> 6) & 3), fixed & 0xFF);
    out->second_state.fog = 0;
}

/* The material states and flags of the model for the part, from the cache when its values did not
 * change. */
static int material_tables(ZrModel *model, const ZrModelInfo *info, const PxyPassValues *pass, const ZrState *base,
                           int vertex_color) {
    u32 key[24];
    uint32_t i;

    material_key(key, pass);
    if (materials.states != 0 && materials.serial == x3_nml_frame_serial() && materials.model == model &&
        memcmp(materials.key, key, sizeof(key)) == 0)
        return 1;
    materials.states = x3_nml_frame_alloc((size_t)info->material_count * sizeof(ZrState));
    materials.programs = x3_nml_frame_alloc((size_t)info->material_count * sizeof(ZrMaterialProgram));
    materials.flags = x3_nml_frame_alloc((size_t)info->material_count * sizeof(u32));
    materials.scroll_slot = x3_nml_frame_alloc((size_t)info->material_count * sizeof(*materials.scroll_slot));
    materials.scroll_scale = x3_nml_frame_alloc((size_t)info->material_count * sizeof(*materials.scroll_scale));
    materials.opacity = x3_nml_frame_alloc((size_t)info->material_count * sizeof(float));
    materials.file_opacity = x3_nml_frame_alloc((size_t)info->material_count * sizeof(float));
    if (materials.states == 0 || materials.programs == 0 || materials.flags == 0 || materials.scroll_slot == 0 ||
        materials.scroll_scale == 0 || materials.opacity == 0 || materials.file_opacity == 0) {
        materials.states = 0;
        return 0;
    }
    materials.scrolls = 0;
    materials.translucent = 0;
    materials.has_unlit_kind = 0;
    materials.has_env_program = 0;
    materials.has_black_exempt = 0;
    for (i = 0; i < info->material_count; i++) {
        ZrModelMaterialInfo material;
        int k;

        memset(&material, 0, sizeof(material));
        zr_model_material(model, i, &material);
        materials.file_opacity[i] = material.alpha_scale;
        /* Material flag 0x2000: the material batch took 1 less the value of the track table at its
         * place as the opacity, and multiplied the value beside its flags by the same. */
        if (material.opacity_slot < 32 && draw.tracks != 0) {
            float keep = 1.0f - draw.tracks[material.opacity_slot];

            material.alpha_scale = keep;
            material.value1 *= keep;
        }
        material_state(&materials.states[i], &material, base);
        material_program(&materials.programs[i], &material, base, vertex_color);
        materials.flags[i] = material.flags;
        if (material.flags & 1)
            materials.has_unlit_kind = 1;
        if (material.flags & 0x400)
            materials.has_black_exempt = 1;
        if (materials.programs[i].program == ZR_MATERIAL_PROGRAM_ENVIRONMENT)
            materials.has_env_program = 1;
        materials.opacity[i] = material.alpha_scale;
        if (material.alpha_scale != 1.0f || material.alpha_scale != materials.file_opacity[i])
            materials.translucent = 1;
        for (k = 0; k < 4; k++) {
            materials.scroll_slot[i][k] = (u8)(material.scroll_slot[k] < 32 ? material.scroll_slot[k] : 0);
            materials.scroll_scale[i][k] = material.scroll_slot[k] < 32 ? material.scroll_scale[k] : 0.0f;
            /* Slot 0 is no track's: the table's value there stayed 0. */
            if (materials.scroll_slot[i][k] != 0)
                materials.scrolls = 1;
        }
    }
    materials.serial = x3_nml_frame_serial();
    materials.model = model;
    memcpy(materials.key, key, sizeof(key));
    materials.count = info->material_count;
    return 1;
}

/*
 * The lights of the part's lit materials that differ from the part's (null for those that take
 * them). A material batch under the black fog switch cleared the six light colours, both ambients
 * and the point light colours, unless the material had flag 0x400. The vertex routine of a material
 * with flag 1 cleared the six light colours and set both ambients to 1: its colour is the vertex
 * colour plus the point lights, which the black fog switch cleared as well. The break-up program's
 * routine had no such case. The E.S. battle program (mode 4) drew the kinds 8 and 11 with the routine of the field
 * program: those materials take a copy of the lights that names it.
 */
static const ZrLightParams **material_lights(int black) {
    const ZrLightParams **lights;
    ZrLightParams *made_lights[2][2][2] = {{{0}}}; /* by field routine, unlit kind and cleared */
    uint32_t i;
    int k;
    int any_unlit = materials.has_unlit_kind && x3_xglPacketMode != 1 && x3_xglPacketMode != 2;
    int any_field = x3_xglPacketMode == 4 && materials.has_env_program;

    if (!black && !any_unlit && !any_field)
        return 0;
    if (black && x3_xglPacketMode == 1 && !materials.has_black_exempt)
        return 0;
    lights = x3_nml_frame_alloc((size_t)materials.count * sizeof(*lights));
    if (lights == 0)
        return 0;
    for (i = 0; i < materials.count; i++) {
        u32 flags = materials.flags[i];
        int cleared = black && !(flags & 0x400);
        int unlit_kind = (flags & 1) && x3_xglPacketMode != 1 && x3_xglPacketMode != 2;
        int field = x3_xglPacketMode == 4 && materials.programs[i].program == ZR_MATERIAL_PROGRAM_ENVIRONMENT;
        ZrLightParams **slot = &made_lights[field][unlit_kind][cleared];

        lights[i] = 0;
        if (!field && !unlit_kind && !cleared)
            continue;
        if (*slot == 0) {
            ZrLightParams *made = x3_nml_frame_copy(&draw.lights, sizeof(draw.lights));

            if (made == 0)
                return 0;
            if (field)
                made->program = ZR_LIGHT_PROGRAM_FIELD;
            if (unlit_kind || cleared) {
                memset(made->color, 0, sizeof(made->color));
                memset(made->color_more, 0, sizeof(made->color_more));
                for (k = 0; k < 3; k++)
                    made->ambient[k] = made->ambient_lower[k] = unlit_kind ? 1.0f : 0.0f;
            }
            if (cleared)
                made->point_count = 0;
            *slot = made;
        }
        lights[i] = *slot;
    }
    return lights;
}

/* Nonzero when every material of the part is drawn by the field routine of the E.S. battle program. */
static int all_field_runs(void) {
    uint32_t i;

    for (i = 0; i < materials.count; i++) {
        if (materials.programs[i].program != ZR_MATERIAL_PROGRAM_ENVIRONMENT)
            return 0;
    }
    return materials.count != 0;
}

/*
 * The multiply colours of the part's materials, from the multiply colour of the part.
 *
 * Every program took the alpha of a material from one value that the material batch made: the
 * model's alpha scale (the last lane of the render flags, x3_pxyPacketUploadFlagsAndFade) times the
 * opacity of the material batch, and that product times the opacity once more. The vertex colour
 * program multiplied the vertex alpha by it. The lit programs multiplied the vertex alpha by it
 * where the render services take the alpha scale of the material once, so their lane carries the
 * second factor alone. Under the black fog switch (black) the material batch of the vertex colour
 * program also cleared the global colour (red, green and blue) unless the material had flag 0x400.
 */
static const float *material_multiply(const float multiply[4], int vertex_color, int black) {
    float *out;
    uint32_t i;

    out = x3_nml_frame_alloc((size_t)materials.count * 4 * sizeof(float));
    if (out == 0)
        return 0;
    for (i = 0; i < materials.count; i++) {
        int keep = !(vertex_color && black) || (materials.flags[i] & 0x400) != 0;
        float opacity = materials.opacity[i], file = materials.file_opacity[i];

        out[i * 4 + 0] = keep ? multiply[0] : 0.0f;
        out[i * 4 + 1] = keep ? multiply[1] : 0.0f;
        out[i * 4 + 2] = keep ? multiply[2] : 0.0f;
        if (vertex_color)
            out[i * 4 + 3] = multiply[3] * opacity * opacity;
        else if (opacity == file)
            out[i * 4 + 3] = multiply[3] * opacity;
        else
            /* The render services take the twin's opacity once: the lane carries the rest. */
            out[i * 4 + 3] = file != 0.0f ? multiply[3] * opacity * opacity / file : 0.0f;
    }
    return out;
}

/*
 * The scroll of the texture coordinates of each material (ZrDrawItem.material_scroll). The vertex
 * program read four values of the track table in its memory, which pxyPacketUploadModelState sent with
 * the model of the batch when its header has flag 4 (the value of track k at k + 1, see
 * pxyEvaluateTracks. Draw.tracks), each from the place the material states, and took them times
 * the material's factors: the first layer's s and t, then the second layer's, each t taken from 0.
 * Null when no material of the model reads a track: the table's first value belongs to no track
 * and stays 0. A model drawn in its parent's batch read the parent's table.
 */
static const float *material_scroll(void) {
    const float *table = draw.tracks;
    float *out;
    uint32_t i;
    int k;

    if (!materials.scrolls || table == 0)
        return 0;
    out = x3_nml_frame_alloc((size_t)materials.count * 4 * sizeof(float));
    if (out == 0)
        return 0;
    for (i = 0; i < materials.count; i++) {
        for (k = 0; k < 4; k++) {
            float value = table[materials.scroll_slot[i][k]] * materials.scroll_scale[i][k];

            out[i * 4 + k] = (k & 1) ? 0.0f - value : value;
        }
    }
    return out;
}

/* ---- The projected shadows (draw modes 1, 4 and 5, pxyDrawShadowPass) ----
 *
 * The original drew each caster's shadow into the first 256 x 256 pixels of the texture page and
 * then drew the receivers again with that texture projected onto them:
 *   1. pxyPacketQueueAlphaMsbSprite: the top 256 lines of the page black, alpha 0x80.
 *   2. The caster in part style 3: its parts through the shadow's projector (PxyShadow.project, from
 *      the world to the page's drawing coordinates), only their coverage counting.
 *   3. pxyPacketQueueShadowFade: a sprite that wrote, where a caster covered, (0x80, 0x80, 0x80, 0x80 - L) for
 *      draw modes 1 and 5 and (L, L, L, 0x80) for draw mode 4, L the shadow level (the strength times
 *      the scale times the camera's fog value). Then three times the region copied to the right half
 *      of the page and back, each copy with bilinear sampling on texel borders (half a texel off,
 *      which spread the shadow by a binomial of seven taps and moved it three texels, the three the
 *      projector's offset 2045 takes back). Last a border of black with alpha 0x80.
 *   4. pxyDrawShadowCaster: the receivers in part style 4, the region clamped, blended by the
 *      shadow's register (Cd As for 0x89, Cd - Cs As for 0x42).
 * Here the casters are drawn into an auxiliary target of 256 x 256 pixels (its own depth and mask)
 * with the level as their flat colour, and the steps after it on the texture page of port/x3_gs_page.c.
 */
/* The shadow region of the page: 128 x 64 pixels at its top left corner (Episode II's was 256 x 256). */
#define SHADOW_WIDTH 128
#define SHADOW_HEIGHT 64
/* The column where the soft pass puts its copy of the region: the middle of the picture's 512 pixels. */
#define SHADOW_COPY_X 256

static struct {
    int open;  /* the casters' target is the target */
    int view;  /* the casters' view is open */
    int ready; /* the texture page holds the shadow of this pass */
    const PxyShadow *shadow;
    u64 blend; /* the receivers' blend register */
} shadow_pass;

/* The shadow level of a model: 128 times the strength, the scale and the camera's fog value. */
static int shadow_level(const PxyPacket *packet) {
    return (int)(packet->shadowAlpha * 128.0f * packet->mainAlpha *
                 (float)packet->cameraFog[x3_pxyCachedCameraArg & 3] / 4080.0f);
}

/* A sprite of the texture page (the pages of port/x3_gs_page.c): corners and texels in pixels of the page. The
 * texels are given as the original's, and the rasteriser sampled a pixel at its corner: half a texel
 * is taken off so that the sample lies where the original's did. PORT: the shadow is a texture, not a
 * part of the screen: its region keeps its 256 x 256 pixels at the left of the page in a wider picture
 * (ZR_ANCHOR_PICTURE), and the page's texels are read in pixels of the picture's width. */
static void shadow_page_sprite(ZrFrame *frame, int slot, int aux, int x0, int y0, int x1, int y1, float u0, float v0,
                               float u1, float v1, uint32_t rgba) {
    ZrState state;
    Zr2dVertex corners[2];

    x3_gsPageState(&state, slot, 1, 1);
    state.anchor = ZR_ANCHOR_PICTURE;
    if (slot < 0 && !aux && x0 == 0 && y0 == 0 && x1 >= zr_frame_picture_width(frame) && y1 >= 448)
        state.area_scaled = 0;
    if (aux)
        state.texture.kind = ZR_TEXTURE_AUX;
    x3_gsPageVertex(&corners[0], x0 << 4, y0 << 4, 0, rgba, 0, 0);
    x3_gsPageVertex(&corners[1], x1 << 4, y1 << 4, 0, rgba, 0, 0);
    if (aux) {
        /* The auxiliary target has the region's own size. */
        corners[0].s = u0 / SHADOW_WIDTH;
        corners[0].t = v0 / SHADOW_HEIGHT;
        corners[1].s = u1 / SHADOW_WIDTH;
        corners[1].t = v1 / SHADOW_HEIGHT;
    } else if (slot >= 0) {
        const float width = (float)zr_frame_picture_width(frame);

        corners[0].s = zgs_console_div((u0 - 0.5f), width);
        corners[0].t = (v0 - 0.5f) / 448.0f;
        corners[1].s = zgs_console_div((u1 - 0.5f), width);
        corners[1].t = (v1 - 0.5f) / 448.0f;
    }
    zr_2d_set_state(frame, &state);
    zr_2d_sprite(frame, corners);
}

/* Step 1: the casters' target, black with alpha 0x80 (no shadow). */
void x3_pxyPacketQueueAlphaMsbSprite(void) {
    ZrFrame *frame = x3_frame_session() != 0 ? x3_frame_current() : 0;
    ZrState state;

    shadow_pass.ready = 0;
    if (frame == 0)
        return;
    view_close();
    zr_target_aux_begin(frame, SHADOW_WIDTH, SHADOW_HEIGHT);
    x3_draw_state(&state);
    x3_draw_depth_write(&state, 0);
    state.anchor = ZR_ANCHOR_PICTURE;
    x3_draw_fill(&state, 0, 0, SHADOW_WIDTH, SHADOW_HEIGHT, 0, 0x80000000u);
    shadow_pass.open = 1;
}

/*
 * Step 2, a part of a caster in part style 3. The projector gives the page's drawing coordinates
 * with w 1. The view takes them back to a clip space over the region (its centre at 1856, 1856, 64
 * pixels to each side across and 32 down and up) and its screen scale brings them out again. The part is drawn as one
 * flat colour, the level of the soft sprite of step 3: the alpha 0x80 - L (draw modes 1 and 5) or the colour L (draw
 * mode 4), with the depth test always passing and no depth written.
 */
static void shadow_caster_part(ZrFrame *frame, PxyPacket *packet, PxyPart *part, ZrModel *model,
                               ZrTextureSet *textures) {
    const PxyShadow *shadow = packet->currentShadow;
    ZrDrawItem item;
    ZrLightParams lights;
    float *matrix;
    int level, lane, mode4;

    if (!shadow_pass.open || shadow == 0)
        return;
    if (!shadow_pass.view) {
        ZrViewParams view;
        int i;

        memset(&view, 0, sizeof(view));
        for (i = 0; i < 4; i++) {
            const float *row = shadow->project.rows[i];

            view.clip_matrix[i * 4 + 0] = (row[0] - 1856.0f * row[3]) / 64.0f;
            view.clip_matrix[i * 4 + 1] = (row[1] - 1856.0f * row[3]) / 32.0f;
            view.clip_matrix[i * 4 + 2] = row[2] / 8388608.0f;
            view.clip_matrix[i * 4 + 3] = row[3];
        }
        view.screen_scale[0] = 64.0f;
        view.screen_scale[1] = 32.0f;
        view.screen_scale[2] = 8388608.0f;
        view.screen_offset[0] = 1856.0f;
        view.screen_offset[1] = 1856.0f;
        view.screen_offset[2] = 8388608.0f;
        view.draw_origin[0] = 1792.0f;
        view.draw_origin[1] = 1824.0f;
        view.fog_params[0] = view.fog_params[1] = view.fog_params[2] = 255.0f;
        zr_scene_begin_view(frame, &view);
        shadow_pass.view = 1;
    }
    matrix = x3_nml_frame_copy(draw.part_matrix, sizeof(Matrix4));
    if (matrix == 0)
        return;
    mode4 = packet->shadowMode == 4;
    level = shadow_level(packet);
    lane = mode4 ? level : 0x80 - level;
    if (lane < 0)
        lane = 0;
    memset(&lights, 0, sizeof(lights));
    lights.ambient[3] = (float)lane;
    zr_draw_item_default(&item, model, textures, (u32)part->entryIndex);
    item.key =
        ((uint64_t)(uintptr_t)packet->modelHeader << 16) ^ (uint64_t)(part - packet->parts) ^ 0x5000000000000000ull;
    item.family = ZR_FAMILY_DROP;
    item.role = ZR_ROLE_AUX;
    item.pass = (uint16_t)x3_pxySecondPass;
    item.sides = ZR_SIDES_BOTH;
    x3_draw_state(&item.state);
    x3_draw_test(&item.state, 0, 0, 0, 0, 0, 0, 1, 1);
    x3_draw_depth_write(&item.state, 0);
    item.state.color_mask = mode4 ? ZR_WRITE_RGB : ZR_WRITE_A;
    item.state.anchor = ZR_ANCHOR_PICTURE;
    item.lights = x3_nml_frame_copy(&lights, sizeof(lights));
    item.part_matrix = matrix;
    item.bone_matrices = draw.bones;
    item.bone_count = draw.bone_count;
    zr_scene_draw(frame, &item, 1);
}

/* Step 3: the casters' picture onto the texture page, the soft pass (one, where Episode II made three) and the
 * border. The rest of the page is black with alpha 0x80, as the original's clamp to the region read it. */
void x3_pxyPacketQueueShadowFade(u32 frameBase, PxyPacket *packet) {
    ZrFrame *frame = x3_frame_session() != 0 ? x3_frame_current() : 0;
    int slot;

    (void)frameBase;
    if (frame == 0 || !shadow_pass.open)
        return;
    if (shadow_pass.view) {
        zr_scene_end_view(frame);
        shadow_pass.view = 0;
    }
    zr_target_aux_end(frame);
    shadow_pass.open = 0;
    if (packet->currentShadow == 0 || !x3_gsPageTarget(X3_GS_PAGE_TEXTURE))
        return;
    shadow_page_sprite(frame, -1, 0, 0, 0, zr_frame_picture_width(frame), 448, 0, 0, 0, 0, 0x80000000u);
    shadow_page_sprite(frame, -1, 1, 0, 0, SHADOW_WIDTH, SHADOW_HEIGHT, 0, 0, SHADOW_WIDTH, SHADOW_HEIGHT, 0x80808080u);
    /* The soft pass: the inside of the region copied beside it with a filter and back. */
    slot = x3_gsPageTexture(X3_GS_PAGE_TEXTURE);
    shadow_page_sprite(frame, slot, 0, SHADOW_COPY_X + 1, 1, SHADOW_COPY_X + SHADOW_WIDTH - 1, SHADOW_HEIGHT - 1, 1, 1,
                       SHADOW_WIDTH - 1, SHADOW_HEIGHT - 1, 0x80808080u);
    slot = x3_gsPageTexture(X3_GS_PAGE_TEXTURE);
    shadow_page_sprite(frame, slot, 0, 1, 1, SHADOW_WIDTH - 1, SHADOW_HEIGHT - 1, SHADOW_COPY_X + 1, 1,
                       SHADOW_COPY_X + SHADOW_WIDTH - 1, SHADOW_HEIGHT - 1, 0x80808080u);
    /* The border: the line strip around the region. The right strip also clears the scratch copy
     * beside it ([SHADOW_COPY_X+1..SHADOW_COPY_X+SHADOW_WIDTH-1, 1..SHADOW_HEIGHT-1]) back to
     * no-shadow so receiver UVs outside [0, SHADOW_WIDTH) never sample a detached ghost silhouette
     * (the original clamped to [0, SHADOW_WIDTH-1] via GS REGION_CLAMP). */
    shadow_page_sprite(frame, -1, 0, 0, 0, SHADOW_WIDTH, 1, 0, 0, 0, 0, 0x80000000u);
    shadow_page_sprite(frame, -1, 0, 0, SHADOW_HEIGHT - 1, SHADOW_WIDTH, SHADOW_HEIGHT, 0, 0, 0, 0, 0x80000000u);
    shadow_page_sprite(frame, -1, 0, 0, 0, 1, SHADOW_HEIGHT, 0, 0, 0, 0, 0x80000000u);
    shadow_page_sprite(frame, -1, 0, SHADOW_WIDTH - 1, 0, SHADOW_COPY_X + SHADOW_WIDTH, SHADOW_HEIGHT, 0, 0, 0, 0,
                       0x80000000u);
    x3_gsPageDone();
    shadow_pass.shadow = packet->currentShadow;
    shadow_pass.blend = packet->currentShadow->alphaData;
    shadow_pass.ready = 1;
}

/*
 * Step 4, a part of a receiver in part style 4: the part drawn again with the shadow texture projected
 * onto it (the projected texture family). The projector takes the world through the shadow's texture
 * matrix (PxyShadow.textureInverse) and its window (PxyShadow.uv, over the texture page). The colour is
 * the texel as it is (the receiver routines wrote 128 in every lane). The blend is the shadow's
 * register, with the tests and masks of the pass. The routines dropped the triangles of a vertex
 * whose normal turned away from the light's direction or from the shadow's centre (the receiver
 * words, x3_pxyEmitShadowReceiver), the vertex colour program not with pxyFlags 0x20000.
 * Not done: the vertex colour program's receivers of draw mode 4 took the colour 128 less the
 * distance from the centre across the ground times the receiver's scale (held to 0 to 128) in
 * place of 128, and drew 16 units of depth nearer.
 */
static void shadow_receiver_part(ZrFrame *frame, PxyPacket *packet, PxyPart *part, ZrModel *model,
                                 ZrTextureSet *textures, const PxyPassValues *pass) {
    const PxyShadow *shadow = shadow_pass.shadow;
    ZrProjectionParams projection;
    ZrDrawItem item;
    float *matrix;
    u64 blend = shadow_pass.blend;
    int slot;

    if (!shadow_pass.ready || shadow == 0)
        return;
    slot = x3_gsPageTexture(X3_GS_PAGE_TEXTURE);
    if (slot < 0)
        return;
    matrix = x3_nml_frame_copy(draw.part_matrix, sizeof(Matrix4));
    if (matrix == 0)
        return;
    memset(&projection, 0, sizeof(projection));
    projection.kind = ZR_PROJECTION_SHADE;
    memcpy(projection.matrix, shadow->textureInverse.rows, sizeof(projection.matrix));
    /* The window over the page, whose 448 lines and the picture's width the capture holds. */
    projection.uv_window[0] = shadow->uv.vector.x * (zgs_console_div(512.0f, (float)zr_frame_picture_width(frame)));
    projection.uv_window[1] = shadow->uv.vector.y * (zgs_console_div(512.0f, (float)zr_frame_picture_width(frame)));
    projection.uv_window[2] = shadow->uv.vector.z * (512.0f / 448.0f);
    projection.uv_window[3] = shadow->uv.vector.w * (512.0f / 448.0f);
    zr_draw_item_default(&item, model, textures, (u32)part->entryIndex);
    item.key =
        ((uint64_t)(uintptr_t)packet->modelHeader << 16) ^ (uint64_t)(part - packet->parts) ^ 0x4000000000000000ull;
    item.family = ZR_FAMILY_PROREAL;
    item.variant = (packet->modelHeader->flags & 1) ? ZR_VARIANT_VERTEX_COLOR : ZR_VARIANT_LIGHT;
    item.role = ZR_ROLE_REDRAW;
    item.pass = (uint16_t)x3_pxySecondPass;
    item.sides = ZR_SIDES_BOTH;
    item.flags |= ZR_ITEM_STATE_TEXTURE;
    x3_draw_state(&item.state);
    item.state.anchor = ZR_ANCHOR_PICTURE;
    item.state.color_mask = (uint8_t)(((pass->write_mask & 0x00FFFFFFu) != 0x00FFFFFFu ? ZR_WRITE_RGB : 0) |
                                      ((pass->write_mask & 0xFF000000u) != 0xFF000000u ? ZR_WRITE_A : 0));
    item.state.mask_write =
        pass->alpha_correction && (pass->write_mask & 0x80000000u) == 0 ? ZR_MASK_SET : ZR_MASK_KEEP;
    x3_draw_test(&item.state, pass->alpha_test, pass->alpha_method, pass->alpha_reference, pass->alpha_fail,
                 pass->dest_test, pass->dest_mode, pass->depth_test, pass->depth_method);
    x3_draw_depth_write(&item.state, !pass->depth_masked);
    x3_draw_blend(&item.state, (int)(blend & 3), (int)((blend >> 2) & 3), (int)((blend >> 4) & 3),
                  (int)((blend >> 6) & 3), (int)((blend >> 32) & 0xFF));
    item.state.texture.kind = ZR_TEXTURE_CAPTURE;
    item.state.texture.slot = (uint8_t)slot;
    item.state.texture_function = ZR_TFX_MODULATE;
    item.state.texture_alpha = 1;
    item.state.filter_linear = 1;
    item.state.clamp_u = item.state.clamp_v = 1;
    if (x3_pxyCachedCamera != 0) {
        const Vector4 *window = &x3_pxyCachedCamera->screen.window.vector;

        if (window->z > window->x && window->w > window->y) {
            item.state.scissor_enable = 1;
            item.state.scissor[0] = (int16_t)(int)(window->x);
            item.state.scissor[1] = (int16_t)(int)(window->y);
            item.state.scissor[2] = (int16_t)(int)(window->z - window->x);
            item.state.scissor[3] = (int16_t)(int)(window->w - window->y);
        }
    }
    item.projection = x3_nml_frame_copy(&projection, sizeof(projection));
    item.part_matrix = matrix;
    item.bone_matrices = draw.bones;
    item.bone_count = draw.bone_count;
    for (int i = 0; i < 4; i++)
        item.multiply_color[i] = 1.0f;
    /* The receiver routines of both programs wrote 128 in every lane of every vertex: the texel as
     * it is. */
    item.flags |= ZR_ITEM_FLAT_COLOR;
    item.flat_color = 0x80808080u;
    /* They left out the triangles of a vertex whose normal turns away from the light or from the
     * shadow's centre, except in the vertex colour program with pxyFlags 0x20000. */
    if (!(draw.receiver_all && (packet->modelHeader->flags & 1)))
        item.facing_drop = x3_nml_frame_copy(draw.receiver_drop, sizeof(draw.receiver_drop));
    /* In map mode, clip planes (draw.flag_bits & 0x200 / renderStatus & 0x4000) drop shadow
     * receiver vertices outside the caster's height bounds. */
    if (x3_xglPacketMode == 1 && (draw.flag_bits & 0x200)) {
        const PxyPlaneTable *planes = packet->clipPlanes != 0 ? packet->clipPlanes : draw.clip_planes;

        if (planes != 0) {
            float drop[8];

            memcpy(&drop[0], planes->plane[0].row.component, 4 * sizeof(float));
            memcpy(&drop[4], planes->plane[1].row.component, 4 * sizeof(float));
            item.plane_drop = x3_nml_frame_copy(drop, sizeof(drop));
        }
    }
    zr_scene_draw(frame, &item, 1);
}

/* ---- The render services' own shadows (video.shadows = dynamic) ----
 *
 * With them the game's own shadows are left out (the projected and circle shadows of the model
 * library, the actors' shadows) and the models that had one cast from their geometry instead: the
 * models with a shadow mode of their own (draw modes 1 to 5) and the models of the actors whose
 * shadow kind draws (x3_pxyMarkShadowCaster). The map, lit by its vertex colours, never casts. Before
 * the cameras' views the flush draws the opaque parts of the casters once into the shadow pass
 * (x3_pxyShadowCastersBegin, the batches of draw mode 0, x3_pxyShadowCastersEnd). Every part the
 * picture draws names its model as its object, so that a model casts nothing on itself.
 */
#define CASTER_MARKS 256
#define X3_SHADOW_SCALE 1.0f
#define X3_SHADOW_SCALE_ES 5.0f
static const PxyModelHeader *caster_marks[CASTER_MARKS];
static int caster_mark_count;
static int casters_on;

void x3_pxyMarkShadowCaster(const void *modelPack) {
    int i;

    if (modelPack == 0)
        return;
    for (i = 0; i < caster_mark_count; i++)
        if (caster_marks[i] == modelPack)
            return;
    if (caster_mark_count < CASTER_MARKS)
        caster_marks[caster_mark_count++] = modelPack;
}

/* The root submitted packet of the current batch (identical for the model, its sub-packs and
 * attached children across both the shadow pass and the main pass). */
static const PxyPacket *batch_root_packet(const PxyPacket *packet) {
    if (x3_pxyDrawWork.batch != 0 && x3_pxyDrawWork.batch->packet != 0)
        return x3_pxyDrawWork.batch->packet;
    return packet;
}

/* The model pack a model belongs to: one of the marked packs that holds its header, or null. */
static const void *packet_pack(const PxyPacket *packet) {
    const u8 *header = (const u8 *)packet->modelHeader;
    int i;

    for (i = 0; i < caster_mark_count; i++) {
        const u8 *pack = (const u8 *)caster_marks[i];

        if (header >= pack && header < pack + caster_marks[i]->fileSize[0])
            return pack;
    }
    return 0;
}

static int packet_casts(const PxyPacket *packet) {
    const PxyPacket *root = batch_root_packet(packet);
    unsigned int serial = x3_nml_frame_serial();
    int casts;

    if (packet_prop_cache.serial != serial) {
        packet_prop_cache.serial = serial;
        packet_prop_cache.actor_packet = 0;
        packet_prop_cache.casts_packet = 0;
    } else if (packet_prop_cache.casts_packet == packet && packet_prop_cache.casts_root == root &&
               packet_prop_cache.casts_mark_count == caster_mark_count) {
        return packet_prop_cache.casts;
    }
    if ((packet->modelHeader->flags & 1) || (root->modelHeader->flags & 1))
        casts = 0;
    else
        casts = packet->shadowMode != 0 || root->shadowMode != 0 || packet_pack(packet) != 0 || packet_pack(root) != 0;
    packet_prop_cache.casts_packet = packet;
    packet_prop_cache.casts_root = root;
    packet_prop_cache.casts_mark_count = caster_mark_count;
    packet_prop_cache.casts = casts;
    return casts;
}

int x3_pxyPacketIsShadowCaster(const PxyPacket *packet) {
    if (packet == 0 || packet->modelHeader == 0 || (packet->modelHeader->flags & 1))
        return 0;
    return packet->shadowMode != 0 || packet_pack(packet) != 0;
}

/* main/xenoActor.c */
extern XenoActor **x3_XenoActorActiveTable;
extern int x3_XenoActorPoolCount;

/* Whether a model is the model of an actor of the pool (a character, an enemy or a mech). */
static int packet_is_actor(const PxyPacket *packet) {
    const PxyPacket *root = batch_root_packet(packet);
    unsigned int serial = x3_nml_frame_serial();
    int i, found = 0;

    if (packet_prop_cache.serial != serial) {
        packet_prop_cache.serial = serial;
        packet_prop_cache.actor_packet = 0;
        packet_prop_cache.casts_packet = 0;
    } else if (packet_prop_cache.actor_packet == packet && packet_prop_cache.actor_root == root) {
        return packet_prop_cache.is_actor;
    }
    for (i = 0; x3_XenoActorActiveTable != 0 && i < x3_XenoActorPoolCount; i++) {
        const XenoActor *actor = x3_XenoActorActiveTable[i];

        if (actor != 0 && (actor->rsrc[XAct_Rsrc_MDL] == (const void *)packet->modelHeader ||
                           actor->rsrc[XAct_Rsrc_MDL] == (const void *)root->modelHeader)) {
            found = 1;
            break;
        }
    }
    packet_prop_cache.actor_packet = packet;
    packet_prop_cache.actor_root = root;
    packet_prop_cache.is_actor = found;
    return found;
}

/* The object of a model's parts for the shadows: the batch's root instance packet so distinct
 * instances sharing one model file get separate owners while sub-packs and attached children
 * share their parent's owner, 0 for the map. */
static uint32_t packet_owner(const PxyPacket *packet) {
    const PxyPacket *root = batch_root_packet(packet);

    if ((packet->modelHeader->flags & 1) || (root->modelHeader->flags & 1))
        return 0;
    return (uint32_t)(((uintptr_t)root >> 4) & 0x7FFFFFFFu) | 1u;
}

/*
 * Opens the shadow pass of the frame for the main camera (camera 0) with the light set of the model
 * light (the light set of the scene from its directions, colours and ambient) and the direction the
 * original's projected shadows took (pxySetupShadowProjector): the light's shadow vector when it has
 * one, else the first light's direction across the ground with a rise of 2 (its own rise in the
 * field). Returns 1 when the casters are to be drawn.
 */
int x3_pxyShadowCastersBegin(const XglLightSet *light, int fieldRise) {
    ZrFrame *frame = x3_frame_session() != 0 ? x3_frame_current() : 0;
    XglCamera *camera = x3_xglStudioSelectGetActiveCamera(0);
    ZrSceneLightSet set;
    ZrViewParams view;
    float direction[3];
    float shadow_scale = X3_SHADOW_SCALE;
    uint32_t number;
    int i;

    casters_on = 0;
    if (frame == 0 || camera == 0 || light == 0 || !x3_frame_dynamic_shadows())
        return 0;
    /* On foot 1 unit is 1 metre as in Episode I. E.S. battles and E.S. field maps scale the world
     * by X3_SHADOW_SCALE_ES. */
    if (x3_pxyModeFourEnabled ||
        (x3_gGameLoopRuntimeStorage.scaleObject != 0 && x3_gGameLoopRuntimeStorage.scale16C > 1.0f))
        shadow_scale = X3_SHADOW_SCALE_ES;
    zr_scene_set_shadow_scale(x3_frame_session()->render, shadow_scale);
    memset(&set, 0, sizeof(set));
    for (i = 0; i < 3; i++) {
        memcpy(set.direction[i], light->directions[i], 3 * sizeof(float));
        memcpy(set.color[i], light->colors[i], 3 * sizeof(float));
    }
    set.ambient[0] = light->ambientColor.x;
    set.ambient[1] = light->ambientColor.y;
    set.ambient[2] = light->ambientColor.z;
    set.key_light = 0;
    number = zr_scene_add_light_set(frame, &set);
    {
        float s0 = light->shadows[0].x * light->shadows[0].x + light->shadows[0].y * light->shadows[0].y +
                   light->shadows[0].z * light->shadows[0].z;
        if (light->shadows[0].w != 0.0f && s0 > 1e-6f) {
            direction[0] = light->shadows[0].x;
            direction[1] = light->shadows[0].y;
            direction[2] = light->shadows[0].z;
        } else {
            direction[0] = light->directions[0][0];
            direction[1] = fieldRise ? light->directions[0][1] : 2.0f;
            direction[2] = light->directions[0][2];
        }
    }
    memset(&view, 0, sizeof(view));
    x3_xglCameraViewParams(camera, 1u, &view);
    view_close();
    if (!zr_scene_shadow_begin(frame, &view.camera, number, direction))
        return 0;
    casters_on = 1;
    return 1;
}

void x3_pxyShadowCastersEnd(void) {
    ZrFrame *frame = x3_frame_session() != 0 ? x3_frame_current() : 0;

    if (casters_on && frame != 0)
        zr_scene_shadow_end(frame);
    casters_on = 0;
}

/* The marks hold for the frame they were made in. */
void x3_pxyShadowCastersClear(void) {
    caster_mark_count = 0;
    packet_prop_cache.casts_packet = 0;
}

/* ---- The break-up program (status bit 0x8000) ---- */

/* The VIF commands of a part's vertex stream that the walk below reads (the converter's reader,
 * convert/x3_pxy.cpp, reads the same stream into the twin). */
#define BREAK_VIF_NOP 0x00u
#define BREAK_VIF_STCYCL 0x01u
#define BREAK_VIF_MSCNT 0x17u
#define BREAK_VIF_UNPACK 0x60u
#define BREAK_BATCH_QUADWORDS 1024u

static int break_up_warned;

#define BREAK_UP_CACHE_SLOTS 128

typedef struct BreakUpCacheEntry {
    const PxyModelHeader *header;
    int entry_index;
    uint32_t run_count;
    int valid;
    int32_t *counts;
} BreakUpCacheEntry;

static BreakUpCacheEntry break_up_cache[BREAK_UP_CACHE_SLOTS];
static int break_up_cache_used;
static int break_up_cache_next;
static uint32_t break_up_cache_gen;

static void break_up_cache_clear(void) {
    int i;
    for (i = 0; i < break_up_cache_used; i++) {
        free(break_up_cache[i].counts);
        break_up_cache[i].counts = 0;
        break_up_cache[i].header = 0;
        break_up_cache[i].valid = 0;
    }
    break_up_cache_used = 0;
    break_up_cache_next = 0;
}

/*
 * The number of the first triangle of each strip of the part's block, in the order of the twin's
 * runs (one run per strip of each vertex batch). The program counted the triangles of a vertex batch
 * of n vertices down from n - 2, one per triangle, the skipped ones at a strip's start included, and
 * the scatter of a piece reads that count. The twin does not keep the batches, so the walk reads the
 * batch sizes and the strip starts (bit 0 of the normal's last lane) from the stream again. Null when
 * the stream does not give the block's runs.
 */
static const int32_t *break_up_counts(const PxyPacket *packet, const PxyPart *part, uint32_t run_count) {
    static u32 head, last_lane[BREAK_BATCH_QUADWORDS];
    const PxyModelHeader *header = packet->modelHeader;
    const PxyTableEntry *entry;
    const u8 *at, *end;
    int32_t *counts;
    uint32_t runs = 0;
    uint32_t gen;
    int open = 0, over = 0, i;

    if (run_count == 0)
        return 0;
    gen = x3_models_generation();
    if (break_up_cache_gen != gen) {
        break_up_cache_clear();
        break_up_cache_gen = gen;
    }
    for (i = 0; i < break_up_cache_used; i++) {
        if (break_up_cache[i].header == header && break_up_cache[i].entry_index == part->entryIndex &&
            break_up_cache[i].run_count == run_count) {
            if (break_up_cache[i].valid <= 0 || break_up_cache[i].counts == 0)
                return 0;
            return x3_nml_frame_copy(break_up_cache[i].counts, (size_t)run_count * sizeof(*counts));
        }
    }
    entry = (const PxyTableEntry *)((const u8 *)header + header->offset3C) + part->entryIndex;
    at = (const u8 *)header + entry->offset;
    end = at + (size_t)entry->count * 16;
    counts = x3_nml_frame_alloc((size_t)run_count * sizeof(*counts));
    if (counts == 0)
        return 0;
    while (at + 4 <= end) {
        u32 code, command, rows, address;

        memcpy(&code, at, 4);
        at += 4;
        command = code >> 24;
        if (command == BREAK_VIF_NOP)
            continue;
        if (command == BREAK_VIF_STCYCL) {
            memset(last_lane, 0, sizeof(last_lane));
            head = 0;
            open = 1;
            continue;
        }
        if ((command & 0x60) == BREAK_VIF_UNPACK) {
            u32 lanes = ((command >> 2) & 3) + 1, shift = command & 3, lane_bytes, r;
            size_t bytes;

            rows = (code >> 16) & 0xff;
            if (rows == 0)
                rows = 256;
            address = code & 0x3ff;
            if (!open || shift > 2 || (command & 0x10) || address + rows > BREAK_BATCH_QUADWORDS)
                break;
            lane_bytes = 4u >> shift;
            bytes = ((size_t)rows * lanes * lane_bytes + 3) & ~(size_t)3;
            if (at + bytes > end)
                break;
            for (r = 0; r < rows; r++) {
                const u8 *row = at + (size_t)r * lanes * lane_bytes;
                u32 first = lane_bytes == 4   ? (u32)row[0] | (u32)row[1] << 8 | (u32)row[2] << 16 | (u32)row[3] << 24
                            : lane_bytes == 2 ? (u32)row[0] | (u32)row[1] << 8
                                              : row[0];
                const u8 *fourth = row + 3 * lane_bytes;

                if (address + r == 0)
                    head = first;
                last_lane[address + r] = lanes < 4         ? 0u
                                         : lane_bytes == 4 ? (u32)fourth[0] | (u32)fourth[1] << 8 |
                                                                 (u32)fourth[2] << 16 | (u32)fourth[3] << 24
                                         : lane_bytes == 2 ? (u32)fourth[0] | (u32)fourth[1] << 8
                                                           : fourth[0];
            }
            at += bytes;
            continue;
        }
        if (command != BREAK_VIF_MSCNT || !open)
            break;
        open = 0;
        if (head & 0x8000) {
            /* A vertex batch: its normals follow its n positions, and a strip starts at a vertex
             * with bit 0 of the normal's last lane. */
            u32 n = head & 0x7fff, start = 0, v;

            if (n == 0 || 2 * n + 1 > BREAK_BATCH_QUADWORDS)
                break;
            for (v = 1; v <= n; v++) {
                if (v < n && !(last_lane[n + 1 + v] & 1))
                    continue;
                if (runs >= run_count) {
                    over = 1;
                    break;
                }
                counts[runs++] = (int32_t)n - 2 - (int32_t)start;
                start = v;
            }
        }
    }
    {
        int slot;
        BreakUpCacheEntry *ce;

        if (break_up_cache_used < BREAK_UP_CACHE_SLOTS) {
            slot = break_up_cache_used++;
        } else {
            slot = break_up_cache_next;
            break_up_cache_next = (break_up_cache_next + 1) % BREAK_UP_CACHE_SLOTS;
            free(break_up_cache[slot].counts);
            break_up_cache[slot].counts = 0;
        }
        ce = &break_up_cache[slot];
        ce->header = header;
        ce->entry_index = part->entryIndex;
        ce->run_count = run_count;
        if (over || runs != run_count) {
            ce->valid = -1;
            ce->counts = 0;
            if (!break_up_warned) {
                break_up_warned = 1;
                zlog_write(zlog_channel("x3.draw"), ZLOG_WARN,
                           "the break-up of '%s' found %u%s strips in part %d's stream where its twin has %u runs: "
                           "every strip of it counts its triangles from 0",
                           header->name, runs, over ? " or more" : "", part->entryIndex, run_count);
            }
            return 0;
        }
        ce->counts = malloc((size_t)run_count * sizeof(*counts));
        if (ce->counts != 0) {
            memcpy(ce->counts, counts, (size_t)run_count * sizeof(*counts));
            ce->valid = 1;
        } else {
            ce->valid = 0;
        }
    }
    return counts;
}

/*
 * The break-up of the part (ZrBreakUp) from what pxyPacketUploadMatrices sent the program for a model
 * with status bit 0x8000: the turning matrix of pxyPacketStepRotation, the time, the sign (-1 for the
 * count 2), the count, the offset of the model's centre from its place, the part's bit in the mask,
 * the scale (at least 1) as its inverse and the push, and the model's first plane. The count chose
 * the routine (1 and 2 the drift, 3 the burst, 4 the swirl) and the program drew nothing for any other
 * count. The pieces move only for a part whose bit is set, with the plane sent. Returns 0 when the part
 * is not drawn.
 */
static int break_up_item(ZrDrawItem *item, const PxyPacket *packet, const PxyPart *part, ZrModel *model) {
    ZrModelBlockInfo block;
    ZrBreakUp *b;
    int count = packet->breakupMode, i, k;
    float scale;

    if (count < 1 || count > 4)
        return 0;
    b = x3_nml_frame_alloc(sizeof(*b));
    if (b == 0)
        return 0;
    memset(b, 0, sizeof(*b));
    b->mode = count == 3 ? ZR_BREAK_UP_BURST : count == 4 ? ZR_BREAK_UP_SWIRL : ZR_BREAK_UP_DRIFT;
    if ((draw.flag_bits & 0x1000) && packet->clipPlanes != 0 && packet->breakupMask != 0) {
        u32 word;
        int index = part->matrixIndex;

        word = packet->breakupMask[index >> 5];
        b->moves = (word & (1u << (index & 0x1F))) != 0;
    }
    if (packet->clipPlanes != 0) {
        b->plane[0] = packet->clipPlanes->plane[0].row.component[0];
        b->plane[1] = packet->clipPlanes->plane[0].row.component[1];
        b->plane[2] = packet->clipPlanes->plane[0].row.component[2];
        b->plane[3] = packet->clipPlanes->plane[0].row.component[3];
    }
    for (i = 0; i < 3; i++)
        for (k = 0; k < 3; k++)
            b->rotation[i][k] = pxyBreakBlock.matrix.rows[i][k];
    b->centre[0] = packet->modelPosition.x - packet->drawMatrix.rows[3][0];
    b->centre[1] = packet->modelPosition.y - packet->drawMatrix.rows[3][1];
    b->centre[2] = packet->modelPosition.z - packet->drawMatrix.rows[3][2];
    b->time = packet->breakupProgress;
    b->sign = count == 2 ? -1.0f : 1.0f;
    scale = packet->breakupScale < 1.0f ? 1.0f : packet->breakupScale;
    b->inverse_scale = zgs_console_div(1.0f, scale);
    b->push = packet->breakupPush;
    if (b->moves && b->mode != ZR_BREAK_UP_SWIRL && zr_model_block(model, (u32)part->entryIndex, &block) == Z_OK)
        b->run_counts = break_up_counts(packet, part, block.run_count);
    item->break_up = b;
    /* The program drew both sides of every piece, without the fade of the plane. */
    item->sides = ZR_SIDES_BOTH;
    item->alpha_fade = 0;
    return 1;
}

/*
 * Draws the part. The original started the vertex program on the part's vertex stream inside the
 * model file. The program took the state of each material batch of the stream from the values sent
 * before. The module hands the scene renderer the part's block of the model's twin with those
 * values: the state of each material, the lights, the fog and the colours.
 *
 * The lit programs: the six directional lights and the split ambient (ZR_LIGHT_PROGRAM_SIX_SPLIT),
 * the point lights of a model that has them, one fog value for the whole model (or the part's
 * geometry record) and camera, and the vertex alpha times the alpha scale of the model and the
 * square of the opacity of the material (material_multiply), faded by the model's clip plane with
 * flag 0x200. With the black fog switch every light colour was 0, except for the materials with
 * flag 0x400. The vertex colour program (models with header flag 1): the vertex colour times the
 * global colour (black with the black fog switch, except for the materials with flag 0x400), its
 * alpha times the same product of the alpha scale and the opacity, and a fog value for each vertex
 * from the model's fog distances.
 */
/*
 * The soft outline of a batch drawn with renderStatus 0x80000 (NML_RENDER_SOFT_OUTLINE, the models
 * of nmlModelSetDropPass). The batch was drawn with its mask set on its pixels, over a picture whose
 * mask was cleared. The pixels of the picture next to the batch's, two pixels away to the right,
 * the left, below and above, take 40/128 of the colour of the batch's pixel there, one direction
 * after the other, and are marked. The batch's own pixels stay as they are.
 *
 * The original worked through the texture page in two halves of the screen, as its memory held only
 * half: a copy of the picture with its alpha cleared, the four shifted copies blended where the
 * picture's alpha had its top bit (the mask), each setting it, the batch's pixels copied again, and
 * the page copied back where its alpha had the top bit and the picture's mask was clear. The mask
 * here is apart from the alpha: the steps read a copy of the picture whose alpha is made from the
 * mask, the shifted copies are blended in their colour and their mark is written in a second draw
 * of the same sprites, and the whole screen is one step. The picture's own alpha is kept.
 */
#define SOFT_OUTLINE_SHIFT 2
#define SOFT_OUTLINE_FIX 40

static void soft_outline_sprite(ZrFrame *frame, const ZrState *state, int x0, int y0, int x1, int y1, int u0, int v0,
                                int u1, int v1, uint32_t rgba) {
    Zr2dVertex corners[2];

    x3_gsPageVertex(&corners[0], x0, y0, 0, rgba, u0, v0);
    x3_gsPageVertex(&corners[1], x1, y1, 0, rgba, u1, v1);
    zr_2d_set_state(frame, state);
    zr_2d_sprite(frame, corners);
}

void x3_pxyDrawSoftOutline(void) {
    ZrFrame *frame = x3_frame_session() != 0 ? x3_frame_current() : 0;
    const int width = x3_gRenderStateBlock.frame_width;
    const int height = x3_gRenderStateBlock.frame_height;
    const int w16 = width << 4;
    const int h16 = height << 4;
    const int s16 = SOFT_OUTLINE_SHIFT << 4;
    ZrState state;
    int slot, mark;

    if (frame == 0 || width <= 0 || height <= 0)
        return;
    view_close();
    /* The picture in the texture page, whose draws share the picture's mask, with its alpha made
     * from the mask: 0x80 on the batch's pixels, 0 elsewhere. */
    x3_gsPageCopy(X3_GS_PAGE_FRAME, X3_GS_PAGE_TEXTURE);
    if (!x3_gsPageTarget(X3_GS_PAGE_TEXTURE))
        return;
    x3_gsPageState(&state, -1, 1, 0);
    state.color_mask = ZR_WRITE_A;
    state.mask_test = ZR_MASKTEST_WHERE_SET;
    soft_outline_sprite(frame, &state, 0, 0, w16, h16, 0, 0, 0, 0, 0x80000000u);
    state.mask_test = ZR_MASKTEST_WHERE_CLEAR;
    soft_outline_sprite(frame, &state, 0, 0, w16, h16, 0, 0, 0, 0, 0);
    /* What the steps read: a copy of that page. */
    slot = x3_gsPageTexture(X3_GS_PAGE_TEXTURE);
    if (slot < 0) {
        x3_gsPageDone();
        return;
    }
    /* The picture with its alpha cleared. */
    x3_gsPageState(&state, slot, 1, 0);
    soft_outline_sprite(frame, &state, 0, 0, w16, h16, 0, 0, w16, h16, 0x00808080u);
    /* The four shifted copies of the batch's pixels: their colour blended by 40/128, then their mark. */
    for (mark = 0; mark < 2; mark++) {
        x3_gsPageState(&state, slot, 1, 1);
        x3_draw_test(&state, 1, 5, 0x80, 0, 0, 0, 1, 1);
        if (mark == 0) {
            x3_draw_blend(&state, 0, 1, 2, 1, SOFT_OUTLINE_FIX);
            state.color_mask = ZR_WRITE_RGB;
        } else {
            state.color_mask = ZR_WRITE_A;
        }
        soft_outline_sprite(frame, &state, s16, 0, w16, h16, 9, 9, w16 - s16 + 9, h16 + 9, 0x80808080u);
        soft_outline_sprite(frame, &state, 0, 0, w16 - s16, h16, s16 + 9, 9, w16 + 9, h16 + 9, 0x80808080u);
        soft_outline_sprite(frame, &state, 0, 0, w16, h16 - s16, 8, s16 + 9, w16 + 8, h16 + 9, 0x80808080u);
        soft_outline_sprite(frame, &state, 0, s16, w16, h16, 8, 9, w16 + 8, h16 - s16 + 9, 0x80808080u);
    }
    /* The batch's pixels themselves, unblended. */
    x3_gsPageState(&state, slot, 1, 0);
    x3_draw_test(&state, 1, 5, 0x80, 0, 0, 0, 1, 1);
    soft_outline_sprite(frame, &state, 0, 0, w16, h16, 0, 0, w16, h16, 0x80808080u);
    /* The page back over the picture where it is marked and the picture's mask is clear, which
     * sets it. */
    if (!x3_gsPageTarget(X3_GS_PAGE_FRAME) || (slot = x3_gsPageTexture(X3_GS_PAGE_TEXTURE)) < 0) {
        x3_gsPageDone();
        return;
    }
    x3_gsPageState(&state, slot, 1, 1);
    x3_draw_test(&state, 1, 5, 0x80, 0, 1, 0, 1, 1);
    state.mask_write = ZR_MASK_SET;
    soft_outline_sprite(frame, &state, 0, 0, w16, h16, 0, 0, w16, h16, 0x80808080u);
    x3_gsPageDone();
}

/*
 * Style 5, the flattened shadow of draw mode 3 (x3_pxyDrawMode3Pass). The routine was the one of
 * style 2 with the untextured strip tag: every vertex 128 in red, green and blue and 128 times the
 * model's scale in alpha (under the pass of mode 3 the scale is 1 less the shadow's darkness times
 * its circle scale), with the clip matrix the camera times the packet's shadow matrix times the
 * part's matrix, which lays the model flat on the ground along the light. The pass writes only the
 * alpha of the picture and no depth, after the alpha was filled with 0x80, and then darkens the
 * picture by its alpha (pxy_frame_alpha.c).
 */
static void flat_shadow_part(PxyPacket *packet, PxyPart *part, const PxyPassValues *pass) {
    ZrDrawItem item;
    ZrLightParams lights;
    ZrModelInfo info;
    ZrModel *model;
    ZrFrame *frame;
    float *matrix;
    float *world;
    float level = 128.0f * draw.scale;
    uint32_t alpha = level >= 255.0f ? 255u : level > 0.0f ? zgs_console_to_uint(level) : 0u;

    model = model_twin(packet->modelHeader);
    if (model == 0)
        return;
    zr_model_info(model, &info);
    if ((u32)part->entryIndex >= info.block_count)
        return;
    frame = view_open();
    if (frame == 0)
        return;
    world = x3_nml_frame_copy(draw.part_matrix, sizeof(Matrix4));
    matrix = x3_nml_frame_alloc(sizeof(Matrix4));
    if (world == 0 || matrix == 0)
        return;
    x3_xglMatrixMul((float (*)[4])matrix, packet->shadowMatrix, (float (*)[4])world);
    zr_draw_item_default(&item, model, 0, (u32)part->entryIndex);
    item.key =
        ((uint64_t)(uintptr_t)packet->modelHeader << 16) ^ (uint64_t)(part - packet->parts) ^ 0x3000000000000000ull;
    item.variant = ZR_VARIANT_LIGHT;
    item.role = ZR_ROLE_FAKE_SHADOW;
    item.pass = (uint16_t)x3_pxySecondPass;
    item.sides = draw.style_level == 0 ? ZR_SIDES_BOTH : draw.style_level == 1 ? ZR_SIDES_FRONT : ZR_SIDES_BACK;
    x3_draw_state(&item.state);
    item.state.color_mask = (uint8_t)(((pass->write_mask & 0x00FFFFFFu) != 0x00FFFFFFu ? ZR_WRITE_RGB : 0) |
                                      ((pass->write_mask & 0xFF000000u) != 0xFF000000u ? ZR_WRITE_A : 0));
    item.state.anchor = ZR_ANCHOR_PICTURE;
    x3_draw_test_word(&item.state, draw.test[0]);
    x3_draw_depth_write(&item.state, !draw.depth_mask[4]);
    item.state.blend = ZR_BLEND_NONE;
    item.flags |= ZR_ITEM_FLAT_COLOR | ZR_ITEM_NO_CONTACT_CAST;
    item.flat_color = 0x808080u | alpha << 24;
    memset(&lights, 0, sizeof(lights));
    memcpy(lights.camera, draw.lights.camera, sizeof(lights.camera));
    item.lights = x3_nml_frame_copy(&lights, sizeof(lights));
    item.part_matrix = matrix;
    item.world_matrix = world;
    item.bone_matrices = draw.bones;
    item.bone_count = draw.bone_count;
    item.owner = packet_owner(packet);
    zr_scene_draw(frame, &item, 1);
}

/* The state of a run of a screen-sampled part: the registers x3_nmlPacketSendScreenSampleState sent
 * (the test of depth greater or equal without the alpha test, no depth write, the copy of the
 * picture as the texture with its alpha, modulated, filtered and repeated), on the blend and fog of
 * the material. An untextured material drew without a texture. */
static void screen_sampled_state(ZrState *state, int textured) {
    x3_draw_test_word(state, 0x50000u);
    x3_draw_depth_write(state, 0);
    memset(&state->texture, 0, sizeof(state->texture));
    if (!textured)
        return;
    state->texture.kind = ZR_TEXTURE_CAPTURE;
    state->texture.slot = (uint8_t)draw.screen_slot;
    state->texture_function = ZR_TFX_MODULATE;
    state->texture_alpha = 1;
    state->filter_linear = 1;
    state->clamp_u = state->clamp_v = 0;
}

/*
 * Part style 6, a part of a model with header flag 0x400 (pxyDrawScreenSampledParts), drawn by the
 * lit programs' routine of the style whatever the material's kind: every vertex in 128 grey with
 * alpha 128, textured with the copy of the picture at the place on the screen of a point near the
 * vertex. That point is the vertex moved one unit away from the camera along the line of sight and
 * by half its normal's share of that unit along the normal (not normalised), so the part shows the
 * picture behind it bent by its shape (ZrScreenSampleParams). The original's coordinates covered the
 * picture's window over the drawing coordinates, its width and its height, wrapped: here the capture,
 * which holds the whole picture, wide or not, over its width and its 448 lines. The original
 * interpolated the coordinates with the depth of the moved point, here with the vertex's own.
 */
static int screen_sampled_part(ZrDrawItem *item, ZrModel *model) {
    ZrScreenSampleParams sample;
    ZrState *states;
    float width = (float)x3_frame_picture_width();
    float origin_x = 2048.0f - (float)(x3_gRenderStateBlock.frame_width / 2);
    float origin_y = 2048.0f - (float)(x3_gRenderStateBlock.frame_height / 2);
    uint32_t i;
    int k;

    if (!(width > 0.0f))
        return 0;
    sample.uv_window[1] = zgs_console_div(1.0f, width);
    sample.uv_window[0] = -origin_x * sample.uv_window[1];
    sample.uv_window[3] = 1.0f / (float)ZR_GAME_HEIGHT;
    sample.uv_window[2] = -origin_y * sample.uv_window[3];
    item->screen_sample = x3_nml_frame_copy(&sample, sizeof(sample));
    if (item->screen_sample == 0)
        return 0;
    item->flags |= ZR_ITEM_STATE_TEXTURE | ZR_ITEM_FLAT_COLOR;
    item->flat_color = 0x80808080u;
    screen_sampled_state(&item->state, 1);
    if (item->material_states != 0) {
        states = x3_nml_frame_alloc((size_t)item->material_count * sizeof(ZrState));
        if (states == 0)
            return 0;
        for (i = 0; i < item->material_count; i++) {
            ZrModelMaterialInfo material;

            memset(&material, 0, sizeof(material));
            zr_model_material(model, i, &material);
            states[i] = item->material_states[i];
            screen_sampled_state(&states[i], material.textured != 0);
        }
        item->material_states = states;
    }
    /* No routine of a material kind, no second strip, no light and no colour but the 128 grey. */
    item->material_programs = 0;
    item->material_lights = 0;
    item->material_multiply = 0;
    item->alpha_fade = 0;
    for (k = 0; k < 4; k++)
        item->multiply_color[k] = 1.0f;
    item->transparency = 1.0f;
    return 1;
}

void x3_pxyDrawPartData(void) {
    PxyPacket *packet = CURRENT_PXY;
    PxyPart *part = CURRENT_PART;
    const PxyPassValues *pass = &draw.pass[1];
    ZrModel *model;
    ZrTextureSet *textures;
    ZrFrame *frame;
    ZrDrawItem item;
    ZrModelInfo info;
    ZrState base;
    ZrFogParams fog;
    float *matrix;
    int vertex_color, black, i;

    if (packet == 0 || part == 0)
        return;
    /* The break-up program drew nothing for the styles 2 to 4 (the depth of an alpha group and the
     * projected shadows), and its pieces cast none of the render services' own shadows. */
    if (x3_xglPacketMode == 2 &&
        (x3_gPxySelectedPartStyle == 2 || x3_gPxySelectedPartStyle == 3 || x3_gPxySelectedPartStyle == 4 || casters_on))
        return;
    /* The projected shadows: the casters (style 3) and the receivers (style 4). */
    if (x3_gPxySelectedPartStyle == 3 || x3_gPxySelectedPartStyle == 4) {
        frame = x3_frame_session() != 0 ? x3_frame_current() : 0;
        model = model_twin(packet->modelHeader);
        if (frame == 0 || model == 0)
            return;
        zr_model_info(model, &info);
        if ((u32)part->entryIndex >= info.block_count)
            return;
        textures = texture_twin(packet, part);
        if (x3_gPxySelectedPartStyle == 3) {
            shadow_caster_part(frame, packet, part, model, textures);
        } else if (pass->target == x3_gRenderStateBlock.display_buffer_base) {
            if (view_open() != 0)
                shadow_receiver_part(frame, packet, part, model, textures, pass);
        }
        return;
    }
    /* Style 5: the model flattened by its shadow matrix into the picture's alpha (draw mode 3). */
    if (x3_gPxySelectedPartStyle == 5) {
        if (pass->target == x3_gRenderStateBlock.display_buffer_base && packet->shadowMatrix != 0)
            flat_shadow_part(packet, part, pass);
        return;
    }
    /* Style 2, the depth of the parts of an alpha group before their colour (pxyDrawZwriteParts),
     * and style 6, the parts that read a copy of the picture (pxyDrawScreenSampledParts), go on
     * below. */
    if (x3_gPxySelectedPartStyle != 0 && x3_gPxySelectedPartStyle != 2 && x3_gPxySelectedPartStyle != 6)
        return;
    /* Style 6 samples the picture, in the map program too (unlike Episode II's, which had no such routine). */
    if (x3_gPxySelectedPartStyle == 6 &&
        (casters_on || draw.screen_slot < 0 || draw.screen_serial != x3_nml_frame_serial() + 1u))
        return;
    if (pass->target != x3_gRenderStateBlock.display_buffer_base &&
        !(work_pass && pass->target == x3_gRenderStateBlock.work_buffer_base))
        return;
    /* A pass that writes neither colour nor depth draws nothing. */
    if (pass->write_mask == 0xFFFFFFFFu &&
        (casters_on || x3_gPxySelectedPartStyle == 6 ||
         (draw.depth_mask[4] && draw.depth_mask[5] && !(x3_pxyDrawWork.unk28 & 1))))
        return;
    model = model_twin(packet->modelHeader);
    if (model == 0)
        return;
    zr_model_info(model, &info);
    if ((u32)part->entryIndex >= info.block_count)
        return;
    if (casters_on) {
        if (!packet_casts(packet))
            return;
        frame = x3_frame_session() != 0 ? x3_frame_current() : 0;
    } else {
        frame = view_open();
    }
    if (frame == 0)
        return;
    textures = texture_twin(packet, part);
    matrix = x3_nml_frame_copy(draw.part_matrix, sizeof(Matrix4));
    if (matrix == 0)
        return;
    /* The program is the one loaded for the batch (pxyPacketSelectMode with the batch's
     * model): a model that joined the batch of its parent (nmlModelSetParent, the map's second
     * model) is drawn by the parent's program, the vertex colour program of the map. */
    vertex_color = x3_xglPacketMode == 1;
    /* Black fog: the material batches cleared the light colours and the global colour unless the
     * material had flag 0x400 (the lit materials take their lights from the material tables. The
     * global colour is per part here). */
    black = (draw.flag_bits & 0x800) != 0;
    zr_draw_item_default(&item, model, textures, (u32)part->entryIndex);
    item.key = ((uint64_t)(uintptr_t)packet->modelHeader << 16) ^ (uint64_t)(part - packet->parts);
    item.variant = vertex_color ? ZR_VARIANT_VERTEX_COLOR : ZR_VARIANT_LIGHT;
    if (draw.flag_bits & 0x400)
        item.flags |= ZR_ITEM_NORMALIZE;
    if (pass->write_mask == 0xFFFFFFFFu)
        item.role = ZR_ROLE_DEPTH_PREPASS;
    item.pass = (uint16_t)x3_pxySecondPass;
    item.sides = draw.style_level == 0 ? ZR_SIDES_BOTH : draw.style_level == 1 ? ZR_SIDES_FRONT : ZR_SIDES_BACK;

    /* The state the materials start from: the picture's write masks of the pass, its alpha
     * correction and the camera's window. */
    x3_draw_state(&base);
    base.color_mask = (uint8_t)(((pass->write_mask & 0x00FFFFFFu) != 0x00FFFFFFu ? ZR_WRITE_RGB : 0) |
                                ((pass->write_mask & 0xFF000000u) != 0xFF000000u ? ZR_WRITE_A : 0));
    base.mask_write = pass->alpha_correction && (pass->write_mask & 0x80000000u) == 0 ? ZR_MASK_SET : ZR_MASK_KEEP;
    base.anchor = ZR_ANCHOR_PICTURE;
    if (x3_pxyCachedCamera != 0) {
        const Vector4 *window = &x3_pxyCachedCamera->screen.window.vector;

        if (window->z > window->x && window->w > window->y) {
            base.scissor_enable = 1;
            base.scissor[0] = (int16_t)(int)(window->x);
            base.scissor[1] = (int16_t)(int)(window->y);
            base.scissor[2] = (int16_t)(int)(window->z - window->x);
            base.scissor[3] = (int16_t)(int)(window->w - window->y);
        }
    }
    item.state = base;
    x3_draw_test_word(&item.state, draw.test[0]);
    x3_draw_depth_write(&item.state, !draw.depth_mask[4] || (x3_pxyDrawWork.unk28 & 1));
    item.state.blend = ZR_BLEND_NONE;
    item.state.fog = draw_fog();
    if (material_tables(model, &info, pass, &base, vertex_color)) {
        item.material_states = materials.states;
        item.material_count = materials.count;
        item.material_programs = materials.programs;
        if (!vertex_color || (black && draw.lights.point_count > 0))
            item.material_lights = material_lights(black);
        item.material_scroll = material_scroll();
    }

    /* Fog: the colour register, and the value of the model's sphere (lit programs) or the model's
     * distances (the vertex colour program). */
    if (item.state.fog) {
        memset(&fog, 0, sizeof(fog));
        for (i = 0; i < 3; i++)
            fog.color[i] = fog_register[i];
        if (vertex_color) {
            memcpy(fog.params, draw.fog_params, sizeof(fog.params));
            fog.color[3] = 255.0f;
        } else {
            float value = (float)((draw.fog_level >> 4) & 0xFF);

            fog.params[0] = fog.params[1] = fog.params[2] = value;
            fog.params[3] = 0.0f;
            fog.color[3] = value;
        }
        item.fog = x3_nml_frame_copy(&fog, sizeof(fog));
    }

    item.part_matrix = matrix;
    item.bone_matrices = draw.bones;
    item.bone_count = draw.bone_count;
    for (i = 0; i < 4; i++)
        item.multiply_color[i] = 1.0f;
    if (vertex_color) {
        item.multiply_color[0] = pxyBreakBlock.colour.x;
        item.multiply_color[1] = pxyBreakBlock.colour.y;
        item.multiply_color[2] = pxyBreakBlock.colour.z;
        item.multiply_color[3] = draw.scale;
        if (black || materials.translucent) {
            item.material_multiply =
                item.material_states != 0 ? material_multiply(item.multiply_color, vertex_color, black) : 0;
            if (item.material_multiply == 0 && black)
                item.multiply_color[0] = item.multiply_color[1] = item.multiply_color[2] = 0.0f;
        }
        /* The map program takes the camera (for the face test and environment/point-highlight
         * routines) and the point lights weighted by distance alone, without directional or ambient
         * lights. */
        {
            ZrLightParams lights;

            memset(&lights, 0, sizeof(lights));
            lights.program = draw.lights.program;
            lights.flags = draw.lights.flags;
            if (!(black && item.material_lights == 0)) {
                lights.point_count = draw.lights.point_count;
                memcpy(lights.point_position, draw.lights.point_position, sizeof(lights.point_position));
                memcpy(lights.point_color, draw.lights.point_color, sizeof(lights.point_color));
            }
            memcpy(lights.camera, draw.lights.camera, sizeof(lights.camera));
            item.lights = x3_nml_frame_copy(&lights, sizeof(lights));
        }
    } else {
        item.lights = x3_nml_frame_copy(&draw.lights, sizeof(draw.lights));
        if (item.material_states != 0 && materials.translucent)
            item.material_multiply = material_multiply(item.multiply_color, vertex_color, black);
        /* Flag 0x200 of the lit programs: the vertex alpha faded in by the distance from the model's
         * first clip plane, over the depth and range of its first angle row (pxyPacketUploadModelState sent
         * the plane, the start, the length and its reciprocal). In the E.S. battle program only the routine of the
         * kinds 8 and 11 had the fade, and the fade is one for the whole part here: a part with other kinds too is
         * drawn without it. */
        if ((draw.flag_bits & 0x200) && packet->clipPlanes != 0 && x3_xglPacketMode != 2 &&
            (x3_xglPacketMode != 4 || (item.material_programs != 0 && all_field_runs()))) {
            const PxyPlaneTable *planes = packet->clipPlanes;
            float fade[7];

            fade[0] = planes->plane[0].row.component[0];
            fade[1] = planes->plane[0].row.component[1];
            fade[2] = planes->plane[0].row.component[2];
            fade[3] = planes->plane[0].row.component[3];
            fade[4] = planes->angle[0].row.component[0];
            fade[5] = planes->angle[0].row.component[1];
            fade[6] = zgs_console_div(1.0f, planes->angle[0].row.component[1]);
            item.alpha_fade = x3_nml_frame_copy(fade, sizeof(fade));
        }
    }
    if (x3_xglPacketMode == 2 && !break_up_item(&item, packet, part, model))
        return;
    item.transparency = draw.scale;
    item.owner = packet_owner(packet);
    /* Characters, enemies and mechs cast no contact shadows: only the objects of the map do. */
    if (packet_is_actor(packet))
        item.flags |= ZR_ITEM_NO_CONTACT_CAST;
    if (x3_gPxySelectedPartStyle == 2) {
        /* The routine of style 2 wrote 128 in red, green and blue and 128 times the model's scale in
         * alpha for every vertex: the texel's alpha times the scale meets the alpha test of the
         * materials with flag 2, and only the depth is written (the pass masks every colour bit). */
        float level = 128.0f * draw.scale;
        uint32_t alpha = level >= 255.0f ? 255u : level > 0.0f ? zgs_console_to_uint(level) : 0u;

        item.flags |= ZR_ITEM_FLAT_COLOR;
        item.flat_color = 0x808080u | alpha << 24;
        item.role = ZR_ROLE_DEPTH_PREPASS;
    }
    if (x3_gPxySelectedPartStyle == 6 && !screen_sampled_part(&item, model))
        return;
    if (casters_on) {
        const PxyPacket *root = batch_root_packet(packet);
        ZrCullBlock cull;

        if (packet != root && root->modelHeader->nJointMatrix != 0 && root->jointMatrices != 0 &&
            root->modelPosition.w > 0.0f) {
            /* Attached child packets keep local/origin modelPosition; use the parent's animated world sphere. */
            cull.sphere[0] = root->modelPosition.x;
            cull.sphere[1] = root->modelPosition.y;
            cull.sphere[2] = root->modelPosition.z;
            cull.sphere[3] = root->modelPosition.w;
            item.flags |= ZR_ITEM_HELD;
        } else if (packet->modelHeader->nJointMatrix != 0 && packet->jointMatrices != 0 &&
                   packet->modelPosition.w > 0.0f) {
            /* Skinned models animate away from bind-pose part->sphere, so use the animated world sphere. */
            cull.sphere[0] = packet->modelPosition.x;
            cull.sphere[1] = packet->modelPosition.y;
            cull.sphere[2] = packet->modelPosition.z;
            cull.sphere[3] = packet->modelPosition.w;
        } else {
            Vector4 centre;
            float scale = packet->modelScaleMax > 0.0f ? packet->modelScaleMax : 1.0f;

            /* The part's sphere in the world. */
            centre.x = part->sphere.x;
            centre.y = part->sphere.y;
            centre.z = part->sphere.z;
            centre.w = 1.0f;
            x3_xglVectorMulMat(&centre, (float (*)[4])matrix, &centre);
            cull.sphere[0] = centre.x;
            cull.sphere[1] = centre.y;
            cull.sphere[2] = centre.z;
            cull.sphere[3] = part->sphere.w * scale;
        }
        cull.caller = 0;
        if (zr_scene_shadow_cull(frame, &cull))
            zr_scene_shadow_draw(frame, &item, cull.sphere);
        return;
    }
    zr_scene_draw(frame, &item, 1);
}

/* Waited for the vertex program before the next data. */
void x3_xglPacketAddVifFlushIrq(void) {}

/*
 * The passes into the work page. The original cleared the work page and drew parts of the
 * camera's models into it, against the depth of the game target: the water's reflection picture
 * before the scene (draw mode 1), which the second pass of the water samples (tiWaterEmitStrip of
 * xgl_packet_unpack.c), and the glowing parts after it (draw mode 2), which the glow of the screen
 * effects (gifState.c) then spread and added over the picture. Between the two calls the work page
 * is the target of the parts and of the clear. glow is 1 for the pass of the glowing parts.
 */
void x3_pxyWorkPassOpen(int glow) {
    if (x3_frame_session() == 0 || x3_frame_current() == 0)
        return;
    /* PORT: the free camera's switch "no filters" leaves the glow out (x3_freecam.h). */
    if (glow && (x3_freecam_draw_switches() & ZDBG_FREECAM_NO_FILTERS))
        return;
    view_close();
    if (x3_gsPageTarget(X3_GS_PAGE_WORK)) {
        work_pass = 1;
        if (glow)
            x3_gsPageMarkGlowDrawn();
    }
}

void x3_pxyWorkPassClose(void) {
    if (!work_pass)
        return;
    view_close();
    x3_gsPageDone();
    work_pass = 0;
}

/*
 * Clears the picture before the passes of a camera: one sprite over the camera's window at the
 * farthest depth, with the depth test always passing. flags: 1 writes the alpha (as 0), 2 the
 * colour (the clear colour of the render module, or black with 4), 8 the depth. A battle switches
 * the frame's own clear off and relies on this one. The work page is cleared only inside the
 * passes that draw into it (x3_pxyWorkPassOpen).
 */
void x3_pxyPacketQueueFrameClear(u32 frameBase, u32 flags) {
    ZrState state;
    uint32_t rgba = 0;
    uint8_t mask = 0;

    if (x3_frame_session() == 0 || x3_frame_current() == 0)
        return;
    if (frameBase != x3_gRenderStateBlock.display_buffer_base &&
        !(work_pass && frameBase == x3_gRenderStateBlock.work_buffer_base))
        return;
    if (flags & 2)
        mask |= ZR_WRITE_RGB;
    if (flags & 1)
        mask |= ZR_WRITE_A;
    if (mask == 0 && !(flags & 8))
        return;
    /* The parts of the camera before this one are drawn first. */
    view_close();
    if (!(flags & 4)) {
        rgba = (uint32_t)(x3_gEnvFlags.color.red & 0xFF) | (uint32_t)(x3_gEnvFlags.color.green & 0xFF) << 8 |
               (uint32_t)(x3_gEnvFlags.color.blue & 0xFF) << 16;
    }
    if (!(flags & 1))
        rgba |= (uint32_t)(x3_gEnvFlags.color.alpha & 0xFF) << 24;
    x3_draw_state(&state);
    x3_draw_test(&state, 0, 0, 0, 0, 0, 0, 1, 1);
    x3_draw_depth_write(&state, (flags & 8) != 0);
    state.color_mask = mask;
    if (flags & 1)
        state.mask_write = ZR_MASK_CLEAR;
    state.anchor = ZR_ANCHOR_FILL;
    if (x3_pxyCachedCamera != 0) {
        const Vector4 *window = &x3_pxyCachedCamera->screen.window.vector;

        /* A camera with a window of its own clears only that. */
        if (window->z > window->x && window->w > window->y &&
            (window->x > 0.0f || window->y > 0.0f || window->z < (float)x3_gRenderStateBlock.frame_width ||
             window->w < (float)x3_gRenderStateBlock.frame_height)) {
            state.anchor = ZR_ANCHOR_PICTURE;
            state.scissor_enable = 1;
            state.scissor[0] = (int16_t)(int)(window->x);
            state.scissor[1] = (int16_t)(int)(window->y);
            state.scissor[2] = (int16_t)(int)(window->z - window->x);
            state.scissor[3] = (int16_t)(int)(window->w - window->y);
        }
    }
    x3_draw_fill(&state, 0, 0, x3_gRenderStateBlock.frame_width, x3_gRenderStateBlock.frame_height, 1, rgba);
}

/*
 * The circle shadow of a model (draw mode 2): a 64 x 64 texture of 8-bit indices and its palette.
 * CONSTRUCT_CIRCLR_SHADOW filled the indices once with a level from 31 at the centre to 0 at the
 * edge. PxyBuildFadeRamp filled the palette before each model with black and an alpha that falls
 * from 0x80 at level 0 by a growing step per level (the model's shadow strength times its scale).
 * The palette was stored in the swizzled order of the rasteriser's 32-bit palettes, which put the
 * entries 8 to 15 after 16 to 23: the texel of level L takes the entry the ramp wrote for L. The
 * texture is kept as images of black texels with those alphas, one for each ramp in use (models
 * of different strengths in one frame each keep theirs), made again when a ramp is new.
 */
/* The images of the ramps. The render services write an image's pixels before any draw of the
 * frame they were given in, so an image that a draw of this frame used is not given another ramp
 * before the next frame: every draw shows the ramp that was sent just before it, as the original's
 * did. A new ramp takes an image that no draw of this frame used, the one used longest ago first,
 * or a new image. */
#define CIRCLE_IMAGES 64
typedef struct CircleImage {
    ZrImage *image;
    ZrContext *context; /* the render services the image belongs to */
    u8 alpha[32];
    int filled;
    uint32_t used; /* the frame (x3_frame_drawn) that drew with it last */
} CircleImage;
static CircleImage circles[CIRCLE_IMAGES];
static int circle_count;
/* The image of the last ramp sent, which the next square is drawn with. */
static ZrImage *circle_image;

/* The palette position of an index of the texture in the rasteriser's swizzled palette order. */
static int circle_palette_slot(int index) {
    return (index & ~0x18) | ((index & 0x08) << 1) | ((index & 0x10) >> 1);
}

/* The image for a new ramp: one that no draw of this frame used, the one used longest ago, or a new
 * one. When every image is in use in this frame, the one used first in it. */
static CircleImage *circle_take(uint32_t frame) {
    CircleImage *oldest = 0;
    int i;

    for (i = 0; i < circle_count; i++) {
        CircleImage *c = &circles[i];

        if (c->filled && c->used == frame)
            continue;
        if (oldest == 0 || (uint32_t)(frame - c->used) > (uint32_t)(frame - oldest->used))
            oldest = c;
    }
    if (oldest != 0)
        return oldest;
    if (circle_count < CIRCLE_IMAGES)
        return &circles[circle_count++];
    return &circles[0];
}

void x3_nmlPacketSendCircleTexture(const void *indices, void *palette) {
    /* The transfer's own two quadwords of header come before the indices. */
    const u8 *levels = (const u8 *)indices + 32;
    const u32 *ramp = palette;
    static u8 rgba[64 * 64 * 4];
    const ZGameRunArgs *session = x3_frame_session();
    uint32_t frame = x3_frame_drawn();
    CircleImage *c;
    u8 alpha[32];
    int i;

    circle_image = 0;
    if (session == 0 || session->render == 0)
        return;
    for (i = 0; i < 32; i++)
        alpha[i] = (u8)(ramp[circle_palette_slot(i)] >> 24);
    for (i = 0; i < circle_count; i++) {
        c = &circles[i];
        if (c->filled && c->context == session->render && memcmp(alpha, c->alpha, sizeof(alpha)) == 0) {
            c->used = frame;
            circle_image = c->image;
            return;
        }
    }
    c = circle_take(frame);
    if (c->image == 0 || c->context != session->render) {
        /* An image of a session that ended went with its render services. */
        c->image = zr_image_create(session->render, 64, 64);
        c->context = session->render;
        c->filled = 0;
    }
    if (c->image == 0)
        return;
    for (int k = 0; k < 64 * 64; k++) {
        rgba[k * 4 + 0] = rgba[k * 4 + 1] = rgba[k * 4 + 2] = 0;
        rgba[k * 4 + 3] = alpha[levels[k] & 31];
    }
    zr_image_update(c->image, rgba);
    memcpy(c->alpha, alpha, sizeof(alpha));
    c->filled = 1;
    c->used = frame;
    circle_image = c->image;
}

/*
 * Draws the circle shadow of a model: a square at the height of its shadow plane (a little above
 * it), centred under the model, with sides of 0.7 times the sum of the extents of the model's box
 * in x and z, projected through the selected camera as a strip of two triangles. A corner outside
 * the clip volume did not start a triangle, nor did the corners after it in the strip. The texture
 * is the circle (bilinear, repeating), the colour 0x80 with the texel's alpha, and the blend
 * multiplies the picture by that alpha (Cd As). The alpha test never passed and kept the colour
 * only: the depth is not written. The depth test "greater" ran against the square's depth moved
 * nearer by a hundredth.
 */
void x3_pxyDrawCircleShadowQuad(PxyPacket *model) {
    static const float x_sign[4] = {-1.0f, 1.0f, -1.0f, 1.0f};
    static const float z_sign[4] = {-1.0f, -1.0f, 1.0f, 1.0f};
    ZrFrame *frame = x3_frame_session() != 0 ? x3_frame_current() : 0;
    XglCamera *camera = x3_pxyCachedCamera;
    ScreenVector4 screen[4];
    int kick[4];
    Zr2dVertex corners[4], triangle[3];
    ZrState state;
    float extent;
    int originX = 2048 - x3_gRenderStateBlock.frame_width / 2;
    int i;

    if (frame == 0 || camera == 0 || circle_image == 0)
        return;
    extent =
        (model->modelHeader->maxX - model->modelHeader->minX) + (model->modelHeader->maxZ - model->modelHeader->minZ);
    x3__CurMatrixSet(&camera->volume[0].viewMatrix);
    x3__CurSetViewScaleTrans(&camera->screen.screenScale, &camera->screen.screenOffset);
    for (i = 0; i < 4; i++) {
        Vector4 world;
        float z;

        world.x = model->modelPosition.x + x_sign[i] * extent * 0.35f;
        world.y = model->shadowPlaneHeight + 0.005f;
        world.z = model->modelPosition.z + z_sign[i] * extent * 0.35f;
        world.w = 1.0f;
        kick[i] = x3__CurRotTransPersClipScreen(&screen[i], &world) == 0;
        z = (float)screen[i].z * 1.01f;
        memset(&corners[i], 0, sizeof(corners[i]));
        /* Places of the camera's picture, whose drawing origin moves left on a wider one. */
        corners[i].x = (int32_t)screen[i].x - (originX << 4);
        corners[i].y = X3_DRAW_Y(screen[i].y);
        corners[i].z = z <= 0.0f ? 0u : z >= 16777215.0f ? 0xFFFFFFu : (uint32_t)(int32_t)z;
        corners[i].rgba = 0x80808080u;
        corners[i].s = (i & 1) ? 1.0f : 0.0f;
        corners[i].t = (i & 2) ? 1.0f : 0.0f;
        corners[i].q = screen[i].w;
        corners[i].fog = 255;
    }
    /* A corner that did not start a triangle stopped the next ones from starting theirs. */
    if (!kick[2])
        kick[3] = 0;
    if (!kick[1])
        kick[2] = kick[3] = 0;
    if (!kick[0])
        kick[1] = kick[2] = 0;
    /* The picture's parts drawn before are put down first. */
    view_close();
    x3_draw_state(&state);
    x3_draw_test(&state, 1, 0, 0, 1, 0, 0, 1, 3);
    x3_draw_depth_write(&state, 0);
    x3_draw_blend(&state, 1, 2, 0, 2, 0);
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = circle_image;
    state.texture_function = ZR_TFX_MODULATE;
    state.texture_alpha = 1;
    state.filter_linear = 1;
    state.clamp_u = state.clamp_v = 0;
    /* The corners are places of the camera's own picture, which takes the width of a wider one, and
     * the studio's scissor held the draw to the camera's window. */
    state.anchor = ZR_ANCHOR_PICTURE;
    {
        const Vector4 *window = &camera->screen.window.vector;

        if (window->z > window->x && window->w > window->y) {
            state.scissor_enable = 1;
            state.scissor[0] = (int16_t)(int)(window->x);
            state.scissor[1] = (int16_t)(int)(window->y);
            state.scissor[2] = (int16_t)(int)(window->z - window->x);
            state.scissor[3] = (int16_t)(int)(window->w - window->y);
        }
    }
    zr_2d_set_state(frame, &state);
    for (i = 2; i < 4; i++) {
        if (!kick[i])
            continue;
        triangle[0] = corners[i - 2];
        triangle[1] = corners[i - 1];
        triangle[2] = corners[i];
        zr_2d_triangles(frame, triangle, 3);
    }
}

/*
 * Before the screen-sampled parts of a batch (x3_pxyDrawScreenSampledParts): the original copied the
 * picture as it stood, reduced to 256 by 256, into its texture page, and sent the window of that
 * copy over the drawing coordinates with the texture, wrap, test and depth registers of the parts.
 * Here the parts read a capture of the picture as it stands: the scene's parts before them are drawn
 * first. The capture keeps the picture's resolution where the original's copy was reduced.
 */
void x3_nmlPacketSendScreenSampleState(void) {
    draw.screen_slot = -1;
    if (x3_frame_session() == 0 || x3_frame_current() == 0)
        return;
    view_close();
    draw.screen_slot = x3_gsPageTexture(X3_GS_PAGE_FRAME);
    draw.screen_serial = x3_nml_frame_serial() + 1u;
}

/* How full the frame's packet was: the draw code stopped adding models above 85 percent. The
 * frame of the render services has no such limit. */
float x3_xglPacketUsedPercentBySize(void) {
    return 0.0f;
}

float x3_xglPacketUsedPercentByCursor(void) {
    return 0.0f;
}

void x3_pxyPacketResetCount(void) {
    x3_pxyPacketCount = 0;
}

int x3_pxyPacketGetCount(void) {
    return x3_pxyPacketCount;
}

/* Memory of the frame for a model's records: the original took it from the packet buffer. */
void *x3_xglPacketCopy16(const void *data, unsigned int quadwordCount) {
    return x3_nml_frame_copy(data, (size_t)quadwordCount * 16);
}

void *x3_xglPacketReserve(int count) {
    return x3_nml_frame_alloc((size_t)count * 16 + 16);
}

void x3_nmlPacketGsInit(void) {}

void x3_xglDirectQueueAddRegister(u64 address, u64 data) {
    (void)address;
    (void)data;
}

int x3_xglPacketRoundUpToPowerOfTwo(int size) {
    size = size;
    if (size < 3) {
        return 2;
    }
    if (size < 5) {
        return 4;
    }
    if (size < 9) {
        return 8;
    }
    if (size < 0x11) {
        return 0x10;
    }
    if (size < 0x21) {
        return 0x20;
    }
    if (size < 0x41) {
        return 0x40;
    }
    if (size < 0x81) {
        return 0x80;
    }
    if (size < 0x101) {
        return 0x100;
    }
    if (size < 0x201) {
        return 0x200;
    }
    if (size < 0x401) {
        return 0x400;
    }
    if (size < 0x801) {
        return 0x800;
    }
    return 1;
}

int x3_xglPacketCeilLogTwo(int size) {
    if (size < 3) {
        return 1;
    }
    if (size < 5) {
        return 2;
    }
    if (size < 9) {
        return 3;
    }
    if (size < 0x11) {
        return 4;
    }
    if (size < 0x21) {
        return 5;
    }
    if (size < 0x41) {
        return 6;
    }
    if (size < 0x81) {
        return 7;
    }
    if (size < 0x101) {
        return 8;
    }
    if (size < 0x201) {
        return 9;
    }
    if (size < 0x401) {
        return 10;
    }
    if (size < 0x801) {
        return 11;
    }
    return 1;
}

int x3_xglPsmBufferWidthEven(int size, int psm) {
    int result;

    result = 1;
    switch (psm) {
    case 20:
        result = size / 128 * 2;
        if ((size & 0x7F) != 0) {
            result += 2;
        }
        break;
    case 19:
        result = size / 128 * 2;
        if ((size & 0x7F) != 0) {
            result += 2;
        }
        break;
    case 0:
        result = size / 128 * 2;
        if ((size & 0x7F) != 0) {
            result += 2;
        }
        break;
    }
    return result;
}

int x3_xglPsmBufferWidth(int width, int psm) {
    int result;

    result = 1;
    switch (psm) {
    case 20: result = width / 256 + 1; break;
    case 19: result = width / 128 + 1; break;
    case 0:
        result = width / 64;
        if ((width & 0x3F) != 0) {
            result += 1;
        }
        break;
    }
    return result;
}
