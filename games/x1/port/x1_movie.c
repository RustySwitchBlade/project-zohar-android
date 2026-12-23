/* Movies of the game on the video and render services, see x1_movie.h. */
#include "x1_movie.h"
#include "x1_files.h"
#include "x1_frame.h"
#include "x1_run_report.h"
#include "x1_sound_hw.h"

#include "engine/zgs_loaded.h"
#include "engine/zgs_sound_clock.h"
#include "zohar/za.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The game plays one movie at a time per player. The monitor units of a map add one each,
 * and a map has 64 units at most. */
#define MOVIE_SLOTS (64 + 8)
#define MOVIE_PATH_MAX 256
#define MOVIE_SIGNATURE "ipum"
/* The game's logic frames, one per call of a player: 30000 / 1001 a second. A replacement movie
 * shows the picture due at the time of the call. */
#define MOVIE_CALL_MICROSECONDS_NUM 1001000000LL
#define MOVIE_CALL_MICROSECONDS_DEN 30000LL
/* The sound of a replacement movie as the driver takes it: stereo blocks of the interleave, the
 * left channel's then the right's, each of 1024 / 16 blocks of 28 samples. */
#define MOVIE_SOUND_CHUNK_FRAMES (X1_MOVIE_SOUND_INTERLEAVE / ZA_BLOCK_BYTES * ZA_BLOCK_SAMPLES)

/* A movie has one of two decoders: the picture decoder of a picture stream or of a
 * replacement movie, or the reader of a program stream, which also hands out the sound. */
typedef struct Decoder {
    ZvMovie *pictures;
    ZvPss *stream;
} Decoder;

/* The sound of a replacement movie, decoded and encoded into the driver's blocks. */
typedef struct ReplacementSound {
    ZvSound *track;
    int tried;                /* the track was looked for */
    int ended;                /* the track gave its last frame */
    int32_t history[2][2];    /* the encoder's history of each channel */
    unsigned char chunk[2 * X1_MOVIE_SOUND_INTERLEAVE];
    int chunk_bytes, chunk_taken;
} ReplacementSound;

typedef struct Movie {
    const void *work; /* the key, null for a free slot */
    Decoder decoder;
    int has_sound; /* the program stream has sound for the stream voices */
    int sample_rate;
    /* A movie in place of the game's: the path's form (ZV_MOVIE_FORM) or a file of another kind
     * at the path. Its pictures are paced by their time, drawn whole, and its sound encoded. */
    int replacement;
    int aspect_num, aspect_den; /* its display aspect */
    int64_t calls;              /* pictures asked for since the start */
    ReplacementSound *sound;
    ZrImage *image;
    int width, height;    /* size of the image */
    int has_picture;      /* the image holds a decoded picture */
    unsigned char *alpha; /* the picture with the thresholds applied */
    char key[MOVIE_PATH_MAX];
    /* A movie opened from memory: the caller's bytes, read in place. */
    const void *memory;
    int64_t memory_size;
} Movie;

static Movie movies[MOVIE_SLOTS];

static int log_channel(void) {
    static int channel = -1;

    if (channel < 0)
        channel = zlog_channel("x1.movie");
    return channel;
}

static Movie *find(const void *work) {
    int index;

    if (work == 0)
        return 0;
    for (index = 0; index < MOVIE_SLOTS; index++) {
        if (movies[index].work == work)
            return &movies[index];
    }
    return 0;
}

static void close_decoder(Decoder *decoder) {
    if (decoder->pictures != 0)
        zv_close(decoder->pictures);
    if (decoder->stream != 0)
        zv_pss_close(decoder->stream);
    decoder->pictures = 0;
    decoder->stream = 0;
}

/* Fills info from an open decoder. head is the start of the movie's bytes. */
static void decoder_info(const Decoder *decoder, const char head[4], X1MovieInfo *info) {
    int64_t pictures = -1;

    memset(info, 0, sizeof(*info));
    if (decoder->stream != 0)
        zv_pss_info(decoder->stream, &info->width, &info->height, 0, 0, &pictures);
    else
        zv_info(decoder->pictures, &info->width, &info->height, 0, 0, &pictures);
    info->pictures = pictures < 0 || pictures > INT32_MAX ? -1 : (int)pictures;
    info->is_stream = memcmp(head, MOVIE_SIGNATURE, 4) == 0;
}

/* Opens the movie in memory with the picture decoder. Returns 0 or -1. */
static int open_memory_decoder(const void *data, int64_t size, Decoder *decoder, X1MovieInfo *info) {
    ZvOpenParams params;
    char head[4];

    decoder->pictures = 0;
    decoder->stream = 0;
    memset(head, 0, sizeof(head));
    if (size >= (int64_t)sizeof(head))
        memcpy(head, data, sizeof(head));
    memset(&params, 0, sizeof(params));
    params.kind = ZV_KIND_AUTO;
    decoder->pictures = zv_open_memory(data, size, &params);
    if (decoder->pictures == 0) {
        zlog_write(log_channel(), ZLOG_WARN, "a movie of %lld bytes in memory is not one this build decodes",
                   (long long)size);
        return -1;
    }
    if (info != 0)
        decoder_info(decoder, head, info);
    return 0;
}

/* Opens the file at key with the decoder of its kind: the movie's form when a mod holds one.
 * replacement receives whether the movie is not one of the game's own kinds. Returns 0 or -1. */
static int open_decoder(const char *key, Decoder *decoder, X1MovieInfo *info, int *replacement) {
    ZfsSystem *files = x1_files_system();
    ZfsFile *file;
    ZvOpenParams params;
    char head[4];
    bool form = false;

    decoder->pictures = 0;
    decoder->stream = 0;
    if (files == 0) {
        zlog_write(log_channel(), ZLOG_ERROR, "no file system is set, cannot open %s", key);
        return -1;
    }
    file = zv_open_movie_file(files, key, &form);
    if (file == 0)
        return -1;
    memset(head, 0, sizeof(head));
    if (zfs_size(file) >= (int64_t)sizeof(head))
        zfs_read(file, 0, head, sizeof(head));
    memset(&params, 0, sizeof(params));
    if (replacement != 0)
        *replacement = 0;
    /* Either decoder takes the file, also when it refuses it. */
    if (!form && zv_pss_probe(file)) {
        params.kind = ZV_KIND_PSS;
        decoder->stream = zv_pss_open(file, &params);
    } else {
        params.kind = ZV_KIND_AUTO;
        decoder->pictures = zv_open(file, &params);
        if (replacement != 0)
            *replacement = form || memcmp(head, MOVIE_SIGNATURE, 4) != 0;
    }
    if (decoder->pictures == 0 && decoder->stream == 0) {
        zlog_write(log_channel(), ZLOG_WARN, "%s is not a movie this build decodes", key);
        return -1;
    }
    if (info != 0) {
        decoder_info(decoder, head, info);
        /* A replacement's pictures come by their time: its count of pictures is not the players'. */
        if (replacement != 0 && *replacement)
            info->pictures = -1;
    }
    return 0;
}

/* ---- The sound of a replacement movie ----
 *
 * The track is decoded to 48 kHz stereo and encoded into the driver's blocks, in the layout of
 * the game's movies: 1024 bytes of the left channel, then 1024 of the right. The player hands the
 * bytes to the stream voices as it hands those of a program stream, so the sound plays, pauses
 * and ends as theirs, at the movie volume, and the frame clock follows it. */

static void sound_free(Movie *movie) {
    if (movie->sound == 0)
        return;
    zv_sound_close(movie->sound->track);
    free(movie->sound);
    movie->sound = 0;
}

/* Opens the track of the replacement on a handle of its own. Returns 1 when it has one. */
static int sound_open(Movie *movie) {
    ZfsSystem *files = x1_files_system();

    if (movie->sound != 0)
        return movie->sound->track != 0;
    movie->sound = calloc(1, sizeof(*movie->sound));
    if (movie->sound == 0 || files == 0)
        return 0;
    movie->sound->tried = 1;
    movie->sound->track = zv_sound_open(zv_open_movie_file(files, movie->key, 0));
    if (movie->sound->track == 0)
        zlog_write(log_channel(), ZLOG_INFO, "%s: the replacement movie has no sound this build decodes", movie->key);
    return movie->sound->track != 0;
}

/* Encodes the next chunk of both channels. Returns 0, or -1 when the track has ended. */
static int sound_encode_chunk(ReplacementSound *sound) {
    int16_t frames[MOVIE_SOUND_CHUNK_FRAMES * 2];
    int16_t samples[ZA_BLOCK_SAMPLES];
    int count;
    int channel, block, i;

    if (sound->ended)
        return -1;
    count = zv_sound_read(sound->track, frames, MOVIE_SOUND_CHUNK_FRAMES);
    if (count <= 0) {
        sound->ended = 1;
        return -1;
    }
    if (count < MOVIE_SOUND_CHUNK_FRAMES) {
        /* The last chunk ends in silence. */
        memset(frames + count * 2, 0, (size_t)(MOVIE_SOUND_CHUNK_FRAMES - count) * 2 * sizeof(int16_t));
        sound->ended = 1;
    }
    for (channel = 0; channel < 2; channel++) {
        for (block = 0; block < X1_MOVIE_SOUND_INTERLEAVE / ZA_BLOCK_BYTES; block++) {
            for (i = 0; i < ZA_BLOCK_SAMPLES; i++)
                samples[i] = frames[(block * ZA_BLOCK_SAMPLES + i) * 2 + channel];
            za_adpcm_encode_block(samples, 0,
                                  sound->chunk + channel * X1_MOVIE_SOUND_INTERLEAVE + block * ZA_BLOCK_BYTES,
                                  &sound->history[channel][0], &sound->history[channel][1]);
        }
    }
    sound->chunk_bytes = (int)sizeof(sound->chunk);
    sound->chunk_taken = 0;
    return 0;
}

/* Copies up to bytes bytes of the encoded sound. Returns the count. */
static int sound_read_encoded(ReplacementSound *sound, unsigned char *out, int bytes) {
    int done = 0;

    while (done < bytes) {
        int n;

        if (sound->chunk_taken >= sound->chunk_bytes && sound_encode_chunk(sound) != 0)
            break;
        n = sound->chunk_bytes - sound->chunk_taken;
        if (n > bytes - done)
            n = bytes - done;
        memcpy(out + done, sound->chunk + sound->chunk_taken, (size_t)n);
        sound->chunk_taken += n;
        done += n;
    }
    return done;
}

/* ---- The program stream movie opened last: its counters and the frame clock ---- */

static struct {
    const void *work; /* null once the movie is closed */
    X1MovieStreamStats stats;
} stream_state;

void x1_movie_clock_follow_sound(const void *work, int follow) {
    zgs_sound_clock_follow(work, follow, x1_sound_hw_bank);
}

int x1_movie_clock_follows_sound(void) {
    return zgs_sound_clock_following();
}

void x1_movie_stream_stats(X1MovieStreamStats *out) {
    *out = stream_state.stats;
    out->open = stream_state.work != 0;
}

/* Makes the image fit a picture of the given size. */
static int fit_image(Movie *movie, int width, int height) {
    const ZGameRunArgs *session = x1_frame_session();

    if (movie->image != 0 && movie->width == width && movie->height == height)
        return 0;
    if (movie->image != 0)
        zr_image_destroy(movie->image);
    free(movie->alpha);
    movie->alpha = 0;
    movie->image = 0;
    movie->has_picture = 0;
    movie->width = width;
    movie->height = height;
    if (width <= 0 || height <= 0 || session == 0 || session->render == 0)
        return -1;
    movie->image = zr_image_create(session->render, width, height);
    if (movie->image != 0)
        zr_image_set_movie(movie->image, true);
    return movie->image != 0 ? 0 : -1;
}

int x1_movie_open(const void *work, const char *path, X1MovieInfo *info) {
    Movie *movie;
    X1MovieInfo local;
    size_t length;
    size_t index;
    int slot;

    if (work == 0 || path == 0)
        return -1;
    x1_movie_close(work);
    length = strlen(path);
    if (length >= MOVIE_PATH_MAX) {
        zlog_write(log_channel(), ZLOG_WARN, "movie name of %u bytes is too long", (unsigned int)length);
        return -1;
    }
    movie = 0;
    for (slot = 0; slot < MOVIE_SLOTS; slot++) {
        if (movies[slot].work == 0) {
            movie = &movies[slot];
            break;
        }
    }
    if (movie == 0) {
        zlog_write(log_channel(), ZLOG_ERROR, "too many open movies, cannot open %s", path);
        return -1;
    }
    memset(movie, 0, sizeof(*movie));
    /* The name rules of the game's file layer (xglCdOpenFile). */
    if (path[0] == '\\') {
        memcpy(movie->key, path + 1, length);
    } else {
        memcpy(movie->key, path, length + 1);
        for (index = 0; index < length; index++) {
            if (movie->key[index] == '/')
                movie->key[index] = '\\';
        }
    }
    if (open_decoder(movie->key, &movie->decoder, &local, &movie->replacement) != 0) {
        x1_run_report_movie(movie->key, X1_RUN_MOVIE_FAILED);
        return -1;
    }
    movie->work = work;
    if (movie->replacement && zv_display_aspect(movie->decoder.pictures, &movie->aspect_num, &movie->aspect_den) != Z_OK)
        movie->aspect_num = movie->aspect_den = 0;
    x1_run_report_movie(movie->key, X1_RUN_MOVIE_OPENED);
    if (movie->decoder.stream != 0) {
        ZvPssAudioInfo sound;

        memset(&stream_state, 0, sizeof(stream_state));
        stream_state.work = work;
        /* The player relies on what every movie of the game has: stereo sound in the
         * driver's format with blocks of 1024 bytes. Anything else plays without sound. */
        if (zv_pss_audio_info(movie->decoder.stream, &sound) == Z_OK) {
            if (sound.format == ZV_PSS_AUDIO_FORMAT_ADPCM && sound.channels == 2 &&
                sound.interleave == X1_MOVIE_SOUND_INTERLEAVE && sound.sample_rate > 0) {
                movie->has_sound = 1;
                movie->sample_rate = (int)sound.sample_rate;
                stream_state.stats.sample_rate = movie->sample_rate;
            } else {
                zlog_write(log_channel(), ZLOG_WARN,
                           "%s: sound of format 0x%x with %u channels and interleave %u is not played", movie->key,
                           sound.format, sound.channels, sound.interleave);
            }
        }
    }
    /* A file that does not state its size gets its image with the first picture. */
    if (local.width > 0 && local.height > 0 && fit_image(movie, local.width, local.height) != 0) {
        zlog_write(log_channel(), ZLOG_ERROR, "no image for %s", movie->key);
        x1_movie_close(work);
        return -1;
    }
    if (info != 0)
        *info = local;
    return 0;
}

/* Whether the bytes at data are those of a file the game read whole that a mod has a movie form of:
 * key then receives the file's path. Without a form in any mod nothing is looked up. */
static int memory_form(const void *data, int64_t size, char *key, size_t key_size) {
    ZfsSystem *files = x1_files_system();
    char path[ZGS_LOADED_PATH_BYTES];
    char form[ZGS_LOADED_PATH_BYTES + 32];

    if (files == 0 || !zfs_has_extension(files, ".mkv", ZFS_OVERRIDE_PRIORITY))
        return 0;
    if (zgs_loaded_path(files, data, size < 64 ? (size_t)size : 64, path, sizeof(path)) != 0 ||
        !zv_movie_form(files, path, form, sizeof(form)))
        return 0;
    snprintf(key, key_size, "%s", path);
    return 1;
}

/* Takes a free slot of the table for work, or returns null. */
static Movie *take_slot(const void *work) {
    int slot;

    for (slot = 0; slot < MOVIE_SLOTS; slot++) {
        if (movies[slot].work == 0) {
            memset(&movies[slot], 0, sizeof(movies[slot]));
            return &movies[slot];
        }
    }
    (void)work;
    return 0;
}

int x1_movie_open_memory(const void *work, const void *data, int64_t size, X1MovieInfo *info) {
    Movie *movie;
    X1MovieInfo local;

    if (work == 0 || data == 0 || size <= 0)
        return -1;
    x1_movie_close(work);
    movie = take_slot(work);
    if (movie == 0) {
        zlog_write(log_channel(), ZLOG_ERROR, "too many open movies, cannot open a movie in memory");
        return -1;
    }
    /* The bytes of a file the game read whole: a mod's form of that file plays in their place. */
    if (memory_form(data, size, movie->key, sizeof(movie->key))) {
        if (open_decoder(movie->key, &movie->decoder, &local, &movie->replacement) != 0)
            return -1;
        movie->work = work;
        movie->memory = data;
        movie->memory_size = size;
        movie->replacement = 1;
        if (zv_display_aspect(movie->decoder.pictures, &movie->aspect_num, &movie->aspect_den) != Z_OK)
            movie->aspect_num = movie->aspect_den = 0;
        x1_run_report_movie(movie->key, X1_RUN_MOVIE_OPENED);
        if (local.width > 0 && local.height > 0 && fit_image(movie, local.width, local.height) != 0) {
            x1_movie_close(work);
            return -1;
        }
        if (info != 0)
            *info = local;
        return 0;
    }
    if (open_memory_decoder(data, size, &movie->decoder, &local) != 0)
        return -1;
    movie->work = work;
    movie->memory = data;
    movie->memory_size = size;
    snprintf(movie->key, sizeof(movie->key), "(%lld bytes in memory)", (long long)size);
    if (local.width > 0 && local.height > 0 && fit_image(movie, local.width, local.height) != 0) {
        zlog_write(log_channel(), ZLOG_ERROR, "no image for a movie in memory");
        x1_movie_close(work);
        return -1;
    }
    if (info != 0)
        *info = local;
    return 0;
}

void x1_movie_release_memory(const void *block, size_t size) {
    const unsigned char *start = block;
    int index;

    if (block == 0 || size == 0)
        return;
    for (index = 0; index < MOVIE_SLOTS; index++) {
        Movie *movie = &movies[index];
        const unsigned char *key = movie->work;
        const unsigned char *data = movie->memory;

        if (key == 0)
            continue;
        if ((key >= start && key < start + size) || (data != 0 && data >= start && data < start + size))
            x1_movie_close(movie->work);
    }
}

void x1_movie_release_all_memory(void) {
    int index;

    for (index = 0; index < MOVIE_SLOTS; index++) {
        if (movies[index].work != 0 && movies[index].memory != 0)
            x1_movie_close(movies[index].work);
    }
}

/* The alpha rule of the original's decoder, which marked dark pixels as transparent. */
static const unsigned char *apply_thresholds(Movie *movie, const unsigned char *rgba, int threshold0, int threshold1) {
    size_t count = (size_t)movie->width * (size_t)movie->height;
    size_t index;
    unsigned char *out;

    if (movie->alpha == 0)
        movie->alpha = malloc(count * 4);
    if (movie->alpha == 0)
        return rgba;
    out = movie->alpha;
    memcpy(out, rgba, count * 4);
    for (index = 0; index < count; index++, out += 4) {
        if (out[0] < threshold0 && out[1] < threshold0 && out[2] < threshold0)
            out[0] = out[1] = out[2] = out[3] = 0;
        else if (out[0] < threshold1 && out[1] < threshold1 && out[2] < threshold1)
            out[3] = 0x40;
    }
    return movie->alpha;
}

int x1_movie_next(const void *work, int threshold0, int threshold1, void *copy, int *index) {
    Movie *movie = find(work);
    ZvPicture picture;
    const unsigned char *pixels;
    int result;

    if (movie == 0 || (movie->decoder.pictures == 0 && movie->decoder.stream == 0))
        return Z_ERROR_INVALID_ARGUMENT;
    memset(&picture, 0, sizeof(picture));
    if (movie->replacement) {
        /* The picture due at this call's time. While it is the one shown already, the image keeps it. */
        const int64_t time = movie->calls * MOVIE_CALL_MICROSECONDS_NUM / MOVIE_CALL_MICROSECONDS_DEN;

        result = zv_picture_at(movie->decoder.pictures, time, &picture);
        if (result == 0 || result == 1) {
            movie->calls++;
            if (index != 0)
                *index = (int)(movie->calls - 1);
        }
        if (result == 0)
            return movie->has_picture ? 1 : Z_ERROR_INVALID_ARGUMENT;
    } else if (movie->decoder.stream != 0) {
        result = zv_pss_next_picture(movie->decoder.stream, &picture);
    } else {
        result = zv_next_picture(movie->decoder.pictures, &picture);
    }
    if (result != 1)
        return result;
    if (stream_state.work == work)
        stream_state.stats.pictures++;
    if (fit_image(movie, picture.width, picture.height) != 0)
        return Z_ERROR_INVALID_ARGUMENT;
    pixels = picture.rgba;
    if (threshold0 > 0 || threshold1 > 0)
        pixels = apply_thresholds(movie, pixels, threshold0, threshold1);
    zr_image_update(movie->image, pixels);
    movie->has_picture = 1;
    /* The caller's memory has the size of the game's movie: a replacement's pictures stay in the image. */
    if (copy != 0 && !movie->replacement)
        memcpy(copy, pixels, (size_t)picture.width * (size_t)picture.height * 4);
    if (index != 0 && !movie->replacement)
        *index = (int)picture.index;
    return 1;
}

int x1_movie_paced(const void *work) {
    Movie *movie = find(work);

    return movie != 0 && movie->replacement;
}

int x1_movie_show(const void *work, float fraction) {
    Movie *movie = find(work);
    ZvPicture picture;
    int64_t time;
    int result;

    if (movie == 0 || !movie->replacement || movie->calls <= 0)
        return Z_ERROR_INVALID_ARGUMENT;
    time = (movie->calls - 1) * MOVIE_CALL_MICROSECONDS_NUM / MOVIE_CALL_MICROSECONDS_DEN +
           (int64_t)(fraction * (float)MOVIE_CALL_MICROSECONDS_NUM / (float)MOVIE_CALL_MICROSECONDS_DEN);
    memset(&picture, 0, sizeof(picture));
    result = zv_picture_at(movie->decoder.pictures, time, &picture);
    if (result == 1) {
        if (fit_image(movie, picture.width, picture.height) != 0)
            return Z_ERROR_INVALID_ARGUMENT;
        zr_image_update(movie->image, picture.rgba);
        movie->has_picture = 1;
    }
    if (result < -1)
        return result;
    return movie->has_picture ? 1 : Z_ERROR_INVALID_ARGUMENT;
}

int x1_movie_rewind(const void *work) {
    Movie *movie = find(work);
    Decoder decoder;

    if (movie == 0)
        return -1;
    /* A fresh decoder on the same file or bytes. The image and its picture stay. */
    if (movie->memory != 0 && !movie->replacement) {
        if (open_memory_decoder(movie->memory, movie->memory_size, &decoder, 0) != 0)
            return -1;
    } else if (open_decoder(movie->key, &decoder, 0, 0) != 0) {
        return -1;
    }
    close_decoder(&movie->decoder);
    sound_free(movie);
    if (movie->replacement)
        movie->has_sound = 0;
    movie->decoder = decoder;
    movie->calls = 0;
    return 0;
}

void x1_movie_close(const void *work) {
    Movie *movie = find(work);

    if (movie == 0)
        return;
    x1_run_report_movie(movie->key, X1_RUN_MOVIE_CLOSED);
    x1_movie_clock_follow_sound(work, 0);
    if (stream_state.work == work)
        stream_state.work = 0;
    close_decoder(&movie->decoder);
    sound_free(movie);
    if (movie->image != 0)
        zr_image_destroy(movie->image);
    free(movie->alpha);
    memset(movie, 0, sizeof(*movie));
}

int x1_movie_sound_info(const void *work, X1MovieSound *out) {
    Movie *movie = find(work);

    /* The player of the full-screen movies asks: a replacement's track is looked for once, and the
     * movie then counts as the program stream movie that is open. */
    if (movie != 0 && movie->replacement && movie->sound == 0) {
        memset(&stream_state, 0, sizeof(stream_state));
        stream_state.work = work;
        if (sound_open(movie)) {
            movie->has_sound = 1;
            movie->sample_rate = ZV_SOUND_RATE;
            stream_state.stats.sample_rate = movie->sample_rate;
        }
    }
    if (movie == 0 || !movie->has_sound)
        return -1;
    if (out != 0) {
        out->sample_rate = movie->sample_rate;
        out->channels = 2;
    }
    return 0;
}

int x1_movie_sound_read(const void *work, void *out, int bytes) {
    Movie *movie = find(work);
    int count;

    if (movie == 0 || !movie->has_sound || out == 0 || bytes < 0)
        return Z_ERROR_INVALID_ARGUMENT;
    if (movie->sound != 0)
        count = sound_read_encoded(movie->sound, out, bytes);
    else
        count = zv_pss_read_audio(movie->decoder.stream, out, bytes, 0);
    if (stream_state.work == work) {
        if (count > 0)
            stream_state.stats.sound_read += count;
        if (count >= 0 && count < bytes)
            stream_state.stats.sound_ended = 1;
    }
    return count;
}

void x1_movie_sound_queued(const void *work, int bytes) {
    if (work != 0 && stream_state.work == work)
        stream_state.stats.sound_queued += bytes;
}

ZrImage *x1_movie_image(const void *work) {
    Movie *movie = find(work);

    return movie != 0 ? movie->image : 0;
}

int x1_movie_stream_open(void) {
    return stream_state.work != 0;
}

int x1_movie_open_count(void) {
    int index;
    int count = 0;

    for (index = 0; index < MOVIE_SLOTS; index++) {
        if (movies[index].work != 0)
            count++;
    }
    return count;
}

/* The sprite's state for the picture of movie. */
static void sprite_state(const Movie *movie, const X1MovieSprite *sprite, ZrState *state) {
    zr_state_default(state);
    state->blend = sprite->blend;
    state->fixed_alpha = sprite->fixed_alpha;
    state->depth_test = sprite->depth_greater ? ZR_DEPTH_GREATER : ZR_DEPTH_ALWAYS;
    state->depth_write = 0;
    if (sprite->alpha_greater) {
        state->alpha_test = ZR_ATEST_GREATER;
        state->alpha_ref = 0;
        state->alpha_fail = ZR_AFAIL_KEEP;
    }
    state->texture_function = ZR_TFX_MODULATE;
    state->texture_alpha = 1;
    state->filter_linear = sprite->linear;
    /* The original wrapped at the edge of the 512 pixel buffer. The image ends with the
     * picture, so the edge texels are held instead. */
    state->clamp_u = 1;
    state->clamp_v = 1;
    state->texture.kind = ZR_TEXTURE_IMAGE;
    state->texture.image = movie->image;
}

/* A black sprite over the corners, as the sides of a picture that a movie does not cover. */
static void draw_black(ZrFrame *frame, const X1MovieSprite *sprite, int x0, int y0, int x1, int y1) {
    ZrState plain;
    Zr2dVertex side[2];

    if (x1 <= x0 || y1 <= y0)
        return;
    zr_state_default(&plain);
    plain.depth_test = sprite->depth_greater ? ZR_DEPTH_GREATER : ZR_DEPTH_ALWAYS;
    plain.depth_write = 0;
    zr_2d_set_state(frame, &plain);
    memset(side, 0, sizeof(side));
    side[0].x = x0;
    side[0].y = y0;
    side[1].x = x1;
    side[1].y = y1;
    side[0].z = side[1].z = sprite->z;
    side[0].rgba = side[1].rgba = 0x80000000u;
    side[0].q = side[1].q = 1.0f;
    side[0].fog = side[1].fog = 255;
    zr_2d_sprite(frame, side);
}

/* A replacement movie shows its whole picture. A sprite over the whole original picture shows it
 * as large as it fits by its display aspect, over the wider picture too for a movie that replaces
 * the whole picture, with black around it when it is not blended; any other sprite shows it over
 * its corners. The texture holds the picture at its own size, so the renderer samples it at the
 * output's resolution. */
static void draw_replacement(const Movie *movie, const X1MovieSprite *sprite) {
    const int extend = x1_frame_picture_extend();
    /* Within a pixel: the original's sprites lie half a pixel off the picture's corners. */
    const int covers = sprite->x0 <= 16 && sprite->y0 <= 16 && sprite->x1 >= (ZR_GAME_WIDTH - 1) * 16 &&
                       sprite->y1 >= (ZR_GAME_HEIGHT - 1) * 16;
    const int opaque = sprite->blend == ZR_BLEND_NONE && !sprite->alpha_greater;
    const int whole = sprite->whole || (opaque && covers);
    ZrFrame *frame = x1_frame_current();
    ZrState state;
    Zr2dVertex corners[2];
    int area[4];
    int fit[4];

    if (frame == 0)
        return;

    area[0] = sprite->x0;
    area[1] = sprite->y0;
    area[2] = sprite->x1;
    area[3] = sprite->y1;
    fit[0] = area[0];
    fit[1] = area[1];
    fit[2] = area[2];
    fit[3] = area[3];
    if (covers) {
        /* The sprite's own corners, half a pixel off, widened to the wider picture. */
        if (whole) {
            area[0] = sprite->x0 - extend * 16;
            area[2] = sprite->x1 + extend * 16;
        }
        /* The original picture shows 4:3: the area's aspect is its share of that width. */
        zv_fit_picture(movie->aspect_num, movie->aspect_den, area[0], area[1], area[2], area[3],
                       4 * (area[2] - area[0]), 3 * ZR_GAME_WIDTH * 16, fit);
        if (whole) {
            draw_black(frame, sprite, area[0], area[1], fit[0], area[3]);
            draw_black(frame, sprite, fit[2], area[1], area[2], area[3]);
            draw_black(frame, sprite, fit[0], area[1], fit[2], fit[1]);
            draw_black(frame, sprite, fit[0], fit[3], fit[2], area[3]);
        }
    }
    memset(corners, 0, sizeof(corners));
    corners[0].x = fit[0];
    corners[0].y = fit[1];
    corners[1].x = fit[2];
    corners[1].y = fit[3];
    corners[1].s = 1.0f;
    corners[1].t = 1.0f;
    corners[0].q = corners[1].q = 1.0f;
    corners[0].z = corners[1].z = sprite->z;
    corners[0].rgba = corners[1].rgba = sprite->rgba;
    corners[0].fog = corners[1].fog = 255;
    sprite_state(movie, sprite, &state);
    zr_2d_set_state(frame, &state);
    zr_2d_sprite(frame, corners);
}

void x1_movie_draw(const void *work, const X1MovieSprite *sprite) {
    Movie *movie = find(work);
    ZrFrame *frame;
    ZrState state;
    Zr2dVertex corners[2];
    float texels_u = (float)sprite->texel_u / 16.0f;
    float texels_v = (float)sprite->texel_v / 16.0f;
    float share_u = 1.0f;
    float share_v = 1.0f;

    if (movie == 0 || movie->image == 0 || !movie->has_picture || texels_u <= 0.0f || texels_v <= 0.0f)
        return;
    if (movie->replacement) {
        draw_replacement(movie, sprite);
        return;
    }
    /* The part of the sprite that the picture covers. */
    if (texels_u > (float)movie->width) {
        share_u = (float)movie->width / texels_u;
        texels_u = (float)movie->width;
    }
    if (texels_v > (float)movie->height) {
        share_v = (float)movie->height / texels_v;
        texels_v = (float)movie->height;
    }
    memset(corners, 0, sizeof(corners));
    corners[0].x = sprite->x0;
    corners[0].y = sprite->y0;
    corners[1].x = sprite->x0 + (int)((float)(sprite->x1 - sprite->x0) * share_u);
    corners[1].y = sprite->y0 + (int)((float)(sprite->y1 - sprite->y0) * share_v);
    corners[1].s = texels_u / (float)movie->width;
    corners[1].t = texels_v / (float)movie->height;
    corners[0].q = corners[1].q = 1.0f;
    corners[0].z = corners[1].z = sprite->z;
    corners[0].rgba = corners[1].rgba = sprite->rgba;
    corners[0].fog = corners[1].fog = 255;

    zr_state_default(&state);
    state.blend = sprite->blend;
    state.fixed_alpha = sprite->fixed_alpha;
    state.depth_test = sprite->depth_greater ? ZR_DEPTH_GREATER : ZR_DEPTH_ALWAYS;
    state.depth_write = 0;
    if (sprite->alpha_greater) {
        state.alpha_test = ZR_ATEST_GREATER;
        state.alpha_ref = 0;
        state.alpha_fail = ZR_AFAIL_KEEP;
    }
    state.texture_function = ZR_TFX_MODULATE;
    state.texture_alpha = 1;
    state.filter_linear = sprite->linear;
    /* The original wrapped at the edge of the 512 pixel buffer. The image ends with the
     * picture, so the edge texels are held instead. */
    state.clamp_u = 1;
    state.clamp_v = 1;
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = movie->image;
    frame = x1_frame_current();
    if (frame == 0)
        return;
    if (x1_frame_picture_extend() != 0 &&
        (sprite->whole ||
         (sprite->blend == ZR_BLEND_NONE && !sprite->alpha_greater && sprite->x0 <= 16 && sprite->y0 <= 16 &&
          sprite->x1 >= (ZR_GAME_WIDTH - 1) * 16 && sprite->y1 >= (ZR_GAME_HEIGHT - 1) * 16))) {
        /* A movie that replaces the whole original picture keeps its shape in the middle of a
         * wider one, and the sides beside it are black. */
        const int extend = x1_frame_picture_extend();
        ZrState plain;
        Zr2dVertex side[2];
        int i;

        zr_state_default(&plain);
        plain.depth_test = state.depth_test;
        plain.depth_write = 0;
        zr_2d_set_state(frame, &plain);
        for (i = 0; i < 2; i++) {
            memset(side, 0, sizeof(side));
            side[0].x = (i == 0 ? -extend : ZR_GAME_WIDTH) * 16;
            side[1].x = (i == 0 ? 0 : ZR_GAME_WIDTH + extend) * 16;
            side[1].y = ZR_GAME_HEIGHT * 16;
            side[0].z = side[1].z = sprite->z;
            side[0].rgba = side[1].rgba = 0x80000000u;
            side[0].q = side[1].q = 1.0f;
            side[0].fog = side[1].fog = 255;
            zr_2d_sprite(frame, side);
        }
    }
    zr_2d_set_state(frame, &state);
    zr_2d_sprite(frame, corners);
}

int x1_movie_caption_background(void) {
    const ZGameRunArgs *session = x1_frame_session();
    int v;
    if (session == 0 || session->caption_background <= 0)
        return 0;
    v = session->caption_background;
    return v > 100 ? 100 : v;
}

static void emit_band_quad(Zr2dVertex *v, int x0, int x1, int y0, int y1, uint32_t c00, uint32_t c10, uint32_t c01,
                           uint32_t c11, int flip_diag) {
    int i;
    memset(v, 0, 6 * sizeof(Zr2dVertex));
    if (!flip_diag) {
        /* Diagonal (x0,y0)-(x1,y1) */
        v[0].x = x0; v[0].y = y0; v[0].rgba = c00;
        v[1].x = x1; v[1].y = y0; v[1].rgba = c10;
        v[2].x = x1; v[2].y = y1; v[2].rgba = c11;
        v[3].x = x0; v[3].y = y0; v[3].rgba = c00;
        v[4].x = x1; v[4].y = y1; v[4].rgba = c11;
        v[5].x = x0; v[5].y = y1; v[5].rgba = c01;
    } else {
        /* Diagonal (x1,y0)-(x0,y1) */
        v[0].x = x0; v[0].y = y0; v[0].rgba = c00;
        v[1].x = x1; v[1].y = y0; v[1].rgba = c10;
        v[2].x = x0; v[2].y = y1; v[2].rgba = c01;
        v[3].x = x1; v[3].y = y0; v[3].rgba = c10;
        v[4].x = x1; v[4].y = y1; v[4].rgba = c11;
        v[5].x = x0; v[5].y = y1; v[5].rgba = c01;
    }
    for (i = 0; i < 6; i++) {
        v[i].z = 0xF80000u;
        v[i].q = 1.0f;
        v[i].fog = 255;
    }
}

void x1_movie_draw_caption_band(int left_x, int right_x, int top_y, int bottom_y, int fade_x, int fade_y,
                                int opacity_pct) {
    ZrFrame *frame = x1_frame_current();
    ZrState state;
    Zr2dVertex verts[54];
    int xs[4], ys[4];
    uint32_t alpha;
    uint32_t grid[4][4];
    int count = 0;
    int ix, iy;

    if (frame == 0 || right_x <= left_x || bottom_y <= top_y || opacity_pct <= 0)
        return;
    if (opacity_pct > 100)
        opacity_pct = 100;
    if (fade_x < 0)
        fade_x = 0;
    if (fade_y < 0)
        fade_y = 0;

    alpha = (uint32_t)((opacity_pct * 128 + 50) / 100);
    if (alpha > 0x80u)
        alpha = 0x80u;

    xs[0] = (left_x - fade_x < 0 ? 0 : left_x - fade_x) * 16;
    xs[1] = (left_x < 0 ? 0 : left_x) * 16;
    xs[2] = (right_x > ZR_GAME_WIDTH ? ZR_GAME_WIDTH : right_x) * 16;
    xs[3] = (right_x + fade_x > ZR_GAME_WIDTH ? ZR_GAME_WIDTH : right_x + fade_x) * 16;

    ys[0] = (top_y - fade_y < 0 ? 0 : top_y - fade_y) * 16;
    ys[1] = (top_y < 0 ? 0 : top_y) * 16;
    ys[2] = (bottom_y > ZR_GAME_HEIGHT ? ZR_GAME_HEIGHT : bottom_y) * 16;
    ys[3] = (bottom_y + fade_y > ZR_GAME_HEIGHT ? ZR_GAME_HEIGHT : bottom_y + fade_y) * 16;

    for (iy = 0; iy < 4; iy++) {
        for (ix = 0; ix < 4; ix++) {
            int inside = (ix == 1 || ix == 2) && (iy == 1 || iy == 2);
            grid[iy][ix] = inside ? (alpha << 24) : 0u;
        }
    }

    for (iy = 0; iy < 3; iy++) {
        if (ys[iy + 1] <= ys[iy])
            continue;
        for (ix = 0; ix < 3; ix++) {
            int flip;
            if (xs[ix + 1] <= xs[ix])
                continue;
            /* Match corner diagonals symmetrically from the inner corner outward. */
            flip = (ix == 0 && iy == 2) || (ix == 2 && iy == 0);
            emit_band_quad(verts + count, xs[ix], xs[ix + 1], ys[iy], ys[iy + 1], grid[iy][ix], grid[iy][ix + 1],
                           grid[iy + 1][ix], grid[iy + 1][ix + 1], flip);
            count += 6;
        }
    }
    if (count == 0)
        return;

    zr_state_default(&state);
    state.blend = ZR_BLEND_NORMAL;
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.depth_write = 0;
    state.texture.kind = ZR_TEXTURE_NONE;
    zr_2d_set_state(frame, &state);
    zr_2d_triangles(frame, verts, count);
}
