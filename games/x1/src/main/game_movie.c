/* The field's two movie players.
 *
 * A scene movie is a picture stream that scripts start through the xeno.Movie natives. It
 * loops and is drawn into the scene once per frame by GameMovieMain, opaque or blended with
 * a fixed alpha, with dark pixels made transparent on request.
 *
 * A full-screen movie is a program stream with sound that GameMpeg2Play plays to its end,
 * one picture per frame of the game, with the pause screen, the skip button and the caption
 * track of the movie.
 */
#include "common.h"
#include "game_movie.h"
#include "shared.h"
#include "main/xgl_1.h"
#include "main/xgl_thread.h"
#include "main/xgl_font.h"
#include "main/xgl_cd.h"
#include "main/xgl_render.h"
#include "main/party.h"
#include "main/game_movie.h"
#include "main/game_pause_disp.h"
#include "main/game_snap_shot.h"
#include "main/res_get_path.h"
#include "main/game_loop_state.h"
#include "main/xgl_sound.h"
#include "x1_freecam.h"
#include "x1_movie.h"
#include "x1_text.h"

#include <stdlib.h>
#include <string.h>

#define MOVIE_FLAG_SKIP_ALL 0x10000000
#define PAD_BUTTON_SKIP PAD_TRIANGLE
#define PAD_BUTTON_REPLAY PAD_CIRCLE
#define PAD_BUTTON_START PAD_START
/* SELECT + L1 + R1 held while pressing START aborts all further movies. */
#define PAD_COMBO_ABORT (PAD_SELECT | PAD_L1 | PAD_R1)

/* GameLoopState.input_delay frames before a pad press is honoured again. */
#define MOVIE_INPUT_DELAY 32
#define MOVIE_INPUT_DELAY_AFTER_SKIP 64

/* xglSoundEffectNormalDirect id played when the movie pause opens/closes. */
#define MOVIE_SE_PAUSE 4

/* Caption and seek-error text: white, at fixed screen positions. */
#define MOVIE_TEXT_WHITE 0xFFFFFF
#define MOVIE_CAPTION_X 64
#define MOVIE_CAPTION_Y 317
#define MOVIE_SEEK_ERROR_X 96
#define MOVIE_SEEK_ERROR_Y 200

/* Stream ring size handed to xglMpeg2InfoInit2, and the display buffer that
 * follows the source data in GameMovieInit's allocation. */
#define MOVIE_MPEG_CD_RING_SIZE 0x40000
#define MOVIE_DISPLAY_BUFFER_SIZE 0x8000

/* Byte-sized settings the Java class xeno.Movie writes through its "transparent" and
 * "alpha" fields: the darkness threshold of transparent pixels, 0 for none, and the fixed
 * alpha of the blend, 0x80 for an opaque picture. */
#define MOVIE_TRANSPARENCY_OFF 0
#define MOVIE_ALPHA_OPAQUE 0x80

/* The sprite of the scene movie: the whole 512 by 448 picture, half a pixel up and left so
 * that pixel centres meet texel centres, at depth 0xF00000 of the scene. */
#define MOVIE_SPRITE_X0 (0x6ff8 - X1_MOVIE_ORIGIN_X)
#define MOVIE_SPRITE_Y0 (0x71f7 - X1_MOVIE_ORIGIN_Y)
#define MOVIE_SPRITE_X1 (0x8ff8 - X1_MOVIE_ORIGIN_X)
#define MOVIE_SPRITE_Y1 (0x8df7 - X1_MOVIE_ORIGIN_Y)
#define MOVIE_SPRITE_TEXEL_U 0x2000
#define MOVIE_SPRITE_TEXEL_V 0x1c00
#define MOVIE_SPRITE_DEPTH 0xf00000
#define MOVIE_SPRITE_COLOR 0x80808080u

/* The pad state of the frame. */
extern PadPrefix x1_PadData;

extern int x1_SCRIPT_getEventActiveFlag(void);
extern int x1_SCRIPT_getFadeTime(void);
extern void x1_SCRIPT_sendMovieSkipSignal(void);
extern void x1_nmlModelSetActiveFadeInCancel(int fadeTime);
extern char *x1_GameResourceGetFreeAddr(void);
extern void x1_nmlModelSendSignalMovieStart(void);
extern void x1_nmlModelSendSignalMovieFinish(int mode);
extern void x1_xglRenderClearDepth(void);
extern void x1_PartyTimePauseStart(void);
static char *caption_nextline(char *x1_cursor);
static char *caption_getparam(char *x1_cursor, int *time, char *out);
static void caption_convert(char *text, int size);

const char x1_movieCaptionControl[] =
    /* Text: {effect 3}{style 3}{line height 13}{char width 8}{spacing 0,0} */
    "\015\003\031\003\025\002\001\015\025\002\002\010\025\003\003\000\000";

/* The scene movie. A width other than 0 means that a movie is open. */
static XglMovieWork mi;

static inline char caption_peek(char *x1_cursor) {
    return *x1_cursor;
}

/*
 * Per-frame update while a scene movie is active: decodes the next picture unless flags bit
 * 0 is set, then draws the picture over the whole screen.
 *
 * The original queued a sprite textured with the flip buffer, where the player had put the
 * picture, in the model library's direct list (layer 5): a linear filter, the blend
 * (Cs - Cd) * GameMovieAlpha + Cd, the alpha test "greater than 0", which leaves out the
 * pixels that the threshold made transparent, and the depth test "greater" at depth
 * 0xF00000. The sprite now goes into the frame at once.
 */
void x1_GameMovieMain(void) {
    X1MovieSprite sprite;

    if (mi.width != 0) {
        /* The movie advances once per logic frame and is drawn in every frame. */
        if (!(x1_GameLoopState.flags & 1) && x1_StepDrawTick) {
            mi.threshold0 = x1_GameMovieTransparent;
            x1_xglMoviePlay(&mi);
        }

        x1_GameMovieFrame = mi.currentFrame;
        memset(&sprite, 0, sizeof(sprite));
        sprite.x0 = MOVIE_SPRITE_X0;
        sprite.y0 = MOVIE_SPRITE_Y0;
        sprite.x1 = MOVIE_SPRITE_X1;
        sprite.y1 = MOVIE_SPRITE_Y1;
        sprite.texel_u = MOVIE_SPRITE_TEXEL_U;
        sprite.texel_v = MOVIE_SPRITE_TEXEL_V;
        sprite.z = MOVIE_SPRITE_DEPTH;
        sprite.rgba = MOVIE_SPRITE_COLOR;
        sprite.blend = ZR_BLEND_FIXED;
        sprite.fixed_alpha = (unsigned char)x1_GameMovieAlpha;
        sprite.alpha_greater = 1;
        sprite.depth_greater = 1;
        sprite.linear = 1;
        x1_movie_draw(&mi, &sprite);
    }
}

void x1_GameMovieStop(void) {
    x1_xglMovieClose(&mi);
    mi.width = 0;
}

/* Closes the movie that is playing, if any, then opens name. Returns the xglMovieOpen result. */
int x1_GameMoviePlay(char *name) {
    if (mi.width != 0) {
        x1_xglMovieClose(&mi);
    }

    return x1_xglMovieOpen(&mi, name);
}

/* While a script event is active, marks the movie as skipped (mode 2 unless it is already 1), signals the script and
 * cancels the fade-in. */
static void movie_skip(int *mode) {
    if (x1_SCRIPT_getEventActiveFlag() != 0) {
        if (*mode != 1) {
            *mode = 2;
        }

        x1_SCRIPT_sendMovieSkipSignal();
        x1_nmlModelSetActiveFadeInCancel(x1_SCRIPT_getFadeTime());
    }
}

/* Skips line breaks and ';' comment lines and returns the start of the next line. */
static char *caption_nextline(char *x1_cursor) {
    for (;;) {
        if (*x1_cursor == '\r' || *x1_cursor == '\n') {
            x1_cursor++;
            continue;
        }
        if (*x1_cursor == ';') {
            while (*x1_cursor != 0 && *x1_cursor != '\r' && *x1_cursor != '\n') {
                x1_cursor++;
            }
            continue;
        }
        break;
    }
    return x1_cursor;
}

/*
 * Reads one caption entry: an optional time stamp (minutes:seconds:frames, minutes and seconds,
 * or frames), then the text up to CR, LF or a backslash, which starts a further line.
 * The text goes to out after a two-byte header; *time gets the stamp in frames, or -1.
 * Returns the start of the next entry.
 */
static char *caption_getparam(char *x1_cursor, int *time, char *out) {
    int frames;
    int colons;
    int value;
    int scaled;
    int width;
    int half;
    char ch;
    char *text;

    if ((unsigned)((unsigned char)caption_peek(x1_cursor) - '0') < 10) {
        colons = 0;
        frames = 0;
        for (;;) {
            value = 0;
            while ((unsigned)((unsigned char)caption_peek(x1_cursor) - '0') < 10) {
                if (value < 65535) {
                    value = value * 10 + *x1_cursor - '0';
                }
                x1_cursor++;
            }
            if (frames < 65535) {
                frames += value;
                if (frames > 65535) {
                    frames = 65535;
                }
            }
            if (*x1_cursor == ':') {
                colons++;
                if (frames < 65535) {
                    scaled = frames * 15;
                    frames = scaled * 2;
                    if (colons == 1) {
                        frames = scaled * 4;
                    }
                    if (frames > 65535) {
                        frames = 65535;
                    }
                }
                x1_cursor++;
                continue;
            }
            if (*x1_cursor == ' ' || *x1_cursor == '\t' || *x1_cursor == '\r' || *x1_cursor == '\n' ||
                *x1_cursor == 0) {
                break;
            }
            /* Skip any unexpected character inside a timestamp so malformed input cannot hang. */
            x1_cursor++;
        }
        while (*x1_cursor == ' ' || *x1_cursor == '\t') {
            x1_cursor++;
        }
        for (;;) {
            out += 2;
            text = out;
            while (*x1_cursor != 0 && *x1_cursor != '\\' && *x1_cursor != '\r' && *x1_cursor != '\n') {
                *out++ = *x1_cursor++;
            }
            *out = 0;
            width = x1_xglFontGetStringWidth(text);
            half = width / 2;
            if (half < 0) {
                half = 0;
            } else if (half > 254) {
                half = 254;
            }
            text[-2] = 1;
            text[-1] = (char)~half;
            ch = *x1_cursor;
            if (ch != '\\') {
                if (ch == '\r' || ch == '\n') {
                    x1_cursor++;
                }
                break;
            }
            x1_cursor++;
            if (*x1_cursor == 0) {
                break;
            }
            x1_cursor++;
            *out++ = '\n';
        }
    } else {
        frames = -1;
    }

    *time = frames;
    *out = 0;
    return caption_nextline(x1_cursor);
}

/* Converts a caption file into the runtime format in text: each entry gets its time stamp before
 * its text, and the list ends at the first entry without one. Parses from a NUL-terminated copy
 * of size bytes so sector-aligned files never overrun and short headers cannot overwrite unread
 * source bytes. */
static void caption_convert(char *text, int size) {
    char *copy;
    char *src;
    char *dst;
    int time;

    if (size <= 0) {
        text[0] = 0;
        text[1] = (char)0xFF;
        text[2] = (char)0xFF;
        text[3] = 0;
        return;
    }
    copy = (char *)malloc((size_t)size + 1);
    if (copy == 0) {
        text[0] = 0;
        text[1] = (char)0xFF;
        text[2] = (char)0xFF;
        text[3] = 0;
        return;
    }
    memcpy(copy, text, (size_t)size);
    copy[size] = 0;
    x1_xglFontGetStringWidth(x1_movieCaptionControl);
    src = caption_nextline(copy);
    dst = text;
    *dst++ = 0;
    do {
        src = caption_getparam(src, &time, dst + 2);
        if (time >= 65535) {
            time = -1;
            dst[2] = 0;
        }
        dst[0] = (char)time;
        dst[1] = (char)(time >> 8);
        dst += 2;
        while (*dst++ != 0) {
        }
    } while (time >= 0);
    free(copy);
}

/* Counts visible lines and finds the widest line (in console pixels) in a converted caption entry
 * ({0x01, ~half} text [\n {0x01, ~half} text ...]). Returns 0 when empty or whitespace-only. */
static int caption_visible_lines(const char *text, int *max_half_out) {
    const unsigned char *p = (const unsigned char *)text;
    int lines = 0;
    int has_visible = 0;
    int max_half = 0;

    if (max_half_out != 0)
        *max_half_out = 0;
    if (p == 0 || *p == 0)
        return 0;
    for (;;) {
        int half = 0;
        if (p[0] == 1 && p[1] != 0) {
            half = (int)(unsigned char)(~p[1]);
            if (half > max_half)
                max_half = half;
            p += 2;
        }
        lines++;
        while (*p != 0 && *p != '\n') {
            if (*p > ' ')
                has_visible = 1;
            p++;
        }
        if (*p == 0)
            break;
        p++;
    }
    if (max_half_out != 0)
        *max_half_out = max_half;
    return has_visible ? lines : 0;
}

extern void x1_nmlModelDirectDraw(int mode, void (*draw)(void *user), void *user);

typedef struct CaptionBandDraw {
    int left_x;
    int right_x;
    int core_top;
    int core_bottom;
    int fade_x;
    int fade_y;
    int opacity_pct;
} CaptionBandDraw;

static CaptionBandDraw captionBandDraw;

static void caption_band_emit(void *user) {
    const CaptionBandDraw *band = (const CaptionBandDraw *)user;
    x1_movie_draw_caption_band(band->left_x, band->right_x, band->core_top, band->core_bottom, band->fade_x,
                               band->fade_y, band->opacity_pct);
}

/* Draws the active cutscene caption; when mod.toml enables caption_background, places a centered
 * soft-edged dark band over the NTSC-U burnt-in subtitle zone (Y 345..396) and vertically centers
 * the caption lines inside it. */
static void caption_draw(const char *text) {
    int opacity;
    int lines;
    int max_half;
    int half_core;
    int core_top;
    int core_bottom;
    int cap_y;

    if (text == 0)
        return;
    opacity = x1_movie_caption_background();
    if (opacity <= 0) {
        x1_xglFontPrint(MOVIE_CAPTION_X, MOVIE_CAPTION_Y, MOVIE_TEXT_WHITE, x1_movieCaptionControl);
        x1_xglFontPrintDirect((char *)text);
        return;
    }
    lines = caption_visible_lines(text, &max_half);
    if (lines <= 0)
        return;
    /* Cover the NTSC-U burnt-in subtitle title-safe span (368 px wide, x = 72..440) and widen if
     * the replacement caption line itself is wider. */
    half_core = max_half + 10;
    if (half_core < 184)
        half_core = 184;
    if (half_core > 240)
        half_core = 240;
    if (lines == 1) {
        core_top = 345;
        core_bottom = 394;
        cap_y = 358;
    } else if (lines == 2) {
        core_top = 345;
        core_bottom = 394;
        cap_y = 345;
    } else {
        core_top = 326;
        core_bottom = 402;
        cap_y = 330;
    }
    captionBandDraw.left_x = 256 - half_core;
    captionBandDraw.right_x = 256 + half_core;
    captionBandDraw.core_top = core_top;
    captionBandDraw.core_bottom = core_bottom;
    captionBandDraw.fade_x = 32;
    captionBandDraw.fade_y = 12;
    captionBandDraw.opacity_pct = opacity;
    x1_nmlModelDirectDraw(5, caption_band_emit, &captionBandDraw);
    x1_xglFontPrint(MOVIE_CAPTION_X, cap_y, MOVIE_TEXT_WHITE, x1_movieCaptionControl);
    x1_xglFontPrintDirect((char *)text);
}

/* Plays the movie name with its caption track. Handles pause (START), skip and replay, and the skip-all combo. */
void x1_GameMpeg2Play(char *name, int mode) {
    XglMovieInfo mpeg;
    char *text;
    unsigned char *x1_cursor;
    char *src;
    char *dst;
    int size;
    int status;
    int replay;
    int time;
    unsigned int pad;
    int separator;
    char next;
    int pass;
    int paced;
    float fraction;
    ZstepPiece pieces[2];
    int count;

    if (!(x1_GameLoopState.flags & MOVIE_FLAG_SKIP_ALL)) {
        x1_xglRenderClearDepth();
        x1_xglSoundStreamStop(0);
        x1_nmlModelSendSignalMovieStart();
        /* Each pass plays the file once; a REPLAY press on the seek-error screen repeats it. */
        do {
            replay = 0;
            text = x1_GameResourceGetFreeAddr();
            separator = '.';
            src = name;
            dst = text;
            if (*src != 0) {
                if (*src == separator) {
                    dst[0] = '.';
                    dst[1] = 'c';
                    dst[2] = 'a';
                    dst[3] = 'p';
                    dst[4] = 0;
                } else {
                    do {
                        *dst = *src;
                        src++;
                        dst++;
                        next = *src;
                    } while (next != 0 && next != separator);
                    if (next != 0) {
                        *dst = next;
                        dst[1] = 'c';
                        dst[2] = 'a';
                        dst[3] = 'p';
                        dst[4] = 0;
                    }
                }
            }
            /* Read the caption file into text and convert it; a failed or empty read leaves size 0. */
            size = x1_xglCdReadFile(text, text, 0, 0);
            if (size <= 0) {
                size = 0;
            } else {
                caption_convert(text, size);
            }
            x1_xglMpeg2InfoInit2(&mpeg, text + ((size + 63) & ~63), MOVIE_MPEG_CD_RING_SIZE);
            if (size == 0) {
                text = 0;
            }
            if (x1_xglMpeg2Open(&mpeg, name) >= 0) {
                x1_GameLoopState.status = MOVIE_INPUT_DELAY;
                /* PORT: a replacement movie (a mod's form) shows its pictures at its own rate also on the frames
                 * between two logic frames, when the picture rate is above the logic rate. */
                paced = x1_xglMpeg2Paced(&mpeg);
                fraction = 0.0f;
                /* Play frames and print the caption due at the current frame. A negative status is a seek error; a
                 * positive one ends the movie. */
                for (;;) {
                    x1_freecam_movie_frame(); /* PORT: no world for the free camera (x1_freecam.h) */
                    if (paced) {
                        count = x1_xglStepPieces(pieces);
                        if (!pieces[count - 1].tick) {
                            fraction += pieces[0].dt + (count > 1 ? pieces[1].dt : 0.0f);
                            x1_xglMpeg2Show(&mpeg, fraction);
                            if (text != 0) {
                                caption_draw(text);
                            }
                            x1_xglSleepFrame();
                            continue;
                        }
                        fraction = pieces[count - 1].dt < 1.0f ? pieces[count - 1].dt : 0.0f;
                    }
                    status = x1_xglMpeg2Play(&mpeg);
                    if (paced && status == 0 && fraction > 0.0f)
                        x1_xglMpeg2Show(&mpeg, fraction);
                    if (text != 0) {
                        x1_cursor = (unsigned char *)text;
                        while (*x1_cursor++ != 0) {
                        }
                        time = x1_cursor[0] + (x1_cursor[1] << 8);
                        if (time >= 0 && mpeg.mpeg.frameCount >= time) {
                            text = (char *)(x1_cursor + 2);
                        }
                        caption_draw(text);
                    }
                    if (status < 0) {
                        x1_xglRenderCopyDisp2Draw();
                        for (pass = 0; pass < 2; pass++) {
                            x1_xglFontPrint(MOVIE_SEEK_ERROR_X, MOVIE_SEEK_ERROR_Y, MOVIE_TEXT_WHITE,
                                            x1_text(X1_TEXT_MAIN_MOVIE_SEEK_ERROR_TEXT));
                            x1_GamePauseDispBG();
                            x1_xglSleep();
                        }
                        x1_PartyTimePauseStart();
                        for (;;) {
                            if (x1_PadData.half_2a & PAD_BUTTON_SKIP) {
                                movie_skip(&mode);
                                break;
                            }
                            if (x1_PadData.half_2a & PAD_BUTTON_REPLAY) {
                                replay = 1;
                                break;
                            }
                            x1_xglSleep();
                        }
                        x1_PartyTimePauseEnd();
                        break;
                    }
                    if (status > 0) {
                        break;
                    }
                    /* Pad input is ignored while input_delay counts down; START opens the pause screen. */
                    if (x1_GameLoopState.status != 0) {
                        x1_GameLoopState.status--;
                    } else if (x1_PadData.half_2a & PAD_BUTTON_START) {
                        x1_GameLoopState.status = MOVIE_INPUT_DELAY;
                        if ((x1_PadData.half_28 & PAD_COMBO_ABORT) == PAD_COMBO_ABORT) {
                            x1_GameLoopState.flags |= MOVIE_FLAG_SKIP_ALL;
                            break;
                        }
                        /* Pause screen: SKIP skips the movie, START resumes it. */
                        x1_xglSoundEffectNormalDirect(MOVIE_SE_PAUSE);
                        x1_sRender.scene_disabled = 1;
                        x1_xglRenderCopyDisp2Draw();
                        x1_GamePauseDispKeep();
                        x1_GamePauseDispEvent();
                        x1_xglSleep();
                        x1_GamePauseDispEvent();
                        x1_xglSleep();
                        x1_PartyTimePauseStart();
                        for (;;) {
                            pad = x1_PadData.half_2a;
                            if (pad & PAD_BUTTON_SKIP) {
                                movie_skip(&mode);
                                break;
                            }
                            if (x1_GameLoopState.status != 0) {
                                x1_GameLoopState.status--;
                            } else if (pad & PAD_BUTTON_START) {
                                /* START resumes without skipping the movie. */
                                goto finish_movie_pause;
                            }
                            x1_GamePauseDispFollow();
                            x1_xglSleep();
                        }
                    finish_movie_pause:
                        x1_PartyTimePauseEnd();
                        x1_xglSoundEffectNormalDirect(MOVIE_SE_PAUSE);
                        x1_sRender.scene_disabled = 0;
                        x1_GameLoopState.status = MOVIE_INPUT_DELAY;
                        /* Leaving the pause with SKIP ends the movie, with a longer input delay. */
                        if (x1_PadData.half_2a & PAD_BUTTON_SKIP) {
                            x1_GameLoopState.status = MOVIE_INPUT_DELAY_AFTER_SKIP;
                            break;
                        }
                        x1_xglSoundStreamMute();
                    }
                    if (paced)
                        x1_xglSleepFrame();
                    else
                        x1_xglSleep();
                }
                x1_xglMpeg2Close(&mpeg);
            }
        } while (replay != 0);
        x1_xglRenderCopyDisp2Draw();
        x1_nmlModelSendSignalMovieFinish(mode);
        x1_xglSleep();
    }
}

/*
 * Allocates the movie buffers for size bytes of source data and resets the state of the
 * scene movie: a looping movie without transparency, drawn opaque.
 *
 * The original used the first part of the block as the ring of the disc stream and the
 * two areas behind it for its transfer packets. The movie module has its own memory, so
 * the block is only kept for the resource system's accounting of the scene.
 */
void x1_GameMovieInit(int size) {
    unsigned int span;
    unsigned char *buffer;

    span = size * 2;
    buffer = x1_GameResourceAlloc(span + 0x10000);
    x1_xglMovieInfoInit(&mi);
    mi.source = (XglMovieSourceHeader *)buffer;
    buffer += span;
    mi.imageAddress[0] = buffer;
    buffer += MOVIE_DISPLAY_BUFFER_SIZE;
    mi.loop = 1;
    mi.sourceSize = size;
    mi.imageAddress[1] = buffer;
    mi.transMode = MOVIE_TRANS_BUFFER_0;
    mi.threshold1 = 0;
    mi.threshold0 = 0;
    x1_GameMovieAlpha = (char)MOVIE_ALPHA_OPAQUE;
    x1_GameMovieTransparent = MOVIE_TRANSPARENCY_OFF;
}
