#include "common.h"
#include "shared.h"
#include "main/xgl_thread.h"
#include "main/step_loop.h"
#include "game_over.h"
#include "main/game_loop_state.h"
#include "main/game_over.h"
#include "main/res_get_path.h"
#include "main/xgl_cd.h"
#include "main/xgl_sound.h"
#include "x1_field_screens.h"
#include "x1_frame.h"
#include "x1_picture.h"
#include "zohar/zmem.h"
#include "x1_text.h"

/* GameLoopState.current_event_id value that routes GameOver to the ending screen. */
#define GAME_END_SCENE_ID 9998

/* The pictures are 512 by 448. The decoder may write up to 15 rows past the last one. */
#define GAME_OVER_PICTURE_WIDTH 512
#define GAME_OVER_PICTURE_HEIGHT 448
#define GAME_OVER_PICTURE_BYTES (GAME_OVER_PICTURE_WIDTH * (GAME_OVER_PICTURE_HEIGHT + 16) * 4)
#define GAME_OVER_SECTOR_BYTES 2048

/* GameEnd's prompt outcome. */
#define END_CHOICE_SAVE 1

#define END_CHOICE_QUIT 2

/* Fade timing. The FIX coefficient of the blends runs 128 (full cover, 1.0) down to 0 on
 * the way in and 4..255 on the way out. */
#define GAME_OVER_FADE_COVER 128
#define GAME_OVER_FADE_IN_STEP 2
#define GAME_OVER_FADE_OUT_START 4
#define GAME_OVER_FADE_OUT_STEP 4
#define GAME_OVER_FADE_OUT_MAX 255
#define GAME_END_HOLD_FRAMES 121
#define INTERMISSION_HOLD_FRAMES 6

/* xglSoundEffectNormalDirect ids. */
#define GAME_OVER_SE_DECIDE 1
#define GAME_OVER_SE_BUZZER 5

/* The game-over stream plays at a lowered pitch and full volume. */
#define GAME_OVER_STREAM_PITCH 3763
#define GAME_OVER_STREAM_VOLUME 127

/* Intermission image file name "im00.jpg": offsets of the chapter digits. */
#define INTERMISSION_NAME_TENS 14
#define INTERMISSION_NAME_ONES 15

/* xglFontPrint position of the prompt text. */
#define PROMPT_TEXT_X 32
#define PROMPT_TEXT_Y 32

/* The sprites over the whole picture, in the drawing space. */
#define GAME_OVER_SPRITE_X0 0x6FF8
#define GAME_OVER_SPRITE_Y0 0x71F8
#define GAME_OVER_SPRITE_X1 0x8FF8
#define GAME_OVER_SPRITE_Y1 0x8DF8
#define GAME_OVER_COLOR_NEUTRAL 0x80

const char x1_GameEndImagePath[24] = "data\\yajima\\end.jpg";

const char x1_GameOverImagePath[24] = "data\\yajima\\gameov.jpg";

const char x1_GameOverStreamPath[32] = "data\\yajima\\gameover.vds";

static const char gameOverSavePromptText[0x58] = {
    0x0b, 0x0e, 0x01, 0x01, 0x00, 0x00, 0x00, 0x0d, 0x03, 0x19, 0x03, 0x57, 0x6f, 0x75, 0x6c, 0x64, 0x20, 0x79,
    0x6f, 0x75, 0x20, 0x6c, 0x69, 0x6b, 0x65, 0x20, 0x74, 0x6f, 0x20, 0x73, 0x61, 0x76, 0x65, 0x3f, 0x0a, 0x0a,
    0x0c, 0x80, 0x20, 0x20, 0xa1, 0xfb, 0x20, 0x0c, 0x80, 0x80, 0x80, 0x19, 0x03, 0x42, 0x75, 0x74, 0x74, 0x6f,
    0x6e, 0x3a, 0x20, 0x59, 0x65, 0x73, 0x0a, 0x0a, 0x0c, 0x20, 0x20, 0x80, 0xa1, 0xdf, 0x20, 0x0c, 0x80, 0x80,
    0x80, 0x42, 0x75, 0x74, 0x74, 0x6f, 0x6e, 0x3a, 0x20, 0x4e, 0x6f, 0x00, 0x00, 0x00, 0x00, 0x00};

static char name_6[0x15] = "data\\yajima\\im00.jpg";

/* 1 while an intermission shows. The set reads a word of the console's packet buffer to tell the
 * intermission that ends a chapter from a loaded save on the same map. */
static unsigned int s_achIntermission;

const void *x1_achIntermission(void) {
    return &s_achIntermission;
}

/* The identity of the decoded picture for x1_picture_image. */
static const char sPictureKey = 0;

/*
 * Reads a JPEG file and decodes it into the screen's image. The original read the file into
 * free memory and decoded it into a buffer of the picture's size there (a fixed area for the
 * game over and the ending, the free resource memory for the intermission). Both buffers now
 * come from a scope of the game memory that is closed once the image has the pixels. Returns
 * the image, or null when the picture cannot be shown.
 */
static ZrImage *LoadImage(const char *path) {
    ZmemScope *scope;
    JpegDecodeControl jpeg;
    ZrImage *image = 0;
    u8 *source;
    u8 *pixels;
    int file_bytes;

    file_bytes = x1_xglCdGetFileSize(path);
    if (file_bytes <= 0) {
        return 0;
    }
    scope = zmem_scope_open(ZMEM_SCREEN, "game over picture");
    source = zmem_alloc(scope,
                        ((size_t)file_bytes + GAME_OVER_SECTOR_BYTES - 1) / GAME_OVER_SECTOR_BYTES *
                            GAME_OVER_SECTOR_BYTES,
                        64, "game over jpeg");
    pixels = zmem_alloc(scope, GAME_OVER_PICTURE_BYTES, 64, "game over picture");
    if (source != 0 && pixels != 0) {
        x1_xglCdReadFile(path, source, 0, 1);
        memset(&jpeg, 0, sizeof(jpeg));
        jpeg.source = source;
        jpeg.destination = pixels;
        x1_xglJpegDecode(&jpeg);
        if (jpeg.imageLimits.width > 0 && jpeg.imageLimits.height > 0 &&
            jpeg.imageLimits.width <= GAME_OVER_PICTURE_WIDTH && jpeg.imageLimits.height <= GAME_OVER_PICTURE_HEIGHT) {
            image = x1_picture_image(&sPictureKey, jpeg.imageLimits.width, jpeg.imageLimits.height);
            if (image != 0) {
                zr_image_update(image, pixels);
            }
        }
    }
    zmem_scope_close(scope);
    return image;
}

/* Puts the decoded picture into the frame. The original transferred it into the buffer the
 * frame is drawn into. */
static void DrawImagePlain(ZrImage *image) {
    if (image != 0 && x1_screen_frame() != 0) {
        x1_picture_draw(image, 0, 0, GAME_OVER_PICTURE_WIDTH, GAME_OVER_PICTURE_HEIGHT, 0, 0);
    }
}

/* The picture of the screen, drawn by the game thread: a 2D screen of its own. */
static void DrawImage(ZrImage *image) {
    x1_frame_layer_begin(ZR_LAYER_INTERFACE);
    DrawImagePlain(image);
    x1_frame_layer_end();
}

/* A sprite over the whole picture with the given state, color and texture rectangle. */
static void DrawScreenSprite(ZrFrame *frame, const ZrState *state, uint32_t rgba, float s1, float t1) {
    Zr2dVertex corners[2];

    zr_2d_set_state(frame, state);
    x1_screen_vertex(&corners[0], GAME_OVER_SPRITE_X0, GAME_OVER_SPRITE_Y0, 0, rgba, 0.0f, 0.0f);
    x1_screen_vertex(&corners[1], GAME_OVER_SPRITE_X1, GAME_OVER_SPRITE_Y1, 0, rgba, s1, t1);
    zr_2d_sprite(frame, corners);
}

/*
 * Draws the flip buffer, which holds the picture shown before the screen began, over the
 * frame as (Cs - Cd) * FIX + Cd with FIX the alpha clamped to 0 or more: 128 shows the old
 * picture only, 0 leaves the new one. The depth test always passes and depth 0 is written.
 */
static void DrawBackPlain(int alpha) {
    ZrFrame *frame = x1_screen_frame();
    ZrState state;
    uint32_t neutral =
        x1_screen_rgba(GAME_OVER_COLOR_NEUTRAL, GAME_OVER_COLOR_NEUTRAL, GAME_OVER_COLOR_NEUTRAL, GAME_OVER_COLOR_NEUTRAL);

    if (frame == 0) {
        return;
    }
    zr_state_default(&state);
    state.blend = ZR_BLEND_FIXED;
    state.fixed_alpha = alpha < 0 ? 0 : alpha;
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.depth_write = 1;
    state.texture.kind = ZR_TEXTURE_CAPTURE;
    state.texture.slot = X1_FRAME_CAPTURE_FLIP;
    state.texture_function = ZR_TFX_MODULATE;
    state.texture_alpha = 1;
    /* The kept picture covers the whole wide picture, scaled with it. */
    x1_frame_anchor_set(ZR_ANCHOR_FILL);
    DrawScreenSprite(frame, &state, neutral, 1.0f, 1.0f);
    x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
}

/* The cross-fade from the kept picture covers the whole picture. */
static void DrawBack(int alpha) {
    x1_frame_layer_begin(ZR_LAYER_POST);
    DrawBackPlain(alpha);
    x1_frame_layer_end();
}

/* Darkens the frame: a gray sprite taken off the picture as Cd - Cs * FIX, with FIX the fade
 * level. At 255 the picture is black. */
static void DrawFadePlain(int alpha) {
    ZrFrame *frame = x1_screen_frame();
    ZrState state;
    uint32_t gray =
        x1_screen_rgba(GAME_OVER_COLOR_NEUTRAL, GAME_OVER_COLOR_NEUTRAL, GAME_OVER_COLOR_NEUTRAL, GAME_OVER_COLOR_NEUTRAL);

    if (frame == 0) {
        return;
    }
    zr_state_default(&state);
    state.blend = ZR_BLEND_FIXED_SUBTRACT;
    state.fixed_alpha = alpha;
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.depth_write = 1;
    /* The darkening is a plain colour pass over the whole wide picture. */
    x1_frame_anchor_set(ZR_ANCHOR_FILL);
    DrawScreenSprite(frame, &state, gray, 0.0f, 0.0f);
    x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
}

/* The darkening covers the whole picture. */
static void DrawFade(int alpha) {
    x1_frame_layer_begin(ZR_LAYER_POST);
    DrawFadePlain(alpha);
    x1_frame_layer_end();
}

/*
 * The screens below advance by the pieces of a frame (main/step_loop.h): the fades and the
 * hold counts step once per logic frame, the fades are drawn between their values before and
 * after the last logic frame, the picture is drawn on every frame and the buttons are read on
 * every frame. At the original rate every frame is one logic frame.
 */

/* Begins a frame of these screens and gives the pad they read. They take every press from the
 * frame pads. */
static const XglPadRecord *ScreenFrameBegin(X1StepFrame *frame) {
    x1_StepFrameBegin(frame);
    x1_StepPadTaken(0, 0xffff, 0xffff);
    return x1_StepPad(0);
}

/* The same for a loop that may start in a frame that the loop before it began and left
 * without ending it (*begun): the original's loops ran on in the frame that a break left. */
static const XglPadRecord *ScreenFrameNext(X1StepFrame *frame, int *begun) {
    if (*begun) {
        *begun = 0;
        return x1_StepPad(0);
    }
    return ScreenFrameBegin(frame);
}

/*
 * Keeps the picture for the screen's cross-fade. The original copied the buffer on screen
 * into the buffer drawn into and into the flip buffer. The render services have one game
 * target, which already holds the picture of the frame before, and the flip buffer is a
 * capture of that target at this point of the frame.
 */
static int copyframe(void) {
    ZrFrame *frame = x1_screen_frame();

    if (frame != 0) {
        zr_target_capture(frame, X1_FRAME_CAPTURE_FLIP);
    }
    return 0;
}

static void redraw_frame(ZrImage *image) {
    x1_xglSleep();
    DrawImage(image);
    x1_xglSleep();
    DrawImage(image);
    x1_xglSleep();
}

/* Fades the image in over the kept picture, then holds it for hold more logic frames. Leaves
 * the frame of its last logic frame begun and not ended. */
static void FadeInHold(X1StepFrame *frame, ZrImage *image, int hold) {
    int alpha = GAME_OVER_FADE_COVER;
    int alphaFrom = alpha;
    int count = 0;

    for (;;) {
        ScreenFrameBegin(frame);
        if (frame->tick) {
            alphaFrom = alpha;
            if (alpha > 0) {
                alpha -= GAME_OVER_FADE_IN_STEP;
            } else {
                count += 1;
                if (count >= hold) {
                    break;
                }
            }
        }
        DrawImage(image);
        DrawBack(x1_StepBetween(alphaFrom, alpha, frame->reached));
        x1_StepFrameEnd(frame);
    }
}

/* The ending screen: fade the ending image in, ask whether to save, and
 * either run the save menu or (after a second confirmation) fade out. */
static void GameEnd(void) {
    X1StepFrame frame = X1_STEP_FRAME_INIT;
    ZrImage *image;
    int alpha;
    /* The prompt outcome. */
    int count;
    int buttons;
    int begun;

    /* The original stored 10 at +0x50 of the record, the map number. */
    x1_GameLoopState.map_number = 10;
    copyframe();
    image = LoadImage(x1_GameEndImagePath);
    x1_xglRenderDrawFlipPk(0);
    x1_xglSleep();

    /* Fade the image in, then hold it for 121 more frames. */
    FadeInHold(&frame, image, GAME_END_HOLD_FRAMES);
    begun = 1;
    count = 0;

    /* Save prompt: circle saves; cross asks to quit, and a second circle confirms it. */
    for (;;) {
        const XglPadRecord *pad = ScreenFrameNext(&frame, &begun);

        DrawImage(image);
        x1_xglFontPrint(PROMPT_TEXT_X, PROMPT_TEXT_Y, -1, x1_text(X1_TEXT_MAIN_GAME_END_SAVE_QUESTION));
        buttons = pad->pressed;
        if (buttons & PAD_CIRCLE) {
            redraw_frame(image);
            x1_xglStudioMainCameraInit();
            x1_MenuFileMain(0);
            count = END_CHOICE_SAVE;
            break;
        }
        if (buttons & PAD_CROSS) {
            x1_xglSoundEffectNormalDirect(GAME_OVER_SE_BUZZER);
            do {
                x1_StepFrameEnd(&frame);
                pad = ScreenFrameBegin(&frame);
                DrawImage(image);
                x1_xglFontPrint(PROMPT_TEXT_X, PROMPT_TEXT_Y, -1, x1_text(X1_TEXT_MAIN_GAME_END_QUESTION));
            } while (!(pad->pressed & (PAD_CIRCLE | PAD_CROSS)));
            if (pad->pressed & PAD_CIRCLE) {
                x1_xglSoundEffectNormalDirect(GAME_OVER_SE_DECIDE);
                redraw_frame(image);
                count = END_CHOICE_QUIT;
                break;
            }
            x1_xglSoundEffectNormalDirect(GAME_OVER_SE_BUZZER);
        }
        x1_StepFrameEnd(&frame);
    }

    if (count == END_CHOICE_QUIT) {
        /* Fade to black. The outcome is checked again after every logic frame. */
        int alphaFrom;
        int first = 1;

        alpha = GAME_OVER_FADE_OUT_START;
        alphaFrom = alpha;
        for (;;) {
            ScreenFrameBegin(&frame);
            if (frame.tick) {
                if (!first) {
                    if (count != END_CHOICE_QUIT) {
                        break;
                    }
                    if (alpha < GAME_OVER_FADE_OUT_MAX) {
                        alphaFrom = alpha;
                        alpha += GAME_OVER_FADE_OUT_STEP;
                        if (alpha > GAME_OVER_FADE_OUT_MAX) {
                            alpha = GAME_OVER_FADE_OUT_MAX;
                        }
                    } else {
                        break;
                    }
                }
                first = 0;
            }
            DrawImage(image);
            DrawFade(x1_StepBetween(alphaFrom, alpha, frame.reached));
            x1_StepFrameEnd(&frame);
        }
    }
    copyframe();
    x1_xglSleep();
    x1_picture_release(&sPictureKey);
}

/* The game-over screen: show the game-over image with its stream, then
 * fade picture and stream volume out together. */
void x1_GameOver(void) {
    X1StepFrame frame = X1_STEP_FRAME_INIT;
    ZrImage *image;
    int alpha;
    int alphaFrom;
    int frame_count;
    int first;

    if (x1_GameLoopState.current_event_id == GAME_END_SCENE_ID) {
        GameEnd();
        return;
    }

    copyframe();
    /* Read and decode the game-over image. */
    image = LoadImage(x1_GameOverImagePath);

    if (x1_GameLoopState.current_event_id != GAME_END_SCENE_ID) {
        x1_xglSoundStreamOpenVagStereoParam(0, x1_GameOverStreamPath, GAME_OVER_STREAM_PITCH, GAME_OVER_STREAM_VOLUME);
    }

    alpha = GAME_OVER_FADE_COVER;
    x1_xglRenderDrawFlipPk(0);
    frame_count = 0;
    x1_xglSleep();

    /* Fade in, then hold the picture: a non-negative xglSoundStreamMain()
     * status restarts the 121-frame hold, and a circle/start press ends it. */
    alphaFrom = alpha;
    for (;;) {
        const XglPadRecord *pad = ScreenFrameBegin(&frame);

        if (frame.tick) {
            alphaFrom = alpha;
            if (alpha > 0) {
                alpha -= GAME_OVER_FADE_IN_STEP;
            } else {
                frame_count += 1;
                if (frame_count >= GAME_END_HOLD_FRAMES || (pad->pressed & (PAD_CIRCLE | PAD_START))) {
                    break;
                }
            }
        } else if (alpha <= 0 && (pad->pressed & (PAD_CIRCLE | PAD_START))) {
            break;
        }
        DrawImage(image);
        DrawBack(x1_StepBetween(alphaFrom, alpha, frame.reached));
        /* The stream is fed once per logic frame. */
        if (frame.tick && x1_xglSoundStreamMain() >= 0) {
            frame_count = 0;
        }
        x1_StepFrameEnd(&frame);
    }
    x1_xglSleep();

    /* Fade the picture to black while the stream volume falls with it. */
    alpha = GAME_OVER_FADE_OUT_START;
    alphaFrom = alpha;
    first = 1;
    for (;;) {
        ScreenFrameBegin(&frame);
        if (frame.tick) {
            if (!first) {
                if (alpha < GAME_OVER_FADE_OUT_MAX) {
                    alphaFrom = alpha;
                    alpha += GAME_OVER_FADE_OUT_STEP;
                    if (alpha > GAME_OVER_FADE_OUT_MAX) {
                        alpha = GAME_OVER_FADE_OUT_MAX;
                    }
                } else {
                    break;
                }
            }
            first = 0;
            x1_SsdSetVagStreamVolume(-1, (GAME_OVER_FADE_OUT_MAX - alpha) >> 1, 0);
            x1_xglSoundStreamMain();
        }
        DrawImage(image);
        DrawFade(x1_StepBetween(alphaFrom, alpha, frame.reached));
        x1_StepFrameEnd(&frame);
    }
    x1_xglSoundStreamStop(0);
    copyframe();
    x1_xglSleep();
    x1_xglSleep();
    x1_picture_release(&sPictureKey);
}

/*
 * Shows the intermission image of chapter, fades it in and holds it, then
 * offers the save prompt: circle opens the save menu, cross continues.
 */
void x1_Intermission(int chapter) {
    X1StepFrame frame = X1_STEP_FRAME_INIT;
    ZrImage *image;
    int buttons;
    int begun;

    if (x1_GameLoopState.kindDetail == 1) {
        return;
    }
    /* The original stored chapter + 1 at +0x50 of the record, the map number. */
    x1_GameLoopState.map_number = chapter + 1;
    s_achIntermission = 1;
    copyframe();
    name_6[INTERMISSION_NAME_ONES] = chapter % 10 + '0';
    name_6[INTERMISSION_NAME_TENS] = chapter / 10 % 10 + '0';
    image = LoadImage(name_6);
    x1_xglRenderDrawFlipPk(0);
    x1_xglSleep();

    FadeInHold(&frame, image, INTERMISSION_HOLD_FRAMES);
    begun = 1;

    /* Save prompt for the intermission: circle opens the save menu, cross continues. */
    for (;;) {
        const XglPadRecord *pad = ScreenFrameNext(&frame, &begun);

        DrawImage(image);
        x1_xglFontPrint(PROMPT_TEXT_X, PROMPT_TEXT_Y, -1, gameOverSavePromptText);
        buttons = pad->pressed;
        if (buttons & PAD_CIRCLE) {
            redraw_frame(image);
            x1_xglStudioMainCameraInit();
            x1_MenuFileMain(0);
            break;
        }
        if (buttons & PAD_CROSS) {
            x1_xglSoundEffectNormalDirect(GAME_OVER_SE_BUZZER);
            redraw_frame(image);
            break;
        }
        x1_StepFrameEnd(&frame);
    }
    x1_GameResourceReset(0);
    copyframe();
    x1_xglSleep();
    x1_picture_release(&sPictureKey);
    s_achIntermission = 0;
}
