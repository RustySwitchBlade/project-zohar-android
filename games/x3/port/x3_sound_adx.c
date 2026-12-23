/* The stream player of x3_sound.h: ADX streams decoded on the PC and fed to PCM stream inputs of
 * the bank, one input for each player.
 *
 * The same player as Episode II's (games/x2/port/x2_sound_adx.c), with what Episode III adds: more
 * players (the four sound slots of the game and the sound of movies), seamless lists of files, the
 * played time that the event audio sync and the battle captions read, and a tap on the played samples
 * for the face cut-ins of battle. The player is to become shared between the games later.
 *
 * An ADX file (formats/sound.md) is a big-endian header (0x8000, the offset of the "(c)CRI" mark,
 * encoding 3, 18-byte frames, 4 bits, channels, rate, sample count, high-pass cutoff, version,
 * and in version 4 headers that are long enough the loop fields), then frames of 18 bytes for each
 * channel, left and right alternating, each with a 16-bit scale header (13-bit scale - 1, or bit
 * 15 set for an end mark) and 32 four-bit samples, high nibble first, and an end mark 0x8001.
 *
 * A sample is nibble * scale plus a prediction from the two samples before it:
 *   (coefficient[0] * last + coefficient[1] * before) >> 12, limited to 16 bits,
 * with the coefficients from the cutoff c and the rate r:
 *   a = sqrt(2) - cos(2 pi c / r),  b = sqrt(2) - 1,  k = (a - sqrt((a + b)(a - b))) / b
 *   coefficient[0] = k * 8192,  coefficient[1] = -k * k * 4096, both rounded to the nearest.
 *
 * Files. A player reads its file through the game's file system in chunks, one asynchronous read
 * after the other, started and collected by x3_snd_update and the stream functions. It plays when
 * the whole file or a preroll of it is in memory; a player whose output catches up with the
 * reads plays silence until the next chunk is there. The decoder runs in the bank's pull callback,
 * on the thread that renders, under the bank's mutex. Reads are never waited for under that
 * mutex.
 *
 * Fed streams. A movie carries its ADX stream inside the movie file, and the movie player reads
 * it out with the pictures. Such a player is started without a file and the caller appends the
 * stream's bytes as it has them (x3_snd_stream_feed). It plays from a small preroll on, drops the
 * bytes it has decoded when more arrive, and ends at x3_snd_stream_feed_end or at the sample
 * count of its header. A fed stream does not loop. */
#include "x3_sound_internal.h"

#include "zohar/zlog.h"

#include <math.h>
#include <string.h>

#define ADX_SIGNATURE 0x8000
#define ADX_ENCODING_STANDARD 3
#define ADX_FRAME_SAMPLES 32
#define ADX_MIN_HEADER 0x14
#define ADX_LOOP_HEADER_END 0x38 /* a version 4 header with the loop fields reaches this far */
#define ADX_SCALE_END_MARK 0x8000
#define READ_CHUNK_BYTES (256u * 1024u)
#define PREROLL_BYTES (128u * 1024u)
#define FED_PREROLL_BYTES (4u * 1024u)
#define FED_TRIM_BYTES (64u * 1024u)
#define FED_MIN_CAPACITY (128u * 1024u)
#define VOLUME_FLOOR (-960) /* tenths of a decibel: at and below this the output is silent */
#define ADX_MONO_PAN_NUM 180 /* CRI constant-power center pan for mono ADX streams (180 / 255) */
#define ADX_MONO_PAN_DEN 255
#define RESAMPLE_ONE 0x10000u
#define PLAYLIST_PATH_BYTES 64

struct X3SndStream {
    uint32_t starts, sectors; /* for the achievements: the files started, and the sectors the one that plays is read up to */
    int index; /* the bank's PCM stream it feeds */
    bool taken;
    bool loop;
    bool paused;
    int state;
    int attenuation;

    /* The stream in memory. data is owned when it came from a file. */
    const uint8_t *data;
    uint8_t *owned;
    size_t size;
    size_t available; /* bytes at the start of data that are ready */
    /* A fed stream: available and the stream positions count from the first byte fed, and data
     * holds the bytes from fed_base on. */
    bool fed;
    size_t fed_base;
    size_t fed_capacity;
    /* A fed stream of 16-bit stereo frames at the output rate in place of ADX (the sound of a
     * replacement movie): position counts frames, and the bytes hold four per frame. */
    bool pcm;

    /* Reading. Touched only by the thread of x3_snd_update and the stream functions. */
    ZfsFile *file;
    ZfsJob *job;
    size_t job_offset;
    size_t job_bytes;

    X3AdxInfo info;
    bool info_ready;

    /* Decoding. */
    uint32_t position; /* next sample of each channel to decode */
    int16_t history[2][2];
    int16_t loop_history[2][2];
    bool loop_history_saved;
    uint32_t buffered_frame; /* the frame in frame_samples, or UINT32_MAX */
    int16_t frame_samples[2][ADX_FRAME_SAMPLES];
    int loops;

    /* Resampling to the output rate. */
    uint32_t step;  /* source samples per output frame, 16.16 */
    uint32_t phase; /* 16.16 */
    int16_t previous[2], current[2];
    int primed;

    /* Played time: output frames handed to the bank since the start. */
    uint64_t played_frames;
    /* The tap on the played samples. */
    X3SndStreamTap tap;
    int16_t tap_samples[X3_SND_TAP_SAMPLES];
    int tap_count;
    /* A seamless list of files. The entries stay until the list is reset. */
    char playlist[X3_SND_PLAYLIST_FILES][PLAYLIST_PATH_BYTES];
    int playlist_count;
    bool playlist_loop;
    bool seamless;       /* the player plays the list */
    int playlist_index;  /* the entry that plays */
    uint8_t *next_owned; /* the next entry, read whole, or null */
    size_t next_size;
    int next_index;
    /* Async prefetch of the next playlist entry (mirrors file/job above). */
    ZfsFile *next_file;
    ZfsJob *next_job;
    uint8_t *next_loading;
    size_t next_loading_size;
    int next_loading_index;
    uint8_t *retired;    /* an entry the list has passed, freed by x3_snd_update */
};

static X3SndStream streams[X3_SND_STREAMS];
static bool streams_mono;

static void volume_apply(X3SndStream *s);

static int log_channel(void) {
    static int channel = -1;

    if (channel < 0)
        channel = zlog_channel("x3.sound");
    return channel;
}

/* ---- The decoder ---- */

void x3_adx_coefficients(int cutoff, uint32_t rate, int16_t out[2]) {
    const double root2 = 1.41421356237309504880;
    double a;
    double b;
    double k;

    if (rate == 0) {
        out[0] = 0;
        out[1] = 0;
        return;
    }
    a = root2 - cos(2.0 * 3.14159265358979323846 * cutoff / rate);
    b = root2 - 1.0;
    k = (a - sqrt((a + b) * (a - b))) / b;
    out[0] = (int16_t)lrint(k * 8192.0);
    out[1] = (int16_t)lrint(-(k * k) * 4096.0);
}

int x3_adx_parse(const void *data, size_t size, X3AdxInfo *out) {
    const uint8_t *p = data;
    uint32_t mark;

    memset(out, 0, sizeof(*out));
    if (data == NULL || size < ADX_MIN_HEADER || x3_snd_be16(p) != ADX_SIGNATURE)
        return Z_ERROR_FORMAT;
    mark = x3_snd_be16(p + 2);
    out->data_offset = mark + 4;
    if (mark < 2 || out->data_offset > size || memcmp(p + mark - 2, "(c)CRI", 6) != 0)
        return Z_ERROR_FORMAT;
    if (p[4] != ADX_ENCODING_STANDARD || p[6] != 4 || p[5] < 3 || p[7] < 1 || p[7] > 2)
        return Z_ERROR_FORMAT;
    if (out->data_offset > 0x13 && (p[0x13] == 8 || p[0x13] == 9)) {
        zlog_write(log_channel(), ZLOG_ERROR, "an encrypted stream is not supported");
        return Z_ERROR_UNSUPPORTED;
    }
    out->frame_bytes = p[5];
    out->channels = p[7];
    out->rate = x3_snd_be32(p + 0x08);
    out->samples = x3_snd_be32(p + 0x0C);
    if (out->rate == 0)
        return Z_ERROR_FORMAT;
    x3_adx_coefficients(x3_snd_be16(p + 0x10), out->rate, out->coefficient);
    if (out->data_offset >= 0x20) {
        int c;

        for (c = 0; c < 2; c++) {
            out->history[c][0] = (int16_t)x3_snd_be16(p + 0x18 + c * 4);
            out->history[c][1] = (int16_t)x3_snd_be16(p + 0x1A + c * 4);
        }
    }
    if (p[0x12] == 4 && out->data_offset >= ADX_LOOP_HEADER_END && x3_snd_be32(p + 0x24) != 0) {
        uint32_t start = x3_snd_be32(p + 0x28);
        uint32_t end = x3_snd_be32(p + 0x30);

        if (start < end && end <= out->samples) {
            out->has_loop = 1;
            out->loop_start = start;
            out->loop_end = end;
        }
    }
    return Z_OK;
}

int x3_adx_decode_frame(const uint8_t *frame, int frame_bytes, const int16_t coefficient[2], int16_t history[2],
                        int16_t *out) {
    int raw_scale = x3_snd_be16(frame);
    int scale;
    int count = (frame_bytes - 2) * 2;
    int last = history[0];
    int before = history[1];
    int i;

    if (raw_scale & ADX_SCALE_END_MARK)
        return 1;
    scale = (raw_scale & 0x1FFF) + 1;
    if (count > ADX_FRAME_SAMPLES)
        count = ADX_FRAME_SAMPLES;
    for (i = 0; i < count; i++) {
        int byte = frame[2 + i / 2];
        int nibble = (i & 1) ? (byte & 0x0F) : (byte >> 4);
        int sample;

        if (nibble >= 8)
            nibble -= 16;
        sample = nibble * scale + ((coefficient[0] * last + coefficient[1] * before) >> 12);
        if (sample > 32767)
            sample = 32767;
        if (sample < -32768)
            sample = -32768;
        out[i] = (int16_t)sample;
        before = last;
        last = sample;
    }
    for (; i < ADX_FRAME_SAMPLES; i++)
        out[i] = (int16_t)last;
    history[0] = (int16_t)last;
    history[1] = (int16_t)before;
    return 0;
}

/* ---- Playing ---- */

typedef enum SourceResult { SOURCE_SAMPLE, SOURCE_END, SOURCE_WAIT } SourceResult;

static bool fully_read(const X3SndStream *s) {
    return s->available >= s->size;
}

/* The next sample of each channel at the stream's own rate. */
static SourceResult source_next(X3SndStream *s, int16_t out[2]) {
    const X3AdxInfo *info = &s->info;
    bool looping = s->loop && info->has_loop && !s->fed && !s->seamless;
    uint32_t frame;
    int c;

    if (s->pcm) {
        size_t offset = (size_t)s->position * 4;

        if (s->position >= info->samples)
            return SOURCE_END;
        if (offset + 4 > s->available)
            return fully_read(s) ? SOURCE_END : SOURCE_WAIT;
        offset -= s->fed_base;
        memcpy(out, s->data + offset, 4);
        s->position++;
        return SOURCE_SAMPLE;
    }
    if (looping && s->position == info->loop_end) {
        s->position = info->loop_start;
        memcpy(s->history, s->loop_history, sizeof(s->history));
        s->buffered_frame = UINT32_MAX;
        s->loops++;
    }
    if (s->position >= info->samples)
        return SOURCE_END;
    frame = s->position / ADX_FRAME_SAMPLES;
    if (frame != s->buffered_frame) {
        size_t frame_set = (size_t)info->frame_bytes * info->channels;
        size_t offset = info->data_offset + (size_t)frame * frame_set;

        if (offset + frame_set > s->available)
            return fully_read(s) ? SOURCE_END : SOURCE_WAIT;
        offset -= s->fed_base;
        /* The decoder's state at the frame where the loop starts, for the jump back. */
        if (looping && !s->loop_history_saved && frame == info->loop_start / ADX_FRAME_SAMPLES) {
            memcpy(s->loop_history, s->history, sizeof(s->history));
            s->loop_history_saved = true;
        }
        for (c = 0; c < info->channels; c++) {
            if (x3_adx_decode_frame(s->data + offset + (size_t)c * info->frame_bytes, info->frame_bytes,
                                    info->coefficient, s->history[c], s->frame_samples[c]) != 0)
                return SOURCE_END;
        }
        s->buffered_frame = frame;
    }
    out[0] = s->frame_samples[0][s->position % ADX_FRAME_SAMPLES];
    out[1] = info->channels == 2 ? s->frame_samples[1][s->position % ADX_FRAME_SAMPLES] : out[0];
    s->position++;
    return SOURCE_SAMPLE;
}

/* One output frame at 48 kHz. Linear interpolation for streams of another rate. */
static SourceResult output_next(X3SndStream *s, int16_t out[2]) {
    SourceResult result;

    if (s->step == RESAMPLE_ONE)
        return source_next(s, out);
    if (s->primed == 0) {
        result = source_next(s, s->previous);
        if (result != SOURCE_SAMPLE)
            return result;
        s->primed = 1;
    }
    if (s->primed == 1) {
        result = source_next(s, s->current);
        if (result == SOURCE_WAIT)
            return SOURCE_WAIT;
        if (result == SOURCE_END) {
            s->current[0] = s->previous[0];
            s->current[1] = s->previous[1];
        }
        s->primed = 2;
    }
    while (s->phase >= RESAMPLE_ONE) {
        int16_t next[2];

        result = source_next(s, next);
        if (result != SOURCE_SAMPLE)
            return result;
        s->previous[0] = s->current[0];
        s->previous[1] = s->current[1];
        s->current[0] = next[0];
        s->current[1] = next[1];
        s->phase -= RESAMPLE_ONE;
    }
    out[0] = (int16_t)(s->previous[0] + (((int32_t)s->current[0] - s->previous[0]) * (int32_t)(s->phase >> 1) >> 15));
    out[1] = (int16_t)(s->previous[1] + (((int32_t)s->current[1] - s->previous[1]) * (int32_t)(s->phase >> 1) >> 15));
    s->phase += s->step;
    return SOURCE_SAMPLE;
}

static void decode_reset(X3SndStream *s);

/* At the end of an entry of a seamless list: goes on with the next entry when it has been read.
 * Returns SOURCE_SAMPLE when it did, SOURCE_WAIT when the next entry is not there yet, SOURCE_END
 * when the list has no next entry. Under the lock. */
static SourceResult seamless_advance(X3SndStream *s) {
    X3AdxInfo info;

    if (!s->seamless)
        return SOURCE_END;
    if (s->next_owned == NULL) {
        bool more = s->playlist_index + 1 < s->playlist_count || (s->playlist_loop && s->playlist_count > 0);

        return more ? SOURCE_WAIT : SOURCE_END;
    }
    if (x3_adx_parse(s->next_owned, s->next_size, &info) != Z_OK) {
        zlog_write(log_channel(), ZLOG_ERROR, "stream player %d: entry %d of its list is not an ADX stream", s->index,
                   s->next_index);
        s->retired = s->next_owned;
        s->next_owned = NULL;
        return SOURCE_END;
    }
    s->retired = s->owned;
    s->owned = s->next_owned;
    s->data = s->owned;
    s->size = s->next_size;
    s->available = s->next_size;
    s->next_owned = NULL;
    s->playlist_index = s->next_index;
    s->info = info;
    s->info_ready = true;
    s->starts++; /* the next file of the list, for the achievements */
    s->sectors = (uint32_t)((s->size + 2047) / 2048);
    decode_reset(s);
    volume_apply(s);
    return SOURCE_SAMPLE;
}

/* Hands the tap a played sample of the left channel. */
static void tap_push(X3SndStream *s, int16_t sample) {
    if (s->tap == NULL)
        return;
    s->tap_samples[s->tap_count++] = sample;
    if (s->tap_count == X3_SND_TAP_SAMPLES) {
        s->tap_count = 0;
        s->tap(s->index, X3_SND_TAP_SAMPLES, s->tap_samples);
    }
}

/* The bank's pull callback. Runs in za_bank_render with the bank's mutex held. */
static int stream_pull(void *user, int16_t *stereo_out, int frames) {
    X3SndStream *s = user;
    int produced = 0;

    if (s->paused || (s->state != X3_SND_STREAM_PLAYING && s->state != X3_SND_STREAM_DECEND))
        return 0;
    if (s->state == X3_SND_STREAM_DECEND) {
        s->state = X3_SND_STREAM_PLAYEND;
        return 0;
    }
    while (produced < frames) {
        int16_t frame[2];
        SourceResult result = output_next(s, frame);

        if (result == SOURCE_END) {
            result = seamless_advance(s);
            if (result == SOURCE_SAMPLE)
                continue;
            if (result == SOURCE_END)
                s->state = X3_SND_STREAM_DECEND;
            break;
        }
        if (result == SOURCE_WAIT)
            break;
        if (streams_mono) {
            int16_t mean = (int16_t)(((int32_t)frame[0] + frame[1]) / 2);

            frame[0] = mean;
            frame[1] = mean;
        }
        stereo_out[produced * 2] = frame[0];
        stereo_out[produced * 2 + 1] = frame[1];
        produced++;
        s->played_frames++;
        tap_push(s, frame[0]);
    }
    return produced;
}

/* ---- Reading ---- */

static void decode_reset(X3SndStream *s) {
    s->position = 0;
    s->loops = 0;
    s->buffered_frame = UINT32_MAX;
    s->loop_history_saved = false;
    s->phase = 0;
    s->primed = 0;
    memcpy(s->history, s->info.history, sizeof(s->history));
    s->step = (uint32_t)(((uint64_t)s->info.rate << 16) / ZA_OUTPUT_RATE);
}

/* Moves the state forward once the header and enough data are there. Under the lock. */
static void state_advance(X3SndStream *s) {
    if (s->state != X3_SND_STREAM_DECINFO && s->state != X3_SND_STREAM_PREP)
        return;
    if (!s->info_ready) {
        size_t header_bytes = s->available;
        int result;

        if (s->available < ADX_MIN_HEADER || (s->available >= 4 && s->available < (size_t)x3_snd_be16(s->data + 2) + 4)) {
            if (fully_read(s)) {
                zlog_write(log_channel(), ZLOG_ERROR, "stream player %d: the file is not an ADX stream", s->index);
                s->state = X3_SND_STREAM_ERROR;
            }
            return;
        }
        result = x3_adx_parse(s->data, header_bytes, &s->info);
        if (result != Z_OK) {
            zlog_write(log_channel(), ZLOG_ERROR, "stream player %d: the file is not an ADX stream", s->index);
            s->state = X3_SND_STREAM_ERROR;
            return;
        }
        s->info_ready = true;
        /* A looped stream is read to its loop end, which its header gives in bytes at 0x34. */
        /* The loop end is at 0x34 of the header, which may not be in yet: the whole file then counts. */
        const bool loop_end_here = s->info.has_loop && s->loop && !s->fed && !s->seamless && s->available >= 0x38;
        const size_t bytes = loop_end_here ? x3_snd_be32(s->data + 0x34) : s->size;
        /* A fed stream of no known size has SIZE_MAX, which would wrap when rounded up. */
        s->sectors = bytes > SIZE_MAX - 2047 ? X3_SND_STREAM_SECTORS_UNKNOWN : (uint32_t)((bytes + 2047) / 2048);
        decode_reset(s);
        volume_apply(s);
        s->state = X3_SND_STREAM_PREP;
    }
    if (fully_read(s) || s->available >= s->info.data_offset + (s->fed ? FED_PREROLL_BYTES : PREROLL_BYTES))
        s->state = X3_SND_STREAM_PLAYING;
}

/* Collects a finished read and starts the next one. Called without the lock; never holds
 * the bank mutex across ZFS poll, release, open, read, or close. */
static void stream_read(X3SndStream *s) {
    int64_t done = 0;
    ZfsJob *job;
    ZfsFile *file;
    uint8_t *owned;
    size_t available;
    size_t size;
    int state;
    ZfsFile *file_to_close = NULL;

    x3_snd_lock();
    if (!s->taken) {
        x3_snd_unlock();
        return;
    }
    job = s->job;
    file = s->file;
    owned = s->owned;
    available = s->available;
    size = s->size;
    state = s->state;
    x3_snd_unlock();

    if (job != NULL) {
        int status = zfs_job_poll(job, &done);

        if (status == 0)
            return;
        zfs_job_release(job);
        x3_snd_lock();
        if (s->job == job)
            s->job = NULL;
        if (status < 0) {
            zlog_write(log_channel(), ZLOG_ERROR, "stream player %d: a read failed with error %d", s->index, status);
            s->state = X3_SND_STREAM_ERROR;
        } else if (s->taken && s->state != X3_SND_STREAM_STOP && s->state != X3_SND_STREAM_ERROR) {
            s->available = s->job_offset + s->job_bytes;
            state_advance(s);
        }
        job = s->job;
        file = s->file;
        owned = s->owned;
        available = s->available;
        size = s->size;
        state = s->state;
        x3_snd_unlock();
    }

    if (file != NULL && job == NULL) {
        if (available < size && state != X3_SND_STREAM_ERROR && state != X3_SND_STREAM_STOP) {
            size_t bytes = size - available;
            size_t offset = available;
            ZfsJob *next_job;

            if (bytes > READ_CHUNK_BYTES)
                bytes = READ_CHUNK_BYTES;
            next_job = zfs_read_async(file, (int64_t)offset, owned + offset, (int64_t)bytes);
            x3_snd_lock();
            if (next_job == NULL) {
                if (s->taken)
                    s->state = X3_SND_STREAM_ERROR;
                if (s->file == file) {
                    file_to_close = s->file;
                    s->file = NULL;
                }
            } else if (s->taken && s->file == file && s->owned == owned && s->job == NULL &&
                       s->state != X3_SND_STREAM_STOP && s->state != X3_SND_STREAM_ERROR) {
                s->job_offset = offset;
                s->job_bytes = bytes;
                s->job = next_job;
                next_job = NULL;
            }
            x3_snd_unlock();
            if (next_job != NULL) {
                zfs_job_cancel(next_job);
                zfs_job_release(next_job);
            }
        } else {
            x3_snd_lock();
            if (s->file == file) {
                file_to_close = s->file;
                s->file = NULL;
            }
            x3_snd_unlock();
        }
    }

    if (file_to_close != NULL)
        zfs_close(file_to_close);
}

/* Frees an entry the list has passed and asynchronously prefetches the next entry of a list once
 * the one that plays is in memory. Called without the lock; never blocks on ZFS I/O. */
static void playlist_service(X3SndStream *s) {
    uint8_t *retired;
    ZfsJob *next_job;
    ZfsFile *next_file;
    uint8_t *next_loading;
    size_t next_loading_size;
    int next_loading_index;
    int next = -1;
    char path[PLAYLIST_PATH_BYTES];

    x3_snd_lock();
    retired = s->retired;
    s->retired = NULL;
    next_job = s->next_job;
    next_file = s->next_file;
    next_loading = s->next_loading;
    next_loading_size = s->next_loading_size;
    next_loading_index = s->next_loading_index;
    if (next_job == NULL && next_file == NULL && next_loading == NULL && s->seamless && s->next_owned == NULL &&
        s->file == NULL && s->available >= s->size && s->state != X3_SND_STREAM_ERROR &&
        s->state != X3_SND_STREAM_STOP) {
        if (s->playlist_index + 1 < s->playlist_count)
            next = s->playlist_index + 1;
        else if (s->playlist_loop && s->playlist_count > 0)
            next = 0;
        if (next >= 0)
            memcpy(path, s->playlist[next], sizeof(path));
    }
    x3_snd_unlock();
    if (retired != NULL)
        zmem_free(retired);

    if (next_job != NULL) {
        int64_t done = 0;
        int status = zfs_job_poll(next_job, &done);

        if (status == 0)
            return;
        zfs_job_release(next_job);
        if (next_file != NULL)
            zfs_close(next_file);
        x3_snd_lock();
        if (s->next_job == next_job) {
            s->next_job = NULL;
            s->next_file = NULL;
            s->next_loading = NULL;
            if (status > 0 && s->seamless && s->next_owned == NULL) {
                s->next_owned = next_loading;
                s->next_size = next_loading_size;
                s->next_index = next_loading_index;
                next_loading = NULL;
            } else if (status < 0 && s->seamless) {
                /* A failed entry ends the list where it is. */
                s->playlist_count = s->playlist_index + 1;
                s->playlist_loop = false;
            }
        } else {
            next_loading = NULL;
        }
        x3_snd_unlock();
        if (next_loading != NULL)
            zmem_free(next_loading);
        return;
    }

    if (next < 0)
        return;
    {
        ZfsFile *file = x3_snd_open_file(path);
        int64_t bytes = file != NULL ? zfs_size(file) : -1;
        uint8_t *data = bytes > 0 && x3_snd.scope != NULL ? zmem_alloc(x3_snd.scope, (size_t)bytes, 16, "stream") : NULL;
        ZfsJob *job = NULL;

        if (data != NULL)
            job = zfs_read_async(file, 0, data, bytes);
        if (job == NULL) {
            if (file != NULL)
                zfs_close(file);
            if (data != NULL)
                zmem_free(data);
            x3_snd_lock();
            if (s->seamless) {
                /* A missing entry ends the list where it is. */
                s->playlist_count = s->playlist_index + 1;
                s->playlist_loop = false;
            }
            x3_snd_unlock();
            return;
        }
        x3_snd_lock();
        if (s->taken && s->seamless && s->next_owned == NULL && s->next_job == NULL) {
            s->next_file = file;
            s->next_job = job;
            s->next_loading = data;
            s->next_loading_size = (size_t)bytes;
            s->next_loading_index = next;
            file = NULL;
            job = NULL;
            data = NULL;
        }
        x3_snd_unlock();
        if (job != NULL) {
            zfs_job_cancel(job);
            zfs_job_release(job);
        }
        if (file != NULL)
            zfs_close(file);
        if (data != NULL)
            zmem_free(data);
    }
}

void x3_snd_streams_update(void) {
    int i;

    for (i = 0; i < X3_SND_STREAMS; i++) {
        bool taken;

        x3_snd_lock();
        taken = streams[i].taken;
        x3_snd_unlock();
        if (taken) {
            stream_read(&streams[i]);
            playlist_service(&streams[i]);
        }
    }
}

/* ---- Control ---- */

static void volume_apply(X3SndStream *s) {
    int32_t level;

    if (x3_snd.bank == NULL)
        return;
    if (s->attenuation >= 0)
        level = ZA_PCM_VOLUME_UNITY;
    else if (s->attenuation <= VOLUME_FLOOR)
        level = 0;
    else
        level = (int32_t)lrint(ZA_PCM_VOLUME_UNITY * pow(10.0, s->attenuation / 200.0));
    if (s->info_ready && s->info.channels == 1)
        level = (int32_t)((int64_t)level * ADX_MONO_PAN_NUM / ADX_MONO_PAN_DEN);
    za_pcm_stream_set_volume(x3_snd.bank, s->index, level, level);
}

X3SndStream *x3_snd_stream_create(void) {
    int i;

    if (x3_snd.bank == NULL)
        return NULL;
    x3_snd_lock();
    for (i = 0; i < X3_SND_STREAMS; i++) {
        X3SndStream *s = &streams[i];

        if (s->taken)
            continue;
        memset(s, 0, sizeof(*s));
        s->index = i;
        s->taken = true;
        s->state = X3_SND_STREAM_STOP;
        s->buffered_frame = UINT32_MAX;
        s->sectors = X3_SND_STREAM_SECTORS_UNKNOWN;
        volume_apply(s);
        za_pcm_stream_set_group(x3_snd.bank, i, ZA_GROUP_NONE);
        za_pcm_stream_set_pull(x3_snd.bank, i, stream_pull, s);
        x3_snd_unlock();
        return s;
    }
    x3_snd_unlock();
    return NULL;
}

void x3_snd_stream_set_group(X3SndStream *s, int group) {
    if (s != NULL && x3_snd.bank != NULL)
        za_pcm_stream_set_group(x3_snd.bank, s->index, group);
}

void x3_snd_stream_stop(X3SndStream *s) {
    ZfsJob *job;
    ZfsFile *file;
    uint8_t *owned;
    uint8_t *next_owned;
    ZfsJob *next_job;
    ZfsFile *next_file;
    uint8_t *next_loading;
    uint8_t *retired;

    if (s == NULL)
        return;
    x3_snd_lock();
    if (!s->taken) {
        x3_snd_unlock();
        return;
    }
    job = s->job;
    file = s->file;
    owned = s->owned;
    next_owned = s->next_owned;
    next_job = s->next_job;
    next_file = s->next_file;
    next_loading = s->next_loading;
    retired = s->retired;
    s->next_owned = NULL;
    s->next_job = NULL;
    s->next_file = NULL;
    s->next_loading = NULL;
    s->retired = NULL;
    s->seamless = false;
    s->playlist_index = 0;
    s->sectors = X3_SND_STREAM_SECTORS_UNKNOWN;
    s->played_frames = 0;
    s->tap_count = 0;
    s->job = NULL;
    s->file = NULL;
    s->owned = NULL;
    s->data = NULL;
    s->size = 0;
    s->available = 0;
    s->fed = false;
    s->fed_base = 0;
    s->fed_capacity = 0;
    s->pcm = false;
    s->info_ready = false;
    memset(&s->info, 0, sizeof(s->info));
    s->state = X3_SND_STREAM_STOP;
    decode_reset(s);
    volume_apply(s);
    x3_snd_unlock();
    /* The read may still write into the buffer until it is released. */
    if (job != NULL) {
        zfs_job_cancel(job);
        zfs_job_release(job);
    }
    if (file != NULL)
        zfs_close(file);
    if (next_job != NULL) {
        zfs_job_cancel(next_job);
        zfs_job_release(next_job);
    }
    if (next_file != NULL)
        zfs_close(next_file);
    if (owned != NULL)
        zmem_free(owned);
    if (next_owned != NULL)
        zmem_free(next_owned);
    if (next_loading != NULL)
        zmem_free(next_loading);
    if (retired != NULL)
        zmem_free(retired);
}

void x3_snd_stream_destroy(X3SndStream *s) {
    bool taken;

    if (s == NULL)
        return;
    x3_snd_lock();
    taken = s->taken;
    x3_snd_unlock();
    if (!taken)
        return;
    x3_snd_stream_stop(s);
    x3_snd_lock();
    if (x3_snd.bank != NULL)
        za_pcm_stream_set_pull(x3_snd.bank, s->index, NULL, NULL);
    s->taken = false;
    x3_snd_unlock();
}

void x3_snd_stream_destroy_all(void) {
    int i;

    for (i = 0; i < X3_SND_STREAMS; i++)
        x3_snd_stream_destroy(&streams[i]);
}

void x3_snd_streams_shutdown(void) {
    x3_snd_stream_destroy_all();
    x3_snd_lock();
    streams_mono = false;
    x3_snd_unlock();
}

void x3_snd_stream_set_loop(X3SndStream *s, int loop) {
    if (s == NULL)
        return;
    x3_snd_lock();
    if (s->taken)
        s->loop = loop != 0;
    x3_snd_unlock();
}

/* The bytes of an ADX stream in memory, from its header: the header and the frames of every channel. Returns 0 when
 * the header cannot be read. */
static size_t adx_size_from_header(const uint8_t *adx) {
    X3AdxInfo info;
    size_t header_bytes;
    size_t frames;

    if (x3_snd_be16(adx) != ADX_SIGNATURE)
        return 0;
    header_bytes = (size_t)x3_snd_be16(adx + 2) + 4;
    if (x3_adx_parse(adx, header_bytes, &info) != Z_OK || info.frame_bytes <= 0)
        return 0;
    frames = ((size_t)info.samples + ADX_FRAME_SAMPLES - 1) / ADX_FRAME_SAMPLES;
    return header_bytes + frames * (size_t)info.frame_bytes * (size_t)info.channels;
}

/* A size of 0 takes the size from the stream's header, as the original's stream library did for a stream in memory. */
int x3_snd_stream_start_memory(X3SndStream *s, const void *adx, size_t size) {
    int result;
    bool taken;

    if (s == NULL || adx == NULL)
        return Z_ERROR_INVALID_ARGUMENT;
    x3_snd_lock();
    taken = s->taken;
    x3_snd_unlock();
    if (!taken)
        return Z_ERROR_INVALID_ARGUMENT;
    if (size == 0)
        size = adx_size_from_header(adx);
    if (size == 0)
        return Z_ERROR_FORMAT;
    x3_snd_stream_stop(s);
    x3_snd_lock();
    if (!s->taken) {
        x3_snd_unlock();
        return Z_ERROR_INVALID_ARGUMENT;
    }
    s->starts++;
    s->sectors = X3_SND_STREAM_SECTORS_UNKNOWN;
    s->data = adx;
    s->size = size;
    s->available = size;
    s->state = X3_SND_STREAM_DECINFO;
    state_advance(s);
    result = s->state == X3_SND_STREAM_ERROR ? Z_ERROR_FORMAT : Z_OK;
    x3_snd_unlock();
    return result;
}

static int stream_start_file(X3SndStream *s, const char *path, bool seamless) {
    ZfsFile *file;
    int64_t bytes;
    uint8_t *buffer;
    ZfsJob *old_job;
    ZfsFile *old_file;
    uint8_t *old_owned;
    uint8_t *old_next_owned;
    ZfsJob *old_next_job;
    ZfsFile *old_next_file;
    uint8_t *old_next_loading;
    uint8_t *old_retired;
    bool taken;

    if (s == NULL)
        return Z_ERROR_INVALID_ARGUMENT;
    x3_snd_lock();
    taken = s->taken;
    x3_snd_unlock();
    if (!taken)
        return Z_ERROR_INVALID_ARGUMENT;
    x3_snd_stream_stop(s);
    x3_snd_lock();
    s->starts++;
    s->sectors = X3_SND_STREAM_SECTORS_UNKNOWN;
    x3_snd_unlock();
    file = x3_snd_open_file(path);
    bytes = file != NULL ? zfs_size(file) : -1;
    buffer = bytes > 0 && x3_snd.scope != NULL ? zmem_alloc(x3_snd.scope, (size_t)bytes, 16, "stream") : NULL;
    if (buffer == NULL) {
        if (file == NULL)
            zlog_write(log_channel(), ZLOG_WARN, "stream player %d: %s does not exist", s->index,
                       path != NULL ? path : "(null)");
        if (file != NULL)
            zfs_close(file);
        x3_snd_lock();
        if (s->taken)
            s->state = X3_SND_STREAM_ERROR;
        x3_snd_unlock();
        return file == NULL ? Z_ERROR_NOT_FOUND : Z_ERROR_OUT_OF_MEMORY;
    }
    x3_snd_lock();
    if (!s->taken) {
        x3_snd_unlock();
        zfs_close(file);
        zmem_free(buffer);
        return Z_ERROR_INVALID_ARGUMENT;
    }
    old_job = s->job;
    old_file = s->file;
    old_owned = s->owned;
    old_next_owned = s->next_owned;
    old_next_job = s->next_job;
    old_next_file = s->next_file;
    old_next_loading = s->next_loading;
    old_retired = s->retired;
    s->job = NULL;
    s->next_owned = NULL;
    s->next_job = NULL;
    s->next_file = NULL;
    s->next_loading = NULL;
    s->retired = NULL;
    s->file = file;
    s->owned = buffer;
    s->data = buffer;
    s->size = (size_t)bytes;
    s->available = 0;
    s->fed = false;
    s->fed_base = 0;
    s->fed_capacity = 0;
    s->pcm = false;
    s->info_ready = false;
    memset(&s->info, 0, sizeof(s->info));
    decode_reset(s);
    s->seamless = seamless;
    s->playlist_index = 0;
    s->played_frames = 0;
    s->tap_count = 0;
    s->state = X3_SND_STREAM_DECINFO;
    x3_snd_unlock();
    if (old_job != NULL) {
        zfs_job_cancel(old_job);
        zfs_job_release(old_job);
    }
    if (old_file != NULL)
        zfs_close(old_file);
    if (old_next_job != NULL) {
        zfs_job_cancel(old_next_job);
        zfs_job_release(old_next_job);
    }
    if (old_next_file != NULL)
        zfs_close(old_next_file);
    if (old_owned != NULL)
        zmem_free(old_owned);
    if (old_next_owned != NULL)
        zmem_free(old_next_owned);
    if (old_next_loading != NULL)
        zmem_free(old_next_loading);
    if (old_retired != NULL)
        zmem_free(old_retired);
    stream_read(s);
    return Z_OK;
}

int x3_snd_stream_start_file(X3SndStream *s, const char *path) {
    return stream_start_file(s, path, false);
}

uint32_t x3_snd_stream_file_sectors(X3SndStream *s, uint32_t *starts) {
    uint32_t sectors;

    if (s == NULL) {
        if (starts != NULL)
            *starts = 0;
        return X3_SND_STREAM_SECTORS_UNKNOWN;
    }
    x3_snd_lock();
    if (starts != NULL)
        *starts = s->starts;
    sectors = s->sectors;
    x3_snd_unlock();
    return sectors;
}

int x3_snd_stream_start_fed(X3SndStream *s) {
    bool taken;

    if (s == NULL)
        return Z_ERROR_INVALID_ARGUMENT;
    x3_snd_lock();
    taken = s->taken;
    x3_snd_unlock();
    if (!taken)
        return Z_ERROR_INVALID_ARGUMENT;
    x3_snd_stream_stop(s);
    x3_snd_lock();
    if (!s->taken) {
        x3_snd_unlock();
        return Z_ERROR_INVALID_ARGUMENT;
    }
    s->fed = true;
    s->size = SIZE_MAX;
    s->state = X3_SND_STREAM_DECINFO;
    x3_snd_unlock();
    return Z_OK;
}

int x3_snd_stream_start_pcm(X3SndStream *s) {
    bool taken;

    if (s == NULL)
        return Z_ERROR_INVALID_ARGUMENT;
    x3_snd_lock();
    taken = s->taken;
    x3_snd_unlock();
    if (!taken)
        return Z_ERROR_INVALID_ARGUMENT;
    x3_snd_stream_stop(s);
    x3_snd_lock();
    if (!s->taken) {
        x3_snd_unlock();
        return Z_ERROR_INVALID_ARGUMENT;
    }
    s->fed = true;
    s->pcm = true;
    s->size = SIZE_MAX;
    s->info.channels = 2;
    s->info.rate = ZA_OUTPUT_RATE;
    s->info.samples = UINT32_MAX;
    s->info_ready = true;
    decode_reset(s);
    volume_apply(s);
    s->state = X3_SND_STREAM_PREP;
    x3_snd_unlock();
    return Z_OK;
}

/* The first byte of the stream that is not decoded yet. Under the lock. */
static size_t fed_consumed(const X3SndStream *s) {
    if (s->pcm)
        return (size_t)s->position * 4;
    if (!s->info_ready)
        return 0;
    return s->info.data_offset + (size_t)(s->position / ADX_FRAME_SAMPLES) * s->info.frame_bytes * s->info.channels;
}

int x3_snd_stream_feed(X3SndStream *s, const void *bytes, size_t count) {
    size_t used;
    int result = Z_OK;

    if (s == NULL || (bytes == NULL && count != 0))
        return Z_ERROR_INVALID_ARGUMENT;
    x3_snd_lock();
    if (!s->taken || !s->fed) {
        x3_snd_unlock();
        return Z_ERROR_INVALID_ARGUMENT;
    }
    if (count == 0) {
        x3_snd_unlock();
        return Z_OK;
    }
    if (s->state == X3_SND_STREAM_STOP || s->state == X3_SND_STREAM_ERROR || s->size != SIZE_MAX) {
        x3_snd_unlock();
        return Z_ERROR_INVALID_ARGUMENT;
    }
    /* Drop what the decoder has passed. The header is parsed by then and never read again. */
    if (s->info_ready) {
        size_t keep = fed_consumed(s);

        if (keep > s->fed_base && keep - s->fed_base >= FED_TRIM_BYTES && keep <= s->available) {
            memmove(s->owned, s->owned + (keep - s->fed_base), s->available - keep);
            s->fed_base = keep;
        }
    }
    used = s->available - s->fed_base;
    if (used + count > s->fed_capacity) {
        size_t capacity = s->fed_capacity * 2;
        uint8_t *grown;

        if (capacity < used + count)
            capacity = used + count;
        if (capacity < FED_MIN_CAPACITY)
            capacity = FED_MIN_CAPACITY;
        grown = x3_snd.scope != NULL ? zmem_alloc(x3_snd.scope, capacity, 16, "stream") : NULL;
        if (grown == NULL) {
            s->state = X3_SND_STREAM_ERROR;
            result = Z_ERROR_OUT_OF_MEMORY;
        } else {
            if (used != 0)
                memcpy(grown, s->owned, used);
            if (s->owned != NULL)
                zmem_free(s->owned);
            s->owned = grown;
            s->data = grown;
            s->fed_capacity = capacity;
        }
    }
    if (result == Z_OK) {
        memcpy(s->owned + used, bytes, count);
        s->available += count;
        state_advance(s);
    }
    x3_snd_unlock();
    return result;
}

void x3_snd_stream_feed_end(X3SndStream *s) {
    if (s == NULL)
        return;
    x3_snd_lock();
    if (!s->taken || !s->fed) {
        x3_snd_unlock();
        return;
    }
    if (s->size == SIZE_MAX) {
        s->size = s->available;
        if (s->pcm)
            s->info.samples = (uint32_t)(s->available / 4);
        state_advance(s);
    }
    x3_snd_unlock();
}

size_t x3_snd_stream_fed_pending(X3SndStream *s) {
    size_t pending = 0;
    size_t consumed;

    if (s == NULL)
        return 0;
    x3_snd_lock();
    if (s->taken && s->fed) {
        consumed = fed_consumed(s);
        if (s->available > consumed)
            pending = s->available - consumed;
    }
    x3_snd_unlock();
    return pending;
}

void x3_snd_stream_pause(X3SndStream *s, int pause) {
    if (s == NULL)
        return;
    x3_snd_lock();
    if (s->taken)
        s->paused = pause != 0;
    x3_snd_unlock();
}

int x3_snd_stream_status(X3SndStream *s) {
    int state;
    bool taken;

    if (s == NULL)
        return X3_SND_STREAM_STOP;
    x3_snd_lock();
    taken = s->taken;
    x3_snd_unlock();
    if (!taken)
        return X3_SND_STREAM_STOP;
    stream_read(s);
    x3_snd_lock();
    state = s->state;
    x3_snd_unlock();
    return state;
}

int x3_snd_stream_loop_count(X3SndStream *s) {
    int loops = 0;

    if (s == NULL)
        return 0;
    x3_snd_lock();
    if (s->taken)
        loops = s->loops;
    x3_snd_unlock();
    return loops;
}

void x3_snd_stream_set_volume(X3SndStream *s, int attenuation) {
    if (s == NULL)
        return;
    x3_snd_lock();
    if (s->taken) {
        s->attenuation = attenuation;
        volume_apply(s);
    }
    x3_snd_unlock();
}

void x3_snd_stream_set_mono(int mono) {
    x3_snd_lock();
    streams_mono = mono != 0;
    x3_snd_unlock();
}

/* ---- Episode III additions ---- */

void x3_snd_stream_playlist_reset(X3SndStream *s) {
    if (s == NULL)
        return;
    x3_snd_lock();
    s->playlist_count = 0;
    s->playlist_loop = false;
    x3_snd_unlock();
}

int x3_snd_stream_playlist_add(X3SndStream *s, const char *path) {
    int result = Z_OK;

    if (s == NULL || path == NULL || strlen(path) >= PLAYLIST_PATH_BYTES)
        return Z_ERROR_INVALID_ARGUMENT;
    x3_snd_lock();
    if (s->playlist_count >= X3_SND_PLAYLIST_FILES) {
        result = Z_ERROR_RANGE;
    } else {
        strcpy(s->playlist[s->playlist_count], path);
        s->playlist_count++;
    }
    x3_snd_unlock();
    return result;
}

void x3_snd_stream_playlist_set_loop(X3SndStream *s, int loop) {
    if (s == NULL)
        return;
    x3_snd_lock();
    s->playlist_loop = loop != 0;
    x3_snd_unlock();
}

int x3_snd_stream_playlist_start(X3SndStream *s) {
    char first[PLAYLIST_PATH_BYTES];
    bool ok;

    if (s == NULL)
        return Z_ERROR_INVALID_ARGUMENT;
    x3_snd_lock();
    ok = s->taken && s->playlist_count > 0;
    if (ok)
        memcpy(first, s->playlist[0], sizeof(first));
    x3_snd_unlock();
    if (!ok)
        return Z_ERROR_INVALID_ARGUMENT;
    return stream_start_file(s, first, true);
}

void x3_snd_stream_time(X3SndStream *s, uint32_t *count, uint32_t *rate) {
    uint64_t frames = 0;
    uint32_t stream_rate = ZA_OUTPUT_RATE;

    if (s != NULL) {
        x3_snd_lock();
        if (s->taken) {
            frames = s->played_frames;
            if (s->info_ready && s->info.rate != 0)
                stream_rate = s->info.rate;
        }
        x3_snd_unlock();
    }
    *count = (uint32_t)(frames * stream_rate / ZA_OUTPUT_RATE);
    *rate = stream_rate;
}

int x3_snd_stream_time_hundredths(X3SndStream *s) {
    uint32_t count;
    uint32_t rate;

    x3_snd_stream_time(s, &count, &rate);
    return (int)((uint64_t)count * 100 / rate);
}

void x3_snd_stream_set_tap(X3SndStream *s, X3SndStreamTap tap) {
    if (s == NULL)
        return;
    x3_snd_lock();
    s->tap = tap;
    s->tap_count = 0;
    x3_snd_unlock();
}
