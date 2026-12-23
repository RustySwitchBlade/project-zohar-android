/* Movie decoding on the FFmpeg libraries, which are loaded as shared libraries. */
#include "zohar/zv.h"

#include "zohar/zlog.h"
#include "zohar/zmod.h"
#include "zohar/zp.h"
#include "zohar/zrt.h"

#include <cstdio>
#include <cstring>

#ifdef ZOHAR_HAVE_FFMPEG

#include "zv_convert.h"
#include "zv_source.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
}

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace zv {

int log_channel() {
    static const int channel = zlog_channel("video");
    return channel;
}

int64_t source_size(const Source *s) {
    return s->memory ? s->memory_size : zfs_size(s->file);
}

void source_head(const Source *s, uint8_t *out, int size) {
    std::memset(out, 0, static_cast<size_t>(size));
    if (source_size(s) < size)
        return;
    if (s->memory)
        std::memcpy(out, s->memory, static_cast<size_t>(size));
    else
        zfs_read(s->file, 0, out, size);
}

namespace {

int read_callback(void *user, uint8_t *buffer, int size) {
    Source *s = static_cast<Source *>(user);
    int64_t left = source_size(s) - s->position;
    if (left <= 0)
        return AVERROR_EOF;
    int n = static_cast<int>(std::min<int64_t>(size, left));
    if (s->memory)
        std::memcpy(buffer, s->memory + s->position, static_cast<size_t>(n));
    else if (zfs_read(s->file, s->position, buffer, n) != Z_OK)
        return AVERROR(EIO);
    s->position += n;
    return n;
}

int64_t seek_callback(void *user, int64_t offset, int whence) {
    Source *s = static_cast<Source *>(user);
    if (whence == AVSEEK_SIZE)
        return source_size(s);
    int64_t target = offset;
    if ((whence & 3) == SEEK_CUR)
        target = s->position + offset;
    else if ((whence & 3) == SEEK_END)
        target = source_size(s) + offset;
    if (target < 0 || target > source_size(s))
        return AVERROR(EINVAL);
    s->position = target;
    return target;
}

} // namespace

AVIOContext *open_io(Source *s) {
    const int buffer_size = 64 * 1024;
    uint8_t *buffer = static_cast<uint8_t *>(av_malloc(buffer_size));
    return avio_alloc_context(buffer, buffer_size, 0, s, read_callback, nullptr, seek_callback);
}

void free_io(AVIOContext **io) {
    if (!*io)
        return;
    av_freep(&(*io)->buffer);
    avio_context_free(io);
}

const AVInputFormat *input_format(const Source *s, int kind) {
    if (kind == ZV_KIND_AUTO) {
        uint8_t head[4];
        source_head(s, head, 4);
        if (!std::memcmp(head, "ipum", 4))
            kind = ZV_KIND_IPU;
        else if (head[0] == 0 && head[1] == 0 && head[2] == 1 && head[3] == 0xBA)
            kind = ZV_KIND_PSS;
    }
    if (kind == ZV_KIND_IPU)
        return av_find_input_format("ipu");
    if (kind == ZV_KIND_PSS)
        return av_find_input_format("mpeg");
    return nullptr;
}

} // namespace zv

using zv::log_channel;

struct ZvMovie {
    zv::Source source;
    AVIOContext *io = nullptr;
    AVFormatContext *format = nullptr;
    AVCodecContext *codec = nullptr;
    AVFrame *frame = nullptr;
    AVPacket *packet = nullptr;
    int video_stream = -1;
    bool loop = false;
    bool draining = false;
    /* A movie the library's probing recognised, not one of the games' own kinds. */
    bool probed = false;
    bool is_mpeg2 = false;
    /* Stream metadata captured once at open_source() so zv_info/zv_display_aspect/frame_times
     * never race with the decode-ahead worker. */
    int info_width = 0, info_height = 0;
    AVRational info_rate = {0, 1};
    int64_t info_pictures = -1;
    int aspect_num = 0, aspect_den = 0;
    AVRational stream_time_base = {0, 1};
    int64_t stream_start_time = AV_NOPTS_VALUE;
    int64_t index = 0;
    zv::ConvertScratch convert_scratch;
    std::vector<uint8_t> rgba;
    /* Paced reading (zv_picture_at): the next picture decoded ahead, and the times of the one
     * shown in microseconds. */
    AVFrame *ahead = nullptr;
    bool ahead_ready = false;
    bool ended = false;
    bool shown = false;
    int64_t shown_time = 0, shown_end = 0;
    int64_t first_stamp = AV_NOPTS_VALUE;
    int64_t stamp_unit = 0; /* one unit of the video stream's time stamps in microseconds */

    /* Bounded decode-ahead worker queue (used outside deterministic --step mode). */
    bool threaded = false;
    std::thread worker;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<AVFrame *> ready;
    std::vector<AVFrame *> spare;
    bool worker_stop = false;
    bool worker_eof = false;
    int worker_error = 0;
};

namespace {

constexpr size_t kDecodeAhead = 4;

/* Converts the decoded frame f into the movie's RGBA picture. */
int convert_frame(ZvMovie *m, const AVFrame *f) {
    return zv::convert_avframe(f, m->probed, m->is_mpeg2, m->convert_scratch, m->rgba);
}

void release(ZvMovie *m) {
    if (m->worker.joinable()) {
        {
            std::lock_guard<std::mutex> lock(m->mutex);
            m->worker_stop = true;
            m->changed.notify_all();
        }
        m->worker.join();
    }
    for (AVFrame *f : m->ready)
        av_frame_free(&f);
    m->ready.clear();
    for (AVFrame *f : m->spare)
        av_frame_free(&f);
    m->spare.clear();
    if (m->packet)
        av_packet_free(&m->packet);
    if (m->frame)
        av_frame_free(&m->frame);
    if (m->ahead)
        av_frame_free(&m->ahead);
    if (m->codec)
        avcodec_free_context(&m->codec);
    if (m->format)
        avformat_close_input(&m->format);
    zv::free_io(&m->io);
    if (m->source.file)
        zfs_close(m->source.file);
    delete m;
}

/* Decodes the next frame into f. 0: a frame. -1: the movie ended. A ZError below -1 on damage. A
 * looping movie starts over at its end. */
int decode_frame(ZvMovie *m, AVFrame *f) {
    for (;;) {
        int got = avcodec_receive_frame(m->codec, f);
        if (got == 0)
            return 0;
        if (got == AVERROR_EOF) {
            if (!m->loop)
                return -1;
            /* Start over. */
            avcodec_flush_buffers(m->codec);
            if (av_seek_frame(m->format, m->video_stream, 0, AVSEEK_FLAG_BACKWARD | AVSEEK_FLAG_BYTE) < 0 &&
                avformat_seek_file(m->format, -1, INT64_MIN, 0, INT64_MAX, AVSEEK_FLAG_BYTE) < 0)
                return -1;
            m->draining = false;
            continue;
        }
        if (got != AVERROR(EAGAIN))
            return Z_ERROR_CORRUPT;
        if (m->draining)
            return -1;
        /* The decoder wants more data. */
        int read = av_read_frame(m->format, m->packet);
        if (read < 0) {
            avcodec_send_packet(m->codec, nullptr);
            m->draining = true;
            continue;
        }
        if (m->packet->stream_index == m->video_stream)
            avcodec_send_packet(m->codec, m->packet);
        av_packet_unref(m->packet);
    }
}

void decode_worker(ZvMovie *m) {
    for (;;) {
        AVFrame *f = nullptr;
        {
            std::unique_lock<std::mutex> lock(m->mutex);
            m->changed.wait(lock, [m] { return m->worker_stop || m->ready.size() < kDecodeAhead; });
            if (m->worker_stop)
                return;
            if (!m->spare.empty()) {
                f = m->spare.back();
                m->spare.pop_back();
            }
        }
        if (!f)
            f = av_frame_alloc();
        if (!f) {
            std::lock_guard<std::mutex> lock(m->mutex);
            m->worker_error = Z_ERROR_OUT_OF_MEMORY;
            m->changed.notify_all();
            return;
        }
        const int got = decode_frame(m, f);
        std::lock_guard<std::mutex> lock(m->mutex);
        if (got == 0) {
            m->ready.push_back(f);
            m->changed.notify_all();
            continue;
        }
        av_frame_unref(f);
        m->spare.push_back(f);
        if (got == -1)
            m->worker_eof = true;
        else
            m->worker_error = got;
        m->changed.notify_all();
        return;
    }
}

/* Pulls the next decoded frame into *slot. Returns 0 on frame, -1 on EOF, or < -1 on ZError. */
int pull_frame(ZvMovie *m, AVFrame **slot) {
    if (!m->threaded) {
        if (!*slot)
            *slot = av_frame_alloc();
        if (!*slot)
            return Z_ERROR_OUT_OF_MEMORY;
        return decode_frame(m, *slot);
    }
    std::unique_lock<std::mutex> lock(m->mutex);
    m->changed.wait(lock, [m] { return !m->ready.empty() || m->worker_eof || m->worker_error; });
    if (m->ready.empty())
        return m->worker_error ? m->worker_error : -1;
    AVFrame *next = m->ready.front();
    m->ready.pop_front();
    if (*slot) {
        av_frame_unref(*slot);
        m->spare.push_back(*slot);
    }
    *slot = next;
    m->changed.notify_all();
    return 0;
}

void give_picture(ZvMovie *m, const AVFrame *f, ZvPicture *out) {
    out->width = f->width;
    out->height = f->height;
    out->rgba = m->rgba.data();
    out->index = m->index++;
    out->time = -1;
}

} // namespace

bool zv_available(void) {
    return true;
}

namespace {

/* Opens the decoder on the source that m names, a file or bytes in memory. Frees m and
 * returns null when the source is not a movie this build reads. */
ZvMovie *open_source(ZvMovie *m, const ZvOpenParams *params) {
    av_log_set_level(AV_LOG_ERROR);
    m->loop = params && params->loop;
    const AVInputFormat *input = zv::input_format(&m->source, params ? params->kind : ZV_KIND_AUTO);
    m->probed = input == nullptr;
    m->io = zv::open_io(&m->source);
    m->format = avformat_alloc_context();
    m->format->pb = m->io;
    if (avformat_open_input(&m->format, nullptr, input, nullptr) < 0) {
        /* A failed open frees the format context itself. */
        m->format = nullptr;
        release(m);
        return nullptr;
    }
    if (avformat_find_stream_info(m->format, nullptr) < 0) {
        release(m);
        return nullptr;
    }
    const AVCodec *decoder = nullptr;
    m->video_stream = av_find_best_stream(m->format, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
    if (m->video_stream < 0 || !decoder) {
        zlog_write(log_channel(), ZLOG_WARN, "the movie has no video stream this build decodes");
        release(m);
        return nullptr;
    }
    m->codec = avcodec_alloc_context3(decoder);
    avcodec_parameters_to_context(m->codec, m->format->streams[m->video_stream]->codecpar);
    /* Let FFmpeg parallelize decoding across CPU cores for all video codecs. */
    m->codec->thread_count = 0;
    if (avcodec_open2(m->codec, decoder, nullptr) < 0) {
        release(m);
        return nullptr;
    }
    m->frame = av_frame_alloc();
    m->packet = av_packet_alloc();
    AVStream *stream = m->format->streams[m->video_stream];
    m->is_mpeg2 = m->codec->codec_id == AV_CODEC_ID_MPEG2VIDEO || m->codec->codec_id == AV_CODEC_ID_IPU;
    m->info_width = m->codec->width;
    m->info_height = m->codec->height;
    m->info_rate = stream->avg_frame_rate.num ? stream->avg_frame_rate : stream->r_frame_rate;
    m->info_pictures = stream->nb_frames > 0 ? stream->nb_frames : -1;
    m->stream_time_base = stream->time_base;
    m->stream_start_time = stream->start_time;
    AVRational pixel = av_guess_sample_aspect_ratio(m->format, stream, nullptr);
    if (pixel.num <= 0 || pixel.den <= 0)
        pixel = AVRational{1, 1};
    av_reduce(&m->aspect_num, &m->aspect_den, static_cast<int64_t>(m->info_width) * pixel.num,
              static_cast<int64_t>(m->info_height) * pixel.den, INT32_MAX);
    m->stamp_unit = av_rescale_q(1, stream->time_base, AVRational{1, 1000000});
    if (zrt_clock_mode() != ZRT_CLOCK_STEP) {
        m->threaded = true;
        m->worker = std::thread([m] {
            zp_thread_set_name("video");
            decode_worker(m);
        });
    }
    return m;
}

} // namespace

ZvMovie *zv_open(ZfsFile *file, const ZvOpenParams *params) {
    if (!file)
        return nullptr;
    ZvMovie *m = new ZvMovie();
    m->source.file = file;
    return open_source(m, params);
}

ZvMovie *zv_open_memory(const void *data, int64_t size, const ZvOpenParams *params) {
    if (!data || size <= 0)
        return nullptr;
    ZvMovie *m = new ZvMovie();
    m->source.memory = static_cast<const uint8_t *>(data);
    m->source.memory_size = size;
    return open_source(m, params);
}

int zv_info(ZvMovie *m, int *width, int *height, int *rate_num, int *rate_den, int64_t *pictures) {
    if (width)
        *width = m->info_width;
    if (height)
        *height = m->info_height;
    if (rate_num)
        *rate_num = m->info_rate.num;
    if (rate_den)
        *rate_den = m->info_rate.den;
    if (pictures)
        *pictures = m->info_pictures;
    return Z_OK;
}

int zv_display_aspect(ZvMovie *m, int *num, int *den) {
    if (num)
        *num = m->aspect_num;
    if (den)
        *den = m->aspect_den;
    return m->aspect_num > 0 && m->aspect_den > 0 ? Z_OK : Z_ERROR_UNSUPPORTED;
}

int zv_next_picture(ZvMovie *m, ZvPicture *out) {
    int result = pull_frame(m, &m->frame);
    if (result != 0)
        return result;
    result = convert_frame(m, m->frame);
    if (result != Z_OK)
        return result;
    give_picture(m, m->frame, out);
    return 1;
}

namespace {

/* The time of a decoded frame and its length in microseconds from the movie's first picture. */
void frame_times(ZvMovie *m, const AVFrame *f, int64_t index, int64_t *start, int64_t *length) {
    AVRational rate = m->info_rate;
    if (rate.num <= 0 || rate.den <= 0)
        rate = AVRational{30000, 1001};
    const int64_t period = av_rescale(1000000, rate.den, rate.num);
    const int64_t stamp = f->best_effort_timestamp;
    if (stamp == AV_NOPTS_VALUE) {
        *start = index * period;
    } else {
        if (m->first_stamp == AV_NOPTS_VALUE)
            m->first_stamp = m->stream_start_time != AV_NOPTS_VALUE ? std::min(m->stream_start_time, stamp) : stamp;
        *start = av_rescale_q(stamp - m->first_stamp, m->stream_time_base, AVRational{1, 1000000});
    }
    *length = f->duration > 0 ? av_rescale_q(f->duration, m->stream_time_base, AVRational{1, 1000000}) : period;
}

} // namespace

int zv_picture_at(ZvMovie *m, int64_t time, ZvPicture *out) {
    bool taken = false;
    for (;;) {
        if (!m->ahead_ready && !m->ended) {
            int result = pull_frame(m, &m->ahead);
            if (result == -1)
                m->ended = true;
            else if (result != 0)
                return result;
            else
                m->ahead_ready = true;
        }
        if (!m->ahead_ready)
            break;
        int64_t start = 0, length = 0;
        frame_times(m, m->ahead, m->index, &start, &length);
        /* A time stamp of the file is rounded to its unit (a millisecond in Matroska): a picture is
         * due when it starts within one unit of the time. */
        if (m->shown && start > time + m->stamp_unit)
            break;
        /* Due: it becomes the picture shown, and the one before is passed over. */
        std::swap(m->frame, m->ahead);
        m->ahead_ready = false;
        m->shown = true;
        m->shown_time = start;
        m->shown_end = start + length;
        m->index++;
        taken = true;
    }
    if (taken) {
        int result = convert_frame(m, m->frame);
        if (result != Z_OK)
            return result;
        out->width = m->frame->width;
        out->height = m->frame->height;
        out->rgba = m->rgba.data();
        out->index = m->index - 1;
        out->time = m->shown_time;
        return 1;
    }
    if (m->ended && (!m->shown || time + m->stamp_unit >= m->shown_end))
        return -1;
    return 0;
}

void zv_close(ZvMovie *m) {
    if (m)
        release(m);
}


#else /* a build without the movie decoding library */

bool zv_available(void) {
    return false;
}

ZvMovie *zv_open(ZfsFile *file, const ZvOpenParams *) {
    if (file)
        zfs_close(file);
    return nullptr;
}

ZvMovie *zv_open_memory(const void *, int64_t, const ZvOpenParams *) {
    return nullptr;
}

int zv_info(ZvMovie *, int *, int *, int *, int *, int64_t *) {
    return Z_ERROR_UNSUPPORTED;
}

int zv_display_aspect(ZvMovie *, int *, int *) {
    return Z_ERROR_UNSUPPORTED;
}

int zv_next_picture(ZvMovie *, ZvPicture *) {
    return -1;
}

int zv_picture_at(ZvMovie *, int64_t, ZvPicture *) {
    return -1;
}

void zv_close(ZvMovie *) {}

#endif

void zv_fit_picture(int aspect_num, int aspect_den, int x0, int y0, int x1, int y1, int area_num, int area_den,
                    int out[4]) {
    out[0] = x0;
    out[1] = y0;
    out[2] = x1;
    out[3] = y1;
    if (aspect_num <= 0 || aspect_den <= 0 || area_num <= 0 || area_den <= 0)
        return;
    /* The picture against the area, both as display aspects: wider fills the width, else the height. */
    const int64_t picture = static_cast<int64_t>(aspect_num) * area_den;
    const int64_t area = static_cast<int64_t>(area_num) * aspect_den;
    if (picture > area) {
        const int64_t height = (static_cast<int64_t>(y1) - y0) * area / picture;
        out[1] = y0 + static_cast<int>(((static_cast<int64_t>(y1) - y0) - height) / 2);
        out[3] = out[1] + static_cast<int>(height);
    } else if (picture < area) {
        const int64_t width = (static_cast<int64_t>(x1) - x0) * picture / area;
        out[0] = x0 + static_cast<int>(((static_cast<int64_t>(x1) - x0) - width) / 2);
        out[2] = out[0] + static_cast<int>(width);
    }
}

bool zv_movie_form(ZfsSystem *fs, const char *path, char *out, size_t size) {
    if (!fs || !path || !out || size == 0)
        return false;
    const int length = std::snprintf(out, size, "%s%s\\%s", path, ZMOD_FORMS_SUFFIX, ZV_MOVIE_FORM);
    int form_priority = 0, file_priority = 0;
    const bool wins = length > 0 && static_cast<size_t>(length) < size && zfs_mount_priority(fs, out, &form_priority) &&
                      (!zfs_mount_priority(fs, path, &file_priority) || form_priority >= file_priority);
    if (!wins)
        out[0] = 0;
    return wins;
}

ZfsFile *zv_open_movie_file(ZfsSystem *fs, const char *path, bool *form) {
    char key[1024];
    if (form)
        *form = false;
    if (!fs || !path)
        return nullptr;
    if (zv_movie_form(fs, path, key, sizeof(key))) {
        ZfsFile *file = zfs_open(fs, key);
        if (file) {
            if (form)
                *form = true;
            return file;
        }
    }
    return zfs_open(fs, path);
}

int zv_check_movie(const void *data, int64_t size, char *error, size_t error_size) {
    if (!zv_available()) {
        std::snprintf(error, error_size, "this build has no movie library");
        return Z_ERROR_UNSUPPORTED;
    }
    ZvOpenParams params = {};
    ZvMovie *m = zv_open_memory(data, size, &params);
    if (!m) {
        std::snprintf(error, error_size, "not a movie with video this build decodes");
        return Z_ERROR_FORMAT;
    }
    ZvPicture picture = {};
    const int result = zv_picture_at(m, 0, &picture);
    zv_close(m);
    if (result != 1) {
        std::snprintf(error, error_size, "its first picture does not decode (%d)", result);
        return Z_ERROR_CORRUPT;
    }
    ZvSound *s = zv_sound_open_memory(data, size);
    if (s) {
        int16_t frames[2 * 256];
        const int got = zv_sound_read(s, frames, 256);
        zv_sound_close(s);
        if (got < 0) {
            std::snprintf(error, error_size, "its sound does not decode (%d)", got);
            return Z_ERROR_CORRUPT;
        }
    }
    return Z_OK;
}
