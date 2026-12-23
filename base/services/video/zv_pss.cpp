/* The games' program stream movies: pictures through the FFmpeg MPEG-2 video decoder on a
 * worker thread, audio as the file's own bytes. */
#include "zohar/zv.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zv_convert.h"
#include "zv_pss_reader.h"

#include <cstring>
#include <utility>

bool zv_pss_probe(ZfsFile *file) {
    uint8_t head[4] = {};
    if (!file || zfs_size(file) < 4 || zfs_read(file, 0, head, 4) != Z_OK)
        return false;
    return head[0] == 0 && head[1] == 0 && head[2] == 1 && head[3] == 0xBA;
}

#ifdef ZOHAR_HAVE_FFMPEG

extern "C" {
#include <libavcodec/avcodec.h>
}

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

struct ZvPss {
    ZfsFile *file = nullptr;
    bool loop = false;

    /* The worker's own objects. */
    AVCodecContext *codec = nullptr;
    AVCodecParserContext *parser = nullptr;
    AVFrame *frame = nullptr;
    AVPacket *packet = nullptr;
    std::vector<uint8_t> scratch;
    zv::ConvertScratch convert_scratch;
    int video_stream_id = -1;
    std::thread worker;

    /* Shared between the worker and the caller, under the mutex. */
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<std::vector<uint8_t>> ready; /* decoded pictures in display order */
    std::vector<std::vector<uint8_t>> spare;
    bool stop = false;
    bool finished = false;
    int error = 0;
    int width = 0, height = 0, rate_num = 0, rate_den = 0;

    /* The caller's side. */
    std::vector<uint8_t> current;
    int64_t index = 0;
    zv_pss::AudioReader *audio = nullptr;
    const uint8_t *audio_data = nullptr; /* the unread rest of the last audio packet */
    int audio_bytes = 0;
    int64_t audio_position = 0;
    int64_t audio_pts = -1;
    bool audio_ended = false;
    int audio_error = 0;
    int64_t audio_total = -1;
};

namespace {

/* How many decoded pictures wait for the caller. The worker holds one more while it waits. */
constexpr size_t kPicturesAhead = 4;

int log_channel() {
    static const int channel = zlog_channel("video");
    return channel;
}

void fail(ZvPss *m, int error) {
    std::lock_guard<std::mutex> lock(m->mutex);
    if (!m->error)
        m->error = error;
    m->changed.notify_all();
}

/* Hands the decoder's current frame to the caller's queue. False when the movie is closing
 * or the frame cannot be shown. */
bool deliver(ZvPss *m) {
    const AVFrame *f = m->frame;
    std::vector<uint8_t> pixels;
    {
        std::lock_guard<std::mutex> lock(m->mutex);
        if (!m->spare.empty()) {
            pixels = std::move(m->spare.back());
            m->spare.pop_back();
        }
    }
    const int converted = zv::convert_avframe(f, false, true, m->convert_scratch, pixels);
    if (converted != Z_OK) {
        fail(m, converted);
        return false;
    }
    std::unique_lock<std::mutex> lock(m->mutex);
    if (!m->width) {
        m->width = f->width;
        m->height = f->height;
        m->rate_num = m->codec->framerate.num;
        m->rate_den = m->codec->framerate.den;
    }
    if (f->width != m->width || f->height != m->height) {
        /* The caller was told one size for the whole movie. */
        if (!m->error)
            m->error = Z_ERROR_UNSUPPORTED;
        m->changed.notify_all();
        return false;
    }
    m->changed.wait(lock, [m] { return m->stop || m->ready.size() < kPicturesAhead; });
    if (m->stop)
        return false;
    m->ready.push_back(std::move(pixels));
    m->changed.notify_all();
    return true;
}

/* Takes every frame the decoder has finished. */
bool drain(ZvPss *m) {
    for (;;) {
        int got = avcodec_receive_frame(m->codec, m->frame);
        if (got == AVERROR(EAGAIN) || got == AVERROR_EOF)
            return true;
        if (got < 0) {
            fail(m, Z_ERROR_CORRUPT);
            return false;
        }
        bool delivered = deliver(m);
        av_frame_unref(m->frame);
        if (!delivered)
            return false;
    }
}

/* Passes a piece of the video elementary stream through the parser, which cuts it into
 * pictures, and each whole picture to the decoder. A null piece flushes the parser. */
bool feed(ZvPss *m, const uint8_t *data, int size) {
    const uint8_t *input = nullptr;
    if (data) {
        /* The parser and the decoder may read a little past the end of their input. */
        m->scratch.resize(static_cast<size_t>(size) + AV_INPUT_BUFFER_PADDING_SIZE);
        std::memcpy(m->scratch.data(), data, static_cast<size_t>(size));
        std::memset(m->scratch.data() + size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
        input = m->scratch.data();
    }
    do {
        uint8_t *picture = nullptr;
        int picture_size = 0;
        int used = av_parser_parse2(m->parser, m->codec, &picture, &picture_size, input, size, AV_NOPTS_VALUE,
                                    AV_NOPTS_VALUE, 0);
        if (used < 0) {
            fail(m, Z_ERROR_CORRUPT);
            return false;
        }
        if (input)
            input += used;
        size -= used;
        if (picture_size > 0) {
            m->packet->data = picture;
            m->packet->size = picture_size;
            /* A picture the decoder rejects is skipped: the pictures after it still decode. */
            int sent = avcodec_send_packet(m->codec, m->packet);
            if (sent < 0 && sent != AVERROR_INVALIDDATA && sent != AVERROR(EAGAIN)) {
                fail(m, Z_ERROR_CORRUPT);
                return false;
            }
            if (!drain(m))
                return false;
        }
    } while (size > 0);
    return true;
}

void work(ZvPss *m) {
    zv_pss::PackReader packs(m->file);
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(m->mutex);
            if (m->stop)
                return;
        }
        zv_pss::Packet packet;
        int result = packs.next(&packet, zv_pss::kWantVideo);
        if (result < 0) {
            fail(m, result);
            return;
        }
        if (result == 1) {
            /* The first video stream of the file is the movie. */
            if (m->video_stream_id < 0)
                m->video_stream_id = packet.stream_id;
            if (packet.stream_id != m->video_stream_id || packet.size == 0)
                continue;
            if (!feed(m, packet.data, packet.size))
                return;
            continue;
        }
        /* The end of the stream: the parser gives its last picture, then the decoder the
         * pictures it still holds for reordering. */
        if (!feed(m, nullptr, 0))
            return;
        avcodec_send_packet(m->codec, nullptr);
        if (!drain(m))
            return;
        bool any;
        {
            std::lock_guard<std::mutex> lock(m->mutex);
            any = m->width != 0;
        }
        if (!m->loop || !any)
            break;
        /* Start over. */
        avcodec_flush_buffers(m->codec);
        av_parser_close(m->parser);
        m->parser = av_parser_init(AV_CODEC_ID_MPEG2VIDEO);
        if (!m->parser) {
            fail(m, Z_ERROR_OUT_OF_MEMORY);
            return;
        }
        packs.rewind();
    }
    std::lock_guard<std::mutex> lock(m->mutex);
    m->finished = true;
    m->changed.notify_all();
}

void release(ZvPss *m) {
    if (m->worker.joinable()) {
        {
            std::lock_guard<std::mutex> lock(m->mutex);
            m->stop = true;
            m->changed.notify_all();
        }
        m->worker.join();
    }
    delete m->audio;
    if (m->packet)
        av_packet_free(&m->packet);
    if (m->frame)
        av_frame_free(&m->frame);
    if (m->parser)
        av_parser_close(m->parser);
    if (m->codec)
        avcodec_free_context(&m->codec);
    if (m->file)
        zfs_close(m->file);
    delete m;
}

/* Makes the next audio packet the current one. 1, 0 at the end, or a negative ZError. */
int audio_advance(ZvPss *m) {
    if (m->audio_error)
        return m->audio_error;
    for (;;) {
        if (m->audio_ended)
            return 0;
        int result = m->audio->next(&m->audio_data, &m->audio_bytes, &m->audio_position, &m->audio_pts);
        if (result == 1)
            return 1;
        m->audio_data = nullptr;
        m->audio_bytes = 0;
        if (result < 0) {
            m->audio_error = result;
            return result;
        }
        if (m->audio_total < 0)
            m->audio_total = m->audio_position;
        /* A looping movie's sound starts over like its pictures, and so do its positions.
         * A stream without any sound ends instead. */
        if (!m->loop || m->audio_position == 0) {
            m->audio_ended = true;
            return 0;
        }
        m->audio_position = 0;
        m->audio->rewind();
    }
}

} // namespace

ZvPss *zv_pss_open(ZfsFile *file, const ZvOpenParams *params) {
    if (!file)
        return nullptr;
    if (!zv_pss_probe(file)) {
        zfs_close(file);
        return nullptr;
    }
    av_log_set_level(AV_LOG_ERROR);
    ZvPss *m = new ZvPss();
    m->file = file;
    m->loop = params && params->loop;
    m->audio = new zv_pss::AudioReader(file);
    const AVCodec *decoder = avcodec_find_decoder(AV_CODEC_ID_MPEG2VIDEO);
    if (decoder) {
        m->codec = avcodec_alloc_context3(decoder);
        if (m->codec)
            m->codec->thread_count = 0;
        m->parser = av_parser_init(AV_CODEC_ID_MPEG2VIDEO);
        m->frame = av_frame_alloc();
        m->packet = av_packet_alloc();
    }
    if (!decoder || !m->codec || !m->parser || !m->frame || !m->packet ||
        avcodec_open2(m->codec, decoder, nullptr) < 0) {
        zlog_write(log_channel(), ZLOG_WARN, "the MPEG-2 video decoder is not in this build");
        release(m);
        return nullptr;
    }
    m->worker = std::thread([m] {
        zp_thread_set_name("movie");
        work(m);
    });
    bool usable;
    {
        std::unique_lock<std::mutex> lock(m->mutex);
        m->changed.wait(lock, [m] { return !m->ready.empty() || m->finished || m->error; });
        usable = !m->ready.empty();
    }
    if (!usable) {
        zlog_write(log_channel(), ZLOG_WARN, "the program stream has no video this build decodes");
        release(m);
        return nullptr;
    }
    return m;
}

int zv_pss_info(ZvPss *m, int *width, int *height, int *rate_num, int *rate_den, int64_t *pictures) {
    if (!m)
        return Z_ERROR_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(m->mutex);
    if (width)
        *width = m->width;
    if (height)
        *height = m->height;
    if (rate_num)
        *rate_num = m->rate_num;
    if (rate_den)
        *rate_den = m->rate_den;
    if (pictures)
        *pictures = -1;
    return Z_OK;
}

int zv_pss_next_picture(ZvPss *m, ZvPicture *out) {
    if (!m || !out)
        return Z_ERROR_INVALID_ARGUMENT;
    std::unique_lock<std::mutex> lock(m->mutex);
    m->changed.wait(lock, [m] { return !m->ready.empty() || m->finished || m->error; });
    if (m->ready.empty())
        return m->error ? m->error : -1;
    if (!m->current.empty())
        m->spare.push_back(std::move(m->current));
    m->current = std::move(m->ready.front());
    m->ready.pop_front();
    m->changed.notify_all();
    out->width = m->width;
    out->height = m->height;
    out->rgba = m->current.data();
    out->index = m->index++;
    out->time = -1;
    return 1;
}

int zv_pss_audio_info(ZvPss *m, ZvPssAudioInfo *out) {
    if (!m || !out)
        return Z_ERROR_INVALID_ARGUMENT;
    /* The header is in the first audio packet, which this reads when nothing did yet. */
    if (!m->audio->has_header() && !m->audio_data && !m->audio_ended) {
        int result = audio_advance(m);
        if (result < 0)
            return result;
    }
    if (!m->audio->has_header())
        return Z_ERROR_NOT_FOUND;
    const zv_pss::SoundHeader &h = m->audio->header();
    out->format = h.format;
    out->sample_rate = h.sample_rate;
    out->channels = h.channels;
    out->interleave = h.interleave;
    out->loop_start = h.loop_start;
    out->loop_end = h.loop_end;
    out->body_size = h.body_size;
    return Z_OK;
}

int zv_pss_next_audio_block(ZvPss *m, ZvPssAudioBlock *out) {
    if (!m || !out)
        return Z_ERROR_INVALID_ARGUMENT;
    if (m->audio_bytes == 0) {
        int result = audio_advance(m);
        if (result <= 0)
            return result < 0 ? result : -1;
    }
    out->data = m->audio_data;
    out->bytes = m->audio_bytes;
    out->position = m->audio_position;
    out->pts = m->audio_pts;
    out->first_pts = m->audio->first_pts();
    m->audio_position += m->audio_bytes;
    m->audio_data += m->audio_bytes;
    m->audio_bytes = 0;
    return 1;
}

int zv_pss_read_audio(ZvPss *m, void *out, int bytes, int64_t *position) {
    if (!m || (!out && bytes > 0) || bytes < 0)
        return Z_ERROR_INVALID_ARGUMENT;
    uint8_t *dst = static_cast<uint8_t *>(out);
    int done = 0;
    while (done < bytes) {
        if (m->audio_bytes == 0) {
            int result = audio_advance(m);
            if (result < 0)
                return result;
            if (result == 0)
                break;
        }
        if (done == 0 && position)
            *position = m->audio_position;
        int n = bytes - done < m->audio_bytes ? bytes - done : m->audio_bytes;
        std::memcpy(dst + done, m->audio_data, static_cast<size_t>(n));
        m->audio_data += n;
        m->audio_bytes -= n;
        m->audio_position += n;
        done += n;
    }
    if (done == 0 && position)
        *position = m->audio_position;
    return done;
}

int64_t zv_pss_audio_total(ZvPss *m) {
    if (!m)
        return Z_ERROR_INVALID_ARGUMENT;
    if (m->audio_total >= 0)
        return m->audio_total;
    /* A walk of its own, so the place of the audio calls does not move. */
    zv_pss::AudioReader walk(m->file);
    int64_t total = 0;
    for (;;) {
        const uint8_t *data = nullptr;
        int bytes = 0;
        int64_t position = 0, pts = -1;
        int result = walk.next(&data, &bytes, &position, &pts);
        if (result < 0)
            return result;
        if (result == 0)
            break;
        total += bytes;
    }
    m->audio_total = total;
    return total;
}

void zv_pss_close(ZvPss *m) {
    if (m)
        release(m);
}

#else /* a build without the movie decoding library */

ZvPss *zv_pss_open(ZfsFile *file, const ZvOpenParams *) {
    if (file)
        zfs_close(file);
    return nullptr;
}

int zv_pss_info(ZvPss *, int *, int *, int *, int *, int64_t *) {
    return Z_ERROR_UNSUPPORTED;
}

int zv_pss_audio_info(ZvPss *, ZvPssAudioInfo *) {
    return Z_ERROR_UNSUPPORTED;
}

int zv_pss_next_picture(ZvPss *, ZvPicture *) {
    return -1;
}

int zv_pss_next_audio_block(ZvPss *, ZvPssAudioBlock *) {
    return -1;
}

int zv_pss_read_audio(ZvPss *, void *, int, int64_t *) {
    return 0;
}

int64_t zv_pss_audio_total(ZvPss *) {
    return Z_ERROR_UNSUPPORTED;
}

void zv_pss_close(ZvPss *) {}

#endif
