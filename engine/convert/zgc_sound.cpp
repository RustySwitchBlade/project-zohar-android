/* The sound codecs of the editable forms (zgc_sound.h). */
#include "engine/zgc_sound.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace zgc {

namespace {

uint16_t get_u16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] | p[1] << 8);
}

uint32_t get_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}

void put_u16(std::vector<uint8_t> &out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value));
    out.push_back(static_cast<uint8_t>(value >> 8));
}

void put_u32(std::vector<uint8_t> &out, uint32_t value) {
    for (int i = 0; i < 4; i++)
        out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}

void put_tag(std::vector<uint8_t> &out, const char *tag) {
    out.insert(out.end(), tag, tag + 4);
}

int32_t clamp16(int32_t value) {
    return value < -32768 ? -32768 : value > 32767 ? 32767 : value;
}

/* Predictor coefficients of the five filters in units of 1/64: previous sample, the one before. */
const int kPredictor[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};

constexpr uint16_t kWaveFormatPcm = 1;
constexpr uint16_t kWaveFormatFloat = 3;
constexpr uint16_t kWaveFormatExtensible = 0xFFFE;

} // namespace

/* ---- WAV ---- */

void wav_write(const Sound &sound, std::vector<uint8_t> &out) {
    const uint32_t channels = static_cast<uint32_t>(sound.channels);
    const uint32_t data_bytes = static_cast<uint32_t>(sound.samples.size() * 2);
    const uint32_t smpl_bytes = sound.looped ? 36 + 24 : 0;
    out.clear();
    put_tag(out, "RIFF");
    put_u32(out, 4 + (8 + 16) + (8 + data_bytes + (data_bytes & 1)) + (smpl_bytes ? 8 + smpl_bytes : 0));
    put_tag(out, "WAVE");
    put_tag(out, "fmt ");
    put_u32(out, 16);
    put_u16(out, kWaveFormatPcm);
    put_u16(out, channels);
    put_u32(out, sound.rate);
    put_u32(out, sound.rate * channels * 2);
    put_u16(out, channels * 2);
    put_u16(out, 16);
    put_tag(out, "data");
    put_u32(out, data_bytes);
    for (int16_t s : sound.samples)
        put_u16(out, static_cast<uint16_t>(s));
    if (data_bytes & 1)
        out.push_back(0);
    if (smpl_bytes) {
        put_tag(out, "smpl");
        put_u32(out, smpl_bytes);
        put_u32(out, 0);                                                                  /* manufacturer */
        put_u32(out, 0);                                                                  /* product */
        put_u32(out, sound.rate ? static_cast<uint32_t>(1000000000ull / sound.rate) : 0); /* sample period, ns */
        put_u32(out, 60);                                                                 /* unity note */
        put_u32(out, 0);                                                                  /* pitch fraction */
        put_u32(out, 0);                                                                  /* SMPTE format */
        put_u32(out, 0);                                                                  /* SMPTE offset */
        put_u32(out, 1);                                                                  /* loops */
        put_u32(out, 0);                                                                  /* sampler data */
        put_u32(out, 0);                                                                  /* cue point id */
        put_u32(out, 0);                                                                  /* forward loop */
        put_u32(out, sound.loop_start);
        put_u32(out, sound.loop_end - 1);
        put_u32(out, 0); /* fraction */
        put_u32(out, 0); /* play count: endless */
    }
}

bool wav_read(const void *bytes, size_t size, Sound &out, std::string &error) {
    const uint8_t *data = static_cast<const uint8_t *>(bytes);
    out = Sound();
    if (!data || size < 12 || std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0) {
        error = "it is not a WAV file";
        return false;
    }
    const uint8_t *format = nullptr, *samples = nullptr, *smpl = nullptr;
    size_t format_bytes = 0, sample_bytes = 0, smpl_bytes = 0;
    for (size_t at = 12; at + 8 <= size;) {
        const uint32_t length = get_u32(data + at + 4);
        const size_t body = at + 8;
        const size_t available = std::min<size_t>(length, size - body);
        if (std::memcmp(data + at, "fmt ", 4) == 0) {
            format = data + body;
            format_bytes = available;
        } else if (std::memcmp(data + at, "data", 4) == 0) {
            samples = data + body;
            sample_bytes = available;
        } else if (std::memcmp(data + at, "smpl", 4) == 0) {
            smpl = data + body;
            smpl_bytes = available;
        }
        if (length > size - body)
            break;
        at = body + length + (length & 1);
    }
    if (!format || format_bytes < 16 || !samples) {
        error = "the WAV file has no format or no data chunk";
        return false;
    }
    uint16_t tag = get_u16(format);
    const int channels = get_u16(format + 2);
    const uint32_t rate = get_u32(format + 4);
    const int bits = get_u16(format + 14);
    if (tag == kWaveFormatExtensible && format_bytes >= 26)
        tag = get_u16(format + 24);
    const bool is_float = tag == kWaveFormatFloat && bits == 32;
    if (!(tag == kWaveFormatPcm && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) && !is_float) {
        error = "the WAV file holds format " + std::to_string(tag) + " with " + std::to_string(bits) +
                " bits; it must be PCM of 8, 16, 24 or 32 bits or 32-bit float";
        return false;
    }
    if (channels < 1 || rate == 0) {
        error = "the WAV file states no channels or no rate";
        return false;
    }
    const size_t step = static_cast<size_t>(bits / 8);
    const size_t count = sample_bytes / step / static_cast<size_t>(channels) * static_cast<size_t>(channels);
    out.rate = rate;
    out.channels = channels;
    out.samples.resize(count);
    for (size_t i = 0; i < count; i++) {
        const uint8_t *p = samples + i * step;
        int32_t value = 0;
        if (is_float) {
            const uint32_t word = get_u32(p);
            float f = 0;
            std::memcpy(&f, &word, 4);
            value = clamp16(static_cast<int32_t>(std::lrint(static_cast<double>(f) * 32768.0)));
        } else if (bits == 8) {
            value = (p[0] - 128) * 256;
        } else if (bits == 16) {
            value = static_cast<int16_t>(get_u16(p));
        } else if (bits == 24) {
            value = static_cast<int16_t>(p[1] | p[2] << 8);
        } else {
            value = static_cast<int16_t>(get_u16(p + 2));
        }
        out.samples[i] = static_cast<int16_t>(value);
    }
    if (smpl && smpl_bytes >= 36) {
        out.has_loop_chunk = true;
        const uint32_t loops = get_u32(smpl + 28);
        if (loops > 0 && smpl_bytes >= 36 + 24) {
            const uint32_t start = get_u32(smpl + 36 + 8);
            const uint32_t end = get_u32(smpl + 36 + 12);
            if (end < start || end >= out.frames()) {
                error = "the loop of the WAV file, from " + std::to_string(start) + " to " + std::to_string(end) +
                        ", does not lie in its " + std::to_string(out.frames()) + " frames";
                return false;
            }
            out.looped = true;
            out.loop_start = start;
            out.loop_end = end + 1;
        }
    }
    return true;
}

/* ---- ADPCM ---- */

void adpcm_decode_block(const uint8_t *block, int16_t *out, AdpcmHistory &history) {
    int shift = block[0] & 15;
    int filter = block[0] >> 4;
    if (shift > 12)
        shift = 9;
    if (filter > 4)
        filter = 0;
    const int k1 = kPredictor[filter][0], k2 = kPredictor[filter][1];
    int32_t p1 = history.previous1, p2 = history.previous2;
    for (size_t i = 0; i < kAdpcmBlockSamples; i++) {
        const int nibble = (block[2 + i / 2] >> ((i & 1) * 4)) & 15;
        const int32_t delta = static_cast<int16_t>(nibble << 12) >> shift;
        const int32_t sample = clamp16(delta + ((p1 * k1 + p2 * k2 + 32) >> 6));
        out[i] = static_cast<int16_t>(sample);
        p2 = p1;
        p1 = sample;
    }
    history.previous1 = p1;
    history.previous2 = p2;
}

void adpcm_encode_block(const int16_t *in, uint8_t flags, AdpcmHistory &history, uint8_t *out) {
    int64_t best_error = INT64_MAX;
    int best_filter = 0, best_shift = 0;
    for (int filter = 0; filter < 5; filter++) {
        const int k1 = kPredictor[filter][0], k2 = kPredictor[filter][1];
        for (int shift = 0; shift <= 12; shift++) {
            const int32_t step = 1 << (12 - shift);
            int32_t p1 = history.previous1, p2 = history.previous2;
            int64_t error = 0;
            for (size_t i = 0; i < kAdpcmBlockSamples && error < best_error; i++) {
                const int32_t prediction = (p1 * k1 + p2 * k2 + 32) >> 6;
                const int32_t wanted = in[i] - prediction;
                int32_t nibble = static_cast<int32_t>(std::floor(static_cast<double>(wanted) / step + 0.5));
                nibble = std::clamp(nibble, -8, 7);
                const int32_t sample = clamp16(nibble * step + prediction);
                const int64_t difference = sample - in[i];
                error += difference * difference;
                p2 = p1;
                p1 = sample;
            }
            if (error < best_error) {
                best_error = error;
                best_filter = filter;
                best_shift = shift;
            }
        }
    }
    const int k1 = kPredictor[best_filter][0], k2 = kPredictor[best_filter][1];
    const int32_t step = 1 << (12 - best_shift);
    std::memset(out, 0, kAdpcmBlockBytes);
    out[0] = static_cast<uint8_t>(best_filter << 4 | best_shift);
    out[1] = flags;
    int32_t p1 = history.previous1, p2 = history.previous2;
    for (size_t i = 0; i < kAdpcmBlockSamples; i++) {
        const int32_t prediction = (p1 * k1 + p2 * k2 + 32) >> 6;
        int32_t nibble = static_cast<int32_t>(std::floor(static_cast<double>(in[i] - prediction) / step + 0.5));
        nibble = std::clamp(nibble, -8, 7);
        out[2 + i / 2] |= static_cast<uint8_t>((nibble & 15) << ((i & 1) * 4));
        const int32_t sample = clamp16(nibble * step + prediction);
        p2 = p1;
        p1 = sample;
    }
    history.previous1 = p1;
    history.previous2 = p2;
}

void adpcm_encode_keeping(const int16_t *channel, size_t blocks, const uint8_t *flags, const uint8_t *original,
                          size_t original_blocks, const int16_t *original_pcm, std::vector<uint8_t> &out) {
    AdpcmHistory history;
    int16_t decoded[kAdpcmBlockSamples], reencoded[kAdpcmBlockSamples];
    out.reserve(out.size() + blocks * kAdpcmBlockBytes);
    for (size_t i = 0; i < blocks; i++) {
        const int16_t *in = channel + i * kAdpcmBlockSamples;
        uint8_t block[kAdpcmBlockBytes];
        bool kept = false;
        if (i < original_blocks && original[i * kAdpcmBlockBytes + 1] == flags[i] &&
            std::memcmp(original_pcm + i * kAdpcmBlockSamples, in, sizeof(decoded)) == 0) {
            const uint8_t *orig = original + i * kAdpcmBlockBytes;
            AdpcmHistory keep_history = history;
            adpcm_decode_block(orig, decoded, keep_history);
            int64_t keep_error = 0;
            for (size_t s = 0; s < kAdpcmBlockSamples; s++) {
                const int64_t diff = static_cast<int64_t>(decoded[s]) - in[s];
                keep_error += diff * diff;
            }
            if (keep_error == 0) {
                std::memcpy(block, orig, kAdpcmBlockBytes);
                history = keep_history;
                kept = true;
            } else {
                AdpcmHistory enc_history = history;
                adpcm_encode_block(in, flags[i], enc_history, block);
                AdpcmHistory check_history = history;
                adpcm_decode_block(block, reencoded, check_history);
                int64_t enc_error = 0;
                for (size_t s = 0; s < kAdpcmBlockSamples; s++) {
                    const int64_t diff = static_cast<int64_t>(reencoded[s]) - in[s];
                    enc_error += diff * diff;
                }
                if (keep_error <= enc_error) {
                    std::memcpy(block, orig, kAdpcmBlockBytes);
                    history = keep_history;
                } else {
                    history = enc_history;
                }
                kept = true;
            }
        }
        if (!kept)
            adpcm_encode_block(in, flags[i], history, block);
        out.insert(out.end(), block, block + kAdpcmBlockBytes);
    }
}

bool adpcm_sample_read(const uint8_t *data, size_t size, AdpcmSample &out) {
    out = AdpcmSample();
    long mark = -1;
    for (size_t at = 0; at + kAdpcmBlockBytes <= size; at += kAdpcmBlockBytes) {
        const uint8_t flags = data[at + 1];
        if (flags & kAdpcmLoopStart)
            mark = static_cast<long>(at / kAdpcmBlockBytes);
        if (flags & kAdpcmEnd) {
            out.blocks.assign(data, data + at + kAdpcmBlockBytes);
            out.looped = (flags & kAdpcmRepeat) != 0;
            if (out.looped)
                out.loop_block = mark >= 0 ? static_cast<size_t>(mark) : 0;
            else
                out.start_mark = mark;
            return true;
        }
    }
    return false;
}

void adpcm_sample_decode(const AdpcmSample &sample, std::vector<int16_t> &out) {
    const size_t blocks = sample.blocks.size() / kAdpcmBlockBytes;
    out.resize(blocks * kAdpcmBlockSamples);
    AdpcmHistory history;
    for (size_t i = 0; i < blocks; i++)
        adpcm_decode_block(sample.blocks.data() + i * kAdpcmBlockBytes, out.data() + i * kAdpcmBlockSamples, history);
}

bool adpcm_sample_same(const AdpcmSample &sample, const std::vector<int16_t> &pcm, const Sound &sound) {
    if (sound.channels != 1 || sound.samples != pcm)
        return false;
    if (!sound.has_loop_chunk)
        return true;
    if (sound.looped != sample.looped)
        return false;
    return !sample.looped || (sound.loop_start == sample.loop_block * kAdpcmBlockSamples &&
                              sound.loop_end == sample.blocks.size() / kAdpcmBlockBytes * kAdpcmBlockSamples);
}

bool adpcm_sample_encode(const AdpcmSample &original, const std::vector<int16_t> &original_pcm, const Sound &sound,
                         AdpcmSample &out, std::string &error) {
    if (sound.channels != 1) {
        error = "it has " + std::to_string(sound.channels) + " channels; a sample of a sound bank is mono";
        return false;
    }
    std::vector<int16_t> pcm = sound.samples;
    bool looped = false;
    size_t start = 0, end = pcm.size();
    if (sound.has_loop_chunk) {
        looped = sound.looped;
        start = sound.loop_start;
        end = sound.loop_end;
    } else if (original.looped) {
        looped = true;
        start = original.loop_block * kAdpcmBlockSamples;
        if (start >= end) {
            error = "it has no loop of its own and the original's loop starts at sample " + std::to_string(start) +
                    ", past its end";
            return false;
        }
    }
    if (looped) {
        pcm.resize(end);
        const size_t pad = (kAdpcmBlockSamples - start % kAdpcmBlockSamples) % kAdpcmBlockSamples;
        pcm.insert(pcm.begin(), pad, 0);
        start += pad;
        end += pad;
        const size_t length = end - start;
        if (length % kAdpcmBlockSamples != 0) {
            const size_t shorter = length / kAdpcmBlockSamples * kAdpcmBlockSamples;
            error =
                "its loop is " + std::to_string(length) +
                " samples long, which is no multiple of 28 (the format loops whole blocks of 28 samples): make it " +
                (shorter ? std::to_string(shorter) + " or " : std::string()) +
                std::to_string(shorter + kAdpcmBlockSamples) + " samples long";
            return false;
        }
    } else {
        pcm.resize((pcm.size() + kAdpcmBlockSamples - 1) / kAdpcmBlockSamples * kAdpcmBlockSamples, 0);
    }
    if (pcm.empty()) {
        error = "it holds no sound";
        return false;
    }
    const size_t blocks = pcm.size() / kAdpcmBlockSamples;
    std::vector<uint8_t> flags(blocks, 0);
    out = AdpcmSample();
    out.looped = looped;
    if (looped) {
        out.loop_block = start / kAdpcmBlockSamples;
        flags[out.loop_block] |= kAdpcmLoopStart;
        flags[blocks - 1] |= kAdpcmEnd | kAdpcmRepeat;
    } else {
        if (original.start_mark >= 0 && static_cast<size_t>(original.start_mark) < blocks) {
            out.start_mark = original.start_mark;
            flags[static_cast<size_t>(original.start_mark)] |= kAdpcmLoopStart;
        }
        flags[blocks - 1] |= kAdpcmEnd;
    }
    adpcm_encode_keeping(pcm.data(), blocks, flags.data(), original.blocks.data(),
                         std::min(original.blocks.size() / kAdpcmBlockBytes, original_pcm.size() / kAdpcmBlockSamples),
                         original_pcm.data(), out.blocks);
    return true;
}

/* ---- ADX ---- */

void adx_coefficients(int cutoff, uint32_t rate, int16_t out[2]) {
    const double root2 = 1.41421356237309504880;
    if (rate == 0) {
        out[0] = 0;
        out[1] = 0;
        return;
    }
    const double a = root2 - std::cos(2.0 * 3.14159265358979323846 * cutoff / rate);
    const double b = root2 - 1.0;
    const double k = (a - std::sqrt((a + b) * (a - b))) / b;
    out[0] = static_cast<int16_t>(std::lrint(k * 8192.0));
    out[1] = static_cast<int16_t>(std::lrint(-(k * k) * 4096.0));
}

void adx_decode_frame(const uint8_t *frame, const int16_t coefficient[2], int16_t history[2], int16_t *out) {
    const int scale = ((frame[0] << 8 | frame[1]) & 0x1FFF) + 1;
    int last = history[0], before = history[1];
    for (size_t i = 0; i < kAdxFrameSamples; i++) {
        const int byte = frame[2 + i / 2];
        int nibble = (i & 1) ? (byte & 0x0F) : (byte >> 4);
        if (nibble >= 8)
            nibble -= 16;
        const int sample = clamp16(nibble * scale + ((coefficient[0] * last + coefficient[1] * before) >> 12));
        out[i] = static_cast<int16_t>(sample);
        before = last;
        last = sample;
    }
    history[0] = static_cast<int16_t>(last);
    history[1] = static_cast<int16_t>(before);
}

namespace {

/* The squared error of a frame at a scale, and its nibbles in out when out is not null. */
int64_t adx_try(const int16_t *in, const int16_t coefficient[2], const int16_t history[2], int scale, uint8_t *out,
                int16_t next[2]) {
    int last = history[0], before = history[1];
    int64_t error = 0;
    for (size_t i = 0; i < kAdxFrameSamples; i++) {
        const int prediction = (coefficient[0] * last + coefficient[1] * before) >> 12;
        int nibble = 0;
        if (scale > 0)
            nibble = static_cast<int>(std::floor(static_cast<double>(in[i] - prediction) / scale + 0.5));
        nibble = std::clamp(nibble, -8, 7);
        const int sample = clamp16(nibble * scale + prediction);
        const int64_t difference = sample - in[i];
        error += difference * difference;
        if (out)
            out[2 + i / 2] |= static_cast<uint8_t>((nibble & 15) << ((i & 1) ? 0 : 4));
        before = last;
        last = sample;
    }
    if (next) {
        next[0] = static_cast<int16_t>(last);
        next[1] = static_cast<int16_t>(before);
    }
    return error;
}

} // namespace

void adx_encode_frame(const int16_t *in, const int16_t coefficient[2], int16_t history[2], uint8_t *out) {
    /* The largest difference from the prediction made with the input itself sets the first guess. */
    int last = history[0], before = history[1], largest = 0;
    for (size_t i = 0; i < kAdxFrameSamples; i++) {
        const int prediction = (coefficient[0] * last + coefficient[1] * before) >> 12;
        largest = std::max(largest, std::abs(in[i] - prediction));
        before = last;
        last = in[i];
    }
    const int guess = std::clamp((largest + 6) / 7, 1, 0x2000);
    int best_scale = guess;
    int64_t best_error = INT64_MAX;
    for (int tenth = 5; tenth <= 20; tenth++) {
        const int scale = std::clamp(guess * tenth / 10, 1, 0x2000);
        const int64_t error = adx_try(in, coefficient, history, scale, nullptr, nullptr);
        if (error < best_error) {
            best_error = error;
            best_scale = scale;
        }
    }
    const int raw_scale = best_scale - 1;
    std::memset(out, 0, kAdxFrameBytes);
    out[0] = static_cast<uint8_t>(raw_scale >> 8);
    out[1] = static_cast<uint8_t>(raw_scale & 0xFF);
    adx_try(in, coefficient, history, best_scale, out, history);
}

/* ---- Rates ---- */

void resample(const Sound &in, uint32_t rate, Sound &out) {
    out = Sound();
    out.rate = rate;
    out.channels = in.channels;
    out.has_loop_chunk = in.has_loop_chunk;
    const size_t frames = in.frames();
    if (frames == 0 || in.rate == 0 || rate == 0)
        return;
    const double ratio = static_cast<double>(in.rate) / rate;
    const size_t count = static_cast<size_t>(std::llround(frames / ratio));
    const size_t channels = static_cast<size_t>(in.channels);
    out.samples.resize(count * channels);
    auto at = [&](long frame, size_t c) {
        const long clamped = std::clamp<long>(frame, 0, static_cast<long>(frames) - 1);
        return static_cast<double>(in.samples[static_cast<size_t>(clamped) * channels + c]);
    };
    for (size_t j = 0; j < count; j++) {
        const double position = j * ratio;
        const long i = static_cast<long>(std::floor(position));
        const double t = position - i;
        for (size_t c = 0; c < channels; c++) {
            const double p0 = at(i - 1, c), p1 = at(i, c), p2 = at(i + 1, c), p3 = at(i + 2, c);
            /* Catmull-Rom spline through the four samples around the position. */
            const double value =
                p1 + 0.5 * t * (p2 - p0 + t * (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3 + t * (3.0 * (p1 - p2) + p3 - p0)));
            out.samples[j * channels + c] = static_cast<int16_t>(clamp16(static_cast<int32_t>(std::lrint(value))));
        }
    }
    if (in.looped) {
        out.looped = true;
        out.loop_start = static_cast<uint32_t>(std::llround(in.loop_start / ratio));
        out.loop_end =
            std::min<uint32_t>(static_cast<uint32_t>(std::llround(in.loop_end / ratio)), static_cast<uint32_t>(count));
    }
}

} // namespace zgc
