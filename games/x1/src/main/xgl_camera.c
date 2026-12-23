#include "common.h"
#include "shared.h"
#include "quadword.h"
#include "engine/zgs_vec.h"
#include "main/xgl_thread.h"

/* Studio camera states handled by xglCameraControl. */
#define CAMERA_STATE_TRAVEL_MANUAL 2 /* pad-flown free camera */
#define CAMERA_STATE_TRAVEL_CHASE 3  /* follows chase_reference at chase_distance */

/* The camera draws into the GS 4096x4096 primitive space centred on 2048. */
#define CAMERA_GS_COORD_SIZE 4096.0f
#define CAMERA_GS_COORD_CENTER 2048.0f
/* 24-bit depth buffer. */
#define CAMERA_DEPTH_MAX 0xffffff

/* Free-camera tuning: focus steps between the limits and 5.0f is the neutral focus. */
#define CAMERA_FOCUS_DEFAULT 5.0f
#define CAMERA_FOCUS_MAX 9.0f
#define CAMERA_FOCUS_MIN 1.0f
#define CAMERA_FOV_DEFAULT 0.69813174f
#define CAMERA_FOV_STEP 0.0011170107f
#define CAMERA_BOOST_SCALE 4.0f
#define CAMERA_TURN_STEP_PITCH_YAW 6.981317e-05f
#define CAMERA_TURN_STEP_ROLL 0.0022340214f
#define CAMERA_MOVE_STEP_STICK 0.0002f
#define CAMERA_MOVE_STEP_HEIGHT 0.0064f
#define CAMERA_VELOCITY_DAMPING 0.8f
/* Chase camera distance and height limits. */
#define CAMERA_CHASE_DISTANCE_MIN 0.4f
#define CAMERA_CHASE_DISTANCE_MAX 100.0f
#define CAMERA_CHASE_HEIGHT_MIN 0.4f
#define CAMERA_CHASE_HEIGHT_MAX 100.0f
#define CAMERA_CHASE_FOLLOW_RATE 0.2f
/* Default clip planes. */
#define CAMERA_NEAR_CLIP_DEFAULT 0.01f
#define CAMERA_FAR_CLIP_DEFAULT 99000.0f

typedef struct XglCamera XglCamera;

typedef struct XglCameraScreen XglCameraScreen;

/* The screen subobject begins at +0x10; its viewport occupies +0x60..+0x6f. */
typedef struct CameraScreen {
    u8 unmodeled_00[0x50];
    Vector4 window;
} CameraScreen;

typedef struct CameraWindowData {
    u8 unmodeled_00[0x10];
    CameraScreen screen;
} CameraWindowData;

/* sRender is 0x5c bytes; its signed screen dimensions are at +4 and +6. */
typedef struct RenderWindowLimits {
    u8 unmodeled_00[4];
    union {
        struct {
            short width;
            short height;
        };
        int packed_size;
    };
    u8 unmodeled_08[0x54];
} RenderWindowLimits;

/* Two 0x68-byte pad records; TravelScale reads port 1's held mask. */
struct CameraPadRecord {
    u8 unmodeled_00[0x28];
    union {
        u16 held_buttons;
        u8 held_bytes[2];
    };
    u16 pressed_buttons;
    u8 unmodeled_2c[0x34];
    u8 analog_magnitude[4];
    signed char analog_signed[4];
};

/* DISPLAY register of the GS display environment at +0x18. */
typedef struct CameraDisplayEnv {
    u8 unmodeled_00[0x18];
    x1_s64 display;
    u8 unmodeled_20[0x30];
} CameraDisplayEnv;

extern RenderWindowLimits x1_sRender;
extern struct CameraPadRecord x1_PadData[2];
extern CameraDisplayEnv x1_DispEnv;

static void xglCameraScreenInit(StudioCamera *studio);
static void xglCameraTravelInit(StudioCamera *studio);

/* Move passes an unused second register argument; the callee reads only a0. */
static void xglCameraViewScreen(StudioCamera *studio, const Vector4 *offset);
static void xglCameraViewTravel(StudioCamera *studio, Vector4 *offset);
static void xglCameraViewVolume(StudioCamera *studio, Vector4 *offset);

extern void x1_xglVectorScaleXYZ(Vector4 *destination, const Vector4 *source, float scale);

extern void x1_xglVectorNormal(Vector4 *destination, const Vector4 *source);
extern void x1_xglMatrixStackInverse(void);
extern void x1_xglMatrixStackMul(Matrix4 matrix);

extern void x1_xglMatrixStackFrustum(float left, float right, float bottom, float top, float near, float far);

extern void x1_xglVectorMulMat(Vector4 *destination, Matrix4 matrix, const Vector4 *vector);

extern void x1_xglPlaneParameter(Vector4 *destination, const Vector4 *p0, const Vector4 *p1, const Vector4 *p2);

extern void x1_xglVectorScale(Vector4 *destination, const Vector4 *source, float scale);

extern float x1_xglSin(float angle);
extern float x1_xglCos(float angle);

extern void x1_xglVectorScaleAddXYZ(float scale, Vector4 *destination, const Vector4 *source, const Vector4 *other);

static Vector4 sClipRange_0;

static Vector4 sPortEffect_1;

static Vector4 sShootAngleR_2;

static Vector4 sShootAngleV_3;

static Vector4 sShootAngleA_4;

static Vector4 sShootPlaceR_5;

static Vector4 sShootPlaceV_6;

static Vector4 sShootPlaceA_7;

static Vector4 sChaseRefPos_8;

static Vector4 sChaseIntPos_9;

static Vector4 sShootAngleA_10 = {0.0f, 0.0f, 0.0f, 1.0f};

static Vector4 sShootPlaceA_11 = {0.0f, 0.0f, 0.0f, 1.0f};

static signed char aaiVertexIndex[6][3];

static Vector4 sClipRange_0 = {.x = 0.0099999997764825821f, .y = 99000.0f, .z = 0.0f, .w = 0.0f};

static Vector4 sPortEffect_1 = {.x = 1.0f, .y = 1.0f, .z = 1.0f, .w = 100.0f};

static Vector4 sShootAngleR_2 = {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 1.0f};

static Vector4 sShootAngleV_3 = {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 1.0f};

static Vector4 sShootAngleA_4 = {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 1.0f};

static Vector4 sShootPlaceR_5 = {.x = 0.0f, .y = 1.0f, .z = 4.0f, .w = 1.0f};

static Vector4 sShootPlaceV_6 = {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 1.0f};

static Vector4 sShootPlaceA_7 = {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 1.0f};

static Vector4 sChaseRefPos_8 = {.x = 0.0f, .y = 1.0f, .z = 0.0f, .w = 1.0f};

static Vector4 sChaseIntPos_9 = {.x = 0.0f, .y = 1.0f, .z = 0.0f, .w = 1.0f};

static signed char aaiVertexIndex[6][3] = {{0, 2, 4}, {1, 0, 5}, {0, 1, 2}, {3, 1, 7}, {2, 3, 6}, {4, 6, 5}};

/* Declared here, not at the top: moving it up changes the original code. */
#include "xgl_camera.h"
#include "main/xgl_camera.h"
#include "main/xgl_2.h"
#include "x1_frame.h"

static void xglCameraControlInit(StudioCamera *camera) {
    camera->state = camera->active = 0;
}

/* Sets the default depth range, clip range, port effect, resolution and window of the camera screen from sRender. */
static void xglCameraScreenInit(StudioCamera *studio) {
    XglCamera *camera = (XglCamera *)studio;
    XglCameraScreen *screen = &camera->screen;

    screen->depthMax = CAMERA_DEPTH_MAX;
    screen->depthMin = 0;
    QuadwordCopy(&screen->clipRange, &sClipRange_0);
    QuadwordCopy(&screen->portEffect, &sPortEffect_1);
    screen->resolution.x = x1_sRender.width;
    screen->resolution.y = x1_sRender.height;
    screen->resolution.z = x1_sRender.width;
    screen->resolution.w = x1_sRender.height;
    screen->window.x = 0.0f;
    screen->window.y = 0.0f;
    screen->window.z = x1_sRender.width;
    screen->window.w = x1_sRender.height;
}

/* Sets the travel state (focus, fov, rotation, position and chase point) to the default vectors. */
static void xglCameraTravelInit(StudioCamera *studio) {
    XglCamera *camera = (XglCamera *)studio;
    CameraTravel *travel = &camera->travel;

    travel->focus = CAMERA_FOCUS_DEFAULT;
    travel->fov = CAMERA_FOV_DEFAULT;
    travel->fov_velocity = 0.0f;
    travel->scale = 0.0f;
    QuadwordCopy(&travel->rotation, &sShootAngleR_2);
    QuadwordCopy(&travel->angle_velocity, &sShootAngleV_3);
    QuadwordCopy(&travel->angle_delta, &sShootAngleA_4);
    QuadwordCopy(&travel->position, &sShootPlaceR_5);
    QuadwordCopy(&travel->place_velocity, &sShootPlaceV_6);
    QuadwordCopy(&travel->place_delta, &sShootPlaceA_7);
    travel->chase_yaw = travel->rotation.y;
    travel->chase_distance = travel->position.z;
    QuadwordCopy(&travel->chase_reference, &sChaseRefPos_8);
    QuadwordCopy(&travel->chase_position, &sChaseIntPos_9);
}

/*
 * The travel cameras advance once per drawn frame, by the frame's length dt in logic frames
 * (x1_StepFrameDt). A logic frame damps a velocity by CAMERA_VELOCITY_DAMPING, adds the pad's
 * step to it and adds it to the position. A frame of dt damps by the damping to the power dt, adds
 * dt times the step and dt times the velocity: the original at dt 1.0f, and close to it on logic
 * frame boundaries otherwise.
 */
static Vector4 xglCameraTravelAdvance(Vector4 position, Vector4 velocity, float dt) {
    return zgs_vec_make(position.x + velocity.x * dt, position.y + velocity.y * dt, position.z + velocity.z * dt,
                       position.w);
}

/* Scales the steps of the pad by the frame's length. */
static void xglCameraTravelSpan(CameraTravel *travel, float dt) {
    travel->scale *= dt;
    x1_xglVectorScaleXYZ(&travel->angle_delta, &travel->angle_delta, dt);
    x1_xglVectorScaleXYZ(&travel->place_delta, &travel->place_delta, dt);
}

static void xglCameraTravelReset(CameraTravel *travel) {
    travel->scale = 0.0f;
    QuadwordCopy(&travel->angle_delta, &sShootAngleA_10);
    QuadwordCopy(&travel->place_delta, &sShootPlaceA_11);
}

/* Steps focus with Circle and Square within its limits, and sets the zoom scale while R1 or R2 is held.
 * The pad keeps its pressed edges for the whole logic frame, so the focus steps on the picture that
 * holds the start of a logic frame only. */
static void xglCameraTravelFocus(CameraTravel *travel) {
    if (x1_StepDrawTick && (x1_PadData[1].pressed_buttons & PAD_CIRCLE)) {
        if (travel->focus < CAMERA_FOCUS_MAX) {
            travel->focus += 1.0f;
        }
    }
    if (x1_StepDrawTick && (x1_PadData[1].pressed_buttons & PAD_SQUARE)) {
        if (travel->focus > CAMERA_FOCUS_MIN) {
            travel->focus -= 1.0f;
        }
    }
    if (x1_PadData[1].held_buttons & PAD_R1) {
        travel->scale = CAMERA_FOV_STEP;
    }
    if (x1_PadData[1].held_buttons & PAD_R2) {
        travel->scale = -CAMERA_FOV_STEP;
    }
}

/* Scales the angle and place deltas by the focus, and by the boost factor while Cross is held. */
static void xglCameraTravelScale(CameraTravel *travel) {
    float angle_scale;
    Vector4 *angle = &travel->angle_delta;

    if (x1_PadData[1].held_buttons & PAD_CROSS) {
        travel->scale *= CAMERA_BOOST_SCALE;
        x1_xglVectorScaleXYZ(angle, angle, CAMERA_BOOST_SCALE);
        x1_xglVectorScaleXYZ(&travel->place_delta, &travel->place_delta, CAMERA_BOOST_SCALE);
    }
    angle_scale = (travel->focus - CAMERA_FOCUS_DEFAULT) * 0.08f + 1.0f;
    travel->scale *= angle_scale;
    x1_xglVectorScaleXYZ(angle, angle, angle_scale);
    x1_xglVectorScaleXYZ(&travel->place_delta, &travel->place_delta,
                         (travel->focus - CAMERA_FOCUS_DEFAULT) * 0.24f + 1.0f);
}

/*
 * Free-camera travel for one frame: pad sticks and buttons set the angle and
 * place deltas, which are integrated into the rotation and position.
 */
static void xglCameraTravelManual(XglCamera *camera) {
    CameraTravel *travel = &camera->travel;
    Vector4 axes[4];
    float damping;
    const float dt = x1_StepFrameDt;

    xglCameraTravelReset(travel);
    xglCameraTravelFocus(travel);
    if (x1_PadData[1].analog_signed[1] < 0) {
        travel->angle_delta.x =
            (x1_PadData[1].analog_signed[1] + x1_PadData[1].analog_magnitude[1]) * -CAMERA_TURN_STEP_PITCH_YAW;
    }
    if (x1_PadData[1].analog_signed[1] > 0) {
        travel->angle_delta.x =
            (x1_PadData[1].analog_signed[1] - x1_PadData[1].analog_magnitude[1]) * -CAMERA_TURN_STEP_PITCH_YAW;
    }
    if (x1_PadData[1].analog_signed[0] < 0) {
        travel->angle_delta.y =
            (x1_PadData[1].analog_signed[0] + x1_PadData[1].analog_magnitude[0]) * -CAMERA_TURN_STEP_PITCH_YAW;
    }
    if (x1_PadData[1].analog_signed[0] > 0) {
        travel->angle_delta.y =
            (x1_PadData[1].analog_signed[0] - x1_PadData[1].analog_magnitude[0]) * -CAMERA_TURN_STEP_PITCH_YAW;
    }
    if (x1_PadData[1].held_buttons & PAD_LEFT) {
        travel->angle_delta.z = CAMERA_TURN_STEP_ROLL;
    }
    if (x1_PadData[1].held_buttons & PAD_RIGHT) {
        travel->angle_delta.z = -CAMERA_TURN_STEP_ROLL;
    }
    if (x1_PadData[1].analog_signed[2] < 0) {
        travel->place_delta.x =
            (x1_PadData[1].analog_signed[2] + x1_PadData[1].analog_magnitude[2]) * CAMERA_MOVE_STEP_STICK;
    }
    if (x1_PadData[1].analog_signed[2] > 0) {
        travel->place_delta.x =
            (x1_PadData[1].analog_signed[2] - x1_PadData[1].analog_magnitude[2]) * CAMERA_MOVE_STEP_STICK;
    }
    if (x1_PadData[1].held_buttons & PAD_L2) {
        travel->place_delta.y = -CAMERA_MOVE_STEP_HEIGHT;
    }
    if (x1_PadData[1].held_buttons & PAD_L1) {
        travel->place_delta.y = CAMERA_MOVE_STEP_HEIGHT;
    }
    if (x1_PadData[1].analog_signed[3] < 0) {
        travel->place_delta.z =
            (x1_PadData[1].analog_signed[3] + x1_PadData[1].analog_magnitude[3]) * CAMERA_MOVE_STEP_STICK;
    }
    if (x1_PadData[1].analog_signed[3] > 0) {
        travel->place_delta.z =
            (x1_PadData[1].analog_signed[3] - x1_PadData[1].analog_magnitude[3]) * CAMERA_MOVE_STEP_STICK;
    }
    /* Damp the velocities, add the deltas, then integrate them into rotation and position. */
    damping = zstep_decay(CAMERA_VELOCITY_DAMPING, dt);
    xglCameraTravelScale(travel);
    xglCameraTravelSpan(travel, dt);
    travel->fov_velocity = travel->fov_velocity * damping + travel->scale;
    travel->fov += travel->fov_velocity * dt;
    x1_xglVectorScaleXYZ(&travel->angle_velocity, &travel->angle_velocity, damping);
    x1_xglVectorScaleXYZ(&travel->place_velocity, &travel->place_velocity, damping);
    travel->angle_velocity = zgs_vec_add_xyz(travel->angle_velocity, travel->angle_delta);
    x1_xglMatrixStackUnit();
    x1_xglMatrixStackRotY(travel->rotation.y);
    x1_xglMatrixStackSave((float (*)[4])axes);
    x1_xglVectorScaleAddXYZ(travel->place_delta.x, &travel->place_velocity, &axes[0], &travel->place_velocity);
    travel->place_velocity.y += travel->place_delta.y;
    x1_xglVectorScaleAddXYZ(travel->place_delta.z, &travel->place_velocity, &axes[2], &travel->place_velocity);
    travel->rotation = xglCameraTravelAdvance(travel->rotation, travel->angle_velocity, dt);
    travel->position = xglCameraTravelAdvance(travel->position, travel->place_velocity, dt);
}

/*
 * Chase-camera travel for one frame: the chase point follows chase_reference,
 * distance and height are clamped, and the rotation aims from the position at
 * the chase point.
 */
static void xglCameraTravelChase(XglCamera *camera) {
    CameraTravel *travel = &camera->travel;
    Vector4 offset;
    Vector4 placement[4];
    float damping;
    const float dt = x1_StepFrameDt;
    float yaw_sine;

    xglCameraTravelReset(travel);
    xglCameraTravelFocus(travel);
    if (x1_PadData[1].analog_signed[2] < 0) {
        travel->angle_delta.y =
            (x1_PadData[1].analog_signed[2] + x1_PadData[1].analog_magnitude[2]) * CAMERA_TURN_STEP_PITCH_YAW;
    }
    if (x1_PadData[1].analog_signed[2] > 0) {
        travel->angle_delta.y =
            (x1_PadData[1].analog_signed[2] - x1_PadData[1].analog_magnitude[2]) * CAMERA_TURN_STEP_PITCH_YAW;
    }
    if (x1_PadData[1].held_buttons & PAD_L2) {
        travel->place_delta.y = -CAMERA_MOVE_STEP_HEIGHT;
    }
    if (x1_PadData[1].held_buttons & PAD_L1) {
        travel->place_delta.y = CAMERA_MOVE_STEP_HEIGHT;
    }
    if (x1_PadData[1].analog_signed[3] < 0) {
        travel->place_delta.z =
            (x1_PadData[1].analog_signed[3] + x1_PadData[1].analog_magnitude[3]) * CAMERA_MOVE_STEP_STICK;
    }
    if (x1_PadData[1].analog_signed[3] > 0) {
        travel->place_delta.z =
            (x1_PadData[1].analog_signed[3] - x1_PadData[1].analog_magnitude[3]) * CAMERA_MOVE_STEP_STICK;
    }
    damping = zstep_decay(CAMERA_VELOCITY_DAMPING, dt);
    xglCameraTravelScale(travel);
    xglCameraTravelSpan(travel, dt);
    travel->fov_velocity = travel->fov_velocity * damping + travel->scale;
    travel->fov += travel->fov_velocity * dt;
    x1_xglVectorScaleXYZ(&travel->angle_velocity, &travel->angle_velocity, damping);
    x1_xglVectorScaleXYZ(&travel->place_velocity, &travel->place_velocity, damping);
    travel->angle_velocity = zgs_vec_add_xyz(travel->angle_velocity, travel->angle_delta);
    travel->place_velocity = zgs_vec_add_xyz(travel->place_velocity, travel->place_delta);
    travel->chase_distance += travel->place_velocity.z * dt;
    travel->chase_yaw += travel->angle_velocity.y * dt;
    if (travel->chase_distance < CAMERA_CHASE_DISTANCE_MIN) {
        travel->chase_distance = CAMERA_CHASE_DISTANCE_MIN;
    }
    if (travel->chase_distance > CAMERA_CHASE_DISTANCE_MAX) {
        travel->chase_distance = CAMERA_CHASE_DISTANCE_MAX;
    }
    /* Move the chase point toward the reference by CAMERA_CHASE_FOLLOW_RATE while it is within 1.0, otherwise snap to
     * it. */
    offset = zgs_vec_sub_xyz(travel->chase_reference, travel->chase_position);
    x1_xglVectorLength(&offset.w, &offset);
    if (offset.w < 1.0f) {
        x1_xglVectorScaleAddXYZ(zstep_blend(CAMERA_CHASE_FOLLOW_RATE, dt), &travel->chase_position, &offset,
                                &travel->chase_position);
    } else {
        QuadwordCopy(&travel->chase_position, &travel->chase_reference);
    }
    offset.x = 0.0f;
    offset.y = 0.0f;
    offset.z = travel->chase_distance;
    offset.w = 1.0f;
    x1_xglMatrixStackUnit();
    x1_xglMatrixStackTrans(&travel->chase_position.x);
    x1_xglMatrixStackRotY(travel->chase_yaw);
    x1_xglMatrixStackTrans(&offset.x);
    x1_xglMatrixStackSave((float (*)[4])placement);
    travel->position.y += travel->place_velocity.y * dt;
    travel->position.x = placement[3].x;
    travel->position.z = placement[3].z;
    if (travel->position.y < CAMERA_CHASE_HEIGHT_MIN) {
        travel->position.y = CAMERA_CHASE_HEIGHT_MIN;
    }
    if (travel->position.y > CAMERA_CHASE_HEIGHT_MAX) {
        travel->position.y = CAMERA_CHASE_HEIGHT_MAX;
    }
    /* Derive yaw and pitch of the direction from position to the chase point. */
    offset = zgs_vec_sub_xyz(travel->chase_position, travel->position);
    x1_xglVectorNormal(&offset, &offset);
    offset.z = -offset.z;
    travel->rotation.y = atan2f(offset.x, offset.z);
    yaw_sine = x1_xglSin(travel->rotation.y);
    travel->rotation.x = atan2f(offset.y, offset.x * yaw_sine + offset.z * x1_xglCos(travel->rotation.y));
    travel->rotation.y = -travel->rotation.y;
}

/*
 * Runs the travel update for the camera's state: manual flight (state 2) or chase
 * (state 3). Holding Select suspends the update, and Select with Triangle resets the travel.
 */
int x1_xglCameraTravelProc(StudioCamera *studio) {
    XglCamera *camera = (XglCamera *)studio;

    switch (camera->state) {
    case 0:
    case 1:
    case 4:
    default: break;
    case CAMERA_STATE_TRAVEL_MANUAL:
        if (!(x1_PadData[1].held_buttons & PAD_SELECT)) {
            xglCameraTravelManual(camera);
            break;
        }
        if (x1_PadData[1].pressed_buttons & PAD_TRIANGLE) {
            xglCameraTravelInit(studio);
        }
        break;
    case CAMERA_STATE_TRAVEL_CHASE:
        if (x1_PadData[1].held_buttons & PAD_SELECT) {
            if (x1_PadData[1].pressed_buttons & PAD_TRIANGLE) {
                xglCameraTravelInit(studio);
            }
            break;
        }
        xglCameraTravelChase(camera);
        break;
    }
    /* The original left its result unset. The only caller ignores it. */
    return 0;
}

/* Computes the screen projection, screen offset and scale, and the clip range of the camera from its window and
 * resolution. */
static void xglCameraViewScreen(StudioCamera *studio, const Vector4 *offset) {
    XglCamera *camera = (XglCamera *)studio;
    XglCameraScreen *screen = &camera->screen;
    float depth[2];
    unsigned int near = screen->depthMin;
    unsigned int range;
    Vector4 scaled;
    float aspect;
    float magnify;
    float centerX;
    float centerY;

    const int dots_per_pixel = ((int)(x1_DispEnv.display >> 23) & 0xf) + 1;

    centerX = (screen->window.z + screen->window.x) * 0.5f - screen->resolution.x * 0.5f;
    magnify = zgs_console_div(54.0f, (float)dots_per_pixel);
    aspect = zgs_console_div(12.272727f, magnify);
    centerY = (screen->window.w + screen->window.y) * 0.5f - screen->resolution.y * 0.5f;
    if ((int)near >= 0) {
        depth[0] = (int)near;
    } else {
        float half = (float)(int)((near & 1) | (near >> 1));
        depth[0] = half + half;
    }
    range = screen->depthMax - near;
    if ((int)range >= 0) {
        depth[1] = (int)range;
    } else {
        float half = (float)(int)((range & 1) | (range >> 1));
        depth[1] = half + half;
    }
    if (screen->resolution.z > screen->resolution.w) {
        const float guard = CAMERA_GS_COORD_SIZE - __builtin_fabsf(2.0f * centerX);
        const float display_width = (float)(2560 / dots_per_pixel);
        const float native_width = display_width > (float)ZR_GAME_WIDTH ? display_width : (float)ZR_GAME_WIDTH;
        if (screen->resolution.z > native_width) {
            /* PORT: keep the original 4:3 camera-space clip guard band on both axes in widescreen.
             * Widening X past 4096/resolution.z enlarges the horizontal guard band past ±2048 GS
             * pixels, letting close walls right against the camera (e.g. ev1430 MC_VOK15 naka(10))
             * slip past stage_ground_guard and block the screen; clamping Y to 4096/native_width
             * keeps the vertical guard band from shrinking in widescreen. Side-wall triangles
             * strictly on one side of the screen stay kept by stage_ground_guard's side-guard rule. */
            const float x_scale = zgs_console_div(guard, screen->resolution.z);
            const float y_scale = zgs_console_div(guard, native_width);

            scaled.x = screen->resolution.x * x_scale;
            scaled.y = screen->resolution.y * y_scale;
            scaled.z = screen->resolution.z * x_scale;
            scaled.w = screen->resolution.w * y_scale;
        } else {
            x1_xglVectorScale(&scaled, &screen->resolution, zgs_console_div(guard, screen->resolution.z));
        }
    } else {
        x1_xglVectorScale(
            &scaled, &screen->resolution,
            zgs_console_div(CAMERA_GS_COORD_SIZE - __builtin_fabsf(2.0f * centerY), screen->resolution.w));
    }
    screen->clipRange.z = screen->projection.x * zgs_console_div(scaled.z, screen->resolution.z);
    screen->clipRange.w = screen->projection.y * zgs_console_div(scaled.w, screen->resolution.w);
    QuadwordCopy(&screen->projection, &screen->resolution);
    screen->projection.x *= aspect;
    screen->screenOffset.x = centerX + CAMERA_GS_COORD_CENTER;
    screen->projection.z *= aspect;
    screen->screenOffset.y = centerY + CAMERA_GS_COORD_CENTER;
    screen->screenOffset.z = depth[0] + depth[1] * 0.5f;
    screen->screenOffset.w = (1.0f - screen->portEffect.z) * 255.0f;
    screen->screenScale.x = scaled.x * screen->portEffect.x * 0.5f;
    screen->screenScale.y = -(scaled.y * screen->portEffect.y * 0.5f);
    screen->screenScale.z = -(depth[1] * 0.5f);
    screen->screenScale.w = screen->portEffect.z * screen->portEffect.w * 255.0f;
}

/*
 * Computes the travel frustum from fov and the clip range, then the camera
 * transform and its inverse from the travel position and rotation, shifted by offset.
 */
static void xglCameraViewTravel(StudioCamera *studio, Vector4 *offset) {
    XglCamera *camera = (XglCamera *)studio;
    Vector4 *frustum = &camera->travel.frustum[3];
    XglCameraScreen *screen = &camera->screen;
    CameraTravel *travel = &camera->travel;
    Vector4 extent;
    Vector4 ratio;
    Vector4 shift;
    float tangent;
    float nearClip;

    /*
     * The three quotients are divisions of the console's float unit. The wide window of the
     * clip range is computed by the screen step from the projection of the move before, so on
     * a camera's first move after init it is 0 by 0 and the wide ratio is 0 / 0: the console
     * gives the largest value, not a NaN. Its multiplicand in the frustum below is the wide
     * extent, which is then 0, so the wide lanes of the frustum are 0 for that move.
     */
    tangent = tanf(travel->fov * 0.5f);
    extent.y = extent.x = tangent;
    extent.w = extent.z = tangent * zgs_console_div(screen->clipRange.w, screen->projection.y);
    ratio.y = ratio.x = zgs_console_div(screen->projection.x, screen->projection.y);
    nearClip = screen->clipRange.x;
    ratio.w = ratio.z = zgs_console_div(screen->clipRange.z, screen->clipRange.w);
    travel->frustum[3].x = nearClip;
    travel->frustum[3].w = travel->frustum[3].y = screen->clipRange.y;
    travel->frustum[3].z = nearClip;
    /* frustum[3] *= extent, lane by lane. */
    *frustum = zgs_vec_mul(*frustum, extent);
    x1_xglVectorScale(&camera->travel.frustum[2], frustum, -1.0f);
    /* frustum[1] = frustum[3] * ratio, lane by lane. */
    camera->travel.frustum[1] = zgs_vec_mul(*frustum, ratio);
    x1_xglVectorScale(&camera->travel.frustum[0], &camera->travel.frustum[1], -1.0f);
    x1_xglMatrixStackUnit();
    shift = zgs_vec_sub_xyz(travel->position, *offset);
    x1_xglMatrixStackTrans(&shift.x);
    x1_xglMatrixStackRotY(travel->rotation.y);
    x1_xglMatrixStackRotX(travel->rotation.x);
    x1_xglMatrixStackRotZ(travel->rotation.z);
    x1_xglMatrixStackSave(camera->transform);
    x1_xglMatrixStackInverse();
    x1_xglMatrixStackSave(camera->inverseTransform);
}

/*
 * Builds the view volume: the frustum matrix, then the eight corners and six
 * planes of each of its two sets, and the packed plane set.
 */
static void xglCameraViewVolume(StudioCamera *studio, Vector4 *offset) {
    XglCamera *camera = (XglCamera *)studio;
    XglCameraScreen *screen = &camera->screen;
    CameraVolume *volume;
    Vector4 corner;
    int i;
    int j;
    int k;
    int edge;
    float gx;
    float gy;
    float gz;
    float (*viewInverse)[4];
    float (*transform)[4];
    Vector4 *travelFrustum;

    i = 0;
    travelFrustum = camera->travel.frustum;
    viewInverse = camera->inverseTransform;
    transform = camera->transform;
    for (; i < 1; i++) {
        volume = &camera->volume[i];
        QuadwordCopyMatrix(volume->frustum, travelFrustum);
        x1_xglMatrixStackUnit();
        x1_xglMatrixStackFrustum(volume->frustum[0][2], volume->frustum[1][2], volume->frustum[2][2],
                                 volume->frustum[3][2], screen->clipRange.x, screen->clipRange.y);
        x1_xglMatrixStackMul(viewInverse);
        x1_xglMatrixStackSave(volume->viewMatrix);
        for (j = 0; j < 2; j++) {
            for (k = 0; k < 8; k++) {
                edge = (((k & 4) >> 2) | ((j & 1) << 1));
                gx = volume->frustum[k & 1][edge];
                gy = volume->frustum[((k & 2) >> 1) | 2][edge];
                gz = (&screen->clipRange.x)[edge & 1];
                corner.x = gx;
                corner.y = gy;
                corner.z = -gz;
                corner.w = 1.0f;
                x1_xglVectorMulMat(&volume->vertex[j * 8 + k].vector, transform, &corner);
            }
            for (k = 0; k < 6; k++) {
                x1_xglPlaneParameter(&(volume->plane + j * 6)[k].vector,
                                     &(volume->vertex + j * 8)[aaiVertexIndex[k][0]].vector,
                                     &(volume->vertex + j * 8)[aaiVertexIndex[k][1]].vector,
                                     &(volume->vertex + j * 8)[aaiVertexIndex[k][2]].vector);
            }
        }
        for (j = 0; j < 4; j++) {
            for (k = 0; k < 3; k++) {
                volume->planeSet[0][j][k] = volume->plane[k].element[j];
                volume->planeSet[1][j][k] = volume->plane[k + 3].element[j];
                volume->planeSet[2][j][k] = volume->plane[k + 6].element[j];
                volume->planeSet[3][j][k] = volume->plane[k + 9].element[j];
            }
        }
    }
}

void x1_xglCameraInit(StudioCamera *camera) {
    xglCameraControlInit(camera);
    xglCameraScreenInit(camera);
    xglCameraTravelInit(camera);
}

void x1_xglCameraViewRecord(const StudioCamera *studio, ZrViewCamera *out) {
    const XglCamera *camera = (const XglCamera *)studio;
    const XglCameraScreen *screen = &camera->screen;
    float guard;
    int i;

    memcpy(out->view, camera->inverseTransform, sizeof(out->view));
    for (i = 0; i < 3; i++)
        out->position[i] = camera->transform[3][i];
    out->position[3] = 1.0f;
    out->tan_half_fov = tanf(camera->travel.fov * 0.5f);
    out->aspect = screen->projection.y != 0.0f ? zgs_console_div(screen->projection.x, screen->projection.y) : 0.0f;
    guard = screen->projection.y != 0.0f ? zgs_console_div(screen->clipRange.w, screen->projection.y) : 0.0f;
    out->guard = guard;
    /* PORT: in widescreen the clip volume reaches less far past the picture's sides than past its top and
     * bottom (xglCameraViewScreen). */
    out->guard_x = screen->projection.x != 0.0f ? zgs_console_div(screen->clipRange.z, screen->projection.x) : 0.0f;
    out->near_z = screen->clipRange.x;
    out->far_z = screen->clipRange.y;
    out->flags = 0;
    if (guard > 0.0f && guard < 1e6f && out->aspect > 0.0f && out->tan_half_fov > 0.0f)
        out->flags |= ZR_VIEW_CAMERA_VALID;
}

void x1_xglCameraViewParams(const StudioCamera *camera, unsigned int id, ZrViewParams *view) {
    int lane;

    /* A move of 1.0 in one frame is what the original's own jump test calls a jump
     * (x1_nmlModelAskNonLinearCamera). */
    x1_xglCameraViewRecord(camera, &view->camera);
    view->camera.id = id;
    view->camera.cut = x1_frame_camera_cuts();
    view->camera.jump_distance = 1.0f;
    for (lane = 0; lane < 3; lane++) {
        view->screen_scale[lane] = (&camera->screenScale.x)[lane];
        view->screen_offset[lane] = (&camera->screenOffset.x)[lane];
    }
}

void x1_xglCameraWindow(const StudioCamera *studio, Vector4 *out) {
    const XglCamera *camera = (const XglCamera *)studio;

    if (studio == 0 || out == 0) {
        return;
    }
    *out = camera->screen.window;
}

/* Updates the camera's screen, travel and view volume with no offset. */
void x1_xglCameraMove(StudioCamera *camera) {
    Vector4 offset;

    memset(&offset, 0, sizeof(offset));
    xglCameraViewScreen(camera, &offset);
    xglCameraViewTravel(camera, &offset);
    xglCameraViewVolume(camera, &offset);
}

/* Same as xglCameraMove, with the travel position shifted by offset. */
void x1_xglCameraMoveOffset(StudioCamera *camera, Vector4 *offset) {
    xglCameraViewScreen(camera, offset);
    xglCameraViewTravel(camera, offset);
    xglCameraViewVolume(camera, offset);
}

/*
 * The picture's width changed from before to now. A camera laid out for the picture takes the
 * new width: a window over the whole picture covers the new one, and a smaller window keeps its
 * place about the picture's middle. The projection and, for active cameras, the screen/travel/
 * volume matrices are updated immediately so non-tick interpolated frames stay centered without
 * waiting for the next logic move.
 */
void x1_xglCameraPictureWidth(StudioCamera *studio, int before, int now) {
    XglCamera *camera = (XglCamera *)studio;
    XglCameraScreen *screen = &camera->screen;
    const float shift = (float)(now - before) * 0.5f;
    float magnify;
    float aspect;

    if (screen->resolution.x != (float)before) {
        return;
    }
    magnify = zgs_console_div(54.0f, (float)(((int)(x1_DispEnv.display >> 23) & 0xf) + 1));
    aspect = zgs_console_div(12.272727f, magnify);
    screen->resolution.x = screen->resolution.z = (float)now;
    screen->projection.x = screen->projection.z = (float)now * aspect;
    if (screen->projection.y == 0.0f) {
        screen->projection.y = screen->resolution.y;
        screen->projection.w = screen->resolution.w;
    }
    if (screen->window.x == 0.0f && screen->window.z == (float)before) {
        screen->window.z = (float)now;
    } else {
        screen->window.x += shift;
        screen->window.z += shift;
    }
    if (camera->active != 0) {
        XglMatrixStack saved;
        Vector4 offset;

        memset(&offset, 0, sizeof(offset));
        memcpy(&saved, &x1_xglMatrixStack, sizeof(saved));
        xglCameraViewScreen(studio, &offset);
        xglCameraViewTravel(studio, &offset);
        xglCameraViewVolume(studio, &offset);
        memcpy(&x1_xglMatrixStack, &saved, sizeof(saved));
    }
}

/*
 * Syncs a camera to the current picture width in sRender. Restoring a saved StudioCamera copy
 * after video.aspect changed (menus, options/load screens, battles) would otherwise revert that
 * camera's screen resolution and window to the old aspect width and clip rendering on the right.
 */
void x1_xglCameraSyncPictureWidth(StudioCamera *studio) {
    const int now = x1_sRender.width;
    XglCameraScreen *screen;
    int before;

    if (studio == 0 || now <= 0) {
        return;
    }
    screen = &((XglCamera *)studio)->screen;
    before = (int)screen->resolution.x;
    if (before <= 0 || before == now) {
        return;
    }
    x1_xglCameraPictureWidth(studio, before, now);
}

/*
 * Sets the screen window of camera to the rectangle (left, top)-(right, bottom).
 * Reversed edges are swapped and each edge is clamped to the render size.
 * Does nothing when camera is null.
 */
void x1_xglCameraSetWindow(CameraWindowData *camera, int left, int top, int right, int bottom) {
    int swapCoordinate;
    CameraScreen *screen;

    if (camera == 0) {
        return;
    }
    screen = &camera->screen;
    if (right < left) {
        swapCoordinate = right;
        right = left;
        left = swapCoordinate;
    }
    if (bottom < top) {
        swapCoordinate = bottom;
        bottom = top;
        top = swapCoordinate;
    }
    if (left < 0)
        left = 0;
    if (right < 0)
        right = 0;
    if (top < 0)
        top = 0;
    if (bottom < 0)
        bottom = 0;
    if (left >= x1_sRender.width)
        left = x1_sRender.width - 1;
    if (top >= x1_sRender.height)
        top = x1_sRender.height - 1;
    if (right >= x1_sRender.width)
        right = x1_sRender.width - 1;
    if (bottom >= x1_sRender.height)
        bottom = x1_sRender.height - 1;
    screen->window.x = (float)left;
    screen->window.y = (float)top;
    screen->window.z = (float)right;
    screen->window.w = (float)bottom;
}

void x1_xglCameraClipRangeDefault(StudioCamera *camera) {
    camera->nearClip = CAMERA_NEAR_CLIP_DEFAULT;
    camera->farClip = CAMERA_FAR_CLIP_DEFAULT;
}
