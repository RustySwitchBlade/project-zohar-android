#include "common.h"
#include "shared.h"
#include "main/moviePlayer.h"
#include "main/xgl_cd.h"
#include "main/xgl_thread.h"
#include "x3_files.h"
#include "x3_frame.h"
#include "x3_picture.h"
#include "x3_sound.h"
#include "engine/zgs_sound_clock.h"
#include "zohar/zlog.h"
#include "zohar/zv.h"

/*
 * Playback of the movies (.sfd files).
 *
 * The original handed a movie file to a movie library that read it from the disc, decoded its pictures and played
 * its sound, and this file built a chain that uploaded each picture the library had ready, 16x16 block by block, to
 * the page shown, at the record's origin. Here the pictures come from the video service (zohar/zv.h) and go into an
 * image of the render services that is drawn at the record's origin.
 *
 * The game calls moviePlayerUpdate once a frame. The library showed a new picture when its time came. Here the frames
 * that passed since the start give the picture that is due, by the rate the movie states and the rate of the game's
 * frames.
 *
 * The movie's sound. A movie file carries it as an ADX stream and, with the Dolby Digital option, as an AC-3 stream.
 * The original played the ADX stream through its movie library at the volume of the game's volume curve, and with the
 * option on it set no volume and the AC-3 stream went to the console's digital output. The port has no digital output
 * and plays the ADX stream in both cases, at full volume with the option on. The bytes of the stream are read out of
 * the file by the video service and fed to the movie's stream player of the sound system (x3_sound.h), which decodes
 * them. The sound starts with the first picture, holds with the pause and stops with the close, and the movie ends
 * when the pictures and the sound are both done. While the sound plays, the frame clock follows the sound that the
 * voice bank has mixed (engine/zgs_sound_clock.h).
 */

/* The game's frames in a thousand seconds (59.94 a second), the unit the pictures are timed in. */
#define MOVIE_GAME_FRAMES_PER_1000_SECONDS 59940

#define MOVIE_PATH_MAX 256

/* The original drawing space. */
#define MOVIE_SCREEN_WIDTH 512
#define MOVIE_SCREEN_HEIGHT 448

/* The audio stream of the movie files that holds ADX. */
#define MOVIE_ADX_STREAM 0xC0
/* The sound is kept this far ahead of its output (bytes of the ADX stream, about 0.6 seconds), and read in pieces. */
#define MOVIE_SOUND_AHEAD 32768
#define MOVIE_SOUND_PIECE 4096
/* Game frames the end of a movie waits for its sound at the most (4 seconds). */
#define MOVIE_SOUND_END_FRAMES 240
/* The sound of a replacement movie, 48 kHz stereo frames of four bytes: kept about 0.6 seconds ahead of its output as
 * the ADX stream is, and read in pieces of 1024 frames. */
#define MOVIE_PCM_AHEAD (28800 * 4)
#define MOVIE_PCM_PIECE 1024
/* A game frame in microseconds: 1001000000 / 60000. */
#define MOVIE_FRAME_MICROSECONDS_NUM 1001000000LL
#define MOVIE_FRAME_MICROSECONDS_DEN 60000LL
/* The rate of the game's own movies, 30000 / 1001 pictures a second, in which the caption times count. */
#define MOVIE_CAPTION_RATE_NUM 30000LL
#define MOVIE_CAPTION_RATE_DEN 1001LL

/* The full level of a movie's sound. */
#define MOVIE_VOLUME_MAX 0x7F

struct MoviePlayer {
    ZvMovie *movie;
    ZrImage *image;
    int width;
    int height;
    int rate_num; /* pictures in rate_den seconds */
    int rate_den;
    int64_t frames;   /* game frames played since the start of the file */
    int64_t pictures; /* pictures taken */
    unsigned char paused;
    unsigned char ended;
    unsigned char failed;
    ZvSfdAudio *sound;   /* the movie's ADX stream, null for a movie without sound */
    X3SndStream *stream; /* the stream player it is fed to */
    unsigned char sound_fed;
    unsigned char sound_running;
    int end_frames; /* game frames spent after the last picture, waiting for the sound */
    /* A movie in place of the game's: the path's form (ZV_MOVIE_FORM) or a file of another kind at the path. Its
     * pictures come by their time and fit the picture by their display aspect, and its sound track is decoded and fed
     * to the stream player as frames. */
    unsigned char replacement;
    int aspect_num, aspect_den;
    ZvSound *track;
};

/* The game plays one movie at a time. */
static MoviePlayer moviePlayer;

/* The disc folder of the movie files (xgl_1.c). */
extern const char x3_gMoviePathPrefixText[];

const char *x3_gMoviePathPrefix = x3_gMoviePathPrefixText;

/* The size of the pictures the player is set up for (moviePlayerSetDimensions). */
unsigned short x3_moviePlayerWidth = 0;
unsigned short x3_moviePlayerHeight = 0;

int x3_seVolumeCurve(int level);

static int movie_log(void) {
    return zlog_channel("x3.movie");
}

/* Gives the stream player back. */
static void sound_close(MoviePlayer *player) {
    zgs_sound_clock_follow(player, 0, x3_snd_bank);
    if (player->sound != 0) {
        zv_sfd_audio_close(player->sound);
    }
    if (player->track != 0) {
        zv_sound_close(player->track);
    }
    if (player->stream != 0) {
        x3_snd_stream_destroy(player->stream);
    }
    player->sound = 0;
    player->track = 0;
    player->stream = 0;
}

/* Opens the movie's ADX stream, or a replacement's sound track, and its stream player. A movie without usable sound
 * plays silent. */
static void sound_open(MoviePlayer *player, const char *path, int extra_enabled, int volume) {
    struct ZfsFile *file = x3_xglCdOpenStream(path);
    ZvSfdAudio *sound = 0;
    ZvSound *track = 0;

    if (player->replacement) {
        track = zv_sound_open((ZfsFile *)file);
    } else if (file != 0) {
        sound = zv_sfd_audio_open((ZfsFile *)file, MOVIE_ADX_STREAM);
    }
    if (sound == 0 && track == 0) {
        zlog_write(movie_log(), player->replacement ? ZLOG_INFO : ZLOG_WARN, "the movie %s has no %s", path,
                   player->replacement ? "sound this build decodes" : "ADX sound stream");
        return;
    }
    player->stream = x3_snd_stream_create();
    if (player->stream != 0) {
        x3_snd_stream_set_group(player->stream, ZA_GROUP_MOVIES);
    }
    if (player->stream == 0 ||
        (track != 0 ? x3_snd_stream_start_pcm(player->stream) : x3_snd_stream_start_fed(player->stream)) != 0) {
        zlog_write(movie_log(), ZLOG_WARN, "no stream player for the sound of %s", path);
        player->sound = sound;
        player->track = track;
        sound_close(player);
        return;
    }
    player->sound = sound;
    player->track = track;
    /* The pictures set the pace: the sound is held until the first one. */
    x3_snd_stream_pause(player->stream, 1);
    if (extra_enabled == 0) {
        x3_snd_stream_set_volume(player->stream, x3_seVolumeCurve(volume));
    }
}

/* Keeps the stream player supplied with the frames of a replacement's track. */
static void sound_feed_track(MoviePlayer *player) {
    int16_t piece[MOVIE_PCM_PIECE * 2];

    while (!player->sound_fed && x3_snd_stream_fed_pending(player->stream) < MOVIE_PCM_AHEAD) {
        int count = zv_sound_read(player->track, piece, MOVIE_PCM_PIECE);

        if (count > 0 && x3_snd_stream_feed(player->stream, piece, (size_t)count * 4) != 0) {
            count = -1;
        }
        if (count < MOVIE_PCM_PIECE) {
            x3_snd_stream_feed_end(player->stream);
            player->sound_fed = 1;
        }
    }
}

/* Keeps the stream player supplied with the sound's bytes. */
static void sound_feed(MoviePlayer *player) {
    unsigned char piece[MOVIE_SOUND_PIECE];

    if (player->track != 0) {
        sound_feed_track(player);
        return;
    }
    while (!player->sound_fed && x3_snd_stream_fed_pending(player->stream) < MOVIE_SOUND_AHEAD) {
        int count = zv_sfd_audio_read(player->sound, piece, sizeof(piece));

        if (count > 0 && x3_snd_stream_feed(player->stream, piece, (size_t)count) != 0) {
            count = -1;
        }
        if (count < (int)sizeof(piece)) {
            /* The end of the stream, or a read that failed: the sound ends there. */
            x3_snd_stream_feed_end(player->stream);
            player->sound_fed = 1;
        }
    }
}

/* Whether the sound has played to its end, or has none. */
static int sound_finished(MoviePlayer *player) {
    int state;

    if (player->stream == 0) {
        return 1;
    }
    state = x3_snd_stream_status(player->stream);
    return state == X3_SND_STREAM_PLAYEND || state == X3_SND_STREAM_ERROR || state == X3_SND_STREAM_STOP;
}

static void movie_close(MoviePlayer *player) {
    sound_close(player);
    if (player->movie != 0) {
        zv_close(player->movie);
    }
    if (player->image != 0) {
        x3_picture_release(player);
    }
    memset(player, 0, sizeof(*player));
}

/* Starts the movie file `name` on the player record: builds "<moviePathPrefix><name with / as \\>" and opens it.
 * Returns -1 when the file is missing or cannot be decoded, else 0.
 *
 * The original looked the file up and gave its library the place of the file on the disc ("lbn.sectors"). The port
 * opens the file by its path. */
int x3_moviePlayerStartFile(MoviePlayerRecord *player, const char *name) {
    char path[MOVIE_PATH_MAX];
    char form[MOVIE_PATH_MAX + 32];
    const char *opened;
    unsigned char head[4];
    ZvOpenParams params;
    struct ZfsFile *file;
    int64_t count;
    MoviePlayer *movie = player->handle;
    size_t prefix = strlen(x3_gMoviePathPrefix);
    size_t length = strlen(name);
    size_t i;

    if (movie == 0) {
        return -1;
    }
    movie_close(movie);
    if (prefix + length >= sizeof(path)) {
        return -1;
    }
    memcpy(path, x3_gMoviePathPrefix, prefix);
    for (i = 0; i <= length; i++) {
        path[prefix + i] = name[i] == '/' ? '\\' : name[i];
    }
    /* A mod's form of the movie plays in its place. */
    opened = zv_movie_form(x3_files_system(), path, form, sizeof(form)) ? form : path;
    file = x3_xglCdOpenStream(opened);
    if (file == 0) {
        return -1;
    }
    memset(head, 0, sizeof(head));
    if (zfs_size((ZfsFile *)file) >= (int64_t)sizeof(head)) {
        zfs_read((ZfsFile *)file, 0, head, sizeof(head));
    }
    /* The game's movies are system streams: anything else in their place is a replacement. */
    movie->replacement = opened == form || head[0] != 0 || head[1] != 0 || head[2] != 1 || head[3] != 0xBA;
    memset(&params, 0, sizeof(params));
    params.kind = ZV_KIND_AUTO;
    movie->movie = zv_open((ZfsFile *)file, &params);
    if (movie->movie == 0) {
        zlog_write(movie_log(), ZLOG_ERROR, "the movie %s cannot be decoded", opened);
        return -1;
    }
    if (movie->replacement && zv_display_aspect(movie->movie, &movie->aspect_num, &movie->aspect_den) != Z_OK) {
        movie->aspect_num = movie->aspect_den = 0;
    }
    if (zv_info(movie->movie, &movie->width, &movie->height, &movie->rate_num, &movie->rate_den, &count) != Z_OK ||
        movie->rate_num <= 0 || movie->rate_den <= 0) {
        zlog_write(movie_log(), ZLOG_ERROR, "the movie %s does not state its size and rate", path);
        movie_close(movie);
        return -1;
    }
    player->frame_stamp = -1;
    sound_open(movie, opened, player->extra_enabled, player->volume);
    return 0;
}

/* Takes the picture of a replacement due after this frame, by the pictures' own times. */
static void replacement_pictures(MoviePlayerRecord *player) {
    MoviePlayer *movie = player->handle;
    ZvPicture picture;
    const int64_t time = movie->frames * MOVIE_FRAME_MICROSECONDS_NUM / MOVIE_FRAME_MICROSECONDS_DEN;
    int result = zv_picture_at(movie->movie, time, &picture);

    movie->frames += x3_xglStepLoopFields();
    if (result == -1) {
        movie->ended = 1;
    } else if (result < -1) {
        zlog_write(movie_log(), ZLOG_ERROR, "the movie stops at picture %d with error %d", (int)movie->pictures, result);
        movie->failed = 1;
    } else if (result == 1) {
        movie->pictures++;
        movie->image = x3_picture_image(movie, picture.width, picture.height);
        if (movie->image != 0) {
            zr_image_set_movie(movie->image, true);
            zr_image_update(movie->image, picture.rgba);
        }
        player->frame_held = 1;
        /* The captions count in pictures of the game's own movies: the one that would start where this one does. */
        player->frame_stamp = (int)((picture.time * MOVIE_CAPTION_RATE_NUM + MOVIE_CAPTION_RATE_DEN * 500000) /
                                    (MOVIE_CAPTION_RATE_DEN * 1000000));
    }
}

/* Draws a replacement's picture as large as it fits the area of the game's picture (the record's origin and the size
 * the player was set up for) by its display aspect, black around it. */
static void replacement_draw(const MoviePlayerRecord *player) {
    const MoviePlayer *movie = player->handle;
    const int extend = x3_frame_picture_extend();
    const int x0 = -extend;
    const int x1 = MOVIE_SCREEN_WIDTH + extend;
    const int y0 = player->origin_y;
    const int y1 = player->origin_y + x3_moviePlayerHeight;
    int fit[4];

    zv_fit_picture(movie->aspect_num, movie->aspect_den, x0, y0, x1, y1, 4 * (x1 - x0) * MOVIE_SCREEN_HEIGHT,
                   3 * MOVIE_SCREEN_WIDTH * x3_moviePlayerHeight, fit);
    x3_picture_black(x0, y0, x1, y1);
    x3_picture_draw(movie->image, fit[0], fit[1], fit[2] - fit[0], fit[3] - fit[1], 0, 0);
}

/* One step of playback: takes the pictures that are due and draws the last one taken at the record's origin. Returns
 * 1 at the end of the movie, -1 on a playback error, 0 otherwise. */
int x3_moviePlayerUpdate(MoviePlayerRecord *player) {
    MoviePlayer *movie = player->handle;
    ZvPicture picture;
    int64_t due;
    int result;

    if (movie == 0 || movie->movie == 0) {
        return -1;
    }
    if (movie->replacement) {
        if (!movie->paused && !movie->ended && !movie->failed) {
            replacement_pictures(player);
        }
    } else if (!movie->paused && !movie->ended && !movie->failed) {
        /* The picture due after this frame: elapsed display fields * rate / field rate.
         * Full-screen movies run at 1 field/frame (59.94 Hz), while the title background movie runs
         * in the 2-field/frame (29.97 Hz) title loop. */
        due = movie->frames * 1000 * movie->rate_num / ((int64_t)movie->rate_den * MOVIE_GAME_FRAMES_PER_1000_SECONDS);
        movie->frames += x3_xglStepLoopFields();
        while (movie->pictures <= due) {
            result = zv_next_picture(movie->movie, &picture);
            if (result == -1) {
                movie->ended = 1;
                break;
            }
            if (result != 1) {
                zlog_write(movie_log(), ZLOG_ERROR, "the movie stops at picture %d with error %d", (int)movie->pictures,
                           result);
                movie->failed = 1;
                break;
            }
            movie->pictures++;
            if (movie->pictures > due) {
                movie->image = x3_picture_image(movie, picture.width, picture.height);
                if (movie->image != 0) {
                    zr_image_set_movie(movie->image, true);
                    zr_image_update(movie->image, picture.rgba);
                }
                player->frame_stamp = (int)picture.index;
                player->frame_width = (short)picture.width;
                player->frame_height = (short)picture.height;
                player->frame_held = 1;
            }
        }
    }
    if (player->frame_stamp >= 0 && movie->image != 0) {
        if (movie->replacement) {
            replacement_draw(player);
        } else {
            /* The picture went to the page shown, whose sides beside the 512 columns are black on a wider picture. */
            x3_picture_black_sides();
            x3_picture_draw(movie->image, player->origin_x, player->origin_y, player->frame_width, player->frame_height,
                            0, 0);
        }
    }
    if (movie->stream != 0) {
        sound_feed(movie);
        /* The sound starts with the first picture and holds while the movie does. */
        if (!movie->sound_running && player->frame_stamp >= 0) {
            movie->sound_running = 1;
            /* From here the frame clock follows the mixed sound, so that picture and sound cannot drift apart. */
            zgs_sound_clock_follow(movie, 1, x3_snd_bank);
        }
        x3_snd_stream_pause(movie->stream, movie->paused || !movie->sound_running);
    }
    if (movie->failed) {
        return -1;
    }
    if (movie->ended && !movie->paused) {
        /* The pictures are done. The movie ends when its sound has played, or soon after. */
        movie->end_frames += x3_xglStepLoopFields();
        return sound_finished(movie) || movie->end_frames > MOVIE_SOUND_END_FRAMES ? 1 : 0;
    }
    return movie->ended ? 1 : 0;
}

/* Pauses (value != 0) or resumes the player of the record. The original also uploaded the last picture again when it
 * resumed, which the port draws every frame anyway. */
int x3_moviePlayerPause(MoviePlayerRecord *player, int value) {
    if (player->handle == 0) {
        return 0;
    }
    player->handle->paused = value != 0;
    if (player->handle->stream != 0) {
        x3_snd_stream_pause(player->handle->stream, value != 0 || !player->handle->sound_running);
    }
    return 0;
}

/* Stops and closes the player of the record; returns 0. */
int x3_moviePlayerReleaseHandle(MoviePlayerRecord *player) {
    if (player->handle != 0) {
        movie_close(player->handle);
    }
    return 0;
}

/* Sets the movie size that the setup gives the record. */
void x3_moviePlayerSetDimensions(int width, int height) {
    x3_moviePlayerWidth = (unsigned short)width;
    x3_moviePlayerHeight = (unsigned short)height;
}

/* Bytes of the game's work memory that the setup asks for. The original's library took its work area and the upload
 * chain from it; the pictures here are the video service's, so the player takes none. */
int x3_movieRenderBufferBaseSize(void) {
    return 0;
}

/* Sets up a movie player record: default volume 0x7F, origin 0, no picture taken, the extra sound flag, the size
 * set by moviePlayerSetDimensions, and the player. Returns the cursor of the work memory, which the player does not
 * use (the original returned the first address past its work area and its upload chain). */
unsigned char *x3_moviePlayerSetupObject(MoviePlayerRecord *player, unsigned char *movieWorkArea, int extraEnabled) {
    player->volume = MOVIE_VOLUME_MAX;
    player->origin_y = 0;
    player->origin_x = 0;
    player->frame_held = 0;
    player->extra_enabled = (unsigned char)extraEnabled;
    player->frame_stamp = -1;
    player->frame_width = (short)x3_moviePlayerWidth;
    player->frame_height = (short)x3_moviePlayerHeight;
    movie_close(&moviePlayer);
    player->handle = &moviePlayer;
    return movieWorkArea;
}

/* Sets the movie size to 512 x 448. The original first started the console's picture decoder, which the video service
 * does not need. */
void x3_moviePlayerSetSize(void) {
    x3_moviePlayerWidth = 512;
    x3_moviePlayerHeight = 448;
}

/* The original started its movie library with the 59.94 frame rate. The video service needs no start. */
void x3_moviePlayerInit(void) {}

/* Ends the movie playback: the original cleared the vertical sync callback and shut its movie and stream libraries
 * down. */
void x3_moviePlayerTerminate(void) {
    movie_close(&moviePlayer);
}
