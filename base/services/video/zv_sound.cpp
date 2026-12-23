/* The sound track of a movie that the general decoder reads, decoded to the voice bank's rate. */
#include "zohar/zv.h"

#include "zohar/zlog.h"

#ifdef ZOHAR_HAVE_FFMPEG

#include "zv_source.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <cstring>
#include <vector>

struct ZvSound {
    zv::Source source;
    AVIOContext *io = nullptr;
    AVFormatContext *format = nullptr;
    AVCodecContext *codec = nullptr;
    SwrContext *resampler = nullptr;
    AVFrame *frame = nullptr;
    AVPacket *packet = nullptr;
    int stream = -1;
    bool draining = false;
    bool flushed = false;
    /* Frames of silence still to give before the track, and frames of the track to drop. */
    int64_t lead = 0, drop = 0;
    /* Converted frames not given yet: pending[taken * 2] on. */
    std::vector<int16_t> pending;
    size_t taken = 0;
};

namespace {

void release(ZvSound *s) {
    if (s->packet)
        av_packet_free(&s->packet);
    if (s->frame)
        av_frame_free(&s->frame);
    if (s->resampler)
        swr_free(&s->resampler);
    if (s->codec)
        avcodec_free_context(&s->codec);
    if (s->format)
        avformat_close_input(&s->format);
    zv::free_io(&s->io);
    if (s->source.file)
        zfs_close(s->source.file);
    delete s;
}

/* Where the track starts against the pictures, in frames at the output rate: positive when it
 * starts after them. */
int64_t start_offset(const AVFormatContext *format, int audio) {
    const int video = av_find_best_stream(const_cast<AVFormatContext *>(format), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const AVStream *a = format->streams[audio];
    if (video < 0 || a->start_time == AV_NOPTS_VALUE || format->streams[video]->start_time == AV_NOPTS_VALUE)
        return 0;
    const AVStream *v = format->streams[video];
    const AVRational out = {1, ZV_SOUND_RATE};
    return av_rescale_q(a->start_time, a->time_base, out) - av_rescale_q(v->start_time, v->time_base, out);
}

ZvSound *open_source(ZvSound *s) {
    av_log_set_level(AV_LOG_ERROR);
    s->io = zv::open_io(&s->source);
    s->format = avformat_alloc_context();
    s->format->pb = s->io;
    if (avformat_open_input(&s->format, nullptr, zv::input_format(&s->source, ZV_KIND_AUTO), nullptr) < 0) {
        s->format = nullptr;
        release(s);
        return nullptr;
    }
    if (avformat_find_stream_info(s->format, nullptr) < 0) {
        release(s);
        return nullptr;
    }
    const AVCodec *decoder = nullptr;
    s->stream = av_find_best_stream(s->format, AVMEDIA_TYPE_AUDIO, -1, -1, &decoder, 0);
    if (s->stream < 0 || !decoder) {
        release(s);
        return nullptr;
    }
    s->codec = avcodec_alloc_context3(decoder);
    avcodec_parameters_to_context(s->codec, s->format->streams[s->stream]->codecpar);
    if (avcodec_open2(s->codec, decoder, nullptr) < 0) {
        release(s);
        return nullptr;
    }
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    AVChannelLayout layout = {};
    if (s->codec->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC || s->codec->ch_layout.nb_channels <= 0 ||
        av_channel_layout_copy(&layout, &s->codec->ch_layout) < 0) {
        av_channel_layout_uninit(&layout);
        av_channel_layout_default(&layout, s->codec->ch_layout.nb_channels > 0 ? s->codec->ch_layout.nb_channels : 2);
    }
    const int made = swr_alloc_set_opts2(&s->resampler, &stereo, AV_SAMPLE_FMT_S16, ZV_SOUND_RATE, &layout,
                                         s->codec->sample_fmt, s->codec->sample_rate, 0, nullptr);
    av_channel_layout_uninit(&layout);
    if (made < 0 || swr_init(s->resampler) < 0) {
        zlog_write(zv::log_channel(), ZLOG_WARN, "the sound of the movie cannot be converted to the output's form");
        release(s);
        return nullptr;
    }
    s->frame = av_frame_alloc();
    s->packet = av_packet_alloc();
    const int64_t offset = start_offset(s->format, s->stream);
    s->lead = offset > 0 ? offset : 0;
    s->drop = offset < 0 ? -offset : 0;
    return s;
}

/* Converts what the decoder or the resampler holds into pending. 1: frames were added. 0: the
 * decoder wants more data. -1: the track ended. A ZError below -1 on damage. */
int produce(ZvSound *s) {
    int got = avcodec_receive_frame(s->codec, s->frame);
    const uint8_t **input = nullptr;
    int input_frames = 0;
    if (got == 0) {
        input = const_cast<const uint8_t **>(s->frame->extended_data);
        input_frames = s->frame->nb_samples;
    } else if (got == AVERROR_EOF) {
        if (s->flushed)
            return -1;
        s->flushed = true; /* the resampler gives what it holds */
    } else if (got == AVERROR(EAGAIN)) {
        return 0;
    } else {
        return Z_ERROR_CORRUPT;
    }
    const int room = swr_get_out_samples(s->resampler, input_frames);
    if (room > 0) {
        const size_t at = s->pending.size();
        s->pending.resize(at + static_cast<size_t>(room) * 2);
        uint8_t *out = reinterpret_cast<uint8_t *>(&s->pending[at]);
        const int made = swr_convert(s->resampler, &out, room, input, input_frames);
        s->pending.resize(at + static_cast<size_t>(made > 0 ? made : 0) * 2);
    }
    if (got == 0)
        av_frame_unref(s->frame);
    return 1;
}

} // namespace

ZvSound *zv_sound_open(ZfsFile *file) {
    if (!file)
        return nullptr;
    ZvSound *s = new ZvSound();
    s->source.file = file;
    return open_source(s);
}

ZvSound *zv_sound_open_memory(const void *data, int64_t size) {
    if (!data || size <= 0)
        return nullptr;
    ZvSound *s = new ZvSound();
    s->source.memory = static_cast<const uint8_t *>(data);
    s->source.memory_size = size;
    return open_source(s);
}

int zv_sound_read(ZvSound *s, int16_t *stereo, int frames) {
    int done = 0;
    while (done < frames && s->lead > 0) {
        stereo[done * 2] = stereo[done * 2 + 1] = 0;
        done++;
        s->lead--;
    }
    while (done < frames) {
        const size_t left = s->pending.size() / 2 - s->taken;
        if (left > 0) {
            const size_t skip = static_cast<size_t>(std::min<int64_t>(s->drop, static_cast<int64_t>(left)));
            s->drop -= static_cast<int64_t>(skip);
            s->taken += skip;
            const size_t n = std::min(left - skip, static_cast<size_t>(frames - done));
            if (n > 0) {
                std::memcpy(stereo + done * 2, &s->pending[s->taken * 2], n * 2 * sizeof(int16_t));
                s->taken += n;
                done += static_cast<int>(n);
            }
            continue;
        }
        s->pending.clear();
        s->taken = 0;
        const int result = produce(s);
        if (result == 1)
            continue;
        if (result == -1)
            break;
        if (result < -1)
            return done > 0 ? done : result;
        /* The decoder wants more data. */
        if (s->draining)
            break;
        if (av_read_frame(s->format, s->packet) < 0) {
            avcodec_send_packet(s->codec, nullptr);
            s->draining = true;
            continue;
        }
        if (s->packet->stream_index == s->stream)
            avcodec_send_packet(s->codec, s->packet);
        av_packet_unref(s->packet);
    }
    return done;
}

void zv_sound_close(ZvSound *s) {
    if (s)
        release(s);
}

#else /* a build without the movie decoding library */

ZvSound *zv_sound_open(ZfsFile *file) {
    if (file)
        zfs_close(file);
    return nullptr;
}

ZvSound *zv_sound_open_memory(const void *, int64_t) {
    return nullptr;
}

int zv_sound_read(ZvSound *, int16_t *, int) {
    return 0;
}

void zv_sound_close(ZvSound *) {}

#endif
