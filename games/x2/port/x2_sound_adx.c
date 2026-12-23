/* The stream player of x2_sound.h: ADX streams decoded on the PC and fed to the two PCM stream
 * inputs of the bank.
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
 * after the other, started and collected by x2_snd_update and the stream functions. It plays when
 * the whole file or a preroll of it is in memory; a player whose output catches up with the
 * reads plays silence until the next chunk is there. The decoder runs in the bank's pull callback,
 * on the thread that renders, under the bank's mutex. Reads are never waited for under that
 * mutex.
 *
 * Fed streams. A movie carries its ADX stream inside the movie file, and the movie player reads
 * it out with the pictures. Such a player is started without a file and the caller appends the
 * stream's bytes as it has them (x2_snd_stream_feed). It plays from a small preroll on, drops the
 * bytes it has decoded when more arrive, and ends at x2_snd_stream_feed_end or at the sample
 * count of its header. A fed stream does not loop. */
#include "x2_sound_internal.h"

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

struct X2SndStream {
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

    /* Reading. Touched only by the thread of x2_snd_update and the stream functions. */
    ZfsFile *file;
    ZfsJob *job;
    size_t job_offset;
    size_t job_bytes;

    X2AdxInfo info;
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
};

static X2SndStream streams[X2_SND_STREAMS];
static bool streams_mono;

static void volume_apply(X2SndStream *s);

static int log_channel(void) {
    static int channel = -1;

    if (channel < 0)
        channel = zlog_channel("x2.sound");
    return channel;
}

/* ---- The decoder ---- */

void x2_adx_coefficients(int cutoff, uint32_t rate, int16_t out[2]) {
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

int x2_adx_parse(const void *data, size_t size, X2AdxInfo *out) {
    const uint8_t *p = data;
    uint32_t mark;

    memset(out, 0, sizeof(*out));
    if (data == NULL || size < ADX_MIN_HEADER || x2_snd_be16(p) != ADX_SIGNATURE)
        return Z_ERROR_FORMAT;
    mark = x2_snd_be16(p + 2);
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
    out->rate = x2_snd_be32(p + 0x08);
    out->samples = x2_snd_be32(p + 0x0C);
    if (out->rate == 0)
        return Z_ERROR_FORMAT;
    x2_adx_coefficients(x2_snd_be16(p + 0x10), out->rate, out->coefficient);
    if (out->data_offset >= 0x20) {
        int c;

        for (c = 0; c < 2; c++) {
            out->history[c][0] = (int16_t)x2_snd_be16(p + 0x18 + c * 4);
            out->history[c][1] = (int16_t)x2_snd_be16(p + 0x1A + c * 4);
        }
    }
    if (p[0x12] == 4 && out->data_offset >= ADX_LOOP_HEADER_END && x2_snd_be32(p + 0x24) != 0) {
        uint32_t start = x2_snd_be32(p + 0x28);
        uint32_t end = x2_snd_be32(p + 0x30);

        if (start < end && end <= out->samples) {
            out->has_loop = 1;
            out->loop_start = start;
            out->loop_end = end;
        }
    }
    return Z_OK;
}

int x2_adx_decode_frame(const uint8_t *frame, int frame_bytes, const int16_t coefficient[2], int16_t history[2],
                        int16_t *out) {
    uint16_t raw = x2_snd_be16(frame);
    int scale;
    int count = (frame_bytes - 2) * 2;
    int last = history[0];
    int before = history[1];
    int i;

    if (raw & ADX_SCALE_END_MARK)
        return 1;
    scale = (raw & 0x1FFF) + 1;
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

static bool fully_read(const X2SndStream *s) {
    return s->available >= s->size;
}

/* The next sample of each channel at the stream's own rate. */
static SourceResult source_next(X2SndStream *s, int16_t out[2]) {
    const X2AdxInfo *info = &s->info;
    bool looping = s->loop && info->has_loop && !s->fed;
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
            if (x2_adx_decode_frame(s->data + offset + (size_t)c * info->frame_bytes, info->frame_bytes,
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
static SourceResult output_next(X2SndStream *s, int16_t out[2]) {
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

/* The bank's pull callback. Runs in za_bank_render with the bank's mutex held. */
static int stream_pull(void *user, int16_t *stereo_out, int frames) {
    X2SndStream *s = user;
    int produced = 0;

    if (s->paused || (s->state != X2_SND_STREAM_PLAYING && s->state != X2_SND_STREAM_DECEND))
        return 0;
    if (s->state == X2_SND_STREAM_DECEND) {
        s->state = X2_SND_STREAM_PLAYEND;
        return 0;
    }
    while (produced < frames) {
        int16_t frame[2];
        SourceResult result = output_next(s, frame);

        if (result == SOURCE_END) {
            s->state = X2_SND_STREAM_DECEND;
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
    }
    return produced;
}

/* ---- Reading ---- */

static void decode_reset(X2SndStream *s) {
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
static void state_advance(X2SndStream *s) {
    if (s->state != X2_SND_STREAM_DECINFO && s->state != X2_SND_STREAM_PREP)
        return;
    if (!s->info_ready) {
        size_t header_bytes = s->available;
        int result;

        if (s->available < ADX_MIN_HEADER || (s->available >= 4 && s->available < (size_t)x2_snd_be16(s->data + 2) + 4)) {
            if (fully_read(s)) {
                zlog_write(log_channel(), ZLOG_ERROR, "stream player %d: the file is not an ADX stream", s->index);
                s->state = X2_SND_STREAM_ERROR;
            }
            return;
        }
        result = x2_adx_parse(s->data, header_bytes, &s->info);
        if (result != Z_OK) {
            zlog_write(log_channel(), ZLOG_ERROR, "stream player %d: the file is not an ADX stream", s->index);
            s->state = X2_SND_STREAM_ERROR;
            return;
        }
        s->info_ready = true;
        decode_reset(s);
        volume_apply(s);
        s->state = X2_SND_STREAM_PREP;
    }
    if (fully_read(s) || s->available >= s->info.data_offset + (s->fed ? FED_PREROLL_BYTES : PREROLL_BYTES))
        s->state = X2_SND_STREAM_PLAYING;
}

/* Collects a finished read and starts the next one. Called without the lock; never holds
 * the bank mutex across ZFS poll, release, open, read, or close. */
static void stream_read(X2SndStream *s) {
    int64_t done = 0;
    ZfsJob *job;
    ZfsFile *file;
    uint8_t *owned;
    size_t available;
    size_t size;
    int state;
    ZfsFile *file_to_close = NULL;

    x2_snd_lock();
    if (!s->taken) {
        x2_snd_unlock();
        return;
    }
    job = s->job;
    file = s->file;
    owned = s->owned;
    available = s->available;
    size = s->size;
    state = s->state;
    x2_snd_unlock();

    if (job != NULL) {
        int status = zfs_job_poll(job, &done);

        if (status == 0)
            return;
        zfs_job_release(job);
        x2_snd_lock();
        if (s->job == job)
            s->job = NULL;
        if (status < 0) {
            zlog_write(log_channel(), ZLOG_ERROR, "stream player %d: a read failed with error %d", s->index, status);
            s->state = X2_SND_STREAM_ERROR;
        } else if (s->taken && s->state != X2_SND_STREAM_STOP && s->state != X2_SND_STREAM_ERROR) {
            s->available = s->job_offset + s->job_bytes;
            state_advance(s);
        }
        job = s->job;
        file = s->file;
        owned = s->owned;
        available = s->available;
        size = s->size;
        state = s->state;
        x2_snd_unlock();
    }

    if (file != NULL && job == NULL) {
        if (available < size && state != X2_SND_STREAM_ERROR && state != X2_SND_STREAM_STOP) {
            size_t bytes = size - available;
            size_t offset = available;
            ZfsJob *next_job;

            if (bytes > READ_CHUNK_BYTES)
                bytes = READ_CHUNK_BYTES;
            next_job = zfs_read_async(file, (int64_t)offset, owned + offset, (int64_t)bytes);
            x2_snd_lock();
            if (next_job == NULL) {
                if (s->taken)
                    s->state = X2_SND_STREAM_ERROR;
                if (s->file == file) {
                    file_to_close = s->file;
                    s->file = NULL;
                }
            } else if (s->taken && s->file == file && s->owned == owned && s->job == NULL &&
                       s->state != X2_SND_STREAM_STOP && s->state != X2_SND_STREAM_ERROR) {
                s->job_offset = offset;
                s->job_bytes = bytes;
                s->job = next_job;
                next_job = NULL;
            }
            x2_snd_unlock();
            if (next_job != NULL) {
                zfs_job_cancel(next_job);
                zfs_job_release(next_job);
            }
        } else {
            x2_snd_lock();
            if (s->file == file) {
                file_to_close = s->file;
                s->file = NULL;
            }
            x2_snd_unlock();
        }
    }

    if (file_to_close != NULL)
        zfs_close(file_to_close);
}

void x2_snd_streams_update(void) {
    int i;

    for (i = 0; i < X2_SND_STREAMS; i++) {
        bool taken;

        x2_snd_lock();
        taken = streams[i].taken;
        x2_snd_unlock();
        if (taken)
            stream_read(&streams[i]);
    }
}

/* ---- Control ---- */

static void volume_apply(X2SndStream *s) {
    int32_t level;

    if (x2_snd.bank == NULL)
        return;
    if (s->attenuation >= 0)
        level = ZA_PCM_VOLUME_UNITY;
    else if (s->attenuation <= VOLUME_FLOOR)
        level = 0;
    else
        level = (int32_t)lrint(ZA_PCM_VOLUME_UNITY * pow(10.0, s->attenuation / 200.0));
    if (s->info_ready && s->info.channels == 1)
        level = (int32_t)((int64_t)level * ADX_MONO_PAN_NUM / ADX_MONO_PAN_DEN);
    za_pcm_stream_set_volume(x2_snd.bank, s->index, level, level);
}

X2SndStream *x2_snd_stream_create(void) {
    int i;

    if (x2_snd.bank == NULL)
        return NULL;
    x2_snd_lock();
    for (i = 0; i < X2_SND_STREAMS; i++) {
        X2SndStream *s = &streams[i];

        if (s->taken)
            continue;
        memset(s, 0, sizeof(*s));
        s->index = i;
        s->taken = true;
        s->state = X2_SND_STREAM_STOP;
        s->buffered_frame = UINT32_MAX;
        volume_apply(s);
        za_pcm_stream_set_group(x2_snd.bank, i, ZA_GROUP_NONE);
        za_pcm_stream_set_pull(x2_snd.bank, i, stream_pull, s);
        x2_snd_unlock();
        return s;
    }
    x2_snd_unlock();
    return NULL;
}

void x2_snd_stream_set_group(X2SndStream *s, int group) {
    if (s != NULL && x2_snd.bank != NULL)
        za_pcm_stream_set_group(x2_snd.bank, s->index, group);
}

void x2_snd_stream_stop(X2SndStream *s) {
    ZfsJob *job;
    ZfsFile *file;
    uint8_t *owned;

    if (s == NULL)
        return;
    x2_snd_lock();
    if (!s->taken) {
        x2_snd_unlock();
        return;
    }
    job = s->job;
    file = s->file;
    owned = s->owned;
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
    s->state = X2_SND_STREAM_STOP;
    decode_reset(s);
    volume_apply(s);
    x2_snd_unlock();
    /* The read may still write into the buffer until it is released. */
    if (job != NULL) {
        zfs_job_cancel(job);
        zfs_job_release(job);
    }
    if (file != NULL)
        zfs_close(file);
    if (owned != NULL)
        zmem_free(owned);
}

void x2_snd_stream_destroy(X2SndStream *s) {
    bool taken;

    if (s == NULL)
        return;
    x2_snd_lock();
    taken = s->taken;
    x2_snd_unlock();
    if (!taken)
        return;
    x2_snd_stream_stop(s);
    x2_snd_lock();
    if (x2_snd.bank != NULL)
        za_pcm_stream_set_pull(x2_snd.bank, s->index, NULL, NULL);
    s->taken = false;
    x2_snd_unlock();
}

void x2_snd_stream_destroy_all(void) {
    int i;

    for (i = 0; i < X2_SND_STREAMS; i++)
        x2_snd_stream_destroy(&streams[i]);
}

void x2_snd_streams_shutdown(void) {
    x2_snd_stream_destroy_all();
    x2_snd_lock();
    streams_mono = false;
    x2_snd_unlock();
}

void x2_snd_stream_set_loop(X2SndStream *s, int loop) {
    if (s == NULL)
        return;
    x2_snd_lock();
    if (s->taken)
        s->loop = loop != 0;
    x2_snd_unlock();
}

int x2_snd_stream_start_memory(X2SndStream *s, const void *adx, size_t size) {
    int result;
    bool taken;

    if (s == NULL || adx == NULL)
        return Z_ERROR_INVALID_ARGUMENT;
    x2_snd_lock();
    taken = s->taken;
    x2_snd_unlock();
    if (!taken)
        return Z_ERROR_INVALID_ARGUMENT;
    x2_snd_stream_stop(s);
    x2_snd_lock();
    if (!s->taken) {
        x2_snd_unlock();
        return Z_ERROR_INVALID_ARGUMENT;
    }
    s->data = adx;
    s->size = size;
    s->available = size;
    s->state = X2_SND_STREAM_DECINFO;
    state_advance(s);
    result = s->state == X2_SND_STREAM_ERROR ? Z_ERROR_FORMAT : Z_OK;
    x2_snd_unlock();
    return result;
}

int x2_snd_stream_start_file(X2SndStream *s, const char *path) {
    ZfsFile *file;
    int64_t bytes;
    uint8_t *buffer;
    ZfsJob *old_job;
    ZfsFile *old_file;
    uint8_t *old_owned;
    bool taken;

    if (s == NULL)
        return Z_ERROR_INVALID_ARGUMENT;
    x2_snd_lock();
    taken = s->taken;
    x2_snd_unlock();
    if (!taken)
        return Z_ERROR_INVALID_ARGUMENT;
    x2_snd_stream_stop(s);
    file = x2_snd_open_file(path);
    bytes = file != NULL ? zfs_size(file) : -1;
    buffer = bytes > 0 && x2_snd.scope != NULL ? zmem_alloc(x2_snd.scope, (size_t)bytes, 16, "stream") : NULL;
    if (buffer == NULL) {
        if (file == NULL)
            zlog_write(log_channel(), ZLOG_WARN, "stream player %d: %s does not exist", s->index,
                       path != NULL ? path : "(null)");
        if (file != NULL)
            zfs_close(file);
        x2_snd_lock();
        if (s->taken)
            s->state = X2_SND_STREAM_ERROR;
        x2_snd_unlock();
        return file == NULL ? Z_ERROR_NOT_FOUND : Z_ERROR_OUT_OF_MEMORY;
    }
    x2_snd_lock();
    if (!s->taken) {
        x2_snd_unlock();
        zfs_close(file);
        zmem_free(buffer);
        return Z_ERROR_INVALID_ARGUMENT;
    }
    old_job = s->job;
    old_file = s->file;
    old_owned = s->owned;
    s->job = NULL;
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
    s->state = X2_SND_STREAM_DECINFO;
    x2_snd_unlock();
    if (old_job != NULL) {
        zfs_job_cancel(old_job);
        zfs_job_release(old_job);
    }
    if (old_file != NULL)
        zfs_close(old_file);
    if (old_owned != NULL)
        zmem_free(old_owned);
    stream_read(s);
    return Z_OK;
}

int x2_snd_stream_start_fed(X2SndStream *s) {
    bool taken;

    if (s == NULL)
        return Z_ERROR_INVALID_ARGUMENT;
    x2_snd_lock();
    taken = s->taken;
    x2_snd_unlock();
    if (!taken)
        return Z_ERROR_INVALID_ARGUMENT;
    x2_snd_stream_stop(s);
    x2_snd_lock();
    if (!s->taken) {
        x2_snd_unlock();
        return Z_ERROR_INVALID_ARGUMENT;
    }
    s->fed = true;
    s->size = SIZE_MAX;
    s->state = X2_SND_STREAM_DECINFO;
    x2_snd_unlock();
    return Z_OK;
}

int x2_snd_stream_start_pcm(X2SndStream *s) {
    bool taken;

    if (s == NULL)
        return Z_ERROR_INVALID_ARGUMENT;
    x2_snd_lock();
    taken = s->taken;
    x2_snd_unlock();
    if (!taken)
        return Z_ERROR_INVALID_ARGUMENT;
    x2_snd_stream_stop(s);
    x2_snd_lock();
    if (!s->taken) {
        x2_snd_unlock();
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
    s->state = X2_SND_STREAM_PREP;
    x2_snd_unlock();
    return Z_OK;
}

/* The first byte of the stream that is not decoded yet. Under the lock. */
static size_t fed_consumed(const X2SndStream *s) {
    if (s->pcm)
        return (size_t)s->position * 4;
    if (!s->info_ready)
        return 0;
    return s->info.data_offset + (size_t)(s->position / ADX_FRAME_SAMPLES) * s->info.frame_bytes * s->info.channels;
}

int x2_snd_stream_feed(X2SndStream *s, const void *bytes, size_t count) {
    size_t used;
    int result = Z_OK;

    if (s == NULL || (bytes == NULL && count != 0))
        return Z_ERROR_INVALID_ARGUMENT;
    x2_snd_lock();
    if (!s->taken || !s->fed) {
        x2_snd_unlock();
        return Z_ERROR_INVALID_ARGUMENT;
    }
    if (count == 0) {
        x2_snd_unlock();
        return Z_OK;
    }
    if (s->state == X2_SND_STREAM_STOP || s->state == X2_SND_STREAM_ERROR || s->size != SIZE_MAX) {
        x2_snd_unlock();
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
        grown = x2_snd.scope != NULL ? zmem_alloc(x2_snd.scope, capacity, 16, "stream") : NULL;
        if (grown == NULL) {
            s->state = X2_SND_STREAM_ERROR;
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
    x2_snd_unlock();
    return result;
}

void x2_snd_stream_feed_end(X2SndStream *s) {
    if (s == NULL)
        return;
    x2_snd_lock();
    if (!s->taken || !s->fed) {
        x2_snd_unlock();
        return;
    }
    if (s->size == SIZE_MAX) {
        s->size = s->available;
        if (s->pcm)
            s->info.samples = (uint32_t)(s->available / 4);
        state_advance(s);
    }
    x2_snd_unlock();
}

size_t x2_snd_stream_fed_pending(X2SndStream *s) {
    size_t pending = 0;
    size_t consumed;

    if (s == NULL)
        return 0;
    x2_snd_lock();
    if (s->taken && s->fed) {
        consumed = fed_consumed(s);
        if (s->available > consumed)
            pending = s->available - consumed;
    }
    x2_snd_unlock();
    return pending;
}

void x2_snd_stream_pause(X2SndStream *s, int pause) {
    if (s == NULL)
        return;
    x2_snd_lock();
    if (s->taken)
        s->paused = pause != 0;
    x2_snd_unlock();
}

int x2_snd_stream_status(X2SndStream *s) {
    int state;
    bool taken;

    if (s == NULL)
        return X2_SND_STREAM_STOP;
    x2_snd_lock();
    taken = s->taken;
    x2_snd_unlock();
    if (!taken)
        return X2_SND_STREAM_STOP;
    stream_read(s);
    x2_snd_lock();
    state = s->state;
    x2_snd_unlock();
    return state;
}

int x2_snd_stream_loop_count(X2SndStream *s) {
    int loops = 0;

    if (s == NULL)
        return 0;
    x2_snd_lock();
    if (s->taken)
        loops = s->loops;
    x2_snd_unlock();
    return loops;
}

void x2_snd_stream_set_volume(X2SndStream *s, int attenuation) {
    if (s == NULL)
        return;
    x2_snd_lock();
    if (s->taken) {
        s->attenuation = attenuation;
        volume_apply(s);
    }
    x2_snd_unlock();
}

void x2_snd_stream_set_mono(int mono) {
    x2_snd_lock();
    streams_mono = mono != 0;
    x2_snd_unlock();
}