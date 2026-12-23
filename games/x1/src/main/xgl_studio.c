#include "common.h"
#include "main/xgl_thread.h"
#include "shared.h"
#include "main/xgl_studio.h"
#include "xgl_studio.h"
#include "main/Undulate.h"
#include "main/xgl_camera.h"
#include "x1_freecam.h"

/*
 * Inside a drawing scope of the port's free camera (x1_freecam.h) the getters return its debug
 * copy in place of studio 0's active camera. Outside one, and always with the free camera off,
 * they return the studio's own cameras.
 *
 * Each studio holds a light and eight cameras.  In a StudioCamera (include/shared.h)
 * +0 is the active flag and +4 the state; xglStudioMainCameraInit sets both to 1.
 * src/main/game.c also reads the state field.
 */
typedef struct Studio {
    StudioLight light;
    StudioCamera cameras[8];
} Studio;

extern void x1_xglStudioGetCamera(StudioCamera **camera_out, int camera_index);
extern StudioLight *x1_xglStudioGetLight2(void);
extern StudioCamera *x1_xglStudioGetActiveCamera(void);
extern void x1_xglCameraTravelProc(StudioCamera *camera);
extern void x1_xglLightInit(StudioLight *light);
static Studio asStudioSource[4];

static Studio *pCurrentStudio;

void x1_xglStudioChange(int studio_index) {
    pCurrentStudio = &asStudioSource[studio_index];
}

void x1_xglStudioGetLight(StudioLight **light_out) {
    *light_out = &pCurrentStudio->light;
}

void x1_xglStudioGetCamera(StudioCamera **camera_out, int camera_index) {
    *camera_out = x1_freecam_swap(&pCurrentStudio->cameras[camera_index]);
}

/* Returns the first active camera of the current studio, or 0 when none is active. */
StudioCamera *x1_xglStudioGetActiveCamera(void) {
    int camera_index = 0;
    StudioCamera *camera;

    if (pCurrentStudio == 0)
        return 0;
    for (;;) {
        camera = x1_xglStudioGetCamera2(camera_index);
        camera_index++;
        if (camera->active != 0)
            return x1_freecam_swap(camera);
        if (camera_index >= 8)
            return 0;
    }
}

/* Returns the first active camera of studio `studio_index`, or 0 when none is active. */
StudioCamera *x1_xglStudioSelectGetActiveCamera(int studio_index) {
    int camera_index;
    StudioCamera *camera;

    for (camera_index = 0; camera_index < 8; camera_index++) {
        camera = &asStudioSource[studio_index].cameras[camera_index];
        if (camera->active != 0)
            return x1_freecam_swap(camera);
    }
    return 0;
}

/* The id of the active camera of a studio for the renderer's camera record: 1 + the studio * 8
 * + the camera's slot, 0 without an active camera. It names the game's camera: the port's free
 * camera, which draws in its place, keeps its id. */
unsigned int x1_xglStudioActiveCameraId(int studio_index) {
    int camera_index;

    if (studio_index < 0 || studio_index >= 4)
        return 0;
    for (camera_index = 0; camera_index < 8; camera_index++) {
        if (asStudioSource[studio_index].cameras[camera_index].active != 0)
            return 1u + (unsigned int)studio_index * 8u + (unsigned int)camera_index;
    }
    return 0;
}

/* The id of a studio camera for the renderer's camera record, as x1_xglStudioActiveCameraId
 * gives it, whether the camera is active or not: 0 for a camera that is not a studio's. The free
 * camera's copy has the id of the game camera it draws in place of. */
unsigned int x1_xglStudioCameraId(const StudioCamera *camera) {
    const StudioCamera *game = x1_freecam_game_camera((StudioCamera *)camera);
    int studio_index;
    int camera_index;

    for (studio_index = 0; studio_index < 4; studio_index++) {
        for (camera_index = 0; camera_index < 8; camera_index++) {
            if (&asStudioSource[studio_index].cameras[camera_index] == game)
                return 1u + (unsigned int)studio_index * 8u + (unsigned int)camera_index;
        }
    }
    return 0;
}

/* Moves the active camera of each of the four studios. */
void x1_xglStudioFlushActiveCamera(void) {
    int studio_index;
    StudioCamera *camera;

    for (studio_index = 0; studio_index < 4; studio_index++) {
        camera = x1_xglStudioSelectGetActiveCamera(studio_index);
        if (camera != 0)
            x1_xglCameraMove(camera);
    }
}

StudioLight *x1_xglStudioGetLight2(void) {
    return &pCurrentStudio->light;
}

StudioCamera *x1_xglStudioGetCamera2(int camera_index) {
    return x1_freecam_swap(&pCurrentStudio->cameras[camera_index]);
}

/* Activates camera 0 of every studio and selects studio 0. */
void x1_xglStudioMainCameraInit(void) {
    int studio_index;
    StudioCamera *camera;

    for (studio_index = 0; studio_index < 4; studio_index++) {
        x1_xglStudioChange(studio_index);
        camera = x1_xglStudioGetCamera2(0);
        camera->state = camera->active = 1;
    }
    x1_xglStudioChange(0);
}

/* Selects studio 0 and returns its camera 0. */
StudioCamera *x1_xglStudioMainCameraMove(void) {
    x1_xglStudioChange(0);
    return x1_xglStudioGetCamera2(0);
}

/* Initializes the light and all cameras of every studio, then selects studio 0. */
void x1_xglStudioInit(void) {
    int studio_index;
    int camera_index;
    StudioCamera *camera;

    x1_StudioEntrySkip = 0;
    for (studio_index = 0; studio_index < 4; studio_index++) {
        x1_xglStudioChange(studio_index);
        x1_xglLightInit(x1_xglStudioGetLight2());
        for (camera_index = 0; camera_index < 8; camera_index++) {
            camera = x1_xglStudioGetCamera2(camera_index);
            x1_xglCameraInit(camera);
        }
    }
    x1_xglStudioChange(0);
}

/* The picture's width changed from before to now: every camera of every studio takes it. */
void x1_xglStudioPictureWidth(int before, int now) {
    int studio_index;
    int camera_index;

    for (studio_index = 0; studio_index < 4; studio_index++) {
        for (camera_index = 0; camera_index < 8; camera_index++) {
            StudioCamera *camera = &asStudioSource[studio_index].cameras[camera_index];

            x1_xglCameraPictureWidth(camera, before, now);
            x1_xglCameraSyncPictureWidth(camera);
        }
    }
}

/* Runs the travel and move step for every active camera of every studio, then selects studio 0. */
void x1_xglStudioMove(void) {
    int studio_index;
    int camera_index;
    StudioCamera *camera;

    for (studio_index = 0; studio_index < 4; studio_index++) {
        x1_xglStudioChange(studio_index);
        for (camera_index = 0; camera_index < 8; camera_index++) {
            camera = x1_xglStudioGetCamera2(camera_index);
            if (camera->active == 1) {
                x1_xglCameraTravelProc(camera);
                x1_xglCameraMove(camera);
            }
        }
    }
    x1_xglStudioChange(0);
}

/* Task entry: initializes the studios, then moves the cameras each frame unless StudioEntrySkip is set. */
void x1_xglStudioEntry(void *argument) {
    x1_xglYield();
    x1_xglStudioInit();
    x1_xglStudioMainCameraInit();
    for (;;) {
        if (x1_StudioEntrySkip == 0) {
            if (x1_xglStepRoundTick()) {
                const float frame_dt = x1_StepFrameDt;
                const int draw_tick = x1_StepDrawTick;

                /* Studio entry runs once per logic frame before the control thread updates the
                 * frame globals for this round: advance travel cameras by one whole logic frame. */
                x1_StepFrameDt = 1.0f;
                x1_StepDrawTick = 1;
                x1_xglStudioMainCameraMove();
                x1_xglStudioMove();
                x1_StepFrameDt = frame_dt;
                x1_StepDrawTick = draw_tick;
            } else {
                /* On non-tick sub-frames, skip travel integration but keep active camera
                 * screen/view matrices synchronized with any draw-run window or transform updates. */
                x1_xglStudioFlushActiveCamera();
            }
        }
        x1_xglYield();
    }
}
