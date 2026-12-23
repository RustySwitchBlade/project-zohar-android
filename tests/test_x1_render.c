/* The game's frame control on the render services: the render thread's step finishes the
 * frame that the control thread drew into, with the clears, the late layers and the global
 * fade in the original order, and paces the game on the frame clock. Scan line mode 2 leaves
 * the game picture as drawn and hands its mix of the lines to the presenter. */
#include "shared.h"
#include "main/act_1.h"
#include "main/exm_2.h"
#include "main/field_step.h"
#include "main/game.h"
#include "main/game_loop_state.h"
#include "main/jnt.h"
#include "main/xgl_render.h"
#include "main/xgl_studio.h"
#include "main/xgl_thread.h"
#include "x1_frame.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zr.h"
#include "zohar/zrt.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#undef printf

void x1_xglRenderDispOn(void);
void x1_xglRenderClearOn(void);
void x1_xglRenderClearDepth(void);
void x1_xglRenderGlobalFadeSet(float red, float green, float blue, float alpha);
void x1_JNT_setModel(void *model, JntHairIdSource *joint);
void x1_JNT_setMatrix(JntMatrixBuffer matrix_buffer);
void x1_JNT_setModelMatrix(void);
void x1_JNT_applyModelMatrix(void);
void x1_ActStepScriptTransform(const Actor *x1_actor, unsigned int mask);
extern int x1_FrameCount;

static int failures;
#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition);                              \
        }                                                                                                              \
    } while (0)

static ZrContext *context;
static unsigned char pixels[ZR_GAME_WIDTH * ZR_GAME_HEIGHT * 4];

static void read_target(void) {
    CHECK(zr_target_read(context, 0, 0, ZR_GAME_WIDTH, ZR_GAME_HEIGHT, pixels) == 0);
}

static int near(int x, int y, int r, int g, int b) {
    const unsigned char *p = &pixels[(y * ZR_GAME_WIDTH + x) * 4];
    int ok = abs(p[0] - r) <= 2 && abs(p[1] - g) <= 2 && abs(p[2] - b) <= 2;
    if (!ok)
        fprintf(stderr, "  pixel (%d,%d) is %d %d %d, expected %d %d %d\n", x, y, p[0], p[1], p[2], r, g, b);
    return ok;
}

static void sprite(int x0, int y0, int x1, int y1, unsigned int rgba) {
    ZrFrame *frame = x1_frame_current();
    ZrState state;
    Zr2dVertex corners[2] = {{x0 * 16, y0 * 16, 0, rgba, 0, 0, 1, 255}, {x1 * 16, y1 * 16, 0, rgba, 0, 0, 1, 255}};
    zr_state_default(&state);
    zr_2d_set_state(frame, &state);
    zr_2d_sprite(frame, corners);
}

/* ---- Stand-ins for the parts of the game this test does not link ---- */
signed char x1_FLAG_FRAME_60;
static int font_flushes, model_flushes, change_signals, pad_reads;
void x1_sefDrawEffect3D(void) {}
void x1_nmlModelFlush(void) {
    model_flushes++;
}
void x1_nmlModelFlushClear(void) {}
void x1_nmlModelConstruct(void) {}
int x1_nmlModelIsBackBufferRequest(void) {
    return 0;
}
int x1_nmlModelSendPacketChangeSignal(void) {
    change_signals++;
    return 0;
}
void x1_xglFontFlush(void) {
    font_flushes++;
}
void x1_xglSendSePacket(void) {}
void x1_xglPadFrameRead(void) {}
void x1_xglPadRead(void) {
    pad_reads++;
}
void x1_xglStudioInit(void) {}
void x1_xglStudioPictureWidth(int before, int now) {
    (void)before;
    (void)now;
}
void x1_xglStudioMainCameraInit(void) {}
StudioCamera *x1_xglStudioGetCamera2(int camera_id) {
    (void)camera_id;
    return 0;
}
int x1_nmlModelCalcClip(Vector4 *position) {
    (void)position;
    return 0;
}
JntStaticChannel *x1_EXM_CalcExMotion(JntWork *work, JntStaticChannel *channel) {
    (void)work;
    return channel + 1;
}
void x1_EXM_PresetHair(JntWork *work) {
    (void)work;
}
void x1_ACT_updateMotionLogic(Actor *actor) {
    (void)actor;
}
void x1_ACT_updateMotionShown(Actor *actor) {
    (void)actor;
}
GameLoopState x1_GameLoopState;
Actor x1_actor[ACTOR_COUNT];
MapUnitRecord x1_MapUnit[MAP_UNIT_COUNT];

void x1_xglCdControlThread(void *argument) {
    (void)argument;
    for (;;)
        x1_xglSleep();
}
void x1_xglStudioEntry(void *argument) {
    (void)argument;
    for (;;)
        x1_xglSleep();
}

/* A late layer: runs in the render step, after the packet clear. */
static void late_layer(XglPacket *packet) {
    (void)packet;
    sprite(300, 300, 350, 350, 0x8000FF00u);
}

static void known_sprite(void) {
    sprite(100, 100, 200, 150, 0x803264C8u); /* red 200, green 100, blue 50 */
}

/* The control thread. Each x1_xglSleep is one turn of the render thread, so one frame. */
void x1_ControlEntry(void *argument) {
    int i;
    unsigned int late_before;
    (void)argument;
    x1_xglSleep(); /* the render thread initialises on its first turn */

    /* ---- Full clear in a colour, a sprite of the control thread, the global fade ---- */
    x1_xglRenderDispOn();
    x1_xglRenderClearFrame();
    x1_xglRenderClearColor(0x80402010u); /* red 16, green 32, blue 64 */
    x1_xglRenderGlobalFadeSet(1.0f, 0.0f, 0.0f, 0.25f);
    for (i = 0; i < 4; i++) {
        known_sprite();
        x1_xglSleep();
    }
    read_target();
    /* The fade mixes a quarter of pure red in: Cd + (Cs - Cd) * 32 / 128. */
    CHECK(near(10, 10, 76, 24, 48));
    CHECK(near(511, 447, 76, 24, 48));
    CHECK(near(150, 120, 214, 75, 38));
    CHECK(near(199, 149, 214, 75, 38));
    CHECK(near(200, 150, 76, 24, 48));
    /* One frame per turn of the render thread, the first one before this thread drew. */
    CHECK(x1_FrameCount == 5);
    CHECK(x1_frame_flips() == 5);
    CHECK(zr_context_frames(context) == 5);
    CHECK(font_flushes == 5 && model_flushes == 5 && change_signals == 5 && pad_reads == 5);
    CHECK(x1_sRender.frame_delta == 0);

    /* ---- The packet clear wipes what the control thread drew, not the late layers ---- */
    x1_xglRenderGlobalFadeSet(0.0f, 0.0f, 0.0f, 0.0f);
    x1_xglRenderClearOn();
    x1_sRender.final_packet_callback[3] = late_layer;
    known_sprite();
    x1_xglSleep();
    read_target();
    CHECK(near(150, 120, 200, 100, 50)); /* the first frame only counts the clear down */
    CHECK(near(320, 320, 0, 255, 0));
    for (i = 0; i < 2; i++) {
        known_sprite();
        x1_xglSleep();
    }
    read_target();
    CHECK(near(150, 120, 16, 32, 64));
    CHECK(near(0, 0, 16, 32, 64));
    CHECK(near(511, 447, 16, 32, 64));
    CHECK(near(320, 320, 0, 255, 0));
    x1_xglRenderClearOff();
    x1_sRender.final_packet_callback[3] = 0;

    /* ---- The depth-only clear keeps the picture of the frame before ---- */
    x1_xglRenderClearDepth();
    x1_xglRenderClearColor(0x80FFFFFFu);
    x1_xglSleep(); /* this frame had begun with the full clear */
    known_sprite();
    x1_xglSleep();
    x1_xglRenderCopyDisp2Draw();
    for (i = 0; i < 3; i++)
        x1_xglSleep();
    read_target();
    CHECK(near(150, 120, 200, 100, 50));
    CHECK(near(10, 10, 16, 32, 64));
    CHECK(near(320, 320, 16, 32, 64));

    /* ---- Scene passes off: no fade, the text is still flushed ---- */
    x1_xglRenderGlobalFadeSet(0.0f, 0.0f, 1.0f, 1.0f);
    x1_sRender.scene_disabled = 1;
    i = font_flushes;
    x1_xglSleep();
    read_target();
    CHECK(near(10, 10, 16, 32, 64));
    CHECK(font_flushes == i + 1);
    x1_sRender.scene_disabled = 0;
    x1_xglSleep();
    read_target();
    CHECK(near(10, 10, 0, 0, 255));
    x1_xglRenderGlobalFadeSet(0.0f, 0.0f, 0.0f, 0.0f);

    /* ---- Scan line mode 2: the game picture stays as drawn, and the mix of each line with the
     * one below goes to the presenter, one line at one half. Mode 0 mixes nothing. ---- */
    {
        int lines = -1, weight = -1;

        x1_xglRenderClearFrame();
        x1_xglRenderClearColor(0x80000000u);
        x1_ScanLineInterpolate = 2;
        for (i = 0; i < 3; i++) {
            sprite(100, 100, 200, 200, 0x80FFFFFFu);
            x1_xglSleep();
        }
        read_target();
        CHECK(near(150, 99, 0, 0, 0));
        CHECK(near(150, 100, 255, 255, 255));
        CHECK(near(150, 199, 255, 255, 255));
        CHECK(near(150, 200, 0, 0, 0));
        zr_frame_line_blend_get(context, &lines, &weight);
        CHECK(lines == 1 && weight == 128);
        x1_ScanLineInterpolate = 0;
        x1_xglSleep();
        zr_frame_line_blend_get(context, &lines, &weight);
        CHECK(lines == 0);
    }

    /* ---- Pacing: no late frame on the deterministic clock ---- */
    CHECK(x1_sRender.frame_count == 0);
    printf("step clock: %d frames, %u late\n", x1_FrameCount, x1_sRender.frame_count);

    /* ---- Pacing: a control thread that needs 60 ms makes every frame late ---- */
    zrt_clock_set_mode(ZRT_CLOCK_TIMER);
    zrt_clock_restart();
    x1_xglSleep();
    late_before = x1_sRender.frame_count;
    CHECK(late_before == 0);
    for (i = 0; i < 4; i++) {
        zp_sleep_until_ns(zp_time_ns() + 60000000ull);
        x1_xglSleep();
    }
    printf("timer clock, slow control thread: 4 frames, %u late\n", x1_sRender.frame_count - late_before);
    CHECK(x1_sRender.frame_count - late_before >= 3);
    CHECK(x1_sRender.frame_delta == 0); /* the buffer exchange takes it into frame_count */
    /* On time again: two frames without extra work are not late. */
    late_before = x1_sRender.frame_count;
    x1_xglSleep();
    x1_xglSleep();
    CHECK(x1_sRender.frame_count == late_before);

    zrt_coop_request_exit(0);
}

/* ---- High-FPS regression tests: shared model pose re-upload & one-shot script staging ---- */
typedef struct TestSharedModel {
    unsigned char header[0x50];
    int matrices_offset;
    int unused_54;
    int combined_matrices_offset;
    int model_matrices_offset;
    JntMatrix matrices[2];
    JntMatrix combined_matrices[2];
    JntMatrix model_matrices[2];
} TestSharedModel;

typedef struct TestJointFile {
    unsigned char magic[4];
    unsigned short version;
    unsigned short channel_limit;
    unsigned short primary_id;
    unsigned short secondary_id;
    unsigned short additional_primary_count;
    unsigned short additional_secondary_count;
    JntStaticChannel channels[3];
} TestJointFile;

static void fill_unconverted_joint(JntMatrix *dst, float sx, float sy, float sz, float tx, float ty, float tz) {
    memset(dst, 0, sizeof(*dst));
    dst->elements[0][0] = 1.0f;
    dst->elements[0][3] = sx;
    dst->elements[1][1] = 1.0f;
    dst->elements[1][3] = sy;
    dst->elements[2][2] = 1.0f;
    dst->elements[2][3] = sz;
    dst->elements[3][0] = tx;
    dst->elements[3][1] = ty;
    dst->elements[3][2] = tz;
    dst->elements[3][3] = 1.0f;
}

static void fill_identity_matrix(JntMatrix *dst, float tx, float ty, float tz) {
    memset(dst, 0, sizeof(*dst));
    dst->elements[0][0] = 1.0f;
    dst->elements[1][1] = 1.0f;
    dst->elements[2][2] = 1.0f;
    dst->elements[3][0] = tx;
    dst->elements[3][1] = ty;
    dst->elements[3][2] = tz;
    dst->elements[3][3] = 1.0f;
}

static void test_shared_model_pose_reapply(void) {
    TestSharedModel model;
    TestJointFile joint;
    JntMatrix actor_a[3];
    JntMatrix actor_b[3];
    JntMatrix expected_mat;
    JntMatrix expected_combined;

    memset(&model, 0, sizeof(model));
    model.matrices_offset = (int)offsetof(TestSharedModel, matrices);
    model.combined_matrices_offset = (int)offsetof(TestSharedModel, combined_matrices);
    model.model_matrices_offset = (int)offsetof(TestSharedModel, model_matrices);
    fill_identity_matrix(&model.model_matrices[0], 0.5f, -0.25f, 1.0f);
    fill_identity_matrix(&model.model_matrices[1], 1.5f, 2.0f, -0.5f);

    memset(&joint, 0, sizeof(joint));
    joint.magic[0] = 'J';
    joint.magic[1] = 'N';
    joint.magic[2] = 'T';
    joint.magic[3] = '\0';
    joint.version = 1;
    joint.primary_id = 3;
    joint.secondary_id = 0;
    joint.channel_limit = 3;
    joint.channels[0].type = 0; /* root */
    joint.channels[1].type = 5; /* direct matrix copy */
    joint.channels[2].type = 2; /* combined matrix multiply */

    fill_unconverted_joint(&actor_a[0], 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f);
    fill_unconverted_joint(&actor_a[1], 2.0f, 3.0f, 4.0f, 1.0f, 2.0f, 3.0f);
    fill_unconverted_joint(&actor_a[2], 1.5f, 1.5f, 1.5f, -4.0f, 5.0f, 6.0f);

    fill_unconverted_joint(&actor_b[0], 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f);
    fill_unconverted_joint(&actor_b[1], 0.5f, 0.5f, 0.5f, 9.0f, 8.0f, 7.0f);
    fill_unconverted_joint(&actor_b[2], 0.25f, 0.25f, 0.25f, -9.0f, -8.0f, -7.0f);

    /* Actor A uploads its pose on the logic frame (in-place convert4 + upload). */
    x1_JNT_setFlags(0x8000);
    x1_JNT_setModel(&model, (JntHairIdSource *)&joint);
    x1_JNT_setMatrix(actor_a);
    x1_JNT_setModelMatrix();
    expected_mat = model.matrices[0];
    expected_combined = model.combined_matrices[1];
    CHECK(fabsf(expected_mat.elements[0][0] - 2.0f) < 1e-5f);
    CHECK(fabsf(expected_mat.elements[1][1] - 3.0f) < 1e-5f);
    CHECK(fabsf(expected_mat.elements[2][2] - 4.0f) < 1e-5f);
    CHECK(fabsf(actor_a[1].elements[0][3]) < 1e-5f); /* convert4 zeroed row w */

    /* Sibling actor B shares the same model and overwrites its tables on a sub-frame. */
    x1_JNT_setModel(&model, (JntHairIdSource *)&joint);
    x1_JNT_setMatrix(actor_b);
    x1_JNT_setModelMatrix();
    CHECK(memcmp(&model.matrices[0], &expected_mat, sizeof(JntMatrix)) != 0);
    CHECK(memcmp(&model.combined_matrices[1], &expected_combined, sizeof(JntMatrix)) != 0);

    /* Actor A holds its pose and re-applies its already-converted buffer: must restore A bit-for-bit,
     * neither stealing B's skeleton nor zeroing out A's rows via a second convert4. */
    x1_JNT_setModel(&model, (JntHairIdSource *)&joint);
    x1_JNT_setMatrix(actor_a);
    x1_JNT_applyModelMatrix();
    CHECK(memcmp(&model.matrices[0], &expected_mat, sizeof(JntMatrix)) == 0);
    CHECK(memcmp(&model.combined_matrices[1], &expected_combined, sizeof(JntMatrix)) == 0);

    /* Idempotent across repeated sub-frames (e.g. 240 FPS = 7 held sub-frames). */
    x1_JNT_applyModelMatrix();
    CHECK(memcmp(&model.matrices[0], &expected_mat, sizeof(JntMatrix)) == 0);
    CHECK(memcmp(&model.combined_matrices[1], &expected_combined, sizeof(JntMatrix)) == 0);
}

static void test_script_transform_step(void) {
    Actor *a = &x1_actor[0];
    Vector4 shown;

    memset(x1_actor, 0, sizeof(x1_actor));
    memset(x1_MapUnit, 0, sizeof(x1_MapUnit));
    for (int i = 0; i < MAP_UNIT_COUNT; i++) {
        x1_MapUnit[i].serial = -1;
    }
    x1_GameLoopState.kind = GAME_MODE_CF_EVENT;
    x1_Step.dt = 0.5f;
    x1_Step.tick = 1;

    a->number = 0;
    a->inUseId = 0x101;
    a->position.x = 5.25f;
    a->position.y = 0.15f;
    a->position.z = 13.75f;
    a->rotation.y = 0.2f;
    a->scale.x = a->scale.y = a->scale.z = 1.0f;

    /* Logic frame 1: one-shot Chr.setTranslate staging nudge (< 0.25m) on a camera cut,
     * plus an unrelated non-script rotation delta. Position must snap immediately while
     * non-script rotation still interpolates halfway. */
    x1_FieldStepTick();
    x1_ActStepBeginAll(0.5f);
    a->position.x = 5.32f;
    a->position.y = 0.105f;
    a->position.z = 13.68f;
    x1_ActStepScriptTransform(a, 0x07u);
    /* A second script write in the same logic frame must stay a one-shot cut. */
    x1_ActStepScriptTransform(a, 0x07u);
    a->rotation.y = 0.4f;

    x1_ActStepShownPosition(a, &shown);
    CHECK(fabsf(shown.x - 5.32f) < 1e-5f);
    CHECK(fabsf(shown.y - 0.105f) < 1e-5f);
    CHECK(fabsf(shown.z - 13.68f) < 1e-5f);

    x1_ActStepMotion(a);
    x1_FieldStepShow();
    CHECK(fabsf(a->position.x - 5.32f) < 1e-5f);
    CHECK(fabsf(a->position.y - 0.105f) < 1e-5f);
    CHECK(fabsf(a->position.z - 13.68f) < 1e-5f);
    CHECK(fabsf(a->rotation.y - 0.3f) < 1e-5f);

    x1_FieldStepPiece();
    CHECK(fabsf(a->position.x - 5.32f) < 1e-5f);
    CHECK(fabsf(a->rotation.y - 0.4f) < 1e-5f);

    /* Logic frame 2: consecutive-frame script write (e.g. scripted glide / elevator)
     * must interpolate smoothly halfway on piece 1 and finish on piece 2. */
    x1_FieldStepTick();
    x1_ActStepBeginAll(0.5f);
    a->position.x = 5.40f;
    x1_ActStepScriptTransform(a, 0x07u);

    x1_ActStepShownPosition(a, &shown);
    CHECK(fabsf(shown.x - 5.36f) < 1e-5f);

    x1_ActStepMotion(a);
    x1_FieldStepShow();
    CHECK(fabsf(a->position.x - 5.36f) < 1e-5f);

    x1_FieldStepPiece();
    CHECK(fabsf(a->position.x - 5.40f) < 1e-5f);

    /* Reset step state so the rest of test_x1_render starts clean. */
    x1_FieldStepTick();
    x1_Step.dt = 1.0f;
    x1_GameLoopState.kind = 0;
}

int main(void) {
    ZrContextDesc desc;
    ZGameRunArgs args;

    zlog_add_console_sink();
    test_shared_model_pose_reapply();
    test_script_transform_step();
    if (failures) {
        printf("high-fps unit checks failed: %d failures\n", failures);
        return 1;
    }

    memset(&desc, 0, sizeof(desc));
    context = zr_context_create(&desc);
    if (!context) {
        printf("no graphics device, skipped\n");
        return 77;
    }
    memset(&args, 0, sizeof(args));
    args.render = context;
    x1_frame_session_set(&args);
    zrt_clock_set_mode(ZRT_CLOCK_STEP);

    x1_xglThreadInitial();
    x1_xglThreadRotate();

    printf("%d frames, %d failures\n", x1_FrameCount, failures);
    return failures ? 1 : 0;
}
