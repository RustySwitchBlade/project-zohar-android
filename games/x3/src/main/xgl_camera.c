#include "common.h"
#include "shared.h"
#include "main/sdv.h"
#include "main/xgl_2.h"
#include "main/xgl_render.h"
#include "quadword.h"
#include "vu0_macro.h"
#include "main/xgl_pad.h"
#include "main/xgl_camera.h"
#include "main/xgl_studio.h"
#include "engine/zgs_console_float.h"
#include "x3_frame.h"
#include "x3_freecam.h"
#include "zohar/zr_scene.h"
#include <math.h>
#include <string.h>

void x3_sdvInitSpecialWork(void);

typedef int s32;

/* The camera focus hold flag, only stored here by x3_sdvStoreValue and read by the focus step. Zero until stored. */
static s32 gSdvCameraHold;

/* Stores the sdv camera hold flag (gSdvCameraHold): while it is nonzero the camera's focus steps stay still. */
void x3_sdvStoreValue(s32 storedValue) {
    gSdvCameraHold = storedValue;
}

/* Clears the sdv special buffer that replaces the camera pad input; xglCameraPadUpdate calls it after each step. */
void x3_sdvInitSpecialWork(void) {
    memset(&x3_sdvSpecialBuf, 0, sizeof(x3_sdvSpecialBuf));
}

/* Sets the camera pad override: the buttons and the four stick axes the camera pad updates read
 * instead of the pads; active is stored last. */
void x3_sdvSetCameraPadOverride(int held, int pressed, int repeated, int rightX, int rightY, int leftX, int leftY) {
    x3_sdvSpecialBuf.held = held;
    x3_sdvSpecialBuf.pressed = pressed;
    x3_sdvSpecialBuf.repeated = repeated;
    x3_sdvSpecialBuf.rightX = rightX;
    x3_sdvSpecialBuf.rightY = rightY;
    x3_sdvSpecialBuf.leftX = leftX;
    x3_sdvSpecialBuf.leftY = leftY;
    x3_sdvSpecialBuf.active = 1;
}

typedef float f32;

/* Resets the camera to pad port 1, camera state 0 (no pad update) and inactive. */
void x3_xglCameraResetState(XglCamera *camera) {
    camera->padPort = 1;
    camera->cameraState = 0;
    camera->active = 0;
}

extern Vector4 x3_gCameraDefaultClipRange;
extern Vector4 x3_gCameraDefaultPortEffect;
/* The render state; the camera screen takes its frame size. */
extern XglRenderStateBlock x3_gRenderStateBlock;

/* Fills the XglCameraScreen block at camera+0x10 with the default screen and the frame size. */
void x3_xglCameraScreenInit(XglCamera *camera) {
    XglCameraScreen *screen = &camera->screen;

    screen->depthMax = 0x00FFFFFF;
    screen->depthMin = 0;
    QuadwordCopy(&screen->clipRange.vector, &x3_gCameraDefaultClipRange);
    QuadwordCopy(&screen->portEffect, &x3_gCameraDefaultPortEffect);
    screen->resolution.vector.x = x3_gRenderStateBlock.frame_width;
    screen->resolution.vector.y = x3_gRenderStateBlock.frame_height;
    screen->resolution.vector.z = x3_gRenderStateBlock.frame_width;
    screen->resolution.vector.w = x3_gRenderStateBlock.frame_height;
    screen->window.vector.x = 0.0f;
    screen->window.vector.y = 0.0f;
    screen->window.vector.z = x3_gRenderStateBlock.frame_width;
    screen->window.vector.w = x3_gRenderStateBlock.frame_height;
}

extern Vector4 x3_gCameraDefaultRotation;
extern Vector4 x3_gCameraDefaultAngleVelocity;
extern Vector4 x3_gCameraDefaultAngleDelta;
extern Vector4 x3_gCameraDefaultPosition;
extern Vector4 x3_gCameraDefaultPlaceVelocity;
extern Vector4 x3_gCameraDefaultPlaceDelta;
extern Vector4 x3_gCameraDefaultChaseReference;
extern Vector4 x3_gCameraDefaultChasePosition;

/* Fills the CameraTravel block at camera+0x90 with the default travel view. */
void x3_xglCameraTravelDefaultInit(XglCamera *camera) {
    CameraTravel *travel = &camera->travel;

    travel->focus = 5.0f;
    travel->fov = 0.69813174f;
    travel->fast_travel_frames = 0;
    travel->fov_velocity = 0.0f;
    travel->scale = 0.0f;
    QuadwordCopy(&travel->rotation, &x3_gCameraDefaultRotation);
    QuadwordCopy(&travel->angle_velocity, &x3_gCameraDefaultAngleVelocity);
    QuadwordCopy(&travel->angle_delta, &x3_gCameraDefaultAngleDelta);
    QuadwordCopy(&travel->position, &x3_gCameraDefaultPosition);
    QuadwordCopy(&travel->place_velocity, &x3_gCameraDefaultPlaceVelocity);
    QuadwordCopy(&travel->place_delta, &x3_gCameraDefaultPlaceDelta);
    travel->chase_yaw = travel->rotation.y;
    travel->chase_distance = travel->position.z;
    QuadwordCopy(&travel->chase_reference, &x3_gCameraDefaultChaseReference);
    QuadwordCopy(&travel->chase_position, &x3_gCameraDefaultChasePosition);
}

extern Vector4 x3_gCameraResetAngleDelta;
extern Vector4 x3_gCameraResetPlaceDelta;

/* Clears the travel scale and resets the angle and place deltas. */
void x3_xglCameraTravelReset(XglCamera *camera) {
    camera->travel.scale = 0.0f;
    QuadwordCopy(&camera->travel.angle_delta, &x3_gCameraResetAngleDelta);
    QuadwordCopy(&camera->travel.place_delta, &x3_gCameraResetPlaceDelta);
}

extern PadRecord x3_PadData[2];

/* The buttons of the focus and scale update (PS2 pad bits: R2, L1, R1, circle, square). */
#define CAMERA_FOCUS_BTN_SCALE_DOWN 0x0002
#define CAMERA_FOCUS_BTN_SHIFTS 0x000E
#define CAMERA_FOCUS_BTN_SCALE_UP 0x0008
#define CAMERA_FOCUS_BTN_IN 0x0020
#define CAMERA_FOCUS_BTN_OUT 0x0080
/* From 10 on the focus steps while the button is held, below it once per press. */
#define CAMERA_FOCUS_HELD_MIN 10.0f
#define CAMERA_FOCUS_MAX 99.0f
#define CAMERA_FOCUS_MIN 1.0f

/* The travel scale the scale buttons set (in radians per frame). */
#define CAMERA_SCALE_STEP 0.0011170107f

/* Pad update of the travel focus and scale: steps the focus between 1 and 99 (unless one
 * of R2/L1/R1 is held or sdv holds the camera) and sets the scale from R1 or R2. With the
 * sdv special work active its buttons replace the pads'. */
void x3_xglCameraTravelFocus(XglCamera *camera) {
    CameraTravel *travel = &camera->travel;
    unsigned short held;
    unsigned short pressed;

    held = x3_PadData[1].held | x3_PadData[camera->padPort].held;
    pressed = x3_PadData[1].pressed | x3_PadData[camera->padPort].pressed;
    if (x3_sdvSpecialBuf.active) {
        held = x3_sdvSpecialBuf.held;
        pressed = x3_sdvSpecialBuf.pressed;
    }
    if (!(held & CAMERA_FOCUS_BTN_SHIFTS) && gSdvCameraHold == 0) {
        if (travel->focus >= CAMERA_FOCUS_HELD_MIN) {
            if ((held & CAMERA_FOCUS_BTN_IN) && travel->focus < CAMERA_FOCUS_MAX) {
                travel->focus += CAMERA_FOCUS_MIN;
            }
            if ((held & CAMERA_FOCUS_BTN_OUT) && travel->focus > CAMERA_FOCUS_MIN) {
                travel->focus -= CAMERA_FOCUS_MIN;
            }
        } else {
            if ((pressed & CAMERA_FOCUS_BTN_IN) && travel->focus < CAMERA_FOCUS_MAX) {
                travel->focus += CAMERA_FOCUS_MIN;
            }
            if ((pressed & CAMERA_FOCUS_BTN_OUT) && travel->focus > CAMERA_FOCUS_MIN) {
                travel->focus -= CAMERA_FOCUS_MIN;
            }
        }
    }
    if (held & CAMERA_FOCUS_BTN_SCALE_UP) {
        travel->scale = CAMERA_SCALE_STEP;
    }
    if (held & CAMERA_FOCUS_BTN_SCALE_DOWN) {
        travel->scale = -CAMERA_SCALE_STEP;
    }
}

/* Cross (PS2 pad bit 0x40): the travel runs four times as fast. */
#define CAMERA_BTN_ORBIT 0x0040

/* From focus 10 on the angle delta keeps the factor of focus 9 (episode II's largest focus). */
#define CAMERA_TRAVEL_ANGLE_FOCUS_MAX 9.0f

void x3_xglVectorScaleXYZ(Vector4 *destination, const Vector4 *source, float scale);

/* Scales the travel scale and deltas by focus-dependent factors, x4 while cross is held. From focus 10 on the
 * angle delta keeps the factor of focus 9 and the place delta uses ten times the focus. */
void x3_xglCameraTravelScale(XglCamera *camera) {
    CameraTravel *travel = &camera->travel;
    unsigned short held;

    held = x3_PadData[1].held | x3_PadData[camera->padPort].held;
    if (x3_sdvSpecialBuf.active) {
        held = x3_sdvSpecialBuf.held;
    }
    if (held & CAMERA_BTN_ORBIT) {
        travel->scale = travel->scale * 4.0f;
        x3_xglVectorScaleXYZ(&travel->angle_delta, &travel->angle_delta, 4.0f);
        x3_xglVectorScaleXYZ(&travel->place_delta, &travel->place_delta, 4.0f);
        travel->fast_travel_frames = travel->fast_travel_frames + 1;
    } else {
        travel->fast_travel_frames = 0;
    }
    travel->scale = travel->scale * ((travel->focus - 5.0f) * 0.08f + 1.0f);
    if (travel->focus >= 10.0f) {
        x3_xglVectorScaleXYZ(&travel->angle_delta, &travel->angle_delta,
                             (CAMERA_TRAVEL_ANGLE_FOCUS_MAX - 5.0f) * 0.08f + 1.0f);
        x3_xglVectorScaleXYZ(&travel->place_delta, &travel->place_delta,
                             (travel->focus * 10.0f - 5.0f) * 0.24f + 1.0f + travel->fast_travel_frames * 0.01f);
    } else {
        x3_xglVectorScaleXYZ(&travel->place_delta, &travel->place_delta,
                             (travel->focus - 5.0f) * 0.24f + 1.0f + travel->fast_travel_frames * 0.01f);
        x3_xglVectorScaleXYZ(&travel->angle_delta, &travel->angle_delta, (travel->focus - 5.0f) * 0.08f + 1.0f);
    }
}

void x3_xglCameraTravelReset(XglCamera *camera);
void x3_xglCameraTravelFocus(XglCamera *camera);
void x3_xglCameraTravelScale(XglCamera *camera);
void x3_xglMatrixStackUnit(void);
void x3_xglMatrixStackRotY(float angle);
void x3_xglMatrixStackSave(Matrix4 matrix);

/* Pad update, free (manual) travel mode (camera state 2). */
void x3_xglCameraPadUpdateFree(XglCamera *camera) {
    CameraTravel *travel = &camera->travel;
    Matrix axes;
    short rightX = x3_PadData[camera->padPort].rightX;
    short leftX = x3_PadData[camera->padPort].leftX;
    short rightY = x3_PadData[camera->padPort].rightY;
    short leftY = x3_PadData[camera->padPort].leftY;
    unsigned char deadZone[4];
    unsigned short held;

    held = x3_PadData[camera->padPort].held | x3_PadData[1].held;
    deadZone[0] = x3_PadData[camera->padPort].axisDeadZone[0];
    deadZone[1] = x3_PadData[camera->padPort].axisDeadZone[1];
    deadZone[2] = x3_PadData[camera->padPort].axisDeadZone[2];
    deadZone[3] = x3_PadData[camera->padPort].axisDeadZone[3];
    if (x3_sdvSpecialBuf.active) {
        held = x3_sdvSpecialBuf.held;
        rightX = x3_sdvSpecialBuf.rightX;
        leftX = x3_sdvSpecialBuf.leftX;
        rightY = x3_sdvSpecialBuf.rightY;
        leftY = x3_sdvSpecialBuf.leftY;
        deadZone[0] = x3_PadData[0].axisDeadZone[0];
        deadZone[1] = x3_PadData[0].axisDeadZone[1];
        deadZone[2] = x3_PadData[0].axisDeadZone[2];
        deadZone[3] = x3_PadData[0].axisDeadZone[3];
    }
    /* The second pad takes over when its sticks are deflected more than the first pad's (or the override's). */
    if (((rightX < 0) ? -rightX : rightX) + ((leftX < 0) ? -leftX : leftX) + ((rightY < 0) ? -rightY : rightY) +
            ((leftY < 0) ? -leftY : leftY) <
        (((x3_PadData[1].rightX < 0) ? -x3_PadData[1].rightX : x3_PadData[1].rightX) +
         ((x3_PadData[1].leftX < 0) ? -x3_PadData[1].leftX : x3_PadData[1].leftX) +
         ((x3_PadData[1].rightY < 0) ? -x3_PadData[1].rightY : x3_PadData[1].rightY) +
         ((x3_PadData[1].leftY < 0) ? -x3_PadData[1].leftY : x3_PadData[1].leftY))) {
        rightX = x3_PadData[1].rightX;
        leftX = x3_PadData[1].leftX;
        rightY = x3_PadData[1].rightY;
        leftY = x3_PadData[1].leftY;
        deadZone[0] = x3_PadData[1].axisDeadZone[0];
        deadZone[1] = x3_PadData[1].axisDeadZone[1];
        deadZone[2] = x3_PadData[1].axisDeadZone[2];
        deadZone[3] = x3_PadData[1].axisDeadZone[3];
    }

    x3_xglCameraTravelReset(camera);
    x3_xglCameraTravelFocus(camera);
    if (rightY < 0) {
        travel->angle_delta.x = (rightY + deadZone[1]) * -0.00006981317f;
    }
    if (rightY > 0) {
        travel->angle_delta.x = (rightY - deadZone[1]) * -0.00006981317f;
    }
    if (rightX < 0) {
        travel->angle_delta.y = (rightX + deadZone[0]) * -0.00006981317f;
    }
    if (rightX > 0) {
        travel->angle_delta.y = (rightX - deadZone[0]) * -0.00006981317f;
    }
    if (held & 0x8000) {
        travel->angle_delta.z = 0.0022340214f;
    }
    if (held & 0x2000) {
        travel->angle_delta.z = -0.0022340214f;
    }
    if (leftX < 0) {
        travel->place_delta.x = (leftX + deadZone[2]) * 0.0002f;
    }
    if (leftX > 0) {
        travel->place_delta.x = (leftX - deadZone[2]) * 0.0002f;
    }
    if (held & 0x1) {
        travel->place_delta.y = -0.0064f;
    }
    if (held & 0x4) {
        travel->place_delta.y = 0.0064f;
    }
    if (leftY < 0) {
        travel->place_delta.z = (leftY + deadZone[3]) * 0.0002f;
    }
    if (leftY > 0) {
        travel->place_delta.z = (leftY - deadZone[3]) * 0.0002f;
    }

    x3_xglCameraTravelScale(camera);
    travel->fov_velocity = travel->fov_velocity * 0.8f + travel->scale;
    travel->fov = travel->fov + travel->fov_velocity;
    x3_xglVectorScaleXYZ(&travel->angle_velocity, &travel->angle_velocity, 0.8f);
    x3_xglVectorScaleXYZ(&travel->place_velocity, &travel->place_velocity, 0.8f);
    Vu0AddVectorXYZ(&travel->angle_velocity, &travel->angle_velocity, &travel->angle_delta);
    x3_xglMatrixStackUnit();
    x3_xglMatrixStackRotY(travel->rotation.y);
    x3_xglMatrixStackSave(axes.rows);
    x3_xglVectorScaleAddXYZ(&travel->place_velocity, &axes.vectors[0], &travel->place_velocity, travel->place_delta.x);
    travel->place_velocity.y = travel->place_velocity.y + travel->place_delta.y;
    x3_xglVectorScaleAddXYZ(&travel->place_velocity, &axes.vectors[2], &travel->place_velocity, travel->place_delta.z);
    Vu0AddVectorXYZ(&travel->rotation, &travel->rotation, &travel->angle_velocity);
    Vu0AddVectorXYZ(&travel->position, &travel->position, &travel->place_velocity);
}

float x3_xglSin(float angle);
float x3_xglCos(float angle);
float x3_xglPointLengthXZ(const Vector4 *first, const Vector4 *second);
void x3_xglVectorLength(float *destination, const Vector4 *source);

/* Pad button bits of PadRecord.held and pressed that the chase camera reads: L2 and L1 lower and raise the height,
 * START toggles lookAtLocked. */
#define CAMERA_BTN_DOWN 0x0001
#define CAMERA_BTN_UP 0x0004

#define CAMERA_BTN_LOCK 0x0800

#define STICK_SCALE 0.0002f /* stick units past the dead zone to camera units */
#define PAN_STEP 0.032f     /* height step per frame, as a fraction of the distance to the focus */
#define ABS(x) ((x) < 0 ? -(x) : (x))

/* Pad update, chase travel mode (camera state 3). */
void x3_xglCameraPadUpdateChase(XglCamera *camera) {
    CameraTravel *travel = &camera->travel;
    Vector4 lookDirection;
    Vector4 forward;
    float forwardLength; /* unused by the original after xglVectorLength */
    float distance;
    float pitchScale = 1.0f;
    short rightX = x3_PadData[camera->padPort].rightX;
    short leftX = x3_PadData[camera->padPort].leftX;
    short rightY = x3_PadData[camera->padPort].rightY;
    short leftY = x3_PadData[camera->padPort].leftY;
    unsigned char deadZone[4];
    unsigned short held;
    unsigned short pressed;
    float yaw;
    float angle;

    held = x3_PadData[camera->padPort].held | x3_PadData[1].held;
    pressed = x3_PadData[camera->padPort].pressed | x3_PadData[1].pressed;
    deadZone[0] = x3_PadData[camera->padPort].axisDeadZone[0];
    deadZone[1] = x3_PadData[camera->padPort].axisDeadZone[1];
    deadZone[2] = x3_PadData[camera->padPort].axisDeadZone[2];
    deadZone[3] = x3_PadData[camera->padPort].axisDeadZone[3];
    if (x3_sdvSpecialBuf.active) {
        held = x3_sdvSpecialBuf.held;
        pressed = x3_sdvSpecialBuf.pressed;
        rightX = x3_sdvSpecialBuf.rightX;
        leftX = x3_sdvSpecialBuf.leftX;
        rightY = x3_sdvSpecialBuf.rightY;
        leftY = x3_sdvSpecialBuf.leftY;
        deadZone[0] = x3_PadData[0].axisDeadZone[0];
        deadZone[1] = x3_PadData[0].axisDeadZone[1];
        deadZone[2] = x3_PadData[0].axisDeadZone[2];
        deadZone[3] = x3_PadData[0].axisDeadZone[3];
    }
    /* The second pad takes over when its sticks are deflected more than the first pad's (or the override's). */
    if (ABS(rightX) + ABS(leftX) + ABS(rightY) + ABS(leftY) <
        ABS(x3_PadData[1].rightX) + ABS(x3_PadData[1].leftX) + ABS(x3_PadData[1].rightY) + ABS(x3_PadData[1].leftY)) {
        rightX = x3_PadData[1].rightX;
        leftX = x3_PadData[1].leftX;
        rightY = x3_PadData[1].rightY;
        leftY = x3_PadData[1].leftY;
        deadZone[0] = x3_PadData[1].axisDeadZone[0];
        deadZone[1] = x3_PadData[1].axisDeadZone[1];
        deadZone[2] = x3_PadData[1].axisDeadZone[2];
        deadZone[3] = x3_PadData[1].axisDeadZone[3];
    }

    x3_xglCameraTravelReset(camera);
    x3_xglCameraTravelFocus(camera);
    Vu0SubVectorXYZ(&forward, &travel->chase_position, &travel->position);
    x3_xglVectorLength(&forwardLength, &forward);
    x3_xglVectorNormal(&forward, &forward);
    distance = x3_xglPointLengthXZ(&travel->chase_position, &travel->position);

    if (pressed & CAMERA_BTN_LOCK) {
        /* lookAtLocked is only toggled here; nothing in the camera code reads it. */
        if (camera->lookAtLocked) {
            camera->lookAtLocked = 0;
        } else {
            camera->lookAtLocked = 1;
        }
    }
    if ((held & CAMERA_FOCUS_BTN_OUT) || (held & CAMERA_BTN_ORBIT)) {
        if (held & CAMERA_BTN_DOWN) {
            travel->chase_position.y += distance * -PAN_STEP;
        }
        if (held & CAMERA_BTN_UP) {
            travel->chase_position.y += distance * PAN_STEP;
        }
    }
    if (!(held & CAMERA_BTN_ORBIT)) {
        if (held & CAMERA_BTN_DOWN) {
            travel->position.y += distance * -PAN_STEP;
        }
        if (held & CAMERA_BTN_UP) {
            travel->position.y += distance * PAN_STEP;
        }
    }
    if (leftX < 0) {
        travel->place_delta.x = (leftX + deadZone[2]) * STICK_SCALE;
    }
    if (leftX > 0) {
        travel->place_delta.x = (leftX - deadZone[2]) * STICK_SCALE;
    }
    if (travel->place_delta.x != 0.0f) {
        if ((held & CAMERA_FOCUS_BTN_OUT) && !(held & CAMERA_BTN_ORBIT)) {
            float halfPi;
            yaw = atan2f(forward.x, forward.z);
            halfPi = 1.57079601f;
            travel->position.x += x3_xglSin(yaw - halfPi) * travel->place_delta.x * distance;
            travel->position.z += x3_xglCos(yaw - halfPi) * travel->place_delta.x * distance;
            travel->chase_position.x += x3_xglSin(yaw - halfPi) * travel->place_delta.x * distance;
            travel->chase_position.z += x3_xglCos(yaw - halfPi) * travel->place_delta.x * distance;
        }
        if (!(held & CAMERA_BTN_ORBIT) && !(held & CAMERA_FOCUS_BTN_OUT)) {
            angle = atan2f(forward.x, forward.z);
            angle = angle + travel->place_delta.x;
            travel->position.x = travel->chase_position.x - x3_xglSin(angle) * distance;
            travel->position.z = travel->chase_position.z - x3_xglCos(angle) * distance;
        }
        if ((held & CAMERA_BTN_ORBIT) && !(held & CAMERA_FOCUS_BTN_OUT)) {
            angle = atan2f(forward.x, forward.z);
            angle = angle - travel->place_delta.x;
            travel->chase_position.x = travel->position.x + x3_xglSin(angle) * distance;
            travel->chase_position.z = travel->position.z + x3_xglCos(angle) * distance;
        }
    }
    if (leftY < 0) {
        travel->place_delta.z = (leftY + deadZone[3]) * STICK_SCALE;
    }
    if (leftY > 0) {
        travel->place_delta.z = (leftY - deadZone[3]) * STICK_SCALE;
    }
    if ((held & CAMERA_FOCUS_BTN_OUT) || (held & CAMERA_BTN_ORBIT)) {
        travel->chase_position.x -= forward.x * travel->place_delta.z * distance * pitchScale;
        travel->chase_position.y -= forward.y * travel->place_delta.z * distance * pitchScale;
        travel->chase_position.z -= forward.z * travel->place_delta.z * distance * pitchScale;
    }
    if (!(held & CAMERA_BTN_ORBIT)) {
        travel->position.x -= forward.x * travel->place_delta.z * distance * pitchScale;
        travel->position.y -= forward.y * travel->place_delta.z * distance * pitchScale;
        travel->position.z -= forward.z * travel->place_delta.z * distance * pitchScale;
    }

    Vu0SubVectorXYZ(&lookDirection, &travel->chase_position, &travel->position);
    x3_xglVectorNormal(&lookDirection, &lookDirection);
    lookDirection.z = -lookDirection.z;
    travel->rotation.y = atan2f(lookDirection.x, lookDirection.z);
    travel->rotation.x = atan2f(lookDirection.y, lookDirection.x * x3_xglSin(travel->rotation.y) +
                                                     lookDirection.z * x3_xglCos(travel->rotation.y));
    travel->rotation.y = -travel->rotation.y;
}

/* Sets the camera pad port; ports 2 and above fall back to port 1. */
void x3_xglCameraSetPadPort(XglCamera *camera, s32 port) {
    camera->padPort = port;
    if (port >= 2) {
        camera->padPort = 1;
    }
}

/* Camera pad step: takes the held and pressed buttons of pads 1 and of the camera's port (or the special buffer when it
 * is active) and runs the update of the camera state: free or chase pad update, or the default travel init on the 0x10
 * press. */
void x3_xglCameraPadUpdate(XglCamera *camera) {
    unsigned short held;
    unsigned short pressed;

    held = x3_PadData[1].held | x3_PadData[camera->padPort].held;
    pressed = x3_PadData[1].pressed | x3_PadData[camera->padPort].pressed;
    if (x3_sdvSpecialBuf.active) {
        held = x3_sdvSpecialBuf.held;
        pressed = x3_sdvSpecialBuf.pressed;
    }
    switch (camera->cameraState) {
    case 0: return;
    case 1: break;
    case 2:
        if (held & 0x100) {
            if (pressed & 0x10) {
                x3_xglCameraTravelDefaultInit(camera);
            }
        } else {
            x3_xglCameraPadUpdateFree(camera);
        }
        break;
    case 3:
        if (held & 0x100) {
            if (pressed & 0x10) {
                x3_xglCameraTravelDefaultInit(camera);
            }
        } else {
            x3_xglCameraPadUpdateChase(camera);
        }
        break;
    case 4: break;
    default: break;
    }
    x3_sdvInitSpecialWork();
}

void x3_xglVectorScale(Vector4 *scaledVector, const Vector4 *vector, float scale);

/* The GS primitive coordinate range (12.4 fixed point) and its centre. */
#define CAMERA_GS_COORD_SIZE 4096.0f
#define CAMERA_GS_COORD_CENTER 2048.0f
/* The horizontal projection scale. XS2 computes (135 / 11) / (54 / (MAGH + 1)) from DISPLAY1; XS3 keeps the
 * value for MAGH 4. */
#define CAMERA_PROJECTION_SCALE (25.0f / 22.0f)

/* The depth range of the camera screen as floats: its minimum and its extent. */
typedef struct CameraDepthRange {
    float minimum;
    float extent;
} CameraDepthRange;

const unsigned char x3_gXglCameraZeroRecord28[28] = {0};

const AlignedVector4 x3_gDefaultSpringOffset = {0.0f, 0.0f, 0.0f, 1.0f};

/* PORT: the free camera's switch "no cut scene bars". A window across the whole width but not the whole height (the
 * band of a cut scene) is widened to the whole picture while the switch is on, and its band is kept: the projection
 * keeps the band's centre, so the scene camera frames as before and the picture shows more above and below. The
 * band comes back when the switch goes off. A window the game sets drops the kept band. */
static XglCamera *sBarsCamera;
static float sBarsTop, sBarsBottom;

static void cameraBarsWindow(XglCamera *camera) {
    Vector4 *window = &camera->screen.window.vector;
    const float height = (float)x3_gRenderStateBlock.frame_height;

    if (x3_freecam_hide_bars()) {
        if (sBarsCamera != camera && window->x <= 0.0f && window->z >= (float)ZR_GAME_WIDTH &&
            (window->y > 0.0f || window->w < height) && window->w > window->y) {
            sBarsCamera = camera;
            sBarsTop = window->y;
            sBarsBottom = window->w;
            window->y = 0.0f;
            window->w = height;
        }
    } else if (sBarsCamera == camera) {
        window->y = sBarsTop;
        window->w = sBarsBottom;
        sBarsCamera = 0;
    }
}

/* Derives the screen offset and scale, the clip range and the projection from the window, resolution and
 * port effect of the camera screen. */
void x3_xglCameraViewScreen(XglCamera *camera, const Vector4 *cameraShift) {
    XglCameraScreen *screen = &camera->screen;
    float scale;
    CameraDepthRange depth;
    Vector4 scaled;
    float offsetX;
    float offsetY;

    offsetX = (screen->window.vector.z + screen->window.vector.x) * 0.5f - screen->resolution.vector.x * 0.5f;
    cameraBarsWindow(camera);
    offsetY = (screen->window.vector.w + screen->window.vector.y) * 0.5f - screen->resolution.vector.y * 0.5f;
    if (sBarsCamera == camera)
        offsetY = (sBarsBottom + sBarsTop) * 0.5f - screen->resolution.vector.y * 0.5f;
    scale = CAMERA_PROJECTION_SCALE;
    depth.minimum = (float)screen->depthMin;
    depth.extent = (float)(screen->depthMax - screen->depthMin);
    if (screen->resolution.vector.z > screen->resolution.vector.w) {
        /* PORT: the clip volume reaches as far past the picture's edges as on the original's 512 pixels, by
         * the same factor across and down: on a wider picture the drawing space's 4096 pixels would bring
         * the edges of the volume nearer than the original's, and triangles that it drew, the ground near
         * the camera, would be left out. */
        const float width =
            screen->resolution.vector.z > (float)ZR_GAME_WIDTH ? (float)ZR_GAME_WIDTH : screen->resolution.vector.z;

        x3_xglVectorScale(
            &scaled, &screen->resolution.vector,
            zgs_console_div((CAMERA_GS_COORD_SIZE - __builtin_fabsf(2.0f * offsetX)), width));
    } else {
        x3_xglVectorScale(
            &scaled, &screen->resolution.vector,
            zgs_console_div((CAMERA_GS_COORD_SIZE - __builtin_fabsf(2.0f * offsetY)), screen->resolution.vector.w));
    }
    screen->clipRange.vector.z = screen->projection.x * (zgs_console_div(scaled.z, screen->resolution.vector.z));
    screen->clipRange.vector.w = screen->projection.y * (zgs_console_div(scaled.w, screen->resolution.vector.w));
    QuadwordCopy(&screen->projection, &screen->resolution);
    screen->projection.x = screen->projection.x * scale;
    screen->projection.z = screen->projection.z * scale;
    screen->screenOffset.x = offsetX + CAMERA_GS_COORD_CENTER;
    screen->screenOffset.y = offsetY + CAMERA_GS_COORD_CENTER;
    screen->screenOffset.z = depth.minimum + depth.extent * 0.5f;
    screen->screenOffset.w = (1.0f - screen->portEffect.z) * 255.0f;
    screen->screenScale.x = (scaled.x * screen->portEffect.x) * 0.5f;
    screen->screenScale.y = -((scaled.y * screen->portEffect.y) * 0.5f);
    screen->screenScale.z = -(depth.extent * 0.5f);
    screen->screenScale.w = (screen->portEffect.z * screen->portEffect.w) * 255.0f;
}

void x3_xglVectorMulMat(Vector4 *transformedVector, Matrix4 matrix, const Vector4 *vector);
void x3_xglPlaneParameter(Vector4 *plane, const Vector4 *a, const Vector4 *b, const Vector4 *c);
void x3_xglMatrixStackMul(Matrix4 matrix);
void x3_xglMatrixStackInverse(void);
void x3_xglMatrixStackTrans(const Vector4 *vector);
void x3_xglMatrixStackRotX(float angle);
void x3_xglMatrixStackRotZ(float angle);
void x3_xglMatrixStackFrustum(float left, float right, float bottom, float top, float nearPlane, float farPlane);
extern signed char x3_aaiVertexIndex[6][3];

/* Builds the frustum corners and the view/inverse transforms from the screen and travel state, then saves them into
 * the camera. */
void x3_xglCameraViewTravel(XglCamera *camera, Vector4 *cameraShift) {
    XglCameraScreen *screen = &camera->screen;
    CameraTravel *travel = &camera->travel;
    AlignedVector4 scale;
    AlignedVector4 aspect;
    AlignedVector4 position;

    scale.x = tanf(travel->fov * 0.5f);
    scale.y = scale.x;
    scale.z = scale.x * (zgs_console_div(screen->clipRange.vector.w, screen->projection.y));
    scale.w = scale.z;
    aspect.x = zgs_console_div(screen->projection.x, screen->projection.y);
    aspect.y = aspect.x;
    aspect.z = zgs_console_div(screen->clipRange.vector.z, screen->clipRange.vector.w);
    aspect.w = aspect.z;
    travel->frustum.corner[3].x = screen->clipRange.vector.x;
    travel->frustum.corner[3].y = screen->clipRange.vector.y;
    travel->frustum.corner[3].z = travel->frustum.corner[3].x;
    travel->frustum.corner[3].w = travel->frustum.corner[3].y;
    Vu0MulVector(&travel->frustum.corner[3], &travel->frustum.corner[3], &scale);
    x3_xglVectorScale(&travel->frustum.corner[2], &travel->frustum.corner[3], -1.0f);
    Vu0MulVector(&travel->frustum.corner[1], &travel->frustum.corner[3], &aspect);
    x3_xglVectorScale(&travel->frustum.corner[0], &travel->frustum.corner[1], -1.0f);
    x3_xglMatrixStackUnit();
    Vu0SubVectorXYZ(&position, &travel->position, cameraShift);
    x3_xglMatrixStackTrans(&position);
    x3_xglMatrixStackRotY(travel->rotation.y);
    x3_xglMatrixStackRotX(travel->rotation.x);
    x3_xglMatrixStackRotZ(travel->rotation.z);
    x3_xglMatrixStackSave(travel->transform.rows);
    x3_xglMatrixStackInverse();
    x3_xglMatrixStackSave(travel->inverseTransform);
}

/* Copies the travel frustum into the camera volume, saves the view matrix and builds the volume vertices,
 * planes and plane sets. */
void x3_xglCameraViewVolume(XglCamera *camera, Vector4 *cameraShift) {
    XglCameraScreen *screen;
    CameraTravel *travel;
    CameraVolume *volume;
    AlignedVector4 corner;
    int x;
    int verticalRow;
    int y;
    int i;
    int j;
    int k;

    screen = &camera->screen;
    travel = &camera->travel;
    for (i = 0; i <= 0; i++) {
        volume = &camera->volume[i];
        QuadwordCopyMatrix(volume->frustum, travel->frustum.matrix);
        x3_xglMatrixStackUnit();
        x3_xglMatrixStackFrustum(volume->frustum[0][2], volume->frustum[1][2], volume->frustum[2][2],
                                 volume->frustum[3][2], screen->clipRange.vector.x, screen->clipRange.vector.y);
        x3_xglMatrixStackMul(travel->inverseTransform);
        x3_xglMatrixStackSave(volume->viewMatrix);
        for (j = 0; j < 2; j++) {
            for (k = 0; k < 8; k++) {
                x = k & 1;
                verticalRow = ((k & 2) >> 1) | 2;
                y = ((k & 4) >> 2) | ((j & 1) << 1);
                corner.x = volume->frustum[x][y];
                corner.y = volume->frustum[verticalRow][y];
                corner.z = -screen->clipRange.component[y & 1];
                corner.w = 1.0f;
                x3_xglVectorMulMat(&volume->vertex[j * 8 + k].vector, travel->transform.rows, &corner);
            }
            for (k = 0; k < 6; k++) {
                x3_xglPlaneParameter(&(volume->plane + j * 6)[k].vector,
                                     &(volume->vertex + j * 8)[x3_aaiVertexIndex[k][0]].vector,
                                     &(volume->vertex + j * 8)[x3_aaiVertexIndex[k][1]].vector,
                                     &(volume->vertex + j * 8)[x3_aaiVertexIndex[k][2]].vector);
            }
        }
        for (j = 0; j < 4; j++) {
            for (k = 0; k < 3; k++) {
                volume->planeSet[0][j][k] = volume->plane[k].component[j];
                volume->planeSet[1][j][k] = volume->plane[k + 3].component[j];
                volume->planeSet[2][j][k] = volume->plane[k + 6].component[j];
                volume->planeSet[3][j][k] = volume->plane[k + 9].component[j];
            }
        }
    }
}

void x3_xglCameraResetState(XglCamera *camera);
/* Fills the CameraTravel block at camera+0x90 with the default travel view. */
void x3_xglCameraTravelDefaultInit(XglCamera *camera);
void x3_xglCameraScreenInit(XglCamera *camera);
void x3_xglCameraViewTravel(XglCamera *camera, Vector4 *cameraShift);
void x3_xglCameraViewVolume(XglCamera *camera, Vector4 *cameraShift);

/* Initializes a camera: resets its state, its screen and its default travel block, then sets the default scale to 1. */
void x3_xglCameraInit(XglCamera *camera) {
    x3_xglCameraResetState(camera);
    x3_xglCameraScreenInit(camera);
    x3_xglCameraTravelDefaultInit(camera);
    camera->defaultScale = 1.0f;
}

/* Camera step without a shift: views the screen, the travel and the volume. */
void x3_xglCameraMove(XglCamera *camera) {
    Vector4 cameraShift;

    cameraShift = (Vector4){0, 0, 0, 0};
    x3_xglCameraViewScreen(camera, &cameraShift);
    x3_xglCameraViewTravel(camera, &cameraShift);
    x3_xglCameraViewVolume(camera, &cameraShift);
    /* PORT: the pose of the view, for the pictures between two logic frames. */
    x3_xglStudioCameraMoved(camera);
}

/* Camera step with the shift vector: views the screen, the travel and the volume with it. */
void x3_xglCameraMoveOffset(XglCamera *camera, Vector4 *cameraShift) {
    x3_xglCameraViewScreen(camera, cameraShift);
    x3_xglCameraViewTravel(camera, cameraShift);
    x3_xglCameraViewVolume(camera, cameraShift);
    x3_xglStudioCameraMoved(camera);
}

/* Sets the camera window to the rectangle (left, top) - (right, bottom): corners sorted, then clamped to the frame. */
void x3_xglCameraSetWindow(XglCamera *camera, int left, int top, int right, int bottom) {
    int swapCoordinate;
    XglCameraScreen *screen;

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
    if (left < 0) {
        left = 0;
    }
    if (right < 0) {
        right = 0;
    }
    if (top < 0) {
        top = 0;
    }
    if (bottom < 0) {
        bottom = 0;
    }
    if (left >= x3_gRenderStateBlock.frame_width) {
        left = x3_gRenderStateBlock.frame_width;
    }
    if (right >= x3_gRenderStateBlock.frame_width) {
        right = x3_gRenderStateBlock.frame_width;
    }
    if (top >= x3_gRenderStateBlock.frame_height) {
        top = x3_gRenderStateBlock.frame_height;
    }
    if (bottom >= x3_gRenderStateBlock.frame_height) {
        bottom = x3_gRenderStateBlock.frame_height;
    }
    /* PORT: a window over the whole original picture covers the whole wider picture. */
    if (left == 0 && right == ZR_GAME_WIDTH && x3_gRenderStateBlock.frame_width > ZR_GAME_WIDTH) {
        right = x3_gRenderStateBlock.frame_width;
    }
    screen->window.vector.x = left;
    screen->window.vector.y = top;
    screen->window.vector.z = right;
    screen->window.vector.w = bottom;
    if (sBarsCamera == camera)
        sBarsCamera = 0;
}

/* Sets the clip range to its defaults: near 0.08 in x and far 12000 in y. */
void x3_xglCameraResetClipRange(XglCamera *camera) {
    f32 nearClip;
    f32 farClip;

    nearClip = 0.08f;
    farClip = 12000.0f;
    camera->screen.clipRange.vector.y = farClip;
    camera->screen.clipRange.vector.x = nearClip;
}

AlignedVector4 x3_gCameraDefaultClipRange = {0.08f, 14000.0f, 0.0f, 0.0f};
AlignedVector4 x3_gCameraDefaultPortEffect = {1.0f, 1.0f, 1.0f, 100.0f};
AlignedVector4 x3_gCameraDefaultRotation = {0.0f, 0.0f, 0.0f, 1.0f};
AlignedVector4 x3_gCameraDefaultAngleVelocity = {0.0f, 0.0f, 0.0f, 1.0f};
AlignedVector4 x3_gCameraDefaultAngleDelta = {0.0f, 0.0f, 0.0f, 1.0f};
AlignedVector4 x3_gCameraDefaultPosition = {0.0f, 1.0f, 4.0f, 1.0f};
AlignedVector4 x3_gCameraDefaultPlaceVelocity = {0.0f, 0.0f, 0.0f, 1.0f};
AlignedVector4 x3_gCameraDefaultPlaceDelta = {0.0f, 0.0f, 0.0f, 1.0f};
AlignedVector4 x3_gCameraDefaultChaseReference = {0.0f, 1.0f, 0.0f, 1.0f};
AlignedVector4 x3_gCameraDefaultChasePosition = {0.0f, 1.0f, 0.0f, 1.0f};
AlignedVector4 x3_gCameraResetAngleDelta = {0.0f, 0.0f, 0.0f, 1.0f};
AlignedVector4 x3_gCameraResetPlaceDelta = {0.0f, 0.0f, 0.0f, 1.0f};
signed char x3_aaiVertexIndex[6][3] = {{0, 2, 4}, {1, 0, 5}, {0, 1, 2}, {3, 1, 7}, {2, 3, 6}, {4, 6, 5}};

CameraPadOverride x3_sdvSpecialBuf;

/*
 * The picture's width changed from before to now (a wider picture than 4:3). A camera whose
 * screen had the old width takes the new one: a window over the whole picture covers the new one,
 * and a smaller window keeps its place about the picture's middle. The projection and, for active
 * cameras, the screen/travel/volume matrices are updated immediately so non-tick interpolated
 * frames stay centered without waiting for the next logic move.
 */
void x3_xglCameraPictureWidth(XglCamera *camera, int before, int now) {
    XglCameraScreen *screen = &camera->screen;
    const float shift = (float)(now - before) * 0.5f;

    if (screen->resolution.vector.x != (float)before) {
        return;
    }
    screen->resolution.vector.x = screen->resolution.vector.z = (float)now;
    screen->projection.x = screen->projection.z = (float)now * CAMERA_PROJECTION_SCALE;
    if (screen->projection.y == 0.0f) {
        screen->projection.y = screen->resolution.vector.y;
        screen->projection.w = screen->resolution.vector.w;
    }
    if (screen->window.vector.x == 0.0f && screen->window.vector.z == (float)before) {
        screen->window.vector.z = (float)now;
    } else {
        screen->window.vector.x += shift;
        screen->window.vector.z += shift;
    }
    if (camera->active != 0) {
        XglMatrixStack saved;
        Vector4 cameraShift = {0, 0, 0, 0};

        memcpy(&saved, &x3_xglMatrixStack, sizeof(saved));
        x3_xglCameraViewScreen(camera, &cameraShift);
        x3_xglCameraViewTravel(camera, &cameraShift);
        x3_xglCameraViewVolume(camera, &cameraShift);
        memcpy(&x3_xglMatrixStack, &saved, sizeof(saved));
    }
}

/* The camera as the scene renderer's views take it: view and projection apart. */
void x3_xglCameraViewRecord(const XglCamera *camera, ZrViewCamera *out) {
    const XglCameraScreen *screen = &camera->screen;
    float guard;
    int i;

    memcpy(out->view, camera->travel.inverseTransform, sizeof(out->view));
    for (i = 0; i < 3; i++)
        out->position[i] = camera->travel.transform.rows[3][i];
    out->position[3] = 1.0f;
    out->tan_half_fov = tanf(camera->travel.fov * 0.5f);
    out->aspect = screen->projection.y != 0.0f ? zgs_console_div(screen->projection.x, screen->projection.y) : 0.0f;
    guard = screen->projection.y != 0.0f ? zgs_console_div(screen->clipRange.component[3], screen->projection.y) : 0.0f;
    out->guard = guard;
    out->guard_x = 0.0f;
    out->near_z = screen->clipRange.component[0];
    out->far_z = screen->clipRange.component[1];
    out->flags = 0;
    if (guard > 0.0f && guard < 1e6f && out->aspect > 0.0f && out->tan_half_fov > 0.0f)
        out->flags |= ZR_VIEW_CAMERA_VALID;
}

/* The camera's part of a scene view: its record with the given id and the game's count of
 * camera cuts, and the scale and offset of its screen. */
void x3_xglCameraViewParams(const XglCamera *camera, unsigned int id, ZrViewParams *view) {
    int lane;

    x3_xglCameraViewRecord(camera, &view->camera);
    view->camera.id = id;
    view->camera.cut = x3_frame_camera_cuts();
    view->camera.jump_distance = 1.0f;
    for (lane = 0; lane < 3; lane++) {
        view->screen_scale[lane] = (&camera->screen.screenScale.x)[lane];
        view->screen_offset[lane] = (&camera->screen.screenOffset.x)[lane];
    }
    /* The vertex program multiplies S, T and Q by tan(20 degrees) / tan(fov / 2) below a field
     * of view of 40 degrees, so that a zoomed view takes larger mipmap levels. */
    view->texture_q_scale =
        camera->travel.fov < 0.69813174f ? zgs_console_div(tanf(0.34906587f), tanf(camera->travel.fov * 0.5f)) : 1.0f;
}
