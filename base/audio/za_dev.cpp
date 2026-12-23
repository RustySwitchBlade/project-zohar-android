#include "zohar/za_dev.h"

#include "za_stretch.h"
#include "zohar/zlog.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

struct QueuedChunk {
    uint64_t out_bytes;       /* remaining unconsumed output bytes in this chunk */
    uint64_t src_frames;      /* remaining unconsumed source frames in this chunk */
    uint64_t orig_out_bytes;  /* original output bytes pushed for this chunk */
    uint64_t orig_src_frames; /* original source frames pushed for this chunk */
};

struct FeedState {
    uint64_t frames_given = 0;
    uint64_t prev_frames_given = 0; /* frames_given right before the latest feed() batch */
    uint64_t last_feed_ns = 0;      /* SDL_GetTicksNS() when feed() last updated frames_given */
    double batch_scale = 1.0;       /* source-to-output ratio of the latest feed() batch */
};

struct ZaDevice {
    ZaBank *bank = nullptr;
    /* Null for a stepped device. Changed only by reopen, with stream_lock held; read by other threads
     * with it held (the audio thread's callback gets the stream as an argument and never reads it). */
    SDL_AudioStream *stream = nullptr;
    std::mutex stream_lock;
    SDL_AudioDeviceID open_id = 0; /* what the stream was opened on: a device, or the system default */
    /* Leaf lock guarding feed_state so feed(), reopen(), za_dev_played_ns(), and interp_rendered_ns()
     * always observe a consistent {prev_frames_given, frames_given, batch_scale, last_feed_ns} tuple. */
    std::mutex clock_lock;
    FeedState feed_state;
    /* Queued output chunks in stream and their source-frame totals, guarded by SDL_LockAudioStream. */
    std::deque<QueuedChunk> queued_chunks;
    uint64_t queued_bytes_total = 0;
    uint64_t queued_src_total = 0;
    /* Host-timer interpolation for za_dev_rendered_ns(), guarded by g_rate.mutex. */
    uint64_t interp_frames = 0;
    uint64_t interp_wall_ns = 0;
    double interp_carried_ns = 0.0;
    uint64_t interp_last_ns = 0;
    std::atomic<float> volume{1.0f};
    std::vector<int16_t> buffer;
    /* Pitch-preserving time-stretcher for speed_scale != 1.0, owned by the audio thread. */
    ZaStretch stretcher;
    /* Stepped devices only. */
    uint64_t opened_at_ns = 0;  /* the program time when the device opened */
    uint64_t frames_due = 0;    /* the frames that the program time has called for so far */
    bool paused = false;
    std::FILE *wav = nullptr;
    uint64_t wav_frames = 0;
};

namespace {

/* The stepped output's settings and its open devices. */
struct Stepped {
    std::mutex mutex;
    bool enabled = false;
    std::FILE *wav = nullptr; /* handed to the first device that opens */
    uint64_t time_ns = 0;
    std::vector<ZaDevice *> devices;
} g_stepped;

/* The speed of the system outputs (za_dev_set_rate * za_dev_set_speed_scale) and the devices it
 * applies to. */
struct Rate {
    std::mutex mutex;
    double ratio = 1.0;
    double speed_scale = 1.0;
    std::atomic<double> speed_scale_atomic{1.0};
    bool paused = false; /* za_dev_pause_outputs */
    std::vector<ZaDevice *> devices;
} g_rate;

double effective_rate() {
    return std::clamp(g_rate.ratio * g_rate.speed_scale, 0.25, 4.5);
}

/* Converts a frame count at ZA_DEV_SAMPLE_RATE to nanoseconds without 64-bit multiplication overflow. */
uint64_t frames_to_ns(uint64_t f) {
    return f / ZA_DEV_SAMPLE_RATE * 1000000000ull +
           (f % ZA_DEV_SAMPLE_RATE) * 1000000000ull / ZA_DEV_SAMPLE_RATE;
}

/* Advances d->queued_chunks to drop bytes already consumed from the front of the SDL audio stream.
 * Must be called with the stream locked (either inside feed() or under SDL_LockAudioStream()). */
void trim_queued_chunks(ZaDevice *d, uint64_t queued_bytes) {
    while (d->queued_bytes_total > queued_bytes && !d->queued_chunks.empty()) {
        const uint64_t excess = d->queued_bytes_total - queued_bytes;
        QueuedChunk &front = d->queued_chunks.front();
        if (excess >= front.out_bytes) {
            d->queued_bytes_total -= front.out_bytes;
            d->queued_src_total -= front.src_frames;
            d->queued_chunks.pop_front();
        } else {
            const uint64_t new_out = front.out_bytes - excess;
            const uint64_t new_src =
                front.orig_out_bytes > 0 ? (front.orig_src_frames * new_out) / front.orig_out_bytes : 0;
            const uint64_t consumed_src = front.src_frames > new_src ? front.src_frames - new_src : 0;
            front.out_bytes = new_out;
            front.src_frames = new_src;
            d->queued_bytes_total -= excess;
            d->queued_src_total -= consumed_src;
        }
    }
}

/* Advances the smooth host-timer interpolation of d's rendered audio position up to now_ns.
 * Interpolates within the current output batch [prev_frames_given, frames_given] so that
 * frames already pushed into the stream are not double-counted ahead of playback, preventing
 * overshoot and monotonic stalls when effective_rate() drops (e.g. 4x/2x -> 1x).
 * Must be called with g_rate.mutex held, and before any change to g_rate or d->paused so
 * piecewise rate integration stays continuous across speed and pause transitions. */
uint64_t interp_rendered_ns(ZaDevice *d, uint64_t now_ns) {
    FeedState snap;
    {
        std::lock_guard<std::mutex> lock(d->clock_lock);
        snap = d->feed_state;
    }
    const uint64_t given = snap.frames_given;
    if (given == 0)
        return 0;
    const uint64_t prev = std::min(snap.prev_frames_given, given);
    const uint64_t prev_ns = frames_to_ns(prev);
    const uint64_t given_ns = frames_to_ns(given);
    const double batch_ns = static_cast<double>(given_ns - prev_ns);
    const bool playing = !g_rate.paused && !d->paused;
    if (given < d->interp_frames) {
        /* Output was reopened and dropped queued frames. */
        d->interp_frames = given;
        d->interp_carried_ns = 0.0;
        d->interp_wall_ns = now_ns;
        d->interp_last_ns = given_ns > 0 ? given_ns : 1;
        return d->interp_last_ns;
    }
    const double batch_rate = std::clamp(g_rate.ratio * snap.batch_scale, 0.25, 8.0);
    if (given != d->interp_frames) {
        d->interp_frames = given;
        const uint64_t feed_t = snap.last_feed_ns;
        if (playing && feed_t != 0 && now_ns > feed_t && now_ns - feed_t <= 100000000ull)
            d->interp_carried_ns = std::min(static_cast<double>(now_ns - feed_t) * batch_rate, batch_ns);
        else
            d->interp_carried_ns = 0.0;
        d->interp_wall_ns = now_ns;
    } else {
        if (playing && d->interp_wall_ns != 0 && now_ns > d->interp_wall_ns) {
            const uint64_t step = now_ns - d->interp_wall_ns;
            if (step <= 100000000ull)
                d->interp_carried_ns =
                    std::min(d->interp_carried_ns + static_cast<double>(step) * batch_rate, batch_ns);
        }
        d->interp_wall_ns = now_ns;
    }
    uint64_t value = prev_ns + static_cast<uint64_t>(d->interp_carried_ns);
    if (value > given_ns)
        value = given_ns;
    if (value == 0)
        value = 1; /* non-zero once the real-time output has started rendering */
    if (value < d->interp_last_ns)
        value = d->interp_last_ns;
    d->interp_last_ns = value;
    return value;
}

/* za_dev_set_silent: the outputs open on the platform library's null device. */
std::atomic<bool> g_silent{false};

/* The choice of the output device and the buffer size, and the notices of a device that went away or
 * came back (za_dev_set_output, za_dev_poll_event). */
struct Choice {
    std::mutex mutex;
    std::string name;      /* "" for the system default */
    int latency = ZA_DEV_LATENCY_NORMAL;
    bool fell_back = false;          /* the chosen device is missing or failed to open: default plays */
    bool failed_open = false;        /* the chosen device was present but failed to open */
    SDL_AudioDeviceID failed_id = 0; /* SDL device ID that failed to open (skip 2 Hz retries until it changes) */
    std::deque<ZaDevEvent> events;
    uint64_t checked_ns = 0; /* the last time za_dev_service looked at the devices */
} g_choice;

void push_event(int type, const std::string &name) {
    ZaDevEvent e = {};
    e.type = type;
    std::snprintf(e.name, sizeof(e.name), "%s", name.c_str());
    if (g_choice.events.size() < 16)
        g_choice.events.push_back(e);
}

/* za_dev_output_counters */
struct OutputCounters {
    std::atomic<uint64_t> requests{0}, late_requests{0}, late_us{0};
} g_output;

void put_u32(uint8_t *out, uint32_t v) {
    for (int i = 0; i < 4; i++)
        out[i] = static_cast<uint8_t>(v >> (8 * i));
}

/* The header of a 16-bit stereo WAV file holding the given number of frames. */
void write_wav_header(std::FILE *f, uint64_t frames) {
    uint64_t bytes64 = frames * 4;
    uint32_t bytes = bytes64 > 0xffffffffull - 36 ? 0xffffffffu - 36 : static_cast<uint32_t>(bytes64);
    uint8_t h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0};
    put_u32(h + 4, 36 + bytes);
    put_u32(h + 24, ZA_DEV_SAMPLE_RATE);
    put_u32(h + 28, ZA_DEV_SAMPLE_RATE * 4);
    h[32] = 4;
    h[34] = 16;
    std::memcpy(h + 36, "data", 4);
    put_u32(h + 40, bytes);
    std::fseek(f, 0, SEEK_SET);
    std::fwrite(h, 1, sizeof(h), f);
    std::fseek(f, 0, SEEK_END);
}

void apply_volume(ZaDevice *d, int frames) {
    float volume = d->volume.load(std::memory_order_relaxed);
    if (volume < 0.999f) {
        for (int i = 0; i < frames * 2; i++)
            d->buffer[static_cast<size_t>(i)] =
                static_cast<int16_t>(static_cast<float>(d->buffer[static_cast<size_t>(i)]) * volume);
    }
}

void render_bank_source(void *user, int16_t *dst, int frames) {
    za_bank_render(static_cast<ZaBank *>(user), dst, frames);
}

/* The system asks for more sound: render it from the bank on this thread, using pitch-preserving
 * time-stretching whenever speed_scale differs from 1.0. */
void SDLCALL feed(void *user, SDL_AudioStream *stream, int additional_amount, int) {
    ZaDevice *d = static_cast<ZaDevice *>(user);
    int frames = additional_amount / 4;
    if (frames <= 0)
        return;
    const uint64_t start = SDL_GetTicksNS();
    if (d->buffer.size() < static_cast<size_t>(frames) * 2)
        d->buffer.resize(static_cast<size_t>(frames) * 2);
    const double scale = g_rate.speed_scale_atomic.load(std::memory_order_relaxed);
    const uint64_t source_frames = d->stretcher.render(d->buffer.data(), frames, scale, render_bank_source, d->bank);
    apply_volume(d, frames);
    /* SDL holds stream's lock throughout this callback, serializing with za_dev_played_ns() and reopen(). */
    const int queued_before_raw = SDL_GetAudioStreamQueued(stream);
    const uint64_t queued_before = queued_before_raw > 0 ? static_cast<uint64_t>(queued_before_raw) : 0;
    trim_queued_chunks(d, queued_before);
    const uint64_t out_bytes = static_cast<uint64_t>(frames) * 4u;
    const bool put_ok = SDL_PutAudioStreamData(stream, d->buffer.data(), frames * 4);
    const uint64_t end_ns = SDL_GetTicksNS();
    if (put_ok) {
        {
            std::lock_guard<std::mutex> clock_lock(d->clock_lock);
            const uint64_t old_given = d->feed_state.frames_given;
            d->feed_state.prev_frames_given = old_given;
            d->feed_state.frames_given = old_given + source_frames;
            d->feed_state.batch_scale =
                frames > 0 ? static_cast<double>(source_frames) / static_cast<double>(frames) : scale;
            d->feed_state.last_feed_ns = end_ns;
        }
        d->queued_chunks.push_back({out_bytes, source_frames, out_bytes, source_frames});
        d->queued_bytes_total += out_bytes;
        d->queued_src_total += source_frames;
    }
    /* Mixing slower than the sound plays leaves the output without sound for the difference. */
    const uint64_t took = end_ns - start;
    const uint64_t lasts = static_cast<uint64_t>(frames) * 1000000000ull / ZA_DEV_SAMPLE_RATE;
    g_output.requests.fetch_add(1, std::memory_order_relaxed);
    if (took > lasts) {
        g_output.late_requests.fetch_add(1, std::memory_order_relaxed);
        g_output.late_us.fetch_add((took - lasts) / 1000, std::memory_order_relaxed);
    }
}

/* Starts the platform's audio system for the first use. False when it has none. */
bool ensure_audio() {
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        /* The null output is chosen above the environment, so that a hidden run never reaches
         * the speakers. It takes the sound at the rate of a real device. */
        if (g_silent.load())
            SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
    }
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        zlog_write(zlog_channel("audio"), ZLOG_WARN, "no audio system: %s", SDL_GetError());
        return false;
    }
    return true;
}

/* The id of the playback device with this name, or 0. */
SDL_AudioDeviceID find_device(const std::string &name) {
    int count = 0;
    SDL_AudioDeviceID *ids = SDL_GetAudioPlaybackDevices(&count);
    SDL_AudioDeviceID found = 0;
    for (int i = 0; ids && i < count && !found; i++) {
        const char *device_name = SDL_GetAudioDeviceName(ids[i]);
        if (device_name && name == device_name)
            found = ids[i];
    }
    SDL_free(ids);
    return found;
}

/* The device to open now: the chosen one, or the system default when none is chosen or the chosen
 * one is missing. missing tells the second case. */
SDL_AudioDeviceID wanted_device(const std::string &chosen, bool *missing) {
    *missing = false;
    if (chosen.empty())
        return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    SDL_AudioDeviceID id = find_device(chosen);
    if (id)
        return id;
    *missing = true;
    return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
}

/* Opens a stream on a device, paused, with the buffer size of the choice. */
SDL_AudioStream *open_stream(ZaDevice *d, SDL_AudioDeviceID id, int latency) {
    SDL_AudioSpec spec;
    spec.format = SDL_AUDIO_S16;
    spec.channels = 2;
    spec.freq = ZA_DEV_SAMPLE_RATE;
    if (latency == ZA_DEV_LATENCY_LOW)
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512");
    else if (latency == ZA_DEV_LATENCY_HIGH)
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "4096");
    else
        SDL_ResetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES);
    SDL_AudioStream *stream = SDL_OpenAudioDeviceStream(id, &spec, feed, d);
    if (stream && g_rate.ratio != 1.0)
        SDL_SetAudioStreamFrequencyRatio(stream, static_cast<float>(g_rate.ratio));
    return stream;
}

/* Lets a freshly opened stream play, unless the output is paused. g_rate.mutex is held. */
void start_stream(ZaDevice *d) {
    if (!g_rate.paused && !d->paused)
        SDL_ResumeAudioStreamDevice(d->stream);
}

/* Moves a system output to another device, with g_rate.mutex held. The new stream is opened first
 * and the old one is destroyed after the swap, so that the output is never without a stream. What
 * the old device still held is dropped, and taken from the count of frames given so that the played
 * time stays where it was. False when the device could not be opened (the output stays). */
bool reopen(ZaDevice *d, SDL_AudioDeviceID id, int latency) {
    SDL_AudioStream *fresh = open_stream(d, id, latency);
    if (!fresh)
        return false;
    SDL_AudioStream *old = d->stream;
    /* Stop the old device before sampling what remains queued so no further data is pulled
     * or fed while we transfer the clock state atomically with the stream swap. */
    SDL_PauseAudioStreamDevice(old);
    {
        std::lock_guard<std::mutex> lock(d->stream_lock);
        SDL_LockAudioStream(old);
        SDL_SetAudioStreamGetCallback(old, nullptr, nullptr);
        const int queued_raw = SDL_GetAudioStreamQueued(old);
        const uint64_t queued_bytes = queued_raw > 0 ? static_cast<uint64_t>(queued_raw) : 0;
        trim_queued_chunks(d, queued_bytes);
        const uint64_t dropped = d->queued_src_total;
        d->queued_chunks.clear();
        d->queued_bytes_total = 0;
        d->queued_src_total = 0;
        {
            std::lock_guard<std::mutex> clock_lock(d->clock_lock);
            if (dropped > 0) {
                const uint64_t adjusted =
                    d->feed_state.frames_given > dropped ? d->feed_state.frames_given - dropped : 0;
                d->feed_state.prev_frames_given = adjusted;
                d->feed_state.frames_given = adjusted;
            }
            d->feed_state.batch_scale = g_rate.speed_scale;
            d->feed_state.last_feed_ns = 0;
        }
        d->stream = fresh;
        d->open_id = id;
        SDL_UnlockAudioStream(old);
    }
    SDL_DestroyAudioStream(old); /* waits for any callback that was running */
    d->stretcher.reset();
    start_stream(d);
    return true;
}

} // namespace

ZaDevice *za_dev_open(ZaBank *bank) {
    {
        std::lock_guard<std::mutex> lock(g_stepped.mutex);
        if (g_stepped.enabled) {
            ZaDevice *d = new ZaDevice();
            d->bank = bank;
            d->opened_at_ns = g_stepped.time_ns;
            d->wav = g_stepped.wav;
            g_stepped.wav = nullptr;
            g_stepped.devices.push_back(d);
            return d;
        }
    }
    if (!ensure_audio())
        return nullptr;
    ZaDevice *d = new ZaDevice();
    d->bank = bank;
    std::string chosen;
    int latency;
    {
        std::lock_guard<std::mutex> lock(g_choice.mutex);
        chosen = g_silent.load() ? std::string() : g_choice.name;
        latency = g_choice.latency;
    }
    bool missing = false;
    bool open_failed = false;
    SDL_AudioDeviceID id = wanted_device(chosen, &missing);
    const SDL_AudioDeviceID tried_id = id;
    std::lock_guard<std::mutex> lock(g_rate.mutex);
    d->stream = open_stream(d, id, latency);
    if (!d->stream && id != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) {
        /* The chosen device is present but did not open: fall back to the system default. */
        zlog_write(zlog_channel("audio"), ZLOG_WARN, "the output device '%s' did not open: %s", chosen.c_str(),
                   SDL_GetError());
        open_failed = true;
        id = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
        d->stream = open_stream(d, id, latency);
    }
    if (!d->stream) {
        zlog_write(zlog_channel("audio"), ZLOG_WARN, "no audio output: %s", SDL_GetError());
        delete d;
        return nullptr;
    }
    d->open_id = id;
    {
        std::lock_guard<std::mutex> choice_lock(g_choice.mutex);
        if (g_choice.name == chosen) {
            if (open_failed) {
                if (!g_choice.failed_open)
                    push_event(ZA_DEV_EVENT_FAILED, chosen);
                g_choice.fell_back = true;
                g_choice.failed_open = true;
                g_choice.failed_id = tried_id;
            } else if (missing) {
                if (!g_choice.fell_back)
                    push_event(ZA_DEV_EVENT_FELL_BACK, chosen);
                g_choice.fell_back = true;
                g_choice.failed_open = false;
                g_choice.failed_id = 0;
            } else {
                g_choice.fell_back = false;
                g_choice.failed_open = false;
                g_choice.failed_id = 0;
            }
        }
    }
    g_rate.devices.push_back(d);
    start_stream(d);
    return d;
}

void za_dev_output_counters(ZaDevOutputCounters *out) {
    if (!out)
        return;
    out->requests = g_output.requests.load(std::memory_order_relaxed);
    out->late_requests = g_output.late_requests.load(std::memory_order_relaxed);
    out->late_us = g_output.late_us.load(std::memory_order_relaxed);
}

void za_dev_set_silent(bool silent) {
    g_silent.store(silent);
}

void za_dev_pause_outputs(bool paused) {
    std::lock_guard<std::mutex> lock(g_rate.mutex);
    if (g_rate.paused == paused)
        return;
    const uint64_t now_ns = SDL_GetTicksNS();
    for (ZaDevice *d : g_rate.devices)
        interp_rendered_ns(d, now_ns);
    g_rate.paused = paused;
    for (ZaDevice *d : g_rate.devices) {
        std::lock_guard<std::mutex> stream_lock(d->stream_lock);
        if (paused)
            SDL_PauseAudioStreamDevice(d->stream);
        else if (!d->paused)
            SDL_ResumeAudioStreamDevice(d->stream);
    }
}

void za_dev_set_rate(double ratio) {
    ratio = std::clamp(ratio, 0.5, 2.0);
    std::lock_guard<std::mutex> lock(g_rate.mutex);
    const uint64_t now_ns = SDL_GetTicksNS();
    for (ZaDevice *d : g_rate.devices)
        interp_rendered_ns(d, now_ns);
    g_rate.ratio = ratio;
    const float stream_ratio = static_cast<float>(g_rate.ratio);
    for (ZaDevice *d : g_rate.devices) {
        std::lock_guard<std::mutex> stream_lock(d->stream_lock);
        SDL_SetAudioStreamFrequencyRatio(d->stream, stream_ratio);
    }
}

double za_dev_rate(void) {
    std::lock_guard<std::mutex> lock(g_rate.mutex);
    return g_rate.ratio;
}

void za_dev_set_speed_scale(double scale) {
    scale = std::clamp(scale, 0.25, 4.0);
    std::lock_guard<std::mutex> lock(g_rate.mutex);
    if (g_rate.speed_scale == scale)
        return;
    const uint64_t now_ns = SDL_GetTicksNS();
    for (ZaDevice *d : g_rate.devices)
        interp_rendered_ns(d, now_ns);
    g_rate.speed_scale = scale;
    g_rate.speed_scale_atomic.store(scale, std::memory_order_release);
}

double za_dev_speed_scale(void) {
    std::lock_guard<std::mutex> lock(g_rate.mutex);
    return g_rate.speed_scale;
}

double za_dev_effective_rate(void) {
    std::lock_guard<std::mutex> lock(g_rate.mutex);
    return effective_rate();
}

uint64_t za_dev_rendered_ns(void) {
    std::lock_guard<std::mutex> lock(g_rate.mutex);
    if (g_rate.devices.empty())
        return 0;
    return interp_rendered_ns(g_rate.devices.front(), SDL_GetTicksNS());
}

void za_dev_close(ZaDevice *d) {
    if (!d)
        return;
    if (!d->stream) {
        std::lock_guard<std::mutex> lock(g_stepped.mutex);
        auto &list = g_stepped.devices;
        list.erase(std::remove(list.begin(), list.end(), d), list.end());
        if (d->wav)
            std::fclose(d->wav);
        delete d;
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_rate.mutex);
        auto &list = g_rate.devices;
        list.erase(std::remove(list.begin(), list.end(), d), list.end());
    }
    SDL_DestroyAudioStream(d->stream);
    delete d;
}

void za_dev_pause(ZaDevice *d, bool paused) {
    if (!d->stream) {
        std::lock_guard<std::mutex> lock(g_stepped.mutex);
        d->paused = paused;
        return;
    }
    std::lock_guard<std::mutex> lock(g_rate.mutex);
    interp_rendered_ns(d, SDL_GetTicksNS());
    std::lock_guard<std::mutex> stream_lock(d->stream_lock);
    d->paused = paused;
    if (paused)
        SDL_PauseAudioStreamDevice(d->stream);
    else if (!g_rate.paused)
        SDL_ResumeAudioStreamDevice(d->stream);
}

void za_dev_set_volume(ZaDevice *d, float volume) {
    d->volume.store(volume < 0.0f ? 0.0f : volume > 1.0f ? 1.0f : volume);
}

uint64_t za_dev_played_ns(ZaDevice *d) {
    if (!d->stream) {
        std::lock_guard<std::mutex> clock_lock(d->clock_lock);
        return frames_to_ns(d->feed_state.frames_given);
    }
    uint64_t played = 0;
    {
        std::lock_guard<std::mutex> lock(d->stream_lock);
        SDL_AudioStream *stream = d->stream;
        SDL_LockAudioStream(stream);
        const int queued_raw = SDL_GetAudioStreamQueued(stream);
        const uint64_t queued_bytes = queued_raw > 0 ? static_cast<uint64_t>(queued_raw) : 0;
        trim_queued_chunks(d, queued_bytes);
        uint64_t given = 0;
        {
            std::lock_guard<std::mutex> clock_lock(d->clock_lock);
            given = d->feed_state.frames_given;
        }
        const uint64_t queued = d->queued_src_total;
        played = given > queued ? given - queued : 0;
        SDL_UnlockAudioStream(stream);
    }
    return frames_to_ns(played);
}

uint64_t za_dev_clock_source(void *user) {
    return za_dev_played_ns(static_cast<ZaDevice *>(user));
}

int za_dev_set_stepped(bool stepped, const char *wav_path) {
    std::lock_guard<std::mutex> lock(g_stepped.mutex);
    g_stepped.enabled = stepped;
    if (g_stepped.wav) {
        std::fclose(g_stepped.wav);
        g_stepped.wav = nullptr;
    }
    if (stepped && wav_path && *wav_path) {
        g_stepped.wav = std::fopen(wav_path, "wb");
        if (!g_stepped.wav)
            return Z_ERROR_IO;
        write_wav_header(g_stepped.wav, 0);
    }
    return Z_OK;
}

void za_dev_step_to(uint64_t time_ns) {
    std::lock_guard<std::mutex> lock(g_stepped.mutex);
    if (time_ns > g_stepped.time_ns)
        g_stepped.time_ns = time_ns;
    for (ZaDevice *d : g_stepped.devices) {
        uint64_t elapsed = g_stepped.time_ns - d->opened_at_ns;
        /* Seconds and the remainder apart, so the product cannot overflow. */
        uint64_t due =
            elapsed / 1000000000ull * ZA_DEV_SAMPLE_RATE + elapsed % 1000000000ull * ZA_DEV_SAMPLE_RATE / 1000000000ull;
        if (due <= d->frames_due)
            continue;
        uint64_t count = due - d->frames_due;
        d->frames_due = due;
        if (d->paused)
            continue;
        while (count > 0) {
            int frames = count > 4096 ? 4096 : static_cast<int>(count);
            if (d->buffer.size() < static_cast<size_t>(frames) * 2)
                d->buffer.resize(static_cast<size_t>(frames) * 2);
            za_bank_render(d->bank, d->buffer.data(), frames);
            apply_volume(d, frames);
            if (d->wav) {
                std::fwrite(d->buffer.data(), 4, static_cast<size_t>(frames), d->wav);
                d->wav_frames += static_cast<uint64_t>(frames);
            }
            {
                std::lock_guard<std::mutex> clock_lock(d->clock_lock);
                d->feed_state.frames_given += static_cast<uint64_t>(frames);
            }
            count -= static_cast<uint64_t>(frames);
        }
        /* The sizes in the header are kept current: the process may end without closing the device. */
        if (d->wav) {
            write_wav_header(d->wav, d->wav_frames);
            std::fflush(d->wav);
        }
    }
}

int za_dev_list_outputs(ZaDevOutput *out, int max) {
    if (!out || max <= 0 || !ensure_audio())
        return 0;
    int count = 0;
    SDL_AudioDeviceID *ids = SDL_GetAudioPlaybackDevices(&count);
    int written = 0;
    for (int i = 0; ids && i < count && written < max; i++) {
        const char *name = SDL_GetAudioDeviceName(ids[i]);
        if (!name || !*name)
            continue;
        std::snprintf(out[written].name, sizeof(out[written].name), "%s", name);
        written++;
    }
    SDL_free(ids);
    return written;
}

/* Moves the system outputs to the device the choice now calls for. */
static void apply_choice(bool latency_changed, bool force) {
    std::string chosen;
    int latency;
    bool prev_failed_open = false;
    SDL_AudioDeviceID prev_failed_id = 0;
    {
        std::lock_guard<std::mutex> lock(g_choice.mutex);
        chosen = g_choice.name;
        latency = g_choice.latency;
        prev_failed_open = g_choice.failed_open;
        prev_failed_id = g_choice.failed_id;
    }
    bool missing = false;
    std::vector<ZaDevice *> devices;
    {
        std::lock_guard<std::mutex> lock(g_rate.mutex);
        devices = g_rate.devices;
    }
    if (devices.empty())
        return;
    const SDL_AudioDeviceID id = wanted_device(chosen, &missing);
    /* Do not spin in a 2 Hz reopen/warning loop while a present device that already failed to open
     * remains unchanged; retry only if it disappears and reappears (new ID / cleared on disconnect),
     * or when forced by a user selection change or device event. */
    const bool skip_failed =
        !force && prev_failed_open && !missing && id == prev_failed_id && id != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    const SDL_AudioDeviceID target_id = skip_failed ? SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK : id;
    bool failed = false;
    {
        std::lock_guard<std::mutex> lock(g_rate.mutex);
        for (ZaDevice *d : devices) {
            if (std::find(g_rate.devices.begin(), g_rate.devices.end(), d) == g_rate.devices.end())
                continue; /* closed meanwhile */
            if (d->open_id == target_id && !latency_changed)
                continue;
            if (!reopen(d, target_id, latency)) {
                if (target_id == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) {
                    zlog_write(zlog_channel("audio"), ZLOG_WARN, "the default output device did not open: %s",
                               SDL_GetError());
                } else {
                    zlog_write(zlog_channel("audio"), ZLOG_WARN, "the output device '%s' did not open: %s",
                               chosen.c_str(), SDL_GetError());
                }
                if (!chosen.empty() && target_id != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) {
                    failed = true;
                    if (d->open_id != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK || latency_changed) {
                        if (!reopen(d, SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, latency)) {
                            zlog_write(zlog_channel("audio"), ZLOG_WARN, "the default output device did not open: %s",
                                       SDL_GetError());
                        }
                    }
                }
            }
        }
    }
    std::lock_guard<std::mutex> lock(g_choice.mutex);
    if (g_choice.name != chosen)
        return;
    if (failed) {
        if (!g_choice.failed_open)
            push_event(ZA_DEV_EVENT_FAILED, chosen);
        g_choice.fell_back = true;
        g_choice.failed_open = true;
        g_choice.failed_id = id;
    } else if (skip_failed) {
        /* Staying on the fallback default while the same failed device ID remains connected. */
    } else if (missing) {
        if (!g_choice.fell_back)
            push_event(ZA_DEV_EVENT_FELL_BACK, chosen);
        g_choice.fell_back = true;
        g_choice.failed_open = false;
        g_choice.failed_id = 0;
    } else {
        const bool was_fallback = g_choice.fell_back;
        g_choice.fell_back = false;
        g_choice.failed_open = false;
        g_choice.failed_id = 0;
        if (was_fallback && !chosen.empty())
            push_event(ZA_DEV_EVENT_RETURNED, chosen);
    }
}

void za_dev_set_output(const char *name) {
    {
        std::lock_guard<std::mutex> lock(g_choice.mutex);
        const std::string wanted = name ? name : "";
        if (wanted != g_choice.name) {
            g_choice.name = wanted;
            g_choice.fell_back = false; /* a new choice has not failed yet */
        }
        g_choice.failed_open = false;
        g_choice.failed_id = 0;
    }
    za_dev_service(true);
}

void za_dev_set_latency(int latency) {
    if (latency < ZA_DEV_LATENCY_NORMAL || latency > ZA_DEV_LATENCY_HIGH)
        latency = ZA_DEV_LATENCY_NORMAL;
    {
        std::lock_guard<std::mutex> lock(g_choice.mutex);
        if (g_choice.latency == latency)
            return;
        g_choice.latency = latency;
    }
    if (!g_silent.load())
        apply_choice(true, false);
}

bool za_dev_poll_event(ZaDevEvent *out) {
    std::lock_guard<std::mutex> lock(g_choice.mutex);
    if (g_choice.events.empty())
        return false;
    if (out)
        *out = g_choice.events.front();
    g_choice.events.pop_front();
    return true;
}

void za_dev_service(bool force) {
    if (g_silent.load() || !SDL_WasInit(SDL_INIT_AUDIO))
        return;
    {
        std::lock_guard<std::mutex> lock(g_choice.mutex);
        const uint64_t now = SDL_GetTicksNS();
        if (!force && now - g_choice.checked_ns < 500000000ull)
            return;
        g_choice.checked_ns = now;
    }
    apply_choice(false, force);
}

void za_dev_active_output(char *name, int size) {
    if (!name || size <= 0)
        return;
    name[0] = 0;
    ZaDevice *d = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_rate.mutex);
        if (!g_rate.devices.empty())
            d = g_rate.devices.front();
        if (!d)
            return;
        std::lock_guard<std::mutex> stream_lock(d->stream_lock);
        const SDL_AudioDeviceID id = SDL_GetAudioStreamDevice(d->stream);
        const char *device_name = id ? SDL_GetAudioDeviceName(id) : nullptr;
        if (device_name)
            std::snprintf(name, static_cast<size_t>(size), "%s", device_name);
    }
}
