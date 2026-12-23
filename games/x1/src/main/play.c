#include "common.h"
#include "main/play.h"
#include "main/xgl_thread.h"
#include "play.h"
#include "main/jni.h"
#include "x1_frame.h"
#include "x1_script_mem.h"
#include "main/fcv2.h"

#define PLAY_CAMERA_COUNT 8
#define PLAY_CAMERA_MODE_DEFAULT 0x10
#define PLAY_SIGNAL_FINISHED 0xFF
#define PLAY_DEFAULT_END_TIME 3.3333335f
#define PLAY_FAST_STEP_MULTIPLIER 10.0f
#define PLAY_STICK_THRESHOLD 40.0f

const char x1_playFrameFormat[24] = "FRAME %6d (%6d, %6d)\n";

/*
 * The playback controller. It was a static record of the original. PlayControl.create hands
 * it to scripts as an object, so the port keeps it in the game's range: it is made on the
 * first use and again, zeroed, after the script memory was closed.
 */
static Play *playControl;

/* The controller, or null when the game's range is full. */
Play *x1_PLAY_getCurrent(void) {
    if (playControl == 0 || !x1_script_ptr_ok(playControl, sizeof(Play))) {
        playControl = x1_script_record_alloc(sizeof(Play), "x1 play control");
    }
    return playControl;
}

/* Resets `play` to its defaults: no camera, the default end time and frame step, and empty observers. */
void x1_PLAY_setupDefault(Play *play) {
    int i;

    play->cameraIndex = -1;
    play->endTime = PLAY_DEFAULT_END_TIME;
    play->frameStep = PLAY_SECONDS_PER_FRAME;
    play->signal = 0;
    play->startTime = 0.0f;
    play->currentTime = 0.0f;
    play->flags = 0;
    play->source = 0;

    for (i = 0; i < PLAY_OBSERVER_COUNT; i++) {
        play->observers[i].argument = 0;
        play->observers[i].method = 0;
    }
}

/*
 * Prepares the play for a run. With a camera selected, every studio camera is
 * deactivated except the selected one, whose mode is set. With a source, the
 * start and end times are taken from its first and last frames.
 */
void x1_PLAY_setup(Play *play) {
    StudioCamera *studio_camera;
    TCamera *camera;
    float end_time;
    float start_time;
    int camera_index;

    if (play->cameraIndex >= 0) {
        for (camera_index = 0; camera_index < PLAY_CAMERA_COUNT; camera_index++) {
            x1_xglStudioGetCamera(&studio_camera, camera_index);
            studio_camera->active = 0;
        }

        x1_xglStudioGetCamera(&studio_camera, play->cameraIndex);
        studio_camera->active = 1;

        camera = x1_TCAMERA_get(play->cameraIndex);
        camera->mode[0] = PLAY_CAMERA_MODE_DEFAULT;
        camera->mode[1] = PLAY_CAMERA_MODE_DEFAULT;
        camera->mode[2] = PLAY_CAMERA_MODE_DEFAULT;
    }

    play->signal = 0;
    if (play->source != 0) {
        start_time = (float)play->source->startFrame * PLAY_SECONDS_PER_FRAME;
        end_time = (float)play->source->endFrame * PLAY_SECONDS_PER_FRAME;
        play->endTime = end_time;
        play->startTime = start_time;
        play->currentTime = start_time;
    }
}

void x1_PLAY_setTimeChart(Play *play, void *timeChart) {
    play->timeChart = timeChart;
}

/*
 * Stores an observer (argument, method, key index and chart index) in the first
 * free observer slot. Does nothing when every slot is in use.
 */
void x1_PLAY_setObserver(Play *play, int chart_index, int key_index, SceneObject argument, JavaMethod *method) {
    PlayObserver *observer;
    int i;

    observer = 0;
    for (i = 0; i < PLAY_OBSERVER_COUNT; i++) {
        if (play->observers[i].argument == 0) {
            observer = &play->observers[i];
            break;
        }
    }

    if (observer != 0) {
        observer->argument = argument;
        observer->method = method;
        observer->keyIndex = key_index;
        observer->chartIndex = chart_index;
    }
}

/* Empty. */
void x1_PLAY_loadCamera(void) {}

/*
 * The camera of the play between logic frames. On the tick of a logic frame the camera samples
 * its source at the play's time before the time advances, and the picture at the end of that
 * logic frame shows that sample. Inside the logic frame the sampled time therefore moves from the
 * time sampled on the tick before (from) to the play's time (to), in proportion to the part of the
 * logic frame that has passed. A time that wraps, is scrubbed back or starts over jumps as
 * in the original. A frame of the original rate samples at the play's time itself.
 */
#define PLAY_CAMERA_CUT_DISTANCE 2.0f
#define PLAY_CAMERA_CUT_TURN 0.5f
#define PLAY_CAMERA_CUT_FOV 0.1f
#define PLAY_CAMERA_CUT_RATIO 3.0f
#define PLAY_CAMERA_SNAP_DISTANCE 0.25f
#define PLAY_CAMERA_SNAP_REST_DISTANCE 0.05f
#define PLAY_CAMERA_SNAP_TURN 0.07f
#define PLAY_CAMERA_SNAP_REST_TURN 0.02f
#define PLAY_CAMERA_SNAP_FOV 0.04f
#define PLAY_CAMERA_SNAP_REST_FOV 0.005f
#define PLAY_CAMERA_SNAP_RATIO 10.0f

static struct {
    const Play *play;          /* the play sampled on the tick before, 0 for none */
    const PlaySource *source;  /* the camera source sampled on the tick before */
    uint64_t logic_frame;      /* the logic frame of that tick */
    float from;
    float to;
    Vector4 last_position;
    Vector4 last_rotation;
    float last_fov;
    float last_moved;
    float last_turned;
    float last_fov_step;
    int has_last;
    int cut;
    int was_enabled;
} playCamera;

static float PlayCameraAngleDiff(float a, float b) {
    float diff = b - a;

    while (diff > 3.1415927f) {
        diff -= 6.2831855f;
    }
    while (diff < -3.1415927f) {
        diff += 6.2831855f;
    }
    return diff;
}

static void PlayCameraSample(const Play *play, StudioCamera *camera, float time, int between, float from, float to,
                             float part) {
    if (play->source->formatTag == PLAY_SOURCE_FORMAT_MAC) {
        x1_FCV2_setStep(play->frameStep);
        if (between) {
            x1_FCV2_setBetweenSpan(from, to, part);
        } else {
            x1_FCV2_setBetween(0);
        }
        x1_TCAMERA_transMPack2(camera, play->source, time);
        x1_FCV2_setBetween(0);
    } else {
        x1_TCAMERA_transMPack(camera, play->source, time);
    }
}

/* Moves the play's camera to the sampled time of the piece being advanced. */
static void PlayCameraMove(Play *play) {
    StudioCamera *camera;
    /* The part of the logic frame that has passed at the end of the piece. */
    const float phase = x1_StepPhase + x1_Step.dt;
    const int between = phase < 1.0f && playCamera.from != playCamera.to && !playCamera.cut;
    const float time = !between ? playCamera.to : playCamera.from + (playCamera.to - playCamera.from) * phase;

    x1_xglStudioGetCamera(&camera, play->cameraIndex);
    if (camera->state != 2 && play->source != 0) {
        PlayCameraSample(play, camera, time, between, playCamera.from, playCamera.to, phase);
    }
}

void x1_PLAY_cameraPiece(void) {
    Play *play = playControl;

    if (play == 0 || play != playCamera.play || playCamera.logic_frame != x1_xglStepLogicFrame() ||
        !x1_script_ptr_ok(play, sizeof(Play))) {
        return;
    }
    if (!(play->flags & PLAY_FLAG_ENABLED) || play->cameraIndex < 0) {
        return;
    }
    PlayCameraMove(play);
}

/*
 * Advances the current play while it is enabled: moves the camera along its
 * source, steps the time (from the pad in manual mode, otherwise by frameStep),
 * wraps or clamps the time at the ends, and calls the observers for each curve
 * that reports a key at the current time (curves of chart 1 always call).
 */
void x1_PLAY_ctrl(void) {
    Play *play;
    PlayPadData *pad_data;
    TCHParams *callback_params;
    PlayObserver *observer;
    PlayTCHCurveSet *curve_set;
    Vector4 stick;
    float frame_step;
    float debug_frame_step;
    float observer_frame_step;
    float current_time;
    float end_time;
    float start_time;
    float sampled_value;
    int current_frame;
    int end_frame;
    int start_frame;
    int observer_index;
    int curve_index;
    int key;

    /* A controller that nothing has asked for yet is not enabled. */
    play = playControl;
    if (play == 0 || !x1_script_ptr_ok(play, sizeof(Play))) {
        playCamera.play = 0;
        playCamera.source = 0;
        playCamera.has_last = 0;
        playCamera.cut = 0;
        playCamera.was_enabled = 0;
        return;
    }
    pad_data = &x1_PadData;
    if (!(play->flags & PLAY_FLAG_ENABLED)) {
        playCamera.play = 0;
        playCamera.source = 0;
        playCamera.has_last = 0;
        playCamera.cut = 0;
    }

    if (play->flags & PLAY_FLAG_ENABLED) {
        if (play->cameraIndex >= 0) {
            StudioCamera *camera;
            const int same_play = playCamera.play == play && playCamera.source == play->source;

            current_time = play->currentTime;
            start_time = playCamera.to;
            playCamera.cut = 0;
            if (!same_play || !(start_time <= current_time && current_time - start_time <= play->frameStep * 1.5f)) {
                start_time = current_time;
                playCamera.has_last = 0;
                playCamera.last_moved = 0.0f;
                playCamera.last_turned = 0.0f;
                playCamera.last_fov_step = 0.0f;
                if (same_play || playCamera.was_enabled) {
                    playCamera.cut = 1;
                    x1_frame_camera_cut();
                }
            }
            playCamera.play = play;
            playCamera.source = play->source;
            playCamera.was_enabled = 1;
            playCamera.from = start_time;
            playCamera.to = current_time;
            playCamera.logic_frame = x1_xglStepLogicFrame();
            x1_xglStudioGetCamera(&camera, play->cameraIndex);
            if (camera->state != 2 && play->source != 0) {
                const float phase = x1_StepPhase + x1_Step.dt;

                PlayCameraSample(play, camera, current_time, 0, current_time, current_time, 1.0f);
                if (playCamera.has_last && start_time != current_time) {
                    const float dx = camera->position.vector.x - playCamera.last_position.x;
                    const float dy = camera->position.vector.y - playCamera.last_position.y;
                    const float dz = camera->position.vector.z - playCamera.last_position.z;
                    const float rx = PlayCameraAngleDiff(playCamera.last_rotation.x, camera->rotation.vector.x);
                    const float ry = PlayCameraAngleDiff(playCamera.last_rotation.y, camera->rotation.vector.y);
                    const float rz = PlayCameraAngleDiff(playCamera.last_rotation.z, camera->rotation.vector.z);
                    const float moved = __builtin_sqrtf(dx * dx + dy * dy + dz * dz);
                    const float turned = __builtin_sqrtf(rx * rx + ry * ry + rz * rz);
                    const float fov_step = __builtin_fabsf(camera->fov - playCamera.last_fov);
                    const int large_cut =
                        (moved > PLAY_CAMERA_CUT_DISTANCE && moved > playCamera.last_moved * PLAY_CAMERA_CUT_RATIO) ||
                        (turned > PLAY_CAMERA_CUT_TURN && turned > playCamera.last_turned * PLAY_CAMERA_CUT_RATIO) ||
                        (fov_step > PLAY_CAMERA_CUT_FOV && fov_step > playCamera.last_fov_step * PLAY_CAMERA_CUT_RATIO);
                    const int snap_cut =
                        (playCamera.last_moved < PLAY_CAMERA_SNAP_REST_DISTANCE && moved > PLAY_CAMERA_SNAP_DISTANCE &&
                         moved > playCamera.last_moved * PLAY_CAMERA_SNAP_RATIO) ||
                        (playCamera.last_turned < PLAY_CAMERA_SNAP_REST_TURN && turned > PLAY_CAMERA_SNAP_TURN &&
                         turned > playCamera.last_turned * PLAY_CAMERA_SNAP_RATIO) ||
                        (playCamera.last_fov_step < PLAY_CAMERA_SNAP_REST_FOV && fov_step > PLAY_CAMERA_SNAP_FOV &&
                         fov_step > playCamera.last_fov_step * PLAY_CAMERA_SNAP_RATIO);

                    if (large_cut || snap_cut) {
                        playCamera.cut = 1;
                        playCamera.last_moved = 0.0f;
                        playCamera.last_turned = 0.0f;
                        playCamera.last_fov_step = 0.0f;
                        x1_frame_camera_cut();
                    } else {
                        playCamera.last_moved = moved;
                        playCamera.last_turned = turned;
                        playCamera.last_fov_step = fov_step;
                    }
                }
                playCamera.last_position = camera->position.vector;
                playCamera.last_rotation = camera->rotation.vector;
                playCamera.last_fov = camera->fov;
                playCamera.has_last = 1;
                if (phase < 1.0f && start_time != current_time && !playCamera.cut) {
                    PlayCameraSample(play, camera, start_time + (current_time - start_time) * phase, 1, start_time,
                                     current_time, phase);
                }
            } else {
                playCamera.has_last = 0;
            }
        } else {
            playCamera.play = 0;
            playCamera.source = 0;
            playCamera.has_last = 0;
            playCamera.cut = 0;
        }

        /* Manual time: the stick scrubs the time, and the frame readout is printed while it is pushed or the show-frame
         * button is held. */
        if (play->flags & PLAY_FLAG_MANUAL_TIME) {
            frame_step = play->frameStep;
            if (pad_data->buttons.half_28 & PLAY_PAD_FAST) {
                frame_step *= PLAY_FAST_STEP_MULTIPLIER;
            }

            stick.z = 0.0f;
            stick.w = 1.0f;
            stick.x = (float)pad_data->axisX;
            stick.y = (float)(-pad_data->axisY);
            x1_xglVectorLength(&stick.w, &stick);

            if (stick.w > PLAY_STICK_THRESHOLD) {
                if (stick.x > 0.0f) {
                    play->currentTime = play->currentTime + frame_step;
                }
                if (stick.x <= 0.0f) {
                    play->currentTime = play->currentTime - frame_step;
                }
            }

            if (stick.w > PLAY_STICK_THRESHOLD || (pad_data->buttons.half_28 & PLAY_PAD_SHOW_FRAME)) {
                debug_frame_step = PLAY_SECONDS_PER_FRAME;
                current_frame = (int)zgs_console_div(play->currentTime, debug_frame_step);
                start_frame = (int)zgs_console_div(play->startTime, debug_frame_step);
                end_frame = (int)zgs_console_div(play->endTime, debug_frame_step);
                x1_DB_reset(4, 8);
                x1_DB_println(x1_playFrameFormat, current_frame, start_frame, end_frame);
            }
        } else {
            play->currentTime = play->currentTime + play->frameStep;
        }

        /* Wrap or clamp the time at the end, then at the start. */
        current_time = play->currentTime;
        end_time = play->endTime;
        if (end_time < current_time) {
            play->signal = PLAY_SIGNAL_FINISHED;
            if (play->flags & PLAY_FLAG_LOOP) {
                current_time = play->startTime;
                play->currentTime = current_time;
            } else {
                current_time = end_time;
                play->currentTime = current_time;
            }
        }

        start_time = play->startTime;
        if (current_time < start_time) {
            if (play->flags & PLAY_FLAG_LOOP) {
                play->currentTime = end_time;
            } else {
                play->currentTime = start_time;
            }
        }

        /* Sample each observer's curves at the current time. */
        observer_frame_step = PLAY_SECONDS_PER_FRAME;
        for (observer = play->observers, observer_index = 31; observer_index >= 0; observer_index--, observer++) {
            if (observer->argument != 0) {
                callback_params = &play->callbackParams;
                play->callbackParams.frame = (int)zgs_console_div(play->currentTime, observer_frame_step);
                curve_index = 0;
                curve_set = x1_TCH_getInfo(play->timeChart, observer->keyIndex);
                if (curve_set->count != 0) {
                    do {
                        sampled_value = x1_FCV2_getValueAndKey(&key, curve_set->curves[curve_index], play->currentTime);
                        callback_params->curveIndex = curve_index;
                        curve_index++;
                        callback_params->value = sampled_value;
                        if (observer->chartIndex == 1 || key != 0) {
                            x1_SCRIPT_test(observer->argument, observer->method);
                        }
                    } while (curve_index < curve_set->count);
                }
            }
        }
    }
}

/* Returns the play's callback parameter block, with its class reference set to xeno.util.TCHParams. */
TCHParams *x1_PLAY_getCallBackParams(Play *play) {
    play->callbackParams.class_ref = zref_from_ptr(x1_classJava_xeno_util_TCHParams->classPointer);
    return &play->callbackParams;
}

/*
 * Samples the curves of `curve_set` at `frame`, storing the curve index and
 * value in `result`. Returns 1 at the first curve that reports a key (or at the
 * first curve when stop_after_first is 1), otherwise 0.
 */
int x1_PLAY_checkTCH(TCHParams *result, PlayTCHCurveSet *curve_set, int stop_after_first, float frame) {
    int curve_index;
    int key;
    float sampled_value;

    curve_index = 0;
    if (curve_set->count != 0) {
        do {
            sampled_value = x1_FCV2_getValueAndKey(&key, curve_set->curves[curve_index], frame);
            result->curveIndex = curve_index;
            result->value = sampled_value;

            if (stop_after_first == 1 || key != 0) {
                return 1;
            }

            curve_index++;
        } while (curve_index < curve_set->count);
    }

    return 0;
}
